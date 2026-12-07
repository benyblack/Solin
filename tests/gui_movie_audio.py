"""Measure the shipped movie's flash/click sync at the make gui browser output."""
import argparse
from pathlib import Path
import re
import shutil

from playwright.sync_api import sync_playwright

from gui import build_guest, gui, text_at, volume
from gui_launcher import open_application


FRAME_MS = 40
# Content origin for the 320x276 movie on the factory 640x480 desktop.
MOVIE_X, MOVIE_Y = 319, 203

AUDIO_STALL = r"""
(() => {
    const handler = Object.getOwnPropertyDescriptor(WebSocket.prototype, "onmessage");
    Object.defineProperty(WebSocket.prototype, "onmessage", {
        ...handler,
        set(callback) {
            if (new URL(this.url).pathname !== "/audio" || typeof callback !== "function") {
                handler.set.call(this, callback);
                return;
            }
            let packets = 0, held;
            handler.set.call(this, (event) => {
                if (event.data.byteLength && ++packets === 16) {
                    held = [];
                    setTimeout(() => {
                        const ready = held;
                        held = null;
                        ready.forEach(message => callback.call(this, message));
                        window.movieAudioStalled = true;
                    }, 110);
                }
                if (held) held.push(event);
                else callback.call(this, event);
            });
        }
    });
})();
"""

AUDIO_PROBE = r"""
(() => {
    const meter = `
        class OutputMeter extends AudioWorkletProcessor {
            lastClick = -sampleRate;
            process(inputs) {
                const [left, right] = inputs[0];
                if (!left || !right) return true;
                for (let i = 0; i < left.length; i++) {
                    const sample = currentFrame + i;
                    if (sample - this.lastClick > sampleRate / 5 &&
                        Math.abs(left[i]) > 0.13 && Math.abs(right[i]) > 0.13) {
                        this.lastClick = sample;
                        this.port.postMessage(sample / sampleRate);
                    }
                }
                return true;
            }
        }
        registerProcessor("output-meter", OutputMeter);
    `;
    const probe = window.movieProbe = {flashes: [], clicks: [], times: [], frame: null};
    let context, outputMeter;
    const Base = window.AudioContext;
    window.AudioContext = class extends Base {
        constructor(options) {
            // Advance the actual audio renderer without opening an audible sink.
            super({...options, sinkId: {type: "none"}});
            context = this;
            const url = URL.createObjectURL(new Blob([meter], {type: "text/javascript"}));
            this.audioWorklet.addModule(url).then(() => {
                outputMeter = new AudioWorkletNode(this, "output-meter");
                outputMeter.port.onmessage = ({data}) => probe.clicks.push(data);
                // The meter's output is silent. The normal destination keeps
                // receiving the PCM through the existing source connection.
                outputMeter.connect(this.destination);
                probe.ready = true;
            }).catch(error => probe.error = String(error)).finally(() => URL.revokeObjectURL(url));
        }
    };
    const connect = AudioNode.prototype.connect;
    AudioNode.prototype.connect = function (node, ...ports) {
        if (context && node === context.destination && this instanceof AudioBufferSourceNode &&
            outputMeter) connect.call(this, outputMeter);
        return connect.call(this, node, ...ports);
    };

    function readAudioClock() {
        if (context?.state === "running") {
            const timestamp = context.getOutputTimestamp();
            if (timestamp.performanceTime > 0) probe.times.push(timestamp);
        }
    }
"""

