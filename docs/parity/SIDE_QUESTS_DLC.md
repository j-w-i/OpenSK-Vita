# Side quests in the test player: Dawnguard, Hearthfire and Dragonborn

Written by `scripts/side_quests.py` (osk-sim, the whole game code on the computer); `scripts/side_quests.py --dlc --all` plays the whole set again.
Every quest with a journal entry has its row. No stage is ever set and no quest started for the player.

- **yes**: played from its own start to its end, all by himself.
- **helped**: from its own start to its end, but there was something he could not do himself (get a thing under the crosshair, find the way
  on foot), so that one thing was done for him. The reason names it. Not counted as played.
- *set on along his way*: he made no headway for 25 s (caught at a corner, a shut door, a crowd), and was put down further along the path
  he was walking, in the same place and at most 40 m on. No quest is moved by it, but it is not walking either, so it is counted.
- **no**: the stage it came to, and why it stops there.
- **cut**: cannot be had in the original game either; the reason says what in its data shows it.

What a quest wants him to fetch and the shops sell or the fields grow ("bring me 10 fire salts") is put into his pack when he is asked for
it, for he does not trade. From one place to another he goes as by fast travel, whether he has been there or not. What is to be made is really made at the forge, the workbench, the tanning rack or the table.

**27 of 112 are played to the end**, 8 more with a hand, 77 are not; 1 are cut.

## Dawnguard: 5 of 14

| quest | played to the end | stage | reason |
|---|---|---|---|
| DLC1VQ00 | yes | 200 |  |
| DLC1VQ01MiscObjective | yes | 250 |  |
| DLC1VQ01 | helped | 200 | helped in a fight: fight with 0201a5a2 over 300 s, beaten down to 10% health |
| DLC1VQ02 | yes | 200 |  |
| DLC1HunterBaseIntro | yes | 200 |  |
| DLC1VQ03Hunter | yes | 200 |  |
| DLC1VQElder | no | 10 | the run's time was up at stage 10 |
| DLC1VQElderHandler | no | 20 | the run's time was up at stage 20 |
| DLC1VQ04 | no | 30 | stage 30, running: 2400 s without a new stage, at (891 2731 2099) cell 00000000 world 02007202; open objective: 30 "Investigate the moondial" |
| DLC1VQ05 | no |  | did not begin |
| DLC1VQ05SoulGemHandler | no |  | not played yet |
| DLC1VQ06 | no |  | did not begin |
| DLC1VQ07 | no |  | did not begin |
| DLC1VQ08 | no |  | did not begin |

## Dawnguard, the vampires' side: 2 of 3

| quest | played to the end | stage | reason |
|---|---|---|---|
| DLC1VampireBaseIntro | yes | 200 |  |
| DLC1VampireTutorial | yes | 200 |  |
| DLC1VQ03Vampire | no | 67 | stage 67, running: 2400 s without a new stage, at (-1521 381 1088) cell 00000000 world 02002f64; open objective: 38 "Capture the Moth Priest"; 40 "Use your Vampire's Seduction power on the Moth Priest" |

## Dawnguard, the hunters' work: 9 of 9

| quest | played to the end | stage | reason |
|---|---|---|---|
| DLC1HunterBaseStage2 | yes | 200 |  |
| DLC1RH01 | yes | 255 |  |
| DLC1RH02 | yes | 255 |  |
| DLC1RH03 | yes | 255 |  |
| DLC1RH04 | yes | 255 |  |
| DLC1RH05 | yes | 100 |  |
| DLC1RH06 | yes | 255 |  |
| DLC1RH07 | yes | 255 |  |
| DLC1RH08 | yes | 255 |  |

## Dawnguard, the vampires' work: 6 of 10

| quest | played to the end | stage | reason |
|---|---|---|---|
| DLC1Radiant | cut |  | hands out the errands (DLC1RH, DLC1RV) and never ends |
| DLC1RV01 | yes | 255 |  |
| DLC1RV02 | yes | 255 |  |
| DLC1RV03 | helped | 200 | set down behind the door 1897 units on: no way there on foot |
| DLC1RV04 | yes | 100 |  |
| DLC1RV05 | yes | 100 |  |
| DLC1RV06 | no | 10 | stage 10, running: 2400 s without a new stage, at (-723 2200 -16) cell 000165a3 world 0001a26f; open objective: 10 "Mesmerize and turn Lydia into a vampire." |
| DLC1RV07 | no | 10 | stage 10, running: no way on, at (1770 2544 172) cell 0009ccdd world 00016bb4; open objective: 10 "Turn Valindor into a vampire" |
| DLC1RV08 | helped | 255 | set down behind the door 3121 units on: no way there on foot |
| DLC1RV09 | yes | 255 |  |
| DLC1RV10 | yes | 255 |  |

## Dawnguard, beside the story: 4 of 8

