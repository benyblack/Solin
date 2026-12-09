"""Verify the graphical Terminal, window manager and stock Linux xeyes over VNC."""
import argparse
from functools import lru_cache
from pathlib import Path
import re
import subprocess
import time

from gui import ROOT, build_guest, gui, text_at, volume, wait_frame
from milestones import background

TERM = (86, 152)  # Content origin, inside the desktop's title and border.
HTOP = "5232add81fd06a2793ea473f56f9d4f91c491e86eceac3c7552b119b9c2dd216"
XEYES = "a54a0cb7b1ec12c27e8c716f02aafa22d10f96e9e0fc59703dbd2c1bcc6d0976"


@lru_cache(maxsize=2)
def terminal_alphabet(size):
    from gui import native_font
    width, height, masks = native_font("term_" + size)
    # Choose a pixel free of ink in every glyph, including underlined cells.
    paper = next(y * width + x for y in range(height) if y != height - 2
                 for x in range(width) if all(not mask[y][x] for mask in masks.values()))
    alphabet = {}
    for char, mask in masks.items():
        marks = bytes(bool(a) for row in mask for a in row)
        alphabet[marks] = char
    # Underline spans the penultimate row; the caret leaves the outer pixels
    # untouched on the final row. The real underscore remains distinguishable.
    for marks, char in list(alphabet.items()):
        row = (height - 2) * width
        underlined = marks[:row] + bytes([1]) * width + marks[row + width:]
        alphabet.setdefault(underlined, char)
        for mask in (marks, underlined):
            cursor = mask[:-width + 1] + bytes([1]) * (width - 2) + mask[-1:]
            alphabet.setdefault(cursor, char)
    return width, height, paper, alphabet


def frame_text(v, origin=TERM, rows=24, columns=80, size="compact"):
    """Read glyphs and cell backgrounds from the guest Terminal framebuffer."""
    width, height, paper_pos, alphabet = terminal_alphabet(size)
    py, px = divmod(paper_pos, width)
    pixels = memoryview(v.pixels).cast("I")
    lines, backgrounds = [], []
    for row in range(rows):
        start = (origin[1] + 7 + row * height) * v.width + origin[0] + 8
        chars, colors = [], []
        for column in range(columns):
            cell = start + column * width
            paper = pixels[cell + py * v.width + px]
            marks = bytes(px != paper for y in range(cell, cell + height * v.width, v.width)
                          for px in pixels[y:y + width])
            chars.append(alphabet.get(marks, "?"))
            colors.append(paper)
        lines.append("".join(chars))
        backgrounds.append(colors)
    return lines, backgrounds


def running(sh):
    # Background X clients can write warnings during the echo or after the table.
    sh.send(b"ps\n")
    output = sh.until()
    _, header, table = output.partition("PID  STATE       COMMAND\n")
    assert header, output
    processes = {}
    for line in table.splitlines():
        fields = line.split()
        if len(fields) == 3 and fields[0].isdigit() and fields[1] != "exited":
            pid, _, name = fields
            processes[int(pid)] = name
    assert "ps" in processes.values(), output
    return processes


def wait_process(sh, predicate, timeout=8):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        processes = running(sh)
        if predicate(processes):
            return processes
        time.sleep(0.1)
    raise AssertionError(processes)


