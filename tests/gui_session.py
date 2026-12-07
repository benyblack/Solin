"""Verify workspace restoration after a power cut and a display size change."""
import argparse
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory

from gui import ROOT, build_guest, gui, text_at, volume, wait_frame
from gui_launcher import open_application
from gui_xapps import find_text
from gui_xedit import select_entry
from native_tools import extract
from shell_tools import IMAGE

WIDE, COMPACT = "1024x768", "640x480"
SAVED_TEXT = "workspace saved text"
OLD_OUTPUT = "old-terminal-output"
ACCENT = bytes.fromhex("17675d00")


def disktool(disk, *args, mount=()):
    return subprocess.check_output(["docker", "run", "--rm", "-v", disk + ":/data", *mount,
                                    "--entrypoint", "disktool", IMAGE, *args])


def title_width(viewer, x, y):
    offset = 4 * (y * viewer.width + x)
    width = 0
    while x + width < viewer.width and viewer.pixels[offset:offset + 4] == ACCENT:
        width += 1
        offset += 4
    return width


def focused_title(viewer, title):
    text = find_text(viewer, title)
    if text:
        x, y = text[0] - 9, text[1] - 7
        if title_width(viewer, x, y) > len(title) * 6:
            return x, y
    return None


def exercise(disk, output, label):
    def evidence(name):
        return output / f"{label}-{name}.png" if output else None

    with gui(disk, resolution=WIDE, power_cut=True) as (v, _):
        wait_frame(v, lambda: text_at(v, "Editor", 246, 109, 2), None, "fresh Editor")
        v.click(513, 116)
        wait_frame(v, lambda: text_at(v, "New text file", 126, 179, 2), None, "new file dialog")
        v.type_text("notes.txt")
        v.key(0xff0d)
        wait_frame(v, lambda: text_at(v, "notes.txt", 250, 147, 2), None, "created notes.txt")
        v.type_text(SAVED_TEXT)
        v.key(ord("s"), control=True)
        wait_frame(v, lambda: text_at(v, "Saved file.", 17, 457, 2), None, "saved notes.txt")
        v.type_text(" draft")
        wait_frame(v, lambda: text_at(v, SAVED_TEXT + " draft", 250, 183, 2), None, "unsaved draft")

        v.click(490, 38)
        wait_frame(v, lambda: focused_title(v, "Terminal") == (85, 130) and find_text(v, "solin#"),
                   evidence("initial-terminal"), "initial Terminal")
        v.drag((582, 240), (451, 240))
        v.drag((109, 140), (671, 532))
        v.pointer(920, 35)
        wait_frame(v, lambda: (corner := focused_title(v, "Terminal")) and corner[0] > 640 and corner[1] > 480,
                   evidence("arranged"), "narrow Terminal positioned beside Editor")
        x, y = focused_title(v, "Terminal")
        width = title_width(v, x, y)
        assert 330 < width < 400, width
        v.type_text(f"echo {OLD_OUTPUT}")
        v.key(0xff0d)
        wait_frame(v, lambda: text_at(v, OLD_OUTPUT, x + 9, y + 41, 1),
                   evidence("before-cut"), "old Terminal output")
    assert extract(disk, "/notes.txt") == SAVED_TEXT.encode()

    with gui(disk, resolution=WIDE, power_cut=True) as (v, _):
        wait_frame(v, lambda: (focused_title(v, "Terminal") == (x, y) and
                               title_width(v, x, y) == width and
                               text_at(v, "solin#", x + 9, y + 30, 1) and
                               text_at(v, SAVED_TEXT + " ", 250, 183, 2)),
                   evidence("restored-wide"), "saved Editor and fresh, focused Terminal in their wide layout")
        assert text_at(v, "Files and Editor", 8, 75, 1)
        assert find_text(v, OLD_OUTPUT) is None

    with gui(disk, resolution=COMPACT, power_cut=True) as (v, _):
        top = v.height - 22
        left = v.width - width
        wait_frame(v, lambda: focused_title(v, "Terminal") == (left, top) and
                   text_at(v, "Terminal", left + 9, top + 7, 1) and
                   text_at(v, "Files and Editor", 9, 75, 1) and
                   text_at(v, SAVED_TEXT + " ", 251, 183, 2),
                   evidence("restored-compact"), "both title bars within the 640×480 screen")
        v.drag((left + 30, top + 9), (left + 30, top - 31))
        v.pointer(10, 25)
        wait_frame(v, lambda: (corner := focused_title(v, "Terminal")) and corner[1] < top - 30,
                   None, "clamped Terminal title bar accepts dragging")
        v.click(38, 78)
        v.pointer(10, 25)
        wait_frame(v, lambda: title_width(v, 0, 68) > 400 and text_at(v, "Files and Editor", 9, 75, 1),
                   evidence("compact-editor-focused"),
                   "Editor title bar accepts focus")

    result = subprocess.check_output(["docker", "run", "--rm", "-v", disk + ":/data:ro",
                                      "--entrypoint", "disktool", IMAGE, "check", "/data/solin.img"])
    assert b"Filesystem is consistent" in result, result
    print(f"{label}: saved file, fresh Terminal, window geometry and focus survived power cuts at both sizes.",
          flush=True)


