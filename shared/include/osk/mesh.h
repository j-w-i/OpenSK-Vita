/* OSKM GPU-ready mesh payload v1 (contract v1.3: material/submesh flags only, layout unchanged; v1.5 (T-E6): optional
 * per-mesh LOD index ranges, see OskMeshLodTable below, layout of the base sections unchanged; v1.6 (T-CHARS): shader
 * class FACEGEN + SKIN/HAIR tint bytes, layout unchanged; v1.7 (T-FXANIM): optional
 * material animation tracks, see OskMatAnimTable below, layout of the base sections unchanged; v1.8 (T-CHARS2): skin
 * subsurface / specular texture (OSK_MAT_SUBSURFACE) + shader class EYE, layout unchanged); v1.9 (T-LODRANGE): optional
 * centroid-cell index ranges for L4 object LOD, base layout unchanged; v1.11 (C6): multi-layer parallax materials,
 * OSK_MAT_LAYER_PARALLAX, layout unchanged). CONTRACT FILE.
 *
 * Payload layout (offsets from payload start, every section 16-byte aligned):
 *   OskMeshHeader
 *   OskSubmesh[submesh_count]          @ submesh_offset
 *   OskMaterial[material_count]        @ material_offset
 *   vertex data (vertex_count*stride)  @ vertex_offset   -> uploaded/mapped for GPU as-is
 *   u16 indices[index_count]           @ index_offset    -> uploaded/mapped for GPU as-is
 *
 * One mesh = one converted NIF (all static geometry under the root, transforms baked into
 * object space). Each submesh = one draw: one material, one contiguous index range, indices are
 * RELATIVE to submesh.vertex_first (so meshes with > 65535 vertices split into several submeshes;
 * the renderer offsets the vertex stream pointer by vertex_first*stride).
 * Triangle lists only, vertex-cache optimised by the converter.
 *
 * [v1.5] Optional LOD levels (OskMeshHeader.flags & OSK_MESH_F_LODS, static meshes only):
 *   u16 LOD indices                     @ after the base indices (inside the payload, GPU-visible like them)
 *   OskMeshLodTable + ranges            @ header.reserved[0] (16-byte aligned)
 * A level re-uses the submesh's vertices (same vertex_first / vertex_count / material); only the index range
 * differs. header.index_count keeps counting the base indices, so readers that ignore LODs see v1 unchanged.
 */
#ifndef OSK_MESH_H
#define OSK_MESH_H

#include "types.h"

#define OSK_MESH_MAGIC OSK_FOURCC('O', 'S', 'K', 'M')
#define OSK_MESH_VERSION 1

typedef enum OskVertexFormat {
    /* STATIC (stride 20):
     *   +0  s16 pos[4]   object position quantised: p = q.xyz * header.pos_scale + header.pos_bias (w = 0)
     *   +8  s8  nrm[4]   normalised normal xyz (/127), w = 0
     *   +12 f16 uv[2]    texcoord 0 (half float, may exceed [0,1] for tiling)
     *   +16 u8  col[4]   vertex colour RGBA (normalised); 255,255,255,255 when the NIF has none */
    OSK_VF_STATIC = 1,
    /* STATIC_NM (stride 24): STATIC + at +20 s8 tan[4] (tangent xyz, w = bitangent sign * 127) */
    OSK_VF_STATIC_NM = 2,
    /* SKINNED (stride 32): STATIC_NM + at +24 u8 bone_idx[4], +28 u8 bone_wt[4] (normalised).
     * bone indices index the submesh's bone palette (reserved for Milestone 5). */
    OSK_VF_SKINNED = 3,
    /* TERRAIN (stride 16):
     *   +0  s16 pos[4]   xyz quantised against OskTerrainHeader scale/bias, w = 0
     *   +8  s8  nrm[4]   normal xyz, w = 0
     *   +12 u8  col[4]   LAND vertex colour rgb, a = the share of the sun that reaches it (osk-sunshade --land)
     * splat weights live in a separate stream, see world.h. */
    OSK_VF_TERRAIN = 4
} OskVertexFormat;

static inline u32 osk_vertex_stride(u32 fmt) {
    switch (fmt) {
    case OSK_VF_STATIC: return 20;
    case OSK_VF_STATIC_NM: return 24;
    case OSK_VF_SKINNED: return 32;
    case OSK_VF_TERRAIN: return 16;
    default: return 0;
    }
}

