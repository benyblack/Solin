"""Publish signed service releases, probe them over HTTP and cut power during an active trial."""
import time

from milestones import background, edit
from package_dependencies import bundle
from package_publisher import PUBLIC, SEED, serve
from services import URL, configure_disks, disks, fetch, unattended_server
from shell_tools import boot

SIGNED = "http://10.0.0.1:8077/signed"
TRIAL = "pkg trial greet-web greet-web " + URL
DEFINITION = "data /share/services/greet-web.svc /user/greet-web.svc"
STALL = """#include <api.h>
int main(void) {
    struct solin_sockaddr_in local = {SOLIN_AF_INET, 8080, SOLIN_INADDR_ANY};
    int fd = socket(SOLIN_AF_INET, SOLIN_SOCK_STREAM, SOLIN_IPPROTO_TCP);
    if (fd < 0 || bind(fd, &local) || listen(fd, 4)) return 1;
    if (file_write("/candidate-started", "yes", 3, 0) != 3) return 1;
    for (;;) {
        int client = accept(fd, 0);
        if (client < 0) return 1;
        if (file_write("/candidate-connected", "yes", 3, 0) != 3) return 1;
        /* Hold connections open without returning an HTTP response. */
    }
}
"""


def publish(publisher, version, greeting):
    assert publisher("write /msg " + greeting) == ""
    if version == 4:
        edit(publisher, "/stall.c", STALL)
        source = "/stall.c"
    else:
        source = f"/web{version}.c"
        startup = ("unsigned long until = system_uptime_ms() + 700; "
                   "while (system_uptime_ms() < until) {} ") if version == 2 else ""
        edit(publisher, source, '#define main serve_http\n#include "/user/httpd.c"\n#undef main\n'
             + 'int main(int argc, char **argv) { ' + startup
             + f'print("release {version}\\n"); return serve_http(argc, argv); }}\n')
    assert publisher(f"cc --user {source} -o /web") == ""
    data = ["data /share/greet-web/message.txt /msg"]
    requires = [("greet-page", str(version))]
    names = [("greet-page", version), ("greet-web", version)]
    if version >= 3:
        bundle(publisher, "trial-only", str(version), ["data /share/trial-only/extra /msg"])
        names.append(("trial-only", version))
        requires.append(("trial-only", str(version)))
    bundle(publisher, "greet-page", str(version), data)
    bundle(publisher, "greet-web", str(version), ["exec /bin/greet-httpd /web", DEFINITION], requires)
    assert publisher("echo 'SOLIN-PKG-INDEX 1' > /rows") == ""
    for name, release in names:
        assert publisher(f"pkg entry /site/{name}/{release}/package.spkg >> /rows") == ""
    assert publisher(f"pkg-sign /seed {version} /rows /site/signed") == ""


def refresh(target, version):
    report = target("pkg update")
    assert f"Accepted signed repository generation {version}." in report, report


def check_state(target, peer, version, text, executable):
    packages = set(target("pkg list").splitlines())
    assert packages == {"greet-page " + str(version), "greet-web " + str(version)}, packages
    assert target("pkg digest /bin/greet-httpd") == executable
    assert target("cat /share/greet-web/message.txt") == text + "\n"
    fetch(peer, text)
    assert "consistent" in target("fsck")


class CutPower(Exception):
    pass


