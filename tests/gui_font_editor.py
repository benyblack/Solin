"""Verify the bundled grayscale atlas and Editor hit testing over VNC."""
import argparse
from pathlib import Path

from gui import build_guest, gui, native_font, native_text_at, volume, wait_frame
from milestones import edit
from shell_tools import boot


STRIKE = "editor_compact"
TITLE = "Solin journal"
SPECIMEN = "Il1  O0  rn m"
JOURNAL = f"{TITLE}\n{SPECIMEN}\nFiles: journal.txt\n08:15  Room 101\n"
PATH = "/movies/journal.txt"
CARET = bytes.fromhex("17675d")
SELECTION = bytes.fromhex("d4eae3")


def exercise(disk, output, label):
    with boot(disk, startup_timeout=90) as sh:
        edit(sh, PATH, JOURNAL)

    def evidence(step):
        return output / f"{label}-editor-font-{step}.png" if output and step else None

    with gui(disk, resolution="640x480") as (v, sh):
        advance, height, _ = native_font(STRIKE)

        def matches(text, x, y):
            return native_text_at(v, text, x, y, STRIKE)

        def expect(text, x, y, screenshot=None):
            wait_frame(v, lambda: matches(text, x, y), evidence(screenshot), text)

        def pixel(x, y):
            start = (y * v.width + x) * 4
            return bytes(v.pixels[start:start + 3])

        def caret(column):
            return pixel(250 + column * advance - 1, 202) == CARET

        def selected(column):
            return pixel(250 + column * advance + 1, 201) == SELECTION

        expect("Editor", 246, 109)
        assert (v.width, v.height) == (640, 480)
        assert not matches(SPECIMEN, 250, 243)

        def open_entry(name):
            def rows():
                return [i for i in range(8) if matches(name, 55, 186 + i * 26)]

            wait_frame(v, rows, None, f"{name} in Files")
            v.click(100, 193 + rows()[0] * 26)
            v.key(0xff0d)
            v.pointer(630, 54)

        open_entry("movies")
        expect("/movies", 30, 147)
        open_entry("journal.txt")
        expect("journal.txt", 250, 147)
        expect(TITLE, 250, 183)
        expect(SPECIMEN, 250, 203, "journal")
        expect("Files: journal.txt", 250, 223)
        expect("08:15  Room 101", 250, 243)

        def cell(column):
            return tuple(pixel(250 + column * advance + x, 203 + y)
                         for y in range(height) for x in range(advance))

        for columns in ((0, 1, 2), (5, 6), (9, 10, 12)):
            cells = [cell(column) for column in columns]
            assert len(set(cells)) == len(columns)
            assert all(len(set(glyph)) >= 4 for glyph in cells)

        v.click(250 + 2 * advance, 210)
        v.pointer(630, 54)
        wait_frame(v, lambda: caret(2), evidence("caret"), "caret between l and 1")
        v.key(0xff53, shift=True)
        wait_frame(v, lambda: caret(3) and selected(2) and not selected(1) and not selected(3),
                   evidence("shift-selection"), "selection of exactly 1")
        v.type_text("!")
        expect("Il!  O0  rn m", 250, 203)

        v.drag((250 + 9 * advance, 210), (250 + 11 * advance, 210))
        v.pointer(630, 54)
        wait_frame(v, lambda: caret(11) and selected(9) and selected(10) and
                   not selected(8) and not selected(11) and
                   matches("rn", 250 + 9 * advance, 203), evidence("drag-selection"),
                   "antialiased rn on exactly two selected cells")
        v.type_text("RN")
        expect("Il!  O0  RN m", 250, 203)
        v.key(ord("s"), control=True)
        expect("Saved file.", 17, 457, "saved")
        assert sh(f"cat {PATH}") == JOURNAL.replace(SPECIMEN, "Il!  O0  RN m")
        assert "consistent" in sh("fsck")
    print(f"{label}: journal glyphs, mouse caret, keyboard and drag selections, and saved bytes verified.",
          flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--screenshots", type=Path)
    parser.add_argument("--release", choices=("factory", "guest-built"))
    args = parser.parse_args()
    if args.screenshots:
        args.screenshots.mkdir(parents=True, exist_ok=True)
    for label in (args.release,) if args.release else ("factory", "guest-built"):
        with volume() as disk:
            if label == "guest-built":
                build_guest(disk)
            exercise(disk, args.screenshots, label)


if __name__ == "__main__":
    main()
