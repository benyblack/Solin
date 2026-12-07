"""Verify Files rename and folder creation through the Solin desktop."""
import argparse
from pathlib import Path

from gui import build_guest, gui, text_at, volume, wait_frame
from native_tools import extract


ENTER = 0xff0d
ESCAPE = 0xff1b
F2 = 0xffbf


def exercise(disk, output, label):
    def evidence(name):
        return output / f"{label}-file-actions-{name}.png" if output else None

    def expect(v, text, x, y, name=None):
        wait_frame(v, lambda: text_at(v, text, x, y, 2),
                   evidence(name) if name else None, text)

    def action(v, text, y):
        v.click(119, 410)
        # The 18-pixel font canvas is centered in a 24-pixel menu row.
        expect(v, text, 25 + (188 - len(text) * 12) // 2, y + 3)
        v.click(100, y + 12)

    def submit(v, name):
        v.type_text(name)
        v.key(ENTER)

    with gui(disk, power_cut=True) as (v, sh):
        expect(v, "Files", 27, 109)
        action(v, "New Folder", 226)
        expect(v, "New Folder", 126, 179)
        submit(v, "Documents")
        expect(v, "Created folder.", 17, 457, "new-folder")
        v.key(ENTER)
        expect(v, "/Documents", 30, 147)

        v.click(513, 116)
        expect(v, "New text file", 126, 179)
        submit(v, "notes.txt")
        expect(v, "notes.txt", 250, 147)
        v.type_text("Saved draft")
        v.key(ord("s"), control=True)
        expect(v, "Saved file.", 17, 457)
        assert sh("cat /Documents/notes.txt") == "Saved draft\n"
        assert sh("write /Documents/blocked.txt occupied") == ""

        v.key(ENTER)
        v.type_text("More notes")
        expect(v, "More notes", 250, 203)
        v.click(100, 193)
        v.key(F2)
        expect(v, "notes.txt", 136, 234)
        v.key(ESCAPE)
        expect(v, "Canceled.", 17, 457)
        action(v, "Rename", 202)
        expect(v, "Rename", 126, 179)
        expect(v, "notes.txt", 136, 234)
        submit(v, "blocked.txt")
        expect(v, "File exists.", 17, 457, "collision")
        assert sh("cat /Documents/blocked.txt") == "occupied\n"
        assert sh("cat /Documents/notes.txt") == "Saved draft\n"
        v.key(ESCAPE)
        expect(v, "More notes", 250, 203)

        # The Editor shortcut targets its open document even when Files is elsewhere.
        v.click(184, 116)
        v.click(250 + 4 * 12, 210)
        v.pointer(630, 60)
        v.key(F2)
        expect(v, "/Documents", 126, 202)
        expect(v, "notes.txt", 136, 234)
        submit(v, "journal.txt")
        expect(v, "journal.txt", 250, 147)
        expect(v, "*", 593, 147)
        expect(v, "Saved draft", 250, 183)
        expect(v, "More notes", 250, 203, "renamed-dirty")
        assert "File not found" in sh("cat /Documents/notes.txt")
        assert sh("cat /Documents/journal.txt") == "Saved draft\n"

        # Rename returns focus to the previous caret inside the pending second line.
        v.type_text("!")
        expect(v, "More! notes", 250, 203)
        v.key(ord("s"), control=True)
        expect(v, "Saved file.", 17, 457)
        assert sh("cat /Documents/journal.txt") == "Saved draft\nMore! notes\n"
        assert "consistent" in sh("fsck")

    assert extract(disk, "/Documents/journal.txt") == b"Saved draft\nMore! notes"
    with gui(disk) as (v, sh):
        expect(v, "journal.txt", 250, 147)
        expect(v, "Saved draft", 250, 183)
        expect(v, "More! notes", 250, 203, "cold-boot")
        assert "File not found" in sh("cat /Documents/notes.txt")
        assert sh("cat /Documents/blocked.txt") == "occupied\n"
        assert "consistent" in sh("fsck")
    print(f"{label}: Files folder creation, rename collision, dirty text and caret preservation, "
          "save, and cold-boot restore passed.", flush=True)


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
