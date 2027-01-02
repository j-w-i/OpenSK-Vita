# The player as a werewolf

What decides, what draws and what strikes while the player is in beast form, and where each number is from. "Seen" means
measured in the original game with a scripted run, "record" means Skyrim.esm, "graph" the behaviour files.

| Part | File |
|---|---|
| which clips play, when a blow lands, the attack data | `engine/game/beast.c`, `beast.h`, `beast_clips.inc.h` |
| the body drawn with those clips | `engine/actor/actor_beast.inc.h` |
| the change, buttons, blows, howl, meal, what is barred | `engine/app/app_beast.inc.h` |
| the scripts' side: race, beast form flag, Feed | `engine/quest/quest_beast.c` |
| clips and the fur of the change (`werewolf.osk`) | `tools/oskc/lists/werewolf.txt`, `scripts/convert_all.py` stage `werewolf` |
| tests | `tests/game_beast.c`, scenario 21 (`tests/ingame_werewolf.cpp`) |

Without `werewolf.osk` the form still works, with the eight clips the werewolves of the world use and without the change's own.

## Who decides

The original scripts do (`PlayerWerewolfChangeScript`, quest 2BA16, `C03RampageQuest`): when the form begins, how long it lasts,
what a meal adds, what is taken off. The engine asks one thing each frame: is the player's race (`Actor.SetRace`) the
werewolf's, CDD84. So a loaded save, a quest that turns the hero and a cast are the same to it. `osk_app_beast_form()` is the
wider question, from the beginning of the change to its end (`Game.SetBeastForm`); menus go by that.

The scripts never dress the hero again afterwards, and neither does this engine.

## The change

Twelve clips laid over one another, each within a second (graph `0_master`), "SetRace" 5.0 s after the beginning (seen: 5.1).
The hero wears `FXWerewolfTransitionSkin` meanwhile, a werewolf skinned to the person's bones: the threshold of its alpha test
falls over four seconds, and the alpha of its vertices makes the back come first and the arms last. The skinned shaders have
no vertex alpha, so `osk-skin --matanim` cuts such a mesh into eight parts by it, each with the threshold that comes to the
same.

## Moving and fighting

| | | from |
|---|---|---|
| walk, run, sprint | 70, 400, 531 units/s, the same to every side | records MOVT WerewolfBeast_Default, _Sprint |
| a blow | R right claw, L left; held: the power blow; both: backhand | IDLE records under WerewolfBeast |
| running, sprinting | blows of their own; the sprinting ones knock down | RACE ATKD |
| damage | 20 and the claw ability of the level the script gives | record |
| howl | the shout button; the first word only | record, graph |

Third person only. Blows that only the computer's werewolves reach in the graph (to the side, the combined ones) are left out,
and so are paired kills.

## What it may do

Perk 2BA1D (`PlayerWerewolfFeed`) filters what can be activated: doors, and dead people who have not been eaten. That is
the record's own list of conditions, asked by `osk_pperk_activation_blocked`. A body is offered as "Feed": it gives 50
health and 30 seconds. The perk's own spell goes onto the body as well (`app_perk_choice.inc.h`): with Dawnguard its script
counts the meal towards the next perk point, and shows the bar. Saves from before 1.6 get the points of meals already eaten,
once. Inventory, magic, favourites and the character menu stay shut; waiting, the journal and saving work.
