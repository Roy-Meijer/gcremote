#!/usr/bin/env python3
"""Memory card tests against the emulated card (fakecard.c). usage: test_memcard.py <run dir>"""
import devnames as D
import ftplib, io, os, struct, subprocess, sys, time
RUN = sys.argv[1]
BASE = int(os.environ.get("FTP_PORT", "2121"))
passes, fails = 0, []
def check(n, c, d=""):
    global passes
    if c: passes += 1
    else: fails.append(n); print("FAIL", n, repr(d)[:400])
def ftp():
    f = ftplib.FTP(); f.connect("127.0.0.1", BASE, timeout=30); f.login("a", "b"); return f
def names(f, p):
    l = []; f.retrlines("LIST " + p, l.append); return {x.split(None, 8)[8]: int(x.split()[4]) for x in l}
def saves(f, p):
    return {k: v for k, v in names(f, p).items() if k != "card.raw"}
def get(f, p):
    b = io.BytesIO(); f.retrbinary("RETR " + p, b.write); return b.getvalue()
def put(f, p, data):
    return f.storbinary("STOR " + p, io.BytesIO(data))
def ssh(cmd):
    p = subprocess.run(["ssh", "-p", str(BASE + 1), "-o", "UserKnownHostsFile=" + os.path.join(RUN, "kh_mc"), "-o", "StrictHostKeyChecking=accept-new",
                        "-o", "BatchMode=yes", "-o", "PubkeyAuthentication=no", "gc@127.0.0.1", cmd], capture_output=True, timeout=60)
    return p.stdout.decode(errors="replace")

def gci(game, maker, name, blocks, seed):
    h = bytearray(b"\xff" * 64)
    h[0:4] = game; h[4:6] = maker; h[6] = 0xFF; h[7] = 0x02
    h[8:40] = name.ljust(32, b"\0")
    struct.pack_into(">IIHHBBHHHI", h, 0x28, 123456789, 0x40, 0x5555, 0xAAAA, 0x04, 0, 17, blocks, 0xFFFF, 0x20)
    data = bytes((seed + i * 7) & 0xFF for i in range(blocks * 8192))
    return bytes(h) + data

# Dolphin's raw card format (GCMemcard.h): header, directory x2, block allocation table x2, data
def be16(b, o): return int.from_bytes(b[o:o + 2], "big")
def csum(b):
    c = i = 0
    for k in range(0, len(b), 2):
        v = be16(b, k); c = (c + v) & 0xFFFF; i = (i + (v ^ 0xFFFF)) & 0xFFFF
    return (0 if c == 0xFFFF else c).to_bytes(2, "big") + (0 if i == 0xFFFF else i).to_bytes(2, "big")
