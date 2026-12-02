"""Install a guest-built kernel and userland, then roll back a shell that exits before reading."""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import uuid

from kernel_build import disk_status
from milestones import edit
from native_tools import extract
from rename_recovery import checkpoint_fault, cut_power
from shell_tools import IMAGE, boot
from userland_build import mark_shell

ROOT = Path(__file__).resolve().parents[1]
BANNER = "Solin | ARM64 system release"
HELP = "guest-built release shell"
CORE = ("init", "sh", "cat", "wc", "ls", "echo", "uname")


def install(sh, kernel):
    report = sh(f"release-install {kernel} /ubuild/bin", timeout=60)
    assert "staged" in report.lower(), report


def good_release(volume):
    with boot(volume) as sh:
        assert sh("write /release-note keep-me") == ""
        assert sh("cat /boot/kernel-a.elf > /factory.elf") == ""
        assert sh("cc --user /user/hello.c -o /bin/local-hello") == ""
        assert sh("rm /kernel/banner.h") == ""
        edit(sh, "/kernel/banner.h", f'#define SOLIN_BANNER "{BANNER}"\n')
        mark_shell(sh, HELP)
        report = sh("build-kernel", timeout=180)
        assert report.splitlines()[-1] == "ld /kbuild/solin.elf", report
        report = sh("build-userland", timeout=180)
        assert "failed" not in report.lower(), report
        assert HELP in sh("/ubuild/bin/sh -c help")
        assert HELP not in sh("help")
        # Legacy disks can contain user files at names now reserved for releases.
        assert sh("write /boot/.release-live ordinary") == ""
        assert "Booting confirmed kernel." in sh("reboot")
        refused = sh("release-install /kbuild/solin.elf /ubuild/bin")
        assert "staged" not in refused.lower() and sh("cat /boot/.release-live") == "ordinary\n"
        assert sh("rm /boot/.release-live") == ""
        assert sh("mkdir /boot/release-a") == ""
        assert sh("write /boot/release-a/keep unrelated") == ""
        refused = sh("release-install /kbuild/solin.elf /ubuild/bin")
        assert "staged" not in refused.lower() and sh("cat /boot/release-a/keep") == "unrelated\n"
        assert sh("rm /boot/release-a/keep") == sh("rm /boot/release-a") == ""
        install(sh, "/kbuild/solin.elf")
        # A pending release cannot displace the current shell or accept a second install.
        assert HELP not in sh("help")
        duplicate = sh("release-install /kbuild/solin.elf /ubuild/bin")
        assert "staged" not in duplicate.lower(), duplicate
    assert "pending B" in disk_status(volume)
    with boot(volume) as sh:
        assert "Booting trial release." in sh.startup and BANNER in sh.startup, sh.startup
        response = sh("help")
        assert HELP in response, (sh.startup, response)
        assert sh("echo from-release | cat | grep release | wc -l") == "1\n"
        assert sh("cd /bin") == "" and sh("./local-hello") == "Hello from user mode!\n"
        assert sh("cat /release-note") == "keep-me\n"
        reboot = sh("reboot", timeout=30)
        assert BANNER in reboot and "confirmed" in reboot.lower(), reboot
        assert HELP in sh("help")
    assert "confirmed B" in disk_status(volume)
    for name in CORE:
        assert extract(volume, "/bin/" + name) == extract(volume, "/ubuild/bin/" + name), name
    assert extract(volume, "/boot/kernel-b.elf") == extract(volume, "/kbuild/solin.elf")


def rollback(volume):
    with boot(volume) as sh:
        # Keep a local edit to the current release and verify that retry/rollback restores it.
        assert sh("cc --user /user/hello.c -o /bin/ed") == ""
        assert sh("ed") == "Hello from user mode!\n"
        assert sh("mv /ubuild/bin/wc /saved-wc") == ""
        rejected = sh("release-install /factory.elf /ubuild/bin")
        assert rejected and "staged" not in rejected.lower(), rejected
        assert HELP in sh("help") and sh("echo still-live | wc -l") == "1\n"
        assert sh("mv /saved-wc /ubuild/bin/wc") == ""
        assert sh("write /exit.c int main(void) { return 7; }") == ""
        assert sh("cc --user /exit.c -o /ubuild/bin/sh") == ""
        assert sh("cc --user /exit.c -o /ubuild/bin/cat") == ""
        install(sh, "/factory.elf")
        result = sh("reboot", timeout=60)
        assert "trial" in result.lower() and "falling back" in result.lower() and BANNER in result, result
        assert HELP in sh("help") and sh("cat /release-note") == "keep-me\n"
        assert sh("ed") == sh("local-hello") == "Hello from user mode!\n"
        assert "consistent" in sh("fsck")
    assert "confirmed B" in disk_status(volume)


def interrupted_activation(volume):
    # The loader has already persisted ATTEMPTED when it publishes /bin and
    # the active-userland marker together. Power off on that checkpoint write.
    with boot(volume) as sh:
        install(sh, "/factory.elf")
    with tempfile.TemporaryDirectory() as tmp:
        config = Path(os.path.realpath(tmp)) / "release-fault.cfg"
        checkpoint_fault(config)
        cut_power(volume, config, during_boot=True)
    assert "attempted" in disk_status(volume)
    with boot(volume) as sh:
        assert "Falling back." in sh.startup and BANNER in sh.startup, sh.startup
        assert HELP in sh("help") and sh("cat /release-note") == "keep-me\n"
        assert sh("ed") == "Hello from user mode!\n"
        assert "consistent" in sh("fsck")
    assert "confirmed B" in disk_status(volume)


def regressions(volume):
    # Snapshot the powered-off, confirmed guest. Every existing suite gets its own
    # volume copy with the release-built init, shell, core utilities, and kernel.
    tag = "solin-system-test-" + uuid.uuid4().hex
    with tempfile.TemporaryDirectory() as tmp:
        subprocess.run(["docker", "run", "--rm", "-v", volume + ":/source:ro",
                        "-v", os.path.realpath(tmp) + ":/out", "--entrypoint", "cp",
                        IMAGE, "--sparse=always", "/source/solin.img", "/out/solin.img"], check=True)
        (Path(tmp) / "Dockerfile").write_text("ARG BASE=solin-vm\nFROM ${BASE}\nCOPY solin.img /data/solin.img\n")
        subprocess.run(["docker", "build", "--platform", "linux/arm64", "-t", tag, "--build-arg",
                        "BASE=" + IMAGE, tmp], check=True)
    env = dict(os.environ, SOLIN_TEST_IMAGE=tag)
    try:
        for name in ("shell_tools", "milestones", "streams", "native_tools", "project_fs", "rename_recovery",
                     "native_assembler"):
            subprocess.run([sys.executable, str(ROOT / "tests" / (name + ".py"))], env=env, check=True)
    finally:
        subprocess.run(["docker", "image", "rm", tag], check=True, stdout=subprocess.DEVNULL)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--regressions", action="store_true", help="run existing suites on the matched release")
    args = parser.parse_args()
    volume = subprocess.check_output(["docker", "volume", "create"], text=True).strip()
    try:
        good_release(volume)
        if args.regressions:
            regressions(volume)
        rollback(volume)
        interrupted_activation(volume)
        print("Matched release cold boot, core command activation, failed trial rollback and shared files passed.")
    finally:
        subprocess.run(["docker", "volume", "rm", volume], check=True, stdout=subprocess.DEVNULL)
