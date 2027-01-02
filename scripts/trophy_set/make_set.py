#!/usr/bin/env python3
"""Makes engine/app/sce_sys/trophy/OSKV00001_00/TROPHY.TRP out of trophies.py, texts/ and pictures/ (needs Pillow and numpy).

The file is checked in, so the Vita build needs neither. Run this after a change to the texts or the pictures:
  python3 scripts/trophy_set/make_set.py [--sheet all.png]      (--sheet: every picture on one page, to look at)
"""
import io
import math
import os
import re
import sys

import numpy as np
from PIL import Image, ImageChops, ImageDraw, ImageFilter

import make_trp
from trophies import BASE, TROPHIES, texts

HERE = os.path.dirname(os.path.abspath(__file__))
COMM_ID, VERSION = 'OSKV00001', '01.00'
OUT = os.path.join(HERE, '..', '..', 'engine', 'app', 'sce_sys', 'trophy', COMM_ID + '_00', 'TROPHY.TRP')
TITLE = {None: 'OpenSK'}
DETAIL = 'The trophies of the PlayStation version, for OpenSK on the PS Vita.'
METAL = {'P': ((226, 238, 250), (120, 150, 186)), 'G': ((255, 222, 120), (186, 126, 28)),
         'S': ((232, 234, 238), (128, 134, 146)), 'B': ((232, 170, 118), (136, 76, 38))}  # top, bottom
ARGS = {'M': 2, 'L': 2, 'H': 1, 'V': 1, 'C': 6, 'S': 4, 'Q': 4, 'T': 2, 'A': 7, 'Z': 0}


def arc(x0, y0, rx, ry, turn, large, sweep, x1, y1):
    """An SVG elliptical arc as points (the specification's appendix B.2.4)."""
    if not rx or not ry or (x0, y0) == (x1, y1):
        return [(x1, y1)]
    rx, ry, c, s = abs(rx), abs(ry), math.cos(math.radians(turn)), math.sin(math.radians(turn))
    dx, dy = (x0 - x1) / 2, (y0 - y1) / 2
    px, py = c * dx + s * dy, c * dy - s * dx
    k = max(1.0, math.sqrt((px / rx) ** 2 + (py / ry) ** 2))
    rx, ry = rx * k, ry * k
    n = (rx * ry) ** 2 - (rx * py) ** 2 - (ry * px) ** 2
    f = math.sqrt(max(0.0, n / ((rx * py) ** 2 + (ry * px) ** 2))) * (-1 if bool(large) == bool(sweep) else 1)
    qx, qy = f * rx * py / ry, -f * ry * px / rx
    cx, cy = c * qx - s * qy + (x0 + x1) / 2, s * qx + c * qy + (y0 + y1) / 2
    a = math.atan2((py - qy) / ry, (px - qx) / rx)
    d = math.atan2((-py - qy) / ry, (-px - qx) / rx) - a
    d += 2 * math.pi if sweep and d < 0 else -2 * math.pi if not sweep and d > 0 else 0
    steps = max(4, int(abs(d) * 12))
    at = [(rx * math.cos(a + d * i / steps), ry * math.sin(a + d * i / steps)) for i in range(1, steps + 1)]
    return [(c * x - s * y + cx, s * x + c * y + cy) for x, y in at]


def outlines(d):
    """The closed outlines of an SVG path, curves as points."""
    tokens = re.findall(r'[A-Za-z]|[-+]?(?:\d+\.?\d*|\.\d+)(?:[eE][-+]?\d+)?', d)
    out, pts, x, y, cx, cy, cmd, i = [], [], 0.0, 0.0, 0.0, 0.0, '', 0
    while i < len(tokens):
        if tokens[i].isalpha():
            cmd, i = tokens[i], i + 1
        up, rel = cmd.upper(), cmd.islower()
        if up == 'Z':
            if pts:
                x, y = pts[0]
            cx, cy = x, y
            out.append(pts)
            pts = []
            continue
        a = [float(v) for v in tokens[i:i + ARGS[up]]]
        i += ARGS[up]
        ox, oy = (x, y) if rel else (0.0, 0.0)
        if not pts and up != 'M':
            pts = [(x, y)]
        if up == 'H':
            new, cx, cy = [(a[0] + ox, y)], a[0] + ox, y
        elif up == 'V':
            new, cx, cy = [(x, a[0] + oy)], x, a[0] + oy
        elif up == 'A':
            cx, cy = a[5] + ox, a[6] + oy
            new = arc(x, y, a[0], a[1], a[2], a[3], a[4], cx, cy)
        else:
            p = [(a[k] + ox, a[k + 1] + oy) for k in range(0, len(a), 2)]
            if up in 'ST':
                p.insert(0, (2 * x - cx, 2 * y - cy))
            cx, cy = p[-2] if up in 'CSQT' else p[-1]
            if up in 'CS':
                curve = lambda t: [sum(w * q[k] for w, q in zip(((1 - t) ** 3, 3 * t * (1 - t) ** 2, 3 * t * t * (1 - t), t ** 3), [(x, y)] + p)) for k in (0, 1)]
                new = [tuple(curve(t / 12)) for t in range(1, 13)]
            elif up in 'QT':
                curve = lambda t: [sum(w * q[k] for w, q in zip(((1 - t) ** 2, 2 * t * (1 - t), t * t), [(x, y)] + p)) for k in (0, 1)]
                new = [tuple(curve(t / 12)) for t in range(1, 13)]
            else:
                new = p
        if up == 'M':
            if pts:
                out.append(pts)
            pts, cmd = [], 'l' if rel else 'L'
        pts += new
        x, y = new[-1]
    return [o for o in out + [pts] if len(o) > 2]


