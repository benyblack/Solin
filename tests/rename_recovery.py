"""Stop a VM on the metadata write for mv, then remount its disk after a power cut."""
import json
import os
from pathlib import Path
import struct
import subprocess
import tempfile
import time
import uuid

from shell_tools import Console, IMAGE, boot


def status(container):
    # The monitor is accessible only inside the container's network namespace.
    query = """
exec 3<>/dev/tcp/127.0.0.1/4444
read -r greeting <&3
echo '{"execute":"qmp_capabilities"}' >&3
read -r response <&3
echo '{"execute":"query-status"}' >&3
while read -r response <&3; do
    case "$response" in *'"status"'*) echo "$response"; exit 0;; esac
done
exit 1
"""
    raw = subprocess.check_output(["docker", "exec", container, "bash", "-ec", query], timeout=5)
    return json.loads(raw)["return"]["status"]


def cut_power(volume, config, *, during_boot=False, guest_command="mv replacement current"):
    name = "solin-interrupt-" + uuid.uuid4().hex
    ram_mib = subprocess.check_output(
        ["docker", "run", "--rm", "--entrypoint", "cat", IMAGE, "/usr/share/solin/ram-mib"], text=True,
    ).strip()
    # Limit the injected fault to a filesystem root checkpoint.
    command = [
        "docker", "run", "--rm", "-i", "--name", name, "--network", "none",
        "-v", volume + ":/data", "-v", str(config) + ":/fault.cfg:ro",
        "--entrypoint", "qemu-system-aarch64", IMAGE,
        "-machine", "virt,gic-version=2,highmem-ecam=off", "-device", "i6300esb,addr=1", "-cpu", "cortex-a53", "-m", ram_mib + "M",
        "-nodefaults", "-display", "none", "-serial", "stdio", "-nic", "none",
        "-qmp", "tcp:127.0.0.1:4444,server=on,wait=off",
        "-global", "virtio-mmio.force-legacy=false",
        "-drive", "if=none,id=storage,file=blkdebug:/fault.cfg:/data/solin.img,"
                  "format=raw,cache=writethrough,werror=stop",
        "-device", "virtio-blk-device,drive=storage", "-kernel", "/boot.elf",
    ]
    with subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                          stderr=subprocess.STDOUT) as vm:
        try:
            guest = Console(vm)
            if during_boot:
                guest.until(b"Solin bootloader")
            else:
                guest.until()
                assert status(name) == "running"
                guest.send((guest_command + "\n").encode())
            deadline = time.monotonic() + 10
            while status(name) != "io-error":
                assert time.monotonic() < deadline, "the VM never stopped on the checkpoint write"
                time.sleep(0.05)
        finally:
            subprocess.run(["docker", "rm", "-f", name], capture_output=True)
            vm.wait(timeout=10)


CHECKPOINT = 64 * 1024


def checkpoint_fault(config):
    config.write_text("".join(
        f'[inject-error]\nevent = "write_aio"\nsector = "{sector}"\nerrno = "5"\nonce = "on"\n'
        for sector in (0, CHECKPOINT // 512)))


def checkpoint_io(volume, *args, data=None):
    command = ["docker", "run", "--rm", "-i", "-v", volume + ":/data", "--entrypoint",
               "dd", IMAGE, "status=none", f"bs={CHECKPOINT}", *args]
    return subprocess.check_output(command, input=data)


def read_roots(volume):
    return checkpoint_io(volume, "if=/data/solin.img", "count=2")


def check_payload_corruption(volume):
    # Corrupt an interior block so the filesystem has to check every block in
    # a batched read, including the ones after its first successful block.
    marker = "solin-fsck-data-" + uuid.uuid4().hex
    command = ["docker", "run", "--rm", "-i", "-v", volume + ":/data", "--entrypoint"]
    with tempfile.TemporaryDirectory() as temp:
        fixture = Path(temp).resolve() / "integrity"
        fixture.write_bytes(b"A" * (5 * 4096) + marker.encode() + b"B" * (5 * 4096))
        subprocess.run(["docker", "run", "--rm", "-v", volume + ":/data",
                        "-v", str(fixture) + ":/fixture:ro", "--entrypoint", "disktool", IMAGE,
                        "install-file", "/data/solin.img", "/integrity", "/fixture"], check=True)
    output = subprocess.check_output(command + ["grep", IMAGE, "-aboF", marker, "/data/solin.img"])
    offsets = {int(line.split(b":", 1)[0]) for line in output.splitlines()}
    assert len(offsets) == 1, offsets
    subprocess.run(command +
                   ["dd", IMAGE, "of=/data/solin.img", "bs=1", f"seek={offsets.pop()}",
                    "conv=notrunc,fsync", "status=none"], input=b"X", check=True)
    with boot(volume) as sh:
        result = sh("cat integrity")
        assert "I/O failed. Check the disk." in result and "AAAA" not in result, result
        assert "Filesystem check failed" in sh("fsck")
    checked = subprocess.run(command + ["disktool", IMAGE, "check", "/data/solin.img"],
                             capture_output=True)
    assert checked.returncode != 0 and b"check failed" in checked.stderr, checked


def main():
    volume = subprocess.check_output(["docker", "volume", "create"], text=True).strip()
    try:
        with boot(volume) as sh:
            assert sh("write current complete-old-file") == ""
            assert sh("write replacement complete-new-file") == ""
        with tempfile.TemporaryDirectory() as temp:
            config = Path(os.path.realpath(temp)) / "fault.cfg"
            checkpoint_fault(config)
            cut_power(volume, config)
        with boot(volume) as sh:
            assert sh("cat current") == "complete-old-file\n"
            assert sh("cat replacement") == "complete-new-file\n"
            assert "Filesystem is consistent" in sh("fsck")
        before = read_roots(volume)
        with boot(volume) as sh:
            assert sh("mv replacement current") == ""
        after = read_roots(volume)
        generations = [struct.unpack_from("<Q", after, start + 8)[0] for start in (0, CHECKPOINT)]
        index = int(generations[1] > generations[0])
        base = index * CHECKPOINT
        # Simulate the controller persisting only the first 16 bytes of the new
        # root (generation and checksum). Its remaining metadata stays old.
        torn = after[base:base + 16] + before[base + 16:base + CHECKPOINT]
        assert torn != after[base:base + CHECKPOINT] and torn != before[base:base + CHECKPOINT]
        checkpoint_io(volume, "of=/data/solin.img", f"seek={index}", "conv=notrunc,fsync", data=torn)
        with boot(volume) as sh:
            assert sh("cat current") == "complete-old-file\n"
            assert sh("cat replacement") == "complete-new-file\n"
            assert "Filesystem is consistent" in sh("fsck")
            assert sh("mv replacement current") == ""
        with boot(volume) as sh:
            assert sh("cat current") == "complete-new-file\n"
            assert "File not found" in sh("cat replacement")
            assert "Filesystem is consistent" in sh("fsck")
        check_payload_corruption(volume)
    finally:
        subprocess.run(["docker", "volume", "rm", volume], check=True, stdout=subprocess.DEVNULL)
    print("Recovering the interrupted rename and retrying it after a cold start passed.")


if __name__ == "__main__":
    main()
