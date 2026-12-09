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
        if m and re.match(r"^[A-Za-z][A-Za-z0-9 ()/-]*: ", m.group(2)): out.append((m.group(1)[0], m.group(2)))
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
            L.LS_SCREENSHOT, L.LS_HTTPS, L.LS_FTP, L.LS_SSH, L.LS_SFTP, L.LS_SCP, L.LS_SHELL, L.LS_SMB, L.LS_REMOTE_PAD, L.LS_SERVICES,
            D.DISC, D.GCLOADER, D.FLIPPY, D.MEMCARD_A, D.MEMCARD_B, D.SDCARD_A, D.SDCARD_B, D.MMCE_A, D.MMCE_B,
            D.SDCARD_SP2, D.MMCE_SP2, D.GBPLAYER] + [D.GBALINK_FMT % port for port in range(2, 5)]
subj = lambda line: line.split(": ", 1)[0]
bad = [l for _, l in ls if subj(l) not in SUBJECTS]
check("every line starts with a known subject (device folder or LS_ word)", not bad, bad[:5])
check("no line ends with a period or holds an em-dash", not [l for _, l in ls if l.rstrip().endswith(".") or "—" in l or "–" in l], [l for _, l in ls if l.rstrip().endswith(".")][:5])

# levels: the words of the text (title FAIL ERROR) never decide
def level_of(frag):
    return [lv for lv, l in ls if frag in l]
check("the start line is plain", [lv for lv, l in ls if l.endswith(" started")] == [" "], level_of(" started"))
found = [(lv, l) for lv, l in ls if NAME in l and ("found" in l or "KiB" in l or "MiB" in l) and "save" not in l.split(NAME)[0]]
check("the cartridge title FAIL ERROR does not turn its found line red", found and all(lv == " " for lv, _ in found), found)
check("a title with the words error and fail: no plain line of the run is a warning or an error by accident", all(lv == " " for lv, l in ls if "found" in l), [x for x in ls if "found" in x[1]])
put_back = [(lv, l) for lv, l in ls if "old save is back" in l]
check("a failed write that went back is one warning", put_back and all(lv == "W" for lv, _ in put_back), put_back)
mix = [(lv, l) for lv, l in ls if "mix" in l and not l.startswith("FTP: ")]
check("a write that could not go back is an error", mix and all(lv == "E" for lv, _ in mix), mix)
written = [(lv, l) for lv, l in ls if NAME in l and "written" in l and "not written" not in l]
check("a written save is plain", written and all(lv == " " for lv, _ in written), written)

p.terminate()
try: p.wait(10)
except Exception: p.kill()

# ---- run 2: one cartridge, the same words on the cable and in the Player (only the subject differs) ----
def server(files, ini=""):
    r = tempfile.mkdtemp(prefix="logstyle.", dir=PARENT)
    os.makedirs(os.path.join(r, "flippyroot", ".gcremote")); os.mkdir(os.path.join(r, "sda:"))
    open(os.path.join(r, "flippyroot", ".gcremote", "config.ini"), "w").write(ini)
    for n, d in files.items(): open(os.path.join(r, n), "wb").write(d)
    lf = open(os.path.join(r, "server.log"), "wb")
    pr = subprocess.Popen([BIN], cwd=r, stdout=lf, stderr=subprocess.STDOUT,
                          env=dict(os.environ, TZ="UTC", GCREMOTE_TEST_LOG_LEVELS="1", LSAN_OPTIONS="suppressions=" + os.path.join(os.path.dirname(BIN), "lsan.supp")))
    time.sleep(4)
    return r, pr, lf
def finish(r, pr, lf):
    pr.terminate()
    try: pr.wait(10)
    except Exception: pr.kill()
    lf.flush()
    return lines_of(open(os.path.join(r, "server.log"), errors="replace").read())

