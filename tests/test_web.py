#!/usr/bin/env python3
"""wget and update tests against local HTTP/HTTPS servers. usage: test_web.py <host binary> <parent dir> <a real .dol>"""
import devnames as D
import hashlib, http.server, io, json, os, random, re, shutil, socketserver, ssl, subprocess, sys, tempfile, threading, time, zipfile
BIN, PARENT, DOL = sys.argv[1:4]
PORT = int(os.environ.get("FTP_PORT", "2121"))
HTTP, HTTPS, BADTLS = PORT + 40, PORT + 41, PORT + 42
passes, fails = 0, []
def check(n, c, d=""):
    global passes
    if c: passes += 1
    else: fails.append(n); print("FAIL", n, repr(d)[:500])

W = tempfile.mkdtemp(prefix="web.", dir=PARENT)
def openssl(*a): subprocess.run(["openssl"] + list(a), cwd=W, capture_output=True, check=True)
for ca in ("ca", "badca"):
    openssl("req", "-x509", "-newkey", "rsa:2048", "-nodes", "-keyout", ca + ".key", "-out", ca + ".pem", "-days", "3", "-subj", "/CN=gcremote test " + ca)
for name, ca in (("srv", "ca"), ("bad", "badca")):
    openssl("req", "-newkey", "rsa:2048", "-nodes", "-keyout", name + ".key", "-out", name + ".csr", "-subj", "/CN=localhost")
    open(os.path.join(W, name + ".ext"), "w").write("subjectAltName=DNS:localhost\n")
    openssl("x509", "-req", "-in", name + ".csr", "-CA", ca + ".pem", "-CAkey", ca + ".key", "-CAcreateserial", "-out", name + ".pem", "-days", "2", "-extfile", name + ".ext")

blob = random.Random(9).randbytes(3_000_000)
dol = open(DOL, "rb").read()
newdol = bytearray(dol); newdol[-1] ^= 0xFF; newdol = bytes(newdol)          # a different, still valid DOL
digest = {"good": hashlib.sha256(newdol).hexdigest()}
data = random.Random(4).randbytes(200_000)
def mkzip(top, readme, extra=()):
    b = io.BytesIO()
    with zipfile.ZipFile(b, "w") as z:
        if top: z.writestr(top + "/", b"")
        z.writestr(top + "/README.md" if top else "README.md", readme, compress_type=zipfile.ZIP_DEFLATED)
        z.writestr((top + "/" if top else "") + "bin/data.bin", data, compress_type=zipfile.ZIP_STORED)
        z.writestr((top + "/" if top else "") + "sub/dir/x.txt", b"deep\n" * 1000, compress_type=zipfile.ZIP_DEFLATED)
        for n, d in extra: z.writestr(n, d)
    return b.getvalue()
hits = {"api": 0}                                                            # how often the release API was asked
signed_path = "/dl/signed.dol?token=" + "a" * 860 + "&signature=complete"

