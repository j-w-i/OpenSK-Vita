/* Per-frame draw submission contract: world/visibility (engine/world) produces, renderer
 * (engine/gfx) consumes. Owner: lead. All memory referenced by a frame's lists must live until the
 * renderer's osk_gfx_submit() for that frame returns (use the frame allocator).
 *
 * Matrices: row-major float[4][4] acting on COLUMN vectors (p' = M * p). Uploaded as-is; Cg shaders
 * use mul(M, p). World matrices are 3x4 row-major (the last row 0,0,0,1 is implied).
 */
#ifndef OSK_COMMON_DRAW_H
#define OSK_COMMON_DRAW_H

#include "common/gpu_api.h"

#include <string.h>

/* Sort key layout (high -> low bits): pass(4) | shader(6) | texture/material(30) | depth(24).
 * Opaque: front-to-back depth. Translucent pass: back-to-front (depth inverted by producer). */
#define OSK_SORT_PASS_SHIFT 60
#define OSK_SORT_SHADER_SHIFT 54
#define OSK_SORT_MATERIAL_SHIFT 24

typedef enum OskPass {
    OSK_PASS_OPAQUE = 0,
    OSK_PASS_TERRAIN = 1,
    OSK_PASS_ALPHA_TEST = 2,
    OSK_PASS_SKY = 3,
    OSK_PASS_WATER = 4,
    OSK_PASS_TRANSLUCENT = 5,
    OSK_PASS_UI = 6
} OskPass;

/* T-LODHOLE: per-cell cut of an object LOD block (.bto) that is partly replaced by full-detail cells. The renderer
 * draws such an item with the cut twin of its program (gfx: lodmsn_cut_v/_f, lod_cut_v + lit_cut_f/lit_at_cut_f), which
 * discards the fragments whose world xy lies in a hidden cell. Cells are the block's level x level grid from `origin`;
 * a fragment outside the block footprint (objects reaching past the block edge) takes the nearest edge cell. Lives
 * with the producer's LOD state until the frame's osk_gfx_submit returns (like `world`). */
typedef struct OskLodCut {
    f32 origin[2];        /* world xy of the block's SW corner (units) */
    f32 inv_cell;         /* 1 / cell size (1 / OSK_CELL_SIZE) */
    f32 cells;            /* block size in cells (only 4: the 16-bit mask) */
    f32 rows[4];          /* hidden mask: rows[r] = sum of 2^c over the hidden cells of row r (y = origin row + r),
                           * column c (x = origin column + c); exact integers 0..15 */
} OskLodCut;

/* T-PARTICLES: the particles of one emitter draw (engine/fx/particles.h). `inst` = count instances of 32 B (world centre
 * f32x3 + half size f32, colour u8x4, rotation cos/sin s16n x2, sub-texture rect u16n x4) in CPU frame memory; the renderer
 * copies them into its frame ring and draws the item's OSK_SYNTH_PARTICLE quad submesh instanced (particle_v). */
typedef struct OskParticleDraw { /* sprites: of the item's world matrix only the place counts, and [0]: how much brighter those
                                   * with palette colours are than their own (1: not) */
    const void *inst;
    u32 count;
    f32 sphere[4];        /* absolute world centre + radius around all of them (the light set of an Effect_Lighting batch) */
    const void *verts;    /* OSK_SYNTH_RIBBON instead of `inst`: OskSynthVert[nverts], moved by the item's world matrix, */
    const u16 *idx;       /* and its triangles */
    u32 nverts, nidx;
} OskParticleDraw;

/* One submesh of the same material in many models at many places, in this order (the cloud banks, world_clouds.c): the item
 * is the first of them; the renderer sets everything up once and changes only place and geometry. Frame memory. */
