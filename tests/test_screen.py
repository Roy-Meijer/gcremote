#!/usr/bin/env python3
"""Renders vi and man output in an emulated terminal that is SHORTER than the size the
server was told (like a phone when its keyboard opens), and checks the text is visible.
usage: test_screen.py <run dir>"""
import devnames as D
import os, socket, sys, time, pyte
from sshpty import SshPty
RUN = sys.argv[1]
PORT = int(os.environ.get("FTP_PORT", "2121")) + 1          # SSH
passes, fails = 0, []
def check(n, c, d=""):
    global passes
    if c: passes += 1
    else: fails.append(n); print("FAIL", n); print(d)

def session(told_rows, real_rows, cols, keys):
    s = SshPty(PORT, cols, told_rows)                  # ssh tells the server this size; the emulated screen below may be shorter
    screen = pyte.Screen(cols, real_rows)
    stream = pyte.ByteStream(screen)
    def pump(t=0.5):
        end = time.time() + t
        while time.time() < end:
            s.settimeout(max(0.05, end - time.time()))
            try:
                d = s.recv(65536)
            except socket.timeout:
                continue
            if not d:
                break
            stream.feed(d)
    pump(1.0)
    for k in keys:
        s.sendall(k.encode())
        pump(0.5)
    text = "\n".join(screen.display)
    s.sendall(b"\x1b:q!\r")
    pump(0.5)
    s.sendall(b"exit\r")
    s.close()
    return text

for told, real in ((30, 30), (30, 20), (40, 15)):
    open(os.path.join(RUN, "flippyroot", "scr.txt"), "w").write("first line\nsecond line\n")
    txt = session(told, real, 50, [("vi /" + D.FLIPPY + "/scr.txt\r"), "", "Go", "typed on phone"])
    check("vi text visible (told %d rows, really %d)" % (told, real), "first line" in txt and "typed on phone" in txt, txt)
txt = session(30, 18, 50, ["man ls\r", ""])
check("man page visible on a shorter screen", "NAME" in txt and "ls - list a folder" in txt, txt)
os.remove(os.path.join(RUN, "flippyroot", "scr.txt"))
print("\nscreen: %d passed, %d failed" % (passes, len(fails)))
sys.exit(1 if fails else 0)
