#!/usr/bin/env python3
"""Make the store images and opening.bnr (BNR1: 96x32 RGB5A3 banner + texts).
usage: make_banner.py <output dir>"""
import os, struct, sys
from PIL import Image, ImageDraw, ImageFont

OUT = sys.argv[1] if len(sys.argv) > 1 else "."
BOLD = "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf"
NAME, MAKER = "gcremote", "Roy Meijer"
DESC = "FTP, SFTP, SSH and telnet for the SD cards\nand memory cards, over the Broadband Adapter."


def draw(w, h):
    img = Image.new("RGB", (w, h))
    d = ImageDraw.Draw(img)
    for y in range(h):
        t = y / (h - 1)
        d.line([(0, y), (w, y)], fill=(int(72 - 40 * t), int(52 - 30 * t), int(140 - 60 * t)))
    s = h / 32
    cx, cy, r = int(15 * s), h // 2, int(9 * s)
    d.polygon([(cx, cy - r), (cx + r, cy - r // 2), (cx, cy), (cx - r, cy - r // 2)], fill=(190, 180, 240))
    d.polygon([(cx - r, cy - r // 2), (cx, cy), (cx, cy + r), (cx - r, cy + r // 2)], fill=(120, 105, 200))
    d.polygon([(cx + r, cy - r // 2), (cx, cy), (cx, cy + r), (cx + r, cy + r // 2)], fill=(90, 75, 170))
    x = int(27 * s)
    size = int(15 * s)
    while ImageFont.truetype(BOLD, size).getlength(NAME) > w - x - 2 * s:
        size -= 1
    big = ImageFont.truetype(BOLD, size)
    small = ImageFont.truetype(BOLD, max(7, int(7 * s)))
    d.text((x, int(3 * s)), NAME, font=big, fill=(255, 255, 255))
    d.text((x + 1, int(20 * s)), "FTP SSH SFTP", font=small, fill=(200, 195, 245))
    return img


def rgb5a3(img):
    px = img.load()
    out = bytearray()
    for ty in range(0, 32, 4):
        for tx in range(0, 96, 4):
            for y in range(ty, ty + 4):
                for x in range(tx, tx + 4):
                    r, g, b = px[x, y][:3]
                    out += struct.pack(">H", 0x8000 | (r >> 3) << 10 | (g >> 3) << 5 | b >> 3)
    return bytes(out)


def text(s, n):
    b = s.encode("ascii")[:n - 1]
    return b + b"\0" * (n - len(b))


banner = draw(96, 32)
banner.save(os.path.join(OUT, "banner.png"))
draw(640, 160).save(os.path.join(OUT, "hero.png"))
bnr = b"BNR1" + b"\0" * 0x1C + rgb5a3(banner)
bnr += text(NAME, 0x20) + text(MAKER, 0x20) + text(NAME, 0x40) + text(MAKER, 0x40) + text(DESC, 0x80)
assert len(bnr) == 0x1960
open(os.path.join(OUT, "opening.bnr"), "wb").write(bnr)
