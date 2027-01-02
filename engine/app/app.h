/* Integration layer shared by the Vita executable and the host simulation driver. Owner: lead.
 * Wires platform input -> game (player, camera, collision) -> world/asset streaming -> draw list.
 * The renderer is reached only through OskGpuApi (passed in) and the returned draw list/view. */
#ifndef OSK_APP_H
#define OSK_APP_H

#include "gfx/gfx.h"
#include "common/draw.h"
#include "platform/input.h"
#include "save/save.h"
#include <osk/utf8.h>

typedef struct OskAppConfig {
    const OskGpuApi *gpu;      /* gfx (Vita) or mock (host) */
    const char *data_root;     /* directory containing the .osk paks */
    u32 world_form_id;         /* 0x3C Tamriel */
    f32 spawn[3];              /* feet position; z <= -1e9 => snap to terrain */
    f32 spawn_heading;         /* radians, 0 = north, clockwise */
    u32 detail_radius;         /* cells with refs around the camera (default 2) */
    u32 terrain_radius;        /* terrain-only ring (default 4) */
    u32 budget_mesh_mb, budget_texture_mb, budget_terrain_mb;
    u32 budget_spare_mb; /* more for meshes and textures, as far as the quality asks for it (extra_mem_mb) */
    u32 max_draws;             /* draw list capacity */
    int free_camera;           /* start in free-fly mode */
    f32 start_hour;            /* game time of day at start (default 12) */
    f32 timescale;             /* game seconds per real second (Skyrim default 20) */
    int no_audio;              /* skip engine/audio init */
    u32 budget_collision_mb;   /* static (Havok-converted) collision payload heap (default 6) */
    f32 lod_switch_cells[3];   /* T-E6: distant LOD (.btr/.bto) switch distances L8->L4, L16->L8, L32->L16 in cells; 0 = world
                                  default {8,16,32} (osk-sim: OSK_LOD_SWITCH="a b c [r]"; Vita: ux0:data/opensk/lod_switch_cells.txt) */
    f32 lod_radius_cells;      /* T-L1: optional 4th value of the same override: OskWorldConfig.lod_radius_cells (0 = default) */
    int occlusion_on;          /* T-O1: opt-in (rejected as a default, BENCHMARK_RESULTS T-O1): mount occluders.osk and
                                  cull with it (osk-sim: OSK_OCCLUSION=1 or OSK_OCC_ORACLE; Vita: ux0:data/opensk/occlusion.txt) */
    int occlusion_measure;     /* T-O1: HOST oracle: hidden refs are still drawn and reported (osk_world_occ_debug) */
    f32 occlusion_lod_px;      /* T-O1: renderer per-mesh LOD threshold if not the default 1 px (0 = no LOD), < 0 = default */
    const struct OskQuality *quality; /* T-M3 quality profile (app/quality.h): world LOD/size culling, tree LOD, grass,
                                          point-light cap. NULL = m1. Set with osk_app_apply_quality (copied at init). */
} OskAppConfig;

#define OSK_APP_SKY_CLOUDS 32 /* = OSK_ENV_MAX_CLOUDS */

typedef OskGfxDecal OskAppDecal;

