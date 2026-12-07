"""Verify taskbar and title controls with the same live htop process throughout."""
import argparse
from pathlib import Path
import re
import subprocess

from gui import ROOT, build_guest, gui, native_text_at, text_at, volume, wait_frame
from gui_apps import HTOP, frame_text, wait_process
from gui_launcher import open_application
from gui_xapps import focused_corner
from milestones import background

ACCENT = bytes.fromhex("17675d")
EDGE = bytes.fromhex("789190")
HEADER = bytes.fromhex("182e35")
LAUNCHER = bytes.fromhex("29454b")
TRIANGLE_BACKGROUND = bytes.fromhex("122126")
RETURN, TAB = 0xff0d, 0xff09
EDITOR_TASK, TERMINAL_TASK, TRIANGLE_TASK = 16, 160, 240


def exercise(disk, output, label):
    with gui(disk) as (v, sh):
        def wait(predicate, name):
            image = output / f"{label}-{name}.png" if output else None
            wait_frame(v, predicate, image, name)

        def pixel(x, y):
            index = 4 * (y * v.width + x)
            return v.pixels[index:index + 3]

        def click(x, y):
            v.click(x, y)
            v.pointer(630, 39)

        def task(x, color):
            return pixel(x + 2, 4) == color

        def frame():
            corner = focused_corner(v)
            if not corner:
                return None
            x, y = corner
            right = next((p - 1 for p in range(x, v.width) if pixel(p, y) != ACCENT), v.width - 1)
            bottom = next((p for p in range(y + 22, v.height) if pixel(x + 40, p) == EDGE), None)
            return x, y, right, bottom

        def terminal_size(shape):
            x, y, right, bottom = shape
            return ((bottom - y - 22 - 14) // 11, (right - x - 1 - 16) // 6)

        def htop(shape):
            x, y, _, _ = shape
            rows, columns = terminal_size(shape)
            lines, colors = frame_text(v, origin=(x + 1, y + 22), rows=rows, columns=columns)
            quit_at = lines[-1].find("Quit")
            sized = ("F10" in lines[-1] and quit_at >= 0 and
                     colors[-1][-1] == colors[-1][quit_at] != colors[0][-1])
            return sized, {int(match[1]) for line in lines if (match := re.match(r"^\s*(\d+)\s+\S+\s+", line))}

        def same_process():
            wait_process(sh, lambda procs: procs.get(pid) == "htop" and procs.get(terminal) == "terminal")

        sh.send(b"pkg digest /bin/htop\n")
        assert sh.until().splitlines()[-1] == HTOP
        wait(lambda: text_at(v, "Files and Editor", EDITOR_TASK + 7, 8, 1) and
             task(EDITOR_TASK, ACCENT), "editor-task")
        click(490, 38)
        wait(lambda: text_at(v, "solin#", 94, 160, 1) and task(EDITOR_TASK, LAUNCHER) and
             native_text_at(v, "Files and Editor", EDITOR_TASK + 7, 4, "ui_compact") and
             text_at(v, "Terminal", TERMINAL_TASK + 7, 8, 1) and task(TERMINAL_TASK, ACCENT),
             "terminal-task")
        terminal = next(pid for pid, name in wait_process(sh, lambda p: "terminal" in p.values()).items()
                        if name == "terminal")
        v.drag((340, 430), (340, 309))
        v.drag((202, 141), (229, 161))
        v.pointer(630, 39)
        wait(lambda: (shape := frame()) and shape[:2] != (85, 130) and shape[3] is not None and
             terminal_size(shape) == (13, 80), "moved-short-terminal")
        normal = frame()
        job = int(background(sh, "spin"))
        v.type_text("htop -d 2 -s PID")
        v.key(RETURN)
        pid = next(pid for pid, name in wait_process(sh, lambda p: "htop" in p.values()).items() if name == "htop")
        wait(lambda: htop(normal)[0] and len(htop(normal)[1]) >= 2, "short-htop")
        before = len(htop(normal)[1])

        # A title minimize leaves the live Terminal on the taskbar, behind Editor in focus.
        _, y, right, _ = normal
        click(right - 35, y + 10)
        wait(lambda: task(TERMINAL_TASK, HEADER) and task(EDITOR_TASK, ACCENT) and
             focused_corner(v) == (0, 68), "terminal-minimized")
        same_process()
        click(TERMINAL_TASK + 20, 10)
        wait(lambda: task(TERMINAL_TASK, ACCENT) and frame() == normal and htop(normal)[0],
             "taskbar-restored")
        click(TERMINAL_TASK + 20, 10)
        wait(lambda: task(TERMINAL_TASK, HEADER) and focused_corner(v) == (0, 68), "taskbar-minimized")
        v.key(TAB, alt=True)
        wait(lambda: task(TERMINAL_TASK, ACCENT) and frame() == normal and htop(normal)[0],
             "alt-tab-restored")

        click(right - 58, y + 10)
        maximized = (0, 68, v.width - 1, v.height - 1)
        wait(lambda: frame() == maximized and htop(maximized)[0] and len(htop(maximized)[1]) > before,
             "maximized-htop")
        after = len(htop(maximized)[1])
        same_process()
        click(EDITOR_TASK + 20, 10)
        wait(lambda: task(EDITOR_TASK, ACCENT) and task(TERMINAL_TASK, LAUNCHER), "editor-task-focused")
        v.key(TAB, alt=True)
        wait(lambda: task(TERMINAL_TASK, ACCENT) and frame() == maximized and htop(maximized)[0],
             "maximized-alt-tab")
        click(v.width - 36, 78)
        wait(lambda: task(TERMINAL_TASK, HEADER) and focused_corner(v) == (0, 68), "maximized-minimized")
        click(TERMINAL_TASK + 20, 10)
        wait(lambda: task(TERMINAL_TASK, ACCENT) and frame() == maximized and htop(maximized)[0],
             "maximized-taskbar-restored")

        click(v.width - 59, 78)
        wait(lambda: frame() == normal and htop(normal)[0] and len(htop(normal)[1]) == before,
             "previous-geometry")
        same_process()

        # A fixed-size graphics app has a task and a minimize button, too.
        open_application(v, "Triangle")
        wait(lambda: task(TRIANGLE_TASK, ACCENT) and text_at(v, "Triangle", TRIANGLE_TASK + 7, 8, 1) and
             text_at(v, "Triangle", 350, 224, 1) and pixel(355, 252) == TRIANGLE_BACKGROUND,
             "triangle-task")
        triangle = next(pid for pid, name in wait_process(sh, lambda p: "triangle" in p.values()).items()
                        if name == "triangle")
        click(563, 229)
        wait(lambda: task(TRIANGLE_TASK, HEADER) and task(TERMINAL_TASK, ACCENT) and
             pixel(355, 252) != TRIANGLE_BACKGROUND and frame() == normal, "triangle-minimized")
        v.key(TAB, alt=True)
        wait(lambda: task(TRIANGLE_TASK, ACCENT) and pixel(355, 252) == TRIANGLE_BACKGROUND,
             "triangle-alt-tab-restored")
        wait_process(sh, lambda p: p.get(triangle) == "triangle")
        click(586, 229)
        wait_process(sh, lambda p: triangle not in p)
        wait(lambda: pixel(TRIANGLE_TASK, 2) == HEADER and task(TERMINAL_TASK, ACCENT), "triangle-closed")

        click(EDITOR_TASK + 20, 10)
        click(EDITOR_TASK + 20, 10)
        wait(lambda: task(EDITOR_TASK, HEADER) and task(TERMINAL_TASK, ACCENT), "editor-minimized")
        click(TERMINAL_TASK + 20, 10)
        wait(lambda: task(EDITOR_TASK, HEADER) and task(TERMINAL_TASK, HEADER) and
             focused_corner(v) is None, "all-minimized")
        v.key(TAB, alt=True)
        wait(lambda: task(TERMINAL_TASK, ACCENT) and frame() == normal and htop(normal)[0],
             "alt-tab-from-desktop")

        v.key(ord("q"))
        wait_process(sh, lambda procs: pid not in procs)
        assert sh(f"kill {job}") == ""
        click(right - 12, y + 10)
        wait_process(sh, lambda procs: terminal not in procs)
        wait(lambda: native_text_at(v, "Files and Editor", EDITOR_TASK + 7, 4, "ui_compact")
             and task(EDITOR_TASK, HEADER) and pixel(TERMINAL_TASK, 2) == HEADER,
             "closed-task-removed")
        click(EDITOR_TASK + 20, 10)
        wait(lambda: task(EDITOR_TASK, ACCENT) and focused_corner(v) == (0, 68), "editor-restored")
        assert "consistent" in sh("fsck")
    print(f"{label}: htop PID {pid} survived minimize, Alt+Tab, maximize and restore. "
          f"Visible PID rows changed {before} → {after} → {before}.", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--screenshots", type=Path)
    args = parser.parse_args()
    if args.screenshots:
        args.screenshots.mkdir(parents=True, exist_ok=True)
    for label in ("factory", "guest-built"):
        with volume() as disk:
            subprocess.run(["make", "install-htop", "SOLIN_VOLUME=" + disk], cwd=ROOT, check=True)
            if label == "guest-built":
                build_guest(disk)
            exercise(disk, args.screenshots, label)


if __name__ == "__main__":
    main()
