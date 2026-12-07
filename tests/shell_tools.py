"""Run after make build. Exercises the shell against a private, disposable disk."""
import os
import re
import selectors
import subprocess
import time
import uuid
from contextlib import contextmanager


IMAGE = os.environ.get("SOLIN_TEST_IMAGE", "solin-vm")


class Console:
    def __init__(self, vm):
        self.vm = vm
        self.pending = bytearray()

    def until(self, marker=b"solin# ", timeout=15):
        deadline = time.monotonic() + timeout
        with selectors.DefaultSelector() as selector:
            selector.register(self.vm.stdout, selectors.EVENT_READ)
            while marker not in self.pending:
                assert selector.select(max(0, deadline - time.monotonic())), bytes(self.pending[-1000:])
                chunk = os.read(self.vm.stdout.fileno(), 4096)
                assert chunk, bytes(self.pending[-1000:])
                self.pending.extend(chunk)
        end = self.pending.index(marker)
        output = self.pending[:end].decode().replace("\r", "")
        del self.pending[:end + len(marker)]
        return output

    def send(self, data):
        self.vm.stdin.write(data)
        self.vm.stdin.flush()

    def __call__(self, line, timeout=15):
        self.send((line + "\n").encode())
        result = self.until(timeout=timeout)
        echo = line + "\n"
        assert result.startswith(echo), result
        return result[len(echo):]


@contextmanager
def boot(volume, *, peer=None, link=None, lan=None, capture=False, hard_poweroff=False, startup_timeout=15):
    name = "solin-test-" + uuid.uuid4().hex
    command = ["docker", "run", "--rm", "-i", "--name", name, "--network",
               "container:" + lan if lan else "none", "-v", volume + ":/data"]
    if lan:
        assert peer in ("lan-a", "lan-b") and not link
        command.extend(["--device", "/dev/net/tun"])
    elif peer:
        assert peer in ("peer-a", "peer-b") and link
        command.extend(["-v", link + ":/link"])
    command.append(IMAGE)
    if peer:
        command.append(peer)
        if capture:
            command.extend(["-object", "filter-dump,id=trace,netdev=wire,file=/data/link.pcap"])
    vm = subprocess.Popen(
        command,
        stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
    )
    console = Console(vm)
    try:
        console.startup = console.until(timeout=startup_timeout)
        assert "Storage unavailable" not in console.startup, console.startup
        yield console
        if hard_poweroff:
            subprocess.run(["docker", "kill", "--signal", "SIGKILL", name], check=True,
                           stdout=subprocess.DEVNULL)
            assert vm.wait(timeout=10) == 137
        else:
            console.send(b"poweroff\n")
            assert vm.wait(timeout=10) == 0
    finally:
        if vm.poll() is None:
            subprocess.run(["docker", "rm", "-f", name], check=False, capture_output=True)
            vm.wait(timeout=10)
        vm.stdin.close()
        vm.stdout.close()


def main():
    volume = subprocess.check_output(["docker", "volume", "create"], text=True).strip()
    try:
        with boot(volume) as cmd:
            initial = cmd("ls")
            assert "bin/" in initial.splitlines()
            assert cmd("uname") == "Solin aarch64\n"
            assert cmd("echo hello world") == "hello world\n"
            processes = [line.split() for line in cmd("ps").splitlines()[1:]]
            assert any(pid == "1" and name == "init" and state in ("waiting", "runnable")
                       for pid, state, name in processes), processes
            assert any(name == "sh" and state in ("waiting", "runnable")
                       for _, state, name in processes), processes
            assert any(row[1:] == ["running", "ps"] for row in processes), processes
            memory = re.fullmatch(r"RAM \(KiB\)  total (\d+)  reserved (\d+)  free (\d+)\n", cmd("free"))
            assert memory
            total, reserved, free = map(int, memory.groups())
            assert reserved > 0 and free > 0 and reserved + free == total
            assert cmd("mkdir work") == ""
            assert cmd("mkdir work/sub/") == ""
            assert cmd("mkdir work/sub") == "File exists.\n"
            assert cmd("touch missing/file") == "Directory not found.\n"
            assert cmd("touch work/sub/note") == ""
            assert cmd("cat /work/sub/note") == ""
            assert cmd("write work/sub/note important") == ""
            before = int(cmd("ls -l work/sub/note").split()[1])
            time.sleep(1.1)
            assert int(cmd("uptime").split()[0]) >= 1
            assert cmd("touch /work/sub/note") == ""
            assert int(cmd("ls -l work/sub/note").split()[1]) > before > 0
            assert cmd("touch hello") == ""
            assert cmd("run hello") == "Hello from user mode!\n"
            assert cmd("rm work") == "Directory is not empty.\n"
            assert cmd("ls work") == "sub/\n"
            assert cmd("ls work/sub/note/") == "Not a directory.\n"
            assert "Solin | ARM64" in cmd("reboot")
            assert cmd("cat work/sub/../sub/note") == "important\n"
        subprocess.run(["docker", "run", "--rm", "-v", volume + ":/data", IMAGE,
                        "install", "work/tool"], check=True)
        with boot(volume) as cmd:
            assert cmd("run work/tool") == "Hello from user mode!\n"
            assert cmd("rm work/sub/note") == ""
            assert cmd("rm work/sub/.") == "Use the directory's own name to remove it.\n"
            assert cmd("rm work/sub") == ""
            assert cmd("rm work/tool") == ""
            assert cmd("rm work") == ""
            assert cmd("ls") == initial
    finally:
        subprocess.run(["docker", "volume", "rm", volume], check=True, stdout=subprocess.DEVNULL)
    print("All twelve shell commands passed.")


if __name__ == "__main__":
    main()
