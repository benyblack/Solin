"""Check Linux sparse file offsets, held files, and POSIX record lock ownership."""
from pathlib import Path
import subprocess
import tempfile
import time

from linux_dynamic import import_file
from milestones import background
from shell_tools import boot


TESTS = Path(__file__).resolve().parent
PASSED = "Large file and lock checks passed.\n"


def check(volume, fixtures):
    import_file(volume, fixtures, "large-linux", "/bin/large-linux", True)
    with boot(volume) as sh:
        output = sh("/bin/large-linux write")
        assert output == PASSED, output
        pid = background(sh, "/bin/large-linux hold > /lock.ready")
        deadline = time.monotonic() + 10
        while sh("cat /lock.ready") != "holding\n":
            assert time.monotonic() < deadline, "writer never acquired its lock"
            time.sleep(0.05)
        output = sh("/bin/large-linux locked")
        assert output == PASSED, output
        assert sh("kill " + pid) == ""
        output = sh("/bin/large-linux free")
        assert output == PASSED, output
    with boot(volume) as sh:
        output = sh("/bin/large-linux read")
        assert output == PASSED, output
        assert "Filesystem is consistent" in sh("fsck")


def main():
    with tempfile.TemporaryDirectory(prefix="solin-large-linux-") as temp:
        fixtures = Path(temp).resolve()
        subprocess.run(["docker", "build", "--platform", "linux/arm64", "-f",
                        TESTS / "linux_large_files.Dockerfile", "--output",
                        f"type=local,dest={fixtures}", TESTS], check=True)
        volume = subprocess.check_output(["docker", "volume", "create"], text=True).strip()
        try:
            check(volume, fixtures)
        finally:
            subprocess.run(["docker", "volume", "rm", volume], check=True, stdout=subprocess.DEVNULL)
    print(PASSED, end="")


if __name__ == "__main__":
    main()
