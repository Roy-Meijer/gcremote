#!/usr/bin/env python3
"""Protocol tests for gcremote, run against the Linux host build.

usage: test_ftp.py <run dir>     (run dir holds flippyroot/, "sda:/", "sd2:/")

Checks every result twice where it matters: through FTP and on disk.
Hardware-only parts (network adapter, real FlippyDrive firmware, SD drivers)
are NOT covered here.
"""
import devnames as D
import logfmt as L
import ftplib, io, os, random, re, shutil, socket, subprocess, sys, threading, time

HOST = "127.0.0.1"
PORT = int(os.environ.get("FTP_PORT", "2121"))
RUN = sys.argv[1]
HOSTDIR = {D.FLIPPY: "flippyroot", "sda": "sda:", "sd2": "sd2:", "sdb": "sdb:",
           D.SDCARD_A: "sda:", D.SDCARD_SP2: "sd2:", D.SDCARD_B: "sdb:"}

passes, fails = 0, []


def check(name, cond, detail=""):
    global passes
    if cond:
        passes += 1
    else:
        fails.append(name)
        print("FAIL", name, detail)


def connect():
    f = ftplib.FTP()
    f.connect(HOST, PORT, timeout=40)
    f.login("user", "whatever")
    return f


def refused(name, fn):
    """fn must be answered with a 5xx reply (and nothing else)."""
    try:
        fn()
        check(name, False, "expected 5xx, got success")
    except ftplib.error_perm:
        check(name, True)
    except Exception as e:
        check(name, False, repr(e))


def put(f, path, data, rest=None):
    return f.storbinary("STOR " + path, io.BytesIO(data), rest=rest)


def get(f, path, rest=None):
    b = io.BytesIO()
    f.retrbinary("RETR " + path, b.write, rest=rest)
    return b.getvalue()


def listing(f, arg=None):
    lines = []
    f.retrlines("LIST" if arg is None else "LIST " + arg, lines.append)
    return lines


def names(lines):
    return sorted(l.split(None, 8)[8] for l in lines)


def disk(dev, rel=""):
    return os.path.join(RUN, HOSTDIR[dev], rel)


def disk_bytes(dev, rel):
    try:
        with open(disk(dev, rel), "rb") as fh:
            return fh.read()
    except OSError:
        return None


rnd = random.Random(1234)
DATA = {
    "empty.bin": b"",
    "one.bin": b"Z",
    "small.txt": b"hello world\n",
    "exact64k.bin": rnd.randbytes(65536),
    "exact128k.bin": rnd.randbytes(131072),
    "odd.bin": rnd.randbytes(200003),
}


def test_root(f):
    check("root pwd", f.pwd() == "/")
    ls = listing(f, "/")
    check("root lists mounted cards only", names(ls) == [D.FLIPPY, D.SDCARD_A, D.SDCARD_SP2], str(ls))
    check("root entries are folders", all(l.startswith("d") for l in ls), str(ls))
    check("root nlst", sorted(f.nlst("/")) == [D.FLIPPY, D.SDCARD_A, D.SDCARD_SP2])
    refused("mkdir in root", lambda: f.mkd("/newcard"))
    refused("upload into root", lambda: put(f, "/file.txt", b"x"))
    refused("delete a card", lambda: f.delete(("/" + D.FLIPPY)))
    refused("rmdir a card", lambda: f.rmd(("/" + D.SDCARD_A)))
    refused("rename a card", lambda: f.rename(("/" + D.FLIPPY), "/flippy2"))
    refused("cwd unmounted card", lambda: f.cwd(("/" + D.SDCARD_B)))
    refused("cwd unknown", lambda: f.cwd("/nope"))
    for old in ("sda", "sdb", "sd2", "mca", "mcb", "gcl", "mmca", "mmcb", "mmc2", "dvd", "gba", "sd-slot-a", "sd-slot-b", "sd2sp2", "gb-player"):
        refused("old name /%s is not accepted (no aliases)" % old, lambda: f.cwd("/" + old))
    refused("old name sd-slot-a in a copy", lambda: f.rename(("/" + D.FLIPPY + "/mv/a.bin"), "/sd-slot-a/a.bin"))
    refused("SITE FORMAT with an old name", lambda: f.sendcmd("SITE FORMAT sd-slot-a sd-slot-a"))
    try: f.sendcmd("SITE FORMAT " + D.MEMCARD_A + " x"); msg = ""
    except ftplib.error_perm as e: msg = str(e)
    check("SITE FORMAT names the cards that can be formatted", ("(" + D.FORMAT_LIST + ")") in msg, msg)
    refused("retr a card", lambda: get(f, ("/" + D.FLIPPY)))
    refused("list unknown", lambda: listing(f, "/nope"))
    refused("size of a folder", lambda: f.sendcmd(("SIZE /" + D.FLIPPY)))
    check("cwd .. at root stays", f.cwd("..").startswith("250") and f.pwd() == "/")


