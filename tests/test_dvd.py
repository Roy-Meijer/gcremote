#!/usr/bin/env python3
"""Disc drive tests (fake drive: "dvddrive" and "disc.iso" in the run dir). usage: test_dvd.py <host binary> <parent dir>"""
import devnames as D
import ftplib, io, os, random, subprocess, sys, tempfile, time
from smb_copy import signed_copy, watched_smbclient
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
    def __init__(self, drive=True, data=None, tree=False, wide=False, shared_bus=False, sd2=False, env_extra=None):
        self.run = tempfile.mkdtemp(prefix="dvd.", dir=PARENT)
        os.makedirs(os.path.join(self.run, "flippyroot")); os.mkdir(os.path.join(self.run, "sda:"))
        if sd2: os.mkdir(os.path.join(self.run, "sd2:"))
        if drive: open(os.path.join(self.run, "dvddrive"), "w").close()
        if data: open(os.path.join(self.run, "disc.iso"), "wb").write(data)
        if tree:
            nested = os.path.join(self.run, "flippyroot", "Games", "Nested")
            os.makedirs(nested)
            with open(os.path.join(nested, "original.bin"), "wb") as file:
                file.write(b"original")
        if wide:
            large = os.path.join(self.run, "flippyroot", "Many")
            os.mkdir(large)
            for i in range(2050):
                open(os.path.join(large, "%04d" % i), "wb").close()
        self.log = open(os.path.join(self.run, "server.log"), "wb")
        env = dict(os.environ, LSAN_OPTIONS="suppressions=" + os.path.join(os.path.dirname(BIN), "lsan.supp"))
        if tree:
            env["GCREMOTE_TEST_FLIPPY_AUTOCLOSE"] = "1"
        if shared_bus:
            env["GCREMOTE_TEST_DISC_BUS"] = "1"
        env.update(env_extra or {})
        self.p = subprocess.Popen([BIN], cwd=self.run, stdout=self.log, stderr=subprocess.STDOUT, env=env)
        time.sleep(2.5)
    def logged(self, line, timeout=0, count=1):
        deadline = time.monotonic() + timeout
        while True:
            with open(os.path.join(self.run, "server.log"), encoding="utf-8", errors="replace") as events:
                if events.read().count(line) >= count:
                    return True
            if time.monotonic() >= deadline:
                return False
            time.sleep(0.1)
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
with open(os.path.join(s.run, "staged.iso"), "wb") as image:
    image.write(disc(size=1 << 20))
os.rename(os.path.join(s.run, "staged.iso"), os.path.join(s.run, "disc.iso"))
check("idle drive detects lid closure", s.logged("disc: lid closed", timeout=3))
check("automatic probe waits after closure", not s.logged("disc: checking the disc", timeout=0.4))
check("inserted disc is checked after settling", s.logged("disc: disc Ikaruga [GIKP70].iso", timeout=4))
f.quit(); s.stop()

# One full Windows-sized CopyChunk batch followed by an unaligned tail.
d = disc(size=(16 << 20) + 3)
s = Server(data=d, shared_bus=True, sd2=True)
try:
    check("disc to SD SMB copy: disc is ready", s.logged("disc: disc Ikaruga [GIKP70].iso", timeout=4))
    disc_path = D.DISC + r"\Ikaruga [GIKP70].iso"
    for label, source, device, local, name in (
        ("disc to SD", disc_path, D.SDCARD_SP2, "sd2:", "copy.iso"),
        ("SD to FlippyDrive", D.SDCARD_SP2 + r"\copy.iso", D.FLIPPY, "flippyroot", "copy.iso"),
        ("within FlippyDrive", D.FLIPPY + r"\copy.iso", D.FLIPPY, "flippyroot", "duplicate.iso"),
        ("FlippyDrive to SD", D.FLIPPY + r"\copy.iso", D.SDCARD_SP2, "sd2:", "from-flippy.iso"),
        ("within SD", D.SDCARD_SP2 + r"\copy.iso", D.SDCARD_SP2, "sd2:", "duplicate.iso"),
    ):
        p, transferred = signed_copy(PORT + 3, source, device + "\\" + name)
        copied = os.path.join(s.run, local, name)
        check(f"{label}: signed SMB copy with byte equality", p.returncode == 0 and os.path.exists(copied)
              and open(copied, "rb").read() == d, p.stdout + p.stderr)
        print(f"SMB {label}: {transferred[0]} bytes client to server, {transferred[1]} bytes server to client")
        check(f"{label}: signed SMB copy does not relay the ISO", all(0 < n < 64 * 1024 for n in transferred), transferred)
        if label == "disc to SD":
            check("disc to SD accepts the initial full batch", not s.logged("CopyChunk limits:"))
    # The client opens its FlippyDrive destination before asking for offload,
    # which would put the disc in its cooldown period for the SD test.
    p, transferred = signed_copy(PORT + 3, disc_path, D.FLIPPY + r"\refused.iso")
    refused = os.path.join(s.run, "flippyroot", "refused.iso")
    check("disc to FlippyDrive fails without copying any data",
          b"NT_STATUS_IO_DEVICE_ERROR" in p.stdout + p.stderr
          and (not os.path.exists(refused) or os.path.getsize(refused) == 0)
          and all(0 < n < 64 * 1024 for n in transferred), (p.stdout, p.stderr, transferred))
    check("disc to FlippyDrive logs the workaround", s.logged("share a bus; copy to an SD card first"))
    check("SMB logs when the client asks for offload", s.logged("requested resume key for a server-side copy")
          and s.logged("requested CopyChunk"))
