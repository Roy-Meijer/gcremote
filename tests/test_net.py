#!/usr/bin/env python3
"""Clock (NTP, timezone, EU summer time) and NetBIOS name tests. usage: test_net.py <run dir>"""
import calendar, os, re, socket, subprocess, sys, time
RUN = sys.argv[1]
BASE = int(os.environ.get("FTP_PORT", "2121"))
TIMEFILE = os.path.join(RUN, "ntp_time")
passes, fails = 0, []
def check(n, c, d=""):
    global passes
    if c: passes += 1
    else: fails.append(n); print("FAIL", n, repr(d)[:400])
def ssh(cmd):
    p = subprocess.run(["ssh", "-p", str(BASE + 1), "-o", "UserKnownHostsFile=" + os.path.join(RUN, "kh_net"), "-o", "StrictHostKeyChecking=accept-new",
                        "-o", "BatchMode=yes", "-o", "PubkeyAuthentication=no", "gc@127.0.0.1", cmd], capture_output=True, timeout=60)
    return p.stdout.decode(errors="replace")
def log():
    return open(os.path.join(RUN, "server.log"), errors="replace").read()

# the clock was set at start from the test server (summer: 2026-07-01 12:00 UTC -> 14:00 local)
time.sleep(1)
check("clock set at start, summer time", "Clock: set to 2026-07-01 14:00:00 (internet, test time server)" in log(), log()[-600:])
out = ssh("date")
check("date says where the time came from", "internet, test time server" in out, out)
# winter: 2026-12-02 04:30 UTC -> 05:30 local
open(TIMEFILE, "w").write(str(calendar.timegm((2026, 12, 2, 4, 30, 0))))
out = ssh("date sync")
check("date sync, winter time", "Clock: set to 2026-12-02 05:30:00" in log(), log()[-300:])
# the day summer time starts: 2026-03-29 00:59 UTC is still winter, 01:00 UTC is summer
open(TIMEFILE, "w").write(str(calendar.timegm((2026, 3, 29, 0, 59, 0))))
ssh("date sync")
check("just before summer time", "Clock: set to 2026-03-29 01:59:00" in log(), log()[-300:])
open(TIMEFILE, "w").write(str(calendar.timegm((2026, 3, 29, 1, 0, 0))))
ssh("date sync")
check("summer time starts at 01:00 UTC", "Clock: set to 2026-03-29 03:00:00" in log(), log()[-300:])
open(TIMEFILE, "w").write(str(calendar.timegm((2026, 10, 25, 1, 0, 0))))
ssh("date sync")
check("summer time ends at 01:00 UTC", "Clock: set to 2026-10-25 02:00:00" in log(), log()[-300:])
# timezone setting
def ini(): return open(os.path.join(RUN, "flippyroot/.gcremote/config.ini")).read()
out = ssh("date zone +9")
check("date zone saved in hours", "timezone: +9." in out and "timezone = +9\n" in ini(), out)
open(TIMEFILE, "w").write(str(calendar.timegm((2026, 7, 1, 12, 0, 0))))
ssh("date sync")
check("timezone +9 without summer time", "Clock: set to 2026-07-01 21:00:00" in log(), log()[-300:])
out = ssh("date zone +5:30")
check("half-hour zone saved", "timezone = +5:30\n" in ini(), out)
ssh("date sync")
check("timezone +5:30", "Clock: set to 2026-07-01 17:30:00" in log(), log()[-300:])
out = ssh("date zone")
check("date zone shows the zone", "UTC+5:30" in out, out)
out = ssh("date zone 25")
check("date zone refuses nonsense", "usage" in out and "timezone = +5:30\n" in ini(), out)
out = ssh("date zone auto")
check("date zone auto saved", "timezone = auto\n" in ini(), out)
out = ssh("date zone")
check("auto zone shown", "automatic" in out, out)
ssh("date zone +1 eu")
out = ssh("date set 2030-05-06 07:08")
check("date set by hand", "Clock: set to 2030-05-06 07:08:00 (set by hand)" in log(), log()[-300:])
out = ssh("date set nonsense")
check("date set refuses nonsense", "usage" in out, out)

# NetBIOS name query
def nb_name(name, suffix=0x20):
    n = name.upper().ljust(15)[:15] + chr(suffix)
    return bytes([32]) + bytes(c for ch in n for c in (ord('A') + (ord(ch) >> 4), ord('A') + (ord(ch) & 15))) + b"\x00"
def nb_query(name):
    q = b"\x12\x34\x01\x10\x00\x01\x00\x00\x00\x00\x00\x00" + nb_name(name) + b"\x00\x20\x00\x01"
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.settimeout(2)
    s.sendto(q, ("127.0.0.1", BASE + 16))
    try:
        r, _ = s.recvfrom(512)
    except socket.timeout:
        r = b""
    s.close()
    return r
r = nb_query("gamecube")
check("NetBIOS answers its name", len(r) >= 62 and r[:2] == b"\x12\x34" and r[2] == 0x85 and r[-4:] == bytes([127, 0, 0, 1]), r)
check("NetBIOS ignores other names", nb_query("someone") == b"")
out = ssh("hostname cube2")
check("hostname change", "Name is now cube2" in out and "name = cube2" in open(os.path.join(RUN, "flippyroot/.gcremote/config.ini")).read(), out)
check("new name answers", len(nb_query("cube2")) >= 62)
check("old name no longer answers", nb_query("gamecube") == b"")
out = ssh("hostname bad_name!")
check("hostname refuses odd characters", "letters, digits" in out.lower(), out)
ssh("hostname gamecube")
print("\nnet: %d passed, %d failed" % (passes, len(fails)))
for n in fails: print("  FAILED:", n)
sys.exit(1 if fails else 0)
