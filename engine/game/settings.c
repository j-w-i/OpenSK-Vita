/* Defaults. Source tags:
 *   [ESM]  read from the user's Skyrim.esm (LE) while writing this module (2026-12-08)
 *   [INI]  setting name confirmed in TESV.exe; the default VALUE is from community INI docs
 *          (recalled, not verified against the game)
 *   [ASSUMED] no record found; chosen to feel like Skyrim, needs calibration */
#include "game/settings.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "game/collision.h"
#include "game/game_math.h"

void osk_game_settings_defaults(OskGameSettings *s) {
    memset(s, 0, sizeof(*s));
    /* [ESM] MOVT SPED: L walk/run, R walk/run, F walk/run, B walk/run */
    s->move[OSK_MOVE_DEFAULT] = (OskMoveSpeeds){ 80.09f, 370, 79.75f, 370, 80.1f, 370, 71.93f, 205.25f };
    s->move[OSK_MOVE_SPRINT] = (OskMoveSpeeds){ 0, 0, 0, 0, 500, 500, 270.84f, 270.84f };
    s->move[OSK_MOVE_SNEAK] = (OskMoveSpeeds){ 41.44f, 200, 41.44f, 200, 47.2f, 222, 43.38f, 150 };
    s->move[OSK_MOVE_SWIM] = s->move[OSK_MOVE_DEFAULT]; /* (the same numbers in NPC_Swimming_MT) */
    s->move[OSK_MOVE_1H] = (OskMoveSpeeds){ 80.09f, 370, 79.75f, 370, 80.1f, 370, 45.45f, 205.25f };
    s->move[OSK_MOVE_MAGIC] = (OskMoveSpeeds){ 80.09f, 370, 79.75f, 370, 80.1f, 370, 71.93f, 170.84f };
    s->move[OSK_MOVE_ATTACK] = (OskMoveSpeeds){ 80.09f, 288, 79.75f, 288, 80.1f, 288, 71.93f, 205.25f };
    s->move[OSK_MOVE_ATTACK_2H] = (OskMoveSpeeds){ 87.71f, 134.94f, 87.71f, 134.94f, 75.78f, 180.31f, 75.43f, 104.72f };
    s->move[OSK_MOVE_BOW] = (OskMoveSpeeds){ 76.81f, 115, 74.89f, 115, 120, 135, 65.11f, 98 };
    s->move[OSK_MOVE_BOW_RANGER] = (OskMoveSpeeds){ 76.81f, 370, 74.89f, 370, 120, 370, 65.11f, 205.25f };
    s->move[OSK_MOVE_BLOCK] = (OskMoveSpeeds){ 81, 81, 81, 81, 81, 81, 71, 71 };
    s->move[OSK_MOVE_BLOCK_RUNNER] = (OskMoveSpeeds){ 81, 370, 81, 370, 81, 370, 71, 205.25f };
    s->speed_mult = 1.0f;
    s->walk_tilt = 0.65f;        /* [ASSUMED] */
    s->stick_deadzone = 0.2f;    /* [ASSUMED] */
    s->ground_accel = 2200.0f;   /* [ASSUMED] */
    s->ground_decel = 2800.0f;   /* [ASSUMED] */
    s->air_accel = 300.0f;       /* [ASSUMED] */

    s->jump_height = 76.0f;      /* [ESM] GMST fJumpHeightMin */
    s->gravity = 686.7f;         /* 9.81 m/s^2 at 70 units/m (unified across player, physics, ragdoll) */
    s->fall_gravity_mult = 1.35f;/* [ESM] GMST fInAirFallingCharGravityMult */
    s->jump_delay = 0.75f;       /* [EXE] fJumpAnimDelay:HAVOK */
    s->unsupport_cast_length = 70.0f; /* [EXE] fUnsupportCastLength:HAVOK (1.0 Havok unit = 70 game units) */
    s->unsupported_grav_mult = 4.0f;  /* [EXE] fUnsupportedGravMult:HAVOK */
    s->max_fall_speed = 3000.0f; /* [ASSUMED] */
    s->fall_damage_min = 600.0f; /* [ESM] GMST fJumpFallHeightMin */

    s->radius = 24.0f;           /* [ASSUMED] */
    s->height = 128.0f;          /* [ASSUMED] adult NPC height; RACE height scale is applied on top */
    s->sneak_height = 90.0f;     /* [ASSUMED] */
    s->eye_height = 118.0f;      /* [ASSUMED] */
    s->sneak_eye_height = 80.0f; /* [ASSUMED] */
    s->step_height = 32.0f;      /* [ASSUMED] */
    s->max_slope = GM_DEG(47.0f);/* measured in the original: hillsides of 46.8 degrees are run up at full speed, one of 47.6 not at all (short
                                  * steeper faces: bump_hit in player.c) */
    s->skin = 0.5f;

    s->swim_depth = OSK_SWIM_SHARE * 128.0f;
    s->swim_rise_speed = 80.0f;  /* [ASSUMED] */
    s->breath_max = 20.0f;       /* Skyrim LE underwater breath before drowning */
    s->swim_breath_base = 10.f, s->swim_breath_mult = 0.2f, s->swim_breath_damage = 0.08f;
    s->encum_effect = 0.3f, s->encum_effect_no_weapon = 0.15f;
    s->encum_weight_min = 0.f, s->encum_weight_max = 115.f;
    s->drown_dps = 15.0f;        /* underwater drowning damage per second */

    s->fov_4_3 = GM_DEG(65.0f);  /* [INI] fDefaultWorldFOV:Display */
    s->fov_1st_4_3 = 0.0f;       /* 0 => inherit fov_4_3; set explicitly for distinct 1st-person FOV */
    s->vanity_delay = 120.0f;    /* [INI] fAutoVanityModeDelay:Camera */
    s->vanity_speed = 0.25f;     /* vanity orbit rad/s */
    s->aspect = 960.0f / 544.0f;
    s->z_near = 15.0f;           /* [INI] fNearDistance:Display */
    s->z_far = 131072.0f;        /* [ASSUMED] 32 cells; needs a 24-bit or float depth buffer */
    s->shoulder_x = 30.0f;       /* [INI] fOverShoulderPosX:Camera */
    s->shoulder_z = -10.0f;      /* [INI] fOverShoulderPosZ:Camera */
    s->combat_x = 0.0f;          /* [EXE] fOverShoulderCombatPosX:Camera */
    s->combat_y = -100.0f;       /* [EXE] fOverShoulderCombatAddY:Camera */
    s->combat_z = 20.0f;         /* [EXE] fOverShoulderCombatPosZ:Camera */
    s->dolly_speed = 3.0f;       /* [EXE] fShoulderDollySpeed:Camera */
    s->pitch_zoom_out = 100.0f;  /* [EXE] fPitchZoomOutMaxDist:Camera */
    s->third_dist_default = 155.0f; /* [EXE] fVanityModeMinDist:Camera */
    s->third_dist_min = 66.0f;      /* [EXE] ... and fMinCurrentZoom -0.2 of the way to the farthest */
    s->third_dist_max = 600.0f;     /* [INI] fVanityModeMaxDist:Camera */
    s->camera_radius = 14.0f;
    s->actor_fade_limit = 30.0f;   /* [EXE] fActorFadeOutLimit:Camera */
    s->actor_fade_sitting = 45.0f; /* [EXE] fCameraCasterFadeSittingRadius:HAVOK */
    s->camera_ease_out = 3.0f;
    s->step_smooth_rate = 14.0f;
    s->zoom_speed = 300.0f;
    s->look_speed_x = GM_DEG(180.0f);
    s->look_speed_y = GM_DEG(120.0f);
    s->look_response = 1.6f;
    s->pitch_limit = GM_DEG(89.0f);
    s->free_speed = 1000.0f;
    s->free_fast_mult = 5.0f;
    s->activate_length = 180.0f; /* [INI] fActivatePickLength:Interface */
    s->invert_y = 0;
    s->stick_y_down_positive = 1;

    s->btn_jump = 0x1000;                      /* triangle */
    s->btn_sprint = 0x0100 | OSK_BTN_EXT_L2;   /* L or rear top-left / DS4 L2 */
    s->btn_sneak = 0x0040 | OSK_BTN_EXT_L3;    /* d-pad down or rear bottom-left / DS4 L3 */
    s->btn_walk = 0;
    s->btn_view = 0x0001 | OSK_BTN_EXT_R3;     /* select or rear bottom-right / DS4 R3 */
    s->btn_zoom_in = s->btn_zoom_out = 0;      /* none: the view button held + right stick (d-pad up opens Favorites) */
    s->btn_free_up = 0x0200;                   /* R */
    s->btn_free_down = 0x0100;                 /* L */
    s->btn_free_fast = 0x4000;                 /* cross */
    s->btn_attack = 0x0200;                    /* R */
    s->btn_block = 0x0100;                     /* L */
    s->btn_ready = 0x8000;                     /* square (Draw/Sheathe) */
    s->btn_shout = OSK_BTN_EXT_R2;             /* rear top-right / DS4 R2 (dedicated Shout) */
}

