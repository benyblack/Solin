"""Verify viewport resolution, window composition, resize, and PTY focus through VNC."""

import argparse
from hashlib import sha256
import os
from pathlib import Path
import platform
import re
import shutil
import struct
import subprocess
from tempfile import TemporaryDirectory
import time

from gui import ROOT, build_guest, gui, text_at, volume, wait_frame
from gui_apps import frame_text, wait_process
from gui_launcher import open_application
from gui_triangle import metal_records

EDITOR_TITLE = (8, 75)
EDITOR_SAMPLE = (100, 389)
EDITOR_PAPER = b"\xff\xff\xff"
TERMINAL_FRAME = (85, 130, 498, 301)
TERMINAL_BACKGROUND = bytes.fromhex("141920")


def pixel(viewer, x, y):
    offset = 4 * (y * viewer.width + x)
    return viewer.pixels[offset:offset + 3]


def readback_digest(viewer, x, y, width, height):
    bgra = bytearray(b"\xff" * (width * height * 4))
    for row in range(height):
        source = (viewer.width * (y + row) + x) * 4
        pixels = viewer.pixels[source:source + width * 4]
        start = row * width * 4
        for original, converted in enumerate((2, 1, 0)):
            bgra[start + converted:start + width * 4:4] = pixels[original::4]
    return sha256(bgra).hexdigest()


def match_metal_move(viewer, log, previous, frame):
    x, y, width, height = frame
    digest = readback_digest(viewer, x, y, width, height)
    records = metal_records(log)
    for rendered in records[len(previous):]:
        if (rendered.get("event") == "metal-texture-frame" and rendered["frame_id"] & (1 << 31)
                and (rendered["width"], rendered["height"], rendered["sha256"]) ==
                (width, height, digest)):
            session = rendered["session"]
            device = next(record for record in previous
                          if record.get("session") == session and record["event"] == "metal-device")
            terminal = next(record["texture"] for record in previous
                            if record.get("session") == session and record["event"] == "metal-texture-created"
                            and (record["width"], record["height"]) == (496, 278))
            assert terminal in rendered["textures"], rendered
            assert any(record["event"] == "metal-texture-frame"
                       and record.get("session") == session and terminal in record["textures"]
                       for record in previous)
            assert not any(record["event"] == "metal-texture-created"
                           and record.get("session") == session and record["texture"] == terminal
                           for record in records[len(previous):])
            assert device["registry_class"].startswith("AGXAccelerator"), device
            assert rendered["gpu_status"] == "completed", rendered
            assert 0 < rendered["gpu_start_seconds"] < rendered["gpu_end_seconds"], rendered
            assert rendered["layers"] >= 5, rendered
            return device["device"]
    return None


def terminal_position(viewer, x, y):
    return next(((tx - 9, ty - 7) for tx in range(x + 7, x + 12) for ty in range(y + 5, y + 10)
                 if text_at(viewer, "Terminal", tx, ty, 1)), None)


def htop_selection(viewer, origin):
    lines, colors = frame_text(viewer, origin=origin)
    if not any("htop" in line for line in lines):
        return None
    items = [(int(m[1]), colors[row][m.end(1) - 1]) for row, line in enumerate(lines)
             if (m := re.match(r"^\s*(\d+)\s+\S+\s+", line))]
    papers = [paper for _, paper in items]
    return next(((pid, items[i + 1][0] if i + 1 < len(items) else None)
                 for i, (pid, paper) in enumerate(items)
                 if len(items) >= 3 and papers.count(paper) == 1), None)


def start_htop(viewer):
    viewer.type_text("htop -d 2 -s PID")
    viewer.key(0xff0d)


def check_htop_keys(viewer, shell, origin, wait):
    def selection():
        return htop_selection(viewer, origin)

    wait(lambda: selection() and selection()[1], "htop")
    selected, next_pid = selection()
    viewer.key(0xff54)
    wait(lambda: (current := selection()) is not None and current[0] == next_pid, "htop-down")
    viewer.key(0xff52)
    wait(lambda: (current := selection()) is not None and current[0] == selected, "htop-up")
    viewer.key(ord("q"))
    wait_process(shell, lambda processes: "htop" not in processes.values())
    wait(lambda: any("solin#" in line for line in frame_text(viewer, origin=origin)[0]), "htop-quit")


