"""Rebuild Solin in Solin, boot it in another VM, and exercise automatic rollback."""
import argparse
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import uuid

from milestones import edit
from native_tools import elf, extract
from shell_tools import IMAGE, boot

ROOT = Path(__file__).resolve().parents[1]
BANNER = 'Solin | ARM64 rebuilt in the guest'


def disk_status(volume):
    return subprocess.check_output([
        "docker", "run", "--rm", "-v", volume + ":/data:ro", "--entrypoint", "disktool",
        IMAGE, "boot-status", "/data/solin.img",
    ], text=True).strip()


def build_and_boot(volume):
    units = (ROOT / "kernel/units").read_text().split()
    actual_kernel_units = {str(path.relative_to(ROOT)) for path in (ROOT / "kernel").iterdir()
                           if path.suffix in (".c", ".S")}
    assert actual_kernel_units == {unit for unit in units if unit.startswith("kernel/")}
    with boot(volume) as sh:
        assert sh("write /kept persistent") == ""
        assert sh("rm /kernel/banner.h") == ""
        edit(sh, "/kernel/banner.h", f'#define SOLIN_BANNER "{BANNER}"\n')
        report = sh("build-kernel", timeout=180)
        expected = [("as" if u.endswith(".S") else "cc") + " /" + u for u in units]
        assert report.splitlines() == expected + ["ld /kbuild/solin.elf"], report
        edit(sh, "/invalid.c", "int broken( {\n")
        assert sh("cat /kbuild/memory.o > /saved.o") == ""
        assert sh("cc --kernel -c /invalid.c -o /kbuild/memory.o") != ""
        assert sh("kernel-install /kbuild/solin.elf") == "Kernel staged for trial on the next boot.\n"
    assert disk_status(volume) == "pending B (confirmed A)"
    # Cold-start a different QEMU process. Require evidence that the disk trial
    # actually ran; the factory kernel has a different banner.
    with boot(volume) as sh:
        assert sh("cat /kept") == "persistent\n"
        assert sh("echo rebuilt | wc -l") == "1\n"
        report = sh("reboot", timeout=30)
        assert BANNER in report and "Booting confirmed kernel." in report, report
    assert disk_status(volume) == "confirmed B"
    objlist = ["/kbuild/" + Path(unit).stem + ".o" for unit in units]
    assert extract(volume, "/kbuild/objects").decode().splitlines() == objlist
    assert extract(volume, "/saved.o") == extract(volume, "/kbuild/memory.o")
    for path in objlist:
        elf(extract(volume, path), 1)
    image = extract(volume, "/kbuild/solin.elf")
    elf(image, 2)
    assert extract(volume, "/boot/kernel-b.elf") == image
    assert BANNER.encode() in image
    assert struct.unpack_from("<Q", image, 24)[0] == 0x40080000
    return image


def rollback(volume):
    with boot(volume) as sh:
        # Replacing the staged file through ordinary filesystem calls must
        # affect the loader. It must fall back before entering the bad image.
        assert "staged for trial" in sh("kernel-install /kbuild/solin.elf")
        assert sh("write /boot/kernel-a.elf damaged") == ""
        result = sh("reboot", timeout=30)
        assert "Trial kernel unavailable. Falling back." in result and BANNER in result, result
        assert "Invalid Solin ARM64 kernel ELF" in sh("kernel-install /kept")
        edit(sh, "/stalled.S", ".section .text.boot, \"ax\"\n.global _start\n_start:\n    wfi\n    b _start\n")
        assert sh("as /stalled.S /stalled.o") == ""
        assert sh("ld -k /stalled.elf /stalled.o") == ""
        assert "staged for trial" in sh("kernel-install /stalled.elf")
        result = sh("reboot", timeout=45)
        for text in ("Booting trial kernel.", "Trial kernel did not reach the shell. Falling back.",
                     "Booting confirmed kernel.", BANNER):
            assert text in result, result
        assert sh("cat /kept") == "persistent\n"
        assert "consistent" in sh("fsck")
    assert disk_status(volume) == "confirmed B"


def regressions(image):
    # Put only the guest-built kernel in a fresh boot area. Each suite creates
    # its own disk from this image, including the rename power-cut test.
    tag = "solin-guest-test-" + uuid.uuid4().hex
    with tempfile.TemporaryDirectory() as workspace:
        path = Path(workspace)
        (path / "kernel.elf").write_bytes(image)
        (path / "Dockerfile").write_text(
            "ARG BASE=solin-vm\nFROM ${BASE}\nCOPY kernel.elf /solin.elf\n"
            "RUN disktool create /tmp/factory.img && solin-seed /tmp/factory.img && "
            "disktool boot-seed /tmp/factory.img /solin.elf && mv /tmp/factory.img /data/solin.img\n")
        subprocess.run(["docker", "build", "--platform", "linux/arm64", "--build-arg",
                        "BASE=" + IMAGE, "-t", tag, workspace], check=True)
    env = dict(os.environ, SOLIN_TEST_IMAGE=tag)
    try:
        for test in ("shell_tools", "milestones", "streams", "native_tools", "project_fs",
                     "rename_recovery", "native_assembler"):
            subprocess.run([sys.executable, str(ROOT / "tests" / (test + ".py"))], env=env, check=True)
    finally:
        subprocess.run(["docker", "image", "rm", tag], check=True, stdout=subprocess.DEVNULL)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--regressions", action="store_true", help="run existing suites on the rebuilt kernel")
    args = parser.parse_args()
    volume = subprocess.check_output(["docker", "volume", "create"], text=True).strip()
    try:
        binary = build_and_boot(volume)
        rollback(volume)
        print("Guest kernel build, cold boot, confirmation, and automatic rollback passed.", flush=True)
        if args.regressions:
            regressions(binary)
    finally:
        subprocess.run(["docker", "volume", "rm", volume], check=True, stdout=subprocess.DEVNULL)