int osk_game_settings_set_gmst(OskGameSettings *s, const char *editor_id, f32 value) {
    if (!editor_id || !isfinite(value) || value < 0.0f) return 0;
    const struct { const char *name; f32 *to; } zero_ok[] = { /* 0 is a value like any other here */
        {"fMoveEncumEffect", &s->encum_effect}, {"fMoveEncumEffectNoWeapon", &s->encum_effect_no_weapon},
        {"fMoveWeightMin", &s->encum_weight_min}, {"fMoveWeightMax", &s->encum_weight_max},
        {"fActorSwimBreathBase", &s->swim_breath_base}, {"fActorSwimBreathMult", &s->swim_breath_mult},
        {"fActorSwimBreathDamage", &s->swim_breath_damage},
    };
    for (unsigned i = 0; i < sizeof zero_ok / sizeof zero_ok[0]; i++)
        if (!strcmp(editor_id, zero_ok[i].name)) {
            *zero_ok[i].to = value;
            s->breath_max = s->swim_breath_base + OSK_SWIM_BREATH_POINTS * s->swim_breath_mult;
            return 1;
        }
    if (value == 0.0f) return 0;
    if (strcmp(editor_id, "fJumpHeightMin") == 0) { s->jump_height = value; return 1; }
    if (strcmp(editor_id, "fJumpFallHeightMin") == 0) { s->fall_damage_min = value; return 1; }
    if (strcmp(editor_id, "fInAirFallingCharGravityMult") == 0) { s->fall_gravity_mult = value; return 1; }
    if (strcmp(editor_id, "fAutoVanityModeDelay") == 0) { s->vanity_delay = value; return 1; }
    return 0;
}

