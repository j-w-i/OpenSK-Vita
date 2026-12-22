#!/usr/bin/env python3
"""Visits every interior and every place with a map marker in the running game and prints one line per problem.

  scripts/world_sweep.py                          everything (hours; two processes side by side)
  scripts/world_sweep.py --match Bleak,Alftand    places whose editor id, name or cell form has one of these in it
  scripts/world_sweep.py --part 3/20              a part of them, to split the work; --seconds 60 stops after a minute
  scripts/world_sweep.py --only floor,island      some checks: floor spawn island wake use take trap walk door auto
  scripts/world_sweep.py --out DIR                logs, results.tsv; what is in there already is not visited again

Build it first: cmake --build --preset host --target world_sweep. What the checks look for is told at the top of
tests/world_sweep.cpp. The data is only read. A place that crashes or hangs the game is a problem of its own, and the sweep
goes on behind it. Exit 0 = nothing found that tests/world_sweep_known.txt does not explain.
"""
import argparse, concurrent.futures, csv, os, re, struct, subprocess, sys, tempfile, threading, time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
PLATE = re.compile(r"pressureplate|TrapTripwire01$", re.I)
WEB = re.compile(r"spiderWebKit.*Destructible|FXcobwebRoundWall01ACT|StockadeBarricade01Activator", re.I)
ITEM = {"WEAP", "ARMO", "ALCH", "INGR", "MISC", "SLGM", "SCRL", "KEYM", "AMMO"}


class Place:
    def __init__(self, kind, form, at, heading, edid, name):
        self.kind, self.form, self.at, self.heading, self.edid, self.name, self.things = kind, form, at, heading, edid, name, []
        self.entry = True

    @property
    def key(self):
        return f"{self.kind}{self.form:08X} {self.edid}"

    def text(self):
        x, y, z = self.at
        kind = self.kind if self.kind == "M" or self.entry else "N"
        out = [f"{kind} {self.form:08X} {x:.1f} {y:.1f} {z:.1f} {self.heading:.4f} {self.key}"]
        return "\n".join(out + [f"T {r:08X} {k}" for r, k in self.things]) + "\n"


def interiors(data):
    """From the converter's report: form, editor id, name, and where the first load door puts one."""
    out, cur = {}, None
    for line in open(data / "interiors_report.txt", errors="replace"):
        m = re.match(r'  0x([0-9A-F]{8}) (\S+) +"(.*?)" ', line)
        if m:
            cur = Place("I", int(m[1], 16), None, 0.0, m[2], m[3])
            out[cur.form] = cur
            continue
        m = re.match(r"      bounds \((-?\d+),(-?\d+),(-?\d+)\)\.\.\((-?\d+),(-?\d+),(-?\d+)\)", line)
        if m and cur and cur.at is None:
            b = [float(v) for v in m.groups()]
            e = re.search(r"entry \((\S+?),(\S+?),(\S+?)\) rotz (\S+)", line)
            cur.at = tuple(float(v) for v in e.groups()[:3]) if e else ((b[0] + b[3]) / 2, (b[1] + b[4]) / 2, (b[2] + b[5]) / 2)
            cur.heading = float(e[4]) if e else 0.0
            cur.entry = bool(e)
    return out


def markers(data):
    b = (data / "map.osk").read_bytes()
    _, _, _, n, _ = struct.unpack_from("<5I", b)
    out = []
    for i in range(n):
        o = 20 + 88 * i
        ref, _, world = struct.unpack_from("<3I", b, o)
        arrive, heading = struct.unpack_from("<3f", b, o + 24), struct.unpack_from("<f", b, o + 36)[0]
        out.append(Place("M", world, arrive, heading, f"{ref:08X}", b[o + 42:o + 88].split(b"\0")[0].decode(errors="replace")))
    return out


def key_of(path):
    """osk_path_key (shared/include/osk/hash.h)"""
    h = 0xCBF29CE484222325
    for c in path.lower().replace("\\", "/").encode("latin1", "replace"):
        h = (h ^ c) * 0x100000001B3 & 0xFFFFFFFFFFFFFFFF
    return h & 0x7FFFFFFFFFFFFFFF