def trials(volumes):
    configure_disks(volumes)
    try:
        with boot(volumes[0], peer="peer-a", link=volumes[2]) as target, boot(
                volumes[1], peer="peer-b", link=volumes[2]) as publisher:
            assert publisher("mkdir /site") == ""
            assert publisher("write /seed " + SEED) == ""
            publish(publisher, 1, "Hello from Solin")
            serve(publisher)
            assert "require a trusted signed repository" in target(TRIAL + " expected")
            assert "Trusted Ed25519 publisher" in target(f"pkg trust {SIGNED} {PUBLIC}")
            refresh(target, 1)
            assert "Installed greet-web 1." in target("pkg install greet-web")
            assert "enabled" in target("svc enable greet-web")
            target("svc start greet-web")
            fetch(publisher, "Hello from Solin")
            old = target("pkg digest /bin/greet-httpd")
            publish(publisher, 2, "Healthy release")
            refresh(target, 2)
            result = target(TRIAL + " 'Healthy release'", timeout=40)
            assert "Service trial confirmed." in result, result
            healthy = target("pkg digest /bin/greet-httpd")
            assert healthy != old, result
            check_state(target, publisher, 2, "Healthy release", healthy)
            print("A signed trial served the expected HTTP body and kept its new executable and dependency.", flush=True)

            publish(publisher, 3, "Wrong content")
            refresh(target, 3)
            result = target(TRIAL + " 'Healthy release'", timeout=45)
            assert "Service trial rolled back." in result, result
            check_state(target, publisher, 2, "Healthy release", healthy)

            # This server can return the exact candidate bytes during activation,
            # but its listening socket belongs to a different process tree.
            other = background(target, "httpd 8090 /share/greet-web > /other.log")
            wrong_port = TRIAL.replace(":8080/", ":8090/")
            result = target(wrong_port + " 'Wrong content'", timeout=45)
            assert "Service does not own the listener." in result, result
            assert "Service trial rolled back." in result, result
            assert target("kill " + other) == ""
            check_state(target, publisher, 2, "Healthy release", healthy)

            publish(publisher, 4, "Not served")
            refresh(target, 4)
            before = time.monotonic()
            result = target(TRIAL + " 'Not served'", timeout=45)
            assert "Service trial rolled back." in result, result
            assert time.monotonic() - before < 45
            assert target("cat /candidate-connected") == "yes\n"
            check_state(target, publisher, 2, "Healthy release", healthy)
            assert target("rm /candidate-connected") == ""
            print("Wrong HTTP content and an unresponsive listener both rolled back to the working release.", flush=True)

            def begin_stalled_trial():
                pid = background(target, TRIAL + " 'Not served' > /trial.log")
                deadline = time.monotonic() + 20
                while target("cat /candidate-connected") != "yes\n":
                    assert time.monotonic() < deadline, target("cat /trial.log")
                assert "greet-web 4" in target("pkg list").splitlines()
                return pid

            coordinator = begin_stalled_trial()
            assert "active package trial" in target("svc stop greet-web")
            assert target("kill " + coordinator) == ""
            # The orphaned health client can write its last diagnostic to the
            # terminal after the shell prompt. Drain it before checking commands.
            deadline = time.monotonic() + 10
            while True:
                target.send(b"ps\n")
                if not any(line.endswith(" health") for line in target.until().splitlines()):
                    break
                assert time.monotonic() < deadline
                time.sleep(0.1)
            fetch(publisher, "Healthy release")
            check_state(target, publisher, 2, "Healthy release", healthy)
            assert "package trial owner exited; recovered service" in target("svc log greet-web")
            assert target("rm /candidate-connected") == ""
            print("An unrelated HTTP listener could not approve an update, and killing pkg restored the service.",
                  flush=True)
            begin_stalled_trial()
            assert target("write /while-pending keep-this") == ""
            # Raising exits both boot contexts via their forced container cleanup.
            raise CutPower()
    except CutPower:
        pass
    with unattended_server(volumes) as peer:
        fetch(peer, "Healthy release")
    with boot(volumes[0]) as target:
        assert set(target("pkg list").splitlines()) == {"greet-page 2", "greet-web 2"}
        assert target("pkg digest /bin/greet-httpd") == healthy
        assert target("cat /while-pending") == "keep-this\n"
        assert "consistent" in target("fsck")
    print("A cold boot recovered the previous service and exact dependency and kept an unrelated trial-time write.")


if __name__ == "__main__":
    with disks() as volumes:
        trials(volumes)
