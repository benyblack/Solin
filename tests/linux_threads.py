"""Exercise musl threads, futexes and event readiness on Linux and Solin."""
from pathlib import Path
import subprocess
import tempfile

from linux_dynamic import import_file
from shell_tools import boot

TESTS = Path(__file__).resolve().parent


def main():
    with tempfile.TemporaryDirectory(prefix="solin-pthreads-") as directory:
        files = Path(directory).resolve()
        subprocess.run(["docker", "build", "--platform", "linux/arm64", "-f",
                        TESTS / "linux_threads.Dockerfile", "--output",
                        f"type=local,dest={files}", TESTS], check=True)
        volume = subprocess.check_output(["docker", "volume", "create"], text=True).strip()
        try:
            import_file(volume, files, "threads", "/threads", True)
            import_file(volume, files, "events", "/events", True)
            with boot(volume) as shell:
                result = shell("/threads", timeout=15)
                assert result == "Linux pthread and futex checks passed.\n", result
                events = shell("/events", timeout=15)
                assert events == "Linux event readiness checks passed.\n", events
        finally:
            subprocess.run(["docker", "volume", "rm", volume], check=True, stdout=subprocess.DEVNULL)
    print(result + events, end="")


if __name__ == "__main__":
    main()
