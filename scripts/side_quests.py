#!/usr/bin/env python3
"""Every side quest played by the test player in the real game code (osk-sim), nothing started or forced for him.

  scripts/side_quests.py --all                the whole set again from the beginning: every line, then every other quest (the old
                                              results and saves are put aside in ~/.opensk/side/before-<time>)
  scripts/side_quests.py                      what has no result yet, two at a time
  scripts/side_quests.py --only companions,DA05   some lines or quests, again
  scripts/side_quests.py --stuck              again those that did not finish
  scripts/side_quests.py --table              only writes docs/parity/SIDE_QUESTS.md from the results

A line of quests is one game: each goes on from the save its next quest began with (~/.opensk/side/saves), so nothing is played
twice. Results: ~/.opensk/side/results.json, logs: ~/.opensk/side/logs. A run is about half a minute. The saves come from the
owner's game and never go into the repository."""
import argparse, collections, fcntl, json, os, re, shutil, subprocess, sys, time
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SIDE = os.path.expanduser("~/.opensk/side")
START = os.path.expanduser("~/.opensk/saves/after_dragon_rising.sav")
LINES = {  # quests that follow each other (the rest are played one by one)
    "companions": ("Companions", "C00 C00VilkasTrainingQuest C01 C02 C03 C04 C05 C06 C06PostQuest"),
    "college": ("College", "MG01 MG02 MG03 MG04 MG05 mg06 MG07 MG08"),
    "thieves": ("Thieves Guild", "TG00 TG01 TG02 TG03 TG04 TG05 TG06 TG07 TG08A TG08B TG09"),
    "brotherhood": ("Dark Brotherhood", "DB01 DB02 DB02a DBSideContract01 DBSideContract02 DBSideContract03 DB03 DB04 DBSideContract04 DBSideContract05 "
                    "DB04a DB05 DB06 DB07 DBSideContract06 DBSideContract07 DBSideContract08 DB08 DBSideContract09 "
                    "DBSideContract10 DBSideContract11 DBSideContract12 DB09 DB10 DB11"),
    "imperial": ("Civil War", "CW00A CW01A CW02A CW03 CWSiegeObj CWPostWhiterunObj CWMission03 CWFortSiegeFort CWMission07 CWMission04 CWFinale CWObj"),
    # his errands in one hold, for a Jarl makes a friend of five people there his Thane (one he cannot do is passed over)
    "hold_reach": ("", "FreeformMarkarthD FreeformMarkarthJ FreeformMarkarthL FreeformMarkarthN FreeformMarkarthO FreeformKolskeggrA FreeformKarthwastenA Favor151 "
                   "FreeformMarkarthM Favor157 FreeformMarkarthE Favor250"),
    "hold_rift": ("", "FreeformRiften01 FreeformRiften02 FreeformRiften03 FreeformRiften04 t02 FreeformRiften05 FreeformRiften06 FreeformRiften07 FreeformRiften08 "
                  "FreeformRiften10 FreeformRiften11 FreeformRiften12 FreeformRiften13 FreeformRiften14 FreeformRiften15 FreeformRiften16 FreeformRiften17 "
                  "FreeformRiften18 FreeformRiften19 FreeformRiften20 FreeformRiften21 FreeformRiften22 FreeformRiften09 FreeformHeartwoodMill FreeformIvarstead02 FreeformRiftenThane"),
    "hold_haafingar": ("", "SolitudeFreeform04 SolitudeFreeform01 SolitudeFreeform02 SolitudeFreeform03 SolitudeFreeform06 FreeformDragonBridge01 Favor104 Favor109 MS06Start MS06 SolitudeFreeform07 Favor252"),
    "hold_whiterun": ("", "FreeformWhiterunQuest01 FreeformWhiterunQuest02 FreeformWhiterunQuest03 FreeformWhiterunQuest04 FreeformWhiterunQuest05 FreeformRiverwood01 RoriksteadFreeform"),
    "hold_eastmarch": ("", "FreeformWindhelmA FreeformSalviusFarmA Favor019 Favor013 Favor204 FreeformShipsWindhelm FreeformKynesgroveA"),
    "hold_hjaalmarch": ("", "FreeformMorthalB FreeformStonehillsA MS14 Favor001 Favor255"),
    "hold_pale": ("", "FreeformShipsDawnstar Favor153 Favor205 DA16 Favor256"),
    "hold_winterhold": ("", "MGRAppJzargo01 MGRAppOnmund01 MGRAppBrelyna01 Favor158 Favor018 Favor257 FreeformWinterholdA"),
    "hold_falkreath": ("", "Favor110 Favor154 FreeformFalkreathQuest01 FreeformFalkreathQuest03 FreeformFalkreathQuest03B Favor258"),
    "treasure": ("", "WE100ObjA WE100ObjB WE100ObjC WE100ObjD WE100ObjE WE100ObjF WE100ObjG WE100ObjH WE100ObjI WE100ObjJ"),  # (the ten letters the hunters of the wayside carry)
    "plague": ("", "Da13Intro DA13"),  # (a refugee met on the road tells of the shrine)
    "taste": ("", "DA11Intro DA11"),  # (the Hall of the Dead's Eola calls whom Verulus sent)
    # what goes on beside a guild's story, or against it: from a save of its line (STARTS)
    "maul": ("", "TG00MaulHandler TG00"), "arson": ("", "TG02B TG02"), "gulum": ("", "TG03SP TG03"), "fellglow": ("", "MG03_dunFellglowKeepQST MG03"),
    "arniel": ("", "MGRArniel01 MGRArniel02 MGRArniel03 MGRArniel04"), "urag": ("", "MGR20 MGR20B"), "sergius": ("", "MGR10 MGR11"),
    # (small jobs until each of the four towns has its great one, and the ceremony after them)
    "guild": ("", "TGBan TGTQ01 TGTQ02 TGTQ03 TGTQ04 TGLeadership TGFenceCaravan"),
    # (of the 24 stones two lie in the Brotherhood's sanctuary and in the Embassy, two where only the College lets him: who takes the first there is of them, goes to the party, and buys a house of the Jarl's)
    "crown": ("", "MG01 MG02 MG03 DB01 DB02 TG00 TG01 TG02 TG02B TG03 TG04 MQ201 MQ201RecoverGearMISC MS06Start MS06 SolitudeFreeform07 TGCrownMisc TGCrown"),
    "marriage": ("", "FreeformIvarstead03 RelationshipMarriage RelationshipMarriageFIN"),
    "butcher": ("", "MS11 MS11b"), "phial": ("", "MS12 MS12b"), "frostmere": ("", "dunFrostmereCryptQST dunFrostmereToggleQST"),
    # beside the main quest, from the saves scripts/mq_chapters.py keeps
    "embassy": ("", "MQ201 MQ201RecoverGearMISC"), "epilogue": ("", "MQ305 MQ306"), "blades": ("", "MQPaarthurnax FreeformSkyhavenTempleA FreeformSkyHavenTempleB FreeformSkyHavenTempleD"),
    "olava": ("", "DB06 DBOlavaReadingMiscObjective DBOlavaReadingTreasureObjective"),
    "torture": ("", "DarkBrotherhoodSanctuaryRepair DBTortureTreasureMiscObjective1 DBTortureTreasureMiscObjective2 DBTortureTreasureMiscObjective3 DBTortureTreasureMiscObjective4"),
    "silver": ("Companions", "C03 CR09"),  # (Aela's job is drawn when C03 ends, this one or CR11; after two of them the story goes on and there are no more)
    "stormcloak": ("Civil War", "CW00B CW01B CW02B CW03 CWSiegeObj CWMission04 CWFortSiegeFort CWMission07 CWMission03 CWFinale CWObj"),
}

