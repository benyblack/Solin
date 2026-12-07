"""Verify native window resizing with stock htop and an unsaved Editor draft."""
import argparse
from pathlib import Path
import re
import subprocess

from gui import ROOT, gui, text_at, volume, wait_frame
from gui_apps import HTOP, TERM, frame_text, wait_process
from milestones import background

EDGE = bytes.fromhex("78 91 90")


def exercise(disk, output, label):
    def evidence(name):
        return output / f"{label}-{name}.png" if output and name else None

    with gui(disk) as (v, sh):
        def expect(text, x, y, scale=1, save=None):
            wait_frame(v, lambda: text_at(v, text, x, y, scale), evidence(save), text)

        def cmd(line):
            v.type_text(line)
            v.key(0xff0d)

        def pixel(x, y):
            start = (y * v.width + x) * 4
            return v.pixels[start:start + 3]

        def edge(x, y, vertical=False):
            # VNC pointer positions can round by one pixel in the guest tablet.
            return any(pixel(x + offset if vertical else x, y if vertical else y + offset) == EDGE
                       for offset in (-1, 0, 1))

        def processes(rows, columns):
            lines, colors = frame_text(v, rows=rows, columns=columns)
            return {int(m[1]): colors[y][m.end(1)-1] for y, line in enumerate(lines)
                    if (m := re.match(r"^\s*(\d+)\s+\S+\s+", line))}

        def has_htop_size(rows, columns):
            # htop puts its menu on the PTY's last line and colors it through the last column.
            lines, colors = frame_text(v, rows=rows, columns=columns)
            quit_at = lines[-1].find("Quit")
            return ("F10" in lines[-1] and quit_at >= 0 and
                    colors[-1][-1] == colors[-1][quit_at] != colors[0][-1])

        def selection(rows, columns):
            items = processes(rows, columns)
            papers = list(items.values())
            return next((pid for pid, paper in items.items() if papers.count(paper) == 1), None)

        assert sh("pkg digest /bin/htop").strip() == HTOP
        expect("Editor", 246, 109, 2)
        v.click(490, 38)
        expect("solin#", TERM[0] + 8, TERM[1] + 8)
        v.drag((340, 430), (340, 309))
        v.pointer(600, 60)
        wait_frame(v, lambda: edge(340, 309), evidence("terminal-short"), "short Terminal bottom edge")
        # A compact starting size ensures some real PIDs are below the fold on
        # this system, where there are at most eleven process slots.
        job = background(sh, "spin")
        cmd("htop -d 2 -s PID")
        wait_process(sh, lambda procs: "htop" in procs.values())
        wait_frame(v, lambda: has_htop_size(13, 80) and len(processes(13, 80)) >= 2,
                   evidence("htop-short"), "htop rendered at 80 columns by 13 rows")
        before = len(processes(13, 80))

        # Keep htop running while dragging the corner. Both PTY dimensions change.
        v.drag((582, 309), (618, 463))
        v.pointer(630, 60)
        wait_frame(v, lambda: edge(618, 430, vertical=True) and edge(340, 463) and
                   has_htop_size(27, 86) and len(processes(27, 86)) > before,
                   evidence("htop-tall"), "resized htop menu and more live PID rows")
        after = len(processes(27, 86))

        v.drag((618, 463), (582, 309))
        v.pointer(630, 60)
        wait_frame(v, lambda: edge(582, 265, vertical=True) and edge(340, 309) and has_htop_size(13, 80) and
                   len(processes(13, 80)) == before,
                   None, "htop redrew the smaller PTY")
        wait_frame(v, lambda: selection(13, 80) is not None, None, "selected htop PID")
        first = selection(13, 80)
        order = list(processes(13, 80))
        next_pid = order[order.index(first) + 1]
        v.key(0xff54)
        wait_frame(v, lambda: selection(13, 80) == next_pid, None, "Down selected next PID")
        v.key(0xff52)
        wait_frame(v, lambda: selection(13, 80) == first, None, "Up restored PID")
        v.key(ord("q"))
        wait_process(sh, lambda procs: "htop" not in procs.values())
        cmd("echo returned")
        wait_frame(v, lambda: any(line.strip() == "returned" for line in frame_text(v, rows=13)[0]),
                   None, "shell resumed after q")
        assert sh(f"kill {job}") == ""
        print(f"{label}: stock htop redrew at 80x13, 86x27, and 80x13, increasing visible "
              f"PID rows from {before} to {after}. Arrows and q worked after shrinking.", flush=True)

        v.click(392, 38)
        v.click(513, 116)
        expect("New text file", 126, 179, 2)
        v.type_text("resize-draft.txt")
        v.key(0xff0d)
        expect("resize-draft.txt", 250, 147, 2)
        v.type_text("draft survives resize")
        expect("draft survives resize", 250, 183, 2)
        v.drag((639, 479), (583, 418))
        v.pointer(630, 60)
        wait_frame(v, lambda: edge(583, 380, vertical=True) and edge(540, 418) and
                   text_at(v, "draft survives resize", 250, 183, 2) and
                   text_at(v, "Unsaved changes", 17, 396, 2),
                   evidence("editor-shrunk"), "smaller Editor with its unsaved draft and status")
        v.click(520, 116)
        expect("Saved file.", 17, 396, 2)
        assert sh("cat /resize-draft.txt").strip() == "draft survives resize"
        assert "consistent" in sh("fsck")
        print(f"{label}: Editor kept its unsaved draft and saved it after resizing.", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--screenshots", type=Path)
    args = parser.parse_args()
    if args.screenshots:
        args.screenshots.mkdir(parents=True, exist_ok=True)
    with volume() as disk:
        subprocess.run(["make", "install-htop", "SOLIN_VOLUME=" + disk], cwd=ROOT, check=True)
        exercise(disk, args.screenshots, "factory")


if __name__ == "__main__":
    main()
