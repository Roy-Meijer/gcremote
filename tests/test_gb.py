#!/usr/bin/env python3
"""A Game Boy cartridge in the Player as /gbplayer (tests/fakegba.c plays the Player and the cartridge).
Saves: read, written under any name, backed up first, read back and compared, cleared, refused when wrong.
usage: test_gb.py <host binary> <parent dir>"""
import devnames as D
import ftplib, io, os, subprocess, sys, tempfile, time
from pathlib import Path
from smb_copy import signed_copy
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

def start(ctype, save, title=b"TESTGB", extra_ini="", code=None, entry=b"", env=None, sd=True, pending_saves=None):
    run = tempfile.mkdtemp(prefix="gb.", dir=PARENT)
    os.makedirs(os.path.join(run, "flippyroot", ".gcremote"))
    if sd:
        os.mkdir(os.path.join(run, "sda:"))
    if pending_saves:
        pending = Path(run, "sda:", ".gcremote", "pending-saves")
        pending.mkdir(parents=True)
        for name, data in pending_saves.items():
            (pending / name).write_bytes(data)
    open(os.path.join(run, "flippyroot", ".gcremote", "config.ini"), "w").write("[gba]\nenabled = off\n" + extra_ini)
    open(os.path.join(run, "gb.rom"), "wb").write(header(title, ctype, code, entry) + bytes(0x8000 - 0x150))
    open(os.path.join(run, "gb.sav"), "wb").write(save)
    p, f = launch(run, env)
    return run, p, f

def launch(run, env=None):
    log = open(os.path.join(run, "server.log"), "wb")
    p = subprocess.Popen([BIN], cwd=run, stdout=log, stderr=subprocess.STDOUT,
                         env=dict(os.environ, TZ="UTC", LSAN_OPTIONS="suppressions=" + os.path.join(os.path.dirname(BIN), "lsan.supp"), **(env or {})))
    time.sleep(5)
    f = ftplib.FTP(); f.connect("127.0.0.1", PORT, timeout=60); f.login("a", "b")
    return p, f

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
run, p, f = start(0x03, save, extra_ini="[backup]\ncache_roms = off\n", env={"GCREMOTE_TEST_WRITE_MS": "650"})
names = sorted(f.nlst(("/" + D.GBPLAYER)))
check("the cartridge shows as .gb and .sav", names == ["TESTGB.gb", "TESTGB.sav"], names)
check("the save reads as it is on the cartridge", get(f, ("/" + D.GBPLAYER + "/TESTGB.sav")) == save)

sd = Path(run, "sda:")
for name, expected in (("TESTGB.gb", Path(run, "gb.rom").read_bytes()), ("TESTGB.sav", save)):
    result, traffic = signed_copy(PORT + 3, D.GBPLAYER + "\\" + name, D.SDCARD_A + "\\" + name)
    copied = sd / name
    print(f"SMB Game Boy Player to SD ({name}): {traffic[0]} bytes in, {traffic[1]} bytes out")
    check(f"{name}: signed SMB offload to SD, byte for byte", result.returncode == 0 and
          all(0 < n < 8192 for n in traffic) and copied.is_file() and copied.read_bytes() == expected,
          (result.stdout, result.stderr, traffic))
(sd / "new.sav").write_bytes(new)
result, traffic = signed_copy(PORT + 3, D.SDCARD_A + r"\new.sav", D.GBPLAYER + r"\Pokemon - Red Version (USA).sav")
pending = sd / ".gcremote" / "pending-saves"
files = list(pending.glob("*.sav"))
check("SMB close returns with the new save staged on SD and before the cartridge write",
      len(files) == 1 and files[0].read_bytes() == new and sav(run) == save,
      (result.stdout, result.stderr, files))
deadline = time.monotonic() + 5
while list(pending.glob("*.sav")) and time.monotonic() < deadline:
    time.sleep(0.02)
check("SD to Game Boy Player: a .sav under any name is imported locally",
      result.returncode == 0 and all(0 < n < 8192 for n in traffic) and sav(run) == new
      and not list(pending.glob("*.sav")),
      (result.stdout, result.stderr, traffic))
import re
check("a backup is named with a fingerprint of the cartridge", len(backups(run)) == 1 and re.search(r"-TESTGB \[[0-9a-f]{8}\]\.sav$", backups(run)[0]), backups(run))
fp1 = backups(run)[0][-17:]
check("the old save was backed up first", len(backups(run)) == 1 and
      open(os.path.join(run, "flippyroot", ".gcremote", "backups", "gb", backups(run)[0]), "rb").read() == save, backups(run))
