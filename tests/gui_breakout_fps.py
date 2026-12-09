"""Play Breakout for a real minute and measure the Chromium/noVNC canvas."""

import argparse
from contextlib import closing
import asyncio
import json
import math
import os
from pathlib import Path
import re
import shutil
import statistics
import subprocess
from tempfile import TemporaryDirectory
import time

from playwright.async_api import async_playwright

from gui import ROOT, build_guest, gui, text_at, volume, wait_frame
from gui_breakout import WIDTH, HEIGHT
from gui_launcher import open_application
from gui_multitasking import check_htop_and_draft, focused_title, open_dirty_editor, open_htop, switch_to
from gui_vnc import Screen
from gui_xapps import focused_corner


# Read the actual onscreen canvas once per browser animation frame. A scratch
# canvas with a read-optimized context avoids changing the noVNC context itself.
PROBE = """({x, y, width, height, ms, baseline}) => new Promise((resolve, reject) => {
    const canvas = document.querySelector('#noVNC_container canvas');
    const sample = new OffscreenCanvas(width, height).getContext('2d', {willReadFrequently: true});
    const field = 0xff392517, border = 0xff604a33, backdrop = 0xff2d1a10;
    const gold = 0xff83daff, mint = 0xffc1ed69, ink = 0xfffcf6f1;
    const changes = [], latencies = [], samples = [];
    let previousPose, previousSample, previousBall, previousPaddle, previousTime, pending;
    let first, key, keyBusy = false, cardArmed = true, holdingSince, lastKeyChange = -Infinity;
    let slope = 1 / 3, direction = -1, returns = 0, lastReturn = -Infinity;
    let lost = 0, restarts = 0, previousPhase, cardSince, maxScore = 0;
    let hiddenSamples = 0, missingBoardMs = 0, idleMs = 0, activeSamples = 0, missingBalls = 0;
    let missedIds = 0, repeated = 0, observedIds = 0, markerOnly = 0, lastId, markerBreaks = 0;

    function gamePhase(pixels, ball) {
        if (pixels[43 * width + 14] !== border || pixels[45 * width + 16] !== field) return 'missing';
        if (pixels[196 * width + 93] !== border || pixels[197 * width + 94] !== backdrop) return 'playing';
        if (!ball) return 'lost';
        // The Ready title starts here. The other card that still has a
        // visible ball is the board-cleared card, which needs a reset first.
        return pixels[204 * width + 179] === mint ? 'ready' : 'cleared';
    }

    function arrow(name) {
        if (keyBusy || key === name) return;
        keyBusy = true;
        const before = key;
        key = name;
        window.sendBreakoutKeys(before, name).then(() => {keyBusy = false;}, reject);
    }

    function keydown(event) {
        if (!event.isTrusted || !['ArrowLeft', 'ArrowRight'].includes(event.key)) return;
        holdingSince = lastKeyChange = performance.now();
        pending = {t: holdingSince, paddle: previousPaddle, sign: event.key === 'ArrowLeft' ? -1 : 1};
    }
    function keyup(event) {
        if (event.isTrusted && ['ArrowLeft', 'ArrowRight'].includes(event.key)) pending = null;
    }
    document.addEventListener('keydown', keydown, true);
    document.addEventListener('keyup', keyup, true);

    function findBall(pixels) {
        const max = width * 294;
        for (let i = pixels.indexOf(gold, width * 44); i >= 0 && i < max;
             i = pixels.indexOf(gold, i + 1)) {
            const bx = i % width;
            if (bx < 15 || bx > 395 || pixels[i + 6] !== gold ||
                pixels[i + width + 1] !== ink || pixels[i + width + 4] !== ink ||
                pixels[i + 6 * width] !== gold || pixels[i + 6 * width + 6] !== gold) continue;
            let id = 0;
            for (let j = 0; j < 5; j++) {
                const pixel = pixels[i + 5 * width + j + 1];
                const nibble = ((pixel >>> 16) & 0xff) - 0x80;
                if (((pixel & 0xff00ffff) >>> 0) !== 0xff00daff || nibble < 0 || nibble > 15) {
                    id = null;
                    break;
                }
                id |= nibble << (j * 4);
            }
            return {x: bx, y: (i - bx) / width, id};
        }
        return null;
    }

    function score(pixels) {
        let count = 0;
        for (let row = 0; row < 4; row++) {
            for (let col = 0; col < 8; col++) {
                const pixel = pixels[(67 + 17 * row) * width + 24 + 48 * col];
                if (pixel === field) count++;
            }
        }
        return count * 10;
    }

    function play(ball, paddle, now) {
        if (previousBall && (ball.x !== previousBall.x || ball.y !== previousBall.y)) {
            const dx = ball.x - previousBall.x, dy = ball.y - previousBall.y;
            if (dy < 0 && direction > 0 && ball.y >= 240 && now - lastReturn > 150) {
                returns++;
                lastReturn = now;
            }
            if (Math.abs(dy) >= 2 && Math.abs(dx) <= Math.abs(dy) * 1.7 && dx)
                slope = Math.max(-1, Math.min(1, dx / Math.abs(dy)));
            if (dy) direction = Math.sign(dy);
        }
        let target = ball.x + 3;
        if (direction > 0) {
            let bound = ball.x + slope * (271 - ball.y);
            while (bound < 15 || bound > 395) bound = bound < 15 ? 30 - bound : 790 - bound;
            // Hit off center, rotating through offsets to avoid a fixed path.
            target = bound + 3 + [-15, 16, -10, 20, -19, 9][returns % 6];
        }
        target = Math.max(44, Math.min(373, target));
        const error = target - paddle - 29;
        // Hysteresis compensates for delivered input and visible frame latency.
        const tolerance = key ? 6 : 12;
        const move = Math.abs(error) <= tolerance ? null : error < 0 ? 'ArrowLeft' : 'ArrowRight';
        if (now - lastKeyChange > 35 && (!key || now - holdingSince > 35)) arrow(move);
        previousBall = ball;
    }

    function frame(ts) {
        const now = performance.now();
        if (first === undefined) first = now;
        const dt = now - (previousTime ?? now);
        previousTime = now;
        const elapsed = now - first;
        if (elapsed >= ms) {
            if (previousPhase !== 'playing') idleMs += dt;
            document.removeEventListener('keydown', keydown, true);
            document.removeEventListener('keyup', keyup, true);
            resolve({elapsed, changes, latencies, samples, repeated, hiddenSamples, idleMs, maxScore,
                     returns, lost, restarts, activeSamples, missingBalls, missingBoardMs, missedIds,
                     observedIds, markerOnly, markerBreaks});
            return;
        }
        if (document.visibilityState !== 'visible' || !document.hasFocus()) hiddenSamples++;
        sample.drawImage(canvas, x, y, width, height, 0, 0, width, height);
        const pixels = new Uint32Array(sample.getImageData(0, 0, width, height).data.buffer);
        const ball = findBall(pixels);
        const phase = gamePhase(pixels, ball);
        const paddle = pixels.indexOf(mint, 278 * width) - 278 * width;
        const validPaddle = paddle >= 15 && paddle <= 344;
        if (previousSample !== undefined) samples.push(ts - previousSample);
        previousSample = ts;

        if (phase === 'missing' || !validPaddle) missingBoardMs += dt;
        if (phase !== 'playing') idleMs += dt;
        if (phase === 'playing') {
            activeSamples++;
            if (!ball) missingBalls++;
            const currentScore = score(pixels);
            maxScore = Math.max(maxScore, currentScore);
            cardArmed = true;
            if (ball) {
                const pose = [ball.x, ball.y, paddle, currentScore].join(',');
                const fresh = baseline || (ball.id !== null && ball.id !== lastId);
                if (!baseline && fresh) {
                    observedIds++;
                    if (lastId !== undefined) {
                        const step = (ball.id - lastId + 1048576) % 1048576;
                        if (step < 1000) missedIds += step - 1;
                        else markerBreaks++;
                    }
                    lastId = ball.id;
                    if (pose === previousPose) markerOnly++;
                }
                // Require a genuine gameplay change in addition to the tag.
                if (fresh && pose !== previousPose && validPaddle) {
                    changes.push(elapsed);
                    previousPose = pose;
                } else repeated++;
                if (validPaddle) play(ball, paddle, now);
            }
        } else if (phase !== 'missing') {
            if (previousPhase === 'playing') lost++;
            if (previousPhase !== phase) {
                cardSince = now;
                cardArmed = true;
            }
            previousBall = null;
            direction = -1;
            slope = 1 / 3;
            arrow(null);
            if (cardArmed && !keyBusy && now - cardSince >= 25) {
                cardArmed = false;
                restarts++;
                window.sendBreakoutKeys(null, 'Space').catch(reject);
            }
        }
        if (pending && validPaddle) {
            if ((paddle - pending.paddle) * pending.sign > 0) {
                latencies.push(now - pending.t);
                pending = null;
            }
        }
        if (validPaddle) previousPaddle = paddle;
        previousPhase = phase;
        requestAnimationFrame(frame);
    }
    requestAnimationFrame(frame);
})"""


