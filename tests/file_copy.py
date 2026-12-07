"""Verify atomic copies, symlinks, executable files, and recovery on SolinFS."""
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory

from gui import volume
from milestones import edit
from rename_recovery import checkpoint_fault, cut_power
from shell_tools import IMAGE, boot


def main():
    with volume() as disk:
        with boot(disk) as sh:
            edit(sh, "/copy.c", """#include <api.h>
int main(int argc, char **argv)
{
    if (argc != 3)
        return 2;
    long result = file_copy(argv[1], argv[2]);
    if (result < 0)
        print(file_error_text(result));
    return 0;
}
""")
            assert sh("cc --user /copy.c -o /copy") == ""
            assert sh("mkdir /tree") == ""
            assert sh("mkdir /tree/sub") == ""
            assert sh("write /tree/sub/note old") == ""
            assert sh("/copy /hello /tree/hello") == ""
            assert sh("touch /tree/empty") == ""

        for name, target in (("relative", "sub/note"), ("dangling", "later")):
            subprocess.run(["docker", "run", "--rm", "-v", disk + ":/data", "--entrypoint",
                            "disktool", IMAGE, "symlink", "/data/solin.img", "/tree/" + name, target],
                           check=True)
        with TemporaryDirectory() as tmp:
            config = Path(tmp).resolve() / "checkpoint.cfg"
            checkpoint_fault(config)
            cut_power(disk, config, guest_command="/copy /tree /backup")
        with boot(disk) as sh:
            assert "backup/" not in sh("ls /").splitlines()
            assert sh("cat /tree/relative") == "old\n"
            assert "consistent" in sh("fsck")
            assert sh("/copy /tree /backup") == ""
            assert sh("write /backup/sub/note new") == ""
            assert sh("cat /backup/relative") == "new\n"
            assert sh("cat /tree/relative") == "old\n"
            assert sh("write /backup/later linked") == ""
            assert sh("cat /backup/dangling") == "linked\n"
            assert sh("wc -c /backup/empty") == "0\n"
            assert sh("run /backup/hello") == "Hello from user mode!\n"
            assert sh("/copy /tree /backup") == "File exists.\n"
            assert sh("/copy /tree /tree/sub/loop")
            assert "loop/" not in sh("ls /tree/sub").splitlines()

            # Double a tree of empty entries until the directory table fills.
            # The first failed copy must publish none of its children or its root.
            assert sh("mkdir /fill") == ""
            assert sh("touch /fill/seed") == ""
            for i in range(12):
                reply = sh("/copy /fill /attempt", timeout=45)
                if reply:
                    assert "full" in reply and "attempt/" not in sh("ls /").splitlines(), reply
                    break
                assert sh("mv /attempt /fill/part" + str(i)) == ""
            else:
                raise AssertionError("copy failed to reach the filesystem entry limit")
            assert sh("cat /backup/sub/note") == "new\n"
            assert "consistent" in sh("fsck")
    print("Atomic tree copy, interrupted checkpoint, independent contents, links, executable mode, "
          "and rollback on a full directory table passed.", flush=True)


if __name__ == "__main__":
    main()