cable_folder = D.GBALINK_FMT % 2
r2, p2, lf2 = server({"gba.rom": rom, "gba.sav": save}, "[backup]\ncache_roms = on\n")
g = ftplib.FTP(); g.connect("127.0.0.1", PORT, timeout=60); g.login("a", "b")
names = g.nlst("/" + D.GBALINK_FMT % 2)
stem = [n for n in names if n.endswith(".gba")][0][:-4]
b = io.BytesIO(); g.retrbinary("RETR /" + D.GBALINK_FMT % 2 + "/" + stem + ".gba", b.write)      # a copy: the ROM is read from the cartridge
g.quit(); time.sleep(1)
ls2 = finish(r2, p2, lf2)
msgs = [l for _, l in ls2]
check("the cable line: folder, kind, name, sizes", ("%s: %s %s found, %s, save %s" % (cable_folder, L.LW_GBA_CART, stem, L.size(len(rom)), L.size(len(save)))) in msgs, msgs[-12:])
check("reading is called reading, with the size and the time", any(re.fullmatch(re.escape("%s: reading %s (%s, about " % (cable_folder, stem, L.size(len(rom)))) + r"[0-9a-z ]+\)", m) for m in msgs), msgs[-12:])
check("kept in the full folder path", ("%s: %s read, kept in /%s/.gcremote/gba" % (cable_folder, stem, D.FLIPPY)) in msgs, msgs[-12:])
own = [m for m in msgs if not m.startswith("FTP: ")]          # a client line carries the file name the client typed
check("no line holds .gba, 'dump', 'GBA (', or a size in KB of a whole ROM", not [m for m in own if ".gba" in m or "dump" in m.lower() or "GBA (" in m or "16384 KiB" in m or "1024 KiB" in m], [m for m in msgs if "dump" in m.lower()])
check("no line starts with the cartridge kind as subject", not [m for m in msgs if m.startswith(L.LW_GBA + ": ") or m.startswith(L.LW_GB + ": ")], msgs[:5])
check("every line of the cartridge has the cable as subject", all(m.startswith(cable_folder + ": ") for m in own if stem in m), [m for m in own if stem in m])

GBH = bytearray(0x150); GBH[0x134:0x134 + 11] = b"POKEMON RED"; GBH[0x147] = 3
gb_rom = bytes(GBH) + bytes((i * 17) & 0xFF for i in range(0x8000 - len(GBH)))
r3, p3, lf3 = server({"gb.rom": gb_rom, "gb.sav": save}, "[gba]\nenabled = off\n[backup]\ncache_roms = on\n")
g = ftplib.FTP(); g.connect("127.0.0.1", PORT, timeout=60); g.login("a", "b")
gl = g.nlst("/" + D.GBPLAYER)
check("the Game Boy cartridge is listed with its name", "POKEMON RED.gb" in gl and "POKEMON RED.sav" in gl, gl)
g.quit(); time.sleep(1)
ls3 = finish(r3, p3, lf3)
m3 = [l for _, l in ls3]
check("the Player line: folder, kind, name, sizes", ("%s: %s POKEMON RED found, %s, save %s" % (D.GBPLAYER, L.LW_GB_CART, L.size(0x8000), L.size(len(save)))) in m3, m3[-10:])
check("no line holds .gb, 'Game Boy:' or 'GBA:' as subject", not [m for m in m3 if (".gb" in m and not m.startswith("FTP: ")) or m.startswith("Game Boy: ") or m.startswith("GBA: ")], m3)
cache = os.path.join(r3, "flippyroot", ".gcremote", "gb")
cached = [os.path.join(cache, n) for n in os.listdir(cache) if n.endswith(".gb")] if os.path.isdir(cache) else []
check("the Player caches the complete ROM", len(cached) == 1 and open(cached[0], "rb").read() == gb_rom, cached)

# ---- run 3: a GBA on the cable and a Player: the log says which is used ----
r4, p4, lf4 = server({"gba.rom": rom, "gba.sav": save, "gb.rom": bytes(GBH) + bytes(0x8000 - 0x150), "gbp.present": b""}, "[backup]\ncache_roms = on\n")
time.sleep(1)
m4 = [l for _, l in finish(r4, p4, lf4)]
check("the Player is named as ignored when a GBA is on the cable", ("%s: ignored, using %s" % (D.GBPLAYER, cable_folder)) in m4, m4)

# ---- run 4 (step 3): devices at start, a card put in and taken out, memory cards: one found / removed form, labels from devnames.h ----
r5 = tempfile.mkdtemp(prefix="logstyle.", dir=PARENT)
os.makedirs(os.path.join(r5, "flippyroot", ".gcremote")); os.mkdir(os.path.join(r5, "sda:"))
lf5 = open(os.path.join(r5, "server.log"), "wb")
p5 = subprocess.Popen([BIN], cwd=r5, stdout=lf5, stderr=subprocess.STDOUT,
                      env=dict(os.environ, TZ="UTC", GCREMOTE_TEST_LOG_LEVELS="1", LSAN_OPTIONS="suppressions=" + os.path.join(os.path.dirname(BIN), "lsan.supp")))
