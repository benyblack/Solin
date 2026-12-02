"""Move a service backup between offline guests and verify unattended recovery."""
from contextlib import ExitStack, contextmanager
import hashlib
import subprocess

from milestones import background, edit
from package_dependencies import PAYLOAD, bundle
from package_publisher import PUBLIC, SEED, serve
from service_state import GREETING, SIGNED, expect_response, expect_visit
from services import configure_disks, fetch, unattended_server
from shell_tools import boot
from tcp import wait_text

RESTORE = "svc restore greet-web /service.sbk"
STATE = "/var/lib/greet-web"
DEFINITION = "/share/services/greet-web.svc"
PACKAGES = {"greet-web 1.0", "greet-page 2.0", "greet-theme 3.0"}
BINARY_PATH = STATE + "/nested/blob"
BINARY_SIZE = 360 * 1024
BINARY_DIGEST = hashlib.sha256(bytes(i % 251 for i in range(BINARY_SIZE))).hexdigest()


@contextmanager
def restore_disks():
    with ExitStack() as stack:
        volumes = []
        for _ in range(4):
            volume = subprocess.check_output(["docker", "volume", "create"], text=True).strip()
            stack.callback(subprocess.run, ["docker", "volume", "rm", volume], check=True,
                           stdout=subprocess.DEVNULL)
            volumes.append(volume)
        yield volumes


def publish(publisher, generation, *, page_version="2.0", definition="/user/greet-web.svc",
            program="/bin/greet-web"):
    names = (("greet-web", "1.0"), ("greet-page", page_version), ("greet-theme", "3.0"))
    for package, version in names:
        # The guest editor appends unless the earlier unpublished manifest is removed.
        publisher(f"rm /site/{package}/{version}/manifest")
    bundle(publisher, "greet-theme", "3.0", ["data /share/greet-web/theme /user/greet-web.txt"])
    bundle(publisher, "greet-page", page_version,
           ["data /share/greet-web/message.txt /user/greet-web.txt"], [("greet-theme", "3.0")])
    bundle(publisher, "greet-web", "1.0",
           [f"exec /bin/greet-httpd {program}", f"data {DEFINITION} {definition}"],
           [("greet-page", page_version)])
    assert publisher("echo 'SOLIN-PKG-INDEX 1' > /rows") == ""
    for package, version in names:
        assert publisher(f"pkg entry /site/{package}/{version}/package.spkg >> /rows") == ""
    assert publisher(f"pkg-sign /seed {generation} /rows /site/signed") == ""


def refresh(target, generation):
    report = target("pkg update")
    assert f"Accepted signed repository generation {generation}." in report, report


def verify_backup(guest, path):
    report = guest(f"svc verify {path}")
    assert "Verified service backup for greet-web." in report, report
    records = {line.split(": ", 1)[1] for line in report.splitlines() if ": " in line}
    assert records == PACKAGES, report


def prepare_backup(source, publisher, *, include_large_data=False):
    assert publisher("mkdir /site") == ""
    assert publisher("write /seed " + SEED) == ""
    publish(publisher, 1)
    serve(publisher)

    assert "Trusted Ed25519 publisher" in source(f"pkg trust {SIGNED} {PUBLIC}")
    refresh(source, 1)
    result = source("pkg install greet-web", timeout=60)
    assert "Installed greet-web 1.0." in result, result
    assert "enabled" in source("svc enable greet-web")
    assert "running" in source("svc start greet-web")
    fetch(publisher, GREETING)
    expect_visit(publisher, 1)
    expect_visit(publisher, 2)
    expect_visit(publisher, 3)
    assert source(f"mkdir {STATE}/nested") == ""
    assert source(f"mkdir {STATE}/nested/empty") == ""
    assert source(f"write {STATE}/nested/note carried") == ""
    assert source("write /source-only secret") == ""
    if include_large_data:
        edit(source, "/payload.c", PAYLOAD.replace("data[i] = 'x';", "data[i] = i % 251;"))
        assert source("cc --user /payload.c -o /build-payload") == ""
        assert source("/build-payload", timeout=60) == ""
        assert source(f"mv /payload {BINARY_PATH}") == ""
        assert source(f"pkg digest {BINARY_PATH}") == BINARY_DIGEST + "\n"

    assert source("mkdir /out") == ""
    result = source("svc backup greet-web /out/service.sbk", timeout=30)
    assert "Saved service backup for greet-web." in result, result
    background(source, "httpd 8090 /out > /backup-http.log")
    wait_text(lambda: source("cat /backup-http.log"), "HTTP server ready.")
    assert publisher("fetch http://10.0.0.2:8090/service.sbk /site/service.sbk", timeout=60) == ""
    verify_backup(publisher, "/site/service.sbk")
    assert publisher("cat /site/service.sbk > /site/corrupt.sbk", timeout=60) == ""
    assert publisher("echo x >> /site/corrupt.sbk") == ""