def test_device(f, dev):
    t = "/%s/t1" % dev
    p = lambda name: "%s: %s" % (dev, name)

    check(p("mkdir"), "t1" in f.mkd(t))
    check(p("mkdir on disk"), os.path.isdir(disk(dev, "t1")))
    refused(p("mkdir existing"), lambda: f.mkd(t))
    refused(p("mkdir missing parent"), lambda: f.mkd("/%s/x/y/z" % dev))
    f.mkd(t + "/New folder")
    check(p("mkdir with space"), os.path.isdir(disk(dev, "t1/New folder")))

    for name, data in DATA.items():
        put(f, t + "/" + name, data)
        check(p("upload %s on disk" % name), disk_bytes(dev, "t1/" + name) == data)
        check(p("size %s" % name), f.size(t + "/" + name) == len(data))
        check(p("download %s" % name), get(f, t + "/" + name) == data)

    ls = listing(f, t)
    check(p("list names"), names(ls) == sorted(list(DATA) + ["New folder"]), str(ls))
    sizes = {l.split(None, 8)[8]: int(l.split()[4]) for l in ls if not l.startswith("d")}
    check(p("list sizes"), sizes == {n: len(d) for n, d in DATA.items()}, str(sizes))
    check(p("list marks folder"), any(l.startswith("d") and l.endswith("New folder") for l in ls))
    check(p("list -la"), names(listing(f, "-la " + t)) == names(ls))
    check(p("list trailing slash"), names(listing(f, t + "/")) == names(ls))
    check(p("nlst"), sorted(f.nlst(t)) == names(ls))

    # overwrite with shorter content must truncate
    put(f, t + "/odd.bin", b"short")
    check(p("overwrite truncates"), disk_bytes(dev, "t1/odd.bin") == b"short")
    put(f, t + "/odd.bin", DATA["odd.bin"])
    check(p("overwrite back"), disk_bytes(dev, "t1/odd.bin") == DATA["odd.bin"])

    # resume
    check(p("download resume"), get(f, t + "/odd.bin", rest=70000) == DATA["odd.bin"][70000:])
    put(f, t + "/resume.bin", DATA["odd.bin"][:100000])
    put(f, t + "/resume.bin", DATA["odd.bin"][100000:], rest=100000)
    check(p("upload resume"), disk_bytes(dev, "t1/resume.bin") == DATA["odd.bin"])
    f.delete(t + "/resume.bin")
    f.storbinary("APPE " + t + "/appe.bin", io.BytesIO(b"first,"))
    f.storbinary("APPE " + t + "/appe.bin", io.BytesIO(b"second"))
    check(p("append"), disk_bytes(dev, "t1/appe.bin") == b"first,second")
    f.delete(t + "/appe.bin")

    # working directory and relative paths
    f.cwd(t)
    check(p("cwd/pwd"), f.pwd() == t)
    put(f, "rel.bin", b"relative")
    check(p("relative upload"), disk_bytes(dev, "t1/rel.bin") == b"relative")
    check(p("relative download"), get(f, "rel.bin") == b"relative")
    check(p("list cwd"), "rel.bin" in names(listing(f)))
    f.cwd("New folder")
    check(p("cwd with space"), f.pwd() == t + "/New folder")
    f.sendcmd("CDUP")
    check(p("cdup"), f.pwd() == t)
    f.cwd("../..")
    check(p("cwd ../.."), f.pwd() == "/")
    check(p("dot paths"), get(f, "/%s//t1/./small.txt" % dev) == DATA["small.txt"])
    check(p("dotdot paths"), get(f, "/%s/t1/../t1/small.txt" % dev) == DATA["small.txt"])
    f.delete(t + "/rel.bin")

    # rename inside one card
    f.rename(t + "/small.txt", t + "/renamed.txt")
    check(p("rename file"), not os.path.exists(disk(dev, "t1/small.txt"))
          and disk_bytes(dev, "t1/renamed.txt") == DATA["small.txt"])
    f.rename(t + "/New folder", t + "/Old folder")
    check(p("rename folder"), os.path.isdir(disk(dev, "t1/Old folder")))
    f.rename(t + "/Old folder", t + "/New folder")
    f.rename(t + "/renamed.txt", t + "/small.txt")
    refused(p("rename missing"), lambda: f.rename(t + "/nope.bin", t + "/x.bin"))
    refused(p("rename onto existing file"), lambda: f.rename(t + "/small.txt", t + "/one.bin"))
    check(p("rename target untouched"), disk_bytes(dev, "t1/one.bin") == b"Z"
          and disk_bytes(dev, "t1/small.txt") == DATA["small.txt"])
    refused(p("rename folder into itself"), lambda: f.rename(t + "/New folder", t + "/New folder/inside"))
    refused(p("rename folder into itself, other case"), lambda: f.rename(t + "/New folder", t + "/NEW FOLDER/inside"))
    check(p("folder still there"), os.path.isdir(disk(dev, "t1/New folder")))

    # must not destroy things
    f.mkd(t + "/keepme")
    refused(p("upload onto a folder name"), lambda: put(f, t + "/keepme", b"oops"))
    check(p("folder survives upload onto it"), os.path.isdir(disk(dev, "t1/keepme")))
    refused(p("retr missing"), lambda: get(f, t + "/nope.bin"))
    refused(p("retr folder"), lambda: get(f, t + "/keepme"))
    refused(p("dele missing"), lambda: f.delete(t + "/nope.bin"))
    refused(p("rmdir non-empty"), lambda: f.rmd(t))
    check(p("non-empty folder intact"), disk_bytes(dev, "t1/one.bin") == b"Z")
    f.rmd(t + "/keepme")
    check(p("rmdir empty"), not os.path.exists(disk(dev, "t1/keepme")))
    f.delete(t + "/one.bin")
    check(p("delete file"), not os.path.exists(disk(dev, "t1/one.bin")))

    # names
    long_ok = "L" * 200 + ".bin"
    put(f, "/%s/%s" % (dev, long_ok), b"long")
    check(p("200-char name"), disk_bytes(dev, long_ok) == b"long")
    check(p("200-char name listed"), long_ok in names(listing(f, "/" + dev)))
    f.delete("/%s/%s" % (dev, long_ok))
    too_long = "/%s/%s" % (dev, "X" * 300)
    refused(p("over-long path upload"), lambda: put(f, too_long, b"x"))
    refused(p("over-long path mkdir"), lambda: f.mkd(too_long))
    refused(p("over-long path cwd"), lambda: f.cwd(too_long))
    refused(p("over-long path retr"), lambda: get(f, too_long))
    uni = "ゲーム セーブ.txt"
    put(f, "/%s/%s" % (dev, uni), b"unicode")
    check(p("utf-8 name"), disk_bytes(dev, uni) == b"unicode" and uni in names(listing(f, "/" + dev)))
    f.delete("/%s/%s" % (dev, uni))
    check(p("still alive"), f.voidcmd("NOOP").startswith("200"))