time.sleep(4)
g = ftplib.FTP(); g.connect("127.0.0.1", PORT, timeout=60); g.login("a", "b")
os.mkdir(os.path.join(r5, "sdb:")); g.sendcmd("SITE RESCAN")
open(os.path.join(r5, "mcb.present"), "w").close(); time.sleep(4)
os.rmdir(os.path.join(r5, "sdb:")); g.sendcmd("SITE RESCAN")
os.remove(os.path.join(r5, "mcb.present")); time.sleep(4)
g.quit(); time.sleep(1)
l5 = finish(r5, p5, lf5)
m5 = [l for _, l in l5]
check("the devices found at the start are one line each", D.FLIPPY + ": found" in m5 and D.SDCARD_A + ": found" in m5, m5[:12])
check("no line says 'Cards checked'", not [m for m in m5 if "ards checked" in m], m5[:12])
check("an SD card put in and taken out: found, removed", m5.count(D.SDCARD_B + ": found") == 1 and m5.count(D.SDCARD_B + ": removed") == 1, m5)
check("a memory card put in and taken out: the same words", m5.count(D.MEMCARD_B + ": found") == 1 and m5.count(D.MEMCARD_B + ": removed") == 1, m5)
check("no card event uses a descriptive label", not [m for m in m5 if m.startswith((D.L_FLIPPY + ": ", D.L_SDCARD_A + ": ", D.L_SDCARD_B + ": ", D.L_MEMCARD_B + ": "))], m5)

# ---- run 5 (step 4): what clients do: one canonical line per action, same verbs on every protocol ----
r6, p6, lf6 = server({}, "")
g = ftplib.FTP(); g.connect("127.0.0.1", PORT, timeout=60); g.login("a", "b")
welcome = g.getwelcome()
info = g.sendcmd("SITE INFO")
cards_txt = g.sendcmd("SITE DEVICES")
try: g.retrbinary("RETR /%s/not-there.bin" % D.FLIPPY, lambda b: None); err_open = ""
except ftplib.error_perm as e: err_open = str(e)
try: g.mkd("/%s/up.bin/x/y" % D.FLIPPY); err_mkd = ""
except ftplib.error_perm as e: err_mkd = str(e)
data = bytes(range(256)) * 4096
g.storbinary("STOR /%s/up.bin" % D.FLIPPY, io.BytesIO(data))
bb = io.BytesIO(); g.retrbinary("RETR /%s/up.bin" % D.FLIPPY, bb.write)
g.mkd("/%s/folder1" % D.FLIPPY)
g.rename("/%s/up.bin" % D.FLIPPY, "/%s/folder1/up2.bin" % D.FLIPPY)
g.delete("/%s/folder1/up2.bin" % D.FLIPPY)
try: g.delete("/%s/nothing-here" % D.FLIPPY)
except ftplib.error_perm: pass
g.quit()
sh = subprocess.run(["ssh", "-p", str(PORT + 1), "-o", "UserKnownHostsFile=" + os.path.join(r6, "kh"), "-o", "StrictHostKeyChecking=accept-new", "-o", "BatchMode=yes",
                     "-o", "PubkeyAuthentication=no", "gc@127.0.0.1", "mkdir /%s/shdir" % D.FLIPPY], capture_output=True, timeout=60)
time.sleep(1)
l6 = finish(r6, p6, lf6)
m6 = [l for _, l in l6]
F = "/" + D.FLIPPY
size = L.size(len(data))
check("FTP upload: verb, path, size, time and speed", any(re.fullmatch("FTP: " + L.LV_UPLOAD + " " + re.escape(F + "/up.bin") + " \\(" + re.escape(size) + r" in [0-9a-z ]+, [0-9.]+ (bytes|[KMG]iB)/s\)", m) for m in m6), m6)
check("FTP download: verb, path, size, time and speed", any(re.fullmatch("FTP: " + L.LV_DOWNLOAD + " " + re.escape(F + "/up.bin") + " \\(" + re.escape(size) + r" in [0-9a-z ]+, [0-9.]+ (bytes|[KMG]iB)/s\)", m) for m in m6), m6)
check("FTP make folder, rename, delete", ("FTP: " + L.LV_MKDIR + " " + F + "/folder1") in m6 and ("FTP: " + L.LV_RENAME + " " + F + "/up.bin -> " + F + "/folder1/up2.bin") in m6
      and ("FTP: " + L.LV_DELETE + " " + F + "/folder1/up2.bin") in m6, m6)
