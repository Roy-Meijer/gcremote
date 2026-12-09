#!/usr/bin/env python3
"""A GBA on the link cable as /gbalink-2 (tests/fakegba.c plays the GBA).
usage: test_gba.py <host binary> <parent dir>"""
import ftplib, io, os, subprocess, sys, tempfile, time
from pathlib import Path
from smb_copy import signed_copy, watched_smbclient
BIN, PARENT = sys.argv[1:3]
PORT = int(os.environ.get("FTP_PORT", "2121"))
passes, fails = 0, []
def check(n, c, d=""):
    global passes
    if c: passes += 1
    else: fails.append(n); print("FAIL", n, repr(d)[:500])

run = tempfile.mkdtemp(prefix="gba.", dir=PARENT)
os.makedirs(os.path.join(run, "flippyroot", ".gcremote")); os.mkdir(os.path.join(run, "sda:"))
open(os.path.join(run, "flippyroot", ".gcremote", "config.ini"), "w").write("[backup]\nsave_backups_kept = 2\n")
import gbahdr
import devnames as D
hdr = gbahdr.make()
rom = bytes(hdr) + bytes((i * 13) & 0xFF for i in range((1 << 20) - 0xC0))
save = bytes((i * 5 + 1) & 0xFF for i in range(0x8000))
open(os.path.join(run, "gba.rom"), "wb").write(rom)
open(os.path.join(run, "gba.sav"), "wb").write(save)
log = open(os.path.join(run, "server.log"), "wb")
p = subprocess.Popen([BIN], cwd=run, stdout=log, stderr=subprocess.STDOUT,
                     env=dict(os.environ, TZ="UTC", LSAN_OPTIONS="suppressions=" + os.path.join(os.path.dirname(BIN), "lsan.supp")))
time.sleep(3)
def cable(): return open(os.path.join(run, "gba.log")).read().split("\n") if os.path.exists(os.path.join(run, "gba.log")) else []
def get(f, path):
    b = io.BytesIO(); f.retrbinary("RETR " + path, b.write); return b.getvalue()

f = ftplib.FTP(); f.connect("127.0.0.1", PORT, timeout=60); f.login("a", "b")
check("gbalink-2 folder in the root (controller port 2)", "gbalink-2" in f.nlst("/"), f.nlst("/"))
check("the old name gba-link-2 is gone", "gba-link-2" not in f.nlst("/") and not any(n.startswith("gba-link") for n in f.nlst("/")), f.nlst("/"))
names = sorted(f.nlst("/gbalink-2"))
check("cartridge, save and BIOS listed", names == ["TESTGAME [ATSE01].gba", "TESTGAME [ATSE01].sav", "gba_bios.bin"], names)
check("save read", get(f, "/gbalink-2/TESTGAME [ATSE01].sav") == save)

check("ROM dumped while it is read", get(f, "/gbalink-2/TESTGAME [ATSE01].gba") == rom)
cache = os.path.join(run, "flippyroot", ".gcremote", "gba")
check("dump kept on the card by default", any(n.endswith(".gba") and os.path.getsize(os.path.join(cache, n)) == len(rom) for n in os.listdir(cache)), os.listdir(cache))
check("ROM read again from the card, no new dump", get(f, "/gbalink-2/TESTGAME [ATSE01].gba") == rom and cable().count("dump") == 1, cable())
result, traffic = signed_copy(PORT + 3, r"gbalink-2\TESTGAME [ATSE01].gba", D.SDCARD_A + r"\cached.gba")
cached = Path(run, "sda:", "cached.gba")
check("cached GBA ROM offloads to SD and does not dump again",
      result.returncode == 0 and all(0 < n < 8192 for n in traffic) and
      cached.is_file() and cached.read_bytes() == rom and cable().count("dump") == 1,
      (result.stdout, result.stderr, traffic))

bios = get(f, "/gbalink-2/gba_bios.bin")
check("BIOS read", bios == bytes((i * 7) & 0xFF for i in range(0x4000)))
get(f, "/gbalink-2/gba_bios.bin")
check("BIOS kept on the card, read once", cable().count("bios") == 1 and os.path.exists(os.path.join(cache, "gba_bios.bin")), cable())

new = bytes((i * 3) & 0xFF for i in range(0x8000))
f.storbinary("STOR /gbalink-2/TESTGAME [ATSE01].sav", io.BytesIO(new))
check("save written to the cartridge", open(os.path.join(run, "gba.sav"), "rb").read() == new)
check("reading the save afterwards gives the new one", get(f, "/gbalink-2/TESTGAME [ATSE01].sav") == new)
bk = os.path.join(run, "flippyroot", ".gcremote", "backups", "gba")
olds = sorted(os.listdir(bk)) if os.path.isdir(bk) else []
check("old save backed up first", len(olds) == 1 and open(os.path.join(bk, olds[0]), "rb").read() == save, olds)
writes = cable().count("save write")
f.storbinary("STOR /gbalink-2/TESTGAME [ATSE01].sav", io.BytesIO(new))
check("the same save again: nothing written, no new backup", len(os.listdir(bk)) == 1 and cable().count("save write") == writes, cable())
try:
    f.storbinary("STOR /gbalink-2/TESTGAME [ATSE01].sav", io.BytesIO(b"x" * 100)); check("wrong size refused", False)
