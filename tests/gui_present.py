"""Check numbered frame publication while dragging Terminal through a 1024×768 RFB display."""

import argparse
import json
import os
from pathlib import Path
import re
from statistics import median
import struct
import subprocess
from tempfile import TemporaryDirectory
import time

from gui import ROOT, build_guest, gui, text_at, volume, wait_frame
from gui_triangle import metal_records

WIDTH, HEIGHT, BAND = 650, 448, 32
TERMINAL_X = 85
DRAG_X, DRAG_START = 201, 140
CHECKER_TITLE = "Numbered Checkerboard"
CHECKER_ORIGIN = (342, 241)
RESULT = re.compile(
    r"checker animation period_ms=(\d+) submitted=(\d+) missed=(\d+) "
    r"submit_total_ms=(\d+) submit_max_ms=(\d+)"
)


def pixel(viewer, x, y):
    offset = 4 * (y * viewer.width + x)
    return viewer.pixels[offset:offset + 3]


def animation_cells(viewer):
    x, y = CHECKER_ORIGIN
    cells = []
    for row in range(HEIGHT):
        red, green, blue = pixel(viewer, x + WIDTH - 2, y + row)
        if red != 0xc3 or not 1 <= (frame := (green << 8) | blue) <= 180:
            frame = 0
        # This checker cell is also outside the complete path of Terminal.
        color = pixel(viewer, x + WIDTH - 45, y + row)
        expect = bytes.fromhex("e5b744" if ((WIDTH - 45) // 32 + row // BAND + frame) & 1
                               else "245075")
        cells.append((frame, bool(frame and color == expect)))
    return cells


def terminal_top(viewer, possible):
    for y in possible:
        if any(text_at(viewer, "Terminal", TERMINAL_X + 9 + dx, y + 7 + dy, 1)
               for dx in (0, -1, 1) for dy in (0, -1, 1)):
            return y
    return None


def animate(viewer, shell, command, output, label):
    def evidence(name):
        return output / f"{label}-{name}.png" if output else None

    def save(name):
        path = evidence(name)
        if path:
            viewer.save(path)

    wait_frame(viewer, lambda: text_at(viewer, "Files and Editor", 8, 75, 1),
               evidence("desktop"), "desktop")
    assert (viewer.width, viewer.height) == (1024, 768)
    viewer.click(490, 38)
    wait_frame(viewer, lambda: text_at(viewer, "solin#", 94, 160, 1),
               None, "Terminal")
    shell.send((command + " --animate\n").encode())
    x, y = CHECKER_ORIGIN
    wait_frame(viewer, lambda: text_at(viewer, CHECKER_TITLE, x + 8, y - 15, 1)
               and all(valid for _, valid in animation_cells(viewer)),
               None, CHECKER_TITLE, timeout=20)
    # Raise Terminal over the running checker and keep it grabbed throughout sampling.
    viewer.pointer(DRAG_X, DRAG_START)
    viewer.pointer(DRAG_X, DRAG_START, buttons=1)
    drag_positions = (278, 346, 414, 346)
    possible_top = tuple(set(drag_positions)) + (130,)
    samples, moves = [], []
    first_full = None
    first_torn = None
    last_top = None
    next_move = began = time.perf_counter()
    while time.perf_counter() - began < 4.5:
        now = time.perf_counter()
        if now >= next_move:
            top = drag_positions[len(moves) % len(drag_positions)]
            viewer.socket.sendall(struct.pack(">BBHH", 5, 1, DRAG_X, top + 10))
            moves.append({"terminal_y": top, "sent_ms": round((now - began) * 1000, 3)})
            next_move = now + 0.35
        viewer.capture()
        observed = round((time.perf_counter() - began) * 1000, 3)
        top = terminal_top(viewer, possible_top)
        if top != last_top and top is not None:
            for move in reversed(moves):
                if move["terminal_y"] == top and "rfb_ms" not in move:
                    move["rfb_ms"] = round(observed - move["sent_ms"], 3)
                    break
        last_top = top
        if not samples and top not in drag_positions:
            continue
        cells = animation_cells(viewer)
        ids = sorted({code for code, _ in cells})
        valid = all(matches for _, matches in cells)
        mixed = len(ids) != 1 or not valid
        samples.append({"at_ms": observed, "terminal_y": top,
                        "frame_ids": [cells[row + 24][0] for row in range(0, HEIGHT, BAND)],
                        "all_row_ids": ids, "checker_colors_match": valid, "mixed": mixed})
        if mixed and first_torn is None:
            first_torn = samples[-1]
            save("torn")
        if not mixed and first_full is None:
            first_full = samples[-1]
            save("complete")
    viewer.pointer(DRAG_X, moves[-1]["terminal_y"] + 10)
    report = shell.until(timeout=20)
    result = RESULT.search(report)
    assert result, report
    period, submitted, missed, submit_total, submit_max = map(int, result.groups())
    assert submitted >= 10 and submitted + missed == 180, report
    complete = [sample for sample in samples if not sample["mixed"]]
    distinct = {sample["frame_ids"][0] for sample in complete}
    distinct_tops = {sample["terminal_y"] for sample in samples if sample["terminal_y"] in drag_positions}
    torn = len(samples) - len(complete)
    assert len(distinct) >= 10 and len(distinct_tops) >= 3, (len(distinct), distinct_tops, report)
    observed_times = {}
    for sample in complete:
        observed_times.setdefault(sample["frame_ids"][0], sample["at_ms"])
    first_observations = list(observed_times.values())
    frame_intervals = [b - a for a, b in zip(first_observations, first_observations[1:])]
    drag_latency = [move["rfb_ms"] for move in moves if "rfb_ms" in move]
    assert len(drag_latency) >= 4, moves
    rfb_gaps = max(distinct) - min(distinct) + 1 - len(distinct)
    print(f"{label} · {len(samples)} RFB captures · {len(distinct)} distinct whole frames · "
          f"{torn} mixed captures · {submitted} submissions, {missed} missed {period} ms deadlines · "
          f"{rfb_gaps} IDs unobserved between first and last whole frames · "
          f"RFB complete interval median {median(frame_intervals):.1f} ms · "
          f"drag median {median(drag_latency):.1f} ms", flush=True)
    return {"period_ms": period, "submitted": submitted, "missed": missed,
            "submit_total_ms": submit_total, "submit_max_ms": submit_max,
            "mixed": torn, "distinct_complete": len(distinct), "samples": samples,
            "moves": moves, "unobserved_frame_ids": rfb_gaps,
            "first_mixed": first_torn}


def install_checker(disk, binary):
    image = os.environ.get("SOLIN_TEST_IMAGE", "solin-vm")
    subprocess.run(["docker", "run", "--rm", "--network", "none", "-v", disk + ":/data",
                    "--mount", f"type=bind,source={binary.resolve()},target=/input,readonly",
                    image, "install", "/bin/present-checker", "/input"],
                   cwd=ROOT, check=True, stdout=subprocess.DEVNULL)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", choices=("both", "factory", "guest-built"), default="both")
    parser.add_argument("--mode", choices=("both", "software", "metal"), default="both")
    parser.add_argument("--screenshots", type=Path, help="directory for PNG, timing and Metal evidence")
    parser.add_argument("--baseline-checker", type=Path,
                        help="install this instrumented checker on the selected frozen test image and require tearing")
    args = parser.parse_args()
    if args.baseline_checker and args.build != "factory":
        parser.error("--baseline-checker requires --build factory")
    if args.screenshots:
        args.screenshots.mkdir(parents=True, exist_ok=True)
    builds = ("factory", "guest-built") if args.build == "both" else (args.build,)
    modes = ("software", "metal") if args.mode == "both" else (args.mode,)
    os.environ["SOLIN_RESOLUTION"] = "1024x768"
    if args.build == "guest-built" and "SOLIN_TEST_IMAGE" not in os.environ:
        subprocess.run(["make", "build"], cwd=ROOT, check=True)
    for build in builds:
        for mode in modes:
            with volume() as disk:
                if args.baseline_checker:
                    install_checker(disk, args.baseline_checker)
                if build == "guest-built":
                    build_guest(disk)
                label = f"{'baseline' if args.baseline_checker else build}-{mode}"
                with TemporaryDirectory(prefix="solin-present-") as directory:
                    log = Path(directory) / "metal.jsonl"
                    os.environ["SOLIN_GPU"] = "metal" if mode == "metal" else "off"
                    os.environ["SOLIN_GPU_LOG"] = str(log)
                    with gui(disk) as (viewer, shell):
                        command = "/bin/present-checker" if args.baseline_checker else "/bin/checker"
                        result = animate(viewer, shell, command, args.screenshots, label)
                    records = metal_records(log)
                    composition_ms = [
                        round((record["gpu_end_seconds"] - record["gpu_start_seconds"]) * 1000, 3)
                        for record in records
                        if record.get("event") == "metal-texture-frame"
                        and record.get("gpu_status") == "completed"
                        and record.get("frame_id", 0) & (1 << 31)
                        and record.get("registry_class", "").startswith("AGXAccelerator")
                        and (record["width"], record["height"]) == (WIDTH, HEIGHT)
                        and 0 < record["gpu_start_seconds"] < record["gpu_end_seconds"]
                    ]
                    result["metal_checker_composition_ms"] = composition_ms
                    if args.screenshots:
                        (args.screenshots / f"{label}.json").write_text(json.dumps(result, indent=2) + "\n")
                        if log.exists():
                            (args.screenshots / f"{label}-metal.jsonl").write_bytes(log.read_bytes())
                    if mode == "metal":
                        assert len(composition_ms) >= 10, records[-4:]
                        print(f"{label} · {len(composition_ms)} completed checker-area Metal compositions · "
                              f"GPU median {median(composition_ms):.3f} ms", flush=True)
                    else:
                        assert not records
                    if args.baseline_checker:
                        assert result["mixed"] > 0, "Frozen release produced no mixed frames in this run"
                    else:
                        assert result["mixed"] == 0, result["first_mixed"]
                        ids = [sample["frame_ids"][0] for sample in result["samples"]]
                        assert ids == sorted(ids), "Published frame IDs went backwards in RFB"


if __name__ == "__main__":
    main()