# lines that do not begin at the general save
STARTS = {"silver": "companions/C03", "hold_winterhold": "college/MG04",  # (most of the people there he can help study at the College; from the Eye's burst on they say one thing only)
          "arson": "thieves/TG02", "guild": "thieves/end", "gulum": "thieves/TG03", "fellglow": "college/MG03", "arniel": "college/end", "urag": "college/end", "sergius": "college/end", "olava": "brotherhood/DB06", "torture": "brotherhood/end",
          "embassy": "mq/1/MQ201", "crown": "mq/1/MQ201", "phial": "mq/1/MQ205", "epilogue": "mq/1/MQ305", "blades": "mq/1/MQ301"}

# What only a member can do starts from the save of his line: (its save, the quests' beginnings). First match wins.
AFTER = [
    ("stormcloak/end", "Favor253 Favor254"),  # (Whiterun's Jarl offers it only when it is Vignar; Ulfric only to one who won holds for him)
    ("companions/C04", "CR10 CR11"),
    ("CR13/end", "CR05 CR08 CR14"),  # (both twins cured: until then they ask for nothing but that)
    ("companions/C03", "CR02 CR04 CR06 CR08 CompanionsRadiantMiscObjective"),  # (no jobs while a quest of the story runs)
    ("companions/end", "CR CompanionsMisc"),
    ("college/MG03", "dunGauldursonQST"),  # (the third part of the amulet lies in Saarthal, shut until the College digs there)
    ("college/MG05", "MGR20 MGR01 MGR02 MGR1"),
    ("college/end", "MGR"),
    ("thieves/TG00_10", "TG00ArrestMonitor"),
    ("thieves/TG07_40", "FreeformValdDebt"),
    ("thieves/TG01_20", "TG01ActorKillMonitor"),  # (from there on the three can die)
    ("thieves/TG04_40", "TG04ActorKiIllMonitor"),
    ("mq/1/MQ201", "FreeformHighHrothgarA"),
    ("mq/1/MQ206", "NN01"),  # (Blackreach is open)
    ("thieves/TG04", "TGRBE TGRDU TGRFO TGRGF TGRHC TGRNT TGRSL TG04"),
    ("thieves/end", "TGLarceny"),  # (the last of the things he brings Delvin is on Mercer)
    ("brotherhood/end", "DBRecurring DBrecurring"),
    ("brotherhood/DB02", "DBDestroy"),
    ("brotherhood/DB04", "DBEviction"),
    ("imperial/end", "CW03 CWM CWO CWR CWS CWF CWC CWP"),
]
HOME = {}  # {quest: the line it counts in}
for _n, (_, _l) in LINES.items():
    for _q in _l.split():
        HOME.setdefault(_q, _n)