except ftplib.error_perm as e:
    check("wrong size refused", "size" in str(e), str(e))
check("cartridge untouched after a refused upload", open(os.path.join(run, "gba.sav"), "rb").read() == new)
try:
    f.rename("/gbalink-2/TESTGAME [ATSE01].gba", "/gbalink-2/x.gba"); check("rename refused", False)
except ftplib.error_perm:
    check("rename refused", True)
f.delete("/gbalink-2/TESTGAME [ATSE01].sav")
check("delete clears the save, after a backup", open(os.path.join(run, "gba.sav"), "rb").read() == bytes(0x8000) and len(os.listdir(bk)) == 2)
check("reading a cleared save gives zeros", get(f, "/gbalink-2/TESTGAME [ATSE01].sav") == bytes(0x8000))
oldest = [n for n in os.listdir(bk) if open(os.path.join(bk, n), "rb").read() == save][0]     # the first backup holds the original save
f.storbinary("STOR /gbalink-2/TESTGAME [ATSE01].sav", io.BytesIO(save))
left = sorted(os.listdir(bk))
check("save_backups_kept = 2: a third backup pushes the oldest out", len(left) == 2 and oldest not in left, left)
other = bytes((i * 11 + 5) & 0xFF for i in range(0x8000))
f.storbinary("STOR /gbalink-2/Some other name (emulator).sav", io.BytesIO(other))
check("a .sav under any name is the save of this cartridge", open(os.path.join(run, "gba.sav"), "rb").read() == other)
check("the folder still shows the cartridge's own names", sorted(f.nlst("/gbalink-2")) == ["TESTGAME [ATSE01].gba", "TESTGAME [ATSE01].sav", "gba_bios.bin"], f.nlst("/gbalink-2"))
try:
    f.storbinary("STOR /gbalink-2/notes.txt", io.BytesIO(b"hello")); check("a file that is not a .sav is refused", False)
except ftplib.error_perm:
    check("a file that is not a .sav is refused", True)
f.storbinary("STOR /gbalink-2/TESTGAME [ATSE01].sav", io.BytesIO(new))
cur = open(os.path.join(run, "gba.sav"), "rb").read()
open(os.path.join(run, "gba.failwrite"), "w").write("1\n")                    # the write fails half way: the old save goes back
try:
    f.storbinary("STOR /gbalink-2/TESTGAME [ATSE01].sav", io.BytesIO(other)); check("GBA: a write that fails half way: an error", False)
except ftplib.error_perm as e:
    check("GBA: a failed write says the old save was put back", "put back" in str(e), str(e))
check("GBA: the cartridge holds the old save again, whole", open(os.path.join(run, "gba.sav"), "rb").read() == cur)
open(os.path.join(run, "gba.failwrite"), "w").write("3\n")                    # the write and both tries to put the old save back fail: say so
try:
    f.storbinary("STOR /gbalink-2/TESTGAME [ATSE01].sav", io.BytesIO(other)); check("GBA: write and restore failing: an error", False)
except ftplib.error_perm as e:
    check("GBA: says the cartridge may hold a mix and where the backup is", "mix" in str(e) and "backups folder" in str(e), str(e))
open(os.path.join(run, "gba.failwrite"), "w").write("0\n")
f.storbinary("STOR /gbalink-2/TESTGAME [ATSE01].sav", io.BytesIO(new))
check("GBA: writing works again afterwards", open(os.path.join(run, "gba.sav"), "rb").read() == new)

os.remove(os.path.join(run, "gba.rom")); os.remove(os.path.join(run, "gba.sav"))
open(os.path.join(run, "gba.link"), "w").close(); time.sleep(3.5)
check("no cartridge: only the BIOS", f.nlst("/gbalink-2") == ["gba_bios.bin"], f.nlst("/gbalink-2"))
os.remove(os.path.join(run, "gba.link")); time.sleep(3.5)
check("GBA unplugged: folder gone", not [n for n in f.nlst("/") if n.startswith("gba")], f.nlst("/"))
f.quit()
p.send_signal(15)
try: p.wait(8)
except subprocess.TimeoutExpired: p.kill()
t = open(os.path.join(run, "server.log"), errors="replace").read()
check("server clean", "Sanitizer" not in t and "runtime error" not in t, t[-500:])

# cache_roms = off: nothing is kept on the card
run = tempfile.mkdtemp(prefix="gba.", dir=PARENT)
os.makedirs(os.path.join(run, "flippyroot", ".gcremote")); os.mkdir(os.path.join(run, "sda:"))
Path(run, "flippyroot", ".gcremote", "config.ini").write_text("[backup]\ncache_roms = off\n")
open(os.path.join(run, "gba.rom"), "wb").write(rom)
open(os.path.join(run, "gba.sav"), "wb").write(save)
log = open(os.path.join(run, "server.log"), "wb")
p = subprocess.Popen([BIN], cwd=run, stdout=log, stderr=subprocess.STDOUT,
                     env=dict(os.environ, TZ="UTC", LSAN_OPTIONS="suppressions=" + os.path.join(os.path.dirname(BIN), "lsan.supp")))