def percentile(values, fraction):
    return sorted(values)[math.ceil(len(values) * fraction) - 1]


def summarize(data, host_duration, baseline):
    changes, sampling, keys = (data[key] for key in ("changes", "samples", "latencies"))
    intervals = [after - before for before, after in zip(changes, changes[1:])]
    assert intervals and sampling and keys, data.keys()
    slowest_count = math.ceil(len(intervals) / 100)
    frames = len(changes)
    observed = data["observedIds"]
    coverage = (observed - 1) / (observed - 1 + data["missedIds"]) if observed > 1 else None
    fps = 1000 * (frames - 1) / data["elapsed"]
    slowest_mean = statistics.mean(sorted(intervals)[-slowest_count:])
    complete_seconds = [0] * int(data["elapsed"] / 1000)
    for changed in changes:
        second = int(changed / 1000)
        if second < len(complete_seconds):
            complete_seconds[second] += 1
    result = {
        "wall_seconds": host_duration,
        "browser_seconds": data["elapsed"] / 1000,
        "displayed_frames": frames,
        "displayed_fps": fps,
        "complete_seconds": len(complete_seconds),
        "fewest_frames_in_a_complete_second": min(complete_seconds),
        "complete_seconds_below_60_frames": sum(count < 60 for count in complete_seconds),
        "displayed_interval_median_ms": statistics.median(intervals),
        "displayed_interval_p99_ms": percentile(intervals, 0.99),
        "slowest_1pct_interval_mean_ms": slowest_mean,
        "slowest_1pct_fps": 1000 / slowest_mean,
        "displayed_interval_max_ms": max(intervals),
        "browser_animation_samples": len(sampling) + 1,
        "browser_animation_rate_hz": 1000 * len(sampling) / sum(sampling),
        "browser_animation_interval_p99_ms": percentile(sampling, 0.99),
        "observed_sequence_coverage": None if baseline else coverage,
        "sequence_frames_skipped": None if baseline else data["missedIds"],
        "unchanged_active_samples": data["repeated"],
        "marker_only_updates": None if baseline else data["markerOnly"],
        "browser_hidden_or_blurred_samples": data["hiddenSamples"],
        "key_to_paddle_samples": len(keys),
        "key_to_paddle_median_ms": statistics.median(keys),
        "key_to_paddle_p95_ms": percentile(keys, 0.95),
        "key_to_paddle_max_ms": max(keys),
        "largest_score": data["maxScore"],
        "paddle_returns": data["returns"],
        "life_or_board_transitions": data["lost"],
        "relaunch_space_presses": data["restarts"],
        "playing_seconds": (data["elapsed"] - data["idleMs"]) / 1000,
        "idle_seconds": data["idleMs"] / 1000,
        "active_samples_with_visible_ball": 1 - data["missingBalls"] / data["activeSamples"],
        "active_samples_without_ball": data["missingBalls"],
        "board_not_visible_ms": data["missingBoardMs"],
        "sequence_discontinuities": None if baseline else data["markerBreaks"],
    }
    print(json.dumps(result, indent=2), flush=True)
    assert host_duration >= 60 and result["playing_seconds"] >= 60, "Less than one minute of active play"
    assert not data["hiddenSamples"] and data["missingBoardMs"] < 50, "The board left the visible tab"
    assert data["idleMs"] <= 1000, "Playback spent more than one second waiting to relaunch"
    assert data["maxScore"] >= 20 and data["returns"] >= 3 and len(keys) >= 10, "Too little scored play"
    if not baseline:
        assert observed > 1 and not data["markerBreaks"], "Visible frame sequence was invalid"
        assert fps >= 59.5, f"Measured {fps:.2f} distinct gameplay updates/sec, below 59.5"


