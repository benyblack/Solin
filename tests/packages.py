"""Build packages inside Solin and interrupt live package transactions on a disposable disk."""
from contextlib import ExitStack
from pathlib import Path
import hashlib
import os
import struct
import subprocess
import tempfile

from milestones import edit
from native_tools import extract
from rename_recovery import CHECKPOINT, checkpoint_fault, checkpoint_io, cut_power, read_roots
from shell_tools import IMAGE, boot


OPEN_DURING_UPGRADE = """#include <api.h>
int main(void) {
    int old = fd_open("/bin/greet", SOLIN_FD_RDONLY);
    int reference = fd_open("/elf1.0", SOLIN_FD_RDONLY);
    const char *args[] = {"pkg", "install", "/greet2.0.spkg"};
    struct solin_spawn_options options = {0, 1, 2, SOLIN_SPAWN_SAME_GROUP, 0};
    long child = process_spawn("/bin/pkg", 3, args, &options);
    int status;
    if (old < 0 || reference < 0 || child < 1 ||
        process_wait(child, &status, 0) != child || status != 0) return 1;
    unsigned char a[256], b[256];
    long count;
    do {
        count = fd_read(reference, a, sizeof(a));
        if (count < 0 || count != fd_read(old, b, sizeof(b))) return 2;
        for (long i = 0; i < count; ++i)
            if (a[i] != b[i]) return 3;
    } while (count);
    print("open file preserved\\n");
    return 0;
}
"""


def build_greet(vm, version):
    source = f'#include <api.h>\nint main(void) {{ print("greet {version}\\n"); return 0; }}\n'
    path = "/user/greet.c"
    if version != "1.0":
        path = f"/greet{version}.c"
        edit(vm, path, source)
    assert vm(f"cc --user {path} -o /elf{version}") == ""
    assert vm(f"/elf{version}") == f"greet {version}\n"
    report = vm(f"pkg build greet {version} /elf{version} /greet{version}.spkg")
    description = vm(f"pkg inspect /greet{version}.spkg")
    assert version in description and "greet" in description, (report, description)


def installed(vm, version):
    listing = vm("pkg list")
    if version is None:
        assert listing == "" and "greet" not in vm("ls /bin").splitlines(), listing
    else:
        assert listing == f"greet {version}\n", listing
        assert vm("greet") == f"greet {version}\n"
    assert "consistent" in vm("fsck")


def install(vm, version):
    message = vm(f"pkg install /greet{version}.spkg")
    assert f"Installed greet {version}." in message, message
    installed(vm, version)