#define OSK_MANY_MODELS 256u
typedef struct OskManyOne {
    OskGpuMesh mesh;
    const f32 *world;
    const f32 *ball;      /* centre and radius in the world */
    u8 tint[4];           /* as OskDrawItem.tint */
    u16 model;            /* < OSK_MANY_MODELS: the same for the same mesh */
    u16 submesh;
    u16 id;               /* its own number, the same in every frame (gfx/gfx_unseen.h) */
} OskManyOne;
typedef struct OskManyDraw {
    const OskManyOne *one;
    u32 count;
} OskManyDraw;

typedef struct OskDrawItem {
    u64 sort_key;
    OskGpuMesh mesh;      /* mesh or terrain handle */
    u16 submesh;          /* submesh index (terrain: quadrant 0..3) */
    u8 pass;              /* OskPass */
    u8 lod;               /* 0 = full detail; LOD blocks carry their level (4/8/16/32) */
    const f32 *world;     /* 3x4 row-major object->world, NULL = identity */
    union {
        const f32 *bones;     /* skinned (OSK_VF_SKINNED) only: the submesh palette as 3x4 row-major
                               * matrices (skin space -> object space, inverse bind applied), in the order of
                               * the submesh's OskSkinSubmesh palette range; frame memory. NULL = static. */
        const OskLodCut *lod_cut; /* T-LODHOLE: LOD block items (lod != 0, never skinned): the hidden cells, NULL = none.
                               * Non-NULL items are never instanced (the !bones tests of the instancing paths). */
        const OskParticleDraw *particles; /* T-PARTICLES: items of an OSK_SYNTH_PARTICLE mesh (translucent pass, world
                               * NULL, lod 0): the emitter's live particles; NULL = nothing drawn */
        const OskManyDraw *many; /* snow = OSK_DRAW_MANY */
    };
    u8 tint[4];           /* external emittance (osk/emittance.h): [3] = 0 none; else the material's EMIT rgb
                           * (emissive / effect base colour) is multiplied by tint[0..2] / 255 and its alpha by
                           * tint[3] / 255 (emittance: 255; issue #4 weapon blood: its fade). Producers zero it.
                           * On a dithered body (snow = OSK_DRAW_BODY, dither_fade) also the colour it takes on: a ghost. */
    union {
    u8 actor_tint[4];     /* T-CHARS actor colour for SKIN / HAIR class materials (osk/mesh.h [v1.6]): [3] = 0 none, else
                           * colour = actor_tint[0..2] * actor_tint[3] / 255 (skin: QNAM, scale 1; hair: HCLF, scale 2).
                           * SKIN: the T of c*c + 2*T*c*(1 - c); HAIR: replaces the NIF hair tint. Ignored by programs
                           * without uTint. Producers zero it. */
    u32 sun_verts;        /* OSK_VF_STATIC / _NM meshes: how much of the sun each vertex of the model gets here (osk/sunshade.h
                           * OSK_SUNVERTS; block << 26 | its first vertex there, osk_gfx_sunverts_alloc), in place of sun_shade.
                           * 0 = none */
    };
    union {
        u16 lod_cell_mask;/* v1.9: covered cells of an L4 LOD block (it->lod != 0) with a validated cell table. Zero = whole draw. */
        u16 dither_fade;  /* Full-detail static ref or body (it->lod == 0): 0 = opaque (no dither), 1..254 = screen-door dither opacity.
                           * | OSK_FADE_VEIL: blended instead (actors); OSK_FADE_LOOK: it has a look of its own */
    };
    u8 sun_shade;         /* T-CHARS3: share of the sun REMOVED for this draw (0 = full sun, 255 = none): an actor in shade
                           * (engine/actor sun visibility). Scales OSK_F_SUN_COLOR (diffuse, soft light, specular) for the
                           * draw. Producers zero it. */
    u8 snow;              /* T-SNOW projected snow (osk/snow.h): 0 = none, else 1 + the index of its ramp in the table given
                           * to osk_gfx_set_snow. Static refs only. Producers zero it.
                           * OSK_DRAW_BODY = not snow: a body, on which OskDrawList.shadow does not fall */
} OskDrawItem;            /* 40 B on Vita (v1.9); all producers initialize every field. */
#define OSK_DRAW_BODY 255u
/* tint = {1, 0, 0, 0}: it closes an opening (a door, a gate, a part of a puzzle door): the renderer leaves it out no sooner than a building */
#define osk_draw_shuts(it) ((it)->tint[3] == 0 && (it)->tint[0] == 1)
#define OSK_DRAW_MANY 254u
/* The tint is the colour of a placement's external emittance (not a body's or a sky model's fade): Skyrim then leaves the
 * room's light and every lamp off the effect (TESV.exe 0xc75700 clears Effect_Lighting). */
