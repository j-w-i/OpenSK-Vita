#!/usr/bin/env python3
"""The whole main quest in about a minute: every chapter at once, each from its own save, on the computer.

  scripts/mq_chapters.py                        all chapters, once
  scripts/mq_chapters.py --only MQ203,MQ205     some of them
  scripts/mq_chapters.py --reps 3 --jobs 10
  scripts/mq_chapters.py --keep-saves DIR       chapter saves for the next time (from a run with --from-start)

A chapter runs until the next one begins. It counts as passed only when the test player got there as a player would: no stage
forced, nobody killed for him, and he never had to be carried on. Every spot where that happened is listed with its place; those
in ~/.opensk/mq-known.txt ("CHAPTER kind place", what a person was shown to get past) are listed apart. Exit 1 on any other.

The saves come from full runs and hold the owner's game: they stay in ~/.opensk/saves/mq/<n>/, never in the repository."""
import argparse, collections, glob, os, re, shutil, subprocess, sys, tempfile, time
ORDER = "MQ101 MQ102 MQ103 MQ104 MQ105 MQ105Ustengrav MQ106 MQ201 MQ202 MQ203 MQ204 MQ205 MQ206 MQ301 MQ303 MQ304 MQ305".split()
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
HOME = os.path.expanduser("~")
FAR = 9000.0  # he does not walk across Skyrim: a longer way outdoors is skipped on purpose

RULES = [("forced", re.compile(r"mq: FORCED (.*?) \(forced")), ("helped in a fight", re.compile(r"mq: ASSIST: (.*?)(?: \(assists \d+\))?$")),
         ("carried", re.compile(r"bot: lost at (\(.*?\)), put at")), ("crash", re.compile(r"(Assertion.*|.*AddressSanitizer.*|Segmentation.*)")),
         ("triggered from afar", re.compile(r"mq: TRIGGER (.*? away)")), ("past a door", re.compile(r"mq: DOOR (\w+ on the way to \w+ could not be used)")), ("no arrival", re.compile(r"app: (arrival not fully loaded.*)"))]
TRAVEL = re.compile(r"mq: TRAVEL to (\w+ obj \d+ ref \w+) .*?, (\d+) away, (.*?) \(travels")


def spots(path):
    """[(kind, place)] of everything in the log that a player could not have done"""
    out, cell = [], "?"
    for l in open(path, errors="replace"):
        m = re.search(r"entered (interior \w+|world \w+)", l)
        if m:
            cell = m[1]
        for kind, r in RULES:
            m = r.search(l)
            if m:
                out.append((kind, f"{cell} {m[1].strip()}"))
        m = TRAVEL.search(l)
        if m and (float(m[2]) < FAR or "no path" in m[3] or "no nearer" in m[3]):
            out.append(("carried", f"{cell} {m[1]}, {m[2]} away, {m[3]}"))
    return out


def rough(kind, place):
    """the same spot in another run: positions to 400 units, no distances"""
    p = re.sub(r"-?\d+(?:\.\d+)? away.*", "", place)
    m = re.search(r"\((-?\d+) (-?\d+) (-?\d+)\)", p)
    if m:
        p = p[:m.start()] + "(%d %d %d)" % tuple(round(int(x) / 400) * 400 for x in m.groups())
    return f"{kind} {p.strip()}"


