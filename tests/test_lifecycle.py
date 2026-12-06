#!/usr/bin/env python3
"""Start/stop tests for gcremote (Linux host build): SITE EXIT, RUN, REBOOT, the START
button and what happens to other clients and open files at that moment.

usage: test_lifecycle.py <host binary> <parent dir for run dirs> <a real .dol>

The host build "boots" a DOL by exiting with code 77 and resets the console with code 55.
"""
import devnames as D
import ftplib, io, os, shutil, signal, socket, subprocess, sys, tempfile, time

BIN, PARENT, DOL = sys.argv[1], sys.argv[2], sys.argv[3]
HOST, PORT = "127.0.0.1", int(os.environ.get("FTP_PORT", "2121"))
passes, fails = 0, []


def check(name, cond, detail=""):
    global passes
    if cond:
        passes += 1
    else:
        fails.append(name)
        print("FAIL", name, detail)


class Server:
    def __init__(self, argv0=None, run=None, cards=("flippyroot", "sda:")):
        self.run = run or tempfile.mkdtemp(prefix="life.", dir=PARENT)
        for c in cards:
            os.makedirs(os.path.join(self.run, c), exist_ok=True)
        if "flippyroot" in cards:
            os.makedirs(os.path.join(self.run, "flippyroot", "Apps"), exist_ok=True)
            shutil.copy(DOL, os.path.join(self.run, "flippyroot", "Apps", "good.dol"))
        self.log = open(os.path.join(self.run, "server.log"), "wb")
        self.p = subprocess.Popen([argv0 or BIN], executable=BIN, cwd=self.run, stdout=self.log, stderr=subprocess.STDOUT)
        for _ in range(100):
            try:
                socket.create_connection((HOST, PORT), timeout=0.2).close()
                break
            except OSError:
                time.sleep(0.05)
        time.sleep(0.2)

    def wait(self, timeout=8):
        try:
            return self.p.wait(timeout)
        except subprocess.TimeoutExpired:
            self.p.kill()
            return "still running"

    def text(self):
        self.log.flush()
        return open(os.path.join(self.run, "server.log"), errors="replace").read()

    def clean(self, name):
        t = self.text()
        check(name + ": no sanitizer or handle problems",
              not any(k in t for k in ("Sanitizer", "runtime error", "MISUSE", "data race"))
              and "handles open at exit: 0" in t, t[-500:])


def connect():
    f = ftplib.FTP()
    f.connect(HOST, PORT, timeout=20)
    f.login("a", "b")
    return f


def ftp_error(fn):
    try:
        return fn()
    except ftplib.all_errors as e:
        return e


def gone(f):
    """The server said goodbye (421) or closed the connection."""
    try:
        f.voidcmd("NOOP")
        return False
    except ftplib.error_temp as e:
        return str(e).startswith("421")
    except (EOFError, OSError):
        return True


# --- SITE EXIT: clean stop, other clients are told ---------------------------------
s = Server()
a, b = connect(), connect()
check("exit: accepted", a.sendcmd("SITE EXIT").startswith("200"))
check("exit: process ends with code 0", s.wait() == 0)
check("exit: other client was told", gone(b))
t = s.text()
check("exit: cards closed before leaving", "gcremote: leaving" in t and "fatUnmount sda" in t)
s.clean("exit")

# --- SITE RUN: the real DOL check, then boot ---------------------------------------
s = Server()
a = connect()
good = open(DOL, "rb").read()
bad = {
    "truncated.dol": good[:5000],
    "junk.dol": os.urandom(20000),
    "badaddr.dol": good[:0x48] + b"\x90\x00\x00\x00" + good[0x4C:],     # first section loads outside memory
    "badentry.dol": good[:0xE0] + b"\x80\x00\x00\x00" + good[0xE4:],    # entry point outside the program
}
for name, data in bad.items():
    a.storbinary(("STOR /" + D.SDCARD_A + "/") + name, io.BytesIO(data))
    try:
        a.sendcmd(("SITE RUN /" + D.SDCARD_A + "/") + name)
        check("run: %s refused" % name, False, "was accepted")
    except ftplib.error_perm as e:
        check("run: %s refused" % name, "cannot start it" in str(e).lower() or "not a dol" in str(e).lower(), str(e))
