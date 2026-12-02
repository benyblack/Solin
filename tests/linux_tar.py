"""Extract an archive with stock GNU tar and compare against ARM64 Linux."""
import hashlib
import os
from pathlib import Path
import subprocess
import tempfile

from linux_compat import DOCKER, extract
from linux_dynamic import import_file
from kernel_build import disk_status
from shell_tools import IMAGE, boot


ROOT = Path(__file__).resolve().parents[1]


def build(dockerfile, context, output):
    subprocess.run(["docker", "build", "--platform", "linux/arm64", "-f",
                    str(context / dockerfile), "--output", f"type=local,dest={output}",
                    str(context)], check=True)


def check(volume, assets, fixtures):
    with boot(volume) as shell:
        assert shell("mkdir /work") == ""
        assert shell("write /work/existing retained") == ""
        output = shell("pkg build fixture 1.0 /hello /fixture.spkg")
        assert output == "", output
        assert shell("pkg install /fixture.spkg") == "Installed fixture 1.0.\n"
    existing = extract(volume, "/work/existing")
    subprocess.run(DOCKER + ["-v", volume + ":/data", "-v", f"{assets}:/linux-apps:ro",
                             IMAGE, "install-tar"], check=True)
    import_file(volume, fixtures, "tools.tar", "/work/tools.tar")
    import_file(volume, fixtures, "check-tar", "/bin/check-tar", True)
    expected_tar = hashlib.sha256((assets / "bin/tar").read_bytes()).hexdigest() + "\n"
    expected_greet = (fixtures / "greet.out").read_text()
    expected_metadata = (fixtures / "metadata.out").read_text()

    def verify(shell):
        output = shell("run /bin/check-tar")
        assert output == expected_metadata, output
        for path in ("tools/greet", "tools/nested/greet"):
            output = shell("run " + path)
            assert output == expected_greet, (path, output)
        assert shell("run native/hello") == "Hello from user mode!\n"
        assert "consistent" in shell("fsck")

    with boot(volume) as shell:
        assert shell("pkg digest /bin/tar") == expected_tar
        assert shell("cd /work") == ""
        output = shell("tar -xpf tools.tar")
        assert output == "", output
        assert shell("mkdir native") == ""
        output = shell("tar -cf native.tar -C / hello")
        assert output == "", output
        output = shell("tar -xpf native.tar -C native")
        assert output == "", output
        verify(shell)
        output = shell("run /bin/check-tar mutations")
        assert output == "File and protected path checks passed.\n", output
        assert shell("rm empty-link/") == "Not a directory.\n"
        assert shell("cd ordinary-dir") == "" and shell("cd ..") == ""
        output = shell("run tools/nested/greet-data")
        assert "not executable" in output.lower(), output
        assert shell("cat existing") == "retained\n"
        assert shell("run /bin/fixture") == "Hello from user mode!\n"
    confirmed = disk_status(volume).split()
    assert confirmed in (["confirmed", "A"], ["confirmed", "B"]), confirmed
    kernel = f"/boot/kernel-{confirmed[1].lower()}.elf"
    with boot(volume) as shell:
        assert shell("cd /work") == ""
        verify(shell)
        assert "Userland staged" in shell("build-userland", timeout=240)
        output = shell(f"release-install {kernel} /ubuild/bin")
        assert "staged" in output.lower(), output
    with boot(volume) as shell:
        assert "Booting trial release." in shell.startup, shell.startup
        assert shell("cd /work") == ""
        output = shell("run /bin/check-tar boot-protection")
        assert output == "Managed boot path checks passed.\n", output
        assert shell("cat existing") == "retained\n"
        verify(shell)
    assert extract(volume, "/work/tools/greet") == b"nested/greet"
    assert extract(volume, "/work/tools/nested/greet") == (fixtures / "greet").read_bytes()
    assert extract(volume, "/work/tools/nested/note") == b"Solin archive test\n"
    assert extract(volume, "/work/existing") == existing
    print("Stock GNU tar preserved executables, symbolic links, ownership, modes and nanosecond mtimes after a cold boot.")


def main():
    with tempfile.TemporaryDirectory(prefix="solin-tar-") as directory:
        supplied = os.environ.get("SOLIN_LINUX_APPS_FILES")
        assets = Path(supplied).resolve() if supplied else Path(directory) / "assets"
        fixtures = Path(directory) / "fixtures"
        if not supplied:
            build("linux-apps.Dockerfile", ROOT / "tools", assets)
        build("linux_tar.Dockerfile", ROOT / "tests", fixtures)
        volume = subprocess.check_output(["docker", "volume", "create"], text=True).strip()
        try:
            check(volume, assets, fixtures)
        finally:
            subprocess.run(["docker", "volume", "rm", volume], check=True, stdout=subprocess.DEVNULL)


if __name__ == "__main__":
    main()
