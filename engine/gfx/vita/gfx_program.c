/* GXP program registry: embedded blobs -> patcher ids -> (vertex layout, blend) program pairs.
 * Uniform/sampler locations are resolved once here; per-draw code writes uniforms straight into the
 * reserved default uniform buffer at cached word offsets (f32 parameters). */
#include <stdio.h>
#include <string.h>

#include "shaders/embed_shaders.h"
#include "shaders/shader_abi.h"
#include "gfx_internal.h"

typedef struct VAttr {
    const char *name;
    u16 offset;
    u8 format, comps, stream;
} VAttr;

typedef struct VLayout {
    u16 stride, stride2;     /* stream 0 / stream 1 strides */
    u8 count;
    VAttr a[7];
} VLayout;

static const VLayout k_layouts[GFX_VL_COUNT] = {
    [GFX_VL_STATIC] = {20, 0, 4, {{"aPos", 0, SCE_GXM_ATTRIBUTE_FORMAT_S16, 3}, {"aNormal", 8, SCE_GXM_ATTRIBUTE_FORMAT_S8N, 3},
                              {"aUV", 12, SCE_GXM_ATTRIBUTE_FORMAT_F16, 2}, {"aColor", 16, SCE_GXM_ATTRIBUTE_FORMAT_U8N, 4}}},
    [GFX_VL_STATIC_NM] = {24, 0, 5, {{"aPos", 0, SCE_GXM_ATTRIBUTE_FORMAT_S16, 3}, {"aNormal", 8, SCE_GXM_ATTRIBUTE_FORMAT_S8N, 3},
                                 {"aUV", 12, SCE_GXM_ATTRIBUTE_FORMAT_F16, 2}, {"aColor", 16, SCE_GXM_ATTRIBUTE_FORMAT_U8N, 4},
                                 {"aTangent", 20, SCE_GXM_ATTRIBUTE_FORMAT_S8N, 4}}},
    [GFX_VL_SKINNED] = {32, 0, 7, {{"aPos", 0, SCE_GXM_ATTRIBUTE_FORMAT_S16, 3}, {"aNormal", 8, SCE_GXM_ATTRIBUTE_FORMAT_S8N, 3},
                               {"aUV", 12, SCE_GXM_ATTRIBUTE_FORMAT_F16, 2}, {"aColor", 16, SCE_GXM_ATTRIBUTE_FORMAT_U8N, 4},
                               {"aTangent", 20, SCE_GXM_ATTRIBUTE_FORMAT_S8N, 4}, {"aBones", 24, SCE_GXM_ATTRIBUTE_FORMAT_U8, 4},
                               {"aWeights", 28, SCE_GXM_ATTRIBUTE_FORMAT_U8N, 4}}},
    /* terrain: stream 1 = per-vertex splat weights of layers 1..4 (world.h weight_offset) */
    [GFX_VL_TERRAIN] = {16, 4, 4, {{"aPos", 0, SCE_GXM_ATTRIBUTE_FORMAT_S16, 3}, {"aNormal", 8, SCE_GXM_ATTRIBUTE_FORMAT_S8N, 3},
                                  {"aColor", 12, SCE_GXM_ATTRIBUTE_FORMAT_U8N, 4}, {"aWeights", 0, SCE_GXM_ATTRIBUTE_FORMAT_U8N, 4, 1}}},
    [GFX_VL_FLOAT] = {36, 0, 4, {{"aPos", 0, SCE_GXM_ATTRIBUTE_FORMAT_F32, 3}, {"aNormal", 12, SCE_GXM_ATTRIBUTE_FORMAT_F32, 3},
                             {"aUV", 24, SCE_GXM_ATTRIBUTE_FORMAT_F32, 2}, {"aColor", 32, SCE_GXM_ATTRIBUTE_FORMAT_U8N, 4}}},
    [GFX_VL_TEXT] = {24, 0, 4, {{"aPos", 0, SCE_GXM_ATTRIBUTE_FORMAT_F32, 2}, {"aUV", 8, SCE_GXM_ATTRIBUTE_FORMAT_F32, 2},
                            {"aColor", 16, SCE_GXM_ATTRIBUTE_FORMAT_U8N, 4}, {"aAdd", 20, SCE_GXM_ATTRIBUTE_FORMAT_U8N, 4}}},
    [GFX_VL_CLEAR] = {8, 0, 1, {{"aPos", 0, SCE_GXM_ATTRIBUTE_FORMAT_F32, 2}}},
    [GFX_VL_POS3] = {12, 0, 1, {{"aPos", 0, SCE_GXM_ATTRIBUTE_FORMAT_F32, 3}}},
    [GFX_VL_STATIC_SUN] = {20, 4, 5, {{"aPos", 0, SCE_GXM_ATTRIBUTE_FORMAT_S16, 3}, {"aNormal", 8, SCE_GXM_ATTRIBUTE_FORMAT_S8N, 3},
                                     {"aUV", 12, SCE_GXM_ATTRIBUTE_FORMAT_F16, 2}, {"aColor", 16, SCE_GXM_ATTRIBUTE_FORMAT_U8N, 4},
                                     {"aSun", 0, SCE_GXM_ATTRIBUTE_FORMAT_U8N, 4, 1}}},
    [GFX_VL_STATIC_NM_SUN] = {24, 4, 6, {{"aPos", 0, SCE_GXM_ATTRIBUTE_FORMAT_S16, 3}, {"aNormal", 8, SCE_GXM_ATTRIBUTE_FORMAT_S8N, 3},
                                        {"aUV", 12, SCE_GXM_ATTRIBUTE_FORMAT_F16, 2}, {"aColor", 16, SCE_GXM_ATTRIBUTE_FORMAT_U8N, 4},
                                        {"aTangent", 20, SCE_GXM_ATTRIBUTE_FORMAT_S8N, 4}, {"aSun", 0, SCE_GXM_ATTRIBUTE_FORMAT_U8N, 4, 1}}},
    /* T-PARTICLES: corners of the synthetic quad + one 32 B instance per particle (fx/particles.h OskParticleInst) */
    [GFX_VL_PARTICLE] = {20, 32, 5, {{"aPos", 0, SCE_GXM_ATTRIBUTE_FORMAT_S16, 3}, {"iPos", 0, SCE_GXM_ATTRIBUTE_FORMAT_F32, 4, 1},
                                    {"iColor", 16, SCE_GXM_ATTRIBUTE_FORMAT_U8N, 4, 1}, {"iRot", 20, SCE_GXM_ATTRIBUTE_FORMAT_S16N, 2, 1},
                                    {"iUV", 24, SCE_GXM_ATTRIBUTE_FORMAT_U16N, 4, 1}}},
};

static const char *const k_vu_names[GFX_UV_COUNT] = {
    [GFX_UV_MVP] = "uMVP", [GFX_UV_WORLD] = "uWorld", [GFX_UV_POS_SCALE] = "uPosScale", [GFX_UV_POS_BIAS] = "uPosBias",
    [GFX_UV_SUN_DIR_OBJ] = "uSunDirObj", [GFX_UV_SUN_DIR] = "uSunDir", [GFX_UV_SUN_COLOR] = "uSunColor",
    [GFX_UV_AMBIENT] = "uAmbient", [GFX_UV_FOG_PARAMS] = "uFogParams", [GFX_UV_UV_XFORM] = "uUVXform",
    [GFX_UV_SCREEN] = "uScreen", [GFX_UV_EXTRA] = "uExtra", [GFX_UV_CAM_POS] = "uCamPos",
};
static const char *const k_fu_names[GFX_UF_COUNT] = {
    [GFX_UF_FOG_COLOR] = "uFogColor", [GFX_UF_ALPHA_REF] = "uAlphaRef", [GFX_UF_CLEAR_COLOR] = "uClearColor",
};

typedef struct Registered {
    const char *name;
    const SceGxmProgram *gxp;
    SceGxmShaderPatcherId id;
} Registered;

static Registered s_reg[1024];
static u32 s_reg_count;
GfxProgram g_gfx_progs[GFX_MAX_PROGRAMS];
#define s_prog g_gfx_progs

static int register_blob(const char *name, const SceGxmProgram **gxp, SceGxmShaderPatcherId *id) {
    for (u32 i = 0; i < s_reg_count; i++)
        if (strcmp(s_reg[i].name, name) == 0) { *gxp = s_reg[i].gxp; *id = s_reg[i].id; return 0; }
    if (s_reg_count == OSK_ARRAY_COUNT(s_reg)) {
        static int logged_reg_full;
        if (!logged_reg_full) { logged_reg_full = 1; GFX_LOGE("shader blob registry full (%u) for '%s'", s_reg_count, name); }
        return -1;
    }
    u32 size = 0;
    const void *blob = osk_shader_blob(name, &size);
    if (!blob) { GFX_LOGE("shader blob '%s' not embedded", name); return -1; }
    const SceGxmProgram *p = (const SceGxmProgram *)blob;
    /* psp2cgc pads the file to 4 bytes: the header size may be up to 3 bytes smaller than the blob. */
    if (sceGxmProgramCheck(p) < 0 || sceGxmProgramGetSize(p) > size || size - sceGxmProgramGetSize(p) > 15) {
        GFX_LOGE("shader blob '%s' is not a valid GXP", name);
        return -1;
    }
    int err = sceGxmShaderPatcherRegisterProgram(g_gfx.patcher, p, id);
    if (err < 0) { GFX_LOGE("register %s: 0x%08X", name, err); return -1; }
    s_reg[s_reg_count].name = name; /* blob names live in .rodata of osk_shaders */
    {
        u32 n;
        const OskShaderBlob *all = osk_shader_blobs(&n);
        for (u32 i = 0; i < n; i++) if (all[i].data == blob) s_reg[s_reg_count].name = all[i].name;
    }
    s_reg[s_reg_count].gxp = p;
    s_reg[s_reg_count].id = *id;
    s_reg_count++;
    *gxp = p;
    return 0;
}

static void resolve_uniform(const SceGxmProgram *gxp, const char *name, GfxUniform *u) {
    memset(u, 0, sizeof *u);
    const SceGxmProgramParameter *p = sceGxmProgramFindParameterByName(gxp, name);
    if (!p || sceGxmProgramParameterGetCategory(p) != SCE_GXM_PARAMETER_CATEGORY_UNIFORM) return;
    /* Default uniform buffer = container 14; parameters in other containers are BUFFER[n] uniforms which
     * this renderer does not feed (yet). */
    if (sceGxmProgramParameterGetContainerIndex(p) != 14) {
        GFX_LOGE("uniform %s is in buffer container %u (unsupported)", name, sceGxmProgramParameterGetContainerIndex(p));
        return;
    }
    u->param = p;
    u->offset = (s16)sceGxmProgramParameterGetResourceIndex(p);
    u->f32 = sceGxmProgramParameterGetType(p) == SCE_GXM_PARAMETER_TYPE_F32;
    u32 arr = sceGxmProgramParameterGetArraySize(p);
    u->comps = (u16)(sceGxmProgramParameterGetComponentCount(p) * (arr ? arr : 1));
}

static s8 resolve_sampler(const SceGxmProgram *gxp, const char *name) {
    const SceGxmProgramParameter *p = sceGxmProgramFindParameterByName(gxp, name);
    if (!p || sceGxmProgramParameterGetCategory(p) != SCE_GXM_PARAMETER_CATEGORY_SAMPLER) return -1;
    return (s8)sceGxmProgramParameterGetResourceIndex(p);
}

/* NiAlphaProperty::AlphaFunction -> GXM factor: 0 ONE 1 ZERO 2 SRC_COLOR 3 INV_SRC_COLOR 4 DEST_COLOR
 * 5 INV_DEST_COLOR 6 SRC_ALPHA 7 INV_SRC_ALPHA 8 DEST_ALPHA 9 INV_DEST_ALPHA 10 SRC_ALPHA_SATURATE */
static SceGxmBlendFactor ni_factor(int f) {
    static const SceGxmBlendFactor k[11] = {
        SCE_GXM_BLEND_FACTOR_ONE, SCE_GXM_BLEND_FACTOR_ZERO, SCE_GXM_BLEND_FACTOR_SRC_COLOR,
        SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_COLOR, SCE_GXM_BLEND_FACTOR_DST_COLOR,
        SCE_GXM_BLEND_FACTOR_ONE_MINUS_DST_COLOR, SCE_GXM_BLEND_FACTOR_SRC_ALPHA,
        SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, SCE_GXM_BLEND_FACTOR_ONE /* (the picture's alpha is no alpha) */,
        SCE_GXM_BLEND_FACTOR_ZERO, SCE_GXM_BLEND_FACTOR_SRC_ALPHA_SATURATE};
    return (f >= 0 && f <= 10) ? k[f] : SCE_GXM_BLEND_FACTOR_ONE;
}

static void blend_info(int blend, SceGxmBlendInfo *b) {
    memset(b, 0, sizeof *b);
    b->colorMask = SCE_GXM_COLOR_MASK_ALL;
    b->colorFunc = b->alphaFunc = SCE_GXM_BLEND_FUNC_ADD;
    /* the alpha is the light of the opaque things there (inc_common.cg OSK_LIGHT): it stays */
    b->alphaSrc = SCE_GXM_BLEND_FACTOR_ZERO;
    b->alphaDst = SCE_GXM_BLEND_FACTOR_ONE;
    if (blend & 0x100) {
        b->colorSrc = ni_factor((blend >> 4) & 0xF);
        b->colorDst = ni_factor(blend & 0xF);
        return;
    }
    switch (blend) {
    case GFX_BLEND_ADD:
        b->colorSrc = SCE_GXM_BLEND_FACTOR_ONE;
        b->colorDst = SCE_GXM_BLEND_FACTOR_ONE;
        break;
    case GFX_BLEND_ADD_ALPHA:
        b->colorSrc = SCE_GXM_BLEND_FACTOR_SRC_ALPHA;
        b->colorDst = SCE_GXM_BLEND_FACTOR_ONE;
        break;
    case GFX_BLEND_MUL:
        b->colorSrc = SCE_GXM_BLEND_FACTOR_DST_COLOR;
        b->colorDst = SCE_GXM_BLEND_FACTOR_ZERO;
        break;
    case GFX_BLEND_DEPTH_ONLY: /* T-ALPHA depth pre-pass: no colour writes, no blending */
        b->colorMask = SCE_GXM_COLOR_MASK_NONE;
        b->colorSrc = SCE_GXM_BLEND_FACTOR_ONE;
        b->colorDst = SCE_GXM_BLEND_FACTOR_ZERO;
        break;
    default: /* GFX_BLEND_ALPHA */
        b->colorSrc = SCE_GXM_BLEND_FACTOR_SRC_ALPHA;
        b->colorDst = SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        break;
    }
}

/* gfx_program() is now static inline in gfx_internal.h */

/* E5 attribution: renderer category from the vertex program family, and the debug skip bits that drop it. */
static u8 program_category(const char *vs) {
    if (!strncmp(vs, "terrain", 7) || !strcmp(vs, "bringup_terrain_v")) return GFX_CAT_TERRAIN;
    if (!strncmp(vs, "sky", 3)) return GFX_CAT_SKY;
    if (!strncmp(vs, "water", 5)) return GFX_CAT_WATER;
    if (!strncmp(vs, "effect", 6)) return GFX_CAT_EFFECT;
    if (!strncmp(vs, "grass", 5)) return GFX_CAT_GRASS;
    if (!strncmp(vs, "treelod", 7)) return GFX_CAT_TREELOD;
    if (!strncmp(vs, "lod", 3)) return GFX_CAT_LOD; /* lod_v, lodmsn_v */
    if (strstr(vs, "skin")) return GFX_CAT_ACTOR;
    if (!strncmp(vs, "lit", 3) || !strncmp(vs, "foliage", 7) || !strcmp(vs, "bringup_static_v")) return GFX_CAT_STATIC;
    if (!strncmp(vs, "bringup_clear", 13) || !strncmp(vs, "bringup_text", 12) || !strncmp(vs, "ui", 2)) return GFX_CAT_UI;
    return GFX_CAT_OTHER;
}

static u32 program_skip_bits(const GfxProgram *p) {
    static const u32 k_cat_bit[] = {
        [GFX_CAT_OTHER] = 0, [GFX_CAT_TERRAIN] = OSK_GFX_DBG_SKIP_TERRAIN, [GFX_CAT_STATIC] = OSK_GFX_DBG_SKIP_STATIC,
        [GFX_CAT_ACTOR] = OSK_GFX_DBG_SKIP_ACTORS, [GFX_CAT_LOD] = OSK_GFX_DBG_SKIP_LOD,
        [GFX_CAT_TREELOD] = OSK_GFX_DBG_SKIP_TREELOD, [GFX_CAT_GRASS] = OSK_GFX_DBG_SKIP_GRASS,
        [GFX_CAT_WATER] = OSK_GFX_DBG_SKIP_WATER, [GFX_CAT_SKY] = OSK_GFX_DBG_SKIP_SKY, [GFX_CAT_EFFECT] = 0,
        [GFX_CAT_UI] = 0};
    if (p->cat == GFX_CAT_UI) return 0; /* clear, fade, overlay text: never skipped */
    u32 b = OSK_GFX_DBG_SKIP_ALL | k_cat_bit[p->cat];
    if (p->blend != GFX_BLEND_NONE && p->blend != GFX_BLEND_DEPTH_ONLY && p->cat != GFX_CAT_WATER && p->cat != GFX_CAT_SKY)
        b |= OSK_GFX_DBG_SKIP_BLENDED;
    if (p->discard) b |= OSK_GFX_DBG_SKIP_DISCARD;
    return b;
}

u32 g_gfx_programs_created, g_gfx_program_us;
static int program_create(int free_slot, const char *vname, const char *fname, const char *fblob, int layout, int blend, int over);

/* (vname, fname, layout, blend) -> program: open addressing, 1 + index (0 = empty). Programs are only released by
 * gfx_programs_shutdown, which clears it. */
#define GFX_PROG_HASH 8192 /* a power of two, well over GFX_MAX_PROGRAMS */
static s16 s_prog_hash[GFX_PROG_HASH];

static u32 prog_hash(const char *vname, const char *fname, int layout, int blend) {
    u32 h = 2166136261u ^ ((u32)layout * 0x9E3779B1u) ^ ((u32)blend << 16);
    for (const char *c = vname; *c; c++) h = (h ^ (u8)*c) * 16777619u;
    h = (h ^ 0xFFu) * 16777619u;
    for (const char *c = fname; *c; c++) h = (h ^ (u8)*c) * 16777619u;
    return h ^ (h >> 15);
}

/* Skinned non-SS vertex programs (litnm_skin_*: OSK_SKIN_VSH, or OSK_NO_SHADOW) fold the shadow into the vertex sun and
 * write no TEXCOORD9; a litnm fragment program that samples uShadowMap at TEXCOORD9 (vShUV) would read an unwritten
 * varying. Such pairs are built with the fragment's shadow-free twin (`<name>_nosh_f`), which computes the same
 * colour (the vertex programs set the shadow weight vSunTS.a to 0). The program keeps the requested names, so every
 * twin table keyed by them still applies. NULL: the fragment program as requested. */
