#!/usr/bin/env python3
"""A Game Boy cartridge in the Player as /gb-player (tests/fakegba.c plays the Player and the cartridge).
Saves: read, written under any name, backed up first, read back and compared, cleared, refused when wrong.
usage: test_gb.py <host binary> <parent dir>"""
import ftplib, io, os, subprocess, sys, tempfile, time
BIN, PARENT = sys.argv[1:3]
PORT = int(os.environ.get("FTP_PORT", "2121"))
passes, fails = 0, []
def check(n, c, d=""):
    global passes
    if c: passes += 1
    else: fails.append(n); print("FAIL", n, repr(d)[:500])

def header(title, ctype, code=None, entry=b""):
    h = bytearray(0x150)
    h[0x100:0x100 + len(entry)] = entry
    h[0x134:0x134 + len(title)] = title
    if code:
        h[0x13F:0x143] = code
        h[0x143] = 0x80
    h[0x147] = ctype
    return bytes(h)

def start(ctype, save, title=b"TESTGB", extra_ini="", code=None, entry=b""):
    run = tempfile.mkdtemp(prefix="gb.", dir=PARENT)
    os.makedirs(os.path.join(run, "flippyroot", ".gcremote")); os.mkdir(os.path.join(run, "sda:"))
    open(os.path.join(run, "flippyroot", ".gcremote", "config.ini"), "w").write("[gba]\nenabled = off\n" + extra_ini)
    open(os.path.join(run, "gb.rom"), "wb").write(header(title, ctype, code, entry) + bytes(0x8000 - 0x150))
    open(os.path.join(run, "gb.sav"), "wb").write(save)
    log = open(os.path.join(run, "server.log"), "wb")
    p = subprocess.Popen([BIN], cwd=run, stdout=log, stderr=subprocess.STDOUT,
                         env=dict(os.environ, TZ="UTC", LSAN_OPTIONS="suppressions=" + os.path.join(os.path.dirname(BIN), "lsan.supp")))
    time.sleep(5)
    f = ftplib.FTP(); f.connect("127.0.0.1", PORT, timeout=60); f.login("a", "b")
    return run, p, f

def stop(p, f, run):
    f.quit()
    p.send_signal(15)
    try: p.wait(8)
    except subprocess.TimeoutExpired: p.kill()
    t = open(os.path.join(run, "server.log"), errors="replace").read()
    check("server clean", "Sanitizer" not in t and "runtime error" not in t, t[-500:])

def get(f, path):
    b = io.BytesIO(); f.retrbinary("RETR " + path, b.write); return b.getvalue()
def cable(run):
    p = os.path.join(run, "gba.log")
    return open(p).read().split("\n") if os.path.exists(p) else []
def sav(run): return open(os.path.join(run, "gb.sav"), "rb").read()
def backups(run):
    d = os.path.join(run, "flippyroot", ".gcremote", "backups", "gb")
    return sorted(os.listdir(d)) if os.path.isdir(d) else []

save = bytes((i * 5 + 1) & 0xFF for i in range(0x8000))
new = bytes((i * 3 + 7) & 0xFF for i in range(0x8000))

# ---- an MBC1 cartridge with a 32 KB save ----
run, p, f = start(0x03, save)
names = sorted(f.nlst("/gb-player"))
check("the cartridge shows as .gb and .sav", names == ["TESTGB.gb", "TESTGB.sav"], names)
check("the save reads as it is on the cartridge", get(f, "/gb-player/TESTGB.sav") == save)

f.storbinary("STOR /gb-player/Pokemon - Red Version (USA).sav", io.BytesIO(new))
check("a .sav under any name is written to the cartridge", sav(run) == new)
import re
check("a backup is named with a fingerprint of the cartridge", len(backups(run)) == 1 and re.search(r"-TESTGB \[[0-9a-f]{8}\]\.sav$", backups(run)[0]), backups(run))
fp1 = backups(run)[0][-17:]
check("the old save was backed up first", len(backups(run)) == 1 and
      open(os.path.join(run, "flippyroot", ".gcremote", "backups", "gb", backups(run)[0]), "rb").read() == save, backups(run))
check("it was read back after the write", "gb save verify" in cable(run), cable(run))
check("the folder shows the cartridge's own names again", sorted(f.nlst("/gb-player")) == ["TESTGB.gb", "TESTGB.sav"], f.nlst("/gb-player"))
check("reading it now gives the new save", get(f, "/gb-player/TESTGB.sav") == new)

writes = cable(run).count("gb save write")
f.storbinary("STOR /gb-player/TESTGB.sav", io.BytesIO(new))
check("the same save again: nothing written, no new backup", cable(run).count("gb save write") == writes and len(backups(run)) == 1, cable(run))

# a write that comes out wrong once is written again
open(os.path.join(run, "gb.corrupt"), "w").write("1\n")
f.storbinary("STOR /gb-player/TESTGB.sav", io.BytesIO(save))
check("a write that reads back wrong is written again", sav(run) == save and cable(run).count("gb save write") == writes + 2, cable(run))

# a cartridge that keeps writing wrong: the old save is put back, an error comes back
open(os.path.join(run, "gb.corrupt"), "w").write("2\n")
try:
    f.storbinary("STOR /gb-player/TESTGB.sav", io.BytesIO(new)); check("a cartridge that always writes wrong: an error", False)
except ftplib.error_perm as e:
    check("a cartridge that always writes wrong: an error with the reason", "read back" in str(e), str(e))