time.sleep(3)
f = ftplib.FTP(); f.connect("127.0.0.1", PORT, timeout=60); f.login("a", "b")
check("cache off: nothing is read when the cartridge goes in", "dump" not in cable(), cable())
check("cache off: ROM read from the cartridge", get(f, "/gbalink-2/TESTGAME [ATSE01].gba") == rom)
check("cache off: read again, from RAM (same cartridge still in)", get(f, "/gbalink-2/TESTGAME [ATSE01].gba") == rom and cable().count("dump") == 1, cable())
check("cache off: save and BIOS read", get(f, "/gbalink-2/TESTGAME [ATSE01].sav") == save and len(get(f, "/gbalink-2/gba_bios.bin")) == 0x4000)
b = io.BytesIO(); f.retrbinary("RETR /gbalink-2/TESTGAME [ATSE01].gba", b.write, rest=700001)
check("cache off: reading from the middle (resume)", b.getvalue() == rom[700001:])
os.remove(os.path.join(run, "gba.rom")); time.sleep(3.5)
open(os.path.join(run, "gba.rom"), "wb").write(rom); time.sleep(3.5)
check("cache off: cartridge out and in again: read from the cartridge again", get(f, "/gbalink-2/TESTGAME [ATSE01].gba") == rom and cable().count("dump") == 2, cable())
def reinsert():
    os.remove(os.path.join(run, "gba.rom")); time.sleep(3.5)
    open(os.path.join(run, "gba.rom"), "wb").write(rom); time.sleep(3.5)
def server_text(): return open(os.path.join(run, "server.log"), errors="replace").read()
reinsert()
open(os.path.join(run, "gba.flaky"), "w").write("2")
check("a part whose checks do not match is read again, the copy is right", get(f, "/gbalink-2/TESTGAME [ATSE01].gba") == rom and cable().count("read flaky 0") == 2, cable()[-8:])
check("the log says how many parts were read again", "TESTGAME [ATSE01]: 2 parts of 256 KiB read again (a check did not match)" in server_text(), server_text()[-600:])
reinsert()
open(os.path.join(run, "gba.flaky"), "w").write("4")
try: get(f, "/gbalink-2/TESTGAME [ATSE01].gba"); stopped = False
except ftplib.Error: stopped = True
check("four failed checks in a row stop the copy, the log says why", stopped and "a part did not arrive intact in 4 tries" in server_text(), server_text()[-600:])
check("the next copy reads it again and is right", get(f, "/gbalink-2/TESTGAME [ATSE01].gba") == rom)
# an upload whose connection is reset after all of the save arrived (two whole blocks, both already written): dropped
import socket, struct
os.remove(os.path.join(run, "gba.rom")); time.sleep(3.5)
big_save = bytes((i * 11 + 3) & 0xFF for i in range(0x20000))
Path(run, "gba.sav").write_bytes(big_save)
open(os.path.join(run, "gba.rom"), "wb").write(rom); time.sleep(3.5)
check("128 KiB save read", get(f, "/gbalink-2/TESTGAME [ATSE01].sav") == big_save)
f.voidcmd("TYPE I")
dc = f.transfercmd("STOR /gbalink-2/TESTGAME [ATSE01].sav")
dc.sendall(bytes(0x20000)); time.sleep(1.5)
dc.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("ii", 1, 0)); dc.close()
try: resp = f.getresp()
except ftplib.Error as e: resp = str(e)
check("GBA: an upload whose connection was reset is an error", not resp.startswith("2"), resp)
check("GBA: a reset upload leaves the cartridge's save as it was", Path(run, "gba.sav").read_bytes() == big_save)
gc = os.path.join(run, "flippyroot", ".gcremote")
left = [os.path.join(d, n) for d, _, ns in os.walk(gc) for n in ns if n.endswith((".gba", ".part", ".bin"))] if os.path.isdir(gc) else []
check("cache off: no ROM, part or BIOS file on the card", not left, left)
f.quit()
p.send_signal(15)
try: p.wait(8)
except subprocess.TimeoutExpired: p.kill()
t = open(os.path.join(run, "server.log"), errors="replace").read()
check("server clean (cache off)", "Sanitizer" not in t and "runtime error" not in t, t[-500:])

# Booting without any storage still permits ROM downloads.
run = tempfile.mkdtemp(prefix="gba.", dir=PARENT)
Path(run, "gba.rom").write_bytes(rom)
Path(run, "gba.sav").write_bytes(save)
with open(os.path.join(run, "server.log"), "wb") as log:
    p = subprocess.Popen([BIN], cwd=run, stdout=log, stderr=subprocess.STDOUT,
                         env=dict(os.environ, TZ="UTC", LSAN_OPTIONS="suppressions=" + os.path.join(os.path.dirname(BIN), "lsan.supp")))
    try:
        time.sleep(3)
        with ftplib.FTP() as f:
            f.connect("127.0.0.1", PORT, timeout=60); f.login("a", "b")
            check("no storage: ROM read from the cartridge", get(f, "/gbalink-2/TESTGAME [ATSE01].gba") == rom)
    finally:
        p.terminate()
        try: p.wait(8)
        except subprocess.TimeoutExpired: p.kill(); p.wait()
