#!/usr/bin/env python3
"""Writes one OSKP pak with the entries of several (shared/include/osk/pak.h); on a key in more than one, the later pak wins.

    scripts/pak_merge.py [--like REF.osk] OUT.osk IN.osk...

Payloads are copied byte for byte (64-byte aligned), the TOC is sorted by key, source names are kept. Used to put a mesh
overlay and the textures it needs into one optional pak (scripts/build_furniture_fix.sh -> meshes_fix.osk).
--like REF.osk lays the payloads out in REF's file order (keys REF lacks go last): a rebuilt world pak keeps the
first-use order scripts/relayout_paks.sh gave the one it replaces (T-R2), so the stream thread still coalesces its reads.
"""
import struct
import sys

ALIGN = 64
MAGIC = 0x504B534F  # 'OSKP'


def read_pak(path):
    with open(path, "rb") as f:
        h = f.read(64)
        magic, ver, hsize, n, flags, toc, names_off, names_size, build = struct.unpack_from("<IHHIIQQQI", h, 0)
        if magic != MAGIC:
            raise SystemExit(f"{path}: not an OSKP pak")
        f.seek(toc)
        tb = f.read(n * 32)
        names = b""
        if names_off:
            f.seek(names_off)
            names = f.read(names_size)
        out = {}
        for i in range(n):
            key, off, size, raw, typ, fl, noff = struct.unpack_from("<QQIIHHI", tb, i * 32)
            f.seek(off)
            data = f.read(size)
            name = b""
            if noff != 0xFFFFFFFF and names:
                name = names[noff:names.index(b"\0", noff)]
            out[key] = (data, raw, typ, fl, name)
        return out, build


def file_order(path):
    """REF's keys in payload offset order."""
    with open(path, "rb") as f:
        h = f.read(64)
        n, toc = struct.unpack_from("<I", h, 8)[0], struct.unpack_from("<Q", h, 16)[0]
        f.seek(toc)
        tb = f.read(n * 32)
    ents = [struct.unpack_from("<QQ", tb, i * 32) for i in range(n)]
    return [k for k, off in sorted(ents, key=lambda e: e[1])]


def main():
    args = sys.argv[1:]
    like = None
    if len(args) >= 2 and args[0] == "--like":
        like, args = args[1], args[2:]
    if len(args) < 2:
        sys.exit(__doc__)
    merged = {}
    build = 0
    for p in args[1:]:
        entries, b = read_pak(p)
        merged.update(entries)
        build ^= b
    keys = sorted(merged)
    order = keys
    if like:
        seen = set()
        order = [k for k in file_order(like) if k in merged and not (k in seen or seen.add(k))]
        order += [k for k in keys if k not in seen]
    body = bytearray()
    off = 64
    toc = {}
    names = bytearray(b"\0")  # offset 0 = empty
    for k in order:
        data, raw, typ, fl, name = merged[k]
        pad = (-off) % ALIGN
        body += b"\0" * pad
        off += pad
        noff = 0xFFFFFFFF
        if name:
            noff = len(names)
            names += name + b"\0"
        toc[k] = struct.pack("<QQIIHHI", k, off, len(data), raw, typ, fl, noff)
        body += data
        off += len(data)
    pad = (-off) % ALIGN
    body += b"\0" * pad
    off += pad
    toc = b"".join(toc[k] for k in keys)
    toc_off = off
    names_off = toc_off + len(toc)
    hdr = struct.pack("<IHHIIQQQI", MAGIC, 1, 64, len(keys), 0, toc_off, names_off, len(names), build)
    hdr += b"\0" * (64 - len(hdr))
    with open(args[0], "wb") as f:
        f.write(hdr + body + toc + names)
    print(f"{args[0]}: {len(keys)} entries, {toc_off + len(toc) + len(names)} bytes")


main()