/* Material flags (derived from BSLightingShaderProperty / BSEffectShaderProperty / NiAlphaProperty). */
enum {
    OSK_MAT_ALPHA_TEST = 1u << 0,   /* alpha_ref valid */
    OSK_MAT_ALPHA_BLEND = 1u << 1,  /* blend_src/blend_dst valid; drawn in the translucent pass */
    OSK_MAT_TWO_SIDED = 1u << 2,
    OSK_MAT_VERTEX_COLOR = 1u << 3, /* multiply diffuse by vertex colour */
    OSK_MAT_VERTEX_ALPHA = 1u << 4,
    OSK_MAT_NORMAL_MAP = 1u << 5,   /* normal_key valid */
    OSK_MAT_GLOW = 1u << 6,         /* glow_key valid or emissive used */
    OSK_MAT_ENV_MAP = 1u << 7,      /* env_key (cube) + env_mask_key */
    OSK_MAT_SPECULAR = 1u << 8,
    OSK_MAT_EFFECT = 1u << 9,       /* BSEffectShaderProperty (unlit FX) */
    OSK_MAT_TREE_ANIM = 1u << 10,   /* vertex colour alpha drives wind sway */
    OSK_MAT_DECAL = 1u << 11,
    OSK_MAT_NO_ZWRITE = 1u << 12,
    OSK_MAT_SKY = 1u << 13,
    OSK_MAT_WATER = 1u << 14,
    OSK_MAT_HAS_SKIN_TINT = 1u << 15,
    OSK_MAT_MODEL_SPACE_NORMALS = 1u << 16, /* normal map is model-space (_msn), no tangents */
    /* ---- contract v1.3 (B5, 2026-12-08): fields marked [v1.3] below; layout sizes unchanged ---- */
    OSK_MAT_REFRACTION = 1u << 17,      /* refraction-only surface (SLSF1 Refraction, bit 15, on a lighting shader, or
                                           diffuse == normal map; e.g. campfire/torch/forge heat shimmer). Skyrim draws it
                                           only as a screen-space distortion: a runtime without a distortion pass must
                                           SKIP it. env_scale = refraction strength. */
    OSK_MAT_EFFECT_FALLOFF = 1u << 18,  /* EFFECT, SLSF1 Use_Falloff: specular[0..3] = falloff start, falloff stop
                                           (cosines of the view angle, compared with |dot(N, V)|), start opacity, stop
                                           opacity. f = sat((|N.V| - stop) / (start - stop));
                                           alpha *= lerp(stop_opacity, start_opacity, f). (Formula from community
                                           reconstructions of Skyrim's effect shader, not verified on LE binaries.) */
    OSK_MAT_SOFT_EFFECT = 1u << 19,     /* EFFECT, SLSF1 Soft_Effect: soft-particle depth fade,
                                           alpha *= sat((scene_depth - frag_depth) / param_h[0]) (units) */
    OSK_MAT_EFFECT_LIT = 1u << 20,      /* EFFECT, SLSF2 Effect_Lighting: colour *= lerp(1, the weather's effect lighting
                                           (1 indoors), effect_lighting / 255) (Skyrim's PropertyColor) */
    OSK_MAT_PALETTE_COLOR = 1u << 21,   /* EFFECT, greyscale-to-palette colour: rgb comes from the palette texture
                                           (key in env_mask_key) indexed by the source texture's grey value (u);
                                           v = base colour red (vertex colour x BaseColor x scale; community
                                           reconstruction, unverified on LE binaries) */
    OSK_MAT_PALETTE_ALPHA = 1u << 22,   /* EFFECT, greyscale-to-palette alpha: alpha from the palette, same lookup */
    OSK_MAT_SOFT_LIGHT = 1u << 23,      /* LIT, SLSF2 Soft_Lighting: wrap term, param_h[0] = LightingEffect1 */
    OSK_MAT_RIM_LIGHT = 1u << 24,       /* LIT, SLSF2 Rim_Lighting: rim power param_h[1] = LightingEffect2 */
    OSK_MAT_SHADER_ANIM = 1u << 25,     /* the shader property has a controller (UV scroll, colour/alpha fade, e.g.
                                           clouds, fire). Stored values are the rest state. [v1.7] The tracks the
                                           converter could map are in the mesh's OskMatAnimTable (OSK_MESH_F_MATANIM). */
    OSK_MAT_SUBSURFACE = 1u << 26,      /* [v1.8] SKIN / FACEGEN: env_mask_key = the derived subsurface + specular
                                           texture (see "[v1.8] skin subsurface / specular" below) */
    OSK_MAT_LOD_SNOW = 1u << 28,        /* RUNTIME HINT, never stored by the converter: class LOD, set by the residency
                                           layer on a mesh listed in lodsnow.osk (osk/lodsnow.h, T-LODSNOW): vertex colour
                                           alpha = snow mark, specular[0..2] = snow colour */
    OSK_MAT_AT_SOLID = 1u << 27,        /* RUNTIME HINT, never stored by the converter: set by the residency layer on an
                                           OSK_MAT_ALPHA_TEST material listed in atsolid.osk (osk/atsolid.h, T-ALPHA):
                                           its alpha test never discards, so the renderer may draw it opaque */
    OSK_MAT_NO_ZTEST = 1u << 30,        /* RUNTIME HINT, never stored by the converter: drawn through everything (an EFSH whose
                                           particles ask for the depth function "always": whom Detect Life shows) */
    OSK_MAT_LAYER_PARALLAX = 1u << 29   /* [v1.11] LIT_NM, Skyrim's multi-layer parallax (shader type 11: ice cave walls,
                                           glaciers, frozen ground, Windhelm / Riften windows). glow_key = the inner
                                           layer texture (slot 6), env_scale = inner thickness, sky_object = refraction
                                           scale * 255, effect_lighting / sky_layer = inner uv scale x / y as s8 / 16.
                                           Always OSK_MAT_SPECULAR (specular colour 0 when Skyrim had none): the
                                           renderer derives the view vector from the specular half vector.
                                           Opt-in: osk-mesh --layer-parallax (scripts/build_mlp_fix.sh) writes it,
                                           the game draws it with ux0:data/opensk/gfx_mlp_on only. */
};

/* RUNTIME HINT, never stored by the converter: set by the residency layer on the water of the meshes in asset/water_flow.inc.
 * Its waves go along the mesh's own texture coordinates and not in the directions of the world (Skyrim's "Vertex UV"). */
#define OSK_MAT_WATER_FLOW (1u << 31)