#define osk_draw_emittance(it) ((it)->tint[3] && (it)->snow != OSK_DRAW_BODY && (it)->pass != OSK_PASS_SKY)
#define OSK_FADE_VEIL 0x200u /* sort_key: the translucent pass, the same one for all pieces of the body */
#define OSK_FADE_LOOK 0x400u /* | index << 11 into OskDrawList.looks, the low byte 255 (or the fade) */
#define OSK_LOOKS_MAX 32u
/* What this frame's draw of a body has different from its material: a dragon's skin that is eaten away, its skeleton aglow. */
typedef struct OskBodyLook {
    f32 cut;              /* the alpha test's limit 0..255; < 0: the material's */
    f32 glow[3];          /* emissive colour x multiple; glow[0] < 0: the material's */
    f32 alpha;            /* < 0: the material's */
    f32 holes_at;         /* of `holes`: texels whose alpha (0..255) is over it are gone */
    OskGpuTexture holes;  /* 0 = none */
} OskBodyLook;
#ifdef __vita__
OSK_STATIC_ASSERT(sizeof(OskDrawItem) == 40, "OskDrawItem size");
#endif

/* The shadows bodies throw on what stands still (app/mover_shadows.c): closed prisms, relative to the camera, whose
 * surfaces are counted in the stencil buffer, and what the covered pixels' colour is multiplied by. Frame memory. */
typedef struct OskShadowDraw {
    const f32 *verts; /* xyz */
    const u16 *idx;   /* triangles */
    u32 nverts, nidx, nbatch;
    struct {
        u32 first, count, base; /* indices first..+count, relative to vertex base */
        u32 zfail;              /* the camera is inside one of these */
    } batch[4];
    f32 tint[3];
} OskShadowDraw;

/* Half extent of the sun's shadow map in units (gfx_shadow.c); the shadows fade out OSK_SHADOW_MARGIN short of it.
 * Skyrim's fShadowDistance is 2000 (low) to 2500 (medium / high). One that looks down from a height (a tower, a cliff, a
 * flying dragon, a scene's camera) sees the ground farther away, so the map reaches farther there. */
#define OSK_SHADOW_RADIUS 2450.0f
#define OSK_SHADOW_RADIUS_HIGH 4200.0f
#define OSK_SHADOW_MARGIN 100.0f

/* An effect shader (EFSH) as it is this frame: a layer drawn over a body (engine/fx/body_fx.h; shaders/inc_membrane_frag.cg). */
typedef struct OskMembrane {
    f32 fill[4], edge[4]; /* rgb, alpha */
    f32 uv[4];            /* the fill texture's scale and offset */
    f32 falloff, scale;   /* the edge's; what a palette's colours are multiplied by */
    f32 up[2];            /* flags PROJECT_UVS: 1 / the body's height, and its feet's height in the world */
    OskGpuTexture texture, palette; /* 0 = none */
    u8 src, dst;          /* D3DBLEND */
    u8 pad[2];
    u32 flags;            /* OSK_EFSH_F_*; NO_MEMBRANE: it only has holes */
    OskGpuTexture holes;  /* the body and this layer are cut by it (OskBodyLook), 0 = none */
    f32 holes_at;
} OskMembrane;
typedef struct OskMembraneItem { /* a body's draw, and what goes over it once all that is solid is drawn */
    OskDrawItem item;
    const OskMembrane *look;
    u32 first_person;     /* 1 = in the first person's depth range (osk_gfx_set_first_person) */
} OskMembraneItem;