static const char *skin_frag_blob(const char *vname, const char *fname, char *buf, size_t cap) {
    if (strncmp(vname, "litnm_skin_", 11) || strstr(vname, "_ss_") || strstr(vname, "_eye")) return NULL;
    if (strncmp(fname, "litnm_", 6) || strstr(fname, "_ss_") || strstr(fname, "_nosh_") || strstr(fname, "_nosun_") || strstr(fname, "_eye")) return NULL;
    const size_t n = strlen(fname);
    if (n < 3 || strcmp(fname + n - 2, "_f") || n + 6 > cap) return NULL;
    snprintf(buf, cap, "%.*s_nosh_f", (int)(n - 2), fname);
    if (osk_shader_blob(buf, NULL)) return buf;
    static u32 logged;
    if (logged++ < 8) GFX_LOGE("program %s + %s: no %s (the fragment program reads an unwritten TEXCOORD9)", vname, fname, buf);
    return NULL;
}

/* A program blended with its alpha is built with `<name>_over_f`, which writes the colour x its alpha (inc_common.cg OSK_OUT): the
 * colours above 1 of Skyrim's float target survive the blend. It keeps its names and its GFX_BLEND_ALPHA or _ADD_ALPHA. */
static const char *over_frag_blob(const char *fname, char *buf, size_t cap) {
    const size_t n = strlen(fname);
    if (n < 3 || strcmp(fname + n - 2, "_f") || n + 6 > cap) return NULL;
    snprintf(buf, cap, "%.*s_over_f", (int)(n - 2), fname);
    return osk_shader_blob(buf, NULL) ? buf : NULL;
}

/* A glowing mesh on a creature (the flame atronach's core, wisps) goes through its bones: effect2_v -> effect2_skin_v. */
static const char *skin_effect_vs(const char *vname, char *buf, size_t cap) {
    const size_t n = strlen(vname);
    if (strncmp(vname, "effect", 6) || strstr(vname, "_skin") || n < 3 || strcmp(vname + n - 2, "_v") || n + 6 > cap) return vname;
    snprintf(buf, cap, "%.*s_skin_v", (int)(n - 2), vname);
    return osk_shader_blob(buf, NULL) ? buf : vname;
}

int gfx_program_get(const char *vname, const char *fname, int layout, int blend) {
    char skinned[48];
    if (layout == GFX_VL_SKINNED) vname = skin_effect_vs(vname, skinned, sizeof skinned);
    const u32 h = prog_hash(vname, fname, layout, blend);
    u32 slot = h & (GFX_PROG_HASH - 1u);
    for (u32 probe = 0; probe < GFX_PROG_HASH && s_prog_hash[slot]; probe++, slot = (slot + 1u) & (GFX_PROG_HASH - 1u)) {
        const int i = s_prog_hash[slot] - 1;
        const GfxProgram *p = &s_prog[i];
        if (p->used && p->layout == layout && p->blend == blend && !strcmp(p->vname, vname) && !strcmp(p->fname, fname)) return i;
    }
    int free_slot = -1;
    for (int i = 0; i < GFX_MAX_PROGRAMS && free_slot < 0; i++)
        if (!s_prog[i].used) free_slot = i;
    if (free_slot < 0) {
        static int logged_full;
        if (!logged_full) { logged_full = 1; GFX_LOGE("program table full (%d) for %s + %s", GFX_MAX_PROGRAMS, vname, fname); }
        return -1;
    }
    if (layout <= 0 || layout >= GFX_VL_COUNT || !k_layouts[layout].stride) return -1;
    /* T-P3: lazy creations run on the game thread (residency zone): count and time them */
    u64 t0 = gfx_time_us();
    char nosh[sizeof s_prog[0].fname + 8];
    const char *fblob = skin_frag_blob(vname, fname, nosh, sizeof nosh);
    if (!fblob) fblob = fname;
    char over[sizeof nosh + 8];
    const char *oblob = blend == GFX_BLEND_ALPHA || blend == GFX_BLEND_ADD_ALPHA ? over_frag_blob(fblob, over, sizeof over) : NULL;
    int r = program_create(free_slot, vname, fname, oblob ? oblob : fblob, layout, blend, oblob != NULL);
    g_gfx_program_us += (u32)(gfx_time_us() - t0);
    if (r >= 0) {
        g_gfx_programs_created++;
        /* names the table cannot hold (> 47 chars) would never match: leave them out of the hash too */
        if (strlen(vname) < sizeof s_prog[0].vname && strlen(fname) < sizeof s_prog[0].fname) {
            u32 at = h & (GFX_PROG_HASH - 1u);
            while (s_prog_hash[at]) at = (at + 1u) & (GFX_PROG_HASH - 1u); /* never full: larger than the program table */
            s_prog_hash[at] = (s16)(r + 1);
        }
    }
    return r;
}

/* gfx_program_get for names that are string constants: known by where they are, for look-ups made for every draw. */
static struct { const char *v, *f; u32 at; s16 prog; } s_lit[128];
int gfx_program_lit(const char *vname, const char *fname, int layout, int blend) {
    const u32 at = (u32)layout << 16 | (u32)blend;
    const u32 h = ((u32)(uintptr_t)vname * 0x9E3779B1u ^ (u32)(uintptr_t)fname * 0x85EBCA6Bu ^ at * 0xC2B2AE35u) >> 25;
    if (s_lit[h].v != vname || s_lit[h].f != fname || s_lit[h].at != at) {
        s_lit[h].v = vname, s_lit[h].f = fname, s_lit[h].at = at;
        s_lit[h].prog = (s16)gfx_program_get(vname, fname, layout, blend);
    }
    return s_lit[h].prog;
}

static u16 program_ub_mask(const SceGxmProgram *gxp) {
    u16 mask = 0;
    const unsigned pc = sceGxmProgramGetParameterCount(gxp);
    for (unsigned i = 0; i < pc; i++) {
        const SceGxmProgramParameter *pa = sceGxmProgramGetParameter(gxp, i);
        if (sceGxmProgramParameterGetCategory(pa) != SCE_GXM_PARAMETER_CATEGORY_UNIFORM) continue;
        const unsigned ci = sceGxmProgramParameterGetContainerIndex(pa);
        if (ci < 14u) mask |= (u16)(1u << ci);
    }
    return mask;
}

static int program_create(int free_slot, const char *vname, const char *fname, const char *fblob, int layout, int blend, int over) {
    GfxProgram *p = &s_prog[free_slot];
    memset(p, 0, sizeof *p);
    if (register_blob(vname, &p->vgxp, &p->vid) < 0 || register_blob(fblob, &p->fgxp, &p->fid) < 0) return -1;
    if (fblob != fname && !over) GFX_LOGI("program %s + %s: fragment %s (no TEXCOORD9 shadow coordinate)", vname, fname, fblob);

    const VLayout *L = &k_layouts[layout];
    SceGxmVertexAttribute va[16];
    unsigned n = 0;
    for (unsigned i = 0; i < L->count; i++) {
        const SceGxmProgramParameter *pa = sceGxmProgramFindParameterByName(p->vgxp, L->a[i].name);
        if (!pa || sceGxmProgramParameterGetCategory(pa) != SCE_GXM_PARAMETER_CATEGORY_ATTRIBUTE) continue;
        va[n].streamIndex = L->a[i].stream;
        va[n].offset = L->a[i].offset;
        va[n].format = L->a[i].format;
        va[n].componentCount = L->a[i].comps;
        va[n].regIndex = (unsigned short)sceGxmProgramParameterGetResourceIndex(pa);
        n++;
    }
    /* T-M2 instanced twins (*_inst_v): per-draw block rows iD0..iD8 as F32x4 per-instance attributes on the stream after
     * the layout's (INSTANCE_16BIT index source: the instance number of sceGxmDrawInstanced indexes it) */
    const unsigned inst_stream = L->stride2 ? 2u : 1u;
    for (unsigned r = 0; r < OSK_D_COUNT_EYE && n < OSK_ARRAY_COUNT(va); r++) {
        char an[4] = {'i', 'D', (char)('0' + r), 0};
        const SceGxmProgramParameter *pa = sceGxmProgramFindParameterByName(p->vgxp, an);
        if (!pa || sceGxmProgramParameterGetCategory(pa) != SCE_GXM_PARAMETER_CATEGORY_ATTRIBUTE) break;
        va[n].streamIndex = (unsigned short)inst_stream;
        va[n].offset = (unsigned short)(r * 16u);
        va[n].format = SCE_GXM_ATTRIBUTE_FORMAT_F32;
        va[n].componentCount = 4;
        va[n].regIndex = (unsigned short)sceGxmProgramParameterGetResourceIndex(pa);
        n++;
        p->inst_rows = (u8)(r + 1);
    }
    /* Every attribute the vertex program reads must come from the layout; otherwise this pairing is
     * invalid (e.g. a tangent-space program on a mesh without tangents) and the caller falls back. */
    unsigned want = 0, streams = 1;
    for (unsigned i = 0, pc = sceGxmProgramGetParameterCount(p->vgxp); i < pc; i++)
        if (sceGxmProgramParameterGetCategory(sceGxmProgramGetParameter(p->vgxp, i)) == SCE_GXM_PARAMETER_CATEGORY_ATTRIBUTE) want++;
    if (want != n) {
        GFX_LOGI("program %s: layout %d provides %u of %u attributes, skipping pairing", vname, layout, n, want);
        return -1;
    }
    for (unsigned i = 0; i < n; i++) if (va[i].streamIndex + 1u > streams) streams = va[i].streamIndex + 1u;
    SceGxmVertexStream stream[3];
    stream[0].stride = L->stride;
    stream[0].indexSource = SCE_GXM_INDEX_SOURCE_INDEX_16BIT;
    stream[1].stride = L->stride2;
    stream[1].indexSource = layout == GFX_VL_PARTICLE ? SCE_GXM_INDEX_SOURCE_INSTANCE_16BIT : SCE_GXM_INDEX_SOURCE_INDEX_16BIT;
    if (p->inst_rows) {
        stream[inst_stream].stride = (unsigned short)(p->inst_rows * 16u);
        stream[inst_stream].indexSource = SCE_GXM_INDEX_SOURCE_INSTANCE_16BIT;
    }
    int err = sceGxmShaderPatcherCreateVertexProgram(g_gfx.patcher, p->vid, va, n, stream, streams, &p->vp);
    if (err < 0) { GFX_LOGE("vertex program %s (layout %d): 0x%08X", vname, layout, err); return -1; }
    SceGxmBlendInfo bi;
    blend_info(!over ? blend : blend == GFX_BLEND_ALPHA ? GFX_BLEND_NI(0 /* ONE */, 7 /* INV_SRC_ALPHA */) : GFX_BLEND_ADD, &bi);
    const SceGxmOutputRegisterFormat out_fmt =
        (blend == GFX_BLEND_SHADOW_F16) ? SCE_GXM_OUTPUT_REGISTER_FORMAT_HALF2 : SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4;
    const SceGxmBlendInfo *bi_ptr = (blend && blend != GFX_BLEND_SHADOW_F16) ? &bi : NULL;
    err = sceGxmShaderPatcherCreateFragmentProgram(g_gfx.patcher, p->fid, out_fmt,
                                                   SCE_GXM_MULTISAMPLE_NONE, bi_ptr, p->vgxp, &p->fp);
    if (err < 0) {
        GFX_LOGE("fragment program %s (vs %s, blend %d): 0x%08X", fname, vname, blend, err);
        sceGxmShaderPatcherReleaseVertexProgram(g_gfx.patcher, p->vp);
        return -1;
    }
    for (int i = 0; i < GFX_UV_COUNT; i++) resolve_uniform(p->vgxp, k_vu_names[i], &p->vu[i]);
    for (int i = 0; i < GFX_UF_COUNT; i++) resolve_uniform(p->fgxp, k_fu_names[i], &p->fu[i]);
    resolve_uniform(p->vgxp, "uModel", &p->model);
    resolve_uniform(p->vgxp, "uDraw", &p->draw);
    resolve_uniform(p->vgxp, "uPL", &p->pl_u);
    resolve_uniform(p->vgxp, "uBones", &p->bones);
    resolve_uniform(p->vgxp, "uTint", &p->tint); /* T-CHARS */
    resolve_uniform(p->vgxp, "uSnow", &p->snow); /* T-SNOW */
    resolve_uniform(p->fgxp, "uCut", &p->cut);   /* T-LODHOLE (fragment default buffer) */
    resolve_uniform(p->fgxp, "uFade", &p->fade); /* Screen-door dither fade (fragment default buffer) */
    resolve_uniform(p->fgxp, "uVeil", &p->veil);
    resolve_uniform(p->vgxp, "uShBias", &p->shbias); /* shadow casters' normal offset (vertex default buffer) */
    if (p->tint.param && (!p->tint.f32 || p->tint.comps < 4)) {
        GFX_LOGE("program %s: uTint must be a float4 in the default uniform buffer", vname);
        p->tint.param = NULL;
    }
    if (p->snow.param && (!p->snow.f32 || p->snow.comps < 4)) {
        GFX_LOGE("program %s: uSnow must be a float4 in the default uniform buffer", vname);
        p->snow.param = NULL;
    }
    p->bones_cap = 0;
    if (p->bones.param) {
        u32 arr = sceGxmProgramParameterGetArraySize(p->bones.param);
        if (!p->bones.f32 || arr < 3u || (arr % 3u) != 0u) {
            GFX_LOGE("program %s: uBones must be float4[N*3] in the default uniform buffer", vname);
            p->bones.param = NULL;
        } else {
            u32 cap = arr / 3u;
            p->bones_cap = (u8)(cap > OSK_SKIN_PALETTE ? OSK_SKIN_PALETTE : cap);
        }
    }
    p->abi = p->model.param != NULL || p->draw.param != NULL || p->bones.param != NULL || p->inst_rows != 0;
    p->v_ub_mask = program_ub_mask(p->vgxp);
    p->f_ub_mask = program_ub_mask(p->fgxp);
    if (p->inst_rows && (p->model.param || p->draw.param || p->bones.param ||
                         (p->inst_rows != 3 && p->inst_rows != OSK_D_COUNT && p->inst_rows != OSK_D_COUNT_EYE))) {
        GFX_LOGE("program %s: instanced twin needs iD0..iD2|iD7|iD8 and no uModel / uDraw / uBones", vname);
        sceGxmShaderPatcherReleaseFragmentProgram(g_gfx.patcher, p->fp);
        sceGxmShaderPatcherReleaseVertexProgram(g_gfx.patcher, p->vp);
        return -1;
    }
    /* T-LODHOLE cut twins: uDraw[OSK_D_COUNT_CUT] exactly when the fragment program takes uCut (float4) */
    const int cut_draw = p->draw.param && p->draw.comps == OSK_D_COUNT_CUT * 4;
    if ((p->model.param && (!p->model.f32 || p->model.comps < 12)) ||
        (p->draw.param && (!p->draw.f32 || (p->draw.comps != OSK_D_COUNT * 4 && p->draw.comps != OSK_D_COUNT_EYE * 4 &&
                                            !cut_draw))) ||
        (p->model.param && p->draw.param && strncmp(vname, "terrain_pl", 10)) || (cut_draw != (p->cut.param != NULL)) ||
        (p->pl_u.param && (!p->pl_u.f32 || (p->pl_u.comps != 4 && p->pl_u.comps != 8 && p->pl_u.comps != 16))) ||
        (p->cut.param && (!p->cut.f32 || p->cut.comps != 4))) {
        GFX_LOGE("program %s + %s: needs uModel float4[3] or uDraw float4[%d|%d] in the default uniform buffer (uDraw[%d] "
                 "with a fragment float4 uCut)", vname, fname, OSK_D_COUNT, OSK_D_COUNT_EYE, OSK_D_COUNT_CUT);
        sceGxmShaderPatcherReleaseFragmentProgram(g_gfx.patcher, p->fp);
        sceGxmShaderPatcherReleaseVertexProgram(g_gfx.patcher, p->vp);
        return -1;
    }
    p->sampler_diffuse = resolve_sampler(p->fgxp, "uDiffuse");
    static const char *const k_base_names[] = {"uLayer0", "uBase", "uTex", "uNormals", "uCloud0"};
    for (unsigned i = 0; p->sampler_diffuse < 0 && i < OSK_ARRAY_COUNT(k_base_names); i++)
        p->sampler_diffuse = resolve_sampler(p->fgxp, k_base_names[i]);
    /* Material samplers only: TEXUNIT6+ (uShadowMap) is bound once per frame by gfx_shadow_bind_textures. Counting it
     * made every shadowed non-NM program (lit_f: uDiffuse + uShadowMap) look like a 2-sampler one, so gfx_submit bound
     * layer[0] to TEXUNIT1 on each of its draws (a wasted bind that also clobbered the cached unit-1 texture). */
    for (unsigned i = 0, pc = sceGxmProgramGetParameterCount(p->fgxp); i < pc; i++) {
        const SceGxmProgramParameter *prm = sceGxmProgramGetParameter(p->fgxp, i);
        if (sceGxmProgramParameterGetCategory(prm) == SCE_GXM_PARAMETER_CATEGORY_SAMPLER &&
            sceGxmProgramParameterGetResourceIndex(prm) < GFX_FRAME_TEXUNIT_FIRST)
            p->tex_units++;
    }
    p->sampler_normal = resolve_sampler(p->fgxp, "uNormal");
    if (p->sampler_normal < 0) p->sampler_normal = resolve_sampler(p->fgxp, "uNormalMap");
    p->sampler_glow = resolve_sampler(p->fgxp, "uGlow");
    p->sampler_font = resolve_sampler(p->fgxp, "uFont");
    p->sampler_facetint = resolve_sampler(p->fgxp, "uFaceTint");
    p->sampler_detail = resolve_sampler(p->fgxp, "uDetail");
    p->sampler_subspec = resolve_sampler(p->fgxp, "uSubSpec");
    p->sampler_env = resolve_sampler(p->fgxp, "uEnv");
    p->sampler_envmask = resolve_sampler(p->fgxp, "uEnvMask");
    p->has_vdefault = sceGxmProgramGetDefaultUniformBufferSize(p->vgxp) != 0;
    p->has_fdefault = sceGxmProgramGetDefaultUniformBufferSize(p->fgxp) != 0;
    p->discard = sceGxmProgramIsDiscardUsed(p->fgxp) ? 1 : 0;
    p->fold_dequant = p->vu[GFX_UV_POS_SCALE].param == NULL;
    strncpy(p->vname, vname, sizeof p->vname - 1);
    strncpy(p->fname, fname, sizeof p->fname - 1);
    p->layout = (u8)layout;
    p->blend = (u16)blend;
    p->is_lodsnowpx = !strcmp(vname, "lodsnowpx_v") ? 1u : 0u;
    p->cat = program_category(vname);
    p->is_snow = strstr(vname, "_snow_") != NULL ? 1u : 0u;
    p->is_pl1 = strstr(vname, "_pl1_") != NULL ? 1u : 0u;
    p->is_fol_nosoft = !strncmp(vname, "foliage_nosoft_", 15) ? 1u : 0u;
    p->is_shv = (!strcmp(vname, "lit_shv_v") || !strcmp(vname, "foliage_shv_v") || !strcmp(vname, "grass_v")) ? 1u : 0u;
    p->pl_n = strstr(vname, "_plv1_") ? 1u /* one light per vertex (checked first: "_plv1_" is not "_plv_") */
              : (strstr(vname, "_pl4_") || strstr(fname, "_pl4_") || strstr(vname, "_plv_")) ? 4u
              : (strstr(vname, "_pl2_") || strstr(fname, "_pl2_") || strstr(vname, "_plv2_")) ? 2u
              : p->is_pl1 ? 1u : 0u;
    p->fast_f = strstr(fname, "_fast_") != NULL ? 1u : 0u;
    p->has_spec = (strstr(vname, "_spec") != NULL || strstr(fname, "_spec") != NULL) ? 1u : 0u;
    p->dbg_skip = program_skip_bits(p);
    p->used = 1;
    GFX_LOGI("program %d: %s + %s layout %d blend %d (vdef %u B, fdef %u B%s%s)", free_slot, vname, fname, layout, blend,
             sceGxmProgramGetDefaultUniformBufferSize(p->vgxp), sceGxmProgramGetDefaultUniformBufferSize(p->fgxp),
             p->discard ? ", discard" : "", p->abi ? ", E-ABI" : "");
    return free_slot;
}

