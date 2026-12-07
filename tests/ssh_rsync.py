"""Verify successive stock rsync runs over the Solin-to-Solin SSH link."""
import base64
import hashlib
import shlex

from ssh_peer_tools import dev


SOURCE = "/home/dev/sync-source"
DESTINATION = "/home/dev/sync-copy"
JOURNAL = "journal.txt"
ORIGINAL = "Solin field journal"
ADDED = "Saved in the editor"
PAYLOAD = "files/payload.bin"
LINK = "payload-link"
PAYLOAD_BLOCK = bytes((i * 13 + i // 256) % 256 for i in range(768))
PAYLOAD_REPEATS = 128
PAYLOAD_HASH = hashlib.sha256(PAYLOAD_BLOCK * PAYLOAD_REPEATS).hexdigest()


def seed_source(shell):
    encoded = base64.b64encode(PAYLOAD_BLOCK).decode()
    dev(shell, f"busybox mkdir -p {SOURCE}/files && "
        f"busybox yes {encoded} | busybox head -n {PAYLOAD_REPEATS} | "
        f"busybox base64 -d > {SOURCE}/{PAYLOAD} && busybox chmod 600 {SOURCE}/{PAYLOAD} && "
        f"busybox ln -s {PAYLOAD} {SOURCE}/{LINK} && "
        f"umask 077 && printf '%s' {shlex.quote(ORIGINAL)} > {SOURCE}/{JOURNAL}")
    check_tree(shell, SOURCE, ORIGINAL)


def sync(shell, peer):
    # Omit directory times so a GUI save that replaces the journal inode
    # does not also produce a directory metadata update.
    command = ["/bin/rsync", "-aO", "--itemize-changes", SOURCE + "/",
               f"dev@{peer}:{DESTINATION}/"]
    return dev(shell, shlex.join(command), timeout=180).splitlines()


def check_tree(shell, directory, journal):
    journal_hash = hashlib.sha256(journal.encode()).hexdigest()
    details = dev(shell, f"cd {directory} && "
                  f"busybox sha256sum {PAYLOAD} {JOURNAL} && "
                  f"busybox readlink {LINK} && "
                  f"busybox stat -c '%a %u' {PAYLOAD} {JOURNAL}").splitlines()
    assert details == [f"{PAYLOAD_HASH}  {PAYLOAD}", f"{journal_hash}  {JOURNAL}",
                       PAYLOAD, "600 1000", "600 1000"], details


def first_sync(source_shell, target_shell, peer):
    for shell in (source_shell, target_shell):
        version = dev(shell, "/bin/rsync --version")
        assert version.startswith("rsync  version 3.5.2 "), version
    changes = sync(source_shell, peer)
    names = {change.split(maxsplit=1)[1] for change in changes}
    assert {JOURNAL, PAYLOAD, f"{LINK} -> {PAYLOAD}"} <= names, changes
    check_tree(target_shell, DESTINATION, ORIGINAL)
    print("Stock rsync over SSH copied the tree with matching hashes, symlink, ownership, and mode 0600.",
          flush=True)


def after_gui_sync(source_shell, target_shell, peer, expected_journal):
    check_tree(source_shell, SOURCE, expected_journal)
    changes = sync(source_shell, peer)
    assert len(changes) == 1 and changes[0].startswith("<f") and changes[0].endswith(" " + JOURNAL), changes
    check_tree(target_shell, DESTINATION, expected_journal)
    changes = sync(source_shell, peer)
    assert changes == [], changes
    check_tree(target_shell, DESTINATION, expected_journal)
    print("Stock rsync transferred only the GUI-edited journal on the second run and reported no third-run changes.",
          flush=True)
