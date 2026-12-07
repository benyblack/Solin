# /// script
# requires-python = ">=3.9"
# dependencies = ["pyte==0.8.2"]
# ///
"""Exercise independent root and dev keys and SolinFS access through real SSH clients."""
import argparse
from pathlib import Path
import subprocess
import tempfile

from gui import ROOT, build_guest, volume
from ssh import client, client_options, credentials, ready, ssh_vm

HOST_KEY = "/etc/dropbear/dropbear_ed25519_host_key"


def checked(command, script):
    return subprocess.check_output(command + [script], timeout=20)


def refused(command, script):
    result = subprocess.run(command + [script], capture_output=True, timeout=20)
    assert 0 < result.returncode < 255, (script, result.returncode)
    assert b"denied" in result.stderr.lower() or b"permitted" in result.stderr.lower(), (script, result.stderr)


def check_dev_terminal(command):
    # Keep input live while the PTY command runs, as with an interactive client.
    command = command + ["busybox tty; busybox id -u"]
    with subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE) as ssh:
        try:
            status = ssh.wait(timeout=20)
        except subprocess.TimeoutExpired:
            ssh.kill()
            raise
        output, error = ssh.communicate()
    assert status == 0, (status, error)
    device, identity = output.splitlines()
    assert device.startswith(b"/dev/pts/") and identity == b"1000", output


def exercise(label, port):
    with tempfile.TemporaryDirectory(prefix="solin-ssh-accounts-") as directory, volume() as disk:
        work = Path(directory)
        root_key = credentials(work, "root")
        dev_key = credentials(work, "dev")
        known = work / "known_hosts"
        root = client(root_key, known, port)
        dev = client(dev_key, known, port, user="dev")
        if label == "guest-built":
            build_guest(disk, apps=("netup", "svc", "svcd"))
        enrollment = ["make", "install-dropbear", "SOLIN_VOLUME=" + disk,
                      f"SSH_PUBLIC_KEY={root_key}.pub"]
        subprocess.run(enrollment + [f"DEV_SSH_PUBLIC_KEY={dev_key}.pub"], cwd=ROOT, check=True)
        sftp = ["sftp", "-P", str(port), *client_options(dev_key, known), "-b", "-", "dev@127.0.0.1"]
        note = work / "journal.txt"
        note.write_bytes(b"dev journal\n")
        with ssh_vm(disk, port) as vm:
            ready(vm, client(root_key, known, port, first=True))
            assert checked(dev, "pwd") == b"/home/dev\n"
            assert checked(dev, "busybox id -u; busybox id -g; busybox id -G") == b"1000\n1000\n1000\n"
            check_dev_terminal(client(dev_key, known, port, user="dev", tty=True))
            for key, user in ((dev_key, "root"), (root_key, "dev")):
                wrong = subprocess.run(client(key, known, port, user=user) + ["exit"],
                                       capture_output=True, timeout=15)
                assert wrong.returncode == 255 and b"Permission denied (publickey)" in wrong.stderr
            # Prove the private file exists without returning its contents.
            assert checked(root, f"busybox stat -c '%u:%g:%a' {HOST_KEY}") == b"0:0:600\n"
            refused(dev, f"busybox cat {HOST_KEY} >/dev/null")
            checked(dev, "busybox ln -s /etc/dropbear keydir; busybox ln -s ../../root rootdir")
            refused(dev, "busybox cat keydir/dropbear_ed25519_host_key >/dev/null")
            refused(dev, "busybox ls rootdir/.")
            refused(dev, "busybox ls /root/../etc")
            refused(dev, "busybox ls /root")
            refused(dev, "/bin/svc status sshd")
            checked(root, "printf safe > /root/retain")
            refused(dev, "busybox mv /root/retain ./moved")
            refused(dev, "printf overwrite > /root/retain")
            assert checked(root, "busybox cat /root/retain") == b"safe"
            refused(dev, "printf x > /etc/dev-write-test")
            refused(dev, "busybox chmod 777 /etc")
            refused(dev, "busybox kill -0 1")
            checked(dev, "umask 077; printf private > private-note")
            checked(root, "/bin/write /home/dev/private-note revised")
            assert checked(dev, "busybox stat -c '%u:%g:%a' private-note") == b"1000:1000:600\n"
            assert checked(dev, "busybox cat private-note") == b"revised"
            checked(dev, "busybox mkdir work")
            subprocess.run(sftp, input=f'put "{note}" work/journal.txt\n', text=True, check=True, timeout=20)
            assert checked(dev, "busybox cat work/journal.txt") == note.read_bytes()
            assert checked(root, "busybox stat -c '%u:%g' /home/dev/work /home/dev/work/journal.txt") == b"1000:1000\n" * 2
            denied = subprocess.run(sftp, input=f'get {HOST_KEY} "{work / "forbidden"}"\n',
                                    text=True, capture_output=True, timeout=20)
            assert denied.returncode and any(msg in denied.stderr for msg in ("Permission denied", "not found")), denied.stderr
            assert not (work / "forbidden").exists()
            checked(dev, "printf 'saved by dev\\n' >> work/journal.txt")
            refused(dev, "busybox chown 0 work/journal.txt")
        # A root-only re-enrollment retains the independent dev enrollment and data.
        subprocess.run(enrollment, cwd=ROOT, check=True)
        with ssh_vm(disk, port) as vm:
            ready(vm, root)
            downloaded = work / "returned.txt"
            subprocess.run(sftp, input=f'get work/journal.txt "{downloaded}"\n', text=True, check=True, timeout=20)
            assert downloaded.read_bytes() == note.read_bytes() + b"saved by dev\n"
            assert checked(dev, "busybox id -u") == b"1000\n"
            refused(dev, f"busybox cat {HOST_KEY} >/dev/null")
        print(f"{label}: dev shell and SFTP, distinct keys, ownership, access denials and cold boot passed.", flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", type=int, default=2256)
    parser.add_argument("--variant", choices=("factory", "guest-built"))
    args = parser.parse_args()
    for variant in (args.variant,) if args.variant else ("factory", "guest-built"):
        exercise(variant, args.port)
