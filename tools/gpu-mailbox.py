"""Pump per-process byte streams between private QEMU RAM and the Metal worker."""
import ctypes
import json
import mmap
import socket
import struct
import sys
import time
from pathlib import Path

AREA, FIRST, RING, HEADER, SLOTS = 4 << 20, 4096, 1 << 17, 64, 11
MASK = 0xffffffff
COMPOSITOR = 1 << 30  # High bit 31 is reserved for stream failure.
# Pair release/acquire publication with the guest's barriers. These counters
# are naturally aligned 32-bit integers in RAM shared with another process.
atomic = ctypes.CDLL("libatomic.so.1")
load = atomic.__atomic_load_4
load.argtypes = [ctypes.c_void_p, ctypes.c_int]
load.restype = ctypes.c_uint32
store = atomic.__atomic_store_4
store.argtypes = [ctypes.c_void_p, ctypes.c_uint32, ctypes.c_int]
store.restype = None


class Channel:
    def __init__(self, area, address, index, endpoint):
        self.area = area
        self.offset = FIRST + index * (HEADER + 2 * RING)
        self.header = address + self.offset
        self.endpoint = endpoint
        self.generation = 0
        self.sock = None

    def change(self, generation):
        if self.sock:
            self.sock.close()
            self.sock = None
        self.generation = generation
        if generation:
            self.sock = socket.create_connection(("host.docker.internal", self.endpoint["port"]), timeout=3)
            self.sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            compositor = int(bool(generation & COMPOSITOR))
            self.sock.sendall((self.endpoint["token"] + "\n").encode() +
                              struct.pack("<4sII", b"SGM1", generation, compositor))
            self.sock.setblocking(False)
            store(self.header + 12, 0, 3)  # tx_read
            store(self.header + 16, 0, 3)  # rx_write
        store(self.header + 4, generation, 3)

    def pump(self):
        generation = load(self.header, 2)
        try:
            if generation != self.generation:
                self.change(generation)
            if not self.sock:
                return False
            tx_read = load(self.header + 12, 2)
            waiting = (load(self.header + 8, 2) - tx_read) & MASK
            rx_write = load(self.header + 16, 2)
            received = (rx_write - load(self.header + 20, 2)) & MASK
            if max(waiting, received) > RING:
                raise OSError("bad ring index")
            sent = size = 0
            start = tx_read % RING
            if waiting:
                length = min(waiting, RING - start)
                at = self.offset + HEADER + start
                try:
                    sent = self.sock.send(self.area[at:at + length])
                except BlockingIOError:
                    pass
                store(self.header + 12, (tx_read + sent) & MASK, 3)
            start = rx_write % RING
            free = min(RING - received, RING - start)
            if free:
                try:
                    pixels = self.sock.recv(free)
                    if not pixels:
                        raise ConnectionError("Metal worker closed")
                    size = len(pixels)
                    at = self.offset + HEADER + RING + start
                    self.area[at:at + size] = pixels
                    store(self.header + 16, (rx_write + size) & MASK, 3)
                except BlockingIOError:
                    pass
            return sent or size
        except OSError:
            if self.sock:
                self.sock.close()
                self.sock = None
            store(self.header + 4, generation | 0x80000000, 3)
            return False


def main():
    ram = Path(sys.argv[1])
    offset = ram.stat().st_size - AREA
    with ram.open("r+b") as f, mmap.mmap(f.fileno(), AREA, offset=offset) as area:
        if sys.argv[2] == "init":
            struct.pack_into("<III", area, 0, 0x31555047, RING, SLOTS)
            return
        endpoint = json.loads(Path("/run/solin-metal.json").read_text())
        address = ctypes.addressof(ctypes.c_char.from_buffer(area))
        channels = [Channel(area, address, index, endpoint) for index in range(SLOTS)]
        while True:
            busy = False
            for channel in channels:
                busy = channel.pump() or busy
            if not busy:
                time.sleep(0.0004 if any(c.sock for c in channels) else 0.008)


if __name__ == "__main__":
    main()
