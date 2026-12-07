"""Connect Solin graphics sessions to independent native macOS Metal workers."""
import hmac
import json
from pathlib import Path
import secrets
import signal
import socket
import struct
import subprocess
import sys

MAX_FRAME_BYTES = 4096 * 4096 * 4
TRANSFER_BYTES = 64 * 1024
TRIANGLE_REPLY_BYTES = 8 + 96 * 96 * 4


def start_session(connection, worker, worker_args, token):
    with connection:
        connection.settimeout(3)
        # Consume exactly the token before handing the stream to the worker.
        try:
            with connection.makefile("rb", buffering=0) as stream:
                provided = stream.readline(66)
            if not hmac.compare_digest(provided, token):
                return None
        except OSError:
            return None

        connection.settimeout(None)
        connection.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        return subprocess.Popen([worker, *worker_args], stdin=connection, stdout=connection)


def serve(worker, settings, worker_args):
    token = secrets.token_hex(32)
    expected = (token + "\n").encode()
    stopping = False

    def stop(*_):
        nonlocal stopping
        stopping = True

    signal.signal(signal.SIGTERM, stop)
    signal.signal(signal.SIGINT, stop)
    children = []
    try:
        with socket.socket() as listener:
            listener.bind(("127.0.0.1", 0))
            listener.listen(16)
            listener.settimeout(0.25)
            pending = settings.with_suffix(".tmp")
            pending.write_text(json.dumps({"port": listener.getsockname()[1], "token": token}))
            pending.replace(settings)
            while not stopping:
                children = [child for child in children if child.poll() is None]
                try:
                    connection, _ = listener.accept()
                except socket.timeout:
                    continue
                if len(children) >= 16:
                    connection.close()
                    continue
                child = start_session(connection, worker, worker_args, expected)
                if child is not None:
                    children.append(child)
    finally:
        for child in children:
            child.terminate()
        for child in children:
            try:
                child.wait(timeout=1)
            except subprocess.TimeoutExpired:
                child.kill()
                child.wait()


def send_payload(source, host, count):
    while count:
        block = source.read(min(count, TRANSFER_BYTES))
        if not block:
            return False
        host.sendall(block)
        count -= len(block)
    return True


def receive_payload(host, output, count):
    while count:
        block = host.read1(min(count, TRANSFER_BYTES))
        if not block:
            return False
        output.write(block)
        output.flush()
        count -= len(block)
    return True


def relay(settings):
    # QEMU starts one relay per private guestfwd connection. Only one request
    # is outstanding, so the stream needs neither multiplexing nor frame queues.
    config = json.loads(settings.read_text())
    source, output = sys.stdin.buffer, sys.stdout.buffer
    with socket.create_connection(("host.docker.internal", config["port"]), timeout=8) as host:
        host.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        host.sendall((config["token"] + "\n").encode())
        with host.makefile("rb") as frames:
            while magic := source.read(4):
                if magic == b"SGT1":
                    rest = source.read(28)
                    if len(rest) != 28:
                        return
                    host.sendall(magic + rest)
                    if not receive_payload(frames, output, TRIANGLE_REPLY_BYTES):
                        return
                elif magic == b"SGX1":
                    rest = source.read(36)
                    if len(rest) != 36:
                        return
                    count = struct.unpack_from("<I", rest, 8)[0]
                    if count > MAX_FRAME_BYTES:
                        return
                    host.sendall(magic + rest)
                    if not send_payload(source, host, count):
                        return
                    reply = frames.read(20)
                    if len(reply) != 20 or reply[:4] != b"SGR1":
                        return
                    count = struct.unpack_from("<I", reply, 8)[0]
                    if count > MAX_FRAME_BYTES:
                        return
                    output.write(reply)
                    output.flush()
                    if not receive_payload(frames, output, count):
                        return
                else:
                    return


if __name__ == "__main__":
    if sys.argv[1] == "serve":
        serve(sys.argv[2], Path(sys.argv[3]), sys.argv[4:])
    else:
        relay(Path("/run/solin-metal.json"))
