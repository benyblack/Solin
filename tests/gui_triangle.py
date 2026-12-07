"""Verify guest triangle animation over VNC against native Metal frame readback."""
import argparse
from hashlib import sha256
import json
import math
import os
from pathlib import Path
import platform
import shutil
import subprocess
from tempfile import TemporaryDirectory
import time

from gui import ROOT, build_guest, gui, text_at, volume, wait_frame
from gui_apps import wait_process
from gui_launcher import open_application
from gui_xapps import find_text

SIDE, SCALE = 96, 2
WINDOW_WIDTH = 256
SCENE_X, SCENE_Y = 32, 16
CLEAR = bytes((29, 17, 11, 255))


def readback(viewer, x, y):
    """Undo the guest's integer scaling and VNC's RGBX byte order."""
    extent = SIDE * SCALE
    assert 0 <= x <= viewer.width - extent and 0 <= y <= viewer.height - extent
    raster = bytearray()
    for row in range(y, y + extent, SCALE):
        start = (row * viewer.width + x) * 4
        first = viewer.pixels[start:start + extent * 4]
        second = start + viewer.width * 4
        if first != viewer.pixels[second:second + extent * 4]:
            return None
        bgra = bytearray(b"\xff" * (SIDE * 4))
        for source, target in enumerate((2, 1, 0)):
            channel = first[source::8]
            if channel != first[source + 4::8]:
                return None
            bgra[target::4] = channel
        raster.extend(bgra)
    return bytes(raster)


def metal_records(log):
    # The worker may be writing the final line while the VNC client is reading.
    if not log.exists():
        return []
    complete = log.read_bytes().rpartition(b"\n")[0]
    return [json.loads(line) for line in complete.splitlines() if line.startswith(b"{")]


def completed_frames(records):
    if not records:
        return {}
    devices = {
        record["session"]: record for record in records if record["event"] == "metal-device"
    }
    result = {}
    for frame in records:
        if frame["event"] != "metal-frame":
            continue
        device = devices[frame["session"]]
        assert device["device"].startswith("Apple "), device
        assert device["registry_class"].startswith("AGXAccelerator"), device
        assert int(device["registry_id"], 16) > 0, device
        assert frame["gpu_status"] == "completed", frame
        assert all(frame[key] == device[key] for key in ("device", "registry_class", "registry_id")), frame
        assert 0 < frame["gpu_start_seconds"] < frame["gpu_end_seconds"] < math.inf, frame
        result[frame["sha256"]] = frame
    return result


