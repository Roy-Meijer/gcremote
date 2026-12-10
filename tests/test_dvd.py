#!/usr/bin/env python3
"""Disc drive tests (fake drive: "dvddrive" and "disc.iso" in the run dir). usage: test_dvd.py <host binary> <parent dir>"""
import devnames as D
import ftplib, io, os, random, socket, struct, subprocess, sys, tempfile, threading, time
from smb_copy import signed_copy, timed_copy, watched_smbclient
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
    def __init__(self, drive=True, data=None, tree=False, wide=False, shared_bus=False, sd2=False, env_extra=None, ini=None, files=None):
        self.run = tempfile.mkdtemp(prefix="dvd.", dir=PARENT)
        os.makedirs(os.path.join(self.run, "flippyroot")); os.mkdir(os.path.join(self.run, "sda:"))
        if sd2: os.mkdir(os.path.join(self.run, "sd2:"))
        if ini:
            os.makedirs(os.path.join(self.run, "flippyroot", ".gcremote"))
            open(os.path.join(self.run, "flippyroot", ".gcremote", "config.ini"), "w").write(ini)
        for fname, content in (files or {}).items():
            os.makedirs(os.path.dirname(os.path.join(self.run, fname)), exist_ok=True)
            open(os.path.join(self.run, fname), "wb").write(content)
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
def until(cond, timeout):
    deadline = time.monotonic() + timeout
    while True:
        if cond(): return True
        if time.monotonic() >= deadline: return False
        time.sleep(0.1)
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
    # Disc to FlippyDrive goes through an SD card (Where disc copies wait, automatic): the disc is read to sdcard-a, then moved.
    p, transferred = signed_copy(PORT + 3, disc_path, D.FLIPPY + r"\staged.iso")
    staged = os.path.join(s.run, "flippyroot", "staged.iso")
    check("disc to FlippyDrive over SMB goes through an SD card, byte equal",
          p.returncode == 0 and until(lambda: os.path.exists(staged) and open(staged, "rb").read() == d, 15)
          and all(0 < n < 64 * 1024 for n in transferred), (p.stdout, p.stderr, transferred))
    check("disc to FlippyDrive: the log names the SD card and the move",
          s.logged("disc: copying /" + D.DISC + "/Ikaruga [GIKP70].iso to /" + D.FLIPPY + "/staged.iso through /" + D.SDCARD_A + " (16 MiB)")
          and s.logged("disc: /" + D.FLIPPY + "/staged.iso copied (16 MiB in", timeout=5))
    check("disc to FlippyDrive: no temp file left", until(lambda: not os.path.exists(os.path.join(s.run, "sda:", ".gcremote", "disc-copy-1.tmp")), 5))
    check("SMB logs when the client asks for offload", s.logged("requested resume key for a server-side copy")
          and s.logged("requested CopyChunk"))
finally:
    s.stop()

# Where disc copies wait: disc to FlippyDrive is read to an SD card first, then moved; the target is seen all the time
DISCF = "/" + D.DISC + "/Ikaruga [GIKP70].iso"
def temp_left(s, card="sda:"):
    g = os.path.join(s.run, card, ".gcremote")
    return os.path.isdir(g) and any(n.startswith("disc-copy") for n in os.listdir(g))
def flippy_file(s, name): return os.path.join(s.run, "flippyroot", name)
def cpto(f, src, dst):
    f.sendcmd("SITE CPFR " + src)
    try: return f.sendcmd("SITE CPTO " + dst)
    except ftplib.error_perm as e: return str(e)
d = disc(size=8 << 20)
s = Server(data=d, shared_bus=True, sd2=True, env_extra={"GCREMOTE_TEST_STAGE_MOVE_MS": "3000"},
           files={os.path.join("sda:", ".gcremote", "disc-copy.tmp"): b"left over", os.path.join("sda:", ".gcremote", "disc-copy-3.tmp"): b"left over"})
