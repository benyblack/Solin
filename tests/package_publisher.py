"""Publish greet with Solin's signer, resolve its data package and cold-boot both VMs."""
from contextlib import ExitStack, contextmanager
from pathlib import Path
import subprocess
import tempfile

from milestones import background
from package_dependencies import bundle
from pkg_repo import INDEX_HEADER, REPO_URL
from shell_tools import boot
from signed_repo import OPENSSL, signed_index
from tcp import configure, wait_text

# Published RFC 8032 test key, used only inside a disposable publisher VM.
SEED = "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60"
PUBLIC = "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a"


@contextmanager
def guests(disks):
    with boot(disks[0], peer="peer-a", link=disks[2]) as client:
        with boot(disks[1], peer="peer-b", link=disks[2]) as publisher:
            configure(client, publisher)
            yield client, publisher


def serve(publisher):
    background(publisher, "httpd 8077 /site > /http.log")
    wait_text(lambda: publisher("cat /http.log"), "HTTP server ready.")


def build_index(publisher, key, version, names):
    rows = []
    assert publisher("echo 'SOLIN-PKG-INDEX 1' > /rows") == ""
    for name, release in names:
        cmd = f"pkg entry /site/{name}/{release}/package.spkg"
        rows.append(publisher(cmd))
        assert publisher(cmd + " >> /rows") == ""
    assert publisher("cat /rows") == INDEX_HEADER + "".join(rows)
    assert publisher(f"pkg-sign /seed {version} /rows /site/signed") == ""
    assert publisher("cat /site/signed") == signed_index(key, version, rows)


def test_publisher(disks, key):
    with guests(disks) as (client, publisher):
        assert publisher("cc --user /user/pkg-sign.c -o /native-sign", timeout=60) == ""
        assert publisher("mv /native-sign /bin/pkg-sign") == ""
        assert publisher("write /seed " + SEED) == ""
        assert publisher("pkg-sign public /seed") == PUBLIC + "\n"
        assert publisher("mkdir /site") == ""
        assert publisher("cc --user /user/greet-file.c -o /app") == ""
        assert publisher("echo 'greet 2.0' > /v2") == ""
        assert publisher("echo 'greet 3.0' > /v3") == ""
        executable = "exec /bin/greet /app"
        message = "data /share/greet/message.txt"
        bundle(publisher, "greet", "2.0", [executable, message + " /v2"])
        build_index(publisher, key, 1, [("greet", "2.0")])
        assert "Invalid generation" in publisher("pkg-sign /seed 18446744073709551616 /rows /site/signed")
        assert "unrelated file" in publisher("pkg-sign /seed 2 /rows /seed")
        assert publisher("pkg-sign public /seed") == PUBLIC + "\n"
        assert publisher("cat /site/signed > /v1-signed") == ""
        serve(publisher)
        assert "Trusted Ed25519 publisher" in client(f"pkg trust {REPO_URL}/signed {PUBLIC}")
        assert "Accepted signed repository generation 1." in client("pkg update")
        assert "Installed greet 2.0." in client("pkg install greet")
        assert client("greet") == "greet 2.0\n"
        bundle(publisher, "greet-data", "3.0", [message + " /v3"])
        bundle(publisher, "greet", "3.0", [executable], [("greet-data", "3.0")])
        build_index(publisher, key, 2, [("greet", "3.0"), ("greet-data", "3.0")])
        assert "Accepted signed repository generation 2." in client("pkg update")
        report = client("pkg install greet")
        assert "Installed greet 3.0." in report and "Installed greet-data 3.0." in report, report
        assert client("greet") == "greet 3.0\n"
        assert publisher("mv /v1-signed /site/signed") == ""
    with guests(disks) as (client, publisher):
        serve(publisher)
        assert "Stale signed repository generation" in client("pkg update")
        assert set(client("pkg list").splitlines()) == {"greet 3.0", "greet-data 3.0"}
        assert client("greet") == client("cat /share/greet/message.txt") == "greet 3.0\n"
        assert "greet" in client("pkg remove greet-data")
        assert "consistent" in client("fsck")
    print("Both guests cold-booted. Native signatures matched OpenSSL; replay preserved greet 3.0 and its data.")


if __name__ == "__main__":
    with ExitStack() as stack:
        disks = []
        for _ in range(3):
            disk = subprocess.check_output(["docker", "volume", "create"], text=True).strip()
            stack.callback(subprocess.run, ["docker", "volume", "rm", disk], check=True,
                           stdout=subprocess.DEVNULL)
            disks.append(disk)
        work = Path(stack.enter_context(tempfile.TemporaryDirectory()))
        der, pem = work / "test.der", work / "test.pem"
        der.write_bytes(bytes.fromhex("302e020100300506032b657004220420" + SEED))
        subprocess.run([OPENSSL, "pkey", "-inform", "DER", "-in", der, "-out", pem], check=True)
        test_publisher(disks, pem)
