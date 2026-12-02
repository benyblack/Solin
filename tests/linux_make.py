"""Exercise stock GNU Make's parallel recipes and incremental builds."""
from pathlib import Path
import tempfile
import time

from linux_dev_apps import installed
from linux_dynamic import import_file
from shell_tools import boot


MAKEFILE = """\
SHELL := /bin/dash
.SHELLFLAGS := -ec

combined.out: left.out right.out
	@/bin/busybox cat $^ > $@; printf '%s\\n' combined >> recipes.log

# These handshakes cannot complete when Make schedules the builds serially.
left.out right.out: %.out: %.in
	@peer=left; if [ "$*" = left ]; then peer=right; fi; \\
	: > $*.started; \\
	while [ ! -f "$$peer.started" ]; do /bin/busybox sleep 0.05; done; \\
	/bin/busybox cat $< > $@; printf '%s\\n' $* >> recipes.log

.PHONY: fail
fail:
	@printf '%s\\n' failing; exit 23

blocked.out: fail
	@printf '%s\\n' unreachable > $@
"""


def prepare(volume, fixtures):
    with boot(volume) as shell:
        assert shell("mkdir /work") == ""
    (fixtures / "Makefile").write_text(MAKEFILE)
    import_file(volume, fixtures, "Makefile", "/work/Makefile")


def make(shell, command="make -j2"):
    output = shell(command, timeout=20)
    # Stock Make reports that the optional FIFO is unavailable and falls back
    # to its portable anonymous-pipe jobserver.
    return "\n".join(line for line in output.splitlines()
                     if not line.startswith("make: jobserver mkfifo: "))


def check(volume):
    with boot(volume) as shell:
        assert shell("cd /work") == ""
        assert shell("echo alpha > left.in") == ""
        assert shell("echo beta > right.in") == ""
        output = make(shell)
        assert output == "", output
        combined = shell("cat combined.out")
        assert combined == "alpha\nbeta\n", combined
        recipes = shell("cat recipes.log").splitlines()
        assert sorted(recipes[:2]) == ["left", "right"] and recipes[2:] == ["combined"], recipes

        assert make(shell) == "make: 'combined.out' is up to date."
        assert shell("cat recipes.log").splitlines() == recipes

        time.sleep(1.1)  # Ordinary guest writes record mtimes in whole seconds.
        assert shell("echo gamma > left.in") == ""
        output = make(shell)
        assert output == "", output
        assert shell("cat right.out") == "beta\n"
        assert shell("cat combined.out") == "gamma\nbeta\n"
        assert shell("cat recipes.log").splitlines() == recipes + ["left", "combined"]

        output = make(shell, "run /bin/make -j2 blocked.out")
        lines = output.splitlines()
        assert len(lines) == 3, output
        assert lines[0] == "failing" and "[Makefile:" in lines[1], output
        assert lines[1].endswith("fail] Error 23"), output
        assert lines[2:] == ["Program exited with status 2"], output
        assert shell("run /bin/dash -c 'test ! -e blocked.out'") == ""
        assert "consistent" in shell("fsck")


def main():
    with installed("make") as volume, tempfile.TemporaryDirectory(prefix="solin-make-") as directory:
        prepare(volume, Path(directory).resolve())
        check(volume)
    print("Stock GNU Make ran overlapping Dash recipes, rebuilt only affected targets and reported recipe failure.")


if __name__ == "__main__":
    main()
