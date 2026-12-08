"""Run stock htop over a PTY from the graphical Solin Terminal to a peer."""
import re

from gui import wait_frame
from gui_apps import frame_text, wait_process
from milestones import background


def run(viewer, client, server, address, evidence=None):
    rows = 24

    def enter(command):
        viewer.type_text(command)
        viewer.key(0xff0d)

    def see(predicate, label, name=None):
        try:
            wait_frame(viewer, predicate, evidence(name) if evidence and name else None, label)
        except AssertionError as error:
            raise AssertionError(f"{error}\n" + "\n".join(frame_text(viewer, rows=rows)[0])) from error

    def output(pattern):
        return next((match for line in frame_text(viewer, rows=rows)[0]
                     if (match := re.fullmatch(pattern, line.rstrip()))), None)

    def local_tty_modes():
        return [line.rstrip() for line in frame_text(viewer, rows=rows)[0]
                if re.fullmatch(r"(?:[a-f0-9]+:){3,}[a-f0-9]+", line.rstrip())]

    def process_list():
        lines, colors = frame_text(viewer, rows=rows)
        if not (lines[-1].startswith("F1Help") and "F10" in lines[-1]):
            return {}
        return {int(match[1]): (line, colors[y][match.end(1) - 1])
                for y, line in enumerate(lines[:-1])
                if (match := re.match(r"^\s*(\d+)\s+\S+\s+", line))}

    def selection():
        entries = process_list()
        papers = [paper for _, paper in entries.values()]
        return next((row for row, paper in enumerate(papers)
                     if len(papers) >= 3 and papers.count(paper) == 1), None)

    viewer.click(490, 38)
    see(lambda: output(r"solin#"), "fresh Terminal prompt")
    enter("busybox su - dev")
    see(lambda: output(r".*\$"), "local dev prompt")
    enter("printf 'LOCAL_SHELL %s\\n' \"$$\"")
    see(lambda: output(r"LOCAL_SHELL \d+"), "local dev shell PID")
    shell_pid = output(r"LOCAL_SHELL (\d+)")[1]
    enter("busybox stty -g")
    see(local_tty_modes, "initial local tty settings")
    initial_mode = local_tty_modes()[0]

    command = f"ssh -t dev@{address} htop"
    enter(command)
    processes = wait_process(server, lambda ps: "htop" in ps.values())
    htop_pid = next(pid for pid, proc in processes.items() if proc == "htop")
    status = server(f"busybox cat /proc/{htop_pid}/status")
    assert re.search(r"^Uid:\t1000\t1000\t1000\t1000$", status, re.M), status
    owners = server(f"busybox stat -c '%u:%g' /proc/{htop_pid} /proc/{htop_pid}/status /proc/1")
    assert owners == "1000:1000\n1000:1000\n0:0\n", owners
    see(lambda: re.search(rf"^\s*{htop_pid}\s+dev\s+.*\bhtop\b",
                          process_list().get(htop_pid, ("", None))[0]),
        "peer htop PID owned by dev and function keys")

    probe_pid = int(background(server, "spin"))
    try:
        see(lambda: "spin" in process_list().get(probe_pid, ("", None))[0],
            f"new peer process {probe_pid}", "ssh-htop")
    finally:
        server(f"kill {probe_pid}")
    see(lambda: (entries := process_list()) and htop_pid in entries and probe_pid not in entries,
        f"peer process {probe_pid} removed by refresh")

    viewer.drag((582, 430), (582, 518))
    viewer.pointer(630, 60)
    rows = 32
    see(lambda: htop_pid in process_list(), "peer htop and function keys on the resized bottom row",
        "ssh-htop-resized")
    see(lambda: (row := selection()) is not None and row + 1 < len(process_list()), "htop selection")
    start = selection()
    viewer.key(0xff54)
    see(lambda: selection() == start + 1, "Down moved the selection one row")
    viewer.key(0xff52)
    see(lambda: selection() == start, "Up restored the selection")
    viewer.key(ord("q"))
    wait_process(server, lambda ps: htop_pid not in ps)
    see(lambda: output(r".*\$"), "local dev prompt after htop quit")
    enter("printf '\\nLOCAL_RETURN %s %s\\n' \"$$\" \"$?\"")
    see(lambda: output(f"LOCAL_RETURN {shell_pid} 0"), "same local shell with SSH exit status 0")
    enter("printf '\\n'; busybox stty -g")
    see(lambda: local_tty_modes() == [initial_mode, initial_mode], "local tty settings restored")
    enter("exit")
    see(lambda: output(r"solin#"), "native Terminal shell after dev exited")
    viewer.click(569, 141)
    wait_process(client, lambda ps: "terminal" not in ps.values())
    print(f"Graphical Terminal: {command}; peer PID {probe_pid} appeared and disappeared, "
          "htop redrew at 80x32, Down/Up changed selection, and q restored the local shell and tty settings.",
          flush=True)
