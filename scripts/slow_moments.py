#!/usr/bin/env python3
"""The slowest moments of a run on the Vita, with their cause.

    scripts/slow_moments.py RUN_DIR [RUN_DIR ...] [--top 20] [--md]
    scripts/slow_moments.py --compare OLD_DIR NEW_DIR        per route: p50 / p95 / p99, slow and missed frames

Reads the per-frame tables a run leaves behind: bench_<route>_frames.csv (route.c) and bench_intro_frames.csv
(main_vita.c, the new-game run). A moment is a stretch of slow frames (longer than 1.15 refreshes) less than half a
second apart; it is ranked by the time it lost against 60 fps, so a long run of dropped frames comes before one hitch.

Causes, first match wins:
  loading     the screen is in a transition (fade, door)
  file read   the game thread itself read a file for 2 ms or more
  program     shader programs were made in the frame (2 ms or more, or any without a time)
  CPU <zone>  the simulation took longer than the refresh allows; the zone with the largest rise over its median
  CPU submit  building and sending the draws did
  GPU         the frame waited for the GPU or the display queue. Vertex or fragment can't be told from a running game: with
              tris per ms it is a hint only ("many triangles" / "many pixels"); the GPU matrix decides
  pacing      nothing was slow, the frame only missed its refresh by the clock
"""
import argparse
import csv
import glob
import os
import re
import statistics as st
import sys

REFRESH = 1000.0 / 59.94
SLOW = 1.15 * REFRESH
ZONES = ["stream_ms", "game_ms", "residency_ms", "world_ms", "audio_ms", "actors_ms", "combat_ms", "items_ms", "grass_ms",
         "quest_ms", "particles_ms", "physics_ms", "magic_ms", "env_ms"]
INTRO = {"z_" + z[:-3]: z for z in ZONES}
INTRO["z_res"] = "residency_ms"


def load(path):
    """rows as dicts of floats, the new-game table under the names of the route tables (ms)"""
    out = []
    # the new-game run stops for the pictures it takes: those are not the game's frames
    log = os.path.join(os.path.dirname(path), "log.txt")
    text = open(log, errors="replace").read() if os.path.exists(log) else ""
    shots = set(map(int, re.findall(r"screenshot \S*shot_(\d+)\.bmp", text)))
    with open(path) as f:
        for r in csv.DictReader(f):
            if "raw_us" in r and int(r["frame"]) in shots:
                continue
            if "raw_us" in r:
                x = {b: float(r[a]) / 1000 for a, b in INTRO.items() if a in r}
                x.update(frame=float(r["frame"]), t_s=float(r["t_ms"]) / 1000, frame_ms=float(r["raw_us"]) / 1000,
                         sim_ms=sum(x[z] for z in ZONES if z in x and z != "env_ms"), gfx_submit_ms=float(r["submit_us"]) / 1000,
                         gfx_wait_ms=(float(r["wait_begin_us"]) + float(r["wait_end_us"])) / 1000,
                         gxm_stall_ms=float(r["stall_us"]) / 1000,
                         sync_io_ms=float(r["d_sync_us"]) / 1000,
                         programs_created=float(r["d_progs"]), program_ms=0.0,
                         draw_calls=float(r["draws"]), triangles=float(r["tris"]), pl_draws=float(r["pl_draws"]),
                         gov_culled_draws=float(r["gov_culled"]), flips_missed=float(r["d_flips"]),
                         transition=float(r["trans"]), stage=int(r["mq101"]), cell=r["cell"], cam_x=float(r["px"]),
                         cam_y=float(r["py"]), cam_z=float(r["pz"]))
            else:
                x = {k: float(v) for k, v in r.items() if v}
                x["sim_ms"] = sum(x.get(z, 0) for z in ZONES if z != "env_ms")
                x["transition"] = 0.0
            # the wait for the picture before shows up in the row before (the render thread is one frame behind)
            x["wait_ms"] = x.get("gfx_wait_ms", 0) + x.get("gxm_stall_ms", 0)
            if out:
                x["wait_ms"] = max(x["wait_ms"], out[-1]["own_wait"])
            x["own_wait"] = x.get("gfx_wait_ms", 0) + x.get("gxm_stall_ms", 0)
            out.append(x)
    return out


def tables(d):
    for p in sorted(glob.glob(f"{d}/**/bench_*_frames.csv", recursive=True)):
        yield os.path.basename(p)[len("bench_"):-len("_frames.csv")], load(p)


def pct(v, q):
    v = sorted(v)
    return v[min(len(v) - 1, int(len(v) * q))] if v else 0.0