def main():
    a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    a.add_argument("--sim", default=f"{ROOT}/build/host/engine/app/osk-sim")
    a.add_argument("--data", default=os.environ.get("OSK_PLAY_DATA") or f"{HOME}/OpenSK-Vita-data")
    a.add_argument("--saves", default=f"{HOME}/.opensk/saves/mq")
    a.add_argument("--only", default="")
    a.add_argument("--reps", type=int, default=1)
    a.add_argument("--jobs", type=int, default=max(2, (os.cpu_count() or 4) - 2))
    a.add_argument("--minutes", type=float, default=6, help="a chapter that takes longer (real time) has failed")
    a.add_argument("--out", default="")
    o = a.parse_args()
    data = o.data.rstrip("/") + "/"
    out = o.out or tempfile.mkdtemp(prefix="mq_chapters_")
    sim = shutil.copy(o.sim, os.path.join(out, "osk-sim")) if os.makedirs(out, exist_ok=True) is None else o.sim  # (a build may go on)
    sets = sorted(d for d in glob.glob(o.saves + "/*") if os.path.isdir(d))
    if not sets:
        sys.exit(f"no chapter saves in {o.saves}")
    want = [c for c in o.only.split(",") if c] or ORDER
    todo = []
    for r in range(o.reps):
        for c in want:
            s = f"{sets[r % len(sets)]}/{c}.sav"
            if os.path.exists(s):
                todo.append((c, r + 1, s))
            else:
                print(f"{c}: no save ({s})")
    # the longest first, so that none of them is left alone at the end
    slow = {"MQ305": 9, "MQ205": 8, "MQ301": 7, "MQ203": 6, "MQ101": 5, "MQ103": 4, "MQ303": 3}
    todo.sort(key=lambda t: (t[1], -slow.get(t[0], 0)))
    live, done, t0 = [], [], time.time()
    while todo or live:
        while todo and len(live) < o.jobs:
            c, r, s = todo.pop(0)
            d = f"{out}/{c}-{r}"
            os.makedirs(d, exist_ok=True)
            env = dict(os.environ, OSK_BOT="mq", OSK_MQ_SAVES=d, OSK_VISUAL_TIMEOUT_S="0.05", OSK_GXMCHECK_OUT=d + ".tsv")  # (osk-sim-gxm: its list of faults)
            p = subprocess.Popen([sim, "--data", data, "--load", s, "--frames", "900000", "--fast", "--audio-volume", "0"],
                                 stdout=open(d + ".log", "w"), stderr=subprocess.STDOUT, env=env, stdin=subprocess.DEVNULL)
            live.append((c, r, d, p, time.time()))
        time.sleep(0.25)
        for x in live[:]:
            c, r, d, p, t = x
            over = None
            after = ORDER[ORDER.index(c) + 1:]
            nxt = [n for n in after if os.path.exists(f"{d}/{n}.sav")]
            if c == "MQ101" and "MQ102" in nxt or c != "MQ101" and nxt:
                over = "ok"
            elif c == ORDER[-1] and b"MQ305 stage 200 completed" in open(d + ".log", "rb").read():
                over = "ok"
            elif p.poll() is not None:
                tail = open(d + ".log", errors="replace").read()[-4000:]
                over = "ok" if "MAIN QUEST COMPLETE" in tail else f"ended by itself (exit {p.returncode})"
            elif time.time() - t > o.minutes * 60:
                over = f"not through after {o.minutes:g} min"
            if over:
                if p.poll() is None:
                    time.sleep(0.2)
                    p.terminate()
                    p.wait()
                live.remove(x)
                done.append((c, r, over, time.time() - t, spots(d + ".log")))
    known = set()
    try:
        known = {l.split("#")[0].strip() for l in open(HOME + "/.opensk/mq-known.txt") if l.split("#")[0].strip()}
    except OSError:
        pass
    seen, bad = collections.defaultdict(list), 0
    for c, r, over, t, sp in sorted(done, key=lambda x: (ORDER.index(x[0]), x[1])):
        new = [s for s in sp if f"{c} {rough(*s)}" not in known]
        bad += over != "ok" or bool(new)
        print(f"{c:14s} {r}  {'PASS' if over == 'ok' and not new else 'FAIL'}  {t:4.0f} s  {over}"
              + (f", {len(new)} spots he could not pass by himself" if new else "") + (f" ({len(sp) - len(new)} known)" if len(sp) > len(new) else ""))
        for s in sp:
            seen[(c, rough(*s))].append(s)
    if seen:
        print("\nspots (runs x chapter: what)")
        for (c, k), v in sorted(seen.items(), key=lambda t: (ORDER.index(t[0][0]), t[0][1])):
            print(f"  {len(v)} x {c} {k}" + ("   [known]" if f"{c} {k}" in known else ""))
    print(f"\n{len(done)} chapters in {time.time() - t0:.0f} s, {bad} failed; logs in {out}")
    return bad != 0


if __name__ == "__main__":
    sys.exit(main())
