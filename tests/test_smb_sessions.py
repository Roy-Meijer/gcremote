#!/usr/bin/env python3
"""Several SMB sessions on one connection (Windows opens one per logon session on the client) against the Linux host
build, with smbprotocol: smbclient has one session per connection. usage: test_smb_sessions.py <run dir>"""
import devnames as D
import os, sys, uuid
try:
    from smbprotocol.connection import Connection
    from smbprotocol.session import Session
    from smbprotocol.tree import TreeConnect
    from smbprotocol.open import (Open, CreateDisposition, CreateOptions, FilePipePrinterAccessMask,
                                  ImpersonationLevel, ShareAccess, FileAttributes)
    from smbprotocol.exceptions import SMBException
except ImportError:
    print("smb sessions: SKIPPED, python3 smbprotocol is not installed")
    sys.exit(0)

RUN = sys.argv[1]
PORT = int(os.environ.get("FTP_PORT", "2121")) + 3
passes, fails = 0, []
def check(n, c, d=""):
    global passes
    if c: passes += 1
    else: fails.append(n); print("FAIL", n, repr(d)[:400])

SDA = os.path.join(RUN, "sda:")
data = os.urandom(300_000)
open(os.path.join(SDA, "ms.bin"), "wb").write(data)

def sess(conn, user="gc", pw="gamecube"):
    s = Session(conn, user, pw, require_encryption=False)
    s.connect()
    t = TreeConnect(s, r"\\127.0.0.1\gamecube")
    t.connect()
    return s, t

def openf(t, name, write=False):
    o = Open(t, name)
    o.create(ImpersonationLevel.Impersonation,
             FilePipePrinterAccessMask.GENERIC_READ | (FilePipePrinterAccessMask.GENERIC_WRITE if write else 0),
             FileAttributes.FILE_ATTRIBUTE_NORMAL, ShareAccess.FILE_SHARE_READ | ShareAccess.FILE_SHARE_WRITE,
             CreateDisposition.FILE_OVERWRITE_IF if write else CreateDisposition.FILE_OPEN,
             CreateOptions.FILE_NON_DIRECTORY_FILE)
    return o

def readall(o, n):
    out = b""
    while len(out) < n:
        out += o.read(len(out), min(65536, n - len(out)))
    return out

conn = Connection(uuid.uuid4(), "127.0.0.1", PORT, require_signing=True)
conn.connect()
try:
    sa, ta = sess(conn)
    fa = openf(ta, D.SDCARD_A + "\\ms.bin")
    first = fa.read(0, 65536)
    sb, tb = sess(conn)
    check("second session on the same connection logs on", sb.session_id != sa.session_id, (sa.session_id, sb.session_id))
    # session A goes on after B logged on (this is what failed before)
    try:
        rest = readall(fa, len(data))
        check("first session keeps working after a second logs on", rest == data)
    except SMBException as e:
        check("first session keeps working after a second logs on", False, e)
    fb = openf(tb, D.SDCARD_A + "\\ms.bin")
    # interleave reads between the sessions
    ok = True
    for off in range(0, len(data), 32768):
        if fa.read(off, 32768) != data[off:off + 32768] or fb.read(off, 32768) != data[off:off + 32768]:
            ok = False; break
    check("interleaved reads on both sessions", ok)
    # a write in B, read back in A
    wb = openf(tb, D.SDCARD_A + "\\ms_w.bin", write=True)
    wdata = os.urandom(100_000)
    for off in range(0, len(wdata), 60000):
        wb.write(wdata[off:off + 60000], off)
    wb.close()
    ra = openf(ta, D.SDCARD_A + "\\ms_w.bin")
    check("written by one session, read by the other", readall(ra, len(wdata)) == wdata)
    ra.close()
    # B's handle is not valid in A: use fb's file id through session A's tree
    fake = Open(ta, D.SDCARD_A + "\\ms.bin")
    fake.file_id = fb.file_id
    fake._connected = True
    try:
        fake.read(0, 10)
        check("a handle of one session is refused in another", False, "read worked")
    except SMBException as e:
        check("a handle of one session is refused in another", "CLOSED" in str(e) or "0xc0000128" in str(e).lower() or "INVALID" in str(e).upper(), e)
    # logoff B: A goes on, its file stays open
    fb.close()
    tb.disconnect()
    sb.disconnect()
    check("first session still reads after the second logs off", fa.read(0, 65536) == data[:65536])
    # third and fourth and fifth sessions: the table holds 4, the least recently used goes
    s3, t3 = sess(conn)
    s4, t4 = sess(conn)
    s5, t5 = sess(conn)
    fa.read(0, 10)    # A is used most recently except the new ones
    s6, t6 = sess(conn)   # 5 sessions now would be A,3,4,5,6: the oldest (3) goes
    try:
        o3 = openf(t3, D.SDCARD_A + "\\ms.bin"); o3.close()
        check("the least recently used session ends when the table is full", False, "session 3 still works")
    except SMBException as e:
        check("the least recently used session ends when the table is full", "SESSION_DELETED" in str(e).upper() or "0xc0000203" in str(e).lower(), e)
    try:
        check("the others go on", fa.read(0, 100) == data[:100] and openf(t6, D.SDCARD_A + "\\ms.bin").read(0, 100) == data[:100])
    except SMBException as e:
        check("the others go on", False, e)
    # a failed logon next to a working session leaves it alone
    try:
        sess(conn, pw="wrong")
        check("wrong password refused on a shared connection", False, "logon worked")
    except Exception as e:
        check("wrong password refused on a shared connection", "LOGON_FAILURE" in str(e).upper() or "0xc000006d" in str(e).lower(), e)
    try:
        check("a failed logon does not end the session in use", fa.read(0, 100) == data[:100])
    except SMBException as e:
        check("a failed logon does not end the session in use", False, e)
    fa.close()
finally:
    try: conn.disconnect(close=True)
    except Exception: pass   # the ended session cannot log off
for f in ("ms.bin", "ms_w.bin"):
    try: os.remove(os.path.join(SDA, f))
    except OSError: pass
print("\nsmb sessions: %d passed, %d failed" % (passes, len(fails)))
for n in fails: print("  FAILED:", n)
sys.exit(1 if fails else 0)
