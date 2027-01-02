# Player body, melee combat and HUD (Agent G1)

The player is a character who can fight. This page covers the player body, actor values, melee combat and the HUD. It also covers the NPC
reactions: stagger, death and attack-back for hostile actors.

| Module | Files | Depends on |
|---|---|---|
| `engine/combat` | `combat.h/.c` | core only (pure C11, no allocation) |
| `engine/hud` | `hud.h/.c` | core only (builds rect + text lists; the app draws them) |
| `engine/game` | `player_body.*`, `player_combat.*`, `rec_lookup.*` | anim, combat, asset |
| `engine/app` | `app.c` "G1" section, `vita/main_vita.c` HUD draw + controls | all of the above |

## Data

`scripts/build_player_data.sh` builds two paks into the data root. It uses temp + rename and never touches other paks.

- **`player_anims.osk`** holds the 1st-person skeleton (`_1stperson/skeletonfirst.hkx`, 99 bones, `Camera1st [Cam1]`)
  and 19 clips from `tools/oskc/lists/player_anims_1st.txt`. These cover idle, walk/run, attacks, block, equip, stagger,
  jump and sprint.
- **`player_skin.osk`** holds the skinned body meshes from `tools/oskc/lists/player_meshes.txt`. These are the 1st-person arms
  (light cuirass and gauntlets) and the iron cuirass, gauntlets, boots and helmet for 3rd person. All of their textures are already
  in `textures.osk`.
- 3rd-person clips come from `anims.osk`: `mt_idle`, `mt_walkforward`, `mt_runforward`, `mt_sprintforwardsword`,
  `mt_jump*`, `1hm_attack*`, `1hm_block*`, `1hm_staggerbacksmall`, `1hm_equip/unequip` and `deathanimationa`. The weapon and
  shield meshes (`longsword.nif`, `iron shield.nif`) and the head (`facegen 0001bcd8.nif`) come from `actors_static.osk`.
- Records are read from `records.osk` and `actor_records.osk`:
  - GMST (30 values, matched by name hash).
  - WEAP Iron Sword `00012EB7` (damage 7, weight 9, reach 1).
  - ARMO iron armour `12E49`, `12E46`, `12E4B` and `12E4D`, plus the iron shield `12EB6` (AR 80 over 5 pieces).
  - RACE NordRace `13746` (skill boosts and regen rates).
  - For NPCs: stats at their level (`osk_quest_actor_stats`), ATTA weapon, shield and ammunition, aggression and essential flag.

## Formulas

All GMST values below were read from Skyrim.esm (LE). Settings that the esm does not store are marked
**[ENGINE]**: they use the engine default from UESP. **[ASSUMED]** marks rules that UESP does not confirm.