SAVE_AT = {"thieves": "TG00:10,TG01:20,TG04:40,TG07:40"}  # {line: "QUEST:stage,..."}: more saves on the way, in that order

# What a quest asks of the player himself: skills no line of quests gives him
SETUP = {q: f";player.advskill {k} 900000" for q, k in dict(MGRitual01="Destruction", MGRitual02="Illusion", MGRitual03="Conjuration", MGRitual04="Restoration", MGRitual05="Alteration").items()}


# (the heads of the four other witches he killed for the Companions and left lying)
SETUP.update({q: ";player.additem 2996f 4" for q in "CR01 CR02 CR04 CR05 CR06 CR07 CR08 CR12 CR13 CR14 CRTwinsPostQuest".split()})


# what a wizard brings: Magicka for an atronach, the skill a challenger or a student has heard of
# (bitten by a vampire some days ago; the gem is what the necromancers sell)
SETUP["VC01"] = ";player.addspell b8780;player.additem 2e504 1"
SETUP["college"] = SETUP["hold_winterhold"] = SETUP["crown"] = ";player.setav Magicka 300"
SETUP.update({"WICastMagic02": ";player.setav Magicka 600", "WIChangeLocation03": ";player.advskill Alteration 60000",
              "WIChangeLocation04": ";player.advskill Restoration 60000;player.setav Magicka 600;player.addspell 211f0"})


FRAMES = {"TGBan": 24, "TGLarceny": 2, "DA04": 2, "DA15": 2, "MGRitual01": 2, "CR11": 2}  # a long way (the Guild's small jobs, over and over): that many times --frames
REDRAW = {"silver"}  # (from its start each time: what comes last is drawn on the way)
ROUNDS = {"CR13": 2}  # played more than once, and its last save kept for others


def path_of(save):
    """a save of the main quest (scripts/mq_chapters.py), or of one of the lines here"""
    return f"{os.path.dirname(START) if save.startswith('mq/') else SIDE + '/saves'}/{save}.sav"


def start_of(q):
    for save, names in AFTER:
        if any(q.startswith(n) for n in names.split()):
            return path_of(save)
    return START


