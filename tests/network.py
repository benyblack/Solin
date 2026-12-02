"""Connect two Solin guests over a private Unix socket, with Docker networking disabled."""
from contextlib import ExitStack, contextmanager
import re
import struct
import subprocess
import time

from milestones import edit
from shell_tools import IMAGE, boot


@contextmanager
def pair():
    with ExitStack() as stack:
        volumes = []
        for _ in range(3):
            volume = subprocess.check_output(["docker", "volume", "create"], text=True).strip()
            stack.callback(subprocess.run, ["docker", "volume", "rm", volume], check=True,
                           stdout=subprocess.DEVNULL)
            volumes.append(volume)
        with boot(volumes[0], peer="peer-a", link=volumes[2], capture=True) as a:
            with boot(volumes[1], peer="peer-b", link=volumes[2]) as b:
                yield a, b
        trace = subprocess.check_output(["docker", "run", "--rm", "--network", "none", "-v", volumes[0] + ":/data:ro",
                                         "--entrypoint", "cat", IMAGE, "/data/link.pcap"])
        check_wire(trace)
        with boot(volumes[0]) as offline:
            assert offline("netstat") == "eth0 unavailable\n"
            assert offline("ping 10.0.0.2") == "No network interface.\n"
            assert "consistent" in offline("fsck")


def check_ethernet(a, b):
    # The first payload on this link is an Ethernet hello, before configuring IP.
    for source, target in ((a, b), (b, a)):
        sent = source("ether send")
        assert "sent hello from Solin" in sent, sent
        assert target("ether receive") == "hello from Solin\n"
    for source, target in ((a, b), (b, a)):
        # Advance both rings through four full turns. Use batches smaller than
        # the 32-entry RX queue so arrival rate does not become the assertion.
        for _ in range(8):
            assert "sent hello from Solin" in source("ether send 16")
            assert target("ether receive 16") == "hello from Solin\n" * 16
    for guest, mac in ((a, "52:54:00:53:00:01"), (b, "52:54:00:53:00:02")):
        stats = guest("netstat")
        assert mac in stats, stats
        for direction in ("rx", "tx"):
            count = re.search(direction + r" packets (\d+)", stats)
            assert count and int(count[1]) >= 129, stats
        assert "consistent" in guest("fsck")
    print("Both guests received hello from Solin and wrapped their Ethernet queues; both disks passed fsck.", flush=True)


def build_guest_kernel(guest):
    report = guest("build-kernel", timeout=180)
    assert report.splitlines()[-1] == "ld /kbuild/solin.elf", report
    assert "staged for trial" in guest("kernel-install /kbuild/solin.elf")
    report = guest("reboot", timeout=30)
    assert "Booting trial kernel." in report, report


def check_ipv4(a, b):
    for guest, address in ((a, "10.0.0.1"), (b, "10.0.0.2")):
        assert "IPv4 unconfigured" in guest("ifconfig")
        configured = guest("ifconfig " + address + " 255.255.255.0")
        assert "inet " + address in configured, configured
        assert "inet " + address in guest("ifconfig")
    assert a("ping 10.0.0.2") == "Reply from 10.0.0.2\n"
    assert b("ping 10.0.0.1") == "Reply from 10.0.0.1\n"
    start = time.monotonic()
    assert a("ping 10.0.0.99 300") == "Timed out waiting for 10.0.0.99\n"
    assert 0.20 <= time.monotonic() - start < 3
    assert "No route" in a("ping 10.1.0.1")
    report = a("ifconfig 10.0.0.1 255.0.255.0")
    assert "Invalid IPv4" in report and "inet 10.0.0.1" in a("ifconfig")
    assert "IPv4 unconfigured" in a("ifconfig down")
    assert a("ping 10.0.0.2") == "IPv4 unconfigured.\n"
    assert "inet 10.0.0.1" in a("ifconfig 10.0.0.1 255.255.255.0")


def check_socket_api(guest):
    # Exercise descriptor lifetime, source addressing and datagram boundaries
    # directly from a guest-built program using the installed SDK.
    edit(guest, "/socket-test.c", """#include <api.h>
int main(void) {
    struct solin_sockaddr_in local = {SOLIN_AF_INET, 9100, 0x0a000001};
    struct solin_sockaddr_in peer;
    int a = socket(SOLIN_AF_INET, SOLIN_SOCK_DGRAM, 0);
    int b = socket(SOLIN_AF_INET, SOLIN_SOCK_DGRAM, SOLIN_IPPROTO_UDP);
    if (a < 0 || b < 0 || bind(a, &local) != 0) return 1;
    if (bind(b, &local) != SOLIN_NET_ADDRESS_IN_USE) return 2;
    if (sendto(b, "abcd", 4, &local) != 4) return 3;
    if (sendto(b, "x", 1, &local) != 1) return 4;
    char data[2];
    if (recvfrom(a, data, 2, &peer) != 2 || data[0] != 'a' || data[1] != 'b') return 5;
    if (peer.address != local.address || peer.port < 49152) return 6;
    if (recvfrom(a, data, 2, 0) != 1 || data[0] != 'x') return 7;
    if (fd_close(a) || fd_close(b)) return 8;
    a = socket(SOLIN_AF_INET, SOLIN_SOCK_DGRAM, 0);
    if (a < 0 || bind(a, &local)) return 9;
    print("socket checks passed.\\n");
    return 0;
}
""")
    assert guest("cc --user /socket-test.c -o /socket-test") == ""
    report = guest("/socket-test")
    assert report == "socket checks passed.\n", report


