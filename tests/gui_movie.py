"""Play the seeded MPEG-1 in the guest by opening it in Files over VNC."""
import argparse
from hashlib import sha256
from pathlib import Path
import time

from gui import build_guest, gui, text_at, volume, wait_frame
from gui_xedit import select_entry

FPS = 25
FRAMES = 10 * FPS
WIDTH, HEIGHT, CONTROLS = 320, 240, 36


def exercise(disk, output, label):
    def evidence(name):
        return output / f"{label}-movie-{name}.png" if output else None

    with gui(disk) as (viewer, shell):
        select_entry(viewer, shell, "/", "movies")
        viewer.key(0xff0d)
        select_entry(viewer, shell, "/movies", "demo.mpg")

        x = viewer.width - WIDTH - 1
        y = viewer.height - HEIGHT - CONTROLS - 1

        def state(name):
            return text_at(viewer, name, x + 78, y + HEIGHT + 7, 1)

        def brightness(rx, ry):
            start = 4 * ((y + ry) * viewer.width + x + rx)
            return sum(viewer.pixels[start:start + 3]) // 3

        def frame():
            bits = [brightness(14 + i * 16, 226) for i in range(8)]
            assert all(value < 45 or value > 205 for value in bits), bits
            return sum(1 << i for i, value in enumerate(bits) if value > 205)

        def scene():
            return sha256(bytes(brightness(rx, ry) for ry in range(42, 212, 7)
                                for rx in range(32, 300, 11))).digest()

        def clock_pixels():
            return bytes(brightness(rx, ry) for ry in range(HEIGHT + 7, HEIGHT + 14)
                         for rx in range(138, 186))

        def counters():
            row = y + HEIGHT + 22
            counts = []
            for start in (x + 78, x + 78 + 12 * 6):
                digits = []
                for i in range(4):
                    digits.append(next(c for c in "0123456789"
                                       if text_at(viewer, c, start + i * 6, row, 1)))
                counts.append(int("".join(digits)))
            return tuple(counts)

        viewer.pointer(12, 72)
        started = time.monotonic()
        viewer.click(63, 410)  # Files > Open.
        wait_frame(viewer, lambda: state("Playing") and brightness(20, 20) != 0,
                   evidence("playing"), "decoded movie in the Playing window")
        first = frame()
        assert first <= FPS, first
        first_scene = scene()
        previous = first
        observations = {first}
        long_pause = None
        paused_at = None
        observed_flashes = set()
        deadline = started + 18
        while not state("Ended"):
            assert time.monotonic() < deadline, "Movie did not reach Ended"
            current = frame()
            assert previous <= current < FRAMES, (previous, current)
            previous = current
            observations.add(current)
            if brightness(20, 20) > 205:
                # Raw VNC may capture adjacent scanout rows from consecutive frames.
                assert current % FPS in (0, 1, 2, FPS - 1), current
                observed_flashes.add((current + 1) // FPS)
            if long_pause is None and current >= 60:
                viewer.click(x + 33, y + HEIGHT + 16)
                wait_frame(viewer, lambda: state("Paused"), evidence("paused"), "Paused controls")
                began_pause = time.monotonic()
                paused_at = frame()
                frozen = scene()
                frozen_clock = clock_pixels()
                time.sleep(0.7)
                viewer.capture()
                assert state("Paused") and frame() == paused_at and scene() == frozen
                assert clock_pixels() == frozen_clock
                viewer.key(ord(" "))
                long_pause = time.monotonic() - began_pause
                wait_frame(viewer, lambda: state("Playing"), None, "resumed controls")
                assert paused_at <= frame() <= paused_at + 8
                if evidence("resumed"):
                    viewer.save(evidence("resumed"))
            viewer.capture()

        elapsed = time.monotonic() - started - (long_pause or 0)
        assert paused_at is not None, "Pause was never reached"
        assert frame() == FRAMES - 1 and scene() != first_scene
        assert text_at(viewer, "00:10.00", x + 138, y + HEIGHT + 7, 1)
        shown, dropped = counters()
        assert shown + dropped == FRAMES and dropped <= 10, (shown, dropped)
        assert len(observations) >= 55, len(observations)
        assert 9.5 <= elapsed <= 12, elapsed
        if evidence("ended"):
            viewer.save(evidence("ended"))

        viewer.click(x + 33, y + HEIGHT + 16)
        wait_frame(viewer, lambda: state("Playing") and frame() < FPS,
                   None, "Replay from the start")
        viewer.key(0xff1b)
        wait_frame(viewer, lambda: text_at(viewer, "Opened in Movie Player.", 17, 457, 2),
                   None, "Files returned after closing playback", timeout=5)

        for name in ("bad.mpg", "local.mp4"):
            assert shell(f"write /movies/{name} invalid") == ""
        viewer.click(184, 116)  # Reopen the directory to list the new fixtures.
        select_entry(viewer, shell, "/", "movies")
        viewer.key(0xff0d)
        for name, message in (("bad.mpg", "Cannot decode this MPEG-1 file"),
                              ("local.mp4", "Install with make install-film")):
            select_entry(viewer, shell, "/movies", name)
            viewer.click(63, 410)
            wait_frame(viewer, lambda: state("Error") and text_at(
                viewer, message, x + 78, y + HEIGHT + 22, 1), None, message)
            viewer.key(0xff1b)
            wait_frame(viewer, lambda: text_at(viewer, "Opened in Movie Player.", 17, 457, 2),
                       None, "Files returned after closing the error window")

    print(f"{label}: MPEG-1 320x240, {FRAMES} frames in {elapsed:.2f} s wall time "
          f"excluding pause, {shown} presented, {dropped} dropped, "
          f"{len(observations)} distinct VNC frames and {len(observed_flashes)} flashes observed.",
          flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--screenshots", type=Path)
    parser.add_argument("--factory-only", action="store_true")
    args = parser.parse_args()
    if args.screenshots:
        args.screenshots.mkdir(parents=True, exist_ok=True)
    for label in ("factory",) if args.factory_only else ("factory", "guest-built"):
        with volume() as disk:
            if label == "guest-built":
                build_guest(disk)
            exercise(disk, args.screenshots, label)


if __name__ == "__main__":
    main()
