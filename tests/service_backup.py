"""Verify service backups on a guest that has none of the archived packages."""
from milestones import background, edit
from package_dependencies import bundle
from service_state import GREETING, expect_visit
from services import configure_disks, disks, fetch
from shell_tools import boot
from tcp import wait_text

ARCHIVE = "/exports/service.svca"
VERIFY = (
    "Verified service backup for greet-web.\n"
    "Package: greet-web 3.0\n"
    "Requires: greet-page 2.0\n"
    "Requires: greet-extra 1.5\n"
    "Requires: greet-leaf 1.0\n"
)

# Recompute the outer checksum after changing records, to exercise the parser
# and inner entry checksum independently of the outer integrity check.
MUTATOR = """#include "/user/svc-archive.h"
int main(int argc, char **argv)
{
    if (argc != 2) return 1;
    if (!strcmp(argv[1], "large")) {
        unsigned char *data = user_alloc(SVC_ARCHIVE_LIMIT);
        if (!data) return 1;
        memset(data, 'x', SVC_ARCHIVE_LIMIT);
        return file_write("/var/lib/greet-web/large", data, SVC_ARCHIVE_LIMIT, 0) != SVC_ARCHIVE_LIMIT;
    }
    if (!strcmp(argv[1], "check")) {
        struct svc_archive archive;
        if (!svc_archive_read("/copy.svca", &archive) || archive.entry_count != 5) return 1;
        unsigned matched = 0;
        for (unsigned i = 0; i < archive.entry_count; ++i) {
            const struct svc_archive_entry *entry = &archive.entries[i];
            if (!strcmp(entry->path, "visits") && !entry->directory && entry->size == 1 && *entry->data == '1')
                matched |= 1;
            if (!strcmp(entry->path, "nested") && entry->directory)
                matched |= 2;
            if (!strcmp(entry->path, "nested/empty") && entry->directory)
                matched |= 4;
            if (!strcmp(entry->path, "nested/empty-file") && !entry->directory && !entry->size)
                matched |= 8;
            if (!strcmp(entry->path, "nested/note") && !entry->directory &&
                entry->size == 14 && pkg_bytes_equal(entry->data, "previous-state", 14))
                matched |= 16;
        }
        if (matched != 31) return 1;
        return !write_string(1, "verified-data\\n");
    }

    struct solin_file_info info;
    if (file_stat("/copy.svca", &info, SOLIN_FILE_SELF) != 1) return 1;
    unsigned char *image = user_alloc(info.size);
    if (!image || file_read("/copy.svca", image, info.size) != info.size) return 1;
    unsigned footer = info.size - PKG_DIGEST_SIZE;
    unsigned char *entry = image + SVC_ARCHIVE_HEADER + pkg_read_u32le(image + 12) * SVC_ARCHIVE_PACKAGE;
    const char *path = "/unsafe.svca";
    if (!strcmp(argv[1], "outer")) {
        image[footer] ^= 1;
        path = "/outer.svca";
    } else if (!strcmp(argv[1], "inner")) {
        while (pkg_read_u32le(entry) == 1 || !pkg_read_u32le(entry + 8))
            entry += SVC_ARCHIVE_ENTRY + pkg_read_u32le(entry + 4) + pkg_read_u32le(entry + 8);
        entry[SVC_ARCHIVE_ENTRY + pkg_read_u32le(entry + 4)] ^= 1;
        pkg_sha256(image, footer, image + footer);
        path = "/inner.svca";
    } else {
        memcpy(entry + SVC_ARCHIVE_ENTRY, "../", 3);
        pkg_sha256(image, footer, image + footer);
    }
    return file_write(path, image, info.size, 0) != info.size;
}
"""

