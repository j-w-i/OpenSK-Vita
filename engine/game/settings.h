/* Tunable gameplay values. Defaults are in settings.c with their source; converted GMST / MOVT /
 * RACE records overwrite them at load through the setters below. Units: Skyrim units, seconds,
 * radians. */
#ifndef OSK_GAME_SETTINGS_H
#define OSK_GAME_SETTINGS_H

#include <osk/types.h>

/* One movement type, in the order of the MOVT SPED floats. */
typedef struct OskMoveSpeeds {
    f32 left_walk, left_run;
    f32 right_walk, right_run;
    f32 forward_walk, forward_run;
    f32 back_walk, back_run;
} OskMoveSpeeds;

typedef enum OskMoveType {
    OSK_MOVE_DEFAULT = 0, /* MOVT NPC_Default_MT */
    OSK_MOVE_SPRINT,      /* MOVT NPC_Sprinting_MT */
    OSK_MOVE_SNEAK,       /* MOVT NPC_Sneaking_MT */
    OSK_MOVE_SWIM,        /* MOVT NPC_Swimming_MT */
    /* what the hands do: the behaviour graphs of a character set these states (BSiStateTaggingGenerator) */
    OSK_MOVE_1H,          /* MOVT NPC_1HM_MT: a one-handed weapon, or fists, held ready */
    OSK_MOVE_MAGIC,       /* MOVT NPC_Magic_MT: a spell or staff held ready, or cast */
    OSK_MOVE_ATTACK,      /* MOVT NPC_Attacking_MT: one-handed blows, and every power attack of the player's */
    OSK_MOVE_ATTACK_2H,   /* MOVT NPC_Attacking2H_MT: a two-handed weapon's plain blows */
    OSK_MOVE_BOW,         /* MOVT NPC_BowDrawn_MT: from the draw until the arrow is gone */
    OSK_MOVE_BOW_RANGER,  /* MOVT NPC_BowDrawn_QuickShot_MT: the same with the perk Ranger */
    OSK_MOVE_BLOCK,       /* MOVT NPC_Blocking_MT */
    OSK_MOVE_BLOCK_RUNNER,/* MOVT NPC_Blocking_ShieldCharge_MT: the same with the perk Block Runner */
    OSK_MOVE_TYPE_COUNT
} OskMoveType;
u32 osk_game_settings_movt_form(OskMoveType type); /* its MOVT record */

#define OSK_SWIM_BREATH_POINTS 50.f /* TESV.exe 0x6c7bde: everybody has 50 points of breath, whatever his skill or health */