class H(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    def log_message(self, *a): pass
    def send(self, code, body, headers=()):
        self.send_response(code)
        for k, v in headers: self.send_header(k, v)
        self.send_header("Content-Length", str(len(body))); self.end_headers(); self.wfile.write(body)
    def do_GET(self):
        p = self.path
        if p == "/file.bin": self.send(200, blob)
        elif p == "/redirect": self.send(302, b"", [("Location", "/file.bin")])
        elif p == "/chunked":
            self.send_response(200); self.send_header("Transfer-Encoding", "chunked"); self.end_headers()
            for k in range(0, len(blob), 70000):
                part = blob[k:k + 70000]; self.wfile.write(b"%x\r\n" % len(part) + part + b"\r\n")
            self.wfile.write(b"0\r\n\r\n")
        elif p == "/nolen":
            self.send_response(200); self.send_header("Connection", "close"); self.end_headers(); self.wfile.write(blob[:100000]); self.close_connection = True
        elif p == "/api/latest":
            hits["api"] += 1
            # shaped like GitHub's: a nested "uploader" object comes before the digest and the download URL
            up = {"login": "Roy-Meijer", "id": 1, "type": "User", "site_admin": False}
            asset = {"url": "https://api.github.com/repos/o/r/releases/assets/2", "id": 2, "name": "gcremote.dol", "label": None, "uploader": up,
                     "content_type": "application/octet-stream", "state": "uploaded", "size": len(newdol), "digest": "sha256:" + digest["good"],
                     "download_count": 0, "browser_download_url": "https://localhost:%d/dl/gcremote.dol" % HTTPS}
            if digest.get("omit"): del asset["digest"]
            zipa = {"name": "gcremote.zip", "uploader": up, "digest": "sha256:" + "1" * 64, "browser_download_url": "x"}
            self.send(200, json.dumps({"tag_name": digest.get("tag", "v9.9.9"), "author": up, "assets": [zipa, asset]}, indent=2).encode())
        elif p == "/api/404": self.send(404, b'{"message":"Not Found"}')
        elif p == "/api/403": self.send(403, b'{"message":"rate limit exceeded"}')
        elif p == "/api/500": self.send(500, b"oops")
        elif p == "/api/empty": self.send(200, b'{"message":"no release here"}')
        elif p == "/dl/gcremote.dol":
            self.send(302, b"", [("Location", "https://localhost:%d%s" % (HTTPS, signed_path))])
        elif p.startswith("/dl/signed.dol?"):
            if p == signed_path: self.send(200, newdol)
            else: self.send(618, b"invalid signature")
        elif p == "/long-redirect":
            self.send(302, b"", [("Location", "/file.bin?token=" + "a" * 3000)])
        elif p == "/test.zip": self.send(200, mkzip("", b"plain zip\n"))
        elif p == "/evil.zip": self.send(200, mkzip("", b"ok\n", [("../evil.txt", b"x"), ("sub/../../evil2.txt", b"x")]))
        else: self.send(404, b"nope")

class TS(socketserver.ThreadingMixIn, http.server.HTTPServer): daemon_threads = True
def serve(port, cert=None):
    s = TS(("127.0.0.1", port), H)
    if cert:
        ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER); ctx.load_cert_chain(os.path.join(W, cert + ".pem"), os.path.join(W, cert + ".key"))
        s.socket = ctx.wrap_socket(s.socket, server_side=True)
    threading.Thread(target=s.serve_forever, daemon=True).start()
serve(HTTP); serve(HTTPS, "srv"); serve(BADTLS, "bad")

class Server:
    def __init__(self, argv0, run=None, env=None, ini=None):
        self.run = run or tempfile.mkdtemp(prefix="websrv.", dir=PARENT)
        os.makedirs(os.path.join(self.run, "flippyroot", "apps", "gcremote"), exist_ok=True)
        os.makedirs(os.path.join(self.run, "flippyroot", ".gcremote"), exist_ok=True)
        os.makedirs(os.path.join(self.run, "sda:"), exist_ok=True)
        shutil.copy(os.path.join(W, "ca.pem"), os.path.join(self.run, "flippyroot", ".gcremote", "cacert.pem"))
        if ini is not None: open(os.path.join(self.run, "flippyroot", ".gcremote", "config.ini"), "w").write(ini)
        e = dict(os.environ, TZ="UTC", GCREMOTE_TEST_UPDATE_API="https://localhost:%d/api/latest" % HTTPS,
                 LSAN_OPTIONS="suppressions=" + os.path.join(os.path.dirname(BIN), "lsan.supp"))
        e.update(env or {})
        self.log = open(os.path.join(self.run, "server.log"), "ab")
        self.p = subprocess.Popen([argv0], executable=BIN, cwd=self.run, stdout=self.log, stderr=subprocess.STDOUT, env=e)
        time.sleep(2.5)
    def stop(self):
        if self.p.poll() is None:
            self.p.send_signal(15)
            try: self.p.wait(8)
            except subprocess.TimeoutExpired: self.p.kill()
        t = open(os.path.join(self.run, "server.log"), errors="replace").read()
        check("server clean", "Sanitizer" not in t and "runtime error" not in t, t[-500:])
