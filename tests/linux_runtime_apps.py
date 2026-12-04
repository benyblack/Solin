"""Install unchanged ARM64 network and Python packages on a disposable disk."""
from contextlib import contextmanager

from linux_compat import extract
from linux_dev_apps import export_assets as export_stage, installed_volume

ASSET_ENV = "SOLIN_LINUX_RUNTIME_APPS_FILES"


def export_assets(directory):
    export_stage(directory, "runtime-apps")


@contextmanager
def installed(app):
    with installed_volume(app, ASSET_ENV, "runtime-apps", "/linux-runtime-apps") as (volume, assets):
        binaries = {
            "nginx": ["nginx"], "runtime-curl": ["curl"], "git-https": ["git", "dash", "busybox"],
            "python3": ["python3", "sqlite3"],
            "runtime-apps": ["nginx", "curl", "git", "dash", "busybox", "python3", "sqlite3"],
        }
        for binary in binaries[app]:
            assert extract(volume, "/bin/" + binary) == (assets / "bin" / binary).read_bytes(), binary
        for path, owner in [("usr/libexec/git-core/git-remote-https", "git"),
                            ("usr/bin/python3", "python3")]:
            if owner in binaries[app]:
                assert extract(volume, "/" + path) == (assets / "extras" / owner / path).read_bytes(), path
        yield volume