typedef struct OskAppFrame {
    OskFrameView view;
    OskDrawList draws;         /* frame-allocator memory: valid until the next osk_app_frame */
    f32 player_pos[3];
    f32 map_pos[3], map_heading; /* the player on the world map: indoors the place the way out leads to */
    u32 map_world;
    f32 dt;
    u32 collision_cells;
    u32 env_active;            /* 1 when env.osk drives lighting (else placeholder clear day) */
    u32 weather_form_id;
    f32 hour;
    u32 day;                   /* since the start */
    /* R1: locations, doors, static collision, lights */
    u32 interior;              /* 1 inside an interior cell */
    u32 location_form;         /* exterior: world form id; interior: cell form id */
    u32 door_target;           /* REFR form id of the door under the crosshair (0 none) */
    u32 door_dest_cell;        /* its destination CELL form id */
    u32 transition;            /* OSK_APP_TRANSITION_* */
    f32 fade;                  /* 0 clear .. 1 black: drawn as a screen overlay (Vita); applied to the view's colours elsewhere */
    OskPostFx post;            /* blurs of the imagespace modifiers in effect (osk_gfx_post) */
    OskScreenBlood blood;      /* on the screen (osk_gfx_blood) */
    f32 overlay[4];            /* imagespace fade colour (rgba, IMAD): screen overlay under the black fade (Vita) */
    u32 transitions_done;      /* completed location changes */
    u32 last_load_ms;          /* wall time of the last loading phase (platform clock) */
    u32 static_instances;      /* static collision instances in the collision world */
    u32 static_cells_pending;  /* collision-active cells still waiting for payloads */
    OskGpuTexture sky_tex[2];  /* current weather's 2 most opaque cloud layers (0 = not resident / none); planar
                                  fallback only (0, 0 when sky.osk drives the clouds) */
    /* T-SKY: the weather's cloud layers in draw order (osk_gfx_set_sky_clouds); 0 without sky.osk or indoors */
    u32 sky_cloud_count;
    OskSkyCloudDraw sky_clouds[OSK_APP_SKY_CLOUDS];
    OskSkyNightDraw sky_night; /* stars and moons (osk_gfx_set_sky_night); all zero by day, indoors, without stars.osk */
    u32 sky_static_count;      /* C6: the weathers' sky models (osk_gfx_set_sky_statics); 0 without skyfx.osk or by day */
    OskSkyStaticDraw sky_statics[OSK_SKY_STATIC_DRAWS];
    /* Weather / precipitation / grass wind forwarded to osk_gfx_set_weather */
    f32 weather_wind_dir[2], weather_wind_speed, weather_cover;
    const struct OskRoofMap *weather_roof; /* what keeps the rain off (env/roof_map.h), NULL = nothing does */
    /* the weather's SPGD particles: amount 0..1, type OSK_SPGD_* (-1 = no record), and its gravity,
     * size x, size y, box, density (records:SPGD) */
    f32 weather_precip;
    s32 weather_spgd_type;
    f32 weather_spgd[10];         /* ... and subtex x, y, rotation velocity, initial rotation, swing (centre offset max - min) */
    OskGpuTexture weather_spgd_tex; /* its texture when resident (skyfx.osk), 0 = nothing falls yet */
    /* 1st-person depth-isolated draw range inside draws (osk_gfx_set_first_person) */
    u32 fp_first, fp_count;
    /* Per-frame dynamic decal commands forwarded to osk_gfx_decal_* */
    u8 decal_clear, decal_add_count;
    OskAppDecal decal_adds[8];
    u32 hidden;                /* OSK_APP_HIDE_*: what the console's scene switches turn off in the renderer */
} OskAppFrame;

enum { OSK_APP_HIDE_WATER = 1, OSK_APP_HIDE_LOD = 2, OSK_APP_HIDE_TREE_LOD = 4, OSK_APP_HIDE_SKY = 8 }; /* OskAppFrame.hidden */
enum {
    OSK_APP_TRANSITION_NONE = 0,
    OSK_APP_TRANSITION_FADE_OUT = 1,
    OSK_APP_TRANSITION_LOADING = 2, /* player frozen until destination cell + collision are ready */
    OSK_APP_TRANSITION_FADE_IN = 3
};

void osk_app_default_config(OskAppConfig *cfg);
/* T-M3: puts a quality profile into cfg: detail / terrain radius, LOD switch cells (unless already set, e.g. by
 * lod_switch_cells.txt / OSK_LOD_SWITCH) and cfg->quality for the rest (world size culling and tree LOD distance,
 * grass radius / density / triangle cap, point-light cap). The renderer knobs of the profile go to gfx (Vita main) or
 * the mock submit (osk-sim) separately. */
void osk_app_apply_quality(OskAppConfig *cfg, const struct OskQuality *q);
/* T-M3: the profile in use (valid after osk_app_init; m1 before). */
const struct OskQuality *osk_app_quality(void);
/* Another profile while the game runs (the settings' mode): how far everything is loaded, seen and simulated. The renderer's part
 * is the caller's (app/quality_gfx.h). */
