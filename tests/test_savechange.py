#!/usr/bin/env python3
"""Save changes on a GBA cartridge (tests/fakegba.c): ROM reads during a change, requests that never reach the
cartridge, busy verifies, two changes at once, leaving while a write runs.
usage: test_savechange.py <host binary> <parent dir>"""
import ftplib, io, os, subprocess, sys, tempfile, threading, time
BIN, PARENT = sys.argv[1:3]
PORT = int(os.environ.get("FTP_PORT", "2121"))
passes, fails = 0, []
def check(n, c, d=""):
    global passes
    if c: passes += 1
    else: fails.append(n); print("FAIL", n, repr(d)[:500])

hdr = bytearray(0xC0); hdr[0xA0:0xAC] = b"TESTGAME    "; hdr[0xAC:0xB0] = b"ATSE"; hdr[0xB0:0xB2] = b"01"
rom = bytes(hdr) + bytes((i * 13) & 0xFF for i in range((1 << 20) - 0xC0))
save = bytes((i * 5 + 1) & 0xFF for i in range(0x8000))
new = bytes((i * 3) & 0xFF for i in range(0x8000))
SAV = "/gba-link-2/TESTGAME [ATSE01].sav"
ROM = "/gba-link-2/TESTGAME [ATSE01].gba"

def start(env=None):
    run = tempfile.mkdtemp(prefix="savechg.", dir=PARENT)
    os.makedirs(os.path.join(run, "flippyroot", ".gcremote")); os.mkdir(os.path.join(run, "sda:"))
    open(os.path.join(run, "flippyroot", ".gcremote", "config.ini"), "w").write("[backup]\ncache_roms = on\n")
    open(os.path.join(run, "gba.rom"), "wb").write(rom)
    open(os.path.join(run, "gba.sav"), "wb").write(save)
    log = open(os.path.join(run, "server.log"), "wb")
    p = subprocess.Popen([BIN], cwd=run, stdout=log, stderr=subprocess.STDOUT,
                         env=dict(os.environ, TZ="UTC", LSAN_OPTIONS="suppressions=" + os.path.join(os.path.dirname(BIN), "lsan.supp"), **(env or {})))
    time.sleep(4)
    return run, p, conn()
def conn():
    f = ftplib.FTP(); f.connect("127.0.0.1", PORT, timeout=120); f.login("a", "b"); return f
def stop(p, run):
    p.send_signal(15)
    try: p.wait(10)
    except subprocess.TimeoutExpired: p.kill()
    t = open(os.path.join(run, "server.log"), errors="replace").read()
    check("server clean", "Sanitizer" not in t and "runtime error" not in t, t[-500:])
    return t
def cable(run):
    q = os.path.join(run, "gba.log")
    return open(q).read().split("\n") if os.path.exists(q) else []
def sav(run): return open(os.path.join(run, "gba.sav"), "rb").read()
def get(f, path):
    b = io.BytesIO(); f.retrbinary("RETR " + path, b.write); return b.getvalue()
def stor_async(f, data, res):
    def go():
        try: f.storbinary("STOR " + SAV, io.BytesIO(data)); res["r"] = True
        except Exception as e: res["r"] = str(e)
    th = threading.Thread(target=go); th.start(); return th

# ---- a ROM read by another client during a failing save change: the old save still goes back ----
run, p, f = start({"GCREMOTE_TEST_WRITE_MS": "2500"})
open(os.path.join(run, "gba.failwrite"), "w").write("1\n")
res = {}
th = stor_async(f, new, res)
time.sleep(1.0)
g = conn()
rom_res = {}
def rd():
    try: rom_res["d"] = get(g, ROM)
    except Exception as e: rom_res["d"] = str(e)
th2 = threading.Thread(target=rd); th2.start()
th.join(60); th2.join(60)
check("ROM read during a failing change: the restore still happened", "put back" in str(res.get("r")), res)
check("... the cartridge holds the old save, whole", sav(run) == save)
check("... the ROM read finished after the change", rom_res.get("d") == rom, str(rom_res)[:100])
stop(p, run)

