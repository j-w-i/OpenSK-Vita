# Values against the original

Every number that decides how play goes: where the engine has it, what Skyrim LE does, and whether they agree. The original
is Skyrim.esm / Update.esm (record or game setting named) and TESV.exe 1.9.32 (`0x..` is the routine). **ok** = the same;
**fixed** = it was wrong, with what it was; **open** = known to differ; **?** = not known.

`scripts/value_reference.py` works out tables of cases from the records, without the engine's code;
`tests/value_tables_test.c` runs the engine on them (`ctest -R test_value_tables`).

## Skills and levels (`engine/game/skills.c`)

| Value | Original | |
|---|---|---|
| Curves of the 18 skills | AVIF AVSK | ok, table `curve` |
| Experience to the next skill level | mult x level^1.95 + offset, `0x75fe10` | ok, table `need` |
| One use | amount x use mult + use offset, then "Modify Skill Use" (stones, rest), `0x760250` | ok, table `uses` |
| Character experience of a skill level | the new level, `0x75fe80`, fXPPerSkillRank 1 | ok |
| Next character level | 75 + 25 x level, `0x7601a0` | ok, tables `level`, `leveled` |
| Level gain | 10 of one attribute, +5 carry weight with stamina, one perk point | ok |
| Racial skills | 15 + RACE DATA | ok, table `race` |
| Lesson, skill book, IncrementSkill | gives what is missing and puts the earlier share back, `0x7605f0` | fixed: progress to the next level was lost |
| Price of a lesson | level x 10 x 1 / 3 / 5 (to 50 / 75 / above) + 50, 5 a level | ok, table `training` |
| Trainer's limit | CLAS DATA | ok |

## What teaches how much

| Use | Original | |
|---|---|---|
| Hit with a weapon | damage of the WEAP record alone, `0x6e6fc0`; no temper, arrow, draw, perk; nothing for no damage or on a follower | fixed: tempering, arrow and draw counted |
| Unarmed | nothing | ok |
| Blow taken, blocked | Block: what guard and armour stopped, before the difficulty | fixed: only the guard's share |
| Blow taken, not blocked | Light or Heavy Armor: the whole blow; a die of six names the piece, chest twice, no shield, bare = nothing | fixed: always the kind most pieces have, also when blocked; table `struck` |
| Bash | Block 5 with a shield, 1 with a weapon | fixed: 5 always |
| Sneaking unseen | 0.625 a second, near an observer; out of a fight only on the move, `0x739db0` | fixed: standing still taught too |
| Hidden again in a fight | 2.5, `0x733140` | fixed: nothing |
| Sneak attack | 30, with a bow 2.5 | ok |
| Lock opened, pick broken | 2 / 3 / 5 / 8 / 13, 0.25 | ok, table `lock_xp` |
| Pickpocketing | worth of all of it ^0.8, at least 1, `0x59ba00` | fixed: no exponent (1000 gold: 1000, really 251); table `pickpocket_xp` |
| Trade | worth of ONE of what changes hands, both ways, `0x843510` | fixed: price of the whole stack |
| Persuade, intimidate, bribe | 75 x Speech (scripts) | ok |
| Forge | 25 + 3 x (worth x count)^0.65, `0x59ba40`; nothing at pot, smelter, rack (FURN WBDT names no skill) | ok, table `make_xp` |
| Tempering | gain x (25 + 8 x worth^0.6) | ok, table `temper_xp` |
| Potion made / failed | its worth / 5 | ok |
| Ingredient eaten | a twentieth of its effects' cost, `0x406070` | fixed: nothing; table `eaten_xp` |
| Item enchanted | 1 (x 900), whatever it is, `0x852d70` | fixed: by the soul, 0.05 to 0.6 |
| Enchantment learnt | cost x 0.0025, `0x853146` | ok |
| Weapon recharged | charge x 0.0002 | ok |
| Spells | per effect: cost x MGEF usage multiplier, `0x4098a0`; effects that work on something (damage, healing, wards ..) by the share they did, others per target or second; scrolls, staffs, powers, shouts nothing | fixed: by the spell's cost only; table `spell_xp` |

## Magic (`engine/magic`)

| Value | Original | |
|---|---|---|
| Cost of a spell | the effects' costs added up unless set by hand, `0x406ef0` | fixed: the stored, often old number (Incinerate 171, really 298; Fireball 86, 133; Detect Life 200, 100); table `spell_cost` |
| Cost of an effect | base x (magnitude x duration / 10)^1.1, `0x59bd10` | fixed: durations under 10 s counted as 10 s |
| Casting time | the slowest effect's, `0x409ab0` | fixed: stored number (Conjure Familiar 0, really 0.5 s); table `spell_time` |
| Ward | fills by its magnitude a second to 1.3 x, waits 0.5 s after a hit, `0x6545a0` | fixed: twice as fast, to 1 x only |

## Perks and enchantments (`engine/game/perk_engine.c`, `engine/app/app_perks.inc.h`)

Every perk's entries are read from PERK and asked at the point where the original asks them, for the player and for everybody
else: perks taken, given by scripts, of the NPC_ record (PRKR) and those an active effect brings (MGEF DATA).