def make_tree(f, base):
    """Build a folder tree through FTP; returns {relative path: bytes} and the empty folders."""
    files = {
        "f1.txt": b"file one",
        "f2.bin": rnd.randbytes(131077),
        "sub/f3.bin": rnd.randbytes(70001),
        "sub/deep/f4.txt": b"deep file",
        "sub/deep/zero.bin": b"",
    }
    for d in ("", "/sub", "/sub/deep", "/emptydir"):
        f.mkd(base + d)
    for rel, data in files.items():
        put(f, base + "/" + rel, data)
    return files


def test_moves(f):
    # single file across cards
    f.mkd(("/" + D.FLIPPY + "/mv"))
    put(f, ("/" + D.FLIPPY + "/mv/a.bin"), DATA["odd.bin"])
    f.rename(("/" + D.FLIPPY + "/mv/a.bin"), ("/" + D.SDCARD_A + "/a_moved.bin"))
    check("move file flippy->sda content", disk_bytes("sda", "a_moved.bin") == DATA["odd.bin"])
    check("move file flippy->sda source gone", not os.path.exists(disk(D.FLIPPY, "mv/a.bin")))
    f.rename(("/" + D.SDCARD_A + "/a_moved.bin"), ("/" + D.SDCARD_SP2 + "/a_again.bin"))
    check("move file sda->sd2", disk_bytes("sd2", "a_again.bin") == DATA["odd.bin"]
          and not os.path.exists(disk("sda", "a_moved.bin")))
    f.rename(("/" + D.SDCARD_SP2 + "/a_again.bin"), ("/" + D.FLIPPY + "/mv/a.bin"))
    check(("move file sd2->" + D.FLIPPY), disk_bytes(D.FLIPPY, "mv/a.bin") == DATA["odd.bin"])

    # must not overwrite an existing target
    put(f, ("/" + D.SDCARD_A + "/exists.bin"), b"precious")
    refused("move onto existing file", lambda: f.rename(("/" + D.FLIPPY + "/mv/a.bin"), ("/" + D.SDCARD_A + "/exists.bin")))
    check("existing target untouched", disk_bytes("sda", "exists.bin") == b"precious")
    check("source kept after refused move", disk_bytes(D.FLIPPY, "mv/a.bin") == DATA["odd.bin"])
    refused("move into missing folder", lambda: f.rename(("/" + D.FLIPPY + "/mv/a.bin"), ("/" + D.SDCARD_A + "/no/such/a.bin")))
    check("source kept after failed move", disk_bytes(D.FLIPPY, "mv/a.bin") == DATA["odd.bin"])
    refused("move a whole card", lambda: f.rename(("/" + D.FLIPPY), ("/" + D.SDCARD_A + "/flippycopy")))
    refused("move missing source", lambda: f.rename(("/" + D.FLIPPY + "/mv/nope"), ("/" + D.SDCARD_A + "/nope")))
    check("no leftovers from failed moves", not os.path.exists(disk("sda", "nope"))
          and not os.path.exists(disk("sda", "no")))
    f.delete(("/" + D.SDCARD_A + "/exists.bin"))

    # folder trees, both directions
    for src, dst in ((D.SDCARD_A, D.FLIPPY), (D.FLIPPY, D.SDCARD_SP2), (D.SDCARD_SP2, D.SDCARD_A)):
        files = make_tree(f, "/%s/tree" % src)
        f.rename("/%s/tree" % src, "/%s/tree_moved" % dst)
        ok = all(os.path.isfile(disk(dst, "tree_moved/" + rel)) and disk_bytes(dst, "tree_moved/" + rel) == data
                 for rel, data in files.items())
        check("move tree %s->%s content" % (src, dst), ok)
        check("move tree %s->%s empty folder" % (src, dst), os.path.isdir(disk(dst, "tree_moved/emptydir")))
        check("move tree %s->%s source gone" % (src, dst), not os.path.exists(disk(src, "tree")))
        shutil.rmtree(disk(dst, "tree_moved"))
    check("alive after moves", f.voidcmd("NOOP").startswith("200"))


def raw_session():
    s = socket.create_connection((HOST, PORT), timeout=40)
    fh = s.makefile("rwb", buffering=0)

    def cmd(line=None):
        if line is not None:
            fh.write(line.encode() + b"\r\n")
        resp = fh.readline().decode(errors="replace")
        while resp[3:4] == "-":                      # multi-line reply
            nxt = fh.readline().decode(errors="replace")
            if nxt[:3] == resp[:3] and nxt[3:4] == " ":
                resp = nxt
        return resp

    def close():
        fh.close()
        s.close()

    cmd()
    cmd("USER a")
    cmd("PASS b")
    return s, cmd, close


def pasv_port(resp):
    nums = resp[resp.index("(") + 1:resp.index(")")].split(",")
    return int(nums[4]) * 256 + int(nums[5])


