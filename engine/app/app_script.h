/* A played scene without a player at the stick: a text file with one step a line, done in order, the same on the simulator
 * (OSK_SIM_SCRIPT=file) and on the Vita (ux0:data/opensk/script.txt, scripts/vita_usb.py run --upload FILE:script.txt).
 * Lines "script: ..." in the log tell what each step found. BUTTONS: names joined with + (cross+l) or a hex mask.
 *   stage Q S        waits until quest Q (hex) has reached stage S      wait T        waits T seconds
 *   set Q S          sets a stage                                       tp X Y Z H    puts the player there (same space)
 *   killfoes R       kills what is hostile within R of the player       activate REF  the player uses a ref (hex)
 *   save FILE        writes a save                                      dump R        logs the actors within R
 *   autosave FILE    writes a save once no quest is still starting (10 s at most), as the Vita's autosaves do
 *   solve SECONDS    the pillar puzzle nearby as a player does it: look at each part, CROSS when the prompt names it
 *   load FILE        loads a save and checks it ("load check:" lines: the state serialised again against the file's chunks)
 *   walk T           the player walks straight on for T seconds
 *   hostiles IN OUT  who attacks the player, for every actor of the CSV IN (ref,base,npc,... as actors_placements.csv):
 *                    OUT gets "ref,range" (0: it leaves the player alone), tests against the game's own records
 *   journal          prints the objectives with a state and the markers      bot 0|1   the test player plays or stops; die: he dies
 *   statics FILE     dumps every static variable and the quest system (macOS): scripts/load_leaks.py names what a load left
 *   cast SPELL       the player's spell takes effect (hex), 150 units north     hurt N   the player loses N health
 *   console LINE     a console command                                  reload FILE  waits for the player to die, then for the
 *                                                                       death camera to end, then loads FILE
 *   bag              what the player carries: form, count, name, value, weight
 *   limit T          every wait gives up after T seconds                quit          ends the run
 *   av               prints the player's health, magicka, stamina (HOST av t=...)
 *   press BUTTONS    for one frame       keep SECONDS BUTTONS   held down       mash SECONDS BUTTONS   eight times a second
 *   hold BUTTONS     held down through the steps after it; hold 0 lets go
 *   stick X Y T      the left stick for T seconds (1 = full, Y ahead)            view 1|3   first or third person
 *   go [in] WORLD-OR-CELL X Y Z H to a place outdoors (3C: Skyrim), or in CELL indoors, over a loading screen
 *   use REF          stands round it, looks at it until the prompt names it, and presses CROSS
 *   talk REF         stands before somebody and speaks to them           say A|B       takes the choice with that in it (-: reads them out)
 *   read FORM        opens the book or note he carries, as from the bag
 *   gift FORM [N]    gives that in the gift menu and leaves it (-: what the menu would take)
 *   listen           until the talk is over                              who REF ...   where they are and what they do
 *   visit REF        over a loading screen to where somebody or something is now
 *   vars FORM[/ALIAS] [PART]   the variables of its scripts              alias QUEST   whom its aliases hold
 *   near REF [DISTANCE [DEGREES [HEIGHT]]]   stands there (0 degrees: north of it) and looks at it, HEIGHT above its origin
 *   near @ [DISTANCE [DEGREES [HEIGHT]]]     the same by the nearest person, alive or dead
 *   look YAW PITCH   the camera turns there at once (degrees, up is positive)
 *   eye T            the measured light and the eye adaptation, every frame for T seconds
 *   turn YAW PITCH YAW2 PITCH2 T   the camera turns from there to there in T seconds, the eye in the log every frame ; a sixth value 1: every picture measured
 *   pace T           Vita: a line a second for T seconds, how long the frames were and what the graphics chip took
 *   watch 0|1        the camera stays on the nearest dragon, through the steps after it
 *   work REF [ACTOR] the nearest person (or ACTOR) goes to that seat, workstation or marker and stays
 *   prop REF [EVENT] how a placed thing that moves stands (chest, lever, chain), after EVENT is played on it as a script does
 *   particles        the emitters at work, in the log
 *   distant          how many cells around have taken the place of their distant buildings, and how many still wait
 *   equip FORM [0 right|1 left]     spell 0 left|1 right SPELL     hands   prints what they hold
 *   pair A IDLE B               (references, or @NPC: the nearest) two together, as Actor.PlayIdleWithTarget has them (app_pair.inc.h)
 *   finish NAME|- [CAMERA]      the next finishing move is this one, seen by that camera path (app_killmove.inc.h)
 *   strike                      goes up to the nearest living one and strikes, until a finishing move begins (12 s at most)
 *   shot [NAME]      Vita: a picture of the finished frame, shot_7000.bmp and so on ("script: picture 7000 = NAME" in the log);
 *                    osk-sim: of the world, or with OSK_SHOT_LOCAL=0 of the map screen's local map (1 or more: that many units wide)
 * load and reload are each platform's own (the Vita takes the file from ux0:data/opensk), save, autosave, statics and hostiles
 * the simulator's (host/main_host.c). */
#ifndef OSK_APP_SCRIPT_H
#define OSK_APP_SCRIPT_H

#include "app/app.h"
#include "platform/input.h"

/* What a platform does itself: -1 = not a step of mine, 0 = wait, 1 = done. */
typedef int (*AppScriptOther)(const char *cmd, const char *arg, const OskAppFrame *F, f32 waited, f32 limit);
int app_script_open(const char *file, AppScriptOther other); /* 1 = open */
int app_script_frame(const OskAppFrame *F, f32 dt);          /* after a frame of the game: the steps; 1 = the script says quit */
void app_script_input(OskInput *in);                         /* before the next one: what he holds and presses */
u32 app_script_shot(void);                                   /* the number of the picture to take of this frame, 0 = none */
int app_script_state(void);                                  /* 0 = no script, 1 = running, 2 = over */

#endif
