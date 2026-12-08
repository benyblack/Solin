"""Reattach to a live tmux pane after the workstation loses power."""
import re
from shlex import quote

from gui import wait_frame
from gui_apps import frame_text, running, wait_process
from ssh_peer_tools import dev


SESSION = "resume"


def enter(viewer, command):
    viewer.type_text(command)
    viewer.key(0xff0d)


def see(viewer, predicate, label, screenshot=None):
    def lines():
        return frame_text(viewer, rows=40)[0]

    try:
        wait_frame(viewer, lambda: predicate(lines()), screenshot, label, timeout=30)
    except AssertionError as error:
        raise AssertionError(f"{error}\n" + "\n".join(lines())) from error


def start_terminal(viewer, client):
    if "terminal" not in running(client).values():
        viewer.click(490, 38)
    see(viewer, lambda lines: any(line.rstrip() == "solin#" for line in lines), "Terminal prompt")
    enter(viewer, "busybox su - dev")
    see(viewer, lambda lines: any(line.rstrip().endswith("$") for line in lines), "local dev shell")


def session_identity(server):
    fields = "#{pid} #{session_id} #{window_id} #{pane_id} #{pane_pid} #{pane_current_command}"
    assert dev(server, "busybox stat -c '%F %u:%g' /tmp/tmux-1000/default") == "socket 1000:1000\n"
    result = dev(server, f"tmux display-message -pt {SESSION} {quote(fields)}")
    identity = re.fullmatch(r"(\d+) (\$\d+) (@\d+) (%\d+) (\d+) htop\n", result)
    assert identity, result
    names = wait_process(server, lambda ps: ps.get(int(identity[1])) == "tmux" and
                         ps.get(int(identity[5])) == "htop")
    assert int(identity[1]) != int(identity[5]), names
    return identity.groups()


def clients(server):
    result = dev(server, f"tmux list-clients -t {SESSION} -F '#{{client_pid}}'")
    pids = tuple(map(int, result.split()))
    assert len(pids) == 1, result
    return pids[0]


def htop_in_pane(lines):
    return any("F1Help" in pane and "F10" in pane and status.startswith(f"[{SESSION}]")
               for pane, status in zip(lines, lines[1:]))


def begin(viewer, client, server, address, evidence=None):
    assert dev(server, "tmux -V") == "tmux 3.5a\n"
    start_terminal(viewer, client)
    remote = f"tmux -f /dev/null new-session -s {SESSION} 'exec htop -s PID'"
    enter(viewer, f"ssh -t dev@{address} {quote(remote)}")
    see(viewer, htop_in_pane, "remote htop inside tmux before power loss",
        evidence("ssh-tmux-before") if evidence else None)
    identity = session_identity(server)
    return identity, clients(server)


def resume(viewer, client, server, address, identity, evidence=None):
    pane, before_client = identity
    assert session_identity(server) == pane
    start_terminal(viewer, client)
    # Detach any client the still-running server has yet to notice is gone.
    enter(viewer, f"ssh -t dev@{address} tmux attach-session -d -t {SESSION}")
    see(viewer, htop_in_pane, "same remote htop pane after workstation cold boot",
        evidence("ssh-tmux-reattached") if evidence else None)
    assert session_identity(server) == pane
    assert clients(server) != before_client
    viewer.key(ord("q"))
    wait_process(server, lambda ps: int(pane[-1]) not in ps)
    see(viewer, lambda lines: any(line.rstrip().endswith("$") for line in lines), "local dev prompt")
    enter(viewer, "printf '\\nTMUX_RETURN %s\\n' \"$?\"")
    see(viewer, lambda lines: any(line.rstrip() == "TMUX_RETURN 0" for line in lines),
        "successful SSH exit status")
    enter(viewer, "exit")
    see(viewer, lambda lines: any(line.rstrip().endswith("solin#") for line in lines),
        "native Terminal shell")
    viewer.click(569, 141)
    wait_process(client, lambda ps: "terminal" not in ps.values())
    print(f"tmux server {pane[0]}, pane {pane[3]}, and htop PID {pane[-1]} survived the "
          "workstation power loss and cold-boot reattachment.", flush=True)
