"""Verify durable folder Trash, collision-safe restore, and confirmed deletion."""
import argparse
from pathlib import Path

from gui import build_guest, gui, text_at, volume, wait_frame
from gui_xedit import select_entry
from native_tools import extract

PARENT = "/work"
FOLDER = f"{PARENT}/archive"
ALTERNATE = f"{PARENT}/archive (restored)"
ORIGINAL = "Notes from the original folder"
RECREATED = "Notes from the recreated folder"
ORPHAN = "/.trash/fffffffffffffff1"


def exercise(disk, output, label):
    def evidence(name):
        return output / f"{label}-trash-{name}.png" if output else None

    def status(v, message, screenshot=None):
        v.pointer(630, 54)
        wait_frame(v, lambda: text_at(v, message, 17, 457, 2),
                   evidence(screenshot) if screenshot else None, message)

    def action(v, name, x, y):
        v.click(119, 410)
        v.pointer(630, 54)
        wait_frame(v, lambda: text_at(v, name, x, y + 3, 2), None, name)
        v.click(115, y + 13)

    def open_trash(v):
        action(v, "Trash", 89, 370)
        wait_frame(v, lambda: text_at(v, "Trash", 30, 147, 2), None, "Trash view")

    def open_work(v, sh):
        wait_frame(v, lambda: text_at(v, "/", 30, 147, 2), None, "Files outside Trash")
        if not text_at(v, PARENT, 30, 147, 2):
            select_entry(v, sh, "/", "work")
            v.key(0xff0d)

    def move_to_trash(v, sh):
        wait_frame(v, lambda: text_at(v, PARENT, 30, 147, 2), None, PARENT)
        # The conflict copy starts with the same word followed by a space.
        original_row = next(row for row in range(8)
                            if text_at(v, "archive  ", 55, 186 + row * 26, 2))
        v.click(100, 193 + original_row * 26)
        action(v, "Move to Trash", 41, 346)
        status(v, "Moved to Trash.")
        result = sh(f"cat {FOLDER}/journal.txt")
        assert result == "Directory not found.\n", result

    def see_archive(v, screenshot=None):
        wait_frame(v, lambda: text_at(v, "archive", 55, 186, 2),
                   evidence(screenshot) if screenshot else None, "archived folder")

    def confirm_dialog(v, screenshot="confirm-empty"):
        v.click(119, 116)
        v.pointer(630, 54)
        wait_frame(v, lambda: text_at(v, "Empty Trash?", 126, 179, 2),
                   evidence(screenshot), "Empty Trash confirmation")

    with gui(disk, power_cut=True) as (v, sh):
        assert sh(f"mkdir {PARENT}") == ""
        assert sh(f"mkdir {FOLDER}") == ""
        assert sh(f"mkdir {FOLDER}/nested") == ""
        assert sh(f"write {FOLDER}/journal.txt {ORIGINAL}") == ""
        assert sh(f"write {FOLDER}/nested/note.txt Nested data") == ""
        open_work(v, sh)
        move_to_trash(v, sh)
        open_trash(v)
        see_archive(v, "before-cut")

    with gui(disk, power_cut=True) as (v, sh):
        wait_frame(v, lambda: text_at(v, "Files", 27, 109, 2), None, "Files after hard cut")
        open_trash(v)
        see_archive(v, "after-cut")
        v.click(62, 410)
        status(v, "Restored to the original location.", "restored")
        assert sh(f"cat {FOLDER}/journal.txt") == ORIGINAL + "\n"
        assert sh(f"cat {FOLDER}/nested/note.txt") == "Nested data\n"

        v.click(185, 116)
        open_work(v, sh)
        move_to_trash(v, sh)
        assert sh(f"mkdir {FOLDER}") == ""
        assert sh(f"mkdir {FOLDER}/nested") == ""
        assert sh(f"write {FOLDER}/journal.txt {RECREATED}") == ""
        assert sh(f"write {FOLDER}/nested/note.txt Recreated nested data") == ""
        open_trash(v)
        see_archive(v)
        v.click(62, 410)
        status(v, "Restored beside the existing item.", "conflict")
        assert sh(f"cat {FOLDER}/journal.txt") == RECREATED + "\n"
        assert sh(f"cat '{ALTERNATE}/journal.txt'") == ORIGINAL + "\n"
        assert sh(f"cat '{ALTERNATE}/nested/note.txt'") == "Nested data\n"

        v.click(185, 116)
        assert sh(f"cd {FOLDER}/nested") == ""
        move_to_trash(v, sh)
        # A power loss before publishing the payload can leave only the origin.
        assert sh(f"write {PARENT}/untouched.txt Original source") == ""
        assert sh(f"mkdir {ORPHAN}") == ""
        assert sh(f"write {ORPHAN}/origin {PARENT}/untouched.txt") == ""
        open_trash(v)
        confirm_dialog(v)
        v.key(0xff0d)
        see_archive(v, "cancel-kept-item")
        confirm_dialog(v)
        v.click(436, 250)
        # Holding the innermost directory in the serial shell interrupts the purge
        # after its durable transition to permanent deletion.
        status(v, "Directory is in use.", "interrupted-purge")
        envelopes = sh("ls /.trash").splitlines()
        assert any("purging/" in sh(f"ls /.trash/{entry.rstrip('/')}").splitlines()
                   for entry in envelopes)

    with gui(disk, power_cut=True) as (v, sh):
        wait_frame(v, lambda: text_at(v, "Files", 27, 109, 2), None, "Files after interrupted purge")
        open_trash(v)
        wait_frame(v, lambda: text_at(v, "No entries", 30, 187, 2), evidence("resume-after-cut"),
                   "partially purged folder unavailable for restore")
        confirm_dialog(v, "confirm-resume")
        v.click(436, 250)
        status(v, "Trash is empty.", "emptied")
        assert sh("ls /.trash") == ""
        assert sh(f"cat {PARENT}/untouched.txt") == "Original source\n"
        assert "Filesystem is consistent" in sh("fsck")

    assert extract(disk, f"{ALTERNATE}/journal.txt") == ORIGINAL.encode()
    with gui(disk) as (v, sh):
        wait_frame(v, lambda: text_at(v, "Files", 27, 109, 2), None, "Files after emptying Trash")
        open_trash(v)
        wait_frame(v, lambda: text_at(v, "No entries", 30, 187, 2), evidence("empty-after-cut"),
                   "persistent empty Trash")
        assert sh(f"cat '{ALTERNATE}/journal.txt'") == ORIGINAL + "\n"
        assert sh("ls /.trash") == ""
    print(f"{label}: Trash survived a hard cut, restored both versions, and resumed an interrupted "
          "confirmed purge with a clean filesystem.", flush=True)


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
