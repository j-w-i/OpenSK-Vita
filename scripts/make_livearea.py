#!/usr/bin/env python3
"""Draws the VPK's LiveArea pictures (original art: a night sky, an aurora, snowy peaks) as 8-bit palette PNGs, which is
the only PNG kind the Vita's installer accepts for them.

    scripts/make_livearea.py [OUT_DIR]      (default engine/app/sce_sys)

Writes icon0.png (128x128), livearea/contents/bg.png (840x500), livearea/contents/startup.png (280x158) and
livearea/contents/template.xml. Standard library only; the output is deterministic.
"""
import math
import os
import struct
import sys
import zlib

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# 5x7 letters for the title
FONT = {
    "O": ["01110", "10001", "10001", "10001", "10001", "10001", "01110"],
    "P": ["11110", "10001", "10001", "11110", "10000", "10000", "10000"],
    "E": ["11111", "10000", "10000", "11110", "10000", "10000", "11111"],
    "N": ["10001", "11001", "10101", "10011", "10001", "10001", "10001"],
    "S": ["01111", "10000", "10000", "01110", "00001", "00001", "11110"],
    "K": ["10001", "10010", "10100", "11000", "10100", "10010", "10001"],
    "V": ["10001", "10001", "10001", "10001", "10001", "01010", "00100"],
    "I": ["11111", "00100", "00100", "00100", "00100", "00100", "11111"],
    "T": ["11111", "00100", "00100", "00100", "00100", "00100", "00100"],
    "A": ["01110", "10001", "10001", "11111", "10001", "10001", "10001"],
    "-": ["00000", "00000", "00000", "11111", "00000", "00000", "00000"],
    " ": ["00000"] * 7,
}


def lerp(a, b, t):
    return tuple(int(round(a[i] + (b[i] - a[i]) * t)) for i in range(3))


def hash01(x, y, seed=0):
    h = (x * 374761393 + y * 668265263 + seed * 2246822519) & 0xFFFFFFFF
    h = ((h ^ (h >> 13)) * 1274126177) & 0xFFFFFFFF
    return (h ^ (h >> 16)) / 4294967295.0


def smooth_noise(u, seed, octaves):
    v = 0.0
    for k, (f, a) in enumerate(octaves):
        ph = hash01(k, seed) * 6.2832
        v += a * math.sin(u * f * 6.2832 + ph)
    return v


def ridge_line(w, h, seed, base, amp, peak_at=None, peak_h=0.0):
    """y of a mountain ridge for every column: sharp-ish crests (|sin|), a few octaves"""
    out = []
    for x in range(w):
        u = x / w
        v = 0.0
        for k, (f, a) in enumerate(((1.1, 1.0), (2.7, 0.5), (6.3, 0.2), (13.0, 0.06))):
            ph = hash01(k, seed) * 6.2832
            v += a * (1.0 - abs(math.sin(u * f * 3.1416 + ph)))
        y = base - amp * v / 1.76
        if peak_at is not None:
            y = min(y, peak_h + 1.15 * abs(u - peak_at) + 0.02 * math.sin(u * 40.0))
        out.append(y * h)
    return out