# Not to be had in the original either: what in its data says so. They count neither as played nor as missing.
CUT = {  # (what the game itself can tell, that nothing starts a quest, the test player says: "side: CUT")
    "TG03ActorKillMonitor": "starts when Sabjorn or Mallus dies during TG03, and both are essential all through it",
    "DA02KillObj": "\"Boethiah's Bidding\": only a property of DA02's script names it, and no line of that script uses it",
    "DB01MiscObjective": "the talk about the jester at Whiterun's stables that shows it is begun by a trigger the game places nowhere (what Cicero himself wants is DB01Misc, a quest without a journal entry)",
    "CR03": "nothing starts it: no node of the story manager, no script, no dialogue",
    "DialogueFollower": "\"... is waiting for you\" is never shown: its script only ever takes the objective down (FollowerFollow), nothing puts it up",
    "CWCampaignObj": "belongs to CWCampaign, which only CWScript.StartNewCampaign starts, and nothing calls that (the war's old campaigns)",
    "CWResolution01": "its keyword is sent by CWCampaign alone, which nothing starts",
    "CWResolution02": "its keyword is sent by CWCampaign alone, which nothing starts",
    "CWFortSiegeCapital": "the battle for a small hold's capital: CWScript.CreateMissions sends its keyword only when a hold's own counter is at 99, and sets it to 0 itself for every hold but Solitude's and Windhelm's, whose capitals have the other siege (CWFinale only sets stages of it, for its soldiers)",
    "MS13Intro": "Lucan and Camilla are kept by The Golden Claw, which runs from the start: the original does not start it either",
    "FreeformWinterholdA": "Birna's jar, which its last stage asks for, lies only in the developers' own container",
    "FreeformFalkreathQuest01": "the dialogue that starts it asks for IsInFriendStatewithPlayer >= 75, which never comes about",
}

ENDS_AT = {"CWFinale": 400, "C06PostQuest": 200, "MG03_dunFellglowKeepQST": 255, "WIGamesTag": 255}  # over, though the quest itself runs on

NO_END = set()  # quests that no stage completes: they just stop


def quests():
    """[(quest, group)] of quests.txt: every quest with a journal entry that is not of the main quest"""
    out = []
    for l in open(os.path.join(ROOT, "scripts", "side_quests.txt")):
        l = l.split("#")[0].strip()
        if l.endswith(":"):
            group = l[:-1]
        elif l:
            out += [(q.rstrip("*"), group) for q in l.split()]
            NO_END.update(q.rstrip("*") for q in l.split() if q.endswith("*"))
    return out


