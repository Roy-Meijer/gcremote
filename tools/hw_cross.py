#!/usr/bin/env python3
"""Copy/move between two cards on the real console, only inside /<card>/gcremote-test on each.
usage: hw_cross.py <ip> <cardA> <cardB>"""
import ftplib, io, random, sys, time
IP, A, B = sys.argv[1:4]
TA, TB = "/%s/gcremote-test" % A, "/%s/gcremote-test" % B
def safe(p):
    if not (p.startswith(TA) or p.startswith(TB)) or ".." in p: raise SystemExit("refusing " + p)
    return p
passes, fails = 0, []
def ok(n, c, d=""):
    global passes
    if c: passes += 1; print("PASS", n)
    else: fails.append(n); print("FAIL", n, d)
f = ftplib.FTP(); f.connect(IP, 21, timeout=120); f.login("a", "b")
def ls(p):
    l = []; f.retrlines("LIST " + p, l.append); return {x.split(None, 8)[8]: x for x in l}
def get(p):
    b = io.BytesIO(); f.retrbinary("RETR " + p, b.write); return b.getvalue()
def tree_rm(p):
    for n, line in ls(safe(p)).items():
        c = p + "/" + n
        if line.startswith("d"): tree_rm(c); f.rmd(safe(c))
        else: f.delete(safe(c))
before = {c: sorted(ls("/" + c)) for c in (A, B)}
for t in (TA, TB):
    if t.split("/")[2] in ls("/" + t.split("/")[1]): tree_rm(t); f.rmd(safe(t))
    f.mkd(safe(t))
d1 = random.Random(5).randbytes(1500000)
f.storbinary("STOR " + safe(TA + "/one.bin"), io.BytesIO(d1))
t0 = time.time()
f.sendcmd("SITE CPFR " + safe(TA + "/one.bin")); r = f.sendcmd("SITE CPTO " + safe(TB + "/one_copy.bin"))
ok("copy %s->%s (%.1f s)" % (A, B, time.time() - t0), r.startswith("250") and get(TB + "/one_copy.bin") == d1)
ok("original kept", get(TA + "/one.bin") == d1)
t0 = time.time()
f.rename(safe(TB + "/one_copy.bin"), safe(TA + "/moved_back.bin"))
ok("move %s->%s (%.1f s)" % (B, A, time.time() - t0), get(TA + "/moved_back.bin") == d1 and "one_copy.bin" not in ls(TB))
f.mkd(safe(TA + "/dir")); f.mkd(safe(TA + "/dir/sub"))
f.storbinary("STOR " + safe(TA + "/dir/sub/x.txt"), io.BytesIO(b"nested"))
f.storbinary("STOR " + safe(TA + "/dir/y.bin"), io.BytesIO(d1[:70000]))
f.rename(safe(TA + "/dir"), safe(TB + "/dir"))
ok("folder move %s->%s" % (A, B), get(TB + "/dir/sub/x.txt") == b"nested" and get(TB + "/dir/y.bin") == d1[:70000] and "dir" not in ls(TA))
f.sendcmd("SITE CPFR " + safe(TB + "/dir")); f.sendcmd("SITE CPTO " + safe(TA + "/dir_copy"))
ok("folder copy %s->%s" % (B, A), get(TA + "/dir_copy/sub/x.txt") == b"nested")
for t in (TA, TB): tree_rm(t); f.rmd(safe(t))
after = {c: sorted(ls("/" + c)) for c in (A, B)}
ok("both card roots as before", before == after, str((before, after)))
print(f.sendcmd("SITE LOG")[-700:])
f.quit()
print("\n%d passed, %d failed" % (passes, len(fails)))