/* T-M2: instanced twin of a per-draw-block vertex program, NULL for any other name */
static const char *inst_vs(const char *vs) {
    static const char *const k[][2] = {{"lit_v", "lit_inst_v"},
                                       {"lit_shi_v", "lit_shi_inst_v"},
                                       {"lit_nosh_v", "lit_nosh_inst_v"},
                                       {"lit_shv_v", "lit_shv_inst_v"},
                                       {"foliage_v", "foliage_inst_v"},
                                       {"foliage_nosoft_v", "foliage_nosoft_inst_v"},
                                       {"foliage_shv_v", "foliage_shv_inst_v"},
                                       {"foliage_pl1_v", "foliage_pl1_inst_v"},
                                       {"foliage_pl4_v", "foliage_pl4_inst_v"},
                                       {"foliage_pl1_o_v", "foliage_pl1_o_inst_v"},
                                       {"foliage_pl2_o_v", "foliage_pl2_o_inst_v"},
                                       {"foliage_pl4_o_v", "foliage_pl4_o_inst_v"},
                                       {"lod_v", "lod_inst_v"},
                                       {"lodsnow_v", "lodsnow_inst_v"},
                                       {"lodsnowpx_v", "lodsnowpx_inst_v"},
                                       {"litnm_v", "litnm_inst_v"},
                                       {"litnm_shi_v", "litnm_shi_inst_v"},
                                       {"litnm_nosh_v", "litnm_nosh_inst_v"},
                                       {"litnm_spec_v", "litnm_spec_inst_v"},
                                       {"litnm_spec_shi_v", "litnm_spec_shi_inst_v"},
                                       {"litnm_spec_nosh_v", "litnm_spec_nosh_inst_v"},
                                       {"lit_snow_v", "lit_snow_inst_v"},
                                       {"lit_snow_shi_v", "lit_snow_shi_inst_v"},
                                       {"lit_snow_nosh_v", "lit_snow_nosh_inst_v"},
                                       {"litnm_snow_v", "litnm_snow_inst_v"},
                                       {"lodmsn_v", "lodmsn_inst_v"},
                                       {"lodmsn_nosm_v", "lodmsn_nosm_inst_v"},
                                       /* uModel[3] (48 B/instance) twins for point-light static shaders */
                                       {"lit_pl1_o_nosh_v", "lit_pl1_o_nosh_inst_v"},
                                       {"lit_pl2_o_nosh_v", "lit_pl2_o_nosh_inst_v"},
                                       {"lit_pl4_o_nosh_v", "lit_pl4_o_nosh_inst_v"},
                                       {"lit_pl1_nosh_v", "lit_pl1_nosh_inst_v"},
                                       {"lit_pl4_nosh_v", "lit_pl4_nosh_inst_v"},
                                       {"lit_pl1_v", "lit_pl1_inst_v"},
                                       {"lit_pl1_o_v", "lit_pl1_o_inst_v"},
                                       {"lit_pl2_o_v", "lit_pl2_o_inst_v"},
                                       {"lit_pl4_o_v", "lit_pl4_o_inst_v"},
                                       {"lit_pl4_v", "lit_pl4_inst_v"},
                                       {"litnm_pl1_o_nosh_v", "litnm_pl1_o_nosh_inst_v"},
                                       {"litnm_pl1v2_o_nosh_v", "litnm_pl1v2_o_nosh_inst_v"},
                                       {"litnm_pl1v4_o_nosh_v", "litnm_pl1v4_o_nosh_inst_v"},
                                       {"litnm_pl1v4_nosh_v", "litnm_pl1v4_nosh_inst_v"},
                                       {"litnm_pl2_o2_nosh_v", "litnm_pl2_o2_nosh_inst_v"},
                                       {"litnm_pl2_o4_nosh_v", "litnm_pl2_o4_nosh_inst_v"},
                                       {"litnm_plv2_o_nosh_v", "litnm_plv2_o_nosh_inst_v"},
                                       {"litnm_plv_o_nosh_v", "litnm_plv_o_nosh_inst_v"},
                                       {"litnm_plv1_o_nosh_v", "litnm_plv1_o_nosh_inst_v"},
                                       {"litnm_pl1_nosh_v", "litnm_pl1_nosh_inst_v"},
                                       {"litnm_pl2_nosh_v", "litnm_pl2_nosh_inst_v"},
                                       {"litnm_plv_nosh_v", "litnm_plv_nosh_inst_v"},
                                       {"litnm_pl1_v", "litnm_pl1_inst_v"},
                                       {"litnm_pl1_o_v", "litnm_pl1_o_inst_v"},
                                       {"litnm_pl2_o2_v", "litnm_pl2_o2_inst_v"},
                                       {"litnm_pl2_o4_v", "litnm_pl2_o4_inst_v"},
                                       {"litnm_pl2_v", "litnm_pl2_inst_v"},
                                       {"litnm_plv_v", "litnm_plv_inst_v"},
                                       {"litnm_plv_o_v", "litnm_plv_o_inst_v"},
                                       {"litnm_plv1_o_v", "litnm_plv1_o_inst_v"},
                                       {"litnm_plv2_o_v", "litnm_plv2_o_inst_v"},
                                       {"litnm_plv_o_v", "litnm_plv_o_inst_v"},
                                       {"litnm_spec_pl1_o_nosh_v", "litnm_spec_pl1_o_nosh_inst_v"},
                                       {"litnm_spec_pl1v2_o_nosh_v", "litnm_spec_pl1v2_o_nosh_inst_v"},
                                       {"litnm_spec_pl1v4_o_nosh_v", "litnm_spec_pl1v4_o_nosh_inst_v"},
                                       {"litnm_spec_pl1v4_nosh_v", "litnm_spec_pl1v4_nosh_inst_v"},
                                       {"litnm_spec_pl2_o2_nosh_v", "litnm_spec_pl2_o2_nosh_inst_v"},
                                       {"litnm_spec_pl2_o4_nosh_v", "litnm_spec_pl2_o4_nosh_inst_v"},
                                       {"litnm_spec_plv2_o_nosh_v", "litnm_spec_plv2_o_nosh_inst_v"},
                                       {"litnm_spec_plv_o_nosh_v", "litnm_spec_plv_o_nosh_inst_v"},
                                       {"litnm_spec_plv1_o_nosh_v", "litnm_spec_plv1_o_nosh_inst_v"},
                                       {"litnm_spec_pl1_nosh_v", "litnm_spec_pl1_nosh_inst_v"},
                                       {"litnm_spec_pl2_nosh_v", "litnm_spec_pl2_nosh_inst_v"},
                                       {"litnm_spec_plv_nosh_v", "litnm_spec_plv_nosh_inst_v"},
                                       {"litnm_spec_pl1_v", "litnm_spec_pl1_inst_v"},
                                       {"litnm_spec_pl1_o_v", "litnm_spec_pl1_o_inst_v"},
                                       {"litnm_spec_pl2_v", "litnm_spec_pl2_inst_v"},
                                       {"litnm_spec_pl2_o2_v", "litnm_spec_pl2_o2_inst_v"},
                                       {"litnm_spec_pl2_o4_v", "litnm_spec_pl2_o4_inst_v"},
                                       {"litnm_spec_plv_v", "litnm_spec_plv_inst_v"},
                                       {"litnm_spec_plv2_o_v", "litnm_spec_plv2_o_inst_v"},
                                       {"litnm_spec_plv_o_v", "litnm_spec_plv_o_inst_v"},
                                       {"lit_nt_v", "lit_nt_inst_v"},
                                       {"lit_nt_shi_v", "lit_nt_shi_inst_v"},
                                       {"lit_nt_nosh_v", "lit_nt_nosh_inst_v"},
                                       {"lit_nt_pl1_v", "lit_nt_pl1_inst_v"},
                                       {"lit_nt_pl4_v", "lit_nt_pl4_inst_v"},
                                       {"lit_nt_pl1_nosh_v", "lit_nt_pl1_nosh_inst_v"},
                                       {"lit_nt_pl4_nosh_v", "lit_nt_pl4_nosh_inst_v"},
                                       {"lit_nt_pl1_o_v", "lit_nt_pl1_o_inst_v"},
                                       {"lit_nt_pl2_o_v", "lit_nt_pl2_o_inst_v"},
                                       {"lit_nt_pl4_o_v", "lit_nt_pl4_o_inst_v"},
                                       {"lit_nt_pl1_o_nosh_v", "lit_nt_pl1_o_nosh_inst_v"},
                                       {"lit_nt_pl2_o_nosh_v", "lit_nt_pl2_o_nosh_inst_v"},
                                       {"lit_nt_pl4_o_nosh_v", "lit_nt_pl4_o_nosh_inst_v"},
                                       {"litnm_pl1_nosun_v", "litnm_pl1_nosun_inst_v"},
                                       {"litnm_pl1_o_nosun_v", "litnm_pl1_o_nosun_inst_v"},
                                       {"litnm_pl2_nosun_v", "litnm_pl2_nosun_inst_v"},
                                       {"litnm_pl2_o2_nosun_v", "litnm_pl2_o2_nosun_inst_v"},
                                       {"litnm_pl2_o4_nosun_v", "litnm_pl2_o4_nosun_inst_v"},
                                       {"litnm_spec_plv1_o_v", "litnm_spec_plv1_o_inst_v"}};
    for (unsigned i = 0; i < OSK_ARRAY_COUNT(k); i++)
        if (!strcmp(vs, k[i][0])) return k[i][1];
    return NULL;
}

int gfx_program_inst(int idx) {
    GfxProgram *p = gfx_program(idx);
    if (!p || !p->used) return -1;
    if (!p->inst_twin) { /* resolved once per program: 0 = not yet, -1 = none, else twin index + 1 */
        const int is_draw = p->draw.param != NULL;
        const int is_model = !is_draw && p->model.param && !p->bones.param && !p->snow.param && !p->tint.param;
        const char *tv = (is_draw || is_model) ? inst_vs(p->vname) : NULL;
        int t = tv && osk_shader_blob(tv, NULL) ? gfx_program_get(tv, p->fname, p->layout, p->blend) : -1;
        if (t >= 0) {
            const u32 want_rows = (is_draw && !p->pl_u.param) ? p->draw.comps / 4u : 3u;
            if (gfx_program(t)->inst_rows != want_rows) t = -1;
        }
        p->inst_twin = (s16)(t >= 0 ? t + 1 : -1);
    }
    return p->inst_twin > 0 ? p->inst_twin - 1 : -1;
}

int gfx_program_sun(int idx) {
    GfxProgram *p = gfx_program(idx);
    if (!p || !p->used) return -1;
    if (!p->sun_twin) {
        const size_t n = strlen(p->vname);
        char tv[sizeof p->vname];
        int t = -1;
        /* "<base>_sun_v" from "<base>_v": n + 4 characters and the terminator */
        if ((p->layout == GFX_VL_STATIC || p->layout == GFX_VL_STATIC_NM) && n > 2 && n + 4 < sizeof tv && !strcmp(p->vname + n - 2, "_v")) {
            snprintf(tv, sizeof tv, "%.*s_sun_v", (int)(n - 2), p->vname);
            if (osk_shader_blob(tv, NULL))
                t = gfx_program_get(tv, p->fname, p->layout == GFX_VL_STATIC ? GFX_VL_STATIC_SUN : GFX_VL_STATIC_NM_SUN, p->blend);
        }
        p->sun_twin = (s16)(t >= 0 ? t + 1 : -1);
    }
    return p->sun_twin > 0 ? p->sun_twin - 1 : -1;
}

void osk_gfx_sunverts_prewarm(void) {
    const u64 t0 = gfx_time_us();
    u32 n = 0;
    for (int i = 0; i < GFX_MAX_PROGRAMS; i++) n += s_prog[i].used && s_prog[i].layout < GFX_VL_STATIC_SUN && gfx_program_sun(i) >= 0;
    GFX_LOGI("programs: %u with the sun per vertex in %u us; patcher USSE vertex %u B, fragment %u B", n, (u32)(gfx_time_us() - t0),
             (unsigned)sceGxmShaderPatcherGetVertexUsseMemAllocated(g_gfx.patcher), (unsigned)sceGxmShaderPatcherGetFragmentUsseMemAllocated(g_gfx.patcher));
}

/* T-CPU60: the twin when already resolved, -2 when it is not and `lazy` is 0 (callers on job workers must not create
 * programs: the shader patcher is game-thread only). */
/* ---- T-ALPHA program twins (resolved once per program; 0 = not yet, -1 = none, else index + 1) ---- */
static s16 s_at_own_depth[GFX_MAX_PROGRAMS]; /* gfx_program_at_depth */
static s16 s_at_depth[GFX_MAX_PROGRAMS], s_at_colour[GFX_MAX_PROGRAMS];
s16 g_gfx_twin_nm_far[GFX_MAX_PROGRAMS];
s16 g_gfx_twin_cut[GFX_MAX_PROGRAMS]; /* T-LODHOLE, same convention */
s16 g_gfx_twin_dither[GFX_MAX_PROGRAMS]; /* Screen-door dither fade twins */
s16 g_gfx_twin_cpuskin[GFX_MAX_PROGRAMS], g_gfx_twin_fast_frag[GFX_MAX_PROGRAMS]; /* T-NEON, same convention */
s16 g_gfx_twin_pl1[GFX_MAX_PROGRAMS], g_gfx_twin_fol_nosoft[GFX_MAX_PROGRAMS], g_gfx_twin_no_spec[GFX_MAX_PROGRAMS]; /* T-NEON2 */
s16 g_gfx_twin_nosh[GFX_MAX_PROGRAMS]; /* shadow-free twins for interiors / night / out-of-shadow-box */
s16 g_gfx_twin_shi[GFX_MAX_PROGRAMS];  /* strictly-inside-shadow-box twins (k_sh == 1.0, -12..-34 USSE insns) */
s16 g_gfx_twin_nosm[GFX_MAX_PROGRAMS]; /* sunmap-free twins for distant L8/L16 LOD outside the 4-cell uSunMap */
s16 g_gfx_twin_skin_nosh[GFX_MAX_PROGRAMS]; /* shadow-free vertex+frag twins for out-of-box / interior / night skinned actors */
s16 g_gfx_twin_pl_omni[3][GFX_MAX_PROGRAMS]; /* omni (w==0) point-light twins: 0=3..4 lights, 1=2 lights, 2=1 light */
s16 g_gfx_twin_water[3][GFX_MAX_PROGRAMS]; /* water twins: 0=noglint, 1=far opaque, 2=far opaque noglint */
static s16 s_edge[GFX_MAX_PROGRAMS]; /* the twin with the light of furs, wings and ice */
static s16 s_skin_compact[4][GFX_MAX_PROGRAMS]; /* 0=b1, 1=b4w2, 2=b4, 3=b24 compact skinned palette twins */
s16 g_gfx_twin_plv[GFX_MAX_PROGRAMS]; /* T-LIGHTSETS */
s16 g_gfx_twin_plx[GFX_MAX_PROGRAMS]; /* effects lit per pixel */
s16 g_gfx_twin_plx_few[2][GFX_MAX_PROGRAMS]; /* ... by one lamp, by two */
s16 g_gfx_twin_snow[GFX_MAX_PROGRAMS]; /* T-SNOW */
s16 g_gfx_twin_nmtilt[GFX_MAX_PROGRAMS]; /* lit_nt_*: per-vertex lit twins that keep a normal map's mean tilt */
s16 g_gfx_twin_nosun[GFX_MAX_PROGRAMS];  /* interior zero-sun twins (drops vSunTS varying & sun lighting) */
#define s_nm_far g_gfx_twin_nm_far
#define s_cut g_gfx_twin_cut
#define s_dither g_gfx_twin_dither
#define s_cpuskin g_gfx_twin_cpuskin
#define s_fast_frag g_gfx_twin_fast_frag
#define s_pl1 g_gfx_twin_pl1
#define s_fol_nosoft g_gfx_twin_fol_nosoft
#define s_no_spec g_gfx_twin_no_spec
#define s_nosh g_gfx_twin_nosh
#define s_shi g_gfx_twin_shi
#define s_nosm g_gfx_twin_nosm
#define s_skin_nosh g_gfx_twin_skin_nosh
#define s_pl_omni g_gfx_twin_pl_omni
#define s_water g_gfx_twin_water
#define s_plv g_gfx_twin_plv
#define s_plx g_gfx_twin_plx
#define s_snow g_gfx_twin_snow
#define s_nmtilt g_gfx_twin_nmtilt
#define s_nosun g_gfx_twin_nosun

static int twin_get(const char *vs, const char *fs, int layout, int blend) {
    return osk_shader_blob(vs, NULL) && osk_shader_blob(fs, NULL) ? gfx_program_get(vs, fs, layout, blend) : -1;
}

int gfx_program_at_split(int idx, int *depth, int *colour) {
    *depth = *colour = -1;
    GfxProgram *p = gfx_program(idx);
    if (!p || !p->used) return 0;
    if (!s_at_depth[idx]) {
        int d = -1, c = -1;
        /* lit family only (lit_v / foliage_v / lod_v / treelod_v / grass_v / lit_skin*_v): their TEXCOORD0 uv and
         * TEXCOORD1.a opacity are what lit_at_f tests; effects (effect_at_f) keep their own discard program */
        if (p->abi && p->blend == GFX_BLEND_NONE &&
            (!strcmp(p->fname, "lit_at_f") || !strcmp(p->fname, "lit_at_nosh_f") || !strcmp(p->fname, "lit_snow_at_f"))) {
            char vs[sizeof p->vname];
            memcpy(vs, p->vname, sizeof vs);
            vs[sizeof vs - 1] = 0;
            int layout = p->layout;
            const char *cf = !strcmp(p->fname, "lit_snow_at_f") ? "lit_snow_f"
                             : !strcmp(p->fname, "lit_at_nosh_f") ? "lit_nosh_f" : "lit_f";
            /* Depth prepass (at_depth_f) ignores lighting/shadows: skip vertex EVSM shadow/sunmap texture fetches! */
            const char *dvs = (!strcmp(vs, "lit_shv_v") || !strcmp(vs, "lit_v") || !strcmp(vs, "lit_shi_v")) ? "lit_nosh_v"
                              : (!strcmp(vs, "lit_shv_inst_v") || !strcmp(vs, "lit_inst_v") || !strcmp(vs, "lit_shi_inst_v")) ? "lit_nosh_inst_v"
                              : !strcmp(vs, "foliage_shv_v") ? "foliage_nosoft_v"
                              : !strcmp(vs, "foliage_shv_inst_v") ? "foliage_nosoft_inst_v" : vs;
            d = twin_get(dvs, "at_depth_f", layout, GFX_BLEND_DEPTH_ONLY);
            c = d >= 0 ? twin_get(vs, cf, layout, GFX_BLEND_NONE) : -1;
            if (c < 0) d = -1;
        }
        s_at_depth[idx] = (s16)(d >= 0 ? d + 1 : -1);
        s_at_colour[idx] = (s16)(c >= 0 ? c + 1 : -1);
    }
    if (s_at_depth[idx] <= 0) return 0;
    *depth = s_at_depth[idx] - 1;
    *colour = s_at_colour[idx] - 1;
    return 1;
}