def live_overlap(viewer, shell, mode, log, wait, label):
    open_application(viewer, "Movie Player")
    movie_x, movie_y = 342, 241
    crop = (movie_x + 120, movie_y + 120, 16, 16)
    area = crop[2] * crop[3]
    term_crop = sha256(b"\x20\x19\x14\xff" * area).hexdigest()
    blank_crop = sha256(b"\x00\x00\x00\xff" * area).hexdigest()

    def movie_crop():
        return readback_digest(viewer, *crop)

    def playing():
        return text_at(viewer, "Playing", movie_x + 78, movie_y + 247, 1)

    wait(lambda: playing() and movie_crop() not in (term_crop, blank_crop), "movie-playing")
    viewer.click(490, 38)
    wait(lambda: text_at(viewer, "solin#", 94, 160, 1) and movie_crop() == term_crop, "movie-covered")

    start, end = (201, 140), (601, 350)
    viewer.pointer(*start)
    viewer.pointer(*start, buttons=1)
    previous = metal_records(log)
    began = time.perf_counter()
    viewer.socket.sendall(struct.pack(">BBHH", 5, 1, *end))
    while True:
        viewer.capture()
        position = terminal_position(viewer, 485, 340)
        if position and movie_crop() not in (term_crop, blank_crop):
            elapsed = (time.perf_counter() - began) * 1000
            break
        assert time.perf_counter() - began < 10, "Dragging Terminal did not expose the movie."
    viewer.pointer(*end)
    exposed = movie_crop()
    wait(lambda: playing() and movie_crop() not in (exposed, term_crop, blank_crop),
         "movie-uncovered-playing")
    mx, my = position
    x, y, width, height = TERMINAL_FRAME
    damage = (mx - x + width, my - y + height)
    gpu_duration = ""
    if mode == "metal":
        records = metal_records(log)
        command = next((frame for frame in records[len(previous):]
                        if frame.get("event") in ("metal-texture-frame", "metal-window-composited")
                        and frame["frame_id"] & (1 << 31)
                        and (frame["width"], frame["height"]) == damage), None)
        assert command and command["gpu_status"] == "completed", records[-4:]
        assert command["device"].startswith("Apple ") and command["layers"] >= 5, command
        gpu_ms = (command["gpu_end_seconds"] - command["gpu_start_seconds"]) * 1000
        assert gpu_ms > 0, command
        gpu_duration = f", completed GPU command {gpu_ms:.3f} ms"
    print(f"{label}: live movie drag damage {damage[0]}×{damage[1]}, "
          f"RFB input to visible VNC update {elapsed:.1f} ms{gpu_duration}.", flush=True)

    origin = (mx + 1, my + 22)
    start_htop(viewer)

    def function_row(at):
        lines, _ = frame_text(viewer, origin=at, rows=32)
        return next((row for row, line in enumerate(lines) if "Quit" in line), -1)

    wait(lambda: htop_selection(viewer, origin) is not None and function_row(origin) >= 0,
         "htop-before-resize")
    old_row = function_row(origin)
    assert playing()
    corner = (mx + 1, my + TERMINAL_FRAME[3] - 2)
    viewer.drag(corner, (corner[0] - 200, corner[1] + 70))
    viewer.pointer(24, 49)
    resized = None

    def larger():
        nonlocal resized
        resized = terminal_position(viewer, mx - 200, my)
        return (resized and function_row((resized[0] + 1, resized[1] + 22)) >= old_row + 5)

    wait(larger, "htop-after-resize")
    origin = (resized[0] + 1, resized[1] + 22)
    print(f"{label}: live htop function bar moved from row {old_row + 1} to "
          f"{function_row(origin) + 1}.", flush=True)
    check_htop_keys(viewer, shell, origin, wait)