check("no storage: caching skipped and server clean",
      "no device, using the defaults without ROM caching" in (t := server_text()) and
      "Sanitizer" not in t and "runtime error" not in t, t[-500:])

# the payload's rules for waiting for a cartridge (gba/watch.h) and its screen (gba/ui.h), on the host
hd = tempfile.mkdtemp(prefix="gbawatch.", dir=PARENT)
open(os.path.join(hd, "hdr.bin"), "wb").write(bytes(hdr))
here = os.path.dirname(os.path.abspath(__file__))
cc = subprocess.run(["gcc", "-std=gnu11", "-Wall", "-Wextra", "-fsanitize=address,undefined", "-o", os.path.join(hd, "t"), os.path.join(here, "test_gbawatch.c")], capture_output=True, text=True)
check("test_gbawatch builds", cc.returncode == 0, cc.stderr)
tr = subprocess.run([os.path.join(hd, "t"), os.path.join(hd, "hdr.bin")], capture_output=True, text=True)
print(tr.stdout.strip())
check("watch rules and screen: all pass", tr.returncode == 0 and " 0 failed" in tr.stdout, tr.stdout + tr.stderr)

# a cartridge at any time after the link is up: late, out, back, bouncing, invalid (the fake GBA watches the slot like the payload)
def start(tick, measure):
    r = tempfile.mkdtemp(prefix="gba.", dir=PARENT)
    os.makedirs(os.path.join(r, "flippyroot")); os.mkdir(os.path.join(r, "sda:"))
    open(os.path.join(r, "gba.link"), "w").close()                 # a GBA without a cartridge
    lg = open(os.path.join(r, "server.log"), "wb")
    pr = subprocess.Popen([BIN], cwd=r, stdout=lg, stderr=subprocess.STDOUT,
                          env=dict(os.environ, TZ="UTC", GCREMOTE_TEST_GBA_TICK_MS=str(tick), GCREMOTE_TEST_GBA_MEASURE_MS=str(measure),
                                   LSAN_OPTIONS="suppressions=" + os.path.join(os.path.dirname(BIN), "lsan.supp")))
    time.sleep(3)
    ff = ftplib.FTP(); ff.connect("127.0.0.1", PORT, timeout=60); ff.login("a", "b")
    return r, pr, ff
def put(r, name, data):
    open(os.path.join(r, name + ".tmp"), "wb").write(data); os.rename(os.path.join(r, name + ".tmp"), os.path.join(r, name))
def cable_log(r):
    lp = os.path.join(r, "gba.log")
    return open(lp).read().split("\n") if os.path.exists(lp) else []
def clog(r):
    lp = os.path.join(r, "gba.log")
    return [l for l in open(lp).read().split("\n") if l.startswith("cart")] if os.path.exists(lp) else []
def stop(r, pr, ff):
    ff.quit(); pr.send_signal(15)
    try: pr.wait(8)
    except subprocess.TimeoutExpired: pr.kill()
    t = open(os.path.join(r, "server.log"), errors="replace").read()
    check("server clean (cartridge watching)", "Sanitizer" not in t and "runtime error" not in t, t[-500:])
    return t
def until(pred, secs):
    t0 = time.time()
    while time.time() - t0 < secs:
        if pred(): return True
        time.sleep(0.25)
    return pred()
NAMES = ["TESTGAME [ATSE01].gba", "TESTGAME [ATSE01].sav", "gba_bios.bin"]
def folder(ff):
    try: return sorted(ff.nlst("/gbalink-2"))
    except ftplib.error_perm: return None

