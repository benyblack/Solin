"""Verify direct Metal window composition, visibility, isolation and fallback."""
import argparse
from contextlib import contextmanager, ExitStack
from hashlib import sha256
import json
from math import isfinite
import os
from pathlib import Path
import signal
import socket
import struct
import subprocess
from tempfile import TemporaryDirectory
import time

from gui import ROOT, build_guest, gui, text_at, volume, wait_frame
from gui_compositor import terminal_position
from gui_launcher import open_application
from gui_movie import CONTROLS, FRAMES, HEIGHT, WIDTH
from gui_triangle import metal_records

MOVIE_X, MOVIE_Y = 319, 203
CONTROLS_Y = MOVIE_Y + HEIGHT
TERMINAL_CLICK = (493, 37)
VIDEO_SAMPLES = ((614, 255), (601, 277), (459, 290), (391, 359), (550, 377))
PUBLISHED = "metal-window-published"
RENDERED = "metal-window-rendered"
COMPOSITED = "metal-window-composited"


@contextmanager
def configuration(**settings):
    previous = {key: os.environ.get(key) for key in settings}
    os.environ.update(settings)
    try:
        yield
    finally:
        for key, value in previous.items():
            if value is None:
                os.environ.pop(key)
            else:
                os.environ[key] = value


def wait_for(predicate, label, timeout=8):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if result := predicate():
            return result
        time.sleep(0.015)
    raise AssertionError(f"Timed out waiting for {label}")


def rgb(viewer, x, y):
    at = (y * viewer.width + x) * 4
    return tuple(viewer.pixels[at:at + 3])