void osk_app_set_quality(const struct OskQuality *q);
OskGpuTexture osk_app_snow_glow(void); /* for osk_gfx_set_snow_glow, each frame */
OskGpuTexture osk_app_snow_noise(void); /* for osk_gfx_set_snow_noise, each frame */
f32 osk_app_actor_lod_px(void); /* T-ACTORLOD: actor_lod.txt / OSK_ACTOR_LOD, 0 = off; the mains give it to the renderer */
OskResult osk_app_init(const OskAppConfig *cfg);
/* The paks osk_app_init and the quests will want are opened and read from now on, on a thread of its own: call it as early
 * as the data folder is known, and osk_pak_ahead_end (asset/pak.h) once the game is loaded. Without it all is the same, later. */
void osk_app_read_ahead(const char *data_root);
/* One frame of simulation + visibility. dt in seconds (clamped). */
void osk_app_set_bot(int on); /* a test player follows the quest markers */
int osk_app_script_put(u32 ref, u32 base, int kind); /* a scene's `put`: into the container he has opened; 0: nothing was to go there */
void osk_app_test_die(void);
void osk_app_test_cast(u32 ref, u32 spell); /* `ref` casts it on itself, as a script has it */
f32 osk_app_test_blow(u32 by, u32 at, const char *event, int left); /* one blow lands: the health it takes, -1 none */
u32 osk_app_test_weapon(u32 ref); /* what somebody fights with */
int osk_app_test_explode(u32 expl, f32 ahead, f32 up); /* an explosion record (EXPL) goes off so far before him; 0: no such record */
/* Tests: he looks at a point (0: only asks); returns what CROSS would use now (a lever, a chest), 0 = nothing. */
u32 osk_app_test_aim(const f32 at[3]);
void osk_app_test_walls(void); /* host: what is before the player and under him */
u32 osk_app_test_swim(f32 *depth); /* one log line: where the player is in the water */
struct OskMountState;
const struct OskMountState *osk_app_test_mount(void); /* the horse under him (game/mount.h) */
void osk_app_test_stance(int *sneaks, int *drawn); /* the player's */
/* Plays that on it (NULL: nothing). Its parts in play now, and how many of them are not to be seen; m (NULL, or OSK_PROP_TRACKS of them): each one's place in the model. */
void osk_app_test_equipped(u32 form); /* the player has put it on: its scripts hear of it */
u32 osk_app_test_prop(u32 ref, const char *play, u32 *hidden, f32 (*m)[12]);
int osk_app_test_gate(u32 ref, int *open, f32 *t, int *solid); /* a gate or door that swings: what the quests say, how far it is, whether it is bumped into; 0: none here */
void osk_app_test_view(int person); /* 1 = first, 3 = third */
/* main-quest run (OSK_BOT=mq): 0 off, 1 playing, 2 the main quest is complete; the main quest the player is on (editor id) */
int osk_app_mq_state(void);
u32 osk_app_mq_nearly_stuck(void);
const char *osk_app_mq_quest(void);
int osk_app_mq_stage(void); /* that quest's stage, -1 none */
int osk_app_mq_stage_of(const char *edid, u32 n); /* a main quest's stage by its name's first n letters, -1 none */
/* Test aid (issue #18): every `every` seconds, and when the actor `ref` (a dragon) lands or shouts, the view goes to it for
 * long enough to take a picture: from a place in the open near it, or every other time with the player's own eyes if he can
 * see it. osk_app_watch_due is 1 in the one frame to take it. The player himself does not turn. ref 0: off. */
void osk_app_watch(u32 ref, f32 every);
int osk_app_shot_shown(void); /* the camera goes with the player's last arrow or spell: 1 it flies, 2 it has struck */
int osk_app_pair(u32 a, u32 idle, u32 b); /* test aid: Actor.PlayIdleWithTarget */
void osk_app_finish_with(const char *move, int camera); /* test aid: finishing moves are this one ("-": as they come), by that camera path (-1: any) */
int osk_app_finishing(void);  /* one plays */
int osk_app_watch_due(void);
const OskAppFrame *osk_app_frame(const OskInput *input, f32 dt);
void osk_app_undrawn(int on); /* the next frames are not drawn: the lists of what to draw stay empty (a test run in fast forward) */
/* Instead of osk_app_frame while the map screen is up (the game is paused): the map's world seen from `eye`, in the
 * original's map weather. view and draws only; NULL until it has loaded. */
