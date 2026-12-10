#!/usr/bin/env python3
"""SFTP tests with OpenSSH's sftp and scp against the host build. usage: test_sftp.py <run dir>"""
import devnames as D
import hashlib, os, shutil, subprocess, sys
RUN = sys.argv[1]
PORT = str(int(os.environ.get("FTP_PORT", "2121")) + 1)
KH = os.path.join(RUN, "kh_sftp")
OPTS = ["-o", "UserKnownHostsFile=" + KH, "-o", "StrictHostKeyChecking=accept-new", "-o", "BatchMode=yes", "-o", "PubkeyAuthentication=no"]
LOCAL = os.path.join(RUN, "sftp_local")
os.makedirs(LOCAL, exist_ok=True)
passes, fails = 0, []
def check(n, c, d=""):
    global passes
    if c: passes += 1
    else: fails.append(n); print("FAIL", n, repr(d)[:600])
def sftp(cmds, timeout=120):
    p = subprocess.run(["sftp", "-P", PORT] + OPTS + ["-b", "-", "gc@127.0.0.1"], input="\n".join(cmds).encode(), capture_output=True, timeout=timeout, cwd=LOCAL)
    return p.returncode, p.stdout.decode(errors="replace"), p.stderr.decode(errors="replace")
def disk(dev, rel):
    return os.path.join(RUN, {D.FLIPPY: "flippyroot", "sda": "sda:", "sd2": "sd2:"}[dev], rel)
def readf(dev, rel):
    try: return open(disk(dev, rel), "rb").read()
    except OSError: return None

big = os.urandom(3 * 1024 * 1024 + 12345)
small = b"hello over sftp\n"
open(os.path.join(LOCAL, "big.bin"), "wb").write(big)
open(os.path.join(LOCAL, "small.txt"), "wb").write(small)

