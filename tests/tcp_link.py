"""Private QEMU stream link for tests. Impair only the bulk-transfer connection."""
import selectors
import socket
import struct

BULK_PORT = 9100


def tcp_fields(frame):
    if frame[12:14] != b"\x08\x00":
        return None
    ip = frame[14:]
    if ip[9] != 6:
        return None
    tcp = ip[(ip[0] & 15) * 4:int.from_bytes(ip[2:4], "big")]
    pseudo = ip[12:20] + b"\0\x06" + len(tcp).to_bytes(2, "big")
    padded = pseudo + tcp + (b"\0" if len(tcp) % 2 else b"")
    total = sum(word for (word,) in struct.iter_unpack("!H", padded))
    while total >> 16:
        total = (total & 65535) + (total >> 16)
    assert total == 65535, "incorrect TCP checksum on the wire"
    src, dst, seq, ack = struct.unpack_from("!HHII", tcp)
    return src, dst, seq, ack, tcp[13], int.from_bytes(tcp[14:16], "big"), tcp[(tcp[12] >> 4) * 4:]


class Link:
    def __init__(self):
        self.lost_syn_ack = False
        self.lost_fin = False
        self.lost = None
        self.lost_ack = False
        self.multiple_in_flight = False
        self.copies = 0
        self.zero_window = False
        self.zero_ack = None
        self.lost_window_update = False
        self.saw_probe = False
        self.window_reopened = False
        self.hello = {True: bytearray(), False: bytearray()}

    def forward(self, frame, from_a):
        fields = tcp_fields(frame)
        if not fields:
            return True
        src, dst, seq, ack, flags, window, data = fields
        if 9000 in (src, dst) and data:
            # One hello plus its delimiter may cross segment boundaries.
            sample = self.hello[from_a]
            if len(sample) < 64:
                sample.extend(data)
                if b"hello from Solin\n" in sample:
                    print("wire hello", "A>B" if from_a else "B>A", flush=True)
        if not from_a and src == BULK_PORT and flags & 0x12 == 0x12 and not self.lost_syn_ack:
            self.lost_syn_ack = True
            print("dropped SYN-ACK", flush=True)
            return False
        if from_a and dst == BULK_PORT and flags & 1 and not self.lost_fin:
            self.lost_fin = True
            print("dropped FIN", flush=True)
            return False
        if from_a and dst == BULK_PORT and data:
            if (self.lost_window_update and len(data) == 1 and
                    (seq + 1) & 0xffffffff == self.zero_ack):
                self.saw_probe = True
                print("received window probe", flush=True)
            if self.lost is None:
                self.lost = seq, data
                print("dropped first data", flush=True)
                return False
            if (seq, data) == self.lost:
                self.copies += 1
                print("retransmission", self.copies, flush=True)
            elif not self.copies and not self.multiple_in_flight:
                self.multiple_in_flight = True
                print("multiple data segments in flight", flush=True)
        if not from_a and src == BULK_PORT and flags & 16:
            if (self.lost and not self.lost_ack and not data and
                    ack == (self.lost[0] + len(self.lost[1])) & 0xffffffff):
                self.lost_ack = True
                print("dropped first data ACK", flush=True)
                return False
            if window == 0 and not self.zero_window:
                self.zero_window = True
                self.zero_ack = ack
                print("zero receive window", flush=True)
            elif window and self.zero_window and not self.window_reopened:
                if not self.saw_probe:
                    self.lost_window_update = True
                    print("dropped window update", flush=True)
                    return False
                self.window_reopened = True
                print("receive window reopened", flush=True)
        return True


def read_exact(sock, size):
    parts = bytearray()
    while len(parts) < size:
        block = sock.recv(size - len(parts))
        if not block:
            raise EOFError
        parts.extend(block)
    return parts


def relay():
    link = Link()
    with socket.socket(socket.AF_UNIX) as upstream, socket.socket(socket.AF_UNIX) as listener:
        upstream.connect("/a/solin.sock")
        listener.bind("/b/solin.sock")
        listener.listen(1)
        downstream, _ = listener.accept()
        with downstream, selectors.DefaultSelector() as selector:
            selector.register(upstream, selectors.EVENT_READ, downstream)
            selector.register(downstream, selectors.EVENT_READ, upstream)
            while True:
                for key, _ in selector.select():
                    try:
                        header = read_exact(key.fileobj, 4)
                        size, = struct.unpack("!I", header)
                        assert 14 <= size <= 65535
                        frame = read_exact(key.fileobj, size)
                    except EOFError:
                        return
                    if link.forward(frame, key.fileobj is upstream):
                        key.data.sendall(header + frame)


if __name__ == "__main__":
    relay()
