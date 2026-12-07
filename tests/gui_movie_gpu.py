"""Compare CPU and Metal MPEG playback, then verify fullscreen audio and position."""
import argparse
import math
import os
from pathlib import Path
import platform
import re
import shutil
import subprocess
from tempfile import TemporaryDirectory
import time

from playwright.sync_api import sync_playwright

from gui import ROOT, build_guest, gui, text_at, volume, wait_frame
from gui_apps import wait_process
from gui_launcher import open_application
from gui_movie import CONTROLS, FRAMES, HEIGHT, WIDTH
from gui_movie_audio import AUDIO_PROBE, click_canvas, output_time
from gui_triangle import metal_records

X, Y = 319, 203
ESC = 0xff1b

AUDIO_CONTINUITY = AUDIO_PROBE + r"""
    probe.resets = 0;
    probe.cuePackets = [];
    probe.audioSubscribed = false;
    function sampleClock() {
        readAudioClock();
        requestAnimationFrame(sampleClock);
    }
    requestAnimationFrame(sampleClock);
    const handler = Object.getOwnPropertyDescriptor(WebSocket.prototype, "onmessage");
    Object.defineProperty(WebSocket.prototype, "onmessage", {
        ...handler,
        set(callback) {
            if (new URL(this.url).pathname !== "/audio" || typeof callback !== "function") {
                handler.set.call(this, callback);
                return;
            }
            this.addEventListener("open", () => { probe.audioSubscribed = true; });
            let held;
            handler.set.call(this, event => {
                if (!event.data.byteLength) {
                    ++probe.resets;
                } else if (event.data.byteLength > 16) {
                    const packet = new DataView(event.data);
                    const presentation = Number(packet.getBigUint64(8, true));
                    const previous = probe.cuePackets.at(-1)?.[0] ?? -1000;
                    if (presentation - previous > 200) {
                        for (let offset = 16; offset < packet.byteLength; offset += 4) {
                            if (Math.abs(packet.getInt16(offset, true)) > 4260 &&
                                Math.abs(packet.getInt16(offset + 2, true)) > 4260) {
                                const submitted = Number(packet.getBigUint64(0, true));
                                probe.cuePackets.push([presentation, performance.now(), submitted]);
                                // Exercise the delivery stall observed during fullscreen readback.
                                // Hold the fourth cue and every subsequent packet for 300 ms.
                                if (probe.cuePackets.length === 4) {
                                    held = [];
                                    setTimeout(() => {
                                        const burst = held;
                                        held = null;
                                        burst.forEach(message => callback.call(this, message));
                                        probe.stallDelivered = true;
                                    }, 300);
                                }
                                break;
                            }
                        }
                    }
                }
                if (held) held.push(event);
                else callback.call(this, event);
            });
        }
    });
})();
"""


def rgb(viewer, x, y):
    start = (y * viewer.width + x) * 4
    return tuple(viewer.pixels[start:start + 3])


def frame_number(viewer, fullscreen=False):
    return marker_frame(viewer, 0, 452, 2) if fullscreen else marker_frame(viewer, X, Y + 226, 1)


def marker_frame(viewer, x, y, scale):
    values = [sum(rgb(viewer, x + round((14 + i * 16) * scale), y)) // 3
              for i in range(8)]
    if any(45 <= value <= 205 for value in values):
        return None
    return sum(1 << i for i, value in enumerate(values) if value > 205)


def state(viewer, name):
    return text_at(viewer, name, X + 78, Y + HEIGHT + 7, 1)


def counts(viewer):
    def read_at(x):
        return int("".join(next(digit for digit in "0123456789" if text_at(
            viewer, digit, x + 6 * i, Y + HEIGHT + 22, 1)) for i in range(4)))
    return read_at(X + 78), read_at(X + 78 + 12 * 6)


def cpu_milliseconds(shell, pid):
    line = shell(f"busybox cat /proc/{pid}/stat").strip()
    name, separator, fields = line.partition(") ")
    assert separator and name == f"{pid} (movie", line
    values = fields.split()
    # /proc stat reports utime and stime in USER_HZ (100 Hz in Solin).
    return 10 * (int(values[11]) + int(values[12]))