const char *osk_game_settings_gmst_name(u32 i) {
    static const char *const k[] = {"fJumpHeightMin", "fJumpFallHeightMin", "fInAirFallingCharGravityMult", "fAutoVanityModeDelay",
                                    "fMoveEncumEffect", "fMoveEncumEffectNoWeapon", "fMoveWeightMin", "fMoveWeightMax",
                                    "fActorSwimBreathBase", "fActorSwimBreathMult", "fActorSwimBreathDamage"};
    return i < sizeof k / sizeof k[0] ? k[i] : NULL;
}

void osk_game_settings_set_movt(OskGameSettings *s, OskMoveType type, const f32 sped[8]) {
    if ((unsigned)type >= OSK_MOVE_TYPE_COUNT) return;
    memcpy(&s->move[type], sped, 8 * sizeof(f32));
}
u32 osk_game_settings_movt_form(OskMoveType type) {
    static const u32 k[OSK_MOVE_TYPE_COUNT] = {0x03580Du, 0x034D9Cu, 0x03580Bu, 0x036D42u, 0x069CD8u, 0x069CDBu,
                                               0x0A0BC2u, 0x0CEDFCu, 0x03580Cu, 0x0EF542u, 0x035B4Cu, 0x0EF541u};
    return (unsigned)type < OSK_MOVE_TYPE_COUNT ? k[type] : 0;
}

/* ------------------------------------------------------------------ Runtime Skyrim.ini / SkyrimPrefs.ini parser */
static OskIniOverrides g_ini;
static int g_ini_inited;

