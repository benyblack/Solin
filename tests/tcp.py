"""Exercise TCP streams and HTTP between two Solin guests over a private lossy link."""
from contextlib import ExitStack, contextmanager
from pathlib import Path
import subprocess
import tempfile
import time
import uuid

from milestones import background, edit
from http_tools import check_http
from network import build_guest_kernel
from shell_tools import boot


@contextmanager
def pair():
    with ExitStack() as stack:
        volumes = []
        for _ in range(4):
            volume = subprocess.check_output(["docker", "volume", "create"], text=True).strip()
            stack.callback(subprocess.run, ["docker", "volume", "rm", volume], check=True,
                           stdout=subprocess.DEVNULL)
            volumes.append(volume)
        a = stack.enter_context(boot(volumes[0], peer="peer-a", link=volumes[2]))
        name = "solin-tcp-link-" + uuid.uuid4().hex
        script = Path(__file__).with_name("tcp_link.py").resolve()
        tmp = Path(stack.enter_context(tempfile.TemporaryDirectory()))
        log = tmp / "link.log"
        with log.open("wb") as stream:
            proc = subprocess.Popen(["docker", "run", "--rm", "--network", "none", "--name", name,
                                     "-v", volumes[2] + ":/a", "-v", volumes[3] + ":/b",
                                     "-v", str(script) + ":/relay.py:ro", "python:3.12-slim",
                                     "python", "/relay.py"], stdout=stream, stderr=subprocess.STDOUT)
        def stop():
            if proc.poll() is None:
                subprocess.run(["docker", "rm", "-f", name], capture_output=True)
            proc.wait(timeout=10)
        stack.callback(stop)
        b = stack.enter_context(boot(volumes[1], peer="peer-b", link=volumes[3]))
        yield a, b, log


def configure(a, b):
    for vm, address in [(a, "10.0.0.1"), (b, "10.0.0.2")]:
        result = vm("ifconfig " + address + " 255.255.255.0")
        assert "inet " + address in result, result


def wait_text(read, marker, timeout=15):
    until = time.monotonic() + timeout
    while True:
        result = read()
        if marker in result:
            return
        assert time.monotonic() < until, (marker, result)
        time.sleep(0.05)


def hello(a, b, log):
    assert a("cc --user /user/tcp-send.c -o /client") == ""
    assert b("cc --user /user/tcp-echo.c -o /server") == ""
    pid = background(b, "/server 9000 > /echo.log")
    wait_text(lambda: b("cat /echo.log"), "TCP echo server ready.")
    report = a("/client 10.0.0.2 9000 'hello from Solin'")
    assert "TCP echo matched." in report, report
    wait_text(log.read_text, "wire hello A>B")
    wait_text(log.read_text, "wire hello B>A")
    assert "TCP echo matched." in a("/client 10.0.0.2 9000 again")
    assert b("kill " + pid) == ""
    print("Guest-built TCP programs exchanged hello from Solin on the wire and observed EOF.", flush=True)


def check_connections(a, b):
    # Rapid close/reopen must release the live socket slots on both peers.
    pid = background(b, "tcp-echo 9002 > /repeat.log")
    wait_text(lambda: b("cat /repeat.log"), "TCP echo server ready.")
    for i in range(32):
        reply = a(f"tcp-send 10.0.0.2 9002 request-{i}")
        assert "TCP echo matched." in reply, (i, reply)
    assert b("kill " + pid) == ""
    pid = background(a, "tcp-echo 9002 > /local.log")
    wait_text(lambda: a("cat /local.log"), "TCP echo server ready.")
    assert "TCP echo matched." in a("tcp-send 10.0.0.1 9002 local")
    assert a("kill " + pid) == ""
    edit(a, "/connect-test.c", """#include <api.h>
int main(void) {
    struct solin_sockaddr_in peer = {SOLIN_AF_INET, 9200, 0x0a000002};
    int fd = socket(SOLIN_AF_INET, SOLIN_SOCK_STREAM, 0);
    if (fd < 0 || connect(fd, &peer) != SOLIN_NET_CONNECTION_REFUSED) return 1;
    peer.address = 0x0a000063;
    if (connect(fd, &peer) != SOLIN_NET_TIMED_OUT) return 2;
    print("refused and timed out\\n");
    return fd_close(fd);
}
""")
    assert a("cc --user /connect-test.c -o /connect-test") == ""
    start = time.monotonic()
    background(a, "/connect-test > /connect.log")
    assert a("echo live | wc -l") == "1\n"
    wait_text(lambda: a("cat /connect.log"), "refused and timed out", timeout=20)
    assert time.monotonic() - start < 20
    print("Repeated connections, local delivery, connection refusal and timeout passed.", flush=True)


