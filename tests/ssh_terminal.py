"""Verify the guest's interactive SSH shell through a host OpenSSH client."""
import errno
import fcntl
import os
import pty
import re
import selectors
import signal
import struct
import subprocess
import termios
import time

from htop import XtermScreen, XtermStream, process_rows, selected


def interactive_ssh(command):
    """Run an SSH argv containing -tt and configured for key-only login."""
    master, slave = pty.openpty()
    screen = XtermScreen(80, 24)
    stream = XtermStream(screen)
    transcript = bytearray()

    def resize(rows, columns):
        fcntl.ioctl(master, termios.TIOCSWINSZ, struct.pack("HHHH", rows, columns, 0, 0))

    def wait_for(description, predicate=None):
        deadline = time.monotonic() + 15
        while time.monotonic() < deadline:
            if not selector.select(max(0, deadline - time.monotonic())):
                break
            try:
                output = os.read(master, 16384)
            except OSError as error:
                if error.errno != errno.EIO:
                    raise
                output = b""
            if not output:
                if predicate is None:
                    return
                break
            transcript.extend(output)
            stream.feed(output)
            if predicate is not None:
                result = predicate()
                if result:
                    return result
        raise AssertionError(f"{description}\n" + "\n".join(screen.display) +
                             f"\nTerminal output: {bytes(transcript[-3000:])!r}")

    def shell_pid():
        transcript.clear()
        # The command echo cannot match the marker because printf joins its pieces.
        os.write(master, b"printf '\\n%s%s\\n' SOLIN_SSH_SHELL_ \"$$\"\r")
        result = wait_for("SSH shell printed its PID",
                          lambda: re.search(rb"\nSOLIN_SSH_SHELL_(\d+)\r?\n", transcript))
        return int(result.group(1))

    def current_rows():
        return process_rows(screen)

    def shell_prompt():
        line = screen.display[screen.cursor.y]
        return line[:screen.cursor.x].endswith(("# ", "$ "))

    client = None
    try:
        resize(screen.lines, screen.columns)
        client = subprocess.Popen(command, stdin=slave, stdout=slave, stderr=slave,
                                  env={**os.environ, "TERM": "xterm-256color"})
        os.close(slave)
        slave = None
        with selectors.DefaultSelector() as selector:
            selector.register(master, selectors.EVENT_READ)
            wait_for("SSH opened an interactive shell", shell_prompt)
            pid = shell_pid()
            os.write(master, b"/bin/htop -d 2 -s PID\r")

            def htop_rows():
                rows = current_rows()
                visible = "\n".join(line for line, _ in rows.values())
                if pid in rows and re.search(r"\bhtop\b", visible) and selected(rows) is not None:
                    return rows

            wait_for("htop drew its initial process list and function keys",
                     lambda: htop_rows() and "F10" in screen.display[-1])

            screen.resize(lines=30, columns=96)
            resize(screen.lines, screen.columns)
            # The client's PTY is separate from the test runner's controlling tty.
            client.send_signal(signal.SIGWINCH)
            rows = wait_for("htop redrew its function keys on the resized bottom row",
                            lambda: htop_rows() if "F10" in screen.display[-1] else None)
            original = selected(rows)
            order = list(rows)
            assert order.index(original) + 1 < len(order), order
            below = order[order.index(original) + 1]
            os.write(master, b"\x1bOB")
            wait_for("Down selected the next PID", lambda: selected(current_rows()) == below)
            os.write(master, b"\x1bOA")
            wait_for("Up restored the previous PID", lambda: selected(current_rows()) == original)
            os.write(master, b"q")
            wait_for("htop quit and the shell prompted",
                     lambda: b"\x1b[?1049l" in transcript and shell_prompt())
            assert shell_pid() == pid, "htop did not return to the same SSH shell"
            transcript.clear()
            os.write(master, b"exit 0\r")
            wait_for("SSH closed after shell exit")
            assert client.wait(timeout=10) == 0, bytes(transcript)
    finally:
        try:
            if client is not None and client.poll() is None:
                client.kill()
                client.wait(timeout=5)
        finally:
            if slave is not None:
                os.close(slave)
            os.close(master)
