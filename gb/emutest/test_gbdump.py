"""Run gbdump in PyBoy on test cartridges and dump them through the picture, like the GameCube will.

The test cartridge is the gbdump program itself (first 4 KB) followed by random bytes,
with the header set per case. The dump must equal the file byte for byte. Like the GameCube, the test
holds the buttons for each block that came in (GB_KEY_HAVE in source/gbkeys.h), so the next one comes at once;
two more runs read without them and with pieces of the picture lost.
Usage: venv/bin/python test_gbdump.py gbdump.gbc [--player] [case name ...]
"""
import io, random, sys, time
import numpy as np
from pyboy import PyBoy
from gbdecode import decode_stream, Collector, info_fields

KEYS = ["right", "left", "up", "down", "a", "b", "select", "start"]   # bit 0..7


def have_keys(seq):
    """GB_KEY_HAVE(seq) (source/gbkeys.h) as the harness' key bits: the GameCube has block seq."""
    return (8 | seq & 3 | seq >> 13 & 4) << 4


def make_rom(prog, ctype, romc, ramc, seed):
    rnd = random.Random(seed)
    size = 0x8000 << romc
    rom = bytearray(rnd.randbytes(size))
    rom[:0x1000] = prog[:0x1000]
    rom[0x143] = 0xC0
    rom[0x147], rom[0x148], rom[0x149] = ctype, romc, ramc
    x = 0
    for m in range(0x134, 0x14D):
        x = (x - rom[m] - 1) & 0xFF
    rom[0x14D] = x
    return bytes(rom)


class Console:
    player = None    # (shift, loss): simulate the Game Boy Player picture register
    have = True      # hold the buttons for each block that came in, as the GameCube does

    def __init__(self, rom, ram):
        self.pb = PyBoy(io.BytesIO(rom), window="null", cgb=True, sound_emulated=False,
                        ram_file=io.BytesIO(ram) if ram else None)
        self.pb.set_emulation_speed(0)
        self.keys = 0
        self.col = Collector()
        self.frames = 0
        self.rnd = random.Random(7)

    def set_keys(self, k):
        for bit, name in enumerate(KEYS):
            was, now = self.keys >> bit & 1, k >> bit & 1
            if now and not was:
                self.pb.button_press(name)
            elif was and not now:
                self.pb.button_release(name)
        self.keys = k

    def frame(self):
        self.pb.tick()
        self.frames += 1
        scr = self.pb.screen.ndarray.astype("uint32")
        gb = scr[:, :, 0] << 16 | scr[:, :, 1] << 8 | scr[:, :, 2]
        if not self.player:
            pieces = [gb.ravel().tolist()]
        else:
            shift, loss = self.player
            gba = np.zeros((160, 240), dtype="uint32")      # black border, picture at 40,8
            gba[8:152, 40:200] = gb
            flat = np.roll(gba.ravel(), -shift)
            pieces, tail = [], []
            self.drops = [self.rnd.random() < loss for _ in range(40)]
            for k in range(40):                              # 4 lines of 240 pixels per piece
                if self.drops[k]:
                    tail = []
                    continue
                cur = flat[k * 960:(k + 1) * 960].tolist()
                pieces.append(tail + cur)
                tail = cur[-160:]
        for px in pieces:
            for y, seq, data in decode_stream(px):
                self.col.add(y, seq, data)

    def collect(self, rom_len, ram_len, limit=400000):
        """Watch the carousel until every ROM block and save block came in once."""
        rom, ram = {}, {}
        nrom, nram = rom_len // 2048, (ram_len + 2047) // 2048
        while self.frames < limit and (len(rom) < nrom or len(ram) < nram):
            self.frame()
            for seq, block, info in self.col.complete():
                if seq == 0xFFFF:
                    if self.have:
                        self.set_keys(0)
                    continue
                if self.have:
                    self.set_keys(have_keys(seq))
                (ram if seq & 0x8000 else rom)[seq & 0x7FFF] = block
        got_rom = b"".join(rom.get(i, b"") for i in range(nrom))
        got_ram = b"".join(ram.get(i, b"") for i in range(nram))[:ram_len]
        return got_rom, got_ram


CASES = [  # name, type, rom size code, ram size code
    ("rom only 32K", 0x00, 0, 0),
    ("MBC1 2M + 32K RAM", 0x03, 6, 3),
    ("MBC2 256K", 0x06, 3, 0),
    ("MBC3 2M + 32K RAM", 0x13, 6, 3),
    ("MBC5 4M + 128K RAM", 0x1B, 7, 4),
]
RAM_BYTES = {0: 0, 1: 0x800, 2: 0x2000, 3: 0x8000, 4: 0x20000, 5: 0x10000}


RUNS = [(case, True, None) for case in CASES] + [
    (CASES[0], False, None),            # no buttons: every block stays up its full time
    (CASES[2], True, (58, 0.35)),       # pieces lost: the buttons come only for blocks that came in whole
]


def main():
    prog = open(sys.argv[1], "rb").read()
    only = [a for a in sys.argv[2:] if a != "--player"]
    bad = 0
    for (name, ctype, romc, ramc), have, player in RUNS:
        if only and not any(o in name for o in only):
            continue
        i = CASES.index((name, ctype, romc, ramc))
        rom = make_rom(prog, ctype, romc, ramc, i)
        nram = 512 if ctype in (5, 6) else RAM_BYTES[ramc]
        ram = random.Random(100 + i).randbytes(max(nram, 0x2000) if nram else 0)
        if ctype in (5, 6):
            ram = bytes(v | 0xF0 for v in ram)
        Console.have = have
        Console.player = (58, 0.35) if "--player" in sys.argv else player
        name += ("" if have else ", no buttons") + (", pieces lost" if Console.player else "")
        c = Console(rom, ram)
        t = time.time()
        got, gr = c.collect(len(rom), nram)
        exp = ram[:nram]
        if ctype in (5, 6):
            gr, exp = bytes(v & 0x0F for v in gr), bytes(v & 0x0F for v in exp)
        ok = got == rom and gr == exp
        bad += not ok
        print(f"{name}: ROM {'OK' if got == rom else 'DIFFERENT'}, RAM {nram} bytes {'OK' if gr == exp else 'DIFFERENT'},"
              f" {c.frames} frames ({c.frames / 59.7:.0f} s on hardware), {time.time() - t:.1f} s here", flush=True)
        c.pb.stop(save=False)
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
