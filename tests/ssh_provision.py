"""Check offline SSH enrollment, key replacement, and guest identity persistence."""

import os
from pathlib import Path
import subprocess
import tempfile
import time

from linux_compat import DOCKER, extract
from shell_tools import IMAGE, boot


ROOT = Path(__file__).resolve().parents[1]
AUTHORIZED = "/root/.ssh/authorized_keys"
HOST_KEY = "/etc/dropbear/dropbear_ed25519_host_key"


def install(volume, assets, public_key, *, dev_key=None, check=True):
    dev_mount = ["-v", f"{dev_key}:/input/dev_key:ro"] if dev_key else []
    return subprocess.run(DOCKER + ["-v", f"{volume}:/data",
                                   "-v", f"{assets}:/linux-ssh-apps:ro",
                                   "-v", f"{public_key}:/input/authorized_key:ro",
                                   *dev_mount, IMAGE, "install-dropbear"],
                          check=check, capture_output=True, text=True, timeout=60)


def disk_digest(volume):
    return subprocess.check_output(DOCKER + ["-v", f"{volume}:/data:ro",
                                             "--entrypoint", "sha256sum", IMAGE,
                                             "/data/solin.img"], timeout=30)


def fingerprint(volume):
    with boot(volume) as guest:
        until = time.monotonic() + 15
        while True:
            report = guest(f"run /bin/dropbearkey -y -f {HOST_KEY}")
            public = [line for line in report.splitlines() if line.startswith("Fingerprint: SHA256:")]
            if public:
                break
            assert time.monotonic() < until, guest("svc log sshd")
            time.sleep(0.1)
        assert " running " in guest("svc status sshd")
        modes = guest(f"run /bin/busybox stat -c %a /etc/dropbear /root/.ssh {HOST_KEY} {AUTHORIZED}")
        assert modes == "700\n700\n600\n600\n", modes
        return public[0]


def check(volume, assets, work):
    original_passwd = work / "passwd"
    original_passwd.write_text("root:x:0:0:root:/root:/bin/ash\n"
                               "nginx:x:101:101:nginx:/var/lib/nginx:/sbin/nologin\n")
    subprocess.run(DOCKER + ["-v", f"{volume}:/data", "-v", f"{original_passwd}:/input:ro",
                             IMAGE, "install-file", "/etc/passwd", "/input"], check=True, timeout=60)

    public = []
    for name in ("original", "replacement"):
        subprocess.run(["ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-C", "test-comment",
                        "-f", work / name], check=True, timeout=15)
        public.append(work / (name + ".pub"))

    def installed_key(path):
        return b" ".join(path.read_bytes().split()[:2]) + b"\n"

    install(volume, assets, public[0])
    assert extract(volume, AUTHORIZED) == installed_key(public[0])
    assert extract(volume, "/etc/services/sshd") == b""
    assert extract(volume, "/etc/passwd") == original_passwd.read_bytes().replace(b"/bin/ash", b"/bin/dash")
    # Check absence before boot without extracting the guest's private identity.
    result = subprocess.run(DOCKER + ["-v", f"{volume}:/data:ro", "--entrypoint", "disktool", IMAGE,
                                      "extract", "/data/solin.img", HOST_KEY],
                            stdout=subprocess.DEVNULL, timeout=30)
    assert result.returncode == 3, result.returncode

    initial = fingerprint(volume)
    install(volume, assets, public[0])
    assert extract(volume, AUTHORIZED) == installed_key(public[0])
    assert fingerprint(volume) == initial
    install(volume, assets, public[1])
    assert extract(volume, AUTHORIZED) == installed_key(public[1])
    assert fingerprint(volume) == initial

    digest = disk_digest(volume)
    malformed = work / "malformed.pub"
    malformed.write_bytes(public[0].read_bytes() + public[1].read_bytes())
    rejected = install(volume, assets, malformed, check=False)
    assert rejected.returncode and "one OpenSSH" in rejected.stderr, rejected.stderr
    assert disk_digest(volume) == digest, "Rejected enrollment changed the published disk"

    for dev_key in (malformed, public[1]):
        rejected = install(volume, assets, public[1], dev_key=dev_key, check=False)
        assert rejected.returncode and disk_digest(volume) == digest
    install(volume, assets, public[1], dev_key=public[0])
    assert extract(volume, "/home/dev/.ssh/authorized_keys") == installed_key(public[0])
    digest = disk_digest(volume)
    rejected = install(volume, assets, public[0], check=False)
    assert rejected.returncode and "distinct keys" in rejected.stderr and disk_digest(volume) == digest
    install(volume, assets, public[1], dev_key=public[0])
    assert fingerprint(volume) == initial

    with boot(volume) as guest:
        assert "disabled" in guest("svc disable sshd")
    with boot(volume) as guest:
        assert guest("svc status sshd") == "sshd stopped disabled\n"


def main():
    with tempfile.TemporaryDirectory(prefix="solin-ssh-provision-") as temporary:
        work = Path(temporary).resolve()
        assets = os.environ.get("SOLIN_SSH_APPS_FILES")
        if not assets:
            assets = work / "assets"
            subprocess.run(["docker", "build", "--platform", "linux/arm64", "--target", "ssh-apps",
                            "-f", ROOT / "tools/linux-apps.Dockerfile", "--output",
                            f"type=local,dest={assets}", ROOT / "tools"], check=True)
        volume = subprocess.check_output(["docker", "volume", "create"], text=True).strip()
        try:
            check(volume, Path(assets).resolve(), work)
        finally:
            subprocess.run(["docker", "volume", "rm", volume], check=True, stdout=subprocess.DEVNULL)
    print("SSH enrollment, replacement, guest permissions, host identity persistence, and disable passed.")


if __name__ == "__main__":
    main()
