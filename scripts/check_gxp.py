#!/usr/bin/env python3
"""Finds a known psp2cgc code generation fault in compiled Vita shader programs (GXP).

  check_gxp.py FILE.gxp|DIR [...]    exit 1 and one line per fault when a program has it
  check_gxp.py --selftest            the decoder against known instruction words

It also stops a build in which one of the programs that nearly everything is drawn with has grown (MOST).

The fault: VPCK (pack) reads 32-bit floats from two register pairs, .xy from its first source and .zw from its second.
When .zw is needed psp2cgc -O3 can still leave the second source at its "unused" value, the immediate 0, so the
hardware packs zeros. That was the black hair of the 4-bone hair program (lit_skin_hair_pl4_nosh_b4_v: light * 0).
Vita3K reads the register after the first source instead and shows the right picture, so only this check or a real Vita
finds it. The way out is to word the Cg a little differently (inc_lit_vert.cg, OSK_HAIR).
"""
import glob
import os
import struct
import sys

F32 = 6           # source format
TEMP, IMM = 0, 2  # register banks: first source, second source with its extension bit
INTERNAL = 60     # temp pairs from here on are the internal registers i0-i2: 128 bit, all four components in one

# The primary instructions of what most vertices and pixels of a frame run through, and a tenth on top: 60 frames a second leave no
# more. From 1.1 to 1.5.1 the skinned ones carried 70 more for the light of furs that hardly anybody wears, and the cart ride to Helgen
# was late for every sixth frame. What only some things need goes into a twin of its own (the _edge programs).
MOST = {
    "litnm_skin_b1_v": 97, "litnm_skin_b4w2_v": 155, "litnm_skin_b4_v": 173, "litnm_skin_b24_v": 163, "litnm_skin_spec_b4_v": 178,
    "litnm_skin_spec_b24_v": 175, "lit_skin_b4_v": 158, "lit_skin_b24_v": 142, "lit_skin_hair_b4_v": 168, "litnm_skin_msn_ss_b4_v": 213,
    "litnm_skin_msn_tint_ss_b4_v": 219, "shadow_skin_b4_v": 55, "lit_v": 76, "lit_shi_v": 55, "lit_nt_shi_v": 63, "litnm_v": 75,
    "litnm_shi_v": 63, "litnm_spec_shi_v": 77, "lodmsn_v": 58, "lodmsn_f": 12, "treelod_v": 54, "foliage_v": 73, "foliage_shv_v": 111,
    "grass_v": 87, "terrain_shi_v": 46, "terrain_f": 18, "litnm_fast_f": 15, "litnm_spec_fast_f": 29, "litnm_fast_nosh_f": 12, "lit_f": 10,
    "lit_at_f": 17, "lit_nosh_f": 6, "effect2_v": 56, "effect2_f": 6, "particle2_v": 58,
}


def bits(w, lo, n):
    return (w >> lo) & ((1 << n) - 1)


def faulty(w):
    """True for a VPCK from 32-bit floats that uses .z/.w of a register pair whose second source is the immediate 0."""
    if bits(w, 59, 5) != 8 or bits(w, 41, 3) != F32:
        return False
    comp = (bits(w, 0, 1) | bits(w, 7, 1) << 1, bits(w, 16, 2), bits(w, 14, 2), bits(w, 19, 2))
    if not any(c >= 2 and bits(w, 34 + i, 1) for i, c in enumerate(comp)):
        return False
    if not bits(w, 49, 1) and bits(w, 30, 2) == TEMP and bits(w, 8, 6) >= INTERNAL:
        return False
    return bits(w, 48, 1) == 1 and bits(w, 28, 2) == IMM


def program(path):
    """The instruction words of a GXP's primary and secondary programs."""
    d = open(path, "rb").read()
    if d[:4] != b"GXP\0":
        raise SystemExit(f"{path}: not a GXP")
    out = []
    for at in (0x3C, 0x44):  # count, then the code's offset from its own field
        n, off = struct.unpack_from("<II", d, at)
        if n:
            out += struct.unpack_from(f"<{n}Q", d, at + 4 + off)
    return out


def selftest():
    bad = [0x40810D7E208A8780]            # pa4.xyzw = r14.zzzy, second source immediate 0
    good = [0x40800D7E008A8790,           # the same with r16 as the second source
            0x40810D7EA0800700,           # pa14.xxxx: no second source needed
            0x40810D7E2001BE00,           # i0.xyzx: an internal register
            0x40C00D7EA081860E,           # pa12.xyzx with pa14
            0x40C00D8CF2C32D5F]           # sa90.y, sa94.y
    assert all(faulty(w) for w in bad) and not any(faulty(w) for w in good)
    print("ok")


def main():
    args = sys.argv[1:]
    if args == ["--selftest"]:
        return selftest()
    if not args:
        raise SystemExit(__doc__)
    files = [f for a in args for f in (sorted(glob.glob(a + "/*.gxp")) if os.path.isdir(a) else [a])]
    n = 0
    for f in files:
        for i, w in enumerate(program(f)):
            if faulty(w):
                n += 1
                print(f"{f}: psp2cgc fault: instruction {i} ({w:016x}) packs .z/.w from an empty second source, "
                      "zeros on a real Vita (scripts/check_gxp.py)", file=sys.stderr)
        name = os.path.basename(f)[:-4]
        if name in MOST:
            with open(f, "rb") as g:
                size = struct.unpack_from("<I", g.read(0x40), 0x3C)[0]
            if size > MOST[name]:
                n += 1
                print(f"{f}: {size} instructions, more than the {MOST[name]} a program of nearly everything may have "
                      "(scripts/check_gxp.py MOST)", file=sys.stderr)
    if n:
        raise SystemExit(1)
    print(f"{len(files)} programs without the VPCK fault")


if __name__ == "__main__":
    main()
