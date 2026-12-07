"""Watch the entire one-hour test film through the normal desktop launcher."""
import argparse
import hashlib
import re
import shutil
from pathlib import Path
import time

from playwright.sync_api import sync_playwright

from gui import build_guest, gui, text_at, volume, wait_frame
from gui_launcher import open_application
from gui_movie_audio import AUDIO_PROBE, click_canvas


def exercise(disk, film, label, evidence, browser):
    with gui(disk, film=film) as (viewer, shell), browser.new_page() as page:
        page.add_init_script(AUDIO_PROBE + "\n})();")
        url = re.search(r"Solin desktop: (http://[^\s]+)", shell.startup)[1]
        page.goto(url)
        page.wait_for_function(
            "document.getElementById('noVNC_status').textContent.includes('Connected')")
        click_canvas(page, 4, 58)
        page.wait_for_function("movieProbe.ready || movieProbe.error")
        assert page.evaluate("movieProbe.ready"), page.evaluate("movieProbe.error")
        wait_frame(viewer, lambda: text_at(viewer, "Files and Editor", 8, 75, 1), None,
                   "cold-boot desktop")
        open_application(viewer, "Play Shared Film", evidence)
        x, y = viewer.width - 321, viewer.height - 277

        def state(name):
            return text_at(viewer, name, x + 78, y + 247, 1)

        def digits(cx, cy, columns):
            return "".join(next(c for c in "0123456789"
                                if text_at(viewer, c, cx + i * 6, cy, 1)) for i in columns)

        def position():
            clock = digits(x + 138, y + 247, (0, 1, 3, 4, 6, 7))
            return int(clock[:2]) * 3600 + int(clock[2:4]) * 60 + int(clock[4:])

        def audible_cues():
            # A 250 ms tone can open the audio meter twice. Keep its first onset.
            clicks = page.evaluate("movieProbe.clicks")
            return [t for i, t in enumerate(clicks) if i == 0 or t - clicks[i - 1] > 1]

        wait_frame(viewer, lambda: state("Playing"), None, "film playing", timeout=60)
        started = time.monotonic()
        previous = -1
        scenes = set()
        while True:
            viewer.capture()
            if state("Ended"):
                break
            assert state("Playing") or state("Loading"), "Film left the playback state"
            current = position()
            elapsed = time.monotonic() - started
            assert previous <= current and abs(current - elapsed) < 60, (previous, current, elapsed)
            scenes.add(hashlib.sha256(viewer.pixels[4 * (y + 90) * viewer.width:
                                                    4 * (y + 150) * viewer.width]).digest())
            if previous // 300 != current // 300:
                heard = len(audible_cues())
                assert heard >= current // 5 - 7, (current, heard)
                print(f"{label} displayed {current // 60}m {current % 60}s, "
                      f"{heard} browser audio cues", flush=True)
            previous = current
            time.sleep(min(15, max(0.5, 3600 - current)))
        elapsed = time.monotonic() - started
        assert position() == 3600, position()
        assert 3590 <= elapsed <= 3660, elapsed
        assert len(scenes) > 160, len(scenes)
        shown = int(digits(x + 78, y + 262, range(6)))
        dropped = int(digits(x + 78 + 14 * 6, y + 262, range(6)))
        assert shown + dropped == 43_200 and shown >= 42_000, (shown, dropped)
        cues = audible_cues()
        assert 713 <= len(cues) <= 720, len(cues)
        largest_gap = max(b - a for a, b in zip(cues, cues[1:]))
        assert largest_gap < 15, largest_gap
        if evidence:
            viewer.save(evidence)
        print(f"{label} reached 01:00:00.0 in {elapsed:.1f}s, {shown} frames shown, "
              f"{dropped} dropped, {len(scenes)} distinct samples, "
              f"{len(cues)} browser audio cues", flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("film", type=Path)
    parser.add_argument("build", choices=["factory", "guest-built"])
    parser.add_argument("--screenshot", type=Path)
    parser.add_argument("--browser", type=Path)
    args = parser.parse_args()
    executable = args.browser or shutil.which("chromium") or shutil.which("google-chrome")
    mac_chrome = Path("/Applications/Google Chrome.app/Contents/MacOS/Google Chrome")
    if not executable and mac_chrome.exists():
        executable = mac_chrome
    with sync_playwright() as playwright, volume() as disk:
        if args.build == "guest-built":
            build_guest(disk)
        browser = playwright.chromium.launch(executable_path=executable, headless=True,
                                             args=["--mute-audio"])
        try:
            exercise(disk, args.film, args.build, args.screenshot, browser)
        finally:
            browser.close()