(sd / "wrong.sav").write_bytes(b"wrong size")
result, _ = signed_copy(PORT + 3, D.SDCARD_A + r"\wrong.sav", D.GBPLAYER + r"\wrong.sav")
check("wrong-size SMB copy reports a failed import and leaves the save alone",
      b"NT_STATUS_INVALID_PARAMETER" in result.stdout + result.stderr and sav(run) == new,
      (result.stdout, result.stderr))
check("it was read back after the write", "gb save verify" in cable(run), cable(run))
check("the folder shows the cartridge's own names again", sorted(f.nlst(("/" + D.GBPLAYER))) == ["TESTGB.gb", "TESTGB.sav"], f.nlst(("/" + D.GBPLAYER)))
check("reading it now gives the new save", get(f, ("/" + D.GBPLAYER + "/TESTGB.sav")) == new)

writes = cable(run).count("gb save write")
f.storbinary(("STOR /" + D.GBPLAYER + "/TESTGB.sav"), io.BytesIO(new))
check("the same save again: nothing written, no new backup", cable(run).count("gb save write") == writes and len(backups(run)) == 1, cable(run))

# a write that comes out wrong once is written again
open(os.path.join(run, "gb.corrupt"), "w").write("1\n")
f.storbinary(("STOR /" + D.GBPLAYER + "/TESTGB.sav"), io.BytesIO(save))
check("a write that reads back wrong is written again", sav(run) == save and cable(run).count("gb save write") == writes + 2, cable(run))

# a cartridge that keeps writing wrong: the old save is put back, an error comes back
open(os.path.join(run, "gb.corrupt"), "w").write("2\n")
try:
    f.storbinary(("STOR /" + D.GBPLAYER + "/TESTGB.sav"), io.BytesIO(new)); check("a cartridge that always writes wrong: an error", False)
except ftplib.error_perm as e:
    check("a cartridge that always writes wrong: an error with the reason", "read back" in str(e), str(e))
open(os.path.join(run, "gb.corrupt"), "w").write("0\n")
check("then the old save was put back", sav(run) == save)
check("the backup of the old save is there", any(open(os.path.join(run, "flippyroot", ".gcremote", "backups", "gb", b), "rb").read() == save for b in backups(run)))

# wrong size and not a save
try:
    f.storbinary(("STOR /" + D.GBPLAYER + "/x.sav"), io.BytesIO(b"x" * 100)); check("wrong size refused", False)
except ftplib.error_perm as e:
    check("wrong size refused", "size" in str(e), str(e))
check("the save is untouched after a refused upload", sav(run) == save)
try:
    f.storbinary(("STOR /" + D.GBPLAYER + "/TESTGB.gb"), io.BytesIO(b"rom")); check("the ROM cannot be written", False)
except ftplib.error_perm:
    check("the ROM cannot be written", True)
try:
    f.storbinary(("STOR /" + D.GBPLAYER + "/notes.txt"), io.BytesIO(b"hello")); check("a file that is not a .sav is refused", False)
except ftplib.error_perm:
    check("a file that is not a .sav is refused", True)
try:
    f.rename(("/" + D.GBPLAYER + "/TESTGB.sav"), ("/" + D.GBPLAYER + "/other.sav")); check("rename refused", False)
except ftplib.error_perm:
    check("rename refused", True)

# a save with 48 extra bytes is only a clock trailer on an MBC3; on an MBC1 it is a wrong size
try:
    f.storbinary(("STOR /" + D.GBPLAYER + "/emu.sav"), io.BytesIO(new + bytes(48))); check("MBC1: a save 48 bytes too long is refused", False)
except ftplib.error_perm as e:
    check("MBC1: a save 48 bytes too long is refused", "size" in str(e), str(e))

# delete = backup (unless the newest backup is this very save), then clear
bk_dir = os.path.join(run, "flippyroot", ".gcremote", "backups", "gb")
f.storbinary(("STOR /" + D.GBPLAYER + "/TESTGB.sav"), io.BytesIO(new))                 # a save that has no backup yet
n = len(backups(run))
f.delete(("/" + D.GBPLAYER + "/TESTGB.sav"))
check("delete clears the save after a backup", sav(run) == bytes(0x8000) and len(backups(run)) == n + 1 and
      any(open(os.path.join(bk_dir, b), "rb").read() == new for b in backups(run)), (n, backups(run)))