/* OskMaterial.clamp_mode bits (0 = wrap S and T, the common case). From Skyrim's TextureClampMode v
 * (0 clampS/clampT, 1 clampS/wrapT, 2 wrapS/clampT, 3 wrapS/wrapT): CLAMP_S = !(v & 2), CLAMP_T = !(v & 1). */
enum { OSK_CLAMP_S = 1u << 0, OSK_CLAMP_T = 1u << 1 };

/* OskSubmesh.flags */
enum {
    OSK_SUBMESH_BILLBOARD = 1u << 0, /* came from NiBillboardNode: geometry stored static, runtime may face camera */
    OSK_SUBMESH_ANIMATED = 1u << 1,  /* [v1.3] the shape or an ancestor node has a controller (transform/visibility/
                                        morph, NiBSAnimationNode; e.g. birds, bats, catapult arms, shrine rings,
                                        sharpening wheels): stored at the bind pose. Sequence managers alone (doors,
                                        chests: NiControllerManager / NiMultiTargetTransformController) do not set
                                        it. Informational: draw at the bind pose unless the runtime animates it. */
    OSK_SUBMESH_NO_SUN = 1u << 3,    /* the model's own walls and roof keep the sun off it (osk-mesh --sun-split):
                                        outdoors, drawn without the sun */
    OSK_SUBMESH_SKIN_BAKED = 1u << 2, /* [v1.3] from a skinned shape in a static NIF (pine-tree wind bones, cloth
                                        banners, cobwebs, dead animals): baked at the skin BIND pose into static
                                        geometry. Draw as static. */
    OSK_SUBMESH_WEAPON_BLOOD = 1u << 4 /* issue #4: weapon blood. A shape whose shader has SLSF2 Weapon_Blood (bit 17;
                                        the executioner's anim-object axe, BloodFx), or, for a model under
                                        meshes/weapons/ without one, a shell the converter makes over the blade / head
                                        (the far 55% of the +Y length, UVs projected on XY) with the same material as
                                        BloodFx (effect, textures/blood/bloodedge01.dds; Skyrim's engine puts that
                                        texture on a weapon that struck flesh, no record names it). Drawn only while
                                        the weapon is bloody, its alpha scaled per draw (OskDrawItem.tint[3]). A
                                        runtime without weapon blood must SKIP it (the resource layer lists these
                                        submeshes apart: osk_res_mesh_blood_subs). */
};
/* Bits 8-11: 1 + which arrow of a quiver a submesh is (its shapes "Arrow:0", "Arrow1" ... "Arrow7"), 0 = none. Only in the
 * quivers osk-mesh --quivers makes (arrows.osk): they stand under their path's key ^ OSK_QUIVER_KEY, apart from the plain
 * mesh of the same model, whose arrows are one submesh. */
#define OSK_SUBMESH_ARROW_SHIFT 8
#define OSK_SUBMESH_ARROW(flags) ((flags) >> OSK_SUBMESH_ARROW_SHIFT & 15u)
#define OSK_QUIVER_KEY 0x5EC0A220A5B0A57Bull
/* A plant or nest once it is picked (osk-mesh --picked, picked.osk): under its path's key ^ OSK_PICKED_KEY; none for a model
 * that keeps its look. */
#define OSK_PICKED_KEY 0x31C6D0F7A9E2485Dull
/* Arrows and bolts that lie about (osk-mesh --picked, picked.osk; TESV.exe 0x496250): one alone is without its quiver, of a
 * stack as many are in it as there are. Under their path's key ^ OSK_STACK_KEY(how many); none where the plain mesh does. */
#define OSK_STACK_MAX 7
#define OSK_STACK_KEY(n) (0x6B1F94D2C83E57A1ull + (n))
/* Limp things that are no people lie as they were left (REFR XRGD; osk-mesh --picked, picked.osk): corpses to search, game on a
 * table. Each pose is a mesh; the payload of this key (OSK_ASSET_RAW) has which reference has which, sorted by reference. */
#define OSK_POSED_KEY_PATH "posed/refs.tbl"
typedef struct OskPosedRef { u32 ref, mesh_lo, mesh_hi; } OskPosedRef;

/* Shapes the converter DROPS since v1.3 (never drawn by Skyrim in game, counted in meshes_report):
 *  - shapes named "EditorMarker*" or under such a node (Creation Kit previews: furniture horses/drivers, FX bird
 *    and pine-dropping volumes, cloud placement beams, critter paths);
 *  - shapes referenced by a NiPSysMeshEmitter (particle emitter source meshes).
 * Particle systems (NiParticleSystem) were never converted. */

/* Coarse shader class, picks the GXP program family (see engine/shaders). */
typedef enum OskShaderClass {
    OSK_SHADER_LIT = 0,      /* default BSLightingShader */
    OSK_SHADER_LIT_NM = 1,   /* normal mapped */
    OSK_SHADER_FOLIAGE = 2,  /* alpha-tested, two-sided, wind */
    OSK_SHADER_EFFECT = 3,   /* unlit / additive FX */
    OSK_SHADER_SKIN = 4,
    OSK_SHADER_HAIR = 5,
    OSK_SHADER_WATER = 6,
    OSK_SHADER_SKY = 7,
    OSK_SHADER_LOD = 8,      /* distant LOD (.btr/.bto), cheapest path */
    OSK_SHADER_FACEGEN = 9,  /* [v1.6] BSLightingShaderProperty type 4 (FaceGen head) WITH a FaceGen tint texture (texture
                                set slot 6): glow_key = facetint texture, env_key = detail map (slot 3, 0 = none), see
                                "[v1.6] actor shading" below. Type 4 without a tint texture keeps LIT / LIT_NM. */
    OSK_SHADER_EYE = 10,     /* [v1.8] BSLightingShaderProperty type 16 (Eye_Environment_Mapping): env_key = eye cube map
                                (slot 4), env_mask_key = environment mask (slot 5, 0 = none), env_scale = eye cubemap
                                scale. Readers that do not know the class draw it as before (normal-mapped skinned). */
    OSK_SHADER_MAP_CLOUD = 11 /* the map screen's cloud bank (osk/worldmap.h), normal_key = the land's height */
} OskShaderClass;

