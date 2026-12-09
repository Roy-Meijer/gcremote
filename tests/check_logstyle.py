#!/usr/bin/env python3
"""Static check of the log style (local/LOG-STYLE.md section 3, source/logfmt.h): reads the C sources and the docs and fails on a text that breaks
a rule. usage: check_logstyle.py   (run by tests/check_logstyle.sh, which tests/run.sh calls)

Rules are grouped by the step of the change list that made them true; ACTIVE_STEP is the last step that is finished, so a rule of a later
step is not checked yet. Every finding prints file:line and the rule.
"""
import os
import re
import sys

ACTIVE_STEP = 7
HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, "..")
SKIP = ("flippy.c", "flippy.h", "sidestep.c", "cacerts.h")          # vendored or not ours
CODE = [f for f in sorted(os.listdir(os.path.join(ROOT, "source"))) if f.endswith((".c", ".h", ".S")) and f not in SKIP]
DOCS = ["README.md", "DEVELOPING.md", os.path.join("package", "config-example.ini")]
LITERAL = re.compile(r'"((?:[^"\\\n]|\\.)*)"')
# the rules on string literals of the program: (first step it holds from, regex, message)
LITERAL_RULES = [
    (0, r"Gameboy|GameBoy|Game boy|game boy|GAMEBOY", "write 'Game Boy' with a capital B and a space"),
    (0, "[–—]", "no em-dash or en-dash in any text"),
    (2, r"\bGBP\b", "the Game Boy Player is written out"),
    (2, r"GBA \(", "the device is the Game Boy Player or the Game Boy Advance cable, never GBA (...)"),
    (2, r"\bdump(s|ed|ing)?\b", "a ROM is read: 'read', not 'dump'"),
    (3, r"\bSlot [AB]\b|\(port [0-9]\)|\(SP[12]\)", "slots are 'slot A', serial ports are '(serial port 2)'"),
    (3, r"\bSD in\b|\bcards? (found|removed)\b", "'SD card in slot A', and found / removed without the word card"),
    (3, r"\b(NOT|FAILED|WORKED|MOUNTED)\b", "no capitals for emphasis: the level colours the line"),
    (6, r"%l*l*[ud] Ki?B\b|%l*l*[ud] Mi?B\b|%l*l*[ud] bytes|%u Ki?B/s|\(%d\)", "sizes, speeds and times only through fmt_size / fmt_speed / fmt_time; no result numbers to a person", ("tvscreen.c",)),
    (7, r"^(?!GBA$|GB and GBA$|GBA only$).*\bGBA\b", "running text says Game Boy Advance; GBA only as a short label next to GB"),
    (7, r"(?<![Mm]emory )(?<!SD )(?<!SP2 )\bcards?\b(?!\.raw)", "a device in general is a device: card only in SD card, SP2 card (a Setup choice), memory card and card.raw"),
    (7, r"\d ?[KMGT]B\b|\b[KMG]B/s", "sizes count in 1024s: KiB, MiB, GiB; the network in bits: kbps, Mbps"),
]
DOC_RULES = [
    (0, "[–—]", "no em-dash or en-dash in any text"),
    (0, r"Gameboy|GameBoy", "write 'Game Boy' with a capital B and a space"),
    (7, r"(?<!`)(?<!GB and )\bGBA\b(?!`)(?! only)(?! Link Cable Dumper)", "running text says Game Boy Advance; GBA only as a short label next to GB"),
    (7, r"\d ?[KMGT]B\b|\b[KMG]B/s", "sizes count in 1024s: KiB, MiB, GiB; the network in bits: kbps, Mbps"),
]


def strip_comments(text):
    """C comments become spaces (newlines stay), so line numbers still match."""
    out, i, n = [], 0, len(text)
    while i < n:
        c = text[i]
        if c == '"':
            m = LITERAL.match(text, i)
            j = m.end() if m else i + 1
            out.append(text[i:j]); i = j
        elif c == "'":
            m = re.compile(r"'(?:[^'\\\n]|\\.)*'").match(text, i)
            j = m.end() if m else i + 1
            out.append(text[i:j]); i = j
        elif text.startswith("/*", i):
            j = text.find("*/", i + 2)
            j = n if j < 0 else j + 2
            out.append(re.sub(r"[^\n]", " ", text[i:j])); i = j
        elif text.startswith("//", i):
            j = text.find("\n", i)
            j = n if j < 0 else j
            out.append(" " * (j - i)); i = j
        else:
            out.append(c); i += 1
    return "".join(out)


