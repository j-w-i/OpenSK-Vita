# Riding

How a horse is ridden, and where each number is from. "Seen" means measured in the original game with a scripted run
(walking a known time, reading positions from the console), "record" means Skyrim.esm.

| Part | File |
|---|---|
| the horse that is moved: speed, turning, jumping, stamina, water, saves | `engine/game/mount.c`, `mount.h` |
| which clip horse and rider play: one state machine for both | `engine/game/ride.c` |
| the horse drawn with those clips, its saddle bone | `engine/actor/actor_ride.inc.h` |
| the rider in the saddle, blows and the bow from it | `engine/game/body_ride.inc.h`, `player_body.c` |
| getting on and off, the view, theft, fast travel, falls, being thrown off | `engine/app/app_mount.inc.h` |
| the clips (`horses.osk`) | `tools/oskc/lists/horses.txt`, `horses_fight.txt` |
| tests | `tests/game_mount.c`, scenarios 16 to 18 (`tests/ingame_horses.cpp`) |

## Moving

The horse is a player body of its own (`OskPlayer`) with a horse's radius and step; 47 degrees is as steep
as it climbs, the same as on foot. So walls, doors, stairs and
water are those everybody has. It is longer than wide: `nose_and_tail` keeps its head and hind quarters out of walls.

| | | from |
|---|---|---|
| walk, run, back | 125, 450, 108 units/s | record MOVT Horse_Default |
| sprint, swim | 600, 210 | records Horse_Sprint, Horse_Swim |
| speeding up, slowing down | 800 units/s² | seen |
| turning | 135 degrees/s, at once; it stops as the key is let go | seen (the record's number is twice that) |
| sprint | 7 stamina a second and 2 % of that for each unit of armour weight of the rider | `fSprintStaminaDrainMult`, as for people |
| stamina, health | its NPC_ record at its level | record |
| standing, the jump button | it rears; it jumps on the run only | behaviour graph |
| falls | the horse is hurt by the formula for people who are not the player, the rider is not | record, seen |

The stick is relative to the view. The view stays behind the rider and is dragged along when the horse turns by more than
90 degrees; 450 units back, 300 back and 90 higher with a weapon out (`fOverShoulderHorse...`,
`fOverShoulderRangedMounted...`). There is no first person on a horse in this version of the game; who came in the first
person has it again on foot. The HUD shows no stamina of the horse (seen: not even with none left).

## Fighting

- One-handed and two-handed blows go right or left, to the side the player looks to; the reach is at least
  `fMountedAttackRange` 135. Bows shoot a half circle ahead. No guard, no bash, no power attack, no spells.
- Enemies go for the rider. The horse under him is in nobody's fight (seen: three wolves around it, no harm to it).
- Off his back it is in the fight like anybody: a horse is Cautious (AIDT confidence 1), but
  stronger than a few bandits. `osk_combat_flees` (TESV.exe 0x7d56c0) has the rule for everybody, animals and people: damage x
  health / (1 - armour) of each side is weighed, and who falls below what their confidence bears runs, up to 4096 units. On
  sight only cowards run (and a cautious one in eight). The horse stays where the fight leaves it, as in Skyrim.
- Animals with an aggro radius (wolves, bears) go for anybody who comes near and is no friend, not only for the player:
  `osk_quest_actors_near`.
- When the horse dies the rider goes down with it for 0.7 s, falls, lies a moment and gets up
  (`osk_pcombat_knock_down`).

## Whose horse it is

- A horse belongs to whom a script gave it (`SetActorOwner`, `SetFactionOwner`), else to the owner of its placed reference
  (XOWN: the stables' factions). Nobody's horses are free: wild ones, Shadowmere.
- Getting on somebody else's is horse theft, 100 gold where a person sees it; horses and hens are no witnesses. It counts in
  "Horses Stolen".
- The coat is that of its skin (ARMA MO2S, "alternate textures"): the converter makes a model of its own for each,
  `horse@<hash>.nif`, listed in `actors_variants.txt` (`tools/oskc/alt_textures.h`). Everything worn goes the same way: the
  guards of each hold, mages' robes. What lies on the ground or is seen in the menus (ARMO MO2S) still has the plain textures.
- The names quests give ("Prisoner's Horse", "Frost", "Shadowmere"; ALDN of the alias that holds it) are shown and asked for by
  `osk_quest_display_name`, for people as well as horses.
- Buying is the original's dialogue and quest (68D73); the price is its global `HorseCost`, 1000. When a bought horse dies
  another one is for sale at its stable as soon as nobody sees the dead one (PlayerHorseScript).

## The horse that comes along

The last horse ridden that is the player's own or nobody's (`Game.GetPlayersLastRiddenHorse`; `osk_quest_last_horse`). A
stolen or dead one never is.

| | |
|---|---|
| fast travel in the saddle | the rider arrives in the saddle |
| fast travel on foot | it stands at the place's horse marker (LCTN NAM0), or 128 to the player's right where there is none |
| to another world (Solstheim's kind, a city with walls) | the rider on foot, the horse at the marker, or it stays |
| jail, doors that open by themselves | to the marker |
| any other door | it stays where it was left |
| another horse becomes the last one | it goes home to its stable; so does a stolen one that is left |

`mount_travels` has the first three (TESV.exe 0x745860). Horses walk home by their packages while they can be seen; out of sight
`mount_strays` puts them there.

## Saves

MNTS holds the horse under the player (the layout of 1.0 is kept; fields nobody uses are zero). Which horse comes along, who
owns what and where horses stand are the quest system's (QUST).
