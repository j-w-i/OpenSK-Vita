#!/usr/bin/env python3
"""Prints the paths of LIST that none of the PAKs holds (by osk_path_key), one a line.

    scripts/pak_missing.py LIST PAK...

Used by scripts/convert_all.py so an overlay texture pak only carries textures the game does not have yet. Missing paks
are skipped. Reads only.
"""
import os
import struct
import sys


def keys(path):
    with open(path, "rb") as f:
        h = f.read(64)
        n, toc = struct.unpack_from("<I", h, 8)[0], struct.unpack_from("<Q", h, 16)[0]
        f.seek(toc)
        b = f.read(n * 32)
    return {struct.unpack_from("<Q", b, i * 32)[0] for i in range(n)}


def path_key(p):  # osk_path_key (shared/include/osk/hash.h): FNV-1a 64 over the normalised path, top bit clear
    p = p.replace("\\", "/")
    if p[:5].lower() == "data/":
        p = p[5:]
    p = p.lstrip("/").lower()
    k = 0xCBF29CE484222325
    for c in p.encode():
        k = ((k ^ c) * 0x100000001B3) & (2**64 - 1)
    return k & (2**63 - 1)


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    have = set()
    for p in sys.argv[2:]:
        if os.path.exists(p):
            have |= keys(p)
    with open(sys.argv[1]) as f:
        for line in f:
            line = line.strip()
            if line and path_key(line) not in have:
                print(line)


main()