def mask(name, size, inner):
    """The picture as a mask of size x size, its 512 units `inner` pixels wide in the middle (non-zero winding)."""
    d = ' '.join(re.findall(r'\sd="([^"]*)"', open(os.path.join(HERE, 'pictures', name + '.svg')).read()))
    big, k, o = size * 4, inner * 4 / 512, (size - inner) * 2
    wind = np.zeros((big, big), np.int16)
    for pts in outlines(d):
        one = Image.new('1', (big, big))
        ImageDraw.Draw(one).polygon([(x * k + o, y * k + o) for x, y in pts], fill=1)
        area = sum(p[0] * q[1] - q[0] * p[1] for p, q in zip(pts, pts[1:] + pts[:1]))
        wind += np.asarray(one).astype(np.int16) * (1 if area > 0 else -1)
    return Image.fromarray(np.where(wind != 0, 255, 0).astype(np.uint8)).resize((size, size), Image.LANCZOS)


def fade(w, h, top, bottom):
    t = np.linspace(0, 1, h)[:, None, None]
    return Image.fromarray(np.broadcast_to(np.round(np.array(top) * (1 - t) + np.array(bottom) * t), (h, w, 3)).astype(np.uint8))


def stamp(im, shape, metal):
    """The shape in metal, with a shadow below it."""
    shadow = ImageChops.offset(shape, 0, 3).filter(ImageFilter.GaussianBlur(3))
    im.paste((6, 7, 10), (0, 0), shadow)
    im.paste(fade(im.width, im.height, *metal), (0, 0), shape)


def frame(w, h, r, line):
    big = Image.new('L', (w * 4, h * 4))
    ImageDraw.Draw(big).rounded_rectangle((20, 20, w * 4 - 21, h * 4 - 21), r * 4, outline=255, width=line * 4)
    return big.resize((w, h), Image.LANCZOS)


def png(im):
    b = io.BytesIO()
    im.quantize(128, dither=Image.Dither.NONE).convert('RGBA').save(b, 'PNG', optimize=True)  # (few colours: a third of the size)
    return b.getvalue()


def picture(grade, name):
    im = fade(240, 240, (46, 52, 64), (18, 20, 27))
    stamp(im, frame(240, 240, 20, 5), METAL[grade])
    stamp(im, mask(name, 240, 160), METAL[grade])
    return im


def title_picture():
    im = fade(320, 176, (46, 52, 64), (18, 20, 27))
    stamp(im, frame(320, 176, 18, 4), METAL['P'])
    shape = Image.new('L', (320, 176))
    for name, x in (('spiked-dragon-head', 24), ('laurels-trophy', 168)):
        shape.paste(mask(name, 128, 118), (x, 24))
    stamp(im, shape, METAL['P'])
    return im


def main():
    ims = [picture(t[0], t[1]) for t in TROPHIES]
    if '--sheet' in sys.argv:
        sheet = Image.new('RGB', (10 * 124, 8 * 124), (90, 90, 90))
        for i, im in enumerate(ims):
            sheet.paste(im.resize((120, 120), Image.LANCZOS), (i % 10 * 124 + 2, i // 10 * 124 + 2))
        sheet.paste(title_picture().resize((218, 120), Image.LANCZOS), (6 * 124 + 2, 7 * 124 + 2))
        sheet.save(sys.argv[sys.argv.index('--sheet') + 1])
    about, rows = {None: DETAIL}, {None: [t[2:4] for t in TROPHIES]}
    for lang in make_trp.LANGUAGES:
        about[lang], rows[lang] = texts(lang)
    data = make_trp.build(COMM_ID, VERSION, TITLE, about, [(t[0], i < BASE) for i, t in enumerate(TROPHIES)], rows,
                          png(title_picture()), [png(im) for im in ims])
    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    with open(OUT, 'wb') as f:
        f.write(data)
    print(os.path.relpath(OUT), len(data), 'bytes')


if __name__ == '__main__':
    main()
