"""Verify Linux credential and filesystem permissions through the guest syscall ABI."""
from pathlib import Path
import subprocess
import tempfile

from linux_dynamic import import_file
from shell_tools import boot


def main():
    tests = Path(__file__).resolve().parent
    with tempfile.TemporaryDirectory(prefix="solin-credentials-") as directory:
        subprocess.run(["docker", "build", "--platform", "linux/arm64",
                        "-f", tests / "linux_credentials.Dockerfile", "--output",
                        f"type=local,dest={directory}", tests], check=True)
        volume = subprocess.check_output(["docker", "volume", "create"], text=True).strip()
        try:
            import_file(volume, directory, "credentials", "/credentials", True)
            with boot(volume) as shell:
                result = shell("/credentials /bin/svc")
                assert result == "Linux credentials and permissions checks passed.\n", result
            with boot(volume) as shell:
                result = shell("/credentials verify")
                assert result == "Linux ownership persisted.\n", result
        finally:
            subprocess.run(["docker", "volume", "rm", volume], check=True, stdout=subprocess.DEVNULL)
    print("Linux credentials, permissions and ownership persistence passed.")


if __name__ == "__main__":
    main()