| Value | Original | |
|---|---|---|
| Entries that go by an actor value | PRKE with two numbers: the value's index and a multiplier | fixed: the first number was read as an index of 0, so no "Fortify" entry (PerkSkillBoosts 0xCF788, AlchemySkillBoosts 0xA725C) ever worked; own approximations stood in |
| Perks of other people | PRKR | fixed: ignored. crExtraDamage02 (206 people, one-handed x2, two-handed x1.5), 025 (156), 015 (140), crNerfDamage05 (80, x0.5) .. |
| Perks an effect brings | MGEF DATA perk | fixed: ignored. Berserker Rage (x2 dealt, x0.5 taken), Dragonhide .. |
| Legendary skill, another character loaded | its perks are gone | fixed: they stayed |
| Conditions of abilities | SPEL effect conditions | fixed: Wind Walker always on, and twice; others counted without asking |
| Magic Resistance perks | +10 / 20 / 30 | fixed: counted two or three times (rank 3: 90) |
| Recovery rank 2 | +50 % magicka regeneration | fixed: +125 % |
| Reflect Blows | 10 % chance | fixed: always |

## Blows (`engine/combat/combat.c`, `engine/game/combat_perks.c`)

| Value | Original | |
|---|---|---|
| Damage of weapon, skill, perk, enchantment, potion, armour | entries on (WEAP + arrow) x skill factor; armour 0.12 % a point, 3 % a piece, at most 80 % | ok after the entries, tables `blow`, `blocked` |
| Critical chance and damage | entries; WEAP CRDT | fixed for people and for bows (own damage used); tables `crit_chance`, `crit_damage` |
| Fists | RACE unarmed + UnarmedDamage (value 35) + Fists of Steel by record | fixed: a list of races; other people's value 35 (dragons, spiders, vampires) and 39 (chaurus) ignored |
| Fortify One-handed | the entry names swords, war axes and maces, not daggers | fixed: raised daggers too |
| Arrow speed | PROJ x (0.2 .. 1 by draw) x (1 .. 0.7 by the bow's speed 0.5 .. 1), `0x59a230`, `0x78be90` | fixed: bow ignored, people's arrows all alike |
| Arrow fall | PROJ gravity at full draw, towards 1.75 when weak, `0x59a280` | fixed |

## Locks, trade, crafting

| Value | Original | |
|---|---|---|
| Width of the lock's sweet spot | settings by lock and skill, `0x870560`, entries | fixed: Fortify Lockpicking and Locksmith; table `lock_width` |
| Pickpocketing chance | settings, entries, at most 90 | fixed: potions and gloves; table `pickpocket` |
| Prices | fBarterMin / Max by Speech, entries | ok, Fortify Barter fixed; tables `buy`, `sell` |
| Tempering | the gain is over `fHealthDataValue1`, whatever quality it has now (`0x856490`); entries | fixed in 1.6: what was improved once with a perk could not be improved again (#297); table `temper` |
| Enchanting | entries; Fortify Enchanting raises the skill itself (value 23) | fixed: was a percentage; table `enchant` |
| Potions | entries | fixed: Fortify Alchemy; table `brew` |
| Mara's blessing | Restoration 10 % cheaper | fixed: 10 % stronger |
| Charge a staff uses | | ?: whether Fortify Destruction lowers it |

## Detection and sneaking (`engine/game/stealth.c`, `engine/app/app_detect.inc.h`)

Before: one score for everybody, 0 to 100, from a formula of our own (light x stillness x skill in percent, smoothed over
time and passed on between friends), 50 = seen; the HUD eye was that score.

| Value | Original | |
|---|---|---|
| Score of a watcher | -15 + noise + light + half of (watcher's skill - sneaker's), by (1 - distance / range)^2; over 0 = noticed, `0x598970` | fixed; table `detect` |
| Range | 2500 indoors, 5250 outside, x 3 with one that flies, `0x598910` | fixed: people attacked from 1024 at most |
| Who hides | skill counts only crouched; the player's as 0.4 x skill + 10, perks and Fortify Sneak on top | fixed; table `detect` |
| Light | all lamps that reach the player, sky, sun if nothing shades it, `0x720b80`; twice a second; night eye x 3 | fixed: the 4 nearest lamps of the picture, else 0.15 |
| Noise | steps: 12 + half the weight worn, x 2 on the run, a third through a wall; blows and spells 10 to 200 by WEAP VNAM / MGEF, heard for 1.2 s | fixed: blows and spells made none; table `weapon_noise` |
| Muffle | 1 less what the effects give, never below 0 | fixed: 20 and 35 (Guild, Nightingale boots) counted as percent; table `muffle` |
| Sight | 190 degrees; from 60 degrees off, a line reaches less far (to half outside, 3/4 indoors) | fixed |
| How often somebody looks | every 1 to 2 s, each for themselves | fixed: every frame, all together |
| An enemy who notices | takes score x 3 a second from 100 "stealth points"; none left = found; at once past 70 (upright 25); back after 10 s, 5 a second or more, `0x7b4330` | fixed: none |
| HUD eye | 100 - the points in a fight, open or shut otherwise; the text changes only when it is fully open or shut, `0x739db0`, `0x85f530` | fixed |
| Sneak attack | on whoever does not know of the player | fixed: whenever the one shared score was under 0.4, in dim rooms always |
| Witness of a crime | whoever knows of the player and sees them | fixed: nobody indoors while crouched |
| Blow taken from hiding | the points fall to 50 or less, 15 s until they come back, `0x7b7f50` | fixed: the one struck knew at once |
| Arrow striking near somebody, or a script's CreateDetectionEvent | heard like a step of that loudness (normal 50), seen by who looks that way; they go and look for 30 s, `0x5985d0` | fixed: nobody cared |
| Dragons | as all others, x 3 the range on the wing | fixed: they knew of the player from 6000 |
| People noticing each other | the same score | fixed: anybody within 1,400 in plain view; now up to 2,900 (the original up to 5,250), without shade, what they wear and crouching |

## People (`engine/quest/quest_level.c`, `engine/app/app.c` cb_register)

| Value | Original | |
|---|---|---|
| Level against the player's | NPC_ ACBS thousandths, cut to a whole number, within its limits | ok |
| Health, magicka, stamina | RACE start + class weights, handed out in whole points, the rest to the heaviest, `0x561cf0`; + 5 health a level; + NPC_ offset | fixed: fractions; table `person` (all 1,316 people of a fixed level come out as their stored numbers) |
| Skills | 15 + RACE + class weights by level, + NPC_ offsets | fixed: offsets left out; table `person` |
| Regeneration | RACE DATA, abilities | ok |
| Damage and armour | what they wear, their skill, their perks | ok since the perks count |
| Speed | NPC_ speed multiplier and SpeedMult (value 30) | fixed: ignored (hares, wispmothers ..) |

## Movement, falling, water (`engine/game/settings.c`, `player.c`)

| Value | Original | |
|---|---|---|
| Speed | the MOVT of what the player does; the behaviour graph says which | fixed: swimming 160, really 370; behind a raised blade or shield about 203, 81; striking with one hand 259, 288, with two 259, 180; bow drawn about 36, 135; table `move` |
| SpeedMult | everybody's, `0x6a72c0` | fixed: frost slowed nobody; drinks and abilities ignored |
| Weight worn | 0.3 (weapon out) or 0.15 of the speed at 115, `0x59afb0`; arrows do not count, `0x476160` | fixed: Conditioning and the Steed Stone took the weapon's weight away too |
| Whirlwind Sprint | 1000 / 1500 / 2000 units in 17/30 s, the root motion of its clips | fixed: about 720 / 1200 / 1800 |
| Sprinting | 7 x (1 + 0.02 x weight worn) stamina a second | ok |
| Fall damage | ((height - 600) x 0.1)^1.45; others 450, ^1.65 | ok |
| Breath | 20 s, then 8 % of health a second | ok |
| Swimming | in water deeper than 0.7 of the height one swims and floats at that depth (measured); under water one stays where one is; weapons are put away | fixed: 96 units, and only where a cell has water of its own |
| Who swims | RACE DATA 0x40: people, dogs, bears, cows, deer, elk, sabre cats, falmer, horkers, werewolves; the rest walks on the bottom | fixed: people only, with walking feet |
| Fists' ready stance | | ?: taken as the unarmed walk |
| Acceleration, slopes, steps, the player's box | Havok's character controller, no record | ? |

## Dragons and things that break

| Value | Original | |
|---|---|---|
| Breath | the dragon's own shout: fire 20 / 30 / 40 / 60 / 100, frost 20 / 30 / 50 / 60 / 100 a second and as much stamina, by its kind; frost slows all but the player | fixed: fire, 12 a second, whatever dragon |
| Fire balls, ice storms, Unrelenting Force | dragons know them: 25 / 40 / 55 / 75 / 200 points within 15 feet; which one next is ours (any that reaches, not the last again) | fixed: never used |
| Breath on others | hurts them | fixed: the player only |
| Area of a spell | feet x 22 (fMagicUnitsPerFoot) | fixed: x 24 |
| Damage to webs, barricades, urns | the whole blow, `0x6e6440`; an arrow's or spell's own, `0x7a3adb` | fixed: 20 by whatever |

## Law and time

| Value | Original | |
|---|---|---|
| Bounties, share of a crime witnessed | settings | ok |
| Days in jail | bounty / 100, whole, 1 to 7 | fixed: rounded up (150: 2 days, really 1) |
| Skills lost in jail | one a day at most | ok |
| Intimidating | Speech and level, even = it works | fixed: even failed |
| Bribe | settings, level | ok |
| Places filled again | after more than 10 days, cleared 30 | fixed: at that very hour |
| Merchants' goods and gold | 2 days | ok |

## Not in the original's data here

Vampire Lord and werewolf perks (`engine/game/blessings.c`) belong to Dawnguard, which the reference game folder does not
have: ? for all their numbers.