const OskAppFrame *osk_app_map_frame(u32 world_form_id, const f32 eye[3], f32 yaw, f32 pitch);
/* The same for the local map: `width` units of the loaded cells around `centre`, from above, 16:9. */
const OskAppFrame *osk_app_local_map_frame(const f32 centre[2], f32 width);
const struct OskUiLocalMap *osk_app_local_map(void);
/* Fast travel: time goes by, then osk_app_travel. */
OskResult osk_app_fast_travel(u32 world_form_id, const f32 pos[3], f32 heading);
/* Teleport (feet position); z <= -1e9 snaps to terrain once it is loaded. */
void osk_app_teleport(const f32 pos[3], f32 heading);
/* 1 while a teleport's ground snap (z <= -1e9) has not found the ground yet */
int osk_app_ground_pending(void);
void osk_app_set_free_camera(int on);
void osk_app_set_route_active(int on); /* suppresses background quest player MoveTo during benchmark routes */
/* C2: out = eye adaptation exposure k, the last measured screen luma (-1 = none: the host estimates), point lights in view,
 * the adapted luminances Avg.x and Avg.y, the measured scene luminance before the grade */
void osk_app_exposure_probe(f32 out[6]);
extern void (*g_osk_app_draws)(OskDrawList *list);
extern u32 g_osk_app_leave_out; /* tests: what is not drawn */
#define OSK_LEAVE_EMIT 1u      /* what effect shaders give off (body_emit) */
#define OSK_LEAVE_MEMBRANES 2u /* the layer they draw over bodies */
#define OSK_LEAVE_PARTICLES 4u /* every other particle */
#define OSK_LEAVE_ART 8u       /* models of effects */
#define OSK_LEAVE_IMOD 16u     /* what scripts do to the whole picture */
#define OSK_LEAVE_CLOUDS 32u   /* the cloud banks around the mountains (world_clouds) */
void osk_app_eye_settle(void); /* the eye is adapted to the next pictures at once, as after a load (benchmark routes) */
/* Fixed free camera at an eye position (capture mode, W2): yaw/pitch in radians, osk-view convention. */
void osk_app_set_camera(const f32 pos[3], f32 yaw, f32 pitch);
/* T-CHARGEN: the player's look (race, sex, face, name; engine/chargen). Set = morph + upload the head and race skin
 * once and switch the body to them; NULL / race 0 = the default Nord body. Saved in the CHGN chunk. */
struct OskCgLook;
struct OskCgBuilt;
void osk_app_set_player_look(const struct OskCgLook *look);
const struct OskCgLook *osk_app_player_look(void);          /* NULL when none */
/* T-SKILLS: the player's skills, skill XP and level (engine/game/skills.h; NULL before init). */
const struct OskPlayerSkills *osk_app_player_skills(void);
int osk_app_level_up(int attribute); /* takes the waiting level: 10 more health (0), magicka (1) or stamina (2) */
int osk_app_take_perk(u32 perk);     /* for a perk point */
int osk_app_has_perk(u32 perk);
int osk_app_train(int skill);
void osk_app_lock_ui(int on);        /* locks are picked in a menu (else they open by themselves) */
int osk_app_take_lock_request(u32 *ref, u32 *level);
void osk_app_lock_picked(u32 ref);   /* it opens */
void osk_app_pick_broke(void);
int osk_app_take_book_request(u32 *form, u32 *ref, int *take, int *steal); /* a book in the world is to be read */
void osk_app_take_book(u32 ref);
void osk_app_item_sound(u32 form, int up);
void osk_app_ui_sound_loop(const char *editor_id, int on);
void osk_app_ui_sound(const char *editor_id); /* a menu's */
void osk_app_crafted(int skill_av, f32 xp, u32 form, s32 count);
const struct OskCgBuilt *osk_app_player_look_meshes(void);  /* last build (timings, counts) */
int osk_app_chargen_available(void);                        /* chargen.osk mounted and valid */
void osk_app_refresh_body(void);
/* Race menu camera: pinned in front of the player's face; 0 restores the previous camera. */
void osk_app_race_menu_camera(int on);
/* Race menu requests: anything (New Game, Settings > Character, a quest's Game.ShowRaceMenu) asks; the platform app
 * takes the request, shows engine/ui/racemenu and reports the close. No-ops without chargen data. */
