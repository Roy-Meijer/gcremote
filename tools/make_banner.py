#!/usr/bin/env python3
"""Make the store images and opening.bnr (BNR1: 96x32 RGB5A3 banner + texts).
usage: make_banner.py <output dir> [--hero-only]"""
import os, struct, sys
from PIL import Image, ImageDraw, ImageFont

OUT = sys.argv[1] if len(sys.argv) > 1 else "."
BOLD = "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf"
MONO = "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf"
MONO_BOLD = "/usr/share/fonts/truetype/dejavu/DejaVuSansMono-Bold.ttf"
NAME, MAKER = "gcremote", "Roy Meijer"
DESC = "FTP, SFTP and SSH for the SD cards\nand memory cards, over the Broadband Adapter."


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
    d.text((x + 1, int(20 * s)), "SMB FTP SSH", font=small, fill=(200, 195, 245))
    return img


def hero():
    slate, text, mint, muted = "#13161B", "#F2F2EC", "#6FD08C", "#C4C8CF"
    img = Image.new("RGB", (640, 160), slate)
    draw = ImageDraw.Draw(img)
    title = ImageFont.truetype(MONO_BOLD, 66)
    caption = ImageFont.truetype(MONO, 19)
    prompt = "gcremote:/"
    draw.text((32, 95), prompt, font=title, fill=text, anchor="ls")
    draw.text((32 + draw.textlength(prompt, font=title), 95), "$", font=title, fill=mint, anchor="ls")
    draw.text((34, 129), "Storage devices and games over the network", font=caption, fill=muted, anchor="ls")

    center, top = 560, 16
    left = center - 24
    draw.rectangle((left, top, left + 47, top + 47), outline=mint, width=3)
    port = [(2, 6), (4, 6), (4, 4), (6, 4), (6, 3), (10, 3), (10, 4), (12, 4), (12, 6), (14, 6), (14, 14), (2, 14)]
    draw.polygon([(left + x * 3, top + y * 3) for x, y in port], fill=mint)
    for x in range(left + 11, left + 38, 6):
        draw.rectangle((x, top + 31, x + 2, top + 37), fill=slate)

    badge = ImageFont.truetype(MONO_BOLD, 17)
    for name, x, y in (("SMB", center - 32, 85), ("FTP", center + 32, 85), ("SSH", center, 119)):
        draw.rectangle((x - 27, y - 13, x + 27, y + 13), outline=muted, width=2)
        draw.text((x, y), name, font=badge, fill=text, anchor="mm")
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


hero().save(os.path.join(OUT, "hero.png"))
if "--hero-only" in sys.argv[2:]:
    sys.exit(0)
banner = draw(96, 32)
banner.save(os.path.join(OUT, "banner.png"))
bnr = b"BNR1" + b"\0" * 0x1C + rgb5a3(banner)
bnr += text(NAME, 0x20) + text(MAKER, 0x20) + text(NAME, 0x40) + text(MAKER, 0x40) + text(DESC, 0x80)
assert len(bnr) == 0x1960
open(os.path.join(OUT, "opening.bnr"), "wb").write(bnr)
