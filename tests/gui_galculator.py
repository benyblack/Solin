"""Exercise Galculator's first frame, popups, modes and arithmetic over VNC."""
import argparse
import os
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory
import time

from gui import ROOT, gui, text_at, volume, wait_frame
from gui_launcher import open_application
from gui_xapps import focused_corner

def stable_display(viewer, sample, predicate, label, timeout=15, output=None):
    previous, since = None, 0

    def stable():
        nonlocal previous, since
        pixels = sample()
        now = time.monotonic()
        if pixels != previous:
            previous, since = pixels, now
        return pixels is not None and now - since >= 0.1 and predicate(pixels)

    wait_frame(viewer, stable, output, label, timeout)
    return previous


def exercise(disk, screenshot):
    digest = subprocess.check_output(
        ["docker", "run", "--rm", "--entrypoint", "sha256sum", os.getenv("SOLIN_TEST_IMAGE", "solin-vm"),
         "/usr/share/solin/galculator.elf"], text=True).split()[0]
    with gui(disk, resolution="640x480") as (viewer, shell):
        shell.send(b"pkg digest /bin/galculator\n")
        report = shell.until()
        assert digest in report.splitlines(), report
        wait_frame(viewer, lambda: text_at(viewer, "Applications", 240, 55, 1),
                   None, "Solin desktop")
        open_application(viewer, "Galculator")

        def calculator_corner():
            corner = focused_corner(viewer)
            if not corner:
                return None
            x, y = corner
            return corner if text_at(viewer, "galculator", x + 9, y + 7, 1) else None

        def red(dx, dy):
            return viewer.pixels[4 * ((y + dy) * viewer.width + x + dx)]

        def display():
            corner = calculator_corner()
            if not corner:
                return None
            x, y = corner
            # Compare the LCD interior, away from the border and mouse pointer.
            rows = []
            for row in range(y + 60, y + 97):
                start = 4 * (row * viewer.width + x + 17)
                rows.append(bytes(viewer.pixels[start:start + 300 * 4:4]))
            pixels = b"".join(rows)
            if max(pixels) > 240 and min(pixels) < 32:
                # Ignore antialiasing and focus colors when comparing the digits.
                return bytes(value < 128 for value in pixels)
            return None

        def wait_display(predicate, label, timeout=15, output=None, sample=display):
            return stable_display(viewer, sample, predicate, label, timeout, output)

        wait_frame(viewer, calculator_corner, None, "Galculator's first visible frame", timeout=90)
        x, y = focused_corner(viewer)
        # Sample the top and bottom of the stock keypad before another frame arrives.
        assert display() and red(15, 213) > 180 and red(212, 340) > 180 and red(231, 340) < 128, (
            "The first Galculator frame showed an incomplete keypad or LCD"
        )
        zero = wait_display(lambda _: True, "Galculator's LCD and initial zero")

        def tooltip():
            return all(red(dx, 282) < 32 for dx in range(182, 191))

        def menu():
            return all(180 <= red(dx, 72) < 230 for dx in (81, 288))

        outside = (x - 30, y + 100)
        viewer.pointer(*outside)
        wait_frame(viewer, lambda: not tooltip(), None, "calculator without a tooltip")
        dismissals = (
            lambda: viewer.key(0xff1b),              # Escape
            lambda: viewer.click(x + 135, y + 58),  # Basic Mode
            lambda: viewer.click(*outside),
        )
        for dismiss in dismissals:
            viewer.pointer(x + 231, y + 340)  # +
            wait_frame(viewer, tooltip, None, "GTK tooltip beside the plus button")
            assert focused_corner(viewer) == (x, y), "Tooltip stole desktop focus"
            viewer.pointer(*outside)
            wait_frame(viewer, lambda: not tooltip(), None, "tooltip dismissed on pointer leave")
            viewer.click(x + 105, y + 34)  # View
            wait_frame(viewer, menu, None, "GTK View menu after a tooltip")
            dismiss()
            wait_frame(viewer, lambda: not menu(), None, "View menu dismissed")
            assert focused_corner(viewer) == (x, y), "Menu stole desktop focus"

        viewer.pointer(*outside)
        viewer.key(ord("4"))
        four = wait_display(lambda pixels: pixels != zero, "typed digit 4")
        viewer.key(ord("2"))
        reference = wait_display(lambda pixels: pixels not in (zero, four), "typed reference value 42")
        viewer.click(x + 244, y + 136)  # AC
        wait_display(lambda pixels: pixels == zero, "cleared LCD")

        viewer.click(x + 166, y + 262)  # 6
        six = wait_display(lambda pixels: pixels not in (zero, reference), "first operand")
        viewer.click(x + 231, y + 262)  # multiply
        viewer.click(x + 36, y + 222)   # 7
        wait_display(lambda pixels: pixels not in (zero, six, reference), "second operand")
        viewer.click(x + 297, y + 322)  # equals
        viewer.pointer(x - 15, y + 110)
        wait_display(lambda pixels: pixels == reference, "6 × 7 = 42", timeout=30, output=screenshot)

        viewer.click(x + 244, y + 136)
        wait_display(lambda pixels: pixels == zero, "cleared LCD for keyboard calculation")
        viewer.type_text("6*7")
        viewer.key(0xff0d)  # Return
        wait_display(lambda pixels: pixels == reference, "6 × 7 = 42 via keyboard", timeout=30)

        viewer.click(x + 105, y + 34)  # View
        wait_frame(viewer, menu, None, "View menu before changing mode")
        viewer.click(x + 145, y + 85)  # Scientific Mode
        wait_frame(viewer, lambda: calculator_corner() == (0, y) and
                   red_at(viewer, 500, y) == 23 and red_at(viewer, 615, y + 273) > 180,
                   None, "complete Scientific Mode keypad")

        def scientific_lcd():
            digits = b"".join(bytes(value < 128 for value in viewer.pixels[
                4 * (row * viewer.width + 340):4 * (row * viewer.width + 525):4
            ]) for row in range(y + 55, y + 90))
            return digits if any(digits) else None

        viewer.click(609, y + 101)  # AC
        scientific_zero = wait_display(lambda _: True, "scientific LCD and zero", sample=scientific_lcd)
        viewer.click(461, y + 249)  # 3
        expected = wait_display(lambda value: value != scientific_zero, "Scientific Mode digit 3",
                                sample=scientific_lcd)
        viewer.click(609, y + 101)  # AC
        wait_display(lambda value: value == scientific_zero, "cleared scientific LCD", sample=scientific_lcd)
        viewer.click(477, y + 178)  # 9
        wait_display(lambda value: value not in (expected, scientific_zero), "Scientific Mode digit 9",
                     sample=scientific_lcd)
        viewer.click(152, y + 213)  # sqrt
        wait_display(lambda value: value == expected, "square root of 9 is 3", sample=scientific_lcd)

        viewer.drag((220, y + 10), (229, y + 38))
        wait_frame(viewer, lambda: calculator_corner() == (0, y + 28),
                   None, "Scientific Mode stayed inside the right edge")
        viewer.drag((220, y + 38), (211, y + 10))
        wait_frame(viewer, lambda: calculator_corner() == (0, y),
                   None, "Scientific Mode stayed inside the left edge")
        wait_display(lambda value: value == expected, "scientific result survived dragging",
                     sample=scientific_lcd)

        viewer.click(93, y + 34)  # View on the scaled window
        wait_frame(viewer, lambda: any(red_at(viewer, column, y + 58) < 120 for column in range(100, 178)),
                   None, "Scientific Mode View menu")
        viewer.click(128, y + 58)  # Basic Mode
        wait_frame(viewer, lambda: calculator_corner() == (0, y) and
                   red_at(viewer, 500, y) != 23, None, "restored Basic Mode")
        shell.send(b"fsck\n")
        assert "consistent" in shell.until()
        print("Galculator displayed 6 × 7 = 42, then √9 = 3 in Scientific Mode, and returned to Basic Mode.")