def checked_frames(log, width, height, format_id=3, window=False):
    event = "metal-window-rendered" if window else "metal-texture-frame"
    formats = [3, 5] if window else [format_id]
    frames = [record for record in metal_records(log) if record.get("event") == event
              and record.get("width") == width and record.get("height") == height
              and record.get("formats") == formats]
    for frame in frames:
        assert frame["device"].startswith("Apple ") and frame["registry_class"].startswith("AGXAccelerator"), frame
        assert frame["gpu_status"] == "completed", frame
        assert 0 < frame["gpu_start_seconds"] < frame["gpu_end_seconds"] < math.inf, frame
        if window:
            assert frame["readback_bytes"] == 0, frame
    return frames


def benchmark(viewer, shell, screenshot):
    wait_frame(viewer, lambda: text_at(viewer, "Files and Editor", 8, 75, 1), None,
               "cold-boot desktop")
    started = time.monotonic()
    open_application(viewer, "Movie Player")
    processes = wait_process(shell, lambda procs: "movie" in procs.values())
    pid = next(pid for pid, name in processes.items() if name == "movie")
    wait_frame(viewer, lambda: state(viewer, "Ended"), screenshot, "movie ending", timeout=25)
    elapsed = time.monotonic() - started
    cpu_ms = cpu_milliseconds(shell, pid)
    assert frame_number(viewer) == FRAMES - 1
    shown, dropped = counts(viewer)
    assert shown + dropped == FRAMES and dropped <= 10, (shown, dropped)
    colors = [rgb(viewer, X + x, Y + y) for y in range(15, 225, 7) for x in range(14, 310, 9)]
    viewer.key(ESC)
    wait_process(shell, lambda procs: "movie" not in procs.values())
    return cpu_ms, shown, dropped, elapsed, colors


def fullscreen(viewer, shell, browser, screenshot, restored_screenshot):
    url = re.search(r"Solin desktop: (http://[^\s]+)", shell.startup)[1]
    page = browser.new_page(viewport={"width": 900, "height": 700})
    try:
        page.add_init_script(AUDIO_CONTINUITY)
        page.goto(url)
        page.wait_for_function("""() => {
            const canvas = document.querySelector("#noVNC_container canvas");
            if (canvas?.width !== 640 || canvas.height !== 480) return false;
            const pixel = canvas.getContext("2d").getImageData(150, 70, 1, 1).data;
            return pixel[0] === 23 && pixel[1] === 103 && pixel[2] === 93;
        }""")
        click_canvas(page, 150, 70)
        page.wait_for_function("movieProbe.error || (movieProbe.ready && "
                               "movieProbe.audioSubscribed && movieProbe.times.length >= 5)")
        assert page.evaluate("movieProbe.ready"), page.evaluate("movieProbe.error")
        open_application(viewer, "Movie Player")

        def at_frame(low, high, full=False):
            frame = frame_number(viewer, full)
            if frame is None or not low <= frame <= high:
                return False
            return not state(viewer, "Playing") if full else state(viewer, "Playing")

        wait_frame(viewer, lambda: at_frame(47, 74), None, "windowed playback past two seconds")
        before = frame_number(viewer)
        reset_count = page.evaluate("movieProbe.resets")
        viewer.key(ord("f"))
        wait_frame(viewer, lambda: at_frame(before, before + 25, True), screenshot,
                   "fullscreen movie frame")
        entered = frame_number(viewer, True)
        wait_frame(viewer, lambda: at_frame(117, 153, True), None, "fullscreen playback past four seconds")
        closing_frame = frame_number(viewer, True)
        viewer.key(ESC)
        wait_frame(viewer, lambda: at_frame(closing_frame, closing_frame + 25), restored_screenshot,
                   "movie restored at the current position")
        restored = frame_number(viewer)
        wait_frame(viewer, lambda: state(viewer, "Ended"), None, "replayed movie ending")
        page.wait_for_timeout(300)  # Let the browser settle the last scheduled PCM.
        results = page.evaluate("movieProbe")
        assert results.get("stallDelivered"), "The fullscreen PCM delivery stall was not exercised"
        assert results["resets"] == reset_count, (reset_count, results["resets"])
        intervals = [b - a for a, b in zip(results["clicks"], results["clicks"][1:])]
        outputs = [round(output_time(results, cue), 1) for cue in results["clicks"]]
        assert len(intervals) == 9 and all(0.90 <= interval <= 1.10 for interval in intervals), (
            outputs, results["cuePackets"], entered, closing_frame, restored)
        viewer.key(ESC)
        wait_process(shell, lambda procs: "movie" not in procs.values())
        print(f"Fullscreen entered at frame {entered}, Escape restored at {restored}, "
              f"10 rendered clicks with {min(intervals):.3f}–{max(intervals):.3f} s spacing "
              "across a 300 ms PCM delivery stall.", flush=True)
    finally:
        page.close()