def parse(log, line):
    """{quest: {...}} of one run"""
    R, last, cell, on, whose = collections.OrderedDict(), "at the start", "", None, set()
    err, un = collections.Counter(), set()
    obj = collections.defaultdict(dict)  # {quest: {objective: completed}} since it began
    def q(n):
        return R.setdefault(n, dict(state="", began="", stages=[], byhand=[], why="", open=[]))
    for l in open(log, errors="replace"):
        if "side:" not in l and "mq:" not in l and "bot: lost" not in l and "script" not in l and "entered" not in l and ": objective " not in l:
            continue
        m = re.search(r"quest (\S+): objective (\d+) (displayed|completed|failed)", l)
        if m:
            obj[m[1]][m[2]] = m[3] == "completed"
        m = re.search(r"side: BEGINS (\S+)", l)
        if m:
            x = q(m[1])
            x["began"], x["state"] = x["began"] or last, "" if x["state"] == "ended" else x["state"]
        m = re.search(r"mq: \d+ s (\S+) stage (-?\d+)( completed)?", l)
        if m:
            x = q(m[1])
            if int(m[2]) and int(m[2]) not in x["stages"]:
                x["stages"].append(int(m[2]))
            if m[3]:
                x["state"], x["why"] = "finished", ""
        m = re.search(r"side: OVER (\S+) stage (-?\d+) completed (\d)(?: shown (\d+) open (\d+) completes (\d))?(?: last (\d))?(?: failed (\d))?", l)
        if m:
            x = q(m[1])  # (stopped before its end is not finished: a favour whose place he left, a job that was not taken)
            done = m[6] == "0" and (m[5] == "0" and m[4] != "0" or obj[m[1]] and all(obj.pop(m[1]).values()))  # (no stage completes it: all it asked for was done)
            done = done or m[7] == "1" and m[5] == "0" and (m[4] != "0" or m[1] in NO_END and int(m[2]) > 0) and not m[1].startswith("Favor")  # (its last stage stops it without the word "completed": C02, TG03SP)
            failed = m[8] == "1" and m[3] != "1"  # (whom it was about is dead: that is an end, but not the quest played)
            done = done and not failed
            x["state"] = "ended" if failed else "finished" if m[3] == "1" or done else "finished" if x["state"] == "finished" else "ended"
            x["why"] = "" if x["state"] == "finished" else f"failed at stage {m[2]}" if failed else f"stopped at stage {m[2]} without being completed"
        m = re.search(r"side: on (\S+) \(stage", l)
        if m:
            on = m[1]
            whose = {on} | ({on} if on in line else {w for w in whose if w in line})  # (another quest played on the way: its helps are this one's too)
        m = re.search(r"side: (?:.*: )?(BY HAND.*)", l)
        if m and on:
            for w in whose:
                q(w)["byhand"].append(m[1][9:160])
        m = re.search(r"bot: lost at \((-?\d+) (-?\d+) -?\d+\), put at \((-?\d+) (-?\d+) ", l)
        if m and on:  # (no headway for 25 s: set on along the way he was walking, in the same place)
            x = [int(v) for v in m.groups()]
            q(on)["nudged"] = q(on).get("nudged", 0) + (((x[0] - x[2]) ** 2 + (x[1] - x[3]) ** 2) ** 0.5 > 150)
        m = re.search(r"mq: ASSIST: (.*?(?:killed|beaten down to 10% health|the fight's help now))", l)
        if m and on:
            for w in whose:
                q(w)["byhand"].append("helped in a fight: " + m[1])
        m = re.search(r"mq: TRAVEL to .*?, (\d+) away(.*), (?:(?:no nearer|no path) for|no way there)", l)
        if m and on:
            for w in whose:
                q(w)["byhand"].append(f"set down{' behind the door' if 'next door' in m[2] else ''} {m[1]} units on: no way there on foot")
        m = re.search(r"side: END (\S+) stage (-?\d+) running (\d): (.*)", l)
        if m and q(m[1])["state"] != "cut":
            q(m[1])["why"] = f"stage {m[2]}, {'running' if m[3] == '1' else 'not running'}: {m[4]}"
        m = re.search(r"side: CUT (\S+) stage (-?\d+): (.*)", l)
        if m and q(m[1])["state"] != "finished":
            q(m[1]).update(state="cut", why=m[3])
        m = re.search(r"side:   open objective (\d+ .*)", l)
        if m and on:
            q(on)["open"].append(m[1])
        m = re.search(r"mq: to \w+ \((.*?)\): (.*) \(topic", l) or re.search(r"side: ((?:walk|use|take|visit|kill|loot|give|break|leave|wait|talk).*)", l) or re.search(r"(entered (?:interior|world) \w+)", l)
        if m:
            last = f'told {m[1]} {m[2]}' if m.re.groups == 2 else m[1]
        m = re.search(r"W script error: (.*?)(?: on \w+/\d+)?$", l)
        if m:
            err[m[1]] += 1
        m = re.search(r"script: unbound native (\S+)", l)
        if m:
            un.add(m[1])
    for n, x in R.items():
        if n in ENDS_AT and max(x["stages"], default=-1) >= ENDS_AT[n]:
            x["state"], x["why"] = "finished", ""
        if not x["state"] and not x["why"] and x["stages"]:
            x["why"] = f"the run's time was up at stage {x['stages'][-1]}"
    return R, err, un