rc, out, err = sftp(["pwd", "ls"])
check("connect, pwd, ls of /", rc == 0 and "Remote working directory: /" in out and D.FLIPPY in out and D.SDCARD_A in out, (rc, out, err))
rc, out, err = sftp([("mkdir /" + D.FLIPPY + "/sf"), ("cd /" + D.FLIPPY + "/sf"), "put big.bin", "put small.txt", "ls -l"])
check("mkdir + put", rc == 0 and readf(D.FLIPPY, "sf/big.bin") == big and readf(D.FLIPPY, "sf/small.txt") == small, (rc, out[-300:], err[-300:]))
check("ls -l shows sizes", str(len(big)) in out and "small.txt" in out, out[-400:])
os.remove(os.path.join(LOCAL, "big.bin"))
rc, out, err = sftp([("get /" + D.FLIPPY + "/sf/big.bin"), ("get /" + D.FLIPPY + "/sf/small.txt got.txt")])
check("get", rc == 0 and open(os.path.join(LOCAL, "big.bin"), "rb").read() == big and open(os.path.join(LOCAL, "got.txt"), "rb").read() == small, (rc, err[-300:]))
# overwrite with smaller content truncates
open(os.path.join(LOCAL, "big.bin"), "wb").write(b"short now")
rc, out, err = sftp([("put big.bin /" + D.FLIPPY + "/sf/big.bin")])
check("put over an existing file replaces it", readf(D.FLIPPY, "sf/big.bin") == b"short now", (readf(D.FLIPPY, "sf/big.bin") or b"")[:40])
# resume a partial upload
part = os.urandom(500000)
open(disk(D.FLIPPY, "sf/resume.bin"), "wb").write(part[:200000])
open(os.path.join(LOCAL, "resume.bin"), "wb").write(part)
rc, out, err = sftp([("reput resume.bin /" + D.FLIPPY + "/sf/resume.bin")])
check("reput (resume upload)", rc == 0 and readf(D.FLIPPY, "sf/resume.bin") == part, (rc, err[-300:]))
# rename, across cards, never overwrites
rc, out, err = sftp([("rename /" + D.FLIPPY + "/sf/small.txt /" + D.FLIPPY + "/sf/renamed.txt")])
check("rename", rc == 0 and readf(D.FLIPPY, "sf/renamed.txt") == small and readf(D.FLIPPY, "sf/small.txt") is None, (rc, err))
rc, out, err = sftp([("rename /" + D.FLIPPY + "/sf/renamed.txt /" + D.SDCARD_A + "/moved.txt")])
check("rename across cards moves", rc == 0 and readf("sda", "moved.txt") == small, (rc, err))
open(disk(D.FLIPPY, "sf/keep.txt"), "wb").write(b"keep me")
rc, out, err = sftp([("rename /" + D.SDCARD_A + "/moved.txt /" + D.FLIPPY + "/sf/keep.txt")])
check("rename onto an existing file fails", rc != 0 and readf(D.FLIPPY, "sf/keep.txt") == b"keep me" and readf("sda", "moved.txt") == small, (rc, err))
# remove, rmdir rules
rc, out, err = sftp([("rmdir /" + D.FLIPPY + "/sf")])
check("rmdir of a full folder fails", rc != 0 and os.path.isdir(disk(D.FLIPPY, "sf")), (rc, err))
rc, out, err = sftp([("rm /" + D.FLIPPY + "/sf")])
check("rm of a folder fails", rc != 0 and os.path.isdir(disk(D.FLIPPY, "sf")), (rc, err))
rc, out, err = sftp([("rm /" + D.FLIPPY)])
check("a card cannot be removed", rc != 0 and os.path.isdir(disk(D.FLIPPY, "")), (rc, err))
rc, out, err = sftp([("get /" + D.FLIPPY + "/nope.bin")])
check("get of a missing file fails", rc != 0 and "not found" in err.lower(), (rc, err))
rc, out, err = sftp([("put small.txt /" + D.FLIPPY + "/sf")])
check("put onto a folder name keeps the folder", os.path.isdir(disk(D.FLIPPY, "sf")), (rc, err))
os.remove(disk(D.FLIPPY, "sf/small.txt")) if os.path.exists(disk(D.FLIPPY, "sf/small.txt")) else None
rc, out, err = sftp([("rm /" + D.SDCARD_A + "/moved.txt"), ("rm /" + D.FLIPPY + "/sf/keep.txt"), ("rm /" + D.FLIPPY + "/sf/big.bin"), ("rm /" + D.FLIPPY + "/sf/resume.bin"), ("rmdir /" + D.FLIPPY + "/sf")])
check("rm + rmdir", rc == 0 and not os.path.exists(disk(D.FLIPPY, "sf")) and readf("sda", "moved.txt") is None, (rc, err))
# scp in SFTP mode, recursive
os.makedirs(os.path.join(LOCAL, "tree/sub"), exist_ok=True)
open(os.path.join(LOCAL, "tree/a.txt"), "wb").write(b"A")
open(os.path.join(LOCAL, "tree/sub/b.bin"), "wb").write(os.urandom(70000))
p = subprocess.run(["scp", "-s", "-r", "-P", PORT] + OPTS + [os.path.join(LOCAL, "tree"), ("gc@127.0.0.1:/" + D.SDCARD_SP2 + "/")], capture_output=True, timeout=120)
check("scp -s -r upload", p.returncode == 0 and readf("sd2", "tree/a.txt") == b"A" and readf("sd2", "tree/sub/b.bin") == open(os.path.join(LOCAL, "tree/sub/b.bin"), "rb").read(), p.stderr[-300:])
shutil.rmtree(disk("sd2", "tree"), ignore_errors=True)
# scp in the classic protocol (scp -O; OpenSSH before 9.0 does this by default): exec channel with scp -t / scp -f
def scp(*args):
    p = subprocess.run(["scp", "-O", "-P", PORT] + OPTS + list(args), capture_output=True, timeout=120)
    return p.returncode, p.stderr.decode(errors="replace")