def ssh(cmd):
    p = subprocess.run(["ssh", "-p", str(PORT + 1), "-o", "UserKnownHostsFile=/dev/null", "-o", "StrictHostKeyChecking=no", "-o", "LogLevel=ERROR",
                        "-o", "BatchMode=yes", "-o", "PubkeyAuthentication=no", "gc@127.0.0.1", cmd], capture_output=True, timeout=120)
    return p.stdout.decode(errors="replace") + p.stderr.decode(errors="replace")

s = Server((D.FLIPPY + ":/apps/gcremote/default.dol"))
fl = lambda *p: os.path.join(s.run, "flippyroot", *p)
rd = lambda *p: open(fl(*p), "rb").read() if os.path.exists(fl(*p)) else None
out = ssh(("cd /" + D.FLIPPY + " && wget -q http://localhost:%d/file.bin") % HTTP)
check("wget http, name from the address", rd("file.bin") == blob, out)
out = ssh(("cd /" + D.FLIPPY + " && wget http://localhost:%d/file.bin") % HTTP)
check("wget will not overwrite without -O", "exists" in out and rd("file.bin") == blob, out)
out = ssh(("wget -q https://localhost:%d/file.bin -O /" + D.FLIPPY + "/tls.bin") % HTTPS)
check("wget https with a trusted certificate", rd("tls.bin") == blob, out)
out = ssh(("wget -q https://localhost:%d/redirect -O /" + D.FLIPPY + "/redir.bin") % HTTPS)
check("wget follows a redirect", rd("redir.bin") == blob, out)
out = ssh(("wget -q https://localhost:%d/long-redirect -O /" + D.FLIPPY + "/too-long.bin") % HTTPS)
check("wget reports an oversized redirect instead of following a truncated URL",
      "redirect URL is too long" in out and rd("too-long.bin") is None, out)
out = ssh(("wget -q https://localhost:%d/chunked -O /" + D.FLIPPY + "/chunked.bin") % HTTPS)
check("wget chunked transfer", rd("chunked.bin") == blob, out)
out = ssh(("wget -q http://localhost:%d/nolen -O /" + D.FLIPPY + "/nolen.bin") % HTTP)
check("wget without a length (until the end)", rd("nolen.bin") == blob[:100000], out)
out = ssh(("wget -q https://localhost:%d/missing -O /" + D.FLIPPY + "/missing.bin") % HTTPS)
check("wget reports a 404 and keeps no file", "404" in out and rd("missing.bin") is None, out)
out = ssh(("wget -q https://localhost:%d/file.bin -O /" + D.FLIPPY + "/bad.bin") % BADTLS)
check("wget refuses an untrusted certificate", "unknown authority" in out and rd("bad.bin") is None, out)
out = ssh(("wget -q http://localhost:1/x -O /" + D.FLIPPY + "/x.bin"))
check("wget reports a refused connection", "cannot connect" in out, out)

# unzip and zip
out = ssh(("wget -q https://localhost:%d/test.zip -O /" + D.FLIPPY + "/test.zip && unzip /" + D.FLIPPY + "/test.zip -d /" + D.FLIPPY + "/unz") % HTTPS)
check("unzip -d (stored and deflated entries, folders)", rd("unz", "README.md") == b"plain zip\n" and rd("unz", "bin", "data.bin") == data
      and rd("unz", "sub", "dir", "x.txt") == b"deep\n" * 1000 and "3 files" in out, out)
out = ssh(("wget -q https://localhost:%d/evil.zip -O /" + D.FLIPPY + "/evil.zip && unzip /" + D.FLIPPY + "/evil.zip -d /" + D.FLIPPY + "/ev") % HTTPS)
check("unzip skips names that would leave the folder", rd("ev", "README.md") == b"ok\n" and not os.path.exists(fl("evil.txt"))
      and not os.path.exists(fl("evil2.txt")) and "2 entries skipped" in out, out)
out = ssh(("cd /" + D.FLIPPY + " && zip -r packed.zip unz && zip nodir.zip unz"))
try:
    z = zipfile.ZipFile(fl("packed.zip")); bad = z.testzip()
    names = sorted(z.namelist())
    check("zip -r makes an archive any tool reads", bad is None and z.read("unz/bin/data.bin") == data and z.read("unz/README.md") == b"plain zip\n"
          and "unz/sub/dir/x.txt" in names and "unz/sub/" in names, (bad, names, out))
