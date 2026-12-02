"""Install greet and its message as one package, then interrupt an upgrade in Solin."""
import os
from pathlib import Path
import struct
import subprocess
import tempfile

from milestones import edit
from rename_recovery import CHECKPOINT, checkpoint_fault, cut_power, read_roots
from shell_tools import boot


def check(vm, version, greeting):
    assert vm("pkg list") == f"greet {version}\n"
    assert vm("cat /share/greet/message.txt") == greeting + "\n"
    assert vm("greet") == greeting + "\n"
    assert "consistent" in vm("fsck")


def run(volume):
    with boot(volume) as vm:
        assert vm("cc --user /user/greet-file.c -o /greet.elf") == ""
        assert vm("echo 'Hello from greet 2.0' > /message.txt") == ""
        assert vm("pkg build /user/greet.manifest /greet.spkg") == ""
        inspect = vm("pkg inspect /greet.spkg")
        assert "Exec: /bin/greet" in inspect and "Data: /share/greet/message.txt" in inspect, inspect
        assert vm("pkg install /greet.spkg") == "Installed greet 2.0.\n"
    with boot(volume) as vm:
        check(vm, "2.0", "Hello from greet 2.0")
        print("Cold boot: greet 2.0 printed /share/greet/message.txt.", flush=True)
        for command in ("rm /share/greet/message.txt", "mv /share/greet /archive",
                        "echo corrupt > /share/greet/message.txt"):
            assert vm(command), command
        assert vm("cd /var/lib/pkg/greet") == ""
        assert "Directory is in use" in vm("pkg remove greet")
        assert "Directory is in use" in vm("pkg install /greet.spkg")
        assert vm("pwd") == "/var/lib/pkg/greet\n"
        assert vm("cd /") == ""
        check(vm, "2.0", "Hello from greet 2.0")
        assert vm("pkg build /user/greet.manifest /again.spkg") == ""
        assert vm("pkg digest /greet.spkg") == vm("pkg digest /again.spkg")
        for i, bad in enumerate(("/share/../etc/key", "/share/greet//message.txt",
                                 "/var/lib/pkg/greet", "/share/" + "a" * 32)):
            edit(vm, f"/bad{i}", f"package bad 1\ndata {bad} /message.txt\n")
            assert vm(f"pkg build /bad{i} /again.spkg"), bad
        assert vm("pkg digest /greet.spkg") == vm("pkg digest /again.spkg")
        assert vm("write /share/keep mine") == ""
        assert vm("touch /empty") == ""
        assert vm("echo 'Greetings from 2.1' > /next-message") == ""
        # A distinct executable detects a mixed binary/message after a torn update.
        source = vm("cat /user/greet-file.c").replace("char buffer[256];",
                'if (!write_string(1, "v2.1 ")) return 1;\n    char buffer[256];')
        edit(vm, "/greet21.c", source)
        assert vm("cc --user /greet21.c -o /next.elf") == ""
        rows = ("package greet 2.1\nexec /bin/greet /next.elf\n"
                "data /share/greet/message.txt /next-message\ndata /share/greet/empty /empty\n")
        edit(vm, "/next.manifest", rows)
        edit(vm, "/collision", rows + "data /share/keep /next-message\n")
        assert vm("pkg build /collision /collision.spkg") == ""
        assert "Installed" not in vm("pkg install /collision.spkg")
        check(vm, "2.0", "Hello from greet 2.0")
        assert vm("pkg build /next.manifest /next.spkg") == ""
    with tempfile.TemporaryDirectory() as tmp:
        fault = Path(os.path.realpath(tmp)) / "fault.cfg"
        checkpoint_fault(fault)
        cut_power(volume, fault, guest_command="pkg install /next.spkg")
    with boot(volume) as vm:
        check(vm, "2.0", "Hello from greet 2.0")
        assert "empty" not in vm("ls /share/greet").splitlines()
        assert vm("pkg install /next.spkg") == "Installed greet 2.1.\n"
    with boot(volume) as vm:
        assert vm("greet") == "v2.1 Greetings from 2.1\n"
        assert vm("cat /share/greet/message.txt") == "Greetings from 2.1\n"
        assert vm("pkg list") == "greet 2.1\n"
        assert "empty" in vm("ls /share/greet").splitlines()
        assert vm("pkg remove greet") == "Removed greet.\n"
    with boot(volume) as vm:
        assert vm("pkg list") == "" and "greet" not in vm("ls /bin").splitlines()
        assert "message.txt" not in vm("ls /share/greet").splitlines()
        assert vm("cat /share/keep") == "mine\n"
        assert "consistent" in vm("fsck")
    print("Atomic multi-file upgrade, path ownership, empty data, removal, and cold recovery passed.")


def batch_power_cut(volume):
    # The repository stages files before activation. Stop on the checkpoint of
    # the same batch syscall, independently of HTTP temporary-file writes.
    with boot(volume) as vm:
        edit(vm, "/app.plan", "package pair 1\nexec /bin/pair /greet.elf\nrequires pair-data 1\n")
        edit(vm, "/data.plan", "package pair-data 1\ndata /share/greet/message.txt /message.txt\n")
        assert vm("pkg build /app.plan /app.spkg") == ""
        assert vm("pkg build /data.plan /data.spkg") == ""
        edit(vm, "/activate.c", """#include "/user/pkg-local.h"
int main(void) {
    const char *names[] = {"/app.spkg", "/data.spkg"};
    struct solin_pkg_install plans[2];
    for (unsigned i = 0; i < 2; ++i) {
        struct pkg_package pkg;
        unsigned long bytes;
        unsigned char *image = pkg_read(names[i], PKG_FILE_LIMIT, &bytes);
        if (!image || pkg_parse(image, bytes, &pkg)) return 1;
        pkg_prepare_install(&plans[i], &pkg, names[i], image, bytes);
    }
    return pkg_install_plan(plans, 2);
}
""")
        assert vm("cc --user /activate.c -o /activate") == ""
    with tempfile.TemporaryDirectory() as tmp:
        fault = Path(os.path.realpath(tmp)) / "pair.cfg"
        checkpoint_fault(fault)
        cut_power(volume, fault, guest_command="/activate")
    with boot(volume) as vm:
        assert vm("pkg list") == "" and "pair" not in vm("ls /bin").splitlines()
        assert "message.txt" not in vm("ls /share/greet").splitlines()
        assert "consistent" in vm("fsck")
    def generation():
        roots = read_roots(volume)
        return max(struct.unpack_from("<Q", roots, i + 8)[0] for i in (0, CHECKPOINT))
    before = generation()
    with boot(volume) as vm:
        report = vm("/activate")
        assert set(report.splitlines()) == {"Installed pair 1.", "Installed pair-data 1."}, report
    assert generation() == before + 1
    with boot(volume) as vm:
        assert vm("pair") == "Hello from greet 2.0\n"
        assert set(vm("pkg list").splitlines()) == {"pair 1", "pair-data 1"}
        assert "required by pair." in vm("pkg remove pair-data")
    print("Both packages recovered together and activated in a single filesystem checkpoint.")


if __name__ == "__main__":
    volume = subprocess.check_output(["docker", "volume", "create"], text=True).strip()
    try:
        run(volume)
        batch_power_cut(volume)
    finally:
        subprocess.run(["docker", "volume", "rm", volume], check=True, stdout=subprocess.DEVNULL)