PROBE = AUDIO_PROBE + r"""
    probe.submittedCues = [];
    const handler = Object.getOwnPropertyDescriptor(WebSocket.prototype, "onmessage");
    Object.defineProperty(WebSocket.prototype, "onmessage", {
        ...handler,
        set(callback) {
            if (new URL(this.url).pathname !== "/audio" || typeof callback !== "function") {
                handler.set.call(this, callback);
                return;
            }
            handler.set.call(this, (event) => {
                if (event.data.byteLength > 16) {
                    const pcm = new DataView(event.data);
                    const presentation = Number(pcm.getBigUint64(8, true));
                    const prior = probe.submittedCues.at(-1) ?? -1000;
                    if (presentation - prior > 200) {
                        for (let offset = 16; offset < pcm.byteLength; offset += 4) {
                            if (Math.abs(pcm.getInt16(offset, true)) > 4260 &&
                                Math.abs(pcm.getInt16(offset + 2, true)) > 4260) {
                                probe.submittedCues.push(presentation);
                                break;
                            }
                        }
                    }
                }
                callback.call(this, event);
            });
        }
    });

    let flashed = false;
    const white = (pixels, offset = 0) =>
        pixels[offset] > 200 && pixels[offset + 1] > 200 && pixels[offset + 2] > 200;
    function sample() {
        readAudioClock();
        const canvas = document.querySelector("#noVNC_container canvas");
        if (canvas?.width === 640 && canvas.height === 480) {
            const image = canvas.getContext("2d");
            // Identify the player by its fixed controls. The scene itself moves.
            const bar = image.getImageData(630, 448, 1, 1).data;
            if (Math.abs(bar[0] - 20) < 5 && Math.abs(bar[1] - 38) < 5 &&
                Math.abs(bar[2] - 41) < 5) {
                const bits = image.getImageData(332, 428, 113, 1).data;
                probe.frame = 0;
                for (let i = 0; i < 8; ++i)
                    if (white(bits, i * 16 * 4)) probe.frame |= 1 << i;
                const light = white(image.getImageData(339, 223, 1, 1).data);
                if (light && !flashed) probe.flashes.push([probe.frame, performance.now()]);
                flashed = light;
            }
        }
        requestAnimationFrame(sample);
    }
    requestAnimationFrame(sample);
})();
"""


def click_canvas(page, x, y):
    canvas = page.locator("#noVNC_container canvas")
    bounds = canvas.bounding_box()
    assert bounds and bounds["width"] > 0 and bounds["height"] > 0, bounds
    target_x = bounds["x"] + x * bounds["width"] / 640
    target_y = bounds["y"] + y * bounds["height"] / 480
    page.mouse.move(target_x, target_y)
    page.wait_for_timeout(35)
    page.mouse.click(target_x, target_y, delay=35)


def elapsed_ms(screen):
    screen.capture()
    digits = [int(next(digit for digit in "0123456789"
                       if text_at(screen, digit, MOVIE_X + 138 + 6 * column, MOVIE_Y + 247, 1)))
              for column in (0, 1, 3, 4, 6, 7)]
    return sum(digit * place for digit, place in
               zip(digits, (600000, 60000, 10000, 1000, 100, 10)))


def output_time(state, seconds):
    sample = min(state["times"], key=lambda t: abs(t["contextTime"] - seconds))
    return sample["performanceTime"] + 1000 * (seconds - sample["contextTime"])


def compare(state, frame_numbers):
    assert state["times"], "Browser did not report playback-device timestamps"

    rendered = [output_time(state, click) for click in state["clicks"]]
    clicks = rendered.copy()
    deltas = {}
    unheard = []
    for frame in frame_numbers:
        # A VNC update can paint the flash before the adjacent frame-number tiles.
        flashes = [clock for number, clock in state["flashes"] if frame - 1 <= number <= frame + 2]
        if not flashes:
            continue
        assert len(flashes) == 1, (frame, state["flashes"])
        click = min(clicks, key=lambda clock: abs(clock - flashes[0]), default=None)
        if click is None or abs(click - flashes[0]) > 200:
            unheard.append(frame)
            continue
        clicks.remove(click)
        deltas[frame] = click - flashes[0]
    assert not unheard, ("Visible flashes without a corresponding rendered click",
                         unheard, rendered, state["flashes"])
    assert len(rendered) >= len(frame_numbers), ("Rendered audio clicks", rendered, state["flashes"])
    return deltas


