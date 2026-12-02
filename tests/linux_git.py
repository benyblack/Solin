"""Commit a local project with stock Alpine ARM64 Git and verify it after power-off."""
import re

from linux_dev_apps import installed
from milestones import edit
from shell_tools import boot


BRANCH = "feature/persisting-a-local-project-across-cold-reboots"
SCRIPT = "#!/bin/dash\nprintf 'Hello, Solin!\\n'\n"
UPDATED_SCRIPT = SCRIPT.replace("Hello", "Welcome")
MAKEFILE = "SHELL = /bin/dash\n.PHONY: greet\ngreet:\n\t./greet\n"
PREFIX = "same-prefix-" + "a" * 19
SIBLINGS = (PREFIX, PREFIX + "b", PREFIX + "b" * 32)


def git(sh, args, expected=None):
    output = sh(f"git {args}", timeout=30)
    if expected is not None:
        assert output == expected, (args, output)
    return output


def object_id(sh, ref):
    output = git(sh, f"rev-parse --verify {ref}")
    assert re.fullmatch(r"[a-f0-9]{40}\n", output), (ref, output)
    return output


def check_tree(sh, ref, expected):
    git(sh, f"cat-file -p {ref}:greet", expected)
    git(sh, f"cat-file -p {ref}:Makefile", MAKEFILE)


def create_long_names(sh):
    assert tuple(map(len, SIBLINGS)) == (31, 32, 63)
    assert sh("mkdir /long-names") == ""
    for name in SIBLINGS:
        assert sh(f"write /long-names/{name} length-{len(name)}") == ""
    result = sh(f"touch /long-names/{SIBLINGS[-1]}x")
    assert "too long" in result, result


def verify_long_names(sh):
    assert set(sh("ls /long-names").splitlines()) == set(SIBLINGS)
    for name in SIBLINGS:
        assert sh(f"cat /long-names/{name}") == f"length-{len(name)}\n"
    first, second, third = SIBLINGS
    assert sh(f"rm /long-names/{second}") == ""
    assert set(sh("ls /long-names").splitlines()) == {first, third}
    assert sh(f"mv /long-names/{third} /long-names/renamed") == ""
    assert set(sh("ls /long-names").splitlines()) == {first, "renamed"}
    assert sh("cat /long-names/renamed") == "length-63\n"
    assert sh(f"cat /long-names/{first}") == "length-31\n"


def create_history(sh):
    version = git(sh, "--version")
    assert version.startswith("git version "), version
    assert sh("mkdir /project") == ""
    assert sh("cd /project") == ""
    edit(sh, "greet", SCRIPT)
    assert sh("busybox chmod +x greet") == ""
    edit(sh, "Makefile", MAKEFILE)
    git(sh, "init -q -b main", "")
    git(sh, "config user.name 'Solin Test'", "")
    git(sh, "config user.email solin@example.test", "")
    git(sh, "add greet Makefile", "")
    git(sh, "commit -qm 'Add greeting project'", "")
    main = object_id(sh, "HEAD")
    git(sh, f"switch -qc {BRANCH}", "")
    assert sh("rm greet") == ""
    edit(sh, "greet", UPDATED_SCRIPT)
    assert sh("busybox chmod +x greet") == ""
    git(sh, "add greet", "")
    git(sh, "commit -qm 'Update greeting'", "")
    feature = object_id(sh, "HEAD")
    assert feature != main
    git(sh, "switch -q main", "")
    assert sh("cat greet") == SCRIPT
    assert sh("./greet") == "Hello, Solin!\n"
    git(sh, "status --porcelain", "")
    return main, feature


def verify_history(sh, main, feature):
    assert sh("cd /project") == ""
    git(sh, "branch --show-current", "main\n")
    assert object_id(sh, "HEAD") == object_id(sh, "main") == main
    assert object_id(sh, BRANCH) == feature
    assert object_id(sh, BRANCH + "^") == main
    check_tree(sh, "main", SCRIPT)
    check_tree(sh, BRANCH, UPDATED_SCRIPT)
    assert sh("cat greet") == SCRIPT
    assert sh("cat Makefile") == MAKEFILE
    git(sh, f"switch -q {BRANCH}", "")
    assert sh("cat greet") == UPDATED_SCRIPT
    assert sh("./greet") == "Welcome, Solin!\n"
    assert sh("cat Makefile") == MAKEFILE
    git(sh, "status --porcelain", "")
    git(sh, "fsck --full --no-progress", "")


def main():
    with installed("git") as volume:
        with boot(volume, hard_poweroff=True) as sh:
            create_long_names(sh)
            main_id, feature_id = create_history(sh)
        with boot(volume) as sh:
            verify_long_names(sh)
            verify_history(sh, main_id, feature_id)
            assert "consistent" in sh("fsck")
    print("Stock Alpine ARM64 Git preserved two branches, commit IDs, and files across power-off.")
    print("Git's full object check and Solin's filesystem check passed.")


if __name__ == "__main__":
    main()