typedef struct OskDrawList {
    OskDrawItem *items;
    u32 count;
    u32 capacity;
    const OskShadowDraw *shadow; /* NULL = none */
    u32 through_first, through_count; /* items[through_first..]: particles that only add light and are seen through everything */
    OskMembraneItem *membranes;  /* NULL = none (frame memory) */
    u32 membrane_count, membrane_capacity;
    OskBodyLook *looks;          /* [OSK_LOOKS_MAX], frame memory; NULL = no body has one */
    u32 look_count;
    /* Frustum-independent light-space shadow casters (frame-allocated; NULL when shadows off / interior). */
    OskDrawItem *shadow_casters;
    u32 shadow_caster_count;
    u32 shadow_caster_capacity;
    u32 shadow_static_count;     /* the first this many stand still (placed refs, cell batches): drawn into the cached layer
                                  * of the shadow map; the rest (moved props, doors, people) anew with every update */
    u8 shadow_dynamic_near;      /* 1 = moving cart/vehicle near camera -> 0-lag same-frame shadow update */
    u8 shadow_has_static;        /* 1 = shadow_casters[0..shadow_static_count) holds fresh static casters this frame */
} OskDrawList;
/* What of somebody is asked for: the body, the weapon in the right hand, the one in the left, whatever else he has on him. */
enum { OSK_LAYER_BODY = 0, OSK_LAYER_WEAPON, OSK_LAYER_OFFHAND, OSK_LAYER_GEAR, OSK_LAYER_KINDS };
static inline void osk_look_none(OskBodyLook *k) { /* all as the material says */
    memset(k, 0, sizeof *k);
    k->cut = k->glow[0] = k->alpha = -1.f, k->holes_at = 255.f;
}
/* The holes of the effect shaders worn, on a piece of that pass which already looks like `k` (is = 1) or its material (0).
 * Returns the new `is`, -1 = nothing is left of the piece. See-through ones are not cut: they go half way. */
static inline int osk_look_holes(OskBodyLook *k, int is, const OskMembrane *const *worn, u32 n, u32 pass) {
    for (u32 i = 0; i < n && is >= 0; i++) {
        const OskMembrane *l = worn[i];
        if (!l->holes || l->holes_at >= 255.f) continue;
        if (l->holes_at <= 0.f || (pass == OSK_PASS_TRANSLUCENT && l->holes_at < 128.f)) return -1;
        if (pass == OSK_PASS_TRANSLUCENT) continue;
        if (!is) osk_look_none(k), is = 1;
        k->holes = l->holes, k->holes_at = l->holes_at;
    }
    return is;
}
/* The item looks like `k`. 0: no room, it stays as it is. */
static inline int osk_look_push(OskDrawList *l, OskDrawItem *it, const OskBodyLook *k) {
    u32 i = 0;
    while (i < l->look_count && memcmp(&l->looks[i], k, sizeof *k)) i++;
    if (!l->looks || i >= OSK_LOOKS_MAX) return 0;
    if (i == l->look_count) l->looks[l->look_count++] = *k;
    it->dither_fade = (u16)((it->dither_fade ? it->dither_fade & 0x3FFu : 255u) | OSK_FADE_LOOK | i << 11);
    return 1;
}
static inline const OskBodyLook *osk_look_of(const OskDrawList *l, const OskDrawItem *it) {
    return !it->lod && (it->dither_fade & OSK_FADE_LOOK) && l->looks ? &l->looks[it->dither_fade >> 11] : NULL;
}
/* A look goes over what this item draws. */
static inline void osk_membrane_push(OskDrawList *l, const OskDrawItem *it, const OskMembrane *look, int first_person) {
    if (!l->membranes || l->membrane_count >= l->membrane_capacity || (look->flags & 1u)) return; /* (NO_MEMBRANE) */
    OskMembraneItem *m = &l->membranes[l->membrane_count++];
    m->item = *it, m->look = look, m->first_person = first_person != 0;
}

