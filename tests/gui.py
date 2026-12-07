"""Drive make gui through a VNC viewer on factory and guest-built Solin."""
import argparse
import base64
from contextlib import contextmanager, ExitStack
from functools import cache
import os
from pathlib import Path
import pty
import re
import socket
import subprocess
import time
from types import SimpleNamespace
from urllib.parse import urlsplit
from urllib.request import urlopen

from gui_vnc import Screen
from kernel_build import disk_status
from native_tools import extract
from shell_tools import Console, boot
from system_release import install

ROOT = Path(__file__).resolve().parents[1]
FONT = {" ": [0] * 7}
for char, rows in re.findall(r"\['([^'\\])' - ' '\] = GLYPH\(([^)]+)\)",
                             (ROOT / "user/desktop_font.h").read_text()):
    FONT[char] = [int(value, 16) for value in rows.split(",")]


@cache
def native_font(name):
    """Return a strike's advance, height and ASCII glyph coverage masks."""
    data = (ROOT / "user/native_font_data.h").read_text()
    pattern = (rf"native_font_mask_{name}\[95\]\[\d+\] = \{{\n(.*?)\n\}};.*?"
               rf"native_font_{name} = \{{\s+(\d+), (\d+), (\d+),")
    masks, advance, height, stride = re.search(pattern, data, re.DOTALL).groups()
    advance, height, stride = int(advance), int(height), int(stride)
    glyphs = {}
    for code, glyph in enumerate(masks.split(",")[:-1], ord(" ")):
        packed = [int(value, 16) for value in re.findall(r"\\x([0-9a-f]{2})", glyph)]
        assert len(packed) == height * stride
        glyphs[chr(code)] = tuple(tuple(packed[y * stride + x // 2] >> (0 if x % 2 else 4) & 15
                                         for x in range(advance)) for y in range(height))
    assert len(glyphs) == 95
    return advance, height, glyphs


@cache
def native_pattern(text, name):
    advance, height, glyphs = native_font(name)
    samples = tuple((index * advance + col, row, coverage)
                    for index, char in enumerate(text)
                    for row, values in enumerate(glyphs.get(char, glyphs["?"]))
                    for col, coverage in enumerate(values))
    return advance * len(text), height, max(samples, key=lambda pixel: pixel[2]), samples


def native_text_at(viewer, text, x, y, name):
    """Match grayscale text and verify coverage against inferred ink and paper colors."""
    if not text:
        return False
    width, height, (ink_x, ink_y, alpha), samples = native_pattern(text, name)
    if x < 0 or y < 0 or x + width > viewer.width or y + height > viewer.height:
        return False
    pixels = viewer.pixels
    start = 4 * (y * viewer.width + x)
    pitch = 4 * viewer.width

    def rgb(dx, dy):
        i = start + dy * pitch + 4 * dx
        return pixels[i:i + 3]

    # Reject blank patches quickly for tests that scan the whole display.
    peak = rgb(ink_x, ink_y)
    first = rgb(0, 0)
    if alpha and peak == first and samples[0][2] == 0:
        return False
    caret = b"\x17\x67\x5d"
    ignore_caret = name.startswith("editor_") and first != caret
    colors = [None] * 16
    for dx, dy, coverage in samples:
        color = rgb(dx, dy)
        if not coverage and ignore_caret and color == caret:
            # The editor may draw its caret in a glyph's trailing blank column.
            continue
        if colors[coverage] is None:
            colors[coverage] = color
        elif colors[coverage] != color:
            return False
    paper = colors[0]
    if not alpha:
        return paper is not None
    if paper is None or peak == paper:
        return False
    for channel, background in enumerate(paper):
        # A partial stroke might supply the strongest sample in the string.
        center = (15 * peak[channel] - (15 - alpha) * background) // alpha
        spread = 7 // alpha + 2
        if not any(all(color is None or color[channel] == (ink * level + background *
                       (15 - level) + 7) // 15 for level, color in enumerate(colors))
                   for ink in range(max(0, center - spread), min(255, center + spread) + 1)):
            return False
    return True


@contextmanager
def volume():
    name = subprocess.check_output(["docker", "volume", "create"], text=True).strip()
    try:
        yield name
    finally:
        subprocess.run(["docker", "volume", "rm", name], check=True, stdout=subprocess.DEVNULL)


def check_browser_link(url):
    # Docker can publish the host port before the viewer begins serving HTTP.
    deadline = time.monotonic() + 15
    while True:
        try:
            with urlopen(url, timeout=5) as page:
                assert b"noVNC" in page.read()
            break
        except OSError:
            if time.monotonic() >= deadline:
                raise
            time.sleep(0.1)
    address = urlsplit(url)
    assert address.hostname == "127.0.0.1"
    with socket.create_connection((address.hostname, address.port), timeout=5) as sock:
        key = base64.b64encode(os.urandom(16)).decode()
        sock.sendall((f"GET /websockify HTTP/1.1\r\nHost: {address.netloc}\r\n"
                      f"Upgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: {key}\r\n"
                      "Sec-WebSocket-Version: 13\r\nSec-WebSocket-Protocol: binary\r\n\r\n").encode())
        with sock.makefile("rb") as stream:
            assert b" 101 " in stream.readline()
            while stream.readline().strip():
                pass
            # The viewer relays QEMU's RFB welcome in binary WebSocket frames.
            banner = b""
            while len(banner) < 12:
                header = stream.read(2)
                assert len(header) == 2 and header[0] & 15 in (0, 2) and 0 < header[1] <= 12
                banner += stream.read(header[1])
            assert banner == b"RFB 003.008\n"


@contextmanager
def gui(disk, explicit_vnc=False, film=None, resolution=None, power_cut=False, ssh_port=None, peer=None, link=None):
    # A host PTY exercises Docker's interactive serial console as well as VNC.
    options = ["SOLIN_GUI_OPEN=0", "SOLIN_FILM=" + (str(Path(film).resolve()) if film else "")]
    if resolution:
        options.append("SOLIN_RESOLUTION=" + resolution)
    if ssh_port is not None:
        options.append(f"SOLIN_SSH_PORT={ssh_port}")
    if peer:
        assert peer in ("a", "b") and link
        options.extend(["SOLIN_PEER=" + peer, "SOLIN_PEER_LINK=" + link])
    if explicit_vnc:
        with socket.socket() as available:
            available.bind(("127.0.0.1", 0))
            requested = available.getsockname()[1]
        options.append(f"SOLIN_VNC_PORT={requested}")
    with ExitStack() as stack:
        master, slave = pty.openpty()
        terminal = stack.enter_context(os.fdopen(master, "r+b", buffering=0))
        with os.fdopen(slave, "r+b", buffering=0) as remote:
            process = subprocess.Popen(["make", "gui", "SOLIN_VOLUME=" + disk,
                                        *options], cwd=ROOT, stdin=remote,
                                       stdout=remote, stderr=remote)
        sh = Console(SimpleNamespace(stdin=terminal, stdout=terminal))
        try:
            sh.startup = sh.until(timeout=180)
            assert "Storage unavailable" not in sh.startup, sh.startup
            # Docker publishes the ports independently of the guest's first prompt.
            deadline = time.monotonic() + 15
            while not re.search(r"VNC: 127\.0\.0\.1:\d+", sh.startup):
                sh.startup += sh.until(b"\n", timeout=deadline - time.monotonic()) + "\n"
            link = re.search(r"Solin desktop: (http://[^\s]+)", sh.startup)
            raw = re.search(r"VNC: 127\.0\.0\.1:(\d+)", sh.startup)
            assert link and raw, sh.startup
            port = int(raw[1])
            assert not explicit_vnc or port == requested
            check_browser_link(link[1])
            viewer = Screen(port)
            stack.callback(viewer.close)
            yield viewer, sh
            if power_cut:
                guests = subprocess.check_output(["docker", "ps", "-q", "--filter",
                                                   "volume=" + disk], text=True).split()
                assert len(guests) == 1, guests
                subprocess.run(["docker", "rm", "-f", guests[0]], check=True, stdout=subprocess.DEVNULL)
                process.wait(timeout=15)
            else:
                sh.send(b"poweroff\n")
                assert process.wait(timeout=15) == 0
        finally:
            if process.poll() is None:
                guests = subprocess.check_output(["docker", "ps", "-q", "--filter",
                                                  "volume=" + disk], text=True).split()
                if guests:
                    subprocess.run(["docker", "rm", "-f", *guests], capture_output=True)
                process.terminate()
                process.wait(timeout=15)


def text_at(viewer, text, x, y, scale):
    """Match legacy and native compact glyphs in the shared GUI tests."""
    if bitmap_text_at(viewer, text, x, y, scale):
        return True
    if scale == 1:
        # Older probes use the 5×7 ink origin. Centering the 14-pixel UI cell
        # shifts it three or four pixels up, depending on the control height.
        return (native_text_at(viewer, text, x, y - 3, "ui_compact")
                or native_text_at(viewer, text, x, y - 4, "ui_compact")
                or native_text_at(viewer, text, x, y, "term_compact")
                or native_text_at(viewer, text, x, y - 1, "term_compact"))
    if scale == 3:
        return native_text_at(viewer, text, x, y - 2, "editor_large")
    return scale == 2 and native_text_at(viewer, text, x, y, "editor_compact")


def bitmap_text_at(viewer, text, x, y, scale):
    if x < 0 or y < 0 or x + (len(text) * 6 - 1) * scale > viewer.width or y + 7 * scale > viewer.height:
        return False
    def rgb(px, py):
        offset = 4 * (viewer.width * py + px)
        return viewer.pixels[offset:offset + 3]
    ink = paper = None
    for char in text:
        for row, bits in enumerate(FONT.get(char, FONT["?"])):
            for col in range(5):
                color = rgb(x + col * scale, y + row * scale)
                if bits & (16 >> col):
                    if ink is None:
                        ink = color
                    elif ink != color:
                        return False
                else:
                    if paper is None:
                        paper = color
                    elif paper != color:
                        return False
                if ink is not None and ink == paper:
                    return False
        x += scale * 6
    return True


def wait_frame(viewer, predicate, output, label, timeout=15):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        viewer.capture()
        if predicate():
            if output:
                viewer.save(output)
            return
        time.sleep(0.08)
    if output:
        viewer.save(output)
    raise AssertionError(f"Display did not show {label}")


def build_guest(disk, apps=("desktop", "editor", "terminal", "xserver", "movie",
                            "triangle", "checker", "breakout", "netup")):
    # The matched release installs the core tools. Activate each additional
    # guest-built program under test and verify its installed digest on reboot.
    with boot(disk, startup_timeout=90) as sh:
        assert "desktop" not in sh("ps").split()
        report = sh("build-kernel", timeout=300)
        assert report.splitlines()[-1] == "ld /kbuild/solin.elf", report
        report = sh("build-userland", timeout=300)
        assert "Userland staged at /ubuild/bin." in report, report
        hashes = {}
        for app in apps:
            hashes[app] = sh(f"pkg digest /ubuild/bin/{app}")
            assert re.fullmatch(r"[a-f0-9]{64}\n", hashes[app]), (app, hashes[app])
            assert hashes[app] != sh(f"pkg digest /bin/{app}"), app
        install(sh, "/kbuild/solin.elf")
        for app in hashes:
            assert sh(f"mv /ubuild/bin/{app} /bin/{app}") == ""
    with boot(disk, startup_timeout=90) as sh:
        assert "Booting trial release." in sh.startup, sh.startup
        for app, digest in hashes.items():
            assert sh(f"pkg digest /bin/{app}") == digest, app
        assert sh("uname") == "Solin aarch64\n"
    assert disk_status(disk) == "confirmed B"
    assert extract(disk, "/boot/kernel-b.elf") == extract(disk, "/kbuild/solin.elf")
    assert extract(disk, "/bin/sh") == extract(disk, "/ubuild/bin/sh")


def exercise(disk, output, label):
    def screenshot(step):
        return output / f"{label}-{step}.png" if output else None

    with gui(disk) as (v, sh):
        def expect(text, x, y, scale=2, evidence=None):
            try:
                wait_frame(v, lambda: text_at(v, text, x, y, scale), evidence, text)
            except AssertionError:
                if output:
                    v.save(screenshot("failure"))
                raise

        assert "desktop" in sh("ps").split()
        expect("Hello from Solin", 31, 28, 3)
        expect("Editor", 246, 109, evidence=screenshot("welcome"))
        assert (v.width, v.height) == (640, 480)
        # Open a real directory with Tab and Enter, then return to the root.
        expect("etc", 55, 212)
        v.click(100, 219)
        v.key(0xff09)
        v.key(0xff0d)
        expect("/etc", 30, 147)
        v.click(184, 116)
        expect("etc", 55, 212)
        v.click(513, 116)
        expect("New text file", 126, 179)
        v.click(380, 240)
        v.type_text("notes.txt")
        expect("notes.txt", 136, 234)
        v.key(0xff09)
        v.key(0xff0d)
        expect("notes.txt", 250, 147)
        v.click(571, 190)
        v.type_text("Solin")
        expect("Solin", 250, 183)
        v.key(0xff08)
        expect("Soli ", 250, 183, evidence=screenshot("keyboard"))
        for _ in range(4):
            v.key(0xff08)
        v.type_text("Hello from Solin")
        expect("Hello from Solin", 250, 183)
        v.click(579, 116)
        expect("Saved file.", 17, 457)
        assert sh("cat /notes.txt") == "Hello from Solin\n"
        assert "consistent" in sh("fsck")
    assert extract(disk, "/notes.txt") == b"Hello from Solin"

    with gui(disk, explicit_vnc=True) as (v, sh):
        # Find the saved file by reading the rendered listing, including pages.
        wait_frame(v, lambda: text_at(v, "Files", 27, 109, 2), None, "file browser")
        page_count = (len(sh("ls /").splitlines()) + 7) // 8
        row = None
        for page in range(page_count):
            v.capture()
            for index in range(8):
                if text_at(v, "notes.txt", 55, 186 + index * 26, 2):
                    row = index
                    break
            if row is not None:
                break
            if page + 1 < page_count:
                # The first row changes when the next page has been painted.
                def first_row():
                    start = (186 * v.width + 54) * 4
                    return b"".join(v.pixels[start + y * v.width * 4:
                                             start + y * v.width * 4 + 148 * 4] for y in range(14))
                previous = first_row()
                v.click(192, 410)
                wait_frame(v, lambda: first_row() != previous, None, "next directory page")
        assert row is not None, "notes.txt absent from rendered directory"
        v.click(100, 193 + row * 26)
        v.click(64, 410)
        wait_frame(v, lambda: text_at(v, "notes.txt", 250, 147, 2) and
                   text_at(v, "Hello from Solin", 250, 183, 2),
                   screenshot("reopened"), "saved document after cold boot")
        assert sh("cat /notes.txt") == "Hello from Solin\n"
        # Competing edits through the still-live serial shell must survive Save.
        v.key(0xff57)  # End
        v.type_text("x")
        wait_frame(v, lambda: text_at(v, "Hello from Solinx", 250, 183, 2), None, "pending edit")
        assert sh("write /notes.txt outside") == ""
        v.click(579, 116)
        wait_frame(v, lambda: text_at(v, "The file changed on disk.", 17, 457, 2) and
                   text_at(v, "Hello from Solinx", 250, 183, 2), None, "save conflict")
        assert sh("cat /notes.txt") == "outside\n"
    print(f"{label}: VNC welcome, keyboard, pointer, file save and cold-boot reopen passed.", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--screenshots", type=Path, help="directory for captured VNC PNGs")
    args = parser.parse_args()
    if args.screenshots:
        args.screenshots.mkdir(parents=True, exist_ok=True)
    with volume() as factory:
        exercise(factory, args.screenshots, "factory")
    with volume() as guest:
        build_guest(guest)
        exercise(guest, args.screenshots, "guest-built")


if __name__ == "__main__":
    main()
