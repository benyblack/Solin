# /// script
# requires-python = ">=3.9"
# dependencies = ["pyte==0.8.2"]
# ///
"""Exercise outbound OpenSSH, rsync and Git between factory and guest-built Solin."""
import argparse
from contextlib import ExitStack
from pathlib import Path
import re
from shlex import quote
import subprocess
import tempfile
import time

from gui import ROOT, build_guest, gui, text_at, volume, wait_frame
from gui_apps import frame_text, wait_process
from shell_tools import boot
from ssh import credentials
from ssh_peer_tools import dev, edit_file
import ssh_git_workstation as git
import ssh_rsync as rsync


HOST_KEY = "/etc/dropbear/dropbear_ed25519_host_key"


def host_key(shell):
    for _ in range(30):
        result = shell(f"dropbearkey -y -f {HOST_KEY}")
        key = re.search(r"^ssh-ed25519 \S+", result, re.M)
        if key:
            return key[0]
        time.sleep(0.25)
    raise AssertionError(result)


def prepare(disk, address, root, bootstrap, ssh_only, extra=()):
    targets = ["install-dropbear", "install-ssh-client"]
    if not ssh_only:
        targets += ["install-rsync", "install-git"]
    subprocess.run(["make", *targets, *extra, "SOLIN_VOLUME=" + disk, f"SSH_PUBLIC_KEY={root}.pub",
                    f"DEV_SSH_PUBLIC_KEY={bootstrap}.pub"], cwd=ROOT, check=True)
    with boot(disk, startup_timeout=90) as shell:
        assert shell(f"write /etc/network.conf static {address} 255.255.255.0") == ""
        dev(shell, "ssh-keygen -q -t ed25519 -N '' -f .ssh/id_ed25519")
        assert dev(shell, "busybox stat -c '%u:%a' .ssh/id_ed25519") == "1000:600\n"
        public = dev(shell, "busybox cat .ssh/id_ed25519.pub").split()
        assert public[0] == "ssh-ed25519", public
        return " ".join(public[:2]), host_key(shell)


def enroll(disk, address, peer_keys):
    public, host = peer_keys
    with boot(disk) as shell:
        dev(shell, f"printf '%s\\n' {quote(public)} >> .ssh/authorized_keys")
        dev(shell, f"printf '%s\\n' {quote(address + ' ' + host)} > .ssh/known_hosts")


def ready(shell, address):
    for _ in range(30):
        result = dev(shell, f"ssh -T -o BatchMode=yes -o ConnectTimeout=3 dev@{address} "
                     "'busybox id -un' </dev/null || echo failed")
        if result.splitlines()[-1:] == ["dev"]:
            return
        if "Connection refused" not in result and "timed out" not in result:
            break
        time.sleep(0.25)
    raise AssertionError(result)


def graphical_login(v, shell, address, image):
    wait_frame(v, lambda: text_at(v, "Editor", 246, 109, 2), None, "Files")
    v.click(490, 38)
    wait_frame(v, lambda: text_at(v, "solin#", 94, 160, 1), None, "Terminal prompt")

    def enter(command):
        v.type_text(command)
        v.key(0xff0d)

    enter("busybox su - dev")
    wait_frame(v, lambda: any("$" in line for line in frame_text(v)[0]), image, "dev login prompt")
    command = f"ssh dev@{address} 'busybox id -un'"
    enter(command)
    try:
        wait_frame(v, lambda: any(line.rstrip() == "dev" for line in frame_text(v)[0]),
                   image, "remote dev username", timeout=30)
    except AssertionError:
        print("\n".join(frame_text(v)[0]), flush=True)
        raise
    print(f"Graphical Terminal: {command} → dev", flush=True)
    enter("exit")
    v.click(569, 141)
    wait_process(shell, lambda ps: "terminal" not in ps.values())