/* The lit_nt_* twin of a per-vertex lit static program: same fragment, its normal bent by the material's mean normal-map
 * tilt (GfxSubDraw.nm_tilt). Only for layouts with tangents. */
int gfx_program_nmtilt(int idx) {
    GfxProgram *p = gfx_program(idx);
    if (!p || !p->used) return -1;
    if (!s_nmtilt[idx]) {
        char vs[sizeof p->vname + 4];
        int t = -1;
        if (p->abi && p->layout == GFX_VL_STATIC_NM && !strncmp(p->vname, "lit_", 4) && strncmp(p->vname, "lit_nt_", 7)) {
            snprintf(vs, sizeof vs, "lit_nt_%s", p->vname + 4);
            if (strlen(vs) < sizeof p->vname) t = twin_get(vs, p->fname, p->layout, p->blend);
        }
        s_nmtilt[idx] = (s16)(t >= 0 ? t + 1 : -1);
    }
    return s_nmtilt[idx] > 0 ? s_nmtilt[idx] - 1 : -1;
}

int gfx_program_at_split_q(int idx, int *depth, int *colour, int lazy) {
    GfxProgram *p = gfx_program(idx);
    if (p && p->used && !s_at_depth[idx] && !lazy) {
        *depth = *colour = -1;
        return -2;
    }
    return gfx_program_at_split(idx, depth, colour);
}

int gfx_program_nm_far(int idx) {
    GfxProgram *p = gfx_program(idx);
    if (!p || !p->used) return -1;
    if (!s_nm_far[idx]) {
        const char *vs = NULL, *fs = "lit_f";
        if (p->abi && !strcmp(p->vname, "litnm_skin_spec_v")) { vs = "lit_skin_v"; fs = "lit_nosh_f"; }
        else if (p->abi && !strcmp(p->fname, "litnm_glow_nosh_f") && !strcmp(p->vname, "litnm_skin_v")) {
            vs = "lit_skin_v"; fs = "lit_glow_nosh_f"; /* far skinned glow keeps its glow map */
        } else if (p->abi && (!strcmp(p->fname, "litnm_f") || !strcmp(p->fname, "litnm_spec_f") ||
                       !strcmp(p->fname, "litnm_pl2_f") || !strcmp(p->fname, "litnm_fast_f") ||
                       !strcmp(p->fname, "litnm_fast_nosh_f") || !strcmp(p->fname, "litnm_pl2_fast_nosh_f") ||
                       !strcmp(p->fname, "litnm_spec_fast_f") || !strcmp(p->fname, "litnm_pl2_fast_f") ||
                       !strcmp(p->fname, "litnm_spec_pl2_f") || !strcmp(p->fname, "litnm_spec_pl2_fast_f"))) {
            if (!strcmp(p->vname, "litnm_v") || !strcmp(p->vname, "litnm_spec_v")) vs = "lit_v";
            else if (!strcmp(p->vname, "litnm_pl2_v") || !strcmp(p->vname, "litnm_spec_pl2_v")) vs = "lit_pl4_v";
            else if (!strcmp(p->vname, "litnm_skin_v")) { vs = "lit_skin_v"; fs = "lit_nosh_f"; }
            else if (!strcmp(p->vname, "litnm_skin_pl2_v")) { vs = "lit_skin_pl4_v"; fs = "lit_nosh_f"; }
        }
        int t = vs ? twin_get(vs, fs, p->layout, p->blend) : -1;
        s_nm_far[idx] = (s16)(t >= 0 ? t + 1 : -1);
    }
    return s_nm_far[idx] > 0 ? s_nm_far[idx] - 1 : -1;
}

int gfx_program_cut(int idx) {
    GfxProgram *p = gfx_program(idx);
    if (!p || !p->used) return -1;
    if (!s_cut[idx]) {
        static const char *const k[][4] = {{"lodmsn_v", "lodmsn_f", "lodmsn_cut_v", "lodmsn_cut_f"},
                                           {"lod_v", "lit_nosh_f", "lod_cut_v", "lit_cut_f"},
                                           {"lod_v", "lit_at_nosh_f", "lod_cut_v", "lit_at_cut_f"},
                                           {"lodsnow_v", "lit_nosh_f", "lodsnow_cut_v", "lit_cut_f"},
                                           {"lodsnow_v", "lit_at_nosh_f", "lodsnow_cut_v", "lit_at_cut_f"},
                                           {"lodsnowpx_v", "lodsnowpx_f", "lodsnowpx_cut_v", "lodsnowpx_cut_f"}};
        int t = -1;
        for (unsigned i = 0; p->draw.param && i < OSK_ARRAY_COUNT(k); i++)
            if (!strcmp(p->vname, k[i][0]) && !strcmp(p->fname, k[i][1])) {
                t = twin_get(k[i][2], k[i][3], p->layout, p->blend);
                if (t >= 0 && !gfx_program(t)->cut.param) t = -1;
                break;
            }
        s_cut[idx] = (s16)(t >= 0 ? t + 1 : -1);
    }
    return s_cut[idx] > 0 ? s_cut[idx] - 1 : -1;
}


/* Skinned dither twin: the same skinning (palette size / 1-bone rigid fold) on the lit_skin family, whose varyings are
 * what inc_lit_frag reads. Never an unskinned vertex program on a skinned mesh (that detached every multi-bone actor and
 * dropped the vertex shadow of 1-bone ones). Eyes keep their own draw block layout: no twin. */
static const char *dither_skin_vs(const GfxProgram *p, int shadowed) {
    if (strstr(p->vname, "_eye")) return NULL;
    if (strncmp(p->vname, "lit_skin", 8) && strncmp(p->vname, "litnm_skin", 10)) return NULL;
    static const char *const k_suf[4] = {"_b1_v", "_b4w2_v", "_b4_v", "_b24_v"};
    static const char *const k_sh[5] = {"lit_skin_b1_v", "lit_skin_b4w2_v", "lit_skin_b4_v", "lit_skin_b24_v", "lit_skin_v"};
    static const char *const k_ns[5] = {"lit_skin_nosh_b1_v", "lit_skin_nosh_b4w2_v", "lit_skin_nosh_b4_v",
                                        "lit_skin_nosh_b24_v", "lit_skin_nosh_v"};
    const size_t n = strlen(p->vname);
    unsigned k = 4;
    for (unsigned i = 0; i < 4; i++) {
        const size_t sl = strlen(k_suf[i]);
        if (n > sl && !strcmp(p->vname + n - sl, k_suf[i])) { k = i; break; }
    }
    if (strstr(p->vname, "_edge_")) /* (for 24 bones or all) */
        return shadowed ? (k == 4 ? "lit_skin_edge_v" : "lit_skin_edge_b24_v") : (k == 4 ? "lit_skin_nosh_edge_v" : "lit_skin_nosh_edge_b24_v");
    return shadowed ? k_sh[k] : k_ns[k];
}

/* A person's own colours (face tint, skin, hair) and glow maps are in the per-pixel lit programs only: such a one fades as
 * itself, on its own vertex program. 0 = nothing of the kind, or no such program. */
static int dither_own(const GfxProgram *p, char *fs, size_t cap) {
    if (p->layout != GFX_VL_SKINNED) return 0; /* (the one-bone programs have uModel, no uBones) */
    if (!strncmp(p->vname, "lit_skin_hair", 13)) return snprintf(fs, cap, "%s", p->discard ? "lit_at_dither_f" : "lit_dither_f") > 0;
    if (strncmp(p->vname, "litnm_skin", 10) || strstr(p->vname, "_eye")) return 0;
    const char *own = p->sampler_facetint >= 0 ? "facegen_" : p->sampler_glow >= 0 ? "glow_" : strstr(p->fname, "_tint_") ? "tint_" : "";
    if (!*own && !strstr(p->vname, "_hair")) return 0;
    snprintf(fs, cap, "litnm_dither_%s%s%s%sf", own, strstr(p->fname, "_ss_") ? "ss_" : "nosh_", strstr(p->fname, "_at_") ? "at_" : "",
             strstr(p->fname, "_pl1_") ? "pl1_" : strstr(p->fname, "_pl2_") ? "pl2_" : "");
    return osk_shader_blob(fs, NULL) != NULL;
}

int gfx_program_dither(int idx) {
    GfxProgram *p = gfx_program(idx);
    if (!p || !p->used) return -1;
    if (!s_dither[idx]) {
        int t = -1;
        char own[sizeof p->fname];
        if (p->abi && !p->fade.param && dither_own(p, own, sizeof own)) {
            char vs[sizeof p->vname];
            memcpy(vs, p->vname, sizeof vs);
            t = twin_get(vs, own, p->layout, p->blend);
            if (t >= 0 && !gfx_program(t)->fade.param) t = -1;
        } else
        if (p->abi && !p->cut.param && p->layout != GFX_VL_TERRAIN && p->layout != GFX_VL_PARTICLE &&
            !p->fade.param /* already a dither twin */) {
            const char *vs = NULL;
            int frag_sh = 1; /* the twin's fragment program samples the shadow map (TEXCOORD6/7 from the vertex) */
            const int shadowed = !strstr(p->vname, "_nosh_") && !strstr(p->fname, "_nosh_") &&
                                 !strstr(p->vname, "_nosun_") && !strstr(p->fname, "_nosun_") &&
                                 strncmp(p->vname, "foliage_", 8) && strcmp(p->vname, "treelod_v") &&
                                 strcmp(p->vname, "treelod_nosm_v") && strcmp(p->vname, "lit_shv_v");
            if (p->layout == GFX_VL_SKINNED) {
                vs = dither_skin_vs(p, shadowed);
                /* lit_skin*_v fold the sun shadow into vLight (OSK_LIT_VERT_SH) and write no TEXCOORD6/7: a
                 * shadowed dither fragment read undefined varyings there (garbage shadows on fading actors) */
                frag_sh = 0;
            } else if (p->bones.param) {
                vs = NULL; /* palette program on a non-skinned layout: nothing to pair with */
            } else if (!strcmp(p->vname, "lit_v") || !strcmp(p->vname, "lit_nosh_v")) vs = shadowed ? "lit_v" : "lit_nosh_v";
            /* omni (_o_) twins share the spot programs' uDraw block: their dither twin is the spot one */
            else if (!strcmp(p->vname, "lit_pl4_v") || !strcmp(p->vname, "lit_pl4_nosh_v") ||
                     !strcmp(p->vname, "lit_pl4_o_v") || !strcmp(p->vname, "lit_pl4_o_nosh_v") ||
                     !strcmp(p->vname, "lit_pl2_o_v") || !strcmp(p->vname, "lit_pl2_o_nosh_v"))
                vs = shadowed ? "lit_pl4_v" : "lit_pl4_nosh_v";
            else if (!strcmp(p->vname, "lit_pl1_v") || !strcmp(p->vname, "lit_pl1_nosh_v") ||
                     !strcmp(p->vname, "lit_pl1_o_v") || !strcmp(p->vname, "lit_pl1_o_nosh_v"))
                vs = shadowed ? "lit_pl1_v" : "lit_pl1_nosh_v";
            else if (!strcmp(p->vname, "foliage_v") || !strcmp(p->vname, "foliage_nosoft_v") ||
                     !strcmp(p->vname, "foliage_shv_v") || !strcmp(p->vname, "lit_shv_v") ||
                     !strcmp(p->vname, "foliage_pl1_v") || !strcmp(p->vname, "foliage_pl4_v") ||
                     !strcmp(p->vname, "treelod_v") || !strcmp(p->vname, "treelod_nosm_v")) vs = p->vname;
            else if (!strcmp(p->vname, "foliage_pl1_o_v")) vs = "foliage_pl1_v";
            else if (!strcmp(p->vname, "foliage_pl2_o_v") || !strcmp(p->vname, "foliage_pl4_o_v")) vs = "foliage_pl4_v";
            else if (!strncmp(p->vname, "litnm_", 6)) vs = shadowed ? "lit_v" : "lit_nosh_v";
            else if (!strncmp(p->vname, "lit_snow", 8) || !strncmp(p->vname, "lit_glow", 8) ||
                     !strncmp(p->vname, "lit_env", 7)) vs = shadowed ? "lit_v" : "lit_nosh_v";
            if (vs) {
                const int is_at = p->discard || !strncmp(p->fname, "lit_decal_at_", 13) || !strncmp(p->fname, "lit_blend_at_", 13);
                const char *fs = shadowed && frag_sh ? (is_at ? "lit_at_dither_sh_f" : "lit_dither_sh_f")
                                          : (is_at ? "lit_at_dither_f" : "lit_dither_f");
                if (p->sampler_glow >= 0 && !strstr(p->fname, "_mlp_"))
                    fs = shadowed && frag_sh ? (is_at ? "lit_glow_at_dither_sh_f" : "lit_glow_dither_sh_f")
                                             : (is_at ? "lit_glow_at_dither_f" : "lit_glow_dither_f");
                t = twin_get(vs, fs, p->layout, p->blend);
                if (t >= 0 && !gfx_program(t)->fade.param) t = -1;
                /* the twin must keep the mesh's skinning: a palette program only for a palette program */
                if (t >= 0 && (gfx_program(t)->bones.param != NULL) != (p->bones.param != NULL)) t = -1;
            }
        }
        s_dither[idx] = (s16)(t >= 0 ? t + 1 : -1);
    }
    return s_dither[idx] > 0 ? s_dither[idx] - 1 : -1;
}


/* A see-through body's two programs, from the dither twin `idx` it would draw with: depth alone, then blended colour. */
static s16 s_veil_depth[GFX_MAX_PROGRAMS], s_veil_colour[GFX_MAX_PROGRAMS];
static int own_depth(int idx, s16 *known, const char *fs) {
    GfxProgram *p = gfx_program(idx);
    if (!p || !p->used) return -1;
    if (!known[idx]) {
        char vs[sizeof p->vname];
        memcpy(vs, p->vname, sizeof vs);
        const int layout = p->layout, bones = p->bones.param != NULL;
        const int d = twin_get(vs, fs, layout, GFX_BLEND_DEPTH_ONLY);
        known[idx] = (s16)(d >= 0 && (gfx_program(d)->bones.param != NULL) == bones ? d + 1 : -1);
    }
    return known[idx] > 0 ? known[idx] - 1 : -1;
}
int gfx_program_at_depth(int idx) { return own_depth(idx, s_at_own_depth, "at_depth_f"); }
static s16 s_holes_depth[GFX_MAX_PROGRAMS];
int gfx_program_holes(int idx) { return own_depth(idx, s_holes_depth, "holes_depth_f"); }

int gfx_program_veil(int idx, int *depth, int *colour) {
    GfxProgram *p = gfx_program(idx);
    if (!p || !p->used || !p->fade.param) return 0;
    if (!s_veil_depth[idx]) {
        char vs[sizeof p->vname];
        memcpy(vs, p->vname, sizeof vs);
        vs[sizeof vs - 1] = 0;
        const int layout = p->layout, bones = p->bones.param != NULL;
        const char *df = strstr(p->fname, "_at_") ? "at_depth_f" : "veil_depth_f";
        char cf[sizeof p->fname + 1]; /* litnm_dither_tint_ss_at_pl2_f -> litnm_veil_tint_ss_pl2_f (the depth has the holes) */
        if (!strncmp(p->fname, "litnm_dither_", 13)) {
            const char *rest = p->fname + 13, *at = strstr(rest, "at_");
            if (at) snprintf(cf, sizeof cf, "litnm_veil_%.*s%s", (int)(at - rest), rest, at + 3);
            else snprintf(cf, sizeof cf, "litnm_veil_%s", rest);
        } else snprintf(cf, sizeof cf, "%s", p->sampler_glow >= 0 ? "lit_glow_veil_f" : "lit_veil_f");
        int d = twin_get(vs, df, layout, GFX_BLEND_DEPTH_ONLY), c = d >= 0 ? twin_get(vs, cf, layout, GFX_BLEND_ALPHA) : -1;
        if (c >= 0 && (!gfx_program(c)->fade.param || (gfx_program(c)->bones.param != NULL) != bones)) c = -1;
        s_veil_depth[idx] = (s16)(c >= 0 ? d + 1 : -1);
        s_veil_colour[idx] = (s16)(c >= 0 ? c + 1 : -1);
    }
    if (s_veil_depth[idx] <= 0) return 0;
    *depth = s_veil_depth[idx] - 1;
    *colour = s_veil_colour[idx] - 1;
    return 1;
}

/* T-NEON: trimmed *_fast_f fragment twins (same vertex program, layout and blend; drops redundant normalize()). */
int gfx_program_fast_frag(int idx) {
    GfxProgram *p = gfx_program(idx);
    if (!p || !p->used) return -1;
    if (!s_fast_frag[idx]) {
        static const char *const k[][2] = {
            {"litnm_f", "litnm_fast_f"},
            {"litnm_spec_f", "litnm_spec_fast_f"},
            {"litnm_pl2_f", "litnm_pl2_fast_f"},
            {"litnm_spec_pl2_f", "litnm_spec_pl2_fast_f"},
            {"litnm_pl1_f", "litnm_pl1_fast_f"},
            {"litnm_spec_pl1_f", "litnm_spec_pl1_fast_f"},
            {"litnm_tint_f", "litnm_tint_fast_f"},
            {"litnm_facegen_f", "litnm_facegen_fast_f"},
            {"litnm_tint_ss_f", "litnm_tint_ss_fast_f"},
            {"litnm_facegen_ss_f", "litnm_facegen_ss_fast_f"},
            {"litnm_tint_ss_pl2_f", "litnm_tint_ss_pl2_fast_f"},
            {"litnm_facegen_ss_pl2_f", "litnm_facegen_ss_pl2_fast_f"},
        };
        int t = -1;
        for (unsigned i = 0; p->abi && i < OSK_ARRAY_COUNT(k); i++)
            if (!strcmp(p->fname, k[i][0])) {
                t = twin_get(p->vname, k[i][1], p->layout, p->blend);
                break;
            }
        s_fast_frag[idx] = (s16)(t >= 0 ? t + 1 : -1);
    }
    return s_fast_frag[idx] > 0 ? s_fast_frag[idx] - 1 : -1;
}


