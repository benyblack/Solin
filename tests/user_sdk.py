"""Compile and link C programs against the Solin user SDK in a disposable VM."""
import struct
import subprocess

from milestones import edit
from native_tools import elf, extract
from shell_tools import boot


def main():
    volume = subprocess.check_output(["docker", "volume", "create"], text=True).strip()
    try:
        with boot(volume) as sh:
            assert sh("mkdir /probe") == ""
            assert sh("touch /probe/note") == ""
            assert sh("mkdir /.cc-00") == ""
            assert sh("write /.cc-00/keep occupied") == ""
            assert sh("cc --user /user/ls.c -o /probe/ls") == ""
            assert sh("run /probe/ls /probe/note") == "note\n"

            edit(sh, "/probe/value.h", "#define TEXT \"sdk\"\n")
            edit(sh, "/probe/main.c", """#include <api.h>
#include <string.h>
#include <value.h>

int main(int argc, char **argv)
{
    if (argc != 2 || strlen(argv[1]) != EXPECTED)
        return 6;
    print(TEXT ": ");
    print(argv[1]);
    print("\\n");
    return 0;
}
""")
            flags = "-I /probe -DEXPECTED=4"
            assert sh(f"cc --user {flags} /probe/main.c -o /probe/app") == ""
            assert sh("run /probe/app test") == "sdk: test\n"
            assert sh("run /probe/app") == "Program exited with status 6\n"
            for name, source in (
                ("syntax", "int main( {\n"),
                ("unresolved", "int absent(void);\nint main(void) { return absent(); }\n"),
            ):
                edit(sh, f"/probe/{name}.c", source)
                assert sh(f"cc --user /probe/{name}.c -o /probe/app")
                assert sh("run /probe/app test") == "sdk: test\n"
            assert sh("cat /.cc-00/keep") == "occupied\n"
            assert [name for name in sh("ls /").splitlines() if name.startswith(".cc-")] == [".cc-00/"]

            assert sh(f"cc --user {flags} -c /probe/main.c -o /probe/main.o") == ""
            assert sh("cc --user -c /kernel/memory.c -o /probe/memory.o") == ""
            assert sh("as --cpp /user/start.S -o /probe/start.o") == ""
            assert sh("cc /cc.c /probe/cc", timeout=120) == ""
            assert sh("/probe/cc --user /user/ls.c -o /probe/self-ls") == ""
            assert sh("run /probe/self-ls /probe/note") == "note\n"
            assert sh("cc /ld.c /probe/ld", timeout=120) == ""
            assert sh("/probe/ld -u /probe/manual /probe/main.o /probe/memory.o /probe/start.o") == ""
            assert sh("run /probe/manual test") == "sdk: test\n"

            edit(sh, "/probe/entry.S", """#include <user_abi.h>
.section .text.start, "ax"
.global _start
_start:
    mov x0, #12
    mov x8, #SOLIN_SYS_EXIT
    svc #0
""")
            assert sh("as --cpp /probe/entry.S -o /probe/entry.o") == ""
            assert sh("write /probe/objects /probe/entry.o") == ""
            assert sh("ld -u /probe/entry @/probe/objects") == ""
            assert sh("run /probe/entry") == "Program exited with status 12\n"
        elf(extract(volume, "/probe/main.o"), 1)
        elf(extract(volume, "/probe/start.o"), 1)
        executable = extract(volume, "/probe/ls")
        elf(executable, 2)
        assert struct.unpack_from("<Q", executable, 24)[0] == 0x40200000
    finally:
        subprocess.run(["docker", "volume", "rm", volume], check=True, stdout=subprocess.DEVNULL)
    print("Guest-built ls, SDK headers and flags, linker entry points, and error handling passed.")


if __name__ == "__main__":
    main()
