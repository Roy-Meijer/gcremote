#!/usr/bin/env python3
"""SSH tests with the real OpenSSH client against the host build. usage: test_ssh.py <run dir>"""
import devnames as D
import hashlib, os, re, select, shutil, socket, subprocess, sys, time

RUN = sys.argv[1]
PORT = str(int(os.environ.get("FTP_PORT", "2121")) + 1)
KH = os.path.join(RUN, "known_hosts")
OPTS = ["-p", PORT, "-o", "UserKnownHostsFile=" + KH, "-o", "StrictHostKeyChecking=accept-new",
        "-o", "PubkeyAuthentication=no", "-o", "ConnectTimeout=15"]
NOPW = ["-o", "BatchMode=yes"]                     # fails instead of asking, if a password were needed
PWOPTS = ["-o", "PreferredAuthentications=password"]
passes, fails = 0, []


def check(n, c, d=""):
    global passes
    if c:
        passes += 1
    else:
        fails.append(n)
        print("FAIL", n, repr(d)[:500])


def sshcmd(cmd, pw=None, timeout=60):
    argv = (["sshpass", "-p", pw, "ssh"] + OPTS + PWOPTS) if pw is not None else (["ssh"] + OPTS + NOPW)
    p = subprocess.run(argv + ["gc@127.0.0.1", cmd], capture_output=True, timeout=timeout)
    return p.returncode, p.stdout.decode(errors="replace"), p.stderr.decode(errors="replace")