def cause(x, med):
    if x["transition"]:
        return "loading"
    if x.get("sync_io_ms", 0) >= 2:
        return "file read"
    if x.get("program_ms", 0) >= 2 or (x.get("programs_created", 0) and not x.get("program_ms", 0)):
        return "program"
    if x["sim_ms"] > REFRESH * 0.8:
        z = max(ZONES, key=lambda k: x.get(k, 0) - med.get(k, 0))
        return f"CPU {z[:-3]}"
    if x["gfx_submit_ms"] > REFRESH * 0.8:
        return "CPU submit"
    if x["wait_ms"] > 5:
        return "GPU"
    return "pacing"


def moments(name, rows):
    med = {k: st.median([r.get(k, 0) for r in rows]) for k in ZONES}
    slow = [i for i, r in enumerate(rows) if r["frame_ms"] > SLOW]
    groups = []
    for i in slow:
        if groups and i - groups[-1][-1] <= 30:
            groups[-1].append(i)
        else:
            groups.append([i])
    for g in groups:
        xs = [rows[i] for i in g]
        causes = {}
        for x in xs:
            c = cause(x, med)
            causes[c] = causes.get(c, 0) + x["frame_ms"] - REFRESH
        c = max(causes, key=causes.get)
        w = max(xs, key=lambda x: x["frame_ms"])
        if c == "GPU":
            c += " (many triangles)" if w["triangles"] > 170000 else " (many pixels)" if w["triangles"] < 110000 else ""
        yield dict(route=name, t=xs[0]["t_s"], n=len(g), span=g[-1] - g[0] + 1, lost=sum(x["frame_ms"] - REFRESH for x in xs),
                   worst=w["frame_ms"], cause=c, x=w)


def report(dirs, top, md):
    allm, total = [], 0
    for d in dirs:
        for name, rows in tables(d):
            total += len(rows)
            allm += moments(name, rows)
    allm.sort(key=lambda m: -m["lost"])
    print(f"{total} frames, {sum(m['n'] for m in allm)} slow (> {SLOW:.1f} ms) in {len(allm)} moments, "
          f"{sum(m['lost'] for m in allm):.0f} ms lost\n")
    head = ["#", "where", "at s", "slow/frames", "lost ms", "worst ms", "cause", "sim", "submit", "wait", "draws", "tris", "lit draws",
            "position"]
    rows = []
    for i, m in enumerate(allm[:top], 1):
        x = m["x"]
        where = m["route"] + (f" MQ101:{x['stage']}" if "stage" in x else "") + (f" {x['cell']}" if x.get("cell", "0") != "0" else "")
        rows.append([str(i), where, f"{m['t']:.1f}", f"{m['n']}/{m['span']}", f"{m['lost']:.0f}", f"{m['worst']:.1f}", m["cause"],
                     f"{x['sim_ms']:.1f}", f"{x['gfx_submit_ms']:.1f}", f"{x['wait_ms']:.1f}", f"{x['draw_calls']:.0f}", f"{x['triangles'] / 1000:.0f}k",
                     f"{x.get('pl_draws', 0):.0f}", f"{x['cam_x']:.0f} {x['cam_y']:.0f} {x['cam_z']:.0f}"])
    out(head, rows, md)


def out(head, rows, md):
    if md:
        print("| " + " | ".join(head) + " |\n|" + "---|" * len(head))
        for r in rows:
            print("| " + " | ".join(r) + " |")
        return
    w = [max(len(r[i]) for r in [head] + rows) for i in range(len(head))]
    for r in [head] + rows:
        print("  ".join(c.ljust(w[i]) for i, c in enumerate(r)).rstrip())


def summary(rows):
    f = [r["frame_ms"] for r in rows if not r["transition"]]
    return [f"{st.mean(f):.2f}", f"{pct(f, .5):.2f}", f"{pct(f, .95):.2f}", f"{pct(f, .99):.2f}", str(sum(v > SLOW for v in f)),
            str(sum(v > 25 for v in f)), f"{max(f):.1f}"], len(f)


def compare(a, b, md):
    A, B = dict(tables(a)), dict(tables(b))
    head = ["route", "frames", "avg", "p50", "p95", "p99", "slow", "> 25 ms", "max"]
    rows = []
    for n in [n for n in A if n in B]:
        (x, na), (y, nb) = summary(A[n]), summary(B[n])
        rows.append([n, f"{na} / {nb}"] + [f"{p} -> {q}" for p, q in zip(x, y)])
    out(head, rows, md)
    for n in sorted(set(A) ^ set(B)):
        print(f"only in one run: {n}")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("dirs", nargs="+")
    ap.add_argument("--top", type=int, default=20)
    ap.add_argument("--md", action="store_true")
    ap.add_argument("--compare", action="store_true")
    a = ap.parse_args()
    if a.compare:
        if len(a.dirs) != 2:
            sys.exit("--compare takes two runs")
        return compare(*a.dirs, a.md)
    report(a.dirs, a.top, a.md)


if __name__ == "__main__":
    main()