| What | Formula | Values | Source |
|---|---|---|---|
| Weapon damage | `base * lerp(fDamagePCSkillMin, fDamagePCSkillMax, skill/100) * (1 + power * fPowerAttackDefaultBonus)` | SkillMin 1.0 [ENGINE], SkillMax 1.5, PowerBonus 1 | UESP *Skyrim:Weapons*, "(1 + skill/200)"; power attacks ×2 |
| Armour | `reduction = min(fMaxArmorRating, AR * fArmorScalingFactor + pieces * fArmorBaseFactor * 100) %` | 0.12, 80, 0.03 | UESP *Skyrim:Armor* (0.12 × AR + 3 % per piece, 80 % cap) |
| Fall damage | `((h - fJumpFallHeightMin) * fJumpFallHeightMult) ^ fJumpFallHeightExponent` | player 600, 0.1, 1.45; NPC 450, 0.1, 1.65 | UESP *Skyrim:Damage* (falling) |
| Regen | `rate% * base per second`; in combat × `fCombat<AV>RegenRateMult` | rates 0.7 / 3 / 5 %/s; combat mult 0 / 0.33 / 0.35 | UESP *Skyrim:Attributes*, *Skyrim:Health/Magicka/Stamina*; race DATA regen |
| Regen delay | `fDamaged<AV>RegenDelay` after damage; `fStaminaRegenDelayMax` after stamina is emptied | 0.5 s; 5 s [ENGINE] | UESP *Skyrim:Stamina* |
| Sprint drain | `fSprintStaminaDrainMult * (fSprintStaminaWeightBase + fSprintStaminaWeightMult * equip_weight)` per second | 7, 1, 0.02 | Skyrim.esm GMST names; UESP *Skyrim:Stamina* |
| Power attack cost | `fStaminaAttackWeaponBase + weapon_weight * fStaminaAttackWeaponMult` | 20, 1 (Iron Sword: 29) | Skyrim.esm GMSTs |
| Block | shield: `min(fBlockMax, 0.3 + 0.4 * skill/100)`; weapon: `min(fBlockMax, fBlockWeaponBase + fBlockWeaponScaling * skill/100) * fBlockAmountWeaponMult`; power hits × `fBlockPowerAttackMult` | 0.7, 0.3, 0.2, 1, 0.66 | **[ASSUMED]** shape over the real GMSTs (UESP *fBlockMax* does not give the formula) |
| Block stamina | `fStaminaBlockBase + blocked * fStaminaBlockDmgMult` | 0, 0.25 | Skyrim.esm GMSTs |
| Melee reach | `weapon reach * fCombatDistance` | 141 | Skyrim.esm GMST |
| Stagger | power attack not blocked, or a hit removing ≥ 25 % of base health | | **[ASSUMED]** |

Damage is applied in this order: block first, then armour. Examples, all covered by the host tests:

- The Iron Sword with One-handed 20 (Nord) deals 7.7 per light attack and 15.4 per power attack.
- The player's iron set reduces incoming damage by 24.6 %.
- A wolf bite of 5.4 raw becomes 4.1 taken.

## Hit detection

- **Player swings.** Each attack has a hit window around the clip's `HitFrame` event: [hit − 0.1 s, hit + 0.12 s]. If the clip
  has no event, the hit is at 40 % of the clip. While the window is open, the blade segment (from hilt to tip of the
  attached weapon mesh, radius 8 units) is swept against the actor capsules with 4 sub-steps per frame, using Ericson's segment–segment distance. When the
  window closes without a hit, a swing-arc fallback runs: reach, ±50°, widened by asin(r/d), within a ±96 unit z band. Each
  target can be hit once per swing.
- **Actor capsules.** These are built every frame from the actor's posed bones. The height is the highest bone and the radius is the bone spread,
  clamped to 18–70 units.
- **NPC attacks.** engine/actor plays the attack clip and calls the attack callback at 45 % of the clip. The app checks range,
  then calls `osk_pcombat_take_hit`, which blocks only if the player faces the attacker within ±60°.

## NPC reactions (engine/actor additions)

These are additive hooks in `actor.h`, reported as an interface change:

- `osk_actors_command(ref, OSK_ACTOR_CMD_STAGGER | _DIE | _ATTACK)` plays the clip. After death the body stays on the ground (the
  death clip holds its last frame). Killed refs stay dead when their cell reloads.
- `osk_actors_set_combat_target(ref, pos, reach)` makes the actor chase the target: turn, run, ground and ray checks, and attack within
  reach with a 1.2–2.5 s cooldown. `NULL` returns the actor to its packages.
- `osk_actors_set_attack_callback(fn, user)` sets the function called on the hit frame of an NPC attack clip.
- `osk_actors_revive_all()` brings dead actors back, for when save/load arrives.
- `OskActorInfo` gains `combat` and `dead`.
- Clip tables are provided for the human male and female, wolf and dog skeletons.

Hostile actors chase the player within 1024 units, or 3000 once in combat. Who is hostile follows the game's records
(INTERFACES.md "Who attacks the player"). An actor that only minds who comes near (giants, horkers, mudcrabs) waits until
the player is inside its aggro radius. Actors that are struck become hostile.

## Controls (Vita)

