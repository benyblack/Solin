# /// script
# requires-python = ">=3.9"
# dependencies = ["pyte==0.8.2"]
# ///
"""Exercise remote htop, tmux reconnect and SFTP editing from the graphical desktop."""
import argparse
from contextlib import ExitStack
from pathlib import Path
import tempfile

from gui import build_guest, gui, volume
from shell_tools import boot
from ssh import credentials
from ssh_peers import enroll, prepare, ready


def exercise(label, client_disk, server_disk, peer, milestones, images):
    def evidence(name):
        return images / f"{label}-{name}.png" if images else None

    with volume() as wire, boot(server_disk, peer="peer-a", link=wire, startup_timeout=90) as server:
        options = dict(resolution="1024x768", peer="b", link=wire)
        with gui(client_disk, power_cut=11 in milestones, **options) as (viewer, client):
            ready(client, peer)
            if 10 in milestones:
                import ssh_peer_htop
                ssh_peer_htop.run(viewer, client, server, peer, evidence)
            if 11 in milestones:
                import ssh_tmux
                identity = ssh_tmux.begin(viewer, client, server, peer, evidence)
            elif 12 in milestones:
                import ssh_remote_files
                ssh_remote_files.run(viewer, client, server, peer, evidence)
        if 11 in milestones:
            # The GUI container was killed while attached. Keep the same server
            # boot and disk while the workstation boots from its persistent disk.
            with gui(client_disk, **options) as (viewer, client):
                ready(client, peer)
                ssh_tmux.resume(viewer, client, server, peer, identity, evidence)
                if 12 in milestones:
                    import ssh_remote_files
                    ssh_remote_files.run(viewer, client, server, peer, evidence)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--screenshots", type=Path)
    parser.add_argument("--milestone", type=int, choices=(10, 11, 12))
    args = parser.parse_args()
    if args.screenshots:
        args.screenshots.mkdir(parents=True, exist_ok=True)
    milestones = (args.milestone,) if args.milestone else (10, 11, 12)
    packages = []
    if 10 in milestones or 11 in milestones:
        packages.append("install-htop")
    if 11 in milestones:
        packages.append("install-tmux")
    with ExitStack() as stack:
        work = Path(stack.enter_context(tempfile.TemporaryDirectory(prefix="solin-workstations-")))
        disks = [stack.enter_context(volume()) for _ in range(2)]
        addresses = ["10.77.0.1", "10.77.0.2"]
        build_guest(disks[1], apps=("desktop", "editor", "terminal", "svc", "svcd", "netup"))
        root, bootstrap = credentials(work, "root"), credentials(work, "bootstrap-dev")
        keys = [prepare(disk, ip, root, bootstrap, True, packages) for disk, ip in zip(disks, addresses)]
        for i in range(2):
            enroll(disks[i], addresses[1 - i], keys[1 - i])
        for i, label in enumerate(("factory", "guest-built")):
            print(f"{label} workstation → peer server", flush=True)
            exercise(label, disks[i], disks[1 - i], addresses[1 - i], milestones, args.screenshots)


if __name__ == "__main__":
    main()