# ---- a request that never reached the cartridge: nothing written, nothing "restored" ----
run, p, f = start({"GCREMOTE_TEST_DROP_WRITE": "1"})
try:
    f.storbinary("STOR " + SAV, io.BytesIO(new)); check("a write that is not taken: an error", False)
except ftplib.error_perm as e:
    check("a write that is not taken: an error that says the GBA did not answer", "did not answer" in str(e), str(e))
check("nothing was written to the cartridge (and no restore write)", "save write" not in cable(run) and sav(run) == save, cable(run))
f.storbinary("STOR " + SAV, io.BytesIO(new))
check("the next write works", sav(run) == new)
t = stop(p, run)
check("the log says nothing was written", "was not written" in t, t[-300:])

# ---- the first write reached the cartridge but read back wrong, the second try is not taken: the old save goes back ----
run, p, f = start({"GCREMOTE_TEST_DROP_WRITE": "2"})
open(os.path.join(run, "gba.corrupt"), "w").write("1\n")
try:
    f.storbinary("STOR " + SAV, io.BytesIO(new)); check("a second write that is not taken: an error", False)
except ftplib.error_perm as e:
    check("a second write that is not taken: the old save was put back (not 'did not answer')", "put back" in str(e) and "did not answer" not in str(e), str(e))
check("... the cartridge holds the old save again", sav(run) == save, cable(run))
check("... a restore write did happen", cable(run).count("save write") == 2, cable(run))
check("... the cached save is the old one", get(f, SAV) == save)
t = stop(p, run)
check("... the log does not say 'was not written'", "was not written" not in t, t[-400:])

# ---- the old save cannot be read (not taken three times): the GBA did not answer, no code 88 ----
run, p, f = start({"GCREMOTE_TEST_DROP_READ": "3"})
try:
    f.storbinary("STOR " + SAV, io.BytesIO(new)); check("an unreadable old save: an error", False)
except ftplib.error_perm as e:
    check("an unreadable old save: the GBA did not answer", "did not answer" in str(e) and "88" not in str(e), str(e))
check("... nothing was written", "save write" not in cable(run) and sav(run) == save, cable(run))
stop(p, run)

# ---- a write that went through but whose read-back is not taken: told apart from a failed write ----
run, p, f = start({"GCREMOTE_TEST_DROP_VERIFY": "3"})
try:
    f.storbinary("STOR " + SAV, io.BytesIO(new)); check("a read-back that is not taken: an error", False)
except ftplib.error_perm as e:
    check("a read-back that is not taken: says the save did not read back", "read back" in str(e) and "could not be written" not in str(e), str(e))
check("... the old save is back", sav(run) == save, cable(run))
t = stop(p, run)
check("... the log says reading back failed, not writing", "reading back" in t and "writing failed" not in t, t[-400:])

# ---- verifies that get BUSY are retried; the write is not taken for failed ----
run, p, f = start({"GCREMOTE_TEST_BUSY_VERIFY": "3"})
f.storbinary("STOR " + SAV, io.BytesIO(new))
check("busy verifies: the write counts as done", sav(run) == new and cable(run).count("save write") == 1, cable(run))
check("busy verifies: the cached save is the new one", get(f, SAV) == new)
stop(p, run)

# ---- a clear while an upload is being written: refused, the upload is not disturbed ----
run, p, f = start({"GCREMOTE_TEST_WRITE_MS": "3000"})
res = {}
th = stor_async(f, new, res)
time.sleep(1.2)
g = conn()
try:
    g.delete(SAV); dele = "ok"
except ftplib.Error as e:
    dele = str(e)
th.join(60)
check("a clear during a write is refused", "changing this save" in dele, dele)
check("the upload finished and the cartridge holds it", res.get("r") is True and sav(run) == new, (res, cable(run)))
check("only one write reached the cartridge", cable(run).count("save write") == 1 and cable(run).count("save clear") == 0, cable(run))
stop(p, run)