def fetch_backup(target, name="service.sbk"):
    assert target(f"fetch http://10.0.0.1:8077/{name} /{name}", timeout=60) == ""


def publish_bad_health(publisher, generation, original_definition):
    definition_path = f"/unhealthy-{generation}.svc"
    edit(publisher, definition_path, original_definition.replace(
        "health 8080 /health " + GREETING, "health 8080 /health impossible"))
    publish(publisher, generation, definition=definition_path)


def check_restore(volumes):
    original, publisher_disk, fresh, link = volumes
    configure_disks([original, publisher_disk, link])
    configure_disks([fresh, publisher_disk, link])
    with boot(original, peer="peer-a", link=link) as source, boot(
            publisher_disk, peer="peer-b", link=link) as publisher:
        prepare_backup(source, publisher, include_large_data=True)
    # The original VM stays shut down for the remainder of the test.

    with boot(fresh, peer="peer-a", link=link) as target, boot(
            publisher_disk, peer="peer-b", link=link) as publisher:
        serve(publisher)
        fetch_backup(target)
        fetch_backup(target, "corrupt.sbk")
        verify_backup(target, "/service.sbk")
        assert target("pkg list") == ""
        assert "requires a trusted signed repository" in target(RESTORE)
        assert "Trusted Ed25519 publisher" in target(f"pkg trust {SIGNED} {PUBLIC}")

        publish(publisher, 2, page_version="2.1")
        refresh(target, 2)
        result = target(RESTORE, timeout=60)
        assert "recorded package version is absent" in result, result
        assert target("pkg list") == ""

        signed_definition = publisher("cat /user/greet-web.svc")
        no_health = "".join(line for line in signed_definition.splitlines(keepends=True)
                            if not line.startswith("health "))
        edit(publisher, "/without-health.svc", no_health)
        publish(publisher, 3, definition="/without-health.svc")
        refresh(target, 3)
        result = target(RESTORE, timeout=60)
        assert "specify an HTTP health check" in result, result
        assert target("pkg list") == ""

        publish_bad_health(publisher, 4, signed_definition)
        refresh(target, 4)
        result = target(RESTORE, timeout=60)
        assert "Service restore rolled back" in result, result
        assert target("pkg list") == ""
        assert "not found" in target(f"ls {STATE}").lower()
        assert "not found" in target("ls /etc/services/greet-web").lower()
        assert "connect" in publisher("fetch http://10.0.0.2:8080/health /unexpected", timeout=20).lower()

        publish(publisher, 5)
        refresh(target, 5)
        result = target(RESTORE, timeout=60)
        assert "Service restored and enabled" in result, result
        assert set(target("pkg list").splitlines()) == PACKAGES
        assert target(f"cat {STATE}/visits") == "3\n"
        assert target(f"cat {STATE}/nested/note") == "carried\n"
        assert target(f"wc -c {BINARY_PATH}") == f"{BINARY_SIZE}\n"
        assert target(f"pkg digest {BINARY_PATH}") == BINARY_DIGEST + "\n"
        assert "empty/" in target(f"ls {STATE}/nested").splitlines()
        assert "File not found" in target("cat /source-only")
        assert "consistent" in target("fsck")

    # Neither the original disk nor the restored server's console is used.
    with unattended_server([fresh, publisher_disk, link]) as peer:
        fetch(peer, GREETING)
        expect_response(peer, "health", GREETING)
        expect_visit(peer, 4)
    print("A fresh server restored the exact signed package closure and served visit #4 after unattended cold boot.",
          flush=True)

    with boot(fresh, peer="peer-a", link=link) as target, boot(
            publisher_disk, peer="peer-b", link=link) as publisher:
        before = target("svc status greet-web")
        assert "running" in before and "enabled" in before, before
        result = target(RESTORE.replace("service.sbk", "corrupt.sbk"))
        assert "SHA-256 mismatch" in result, result
        assert target("svc status greet-web") == before
        assert target(f"cat {STATE}/visits") == "4\n"
        assert target(f"pkg digest {BINARY_PATH}") == BINARY_DIGEST + "\n"
        assert target("write /unrelated preserved") == ""

        # A newer signed catalog advertises the same versions but its signed
        # service definition now demands a body the service cannot return.
        original_definition = target(f"cat {DEFINITION}")
        publish_bad_health(publisher, 6, original_definition)
        serve(publisher)
        refresh(target, 6)
        result = target(RESTORE, timeout=60)
        assert "Service restore rolled back" in result, result
        assert target(f"cat {STATE}/visits") == "4\n"
        assert target(f"cat {DEFINITION}") == original_definition
        assert target("cat /unrelated") == "preserved\n"
        assert set(target("pkg list").splitlines()) == PACKAGES
        fetch(publisher, GREETING)
        expect_visit(publisher, 5)
        assert "consistent" in target("fsck")
    print("A corrupt archive left the active service untouched, and unsuccessful health checks restored its prior state.")


if __name__ == "__main__":
    with restore_disks() as disks:
        check_restore(disks)