r, pr, ff = start(200, 100)
check("watch: no cartridge at the start: only the BIOS", folder(ff) == ["gba_bios.bin"], folder(ff))
# pushed in late and bouncing: one read pair differs, then a stable check, then a vanish, then stable again
put(r, "gba.sav", save)
put(r, "gba.bounce", b"1011001111")
put(r, "gba.rom", rom)
check("watch: a cartridge put in late appears without a restart", until(lambda: folder(ff) == NAMES, 12), folder(ff))
check("watch: bounces never reported: bounce, one measuring, one report", clog(r) == ["cart bounce", "cart reading", "cart found"], clog(r))
check("watch: the late cartridge's save reads", get(ff, "/gbalink-2/TESTGAME [ATSE01].sav") == save)
check("watch: the link stayed up (folder is still there)", "gbalink-2" in ff.nlst("/"))
# taken out: the folder keeps only the BIOS, the link stays
os.remove(os.path.join(r, "gba.rom"))
check("watch: cartridge taken out: only the BIOS, link still up", until(lambda: folder(ff) == ["gba_bios.bin"], 8), folder(ff))
check("watch: removal reported", clog(r)[-1:] == ["cart removed"], clog(r))
# back in
put(r, "gba.rom", rom)
check("watch: the cartridge comes back", until(lambda: folder(ff) == NAMES, 12), folder(ff))
check("watch: reported again after the debounce", clog(r)[-3:] == ["cart removed", "cart reading", "cart found"], clog(r))
check("watch: the save reads after it came back", get(ff, "/gbalink-2/TESTGAME [ATSE01].sav") == save)
# out, and something that is not a cartridge (no logo) in the slot: never reported
os.remove(os.path.join(r, "gba.rom"))
check("watch: out again", until(lambda: folder(ff) == ["gba_bios.bin"], 8), folder(ff))
before = clog(r)
put(r, "gba.rom", bytes(0x1000))
time.sleep(4)
check("watch: a slot content without a valid header is never reported", folder(ff) == ["gba_bios.bin"] and clog(r) == before, (folder(ff), clog(r)))
# a pair of reads that keeps differing (contact bouncing for a long time) is never measured
os.remove(os.path.join(r, "gba.rom"))
time.sleep(1)
before = clog(r)
put(r, "gba.bounce", b"10" * 40)
put(r, "gba.rom", rom)
time.sleep(5)
check("watch: contact bouncing at every check: nothing measured or reported", clog(r) == before and folder(ff) == ["gba_bios.bin"], (clog(r), folder(ff)))
check("watch: then it settles and is reported", until(lambda: folder(ff) == NAMES, 12), folder(ff))
t = stop(r, pr, ff)
check("watch: the console log says removed", (D.GBALINK_FMT % 2) + ": cartridge removed" in t, t[-800:])

# the GBA is measuring a new cartridge for a long time: the console keeps the link and asks again later
r, pr, ff = start(200, 5000)
put(r, "gba.sav", save)
put(r, "gba.rom", rom)
seen = []
t0 = time.time()
while time.time() - t0 < 4.5:
    seen.append((folder(ff), "gbalink-2" in ff.nlst("/")))
    time.sleep(0.7)
check("watch: while measuring the link stays up and the cartridge is not shown yet", all(l == ["gba_bios.bin"] for l, _ in seen) and all(u for _, u in seen) and "cart found" not in clog(r), (seen, clog(r)))
check("watch: after measuring the cartridge appears", until(lambda: folder(ff) == NAMES, 12), folder(ff))
t = stop(r, pr, ff)
check("watch: a busy GBA is not a lost GBA", (D.GBALINK_FMT % 2) + ": not found" not in t, t[-800:])

# an EEPROM save whose data does not show its size ("gba.unclear": an empty 8 KiB one reads like 512 bytes)
r, pr, ff = start(200, 300)
SAV = "/" + (D.GBALINK_FMT % 2) + "/TESTGAME [ATSE01].sav"
def save_size(ff):
    try: ff.voidcmd("TYPE I"); return ff.size(SAV)
    except ftplib.Error: return None
put(r, "gba.unclear", b""); put(r, "gba.sav", bytes(0x2000)); put(r, "gba.rom", rom)
check("eeprom: without a backup it is 512 bytes", until(lambda: save_size(ff) == 0x200, 12), save_size(ff))
eep = bytes((i * 11 + 3) & 0xFF for i in range(0x2000))
ff.storbinary("STOR " + SAV, io.BytesIO(eep))
check("eeprom: a save of 8 KiB written to it sets the size and is written", save_size(ff) == 0x2000 and open(os.path.join(r, "gba.sav"), "rb").read() == eep and "save size 8192" in "\n".join(cable_log(r)), (save_size(ff), cable_log(r)[-6:]))
# the backup of the first upload holds the old save at the old size (512 bytes): the size hint comes from the backup of the next change, which is at 8 KiB
ff.storbinary("STOR " + SAV, io.BytesIO(bytes((i * 5 + 9) & 0xFF for i in range(0x2000))))
os.remove(os.path.join(r, "gba.rom")); os.remove(os.path.join(r, "gba.eepsize")); put(r, "gba.sav", bytes(0x2000))
check("eeprom: out", until(lambda: save_size(ff) is None, 12), save_size(ff))
put(r, "gba.rom", rom)
check("eeprom: in again, cleared: as big as its newest backup", until(lambda: save_size(ff) == 0x2000, 12), save_size(ff))
t = stop(r, pr, ff)
check("eeprom: the log says where the size came from", "its EEPROM save does not show its size: 512 bytes until a save of 8 KiB is written to it" in t and "its EEPROM save does not show its size: as big as its newest backup" in t, t[-1200:])