def prepare(volume):
    with boot(volume) as vm:
        # First use the shipping guest toolchain, then use the rebuilt pkg and
        # kernel for the complete installation and recovery tests.
        build_greet(vm, "1.0")
        assert "Userland staged" in vm("build-userland", timeout=180)
        assert vm("mv /ubuild/bin/pkg /bin/pkg") == ""
        assert "ld /kbuild/solin.elf" in vm("build-kernel", timeout=180)
        assert "staged" in vm("release-install /kbuild/solin.elf /ubuild/bin")
    with boot(volume) as vm:
        assert "Booting trial release." in vm.startup, vm.startup
        build_greet(vm, "2.0")
        report = vm("pkg build greet 1.0 /elf1.0 /copy.spkg")
        assert vm("pkg digest /copy.spkg") == vm("pkg digest /greet1.0.spkg"), report
        assert vm("pkg build ../greet 1.0 /elf1.0 /copy.spkg")
        assert vm("pkg digest /copy.spkg") == vm("pkg digest /greet1.0.spkg")
        edit(vm, "/change.c", """#include <api.h>
int main(int argc, char **argv) {
    unsigned char buf[32768];
    long n = file_read("/greet1.0.spkg", buf, sizeof(buf));
    if (argc != 2 || n < 128) return 1;
    if (argv[1][0] == 't') --n;
    else if (argv[1][0] == 'n') buf[16] ^= 1;
    else buf[n - 1] ^= 1;
    return file_write("/bad.spkg", buf, n, 0) != n;
}
""")
        assert vm("cc --user /change.c -o /change") == ""
        for defect in ("truncate", "name", "payload"):
            assert vm("/change " + defect) == ""
            assert vm("pkg inspect /bad.spkg") != vm("pkg inspect /greet1.0.spkg")
            assert "Installed" not in vm("pkg install /bad.spkg")
            installed(vm, None)
        assert vm("pkg build pwd 1.0 /elf1.0 /reserved.spkg") == ""
        assert "reserved command" in vm("pkg install /reserved.spkg")
        installed(vm, None)
        assert vm("write /bin/greet unrelated") == ""
        assert "Installed" not in vm("pkg install /greet1.0.spkg")
        assert vm("cat /bin/greet") == "unrelated\n" and vm("pkg list") == ""
        assert vm("rm /bin/greet") == ""
        assert vm("mkdir /var") == "" and vm("mkdir /var/lib") == ""
        assert vm("write /var/lib/pkg existing-data") == ""
        assert "Installed" not in vm("pkg install /greet1.0.spkg")
        assert vm("cat /var/lib/pkg") == "existing-data\n" and vm("pkg list") == ""
        assert vm("rm /var/lib/pkg") == ""
        install(vm, "1.0")
        for command in ("rm /bin/greet", "mv /bin/greet /moved", "mv /var/lib /moved",
                        "write /var/lib/pkg/greet bogus", "echo bogus > /bin/greet"):
            assert vm(command), command
        installed(vm, "1.0")
        edit(vm, "/held.c", OPEN_DURING_UPGRADE)
        assert vm("cc --user /held.c -o /held") == ""
        assert "open file preserved" in vm("/held")
        installed(vm, "2.0")
        assert vm("pkg install /greet1.0.spkg > /job1 &")
        assert vm("pkg install /greet2.0.spkg > /job2 &")
        for target in ("1", "2"):
            for attempt in range(50):
                if f"Installed greet {target}.0." in vm("cat /job" + target):
                    break
            else:
                raise AssertionError("Package job failed: " + target)
        version = vm("pkg list").split()[1]
        assert version in ("1.0", "2.0")
        installed(vm, version)
        install(vm, "1.0")
        assert "Removed " not in vm("pkg remove sh")
        assert vm("echo ready") == "ready\n"
    host_install = subprocess.run(["docker", "run", "--rm", "--network", "none", "-v",
                                   volume + ":/data", IMAGE, "install", "/bin/greet"],
                                  capture_output=True, text=True)
    assert host_install.returncode and "Use pkg" in host_install.stderr, host_install.stderr
    blob = extract(volume, "/greet1.0.spkg")
    elf = extract(volume, "/elf1.0")
    assert blob[:8] == b"SOLINPKG" and struct.unpack_from("<II", blob, 8) == (1, len(elf))
    assert blob[80:112] == hashlib.sha256(blob[:80] + elf).digest()
    assert blob[112:] == elf
    with boot(volume) as vm:
        assert vm("pkg digest /greet1.0.spkg").strip() == hashlib.sha256(blob).hexdigest()
    print("Both greet versions built and ran inside Solin. Tampered archives and unrelated files were handled correctly.", flush=True)


def recovery(volume):
    with tempfile.TemporaryDirectory() as tmp:
        fault = Path(os.path.realpath(tmp)) / "pkg-fault.cfg"
        checkpoint_fault(fault)
        cut_power(volume, fault, guest_command="pkg install /greet2.0.spkg")
        with boot(volume) as vm:
            installed(vm, "1.0")
        before = read_roots(volume)
        with boot(volume) as vm:
            install(vm, "2.0")
        after = read_roots(volume)
        previous = [struct.unpack_from("<Q", before, i + 8)[0] for i in (0, CHECKPOINT)]
        latest = [struct.unpack_from("<Q", after, i + 8)[0] for i in (0, CHECKPOINT)]
        assert max(latest) == max(previous) + 1, (previous, latest)
        index = latest.index(max(latest))
        start = index * CHECKPOINT
        torn = after[start:start + 16] + before[start + 16:start + CHECKPOINT]
        assert torn != after[start:start + CHECKPOINT]
        checkpoint_io(volume, "of=/data/solin.img", f"seek={index}", "conv=notrunc,fsync", data=torn)
        with boot(volume) as vm:
            installed(vm, "1.0")
            install(vm, "2.0")
        cut_power(volume, fault, guest_command="pkg remove greet")
        with boot(volume) as vm:
            installed(vm, "2.0")
            assert "Removed greet." in vm("pkg remove greet")
        with boot(volume) as vm:
            installed(vm, None)
    print("A cut before publication and a torn upgrade checkpoint restored v1. A cut during removal preserved v2.", flush=True)


if __name__ == "__main__":
    with ExitStack() as stack:
        volume = subprocess.check_output(["docker", "volume", "create"], text=True).strip()
        stack.callback(subprocess.run, ["docker", "volume", "rm", volume], check=True,
                       stdout=subprocess.DEVNULL)
        prepare(volume)
        recovery(volume)