#ifdef OSK_MANY_LIGHTS
#define OSK_VIEW_LIGHTS 32    /* test build, see gfx_lightset.h */
#else
#define OSK_VIEW_LIGHTS 16    /* OskFrameView.light_set */
#endif
#define OSK_LSET_CAP_VERTEX 0xFFFFFFFFu /* OskFrameView.light_set_cap: no draw is lit per pixel */
#define OSK_LSET_CAP_PIXEL 0xFFFFFFFEu  /* ... every draw whose program can is, however small (light_sets.txt 3, A/B) */

/* The local map's fog of war: 255 where it has lifted. */
#define OSK_LOCAL_MAP_FOG_W 104
#define OSK_LOCAL_MAP_FOG_H 56

#define OSK_MIST_FAR 550.f
enum { OSK_SKY_DEFAULT = 0, OSK_SKY_NONE = 1, OSK_SKY_INDOORS = 2 }; /* OskFrameView.sky_mode */

typedef struct OskFrameView {
    f32 view[16];         /* row-major */
    f32 proj[16];
    f32 view_proj[16];
    f32 cam_pos[3];
    f32 fov_y;            /* radians */
    f32 z_near, z_far;
    f32 sun_dir[3];       /* towards the sun, world space */
    f32 sun_color[3];
    f32 ambient_color[3];
    f32 fog_color[3];
    f32 fog_near, fog_far;
    f32 time_of_day;      /* hours 0..24 */
    f32 time_seconds;     /* animation clock */
    /* Extended environment (D-009, filled by engine/env osk_env_apply_frame_view). When env_valid is
     * 0 the renderer derives these from the flat fields above (one fog colour, flat ambient). */
    u32 env_valid;
    f32 fog_near_color[3];
    f32 fog_power, fog_max;
    u32 under_water;          /* the eye is under a water surface */
    f32 mist;                 /* mist hanging before the camera, 0..1 of what is OSK_MIST_FAR or more away */
    f32 ambient_matrix[3][4]; /* channel c = dot(row c, (n, 1)) */
    f32 grade[3][4];          /* affine colour grade rows */
    f32 sky_color[3][4];      /* sky dome rows: upper, horizon, lower (shader_abi OSK_F_SKY_COLOR); [0][3] = sky scale, added to dome and clouds */
    f32 sun_disc_dir[3];      /* sun disc position (light_dir may be the moon at night) */
    f32 sun_disc[4];          /* rgb disc colour * visibility, w glow strength */
    f32 cloud_uv[4];          /* layer 0 xy, layer 1 zw scroll */
    f32 cloud_color[2][4];    /* rgb, alpha */
    f32 water_mult[3];        /* WTHR water multiplier: the weather's tint on every water colour (env_valid only) */
    f32 effect_light[3];      /* WTHR effect lighting: what Effect_Lighting effects are lit by (indoors the cell's directional colour; env_valid only) */
    f32 room_mirror[3];       /* indoors: the colour water mirrors (CELL XWEM), 0 0 0 = none (env_valid only) */
    /* Up to 4 point lights for the frame (nearest/brightest chosen by the producer; shader_abi
     * OSK_F_POINT_LIGHT): world position + radius, linear rgb colour * fade. */
    u32 interior;             /* 1 = interior cell: no sky pass (engine/env sky_visible == 0 or app XCLL path) */
    u32 sky_mode;             /* OSK_SKY_*: OSK_SKY_DEFAULT a sky pass unless interior; OSK_SKY_NONE none outdoors either
                               * (WRLD "no sky": Blackreach is a cavern; what nothing covers shows the far fog, as indoors);
                               * OSK_SKY_INDOORS a sky pass in an interior (CELL "show sky": the Hall of Valor's windows) */
    u32 point_light_count;
    f32 point_lights[4][9];   /* x y z radius | r g b, fade 0..1 (informative: already in rgb) | cone of a lamp that
                               * shines straight down: 1 / tan^2 of half its angle (negative = a soft one), 0 = all round */
    /* T-LIGHTSETS (gfx/gfx_lightset.h): light_sets = 1: the renderer picks the point lights of every draw from light_set
     * (unordered; same layout as point_lights, [7] = the fade 0..1 already in rgb, -1 = a moving light) instead of binding
     * point_lights for the whole frame. light_set_cap = draws lit per pixel when the frame is over budget (0 = all,
     * OSK_LSET_CAP_VERTEX = none). */
    u32 light_sets, light_set_count, light_set_cap;
    f32 light_set[OSK_VIEW_LIGHTS][9];
    /* C2: 0..1, how long ago (in OSK_LSLOT_FADE_S) the light came into or how soon it leaves the view; NOT in rgb (its
     * own light changes where nobody sees it). A draw that more than 4 lights reach hands a slot to or from such a light
     * by this ramp (gfx_lightset.h osk_lset_pick), so the light it displaces does not go out at once. 1 = settled. */
    f32 light_set_age[OSK_VIEW_LIGHTS];
    f32 light_set_dir[OSK_VIEW_LIGHTS][3]; /* against the beam of a light with a cone (unit); all 0, not set = straight up */
    f32 light_set_level[OSK_VIEW_LIGHTS]; /* the flicker in rgb: 1 (or 0, not set) = none; lights are ranked without it */
    /* bit l: light_set[l] casts shadows in Skyrim (LIGH shadow spot / hemisphere / omni). Effect_Lighting effects skip it
     * (gfx_lightset.h osk_lset_pick_fx): HARDWARE, Bleak Falls' first hall, its sunlight (fade 5.2, radius 2585) lit the
     * beams under it to a clipped white (luma 253 where the real game shows 151). */
    u32 light_set_shadow;
    u32 local_map;            /* 1 = the local map: straight down on the loaded cells, nothing hidden, no distant land */
    u32 world_map;            /* 1 = the map screen's picture (world_map.c), 2 = with its own land textures */
    f32 grass_light[2][3];    /* the weather's own two colours (NAM0 ambient, sunlight), which are all grass gets (env_valid) */
    f32 tree_lod_light[3];    /* T-LODLIGHT: light of the tree LOD billboards (env_valid; weather NAM0 ambient + sunlight) */
    /* The sun's shadow map for this view: the middle and half extent it should have, and where the shadows end. Radius 0 =
     * not set: OSK_SHADOW_RADIUS, a fifth of it ahead of the camera (osk_shadow_center). */
    f32 shadow_center[3], shadow_radius, shadow_far;
} OskFrameView;

