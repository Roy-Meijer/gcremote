#!/usr/bin/env python3
"""Make the store images and opening.bnr (BNR1: 96x32 RGB5A3 banner + texts).
usage: make_banner.py <output dir> [--hero-only]"""
import os, struct, sys
from PIL import Image, ImageDraw, ImageFont

OUT = sys.argv[1] if len(sys.argv) > 1 else "."
MONO = "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf"
MONO_BOLD = "/usr/share/fonts/truetype/dejavu/DejaVuSansMono-Bold.ttf"
NAME, MAKER = "gcremote", "Roy Meijer"
DESC = "Storage devices and games over the network"
SLATE, TEXT, MINT, MUTED = "#13161B", "#F2F2EC", "#6FD08C", "#C4C8CF"
PROMPT = NAME + ":/"


def draw_prompt(draw, x, y, font):
    draw.text((x, y), PROMPT, font=font, fill=TEXT, anchor="ls")
    draw.text((x + draw.textlength(PROMPT, font=font), y), "$", font=font, fill=MINT, anchor="ls")


def small_banner():
    img = Image.new("RGB", (96, 32), SLATE)
    d = ImageDraw.Draw(img)
    font = ImageFont.truetype(MONO_BOLD, 13)
    left, top, right, bottom = d.textbbox((0, 0), PROMPT + "$", font=font, anchor="ls")
    draw_prompt(d, (img.width - left - right) // 2, (img.height - top - bottom) // 2, font)
    return img


def hero():
    img = Image.new("RGB", (640, 160), SLATE)
    draw = ImageDraw.Draw(img)
    title = ImageFont.truetype(MONO_BOLD, 66)
    caption = ImageFont.truetype(MONO, 19)
    draw_prompt(draw, 32, 95, title)
    draw.text((34, 129), DESC, font=caption, fill=MUTED, anchor="ls")

    center, top = 560, 16
    left = center - 24
    draw.rectangle((left, top, left + 47, top + 47), outline=MINT, width=3)
    port = [(2, 6), (4, 6), (4, 4), (6, 4), (6, 3), (10, 3), (10, 4), (12, 4), (12, 6), (14, 6), (14, 14), (2, 14)]
    draw.polygon([(left + x * 3, top + y * 3) for x, y in port], fill=MINT)
    for x in range(left + 11, left + 38, 6):
        draw.rectangle((x, top + 31, x + 2, top + 37), fill=SLATE)

    badge = ImageFont.truetype(MONO_BOLD, 17)
    for name, x, y in (("SMB", center - 32, 85), ("FTP", center + 32, 85), ("SSH", center, 119)):
        draw.rectangle((x - 27, y - 13, x + 27, y + 13), outline=MUTED, width=2)
        draw.text((x, y), name, font=badge, fill=TEXT, anchor="mm")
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
banner = small_banner()
banner.save(os.path.join(OUT, "banner.png"))
bnr = b"BNR1" + b"\0" * 0x1C + rgb5a3(banner)
bnr += text(NAME, 0x20) + text(MAKER, 0x20) + text(NAME, 0x40) + text(MAKER, 0x40) + text(DESC, 0x80)
assert len(bnr) == 0x1960
open(os.path.join(OUT, "opening.bnr"), "wb").write(bnr)