void osk_app_request_race_menu(int new_game);
int osk_app_race_menu_requested(void); /* a request waits for osk_app_take_race_menu_request */
int osk_app_take_race_menu_request(int *new_game);
void osk_app_race_menu_closed(void);
int osk_app_race_menu_open(void);
/* Time of day / weather controls (no-ops without env.osk). */
void osk_app_set_time(f32 hour);
/* T-SKY: the OSKY cloud-layer payload from the optional sky.osk (osk/sky.h), NULL when absent; valid until shutdown.
 * The Vita main hands it to osk_gfx_set_sky_cloud_mesh once after init. */
const void *osk_app_sky_cloud_mesh(u32 *size);
/* The star dome payload of the optional stars.osk, NULL when absent or switched off (stars.txt 0); as above, for
 * osk_gfx_set_sky_star_mesh. */
const void *osk_app_sky_star_mesh(u32 *size);
void osk_app_set_sun_scale(f32 k); /* exterior sunlight, 1 = Skyrim's own; 0 = the run's value (sun.txt, percent) */
/* T-EFFECT2: the fitted effect palettes of the optional effpal.osk (osk/effpal.h), NULL when absent. */
struct OskEffPal;
const struct OskEffPal *osk_app_effect_palettes(u32 *count);
void osk_app_force_weather(u32 weather_form_id); /* 0 releases */
void osk_app_force_weather_now(u32 weather_form_id); /* like osk_app_force_weather, without a transition (capture mode; 0 releases) */
/* Activates the door under the crosshair (same as pressing CROSS). Returns 1 if a transition started. */
int osk_app_activate(void);
/* Travel to a location through the loading state (fade, stream, place): interior_cell != 0 opens that
 * interior, else the exterior world `world_form_id` (0 = the current/default world). */
OskResult osk_app_travel(u32 world_form_id, u32 interior_cell, const f32 pos[3], f32 heading);
int osk_app_door_automatic(u32 base); /* a DOOR that is gone through by coming near it */
void osk_app_arrival_hold(const f32 pos[3]); /* the automatic doors in reach of pos wait until the player has gone from it */
/* Short multi-line HUD text (stats), valid until the next call. */
const char *osk_app_hud_text(void);
/* T-NEWGAME: a truly new game. Quests (and dialogue) are re-initialised from scratch (start-game quests queued again);
 * intro = 1 also starts MQ101 at stage 0, whose fragments put the player on the prisoner cart near Helgen
 * (Game.GetPlayer().MoveTo -> travel), drive the cart ride (AI-driven player), open the race menu, ... intro = 0 is the
 * Riverwood debug start (no MQ101; the world/player state is whatever the caller restored, e.g. the boot snapshot).
 * Callers reset the rest of the session first (Vita: the New Game snapshot; osk-sim: fresh process). */
void osk_app_new_game(int intro);
/* T-NEWGAME: Game.ShowRaceMenu opens the T-CHARGEN race menu (osk_app_request_race_menu(1)); the script continues when
 * the platform reports the close (osk_app_race_menu_closed). Without chargen data this placeholder opens instead:
 * D-pad left/right race, CROSS accept (closes it and lets MQ101 continue); quests and the world wait meanwhile. */
typedef struct OskAppRaceMenu {
    int open;
    u32 race;                  /* RACE form id of the selection */
    const char *race_name;
    u32 index, count;
} OskAppRaceMenu;
const OskAppRaceMenu *osk_app_race_menu(void);
/* Accept the race menu (also what CROSS does while it is open). */
void osk_app_race_menu_accept(void);
void osk_app_shutdown(void);

/* ---- pause / save / load (U1, engine/save format; see the section at the end of app.c) ---- */
/* Paused: rendering inputs keep updating (streaming, visibility, env evaluation) but the simulation clock stops:
 * no input reaches the player/camera/doors, env clock, weather, actors and door fades get dt 0, quests/scripts do
 * not run. Play time only accumulates while unpaused. */
void osk_app_pause(int paused);
void osk_app_menu_tick(f32 real_dt); /* advances WaitMenuMode script timers while an interactive UI menu is open */
int osk_app_is_paused(void);
/* The player is dead (nothing can be saved, no menu but the system one); ..._over: and the death camera has had its time:
 * the front end loads the last save (osk_save_reload_tick). A loaded save or a new game ends both. */