check("a cleared save reads as zeros", get(f, ("/" + D.GBPLAYER + "/TESTGB.sav")) == bytes(0x8000))
Path(run, "gb.failwrite").write_text("1\n")
result, _ = signed_copy(PORT + 3, D.SDCARD_A + r"\TESTGB.sav", D.GBPLAYER + r"\pending.sav")
deadline = time.monotonic() + 6
while "cart save not verified" not in Path(run, "server.log").read_text() and time.monotonic() < deadline:
    time.sleep(0.02)
files = list(pending.glob("*.sav"))
check("a failed cartridge write leaves the new save on SD for manual recovery",
      result.returncode == 0 and len(files) == 1 and files[0].read_bytes() == save
      and sav(run) == bytes(0x8000) and "cart save not verified" in Path(run, "server.log").read_text(),
      (result.stdout, result.stderr, files))
retry_name = files[0].name if len(files) == 1 else "missing.sav"
stop(p, f, run)

# ---- a pending save found after reboot: offer it, but never write without confirmation ----
run, p, f = start(0x03, bytes(0x8000), extra_ini="[security]\nremote_pad = on\n",
                  pending_saves={retry_name: save, "gb-00000000.sav": new})
pending = Path(run, "sda:", ".gcremote", "pending-saves")
log_path = Path(run, "server.log")
prompt = "pending save for TESTGB: choose Retry, Later or Keep on the TV"

def wait_for(predicate, seconds=8):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        if predicate():
            return True
        time.sleep(0.05)
    return predicate()

check("detecting a cartridge with a pending save offers recovery but does not write",
      wait_for(lambda: prompt in log_path.read_text()) and "gb save write" not in cable(run))
f.sendcmd("SITE PAD B:100")
f.sendcmd("SITE PAD A:100")
check("Later leaves the pending file alone and dismisses the prompt for this insertion",
      (pending / retry_name).is_file() and "gb save write" not in cable(run))

rom = Path(run, "gb.rom")
hidden = rom.with_suffix(".removed")
removed = "gbplayer: not found"
rom.rename(hidden)
check("the reader detects the cartridge was removed", wait_for(lambda: removed in log_path.read_text()))
hidden.rename(rom)
check("reinserting the same game offers recovery again",
      wait_for(lambda: log_path.read_text().count(prompt) == 2))
f.sendcmd("SITE PAD A:100")
check("Retry writes and verifies only the matching save, then removes its pending file",
      wait_for(lambda: not (pending / retry_name).exists()) and sav(run) == save
      and "gb save verify" in cable(run) and (pending / "gb-00000000.sav").read_bytes() == new)
stop(p, f, run)

# ---- Keep is per pending file, does not write the cartridge, and survives restart ----
run, p, f = start(0x03, bytes(0x8000), extra_ini="[security]\nremote_pad = on\n",
                  pending_saves={retry_name: save})
sd = Path(run, "sda:")
pending = sd / ".gcremote" / "pending-saves"
kept = pending / "kept"
kept.mkdir()
first = kept / f"{Path(retry_name).stem}-1.sav"
second = kept / f"{Path(retry_name).stem}-2.sav"
first.write_bytes(new)
log_path = Path(run, "server.log")
check("a pending save is offered before Keep", wait_for(lambda: prompt in log_path.read_text()))
f.sendcmd("SITE PAD X:100")
check("Keep does not write the cartridge or replace an earlier archived save",
      wait_for(lambda: not (pending / retry_name).exists()) and second.is_file()
      and second.read_bytes() == save and first.read_bytes() == new and "gb save write" not in cable(run))
stop(p, f, run)
p, f = launch(run)
cartridge = "/" + D.GBPLAYER + "/TESTGB.sav"
check("the kept save is no longer offered after restart", get(f, cartridge) == bytes(0x8000)
      and prompt not in log_path.read_text() and "unverified cart save:" not in log_path.read_text())
(sd / "later.sav").write_bytes(new)
result, _ = signed_copy(PORT + 3, D.SDCARD_A + r"\later.sav", D.GBPLAYER + r"\later.sav")
check("the kept save does not block future SMB saves to the same cartridge",
      result.returncode == 0 and wait_for(lambda: "save of TESTGB written" in log_path.read_text())
      and sav(run) == new and second.read_bytes() == save, (result.stdout, result.stderr))