def main():
    a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    a.add_argument("--sim", default=f"{ROOT}/build/host/engine/app/osk-sim")
    a.add_argument("--data", default=os.environ.get("OSK_PLAY_DATA") or os.path.expanduser("~/OpenSK-Vita-data-v18"))
    a.add_argument("--only", default="")
    a.add_argument("--stuck", action="store_true")
    a.add_argument("--helped", action="store_true", help="again those that were finished with a hand only")
    a.add_argument("--nudged", action="store_true", help="again those where he was set on along his way")
    a.add_argument("--single", action="store_true", help="none of the lines")
    a.add_argument("--table", action="store_true")
    a.add_argument("--reread", action="store_true", help="plays nothing: what the logs of the last runs say was finished on the way")
    a.add_argument("--all", action="store_true", help="everything again from the beginning")
    a.add_argument("--fresh", action="store_true", help="a line from its beginning, not from the save of the quest it stopped in")
    a.add_argument("--from", dest="start", default="", help="a line on from this quest (its save), whatever the results say")
    a.add_argument("--jobs", type=int, default=2)
    a.add_argument("--frames", type=int, default=200000)
    a.add_argument("--tries", type=int, default=1, help="again when it did not finish by itself, from the same save")
    a.add_argument("--level", type=int, default=30)
    o = a.parse_args()
    for d in ("logs", "saves"):
        os.makedirs(f"{SIDE}/{d}", exist_ok=True)
    rf = f"{SIDE}/results.json"
    if o.all:
        old = f"{SIDE}/before-{time.strftime('%Y%m%d-%H%M%S')}"
        os.makedirs(old)
        for n in ("results.json", "saves", "logs"):
            if os.path.exists(f"{SIDE}/{n}"):
                os.replace(f"{SIDE}/{n}", f"{old}/{n}")
        for d in ("logs", "saves"):
            os.makedirs(f"{SIDE}/{d}")
        o.fresh, o.tries = True, max(o.tries, 2)
    res = json.load(open(rf)) if os.path.exists(rf) else {}
    allq = quests()
    if o.reread:
        for log in sorted(os.listdir(f"{SIDE}/logs")):
            for q, r in parse(f"{SIDE}/logs/{log}", [log[:-4]])[0].items():
                if r["state"] == "finished" and rank(r) > rank(res.get(q)):
                    print(q, "finished in", log)
                    res[q] = dict(r, log=log, errors={}, unbound=[])
        json.dump(res, open(rf, "w"), indent=1)
    elif not o.table:
        want = [w for w in o.only.split(",") if w]
        todo = []
        again = lambda q: q not in res or o.stuck and res[q]["state"] != "finished" and q not in CUT or o.helped and good(res[q]) == 2 or o.nudged and res[q].get("nudged", 0) > 0
        for n, (_, l) in LINES.items():
            if n in want or not want and not o.single and any(HOME[q] == n and again(q) for q in l.split()):
                todo.append((n, l.split()))
        for q, g in allq:
            if q in want or not want and q not in HOME and again(q):
                todo.append((q, [q]))
        for n, l in todo[:]:  # (what the others start from is played too when its save is missing, finished on the way of another or not)
            src = (STARTS.get(n, "/") if len(l) > 1 else start_of(n)[:-4]).split("/")[-2]
            if src in ROUNDS and not os.path.exists(f"{SIDE}/saves/{src}/end.sav") and src not in [x[0] for x in todo]:
                todo.insert(0, (src, [src]))
        run_all(o, todo, res, rf)
    table(res, allq)


def good(r):
    """3 finished by himself, 2 with a hand, 1 begun, 0 not even that"""
    return 0 if not r or r["state"] == "not begun" else 1 if r["state"] != "finished" else 2 if r["byhand"] else 3


def rank(r):
    """the better of two runs: by how it ended, then by how often he had to be set on along his way"""
    return good(r), -(r or {}).get("nudged", 0)