| quest | played to the end | stage | reason |
|---|---|---|---|
| DLC01SoulCairnHorseQuest2 | yes | 255 |  |
| DLC1LD_Misc | yes | 255 |  |
| DLC1LD | no | 200 | stage 200, running: 2400 s without a new stage, at (12184 9854 753) cell 02005734 world 0000003c; open objective: 200 "Defeat the Guardians of the Forge" |
| DLC1Surgery | yes | 50 |  |
| DLC1VQDragon | yes | 60 |  |
| DLC1VQDragonMisc | no |  | not played yet |
| DLC1VQFVBooks | helped | 200 | set down behind the door 4008 units on: no way there on foot |
| DLC1VQSaint | helped | 200 | set down behind the door 244 units on: no way there on foot |

## Hearthfire: 1 of 6

| quest | played to the end | stage | reason |
|---|---|---|---|
| BYOHHouseFalkreath | helped | 1120 | the workbench 03003066 (63 away, -2 up) never under the crosshair |
| BYOHHousePale | helped | 1120 | the workbench 0300c3b0 (96 away, -1 up) never under the crosshair |
| BYOHHouseHjaalmarch | helped | 1120 | the workbench 0300a534 (96 away, -9 up) never under the crosshair |
| BYOHHouseBuilding | yes | 150 |  |
| BYOHHouseBanditAttack2 | no |  | not played yet |
| BYOHRelationshipAdoptable | no |  |  |

## Dragonborn: 0 of 7

| quest | played to the end | stage | reason |
|---|---|---|---|
| DLC2MQ01 | no |  | not played yet |
| DLC2MQ02 | no |  | not played yet |
| DLC2MQ03 | no |  | not played yet |
| DLC2MQ03B | no |  | not played yet |
| DLC2MQ04 | no |  | not played yet |
| DLC2MQ05 | no |  | not played yet |
| DLC2MQ06 | no |  | not played yet |

## Raven Rock: 0 of 13

| quest | played to the end | stage | reason |
|---|---|---|---|
| DLC2RR01 | no |  | not played yet |
| DLC2RR02 | no |  | not played yet |
| DLC2RR03Intro | no |  | not played yet |
| DLC2RR03 | no |  | not played yet |
| DLC2RR03Priest | no |  | not played yet |
| DLC2RRFavor01 | no |  | not played yet |
| DLC2RRFavor02 | no |  | not played yet |
| DLC2RRFavor03 | no |  | not played yet |
| DLC2RRFavor04 | no |  | not played yet |
| DLC2RRFavor05 | no |  | not played yet |
| DLC2RRFavor06 | no |  | not played yet |
| DLC2RRFavor07 | no |  | not played yet |
| DLC2TGQuest | no |  | not played yet |

## Tel Mithryn: 0 of 14

| quest | played to the end | stage | reason |
|---|---|---|---|
| DLC2TT1 | no |  | not played yet |
| DLC2TT1b | no |  | not played yet |
| DLC2TT2 | no |  | not played yet |
| DLC2TTF1 | no |  | not played yet |
| DLC2TTF2 | no |  | not played yet |
| DLC2TTR1 | no |  | not played yet |
| DLC2TTR2 | no |  | not played yet |
| DLC2TTR3a | no |  | not played yet |
| DLC2TTR3b | no |  | not played yet |
| DLC2TTR4a | no |  | not played yet |
| DLC2TTR4b | no |  | not played yet |
| DLC2TTR5 | no |  | not played yet |
| DLC2TTR7 | no |  | not played yet |
| DLC2TTR8 | no |  | not played yet |

## Thirsk and the Skaal: 0 of 14

| quest | played to the end | stage | reason |
|---|---|---|---|
| DLC2MHMisc | no |  | not played yet |
| DLC2MH01 | no |  | not played yet |
| DLC2MH02 | no |  | not played yet |
| DLC2ThirskFFElmus | no |  | not played yet |
| DLC2ThirskFFElmusBack | no |  | not played yet |
| DLC2ThirskFFHalbarn | no |  | not played yet |
| DLC2ThirskFFHilund | no |  | not played yet |
| DLC2SV01 | no |  | not played yet |
| DLC2SV02 | no |  | not played yet |
| DLC2SV02Misc | no |  | not played yet |
| DLC2SV02AncarionMerchant | no |  | not played yet |
| DLC2SkaalVillageFreeform1 | no |  | not played yet |
| DLC2SkaalVillageFreeform2 | no |  | not played yet |
| DLC2WB01 | no |  | not played yet |

## Solstheim's dungeons and books: 0 of 14

| quest | played to the end | stage | reason |
|---|---|---|---|
| DLC2BlackBook03Quest | no |  | not played yet |
| DLC2BlackBook04Quest | no |  | not played yet |
| DLC2BlackBook05Quest | no |  | not played yet |
| DLC2BlackBook06Quest | no |  | not played yet |
| DLC2BlackBook07Quest | no |  | not played yet |
| DLC2KagrumezQST | no |  | not played yet |
| DLC2dunHaknirTreasureQSTMisc | no |  | not played yet |
| DLC2dunHaknirTreasureQST | no |  | not played yet |
| DLC2dunFrostmoonQSTMisc | no |  | not played yet |
| DLC2dunKolbjornMiscQST | no |  | not played yet |
| DLC2dunKolbjornQST | no |  | not played yet |
| DLC2EbonyWarriorQuest | no |  | not played yet |
| DLC2WE06 | no |  | not played yet |
| DLC2WE09 | no |  | not played yet |