stop(p, f, run)

# ---- a hack with the same title: its backups do not mix with the original's ----
run, p, f = start(0x03, save, entry=b"\xC3\x50\x01")
f.storbinary(("STOR /" + D.GBPLAYER + "/TESTGB.sav"), io.BytesIO(new))
bk = backups(run)
check("a cartridge with another header gets another fingerprint", len(bk) == 1 and bk[0][-17:] != fp1, (bk, fp1))
stop(p, f, run)

# ---- a colour game with a game code ----
run, p, f = start(0x03, save, title=b"TESTGBC", code=b"ABCD")
check("a colour game shows its game code", sorted(f.nlst(("/" + D.GBPLAYER))) == ["TESTGBC [ABCD].gb", "TESTGBC [ABCD].sav"], f.nlst(("/" + D.GBPLAYER)))
stop(p, f, run)

# ---- autobackup_saves = off: nothing kept, the save is still replaced ----
run, p, f = start(0x03, save, extra_ini="[backup]\nautobackup_saves = off\n",
                  env={"GCREMOTE_TEST_WRITE_MS": "650"}, sd=False)
Path(run, "new.sav").write_bytes(new)
r = subprocess.run(["smbclient", "-p", str(PORT + 3), "//127.0.0.1/gamecube",
                    "-U", "gc%gamecube", "-m", "SMB3", "--client-protection=sign",
                    "-c", f"put new.sav {D.GBPLAYER}\\TESTGB.sav"],
                   cwd=run, capture_output=True, timeout=20)
check("autobackup_saves = off: SMB waits for verification, even without SD",
      r.returncode == 0 and sav(run) == new and "gb save verify" in cable(run)
      and not backups(run) and not list(Path(run).glob("*/.gcremote/pending-saves")),
      (r.stdout, r.stderr, cable(run), backups(run)))
stop(p, f, run)

# ---- an MBC3 cartridge (with a clock): an emulator's save with the clock trailer is taken without it ----
run, p, f = start(0x10, save, title=b"TESTMBC3")
f.storbinary(("STOR /" + D.GBPLAYER + "/emu.sav"), io.BytesIO(new + bytes(48)))
check("MBC3: a save with an RTC trailer is taken without it", sav(run) == new)
stop(p, f, run)

# ---- a cartridge type whose save is behind chip registers: read only ----
run, p, f = start(0xFC, save, title=b"TESTCAM")
check("a camera cartridge's save can be read", get(f, ("/" + D.GBPLAYER + "/TESTCAM.sav")) == save)
try:
    f.storbinary(("STOR /" + D.GBPLAYER + "/TESTCAM.sav"), io.BytesIO(new)); check("a camera cartridge's save cannot be written", False)
except ftplib.error_perm as e:
    check("a camera cartridge's save cannot be written: says why", "only be read" in str(e), str(e))
check("nothing was backed up or written", not backups(run) and sav(run) == save and "gb save write" not in cable(run), cable(run))
stop(p, f, run)

# ---- an MBC2 cartridge: 4 bits per byte, the upper half does not count ----
mbc2 = bytes(0xF0 | (i & 15) for i in range(512))
run, p, f = start(0x06, mbc2, title=b"TESTMBC2")
same_low = bytes(0x00 | (i & 15) for i in range(512))                 # the same nibbles, other upper halves
writes = cable(run).count("gb save write")
f.storbinary(("STOR /" + D.GBPLAYER + "/TESTMBC2.sav"), io.BytesIO(same_low))
check("MBC2: the same low nibbles count as the same save", cable(run).count("gb save write") == writes, cable(run))
other = bytes(0xF0 | ((i + 3) & 15) for i in range(512))
f.storbinary(("STOR /" + D.GBPLAYER + "/TESTMBC2.sav"), io.BytesIO(other))
check("MBC2: other nibbles are written and verified", sav(run) == other and "gb save verify" in cable(run), cable(run))
stop(p, f, run)

# ---- a write that takes longer than the request wait is never abandoned (the worker owns the buffer) ----
run, p, f = start(0x03, save, env={"GCREMOTE_TEST_REQ_WAIT_MS": "1000", "GCREMOTE_TEST_WRITE_MS": "3500"})
t0 = time.time()
try:
    f.storbinary(("STOR /" + D.GBPLAYER + "/TESTGB.sav"), io.BytesIO(new)); slow_ok = True