def run_all(o, todo, res, rf):
    sim = shutil.copy(o.sim, f"{SIDE}/osk-sim-{os.getpid()}")
    rev = subprocess.run(["git", "-C", ROOT, "rev-parse", "--short", "HEAD"], capture_output=True, text=True).stdout.strip()
    tried, mine = collections.Counter(), set()  # how often each was played; whose results are of this run
    live, t0, lock = [], time.time(), open(rf + ".lock", "w")
    while todo or live:
        while todo and len(live) < o.jobs:
            busy = {x[0] for x in todo} | {x[0] for x in live}  # (first the lines whose saves others start from)
            i = next((i for i, x in enumerate(todo) if (STARTS.get(x[0], "/") if len(x[1]) > 1 else start_of(x[0])[:-4]).split("/")[-2] not in busy - {x[0]}), None)
            if i is None:
                break
            n, line = todo.pop(i)
            sv, first = (path_of(STARTS[n]) if n in STARTS else START) if len(line) > 1 else start_of(n), 0
            if not os.path.exists(sv):
                print(f"{n}: no {sv} yet (its line has not come that far), from the general save", flush=True)
                sv = START
            if len(line) > 1 and not o.fresh and n not in REDRAW:  # (on from the last quest of the line that has a save and is not finished)
                while o.start in line and first < line.index(o.start) and os.path.exists(f"{SIDE}/saves/{n}/{o.start}.sav"):
                    first = line.index(o.start)
                while o.start not in line and first < len(line) - 1 and (good(res.get(line[first])) == 3 if tried[n] or o.helped else res.get(line[first], {}).get("state") == "finished") and os.path.exists(f"{SIDE}/saves/{n}/{line[first + 1]}.sav"):
                    first += 1
                if first:
                    sv = f"{SIDE}/saves/{n}/{line[first]}.sav"
            d = f"{SIDE}/saves/{n}"
            os.makedirs(d, exist_ok=True)
            log = f"{SIDE}/logs/{n}.log"
            env = dict(os.environ, OSK_BOT="mq:" + ",".join(line[first:]), OSK_VISUAL_TIMEOUT_S="0.05", OSK_CONSOLE_LATE=f"30:player.setlevel {o.level - 1};player.advskill Smithing 60000;player.additem f 40000;player.additem 139ad 1;player.additem 139bf 200;player.advskill Speechcraft 60000;player.additem 3eade 10;player.additem 39be5 300;player.additem 139b7 1;player.advskill TwoHanded 300000;player.addperk babe8;player.addperk 79346;player.addperk 79347;player.addperk 79348;player.addperk 79349;player.addperk be124;player.addperk 18e6a;player.addperk 18e6b;player.addperk 18e6c;player.addperk 18e6d;player.advskill Pickpocket 60000;player.advskill Sneak 60000;player.additem 2e4e2 10;player.additem 2e4e4 10;player.additem 2e4e6 10;player.additem 2e4f4 10;player.additem 2e4fc 10" + SETUP.get(n, ""))
            if tried[n]: env["OSK_SEED"] = str(tried[n])  # another game: other people from the levelled lists, other places
            if n.startswith("hold_"):
                env["OSK_SIDE_SKIP"] = "1"
            if n in ROUNDS:
                env["OSK_SIDE_ROUNDS"] = str(ROUNDS[n])
            if len(line) > 1 or n in ROUNDS:
                env["OSK_MQ_SAVES"] = d + "/new"
                env["OSK_MQ_SAVE_AT"] = SAVE_AT.get(n, "")
                shutil.rmtree(d + "/new", ignore_errors=True)
                os.makedirs(d + "/new")
            p = subprocess.Popen([sim, "--data", o.data.rstrip("/") + "/", "--load", sv, "--frames", str(o.frames * FRAMES.get(line[0], 8 if len(line) > 1 else 1)), "--fast", "--audio-volume", "0"],
                                 stdout=open(log, "w"), stderr=subprocess.STDOUT, env=env, stdin=subprocess.DEVNULL)
            live.append((n, line, first, d, log, p, time.time()))
        time.sleep(0.2)
        for x in live[:]:
            n, line, first, d, log, p, t = x
            if p.poll() is None:
                if time.time() - t < 300 * (8 if len(line) > 1 else 2):
                    continue
                p.terminate(), p.wait()
            live.remove(x)
            R, err, un = parse(log, line)
            fcntl.flock(lock, fcntl.LOCK_EX)  # (another run of this script may have added to them)
            res.clear()
            res.update(json.load(open(rf)) if os.path.exists(rf) else {})
            crash = p.returncode not in (0, None, -15)
            f = f"{d}/new/end.sav"
            if os.path.exists(f) and good(R.get(line[-1])) >= 2 and not (os.path.exists(f"{d}/end.sav") and tried[n] and good(res.get(line[-1])) > good(R.get(line[-1]))):
                os.replace(f, f"{d}/end.sav")
            for a in SAVE_AT.get(n, "").split(","):
                f = f"{d}/new/{a.replace(':', '_')}.sav"
                if os.path.exists(f):
                    os.replace(f, f"{d}/{os.path.basename(f)}")
            for q in line[first:]:
                r = R.get(q, dict(state="", began="", stages=[], byhand=[], why="", open=[]))
                r["state"] = r["state"] or ("stuck" if r["stages"] or r["began"] else "not begun")
                if crash and r["state"] != "finished":
                    r["why"] = f"CRASH (exit {p.returncode}) " + r["why"]
                r.update(rev=rev, log=os.path.basename(log), errors=dict(err.most_common(6)), unbound=sorted(un))
                if q not in mine and HOME.get(q, n) == n and not (o.stuck or o.helped or o.nudged) or rank(r) >= rank(res.get(q)):
                    res[q] = r
                mine.add(q)
                f = f"{d}/new/{q}.sav"
                if os.path.exists(f):
                    os.replace(f, f"{d}/{q}.sav")
            for q, r in R.items():  # (others that finished on the way count too)
                if q not in line and r["state"] == "finished" and res.get(q, {}).get("state") != "finished":
                    r.update(rev=rev, log=os.path.basename(log), errors={}, unbound=[])
                    res[q] = r
                    mine.add(q)
            if not o.only:
                todo[:] = [x for x in todo if len(x[1]) > 1 or x[0] not in mine or good(res.get(x[0])) < 3 or x[0] in ROUNDS and not os.path.exists(f"{SIDE}/saves/{x[0]}/end.sav")]  # (its save starts others)
            tried[n] += 1
            lost = any((res.get(q) or {}).get("state") == "ended" for q in line)  # (failed as it can fail a player, whose ward was slain: he loads again)
            if tried[n] < (max(o.tries, 5) if lost and o.tries > 1 else o.tries) and any(good(res.get(q)) < 3 and (res.get(q) or {}).get("state") != "cut" for q in line):
                todo.append((n, line))
            json.dump(res, open(rf + ".new", "w"), indent=1)
            os.replace(rf + ".new", rf)
            fcntl.flock(lock, fcntl.LOCK_UN)
            show = [q for q in line[first:]]
            print(f"{time.time() - t0:5.0f} s  {time.time() - t:3.0f} s  " + "; ".join(f"{q} {res[q]['state']}" + (f" [{len(res[q]['byhand'])} by hand]" if res[q]["byhand"] else "") +
                  (f" ({res[q]['why']})" if res[q]["why"] and res[q]["state"] != "finished" else "") for q in show if res[q]["state"] != "not begun" or len(line) == 1 or res[q]["why"]), flush=True)
    os.remove(sim)