def exercise_registered(disk, output, label):
    def evidence(name):
        return output / f"{label}-{name}.png" if output else None

    subprocess.run(["make", "install-xmessage", "SOLIN_VOLUME=" + disk],
                   cwd=ROOT, check=True, stdout=subprocess.DEVNULL)
    if label == "guest-built":
        build_guest(disk)

    def triangle_task(v):
        # Header labels have a separate baseline from all window titles.
        return next((x for x in range(23, v.width - 55) if text_at(v, "Triangle", x, 8, 1)), None)

    def minimized_triangle(v):
        x = triangle_task(v)
        if x is None:
            return False
        edge = 4 * (2 * v.width + x - 7)
        return v.pixels[edge:edge + 3] == bytes.fromhex("789190") and find_text(v, "Triangle") is None

    with gui(disk, resolution=COMPACT, power_cut=True) as (v, _):
        wait_frame(v, lambda: text_at(v, "Files and Editor", 8, 75, 1), None, "fresh Editor")
        open_application(v, "Triangle")
        wait_frame(v, lambda: focused_title(v, "Triangle"), None, "Triangle window")
        x, y = focused_title(v, "Triangle")
        right = x + title_width(v, x, y)
        v.click(right - 35, y + 10)
        v.pointer(10, 25)
        wait_frame(v, lambda: minimized_triangle(v), None, "Triangle minimized")
        open_application(v, "Xmessage")
        v.pointer(10, 25)
        wait_frame(v, lambda: focused_title(v, "xmessage") and find_text(v, "OK"),
                   evidence("registered-before-cut"), "focused Xmessage with an OK button")
        xmessage = focused_title(v, "xmessage")

    with gui(disk, resolution=COMPACT, power_cut=True) as (v, _):
        wait_frame(v, lambda: focused_title(v, "xmessage") == xmessage and
                   find_text(v, "OK") and minimized_triangle(v),
                   evidence("registered-restored"), "restored Xmessage and minimized Triangle")
        v.click(triangle_task(v) + 32, 10)
        v.pointer(10, 25)
        wait_frame(v, lambda: focused_title(v, "Triangle") == (x, y),
                   evidence("registered-raised"), "restored Triangle window")

    disktool(disk, "rename", "/data/solin.img", "/etc/solin/apps/triangle.app", "/etc/solin/triangle.disabled")
    with TemporaryDirectory() as temporary:
        path = Path(temporary) / "xmessage.app"
        path.write_text("Xmessage\nx11\n/bin/xmessage\n-geometry\n220x160\nChanged greeting\n")
        disktool(disk, "replace-source", "/data/solin.img", "/etc/solin/apps/xmessage.app", "/input",
                 mount=("-v", str(path) + ":/input:ro"))

    with gui(disk, resolution=COMPACT, power_cut=True) as (v, _):
        wait_frame(v, lambda: title_width(v, 0, 68) > 400 and text_at(v, "Files and Editor", 8, 75, 1),
                   evidence("registered-missing"), "Editor when other launch registrations changed")
        assert triangle_task(v) is None and find_text(v, "Triangle") is None
        assert find_text(v, "xmessage") is None and find_text(v, "Changed greeting") is None
    print(f"{label}: registered native and X11 apps restored with minimized state and focus. "
          "Removed and changed registrations were skipped.", flush=True)