static inline f32 osk_shadow_radius(const OskFrameView *v) { return v->shadow_radius > 1.0f ? v->shadow_radius : OSK_SHADOW_RADIUS; }
/* A little ahead of the camera, which sees nothing behind it. */
static inline void osk_shadow_center(const OskFrameView *v, f32 c[3]) {
    const f32 x = -v->view[8], y = -v->view[9], l2 = x * x + y * y;
    const f32 k = l2 > 1e-8f ? osk_shadow_radius(v) * 0.20f / __builtin_sqrtf(l2) : 0.0f;
    const f32 at[3] = {v->cam_pos[0] + x * k, v->cam_pos[1] + y * k, v->cam_pos[2]};
    for (int a = 0; a < 3; a++) c[a] = v->shadow_radius > 1.0f ? v->shadow_center[a] : at[a];
}

/* Screen effects on the finished picture (IMAD): the original's ISRadialBlur (strength, ramps, starts and middle as in the data), its
 * blur (0 none .. 1 a soft picture, beyond that wider) and double vision (how far apart, of the screen's width). */
typedef struct OskPostFx {
    f32 strength, up, start, down, down_start, center[2];
    f32 blur, twice;
} OskPostFx;

/* Blood on the screen (osk_gfx_blood): drops that darken what is behind them, over the world and under the fades and the HUD. */
#define OSK_SCREEN_DROPS 25u            /* iBloodSplatterMaxCount */
typedef struct OskScreenBlood {
    u32 n;
    OskGpuTexture thick, glow;          /* four drops each, two by two */
    f32 light[2];                       /* where the light is, -1..1 of the screen; 0 0: behind or none */
    struct { f32 x, y, half, u, v, a; } d[OSK_SCREEN_DROPS]; /* middle -1..1; half size in screen heights; quarter of the pictures; 0..1 */
} OskScreenBlood;