def marker_frame(viewer):
    values = [sum(rgb(viewer, MOVIE_X + 14 + i * 16, MOVIE_Y + 226)) // 3 for i in range(8)]
    if any(45 <= value <= 205 for value in values):
        return None
    return sum(1 << i for i, value in enumerate(values) if value > 205)


def movie_state(viewer, state):
    return text_at(viewer, state, MOVIE_X + 78, CONTROLS_Y + 7, 1)


def movie_counts(viewer):
    def read_at(x):
        return int("".join(next(digit for digit in "0123456789"
                                if text_at(viewer, digit, x + 6 * i, CONTROLS_Y + 22, 1))
                           for i in range(4)))
    return read_at(MOVIE_X + 78), read_at(MOVIE_X + 78 + 12 * 6)


def bgra_digest(viewer, record):
    x, y, width, height = (record[key] for key in ("x", "y", "width", "height"))
    digest = sha256()
    for row in range(y, y + height):
        start = (row * viewer.width + x) * 4
        rgbx = viewer.pixels[start:start + width * 4]
        bgra = bytearray(rgbx)
        bgra[0::4] = rgbx[2::4]
        bgra[2::4] = rgbx[0::4]
        bgra[3::4] = bytes([255]) * width
        digest.update(bgra)
    return digest.hexdigest()


def gpu_time_ms(records):
    for record in records:
        start, end = record["gpu_start_seconds"], record["gpu_end_seconds"]
        assert 0 < start < end and isfinite(end), record
        assert record["device"].startswith("Apple ") and record["registry_class"].startswith("AGXAccelerator")
    return sum((r["gpu_end_seconds"] - r["gpu_start_seconds"]) * 1000 for r in records)


def traffic(records, mode):
    if mode == "cpu":
        assert not records
        return {}
    producer_event = RENDERED if mode == "metal" else "metal-texture-frame"
    produces = [r for r in records if r["event"] == producer_event and r["formats"] in ([3], [3, 5])]
    assert produces
    producer = produces[0]["session"]
    all_producer_draws = [r for r in records if r["session"] == producer and
                          r["event"] in (RENDERED, "metal-texture-frame")]
    desktop = [r for r in records if r["event"] in (COMPOSITED, "metal-texture-frame") and
               r["frame_id"] & (1 << 31)]
    assert desktop and all(r["readback_bytes"] == r["width"] * r["height"] * 4 for r in desktop)
    if mode == "metal":
        assert all(r["event"] == RENDERED and r["readback_bytes"] == 0 for r in all_producer_draws)
        assert any(r["event"] == COMPOSITED for r in desktop)
    else:
        assert all(r["event"] not in (RENDERED, PUBLISHED, COMPOSITED) for r in records)
        assert all(r["width"] == WIDTH and r["height"] == HEIGHT for r in all_producer_draws)
    return {
        "producer_draws": len(all_producer_draws),
        "producer_gpu_ms": round(gpu_time_ms(all_producer_draws), 2),
        "producer_readback_bytes": sum(r["readback_bytes"] for r in all_producer_draws),
        "producer_upload_bytes": max(r["upload_bytes"] for r in all_producer_draws),
        "desktop_gpu_ms": round(gpu_time_ms(desktop), 2),
        "desktop_readback_bytes": sum(r["readback_bytes"] for r in desktop),
        "desktop_upload_bytes": max(r["upload_bytes"] for r in desktop) - desktop[0]["upload_bytes"],
    }


def playback(viewer):
    wait_frame(viewer, lambda: text_at(viewer, "Files and Editor", 8, 75, 1), None, "Editor")
    start = time.monotonic()
    open_application(viewer, "Movie Player")
    wait_frame(viewer, lambda: movie_state(viewer, "Playing") and marker_frame(viewer) is not None,
               None, "first movie picture", timeout=12)
    visible = time.monotonic()
    initial = marker_frame(viewer)
    wait_frame(viewer, lambda: (frame := marker_frame(viewer)) is not None and
               initial + 8 < frame < FRAMES - 8, None, "advancing windowed movie")
    wait_frame(viewer, lambda: movie_state(viewer, "Ended"), None, "movie ending", timeout=20)
    end = time.monotonic()
    assert marker_frame(viewer) == FRAMES - 1
    shown, dropped = movie_counts(viewer)
    assert shown >= 4 * FRAMES // 5 and shown + dropped == FRAMES, (shown, dropped)
    return {"first_picture_ms": round((visible - start) * 1000),
            "playback_ms": round((end - visible) * 1000), "shown": shown, "dropped": dropped}


def overlaps_terminal(viewer, log, output):
    paused = lambda: movie_state(viewer, "Paused")
    previous = next(record for record in reversed(metal_records(log))
                    if record["event"] == PUBLISHED and record["width"] == WIDTH)

    def replay_damage():
        records = metal_records(log)
        replay_surfaces = {r["surface"] for r in records if r["event"] == PUBLISHED and
                           r["session"] == previous["session"] and r["frame_id"] > previous["frame_id"]}
        return next((r for r in records if r["event"] == COMPOSITED and
                     r["y"] + r["height"] > CONTROLS_Y and
                     any(layer["surface"] in replay_surfaces for layer in r["sampled_surfaces"])), None)

    viewer.key(ord(" "))
    first = wait_for(replay_damage, "first replay texture and controls composited")
    assert first["x"] <= MOVIE_X and first["x"] + first["width"] >= MOVIE_X + WIDTH
    assert first["y"] <= MOVIE_Y, first
    wait_frame(viewer, lambda: movie_state(viewer, "Playing") and
               5 < (marker_frame(viewer) or 0) < FRAMES - 8, None, "advancing replayed movie picture")
    viewer.key(ord(" "))
    wait_frame(viewer, paused, None, "paused movie")
    original_frame = marker_frame(viewer)
    assert original_frame is not None and 5 < original_frame < FRAMES - 8, original_frame
    latest = wait_for(lambda: next((record for record in reversed(metal_records(log))
                                   if record["event"] == PUBLISHED and record["width"] == WIDTH), None),
                      "published paused frame")
    unoccluded = rgb(viewer, 614, 255)
    video_samples = [rgb(viewer, x, y) for x, y in VIDEO_SAMPLES]
    exposed = rgb(viewer, 550, 255)
    covered = rgb(viewer, 351, 255)
    viewer.click(*TERMINAL_CLICK)

    wait_frame(viewer, lambda: text_at(viewer, "Terminal", 94, 137, 1) and rgb(viewer, 351, 255) != covered,
               None, "Terminal obscuring the paused picture")
    # Moving Terminal exposes a strip of video that the compositor must redraw.
    # Require the hashed scanout rectangle itself to include that exposed strip.
    viewer.drag((201, 140), (126, 85))

    def verify():
        if not terminal_position(viewer, 10, 75) or rgb(viewer, 351, 255) == covered:
            return False
        return next((r for r in reversed(metal_records(log)) if r["event"] == COMPOSITED and
                     any(layer["surface"] == latest["surface"] for layer in r["sampled_surfaces"]) and
                     r["x"] <= 550 < r["x"] + r["width"] and r["y"] <= 255 < r["y"] + r["height"] and
                     r["sha256"] == bgra_digest(viewer, r)), False)

    wait_frame(viewer, verify, output, "exposed Movie Player texture composited after dragging Terminal")
    assert rgb(viewer, 550, 255) == exposed and rgb(viewer, 614, 255) == unoccluded
    assert latest["readback_bytes"] == 0

    # Kill the actual Metal service while the paused app is blocked on input.
    # Closing Terminal forces a new scanout of the formerly covered video.
    os.kill(latest["service_pid"], signal.SIGTERM)
    viewer.click(494, 86)

    def recovered():
        return paused() and marker_frame(viewer) == original_frame and all(
            abs(a - b) <= 4 for (x, y), sample in zip(VIDEO_SAMPLES, video_samples)
            for a, b in zip(rgb(viewer, x, y), sample))

    try:
        wait_frame(viewer, recovered, None, "paused movie redrawn through CPU after renderer loss")
    except AssertionError as error:
        if output:
            viewer.save(output.with_name(output.stem + "-recovery-failure.png"))
        terminal_visible = terminal_position(viewer, 10, 75)
        observed = [rgb(viewer, x, y) for x, y in VIDEO_SAMPLES]
        raise AssertionError(f"{error}. Expected frame {original_frame} and RGB {video_samples}. "
                             f"Observed frame {marker_frame(viewer)} and RGB {observed}. "
                             f"Paused={paused()}, Terminal visible={terminal_visible}.") from error


def play_mode(disk, mode, label, temporary, output):
    log = (output or temporary) / f"{label}-{mode}.jsonl"
    log.unlink(missing_ok=True)
    with configuration(SOLIN_GPU="off" if mode == "cpu" else "metal",
                       SOLIN_GPU_WINDOWS="off" if mode == "legacy" else "",
                       SOLIN_GPU_LOG=str(log), SOLIN_RESOLUTION="640x480"):
        with gui(disk) as (viewer, _):
            report = playback(viewer)
            report.update(traffic(metal_records(log), mode))
            if mode == "metal":
                # Startup and end controls may require extra draws. During
                # playback the clock shares the published video texture.
                assert report["shown"] <= report["producer_draws"] <= report["shown"] + 3, report
                screenshot = output / f"{label}-metal-movie-behind-terminal.png" if output else None
                overlaps_terminal(viewer, log, screenshot)
    return report


class MetalSession:
    def __init__(self, endpoint, source, role):
        self.socket = socket.create_connection(("127.0.0.1", endpoint["port"]), timeout=8)
        self.stream = self.socket.makefile("rb")
        self.socket.sendall((endpoint["token"] + "\n").encode() + struct.pack("<4sII", b"SGM1", source, role))

    def close(self):
        self.stream.close()
        self.socket.close()

    def request(self, operation, *, size=0, kind=0, x=0, data=b""):
        self.socket.sendall(struct.pack("<4s9I", b"SGX1", operation, 1, len(data), size, size, kind, 0, x, 0)
                            + data)
        header = self.stream.read(20)
        if len(header) != 20:
            raise EOFError("Metal service closed the session")
        magic, frame, length, status, _ = struct.unpack("<4s4I", header)
        assert magic == b"SGR1" and frame == 1
        data = self.stream.read(length)
        assert len(data) == length
        return status, data


def verify_service(temporary):
    renderer = temporary / "renderer"
    endpoint = temporary / "endpoint"
    subprocess.run(["xcrun", "swiftc", "-O", "tools/metal-render.swift", "-o", str(renderer)],
                   cwd=ROOT, check=True)
    with (temporary / "service.log").open("wb") as error:
        service = subprocess.Popen(["python3", "tools/metal-bridge.py", "serve", str(renderer), str(endpoint)],
                                   cwd=ROOT, stderr=error)
        try:
            config = wait_for(lambda: json.loads(endpoint.read_text()) if endpoint.exists() else None,
                              "Metal service endpoint")
            with ExitStack() as stack:
                producer = MetalSession(config, 11, 0)
                other = MetalSession(config, 12, 0)
                compositor = MetalSession(config, 13, 1)
                guest = MetalSession(config, 14, 0)
                for session in (producer, other, compositor, guest):
                    stack.callback(session.close)
                assert compositor.request(6) == (0, b"")
                assert other.request(6) == (1, b"")
                red = b"\0\0\xff\xff" * 16
                blue = b"\xff\0\0\xff" * 16
                for session, pixels in ((producer, red), (other, blue)):
                    assert session.request(1, size=4, kind=1, data=pixels) == (0, b"")
                layer = struct.pack("<6I", 1, 0, 0, 4, 4, 255)

                def publish(session):
                    status, capability = session.request(7, size=4, kind=1, x=37, data=layer)
                    assert status == 0 and len(capability) == 16
                    return capability

                def composite(capability, source=11, window=37):
                    foreign = layer + struct.pack("<II16sII", 4, 4, capability, source, window)
                    return compositor.request(8, size=4, kind=1, data=foreign)

                initial = publish(producer)
                other_frame = publish(other)
                assert composite(initial) == (0, red)
                assert composite(other_frame, source=12) == (0, blue)
                foreign = layer + struct.pack("<II16sII", 4, 4, initial, 11, 37)
                try:
                    guest.request(8, size=4, kind=1, data=foreign)
                except (EOFError, ConnectionResetError):
                    pass
                else:
                    raise AssertionError("A producer without the compositor role sampled a foreign texture")
                assert composite(initial, source=12) == (1, b"")
                assert composite(initial, window=38) == (1, b"")
                for _ in range(5):
                    latest = publish(producer)
                assert composite(initial) == (0, red)  # The compositor's sampled frame stays pinned.
                assert composite(latest) == (0, red)
                assert composite(initial) == (1, b"")
                assert producer.request(9, x=37) == (0, b"")
                assert composite(latest) == (1, b"")
                producer.close()
                other.close()
                wait_for(lambda: composite(other_frame, source=12) == (1, b""),
                         "producer disconnect revoking its textures")
        finally:
            service.terminate()
            service.wait(timeout=10)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", choices=("both", "factory", "guest-built"), default="both")
    parser.add_argument("--output", type=Path)
    options = parser.parse_args()
    if options.output:
        options.output = options.output.resolve()
        options.output.mkdir(parents=True, exist_ok=True)
    if "SOLIN_TEST_IMAGE" not in os.environ:
        subprocess.run(["make", "build"], cwd=ROOT, check=True)
    builds = ("factory", "guest-built") if options.build == "both" else (options.build,)
    with TemporaryDirectory(prefix="solin-gpu-windows-") as directory:
        temporary = Path(directory)
        with configuration(SOLIN_GPU_WINDOWS=""):
            verify_service(temporary)
        for label in builds:
            with volume() as disk:
                if label == "guest-built":
                    build_guest(disk)
                metrics = {}
                for mode in ("cpu", "legacy", "metal"):
                    metrics[mode] = play_mode(disk, mode, label, temporary, options.output)
                    print(f"{label} {mode} {json.dumps(metrics[mode], sort_keys=True)}", flush=True)
                legacy, metal = metrics["legacy"], metrics["metal"]
                assert metal["producer_readback_bytes"] == 0 < legacy["producer_readback_bytes"], metrics
                assert metal["desktop_upload_bytes"] < legacy["desktop_upload_bytes"], metrics


if __name__ == "__main__":
    main()