| Button | Action |
|---|---|
| left stick / right stick | move / look |
| R | attack: a light one as it is pressed (alternating right and left); held on for 0.3 s a power attack takes over from it (costs stamina) |
| L | block (weapon drawn) |
| SQUARE | draw / sheathe |
| TRIANGLE | jump |
| CIRCLE (hold) | sprint (drains stamina; masked below 1 stamina); also leaves dialogue |
| CROSS | activate: open a door or talk |
| D-pad down / left / up | sneak / toggle 1st and 3rd person / Favorites |
| D-pad left held + right stick up / down | 3rd person: camera nearer / farther |
| SELECT (tap) | four-way tween menu; SELECT+L toggles free camera |
| START | U1 pause menu; SELECT+START debug text, L+START quick save, R+START quick load |

`app.c combat_init` changes `btn_sprint` to CIRCLE and `btn_view` to d-pad LEFT (and R3). The other buttons use the
`OskGameSettings` defaults (`btn_attack`, `btn_block` and `btn_ready` are new). `route.c` mirrors the sprint button. While a Q2
conversation is active, player input is masked and the HUD is hidden. While U1's pause menu is open, the game HUD is not drawn and
combat gets dt 0. `autocombat.txt` also skips the title screen.

## HUD

`osk_hud_build` returns screen-space rects and texts for a 960×544 screen. `main_vita.c` draws them with the new
`osk_gfx_rect()`, which uses the text atlas's solid cell in the same batch as debug text, so it adds no program and no draw call. It contains:

- A compass of 480 px showing ±90°, with direction letters, a gold N, ticks every 15° and enemy markers.
- Magicka, health and stamina bars (Skyrim layout). Each bar fades out 3 s after it is full and always shows in combat.
- An enemy bar for the last target hit.
- A crosshair in 1st person.
- The activation prompt (`~ Open door`, where `~` is the CROSS glyph).
- The active quest objective (`osk_quest_active_objective`).
- "YOU DIED".

Quest markers are not shown, because engine/quest has no objective target position yet. A request is open for this.

## Capture / autoplay mode

If `<data_root>autocombat.txt` exists (or `OSK_AUTOCOMBAT=1` on host), the player fights without input:

1. Draw the weapon.
2. Walk to the nearest live actor.
3. Attack every 1.1 s; every 3rd attack is a power attack.
4. Switch to 3rd person after 20 s.

The file may hold `X Y [heading° [view]]` to spawn there (view 3 = 3rd person throughout). For example, `21300 -33600` puts the player next to the wolf `0009F361` north of
Riverwood. In capture mode, `main_vita.c` skips benchmark routes and the Q2 dialogue demo, and shows only the first line of the debug
text.

## Measurements

HOST, Apple M4 Pro, osk-sim, real data. The run used autocombat spawned at the wolf for 1800 frames, measured after 60 warm-up frames.
These are pre-rebase numbers. After the rebase, a 1200-frame 3rd-person run measured avg 0.0088 ms and p99 0.021 ms.

| | avg | median | p95 | p99 | max |
|---|---|---|---|---|---|
| `combat` zone (pcombat + combatants + capsules + body pose + blade sweep + HUD build) | 0.0125 ms | 0.010 ms | 0.018 ms | 0.047 ms | 0.327 ms |

Other HOST numbers:

- `test_combat` micro-benchmark: one blade sweep (6 sub-steps × 32 capsules) takes 1.0 µs; 32 hit resolutions take 0.07 µs.
- Player body update (both rigs: sample, blend, matrices): 1–6 µs per frame.
- Body data: 3rd person has 5 meshes and 19/19 clips; 1st person has 2 meshes and 17/19 clips; the weapon and shield add 825 KB.

There are no EMULATOR timing numbers. Vita3K results show correctness only.

## EMULATOR correctness (Vita3K, `scripts/vita3k_run.sh`, 2026-12-08)

The captures are kept in the data folder (`captures/g1_combat_{1,2}`) and are never committed.

