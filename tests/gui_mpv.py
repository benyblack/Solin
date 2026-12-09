"""Install mpv and play a local H.264/AAC clip through the Solin desktop."""
import argparse
from contextlib import contextmanager
import os
from pathlib import Path
import re
import subprocess
from tempfile import TemporaryDirectory
import time

from playwright.sync_api import sync_playwright

from gui import ROOT, gui, text_at, volume, wait_frame
from gui_apps import wait_process
from gui_launcher import open_application
from gui_movie_audio import AUDIO_PROBE, click_canvas
from gui_xapps import focused_corner
from gui_xedit import select_entry


@contextmanager
def test_disk():
    if os.environ.get("SOLIN_ACCEL") == "hvf":
        with TemporaryDirectory(prefix="solin-mpv-") as path:
            yield path
    else:
        with volume() as name:
            yield name


def install_clip(disk, clip):
    subprocess.run(["make", "install-mpv", "SOLIN_VOLUME=" + disk], cwd=ROOT, check=True)
    subprocess.run([
        "docker", "run", "--rm", "--platform", "linux/arm64", "--network", "none",
        "-v", disk + ":/data", "--mount", f"type=bind,source={clip},target=/input,readonly",
        os.environ.get("SOLIN_TEST_IMAGE") or "solin-vm", "install-file",
        "/movies/test.mp4", "/input",
    ], check=True)


def exercise(disk, browser, screenshot):
    with gui(disk, resolution="640x480") as (viewer, shell):
        def mpv_corner():
            corner = focused_corner(viewer)
            if corner and any(text_at(viewer, "mpv", corner[0] + dx, corner[1] + 7, 1)
                              for dx in (8, 9)):
                return corner
            return None

        def video():
            corner = mpv_corner()
            if corner:
                x, y = corner
                return tuple(bytes(viewer.pixels[4 * (row * viewer.width + column):
                                                 4 * (row * viewer.width + column) + 3])
                             for row in range(y + 45, y + 145, 8)
                             for column in range(x + 25, x + 250, 8))
            return ()

        def scene_color():
            corner = mpv_corner()
            if corner:
                x, y = corner
                pixel = 4 * ((y + 28) * viewer.width + x + 8)
                return viewer.pixels[pixel:pixel + 3]
            return b""

        wait_frame(viewer, lambda: text_at(viewer, "Applications", 240, 55, 1),
                   None, "desktop")
        open_application(viewer, "mpv")
        wait_process(shell, lambda procs: "mpv" in procs.values())
        viewer.pointer(445, 330)
        wait_frame(viewer, mpv_corner, None, "mpv from Applications")
        viewer.key(ord("q"))
        wait_process(shell, lambda procs: "mpv" not in procs.values())

        url = re.search(r"Solin desktop: (http://[^\s]+)", shell.startup)[1]
        page = browser.new_page(viewport={"width": 900, "height": 700})
        try:
            page.add_init_script(AUDIO_PROBE + "})();")
            page.goto(url)
            page.wait_for_function(
                'document.querySelector("#noVNC_container canvas")?.width === 640')
            click_canvas(page, 150, 70)
            page.wait_for_function("movieProbe.ready || movieProbe.error")
            assert page.evaluate("movieProbe.ready"), page.evaluate("movieProbe.error")

            select_entry(viewer, shell, "/", "movies")
            viewer.key(0xff0d)
            select_entry(viewer, shell, "/movies", "test.mp4")
            viewer.click(125, 116)
            wait_frame(viewer, lambda: text_at(viewer, "Open With", 126, 179, 2),
                       None, "Open With")
            viewer.click(362, 250)
            wait_frame(viewer, lambda: scene_color() and scene_color()[0] > 200,
                       screenshot, "MP4 with a decoded red marker", timeout=30)
            initial = video()
            wait_frame(viewer, lambda: video() != initial and video(), None, "advancing video")
            page.wait_for_function("movieProbe.clicks.length >= 2", timeout=10000)

            viewer.key(ord(" "))
            time.sleep(0.35)
            viewer.capture()
            frozen = video()
            clicks = page.evaluate("movieProbe.clicks.length")
            time.sleep(0.45)
            viewer.capture()
            assert frozen and video() == frozen, "Video kept changing while paused"
            assert page.evaluate("movieProbe.clicks.length") == clicks, "Audio continued while paused"

            viewer.key(0xff53)  # Right seeks five seconds.
            wait_frame(viewer, lambda: scene_color() and scene_color()[1] > 150,
                       None, "seek to green marker")
            viewer.key(ord(" "))
            page.wait_for_function("count => movieProbe.clicks.length > count",
                                   arg=clicks, timeout=10000)
            viewer.key(ord("q"))
            wait_process(shell, lambda procs: "mpv" not in procs.values())
            assert "consistent" in shell("fsck")
        finally:
            page.close()
    print("mpv menu launch, Files playback, pause, seek, browser audio and clean exit passed.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--browser", type=Path, help="Chromium/Chrome executable")
    parser.add_argument("--screenshot", type=Path)
    args = parser.parse_args()
    chrome = Path("/Applications/Google Chrome.app/Contents/MacOS/Google Chrome")
    executable = args.browser or (chrome if chrome.exists() else None)
    if args.screenshot:
        args.screenshot.parent.mkdir(parents=True, exist_ok=True)

    with TemporaryDirectory() as temporary, test_disk() as disk, sync_playwright() as playwright:
        clip = Path(temporary) / "test.mp4"
        subprocess.run([
            "ffmpeg", "-v", "error", "-f", "lavfi", "-i", "testsrc2=s=320x180:r=24",
            "-f", "lavfi", "-i", "sine=frequency=880:sample_rate=48000", "-t", "18",
            "-vf", "drawbox=x=0:y=0:w=24:h=20:color=red:t=fill:enable='lt(t,4)',"
                   "drawbox=x=0:y=0:w=24:h=20:color=lime:t=fill:enable='gte(t,4)'",
            "-af", "volume=3", "-c:v", "libx264", "-g", "24", "-pix_fmt", "yuv420p",
            "-c:a", "aac", "-movflags", "+faststart", str(clip),
        ], check=True)
        install_clip(disk, clip)
        browser = playwright.chromium.launch(executable_path=executable, args=["--mute-audio"])
        try:
            exercise(disk, browser, args.screenshot)
        finally:
            browser.close()


if __name__ == "__main__":
    main()