int osk_app_player_dead(void);
int osk_app_beast_form(void);     /* 1 = the player is a werewolf, or on the way there or back */
struct OskUiContext;
void osk_app_form_menus(struct OskUiContext *c); /* what the menus show the werewolf and the vampire lord */
u32 osk_app_beast_worn(u32 ref, u32 *armo, u32 cap, int *female); /* what the player in the form has on (ref: who stands in his place) */
int osk_app_vampire_lord(void);    /* 1 = the player is one now */
void osk_app_beast_refuses(void); /* the sound of a menu that stays shut in the form */
const char *osk_app_place(void); /* the name of the location the player is in, "" none */
int osk_app_death_over(void);
u64 osk_app_playtime_ms(void);
const char *osk_app_version(void); /* "OpenSK-Vita 1.5.0 (1a2b3c4d)" */
/* Extra chunks (e.g. UI map discoveries) appended after the app's PLYR/LOCN/ENVT/QUST chunks. */
typedef void (*OskAppSaveExtraFn)(void *user, OskSaveWriter *w);
/* Serialises the game state into `buf` (game thread, no IO). meta: label/flags/save_index (the rest is filled
 * by the app); may be NULL. Returns the image size, 0 if `cap` is too small. */
u32 osk_app_save_state(void *buf, u32 cap, const OskSaveMeta *meta, OskAppSaveExtraFn extra, void *user);
/* 1 when a save now costs only its serialise: no quest still starting (osk_quest_save would finish their alias fills on
 * the game thread first: 1.1 s on the Vita after a load door). 0: the starts go on with a loading screen's share of
 * the frame (4 ms) from now until they are done; a caller that can wait (autosave, quick save) asks again later. */
int osk_app_save_settled(void);
/* Validates the image (CRC of every chunk), restores quest state immediately and travels to the saved location
 * through the loading state; clock/weather/camera are restored at the switch. OSK_ERR_FORMAT = corrupt (nothing
 * applied), OSK_ERR_NOT_FOUND = saved location not converted. Callers read their own chunks with osk_save_parse. */
OskResult osk_app_load_state(const void *data, u32 size);
/* Checks every load from now on: the state is serialised again and compared with the file, chunk by chunk ("load check:"
 * log lines; quests, inventory and the rest at once, location and position on arrival). Vita loadsave.txt, osk-sim. */
void osk_app_load_check(int on);
struct OskPerkOwner;
const struct OskPerkOwner *osk_app_player_perks(void);
typedef struct OskAppOptions {
    f32 timescale;     /* game seconds per real second (< 0 = unchanged) */
    int invert_y;      /* right stick look */
    f32 music_volume;  /* 0..1, OSK_SCAT_MUSIC */
    f32 effects_volume, voice_volume, master_volume;
    f32 look;          /* 0..1, 0.5 = normal */
    f32 hud_opacity;
    int difficulty;    /* 0..5, 2 = adept */
    int crosshair, floating_markers;
    f32 hud_scale, subtitle_scale; /* issue #4: 1 = the original's size (0 = 1) */
    int autosave_rest, autosave_wait, autosave_travel, autosave_character;
    int autosave_minutes; /* between two saves on opening the character menus */
    f32 fade_actor, fade_item, fade_object;
    f32 fov;           /* degrees at 4:3; 0 = Skyrim.ini's */
} OskAppOptions;
void osk_app_apply_options(const OskAppOptions *o);
u32 osk_app_dragon_souls(void);
/* Static collision: instances in the collision world; mesh table entries in use, payloads waiting or loading, entries
 * reclaimed so far, inserts refused for a full table (tests). */
