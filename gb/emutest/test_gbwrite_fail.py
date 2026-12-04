"""The write channel when things go wrong: nothing may be written that was not asked for, and the Game Boy
must always come back to its pictures. Usage: venv/bin/python test_gbwrite_fail.py gbdump.gbc"""
import random, sys, time
from test_gbdump import Console, make_rom
from test_gbwrite import (TRIGGER, harness_keys, step, watch, nibbles, send, write_block, read_save)


def ask(c):
    """Hold the trigger until the Game Boy says it listens (state 7)."""
    c.set_keys(harness_keys(TRIGGER))
    info = watch(c, lambda s, b, i: s == 0xFFFF and i[2] == 7, 900)
    for _ in range(12):
        step(c, TRIGGER, render=True)
    return info is not None


def state_after(c, limit=1200):
    info = watch(c, lambda s, b, i: s == 0xFFFF and i[2] in (8, 9), limit)
    return None if info is None else (info[2], info[15])


def alive(c):
    """Are the save pictures coming again?"""
    return read_save(c, 1, limit=4000)[:4] != b"????"


def main():
    prog = open(sys.argv[1], "rb").read()
    rom = make_rom(prog, 0x03, 1, 1, 77)                      # MBC1, 2 KB save
    ram = random.Random(5).randbytes(0x2000)
    new = random.Random(6).randbytes(2048)
    bad = 0

    def check(name, ok, detail=""):
        nonlocal bad
        bad += not ok
        print(("ok    " if ok else "FAIL  ") + name + (" " + str(detail) if detail and not ok else ""), flush=True)

    c = Console(rom, ram)
    base = read_save(c, 1)
    check("start: the save reads as it is", base == ram[:2048])

    # 1. a broken header (the complement is wrong): not accepted, and a good stream right after it is
    assert ask(c)
    seq = nibbles(0, new)
    seq[24 + 4 + 3] ^= 0x5                                    # damage ~block
    send(c, seq)
    for _ in range(3):                                         # the Game Boy waits for the sync word again
        step(c, 0, render=True)
    send(c, nibbles(0, new))
    check("bad header: then a good block is written", state_after(c) == (8, 0))
    check("bad header: the save is the new one", read_save(c, 1) == new)

    # 2. a block that does not exist (the cartridge has one)
    old = read_save(c, 1)
    assert ask(c)
    send(c, nibbles(5, bytes(2048)))
    st = state_after(c, 2500)
    check("block 5 of a 1 block save: refused (the Game Boy gives up)", st is not None and st[0] == 9, st)
    check("block 5: the save is unchanged", read_save(c, 1) == old)

    # 3. a length of 0 and of more than 2 KB
    for n16, label in ((0, "length 0"), (129, "length 2064")):
        assert ask(c)
        out = [0xF] * 24 + [0x5, 0xA, 0x3, 0xC]
        for b in [0, 0xFF, n16, n16 ^ 0xFF]:
            out += [b >> 4, b & 15]
        send(c, out + [0xA] * 64)
        st = state_after(c, 2500)
        check(label + ": refused", st is not None and st[0] == 9, st)
        check(label + ": the save is unchanged", read_save(c, 1) == old)

    # 4. the stream stops half way: the Game Boy gives up (state 9); a full block then repairs it
    assert ask(c)
    seq = nibbles(0, new[::-1])
    send(c, seq[:len(seq) // 2])
    st = state_after(c, 2500)
    check("a stream that stops: state 9", st is not None and st[0] == 9, st)
    check("a stream that stops: the pictures come back", alive(c))
    check("a stream that stops: the save is half new, half old", read_save(c, 1) != old)
    check("a full block afterwards repairs it", write_block(c, 0, new) and read_save(c, 1) == new)

    # 5. the trigger and then nothing
    assert ask(c)
    c.set_keys(0)
    st = state_after(c, 3000)
    check("the trigger with nothing after it: state 9", st is not None and st[0] == 9, st)
    check("the trigger with nothing: the save is unchanged", read_save(c, 1) == new)

    # 6. a damaged length complement
    assert ask(c)
    seq = nibbles(0, bytes(2048))
    seq[24 + 4 + 6] ^= 0x3
    send(c, seq)
    for _ in range(3):
        step(c, 0, render=True)
    send(c, nibbles(0, new))
    check("bad length complement: refused, then a good block is written", state_after(c) == (8, 0) and read_save(c, 1) == new)
    c.pb.stop(save=False)

    # 7. a cartridge without save RAM: nothing to write
    rom0 = make_rom(prog, 0x00, 0, 0, 78)
    c = Console(rom0, b"")
    assert ask(c)
    send(c, nibbles(0, bytes(2048)))
    st = state_after(c, 3000)
    check("no save RAM: refused", st is not None and st[0] == 9, st)
    c.pb.stop(save=False)
    print("failures:", bad)
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