# ---- leaving while a save write runs: SITE EXIT is refused (PLAN-crt-video.md 5.9 part 9), SITE EXIT FORCE leaves at once and does not wait for the write ----
run, p, f = start({"GCREMOTE_TEST_WRITE_MS": "20000", "GCREMOTE_TEST_HOLD_START": "1"})
res = {}
th = stor_async(f, new, res)
time.sleep(1.5)
g = conn()
try: g.sendcmd("SITE EXIT"); refused = None
except ftplib.error_temp as e: refused = str(e)
check("SITE EXIT is refused while a save write runs", refused is not None and refused.startswith("450 busy:") and "1 save write" in refused and p.poll() is None, refused)
t0 = time.time()
reply = g.sendcmd("SITE EXIT FORCE")
try: rc = p.wait(40)
except subprocess.TimeoutExpired: rc = None
el = time.time() - t0
t = open(os.path.join(run, "server.log"), errors="replace").read()
check("FORCE leaves without waiting for the write", rc == 0 and el < 15 and "FORCE: " in reply, (rc, el, reply))
check("the log says it was on purpose", "Left gcremote on purpose by a FORCE command" in t, t[-400:])
if rc is None: p.kill()
th.join(5)
# ---- a FORCE command that fails must leave nothing behind: no flag, no false warning (review finding 1) ----
# SITE RUN /missing.dol FORCE while a save write runs is accepted by the gate and then fails; START later (SIGTERM is START on the host build) must still wait for the save write
run, p, f = start({"GCREMOTE_TEST_WRITE_MS": "6000"})
res = {}
th = stor_async(f, new, res)
time.sleep(1.5)
g = conn()
try: g.sendcmd("SITE RUN /missing.dol FORCE"); failed_run = None
except ftplib.Error as e: failed_run = str(e)
check("a failing SITE RUN FORCE is answered with an error", failed_run is not None and failed_run.startswith("550"), failed_run)
t = open(os.path.join(run, "server.log"), errors="replace").read()
check("... and logs no warning about leaving on purpose", "FORCE command" not in t and "on purpose" not in t, t[-300:])
p.send_signal(15)                                              # START
time.sleep(2.0)
check("START later still waits for the save write", p.poll() is None, p.poll())
try: rc = p.wait(30)
except subprocess.TimeoutExpired: rc = None
t = open(os.path.join(run, "server.log"), errors="replace").read()
check("... and leaves once the write is done", rc == 0 and "Waiting for a save write to finish first" in t, (rc, t[-400:]))
check("... the write reached the cartridge", sav(run) == new and cable(run).count("save write") == 1, cable(run))
check("... and no warning was logged", "WARNING" not in t and "on purpose" not in t, t[-300:])
if rc is None: p.kill()
th.join(5)

# ---- the wait in do_action (back from before step 3g): START while a save write runs waits; holding START for 5 s leaves anyway and warns ----
run, p, f = start({"GCREMOTE_TEST_WRITE_MS": "20000", "GCREMOTE_TEST_HOLD_START": "1"})
res = {}
th = stor_async(f, new, res)
time.sleep(1.5)
t0 = time.time()
p.send_signal(15)                                              # START
try: rc = p.wait(40)
except subprocess.TimeoutExpired: rc = None
el = time.time() - t0
t = open(os.path.join(run, "server.log"), errors="replace").read()
check("holding START leaves after about 5 s, not after the write", rc == 0 and 4 < el < 15, (rc, el))
check("... it said it was waiting first", "Waiting for a save write to finish first (hold START for 5 seconds to leave anyway)" in t, t[-400:])
check("the log warns that a save write was cut", "WARNING: leaving while a save write" in t, t[-400:])
if rc is None: p.kill()
th.join(5)

print("test_savechange: %d passed, %d failed" % (passes, len(fails)))
sys.exit(1 if fails else 0)
