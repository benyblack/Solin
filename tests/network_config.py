"""Cold-boot two Solin guests and exercise saved settings, DHCP and DNS."""
from contextlib import ExitStack
from pathlib import Path
import re
import struct
import subprocess
import time
import uuid

from milestones import background, edit
from shell_tools import IMAGE, boot

ROOT = Path(__file__).resolve().parents[1]
SERVER = "10.0.0.254"
ADDRESS = ("10.0.0.11", "10.0.0.2")


def docker(*args):
    return subprocess.check_output(["docker", *args], text=True, stderr=subprocess.STDOUT)


def wait(read, expect, timeout=15):
    until = time.monotonic() + timeout
    while True:
        report = read()
        if expect(report):
            return report
        assert time.monotonic() < until, report
        time.sleep(0.3)


def prepare(volume, address):
    with boot(volume) as vm:
        assert vm("netstat") == "eth0 unavailable\n"
        assert vm(f"write /etc/network.conf static {address} 255.255.255.0 0.0.0.0 {SERVER}") == ""
        assert vm("netup") == ""
        # Exercise the installed SDK, and cold boot the guest-built kernel and init.
        result = vm("build-userland", timeout=180)
        assert "Userland staged" in result, result
        for program in ("netup", "dhcp", "lookup", "ping", "fetch"):
            assert vm(f"mv /ubuild/bin/{program} /bin/{program}") == ""
        result = vm("build-kernel", timeout=180)
        assert "ld /kbuild/solin.elf" in result, result
        assert "staged" in vm("release-install /kbuild/solin.elf /ubuild/bin")
        check_socket_api(vm)


def check_socket_api(vm):
    edit(vm, "/deadline.c", """#include <api.h>
int main(void) {
    struct solin_sockaddr_in local = {SOLIN_AF_INET, 0, SOLIN_INADDR_ANY};
    int fd = socket(SOLIN_AF_INET, SOLIN_SOCK_DGRAM, 0);
    char byte;
    if (fd < 0 || bind(fd, &local)) return 1;
    if (recvfrom_timeout(fd, &byte, 1, 0, 0) != SOLIN_NET_TIMED_OUT) return 2;
    if (recvfrom_timeout(fd, &byte, 1, 0, 100) != SOLIN_NET_TIMED_OUT) return 3;
    if (fd_close(fd)) return 4;
    fd = socket(SOLIN_AF_INET, SOLIN_SOCK_DGRAM, SOLIN_IPPROTO_DHCP);
    if (fd < 0 || dhcp_client_pid() != 0 || bind(fd, &local) != SOLIN_NET_INVALID) return 5;
    local.port = 68;
    if (bind(fd, &local) || dhcp_client_pid() <= 0) return 6;
    int second = socket(SOLIN_AF_INET, SOLIN_SOCK_DGRAM, SOLIN_IPPROTO_DHCP);
    if (second < 0 || bind(second, &local) != SOLIN_NET_ADDRESS_IN_USE || fd_close(second)) return 7;
    struct solin_sockaddr_in peer = {SOLIN_AF_INET, 53, 0xffffffff};
    if (sendto(fd, &byte, 1, &peer) != SOLIN_NET_INVALID) return 8;
    if (fd_close(fd) || dhcp_client_pid() != 0) return 9;
    print("timeout passed\\n");
    return 0;
}
""")
    assert vm("cc --user /deadline.c -o /deadline") == ""
    assert vm("/deadline") == "timeout passed\n"


def cold_static(volumes):
    for vol, address in zip(volumes, ADDRESS):
        prepare(vol, address)
    with boot(volumes[0], peer="peer-a", link=volumes[2]) as a, boot(
            volumes[1], peer="peer-b", link=volumes[2]) as b:
        for i, vm in enumerate((a, b)):
            assert "Booting trial release." in vm.startup, vm.startup
            other = ADDRESS[1 - i]
            assert "inet " + ADDRESS[i] in vm("ifconfig")
            assert vm(f"ping {other}") == f"Reply from {other}\n"
            assert vm("cat /etc/resolv.conf") == f"nameserver {SERVER}\n"
            assert vm("write /etc/network.conf dhcp") == ""
    print("Both cold-booted Solin kernels applied saved settings and pinged the other VM.", flush=True)


