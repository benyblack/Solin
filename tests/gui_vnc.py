"""Small RFB client for testing the same VNC display used by make gui."""
import socket
import struct
import time
import zlib
from pathlib import Path


class Screen:
    def __init__(self, port):
        self.socket = socket.create_connection(("127.0.0.1", port), timeout=5)
        try:
            self.reader = self.socket.makefile("rb")
            version = self.read(12)
            if version != b"RFB 003.008\n":
                raise ValueError(f"Unexpected VNC version {version!r}")
            self.socket.sendall(version)
            security = self.read(self.read(1)[0])
            assert 1 in security, security
            self.socket.sendall(b"\x01")
            assert self.read(4) == bytes(4)
            self.socket.sendall(b"\x01")  # Shared viewer.
            self.width, self.height = self.unpack(">HH")
            self.read(16)
            self.read(self.unpack(">I")[0])
            self.pixels = bytearray(self.width * self.height * 4)
            # Request uncompressed RGBX pixels and display-size notifications.
            self.socket.sendall(struct.pack(">BxxxBBBBHHHBBBxxx", 0, 32, 24, 0, 1,
                                            255, 255, 255, 0, 8, 16))
            self.socket.sendall(struct.pack(">BxHii", 2, 2, 0, -223))
        except BaseException:
            self.close()
            raise

    def close(self):
        self.reader.close()
        self.socket.close()

    def read(self, length):
        result = self.reader.read(length)
        if len(result) != length:
            raise EOFError("VNC disconnected")
        return result

    def unpack(self, fmt):
        return struct.unpack(fmt, self.read(struct.calcsize(fmt)))

    def capture(self, region=None):
        bounds = region if region is not None else (0, 0, self.width, self.height)
        self.socket.sendall(struct.pack(">BBHHHH", 3, 0, *bounds))
        while True:
            kind = self.read(1)[0]
            if kind == 2:  # Bell.
                continue
            if kind == 3:  # Clipboard update.
                self.read(3)
                self.read(self.unpack(">I")[0])
                continue
            assert kind == 0, f"Unexpected RFB message {kind}"
            break
        for _ in range(self.unpack(">xH")[0]):
            x, y, width, height, encoding = self.unpack(">HHHHi")
            if encoding == -223:
                self.width, self.height = width, height
                self.pixels = bytearray(width * height * 4)
                continue
            assert encoding == 0 and x + width <= self.width and y + height <= self.height
            for row in range(y, y + height):
                start = (row * self.width + x) * 4
                self.pixels[start:start + width * 4] = self.read(width * 4)

    def save(self, path):
        def chunk(name, data):
            return (struct.pack(">I", len(data)) + name + data +
                    struct.pack(">I", zlib.crc32(name + data)))
        rgb = bytearray()
        for row in range(self.height):
            pixels = self.pixels[row * self.width * 4:(row + 1) * self.width * 4]
            del pixels[3::4]
            rgb.extend(b"\x00" + pixels)
        header = struct.pack(">IIBBBBB", self.width, self.height, 8, 2, 0, 0, 0)
        Path(path).write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) +
                               chunk(b"IDAT", zlib.compress(rgb, 9)) + chunk(b"IEND", b""))

    def pointer(self, x, y, buttons=0):
        self.socket.sendall(struct.pack(">BBHH", 5, buttons, x, y))
        time.sleep(0.035)

    def click(self, x, y):
        for buttons in (0, 1, 0):
            self.pointer(x, y, buttons)

    def drag(self, start, end):
        self.pointer(*start)
        self.pointer(*start, buttons=1)
        self.pointer(*end, buttons=1)
        self.pointer(*end)

    def key_edge(self, symbol, pressed):
        self.socket.sendall(struct.pack(">BBxxI", 4, pressed, symbol))

    def key(self, symbol, shift=False, control=False, alt=False):
        modifiers = ([0xffe1] if shift else []) + ([0xffe3] if control else [])
        if alt:
            modifiers.append(0xffe9)
        for key, pressed in ([(m, 1) for m in modifiers] + [(symbol, 1), (symbol, 0)] +
                             [(m, 0) for m in reversed(modifiers)]):
            self.key_edge(key, pressed)
        time.sleep(0.035)

    def type_text(self, text):
        for ch in text:
            self.key(ord(ch), shift=ch.isupper() or ch in '~!@#$%^&*()_+{}|:"<>?')
