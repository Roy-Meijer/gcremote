#!/usr/bin/env python3
"""Memory card tests against the emulated card (fakecard.c). usage: test_memcard.py <run dir>"""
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

f = ftp()
check("no memory card yet", "mcb" not in names(f, "/"))
open(os.path.join(RUN, "mcb.present"), "w").close()
time.sleep(3.3)
check("inserted memory card found", "mcb" in names(f, "/"), names(f, "/"))
check("slot A holds an SD card, so no memory card is looked for there", "mca" not in names(f, "/"))
check("new card is empty", names(f, "/mcb") == {})

save = gci(b"GALE", b"01", b"SuperSmashBros0110290334", 3, 5)
put(f, "/mcb/whatever.gci", save)
ls = names(f, "/mcb")
check("import: listed under its Dolphin-style name", ls == {"01-GALE-SuperSmashBros0110290334.gci": len(save)}, ls)
back = get(f, "/mcb/01-GALE-SuperSmashBros0110290334.gci")
same = len(back) == len(save) and back[64:] == save[64:] and back[:0x35] == save[:0x35] and back[0x38:] [:2] == save[0x38:0x3A] and back[0x3C:0x40] == save[0x3C:0x40]
check("export gives the same save back (header fields and data)", same, (back[:64].hex(), save[:64].hex()))
BK = os.path.join(RUN, "flippyroot", ".gcremote", "backups", "mcb")
def backups(): return sorted(os.listdir(BK)) if os.path.isdir(BK) else []
def newest(): return open(os.path.join(BK, backups()[-1]), "rb").read() if backups() else b""
check("no backups before anything was deleted or replaced", backups() == [], backups())
check("ls hides .gcremote, ls -a shows it", ".gcremote" not in ssh("ls /flippy") and ".gcremote" in ssh("ls -a /flippy"))
l = []; f.retrlines("LIST /flippy", l.append); la = []; f.retrlines("LIST -a /flippy", la.append)
check("FTP LIST hides .gcremote, LIST -a shows it", not any(".gcremote" in x for x in l) and any(".gcremote" in x for x in la), (l, la))
# uploading a save that is already there replaces it, after a backup of the old one
save_v2 = gci(b"GALE", b"01", b"SuperSmashBros0110290334", 3, 77)
put(f, "/mcb/again.gci", save_v2)
ls = names(f, "/mcb")
check("replace: still one save", ls == {"01-GALE-SuperSmashBros0110290334.gci": len(save)}, ls)
check("replace: the card has the new data", get(f, "/mcb/01-GALE-SuperSmashBros0110290334.gci")[64:] == save_v2[64:])
check("replace: one backup made", len(backups()) == 1 and backups()[0].endswith("-01-GALE-SuperSmashBros0110290334.gci"), backups())
check("replace: the backup is the old save", newest() == back, (len(newest()), len(back)))
# a replacement that does not fit puts the old save back
before = get(f, "/mcb/01-GALE-SuperSmashBros0110290334.gci")
try:
    put(f, "/mcb/x.gci", gci(b"GALE", b"01", b"SuperSmashBros0110290334", 300, 4)); check("too big replacement refused", False)
except ftplib.error_perm as e:
    check("too big replacement refused, with the reason", "Not enough room" in str(e), str(e))
check("too big replacement: the old save is still on the card, unchanged", get(f, "/mcb/01-GALE-SuperSmashBros0110290334.gci") == before)
check("too big replacement: backup made first", len(backups()) == 2, backups())
# restore = copy a backup back onto the card
out = ssh("cp /flippy/.gcremote/backups/mcb/%s /mcb/" % backups()[0])
check("restore a backup with cp", get(f, "/mcb/01-GALE-SuperSmashBros0110290334.gci")[64:] == save[64:], out)
check("restore: the save it replaced was backed up too", len(backups()) == 3, backups())
# no backup possible -> no delete
os.rename(BK, BK + ".moved"); open(BK, "w").close()      # a file where the folder should be
try:
    f.delete("/mcb/01-GALE-SuperSmashBros0110290334.gci"); check("delete refused without a backup", False)
except ftplib.error_perm as e:
    check("delete refused without a backup, with the reason", "backup" in str(e), str(e))
out = ssh("rm /mcb/01-GALE-SuperSmashBros0110290334.gci")
check("shell rm refused without a backup", "backup" in out, out)
try:
    put(f, "/mcb/again.gci", save_v2); check("replace refused without a backup", False)
except ftplib.error_perm as e:
    check("replace refused without a backup, with the reason", "backup" in str(e), str(e))
