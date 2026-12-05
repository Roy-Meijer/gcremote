#!/usr/bin/env python3
"""Backups copied to a PC share: the test server copies to its own SMB share (another card).
usage: test_pcbackup.py <host binary> <parent dir>"""
import devnames as D
import ftplib, io, os, struct, subprocess, sys, tempfile, time
BIN, PARENT = sys.argv[1:3]
PORT = int(os.environ.get("FTP_PORT", "2121"))
passes, fails = 0, []
def check(n, c, d=""):
    global passes
    if c: passes += 1
    else: fails.append(n); print("FAIL", n, repr(d)[:500])

def gci(game, name, blocks, seed):
    h = bytearray(b"\xff" * 64); h[0:4] = game; h[4:6] = b"01"; h[6] = 0xFF; h[7] = 0x02; h[8:40] = name.ljust(32, b"\0")
    struct.pack_into(">IIHHBBHHHI", h, 0x28, 1, 0x40, 0x5555, 0xAAAA, 0x04, 0, 17, blocks, 0xFFFF, 0x20)
    return bytes(h) + bytes((seed + i) & 0xFF for i in range(blocks * 8192))

run = tempfile.mkdtemp(prefix="pcb.", dir=PARENT)
os.makedirs(os.path.join(run, "flippyroot", ".gcremote")); os.mkdir(os.path.join(run, "sda:"))
cfg = os.path.join(run, "flippyroot", ".gcremote", "config.ini")
open(cfg, "w").write(("[backup]\ntarget = \\\\127.0.0.1:%d\\gamecube\\" + D.SDCARD_A + "\\pc-backups\nuser = gc\npassword = gamecube\n") % (PORT + 3))
log = open(os.path.join(run, "server.log"), "wb")
p = subprocess.Popen([BIN], cwd=run, stdout=log, stderr=subprocess.STDOUT,
                     env=dict(os.environ, TZ="UTC", LSAN_OPTIONS="suppressions=" + os.path.join(os.path.dirname(BIN), "lsan.supp")))
time.sleep(2.5)
def ssh(cmd):
    r = subprocess.run(["ssh", "-p", str(PORT + 1), "-o", "UserKnownHostsFile=/dev/null", "-o", "StrictHostKeyChecking=no", "-o", "LogLevel=ERROR",
                        "-o", "BatchMode=yes", "-o", "PubkeyAuthentication=no", "gc@127.0.0.1", cmd], capture_output=True, timeout=120)
    return r.stdout.decode(errors="replace") + r.stderr.decode(errors="replace")
def wait_for(path, secs=10):
    for _ in range(secs * 10):
        if os.path.exists(path): return True
        time.sleep(0.1)
    return False

open(os.path.join(run, "mcb.present"), "w").close(); time.sleep(4)
log.flush()
check("a card put in is found without listing /", D.MEMCARD_B + ": found" in open(os.path.join(run, "server.log"), errors="replace").read())
f = ftplib.FTP(); f.connect("127.0.0.1", PORT, timeout=30); f.login("a", "b"); f.nlst("/")
save = gci(b"GPCB", b"pcsave", 2, 3)
f.storbinary(("STOR /" + D.MEMCARD_B + "/s.gci"), io.BytesIO(save))
f.delete(("/" + D.MEMCARD_B + "/01-GPCB-pcsave.gci"))
card_bk = os.path.join(run, "flippyroot", ".gcremote", "backups", D.MEMCARD_B)
pc_bk = os.path.join(run, "sda:", "pc-backups", D.MEMCARD_B)
name = os.listdir(card_bk)[0] if os.path.isdir(card_bk) and os.listdir(card_bk) else ""
check("backup on the start card", name.endswith("-01-GPCB-pcsave.gci"), os.listdir(card_bk) if os.path.isdir(card_bk) else None)
check("the same backup copied to the PC share", wait_for(os.path.join(pc_bk, name)) and open(os.path.join(pc_bk, name), "rb").read() == open(os.path.join(card_bk, name), "rb").read(),
      os.listdir(pc_bk) if os.path.isdir(pc_bk) else None)
check("nothing left waiting", not os.path.exists(os.path.join(run, "flippyroot", ".gcremote", "backups", "pc-pending")))
out = ssh("backup")
check("backup shows where they go and the last result", "pc-backups" in out and "copied 1" in out, out)

# PC away: the copy waits, and goes once the PC is back
open(cfg, "w").write(("[backup]\ntarget = \\\\127.0.0.1:1\\gc\\" + D.SDCARD_A + "\\pc-backups\n"))
save2 = gci(b"GPCB", b"pcsave", 2, 4)                       # not the same as the newest backup: a new one is made
f.storbinary(("STOR /" + D.MEMCARD_B + "/s.gci"), io.BytesIO(save2)); f.delete(("/" + D.MEMCARD_B + "/01-GPCB-pcsave.gci"))
time.sleep(2)
pending = os.path.join(run, "flippyroot", ".gcremote", "backups", "pc-pending")
check("an unreachable PC: the copy waits in pc-pending", os.path.exists(pending) and "pcsave" in open(pending).read())
open(cfg, "w").write(("[backup]\ntarget = //127.0.0.1:%d/gamecube/" + D.SDCARD_A + "/pc-backups\nuser = gc\npassword = gamecube\n") % (PORT + 3))
out = ssh("backup now")
check("backup now copies the waiting ones", "copied 1" in out and len(os.listdir(pc_bk)) == 2 and not os.path.exists(pending), (out, os.listdir(pc_bk)))
open(cfg, "w").write("")
out = ssh("backup")
check("without a target it says how to set one up", "No PC set up" in out, out)
f.quit()
p.send_signal(15)
try: p.wait(8)
except subprocess.TimeoutExpired: p.kill()
t = open(os.path.join(run, "server.log"), errors="replace").read()
check("server clean", "Sanitizer" not in t and "runtime error" not in t, t[-500:])
print("\npcbackup: %d passed, %d failed" % (passes, len(fails)))
for n in fails: print("  FAILED:", n)
sys.exit(1 if fails else 0)
