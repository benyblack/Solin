"""Edit and publish a project from a Solin workstation to a Solin Git server."""
import re
from shlex import quote

from ssh_peer_tools import dev, edit_file


REPOSITORY = "/home/dev/project.git"
CHECKOUT = "git"
FILENAME = "guide.txt"
ORIGINAL = "Workstation Git"
ADDED = "via SSH"
EDITED = ORIGINAL + "\n" + ADDED


def git(shell, args, expected=""):
    output = dev(shell, f"GIT_TERMINAL_PROMPT=0 git {args}")
    if expected is not None:
        assert output == expected, (args, output, expected)
    return output


def head(shell, repo, ref="HEAD"):
    output = git(shell, f"-C {repo} rev-parse --verify {ref}", expected=None)
    assert re.fullmatch(r"[0-9a-f]{40}\n", output), (repo, ref, output)
    return output.strip()


def check_bytes(shell, worktree, content):
    path = f"{worktree}/{FILENAME}"
    # Keep the Console command on one line while checking literal file bytes.
    escaped = content.replace("\n", r"\n")
    assert dev(shell, f"printf '%b' {quote(escaped)} | busybox cmp - {path}") == ""
    assert dev(shell, f"git -C {worktree} show HEAD:{FILENAME} | busybox cmp - {path}") == ""


def publish(viewer, workstation, peer, url, evidence=None):
    """Seed the peer and publish one revision made with the native Editor."""
    for shell in (workstation, peer):
        assert dev(shell, "busybox id -u") == "1000\n"
    git(peer, f"init --bare -q -b main {REPOSITORY}")
    git(peer, f"-C {REPOSITORY} config receive.unpackLimit 1")
    git(workstation, "init -q -b main git-seed")
    assert dev(workstation, f"printf '%s' {quote(ORIGINAL)} > git-seed/{FILENAME}") == ""
    git(workstation, f"-C git-seed add {FILENAME}")
    identity = "-c user.name='Solin Developer' -c user.email=dev@solin.test"
    git(workstation, f"-C git-seed {identity} commit -qm 'Add workstation guide'")
    original = head(workstation, "git-seed")
    # Check the exit status and the transferred Git objects separately.
    git(workstation, f"-C git-seed push -q {quote(url)} main", expected=None)
    assert head(peer, REPOSITORY) == original

    git(workstation, f"clone -q {quote(url)} {CHECKOUT}", expected=None)
    assert head(workstation, CHECKOUT) == original
    check_bytes(workstation, CHECKOUT, ORIGINAL)
    metadata = f"busybox stat -c '%u:%g:%a' {CHECKOUT}/{FILENAME}"
    before = dev(workstation, metadata)
    assert before.startswith("1000:1000:"), before
    edit_file(viewer, workstation, ("home", "dev", CHECKOUT), FILENAME, ORIGINAL, ADDED,
                 screenshot=evidence)
    assert dev(workstation, metadata) == before
    git(workstation, f"-C {CHECKOUT} status --porcelain", f" M {FILENAME}\n")
    git(workstation, f"-C {CHECKOUT} add {FILENAME}")
    git(workstation, f"-C {CHECKOUT} {identity} commit -qm 'Document SSH publishing'")
    commit = head(workstation, CHECKOUT)
    assert commit != original and head(workstation, CHECKOUT, "HEAD^") == original
    check_bytes(workstation, CHECKOUT, EDITED)
    git(workstation, f"-C {CHECKOUT} push -q origin main", expected=None)
    assert head(peer, REPOSITORY) == commit
    return commit


def verify(workstation, peer, url, commit):
    """Compare a fresh SSH clone to the published revision after both boots."""
    assert head(peer, REPOSITORY) == commit
    git(peer, f"-C {REPOSITORY} fsck --full --strict --no-progress")
    assert head(workstation, CHECKOUT) == commit
    check_bytes(workstation, CHECKOUT, EDITED)
    fresh = "git-cold-clone"
    git(workstation, f"clone -q {quote(url)} {fresh}", expected=None)
    git(workstation, f"-C {fresh} branch --show-current", "main\n")
    assert head(workstation, fresh) == commit
    check_bytes(workstation, fresh, EDITED)
    git(workstation, f"-C {fresh} status --porcelain")
    git(workstation, f"-C {fresh} fsck --full --strict --no-progress")
