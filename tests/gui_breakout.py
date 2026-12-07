"""Play native Breakout through VNC on both builds with CPU and Metal presentation."""

import argparse
import os
from pathlib import Path
import platform
import shutil
import signal
import subprocess
from tempfile import TemporaryDirectory
import time

from gui import ROOT, build_guest, gui, text_at, volume, wait_frame
from gui_apps import wait_process
from gui_compositor import pixel, readback_digest
from gui_launcher import ALT, ESCAPE, TAB, open_application
from gui_triangle import metal_records
from gui_xapps import focused_corner

LEFT, RIGHT = 0xff51, 0xff53
WIDTH, HEIGHT = 416, 328
FIELD = bytes.fromhex("172539")
PADDLE = bytes.fromhex("69edc1")
BALL = bytes.fromhex("ffda83")
BRICKS = [bytes.fromhex(color) for color in ("ff8c84", "ffbf6f", "7be6d2", "91b8ff")]


def matching_metal_frame(viewer, log, origin):
    """Match visible board damage to a completed desktop sample of an app surface."""
    x, y = origin
    devices, rendered, published = {}, {}, {}
    records = metal_records(log)
    for frame in records:
        if frame["event"] == "metal-device":
            devices[frame["session"]] = frame
        elif frame["event"] == "metal-window-rendered":
            rendered[frame["surface"]] = frame
        elif (frame["event"] == "metal-window-published"
              and (frame["width"], frame["height"]) == (WIDTH, HEIGHT)):
            published[frame["surface"]] = frame
    for frame in reversed(records):
        if frame["event"] != "metal-window-composited":
            continue
        left, top, width, height = (frame[key] for key in ("x", "y", "width", "height"))
        if not (x <= left < left + width <= x + WIDTH and y <= top < top + height <= y + HEIGHT):
            continue
        sources = [published[sample["surface"]] for sample in frame["sampled_surfaces"]
                   if sample["surface"] in published
                   and (sample["x"], sample["y"], sample["width"], sample["height"])
                   == (x, y, WIDTH, HEIGHT)]
        if not sources or frame["sha256"] != readback_digest(viewer, left, top, width, height):
            continue
        assert all(source["readback_bytes"] == 0 for source in sources), sources
        for source in sources:
            work = rendered[source["surface"]]
            assert work["gpu_status"] == "completed" and work["readback_bytes"] == 0, work
            assert 0 < work["gpu_start_seconds"] < work["gpu_end_seconds"], work
        assert frame["readback_bytes"] == width * height * 4, frame
        assert frame["gpu_status"] == "completed", frame
        assert 0 < frame["gpu_start_seconds"] < frame["gpu_end_seconds"], frame
        device = devices[frame["session"]]
        assert device["device"].startswith("Apple "), device
        assert device["registry_class"].startswith("AGXAccelerator"), device
        assert int(device["registry_id"], 16) > 0, device
        return device, sources[-1]


