#!/usr/bin/env python3
"""Tests against gcremote running on a real GameCube. The cards hold real data.

Rules, enforced in code:
  * stage "read" only reads (LIST, SIZE, RETR).
  * stage "write" creates, changes and deletes things ONLY inside TEST_DIR, a folder
    this script creates itself. Every mutating call goes through guard(), which
    refuses any path outside TEST_DIR.

usage: hw_test.py <ip> read            look at the cards, read a small file, time a big read
       hw_test.py <ip> write [card]    write tests inside /<card>/gcremote-test (default card: flippy)
"""
import ftplib
import hashlib
import io
import os
import random
import sys
import time

IP = sys.argv[1] if len(sys.argv) > 1 else "127.0.0.1"
STAGE = sys.argv[2] if len(sys.argv) > 2 else ""
CARD = sys.argv[3] if len(sys.argv) > 3 else "flippy"
PORT = int(os.environ.get("FTP_PORT", "21"))      # 21 on the console; the host test build uses 2121
TEST_DIR = "/%s/gcremote-test" % CARD

passes, fails = 0, []


def ok(name, cond, detail=""):
    global passes
    if cond:
        passes += 1
        print("PASS", name)
    else:
        fails.append(name)
        print("FAIL", name, detail)
    return cond


def info(*a):
    print("INFO", *a)


def guard(path):
    """Refuse to touch anything outside the test folder."""
    if ".." in path.split("/") or not (path == TEST_DIR or path.startswith(TEST_DIR + "/")):
        raise SystemExit("REFUSING to modify %r: outside %s" % (path, TEST_DIR))
    return path


def connect():
    f = ftplib.FTP()
    f.connect(IP, PORT, timeout=90)
    f.login("test", "test")
    return f


def entries(f, path):
    """[(name, is_dir, size)] from the server's LIST output."""
    lines = []
    f.retrlines("LIST " + path, lines.append)
    out = []
    for l in lines:
        p = l.split(None, 8)
        if len(p) == 9:
            out.append((p[8], l.startswith("d"), int(p[4])))
    return out


def get(f, path, rest=None):
    b = io.BytesIO()
    f.retrbinary("RETR " + path, b.write, rest=rest)
    return b.getvalue()


def refused(name, fn):
    try:
        fn()
        ok(name, False, "expected a 5xx refusal, got success")
    except ftplib.error_perm:
        ok(name, True)
    except Exception as e:
        ok(name, False, repr(e))


# ---- mutating helpers: all guarded -------------------------------------------------

def up(f, path, data, rest=None, cmd="STOR"):
    return f.storbinary("%s %s" % (cmd, guard(path)), io.BytesIO(data), rest=rest)


def mk(f, path):
    return f.mkd(guard(path))


def rm(f, path):
    return f.delete(guard(path))


def rmd(f, path):
    return f.rmd(guard(path))


def mv(f, a, b):
    return f.rename(guard(a), guard(b))


def clean_tree(f, path):
    guard(path)
    for name, is_dir, _ in entries(f, path):
        child = guard(path + "/" + name)
        if is_dir:
            clean_tree(f, child)
            rmd(f, child)
        else:
            rm(f, child)


# ---- stages ------------------------------------------------------------------------

def stage_read():
    f = connect()
    info("greeting:", f.getwelcome())
    info("SYST:", f.sendcmd("SYST"))
    info("FEAT:", f.sendcmd("FEAT").replace("\n", " | "))
    ok("pwd is /", f.pwd() == "/")
    cards = [n for n, d, _ in entries(f, "/")]
    info("cards found:", cards)
    ok("at least one card", len(cards) > 0)
    for card in cards:
        t0 = time.time()
        root = entries(f, "/" + card)
        info("/%s: %d entries, listed in %.2f s" % (card, len(root), time.time() - t0))
        for name, is_dir, size in root[:40]:
            info("   %s %12d  %s" % ("d" if is_dir else "-", size, name))
        # one level down, to find files to read
        files = [("/%s/%s" % (card, n), s) for n, d, s in root if not d]
        for name, is_dir, _ in root:
            if is_dir and name != "System Volume Information":
                try:
                    sub = entries(f, "/%s/%s" % (card, name))
                except ftplib.all_errors as e:
                    info("   cannot list %s: %r" % (name, e))
                    continue
                info("   /%s/%s: %d entries" % (card, name, len(sub)))
                files += [("/%s/%s/%s" % (card, name, n), s) for n, d, s in sub if not d]
        small = sorted((s, p) for p, s in files if 0 < s <= 2 * 1024 * 1024)
        if small:
            size, path = small[0]
            data = get(f, path)
            ok("small file read: %s" % path, len(data) == size, "got %d, listed %d" % (len(data), size))
            ok("SIZE agrees", f.size(path) == size)
            info("   sha1 %s, starts with %r" % (hashlib.sha1(data).hexdigest(), data[:40]))
        big = sorted(((s, p) for p, s in files), reverse=True)
        if big and big[0][0] > 8 * 1024 * 1024:
            size, path = big[0]
            want = 4 * 1024 * 1024
            f.voidcmd("TYPE I")
            t0 = time.time()
            conn = f.transfercmd("RETR " + path)
            got = b""
            while len(got) < want:
                chunk = conn.recv(65536)
                if not chunk:
                    break
                got += chunk
            dt = time.time() - t0
            conn.close()
            try:
                f.voidresp()
            except ftplib.all_errors as e:
                info("   server after aborted read:", repr(e))
            ok("big file partial read: %s" % path, len(got) >= want, "got %d" % len(got))
            info("   read speed: %.0f KB/s (%d bytes in %.1f s)" % (len(got) / 1024 / dt, len(got), dt))
            if path.lower().endswith((".iso", ".gcm")):
                ok("GameCube disc magic at 0x1C", got[0x1C:0x20] == bytes.fromhex("c2339f3d"), got[0x1C:0x20].hex())
                info("   game id %r title %r" % (got[:6], got[0x20:0x60].split(b"\0")[0]))
            ok("server alive after aborted download", f.voidcmd("NOOP").startswith("200"))
    f.quit()


