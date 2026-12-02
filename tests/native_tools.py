"""Compile, inspect, link, and execute independent ARM64 translation units in Solin."""
import struct
import subprocess

from milestones import edit
from shell_tools import IMAGE, boot


def extract(volume, path):
    return subprocess.check_output(["docker", "run", "--rm", "-v", volume + ":/data:ro",
                                    "--entrypoint", "disktool", IMAGE, "extract", "/data/solin.img", path])


def elf(blob, kind):
    assert blob[:6] == b"\x7fELF\x02\x01"
    assert struct.unpack_from("<HH", blob, 16) == (kind, 183)


def main():
    volume = subprocess.check_output(["docker", "volume", "create"], text=True).strip()
    try:
        with boot(volume) as sh:
            # Bootstrap without an interpreter image; use only the last-generation
            # compiler for the downstream object build.
            assert "File not found" in sh("cat /bin/ccvm")
            assert sh("cc /cc.c /cc2", timeout=120) == ""
            assert sh("/cc2 /cc.c /cc3", timeout=120) == ""
            assert sh("/cc3 /ld.c /ld2", timeout=120) == ""
            assert sh("mkdir build") == ""
            assert sh("cd build") == ""
            assert sh("/cc3 -c /src/stream.c stream.o", timeout=60) == ""
            assert sh("/cc3 -c /src/cat.c cat.o", timeout=60) == ""
            assert sh("/ld2 /bin/cat cat.o stream.o", timeout=60) == ""
            assert sh("echo native | cat | grep native | wc -l") == "1\n"
            assert sh("write data unchanged") == ""
            assert sh("cat data > output") == ""
            assert sh("wc -c output") == "9\n"
            assert sh("cat data missing") == "unchanged\nFile not found.\n"
            # Exercise relocations for an external global and functions, and
            # more arguments than fit in the eight ARM64 argument registers.
            edit(sh, "calc.h", "extern long total;\nlong sum(long a,long b,long c,long d,long e,long f,long g,long h,long i,long j);\n")
            edit(sh, "calc.c", '#include "calc.h"\nlong total;\nstatic long local(void) { return 1; }\n'
                 'long sum(long a,long b,long c,long d,long e,long f,long g,long h,long i,long j) {\n'
                 '    total = a+b+c+d+e+f+g+h+i+j+local();\n    return total;\n}\n')
            edit(sh, "main.c", '#include "calc.h"\nstatic long local(void) { return 56; }\n'
                 'int main(void) {\n    if (sum(1,2,3,4,5,6,7,8,9,10) != local() || total != 56) return 7;\n'
                 '    console_write("native-ok\\n",10);\n    return 0;\n}\n')
            assert sh("/cc3 -c calc.c calc.o") == ""
            assert sh("/cc3 -c main.c main.o") == ""
            assert sh("ld linked main.o calc.o") == ""
            assert sh("run linked") == "native-ok\n"
            assert sh("ld linked main.o") != ""
            assert sh("ld linked main.o calc.o calc.o") != ""
            assert sh("write bad.o broken") == ""
            assert sh("ld linked main.o bad.o") != ""
            assert sh("run linked") == "native-ok\n"
        first, second = extract(volume, "/cc2"), extract(volume, "/cc3")
        elf(first, 2)
        assert first == second, "two successive native compiler builds differ"
        obj = extract(volume, "/build/main.o")
        elf(obj, 1)
        assert b".rela.text\0" in obj and b".symtab\0" in obj
        binary = extract(volume, "/build/linked")
        elf(binary, 2)
        assert struct.pack("<I", 0xD4000001) in binary, "expected a native svc instruction"
        with boot(volume) as sh:
            assert sh("run /build/linked") == "native-ok\n"
            assert sh("echo persisted | cat") == "persisted\n"
    finally:
        subprocess.run(["docker", "volume", "rm", volume], check=True, stdout=subprocess.DEVNULL)
    print("Native self-bootstrap, separate ARM64 objects, linker diagnostics, and rebuilt cat passed.")


if __name__ == "__main__":
    main()