/* T-NEON2 (Plan #5, pl1_spec.txt): single-light _pl1 twin of a _pl2/_pl4 program. */
int gfx_program_pl1(int idx) {
    GfxProgram *p = gfx_program(idx);
    if (!p || !p->used) return -1;
    if (!s_pl1[idx]) {
        const char *vs = NULL, *fs = p->fname;
        if (p->abi) {
            if (!strcmp(p->vname, "lit_pl4_v")) vs = "lit_pl1_v";
            else if (!strcmp(p->vname, "foliage_pl4_v")) vs = "foliage_pl1_v";
            else if (!strcmp(p->vname, "lit_skin_pl4_v")) vs = "lit_skin_pl1_v";
            else if (!strcmp(p->vname, "lit_skin_hair_pl4_v")) vs = "lit_skin_hair_pl1_v";
            else if (!strcmp(p->fname, "litnm_pl2_fast_nosh_f") && !strcmp(p->vname, "litnm_skin_pl2_v")) {
                vs = "litnm_skin_pl1_v"; fs = "litnm_pl1_fast_nosh_f";
            } else if (!strcmp(p->fname, "litnm_pl2_f")) {
                if (!strcmp(p->vname, "litnm_pl2_v")) { vs = "litnm_pl1_v"; fs = "litnm_pl1_f"; }
                else if (!strcmp(p->vname, "litnm_skin_pl2_v")) { vs = "litnm_skin_pl1_v"; fs = "litnm_pl1_fast_nosh_f"; }
                else if (!strcmp(p->vname, "litnm_skin_msn_pl2_v")) { vs = "litnm_skin_msn_pl1_v"; fs = "litnm_pl1_f"; }
            } else if (!strcmp(p->fname, "litnm_spec_pl2_f") && !strcmp(p->vname, "litnm_spec_pl2_v")) {
                vs = "litnm_spec_pl1_v"; fs = "litnm_spec_pl1_f";
            }
        }
        int t = vs ? twin_get(vs, fs, p->layout, p->blend) : -1;
        s_pl1[idx] = (s16)(t >= 0 ? t + 1 : -1);
    }
    return s_pl1[idx] > 0 ? s_pl1[idx] - 1 : -1;
}


/* T-LIGHTSETS: the twin that lights per VERTEX with the unlit fragment program: of a per-pixel (_pl2) program, or of a
 * terrain program. */
int gfx_program_plv(int idx) {
    GfxProgram *p = gfx_program(idx);
    if (!p || !p->used) return -1;
    if (!s_plv[idx]) {
        char vs[sizeof p->vname], fs[sizeof p->fname];
        const char *v2 = strstr(p->vname, "_pl2_v"), *f2 = strstr(p->fname, "_pl2_f");
        int t = -1;
        if (!p->abi) {
        } else if (!strcmp(p->vname, "litnm_skin_eye_v")) { /* eyes have no per-pixel lit program: always this one */
            t = twin_get("litnm_skin_eye_plv_v", p->fname, p->layout, p->blend);
        } else if (v2 && !strcmp(p->fname, "litnm_pl2_fast_nosh_f")) {
            snprintf(vs, sizeof vs, "%.*s_plv_v", (int)(v2 - p->vname), p->vname);
            t = twin_get(vs, "litnm_fast_nosh_f", p->layout, p->blend);
        } else if (v2 && f2) {
            snprintf(vs, sizeof vs, "%.*s_plv_v", (int)(v2 - p->vname), p->vname);
            snprintf(fs, sizeof fs, "%.*s_f", (int)(f2 - p->fname), p->fname);
            t = twin_get(vs, fs, p->layout, p->blend);
        } else if (!strcmp(p->vname, "terrain_v")) {
            t = twin_get("terrain_pl4_v", p->fname, p->layout, p->blend);
        } else if ((!strncmp(p->vname, "effect", 6) || !strncmp(p->vname, "particle", 8)) && !strstr(p->vname, "_pl_v")) {
            /* Effect_Lighting effects (GfxSubDraw.eff_lit): the same program plus the draw's point lights per vertex */
            const size_t n = strlen(p->vname);
            if (n > 2 && n + 3 < sizeof vs) {
                snprintf(vs, sizeof vs, "%.*s_pl_v", (int)(n - 2), p->vname);
                t = twin_get(vs, p->fname, p->layout, p->blend);
            }
        }
        s_plv[idx] = (s16)(t >= 0 ? t + 1 : -1);
    }
    return s_plv[idx] > 0 ? s_plv[idx] - 1 : -1;
}


/* An Effect_Lighting effect lit by its lamps per pixel, as Skyrim does it (inc_common.cg osk_effect_light_px): for beams and mist cards,
 * which run far past a lamp's reach without a vertex. */
int gfx_program_plx(int idx) {
    GfxProgram *p = gfx_program(idx);
    if (!p || !p->used) return -1;
    if (!s_plx[idx]) {
        const size_t nv = strlen(p->vname), nf = strlen(p->fname);
        char vs[sizeof p->vname + 4], fs[sizeof p->fname + 4];
        int t = -1;
        if (p->abi && !strncmp(p->vname, "effect2_", 8) && !strncmp(p->fname, "effect2_", 8) && nv > 2 && nf > 2) {
            snprintf(vs, sizeof vs, "%.*s_px_v", (int)(nv - 2), p->vname);
            snprintf(fs, sizeof fs, "%.*s_px_f", (int)(nf - 2), p->fname);
            t = twin_get(vs, fs, p->layout, p->blend);
        }
        s_plx[idx] = (s16)(t >= 0 ? t + 1 : -1);
    }
    return s_plx[idx] > 0 ? s_plx[idx] - 1 : -1;
}

/* Its twin for one or two lamps, with all but the share of each worked out per vertex (effect2_v.cg OSK_LAMPS): the fitted colours only. */
static int plx_few(int idx, int lamps) {
    GfxProgram *p = gfx_program(idx);
    s16 *twin = g_gfx_twin_plx_few[lamps - 1];
    if (!p || !p->used) return -1;
    if (!twin[idx]) {
        char fs[sizeof p->fname + 4];
        int t = -1;
        const char *f = strstr(p->fname, "_px_f");
        if (f && !strcmp(p->vname, "effect2_fit_px_v")) {
            snprintf(fs, sizeof fs, "%.*s_px%d_f", (int)(f - p->fname), p->fname, lamps);
            t = twin_get(lamps == 1 ? "effect2_fit_px1_v" : "effect2_fit_px2_v", fs, p->layout, p->blend);
        }
        twin[idx] = (s16)(t >= 0 ? t + 1 : -1);
    }
    return twin[idx] > 0 ? twin[idx] - 1 : -1;
}
int gfx_program_plx_one(int idx) { return plx_few(idx, 1); }
int gfx_program_plx_two(int idx) { return plx_few(idx, 2); }

/* T-NEON2 (Plan #5, foliage_nosoft.txt): soft-light-free twin of foliage_v (exact when PARAMS.z == 0). */
int gfx_program_foliage_nosoft(int idx) {
    GfxProgram *p = gfx_program(idx);
    if (!p || !p->used) return -1;
    if (!s_fol_nosoft[idx]) {
        int t = (p->abi && !strcmp(p->vname, "foliage_v"))
                    ? twin_get("foliage_nosoft_v", p->fname, p->layout, p->blend)
                    : -1;
        s_fol_nosoft[idx] = (s16)(t >= 0 ? t + 1 : -1);
    }
    return s_fol_nosoft[idx] > 0 ? s_fol_nosoft[idx] - 1 : -1;
}


/* T-NEON2 (Plan #7, spec_dist.txt): non-specular twin of static litnm_spec_v programs. */
int gfx_program_no_spec(int idx) {
    GfxProgram *p = gfx_program(idx);
    if (!p || !p->used) return -1;
    if (!s_no_spec[idx]) {
        const char *fs = NULL, *vs = !strcmp(p->vname, "litnm_spec_v")       ? "litnm_v"
                                     : !strcmp(p->vname, "litnm_spec_plv_v") ? "litnm_plv_v"
                                     : !strcmp(p->vname, "litnm_spec_pl2_v") ? "litnm_pl2_v"
                                                                             : NULL;
        if (p->abi && vs) {
            if (!strcmp(p->fname, "litnm_spec_pl2_f")) fs = "litnm_pl2_f";
            else if (!strcmp(p->fname, "litnm_spec_pl2_fast_f")) fs = "litnm_pl2_fast_f";
            else if (!strcmp(p->fname, "litnm_spec_f")) fs = "litnm_f";
            else if (!strcmp(p->fname, "litnm_spec_fast_f")) fs = "litnm_fast_f";
            else if (!strcmp(p->fname, "litnm_spec_glow_f")) fs = "litnm_glow_f";
        }
        int t = fs ? twin_get(vs, fs, p->layout, p->blend) : -1;
        s_no_spec[idx] = (s16)(t >= 0 ? t + 1 : -1);
    }
    return s_no_spec[idx] > 0 ? s_no_spec[idx] - 1 : -1;
}


/* Shadow-free twin for interiors, night, and exterior draws outside the near shadow box. */
int gfx_program_nosh(int idx) {
    GfxProgram *p = gfx_program(idx);
    if (!p || !p->used) return -1;
    if (!s_nosh[idx]) {
        const char *vs = NULL, *fs = NULL;
        if (p->abi) {
            if (!strcmp(p->vname, "lit_v")) {
                if (!strcmp(p->fname, "lit_f")) { vs = "lit_nosh_v"; fs = "lit_nosh_f"; }
                else if (!strcmp(p->fname, "lit_at_f")) { vs = "lit_nosh_v"; fs = "lit_at_nosh_f"; }
                else if (!strcmp(p->fname, "lit_decal_at_f")) { vs = "lit_nosh_v"; fs = "lit_decal_at_nosh_f"; }
                else if (!strcmp(p->fname, "lit_blend_at_f")) { vs = "lit_nosh_v"; fs = "lit_blend_at_nosh_f"; }
            } else if (!strcmp(p->vname, "lit_pl4_v")) {
                if (!strcmp(p->fname, "lit_f")) { vs = "lit_pl4_nosh_v"; fs = "lit_nosh_f"; }
                else if (!strcmp(p->fname, "lit_at_f")) { vs = "lit_pl4_nosh_v"; fs = "lit_at_nosh_f"; }
                else if (!strcmp(p->fname, "lit_decal_at_f")) { vs = "lit_pl4_nosh_v"; fs = "lit_decal_at_nosh_f"; }
                else if (!strcmp(p->fname, "lit_blend_at_f")) { vs = "lit_pl4_nosh_v"; fs = "lit_blend_at_nosh_f"; }
            } else if (!strcmp(p->vname, "lit_pl1_v")) {
                if (!strcmp(p->fname, "lit_f")) { vs = "lit_pl1_nosh_v"; fs = "lit_nosh_f"; }
                else if (!strcmp(p->fname, "lit_at_f")) { vs = "lit_pl1_nosh_v"; fs = "lit_at_nosh_f"; }
                else if (!strcmp(p->fname, "lit_decal_at_f")) { vs = "lit_pl1_nosh_v"; fs = "lit_decal_at_nosh_f"; }
                else if (!strcmp(p->fname, "lit_blend_at_f")) { vs = "lit_pl1_nosh_v"; fs = "lit_blend_at_nosh_f"; }
            } else if (!strcmp(p->vname, "foliage_shv_v")) {
                vs = "foliage_v"; fs = p->fname; /* keeps the soft light; foliage_nosoft_v follows for materials without */
            } else if (!strcmp(p->vname, "lit_shv_v")) {
                vs = "lit_nosh_v"; fs = p->fname;
            } else if (!strcmp(p->vname, "grass_v")) {
                vs = "grass_nosh_v"; fs = p->fname;
            } else if (!strcmp(p->vname, "terrain_v") || !strcmp(p->vname, "terrain_pl4_v")) {
                const char *tv = !strcmp(p->vname, "terrain_pl4_v") ? "terrain_pl4_nosh_v" : "terrain_nosh_v";
                if (!strcmp(p->fname, "terrain_f")) { vs = tv; fs = "terrain_nosh_f"; }
                else if (!strcmp(p->fname, "terrain4_f")) { vs = tv; fs = "terrain4_nosh_f"; }
                else if (!strcmp(p->fname, "terrain3_f")) { vs = tv; fs = "terrain3_nosh_f"; }
                else if (!strcmp(p->fname, "terrain2_f")) { vs = tv; fs = "terrain2_nosh_f"; }
                else if (!strcmp(p->fname, "terrain1_f")) { vs = tv; fs = "terrain1_nosh_f"; }
            } else if (!strcmp(p->fname, "litnm_fast_f")) {
                vs = !strcmp(p->vname, "litnm_v") ? "litnm_nosh_v"
                   : !strcmp(p->vname, "litnm_plv_v") ? "litnm_plv_nosh_v" : p->vname;
                fs = "litnm_fast_nosh_f";
            } else if (!strcmp(p->fname, "litnm_spec_fast_f")) {
                vs = !strcmp(p->vname, "litnm_spec_v") ? "litnm_spec_nosh_v"
                   : !strcmp(p->vname, "litnm_spec_plv_v") ? "litnm_spec_plv_nosh_v" : p->vname;
                fs = "litnm_spec_fast_nosh_f";
            } else if (!strcmp(p->fname, "litnm_pl1_fast_f")) {
                vs = !strcmp(p->vname, "litnm_pl1_v") ? "litnm_pl1_nosh_v" : p->vname;
                fs = "litnm_pl1_fast_nosh_f";
            } else if (!strcmp(p->fname, "litnm_spec_pl1_fast_f")) {
                vs = !strcmp(p->vname, "litnm_spec_pl1_v") ? "litnm_spec_pl1_nosh_v" : p->vname;
                fs = "litnm_spec_pl1_fast_nosh_f";
            } else if (!strcmp(p->fname, "litnm_pl2_fast_f")) {
                vs = !strcmp(p->vname, "litnm_pl2_v") ? "litnm_pl2_nosh_v" : p->vname;
                fs = "litnm_pl2_fast_nosh_f";
            } else if (!strcmp(p->fname, "litnm_spec_pl2_fast_f")) {
                vs = !strcmp(p->vname, "litnm_spec_pl2_v") ? "litnm_spec_pl2_nosh_v" : p->vname;
                fs = "litnm_spec_pl2_fast_nosh_f";
            } else if (p->bones.param && !strcmp(p->fname, "lit_f")) {
                vs = p->vname; fs = "lit_nosh_f";
            } else if (p->bones.param && !strcmp(p->fname, "lit_at_f")) {
                vs = p->vname; fs = "lit_at_nosh_f";
            } else if (p->bones.param && !strcmp(p->fname, "lit_blend_at_f")) {
                vs = p->vname; fs = "lit_blend_at_nosh_f";
            } else if (!strcmp(p->vname, "lit_snow_v") && !strcmp(p->fname, "lit_snow_f")) {
                vs = "lit_snow_nosh_v"; fs = "lit_nosh_f";
            } else if (!strcmp(p->vname, "lit_snow_v") && !strcmp(p->fname, "lit_snow_at_f")) {
                vs = "lit_snow_nosh_v"; fs = "lit_at_nosh_f";
            } else if (!strcmp(p->fname, "litnm_snow_fast_f")) {
                vs = p->vname; fs = "litnm_snow_fast_nosh_f";
            } else if (!strcmp(p->fname, "litnm_spec_mlp_f")) { /* C6 multi-layer parallax */
                vs = !strcmp(p->vname, "litnm_spec_v") ? "litnm_spec_nosh_v"
                   : !strcmp(p->vname, "litnm_spec_plv_v") ? "litnm_spec_plv_nosh_v" : p->vname;
                fs = "litnm_spec_mlp_nosh_f";
            } else if (!strcmp(p->fname, "litnm_spec_pl2_mlp_f")) {
                vs = !strcmp(p->vname, "litnm_spec_pl2_v") ? "litnm_spec_pl2_nosh_v" : p->vname;
                fs = "litnm_spec_pl2_mlp_nosh_f";
            }
        }
        int t = (vs && fs) ? twin_get(vs, fs, p->layout, p->blend) : -1;
        s_nosh[idx] = (s16)(t >= 0 ? t + 1 : -1);
    }
    return s_nosh[idx] > 0 ? s_nosh[idx] - 1 : -1;
}


/* Interior-of-shadow-box twins (k_sh == 1.0 identically: skips osk_shadow_box_far, and on terrain also skips uSunMap fetch). */
int gfx_program_shi(int idx) {
    GfxProgram *p = gfx_program(idx);
    if (!p || !p->used) return -1;
    if (!s_shi[idx]) {
        const char *vs = NULL;
        if (p->abi && !p->bones.param) {
            if (!strcmp(p->vname, "lit_v")) vs = "lit_shi_v";
            else if (!strcmp(p->vname, "lit_nt_v")) vs = "lit_nt_shi_v";
            else if (!strcmp(p->vname, "lit_snow_v")) vs = "lit_snow_shi_v";
            else if (!strcmp(p->vname, "litnm_v")) vs = "litnm_shi_v";
            else if (!strcmp(p->vname, "litnm_spec_v")) vs = "litnm_spec_shi_v";
            else if (!strcmp(p->vname, "terrain_v")) vs = "terrain_shi_v";
            else if (!strcmp(p->vname, "grass_v")) vs = "grass_shi_v";
        }
        int t = vs ? twin_get(vs, p->fname, p->layout, p->blend) : -1;
        s_shi[idx] = (s16)(t >= 0 ? t + 1 : -1);
    }
    return s_shi[idx] > 0 ? s_shi[idx] - 1 : -1;
}


int gfx_program_nosm(int idx) {
    GfxProgram *p = gfx_program(idx);
    if (!p || !p->used) return -1;
    if (!s_nosm[idx]) {
        int t = -1;
        if (p->abi && !strcmp(p->vname, "lodmsn_v") && !strcmp(p->fname, "lodmsn_f"))
            t = twin_get("lodmsn_nosm_v", "lodmsn_f", p->layout, p->blend);
        else if (p->abi && !strcmp(p->vname, "treelod_v"))
            t = twin_get("treelod_nosm_v", p->fname, p->layout, p->blend);
        else if (p->abi && !strcmp(p->vname, "lodsnowpx_v") && !strcmp(p->fname, "lodsnowpx_f"))
            t = twin_get("lodsnow_v", "lit_nosh_f", p->layout, p->blend);
        s_nosm[idx] = (s16)(t >= 0 ? t + 1 : -1);
    }
    return s_nosm[idx] > 0 ? s_nosm[idx] - 1 : -1;
}


/* Shadow-free vertex+fragment twin for out-of-shadow-box / interior / night skinned actors:
 * skips the 30-instruction vertex tex2Dlod(uShadowMap) + exp2() + Chebyshev division! */