async def exercise(disk, browser, args):
    with gui(disk) as (viewer, shell):
        wait_frame(viewer, lambda: text_at(viewer, "Files and Editor", 8, 75, 1), None,
                   "cold-boot desktop")
        if args.multitasking:
            editor_pid = open_dirty_editor(viewer, shell)
            htop_pid = open_htop(viewer, shell)
            open_application(viewer, "Breakout")
            wait_frame(viewer, lambda: focused_title(viewer, "Breakout"), None, "third window")
            open_application(viewer, "Movie Player")
            wait_frame(viewer, lambda: focused_title(viewer, "Movie Player"), None, "fourth window")
            switch_to(viewer, "Breakout")
        else:
            open_application(viewer, "Breakout")
        viewer.pointer(12, 72)

        def ready():
            corner = focused_corner(viewer)
            if corner and text_at(viewer, "Breakout", corner[0] + 9, corner[1] + 7, 1):
                return text_at(viewer, "Ready", corner[0] + 1 + 179, corner[1] + 22 + 204, 2)
            return False

        wait_frame(viewer, ready, None, "Breakout ready")
        corner = focused_corner(viewer)
        # Disconnect the setup-only RFB client. Chromium is the sole viewer
        # during the measurement and all timed input goes through noVNC.
        port = viewer.socket.getpeername()[1]
        viewer.close()
        page = await browser.new_page(viewport={"width": 900, "height": 700})
        async with page:
            async def send_keys(_, release, press):
                if release:
                    await page.keyboard.up(release)
                if press == "Space":
                    await page.keyboard.press(press)
                elif press:
                    await page.keyboard.down(press)

            await page.expose_binding("sendBreakoutKeys", send_keys)
            url = re.search(r"Solin desktop: (http://[^\s]+)", shell.startup)[1]
            await page.goto(url)
            await page.evaluate("""() => {
                const sample = new OffscreenCanvas(1, 1).getContext('2d', {willReadFrequently: true});
                window.breakoutPixelAt = (canvas, x, y) => {
                    sample.drawImage(canvas, x, y, 1, 1, 0, 0, 1, 1);
                    return sample.getImageData(0, 0, 1, 1).data;
                };
            }""")
            await page.wait_for_function("""({x, y}) => {
                const canvas = document.querySelector('#noVNC_container canvas');
                const status = document.getElementById('noVNC_status');
                if (canvas?.width !== 640 || canvas.height !== 480 ||
                    !status.textContent.includes('Connected') || status.classList.contains('noVNC_open'))
                    return false;
                const pixel = window.breakoutPixelAt(canvas, x + 14, y + 43);
                return pixel[0] === 51 && pixel[1] === 74 && pixel[2] === 96;
            }""", arg={"x": corner[0] + 1, "y": corner[1] + 22})
            await page.bring_to_front()
            canvas = page.locator("#noVNC_container canvas")
            box = await canvas.bounding_box()
            await page.mouse.click(box["x"] + (corner[0] + 50) * box["width"] / 640,
                                   box["y"] + (corner[1] + 10) * box["height"] / 480)
            await page.mouse.move(box["x"] + 12 * box["width"] / 640,
                                  box["y"] + 72 * box["height"] / 480)
            await canvas.focus()
            assert await canvas.evaluate("e => e === document.activeElement")
            if args.screenshots:
                await page.screenshot(path=args.screenshots / "ready.png")
            await page.keyboard.press("Space")
            await page.wait_for_function("""({x, y}) => {
                const canvas = document.querySelector('#noVNC_container canvas');
                const pixel = window.breakoutPixelAt(canvas, x + 93, y + 196);
                return pixel[0] === 23 && pixel[1] === 37 && pixel[2] === 57;
            }""", arg={"x": corner[0] + 1, "y": corner[1] + 22}, timeout=5000)
            started = time.monotonic()
            data = await page.evaluate(PROBE, {"x": corner[0] + 1, "y": corner[1] + 22,
                                              "width": WIDTH, "height": HEIGHT, "ms": 61000,
                                              "baseline": args.baseline})
            elapsed = time.monotonic() - started
            if args.screenshots:
                await page.screenshot(path=args.screenshots / "minute.png")
            if args.samples:
                args.samples.write_text(json.dumps(data, indent=2) + "\n")
            summarize(data, elapsed, args.baseline)
        if args.multitasking:
            with closing(Screen(port)) as control:
                check_htop_and_draft(control, shell, htop_pid, editor_pid)


