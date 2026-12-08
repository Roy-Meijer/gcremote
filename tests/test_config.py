#!/usr/bin/env python3
"""config.ini tests: each case starts its own server. usage: test_config.py <host binary> <parent dir> <a real .dol>"""
import devnames as D
import ftplib, io, os, shutil, socket, subprocess, sys, tempfile, time
BIN, PARENT, DOL = sys.argv[1:4]
PORT = int(os.environ.get("FTP_PORT", "2121"))
passes, fails = 0, []
def check(n, c, d=""):
    global passes
    if c: passes += 1
    else: fails.append(n); print("FAIL", n, repr(d)[:500])

class Server:
    def __init__(self, ini=None, files=None, argv0=None, env=None, settle=2.5):
        self.run = tempfile.mkdtemp(prefix="conf.", dir=PARENT)
        os.makedirs(os.path.join(self.run, "flippyroot", "Apps"))
        os.mkdir(os.path.join(self.run, "sda:"))
        shutil.copy(DOL, os.path.join(self.run, "flippyroot", "Apps", "good.dol"))
        conf = os.path.join(self.run, "flippyroot", ".gcremote")
        if ini is not None or files:
            os.makedirs(conf)
        if ini is not None: open(os.path.join(conf, "config.ini"), "w").write(ini)
        for k, v in (files or {}).items(): open(os.path.join(conf, k), "w").write(v)
        self.log = open(os.path.join(self.run, "server.log"), "wb")
        self.p = subprocess.Popen([argv0 or BIN], executable=BIN, cwd=self.run, stdout=self.log, stderr=subprocess.STDOUT,
                                  env=dict(os.environ, TZ="UTC", LSAN_OPTIONS="suppressions=" + os.path.join(os.path.dirname(BIN), "lsan.supp"), **(env or {})))
        time.sleep(settle)
    def ini(self): return open(os.path.join(self.run, "flippyroot", ".gcremote", "config.ini")).read()
    def text(self): self.log.flush(); return open(os.path.join(self.run, "server.log"), errors="replace").read()
    def stop(self):
        try: self.p.send_signal(15); return self.p.wait(8)
        except subprocess.TimeoutExpired: self.p.kill(); return "killed"
def port_open(p):
    try: socket.create_connection(("127.0.0.1", p), timeout=1).close(); return True
    except OSError: return False
def ftp(user="a", pw="b"):
    f = ftplib.FTP(); f.connect("127.0.0.1", PORT, timeout=20); f.login(user, pw); return f
def smb(cmd, user="gc%gamecube"):
    p = subprocess.run(["smbclient", "-p", str(PORT + 3), "//127.0.0.1/gamecube", "-m", "SMB3", "-U", user, "-c", cmd], capture_output=True, timeout=60)
    return p.returncode, (p.stdout + p.stderr).decode(errors="replace")
def ssh(cmd, pw=None):
    base = ["-p", str(PORT + 1), "-o", "UserKnownHostsFile=/dev/null", "-o", "StrictHostKeyChecking=no", "-o", "PubkeyAuthentication=no", "-o", "LogLevel=ERROR"]
    argv = (["sshpass", "-p", pw, "ssh"] + base + ["-o", "PreferredAuthentications=password"]) if pw else (["ssh"] + base + ["-o", "BatchMode=yes"])
    p = subprocess.run(argv + ["gc@127.0.0.1", cmd], capture_output=True, timeout=60)
    return p.returncode, p.stdout.decode(errors="replace")
# 1. first start: settings from an older build move into config.ini
s = Server(files={"config.txt": "name=cube7\ntimezone=+120 none\n", "ssh_password": "secret77\n"})
ini = s.ini()
check("config.ini made, old name and timezone kept", "name = cube7" in ini and "timezone = +120 none" in ini, ini)
check("old password moved into config.ini", "password = secret77" in ini, ini)
gc = os.path.join(s.run, "flippyroot", ".gcremote")
check("old files removed", not os.path.exists(os.path.join(gc, "config.txt")) and not os.path.exists(os.path.join(gc, "ssh_password")))
example = open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "package", "config-example.ini"), "rb").read()
check("the config-example.ini written at start is the file in package/", open(os.path.join(gc, "config-example.ini"), "rb").read() == example)
check("config.ini explains itself", "[backup]" in ini and "autobackup_saves = on" in ini and "cache_roms = on" in ini and "; before a save is replaced" in ini, ini)
try: ftp("a", "wrong"); check("FTP refuses a wrong password", False)
except ftplib.error_perm as e: check("FTP refuses a wrong password", "530" in str(e), str(e))
try:
    f = ftp("a", "secret77"); f.nlst("/"); f.quit(); check("FTP takes the password", True)
