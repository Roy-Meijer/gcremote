#!/usr/bin/env python3
"""Disc drive tests (fake drive: "dvddrive" and "disc.iso" in the run dir). usage: test_dvd.py <host binary> <parent dir>"""
import devnames as D
import ftplib, io, os, random, socket, subprocess, sys, tempfile, time
BIN, PARENT = sys.argv[1:3]
PORT = int(os.environ.get("FTP_PORT", "2121"))
passes, fails = 0, []
def check(n, c, d=""):
    global passes
    if c: passes += 1
    else: fails.append(n); print("FAIL", n, repr(d)[:400])

def disc(game=b"GIKP70", title=b"Ikaruga", number=0, size=3 << 20):
    d = bytearray(random.Random(3).randbytes(size))
    d[0:6] = game; d[6] = number; d[0x1C:0x20] = (0xC2339F3D).to_bytes(4, "big")
    d[0x20:0x20 + 64] = title.ljust(64, b"\0")
    return bytes(d)

class Server:
    def __init__(self, drive=True, data=None):
        self.run = tempfile.mkdtemp(prefix="dvd.", dir=PARENT)
        os.makedirs(os.path.join(self.run, "flippyroot")); os.mkdir(os.path.join(self.run, "sda:"))
        if drive: open(os.path.join(self.run, "dvddrive"), "w").close()
        if data: open(os.path.join(self.run, "disc.iso"), "wb").write(data)
        self.log = open(os.path.join(self.run, "server.log"), "wb")
        self.p = subprocess.Popen([BIN], cwd=self.run, stdout=self.log, stderr=subprocess.STDOUT,
                                  env=dict(os.environ, LSAN_OPTIONS="suppressions=" + os.path.join(os.path.dirname(BIN), "lsan.supp")))
        time.sleep(2.5)
    def stop(self):
        self.p.send_signal(15)
        try: self.p.wait(8)
        except subprocess.TimeoutExpired: self.p.kill()
        t = open(os.path.join(self.run, "server.log"), errors="replace").read()
        check("server clean", "Sanitizer" not in t and "runtime error" not in t, t[-400:])
def ftp():
    f = ftplib.FTP(); f.connect("127.0.0.1", PORT, timeout=30); f.login("a", "b"); return f
def ls(f, p):
    l = []; f.retrlines("LIST " + p, l.append); return {x.split(None, 8)[8]: int(x.split()[4]) for x in l}
def ssh(cmd):
    p = subprocess.run(["ssh", "-p", str(PORT + 1), "-o", "UserKnownHostsFile=/dev/null", "-o", "StrictHostKeyChecking=no", "-o", "LogLevel=ERROR",
                        "-o", "BatchMode=yes", "-o", "PubkeyAuthentication=no", "gc@127.0.0.1", cmd], capture_output=True, timeout=120)
    return p.stdout.decode(errors="replace") + p.stderr.decode(errors="replace")

s = Server(drive=False); f = ftp()
check(("no drive: no /" + D.DISC), "disc" not in ls(f, "/"))
f.quit(); s.stop()

s = Server(); f = ftp()
check(("drive without a disc: empty /" + D.DISC), "disc" in ls(f, "/") and ls(f, ("/" + D.DISC)) == {})
f.quit(); s.stop()

# [disc] enabled = off: the drive is not looked for
off = Server()
os.makedirs(os.path.join(off.run, "flippyroot", ".gcremote"), exist_ok=True)
off.stop()
open(os.path.join(off.run, "flippyroot", ".gcremote", "config.ini"), "w").write("[disc]\nenabled = off\n")
off.p = subprocess.Popen([BIN], cwd=off.run, stdout=off.log, stderr=subprocess.STDOUT, env=dict(os.environ, LSAN_OPTIONS="suppressions=" + os.path.join(os.path.dirname(BIN), "lsan.supp")))
time.sleep(2.5); f = ftp()
check("disc drive switched off in config.ini", "disc" not in ls(f, "/"))
f.quit(); off.stop()

d = disc()
s = Server(data=d); f = ftp()
names = ls(f, ("/" + D.DISC))
check("disc listed by title and ID", names == {"Ikaruga [GIKP70].iso": len(d)}, names)
b = io.BytesIO(); f.retrbinary(("RETR /" + D.DISC + "/Ikaruga [GIKP70].iso"), b.write)
check("whole image reads back", b.getvalue() == d)
b = io.BytesIO(); f.retrbinary(("RETR /" + D.DISC + "/Ikaruga [GIKP70].iso"), b.write, rest=1000003)
check("reading from an odd offset (resume)", b.getvalue() == d[1000003:])
for label, fn in (("write", lambda: f.storbinary(("STOR /" + D.DISC + "/x.iso"), io.BytesIO(b"x"))),
                  ("delete", lambda: f.delete(("/" + D.DISC + "/Ikaruga [GIKP70].iso"))),
                  ("mkdir", lambda: f.mkd(("/" + D.DISC + "/x")))):
    try: fn(); check("refused on the disc: " + label, False)
    except ftplib.error_perm: check("refused on the disc: " + label, True)
out = ssh(('cp "/' + D.DISC + '/Ikaruga [GIKP70].iso" /' + D.SDCARD_A + '/ && cp "/' + D.DISC + '/Ikaruga [GIKP70].iso" /' + D.FLIPPY + '/'))
check("rip to an SD card", open(os.path.join(s.run, "sda:", "Ikaruga [GIKP70].iso"), "rb").read() == d, out)
check("rip to the FlippyDrive card (in steps)", open(os.path.join(s.run, "flippyroot", "Ikaruga [GIKP70].iso"), "rb").read() == d, out)
# while a FlippyDrive file is open the drive cannot be reached
g = ftp(); g.voidcmd("TYPE I"); conn = g.transfercmd(("STOR /" + D.FLIPPY + "/open.bin")); conn.sendall(b"x" * 1000); time.sleep(0.5)
try:
    f.retrbinary(("RETR /" + D.DISC + "/Ikaruga [GIKP70].iso"), lambda x: None); check("busy while a FlippyDrive file is open", False)
except ftplib.error_temp: check("busy while a FlippyDrive file is open", True)
except ftplib.error_perm: check("busy while a FlippyDrive file is open", True)
conn.close(); g.voidresp(); g.quit()
b = io.BytesIO(); f.retrbinary(("RETR /" + D.DISC + "/Ikaruga [GIKP70].iso"), b.write)
check("readable again once the file is closed", b.getvalue() == d)
os.remove(os.path.join(s.run, "disc.iso"))
open(os.path.join(s.run, "disc.iso"), "wb").write(disc(b"GKBEAF", b"Baten Kaitos", 1, 1 << 20))
check("a new disc is noticed, with its disc number", list(ls(f, ("/" + D.DISC))) == ["Baten Kaitos (Disc 2) [GKBEAF].iso"], ls(f, ("/" + D.DISC)))
f.quit(); s.stop()

print("\ndvd: %d passed, %d failed" % (passes, len(fails)))
for n in fails: print("  FAILED:", n)
sys.exit(1 if fails else 0)
