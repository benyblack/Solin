# /// script
# requires-python = ">=3.9"
# dependencies = ["pyte==0.8.2"]
# ///
"""Exercise the distribution htop binary using only the Solin VM's serial port."""
import os
from pathlib import Path
import re
import selectors
import subprocess
import time

import pyte

from linux_compat import extract
from milestones import background, edit
from shell_tools import boot
from system_release import install as install_release

ROOT = Path(__file__).resolve().parents[1]
HTOP_SHA256 = "5232add81fd06a2793ea473f56f9d4f91c491e86eceac3c7552b119b9c2dd216"

# A native background job introduces and reaps a real CPU-bound process while
# htop has the foreground terminal. No keyboard input triggers either refresh.
WATCH_SOURCE = """#include <api.h>
#include <string.h>
int main(void)
{
    struct solin_process_info p;
    unsigned long deadline = system_uptime_ms() + 12000;
    for (;;) {
        unsigned i = 0;
        while (process_info(i++, &p) > 0)
            if (!strcmp(p.name, "htop"))
                goto started;
        if (system_uptime_ms() >= deadline)
            return 1;
    }
started:
    deadline = system_uptime_ms() + 1500;
    while (system_uptime_ms() < deadline) {}
    const char *args[] = {"/bin/spin"};
    long child = process_spawn(args[0], 1, args, 0);
    if (child < 0)
        return 2;
    deadline = system_uptime_ms() + 2500;
    while (system_uptime_ms() < deadline) {}
    int status;
    return process_kill(child) < 0 || process_wait(child, &status, 0) < 0;
}
"""


class XtermScreen(pyte.Screen):
    # ncurses compresses runs of identical cells with the xterm REP sequence.
    def repeat_character(self, count=1):
        if self.cursor.x:
            char = self.buffer[self.cursor.y][self.cursor.x - 1].data
            self.draw(char * (count or 1))

    def scroll_region(self, count, down):
        self.save_cursor()
        top, bottom = self.margins or (0, self.lines - 1)
        self.cursor.y = top if down else bottom
        for _ in range(count or 1):
            if down:
                self.reverse_index()
            else:
                self.index()
        self.restore_cursor()

    def scroll_up(self, count=1):
        self.scroll_region(count, False)

    def scroll_down(self, count=1):
        self.scroll_region(count, True)


class XtermStream(pyte.ByteStream):
    csi = dict(pyte.ByteStream.csi, b="repeat_character", S="scroll_up", T="scroll_down")


def process_rows(screen):
    rows = {}
    for y, line in enumerate(screen.display):
        match = re.match(r"^\s*(\d+)\s+\S+\s+", line)
        if match:
            cell = screen.buffer[y][match.end(1) - 1]
            rows[int(match[1])] = (line.rstrip(), cell.bg != "default" or cell.reverse)
    return rows


def selected(rows):
    return next((pid for pid, (_, active) in rows.items() if active), None)


def interactive(sh):
    screen = XtermScreen(80, 24)
    stream = XtermStream(screen)
    background(sh, "/watch")
    sh.send(b"run /bin/htop -d 2 -s PID\n")

    def wait_for(description, predicate):
        deadline = time.monotonic() + 10
        with selectors.DefaultSelector() as selector:
            selector.register(sh.vm.stdout, selectors.EVENT_READ)
            while time.monotonic() < deadline:
                if selector.select(max(0, deadline - time.monotonic())):
                    data = os.read(sh.vm.stdout.fileno(), 16384)
                    assert data, description
                    stream.feed(data)
                    rows = process_rows(screen)
                    if predicate(rows):
                        return rows
        raise AssertionError(description + "\n" + "\n".join(screen.display))

    def contains(rows, name):
        return any(re.search(r"(?:^|[/ ])" + name + r"(?:\s|$)", line) for line, _ in rows.values())

    wait_for("initial live process list", lambda rows: contains(rows, "htop") and
             contains(rows, "init") and not contains(rows, "spin"))
    running = wait_for("spin appeared without keyboard input", lambda rows: contains(rows, "spin"))
    spin_pid = next(pid for pid, (line, _) in running.items() if re.search(r"[/ ]spin\s*$", line))
    stable = wait_for("reaped PID disappeared on refresh", lambda rows: spin_pid not in rows and
                      contains(rows, "htop") and selected(rows) is not None)
    first = selected(stable)
    order = list(stable)
    # ncurses enables application cursor keys, so a terminal sends SS3 A/B.
    sh.send(b"\x1bOB")
    down = selected(wait_for("Down selected the next PID", lambda rows: selected(rows) is not None and
                             selected(rows) != first))
    assert order.index(down) == order.index(first) + 1, (order, first, down)
    sh.send(b"\x1bOA")
    wait_for("Up restored the previous PID", lambda rows: selected(rows) == first)
    sh.send(b"q")
    tail = sh.until(timeout=5)
    assert all(message not in tail for message in ("Error", "exception", "Failed", "exited with status")), tail
    assert sh("echo terminal-restored") == "terminal-restored\n"
    print(f"htop refreshed PID {spin_pid} into and out of view, selected {first} → {down} → {first}, and quit.",
          flush=True)


def check(volume):
    with boot(volume) as sh:
        assert sh("pkg digest /bin/htop") == HTOP_SHA256 + "\n"
        assert "3.4.1" in sh("htop --version")
        edit(sh, "/watch.c", WATCH_SOURCE)
        result = sh("cc --user /watch.c -o /watch", timeout=60)
        assert not result, result
        interactive(sh)
        kernel = sh("build-kernel", timeout=240)
        assert "ld /kbuild/solin.elf" in kernel, kernel
        userland = sh("build-userland", timeout=240)
        assert "Userland staged" in userland, userland
        install_release(sh, "/kbuild/solin.elf")
    with boot(volume) as sh:
        assert "Booting trial release." in sh.startup
        interactive(sh)
        assert "consistent" in sh("fsck")
    assert b"htop" in extract(volume, "/.config/htop/htoprc")


def main():
    volume = subprocess.check_output(["docker", "volume", "create"], text=True).strip()
    try:
        subprocess.run(["make", "install-htop", "SOLIN_VOLUME=" + volume], cwd=ROOT, check=True)
        check(volume)
    finally:
        subprocess.run(["docker", "volume", "rm", volume], check=True, stdout=subprocess.DEVNULL)


if __name__ == "__main__":
    main()