def verdict(q, res):
    """(played to the end, stage, why not) of a quest for the table"""
    r = res.get(q)
    if not r:
        return "no", "", "not played yet"
    at = str(r["stages"][-1]) if r["stages"] else ""
    if q in ENDS_AT and r["stages"] and max(r["stages"]) >= ENDS_AT[q]:  # (it goes on for good: soldiers stay at their posts)
        r = dict(r, state="finished")
    if r["state"] == "finished":
        on = r.get("nudged", 0)
        return ("helped", at, r["byhand"][0]) if r["byhand"] else ("yes", at, f"set on along his way {on} time{'s' * (on > 1)}" if on else "")
    if q in CUT or r["state"] == "cut":
        return "cut", at, CUT.get(q) or r["why"]
    why = {"not begun": "did not begin", "ended": "", "stuck": ""}.get(r["state"], r["state"])
    why = ": ".join(x for x in (why, r["why"]) if x) + ("; open objective: " + "; ".join(r["open"][:2]) if r["open"] else "")
    return "no", at, why


def table(res, allq):
    g = collections.OrderedDict()
    for q, group in allq:
        g.setdefault(group, []).append(q)
    v = {q: verdict(q, res) for q, _ in allq}
    n = collections.Counter(x[0] for x in v.values())
    out = ["# Side quests in the test player", "",
           "Written by `scripts/side_quests.py` (osk-sim, the whole game code on the computer); `scripts/side_quests.py --all` plays the whole set again.",
           "Every quest with a journal entry outside the main quest has its row. No stage is ever set and no quest started for the player.", "",
           "- **yes**: played from its own start to its end, all by himself.",
           "- **helped**: from its own start to its end, but there was something he could not do himself (get a thing under the crosshair, find the way",
           "  on foot), so that one thing was done for him. The reason names it. Not counted as played.",
           "- *set on along his way*: he made no headway for 25 s (caught at a corner, a shut door, a crowd), and was put down further along the path",
           "  he was walking, in the same place and at most 40 m on. No quest is moved by it, but it is not walking either, so it is counted.",
           "- **no**: the stage it came to, and why it stops there.",
           "- **cut**: cannot be had in the original game either; the reason says what in its data shows it.", "",
           "What a quest wants him to fetch and the shops sell or the fields grow (\"bring me 10 fire salts\") is put into his pack when he is asked for",
           "it, for he does not trade. From one place to another he goes as by fast travel, whether he has been there or not. What is to be made is really made at the forge, the workbench, the tanning rack or the table.", "",
           f"**{n['yes']} of {len(allq) - n['cut']} are played to the end**, {n['helped']} more with a hand, {n['no']} are not; {n['cut']} are cut.", ""]
    for group, qs in g.items():
        out += [f"## {group}: {sum(v[q][0] == 'yes' for q in qs)} of {sum(v[q][0] != 'cut' for q in qs)}", "", "| quest | played to the end | stage | reason |", "|---|---|---|---|"]
        out += [f"| {q} | {v[q][0]} | {v[q][1]} | {v[q][2].replace('|', '/')} |" for q in qs] + [""]
    os.makedirs(f"{ROOT}/docs/parity", exist_ok=True)
    open(f"{ROOT}/docs/parity/SIDE_QUESTS.md", "w").write("\n".join(out))
    print(next(x for x in out if "are played to the end" in x))


if __name__ == "__main__":
    sys.exit(main())
