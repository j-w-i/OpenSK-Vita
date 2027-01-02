/* Soundscape: Skyrim-style music sequencing, region + weather ambience, positional emitters from cell
 * data and player footsteps, driven by the OSSC table in soundscape.osk (shared/include/osk/soundscape.h).
 * Main thread only, on top of the audio API (audio.h). No allocation after init (the table lives in the
 * audio heap).
 *
 * Integration: one call per frame after osk_audio_update(); the first call mounts
 * <data_root>soundscape.osk and loads the table (a missing pak disables the soundscape, logged once).
 * Models and evidence levels: docs/audio/SOUNDSCAPE.md.
 */
#ifndef OSK_AUDIO_SOUNDSCAPE_H
#define OSK_AUDIO_SOUNDSCAPE_H

#include <osk/soundscape.h>
#include "audio/audio.h"

struct OskEnvState;

/* Footstep armor weight categories (bare / light / heavy armor). */
enum { OSK_FOOT_BARE = 0, OSK_FOOT_LIGHT = 1, OSK_FOOT_HEAVY = 2 };

/* Combat music variants for the MUSC priority stack (0 = default MUSCombat when in_combat != 0). */
enum {
    OSK_COMBAT_MUS_NONE = 0,
    OSK_COMBAT_MUS_NORMAL = 1,
    OSK_COMBAT_MUS_BOSS = 2,
    OSK_COMBAT_MUS_DRAGON = 3,
    OSK_COMBAT_MUS_CIVILWAR = 4
};

/* Multi-point water ambient emitter sample (WATR SNAM proximity driver). */
typedef struct OskWaterAudioPoint {
    f32 pos[3];
    f32 radius;       /* attenuation falloff radius in Skyrim units (0 = default 1536) */
    u32 water_form_id;/* WATR form_id (0 = use current cell's XCWT or default water) */
} OskWaterAudioPoint;

typedef struct OskSoundscapeInput {
    const char *data_root;            /* first call only: directory holding soundscape.osk ("" = cwd) */
    f32 dt;                           /* real seconds since the previous call */
    const OskAudioListener *listener; /* required */
    u32 world_form_id;                /* exterior worldspace, 0 = interior */
    u32 interior_cell;                /* CELL form id when world_form_id == 0 */
    const struct OskEnvState *env;    /* hour, weather, transition, thunder; NULL = `hour`, clear weather */
    f32 hour;                         /* used when env == NULL */
    f32 player_pos[3];                /* feet */
    f32 player_vel[3];
    u8 player_active;                 /* 0 = no player (free camera): no footsteps */
    u8 grounded, sneaking, sprinting;
    u8 in_combat;
    u8 armor_weight;                  /* OSK_FOOT_BARE / LIGHT / HEAVY */
    u8 combat_music_kind;             /* OSK_COMBAT_MUS_* (0 = normal when in_combat) */
    u8 pad;
    u32 ground_material;              /* SkyrimHavokMaterial CRC under the feet, 0 = default (dirt) */
    /* Additive Skyrim LE landing & audio fade/ducking inputs (zero-init safe): */
    int landed;                       /* 1 if player landed this frame (OskPlayer.landed) */
    f32 land_vz;                      /* impact vertical velocity (< 0, OskPlayer.last_land_vz) */
    int in_menu;                      /* 1 while a menu is open (0.5s menu attenuation fade) */
    int in_dialogue;                  /* 1 during NPC dialogue (1.0s in / 1.5s out non-dialog ducking) */
    int underwater;                   /* 1 when listener is submerged (3.0s in / 5.0s out water fade) */
    int loading;                      /* 1 behind a loading screen: what is heard only once waits */
} OskSoundscapeInput;