except Exception as e: check("FTP takes the password", False, str(e))
rc, out = ssh("pwd", "wrong")
check("SSH refuses a wrong password", rc != 0 and out.strip() != "/", (rc, out))
rc, out = ssh("pwd", "secret77")
check("SSH takes the password", rc == 0 and out.strip() == "/", (rc, out))
def scp_pw(pw):
    base = ["-O", "-P", str(PORT + 1), "-o", "UserKnownHostsFile=/dev/null", "-o", "StrictHostKeyChecking=no", "-o", "PubkeyAuthentication=no",
            "-o", "PreferredAuthentications=password", "-o", "LogLevel=ERROR"]
    return subprocess.run(["sshpass", "-p", pw, "scp"] + base + ["/etc/hostname", ("gc@127.0.0.1:/" + D.FLIPPY + "/scp_pw.txt")], capture_output=True, timeout=60).returncode
check("scp refuses a wrong password", scp_pw("wrong") != 0 and not os.path.exists(os.path.join(s.run, "flippyroot", "scp_pw.txt")))
check("scp takes the password", scp_pw("secret77") == 0 and os.path.exists(os.path.join(s.run, "flippyroot", "scp_pw.txt")))
rc, out = smb("ls", "gc%secret77")
check("SMB uses the same password", rc == 0, out)
rc, out = ssh("config", "secret77")
check("config shows the file", "[network]" in out and "name = cube7" in out, out[-300:])
rc, out = ssh("config smb.enabled", "secret77")
check("config section.key", out.strip() == "on", out)
check("server ok", s.stop() in (0, -15, "killed"))

# 2. services switched off stay off; config + restart switch them back
ini = "[ftp]\nenabled = off\n[smb]\nenabled = off\n[netbios]\nenabled = off ; comment\n"
s = Server(ini=ini, argv0=(D.FLIPPY + ":/Apps/good.dol"))
check("FTP off: port closed", not port_open(PORT))
check("SMB off: port closed", not port_open(PORT + 3))
check("SSH still on", port_open(PORT + 1))
check("log says which services run", "Services: FTP off, SSH on, SMB off" in s.text(), s.text()[-400:])
rc, out = ssh("status")
check("SSH-only startup reports a network address", rc == 0 and "ip 127.0.0.1" in out, out)
rc, out = ssh("config ftp.enabled on && config smb.enabled on")
ini = s.ini()
check("config writes the file, other lines kept", "[ftp]\nenabled = on" in ini and "[smb]\nenabled = on" in ini and "enabled = off ; comment" in ini, ini)
rc, out = ssh("config network.newkey 5")
check("config adds a missing key in its section", "newkey = 5" in s.ini(), s.ini())
rc, out = ssh("config extra.thing yes")
check("config adds a missing section", "[extra]\nthing = yes" in s.ini(), s.ini())
rc, out = ssh("restart")
check("restart starts gcremote's own file again", "Restarting" in out and s.p.wait(10) == 77 and "FAKE BOOT" in s.text(), (out, s.text()[-300:]))

# 3. memory card settings
def gci(game, name, blocks, seed):
    import struct
    h = bytearray(b"\xff" * 64); h[0:4] = game; h[4:6] = b"01"; h[6] = 0xFF; h[7] = 0x02; h[8:40] = name.ljust(32, b"\0")
    struct.pack_into(">IIHHBBHHHI", h, 0x28, 1, 0x40, 0x5555, 0xAAAA, 0x04, 0, 17, blocks, 0xFFFF, 0x20)
    return bytes(h) + bytes((seed + i) & 0xFF for i in range(blocks * 8192))
s = Server(ini="[memcard]\nreplace = off\n[backup]\nautobackup_saves = off\n")
open(os.path.join(s.run, "mcb.present"), "w").close(); time.sleep(3.5)
f = ftp()
f.nlst("/")
f.storbinary(("STOR /" + D.MEMCARD_B + "/a.gci"), io.BytesIO(gci(b"GCFG", b"cfgsave", 1, 1)))
f.storbinary(("STOR /" + D.MEMCARD_B + "/b.gci"), io.BytesIO(gci(b"GCFG", b"cfgsave", 1, 2)))
saved = io.BytesIO()
f.retrbinary("RETR /" + D.MEMCARD_B + "/01-GCFG-cfgsave.gci", saved.write)
check("old replace = off is ignored", saved.getvalue()[64:] == gci(b"GCFG", b"cfgsave", 1, 2)[64:])
left = [n for n in os.listdir(os.path.join(s.run, "flippyroot", ".gcremote")) if n.startswith("replacing-")]
check("autobackup_saves = off: the temporary copy of the replaced save is gone again", left == [], left)
rc, out = ssh("df")
mc_line = next((line for line in out.splitlines() if line.startswith(D.MEMCARD_B)), "")
check("df reports memory-card space in blocks", rc == 0 and mc_line.split()[1:] == ["251", "blocks", "1", "block", "250", "blocks"], out)
f.delete(("/" + D.MEMCARD_B + "/01-GCFG-cfgsave.gci"))
check("autobackup_saves = off: no backup made", not os.path.exists(os.path.join(s.run, "flippyroot", ".gcremote", "backups")))
f.quit(); s.stop()