rc, err = scp(os.path.join(LOCAL, "small.txt"), ("gc@127.0.0.1:/" + D.FLIPPY + "/classic.txt"))
check("scp -O upload a file", rc == 0 and readf(D.FLIPPY, "classic.txt") == small, (rc, err))
rc, err = scp(os.path.join(LOCAL, "small.txt"), ("gc@127.0.0.1:/" + D.SDCARD_A + "/"))
check("scp -O upload into a card folder", rc == 0 and readf("sda", "small.txt") == small, (rc, err))
open(os.path.join(LOCAL, "empty.txt"), "wb").close()
rc, err = scp(os.path.join(LOCAL, "empty.txt"), ("gc@127.0.0.1:/" + D.FLIPPY + "/empty.txt"))
check("scp -O upload an empty file", rc == 0 and readf(D.FLIPPY, "empty.txt") == b"", (rc, err))
rc, err = scp("-r", os.path.join(LOCAL, "tree"), ("gc@127.0.0.1:/" + D.SDCARD_SP2 + "/"))
check("scp -O -r upload a folder", rc == 0 and readf("sd2", "tree/a.txt") == b"A" and readf("sd2", "tree/sub/b.bin") == open(os.path.join(LOCAL, "tree/sub/b.bin"), "rb").read(), (rc, err))
back = os.path.join(LOCAL, "scp_back")
shutil.rmtree(back, ignore_errors=True)
os.makedirs(back)
rc, err = scp(("gc@127.0.0.1:/" + D.FLIPPY + "/classic.txt"), back + "/")
check("scp -O download a file", rc == 0 and open(os.path.join(back, "classic.txt"), "rb").read() == small, (rc, err))
rc, err = scp("-r", ("gc@127.0.0.1:/" + D.SDCARD_SP2 + "/tree"), back + "/")
check("scp -O -r download a folder", rc == 0 and open(os.path.join(back, "tree/sub/b.bin"), "rb").read() == open(os.path.join(LOCAL, "tree/sub/b.bin"), "rb").read(), (rc, err))
rc, err = scp(("gc@127.0.0.1:/" + D.FLIPPY + "/nothing-here.bin"), back + "/")
check("scp -O download of a missing file fails", rc != 0 and "no such file" in err, (rc, err))
rc, err = scp(os.path.join(LOCAL, "big.bin"), ("gc@127.0.0.1:/" + D.FLIPPY + "/big_classic.bin"))
check("scp -O upload of a 3 MB file", rc == 0 and readf(D.FLIPPY, "big_classic.bin") == open(os.path.join(LOCAL, "big.bin"), "rb").read(), (rc, err))
for f in ("classic.txt", "empty.txt", "big_classic.bin"): os.remove(disk(D.FLIPPY, f))
os.remove(disk("sda", "small.txt"))
shutil.rmtree(disk("sd2", "tree"), ignore_errors=True)
shutil.rmtree(back, ignore_errors=True)
# unicode and spaces
open(os.path.join(LOCAL, "セーブ data.txt"), "wb").write(b"jp")
rc, out, err = sftp([('put "セーブ data.txt" "/' + D.FLIPPY + '/セーブ data.txt"'), ("ls /" + D.FLIPPY)])
check("utf-8 name with space", readf(D.FLIPPY, "セーブ data.txt") == b"jp" and "セーブ data.txt" in out, (rc, out[-200:], err))
os.remove(disk(D.FLIPPY, "セーブ data.txt"))