finally:
    s.stop()

# A read that has to wait for the disc to spin up gets an interim response (STATUS_PENDING), and the
# final reply carries the same async id. A quick read gets none.
d = disc()
s = Server(data=d, env_extra={"GCREMOTE_TEST_DISC_MS": "1500"})
try:
    check("interim: disc is ready", s.logged("disc: disc Ikaruga [GIKP70].iso", timeout=4))
    time.sleep(2.5)
    out = os.path.join(s.run, "interim.iso")
    r, heads = watched_smbclient(PORT + 3, 'get "%s\\Ikaruga [GIKP70].iso" "%s"' % (D.DISC, out))
    check("interim: the slow SMB read gets the right data", r.returncode == 0 and os.path.exists(out)
          and open(out, "rb").read() == d, r.stdout + r.stderr)
    pend = [h for h in heads if h["status"] == 0x103]
    # The open already reads the disc header, so the wait can fall on the CREATE or on the first READ.
    check("interim: the request waiting for the spin-up gets STATUS_PENDING with an async id",
          any(h["command"] in (5, 8) and h["async"] for h in pend), pend)
    final = [h for h in heads for p in pend if h["mid"] == p["mid"] and h["status"] != 0x103]
    check("interim: the final reply has the same async id and succeeds",
          len(pend) >= 1 and all(f["status"] == 0 and f["async"] == p["async"]
                                 for p in pend for f in final if f["mid"] == p["mid"]) and final, (pend, final))
    r, heads = watched_smbclient(PORT + 3, 'get "%s\\Ikaruga [GIKP70].iso" "%s"' % (D.DISC, out))
    check("interim: a read with the disc spinning gets no STATUS_PENDING",
          r.returncode == 0 and not [h for h in heads if h["status"] == 0x103], heads)
finally:
    s.stop()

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
s = Server(data=d, shared_bus=True); f = ftp()
check("shared-bus startup still reads the disc", s.logged("disc: disc Ikaruga [GIKP70].iso", timeout=7))
f.storbinary("STOR /" + D.FLIPPY + "/bus-check.txt", io.BytesIO(b"check"))
check("actual writes take the shared bus for FlippyDrive", ("disc bus " + D.FLIPPY) in ssh("info").splitlines())
time.sleep(7)
owner = ssh("info")
check("the original drive does not take the idle bus back (it would spin the disc up)", ("disc bus " + D.FLIPPY) in owner.splitlines(), owner)
check("so nothing reads the disc again while idle", not s.logged("disc: checking the disc", timeout=0.5, count=2))
# a disc swapped while the FlippyDrive had the bus (the lid not watched) is found when /disc is listed
os.remove(os.path.join(s.run, "disc.iso"))
with open(os.path.join(s.run, "staged.iso"), "wb") as file:
    file.write(disc(game=b"GZZP01", title=b"Another disc"))
os.rename(os.path.join(s.run, "staged.iso"), os.path.join(s.run, "disc.iso"))
names = ls(f, "/" + D.DISC)
check("listing /disc after an unwatched swap shows the new disc", names == {"Another disc [GZZP01].iso": len(disc(game=b"GZZP01", title=b"Another disc"))}, names)
# now the drive has the bus: the lid is watched
os.remove(os.path.join(s.run, "disc.iso"))
check("lid opening is detected while the drive has the bus", s.logged("disc: lid opened", timeout=3))
with open(os.path.join(s.run, "staged.iso"), "wb") as file:
    file.write(d)