def exercise(disk, output, label):
    def evidence(name):
        return output / f"{label}-{name}.png" if output else None

    with gui(disk) as (v, sh):
        def expect(text, x, y, scale=1, save=None):
            wait_frame(v, lambda: text_at(v, text, x, y, scale), evidence(save or "last-frame"), text)

        def cmd(line):
            v.type_text(line)
            v.key(0xff0d)

        def terminal_text(text, save=None):
            wait_frame(v, lambda: any(line.rstrip() == text for line in frame_text(v)[0]),
                       evidence(save or "last-frame"), text)

        expect("Editor", 246, 109, 2)
        assert sh("echo 'Hello from Solin' > /notes.txt") == ""
        assert sh("pkg digest /bin/htop").strip() == HTOP
        assert sh("pkg digest /bin/xeyes").strip() == XEYES
        v.click(490, 38)
        expect("solin#", 94, 160)
        cmd("cat /notes.txt")
        terminal_text("Hello from Solin", "terminal-cat")
        print(f"{label}: cat /notes.txt printed Hello from Solin in Terminal.", flush=True)

        cmd("htop -d 2 -s PID")
        def rows():
            lines, colors = frame_text(v)
            return {int(m[1]): (line, colors[y][m.end(1)-1]) for y, line in enumerate(lines)
                    if (m := re.match(r"^\s*(\d+)\s+\S+\s+", line))}

        wait_frame(v, lambda: any("htop" in line for line, _ in rows().values()),
                   evidence("htop"), "live htop process list")
        pid = int(background(sh, "spin"))
        wait_frame(v, lambda: "spin" in rows().get(pid, ("", None))[0], None, "new spin PID")
        sh(f"kill {pid}")
        wait_frame(v, lambda: pid not in rows() and len(rows()) >= 3, None, "reaped spin PID")

        def selection():
            items = rows()
            if len(items) < 3:
                return None
            papers = [paper for _, paper in items.values()]
            return next((pid for pid, (_, paper) in items.items() if papers.count(paper) == 1), None)

        wait_frame(v, lambda: selection() is not None, None, "htop selected PID")
        selected = selection()
        ids = list(rows())
        v.key(0xff54)
        wait_frame(v, lambda: selection() == ids[ids.index(selected) + 1], None, "Down selected next PID")
        v.key(0xff52)
        wait_frame(v, lambda: selection() == selected, None, "Up restored PID")
        v.key(ord("q"))
        wait_process(sh, lambda procs: "htop" not in procs.values())
        terminal_text("solin#")
        cmd("echo returned")
        terminal_text("returned")
        cmd("spin")
        wait_process(sh, lambda procs: "spin" in procs.values())
        v.key(ord("c"), control=True)
        wait_process(sh, lambda procs: "spin" not in procs.values())
        cmd("echo interrupted")
        terminal_text("interrupted")
        assert sh("echo serial") == "serial\n"
        print(f"{label}: htop refreshed live PID {pid}, arrows changed selection, q and Ctrl-C returned to the GUI shell.", flush=True)

        # Keep a dirty editor open beneath Terminal, then terminate Terminal from serial.
        v.click(392, 38)
        v.click(513, 116)
        expect("New text file", 126, 179, 2)
        v.click(380, 240)
        v.type_text("draft.txt")
        v.key(0xff09)
        v.key(0xff0d)
        expect("draft.txt", 250, 147, 2)
        v.click(571, 190)
        v.type_text("unsaved draft")
        expect("unsaved draft", 250, 183, 2)
        v.click(490, 38)
        expect("Terminal", 94, 137)
        v.drag((202, 141), (242, 171))
        v.pointer(600, 60)
        wait_frame(v, lambda: any(text_at(v, "Terminal", x, y, 1)
                   for x in range(133, 136) for y in range(166, 169)), None, "moved Terminal title")
        assert not text_at(v, "unsaved draft", 250, 183, 2)
        processes = running(sh)
        editor = next(pid for pid, name in processes.items() if name == "editor")
        term = next(pid for pid, name in processes.items() if name == "terminal")
        sh(f"kill {term}")
        expect("unsaved draft", 250, 183, 2, "editor-survived")
        assert running(sh)[editor] == "editor"
        v.click(490, 38)
        expect("solin#", 94, 160)
        v.click(569, 141)
        expect("unsaved draft", 250, 183, 2)
        wait_process(sh, lambda procs: "terminal" not in procs.values())
        print(f"{label}: moved, killed, reopened and closed Terminal. Editor PID {editor} retained its draft.", flush=True)

        v.click(490, 38)
        expect("solin#", 94, 160)
        cmd("xeyes +shape")
        wait_process(sh, lambda procs: "xeyes" in procs.values())
        expect("xeyes", 350, 226)
        def pupils():
            # The stock 150x100 client draws two white ovals with black pupils.
            # Ignore the outlines and the pointer by sampling each eye's inner box.
            pixels = memoryview(v.pixels).cast("I")
            centers = []
            for lo, hi in ((355, 400), (434, 480)):
                dark = [x for y in range(281, 302) for x in range(lo, hi)
                        if (pixels[y*v.width+x] & 0xffffff) == 0]
                if not 60 <= len(dark) <= 165:
                    return ()
                centers.append(sum(dark)/len(dark))
            return tuple(centers)

        v.pointer(140, 290)
        wait_frame(v, lambda: len(pupils()) == 2 and pupils()[0] < 370 and pupils()[1] < 448,
                   evidence("xeyes-left"), "both pupils looking left")
        left = pupils()
        v.pointer(608, 290)
        wait_frame(v, lambda: len(pupils()) == 2 and all(r > l+8 for r,l in zip(pupils(), left)),
                   evidence("xeyes-right"), "both pupils looking right")
        v.click(392, 38)
        wait_frame(v, lambda: text_at(v, "unsaved draft", 250, 183, 2) and
                   not text_at(v, "xeyes", 350, 226, 1), None, "Editor raised above xeyes")
        v.click(583, 37)
        expect("xeyes", 350, 226)
        v.pointer(140, 290)
        wait_frame(v, lambda: len(pupils()) == 2 and pupils()[0] < 370 and pupils()[1] < 448,
                   evidence("xeyes-uncovered"), "repainted eyes after uncover")
        for attempt in range(2):
            v.click(479, 230)
            wait_process(sh, lambda procs: "xeyes" not in procs.values())
            expect("unsaved draft", 250, 183, 2)
            if attempt == 0:
                v.click(583, 37)
                expect("xeyes", 350, 226)
        assert "consistent" in sh("fsck")
        print(f"{label}: unchanged Linux xeyes tracked both pointer moves, repainted and relaunched.", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--screenshots", type=Path)
    args = parser.parse_args()
    if args.screenshots:
        args.screenshots.mkdir(parents=True, exist_ok=True)
    for label in ("factory", "guest-built"):
        with volume() as disk:
            subprocess.run(["make", "install-htop", "install-xeyes", "SOLIN_VOLUME="+disk],
                           cwd=ROOT, check=True)
            if label == "guest-built":
                build_guest(disk)
            exercise(disk, args.screenshots, label)


if __name__ == "__main__":
    main()