u32 osk_app_static_collision(u32 *table_used, u32 *pending, u32 *reclaimed, u32 *table_full);
/* What the player bumps into and stands on (tests: tests/world_sweep.cpp looks for holes and blocked ways). */
struct OskCollisionWorld;
const struct OskCollisionWorld *osk_app_collision(void);
/* Is there a wall or a shut door between two bodies (feet, height), so that no blow gets from one to the other? */
int osk_app_walled(const f32 a[3], f32 ah, const f32 b[3], f32 bh);
int osk_app_overencumbered(void);
void osk_app_survival_says(int set, char *out, u32 cap); /* set: 1 on, 0 off, -1 as it is; then what Survival Mode has done to him */
u32 osk_app_player_race(void);
int osk_app_player_in_faction(u32 faction);
f32 osk_app_player_get_av(int av);
/* G1: player combat + HUD. The HUD list (screen-space rects + text, engine/hud) for this frame; NULL before init. */
struct OskHudList;
const struct OskHudList *osk_app_hud(void);
typedef struct OskAppCombatInfo {
    f32 av[3], av_max[3];      /* player health, magicka, stamina */
    u32 action;                /* OskBodyAction */
    u32 weapon_drawn, dead, in_combat;
    u32 npc_hits, kills, hits_taken, combatants;
    u32 autoplay;              /* autocombat capture mode (autocombat.txt / OSK_AUTOCOMBAT) */
    u32 enemy_bar;             /* whose health bar is on the screen, 0 nobody's */
    f32 last_blow;             /* what the player's last hit took */
} OskAppCombatInfo;
const OskAppCombatInfo *osk_app_combat_info(void);
void osk_app_hud_messages(f32 dt, struct OskHudList *o); /* the HUD's messages alone, over a menu */
void osk_app_message(const char *text); /* a line at the HUD's top left */
/* Why the player cannot fast travel, or wait (sleep: go to bed), now: Skyrim's words, NULL = they can. */
const char *osk_app_no_travel(void);
const char *osk_app_no_rest(int sleep);
/* Called with OSK_AUTOSAVE_TRAVEL before a fast travel leaves: 1 = saved (or not wanted), 0 = save on arrival instead. */
void osk_app_set_save_now(int (*fn)(int reason));
/* M1 magic menu: opened from the tween or SELECT+SQUARE (main_vita); while open it owns the pad. */
/* The i-th creature the player has conjured and that is still there: its spell and the seconds left. 0 = no more. */
int osk_app_player_summon(u32 i, u32 *spell, f32 *left);
const char *osk_app_prompt(void); /* what the screen offers at the crosshair, "" nothing */
void osk_app_magic_menu(void);
int osk_app_magic_menu_open(void);
struct OskUiMagic;
const struct OskUiMagic *osk_app_ui_magic(void); /* ui.h: what the player can cast or is under, and choosing it */

/* ---- items (I1, engine/inventory) ---- */
/* Container / corpse transfer requested with CROSS. Returns 1 once per request; the glue opens the transfer screen
 * (engine/ui) on osk_loot_open(ref, base, kind) and pauses. kind = OSK_CONT_KIND_* (inventory.h). */
typedef struct OskAppLootRequest {
    u32 ref, base, kind;
    u32 owned;                 /* owned by someone else: taking = stealing (marker only) */
    char name[OSK_NAME_LEN];
    f32 auto_close_s;          /* > 0: autoloot capture script (take all + close after that many seconds) */
} OskAppLootRequest;
int osk_app_take_loot_request(OskAppLootRequest *out);
/* A script opened a menu with somebody: OSK_QMENU_* (quest.h) and who, once. */
int osk_app_take_actor_menu(u32 *ref, u32 *npc, char name[OSK_NAME_LEN]);
/* A bed or a workbench used: 1 once, with its furniture form (records 'UFRN'). */
int osk_app_take_use_request(u32 *base);
u32 osk_app_player_works(f32 *into); /* the furniture he is at, and how far into the clip he works there by; 0 none */
/* An hour goes by at once (the sleep / wait menu): the clock, the player's bars, effects. first / last: of the stay. */
void osk_app_hour_passes(int sleeping, int first, int last);
f32 osk_app_timescale(void); /* the world's seconds in one of the player's */
/* The transfer screen moved an item from a container/corpse into the player inventory: fires the quest 'AIPL'
 * story event (acquire type 1 steal / 0 container) and logs it. */
