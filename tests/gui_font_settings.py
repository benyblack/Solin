"""Change desktop text size and use the Large Files conflict dialog after power loss."""
import argparse
from pathlib import Path

from gui import build_guest, gui, native_text_at, volume, wait_frame

APPLICATIONS = (327, 58)
ESCAPE, RETURN, UP = 0xff1b, 0xff0d, 0xff52
COMPACT = "ui_compact"
TERM = "term_large"
EDITOR = "editor_large"


def pixel(viewer, x, y):
    offset = 4 * (y * viewer.width + x)
    return bytes(viewer.pixels[offset:offset + 3])


def size_row(viewer, large):
    """Find the size controls after the installed Applications and any page links."""
    for row in range(16):
        y = 69 + row * 24
        if large and native_text_at(viewer, "Text size", 230, y + 4, TERM):
            return y
        if not large and native_text_at(viewer, "Text size", 242, y + 5, COMPACT):
            return y
    return None


def size_choices(viewer, large):
    y = size_row(viewer, large)
    if y is None:
        return False
    if large:
        return (native_text_at(viewer, "Applications", 228, 50, TERM)
                and native_text_at(viewer, "Terminal", 456, 29, TERM)
                and native_text_at(viewer, "Compact", 327, y + 4, TERM)
                and native_text_at(viewer, "Large", 428, y + 4, TERM)
                and pixel(viewer, 425, y + 4) == bytes.fromhex("17675d"))
    return (native_text_at(viewer, "Applications", 240, 52, COMPACT)
            and native_text_at(viewer, "Files", 362, 30, COMPACT)
            and native_text_at(viewer, "Terminal", 456, 30, COMPACT)
            and native_text_at(viewer, "Files and Editor", 242, 74, COMPACT)
            and native_text_at(viewer, "Terminal", 242, 98, COMPACT)
            and native_text_at(viewer, "Compact", 321, y + 5, COMPACT)
            and native_text_at(viewer, "Large", 404, y + 5, COMPACT)
            and pixel(viewer, 318, y + 4) == bytes.fromhex("17675d"))


def editor_chrome(viewer, large):
    if large:
        return native_text_at(viewer, "Files and Editor", 8, 71, TERM)
    return native_text_at(viewer, "Files and Editor", 8, 72, COMPACT)


def large_editor(viewer):
    return native_text_at(viewer, "Files", 20, 109, EDITOR)


def late_applications(viewer, evidence):
    wait_frame(viewer, lambda: native_text_at(viewer, "Next >", 460, 361, TERM),
               None, "visible Large next-page control")
    viewer.click(480, 369)
    viewer.pointer(1, 479)
    wait_frame(viewer, lambda: size_choices(viewer, True)
               and native_text_at(viewer, "Scale sample 7", 230, 73, TERM)
               and native_text_at(viewer, "< Previous", 230, 97, TERM),
               evidence("large-settings-page-two"), "last app and visible previous-page and text-size controls")


def select_file(viewer, name):
    def row():
        return next((i for i in range(8) if native_text_at(
            viewer, name, 56, 181 + 26 * i, EDITOR)), None)

    wait_frame(viewer, lambda: row() is not None, None, name + " in Files")
    viewer.click(100, 193 + 26 * row())
    viewer.pointer(1, 479)


def keep_both(viewer, shell, evidence, copy_name="size (copy).txt"):
    viewer.pointer(1, 479)
    select_file(viewer, "movies")
    viewer.key(RETURN)
    select_file(viewer, "size.txt")
    viewer.key(ord("c"), control=True)
    viewer.key(ord("v"), control=True)

    # The window is maximized at 1024x768. Its client origin is (1, 90).
    width = viewer.width - 2
    height = viewer.height - 91
    panel_x = 1 + (width - 422) // 2
    panel_y = 90 + (height - 160) // 2
    keep_x = panel_x + 422 - 17 - 152
    keep_y = panel_y + 160 - 18 - 40
    wait_frame(viewer, lambda: native_text_at(
        viewer, "Destination name exists", panel_x + 17, panel_y + 17, EDITOR)
        and native_text_at(viewer, "Cancel", keep_x - 108, keep_y + 8, EDITOR)
        and native_text_at(viewer, "Keep Both", keep_x + 13, keep_y + 8, EDITOR),
        evidence("keep-both"), "Large conflict heading and both action labels")
    viewer.click(keep_x + 75, keep_y + 20)
    viewer.pointer(1, 479)
    wait_frame(viewer, lambda: native_text_at(
        viewer, "Copied file.", 18, viewer.height - 30, EDITOR),
        evidence("copied"), "Files confirmed the copy")
    assert shell("cat /movies/size.txt") == "Persistent desktop size\n"
    assert shell(f"cat '/movies/{copy_name}'") == "Persistent desktop size\n"
    assert "consistent" in shell("fsck")