try:
    check("staging: a temp file left from before is deleted at start",
          s.logged(D.SDCARD_A + ": deleted /.gcremote/disc-copy.tmp, left by a disc copy that did not finish", timeout=4)
          and s.logged(D.SDCARD_A + ": deleted /.gcremote/disc-copy-3.tmp, left by a disc copy that did not finish") and not temp_left(s))
    check("staging: disc is ready", s.logged("disc: disc Ikaruga [GIKP70].iso", timeout=4))
    # an SMB copy in order is answered when the file is on the FlippyDrive (the move runs inside its requests, smb_copy_split)
    p, transferred = signed_copy(PORT + 3, D.DISC + r"\Ikaruga [GIKP70].iso", D.FLIPPY + r"\staged.iso")
    check("staging: the SMB copy is done", p.returncode == 0, p.stdout + p.stderr)
    check("staging: when it is answered the file is on the FlippyDrive and the temp file is gone",
          not temp_left(s) and os.path.exists(flippy_file(s, "staged.iso")) and open(flippy_file(s, "staged.iso"), "rb").read() == d)
    check("staging: the move is logged", s.logged("disc: read to /" + D.SDCARD_A + "/.gcremote/disc-copy-1.tmp in")
          and s.logged("disc: /" + D.FLIPPY + "/staged.iso copied (8 MiB in"))
    check("staging: the background thread did not move it", not s.logged("no thread free for the move"))
    f = ftp()
    check("staging: after the move the target is listed once, as big as the disc",
          ls(f, "/" + D.FLIPPY).get("staged.iso") == len(d) and sum(1 for l in f.nlst("/" + D.FLIPPY) if l.endswith("staged.iso")) == 1)
    r = cpto(f, DISCF, "/" + D.FLIPPY + "/ftp.iso")
    check("staging: FTP SITE CPTO disc to FlippyDrive goes through an SD card", r.startswith("250") and not temp_left(s)
          and open(flippy_file(s, "ftp.iso"), "rb").read() == d, r)
    check("staging: FTP copy names the SD card", s.logged("disc: copying " + DISCF + " to /" + D.FLIPPY + "/ftp.iso through /" + D.SDCARD_A + " (8 MiB)"))
    f.quit()
finally:
    s.stop()

def smb_cmd(cmd, timeout=60):
    return subprocess.run(["smbclient", "-p", str(PORT + 3), "//127.0.0.1/gamecube", "-U", "gc%gamecube", "-m", "SMB3",
                           "--client-protection=sign", "-c", cmd], capture_output=True, timeout=timeout)
def temps(s, card="sda:"):
    g = os.path.join(s.run, card, ".gcremote")
    return sorted(n for n in os.listdir(g) if n.startswith("disc-copy")) if os.path.isdir(g) else []
def reading(s, f):
    """an FTP download of the disc in a thread (slow drive): the disc holds the bus meanwhile"""
    out = {}
    def run():
        b = io.BytesIO()
        try: out["r"] = f.retrbinary("RETR " + DISCF, b.write); out["data"] = b.getvalue()
        except ftplib.all_errors as e: out["r"] = str(e)
    th = threading.Thread(target=run); th.start()
    return th, out