def test_robustness():
    # unknown / unsupported commands
    s, cmd, close = raw_session()
    check("unknown command", cmd("XYZZY").startswith("502"))
    check("active mode refused", cmd("PORT 127,0,0,1,10,10").startswith("502"))
    check("mdtm not implemented", cmd(("MDTM /" + D.FLIPPY + "/t1/small.txt")).startswith("5"))
    check("feat", cmd("FEAT").startswith("211"))
    check("syst", cmd("SYST").startswith("215"))
    check("type", cmd("TYPE I").startswith("200"))
    check("lowercase command", cmd("noop").startswith("200"))
    check("epsv reply format", "(|||" in cmd("EPSV"))
    check("list without data connection ends", cmd("STAT").startswith("5"))
    # over-long command line must not crash the server
    s.sendall(b"CWD " + b"A" * 5000 + b"\r\n")
    time.sleep(0.3)
    s.settimeout(5)
    try:
        s.recv(65536)
    except socket.timeout:
        pass
    s.settimeout(40)
    check("alive after 5000-char line", cmd("NOOP")[:1] in "25")
    check("quit", cmd("QUIT").startswith("221"))
    close()

    # client vanishes in the middle of an upload
    s, cmd, close = raw_session()
    port = pasv_port(cmd("PASV"))
    check("stor 150", cmd(("STOR /" + D.FLIPPY + "/t1/abandoned.bin")).startswith("150"))
    d = socket.create_connection((HOST, port), timeout=10)
    d.sendall(b"x" * 100000)
    d.close()
    close()
    f = connect()
    check("server alive after abandoned upload", f.voidcmd("NOOP").startswith("200"))
    t0 = time.time()                          # the file gets its name when the server has taken the end of the upload
    while not os.path.exists(disk(D.FLIPPY, "t1/abandoned.bin")) and time.time() - t0 < 10: time.sleep(0.1)
    f.delete(("/" + D.FLIPPY + "/t1/abandoned.bin"))
    f.quit()                                  # one client at a time

    # client vanishes in the middle of a download
    s, cmd, close = raw_session()
    port = pasv_port(cmd("PASV"))
    cmd(("RETR /" + D.SDCARD_A + "/t1/odd.bin"))
    d = socket.create_connection((HOST, port), timeout=10)
    d.recv(1000)
    d.close()
    close()
    f = connect()
    check("server alive after abandoned download", f.voidcmd("NOOP").startswith("200"))
    f.quit()

    # a client that drops its own transfer (the data connection is reset in the middle of a download and of an upload) is NOT an error and NOT a warning: the log says
    # "transfer cancelled by the client" as a plain client line (tv_line_level: a client line without a level is plain), and "transfer aborted" (an error) is not used for it
    import struct
    f = connect()
    big = ("/" + D.SDCARD_A + "/t1/cancelme.bin")
    put(f, big, bytes(range(256)) * 16384)                                  # 4 MB
    f.quit()
    log0 = open(os.path.join(RUN, "server.log"), "rb").read()
    s, cmd, close = raw_session()
    port = pasv_port(cmd("PASV"))
    check("cancel: retr 150", cmd("RETR " + big).startswith("150"))
    d = socket.create_connection((HOST, port), timeout=10)
    d.recv(1000)
    d.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("ii", 1, 0))   # close sends a reset, as a client that gives up
    d.close()
    close()
    s, cmd, close = raw_session()
    port = pasv_port(cmd("PASV"))
    check("cancel: stor 150", cmd("STOR " + big + ".up").startswith("150"))
    d = socket.create_connection((HOST, port), timeout=10)
    d.sendall(b"x" * 300000)
    d.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("ii", 1, 0))
    d.close()
    close()
    time.sleep(1.0)
    f = connect()
    check("cancel: server alive", f.voidcmd("NOOP").startswith("200"))
    for n in (big, big + ".up"):
        try: f.delete(n)
        except ftplib.Error: pass
    f.quit()
    new = open(os.path.join(RUN, "server.log"), "rb").read()[len(log0):].decode(errors="replace")
    check("cancel: the log says 'cancelled by the client'", "FTP: " + L.LV_DOWNLOAD in new and " cancelled by the client after " in new, new[-400:])
    check("cancel: not logged as an aborted transfer (an error)", "transfer aborted" not in new, new[-400:])

    # PASV, then the client never opens the data connection: 15 s timeout, then recovery
    s, cmd, close = raw_session()
    cmd("PASV")
    t0 = time.time()
    check("list announces", cmd(("LIST /" + D.FLIPPY)).startswith("150"))
    r = cmd()
    check("data connection timeout gives 425", r.startswith("425"), r)
    check("timeout took about 15 s", 13 < time.time() - t0 < 20, str(time.time() - t0))
    check("alive after data timeout", cmd("NOOP").startswith("200"))
    cmd("QUIT")
    close()


def first_line(timeout=5):
    """Connect and return the first line the server sends."""
    s = socket.create_connection((HOST, PORT), timeout=10)
    s.settimeout(timeout)
    try:
        return s.recv(200)
    except socket.timeout:
        return b""
    finally:
        s.close()


