# Survival Mode

The Special Edition's Survival Mode (`ccqdrsse001-survivalmode.esl` and `.bsa`) is converted with the other add-ons when it and all three
DLCs are there. Its plugin does nearly everything in scripts: the needs, their stages, diseases, where it is cold, what warms. The
engine adds what the Special Edition's program has for it. Everything below is off, and costs nothing, without the plugin.

## Switching

The mode is on while the global `Survival_ModeToggle` (05000828) is 1. The settings' row under Gameplay is there while the plugin allows
it (05000A0F: out of Helgen). The plugin asks once by itself. Switched off, its scripts take a few seconds to clean up.

## What the engine does

| What | Where |
|---|---|
| Lost parts of the three bars, the temperature beside the compass | `hud_art.c` `meter_loss`, `temperature`; globals 01002EDD to 01002EE0 |
| Warmth of clothes: 27/18/13/13 (body, head, hands, feet), warm 54/29/24/24, cold 17/8/7/7, a torch 50, + Variable09 | `osk_item_warmth`, `survival_warmth` |
| Arrows and lockpicks weigh something | `osk_items_set_survival` |
| A level can only be taken after a sleep: the skills open by themselves then | `survival_woke`, `survival_frame`, `osk_ui_level_ready` |
| `[SURV=...]` in descriptions, warmth on the item card and in the bottom bar | `ui_data.c`, `ui_swf_menus.c` |
| Natives GetWarmthRating, IsOverEncumbered, GetActorValueMax; events OnVampireFeed, OnPlayerFastTravelEnd; condition 734 | `quest_more.c`, `quest_cond.c` |
| Condition 117 (IsInRegion), from the region data of the converted soundscape | `osk_soundscape_in_region` |

## Found on the way, and right for the whole game

- The penalties are abilities of magnitude 0 that a perk raises by an actor value: perks count for a magnitude of 0 too (0x654a90), and a perk's
  actor values are those scripts have set.
- An ability's effect may have conditions of its own (diseases: only while the mode is on, or off), and may change two values at once.
- WeaponSpeedMult of abilities reaches the blows (hunger). Dual Flurry and Quick Shot are such abilities as well: they count once.
- Up to 128 abilities at a time; the save keeps the first 32 where they always were and the others behind.
- A spell a quest's alias gave is taken back when the quest ends, also after a save was loaded in between.

## Testing

`tests/survival_test.py SIM` plays it in the whole game (needs, sleep, level, cold, fire, save, off). `OSK_SIM_SCRIPT` has the word
`survival [on|off]`, which also prints everything about the player's state. `OSK_HUD_PREVIEW_SURVIVAL=1` with `test_hud_art` draws the bars.
