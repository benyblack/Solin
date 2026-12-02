"""End-to-end tests for external tools, preemption and the guest compiler."""
import re
import subprocess
import time

from shell_tools import IMAGE, boot


def edit(shell, path, source):
    shell.send(f"ed {path}\n".encode())
    shell.until(b"ed> ")
    shell.send(b"a\n" + source.encode() + b".\nw\nq\n")
    output = shell.until(timeout=30)
    assert f"{len(source.encode())} bytes written." in output, output
    assert shell("cat " + path) == source


def background(shell, command):
    reply = shell(command + " &")
    pid = re.search(r"\[(\d+)\]", reply)
    assert pid, reply
    return pid.group(1)


def check_jobs(sh):
    pids = [background(sh, "spin"), background(sh, "spin")]
    assert pids[0] != pids[1]
    report = sh("ps")
    for pid in pids:
        assert re.search(rf"^{pid}\s+runnable\s+spin$", report, re.M), report
    assert sh("run hello") == "Hello from user mode!\n"
    sh.send(b"spin\n")
    time.sleep(0.2)
    # A compute-only foreground job must still see Ctrl-C after the input queue fills.
    sh.send(b"x" * 5000 + b"\x03")
    assert "^C" in sh.until()
    assert sh("ps").count("spin") == 2
    for pid in pids:
        assert sh("kill " + pid) == ""
    assert "spin" not in sh("ps")


def main():
    volume = subprocess.check_output(["docker", "volume", "create"], text=True).strip()
    # These programs are new source files typed into the guest, including an
    # independent byte-level comparison of the two rebuilt compiler binaries.
    app = """int twice(int x) { return x * 2; }
int main(int argc, char **argv) {
    if (argc != 2 || twice(21) != 42) return 7;
    console_write(argv[1], 3);
    console_write("\\n", 1);
    return 0;
}
"""
    compare = """int main(int argc, char **argv) {
    char *a;
    char *b;
    long n;
    long i;
    a = user_alloc(160000);
    b = user_alloc(160000);
    if (!a || !b || argc != 3) return 1;
    n = file_read(argv[1], a, 160000);
    if (n <= 0 || file_read(argv[2], b, 160000) != n) return 2;
    i = 0;
    while (i < n) {
        if (a[i] != b[i]) return 3;
        i = i + 1;
    }
    console_write("identical\\n", 10);
    return 0;
}
"""
    try:
        with boot(volume) as sh:
            check_jobs(sh)
            assert sh("write note disk-backed") == ""
            assert sh("/bin/cat /note") == "disk-backed\n"
            # Submit a second shell command before the reader application exits.
            sh.send(b"cat note\necho next\n")
            assert "disk-backed\n" in sh.until()
            assert sh.until() == "echo next\nnext\n"
            edit(sh, "demo.c", app)
            assert sh("cc demo.c demo") == ""
            assert sh("run demo one") == "one\n"
            assert sh("run demo") == "Program exited with status 7\n"
            # A compile error must preserve the previous executable.
            assert sh("write bad.c int main( {") == ""
            assert "cc:" in sh("cc bad.c demo")
            assert sh("run demo two") == "two\n"
            assert sh("cc /cc.c /cc2", timeout=120) == ""
            assert sh("/cc2 /cc.c /cc3", timeout=180) == ""
            edit(sh, "compare.c", compare)
            assert sh("/cc3 compare.c compare", timeout=120) == ""
            assert sh("run compare /cc2 /cc3") == "identical\n"
            assert sh("/cc2 demo.c demo2") == ""
            assert "Solin | ARM64" in sh("reboot")
            assert sh("run demo2 abc") == "abc\n"
        with boot(volume) as sh:
            assert sh("run demo new") == "new\n"
            assert sh("run compare /cc2 /cc3") == "identical\n"
            # Replace a real shell command from guest source using the rebuilt compiler.
            assert sh('write tool.c int main(void) { console_write("replaced\\n",9); return 0; }') == ""
            assert sh("/cc3 tool.c /bin/cat") == ""
            assert sh("cat note") == "replaced\n"
            assert sh("rm /bin/cat") == ""
            assert "Unknown command" in sh("cat note")
    finally:
        subprocess.run(["docker", "volume", "rm", volume], check=True, stdout=subprocess.DEVNULL)
    print("All three milestones passed, including a byte-identical on-guest compiler rebuild.")


if __name__ == "__main__":
    main()
