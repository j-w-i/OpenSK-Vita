#!/usr/bin/env python3
"""Looks through all converted meshes, materials, textures, placements and land for what would be seen as a fault: without a
Vita, in about a minute. Needs numpy.

  scripts/look_audit.py [--data DIR] [--all]     exit 1 when something was found; --all lists every case, not the 12 most used

Counted by how often a mesh stands in the world, so the first lines are what a player meets most."""
import argparse, collections, glob, mmap, os, struct, sys
from concurrent.futures import ProcessPoolExecutor
import numpy as np

MESH, TEX, CELL, TERRAIN = 1, 2, 3, 4
SUB = np.dtype([("vf", "<u4"), ("vc", "<u4"), ("xf", "<u4"), ("xc", "<u4"), ("mat", "<u2"), ("flags", "<u2"), ("sph", "<f4", 4)])
MAT = np.dtype([("diffuse", "<u8"), ("normal", "<u8"), ("glow", "<u8"), ("env", "<u8"), ("mask", "<u8"), ("flags", "<u4"), ("cls", "u1"),
                ("aref", "u1"), ("bs", "u1"), ("bd", "u1"), ("uvo", "<f4", 2), ("uvs", "<f4", 2), ("em", "<f4", 4), ("spec", "<f4", 4),
                ("alpha", "<f4"), ("envs", "<f4"), ("b", "u1", 4), ("ph", "<u2", 2)])
REF = np.dtype([("form", "<u4"), ("base", "<u4"), ("mesh", "<u2"), ("flags", "<u2"), ("pos", "<f4", 3), ("rot", "<f4", 3), ("scale", "<f4"),
                ("world", "<f4", (3, 4)), ("sph", "<f4", 4)])
TOC = np.dtype([("key", "<u8"), ("off", "<u8"), ("size", "<u4"), ("raw", "<u4"), ("type", "<u2"), ("fl", "<u2"), ("name", "<u4")])
F_NORMAL, F_REFRACT, F_EFFECT, F_VCOL, F_WATER, F_SKY, F_ATEST, F_BLEND = 1 << 5, 1 << 17, 1 << 9, 1 << 3, 1 << 14, 1 << 13, 1, 2


def toc(path):
    f = open(path, "rb")
    d = mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ)
    magic, _, _, n, _, t, no, ns = struct.unpack_from("<4sHHIIQQQ", d, 0)
    if magic != b"OSKP":
        return d, np.zeros(0, TOC), b""
    return d, np.frombuffer(d, TOC, n, t), d[no:no + ns] if no else b""


def name_of(names, off):
    return names[off:names.index(b"\0", off)].decode("latin1") if off != 0xFFFFFFFF and names else ""


