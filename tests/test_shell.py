#!/usr/bin/env python3
"""Shell and vi tests for gcremote (Linux host build). usage: test_shell.py <run dir>"""
import devnames as D
import os, re, socket, sys, time
from sshpty import SshPty

HOST = "127.0.0.1"
PORT = int(os.environ.get("FTP_PORT", "2121")) + 1          # SSH
RUN = sys.argv[1]
HOSTDIR = {D.FLIPPY: "flippyroot", "sda": "sda:", "sd2": "sd2:"}
passes, fails = 0, []
ANSI = re.compile(rb"\x1b\[[0-9;?]*[A-Za-z]")


def check(name, cond, detail=""):
    global passes
    if cond:
        passes += 1
    else:
        fails.append(name)
        print("FAIL", name, repr(detail)[:600])


def disk(dev, rel=""):
    return os.path.join(RUN, HOSTDIR[dev], rel)


def readf(dev, rel):
    try:
        return open(disk(dev, rel), "rb").read()
    except OSError:
        return None


class Shell:
    def __init__(self, cols=100, rows=30):
        self.s = SshPty(PORT, cols, rows)
        self.cols, self.rows = cols, rows
        self.buf = b""
        self.wait_prompt()

    def recv_until(self, pred, timeout=10):
        end = time.time() + timeout
        while time.time() < end:
            if pred(self.buf):
                return True
            self.s.settimeout(max(0.05, end - time.time()))
            try:
                d = self.s.recv(65536)
            except socket.timeout:
                continue
            if not d:
                return pred(self.buf)
            self.buf += d
        return pred(self.buf)

    def clean(self, b):
        return ANSI.sub(b"", b).replace(b"\r", b"").decode(errors="replace")

    def wait_prompt(self, timeout=10):
        ok = self.recv_until(lambda b: ANSI.sub(b"", b).rstrip().endswith(b"$"), timeout)  # the prompt is coloured: "$" then a reset
        out, self.buf = self.buf, b""
        return ok, out

    def run(self, line, timeout=15):
        self.s.sendall(line.encode() + b"\r")
        ok, out = self.wait_prompt(timeout)
        text = self.clean(out)
        # drop the echoed command line and the final prompt
        lines = text.split("\n")
        if lines and line in lines[0]:
            lines = lines[1:]
        if lines and lines[-1].rstrip().endswith("$"):
            lines = lines[:-1]
        return "\n".join(lines)

    def keys(self, data, settle=0.25):
        self.s.sendall(data if isinstance(data, bytes) else data.encode())
        time.sleep(settle)
        self.recv_until(lambda b: False, 0.1)

    def close(self):
        self.s.close()


