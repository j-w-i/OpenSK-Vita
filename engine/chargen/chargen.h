/* engine/chargen (T-CHARGEN): character creation data and the player's look.
 * Reads chargen.osk (shared/include/osk/chargen.h, built by osk-chargen from the user's own Skyrim data) from the
 * mounted paks, keeps a small OskCgLook (race, sex, one value per RaceSex menu slider, name) and turns it into
 * meshes: every head part of the look (face, eyes, mouth, brows, hair, beard, scar + their extra parts) and the race
 * skin (body, hands, feet, tail) are read from the pak, morphed on the CPU (race morph + chargen sliders + type
 * presets, FaceGen .tri deltas mapped onto the OSKM vertices), coloured (hair colour, skin tone, per-vertex face tint
 * layers via the vertex colours the lit shaders multiply in), re-quantised and uploaded once through
 * osk_res_mesh_from_memory under a synthetic key. engine/game/player_body draws them through
 * osk_body_alias_mesh (skin palettes from the original pak key).
 * Platform-free; main thread only (synchronous pak reads: call it from menus, not per frame). */
#ifndef OSK_ENGINE_CHARGEN_H
#define OSK_ENGINE_CHARGEN_H

#include <osk/chargen.h>
#include <osk/types.h>

#include "asset/resource.h"