/* T-SKY: one Skyrim cloud layer to draw this frame (osk/sky.h). Producer: app (engine/env cloud state, textures
 * resolved by the asset layer), consumer: gfx sky pass (osk_gfx_set_sky_clouds). Listed in draw order. */
typedef struct OskSkyCloudDraw {
    u32 layer;              /* Skyrim cloud layer = index of the meshes/sky/clouds.nif cloud shape */
    OskGpuTexture texture;  /* 0 = not resident yet: the layer is skipped */
    f32 color[3];           /* WTHR PNAM, 0..1 gamma space, time-of-day blended */
    f32 alpha;              /* WTHR JNAM, time-of-day blended, * weather transition weight */
    f32 scroll[2];          /* uv offset (speed integrated over time), 0..1 */
} OskSkyCloudDraw;

/* The lights in the sky to draw this frame, all additive after the sky dome: the star dome (osk/sky.h star payload), the
 * moons and the sun before the clouds, the sun's glare over them. Producer: app, consumer: gfx sky pass
 * (osk_gfx_set_sky_night). */
typedef struct OskSkyMoonDraw {
    OskGpuTexture texture;  /* 0 = not resident: not drawn */
    f32 dir[3];             /* unit, towards it */
    f32 half_size;          /* tangent of half the angular size of the quad */
    f32 color[3];           /* its WTHR row, * the fade at the horizon (the sun: may pass 1) */
} OskSkyMoonDraw;
typedef struct OskSkyNightDraw {
    f32 stars_rot[9];       /* row-major, world = M * mesh */
    f32 stars_color[3];     /* WTHR stars row, 0..1, at most the night weight; black = the dome is not drawn */
    u32 star_layers;
    OskGpuTexture stars_tex[8]; /* per star payload layer (OSK_SKY_MAX_STAR_LAYERS); 0 = that layer is not drawn */
    u32 moon_count;
    OskSkyMoonDraw moons[2];
    OskSkyMoonDraw sun, glare; /* texture 0 = not drawn */
} OskSkyNightDraw;

/* C6: a weather's sky model to draw this frame (osk/sky.h "Weather sky models": an aurora, Sovngarde's sky). Producer: app
 * (the weather table of skyfx.osk, the model resident through the asset layer), consumer: gfx sky pass
 * (osk_gfx_set_sky_statics), after the stars and moons, before the clouds. */
typedef struct OskSkyStaticDraw {
    OskGpuMesh mesh;        /* resident OSKM of the model; 0 = nothing */
    u8 tint[4];             /* rgb scale of its colours, a = its alpha (fade in / out, weather transition); 255 = as made */
} OskSkyStaticDraw;
#define OSK_SKY_STATIC_DRAWS 2 /* the current weather's and the one it replaces */

/* Render statistics reported by gfx each frame (profiler/overlay consumes). */
typedef struct OskRenderStats {
    u32 draw_calls;
    u32 triangles;
    u32 program_changes;
    u32 texture_changes;
    u32 visible_objects;
    u32 culled_objects;
    u32 gpu_mem_used_kb;
    u32 gpu_mem_total_kb;
    f32 gpu_frame_ms;     /* measured from notification timestamps, -1 if unknown */
    f32 cpu_submit_ms;
} OskRenderStats;

#endif
