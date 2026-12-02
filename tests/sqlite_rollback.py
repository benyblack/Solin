"""Exercise the stock Alpine sqlite3 CLI and its on-disk rollback journal."""
from contextlib import ExitStack
import os
from pathlib import Path
import subprocess
import tempfile
import time

from linux_compat import DOCKER, extract
from milestones import background, edit
from shell_tools import IMAGE, boot


ROOT = Path(__file__).resolve().parents[1]
SQLITE = "/bin/sqlite3 -batch -bail"
DB = "/journal.db"
JOURNAL = DB + "-journal"
ROLLBACK_MAGIC = bytes.fromhex("d9d505f920a163d7")

# Keep SQLite's stdin pipe open after all SQL has arrived. A separate shell
# command can release the writer, or the host can cut power while it is active.
FEEDER = """#include <api.h>
#include <stream.h>
int main(int argc, char **argv)
{
    if (argc != 3)
        return 1;
    long input = fd_open(argv[1], 0);
    if (input < 0)
        return 2;
    char buffer[256];
    long bytes;
    while ((bytes = fd_read(input, buffer, sizeof(buffer))) > 0)
        if (!write_all(1, buffer, bytes))
            return 3;
    if (bytes < 0)
        return 4;
    fd_close(input);
    process_alarm(60000);
    long release;
    while ((release = fd_open(argv[2], 0)) < 0) {}
    fd_close(release);
    return 0;
}
"""


def wait_for(action, expected):
    deadline = time.monotonic() + 15
    while True:
        output = action()
        if output == expected:
            return
        assert time.monotonic() < deadline, output
        time.sleep(0.05)


def sql(sh, statement, database=DB):
    return sh(f'{SQLITE} {database} "{statement}"')


def start_writer(sh, name, statements):
    script = f"/{name}.sql"
    ready = f"/{name}.ready"
    release = f"/{name}.stop"
    edit(sh, script, statements + f".output {ready}\n.print transaction-written\n.output stdout\n")
    background(sh, f"/sql-feed {script} {release} | {SQLITE} {DB}")
    wait_for(lambda: sh("cat " + ready), "transaction-written\n")
    return release


def check(volume):
    with boot(volume) as sh:
        assert sql(sh, "PRAGMA journal_mode=delete; PRAGMA page_size=1024; "
                       "CREATE TABLE items(id INTEGER PRIMARY KEY, payload TEXT);") == "delete\n"
        assert sql(sh, "PRAGMA page_size;") == "1024\n"
        assert sql(sh, "WITH RECURSIVE n(i) AS (VALUES(1) UNION ALL SELECT i+1 FROM n WHERE i<48) "
                       "INSERT INTO items SELECT i,hex(zeroblob(360)) FROM n;") == ""
        edit(sh, "/sql-feed.c", FEEDER)
        compiled = sh("cc --user /sql-feed.c -o /sql-feed", timeout=60)
        assert compiled == "", compiled

        release = start_writer(sh, "lock", "BEGIN IMMEDIATE;\nUPDATE items SET payload='held' WHERE id=1;\n")
        assert sql(sh, "SELECT length(payload) FROM items WHERE id=1;") == "720\n"
        busy = sql(sh, "BEGIN IMMEDIATE; UPDATE items SET payload='competing' WHERE id=1; COMMIT;")
        assert "database is locked (5)" in busy, busy  # SQLITE_BUSY
        assert sh("touch " + release) == ""
        wait_for(lambda: sql(sh, "BEGIN IMMEDIATE; COMMIT;"), "")
        assert sql(sh, "UPDATE items SET payload='committed' WHERE id=1;") == ""

        assert sql(sh, "PRAGMA journal_mode=truncate; CREATE TABLE test(value);", "/truncate.db") == "truncate\n"

    assert extract(volume, "/truncate.db-journal") == b""
    committed = extract(volume, DB)
    with boot(volume, hard_poweroff=True) as sh:
        start_writer(sh, "crash", "PRAGMA synchronous=FULL;\nPRAGMA cache_size=3;\n"
                     "BEGIN IMMEDIATE;\nUPDATE items SET payload=replace(payload,'0','9');\n"
                     "WITH RECURSIVE n(i) AS (VALUES(49) UNION ALL SELECT i+1 FROM n WHERE i<72) "
                     "INSERT INTO items SELECT i,hex(zeroblob(360)) FROM n;\n")

    # Show that power was cut after SQLite had synchronized a hot rollback
    # journal AND written dirty pages into the database itself.
    assert extract(volume, JOURNAL).startswith(ROLLBACK_MAGIC)
    interrupted = extract(volume, DB)
    assert len(interrupted) > len(committed), (len(interrupted), len(committed))

    with boot(volume) as sh:
        assert sql(sh, "PRAGMA integrity_check;") == "ok\n"
        assert sql(sh, "SELECT count(*),sum(payload='committed'),sum(instr(payload,'9')>0) FROM items;") == "48|1|0\n"
        assert "File not found" in sh("cat " + JOURNAL)
        assert "Filesystem is consistent" in sh("fsck")
    assert extract(volume, DB) == committed


def main():
    with ExitStack() as stack:
        supplied = os.environ.get("SOLIN_LINUX_APPS_FILES")
        assets = Path(supplied or stack.enter_context(tempfile.TemporaryDirectory(
            prefix="solin-sqlite-"))).resolve()
        if not supplied:
            subprocess.run(["docker", "build", "--platform", "linux/arm64", "-f",
                            ROOT / "tools/linux-apps.Dockerfile", "--output",
                            f"type=local,dest={assets}", ROOT / "tools"], check=True)
        volume = subprocess.check_output(["docker", "volume", "create"], text=True).strip()
        stack.callback(subprocess.run, ["docker", "volume", "rm", volume], check=True,
                       stdout=subprocess.DEVNULL)
        subprocess.run(DOCKER + ["-v", f"{volume}:/data", "-v", f"{assets}:/linux-apps:ro",
                                 IMAGE, "install-sqlite3"], check=True)
        assert extract(volume, "/bin/sqlite3") == (assets / "bin/sqlite3").read_bytes()
        check(volume)
    print("SQLite returned SQLITE_BUSY, truncated its journal, and recovered committed rows after a hard power cut.")


if __name__ == "__main__":
    main()