async def run(args):
    executable = args.browser or shutil.which("chromium") or shutil.which("google-chrome")
    mac_chrome = Path("/Applications/Google Chrome.app/Contents/MacOS/Google Chrome")
    if not executable and mac_chrome.exists():
        executable = mac_chrome
    os.environ.update(SOLIN_RESOLUTION="640x480", SOLIN_ACCEL=args.accel, SOLIN_GPU=args.gpu,
                      SOLIN_GPU_WINDOWS="", SOLIN_GPU_LOG="")
    flags = ["--mute-audio"]
    if args.window_position:
        flags.extend([f"--window-position={args.window_position}", "--window-size=1020,780"])
    async with async_playwright() as playwright:
        browser = await playwright.chromium.launch(executable_path=executable, headless=not args.headed,
                                                    args=flags)
        try:
            storage = TemporaryDirectory(prefix="solin-fps-") if args.accel == "hvf" else volume()
            with storage as disk:
                if args.accel == "hvf" and (args.build == "guest-built" or args.multitasking):
                    with gui(disk):
                        pass  # Prepare the host-backed disk for the offline build or install.
                if args.build == "guest-built":
                    build_guest(disk)
                if args.multitasking:
                    subprocess.run(["make", "install-htop", "SOLIN_VOLUME=" + disk], cwd=ROOT, check=True)
                await exercise(disk, browser, args)
        finally:
            await browser.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--browser", type=Path, help="Chromium/Chrome executable")
    parser.add_argument("--headed", action="store_true", help="Use a foreground Chromium window")
    parser.add_argument("--window-position", help="Place the headed window on a particular display (X,Y)")
    parser.add_argument("--gpu", choices=("off", "metal"), default="off")
    parser.add_argument("--accel", choices=("tcg", "hvf"), default="tcg")
    parser.add_argument("--build", choices=("factory", "guest-built"), default="factory")
    parser.add_argument("--multitasking", action="store_true",
                        help="Play with an unsaved Editor draft, live htop, and Movie Player open")
    parser.add_argument("--baseline", action="store_true", help="Measure versions without a frame marker")
    parser.add_argument("--screenshots", type=Path)
    parser.add_argument("--samples", type=Path, help="Write raw browser samples as JSON")
    args = parser.parse_args()
    if args.accel == "hvf" and args.gpu == "metal":
        parser.error("--accel hvf currently uses the software-rendered guest display")
    if args.window_position and (not args.headed or not re.fullmatch(r"-?\d+,-?\d+", args.window_position)):
        parser.error("--window-position requires --headed and a comma-separated X,Y pair")
    if args.screenshots:
        args.screenshots.mkdir(parents=True, exist_ok=True)
    if "SOLIN_TEST_IMAGE" not in os.environ:
        subprocess.run(["make", "build"], cwd=ROOT, check=True)
    asyncio.run(run(args))


if __name__ == "__main__":
    main()