# 4. SD read size from config.ini
s = Server(ini="[sdcard]\nsectors = 32\n")
check("SD cards remounted with the read size from config.ini", "Settings: SD cards are read 32 sectors at a time" in s.text() and "fatUnmount sda" in s.text(), s.text()[-400:])
f = ftp(); check("SD card still there after the remount", D.SDCARD_A in f.nlst("/"), f.nlst("/")); f.quit()
s.stop()

# 5. DHCP is still the default, but a missing static address uses the documented preset.
s = Server(ini="[network]\ndhcp = off\n")
check("dhcp off without address: use the static default", "address = 192.168.1.250" in s.ini() and port_open(PORT), s.text()[-300:])
s.stop()

# Short non-empty passwords must remain active after reading config.ini.
s = Server(ini="[security]\npassword = x\n")
try:
    ftp("a", "wrong")
    check("short password still requires authentication", False)
except ftplib.error_perm:
    check("short password still requires authentication", True)
with ftp("a", "x") as f:
    check("one-character password accepted", f.voidcmd("NOOP").startswith("200"))
s.stop()


# an older config.ini that someone edited: the new settings come in with their explanation, old values stay
old = "[network]\nname = cube7\n\n[memcard]\nreplace = off\n\n[ftp]\nenabled = off ; mine\n"
s = Server(ini=old); ini = s.ini()
check("upgrade: the user's values and comments are kept", "name = cube7" in ini and "enabled = off ; mine" in ini and "replace = off" in ini, ini)
check("upgrade: a new setting comes with its explanation", "; store a copy of cartridge ROMs" in ini and "cache_roms = on" in ini, ini)
check("upgrade: said in the log", "new settings added to config.ini" in s.text(), s.text()[-500:])
ex = open(os.path.join(s.run, "flippyroot", ".gcremote", "config-example.ini")).read()
check("config-example.ini shows the current defaults", "autobackup_saves = on" in ex and "[gameboy]" not in ex, ex[:200])
check("config-example.ini has the [screen] modes and margins", "[screen]" in ex and "\nanalog = auto\n" in ex and "\ndigital = 480p\n" in ex and "\nanalog_margin = 5\n" in ex and "\ndigital_margin = 1\n" in ex, ex[-400:])
check("upgrade: a config.ini without [screen] gets the modes and margins", "[screen]" in ini and "\nanalog = auto\n" in ini and "\ndigital_margin = 1\n" in ini, ini)
# Every supported settings key has a TV editor with help.
import re
src = open(os.path.join(os.path.dirname(BIN), "..", "source", "main.c")).read()
table = src.split("static const menu_item menu_items[] = {", 1)[1].split("\n};", 1)[0]
items = re.findall(r'^\s*\{ "[^"]+", "(\w+)", "(\w+)", .+?, MENU_\w+,', table, re.MULTILINE)
exs = ex.split("\n"); cur = None; have = set()
for line in exs:
    m = re.match(r"\[(\w+)\]", line)
    if m: cur = m.group(1)
    m = re.match(r"(\w+)\s*=", line)
    if m and cur: have.add(cur + "." + m.group(1))