except ftplib.Error as e:
    slow_ok = str(e)
check("a slow write (longer than the old limit) is waited for", slow_ok is True and time.time() - t0 > 3, slow_ok)
check("... and the cartridge holds the new save", sav(run) == new)
check("... and the next request was not answered with a stale result", get(f, ("/" + D.GBPLAYER + "/TESTGB.sav")) == new)
stop(p, f, run)

# ---- a failed write: the old save goes back, checked, and the answer says so ----
run, p, f = start(0x03, save)
open(os.path.join(run, "gb.failwrite"), "w").write("1\n")
try:
    f.storbinary(("STOR /" + D.GBPLAYER + "/TESTGB.sav"), io.BytesIO(new)); check("a write that fails half way: an error", False)
except ftplib.error_perm as e:
    check("a write that fails half way: the old save was put back, says so", "put back" in str(e) and "could not be written" in str(e), str(e))
check("the cartridge holds the old save again, whole", sav(run) == save)
check("the old save is in the backups", any(open(os.path.join(run, "flippyroot", ".gcremote", "backups", "gb", b), "rb").read() == save for b in backups(run)), backups(run))
check("the restore was read back", cable(run).count("gb save verify") >= 1, cable(run))
check("the log says what happened", "the old save is back and checked" in open(os.path.join(run, "server.log"), errors="replace").read())
check("the folder still gives the old save", get(f, ("/" + D.GBPLAYER + "/TESTGB.sav")) == save)
stop(p, f, run)

# ---- the write fails and the old save cannot be put back either (backup off: one is made anyway) ----
run, p, f = start(0x03, save, extra_ini="[backup]\nautobackup_saves = off\n")
open(os.path.join(run, "gb.failwrite"), "w").write("3\n")
try:
    f.storbinary(("STOR /" + D.GBPLAYER + "/TESTGB.sav"), io.BytesIO(new)); check("write and restore fail: an error", False)
except ftplib.error_perm as e:
    check("write and restore fail: says the cartridge may hold a mix and where the backup is", "mix" in str(e) and "backups folder" in str(e), str(e))
check("an emergency backup of the old save exists although backups are off", len(backups(run)) == 1 and
      open(os.path.join(run, "flippyroot", ".gcremote", "backups", "gb", backups(run)[0]), "rb").read() == save, backups(run))
check("the cartridge holds neither the old nor the new save (half written)", sav(run) != save and sav(run) != new)
open(os.path.join(run, "gb.failwrite"), "w").write("0\n")
f.storbinary(("STOR /" + D.GBPLAYER + "/TESTGB.sav"), io.BytesIO(save))
check("putting the save back by hand works afterwards", sav(run) == save)
stop(p, f, run)

# ---- a stop during a write is refused until the write is done (FORCE goes ahead, tests/test_exit_force.py) ----
import threading
for act, code in (("EXIT", 0), ("REBOOT", 55)):
    run, p, f = start(0x03, save, env={"GCREMOTE_TEST_WRITE_MS": "4000"})
    res = {}
    def up():
        try: f.storbinary(("STOR /" + D.GBPLAYER + "/TESTGB.sav"), io.BytesIO(new)); res["ok"] = True
        except Exception as e: res["ok"] = str(e)
    th = threading.Thread(target=up); th.start()
    time.sleep(1.5)
    g = ftplib.FTP(); g.connect("127.0.0.1", PORT, timeout=60); g.login("a", "b")
    try: reply = g.sendcmd("SITE " + act)
    except ftplib.error_temp as e: reply = str(e)
    check("SITE %s during a write is refused and names the save write" % act, reply.startswith("450 busy:") and "save write" in reply and p.poll() is None, reply)
    th.join(30)
    check("SITE %s: the upload itself was answered ok and the cartridge holds it" % act, res.get("ok") is True and sav(run) == new, res)
    time.sleep(1)
    reply = g.sendcmd("SITE " + act)
    try: rc = p.wait(30)
    except subprocess.TimeoutExpired: rc = None
    check("SITE %s after the write works" % act, reply.startswith("200") and rc == code, (reply, rc))
    try: g.close(); f.close()
    except Exception: pass