def exercise_movies(disk, output, label):
    def evidence(name):
        return output / f"{label}-movie-{name}.png" if output else None

    subprocess.run(["make", "install-film", "SOLIN_VOLUME=" + disk],
                   cwd=ROOT, check=True, stdout=subprocess.DEVNULL)
    if label == "guest-built":
        build_guest(disk)
    mpeg, mp4 = "/movies/evening.mpg", "/movies/local.mp4"
    # Leave only the selected MPEG path on disk so reopening a default cannot pass.
    disktool(disk, "rename", "/data/solin.img", "/movies/demo.mpg", mpeg)
    with TemporaryDirectory() as temporary:
        fixture = Path(temporary) / "local.mp4"
        subprocess.run(["sh", "tools/make-film-fixture.sh", str(fixture), "12"],
                       cwd=ROOT, check=True)
        disktool(disk, "install-file", "/data/solin.img", mp4, "/input",
                 mount=("-v", str(fixture) + ":/input:ro"))

    def playing(v):
        return focused_title(v, "Movie Player") and text_at(v, "Playing", 397, 450, 1)

    def open_movie(v, shell, path):
        select_entry(v, shell, "/movies", Path(path).name)
        v.click(63, 410)
        v.pointer(10, 25)
        wait_frame(v, lambda: playing(v), evidence(Path(path).suffix[1:] + "-opened"),
                   f"playing {path} opened in Files")

    with gui(disk, resolution=COMPACT, power_cut=True) as (v, sh):
        select_entry(v, sh, "/", "movies")
        v.key(0xff0d)
        open_movie(v, sh, mpeg)
    assert mpeg.encode() + b"\0" in extract(disk, "/etc/solin/desktop-session")

    with gui(disk, resolution=COMPACT, power_cut=True) as (v, sh):
        wait_frame(v, lambda: playing(v), evidence("mpg-restored"), "selected MPEG playing after cold boot")
        v.key(0xff1b)
        wait_frame(v, lambda: focused_title(v, "Movie Player") is None, None, "closed restored MPEG")
        # Files restores its own directory as well as reopening the selected movie.
        open_movie(v, sh, mp4)
    assert mp4.encode() + b"\0" in extract(disk, "/etc/solin/desktop-session")

    with gui(disk, resolution=COMPACT, power_cut=True) as (v, _):
        wait_frame(v, lambda: playing(v), evidence("mp4-restored"), "selected MP4 playing after cold boot")

    disktool(disk, "rename", "/data/solin.img", mp4, "/movies/local.removed")
    with gui(disk, resolution=COMPACT, power_cut=True) as (v, _):
        wait_frame(v, lambda: title_width(v, 0, 68) > 400 and text_at(v, "Files and Editor", 8, 75, 1),
                   evidence("missing"), "Editor when selected MP4 is missing")
        assert find_text(v, "Movie Player") is None
    print(f"{label}: Files reopened the selected local MPEG and MP4 across cold boots. "
          "A missing movie was skipped.", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--screenshots", type=Path)
    parser.add_argument("--image-kind", choices=("factory", "guest-built", "both"), default="both")
    parser.add_argument("--registered", action="store_true", help="also test registered native and X11 apps")
    parser.add_argument("--movies", action="store_true", help="also test local movies opened in Files (requires ffmpeg)")
    args = parser.parse_args()
    if args.screenshots:
        args.screenshots.mkdir(parents=True, exist_ok=True)
    labels = ("factory", "guest-built") if args.image_kind == "both" else (args.image_kind,)
    for label in labels:
        with volume() as disk:
            if label == "guest-built":
                build_guest(disk)
            exercise(disk, args.screenshots, label)
        if args.registered:
            with volume() as disk:
                exercise_registered(disk, args.screenshots, label)
        if args.movies:
            with volume() as disk:
                exercise_movies(disk, args.screenshots, label)


if __name__ == "__main__":
    main()