void osk_ini_defaults(OskIniOverrides *ini) {
    if (!ini) return;
    memset(ini, 0, sizeof *ini);
    /* Defaults verified against Skyrim LE TESV.exe / exe_defaults.json / Skyrim.esm */
    ini->timescale = 20.0f;
    ini->difficulty = 2; /* Adept */
    ini->inventory_ask_quantity_at = 5;
    ini->show_floating_markers = 1;
    ini->show_compass = 1;
    ini->dialogue_subtitles = 0;
    ini->general_subtitles = 0;
    ini->hud_opacity = 1.0f;
    ini->always_run = 1;
    ini->interior_cell_buffer = 3;
    ini->exterior_cell_buffer = 36;
    ini->preemptively_unload_cells = 0;

    ini->master_volume = 1.0f;
    ini->music_volume = 0.8f;
    ini->effects_volume = 1.0f;
    ini->voice_volume = 1.0f;
    ini->reverb_transition_time = 2.0f;
    ini->non_highlight_speech_atten = -6.0f;
    ini->highlight_speech_overlap = 0.5f;
    ini->as_fade_in_time = 3.0f;
    ini->as_fade_out_time = 8.0f;
    ini->water_fade_in_sec = 3.0f;
    ini->water_fade_out_sec = 5.0f;
    ini->menu_fade_in_time = 0.5f;
    ini->menu_fade_out_time = 0.5f;
    ini->voice_duck_fade_in = 1.0f;
    ini->voice_duck_fade_out = 1.5f;
    ini->hard_landing_threshold = 500.0f;

    ini->disable_auto_save = 0;
    ini->autosave_every_x_mins = 15.0f;
    ini->save_on_travel = 1;
    ini->save_on_wait = 1;
    ini->save_on_rest = 1;
    ini->save_on_pause = 1;
    ini->player_health_save_on_pause_limit = 0.25f; /* TESV.exe */

    ini->sneak_max_distance = 2500.0f;
    ini->sneak_running_mult = 1.5f;
    ini->sneak_light_mult = 0.33f;
    ini->combat_aim_assist = 0.0f;

    ini->lod_fade_actors = 6.0f;
    ini->lod_fade_items = 3.0f;
    ini->lod_fade_objects = 5.0f;
    ini->lod_fade_skycell = 1.0f;
    ini->lod_fade_percent = 0.6f;
    ini->lod_bound_radius_mult = 3.0f;
    ini->lod_distance_mult = 1.0f;
    ini->lod_fade_out_thresh = 0.3f;
    ini->lod_fade_in_thresh = 0.7f;
    ini->lod_fade_in_time = 2.0f;
    ini->lod_fade_out_time = 2.0f;
    ini->display_lod_land = 1;
    ini->reflect_lod_land = 1;
}

const OskIniOverrides *osk_settings_ini(void) {
    if (!g_ini_inited) {
        osk_ini_defaults(&g_ini);
        g_ini_inited = 1;
    }
    return &g_ini;
}

static char *trim_span(char *s) {
    while (*s && isspace((unsigned char)*s)) s++;
    size_t n = strlen(s);
    while (n > 0 && isspace((unsigned char)s[n - 1])) s[--n] = '\0';
    return s;
}

static int parse_bool_val(const char *v) {
    if (!v || !*v) return 0;
    if (!strcasecmp(v, "true") || !strcasecmp(v, "yes") || !strcasecmp(v, "on")) return 1;
    if (!strcasecmp(v, "false") || !strcasecmp(v, "no") || !strcasecmp(v, "off")) return 0;
    return atoi(v) != 0;
}

