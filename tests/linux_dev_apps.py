"""Install unchanged ARM64 development tools on a disposable Solin disk."""
from contextlib import contextmanager, ExitStack
import os
from pathlib import Path
import subprocess
import tempfile

from linux_compat import DOCKER, extract
from shell_tools import IMAGE

ROOT = Path(__file__).resolve().parents[1]
ASSET_ENV = "SOLIN_LINUX_DEV_APPS_FILES"


def export_assets(directory, stage="dev-apps"):
    subprocess.run(["docker", "build", "--platform", "linux/arm64", "--target", stage,
                    "-f", ROOT / "tools/linux-apps.Dockerfile", "--output",
                    f"type=local,dest={directory}", ROOT / "tools"], check=True)


@contextmanager
def installed_volume(app, env, stage, mount):
    with ExitStack() as stack:
        supplied = os.environ.get(env)
        if supplied:
            assets = Path(supplied).resolve()
        else:
            assets = Path(stack.enter_context(tempfile.TemporaryDirectory(prefix="solin-dev-apps-")))
            export_assets(assets, stage)
        volume = subprocess.check_output(["docker", "volume", "create"], text=True).strip()
        stack.callback(subprocess.run, ["docker", "volume", "rm", volume], check=True,
                       stdout=subprocess.DEVNULL)
        subprocess.run(DOCKER + ["-v", f"{volume}:/data", "-v", f"{assets}:{mount}:ro",
                                 IMAGE, "install-" + app], check=True)
        yield volume, assets


@contextmanager
def installed(app):
    with installed_volume(app, ASSET_ENV, "dev-apps", "/linux-dev-apps") as (volume, assets):
        for binary in {"busybox", "dash", app}:
            assert extract(volume, "/bin/" + binary) == (assets / "bin" / binary).read_bytes(), binary
        yield volume
