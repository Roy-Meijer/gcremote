"""A GBA cartridge header the payload accepts (gba/watch.h): the Nintendo logo at 0x04 and the header checksum at 0xBD.
The logo is read from watch.h, so there is one copy."""
import os, re
_h = open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "gba", "watch.h")).read()
_i = _h.index("watch_logo[156]")
LOGO = bytes(int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]{2})", _h[_i:_h.index("};", _i)]))
assert len(LOGO) == 156

def checksum(h): return (-(sum(h[0xA0:0xBD]) + 0x19)) & 0xFF

def make(title=b"TESTGAME    ", code=b"ATSE", maker=b"01"):
    h = bytearray(0xC0)
    h[4:4 + 156] = LOGO
    h[0xA0:0xAC] = title; h[0xAC:0xB0] = code; h[0xB0:0xB2] = maker; h[0xB2] = 0x96
    h[0xBD] = checksum(h)
    return h
