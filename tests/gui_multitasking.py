"""Verify six live windows, preserved app state, and released surfaces over VNC."""
import argparse
from pathlib import Path
import re
import subprocess

from gui import ROOT, build_guest, gui, text_at, volume, wait_frame
from gui_apps import frame_text, running, wait_process
from gui_launcher import ALT, ESCAPE, RETURN, TAB, open_application

EDITOR, TERMINAL, MESSAGE, MOVIE, BREAKOUT, XEYES = (
    "Files and Editor", "Terminal", "xmessage", "Movie Player", "Breakout", "xeyes"
)
TITLES = (EDITOR, TERMINAL, MESSAGE, MOVIE, BREAKOUT, XEYES)
DRAFT = "unsaved draft"
ACCENT = bytes.fromhex("17675d00")
CLOSE = bytes.fromhex("923b2800")
TITLE_STRIPE = re.compile(re.escape(ACCENT * 12) + b"(?:" + re.escape(ACCENT) + b")*")


def focused_title_position(viewer, title):
    row_bytes = viewer.width * 4
    pixels = viewer.pixels
    for y in range(68, viewer.height - 14):
        row = y * row_bytes
        # Editor's file-list icons can use the title color on the same scanline.
        for stripe in TITLE_STRIPE.finditer(pixels, row, row + row_bytes):
            if stripe.start() % 4:
                continue
            left = (stripe.start() - row) // 4
            x = left + 9
            if text_at(viewer, title, x, y + 7, 1):
                return x, y + 7
            if left == 0 and text_at(viewer, title, 8, y + 7, 1):
                return 8, y + 7
    return None


def focused_title(viewer, title):
    return focused_title_position(viewer, title) is not None


