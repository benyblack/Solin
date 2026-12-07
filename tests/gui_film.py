"""Verify guest H.264/AAC playback, Range seek, browser A/V sync and bounded RSS.

Generate the one-hour input with tools/make-film-fixture.sh and install Playwright
with Chromium or pass a local Chromium executable. Both Solin builds are tested.
"""
import argparse
from pathlib import Path
import re
import shutil
import time

from playwright.sync_api import sync_playwright

from gui import build_guest, gui, text_at, volume, wait_frame
from gui_launcher import open_application
from gui_movie_audio import AUDIO_PROBE, click_canvas, output_time

FILM_URL = "http://10.0.2.4:8040/film.mp4"
DURATION_MS = 3_600_000
FPS = 12
AUDIO_RATE = 48_000
FRAME_MS = 1_000 / FPS

FILM_PROBE = AUDIO_PROBE + r"""
    let flashed = false;
    function sample() {
        readAudioClock();
        const canvas = document.querySelector("#noVNC_container canvas");
        if (probe.watchFilm && canvas?.width === 640 && canvas.height === 480) {
            // The 160×90 frame is centered in the native 320×240 player.
            const ctx = canvas.getContext("2d");
            const [r, g, b] = ctx.getImageData(407, 286, 1, 1).data;
            const [lr, lg, lb] = ctx.getImageData(390, 286, 1, 1).data;
            const light = r > 220 && g > 220 && b > 220 && lr === 0 && lg === 0 && lb === 0;
            if (light && !flashed) probe.flashes.push(performance.now());
            flashed = light;
        }
        requestAnimationFrame(sample);
    }
    requestAnimationFrame(sample);
})();
"""


def status(screen, value):
    return text_at(screen, value, 397, 450, 1)


def received(shell):
    report = shell("netstat")
    return int(re.search(r"^rx packets \d+ bytes (\d+)", report, re.M)[1])