static int apply_ini_kv(OskGameSettings *gs, OskIniOverrides *ini, const char *sec, const char *key, const char *val) {
    (void)sec;
    f32 fv = (f32)strtod(val, NULL);
    int iv = atoi(val);
    int bv = parse_bool_val(val);
    int hit = 0;

    /* Camera & Display -> OskGameSettings */
    if (!strcasecmp(key, "fDefaultWorldFOV")) {
        if (gs && fv >= 30.0f && fv <= 120.0f) gs->fov_4_3 = GM_DEG(fv);
        hit = 1;
    } else if (!strcasecmp(key, "fDefault1stPersonFOV")) {
        if (gs && fv >= 30.0f && fv <= 120.0f) gs->fov_1st_4_3 = GM_DEG(fv);
        hit = 1;
    } else if (!strcasecmp(key, "fNearDistance")) {
        if (gs && fv >= 1.0f && fv <= 100.0f) gs->z_near = fv;
        hit = 1;
    } else if (!strcasecmp(key, "fOverShoulderPosX")) {
        if (gs) gs->shoulder_x = fv;
        hit = 1;
    } else if (!strcasecmp(key, "fOverShoulderPosZ")) {
        if (gs) gs->shoulder_z = fv;
        hit = 1;
    } else if (!strcasecmp(key, "fOverShoulderCombatPosX")) {
        if (gs) gs->combat_x = fv;
        hit = 1;
    } else if (!strcasecmp(key, "fOverShoulderCombatAddY")) {
        if (gs) gs->combat_y = fv;
        hit = 1;
    } else if (!strcasecmp(key, "fOverShoulderCombatPosZ")) {
        if (gs) gs->combat_z = fv;
        hit = 1;
    } else if (!strcasecmp(key, "fPitchZoomOutMaxDist")) {
        if (gs && fv >= 0.0f) gs->pitch_zoom_out = fv;
        hit = 1;
    } else if (!strcasecmp(key, "fVanityModeMaxDist")) {
        if (gs && fv > 80.0f) gs->third_dist_max = fv;
        hit = 1;
    } else if (!strcasecmp(key, "fAutoVanityModeDelay")) {
        if (gs && fv >= 0.0f) gs->vanity_delay = fv;
        hit = 1;
    } else if (!strcasecmp(key, "fActorFadeOutLimit")) {
        if (gs && fv >= 0.0f) gs->actor_fade_limit = fv;
        hit = 1;
    } else if (!strcasecmp(key, "fCameraCasterFadeSittingRadius")) {
        if (gs && fv >= 0.0f) gs->actor_fade_sitting = fv;
        hit = 1;
    } else if (!strcasecmp(key, "fActivatePickLength")) {
        if (gs && fv >= 20.0f) gs->activate_length = fv;
        hit = 1;
    } else if (!strcasecmp(key, "fJumpAnimDelay")) {
        if (gs && fv >= 0.0f) gs->jump_delay = fv;
        hit = 1;
    } else if (!strcasecmp(key, "fUnsupportCastLength")) {
        if (gs && fv >= 0.0f) gs->unsupport_cast_length = fv;
        hit = 1;
    } else if (!strcasecmp(key, "fUnsupportedGravMult")) {
        if (gs && fv >= 0.5f) gs->unsupported_grav_mult = fv;
        hit = 1;
    }
    /* Controls */
    else if (!strcasecmp(key, "bInvertYValues")) {
        if (gs) gs->invert_y = (u8)bv;
        hit = 1;
    } else if (!strcasecmp(key, "fMouseHeadingSensitivity") || !strcasecmp(key, "fLookSensitivity")) {
        if (gs && fv > 0.001f) {
            f32 scale = fv > 0.2f ? fv : (fv / 0.0125f);
            if (scale < 0.2f) scale = 0.2f;
            if (scale > 4.0f) scale = 4.0f;
            gs->look_speed_x = GM_DEG(180.0f) * scale;
            gs->look_speed_y = GM_DEG(120.0f) * scale;
        }
        hit = 1;
    } else if (!strcasecmp(key, "fStickDeadzone")) {
        if (gs && fv >= 0.02f && fv <= 0.6f) gs->stick_deadzone = fv;
        hit = 1;
    } else if (!strcasecmp(key, "bAlwaysRunByDefault")) {
        if (ini) ini->always_run = bv;
        hit = 1;
    }
    /* General / Gameplay / Interface */
    else if (!strcasecmp(key, "fTimescale")) { if (ini && fv >= 0.0f) ini->timescale = fv; hit = 1; }
    else if (!strcasecmp(key, "iDifficulty")) { if (ini) ini->difficulty = iv < 0 ? 0 : iv > 5 ? 5 : iv; hit = 1; }
    else if (!strcasecmp(key, "iInventoryAskQuantityAt")) { if (ini && iv >= 1) ini->inventory_ask_quantity_at = iv; hit = 1; }
    else if (!strcasecmp(key, "bShowFloatingQuestMarkers")) { if (ini) ini->show_floating_markers = bv; hit = 1; }
    else if (!strcasecmp(key, "bShowCompass")) { if (ini) ini->show_compass = bv; hit = 1; }
    else if (!strcasecmp(key, "bDialogueSubtitles")) { if (ini) ini->dialogue_subtitles = bv; hit = 1; }
    else if (!strcasecmp(key, "bGeneralSubtitles")) { if (ini) ini->general_subtitles = bv; hit = 1; }
    else if (!strcasecmp(key, "fHUDOpacity")) { if (ini) ini->hud_opacity = fv < 0.f ? 0.f : fv > 1.f ? 1.f : fv; hit = 1; }
    else if (!strcasecmp(key, "uInterior Cell Buffer")) { if (ini && iv >= 0) ini->interior_cell_buffer = (u32)iv; hit = 1; }
    else if (!strcasecmp(key, "uExterior Cell Buffer")) { if (ini && iv >= 0) ini->exterior_cell_buffer = (u32)iv; hit = 1; }
    else if (!strcasecmp(key, "bPreemptivelyUnloadCells")) { if (ini) ini->preemptively_unload_cells = bv; hit = 1; }
    /* Audio */
    else if (!strcasecmp(key, "fAudioMasterVolume") || !strcasecmp(key, "fMasterVolume")) { if (ini) ini->master_volume = fv < 0.f ? 0.f : fv > 1.f ? 1.f : fv; hit = 1; }
    else if (!strcasecmp(key, "fMusicVolume")) { if (ini) ini->music_volume = fv < 0.f ? 0.f : fv > 1.f ? 1.f : fv; hit = 1; }
    else if (!strcasecmp(key, "fEffectsVolume")) { if (ini) ini->effects_volume = fv < 0.f ? 0.f : fv > 1.f ? 1.f : fv; hit = 1; }
    else if (!strcasecmp(key, "fVoiceVolume")) { if (ini) ini->voice_volume = fv < 0.f ? 0.f : fv > 1.f ? 1.f : fv; hit = 1; }
    else if (!strcasecmp(key, "fReverbTransitionTime")) { if (ini && fv >= 0.f) ini->reverb_transition_time = fv; hit = 1; }
    else if (!strcasecmp(key, "fNonHighlightSpeechAtten")) { if (ini) ini->non_highlight_speech_atten = fv; hit = 1; }
    else if (!strcasecmp(key, "fHighlightSpeechOverlap")) { if (ini && fv >= 0.f) ini->highlight_speech_overlap = fv; hit = 1; }
    else if (!strcasecmp(key, "fASFadeInTime")) { if (ini && fv >= 0.f) ini->as_fade_in_time = fv; hit = 1; }
    else if (!strcasecmp(key, "fASFadeOutTime")) { if (ini && fv >= 0.f) ini->as_fade_out_time = fv; hit = 1; }
    else if (!strcasecmp(key, "fWaterAudioFadeInSeconds")) { if (ini && fv >= 0.f) ini->water_fade_in_sec = fv; hit = 1; }
    else if (!strcasecmp(key, "fWaterAudioFadeOutSeconds")) { if (ini && fv >= 0.f) ini->water_fade_out_sec = fv; hit = 1; }
    else if (!strcasecmp(key, "fMenuModeFadeInTime")) { if (ini && fv >= 0.f) ini->menu_fade_in_time = fv; hit = 1; }
    else if (!strcasecmp(key, "fMenuModeFadeOutTime")) { if (ini && fv >= 0.f) ini->menu_fade_out_time = fv; hit = 1; }
    else if (!strcasecmp(key, "fNonDialogVoiceDuckingFadeIn")) { if (ini && fv >= 0.f) ini->voice_duck_fade_in = fv; hit = 1; }
    else if (!strcasecmp(key, "fNonDialogVoiceDuckingFadeOut")) { if (ini && fv >= 0.f) ini->voice_duck_fade_out = fv; hit = 1; }
    else if (!strcasecmp(key, "fHardLandingDamageThreshold")) { if (ini && fv > 0.f) ini->hard_landing_threshold = fv; hit = 1; }
    /* SaveGame */
    else if (!strcasecmp(key, "bDisableAutoSave")) { if (ini) ini->disable_auto_save = bv; hit = 1; }
    else if (!strcasecmp(key, "fAutosaveEveryXMins")) { if (ini && fv >= 0.f) ini->autosave_every_x_mins = fv; hit = 1; }
    else if (!strcasecmp(key, "bSaveOnTravel")) { if (ini) ini->save_on_travel = bv; hit = 1; }
    else if (!strcasecmp(key, "bSaveOnWait")) { if (ini) ini->save_on_wait = bv; hit = 1; }
    else if (!strcasecmp(key, "bSaveOnRest")) { if (ini) ini->save_on_rest = bv; hit = 1; }
    else if (!strcasecmp(key, "bSaveOnPause")) { if (ini) ini->save_on_pause = bv; hit = 1; }
    else if (!strcasecmp(key, "fPlayerHealthSaveOnPauseLimit")) { if (ini) ini->player_health_save_on_pause_limit = fv; hit = 1; }
    /* Stealth / Combat */
    else if (!strcasecmp(key, "fSneakMaxDistance")) { if (ini && fv > 0.f) ini->sneak_max_distance = fv; hit = 1; }
    else if (!strcasecmp(key, "fSneakRunningMult")) { if (ini && fv > 0.f) ini->sneak_running_mult = fv; hit = 1; }
    else if (!strcasecmp(key, "fSneakLightMult")) { if (ini && fv >= 0.f) ini->sneak_light_mult = fv; hit = 1; }
    else if (!strcasecmp(key, "fCombatAimAssist")) { if (ini && fv >= 0.f) ini->combat_aim_assist = fv; hit = 1; }
    /* LOD / Display */
    else if (!strcasecmp(key, "fLODFadeOutMultActors")) { if (ini && fv >= 0.f) ini->lod_fade_actors = fv; hit = 1; }
    else if (!strcasecmp(key, "fLODFadeOutMultItems")) { if (ini && fv >= 0.f) ini->lod_fade_items = fv; hit = 1; }
    else if (!strcasecmp(key, "fLODFadeOutMultObjects")) { if (ini && fv >= 0.f) ini->lod_fade_objects = fv; hit = 1; }
    else if (!strcasecmp(key, "fLODFadeOutMultSkyCell")) { if (ini && fv >= 0.f) ini->lod_fade_skycell = fv; hit = 1; }
    else if (!strcasecmp(key, "fLODFadeOutPercent")) { if (ini && fv >= 0.f) ini->lod_fade_percent = fv; hit = 1; }
    else if (!strcasecmp(key, "fLODBoundRadiusMult")) { if (ini && fv > 0.f) ini->lod_bound_radius_mult = fv; hit = 1; }
    else if (!strcasecmp(key, "fDistanceMultiplier")) { if (ini && fv > 0.f) ini->lod_distance_mult = fv; hit = 1; }
    else if (!strcasecmp(key, "fFadeOutThreshold")) { if (ini && fv >= 0.f) ini->lod_fade_out_thresh = fv; hit = 1; }
    else if (!strcasecmp(key, "fFadeInThreshold")) { if (ini && fv >= 0.f) ini->lod_fade_in_thresh = fv; hit = 1; }
    else if (!strcasecmp(key, "fFadeInTime")) { if (ini && fv >= 0.f) ini->lod_fade_in_time = fv; hit = 1; }
    else if (!strcasecmp(key, "fFadeOutTime")) { if (ini && fv >= 0.f) ini->lod_fade_out_time = fv; hit = 1; }
    else if (!strcasecmp(key, "bDisplayLODLand")) { if (ini) ini->display_lod_land = bv; hit = 1; }
    else if (!strcasecmp(key, "bReflectLODLand")) { if (ini) ini->reflect_lod_land = bv; hit = 1; }

    if (hit && ini) ini->keys_applied++;
    return hit;
}

