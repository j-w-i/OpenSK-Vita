// The whole game on the real converted data, played with the pad: what the in-game parity suite stands on
// (test_ingame_quests_parity.cpp). It does what main_vita.c does around osk_app_frame (menus, boxes, dialogue, loading
// screen, requests) with a renderer that keeps nothing, so what a scenario sees is what the player would.
//
// Three kinds of check:
//   IG_CHECK  works today and has to go on working: a failure fails the run
//   IG_GAP    the original does it, this engine does not (yet): printed as KNOWN_GAP with how to see it. Once it holds it
//             is printed as GAP_CLOSED: turn it into an IG_CHECK then
//   ig_note   what was seen
#pragma once

#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

extern "C" {
#include "actor/actor.h"
#include "app/app.h"
#include "app/app_saves.h"
#include "app/app_magic.h"
#include "app/app_skills.h"
#include "asset/resource.h"
#include "audio/audio.h"
#include "audio/soundscape.h"
#include "chargen/chargen.h"
#include "combat/combat.h"
#include "core/frame.h"
#include "core/profile.h"
#include "dialogue/dialogue.h"
#include "game/crime.h"
#include "inventory/inventory.h"
#include "platform/input.h"
#include "platform/platform.h"
#include "quest/quest.h"
#include "save/save.h"
#include "script/script_vm.h"
#include "ui/menu_art.h"
#include "ui/menu_input.h"
#include "ui/ui.h"
#include "ui/ui_console.h"
#include "ui/ui_data.h"
#include "ui/ui_loading.h"
#include "ui/ui_model.h"
#include "ui/ui_swf.h"
#include "world/world.h"
#include "world/world_prop.h"
}

#define IG_DT (1.f / 30.f)
#define IG_PLAYER 0x14u
#define IG_TAMRIEL 0x3Cu