LEASE_PROBE = """#include "/user/service_runtime.h"
#include <stream.h>
#include <string.h>
int main(int argc, char **argv)
{
    if (argc != 2 || process_alarm(30000) < 0) return 1;
    if (!strcmp(argv[1], "reader")) {
        int file = fd_open("/exports/service.svca", SOLIN_FD_RDONLY);
        unsigned char image[4096];
        unsigned size = 64;
        long original_size = fd_size(file);
        if (file < 0 || fd_read(file, image, size) != size ||
            !write_string(1, "reader holds archive\\n")) return 1;
        struct solin_file_info info;
        while (file_stat("/try-read", &info, SOLIN_FILE_SELF) != 1) {}
        while (size < sizeof(image)) {
            long count = fd_read(file, image + size, sizeof(image) - size);
            if (count < 0) return 1;
            if (!count) {
                if (fd_size(file) != original_size || original_size != size) return 1;
                fd_close(file);
                if (file_write("/pinned.svca", image, size, 0) != size) return 1;
                return !write_string(1, "reader finished archive\\n");
            }
            size += count;
        }
        return 1;
    }
    if (!strcmp(argv[1], "writer")) {
        int file = fd_open("/var/lib/greet-web/nested/note", SOLIN_FD_WRONLY | SOLIN_FD_APPEND);
        if (file < 0 || !write_string(1, "writer holds file\\n")) return 1;
        struct solin_file_info info;
        while (file_stat("/try-write", &info, SOLIN_FILE_SELF) != 1) {}
        long result = fd_write(file, "bad", 3);
        fd_close(file);
        if (result != SOLIN_FILE_BUSY) return 1;
        return !write_string(1, "existing writer blocked\\n");
    }
    if (service_call(SVC_BACKUP_QUIESCE, "greet-web", NULL) < 0) return 1;
    if (!write_string(1, "backup lease held\\n")) return 1;
    for (;;) {}
}
"""


def install(source):
    assert source("mkdir /site") == ""
    packages = [
        ("greet-leaf", "1.0", ["data /share/greet-leaf/message /user/greet-web.txt"], []),
        ("greet-page", "2.0", ["data /share/greet-web/message.txt /user/greet-web.txt"], [("greet-leaf", "1.0")]),
        ("greet-extra", "1.5", ["data /share/greet-extra/message /user/greet-web.txt"], [("greet-leaf", "1.0")]),
        ("greet-web", "3.0", [
            "exec /bin/greet-httpd /bin/greet-web",
            "data /share/services/greet-web.svc /user/greet-web.svc",
        ], [("greet-page", "2.0"), ("greet-extra", "1.5")]),
        ("unrelated", "1.0", ["data /share/unrelated/message /user/greet-web.txt"], []),
    ]
    for package, version, files, deps in packages:
        bundle(source, package, version, files, deps)
        assert f"Installed {package} {version}." in source(f"pkg install /site/{package}/{version}/package.spkg")


def visit_after_start(peer, number):
    fetch(peer, GREETING)
    expect_visit(peer, number)


def check_held_backup(source, peer):
    edit(source, "/lease-probe.c", LEASE_PROBE)
    report = source("cc --user /lease-probe.c -o /lease-probe")
    assert report == "", report
    background(source, "/lease-probe writer > /writer.log")
    wait_text(lambda: source("cat /writer.log"), "writer holds file")
    holder = background(source, "/lease-probe backup > /lease.log")
    wait_text(lambda: source("cat /lease.log"), "backup lease held")
    assert "stopped" in source("svc status greet-web")

    assert "Directory is in use" in source("write /var/lib/greet-web/frozen blocked")
    assert "Directory is in use" in source("mv /var/lib/greet-web/nested/note /moved")
    assert source("write /unrelated-state kept") == ""
    assert "Directory is in use" in source("mv /unrelated-state /var/lib/greet-web/moved")
    assert source("cat /unrelated-state") == "kept\n"
    assert "Directory is in use" in source("pkg remove unrelated")
    assert source("touch /try-write") == ""
    wait_text(lambda: source("cat /writer.log"), "existing writer blocked")
    assert source("cat /var/lib/greet-web/nested/note") == "previous-state\n"

    assert source("kill " + holder) == ""
    wait_text(lambda: source("svc status greet-web"), "running")
    assert source("write /var/lib/greet-web/released recovered") == ""
    assert "Removed unrelated." in source("pkg remove unrelated")
    visit_after_start(peer, 5)
    print("A held backup lease blocked tree changes and existing writers, then recovered after its owner exited.",
          flush=True)


