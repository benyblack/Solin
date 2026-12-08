"""Browse and edit a private journal over the guest-to-guest SFTP link."""
from base64 import b64encode
from contextlib import contextmanager
from functools import cache
from pathlib import Path
from shlex import quote
import subprocess
from tempfile import TemporaryDirectory

from gui import text_at, wait_frame
from ssh_peer_tools import dev


JOURNAL = "journal.txt"
ORIGINAL = "Journal from peer"
ADDED = "Saved over SFTP"
EDITED = ORIGINAL + "\n" + ADDED
INTERRUPTED = "Interrupted edit"
SUBSYSTEM = "/usr/lib/ssh/sftp-server"
STOCK_SERVER = "/usr/lib/ssh/sftp-stock"
FIXTURES = Path(__file__).resolve().parent


def escaped(content):
    return quote(content.replace("\n", r"\n"))


@cache
def relay_binary():
    with TemporaryDirectory(prefix="solin-sftp-interrupt-") as directory:
        subprocess.run(["docker", "build", "--platform", "linux/arm64",
                        "-f", FIXTURES / "ssh_sftp_interrupt.Dockerfile",
                        "--output", f"type=local,dest={directory}", FIXTURES], check=True)
        return b64encode((Path(directory) / "sftp-interrupt").read_bytes()).decode()


@contextmanager
def cut_before_rename(server):
    encoded = relay_binary()
    staging = "/sftp-interrupt"
    assert server(f"touch {staging}.b64") == ""
    try:
        # Send over the existing serial console with room for shell quoting.
        for offset in range(0, len(encoded), 1200):
            assert server(f"echo {encoded[offset:offset + 1200]} >> {staging}.b64") == ""
        assert server(f"busybox base64 -d {staging}.b64 > {staging}") == ""
        assert server(f"busybox chmod 755 {staging}") == ""
        assert server(f"mv {SUBSYSTEM} {STOCK_SERVER}") == ""
        try:
            assert server(f"mv {staging} {SUBSYSTEM}") == ""
            yield
        finally:
            assert server(f"mv {STOCK_SERVER} {SUBSYSTEM}") == ""
    finally:
        assert server(f"rm {staging}.b64") == ""


def run(viewer, client, server, address, evidence=None):
    """Use Files through VNC, with the SSH server and dev identity already enrolled."""
    folder = f"private-{address.rsplit('.', 1)[-1]}"
    path = f"{folder}/{JOURNAL}"
    assert dev(server, f"umask 077; busybox mkdir {folder}; printf '%s' {quote(ORIGINAL)} > {path}") == ""
    pinned = dev(client, "busybox cat .ssh/known_hosts")
    metadata = f"busybox stat -c '%u:%g:%a' {path}"

    def expect(text, x=17, y=457, screenshot=None, timeout=30):
        wait_frame(viewer, lambda: text_at(viewer, text, x, y, 2), screenshot, text, timeout=timeout)

    def verify(content):
        assert dev(server, f"printf '%b' {escaped(content)} | busybox cmp - {path}") == ""
        assert dev(server, metadata) == "1000:1000:600\n"
        assert dev(client, f"test ! -e {path}") == ""

    def open_entry(name):
        def find_row():
            return next((row for row in range(8)
                         if text_at(viewer, name + " ", 55, 186 + row * 26, 2)), None)

        wait_frame(viewer, lambda: find_row() is not None, None, name)
        viewer.click(100, 193 + find_row() * 26)
        viewer.key(0xff0d)
        viewer.pointer(980, 35)

    def connect():
        viewer.click(120, 410)
        viewer.click(121, 190)
        viewer.pointer(980, 35)
        expect("Connect to Server", 126, 179)
        viewer.type_text(f"sftp://dev@{address}")
        viewer.key(0xff0d)

    def disconnect():
        viewer.click(120, 410)
        viewer.click(121, 382)
        expect("Disconnected from server.")

    def append(text):
        viewer.click(255, 190)
        viewer.key(0xff57)
        viewer.key(0xff0d)
        viewer.type_text(text)
        viewer.pointer(980, 35)

    verify(ORIGINAL)
    viewer.click(392, 38)
    expect("Editor", 246, 109)
    saved_pin = ".ssh/known_hosts.sftp-check"
    assert dev(client, f"busybox mv .ssh/known_hosts {saved_pin}") == ""
    try:
        connect()
        expect("SFTP connection failed.")
        assert dev(client, "test ! -e .ssh/known_hosts") == ""
    finally:
        assert dev(client, f"busybox mv {saved_pin} .ssh/known_hosts") == ""
    viewer.key(0xff0d)
    expect("Connected to server.")
    open_entry(folder)
    open_entry(JOURNAL)
    expect(ORIGINAL, 250, 183)
    append(ADDED)
    viewer.key(ord("s"), control=True)
    expect("Saved remote file.", screenshot=evidence("ssh-sftp-journal") if evidence else None)
    verify(EDITED)

    disconnect()
    connect()
    expect("Connected to server.")
    open_entry(folder)
    open_entry(JOURNAL)
    expect(ADDED, 250, 203)
    staged = ORIGINAL + "\n" + INTERRUPTED + "\n" + ADDED
    viewer.click(255, 190)
    viewer.key(ord("a"), control=True)
    for index, line in enumerate(staged.splitlines()):
        if index:
            viewer.key(0xff0d)
        viewer.type_text(line)
    viewer.pointer(980, 35)
    expect(ORIGINAL, 250, 183)
    expect(INTERRUPTED, 250, 203)
    expect(ADDED, 250, 223)
    with cut_before_rename(server):
        viewer.key(ord("s"), control=True)
        expect("Save reply lost. Verify the remote file.")
        expect(INTERRUPTED, 250, 203)
        verify(EDITED)
        pattern = f"{folder}/.solin-edit-*"
        assert dev(server, f"printf '%b' {escaped(staged)} | busybox cmp - {pattern}") == ""
        assert dev(server, f"busybox stat -c '%u:%g:%a' {pattern}") == "1000:1000:600\n"
        assert dev(server, f"busybox rm {pattern}") == ""

    viewer.click(438, 116)
    expect("Restored saved text.")
    disconnect()
    assert dev(client, "busybox cat .ssh/known_hosts") == pinned
    print("SFTP journal reopened with the saved bytes, dev ownership and mode 0600; "
          "an interrupted save preserved the complete previous file.", flush=True)
