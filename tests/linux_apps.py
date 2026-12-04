"""Run the distribution-app acceptance tests on factory and guest-built Solin."""
import argparse
from contextlib import ExitStack
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import uuid

from kernel_build import disk_status
from linux_compat import DOCKER, extract
import linux_dev_apps
import linux_runtime_apps
from shell_tools import IMAGE, boot
from system_release import install

ROOT = Path(__file__).resolve().parents[1]
SUITES = ("linux_tar.py", "sqlite_rollback.py", "linux_curl.py", "linux_large_files.py")


def run_suites(image, assets, suites=SUITES, asset_env="SOLIN_LINUX_APPS_FILES"):
    env = dict(os.environ, SOLIN_TEST_IMAGE=image)
    env[asset_env] = str(assets)
    for suite in suites:
        print(f"Running {suite} on {image}", flush=True)
        subprocess.run([sys.executable, ROOT / "tests" / suite], check=True, env=env)


def guest_image(stack, directory):
    volume = subprocess.check_output(["docker", "volume", "create"], text=True).strip()
    stack.callback(subprocess.run, ["docker", "volume", "rm", volume], check=True)
    with boot(volume) as sh:
        report = sh("build-kernel", timeout=300)
        assert report.splitlines()[-1] == "ld /kbuild/solin.elf", report
        report = sh("build-userland", timeout=300)
        assert "Userland staged at /ubuild/bin." in report, report
        install(sh, "/kbuild/solin.elf")
    with boot(volume) as sh:
        assert "Booting trial release." in sh.startup, sh.startup
        assert "consistent" in sh("fsck")
    assert disk_status(volume) == "confirmed B"
    assert extract(volume, "/boot/kernel-b.elf") == extract(volume, "/kbuild/solin.elf")
    assert extract(volume, "/bin/sh") == extract(volume, "/ubuild/bin/sh")
    directory.mkdir()
    subprocess.run(DOCKER + ["-v", volume + ":/data:ro", "-v", f"{directory}:/out",
                             "--entrypoint", "cp", IMAGE, "--sparse=always",
                             "/data/solin.img", "/out/solin.img"], check=True)
    (directory / "Dockerfile").write_text("ARG BASE=solin-vm\nFROM ${BASE}\nCOPY solin.img /data/solin.img\n")
    image = "solin-apps-guest-" + uuid.uuid4().hex
    subprocess.run(["docker", "build", "--platform", "linux/arm64", "--build-arg",
                    "BASE=" + IMAGE, "-t", image, directory], check=True)
    stack.callback(subprocess.run, ["docker", "image", "rm", image], check=True)
    return image


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--development", action="store_true", help="test Dash, GNU Make and Git")
    group.add_argument("--runtime", action="store_true", help="test HTTPS, remote Git and CPython")
    args = parser.parse_args()
    packages = None
    if args.runtime:
        packages = linux_runtime_apps
        suites = ("linux_nginx.py", "linux_git_https.py", "linux_python.py", "linux_threads.py")
        apps = "Nginx HTTPS, Git clone/fetch and CPython"
    elif args.development:
        packages = linux_dev_apps
        suites = ("linux_dash.py", "linux_make.py", "linux_git.py")
        apps = "Dash, GNU Make and Git"
    else:
        suites = SUITES
        apps = "GNU tar, sqlite3 and curl"
    asset_env = packages.ASSET_ENV if packages else "SOLIN_LINUX_APPS_FILES"
    with ExitStack() as stack:
        directory = Path(stack.enter_context(tempfile.TemporaryDirectory(prefix="solin-apps-")))
        supplied = os.environ.get(asset_env)
        assets = Path(supplied).resolve() if supplied else directory / "assets"
        if not supplied and packages:
            packages.export_assets(assets)
        elif not supplied:
            subprocess.run(["docker", "build", "--platform", "linux/arm64", "-f",
                            ROOT / "tools/linux-apps.Dockerfile", "--output",
                            f"type=local,dest={assets}", ROOT / "tools"], check=True)
        run_suites(IMAGE, assets, suites, asset_env)
        run_suites(guest_image(stack, directory / "guest"), assets, suites, asset_env)
    print(f"{apps} passed on both factory and guest-built Solin.", flush=True)


if __name__ == "__main__":
    main()
