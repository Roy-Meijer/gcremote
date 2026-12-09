#!/usr/bin/env python3
"""Uploads whose connection drops: no empty or half file stays behind (SMB, SCP, SFTP). Long copies whose client goes
away are cancelled within seconds (FTP SITE CPTO, shell cp, SMB copy), and nothing is kept.
usage: test_drop.py <host binary> <parent dir>"""
import devnames as D
import ftplib, os, random, selectors, socket, struct, subprocess, sys, tempfile, threading, time
BIN, PARENT = sys.argv[1:3]
PORT = int(os.environ.get("FTP_PORT", "2121"))
passes, fails = 0, []
def check(n, c, d=""):
    global passes
    if c: passes += 1
    else: fails.append(n); print("FAIL", n, repr(d)[:400])

class Server:
    def __init__(self, disc=None, env_extra=None):
        self.run = tempfile.mkdtemp(prefix="drop.", dir=PARENT)
        os.makedirs(os.path.join(self.run, "flippyroot")); os.mkdir(os.path.join(self.run, "sda:"))
        if disc:
            open(os.path.join(self.run, "dvddrive"), "w").close()
            open(os.path.join(self.run, "disc.iso"), "wb").write(disc)
        self.log = open(os.path.join(self.run, "server.log"), "wb")
        env = dict(os.environ, LSAN_OPTIONS="suppressions=" + os.path.join(os.path.dirname(BIN), "lsan.supp"))
        if disc: env["GCREMOTE_TEST_DISC_BUS"] = "1"
        env.update(env_extra or {})
        self.p = subprocess.Popen([BIN], cwd=self.run, stdout=self.log, stderr=subprocess.STDOUT, env=env)
        time.sleep(2.5)
    def text(self):
        return open(os.path.join(self.run, "server.log"), encoding="utf-8", errors="replace").read()
    def logged(self, line, timeout=0):
        deadline = time.monotonic() + timeout
        while True:
            if line in self.text(): return True
            if time.monotonic() >= deadline: return False
            time.sleep(0.1)
    def stop(self):
        self.p.send_signal(15)
        try: self.p.wait(8)
        except subprocess.TimeoutExpired: self.p.kill()
        t = self.text()
        check("server clean", "Sanitizer" not in t and "runtime error" not in t, t[-400:])

def until(cond, timeout):
    deadline = time.monotonic() + timeout
    while True:
        if cond(): return True
        if time.monotonic() >= deadline: return False
        time.sleep(0.1)

def cut_put(src, target, cut, cmd=None):
    """smbclient put (or cmd) through a relay that drops both connections (reset) once cut() says so"""
    def relay(listener):
        client = listener.accept()[0]
        server = socket.create_connection(("127.0.0.1", PORT + 3), timeout=5)
        sel = selectors.DefaultSelector()
        sel.register(client, selectors.EVENT_READ, server); sel.register(server, selectors.EVENT_READ, client)
        sent = [0]
        try:
            while not cut(sent[0]):
                for key, _ in sel.select(timeout=0.05):
                    data = key.fileobj.recv(65536)
                    if not data: return
                    if key.fileobj is client: sent[0] += len(data)
                    key.data.sendall(data)
        finally:
            for so in (client, server):
                so.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("ii", 1, 0)); so.close()
    listener = socket.socket(); listener.bind(("127.0.0.1", 0)); listener.listen(1); listener.settimeout(10)
    th = threading.Thread(target=relay, args=(listener,)); th.start()
    p = subprocess.run(["smbclient", "-p", str(listener.getsockname()[1]), "//127.0.0.1/gamecube", "-U", "gc%gamecube", "-m", "SMB3",
                        "--client-protection=sign", "-c", cmd or 'put "%s" "%s"' % (src, target)], capture_output=True, timeout=60)
    th.join(10); listener.close()
    return p