/* ---- [v1.6] actor shading (T-CHARS, 2026-12-09) ----
 * Shader classes SKIN (BSLightingShaderProperty type 5, skin tint) and HAIR (type 6, hair tint) store the NIF's tint colour
 * (nif.xml "Skin Tint Color" / "Hair Tint Color", Color3) as bytes min(round(c * 128), 255) (range 0 .. 1.99: FaceGen hair
 * tints are 2 * the NPC's HCLF colour / 255, so light hair exceeds 1) in the three u8 fields after clamp_mode, which are
 * EFFECT / SKY only otherwise: effect_lighting = r, sky_object = g, sky_layer = b (osk_material_tint).
 * Converters before v1.6 wrote 0, 0, 0 there; readers treat 0,0,0 as "no tint" (white).
 * Shading (reconstruction of Skyrim's BSLightingShader, Community Shaders package/Shaders/Lighting.hlsl):
 *   HAIR     base.rgb *= lerp(1, tint, vertex colour green)  (the vertex colour is the tint mask, not a multiplier)
 *   SKIN     base.rgb = c*c + 2*T*c*(1 - c)  (FACEGEN_RGB_TINT, overall ~1.01 scale dropped), T = the ACTOR's skin colour
 *            (NPC_ QNAM, per draw); the NIF value (white on vanilla bodies) is NOT used as T.
 *   FACEGEN  base.rgb = (c*c + 2*t*c*(1 - c)) * detail, t = facetint texture, detail = 3.984375 * (detail map + 1/255)
 *            (1 without a detail map). */

/* ---- [v1.8] skin subsurface / specular + eyes (T-CHARS2, 2026-12-09) ----
 * Skyrim LE's FaceGen (technique 4) and SkinTint (5) pixel shaders (Skyrim - Shaders.bsa lighting/059 p800c07,
 * pa00c07, disassembled) add two terms to the base colour combine of [v1.6]:
 *   soft light  light += DirLightColor * sat(smoothstep(sat((N.L + w) / (1 + w))) - smoothstep(sat(N.L))) * SubSurface.rgb
 *               (w = LightingEffect1 = param_h[0], only with SLSF2 Soft_Lighting; SubSurface = texture set slot 2, _sk)
 *   specular    colour += pow(sat(N.H), gloss) * DirLightColor * Specular.r * strength * SpecularColor
 *               (model-space normal shapes: Specular = slot 7, _s; tangent-space normal shapes: normal map alpha)
 * Both maps travel as ONE derived texture: OskMaterial.env_mask_key = osk_path_key("<sk path>|<s path>") (normalised
 * texture paths joined by '|', either side may be empty), flag OSK_MAT_SUBSURFACE. osk-tex builds it as RGBA8
 * (rgb = _sk, black without one; a = _s red, 0 = no specular without one), level 0 = the larger source size capped at 256.
 * Eyes (class EYE, technique 16 p2000c01): colour += cube(reflect(-V, N)) * mask * env_scale * diffuse light, mask =
 * env mask red (slot 5), else the normal map alpha. */

typedef struct OskMaterial {
    u64 diffuse_key;   /* texture key (osk_path_key of the .dds path), 0 = none (white) */
    u64 normal_key;
    u64 glow_key;
    u64 env_key;
    u64 env_mask_key;  /* env map mask / effect palette; [v1.8] SKIN / FACEGEN with OSK_MAT_SUBSURFACE: derived subsurface +
                          specular texture; EYE: env mask */
    u32 flags;         /* OSK_MAT_* */
    u8 shader_class;   /* OskShaderClass */
    u8 alpha_ref;      /* 0..255 */
    u8 blend_src;      /* NiAlphaProperty src blend (0..10, NiAlphaProperty::AlphaFunction) */
    u8 blend_dst;
    f32 uv_offset[2];
    f32 uv_scale[2];
    f32 emissive[4];   /* rgb, multiplier */
    f32 specular[4];   /* rgb, glossiness */
    f32 alpha;         /* material alpha */
    f32 env_scale;
    u8 clamp_mode;     /* OSK_CLAMP_* bits, 0 = wrap both */
    u8 effect_lighting; /* [v1.3] EFFECT: BSEffectShaderProperty lighting influence 0..255 (see OSK_MAT_EFFECT_LIT).
                           [v1.6] SKIN / HAIR: tint red (osk_material_tint) */
    u8 sky_object;     /* [v1.3] SKY (BSSkyShaderProperty) sky object type: 0 texture, 1 sun glare, 2 sky (dome),
                          3 clouds, 5 stars, 7 moon/stars mask; [v1.6] SKIN / HAIR: tint green; 0 otherwise */
    u8 sky_layer;      /* [v1.3] SKY clouds (sky_object 3): index of the cloud shape in scene-graph order within the
                          NIF (meshes/sky/clouds.nif: 29 shapes "01_CDUpper_04" .. "15_...", sorted by name = 29
                          WTHR cloud layers ?0TX, OskEnvCloud.layer 0..28). Shape index == WTHR layer is inferred
                          from the matching count, not verified in game. [v1.6] SKIN / HAIR: tint blue. 0 otherwise. */
    u16 param_h[2];    /* [v1.3] half floats. LIT/LIT_NM/FOLIAGE/SKIN/HAIR: [0] LightingEffect1 (soft-light wrap),
                          [1] LightingEffect2 (rim power), always stored (OSK_MAT_SOFT_LIGHT / RIM_LIGHT say whether
                          Skyrim enables the term). EFFECT: [0] soft falloff depth (units), [1] 0. */
} OskMaterial;
OSK_STATIC_ASSERT(sizeof(OskMaterial) == 112, "OskMaterial size");
/* A metal or a glass that mirrors its surroundings (Skyrim's environment map technique 1): colour += cube(reflect(-V, N)) *
 * mask * env_scale * diffuse light, mask = env_mask_key's red, or without one the normal map's alpha. */
