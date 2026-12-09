#!/usr/bin/env python3
"""Cards put in and taken out while a long copy runs (fake drive made slow with GCREMOTE_TEST_DISC_SLOW).
usage: test_hotplug.py <host binary> <parent dir>"""
import devnames as D
import ftplib, os, random, subprocess, sys, tempfile, threading, time
BIN, PARENT = sys.argv[1:3]
PORT = int(os.environ.get("FTP_PORT", "2121"))
passes, fails = 0, []
def check(n, c, d=""):
    global passes
    if c: passes += 1
    else: fails.append(n); print("FAIL", n, repr(d)[:400])

def disc(size):
    d = bytearray(random.Random(5).randbytes(size))
    d[0:6] = b"GIKP70"; d[6] = 0; d[0x1C:0x20] = (0xC2339F3D).to_bytes(4, "big")
    d[0x20:0x20 + 64] = b"Ikaruga".ljust(64, b"\0")
    return bytes(d)

class Server:
    def __init__(self, data, env_extra=None, cards=("sda:",)):
        self.run = tempfile.mkdtemp(prefix="hotplug.", dir=PARENT)
        os.makedirs(os.path.join(self.run, "flippyroot"))
        for c in cards: os.mkdir(os.path.join(self.run, c))
        open(os.path.join(self.run, "dvddrive"), "w").close()
        open(os.path.join(self.run, "disc.iso"), "wb").write(data)
        self.log = open(os.path.join(self.run, "server.log"), "wb")
        env = dict(os.environ, LSAN_OPTIONS="suppressions=" + os.path.join(os.path.dirname(BIN), "lsan.supp"))
        env.update(env_extra or {})
        self.p = subprocess.Popen([BIN], cwd=self.run, stdout=self.log, stderr=subprocess.STDOUT, env=env)
        time.sleep(2.5)
    def text(self):
        return open(os.path.join(self.run, "server.log"), encoding="utf-8", errors="replace").read()
    def logged(self, line, timeout=0):
        deadline = time.monotonic() + timeout
        while True:
            if line in self.text(): return True
            if time.monotonic() >= deadline: return False
            time.sleep(0.1)
    def stop(self):
        self.p.send_signal(15)
        try: self.p.wait(8)
        except subprocess.TimeoutExpired: self.p.kill()
        t = self.text()
        check("server clean", "Sanitizer" not in t and "runtime error" not in t, t[-400:])

def ftp():
    f = ftplib.FTP(); f.connect("127.0.0.1", PORT, timeout=120); f.login("a", "b"); return f
def cpto(f, src, dst):
    f.sendcmd("SITE CPFR " + src)
    try: return f.sendcmd("SITE CPTO " + dst)
    except ftplib.error_perm as e: return str(e)
def until(cond, timeout):
    deadline = time.monotonic() + timeout
    while True:
        if cond(): return True
        if time.monotonic() >= deadline: return False
        time.sleep(0.1)

DISCF = "/" + D.DISC + "/Ikaruga [GIKP70].iso"

# A slow copy from the disc to an SD card (about 16 s): SD cards and memory cards in other slots, slot A included,
# are found and let go within about 2 s while it runs, and the copy itself is not disturbed.
d = disc(16 << 20)
s = Server(d, env_extra={"GCREMOTE_TEST_DISC_SLOW": "60"}, cards=("sd2:",))
try:
    check("hot plug: disc is ready", s.logged("disc: disc Ikaruga [GIKP70].iso", timeout=4))
    f = ftp(); out = {}
    th = threading.Thread(target=lambda: out.update(r=cpto(f, DISCF, "/" + D.SDCARD_SP2 + "/slow.iso"))); th.start()
    target = os.path.join(s.run, "sd2:", "slow.iso")
    check("hot plug: the copy runs", until(lambda: os.path.exists(target) and os.path.getsize(target) > 0, 8))
    t0 = time.monotonic()
    os.mkdir(os.path.join(s.run, "sdb:"))
    open(os.path.join(s.run, "mca.present"), "w").close()
    check("hot plug: an SD card put in slot B during the copy is found within 3 s", s.logged(D.SDCARD_B + ": found", timeout=3))
    check("hot plug: a memory card put in slot A during the copy is found within 3 s", s.logged(D.MEMCARD_A + ": found", timeout=3))
    check("hot plug: the copy still runs meanwhile", th.is_alive() and time.monotonic() - t0 < 6)
    os.remove(os.path.join(s.run, "mca.present"))
    check("hot plug: the memory card taken out of slot A is let go within 4 s (two looks during a transfer)",
          s.logged(D.MEMCARD_A + ": removed", timeout=4))
    os.rmdir(os.path.join(s.run, "sdb:"))
    check("hot plug: the SD card taken out of slot B is let go within 3 s", s.logged(D.SDCARD_B + ": removed", timeout=3))
    check("hot plug: the copy still runs after all that", th.is_alive(), s.text()[-600:])
    os.mkdir(os.path.join(s.run, "sda:"))
    check("hot plug: an SD card put in slot A during the copy is found within 3 s", s.logged(D.SDCARD_A + ": found", timeout=3))
    th.join(90)
    check("hot plug: the copy ends well and is byte equal", out.get("r", "").startswith("250") and open(target, "rb").read() == d, out)
    f.quit()
finally:
    s.stop()

print(f"hotplug: {passes} passed, {len(fails)} failed")
sys.exit(1 if fails else 0)
