"""Run Alpine ARM64 CPython and read its committed SQLite data after a power cut."""
from linux_runtime_apps import installed
from milestones import edit
from shell_tools import boot


GREETING = """def greet(name):
    return f"Hello, {name}!"
"""
SCRIPT = """import json
import sqlite3
import sys
from contextlib import closing

from greeting import greet

message = greet(sys.argv[1])
with closing(sqlite3.connect("greetings.db")) as db, db:
    db.execute("CREATE TABLE greetings (message TEXT NOT NULL)")
    db.execute("INSERT INTO greetings (message) VALUES (?)", (message,))
print(json.dumps({"greeting": message}))
"""
QUERY = """import json
import sqlite3
from contextlib import closing

with closing(sqlite3.connect("file:greetings.db?mode=ro", uri=True)) as db:
    print(json.dumps(db.execute("SELECT message FROM greetings").fetchall()))
"""


def main():
    with installed("python3") as volume:
        with boot(volume, hard_poweroff=True) as sh:
            version = sh("python3 --version", timeout=30)
            assert version.startswith("Python 3.12."), version
            prefix = sh("/usr/bin/python3 -c 'import sys; print(sys.prefix)'", timeout=30)
            assert prefix == "/usr\n", prefix
            assert sh("mkdir /python-project") == ""
            assert sh("cd /python-project") == ""
            edit(sh, "greeting.py", GREETING)
            edit(sh, "greet.py", SCRIPT)
            edit(sh, "query.py", QUERY)
            output = sh("python3 greet.py Solin", timeout=30)
            assert output == '{"greeting": "Hello, Solin!"}\n', output
        with boot(volume) as sh:
            assert sh("cd /python-project") == ""
            output = sh("python3 query.py", timeout=30)
            assert output == '[["Hello, Solin!"]]\n', output
            output = sh('sqlite3 -batch -bail -readonly greetings.db '
                        '"PRAGMA integrity_check; SELECT message FROM greetings;"')
            assert output == "ok\nHello, Solin!\n", output
            assert "Filesystem is consistent" in sh("fsck")
    print("Stock Alpine ARM64 CPython imported a sibling module, emitted JSON, and committed a SQLite row.")
    print("CPython and the stock SQLite CLI read the committed row after a hard power cut.")


if __name__ == "__main__":
    main()
