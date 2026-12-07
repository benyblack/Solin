"""Run executable scripts through stock Alpine ARM64 Dash, from both shell ABIs."""
from pathlib import Path
import subprocess
import tempfile

from linux_compat import DOCKER, extract
from linux_dev_apps import installed
from shell_tools import IMAGE, boot


SCRIPTS = {
    "greet": r"""#!/bin/dash
printf 'Hello from %s\n' "$1"
""",
    "argument-check": "#!  /bin/dash\t-e\n" + r"""case "$-" in *e*) ;; *) exit 1 ;; esac
printf '%s\n' "$0" "$#" "<$1>" "<$2>" "<$3>" "$PATH" "$TERM" "$HOME"
printf 'pipe data\n' | busybox wc -c
busybox readlink "/proc/$$/exe"
exit 7
""",
    "nested": "#! /work/argument-check\n",
    "recursive": "#! /work/recursive\n",
    "missing-interpreter": "#!/work/missing\n",
}


def check(sh):
    assert sh("cd /work") == ""
    assert sh("./greet Solin") == "This file is not executable.\n"
    denied = sh("run /bin/dash -c 'exec ./greet Solin'")
    assert "Permission denied" in denied and denied.endswith("Program exited with status 126\n"), denied
    assert sh("busybox chmod +x " + " ".join(SCRIPTS)) == ""
    assert sh("./greet Solin") == "Hello from Solin\n"
    assert sh('./greet "Solin user"') == "Hello from Solin user\n"

    args = "'two words' '' 'literal*'"
    expected = ("./argument-check\n3\n<two words>\n<>\n<literal*>\n"
                "/bin:/usr/bin\nxterm\n/\n10\n/bin/dash\nProgram exited with status 7\n")
    result = sh(f"run ./argument-check {args}")
    assert result == expected, result
    result = sh("run /bin/dash -c "
                f"'export TERM=vt100 HOME=/work; exec ./argument-check \"$@\"' dash {args}")
    assert result == expected.replace("xterm\n/\n", "vt100\n/work\n"), result
    result = sh("run ./nested one two")
    assert result == expected.replace("./argument-check\n", "/work/argument-check\n").replace(
        "<two words>\n<>\n<literal*>\n", "<./nested>\n<one>\n<two>\n"), result
    assert sh("./recursive") == "Too many script interpreters.\n"
    assert "not found" in sh("./missing-interpreter").lower()

    assert sh("run /bin/dash -c '/bin/uname; /bin/echo native argv'") == "Solin aarch64\nnative argv\n"
    assert sh("run /bin/dash -c 'exec /bin/uname'") == "Solin aarch64\n"
    assert sh("run /bin/dash -c '/bin/fsck extra; status=$?; exit \"$status\"'") == (
        "Usage: fsck\nProgram exited with status 1\n"
    )
    assert "consistent" in sh("fsck")


def main():
    with installed("dash") as volume, tempfile.TemporaryDirectory(prefix="solin-dash-") as directory:
        temp = Path(directory).resolve()
        with boot(volume) as sh:
            assert sh("mkdir /work") == ""
        for name, script in SCRIPTS.items():
            (temp / name).write_text(script)
            subprocess.run(DOCKER + ["-v", f"{volume}:/data", "-v", f"{temp}:/scripts:ro",
                                     IMAGE, "install-file", f"/work/{name}", f"/scripts/{name}"],
                           check=True)
        with boot(volume) as sh:
            check(sh)
        assert extract(volume, "/work/greet") == SCRIPTS["greet"].encode()
    print("Stock Alpine ARM64 Dash ran ./greet Solin from Solin's shell.")
    print("Shebang execution preserved quoted arguments, Linux environment, pipes, and status 7.")


if __name__ == "__main__":
    main()