def meshes(job):
    path, first, step, tex = job
    d, t, names = toc(path)
    out = []
    for e in t[t["type"] == MESH][first::step]:
        o = int(e["off"])
        if d[o:o + 4] != b"OSKM":
            continue
        key, nm, bad = int(e["key"]), name_of(names, int(e["name"])), []
        ver, vfmt, nv, ni, ns, nm_, stride, fl = struct.unpack_from("<HHIIHHHH", d, o + 4)
        h = np.frombuffer(d, "<f4", 16, o + 24)
        so, mo, vo, io = struct.unpack_from("<4I", d, o + 88)
        subs, mats = np.frombuffer(d, SUB, ns, o + so), np.frombuffer(d, MAT, nm_, o + mo)
        if not np.isfinite(h).all():
            bad.append("bounds are not numbers")
        idx = np.frombuffer(d, "<u2", ni, o + io)
        v = np.frombuffer(d, np.dtype([("p", "<i2", 4), ("n", "i1", 4), ("uv", "<f2", 2), ("c", "u1", 4), ("r", f"V{stride - 20}")] if stride > 20 else
                                      [("p", "<i2", 4), ("n", "i1", 4), ("uv", "<f2", 2), ("c", "u1", 4)]), nv, o + vo) if stride in (20, 24, 32) else None
        scale, bias = h[10:13], h[13:16]
        for k, s in enumerate(subs):
            if s["mat"] >= nm_:
                bad.append(f"part {k}: no material")
                continue
            m = mats[s["mat"]]
            f, cls = int(m["flags"]), int(m["cls"])
            hidden = bool(f & F_REFRACT) or bool(s["flags"] & 16)
            if hidden or not s["xc"]:
                continue
            for slot in ("diffuse", "normal", "glow", "env", "mask"):
                q = int(m[slot])
                if q and q not in tex and not (slot == "mask" and (cls == 6 or f & F_WATER)) and not (slot == "normal" and not f & F_NORMAL and cls not in (1, 4, 5, 9, 10)):
                    bad.append(f"part {k}: its {slot} texture is not there")
            black = f & F_VCOL and v is not None and v["c"][s["vf"]:s["vf"] + s["vc"], :3].max() < 8  # a black plane behind a door, a hole's bottom
            if not int(m["diffuse"]) and not black and cls in (0, 1, 2, 4, 5, 9) and not f & (F_WATER | F_SKY):
                bad.append(f"part {k}: no diffuse texture (white)")
            if m["alpha"] <= 0 and f & F_BLEND and not f & (1 << 25):
                bad.append(f"part {k}: wholly transparent")
            if not np.isfinite(m["uvo"]).all() or not np.isfinite(m["uvs"]).all() or not np.isfinite(m["em"]).all() or not np.isfinite(m["spec"]).all():
                bad.append(f"part {k}: material values are not numbers")
            if v is None:
                continue
            i = idx[s["xf"]:s["xf"] + s["xc"]]
            if len(i) < s["xc"] or i.max() >= s["vc"]:
                bad.append(f"part {k}: corners outside its range")
                continue
            q = v[s["vf"]:s["vf"] + s["vc"]][np.unique(i)]
            p = q["p"][:, :3] * scale + bias
            r = np.linalg.norm(p - s["sph"][:3], axis=1).max()
            if vfmt != 3 and s["sph"][3] > 0 and r > s["sph"][3] * 1.03 + 1:
                bad.append(f"part {k}: reaches {r / s['sph'][3]:.2f} times out of its bounds (vanishes at the screen's edge)")
            if not f & (F_EFFECT | F_SKY | F_WATER):
                z = (np.abs(q["n"][:, :3].astype(int)).sum(1) < 20).mean()
                if z > 0.1:
                    bad.append(f"part {k}: {z * 100:.0f} % of its corners have no normal (black or flat)")
            if not np.isfinite(q["uv"].astype("f4")).all():
                bad.append(f"part {k}: texture coordinates are not numbers")
        out += [(key, nm, b) for b in bad]
    return out


def cells(path):
    d, t, names = toc(path)
    use, bad = collections.Counter(), []
    for e in t[t["type"] == CELL]:
        o = int(e["off"])
        if d[o:o + 4] != b"OSKC":
            continue
        form, world, gx, gy = struct.unpack_from("<IIhh", d, o + 8)
        nr, ro, nk, ko = struct.unpack_from("<4I", d, o + 48)
        ed = d[o + 108:o + 140].split(b"\0")[0].decode("latin1") or f"{world:X} {gx},{gy}"
        r, keys = np.frombuffer(d, REF, nr, o + ro), np.frombuffer(d, "<u8", nk, o + ko)
        ok = r["mesh"] != 0xFFFF
        for k, n in zip(*np.unique(r["mesh"][ok], return_counts=True)):
            if k >= nk:
                bad.append(("a placement points past its cell's meshes", ed, int(n)))
                continue
            use[int(keys[k])] += int(n)
        w = ~np.isfinite(r["world"]).all(axis=(1, 2)) | ~np.isfinite(r["sph"]).all(axis=1)
        for x in r[w]:
            bad.append(("placed at no number", ed, f"{x['form']:08X}"))
        # the same mesh twice at one spot: the two fight for every pixel
        k = np.column_stack([r["mesh"][ok].astype("i8"), np.round(r["world"][ok].reshape(-1, 12) * 20).astype("i8")])
        if len(k):
            u, first, n = np.unique(k, axis=0, return_index=True, return_counts=True)
            for j in np.nonzero(n > 1)[0]:
                bad.append(("twice at one spot", ed, (int(keys[u[j][0]]), f"{r['form'][ok][first[j]]:08X}")))
    return use, bad


