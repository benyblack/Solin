"""Verify text selection and clipboard transfers through stock xterm on VNC."""
import argparse
from pathlib import Path
import subprocess
import time

from gui import ROOT, build_guest, gui, text_at, volume, wait_frame
from gui_apps import wait_process
from gui_xapps import XTERM, find_text
from milestones import background
from native_tools import extract


def exercise(disk, output, label):
    def evidence(name):
        return output / f"{label}-clipboard-{name}.png" if output else None

    with gui(disk) as (v, sh):
        def expect(text, x, y, name=None):
            wait_frame(v, lambda: text_at(v, text, x, y, 2), evidence(name) if name else None, text)

        def ctrl(char):
            v.key(ord(char), control=True)

        def middle(x, y):
            v.pointer(x, y)
            v.pointer(x, y, buttons=2)
            v.pointer(x, y)
            v.pointer(630, 60)

        def enter(line):
            v.type_text(line)
            v.key(0xff0d)

        def verify_terminal_file(path, text):
            deadline = time.monotonic() + 10
            while True:
                result = sh(f"cat {path}")
                if result == text + "\n":
                    return
                if time.monotonic() >= deadline:
                    raise AssertionError((path, result))
                time.sleep(0.1)

        def terminal_corner():
            if title := find_text(v, "dash"):
                return title[0] - 9, title[1] - 7
            return None

        def terminal_line(text, name, column=0):
            x0, y0 = terminal_corner()
            x = x0 + 3 + column * 6

            def line():
                return next((y for y in range(y0 + 25, v.height - 7)
                             if text_at(v, text, x, y, 1)), None)

            wait_frame(v, line, evidence(name), text)
            return x, line()

        def launch(resource=""):
            command = "xterm -fn fixed " + resource + " -e /bin/dash"
            pid = int(background(sh, command))
            wait_process(sh, lambda procs: pid in procs and "dash" in procs.values(), timeout=45)

            def prompt_visible():
                if corner := terminal_corner():
                    x, y = corner
                    return text_at(v, "#", x + 3, y + 25, 1)
                return False

            wait_frame(v, prompt_visible, evidence("xterm-prompt"), "xterm prompt", timeout=45)
            return pid

        def stop(pid):
            assert sh(f"kill {pid}") == ""
            wait_process(sh, lambda procs: pid not in procs and "dash" not in procs.values())

        def select_xterm_output(text, name):
            enter(f"echo '{text}'")
            x, y = terminal_line(text, name)
            sample = 4 * (v.width * y + x + 5)
            before = v.pixels[sample:sample + 3]
            v.drag((x + 2, y + 3), (x + len(text) * 6, y + 3))
            wait_frame(v, lambda: v.pixels[sample:sample + 3] != before,
                       evidence(name + "-selected"), "xterm selection highlight")

        assert sh("busybox sha256sum /bin/xterm").split() == [XTERM, "/bin/xterm"]
        expect("Editor", 246, 109)
        v.click(513, 116)
        expect("New text file", 126, 179)
        enter("clipnote.txt")
        expect("clipnote.txt", 250, 147)
        v.type_text("Hello from Solin")
        v.key(0xff50, shift=True)  # Shift+Home
        ctrl("c")
        expect("Copied selected text.", 17, 457, "keyboard-selection")
        ctrl("x")
        ctrl("v")
        ctrl("s")
        expect("Saved file.", 17, 457)
        assert sh("cat /clipnote.txt") == "Hello from Solin\n"
        v.key(0xff51, shift=True)  # Make PRIMARY distinct from the CLIPBOARD contents.

        pid = launch("-xrm '*selectToClipboard:true'")
        v.type_text("printf %s '")
        v.key(0xff63, shift=True)  # xterm Shift+Insert inserts SELECT.
        terminal_line("Hello from Solin", "into-xterm", column=len("# printf %s '"))
        enter("' > /from-editor.txt")
        verify_terminal_file("/from-editor.txt", "Hello from Solin")

        select_xterm_output("xterm clipboard", "xterm-clipboard")
        v.click(396, 38)
        expect("clipnote.txt", 250, 147)
        ctrl("a")
        ctrl("v")
        expect("xterm clipboard", 250, 183, "into-editor")
        ctrl("s")
        expect("Saved file.", 17, 457)
        assert sh("cat /clipnote.txt") == "xterm clipboard\n"
        stop(pid)

        # The native drag publishes PRIMARY. Stock xterm's default middle click reads it.
        v.drag((250, 187), (250 + len("xterm clipboard") * 12, 187))
        pid = launch()
        v.type_text("printf %s '")
        corner = terminal_corner()
        middle(corner[0] + 100, corner[1] + 30)
        terminal_line("xterm clipboard", "primary-into-xterm", column=len("# printf %s '"))
        enter("' > /from-primary.txt")
        verify_terminal_file("/from-primary.txt", "xterm clipboard")

        select_xterm_output("xterm primary", "xterm-primary")
        v.click(396, 38)
        expect("clipnote.txt", 250, 147)
        v.key(0xff57)  # End
        v.key(0xff0d)
        middle(250, 207)
        expect("xterm primary", 250, 203, "primary-into-editor")
        ctrl("s")
        expect("Saved file.", 17, 457)
        stop(pid)
        middle(250, 227)
        expect("No clipboard text available.", 17, 457, "owner-exited")
        assert "consistent" in sh("fsck")

    assert extract(disk, "/from-editor.txt") == b"Hello from Solin"
    assert extract(disk, "/from-primary.txt") == b"xterm clipboard"
    assert extract(disk, "/clipnote.txt") == b"xterm clipboard\nxterm primary"
    print(f"{label}: VNC keyboard and mouse selection, native paste, and stock xterm "
          "PRIMARY/CLIPBOARD transfers passed in both directions.", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--screenshots", type=Path)
    args = parser.parse_args()
    if args.screenshots:
        args.screenshots.mkdir(parents=True, exist_ok=True)
    for label in ("factory", "guest-built"):
        with volume() as disk:
            subprocess.run(["make", "install-xterm", "SOLIN_VOLUME=" + disk], cwd=ROOT, check=True)
            if label == "guest-built":
                build_guest(disk)
            exercise(disk, args.screenshots, label)


if __name__ == "__main__":
    main()
