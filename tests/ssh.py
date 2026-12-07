# /// script
# requires-python = ">=3.9"
# dependencies = ["pyte==0.8.2"]
# ///
"""Drive a real host OpenSSH client against factory and guest-built Solin."""
import argparse
from contextlib import contextmanager
from pathlib import Path
import subprocess
import tempfile
import time

from gui import ROOT, build_guest, volume
from ssh_terminal import interactive_ssh


@contextmanager
def ssh_vm(disk, port):
    # Keep serial input untouched until the SSH checks have finished.
    with tempfile.TemporaryFile() as output:
        vm = subprocess.Popen(["make", "ssh-vm", "SOLIN_VOLUME=" + disk,
                               f"SOLIN_SSH_PORT={port}"], cwd=ROOT, stdin=subprocess.PIPE,
                              stdout=output, stderr=subprocess.STDOUT)
        try:
            yield vm
        finally:
            if vm.poll() is None:
                vm.stdin.write(b"poweroff\n")
                vm.stdin.flush()
                try:
                    vm.wait(timeout=15)
                except subprocess.TimeoutExpired:
                    containers = subprocess.check_output(
                        ["docker", "ps", "-q", "--filter", "volume=" + disk], text=True).split()
                    if containers:
                        subprocess.run(["docker", "rm", "-f", *containers], check=True)
                    vm.wait(timeout=10)
            vm.stdin.close()
            if vm.returncode:
                output.seek(0)
                print(output.read().decode(errors="replace")[-2000:])


def credentials(directory, name):
    key = directory / name
    subprocess.run(["ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-f", str(key)], check=True)
    return key


def client_options(key, known, *, first=False):
    return ["-F", "/dev/null", "-i", str(key), "-o", "IdentitiesOnly=yes", "-o", "IdentityAgent=none",
            "-o", "BatchMode=yes", "-o", "ConnectTimeout=3",
            "-o", "HostKeyAlgorithms=ssh-ed25519", "-o", "GlobalKnownHostsFile=/dev/null",
            "-o", "UserKnownHostsFile=" + str(known),
            "-o", "StrictHostKeyChecking=" + ("accept-new" if first else "yes")]


def client(key, known, port, *, first=False, tty=False, user="root"):
    return ["ssh", "-tt" if tty else "-T", "-p", str(port),
            *client_options(key, known, first=first), user + "@127.0.0.1"]


def ready(vm, command):
    until = time.monotonic() + 120
    while True:
        result = subprocess.run(command + ["uname"], capture_output=True, timeout=15)
        if result.returncode == 0:
            assert result.stdout == b"Solin aarch64\n", result.stdout
            return
        assert (vm is None or vm.poll() is None) and time.monotonic() < until, (result.returncode, result.stderr)
        time.sleep(0.25)


def exercise(label, port, work, key, wrong):
    known = work / (label + ".known_hosts")
    command = client(key, known, port)
    with volume() as disk:
        if label == "guest-built":
            build_guest(disk, apps=("netup", "svc", "svcd"))
        subprocess.run(["make", "install-dropbear", "install-htop", "SOLIN_VOLUME=" + disk,
                        "SSH_PUBLIC_KEY=" + str(key) + ".pub"], cwd=ROOT, check=True)
        with ssh_vm(disk, port) as vm:
            ready(vm, client(key, known, port, first=True))
            print(f"{label}: ssh -p {port} root@127.0.0.1 uname → Solin aarch64", flush=True)
            host_key = known.read_bytes()
            assert len(host_key.splitlines()) == 1
            unknown = subprocess.run(client(wrong, known, port) + ["uname"], capture_output=True, timeout=15)
            assert unknown.returncode == 255 and b"Permission denied (publickey)" in unknown.stderr, unknown.stderr
            assert subprocess.run(command + ["exit 7"], timeout=15).returncode == 7
            subprocess.run(command + ["printf '%s\\n' ssh-persisted > /root/ssh-test-note"], check=True, timeout=15)
            interactive_ssh(client(key, known, port, tty=True))
            print(f"{label}: key rejection, exit status, interactive htop, resize, arrows and q passed.", flush=True)
        with ssh_vm(disk, port) as vm:
            ready(vm, command)
            assert subprocess.check_output(command + ["cat /root/ssh-test-note"], timeout=15) == b"ssh-persisted\n"
            assert known.read_bytes() == host_key
        print(f"{label}: cold boot accepted the pinned host key and preserved the remote file before console input.", flush=True)
        return host_key.split()[2]


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", type=int, default=2222)
    parser.add_argument("--variant", choices=("factory", "guest-built"))
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="solin-ssh-") as directory:
        work = Path(directory)
        key, wrong = credentials(work, "accepted"), credentials(work, "unknown")
        labels = (args.variant,) if args.variant else ("factory", "guest-built")
        identities = [exercise(label, args.port, work, key, wrong) for label in labels]
        assert len(set(identities)) == len(identities), "Fresh disks shared a host key"