os.rename(os.path.join(s.run, "staged.iso"), os.path.join(s.run, "disc.iso"))
check("closing the lid triggers a real check", s.logged("disc: disc Ikaruga [GIKP70].iso", timeout=4, count=2))
f.quit(); s.stop()

s = Server(data=d, tree=True); f = ftp()
check("disc title is discovered at startup without listing it", s.logged("disc: disc Ikaruga [GIKP70].iso", timeout=3))
nested = "/" + D.FLIPPY + "/Games/Nested"
with open(os.path.join(s.run, "flippyroot", "Games", "Nested", "external.bin"), "wb") as file:
    file.write(b"external")
check("first visit to a nested FlippyDrive folder uses the startup snapshot", ls(f, nested) == {"original.bin": 8})
f.voidcmd("TYPE I")
check("file sizes come from the same directory snapshot", f.size(nested + "/original.bin") == 8)
f.storbinary("STOR " + nested + "/new.bin", io.BytesIO(b"new"))
check("a real write refreshes its parent listing", ls(f, nested) == {"original.bin": 8, "external.bin": 8, "new.bin": 3})
renamed = "/" + D.FLIPPY + "/Moved"
f.rename("/" + D.FLIPPY + "/Games", renamed)
check("a folder rename invalidates both the parent and the moved subtree",
      "Games" not in ls(f, "/" + D.FLIPPY) and ls(f, renamed + "/Nested").get("new.bin") == 3)
renested = renamed + "/Nested"
with open(os.path.join(s.run, "flippyroot", "Moved", "Nested", "after.bin"), "wb") as file:
    file.write(b"after")
check("changes from outside gcremote stay out of an existing snapshot", "after.bin" not in ls(f, renested))
f.sendcmd("SITE RESCAN")
check("an explicit rescan discards old FlippyDrive snapshots", ls(f, renested).get("after.bin") == 5)
check("explicit rescan checks the disc again without a lid event", s.logged("disc: checking the disc", timeout=3, count=2))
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
check("disc remains listed while the bus is busy", D.DISC in ls(f, "/"))
check("shell reports a busy disc without a long explanation", "ls: /disc: busy" in ssh("ls /disc").splitlines())
try:
    f.retrbinary(("RETR /" + D.DISC + "/Ikaruga [GIKP70].iso"), lambda x: None); check("busy while a FlippyDrive file is open", False)
except ftplib.error_temp: check("busy while a FlippyDrive file is open", True)
except ftplib.error_perm: check("busy while a FlippyDrive file is open", True)
replacement = disc(b"GKBEAF", b"Baten Kaitos", 1, 1 << 20)
os.remove(os.path.join(s.run, "disc.iso"))
check("opening the lid is logged", s.logged("disc: lid opened", timeout=3))
check("opening the lid clears the old disc status", any(line.startswith("disc ") and "no disc" in line for line in ssh("df").splitlines()))
new_path = os.path.join(s.run, "new.iso")
with open(new_path, "wb") as image:
    image.write(replacement)
os.replace(new_path, os.path.join(s.run, "disc.iso"))
check("closing the lid is logged while the title check waits", s.logged("disc: lid closed", timeout=3))
new_title = "disc: disc Baten Kaitos (Disc 2) [GKBEAF].iso"
check("automatic title check waits while FlippyDrive is in use", not s.logged(new_title, timeout=1.25))
conn.close(); g.voidresp(); g.quit()
check("replacement title is discovered automatically once idle", s.logged(new_title, timeout=5))
b = io.BytesIO(); f.retrbinary(("RETR /" + D.DISC + "/Baten Kaitos (Disc 2) [GKBEAF].iso"), b.write)
check("new disc is readable without first listing its folder", b.getvalue() == replacement)
f.quit(); s.stop()

s = Server(drive=False, wide=True); f = ftp()
check("a bounded startup scan reports its lazy fallback", s.logged("lazy cache for the rest: startup scan limit", timeout=3))
check("an oversized folder still lists completely on demand", len(f.nlst("/" + D.FLIPPY + "/Many")) == 2050)
f.quit(); s.stop()

print("\ndvd: %d passed, %d failed" % (passes, len(fails)))
for n in fails: print("  FAILED:", n)
sys.exit(1 if fails else 0)