CALL = re.compile(r"\blog_(info|warn|err|c|c_warn|c_err|smb)\s*\(")
CAPS_OK = ("GBA", "Game", "FTP", "SSH", "SFTP", "SCP", "SMB", "SD", "MMCE", "DHCP", "HTTPS", "GitHub", "NetBIOS", "Windows", "PC", "UTC", "DNS", "RETR", "STOR", "MKD",
           "DELE", "FORCE", "START", "NTP", "SITE")


def split_args(text, i):
    """The first two top-level arguments of the call whose "(" is just before index i, as source text."""
    depth, args, cur, j, n = 0, [], "", i, len(text)
    while j < n:
        c = text[j]
        if c == '"':
            m = LITERAL.match(text, j)
            cur += m.group(0); j = m.end(); continue
        if c == "'":
            m = re.compile(r"'(?:[^'\\\n]|\\.)*'").match(text, j)
            cur += m.group(0); j = m.end(); continue
        if c in "([{": depth += 1
        elif c in ")]}":
            if depth == 0:
                args.append(cur.strip()); return args
            depth -= 1
        elif c == "," and depth == 0:
            args.append(cur.strip()); cur = ""; j += 1
            if len(args) == 2: return args
            continue
        cur += c; j += 1
    return args


def check_calls(f, text, fail):
    for m in re.finditer(r"\bsay(_\w+)?\s*\(", text):                  # step 1: the word guessing say() is gone
        if m.group(0).startswith("say_level"): continue
        fail("source/" + f, text.count("\n", 0, m.start()) + 1, "say() is gone: log_info / log_warn / log_err (explicit level)", m.group(0))
    for m in CALL.finditer(text):
        kind = m.group(1)
        args = split_args(text, m.end())
        line = text.count("\n", 0, m.start()) + 1
        if len(args) < 2: continue
        subject, fmt = (args[0], args[1]) if not kind.startswith("c") else (None, args[1] if len(args) > 1 else "")
        if subject is not None and (subject.startswith(('"', "DEVL_")) or subject.endswith(".label")):
            fail("source/" + f, line, "use an LS_ word or a DEVN_ folder name as the subject, not a literal or device label", subject)
        lit = "".join(x for x in LITERAL.findall(fmt))
        if not fmt.startswith('"'): continue
        if lit.endswith("\\n"): fail("source/" + f, line, "no newline at the end of a log line", fmt)
        if lit.endswith("."): fail("source/" + f, line, "no ending period", fmt)
        if "..." in lit: fail("source/" + f, line, "no '...' in a log line", fmt)
        if re.match(r"[A-Z]", lit) and not lit.startswith(CAPS_OK): fail("source/" + f, line, "lower case after the colon (names keep their capital)", fmt)
        if ACTIVE_STEP >= 4 and re.search(r"\b(RETR|STOR|MKD|DELE|RMD|RNTO|MOVE|COPY)\b|-> %d|: %d\"?$", lit): fail("source/" + f, line, "client actions use the LV_ verbs and a reason, not command words or result numbers", fmt)
        if re.search(r"\b(NOT|WARNING|FAILED|WORKED|MOUNTED)\b", lit): fail("source/" + f, line, "no capitals for emphasis: the level colours the line", fmt)


def main():
    bad = 0

    def fail(path, line, msg, text=""):
        nonlocal bad
        bad += 1
        print("%s:%d: %s %s" % (path, line, msg, text[:100]))

    for f in CODE:
        raw = open(os.path.join(ROOT, "source", f), encoding="utf-8", errors="replace").read()
        text = strip_comments(raw)
        if f != "logfmt.h" and f != "tvscreen.c": check_calls(f, text, fail)
        for step, rx, msg, *skip in LITERAL_RULES:
            if step > ACTIVE_STEP or (skip and f in skip[0]):
                continue
            for m in LITERAL.finditer(text):
                if re.search(rx, m.group(1)):
                    fail("source/" + f, text.count("\n", 0, m.start()) + 1, msg, m.group(0))
    for f in DOCS:
        p = os.path.join(ROOT, f)
        if not os.path.exists(p):
            continue
        for ln, line in enumerate(open(p, encoding="utf-8", errors="replace").read().split("\n"), 1):
            for step, rx, msg in DOC_RULES:
                if step <= ACTIVE_STEP and re.search(rx, line):
                    fail(f, ln, msg, line.strip())
    print("logstyle: %d problems" % bad if bad else "logstyle: ok")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
