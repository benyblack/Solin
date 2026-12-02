"""Fetch the packaged web service over a private link before sending the server any console input."""
from contextlib import ExitStack, contextmanager
import subprocess
import time
import uuid

from shell_tools import IMAGE, boot

URL = "http://10.0.0.2:8080/message.txt"


@contextmanager
def disks():
    with ExitStack() as stack:
        volumes = []
        for _ in range(3):
            volume = subprocess.check_output(["docker", "volume", "create"], text=True).strip()
            stack.callback(subprocess.run, ["docker", "volume", "rm", volume], check=True,
                           stdout=subprocess.DEVNULL)
            volumes.append(volume)
        yield volumes


@contextmanager
def unattended_server(volumes):
    # No attach, exec or writes to the server's serial console. Removing this
    # disposable instance on exit also gives the next boot a genuine cold start.
    name = "solin-service-" + uuid.uuid4().hex
    subprocess.run(["docker", "run", "--rm", "-di", "--network", "none", "--name", name,
                    "-v", volumes[0] + ":/data", "-v", volumes[2] + ":/link", IMAGE, "peer-a"],
                   check=True, stdout=subprocess.DEVNULL)
    try:
        with boot(volumes[1], peer="peer-b", link=volumes[2]) as peer:
            yield peer
    finally:
        subprocess.run(["docker", "rm", "-f", name], check=True, stdout=subprocess.DEVNULL)


def configure_disks(volumes):
    for disk, address in zip(volumes, ("10.0.0.2", "10.0.0.1")):
        with boot(disk) as guest:
            assert guest(f"write /etc/network.conf static {address} 255.255.255.0") == ""


def fetch(peer, expected):
    until = time.monotonic() + 25
    while True:
        response = peer("fetch " + URL + " /received", timeout=20)
        if not response:
            assert peer("wc -c /received") == f"{len(expected.encode())}\n"
            assert peer("cat /received") == expected + "\n"
            return
        assert time.monotonic() < until, response
        time.sleep(0.1)


def check_boot(volumes):
    configure_disks(volumes)
    with boot(volumes[0]) as server:
        assert server("pkg build /user/greet-web.manifest /greet-web.spkg") == ""
        assert "Installed greet-web 1.0." in server("pkg install /greet-web.spkg")
        assert "enabled" in server("svc enable greet-web")
        assert server("write /share/services/broken.svc invalid") == ""
        assert "Invalid service definition" in server("svc enable broken")
        # A previously enabled definition may have changed on disk.
        assert server("touch /etc/services/broken") == ""
    with unattended_server(volumes) as peer:
        fetch(peer, "Hello from Solin")
    print("A cold-booted Solin VM served Hello from Solin to its peer with the server console untouched.",
          flush=True)
    with boot(volumes[0]) as server:
        assert "failed enabled invalid definition" in server("svc status broken")
        assert "could not read service definition" in server("svc log broken")
        assert "disabled" in server("svc disable greet-web")
    with unattended_server(volumes) as peer:
        assert "Reply from 10.0.0.2" in peer("ping 10.0.0.2")
        assert "connect" in peer("fetch " + URL + " /disabled", timeout=20).lower()
    print("After disable and another cold boot, the server answered ping and the web port stayed closed.")


if __name__ == "__main__":
    with disks() as volumes:
        check_boot(volumes)