def scan(shell, seek_ms):
    before = received(shell)
    started = time.monotonic()
    report = shell(f"film-decode --scan {FILM_URL} {seek_ms}", timeout=900)
    elapsed = time.monotonic() - started
    fetched = received(shell) - before
    metrics = {name: int(value) for name, value in re.findall(r"([a-z_]+)=(\d+)", report)}
    assert metrics["duration_ms"] == DURATION_MS, report
    assert metrics["video_frames"] == (DURATION_MS - seek_ms) * FPS // 1000, report
    assert metrics["first_video_ms"] == seek_ms and metrics["last_video_ms"] == 3_599_917, report
    assert metrics["first_audio_ms"] == seek_ms and metrics["last_audio_ms"] == DURATION_MS, report
    assert abs(metrics["audio_frames"] - (DURATION_MS - seek_ms) * AUDIO_RATE // 1000) <= 1024, report
    assert 0 < metrics["peak_rss_pages"] * 4 < 24 * 1024, report
    if seek_ms:
        # A cold seek only needs the movie index and bytes around the target.
        assert 0 < fetched < 12 * 1024**2, (fetched, report)
    print(f"Guest decode from {seek_ms / 1000:.0f}s took {elapsed:.1f}s, "
          f"received {fetched:,} B and used {metrics['peak_rss_pages'] / 256:.1f} MiB peak sampled RSS. "
          f"{report.strip()}", flush=True)


def sync_offsets(state, flashes):
    assert state["times"] and state["clicks"], "Browser did not render timestamped PCM"
    clicks = [output_time(state, click) for click in state["clicks"]]
    result = []
    for flash in flashes:
        delta = min((clock - flash for clock in clicks), key=abs)
        assert abs(delta) <= FRAME_MS, (delta, flashes, clicks)
        result.append(round(delta, 1))
    return result


def playback(screen, shell, browser, evidence):
    url = re.search(r"Solin desktop: (http://[^\s]+)", shell.startup)[1]
    page = browser.new_page(viewport={"width": 900, "height": 700})
    try:
        page.add_init_script(FILM_PROBE)
        page.goto(url)
        page.wait_for_function(
            "document.getElementById('noVNC_status').textContent.includes('Connected')"
        )
        wait_frame(screen, lambda: text_at(screen, "Applications", 240, 56, 1), None, "launcher")
        # Unlock WebAudio with a browser gesture, then use raw VNC coordinates
        # for the guest controls while the same desktop is observed in noVNC.
        click_canvas(page, 4, 58)
        page.wait_for_function("movieProbe.ready || movieProbe.error")
        assert page.evaluate("movieProbe.ready"), page.evaluate("movieProbe.error")
        page.evaluate("movieProbe.watchFilm = true")
        open_application(screen, "Play Shared Film", evidence("menu"))

        wait_frame(screen, lambda: status(screen, "Playing") and
                   text_at(screen, "01:00:00.0", 535, 450, 1), evidence("opened"),
                   "one-hour MP4 playing in the native window")
        page.wait_for_function("movieProbe.flashes.length >= 2", timeout=15000)
        page.wait_for_timeout(350)
        before = page.evaluate("movieProbe")
        before_offsets = sync_offsets(before, before["flashes"][-1:])

        # Use the far right of the slider to seek into the final minute.
        page.evaluate("movieProbe.flashes = []")
        screen.click(632, 476)
        wait_frame(screen, lambda: status(screen, "Playing") and text_at(screen, "00:59:4", 457, 450, 1),
                   evidence("seek"), "decoded video playing after seeking close to the end")
        wait_frame(screen, lambda: status(screen, "Ended") and
                   text_at(screen, "01:00:00.0", 457, 450, 1), evidence("ended"),
                   "natural end of the film", timeout=25)

        after = page.evaluate("movieProbe")
        assert len(after["flashes"]) >= 2, after["flashes"]
        after_offsets = sync_offsets(after, after["flashes"][-2:])
        print(f"Browser audio onset minus flash in the noVNC canvas (ms), "
              f"before seek {before_offsets}, near the end {after_offsets}.", flush=True)
        screen.key(0xff1b)
        wait_frame(screen, lambda: not status(screen, "Ended"), None, "movie window closed")
    finally:
        if evidence("browser"):
            page.screenshot(path=evidence("browser"))
        page.close()


def exercise(disk, film, browser, label, screenshots, full_scan):
    def evidence(step):
        return screenshots / f"{label}-film-{step}.png" if screenshots else None

    with gui(disk, film=film) as (screen, shell):
        print(f"{label} playback and cold Range seek", flush=True)
        playback(screen, shell, browser, evidence)
        scan(shell, 3_590_000)
        if full_scan:
            scan(shell, 0)
        assert "consistent" in shell("fsck")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("film", type=Path)
    parser.add_argument("--browser", type=Path)
    parser.add_argument("--screenshots", type=Path)
    parser.add_argument("--full-scan", action="store_true", help="Also decode every frame as fast as possible")
    parser.add_argument("--build", choices=("both", "factory", "guest-built"), default="both")
    args = parser.parse_args()
    args.film = args.film.resolve(strict=True)
    if args.screenshots:
        args.screenshots.mkdir(parents=True, exist_ok=True)
    executable = args.browser or shutil.which("chromium") or shutil.which("google-chrome")
    mac_chrome = Path("/Applications/Google Chrome.app/Contents/MacOS/Google Chrome")
    if not executable and mac_chrome.exists():
        executable = mac_chrome
    builds = ("factory", "guest-built") if args.build == "both" else (args.build,)
    with sync_playwright() as playwright:
        browser = playwright.chromium.launch(executable_path=executable, headless=True,
                                             args=["--mute-audio"])
        try:
            for label in builds:
                with volume() as disk:
                    if label == "guest-built":
                        build_guest(disk)
                    exercise(disk, args.film, browser, label, args.screenshots, args.full_scan)
        finally:
            browser.close()


if __name__ == "__main__":
    main()
