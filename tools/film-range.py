#!/usr/bin/env python3
"""Serve one configured MP4 to one QEMU guestfwd connection on stdin/stdout."""

import os
import re
import stat
import sys


def reply(output, status, headers=()):
    output.write(f"HTTP/1.0 {status}\r\nConnection: close\r\n".encode("ascii"))
    for name, value in headers:
        output.write(f"{name}: {value}\r\n".encode("ascii"))
    output.write(b"\r\n")
    output.flush()


def serve(path, request, output):
    line = request.readline(2049).rstrip(b"\r\n")
    match = re.fullmatch(rb"(GET|HEAD) /film\.mp4 HTTP/1\.[01]", line)
    if not match:
        reply(output, "404 Not Found", [("Content-Length", 0)])
        return
    range_header = None
    bytes_read = len(line)
    while True:
        line = request.readline(2049)
        bytes_read += len(line)
        if not line.endswith(b"\r\n") or len(line) > 2048 or bytes_read > 8192:
            reply(output, "400 Bad Request", [("Content-Length", 0)])
            return
        if line == b"\r\n":
            break
        name, sep, value = line.partition(b":")
        if not sep or (name.lower() == b"range" and range_header is not None):
            reply(output, "400 Bad Request", [("Content-Length", 0)])
            return
        if name.lower() == b"range":
            range_header = re.fullmatch(rb"bytes=([0-9]{1,19})-([0-9]{0,19})", value.strip())
            if not range_header:
                reply(output, "400 Bad Request", [("Content-Length", 0)])
                return
    with open(path, "rb") as media:
        info = os.fstat(media.fileno())
        if not stat.S_ISREG(info.st_mode):
            reply(output, "404 Not Found", [("Content-Length", 0)])
            return
        start, end = 0, info.st_size - 1
        if range_header:
            start = int(range_header[1])
            if range_header[2]:
                end = min(end, int(range_header[2]))
            if start > end:
                reply(output, "416 Range Not Satisfiable",
                      [("Content-Range", f"bytes */{info.st_size}"), ("Content-Length", 0)])
                return
        remaining = end - start + 1
        headers = [("Accept-Ranges", "bytes"), ("Content-Type", "video/mp4"),
                   ("Content-Length", remaining)]
        if range_header:
            headers.append(("Content-Range", f"bytes {start}-{end}/{info.st_size}"))
        reply(output, "206 Partial Content" if range_header else "200 OK", headers)
        if match[1] == b"HEAD":
            return
        media.seek(start)
        while remaining:
            chunk = media.read(min(remaining, 64 * 1024))
            if not chunk:
                return
            output.write(chunk)
            remaining -= len(chunk)
        output.flush()


if __name__ == "__main__":
    try:
        serve(sys.argv[1], sys.stdin.buffer, sys.stdout.buffer)
    except (BrokenPipeError, ConnectionResetError):
        # A seek or movie close abandons the current range.
        os._exit(0)