except Exception as e:
    check("zip -r makes an archive any tool reads", False, (str(e), out))
check("zip of a folder without -r is refused", "use -r" in out, out)
out = ssh(("cd /" + D.FLIPPY + " && unzip packed.zip -d roundtrip"))
check("zip, then unzip on the console gives the same files", rd("roundtrip", "unz", "bin", "data.bin") == data and rd("roundtrip", "unz", "sub", "dir", "x.txt") == b"deep\n" * 1000, out)

out = ssh("update")
check("update shows the newer release", "v9.9.9 (newer)" in out and "update install" in out, out)
digest["good"] = "0" * 64
out = ssh("update install")
check("a download with the wrong checksum is not installed", "checksum" in out and rd("apps", "gcremote", "default-next.dol") is None, out)
digest["good"] = hashlib.sha256(newdol).hexdigest()
open(fl("apps", "gcremote", "default.dol"), "wb").write(dol)
out = ssh("update install")
code = s.p.wait(10) if s.p.poll() is None else s.p.returncode
check("update install follows a long signed redirect, saves the new build and starts it",
      rd("apps", "gcremote", "default-next.dol") == newdol and code == 77, (out, code))
check("the old file stays until the new one has run", rd("apps", "gcremote", "default.dol") == dol)
check("the update note is saved", os.path.exists(fl(".gcremote", "update")))
s.stop()

s2 = Server((D.FLIPPY + ":/apps/gcremote/default-next.dol"), run=s.run, env={"GCREMOTE_TEST_PROMOTE_MS": "1500"})
time.sleep(3)
check("the new build replaces the old file after running a while", rd("apps", "gcremote", "default.dol") == newdol and not os.path.exists(fl(".gcremote", "update")))
check("no .new or .old file is left after the replacement", rd("apps", "gcremote", "default.dol.new") is None and rd("apps", "gcremote", "default.dol.old") is None)
s2.stop()
# a file that is not gcremote is never overwritten: the running build is the "next" one, the target is a foreign program
alien = dol.replace(b"gcremote", b"swissboo")
open(fl("apps", "gcremote", "default.dol"), "wb").write(alien)
open(fl(".gcremote", "update"), "w").write("/" + D.FLIPPY + "/apps/gcremote/default-next.dol\n/" + D.FLIPPY + "/apps/gcremote/default.dol\n")
s2 = Server((D.FLIPPY + ":/apps/gcremote/default-next.dol"), run=s.run, env={"GCREMOTE_TEST_PROMOTE_MS": "1500"})
time.sleep(3)
check("a file that is not gcremote is not replaced", rd("apps", "gcremote", "default.dol") == alien and rd("apps", "gcremote", "default.dol.new") is None
      and "it is not a gcremote build" in open(os.path.join(s.run, "server.log"), errors="replace").read())
s2.stop()
# started without a name (a loader that gives none): the update cannot know its file and does not guess one
s2 = Server("gcremote", run=s.run)
out = ssh("update install -f")
check("without a start name nothing is installed or guessed", "does not know which file it was started from" in out and rd("apps", "gcremote", "default.dol") == alien, out)
s2.stop()