# read on insertion ([backup] cache_roms on): a cartridge that goes in is read into the cache without a copy asking
def start_env(extra, sd_home=False):
    r = tempfile.mkdtemp(prefix="gba.", dir=PARENT)
    if sd_home: os.makedirs(os.path.join(r, "sda:", ".gcremote")); Path(r, "sda:", ".gcremote", "config.ini").write_text("[backup]\ncache_roms = on\n")
    else: os.makedirs(os.path.join(r, "flippyroot")); os.mkdir(os.path.join(r, "sda:"))
    open(os.path.join(r, "gba.link"), "w").close()
    lg = open(os.path.join(r, "server.log"), "wb")
    pr = subprocess.Popen([BIN], cwd=r, stdout=lg, stderr=subprocess.STDOUT,
                          env=dict(os.environ, TZ="UTC", GCREMOTE_TEST_GBA_TICK_MS="200", GCREMOTE_TEST_GBA_MEASURE_MS="100", GCREMOTE_TEST_LOG_LEVELS="1",
                                   LSAN_OPTIONS="suppressions=" + os.path.join(os.path.dirname(BIN), "lsan.supp"), **extra))
    time.sleep(3)
    ff = ftplib.FTP(); ff.connect("127.0.0.1", PORT, timeout=60); ff.login("a", "b")
    return r, pr, ff
ROMF = "/gbalink-2/TESTGAME [ATSE01].gba"
SAVF = "/gbalink-2/TESTGAME [ATSE01].sav"
r, pr, ff = start_env({"GCREMOTE_TEST_GBA_SLOW": "8"})                       # 1 MB in about 8 s
ins_cache = Path(r, "flippyroot", ".gcremote", "gba")
def ins_files(): return sorted(os.listdir(ins_cache)) if ins_cache.is_dir() else []
def ins_rom(): return [n for n in ins_files() if n.endswith(".gba") and os.path.getsize(ins_cache / n) == len(rom)]
def ins_part(): return [n for n in ins_files() if n.endswith(".part")]
def dumps(): return cable_log(r).count("dump")
def slog(): return open(os.path.join(r, "server.log"), errors="replace").read()
put(r, "gba.sav", save); put(r, "gba.rom", rom)
check("insert: the read starts without a copy", until(lambda: dumps() == 1, 12), cable_log(r)[-6:])
check("insert: the log says it, device first", "  " + (D.GBALINK_FMT % 2) + ": reading TESTGAME [ATSE01] (1 MiB, about 1 min)" in slog(), slog()[-800:])
ins_new = bytes((i * 9 + 2) & 0xFF for i in range(0x8000))
t0 = time.time(); ff.storbinary("STOR " + SAVF, io.BytesIO(ins_new)); took = time.time() - t0
check("insert: a save written during the read does not wait for the whole read",
      Path(r, "gba.sav").read_bytes() == ins_new and took < 4 and not ins_rom(), (took, ins_files()))
check("insert: a copy that starts meanwhile follows the same read", get(ff, ROMF) == rom and dumps() == 1, cable_log(r)[-6:])
check("insert: the ROM is kept, no part file left", until(lambda: ins_rom() and not ins_part(), 12), ins_files())
check("insert: the read and the kept ROM in the log", (D.GBALINK_FMT % 2) + ": TESTGAME [ATSE01] read, kept in /" in slog(), slog()[-800:])
os.remove(os.path.join(r, "gba.rom"))
check("insert: out", until(lambda: folder(ff) == ["gba_bios.bin"], 8), folder(ff))
put(r, "gba.rom", rom)
check("insert: in again", until(lambda: folder(ff) == NAMES, 12), folder(ff))
time.sleep(1.5)
check("insert: a cartridge read before is not read again", dumps() == 1, cable_log(r)[-6:])
# taken out during the read: the read stops, the part file goes, it is no error
os.remove(os.path.join(r, "gba.rom"))
check("insert: out before a new read", until(lambda: folder(ff) == ["gba_bios.bin"], 8), folder(ff))
for n in ins_rom(): os.remove(ins_cache / n)
put(r, "gba.rom", rom)
check("insert: a new read starts", until(lambda: dumps() == 2 and ins_part(), 12), (cable_log(r)[-6:], ins_files()))
os.remove(os.path.join(r, "gba.rom"))
check("insert: taken out during the read: the part file is deleted", until(lambda: not ins_part() and not ins_rom() and "nothing kept" in slog(), 15), (ins_files(), slog()[-600:]))
check("insert: taken out during the read: an info line, not an error",
      "  " + (D.GBALINK_FMT % 2) + ": reading TESTGAME [ATSE01] stopped: the cartridge was taken out or changed, nothing kept" in slog() and
      "E " + (D.GBALINK_FMT % 2) + ": reading" not in slog(), slog()[-800:])
put(r, "gba.rom", rom)
check("insert: in again: read again and kept", until(lambda: dumps() == 3 and ins_rom() and not ins_part(), 20), (cable_log(r)[-6:], ins_files()))
stop(r, pr, ff)
# not enough room on the card that keeps the ROMs: not read on insertion; a copy still reads it
r, pr, ff = start_env({}, sd_home=True)
Path(r, "sda.free").write_text("1000\n")
put(r, "gba.sav", save); put(r, "gba.rom", rom)
check("insert: no room: the cartridge shows", until(lambda: folder(ff) == NAMES, 12), folder(ff))
time.sleep(1.5)
check("insert: no room: not read, the log says why", dumps() == 0 and
      (D.GBALINK_FMT % 2) + ": TESTGAME [ATSE01] not read on insertion: not enough room on /" + D.SDCARD_A + " (1 MiB needed)" in slog(), (cable_log(r)[-4:], slog()[-600:]))