def not_in_skyrim(data):
    """Models and textures the records name and Skyrim's own archives do not have (the converters' reports list them)."""
    out = set()
    for name in ("textures_report.txt", "meshes_report.txt", "chargen_report.txt"):
        if (data / name).is_file():
            for m in re.finditer(r"^\s+((?:textures|meshes)/.*?\.(?:dds|nif))\s*$", (data / name).read_text(errors="replace"), re.M):
                out.add(key_of(m[1]))
    return out


def references(data, cells):
    """Base editor ids of the interiors' references (for the messages) and the things each place has to try."""
    base, seen = {}, {}
    with open(data / "interiors_refs.csv", newline="") as f:
        for r in csv.reader(f):
            if r[0] == "cell_form_id":
                continue
            cell, ref = int(r[0], 16), int(r[1], 16)
            base[ref] = f"{r[3]} {r[4]}"
            p = cells.get(cell)
            if not p or int(r[7], 16) & 0x102:  # disabled at first, a marker
                continue
            if PLATE.search(r[4]):
                p.things.append((ref, "plate"))
            elif WEB.search(r[4]):
                p.things.append((ref, "web"))
            elif r[3] in ITEM and r[2] not in seen.setdefault(cell, set()) and len(seen[cell]) < 25:  # one of each
                seen[cell].add(r[2])
                p.things.append((ref, "item"))
    for name in ("world_tamriel_refs.csv", "world_worlds_refs.csv"):
        if (data / name).is_file():
            with open(data / name, newline="") as f:
                head = next(csv.reader([f.readline()]))
                i, t, e = head.index("form_id"), head.index("base_type"), head.index("base_edid")
                for r in csv.reader(f):
                    base[int(r[i], 16)] = f"{r[t]} {r[e]}"
    return base