def ssh_opts(run):                   # a known hosts file per server: each start makes a new host key
    return ["-p", str(PORT + 1), "-o", "UserKnownHostsFile=" + os.path.join(run, "kh"), "-o", "StrictHostKeyChecking=accept-new", "-o", "BatchMode=yes", "-o", "PubkeyAuthentication=no"]

def sftp_packet(t, body):
    return struct.pack(">IB", len(body) + 1, t) + body
def sstr(b): return struct.pack(">I", len(b)) + b
def read_packet(f):
    n = struct.unpack(">I", f.read(4))[0]
    d = f.read(n)
    return d[0], d[1:]

data = random.Random(4).randbytes(6 << 20)
src = os.path.join(PARENT, "drop-src.bin"); open(src, "wb").write(data)
s = Server()
try:
    sd = lambda n: os.path.join(s.run, "sda:", n)
    fl = lambda n: os.path.join(s.run, "flippyroot", n)
    # SMB: dropped in the middle of the data
    p = cut_put(src, D.SDCARD_A + r"\half.bin", lambda sent: sent > (1 << 20))
    check("smb: the put fails when the connection drops", p.returncode != 0, p.stdout + p.stderr)
    check("smb: the half file on the SD card is deleted", until(lambda: not os.path.exists(sd("half.bin")), 5), os.listdir(os.path.join(s.run, "sda:")))
    check("smb: the log says so", s.logged("SMB: upload /" + D.SDCARD_A + "/half.bin broken off after", timeout=2), s.text()[-500:])
    # SMB: dropped right after the CREATE (the file exists, little or no data)
    p = cut_put(src, D.FLIPPY + r"\empty.bin", lambda sent: os.path.exists(fl("empty.bin")))
    check("smb: an upload dropped right after it was created leaves nothing on the FlippyDrive",
          until(lambda: not os.path.exists(fl("empty.bin")), 5), os.listdir(os.path.join(s.run, "flippyroot")))
    p = cut_put(src, D.FLIPPY + r"\half.bin", lambda sent: sent > (2 << 20))
    check("smb: nor a half file", until(lambda: not os.path.exists(fl("half.bin")), 5))
    # SMB: a whole upload is kept, and an existing file opened without emptying it is never deleted
    p = cut_put(src, D.SDCARD_A + r"\whole.bin", lambda sent: False)
    check("smb: a normal put is kept", p.returncode == 0 and open(sd("whole.bin"), "rb").read() == data, p.stderr)

    # SCP (classic): dropped during the data
    pr = subprocess.Popen(["ssh"] + ssh_opts(s.run) + ["gc@127.0.0.1", "scp -t /" + D.SDCARD_A + "/scp.bin"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    ok0 = pr.stdout.read(1)
    pr.stdin.write(b"C0644 %d scp.bin\n" % len(data)); pr.stdin.flush()
    ok1 = pr.stdout.read(1)
    pr.stdin.write(data[:500000]); pr.stdin.flush()
    check("scp: the upload runs", ok0 == b"\0" and ok1 == b"\0" and until(lambda: os.path.exists(sd("scp.bin")) and os.path.getsize(sd("scp.bin")) > 0, 5), (ok0, ok1))
    pr.kill(); pr.wait()
    check("scp: the half file is deleted when the connection drops", until(lambda: not os.path.exists(sd("scp.bin")), 5))
    check("scp: the log says so", s.logged("upload /" + D.SDCARD_A + "/scp.bin broken off after", timeout=2), s.text()[-500:])

    # SFTP: a file opened empty, written to, and the session ends without a close
    pr = subprocess.Popen(["ssh"] + ssh_opts(s.run) + ["-s", "gc@127.0.0.1", "sftp"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    pr.stdin.write(sftp_packet(1, struct.pack(">I", 3))); pr.stdin.flush()
    t1, _ = read_packet(pr.stdout)
    pr.stdin.write(sftp_packet(3, struct.pack(">I", 1) + sstr(("/" + D.FLIPPY + "/sftp.bin").encode()) + struct.pack(">II", 0x1A, 0))); pr.stdin.flush()
    t2, body = read_packet(pr.stdout)
    handle = body[8:8 + struct.unpack(">I", body[4:8])[0]] if t2 == 102 else b""
    pr.stdin.write(sftp_packet(6, struct.pack(">I", 2) + sstr(handle) + struct.pack(">Q", 0) + sstr(data[:100000]))); pr.stdin.flush()
    t3, body3 = read_packet(pr.stdout)
    check("sftp: the upload runs", t1 == 2 and t2 == 102 and t3 == 101 and body3[4:8] == b"\0\0\0\0" and os.path.exists(fl("sftp.bin")), (t1, t2, t3, body3[:8]))
    pr.kill(); pr.wait()
    check("sftp: the half file is deleted when the session ends without a close", until(lambda: not os.path.exists(fl("sftp.bin")), 5))
    check("sftp: the log says so", s.logged("upload /" + D.FLIPPY + "/sftp.bin broken off after", timeout=2), s.text()[-500:])
finally:
    s.stop()

# Long copies whose client goes away: cancelled within a few seconds, the temp file and the target go, the disc is free
def disc(size):
    d = bytearray(random.Random(5).randbytes(size))
    d[0:6] = b"GIKP70"; d[6] = 0; d[0x1C:0x20] = (0xC2339F3D).to_bytes(4, "big")
    d[0x20:0x20 + 64] = b"Ikaruga".ljust(64, b"\0")
    return bytes(d)
DISCF = "/" + D.DISC + "/Ikaruga [GIKP70].iso"
def ftp():
    f = ftplib.FTP(); f.connect("127.0.0.1", PORT, timeout=120); f.login("a", "b"); return f
def temps(s, card="sda:"):
    g = os.path.join(s.run, card, ".gcremote")
    return sorted(n for n in os.listdir(g) if n.startswith("disc-copy")) if os.path.isdir(g) else []
def cpto_then_drop(s, dst, when, reset):
    f = ftp()
    f.sendcmd("SITE CPFR " + DISCF)
    f.putcmd("SITE CPTO " + dst)
    ok = until(when, 15)
    if reset: f.sock.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("ii", 1, 0))
    else: f.sock.shutdown(socket.SHUT_RDWR)
    f.sock.close()
    return ok
def cancelled(s, dst, timeout=4):
    return s.logged("copy " + DISCF + " -> " + dst + " cancelled: the client's connection closed, nothing was kept", timeout)

dd = disc(8 << 20)
s = Server(disc=dd, env_extra={"GCREMOTE_TEST_DISC_SLOW": "60"})
try:
    sd = lambda n: os.path.join(s.run, "sda:", n)
    fl = lambda n: os.path.join(s.run, "flippyroot", n)
    check("copy gone: disc is ready", s.logged("disc: disc Ikaruga [GIKP70].iso", timeout=4))
    # FTP SITE CPTO disc to an SD card, reset during the copy: the half file goes (first: right after a FlippyDrive
    # copy a disc read is refused as busy for a moment, as before)
    ok = cpto_then_drop(s, "/" + D.SDCARD_A + "/cut.iso", lambda: os.path.exists(sd("cut.iso")) and os.path.getsize(sd("cut.iso")) > (1 << 20), True)
    check("copy gone: FTP reset during a copy to an SD card is noticed", ok and cancelled(s, "/" + D.SDCARD_A + "/cut.iso"), s.text()[-600:])
    check("copy gone: the half file on the SD card goes", until(lambda: not os.path.exists(sd("cut.iso")), 5))
    # FTP SITE CPTO disc to the FlippyDrive (read to an SD card first), the client closes during the read
    ok = cpto_then_drop(s, "/" + D.FLIPPY + "/cut.iso", lambda: temps(s) and os.path.getsize(os.path.join(s.run, "sda:", ".gcremote", temps(s)[0])) > (1 << 20), False)
    check("copy gone: the FTP copy to the FlippyDrive was reading", ok)
    check("copy gone: FTP closed during the read is noticed within 4 s", cancelled(s, "/" + D.FLIPPY + "/cut.iso"), s.text()[-600:])
    check("copy gone: the temp file goes and nothing is on the FlippyDrive",
          until(lambda: not temps(s) and not os.path.exists(fl("cut.iso")), 5), (temps(s), os.listdir(os.path.join(s.run, "flippyroot"))))
    # the disc and the staging card are free again: the next copy works
    f = ftp(); f.sendcmd("SITE CPFR " + DISCF)
    r = f.sendcmd("SITE CPTO /" + D.FLIPPY + "/after.iso")
    check("copy gone: afterwards a new copy to the FlippyDrive works", r.startswith("250") and open(fl("after.iso"), "rb").read() == dd, r)
    f.quit()
    # shell cp over SSH; the input is closed from the start (ssh < /dev/null): that alone does not stop it
    time.sleep(6)                                       # the disc is free 5 s after the last FlippyDrive work
    p = subprocess.run(["ssh"] + ssh_opts(s.run) + ["gc@127.0.0.1", "cp '" + DISCF + "' /" + D.SDCARD_A + "/sh-full.iso"], stdin=subprocess.DEVNULL, capture_output=True, timeout=60)
    check("copy gone: ssh cp with no input runs to the end", p.returncode == 0 and open(sd("sh-full.iso"), "rb").read() == dd, p.stderr)
    pr = subprocess.Popen(["ssh"] + ssh_opts(s.run) + ["gc@127.0.0.1", "cp '" + DISCF + "' /" + D.FLIPPY + "/sh.iso"], stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    check("copy gone: the shell copy reads", until(lambda: temps(s) and os.path.getsize(os.path.join(s.run, "sda:", ".gcremote", temps(s)[0])) > (1 << 20), 15))
    pr.kill(); pr.wait()
    check("copy gone: ssh closed during a shell cp is noticed within 4 s", cancelled(s, "/" + D.FLIPPY + "/sh.iso"), s.text()[-600:])
    check("copy gone: and nothing is kept", until(lambda: not temps(s) and not os.path.exists(fl("sh.iso")), 5))
    # SMB copy (CopyChunk) from the disc to the FlippyDrive, the connection drops during it
    time.sleep(1)
    p = cut_put(None, None, lambda sent: bool(temps(s)) and os.path.getsize(os.path.join(s.run, "sda:", ".gcremote", temps(s)[0])) > (1 << 20),
                cmd='scopy "%s" "%s"' % (D.DISC + r"\Ikaruga [GIKP70].iso", D.FLIPPY + r"\smb.iso"))
    check("copy gone: an SMB copy cut off is cancelled within 4 s", s.logged(D.FLIPPY + "/smb.iso cancelled: the client's connection closed", 4), s.text()[-500:])
    check("copy gone: an SMB copy cut off keeps nothing", until(lambda: not temps(s) and not os.path.exists(fl("smb.iso")), 8),
          (temps(s), os.listdir(os.path.join(s.run, "flippyroot")), s.text()[-500:]))
finally:
    s.stop()

# the client goes away while the read disc is moved to the FlippyDrive (slow FlippyDrive)
s = Server(disc=dd, env_extra={"GCREMOTE_TEST_MOVE_SLOW": "300"})
try:
    check("move gone: disc is ready", s.logged("disc: disc Ikaruga [GIKP70].iso", timeout=4))
    ok = cpto_then_drop(s, "/" + D.FLIPPY + "/mv.iso", lambda: s.logged("moving it to /" + D.FLIPPY + "/mv.iso"), False)
    check("move gone: FTP closed during the move is noticed", ok and cancelled(s, "/" + D.FLIPPY + "/mv.iso"), s.text()[-600:])
    check("move gone: the half file and the temp file go",
          until(lambda: not temps(s) and not os.path.exists(os.path.join(s.run, "flippyroot", "mv.iso")), 5))
finally:
    s.stop()

print(f"drop: {passes} passed, {len(fails)} failed")
sys.exit(1 if fails else 0)