static inline int osk_material_shines(const OskMaterial *m) {
    return (m->flags & OSK_MAT_ENV_MAP) && (m->flags & OSK_MAT_NORMAL_MAP) && m->env_key && m->env_scale > 0.0f &&
           (m->shader_class == OSK_SHADER_LIT || m->shader_class == OSK_SHADER_LIT_NM || m->shader_class == OSK_SHADER_FOLIAGE) &&
           !(m->flags & (OSK_MAT_EFFECT | OSK_MAT_TREE_ANIM | OSK_MAT_MODEL_SPACE_NORMALS | OSK_MAT_LAYER_PARALLAX));
}

/* Skyrim's multi-layer parallax (shader type 11: ice walls, glaciers, windows) without its cost: both layers in one texture, made
 * by osk-tex under this key (tools/oskc/subspec.h Layered). A material that stands still, mirrors nothing and does not glow takes it
 * for its diffuse texture where there is one: outer texture and normal map together tell these from the plain ones. */
static inline u64 osk_layers_key(u64 outer, u64 normal) { return (outer ^ (normal * 0x9e3779b97f4a7c15ull) ^ 0x6c61796572730000ull) & 0x7FFFFFFFFFFFFFFFull; }
static inline int osk_material_layered(const OskMaterial *m) {
    return m->diffuse_key && m->normal_key && !m->glow_key && (m->shader_class == OSK_SHADER_LIT || m->shader_class == OSK_SHADER_LIT_NM) &&
           !(m->flags & (OSK_MAT_ENV_MAP | OSK_MAT_EFFECT | OSK_MAT_TREE_ANIM | OSK_MAT_MODEL_SPACE_NORMALS | OSK_MAT_LAYER_PARALLAX));
}

/* [v1.11] multi-layer parallax parameters of an OSK_MAT_LAYER_PARALLAX material: inner thickness (Skyrim units of
 * 1/1024 uv per unit of view slope), refraction scale, inner layer uv scale (x, y). */
static inline void osk_material_layer_parallax(const OskMaterial *m, f32 out[4]) {
    out[0] = m->env_scale;
    out[1] = m->sky_object / 255.0f;
    out[2] = (s8)m->effect_lighting / 16.0f;
    out[3] = (s8)m->sky_layer / 16.0f;
}

/* [v1.6] SKIN / HAIR tint colour (see "[v1.6] actor shading"); white for other classes and pre-v1.6 data. */
static inline void osk_material_tint(const OskMaterial *m, f32 rgb[3]) {
    if ((m->shader_class == OSK_SHADER_SKIN || m->shader_class == OSK_SHADER_HAIR) &&
        (m->effect_lighting | m->sky_object | m->sky_layer)) {
        rgb[0] = m->effect_lighting / 128.0f;
        rgb[1] = m->sky_object / 128.0f;
        rgb[2] = m->sky_layer / 128.0f;
    } else {
        rgb[0] = rgb[1] = rgb[2] = 1.0f;
    }
}

typedef struct OskSubmesh {
    u32 vertex_first;   /* first vertex of this submesh's range */
    u32 vertex_count;   /* <= 65536 */
    u32 index_first;    /* first index in the mesh index array */
    u32 index_count;    /* multiple of 3 */
    u16 material;       /* index into OskMaterial[] */
    u16 flags;          /* OSK_SUBMESH_* */
    f32 sphere[4];      /* object-space bounding sphere (xyz, r) */
} OskSubmesh;
OSK_STATIC_ASSERT(sizeof(OskSubmesh) == 36, "OskSubmesh size");

typedef struct OskMeshHeader {
    u32 magic;          /* OSK_MESH_MAGIC */
    u16 version;        /* OSK_MESH_VERSION */
    u16 vertex_format;  /* OskVertexFormat */
    u32 vertex_count;
    u32 index_count;
    u16 submesh_count;
    u16 material_count;
    u16 vertex_stride;
    u16 flags;
    f32 bounds_min[3];  /* object-space AABB, Skyrim units */
    f32 bounds_max[3];
    f32 sphere[4];
    f32 pos_scale[3];   /* dequantisation, see OSK_VF_STATIC */
    f32 pos_bias[3];
    u32 submesh_offset;
    u32 material_offset;
    u32 vertex_offset;
    u32 index_offset;
    u32 reserved[2];
} OskMeshHeader;
OSK_STATIC_ASSERT(sizeof(OskMeshHeader) == 112, "OskMeshHeader size");