def exercise(disk, resolution, output, label):
    def evidence(name):
        return output / f"{label}-{resolution}-{name}.png" if output else None

    with gui(disk, resolution=resolution, power_cut=True) as (v, sh):
        wait_frame(v, lambda: editor_chrome(v, False), None, "Compact window title")
        v.click(*APPLICATIONS)
        v.pointer(1, 479)
        wait_frame(v, lambda: size_choices(v, False) and editor_chrome(v, False)
                   and native_text_at(v, "Files and Editor", 23, 4, COMPACT)
                   and native_text_at(v, "Hello from Solin", 31, 26, "editor_large"),
                   evidence("compact-navigation"), "antialiased Compact menu, task, title and launchers")
        v.key(ESCAPE)
        assert sh("echo 'Persistent desktop size' > /movies/size.txt") == ""
        # A minimized Editor must repaint the preference upon being restored.
        v.click(605, 78)
        wait_frame(v, lambda: not editor_chrome(v, False), None, "minimized Editor")
        v.click(*APPLICATIONS)
        v.pointer(1, 479)
        wait_frame(v, lambda: size_choices(v, False), evidence("compact-settings"),
                   "Compact selected in Applications")
        v.click(402, size_row(v, False) + 10)
        v.pointer(1, 479)
        wait_frame(v, lambda: size_choices(v, True), evidence("large-settings"),
                   "Large selected in Applications")
        assert sh("cat /etc/solin/desktop-text-size") == "large\n"
        if resolution == "640x480":
            for i in range(1, 8):
                entry = f"/etc/solin/apps/size-test-{i}.app"
                assert sh(f"echo 'Scale sample {i}' > {entry}; echo native >> {entry}; "
                          f"echo /bin/checker >> {entry}") == ""
            v.key(ESCAPE)
            v.click(*APPLICATIONS)
            v.pointer(1, 479)
            late_applications(v, evidence)
        v.key(ESCAPE)
        v.click(43, 10)
        v.pointer(1, 479)
        wait_frame(v, lambda: editor_chrome(v, True) and large_editor(v),
                   evidence("large-live"), "Large desktop and restored Editor")

    with gui(disk, resolution=resolution, power_cut=True) as (v, sh):
        assert (v.width, v.height) == tuple(map(int, resolution.split("x")))
        wait_frame(v, lambda: editor_chrome(v, True) and large_editor(v)
                   and native_text_at(v, "Files and Editor", 23, 3, TERM),
                   evidence("large-cold-boot"), "Large desktop and Editor after a cold boot")

        # Maximize even at 640x480 to exercise a consistent client origin.
        v.click(581, 78)
        v.pointer(1, 479)
        wait_frame(v, lambda: native_text_at(v, "Files and Editor", 9, 71, TERM),
                   None, "maximized Editor")
        keep_both(v, sh, evidence)
        if resolution == "640x480":
            # A second Files window must present both actions even on the smaller screen.
            v.key(ord("n"), control=True)
            wait_frame(v, lambda: pixel(v, 176, 3) == bytes.fromhex("17675d"),
                       None, "focused second Files task")
            keep_both(v, sh, lambda name: evidence("second-window-" + name), "size (copy 2).txt")
            v.click(627, 78)
            v.pointer(1, 479)
            wait_frame(v, lambda: pixel(v, 176, 3) != bytes.fromhex("17675d"),
                       None, "first Files task restored")

        # Use the same control with the keyboard while the Editor is open.
        v.click(*APPLICATIONS)
        v.pointer(1, 479)
        v.key(UP)
        v.key(UP)
        v.key(RETURN)
        wait_frame(v, lambda: size_choices(v, False), None, "Compact selected with the keyboard")
        v.key(ESCAPE)
        wait_frame(v, lambda: native_text_at(v, "Files and Editor", 9, 72, COMPACT)
                   and native_text_at(v, "Files", 28, 109, "editor_compact"),
                   None, "live return to Compact")
        assert sh("cat /etc/solin/desktop-text-size") == "compact\n"

    print(f"{label} {resolution}: live size changes, Large cold boot and pointer-driven Keep Both passed.",
          flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--screenshots", type=Path)
    parser.add_argument("--image-kind", choices=("factory", "guest-built", "both"), default="both")
    args = parser.parse_args()
    if args.screenshots:
        args.screenshots.mkdir(parents=True, exist_ok=True)
    images = ("factory", "guest-built") if args.image_kind == "both" else (args.image_kind,)
    for label in images:
        for resolution in ("640x480", "1024x768"):
            with volume() as disk:
                if label == "guest-built":
                    build_guest(disk)
                exercise(disk, resolution, args.screenshots, label)


if __name__ == "__main__":
    main()