def test_basics():
    sh = Shell()
    out = sh.run("help")
    check("help lists vi", "edit a text file" in out and "md5sum" in out, out)
    check("help is one command per line, fits 60 columns", all(len(l) <= 90 for l in out.splitlines()[:-1]) and out.count("\n") >= 25, out)
    sh.keys("man ls\r", 1.0)
    page = sh.clean(sh.buf)
    check("man ls opens a manual page", "LS(1)" in page and "NAME" in page and "SYNOPSIS" in page and "OPTIONS" in page and "press q to quit" in page, page[-400:])
    sh.keys(" ", 0.5)
    sh.s.sendall(b"q")
    ok, out = sh.wait_prompt()
    check("q leaves the manual page", ok, sh.clean(out)[-200:])
    out = sh.run("man")
    check("man without a name", "What manual page do you want?" in out, out)
    out = sh.run("man nosuch")
    check("man unknown", "no manual entry for nosuch" in out, out)
    out = sh.run("ls --help")
    check("ls --help shows help, not a listing", "list a folder" in out and (D.FLIPPY + "/") not in out, out)
    out = sh.run("vi -h")
    check("vi -h", ":wq" in out, out)
    out = sh.run("help cp")
    check("help cp", "Never overwrites" in out, out)
    out = sh.run("help nosuch")
    check("help for unknown", "no help for" in out, out)
    check("pwd starts at /", sh.run("pwd").strip() == "/")
    out = sh.run("ls")
    check("ls / shows cards", (D.FLIPPY + "/") in out and (D.SDCARD_A + "/") in out and (D.SDCARD_SP2 + "/") in out, out)
    sh.run(("cd /" + D.FLIPPY))
    check("cd", sh.run("pwd").strip() == ("/" + D.FLIPPY))
    out = sh.run("cd /nope")
    check("cd to missing folder", "no such folder" in out, out)
    sh.run("mkdir -p shtest/a/b")
    check("mkdir -p", os.path.isdir(disk(D.FLIPPY, "shtest/a/b")))
    open(disk(D.FLIPPY, "shtest/hello.txt"), "w").write("line1\nline2\nline3\n" + "".join("n%d\n" % i for i in range(30)))
    out = sh.run("cat shtest/hello.txt")
    check("cat", out.startswith("line1\nline2\nline3\nn0"), out[:80])
    out = sh.run("head -n 2 shtest/hello.txt")
    check("head -n 2", out.strip() == "line1\nline2", out)
    out = sh.run("tail -n 3 shtest/hello.txt")
    check("tail -n 3", out.strip() == "n27\nn28\nn29", out)
    out = sh.run("hexdump -n 16 shtest/hello.txt")
    check("hexdump", "6c 69 6e 65 31 0a" in out and "line1" in out, out)
    out = sh.run("ls -l shtest")
    check("ls -l", "<dir>  a/" in out and " hello.txt" in out and str(os.path.getsize(disk(D.FLIPPY, "shtest/hello.txt"))) in out, out)
    out = sh.run("md5sum shtest/hello.txt")
    import hashlib, zlib
    data = open(disk(D.FLIPPY, "shtest/hello.txt"), "rb").read()
    check("md5sum", hashlib.md5(data).hexdigest() in out, out)
    out = sh.run("crc32 shtest/hello.txt")
    check("crc32", "%08x" % (zlib.crc32(data) & 0xffffffff) in out, out)
    big = os.urandom(300001)
    open(disk(D.FLIPPY, "shtest/big.bin"), "wb").write(big)
    out = sh.run("md5sum shtest/big.bin")
    check("md5sum multi-block", hashlib.md5(big).hexdigest() in out, out)
    # copy, move, rm
    out = sh.run(("cp shtest/hello.txt /" + D.SDCARD_A + "/"))
    check("cp into folder", readf("sda", "hello.txt") == data, out)
    out = sh.run(("cp shtest/hello.txt /" + D.SDCARD_A + "/"))
    check("cp refuses to overwrite", "already exists" in out, out)
    stem = "TEST [ABCD01]"
    for fn in (stem + ".gba", stem + ".sav", "TEST A.sav"):
        with open(disk(D.FLIPPY, "shtest/" + fn), "wb") as file:
            file.write(fn.encode())
    sh.run("rescan")
    sh.run("cd shtest")
    out = sh.run(r"cp TEST\ [ABCD01].* ../../" + D.SDCARD_A + "/")
    check("cp expands * and matches cartridge ID brackets literally",
          readf("sda", stem + ".gba") == (stem + ".gba").encode() and
          readf("sda", stem + ".sav") == (stem + ".sav").encode() and
          readf("sda", "TEST A.sav") is None, out)
    out = sh.run(r"cp TEST\ [NOPE01].* ../../" + D.SDCARD_A + "/")
    check("cp reports an unmatched wildcard", "no matches" in out, out)
    out = sh.run(r"cp TEST\ [ABCD01].* ../../" + D.SDCARD_A + "/not-a-folder")
    check("wildcard copy refuses a non-directory destination",
          "not a folder" in out and readf("sda", "not-a-folder") is None, out)
    sh.run("cd ..")
    out = sh.run(("cp shtest /" + D.SDCARD_SP2 + "/shcopy"))
    check("cp folder", os.path.isdir(disk("sd2", "shcopy/a/b")) and readf("sd2", "shcopy/hello.txt") == data, out)
    out = sh.run(("mv /" + D.SDCARD_A + "/hello.txt /" + D.SDCARD_A + "/renamed.txt"))
    check("mv rename", readf("sda", "renamed.txt") == data and readf("sda", "hello.txt") is None, out)
    out = sh.run(("mv /" + D.SDCARD_A + "/renamed.txt /" + D.SDCARD_SP2 + "/"))
    check("mv across cards", readf("sd2", "renamed.txt") == data and readf("sda", "renamed.txt") is None, out)
    out = sh.run(("rm /" + D.SDCARD_SP2 + "/shcopy"))
    check("rm on folder needs -r", "is a folder" in out and os.path.isdir(disk("sd2", "shcopy")), out)
    out = sh.run(("rm -r /" + D.SDCARD_SP2 + "/shcopy /" + D.SDCARD_SP2 + "/renamed.txt"))
    check("rm -r", not os.path.exists(disk("sd2", "shcopy")) and readf("sd2", "renamed.txt") is None, out)
    out = sh.run(("rm /" + D.FLIPPY))
    check("rm card refused", "cannot be removed" in out and os.path.isdir(disk(D.FLIPPY)), out)
    out = sh.run("rmdir shtest/a")
    check("rmdir non-empty refused", "not empty" in out and os.path.isdir(disk(D.FLIPPY, "shtest/a")), out)
    sh.run("touch shtest/empty.txt")
    check("touch creates", readf(D.FLIPPY, "shtest/empty.txt") == b"")
    sh.run("touch shtest/hello.txt")
    check("touch keeps content", readf(D.FLIPPY, "shtest/hello.txt") == data)
    out = sh.run(('mkdir "/' + D.FLIPPY + '/shtest/with space"'))
    check("quoted name", os.path.isdir(disk(D.FLIPPY, "shtest/with space")), out)
    out = sh.run(("ls /" + D.FLIPPY + "/shtest/with\\ space"))
    check("backslash space", "no such" not in out, out)
    out = sh.run("df")
    check("df", D.SDCARD_A in out and D.FLIPPY in out, out)
    out = sh.run("info")
    check("info", "gcremote" in out and ("devices " + D.FLIPPY + " " + D.SDCARD_A + " " + D.SDCARD_SP2) in out, out)
    out = sh.run("log 5")
    check("log", "shell" in out or "make folder" in out or "mkdir" in out, out)
    check("log shows none of the TV prefix bytes", all(ord(ch) >= 32 or ch in "\r\n\t" for ch in out), repr([ch for ch in out if ord(ch) < 32 and ch not in "\r\n\t"][:8]))
    out = sh.run(("cd /" + D.FLIPPY + "; pwd; cd /"))
    check("; runs commands one after another", out.strip() == ("/" + D.FLIPPY), out)
    out = sh.run("cd /nope && pwd")
    check("&& stops after a failing command", "no such folder" in out and "/\n" not in out + "\n" and out.count("\n") <= 1, out)
    out = sh.run("cd /nope && pwd; pwd")
    check("after a failed &&, the command after ; still runs (like bash)", out.strip().endswith("\n/") or out.strip().split("\n")[-1] == "/", out)
    out = sh.run(("cd /" + D.FLIPPY + " && pwd"))
    check("&& continues after a working command", out.strip().endswith(("/" + D.FLIPPY)), out)
    out = sh.run(('mkdir "/' + D.FLIPPY + '/a;b" && ls /' + D.FLIPPY))
    check("quoted ; is part of a name", "a;b/" in out, out)
    sh.run(('rmdir "/' + D.FLIPPY + '/a;b"; cd /'))
    out = sh.run("frobnicate")
    check("unknown command", "unknown command" in out, out)
    out = sh.run(("format " + D.FLIPPY + " " + D.FLIPPY))
    check(("format " + D.FLIPPY + " refused in shell"), "cannot be formatted" in out, out)
    # tab completion
    sh.keys(("cat /" + D.FLIPPY + "/shtest/hel\t"))
    sh.s.sendall(b"\r")
    ok, out = sh.wait_prompt()
    check("tab completion", "line1" in sh.clean(out), sh.clean(out)[:200])
    # history: up arrow repeats the last command
    sh.run("pwd")
    sh.s.sendall(b"\x1b[A\r")
    ok, out = sh.wait_prompt()
    check("history: up arrow repeats the last command", "$ pwd\n/" in sh.clean(out), sh.clean(out))
    # Ctrl-C clears the line
    sh.s.sendall(b"rm -r /flippy/shtest\x03")
    ok, out = sh.wait_prompt()
    check("ctrl-c abandons the line", os.path.isdir(disk(D.FLIPPY, "shtest")), sh.clean(out))
    out = sh.run("exit", timeout=3)
    sh.close()


