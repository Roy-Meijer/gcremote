#!/usr/bin/env python3
"""SMB tests with smbclient against the Linux host build. usage: test_smb.py <run dir>"""
import devnames as D
import hashlib, os, random, re, subprocess, sys, time
RUN = sys.argv[1]
BASE = int(os.environ.get("FTP_PORT", "2121"))
PORT = str(BASE + 3)
passes, fails = 0, []
def check(n, c, d=""):
    global passes
    if c: passes += 1
    else: fails.append(n); print("FAIL", n, repr(d)[:600])
def smb(cmds, user="gc%gamecube", extra=()):
    args = ["smbclient", "-p", PORT, "//127.0.0.1/gamecube", "-m", "SMB3", "-c", cmds] + (["-N"] if user is None else ["-U", user]) + list(extra)
    p = subprocess.run(args, capture_output=True, timeout=120)
    return p.returncode, (p.stdout + p.stderr).decode(errors="replace")
def md5(p): return hashlib.md5(open(p, "rb").read()).hexdigest()
W = os.path.join(RUN, "smbwork"); os.makedirs(W, exist_ok=True)
FL, SDA = os.path.join(RUN, "flippyroot"), os.path.join(RUN, "sda:")

def smb_sessions():
    with open(os.path.join(RUN, "server.log"), errors="replace") as log:
        return re.findall(r"^SMB: client (\d+) (connected as|disconnected)\b", log.read(), re.MULTILINE)

start = len(smb_sessions())
rc, out = smb("ls")
check("login with the default password, cards listed", rc == 0 and (" " + D.FLIPPY + " ") in out and (" " + D.SDCARD_A + " ") in out, out)
until = time.monotonic() + 2
events = smb_sessions()[start:]
while not any(e == "disconnected" for _, e in events) and time.monotonic() < until:
    time.sleep(0.05)
    events = smb_sessions()[start:]
check("SMB login and disconnect use the same client number", len(events) == 2 and events == [(events[0][0], "connected as"), (events[0][0], "disconnected")], events)
p = subprocess.run(["smbclient", "-L", "//127.0.0.1", "-p", PORT, "-U", "gc%gamecube", "-m", "SMB3"], capture_output=True, timeout=60)
out = p.stdout.decode(errors="replace")
check("share list (what Explorer shows for \\\\gamecube)", "gamecube" in out and "Disk" in out and "GameCube" in out and "IPC$" in out, out)
for nm in ("gc", "nope"):
    p = subprocess.run(["smbclient", "-p", PORT, "//127.0.0.1/" + nm, "-U", "gc%gamecube", "-m", "SMB3", "-c", "ls"], capture_output=True, timeout=60)
    check("share name %s is refused, only gamecube exists" % nm, p.returncode != 0 and b"blocks of size" not in p.stdout, p.stdout + p.stderr)
p = subprocess.run(["smbclient", "-p", PORT, "//127.0.0.1/GameCube", "-U", "gc%gamecube", "-m", "SMB3", "-c", "ls"], capture_output=True, timeout=60)
check("share name GameCube works in any case", p.returncode == 0, p.stdout + p.stderr)
p = subprocess.run(["rpcclient", "-p", PORT, "127.0.0.1", "-U", "gc%gamecube", "-c", "netshareenumall; netsharegetinfo gamecube 1; netsharegetinfo nope 1; netsharegetinfo gamecube 502"], capture_output=True, timeout=60)
out = p.stdout.decode(errors="replace")
check("share list levels 1/2, share info, unknown share and level", out.count("netname: gamecube") == 2 and "NETNAMENOTFOUND" in out and "INVALID_LEVEL" in out, out)
rc, out = smb("ls", extra=["--client-protection=sign"])
check("signed connection (what Windows 11 asks for)", rc == 0 and (" " + D.FLIPPY + " ") in out, out)
connected = sum(e == "connected as" for _, e in smb_sessions())
rc, out = smb("ls", user="gc%wrong")
check("wrong password refused", rc != 0 and "LOGON_FAILURE" in out, out)
check("a failed SMB login is not logged as connected", sum(e == "connected as" for _, e in smb_sessions()) == connected)
rc, out = smb("ls", user=None)
check("guest allowed while no password is set", rc == 0 and (" " + D.FLIPPY + " ") in out, out)

