"""Fixture HTTPS frontend for the unmodified Git smart HTTP backend."""
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import ssl
import subprocess
import sys
from urllib.parse import urlsplit


ROOT = Path("/repositories")
REPO = ROOT / "project.git"
WORK = Path("/project")
BRANCH = "main"
GREET = """#!/bin/dash
printf '%s, %s!\\n' '{word}' "$1"
"""
GREET_PYTHON = """import argparse
from pathlib import Path
import sqlite3

from greeting import greet

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("name")
    args = parser.parse_args()
    project = Path(__file__).resolve().parent
    message = greet(project / "greeting.json", args.name)
    with sqlite3.connect(project / "greetings.db") as database:
        database.execute("CREATE TABLE IF NOT EXISTS greetings (message TEXT NOT NULL)")
        database.execute("INSERT INTO greetings VALUES (?)", (message,))
    print(message)

if __name__ == "__main__":
    main()
"""
GREETING_MODULE = """import json

def greet(path, name):
    phrase = json.loads(path.read_text(encoding="utf-8"))["greeting"]
    return f"{phrase}, {name}!"
"""


def git(*args):
    return subprocess.check_output(["git", "-C", WORK, *args], text=True).strip()


def commit(word):
    (WORK / "greet").write_text(GREET.format(word=word))
    (WORK / "greeting.json").write_text(json.dumps({"greeting": word}) + "\n")
    git("add", "greet", "greet.py", "greeting.py", "greeting.json", ".gitignore")
    git("update-index", "--chmod=+x", "greet")
    git("commit", "-qm", f"{word} from the origin")
    git("push", "-q", "origin", BRANCH)
    print(git("rev-parse", "HEAD"))


def initialize():
    ROOT.mkdir()
    WORK.mkdir()
    subprocess.run(["git", "init", "-q", "--bare", "-b", BRANCH, REPO], check=True)
    git("init", "-q", "-b", BRANCH)
    git("config", "user.name", "Solin Test")
    git("config", "user.email", "solin@example.test")
    git("remote", "add", "origin", str(REPO))
    (WORK / "greet.py").write_text(GREET_PYTHON)
    (WORK / "greeting.py").write_text(GREETING_MODULE)
    (WORK / ".gitignore").write_text("__pycache__/\ngreetings.db\n")
    commit("Hello")


class GitHandler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def handle_git(self):
        url = urlsplit(self.path)
        if (self.command, url.path, url.query) not in (
            ("GET", "/project.git/info/refs", "service=git-upload-pack"),
            ("POST", "/project.git/git-upload-pack", ""),
        ):
            self.send_error(404)
            return
        length = self.headers.get("Content-Length", "0")
        git_environment = dict(
            os.environ,
            GIT_PROJECT_ROOT=str(ROOT),
            GIT_HTTP_EXPORT_ALL="1",
            GIT_PROTOCOL=self.headers.get("Git-Protocol", ""),
            REQUEST_METHOD=self.command,
            PATH_INFO=url.path,
            QUERY_STRING=url.query,
            CONTENT_TYPE=self.headers.get("Content-Type", ""),
            CONTENT_LENGTH=length,
        )
        response = subprocess.run(
            ["git", "http-backend"],
            env=git_environment,
            input=self.rfile.read(int(length)),
            capture_output=True,
        )
        if response.returncode:
            print(response.stderr.decode(errors="replace"), file=sys.stderr, flush=True)
            self.send_error(502)
            return
        headers, separator, body = response.stdout.partition(b"\r\n\r\n")
        if not separator:
            self.send_error(502)
            return
        status = 200
        fields = []
        for header in headers.decode("ascii").split("\r\n"):
            key, value = header.split(": ", 1)
            if key.lower() == "status":
                status = int(value.split()[0])
            elif key.lower() != "content-length":
                fields.append((key, value))
        self.send_response(status)
        for key, value in fields:
            self.send_header(key, value)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    do_GET = handle_git
    do_POST = handle_git


def serve(address, port, certificate, key):
    server = ThreadingHTTPServer((address, int(port)), GitHandler)
    tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    tls.load_cert_chain(certificate, key)
    server.socket = tls.wrap_socket(server.socket, server_side=True)
    print("Git HTTPS origin ready.", flush=True)
    server.serve_forever()


if __name__ == "__main__":
    action, *args = sys.argv[1:]
    if action == "serve":
        serve(*args)
    elif action == "init":
        initialize()
    elif action == "advance":
        commit("Welcome")