#ifdef __cplusplus
extern "C" {
#endif

#define OSK_CG_NAME_LEN 32
#define OSK_CG_MAX_MESHES 16

typedef struct OskCgLook {
    u32 race;                 /* RACE form (0 = no look: the default player body) */
    u8 female;
    u8 pad[3];
    s16 v[OSK_CG_S_COUNT];    /* per slider: list index (types, parts, presets, colours), -100..100 (morphs),
                                 0..100 (weight, age, tint strengths) */
    char name[OSK_CG_NAME_LEN];
} OskCgLook;

/* Slider value kinds (how the menu steps and draws it). */
enum { OSK_CG_SK_NONE = 0, OSK_CG_SK_LIST = 1, OSK_CG_SK_RANGE = 2 };

typedef struct OskCgSlider {
    u8 kind;          /* OSK_CG_SK_* (NONE: not available for this race / sex, the menu hides it) */
    u8 category;      /* OSK_CG_CAT_* */
    s16 min, max;     /* inclusive */
    s16 step;
} OskCgSlider;

/* Load the index (chargen.osk mounted). Returns 0, or -1 when absent / invalid (no character creation). */
int osk_cg_init(void);
void osk_cg_shutdown(void);
int osk_cg_ready(void);
const OskCgIndex *osk_cg_index(void);
const char *osk_cg_str(u32 off);           /* "" for 0 / out of range */
const char *osk_cg_label(u32 label_id);    /* OSK_CG_LABEL_* */
u32 osk_cg_race_count(void);
const OskCgRace *osk_cg_race(u32 i);
int osk_cg_race_find(u32 form);            /* index or -1 */

/* Look editing. */
void osk_cg_look_default(OskCgLook *l, u32 race_index, int female); /* race defaults (parts, tints, colours) */
void osk_cg_look_preset(OskCgLook *l, u32 preset);                   /* applies race preset #preset (Presets slider) */
void osk_cg_slider_info(const OskCgLook *l, u32 slider, OskCgSlider *out);
/* Sets slider `s` (clamped); race / sex / preset changes reset the look the way the game does. Returns 1 on change. */
int osk_cg_look_set(OskCgLook *l, u32 slider, int value);
/* Value text for list sliders ("Nord", "Hair 3", colour name); "" for ranges. */
void osk_cg_slider_value_text(const OskCgLook *l, u32 slider, char *buf, u32 n);
int osk_cg_look_valid(const OskCgLook *l);

/* Built meshes of a look. Every entry holds one reference (released by osk_cg_built_release). */
typedef struct OskCgBuilt {
    u32 count;
    u64 key[OSK_CG_MAX_MESHES];      /* synthetic key the mesh is registered under (osk_res_mesh_acquire finds it) */
    u64 src_key[OSK_CG_MAX_MESHES];  /* pak key of the original skinned OSKM (skin palette / bones) */
    OskResMesh res[OSK_CG_MAX_MESHES];
    u8 body_part[OSK_CG_MAX_MESHES]; /* 1 = race skin (body / hands / feet / tail), 0 = head part (entry 0 = face) */
    u32 biped[OSK_CG_MAX_MESHES];    /* biped slots whose coverage hides this mesh (body 0x4/0x8/0x80/0x400; hair 0x803; other head parts 0x1) */
    u32 morph_us, upload_us;         /* CPU time of the last build: read + morph + colour, upload copies */
    u32 bytes;                       /* mesh bytes uploaded */
    u32 vertices;
    u32 morphs_applied;
} OskCgBuilt;

/* Streams in the files osk_cg_build reads for the look: call it every frame until it returns 1 (all there), then build.
 * They are kept for the next change until osk_cg_prefetch_end. */
int osk_cg_prefetch(const OskCgLook *l);
void osk_cg_prefetch_end(void);
/* Builds (or rebuilds: `out` is released first) every mesh of the look. Returns the number of meshes (0 = failed). */
u32 osk_cg_build(const OskCgLook *l, OskCgBuilt *out);
void osk_cg_built_release(OskCgBuilt *b);

/* The skin colour of the look as OskDrawItem.actor_tint (scale 1). 0 = no look. */
int osk_cg_skin_color(const OskCgLook *l, u8 rgb[3]);
/* A worn mesh as this body wears it (weight, the race's skin on its bare parts): its synthetic key, the pak key of what
 * it was made from and its resource (the caller releases it). 0 = wear the mesh as it is. */
u64 osk_cg_worn(const OskCgLook *l, const char *path, u64 *src_key, OskResMesh *res);
/* Async companion to osk_cg_worn: builds from pre-streamed m1 (required) and m0 (optional _0.nif) buffers, 0 disk IO. */
u64 osk_cg_worn_from_mem(const OskCgLook *l, u64 k1, const void *m1, u32 n1, const void *m0, u32 n0, u64 *src_key, OskResMesh *res);

/* CPU morph of one part into an OSKM copy (exposed for tests): reads the part's mesh and morph payloads and writes
 * the morphed, recoloured, re-quantised payload into a malloc'd buffer (*size bytes). NULL on failure. */
void *osk_cg_build_part(const OskCgLook *l, const OskCgPart *p, u32 *size, u32 *morphs_applied);

const OskCgPart *osk_cg_part_find(u32 form);

/* Racial gameplay stats of a playable race (the game's racial rules; values marked [ASSUMED] in chargen.c are not
 * verified against the game data, which chargen.osk does not carry). Skill bonuses: +10 to one skill, +5 to five. */
#define OSK_CG_RACE_SKILLS 6
typedef struct OskCgRaceStats {
    f32 height[2];            /* model scale, male / female */
    f32 health, magicka, stamina; /* starting base values (racial bonuses included: High Elf +50 magicka) */
    f32 magicka_bonus;        /* the racial part of `magicka` */
    f32 unarmed_damage;       /* hand-to-hand base damage (Khajiit claws included) */
    f32 unarmed_reach;        /* units */
    f32 resist_fire, resist_frost, resist_shock, resist_magic, resist_poison, resist_disease; /* percent */
    u8 water_breathing, night_eye, claws, pad;
    const char *power;        /* the racial greater power (once a day) */
    const char *abilities[3]; /* constant racial abilities, NULL-terminated */
    const char *spells[2];    /* starting spells (every race: Flames, Healing) */
    struct { const char *skill; s8 bonus; } skills[OSK_CG_RACE_SKILLS];
} OskCgRaceStats;
/* By RACE form (chargen.osk loaded; vampire variants map to their race) or by race EDID ("NordRace", "HighElfRace",
 * "NordRaceVampire"). Returns 0 (and the human defaults in *out) for a race it does not know. */
int osk_chargen_race_stats(u32 race_form, OskCgRaceStats *out);
int osk_chargen_race_stats_edid(const char *edid, OskCgRaceStats *out);
/* Tests: NPC_ NAM9 entry i -> RaceSex menu slider (-1 none) and the sign the preset value is multiplied by. */
int osk_cg_nam9_map(u32 i, int *slider, int *sign);

/* Vampire / Werewolf facial state hooks (Skyrim LE creature transform / vampirism parity). */
typedef enum OskCgCreatureForm {
    OSK_CG_FORM_NORMAL = 0,
    OSK_CG_FORM_VAMPIRE = 1,
    OSK_CG_FORM_VAMPIRE_LORD = 2,
    OSK_CG_FORM_WEREWOLF = 3
} OskCgCreatureForm;
void osk_cg_set_creature_form(OskCgCreatureForm form);
OskCgCreatureForm osk_cg_get_creature_form(void);
u32 osk_cg_vampire_race_form(u32 base_race_form);
u32 osk_cg_base_race_form(u32 race_form);

/* Ordered facial tint layer compositing state (warpaint, dirt, complexion, makeup, vampire overlay). */
#define OSK_CG_MAX_TINT_LAYERS 16u
typedef struct OskCgTintLayer {
    u8 type;       /* OSK_CG_TINT_* */
    u8 active;
    u16 preset;
    f32 rgb[3];
    f32 alpha;
} OskCgTintLayer;

typedef struct OskCgTintLayerState {
    f32 skin_rgb[3];
    f32 eye_tint_rgb[3];
    u8 vampire_eyes;
    u8 creature_form; /* OskCgCreatureForm */
    u16 layer_count;
    OskCgTintLayer layers[OSK_CG_MAX_TINT_LAYERS];
} OskCgTintLayerState;
int osk_cg_compose_tint_state(const OskCgLook *l, OskCgTintLayerState *out);

/* Save chunk payload (fixed size, little endian): the look as-is. */
#define OSK_CG_SAVE_CHUNK OSK_FOURCC('C', 'H', 'G', 'N')

#ifdef __cplusplus
}
#endif

#endif
