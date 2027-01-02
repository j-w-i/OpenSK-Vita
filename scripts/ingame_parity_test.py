#!/usr/bin/env python3
"""Plays the in-game parity suite (test_ingame_quests_parity) on the real converted Skyrim data and sums it up.

  python3 scripts/ingame_parity_test.py                   build, then all scenarios side by side
  python3 scripts/ingame_parity_test.py --scenario 3 -v   one of them, with everything it saw
  python3 scripts/ingame_parity_test.py --asan            under ASan + UBSan (build/host-asan)
  python3 scripts/ingame_parity_test.py --report FILE     the known gaps and failures as Markdown

Scenarios: 1 Bleak Falls Barrow, 2 Riverwood, 3 Whiterun and its shops at night, 4 the quest lines, 5 mages, 6 combat, 7 enchanting and values, 8 guild work, 11 voices of people all over
Skyrim.

The data is ~/OpenSK-Vita-data (or --data, $OSK_INGAME_DATA, $OSK_DATA) and is only read. The record tables in it may be
older than this checkout's converters; when Skyrim is installed they are converted again, into a directory below build/
that links to the rest. Without converted data there is nothing to play: SKIP, and 0.
"""
from __future__ import annotations

import argparse
import concurrent.futures
import os
import re
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(Path(__file__).resolve().parent))
import convert_all  # noqa: E402  (Steam lookup for macOS, Windows and Linux, and $SKYRIM_DATA)

STEAM = Path(convert_all.default_data())
NAMES = {1: "Bleak Falls Barrow", 2: "Riverwood", 3: "Whiterun, shops at night", 4: "quest lines", 5: "mages", 6: "combat", 7: "enchanting and values", 8: "guild work", 9: "menus and saves", 10: "things quests place", 11: "voices", 12: "Whiterun's gate", 13: "bows and staffs", 14: "carrying", 15: "swimming", 16: "horses", 17: "horses to buy", 18: "one's own horse", 19: "carriages", 20: "a follower's orders", 21: "the werewolf", 22: "disarmed, frightened", 23: "steps to every side", 24: "what blows and spells carry", 25: "every kind's attacks", 26: "guards", 27: "vampirism", 28: "ways out", 29: "a brawl", 30: "finishing moves", 31: "who warns first", 32: "an arrow's flight", 33: "as the original", 34: "animals at rest", 35: "gates and saves", 36: "visions, interrupted", 37: "visions of other quests", 38: "arriving in Riverwood", 39: "the craftsmen's lessons", 40: "what followers wear", 41: "things picked up", 42: "fines and jails", 43: "veins and chopping blocks", 44: "eating ingredients", 45: "falling", 46: "cries in a fight", 47: "large bodies", 48: "a bucket over his head", 49: "strays", 50: "Fortify Restoration", 51: "the roars of dragons", 52: "guards let go", 53: "through the door", 54: "people at the idle markers", 55: "a game played for long", 60: "a Hearthfire home", 61: "the add-ons' stations and menus", 62: "things in dungeons", 63: "what is there at the start", 64: "effects before their hour", 65: "turned on and off by scripts", 66: "mannequins", 67: "hunters and crowds", 68: "at the stations", 69: "books", 70: "touches, held buttons and hotkeys", 71: "a form's perks", 72: "the cost of a new game's beginning", 76: "the ground of a whole city", 77: "journeys by ship", 78: "where carriages, ferries and ships put one down", 80: "a weapon in each hand", 81: "the attack and block buttons", 82: "gloves and sleeves in first person", 83: "what the other hand gets back", 84: "sounds that go on", 85: "the charge of enchanted weapons", 86: "blows, speeds and fights as measured in the original"}
NEEDED = ("records.osk", "interiors.osk", "world_tamriel.osk", "scripts.osk")
# what is converted again: file (and what comes with it), tool, its arguments
TABLES = (
    (("records.osk", "actor_records.osk"), "osk-records", ("--lang", "English")),
    (("quest_ai.osk",), "osk-questai", ("--lang", "English")),
    (("ui_records.osk",), "osk-uirec", ("--lang", "English")),
    (("doors.osk",), "osk-doors", ()),
)
# sanitizer reports that are known bugs of the engine: (pattern, id, what). Any other fails the run
KNOWN_UB = (
    (r"engine/dialogue/dialogue\.c:11[67]\d:\d+: runtime error: .*misaligned", "dialogue-save-align",
     "osk_dialogue_save (dialogue.c:1166) writes a DlgSave straight into the save's buffer, where its chunk begins at any byte: "
     "fill a local one and memcpy it, as osk_dialogue_load does"),
)


