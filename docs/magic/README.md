# Magic (T-M1): records v1.5, engine/magic, app glue

First data-driven magic: the player equips spells per hand and has a shout in the voice slot. Starter set:
- **Flames**: concentration fire, with burn.
- **Sparks**: concentration shock; it also damages magicka.
- **Firebolt**: fire and forget, missile.
- **Healing**: concentration, self.
- **Candlelight**: fire and forget, self; puts a light orb over the player.
- **Unrelenting Force**: shout; stagger, knockback and cooldown.

Every value comes from the converted records (records.osk v1.5) except the ones marked **[ASSUMED]**, which are
engine choices, and **[ENGINE]**, which are values that are not in Skyrim.esm. UESP refused automated access on
2026-12-08 (HTTP 403), so formulas cited "UESP (from memory)" were not re-checked against the page.

## Data: records.osk v1.5 (`shared/include/osk/records_magic.h`)

`osk-records` (tools/oskc/magic_records.cpp) writes nine tables in the usual RTAB layout. Counts are from the live
records.osk:

| Table | Rows | Row | Notes |
|---|---|---|---|
| SPEL | 827 | 64 B | SPIT cost/type/cast/delivery/charge, ETYP equip slot, MDOB, effects list (mgef, magnitude, area, duration), `cond_mask` (per-effect CTDA) |
| MGEF | 957 | 160 B | DATA (flags, base cost, assoc item, skill, resist AV, archetype, AVs, projectile, explosion, cast/delivery, taper, casting light, art) + SNDD 6 slots + `conditions` (CTDA count) |
| ENCH | 604 | 44 B | ENIT + effects |
| SHOU | 75 | 52 B | 3 x (word, spell, recovery s) |
| WOOP | 81 | 8 B | word name (dragon-script font: digits stand for digraphs, WordDah = "D4"), translation |
| PROJ | 134 | 72 B | type (missile/lobber/beam/flame/cone/barrier/arrow), speed, range, gravity, radius, cone spread, impact force, light, sounds |
| LIGH | 435 | 64 B | radius, colour (sRGB), fade, flags |
| ARTO | 201 | 16 B | model path, type |
| EXPL | 143 | 64 B | light, sound, force, damage, radius, placed object |

Starter set as converted. Costs are SPIT; "eff" is the cost after skill 15:

| Spell | Form | Cost (eff) | Cast | Effect (MGEF) | Projectile / light |
|---|---|---|---|---|---|
| Flames | 00012FCD | 14/s (12.3) | concentration, aimed | FireDamageConcAimed 00013CA9: 8/s fire, resist AV 41; taper 0.3 over 0.1 s, curve 2 | FlamesProjectile 00012FCF: flame, 1000 u/s, range 768, radius 10; MagicLightFireball01 |
| Sparks | 0002DD2A | 19/s (16.8) | concentration, aimed | ShockDamageConcAimed 00013CAB: dual value, 8/s health + magicka (weight 1), resist AV 42 | ShockBoltConAim 00034190: beam, range 1024 |
| Firebolt | 00012FD0 | 41 (36.1) | fire and forget, 0.5 s charge | FireDamageFFAimed 00012F03: 25 fire; taper 0.3 over 1 s | FireboltProjectile01 00012E84: missile, 2500 u/s, range 10000 |
| Healing | 00012FCC | 12/s (10.6) | concentration, self | RestoreHealthConcSelf 0001CEA4: 10/s | casting light only |
| Candlelight | 00043324 | 21 (18.5) | fire and forget, self, 0.5 s charge | LightFFSelf 0001EA6C: Light archetype, 60 s | LIGH MagicLightLightSpell01 0003FA58: radius 450 |
| Unrelenting Force | SHOU 00013E07 | — | voice | levels 00013E09 / 00013F39 / 00013F3A: Stagger 0.75 / 1.25 / 1.5 + UnspecifiedDamage 2 / 5 / 10 | VoicePushProjectile01..03: cone, 1536 u/s, range 1000, spread 15, impact force 50; recovery 15 / 20 / 45 s |

Skipped effects (perk-gated in vanilla, no perks in the slice), each counted in `OskMagicStats.effects_skipped`:
- **Flames:** PerkIntenseFlames (MGEF has 7 CTDA).
- **Firebolt:** PerkImpact (2 CTDA).
- **Healing:** Respite stamina restore (SPEL `cond_mask` bit 1).

