"""Exercise the data-driven Applications menu and Alt+Tab over VNC."""
import argparse
from pathlib import Path
import subprocess

from gui import ROOT, build_guest, gui, text_at, volume, wait_frame
from gui_apps import wait_process
from gui_xapps import find_text, focused_corner

APPLICATIONS = (327, 58)
MENU_X, FIRST_ROW_Y, ROW_HEIGHT, ROW_COUNT = 242, 77, 24, 12
ALT, TAB, RETURN, ESCAPE = 0xffe9, 0xff09, 0xff0d, 0xff1b


def menu_row(viewer, text):
    return next((y for i in range(ROW_COUNT) if text_at(
        viewer, text + " ", MENU_X, (y := FIRST_ROW_Y + i * ROW_HEIGHT), 1)), None)


def open_application(viewer, name, output=None):
    """Choose one of the visible Applications entries without using the console."""
    viewer.click(*APPLICATIONS)
    wait_frame(viewer, lambda: menu_row(viewer, name) is not None, output,
               name + " in Applications")
    viewer.click(395, menu_row(viewer, name) + 3)


def exercise(disk, output, label):
    def evidence(name):
        return output / f"{label}-{name}.png" if output else None

    with gui(disk) as (v, sh):
        def focused_terminal():
            return focused_corner(v) == (85, 130) and text_at(v, "Terminal", 94, 137, 1)

        def focused_xterm():
            corner = focused_corner(v)
            if corner is None:
                return False
            x, y = corner
            return text_at(v, "dash", x + 9, y + 7, 1) and text_at(v, "#", x + 3, y + 25, 1)

        def focused_editor():
            return focused_corner(v) == (0, 68) and text_at(v, "Files and Editor", 8, 75, 1)

        wait_frame(v, focused_editor, None, "cold-boot desktop and Editor")
        open_application(v, "Xterm", evidence("applications"))
        wait_frame(v, focused_xterm, evidence("xterm-menu-launch"), "Xterm launched from Applications", timeout=45)
        v.type_text("printf 'Hello from %s\\n' Solin > /notes.txt")
        v.key(RETURN)
        v.type_text("cat /notes.txt")
        v.key(RETURN)
        wait_frame(v, lambda: find_text(v, "Hello from Solin"),
                   evidence("xterm-menu-cat"), "cat /notes.txt in the launched Xterm")

        # Start a third window, then hold Alt over successive Tab presses. The
        # second press must reach the third window despite the first raise.
        open_application(v, "Terminal")
        wait_frame(v, focused_terminal, None, "native Terminal launched from Applications")
        v.key_edge(ALT, True)
        v.key(TAB)
        wait_frame(v, lambda: focused_xterm() and find_text(v, "Hello from Solin"),
                   evidence("alt-tab-xterm"), "first held Alt+Tab restored the Xterm output")
        v.key(TAB)
        wait_frame(v, focused_editor, evidence("alt-tab-editor"), "second held Alt+Tab focused Editor")
        v.key_edge(ALT, False)
        v.key(TAB, alt=True)
        wait_frame(v, focused_xterm, None, "new Alt+Tab began from the current stacking order")
        v.type_text("printf 'focus-%s\\n' xterm")
        v.key(RETURN)
        wait_frame(v, lambda: find_text(v, "focus-xterm"), None, "Xterm accepted typing after Alt+Tab")

        v.type_text("exit")
        v.key(RETURN)
        wait_frame(v, focused_editor, None, "focused Editor after Xterm closed")
        v.key(TAB, alt=True)
        wait_frame(v, focused_terminal, None, "Alt+Tab skipped closed Xterm")
        v.type_text("echo focus-native")
        v.key(RETURN)
        wait_frame(v, lambda: text_at(v, "focus-native", 94, 171, 1),
                   evidence("alt-tab-terminal"), "Terminal typed after Alt+Tab")

        wait_process(sh, lambda procs: "xterm" not in procs.values())
        assert sh("busybox printf 'Custom Terminal\\nnative\\n/bin/terminal\\n' "
                  "> /etc/solin/apps/test-terminal.app") == ""
        assert sh("busybox printf 'Missing App\\nx11\\n/bin/missing\\n' "
                  "> /etc/solin/apps/test-missing.app") == ""
        v.click(*APPLICATIONS)
        wait_frame(v, lambda: menu_row(v, "Custom Terminal") is not None, None, "new registry entry")
        assert menu_row(v, "Missing App") is None
        v.key(ESCAPE)
        wait_frame(v, lambda: menu_row(v, "Custom Terminal") is None and focused_terminal(),
                   None, "Escape closed the Applications menu")
        assert "consistent" in sh("fsck")
    print(f"{label}: cold-launch Xterm, three-window Alt+Tab, native and X11 typing and live menu refresh passed.",
          flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--screenshots", type=Path)
    args = parser.parse_args()
    if args.screenshots:
        args.screenshots.mkdir(parents=True, exist_ok=True)
    for label in ("factory", "guest-built"):
        with volume() as disk:
            subprocess.run(["make", "install-xapps", "SOLIN_VOLUME=" + disk], cwd=ROOT, check=True)
            if label == "guest-built":
                build_guest(disk)
            exercise(disk, args.screenshots, label)


if __name__ == "__main__":
    main()