def stage_write():
    rnd = random.Random(99)
    f = connect()
    info("greeting:", f.getwelcome())
    parent = "/" + CARD
    before = sorted(n for n, _, _ in entries(f, parent))
    if "gcremote-test" in before:
        info("test folder left over from an earlier run: cleaning it")
        clean_tree(f, TEST_DIR)
        rmd(f, TEST_DIR)
        before.remove("gcremote-test")

    # the operation that failed in remote mode
    try:
        r = mk(f, TEST_DIR)
        ok("create folder", True)
        info("   reply:", r)
    except ftplib.all_errors as e:
        ok("create folder", False, repr(e))
        f.quit()
        return
    ok("folder shows in listing", "gcremote-test" in [n for n, _, _ in entries(f, parent)])
    ok("new folder is empty", entries(f, TEST_DIR) == [])

    blobs = {
        "empty.bin": b"",
        "tiny.txt": b"hello gamecube\n",
        "100k.bin": rnd.randbytes(100000),
        "1m.bin": rnd.randbytes(1024 * 1024),
    }
    for name, data in blobs.items():
        p = TEST_DIR + "/" + name
        try:
            t0 = time.time()
            up(f, p, data)
            ok("upload " + name, True)
            ok("size " + name, f.size(p) == len(data), str(f.size(p)))
            ok("download " + name, get(f, p) == data)
            info("   %s round trip %.1f s" % (name, time.time() - t0))
        except ftplib.all_errors as e:
            ok("transfer " + name, False, repr(e))
    listed = {n: s for n, d, s in entries(f, TEST_DIR)}
    ok("listing matches uploads", listed == {n: len(d) for n, d in blobs.items()}, str(listed))

    p = TEST_DIR + "/100k.bin"
    up(f, p, b"short")
    ok("overwrite truncates", get(f, p) == b"short")
    up(f, p, b" and more", cmd="APPE")
    ok("append", get(f, p) == b"short and more")
    p = TEST_DIR + "/resume.bin"
    up(f, p, blobs["1m.bin"][:300000])
    up(f, p, blobs["1m.bin"][300000:], rest=300000)
    ok("upload resume", get(f, p) == blobs["1m.bin"])
    ok("download resume", get(f, p, rest=700000) == blobs["1m.bin"][700000:])

    sub = TEST_DIR + "/New folder"
    mk(f, sub)
    mv(f, TEST_DIR + "/tiny.txt", sub + "/moved.txt")
    ok("rename into subfolder", get(f, sub + "/moved.txt") == blobs["tiny.txt"])
    mv(f, sub, TEST_DIR + "/Renamed folder")
    ok("rename folder", [n for n, _, _ in entries(f, TEST_DIR + "/Renamed folder")] == ["moved.txt"])
    sub = TEST_DIR + "/Renamed folder"

    refused("create existing folder", lambda: mk(f, sub))
    refused("remove non-empty folder", lambda: rmd(f, sub))
    refused("download missing file", lambda: get(f, TEST_DIR + "/nope.bin"))
    refused("rename onto existing file", lambda: mv(f, TEST_DIR + "/resume.bin", TEST_DIR + "/1m.bin"))
    refused("upload onto a folder name", lambda: up(f, sub, b"x"))
    ok("folder survived", [n for n, _, _ in entries(f, sub)] == ["moved.txt"])

    for label, name in (("utf-8 name", "ゲーム セーブ.txt"), ("120-char name", "L" * 116 + ".bin")):
        try:
            up(f, TEST_DIR + "/" + name, b"name test")
            good = name in [n for n, _, _ in entries(f, TEST_DIR)] and get(f, TEST_DIR + "/" + name) == b"name test"
            info("%s: %s" % (label, "works" if good else "stored but listed differently: %r" % [n for n, _, _ in entries(f, TEST_DIR)]))
        except ftplib.all_errors as e:
            info("%s: refused (%r)" % (label, e))

    big = rnd.randbytes(8 * 1024 * 1024)
    p = TEST_DIR + "/8m.bin"
    try:
        t0 = time.time()
        up(f, p, big)
        t1 = time.time()
        back = get(f, p)
        t2 = time.time()
        ok("8 MB round trip intact", hashlib.sha1(back).digest() == hashlib.sha1(big).digest())
        info("   write speed %.0f KB/s, read speed %.0f KB/s" % (len(big) / 1024 / (t1 - t0), len(big) / 1024 / (t2 - t1)))
    except ftplib.all_errors as e:
        ok("8 MB round trip", False, repr(e))

    clean_tree(f, TEST_DIR)
    rmd(f, TEST_DIR)
    after = sorted(n for n, _, _ in entries(f, parent))
    ok("test folder removed, card root as before", after == before, "before %r after %r" % (before, after))
    f.quit()


if __name__ == "__main__":
    if STAGE == "read":
        stage_read()
    elif STAGE == "write":
        stage_write()
    else:
        raise SystemExit(__doc__)
    print("\n%d passed, %d failed" % (passes, len(fails)))
    for n in fails:
        print("  FAILED:", n)
    sys.exit(1 if fails else 0)
