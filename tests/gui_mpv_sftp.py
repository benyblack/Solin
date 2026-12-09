# /// script
# requires-python = ">=3.9"
# dependencies = ["pyte==0.8.2"]
# ///
"""Browse an SFTP server and seek a remote movie in the accelerated GUI."""
import argparse
from contextlib import contextmanager
import os
from pathlib import Path
from shlex import quote
import subprocess
from tempfile import TemporaryDirectory

from gui import ROOT, gui, text_at, wait_frame
from gui_apps import wait_process
from gui_xapps import focused_corner
from shell_tools import Console
from ssh import credentials
from ssh_peer_tools import dev


@contextmanager
def sftp_server(work):
    image = "solin-mpv:sftp-fixture"
    subprocess.run(["docker", "build", "--platform", "linux/arm64",
                    "-f", ROOT / "tests/mpv-sftp-server.Dockerfile", "-t", image, ROOT / "tests"],
                   check=True)
    identity = work / "server"
    identity.mkdir(mode=0o755)
    host_key = credentials(identity, "host_key")
    authorized = identity / "authorized_keys"
    authorized.touch(mode=0o644)
    movies = work / "movies"
    movies.mkdir(mode=0o755)
    collection = movies / ("collection-" + "folder-" * 12 + "hd")
    collection.mkdir(mode=0o755)
    clip = collection / ("network-movie-" + "long-name-" * 9 + "uhd.mkv")
    assert len(str(clip.relative_to(work))) > 192
    subprocess.run([
        "ffmpeg", "-v", "error", "-f", "lavfi", "-i", "testsrc2=s=3840x1600:r=24",
        "-f", "lavfi", "-i", "sine=frequency=880:sample_rate=48000", "-t", "75",
        "-vf", "drawbox=x=0:y=0:w=iw/2:h=ih:color=red:t=fill:enable='lt(t,58)',"
               "drawbox=x=0:y=0:w=iw/2:h=ih:color=lime:t=fill:enable='gte(t,58)'",
        "-c:v", "libx265", "-preset", "ultrafast", "-g", "24", "-pix_fmt", "yuv420p10le",
        "-b:v", "2200k", "-maxrate", "2200k", "-bufsize", "2200k",
        "-x265-params", "log-level=error:pools=4:frame-threads=2:open-gop=0:strict-cbr=1:ref=5",
        "-c:a", "eac3", str(clip),
    ], check=True)
    assert clip.stat().st_size > 12 * 1024 * 1024
    server = subprocess.check_output([
        "docker", "run", "--rm", "-d", "--platform", "linux/arm64",
        "--publish", "127.0.0.1::22", "-v", f"{identity}:/server:ro",
        "-v", f"{movies}:/home/cinema/movies:ro", image,
    ], text=True).strip()
    try:
        port = subprocess.check_output(["docker", "port", server, "22/tcp"], text=True).strip()
        address = "10.0.2.2"
        port = port.rsplit(":", 1)[-1]
        host_identity = " ".join(host_key.with_suffix(".pub").read_text().split()[:2])
        yield f"cinema@{address}:{port}", f"[{address}]:{port} {host_identity}", authorized
    finally:
        subprocess.run(["docker", "rm", "-f", server], stdout=subprocess.DEVNULL, check=True)