# ---- [update] mode: off never looks, prompt asks at an SSH login, auto installs by itself ----
import select, ftplib
def shell(answer, wait=8):
    """An interactive SSH session: the greeting (and the update question, if any), then the answer to it; the output."""
    p = subprocess.Popen(["ssh", "-tt", "-p", str(PORT + 1), "-o", "UserKnownHostsFile=/dev/null", "-o", "StrictHostKeyChecking=no", "-o", "LogLevel=ERROR",
                          "-o", "BatchMode=yes", "-o", "PubkeyAuthentication=no", "gc@127.0.0.1"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    out = b""
    def read_until(marker):
        nonlocal out
        end = time.time() + wait
        while marker not in out and time.time() < end:
            if select.select([p.stdout], [], [], 0.3)[0]:
                d = os.read(p.stdout.fileno(), 4096)
                if not d: break
                out += d
    read_until(b"Type help for commands.")
    time.sleep(0.5)
    read_until(b"[y/N]")
    if answer is not None:
        p.stdin.write(answer.encode() + b"\r"); p.stdin.flush()
        time.sleep(1.5)
    try:
        p.stdin.write(b"exit\r"); p.stdin.flush()
    except OSError: pass
    try: p.wait(10)
    except subprocess.TimeoutExpired: p.kill()
    out += p.stdout.read() if p.poll() is not None else b""
    return out.decode(errors="replace")

fast = {"GCREMOTE_TEST_UPDATE_MS": "500"}
before = hits["api"]
so = Server((D.FLIPPY + ":/apps/gcremote/default.dol"), env=fast, ini="[update]\nmode = off\n")
time.sleep(3)
check("mode = off: GitHub is not asked", hits["api"] == before, hits)
check("mode = off: no question at an SSH login", "[y/N]" not in shell(None, wait=4))
so.stop()

before = hits["api"]
sp = Server((D.FLIPPY + ":/apps/gcremote/default.dol"), env=fast, ini="[update]\nmode = prompt\n")
time.sleep(3)
check("mode = prompt: GitHub is asked after the start", hits["api"] > before, hits)
check("mode = prompt: the log says a release is available", "v9.9.9 is available" in open(os.path.join(sp.run, "server.log"), errors="replace").read())
ftp = ftplib.FTP(); ftp.connect("127.0.0.1", PORT, timeout=20); ftp.login("a", "b")
info = ftp.sendcmd("SITE INFO"); ftp.quit()
check("mode = prompt: SITE INFO tells about it", "update v9.9.9 is available" in info, info)
out = shell("n")
check("mode = prompt: an SSH login asks", "v9.9.9 is available" in out and "Install it now? [y/N]" in out, out)
check("mode = prompt: n installs nothing", not os.path.exists(os.path.join(sp.run, "flippyroot", "apps", "gcremote", "default-next.dol")) and sp.p.poll() is None, out)
out = shell(None)
check("mode = prompt: it asks again at the next login", "Install it now? [y/N]" in out, out)
open(os.path.join(sp.run, "flippyroot", "apps", "gcremote", "default.dol"), "wb").write(dol)
out = shell("y")
code = sp.p.wait(15) if sp.p.poll() is None else sp.p.returncode
check("mode = prompt: y installs and starts the new build", os.path.exists(os.path.join(sp.run, "flippyroot", "apps", "gcremote", "default-next.dol")) and code == 77, (out, code))
sp.stop()

# while a transfer runs, installing an update is refused like the other exits (review finding 2): the shell command, the answer y at the SSH login; `force` goes ahead
sb = Server((D.FLIPPY + ":/apps/gcremote/default.dol"), env=dict(fast, GCREMOTE_TEST_XFER_MS="120000"), ini="[update]\nmode = prompt\n")
time.sleep(3)
open(os.path.join(sb.run, "flippyroot", "apps", "gcremote", "default.dol"), "wb").write(dol)
with open(os.path.join(sb.run, "flippyroot", "big.bin"), "wb") as bf: bf.truncate(96 << 20)
tf = ftplib.FTP(); tf.connect("127.0.0.1", PORT, timeout=20); tf.login("a", "b"); tf.voidcmd("TYPE I")
tdata = tf.transfercmd("RETR /" + D.FLIPPY + "/big.bin")                          # the data connection is never read: the transfer stays running
time.sleep(1.5)
nxt = os.path.join(sb.run, "flippyroot", "apps", "gcremote", "default-next.dol")
out = ssh("update install")
check("update install while a transfer runs is refused", "busy: 1 transfer is running; add force to do it anyway (update install force)" in out and not os.path.exists(nxt) and sb.p.poll() is None, out)
out = shell("y")
check("the answer y at the SSH login while a transfer runs is refused, the offer stays", "busy: 1 transfer is running" in out and not os.path.exists(nxt) and sb.p.poll() is None, out)
out = shell(None)
check("... and it is asked again at the next login", "Install it now? [y/N]" in out, out)
out = ssh("update install force")
code = sb.p.wait(20) if sb.p.poll() is None else sb.p.returncode
t = open(os.path.join(sb.run, "server.log"), errors="replace").read()
check("update install force goes ahead and installs", os.path.exists(nxt) and code == 77, (out, code))
check("... with the warning about the cut transfer", re.search(r"gcremote: left on purpose by a FORCE command from \S+ while 1 transfer was running", t) is not None, t[-400:])
tdata.close()
sb.stop()

sa = Server((D.FLIPPY + ":/apps/gcremote/default.dol"), env=fast, ini="[update]\nmode = auto\n")
time.sleep(4)
code = sa.p.wait(15) if sa.p.poll() is None else sa.p.returncode
check("mode = auto: the new build is installed without asking", os.path.exists(os.path.join(sa.run, "flippyroot", "apps", "gcremote", "default-next.dol")) and code == 77, code)
sa.stop()
tried = os.path.join(sa.run, "flippyroot", ".gcremote", "update-tried")
check("mode = auto: the tag it tried is noted", os.path.exists(tried) and open(tried).read() == "v9.9.9", os.path.exists(tried))

# the same tag is never installed by itself again (a build that crashes would be installed over and over)
os.remove(os.path.join(sa.run, "flippyroot", "apps", "gcremote", "default-next.dol"))
sa = Server((D.FLIPPY + ":/apps/gcremote/default.dol"), run=sa.run, env=fast, ini="[update]\nmode = auto\n")
time.sleep(4)
t = open(os.path.join(sa.run, "server.log"), errors="replace").read()
check("mode = auto: the same tag again is not installed", sa.p.poll() is None and not os.path.exists(os.path.join(sa.run, "flippyroot", "apps", "gcremote", "default-next.dol")) and "not again by itself" in t, t[-400:])
sa.stop()
open(tried, "w").write("v9.9.8")                                                  # an older tag was tried: this one is new
sa = Server((D.FLIPPY + ":/apps/gcremote/default.dol"), run=sa.run, env=fast, ini="[update]\nmode = auto\n")
time.sleep(4)
code = sa.p.wait(15) if sa.p.poll() is None else sa.p.returncode
check("mode = auto: another tag is installed", os.path.exists(os.path.join(sa.run, "flippyroot", "apps", "gcremote", "default-next.dol")) and code == 77, code)
sa.stop()

# no sha256 checksum from GitHub: not installed by itself; by hand it works, with a warning
digest["omit"] = True
sa = Server((D.FLIPPY + ":/apps/gcremote/default.dol"), env=fast, ini="[update]\nmode = auto\n")
time.sleep(4)
t = open(os.path.join(sa.run, "server.log"), errors="replace").read()
check("mode = auto without a checksum: not installed", sa.p.poll() is None and not os.path.exists(os.path.join(sa.run, "flippyroot", "apps", "gcremote", "default-next.dol")) and "no sha256 checksum" in t, t[-400:])
open(os.path.join(sa.run, "flippyroot", "apps", "gcremote", "default.dol"), "wb").write(dol)
out = ssh("update install")
code = sa.p.wait(15) if sa.p.poll() is None else sa.p.returncode
check("by hand without a checksum: a warning, then it installs", "no sha256 checksum" in out and "cannot be checked" in out and code == 77, (out, code))
sa.stop()
digest["omit"] = False

# an open connection holds the automatic update back; it comes when the connection is gone
import ftplib as _ft
sa = Server((D.FLIPPY + ":/apps/gcremote/default.dol"), env=dict(fast, GCREMOTE_TEST_UPDATE_MS="5000", GCREMOTE_TEST_UPDATE_RETRY_MS="1500"), ini="[update]\nmode = auto\n")
hold = _ft.FTP()
for _ in range(50):
    try: hold.connect("127.0.0.1", PORT, timeout=20); break
    except OSError: time.sleep(0.2)
hold.login("a", "b")                                     # open before the first look at GitHub (5 s after the start)
time.sleep(4)
t = open(os.path.join(sa.run, "server.log"), errors="replace").read()
check("mode = auto with an FTP connection open: nothing is installed, the log says why", sa.p.poll() is None and "nobody is busy" in t and not os.path.exists(os.path.join(sa.run, "flippyroot", "apps", "gcremote", "default-next.dol")), t[-300:])
hold.quit()
code = sa.p.wait(15) if sa.p.poll() is None else sa.p.returncode
check("... and when the connection is gone the update is installed", code == 77, code)
sa.stop()


# an idle connection does not hold it back for ever: no command for the (shortened) window and it is installed
sa = Server((D.FLIPPY + ":/apps/gcremote/default.dol"), env=dict(fast, GCREMOTE_TEST_UPDATE_MS="6000", GCREMOTE_TEST_UPDATE_RETRY_MS="1000", GCREMOTE_TEST_UPDATE_IDLE_MS="2500"), ini="[update]\nmode = auto\n")
hold = _ft.FTP()
for _ in range(50):
    try: hold.connect("127.0.0.1", PORT, timeout=20); break
    except OSError: time.sleep(0.2)
hold.login("a", "b")
code = sa.p.wait(20) if sa.p.poll() is None else sa.p.returncode
check("mode = auto with an idle FTP connection: installed anyway", code == 77, code)
try: hold.close()
except Exception: pass
sa.stop()

# a slow SMB write (longer than the idle window) holds the automatic update back; it comes after the write is done
nx = lambda r: os.path.join(r, "flippyroot", "apps", "gcremote", "default-next.dol")
sa = Server((D.FLIPPY + ":/apps/gcremote/default.dol"), env=dict(fast, GCREMOTE_TEST_UPDATE_MS="5000", GCREMOTE_TEST_UPDATE_RETRY_MS="1500",
            GCREMOTE_TEST_UPDATE_IDLE_MS="2500", GCREMOTE_TEST_SMB_WRITE_MS="7000"), ini="[update]\nmode = auto\n[smb]\nguest = on\n")
open(os.path.join(sa.run, "up.bin"), "wb").write(b"x" * 4000)
sm = subprocess.Popen(["smbclient", "-p", str(PORT + 3), "//127.0.0.1/gamecube", "-m", "SMB3", "-N", "-c", ("put %s /" + D.FLIPPY + "/up.bin") % os.path.join(sa.run, "up.bin")],
                      stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
time.sleep(6.5)                                                                   # the first look at GitHub (5 s) fell inside the write
t = open(os.path.join(sa.run, "server.log"), errors="replace").read()
check("mode = auto during a slow SMB write: not installed, the log says why", sa.p.poll() is None and "nobody is busy" in t and not os.path.exists(nx(sa.run)), t[-400:])
smout = sm.communicate(timeout=30)[0].decode(errors="replace")
check("... the upload itself finished", os.path.exists(os.path.join(sa.run, "flippyroot", "up.bin")) and os.path.getsize(os.path.join(sa.run, "flippyroot", "up.bin")) == 4000, smout)
code = sa.p.wait(20) if sa.p.poll() is None else sa.p.returncode
check("... and after the write (plus the window) the update is installed", code == 77, code)
sa.stop()

# busy again after the download: the automatic update does not start, cleans up, and comes later
sa = Server((D.FLIPPY + ":/apps/gcremote/default.dol"), env=dict(fast, GCREMOTE_TEST_UPDATE_MS="1000", GCREMOTE_TEST_UPDATE_RETRY_MS="1500",
            GCREMOTE_TEST_UPDATE_IDLE_MS="4000", GCREMOTE_TEST_UPDATE_PRESTART_MS="6000"), ini="[update]\nmode = auto\n")
time.sleep(3)                                                                     # looked at about 1.5 s, downloaded, waiting before the start until about 8 s
hold = _ft.FTP()
hold.connect("127.0.0.1", PORT, timeout=20); hold.login("a", "b"); hold.nlst("/")
time.sleep(4)
t = open(os.path.join(sa.run, "server.log"), errors="replace").read()
check("busy again right before the start: not started, the log says so", sa.p.poll() is None and "someone started a transfer or command" in t, t[-400:])
check("... the downloaded file and the notes are gone again", not os.path.exists(nx(sa.run)) and not os.path.exists(os.path.join(sa.run, "flippyroot", ".gcremote", "update"))
      and not os.path.exists(os.path.join(sa.run, "flippyroot", ".gcremote", "update-tried")))
hold.quit()
code = sa.p.wait(25) if sa.p.poll() is None else sa.p.returncode
check("... and when it is quiet again the update is installed", code == 77, code)
sa.stop()

# by hand, the update note cannot be written: update-tried is not left marked (the automatic mode would skip the tag for good)
mn = tempfile.mkdtemp(prefix="websrv.", dir=PARENT)
os.makedirs(os.path.join(mn, "flippyroot", ".gcremote", "update"))                       # a folder where the note should be
sm_ = Server((D.FLIPPY + ":/apps/gcremote/default.dol"), run=mn, env={}, ini="[update]\nmode = off\n")
open(os.path.join(mn, "flippyroot", "apps", "gcremote", "default.dol"), "wb").write(dol)
out = ssh("update install")
check("by hand with no note possible: an error, nothing started", "update note" in out and sm_.p.poll() is None, out)
check("... update-tried is not left behind", not os.path.exists(os.path.join(mn, "flippyroot", ".gcremote", "update-tried")), os.listdir(os.path.join(mn, "flippyroot", ".gcremote")))
sm_.stop()

# update-tried that cannot be read (not "missing") or written: nothing is installed by itself
ut = tempfile.mkdtemp(prefix="websrv.", dir=PARENT)
os.makedirs(os.path.join(ut, "flippyroot", ".gcremote", "update-tried"))                 # a folder where the file should be: a read fails, but not with "missing"
sa = Server((D.FLIPPY + ":/apps/gcremote/default.dol"), run=ut, env=fast, ini="[update]\nmode = auto\n")
time.sleep(4)
t = open(os.path.join(sa.run, "server.log"), errors="replace").read()
check("update-tried unreadable: not installed by itself, the log says so", sa.p.poll() is None and not os.path.exists(os.path.join(sa.run, "flippyroot", "apps", "gcremote", "default-next.dol")) and "could not read update-tried" in t, t[-400:])
sa.stop()

so = Server((D.FLIPPY + ":/apps/gcremote/default.dol"), env=dict(fast, GCREMOTE_TEST_UPDATE_API="https://localhost:1/api/latest"), ini="[update]\nmode = prompt\n")
time.sleep(4)
check("no internet: it says so once and keeps running", "Update: could not check (cannot connect to localhost)" in open(os.path.join(so.run, "server.log"), errors="replace").read() and so.p.poll() is None)
so.stop()

# what the log says when GitHub does answer: 404 and "no release in the JSON" are 'no release found' (a plain line, nothing else), other HTTP errors name the code
for path, want, unwanted in (("/api/404", "Update: no release found", ("could not check", "no connection")), ("/api/empty", "Update: no release found", ("could not check",)),
                             ("/api/403", "Update: could not check (HTTP 403)", ("no connection", "no release found")), ("/api/500", "Update: could not check (HTTP 500)", ("no connection", "no release found"))):
    so = Server((D.FLIPPY + ":/apps/gcremote/default.dol"), env=dict(fast, GCREMOTE_TEST_UPDATE_API="https://localhost:%d%s" % (HTTPS, path)), ini="[update]\nmode = prompt\n")
    time.sleep(4)
    lg = open(os.path.join(so.run, "server.log"), errors="replace").read()
    check("GitHub answered %s: the log says '%s'" % (path, want), want in lg and so.p.poll() is None and not any(u in lg for u in unwanted), lg[-300:])
    so.stop()
so = Server((D.FLIPPY + ":/apps/gcremote/default.dol"), env=dict(fast, GCREMOTE_TEST_UPDATE_API="https://localhost:1/api/latest"), ini="[update]\nmode = prompt\n")
time.sleep(4)
ftp = ftplib.FTP(); ftp.connect("127.0.0.1", PORT, timeout=20); ftp.login("a", "b"); ftp.quit()
check("no internet: FTP still answers and the shell does not ask", "[y/N]" not in shell(None, wait=4))
so.stop()

print("\nweb: %d passed, %d failed" % (passes, len(fails)))
for n in fails: print("  FAILED:", n)
sys.exit(1 if fails else 0)
