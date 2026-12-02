"""Cut power during a restore health check and cold-boot the previous state."""
import time

from milestones import background, edit
from service_restore import DEFINITION, STATE, prepare_backup, publish, refresh
from service_state import GREETING, expect_visit
from service_trials import STALL
from services import configure_disks, disks, fetch, unattended_server
from shell_tools import boot


class PowerCut(Exception):
    pass


def interrupted_restore(volumes):
    configure_disks(volumes)
    try:
        with boot(volumes[0], peer="peer-a", link=volumes[2]) as server, boot(
                volumes[1], peer="peer-b", link=volumes[2]) as publisher:
            prepare_backup(server, publisher)
            before = server("pkg digest /bin/greet-httpd")
            definition = server("cat " + DEFINITION)
            expect_visit(publisher, 4)
            expect_visit(publisher, 5)
            assert server(f"write {STATE}/newer saved") == ""
            edit(publisher, "/stall.c", STALL)
            assert publisher("cc --user /stall.c -o /stall") == ""
            publish(publisher, 2, program="/stall")
            refresh(server, 2)
            background(server, "svc restore greet-web /out/service.sbk > /restore.log")
            deadline = time.monotonic() + 30
            while server("cat /candidate-connected") != "yes\n":
                assert time.monotonic() < deadline, server("cat /restore.log")
            # The replacement is installed, answering on its own socket and
            # reading the archived counter. The health request is still blocked.
            assert server("pkg digest /bin/greet-httpd") != before
            assert server(f"cat {STATE}/visits") == "3\n"
            assert "not found" in server(f"cat {STATE}/newer").lower()
            assert server("write /during-restore retained") == ""
            raise PowerCut()
    except PowerCut:
        pass

    with unattended_server(volumes) as peer:
        fetch(peer, GREETING)
        expect_visit(peer, 6)
    with boot(volumes[0]) as server:
        assert server("pkg digest /bin/greet-httpd") == before
        assert server("cat " + DEFINITION) == definition
        assert server(f"cat {STATE}/newer") == "saved\n"
        assert server("cat /during-restore") == "retained\n"
        assert "enabled" in server("svc status greet-web")
        assert "consistent" in server("fsck")
    print("A power cut during restore recovered the prior executable and data; the first cold-boot visit was #6.")


if __name__ == "__main__":
    with disks() as volumes:
        interrupted_restore(volumes)