def red_at(viewer, x, y):
    return viewer.pixels[4 * (y * viewer.width + x)]


def exercise_dialogs(viewer, shell, x, y):
    def calculator_pid():
        shell.send(b"ps\n")
        report = shell.until()
        assert "BadAlloc" not in report and "Gtk:ERROR" not in report, report
        assert "Could not load a pixbuf" not in report, report
        pids = [int(line.split()[0]) for line in report.splitlines()
                if line.split()[-1:] == ["galculator"]]
        assert pids, report
        return min(pids)

    def calculator():
        return focused_corner(viewer) == (x, y) and text_at(viewer, "galculator", x + 9, y + 7, 1)

    def close_dialog(title, close_offset):
        def shown():
            corner = focused_corner(viewer)
            return corner and text_at(viewer, title, corner[0] + 9, corner[1] + 7, 1)

        wait_frame(viewer, shown, None, title)
        left, top = focused_corner(viewer)
        viewer.click(left + close_offset[0], top + close_offset[1])
        # GTK processes the restored focus after the desktop repaints the title bar.
        stable_display(viewer, calculator, bool, "calculator after closing " + title)

    pid = calculator_pid()
    for _ in range(12):
        viewer.click(x + 234, y + 34)  # Help
        wait_frame(viewer, lambda: 180 <= red_at(viewer, x + 211, y + 63) < 230,
                   None, "Help menu")
        viewer.click(x + 279, y + 59)  # About
        close_dialog("About galculator", (400, 247))
        viewer.key(ord("p"), control=True)
        close_dialog("galculator Preferences", (523, 581))
    assert calculator_pid() == pid

    def lcd():
        return tuple(red_at(viewer, x + col, y + row) < 128
                     for row in range(62, 95) for col in range(555, 590))

    zero = stable_display(viewer, lcd, any, "scientific LCD and zero")
    viewer.click(x + 535, y + 276)  # 3
    three = stable_display(viewer, lcd, lambda value: value != zero, "Scientific Mode digit 3")
    viewer.click(x + 686, y + 111)  # AC
    stable_display(viewer, lcd, lambda value: value == zero, "cleared scientific LCD")
    viewer.click(x + 535, y + 196)  # 9
    stable_display(viewer, lcd, lambda value: value not in (zero, three), "Scientific Mode digit 9")
    viewer.click(x + 171, y + 235)  # sqrt
    stable_display(viewer, lcd, lambda value: value == three, "square root of 9 after closing dialogs")


