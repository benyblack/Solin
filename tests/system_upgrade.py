"""Upgrade a previous Solin disk and rebuild a matched release from its preserved sources."""
import argparse
import subprocess

from shell_tools import IMAGE, boot
import shell_tools


def image_digest(volume, name):
    return subprocess.check_output([
        "docker", "run", "--rm", "-v", volume + ":/data:ro", "--entrypoint",
        "sha256sum", IMAGE, "/data/" + name,
    ], text=True).split()[0]


def upgrade(old_image, occupied_slots=False):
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
            had_pkg = "pkg" in sh("ls /bin").splitlines()
            if had_pkg:
                assert sh("cc --user /user/greet.c -o /old.elf") == ""
                assert sh("pkg build greet 1.0 /old.elf /old.spkg") == ""
                assert sh("pkg install /old.spkg") == "Installed greet 1.0.\n"
            had_ping = "ping" in sh("ls /bin").splitlines()
            if had_ping:
                assert sh("rm /bin/ping") == ""
        old_release = int(subprocess.check_output([
            "docker", "run", "--rm", "-v", volume + ":/data:ro", "--entrypoint",
            "disktool", IMAGE, "release", "/data/solin.img",
        ], text=True))
        if occupied_slots:
            subprocess.run([
                "docker", "run", "--rm", "-v", volume + ":/data", "--entrypoint",
                "disktool", old_image, "boot-install", "/data/solin.img", "/solin.elf",
            ], check=True)
            with boot(volume) as sh:
                assert "Booting trial kernel." in sh.startup, sh.startup
            state = subprocess.check_output([
                "docker", "run", "--rm", "-v", volume + ":/data:ro", "--entrypoint",
                "disktool", IMAGE, "boot-status", "/data/solin.img",
            ], text=True)
            assert state.strip() == "confirmed B", state
        original = image_digest(volume, "solin.img")
        shell_tools.IMAGE = IMAGE
        with boot(volume) as sh:
            if old_release < 55:
                assert "Booting trial kernel." in sh.startup, sh.startup
            if old_release in (26, 27, 28, 29, 30, 31):
                assets = (("desktop.elf", "/bin/desktop"), ("terminal.elf", "/bin/terminal"),
                          ("editor.elf", "/bin/editor"), ("user/editor.c", "/user/editor.c"),
                          ("user/terminal.c", "/user/terminal.c"))
                for source, installed in assets:
                    expected = subprocess.check_output([
                        "docker", "run", "--rm", "--entrypoint", "sha256sum",
                        IMAGE, "/usr/share/solin/" + source,
                    ], text=True).split()[0]
                    assert sh("pkg digest " + installed).strip() == expected, installed
            if old_release in (32, 33, 34, 35, 36, 37, 40, 48, 49, 50, 51, 52, 53, 54):
                expected = subprocess.check_output(["docker", "run", "--rm", "--entrypoint", "sha256sum",
                                                    IMAGE, "/usr/share/solin/kernel/user.c"], text=True).split()[0]
                assert sh("pkg digest /kernel/user.c").strip() == expected
            if old_release == 34:
                for source, installed in (("editor.elf", "/bin/editor"),
                                          ("user/editor_sftp.h", "/user/editor_sftp.h"),
                                          ("kernel/local_rights.h", "/kernel/local_rights.h")):
                    expected = subprocess.check_output(
                        ["docker", "run", "--rm", "--entrypoint", "sha256sum", IMAGE,
                         "/usr/share/solin/" + source], text=True).split()[0]
                    assert sh("pkg digest " + installed).strip() == expected, installed
            if old_release in (35, 36, 37):
                programs = ("desktop", "xserver")
                if old_release == 35:
                    programs += ("build-kernel",)
                for program in programs:
                    expected = subprocess.check_output(
                        ["docker", "run", "--rm", "--entrypoint", "sha256sum", IMAGE,
                         "/usr/share/solin/" + program + ".elf"], text=True).split()[0]
                    assert sh("pkg digest /bin/" + program).strip() == expected, program
            if old_release in (38, 39, 41):
                assets = (("xserver.elf", "/bin/xserver"), ("user/xserver.c", "/user/xserver.c"))
                sources = ("kernel/window.c", "include/window_abi.h") if old_release in (38, 41) else (
                    "kernel/store.c", "kernel/user.c")
                for source, installed in assets + tuple((path, "/" + path) for path in sources):
                    expected = subprocess.check_output(
                        ["docker", "run", "--rm", "--entrypoint", "sha256sum", IMAGE,
                         "/usr/share/solin/" + source], text=True).split()[0]
                    assert sh("pkg digest " + installed).strip() == expected, installed
            if old_release in (42, 43):
                for source, installed in (("desktop.elf", "/bin/desktop"),
                                          ("xserver.elf", "/bin/xserver"),
                                          ("include/api.h", "/include/api.h")):
                    expected = subprocess.check_output(
                        ["docker", "run", "--rm", "--entrypoint", "sha256sum",
                         IMAGE, "/usr/share/solin/" + source], text=True).split()[0]
                    assert sh("pkg digest " + installed).strip() == expected, installed
            if old_release in (48, 49, 51):
                programs = ("editor", "desktop") if old_release == 51 else ("editor",)
                for program in programs:
                    expected = subprocess.check_output([
                        "docker", "run", "--rm", "--entrypoint", "sha256sum",
                        IMAGE, f"/usr/share/solin/{program}.elf",
                    ], text=True).split()[0]
                    assert sh(f"pkg digest /bin/{program}").strip() == expected
            assert sh("cat /upgrade-note") == "original\n"
            assert sh("cat /kernel/banner.h").strip() == '#define SOLIN_BANNER "Saved banner"'
            assert "File not found" in sh("cat /bin/ed")
            assert sh("cc /cc.c /cc2", timeout=120) == ""
            assert sh("/cc2 --user /user/ls.c -o /ls") == ""
            assert sh("/ls -l /upgrade-note") == sh("ls -l /upgrade-note")
            assert {"pkg", "fetch", "svc", "svcd", "health", "greet-web", "breakout"} <= set(sh("ls /bin").splitlines())
            assert sh("cat /etc/solin/apps/breakout.app").splitlines() == ["Breakout", "native", "/bin/breakout"]
            assert sh("svc list") == "No services installed.\n"
            if had_pkg:
                assert sh("pkg list") == "greet 1.0\n" and sh("greet") == "greet 1.0\n"
                assert sh("cc --user /user/greet-file.c -o /greet.elf") == ""
                assert sh("echo upgraded > /message.txt") == ""
                assert sh("pkg build /user/greet.manifest /new.spkg") == ""
                assert sh("pkg install /new.spkg") == "Installed greet 2.0.\n"
                assert sh("greet") == "upgraded\n"
            if had_ping:
                assert "ping" not in sh("ls /bin").splitlines()
            assert sh("cat /etc/network.conf") == "static 10.0.0.81 255.255.255.0\n"
            assert sh("lookup 10.0.0.81") == "10.0.0.81\n"
            assert sh("netstat") == "eth0 unavailable\n"
            assert "No network interface" in sh("ifconfig")
            assert "Userland staged" in sh("build-userland", timeout=180)
            report = sh("build-kernel", timeout=180)
            assert "ld /kbuild/solin.elf" in report, report
            report = sh("release-install /kbuild/solin.elf /ubuild/bin", timeout=60)
            assert "staged" in report, report
            report = sh("reboot", timeout=45)
            assert "Saved banner" in report and "Booting trial release." in report, report
            assert sh("cat /upgrade-note") == "original\n" and "consistent" in sh("fsck")
        if old_release < 16:
            assert image_digest(volume, "solin-before-v16.img") == original
        if occupied_slots and old_release < 55:
            backup = {25: "solin-before-v26.img", 26: "solin-before-v28.img",
                      27: "solin-before-v28.img", 28: "solin-before-v29.img",
                      29: "solin-before-v30.img", 30: "solin-before-v32.img",
                      31: "solin-before-v32.img", 32: "solin-before-v33.img",
                      33: "solin-before-v34.img", 34: "solin-before-v35.img",
                      35: "solin-before-v36.img", 36: "solin-before-v37.img",
                      37: "solin-before-v38.img", 38: "solin-before-v39.img",
                      39: "solin-before-v40.img", 40: "solin-before-v41.img",
                      41: "solin-before-v42.img", 42: "solin-before-v44.img",
                      43: "solin-before-v44.img", 44: "solin-before-v46.img",
                      45: "solin-before-v46.img", 46: "solin-before-v49.img",
                      47: "solin-before-v49.img", 48: "solin-before-v49.img",
                      49: "solin-before-v51.img", 50: "solin-before-v51.img",
                      51: "solin-before-v52.img", 52: "solin-before-v53.img",
                      53: "solin-before-v54.img", 54: "solin-before-v55.img"}.get(old_release, "solin-before-v25.img")
            assert image_digest(volume, backup) == original
    finally:
        shell_tools.IMAGE = IMAGE
        subprocess.run(["docker", "volume", "rm", volume], check=True, stdout=subprocess.DEVNULL)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("old_image")
    parser.add_argument("--occupied-slots", action="store_true",
                        help="Also populate and confirm slot B before upgrading")
    args = parser.parse_args()
    upgrade(args.old_image, args.occupied_slots)
    print("Disk upgrade preserved edits, deletion, and data, then built and booted a matched release.")