typedef struct OskSoundscapeStats {
    int enabled;
    const char *music_type;           /* editor id of the playing music type, "" none */
    const char *music_track;          /* editor id of the current track/silence */
    u32 music_tracks_started, music_silences;
    u32 region_count;                 /* regions of the current cell with sound data */
    u32 beds_active;                  /* looping region/weather beds */
    u32 oneshots_played;
    u32 emitters_in_range, emitters_active, emitters_started;
    u32 footsteps;
    u32 update_us_last, update_us_peak;
    /* Additive fade / landing telemetry: */
    u32 hard_landings;
    f32 reverb_fade;                  /* 0..1 interior ASPC reverb ramp (3.0s in / 8.0s out) */
    f32 water_fade;                   /* 0..1 underwater audio fade (3.0s in / 5.0s out) */
    f32 menu_fade;                    /* 0..1 menu attenuation fade (0.5s in / 0.5s out) */
    f32 duck_fade;                    /* 0..1 non-dialog voice ducking fade (1.0s in / 1.5s out) */
} OskSoundscapeStats;

/* Optional explicit init with a table already in memory (tests); `table` must stay valid. */
OskResult osk_soundscape_init_table(const void *table, u32 size);
void osk_soundscape_update(const OskSoundscapeInput *in);
/* T-P4: mounts soundscape.osk and loads its table now (app init, after osk_audio_init) instead of on the first
 * osk_soundscape_update (a synchronous pak read on the game thread in the first frame). Safe to call once. */
void osk_soundscape_preload(const char *data_root);
/* Scripts' music (MusicType.Add / Remove): plays over the place's own when it matters more. form 0 = forget them all. */
void osk_soundscape_music(u32 form, int add);
void osk_soundscape_music_push(u32 form);
void osk_soundscape_music_pop(u32 form);
void osk_soundscape_set_combat_music(u8 combat_music_kind);
/* Active acoustic space override (0 = follow cell XCAS automatically) and reverb transition time. */
void osk_soundscape_set_acoustic_space(u32 aspc_form_id);
void osk_soundscape_set_reverb_transition_time(f32 seconds);
/* Multi-point water ambient proximity driver (WATR SNAM). Pass count=0 to clear. */
void osk_soundscape_set_water_points(const OskWaterAudioPoint *pts, u32 count);
/* Optional dynamic ref enable-state predicate (returns 1 if ref is currently enabled, 0 if disabled). */
typedef int (*OskSoundscapeRefEnabledFn)(void *user, u32 ref_form_id, int initially_disabled);
void osk_soundscape_set_ref_enabled_fn(OskSoundscapeRefEnabledFn fn, void *user);

/* Stops every voice the soundscape owns and forgets the table (also done by osk_audio_shutdown). */
void osk_soundscape_shutdown(void);
void osk_soundscape_get_stats(OskSoundscapeStats *out);

/* Validates an OSSC payload (bounds of every section). Returns 1 if usable. */
int osk_soundscape_table_valid(const void *table, u32 size);

/* Proposed hooks for engine/world (not called yet; exteriors are tracked from the listener position):
 * cell attach/detach notifications let interiors and streamed cells drive emitters without a lookup. */
void osk_soundscape_on_cell_attached(u32 cell_form_id);
void osk_soundscape_on_cell_detached(u32 cell_form_id);

/* Q3: XLCN location (LCTN form id) of a cell from the OSSC cell table: interior_cell != 0 -> that interior, else the
 * exterior cell (world, gx, gy). 0 when the table has no such cell or the cell has no location. */
u32 osk_soundscape_cell_location(u32 world, s32 gx, s32 gy, u32 interior_cell);
/* Is the outdoor cell part of this region (CELL XCLR names the REGN)? The table has those with sounds and those conditions ask for. */
int osk_soundscape_in_region(u32 region, u32 world, s32 gx, s32 gy);

/* Havok material CRC of triangle `tri` of one OSKH part (osk/collision.h OskColShapeExt), 0 if the part
 * has no extension. For the game's ground probe once it reports the hit part and triangle. */
u32 osk_soundscape_colshape_material(const void *part, u32 part_size, u32 tri);

/* Editor ID of armor foley footstep descriptor for armor_weight (OSK_FOOT_*) and gait (0 walk, 1 run, 2 sneak), NULL if bare. */
const char *osk_soundscape_armor_footstep_name(u8 armor_weight, int gait);

#endif
