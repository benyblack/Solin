"""Assemble kernel sources and link a C program with guest-generated ARM64 code."""

import struct
import subprocess

from milestones import edit
from native_tools import elf, extract
from shell_tools import boot


def sections(data):
    elf(data, 1)
    offset = struct.unpack_from("<Q", data, 40)[0]
    stride, count, string_index = struct.unpack_from("<HHH", data, 58)
    assert stride == 64
    headers = [struct.unpack_from("<IIQQQQIIQQ", data, offset + i * stride)
               for i in range(count)]
    table = headers[string_index]
    names = data[table[4]:table[4] + table[5]]
    return {names[h[0]:names.index(0, h[0])].decode(): h for h in headers}


def contents(data, header):
    return data[header[4]:header[4] + header[5]]


def symbols(data, headers):
    names = contents(data, headers[".strtab"])
    return [(names[name:names.index(0, name)].decode(), value)
            for name, _, _, _, value, _ in
            struct.iter_unpack("<IBBHQQ", contents(data, headers[".symtab"]))]


def relocations(data, headers, name):
    names = symbols(data, headers)
    return [(offset, info & 0xFFFFFFFF, names[info >> 32][0], addend)
            for offset, info, addend in struct.iter_unpack("<QQq", contents(data, headers[name]))]


def guest_build(volume):
    with boot(volume) as sh:
        assert sh("mkdir asm-test") == ""
        assert sh("cd asm-test") == ""
        edit(sh, "add.S", """.text
.global add
.type add, %function
add:
    add w0, w0, w1
    ret
.size add, . - add
.rodata
    .word 0
.data
    .word 0
.bss
    .zero 4
""")
        edit(sh, "main.c", """int add(int a, int b);
int main(void)
{
    if (add(19, 23) != 42) return 7;
    console_write("asm-ok\\n", 7);
    return 0;
}
""")
        assert sh("as add.S -o add.o") == ""
        assert sh("cc -c main.c main.o") == ""
        assert sh("ld result main.o add.o") == ""
        assert sh("run result") == "asm-ok\n"
        edit(sh, "bad.S", "    invented_instruction x1\n")
        assert "as: bad.S:1: unsupported instruction" in sh("as bad.S add.o")
        assert sh("ld preserved main.o add.o") == ""
        assert sh("run preserved") == "asm-ok\n"
        for name in ("start", "user_entry", "arch"):
            assert sh(f"as /kernel/{name}.S -o {name}.o") == ""


def inspect_objects(volume):
    add = extract(volume, "/asm-test/add.o")
    # The counts match the bootstrap compiler's layout. General linking still
    # applies because the section names and types differ.
    assert struct.unpack_from("<HH", add, 60) == (8, 7)
    assert contents(add, sections(add)[".text"]) == struct.pack("<II", 0x0B010000, 0xD65F03C0)

    start = extract(volume, "/asm-test/start.o")
    boot_sections = sections(start)
    boot_relocs = relocations(start, boot_sections, ".rela.text.boot")
    assert {(kind, name, addend) for _, kind, name, addend in boot_relocs} == {
        (257, "__stack_top", 0), (257, "__bss_start", 0), (257, "__bss_end", 0),
        (283, "kernel_main", 0),
    }

    vectors = extract(volume, "/asm-test/user_entry.o")
    vector_sections = sections(vectors)
    text = vector_sections[".text"]
    assert text[8] == 2048
    code = contents(vectors, text)
    targets = []
    for slot in range(16):
        branch, nop = struct.unpack_from("<II", code, slot * 128)
        assert branch >> 26 == 5 and nop == 0xD503201F
        targets.append(slot * 128 + (branch & 0x03FFFFFF) * 4)
    addresses = dict(symbols(vectors, vector_sections))
    assert targets[:8] + targets[10:] == [addresses["unexpected"]] * 14
    assert addresses["unexpected"] == 2048
    assert targets[8:10] == [addresses["user_sync"], addresses["user_irq"]]
    assert [(kind, name, addend) for _, kind, name, addend in
            relocations(vectors, vector_sections, ".rela.text")] == [(283, "user_trap", 0)]

    arch = extract(volume, "/asm-test/arch.o")
    arch_code = contents(arch, sections(arch)[".text"])
    assert struct.pack("<I", 0xD53BE020) in arch_code  # MRS X0, CNTPCT_EL0
    assert struct.pack("<I", 0xD508871F) in arch_code  # TLBI VMALLE1


def main():
    volume = subprocess.check_output(["docker", "volume", "create"], text=True).strip()
    try:
        guest_build(volume)
        inspect_objects(volume)
    finally:
        subprocess.run(["docker", "volume", "rm", volume], check=True, stdout=subprocess.DEVNULL)
    print("Native assembly, mixed linking and execution, and kernel vector objects passed.")


if __name__ == "__main__":
    main()