zf = bytes(b or 1 for b in random.Random(8).randbytes(200_000))
open(os.path.join(FL, "zerofault.bin"), "wb").write(zf)
rc, out = smb("get %s\\zerofault.bin %s" % (D.FLIPPY, os.path.join(W, "zerofault.bin")))
check("FlippyDrive bytes that read as 0 at the start of a 16 KiB piece are read again (SMB)", rc == 0 and open(os.path.join(W, "zerofault.bin"), "rb").read() == zf, out)
os.remove(os.path.join(FL, "zerofault.bin"))

data = random.Random(7).randbytes(3_300_000)
open(os.path.join(W, "big.bin"), "wb").write(data)
for card, disk in ((D.FLIPPY, FL), (D.SDCARD_A, SDA)):
    rc, out = smb("mkdir %s\\smbtest; put %s %s\\smbtest\\big.bin; get %s\\smbtest\\big.bin %s" % (card, os.path.join(W, "big.bin"), card, card, os.path.join(W, "back_" + card)))
    check("%s: upload 3.3 MB" % card, open(os.path.join(disk, "smbtest", "big.bin"), "rb").read() == data, out)
    check("%s: download it again" % card, md5(os.path.join(W, "back_" + card)) == hashlib.md5(data).hexdigest(), out)
    open(os.path.join(W, "small.bin"), "wb").write(b"short")
    rc, out = smb("put %s %s\\smbtest\\big.bin" % (os.path.join(W, "small.bin"), card))
    check("%s: overwrite with a smaller file leaves only the new data" % card, open(os.path.join(disk, "smbtest", "big.bin"), "rb").read() == b"short", out)
    rc, out = smb("rename %s\\smbtest\\big.bin %s\\smbtest\\renamed.bin; ls %s\\smbtest\\*" % (card, card, card))
    check("%s: rename" % card, "renamed.bin" in out and "big.bin" not in out, out)
    rc, out = smb("rmdir %s\\smbtest" % card)
    check("%s: a folder with files is not removed" % card, os.path.isdir(os.path.join(disk, "smbtest")), out)

rc, out = smb(("rename " + D.FLIPPY + "\\smbtest\\renamed.bin " + D.SDCARD_A + "\\smbtest\\moved.bin"))
check("move across cards", os.path.exists(os.path.join(SDA, "smbtest", "moved.bin")) and not os.path.exists(os.path.join(FL, "smbtest", "renamed.bin")), out)
open(os.path.join(SDA, "smbtest", "x.txt"), "w").write("x")
open(os.path.join(SDA, "smbtest", "y.dat"), "w").write("y")
rc, out = smb(("ls " + D.SDCARD_A + "\\smbtest\\*.txt"))
check("wildcards", "x.txt" in out and "y.dat" not in out, out)
rc, out = smb(("ls " + D.SDCARD_A + "\\smbtest\\nothing*"))
check("no match is reported", "NO_SUCH_FILE" in out, out)
rc, out = smb(("deltree " + D.SDCARD_A + "\\smbtest; deltree " + D.FLIPPY + "\\smbtest; ls"))
check("delete folders with everything in them", not os.path.exists(os.path.join(SDA, "smbtest")) and not os.path.exists(os.path.join(FL, "smbtest")), out)
rc, out = smb(("get " + D.FLIPPY + "\\nothere.bin %s") % os.path.join(W, "x"))
check("missing file reported", "OBJECT_NAME_NOT_FOUND" in out, out)
rc, out = smb(("put %s " + D.FLIPPY + "\\a:b") % os.path.join(W, "small.bin"))
check("stream names refused", rc != 0 or "OBJECT_NAME_INVALID" in out, out)

os.makedirs(os.path.join(FL, ".gcremote"), exist_ok=True)
rc, out = smb(("ls " + D.FLIPPY + "\\*"))
check("hidden folder shows with the hidden attribute", any(".gcremote" in l and "H" in l.split()[1] for l in out.splitlines() if l.strip().startswith(".gcremote")), out)

# memory card saves through SMB
def gci(game, name, blocks, seed):
    import struct
    h = bytearray(b"\xff" * 64); h[0:4] = game; h[4:6] = b"01"; h[6] = 0xFF; h[7] = 0x02; h[8:40] = name.ljust(32, b"\0")
    struct.pack_into(">IIHHBBHHHI", h, 0x28, 1, 0x40, 0x5555, 0xAAAA, 0x04, 0, 17, blocks, 0xFFFF, 0x20)
    return bytes(h) + bytes((seed + i * 3) & 0xFF for i in range(blocks * 8192))