# ---- the clock trailer: only the MBC3 types that have a clock (0F, 10) take it; 11-13 have none ----
for ct in (0x11, 0x12, 0x13):
    run, p, f = start(ct, save, title=b"TESTMBC3")
    try:
        f.storbinary(("STOR /" + D.GBPLAYER + "/emu.sav"), io.BytesIO(new + bytes(48))); check("type %02x has no clock: a save with a trailer is refused" % ct, False)
    except ftplib.error_perm as e:
        check("type %02x has no clock: a save with a trailer is refused" % ct, "size" in str(e), str(e))
    check("type %02x: nothing was written" % ct, sav(run) == save)
    stop(p, f, run)
run, p, f = start(0x0F, save, title=b"TESTMBC3")
f.storbinary(("STOR /" + D.GBPLAYER + "/emu.sav"), io.BytesIO(new + bytes(44)))
check("type 0F (MBC3+TIMER): a 44 byte clock trailer is taken", sav(run) == new)
stop(p, f, run)

# ---- backups from before the fingerprint ("<title>.sav") count for the "unchanged" check and for retention ----
run, p, f = start(0x03, save, extra_ini="[backup]\nsave_backups_kept = 2\n")
bkd = os.path.join(run, "flippyroot", ".gcremote", "backups", "gb")
os.makedirs(bkd)
other = bytes((i * 7 + 3) & 0xFF for i in range(0x8000))
open(os.path.join(bkd, "20261201-100000-TESTGB.sav"), "wb").write(other)
open(os.path.join(bkd, "20261201-110000-TESTGB.sav"), "wb").write(save)          # the newest backup holds what the cartridge holds now
f.storbinary(("STOR /" + D.GBPLAYER + "/TESTGB.sav"), io.BytesIO(new))
check("an old-style backup equal to the cartridge's save: no new copy", backups(run) == ["20261201-100000-TESTGB.sav", "20261201-110000-TESTGB.sav"], backups(run))
f.storbinary(("STOR /" + D.GBPLAYER + "/TESTGB.sav"), io.BytesIO(save))
b = backups(run)
check("the next write backs up the new content; the old-style backups are kept (a hack may share the title)", len(b) == 3 and "20261201-100000-TESTGB.sav" in b and "20261201-110000-TESTGB.sav" in b and sum(bool(re.search(r"TESTGB \[[0-9a-f]{8}\]\.sav$", x)) for x in b) == 1, b)
f.storbinary(("STOR /" + D.GBPLAYER + "/TESTGB.sav"), io.BytesIO(other))
f.storbinary(("STOR /" + D.GBPLAYER + "/TESTGB.sav"), io.BytesIO(new))
b = backups(run)
fp = [x for x in b if re.search(r"TESTGB \[[0-9a-f]{8}\]\.sav$", x)]
check("retention still limits the fingerprinted backups to 2, and never touches the old-style ones", len(fp) == 2 and len(b) == 4 and "20261201-100000-TESTGB.sav" in b, b)
stop(p, f, run)

# ---- two clients writing the same .sav at once: the second is told it is busy ----
import threading
class Slow(io.BytesIO):
    def read(self, n=-1):
        if self.tell() == 0: time.sleep(3)
        return super().read(n)
run, p, f = start(0x03, save)
g = ftplib.FTP(); g.connect("127.0.0.1", PORT, timeout=60); g.login("a", "b")
res = {}
def first():
    try: f.storbinary(("STOR /" + D.GBPLAYER + "/TESTGB.sav"), Slow(new)); res["a"] = True
    except Exception as e: res["a"] = str(e)
th = threading.Thread(target=first); th.start()
time.sleep(1)
try:
    g.storbinary(("STOR /" + D.GBPLAYER + "/TESTGB.sav"), io.BytesIO(save)); check("a second writer of the same save is refused", False)
except ftplib.error_perm as e:
    check("a second writer of the same save is refused, with a reason", "Another transfer" in str(e), str(e))
th.join(30)
check("the first writer is not disturbed", res.get("a") is True and sav(run) == new, (res, ))
g.storbinary(("STOR /" + D.GBPLAYER + "/TESTGB.sav"), io.BytesIO(save))
check("afterwards a new write is accepted again", sav(run) == save)
g.quit()
stop(p, f, run)

print("\ngb: %d passed, %d failed" % (passes, len(fails)))
for n in fails: print("  FAILED:", n)
sys.exit(1 if fails else 0)