check("run: still serving after refusals", a.voidcmd("NOOP").startswith("200"))
r = a.sendcmd(("SITE RUN /" + D.FLIPPY + "/Apps/good.dol"))
check("run: accepted", r.startswith("200 Starting /" + D.FLIPPY + "/Apps/good.dol (") and "MB)" in r, r)
check("run: process boots the DOL (code 77)", s.wait() == 77)
t = s.text()
check("run: cards closed, then boot with the whole file",
      "fatUnmount sda" in t and "FAKE BOOT of %d bytes" % len(good) in t
      and t.index("fatUnmount sda") < t.index("FAKE BOOT"), t[-400:])
s.clean("run")

# --- SITE RUN from a FAT card too ---------------------------------------------------
s = Server()
a = connect()
a.storbinary(("STOR /" + D.SDCARD_A + "/copy.dol"), io.BytesIO(good))
check("run from sd card: accepted", a.sendcmd(("SITE RUN /" + D.SDCARD_A + "/copy.dol")).startswith("200"))
check("run from sd card: boots", s.wait() == 77)
s.clean("run from sd card")

# --- SITE REBOOT ---------------------------------------------------------------------
s = Server()
a = connect()
check("reboot: accepted", a.sendcmd("SITE REBOOT").startswith("200"))
check("reboot: console reset (code 55)", s.wait() == 55)
check("reboot: cards closed first", "fatUnmount sda" in s.text())
s.clean("reboot")

# --- restart while another client is in the middle of an upload ---------------------
for label, how, code in (("run during upload", "run", 77), ("START during upload", "start", 0)):
    s = Server()
    a, b = connect(), connect()
    a.voidcmd("TYPE I")
    conn = a.transfercmd(("STOR /" + D.FLIPPY + "/half.bin"))
    conn.sendall(b"x" * 200000)
    time.sleep(0.5)                       # the upload is open and waiting for more data
    if how == "run":
        try: b.sendcmd(("SITE RUN /" + D.FLIPPY + "/Apps/good.dol")); check(label + ": refused while the upload runs", False)
        except ftplib.error_temp as e: check(label + ": refused while the upload runs", str(e).startswith("450 busy: 1 transfer is running"), str(e))
        check(label + ": accepted with FORCE", b.sendcmd(("SITE RUN /" + D.FLIPPY + "/Apps/good.dol FORCE")).startswith("200"))
    else:
        s.p.send_signal(signal.SIGTERM)   # the shim turns this into the START button
    check(label + ": ends with code %d and does not hang" % code, s.wait() == code)
    conn.close()
    s.clean(label)

# --- two restart requests at once: the second is turned away ------------------------
s = Server()
a, b = connect(), connect()
check("double: first accepted", a.sendcmd(("SITE RUN /" + D.FLIPPY + "/Apps/good.dol")).startswith("200"))
try:
    r = b.sendcmd("SITE EXIT")
    check("double: second refused", False, r)
except ftplib.error_temp as e:
    check("double: second refused", str(e).startswith("450") or str(e).startswith("421"), str(e))
except (EOFError, OSError):
    check("double: second refused", True)
check("double: the first request wins", s.wait() == 77)
s.clean("double")