def test_sessions():
    fs = [connect() for _ in range(3)]
    check("three clients served at once", all(f.voidcmd("NOOP").startswith("200") for f in fs))
    r = fs[0].sendcmd("SITE INFO")
    check("site info", "gcremote" in r and "sessions 3 of 3" in r and ("devices " + D.FLIPPY + " " + D.SDCARD_A + " " + D.SDCARD_SP2) in r, r)
    check("fourth client is told the server is full", first_line().startswith(b"421"))
    fs[2].quit()
    time.sleep(0.3)
    fs[2] = connect()
    check("slot reused after a client leaves", fs[2].voidcmd("NOOP").startswith("200"))

    # all three idle for longer than IDLE_KICK_MS (1.5 s in the test build):
    # the next newcomer is refused once, the longest-idle session is closed, the retry gets in
    time.sleep(2.0)
    check("full again: newcomer refused", first_line().startswith(b"421"))
    time.sleep(1.5)
    extra = connect()
    check("an idle session made room", extra.voidcmd("NOOP").startswith("200"))
    closed = 0
    for f in fs:
        try:
            f.voidcmd("NOOP")
        except ftplib.error_temp as e:
            closed += str(e).startswith("421 Idle")
        except (EOFError, OSError):
            closed += 1
    check("exactly one idle session was closed, with a reason", closed == 1, str(closed))
    for f in fs + [extra]:
        try:
            f.quit()
        except Exception:
            pass
    time.sleep(0.3)


def test_concurrent():
    jobs = [(D.FLIPPY, "c1.bin", rnd.randbytes(700001)), (D.SDCARD_A, "c3.bin", rnd.randbytes(800009))]
    results = {}

    def worker(dev, name, data):
        try:
            f = connect()
            path = "/%s/%s" % (dev, name)
            for _ in range(3):
                put(f, path, data)
                if get(f, path) != data:
                    results[name] = "content mismatch"
                    return
                listing(f, "/" + dev)
            f.delete(path)
            f.quit()
            results[name] = "ok"
        except Exception as e:
            results[name] = repr(e)

    threads = [threading.Thread(target=worker, args=j) for j in jobs]
    for th in threads:
        th.start()
    f = connect()                       # a third client browses while the others transfer
    browse_ok = True
    while any(th.is_alive() for th in threads):
        try:
            browse_ok &= names(listing(f, "/")) == [D.FLIPPY, D.SDCARD_A, D.SDCARD_SP2]
            f.size(("/" + D.FLIPPY + "/t1/exact64k.bin"))
        except Exception as e:
            browse_ok = False
            print("browse error", repr(e))
            break
    for th in threads:
        th.join(120)
    f.quit()
    check("two simultaneous transfers stay intact", all(results.get(j[1]) == "ok" for j in jobs), str(results))
    check("browsing works during transfers", browse_ok)


def test_site(f):
    check("site help", f.sendcmd("SITE HELP").startswith("214"))
    f.mkd(("/" + D.FLIPPY + "/logmarker-7731"))
    log = f.sendcmd("SITE LOG")
    check("site log shows recent activity", (L.LV_MKDIR + " /" + D.FLIPPY + "/logmarker-7731") in log, log[-400:])
    check("site log is a clean multi-line reply", log.startswith("211-") and log.rstrip().endswith("211 End"))
    check("site log has none of the TV control bytes", all(ord(ch) >= 32 or ch in "\r\n" for ch in log), repr([ch for ch in log if ord(ch) < 32 and ch not in "\r\n"][:8]))
    log_lines = log.splitlines()[1:-1]
    check("site log timestamps every whole entry", log_lines and all(re.match(r" (?:[01]\d|2[0-3]):[0-5]\d:[0-5]\d ", line) for line in log_lines), log[:400])
    check("site log lines of a client keep their service tag", " FTP: " in log, log[-300:])
    f.rmd(("/" + D.FLIPPY + "/logmarker-7731"))
    refused("unknown site command", lambda: f.sendcmd("SITE FROB"))
    refused("site run without a file", lambda: f.sendcmd("SITE RUN"))
    refused("site run on a missing file", lambda: f.sendcmd(("SITE RUN /" + D.FLIPPY + "/nope.dol")))
    refused("site run on a folder", lambda: f.sendcmd(("SITE RUN /" + D.FLIPPY + "/t1")))
    put(f, ("/" + D.FLIPPY + "/junk.dol"), rnd.randbytes(5000))
    refused("site run on a file that is not a DOL", lambda: f.sendcmd(("SITE RUN /" + D.FLIPPY + "/junk.dol")))
    put(f, ("/" + D.FLIPPY + "/tiny.dol"), b"x" * 100)
    refused("site run on a tiny file", lambda: f.sendcmd(("SITE RUN /" + D.FLIPPY + "/tiny.dol")))
    f.delete(("/" + D.FLIPPY + "/junk.dol"))
    f.delete(("/" + D.FLIPPY + "/tiny.dol"))
    check("alive after refused site commands", f.voidcmd("NOOP").startswith("200"))


def test_big_files(f):
    """files over 4 GiB (device offsets are 32 bit): refused, never read or copied from a wrong place, a move keeps the source"""
    big = disk("sda", "big5g.bin")
    with open(big, "wb") as h: h.truncate(5 * 1024 ** 3)
    try:
        refused("RETR of a file over 4 GiB is refused", lambda: get(f, ("/" + D.SDCARD_A + "/big5g.bin")))
        try: f.sendcmd("REST 5000000000"); check("REST beyond 4 GiB is refused", False)
        except ftplib.error_perm as e: check("REST beyond 4 GiB is refused", str(e).startswith("501"), str(e))
        check("REST inside 4 GiB is accepted", f.sendcmd("REST 100").startswith("350"))
        f.sendcmd("REST 0")
        refused("APPE to a file over 4 GiB is refused", lambda: f.storbinary(("APPE /" + D.SDCARD_A + "/big5g.bin"), io.BytesIO(b"x")))
        f.sendcmd(("SITE CPFR /" + D.SDCARD_A + "/big5g.bin"))
        refused("a copy of a file over 4 GiB is refused", lambda: f.sendcmd(("SITE CPTO /" + D.FLIPPY + "/big_copy.bin")))
        check("no part of it was copied", not os.path.exists(disk(D.FLIPPY, "big_copy.bin")))
        refused("a move of a file over 4 GiB is refused", lambda: f.rename(("/" + D.SDCARD_A + "/big5g.bin"), ("/" + D.FLIPPY + "/big_moved.bin")))
        check("the source of the refused move is still there", os.path.getsize(big) == 5 * 1024 ** 3)
        check("session still works", names(listing(f, ("/" + D.SDCARD_A))) != [])
    finally:
        os.remove(big)
        for p in (disk(D.FLIPPY, "big_copy.bin"), disk(D.FLIPPY, "big_moved.bin")):
            if os.path.exists(p): os.remove(p)


