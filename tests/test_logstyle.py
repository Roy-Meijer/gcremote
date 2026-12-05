#!/usr/bin/env python3
"""Golden tests of the log style (local/LOG-STYLE.md): runs the host build with GCREMOTE_TEST_LOG_LEVELS=1 (every log line gets its level in front:
"E ", "W " or two spaces) and checks the lines against the canonical forms built from logfmt.py and devnames.py, so no word is copied here.
Run 1: start, a GBA cartridge on the link cable whose title holds "FAIL ERROR", a save write that fails and goes back (warning), one that
cannot go back (error). usage: test_logstyle.py <host binary> <parent dir>"""
import ftplib, io, os, re, subprocess, sys, tempfile, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import devnames as D
import logfmt as L
import gbahdr
BIN, PARENT = sys.argv[1:3]
PORT = int(os.environ.get("FTP_PORT", "2121"))
passes, fails = 0, []
def check(n, c, d=""):
    global passes
    if c: passes += 1
    else: fails.append(n); print("FAIL", n, repr(d)[:600])

def lines_of(text):
    """(level, line) for every log line; level is 'E', 'W' or ' '. Other output (sanitizers, the shim) is not a log line."""
    out = []
    for ln in text.split("\n"):
        m = re.match(r"^(E |W |  )(\S.*)$", ln)
        if m and re.match(r"^[A-Z][A-Za-z0-9 ()/]*: ", m.group(2)): out.append((m.group(1)[0], m.group(2)))
    return out

run = tempfile.mkdtemp(prefix="logstyle.", dir=PARENT)
os.makedirs(os.path.join(run, "flippyroot", ".gcremote")); os.mkdir(os.path.join(run, "sda:"))
open(os.path.join(run, "flippyroot", ".gcremote", "config.ini"), "w").write("[backup]\ncache_roms = on\nsave_backups_kept = 2\n")
TITLE = b"FAIL ERROR  "
hdr = gbahdr.make(title=TITLE)
rom = bytes(hdr) + bytes((i * 13) & 0xFF for i in range((1 << 20) - 0xC0))
save = bytes((i * 5 + 1) & 0xFF for i in range(0x8000))
open(os.path.join(run, "gba.rom"), "wb").write(rom)
open(os.path.join(run, "gba.sav"), "wb").write(save)
logf = open(os.path.join(run, "server.log"), "wb")
p = subprocess.Popen([BIN], cwd=run, stdout=logf, stderr=subprocess.STDOUT,
                     env=dict(os.environ, TZ="UTC", GCREMOTE_TEST_LOG_LEVELS="1", LSAN_OPTIONS="suppressions=" + os.path.join(os.path.dirname(BIN), "lsan.supp")))
time.sleep(3)
def text(): logf.flush(); return open(os.path.join(run, "server.log"), errors="replace").read()

f = ftplib.FTP(); f.connect("127.0.0.1", PORT, timeout=60); f.login("a", "b")
NAME = "FAIL ERROR [ATSE01]"
check("the cartridge is listed", sorted(f.nlst("/gbalink-2")) == [NAME + ".gba", NAME + ".sav", "gba_bios.bin"], f.nlst("/gbalink-2"))
new = bytes((i * 3) & 0xFF for i in range(0x8000))
other = bytes((i * 11 + 5) & 0xFF for i in range(0x8000))
f.storbinary("STOR /gbalink-2/%s.sav" % NAME, io.BytesIO(new))
open(os.path.join(run, "gba.failwrite"), "w").write("1\n")
try: f.storbinary("STOR /gbalink-2/%s.sav" % NAME, io.BytesIO(other))
except ftplib.error_perm: pass
open(os.path.join(run, "gba.failwrite"), "w").write("3\n")
try: f.storbinary("STOR /gbalink-2/%s.sav" % NAME, io.BytesIO(other))
except ftplib.error_perm: pass
open(os.path.join(run, "gba.failwrite"), "w").write("0\n")
f.storbinary("STOR /gbalink-2/%s.sav" % NAME, io.BytesIO(new))
f.quit()
time.sleep(1)
t = text()
ls = lines_of(t)
check("log lines were found", len(ls) > 10, t[-500:])

# every line: "<subject>: <text>", lower case after the colon unless it is a name
SUBJECTS = [L.LS_GCREMOTE, L.LS_NETWORK, L.LS_NETBIOS, L.LS_SETTINGS, L.LS_UPDATE, L.LS_CLOCK, L.LS_TIMEZONE, L.LS_HOSTNAME, L.LS_BACKUP, L.LS_PCBACKUP,
            L.LS_SCREENSHOT, L.LS_HTTPS, L.LS_FTP, L.LS_SSH, L.LS_SFTP, L.LS_SCP, L.LS_SHELL, L.LS_SMB, L.LS_REMOTE_PAD, L.LS_SERVICES, L.LW_GBA, L.LW_GB, L.LW_GBP,
            L.LW_SDCARD, L.LW_MEMCARD, D.L_DISC, D.L_GCLOADER, D.L_FLIPPY, D.L_MEMCARD_A, D.L_MEMCARD_B, D.L_SDCARD_A, D.L_SDCARD_B, D.L_MMCE_A, D.L_MMCE_B,
            D.L_SDCARD_SP2, D.L_MMCE_SP2, D.L_GBPLAYER]
subj = lambda line: line.split(": ", 1)[0]
bad = [l for _, l in ls if not any(subj(l).startswith(s) for s in SUBJECTS)]
check("every line starts with a known subject (device label or LS_ word)", not bad, bad[:5])
check("no line ends with a period or holds an em-dash", not [l for _, l in ls if l.rstrip().endswith(".") or "—" in l or "–" in l], [l for _, l in ls if l.rstrip().endswith(".")][:5])

# levels: the words of the text (title FAIL ERROR) never decide
def level_of(frag):
    return [lv for lv, l in ls if frag in l]
check("the start line is plain", level_of("started") == [" "], level_of("started"))
found = [(lv, l) for lv, l in ls if NAME in l and ("found" in l or "KB" in l or "MB" in l) and "save" not in l.split(NAME)[0]]
check("the cartridge title FAIL ERROR does not turn its found line red", found and all(lv == " " for lv, _ in found), found)
check("a title with the words error and fail: no plain line of the run is a warning or an error by accident", all(lv == " " for lv, l in ls if "found" in l), [x for x in ls if "found" in x[1]])
put_back = [(lv, l) for lv, l in ls if "put back" in l and "could not be put back" not in l]
check("a failed write that went back is one warning", put_back and all(lv == "W" for lv, _ in put_back), put_back)
mix = [(lv, l) for lv, l in ls if "mix" in l]
check("a write that could not go back is an error", mix and all(lv == "E" for lv, _ in mix), mix)
written = [(lv, l) for lv, l in ls if NAME in l and "written" in l and "mix" not in l]
check("a written save is plain", written and all(lv == " " for lv, _ in written), written)

p.terminate()
try: p.wait(10)
except Exception: p.kill()
print("logstyle: %d passed, %d failed" % (passes, len(fails)))
sys.exit(1 if fails else 0)