BULK = """#include <api.h>
#define TOTAL (128*1024)
static unsigned char pattern(unsigned i) {
    return (unsigned char)((i * 37) ^ (i >> 7) ^ (i >> 13));
}
int main(int argc, char **argv) {
    struct solin_sockaddr_in address = {SOLIN_AF_INET, 9100, 0x0a000002};
    int fd = socket(SOLIN_AF_INET, SOLIN_SOCK_STREAM, 0);
    if (fd < 0 || argc != 2) return 1;
    unsigned char buf[2309];
    unsigned total = 0;
    if (argv[1][0] == 's') {
        if (connect(fd, &address)) return 2;
        while (total < TOTAL) {
            unsigned n = TOTAL-total < sizeof(buf) ? TOTAL-total : sizeof(buf);
            for (unsigned i=0; i<n; i++) buf[i] = pattern(total+i);
            long count = fd_write(fd, buf, n);
            if (count <= 0) return 3;
            total += count;
        }
    } else {
        if (bind(fd, &address) || listen(fd, 1)) return 4;
        print("listening\\n");
        struct solin_sockaddr_in peer;
        int stream = accept(fd, &peer);
        if (stream < 0 || peer.family != SOLIN_AF_INET ||
            peer.address != 0x0a000001 || peer.port < 49152) return 5;
        struct solin_file_info info;
        while (file_stat("/resume", &info, SOLIN_FILE_SELF) < 0) {}
        for (;;) {
            long count = fd_read(stream, buf, 733);
            if (count < 0) return 6;
            if (!count) break;
            for (long i=0; i<count; i++) if (buf[i] != pattern(total++)) return 7;
        }
        if (total != TOTAL || fd_close(stream)) return 8;
    }
    if (fd_close(fd)) return 9;
    print("131072 bytes verified\\n");
    return 0;
}
"""


def reliability(a, b, log):
    for guest in (a, b):
        edit(guest, "/bulk.c", BULK)
        assert guest("cc --user /bulk.c -o /bulk") == ""
    background(b, "/bulk receive > /rx.log")
    wait_text(lambda: b("cat /rx.log"), "listening")
    background(a, "/bulk send > /tx.log")
    wait_text(log.read_text, "zero receive window")
    assert "verified" not in a("cat /tx.log")
    assert a("echo live | wc -l") == "1\n" and b("touch /resume") == ""
    wait_text(lambda: b("cat /rx.log"), "131072 bytes verified", timeout=60)
    wait_text(lambda: a("cat /tx.log"), "131072 bytes verified")
    for marker in ("dropped first data", "multiple data segments in flight", "dropped first data ACK", "retransmission 2",
                   "dropped SYN-ACK", "dropped FIN", "dropped window update",
                   "received window probe", "receive window reopened"):
        assert marker in log.read_text(), (marker, log.read_text())
    print("128 KiB arrived byte-for-byte after data loss, ACK loss and a paused reader.", flush=True)


def loopback_bulk(guest):
    source = (BULK.replace("0x0a000002", "0x7f000001")
              .replace("0x0a000001", "0x7f000001").replace("/resume", "/loopback-resume"))
    edit(guest, "/loopback.c", source)
    assert guest("cc --user /loopback.c -o /loopback") == ""
    for _ in range(2):
        background(guest, "/loopback receive > /loopback-rx.log")
        wait_text(lambda: guest("cat /loopback-rx.log"), "listening")
        background(guest, "/loopback send > /loopback-tx.log")
        assert "verified" not in guest("cat /loopback-tx.log")
        assert guest("touch /loopback-resume") == ""
        wait_text(lambda: guest("cat /loopback-rx.log"), "131072 bytes verified")
        wait_text(lambda: guest("cat /loopback-tx.log"), "131072 bytes verified")
        assert guest("rm /loopback-resume") == ""
    print("Loopback streamed 128 KiB across a full receive buffer, drained to EOF and reconnected.")


if __name__ == "__main__":
    with pair() as (a, b, log):
        configure(a, b)
        hello(a, b, log)
        for guest in (a, b):
            build_guest_kernel(guest)
        configure(a, b)
        hello(a, b, log)
        reliability(a, b, log)
        check_connections(a, b)
        loopback_bulk(a)
        check_http(a, b)
        assert "consistent" in a("fsck") and "consistent" in b("fsck")
