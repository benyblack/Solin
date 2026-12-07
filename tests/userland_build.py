"""Build and exercise Solin userland inside a disposable guest."""
from pathlib import Path
import subprocess

from milestones import edit
from native_tools import elf, extract
from shell_tools import boot

ROOT = Path(__file__).resolve().parents[1]
BIN = "/ubuild/bin/"
READY = "Userland staged at /ubuild/bin."


def expected_build():
    report = []
    for line in (ROOT / "user/userland.units").read_text().splitlines():
        words = line.split()
        if words and not words[0].startswith("#"):
            action, name, first_input = words[:3]
            report.append(f"{action} {first_input if action in ('cc', 'as') else BIN + name}")
    return report + [READY]


def report(sh, expected):
    result = sh("build-userland", timeout=180).splitlines()
    assert result == [*expected, READY], result


def check_pipeline(sh):
    pipeline = (f"{BIN}echo rebuilt | {BIN}cat | {BIN}grep rebuilt | {BIN}wc -l")
    assert sh(f'{BIN}sh -c "{pipeline}"') == "1\n"


def mark_shell(sh, marker):
    source = (ROOT / "user/sh.c").read_text()
    anchor = '            "ls [-l] [PATH]'
    line = source[:source.index(anchor)].count("\n") + 1
    sh.send(b"ed /user/sh.c\n")
    sh.until(b"ed> ")
    sh.send(f'i {line}\n            "{marker}\\n"\n.\nw\nq\n'.encode())
    assert "bytes written" in sh.until()
    assert marker in sh(f"grep '{marker}' /user/sh.c")


def check_same_second_edit(sh):
    # Stage both versions in one RTC second. Rename preserves the prepared
    # file's mtime, so the build duration does not affect the cache check.
    first = 'long console_write(const char *, unsigned long); int main(void) { console_write("first\\n", 6); return 0; }'
    second = first.replace("first", "later")
    source, replacement = "/user/hello.c", "/user/next-hello.c"
    for _ in range(8):
        result = sh(f"/bin/write {source} '{first}'; /bin/write {replacement} '{second}'; "
                    f"ls -l {source}; ls -l {replacement}")
        before, after = (line.split() for line in result.splitlines())
        if before[1] == after[1]:
            break
    else:
        raise AssertionError("the two fixture writes did not share an RTC second")
    report(sh, ["cc /user/hello.c", f"ld {BIN}hello"])
    assert sh(f"{BIN}hello") == "first\n"
    assert sh(f"mv {replacement} {source}") == ""
    assert sh(f"ls -l {source}").split() == before
    report(sh, ["cc /user/hello.c", f"ld {BIN}hello"])
    assert sh(f"{BIN}hello") == "later\n"


def main():
    volume = subprocess.check_output(["docker", "volume", "create"], text=True).strip()
    try:
        with boot(volume) as sh:
            result = sh("build-userland", timeout=180).splitlines()
            assert result == expected_build(), result
            check_pipeline(sh)
            assert sh(f"{BIN}hello") == "Hello from user mode!\n"
            report(sh, [])
            assert sh("touch /user/hello.c") == ""
            report(sh, [])
            marker = "guest-built shell help"
            mark_shell(sh, marker)
            report(sh, ["cc /user/sh.c", f"ld {BIN}sh"])
            assert marker in sh(f"{BIN}sh -c help")
            assert marker not in sh("help")
            check_same_second_edit(sh)

            header = (ROOT / "user/guest/stream.h").read_text()
            assert sh("rm /user/guest/stream.h") == ""
            edit(sh, "/user/guest/stream.h", header.replace("4096", "8192"))
            report(sh, ["cc /user/guest/cat.c", "cc /user/guest/stream.c", f"ld {BIN}cat"])
            check_pipeline(sh)

            assert sh(f"rm {BIN}echo") == ""
            report(sh, [f"alias {BIN}echo"])
            assert sh(f"{BIN}echo restored") == "restored\n"
            assert sh("/bin/write /user/hello.c 'int main( {'") == ""
            failure = sh("build-userland", timeout=180)
            assert "cannot build /ubuild/obj/hello.o" in failure, failure
            assert not any(line.startswith("ld ") for line in failure.splitlines()), failure
            assert sh(f"{BIN}hello") == "later\n"
            assert sh("run /hello") == "Hello from user mode!\n"
            assert sh("rm /user/hello.c") == ""
            edit(sh, "/user/hello.c", (ROOT / "user/hello.c").read_text())
            report(sh, ["cc /user/hello.c", f"ld {BIN}hello"])
        for name in ("init", "sh", "cat", "echo", "ls", "grep", "wc", "kernel-install", "release-install"):
            elf(extract(volume, BIN + name), 2)
        assert extract(volume, BIN + "core") == extract(volume, BIN + "echo")
        with boot(volume) as sh:
            report(sh, [])
            check_pipeline(sh)
    finally:
        subprocess.run(["docker", "volume", "rm", volume], check=True, stdout=subprocess.DEVNULL)
    print("Incremental guest userland build, staged pipeline, and cold-start reuse passed.")


if __name__ == "__main__":
    main()