def check_backup(volumes):
    configure_disks(volumes)
    with boot(volumes[0], peer="peer-a", link=volumes[2]) as source, boot(
            volumes[1], peer="peer-b", link=volumes[2]) as peer:
        install(source)
        assert source("mkdir /exports") == ""
        assert "running" in source("svc start greet-web")
        visit_after_start(peer, 1)
        assert source("mkdir /var/lib/greet-web/nested") == ""
        assert source("mkdir /var/lib/greet-web/nested/empty") == ""
        assert source("touch /var/lib/greet-web/nested/empty-file") == ""
        assert source("write /var/lib/greet-web/nested/note previous-state") == ""

        assert "Saved service backup for greet-web." in source(f"svc backup greet-web {ARCHIVE}")
        assert "running" in source("svc status greet-web")
        visit_after_start(peer, 2)
        original = source(f"pkg digest {ARCHIVE}")
        assert source(f"svc verify {ARCHIVE}") == VERIFY

        alias = "/var/lib/greet-web/nested/../visits"
        assert "inside the service data tree" in source(f"svc backup greet-web {alias}")
        assert "running" in source("svc status greet-web")
        visit_after_start(peer, 3)
        assert "Directory not found" in source("svc backup greet-web /absent/archive")
        assert "running" in source("svc status greet-web")
        visit_after_start(peer, 4)

        assert "stopped" in source("svc stop greet-web")
        assert "Saved service backup for greet-web." in source("svc backup greet-web /stopped.svca")
        assert "stopped" in source("svc status greet-web")
        edit(source, "/mutate.c", MUTATOR)
        assert source("cc --user /mutate.c -o /mutate") == ""
        assert source("/mutate large") == ""
        assert "running" in source("svc start greet-web")
        assert "exceeds the backup size or entry limit" in source(f"svc backup greet-web {ARCHIVE}")
        assert "running" in source("svc status greet-web")
        assert source(f"pkg digest {ARCHIVE}") == original
        assert source("rm /var/lib/greet-web/large") == ""
        print("A running service resumed after successful and failed backups, and a stopped service stayed stopped.",
              flush=True)
        check_held_backup(source, peer)

        background(source, "httpd 8077 /exports > /backup-http.log")
        wait_text(lambda: source("cat /backup-http.log"), "HTTP server ready.")
        assert peer("fetch http://10.0.0.2:8077/service.svca /copy.svca") == ""
        assert peer("pkg list") == ""
        assert peer("pkg digest /copy.svca") == original
        assert peer("svc verify /copy.svca") == VERIFY
        edit(peer, "/mutate.c", MUTATOR)
        assert peer("cc --user /mutate.c -o /mutate") == ""
        report = peer("/mutate check")
        assert report == "verified-data\n", report
        for mode, error in (
            ("outer", "Service backup SHA-256 mismatch"),
            ("inner", "tree entry SHA-256 mismatch"),
            ("unsafe", "Invalid service backup tree record"),
        ):
            assert peer(f"/mutate {mode}") == ""
            report = peer(f"svc verify /{mode}.svca")
            assert error in report, report

        background(source, "/lease-probe reader > /reader.log")
        wait_text(lambda: source("cat /reader.log"), "reader holds archive")
        assert "Saved service backup for greet-web." in source(f"svc backup greet-web {ARCHIVE}")
        assert source(f"pkg digest {ARCHIVE}") != original
        assert source("touch /try-read") == ""
        wait_text(lambda: source("cat /reader.log"), "reader finished archive")
        assert source("pkg digest /pinned.svca") == original
        assert source("svc verify /pinned.svca") == VERIFY
        assert source(f"svc verify {ARCHIVE}") == VERIFY
        print("An open archive reader retained all original bytes after a new backup was published.", flush=True)

        assert "consistent" in peer("fsck")
        assert "consistent" in source("fsck")
    print("A blank peer fetched and verified exact package versions, and rejected corrupt and unsafe archives.")


if __name__ == "__main__":
    with disks() as volumes:
        check_backup(volumes)
