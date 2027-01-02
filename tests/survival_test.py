#!/usr/bin/env python3
"""Survival Mode played in the whole game: the needs grow and take from the three bars, sleep helps, a level waits for it, diseases
change, blows get slower, the save keeps it all, and switched off nothing of it is left. Asks for data with the plugin in it."""
import os, re, subprocess, sys, tempfile

def play(sim, data, script, out=None, load=None):
    with tempfile.NamedTemporaryFile("w", suffix=".txt", delete=False) as f:
        f.write(script + "\nquit\n")
    cmd = [sim, "--data", data, "--frames", "9000", "--fast", "--audio-volume", "0"]
    cmd += (["--save", out] if out else []) + (["--load", load] if load else [])
    try:
        r = subprocess.run(cmd, env=dict(os.environ, OSK_SIM_SCRIPT=f.name), capture_output=True, timeout=300)
    finally:
        os.unlink(f.name)
    log = (r.stdout + r.stderr).decode("utf-8", "replace")
    states = []
    for line in re.findall(r"script: survival: (.*)", log):
        v = {"on": line.startswith("on")}
        for k in ("menu", "temperature", "warmth", "lockpick"):
            v[k] = float(re.search(k + r" (-?[\d.]+)", line)[1])
        for k in ("cold", "exhaustion", "hunger"):
            need, lost = re.search(rf"needs:.*?{k} (\d+)", line), re.search(rf"lost:.*?{k} (\d+)%", line)
            v[k], v[k + "_lost"] = float(need[1]), float(lost[1])  # (percent, as the plugin's scripts last set it)
        for k in ("health", "magicka", "stamina"):
            v[k] = float(re.search(k + r" \d+ of (\d+)", line)[1])
        v["carry"] = float(re.search(r"carries \d+ of (\d+)", line)[1])
        v["swings"] = float(re.search(r"swings ([\d.]+)", line)[1])
        states.append(v)
    return states, log

def main():
    sim, data = sys.argv[1], os.environ.get("OSK_SURVIVAL_DATA") or os.environ.get("OSK_DATA") or os.path.expanduser("~/OpenSK-Vita-data-17se/")
    if not os.path.isfile(os.path.join(data, "records.osk")):
        print("SKIP: no game data")
        return 77
    bad = []
    def check(ok, what, seen=""):
        if not ok: bad.append(f"{what} {seen}")
    with tempfile.TemporaryDirectory() as tmp:
        save = os.path.join(tmp, "s.sav")
        one, log = play(sim, data, """limit 300
go 3c 20600 -44600 200
wait 4
console player.additem 1397e 1
equip 1397e 0
console player.addspell b8783
console player.addspell b877c
console player.addspell b877f
survival off
wait 20
survival
survival on
wait 12
console player.advskill onehanded 5000
hours 20
wait 6
survival
hours 9 asleep
wait 4
survival
close
wait 20
survival""", out=save)
        if "has no Survival Mode" in log or not re.search(r"learnt ability 0500", log):
            print("SKIP: this data has no Survival Mode")
            return 77
        if len(one) != 6 or not os.path.exists(save):
            print(log[-3000:])
            return 1
        _, before, _, tired, slept, after = one  # (switching says it too)
        check(not before["on"] and before["swings"] == 1 and before["carry"] == 300, "switched off it changes nothing", before)
        check(tired["on"] and tired["exhaustion_lost"] > 30 and tired["magicka"] < before["magicka"] * 0.7, "tired: less magicka", tired)
        check(tired["hunger_lost"] > 20 and tired["stamina"] < before["stamina"] and tired["swings"] < 0.9, "hungry: less stamina, slower blows", tired)
        check(tired["carry"] == before["carry"] - 150, "less to carry", tired)
        check(not tired["menu"] and slept["menu"], "after a sleep the level can be taken", slept)
        check(after["exhaustion"] <= 160 and after["magicka"] > tired["magicka"], "and he is rested, as well as one is in the open", after)
        check(re.search(r"learnt ability 0500082e|learnt ability 05000830", log, re.I), "Brain Rot and Bone Break Fever become the mode's own")
        two, log = play(sim, data, """limit 300
wait 6
survival
go 3c 108000 90000 -4000 0
console tgm
hours 2
wait 6
survival
console player.setav health 100
wait 3
hours 1
wait 6
console player.setav health 100
wait 3
hours 1
wait 6
survival
go in 1605e -121 -240 40 180
wait 60
survival
survival off
wait 20
survival""", load=save)
        if len(two) != 6:
            print(log[-3000:])
            return 1
        loaded, north, again, fire, _, off = two
        same = [k for k in loaded if k not in ("temperature",) and abs(loaded[k] - after[k]) > (30 if k in ("cold", "exhaustion", "hunger") else 3)]
        check(loaded["on"] and not same, f"the save keeps it ({same})", (after, loaded))
        check(north["temperature"] >= 3 and north["cold"] > loaded["cold"] + 100 and north["health"] < loaded["health"], "the north takes health", north)
        check(again["cold"] > north["cold"] and again["health"] < north["health"], "SetActorValue sets the base, not what the cold has left of it", (north, again))
        check(again["health"] + again["cold_lost"] < 102, "nor does the maximum grow", again)
        check(fire["cold"] < again["cold"] - 50 and fire["health"] > again["health"], "a fire warms", (north, fire))
        check(not off["on"] and off["health"] == before["health"] and off["magicka"] == before["magicka"] and off["stamina"] == before["stamina"] and off["carry"] == before["carry"] and off["swings"] == 1, "switched off it is all gone", off)
    for b in bad: print("FAIL", b)
    print("survival: %s" % ("OK" if not bad else f"{len(bad)} wrong"))
    return 1 if bad else 0

if __name__ == "__main__":
    sys.exit(main())