def test_flippy_zero_bytes(f):
    """the FlippyDrive sometimes reads 0 for the first byte of a 16 KiB piece: such a byte is read again (the fake drive does it on every piece of a file named zerofault)"""
    import random
    data = bytes(b or 1 for b in random.Random(7).randbytes(300000))   # no 0 except the run below
    data = data[:100000] + bytes(40000) + data[140000:]          # real zeros at piece starts stay zeros
    with open(disk(D.FLIPPY, "zerofault.bin"), "wb") as h: h.write(data)
    try:
        check("a FlippyDrive read with zeroed piece starts comes back right", get(f, "/" + D.FLIPPY + "/zerofault.bin") == data)
        for rest in (1, 16383, 16385, 70000, 299990):
            check("the same from offset %d" % rest, get(f, "/" + D.FLIPPY + "/zerofault.bin", rest=rest) == data[rest:])
    finally:
        os.remove(disk(D.FLIPPY, "zerofault.bin"))


PART = ".gcremote-part"


def wait_gone(p, secs=10):
    t0 = time.time()
    while os.path.exists(p) and time.time() - t0 < secs: time.sleep(0.1)
    return not os.path.exists(p)


def test_stor_without_data_connection(f):
    """a replaced file is only changed when the whole upload arrived: a transfer that never starts leaves the old file"""
    path = "/" + D.SDCARD_A + "/keep_me.bin"
    put(f, path, b"the old content")
    f.sendcmd("PASV")                                    # the port is open, nobody connects to it
    try:
        r = f.sendcmd("STOR " + path)
        if r.startswith("150"): f.getresp()
        check("STOR without a data connection is answered 4xx", False)
    except ftplib.error_temp as e: check("STOR without a data connection is answered 4xx", str(e).startswith("425"), str(e))
    check("the old file is untouched", disk_bytes("sda", "keep_me.bin") == b"the old content", disk_bytes("sda", "keep_me.bin"))
    check("no part file is left", not os.path.exists(disk("sda", "keep_me.bin" + PART)))
    f.delete(path)


def test_stor_part_file(f):
    """STOR writes to <name>.gcremote-part and renames it over the target at the end: a dropped upload keeps the old file"""
    import struct
    for dev in (D.SDCARD_A, D.FLIPPY):
        path = "/" + dev + "/replace_me.bin"
        old = b"the old content " * 1000
        put(f, path, old)
        # a client that resets its data connection in the middle
        s, cmd, close = raw_session()
        port = pasv_port(cmd("PASV"))
        check(dev + ": stor 150", cmd("STOR " + path).startswith("150"))
        d = socket.create_connection((HOST, port), timeout=10)
        d.sendall(b"n" * 300000)
        time.sleep(0.5)
        check(dev + ": the old file is there while the upload runs", disk_bytes(dev, "replace_me.bin") == old)
        check(dev + ": the part file is not listed while the upload runs", ("replace_me.bin" + PART) not in names(listing(f, "/" + dev)))
        check(dev + ": the part file is not deleted by the listing while the upload runs", os.path.exists(disk(dev, "replace_me.bin" + PART)))
        d.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("ii", 1, 0))
        d.close()
        r = cmd()
        close()
        check(dev + ": a dropped upload is answered 426", r.startswith("426"), r)
        check(dev + ": a dropped upload leaves the old file", disk_bytes(dev, "replace_me.bin") == old)
        check(dev + ": a dropped upload leaves no part file", wait_gone(disk(dev, "replace_me.bin" + PART)))
        # a complete upload replaces it, nothing is left beside it
        new = rnd.randbytes(150001)
        put(f, path, new)
        check(dev + ": a complete upload replaces the file", disk_bytes(dev, "replace_me.bin") == new)
        left = [n for n in os.listdir(disk(dev)) if n.startswith("replace_me.bin.")]
        check(dev + ": nothing is left beside the replaced file", left == [], left)
        # REST still writes into the file itself
        put(f, path, b"XYZ", rest=3)
        check(dev + ": REST writes into the file", disk_bytes(dev, "replace_me.bin") == new[:3] + b"XYZ" + new[6:], len(disk_bytes(dev, "replace_me.bin") or b""))
        f.delete(path)
        # a part file left by an upload that did not finish is not listed and is deleted when its folder is listed
        with open(disk(dev, "stale.bin" + PART), "wb") as fh: fh.write(b"half")
        check(dev + ": a stale part file is not listed", ("stale.bin" + PART) not in names(listing(f, "/" + dev)))
        check(dev + ": a stale part file is deleted by a listing", wait_gone(disk(dev, "stale.bin" + PART), 2))