# The progress of an SMB copy from the disc to the FlippyDrive: each answered request moves the client's bar on, the
# first half while the disc is read to the SD card, the second half while it is moved to the FlippyDrive (move made
# slow: 25 ms a 256 KiB block, so 16 MiB take 1.6 s). 48 MiB are 3 requests of 16 MiB: the first is answered once
# 32 MiB are read, the second once all is read and 16 MiB moved, the last once the other 32 MiB are moved.
big = disc(size=48 << 20)
s = Server(data=big, shared_bus=True, env_extra={"GCREMOTE_TEST_MOVE_SLOW": "25"})
try:
    check("split: disc is ready", s.logged("disc: disc Ikaruga [GIKP70].iso", timeout=4))
    p, timed = timed_copy(PORT + 3, D.DISC + r"\Ikaruga [GIKP70].iso", D.FLIPPY + r"\split.iso")
    check("split: the SMB copy is done, byte equal, no temp file", p.returncode == 0 and not temp_left(s)
          and open(flippy_file(s, "split.iso"), "rb").read() == big, p.stdout + p.stderr)
    done = [t for t, h in timed if h["command"] == 11 and h["status"] == 0]
    pending = [t for t, h in timed if h["command"] == 11 and h["status"] == 0x103]
    gaps = [b - a for a, b in zip(done, done[1:])]
    check("split: three copy requests answered: the second after 16 MiB moved, the last after 32 MiB more",
          len(done) == 4 and gaps[1] > 1.4 and gaps[2] > 2.8, (done, gaps))   # the first IOCTL is the resume key
    check("split: the long waits are kept alive with interim answers", len(pending) >= 2, pending)
    check("split: the move ran in the copy's requests, before the client closed it",
          s.logged("disc: /" + D.FLIPPY + "/split.iso copied (48 MiB in") and not s.logged("no thread free for the move"))
    # the client goes away during the move: the move stops, and neither the temp file nor a half file is kept
    c = subprocess.Popen(["smbclient", "-p", str(PORT + 3), "//127.0.0.1/gamecube", "-U", "gc%gamecube", "-m", "SMB3",
                          "--client-protection=sign", "-c", 'scopy "%s\\Ikaruga [GIKP70].iso" "%s\\cut.iso"' % (D.DISC, D.FLIPPY)],
                         stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    started = s.logged("disc: read to /" + D.SDCARD_A + "/.gcremote/disc-copy-1.tmp in", timeout=20, count=2)
    time.sleep(1)
    c.kill(); c.wait()
    check("split cut: the move had started", started)
    check("split cut: the client gone during the move keeps nothing", until(lambda: not temp_left(s) and not os.path.exists(flippy_file(s, "cut.iso")), 10),
          (temp_left(s), os.listdir(os.path.join(s.run, "flippyroot"))))
    check("split cut: it is logged", s.logged("cut.iso cancelled: ", timeout=3) or s.logged("cut.iso broken off before it was done"))
finally:
    s.stop()

# The move of a write kept on an SD card (the client copied through the PC, or not in order) runs after the close on a
# thread of its own, or (no thread free) in slices on the background thread: either way other clients get answers and
# cards are still found while it runs (move made slow on purpose)
up8 = random.Random(5).randbytes(8 << 20)
src8 = os.path.join(PARENT, "plain-up8.bin"); open(src8, "wb").write(up8)
for label, extra in (("thread", {}), ("slices", {"GCREMOTE_TEST_NO_THREAD": "1"})):
    env = {"GCREMOTE_TEST_MOVE_SLOW": "300", "GCREMOTE_TEST_DISC_SLOW": "80"}; env.update(extra)
    s = Server(data=d, shared_bus=True, env_extra=env)
    try:
        check("move %s: disc is ready" % label, s.logged("disc: disc Ikaruga [GIKP70].iso", timeout=4))
        f1 = ftp(); th, out = reading(s, f1)
        time.sleep(0.5)
        p = smb_cmd('put "%s" "%s\\moved.iso"' % (src8, D.FLIPPY))
        check("move %s: the SMB upload is done" % label, p.returncode == 0, p.stdout + p.stderr)
        th.join(60)
        check("move %s: the move starts" % label, s.logged("disc: read to /" + D.SDCARD_A + "/.gcremote/disc-copy-1.tmp in", timeout=5))
        if label == "slices":
            check("move slices: the log says it runs in parts", s.logged("disc: no thread free for the move, it runs in parts between the other background work"))
        else:
            check("move thread: no slices", not s.logged("no thread free for the move"))
        f = ftp()
        t0 = time.monotonic(); names = ls(f, "/" + D.SDCARD_A); took = time.monotonic() - t0
        check("move %s: a listing during the move answers within 1 s" % label, took < 1.0 and temp_left(s), (took, names))
        os.mkdir(os.path.join(s.run, "sdb:"))
        check("move %s: an SD card put in during the move is found within 3 s" % label,
              s.logged(D.SDCARD_B + ": found", timeout=3) and temp_left(s))
        check("move %s: the move ends with the file on the FlippyDrive" % label,
              until(lambda: not temp_left(s) and os.path.exists(flippy_file(s, "moved.iso")) and open(flippy_file(s, "moved.iso"), "rb").read() == up8, 30)
              and s.logged("disc: /" + D.FLIPPY + "/moved.iso copied (8 MiB in", timeout=3))
        f.quit(); f1.quit()
    finally:
        s.stop()

# A client that copies through the PC (the Mac Finder reads the disc file and writes it back) writes to the FlippyDrive
# while the disc is read: the write is kept on an SD card and moved when the disc lets go (same setting as the copies)
up = random.Random(9).randbytes(3 << 20)
src = os.path.join(PARENT, "plain-up.bin"); open(src, "wb").write(up)
s = Server(data=d, shared_bus=True, env_extra={"GCREMOTE_TEST_DISC_SLOW": "80"})
try:
    check("plain: disc is ready", s.logged("disc: disc Ikaruga [GIKP70].iso", timeout=4))
    f1 = ftp(); th, out = reading(s, f1)
    check("plain: the disc is being read", s.logged("FTP: 127.0.0.1 download " + DISCF, timeout=4) or until(lambda: th.is_alive(), 2))
    time.sleep(0.5)
    p = smb_cmd('put "%s" "%s\\pc.iso"' % (src, D.FLIPPY))
    check("plain: an SMB upload to the FlippyDrive during the disc read works", p.returncode == 0, p.stdout + p.stderr)
    check("plain: it is kept on an SD card first", s.logged("flippy: /" + D.FLIPPY + "/pc.iso is written to /" + D.SDCARD_A + " first while the disc is read, then moved")
          and temps(s) and not os.path.exists(flippy_file(s, "pc.iso")), (temps(s), s.logged("pc.iso")))
    f2 = ftp()
    f2.storbinary("STOR /" + D.FLIPPY + "/ftp-up.bin", io.BytesIO(up[:100000]))
    check("plain: an FTP upload to the FlippyDrive during the disc read works", not os.path.exists(flippy_file(s, "ftp-up.bin")) and th.is_alive())
    names = ls(f2, "/" + D.FLIPPY)
    check("plain: the waiting files are listed where the client put them, with their size",
          names.get("pc.iso") == len(up) and names.get("ftp-up.bin") == 100000 and not any(n.endswith(".gcremote-part") for n in names), names)
    b = io.BytesIO(); f2.retrbinary("RETR /" + D.FLIPPY + "/pc.iso", b.write)
    check("plain: a waiting file reads back from the SD card", b.getvalue() == up)
    th.join(60)
    check("plain: the disc read ends well", str(out.get("r", "")).startswith("226") and out.get("data") == d, str(out.get("r"))[:200])
    check("plain: then both are moved to the FlippyDrive and the temp files go",
          until(lambda: not temps(s) and os.path.exists(flippy_file(s, "pc.iso")) and open(flippy_file(s, "pc.iso"), "rb").read() == up
                and os.path.exists(flippy_file(s, "ftp-up.bin")) and open(flippy_file(s, "ftp-up.bin"), "rb").read() == up[:100000], 20),
          (temps(s), os.listdir(os.path.join(s.run, "flippyroot"))))
    check("plain: no part file is left", not any(n.endswith(".gcremote-part") for n in os.listdir(os.path.join(s.run, "flippyroot"))))
    check("plain: the moves are logged", s.logged("disc: /" + D.FLIPPY + "/pc.iso copied (3 MiB in", timeout=3) and s.logged("disc: /" + D.FLIPPY + "/ftp-up.bin copied ("))
    names = ls(f2, "/" + D.FLIPPY)
    check("plain: afterwards each is listed once", names.get("pc.iso") == len(up) and sum(1 for l in f2.nlst("/" + D.FLIPPY) if l.endswith("pc.iso")) == 1, names)
    # a broken upload keeps nothing: the temp file goes and nothing reaches the FlippyDrive
    th, out = reading(s, f1)
    time.sleep(0.5)
    f2.voidcmd("TYPE I")
    c = f2.transfercmd("STOR /" + D.FLIPPY + "/cut.bin"); c.sendall(up[:200000]); c.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("ii", 1, 0)); c.close()
    try: f2.voidresp()
    except ftplib.all_errors: pass
    check("plain: a broken upload during the read leaves no temp file", until(lambda: not temps(s), 5), temps(s))
    th.join(60)
    time.sleep(2)
    check("plain: and nothing on the FlippyDrive", not os.path.exists(flippy_file(s, "cut.bin")) and "cut.bin" not in ls(f2, "/" + D.FLIPPY))
    f1.quit(); f2.quit()
