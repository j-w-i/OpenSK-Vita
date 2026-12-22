# Side quests, played by the test player

Every quest of Skyrim.esm with objectives outside the main quest, the guilds, the civil war and the Daedric quests: 199.
**Run so far: 22. 14 played through without a forced stage, 5 with one, 3 did not start.** The others are marked "not played": nothing is known about them.

- List: `scripts/quest_list.py Skyrim.esm`. Runs: `scripts/quest_batch.py --out DIR QUEST...`, from a save made after Dragon
  Rising (2026-12-22, osk-sim on the Mac). A forced stage is a failure; whether of the game or of the test player is in the
  last column. Nothing here was checked on a Vita.
- "Starts by itself": the game started it, or the player got it by talking or going there.

| Quest | Starts by itself | Completes | Forced stages | Cause or remark |
|---|---|---|---|---|
| BardsCollegeDrum |  | not played |  |  |
| BardsCollegeFlute |  | not played |  |  |
| BardsCollegeLute |  | not played |  |  |
| BardsCollegePoeticEdda |  | not played |  |  |
| BQ01 |  | not played |  |  |
| BQ02 |  | not played |  |  |
| BQ03 |  | not played |  |  |
| BQ04 |  | not played |  |  |
| DarkwaterCrossingDerkeethusRescueQuest |  | not played |  |  |
| DialogueCidhnaMine |  | not played |  |  |
| DialogueFollower |  | not played |  |  |
| DialogueSolitudeGuardIntro |  | not played |  |  |
| DialogueTutorial | yes | forced | 0>15 15>20 20>40 40>200 | no script or objective leads anywhere from this save; not looked into |
| dunAngarvundeQST |  | not played |  |  |
| dunAnsilvundQST |  | not played |  |  |
| dunBleakFallsBarrowQST |  | not played |  |  |
| dunBlindCliffQST |  | not played |  |  |
| dunDarklightQST |  | not played |  |  |
| dunForelhostQST |  | not played |  |  |
| dunFrostflowAbyssQST | yes | forced | 20>21 21>22 22>90 | 0 forced in the run before; the test player tries to talk to a body |
| dunFrostmereCryptQST |  | not played |  |  |
| dunFrostmereToggleQST |  | not played |  |  |
| dunGauldursonQST |  | not played |  |  |
| dunHighGateRuinsQST | yes | yes | 0 |  |
| dunHillgrundsTombQST |  | not played |  |  |
| dunHunterQST |  | not played |  |  |
| dunMistwatchQST |  | not played |  |  |
| dunMossMotherQST |  | not played |  |  |
| dunNchuandZelQst |  | not played |  |  |
| dunNilheimQST |  | not played |  |  |
| dunRagnvaldQST |  | not played |  |  |
| dunRebelsCairnQST | yes | yes | 0 | forced 22>30 in an earlier run (the test player went in and out of the entrance) |
| dunShipwreck04QST | yes | forced | 0>10 10>20 20>30 30>40 40>50 50>100 | no script in the game data has this quest as a property, so probably nothing can move it |
| dunSleepingTreeCampQST | yes | yes, its objectives are done | 0 |  |
| dunSouthfringeQST |  | not played |  |  |
| dunTrevasWatchQST |  | not played |  |  |
| dunValthumeQST | yes | yes | 0 |  |
| dunVolunruudQST |  | not played |  |  |
| dunYngolBarrowQST |  | not played |  |  |
| Favor001 |  | not played |  |  |
| Favor013 |  | not played |  |  |
| Favor018 |  | not played |  |  |
| Favor019 | yes | yes | 0 | fixed: a container did not tell the quest what was put into it |
| Favor104 |  | not played |  |  |
| Favor109 |  | not played |  |  |
| Favor110 |  | not played |  |  |
| Favor151 |  | not played |  |  |
| Favor153 |  | not played |  |  |
| Favor154 |  | not played |  |  |
| Favor157 |  | not played |  |  |
| Favor158 |  | not played |  |  |
| Favor204 |  | not played |  |  |
| Favor205 |  | not played |  |  |
| Favor250 |  | not played |  |  |
| Favor252 |  | not played |  |  |
| Favor253 |  | not played |  |  |
| Favor254 |  | not played |  |  |
| Favor255 |  | not played |  |  |
| Favor256 |  | not played |  |  |
| Favor257 |  | not played |  |  |
| Favor258 |  | not played |  |  |
| FavorJarlsMakeFriends |  | not played |  |  |
| FavorOrcsIntro |  | not played |  |  |
| FreeformCaravansA |  | not played |  |  |
| FreeformCidhnaMineA |  | not played |  |  |
| FreeformDragonBridge01 |  | not played |  |  |
| FreeformDushnikhYalA |  | not played |  |  |
| FreeformFalkreathQuest01 |  | not played |  |  |
| FreeformFalkreathQuest03 |  | not played |  |  |
| FreeformFalkreathQuest03B |  | not played |  |  |
| FreeformHeartwoodMill |  | not played |  |  |
| FreeformHighHrothgarA |  | not played |  |  |
| FreeformIvarstead01 |  | not played |  |  |
| FreeformIvarstead02 |  | not played |  |  |
| FreeformIvarstead03 |  | not played |  |  |
| FreeformIvarstead04 |  | not played |  |  |
| FreeformKarthwastenA |  | not played |  |  |
| FreeformKolskeggrA |  | not played |  |  |
| FreeformKynesgroveA |  | not played |  |  |
| FreeformMarkarthD | yes | yes | 0 |  |
| FreeformMarkarthE |  | not played |  |  |
| FreeformMarkarthJ |  | not played |  |  |
| FreeformMarkarthL |  | not played |  |  |
| FreeformMarkarthM |  | not played |  |  |
| FreeformMarkarthN |  | not played |  |  |
| FreeformMarkarthO |  | not played |  |  |
| FreeformMerryfairFarm | yes | yes | 0 |  |
| FreeformMorthalB |  | not played |  |  |
| FreeformOldHroldanB |  | not played |  |  |
| FreeformRiften01 |  | not played |  |  |
| FreeformRiften02 |  | not played |  |  |
| FreeformRiften03 |  | not played |  |  |
| FreeformRiften04 |  | not played |  |  |
| FreeformRiften05 |  | not played |  |  |
| FreeformRiften06 |  | not played |  |  |
| FreeformRiften07 | yes | yes | 0 | fixed: Marise left her stall. The missing item is handed to the test player |
| FreeformRiften08 | yes | forced | 10>20 | a line of Brand-Shei's waits for his other talk; run before the test player asked for it, not repeated |
| FreeformRiften09 |  | not played |  |  |
| FreeformRiften10 |  | not played |  |  |
| FreeformRiften11 |  | not played |  |  |
| FreeformRiften12 |  | not played |  |  |
| FreeformRiften13 |  | not played |  |  |
| FreeformRiften14 |  | not played |  |  |
| FreeformRiften15 |  | not played |  |  |
| FreeformRiften16 |  | not played |  |  |
| FreeformRiften17 | yes | yes | 0 |  |
| FreeformRiften18 |  | not played |  |  |
| FreeformRiften19 |  | not played |  |  |
| FreeformRiften20 |  | not played |  |  |
| FreeformRiften21 |  | not played |  |  |
| FreeformRiften22 |  | not played |  |  |
| FreeformRiftenThane |  | not played |  |  |
| FreeformRiverwood01 |  | not played |  |  |
| FreeformSalviusFarmA | yes | yes, its objectives are done | 0 |  |
| FreeformSarethiFarm |  | not played |  |  |
| FreeformShipsDawnstar | yes | not played |  | fixed: the same search as in Windhelm; only the start was checked |
| FreeformShipsWindhelm | yes | yes | 0 | fixed: the search for a bandit camp in the hold found none |
| FreeformShorsStone01 |  | not played |  |  |
| FreeformShorsStone02 | yes | yes | 0 |  |
| FreeformSkyhavenTempleA |  | not played |  |  |
| FreeformSkyHavenTempleB |  | not played |  |  |
| FreeformSkyHavenTempleD |  | not played |  |  |
| FreeformSoljundsSinkholeA |  | not played |  |  |
| FreeformStonehillsA |  | not played |  |  |
| FreeformValdDebt |  | not played |  |  |
| FreeformWhiterunQuest01 |  | not played |  |  |
| FreeformWhiterunQuest02 |  | not played |  |  |
| FreeformWhiterunQuest03 |  | not played |  |  |
| FreeformWhiterunQuest04 |  | not played |  |  |
| FreeformWhiterunQuest05 |  | not played |  |  |
| FreeformWindhelmA |  | not played |  |  |
| FreeformWinterholdA |  | not played |  |  |
| HousePurchase |  | not played |  |  |
| JailQuest | no | no |  | needs an arrest |
| MS01 |  | not played |  |  |
| MS01MiscObjectives |  | not played |  |  |
| MS02 |  | not played |  |  |
| MS03 |  | not played |  |  |
| MS04 |  | not played |  |  |
| MS05 |  | not played |  |  |
| MS05Rumor |  | not played |  |  |
| MS05Start |  | not played |  |  |
| MS06 |  | not played |  |  |
| MS06Rumor |  | not played |  |  |
| MS06Start |  | not played |  |  |
| MS07 |  | not played |  |  |
| MS07Rumor |  | not played |  |  |
| MS08 |  | not played |  |  |
| MS09 |  | not played |  |  |
| MS10 |  | not played |  |  |
| MS10MiscObjPointer |  | not played |  |  |
| MS11 |  | not played |  |  |
| MS11b |  | not played |  |  |
| MS12 |  | not played |  |  |
| MS12b |  | not played |  |  |
| MS13 |  | not played |  |  |
| MS13Intro |  | not played |  |  |
| MS14 |  | not played |  |  |
| NN01 |  | not played |  |  |
| RelationshipMarriage |  | not played |  |  |
| RelationshipMarriageFIN |  | not played |  |  |
| RoriksteadFreeform |  | not played |  |  |
| SolitudeFreeform01 |  | not played |  |  |
| SolitudeFreeform02 |  | not played |  |  |
| SolitudeFreeform03 |  | not played |  |  |
| SolitudeFreeform04 | yes | forced | 0>10 | test player arrives beside Sorex without passing the gate, so probably the execution never begins; he only says that he is watching it |
| SolitudeFreeform06 |  | not played |  |  |
| SolitudeFreeform07 |  | not played |  |  |
| T01 |  | not played |  |  |
| T01DegaineFavor |  | not played |  |  |
| T01Intro | yes | yes | 0 |  |
| t02 |  | not played |  |  |
| T03 |  | not played |  |  |
| T03Intro | yes | yes | 0 |  |
| TutorialAlchemy |  | not played |  |  |
| TutorialBlacksmithing |  | not played |  |  |
| TutorialEnchanting |  | not played |  |  |
| VC01 |  | not played |  |  |
| WE100ObjA |  | not played |  |  |
| WE100ObjB |  | not played |  |  |
| WE100ObjC |  | not played |  |  |
| WE100ObjD |  | not played |  |  |
| WE100ObjE |  | not played |  |  |
| WE100ObjF |  | not played |  |  |
| WE100ObjG |  | not played |  |  |
| WE100ObjH |  | not played |  |  |
| WE100ObjI | no | no |  | random encounter: needs the event that starts it, the test player has none |
| WE100ObjJ |  | not played |  |  |
| WEDA02 |  | not played |  |  |
| WIAddItem07 |  | not played |  |  |
| WIAssault02 |  | not played |  |  |
| WICastMagic02 |  | not played |  |  |
| WICastMagic03 |  | not played |  |  |
| WICastMagic04 |  | not played |  |  |
| WIChangeLocation03 |  | not played |  |  |
| WIChangeLocation04 |  | not played |  |  |
| WIGamesHideAndSeek |  | not played |  |  |
| WIGamesTag | no | no |  | needs the event of the children's game |
| WIKill04 |  | not played |  |  |