tv_keys = [sec + "." + key for sec, key in items]
check("settings page covers exactly the documented keys once", sorted(tv_keys) == sorted(have), (tv_keys, sorted(have)))
s.stop()
s = Server(ini=ini)                                  # started again: nothing more to add
check("upgrade: a second start changes nothing", s.ini() == ini and "new settings added" not in s.text(), s.text()[-300:])
s.stop()
# a margin of the user's own is kept, nothing is added twice to [screen]
own = "[network]\nname = cube7\n\n[screen]\n; mine\nanalog_margin = 10\n"
s = Server(ini=own); ini10 = s.ini()
check("upgrade: analog_margin = 10 stays 10", "\nanalog_margin = 10\n" in ini10 and "analog_margin = 5" not in ini10 and ini10.count("[screen]") == 1 and "; mine" in ini10, ini10)
s.stop()
# a setting the user deleted stays gone: only what is new since the last default is added
s = Server(ini="[network]\nname = cube7\n"); first = s.ini(); s.stop()
trimmed = first.replace("\nsectors = auto\n", "\n")
s = Server(ini=trimmed, files={"config.default": first})
check("a deleted setting is not put back", "\nsectors = " not in s.ini() and "new settings added" not in s.text(), s.text()[-300:])
s.stop()
# an old config.ini that still has fast_driver loads, the key is ignored and not re-added when it is removed from the defaults
s = Server(ini="[network]\nname = cube8\nfast_driver = on\n[security]\npassword = secret55\n")
check("an old fast_driver key is ignored: the program starts and the password still counts", "Network: up" in s.text() and "faster adapter driver" not in s.text() and "password = secret55" in s.ini(), s.text()[-300:])
s.stop()

# a setting that is new since the last default is added, once, with its explanation and without blank lines between
prev = first.replace("cache_roms = on\n", "").replace("; store a copy of cartridge ROMs for faster repeat downloads\n", "").replace(";   Off: read the cartridge again for each download\n", "")
s = Server(ini=prev, files={"config.default": prev + "# marker\n"}); ini = s.ini()
check("a setting new since the last default is added", "cache_roms = on" in ini and "; store a copy of cartridge ROMs" in ini, ini)
check("added next to its neighbours, no blank line between", "\n\ncache_roms" not in ini and "\n\n; store a copy of cartridge ROMs" not in ini, ini)
s.stop()
# a config.ini too big to be read whole is left alone
big = "[network]\nname = cube7\n" + "; filler line to make this file big\n" * 300 + "[ftp]\nenabled = off\n"
s = Server(ini=big)
check("a too big config.ini is not rewritten", s.ini() == big and "too big" in s.text(), s.text()[-300:])
s.stop()
# an untouched older default is replaced by the new default
older = first.replace("cache_roms = on\n", "cache_roms = off\n")
s = Server(ini=older, files={"config.default": older}); ini = s.ini()
check("an unchanged older default becomes the new default", "cache_roms = on" in ini and "autobackup_saves = on" in ini and ini == open(os.path.join(s.run, "flippyroot", ".gcremote", "config.default")).read(), ini[:200])
check("said in the log that it was replaced", "was not changed by anyone" in s.text(), s.text()[-300:])
s.stop()
s = Server(ini=older.replace("name = cube7\n", "name = cube7 ; mine\n"), files={"config.default": older})
check("a customized config keeps ROM caching off", "cache_roms = off" in s.ini() and "name = cube7 ; mine" in s.ini(), s.ini())
s.stop()

# an old config.ini that still has [telnet] loads without trouble; the key is ignored and not added again
s = Server(ini="[telnet]\nenabled = off\n[ftp]\nenabled = on\n")
f = ftp(); f.nlst("/")
check("an old [telnet] section is ignored", D.FLIPPY in f.nlst("/") and "Services: FTP on, SSH on, SMB on" in s.text(), s.text()[-300:])
ini = s.ini()
check("and kept as it is, not added to anything", ini.count("[telnet]") == 1 and "telnet = " not in ini, ini)
f.quit(); s.stop()

# no network at the start: it keeps trying every second and then comes up as usual
s = Server(env={"GCREMOTE_TEST_NET_FAIL": "3"}, settle=1.2)
check("no network yet: not up, but still running", not port_open(PORT) and s.p.poll() is None)
time.sleep(4)
f = ftp(); f.nlst("/")
check("the network came up after the retries: FTP answers", D.FLIPPY in f.nlst("/"))
t = s.text()
check("the log says it waited and then came up", "Looking for a network adapter" in t and "Network: up" in t, t[-400:])
check("the network is really set up: the address is not empty (if_config is called once, a second call would return 0 without setting anything up)",
      "Network: up, address 127.0.0.1, gateway 127.0.0.1" in t, t[-400:])
check("the services started once", t.count("FTP: ready for clients") == 1 and t.count("Services: FTP") == 1, t[-400:])
f.quit(); s.stop()

# config.ini is replaced as a whole: .new written and compared, the old one kept as .bak
s = Server(ini="[security]\npassword = secret77\n[clock]\nsync = on\n")
gc = os.path.join(s.run, "flippyroot", ".gcremote")
before = open(os.path.join(gc, "config.ini")).read()
rc, out = ssh("config clock.sync off", "secret77")
check("a setting is changed in config.ini", "sync = off" in s.ini() and "password = secret77" in s.ini(), s.ini())
check("the file before it is kept as config.ini.bak, no .new is left", open(os.path.join(gc, "config.ini.bak")).read() == before and not os.path.exists(os.path.join(gc, "config.ini.new")),
      os.listdir(gc))
