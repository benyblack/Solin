"""Use Alpine's unchanged ARM64 curl to download HTTP from a second Solin VM."""
from contextlib import ExitStack
import hashlib
import os
from pathlib import Path
import subprocess
import tempfile
import time
import uuid

from http_tools import FIXTURE, wait_text
from linux_compat import DOCKER, extract
from milestones import background, edit
from shell_tools import IMAGE, boot


ROOT = Path(__file__).resolve().parents[1]
CURL = "run /bin/curl -q -4 --http1.1 --noproxy '*' -fsS"
PAYLOAD = bytes(((index * 29) ^ (index >> 6)) & 255 for index in range(12289))
DIGEST = hashlib.sha256(PAYLOAD).hexdigest()


def check(client, server):
    assert "inet 10.0.0.11" in client("ifconfig")
    assert "inet 10.0.0.2" in server("ifconfig")
    assert client("cat /etc/resolv.conf") == "nameserver 10.0.0.254\n"
    assert server("mkdir /site") == ""
    edit(server, "/http-fixture.c", FIXTURE)
    assert server("cc --user /http-fixture.c -o /http-fixture") == ""
    assert server("/http-fixture write /site/payload") == "Binary fixture matched.\n"
    background(server, "httpd 8080 /site > /http.log")
    wait_text(server, "cat /http.log", "HTTP server ready.")
    version = client("run /bin/curl --version")
    assert version.startswith("curl ") and "aarch64-alpine-linux-musl" in version, version

    for host, output in [("files.solin.test", "/from-dns"), ("10.0.0.2", "/from-ip")]:
        result = client(f"{CURL} --max-time 10 -o {output} http://{host}:8080/payload")
        assert result == "", result
        assert client(f"pkg digest {output}") == DIGEST + "\n"

    refused = client(f"{CURL} -v --connect-timeout 4 http://10.0.0.2:9200/")
    assert "Connection refused" in refused and "curl: (7)" in refused, refused
    assert refused.endswith("Program exited with status 7\n"), refused
    start = time.monotonic()
    timed_out = client(f"{CURL} --connect-timeout 1 http://10.0.0.99:8080/")
    assert "curl: (28)" in timed_out and "timed out" in timed_out.lower(), timed_out
    assert timed_out.endswith("Program exited with status 28\n") and time.monotonic() - start < 6
    assert all("consistent" in guest("fsck") for guest in (client, server))


def main():
    with ExitStack() as stack:
        supplied = os.environ.get("SOLIN_LINUX_APPS_FILES")
        directory = Path(supplied or stack.enter_context(tempfile.TemporaryDirectory(
            prefix="solin-curl-"))).resolve()
        if not supplied:
            subprocess.run(["docker", "build", "--platform", "linux/arm64", "-f",
                            ROOT / "tools/linux-apps.Dockerfile", "--output",
                            f"type=local,dest={directory}", ROOT / "tools"], check=True)
        volumes = []
        for _ in range(2):
            volume = subprocess.check_output(["docker", "volume", "create"], text=True).strip()
            volumes.append(volume)
            stack.callback(subprocess.run, ["docker", "volume", "rm", volume], check=True,
                           stdout=subprocess.DEVNULL)
        subprocess.run(DOCKER + ["-v", f"{volumes[0]}:/data", "-v", f"{directory}:/linux-apps:ro",
                                 IMAGE, "install-curl"], check=True)
        for volume, addr in zip(volumes, ("10.0.0.11", "10.0.0.2")):
            with boot(volume) as guest:
                assert guest(f"write /etc/network.conf static {addr} 255.255.255.0 "
                             "0.0.0.0 10.0.0.254") == ""
        subprocess.run(["docker", "build", "--platform", "linux/arm64", "-f", "tools/lan.Dockerfile",
                        "-t", "solin-lan", "."], cwd=ROOT, check=True, stdout=subprocess.DEVNULL)
        service = "solin-curl-lan-" + uuid.uuid4().hex
        subprocess.run(["docker", "run", "-d", "--rm", "--name", service, "--network", "none",
                        "--cap-add", "NET_ADMIN", "--device", "/dev/net/tun", "solin-lan"],
                       check=True, stdout=subprocess.DEVNULL)
        stack.callback(subprocess.run, ["docker", "rm", "-f", service], stdout=subprocess.DEVNULL)
        with boot(volumes[0], peer="lan-a", lan=service) as client, boot(
                volumes[1], peer="lan-b", lan=service) as server:
            check(client, server)
        assert extract(volumes[0], "/bin/curl") == (directory / "bin/curl").read_bytes()
        for name in ("/from-ip", "/from-dns"):
            assert extract(volumes[0], name) == PAYLOAD
    print(f"Alpine ARM64 curl downloaded {len(PAYLOAD)} bytes by IP and DNS (SHA-256 {DIGEST}).")
    print("curl reported status 7 for a refused connection and 28 for a timeout.")


if __name__ == "__main__":
    main()
