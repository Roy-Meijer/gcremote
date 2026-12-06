"""Writes saves into test cartridges with the key stream of the console's own encoder (source/gbkeys.h),
the way gbplink.c sends it, and reads them back; then asks for blocks (seek) and checks the reader goes on from
them, and reads a whole cartridge with the GameCube away for 10 s, with and without asking for the blocks it missed.
Usage: python test_gbwrite_c.py gbdump.gbc [case words...]"""
import os, random, subprocess, sys, tempfile
from test_gbdump import Console, make_rom, RAM_BYTES, have_keys
from test_gbwrite import TRIGGER, harness_keys, step, watch, read_save

CASES = [("MBC1 64K + 8K RAM", 0x03, 1, 2), ("MBC2 64K", 0x06, 1, 0), ("MBC5 64K + 32K RAM", 0x1B, 1, 3)]


def expect(want, nrom, nsave):
    """The first two blocks shown after asking for want; None when it is no block of the cartridge (ignored)."""
    if want & 0x8000:
        n = want & 0x7FFF
        return None if n >= nsave else [want, want + 1] if n + 1 < nsave else [want, 0]
    return None if want >= nrom else [want, want + 1] if want + 1 < nrom else [want, 0x8000 if nsave else 0]


def ask(c, exe, want):
    """Asks for block want with the console's encoder, as gbplink.c gb_seek does."""
    c.set_keys(harness_keys(TRIGGER))
    if watch(c, lambda s, b, inf: s == 0xFFFF and inf[2] == 7, 900) is None:
        return False
    stream = subprocess.run([exe, "seek", str(want)], capture_output=True, check=True).stdout
    lead = next(i for i, k in enumerate(stream) if k & 15 != 15)
    for k in stream[max(0, lead - 30):]:                     # here a step is a frame, on the console 300 us: 30 steps of the
        step(c, k)                                          # preamble outlast the ready picture (20 steps) as 1500 do there
    step(c, 0)
    return True


def seek_target(got, nrom, nsave, shown, ahead=16):
    """gbpl_seek_target (source/gbplink.h) on the seqs in got; shown is a seq."""
    total = nrom + nsave
    place = (shown & 0x7FFF) if shown & 0x8000 else nsave + shown
    for d in range(1, total):
        pos = (place + d) % total
        seq = 0x8000 | pos if pos < nsave else pos - nsave
        if seq not in got:
            return seq if d > ahead else None
    return None


def read_away(c, exe, rom, ram, away_at, away, use_seek, limit=60000):
    """The whole cartridge as gbplink.c collects it, with the GameCube away (no pictures taken, the buttons as they
    were) for away frames once away_at blocks are in; with use_seek, asks for the next block still needed as gb_work
    does. -> frames, the cartridge read right"""
    nrom, nsave = len(rom) // 2048, (len(ram) + 2047) // 2048
    got, start = {}, c.frames
    while len(got) < nrom + nsave and c.frames - start < limit:
        if away and len(got) >= away_at:
            for _ in range(away):
                c.pb.tick()
                c.frames += 1
            away = 0
            c.col.lines.clear()
        c.frame()
        for s, b, inf in c.col.complete():
            if s == 0xFFFF:
                c.set_keys(0)
                continue
            c.set_keys(have_keys(s))
            new = s not in got
            got[s] = b
            want = None if new or not use_seek else seek_target(got, nrom, nsave, s)
            if want is not None:
                ask(c, exe, want)
                c.col.lines.clear()
                break
    rom_ok = b"".join(got.get(i, b"") for i in range(nrom)) == rom
    ram_ok = b"".join(got.get(0x8000 | i, b"") for i in range(nsave))[:len(ram)] == ram
    return c.frames - start, rom_ok and ram_ok


def seek(c, exe, want, n=3):
    """Asks for block want; the next n blocks the reader shows."""
    if not ask(c, exe, want):
        return []
    shown = []
    c.col.lines.clear()
    for _ in range(3000):
        c.frame()
        for s, b, inf in c.col.complete():
            if s != 0xFFFF and (not shown or shown[-1] != s):
                shown.append(s)
                c.set_keys(have_keys(s))
        if len(shown) >= n:
            break
    return shown


def main():
    prog = open(sys.argv[1], "rb").read()
    here = os.path.dirname(os.path.abspath(__file__))
    exe = os.path.join(tempfile.mkdtemp(), "gbkeys_dump")
    subprocess.run(["gcc", "-O1", "-Wall", "-o", exe, os.path.join(here, "gbkeys_dump.c")], check=True)
    only = sys.argv[2:]
    bad = 0
    for i, (name, ctype, romc, ramc) in enumerate(CASES):
        if only and not any(o in name for o in only):
            continue
        mbc2 = ctype in (5, 6)
        nram = 512 if mbc2 else RAM_BYTES[ramc]
        nblocks = (nram + 2047) // 2048
        ram = random.Random(400 + i).randbytes(max(nram, 0x2000))
        new = random.Random(800 + i).randbytes(nram)
        c = Console(make_rom(prog, ctype, romc, ramc, 70 + i), ram)
        read_save(c, nblocks)
        ok = True
        for blk in range(nblocks):
            part = new[blk * 2048:(blk + 1) * 2048]
            c.set_keys(harness_keys(TRIGGER))
            if watch(c, lambda s, b, inf: s == 0xFFFF and inf[2] == 7, 900) is None:
                ok = False
                break
            stream = subprocess.run([exe, str(blk)], input=part, capture_output=True, check=True).stdout
            for k in stream:
                step(c, k)
            step(c, 0)
            info = watch(c, lambda s, b, inf: s == 0xFFFF and inf[2] in (8, 9), 700)
            ok &= info is not None and info[2] == 8 and info[15] == blk
        got = read_save(c, nblocks)[:nram]
        want = new if not mbc2 else bytes(v & 15 for v in new)
        got = got if not mbc2 else bytes(v & 15 for v in got)
        same = got == want
        bad += not (ok and same)
        print(f"{name}: encoder stream acked {ok}, readback {'OK' if same else 'DIFFERENT'} ({nram} bytes)", flush=True)
        nrom = (0x8000 << romc) // 2048
        asks = [nrom - 3, 5, 0x8000 + nblocks - 1, nrom, 0x8000 + nblocks]   # the last two are no blocks of it
        for want in asks:
            shown = seek(c, exe, want)
            exp = expect(want, nrom, nblocks)
            fine = len(shown) == 3 and (shown[:2] == exp if exp else want not in shown)
            bad += not fine
            print(f"{name}: ask for block {want:#06x}: then {[hex(s) for s in shown]} {'OK' if fine else 'WRONG'}", flush=True)
        c.pb.stop(save=False)
    if not only or any(o in "away" for o in only):              # MBC1 256K + 8K: 132 blocks, one pass about 15 s
        rom = make_rom(prog, 0x03, 3, 2, 90)
        ram = random.Random(91).randbytes(0x2000)
        res = []
        for use_seek in (False, True):
            c = Console(rom, ram)
            res.append(read_away(c, exe, rom, ram, 40, 600, use_seek))
            c.pb.stop(save=False)
        fine = res[0][1] and res[1][1] and res[1][0] < res[0][0]
        bad += not fine
        print(f"away 10 s: read in {res[0][0]} frames, asking for missed blocks {res[1][0]} frames,"
              f" both right: {res[0][1] and res[1][1]} {'OK' if fine else 'WRONG'}", flush=True)
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
