"""The device folder names, read from source/devnames.h (the one place that defines them).

DEVN_SDCARD_A becomes devnames.SDCARD_A, DEVN_ORDER becomes devnames.ORDER (a list), DEVN_FORMAT_LIST becomes
devnames.FORMAT_LIST (a string), DEVL_* become devnames.L_*. Nothing here is a copy: change devnames.h only.
"""
import os
import re

_HEADER = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "source", "devnames.h")


def _load():
    text = open(_HEADER).read().replace("\\\n", " ")
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    defs = {}
    for m in re.finditer(r"^#define\s+(DEV[NL]_\w+)\s+(.+)$", text, flags=re.M):
        defs[m.group(1)] = m.group(2).strip()

    def value(name):
        parts = []
        for tok in re.findall(r'"(?:[^"\\]|\\.)*"|[A-Za-z_]\w*|,', defs[name]):
            if tok == ",":
                parts.append(None)                      # list separator
            elif tok.startswith('"'):
                parts.append(tok[1:-1])
            else:
                parts.append(value(tok))
        if None in parts:                               # a comma list: DEVN_ORDER
            out, cur = [], ""
            for p in parts:
                if p is None:
                    out.append(cur)
                    cur = ""
                else:
                    cur += p
            out.append(cur)
            return out
        return "".join(parts)

    g = globals()
    for name in defs:
        g[name.replace("DEVN_", "").replace("DEVL_", "L_")] = value(name)


_load()