def reject_changed_peer(shell, server, address, pinned):
    assert "sshd stopped" in server("svc stop sshd")
    assert server(f"mv {HOST_KEY} /etc/dropbear/saved-key") == ""
    assert "sshd running" in server("svc start sshd")
    assert host_key(server) not in pinned
    for _ in range(30):
        result = dev(shell, f"rc=0; ssh -T -o BatchMode=yes -o StrictHostKeyChecking=yes dev@{address} "
                     "'busybox id -un' </dev/null || rc=$?; echo rc=$rc")
        if "Connection refused" not in result:
            break
        time.sleep(0.25)
    assert "REMOTE HOST IDENTIFICATION HAS CHANGED" in result and result.endswith("rc=255\n"), result
    assert "dev" not in result.splitlines()
    assert dev(shell, "busybox cat .ssh/known_hosts") == pinned
    assert "sshd stopped" in server("svc stop sshd")
    assert server(f"rm {HOST_KEY}") == ""
    assert server(f"mv /etc/dropbear/saved-key {HOST_KEY}") == ""
    assert "sshd running" in server("svc start sshd")
    ready(shell, address)


def exercise(label, client_disk, server_disk, address, host, screenshots, ssh_only):
    def evidence(name):
        return screenshots / f"{label}-{name}.png" if screenshots else None

    url = f"ssh://dev@{address}{git.REPOSITORY}"
    with volume() as wire, boot(server_disk, peer="peer-a", link=wire, startup_timeout=90) as server:
        with gui(client_disk, resolution="1024x768", peer="b", link=wire) as (v, client):
            ready(client, address)
            graphical_login(v, client, address, evidence("ssh-terminal"))
            if not ssh_only:
                rsync.seed_source(client)
                rsync.first_sync(client, server, address)
                edit_file(v, client, ("home", "dev", "sync-source"), rsync.JOURNAL,
                             rsync.ORIGINAL, rsync.ADDED, evidence("rsync-edit"))
                rsync.after_gui_sync(client, server, address, rsync.ORIGINAL + "\n" + rsync.ADDED)
                commit = git.publish(v, client, server, url, evidence("git-edit"))
    with volume() as wire, boot(server_disk, peer="peer-a", link=wire, startup_timeout=90) as server:
        with boot(client_disk, peer="peer-b", link=wire, startup_timeout=90) as client:
            ready(client, address)
            pinned = dev(client, "busybox cat .ssh/known_hosts")
            assert pinned == f"{address} {host}\n", pinned
            if not ssh_only:
                rsync.check_tree(server, rsync.DESTINATION, rsync.ORIGINAL + "\n" + rsync.ADDED)
                git.verify(client, server, url, commit)
                print(f"{label}: cold-boot clone verified {commit} and edited file bytes.", flush=True)
            reject_changed_peer(client, server, address, pinned)
            print(f"{label}: changed peer host key rejected; original identity reconnected.", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--screenshots", type=Path)
    parser.add_argument("--ssh-only", action="store_true", help="run just the SSH milestone")
    args = parser.parse_args()
    if args.screenshots:
        args.screenshots.mkdir(parents=True, exist_ok=True)
    with ExitStack() as stack:
        work = Path(stack.enter_context(tempfile.TemporaryDirectory(prefix="solin-ssh-peers-")))
        disks = [stack.enter_context(volume()) for _ in range(2)]
        addresses = ["10.77.0.1", "10.77.0.2"]
        build_guest(disks[1], apps=("desktop", "editor", "terminal", "svc", "svcd", "netup"))
        root, bootstrap = credentials(work, "root"), credentials(work, "bootstrap-dev")
        keys = [prepare(disk, ip, root, bootstrap, args.ssh_only) for disk, ip in zip(disks, addresses)]
        assert keys[0][0] != keys[1][0] and keys[0][1] != keys[1][1]
        for i in range(2):
            enroll(disks[i], addresses[1 - i], keys[1 - i])
        for i, label in enumerate(("factory", "guest-built")):
            print(f"{label} workstation → peer server", flush=True)
            exercise(label, disks[i], disks[1 - i], addresses[1 - i], keys[1 - i][1],
                     args.screenshots, args.ssh_only)


if __name__ == "__main__":
    main()
