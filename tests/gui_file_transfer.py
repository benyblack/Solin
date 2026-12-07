"""Exercise the Files clipboard, conflict choices and pointer drops over VNC."""
import argparse
from hashlib import sha256
from pathlib import Path

from gui import build_guest, gui, text_at, volume, wait_frame
from gui_apps import running, wait_process
from native_tools import extract

PRIMARY = (0, 0)
SECONDARY = (383, 44)
MOVIE = "/movies/demo.mpg"
COPY = "/Documents/demo.mpg"
DUPLICATE = "/Documents/demo (copy).mpg"
JOURNAL = "Friday journal"
NOTES = "Saved in primary editor"
SECONDARY_NOTES = "Saved in second editor"


def exercise(disk, output, label):
    def evidence(name):
        return output / f"{label}-file-transfer-{name}.png" if output else None

    def wait_text(viewer, text, x, y, scale=2, screenshot=None):
        viewer.pointer(980, 35)
        wait_frame(viewer, lambda: text_at(viewer, text, x, y, scale),
                   evidence(screenshot) if screenshot else None, text)

    def title(viewer, origin):
        x, y = origin
        return text_at(viewer, "Files and Editor", x + 8, y + 75, 1)

    def click(viewer, origin, x, y):
        viewer.click(origin[0] + x, origin[1] + y)

    def directory(viewer, origin, path):
        wait_text(viewer, path + " ", origin[0] + 30, origin[1] + 147)

    def select(viewer, shell, origin, directory_name, name):
        directory(viewer, origin, directory_name)
        x, y = origin
        pages = (len(shell(f"ls {directory_name}").splitlines()) + 7) // 8
        for page in range(pages):
            for row in range(8):
                if text_at(viewer, name + " ", x + 55, y + 186 + row * 26, 2):
                    click(viewer, origin, 100, 193 + row * 26)
                    return x + 100, y + 193 + row * 26
            if page + 1 < pages:
                def first_row():
                    left = 4 * ((y + 186) * viewer.width + x + 54)
                    return b"".join(viewer.pixels[left + 4 * i * viewer.width:
                                                  left + 4 * i * viewer.width + 148 * 4]
                                    for i in range(14))

                previous = first_row()
                click(viewer, origin, 192, 410)
                wait_frame(viewer, lambda: first_row() != previous, None, "next directory page")
        raise AssertionError(f"{name} missing from the rendered listing of {directory_name}")

    def browse(viewer, shell, origin, start, folder):
        select(viewer, shell, origin, start, folder)
        viewer.key(0xff0d)
        directory(viewer, origin, f"{start.rstrip('/')}/{folder}")

    def action(viewer, origin, name, menu_y):
        click(viewer, origin, 118, 410)
        wait_text(viewer, name, origin[0] + 25 + (188 - 12 * len(name)) // 2, origin[1] + menu_y + 3)
        click(viewer, origin, 70, menu_y + 12)

    def shortcut(viewer, key):
        viewer.key(ord(key), control=True)

    def raise_secondary(viewer):
        viewer.click(690, SECONDARY[1] + 78)

    def conflict(viewer, screenshot):
        wait_text(viewer, "Destination name exists", SECONDARY[0] + 126,
                  SECONDARY[1] + 232, screenshot=screenshot)

    with gui(disk, resolution="1024x768", power_cut=True) as (v, sh):
        wait_frame(v, lambda: title(v, PRIMARY), None, "first Files window")
        v.click(395, 36)
        v.click(395, 36)
        assert list(running(sh).values()).count("editor") == 1
        assert sh("mkdir /Documents") == ""
        assert sh(f"echo '{JOURNAL}' > /movies/journal.txt") == ""
        assert sh("echo 'Clipboard cut' > /movies/cut.txt") == ""
        assert sh("mkdir /movies/album") == ""
        assert sh("echo 'Album cover' > /movies/album/cover.txt") == ""

        click(v, PRIMARY, 513, 116)
        wait_text(v, "New text file", 126, 179)
        v.type_text("notes.txt")
        v.key(0xff0d)
        wait_text(v, "notes.txt", 250, 147)
        v.type_text(NOTES)
        shortcut(v, "s")
        wait_text(v, "Saved file.", 17, 457)

        browse(v, sh, PRIMARY, "/", "movies")
        action(v, PRIMARY, "New Window", 322)
        wait_process(sh, lambda processes: list(processes.values()).count("editor") == 2)
        wait_frame(v, lambda: title(v, PRIMARY) and title(v, SECONDARY),
                   evidence("two-windows"), "two visible Files windows")
        browse(v, sh, SECONDARY, "/", "Documents")
        directory(v, PRIMARY, "/movies")

        select(v, sh, PRIMARY, "/movies", "demo.mpg")
        action(v, PRIMARY, "Copy", 250)
        raise_secondary(v)
        shortcut(v, "v")
        wait_text(v, "Copied file.", SECONDARY[0] + 17, SECONDARY[1] + 457)
        assert "demo.mpg" in sh("ls /Documents")

        select(v, sh, SECONDARY, "/Documents", "demo.mpg")
        v.key(0xff0d)
        x, y = 342, 241
        wait_frame(v, lambda: text_at(v, "Playing", x + 78, y + 247, 1),
                   evidence("copied-movie-playing"), "Movie Player playing the copied MPEG")
        assert COPY.encode() + b"\0" in extract(disk, "/etc/solin/desktop-session")
        v.key(0xff1b)
        wait_process(sh, lambda procs: "movie" not in procs.values())

        shortcut(v, "v")
        conflict(v, "name-conflict")
        v.key(0xff1b)
        wait_text(v, "Transfer canceled.", SECONDARY[0] + 17, SECONDARY[1] + 457)
        assert "copy" not in sh("ls /Documents")
        shortcut(v, "v")
        conflict(v, None)
        v.key(0xff09)
        v.key(0xff0d)
        wait_text(v, "Copied file.", SECONDARY[0] + 17, SECONDARY[1] + 457)
        assert "demo (copy).mpg" in sh("ls /Documents")

        select(v, sh, PRIMARY, "/movies", "cut.txt")
        shortcut(v, "x")
        assert sh("cat /movies/cut.txt") == "Clipboard cut\n"
        click(v, SECONDARY, 35, 155)
        shortcut(v, "v")
        wait_text(v, "Moved file.", SECONDARY[0] + 17, SECONDARY[1] + 457)
        assert "cut.txt" not in sh("ls /movies")
        assert sh("cat /Documents/cut.txt") == "Clipboard cut\n"

        journal = select(v, sh, PRIMARY, "/movies", "journal.txt")
        v.drag(journal, (SECONDARY[0] + 68, SECONDARY[1] + 154))
        wait_text(v, "Moved file.", SECONDARY[0] + 17, SECONDARY[1] + 457,
                  screenshot="dragged-journal")
        assert "journal.txt" not in sh("ls /movies")
        assert sh("cat /Documents/journal.txt") == JOURNAL + "\n"

        assert sh("echo 'Local journal' > /movies/journal.txt") == ""
        journal = select(v, sh, SECONDARY, "/Documents", "journal.txt")
        v.drag(journal, (68, 154))
        wait_text(v, "Destination name exists", 126, 232, screenshot="reverse-drop-conflict")
        v.click(290, 318)
        wait_text(v, "Transfer canceled.", 17, 457)
        assert sh("cat /movies/journal.txt") == "Local journal\n"
        assert sh("cat /Documents/journal.txt") == JOURNAL + "\n"
        assert sh("rm /movies/journal.txt") == ""
        raise_secondary(v)

        select(v, sh, PRIMARY, "/movies", "album")
        shortcut(v, "c")
        click(v, SECONDARY, 35, 155)
        shortcut(v, "v")
        wait_text(v, "Copied file.", SECONDARY[0] + 17, SECONDARY[1] + 457)
        assert sh("cat /Documents/album/cover.txt") == "Album cover\n"
        assert sh("cat /movies/album/cover.txt") == "Album cover\n"

        click(v, SECONDARY, 513, 116)
        wait_text(v, "New text file", SECONDARY[0] + 126, SECONDARY[1] + 179)
        v.type_text("other.txt")
        v.key(0xff0d)
        wait_text(v, "other.txt", SECONDARY[0] + 250, SECONDARY[1] + 147)
        v.type_text(SECONDARY_NOTES)
        shortcut(v, "s")
        wait_text(v, "Saved file.", SECONDARY[0] + 17, SECONDARY[1] + 457)
        assert "consistent" in sh("fsck")

    original_digest = sha256(extract(disk, MOVIE)).hexdigest()
    assert sha256(extract(disk, COPY)).hexdigest() == original_digest
    assert sha256(extract(disk, DUPLICATE)).hexdigest() == original_digest
    assert extract(disk, "/Documents/journal.txt") == (JOURNAL + "\n").encode()
    assert extract(disk, "/etc/solin/editor-document") == b"/notes.txt"

    with gui(disk, resolution="1024x768", power_cut=True) as (v, sh):
        wait_frame(v, lambda: title(v, PRIMARY) and title(v, SECONDARY),
                   evidence("restored-windows"), "both Files windows restored after power loss")
        directory(v, PRIMARY, "/movies")
        directory(v, SECONDARY, "/Documents")
        wait_text(v, SECONDARY_NOTES, SECONDARY[0] + 250, SECONDARY[1] + 183)
        v.click(40, 78)
        wait_text(v, NOTES, 250, 183)
        assert list(running(sh).values()).count("editor") == 2

    # At the default size both panes can overlap. Switch windows with the
    # keyboard and make the same transfer using only visible controls.
    with gui(disk) as (v, sh):
        assert (v.width, v.height) == (640, 480)
        compact_source, compact_target = (1, 0), (1, 44)
        select(v, sh, compact_source, "/movies", "album")
        shortcut(v, "c")
        v.key(0xff09, alt=True)
        directory(v, compact_target, "/Documents")
        click(v, compact_target, 90, 193)
        shortcut(v, "v")
        wait_text(v, "Destination name exists", 126, 275, screenshot="compact-conflict")
        v.key(0xff09)
        v.key(0xff0d)
        wait_frame(v, lambda: any(text_at(v, "album (copy)", compact_target[0] + 55,
                                          compact_target[1] + 186 + row * 26, 2)
                                  for row in range(8)), None, "copied folder in compact Files")
        assert sh("cat '/Documents/album (copy)/cover.txt'") == "Album cover\n"
    print(f"{label}: independent Files windows copied and played the MPEG, kept both conflict files, "
          "cut and dragged files, copied a folder, and restored their folders across a power cut.",
          flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--screenshots", type=Path)
    parser.add_argument("--image-kind", choices=("factory", "guest-built", "both"), default="both")
    args = parser.parse_args()
    if args.screenshots:
        args.screenshots.mkdir(parents=True, exist_ok=True)
    labels = ("factory", "guest-built") if args.image_kind == "both" else (args.image_kind,)
    for label in labels:
        with volume() as disk:
            if label == "guest-built":
                build_guest(disk)
            exercise(disk, args.screenshots, label)


if __name__ == "__main__":
    main()
