#!/usr/bin/env python3
"""Finds light that jumps from one frame to the next in a sequence taken with route_seq.txt (engine/gfx/vita/gfx_seq.c).

  seq_flicker.py seq_0.raw [--out DIR] [--step 6] [--top 12]

Each frame is cut into 8 x 8 pixel blocks. A block's jump at frame t is how far its brightness changes from t to t + 1 beyond
what it changes in the frames around (a slow camera changes every block a little, all the time): |d[t]| minus the largest of
|d[t-2..t-1]| and |d[t+1..t+2]|. A flash (up and down again) counts too: |d[t]| with d[t+1] of the other sign and about the
same size. Levels are 0..255. The whole picture's step is reported apart from the blocks', and is taken off them.
Prints the counts and the worst frames; --out saves the worst pairs side by side (game pictures: never commit them)."""
import argparse
import os
import struct
import sys

import numpy as np

B = 8


def load(path):
    with open(path, "rb") as f:
        if f.read(8) != b"OSKSEQ1\0":
            raise SystemExit(f"{path}: not a frame sequence")
        w, h, n, _ = struct.unpack("<4I", f.read(16))
        num = np.frombuffer(f.read(4 * n), "<u4")
        px = np.fromfile(f, np.uint8, n * w * h * 4)
    n = px.size // (w * h * 4)
    return num[:n], px[: n * w * h * 4].reshape(n, h, w, 4)[..., :3]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("seq")
    ap.add_argument("--out")
    ap.add_argument("--step", type=float, default=6.0, help="a jump, in levels of 255")
    ap.add_argument("--top", type=int, default=12)
    a = ap.parse_args()
    num, px = load(a.seq)
    n, h, w, _ = px.shape
    if n < 8:
        raise SystemExit("too few frames")
    bh, bw = h // B, w // B
    lum = np.empty((n, bh, bw), np.float32)
    k = np.array([0.2125, 0.7154, 0.0721], np.float32)
    for i in range(n):
        lum[i] = (px[i, : bh * B, : bw * B].astype(np.float32) @ k).reshape(bh, B, bw, B).mean((1, 3))
    mean = np.median(lum.reshape(n, -1), 1)
    gd = np.diff(lum, axis=0)
    screen = np.median(gd.reshape(n - 1, -1), 1)  # the whole picture's step (exposure, fades)
    d = gd - screen[:, None, None]
    ad = np.abs(d)
    around = np.zeros_like(ad)
    for o in (-2, -1, 1, 2):
        s = np.zeros_like(ad)
        if o < 0:
            s[-o:] = ad[:o]
        else:
            s[:-o] = ad[o:]
        around = np.maximum(around, s)
    jump = np.maximum(ad - around, 0)
    flash = np.zeros_like(ad)
    flash[:-1] = np.where(d[:-1] * d[1:] < 0, np.minimum(ad[:-1], ad[1:]), 0)
    J = np.maximum(jump, flash)
    J[:2] = J[-2:] = 0
    hit = J > a.step
    per = hit.sum((1, 2))
    dropped = int(np.sum(np.diff(num.astype(np.int64)) != 1))
    print(f"{a.seq}: {n} frames {w}x{h}, {dropped} gaps, brightness {mean.min():.1f}..{mean.max():.1f}")
    print(f"  whole picture: worst step {np.abs(screen).max():.2f}, reversals over 0.5: "
          f"{int(np.sum((screen[1:] * screen[:-1] < 0) & (np.abs(screen[1:]) > 0.5) & (np.abs(screen[:-1]) > 0.5)))}")
    print(f"  blocks jumping > {a.step:g}: {int(hit.sum())} in {int((per > 0).sum())} frames; "
          f"worst {J.max():.1f}; frames with 12+ blocks: {int((per >= 12).sum())}")
    order = [t for t in np.argsort(-per) if per[t]][: a.top]
    for t in order:
        ys, xs = np.nonzero(hit[t])
        print(f"  frame {t:4d}: {per[t]:4d} blocks, worst {J[t].max():5.1f}, mean change {d[t][hit[t]].mean():+6.1f}, "
              f"at x {xs.min() * B}-{xs.max() * B + B} y {ys.min() * B}-{ys.max() * B + B}")
    if a.out and order:
        from PIL import Image
        os.makedirs(a.out, exist_ok=True)
        base = os.path.splitext(os.path.basename(a.seq))[0]
        for t in order:
            m = np.repeat(np.repeat(np.clip(J[t] * 8, 0, 255).astype(np.uint8), B, 0), B, 1)
            m3 = np.zeros((h, w, 3), np.uint8)
            m3[: bh * B, : bw * B] = m[..., None]
            Image.fromarray(np.concatenate([px[t], px[t + 1], m3], 1)).resize((w * 6, h * 2)).save(f"{a.out}/{base}_{t:04d}.png")
        print(f"  pairs (before | after | jump) in {a.out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