def exercise(disk, authority, pin, authorized, screenshot):
    with gui(str(disk), resolution="640x480") as (viewer, shell):
        class Serial(Console):
            def until(self, *args, **kwargs):
                return super().until(*args, **kwargs).lstrip("\n")

        shell = Serial(shell.vm)
        dev(shell, "ssh-keygen -q -t ed25519 -N '' -f .ssh/id_ed25519")
        authorized.write_text(dev(shell, "busybox cat .ssh/id_ed25519.pub"))
        hardware = os.environ.get("SOLIN_HVF_VIDEO") == "1"
        if hardware:
            shell("echo log-file=/mpv-test.log >> /etc/mpv/mpv.conf")

        def expect(text, x=17, y=457, timeout=30):
            wait_frame(viewer, lambda: text_at(viewer, text, x, y, 2), None, text, timeout)

        def connect():
            viewer.click(120, 410)
            border = 4 * (177 * viewer.width + 22)
            wait_frame(viewer, lambda: viewer.pixels[border:border + 3] == b"\x17\x67\x5d",
                       None, "Files actions menu")
            viewer.click(121, 190)
            viewer.pointer(452, 49)
            expect("Connect to Server", 126, 179)
            viewer.type_text(f"sftp://{authority}")
            viewer.key(0xff0d)

        expect("Editor", 246, 109)
        connect()
        expect("SFTP connection failed.")
        dev(shell, f"printf '%s\\n' {quote(pin)} > .ssh/known_hosts")
        viewer.key(0xff0d)
        expect("Connected to server.")
        viewer.pointer(460, 45)
        expect("movies ", 55, 186)
        viewer.key(0xff0d)
        expect("collect", 55, 186)
        viewer.key(0xff0d)
        expect("network", 55, 186)
        viewer.click(63, 410)
        wait_process(shell, lambda ps: "mpv" in ps.values())

        def color(channel):
            corner = focused_corner(viewer)
            if not corner:
                return False
            x, y = corner
            pixel = 4 * ((y + 75) * viewer.width + x + 80)
            rgb = viewer.pixels[pixel:pixel + 3]
            return len(rgb) == 3 and rgb[channel] > 170 and rgb[1 - channel] < 60

        viewer.pointer(460, 45)
        wait_frame(viewer, lambda: color(0), None, "start of the SFTP movie", timeout=40)
        viewer.key(ord(" "))
        viewer.key(0xff52)  # Up seeks 60 seconds past the demuxer's buffer.
        wait_frame(viewer, lambda: color(1), screenshot, "SFTP seek past the initial buffer")
        viewer.key(0xff54)  # Down seeks back to the first scene.
        wait_frame(viewer, lambda: color(0), None, "SFTP seek backward")
        viewer.key(ord("q"))
        wait_process(shell, lambda ps: not {"mpv", "ssh"}.intersection(ps.values()))
        if hardware:
            assert "hardware HEVC decoding active" in shell(
                "busybox grep -F 'hardware HEVC decoding active' /mpv-test.log")
            dimensions = "640x266" if os.environ.get("SOLIN_HVF_VIDEO_WIDTH") == "640" else "480x200"
            assert dimensions in shell(f"busybox grep -F 'VO: [x11] {dimensions}' /mpv-test.log")
            assert not shell("busybox grep -F 'host decoder disconnected' /mpv-test.log")
        assert "network-movie" not in shell("ls /movies")
        assert "consistent" in shell("fsck")
    print("HVF Files browsed long SFTP paths, played a 4K HEVC movie larger than SolinFS's "
          "file limit, and sought forward and backward without downloading it.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--screenshot", type=Path)
    args = parser.parse_args()
    if args.screenshot:
        args.screenshot.parent.mkdir(parents=True, exist_ok=True)
    os.environ["SOLIN_ACCEL"] = "hvf"
    os.environ["SOLIN_HVF_NETWORK"] = "1"
    with TemporaryDirectory(prefix="solin-sftp-") as directory:
        work = Path(directory).resolve()
        disk = work / "client"
        disk.mkdir()
        root, bootstrap = credentials(work, "root"), credentials(work, "bootstrap")
        subprocess.run([
            "make", "install-dropbear", "install-ssh-client", "install-mpv",
            f"SOLIN_VOLUME={disk}", f"SSH_PUBLIC_KEY={root}.pub", f"DEV_SSH_PUBLIC_KEY={bootstrap}.pub",
        ], cwd=ROOT, check=True)
        with sftp_server(work) as (authority, pin, authorized):
            exercise(disk, authority, pin, authorized, args.screenshot)


if __name__ == "__main__":
    main()