PAYLOAD = bytes((n * 37) & 255 for n in range(1472))


def check_udp(a, b):
    assert a("cc --user /user/udp-send.c -o /client") == ""
    assert b("cc --user /user/udp-echo.c -o /server") == ""
    edit(a, "/payload.c", """#include <api.h>
int main(void) {
    unsigned char data[SOLIN_UDP_MAX_PAYLOAD];
    for (unsigned i = 0; i < sizeof(data); ++i) data[i] = (unsigned char)(i * 37);
    return file_write("/payload", data, sizeof(data), 0) != sizeof(data);
}
""")
    assert a("cc --user /payload.c -o /make-payload") == "" and a("/make-payload") == ""
    job = b("/server 9000 > /server.log &")
    pid = re.search(r"\[(\d+)\]", job)
    assert pid, job
    for _ in range(30):
        if "UDP echo server ready." in b("cat /server.log"):
            break
        time.sleep(0.05)
    else:
        raise AssertionError("UDP server did not bind")
    processes = b("ps")
    assert re.search(r"waiting\s+/?server", processes), processes
    # Kill a foreground client blocked on a port with no listener. A new
    # client must still be able to allocate a socket and receive its echo.
    a.send(b"/client 10.0.0.2 9001 unanswered\n")
    time.sleep(0.25)
    a.send(b"\x03")
    a.until()
    assert a("echo ready") == "ready\n"
    assert b("echo shell-responsive | wc -l") == "1\n"
    assert a("/client 10.0.0.2 9000 -f /payload") == "UDP echo matched.\n"
    assert a("/client 10.0.0.2 9000 odd") == "UDP echo matched.\n"
    assert a("touch /empty") == ""
    assert a("/client 10.0.0.2 9000 -f /empty") == "UDP echo matched.\n"
    assert b("kill " + pid[1]) == ""
    assert "consistent" in b("fsck")
    print("Both guest-built kernels pinged; the guest-built programs echoed binary, odd-length, and empty UDP datagrams.", flush=True)


def internet_sum(data):
    padded = data + (b"\0" if len(data) % 2 else b"")
    total = sum(x for (x,) in struct.iter_unpack("!H", padded))
    while total >> 16:
        total = (total & 65535) + (total >> 16)
    return total


def check_wire(trace):
    # Inspect the actual QEMU Ethernet link independently of guest diagnostics.
    endian = {b"\xd4\xc3\xb2\xa1": "<", b"\xa1\xb2\xc3\xd4": ">"}[trace[:4]]
    assert struct.unpack_from(endian + "I", trace, 20)[0] == 1
    pos = 24
    frames = []
    while pos < len(trace):
        cap, original = struct.unpack_from(endian + "II", trace, pos + 8)
        pos += 16
        assert cap == original and cap <= len(trace) - pos
        frames.append(trace[pos:pos + cap])
        pos += cap
    arp, icmp, udp, hello = set(), set(), [], set()
    for frame in frames:
        kind = int.from_bytes(frame[12:14], "big")
        packet = frame[14:]
        if kind == 0x88b5 and packet.startswith(b"hello from Solin"):
            hello.add(frame[6:12])
        if kind == 0x806:
            arp.add((int.from_bytes(packet[6:8], "big"), packet[14:18], packet[24:28]))
        if kind != 0x800:
            continue
        size = (packet[0] & 15) * 4
        assert internet_sum(packet[:size]) == 65535
        payload = packet[size:int.from_bytes(packet[2:4], "big")]
        if packet[9] == 1:
            assert internet_sum(payload) == 65535
            icmp.add((packet[12:16], payload[0]))
        if packet[9] == 17:
            pseudo = packet[12:20] + b"\0\x11" + len(payload).to_bytes(2, "big")
            assert internet_sum(pseudo + payload) == 65535 and payload[6:8] != b"\0\0"
            udp.append((packet[12:16], payload[8:]))
    a, b = bytes([10, 0, 0, 1]), bytes([10, 0, 0, 2])
    assert len(hello) == 2 and (1, a, b) in arp and (2, b, a) in arp
    for source in (a, b):
        assert (source, 8) in icmp and (source, 0) in icmp
        for data in (PAYLOAD, b"odd", b""):
            assert (source, data) in udp
    print("The link capture confirmed ARP resolution, ICMP and UDP checksums, and exact echoed bytes.")


if __name__ == "__main__":
    with pair() as (first, second):
        check_ethernet(first, second)
        for guest in (first, second):
            build_guest_kernel(guest)
        check_ipv4(first, second)
        check_udp(first, second)
        check_socket_api(first)