def main():
    a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    a.add_argument("--data", default=os.path.expanduser("~/OpenSK-Vita-data"))
    a.add_argument("--all", action="store_true")
    o = a.parse_args()
    paks = sorted(glob.glob(o.data + "/*.osk"))
    tex, mesh, jobs, cj = set(), {}, [], []
    for p in paks:
        d, t, names = toc(p)
        tex.update(int(k) for k in t["key"][t["type"] == TEX])
        ms = t[t["type"] == MESH]
        for e in ms:
            mesh[int(e["key"])] = name_of(names, int(e["name"]))
        if len(ms):
            jobs += [(p, i, 8, None) for i in range(8)] if len(ms) > 800 else [(p, 0, 1, None)]
        if (t["type"] == CELL).any():
            cj.append(p)
    n = max(2, (os.cpu_count() or 4) // 2)
    faults, use, bad = [], collections.Counter(), []
    with ProcessPoolExecutor(n, initializer=_init, initargs=(tex,)) as ex:
        m = [ex.submit(_meshes, j[:3]) for j in jobs]
        c = [ex.submit(cells, p) for p in cj]
        for x in m:
            faults += x.result()
        for x in c:
            u, b = x.result()
            use += u
            bad += b
    print(f"{len(mesh)} meshes, {len(tex)} textures, {sum(use.values())} placements")
    groups = collections.defaultdict(dict)
    for key, nm, what in faults:
        kind = what.split(": ", 1)[-1]
        kind = kind if kind[0] not in "0123456789r" else ("reaches out of its bounds" if kind[0] == "r" else "corners without a normal")
        groups[kind].setdefault(key, (nm, what))
    for key, k in use.items():
        if key not in mesh:
            groups["placed, but there is no such mesh (invisible)"][key] = (f"key {key:016x}", f"{k} placements")
    total = 0
    for kind, g in sorted(groups.items(), key=lambda t: -sum(use[k] for k in t[1])):
        placed = sum(use[k] for k in g)
        total += len(g)
        print(f"\n{kind}: {len(g)} meshes, {placed} placements")
        for key, (nm, what) in sorted(g.items(), key=lambda t: -use[t[0]])[:None if o.all else 12]:
            print(f"  {use[key]:6d} x {nm}   {what}")
    kinds = collections.defaultdict(list)
    for k, where, x in bad:
        kinds[k].append((where, x))
    for k, v in kinds.items():
        same = k == "twice at one spot"  # Skyrim's own: told, not counted
        total += 0 if same else len(v)
        print(f"\n{k}: {len(v)}" + (" (as in Skyrim; at equal depth, so nothing flickers)" if same else ""))
        if k == "twice at one spot":
            c = collections.Counter(mesh.get(x[0], hex(x[0])) for _, x in v)
            for nm, cnt in c.most_common(None if o.all else 15):
                ex_ = next(f"{w} {x[1]}" for w, x in v if mesh.get(x[0], hex(x[0])) == nm)
                print(f"  {cnt:6d} x {nm}   e.g. {ex_}")
        else:
            for w, x in v[:None if o.all else 12]:
                print("  ", w, x)
    print(f"\n{total} findings")
    return total != 0


TEXKEYS = None


def _init(t):
    global TEXKEYS
    TEXKEYS = t


def _meshes(j):
    return meshes((*j, TEXKEYS))


if __name__ == "__main__":
    sys.exit(main())