def exercise(disk, browser, label, directory):
    log = directory / f"{label}-movie-metal.jsonl"
    log.unlink(missing_ok=True)
    samples = {}
    for mode in ("off", "metal"):
        os.environ["SOLIN_GPU"] = mode
        os.environ["SOLIN_GPU_LOG"] = str(log)
        with gui(disk) as (viewer, shell):
            shot = directory / f"{label}-movie-{mode}.png"
            cpu, shown, dropped, elapsed, colors = benchmark(viewer, shell, shot)
            samples[mode] = (cpu, dropped, colors)
            print(f"{label} {mode}: {cpu} ms guest CPU, {shown} shown, {dropped} dropped, "
                  f"{elapsed:.2f} s wall time.", flush=True)
            if mode == "metal":
                direct = os.environ.get("SOLIN_GPU_WINDOWS", "on") != "off"
                window_frames = checked_frames(log, WIDTH, HEIGHT + CONTROLS if direct else HEIGHT,
                                              window=direct)
                assert len(window_frames) >= shown, (len(window_frames), shown)
                fullscreen(viewer, shell, browser, directory / f"{label}-movie-fullscreen.png",
                           directory / f"{label}-movie-restored.png")
                full_frames = checked_frames(log, 640, 480)
                assert len(full_frames) >= 30, len(full_frames)
                gpu_ms = sum(r["gpu_end_seconds"] - r["gpu_start_seconds"] for r in window_frames) * 1000
                print(f"{label}: native {window_frames[0]['device']} completed {len(window_frames)} "
                      f"window draws in {gpu_ms:.2f} ms total GPU time and {len(full_frames)} fullscreen draws.",
                      flush=True)
    worst_difference = max(abs(a - b) for cpu, metal in zip(samples["off"][2], samples["metal"][2])
                           for a, b in zip(cpu, metal))
    assert worst_difference <= 4, worst_difference


def film_fixture(path):
    # Keep the demo's frame counter in a 16:9 crop. The source cue at y=226
    # moves to y=166 and fits inside the crop without any filter resampling.
    subprocess.run(["ffmpeg", "-v", "error", "-y", "-i", str(ROOT / "rootfs/movies/demo.mpg"),
                    "-vf", "crop=320:180:0:60", "-c:v", "libx264", "-preset", "ultrafast",
                    "-crf", "12", "-c:a", "aac", "-movflags", "+faststart", str(path)], check=True)


def widescreen(disk, film, label, directory):
    log = directory / f"{label}-widescreen-metal.jsonl"
    log.unlink(missing_ok=True)
    os.environ["SOLIN_GPU"] = "metal"
    os.environ["SOLIN_GPU_LOG"] = str(log)
    with gui(disk, film=film) as (viewer, shell):
        wait_frame(viewer, lambda: text_at(viewer, "Files and Editor", 8, 75, 1), None,
                   "cold-boot desktop")
        open_application(viewer, "Play Shared Film")

        def windowed():
            return marker_frame(viewer, X, Y + 30 + 166, 1)

        def expanded():
            return marker_frame(viewer, 0, 60 + 2 * 166, 2)

        def matches(frame, lower, upper):
            return frame is not None and lower <= frame <= upper

        wait_frame(viewer, lambda: state(viewer, "Playing") and matches(windowed(), 24, 70),
                   None, "windowed widescreen playback")
        before = windowed()
        viewer.key(ord("f"))

        def letterboxed():
            black = (0, 0, 0)
            columns = range(16, 628, 25)
            bars = all(rgb(viewer, x, y) == black for x in columns for y in (0, 59, 420, 479))
            edges = all(any(rgb(viewer, x, y) != black for x in columns) for y in (60, 419))
            return bars and edges and matches(expanded(), before, before + 30)

        wait_frame(viewer, letterboxed, directory / f"{label}-widescreen-fullscreen.png",
                   "640×360 MP4 centered between two 60-pixel bars")
        entered = expanded()
        wait_frame(viewer, lambda: matches(expanded(), 100, 145), None, "advanced widescreen playhead")
        closing = expanded()
        viewer.key(ESC)
        wait_frame(viewer, lambda: state(viewer, "Playing") and matches(windowed(), closing, closing + 25),
                   directory / f"{label}-widescreen-restored.png", "widescreen movie restored at its playhead")
        restored = windowed()
        frames = checked_frames(log, 640, 480, format_id=5)  # XRGB from the FFmpeg guest decoder
        assert len(frames) >= 20, len(frames)
        viewer.key(ESC)
        wait_process(shell, lambda procs: "movie" not in procs.values())
        print(f"{label}: widescreen MP4 letterboxed at frame {entered}, restored at {restored}, "
              f"{len(frames)} Metal-scaled fullscreen draws.", flush=True)