def interactive(keys, pw=None, waits=None):
    argv = (["sshpass", "-p", pw, "ssh", "-tt"] + OPTS + PWOPTS) if pw is not None else (["ssh", "-tt"] + OPTS + NOPW)
    p = subprocess.Popen(argv + ["gc@127.0.0.1"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    time.sleep(3)
    for k in keys:
        p.stdin.write(k.encode())
        p.stdin.flush()
        time.sleep(0.8)
    try:
        out, _ = p.communicate(timeout=20)
    except subprocess.TimeoutExpired:
        p.kill()
        out, _ = p.communicate()
    return p.returncode, out.decode(errors="replace")


def shell_features():
    flippy = "/" + D.FLIPPY + "/shell-features"
    sd = "/" + D.SDCARD_A

    def run(cmd):
        return sshcmd(cmd, timeout=15)

    rc, out, err = run("no-such-command")
    check("unknown command returns a failed SSH exit status", rc != 0 and rc != 255, (rc, out, err))
    rc, out, err = run("cd /does-not-exist && echo skipped || echo recovered")
    check("&& and || use the preceding command status", rc == 0 and "recovered\n" in out and "skipped" not in out, (rc, out, err))
    rc, out, err = run("echo hit | grep miss")
    check("SSH returns the final pipeline status", rc == 1 and not out, (rc, out, err))
    rc, out, err = run(r"""echo 'it \ has ; || | && > signs' && echo next""")
    check("single quotes protect operators and backslashes", (rc, out) == (0, "it \\ has ; || | && > signs\nnext\n"), (rc, out, err))

    sav = f"'{flippy}/RAREDKC1 [A5NP01].sav'"
    rom = f"'{flippy}/RAREDKC1 [A5NP01].gba'"
    rc, out, err = run(f"mkdir {flippy} && echo discarded > {sav} && echo save > {sav} && echo more >> {sav} && echo rom > {rom} && cat {sav}")
    check("redirection truncates, appends, and keeps quoted paths intact", (rc, out) == (0, "save\nmore\n"), (rc, out, err))
    rc, out, err = run(f"echo keep | grep keep > {sd}/filtered.txt && cat {sd}/filtered.txt")
    check("pipeline output redirects to SD without terminal formatting", (rc, out) == (0, "keep\n"), (rc, out, err))
    run(f"""echo completed > "{sd}/game's note.txt" """)
    rc, out, err = run(f"cd {flippy} && ls *.sav && md5sum *.sav && cp 'RAREDKC1 [A5NP01]'.* {sd}/")
    check("ls, checksum, and cp expand * and keep game ID brackets literal",
          rc == 0 and "RAREDKC1 [A5NP01].sav" in out and hashlib.md5(b"save\nmore\n").hexdigest() in out
          and open(os.path.join(RUN, "sda:", "RAREDKC1 [A5NP01].gba"), "rb").read() == b"rom\n", (rc, out, err))
    rc, out, err = run(f"cd {flippy} && ls '*.sav'")
    check("quoted wildcard stays literal", rc != 0 and "no such file" in out, (rc, out, err))
    rc, out, err = run(f"find {flippy} -maxdepth 1 -name '*.sav' -type f")
    check("find filters by depth, file type and name", (rc, out) == (0, sav.strip("'") + "\n"), (rc, out, err))

    with open(os.path.join(RUN, "flippyroot", "shell-features", "slow.bin"), "wb") as file:
        file.write(bytes(512 * 1024))
    rc, out, err = run(f"rescan && ls -lh {flippy}/slow.bin && du -sh {flippy} && df -h")
    check("ls -lh, du -sh and df -h report readable units rather than help",
          rc == 0 and len(re.findall(r"512(?:\.\d+)? KB", out)) >= 2 and "Free" in out, (rc, out, err))
    rc, out, err = run(f"cp {flippy}/slow.bin {sd}/quiet.bin")
    check("scripted copy stays quiet", rc == 0 and not out, (rc, out, err))

    proc = subprocess.Popen(["ssh", "-tt"] + OPTS + NOPW + ["gc@127.0.0.1"], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT)
    transcript = bytearray()
    prompt = b"$\x1b[0m "

    def until(token, start=0):
        deadline = time.monotonic() + 8
        while token not in transcript[start:] and time.monotonic() < deadline:
            if not select.select([proc.stdout], [], [], max(0, deadline - time.monotonic()))[0]:
                break
            data = os.read(proc.stdout.fileno(), 8192)
            if not data:
                break
            transcript.extend(data)
        return token in transcript[start:]

    def send(data):
        proc.stdin.write(data)
        proc.stdin.flush()

    try:
        if not until(prompt):
            check("interactive SSH prompt", False, transcript)
            return
        start = len(transcript)
        send(f"cat {sd}/game\t\r".encode())
        check("Tab completion quotes apostrophes in filenames", until(b"\r\ncompleted\r\n", start), transcript[start:])
        until(prompt, start)
        start = len(transcript)
        send(f"cp {flippy}/slow.bin {sd}/meter.bin\r".encode())
        check("interactive copy shows measured intermediate progress",
              until(b"(100%)", start) and re.search(rb"\([1-9][0-9]?%\)", transcript[start:]), transcript[start:])
        until(prompt, start)
        start = len(transcript)
        send(f"tail -f {sd}/filtered.txt\r".encode())
        if until(b"\r\nkeep\r\n", start):
            with open(os.path.join(RUN, "sda:", "filtered.txt"), "a") as file:
                file.write("more from append\n")
            check("tail -f streams new bytes without rerunning the command", until(b"more from append\r\n", start), transcript[start:])
            start = len(transcript)
            send(b"\x03")
            check("Ctrl-C leaves follow mode without closing the shell", until(prompt, start), transcript[start:])
        else:
            check("tail -f prints initial lines", False, transcript[start:])
        send(b"exit\r")
        proc.wait(timeout=8)
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()


if len(sys.argv) > 2 and sys.argv[2] == "--features":
    shell_features()
    print(f"\nSSH shell features: {passes} passed, {len(fails)} failed")
    sys.exit(bool(fails))


# no password set: logs in without one
def conf_pw():
    import re
    m = re.search(r"^password = (.*)$", open(os.path.join(RUN, "flippyroot/.gcremote/config.ini")).read(), re.M)
    return m.group(1).strip() if m else None
check("no password at start", conf_pw() == "")
log_path = os.path.join(RUN, "server.log")
start = os.path.getsize(log_path)
with socket.create_connection(("127.0.0.1", int(PORT)), timeout=5) as check_socket:
    check_socket.shutdown(socket.SHUT_WR)
    while check_socket.recv(4096):
        pass
with open(log_path, "rb") as log_file:
    log_file.seek(start)
    recent = log_file.read()
check("a TCP check closing before SSH login is not a socket error",
      b"closed the connection before login" in recent and b"handshake ended: socket error" not in recent, recent)
rc, out, err = sshcmd("pwd")
check("login without password or key", rc == 0 and out.strip() == "/", (rc, out, err))
rc, out, err = sshcmd("status; devices --help; help delete")
check("matching shell aliases work and SSH exec stays plain",
      rc == 0 and "data flippy:/.gcremote" in out and "show the devices and their state" in out and "delete files" in out and "\x1b" not in out, (rc, out, err))
rc, out, err = sshcmd("pwd", pw="anything")
check("any password is fine while none is set", rc == 0, (rc, err))
# set one with passwd
rc, out = interactive(["passwd\r", "secret1\r", "secret1\r", "exit\r"])
check("interactive shell uses mint for the branded prompt", "gcremote:/" in out and "\x1b[38;2;111;208;140m$" in out)
check("passwd sets a password", "assword set" in out, out[-300:])
check("password saved in config.ini", conf_pw() == "secret1")
rc, out, err = sshcmd("pwd")
check("now a login without password is refused", rc != 0, (rc, out, err))
rc, out, err = sshcmd("pwd", pw="secret1")
check("login with the new password", rc == 0 and out.strip() == "/", (rc, err))
PW = "secret1"


def disk(rel):
    return os.path.join(RUN, "flippyroot", rel)


rc, out, err = sshcmd("ls /", pw=PW)
check("exec ls", rc == 0 and (D.FLIPPY + "/") in out, (rc, out, err))
check("exec output has plain newlines", "\r" not in out, out)
rc, out, err = sshcmd(("mkdir -p /" + D.FLIPPY + "/sshdir/sub"), pw=PW)
check("exec mkdir", rc == 0 and os.path.isdir(disk("sshdir/sub")), (rc, err))
open(disk("sshdir/f.txt"), "w").write("from host\n")
rc, out, err = sshcmd(("cat /" + D.FLIPPY + "/sshdir/f.txt"), pw=PW)
check("exec cat", out == "from host\n", out)
rc, out, err = sshcmd(("ls /" + D.FLIPPY + "/sshdir"), pw="wrong")
check("wrong password refused", rc != 0 and "Permission denied" in err, (rc, err))
big = os.urandom(200000)
open(disk("sshdir/big.bin"), "wb").write(big)
rc, out, err = sshcmd(("hexdump -n 300000 /" + D.FLIPPY + "/sshdir/big.bin"), pw=PW, timeout=180)
check("large output over ssh (window handling)", rc == 0 and len(out.splitlines()) == 12500, (len(out.splitlines()), err[-200:]))
rc, out, err = sshcmd("man ls", pw=PW)
check("man without a terminal just prints", rc == 0 and out.startswith("LS(1)") and "\nSYNOPSIS\n" in out and "\x1b" not in out, out[:300])
rc, out, err = sshcmd(("md5sum /" + D.FLIPPY + "/sshdir/big.bin"), pw=PW)
check("exec md5sum", hashlib.md5(big).hexdigest() in out, out)

# interactive: shell + vi through a pty
p = subprocess.Popen(["sshpass", "-p", PW, "ssh", "-tt"] + OPTS + PWOPTS + ["gc@127.0.0.1"], stdin=subprocess.PIPE,
                     stdout=subprocess.PIPE, stderr=subprocess.STDOUT)


def send(s, wait=0.6):
    p.stdin.write(s.encode())
    p.stdin.flush()
    time.sleep(wait)


time.sleep(3)
send(("cd /" + D.FLIPPY + "/sshdir\r"))
send("vi note.txt\r", 1.2)
send("iwritten over ssh", 0.5)
send("\x1b", 0.5)
send("yyp", 0.5)
send(":wq\r", 1.0)
send("cat note.txt\r", 0.8)
send("exit\r", 1.5)
try:
    out, _ = p.communicate(timeout=20)
except subprocess.TimeoutExpired:
    p.kill()
    out, _ = p.communicate()
text = out.decode(errors="replace")
saved = open(disk("sshdir/note.txt")).read() if os.path.exists(disk("sshdir/note.txt")) else None
check("interactive vi saved", saved == "written over ssh\nwritten over ssh\n", (saved, text[-400:]))
check("interactive shell prompt", ("/" + D.FLIPPY + "/sshdir") in text and "$" in text, text[-400:])
check("interactive exit ends the session", p.returncode == 0, p.returncode)

# two at once; a third is turned away; afterwards it works again
procs = [subprocess.Popen(["sshpass", "-p", PW, "ssh", "-tt"] + OPTS + PWOPTS + ["gc@127.0.0.1"], stdin=subprocess.PIPE,
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT) for _ in range(2)]
time.sleep(5)
rc, out, err = sshcmd("pwd", pw=PW, timeout=30)
check("third ssh refused while two are open", rc != 0, (rc, out, err))
for q in procs:
    q.stdin.write(b"exit\r")
    q.stdin.flush()
for q in procs:
    try:
        q.communicate(timeout=15)
    except subprocess.TimeoutExpired:
        q.kill()
time.sleep(1)
rc, out, err = sshcmd("pwd", pw=PW)
check("ssh works again after they close", rc == 0 and out.strip() == "/", (rc, out, err))
# an idle interactive session must stay open (it used to drop on control messages)
idle = subprocess.Popen(["sshpass", "-p", PW, "ssh", "-tt", "-o", "ServerAliveInterval=2"] + OPTS + PWOPTS + ["gc@127.0.0.1"],
                        stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
time.sleep(12)
check("idle session with keepalives stays open for 12 s", idle.poll() is None)
idle.stdin.write(b"pwd\rexit\r"); idle.stdin.flush()
try:
    out, _ = idle.communicate(timeout=15)
except subprocess.TimeoutExpired:
    idle.kill(); out, _ = idle.communicate()
check("idle session still answers", b"/\r\n" in out or b"\n/" in out, out[-200:])
# remove the password again: open
rc, out = interactive(["passwd\r", "\r", "\r", "exit\r"], pw=PW)
check("passwd with empty entry removes it", "assword removed" in out, out[-300:])
check("password removed from config.ini", conf_pw() == "")
rc, out, err = sshcmd("pwd")
check("open again without password", rc == 0, (rc, err))

shutil.rmtree(disk("sshdir"), ignore_errors=True)
# pipes and text tools
os.makedirs(os.path.join(RUN, "flippyroot", "pipes"), exist_ok=True)
for n in ("b.iso", "a.iso", "c.txt", "Zelda.ISO"): open(os.path.join(RUN, "flippyroot", "pipes", n), "w").write("x")
open(os.path.join(RUN, "flippyroot", "pipes", "lines.txt"), "w").write("one\ntwo\nthree\nfour\n")
rc, out, err = sshcmd(("ls /" + D.FLIPPY + "/pipes | grep -i iso"))
check("ls | grep -i", out.split() == ["a.iso", "b.iso", "Zelda.ISO"], out)
rc, out, err = sshcmd(("ls /" + D.FLIPPY + "/pipes | grep -c iso"))
check("grep -c", out.strip() == "2", out)
rc, out, err = sshcmd(("ls /" + D.FLIPPY + "/pipes | wc"))
check("ls | wc", out.split()[0] == "5", out)
rc, out, err = sshcmd(("cat /" + D.FLIPPY + "/pipes/lines.txt | sort -r | head -n 2"))
check("cat | sort -r | head", out.split() == ["two", "three"], out)
rc, out, err = sshcmd(("grep -n t /" + D.FLIPPY + "/pipes/lines.txt"))
check("grep -n on a file", out.split() == ["2:two", "3:three"], out)
rc, out, err = sshcmd(("grep -v o /" + D.FLIPPY + "/pipes/lines.txt"))
check("grep -v", out.split() == ["three"], out)
rc, out, err = sshcmd(("grep -E t /" + D.FLIPPY + "/pipes/lines.txt"))
check("grep with an unknown option says so instead of finding nothing", rc != 0 and "unknown option -E" in out + err and "two" not in out, (rc, out, err))
rc, out, err = sshcmd(("tail -n 1 /" + D.FLIPPY + "/pipes/lines.txt; ls /" + D.FLIPPY + "/pipes | tail -n 1"))
check("tail on a file and after a pipe", out.split() == ["four", "Zelda.ISO"], out)
rc, out, err = sshcmd(("grep nothing /" + D.FLIPPY + "/pipes/lines.txt && echo found"))
check("grep finding nothing stops &&", "found" not in out, out)
rc, out, err = sshcmd("man ls | grep -c ls")
check("man into a pipe is plain text", out.strip().isdigit() and int(out.strip()) > 0, out)
# screenshot: a PNG any viewer reads (the host build saves a test picture)
rc, out, err = sshcmd("screenshot")
shot = out.strip()
check("screenshot saved", rc == 0 and shot.startswith(("/" + D.FLIPPY + "/screenshots/gcremote-")) and shot.endswith(".png"), (out, err))
try:
    from PIL import Image
    im = Image.open(os.path.join(RUN, "flippyroot", shot[len(("/" + D.FLIPPY + "/")):]))
    im.load()
    px = im.getpixel((639, 0)), im.getpixel((0, 479))
    check("screenshot is a valid 640x480 PNG", im.size == (640, 480) and im.mode == "RGB" and px[0][0] > 250 and px[1][1] > 250, (im.size, px))
except Exception as e:
    check("screenshot is a valid 640x480 PNG", False, str(e))
# the small pictures for looking at the TV over a slow connection (item 17): at most 16 colours, a palette PNG, a few KB; tiny is also halved
for word, size, ending in (("small", (640, 480), "-small.png"), ("tiny", (320, 240), "-tiny.png")):
    rc, out, err = sshcmd("screenshot " + word)
    sp = out.strip()
    check("screenshot %s saved with the name ending %s" % (word, ending), rc == 0 and sp.startswith(("/" + D.FLIPPY + "/screenshots/gcremote-")) and sp.endswith(ending), (out, err))
    try:
        path = os.path.join(RUN, "flippyroot", sp[len(("/" + D.FLIPPY + "/")):])
        im = Image.open(path); im.load()
        cols = im.getcolors(maxcolors=300)
        check("screenshot %s is a %dx%d palette PNG with at most 16 colours" % (word, size[0], size[1]), im.size == size and im.mode == "P" and cols is not None and len(cols) <= 16, (im.size, im.mode, cols))
        check("screenshot %s is under 15 KB for a text screen: %d bytes" % (word, os.path.getsize(path)), os.path.getsize(path) < 15000)
        rgb = im.convert("RGB")
        check("screenshot %s keeps the bars and the text: navy at the top, white somewhere" % word, rgb.getpixel((2, 2))[2] > 60 and any(rgb.getpixel((x, 110 * size[1] // 480)) [0] > 100 for x in range(size[0])), rgb.getpixel((2, 2)))
    except Exception as e:
        check("screenshot %s is a valid PNG" % word, False, str(e))
rc, out, err = sshcmd("pad UP")
check("pad (shell) is off by default and says how to turn it on", "remote pad is off (set remote_pad = on in config.ini)" in out + err, (rc, out, err))
rc, out, err = sshcmd("screenshot huge")
check("screenshot with another word: usage", rc != 0 or "usage" in out + err, (rc, out, err))
open(os.path.join(RUN, "flippyroot", "bench.bin"), "wb").write(os.urandom(3 << 20))
rc, out, err = sshcmd(("bench /" + D.FLIPPY + "/bench.bin; bench /" + D.FLIPPY + "/bench.bin 1"))
check("bench reports the card speed (whole file, first MB)", out.count("/s") == 2 and "3 MiB in" in out and "1 MiB in" in out, out)
os.remove(os.path.join(RUN, "flippyroot", "bench.bin"))
# a log line over the 319 character limit is cut but keeps its newline, so the next entry stays its own line (review finding 9)
import ftplib
rc, out, err = sshcmd("echo " + "q" * 380)
rc, out, err = sshcmd("echo logend-4471")
f = ftplib.FTP(); f.connect("127.0.0.1", int(PORT) - 1, timeout=20); f.login("a", "b")
logtext = f.sendcmd("SITE LOG"); f.quit()
lines = [l[1:] for l in logtext.replace("\r", "").split("\n") if l.startswith(" ")]
long_lines = [l for l in lines if "runs: echo qqqq" in l]
check("the long log line is there, cut at 318 text characters", len(long_lines) == 1 and len(long_lines[0]) == 9 + 318, [len(l) for l in long_lines])
end_lines = [l for l in lines if re.fullmatch(r"\d\d:\d\d:\d\d Shell: .* runs: echo logend-4471", l)]
check("the entry after it is a timestamped line of its own", len(end_lines) == 1, lines[-4:])
check("no entry has another one glued on", all(l.count(" runs: ") <= 1 for l in lines), [l[:80] for l in lines if l.count(" runs: ") > 1])
time.sleep(1.1)
rc, out, err = sshcmd("log 12")
check("shell log keeps the same event timestamp as SITE LOG", rc == 0 and bool(end_lines) and end_lines[0] in out.splitlines(), (out, err))
print("\nssh: %d passed, %d failed" % (passes, len(fails)))
for n in fails:
    print("  FAILED:", n)
sys.exit(1 if fails else 0)
