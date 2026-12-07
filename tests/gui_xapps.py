"""Drive stock xmessage and xterm over VNC on factory and guest-built Solin."""
import argparse
from functools import lru_cache
from pathlib import Path
import subprocess

from gui import FONT, ROOT, build_guest, gui, text_at, volume, wait_frame
from gui_apps import wait_process
from gui_resize import exercise as resize_terminal
from milestones import background

XMESSAGE = "012cac6398e4b6c0fb307dcf15206911a2ac5baee8e81ffec525ac8764125c2f"
XTERM = "4a8137be8f226e5fd9e80f69d8d9ded2a38acfcd1ae1de9037e77f5dcfb53f4f"


@lru_cache(maxsize=128)
def native_text_rows(text, font, ink, paper):
    from gui import native_font
    _, height, masks = native_font(font)
    # Match the red channel of the antialiased glyph strip.
    return tuple(bytes((ink * a + paper * (15 - a) + 7) // 15
                       for char in text for a in masks[char][y]) for y in range(height))


def find_native_text(v, red, text, font, ink, paper):
    rows = native_text_rows(text, font, ink, paper)
    anchor = max(range(len(rows)), key=lambda y: len(set(rows[y])))
    if len(set(rows[anchor])) < 2:
        return None
    start = (68 + anchor) * v.width
    while (pos := red.find(rows[anchor], start)) >= 0:
        y, x = divmod(pos, v.width)
        top = y - anchor
        if x + len(rows[0]) <= v.width and top + len(rows) <= v.height and all(
            red.startswith(row, (top + dy) * v.width + x) for dy, row in enumerate(rows)
            if font != "term_compact" or dy != len(rows) - 2
        ):
            return x, top + (1 if font == "term_compact" else 3)
        start = pos + 1
    return None


def find_text(v, text):
    red = v.pixels[::4]
    # Terminal, then the active and inactive native window titles.
    for font, ink, paper in (("term_compact", 0xd6, 0x14), ("ui_compact", 0xff, 0x17),
                             ("ui_compact", 0xff, 0x50)):
        if result := find_native_text(v, red, text, font, ink, paper):
            return result
    # Narrow the search with the first bitmap row, then verify every glyph in full color.
    pixels = v.pixels[::4].translate(bytes([0] * 128 + [1] * 128))
    row = bytes(bool(FONT[c][0] & (16 >> x)) for c in text[:8] for x in range(6))
    for pattern in (row, bytes(1 - value for value in row)):
        start = 68 * v.width
        while (pos := pixels.find(pattern, start)) >= 0:
            y, x = divmod(pos, v.width)
            if text_at(v, text, x, y, 1):
                return x, y
            start = pos + 1
    return None


def focused_corner(v):
    # The entire first scanline of a focused title bar is the desktop accent.
    # Return its top left corner, which is also the northwest resize handle.
    color = bytes.fromhex("17675d00")
    row = v.pixels.find(color * 300, 68 * v.width * 4)
    if row >= 0 and row % 4 == 0:
        return row // 4 % v.width, row // 4 // v.width
    return None


def exercise(disk, output, label):
    def evidence(name):
        return output / f"{label}-{name}.png" if output else None

    with gui(disk) as (v, sh):
        def show(text, name):
            wait_frame(v, lambda: find_text(v, text), evidence(name), text, timeout=45)
            return find_text(v, text)

        def enter(line):
            v.type_text(line)
            v.key(0xff0d)

        assert sh("pkg digest /bin/xmessage").strip() == XMESSAGE
        assert sh("busybox sha256sum /bin/xterm").split() == [XTERM, "/bin/xterm"]
        assert sh("echo 'Hello from Solin' > /notes.txt") == ""
        sh.send(b'run /bin/xmessage -buttons Continue:7 -default Continue "Hello from Solin"\n')
        message = show("Hello from Solin", "xmessage")
        show("Continue", "xmessage")
        v.click(490, 38)
        show("solin#", "terminal-focused")
        enter("echo focus-ok")
        wait_frame(v, lambda: text_at(v, "focus-ok", 94, 171, 1), None, "Terminal received Return")
        v.click(569, 141)
        show("Continue", "dialog-restored")
        v.click(message[0] + 4, message[1] + 3)
        v.key(0xff0d)
        status = sh.until()
        assert "Program exited with status 7" in status, status
        print(f"{label}: stock xmessage displayed the greeting and button; focused Return exited 7.", flush=True)

        def launch():
            pid = int(background(sh, "xterm -fn fixed -e /bin/dash"))
            wait_process(sh, lambda procs: pid in procs and "dash" in procs.values(), timeout=45)

            def prompt_visible():
                corner = focused_corner(v)
                if corner is None:
                    return False
                x, y = corner
                return text_at(v, "dash", x + 9, y + 7, 1) and text_at(v, "#", x + 3, y + 25, 1)

            wait_frame(v, prompt_visible, evidence("xterm-prompt"), "focused Dash prompt", timeout=45)
            return pid

        pid = launch()
        enter("cat /notes.txt")
        show("Hello from Solin", "xterm-cat")
        enter("stty size")
        show("24 80", "xterm-initial-size")
        x, y = focused_corner(v)
        v.drag((x + 1, y + 1), (x + 55, y + 42))
        v.pointer(630, 60)
        enter("stty size")
        show("20 71", "xterm-resized")
        enter("exit")
        wait_process(sh, lambda procs: pid not in procs and "dash" not in procs.values())
        fresh = launch()
        enter("cat /notes.txt")
        show("Hello from Solin", "xterm-relaunched")
        enter("exit")
        wait_process(sh, lambda procs: fresh not in procs and "dash" not in procs.values())
        assert "consistent" in sh("fsck")
        print(f"{label}: stock xterm ran Dash, read /notes.txt, resized from 80×24 to 71×20, exited and relaunched.", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--screenshots", type=Path)
    args = parser.parse_args()
    if args.screenshots:
        args.screenshots.mkdir(parents=True, exist_ok=True)
    for label in ("factory", "guest-built"):
        with volume() as disk:
            subprocess.run(["make", "install-htop", "install-xapps", "SOLIN_VOLUME=" + disk],
                           cwd=ROOT, check=True)
            if label == "guest-built":
                build_guest(disk)
            resize_terminal(disk, args.screenshots, label)
            exercise(disk, args.screenshots, label)


if __name__ == "__main__":
    main()
