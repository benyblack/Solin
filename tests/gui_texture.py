"""Check Solin's Metal checkerboard over VNC and time guest frame readbacks."""
import argparse
from hashlib import sha256
import json
from math import isfinite
import os
from pathlib import Path
import platform
import re
from statistics import median
import subprocess
from tempfile import TemporaryDirectory

from gui import ROOT, build_guest, gui, text_at, volume, wait_frame
from gui_apps import wait_process
from gui_launcher import open_application
from gui_triangle import metal_records
from gui_xapps import find_text

SIZES = ((320, 240), (640, 480), (1024, 768))
LIGHT, DARK = bytes((68, 183, 229, 255)), bytes((117, 80, 36, 255))
SAMPLES = 5
BENCH_LINE = re.compile(
    r"checker (native|tcp) (\d+)x(\d+) frame=(\d+) bytes=(\d+) roundtrip_ms=(\d+) gpu_ns=(\d+)"
)


def checker_pixels(width, height):
    rows = []
    for y in range(height):
        vertical = (2 * y + 1) * 4 // height
        rows.append(b"".join(
            DARK if (vertical + (2 * x + 1) * 4 // width) % 2 else LIGHT for x in range(width)
        ))
    return b"".join(rows)


def vnc_pixels(viewer, x, y, width, height):
    assert 0 <= x <= viewer.width - width and 0 <= y <= viewer.height - height
    raster = bytearray(b"\xff" * (width * height * 4))
    for row in range(height):
        start = ((y + row) * viewer.width + x) * 4
        rgbx = viewer.pixels[start:start + width * 4]
        dest = row * width * 4
        for source, target in enumerate((2, 1, 0)):
            raster[dest + target:dest + width * 4:4] = rgbx[source::4]
    return bytes(raster)


def validate_trace(frame, digest):
    assert frame["device"].startswith("Apple "), frame
    assert frame["registry_class"].startswith("AGXAccelerator"), frame
    assert int(frame["registry_id"], 16) > 0, frame
    assert frame["gpu_status"] == "completed" and frame["formats"] == [1], frame
    assert frame["layers"] == frame["uploads"] == 1, frame
    assert 0 < frame["gpu_start_seconds"] < frame["gpu_end_seconds"], frame
    assert isfinite(frame["gpu_end_seconds"]) and frame["sha256"] == digest, frame


def exercise_checker(viewer, shell, log, evidence):
    open_application(viewer, "Checkerboard", evidence("applications"))
    viewer.pointer(12, 72)
    wait_frame(viewer, lambda: find_text(viewer, "Checkerboard"), evidence("window"), "Checkerboard window")
    title_x, title_y = find_text(viewer, "Checkerboard")
    x, y = title_x - 8, title_y + 15
    width, height = SIZES[0]
    expected = checker_pixels(width, height)
    wait_frame(viewer, lambda: vnc_pixels(viewer, x, y, width, height) == expected,
               evidence("checkerboard"), "pixel-exact Metal checkerboard", timeout=30)
    digest = sha256(expected).hexdigest()
    trace = next(record for record in metal_records(log) if record.get("event") == "metal-texture-frame"
                 and record.get("frame_id") == 1 and record.get("sha256") == digest
                 and record.get("layers") == record.get("uploads") == 1)
    validate_trace(trace, digest)

    # Reuse the same uploaded 64×64 texture. First shrink, then draw it at
    # (16, 16) and compare the entire output, including Metal's black clear.
    viewer.key(ord("-"))
    viewer.key(0xff53)  # Right
    viewer.key(0xff54)  # Down
    scaled_width, scaled_height = 288, 216
    scaled = checker_pixels(scaled_width, scaled_height)
    shifted = bytearray(bytes((0, 0, 0, 255)) * width * height)
    for row in range(scaled_height):
        dest = ((row + 16) * width + 16) * 4
        start = row * scaled_width * 4
        shifted[dest:dest + scaled_width * 4] = scaled[start:start + scaled_width * 4]
    wait_frame(viewer, lambda: vnc_pixels(viewer, x, y, width, height) == shifted,
               evidence("moved-and-scaled"), "the moved and scaled checkerboard", timeout=30)
    moved_digest = sha256(shifted).hexdigest()
    moved_trace = next(record for record in metal_records(log) if record.get("event") == "metal-texture-frame"
                       and record.get("session") == trace["session"]
                       and record.get("frame_id") == 4 and record.get("sha256") == moved_digest)
    validate_trace(moved_trace, moved_digest)

    viewer.click(x + width - 11, title_y + 4)
    wait_frame(viewer, lambda: not text_at(viewer, "Checkerboard", title_x, title_y, 1),
               evidence("closed"), "Checkerboard window closed")
    wait_process(shell, lambda processes: "checker" not in processes.values())
    print(f"Checkerboard moved and scaled. VNC matched {trace['device']} Metal readback.", flush=True)


def benchmark(shell, log, transport, label):
    previous_count = len(metal_records(log))
    command = "checker --bench-tcp" if transport == "tcp" else "checker --bench"
    report = shell(command, timeout=360)
    matched = [BENCH_LINE.fullmatch(line) for line in report.splitlines()]
    assert len(matched) == SAMPLES * len(SIZES) and all(matched), report

    frames = [
        record for record in metal_records(log)[previous_count:]
        if record.get("event") == "metal-texture-frame"
        and record.get("frame_id") >= 100 and record.get("layers") == record.get("uploads") == 1
    ]
    first_digest = sha256(checker_pixels(*SIZES[0])).hexdigest()
    session = next(frame["session"] for frame in frames
                   if frame["frame_id"] == 101 and frame["sha256"] == first_digest)
    traces = {frame["frame_id"]: frame for frame in frames if frame["session"] == session}
    results = []
    for width, height in SIZES:
        digest = sha256(checker_pixels(width, height)).hexdigest()
        samples = []
        for match in matched:
            mode, w, h, frame_id, size, milliseconds, gpu_ns = match.groups()
            if (int(w), int(h)) != (width, height):
                continue
            assert mode == transport and int(size) == width * height * 4, match[0]
            assert int(gpu_ns) > 0, match[0]
            trace = traces[int(frame_id)]
            assert (trace["width"], trace["height"], trace["layers"]) == (width, height, 1), trace
            validate_trace(trace, digest)
            traced_ns = int((trace["gpu_end_seconds"] - trace["gpu_start_seconds"]) * 1_000_000_000)
            assert abs(traced_ns - int(gpu_ns)) <= 1, (trace, match[0])
            samples.append({"roundtrip_ms": int(milliseconds), "gpu_ns": int(gpu_ns)})
        assert len(samples) == SAMPLES, (width, height, report)
        elapsed = [sample["roundtrip_ms"] for sample in samples]
        gpu_us = [sample["gpu_ns"] / 1000 for sample in samples]
        print(f"{label} {transport} {width}×{height} {width * height * 4:,} bytes · "
              f"guest {median(elapsed):g} ms median ({min(elapsed)}–{max(elapsed)} ms) · "
              f"GPU {median(gpu_us):.1f} µs median", flush=True)
        results.append({"transport": transport, "width": width, "height": height,
                        "bytes": width * height * 4, "samples": samples})
    return results


def exercise(disk, log, output, label, transports, bench_only):
    def evidence(name):
        return output / f"{label}-texture-{name}.png" if output else None

    with gui(disk) as (viewer, shell):
        wait_frame(viewer, lambda: text_at(viewer, "Files and Editor", 8, 75, 1),
                   None, "cold-boot desktop")
        if not bench_only:
            exercise_checker(viewer, shell, log, evidence)
        results = []
        for transport in transports:
            results.extend(benchmark(shell, log, transport, label))
        assert "consistent" in shell("fsck")
    return results


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", choices=("both", "factory", "guest-built"), default="both")
    parser.add_argument("--transport", choices=("both", "tcp", "native"), default="both")
    parser.add_argument("--bench-only", action="store_true", help="skip the interactive checkerboard")
    parser.add_argument("--screenshots", type=Path, help="directory for VNC PNGs, Metal logs, and samples")
    args = parser.parse_args()
    if platform.system() != "Darwin":
        parser.error("The Metal acceptance test requires macOS and an Apple GPU.")
    if args.screenshots:
        args.screenshots.mkdir(parents=True, exist_ok=True)

    os.environ["SOLIN_GPU"] = "metal"
    builds = ("factory", "guest-built") if args.build == "both" else (args.build,)
    transports = ("tcp", "native") if args.transport == "both" else (args.transport,)
    if args.build == "guest-built":
        subprocess.run(["make", "build"], cwd=ROOT, check=True)
    for label in builds:
        with volume() as disk, TemporaryDirectory(prefix="solin-texture-") as directory:
            if label == "guest-built":
                build_guest(disk)
            log = Path(directory) / "metal.jsonl"
            os.environ["SOLIN_GPU_LOG"] = str(log)
            try:
                results = exercise(disk, log, args.screenshots, label, transports, args.bench_only)
                if args.screenshots:
                    sample_file = args.screenshots / f"{label}-texture-samples.json"
                    sample_file.write_text(json.dumps(results, indent=2) + "\n")
            finally:
                if args.screenshots and log.exists():
                    (args.screenshots / f"{label}-texture-metal.jsonl").write_bytes(log.read_bytes())


if __name__ == "__main__":
    main()
