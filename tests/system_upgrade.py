"""Upgrade a milestone-12, milestone-15, milestone-18, milestone-21 or milestone-24 disk using the new image. Pass the previous Docker image as argv[1]."""
import argparse
import subprocess

from shell_tools import IMAGE, boot
import shell_tools


def upgrade(old_image):
    volume = subprocess.check_output(["docker", "volume", "create"], text=True).strip()
    try:
        shell_tools.IMAGE = old_image
        with boot(volume) as sh:
            assert sh("write /upgrade-note original") == ""
            assert sh("write /kernel/banner.h " + '#define SOLIN_BANNER "Saved banner"') == ""
            assert sh("rm /bin/ed") == ""
            if "etc/" not in sh("ls /").splitlines():
                assert sh("mkdir /etc") == ""
            assert sh("write /etc/network.conf static 10.0.0.81 255.255.255.0") == ""
            had_ping = "ping" in sh("ls /bin").splitlines()
            if had_ping:
                assert sh("rm /bin/ping") == ""
        shell_tools.IMAGE = IMAGE
        with boot(volume) as sh:
            assert "Booting trial kernel." in sh.startup, sh.startup
            assert sh("cat /upgrade-note") == "original\n"
            assert sh("cat /kernel/banner.h").strip() == '#define SOLIN_BANNER "Saved banner"'
            assert "File not found" in sh("cat /bin/ed")
            assert sh("cc /cc.c /cc2", timeout=120) == ""
            assert sh("/cc2 --user /user/ls.c -o /ls") == ""
            assert sh("/ls -l /upgrade-note") == sh("ls -l /upgrade-note")
            assert {"pkg", "fetch"} <= set(sh("ls /bin").splitlines())
            if had_ping:
                assert "ping" not in sh("ls /bin").splitlines()
            assert sh("cat /etc/network.conf") == "static 10.0.0.81 255.255.255.0\n"
            assert sh("lookup 10.0.0.81") == "10.0.0.81\n"
            assert sh("netstat") == "eth0 unavailable\n"
            assert "No network interface" in sh("ifconfig")
            assert "Userland staged" in sh("build-userland", timeout=180)
            assert "ld /kbuild/solin.elf" in sh("build-kernel", timeout=180)
            report = sh("release-install /kbuild/solin.elf /ubuild/bin", timeout=60)
            assert "staged" in report, report
            report = sh("reboot", timeout=45)
            assert "Saved banner" in report and "Booting trial release." in report, report
            assert sh("cat /upgrade-note") == "original\n" and "consistent" in sh("fsck")
    finally:
        shell_tools.IMAGE = IMAGE
        subprocess.run(["docker", "volume", "rm", volume], check=True, stdout=subprocess.DEVNULL)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("old_image")
    upgrade(parser.parse_args().old_image)
    print("Disk upgrade preserved edits, deletion, and data, then built and booted a matched release.")