# ---- scp (classic protocol) by hand: odd names, big files, and the go-ahead only after the file is open ----
import select, struct
def raw_ssh(cmd, subsystem=False):
    argv = ["ssh", "-p", PORT] + OPTS + (["-s"] if subsystem else []) + ["gc@127.0.0.1", cmd]
    return subprocess.Popen(argv, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
def rd(p, n, t=15):
    out = b""
    end = __import__("time").time() + t
    while len(out) < n and __import__("time").time() < end:
        if select.select([p.stdout], [], [], 0.5)[0]:
            d = os.read(p.stdout.fileno(), n - len(out))
            if not d: break
            out += d
    return out
def scp_reply(p):
    """one answer of the scp sink: (0, "") or (1, text)"""
    b = rd(p, 1)
    if b == b"\x00": return 0, ""
    if b == b"\x01":
        line = b""
        while not line.endswith(b"\n"):
            c = rd(p, 1)
            if not c: break
            line += c
        return 1, line.decode(errors="replace")
    return -1, repr(b)
def scp_send(p, cmd): p.stdin.write(cmd); p.stdin.flush()

for label, name in (("a backslash", b"..\\evil.txt"), ("a control character", b"bad\x01name.txt"), ("a slash", b"a/b.txt")):
    p = raw_ssh(("scp -t /" + D.FLIPPY + "/"))
    ok0 = scp_reply(p)
    scp_send(p, b"C0644 3 " + name + b"\n")
    code, text = scp_reply(p)
    check("scp: a name with %s is refused" % label, ok0[0] == 0 and code == 1 and "bad file name" in text, (ok0, code, text))
    p.kill()
check("scp: nothing escaped the folder", readf(D.FLIPPY, "evil.txt") is None and not os.path.exists(os.path.join(RUN, "flippyroot", "..\\evil.txt")))

p = raw_ssh(("scp -t /" + D.FLIPPY + "/"))
scp_reply(p)
scp_send(p, b"C0644 5000000000 huge.bin\n")
code, text = scp_reply(p)
check("scp: a file over 4 GB is refused with a clear error, nothing created", code == 1 and "4 GiB" in text and readf(D.FLIPPY, "huge.bin") is None, (code, text))
scp_send(p, b"C0644 3 after.txt\n")
code, text = scp_reply(p)
check("scp: the session goes on after that error", code == 0, (code, text))
scp_send(p, b"abc\x00")
code, text = scp_reply(p)
check("scp: and takes the next file", code == 0 and readf(D.FLIPPY, "after.txt") == b"abc", (code, text))
p.kill()

# the go-ahead (the 0 after the C line) comes only when the file could be opened: here the folder does not exist
p = raw_ssh(("scp -t /" + D.FLIPPY + "/nonexistent-folder/x.txt"))
first = scp_reply(p)
scp_send(p, b"C0644 3 x.txt\n")
code, text = scp_reply(p)
check("scp: a file that cannot be opened gets an error, not the go-ahead", first[0] == 0 and code == 1, (first, code, text))
p.kill()

# ---- SFTP by hand: 32-bit offsets, so a write beyond 4 GB is refused ----
def pkt(t, body): return struct.pack(">IB", len(body) + 1, t) + body
def sstr(b): return struct.pack(">I", len(b)) + b
def sread(p):
    h = rd(p, 4)
    if len(h) < 4: return None
    n = struct.unpack(">I", h)[0]
    d = rd(p, n)
    return d[0], d[1:]
p = raw_ssh("sftp", subsystem=True)
p.stdin.write(pkt(1, struct.pack(">I", 3))); p.stdin.flush()
sread(p)
p.stdin.write(pkt(3, struct.pack(">I", 1) + sstr(b"/flippy/big4g.bin") + struct.pack(">II", 0x1a, 0))); p.stdin.flush()
t, body = sread(p)
handle = body[8:8 + struct.unpack(">I", body[4:8])[0]] if t == 102 else b""
def swrite(i, off, data):
    p.stdin.write(pkt(6, struct.pack(">I", i) + sstr(handle) + struct.pack(">Q", off) + sstr(data))); p.stdin.flush()
    t, b = sread(p)
    return struct.unpack(">I", b[4:8])[0], b[12:].decode(errors="replace") if len(b) > 12 else ""
check("sftp: opened for writing", t == 102, (t, body))
code, msg = swrite(2, 0, b"ok")
check("sftp: a write at the start is fine", code == 0, (code, msg))
code, msg = swrite(3, 2 ** 32, b"x")
check("sftp: a write beyond 4 GB is refused with a clear error", code == 4 and "4 GiB" in msg, (code, msg))
code, msg = swrite(4, 2 ** 32 - 1, b"xy")
check("sftp: a write that ends beyond 4 GB is refused too", code == 4 and "4 GiB" in msg, (code, msg))
code, msg = swrite(5, 2 ** 64 - 2, b"abc")
check("sftp: an offset near 2^64 does not wrap around (off + len overflows)", code == 4 and "4 GiB" in msg, (code, msg))
code, msg = swrite(6, 2 ** 64 - 1, b"")
check("sftp: an empty write at the very end of the offset range is refused too", code == 4, (code, msg))
code, msg = swrite(7, 2, b"still ok")
check("sftp: and the connection still works", code == 0, (code, msg))
p.kill()
# ---- SFTP reads by hand: the read ahead must give the same bytes as plain reads, whatever order they come in ----
ra = os.urandom(5 * 32768 + 777)
open(disk(D.FLIPPY, "ra.bin"), "wb").write(ra)
p = raw_ssh("sftp", subsystem=True)
p.stdin.write(pkt(1, struct.pack(">I", 3))); p.stdin.flush()
sread(p)
rid = [10]
def sreq(t, body):
    rid[0] += 1
    p.stdin.write(pkt(t, struct.pack(">I", rid[0]) + body)); p.stdin.flush()
    return sread(p)
def sopen(name):
    t, b = sreq(3, sstr(name) + struct.pack(">II", 1, 0))
    return b[8:8 + struct.unpack(">I", b[4:8])[0]] if t == 102 else None
def sget(h, off, n):
    t, b = sreq(5, sstr(h) + struct.pack(">QI", off, n))
    if t == 103: return b[8:8 + struct.unpack(">I", b[4:8])[0]]
    return struct.unpack(">I", b[4:8])[0] if b else -1                    # a status code
h = sopen(b"/" + D.FLIPPY.encode() + b"/ra.bin")
check("sftp read ahead: opened", h is not None)
got = b""
while len(got) < len(ra):
    d = sget(h, len(got), 32768)
    if not isinstance(d, bytes): break
    got += d
check("sftp read ahead: a sequential read gives the same bytes", got == ra, (len(got), len(ra)))
check("sftp read ahead: a read at the end is EOF", sget(h, len(ra), 32768) == 1)
check("sftp read ahead: a read past the end is EOF", sget(h, len(ra) + 100000, 32768) == 1)
check("sftp read ahead: a random read afterwards is right", sget(h, 40000, 5000) == ra[40000:45000])
check("sftp read ahead: and the one after it, a different length than the prefetch", sget(h, 45000, 100) == ra[45000:45100])
check("sftp read ahead: and a jump back", sget(h, 0, 32768) == ra[:32768])
check("sftp read ahead: then the next block as prefetched", sget(h, 32768, 32768) == ra[32768:65536])
t, b = sreq(8, sstr(h))
check("sftp read ahead: an fstat with a read ahead running is answered", t == 105, (t,))
check("sftp read ahead: and the read after it is right", sget(h, 65536, 32768) == ra[65536:98304])
check("sftp read ahead: the last block is short, then EOF", sget(h, 4 * 32768, 32768) == ra[4 * 32768:5 * 32768] and sget(h, 5 * 32768, 32768) == ra[5 * 32768:] and sget(h, len(ra), 32768) == 1)
check("sftp read ahead: the same offset twice", sget(h, 100, 1000) == ra[100:1100] and sget(h, 100, 1000) == ra[100:1100])
sget(h, 0, 4096)                                                          # leaves a read ahead running
t, b = sreq(4, sstr(h))
check("sftp read ahead: a close with a read ahead running is fine", t == 101 and struct.unpack(">I", b[4:8])[0] == 0, (t, b[:8]))
check("sftp read ahead: the handle is gone after the close", sget(h, 0, 10) == 4)
h = sopen(b"/" + D.FLIPPY.encode() + b"/ra.bin")
check("sftp read ahead: a new handle reads the same", sget(h, 0, 32768) == ra[:32768])
p.kill()                                                                  # the client drops with a read ahead running
import time
time.sleep(1)
p = raw_ssh("sftp", subsystem=True)
p.stdin.write(pkt(1, struct.pack(">I", 3))); p.stdin.flush()
check("sftp read ahead: the server answers a new session after a dropped one", sread(p) is not None)
p.kill()
os.remove(disk(D.FLIPPY, "ra.bin"))
for n in ("big4g.bin", "after.txt"):
    if os.path.exists(disk(D.FLIPPY, n)): os.remove(disk(D.FLIPPY, n))
shutil.rmtree(LOCAL, ignore_errors=True)
print("\nsftp: %d passed, %d failed" % (passes, len(fails)))
for n in fails: print("  FAILED:", n)
sys.exit(1 if fails else 0)