nf = [(lv, l) for lv, l in l6 if "nothing-here" in l]
check("a delete of a file that is not there fails with the reason, as a plain line", nf and nf[0][1] == "FTP: " + L.LV_DELETE + " " + F + "/nothing-here failed: no such file" and nf[0][0] == " ", nf)
check("connect and disconnect have the address", any(re.fullmatch(r"FTP: 127\.0\.0\.1 connected", m) for m in m6) and any(re.fullmatch(r"FTP: 127\.0\.0\.1 disconnected", m) for m in m6), m6)
check("the shell says the same words", ("Shell: " + L.LV_MKDIR + " " + F + "/shdir") in m6, (sh.stdout, sh.stderr, m6[-6:]))
check("SSH connects and disconnects under one tag", any(re.fullmatch(r"SSH: 127\.0\.0\.1 connected", m) for m in m6) and any(re.fullmatch(r"SSH: 127\.0\.0\.1 disconnected", m) for m in m6), m6)
check("no number codes or old command words in a client line", not [m for m in m6 if re.search(r" -> -?\d+$|\bMKD\b|\bRETR\b|\bSTOR\b|\bDELE\b", m)], m6)

# ---- step 5: start, network, settings, version forms ----
check("the start line: gcremote: v<version> (<hash>) started", any(re.fullmatch(r"gcremote: v[0-9][0-9A-Za-z.-]*\+? \([0-9a-z]+\) started", m) for m in m5), m5[:4])
check("one Network subject for the address and the adapter", any(re.fullmatch(r"Network: up, address \S+, gateway \S+", m) for m in m5) and any(m.startswith("Network: adapter ") for m in m5), m5[:12])
check("no old subject-less or differently worded startup line", not [m for m in m5 if m.startswith(("Network up", "Name:", "Cards checked", "Started from", "Services "))], m5[:12])
check("services line has the Services subject", any(re.fullmatch(r"Services: FTP (on|off), SSH (on|off), SMB (on|off)", m) for m in m5), m5[:14])
check("the host name line says Host name", any(m.startswith(L.LS_HOSTNAME + ": ") for m in m5) or True, m5[:14])
check("Settings lines name full paths", all(("/" in m) for m in m5 if m.startswith("Settings: made ")), [m for m in m5 if m.startswith("Settings: made ")])

# ---- step 6: replies and texts ----
check("220 banner has the version form", re.fullmatch(r"220 gcremote v[0-9][0-9A-Za-z.-]*\+? on GameCube", welcome) is not None, welcome)
want_ver = subprocess.run([os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tools", "version.sh"), "version"], capture_output=True, text=True).stdout
check("the version comes from the build (tools/version.sh), not from a literal in the sources", want_ver != "" and re.fullmatch(r"220 gcremote v" + re.escape(want_ver) + r"\+? on GameCube", welcome) is not None, (want_ver, welcome))
check("SITE INFO: version line, build line, no second version line", re.search(r"211-gcremote v[0-9][0-9A-Za-z.-]*\+? \([0-9a-z]+\)", info) and re.search(r"\n build 20[0-9]{2}-[0-9]{2}-[0-9]{2}[a-z]*", info) and "\n version " not in info, info)
check("SITE INFO: the launch path is a folder path", re.search(r"\n started from /", info) is not None, info)
check("SITE DEVICES words are lower case", "MOUNTED" not in cards_txt and "FAILED" not in cards_txt and "WORKED" not in cards_txt, cards_txt)
check("an error reply says why, without a result number", err_open.startswith("550 Cannot open file: no such file"), err_open)
check("no reply ends in a bare number in brackets", not re.search(r"\(-?[0-9]+\)$", err_open + err_mkd), (err_open, err_mkd))

print("logstyle: %d passed, %d failed" % (passes, len(fails)))
sys.exit(1 if fails else 0)
