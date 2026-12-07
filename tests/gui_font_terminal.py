"""Verify Terminal glyphs, live PTY sizing and paced scrolling over real VNC."""
import argparse
from pathlib import Path
import re
import subprocess
import time

from gui import ROOT, build_guest, gui, native_font, text_at, volume, wait_frame
from gui_apps import HTOP, TERM, frame_text, wait_process
from milestones import edit

GLYPHS = "Il1 O0 .,:; !|'` \"/\\ -_+= ()[]{}"
BOX = ("┌─┬─┐", "│ │ │", "├─┼─┤", "│ │ │", "└─┴─┘")
DEC_BOX = ("lqwqk", "x x x", "tqnqu", "x x x", "mqvqj")
LAST_SCROLL_LINE = 48


def c_bytes(value):
    return '"' + "".join(f"\\x{byte:02x}" for byte in value.encode()) + '"'


def build_probe(sh):
    sample = (
        "\033[2J\033[H" + GLYPHS + "\n" +
        "\n".join(BOX) + "\n\033(0" + "\n".join(DEC_BOX) +
        "\033(B\n\033)0\016" + "\n".join(DEC_BOX) + "\017\033)B\n△▽\n"
    )
    source = f"""extern long fd_write(int, const void *, unsigned long);
extern long process_delay(unsigned);
int main(int argc, char **argv)
{{
    if (argc < 2)
        return 1;
    if (argv[1][0] == 'g') {{
        const char sample[] = {c_bytes(sample)};
        return fd_write(1, sample, sizeof(sample) - 1) != sizeof(sample) - 1;
    }}
    const char start[] = "\\033[2J\\033[999;1H";
    fd_write(1, start, sizeof(start) - 1);
    char line[] = "line 00 ABCdef 0123456789 []{{}} () .,:; !? abcXYZ    \\n";
    for (unsigned i = 0; i <= {LAST_SCROLL_LINE}; ++i) {{
        line[5] = '0' + i / 10;
        line[6] = '0' + i % 10;
        line[50] = 'A' + i % 26;
        if (fd_write(1, line, sizeof(line) - 1) != sizeof(line) - 1)
            return 1;
        process_delay(i == 0 ? 300 : 60);
    }}
    return 0;
}}
"""
    edit(sh, "/font-probe.c", source)
    for command in ("as --cpp /user/start.S -o /font-start.o",
                    "cc --user -c /font-probe.c -o /font-probe.o",
                    "ld -u /font-probe /font-start.o /font-probe.o"):
        result = sh(command)
        assert not result, (command, result)


def mask_at(v, cell_x, cell_y, size):
    width, height, _ = native_font("term_" + size)
    x, y = TERM[0] + 8 + cell_x * width, TERM[1] + 7 + cell_y * height
    # Foreground and background are fixed for the glyph probe.
    pixels = memoryview(v.pixels).cast("I")
    return tuple(tuple(pixels[(y + dy) * v.width + x + dx] & 0xffffff
                       for dx in range(width)) for dy in range(height))


def check_shapes(v, size):
    width, height, _ = native_font("term_" + size)
    ink, paper = (int.from_bytes(bytes.fromhex(color), "little") for color in ("d6 e0 e9", "14 19 20"))
    assert len({mask_at(v, x, 0, size) for x in range(len(GLYPHS))
                if GLYPHS[x] != " "}) == len(set(GLYPHS) - {" "})
    # Test the stroke with an independent edge-and-center mask. Each corner,
    # tee, cross and straight rule must match in Unicode and both DEC sets.
    arms = {
        "┌": "RD", "─": "LR", "┬": "LRD", "┐": "LD", "│": "UD",
        "├": "UDR", "┼": "UDLR", "┤": "UDL", "└": "UR", "┴": "ULR",
        "┘": "UL", " ": "",
    }
    for i, line in enumerate(BOX):
        for x, ch in enumerate(line):
            directions = arms[ch]
            cx, cy = width // 2, height // 2
            expected = tuple(tuple(ink if (
                (dx == cx and ("U" in directions and dy <= cy or "D" in directions and dy >= cy)) or
                (dy == cy and ("L" in directions and dx <= cx or "R" in directions and dx >= cx))
            ) else paper for dx in range(width)) for dy in range(height))
            for offset in (1, 6, 11):
                assert mask_at(v, x, i + offset, size) == expected, (size, ch, x, i + offset)
    ascending, descending = (mask_at(v, x, 16, size) for x in range(2))
    assert ascending == descending[::-1] and ascending != descending
    assert ascending != mask_at(v, 2, 16, size)  # Reject two blank glyphs.