int osk_settings_parse_ini_buffer(OskGameSettings *gs, OskIniOverrides *ini, const char *text, size_t len) {
    if (!text || !len) return 0;
    if (!g_ini_inited) {
        osk_ini_defaults(&g_ini);
        g_ini_inited = 1;
    }
    OskIniOverrides *dst_ini = ini ? ini : &g_ini;
    char section[64] = "";
    char line[256];
    int applied = 0;
    size_t pos = 0;
    while (pos < len) {
        size_t n = 0;
        while (pos < len && text[pos] != '\n' && text[pos] != '\r') {
            if (n + 1 < sizeof line) line[n++] = text[pos];
            pos++;
        }
        while (pos < len && (text[pos] == '\n' || text[pos] == '\r')) pos++;
        line[n] = '\0';
        /* Strip UTF-8 BOM on first line if present */
        char *p = line;
        if ((u8)p[0] == 0xEF && (u8)p[1] == 0xBB && (u8)p[2] == 0xBF) p += 3;
        /* Strip trailing inline comments starting with ';' or '#' */
        for (char *c = p; *c; c++) {
            if (*c == ';' || *c == '#') { *c = '\0'; break; }
        }
        p = trim_span(p);
        if (!*p) continue;
        if (*p == '[') {
            char *rb = strchr(p + 1, ']');
            if (rb) {
                *rb = '\0';
                snprintf(section, sizeof section, "%s", trim_span(p + 1));
            }
            continue;
        }
        char *eq = strchr(p, '=');
        if (!eq) continue;
        *eq = '\0';
        char *k = trim_span(p);
        char *v = trim_span(eq + 1);
        if (!*k) continue;
        applied += apply_ini_kv(gs, dst_ini, section, k, v);
    }
    if (ini) g_ini = *ini;
    return applied;
}