// ---------------------------------------------------------------- results
struct IgTally { int pass = 0, fail = 0, gaps = 0, closed = 0; std::map<std::string, bool> seen; };
extern IgTally g_ig;
void ig_result(bool ok, const char *file, int line, const char *fmt, ...) __attribute__((format(printf, 4, 5)));
bool ig_gap(bool ok, const char *id, const char *file, int line, const char *fmt, ...) __attribute__((format(printf, 5, 6)));
void ig_note(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
#define IG_CHECK(cond, ...) ig_result((cond), __FILE__, __LINE__, __VA_ARGS__)
/* id: short and stable; the text: what the original does, what was seen, where */
#define IG_GAP(id, cond, ...) ig_gap((cond), (id), __FILE__, __LINE__, __VA_ARGS__)

// ---------------------------------------------------------------- running
struct IgV3 { f32 x, y, z; };
void ig_quality(const char *name);           // before ig_boot: "m3" = Performance on the Vita (3x3 cells), none = m1
bool ig_boot(const std::string &data, u32 world, IgV3 at, f32 heading, f32 hour);
void ig_shutdown();
const OskAppFrame *ig_frame();               // the last one
const OskAppFrame *ig_step(OskInput in);      // one frame, the menus before it
const OskAppFrame *ig_idle(int frames);
void ig_hurry(bool on);                       // no pause for the IO thread after most frames (what is needed is loaded)
double ig_slowest(bool reset = false);        // ms: the longest osk_app_frame outside loading since the last reset
const OskAppFrame *ig_press(u32 button, int after = 6); // down for one frame, up again
const OskAppFrame *ig_hold(u32 buttons, int frames, f32 lx = 0.f, f32 ly = 0.f);
bool ig_arrived(); // no loading screen up
bool ig_until(int frames, const std::function<bool()> &done, OskInput in = OskInput{});

bool ig_travel(u32 world, u32 cell, IgV3 at, f32 heading, bool came_out = false); // through the loading state; false: it never came. came_out: as by a door (an automatic one beside it waits)
bool ig_settle(u32 done_before);             // a transition that has begun is over
void ig_stand(IgV3 at, f32 heading);         // put down there (the one thing a player cannot do)

// ---------------------------------------------------------------- the crosshair
bool ig_ref(u32 ref, IgV3 *pos, const OskWorldCell **cell = nullptr, u32 *index = nullptr); // a placed thing in a loaded cell
u32 ig_aim(IgV3 at, int frames = 60);        // the right stick turns the view there; returns what is offered (ig_offered)
const OskAppFrame *ig_step_at(IgV3 at, OskInput in); // one frame with those buttons, the right stick towards `at`
u32 ig_offered();                            // the door, thing or body under the crosshair, 0 none
bool ig_approach(u32 ref, f32 up = 0.f);     // somewhere around it where the crosshair offers it
bool ig_approach_actor(u32 ref);             // in front of somebody, so that "Talk" / "Pickpocket" is offered
bool ig_walk_to(IgV3 at, f32 near, int frames);

// ---------------------------------------------------------------- what there is to see
OskQuestSys *ig_qs();
s32 ig_var(u32 ref, const char *script_var, s32 none = -999); // of the first script of the form that has it
OskScriptStats ig_script_stats();
bool ig_notice(const char *part);            // a line at the top left since ig_notices_clear
void ig_notices_clear();
std::string ig_notices();
std::string ig_prompt();
f32 ig_health(u32 ref);                      // of somebody who can fight, -1 unknown
bool ig_console(const char *line, std::string *said = nullptr);
OskCrimeSave ig_crime();                     // the crime state, as a save holds it
std::vector<u8> ig_save();
std::vector<OskActorState> ig_actors();
f32 ig_dist(IgV3 a, IgV3 b);
IgV3 ig_player();
bool ig_ray_clear(IgV3 from, IgV3 to);       // nothing solid between
int ig_box_answer(int button, int frames = 120); // presses its way to a message box's button; 1 = the box closed
void ig_menus_close();
const std::vector<SwfQuad> &ig_ui_drawn();   // the menu that is up, drawn once
void ig_ui_refuse(int pictures, int after = 0); // the GPU has no room for so many pictures of the menus, after it took `after`
void ig_read_boxes(bool on);                 // from now on a message box ("Use the Shouts section ...") that comes up at any time,
                                             // and stops the game, is read and closed with its first button
void ig_saves(const std::string &dir);       // from now on the game saves there (a folder of its own), as on the Vita; "" = stop
const std::vector<OskSaveIoResult> &ig_written(); // what it wrote so far
int ig_race_menus();                         // how often the race menu was asked for (it is accepted at once)
std::string ig_sel();                        // the highlighted line of the open menu's list, "" none
bool ig_pick(const char *text, int lines = 60); // D-pad down (then up) until a line with that in it is highlighted
bool ig_pick_all(const char *text, int categories = 14, const std::function<bool()> &also = nullptr); // through the categories too
bool ig_menu_up(OskUiScreen s, int frames = 300); // its movie is up and listens
double ig_movie(const std::string &path);    // a number out of the running movie
std::string ig_movie_text(const std::string &path); // ... and what is written there
bool ig_hud_says(const char *part);
bool ig_talk_to(u32 ref);                    // walks up, CROSS; the first line is being said or the choices are there
bool ig_talk_choices(int frames = 900);      // skips what is said until there is something to choose
bool ig_talk_pick(const char *part);         // the choice with that in it, with the D-pad and CROSS

// ---------------------------------------------------------------- fighting
enum IgArm { IG_SWORD, IG_BOW, IG_SPELL, IG_SHOUT };
void ig_arm(IgArm with, u32 form = 0);       // equips it as the inventory / magic menu does, and raises the hands
void ig_lower();                             // hands down
struct IgFight { f32 before = -1.f, after = -1.f; bool hit = false, dead = false, hostile = false; int blows = 0; };
IgFight ig_fight(u32 ref, IgArm with, f32 dist, int blows, bool until_hit = false); // comes near, aims and strikes
void ig_budget(const char *when);            // nothing ran out so far: no allocation refused, no resource failed