typedef struct OskGameSettings {
    /* movement */
    OskMoveSpeeds move[OSK_MOVE_TYPE_COUNT];
    f32 speed_mult;
    f32 walk_tilt;            /* stick magnitude below this walks */
    f32 stick_deadzone;
    f32 ground_accel, ground_decel, air_accel;
    /* vertical */
    f32 jump_height;          /* GMST fJumpHeightMin */
    f32 gravity;
    f32 max_fall_speed;
    f32 fall_damage_min;      /* GMST fJumpFallHeightMin */
    /* character shape */
    f32 radius, height, sneak_height;
    f32 eye_height, sneak_eye_height;
    f32 step_height;
    f32 max_slope;            /* radians from horizontal */
    f32 skin;
    /* swimming */
    f32 swim_depth;           /* water above the feet at which the actor floats */
    f32 swim_rise_speed;
    /* camera */
    f32 fov_4_3;              /* horizontal FOV at 4:3, radians (INI fDefaultWorldFOV) */
    f32 aspect;
    f32 z_near, z_far;
    f32 shoulder_x, shoulder_z;
    f32 combat_x, combat_y, combat_z; /* ... with a weapon out: right, forward, up of where it is without */
    f32 dolly_speed;         /* from the one to the other, share of the way a second */
    f32 pitch_zoom_out;      /* so much farther away looking straight down */
    f32 third_dist_default, third_dist_min, third_dist_max;
    f32 camera_radius;
    f32 camera_ease_out;      /* 1/s */
    f32 step_smooth_rate;     /* 1/s */
    f32 zoom_speed;           /* units/s while a zoom button is held */
    f32 look_speed_x, look_speed_y; /* rad/s at full stick */
    f32 look_response;        /* stick exponent */
    f32 pitch_limit;
    f32 free_speed, free_fast_mult;
    f32 activate_length;      /* INI fActivatePickLength */
    u8 invert_y;
    u8 stick_y_down_positive; /* SceCtrl convention: ly/ry > 0 means pushed down */
    /* button masks (defaults are SceCtrl bits) */
    u32 btn_jump, btn_sprint, btn_sneak, btn_walk, btn_view;
    u32 btn_zoom_in, btn_zoom_out, btn_free_up, btn_free_down, btn_free_fast;
    u32 btn_attack, btn_block, btn_ready; /* G1 combat: R, L, square (the Vita app also moves sprint to circle and the
                                             view toggle to d-pad left, see main_vita.c) */
    /* Extended Skyrim LE parity settings */
    f32 fall_gravity_mult;    /* GMST fInAirFallingCharGravityMult (1.35) */
    f32 breath_max;           /* underwater breath seconds before drowning (default 20 s) */
    f32 drown_dps;            /* HP/s lost once underwater breath hits 0 (default 15 HP/s) */
    f32 fov_1st_4_3;          /* optional separate 1st-person 4:3 horizontal FOV (0 => inherit fov_4_3) */
    f32 vanity_delay;         /* idle seconds before vanity orbit camera starts (INI fAutoVanityModeDelay 120 s) */
    f32 vanity_speed;         /* vanity orbit angular speed rad/s (default 0.25) */
    u32 btn_shout;            /* dedicated Shout/Power bit (0x0800 = Vita rear top-right / DS4 R2) */
    /* Skyrim LE Havok / Camera parity settings (additive; 0 => disabled / safe default) */
    f32 jump_delay;           /* INI fJumpAnimDelay:HAVOK (0.75 s cooldown after landing/jump) */
    f32 unsupport_cast_length;/* INI fUnsupportCastLength:HAVOK (~70.0 game units = 1.0 Havok unit) */
    f32 unsupported_grav_mult;/* INI fUnsupportedGravMult:HAVOK (4.0x gravity when stepping off steep slopes/ledges) */
    f32 actor_fade_limit;     /* INI fActorFadeOutLimit:Camera (30.0 units) */
    f32 actor_fade_sitting;   /* INI fCameraCasterFadeSittingRadius:HAVOK (45.0 units) */
    /* Worn armour slows its wearer: 1 - effect x (weight between min and max) (TESV.exe); effect by whether a weapon is out */
    f32 encum_effect, encum_effect_no_weapon;      /* GMST fMoveEncumEffect 0.3, fMoveEncumEffectNoWeapon 0.15 */
    f32 encum_weight_min, encum_weight_max;        /* GMST fMoveWeightMin 0, fMoveWeightMax 115 */
    /* Breath: base + 50 x mult seconds = breath_max (20), then damage x maximum health a second */
    f32 swim_breath_base, swim_breath_mult, swim_breath_damage; /* GMST fActorSwimBreathBase 10, Mult 0.2, Damage 0.08 */
} OskGameSettings;

/* Extended Vita rear-touchpad / PSTV DS4 button bits (non-overlapping with OSK_BTN_* 0x0001..0x8000): */
#define OSK_BTN_EXT_L3 0x0002u /* rear bottom-left / DS4 L3 (Sneak) */
#define OSK_BTN_EXT_R3 0x0004u /* rear bottom-right / DS4 R3 (View toggle) */
#define OSK_BTN_EXT_L2 0x0400u /* rear top-left / DS4 L2 (Sprint) */
#define OSK_BTN_EXT_R2 0x0800u /* rear top-right / DS4 R2 (Shout / Power) */

void osk_game_settings_defaults(OskGameSettings *s);
/* Apply a converted float GMST by editor id. Returns 1 if the name is used by the game module. */
int osk_game_settings_set_gmst(OskGameSettings *s, const char *editor_id, f32 value);
/* The names that function takes, for a loader; NULL past the end. */
const char *osk_game_settings_gmst_name(u32 i);
/* Apply a converted MOVT record (first 8 floats of SPED). */
void osk_game_settings_set_movt(OskGameSettings *s, OskMoveType type, const f32 sped[8]);

