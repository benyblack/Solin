# /// script
# requires-python = ">=3.9"
# dependencies = ["pyte==0.8.2"]
# ///
"""Use host scp and sftp and the Solin desktop on the same VM."""
import argparse
from hashlib import sha256
from pathlib import Path
from random import Random
import subprocess
import sys
import tempfile

from gui import ROOT, build_guest, gui, text_at, volume, wait_frame
from ssh import client, client_options, credentials, ready

HOST = "dev@127.0.0.1"
JOURNAL = "/home/dev/journal.txt"
ORIGINAL = "Journal from Mac"
ADDED = "Saved in Solin"


def open_in_files(viewer, shell, folder, name):
    def first_row():
        return b"".join(viewer.pixels[4 * ((186 + row) * viewer.width + 54):
                                       4 * ((186 + row) * viewer.width + 202)]
                        for row in range(14))

    rows = len(shell(f"ls {folder}").splitlines())
    for page_start in range(0, rows, 8):
        viewer.capture()
        for row in range(8):
            if text_at(viewer, name + " ", 55, 186 + row * 26, 2):
                viewer.click(100, 193 + row * 26)
                viewer.key(0xff0d)
                return
        if page_start + 8 < rows:
            old_row = first_row()
            viewer.click(192, 410)
            wait_frame(viewer, lambda: first_row() != old_row, None, "next Files page")
    raise AssertionError(f"{name} missing from the Files listing of {folder}")


def exercise(disk, work, port, screenshots):
    root_key = credentials(work, "root")
    dev_key = credentials(work, "dev")
    known = work / "known_hosts"
    local = work / "journal.txt"
    local.write_text(ORIGINAL)
    local.chmod(0o600)
    retrieved = work / "journal-edited.txt"
    binary = work / "payload.bin"
    binary.write_bytes(Random(0).randbytes(1024 * 1024 + 17))
    binary_copy = work / "payload-copy.bin"
    subprocess.run(["make", "install-dropbear", "SOLIN_VOLUME=" + disk,
                    f"SSH_PUBLIC_KEY={root_key}.pub", f"DEV_SSH_PUBLIC_KEY={dev_key}.pub"], cwd=ROOT, check=True)
    options = ["-P", str(port), *client_options(dev_key, known)]
    stock = "/usr/bin/" if sys.platform == "darwin" else ""
    command = client(dev_key, known, port, user="dev")

    def journal_metadata():
        result = subprocess.check_output(command + [f"/bin/busybox stat -c '%u:%g:%a %Y' {JOURNAL}"], timeout=15)
        permissions, modified = result.split()
        assert permissions == b"1000:1000:600", result
        return int(modified)

    with gui(disk, resolution="1024x768", ssh_port=port) as (viewer, shell):
        ready(None, client(root_key, known, port, first=True))
        subprocess.run([stock + "scp", *options, local, HOST + ":" + JOURNAL], check=True, timeout=30)
        subprocess.run(command + [f"/bin/busybox touch -t 200001010000 {JOURNAL}"], check=True, timeout=15)
        original_time = journal_metadata()
        print("Default scp uploaded the private Mac journal as dev over SFTP.", flush=True)

        def expect(text, x, y, scale=2, screenshot=None):
            wait_frame(viewer, lambda: text_at(viewer, text, x, y, scale),
                       screenshots / screenshot if screenshots and screenshot else None, text)

        expect("Files and Editor", 8, 75, 1)
        open_in_files(viewer, shell, "/", "home")
        expect("/home ", 30, 147)
        open_in_files(viewer, shell, "/home", "dev")
        expect("/home/dev ", 30, 147)
        open_in_files(viewer, shell, "/home/dev", "journal.txt")
        expect(ORIGINAL, 250, 183)
        viewer.click(255, 190)
        viewer.key(0xff57)
        viewer.key(0xff0d)
        viewer.type_text(ADDED)
        viewer.key(ord("s"), control=True)
        viewer.pointer(980, 35)
        expect("Saved file.", 17, 457, screenshot="ssh-journal-saved.png")
        assert journal_metadata() > original_time
        subprocess.run([stock + "scp", *options, HOST + ":" + JOURNAL, retrieved], check=True, timeout=30)
        assert retrieved.read_bytes() == f"{ORIGINAL}\n{ADDED}".encode(), retrieved.read_bytes()
        print("The graphical editor saved the journal with its dev ownership and mode 0600, and scp downloaded the edit.",
              flush=True)

        remote_binary = "/home/dev/transfer.bin"
        batch = f'put "{binary}" {remote_binary}\nls -l {remote_binary}\nget {remote_binary} "{binary_copy}"\n'
        subprocess.run([stock + "sftp", *options, "-b", "-", HOST],
                       input=batch, text=True, check=True, timeout=60)
        digest = sha256(binary.read_bytes()).hexdigest()
        guest_hash = subprocess.check_output(command + [f"/bin/busybox sha256sum {remote_binary}"], timeout=15)
        assert guest_hash.split()[0].decode() == digest, guest_hash
        assert sha256(binary_copy.read_bytes()).hexdigest() == digest
        assert "consistent" in shell("fsck")
        print(f"SFTP binary upload and download matched the guest and host SHA-256 {digest}.", flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", type=int, default=2254)
    parser.add_argument("--screenshots", type=Path)
    parser.add_argument("--variant", choices=("factory", "guest-built"))
    args = parser.parse_args()
    variants = (args.variant,) if args.variant else ("factory", "guest-built")
    for variant in variants:
        print(f"Testing SSH transfers on {variant} Solin.", flush=True)
        screenshots = args.screenshots / variant if args.screenshots else None
        if screenshots:
            screenshots.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(prefix="solin-ssh-transfer-") as directory, volume() as disk:
            if variant == "guest-built":
                build_guest(disk, apps=("desktop", "editor", "netup", "svc", "svcd"))
            exercise(disk, Path(directory), args.port, screenshots)