open(os.path.join(RUN, "mcb.present"), "w").close(); time.sleep(3.3)
save = gci(b"GSMB", b"smbsave", 2, 1)
open(os.path.join(W, "save.gci"), "wb").write(save)
rc, out = smb(("ls; put %s " + D.MEMCARD_B + "\\upload.gci; ls " + D.MEMCARD_B + "\\*") % os.path.join(W, "save.gci"))
check("memory card: upload imports the save", "01-GSMB-smbsave.gci" in out, out)
check("Dolphin region folders are off by default", " EUR " not in out and " USA " not in out, out)
rc, out = smb(("get " + D.MEMCARD_B + "\\01-GSMB-smbsave.gci %s") % os.path.join(W, "save_back.gci"))
check("memory card: download the save", open(os.path.join(W, "save_back.gci"), "rb").read()[64:] == save[64:], out)
bk = os.path.join(FL, ".gcremote", "backups", D.MEMCARD_B)
before = set(os.listdir(bk)) if os.path.isdir(bk) else set()
rc, out = smb(("del " + D.MEMCARD_B + "\\01-GSMB-smbsave.gci; ls " + D.MEMCARD_B + "\\*"))
after = set(os.listdir(bk)) if os.path.isdir(bk) else set()
check("memory card: delete makes a backup first", "smbsave" not in out.split("blocks")[0] and len(after - before) == 1, (out, after - before))
os.remove(os.path.join(RUN, "mcb.present")); time.sleep(3.3)

