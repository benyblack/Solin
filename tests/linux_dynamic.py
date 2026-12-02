"""Run a Linux compiler's untouched PIE, its shared libraries, and stock BusyBox in Solin."""
import hashlib
from pathlib import Path
import subprocess
import tempfile

from linux_compat import DOCKER, extract
from shell_tools import IMAGE, boot
from system_release import install as install_release

TESTS = Path(__file__).resolve().parent
LOADER = "ld-musl-aarch64.so.1"
PIPELINE = "/bin/busybox cat /samples/input | /bin/busybox wc -c"


def import_file(volume, directory, source, dest, executable=False):
    subprocess.run(DOCKER + ["-v", volume + ":/data", "-v", f"{directory}:/proof:ro",
                             IMAGE, "install" if executable else "install-file",
                             dest, "/proof/" + source], check=True)


def check_busybox(sh, directory):
    assert sh("busybox ls -1 --color=never /samples") == (directory / "ls.out").read_text()
    assert sh("busybox cat /samples/input > /copy") == ""
    expected = (directory / "count.out").read_text()
    assert expected == str((directory / "input").stat().st_size) + "\n"
    assert sh(f"busybox sh -c '{PIPELINE}'") == expected
    assert sh("busybox sh -c 'busybox cat /samples/input | busybox wc -c'") == expected
    assert sh("run /bin/busybox sh -c '/bin/busybox cat /missing'").endswith(
        "Program exited with status 1\n")
    assert sh("run /bin/busybox sh -c 'exit 23'") == "Program exited with status 23\n"


def check(volume, directory):
    with boot(volume) as sh:
        assert sh("mkdir /lib") == ""
        assert sh("mkdir /samples") == ""
    import_file(volume, directory, "dhello", "/bin/dhello", True)
    with boot(volume) as sh:
        missing = sh("run /bin/dhello")
        assert "not found" in missing.lower(), missing
    import_file(volume, directory, LOADER, "/lib/" + LOADER)
    with boot(volume) as sh:
        missing = sh("run /bin/dhello")
        assert "libgreet.so" in missing and "Program exited with status 127" in missing, missing
    for name, dest in [("libgreet1.so", "/lib/libgreet.so"), ("libgreet2.so", "/lib/next.so"),
                       ("input", "/samples/input")]:
        import_file(volume, directory, name, dest)
    import_file(volume, directory, "busybox", "/bin/busybox", True)
    digest = hashlib.sha256((directory / "dhello").read_bytes()).hexdigest()
    status = "Program exited with status 7\n"
    with boot(volume) as sh:
        assert sh("run /bin/dhello") == (directory / "greet1.out").read_text() + status
        assert sh("pkg digest /bin/dhello") == digest + "\n"
        assert sh("mv /lib/next.so /lib/libgreet.so") == ""
        assert sh("run /bin/dhello") == (directory / "greet2.out").read_text() + status
        assert sh("pkg digest /bin/dhello") == digest + "\n"
        assert sh("run /bin/busybox sh -c 'exec /bin/dhello'") == (directory / "greet2.out").read_text() + status
        check_busybox(sh, directory)
        assert "ld /kbuild/solin.elf" in sh("build-kernel", timeout=240)
        assert "Userland staged" in sh("build-userland", timeout=240)
        install_release(sh, "/kbuild/solin.elf")
    with boot(volume) as sh:
        assert "Booting trial release." in sh.startup
        assert sh("run /bin/dhello") == (directory / "greet2.out").read_text() + status
        check_busybox(sh, directory)
        assert "consistent" in sh("fsck")
    for path, name in [("/bin/dhello", "dhello"), ("/bin/busybox", "busybox"),
                       ("/lib/" + LOADER, LOADER), ("/lib/libgreet.so", "libgreet2.so"),
                       ("/copy", "input")]:
        assert extract(volume, path) == (directory / name).read_bytes(), path
    print(f"Library replacement kept dhello SHA-256 {digest}.")
    print("Stock ARM64 BusyBox matched Linux on both the factory and Solin-built kernels.")


def main():
    with tempfile.TemporaryDirectory(prefix="solin-musl-") as temp:
        directory = Path(temp).resolve()
        subprocess.run(["docker", "build", "--platform", "linux/arm64", "-f",
                        TESTS / "linux_dynamic.Dockerfile", "--output", f"type=local,dest={directory}",
                        TESTS], check=True)
        volume = subprocess.check_output(["docker", "volume", "create"], text=True).strip()
        try:
            check(volume, directory)
        finally:
            subprocess.run(["docker", "volume", "rm", volume], check=True, stdout=subprocess.DEVNULL)


if __name__ == "__main__":
    main()