def choose_text_size(v, size):
    v.click(327, 58)
    v.key(0xff52)  # Up wraps to Large.
    if size == "compact":
        v.key(0xff52)
    v.key(0xff0d)
    v.key(0xff1b)
    v.pointer(630, 60)


def exercise(disk, output, label):
    def evidence(name):
        return output / f"{label}-{name}.png" if output else None

    with gui(disk) as (v, sh):
        def command(line):
            v.type_text(line)
            v.key(0xff0d)

        def lines(rows, cols, size):
            return frame_text(v, rows=rows, columns=cols, size=size)[0]

        def expect(text, rows, cols, size, name=None):
            wait_frame(v, lambda: any(line.rstrip() == text for line in lines(rows, cols, size)),
                       evidence(name) if name else None, f"{size} Terminal: {text}")

        def stty(rows, cols, size):
            command("busybox stty size")
            expect(f"{rows} {cols}", rows, cols, size)

        def htop(rows, cols, size):
            def visible():
                text, colors = frame_text(v, rows=rows, columns=cols, size=size)
                reaches_edge = colors[-1][-1] != colors[0][-1] or text[-1][-1] != " "
                return (text[-1].startswith("F1Help") and reaches_edge and
                        any(re.match(r"^\s*\d+\s+\S+\s+", line) for line in text[1:-1]))
            wait_frame(v, visible, evidence(f"htop-{size}-{cols}x{rows}"),
                       f"htop repainted at {cols}x{rows} in {size}")

        def scroll(rows, cols, size):
            width, height, _ = native_font("term_" + size)
            tail = (TERM[0], TERM[1] + (rows - 4) * height)
            region = (tail[0] + 8, tail[1] + 7, 7 * width, 4 * height)
            previous = -1
            sampled = {}
            command("/font-probe scroll")
            deadline = time.monotonic() + 10
            while time.monotonic() < deadline:
                v.capture(region)
                tail_lines, _ = frame_text(v, origin=tail, rows=4, columns=7, size=size)
                numbers = [int(line[5:7]) for line in tail_lines if re.fullmatch(r"line \d\d", line)]
                if numbers and numbers[-1] != previous:
                    # Check that all three completed tail rows advanced together.
                    n = numbers[-1]
                    assert n > previous and numbers == list(range(max(0, n - 2), n + 1)), numbers
                    sampled[n] = time.monotonic()
                    previous = n
                    if n == LAST_SCROLL_LINE:
                        break
            assert 0 in sampled and LAST_SCROLL_LINE in sampled and len(sampled) >= 37, sampled.keys()
            updates = list(sampled.values())[1:]  # The first line holds for 300 ms to synchronize the viewer.
            gaps = sorted(b - a for a, b in zip(updates, updates[1:]))
            p95, longest = gaps[(len(gaps) - 1) * 95 // 100], gaps[-1]
            assert p95 < 0.22 and longest < 0.60, (p95, longest)
            if output:
                v.capture()
                v.save(evidence(f"scroll-{size}"))
            print(f"{label} {size} {cols}x{rows}: observed {len(sampled)}/{LAST_SCROLL_LINE + 1} "
                  f"paced scroll updates, gaps p95 {p95 * 1000:.0f} ms, "
                  f"maximum {longest * 1000:.0f} ms.", flush=True)

        assert sh("pkg digest /bin/htop").strip() == HTOP
        build_probe(sh)
        v.click(490, 38)
        wait_frame(v, lambda: frame_text(v, rows=1, columns=6)[0][0] == "solin#",
                   None, "fresh compact Terminal")
        stty(24, 80, "compact")
        command("/font-probe glyphs")
        expect(GLYPHS, 24, 80, "compact", "compact-glyphs")
        check_shapes(v, "compact")
        scroll(24, 80, "compact")

        command("htop -d 2 -s PID")
        pids = wait_process(sh, lambda procs: "htop" in procs.values())
        htop_pid = next(pid for pid, proc in pids.items() if proc == "htop")
        htop(24, 80, "compact")
        choose_text_size(v, "large")
        htop(16, 53, "large")
        v.drag((582, 430), (618, 463))
        v.pointer(630, 60)
        htop(18, 57, "large")
        htop_process = wait_process(sh, lambda procs: procs.get(htop_pid) == "htop")
        assert htop_process[htop_pid] == "htop"
        v.key(ord("q"))
        wait_process(sh, lambda procs: "htop" not in procs.values())
        stty(18, 57, "large")
        command("/font-probe glyphs")
        expect(GLYPHS, 18, 57, "large", "large-glyphs")
        check_shapes(v, "large")
        scroll(18, 57, "large")

        choose_text_size(v, "compact")
        stty(27, 86, "compact")
        assert "consistent" in sh("fsck")
        v.click(605, 141)
        wait_process(sh, lambda procs: "terminal" not in procs.values())
        print(f"{label}: connected Unicode and DEC boxes, distinct ASCII punctuation, exact "
              "PTY sizes, and the same stock htop process across size and window changes.", flush=True)

    with gui(disk, resolution="1024x768") as (v, sh):
        assert (v.width, v.height) == (1024, 768)
        wait_frame(v, lambda: text_at(v, "Terminal", 456, 34, 1),
                   None, "Terminal launcher on 1024×768 display")
        v.click(490, 38)
        wait_frame(v, lambda: frame_text(v, rows=1, columns=6)[0][0] == "solin#",
                   evidence("wide-terminal"), "fresh Terminal on 1024×768 display")
        v.click(524, 141)
        for size, rows, cols in (("compact", 60, 167), ("large", 41, 111)):
            if size == "large":
                choose_text_size(v, size)
                wait_frame(v, lambda: frame_text(v, origin=(1, 90), rows=1, columns=6,
                                                 size="large")[0][0] == "solin#",
                           None, "larger glyphs after maximized Terminal repaint")
            command("busybox stty size")
            wait_frame(v, lambda: any(line.strip() == f"{rows} {cols}" for line in
                       frame_text(v, origin=(1, 90), rows=6, columns=30, size=size)[0]),
                       evidence(f"maximized-{size}"), f"maximized Terminal {cols}x{rows}")
        print(f"{label}: 1024x768 display ran maximized Terminal at 167x60 and 111x41.", flush=True)

        v.click(1010, 79)
        wait_process(sh, lambda procs: "terminal" not in procs.values())
        v.click(490, 38)
        wait_frame(v, lambda: frame_text(v, rows=1, columns=6, size="large")[0][0] == "solin#",
                   None, "fresh Terminal using the saved Large font")
        stty(16, 53, "large")
        command("/font-probe scroll")
        tail = (TERM[0], TERM[1] + 12 * 16)
        wait_frame(v, lambda: frame_text(v, origin=tail, rows=3, columns=7, size="large")[0] ==
                   [f"line {number}" for number in range(LAST_SCROLL_LINE - 2, LAST_SCROLL_LINE + 1)],
                   evidence("reopened-large-scroll"), "scrolling after launching directly in Large")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--screenshots", type=Path)
    parser.add_argument("--variant", choices=("factory", "guest-built"))
    args = parser.parse_args()
    if args.screenshots:
        args.screenshots.mkdir(parents=True, exist_ok=True)
    for label in (args.variant,) if args.variant else ("factory", "guest-built"):
        with volume() as disk:
            subprocess.run(["make", "install-htop", "install-xterm", "SOLIN_VOLUME=" + disk],
                           cwd=ROOT, check=True)
            if label == "guest-built":
                build_guest(disk)
            exercise(disk, args.screenshots, label)


if __name__ == "__main__":
    main()