/* Runtime Skyrim.ini / SkyrimPrefs.ini overrides (loaded once at startup; zero alloc per frame). */
typedef struct OskIniOverrides {
    /* Gameplay / General / Interface */
    f32 timescale;
    int difficulty;
    s32 inventory_ask_quantity_at;   /* iInventoryAskQuantityAt (default 5) */
    int show_floating_markers;       /* bShowFloatingQuestMarkers */
    int show_compass;                /* bShowCompass */
    int dialogue_subtitles;          /* bDialogueSubtitles */
    int general_subtitles;           /* bGeneralSubtitles */
    f32 hud_opacity;                 /* fHUDOpacity */
    int always_run;                  /* bAlwaysRunByDefault */
    u32 interior_cell_buffer;        /* uInterior Cell Buffer (default 3) */
    u32 exterior_cell_buffer;        /* uExterior Cell Buffer (default 36) */
    int preemptively_unload_cells;   /* bPreemptivelyUnloadCells */
    /* Audio */
    f32 master_volume;
    f32 music_volume;
    f32 effects_volume;
    f32 voice_volume;
    f32 reverb_transition_time;      /* fReverbTransitionTime:Audio (2.0 s) */
    f32 non_highlight_speech_atten;  /* fNonHighlightSpeechAtten:Audio (-6.0 dB) */
    f32 highlight_speech_overlap;    /* fHighlightSpeechOverlap:Audio (0.5 s) */
    f32 as_fade_in_time;             /* fASFadeInTime:Audio (3.0 s) */
    f32 as_fade_out_time;            /* fASFadeOutTime:Audio (8.0 s) */
    f32 water_fade_in_sec;           /* fWaterAudioFadeInSeconds:Audio (3.0 s) */
    f32 water_fade_out_sec;          /* fWaterAudioFadeOutSeconds:Audio (5.0 s) */
    f32 menu_fade_in_time;           /* fMenuModeFadeInTime:Audio (0.5 s) */
    f32 menu_fade_out_time;          /* fMenuModeFadeOutTime:Audio (0.5 s) */
    f32 voice_duck_fade_in;          /* fNonDialogVoiceDuckingFadeIn:Audio (1.0 s) */
    f32 voice_duck_fade_out;         /* fNonDialogVoiceDuckingFadeOut:Audio (1.5 s) */
    f32 hard_landing_threshold;      /* fHardLandingDamageThreshold:Audio (500.0) */
    /* SaveGame */
    int disable_auto_save;           /* bDisableAutoSave:SaveGame */
    f32 autosave_every_x_mins;       /* fAutosaveEveryXMins:SaveGame (15.0) */
    int save_on_travel;              /* bSaveOnTravel */
    int save_on_wait;                /* bSaveOnWait */
    int save_on_rest;                /* bSaveOnRest */
    int save_on_pause;               /* bSaveOnPause */
    f32 player_health_save_on_pause_limit; /* fPlayerHealthSaveOnPauseLimit:GamePlay (0.25) */
    /* Stealth / Combat */
    f32 sneak_max_distance;          /* fSneakMaxDistance (2500.0) */
    f32 sneak_running_mult;          /* fSneakRunningMult (1.5) */
    f32 sneak_light_mult;            /* fSneakLightMult (0.33) */
    f32 combat_aim_assist;           /* fCombatAimAssist */
    /* LOD / Display */
    f32 lod_fade_actors;             /* fLODFadeOutMultActors (6.0) */
    f32 lod_fade_items;              /* fLODFadeOutMultItems (3.0) */
    f32 lod_fade_objects;            /* fLODFadeOutMultObjects (5.0) */
    f32 lod_fade_skycell;            /* fLODFadeOutMultSkyCell (1.0) */
    f32 lod_fade_percent;            /* fLODFadeOutPercent (0.6) */
    f32 lod_bound_radius_mult;       /* fLODBoundRadiusMult (3.0) */
    f32 lod_distance_mult;           /* fDistanceMultiplier (1.0) */
    f32 lod_fade_out_thresh;         /* fFadeOutThreshold (0.3) */
    f32 lod_fade_in_thresh;          /* fFadeInThreshold (0.7) */
    f32 lod_fade_in_time;            /* fFadeInTime (2.0) */
    f32 lod_fade_out_time;           /* fFadeOutTime (2.0) */
    int display_lod_land;            /* bDisplayLODLand (1) */
    int reflect_lod_land;            /* bReflectLODLand (1) */
    u32 keys_applied;
} OskIniOverrides;

void osk_ini_defaults(OskIniOverrides *ini);
/* Zero-allocation INI buffer parser. Applies overrides to gs (optional) and ini (optional). Returns # of keys applied. */
int osk_settings_parse_ini_buffer(OskGameSettings *gs, OskIniOverrides *ini, const char *text, size_t len);
/* Load optional Skyrim.ini / SkyrimPrefs.ini from disk (e.g. "ux0:data/opensk/Skyrim.ini").
 * Returns -1 if file is absent (zero cost), otherwise count of recognized overrides applied. */
int osk_settings_load_ini(OskGameSettings *gs, OskIniOverrides *ini, const char *path);
/* Global runtime INI snapshot (initialized to Skyrim LE defaults, updated by osk_settings_load_ini). */
const OskIniOverrides *osk_settings_ini(void);

#endif
