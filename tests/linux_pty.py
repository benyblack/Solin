"""Verify Linux device PTYs and job control through the guest syscall ABI."""
from pathlib import Path
import subprocess
import tempfile

from linux_dynamic import import_file
from shell_tools import boot


def main():
    tests = Path(__file__).resolve().parent
    with tempfile.TemporaryDirectory(prefix="solin-pty-") as directory:
        subprocess.run(["docker", "build", "--platform", "linux/arm64",
                        "-f", tests / "linux_pty.Dockerfile", "--output",
                        f"type=local,dest={directory}", tests], check=True)
        volume = subprocess.check_output(["docker", "volume", "create"], text=True).strip()
        try:
            import_file(volume, directory, "pty", "/pty", True)
            with boot(volume) as shell:
                result = shell("/pty")
                assert result == "Linux PTY and job control checks passed.\n", result
        finally:
            subprocess.run(["docker", "volume", "rm", volume], check=True, stdout=subprocess.DEVNULL)
    print(result, end="")


if __name__ == "__main__":
    main()
