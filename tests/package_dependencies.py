"""Verify exact dependency resolution and atomic repository activation in two guests."""

import re

from milestones import background, edit
from pkg_repo import REPO_URL, choose_index, create_directory, publish_index
from tcp import configure, pair, wait_text


PAYLOAD = """#include <api.h>
int main(void) {
    const unsigned size = 360 * 1024;
    unsigned char *data = user_alloc(size);
    if (!data) return 1;
    for (unsigned i = 0; i < size; ++i) data[i] = 'x';
    return file_write("/payload", data, size, 0) != size;
}
"""


def bundle(guest, name, version, files, requires=()):
    directory = f"/site/{name}/{version}"
    create_directory(guest, f"/site/{name}")
    create_directory(guest, directory)
    manifest = f"package {name} {version}\n" + "".join(f"{row}\n" for row in files)
    manifest += "".join(f"requires {dep} {exact}\n" for dep, exact in requires)
    manifest_path = f"{directory}/manifest"
    edit(guest, manifest_path, manifest)
    path = f"{directory}/package.spkg"
    result = guest(f"pkg build {manifest_path} {path}")
    assert result == "", (manifest, result)
    row = guest(f"pkg entry {path}")
    assert re.fullmatch(rf"{name} {re.escape(version)} [a-f0-9]{{64}}\n", row), row
    assert row.split()[2] == guest(f"pkg digest {path}").strip()
    return row


def attempt(client, server, index, entries):
    choose_index(client, index, publish_index(server, entries, index))
    return client("pkg install greet", timeout=90)


def check_dependencies(client, server):
    assert server("mkdir /site") == ""
    assert server("cc --user /user/greet-file.c -o /greet.elf") == ""
    assert server("echo previous > /message-old") == ""
    assert server("echo from-dependency > /message-new") == ""
    assert server("echo only-data > /leaf") == ""
    edit(server, "/payload.c", PAYLOAD)
    assert server("cc --user /payload.c -o /make-payload") == ""
    assert server("/make-payload") == ""
    command = "exec /bin/greet /greet.elf"
    message = "data /share/greet/message.txt"
    root2 = bundle(server, "greet", "2.0", [command, f"{message} /message-old"])
    root3 = bundle(server, "greet", "3.0", [command, "data /share/greet/root /payload"],
                   [("greet-data", "1.0"), ("greet-leaf", "1.0")])
    data = bundle(server, "greet-data", "1.0", [f"{message} /message-new", "data /share/greet/data /payload"],
                  [("greet-leaf", "1.0")])
    leaf = bundle(server, "greet-leaf", "1.0", ["data /share/greet/leaf /leaf", "data /share/greet/blob /payload"])
    cycle_root = bundle(server, "greet", "4.0", [command], [("greet-cycle", "1.0")])
    cycle_dep = bundle(server, "greet-cycle", "1.0", ["data /share/greet/cycle /leaf"], [("greet", "4.0")])
    replacement = bundle(server, "greet-data", "2.0", [f"{message} /message-new"])
    server_pid = background(server, "httpd 8077 /site > /repo-http.log")
    wait_text(lambda: server("cat /repo-http.log"), "HTTP server ready.")

    report = attempt(client, server, "baseline", [root2])
    assert "Installed greet 2.0." in report, report
    assert client("greet") == "previous\n"

    wrong_leaf = leaf.replace("greet-leaf 1.0 ", "greet-leaf 2.0 ")
    bad_leaf = leaf[:-65] + ("0" if leaf[-65] != "0" else "1") + leaf[-64:]
    for index, entries, expected in (
        ("missing", [root3, leaf], "Required package not found"),
        ("missing-transitive", [root3, data], "Required package not found"),
        ("wrong-exact-version", [root3, data, wrong_leaf], "Required package version mismatch"),
        ("invalid-dependency-digest", [root3, data, bad_leaf], "Repository package SHA-256 mismatch"),
        ("cycle", [cycle_root, cycle_dep], "dependency cycle"),
    ):
        report = attempt(client, server, index, entries)
        assert expected in report and "Installed" not in report, (index, report)
        assert client("pkg list") == "greet 2.0\n"
        assert client("greet") == "previous\n"
        assert "root" not in client("ls /share/greet").splitlines()
        assert "cycle" not in client("ls /share/greet").splitlines()
        assert not any(name.startswith(".pkg-repo-") for name in client("ls /").splitlines())

    assert client("echo unrelated > /share/greet/leaf") == ""
    report = attempt(client, server, "exact", [root3, data, leaf])
    assert "conflict" in report.lower() and "Installed" not in report, report
    assert client("pkg list") == "greet 2.0\n"
    assert client("greet") == "previous\n"
    assert client("cat /share/greet/leaf") == "unrelated\n"
    assert client("rm /share/greet/leaf") == ""

    # Three 360 KiB archives exceed the process heap if the resolver holds all of them.
    report = client("pkg install greet", timeout=90)
    assert sorted(report.splitlines()) == ["Installed greet 3.0.", "Installed greet-data 1.0.",
                                           "Installed greet-leaf 1.0."], report
    assert sorted(client("pkg list").splitlines()) == ["greet 3.0", "greet-data 1.0", "greet-leaf 1.0"]
    assert client("greet") == "from-dependency\n"
    assert client("cat /share/greet/leaf") == "only-data\n"
    assert client("wc -c /share/greet/blob") == "368640\n"
    assert {"greet-data", "greet-leaf"}.isdisjoint(client("ls /bin").splitlines())

    for name in ("greet-data", "greet-leaf"):
        assert "Removed" not in client(f"pkg remove {name}")
    choose_index(client, "replacement", publish_index(server, [replacement], "replacement"))
    report = client("pkg install greet-data")
    assert "Installed" not in report, report
    assert client("greet") == "from-dependency\n"
    assert client("cat /share/greet/leaf") == "only-data\n"

    assert client("pkg remove greet") == "Removed greet.\n"
    assert sorted(client("pkg list").splitlines()) == ["greet-data 1.0", "greet-leaf 1.0"]
    assert client(f"fetch {REPO_URL}/greet/3.0/package.spkg /local.spkg", timeout=90) == ""
    assert client("pkg install /local.spkg") == "Installed greet 3.0.\n"
    assert client("greet") == "from-dependency\n"
    assert "consistent" in client("fsck")
    assert not any(name.startswith(".pkg-repo-") for name in client("ls /").splitlines())
    assert server("kill " + server_pid) == ""
    print("The repository verified and atomically activated exact dependencies and preserved packages on failure.",
          flush=True)


if __name__ == "__main__":
    with pair() as (client, server, _):
        configure(client, server)
        check_dependencies(client, server)