int gfx_program_skin_nosh(int idx) {
    GfxProgram *p = gfx_program(idx);
    if (!p || !p->used) return -1;
    if (!s_skin_nosh[idx]) {
        const char *vs = NULL, *fs = p->fname;
        if (p->abi && p->bones.param) {
            if (!strcmp(p->vname, "litnm_skin_v")) vs = "litnm_skin_nosh_v";
            else if (!strcmp(p->vname, "litnm_skin_pl1_v")) vs = "litnm_skin_pl1_nosh_v";
            else if (!strcmp(p->vname, "litnm_skin_pl2_v")) vs = "litnm_skin_pl2_nosh_v";
            else if (!strcmp(p->vname, "litnm_skin_plv_v")) vs = "litnm_skin_plv_nosh_v";
            /* Skinned armour specular, SKIN-class tint and model-space-normal programs sample the vertex shadow too */
            else if (!strcmp(p->vname, "litnm_skin_spec_v")) vs = "litnm_skin_spec_nosh_v";
            else if (!strcmp(p->vname, "litnm_skin_tint_v")) vs = "litnm_skin_tint_nosh_v";
            else if (!strcmp(p->vname, "litnm_skin_tint_pl2_v")) vs = "litnm_skin_tint_pl2_nosh_v";
            else if (!strcmp(p->vname, "litnm_skin_tint_plv_v")) vs = "litnm_skin_tint_plv_nosh_v";
            else if (!strcmp(p->vname, "litnm_skin_msn_v")) vs = "litnm_skin_msn_nosh_v";
            else if (!strcmp(p->vname, "litnm_skin_msn_pl2_v")) vs = "litnm_skin_msn_pl2_nosh_v";
            else if (!strcmp(p->vname, "litnm_skin_msn_plv_v")) vs = "litnm_skin_msn_plv_nosh_v";
            else if (!strcmp(p->vname, "litnm_skin_msn_tint_v")) vs = "litnm_skin_msn_tint_nosh_v";
            else if (!strcmp(p->vname, "litnm_skin_msn_tint_pl2_v")) vs = "litnm_skin_msn_tint_pl2_nosh_v";
            else if (!strcmp(p->vname, "litnm_skin_msn_tint_plv_v")) vs = "litnm_skin_msn_tint_plv_nosh_v";
            else if (!strcmp(p->vname, "litnm_skin_msn_ss_v")) vs = "litnm_skin_msn_ss_nosh_v";
            else if (!strcmp(p->vname, "litnm_skin_msn_ss_pl2_v")) vs = "litnm_skin_msn_ss_pl2_nosh_v";
            else if (!strcmp(p->vname, "litnm_skin_msn_ss_plv_v")) vs = "litnm_skin_msn_ss_plv_nosh_v";
            else if (!strcmp(p->vname, "litnm_skin_tint_ss_v")) vs = "litnm_skin_tint_ss_nosh_v";
            else if (!strcmp(p->vname, "litnm_skin_tint_ss_pl2_v")) vs = "litnm_skin_tint_ss_pl2_nosh_v";
            else if (!strcmp(p->vname, "litnm_skin_tint_ss_plv_v")) vs = "litnm_skin_tint_ss_plv_nosh_v";
            else if (!strcmp(p->vname, "litnm_skin_msn_tint_ss_v")) vs = "litnm_skin_msn_tint_ss_nosh_v";
            else if (!strcmp(p->vname, "litnm_skin_msn_tint_ss_pl2_v")) vs = "litnm_skin_msn_tint_ss_pl2_nosh_v";
            else if (!strcmp(p->vname, "litnm_skin_msn_tint_ss_plv_v")) vs = "litnm_skin_msn_tint_ss_plv_nosh_v";
            else if (!strcmp(p->vname, "lit_skin_v")) vs = "lit_skin_nosh_v";
            else if (!strcmp(p->vname, "lit_skin_pl1_v")) vs = "lit_skin_pl1_nosh_v";
            else if (!strcmp(p->vname, "lit_skin_pl4_v")) vs = "lit_skin_pl4_nosh_v";
            else if (!strcmp(p->vname, "lit_skin_hair_v")) vs = "lit_skin_hair_nosh_v";
            else if (!strcmp(p->vname, "lit_skin_hair_pl4_v")) vs = "lit_skin_hair_pl4_nosh_v";
            if (vs) {
                if (!strcmp(fs, "litnm_fast_f")) fs = "litnm_fast_nosh_f";
                else if (!strcmp(fs, "litnm_pl1_fast_f")) fs = "litnm_pl1_fast_nosh_f";
                else if (!strcmp(fs, "litnm_pl2_fast_f")) fs = "litnm_pl2_fast_nosh_f";
                else if (!strcmp(fs, "lit_f")) fs = "lit_nosh_f";
                else if (!strcmp(fs, "lit_at_f")) fs = "lit_at_nosh_f";
                else if (!strcmp(fs, "lit_blend_at_f")) fs = "lit_blend_at_nosh_f";
            }
        }
        int t = vs ? twin_get(vs, fs, p->layout, p->blend) : -1;
        s_skin_nosh[idx] = (s16)(t >= 0 ? t + 1 : -1);
    }
    return s_skin_nosh[idx] > 0 ? s_skin_nosh[idx] - 1 : -1;
}


/* Omni (w==0, no spotlight cone) point-light twins of interior, exterior, terrain, and skinned point-light programs.
 * pl_mode: 0 = 3-4 lights, 1 = <=2 lights, 2 = 1 light in slot 0. */
int gfx_program_pl_omni(int idx, int pl_mode) {
    GfxProgram *p = gfx_program(idx);
    if (!p || !p->used) return -1;
    if (pl_mode < 0) pl_mode = 0;
    if (pl_mode > 2) pl_mode = 2;
    s16 *tab = s_pl_omni[pl_mode];
    if (!tab[idx]) {
        const char *vs = NULL, *fs = p->fname;
        const int one = (pl_mode == 2);
        const int two_only = (pl_mode >= 1);
        if (p->abi) {
            if (!strcmp(p->vname, "lit_pl1_nosh_v")) vs = "lit_pl1_o_nosh_v";
            else if (!strcmp(p->vname, "lit_pl1_v")) vs = "lit_pl1_o_v";
            else if (!strcmp(p->vname, "foliage_pl1_v")) vs = "foliage_pl1_o_v";
            else if (!strcmp(p->vname, "foliage_pl4_v")) vs = one ? "foliage_pl1_o_v" : (two_only ? "foliage_pl2_o_v" : "foliage_pl4_o_v");
            else if (!strcmp(p->vname, "lit_pl4_nosh_v")) vs = one ? "lit_pl1_o_nosh_v" : (two_only ? "lit_pl2_o_nosh_v" : "lit_pl4_o_nosh_v");
            else if (!strcmp(p->vname, "lit_pl4_v")) vs = one ? "lit_pl1_o_v" : (two_only ? "lit_pl2_o_v" : "lit_pl4_o_v");
            else if (!strcmp(p->vname, "litnm_pl1_nosh_v")) vs = "litnm_pl1_o_nosh_v";
            else if (!strcmp(p->vname, "litnm_pl1_v")) vs = "litnm_pl1_o_v";
            else if (!strcmp(p->vname, "litnm_pl2_v") && p->blend == GFX_BLEND_NONE && !strcmp(p->fname, "litnm_pl2_fast_f")) {
                vs = two_only ? "litnm_pl2_o2_v" : "litnm_pl2_o4_v";
                fs = "litnm_pl2_o_fast_f";
            } else if (!strcmp(p->vname, "litnm_pl2_nosh_v") && p->blend == GFX_BLEND_NONE && !strcmp(p->fname, "litnm_pl2_fast_nosh_f")) {
                vs = two_only ? "litnm_pl2_o2_nosh_v" : "litnm_pl2_o4_nosh_v";
                fs = "litnm_pl2_o_nosh_fast_f";
            } else if (!strcmp(p->vname, "litnm_spec_pl1_nosh_v")) vs = "litnm_spec_pl1_o_nosh_v";
            else if (!strcmp(p->vname, "litnm_spec_pl1_v")) vs = "litnm_spec_pl1_o_v";
            else if (!strcmp(p->vname, "litnm_spec_pl2_v") && p->blend == GFX_BLEND_NONE && !strcmp(p->fname, "litnm_spec_pl2_fast_f")) {
                vs = two_only ? "litnm_spec_pl2_o2_v" : "litnm_spec_pl2_o4_v";
                fs = "litnm_spec_pl2_o_fast_f";
            } else if (!strcmp(p->vname, "litnm_spec_pl2_nosh_v")) vs = two_only ? "litnm_spec_pl2_o2_nosh_v" : "litnm_spec_pl2_o4_nosh_v";
            else if (!strcmp(p->vname, "litnm_plv_nosh_v")) vs = one ? "litnm_plv1_o_nosh_v" : (two_only ? "litnm_plv2_o_nosh_v" : "litnm_plv_o_nosh_v");
            else if (!strcmp(p->vname, "litnm_spec_plv_nosh_v")) vs = one ? "litnm_spec_plv1_o_nosh_v" : (two_only ? "litnm_spec_plv2_o_nosh_v" : "litnm_spec_plv_o_nosh_v");
            else if (!strcmp(p->vname, "litnm_plv_v")) vs = one ? "litnm_plv1_o_v" : (two_only ? "litnm_plv2_o_v" : "litnm_plv_o_v");
            else if (!strcmp(p->vname, "litnm_spec_plv_v")) vs = one ? "litnm_spec_plv1_o_v" : (two_only ? "litnm_spec_plv2_o_v" : "litnm_spec_plv_o_v");
            /* terrain keeps terrain_pl4_v with one light: the terrain_pl1_o twins drew the lit ground as one flat colour
               (one texel of the base layer, over-lit) whenever a single light was on it, e.g. the hand's light while
               casting Flames (seen in Vita3K, 2026-12-17) */
            else if (!strcmp(p->vname, "lit_skin_pl1_nosh_v")) vs = "lit_skin_pl1_o_nosh_v";
            else if (!strcmp(p->vname, "lit_skin_pl4_nosh_v")) vs = one ? "lit_skin_pl1_o_nosh_v" : (two_only ? "lit_skin_pl2_o_nosh_v" : "lit_skin_pl4_o_nosh_v");
            else if (!strcmp(p->vname, "litnm_skin_pl1_nosh_v")) vs = "litnm_skin_pl1_o_nosh_v";
            else if (!strcmp(p->vname, "litnm_skin_pl2_nosh_v")) vs = two_only ? "litnm_skin_pl2_o2_nosh_v" : "litnm_skin_pl2_o4_nosh_v";
            else if (!strcmp(p->vname, "litnm_skin_plv_nosh_v")) vs = one ? "litnm_skin_plv1_o_nosh_v" : (two_only ? "litnm_skin_plv2_o_nosh_v" : "litnm_skin_plv_o_nosh_v");
            else if (one && !strcmp(p->vname, "lit_skin_pl1_v")) vs = "lit_skin_pl1_o_v";
            else if (one && !strcmp(p->vname, "lit_skin_hair_pl1_v")) vs = "lit_skin_hair_pl1_o_v";
            else if (one && !strcmp(p->vname, "litnm_skin_plv_v")) vs = "litnm_skin_plv1_o_v";
            else if (one && !strcmp(p->vname, "litnm_skin_hair_plv_v")) vs = "litnm_skin_hair_plv1_o_v";
            else if (one && !strcmp(p->vname, "litnm_skin_msn_ss_plv_v")) vs = "litnm_skin_msn_ss_plv1_o_v";
            else if (one && !strcmp(p->vname, "litnm_skin_tint_ss_plv_v")) vs = "litnm_skin_tint_ss_plv1_o_v";
            else if (one && !strcmp(p->vname, "litnm_skin_msn_tint_ss_plv_v")) vs = "litnm_skin_msn_tint_ss_plv1_o_v";
            else if (one && !strcmp(p->vname, "litnm_skin_pl1_v")) vs = "litnm_skin_pl1_o_v";
            else if (one && !strcmp(p->vname, "litnm_skin_msn_pl1_v")) vs = "litnm_skin_msn_pl1_o_v";
            else if (one && !strcmp(p->vname, "litnm_skin_msn_ss_pl2_v")) { vs = "litnm_skin_msn_ss_pl1_o_v"; fs = "litnm_facegen_ss_pl1_fast_f"; }
            else if (one && !strcmp(p->vname, "litnm_skin_tint_ss_pl2_v")) { vs = "litnm_skin_tint_ss_pl1_o_v"; fs = "litnm_tint_ss_pl1_fast_f"; }
            else if (one && !strcmp(p->vname, "litnm_skin_msn_tint_ss_pl2_v")) { vs = "litnm_skin_msn_tint_ss_pl1_o_v"; fs = "litnm_tint_ss_pl1_fast_f"; }
        }
        if (fs != p->fname && p->discard) vs = NULL; /* issue 4: the alpha-tested skin twins have no 1-light program */
        int t = vs ? twin_get(vs, fs, p->layout, p->blend) : -1;
        tab[idx] = (s16)(t >= 0 ? t + 1 : -1);
    }
    return tab[idx] > 0 ? tab[idx] - 1 : -1;
}

int gfx_program_water(int idx, int mode) {
    GfxProgram *p = gfx_program(idx);
    if (!p || !p->used || (u32)mode >= 3u) return -1;
    s16 *tab = s_water[mode];
    if (!tab[idx]) {
        int t = -1;
        const int flow = p->abi && !strcmp(p->vname, "water_flow_v");
        if (p->abi && (flow || !strcmp(p->vname, "water_v")) && !strcmp(p->fname, "water_f")) {
            if (mode == 0) t = twin_get(p->vname, "water_noglint_f", p->layout, p->blend);
            else if (mode == 1) t = flow ? -1 : /* 8200 units away a stream keeps its program */
                                               twin_get("water_far_v", "water_far_f", p->layout, GFX_BLEND_NONE);
            else t = twin_get("water_far_noglint_v", "water_far_noglint_f", p->layout, GFX_BLEND_NONE);
        }
        tab[idx] = (s16)(t >= 0 ? t + 1 : -1);
    }
    return tab[idx] > 0 ? tab[idx] - 1 : -1;
}


/* Interior zero-sun twins (OSK_NO_SUN): drop vSunTS varying and sun TBN/dot/mul while keeping 1-2 per-pixel point lights. */
int gfx_program_nosun(int idx) {
    GfxProgram *p = gfx_program(idx);
    if (!p || !p->used) return -1;
    if (!s_nosun[idx]) {
        const char *vs = NULL, *fs = NULL;
        if (p->abi && p->blend == GFX_BLEND_NONE) {
            if (!strcmp(p->fname, "litnm_pl2_fast_nosh_f") || !strcmp(p->fname, "litnm_pl2_o_nosh_fast_f")) {
                if (!strcmp(p->vname, "litnm_pl2_nosh_v")) { vs = "litnm_pl2_nosun_v"; fs = "litnm_pl2_fast_nosun_f"; }
                else if (!strcmp(p->vname, "litnm_pl2_o2_nosh_v")) { vs = "litnm_pl2_o2_nosun_v"; fs = "litnm_pl2_fast_nosun_f"; }
                else if (!strcmp(p->vname, "litnm_pl2_o4_nosh_v")) { vs = "litnm_pl2_o4_nosun_v"; fs = "litnm_pl2_fast_nosun_f"; }
                else if (!strcmp(p->vname, "litnm_skin_pl2_nosh_v")) { vs = "litnm_skin_pl2_nosun_v"; fs = "litnm_pl2_fast_nosun_f"; }
            } else if (!strcmp(p->fname, "litnm_pl1_fast_nosh_f")) {
                if (!strcmp(p->vname, "litnm_pl1_nosh_v")) { vs = "litnm_pl1_nosun_v"; fs = "litnm_pl1_fast_nosun_f"; }
                else if (!strcmp(p->vname, "litnm_pl1_o_nosh_v")) { vs = "litnm_pl1_o_nosun_v"; fs = "litnm_pl1_fast_nosun_f"; }
                else if (!strcmp(p->vname, "litnm_skin_pl1_nosh_v")) { vs = "litnm_skin_pl1_nosun_v"; fs = "litnm_pl1_fast_nosun_f"; }
            }
        }
        int t = (vs && fs) ? twin_get(vs, fs, p->layout, p->blend) : -1;
        s_nosun[idx] = (s16)(t >= 0 ? t + 1 : -1);
    }
    return s_nosun[idx] > 0 ? s_nosun[idx] - 1 : -1;
}

static inline int skin_compact_tier(u32 bone_count, u32 max_weights) {
    if (bone_count <= 1u) return 0;
    if (bone_count <= 4u) return (max_weights && max_weights <= 2u) ? 1 : 2;
    if (bone_count <= 24u) return 3;
    return -1;
}

int gfx_program_skin_compact(int idx, u32 bone_count, u32 max_weights) {
    GfxProgram *p = gfx_program(idx);
    const int tier = skin_compact_tier(bone_count, max_weights);
    if (!p || !p->used || tier < 0 || !p->bones.param) return -1;
    s16 *tab = s_skin_compact[tier];
    if (!tab[idx]) {
        int t = -1;
        const size_t n = strlen(p->vname);
        if (p->abi && n > 2 && !strcmp(p->vname + n - 2, "_v") && strstr(p->vname, "_skin_")) {
            static const char *const k_suf[4] = {"_b1_v", "_b4w2_v", "_b4_v", "_b24_v"};
            char vs[48];
            for (int k = tier; k < 4 && t < 0; k++) {
                /* Do not fall back from b4 (4-weight) to b4w2 (2-weight); k starts at tier >= 2 for 4-weight */
                if ((n - 2) + strlen(k_suf[k]) < sizeof vs) {
                    snprintf(vs, sizeof vs, "%.*s%s", (int)(n - 2), p->vname, k_suf[k]);
                    if (osk_shader_blob(vs, NULL)) t = twin_get(vs, p->fname, p->layout, p->blend);
                }
            }
        }
        tab[idx] = (s16)(t >= 0 ? t + 1 : -1);
    }
    return tab[idx] > 0 ? tab[idx] - 1 : -1;
}

/* lit_skin_nosh_v -> lit_skin_nosh_edge_v: soft, rim and back light as well (GfxSubDraw.edge). Before the compact twin, of which there
 * is one for 24 bones. -1 = none: hair, faces and skin have no such light. */
int gfx_program_edge(int idx) {
    GfxProgram *p = gfx_program(idx);
    if (!p || !p->used) return -1;
    if (!s_edge[idx]) {
        int t = -1;
        const size_t n = strlen(p->vname);
        char vs[sizeof p->vname];
        if (p->abi && p->bones.param && n > 2 && n + 5 < sizeof vs && !strstr(p->vname, "_edge") && strstr(p->vname, "_skin")) {
            snprintf(vs, sizeof vs, "%.*s_edge_v", (int)(n - 2), p->vname);
            if (osk_shader_blob(vs, NULL)) t = twin_get(vs, p->fname, p->layout, p->blend);
        }
        s_edge[idx] = (s16)(t >= 0 ? t + 1 : -1);
    }
    return s_edge[idx] > 0 ? s_edge[idx] - 1 : -1;
}
int gfx_program_edge_q(int idx, int lazy) {
    GfxProgram *p = gfx_program(idx);
    if (p && p->used && !s_edge[idx] && !lazy) return -2;
    return gfx_program_edge(idx);
}

int gfx_program_skin_compact_q(int idx, u32 bone_count, u32 max_weights, int lazy) {
    GfxProgram *p = gfx_program(idx);
    const int tier = skin_compact_tier(bone_count, max_weights);
    if (!p || !p->used || tier < 0 || !p->bones.param) return -1;
    if (!s_skin_compact[tier][idx] && !lazy) return -2;
    return gfx_program_skin_compact(idx, bone_count, max_weights);
}

/* T-SNOW: projected-snow twin. The per-vertex lit family gets lit_snow*_f, the
 * normal-mapped one litnm_snow*_f and drops its specular term, which pays for the snow (snow has no highlight,
 * and the block's eye row becomes the snow row). Glow-mapped and blended programs have no twin: drawn without snow. */