class Runner:
    def __init__(self, a, data, out, base):
        self.a, self.data, self.out, self.base = a, data, out, base
        self.lock, self.lines, self.end = threading.Lock(), [], time.time() + a.seconds if a.seconds else None
        self.known, self.absent = [], not_in_skyrim(data)
        for line in open(ROOT / "tests/world_sweep_known.txt") if (ROOT / "tests/world_sweep_known.txt").is_file() else []:
            if line.strip() and not line.startswith("#"):
                self.known.append(line.split()[:2])

    def report(self, kind, place, ref, at, what, results):
        r = int(ref, 16)
        name = f"{ref} {self.base[r]}" if r in self.base else ref
        row = "\t".join((kind, place, name, at, what))
        with self.lock:
            results.write(row + "\n")
            results.flush()
            known = any(k in (kind, "*") and (f == ref or f in place) for k, f in self.known)
            if known and not self.a.all:
                return
            self.lines.append(row)
            print(f"{kind:7} {place} | {name} at ({at}): {what}", flush=True)

    def run(self, places, n):
        """One process after another till the list is done; behind a crash the next begins at the next place."""
        results = open(self.out / f"results.{n}.tsv", "a")
        done = open(self.out / f"done.{n}.txt", "a")
        turn = 0
        while places and not (self.end and time.time() > self.end):
            turn += 1
            lst, log = self.out / f"places.{n}.txt", self.out / f"log.{n}.{int(time.time())}.{turn}.txt"
            batch = places[: self.a.batch]  # (a fresh game now and then: what scripts did in one place does not pile up)
            lst.write_text("".join(p.text() for p in batch))
            cmd = [str(self.a.exe), "--data", str(self.data), "--places", str(lst)] + (["--only", self.a.only] if self.a.only else []) + (["--save", str(self.a.save.expanduser())] if self.a.save else [])
            env = dict(os.environ, OSK_VISUAL_TIMEOUT_S="0.05")
            with open(log, "wb") as f:
                p = subprocess.Popen(cmd, stdout=f, stderr=subprocess.STDOUT, env=env)
            at, cur, last, missing = 0, None, time.time(), set()
            with open(log, errors="replace") as f:
                buf = ""
                while True:
                    ended = p.poll() is not None
                    part = f.readline()
                    if part and not part.endswith("\n") and not ended:
                        buf += part
                        continue
                    line, buf = buf + part, ""
                    if not part:
                        if ended:
                            break
                        if (self.end and time.time() > self.end) or time.time() - last > self.a.hang:
                            p.kill()
                            p.wait()
                            if self.end and time.time() > self.end:
                                places = []
                            break
                        time.sleep(0.2)
                        continue
                    if line.startswith("@@ BEGIN"):
                        cur, last, missing = batch[int(line.split()[2])], time.time(), set()
                    elif line.startswith("@@ END"):
                        at, last = int(line.split()[2]) + 1, time.time()
                        done.write(cur.key + "\n")
                        done.flush()
                        cur = None
                    elif line.startswith("PROBLEM\t"):
                        k = line.rstrip("\n").split("\t")
                        self.report(k[1], f"{k[2]} \"{cur.name}\"", k[3], k[4], k[5], results)
                    elif cur:
                        m = re.search(r"res: ([0-9a-f]+) \(type (\d)\) failed: (.*)", line)
                        if m and m[1] not in missing and int(m[1], 16) not in self.absent:
                            missing.add(m[1])
                            self.report("missing", f"{cur.key} \"{cur.name}\"", "00000000", "- - -", f"asset {m[1]} (type {m[2]}): {m[3]}", results)
                        elif re.search(r"cell table full|collision heap|refused|not fully loaded", line):
                            self.report("load", f"{cur.key} \"{cur.name}\"", "00000000", "- - -", line.strip()[:200], results)
            if cur is not None and places:
                why = "hangs the game" if p.returncode == -9 else f"ends the game (exit {p.returncode})"
                self.report("crash", f"{cur.key} \"{cur.name}\"", "00000000", "- - -", f"{why}, see {log}", results)
                done.write(cur.key + "\n")
                done.flush()
                at += 1
            elif at == 0 and places:
                sys.exit(f"the sweep does not start, see {log}")
            places = places[at:]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--data", type=Path, default=Path(os.environ.get("OSK_DATA") or Path.home() / "OpenSK-Vita-data-v10"))
    ap.add_argument("--exe", type=Path, default=ROOT / "build/host/tests/world_sweep")
    ap.add_argument("--out", type=Path)
    ap.add_argument("--match", help="comma separated; ^ at the front: starts with")
    ap.add_argument("--kind", choices=("interiors", "markers"))
    ap.add_argument("--part", help="i/n: every n-th place, from the i-th (1..n)")
    ap.add_argument("--only")
    ap.add_argument("--save", type=Path, help="a saved game past the opening; without one its cart ride starts near Helgen")
    ap.add_argument("--jobs", type=int, default=2)
    ap.add_argument("--batch", type=int, default=12, help="places one game process visits")
    ap.add_argument("--seconds", type=float, help="stop after so long; the same --out goes on from there")
    ap.add_argument("--hang", type=float, default=600, help="seconds without an end of a place that count as hanging")
    ap.add_argument("--all", action="store_true", help="what tests/world_sweep_known.txt explains too")
    a = ap.parse_args()
    if not a.exe.is_file():
        sys.exit("build it first: cmake --build --preset host --target world_sweep")
    data = a.data.expanduser()
    out = a.out or Path(tempfile.mkdtemp(prefix="osk_sweep."))
    out.mkdir(parents=True, exist_ok=True)
    cells = interiors(data)
    base = references(data, cells)
    places = ([] if a.kind == "markers" else list(cells.values())) + ([] if a.kind == "interiors" else markers(data))
    if a.match:
        ms = [m.lower() for m in a.match.split(",")]
        places = [p for p in places if any((m[1:] and p.edid.lower().startswith(m[1:])) if m[0] == "^" else m in f"{p.key} {p.name}".lower() for m in ms)]
    if a.part:
        i, n = map(int, a.part.split("/"))
        places = places[i - 1::n]
    before = {l.rstrip("\n") for f in out.glob("done.*.txt") for l in open(f)}
    places = [p for p in places if p.key not in before]
    print(f"{len(places)} places, logs in {out}", flush=True)
    r = Runner(a, data, out, base)
    with concurrent.futures.ThreadPoolExecutor(a.jobs) as ex:
        for f in [ex.submit(r.run, places[k::a.jobs], k) for k in range(a.jobs) if places[k::a.jobs]]:
            f.result()
    left = len(places) - len({l.rstrip("\n") for f in out.glob("done.*.txt") for l in open(f)} - before)
    print(f"{len(r.lines)} problems; {len(places) - left} places visited, {left} left")
    return 1 if r.lines else 0


if __name__ == "__main__":
    sys.exit(main())
