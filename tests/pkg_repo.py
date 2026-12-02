"""Install pinned repository packages between two Solin guests over the private link."""
import hashlib
import re

from http_tools import INTERRUPT
from milestones import background, edit
from tcp import configure, pair, wait_text


INDEX_HEADER = "SOLIN-PKG-INDEX 1\n"
REPO_URL = "http://10.0.0.2:8077"
LARGEST_ELF = """#include <api.h>
int main(void) {
    const unsigned size = 512 * 1024;
    unsigned char *image = user_alloc(size);
    if (!image) return 1;
    long count = file_read("/greet.elf", image, size);
    if (count < 1) return 2;
    for (unsigned i = count; i < size; ++i) image[i] = 0;
    return file_write("/large.elf", image, size, 1) != size;
}
"""


def build_program(guest, message):
    edit(guest, "/greet.c", f'#include <api.h>\nint main(void) {{ print("{message}\\n"); return 0; }}\n')
    assert guest("cc --user /greet.c -o /greet.elf") == ""


def publish_package(guest, name, version, executable="/greet.elf"):
    create_directory(guest, f"/site/{name}")
    create_directory(guest, f"/site/{name}/{version}")
    path = f"/site/{name}/{version}/package.spkg"
    assert guest(f"pkg build {name} {version} {executable} {path}") == ""
    row = guest(f"pkg entry {path}")
    assert re.fullmatch(rf"{name} {re.escape(version)} [a-f0-9]{{64}}\n", row), row
    assert guest(f"pkg digest {path}") == row.split()[2] + "\n"
    return row


def create_directory(guest, path):
    assert guest(f"mkdir {path}") in ("", "File exists.\n")


def publish_index(guest, rows, path="index"):
    index = INDEX_HEADER + "".join(rows)
    edit(guest, f"/site/{path}", index)
    digest = hashlib.sha256(index.encode()).hexdigest()
    assert guest(f"pkg digest /site/{path}") == digest + "\n"
    return digest


def choose_index(guest, path, digest, url=REPO_URL):
    assert guest(f"write /etc/pkg.repo {url}/{path} {digest}") == ""


def check_repository(a, b):
    assert a("cc --user /user/pkg.c -o /native-pkg") == ""
    assert a("mv /native-pkg /bin/pkg") == ""
    assert "Expected a repository index URL and SHA-256" in a("pkg install greet")
    assert b("mkdir /site") == ""
    build_program(b, "greet 1.0")
    initial = publish_package(b, "greet", "1.0")
    assert b("echo 'SOLIN-PKG-INDEX 1' > /site/index-v1") == ""
    assert b("pkg entry /site/greet/1.0/package.spkg >> /site/index-v1") == ""
    first_pin = hashlib.sha256((INDEX_HEADER + initial).encode()).hexdigest()
    assert b("pkg digest /site/index-v1") == first_pin + "\n"
    server = background(b, "httpd 8077 /site > /repo-http.log")
    wait_text(lambda: b("cat /repo-http.log"), "HTTP server ready.")

    # A user-created staging reservation and ordinary files are never replaced.
    assert a("mkdir /.pkg-repo-00") == ""
    assert a("write /.pkg-repo-00/download keep-this") == ""
    assert a("write /index keep-index") == ""
    assert a("write /package.spkg keep-archive") == ""
    choose_index(a, "index-v1", first_pin)
    report = a("pkg install greet")
    assert "Installed greet 1.0." in report, report
    assert a("greet") == "greet 1.0\n"
    assert "greet 1.0" in a("pkg list")

    assert b("rm /greet.c") == ""
    build_program(b, "greet 2.0+build")
    edit(b, "/pad.c", LARGEST_ELF)
    assert b("cc --user /pad.c -o /pad") == ""
    assert b("/pad") == ""
    updated = publish_package(b, "greet", "2.0+build", "/large.elf")
    second_pin = publish_index(b, [updated], "index-v2")

    choose_index(a, "index-v2", first_pin)
    assert "Repository index SHA-256 mismatch" in a("pkg install greet")
    assert a("greet") == "greet 1.0\n"

    for path, rows, expected in (
        ("duplicate", [initial, updated], "Duplicate repository package name"),
        ("unknown", [], "Package not found in repository"),
        ("malformed", [initial, "invalid entry\n"], "Invalid repository index entry"),
        ("missing", [updated.replace("2.0+build", "8.0")], "HTTP 404 Not Found"),
        ("tampered", [initial[:-65] + updated[-65:]], "Repository package SHA-256 mismatch"),
    ):
        choose_index(a, path, publish_index(b, rows, path))
        report = a("pkg install greet")
        assert expected in report, (path, report)
        assert a("greet") == "greet 1.0\n"

    # Correct archive hash with different internal metadata must still be rejected.
    wrong_version = publish_package(b, "greet", "4.0")
    create_directory(b, "/site/greet/5.0")
    assert b("mv /site/greet/4.0/package.spkg /site/greet/5.0/package.spkg") == ""
    choose_index(a, "wrong-version", publish_index(b, [wrong_version.replace("4.0", "5.0")], "wrong-version"))
    assert "Repository package name or version mismatch" in a("pkg install greet")
    wrong_name = publish_package(b, "other", "6.0")
    create_directory(b, "/site/greet/6.0")
    assert b("mv /site/other/6.0/package.spkg /site/greet/6.0/package.spkg") == ""
    choose_index(a, "wrong-name", publish_index(b, [wrong_name.replace("other", "greet")], "wrong-name"))
    assert "Repository package name or version mismatch" in a("pkg install greet")
    assert a("greet") == "greet 1.0\n"
    assert "greet 1.0" in a("pkg list")

    limited = a(f"fetch --max-size 16 {REPO_URL}/index-v2 /index")
    assert "HTTP response exceeds the size limit" in limited, limited
    assert a("cat /index") == "keep-index\n"
    choose_index(a, "greet/2.0+build/package.spkg", updated.split()[2])
    assert "HTTP response exceeds the size limit" in a("pkg install greet")

    edit(b, "/repo-interrupt.c", INTERRUPT)
    assert b("cc --user /repo-interrupt.c -o /repo-interrupt") == ""
    interruption_server = background(b, "/repo-interrupt > /repo-interrupt.log")
    wait_text(lambda: b("cat /repo-interrupt.log"), "Interruption server ready.")
    choose_index(a, "index-v2", second_pin, f"{REPO_URL.rsplit(':', 1)[0]}:8081")
    assert "HTTP response body was interrupted" in a("pkg install greet")
    assert a("greet") == "greet 1.0\n"
    assert b("kill " + interruption_server) == ""

    choose_index(a, "index-v2", second_pin)
    report = a("pkg install greet", timeout=60)
    assert "Installed greet 2.0+build." in report, report
    assert a("greet") == "greet 2.0+build\n"
    assert "greet 2.0+build" in a("pkg list")
    assert [entry for entry in a("ls /").splitlines() if entry.startswith(".pkg-repo-")] == [".pkg-repo-00/"]
    assert a("cat /.pkg-repo-00/download") == "keep-this\n"
    assert a("cat /package.spkg") == "keep-archive\n"
    assert b("kill " + server) == ""
    print("The pinned repository installed both versions and preserved the first through rejected updates.", flush=True)


if __name__ == "__main__":
    with pair() as (client, server, _):
        configure(client, server)
        check_repository(client, server)
