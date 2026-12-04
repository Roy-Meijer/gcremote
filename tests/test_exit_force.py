#!/usr/bin/env python3
"""Leaving gcremote from the network while something runs (PLAN-crt-video.md 5.9 part 9): SITE EXIT, REBOOT, RESTART, RUN and the shell's stop,
reboot, restart, run are refused while a transfer or a save write runs, and FORCE goes ahead. Each case starts its own server.
usage: test_exit_force.py <host binary> <parent dir>"""
import devnames as D
import ftplib, os, re, socket, subprocess, sys, tempfile, threading, time
BIN, PARENT = sys.argv[1:3]
PORT = int(os.environ.get("FTP_PORT", "2121"))
passes, fails = 0, []
def check(n, c, d=""):
    global passes
    if c: passes += 1
    else: fails.append(n); print("FAIL", n, repr(d)[:600])

hdr = bytearray(0xC0); hdr[0xA0:0xAC] = b"TESTGAME    "; hdr[0xAC:0xB0] = b"ATSE"; hdr[0xB0:0xB2] = b"01"
rom = bytes(hdr) + bytes((i * 13) & 0xFF for i in range((1 << 20) - 0xC0))
save = bytes((i * 5 + 1) & 0xFF for i in range(0x8000))
SAV = "/gba-link-2/TESTGAME [ATSE01].sav"

class Server:
    def __init__(self, env=None, gba=False):
        self.run = tempfile.mkdtemp(prefix="life.", dir=PARENT)
        os.makedirs(os.path.join(self.run, "flippyroot", ".gcremote")); os.mkdir(os.path.join(self.run, "sda:"))
        with open(os.path.join(self.run, "flippyroot", "big.bin"), "wb") as f: f.truncate(96 << 20)      # sparse: the data connection is never read, the send blocks
        open(os.path.join(self.run, "flippyroot", "good.dol"), "wb").write(b"x")
        if gba:
            open(os.path.join(self.run, "flippyroot", ".gcremote", "config.ini"), "w").write("[backup]\ncache_roms = on\n")
            open(os.path.join(self.run, "gba.rom"), "wb").write(rom); open(os.path.join(self.run, "gba.sav"), "wb").write(save)
        self.log = open(os.path.join(self.run, "server.log"), "wb")
        self.p = subprocess.Popen([BIN], cwd=self.run, stdout=self.log, stderr=subprocess.STDOUT,
                                  env=dict(dict(os.environ, TZ="UTC", GCREMOTE_TEST_XFER_MS="120000", LSAN_OPTIONS="suppressions=" + os.path.join(os.path.dirname(BIN), "lsan.supp")), **(env or {})))
        self.socks = []
        time.sleep(3)
    def text(self): self.log.flush(); return open(os.path.join(self.run, "server.log"), errors="replace").read()
    def ftp(self):
        f = ftplib.FTP(); f.connect("127.0.0.1", PORT, timeout=30); f.login("a", "b"); return f
    def transfer(self, n=1):
        """n control connections, each with a RETR whose data connection is never read: n transfers stay running"""
        out = []
        for _ in range(n):
            f = self.ftp(); f.voidcmd("TYPE I")
            c = f.transfercmd("RETR /" + D.FLIPPY + "/big.bin")
            out.append((f, c))
        deadline = time.time() + 10
        while time.time() < deadline and self.text().count("RETR /") < n: time.sleep(0.2)
        time.sleep(0.5)
        self.socks += out
        return out
    def ssh(self, cmd):
        base = ["-p", str(PORT + 1), "-o", "UserKnownHostsFile=/dev/null", "-o", "StrictHostKeyChecking=no", "-o", "PubkeyAuthentication=no", "-o", "LogLevel=ERROR", "-o", "BatchMode=yes"]
        p = subprocess.run(["ssh"] + base + ["gc@127.0.0.1", cmd], capture_output=True, timeout=60)
        return (p.stdout + p.stderr).decode(errors="replace")
    def alive(self): return self.p.poll() is None
    def waitexit(self, secs=15):
        try: self.p.wait(secs); return True
        except subprocess.TimeoutExpired: return False
    def stop(self):
        for f, c in self.socks:
            try: c.close()
            except OSError: pass
        if self.alive():
            self.p.send_signal(15)
            try: self.p.wait(10)
            except subprocess.TimeoutExpired: self.p.kill()
        t = self.text()
        check("server clean", "Sanitizer" not in t and "runtime error" not in t, t[-400:])

def refused(f, cmd):
    try: f.sendcmd(cmd); return None
    except ftplib.error_temp as e: return str(e)
    except ftplib.error_perm as e: return str(e)

# (a) idle: everything works as before, FORCE changes nothing
s = Server(); f = s.ftp()
r = f.sendcmd("SITE EXIT")
check("idle SITE EXIT works", r.startswith("200 Leaving gcremote.") and s.waitexit(), r)
s.stop()
s = Server(); f = s.ftp()
r = f.sendcmd("SITE EXIT FORCE")
check("idle SITE EXIT FORCE: the normal reply, no warning", r.startswith("200 Leaving gcremote. This connection will close.") and s.waitexit() and "FORCE command" not in s.text(), r + s.text()[-200:])
s.stop()
s = Server(); f = s.ftp()
r = f.sendcmd("SITE REBOOT")
check("idle SITE REBOOT works", r.startswith("200 Resetting the console") and s.waitexit(), r)
s.stop()
s = Server()
out = s.ssh("stop")
check("idle shell stop works", "Leaving gcremote" in out and s.waitexit(), out)
s.stop()