check("save still there after the refusals", get(f, "/mcb/01-GALE-SuperSmashBros0110290334.gci")[64:] == save[64:])
os.remove(BK); os.rename(BK + ".moved", BK)
back = get(f, "/mcb/01-GALE-SuperSmashBros0110290334.gci")
for label, junk in (("not a gci", b"hello"), ("wrong block count", save[:64] + save[64:64 + 8192])):
    try:
        put(f, "/mcb/junk.gci", junk); check("refused: " + label, False)
    except ftplib.error_perm:
        check("refused: " + label, True)
check("nothing extra on the card after refusals", len(names(f, "/mcb")) == 1)
# GameShark .gcs and MaxDrive .sav are converted on import
g3 = gci(b"GMSE", b"01", b"mario sunshine", 2, 3)
put(f, "/mcb/from-gameshark.gcs", b"GCSAVE" + b"\0" * (0x110 - 6) + g3)
got = get(f, "/mcb/01-GMSE-mario sunshine.gci") if "01-GMSE-mario sunshine.gci" in names(f, "/mcb") else b""
check(".gcs is converted and imported", got[64:] == g3[64:] and got[:0x35] == g3[:0x35], names(f, "/mcb"))
f.delete("/mcb/01-GMSE-mario sunshine.gci")
sav = bytearray(g3[:64])
sav[6], sav[7] = sav[7], sav[6]
for i in range(0x2C, 0x40, 2):
    sav[i], sav[i + 1] = sav[i + 1], sav[i]
put(f, "/mcb/from-maxdrive.sav", b"\0" * 0x80 + bytes(sav) + g3[64:])
got = get(f, "/mcb/01-GMSE-mario sunshine.gci") if "01-GMSE-mario sunshine.gci" in names(f, "/mcb") else b""
check(".sav (byte-swapped fields) is converted and imported", got[64:] == g3[64:] and got[:0x35] == g3[:0x35] and got[0x38:0x3A] == g3[0x38:0x3A], (got[:64].hex(), g3[:64].hex()))
f.delete("/mcb/01-GMSE-mario sunshine.gci")
save2 = gci(b"GZLE", b"01", b"gczelda", 2, 9)
put(f, "/mcb/z.gci", save2)
check("second save", len(names(f, "/mcb")) == 2)
for label, fn in (("mkdir on a memory card", lambda: f.mkd("/mcb/folder")),
                  ("rename a save", lambda: f.rename("/mcb/01-GZLE-gczelda.gci", "/mcb/x.gci")),
                  ("resume upload", lambda: f.storbinary("STOR /mcb/r.gci", io.BytesIO(save2), rest=100))):
    try:
        fn(); check("refused: " + label, False)
    except ftplib.error_perm:
        check("refused: " + label, True)
# copy a save to an SD card and back with the shell
out = ssh("cp /mcb/01-GZLE-gczelda.gci /sda/ && rm /mcb/01-GZLE-gczelda.gci && ls /mcb")
check("cp save to SD, rm from card", open(os.path.join(RUN, "sda:", "01-GZLE-gczelda.gci"), "rb").read()[64:] == save2[64:] and "gczelda" not in out, out)
out = ssh("cp /sda/01-GZLE-gczelda.gci /mcb/ && ls /mcb")
check("cp from SD imports onto the card", "01-GZLE-gczelda.gci" in out, out)
os.remove(os.path.join(RUN, "sda:", "01-GZLE-gczelda.gci"))
b0 = set(backups())
f.delete("/mcb/01-GALE-SuperSmashBros0110290334.gci")
added = sorted(set(backups()) - b0)
check("delete makes a backup of the save first", len(added) == 1 and open(os.path.join(BK, added[0]), "rb").read() == back, added)
f.delete("/mcb/01-GZLE-gczelda.gci")
check("delete saves", names(f, "/mcb") == {})
# card full
big = gci(b"GBIG", b"01", b"big", 200, 1)
put(f, "/mcb/big.gci", big)
try:
    put(f, "/mcb/big2.gci", gci(b"GBG2", b"01", b"big2", 100, 2)); check("full card refuses", False)
except ftplib.error_perm:
    check("full card refuses", True)
f.delete("/mcb/01-GBIG-big.gci")
out = ssh("format mcb mcb")
check("memory cards are not formatted", "Only SD cards" in out, out)
os.remove(os.path.join(RUN, "mcb.present"))
time.sleep(3.3)
check("removed memory card disappears", "mcb" not in names(f, "/"))
f.quit()
print("\nmemcard: %d passed, %d failed" % (passes, len(fails)))
for n in fails: print("  FAILED:", n)
sys.exit(1 if fails else 0)