def large_fullscreen(disk, label, directory):
    log = directory / f"{label}-large-movie-metal.jsonl"
    log.unlink(missing_ok=True)
    os.environ.update(SOLIN_RESOLUTION="1024x768", SOLIN_GPU="metal", SOLIN_GPU_LOG=str(log))
    try:
        with gui(disk) as (viewer, _):
            wait_frame(viewer, lambda: text_at(viewer, "Files and Editor", 8, 75, 1),
                       None, "1024×768 desktop")
            open_application(viewer, "Movie Player")
            x, y = 342, 241

            def windowed():
                if text_at(viewer, "Playing", x + 78, y + HEIGHT + 7, 1):
                    return marker_frame(viewer, x, y + 226, 1)

            def expanded():
                scale = viewer.width / WIDTH
                return marker_frame(viewer, 0, round(226 * scale), scale)

            wait_frame(viewer, lambda: windowed() in range(24, 65), None, "windowed MPEG")
            before = windowed()
            viewer.key(ord("f"))
            wait_frame(viewer, lambda: expanded() in range(before, before + 35) and windowed() is None,
                       directory / f"{label}-large-fullscreen.png", "1024×768 fullscreen MPEG")
            first = expanded()
            wait_frame(viewer, lambda: expanded() in range(first + 25, first + 80),
                       None, "one second of fullscreen playback")
            last = expanded()
            viewer.key(ESC)
            wait_frame(viewer, lambda: windowed() in range(last, last + 35), None, "restored MPEG")
            frames = checked_frames(log, 1024, 768)
            assert len(frames) >= 6, len(frames)
            print(f"{label}: MPEG advanced from fullscreen frame {first} to windowed frame {windowed()}, "
                  f"{len(frames)} Metal draws at 1024×768.", flush=True)
    finally:
        os.environ["SOLIN_RESOLUTION"] = "640x480"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", choices=("both", "factory", "guest-built"), default="both")
    parser.add_argument("--screenshots", type=Path, help="directory for screenshot and Metal evidence")
    parser.add_argument("--browser", type=Path)
    parser.add_argument("--film-only", action="store_true", help="Run only the widescreen MP4 exercise")
    args = parser.parse_args()
    if platform.system() != "Darwin" or platform.machine() != "arm64":
        parser.error("The Metal acceptance test requires an Apple silicon Mac.")
    executable = args.browser or shutil.which("chromium") or shutil.which("google-chrome")
    mac_chrome = Path("/Applications/Google Chrome.app/Contents/MacOS/Google Chrome")
    if not executable and mac_chrome.exists():
        executable = mac_chrome

    os.environ["SOLIN_RESOLUTION"] = "640x480"
    builds = ("factory", "guest-built") if args.build == "both" else (args.build,)
    with sync_playwright() as playwright, TemporaryDirectory(prefix="solin-movie-") as temporary:
        output = args.screenshots or Path(temporary)
        output.mkdir(parents=True, exist_ok=True)
        film = Path(temporary) / "widescreen.mp4"
        film_fixture(film)
        browser = None if args.film_only else playwright.chromium.launch(
            executable_path=executable, args=["--mute-audio"])
        try:
            for label in builds:
                with volume() as disk:
                    command = ["make", "build"] if args.film_only else ["make", "install-dash"]
                    subprocess.run([*command, "SOLIN_VOLUME=" + disk], cwd=ROOT, check=True)
                    if label == "guest-built":
                        build_guest(disk)
                    if browser:
                        exercise(disk, browser, label, output)
                    widescreen(disk, film, label, output)
                    if browser:
                        large_fullscreen(disk, label, output)
        finally:
            if browser:
                browser.close()


if __name__ == "__main__":
    main()