# (b) one transfer running: every door refuses, the transfer and the control connection go on
s = Server(); s.transfer(1); g = s.ftp()
want = "450 busy: 1 transfer is running; add FORCE to do it anyway (%s FORCE)"
for cmd in ("SITE EXIT", "SITE REBOOT", "SITE RESTART", "SITE RUN good.dol"):
    r = refused(g, cmd)
    check("refused: " + cmd, r == want % cmd, r)
    r = refused(g, cmd.lower())
    check("refused in lower case: " + cmd, r == want % cmd.upper().replace("GOOD.DOL", "good.dol"), r)
check("the control connection still answers", g.voidcmd("NOOP").startswith("200"))
check("still running", s.alive())
t = s.text()
check("one plain log line for the refusals", len(re.findall(r"Exit request from \S+ not done: 1 transfer is running", t)) >= 4, t[-500:])
for shell, typed in (("stop", "stop"), ("reboot", "reboot"), ("restart", "restart"), ("run good.dol", "run good.dol")):
    out = s.ssh(shell)
    check("shell refuses: " + shell, "busy: 1 transfer is running; add force to do it anyway (%s force)" % typed in out, out)
check("still running after the shell doors", s.alive())
for f, c in s.socks: c.close()                                  # the transfer ends
s.socks = []
time.sleep(3)
r = g.sendcmd("SITE EXIT")
check("after the transfer ended SITE EXIT works", r.startswith("200 Leaving gcremote") and s.waitexit(), r)
s.stop()

# (c) two transfers, and the word forms
s = Server(); s.transfer(2); g = s.ftp()
r = refused(g, "SITE EXIT")
check("2 transfers are running", r == "450 busy: 2 transfers are running; add FORCE to do it anyway (SITE EXIT FORCE)", r)
s.stop()

# (d) FORCE: goes ahead, says what is cut, one warning line
s = Server(); s.transfer(1); g = s.ftp()
r = g.sendcmd("SITE EXIT FORCE")
check("FORCE reply names what is cut", r == "200 Leaving gcremote (FORCE: 1 transfer is cut). This connection will close.", r)
check("the server leaves", s.waitexit(20))
t = s.text()
check("FORCE leaves a warning line", re.search(r"Left gcremote on purpose by a FORCE command from \S+ while 1 transfer was running", t) is not None, t[-400:])
s.stop()
s = Server(); s.transfer(1)
out = s.ssh("reboot FORCE")
check("shell reboot force goes ahead", "Resetting the console (FORCE: 1 transfer is cut)." in out and s.waitexit(20), out)
s.stop()

# (e) a save write running (a Game Boy Advance save change takes a moment, tests/fakegba.c): the transfer and the save write are both named
s = Server(env={"GCREMOTE_TEST_WRITE_MS": "4000"}, gba=True)
import threading, io
def put():
    try:
        f = s.ftp(); f.storbinary("STOR " + SAV, io.BytesIO(bytes(0x8000)))
    except Exception: pass
th = threading.Thread(target=put); th.start()
time.sleep(1.5)
g = s.ftp()
r = refused(g, "SITE EXIT")
check("a save write is named", r is not None and "1 save write" in r and r.startswith("450 busy: 1 transfer and 1 save write are running; add FORCE"), r)
check("still running with a save write", s.alive())
th.join(30)
time.sleep(1)
r = g.sendcmd("SITE EXIT")
check("after the save write SITE EXIT works", r.startswith("200 Leaving gcremote") and s.waitexit(), r)
s.stop()

# (f) only a transfer that moved data lately counts (review finding 5; the window is 2.5 s here, 30 s on the console)
s = Server(env={"GCREMOTE_TEST_XFER_MS": "2500"}); g = s.ftp()
f = s.ftp(); f.voidcmd("TYPE I")
c = f.transfercmd("STOR /" + D.FLIPPY + "/idle.bin")                # the data connection is open and nothing is ever sent: a client that vanished
s.socks.append((f, c))
deadline = time.time() + 10
while time.time() < deadline and "STOR /" not in s.text(): time.sleep(0.1)
r = refused(g, "SITE EXIT")
check("a transfer that just began counts", r is not None and r.startswith("450 busy: 1 transfer is running"), r)
time.sleep(3.5)
r = g.sendcmd("SITE EXIT")
check("a transfer idle for longer than the window no longer blocks SITE EXIT", r.startswith("200 Leaving gcremote. This connection will close.") and s.waitexit(), r)
s.stop()
s = Server(env={"GCREMOTE_TEST_XFER_MS": "2500"}); g = s.ftp()
f = s.ftp(); f.voidcmd("TYPE I")
c = f.transfercmd("STOR /" + D.FLIPPY + "/moving.bin")
s.socks.append((f, c))
stop_send = [False]
def feed():
    try:
        for _ in range(12):
            if stop_send[0]: break
            c.sendall(b"x" * 1000); time.sleep(0.6)
    except OSError: pass
th = threading.Thread(target=feed); th.start()
time.sleep(5.0)                                                     # twice the window with data going all the time
r = refused(g, "SITE EXIT")
check("a transfer that keeps moving data still counts", r is not None and r.startswith("450 busy: 1 transfer is running"), r)
stop_send[0] = True; th.join(10)
time.sleep(3.5)
r = g.sendcmd("SITE EXIT")
check("... and stops counting when the data stops", r.startswith("200 Leaving gcremote") and s.waitexit(), r)
s.stop()

print("lifecycle: %d passed, %d failed" % (passes, len(fails)))
sys.exit(1 if fails else 0)
