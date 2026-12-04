#!/usr/bin/env python3
"""SFTP tests with OpenSSH's sftp and scp against the host build. usage: test_sftp.py <run dir>"""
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
    return os.path.join(RUN, {"flippy": "flippyroot", "sda": "sda:", "sd2": "sd2:"}[dev], rel)
def readf(dev, rel):
    try: return open(disk(dev, rel), "rb").read()
    except OSError: return None

big = os.urandom(3 * 1024 * 1024 + 12345)
small = b"hello over sftp\n"
open(os.path.join(LOCAL, "big.bin"), "wb").write(big)
open(os.path.join(LOCAL, "small.txt"), "wb").write(small)

rc, out, err = sftp(["pwd", "ls"])
check("connect, pwd, ls of /", rc == 0 and "Remote working directory: /" in out and "flippy" in out and "sd-slot-a" in out, (rc, out, err))
rc, out, err = sftp(["mkdir /flippy/sf", "cd /flippy/sf", "put big.bin", "put small.txt", "ls -l"])
check("mkdir + put", rc == 0 and readf("flippy", "sf/big.bin") == big and readf("flippy", "sf/small.txt") == small, (rc, out[-300:], err[-300:]))
check("ls -l shows sizes", str(len(big)) in out and "small.txt" in out, out[-400:])
os.remove(os.path.join(LOCAL, "big.bin"))
rc, out, err = sftp(["get /flippy/sf/big.bin", "get /flippy/sf/small.txt got.txt"])
check("get", rc == 0 and open(os.path.join(LOCAL, "big.bin"), "rb").read() == big and open(os.path.join(LOCAL, "got.txt"), "rb").read() == small, (rc, err[-300:]))
# overwrite with smaller content truncates
open(os.path.join(LOCAL, "big.bin"), "wb").write(b"short now")
rc, out, err = sftp(["put big.bin /flippy/sf/big.bin"])
check("put over an existing file replaces it", readf("flippy", "sf/big.bin") == b"short now", (readf("flippy", "sf/big.bin") or b"")[:40])
# resume a partial upload
part = os.urandom(500000)
open(disk("flippy", "sf/resume.bin"), "wb").write(part[:200000])
open(os.path.join(LOCAL, "resume.bin"), "wb").write(part)
rc, out, err = sftp(["reput resume.bin /flippy/sf/resume.bin"])
check("reput (resume upload)", rc == 0 and readf("flippy", "sf/resume.bin") == part, (rc, err[-300:]))
# rename, across cards, never overwrites
rc, out, err = sftp(["rename /flippy/sf/small.txt /flippy/sf/renamed.txt"])
check("rename", rc == 0 and readf("flippy", "sf/renamed.txt") == small and readf("flippy", "sf/small.txt") is None, (rc, err))
rc, out, err = sftp(["rename /flippy/sf/renamed.txt /sd-slot-a/moved.txt"])
check("rename across cards moves", rc == 0 and readf("sda", "moved.txt") == small, (rc, err))
open(disk("flippy", "sf/keep.txt"), "wb").write(b"keep me")
rc, out, err = sftp(["rename /sd-slot-a/moved.txt /flippy/sf/keep.txt"])
check("rename onto an existing file fails", rc != 0 and readf("flippy", "sf/keep.txt") == b"keep me" and readf("sda", "moved.txt") == small, (rc, err))
# remove, rmdir rules
rc, out, err = sftp(["rmdir /flippy/sf"])
check("rmdir of a full folder fails", rc != 0 and os.path.isdir(disk("flippy", "sf")), (rc, err))
rc, out, err = sftp(["rm /flippy/sf"])
check("rm of a folder fails", rc != 0 and os.path.isdir(disk("flippy", "sf")), (rc, err))
rc, out, err = sftp(["rm /flippy"])
check("a card cannot be removed", rc != 0 and os.path.isdir(disk("flippy", "")), (rc, err))
rc, out, err = sftp(["get /flippy/nope.bin"])
check("get of a missing file fails", rc != 0 and "not found" in err.lower(), (rc, err))
rc, out, err = sftp(["put small.txt /flippy/sf"])
check("put onto a folder name keeps the folder", os.path.isdir(disk("flippy", "sf")), (rc, err))
os.remove(disk("flippy", "sf/small.txt")) if os.path.exists(disk("flippy", "sf/small.txt")) else None
rc, out, err = sftp(["rm /sd-slot-a/moved.txt", "rm /flippy/sf/keep.txt", "rm /flippy/sf/big.bin", "rm /flippy/sf/resume.bin", "rmdir /flippy/sf"])
check("rm + rmdir", rc == 0 and not os.path.exists(disk("flippy", "sf")) and readf("sda", "moved.txt") is None, (rc, err))
# scp in SFTP mode, recursive
os.makedirs(os.path.join(LOCAL, "tree/sub"), exist_ok=True)
open(os.path.join(LOCAL, "tree/a.txt"), "wb").write(b"A")
open(os.path.join(LOCAL, "tree/sub/b.bin"), "wb").write(os.urandom(70000))
p = subprocess.run(["scp", "-s", "-r", "-P", PORT] + OPTS + [os.path.join(LOCAL, "tree"), "gc@127.0.0.1:/sd2sp2/"], capture_output=True, timeout=120)
check("scp -s -r upload", p.returncode == 0 and readf("sd2", "tree/a.txt") == b"A" and readf("sd2", "tree/sub/b.bin") == open(os.path.join(LOCAL, "tree/sub/b.bin"), "rb").read(), p.stderr[-300:])
shutil.rmtree(disk("sd2", "tree"), ignore_errors=True)
# scp in the classic protocol (scp -O; OpenSSH before 9.0 does this by default): exec channel with scp -t / scp -f
def scp(*args):
    p = subprocess.run(["scp", "-O", "-P", PORT] + OPTS + list(args), capture_output=True, timeout=120)
    return p.returncode, p.stderr.decode(errors="replace")
