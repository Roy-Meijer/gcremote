#!/usr/bin/env python3
"""Install a new gcremote.dol on a running console over FTP, without risking the working copy.

  deploy.py <ip> <dol> try [path]      upload next to <path> as *-next.dol, start it, wait until it answers
  deploy.py <ip> <dol> promote [path]  the console now runs this build: copy it over <path>

<path> defaults to /flippy/apps/gcremote/default.dol.
"""
import ftplib, hashlib, io, re, socket, sys, time

if len(sys.argv) < 4 or sys.argv[3] not in ("try", "promote"):
    sys.exit(__doc__)
IP, DOL, MODE = sys.argv[1:4]
TARGET = sys.argv[4] if len(sys.argv) > 4 else "/flippy/apps/gcremote/default.dol"
NEXT = TARGET[:-4] + "-next.dol"
data = open(DOL, "rb").read()
md5 = hashlib.md5(data).hexdigest()
m = re.search(rb"gcremote (\d{4}-\d\d-\d\d\w*)", data)
if not m:
    sys.exit("no build string in " + DOL)
BUILD = m.group(1).decode()


def put(f, path):
    f.storbinary("STOR " + path, io.BytesIO(data))
    b = io.BytesIO()
    f.retrbinary("RETR " + path, b.write)
    if hashlib.md5(b.getvalue()).hexdigest() != md5:
        sys.exit("upload of %s does not match, stopping" % path)


f = ftplib.FTP()
f.connect(IP, 21, timeout=60)
f.login("deploy", "x")
if MODE == "try":
    put(f, NEXT)
    print(f.sendcmd("SITE RUN " + NEXT))
    try:
        f.quit()
    except Exception:
        pass
    t0 = time.time()
    time.sleep(3)
    while time.time() - t0 < 90:
        try:
            s = socket.create_connection((IP, 21), timeout=2)
            s.settimeout(4)
            banner = s.recv(200)
            s.sendall(b"QUIT\r\n")
            s.close()
            if BUILD.encode() in banner:
                print("back after %.0f s: %s" % (time.time() - t0, banner.decode().strip()))
                sys.exit(0)
        except OSError:
            pass
        time.sleep(2)
    sys.exit("not back within 90 s: reset the console and start the old gcremote")
else:
    if BUILD not in f.getwelcome():
        sys.exit("the console does not run %s (%s), not promoting" % (BUILD, f.getwelcome()))
    put(f, TARGET)
    print(TARGET, "is now", BUILD, md5)
    f.quit()