/* ---- [v1.5] per-mesh LOD levels (T-E6, 2026-12-08) ----
 * Built offline by the converter (meshoptimizer simplification of each submesh's index list over the same vertices,
 * vertex-cache optimised). OskMeshHeader.flags & OSK_MESH_F_LODS => header.reserved[0] = payload offset of an
 * OskMeshLodTable (never set together with OSK_MESH_F_SKINNED, whose reserved[0] is the skin header). After the
 * table: OskMeshLodRange ranges[level_count][submesh_count]; index_first is into the same u16 index array as the
 * base submeshes (header.index_offset), indices relative to OskSubmesh.vertex_first.
 * error[l] = largest object-space geometric deviation (Skyrim units, before the ref's scale) of level l + 1 from
 * full detail, the same value for every submesh so they switch together. A renderer may draw level l + 1 when
 * error[l] * ref_scale * proj_scale / distance (projected error in pixels) is below its threshold. error[] is
 * non-decreasing. A level whose range has index_count 0 draws nothing for that submesh. */
#define OSK_MESH_F_LODS 0x0002u     /* OskMeshHeader.flags (OSK_MESH_F_SKINNED = 0x0001 in skin.h) */
#define OSK_MESH_LOD_MAGIC OSK_FOURCC('O', 'S', 'K', 'D')
#define OSK_MESH_MAX_LODS 2

typedef struct OskMeshLodTable {
    u32 magic;          /* OSK_MESH_LOD_MAGIC */
    u16 level_count;    /* 1..OSK_MESH_MAX_LODS */
    u16 submesh_count;  /* == header.submesh_count */
    f32 error[OSK_MESH_MAX_LODS]; /* object-space error of level 1..level_count (units); unused entries 0 */
    u32 reserved[2];
} OskMeshLodTable;      /* 24 B, followed by OskMeshLodRange[level_count * submesh_count] */
OSK_STATIC_ASSERT(sizeof(OskMeshLodTable) == 24, "OskMeshLodTable size");

typedef struct OskMeshLodRange {
    u32 index_first;    /* into the mesh index array */
    u32 index_count;    /* multiple of 3 */
} OskMeshLodRange;
OSK_STATIC_ASSERT(sizeof(OskMeshLodRange) == 8, "OskMeshLodRange size");

/* ---- [v1.9] L4 object-LOD cell ranges (T-LODRANGE) ----
 * OSK_MESH_F_LODCELLS => header.reserved[0] points to OskMeshLodTable, even when there are no simplified levels
 * (level_count = 0, OSK_MESH_F_LODS clear). OskMeshLodTable.reserved[0] is the 16-byte-aligned payload offset of
 * OskMeshCellRange[1 + level_count][submesh_count]. Level 0 is the base; levels 1..level_count match the v1.5 table.
 * Each row contains 17 ABSOLUTE u16-index offsets, in the same array at header.index_offset. Offsets are monotone,
 * multiples of 3; offsets[0]/[16] equal that submesh/level's index_first / index_first + index_count. Empty cells
 * repeat an offset. Cell c = y*4+x (SW first); triangles belong to the cell containing their world-xy centroid,
 * clamped to [0,3] on each axis for geometry reaching outside the block. Each cell is cache-optimized separately.
 * No triangles are clipped, duplicated or removed. A triangle straddling a cell edge follows its centroid.
 * Only .bto level 4 uses this table. .bto vertices are world-space; block origin comes from its filename.
 * Old readers ignore the flag/extension and draw the entire existing base/v1.5 index list. Old paks have no flag
 * and new readers use the fragment-cut fallback. Independent of material animation (header.reserved[1]). */
#define OSK_MESH_F_LODCELLS 0x0008u
#define OSK_MESH_LOD_CELLS 16u
typedef struct OskMeshCellRange {
    u32 offsets[OSK_MESH_LOD_CELLS + 1];
} OskMeshCellRange;
OSK_STATIC_ASSERT(sizeof(OskMeshCellRange) == 68, "OskMeshCellRange size");


/* ---- [v1.7] material animation tracks (T-FXANIM, 2026-12-09) ----
 * Skyrim animates shader values with controllers on the shader property (BSEffectShaderPropertyFloatController /
 * ColorController, BSLightingShaderPropertyFloatController / ColorController) or the NiAlphaProperty
 * (BSNiAlphaPropertyTestRefController): waterfalls, rapids and river foam scroll their UVs, smoke / fog / dust cards
 * scroll and fade, candle and fire glows pulse their emissive multiple. The converter turns each into a TRACK: a
 * piecewise-linear curve (keys resampled from the NIF's linear / quadratic / constant keys; falloff angles converted from
 * degrees to the cosines OskMaterial stores) plus NiTimeController timing.
 *
 * OskMeshHeader.flags & OSK_MESH_F_MATANIM => header.reserved[1] = payload offset (16-byte aligned) of an
 * OskMatAnimTable, followed by OskMatAnimMaterial[material_count], OskMatAnimTrack[track_count],
 * OskMatAnimKey[key_count] (each array starts right after the previous one; all sizes are multiples of 4).
 * Independent of OSK_MESH_F_LODS / OSK_MESH_F_SKINNED (which use reserved[0]). Paks written before v1.7 have the flag
 * clear and reserved[1] = 0: they load unchanged and draw at the rest state, exactly as before. Runtime-built synthetic
 * meshes (engine/world/synth_mesh.h) keep their kind in reserved[1] with the flag clear; readers must test the flag.
 *
 * Evaluation (runtime, once per frame per animated material, clock = OskFrameView.time_seconds):
 *   t = clock * frequency + phase;            then by cycle, with span = stop - start:
 *     LOOP     t = start + mod(t - start, span)               (span <= 0: t = start)
 *     REVERSE  ping-pong: u = mod(t - start, 2 span); t = start + (u < span ? u : 2 span - u)
 *     CLAMP    t = clamp(t, start, stop)
 *   value = linear interpolation between the two keys around t (keys sorted by time; two keys with the same time make a
 *   step; before the first / after the last key: that key's value).
 * The material's animated state starts from its OskMaterial rest values; each track (in table order) overwrites its
 * target field (see OSK_MATANIM_*); the uniform block is then derived from that state exactly as from the rest
 * material. Untouched fields keep their rest values. Controllers are evaluated on the global clock (Skyrim's APP_TIME;
 * one-shot CLAMP tracks therefore sit at their end value once the clock passed `stop`).
 * Unsupported controlled variables (refraction strength, environment map scale) are dropped by the converter and
 * counted in its report. */