def exercise(disk, width, height, mode, log, screenshots, build):
    label = f"{build}-{mode}-{width}x{height}"
    with gui(disk) as (viewer, shell):
        def wait(predicate, step):
            output = screenshots / f"{label}-{step}.png" if screenshots else None
            wait_frame(viewer, predicate, output, step, timeout=30)

        wait(lambda: text_at(viewer, "Files and Editor", *EDITOR_TITLE, 1) and
             text_at(viewer, "Enter to open", 17, 457, 2) and
             pixel(viewer, *EDITOR_SAMPLE) == EDITOR_PAPER, "desktop")
        assert (viewer.width, viewer.height) == (width, height)
        assert text_at(viewer, "Hello from Solin", 31, 28, 3)
        if width == 1024:
            assert pixel(viewer, 1000, 742) == bytes.fromhex("e9eeec")
        viewer.click(490, 38)
        wait(lambda: text_at(viewer, "solin#", 94, 160, 1) and
             pixel(viewer, *EDITOR_SAMPLE) == TERMINAL_BACKGROUND, "terminal-overlap")
        previous = metal_records(log)

        x, y, w, h = TERMINAL_FRAME
        dx, dy = (400, 210) if width == 1024 else (35, 25)
        viewer.drag((201, 140), (201 + dx, 140 + dy))
        position = None

        def moved():
            nonlocal position
            position = terminal_position(viewer, x + dx, y + dy)
            return position is not None and pixel(viewer, *EDITOR_SAMPLE) == EDITOR_PAPER

        wait(moved, "moved-overlap")
        mx, my = position
        if mode == "metal":
            frame = (x, y, mx - x + w, my - y + h)
            renderer = None

            def readback_visible():
                nonlocal renderer
                renderer = match_metal_move(viewer, log, previous, frame)
                return renderer is not None

            # VNC can capture before all scanout bands have arrived.
            wait(readback_visible, "metal-readback")
        else:
            assert not log.exists()
            renderer = "CPU"

        if width == 1024:
            viewer.click(mx + w - 13, my + 10)
            wait_process(shell, lambda processes: "terminal" not in processes.values())
            live_overlap(viewer, shell, mode, log, wait, label)
            assert shell("echo serial") == "serial\n"
            assert "consistent" in shell("fsck")
            print(f"{label}: {renderer} composition, movement, resize, and htop focus passed.", flush=True)
            return

        grow_width, grow_height = 30, 15
        corner = (mx + 1, my + h - 2)
        viewer.drag(corner, (corner[0] - grow_width, corner[1] + grow_height))
        viewer.pointer(24, 49)
        position = None

        def resized():
            nonlocal position
            position = terminal_position(viewer, mx - grow_width, my)
            return position is not None and pixel(viewer, mx + 20, my + h + 5) == TERMINAL_BACKGROUND

        wait(resized, "resized")
        tx, ty = position
        origin = (tx + 1, ty + 22)
        viewer.click(400, 38)
        wait(lambda: pixel(viewer, 2, 69) == bytes.fromhex("17675d"), "editor-focused")
        viewer.click(490, 38)
        wait(lambda: pixel(viewer, tx + 2, ty + 1) == bytes.fromhex("17675d"), "terminal-refocused")

        start_htop(viewer)
        check_htop_keys(viewer, shell, origin, wait)
        assert shell("echo serial") == "serial\n"
        assert "consistent" in shell("fsck")
    print(f"{label}: {renderer} composition, movement, resize, and htop focus passed.", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", choices=("both", "factory", "guest-built"), default="both")
    parser.add_argument("--gpu", choices=("both", "off", "metal"), default="both")
    parser.add_argument("--resolution", choices=("both", "640x480", "1024x768"), default="both")
    parser.add_argument("--screenshots", type=Path)
    args = parser.parse_args()
    if args.gpu == "metal" and (platform.system(), platform.machine()) != ("Darwin", "arm64"):
        parser.error("The Metal acceptance test requires Apple silicon macOS.")
    if args.screenshots:
        args.screenshots.mkdir(parents=True, exist_ok=True)
    modes = ("off", "metal") if args.gpu == "both" else (args.gpu,)
    resolutions = ("640x480", "1024x768") if args.resolution == "both" else (args.resolution,)
    builds = ("factory", "guest-built") if args.build == "both" else (args.build,)
    for build in builds:
        for mode in modes:
            if mode == "metal" and (platform.system(), platform.machine()) != ("Darwin", "arm64"):
                continue
            for resolution in resolutions:
                with volume() as disk, TemporaryDirectory(prefix="solin-compositor-") as directory:
                    subprocess.run(["make", "install-htop", "SOLIN_VOLUME=" + disk], cwd=ROOT, check=True)
                    if build == "guest-built":
                        build_guest(disk)
                    width, height = map(int, resolution.split("x"))
                    log = Path(directory) / f"{mode}-{resolution}-metal.jsonl"
                    os.environ.update(SOLIN_RESOLUTION=resolution, SOLIN_GPU=mode, SOLIN_GPU_LOG=str(log))
                    try:
                        exercise(disk, width, height, mode, log, args.screenshots, build)
                    finally:
                        if args.screenshots and log.exists():
                            shutil.copyfile(log, args.screenshots / f"{build}-{log.name}")


if __name__ == "__main__":
    main()