rc, err = scp(os.path.join(LOCAL, "small.txt"), "gc@127.0.0.1:/flippy/classic.txt")
check("scp -O upload a file", rc == 0 and readf("flippy", "classic.txt") == small, (rc, err))
rc, err = scp(os.path.join(LOCAL, "small.txt"), "gc@127.0.0.1:/sd-slot-a/")
check("scp -O upload into a card folder", rc == 0 and readf("sda", "small.txt") == small, (rc, err))
open(os.path.join(LOCAL, "empty.txt"), "wb").close()
rc, err = scp(os.path.join(LOCAL, "empty.txt"), "gc@127.0.0.1:/flippy/empty.txt")
check("scp -O upload an empty file", rc == 0 and readf("flippy", "empty.txt") == b"", (rc, err))
rc, err = scp("-r", os.path.join(LOCAL, "tree"), "gc@127.0.0.1:/sd2sp2/")
check("scp -O -r upload a folder", rc == 0 and readf("sd2", "tree/a.txt") == b"A" and readf("sd2", "tree/sub/b.bin") == open(os.path.join(LOCAL, "tree/sub/b.bin"), "rb").read(), (rc, err))
back = os.path.join(LOCAL, "scp_back")
shutil.rmtree(back, ignore_errors=True)
os.makedirs(back)
rc, err = scp("gc@127.0.0.1:/flippy/classic.txt", back + "/")
check("scp -O download a file", rc == 0 and open(os.path.join(back, "classic.txt"), "rb").read() == small, (rc, err))
rc, err = scp("-r", "gc@127.0.0.1:/sd2sp2/tree", back + "/")
check("scp -O -r download a folder", rc == 0 and open(os.path.join(back, "tree/sub/b.bin"), "rb").read() == open(os.path.join(LOCAL, "tree/sub/b.bin"), "rb").read(), (rc, err))
rc, err = scp("gc@127.0.0.1:/flippy/nothing-here.bin", back + "/")
check("scp -O download of a missing file fails", rc != 0 and "no such file" in err, (rc, err))
rc, err = scp(os.path.join(LOCAL, "big.bin"), "gc@127.0.0.1:/flippy/big_classic.bin")
check("scp -O upload of a 3 MB file", rc == 0 and readf("flippy", "big_classic.bin") == open(os.path.join(LOCAL, "big.bin"), "rb").read(), (rc, err))
for f in ("classic.txt", "empty.txt", "big_classic.bin"): os.remove(disk("flippy", f))
os.remove(disk("sda", "small.txt"))
shutil.rmtree(disk("sd2", "tree"), ignore_errors=True)
shutil.rmtree(back, ignore_errors=True)
# unicode and spaces
open(os.path.join(LOCAL, "セーブ data.txt"), "wb").write(b"jp")
rc, out, err = sftp(['put "セーブ data.txt" "/flippy/セーブ data.txt"', "ls /flippy"])
check("utf-8 name with space", readf("flippy", "セーブ data.txt") == b"jp" and "セーブ data.txt" in out, (rc, out[-200:], err))
os.remove(disk("flippy", "セーブ data.txt"))
shutil.rmtree(LOCAL, ignore_errors=True)
print("\nsftp: %d passed, %d failed" % (passes, len(fails)))
for n in fails: print("  FAILED:", n)
sys.exit(1 if fails else 0)