def overlay(data: Path, skyrim: Path, tools: Path, out: Path) -> Path:
    """`data` with tables that fit this checkout's engine; `data` itself when they cannot be made."""
    if not (skyrim / "Skyrim.esm").is_file() or not all((tools / t).is_file() for _, t, _ in TABLES):
        print(f"note: no Skyrim in {skyrim} or no converters in {tools}: {data} is used as it is")
        return data
    plugins = plugins_of(data)
    if len(plugins) > 2:
        out = out.with_name(out.name + "_dlc")
    out.mkdir(parents=True, exist_ok=True)
    lock = open(out / ".lock", "w")
    try:
        import fcntl
        fcntl.flock(lock, fcntl.LOCK_EX)  # (several ctests may want it at once)
    except ImportError:
        pass
    made = {f for files, _, _ in TABLES for f in files}
    for src in data.iterdir():
        dst = out / src.name
        if src.name in made or src.name.startswith(".") or src.is_dir():
            continue
        if src.suffix in (".csv", ".json", ".md") or src.name.endswith(("_needed.txt", "_report.txt", "_variants.txt")):
            if dst.is_symlink():
                dst.unlink()  # the converters write lists of these names: through a link into `data` itself
            continue
        if dst.is_symlink() and os.readlink(dst) != str(src):
            dst.unlink()
        if not dst.is_symlink() and not dst.exists():
            dst.symlink_to(src)
    for files, tool, extra in TABLES:
        exe = tools / tool
        if all((out / f).is_file() and (out / f).stat().st_mtime > exe.stat().st_mtime for f in files):
            continue
        cmd = [exe, *extra, "--data", skyrim, "--out", out / files[0]]
        if tool == "osk-doors" and (data / "mesh_variants.txt").is_file():
            cmd += ["--variants", data / "mesh_variants.txt"]
        r = subprocess.run([str(c) for c in cmd], capture_output=True, text=True, env=dict(os.environ, OSKC_PLUGINS=",".join(plugins)))
        if r.returncode:
            sys.exit(f"{tool} failed:\n{r.stdout[-2000:]}{r.stderr[-2000:]}")
        print(f"converted {', '.join(files)}")
    return out


def plugins_of(data: Path):
    """The plugins `data` was made from (its manifest names those beside the game's own two)."""
    try:
        lines = (data / "opensk_manifest.txt").read_text(errors="replace").splitlines()
    except OSError:
        lines = []
    return ["Skyrim.esm", "Update.esm"] + [w[1] for w in (l.split() for l in lines) if len(w) > 1 and w[0] == "plugin"]


def play(exe: Path, scenario: int, data: Path, log: Path, timeout: float):
    t0 = time.time()
    env = dict(os.environ)
    env.setdefault("UBSAN_OPTIONS", "print_stacktrace=1")
    with open(log, "wb") as f:
        try:
            code = subprocess.run([str(exe), "--scenario", str(scenario), "--data", str(data)], stdout=f, stderr=subprocess.STDOUT,
                                  env=env, timeout=timeout).returncode
        except subprocess.TimeoutExpired:
            code = None
    return scenario, code, log.read_text(errors="replace"), time.time() - t0