# a password set with passwd is used for SMB too, and turns guests away
def shell(keys, pw=None):
    opts = ["-p", str(BASE + 1), "-o", "UserKnownHostsFile=" + os.path.join(RUN, "kh_smb"), "-o", "StrictHostKeyChecking=accept-new",
            "-o", "PubkeyAuthentication=no"]
    argv = (["sshpass", "-p", pw, "ssh", "-tt"] + opts + ["-o", "PreferredAuthentications=password"]) if pw else (["ssh", "-tt"] + opts + ["-o", "BatchMode=yes"])
    p = subprocess.Popen(argv + ["gc@127.0.0.1"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    time.sleep(3)
    for k in keys:
        p.stdin.write(k.encode()); p.stdin.flush(); time.sleep(0.8)
    try:
        return p.communicate(timeout=20)[0].decode(errors="replace")
    except subprocess.TimeoutExpired:
        p.kill(); return p.communicate()[0].decode(errors="replace")
out = shell(["passwd\r", "secret9\r", "secret9\r", "exit\r"])
check("passwd set", "assword set" in out, out[-300:])
rc, out = smb("ls", user="gc%secret9")
check("passwd password works for SMB", rc == 0, out)
rc, out = smb("ls", user=None)
check("no guests once a password is set", rc != 0, out)
rc, out = smb("ls", user="gc%gamecube")
check("the default password no longer works", rc != 0, out)
out = shell(["passwd\r", "\r", "\r", "exit\r"], pw="secret9")
check("passwd removed", "assword removed" in out, out[-300:])
rc, out = smb("ls")
check("password removed again: default works", rc == 0, out)

# the Linux kernel client (much closer to Windows: compound requests, SMB 3, signing), when this machine can mount
MNT = os.path.join(RUN, "mnt")
os.makedirs(MNT, exist_ok=True)
m = subprocess.run(["mount", "-t", "cifs", "//127.0.0.1/gamecube", MNT, "-o", "port=%s,username=gc,password=gamecube,vers=3.0,cache=none" % PORT], capture_output=True)
if m.returncode == 0:
    try:
        src = os.path.join(W, "big.bin")
        sh = lambda c: subprocess.run(c, shell=True, capture_output=True, timeout=120)
        open(os.path.join(SDA, "dated.bin"), "w").write("x")
        os.utime(os.path.join(SDA, "dated.bin"), (1600000000, 1600000000))
        m1 = os.stat(os.path.join(MNT, D.SDCARD_A, "dated.bin")).st_mtime; time.sleep(11)
        m2 = os.stat(os.path.join(MNT, D.SDCARD_A, "dated.bin")).st_mtime
        check("mount: a file keeps its own date (caches like rclone rely on it)", m1 == m2 and time.gmtime(m1).tm_year == 2020, (m1, m2))
        os.remove(os.path.join(SDA, "dated.bin"))
        sh(("cp %s %s/" + D.SDCARD_A + "/k.bin") % (src, MNT))
        check("mount: copy in", open(os.path.join(SDA, "k.bin"), "rb").read() == data)
        sh(("printf tail >> %s/" + D.SDCARD_A + "/k.bin") % MNT)
        check("mount: append", open(os.path.join(SDA, "k.bin"), "rb").read() == data + b"tail")
        sh(("printf XYZ | dd of=%s/" + D.SDCARD_A + "/k.bin bs=1 seek=10 conv=notrunc") % MNT)
        check("mount: write in the middle", open(os.path.join(SDA, "k.bin"), "rb").read()[8:15] == data[8:10] + b"XYZ" + data[13:15])
        sh(("truncate -s 1000 %s/" + D.SDCARD_A + "/k.bin") % MNT)
        check("mount: truncate", os.path.getsize(os.path.join(SDA, "k.bin")) == 1000)
        sh(("mkdir -p %s/" + D.SDCARD_A + "/d1/d2 && cp %s %s/" + D.SDCARD_A + "/d1/d2/ && mv %s/" + D.SDCARD_A + "/d1 %s/" + D.FLIPPY + "/d1moved") % (MNT, src, MNT, MNT, MNT))
        check("mount: move a folder tree across cards", open(os.path.join(FL, "d1moved", "d2", "big.bin"), "rb").read() == data
              and not os.path.exists(os.path.join(SDA, "d1")))
        r = sh(("cmp %s %s/" + D.FLIPPY + "/d1moved/d2/big.bin") % (src, MNT))
        check("mount: read back", r.returncode == 0, r.stdout + r.stderr)
        sh(("rm -rf %s/" + D.FLIPPY + "/d1moved %s/" + D.SDCARD_A + "/k.bin") % (MNT, MNT))
        check("mount: rm -r", not os.path.exists(os.path.join(FL, "d1moved")) and not os.path.exists(os.path.join(SDA, "k.bin")))
    finally:
        subprocess.run(["umount", MNT], capture_output=True)
else:
    print("(kernel SMB mount not available here, skipped:", m.stderr.decode().strip()[:100], ")")

# the end of files just under 4 GiB (the 32 bit limit is checked after the read is cut at the end of the file): libsmb2 reads at an offset
HERE = os.path.dirname(os.path.abspath(__file__))
PR = os.path.join(W, "smb_pread")
b = subprocess.run(["gcc", "-O1", "-I", os.path.join(HERE, "..", "lib", "libsmb2", "include"), os.path.join(HERE, "smb_pread.c"), os.path.join(HERE, "libsmb2_host.a"), "-o", PR], capture_output=True)
check("smb_pread builds", b.returncode == 0, b.stderr)
for size, off, want in ((2**32 - 1000, 2**32 - 1000 - 300, "300"), (2**32 - 1, 2**32 - 1 - 100, "100"), (2**32 - 1, 2**32 - 300000, "65536")):
    with open(os.path.join(SDA, "edge4g.bin"), "wb") as fh: fh.truncate(size)      # sparse: no room taken
    p = subprocess.run([PR, "127.0.0.1:" + PORT, "gamecube", D.SDCARD_A + "/edge4g.bin", str(off), "65536"], capture_output=True, timeout=60)
    got = p.stdout.decode(errors="replace").strip()
    check("read near the end of a file of 4 GiB - %d: %s bytes" % (2**32 - size, want), got == want, (got, p.stderr))
os.remove(os.path.join(SDA, "edge4g.bin"))

# clients that vanish without closing: once the 4 places are full, the longest silent one makes room
import socket
ghosts = []
for _ in range(8):                         # until the server turns new clients away
    try: ghosts.append(socket.create_connection(("127.0.0.1", int(PORT))))
    except OSError: pass
    time.sleep(0.3)
    rc, out = smb("ls")
    if rc != 0: break
check("4 silent clients fill all places", rc != 0, out)
time.sleep(5)
rc, out = smb("ls")
check("after a while a silent client makes room", rc == 0 and D.FLIPPY in out, out)
for g in ghosts: g.close()

print("\nsmb: %d passed, %d failed" % (passes, len(fails)))
for n in fails: print("  FAILED:", n)
sys.exit(1 if fails else 0)