def exercise(disk, build, mode, log, output):
    label = f"{build}-{mode}"

    def evidence(step):
        return output / f"{label}-breakout-{step}.png" if output else None

    with gui(disk) as (viewer, shell):
        def wait(predicate, step):
            wait_frame(viewer, predicate, evidence(step), step, timeout=20)

        def terminal_focused():
            return focused_corner(viewer) == (85, 130) and text_at(viewer, "Terminal", 94, 137, 1)

        wait(lambda: text_at(viewer, "Files and Editor", 8, 75, 1), "cold-boot-desktop")
        open_application(viewer, "Terminal")
        wait_frame(viewer, terminal_focused, None, "native Terminal opened")
        open_application(viewer, "Breakout", evidence("applications"))
        viewer.pointer(12, 72)

        def breakout_focused():
            corner = focused_corner(viewer)
            return corner and text_at(viewer, "Breakout", corner[0] + 9, corner[1] + 7, 1)

        wait_frame(viewer, breakout_focused, evidence("title"), "focused Breakout title")
        corner = focused_corner(viewer)
        title_x, title_y = corner[0] + 9, corner[1] + 7
        origin = x, y = corner[0] + 1, corner[1] + 22

        def board_pixel(px, py):
            return pixel(viewer, x + px, y + py)

        def score(value):
            return text_at(viewer, f"SCORE {value:03d}", x + 29, y + 14, 2)

        def balls(count):
            return text_at(viewer, f"BALLS {count}", x + 350, y + 18, 1)

        def card(title):
            offset = (WIDTH - (len(title) * 6 - 1) * 2) // 2
            return text_at(viewer, title, x + offset, y + 204, 2)

        def missing_bricks():
            missing = []
            for row, color in enumerate(BRICKS):
                for col in range(8):
                    at = board_pixel(24 + col * 48, 67 + row * 17)
                    if at == FIELD:
                        missing.append((row, col))
                    elif at != color:
                        return None
            return missing

        def paddle():
            for px in range(15, 400):
                if board_pixel(px, 278) == PADDLE:
                    return px
            return -1

        def ball():
            # Check three top-edge pixels of the moving ball. Bricks are all
            # different colors and the only gold text appears on game over.
            pattern = b"".join(BALL + b"\x00" for _ in range(3))
            for py in range(44, 293):
                start = (viewer.width * (y + py) + x + 15) * 4
                end = start + (402 - 15) * 4
                found = viewer.pixels.find(pattern, start, end)
                if found >= 0 and found % 4 == 0:
                    return (found - start) // 4 + 15, py
            return None

        def ready():
            return card("Ready") and score(0) and balls(3) and missing_bricks() == []

        wait(ready, "ready")
        wait_process(shell, lambda processes: "breakout" in processes.values())
        assert (paddle(), ball()) == (179, (204, 268))
        obtained = None
        if mode == "metal":
            def verified_initial_frame():
                nonlocal obtained
                obtained = matching_metal_frame(viewer, log, origin)
                return obtained

            # Repaint after the pointer has left the board. The compositor
            # includes the cursor in its hash if it was over the initial frame.
            viewer.key(ord("r"))
            wait_frame(viewer, verified_initial_frame, None, "first verified Metal board")

        # Release Left while Terminal has focus. A stale held state would
        # move the paddle on return even though this window never saw key-up.
        viewer.key_edge(LEFT, True)
        wait(lambda: 15 <= paddle() < 150, "left-arrow")
        viewer.key(TAB, alt=True)
        wait_frame(viewer, terminal_focused, evidence("terminal-focused"), "Terminal focus")
        viewer.key_edge(LEFT, False)
        viewer.key(TAB, alt=True)
        wait(lambda: focused_corner(viewer) == corner and ready(), "refocused")
        before = paddle()
        assert 15 <= before < 150, before
        time.sleep(0.35)
        viewer.capture()
        assert paddle() == before, "paddle kept moving on focus return"
        # A stale Left state would cancel Right even if the paddle reached
        # the wall before the focus change.
        viewer.key(RIGHT)
        wait(lambda: paddle() > before, "right-arrow")
        viewer.key(ord("r"))
        wait(lambda: ready() and paddle() == 179, "reset-paddle")

        # Freeze the ball in visible flight, then prove a held pause leaves
        # every game pixel unchanged until the player resumes.
        viewer.key(ord(" "))
        wait_frame(viewer, lambda: (pos := ball()) and 220 < pos[1] < 263,
                   None, "ball launched")
        viewer.key(ord("p"))
        wait(lambda: card("Paused") and score(0), "paused")
        still = readback_digest(viewer, x, y, WIDTH, HEIGHT)
        time.sleep(0.30)
        viewer.capture()
        assert readback_digest(viewer, x, y, WIDTH, HEIGHT) == still, "paused game changed"

        # Get the paddle under the predicted first rebound from the blue row.
        viewer.key(ord("p"))
        # Stop on the input side, before VNC has delivered the next frame.
        viewer.key_edge(RIGHT, True)
        time.sleep(0.29)
        viewer.key_edge(RIGHT, False)
        wait(lambda: 246 <= paddle() <= 296, "paddle-tracking")
        wait(lambda: score(10) and missing_bricks() == [(3, 4)], "first-brick")
        if mode == "metal":
            assert matching_metal_frame(viewer, log, origin), "Scored VNC board did not match Metal output"
        wait_frame(viewer, lambda: (pos := ball()) and pos[1] >= 210,
                   None, "ball approached paddle")
        wait(lambda: (pos := ball()) and pos[1] <= 190 and balls(3), "paddle-return")

        # Blur during play also pauses the game. Restart restores the balls,
        # score, bricks, ball position and paddle position from the same window.
        viewer.key(TAB, alt=True)
        wait_frame(viewer, terminal_focused, None, "Terminal focus in play")
        viewer.key(TAB, alt=True)
        wait(lambda: focused_corner(viewer) == corner and card("Paused"), "focus-paused")
        viewer.key(ord("r"))
        wait(lambda: ready() and paddle() == 179 and ball() == (204, 268), "restarted")

        if mode == "metal":
            # The last static board must still come from a newer published
            # surface, after all keyboard-driven updates have been displayed.
            first_device, first_surface = obtained

            def verified_restart():
                match = matching_metal_frame(viewer, log, origin)
                return match and match[1]["frame_id"] > first_surface["frame_id"]

            wait_frame(viewer, verified_restart, None, "verified Metal board after restart")
            renderer = first_device["device"]
        else:
            assert not log.exists()
            renderer = "CPU"

        # With the paddle centered, the deterministic opening misses on
        # return. Confirm spent balls and the real game-over screen.
        for remaining in (2, 1, 0):
            viewer.key(ord(" "))
            wait(lambda: balls(remaining) and card("Ready" if remaining else "Out of balls"),
                 f"remaining-{remaining}")
        viewer.key(ord(" "))
        wait(ready, "new-game")

        if mode == "metal":
            # Kill this VM's Metal bridge while the board waits on input. The
            # new stamp proves the CPU surface was drawn after GPU loss.
            stamp = board_pixel(205, 273)
            os.kill(first_surface["service_pid"], signal.SIGTERM)
            wait(lambda: ready() and paddle() == 179 and ball() == (204, 268)
                 and board_pixel(205, 273) != stamp, "ready-after-metal-loss")
            viewer.key(ord(" "))
            wait_frame(viewer, lambda: (pos := ball()) and 220 < pos[1] < 263,
                       None, "CPU animation after Metal loss")

        viewer.key(ESCAPE)
        wait(lambda: not text_at(viewer, "Breakout", title_x, title_y, 1), "closed")
        wait_process(shell, lambda processes: "breakout" not in processes.values())
        assert "consistent" in shell("fsck")
    recovery = ", CPU recovery after Metal loss" if mode == "metal" else ""
    print(f"{label}: {renderer} showed live Breakout, held-arrow focus switching, a scored brick "
          f"and paddle return, pause, restart, game over{recovery}, and clean shutdown.", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", choices=("both", "factory", "guest-built"), default="both")
    parser.add_argument("--gpu", choices=("both", "off", "metal"), default="both")
    parser.add_argument("--screenshots", type=Path)
    args = parser.parse_args()
    modes = ("off", "metal") if args.gpu == "both" else (args.gpu,)
    if "metal" in modes and (platform.system(), platform.machine()) != ("Darwin", "arm64"):
        parser.error("Use --gpu off on a host without Apple silicon Metal.")
    if args.screenshots:
        args.screenshots.mkdir(parents=True, exist_ok=True)
    if "SOLIN_TEST_IMAGE" not in os.environ:
        subprocess.run(["make", "build"], cwd=ROOT, check=True)
    builds = ("factory", "guest-built") if args.build == "both" else (args.build,)
    for build in builds:
        with volume() as disk, TemporaryDirectory(prefix="solin-breakout-") as directory:
            if build == "guest-built":
                build_guest(disk)
            for mode in modes:
                log = Path(directory) / f"{build}-{mode}-breakout-metal.jsonl"
                os.environ.update(SOLIN_RESOLUTION="640x480", SOLIN_GPU=mode,
                                  SOLIN_GPU_WINDOWS="", SOLIN_GPU_LOG=str(log))
                try:
                    exercise(disk, build, mode, log, args.screenshots)
                finally:
                    if args.screenshots and log.exists():
                        shutil.copyfile(log, args.screenshots / log.name)


if __name__ == "__main__":
    main()
