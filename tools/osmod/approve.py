"""Print pins for individually reviewed local asset packages. Does not install anything."""
from pathlib import Path
import argparse
import re
import struct
import sys
import zlib

FOOT = struct.Struct("<8sHHIIII32sI")
INFO = struct.Struct("<48s16s128s32s32s32s32sI")
ID = re.compile(rb"[a-zA-Z0-9][a-zA-Z0-9_-]{0,30}")


def check(condition, reason):
    if not condition:
        raise ValueError(reason)


def fields(raw):
    value, end, _ = raw.partition(b"\0")
    check(end and all(32 <= x < 127 for x in value), "invalid text field")
    return value


def pin(path):
    with path.open("rb") as fd:
        length = fd.seek(0, 2)
        check(388 < length <= 128 * 1024 * 1024 + 388, "length")
        fd.seek(-388, 2)
        meta = fd.read(INFO.size)
        tail = fd.read(FOOT.size)
        sig, ver, kind, n, crc, at, extra, raw, expected = FOOT.unpack(tail)
        name = fields(raw)
        check(sig == b"OSMOD2\0\0" and ver == 2 and kind in (1, 6), "asset packages only")
        check(n + 388 == length and zlib.crc32(meta + tail[:60]) == expected, "header checksum")
        check((kind == 1 and not at and not extra) or
              (kind == 6 and at + extra == n and 64 <= extra <= 2 * 1024 * 1024), "preview range")
        check(ID.fullmatch(name), "ID")
        ident = name.decode("ascii")
        check(path.name.lower() == (ident + ".osmod").lower(), "file name must match ID")
        t = INFO.unpack(meta)
        check(t[-1] == 0, "unsupported flags")
        title, version, _, *refs = map(fields, t[:-1])
        check(title and version, "missing metadata")
        for ref in refs:
            check(not ref or (ID.fullmatch(ref) and ref.lower() != name.lower()), "dependency or conflict ID")
        fd.seek(0)
        actual = 0
        while n:
            chunk = fd.read(min(n, 131072))
            check(chunk, "incomplete file")
            actual = zlib.crc32(chunk, actual)
            n -= len(chunk)
        check(actual == crc, "payload checksum")
    return ident, expected


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("files", type=Path, nargs="+")
    args = parser.parse_args()
    check(len(args.files) <= 32, "too many packages")
    rows = [pin(path) for path in args.files]
    check(len({key.lower() for key, _ in rows}) == len(rows), "duplicate IDs")
    for key, checksum in rows:
        print(f"{key} {checksum:08x}")


if __name__ == "__main__":
    try:
        main()
    except (ValueError, OSError, struct.error) as exc:
        sys.exit(f"Cannot create approval list. {exc}")
