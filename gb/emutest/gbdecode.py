"""Decode gbdump picture lines from a stream of pixel values (any hashable colour value).

A line is 160 pixels: 8 ruler pixels (colours 0 0 2 2 1 1 3 3), then 19 tiles of 8 pixels.
Its 40 bytes: $0F $33, y, seq lo, seq hi, 32 data bytes, sum1, sum2, ~y.
"""

LINE_PX = 160


def block_sums(block):
    """The reader's check of a block: s1 += byte, s2 += s1, 16 bits each."""
    s1 = s2 = 0
    for v in block:
        s1 = (s1 + v) & 0xFFFF
        s2 = (s2 + s1) & 0xFFFF
    return s1 | s2 << 16


def line_ok(b):
    if b[0] != 0x0F or b[1] != 0x33 or b[39] != (~b[2] & 0xFF) or b[2] >= 144:
        return False
    s1 = s2 = 0
    for v in b[2:37]:
        s1 = (s1 + v) & 0xFF
        s2 = (s2 + s1) & 0xFF
    return b[37] == s1 and b[38] == s2


def decode_at(px, i):
    c = px[i:i + 8]
    if not (c[0] == c[1] and c[2] == c[3] and c[4] == c[5] and c[6] == c[7]):
        return None
    if len({c[0], c[2], c[4], c[6]}) != 4:
        return None
    idx = {c[0]: 0, c[4]: 1, c[2]: 2, c[6]: 3}
    b = bytearray(40)
    for t in range(20):
        lo = hi = 0
        for x in range(8):
            v = idx.get(px[i + t * 8 + x])
            if v is None:
                return None
            lo = (lo << 1) | (v & 1)
            hi = (hi << 1) | (v >> 1)
        b[2 * t], b[2 * t + 1] = lo, hi
    return b if line_ok(b) else None


def decode_stream(px):
    """Yield (y, seq, 32 data bytes) for every valid line in px."""
    i, n = 0, len(px) - LINE_PX
    while i <= n:
        if px[i] != px[i + 1] or px[i] == px[i + 2]:
            i += 1
            continue
        b = decode_at(px, i)
        if b is None:
            i += 1
            continue
        yield b[2], b[3] | b[4] << 8, bytes(b[5:37])
        i += LINE_PX


class Collector:
    """Gather lines per seq until all 72 are there."""

    def __init__(self):
        self.lines = {}

    def add(self, y, seq, data):
        self.lines.setdefault(seq, {})[y] = data

    def frame(self, seq):
        """(block, info) once complete and consistent, else None. Lines 0-63 block, 64-71 info."""
        got = self.lines.get(seq, {})
        if any(y not in got for y in range(72)):
            return None
        block = b"".join(got[y] for y in range(64))
        info = b"".join(got[y] for y in range(64, 72))
        if info[0] != ord("G") or info[1] != 6 or (info[4] | info[5] << 8) != seq:
            return None
        if seq != 0xFFFF and block_sums(block) != int.from_bytes(info[8:12], "little"):
            return None
        return block, info

    def complete(self):
        """[(seq, block, info)] for every finished picture; those are dropped."""
        out = []
        for seq in list(self.lines):
            f = self.frame(seq)
            if f:
                out.append((seq,) + f)
                self.drop(seq)
        return out

    def drop(self, seq):
        self.lines.pop(seq, None)


def info_fields(info):
    """state: 0 no cartridge, 1 cartridge seen, 2 ROM, 3 save RAM. seq $8000+n = save block n."""
    return {
        "state": info[2], "pass": info[3], "seq": info[4] | info[5] << 8,
        "left": info[6] | info[7] << 8, "sums": int.from_bytes(info[8:12], "little"), "romc": info[12], "ramc": info[13], "present": info[14],
        "header": info[16:96],
    }
