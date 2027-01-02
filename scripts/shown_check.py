#!/usr/bin/env python3
"""Everything placed in the game: is it there at the start of a new game, and after the quests that turn things on?

  python3 scripts/shown_check.py --data ~/OpenSK-Vita-data                    the start
  python3 scripts/shown_check.py --data DIR --after "19e53.10 2610C.200"      and after these quests' stages (hex.decimal)
  python3 scripts/shown_check.py ... --list [REF,REF]                         every difference, or what is known about these

The engine's answers come from scenario 63 of test_ingame_quests_parity, the rule from the plugins: a thing with an enable
parent is there when its parent is (the other way round with the "opposite" flag), anything else unless it is marked as
initially disabled, and nothing that is deleted. What was done to a thing itself since wins over that and is counted apart:
a script has turned it, somebody took it, it was moved elsewhere. Exit 0 = no difference.
"""
import argparse, collections, os, struct, subprocess, sys, tempfile, zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(Path(__file__).resolve().parent))
import convert_all  # noqa: E402  (finds Skyrim)

SAID = {"ON": "a script has enabled it", "OFF": "a script has disabled it", "GONE": "a script has deleted it", "TAKEN": "it was taken", "AWAY": "it was moved elsewhere"}
MASTERS = ["skyrim.esm", "update.esm", "dawnguard.esm", "hearthfires.esm", "dragonborn.esm"]


def placed(path, order):
    """form id -> (flags, enable parent, its flags, cell or world above, base) of every REFR and ACHR of a plugin"""
    d = path.read_bytes()
    size = struct.unpack_from("<I", d, 4)[0]
    names = [x[:-1].decode("latin1").lower() for t, x in fields(d[24:24 + size]) if t == b"MAST"] + [path.name.lower()]
    index = [order.index(n) for n in names if n in order]

    def own(f):
        return index[min(f >> 24, len(index) - 1)] << 24 | f & 0xFFFFFF
    out = {}

    def walk(at, end, above):
        while at < end:
            t, n = d[at:at + 4], struct.unpack_from("<I", d, at + 4)[0]
            if t == b"GRUP":
                label, kind = struct.unpack_from("<Ii", d, at + 8)
                if kind != 0 or d[at + 8:at + 12] in (b"CELL", b"WRLD"):
                    walk(at + 24, at + n, own(label) if kind in (1, 6, 8, 9, 10) else above)
                at += n
                continue
            if t in (b"REFR", b"ACHR"):
                flags, form = struct.unpack_from("<II", d, at + 8)
                body = d[at + 24:at + 24 + n]
                if flags & 0x40000:
                    body = zlib.decompress(body[4:])
                parent = how = base = 0
                for k, x in fields(body):
                    if k == b"XESP":
                        parent, how = struct.unpack_from("<II", x)
                        parent = own(parent)
                    elif k == b"NAME":
                        base = own(struct.unpack_from("<I", x)[0])
                out[own(form)] = (flags, parent, how, above, base)
            at += 24 + n
    walk(24 + size, len(d), 0)
    return out


def fields(b):
    at, big = 0, None
    while at + 6 <= len(b):
        t, n = b[at:at + 4], struct.unpack_from("<H", b, at + 4)[0]
        if t == b"XXXX":
            big = struct.unpack_from("<I", b, at + 6)[0]
            at += 6 + n
            continue
        n = big if big is not None else n
        big = None
        yield t, b[at + 6:at + 6 + n]
        at += 6 + n


def main():
    a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    a.add_argument("--data", default=os.environ.get("OSK_DATA", str(Path.home() / "OpenSK-Vita-data")))
    a.add_argument("--exe", default=str(ROOT / "build/host/tests/test_ingame_quests_parity"))
    a.add_argument("--after", default="")
    a.add_argument("--saves", default="", help="a file with the paths of saves, one a line: the same for each of them")
    a.add_argument("--list", nargs="?", const="all", default="")
    o = a.parse_args()
    steam = Path(convert_all.default_data())
    if not (steam / "Skyrim.esm").is_file() or not (Path(o.data) / "records.osk").is_file():
        print(f"SKIP: no Skyrim in {steam} or no converted data in {o.data}")
        return 0
    with tempfile.TemporaryDirectory() as tmp:
        out = Path(tmp) / "shown"
        r = subprocess.run([o.exe, "--scenario", "63", "--data", o.data.rstrip("/") + "/"], stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                           env={**os.environ, "OSK_SHOWN_OUT": str(out), "OSK_SHOWN_AFTER": o.after, **({"OSK_SHOWN_SAVES": str(Path(o.saves).resolve())} if o.saves else {})})
        if r.returncode:
            print(r.stdout.decode(errors="replace")[-3000:])
            return 1
        lines = out.read_text().splitlines()
    sections, now = [], None
    for l in lines:
        if l[0] == "@":
            now = {}
            sections.append((l[2:], now))
        else:
            f, v, *said = l.split()
            now[int(f, 16)] = (None if v == "-" else v == "1", said[0] if said else "")
    dlc = any(1 < f >> 24 < 0x80 for f in sections[0][1])  # (from there on they are made in play)
    order = [m for m in MASTERS if (dlc or m in MASTERS[:2])]
    there = {p.name.lower(): p for p in steam.iterdir()}
    refs = {}
    for m in order:
        if m in there:
            refs.update(placed(there[m], order))
    bad = 0
    for title, engine in sections:
        memo = {}

        def rule(f, depth=0):
            """(there, how it is known): what was done to a thing itself wins over its parent"""
            if f in memo:
                return memo[f]
            flags, parent, how, _, _ = refs[f]
            if flags & 0x20:
                v = (False, "deleted")
            elif parent and parent in refs and depth < 16:
                up = rule(parent, depth + 1)
                v = (up[0] ^ bool(how & 1), "script" if up[1] == "script" else "parent")
            else:
                v = (not flags & 0x800, "flag")
            if not (flags & 0x20) and f in scripted:
                v = (scripted[f], "script")
            memo[f] = v
            return v
        # what was done to a thing itself: a script has turned or deleted it, the player took it, it was moved elsewhere
        scripted = {f: s == "ON" for f, (on, s) in engine.items() if s.isupper() and f in refs}
        wrong, counts, missing = [], collections.Counter(), 0
        for f, (on, s) in engine.items():
            if f not in refs:
                missing += 1
                continue
            want, why = rule(f)
            counts[why] += on is not None
            if on not in (None, want):
                wrong.append((f, on, want, why))
        by = [(f, on, engine[f][1]) for f, on in scripted.items() if on != (not refs[f][0] & 0x800)]
        print(f"{title}: {len(engine)} things, {sum(v[0] is not None for v in engine.values())} to be seen, {sum(v[0] is True for v in engine.values())} there; by " + ", ".join(f"{k} {n}" for k, n in counts.most_common())
              + f"; {len(by)} things a script has turned; {missing} not in the plugins; {len(wrong)} differences")
        if o.list == "all":
            for f, on, want, why in wrong:
                flags, parent, how, above, base = refs[f]
                print(f"  {f:08x} base {base:08x} in {above:08x}: {'there' if on else 'not there'}, should be {'there' if want else 'not there'} ({why}; flags {flags:x}, parent {parent:08x}/{how})")
            for f, on, how in by:
                print(f"  {f:08x} base {refs[f][4]:08x} in {refs[f][3]:08x}: {SAID[how]}")
        elif o.list:
            for f in (int(x, 16) for x in o.list.split(",")):
                print(f"  {f:08x}", engine.get(f), refs.get(f), rule(f) if f in refs else "")
        bad += len(wrong)
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