#define OSK_MESH_F_MATANIM 0x0004u   /* OskMeshHeader.flags: reserved[1] = OskMatAnimTable offset */
/* ---- [v1.10] camera-facing billboards (issue #4, 2026-12-17) ----
 * Shapes under a NiBillboardNode (fire flame cards, glows, smoke planes, light shafts) turn to the camera in Skyrim; the
 * geometry is stored at the node's rest transform (OSK_SUBMESH_BILLBOARD). Since v1.10 the converter puts the shapes of
 * each billboard node in submeshes of their own and records the node's frame, so a renderer can turn them:
 *   OskMeshHeader.flags & OSK_MESH_F_BILLBOARDS => the LAST 16 bytes of the payload are an OskMeshBillboardFooter; its
 *   offset (16-byte aligned) points to OskMeshBillboard[count], sorted by submesh, one per billboard submesh.
 * The footer needs no header slot (reserved[0..1] are taken), so it combines with every other table. Readers that do not
 * know the flag draw the shapes at rest, as before.
 * Turning (object space, about `pivot`; R maps the rest frame to the turned one; the stored vertices are already in object
 * space, so the draw's matrix becomes world * T(pivot) * R * T(-pivot)): engine/world/billboard.h has the rule of each of the
 * NIF's modes (`nif_mode`). `facing` is the node's axis that is turned to the camera: its Z, or its Y in the mode 5
 * (signed like the shapes' mean normal); `up` the node's Y, or Z. (Before effects v8 / meshes v8: the axis along which the
 * shapes are thinnest.)
 *   OSK_BILLBOARD_FACE      the modes 0, 2, 3, 4
 *   OSK_BILLBOARD_UP        the modes 1, 5, 9: `up` stays exactly where it belongs.
 *   OSK_BILLBOARD_BALL      (effects v15) no billboard: the shapes on one of the loose balls that an explosion throws out of its
 *                           model (osk/particles.h OSK_PSYS_BALL). pivot = the ball's middle, facing = its radius, mass, friction,
 *                           up = its restitution, linear and angular damping. */
#define OSK_MESH_F_BILLBOARDS 0x0010u
#define OSK_MESH_BILLBOARD_MAGIC OSK_FOURCC('O', 'S', 'K', 'N')
enum { OSK_BILLBOARD_FACE = 0, OSK_BILLBOARD_UP = 1, OSK_BILLBOARD_BALL = 2 };

typedef struct OskMeshBillboard {
    u16 submesh;        /* index into OskSubmesh[] (OSK_SUBMESH_BILLBOARD set) */
    u8 mode;            /* OSK_BILLBOARD_* */
    u8 nif_mode;        /* the NIF's BillboardMode (information) */
    f32 pivot[3];       /* node origin, object space */
    f32 facing[3];      /* unit, object space */
    f32 up[3];          /* unit, object space, orthogonal to facing */
} OskMeshBillboard;     /* 40 B */
OSK_STATIC_ASSERT(sizeof(OskMeshBillboard) == 40, "OskMeshBillboard size");

typedef struct OskMeshBillboardFooter {
    u32 magic;          /* OSK_MESH_BILLBOARD_MAGIC */
    u32 offset;         /* payload offset of OskMeshBillboard[count] */
    u32 count;
    u32 reserved;
} OskMeshBillboardFooter; /* 16 B, the last bytes of the payload */
OSK_STATIC_ASSERT(sizeof(OskMeshBillboardFooter) == 16, "OskMeshBillboardFooter size");

/* Validated billboard table of an OSKM payload of `size` bytes (NULL when absent or malformed), count in *n. */
static inline const OskMeshBillboard *osk_mesh_billboards(const OskMeshHeader *h, u32 size, u32 *n) {
    *n = 0;
    if (!(h->flags & OSK_MESH_F_BILLBOARDS) || size < sizeof *h + sizeof(OskMeshBillboardFooter)) return 0;
    const OskMeshBillboardFooter *f = (const OskMeshBillboardFooter *)((const u8 *)h + size - sizeof *f);
    if (f->magic != OSK_MESH_BILLBOARD_MAGIC || (f->offset & 15u) || !f->count ||
        (u64)f->offset + (u64)f->count * sizeof(OskMeshBillboard) > size - sizeof *f)
        return 0;
    const OskMeshBillboard *b = (const OskMeshBillboard *)((const u8 *)h + f->offset);
    for (u32 i = 0; i < f->count; i++)
        if (b[i].submesh >= h->submesh_count) return 0;
    *n = f->count;
    return b;
}