after = s.ini()
os.mkdir(os.path.join(gc, "config.ini.new")); open(os.path.join(gc, "config.ini.new", "x"), "w").write("in the way")
rc, out = ssh("config clock.sync on", "secret77")
check("a write that cannot even start leaves config.ini as it was", "could not save" in out and s.ini() == after, (out, s.ini()))
shutil.rmtree(os.path.join(gc, "config.ini.new"))
rc, out = ssh("config security.password newpw1", "secret77")
check("every other config change goes through the same safe write", "password = newpw1" in s.ini() and open(os.path.join(gc, "config.ini.bak")).read() == after, (out, s.ini()))
s.stop()

# a start that finds config.ini empty (a reset in the middle of an old-style write) takes the .bak: the password is not lost
s = Server(ini="", files={"config.ini.bak": "[security]\npassword = secret77\n[ftp]\nenabled = on\n"})
check("empty config.ini: restored from config.ini.bak, the password is still there", "restored from config.ini.bak" in s.text() and "password = secret77" in s.ini(), (s.text()[-400:], s.ini()[:200]))
rc, out = ssh("pwd", "secret77")
check("... and it is the password that is asked", rc == 0 and out.strip() == "/", (rc, out))
try: ftp("a", "wrong"); check("... FTP is not open", False)
except ftplib.error_perm: check("... FTP is not open", True)
s.stop()

# config.ini missing but a complete .new (the old file was already renamed away): the .new is the newest
s = Server(files={"config.ini.new": "[security]\npassword = secret88\n", "config.ini.bak": "[security]\npassword = secret77\n"})
check("missing config.ini: restored from config.ini.new", "restored from config.ini.new" in s.text() and "password = secret88" in s.ini(), (s.text()[-400:], s.ini()[:200]))
s.stop()

# config.ini deleted by the user (no .new): never brought back from the .bak (the old password)
s = Server(files={"config.ini.bak": "[security]\npassword = secret77\n"})
check("missing config.ini without a .new: not restored from the .bak", "restored from" not in s.text() and "secret77" not in s.ini() and "nothing to restore" in s.text(), (s.text()[-400:], s.ini()[:200]))
s.stop()

# an empty config.ini with both: the .new is newer than the .bak; the log names it
s = Server(ini="", files={"config.ini.new": "[security]\npassword = secret88\n", "config.ini.bak": "[security]\npassword = secret77\n"})
check("empty config.ini with .new and .bak: the .new is used", "restored from config.ini.new" in s.text() and "password = secret88" in s.ini(), (s.text()[-400:], s.ini()[:200]))
s.stop()

# a .new beside a good config.ini is stale (a crash before the replace finished): removed at start, never used later
s = Server(ini="[ftp]\nenabled = on\n", files={"config.ini.new": "[security]\npassword = stale99\n", "config.ini.bak": "[security]\npassword = secret77\n"})
gcd = os.path.join(s.run, "flippyroot", ".gcremote")
check("a stale config.ini.new next to a good config.ini is removed", not os.path.exists(os.path.join(gcd, "config.ini.new")) and "leftover config.ini.new" in s.text(), (os.listdir(gcd), s.text()[-300:]))
check("... config.ini is untouched, the stale password is not in it", "stale99" not in s.ini() and "enabled = on" in s.ini(), s.ini()[:200])
s.stop()

# a half written .new (no final newline) with config.ini deleted: not used, the defaults come, no stale password
s = Server(files={"config.ini.new": "[security]\npassword = stale9"})
check("missing config.ini with a cut-off .new: not used", "cut off" in s.text() and "stale9" not in s.ini() and "nothing to restore" in s.text(), (s.text()[-400:], s.ini()[:200]))
s.stop()

# an empty config.ini with a cut-off .new: the .bak is the next best
s = Server(ini="", files={"config.ini.new": "[security]\npassword = stale9", "config.ini.bak": "[security]\npassword = secret77\n"})
check("empty config.ini with a cut-off .new: restored from the .bak", "restored from config.ini.bak" in s.text() and "password = secret77" in s.ini(), (s.text()[-400:], s.ini()[:200]))
s.stop()

print("\nconfig: %d passed, %d failed" % (passes, len(fails)))
for n in fails: print("  FAILED:", n)
sys.exit(1 if fails else 0)