Voice spells use conditions differently. Unrelenting Force 3 has two Stagger effects, both conditioned, which pick a
variant per target. The first effect of each archetype is kept **[ASSUMED]**, because the condition functions are not
converted.

## Formulas

| What | Formula | Source |
|---|---|---|
| Skill cost | `cost * (1 - (skill * fMagicCasterPCSkillCostBase) ^ fMagicPCSkillCostScale)`, GMSTs 0.0025 / 0.65 | Skyrim.esm GMST; UESP Skyrim:Magic (from memory) |
| Auto-calc base cost | `sum(MGEF base cost * max(mag,1)^1.1 * max(dur/10,1)^1.1)`; concentration: per second, duration ignored | UESP (from memory). The converter reports 216 of 300 stored SPIT costs within ±1 (osk-records report). The runtime uses the stored SPIT cost and the formula only when SPIT is 0 |
| Resistance | `damage * (1 - min(res, max)/100) * (1 - min(magic res, max)/100)`, max = fPlayerMaxResistance | 85 **[ENGINE]** (not in Skyrim.esm); UESP Skyrim:Magic Resistance (from memory) |
| Concentration | magnitude and cost per second, drained while held; stops at 0 magicka (needs 10% of a second's cost to start) | — / start threshold **[ASSUMED]** |
| Fire and forget | charge for SPIT charge time, release to cast, cost paid on release; not enough magicka fizzles | — |
| Burn (taper) | lingering damage = applied damage * taper weight over taper duration; a re-hit refreshes and merges into one active effect per (target, MGEF) | MGEF DATA |
| Magicka regen pause | fDamagedMagickaRegenDelay 0.5 s after a cost | Skyrim.esm GMST |
| Stagger / knockback | Stagger effect -> actor stagger clip; push = magnitude * PROJ impact force * 8 units/s, horizontal, decaying over fKnockbackTime 0.3 s | push scale **[ASSUMED]**, time from GMST |
| Shout levels | hold < 0.45 s = 1 word, < 0.9 s = 2, 1.2 s = all 3 fire by themselves (capped by words known); cooldown = SHOU recovery | hold thresholds **[ASSUMED]** |
| Light | LIGH radius / colour (sRGB -> linear * fade, like world lights) on an orb at the GMST offsets (fMagicLightForward/SideOffset 13 / -28) beside the head, eye + 30 units | height **[ASSUMED]** |
| Flame stream | hit test = projectile radius + 24 units along the aim, range PROJ range, blocked by world collision | +24 **[ASSUMED]** |
| Cone wave | front moves at PROJ speed; hits every capsule inside cone spread + asin(r/d) as it passes, once each, unless a wall is between | — |
| Missile life | min(PROJ range, 6000 units) | **[ASSUMED]** slice budget |

## Runtime (`engine/magic`, `osk_magic`)

- **Shape:** pure C, no allocation, no dependency on actor, gfx or audio. Hooks: target (AVs, resistances, dead),
  hit (the app's bookkeeping), raycast (world collision) and sound.
- **Pools:** 48 active effects, 16 projectiles, 64 targets, 16 wave hits each.
- **Cost:** one update is O(hands × targets + projectiles × targets + active effects).
- **Data loading:** `magic_data.c` resolves spells from the tables at load time only (equip, menu, first sight of an
  NPC for resistances). Rows are read on demand.
- **Visuals (`magic_fx.c`):**
  - The paks hold no magic meshes: meshes/magic NIFs are particle systems and were never converted. So magic_fx
    builds 14 runtime OSKM disc meshes, one per visual family × (full, dim), each 9 vertices / 8 triangles / 512 B.
    They go through `OskGpuApi` with an EFFECT material and additive blending (effect_v + effect_add_f, the E3 path),
    with no texture and no new shader.
  - Sprites are camera-facing and drawn in the translucent pass. Sources:
    - hand glows, flame particles, beam segments;
    - missile head + trail, a 6-sprite cone ring, the light orb;
    - 6-particle impact bursts, healing motes.
  - **Fill budget:** projected radius ≤ 36 px, and the sum of disc areas ≤ 30000 px² per frame (5.7% of the screen).
    Past the budget, sprites are dropped in priority order. Cap: 40 draws.
- **Lights:** `osk_magic_lights` orders the light orb first, then missiles, then streams (mid-point) or hands
  (hand lights ×2 radius). The app merges at most 3 of them into the frame's 4 point lights by dropping the tail of
  the world lights, and darkens them with the location fade.
- **Sounds:** MGEF SNDD slots (charge, ready, release, concentration loop, hit) and the PROJ sound. They go through
  `osk_audio_find_desc` / `osk_audio_play_desc`, and every play is logged ("magic: sound SNDR ... -> voice").
  Many of them loop by their record, so each that goes on has an owner who ends it: what is heard of a spell held ready or
  streaming follows its hand's state, a flight its projectile, a fire its hazard (`voices_frame`, `osk_magic_place_left`).
  Whoever has no use for the handle plays with `osk_audio_play_desc_once`. `osk_audio_loops` lists what goes on (scenario 84).

## App glue (`engine/app/app_magic.c`)

- **Controls** (main_vita.c header): a spell hand casts with its button.
  - R = right hand and L = left hand, instead of attack and block.
  - Pressing R or L with the hands down raises them first.
  - SQUARE tap = draw / sheathe (sent on release); SQUARE hold ≥ 0.25 s = shout.
- **Menu:** choose MAGIC from the SELECT-tap tween, or SELECT + SQUARE: hold SELECT and press SQUARE within 0.35 s, because a longer SELECT hold alone opens
  I1's inventory.
  - D-pad picks; L / R puts the spell in that hand; CROSS = right hand / pick the shout / "Sword and shield".
  - CIRCLE, START or SELECT closes it.
  - It is drawn into the G1 HUD list, so there is no new draw path. The world keeps running while it is open
    (Skyrim pauses).
- **Body:** a spell hand hides the drawn sword (right) or the shield (left). Spells cast from the WEAPON / SHIELD bone
  of the drawn rig (`osk_body_hand_pos`), falling back to in front of the eye.
- **NPC hits:** go through app.c `cb_magic_hit`, the same bookkeeping as a sword hit:
  - hostility and in-combat flags, enemy bar;
  - stagger on Stagger effects, death + `quest_on_kill`;
  - knockback through `osk_actors_knockback`.
- **NPC resistances:** race + NPC ability spells (`osk_magic_resist_from_spells`), cached per ref on first sight. The
  player gets the Nord race abilities (Resist Frost 50%).
- **HUD:** spell names above the magicka / stamina bars; a shout cooldown bar.
- **Save:** chunk MAGC v1 (docs/save/SAVE_FORMAT.md).
- **Starting loadout:** sword and shield in hand, five spells known, Unrelenting Force with 3 words.
- **Captures:** `automagic.txt` (`flames|sparks|firebolt|healing|force|candle|all [s per step]`) works with
  autocombat.txt, which supplies the spawn and the approach. On host, use `OSK_AUTOMAGIC`. It:
  - scripts casting;
  - stops the approach within 450 units;
  - **freezes magic + fx (not the world) for 3 s** on a missile in flight and on each first contact, so 1 s window
    shots catch the moment. This is a capture aid only.

## NPC casters and staves (2026-12-21)

**What an NPC knows** (`app_magic.c`, NPC combat magic): the NPC_ SPLO list, the template it takes spells from, and its
race's spells. Leveled spell lists (LVSP) are resolved at its level, with the actor's own roll. A staff in its hand
casts the staff's ENCH. Bound weapons and light spells are not cast by NPCs yet.

**When it casts** (`engine/actor`): the combat style (CSTY: magic score, offensive / defensive weights) and the
fCombatMagic* / fCombatCast* settings from Skyrim.esm and TESV.exe choose the spell and how long it holds it:
- fire-and-forget attacks, concentration streams (4–10 s, then 0.5–2.5 s off);
- wards while its magicka is above fCombatMagicWardMagickaEquipLimit (0.5), held while above the cast limit (0.25);
- heals when hurt, armour spells and cloaks near the enemy, summons with no summon up.

**The cast moment:** the spell leaves at the clip's SpellFire event, as in Skyrim: aimed 0.167 s, self 0.367 s,
staff 0.341 s (MRh_SpellFire_Event of the cast clips). The player's spells leave on the same event, not on release.

**Range:** a caster keeps its distance. The far edge is min(opt + 512, 0.9 × range) and the near edge is opt − 256,
where opt = min(0.9 × range × 0.75, 1280). Firebolt gives 1,024–1,792 units. Closer than the near edge, it walks back:
straight away from the enemy, then ±0.6 and ±1.2 radians. If every way is blocked, it holds and casts for 2 s.

**Magicka:** an NPC pays base × fMagicCasterSkillCostMult × (1 − sqrt(skill × fMagicCasterSkillCostBase)), which is
0.5 × (1 − sqrt(skill × 0.005)). With too little magicka it does not cast. Magicka comes back at the race's rate.

**Spells reach:** the player's capsule, and other NPCs, through the same projectiles, streams and hit path as the
player's spells. A hit (and each burning tick) carries its caster, so the victim fights the right enemy.

**Charges of weapons** (`osk_inv_weapon_strike_hand`, TESV.exe 0x6ecc90): a weapon holds its WEAP EAMT, and one without an
amount has no charge at all: no bar, no message. It works while the charge is at least the whole part of the cost, so one
that costs nothing always works. The cost is the ENIT's only if its flag 1 says it was set by hand; else it is the sum of
the effects' costs (`osk_ench_cost`).

**Staves** (player and NPCs): a staff casts its ENCH from the staff's charge, never magicka, and never swings.
- Charge holds the WEAP EAMT (StaffFrostbite 0004DEE1: 500). Each cast takes the ENIT cost (16) scaled by
  `osk_ench_charge_drain` (the school's skill and its Fortify).
- A concentration staff pays per second.
- An empty staff fizzles. The school's skill is trained as for a spell.
- NPCs pay nothing for staff casts.
- **Scrolls** (SCRL, cast type 3): `osk_magic_load_scroll`, cast like the spell with a spell's clips, no magicka, no skill. Each cast
  takes one out of the pack; the hand keeps the next, and after the last one has the spell from before the scroll again.
- **Spells and scrolls for both hands** (ETYP BothHands 13F45: the master spells): equipping fills both hands, anything else in one
  hand sends it from both. Either button alone charges it; let go before the charge time and nothing is cast; it costs and does what
  the record says (no dual casting). Clips `ritualspell_*`, the spell leaves 0.567 s into the release. All seen in the original
  (`~/.opensk/original/out/scroll*`). An empty hand beside a spell is a fist held up.
- The staff has its own clips in both views and both hands (`XC_*` in `engine/game/player_body.c`), and its spell leaves from
  its tip. Used up, or without the magicka for a spell, it says so (MAGFail and the game's own message).
- What is cast goes over the dead: only spells made for corpses stop at one.

**Casting art, state by state** (`shared/include/osk/castart.h`, written by osk-castart into magicfx.osk; played by
`engine/app/cast_art.h`): the model a spell holds in the hand has a sequence for each thing the hand does (appear, idle, charge,
ready, cast, go on casting), and one of five behaviour graphs says which follows what.
- Its shapes move by curves and have their material's animation for every state; its particle systems start, stop and change their
  rate with the state (particles.osk `OskPsysClip`, `OskPsysDrive`). Meshes format 8, effects 8.
- A mesh has one clock, so there are three copies of each: left hand, right hand, everybody else.
- Billboards (`engine/world/billboard.h`) turn by the NIF's own mode. Glow cards in the hand face the camera's plane, they no longer
  tilt towards its position.
- The ribbons of healing and of absorbing (NiPSysStripMod) are real strips: two crossed bands along the last points a particle
  went through, by the times it was there (`ribbon`, engine/fx/particles.c). They are never thinned by the fill budget, and
  fade out from 30 to 15 units before the camera, as in the game's shader.
- Reference pictures: `~/.opensk/original/out/hands1`, `hands2`, `ritual1`. On the Vita: `*_hands9`.

**Tests:**
- `test_magic`: `test_staff_and_npc_casts`.
- `tests/ingame_mages.cpp`:
  - a warlock casts at the player from 900 units and keeps its distance;
  - nothing is cast at 0 magicka;
  - it heals 43 → 64 and raises a ward;
  - a bandit is hurt 35 → 10;
  - StaffFrostbite on a bandit: charge 500 → 471, bandit 35 → 30, magicka unchanged.

**Bench route:** `bench/routes_magic/plains_mages.route` uses the console's `placeatme` to put four warlocks
(00045C69) in front of the player on the plains.

## Measurements

HOST = Apple M4 Pro, `-O2`. EMULATOR = Vita3K, muted private config, via scripts/vita3k_run.sh; it shows correctness
and draw counts, never speed. No HARDWARE numbers yet.

### HOST
- `test_magic` bench (Flames held + a Firebolt every 0.8 s against 32 capsules, magic update + fx update):
  0.51–0.59 µs per frame.
- `osk-sim` on real data (`OSK_AUTOCOMBAT=1 OSK_AUTOMAGIC=<scenario> --x 21300 --y -33600 --still --fast --frames 1800`, Riverwood
  wolf).
  - "Active frames" are frames with a cast, a projectile or any magic sprite, including the idle hand glow. The
    `magic` zone covers update, fx and draws.
  - Peak = most magic draws / triangles / estimated blended px² in one frame.

| Scenario | Outcome | Active-frame cost (avg) | Max frame | Peak draws / tris / px² |
|---|---|---|---|---|
| Flames | wolf (22 HP) killed by the stream + burn (3 bursts), 6 sounds | 0.5 µs | 62 µs | 12 / 96 / 29750 |
| Sparks | wolf killed (health + magicka), 6 sounds | 0.4 µs | 30 µs | 13 / 104 / 28367 |
| Firebolt | one bolt: 25 fire damage, 22 health removed (all the wolf had), killed | 0.3 µs | 36 µs | 7 / 56 / 15316 |
| Healing | Healing (left) + Flames (right): wolf killed, 37 health restored over the run while the wolf bit | 0.8 µs | 114 µs | 25 / 200 / 29995 |
| Unrelenting Force (Dah) | wave hit: 10 damage, stagger, knockback; 45 s cooldown counts down | 0.5 µs | 32 µs | 6 / 48 / 24429 |
| Candlelight | orb cast (60 s, 2 magic lights alongside Flames), then Flames kills the wolf | 0.6 µs | 56 µs | 16 / 128 / 29643 |

Runs: `--frames 1800` after the rebase on T-I1 (inventory merged). Cost = the `magic` zone over frames with magic
activity. The largest single magic frame on HOST was 114 µs. Magic adds at most 25 draws and 200 triangles per frame
(the 40-draw fx cap is not reached), and the fill estimate stays under the 30000 px² budget (0 dropped in these runs).

### EMULATOR
Runs: Vita3K through scripts/vita3k_run.sh (muted), first person, `autocombat.txt` "21300 -33600 0 1" plus
`automagic.txt`, Riverwood wolf at about 400 u. The draw counts below come from the on-screen GPU line (whole frame)
and from the `magic:` status line (magic draws only). They are not speed numbers. The PNGs are kept outside git in
`OpenSK-Vita-data/captures/`.

| Scenario | Capture | What it shows | Frame draws (cast vs no cast) | Magic peak draws / tris / px² (log) |
|---|---|---|---|---|
| Flames on a wolf | `m1_vita3k_flames_wolf.png` | stream glows from the right hand to the wolf, which flinches; the wolf dies in the third burst | 415 vs 409 | 12 / 96 / 29706 |
| Firebolt hit | `m1_vita3k_firebolt_hit.png` | impact burst on the wolf as it collapses (25 damage, 22 removed, KILLED) | — | 7 / 56 / 15497 |
| Healing | `m1_vita3k_healing_flames.png` | Healing (left) + Flames (right); the log shows 15 health restored after two bites (92 → 98) | 414–419 | 15 / 120 / 29992 |
| Unrelenting Force | `m1_vita3k_force_stagger.png` | the wave's discs and the wolf knocked back mid-stagger (10 damage, STAGGER +knockback, cooldown 45 s) | 416 vs 410 | 6 / 48 / 24429 |
| Flames, 3rd person | `m1_vita3k_flames_3rd.png` | hand glow before the cast | 443 vs 431 | — |

- The Force shot comes from the build before the rebase onto T-I1. The magic code was the same apart from the capture
  freeze delay for streams and the menu gesture.
- In first person the Healing glow sits on the left hand below the view, so the Healing evidence is the log line, not
  the picture.
- Fire spells used 1–2 magic point lights (`lights ... (max 2)`), within the 3 magic slots of the 4 frame lights.
- Magic sounds resolved on EMULATOR as on HOST (`snd N (-0)`: 0 missing). Audio was muted, so this is from the log.

## Known gaps
- No perks, so perk-gated effects are skipped. No ward / absorb / summon / paralysis / fear / invisibility / cloak
  archetypes yet; they are counted as unsupported.
- No dual casting (Skyrim.esm fMagicDualCastingCostMult 2.8 is not used); both hands cast independently. No
  spell learning beyond the starter set: the MAGC known list is restored, but there are no spell tomes.
- NPCs cast (see "NPC casters and staves") but not bound weapons or light, and they do not look for corpses to
  reanimate. Back-off has no navmesh and no backward-walk clips, so on rough ground a caster is often cornered and stands.
  The optimal range uses Skyrim's Mid value (1,280), because the score that blends Short / Mid / Long is not known.
- The player has no magic resistance from gear.
- The menu does not pause the world.