finally:
    s.stop()

# Where disc copies wait set to Off: such a write is refused as busy, as before, and the log says why
s = Server(data=d, shared_bus=True, ini="[disc]\ncopy_staging = off\n", env_extra={"GCREMOTE_TEST_DISC_SLOW": "80"})
try:
    check("plain off: disc is ready", s.logged("disc: disc Ikaruga [GIKP70].iso", timeout=4))
    f1 = ftp(); th, out = reading(s, f1)
    time.sleep(0.5)
    f2 = ftp()
    try: r = f2.storbinary("STOR /" + D.FLIPPY + "/off.bin", io.BytesIO(b"x" * 1000))
    except ftplib.error_perm as e: r = str(e)
    check("plain off: the upload is refused as busy", str(r).startswith("550"), r)
    check("plain off: the log says why", s.logged("flippy: /" + D.FLIPPY + "/off.bin.gcremote-part cannot be written while the disc is read: the setting Where disc copies wait is Off"))
    th.join(60)
    check("plain off: nothing kept", not temps(s) and not os.path.exists(flippy_file(s, "off.bin")))
    f1.quit(); f2.quit()
finally:
    s.stop()

# taken away during the read (the disc goes): nothing is kept, the temp file goes
s = Server(data=d, shared_bus=True, env_extra={"GCREMOTE_TEST_DISC_SLOW": "60"})
try:
    check("staging: disc is ready (slow)", s.logged("disc: disc Ikaruga [GIKP70].iso", timeout=4))
    f = ftp()
    import threading
    out = {}
    th = threading.Thread(target=lambda: out.update(r=cpto(f, DISCF, "/" + D.FLIPPY + "/cut.iso"))); th.start()
    check("staging: the slow copy reads to the SD card", until(lambda: temp_left(s), 8))
    os.remove(os.path.join(s.run, "disc.iso"))
    th.join(60)
    check("staging: a copy that fails during the read keeps nothing", out.get("r", "").startswith("550") and not temp_left(s)
          and not os.path.exists(flippy_file(s, "cut.iso")) and "cut.iso" not in ls(f, "/" + D.FLIPPY), (out, os.listdir(os.path.join(s.run, "flippyroot"))))
    f.quit()