def service_lifecycle(volumes, service):
    with boot(volumes[0], peer="lan-a", lan=service, capture=True) as a, boot(
            volumes[1], peer="lan-b", lan=service) as b:
        for i, vm in enumerate((a, b)):
            wait(lambda: vm("ifconfig"), lambda s: "inet " + ADDRESS[i] in s)
            assert "gateway " + SERVER in vm("ifconfig")
            assert vm("cat /etc/resolv.conf") == f"nameserver {SERVER}\n"
            assert vm("netup") == ""
            assert len(re.findall(r"(?m)\bdhcp$", vm("ps"))) == 1
        assert a("lookup files.solin.test") == ADDRESS[1] + "\n"
        assert a("lookup FILES.SOLIN.TEST.") == ADDRESS[1] + "\n"
        reply = a("ping files.solin.test")
        assert f"Reply from {ADDRESS[1]}" in reply, reply
        assert "Host not found" in a("lookup missing.solin.test")
        assert b("mkdir /site") == ""
        edit(b, "/site/demo.c", '#include <api.h>\nint main(void) { print("fetched by name\\n"); return 0; }\n')
        background(b, "httpd 8080 /site > /server.log")
        wait(lambda: b("cat /server.log"), lambda s: "ready" in s)
        assert a("fetch http://files.solin.test:8080/demo.c /demo.c") == ""
        assert a("cc --user /demo.c -o /demo") == "" and a("/demo") == "fetched by name\n"
        print("Real DHCP leases supplied the routes and DNS. Solin fetched, compiled and ran C by hostname.", flush=True)
        ack = "DHCPACK(solin0) " + ADDRESS[0] + " "
        wait(lambda: docker("logs", "--tail", "240", service), lambda s: s.count(ack) >= 2, timeout=75)
        print("The DHCP server acknowledged a renewal. Pausing it through lease expiry.", flush=True)
        docker("pause", service)
        try:
            start = time.monotonic()
            assert "DNS query timed out" in a("lookup files.solin.test")
            assert time.monotonic() - start < 6
            assert a("lookup " + ADDRESS[1]) == ADDRESS[1] + "\n"
            assert a("ping " + ADDRESS[1]) == "Reply from " + ADDRESS[1] + "\n"
            assert a("echo live | wc -l") == "1\n"
            wait(lambda: a("ifconfig"), lambda s: "unconfigured" in s, timeout=140)
            assert a("cat /etc/resolv.conf") == ""
            assert "nameserver" in a("lookup files.solin.test")
        finally:
            docker("unpause", service)
        wait(lambda: a("ifconfig"), lambda s: "inet " + ADDRESS[0] in s, timeout=75)
        assert a("lookup files.solin.test") == ADDRESS[1] + "\n"
        assert a("mkdir /other") == "" and a("mv /ubuild/bin/spin /other/dhcp") == ""
        unrelated = background(a, "/other/dhcp")
        assert a("write /etc/network.conf static 10.0.0.31 255.255.255.0") == ""
        assert a("netup") == "" and "inet 10.0.0.31" in a("ifconfig")
        assert a("cat /etc/resolv.conf") == ""
        assert re.search(rf"(?m)^{unrelated}\s+\w+\s+dhcp$", a("ps"))
        assert a("kill " + unrelated) == ""
        assert "consistent" in a("fsck") and "consistent" in b("fsck")
        assert a("write /etc/network.conf invalid") == ""
    with boot(volumes[0]) as offline:
        assert "netup:" in offline.startup and offline("echo ready") == "ready\n"


def inspect_dhcp(volume):
    trace = subprocess.check_output(["docker", "run", "--rm", "--network", "none", "-v",
                                    volume + ":/data:ro", "--entrypoint", "cat", IMAGE, "/data/link.pcap"])
    endian = {b"\xd4\xc3\xb2\xa1": "<", b"\xa1\xb2\xc3\xd4": ">"}[trace[:4]]
    pos = 24
    seen = set()
    while pos < len(trace):
        size, = struct.unpack_from(endian + "I", trace, pos + 8)
        frame = trace[pos + 16:pos + 16 + size]
        pos += 16 + size
        if frame[12:14] != b"\x08\x00":
            continue
        ip = frame[14:]
        if ip[9] != 17:
            continue
        udp = ip[(ip[0] & 15) * 4:int.from_bytes(ip[2:4], "big")]
        ports = struct.unpack_from("!HH", udp)
        if ports not in ((68, 67), (67, 68)):
            continue
        packet = udp[8:]
        assert packet[236:240] == bytes.fromhex("63825363")
        offset = 240
        while offset < len(packet):
            option = packet[offset]
            if option == 255:
                break
            if option == 0:
                offset += 1
                continue
            length = packet[offset + 1]
            if option == 53:
                seen.add((packet[offset + 2], ip[12:16], ip[16:20], packet[12:16]))
            offset += 2 + length
    zero, broadcast = bytes(4), bytes([255] * 4)
    client, server = bytes([10, 0, 0, 11]), bytes([10, 0, 0, 254])
    assert (1, zero, broadcast, zero) in seen and (3, zero, broadcast, zero) in seen, seen
    assert (3, client, server, client) in seen and (3, client, broadcast, client) in seen, seen
    assert {2, 5} <= {message for message, source, _, _ in seen if source == server}
    print("Capture confirmed discovery, selection, unicast renewal and broadcast rebinding; expiry and reacquisition passed.", flush=True)


if __name__ == "__main__":
    subprocess.run(["docker", "build", "--platform", "linux/arm64", "-f", "tools/lan.Dockerfile",
                    "-t", "solin-lan", "."], cwd=ROOT, check=True, stdout=subprocess.DEVNULL)
    with ExitStack() as stack:
        volumes = []
        for _ in range(3):
            volume = docker("volume", "create").strip()
            stack.callback(subprocess.run, ["docker", "volume", "rm", volume], check=True,
                           stdout=subprocess.DEVNULL)
            volumes.append(volume)
        cold_static(volumes)
        service = "solin-lan-test-" + uuid.uuid4().hex
        docker("run", "-d", "--rm", "--name", service, "--network", "none",
               "--cap-add", "NET_ADMIN", "--device", "/dev/net/tun", "solin-lan")
        stack.callback(subprocess.run, ["docker", "rm", "-f", service], stdout=subprocess.DEVNULL)
        service_lifecycle(volumes, service)
        inspect_dhcp(volumes[0])
