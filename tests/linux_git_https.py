"""Clone and update a Git repository over TLS and run its project on Solin."""
from contextlib import contextmanager, ExitStack
from pathlib import Path
import re
import subprocess
import tempfile
import time
import uuid

from linux_runtime_apps import installed
from linux_tls_lan import certificates, configure_guest, install_files, lan_service
from shell_tools import boot


FIXTURES = Path(__file__).resolve().parent
HOSTNAME = "git.solin.test"
ADDRESS = "10.0.0.254"
PORT = "8443"
ORIGIN = f"https://{HOSTNAME}:{PORT}/project.git"
TEST_CA = "/etc/git-test-ca.pem"
CHECKOUT = "/checkout"


class Origin:
    def __init__(self, container):
        self.container = container

    def commit(self, action):
        revision = subprocess.check_output(
            ["docker", "exec", self.container, "python3", "/fixture/git_https_origin.py", action],
            text=True,
        ).strip()
        assert re.fullmatch(r"[a-f0-9]{40}", revision), revision
        return revision

    def log(self):
        return subprocess.check_output(["docker", "logs", self.container], stderr=subprocess.STDOUT,
                                       text=True)


@contextmanager
def repository_lan(volume):
    with ExitStack() as stack:
        directory = Path(stack.enter_context(tempfile.TemporaryDirectory(prefix="solin-git-https-")))
        ca, certificate, key = certificates(directory, HOSTNAME)
        configure_guest(volume, "10.0.0.11")
        install_files(volume, {TEST_CA: ca})

        image = subprocess.check_output(
            ["docker", "build", "--platform", "linux/arm64", "--quiet",
             "-f", FIXTURES / "linux_git_https.Dockerfile", FIXTURES],
            text=True,
        ).strip()
        lan = stack.enter_context(lan_service())
        name = "solin-git-https-" + uuid.uuid4().hex
        subprocess.run(["docker", "run", "-d", "--rm", "--name", name,
                        "--network", "container:" + lan,
                        "-v", f"{directory}:/tls:ro", image, "serve", ADDRESS, PORT,
                        f"/tls/{certificate.name}", f"/tls/{key.name}"],
                       check=True, stdout=subprocess.DEVNULL)
        stack.callback(subprocess.run, ["docker", "rm", "-f", name], stdout=subprocess.DEVNULL)
        origin = Origin(name)
        deadline = time.monotonic() + 10
        while True:
            log = origin.log()
            if "Git HTTPS origin ready." in log:
                break
            assert time.monotonic() < deadline, log
            time.sleep(0.1)
        initial = origin.commit("init")
        try:
            yield lan, origin, initial
        except Exception as error:
            raise AssertionError(origin.log()) from error


def git(shell, args, expected):
    output = shell(f"run /bin/git -c http.sslCAInfo={TEST_CA} {args}", timeout=60)
    assert output == expected, (args, output, expected)


def verify_smart_http(log):
    assert '"GET /project.git/info/refs?service=git-upload-pack HTTP/1.1" 200' in log, log
    assert '"POST /project.git/git-upload-pack HTTP/1.1" 200' in log, log


def clone(shell, revision):
    assert "inet 10.0.0.11" in shell("ifconfig")
    git(shell, f"clone -q {ORIGIN} {CHECKOUT}", "")
    assert shell(f"cd {CHECKOUT}") == ""
    git(shell, "rev-parse --verify HEAD", revision + "\n")
    git(shell, "remote get-url origin", ORIGIN + "\n")
    assert shell("./greet Solin") == "Hello, Solin!\n"
    git(shell, "status --porcelain", "")


def check_https(volume, *, combined):
    with repository_lan(volume) as (lan, origin, initial):
        with boot(volume, peer="lan-a", lan=lan, hard_poweroff=combined) as shell:
            if combined:
                wrong_name = ORIGIN.replace(HOSTNAME, ADDRESS)
                result = shell(f"run /bin/git -c http.sslCAInfo={TEST_CA} ls-remote {wrong_name}",
                               timeout=30)
                assert "certificate" in result.lower() and "status 128" in result, result
            clone(shell, initial)
            discovery_log = origin.log()
            verify_smart_http(discovery_log)
            if not combined:
                return initial

            assert shell("python3 greet.py Solin", timeout=60) == "Hello, Solin!\n"
            updated = origin.commit("advance")
            assert updated != initial
            git(shell, "fetch -q origin", "")
            verify_smart_http(origin.log().removeprefix(discovery_log))
            git(shell, "rev-parse --verify HEAD", initial + "\n")
            git(shell, "rev-parse --verify origin/main", updated + "\n")
            git(shell, "merge --ff-only -q origin/main", "")
            git(shell, "rev-parse --verify HEAD", updated + "\n")
            git(shell, "rev-parse --verify HEAD^", initial + "\n")
            assert shell("./greet Solin") == "Welcome, Solin!\n"
            assert shell("python3 greet.py Solin", timeout=60) == "Welcome, Solin!\n"
            git(shell, "status --porcelain", "")

    with boot(volume) as shell:
        assert shell(f"cd {CHECKOUT}") == ""
        git(shell, "rev-parse --verify HEAD", updated + "\n")
        git(shell, "fsck --full --no-progress", "")
        assert shell("./greet Solin") == "Welcome, Solin!\n"
        query = "SELECT message FROM greetings ORDER BY rowid;"
        rows = "Hello, Solin!\nWelcome, Solin!\n"
        assert shell(f'sqlite3 greetings.db "{query}"') == rows
        assert shell('python3 -c "import sqlite3; '
                     "db = sqlite3.connect('greetings.db'); "
                     f"print(*(row[0] for row in db.execute('{query}')), sep='\\n')\"",
                     timeout=60) == rows
        git(shell, "status --porcelain", "")
        assert "consistent" in shell("fsck", timeout=60)
    return initial, updated


def main():
    with installed("git-https") as volume:
        check_https(volume, combined=False)
    with installed("runtime-apps") as volume:
        initial, updated = check_https(volume, combined=True)
    print(f"Stock ARM64 Git cloned over verified HTTPS at {initial}, then fetched and fast-forwarded to {updated}.")
    print("Both checkout scripts ran. Git fsck, both SQLite rows and Solin fsck passed after a cold boot.")


if __name__ == "__main__":
    main()