def read_raw(img):
    """problems found, and the saves as {Dolphin name: gci with first block 0}"""
    bad, out = [], {}
    n = len(img) // 8192
    blk = lambda i: img[i * 8192:(i + 1) * 8192]
    h = blk(0)
    if len(img) % 8192 or be16(h, 0x22) * 16 != n: bad.append("size")
    if csum(h[:0x1FC]) != h[0x1FC:0x200]: bad.append("header checksum")
    if set(h[0x26:0x1FA]) | set(h[0x200:]) != {0xFF}: bad.append("header unused area")
    dirs = [blk(1), blk(2)]; bats = [blk(3), blk(4)]
    for k, d in enumerate(dirs):
        if csum(d[:0x1FFC]) != d[0x1FFC:]: bad.append("dir%d checksum" % k)
        if set(d[0x1FC0:0x1FFA]) != {0xFF}: bad.append("dir%d padding" % k)
    for k, b in enumerate(bats):
        if csum(b[4:]) != b[:4]: bad.append("bat%d checksum" % k)
        m = [be16(b, 10 + 2 * j) for j in range((8192 - 10) // 2)]
        if be16(b, 6) != sum(1 for j in range(n - 5) if m[j] == 0): bad.append("bat%d free count" % k)
        if any(m[n - 5:]): bad.append("bat%d data in unused area" % k)
    sgn = lambda v: v - 0x10000 if v & 0x8000 else v
    d = dirs[0] if sgn(be16(dirs[0], 0x1FFA)) >= sgn(be16(dirs[1], 0x1FFA)) else dirs[1]
    b = bats[0] if sgn(be16(bats[0], 4)) >= sgn(be16(bats[1], 4)) else bats[1]
    for e in range(127):
        ent = d[e * 64:(e + 1) * 64]
        if ent[:4] == b"\xff" * 4: continue
        cnt, cur, data = be16(ent, 0x38), be16(ent, 0x36), b""
        for k in range(cnt):
            data += blk(cur)
            nxt = be16(b, 10 + 2 * (cur - 5))
            if (k + 1 < cnt) != (nxt != 0xFFFF): bad.append("chain of entry %d" % e); break
            cur = nxt
        name = "%s-%s-%s.gci" % (ent[4:6].decode(), ent[:4].decode(), ent[8:40].split(b"\0")[0].decode())
        out[name] = ent[:0x36] + b"\0\0" + ent[0x38:] + data
    return bad, out
def make_raw(gcis, mbits=16):
    """an independent writer: saves packed from block 5 on"""
    n = mbits * 16
    img = bytearray(b"\xff" * (n * 8192))
    h = bytearray(b"\xff" * 8192); h[:0x26] = bytes(0x26); h[0x22:0x24] = mbits.to_bytes(2, "big"); h[0x1FC:0x200] = csum(h[:0x1FC])
    d = bytearray(b"\xff" * 8192); bat = bytearray(8192); nxt = 5
    for i, g in enumerate(gcis):
        cnt = len(g[64:]) // 8192
        ent = bytearray(g[:64]); ent[0x36:0x38] = nxt.to_bytes(2, "big"); d[i * 64:(i + 1) * 64] = ent
        for k in range(cnt):
            img[(nxt + k) * 8192:(nxt + k + 1) * 8192] = g[64 + k * 8192:64 + (k + 1) * 8192]
            bat[10 + 2 * (nxt + k - 5):12 + 2 * (nxt + k - 5)] = (nxt + k + 1 if k + 1 < cnt else 0xFFFF).to_bytes(2, "big")
        nxt += cnt
    d[0x1FFA:0x1FFC] = (1).to_bytes(2, "big"); d[0x1FFC:] = csum(d[:0x1FFC])
    bat[4:6] = (1).to_bytes(2, "big"); bat[6:8] = (n - nxt).to_bytes(2, "big"); bat[8:10] = (nxt - 1).to_bytes(2, "big"); bat[:4] = csum(bat[4:])
    img[0:8192] = h; img[8192:16384] = bytes(8192); img[16384:24576] = d; img[24576:32768] = bytes(8192); img[32768:40960] = bat
    return bytes(img)                     # directory and BAT copy 0 are zeros (broken): copy 1 must be used

f = ftp()
check("no memory card yet", D.MEMCARD_B not in names(f, "/"))
open(os.path.join(RUN, "mcb.present"), "w").close()
time.sleep(3.3)
check("inserted memory card found", D.MEMCARD_B in names(f, "/"), names(f, "/"))
check("slot A holds an SD card, so no memory card is looked for there", D.MEMCARD_A not in names(f, "/"))
check("new card is empty", saves(f, ("/" + D.MEMCARD_B)) == {})

save = gci(b"GALE", b"01", b"SuperSmashBros0110290334", 3, 5)
put(f, ("/" + D.MEMCARD_B + "/whatever.gci"), save)
ls = saves(f, ("/" + D.MEMCARD_B))
check("import: listed under its Dolphin-style name", ls == {"01-GALE-SuperSmashBros0110290334.gci": len(save)}, ls)
back = get(f, ("/" + D.MEMCARD_B + "/01-GALE-SuperSmashBros0110290334.gci"))
same = len(back) == len(save) and back[64:] == save[64:] and back[:0x35] == save[:0x35] and back[0x38:] [:2] == save[0x38:0x3A] and back[0x3C:0x40] == save[0x3C:0x40]
check("export gives the same save back (header fields and data)", same, (back[:64].hex(), save[:64].hex()))
BK = os.path.join(RUN, "flippyroot", ".gcremote", "backups", D.MEMCARD_B)
def backups(): return sorted(os.listdir(BK)) if os.path.isdir(BK) else []
def newest(): return open(os.path.join(BK, backups()[-1]), "rb").read() if backups() else b""
check("no backups before anything was deleted or replaced", backups() == [], backups())
check("ls hides .gcremote, ls -a shows it", ".gcremote" not in ssh(("ls /" + D.FLIPPY)) and ".gcremote" in ssh(("ls -a /" + D.FLIPPY)))
l = []; f.retrlines(("LIST /" + D.FLIPPY), l.append); la = []; f.retrlines(("LIST -a /" + D.FLIPPY), la.append)
check("FTP LIST hides .gcremote, LIST -a shows it", not any(".gcremote" in x for x in l) and any(".gcremote" in x for x in la), (l, la))
# uploading a save that is already there replaces it, after a backup of the old one
save_v2 = gci(b"GALE", b"01", b"SuperSmashBros0110290334", 3, 77)
put(f, ("/" + D.MEMCARD_B + "/again.gci"), save_v2)
ls = saves(f, ("/" + D.MEMCARD_B))
check("replace: still one save", ls == {"01-GALE-SuperSmashBros0110290334.gci": len(save)}, ls)
check("replace: the card has the new data", get(f, ("/" + D.MEMCARD_B + "/01-GALE-SuperSmashBros0110290334.gci"))[64:] == save_v2[64:])
check("replace: one backup made", len(backups()) == 1 and backups()[0].endswith("-01-GALE-SuperSmashBros0110290334.gci"), backups())
check("replace: the backup is the old save", newest() == back, (len(newest()), len(back)))
# a replacement that does not fit puts the old save back
before = get(f, ("/" + D.MEMCARD_B + "/01-GALE-SuperSmashBros0110290334.gci"))
try:
    put(f, ("/" + D.MEMCARD_B + "/x.gci"), gci(b"GALE", b"01", b"SuperSmashBros0110290334", 300, 4)); check("too big replacement refused", False)
except ftplib.error_perm as e:
    check("too big replacement refused, with the reason", "Not enough room" in str(e), str(e))
check("too big replacement: the old save is still on the card, unchanged", get(f, ("/" + D.MEMCARD_B + "/01-GALE-SuperSmashBros0110290334.gci")) == before)
check("too big replacement: backup made first", len(backups()) == 2, backups())
# restore = copy a backup back onto the card
out = ssh(("cp /" + D.FLIPPY + "/.gcremote/backups/" + D.MEMCARD_B + "/%s /" + D.MEMCARD_B + "/") % backups()[0])
check("restore a backup with cp", get(f, ("/" + D.MEMCARD_B + "/01-GALE-SuperSmashBros0110290334.gci"))[64:] == save[64:], out)
check("restore: the save it replaced equals its newest backup, so no second copy", len(backups()) == 2, backups())
# no backup possible -> no delete
os.rename(BK, BK + ".moved"); open(BK, "w").close()      # a file where the folder should be
try:
    f.delete(("/" + D.MEMCARD_B + "/01-GALE-SuperSmashBros0110290334.gci")); check("delete refused without a backup", False)
except ftplib.error_perm as e:
    check("delete refused without a backup, with the reason", "backup" in str(e), str(e))
out = ssh(("rm /" + D.MEMCARD_B + "/01-GALE-SuperSmashBros0110290334.gci"))
check("shell rm refused without a backup", "backup" in out, out)
try:
    put(f, ("/" + D.MEMCARD_B + "/again.gci"), save_v2); check("replace refused without a backup", False)
except ftplib.error_perm as e:
    check("replace refused without a backup, with the reason", "backup" in str(e), str(e))
check("save still there after the refusals", get(f, ("/" + D.MEMCARD_B + "/01-GALE-SuperSmashBros0110290334.gci"))[64:] == save[64:])
os.remove(BK); os.rename(BK + ".moved", BK)
back = get(f, ("/" + D.MEMCARD_B + "/01-GALE-SuperSmashBros0110290334.gci"))
for label, junk in (("not a gci", b"hello"), ("wrong block count", save[:64] + save[64:64 + 8192])):
    try:
        put(f, ("/" + D.MEMCARD_B + "/junk.gci"), junk); check("refused: " + label, False)
    except ftplib.error_perm:
        check("refused: " + label, True)
check("nothing extra on the card after refusals", len(saves(f, ("/" + D.MEMCARD_B))) == 1)
# GameShark .gcs and MaxDrive .sav are converted on import
g3 = gci(b"GMSE", b"01", b"mario sunshine", 2, 3)
put(f, ("/" + D.MEMCARD_B + "/from-gameshark.gcs"), b"GCSAVE" + b"\0" * (0x110 - 6) + g3)
got = get(f, ("/" + D.MEMCARD_B + "/01-GMSE-mario sunshine.gci")) if "01-GMSE-mario sunshine.gci" in saves(f, ("/" + D.MEMCARD_B)) else b""
check(".gcs is converted and imported", got[64:] == g3[64:] and got[:0x35] == g3[:0x35], saves(f, ("/" + D.MEMCARD_B)))
f.delete(("/" + D.MEMCARD_B + "/01-GMSE-mario sunshine.gci"))
sav = bytearray(g3[:64])
sav[6], sav[7] = sav[7], sav[6]
for i in range(0x2C, 0x40, 2):
    sav[i], sav[i + 1] = sav[i + 1], sav[i]
put(f, ("/" + D.MEMCARD_B + "/from-maxdrive.sav"), b"\0" * 0x80 + bytes(sav) + g3[64:])
got = get(f, ("/" + D.MEMCARD_B + "/01-GMSE-mario sunshine.gci")) if "01-GMSE-mario sunshine.gci" in saves(f, ("/" + D.MEMCARD_B)) else b""
check(".sav (byte-swapped fields) is converted and imported", got[64:] == g3[64:] and got[:0x35] == g3[:0x35] and got[0x38:0x3A] == g3[0x38:0x3A], (got[:64].hex(), g3[:64].hex()))
f.delete(("/" + D.MEMCARD_B + "/01-GMSE-mario sunshine.gci"))
save2 = gci(b"GZLE", b"01", b"gczelda", 2, 9)
put(f, ("/" + D.MEMCARD_B + "/z.gci"), save2)
check("second save", len(saves(f, ("/" + D.MEMCARD_B))) == 2)
for label, fn in (("mkdir on a memory card", lambda: f.mkd(("/" + D.MEMCARD_B + "/folder"))),
                  ("rename a save", lambda: f.rename(("/" + D.MEMCARD_B + "/01-GZLE-gczelda.gci"), ("/" + D.MEMCARD_B + "/x.gci"))),
                  ("resume upload", lambda: f.storbinary(("STOR /" + D.MEMCARD_B + "/r.gci"), io.BytesIO(save2), rest=100))):
    try:
        fn(); check("refused: " + label, False)
    except ftplib.error_perm:
        check("refused: " + label, True)
# copy a save to an SD card and back with the shell
out = ssh(("cp /" + D.MEMCARD_B + "/01-GZLE-gczelda.gci /" + D.SDCARD_A + "/ && rm /" + D.MEMCARD_B + "/01-GZLE-gczelda.gci && ls /" + D.MEMCARD_B))
check("cp save to SD, rm from card", open(os.path.join(RUN, "sda:", "01-GZLE-gczelda.gci"), "rb").read()[64:] == save2[64:] and "gczelda" not in out, out)
out = ssh(("cp /" + D.SDCARD_A + "/01-GZLE-gczelda.gci /" + D.MEMCARD_B + "/ && ls /" + D.MEMCARD_B))
check("cp from SD imports onto the card", "01-GZLE-gczelda.gci" in out, out)
os.remove(os.path.join(RUN, "sda:", "01-GZLE-gczelda.gci"))
# card.raw: the whole card as a Dolphin raw image
check("card.raw listed with the card's size", names(f, ("/" + D.MEMCARD_B)).get("card.raw") == 256 * 8192, names(f, ("/" + D.MEMCARD_B)))
raw = get(f, ("/" + D.MEMCARD_B + "/card.raw"))
bad, inraw = read_raw(raw)
check("card.raw passes Dolphin's checks", bad == [] and len(raw) == 256 * 8192, bad)
mine = {n: get(f, ("/" + D.MEMCARD_B + "/") + n) for n in saves(f, ("/" + D.MEMCARD_B))}
check("card.raw holds exactly the saves on the card", set(inraw) == set(mine) and
      all(inraw[n][64:] == mine[n][64:] and inraw[n][:0x36] == mine[n][:0x36] and inraw[n][0x38:64] == mine[n][0x38:64] for n in mine), (sorted(inraw), sorted(mine)))
out = ssh(("cp /" + D.MEMCARD_B + "/card.raw /" + D.SDCARD_A + "/ && ls -l /" + D.SDCARD_A + "/card.raw"))
check("cp card.raw to an SD card", open(os.path.join(RUN, "sda:", "card.raw"), "rb").read() == raw, out)
os.remove(os.path.join(RUN, "sda:", "card.raw"))
try:
    f.delete(("/" + D.MEMCARD_B + "/card.raw")); check("card.raw cannot be deleted", False)
except ftplib.error_perm:
    check("card.raw cannot be deleted", True)
b1 = set(backups())
put(f, ("/" + D.MEMCARD_B + "/MemoryCardB.USA.raw"), raw)
check("raw upload of the same card: every save unchanged, nothing written or backed up", saves(f, ("/" + D.MEMCARD_B)) == {n: len(mine[n]) for n in mine} and not (set(backups()) - b1), sorted(set(backups()) - b1))
check("raw upload of the same card: contents unchanged", all(get(f, ("/" + D.MEMCARD_B + "/") + n) == mine[n] for n in mine))
for n in mine: f.delete(("/" + D.MEMCARD_B + "/") + n)
put(f, ("/" + D.MEMCARD_B + "/back.raw"), raw)
check("raw upload onto an empty card brings every save back", {n: get(f, ("/" + D.MEMCARD_B + "/") + n) for n in saves(f, ("/" + D.MEMCARD_B))} == mine, sorted(saves(f, ("/" + D.MEMCARD_B))))
for label, junk in (("bad header checksum", raw[:0x1FC] + b"\0\0\0\0" + raw[0x200:]), ("odd size", raw[:-8192]),
                    ("broken directory and BAT", raw[:8192] + bytes(4 * 8192) + raw[5 * 8192:])):
    try:
        put(f, ("/" + D.MEMCARD_B + "/junk.raw"), junk); check("raw refused: " + label, False)
    except ftplib.error_perm as e:
        check("raw refused: " + label, ".raw" in str(e), str(e))
check("refused raw images change nothing", {n: get(f, ("/" + D.MEMCARD_B + "/") + n) for n in saves(f, ("/" + D.MEMCARD_B))} == mine)
g4 = gci(b"GFZE", b"8P", b"f-zero", 4, 11)
put(f, ("/" + D.MEMCARD_B + "/indep.raw"), make_raw([g4, mine["01-GZLE-gczelda.gci"]]))
check("raw image from another writer (second directory copy) imports", get(f, ("/" + D.MEMCARD_B + "/8P-GFZE-f-zero.gci"))[64:] == g4[64:] and len(saves(f, ("/" + D.MEMCARD_B))) == 3, sorted(saves(f, ("/" + D.MEMCARD_B))))
before = {n: get(f, ("/" + D.MEMCARD_B + "/") + n) for n in saves(f, ("/" + D.MEMCARD_B))}
try:
    put(f, ("/" + D.MEMCARD_B + "/huge.raw"), make_raw([gci(b"GHUG", b"01", b"huge", 245, 3)])); check("raw with no room refused", False)
except ftplib.error_perm as e:
    check("raw with no room refused before anything changes", "Not enough room" in str(e) and {n: get(f, ("/" + D.MEMCARD_B + "/") + n) for n in saves(f, ("/" + D.MEMCARD_B))} == before, str(e))
f.delete(("/" + D.MEMCARD_B + "/8P-GFZE-f-zero.gci"))
b0 = set(backups())
f.delete(("/" + D.MEMCARD_B + "/01-GALE-SuperSmashBros0110290334.gci"))
added = sorted(set(backups()) - b0)
check("delete of a save equal to its newest backup: no second copy, the backup is that save", not added and any(open(os.path.join(BK, n), "rb").read()[64:] == back[64:] for n in backups() if "SuperSmashBros" in n), added)
f.delete(("/" + D.MEMCARD_B + "/01-GZLE-gczelda.gci"))
check("delete saves", saves(f, ("/" + D.MEMCARD_B)) == {})
# card full
big = gci(b"GBIG", b"01", b"big", 200, 1)
put(f, ("/" + D.MEMCARD_B + "/big.gci"), big)
try:
    put(f, ("/" + D.MEMCARD_B + "/big2.gci"), gci(b"GBG2", b"01", b"big2", 100, 2)); check("full card refuses", False)
except ftplib.error_perm:
    check("full card refuses", True)
f.delete(("/" + D.MEMCARD_B + "/01-GBIG-big.gci"))
out = ssh(("format " + D.MEMCARD_B + " " + D.MEMCARD_B))
check("memory cards are not formatted", "Only SD cards" in out, out)
os.remove(os.path.join(RUN, "mcb.present"))
time.sleep(3.3)
check("removed memory card disappears", D.MEMCARD_B not in names(f, "/"))
f.quit()
print("\nmemcard: %d passed, %d failed" % (passes, len(fails)))
for n in fails: print("  FAILED:", n)
sys.exit(1 if fails else 0)