def close_focused_title(v, title, evidence=None):
    def close_position():
        position = focused_title_position(v, title)
        if position is None:
            return None
        x, y = position
        row_bytes = v.width * 4
        top = (y - 7) * row_bytes
        right = x
        while right < v.width and v.pixels[top + right * 4:top + right * 4 + 4] == ACCENT:
            right += 1
        row = (y - 3) * row_bytes
        button = v.pixels.find(CLOSE * 16, row + x * 4, row + right * 4)
        return ((button - row) // 4 + 10, y - 3) if button >= 0 else None

    wait_frame(v, lambda: close_position() is not None, evidence, f"{title} close button")
    v.click(*close_position())
    v.pointer(630, 60)


def open_dirty_editor(v, sh, evidence=None):
    wait_frame(v, lambda: focused_title(v, EDITOR), None, "initial Editor")
    v.click(513, 116)
    wait_frame(v, lambda: text_at(v, "New text file", 126, 179, 2), None, "new-file dialog")
    v.click(380, 240)
    v.type_text("draft.txt")
    v.key(TAB)
    v.key(RETURN)
    wait_frame(v, lambda: text_at(v, "draft.txt", 250, 147, 2), None, "new draft")
    v.click(571, 190)
    v.type_text(DRAFT)
    wait_frame(v, lambda: text_at(v, DRAFT, 250, 183, 2), evidence, "unsaved draft")
    return next(pid for pid, name in running(sh).items() if name == "editor")


def open_htop(v, sh, evidence=None):
    open_application(v, TERMINAL)
    wait_frame(v, lambda: focused_title(v, TERMINAL) and text_at(v, "solin#", 94, 160, 1),
               None, "interactive Terminal")
    v.type_text("htop -d 2 -s PID")
    v.key(RETURN)
    processes = wait_process(sh, lambda procs: "htop" in procs.values())
    pid = next(pid for pid, name in processes.items() if name == "htop")
    htop_visible(v, pid, evidence)
    return pid


def htop_visible(v, pid, evidence=None):
    wait_frame(v, lambda: focused_title(v, TERMINAL) and any(
        re.match(rf"^\s*{pid}\s+.*htop", line) for line in frame_text(v)[0]),
        evidence, f"same htop PID {pid} visible in Terminal")


def switch_to(v, title):
    def focused():
        names = [name for name in TITLES if focused_title(v, name)]
        return names[0] if len(names) == 1 else None

    v.pointer(630, 60)
    v.capture()
    if focused() == title:
        return
    order = []
    v.key_edge(ALT, True)
    try:
        for _ in range(len(TITLES)):
            previous = focused()
            v.key(TAB)
            wait_frame(v, lambda: focused() not in (None, previous),
                       None, "next focused window")
            current = focused()
            order.append(current)
            if current == title:
                return
    finally:
        v.key_edge(ALT, False)
    raise AssertionError(f"Alt+Tab never focused {title}: {order}")


def check_htop_and_draft(v, sh, htop_pid, editor_pid):
    switch_to(v, TERMINAL)
    htop_visible(v, htop_pid)
    switch_to(v, EDITOR)
    wait_frame(v, lambda: text_at(v, DRAFT, 250, 183, 2), None, "preserved unsaved draft")
    processes = running(sh)
    assert processes[htop_pid] == "htop" and processes[editor_pid] == "editor", processes
    assert sh("cat /draft.txt") == "", "the draft unexpectedly reached disk"


def memory_free(sh):
    # X clients can write locale and extension diagnostics to the serial console.
    sh.send(b"free\n")
    report = sh.until()
    match = re.search(r"^RAM \(KiB\)  total \d+  reserved \d+  free (\d+)$", report, re.M)
    assert match, report
    return int(match[1])


def open_cycle(v, sh, evidence):
    def show(title, name=None):
        wait_frame(v, lambda: focused_title(v, title), evidence(name) if name else None,
                   f"focused {title}")

    def four_windows_visible():
        position = focused_title_position(v, MOVIE)
        return (position is not None
                and text_at(v, "Playing", position[0] + 70, position[1] + 262, 1)
                and text_at(v, EDITOR, 8, 75, 1)
                and text_at(v, TERMINAL, 94, 137, 1)
                and text_at(v, MESSAGE, *message_position, 1))

    open_application(v, EDITOR)
    editor = open_dirty_editor(v, sh, evidence("draft"))
    htop = open_htop(v, sh, evidence("htop"))
    open_application(v, "Xmessage")
    v.pointer(630, 60)
    show(MESSAGE)
    x, y = focused_title_position(v, MESSAGE)
    message_position = (x + 130, y - 130)
    v.drag((x + 12, y + 4), (message_position[0] + 12, message_position[1] + 4))
    v.pointer(630, 60)
    wait_frame(v, lambda: focused_title_position(v, MESSAGE) == message_position,
               None, "Xmessage moved clear of the movie")
    show(MESSAGE, "message")
    open_application(v, MOVIE)
    v.pointer(630, 60)
    wait_frame(v, four_windows_visible, evidence("fourth-window-playing"),
               "Movie Player playing as the fourth window")
    switch_to(v, TERMINAL)
    htop_visible(v, htop, evidence("same-htop-after-movie"))
    open_application(v, BREAKOUT)
    v.pointer(630, 60)
    show(BREAKOUT)
    open_application(v, "Xeyes")
    v.pointer(630, 60)
    show(XEYES, "sixth-window")

    # Hold Alt for the entire traversal to verify a single six-window order.
    v.key_edge(ALT, True)
    try:
        for title in (BREAKOUT, TERMINAL, MESSAGE, MOVIE, EDITOR, XEYES):
            v.key(TAB)
            show(title, "cycle-" + title.lower().replace(" ", "-"))
    finally:
        v.key_edge(ALT, False)
    return editor, htop


def close_cycle(v, sh, editor, htop, evidence):
    check_htop_and_draft(v, sh, htop, editor)

    # Exercise removal through normal client close, manager close, and process exit.
    switch_to(v, BREAKOUT)
    close_focused_title(v, BREAKOUT, evidence("breakout-close"))
    try:
        wait_process(sh, lambda procs: "breakout" not in procs.values())
    except AssertionError:
        if evidence("breakout-close-failure"):
            v.capture()
            v.save(evidence("breakout-close-failure"))
        raise
    wait_frame(v, lambda: not focused_title(v, BREAKOUT), None, "Breakout removed")
    switch_to(v, MOVIE)
    v.key(ESCAPE)
    wait_process(sh, lambda procs: "movie" not in procs.values())
    wait_frame(v, lambda: not focused_title(v, MOVIE), None, "Movie Player removed")
    switch_to(v, MESSAGE)
    message = next(pid for pid, name in running(sh).items() if name == "xmessage")
    assert sh(f"kill {message}") == ""
    wait_process(sh, lambda procs: message not in procs)
    wait_frame(v, lambda: not focused_title(v, MESSAGE), None, "Xmessage removed")
    switch_to(v, XEYES)
    close_focused_title(v, XEYES)
    wait_process(sh, lambda procs: "xeyes" not in procs.values())
    wait_frame(v, lambda: not focused_title(v, XEYES), None, "Xeyes removed")
    switch_to(v, TERMINAL)
    htop_visible(v, htop)
    v.key(ord("q"))
    wait_process(sh, lambda procs: htop not in procs)
    close_focused_title(v, TERMINAL)
    wait_process(sh, lambda procs: "terminal" not in procs.values())
    wait_frame(v, lambda: focused_title(v, EDITOR) and text_at(v, DRAFT, 250, 183, 2),
               evidence("draft-after-closing"), "unsaved draft after all other windows closed")
    v.click(435, 116)  # Revert the test draft before closing its Editor.
    wait_frame(v, lambda: text_at(v, "Restored saved text.", 17, 457, 2), None, "draft reverted")
    close_focused_title(v, EDITOR)
    wait_process(sh, lambda procs: editor not in procs)
    wait_frame(v, lambda: not focused_title(v, EDITOR), None, "empty desktop")
    assert sh("rm /draft.txt") == ""


def exercise(disk, output, label):
    with gui(disk, power_cut=True) as (v, sh):
        wait_frame(v, lambda: focused_title(v, EDITOR), None, "initial Editor")
        close_focused_title(v, EDITOR)
        wait_frame(v, lambda: not focused_title(v, EDITOR), None, "empty desktop")
        baseline = memory_free(sh)
        used = []
        for cycle in range(1, 3):
            def evidence(name):
                return output / f"{label}-cycle-{cycle}-{name}.png" if output else None

            editor, htop = open_cycle(v, sh, evidence)
            used.append(baseline - memory_free(sh))
            assert used[-1] >= 5 * 1024, (baseline, used)
            close_cycle(v, sh, editor, htop, evidence)
            available = memory_free(sh)
            assert available == baseline, (cycle, baseline, available)
        assert "consistent" in sh("fsck")
        # Leave all six running, then cut VM power at the focused Xeyes window.
        open_cycle(v, sh, lambda name: None)
    with gui(disk) as (v, sh):
        v.pointer(630, 60)
        wait_frame(v, lambda: focused_title(v, XEYES),
                   output / f"{label}-six-cold-boot.png" if output else None,
                   "six-window workspace restored with Xeyes focused", timeout=30)
        for title in TITLES:
            switch_to(v, title)
        assert "htop" not in running(sh).values()
        assert sh("cat /draft.txt") == ""
        assert "consistent" in sh("fsck")
    print(f"{label}: Movie Player as fourth window, same htop, six-window Alt+Tab, "
          f"unsaved drafts preserved, and {used} KiB of surface storage returned to the "
          f"{baseline} KiB baseline after each cycle. All six apps reopened after a power cut.",
          flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--screenshots", type=Path)
    parser.add_argument("--factory-only", action="store_true")
    args = parser.parse_args()
    if args.screenshots:
        args.screenshots.mkdir(parents=True, exist_ok=True)
    for label in ("factory",) if args.factory_only else ("factory", "guest-built"):
        with volume() as disk:
            subprocess.run(["make", "install-htop", "install-xmessage", "install-xeyes",
                            "SOLIN_VOLUME=" + disk],
                           cwd=ROOT, check=True)
            if label == "guest-built":
                build_guest(disk)
            exercise(disk, args.screenshots, label)


if __name__ == "__main__":
    main()