/* OskMeshHeader.flags, RUNTIME ONLY (T-ACTORLOD, never stored by a converter): reserved[1] = payload offset of the
 * OskMeshLodTable of the attached osk/actorlod.h sidecar entry of a skinned mesh. */
#define OSK_MESH_F_ACTORLOD 0x0100u
#define OSK_MATANIM_MAGIC OSK_FOURCC('O', 'S', 'K', 'A')
#define OSK_MATANIM_VERSION 1
#define OSK_MATANIM_MAX_KEYS 32      /* keys per track (the converter resamples longer curves) */
#define OSK_MATANIM_MAX_TRACKS 8     /* tracks per material (in one state, see OskMatAnimTrack.state) */
#define OSK_MATANIM_MAX_STATE_TRACKS 128 /* ... in all its states together */

/* OskMatAnimTrack.target: the OskMaterial field the track drives (components 1 unless noted) */
enum {
    OSK_MATANIM_UV_OFFSET_U = 0,     /* uv_offset[0] */
    OSK_MATANIM_UV_OFFSET_V = 1,     /* uv_offset[1] */
    OSK_MATANIM_UV_SCALE_U = 2,      /* uv_scale[0] */
    OSK_MATANIM_UV_SCALE_V = 3,      /* uv_scale[1] */
    OSK_MATANIM_EMISSIVE_MULT = 4,   /* emissive[3] (effects: BaseColorScale; lit: emissive multiple) */
    OSK_MATANIM_ALPHA = 5,           /* alpha (effects: base colour alpha) */
    OSK_MATANIM_EMISSIVE_COLOR = 6,  /* emissive[0..2], 3 components */
    OSK_MATANIM_FALLOFF_START = 7,   /* EFFECT falloff: specular[0] (cosine) */
    OSK_MATANIM_FALLOFF_STOP = 8,    /* specular[1] (cosine) */
    OSK_MATANIM_FALLOFF_START_OPACITY = 9,  /* specular[2] */
    OSK_MATANIM_FALLOFF_STOP_OPACITY = 10,  /* specular[3] */
    OSK_MATANIM_SPECULAR_COLOR = 11, /* LIT: specular[0..2] = value * aux[0] (aux[0] = rest specular strength), 3 comp. */
    OSK_MATANIM_SPECULAR_STRENGTH = 12, /* LIT: specular[0..2] = aux[0..2] (rest specular colour) * value */
    OSK_MATANIM_GLOSSINESS = 13,     /* LIT: specular[3] */
    OSK_MATANIM_ALPHA_TEST_REF = 14, /* alpha_ref, 0..255 (only meaningful with OSK_MAT_ALPHA_TEST) */
    OSK_MATANIM_TARGET_COUNT = 15
};

/* OskMatAnimTrack.cycle (NiTimeController cycle type) */
enum { OSK_MATANIM_LOOP = 0, OSK_MATANIM_REVERSE = 1, OSK_MATANIM_CLAMP = 2 };

typedef struct OskMatAnimTable {
    u32 magic;              /* OSK_MATANIM_MAGIC */
    u16 version;            /* OSK_MATANIM_VERSION */
    u16 material_count;     /* animated materials (entries of OskMatAnimMaterial) */
    u16 track_count;
    u16 key_count;
    u32 reserved;
} OskMatAnimTable;          /* 16 B */
OSK_STATIC_ASSERT(sizeof(OskMatAnimTable) == 16, "OskMatAnimTable size");

typedef struct OskMatAnimMaterial {
    u16 material;           /* index into OskMaterial[] (each animated material appears once) */
    u16 track_first;        /* into OskMatAnimTrack[] */
    u16 track_count;        /* 1..OSK_MATANIM_MAX_STATE_TRACKS */
    u16 reserved;
} OskMatAnimMaterial;       /* 8 B */
OSK_STATIC_ASSERT(sizeof(OskMatAnimMaterial) == 8, "OskMatAnimMaterial size");

typedef struct OskMatAnimTrack {
    u8 target;              /* OSK_MATANIM_* */
    u8 cycle;               /* OSK_MATANIM_LOOP / REVERSE / CLAMP */
    u8 components;          /* 1 or 3 */
    u8 flags;               /* 0 */
    u16 key_first;          /* into OskMatAnimKey[] */
    u16 key_count;          /* 1..OSK_MATANIM_MAX_KEYS */
    f32 frequency, phase;   /* NiTimeController (or the owning NiControllerSequence) */
    f32 start, stop;        /* seconds */
    f32 aux[3];             /* target-specific rest data (SPECULAR_COLOR / SPECULAR_STRENGTH), else 0 */
    u32 state;              /* 0 = always, else only while the mesh is in that state (osk/castart.h OSK_CAST_*; none said: idle) */
} OskMatAnimTrack;          /* 40 B */
OSK_STATIC_ASSERT(sizeof(OskMatAnimTrack) == 40, "OskMatAnimTrack size");

typedef struct OskMatAnimKey {
    f32 time;               /* seconds, non-decreasing within a track */
    f32 value[3];           /* scalar tracks use value[0] (value[1..2] = 0) */
} OskMatAnimKey;            /* 16 B */
OSK_STATIC_ASSERT(sizeof(OskMatAnimKey) == 16, "OskMatAnimKey size");

#endif