def test_stor_reset_ends_nothing(f):
    """seen on a console: 1 MiB of a 4 MiB upload, then the client resets the data connection (SO_LINGER 1,0). libogc2's net_recv
    gives 0 for a reset as for a normal end (the host shim does the same), so the server must ask the connection why it ended:
    a reset is a cancelled upload (426), the old file stays and no part file is left"""
    import struct
    path = "/" + D.SDCARD_SP2 + "/reset_me.bin"
    old = rnd.randbytes(4 << 20)
    put(f, path, old)
    log0 = open(os.path.join(RUN, "server.log"), "rb").read()
    s, cmd, close = raw_session()
    port = pasv_port(cmd("PASV"))
    check("reset: stor 150", cmd("STOR " + path).startswith("150"))
    d = socket.create_connection((HOST, port), timeout=10)
    d.sendall(rnd.randbytes(1 << 20))
    d.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("ii", 1, 0))
    d.close()
    r = cmd()
    close()
    check("reset: the upload is answered 426, not 226", r.startswith("426"), r)
    check("reset: the old 4 MiB file is untouched", disk_bytes(D.SDCARD_SP2, "reset_me.bin") == old, len(disk_bytes(D.SDCARD_SP2, "reset_me.bin") or b""))
    check("reset: no part file is left", wait_gone(disk(D.SDCARD_SP2, "reset_me.bin" + PART)))
    new = open(os.path.join(RUN, "server.log"), "rb").read()[len(log0):].decode(errors="replace")
    check("reset: logged as cancelled by the client", " cancelled by the client after " in new and "reset_me.bin (" not in new, new[-400:])
    # a normal end (FIN) still completes and replaces the file
    data = rnd.randbytes(1 << 20)
    put(f, path, data)
    check("reset: a normal end still replaces the file", disk_bytes(D.SDCARD_SP2, "reset_me.bin") == data)
    f.delete(path)


def test_copy_format(f):
    data = rnd.randbytes(150001)
    f.mkd(("/" + D.FLIPPY + "/cp"))
    put(f, ("/" + D.FLIPPY + "/cp/a.bin"), data)
    f.mkd(("/" + D.FLIPPY + "/cp/sub"))
    put(f, ("/" + D.FLIPPY + "/cp/sub/b.bin"), b"inner")
    # file, across cards
    check("cpfr", f.sendcmd(("SITE CPFR /" + D.FLIPPY + "/cp/a.bin")).startswith("350"))
    check("cpto across cards", f.sendcmd(("SITE CPTO /" + D.SDCARD_A + "/a_copy.bin")).startswith("250"))
    check("copy content", disk_bytes("sda", "a_copy.bin") == data)
    check("original kept", disk_bytes(D.FLIPPY, "cp/a.bin") == data)
    # file, same card (needs two open handles on the FlippyDrive)
    f.sendcmd(("SITE CPFR /" + D.FLIPPY + "/cp/a.bin"))
    check("cpto same card", f.sendcmd(("SITE CPTO /" + D.FLIPPY + "/cp/a2.bin")).startswith("250"))
    check("same-card copy content", disk_bytes(D.FLIPPY, "cp/a2.bin") == data)
    # folder tree
    f.sendcmd(("SITE CPFR /" + D.FLIPPY + "/cp"))
    check("cpto folder", f.sendcmd(("SITE CPTO /" + D.SDCARD_SP2 + "/cp_copy")).startswith("250"))
    check("folder copy content", disk_bytes("sd2", "cp_copy/sub/b.bin") == b"inner" and disk_bytes("sd2", "cp_copy/a.bin") == data)
    check("folder original kept", disk_bytes(D.FLIPPY, "cp/sub/b.bin") == b"inner")
    # refusals
    f.sendcmd(("SITE CPFR /" + D.FLIPPY + "/cp/a.bin"))
    refused("copy never overwrites", lambda: f.sendcmd(("SITE CPTO /" + D.SDCARD_A + "/a_copy.bin")))
    f.sendcmd(("SITE CPFR /" + D.FLIPPY + "/cp"))
    refused("copy folder into itself", lambda: f.sendcmd(("SITE CPTO /" + D.FLIPPY + "/cp/sub/again")))
    refused("cpto without cpfr", lambda: f.sendcmd(("SITE CPTO /" + D.SDCARD_A + "/x.bin")))
    refused("cpfr missing", lambda: f.sendcmd(("SITE CPFR /" + D.FLIPPY + "/nope")))
    refused("cpfr a card root", lambda: f.sendcmd(("SITE CPFR /" + D.FLIPPY)))
    shutil.rmtree(disk(D.FLIPPY, "cp")); shutil.rmtree(disk("sd2", "cp_copy")); os.remove(disk("sda", "a_copy.bin"))
    # format safety
    refused(("format the " + D.FLIPPY + " card"), lambda: f.sendcmd(("SITE FORMAT " + D.FLIPPY + " " + D.FLIPPY)))
    refused("format without confirmation", lambda: f.sendcmd("SITE FORMAT sda"))
    refused("format with wrong confirmation", lambda: f.sendcmd(("SITE FORMAT " + D.SDCARD_A + " " + D.SDCARD_SP2)))
    refused("format unknown slot", lambda: f.sendcmd("SITE FORMAT xyz xyz"))
    refused("format with an unknown file system", lambda: f.sendcmd("SITE FORMAT " + D.SDCARD_A + " " + D.SDCARD_A + " ntfs"))
    check("sda untouched by refused formats", os.path.isdir(disk("sda", "t1")))
    check("alive after copy/format tests", f.voidcmd("NOOP").startswith("200"))