- **Run 1** (`autocombat.txt` = `21300 -33600`, 1st person, then 3rd person at 20 s):
  - The body loads with 19/19 and 17/19 clips; the weapon and shield load.
  - The wolf `0009F361` chases and bites: 5.4 raw, 4.1 taken.
  - The player kills it with two light attacks (7.7 each) and a power attack (15.4).
  - In the captures, the iron sword is in view, the dead wolf lies on its back, and the compass reads W/NW/N/NE.
  - The bars fade out about 3 s after they are full.
- **Run 2** (`21300 -33600 0 3`, 3rd person) captured the fight in 3rd person:
  - sword and shield, a swing in progress, the WOLF enemy bar dropping and a red enemy marker on the compass;
  - after the kill, the empty enemy bar, the corpse on the ground, health at 96 and stamina regenerating.
- **Run 3** used the same file after rebasing onto main 1b24d11 (U1 menus/save, F5 navigation, E4). It produced the same fight log
  (two light attacks, a bite of 5.4 raw / 4.1 taken, a power-attack kill). The title screen was skipped, and the 3rd-person
  capture shows the player with sword and shield facing the wolf.
- All three runs end with `status=timeout` and runner exit 1. The cause is the `EXC_BAD_ACCESS` / "write protected region"
  lines that Vita3K prints at startup; they also appear in the earlier runs from main (slice1, slice10, slice11, slice13). The app logged until the run
  was stopped.

## Known gaps

- There is no quest-marker position API. Requested: `osk_quest_objective_target_pos`.
- (Fixed by T-A1-ACT) NPC armour now comes from the outfit via `osk_actors_armor`; it was previously 0.
- The block formula and the stagger rule are assumptions (see above).
- (Fixed by T-A1-ACT) Creatures with no death clip in their set now collapse onto their side; they used to stand idle.
- (Fixed by T-A1-ACT) Combat is saved: the `CMBT` chunk holds player stats, drawn state, counters and combatants; `ACTR`
  holds dead refs and positions (docs/save/SAVE_FORMAT.md).
- Player death respawns the player after 6 s at the same place. This is a placeholder until U1's save/load exists.
- The 1st-person stagger clip moves the arms and camera bone, but the view camera does not follow it.
- (Fixed by T-A1-ACT) The white helmet/head was the FaceGen head and every NPC, whose textures were never packed. The
  textures are now in actors_npc_tex.osk (docs/actors/README.md).
- `test_actor_data` (F3) failed once and then passed in 5 of 5 reruns. It reads the live shared data folder while other agents
  republish paks.
- No perks or weapon enchantments; crossbows cannot be held. Staves cast their enchantment from the staff's charge
  (docs/magic/README.md, "NPC casters and staves").

## Bows, two-handed weapons, fists (2026-12-11)