os.remove(os.path.join(r, "sda.free"))
check("insert: no room: a copy still reads it", get(ff, ROMF) == rom and dumps() == 1, cable_log(r)[-4:])
stop(r, pr, ff)

# an EEPROM of unclear size (really 512 bytes) gets a save of 8 KiB that is refused or fails to write: the believed size stays 512 bytes
r, pr, ff = start(200, 300)
old512 = bytes((i * 7 + 5) & 0xFF for i in range(0x200))
put(r, "gba.unclear", b""); put(r, "gba.sav", old512); put(r, "gba.rom", rom)
check("eeprom, failed write: it is 512 bytes", until(lambda: save_size(ff) == 0x200, 12), save_size(ff))
put(r, "gba.failwrite", b"1\n")
try: ff.storbinary("STOR " + SAV, io.BytesIO(eep)); err = None
except ftplib.all_errors as e: err = str(e)
cl = "\n".join(cable_log(r))
check("eeprom, failed write: the upload fails", err is not None, err)
check("eeprom, failed write: the size was named only for the write, and 512 bytes again after it", cl.count("save size 8192") == 1 and cl.rstrip().split("save size ")[-1].split()[0] == "512", cable_log(r)[-8:])
check("eeprom, failed write: still 512 bytes, the old save is back", save_size(ff) == 0x200 and open(os.path.join(r, "gba.sav"), "rb").read() == old512, (save_size(ff), os.path.getsize(os.path.join(r, "gba.sav"))))
bk = os.path.join(r, "flippyroot", ".gcremote", "backups", "gba")
check("eeprom, failed write: the backup is of the old 512 bytes", os.path.isdir(bk) and [open(os.path.join(bk, n), "rb").read() for n in os.listdir(bk)] == [old512], os.listdir(bk) if os.path.isdir(bk) else None)
stop(r, pr, ff)

# the disc holds the shared bus (a disc image is being read: every FlippyDrive call answers busy): the backup of an old save and
# the ROM cache go to an SD card that has room; without one the refusal says that the FlippyDrive is busy
def busy_start(sd_free=None):
    r = tempfile.mkdtemp(prefix="gba.", dir=PARENT)
    os.makedirs(os.path.join(r, "flippyroot")); os.mkdir(os.path.join(r, "sda:"))
    open(os.path.join(r, "gba.link"), "w").close(); open(os.path.join(r, "dvddrive"), "w").close()
    d = bytearray(os.urandom(8 << 20)); d[0:6] = b"GIKP70"; d[6] = 0; d[0x1C:0x20] = (0xC2339F3D).to_bytes(4, "big"); d[0x20:0x60] = b"Ikaruga".ljust(64, b"\0")
    open(os.path.join(r, "disc.iso"), "wb").write(d)
    if sd_free is not None: Path(r, "sda.free").write_text("%d\n" % sd_free)
    lg = open(os.path.join(r, "server.log"), "wb")
    pr = subprocess.Popen([BIN], cwd=r, stdout=lg, stderr=subprocess.STDOUT,
                          env=dict(os.environ, TZ="UTC", GCREMOTE_TEST_GBA_TICK_MS="200", GCREMOTE_TEST_GBA_MEASURE_MS="100", GCREMOTE_TEST_LOG_LEVELS="1", GCREMOTE_TEST_DISC_BUS="1",
                                   LSAN_OPTIONS="suppressions=" + os.path.join(os.path.dirname(BIN), "lsan.supp")))
    time.sleep(3)
    ff = ftplib.FTP(); ff.connect("127.0.0.1", PORT, timeout=60); ff.login("a", "b")
    until(lambda: "disc: disc Ikaruga" in open(os.path.join(r, "server.log"), errors="replace").read(), 8)
    hold = ftplib.FTP(); hold.connect("127.0.0.1", PORT, timeout=60); hold.login("a", "b"); hold.voidcmd("TYPE I")
    conn = hold.transfercmd("RETR /" + D.DISC + "/Ikaruga [GIKP70].iso"); conn.recv(1000)       # the client stops reading: the disc stays open
    return r, pr, ff, (hold, conn)
