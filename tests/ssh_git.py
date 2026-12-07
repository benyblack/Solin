# /// script
# requires-python = ">=3.9"
# dependencies = ["pyte==0.8.2"]
# ///
"""Push to and clone a bare repository in Solin with native Git and OpenSSH."""
import argparse
import os
from pathlib import Path
import random
import re
import shlex
import subprocess
import tempfile

from gui import ROOT, build_guest, volume
from ssh import client, client_options, credentials, ready, ssh_vm


REPOSITORY = "/home/dev/project.git"
TOPIC = "topic/guest-ssh"
TAG = "v1"
PAYLOAD = random.Random(5).randbytes(96 * 1024)
UPDATED_PAYLOAD = PAYLOAD[:32768] + b"\x00\xff" * 2048 + PAYLOAD[36864:]


def git(work, *args, ssh_options=None):
    env = os.environ.copy()
    env.update(GIT_CONFIG_NOSYSTEM="1", GIT_CONFIG_GLOBAL=os.devnull,
               GIT_TERMINAL_PROMPT="0", GIT_SSH_VARIANT="ssh")
    if ssh_options is not None:
        env["GIT_SSH_COMMAND"] = shlex.join(["ssh", "-T", *ssh_options])
    return subprocess.check_output(["git", "-C", work, *args], env=env, timeout=90)


def ssh(command, *args):
    return subprocess.check_output(command + [shlex.join(args)], timeout=90)


def create_history(work):
    work.mkdir()
    git(work, "init", "--quiet", "--initial-branch=main", "--object-format=sha1")
    git(work, "config", "user.name", "Solin SSH")
    git(work, "config", "user.email", "solin@example.test")
    git(work, "config", "commit.gpgSign", "false")
    git(work, "config", "tag.gpgSign", "false")
    (work / "payload.bin").write_bytes(PAYLOAD)
    git(work, "add", "payload.bin")
    git(work, "commit", "--quiet", "--message=Add binary fixture")
    main = git(work, "rev-parse", "HEAD")
    git(work, "tag", TAG, "--message=First version")
    tag = git(work, "rev-parse", TAG)
    git(work, "switch", "--quiet", "--create", TOPIC)
    (work / "payload.bin").write_bytes(UPDATED_PAYLOAD)
    git(work, "commit", "--quiet", "--all", "--message=Update binary fixture")
    return main, git(work, "rev-parse", "HEAD"), tag


def check_clone(work, name, url, ssh_options, commits):
    main, topic, tag = commits
    git(work, "clone", "--quiet", url, name, ssh_options=ssh_options)
    clone = work / name
    assert git(clone, "branch", "--show-current") == b"main\n"
    assert git(clone, "rev-parse", "HEAD") == main
    assert git(clone, "rev-parse", "origin/" + TOPIC) == topic
    assert git(clone, "rev-parse", "origin/" + TOPIC + "^") == main
    assert git(clone, "rev-parse", TAG) == tag
    assert git(clone, "rev-parse", TAG + "^{}") == main
    assert (clone / "payload.bin").read_bytes() == PAYLOAD
    assert git(clone, "show", "origin/" + TOPIC + ":payload.bin") == UPDATED_PAYLOAD
    git(clone, "fsck", "--full", "--strict", "--no-progress")


def exercise(label, work, disk, port):
    root_key = credentials(work, "root")
    key = credentials(work, "dev")
    known = work / "known_hosts"
    command = client(key, known, port, user="dev")
    ssh_options = client_options(key, known)
    url = f"ssh://dev@127.0.0.1:{port}{REPOSITORY}"
    source = work / "source"
    commits = create_history(source)
    subprocess.run(["make", "install-git", "install-dropbear", "SOLIN_VOLUME=" + disk,
                    f"SSH_PUBLIC_KEY={root_key}.pub", f"DEV_SSH_PUBLIC_KEY={key}.pub"], cwd=ROOT, check=True)
    if label == "guest-built":
        build_guest(disk, apps=("netup", "svc", "svcd"))
    with ssh_vm(disk, port) as vm:
        ready(vm, client(root_key, known, port, first=True))
        pinned_key = known.read_bytes()
        ssh(command, "git", "init", "--bare", "--quiet", "--initial-branch=main", REPOSITORY)
        assert ssh(command, "git", "-C", REPOSITORY, "rev-parse", "--is-bare-repository") == b"true\n"
        # Retain the received pack on disk so the second boot must read Git's pack and index.
        ssh(command, "git", "-C", REPOSITORY, "config", "receive.unpackLimit", "1")
        git(source, "push", "--quiet", url, "main", TOPIC, TAG, ssh_options=ssh_options)
        check_clone(work, "first-clone", url, ssh_options, commits)
        print(f"{label}: Native Git pushed two branches and an annotated tag and cloned the full history.",
              flush=True)
    with ssh_vm(disk, port) as vm:
        ready(vm, client(root_key, known, port))
        assert known.read_bytes() == pinned_key
        files = ssh(command, "busybox", "ls", REPOSITORY + "/objects/pack").splitlines()
        packs = [name for name in files if re.fullmatch(rb"pack-[a-f0-9]{40}\.pack", name)]
        assert len(packs) == 1 and packs[0][:-5] + b".idx" in files, files
        ssh(command, "git", "-C", REPOSITORY, "fsck", "--full", "--strict", "--no-progress")
        check_clone(work, "cold-boot-clone", url, ssh_options, commits)
        print(f"{label}: A fresh clone after cold boot matched all refs, commit IDs, and binary contents.",
              flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", type=int, default=2255)
    parser.add_argument("--variant", choices=("factory", "guest-built"))
    args = parser.parse_args()
    labels = (args.variant,) if args.variant else ("factory", "guest-built")
    for label in labels:
        with tempfile.TemporaryDirectory(prefix="solin-ssh-git-") as directory, volume() as disk:
            exercise(label, Path(directory), disk, args.port)