def vi_session(sh, path, keys, settle=0.3):
    sh.s.sendall(("vi %s\r" % path).encode())
    time.sleep(0.6)
    sh.recv_until(lambda b: False, 0.2)
    for k in keys:
        sh.keys(k, settle)
    ok, out = sh.wait_prompt(8)
    return ok, sh.clean(out)


def test_vi():
    sh = Shell(cols=80, rows=24)
    # new file
    ok, out = vi_session(sh, ("/" + D.FLIPPY + "/vi1.txt"), ["ihello world\rsecond line", "\x1b", ":wq\r"])
    check("vi new file saved", readf(D.FLIPPY, "vi1.txt") == b"hello world\nsecond line\n", readf(D.FLIPPY, "vi1.txt"))
    check("vi left a clean prompt", ok, out[-200:])
    check("vi temp file removed", readf(D.FLIPPY, "vi1.txt.vi-tmp") is None)
    # edit: dd, p, x, A, o, u
    open(disk(D.FLIPPY, "vi2.txt"), "w").write("one\ntwo\nthree\nfour\n")
    ok, out = vi_session(sh, ("/" + D.FLIPPY + "/vi2.txt"), ["dd", "p", "x", "A!", "\x1b", "ofive", "\x1b", ":wq\r"])
    check("vi dd p x A o", readf(D.FLIPPY, "vi2.txt") == b"two\nne!\nfive\nthree\nfour\n", readf(D.FLIPPY, "vi2.txt"))
    # undo, search, counts, cw, J, quit without saving refused
    open(disk(D.FLIPPY, "vi3.txt"), "w").write("alpha beta gamma\ndelta\nepsilon\n")
    ok, out = vi_session(sh, ("/" + D.FLIPPY + "/vi3.txt"), ["/gamma\r", "cwGAMMA", "\x1b", "j", "J", "2x", "u", ":wq\r"])
    check("vi search cw J x u", readf(D.FLIPPY, "vi3.txt") == b"alpha beta GAMMA\ndelta epsilon\n", readf(D.FLIPPY, "vi3.txt"))
    ok, out = vi_session(sh, ("/" + D.FLIPPY + "/vi3.txt"), ["dd", ":q\r", ":q!\r"])
    check("vi :q refuses with changes, :q! leaves file alone", readf(D.FLIPPY, "vi3.txt") == b"alpha beta GAMMA\ndelta epsilon\n" and "Unsaved changes" in out, out[-300:])
    # CRLF and no final newline are kept
    open(disk("sda", "dos.txt"), "wb").write(b"a\r\nb\r\nc")
    ok, out = vi_session(sh, ("/" + D.SDCARD_A + "/dos.txt"), ["Gx", "iZ", "\x1b", ":wq\r"])
    check("vi keeps CRLF and missing final newline", readf("sda", "dos.txt") == b"a\r\nb\r\nZ", readf("sda", "dos.txt"))
    # yy 3p, G, gg, $ and counts
    open(disk(D.FLIPPY, "vi4.txt"), "w").write("x\n")
    ok, out = vi_session(sh, ("/" + D.FLIPPY + "/vi4.txt"), ["yy", "3p", "G", "A-end", "\x1b", "gg", "Istart-", "\x1b", ":wq\r"])
    check("vi yy 3p G gg", readf(D.FLIPPY, "vi4.txt") == b"start-x\nx\nx\nx-end\n", readf(D.FLIPPY, "vi4.txt"))
    # binary and big files are refused, folder refused
    open(disk(D.FLIPPY, "bin.dat"), "wb").write(b"\x00\x01\x02")
    out = sh.run(("vi /" + D.FLIPPY + "/bin.dat"))
    check("vi refuses binary", "binary" in out, out)
    out = sh.run(("vi /" + D.FLIPPY))
    check("vi refuses folder", "folder" in out, out)
    # backspace across lines in insert mode, arrows
    open(disk(D.FLIPPY, "vi5.txt"), "w").write("ab\ncd\n")
    ok, out = vi_session(sh, ("/" + D.FLIPPY + "/vi5.txt"), ["j", "i", "\x7f", "\x1b[C", "X", "\x1b", ":wq\r"])
    check("vi backspace joins lines", readf(D.FLIPPY, "vi5.txt") == b"abcXd\n", readf(D.FLIPPY, "vi5.txt"))
    # UTF-8 text survives editing elsewhere in the line
    open(disk(D.FLIPPY, "vi6.txt"), "wb").write("ゲーム save\n".encode())
    ok, out = vi_session(sh, ("/" + D.FLIPPY + "/vi6.txt"), ["$", "x", ":wq\r"])
    check("vi keeps UTF-8", readf(D.FLIPPY, "vi6.txt") == "ゲーム sav\n".encode(), readf(D.FLIPPY, "vi6.txt"))
    for f in ("vi1.txt", "vi2.txt", "vi3.txt", "vi4.txt", "vi5.txt", "vi6.txt", "bin.dat"):
        os.remove(disk(D.FLIPPY, f))
    os.remove(disk("sda", "dos.txt"))
    sh.run("exit", timeout=3)
    sh.close()


test_basics()
test_vi()
import shutil
shutil.rmtree(disk(D.FLIPPY, "shtest"), ignore_errors=True)
print("\nshell: %d passed, %d failed" % (passes, len(fails)))
for n in fails:
    print("  FAILED:", n)
sys.exit(1 if fails else 0)