**Stances** (`engine/game/player_body.[ch]`, `OskBodyStance`): one-handed, fists, greatsword, battleaxe/warhammer, bow. Each
has its own clips for both rigs; the ones in use are read when the weapon changes (`rig_stance`). First-person clips come
from `player_moves.osk`, third-person ones from `anims.osk`. Attacks and drawing run at the weapon's speed (two-handed ones
times fWeaponTwoHandedAnimationSpeedMult, 1.5). On the spot an attack moves the whole body; on the move only what is
above the spine, which keeps the way it points (`spine_keep`: an archer's hips are turned aside). In first person the
action has the whole rig, or the arms and the eyes would part.

**Drawing** (`player_combat.c`): the attack button held draws the string in fBowDrawTime (1.67 s), let go looses, not
before fArrowBowMinTime (0.8 s). Damage = (bow + arrow) x how far it was drawn (at least fArrowMinPower, 0.35); speed =
3,600 x the same, at least 0.7 (fArrowMinBowVelocity). No arrows chosen:
the best there are (sNoArrows when there are none). SQUARE lets the string down and keeps the arrow. These settings were
read from the game's own table.

**The bow bends** (`engine/game/bow_rig.[ch]`): `bows.osk` holds every bow skinned to its own little skeleton, and that
skeleton's clips; draw, hold and release run beside the archer's own. It is held in the left hand, the arrow hangs on the
right one from arrowAttach to arrowRelease. The quiver has "Arrow:0", "Arrow1".. as shapes of their own (`osk-mesh --quivers`,
in `arrows.osk`): arrow k is drawn while more than k are left, without the one on the string (TESV.exe 0x6e3330).

Bound weapons are seen by data other weapons do not have. The bound bow's surfaces rest at alpha 0 and only its "mLoop" sequence
shows them, so `osk-skin --bows` writes material animation tracks. The models of the bound sword and battleaxe are one triangle:
what one sees is the art object of their enchantment (MGEF enchant art, `osk_magic_ench_art`), drawn on the weapon in the hand
without its billboards, the flashes of a blow.

**Eagle Eye**: the block button while the string is held. The view narrows by 30 degrees (the clip Bow_Zoom moves the
"Camera Control" bone), eased, for ten stamina a second (fBowZoomStaminaDrainMult through the perks), and ends when stamina is
used up. Steady Hand slows time meanwhile. **Bash**: the block button with the string at rest.

**Arrows** (`engine/app/arrows.[ch]`): flown one by one from the archer's own body (what stands nearer than the arrow's
point is hit too), swept against bodies and the world. Those that stand in walls and the ground stay until 32 others were shot
or the place changes, and can be taken back with CROSS; of those in bodies a third can be looted (iArrowInventoryChance).
They stay where they were shot (they do not follow through doors). The player's go for whoever the crosshair is within
fAutoAimMaxDegrees of (1 or 2 degrees, 1,800 units), else behind the crosshair and a little up (f1PArrowTiltUpAngle). Other
archers' arrows are real too: up to 4 degrees off (fBowNPCSpreadAngle), and hurt only whom they were meant for.

**Sneak attacks**: 3x one-handed, 2x everything else (fCombatSneak*Mult).

Test aid: `autocombat.txt` = `X Y heading view weapon`; view 2 stands and strikes (or shoots), weapon is a WEAP form.

**What the hands get back** (`engine/inventory/hands.c`, TESV.exe 0x6efc20, 0x6efeb0): a bow, a two-handed weapon, a master spell or a
brawl's bare fists remember what each hand had (weapon, shield, torch, spell). Something for one hand after that brings the other
hand's thing back; putting the two-handed thing away, losing it or a bound one running out brings back both. It is in the save.

**The other hand**: with a staff, spell or nothing in the right hand, a blade in the left one strikes with the left arm
(DW1HM1HM_AttackRight, the left hand's swing). A blade (or fist) in the right hand swings left and right in turn whatever
the left one holds: a spell, a staff, a shield, a torch. Only when the blow begins while the left hand is casting
(`bWantCastLeft` in 1hm_behavior) is it MLh_1HM_AttackForward, straight down.

## Sounds of fights and feet

`engine/app/strike_sounds.*` over `combatsnd.osk` (`osk-combatsnd`, format `shared/include/osk/combatsnd.h`, 70 KB in
memory). Skyrim's own chain: the thing that strikes has an impact data set, the thing struck has a material, and the pair
gives the sound. Without the pak all is silent.

- **Swings:** the weapon's attack-fail sound (WEAP TNAM) at the clip's `weaponSwing`; drawing and putting away NAM9 / NAM8.
- **Blows:** the weapon's set (INAM), or the race's own (RACE NAM5: teeth, claws), on the race's material (NAM4); on the
  shield's or the weapon's block material (BAMT) when the player stops it; arrows on bodies and on what they strike.
- **Clips:** every `SoundPlay.<SNDR>` in a clip an actor plays (attacks, bowstrings, eating, wing beats), within 2048
  units. A melee blow now lands at the clip's own `HitFrame`.
- **Feet:** the footstep set of the race's skin (boots on: the light armour set), by gait and by the ground: the collision's
  Havok material, or on land the MNAM of the texture that shows most there. The player's own steps use the same ground
  (they were always earth before). NPC steps within 1200 units.
- **Trace (host):** `OSK_SOUND_TRACE=1`.