int osk_settings_load_ini(OskGameSettings *gs, OskIniOverrides *ini, const char *path) {
    if (!path || !path[0]) return -1;
    FILE *f = fopen(path, "rb");
    if (!f) return -1; /* optional file absent: zero cost */
    if (!g_ini_inited) {
        osk_ini_defaults(&g_ini);
        g_ini_inited = 1;
    }
    char buf[4096];
    char line[256];
    char section[64] = "";
    OskIniOverrides *dst_ini = ini ? ini : &g_ini;
    int applied = 0;
    size_t lpos = 0;
    for (;;) {
        size_t got = fread(buf, 1, sizeof buf, f);
        if (!got) break;
        for (size_t i = 0; i < got; i++) {
            char ch = buf[i];
            if (ch == '\n' || ch == '\r') {
                if (lpos > 0) {
                    line[lpos] = '\0';
                    lpos = 0;
                    char *p = line;
                    if ((u8)p[0] == 0xEF && (u8)p[1] == 0xBB && (u8)p[2] == 0xBF) p += 3;
                    for (char *c = p; *c; c++) if (*c == ';' || *c == '#') { *c = '\0'; break; }
                    p = trim_span(p);
                    if (*p == '[') {
                        char *rb = strchr(p + 1, ']');
                        if (rb) { *rb = '\0'; snprintf(section, sizeof section, "%s", trim_span(p + 1)); }
                    } else if (*p) {
                        char *eq = strchr(p, '=');
                        if (eq) {
                            *eq = '\0';
                            char *k = trim_span(p), *v = trim_span(eq + 1);
                            if (*k) applied += apply_ini_kv(gs, dst_ini, section, k, v);
                        }
                    }
                }
            } else if (lpos + 1 < sizeof line) {
                line[lpos++] = ch;
            }
        }
    }
    if (lpos > 0) {
        line[lpos] = '\0';
        char *p = line;
        for (char *c = p; *c; c++) if (*c == ';' || *c == '#') { *c = '\0'; break; }
        p = trim_span(p);
        char *eq = strchr(p, '=');
        if (eq) {
            *eq = '\0';
            char *k = trim_span(p), *v = trim_span(eq + 1);
            if (*k) applied += apply_ini_kv(gs, dst_ini, section, k, v);
        }
    }
    fclose(f);
    if (ini) g_ini = *ini;
    return applied;
}