finally:
    s.stop()

# no room, setting off, a chosen card
for label, kw, smb_status, why in (
    ("no room", dict(sd2=True, files={"sda.free": b"1000", "sd2.free": b"1000"}), b"NT_STATUS_DISK_FULL",
     "no SD card has room to read the disc to first (8 MiB needed)"),
    ("off", dict(sd2=True, ini="[disc]\ncopy_staging = off\n"), b"NT_STATUS_IO_DEVICE_ERROR",
     "copies from the disc to the FlippyDrive go through an SD card, and the setting Where disc copies wait is Off"),
    ("chosen card missing", dict(ini="[disc]\ncopy_staging = sdcard-sp2\n"), b"NT_STATUS_DISK_FULL",
     "/" + D.SDCARD_SP2 + " is not there to read the disc to first"),
    ("chosen card full", dict(sd2=True, ini="[disc]\ncopy_staging = sdcard-sp2\n", files={"sd2.free": b"1000"}), b"NT_STATUS_DISK_FULL",
     "not enough room on /" + D.SDCARD_SP2 + " to read the disc to first (8 MiB needed)"),
):
    s = Server(data=d, shared_bus=True, **kw)
    try:
        check("staging %s: disc is ready" % label, s.logged("disc: disc Ikaruga [GIKP70].iso", timeout=4))
        p, transferred = signed_copy(PORT + 3, D.DISC + r"\Ikaruga [GIKP70].iso", D.FLIPPY + r"\refused.iso")
        check("staging %s: the SMB copy is refused before any data" % label, smb_status in p.stdout + p.stderr
              and (not os.path.exists(flippy_file(s, "refused.iso")) or os.path.getsize(flippy_file(s, "refused.iso")) == 0)
              and all(0 < n < 64 * 1024 for n in transferred), (p.stdout, p.stderr, transferred))
        check("staging %s: the log says why" % label, s.logged("copy /" + D.DISC + "/Ikaruga [GIKP70].iso -> /" + D.FLIPPY + "/refused.iso refused: " + why), why)
        f = ftp()
        r = cpto(f, DISCF, "/" + D.FLIPPY + "/refused2.iso")
        check("staging %s: FTP SITE CPTO says why" % label, r.startswith("550") and why in r, r)
        check("staging %s: nothing left behind" % label, not temp_left(s) and not temp_left(s, "sd2:") and not os.path.exists(flippy_file(s, "refused2.iso")))
        f.quit()
    finally:
        s.stop()

s = Server(data=d, shared_bus=True, sd2=True, ini="[disc]\ncopy_staging = sdcard-sp2\n", files={"sda.free": b"1000"})
try:
    check("staging chosen card: disc is ready", s.logged("disc: disc Ikaruga [GIKP70].iso", timeout=4))
    f = ftp()
    r = cpto(f, DISCF, "/" + D.FLIPPY + "/sp2.iso")
    check("staging chosen card: goes through that card", r.startswith("250") and open(flippy_file(s, "sp2.iso"), "rb").read() == d
          and s.logged(" through /" + D.SDCARD_SP2 + " (8 MiB)") and not temp_left(s, "sd2:"), r)
    f.quit()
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