def exercise_native_size(disk):
    with gui(disk) as (viewer, shell):
        wait_frame(viewer, lambda: text_at(viewer, "Applications", 240, 55, 1),
                   None, "wide desktop")
        assert (viewer.width, viewer.height) == (1024, 768)
        assert "resize=off" in shell.startup
        open_application(viewer, "Galculator")
        viewer.pointer(800, 600)  # Keep the pointer clear of the title text.
        wait_frame(viewer, lambda: text_at(viewer, "galculator", 350, 226, 1),
                   None, "Galculator on the wide desktop")
        viewer.click(446, 253)  # View
        wait_frame(viewer, lambda: 180 <= red_at(viewer, 422, 291) < 230,
                   None, "View menu on the wide desktop")
        viewer.click(486, 304)  # Scientific Mode
        viewer.pointer(800, 600)
        wait_frame(viewer, lambda: text_at(viewer, "galculator", 314, 226, 1) and
                   red_at(viewer, 304, 219) != 23 and red_at(viewer, 1023, 219) == 23,
                   None, "717-pixel keypad and both window borders")
        exercise_dialogs(viewer, shell, 305, 219)
    print("Galculator selected the wide display and opened Scientific Mode at its native size.")
    print("Galculator opened and closed About and Preferences 12 times each, then calculated √9 = 3.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--screenshot", type=Path)
    parser.add_argument("--accel", choices=("tcg", "hvf"), default="tcg")
    args = parser.parse_args()
    if args.screenshot:
        args.screenshot.parent.mkdir(parents=True, exist_ok=True)
    os.environ["SOLIN_ACCEL"] = args.accel
    os.environ.pop("SOLIN_RESOLUTION", None)
    with (TemporaryDirectory(prefix="solin-galculator-") if args.accel == "hvf" else volume()) as disk:
        if args.accel == "hvf":
            with gui(disk) as (viewer, _):
                viewer.capture()
                assert (viewer.width, viewer.height) == (640, 480)
        subprocess.run(["make", "install-galculator", f"SOLIN_VOLUME={disk}"], cwd=ROOT, check=True)
        exercise(disk, args.screenshot)
        if args.accel == "hvf":
            exercise_native_size(disk)