void osk_app_item_acquired(u32 form, s32 count, u32 container_ref, int stolen);
/* ... or out of it into the container: the quests that wait for it there are told. */
void osk_app_item_stored(u32 form, s32 count, u32 container_ref);
/* Turns the autoloot capture script on (as <data_root>autoloot.txt does; osk-sim --autoloot). */
void osk_app_items_autoloot(int on);
typedef struct OskAppItemInfo {
    u32 target_type, target_ref, target_base; /* OSK_WTARGET_* under the crosshair */
    u32 use_ref; /* the lever, seat, vein there */
    char prompt[OSK_PROMPT_LEN];
    u32 frame_us, max_frame_us; /* items_frame cost (platform clock) */
    u32 pick_us, last_activate_us;
    u32 activations;
} OskAppItemInfo;
const OskAppItemInfo *osk_app_item_info(void);

/* Deferred fx_art mesh animation time flush: call after osk_gfx_rt_record() / osk_gfx_rt_sync() on Vita. */
void osk_art_flush_anim_times(void);
/* ObjectReference.SetMotionType bridge for non-cart Havok clutter/props (app_physics.c). */
/* What is not there (disabled) has no body and lies nowhere. */
void app_phys_set_gone_fn(int (*fn)(u32 ref));
void app_phys_set_motion_type(u32 ref_form, s32 mode);
/* Map ambient loop audio fade-in / fade-out (fMapLoopFadeTimeSeconds = 1.0 s). */
void osk_app_map_audio(int open, f32 fade_s);
/* Current in-game days elapsed (for merchant 48h restock, Avoid Death, etc.). */
f32 osk_app_game_days(void);
struct OskMerchantInfo;
int osk_app_merchant(u32 ref, struct OskMerchantInfo *out); /* the shop that opens with him now (inventory.h); 0 = he sells nothing */
/* ---- animations of props ----
 * A script plays an animation on something placed that is no actor (a lever, a pillar, a gate, a trap): ObjectReference.
 * PlayAnimation, PlayAnimationAndWait, PlayGamebryoAnimation. The app times it and tells the scripts when it is over (real
 * OnAnimationEvents; PlayAnimationAndWait returns). What moves the model and its collision plugs in here. doors.osk's
 * things (records 'DRAN') move by themselves and never come here. All calls are made on the main thread.
 *   play     starts `anim` on OskCellRef `ref_index` of loaded cell `cell_id` (osk_world_cell); returns its length in
 *            seconds, 0 = it has no such animation (the app then only keeps the time).
 *   advance  each game frame (not while paused): t seconds into it, 0 .. seconds.
 *   stop     it is over (finished 1: hold the last pose) or cut short (0: another follows, a new game, a load).
 * advance and stop may be NULL; they are called only for what play accepted. */
typedef struct OskAppPropAnimFns {
    void *user;
    f32 (*play)(void *user, u32 ref, u32 base, u32 cell_id, u32 ref_index, const char *anim);
    void (*advance)(void *user, u32 ref, f32 t, f32 seconds);
    void (*stop)(void *user, u32 ref, int finished);
} OskAppPropAnimFns;
void osk_app_set_prop_anim_fns(const OskAppPropAnimFns *fns); /* copied; NULL = none */
/* A text key of the animation was passed ("SoundPlay.x", "End", "reset"): the scripts that listen for it or wait for it hear
 * it now, not at the end. Returns how many did. */
u32 osk_app_prop_anim_event(u32 ref, const char *event);
typedef struct OskAppPropAnim { const char *anim; f32 t, seconds; int hooked; } OskAppPropAnim;
int osk_app_prop_anim(u32 ref, OskAppPropAnim *out); /* 1 = one plays on it */
/* The moving part of a prop touches somebody (a blade, a log, a gate that falls): called in each frame they touch, for 0x14 or
 * an actor. The trap's scripts get OnTrapHitStart / OnTrapHit, and OnTrapHitStop when the calls end; they deal the damage.
 * vel (units / s), pos: of the part where it touches; NULL = not known. */
void osk_app_prop_touches(u32 ref, u32 base, u32 actor, const f32 vel[3], const f32 pos[3]);
/* What the console asks of the program around the game, once: 0 nothing, else OSK_APP_SYS_*. */
enum { OSK_APP_SYS_QUIT = 1, OSK_APP_SYS_LOAD /* *slot */ };
int osk_app_take_system_request(int *slot);
/* Installs app-backed console callbacks onto engine/ui/ui_console. */
void osk_app_install_console_callbacks(void);

#endif
