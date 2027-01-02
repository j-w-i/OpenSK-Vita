/* Environment runtime: game clock, sun/moons, time-of-day interpolation, weather selection and
 * transitions, interior lighting. Portable C11, no allocations. Main thread.
 * Models and their evidence level: docs/env/WEATHER_NOTES.md.
 *
 * Per frame:
 *     osk_env_set_position(&env, cam.x, cam.y);
 *     osk_env_update(&env, dt_seconds, &state);
 *     osk_env_apply_frame_view(&state, &frame_view);
 *
 * All colours are 0..1 in Skyrim's gamma space. Directions are unit, world space, Z up, +X east,
 * +Y north, pointing TOWARDS the body.
 */
#ifndef OSK_ENV_ENV_H
#define OSK_ENV_ENV_H

#include "common/draw.h"

#include <osk/env.h>

#ifdef __cplusplus
extern "C" {
#endif

/* T-SKY: every enabled layer of both weathers during a transition (Skyrim.esm: <= 13 per weather). */
#define OSK_ENV_MAX_CLOUDS 32
#define OSK_ENV_NONE 0xFFFFFFFFu

typedef struct OskEnvCloudState {
    u64 texture_key;
    u32 layer;           /* Skyrim layer index = draw order */
    f32 color[3];
    f32 alpha;
    f32 scroll[2];       /* accumulated uv offset, 0..1 */
    u32 incoming;        /* T-SKY: 1 = the current weather's layer (or both weathers' when they share the texture),
                            0 = the previous weather's layer fading out */
} OskEnvCloudState;

typedef struct OskEnvImageParams {
    f32 saturation, brightness, contrast;
    f32 tint_amount, tint[3];
    f32 eye_adapt_speed, eye_adapt_strength;
    f32 bloom_blur_radius, bloom_threshold, bloom_scale, receive_bloom_threshold;
    f32 white, sunlight_scale, sky_scale;
} OskEnvImageParams;

/* What the eye sees by under water: the WATR's underwater fog and imagespace (UnderwaterImageSpace for all of Skyrim's). */
typedef struct OskEnvWater {
    int active;
    u32 imagespace;
    f32 near, far, amount;
    f32 color[3];            /* before the weather's water multiplier */
} OskEnvWater;

/* Imagespace modifiers in effect (IMAD, combined by the game): each imagespace value becomes value * mult + add before
 * the grade is built, the tints of the weather and of all modifiers become one (their mean, each
 * counting by its amount; the largest amount), and the fade colour over the graded
 * colour: c = lerp(c, fade.rgb, fade.a). Neutral = all mult 1, add 0, alphas 0. */
enum { OSK_ENV_IM_SATURATION, OSK_ENV_IM_BRIGHTNESS, OSK_ENV_IM_CONTRAST, OSK_ENV_IM_SUNLIGHT, OSK_ENV_IM_SKY,
       OSK_ENV_IM_EYE_ADAPT, OSK_ENV_IM_BLOOM_SCALE, OSK_ENV_IM_COUNT };
typedef struct OskEnvImod {
    int active;
    f32 mult[OSK_ENV_IM_COUNT], add[OSK_ENV_IM_COUNT];
    f32 tint[4], tint_sum; /* rgb: each modifier's times its amount, added up; [3] the largest amount; the sum of them */
    f32 fade[4];
} OskEnvImod;

typedef struct OskEnvState {
    /* clock */
    f32 hour;                /* 0..24 */
    u32 day;                 /* GameDaysPassed (whole days) */
    f32 time_seconds;        /* real seconds accumulated by update() */
    f32 tod_weight[OSK_TOD_COUNT];
    int interior;

    /* bodies */
    f32 light_dir[3];        /* directional light: sun by day, night light by night; z >= 0 outdoors */
    f32 sun_dir[3];          /* sun disc position; below the horizon at night */
    f32 sun_visibility;      /* sun disc fade 0..1 */
    f32 sun_size, glare_size; /* tangents of half the angle their pictures cover */
    f32 masser_dir[3], secunda_dir[3];
    u32 moon_phase;          /* 0..7 (Masser) */
    u32 moons;               /* bit0 Masser, bit1 Secunda */
    f32 stars_rot[9];        /* star dome rotation, row-major (osk_env_star_rotation) */

    /* lighting */
    f32 sunlight[3];         /* directional colour, before imagespace sunlight_scale */
    f32 sun_color[3];        /* T-LIGHT: sunlight * image.sunlight_scale (Skyrim's HDR DirLightColor); the renderer's
                                OSK_F_SUN_COLOR. = sunlight with osk_env_set_legacy_lighting(env, 1) */
    f32 ambient[3];          /* mean directional ambient */
    f32 ambient_matrix[3][4];/* channel c = dot(row c, (n, 1)); shader ABI OSK_F_AMBIENT */

    /* fog */
    f32 fog_near_color[3], fog_far_color[3];
    f32 fog_near, fog_far, fog_power, fog_max;
    f32 fog_params[4];       /* near/(far-near), 1/(far-near), power, max; ABI OSK_F_FOG_PARAMS */
    f32 clip_distance;       /* interiors, 0 = none */
    f32 room_mirror[3];      /* interiors: what water mirrors, 0 = nothing */

    /* sky */
    f32 colors[OSK_WC_COUNT][3]; /* every WTHR row, blended; index with OSK_WC_* */
    int sky_visible;
    u32 cloud_count;
    OskEnvCloudState clouds[OSK_ENV_MAX_CLOUDS]; /* most opaque first; [0] and [1] use distinct
                                                    textures when possible */
    u64 sun_texture, glare_texture;
    f32 sun_glare;           /* DATA sun glare 0..1 */

    /* weather */
    u32 weather_form_id, previous_weather_form_id;
    f32 transition;          /* 0 = previous, 1 = current */
    u32 weather_flags;       /* OSK_WEATHERF_* of the current weather */
    f32 rain, snow;          /* precipitation intensity 0..1 */
    f32 thunder;             /* lightning activity 0..1 */
    f32 thunder_frequency;   /* 0 rare .. 1 constant = (255 - record byte) / 255 */
    f32 lightning_color[3];
    u32 precipitation_form_id; /* SPGD of whichever weather dominates the precipitation */
    f32 precip;              /* 0..1 particles of that SPGD: any weather with one (SovngardeClear's stardust is
                              * neither rainy nor snowy), faded like rain / snow */
    f32 wind_speed;          /* 0..1 */
    f32 wind_dir[2];         /* unit xy the wind blows towards */

    /* post */
    OskEnvImageParams image;
    f32 grade_avg_luma;      /* contrast pivot used for `grade` (CPU estimate of Skyrim's adapted scene luminance) */
    f32 grade_tone;          /* T-LIGHT: HDR tonemap gain folded into `grade` (Reinhard-white ratio at the pivot) */
    f32 grade[3][4];         /* affine colour grade rows; ABI OSK_F_GRADE */
    u32 secunda_phase;       /* 0..7: Secunda's own phase (its period is 7% longer than Masser's, half a cycle apart) */
} OskEnvState;

/* Current value of a GLOB (form id), for region weather entries conditioned on a global. */
typedef f32 (*OskEnvGlobalFn)(void *user, u32 global_form_id);

#define OSK_ENV_UNSET 0xFFFFFFFEu
typedef struct OskEnv {
    const u8 *base;
    const OskEnvHeader *hdr;
    /* clock */
    double hour;
    u32 day;
    f32 timescale;
    f32 time_seconds;
    /* location */
    u32 world;
    u32 climate;             /* index into climates, OSK_ENV_NONE */
    u32 region;              /* index into regions, OSK_ENV_NONE */
    u32 interior;            /* index into interiors, OSK_ENV_NONE */
    f32 pos[2], region_pos[2];
    int region_dirty;
    int interior_region;     /* the current interior shows the sky of its XCCM region (env->region) */
    /* weather */
    u64 seed;
    u64 rolls;               /* how often the weather was rolled: with `seed` the next one's number */
    u32 current, previous;   /* indices into weathers */
    f32 transition;
    u32 fallback;            /* weather of the climate (or from Weather.SetActive), kept while no region has a say; OSK_ENV_NONE */
    u32 override_w;          /* from Weather.SetActive / ForceActive with abOverride; OSK_ENV_NONE */
    u32 rolled;              /* the region the last roll was for (OSK_ENV_NONE = the climate), OSK_ENV_UNSET = not known */
    double since;            /* game hours at which `current` came */
    f32 fast_from;           /* Weather.SetActive's abAccelerate: how far the change was then */
    u8 fast, fresh, arrive, again; /* fast: that; fresh: no weather yet; arrive: updates left in which a change is at once; again: roll anew */
    int here[2];             /* Weather.SetActive without abOverride: no region has a say in this cell */
    int forced;              /* 1 = kept whatever happens (osk_env_force_weather) */
    f32 cloud_speed_scale;
    f32 scroll[32][2];
    int legacy_lighting;     /* T-LIGHT A/B: 1 = pre-T-LIGHT model (sun without the HDR scale, old pivot) */
    /* interior lighting per room (env/rooms.bin), eased from one room's to the next's */
    const OskEnvRoom *rooms;
    u32 room_table_count;
    u32 room;                /* room marker ref the camera is in, 0 = none */
    int room_snap;           /* the next update takes the room's lighting at once */
    f32 room_t;              /* 0..1 from room_from to the room's */
    f32 room_from[64], room_now[64]; /* RoomLight in env.c */
    f32 exposure_scale;      /* Skyrim eye adaptation exposure multiplier Avg.y / Avg.x (0 = none yet: 1) */
    f32 adapt_luma;          /* Avg.x: the slow adapted scene luminance, also the contrast pivot (0 = none yet) */
    f32 fast_luma;           /* Avg.y: the fast one */
    f32 scene_luma;          /* the last measured scene luminance before the grade */
    f32 glide_luma;          /* ... and the way to it: what the two above follow */
    u32 glide_left;          /* calls until it is there */
    f32 eye_swing;           /* osk_env_set_eye_swing */
    u32 adapt_snap;          /* osk_env_adapt_reset: measurements still taken at once */
    OskEnvImod imod;         /* osk_env_set_imod */
    OskEnvWater water;       /* osk_env_set_water */
    OskEnvGlobalFn get_global; /* osk_env_set_global_fn; NULL = GLOB-conditioned weather entries are never picked */
    void *global_user;
} OskEnv;

/* `payload` must be 8-byte aligned and stay valid while `env` is used. */
int osk_env_init(OskEnv *env, const void *payload, u32 size);

void osk_env_set_time(OskEnv *env, f32 hour, u32 day);
void osk_env_set_timescale(OskEnv *env, f32 timescale); /* game seconds per real second */
void osk_env_set_seed(OskEnv *env, u64 seed);
/* Enter a worldspace (e.g. 0x3C Tamriel). Weather is re-rolled without a transition. */
int osk_env_set_exterior(OskEnv *env, u32 world_form_id);
int osk_env_set_interior(OskEnv *env, u32 cell_form_id);
/* Optional: lighting of single rooms. `payload` must be 4-byte aligned and stay valid. */
int osk_env_init_rooms(OskEnv *env, const void *payload, u32 size);
/* The room marker (REFR form id) the camera is in, 0 = none: its lighting replaces the interior's. */
void osk_env_set_room(OskEnv *env, u32 room_ref);
/* Camera/player position, selects the weather region. */
void osk_env_set_position(OskEnv *env, f32 x, f32 y);
/* Weather.SetActive (instant 0) and ForceActive (1), by the original's own rules: an override lasts as long as any weather, a change
 * that is running is finished first, `fast` hurries that one. */
int osk_env_set_active(OskEnv *env, u32 weather_form_id, int instant, int override_w, int fast);
/* Weather.FindWeather (TESV.exe 0x4efb30): of the place's weathers with this OSK_WEATHERF_* bit (0 pleasant .. 3 snow) the rarest; 0 = none. */
u32 osk_env_weather_of(const OskEnv *env, u32 kind);
/* For tests and pictures: this one, until released. */
int osk_env_force_weather(OskEnv *env, u32 weather_form_id, int instant);
void osk_env_release_weather(OskEnv *env);
/* T-QUEST6 (Clear Skies): form id of the most likely pleasant (not cloudy / rainy / snowy) weather of the current region
 * or climate, else of any pleasant weather; 0 = none. */
u32 osk_env_clear_weather(const OskEnv *env);

/* T-LIGHT A/B (docs/env/LIGHTING.md): 0 (default) = Skyrim's HDR composition (sun * imagespace sunlight scale,
 * tonemap white, calibrated contrast pivot); 1 = the pre-T-LIGHT model. Takes effect at the next evaluate. */
void osk_env_set_legacy_lighting(OskEnv *env, int legacy);

/* Mean luminance of the lit scene before the grade, once a frame: drives Skyrim's eye adaptation (imagespace002 PS #14/#19)
 * at the eye adapt speed and strength of `drawn`. */
void osk_env_measured(OskEnv *env, const OskEnvState *drawn, f32 scene, f32 dt);
/* How far the picture's brightness swings while the eye adapts: 1 = as in Skyrim, 0 = not at all (the setting "Eye Adaptation"). */
void osk_env_set_eye_swing(OskEnv *env, f32 swing);
/* View-based scene luminance estimate fallback (when GPU framebuffer readback is unavailable, e.g. Vita3K/host):
 * estimates pre-grade scene luminance from camera pitch, sun look alignment, sky/ambient/sun and interior lights. */
void osk_env_adapt_view(OskEnv *env, const OskEnvState *drawn, f32 cam_pitch, f32 cam_sun_dot, u32 pl_count, f32 dt);
/* A new place (a load door, fast travel, a new game): the next measurements are taken as adapted at once, as Skyrim
 * clears the adapted light on a load (no flash or dimming after the fade in, MEASURED in the game). */
void osk_env_adapt_reset(OskEnv *env);

/* Advance clock, selection, transition and cloud scroll by `dt_seconds` real time, then evaluate. */
void osk_env_update(OskEnv *env, f32 dt_seconds, OskEnvState *out);
/* Fill `out` for the current state without advancing anything. */
void osk_env_evaluate(const OskEnv *env, OskEnvState *out);
/* Writes sun_dir, sun_color, ambient_color, fog_color, fog_near/far, time_of_day, time_seconds. */
/* The imagespace modifiers in effect from the next update on (NULL = none). */
void osk_env_set_imod(OskEnv *env, const OskEnvImod *m);
/* The eye is under water of this kind from the next update on (NULL = it is not). */
void osk_env_set_water(OskEnv *env, const OskEnvWater *w);
void osk_env_apply_frame_view(const OskEnvState *s, OskFrameView *v);

/* ---- building blocks (exposed for tools and tests) ---- */
const OskEnvWeather *osk_env_find_weather(const OskEnv *env, u32 form_id);
const OskEnvClimate *osk_env_current_climate(const OskEnv *env);
/* Blend weights of the four time-of-day columns; they sum to 1 and are continuous in `hour`. */
void osk_env_tod_weights(const OskEnvClimate *c, f32 hour, f32 out[OSK_TOD_COUNT]);
/* Rotation of the star dome (meshes/sky/stars.nif) at `hour`, row-major, world = M * mesh. */
void osk_env_star_rotation(f32 hour, f32 out[9]);
/* 0 at night, 1 in full day, ramping across the sunrise and sunset windows (fog distances). */
f32 osk_env_day_factor(const OskEnvClimate *c, f32 hour);
/* T-SKY: indices into s->clouds in Skyrim draw order (layer ascending; within a layer the outgoing weather's entry
 * first). Returns the count (= s->cloud_count). */
u32 osk_env_cloud_draw_order(const OskEnvState *s, u8 out[OSK_ENV_MAX_CLOUDS]);
/* Weighted pick over `count` entries using `random`; returns a weather index or OSK_ENV_NONE. */
u32 osk_env_pick(const OskEnvChance *list, u32 count, u64 random);
/* As osk_env_pick; entries with a GLOB take the global's value (get_global) as their chance (NULL: skipped). */
u32 osk_env_pick_ex(const OskEnvChance *list, u32 count, u64 random, OskEnvGlobalFn get_global, void *user);
/* Installs the GLOB value source used by weather selection (quest globals). */
void osk_env_set_global_fn(OskEnv *env, OskEnvGlobalFn fn, void *user);

#ifdef __cplusplus
}
#endif

#endif