def test_hotplug(f):
    slot = os.path.join(RUN, "sdb:")
    os.mkdir(slot)
    r = f.sendcmd("SITE RESCAN")
    check("inserted card found by rescan", (" " + D.SDCARD_B) in r, r)
    check("inserted card listed", D.SDCARD_B in names(listing(f, "/")))
    put(f, ("/" + D.SDCARD_B + "/hot.bin"), b"hotplug")
    check("inserted card is writable", disk_bytes("sdb", "hot.bin") == b"hotplug")
    shutil.rmtree(slot)
    r = f.sendcmd("SITE RESCAN")
    check("removed card gone after rescan", (" " + D.SDCARD_B) not in r, r)
    refused("removed card is not reachable", lambda: f.cwd(("/" + D.SDCARD_B)))
    # without the command: refreshing the top folder looks again every few seconds
    os.mkdir(slot)
    time.sleep(3.3)
    check("top folder refresh finds a new card", D.SDCARD_B in names(listing(f, "/")))
    shutil.rmtree(slot)
    time.sleep(3.3)
    check("top folder refresh drops a pulled card", D.SDCARD_B not in names(listing(f, "/")))


def test_many(f):
    f.mkd(("/" + D.SDCARD_SP2 + "/many"))
    blobs = {"f%03d.bin" % i: rnd.randbytes(rnd.randrange(0, 3000)) for i in range(150)}
    for n, b in blobs.items():
        put(f, ("/" + D.SDCARD_SP2 + "/many/") + n, b)
    check("150 uploads listed", names(listing(f, ("/" + D.SDCARD_SP2 + "/many"))) == sorted(blobs))
    check("150 downloads match", all(get(f, ("/" + D.SDCARD_SP2 + "/many/") + n) == b for n, b in blobs.items()))
    f.rename(("/" + D.SDCARD_SP2 + "/many"), ("/" + D.FLIPPY + "/many"))
    check("150-file folder moved", all(disk_bytes(D.FLIPPY, "many/" + n) == b for n, b in blobs.items())
          and not os.path.exists(disk("sd2", "many")))
    for n in blobs:
        f.delete(("/" + D.FLIPPY + "/many/") + n)
    f.rmd(("/" + D.FLIPPY + "/many"))
    check("150 deletes", not os.path.exists(disk(D.FLIPPY, "many")))


def curl(*args):
    return subprocess.run(["curl", "-sS", "--max-time", "40"] + list(args), capture_output=True)


def test_curl():
    base = "ftp://%s:%d" % (HOST, PORT)
    src = os.path.join(RUN, "curl_src.bin")
    out = os.path.join(RUN, "curl_out.bin")
    with open(src, "wb") as fh:
        fh.write(DATA["odd.bin"])
    r = curl(base + ("/" + D.FLIPPY + "/t1/"))
    check("curl list (EPSV)", r.returncode == 0 and b"exact64k.bin" in r.stdout, r.stderr.decode())
    r = curl("--disable-epsv", base + ("/" + D.SDCARD_A + "/t1/"))
    check("curl list (PASV)", r.returncode == 0 and b"exact64k.bin" in r.stdout, r.stderr.decode())
    r = curl("-T", src, base + ("/" + D.SDCARD_A + "/curl_up.bin"))
    check("curl upload", r.returncode == 0 and disk_bytes("sda", "curl_up.bin") == DATA["odd.bin"], r.stderr.decode())
    r = curl("-o", out, base + ("/" + D.SDCARD_A + "/curl_up.bin"))
    check("curl download", r.returncode == 0 and open(out, "rb").read() == DATA["odd.bin"], r.stderr.decode())
    r = curl("--ftp-create-dirs", "-T", src, base + ("/" + D.FLIPPY + "/c1/c2/c3/up.bin"))
    check("curl create dirs + upload", r.returncode == 0
          and disk_bytes(D.FLIPPY, "c1/c2/c3/up.bin") == DATA["odd.bin"], r.stderr.decode())
    r = curl("-C", "100000", "-o", out, base + ("/" + D.FLIPPY + "/c1/c2/c3/up.bin"))
    check("curl resume download", r.returncode == 0, r.stderr.decode())
    r = curl("-Q", ("DELE /" + D.SDCARD_A + "/curl_up.bin"), base + ("/" + D.SDCARD_A + "/"))
    check("curl quote delete", r.returncode == 0 and not os.path.exists(disk("sda", "curl_up.bin")), r.stderr.decode())
    r = curl(base + ("/" + D.FLIPPY + "/does/not/exist.bin"))
    check("curl missing file fails cleanly", r.returncode != 0)
    os.remove(src)
    os.remove(out)


def main():
    f = connect()
    test_root(f)
    for dev in (D.FLIPPY, D.SDCARD_A, D.SDCARD_SP2):
        test_device(f, dev)
    test_site(f)
    test_moves(f)
    test_many(f)
    test_copy_format(f)
    test_big_files(f)
    test_flippy_zero_bytes(f)
    test_stor_without_data_connection(f)
    test_stor_part_file(f)
    test_stor_reset_ends_nothing(f)
    test_hotplug(f)
    f.quit()
    test_sessions()
    test_concurrent()
    test_curl()
    test_robustness()
    f = connect()
    try: f.sendcmd(("MKD /" + D.FLIPPY + "/esc\x1b[2Jtest"))
    except ftplib.Error: pass
    f.quit()
    time.sleep(0.5)
    log = open(os.path.join(RUN, "server.log"), "rb").read()
    check("network text in the log has no escape sequence (it would reach the TV)", b"esc?[2Jtest" in log and b"\x1b[2Jtest" not in log, log[-300:])
    f = connect()
    check("final session works", names(listing(f, "/")) == [D.FLIPPY, D.SDCARD_A, D.SDCARD_SP2])
    f.quit()
    print("\n%d passed, %d failed" % (passes, len(fails)))
    for n in fails:
        print("  FAILED:", n)
    sys.exit(1 if fails else 0)


main()
