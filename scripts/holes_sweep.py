#!/usr/bin/env python3
"""Looks round in every interior and walled city from where a player can stand: is anything hidden that is in plain view?

  scripts/holes_sweep.py [--sim build/host/engine/app/osk-sim] [--data DIR] [--match Breezehome,000165A3] [--eyes 8] [--part 1/4]
                         [--jobs 2] [--out DIR] [--cities] [--voids]

Every eye looks 18 ways, once as the game draws the room and once with nothing hidden (engine/app/host/holes.h); a wall, a roof
or a floor that only the second has is a hole the player sees. --voids lists the places too where Skyrim itself has nothing.
Exit 1 when something is hidden wrongly.
OSK_HOLES_BY=8 in the environment: what the renderer leaves out in a heavy place instead (gfx_governor.h, at its harshest): shrubs, lamps and
banners far off are meant to go, a door, a gate or a wall is not.
"""
import argparse, collections, csv, mmap, os, struct, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parent))
from look_audit import toc

NAV = 0x4E4B534F  # OSKN
EYE = 118.0


def rooms(data):
    """{(world, cell or grid): the middles of the triangles one can stand on}"""
    d, t, _ = toc(str(data / "navmesh.osk"))
    out = {}
    for e in t:
        o = int(e["off"])
        if struct.unpack_from("<I", d, o)[0] != NAV:
            continue
        world, cell, gx, gy, _, nv, nt = struct.unpack_from("<IIhhIII", d, o + 8)
        vo, to = struct.unpack_from("<II", d, o + 52)
        v = np.frombuffer(d, "<f4", nv * 3, o + vo).reshape(-1, 3)
        tri = np.frombuffer(d, np.dtype([("v", "<u2", 3), ("f", "<u2"), ("n", "<i4", 3)]), nt, o + to)["v"]
        if nt:
            out[world, cell] = v[tri].mean(1)
    return out