int gfx_program_snow(int idx) {
    GfxProgram *p = gfx_program(idx);
    if (!p || !p->used) return -1;
    if (!s_snow[idx]) {
        static const char *const kv[][2] = {
            {"lit_v", "lit_snow_v"}, {"lit_pl1_v", "lit_snow_pl1_v"}, {"lit_pl4_v", "lit_snow_pl4_v"},
            {"litnm_v", "litnm_snow_v"}, {"litnm_spec_v", "litnm_snow_v"}, {"litnm_pl1_v", "litnm_snow_pl1_v"},
            {"litnm_pl2_v", "litnm_snow_pl2_v"}, {"litnm_plv_v", "litnm_snow_plv_v"},
            {"litnm_spec_pl1_v", "litnm_snow_pl1_v"}, {"litnm_spec_pl2_v", "litnm_snow_pl2_v"}, {"litnm_spec_plv_v", "litnm_snow_plv_v"},
        };
        static const char *const kf[][2] = {
            {"lit_f", "lit_snow_f"}, {"lit_at_f", "lit_snow_at_f"},
            {"litnm_f", "litnm_snow_f"}, {"litnm_fast_f", "litnm_snow_fast_f"},
            {"litnm_spec_f", "litnm_snow_f"}, {"litnm_spec_fast_f", "litnm_snow_fast_f"},
            {"litnm_pl1_f", "litnm_snow_pl1_f"}, {"litnm_pl1_fast_f", "litnm_snow_pl1_fast_f"},
            {"litnm_pl2_f", "litnm_snow_pl2_f"}, {"litnm_pl2_fast_f", "litnm_snow_pl2_fast_f"},
            {"litnm_spec_pl1_f", "litnm_snow_pl1_f"}, {"litnm_spec_pl1_fast_f", "litnm_snow_pl1_fast_f"},
            {"litnm_spec_pl2_f", "litnm_snow_pl2_f"}, {"litnm_spec_pl2_fast_f", "litnm_snow_pl2_fast_f"},
        }; /* (tests/check_snow_twins.py: every program the switches above can choose is in here) */
        const char *vs = NULL, *fs = NULL;
        if (p->abi && p->blend == GFX_BLEND_NONE) {
            for (unsigned i = 0; i < OSK_ARRAY_COUNT(kv); i++)
                if (!strcmp(p->vname, kv[i][0])) vs = kv[i][1];
            for (unsigned i = 0; i < OSK_ARRAY_COUNT(kf); i++)
                if (!strcmp(p->fname, kf[i][0])) fs = kf[i][1];
        }
        int t = vs && fs ? twin_get(vs, fs, p->layout, p->blend) : -1;
        if (t >= 0 && gfx_program(t)->model.param && !gfx_program(t)->snow.param) t = -1;
        s_snow[idx] = (s16)(t >= 0 ? t + 1 : -1);
    }
    return s_snow[idx] > 0 ? s_snow[idx] - 1 : -1;
}


/* T-NEON: static uDraw[8] twin (GFX_VL_STATIC_NM, 24 B/vert) for non-MSN, non-PL skinned programs. */
int gfx_program_cpuskin(int idx) {
    GfxProgram *p = gfx_program(idx);
    if (!p || !p->used) return -1;
    if (!s_cpuskin[idx]) {
        const char *vs = NULL;
        if (p->abi && p->layout == GFX_VL_SKINNED) {
            /* Skinned programs shadow per vertex (OSK_SKIN_VSH) and pair with *_nosh_f fragments. A shadowed static
             * vertex twin (lit_v / litnm_spec_v) would compute shadow varyings the nosh fragment never reads (and
             * litnm_spec_v's extra TEXCOORD9 overruns what litnm_spec_fast_nosh_f links): the nosh static twin draws the
             * same picture with less vertex work. */
            const int nosh = strstr(p->fname, "nosh") != NULL || strstr(p->vname, "_nosh") != NULL;
            if (!strcmp(p->vname, "litnm_skin_v") || !strcmp(p->vname, "litnm_skin_hair_v") ||
                !strcmp(p->vname, "litnm_skin_nosh_v")) vs = nosh ? "litnm_nosh_v" : "litnm_v";
            else if (!strcmp(p->vname, "litnm_skin_spec_v") || !strcmp(p->vname, "litnm_skin_spec_nosh_v"))
                vs = nosh ? "litnm_spec_nosh_v" : "litnm_spec_v";
            else if (!strcmp(p->vname, "lit_skin_v") || !strcmp(p->vname, "lit_skin_hair_v") ||
                     !strcmp(p->vname, "lit_skin_nosh_v") || !strcmp(p->vname, "lit_skin_hair_nosh_v"))
                vs = nosh ? "lit_nosh_v" : "lit_v";
        }
        int t = vs ? twin_get(vs, p->fname, GFX_VL_STATIC_NM, p->blend) : -1;
        if (t >= 0 && !gfx_program(t)->draw.param) t = -1;
        s_cpuskin[idx] = (s16)(t >= 0 ? t + 1 : -1);
    }
    return s_cpuskin[idx] > 0 ? s_cpuskin[idx] - 1 : -1;
}


/* T-P4: programs the slice creates during play, made at init instead. Lazy creation happens inside mesh_create, i.e.
 * in the stream completion callbacks on the game thread, and costs ~4 ms per program on HARDWARE (run 2 log: 9
 * programs in 37 ms when the first world meshes landed; single stream-zone spikes of 12.6 / 18.1 ms in frames where
 * meshes landed). Set = every non-debug (vs, fs, layout, blend) created by the HARDWARE runs 1 + 2 (log.txt; sky and
 * bringup are created by their own init, dbg_* by the GPU matrix). Pairs whose blobs are not embedded are skipped;
 * anything not listed is still created lazily and shows in the route columns programs_created / program_ms. */
static const struct { const char *vs, *fs; u8 layout; u16 blend; } k_prewarm[] = {
    {"effect_v", "effect_add_f", 1, 3},
    {"effect_v", "effect_add_f", 2, 3},
    {"effect_v", "effect_at_f", 1, 0},
    {"effect_v", "effect_at_f", 2, 0},
    {"particle_v", "effect_add_f", 11, 3},
    {"particle_v", "effect_f", 11, 1},
    {"effect_v", "effect_f", 1, 1},
    {"effect_v", "effect_f", 2, 0},
    {"effect_v", "effect_f", 2, 1},
    {"effect_v", "effect_f", 2, 274},
    {"effect_v", "effect_f", 3, 1},
    {"effect_v", "effect_pal_add_f", 1, 3},
    {"effect_v", "effect_pal_add_f", 2, 3},
    {"effect_v", "effect_pal_f", 1, 1},
    {"effect_v", "effect_pal_f", 2, 1},
    {"effect2_pal_v", "effect2_pal_ca_f", 1, 1},
    {"effect2_pal_v", "effect2_pal_ca_f", 2, 1},
    {"effect2_pal_v", "effect2_pal_c_f", 1, 0},
    {"effect2_pal_v", "effect2_pal_c_f", 2, 0},
    {"effect2_pal_v", "effect2_pal_c_f", 1, 1},
    {"effect2_pal_v", "effect2_pal_c_f", 2, 1},
    {"effect2_pal_v", "effect2_pal_ca_add_f", 1, 3},
    {"effect2_pal_v", "effect2_pal_ca_add_f", 2, 3},
    {"effect2_pal_v", "effect2_pal_c_add_f", 1, 3},
    {"effect2_pal_v", "effect2_pal_c_add_f", 2, 3},
    {"effect2_pal_v", "effect2_pal_c_sum_f", 1, 2}, /* GfxSubDraw.program_sum */
    {"effect2_pal_v", "effect2_pal_c_sum_f", 2, 2},
    {"effect2_pal_v", "effect2_pal_ca_sum_f", 1, 2},
    {"effect2_pal_v", "effect2_pal_ca_sum_f", 2, 2},
    {"particle2_pal_v", "effect2_pal_c_sum_f", 11, 2},
    {"particle2_pal_v", "effect2_pal_ca_sum_f", 11, 2},
    {"particle2_pal_v", "effect2_pal_ca_f", 11, 1},
    {"particle2_pal_v", "effect2_pal_warm_f", 11, 1},
    {"particle2_pal_v", "effect2_pal_c_f", 11, 1},
    {"particle2_pal_v", "effect2_pal_ca_add_f", 11, 3},
    {"particle2_pal_v", "effect2_pal_c_add_f", 11, 3},
    {"effect2_v", "effect2_f", 1, 1}, /* T-EFFECT2: with effect_fast only */
    {"effect2_v", "effect2_pa_f", 1, 1},
    {"effect2_v", "effect2_pa_f", 1, 3},
    {"effect2_v", "effect2_f", 2, 1},
    {"effect2_v", "effect2_f", 2, 3},
    {"effect2_v", "effect2_f", 2, 274},
    {"effect2_v", "effect2_f", 3, 1},
    {"effect2_v", "effect2_pa_f", 2, 1},
    {"particle2_v", "effect2_f", 11, 1},
    {"particle2_v", "effect2_pa_f", 11, 1},
    {"effect2_add_v", "effect2_add_f", 1, 3},
    {"effect2_add_v", "effect2_add_f", 2, 3},
    {"effect2_add_v", "effect2_pa_add_f", 1, 3},
    {"effect2_add_v", "effect2_pa_add_f", 2, 3},
    {"particle2_add_v", "effect2_add_f", 11, 3},
    {"particle2_add_v", "effect2_pa_add_f", 11, 3},
    {"effect2_fit_v", "effect2_fit_f", 1, 1},
    {"effect2_fit_v", "effect2_fit_f", 1, 3},
    {"effect2_fit_v", "effect2_fit_pa_f", 1, 1},
    {"effect2_fit_v", "effect2_fit_pa_f", 1, 3},
    {"effect2_fit_v", "effect2_fit_f", 2, 1},
    {"effect2_fit_v", "effect2_fit_f", 2, 3},
    {"effect2_fit_v", "effect2_fit_pa_f", 2, 1},
    {"effect2_fit_v", "effect2_fit_pa_f", 2, 3},
    {"particle2_v", "effect2_f", 11, 1},
    {"particle2_v", "effect2_f", 11, 3},
    {"particle2_fit_v", "effect2_fit_f", 11, 1},
    {"particle2_fit_v", "effect2_fit_f", 11, 3},
    {"particle2_fit_v", "effect2_fit_pa_f", 11, 1},
    {"particle2_fit_v", "effect2_fit_pa_f", 11, 3},
    {"particle_v", "effect_f", 11, 1},
    {"particle_v", "effect_add_f", 11, 3},
    {"foliage_pl4_v", "lit_at_nosh_f", 2, 0},
    {"foliage_pl4_v", "lit_blend_at_nosh_f", 2, 1},
    {"foliage_pl4_v", "lit_nosh_f", 2, 0},
    {"foliage_v", "lit_at_nosh_f", 2, 0},
    {"foliage_v", "lit_blend_at_nosh_f", 2, 1},
    {"foliage_v", "lit_nosh_f", 2, 0},
    {"foliage_shv_v", "lit_at_nosh_f", 2, 0},
    {"foliage_shv_v", "lit_nosh_f", 2, 0},
    {"lit_shv_v", "lit_at_nosh_f", 2, 0},
    {"grass_v", "lit_at_nosh_f", 1, 0},
    {"grass_v", "lit_nosh_f", 1, 0},
    {"lit_pl4_v", "lit_at_f", 2, 0},
    {"lit_pl4_v", "lit_at_f", 2, 1},
    {"lit_pl4_v", "lit_decal_at_f", 2, 1},
    {"lit_pl4_v", "lit_blend_at_f", 2, 1},
    {"lit_pl4_v", "lit_blend_at_f", 2, 3},
    {"lit_pl4_v", "lit_f", 1, 0},
    {"lit_pl4_v", "lit_f", 2, 0},
    {"lit_pl4_v", "lit_f", 2, 1},
    {"lit_skin_pl4_v", "lit_at_nosh_f", 3, 0},
    {"lit_skin_pl4_v", "lit_at_nosh_f", 3, 1},
    {"lit_skin_pl4_v", "lit_blend_at_nosh_f", 3, 1},
    {"lit_skin_pl4_v", "lit_nosh_f", 3, 0},
    {"lit_skin_pl4_v", "lit_nosh_f", 3, 1},
    {"lit_skin_v", "lit_at_nosh_f", 3, 0},
    {"lit_skin_v", "lit_at_nosh_f", 3, 1},
    {"lit_skin_v", "lit_blend_at_nosh_f", 3, 1},
    {"lit_skin_v", "lit_nosh_f", 3, 0},
    {"lit_skin_v", "lit_nosh_f", 3, 1},
    {"lit_v", "lit_at_f", 2, 0},
    {"lit_v", "lit_at_f", 2, 1},
    {"lit_v", "lit_decal_at_f", 2, 1},
    {"lit_v", "lit_blend_at_f", 2, 1},
    {"lit_v", "lit_blend_at_f", 2, 3},
    {"lit_v", "lit_f", 1, 0},
    {"lit_v", "lit_f", 2, 0},
    {"lit_v", "lit_f", 2, 1},
    {"litnm_pl2_v", "litnm_pl2_f", 2, 0},
    {"litnm_pl2_v", "litnm_pl2_f", 2, 1},
    {"litnm_pl2_v", "litnm_pl2_glow_f", 2, 0},
    {"litnm_skin_pl2_v", "litnm_pl2_fast_nosh_f", 3, 0},
    {"litnm_skin_pl2_v", "litnm_pl2_fast_nosh_f", 3, 1},
    {"litnm_skin_v", "litnm_fast_nosh_f", 3, 0},
    {"litnm_skin_v", "litnm_fast_nosh_f", 3, 1},
    /* skinned armour specular + its shadow-free twin (abi_pair, gfx_program_skin_nosh) */
    {"litnm_skin_spec_v", "litnm_spec_fast_nosh_f", 3, 0},
    {"litnm_skin_spec_v", "litnm_spec_fast_nosh_f", 3, 1},
    {"litnm_skin_spec_nosh_v", "litnm_spec_fast_nosh_f", 3, 0},
    {"litnm_skin_spec_nosh_v", "litnm_spec_fast_nosh_f", 3, 1},
    /* T-CHARS actor programs (gfx_resource.c abi_pair: HAIR, FACEGEN, SKIN tint, model-space normals) */
    {"lit_skin_hair_v", "lit_at_nosh_f", 3, 0},
    {"lit_skin_hair_v", "lit_at_nosh_f", 3, 1},
    {"lit_skin_hair_v", "lit_blend_at_nosh_f", 3, 1},
    {"lit_skin_hair_pl4_v", "lit_at_nosh_f", 3, 0},
    {"lit_skin_hair_pl4_v", "lit_at_nosh_f", 3, 1},
    {"lit_skin_hair_pl4_v", "lit_blend_at_nosh_f", 3, 1},
    {"litnm_skin_msn_v", "litnm_facegen_f", 3, 0},
    {"litnm_skin_msn_pl2_v", "litnm_facegen_pl2_f", 3, 0},
    {"litnm_skin_msn_v", "litnm_f", 3, 0},
    {"litnm_skin_msn_pl2_v", "litnm_pl2_f", 3, 0},
    {"litnm_skin_msn_tint_v", "litnm_tint_f", 3, 0},
    {"litnm_skin_msn_tint_pl2_v", "litnm_tint_pl2_f", 3, 0},
    {"litnm_skin_tint_v", "litnm_tint_f", 3, 0},
    {"litnm_skin_tint_v", "litnm_tint_f", 3, 1},
    {"litnm_skin_tint_pl2_v", "litnm_tint_pl2_f", 3, 0},
    {"litnm_skin_tint_pl2_v", "litnm_tint_pl2_f", 3, 1},
    /* T-CHARS2 (mesh v1.8): skin soft light + specular, eye env map */
    {"litnm_skin_msn_ss_v", "litnm_facegen_ss_f", 3, 0},
    {"litnm_skin_msn_ss_pl2_v", "litnm_facegen_ss_pl2_f", 3, 0},
    {"litnm_skin_msn_tint_ss_v", "litnm_tint_ss_f", 3, 0},
    {"litnm_skin_msn_tint_ss_pl2_v", "litnm_tint_ss_pl2_f", 3, 0},
    {"litnm_skin_tint_ss_v", "litnm_tint_ss_f", 3, 0},
    {"litnm_skin_tint_ss_pl2_v", "litnm_tint_ss_pl2_f", 3, 0},
    {"litnm_skin_eye_v", "litnm_eye_f", 3, 0},
    {"litnm_skin_eye_v", "litnm_eye_f", 3, 1},
    /* issue 4: alpha-tested skin / FaceGen (Khajiit heads) */
    {"litnm_skin_tint_ss_v", "litnm_tint_ss_at_f", 3, 0},
    {"litnm_skin_tint_ss_pl2_v", "litnm_tint_ss_at_pl2_f", 3, 0},
    {"litnm_skin_msn_tint_ss_v", "litnm_tint_ss_at_f", 3, 0},
    {"litnm_skin_msn_tint_ss_pl2_v", "litnm_tint_ss_at_pl2_f", 3, 0},
    {"litnm_skin_msn_ss_v", "litnm_facegen_ss_at_f", 3, 0},
    {"litnm_skin_msn_ss_pl2_v", "litnm_facegen_ss_at_pl2_f", 3, 0},
    /* T-CHARS3: normal-mapped hair tint (opaque & alpha-blended hair layers) */
    {"litnm_skin_hair_v", "litnm_fast_nosh_f", 3, 0},
    {"litnm_skin_hair_v", "litnm_fast_nosh_f", 3, 1},
    {"litnm_skin_hair_pl2_v", "litnm_pl2_fast_nosh_f", 3, 0},
    {"litnm_skin_hair_pl2_v", "litnm_pl2_fast_nosh_f", 3, 1},
    {"litnm_spec_v", "litnm_spec_f", 2, 0},
    {"litnm_spec_v", "litnm_spec_f", 2, 1},
    {"litnm_spec_v", "litnm_spec_f", 2, 274},
    {"litnm_spec_pl2_v", "litnm_spec_pl2_f", 2, 0},
    {"litnm_spec_pl2_v", "litnm_spec_pl2_f", 2, 1},
    {"litnm_spec_pl2_v", "litnm_spec_pl2_f", 2, 274},
    {"litnm_v", "litnm_f", 2, 0},
    {"litnm_v", "litnm_f", 2, 1},
    {"litnm_v", "litnm_f", 2, 3},
    {"litnm_pl2_v", "litnm_pl2_f", 2, 3},
    /* T-INTROVIS glow-mapped statics */
    {"litnm_v", "litnm_glow_f", 2, 0},
    {"litnm_pl2_v", "litnm_pl2_glow_f", 2, 0},
    {"litnm_spec_v", "litnm_spec_glow_f", 2, 0},
    {"lit_v", "lit_glow_f", 1, 0},
    {"lit_v", "lit_glow_f", 2, 0},
    {"lit_pl4_v", "lit_glow_f", 2, 0},
    {"lodmsn_v", "lodmsn_f", 1, 0}, /* + its T-LODHOLE cut twin */
    {"lodmsn_nosm_v", "lodmsn_f", 1, 0},
    {"lod_v", "lit_nosh_f", 1, 0}, {"lodsnow_v", "lit_nosh_f", 1, 0}, {"lodsnowpx_v", "lodsnowpx_f", 1, 0}, /* object LOD (T-LODSNOW) + their cut twins */
    {"lod_v", "lit_at_nosh_f", 1, 0}, {"lodsnow_v", "lit_at_nosh_f", 1, 0}, /* the blocks with holes (asset/lod_holes.h) */
    {"terrain_v", "terrain_f", 4, 0},
    {"terrain_v", "terrain4_f", 4, 0}, {"terrain_v", "terrain3_f", 4, 0},
    {"terrain_v", "terrain2_f", 4, 0}, {"terrain_v", "terrain1_f", 4, 0},
    {"treelod_v", "lit_at_nosh_f", 1, 0},
    {"treelod_nosm_v", "lit_at_nosh_f", 1, 0},
    {"treelod_v", "lit_nosh_f", 1, 0},
    {"water_v", "water_f", 1, 1},
    {"water_v", "water_f", 2, 1},
    {"water_flow_v", "water_f", 1, 1},
    {"water_flow_v", "water_f", 2, 1},
    {"precip_v", "precip_f", 1, 3}, /* gfx_weather.c, same: not on the first rain */
};

