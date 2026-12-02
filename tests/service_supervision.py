"""Exercise supervised HTTP restart, output bounds, and descendant cleanup."""
import re
import time

from milestones import background, edit
from services import URL, configure_disks, disks, fetch
from shell_tools import boot


def wait_for(read, accept, timeout=15):
    until = time.monotonic() + timeout
    while True:
        report = read()
        if accept(report):
            return report
        assert time.monotonic() < until, report
        time.sleep(0.1)


def running_pid(report):
    match = re.search(r"\brunning pid=(\d+)\b", report)
    return match.group(1) if match else None


def check_http(server, peer):
    assert server("pkg build /user/greet-web.manifest /greet-web.spkg") == ""
    assert "Installed greet-web 1.1." in server("pkg install /greet-web.spkg")
    start = server("svc start greet-web")
    original = running_pid(start)
    assert original, start
    fetch(peer, "Hello from Solin")
    assert server("kill " + original) == ""
    report = wait_for(lambda: server("svc status greet-web"),
                      lambda s: running_pid(s) not in (None, original))
    restarted = running_pid(report)
    assert re.search(rf"(?m)^{original}\s", server("ps")) is None
    fetch(peer, "Hello from Solin")
    log = server("svc log greet-web")
    assert log.count("HTTP server ready.") == 2, log
    assert "exited status=130" in log and "retry scheduled delay_ms=500" in log, log
    assert re.search(r"(?m)^\d+\s+waiting\s+svcd$", server("ps"))

    report = server("svc restart greet-web")
    assert running_pid(report) not in (None, restarted), report
    fetch(peer, "Hello from Solin")
    assert "greet-web stopped" in server("svc stop greet-web")
    assert "connect" in peer("fetch " + URL + " /stopped", timeout=20).lower()

    edit(server, "/crash.c", '''#include <api.h>
int main(void) {
    print("starting the broken service\\n");
    fd_write(2, "configuration unavailable\\n", 26);
    return 42;
}
''')
    assert server("cc --user /crash.c -o /crasher") == ""
    edit(server, "/crash.manifest", """package greet-web 2.0
exec /bin/greet-httpd /crasher
data /share/services/greet-web.svc /user/greet-web.svc
data /share/greet-web/message.txt /user/greet-web.txt
""")
    assert server("pkg build /crash.manifest /crash.spkg") == ""
    assert "Installed greet-web 2.0." in server("pkg install /crash.spkg")
    server("svc start greet-web")
    report = wait_for(lambda: server("svc status greet-web"), lambda s: "greet-web failed" in s)
    log = server("svc log greet-web")
    assert log.count("starting the broken service") == 4, log
    assert log.count("configuration unavailable") == 4, log
    assert log.count("exited status=42") == 4, log
    for delay in (500, 1000, 2000):
        assert f"retry scheduled delay_ms={delay}\n" in log, log
    assert "retry limit reached; retries stopped limit=3" in log, log
    time.sleep(2.2)
    assert server("svc status greet-web") == report
    assert server("svc log greet-web") == log


def check_output_bound(server):
    edit(server, "/verbose.c", '''#include <api.h>
int main(void) {
    char output[5000];
    for (unsigned i = 0; i < sizeof(output); ++i) output[i] = 'x';
    print("evicted beginning\\n");
    if (fd_write(1, output, sizeof(output)) != sizeof(output)) return 3;
    fd_write(2, "\\nretained ending\\n", 17);
    return 0;
}
''')
    assert server("cc --user /verbose.c -o /bin/verbose") == ""
    assert server("write /share/services/verbose.svc exec /bin/verbose") == ""
    server("svc start verbose")
    wait_for(lambda: server("svc status verbose"), lambda s: "verbose stopped" in s)
    log = server("svc log verbose")
    assert len(log) == 4096 and "evicted beginning" not in log, repr(log[-250:])
    assert "\nretained ending\n" in log and log.endswith("svcd: exited status=0\n"), repr(log[-250:])


def check_descendants(server):
    edit(server, "/tree.c", '''#include <api.h>
int main(int argc, char **argv) {
    const char *args[] = {"tree-child", "child"};
    const char *path = argc == 1 ? "/bin/tree-child" : "/bin/spin";
    long child = process_spawn(path, argc == 1 ? 2 : 1, args, 0);
    if (child <= 0) return 7;
    process_wait(child, 0, 0);
    return 0;
}
''')
    for binary in ("tree-parent", "tree-child"):
        assert server(f"cc --user /tree.c -o /bin/{binary}") == ""
    assert server("write /share/services/tree.svc exec /bin/tree-parent") == ""
    unrelated = background(server, "spin")
    for command in ("svc stop tree", None):
        leader = running_pid(server("svc start tree"))
        assert leader
        before = wait_for(lambda: server("ps"), lambda s: "tree-child" in s and s.count("spin") == 2)
        tracked = {line.split()[0] for line in before.splitlines()[1:]
                   if line.split()[-1] in ("tree-parent", "tree-child", "spin")}
        tracked.remove(unrelated)
        assert len(tracked) == 3, before
        server(command or "kill " + leader)
        after = wait_for(lambda: server("ps"),
                         lambda s: all(line.split()[0] not in tracked for line in s.splitlines()[1:]))
        assert re.search(rf"(?m)^{unrelated}\s+\w+\s+spin$", after), after
    assert server("kill " + unrelated) == ""


def check_capacity(volume):
    with boot(volume) as server:
        for i in range(9):
            if i == 0:
                edit(server, "/share/services/load0.svc", "exec /bin/spin\nrestart on-failure\n")
            else:
                assert server(f"write /share/services/load{i}.svc exec /bin/spin") == ""
            assert f"load{i} enabled" in server(f"svc enable load{i}")
    with boot(volume) as server:
        status = server("svc status")
        assert len(re.findall(r"(?m)^load\d+ running pid=", status)) == 7, status
        assert len(re.findall(r"(?m)^load\d+ failed", status)) == 2, status
        first = running_pid(server("svc status load0"))
        second = running_pid(server("svc restart load0"))
        assert first and second not in (first, None)
        assert server("kill " + second) == ""
        report = wait_for(lambda: server("svc status load0"),
                          lambda s: running_pid(s) not in (second, None))
        assert "load0 running" in report
        assert "load0 stopped" in server("svc stop load0")
        assert server("echo interactive") == "interactive\n"


def main():
    with disks() as volumes:
        configure_disks(volumes)
        with boot(volumes[0], peer="peer-a", link=volumes[2]) as server, boot(
                volumes[1], peer="peer-b", link=volumes[2]) as peer:
            check_http(server, peer)
            check_output_bound(server)
            check_descendants(server)
        check_capacity(volumes[0])
    print("Verified HTTP recovery, retry exhaustion, bounded logs, descendant cleanup, and boot capacity.")


if __name__ == "__main__":
    main()