def draw(w, h, title=None, scale=1.0, peak=True):
    sky_top, sky_bot = (6, 10, 30), (34, 58, 96)
    px = [[(0, 0, 0)] * w for _ in range(h)]
    for y in range(h):
        t = y / max(1, h - 1)
        for x in range(w):
            c = lerp(sky_top, sky_bot, t)
            # aurora: a soft green-teal curtain that waves across the sky
            u = x / w
            band = 0.30 + 0.05 * math.sin(u * 7.0) + 0.03 * math.sin(u * 19.0 + 1.0)
            d = (t - band) / 0.08
            a = math.exp(-d * d) * (0.45 + 0.55 * (0.5 + 0.5 * math.sin(u * 23.0 + 0.6 * math.sin(u * 61.0))))
            c = lerp(c, (80, 225, 170), min(1.0, a * 0.7))
            if hash01(x, y, 7) > 0.997 and t < 0.55:
                c = lerp(c, (235, 240, 255), 0.6 + 0.4 * hash01(y, x, 3))
            px[y][x] = c
    far = ridge_line(w, h, 3, 0.66, 0.22)
    near = ridge_line(w, h, 11, 0.90, 0.36, 0.60 if peak else None, 0.26)
    for x in range(w):
        r = max(2, w // 80)  # slope over a few columns: smooth light on the faces
        sf = (far[min(w - 1, x + r)] - far[max(0, x - r)]) / (2.0 * r) * (128.0 / h)
        sn = (near[min(w - 1, x + r)] - near[max(0, x - r)]) / (2.0 * r) * (128.0 / h)
        lf = max(0.0, min(1.0, 0.5 + sf * 0.9))
        ln = max(0.0, min(1.0, 0.5 + sn * 0.9))
        snow_far = h * (0.05 + 0.04 * (0.5 + 0.5 * smooth_noise(x / w, 2, ((9.0, 1.0), (23.0, 0.4)))))
        snow_near = h * (0.09 + 0.07 * (0.5 + 0.5 * smooth_noise(x / w, 4, ((7.0, 1.0), (19.0, 0.5)))))
        for y in range(h):
            if y >= far[x]:
                dy = y - far[x]
                if dy < snow_far:
                    c = lerp((120, 138, 172), (196, 208, 228), lf)
                else:
                    c = lerp((40, 52, 80), (62, 78, 110), lf)
                px[y][x] = lerp(c, (30, 44, 70), min(1.0, dy / (0.5 * h)) * 0.5)
            if y >= near[x]:
                dy = y - near[x]
                if dy < snow_near:
                    c = lerp((150, 170, 205), (240, 244, 252), ln)
                elif dy < snow_near + 3:
                    c = lerp((96, 110, 140), (150, 160, 180), ln)
                else:
                    c = lerp((22, 28, 44), (46, 56, 78), ln)
                    c = lerp(c, (12, 16, 28), min(1.0, (dy - snow_near) / (0.35 * h)))
                px[y][x] = c
    if title:
        letters = len(title)
        s = max(1, int(round(scale)))
        tw = letters * 6 * s - s
        x0, y0 = (w - tw) // 2, int(h * 0.12)
        for i, ch in enumerate(title):
            for r, row in enumerate(FONT[ch]):
                for c, bit in enumerate(row):
                    if bit == "1":
                        for dy in range(s):
                            for dx in range(s):
                                X, Y = x0 + (i * 6 + c) * s + dx, y0 + r * s + dy
                                if 0 <= X < w and 0 <= Y < h:
                                    px[Y][X] = (244, 246, 250)
                                if 0 <= X + s // 3 + 1 < w and 0 <= Y + s // 3 + 1 < h and px[Y + s // 3 + 1][X + s // 3 + 1] != (244, 246, 250):
                                    px[Y + s // 3 + 1][X + s // 3 + 1] = (6, 10, 24)
    return px


def adaptive(px):
    """an adaptive palette: the 256 most used colours at 4 bits a channel, every pixel to its nearest one"""
    from collections import Counter
    count = Counter((r >> 4, g >> 4, b >> 4) for row in px for (r, g, b) in row)
    keys = [k for k, _ in count.most_common(256)]
    pal = [tuple(v * 17 for v in k) for k in keys]
    near = {}

    def nearest(c):
        k = (c[0] >> 3, c[1] >> 3, c[2] >> 3)
        i = near.get(k)
        if i is None:
            i = min(range(len(pal)), key=lambda j: sum((pal[j][n] - c[n]) ** 2 for n in range(3)))
            near[k] = i
        return i

    return pal, [bytes(nearest(c) for c in row) for row in px]


def write_png(path, px):
    pal, rows = adaptive(px)
    assert len(pal) <= 256
    h, w = len(rows), len(rows[0])

    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)

    raw = b"".join(b"\0" + r for r in rows)
    data = (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 3, 0, 0, 0)) +
            chunk(b"PLTE", b"".join(struct.pack("BBB", *c) for c in pal)) + chunk(b"IDAT", zlib.compress(raw, 9)) +
            chunk(b"IEND", b""))
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as f:
        f.write(data)
    print(f"{path}: {w}x{h}, {len(pal)} colours, {len(data)} bytes")


TEMPLATE = """<?xml version="1.0" encoding="utf-8"?>
<livearea style="a1" format-ver="01.00" content-rev="1">
  <livearea-background>
    <image>bg.png</image>
  </livearea-background>
  <gate>
    <startup-image>startup.png</startup-image>
  </gate>
</livearea>
"""


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, "engine", "app", "sce_sys")
    write_png(os.path.join(out, "icon0.png"), draw(128, 128))
    write_png(os.path.join(out, "livearea", "contents", "bg.png"), draw(840, 500, "OPENSK VITA", 6))
    write_png(os.path.join(out, "livearea", "contents", "startup.png"), draw(280, 158, "OPENSK", 4))
    with open(os.path.join(out, "livearea", "contents", "template.xml"), "w") as f:
        f.write(TEMPLATE)


main()