def findings(text: str):
    """The lines of the suite itself; a message of several lines is put together."""
    out = []
    for line in text.splitlines():
        if re.match(r"  (ok  |FAIL|KNOWN_GAP|GAP_CLOSED| {4})|SCENARIO|RESULT|SKIP", line):
            out.append(line)
        elif out and not line.startswith("[") and re.match(r"  (KNOWN_GAP|FAIL|GAP_CLOSED)", out[-1]) and line.strip():
            out[-1] += " / " + line.strip()
    return out


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--scenario", type=int, action="append", choices=sorted(NAMES), help="repeatable; all without it")
    ap.add_argument("--data", type=Path, help="converted data")
    ap.add_argument("--skyrim", type=Path, default=Path(os.environ.get("SKYRIM_DATA", STEAM)), help="Skyrim's Data folder")
    ap.add_argument("--as-is", action="store_true", help="do not convert the tables again")
    ap.add_argument("--asan", action="store_true", help="the ASan + UBSan build")
    ap.add_argument("--exe", type=Path, help="this binary, nothing is built")
    ap.add_argument("--jobs", type=int, default=4)
    ap.add_argument("--timeout", type=float, help="seconds a scenario may take (1800; 5400 with --asan)")
    ap.add_argument("--report", type=Path, help="write the gaps and failures as Markdown")
    ap.add_argument("-v", "--verbose", action="store_true", help="every check")
    a = ap.parse_args()

    data = a.data or Path(os.environ.get("OSK_INGAME_DATA") or os.environ.get("OSK_DATA") or Path.home() / "OpenSK-Vita-data")
    data = data.expanduser().resolve()
    missing = [n for n in NEEDED if not (data / n).is_file()]
    if missing:
        print(f"SKIP: no converted Skyrim data ({data / missing[0]} is not there): scripts/convert_all.py makes it")
        return 0

    preset = "host-asan" if a.asan else "host"
    exe = a.exe.resolve() if a.exe else ROOT / "build" / preset / "tests" / "test_ingame_quests_parity"
    if not a.exe:
        if not (ROOT / "build" / preset / "CMakeCache.txt").is_file():
            subprocess.run(["cmake", "--preset", preset], cwd=ROOT, check=True, stdout=subprocess.DEVNULL)
        r = subprocess.run(["cmake", "--build", "--preset", preset, "--target", "test_ingame_quests_parity"], cwd=ROOT,
                           capture_output=True, text=True)
        if r.returncode:
            print(r.stdout[-4000:] + r.stderr[-2000:])
            return 1
    if not a.as_is:
        # the converters: the ordinary build's (the checked ones take long), else those beside the binary
        for tools in (ROOT / "build/host/tools/oskc", exe.parent.parent / "tools/oskc"):
            if (tools / "osk-records").is_file():
                break
        data = overlay(data, a.skyrim, tools, ROOT / "build" / "ingame_data")

    logs = ROOT / "build" / "ingame_logs"
    logs.mkdir(parents=True, exist_ok=True)
    tag = "asan" if "asan" in str(exe) else "host"
    todo = a.scenario or sorted(NAMES)
    timeout = a.timeout or (5400 if tag == "asan" else 1800)
    bad, report, total = 0, [], [0, 0, 0, 0]
    with concurrent.futures.ThreadPoolExecutor(max(1, a.jobs)) as pool:
        runs = [pool.submit(play, exe, n, data, logs / f"{tag}_{n}.log", timeout) for n in todo]
        for run in runs:
            n, code, text, took = run.result()
            lines = findings(text)
            res = next((re.findall(r"=(\d+)", l)[1:] for l in reversed(lines) if l.startswith("RESULT")), None)
            sanitizer = [l for l in text.splitlines() if re.search(r"ERROR: AddressSanitizer|runtime error:|LeakSanitizer", l)]
            for pattern, name, what in KNOWN_UB:
                mine = [l for l in sanitizer if re.search(pattern, l)]
                if mine:
                    sanitizer = [l for l in sanitizer if l not in mine]
                    lines.append(f"  KNOWN_GAP {name}: {what} ({len(mine)} UBSan reports)")
            ok = code == 0 and not sanitizer and (res is not None or any(l.startswith("SKIP") for l in lines))
            bad += not ok
            what = "timed out" if code is None else f"died with {code}, no result" if res is None and code else f"exit {code}"
            if res:
                p, f, g, c = map(int, res)
                total = [x + y for x, y in zip(total, (p, f, g, c))]
                what = f"{p} passed, {f} failed, {g} known gaps, {c} closed"
            print(f"{'PASS' if ok else 'FAIL'}  {n} {NAMES[n]}: {what}" + (f", {len(sanitizer)} sanitizer reports" if sanitizer else "") + f" ({took:.0f} s)")
            for l in lines:
                if a.verbose or re.match(r"  (FAIL|KNOWN_GAP|GAP_CLOSED)", l):
                    print(l)
            for l in sanitizer[:20]:
                print("  " + l)
            if not ok:
                print(f"  log: {logs / f'{tag}_{n}.log'}")
            report += [f"## {n}. {NAMES[n]}: {what}", ""]
            report += ["- " + l.strip() for l in lines if re.match(r"  (FAIL|KNOWN_GAP|GAP_CLOSED)", l)] + ["- " + l for l in sanitizer] + [""]
    if len(todo) > 1:
        print(f"{'FAIL' if bad else 'PASS'}  {total[0]} passed, {total[1]} failed, {total[2]} known gaps, {total[3]} closed")
    if a.report:
        a.report.write_text("# In-game parity\n\n" + "\n".join(report))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