# --- an open SSH session must be told when the console restarts ---
s = Server()
kh = os.path.join(s.run, "kh")
ssh = subprocess.Popen(["ssh", "-tt", "-p", str(PORT + 1), "-o", "UserKnownHostsFile=" + kh, "-o", "StrictHostKeyChecking=accept-new",
                        "-o", "BatchMode=yes", "-o", "PubkeyAuthentication=no", "gc@127.0.0.1"],
                       stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
time.sleep(4)
a = connect()
check("restart with open sessions: accepted", a.sendcmd(("SITE RUN /" + D.FLIPPY + "/Apps/good.dol")).startswith("200"))
t0 = time.time()
# only read: closing the client's input would itself end the session (like Ctrl-D)
import select
out = b""
while time.time() - t0 < 8:
    r, _, _ = select.select([ssh.stdout], [], [], 0.5)
    if r:
        d = os.read(ssh.stdout.fileno(), 4096)
        if not d:
            break
        out += d
ended = ssh.poll() is not None or ssh.wait(timeout=2) is not None
check("open ssh session is closed within 8 s", ended, "still connected")
check("ssh user is told why", b"stopping or restarting" in out, out[-200:])
check("restart still happens", s.wait() == 77)
s.clean("restart with sessions")

# --- one set of settings: the start card's own .gcremote, else the first card with one, else fresh on the start card ---
s = Server()
a = connect(); a.sendcmd("SITE EXIT"); s.wait()
fkey = os.path.join(s.run, "flippyroot", ".gcremote", "ssh_host_ed25519_key.der")
check("settings: started from the Flippy card, key kept there", os.path.exists(fkey))
check("settings: started without a device name, the log says which device it took", ("Settings: gcremote was started without a device name (network, or a loader that gives none), using %s" % D.FLIPPY) in s.text(), s.text()[:600])
s.clean("settings without a card name")
# started from SD card A, which has no settings: the Flippy card's are used, nothing is copied
s2 = Server((D.SDCARD_A + ":/apps/gcremote/default.dol"), s.run)
a = connect(); info = a.sendcmd("SITE INFO"); a.sendcmd("SITE EXIT"); s2.wait()
sdir = os.path.join(s.run, "sda:", ".gcremote")
check("settings: started from a card without settings: the other card's are used, nothing copied",
      not os.path.exists(sdir) and ("data %s:/.gcremote" % D.FLIPPY) in info and "copied from" not in s2.text(), info)
check("settings: the log names the card that has them and the start card",
      ("Settings: on %s, the first device that has them (gcremote was started from %s)" % (D.FLIPPY, D.SDCARD_A)) in s2.text(), s2.text()[:600])
s2.clean("settings found on another card")
# SD card A gets settings of its own: started from it they are used, started from the Flippy card they are not (the log says so)
os.makedirs(sdir); open(os.path.join(sdir, "config.ini"), "w").write("[network]\nname = cardA\n")
s3 = Server((D.SDCARD_A + ":/apps/gcremote/default.dol"), s.run)
a = connect(); info = a.sendcmd("SITE INFO"); a.sendcmd("SITE EXIT"); s3.wait()
check("settings: the start card's own settings come first", ("data %s:/.gcremote" % D.SDCARD_A) in info and
      ("Settings: on %s, the device gcremote was started from" % D.SDCARD_A) in s3.text() and
      ("Settings: %s has settings of its own, they are not used" % D.FLIPPY) in s3.text(), s3.text()[:600])
s3.clean("settings on the start card")
s4 = Server((D.FLIPPY + ":/Apps/good.dol"), s.run)
a = connect(); a.sendcmd("SITE EXIT"); s4.wait()
check("settings: started from the Flippy card by name: its settings are used", ("Settings: on %s, the device gcremote was started from" % D.FLIPPY) in s4.text() and
      ("Settings: %s has settings of its own, they are not used" % D.SDCARD_A) in s4.text(), s4.text()[:600])
s4.clean("settings on the Flippy start card")
# no card has settings: a fresh start on the start card
shutil.rmtree(sdir); shutil.rmtree(os.path.join(s.run, "flippyroot", ".gcremote"))
s5 = Server((D.SDCARD_A + ":/apps/gcremote/default.dol"), s.run)
a = connect(); info = a.sendcmd("SITE INFO"); a.sendcmd("SITE EXIT"); s5.wait()
check("settings: no card has settings: new ones on the start card", os.path.exists(os.path.join(sdir, "ssh_host_ed25519_key.der")) and
      not os.path.exists(os.path.join(s.run, "flippyroot", ".gcremote")) and
      ("Settings: on %s, the device gcremote was started from (new)" % D.SDCARD_A) in s5.text(), s5.text()[:600])
s5.clean("fresh settings")

# --- the remote pad (SITE PAD, item 17): off by default, then it presses keys like controller 1 ----------------
s = Server()
a = connect()
r = ftp_error(lambda: a.sendcmd("SITE PAD UP"))
check("pad: off by default: 550 and the setting named", "550" in str(r) and "remote pad is off (set remote_pad = on in config.ini)" in str(r), r)
check("pad: SITE HELP lists SITE PAD and SCREENSHOT [SMALL | TINY]", "PAD <key>[:ms]" in a.sendcmd("SITE HELP") and "SCREENSHOT [SMALL | TINY]" in a.sendcmd("SITE HELP"))
check("pad: no 'Remote pad: on' line while it is off", "Remote pad: on" not in s.text())
a.sendcmd("SITE EXIT"); s.wait()
s.clean("remote pad off")
run = tempfile.mkdtemp(prefix="life.", dir=PARENT)
os.makedirs(os.path.join(run, "flippyroot", ".gcremote"), exist_ok=True)
open(os.path.join(run, "flippyroot", ".gcremote", "config.ini"), "w").write("[security]\nremote_pad = on\n")
s = Server(run=run)
check("pad: the log says the remote pad is on", "Remote pad: on" in s.text(), s.text()[:500])
a = connect()
t0 = time.time(); r = a.sendcmd("SITE PAD UP UP A"); dt = time.time() - t0
check("pad: three keys pressed, 150 ms each and 150 ms between", r.startswith("200") and "3 keys pressed" in r and 0.7 < dt < 2.0, (r, dt))
t0 = time.time(); r = a.sendcmd("SITE PAD a:400"); dt = time.time() - t0
check("pad: a key with a time (any case)", r.startswith("200") and "1 key pressed" in r and 0.35 < dt < 1.2, (r, dt))
for bad, why in (("SITE PAD", "usage"), ("SITE PAD FIRE", "not a key"), ("SITE PAD UP:0", "1 to 10000"), ("SITE PAD UP:10001", "1 to 10000"), ("SITE PAD UP:x", "milliseconds"),
                 ("SITE PAD " + " ".join(["A"] * 21), "at most 20")):
    r = ftp_error(lambda: a.sendcmd(bad))
    check("pad: %s is refused with 501 (%s)" % (bad[:30], why), "501" in str(r) and why in str(r), r)
# START is the key the host build reacts to (it leaves gcremote like START on the controller)
t0 = time.time()
try: a.sendcmd("SITE PAD START:200")
except (EOFError, ConnectionError, ftplib.all_errors): pass                  # the server leaves while the key is down
code = s.wait(10)
check("pad: START pressed by remote leaves gcremote, like the controller (host build: exit code)", code != "still running", code)
s.clean("remote pad on")

# --- GC Loader and MMCE ---------------------------------------------------------------
def root(f):
    return set(f.nlst("/"))

s = Server(cards=("flippyroot", "gcl:", "sda:", "mmca:", "mmcb:", "mmc2:"))
open(os.path.join(s.run, "mcb.present"), "w").close()
time.sleep(3.3)                                             # the card rescan runs at most every 3 s
a = connect()
r = root(a)
check("devices: GC Loader is not probed while a FlippyDrive is there", D.GCLOADER not in r and D.FLIPPY in r, r)
check("devices: SD Gecko wins over MMCE in the same slot", D.SDCARD_A in r and D.MMCE_A not in r, r)
check("devices: an MMCE shows its SD card and its current memory card", D.MMCE_B in r and D.MEMCARD_B in r, r)
check("devices: MMCE in port 2", D.MMCE_SP2 in r, r)
check("devices: the root lists the devices in the order of devnames.h", a.nlst("/") == [n for n in D.ORDER if n in r], a.nlst("/"))
info = a.sendcmd("SITE INFO")
check("devices: SITE INFO lists them in that order", (" devices " + " ".join(n for n in D.ORDER if n in r)) in info, info)
a.storbinary(("STOR /" + D.MMCE_B + "/x.bin"), io.BytesIO(b"mmce"))
check("devices: MMCE card is writable", open(os.path.join(s.run, "mmcb:", "x.bin"), "rb").read() == b"mmce")
cards = a.sendcmd("SITE DEVICES")
a.sendcmd("SITE EXIT"); s.wait()
s.clean("devices with Flippy")

s = Server("gcldr:/apps/gcremote/default.dol", cards=("gcl:",))
a = connect()
r = root(a)
check("devices: GC Loader found when there is no FlippyDrive", r == {D.GCLOADER}, r)
a.storbinary(("STOR /" + D.GCLOADER + "/y.bin"), io.BytesIO(b"loader"))
check("devices: GC Loader card is writable", open(os.path.join(s.run, "gcl:", "y.bin"), "rb").read() == b"loader")
check("devices: started from the GC Loader, format refused", a.sendcmd("SITE INFO").find("/" + D.GCLOADER + "/apps/gcremote/default.dol") > 0 and
      "started from" in str(ftp_error(lambda: a.sendcmd(("SITE FORMAT " + D.GCLOADER + " " + D.GCLOADER)))))
a.sendcmd("SITE EXIT"); s.wait()
check("devices: settings on the GC Loader card", os.path.exists(os.path.join(s.run, "gcl:", ".gcremote", "ssh_host_ed25519_key.der")))
s.clean("GC Loader")

print("\n%d passed, %d failed" % (passes, len(fails)))
for n in fails:
    print("  FAILED:", n)
sys.exit(1 if fails else 0)
