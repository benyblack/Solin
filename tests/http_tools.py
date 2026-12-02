"""Verify guest-built HTTP tools using two configured Solin guests."""
import time

from milestones import background, edit


FIXTURE = """#include <api.h>
int main(int argc, char **argv) {
    unsigned char data[4096];
    if (argc != 3) return 1;
    int write = argv[1][0] == 'w';
    int fd = fd_open(argv[2], write ? SOLIN_FD_WRONLY | SOLIN_FD_CREAT : SOLIN_FD_RDONLY);
    if (fd < 0) return 2;
    unsigned offset = 0;
    while (offset < 12289) {
        unsigned size = 12289 - offset;
        if (size > sizeof(data)) size = sizeof(data);
        if (!write) {
            long count = fd_read(fd, data, size);
            if (count <= 0) return 3;
            size = count;
        }
        for (unsigned i = 0; i < size; ++i) {
            unsigned char expected = (unsigned char)(((offset + i) * 29) ^ ((offset + i) >> 6));
            if (write) data[i] = expected;
            else if (data[i] != expected) return 4;
        }
        if (write && fd_write(fd, data, size) != size) return 5;
        offset += size;
    }
    if (!write && fd_read(fd, data, 1) != 0) return 6;
    if (fd_close(fd)) return 7;
    print("Binary fixture matched.\\n");
    return 0;
}
"""

INTERRUPT = """#include <api.h>
#include <stream.h>
int main(void) {
    struct solin_sockaddr_in local = {SOLIN_AF_INET, 8081, SOLIN_INADDR_ANY};
    int server = socket(SOLIN_AF_INET, SOLIN_SOCK_STREAM, 0);
    if (server < 0 || bind(server, &local) || listen(server, 2)) return 1;
    print("Interruption server ready.\\n");
    for (unsigned trial = 0; trial < 2; ++trial) {
        int client = accept(server, 0);
        if (client < 0) return 2;
        const char *separator = "\\r\\n\\r\\n";
        unsigned matched = 0;
        while (separator[matched]) {
            char byte;
            if (fd_read(client, &byte, 1) != 1) return 3;
            if (byte == separator[matched]) ++matched;
            else matched = byte == separator[0];
        }
        const char partial[] = {'s', 0, 'r', 't'};
        if (!write_string(client, "HTTP/1.0 200 OK\\r\\ncOnTeNt-Le") ||
            !write_string(client, "NgTh: 12\\r\\n\\r\\n") ||
            !write_all(client, partial, sizeof(partial))) return 4;
        if (trial) {
            print("Partial response sent.\\n");
            char byte;
            if (fd_read(client, &byte, 1) > 0) return 5;
        }
        if (fd_close(client)) return 6;
    }
    print("Interruption checks finished.\\n");
    return 0;
}
"""


def wait_text(guest, command, expected):
    deadline = time.monotonic() + 15
    while True:
        report = guest(command)
        if expected in report:
            return
        assert time.monotonic() < deadline, (command, expected, report)
        time.sleep(0.05)


def check_http(a, b):
    assert a("cc --user /user/fetch.c -o /http-fetch") == ""
    assert b("cc --user /user/httpd.c -o /http-server") == ""
    assert b("mkdir /site") == "" and b("mkdir /site/nested") == ""
    assert a("mkdir /downloads") == ""
    assert a("mkdir /downloads/.fetch-00") == ""
    assert a("write /downloads/.fetch-00/body keep-this") == ""
    assert a("write /downloads/existing original") == ""
    assert b("write /outside hidden") == ""
    assert b("touch /site/empty") == ""
    edit(b, "'/site/nested/hello guest.c'", """#include <api.h>
int main(void) { print("Compiled after HTTP fetch.\\n"); return 0; }
""")
    for guest in (a, b):
        edit(guest, "/http-fixture.c", FIXTURE)
        assert guest("cc --user /http-fixture.c -o /http-fixture") == ""
    assert b("/http-fixture write /site/payload") == "Binary fixture matched.\n"
    server = background(b, "/http-server 8080 /site > /http.log")
    wait_text(b, "cat /http.log", "HTTP server ready.")
    base = "/http-fetch http://10.0.0.2:8080"

    assert a(base + "/nested/hello%20guest.c /downloads/from-http.c") == ""
    assert a("cc --user /downloads/from-http.c -o /from-http") == ""
    assert a("/from-http") == "Compiled after HTTP fetch.\n"
    assert a(base + "/payload /downloads/payload") == ""
    assert a("/http-fixture verify /downloads/payload") == "Binary fixture matched.\n"
    assert a("write /downloads/empty replaced") == ""
    assert a(base + "/empty /downloads/empty") == ""
    assert a("cat /downloads/empty") == "" and a("ls /downloads/empty") == "empty\n"
    assert a("cat /downloads/.fetch-00/body") == "keep-this\n"

    for path in ("/missing", "/nested", "/../outside", "/nested/%2e%2e/%2E%2E/outside", "//outside",
                 "/%2foutside"):
        report = a(base + path + " /downloads/existing")
        assert "HTTP 404 Not Found." in report, (path, report)
        assert a("cat /downloads/existing") == "original\n"

    edit(b, "/http-interrupt.c", INTERRUPT)
    assert b("cc --user /http-interrupt.c -o /http-interrupt") == ""
    background(b, "/http-interrupt > /http-interrupt.log")
    wait_text(b, "cat /http-interrupt.log", "Interruption server ready.")
    interrupted = "/http-fetch http://10.0.0.2:8081/partial /downloads/existing"
    report = a(interrupted)
    assert "HTTP response body was interrupted." in report, report
    assert a("cat /downloads/existing") == "original\n"
    assert ".fetch-01/" not in a("ls /downloads")

    fetching = background(a, interrupted)
    wait_text(b, "cat /http-interrupt.log", "Partial response sent.")
    wait_text(a, "ls /downloads/.fetch-01", "body")
    assert a("cat /downloads/existing") == "original\n"
    assert a("kill " + fetching) == ""
    wait_text(b, "cat /http-interrupt.log", "Interruption checks finished.")
    assert a("cat /downloads/existing") == "original\n"
    assert a(base + "/payload /downloads/existing") == ""
    assert a("/http-fixture verify /downloads/existing") == "Binary fixture matched.\n"
    assert a("cat /downloads/.fetch-00/body") == "keep-this\n"
    assert b("kill " + server) == ""
    print("Guest-built HTTP tools served confined files, transferred binary and C source, "
          "and preserved an existing download through truncation and process termination.", flush=True)