static u32 prewarm_dither_all(void) {
    u32 made = 0;
    int hi = GFX_MAX_PROGRAMS;
    while (hi > 0 && !s_prog[hi - 1].used) hi--;
    for (int i = 0; i < hi; i++) { /* twins appended past hi need none: dither twins have no dither twin */
        if (!s_prog[i].used || s_dither[i]) continue;
        if (g_gfx.fast_frag && gfx_program_fast_frag(i) >= 0) continue;
        if ((s_prog[i].blend == GFX_BLEND_NONE || !strncmp(s_prog[i].fname, "lit_decal_at_", 13)) &&
            gfx_program_dither(i) >= 0)
            made++;
    }
    return made;
}

/* lit_nt_* twins of every per-vertex lit static program a tangent layout draws with (item_prog picks them last) */
static u32 prewarm_nmtilt_all(void) {
    u32 made = 0;
    int hi = GFX_MAX_PROGRAMS;
    while (hi > 0 && !s_prog[hi - 1].used) hi--;
    for (int i = 0; i < hi; i++) {
        if (!s_prog[i].used || s_prog[i].layout != GFX_VL_STATIC_NM || s_prog[i].blend == GFX_BLEND_DEPTH_ONLY) continue;
        const int t = gfx_program_nmtilt_q(i, 1);
        if (t < 0) continue;
        made++;
        gfx_program_inst(t);
    }
    return made;
}

static u32 prewarm_shi_all(void) {
    u32 made = 0;
    int hi = GFX_MAX_PROGRAMS;
    while (hi > 0 && !s_prog[hi - 1].used) hi--;
    for (int i = 0; i < hi; i++) {
        if (!s_prog[i].used || s_prog[i].blend == GFX_BLEND_DEPTH_ONLY || s_shi[i]) continue;
        if (g_gfx.fast_frag && gfx_program_fast_frag(i) >= 0) continue;
        const int t = gfx_program_shi(i);
        if (t < 0) continue;
        made++;
        gfx_program_inst(t);
    }
    return made;
}

static void programs_prewarm(void) {
    if (g_gfx.cfg.flags & OSK_GFX_F_BRINGUP_SHADERS) return;
    u64 t0 = gfx_time_us();
    u32 made = 0, twins = 0, split = 0, far = 0, cut = 0, before = g_gfx_programs_created;
    for (u32 i = 0; i < OSK_ARRAY_COUNT(k_prewarm); i++) {
        if (!osk_shader_blob(k_prewarm[i].vs, NULL) || !osk_shader_blob(k_prewarm[i].fs, NULL)) continue;
        if (!g_gfx.effect_fast && (!strncmp(k_prewarm[i].vs, "effect2", 7) || !strncmp(k_prewarm[i].vs, "particle2", 9))) continue;
        int pi = gfx_program_get(k_prewarm[i].vs, k_prewarm[i].fs, k_prewarm[i].layout, k_prewarm[i].blend);
        if (pi >= 0) made++;
        if (pi >= 0 && gfx_program_inst(pi) >= 0) twins++; /* T-M2 instanced twin */
        if (pi >= 0 && (!strcmp(k_prewarm[i].vs, "lodmsn_v") || !strcmp(k_prewarm[i].vs, "treelod_v"))) gfx_program_nosm(pi);
        if (pi >= 0 && !strncmp(k_prewarm[i].vs, "water", 5)) {
            for (int wm = 0; wm < 3; wm++) if (gfx_program_water(pi, wm) >= 0) made++;
        }
        if (pi >= 0) { /* T-ALPHA: depth / colour twins of alpha-tested programs, lit twins of normal-mapped ones */
            int dp, cp;
            if (g_gfx.at_prepass_def && gfx_program_at_split(pi, &dp, &cp)) {
                twins += (gfx_program_inst(dp) >= 0) + (gfx_program_inst(cp) >= 0);
                split++;
            }
            int fp = gfx_program_nm_far(pi);
            if (fp >= 0) far++;
            if (fp >= 0 && gfx_program_inst(fp) >= 0) twins++;
            if (gfx_program_cut(pi) >= 0) cut++; /* T-LODHOLE */
            if (k_prewarm[i].blend == GFX_BLEND_NONE && gfx_program_dither(pi) >= 0) made++; /* Screen-door dither fade */
            if (k_prewarm[i].blend == GFX_BLEND_NONE && k_prewarm[i].layout == GFX_VL_SKINNED && gfx_program_veil(gfx_program_dither(pi), &dp, &cp)) made += 2; /* see-through bodies */
            if (g_gfx.fast_frag) { /* T-NEON fast_frag prewarm (+ its instanced twin) */
                int ff = gfx_program_fast_frag(pi);
                if (ff >= 0) {
                    made++;
                    if (gfx_program_inst(ff) >= 0) twins++;
                }
            }
            if (g_gfx.cpu_skin) { /* T-NEON cpu_skin static uDraw twin prewarm */
                int base = g_gfx.fast_frag && gfx_program_fast_frag(pi) >= 0 ? gfx_program_fast_frag(pi) : pi;
                if (gfx_program_cpuskin(base) >= 0) made++;
            }
            if (g_gfx.pl1_spec) { /* T-NEON2 (Plan #5) _pl1 single-light twins (+ fast_frag / nosh / inst) */
                int p1 = gfx_program_pl1(pi);
                if (p1 >= 0) {
                    made++;
                    int p1f = g_gfx.fast_frag ? gfx_program_fast_frag(p1) : -1;
                    int p1use = p1f >= 0 ? p1f : p1;
                    if (p1f >= 0) made++;
                    if (gfx_program_inst(p1use) >= 0) twins++;
                    int p1nsh = gfx_program_nosh(p1use);
                    if (p1nsh >= 0) {
                        made++;
                        if (gfx_program_inst(p1nsh) >= 0) twins++;
                    }
                    if (k_prewarm[i].blend == GFX_BLEND_NONE && gfx_program_dither(p1) >= 0) made++;
                }
            }
            if (g_gfx.light_sets) { /* T-LIGHTSETS per-vertex lit twins (+ fast_frag / nosh / inst) */
                const int px = gfx_program_plx(pi);
                if (px >= 0) made += 1 + (gfx_program_plx_one(px) >= 0) + (gfx_program_plx_two(px) >= 0);
                int pv = gfx_program_plv(pi);
                if (pv >= 0) {
                    made++;
                    int pvf = g_gfx.fast_frag ? gfx_program_fast_frag(pv) : -1;
                    int pvuse = pvf >= 0 ? pvf : pv;
                    if (pvf >= 0) made++;
                    if (gfx_program_inst(pvuse) >= 0) twins++;
                    int pvnsh = gfx_program_nosh(pvuse);
                    if (pvnsh >= 0) {
                        made++;
                        if (gfx_program_inst(pvnsh) >= 0) twins++;
                    }
                }
            }
            if (g_gfx.foliage_nosoft) { /* T-NEON2 (Plan #5) soft-light-free foliage twins (+ instanced, AT split & dither) */
                int fn = gfx_program_foliage_nosoft(pi);
                if (fn >= 0) {
                    made++;
                    if (gfx_program_inst(fn) >= 0) twins++;
                    if (gfx_program_dither(fn) >= 0) made++;
                    int fdp, fcp;
                    if (g_gfx.at_prepass_def && gfx_program_at_split(fn, &fdp, &fcp))
                        twins += (gfx_program_inst(fdp) >= 0) + (gfx_program_inst(fcp) >= 0);
                }
            }
            { /* Prewarm shadow-free twins (+ instanced & AT split) so out-of-box & interior draws never hitch. */
                int nsh = gfx_program_nosh(pi);
                if (nsh >= 0) {
                    made++;
                    if (gfx_program_inst(nsh) >= 0) twins++;
                    int ndp, ncp;
                    if (g_gfx.at_prepass_def && gfx_program_at_split(nsh, &ndp, &ncp))
                        twins += (gfx_program(ndp)->draw.param && gfx_program_inst(ndp) >= 0) +
                                 (gfx_program(ncp)->draw.param && gfx_program_inst(ncp) >= 0);
                }
                if (gfx_program_skin_nosh(pi) >= 0) made++;
                int f = gfx_program_nm_far(pi);
                if (f >= 0) {
                    int fnsh = gfx_program_nosh(f);
                    if (fnsh >= 0) {
                        made++;
                        if (gfx_program_inst(fnsh) >= 0) twins++;
                    }
                    if (gfx_program_skin_nosh(f) >= 0) made++;
                }
                if (g_gfx.fast_frag) {
                    int ff = gfx_program_fast_frag(pi);
                    if (ff >= 0) {
                        int ffnsh = gfx_program_nosh(ff);
                        if (ffnsh >= 0) {
                            made++;
                            if (gfx_program_inst(ffnsh) >= 0) twins++;
                        }
                        if (gfx_program_skin_nosh(ff) >= 0) made++;
                    }
                }
            }
            if (g_gfx.spec_dist > 0.0f) { /* T-NEON2 (Plan #7) non-specular twin prewarm */
                int ns = gfx_program_no_spec(pi);
                if (ns >= 0) {
                    made++;
                    if (gfx_program(ns)->draw.param && gfx_program_inst(ns) >= 0) twins++;
                    if (g_gfx.fast_frag) {
                        int nsf = gfx_program_fast_frag(ns);
                        if (nsf >= 0 && gfx_program(nsf)->draw.param && gfx_program_inst(nsf) >= 0) twins++;
                    }
                }
            }
        }
        /* T-V3 A/B run (gfx_vs_legacy): the legacy twins are what will be drawn */
        const char *lv = (g_gfx.dbg_sticky & OSK_GFX_DBG_VS_LEGACY) ? gfx_dbg_legacy_vs(k_prewarm[i].vs) : NULL;
        if (lv && osk_shader_blob(lv, NULL) && gfx_program_get(lv, k_prewarm[i].fs, k_prewarm[i].layout, k_prewarm[i].blend) >= 0)
            made++;
    }
    made += gfx_decal_prewarm();
    /* Prewarm fast_frag/nosh/skin_nosh twins of skinned programs before compact palette expansion so
     * zero lazy sceGxmShaderPatcher creations fire when NPCs enter/exit shadow boxes during gameplay! */
    for (int i = 0; i < GFX_MAX_PROGRAMS; i++) {
        if (!s_prog[i].used || !s_prog[i].bones.param) continue;
        int cur = i;
        if (g_gfx.fast_frag) {
            int ff = gfx_program_fast_frag(cur);
            if (ff >= 0) { made++; cur = ff; }
        }
        if (gfx_program_nosh(cur) >= 0) made++;
        if (gfx_program_skin_nosh(cur) >= 0) made++;
    }
    /* Prewarm omni/1-light point-light twins (+ instanced) BEFORE compact palette expansion so
     * skinned 1-light omni shaders also get all b1/b4w2/b4/b24 twins prewarmed cleanly at init! */
    for (int i = 0; i < GFX_MAX_PROGRAMS; i++) {
        if (!s_prog[i].used || !s_prog[i].abi || s_prog[i].pl_n == 0u) continue;
        if (g_gfx.fast_frag && gfx_program_fast_frag(i) >= 0) continue;
        for (int mode = 0; mode <= 2; mode++) {
            int po = gfx_program_pl_omni(i, mode);
            if (po >= 0) {
                made++;
                if (gfx_program_inst(po) >= 0) twins++;
            }
        }
    }
    /* Prewarm interior zero-sun twins (+ instanced) BEFORE compact palette expansion so
     * skinned litnm_skin_pl*_nosun_v also gets b1/b4w2/b4/b24 twins cleanly at init! */
    for (int i = 0; i < GFX_MAX_PROGRAMS; i++) {
        if (!s_prog[i].used || !s_prog[i].abi || s_prog[i].pl_n == 0u) continue;
        int ns = gfx_program_nosun(i);
        if (ns >= 0) {
            made++;
            if (gfx_program_inst(ns) >= 0) twins++;
        }
    }
    /* Prewarm compact skinned palette twins (b1/b4w2/b4/b24) so no lazy creations fire mid-frame! */
    for (int i = 0; i < GFX_MAX_PROGRAMS; i++) {
        if (!s_prog[i].used) continue;
        if (s_prog[i].bones.param && s_prog[i].bones_cap == OSK_SKIN_PALETTE) {
            if (g_gfx.fast_frag && gfx_program_fast_frag(i) >= 0) continue;
            static const u32 k_bc[4] = {1u, 4u, 4u, 24u};
            static const u32 k_mw[4] = {1u, 2u, 4u, 4u};
            for (u32 t = 0; t < 4u; t++)
                if (gfx_program_skin_compact(i, k_bc[t], k_mw[t]) >= 0) made++;
        }
    }
    /* Dither twins of every derived program (nosh / omni / compact skin / fast / snow...): item_prog picks the dither twin
     * last, so a fade on any of them would otherwise create it lazily on the first fade (a ~4 ms patcher stall). */
    made += prewarm_dither_all();
    made += prewarm_nmtilt_all();
    made += prewarm_shi_all();
    /* init-time creations are not play-time creations: keep the P3 counters for the latter */
    g_gfx_programs_created = before;
    g_gfx_program_us = 0;
    GFX_LOGI("programs: %u of %u prewarmed + %u instanced twins + %u T-ALPHA depth/colour pairs + %u lit far twins + %u "
             "T-LODHOLE cut twins in %llu us (T-P4: no lazy creation in stream callbacks for these)", made,
             (unsigned)OSK_ARRAY_COUNT(k_prewarm), twins, split, far, cut, (unsigned long long)(gfx_time_us() - t0));
}

void gfx_programs_prewarm_snow(void) {
    const u64 t0 = gfx_time_us();
    const u32 before = g_gfx_programs_created, before_us = g_gfx_program_us;
    u32 made = 0, inst = 0;
    for (int i = 0; i < GFX_MAX_PROGRAMS; i++) {
        if (!s_prog[i].used || s_prog[i].is_snow) continue;
        if (g_gfx.fast_frag && gfx_program_fast_frag(i) >= 0) continue;
        const int t = gfx_program_snow(i);
        if (t < 0) continue;
        made++;
        inst += gfx_program_inst(t) >= 0;
        const int nsh = gfx_program_nosh(t);
        if (nsh >= 0) {
            made++;
            inst += gfx_program_inst(nsh) >= 0;
        }
    }
    made += prewarm_dither_all(); /* fades of the snow twins never stall on the first one */
    made += prewarm_shi_all();    /* interior-of-shadow-box twins of snow programs */
    g_gfx_programs_created = before; /* init-time creations (programs_prewarm) */
    g_gfx_program_us = before_us;
    GFX_LOGI("programs: snow twins of %u programs prewarmed (%u instanced) in %llu us; patcher USSE vertex %u B, fragment %u B",
             made, inst, (unsigned long long)(gfx_time_us() - t0), sceGxmShaderPatcherGetVertexUsseMemAllocated(g_gfx.patcher),
             sceGxmShaderPatcherGetFragmentUsseMemAllocated(g_gfx.patcher));
}

int gfx_programs_init(void) {
    u32 n;
    osk_shader_blobs(&n);
    GFX_LOGI("%u embedded GXP programs", n);
    g_gfx.prog_clear = gfx_program_get("bringup_clear_v", "bringup_clear_f", GFX_VL_CLEAR, GFX_BLEND_NONE);
    g_gfx.prog_text = gfx_program_get("bringup_text_v", "bringup_text_f", GFX_VL_TEXT, GFX_BLEND_ALPHA);
    /* osk_gfx_fade overlay: the clear program with alpha blending (optional: -1 disables the fade) */
    g_gfx.prog_localmap = -1; /* gfx_localmap.c */
    g_gfx.prog_fade = gfx_program_get("bringup_clear_v", "bringup_clear_f", GFX_VL_CLEAR, GFX_BLEND_ALPHA);
    g_gfx.prog_gamma = gfx_program_get("bringup_clear_v", "gamma_f", GFX_VL_CLEAR, GFX_BLEND_NONE);
    gfx_program_get("shadowvol_v", "bringup_clear_f", GFX_VL_POS3, GFX_BLEND_DEPTH_ONLY); /* gfx_submit.c draw_shadows */
    gfx_program_get("bringup_clear_v", "bringup_clear_f", GFX_VL_CLEAR, GFX_BLEND_MUL);
    if (g_gfx.prog_clear >= 0 && g_gfx.prog_text >= 0) programs_prewarm();
    return (g_gfx.prog_clear >= 0 && g_gfx.prog_text >= 0) ? 0 : -1;
}

void gfx_programs_shutdown(void) {
    for (int i = 0; i < GFX_MAX_PROGRAMS; i++) {
        GfxProgram *p = &s_prog[i];
        if (!p->used) continue;
        sceGxmShaderPatcherReleaseFragmentProgram(g_gfx.patcher, p->fp);
        sceGxmShaderPatcherReleaseVertexProgram(g_gfx.patcher, p->vp);
        p->used = 0;
    }
    for (u32 i = 0; i < s_reg_count; i++) sceGxmShaderPatcherUnregisterProgram(g_gfx.patcher, s_reg[i].id);
    s_reg_count = 0;
    memset(s_lit, 0, sizeof s_lit);
    memset(s_at_depth, 0, sizeof s_at_depth);
    memset(s_at_colour, 0, sizeof s_at_colour);
    memset(s_veil_depth, 0, sizeof s_veil_depth);
    memset(s_at_own_depth, 0, sizeof s_at_own_depth);
    memset(s_veil_colour, 0, sizeof s_veil_colour);
    memset(s_nm_far, 0, sizeof s_nm_far);
    memset(s_cut, 0, sizeof s_cut);
    memset(s_dither, 0, sizeof s_dither);
    memset(s_cpuskin, 0, sizeof s_cpuskin);
    memset(s_fast_frag, 0, sizeof s_fast_frag);
    memset(s_pl1, 0, sizeof s_pl1);
    memset(s_plv, 0, sizeof s_plv);
    memset(s_plx, 0, sizeof s_plx);
    memset(g_gfx_twin_plx_few, 0, sizeof g_gfx_twin_plx_few);
    memset(s_fol_nosoft, 0, sizeof s_fol_nosoft);
    memset(s_no_spec, 0, sizeof s_no_spec);
    memset(s_nosh, 0, sizeof s_nosh);
    memset(s_shi, 0, sizeof s_shi);
    memset(s_skin_nosh, 0, sizeof s_skin_nosh);
    memset(s_pl_omni, 0, sizeof s_pl_omni);
    memset(s_water, 0, sizeof s_water);
    memset(s_edge, 0, sizeof s_edge);
    memset(s_skin_compact, 0, sizeof s_skin_compact);
    memset(s_snow, 0, sizeof s_snow);
    memset(s_nmtilt, 0, sizeof s_nmtilt);
    memset(s_nosun, 0, sizeof s_nosun);
    memset(s_nosm, 0, sizeof s_nosm);
    memset(s_prog_hash, 0, sizeof s_prog_hash);
}
