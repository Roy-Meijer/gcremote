"""The words of the log, read from source/logfmt.h (the one place that defines them).

LW_GBP becomes logfmt.LW_GBP ("Game Boy Player"), LS_FTP becomes logfmt.LS_FTP, LV_UPLOAD becomes logfmt.LV_UPLOAD. Nothing here is a copy:
change logfmt.h only. Also the number formats: size(), speed(), time_(), hex_() are the same rules as fmt_size / fmt_speed / fmt_time / fmt_hex
in source/logfmt.c (tests/test_logfmt.c checks the C side), so a golden test can build the expected text of a line.
"""
import os
import re

_HEADER = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "source", "logfmt.h")


def _load():
    text = open(_HEADER).read().replace("\\\n", " ")
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    defs = {}
    for m in re.finditer(r"^#define\s+(L[WSV]_\w+)\s+(.+)$", text, flags=re.M):
        defs[m.group(1)] = m.group(2).strip()

    def value(name):
        return "".join(tok[1:-1] if tok.startswith('"') else value(tok) for tok in re.findall(r'"(?:[^"\\]|\\.)*"|[A-Za-z_]\w*', defs[name]))

    g = globals()
    for name in defs:
        g[name] = value(name)


_load()


def _scaled(v, suffix=""):
    if v < 1024:
        return "%d bytes%s" % (v, suffix)
    k, div = 1, 1024
    while k < 3 and v >= div * 1024:
        div *= 1024
        k += 1
    tenths = (v * 10 + div // 2) // div
    if tenths >= 10240 and k < 3:
        tenths = (tenths + 512) // 1024
        k += 1
    unit = ["bytes", "KiB", "MiB", "GiB"][k]
    return "%d%s %s%s" % (tenths // 10, ".%d" % (tenths % 10) if tenths % 10 else "", unit, suffix)


def size(b):
    return _scaled(b)


def speed(b, ms):
    return _scaled(b * 1000 // (ms or 1), "/s")


def time_(ms):
    s = ms // 1000
    if ms < 1000:
        return "%d ms" % ms
    if s < 60:
        return "%d s" % s
    if s < 3600:
        return "%d min %d s" % (s // 60, s % 60) if s % 60 else "%d min" % (s // 60)
    m = (s % 3600) // 60
    return "%d h %d min" % (s // 3600, m) if m else "%d h" % (s // 3600)


def hex_(v, digits):
    return "0x%0*X" % (digits, v)