for room in (None, 1000):
    r, pr, ff, held = busy_start(room)
    tag = "busy, " + ("SD card has room" if room is None else "no room on the SD card") + ": "
    put(r, "gba.sav", save); put(r, "gba.rom", rom)
    check(tag + "the cartridge shows", until(lambda: folder(ff) == NAMES, 12), folder(ff))
    sd_cache, fl_cache = Path(r, "sda:", ".gcremote", "gba"), Path(r, "flippyroot", ".gcremote", "gba")
    if room is None:
        check(tag + "the ROM read on insertion is kept on the SD card", until(lambda: sd_cache.is_dir() and any(n.endswith(".gba") for n in os.listdir(sd_cache)), 15), os.listdir(sd_cache) if sd_cache.is_dir() else None)
        check(tag + "nothing of it on the FlippyDrive", not fl_cache.exists())
    else:
        time.sleep(1.5)
        t = open(os.path.join(r, "server.log"), errors="replace").read()
        check(tag + "not read on insertion, the log says the FlippyDrive is busy", "TESTGAME [ATSE01] not read on insertion: the FlippyDrive is busy reading the disc and no SD card has room (1 MiB needed)" in t, t[-600:])
    new = bytes((i * 11 + 3) & 0xFF for i in range(0x8000))
    try:
        ff.storbinary("STOR " + SAVF, io.BytesIO(new)); upload = None
    except ftplib.all_errors as e: upload = str(e)
    sd_bk, fl_bk = Path(r, "sda:", ".gcremote", "backups", "gba"), Path(r, "flippyroot", ".gcremote", "backups")
    if room is None:
        check(tag + "the save is written", upload is None and Path(r, "gba.sav").read_bytes() == new, upload)
        check(tag + "the backup of the old save is on the SD card, not on the FlippyDrive", sd_bk.is_dir() and [n for n in os.listdir(sd_bk) if (sd_bk / n).read_bytes() == save] and not fl_bk.exists(), os.listdir(sd_bk) if sd_bk.is_dir() else None)
    else:
        check(tag + "the upload is refused, the reason is the busy FlippyDrive", upload is not None and "The FlippyDrive is busy reading the disc and no SD card has room for the backup" in upload and "could not make a backup" not in upload, upload)
        check(tag + "the cartridge keeps its save", Path(r, "gba.sav").read_bytes() == save)
    held[1].close()
    try: held[0].close()
    except Exception: pass
    stop(r, pr, ff)

# the backup cannot be made (the FlippyDrive is busy with the disc, no SD card has room): an upload of the other size is refused and the size stays
r, pr, ff, held = busy_start(1000)
put(r, "gba.unclear", b""); put(r, "gba.sav", old512); put(r, "gba.rom", rom)
check("eeprom, refused: it is 512 bytes", until(lambda: save_size(ff) == 0x200, 12), save_size(ff))
try: ff.storbinary("STOR " + SAV, io.BytesIO(eep)); err = None
except ftplib.all_errors as e: err = str(e)
check("eeprom, refused: the upload is refused for the busy FlippyDrive", err is not None and "busy reading the disc" in err, err)
check("eeprom, refused: the size was never named, it stays 512 bytes", "save size" not in "\n".join(cable_log(r)) and save_size(ff) == 0x200 and open(os.path.join(r, "gba.sav"), "rb").read() == old512, cable_log(r)[-6:])
held[1].close()
try: held[0].close()
except Exception: pass
stop(r, pr, ff)

# SMB requests that wait for the cable get an interim response (STATUS_PENDING); the final reply has the same async id
def pending(heads, command):
    pend = [h for h in heads if h["status"] == 0x103 and h["command"] == command and h["async"]]
    final = [h for h in heads if h["status"] != 0x103 and any(h["mid"] == p["mid"] for p in pend)]
    return pend and final and all(f["status"] == 0 and f["async"] == p["async"] for p in pend for f in final if f["mid"] == p["mid"])
r, pr, ff = start_env({"GCREMOTE_TEST_GBA_SLOW": "8"})                       # 1 MB in about 8 s
ins_cache = Path(r, "flippyroot", ".gcremote", "gba")
put(r, "gba.sav", save); put(r, "gba.rom", rom)
until(lambda: dumps() == 1, 12)
out = os.path.join(r, "interim.gba")
res, heads = watched_smbclient(PORT + 3, 'get "gbalink-2\\TESTGAME [ATSE01].gba" "%s"' % out)
check("interim: an SMB copy of a ROM being read gets the right data", res.returncode == 0 and Path(out).read_bytes() == rom, res.stdout + res.stderr)
check("interim: the READ waiting for the cable gets STATUS_PENDING, the final reply the same async id", pending(heads, 8), [h for h in heads if h["async"]])
os.remove(os.path.join(r, "gba.rom"))
check("interim: out", until(lambda: folder(ff) == ["gba_bios.bin"], 8), folder(ff))
for n in ins_rom(): os.remove(ins_cache / n)
put(r, "gba.rom", rom)
until(lambda: dumps() == 2, 12)
res, heads = watched_smbclient(PORT + 3, 'scopy "gbalink-2\\TESTGAME [ATSE01].gba" "%s\\interim.gba"' % D.SDCARD_A)
check("interim: a server-side copy of a ROM being read gets the right data",
      res.returncode == 0 and Path(r, "sda:", "interim.gba").read_bytes() == rom, res.stdout + res.stderr)
check("interim: the CopyChunk waiting for the cable gets STATUS_PENDING, the final reply the same async id", pending(heads, 11), [h for h in heads if h["async"]])
res, heads = watched_smbclient(PORT + 3, 'get "gbalink-2\\TESTGAME [ATSE01].gba" "%s"' % out)
check("interim: a ROM read from the cache gets no STATUS_PENDING", res.returncode == 0 and not [h for h in heads if h["status"] == 0x103], heads)
stop(r, pr, ff)

print("\ngba: %d passed, %d failed" % (passes, len(fails)))
for n in fails: print("  FAILED:", n)
sys.exit(1 if fails else 0)
