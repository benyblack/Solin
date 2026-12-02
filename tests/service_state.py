"""Verify exact HTTP replies and application data across a cold boot and signed upgrade."""
from package_dependencies import bundle
from package_publisher import PUBLIC, SEED, serve
from services import configure_disks, disks, fetch, unattended_server
from shell_tools import boot

SERVER = "http://10.0.0.2:8080"
SIGNED = "http://10.0.0.1:8077/signed"
GREETING = "Hello from Solin"


def expect_response(peer, path, expected):
    result = peer(f"fetch {SERVER}/{path} /received", timeout=20)
    assert result == "", result
    assert peer("wc -c /received") == f"{len(expected.encode())}\n"
    assert peer("cat /received") == expected + "\n"


def expect_visit(peer, number):
    # A visit can commit even if the response is lost, so do not retry it.
    expect_response(peer, "visit", f"{GREETING} #{number}")


def cold_boots(volumes):
    configure_disks(volumes)
    with boot(volumes[0]) as target:
        assert target("pkg build /user/greet-web.manifest /greet-web.spkg") == ""
        report = target("pkg install /greet-web.spkg")
        assert "Installed greet-web 1.1." in report, report
        assert "enabled" in target("svc enable greet-web")

    with unattended_server(volumes) as peer:
        fetch(peer, GREETING)
        expect_response(peer, "health", GREETING)
        expect_visit(peer, 1)
        expect_response(peer, "health", GREETING)
        expect_visit(peer, 2)

    # unattended_server starts a new QEMU process from the same raw disk.
    # The server console stays untouched until the peer has checked #3.
    with unattended_server(volumes) as peer:
        fetch(peer, GREETING)
        expect_response(peer, "health", GREETING)
        expect_visit(peer, 3)
    print("A guest peer fetched exact visits #1, #2 and #3 across a cold boot.", flush=True)


def signed_upgrade(volumes):
    with boot(volumes[0], peer="peer-a", link=volumes[2]) as target, boot(
            volumes[1], peer="peer-b", link=volumes[2]) as publisher:
        assert publisher("mkdir /site") == ""
        assert publisher("write /seed " + SEED) == ""
        assert publisher("cc --user /user/greet-web.c -o /native-web", timeout=45) == ""
        bundle(publisher, "greet-web", "2.0", [
            "exec /bin/greet-httpd /native-web",
            "data /share/greet-web/message.txt /user/greet-web.txt",
            "data /share/services/greet-web.svc /user/greet-web.svc",
        ])
        assert publisher("echo 'SOLIN-PKG-INDEX 1' > /rows") == ""
        assert publisher("pkg entry /site/greet-web/2.0/package.spkg >> /rows") == ""
        assert publisher("pkg-sign /seed 1 /rows /site/signed") == ""
        serve(publisher)

        assert "Trusted Ed25519 publisher" in target(f"pkg trust {SIGNED} {PUBLIC}")
        report = target("pkg update")
        assert "Accepted signed repository generation 1." in report, report
        before = target("pkg digest /bin/greet-httpd")
        result = target(f"pkg trial greet-web greet-web {SERVER}/health '{GREETING}'", timeout=40)
        assert "Service trial confirmed." in result, result
        assert target("pkg list") == "greet-web 2.0\n"
        assert target("pkg digest /bin/greet-httpd") != before
        expect_visit(publisher, 4)
        assert target("wc -c /var/lib/greet-web/visits") == "1\n"
        assert target("cat /var/lib/greet-web/visits") == "4\n"
        assert "consistent" in target("fsck")
    print("A signed service upgrade kept the visit count and served #4.")


if __name__ == "__main__":
    with disks() as volumes:
        cold_boots(volumes)
        signed_upgrade(volumes)
