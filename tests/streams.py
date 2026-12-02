"""Exercise descriptors, the EL0 shell and bounded pipelines on a private Solin disk."""
import re
import subprocess
import time

from milestones import edit
from shell_tools import boot


# More bytes than the console queue, a pipe, or the copying program's buffer.
BINARY = """int main(int argc, char **argv) {
    char *buf;
    long fd;
    long i;
    long block;
    int writing;
    writing = argc == 2;
    buf = user_alloc(1024);
    if (!buf) return 1;
    if (writing) fd = fd_open(argv[1], 7);
    else fd = fd_open(argv[2], 0);
    if (fd < 0) return 2;
    block = 0;
    while (block < 100) {
        if (!writing && fd_read(fd, buf, 1024) != 1024) return 3;
        i = 0;
        while (i < 1024) {
            if (writing) buf[i] = (char)(i + block);
            else if (buf[i] != (char)(i + block)) return 4;
            i = i + 1;
        }
        if (writing && fd_write(fd, buf, 1024) != 1024) return 5;
        block = block + 1;
    }
    if (!writing && fd_read(fd, buf, 1) != 0) return 6;
    if (fd_close(fd) != 0 || fd_read(fd, buf, 1) >= 0) return 7;
    console_write("ok\\n", 3);
    return 0;
}
"""

# Preserve the original shell on disk and restore it from the replacement.
# Init must load the replacement at boot and then start the restored shell.
REPLACEMENT = """int main(void) {
    char *buf;
    long n;
    buf = user_alloc(131072);
    n = file_read("/saved-sh", buf, 131072);
    if (n <= 0 || file_write("/bin/sh", buf, n, 1) != n) return 1;
    console_write("Replacement shell booted\\n", 25);
    return 0;
}
"""
SAVE_SHELL = """int main(void) {
    char *buf;
    long n;
    buf = user_alloc(131072);
    n = file_read("/bin/sh", buf, 131072);
    if (n <= 0 || file_write("/saved-sh", buf, n, 1) != n) return 1;
    return 0;
}
"""


def shell_pid(sh):
    report = sh("ps")
    # ps can start before its parent reaches wait().
    match = re.search(r"^(\d+)\s+(?:waiting|runnable)\s+sh$", report, re.M)
    assert match, report
    return match.group(1)


def main():
    volume = subprocess.check_output(["docker", "volume", "create"], text=True).strip()
    try:
        with boot(volume) as sh:
            first = shell_pid(sh)
            assert sh("pwd") == "/\n"
            assert sh("cd /bin") == ""
            assert sh("pwd") == "/bin\n"
            listing = sh("./ls").splitlines()
            assert "sh" in listing and "init" in listing and "bin/" not in listing, listing
            assert sh("cd ..") == ""
            component = "d" * 31
            for _ in range(7):
                assert sh("mkdir " + component) == ""
                assert sh("cd " + component) == ""
            assert sh("pwd") == ("/" + component) * 7 + "\n"
            assert sh("cd /") == ""
            assert sh("exit") == ""
            assert shell_pid(sh) != first
            assert sh('echo "one two" \'a|b\' > "two words"') == ""
            assert sh('cat "two words"') == "one two a|b\n"
            assert sh('echo next >> "two words"') == ""
            assert sh('wc -l < "two words"') == "2\n"

            edit(sh, "binary.c", BINARY)
            assert sh("cc binary.c binary") == ""
            assert sh("run binary original", timeout=120) == "ok\n"
            copier = """int main(void) {
    char *buf;
    long n;
    long written;
    long step;
    buf = user_alloc(1024);
    if (!buf) return 1;
    n = fd_read(0, buf, 1024);
    while (n > 0) {
        written = 0;
        while (written < n) {
            step = fd_write(1, buf + written, n - written);
            if (step <= 0) return 2;
            written = written + step;
        }
        n = fd_read(0, buf, 1024);
    }
    return n < 0;
}
"""
            edit(sh, "copy.c", copier)
            assert sh("cc copy.c copier") == ""
            assert sh("./copier < original | cat | ./copier > copy", timeout=120) == ""
            assert sh("run binary verify copy", timeout=120) == "ok\n"

            assert sh("mkdir work") == ""
            script = ("cd /work\necho 'Solin starts' > notes\necho other >> notes\n"
                      "echo Solin >> notes\ncat notes | grep Solin | wc -l > count\n")
            edit(sh, "job.sh", script)
            assert sh("sh job.sh") == ""
            assert sh("pwd") == "/\n"
            assert sh("cat work/count") == "2\n"
            assert sh("cat job.sh | sh") == ""
            # A consumer that exits early must wake a writer blocked on a full pipe.
            assert sh("cat original | echo done") == "done\n"
            # Failure to launch a stage must close inherited ends and reap children.
            assert "Unknown command" in sh("cat original | nonexistent | cat")
            assert sh("cat work/notes | wc -l") == "3\n"
            sh.send(b"spin | cat\n")
            time.sleep(0.25)
            sh.send(b"\x03")
            assert "^C" in sh.until()
            assert "spin" not in sh("ps")
            # Send Ctrl-C in the same UART burst as the command. Interrupt the
            # whole job, discard its unfinished input, and keep the following line.
            sh.send(b"spin | cat\nXYZ\x03echo after\n")
            assert "^C" in sh.until()
            assert sh.until() == "echo after\nafter\n"
            assert sh("echo eight | cat | cat | cat | cat | cat | cat | wc -l") == "1\n"

            edit(sh, "save.c", SAVE_SHELL)
            assert sh("cc save.c save") == ""
            assert sh("run save") == ""
            edit(sh, "next.c", REPLACEMENT)
            assert sh("cc next.c /bin/sh") == ""
            reboot = sh("reboot")
            assert "Solin | ARM64" in reboot and "Replacement shell booted" in reboot, reboot
        with boot(volume) as sh:
            assert sh("run binary verify copy", timeout=120) == "ok\n"
            assert sh("cat work/count") == "2\n"
            assert sh("sh job.sh") == ""
    finally:
        subprocess.run(["docker", "volume", "rm", volume], check=True, stdout=subprocess.DEVNULL)
    print("Descriptors, a replaceable user shell, and multi-stage pipelines passed in Solin.")


if __name__ == "__main__":
    main()