open(os.path.join(run, "gb.corrupt"), "w").write("0\n")
check("then the old save was put back", sav(run) == save)
check("the backup of the old save is there", any(open(os.path.join(run, "flippyroot", ".gcremote", "backups", "gb", b), "rb").read() == save for b in backups(run)))

# wrong size and not a save
try:
    f.storbinary("STOR /gb-player/x.sav", io.BytesIO(b"x" * 100)); check("wrong size refused", False)
except ftplib.error_perm as e:
    check("wrong size refused", "size" in str(e), str(e))
check("the save is untouched after a refused upload", sav(run) == save)
try:
    f.storbinary("STOR /gb-player/TESTGB.gb", io.BytesIO(b"rom")); check("the ROM cannot be written", False)
except ftplib.error_perm:
    check("the ROM cannot be written", True)
try:
    f.storbinary("STOR /gb-player/notes.txt", io.BytesIO(b"hello")); check("a file that is not a .sav is refused", False)
except ftplib.error_perm:
    check("a file that is not a .sav is refused", True)
try:
    f.rename("/gb-player/TESTGB.sav", "/gb-player/other.sav"); check("rename refused", False)
except ftplib.error_perm:
    check("rename refused", True)

# a save with 48 extra bytes is only a clock trailer on an MBC3; on an MBC1 it is a wrong size
try:
    f.storbinary("STOR /gb-player/emu.sav", io.BytesIO(new + bytes(48))); check("MBC1: a save 48 bytes too long is refused", False)
except ftplib.error_perm as e:
    check("MBC1: a save 48 bytes too long is refused", "size" in str(e), str(e))

# delete = backup (unless the newest backup is this very save), then clear
bk_dir = os.path.join(run, "flippyroot", ".gcremote", "backups", "gb")
f.storbinary("STOR /gb-player/TESTGB.sav", io.BytesIO(new))                 # a save that has no backup yet
n = len(backups(run))
f.delete("/gb-player/TESTGB.sav")
check("delete clears the save after a backup", sav(run) == bytes(0x8000) and len(backups(run)) == n + 1 and
      any(open(os.path.join(bk_dir, b), "rb").read() == new for b in backups(run)), (n, backups(run)))
check("a cleared save reads as zeros", get(f, "/gb-player/TESTGB.sav") == bytes(0x8000))
stop(p, f, run)

# ---- a hack with the same title: its backups do not mix with the original's ----
run, p, f = start(0x03, save, entry=b"\xC3\x50\x01")
f.storbinary("STOR /gb-player/TESTGB.sav", io.BytesIO(new))
bk = backups(run)
check("a cartridge with another header gets another fingerprint", len(bk) == 1 and bk[0][-17:] != fp1, (bk, fp1))
stop(p, f, run)

# ---- a colour game with a game code ----
run, p, f = start(0x03, save, title=b"TESTGBC", code=b"ABCD")
check("a colour game shows its game code", sorted(f.nlst("/gb-player")) == ["TESTGBC [ABCD].gb", "TESTGBC [ABCD].sav"], f.nlst("/gb-player"))
stop(p, f, run)

# ---- autobackup_saves = off: nothing kept, the save is still replaced ----
run, p, f = start(0x03, save, extra_ini="[backup]\nautobackup_saves = off\n")
f.storbinary("STOR /gb-player/TESTGB.sav", io.BytesIO(new))
check("autobackup_saves = off: written, no backup", sav(run) == new and not backups(run), backups(run))
stop(p, f, run)

# ---- an MBC3 cartridge (with a clock): an emulator's save with the clock trailer is taken without it ----
run, p, f = start(0x13, save, title=b"TESTMBC3")
f.storbinary("STOR /gb-player/emu.sav", io.BytesIO(new + bytes(48)))
check("MBC3: a save with an RTC trailer is taken without it", sav(run) == new)
stop(p, f, run)

# ---- a cartridge type whose save is behind chip registers: read only ----
run, p, f = start(0xFC, save, title=b"TESTCAM")
check("a camera cartridge's save can be read", get(f, "/gb-player/TESTCAM.sav") == save)
try:
    f.storbinary("STOR /gb-player/TESTCAM.sav", io.BytesIO(new)); check("a camera cartridge's save cannot be written", False)
except ftplib.error_perm as e:
    check("a camera cartridge's save cannot be written: says why", "only be read" in str(e), str(e))
check("nothing was backed up or written", not backups(run) and sav(run) == save and "gb save write" not in cable(run), cable(run))
stop(p, f, run)

# ---- an MBC2 cartridge: 4 bits per byte, the upper half does not count ----
mbc2 = bytes(0xF0 | (i & 15) for i in range(512))
run, p, f = start(0x06, mbc2, title=b"TESTMBC2")
same_low = bytes(0x00 | (i & 15) for i in range(512))                 # the same nibbles, other upper halves
writes = cable(run).count("gb save write")
f.storbinary("STOR /gb-player/TESTMBC2.sav", io.BytesIO(same_low))
check("MBC2: the same low nibbles count as the same save", cable(run).count("gb save write") == writes, cable(run))
other = bytes(0xF0 | ((i + 3) & 15) for i in range(512))
f.storbinary("STOR /gb-player/TESTMBC2.sav", io.BytesIO(other))
check("MBC2: other nibbles are written and verified", sav(run) == other and "gb save verify" in cable(run), cable(run))
stop(p, f, run)

print("\ngb: %d passed, %d failed" % (passes, len(fails)))
for n in fails: print("  FAILED:", n)
sys.exit(1 if fails else 0)