def spread(p, n):
    """n of the points, each as far from those before it as can be"""
    pick = [int(np.argmin(np.linalg.norm(p - p.mean(0), axis=1)))]
    far = np.linalg.norm(p - p[pick[0]], axis=1)
    while len(pick) < min(n, len(p)) and far.max() > 96:
        pick.append(int(far.argmax()))
        far = np.minimum(far, np.linalg.norm(p - p[pick[-1]], axis=1))
    return p[pick]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--sim", default="build/host/engine/app/osk-sim")
    ap.add_argument("--data", default=os.environ.get("OSK_DATA", str(Path.home() / "OpenSK-Vita-data")))
    ap.add_argument("--match", default="")
    ap.add_argument("--eyes", type=int, default=8)
    ap.add_argument("--part", default="1/1")
    ap.add_argument("--jobs", type=int, default=2)
    ap.add_argument("--out", default="")
    ap.add_argument("--cities", action="store_true")
    ap.add_argument("--voids", action="store_true")
    a = ap.parse_args()
    data, out = Path(a.data), Path(a.out or tempfile.mkdtemp(prefix="holes_"))
    out.mkdir(parents=True, exist_ok=True)
    names, things = {}, collections.defaultdict(list)
    files = ["world_worlds_refs.csv"] if a.cities else ["interiors_refs.csv"]
    import re
    for ln in open(data / "interiors_report.txt", encoding="latin1"):
        m = re.match(r"  0x([0-9A-F]{8}) (\S+) +\"", ln)
        if m:
            names[int(m[1], 16)] = m[2]
    walk = rooms(data)
    places = []
    for (world, cell), p in walk.items():
        if a.cities == (world != 0) and (a.cities or cell in names):
            places.append((world, cell, f"{world:X}/{cell & 0xFFFF:X}" if a.cities else names[cell], p))
    if a.cities:  # the walled ones: what pvs.osk hides
        walled = {0x1A26F, 0x16BB4, 0x1691D, 0x16D71, 0x37EDF, 0x20EC5}
        by = collections.defaultdict(list)
        for w, c, n, p in places:
            if w in walled:
                by[w].append(p)
        places = [(w, 0, f"{w:08X}", np.concatenate(p)) for w, p in by.items()]
    want = [w.lower() for w in a.match.split(",") if w]
    places = [p for p in sorted(places, key=lambda p: p[2]) if not want or any(w in p[2].lower() or w == f"{p[1]:08x}" for w in want)]
    k, n = map(int, a.part.split("/"))
    places = places[k - 1::n]

    def run(j):
        f = out / f"in_{k}_{j}.txt"
        with open(f, "w") as h:
            for w, c, name, p in places[j::a.jobs]:
                eyes = spread(p, a.eyes)
                x, y, z = eyes[0]
                h.write(f"P {w:X} {c:X} {x:.0f} {y:.0f} {z + 8:.0f} {name}\n" + "".join(f"S {x:.0f} {y:.0f} {z + EYE:.0f}\n" for x, y, z in eyes))
        log = out / f"out_{k}_{j}.txt"
        env = dict(os.environ, OSK_HOLES=str(f), OSK_QUALITY=os.environ.get("OSK_QUALITY", "m3"), OSK_CONSOLE_RUN="tai")
        with open(log, "w") as h:
            rc = subprocess.run([a.sim, "--data", f"{data}/", "--fast"], stdout=h, stderr=subprocess.STDOUT, env=env).returncode
        text = log.read_text(errors="replace")
        if rc not in (0, 1) or "holes:" not in text:
            print(f"part {j} ended early (exit {rc}): {log}")
        return text.splitlines()

    with ThreadPoolExecutor(a.jobs) as ex:
        rows = [ln.split() for part in ex.map(run, range(a.jobs)) for ln in part if ln.startswith(("HOLE ", "VOID ", "PLACE "))]
    # nothing below either: a piece of the walk mesh behind the walls, where nobody gets to
    outside = {tuple(r[1:5]) for r in rows if r[0] == "VOID" and float(r[6]) < 0 and float(r[7]) > 10}
    rows = [r for r in rows if r[0] == "PLACE" or tuple(r[1:5]) not in outside]
    cells = {r[1] for r in rows if r[0] == "HOLE"}
    byname = {v: c for c, v in names.items()}
    ids = {byname.get(c, 0) for c in cells}
    for fn in files:
        for r in csv.reader(open(data / fn, encoding="latin1")):
            if r and r[0].startswith("0x") and (a.cities or int(r[0], 16) in ids):
                key = "" if a.cities else names.get(int(r[0], 16), "")
                things[key, round(float(r[9])), round(float(r[10])), round(float(r[11]))].append((r[1][2:], r[4]))
    worst = {}
    for r in rows:
        if r[0] != "HOLE":
            continue
        x, y, z = (round(float(q)) for q in r[8:11])
        who = things.get(("" if a.cities else r[1], x, y, z), [("?", f"{x} {y} {z}")])[0]
        s = worst.setdefault((r[1],) + who, [0, 0.0, ""])
        s[0] += 1
        if float(r[7]) > s[1]:
            s[1:] = [float(r[7]), " ".join(r[2:7])]
    for key, s in sorted(worst.items(), key=lambda q: -q[1][1]):
        print(f"{key[0]}: {key[1]} {key[2]} hidden in {s[0]} views, at most {s[1] / 10:.1f} % of the picture (eye and look {s[2]})")
    voids = collections.Counter(r[1] for r in rows if r[0] == "VOID")
    if a.voids:
        for c, m in voids.most_common():
            top = max((r for r in rows if r[0] == "VOID" and r[1] == c), key=lambda r: float(r[7]))
            print(f"void {c}: {m} views, at most {float(top[7]) / 10:.1f} % (eye and look {' '.join(top[2:7])})")
    missing = [r[1] for r in rows if r[0] == "PLACE" and r[2] != "ok"]
    print(f"{sum(r[0] == 'PLACE' for r in rows)} places, {len(worst)} things hidden in plain view in {len(cells)}, {len(voids)} places with an open side"
          + (f"; not reached: {' '.join(missing)}" if missing else "") + f"; {out}")
    return 1 if worst else 0


if __name__ == "__main__":
    sys.exit(main())