def triangle_angle(raster):
    """Check the filled triangle and return the angle of its red vertex."""
    pixels = [raster[i:i + 4] for i in range(0, len(raster), 4)]
    assert all(pixels[i] == CLEAR for i in (0, SIDE - 1, len(pixels) - SIDE, len(pixels) - 1))
    foreground = [(i % SIDE, i // SIDE, pixel) for i, pixel in enumerate(pixels) if pixel != CLEAR]
    assert 900 <= len(foreground) <= 2900, len(foreground)
    center = (SIDE - 1) / 2
    assert all(40 <= value <= 130 for value in pixels[SIDE // 2 * SIDE + SIDE // 2][:3])
    vertices = []
    for channel in (2, 1, 0):
        x, y, tip = max(foreground, key=lambda point: point[2][channel])
        assert tip[channel] > 220, tip
        assert 22 <= math.hypot(x - center, y - center) <= 44, (x, y)
        vertices.append((x, y))
    assert all(math.dist(a, b) >= 38 for a, b in zip(vertices, vertices[1:] + vertices[:1])), vertices
    return math.atan2(vertices[0][1] - center, vertices[0][0] - center)


def exercise(disk, log, output, label):
    def evidence(step):
        return output / f"{label}-triangle-{step}.png" if output else None

    with gui(disk) as (viewer, shell):
        wait_frame(viewer, lambda: text_at(viewer, "Files and Editor", 8, 75, 1), None,
                   "cold-boot desktop")
        open_application(viewer, "Triangle", evidence("applications"))
        viewer.pointer(12, 72)
        wait_frame(viewer, lambda: find_text(viewer, "Triangle"), evidence("window"), "Triangle window")
        title_x, title_y = find_text(viewer, "Triangle")
        # The title text is (9, 7) from the frame origin. Content starts at (1, 22).
        frame_x, frame_y = title_x - 9, title_y - 7
        scene = (frame_x + 1 + SCENE_X, frame_y + 22 + SCENE_Y)
        wait_process(shell, lambda processes: "triangle" in processes.values())

        angles, matched = [], []
        deadline = time.monotonic() + 15
        while time.monotonic() < deadline:
            viewer.capture()
            raster = readback(viewer, *scene)
            if raster:
                digest = sha256(raster).hexdigest()
                frame = completed_frames(metal_records(log)).get(digest)
                if frame and (not matched or frame["frame_id"] > matched[-1]["frame_id"]):
                    angle = triangle_angle(raster)
                    angles.append(angle)
                    matched.append(frame)
                    if len(matched) == 1 and evidence("first-frame"):
                        viewer.save(evidence("first-frame"))
                    if len(matched) >= 6:
                        # Unwrap successive red-vertex angles across the ±π seam.
                        steps = [math.remainder(b - a, math.tau) for a, b in zip(angles, angles[1:])]
                        turn = sum(steps)
                        if abs(turn) >= math.radians(90):
                            sign = math.copysign(1, turn)
                            assert all(-3 <= sign * math.degrees(step) <= 120 for step in steps), steps
                            break
            time.sleep(0.10)
        else:
            if evidence("failure"):
                viewer.save(evidence("failure"))
            raise AssertionError(f"Matched {len(matched)} Metal frames without observing a 90° turn. "
                                 f"Render log ends with {metal_records(log)[-1:]}")
        if evidence("turned-frame"):
            viewer.save(evidence("turned-frame"))

        viewer.click(frame_x + WINDOW_WIDTH - 10, frame_y + 11)
        wait_frame(viewer, lambda: not text_at(viewer, "Triangle", title_x, title_y, 1),
                   evidence("closed"), "Triangle window closed")
        wait_process(shell, lambda processes: "triangle" not in processes.values())
        assert "consistent" in shell("fsck")

    device = matched[0]
    print(f"{label}: VNC matched {len(matched)} frames from {device['device']} "
          f"({device['registry_class']}, {device['registry_id']}), IDs "
          f"{matched[0]['frame_id']}–{matched[-1]['frame_id']}, red vertex turned "
          f"{abs(math.degrees(turn)):.0f}° and the guest window closed.", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", choices=("both", "factory", "guest-built"), default="both")
    parser.add_argument("--screenshots", type=Path, help="directory for VNC PNGs and Metal logs")
    args = parser.parse_args()
    if platform.system() != "Darwin":
        parser.error("The Metal acceptance test requires macOS and an Apple GPU.")
    if args.screenshots:
        args.screenshots.mkdir(parents=True, exist_ok=True)

    os.environ["SOLIN_GPU"] = "metal"
    builds = ("factory", "guest-built") if args.build == "both" else (args.build,)
    if args.build == "guest-built":
        subprocess.run(["make", "build"], cwd=ROOT, check=True)
    for label in builds:
        with volume() as disk, TemporaryDirectory(prefix="solin-triangle-") as temporary:
            if label == "guest-built":
                build_guest(disk)
            log = Path(temporary) / "metal.jsonl"
            os.environ["SOLIN_GPU_LOG"] = str(log)
            try:
                exercise(disk, log, args.screenshots, label)
            finally:
                if args.screenshots and log.exists():
                    shutil.copyfile(log, args.screenshots / f"{label}-triangle-metal.jsonl")


if __name__ == "__main__":
    main()
