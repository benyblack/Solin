"""Generate Solin's original ten-second MPEG-1/MP2 playback and sync fixture."""
import math
from pathlib import Path
import subprocess

WIDTH, HEIGHT, FPS = 320, 240, 25
OUTPUT = Path(__file__).resolve().parents[1] / "rootfs/movies/demo.mpg"


def frame(number):
    # The moving landscape makes decode artifacts and skipped frames easy to see.
    rows = [bytearray(bytes((34 + y // 4, 87 + y // 3, 135 + y // 4)) * WIDTH)
            for y in range(HEIGHT)]
    for x in range(WIDTH):
        dx = x - 218 + number // 9
        if abs(dx) <= 23:
            radius = math.isqrt(23 * 23 - dx * dx)
            for y in range(53 - radius, 54 + radius):
                rows[y][3*x:3*x+3] = b"\xff\xd6\x85"
        for speed, period, base, height, rgb in (
                (1, 142, 128, 40, b"\x60\x87\x9b"),
                (2, 186, 152, 49, b"\x39\x6b\x78"),
                (4, 127, 175, 28, b"\x20\x56\x57")):
            peak = abs((x + number * speed) % period - period // 2)
            top = base - height + 2 * height * peak // period
            for y in range(top, min(base + height, HEIGHT)):
                rows[y][3*x:3*x+3] = rgb
    for y in range(188, HEIGHT):
        water = bytes((24 + (y % 5), 74 + (y % 7), 83 + (y % 9)))
        rows[y][:] = water * WIDTH
        if y % 4 == 0:
            for x in range((y * 9 + number * 2) % 46, WIDTH - 10, 46):
                rows[y][3*x:3*(x+10)] = b"\x55\x80\x87" * 10

    def patch(x, y, w, h, on):
        rgb = (b"\xf4" if on else b"\x0c") * (3 * w)
        for row in rows[y:y+h]:
            row[3*x:3*(x+w)] = rgb

    patch(8, 8, 24, 24, number % FPS < 2)
    for bit in range(8):
        patch(8 + 16 * bit, 220, 12, 12, number & (1 << bit))
    return b"".join(rows)


def main():
    args = ["ffmpeg", "-v", "error", "-y", "-f", "rawvideo", "-pix_fmt", "rgb24",
            "-video_size", "320x240", "-framerate", str(FPS), "-i", "-",
            "-f", "lavfi", "-i", "aevalsrc=if(lt(mod(t\\,1)\\,0.015)\\,0.65*sin(2*PI*1000*t)\\,0):s=48000:d=10",
            "-c:v", "mpeg1video", "-pix_fmt", "yuv420p", "-bf", "0", "-g", "25", "-q:v", "3",
            "-threads:v", "1", "-ac", "2", "-c:a", "mp2", "-b:a", "128k", "-f", "mpeg", str(OUTPUT)]
    OUTPUT.parent.mkdir(parents=True, exist_ok=True)
    with subprocess.Popen(args, stdin=subprocess.PIPE) as encoder:
        for i in range(FPS * 10):
            encoder.stdin.write(frame(i))
        encoder.stdin.close()
        if encoder.wait():
            raise SystemExit("ffmpeg failed to encode demo.mpg")


if __name__ == "__main__":
    main()
