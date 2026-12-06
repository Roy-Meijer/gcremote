"""Writes a save into a test cartridge in PyBoy through the keys, like the GameCube will, and reads it back
through the pictures. Usage: venv/bin/python test_gbwrite.py gbdump.gbc [case words...]

GameCube key register: bit 0-3 = A B Select Start (the data nibble), bit 4-7 = Right Left Up Down.
The Game Boy sees buttons << 4 | directions. Trigger: key register $A5. Each step: clock (bit 4) toggles,
data nibble in bits 0-3. Stream: $F ... $5 $A $3 $C, block, ~block, n, ~n, n * 16 bytes (high nibble first).
"""
import io, random, sys, time
from test_gbdump import Console, make_rom, RAM_BYTES, have_keys

TRIGGER = 0xA5
PREAMBLE = 24


def harness_keys(k):
    """GameCube register -> the harness' key bits (right left up down a b select start)."""
    return (k >> 4 | k << 4) & 0xFF


def step(c, k, render=False):
    c.set_keys(harness_keys(k))
    c.pb.tick(1, render)
    c.frames += 1


def watch(c, pred, limit):
    """Run frames until pred(info) is true for a finished picture; the info bytes, or None."""
    for _ in range(limit):
        c.frame()
        for seq, block, info in c.col.complete():
            if pred(seq, block, info):
                return info
    return None


def nibbles(block, data):
    n16 = len(data) // 16
    out = [0xF] * PREAMBLE + [0x5, 0xA, 0x3, 0xC]
    for b in [block, block ^ 0xFF, n16, n16 ^ 0xFF] + list(data):
        out += [b >> 4, b & 15]
    return out


def send(c, seq_nibbles):
    clk = 0
    for nib in seq_nibbles:
        clk ^= 1
        step(c, clk << 4 | nib)
    step(c, 0)


def write_block(c, blk, data, ask=True, cut=None, verbose=False):
    """True when the Game Boy says it wrote block blk. cut: stop sending after that many nibbles."""
    if ask:
        c.set_keys(harness_keys(TRIGGER))
        info = watch(c, lambda s, b, i: s == 0xFFFF and i[2] == 7, 900)
        if info is None:
            return False
        for _ in range(12):                                   # the picture stays up a few frames
            step(c, TRIGGER, render=True)
    seq = nibbles(blk, data)
    if cut is not None:
        seq = seq[:cut]
    send(c, seq)
    info = watch(c, lambda s, b, i: s == 0xFFFF and i[2] in (8, 9), 700)
    if verbose:
        print("   state", None if info is None else info[2], "block", None if info is None else info[15])
    return info is not None and info[2] == 8 and info[15] == blk


def read_save(c, nblocks, limit=60000):
    """The save as the pictures show it now, from a fresh pass; the buttons say each block came in, as the GameCube does."""
    c.col.lines.clear()
    got = {}
    for _ in range(limit):
        c.frame()
        for seq, block, info in c.col.complete():
            c.set_keys(0 if seq == 0xFFFF else have_keys(seq))
            if seq != 0xFFFF and seq & 0x8000 and info[2] == 3:
                got[seq & 0x7FFF] = block
        if len(got) >= nblocks:
            break
    return b"".join(got.get(i, b"?" * 2048) for i in range(nblocks))


CASES = [  # name, type, rom size code, ram size code
    ("MBC1 64K + 2K RAM", 0x03, 1, 1),
    ("MBC1 64K + 8K RAM", 0x03, 1, 2),
    ("MBC1 64K + 32K RAM", 0x03, 1, 3),
    ("MBC2 64K", 0x06, 1, 0),
    ("MBC3 64K + 32K RAM", 0x13, 1, 3),
    ("MBC5 64K + 128K RAM", 0x1B, 1, 4),
]


def main():
    prog = open(sys.argv[1], "rb").read()
    only = sys.argv[2:]
    bad = 0
    for i, (name, ctype, romc, ramc) in enumerate(CASES):
        if only and not any(o in name for o in only):
            continue
        rom = make_rom(prog, ctype, romc, ramc, 50 + i)
        mbc2 = ctype in (5, 6)
        nram = 512 if mbc2 else RAM_BYTES[ramc]
        nblocks = (nram + 2047) // 2048
        ram = random.Random(300 + i).randbytes(max(nram, 0x2000))
        if mbc2:
            ram = bytes(v | 0xF0 for v in ram)
        new = random.Random(900 + i).randbytes(nram)
        if mbc2:
            new = bytes(v & 0x0F | 0xF0 for v in new)
        c = Console(rom, ram)
        t = time.time()
        before = read_save(c, nblocks)[:nram]
        ok_before = before == ram[:nram] if not mbc2 else bytes(v & 15 for v in before) == bytes(v & 15 for v in ram[:nram])
        okw = True
        for blk in range(nblocks):
            part = new[blk * 2048:(blk + 1) * 2048]
            part = part + bytes(16 - len(part) % 16) if len(part) % 16 else part
            okw &= write_block(c, blk, part)
        after = read_save(c, nblocks)[:nram]
        want = new if not mbc2 else bytes(v & 15 for v in new)
        got = after if not mbc2 else bytes(v & 15 for v in after)
        same = got == want
        bad += not (ok_before and okw and same)
        print(f"{name}: before {'OK' if ok_before else 'WRONG'}, writes {'acked' if okw else 'NOT acked'}, "
              f"readback {'OK' if same else 'DIFFERENT'} ({nram} bytes, {nblocks} blocks), {c.frames} frames, {time.time() - t:.0f} s here", flush=True)
        c.pb.stop(save=False)
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
