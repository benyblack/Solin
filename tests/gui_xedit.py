"""Open a selected file in stock xedit, save over VNC, and reopen after poweroff."""
import argparse
from hashlib import sha256
from pathlib import Path
import subprocess

from gui import ROOT, build_guest, gui, text_at, volume, wait_frame
from gui_apps import wait_process
from gui_xapps import find_text
from native_tools import extract

XEDIT = "01e753a6594386dd13f0ff0ba94e160a642271efcc1b9ad4e5f7afac42706967"
FILE = "/etc/edit me.txt"
INITIAL = "Original note"
EDITED = "Original note from xedit"


def select_entry(v, sh, directory, name):
    """Find an entry in the File browser and select the rendered row."""
    v.pointer(630, 54)
    wait_frame(v, lambda: text_at(v, directory, 30, 147, 2), None, directory)
    pages = (len(sh(f"ls {directory}").splitlines()) + 7) // 8
    for page in range(pages):
        for row in range(8):
            if text_at(v, name + " ", 55, 186 + row * 26, 2):
                v.click(100, 193 + row * 26)
                return
        if page + 1 < pages:
            def first_row():
                start = (186 * v.width + 54) * 4
                return b"".join(v.pixels[start + y * v.width * 4:
                                         start + y * v.width * 4 + 148 * 4] for y in range(14))

            previous = first_row()
            v.click(192, 410)
            wait_frame(v, lambda: first_row() != previous, None, "next directory page")
    raise AssertionError(f"{name} absent from the rendered listing of {directory}")


def exercise(disk, output, label):
    def evidence(name):
        return output / f"{label}-xedit-{name}.png" if output else None

    def select_file(v, sh):
        select_entry(v, sh, "/", "etc")
        v.key(0xff0d)
        select_entry(v, sh, "/etc", Path(FILE).name)

    def open_with(v, sh):
        v.click(125, 116)
        wait_frame(v, lambda: text_at(v, "Open With", 126, 179, 2) and
                   text_at(v, Path(FILE).name, 126, 202, 2), evidence("open-with"),
                   "Open With for the selected file")
        v.key(0xff09)
        v.key(0xff0d)
        wait_process(sh, lambda procs: "xedit" in procs.values())

    assert sha256(extract(disk, "/bin/xedit")).hexdigest() == XEDIT
    with gui(disk) as (v, sh):
        assert sh(f"echo '{INITIAL}' > '{FILE}'") == ""
        select_file(v, sh)
        open_with(v, sh)
        # Xaw paints the insertion cursor over the first character on open.
        original_after_caret = INITIAL[2:]
        wait_frame(v, lambda: find_text(v, original_after_caret) and find_text(v, "Save"),
                   evidence("opened"), "selected file in xedit")
        x, y = find_text(v, original_after_caret)
        v.click(x + 4, y + 3)
        v.key(ord("e"), control=True)
        v.type_text(" from xedit")
        v.pointer(630, 54)
        wait_frame(v, lambda: find_text(v, EDITED) and find_text(v, "Save"),
                   evidence("edited"), "edited text in xedit")
        x, y = find_text(v, "Save")
        v.click(x + 4, y + 3)
        v.pointer(630, 54)
        wait_frame(v, lambda: find_text(v, "Saved file"), evidence("saved"), "xedit save confirmation")
        assert sh(f"cat '{FILE}'") == EDITED + "\n"
        x, y = find_text(v, "Quit")
        v.click(x + 4, y + 3)
        wait_process(sh, lambda procs: "xedit" not in procs.values())
        assert "consistent" in sh("fsck")

    assert extract(disk, FILE) == (EDITED + "\n").encode()
    with gui(disk) as (v, sh):
        assert sh(f"cat '{FILE}'") == EDITED + "\n"
        select_file(v, sh)
        v.key(0xff0d)
        wait_frame(v, lambda: text_at(v, Path(FILE).name, 250, 147, 2) and
                   text_at(v, EDITED, 250, 183, 2), evidence("native-reopened"),
                   "edited text in the native Editor after cold boot")
        open_with(v, sh)
        wait_frame(v, lambda: find_text(v, EDITED[2:]) and find_text(v, "Save"),
                   evidence("reopened"), "edited text after cold boot")
        assert "consistent" in sh("fsck")
    assert extract(disk, FILE) == (EDITED + "\n").encode()
    print(f"{label}: Files opened {FILE} in stock xedit, which edited, saved and reopened it after poweroff.",
          flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--screenshots", type=Path)
    args = parser.parse_args()
    if args.screenshots:
        args.screenshots.mkdir(parents=True, exist_ok=True)
    for label in ("factory", "guest-built"):
        with volume() as disk:
            subprocess.run(["make", "install-xedit", "SOLIN_VOLUME=" + disk], cwd=ROOT, check=True)
            if label == "guest-built":
                build_guest(disk)
            exercise(disk, args.screenshots, label)


if __name__ == "__main__":
    main()
