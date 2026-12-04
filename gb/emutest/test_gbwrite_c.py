"""Writes saves into test cartridges with the key stream of the console's own encoder (source/gbkeys.h),
the way gbplink.c sends it, and reads them back. Usage: python test_gbwrite_c.py gbdump.gbc [case words...]"""
import os, random, subprocess, sys, tempfile
from test_gbdump import Console, make_rom, RAM_BYTES
from test_gbwrite import TRIGGER, harness_keys, step, watch, read_save

CASES = [("MBC1 64K + 8K RAM", 0x03, 1, 2), ("MBC2 64K", 0x06, 1, 0), ("MBC5 64K + 32K RAM", 0x1B, 1, 3)]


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
        c.pb.stop(save=False)
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
