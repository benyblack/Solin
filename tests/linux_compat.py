"""Compare ordinary GNU Linux ARM64 executables on Linux and Solin."""
import hashlib
from pathlib import Path
import struct
import subprocess
import tempfile

from shell_tools import IMAGE, boot


ROOT = Path(__file__).resolve().parents[1]
DOCKER = ["docker", "run", "--rm", "--platform", "linux/arm64", "--network", "none"]
HELLO = b"Hello from Linux\n"
PAYLOAD = b"a" * 8192
PROCESS_CHECK = b"Linux process checks passed.\n"
PROC_CHECK = "Proc descriptor checks passed.\n"
RNG_CHECK = "Linux random bytes and startup entropy passed.\n"


def build_fixtures(directory):
    toolchain = subprocess.check_output(
        ["docker", "build", "--platform", "linux/arm64", "--target", "build", "--quiet", ROOT],
        text=True,
    ).strip()
    subprocess.run(
        DOCKER + ["-v", f"{directory}:/proof", "-v", f"{ROOT / 'tests'}:/fixtures:ro",
                  "-w", "/proof", toolchain, "sh", "-ec", """
        as -o hello.o /fixtures/linux_hello.S
        ld -static -o linux-hello hello.o
        ld -static -pie --no-dynamic-linker -o static-pie hello.o
        ld --dynamic-linker /lib/ld-linux-aarch64.so.1 -o linux-dynamic hello.o -lc
        as -o startup.o /fixtures/linux_startup.S
        ld -static -Ttext-segment=0x200000 -z separate-code -o linux-startup startup.o
        as -o process.o /fixtures/linux_process.S
        ld -static -Ttext-segment=0x200000 -z separate-code -o linux-process process.o
        as -o vm.o /fixtures/linux_vm.S
        ld -static -Ttext-segment=0x200000 -z separate-code -o linux-vm vm.o
        for fixture in proc rng; do
            gcc -O1 -Wall -Wextra -Werror -fno-builtin -mgeneral-regs-only -ffreestanding \
                -fno-stack-protector -static -nostdlib -no-pie \
                -Wl,-Ttext-segment=0x200000,-z,separate-code -o "linux-$fixture" "/fixtures/linux_$fixture.c"
        done

        status=0
        ./linux-hello > linux-hello.out || status=$?
        test "$status" -eq 7
        status=0
        ./linux-startup x > linux-startup.out || status=$?
        test "$status" -eq 11
        ./linux-process > linux-process.out
    """], check=True,
    )


def install(volume, directory, name):
    return subprocess.run(
        DOCKER + ["-v", volume + ":/data", "-v", f"{directory}:/proof:ro", IMAGE,
                  "install", name, "/proof/" + name],
        capture_output=True,
    )


def extract(volume, path):
    return subprocess.check_output(
        DOCKER + ["-v", volume + ":/data", "--entrypoint", "disktool", IMAGE,
                  "extract", "/data/solin.img", path],
    )


def make_invalid_interpreter_path(directory):
    image = bytearray((directory / "linux-dynamic").read_bytes())
    phoff, = struct.unpack_from("<Q", image, 32)
    phentsize, phnum = struct.unpack_from("<HH", image, 54)
    for i in range(phnum):
        offset = phoff + i * phentsize
        kind, _, file_offset = struct.unpack_from("<IIQ", image, offset)
        if kind == 3:  # PT_INTERP
            image[file_offset] = ord(".")
            (directory / "relative-interpreter").write_bytes(image)
            return
    raise AssertionError("Linux dynamic fixture has no interpreter")


def check_solin(volume, directory):
    for name in ("linux-hello", "linux-startup", "linux-process", "linux-vm", "linux-dynamic",
                 "linux-proc", "linux-rng"):
        result = install(volume, directory, name)
        assert result.returncode == 0, (name, result.stderr)
        assert extract(volume, name) == (directory / name).read_bytes(), name

    for name in ("static-pie", "truncated", "relative-interpreter"):
        result = install(volume, directory, name)
        assert result.returncode == 1, (name, result.returncode, result.stderr)
        assert b"Unsupported executable" in result.stderr, (name, result.stderr)

    with boot(volume) as shell:
        assert shell("run /linux-dynamic") == "File not found.\n"
        assert shell("./linux-hello") == HELLO.decode()
        assert shell("run linux-hello") == HELLO.decode() + "Program exited with status 7\n"
        assert shell("./linux-hello > hello.out") == ""
        assert shell("./linux-hello | cat") == HELLO.decode()
        assert shell("run linux-startup x > startup.out") == "Program exited with status 11\n"
        assert shell("./linux-startup x | cat > pipe.out") == ""
        assert shell("./linux-process") == (directory / "linux-process.out").read_text()
        assert shell("run linux-vm") == "Linux memory mapping and SIMD checks passed.\n"
        assert shell("run linux-proc") == PROC_CHECK
        assert shell("run linux-rng") == RNG_CHECK
        assert shell("run hello") == "Hello from user mode!\n"

        assert shell("pkg build linuxhello 1.0 /linux-hello /linux.spkg") == ""
        assert shell("pkg install /linux.spkg") == "Installed linuxhello 1.0.\n"

    with boot(volume) as shell:
        assert shell("run /bin/linuxhello") == HELLO.decode() + "Program exited with status 7\n"
    assert extract(volume, "/bin/linuxhello") == (directory / "linux-hello").read_bytes()
    assert extract(volume, "hello.out") == (directory / "linux-hello.out").read_bytes() == HELLO
    assert extract(volume, "startup.out") == (directory / "linux-startup.out").read_bytes() == PAYLOAD
    assert extract(volume, "pipe.out") == PAYLOAD


def main():
    with tempfile.TemporaryDirectory(prefix="solin-linux-") as temp:
        directory = Path(temp).resolve()
        build_fixtures(directory)
        make_invalid_interpreter_path(directory)
        assert (directory / "linux-process.out").read_bytes() == PROCESS_CHECK
        hello = (directory / "linux-hello").read_bytes()
        (directory / "truncated").write_bytes(hello[:80])
        volume = subprocess.check_output(["docker", "volume", "create"], text=True).strip()
        try:
            check_solin(volume, directory)
        finally:
            subprocess.run(["docker", "volume", "rm", volume], check=True, stdout=subprocess.DEVNULL)
    print(f"Linux ARM64 hello SHA-256 {hashlib.sha256(hello).hexdigest()}")
    print("Unchanged Linux executables matched Linux stdout and exit status on Solin.")


if __name__ == "__main__":
    main()