def exercise(disk, browser, screenshot, label, stall_audio=False):
    with gui(disk) as (screen, shell):
        url = re.search(r"Solin desktop: (http://[^\s]+)", shell.startup)[1]
        page = browser.new_page(viewport={"width": 900, "height": 700})
        try:
            page.add_init_script(AUDIO_STALL + PROBE if stall_audio else PROBE)
            page.goto(url)
            page.wait_for_function("""() => {
                const canvas = document.querySelector("#noVNC_container canvas");
                if (!canvas || canvas.width !== 640 || canvas.height !== 480) return false;
                const pixel = canvas.getContext("2d").getImageData(150, 70, 1, 1).data;
                return pixel[0] === 23 && pixel[1] === 103 && pixel[2] === 93;
            }""")
            click_canvas(page, 150, 70)
            page.wait_for_function("movieProbe.ready || movieProbe.error")
            assert page.evaluate("movieProbe.ready"), page.evaluate("movieProbe.error")
            page.wait_for_function("movieProbe.times.length >= 5")
            open_application(screen, "Movie Player")

            # Pause once the sixth click is queued but before its frame at
            # 5.00 s. Resume must restore that already-decoded audio cue.
            page.wait_for_function("movieProbe.submittedCues.length >= 6", polling=2, timeout=15000)
            landed = page.evaluate("movieProbe.clicks.length")
            screen.key(ord(" "))
            page.wait_for_timeout(200)
            paused = page.evaluate("[movieProbe.frame, movieProbe.clicks.length]")
            assert 121 <= paused[0] < 125 and paused[1] == landed, (paused, landed)
            frozen_time = elapsed_ms(screen)
            assert 4840 <= frozen_time < 5000, frozen_time
            page.wait_for_timeout(1250)
            assert page.evaluate("[movieProbe.frame, movieProbe.clicks.length]") == paused
            assert elapsed_ms(screen) == frozen_time
            resumed_at = page.evaluate("performance.now()")
            click_canvas(page, MOVIE_X + 25, MOVIE_Y + 258)

            page.wait_for_function("movieProbe.frame >= 234", timeout=15000)
            frame_numbers = range(25, 250, 25)
            state = page.evaluate("movieProbe")
            if stall_audio:
                assert page.evaluate("window.movieAudioStalled")
            recovered = output_time(state, state["clicks"][landed]) - resumed_at
            assert 0 < recovered < 350, ("Resumed cue output delay", recovered)
            deltas = compare(state, frame_numbers)
            before = {frame: round(delta, 1) for frame, delta in deltas.items() if frame < paused[0]}
            after = {frame: round(delta, 1) for frame, delta in deltas.items() if frame > paused[0]}
            missing = sorted(set(frame_numbers) - deltas.keys())
            assert len(before) >= 3 and len(after) >= 3, (before, after, missing)
            assert all(abs(delta) <= FRAME_MS for delta in deltas.values()), (
                before, after, paused, state["flashes"],
                [round(output_time(state, click), 1) for click in state["clicks"]],
            )
            print(f"{label} rendered {len(state['clicks'])} clicks. "
                  f"Output click minus canvas flash (ms), before pause {before}, after resume {after}. "
                  f"Skipped canvas markers {missing}. "
                  f"Video and audio stayed at {frozen_time} ms for 1.25 s. "
                  f"The 5 s cue rendered {recovered:.1f} ms after initiating resume.")
        finally:
            if screenshot:
                page.screenshot(path=screenshot)
            page.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--browser", type=Path, help="Chromium/Chrome executable")
    parser.add_argument("--headed", action="store_true")
    parser.add_argument("--screenshots", type=Path)
    parser.add_argument("--factory-only", action="store_true")
    parser.add_argument("--stall-audio", action="store_true",
                        help="Hold an early batch of PCM for 110 ms before checking later cues")
    args = parser.parse_args()
    executable = args.browser or shutil.which("chromium") or shutil.which("google-chrome")
    mac_chrome = Path("/Applications/Google Chrome.app/Contents/MacOS/Google Chrome")
    if not executable and mac_chrome.exists():
        executable = mac_chrome
    if args.screenshots:
        args.screenshots.mkdir(parents=True, exist_ok=True)
    with sync_playwright() as playwright:
        browser = playwright.chromium.launch(executable_path=executable, headless=not args.headed,
                                             args=["--mute-audio"])
        try:
            for label in ("factory",) if args.factory_only else ("factory", "guest-built"):
                with volume() as disk:
                    if label == "guest-built":
                        build_guest(disk)
                    screenshot = args.screenshots / f"{label}-movie-audio.png" if args.screenshots else None
                    exercise(disk, browser, screenshot, label, args.stall_audio)
        finally:
            browser.close()


if __name__ == "__main__":
    main()
