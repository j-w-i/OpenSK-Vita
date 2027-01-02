#include "core/fidelity.h"
#include "mock_submit.h"
#include "vcache_stats.h"
#include "asset/mesh_runs.h"
#include "asset/resource.h"
#include "offview_stats.h"
#include "gfx/gfx_actorshade.h"
#include "gfx/gfx_cpuskin.h"
#include "gfx/gfx_meshlod.h"
#include "gfx/gfx_governor.h"
#include "gfx/gfx_lightset.h"
#include "gfx/gfx_matanim.h"
#include "platform/platform.h"
#include "world/cull.h"
#include "world/synth_mesh.h"

#include <math.h>

#include <osk/mesh.h>
#include <osk/world.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MS_MAX 65536

typedef struct MsObj {
    const u8 *payload;
    OskMaterialTextures *tex; /* material_count entries (mesh) */
    OskGpuTexture terr[4][5];
    u8 kind;                  /* 0 none, 1 mesh, 2 terrain */
    OskMeshRuns *runs;        /* asset/mesh_runs.h */
} MsObj;

static MsObj g_obj[MS_MAX];

static int s_runs_on = -1; /* OSK_MESH_RUNS=0: whole lists */
/* Draw calls the visible runs of a draw take, and the triangles left out. */
static u32 mock_runs(const MsObj *o, const OskDrawItem *it, u32 lv, u32 tris, u32 *skipped);

static void set_tex(MsObj *o, const OskMaterialTextures *tex) {
    const OskMeshHeader *h = (const OskMeshHeader *)o->payload;
    free(o->tex);
    o->tex = NULL;
    if (!tex || !h->material_count) return;
    o->tex = (OskMaterialTextures *)malloc(sizeof *tex * h->material_count);
    if (o->tex) memcpy(o->tex, tex, sizeof *tex * h->material_count);
}

void mock_submit_mesh(u32 h, const void *payload, const OskMaterialTextures *tex) {
    if (h >= MS_MAX) return;
    mock_submit_forget(h);
    g_obj[h].payload = (const u8 *)payload;
    g_obj[h].kind = 1;
    set_tex(&g_obj[h], tex);
    const OskResMeshIoHint *hint = osk_res_mesh_io_hint();
    if (hint && hint->runs_ptr) {
        g_obj[h].runs = *hint->runs_ptr;
        *hint->runs_ptr = NULL;
    }
}

void mock_submit_mesh_textures(u32 h, const OskMaterialTextures *tex) {
    if (h < MS_MAX && g_obj[h].kind == 1) set_tex(&g_obj[h], tex);
}

void mock_submit_terrain(u32 h, const void *payload, const OskGpuTexture lt[4][5]) {
    if (h >= MS_MAX) return;
    mock_submit_forget(h);
    g_obj[h].payload = (const u8 *)payload;
    g_obj[h].kind = 2;
    if (lt) memcpy(g_obj[h].terr, lt, sizeof g_obj[h].terr);
}

void mock_submit_forget(u32 h) {
    if (h >= MS_MAX) return;
    vcs_forget(h);
    free(g_obj[h].tex);
    free(g_obj[h].runs);
    memset(&g_obj[h], 0, sizeof g_obj[h]);
}

/* Program id interning: the approximate program value -> small id for the sort key (gfx uses 7 bits). */
static s64 g_prog_vals[128];
static u32 g_prog_n;
static u32 prog_id(s64 v) {
    for (u32 i = 0; i < g_prog_n; i++) if (g_prog_vals[i] == v) return i;
    if (g_prog_n < 128) { g_prog_vals[g_prog_n] = v; return g_prog_n++; }
    return 127;
}

static u64 fnv64(const void *d, size_t n, u64 h) {
    const u8 *b = (const u8 *)d;
    for (size_t i = 0; i < n; i++) { h ^= b[i]; h *= 1099511628211ull; }
    return h;
}

/* Sort/material model (E4, mirrors gfx_submit.c): OSK_MOCK_SORT=producer keeps the producer's keys and per-submesh
 * material blocks (the O1 model); default = gfx's re-key (program | diffuse | shared block, terrain by layer set)
 * with content-shared material blocks (meshes: material + dequantisation; terrain: one block per z step). */
static int mock_producer_sort(void) {
    static int v = -1;
    if (v < 0) { const char *e = getenv("OSK_MOCK_SORT"); v = e && !strcmp(e, "producer"); }
    return v;
}

/* T-E6 per-mesh LOD (mirror of gfx_submit.c draw_mesh_lod; threshold OSK_MESH_LOD_PX, default 2.0 (T-LOD2), 0 = off) */
static const OskFrameView *g_view;
static OskMeshLodCache g_lod_cache;
/* T-M3 quality profile defaults (m1 = the values below) */
static struct { f32 mesh_lod_px, gov_budget, gov_base, gov_px, gov_lod; } g_q = {2.0f, 34.f, 0.f, 0.f, 0.f};
void mock_submit_set_quality(f32 mesh_lod_px, f32 gov_budget_ms, f32 gov_base_ms, f32 gov_max_px, f32 gov_lod_max) {
    g_q.mesh_lod_px = mesh_lod_px;
    g_q.gov_budget = gov_budget_ms;
    g_q.gov_base = gov_base_ms;
    g_q.gov_px = gov_max_px;
    g_q.gov_lod = gov_lod_max;
}
void mock_submit_set_view(const OskFrameView *view) { g_view = view; }
static f32 g_actor_lod_px; /* T-ACTORLOD, osk_gfx_set_actor_lod */
void mock_submit_set_actor_lod(f32 px) { g_actor_lod_px = px > 0.f ? px : 0.f; }
static f32 mock_lod_px(void) {
    static f32 v = -1.f;
    if (v < 0.f) { const char *e = getenv("OSK_MESH_LOD_PX"); v = e ? (f32)atof(e) : g_q.mesh_lod_px; }
    return v;
}
/* T-D1: OSK_LODBLK_OFF=1 = distant LOD blocks at full detail (mirror of OSK_GFX_DBG_LODBLK_LOD_OFF / gfx_lodblk_off) */
static int mock_lodblk_off(void) {
    static int v = -1;
    if (v < 0) { const char *e = getenv("OSK_LODBLK_OFF"); v = e && *e == '1'; }
    return v;
}
static u32 mock_runs(const MsObj *o, const OskDrawItem *it, u32 lv, u32 tris, u32 *skipped) {
    if (s_runs_on < 0) {
        const char *e = getenv("OSK_MESH_RUNS");
        s_runs_on = !e || *e != '0';
    }
    const OskMeshRuns *r = o->runs;
    const OskMeshHeader *h = (const OskMeshHeader *)o->payload;
    if (!r || !s_runs_on || !g_view || lv >= r->levels || it->lod_cell_mask * (it->lod != 0)) return 1;
    const u32 k = lv * r->submeshes + it->submesh, a = osk_mesh_runs_first(r)[k], n = osk_mesh_runs_first(r)[k + 1u] - a;
    if (!n) return 1;
    OskRunView v;
    OskRunSpan sp[16];
    OskRunView sides;
    osk_run_sides(&sides, g_view->view_proj);
    osk_run_view(&v, &sides, it->world, h->pos_scale, h->pos_bias);
    const u32 ns = osk_mesh_runs_visible(&v, osk_mesh_runs_run(r) + a, n, tris * 3u, sp, 16);
    u32 drawn = 0;
    for (u32 i = 0; i < ns; i++) drawn += sp[i].count / 3u;
    *skipped = tris - drawn;
    return ns;
}

static f32 mock_proj_scale(void) { return 272.0f / tanf(0.5f * (g_view->fov_y > 0.01f ? g_view->fov_y : 1.134f)); }
static u32 mock_mesh_lod_px(const OskDrawItem *it, const OskMeshHeader *h, const OskMeshLodTable *lt, f32 px) {
    if (!g_view || !lt || px <= 0.f) return 0;
    if (it->bones) /* T-ACTORLOD: px = the actor threshold, no history */
        return osk_meshlod_select(lt->error, lt->level_count, osk_meshlod_k(it->world, h->sphere, g_view->cam_pos, mock_proj_scale()), px, ~0u);
    if (it->lod && mock_lodblk_off()) return 0;
    return osk_meshlod_select_cached(&g_lod_cache, it->world, it->mesh, lt->error, lt->level_count,
                                      it->lod ? osk_meshlod_k_block(it->world, h->sphere, h->bounds_min, h->bounds_max, g_view->cam_pos,
                                                                    mock_proj_scale())
                                              : osk_meshlod_k(it->world, h->sphere, g_view->cam_pos, mock_proj_scale()), px);
}
static f32 mock_lodblk_lod_px(void);
static u32 mock_mesh_lod(const OskDrawItem *it, const OskMeshHeader *h, const OskMeshLodTable *lt) {
    const f32 b = it->lod ? mock_lodblk_lod_px() : 0.f;
    return mock_mesh_lod_px(it, h, lt, it->bones ? g_actor_lod_px : b > 0.f ? b : mock_lod_px());
}

static int mock_toggle_read(const char *file, const char *env, int def);
static f32 mock_toggle_f32(const char *file, const char *env, f32 def_on);

/* T-SPIKE frame-cost governor (gfx/gfx_governor.h, same decisions as gfx_submit.c). OSK_GOVERNOR unset = on with the
 * defaults, "0" = off (pre-T-SPIKE), else "budget_ms [max_px [lod_max [min_px [pl_us [at_us]]]]]" (mirror of gfx_governor.txt). */
static OskGov g_gov;
static int mock_gov_on(void) {
    static int v = -1;
    if (v < 0) {
        OskGovConfig c;
        osk_gov_defaults(&c);
        c.budget_ms = g_q.gov_budget > 0.f ? g_q.gov_budget : 0.f; /* T-M3 profile (m1: 34) */
        if (g_q.gov_base > 0.f) c.base_ms = g_q.gov_base;
        if (g_q.gov_px > 0.f) c.max_px = g_q.gov_px;
        if (g_q.gov_lod > 0.f) c.lod_max = g_q.gov_lod;
        c.at_us = mock_toggle_f32("gov_at.txt", "OSK_GOV_AT", 18.0f); /* T-NEON2 (Plan #7) */
        const char *e = getenv("OSK_GOVERNOR");
        if (e && *e) osk_gov_parse(&c, e);
        osk_gov_init(&g_gov, &c);
        v = c.budget_ms > 0.f;
        fprintf(stderr, "mock submit: frame-cost governor %s (budget %.1f ms, radius %.2f..%.2f px, LOD x%.2f max, at_us %.1f)\n",
                v ? "on" : "off", (double)c.budget_ms, (double)g_gov.cfg.min_px, (double)g_gov.cfg.max_px,
                (double)g_gov.cfg.lod_max, (double)g_gov.cfg.at_us);
    }
    return v;
}
const OskGovStats *mock_submit_governor(void) { return &g_gov.last; }
static int mock_plant(const OskMeshHeader *h) { /* gfx_resource.c: all of it alpha-tested foliage */
    const u8 *b = (const u8 *)h;
    for (u32 k = 0; k < h->submesh_count; k++) {
        const OskSubmesh *sm = (const OskSubmesh *)(b + h->submesh_offset) + k;
        const OskMaterial *mt = sm->material < h->material_count ? (const OskMaterial *)(b + h->material_offset) + sm->material : NULL;
        if (!mt || !(mt->flags & OSK_MAT_ALPHA_TEST) || (mt->shader_class != OSK_SHADER_FOLIAGE && !(mt->flags & OSK_MAT_TREE_ANIM))) return 0;
    }
    return h->submesh_count > 0;
}
static f32 mock_gov_px(const OskDrawItem *it, const OskMeshHeader *h, f32 k) { return h->sphere[3] * k * osk_gov_weight(h->sphere[3], mock_plant(h), osk_draw_shuts(it)); }
f32 mock_submit_gov_px(const OskDrawItem *it, const OskFrameView *v) { /* -1: the governor leaves it alone */
    u32 kind;
    const OskMeshHeader *h = (const OskMeshHeader *)mock_submit_payload(it->mesh, &kind);
    const u32 pass = (u32)(it->sort_key >> OSK_SORT_PASS_SHIFT);
    if (kind != 1 || !h || it->lod || it->bones || (pass != OSK_PASS_OPAQUE && pass != OSK_PASS_ALPHA_TEST)) return -1.f;
    const f32 scale = 272.0f / tanf(0.5f * (v->fov_y > 0.01f ? v->fov_y : 1.134f)), k = osk_meshlod_k(it->world, h->sphere, v->cam_pos, scale);
    return osk_gov_far(k, scale) ? mock_gov_px(it, h, k) : -1.f;
}

/* T-M2 static instancing, mirror of gfx_submit.c: OSK_INST = max triangles per instance (default 256 = the Vita default,
 * 0 = off). Candidates: opaque / alpha-test mesh items, not skinned, <= max triangles after LOD, whose program has an
 * instanced twin (lit / foliage / lod / lodmsn / litnm / litnm_spec: not effect, water, sky, skinned layout or synthetic
 * meshes) and is not swapped for a point-light variant (approximated with the mesh sphere; the Vita tests the
 * submesh's). The key's low 24 bits become mesh | submesh | LOD level; equal-key runs (<= 64) draw once. */
static int mock_toggle_read(const char *file, const char *env, int def);
static u32 mock_inst_max(void) {
    static int init;
    static u32 v;
    if (!init) {
        init = 1;
        const char *e = getenv("OSK_INST");
        if (e && *e) v = (u32)strtoul(e, NULL, 0);
        else v = mock_toggle_read("inst_merge.txt", "OSK_INST_MERGE", 0) ? 1024u : 256u;
    }
    return v;
}
static int mock_inst_program(const OskMeshHeader *h, const OskMaterial *mt) {
    if (!mt || osk_synth_kind(h) || h->vertex_format == OSK_VF_SKINNED) return 0;
    if ((mt->flags & (OSK_MAT_EFFECT | OSK_MAT_WATER | OSK_MAT_SKY)) || mt->shader_class == OSK_SHADER_EFFECT ||
        mt->shader_class == OSK_SHADER_WATER || mt->shader_class == OSK_SHADER_SKY)
        return 0;
    return 1;
}
/* T-NEON host toggles (default OFF; <data_root><name>.txt + env OSK_<NAME>, matching Vita gfx_gxm.c). */
static struct {
    int init, actor_pl_cull, cpu_skin, fast_frag, pl1_spec, foliage_nosoft, inst_merge;
    f32 spec_dist;
    u64 frames, skinned_draws, pl_culled, cskin_draws, cskin_verts, cskin_ns, fast_frag_draws;
    u64 pl_draws, pl1_draws, foliage_draws, foliage_nosoft_draws, merged_saved, spec_draws, spec_dropped;
    OskVertStaticNm *scratch;
    u32 scratch_cap;
} g_tneon;

static int mock_toggle_read(const char *file, const char *env, int def) {
    int v = def;
    char path[512];
    snprintf(path, sizeof path, "%s%s", osk_data_root(), file);
    FILE *f = fopen(path, "rb");
    if (f) {
        int x = 0;
        if (fscanf(f, "%d", &x) == 1) v = x != 0;
        fclose(f);
    }
    const char *ev = getenv(env);
    if (ev && *ev) v = atoi(ev) != 0;
    return v;
}

static f32 mock_toggle_f32(const char *file, const char *env, f32 def_on) {
    f32 v = 0.f;
    char path[512];
    snprintf(path, sizeof path, "%s%s", osk_data_root(), file);
    FILE *f = fopen(path, "rb");
    if (f) {
        f32 x = 0.f;
        if (fscanf(f, "%f", &x) == 1) v = x > 0.f ? (x == 1.f ? def_on : x) : 0.f;
        fclose(f);
    }
    const char *ev = getenv(env);
    if (ev && *ev) {
        f32 x = (f32)atof(ev);
        v = x > 0.f ? (x == 1.f ? def_on : x) : 0.f;
    }
    return v;
}

static f32 mock_lodblk_lod_px(void) {
    static f32 v = -1.f;
    if (v < 0.f) {
        v = mock_toggle_f32("lodblk_opt.txt", "OSK_LODBLK_OPT", 12.0f);
        if (!(v > 0.f) && !getenv("OSK_LODBLK_OPT")) v = OSK_LODBLK_PX;
    }
    return v;
}

static void tneon_report(void) {
    if (!g_tneon.frames) return;
    double f = (double)g_tneon.frames;
    fprintf(stderr,
            "T-NEON (HOST, %llu frames, toggles actor_pl_cull=%d cpu_skin=%d fast_frag=%d pl1_spec=%d foliage_nosoft=%d inst_merge=%d spec_dist=%.0f, kernel=%s): "
            "skinned %.1f/f, actor_pl_culled %.1f/f, cpu_skin %.1f draws / %.0f verts / %.1f us/f, fast_frag %.1f/f, "
            "pl1 %.1f/%.1f pl/f, foliage_nosoft %.1f/%.1f fol/f, merged_saved %.1f/f, spec_drop %.1f/%.1f/f\n",
            (unsigned long long)g_tneon.frames, g_tneon.actor_pl_cull, g_tneon.cpu_skin, g_tneon.fast_frag,
            g_tneon.pl1_spec, g_tneon.foliage_nosoft, g_tneon.inst_merge, (double)g_tneon.spec_dist,
            osk_cpuskin_is_neon() ? "NEON" : "scalar", g_tneon.skinned_draws / f, g_tneon.pl_culled / f,
            g_tneon.cskin_draws / f, g_tneon.cskin_verts / f, (double)g_tneon.cskin_ns / (1000.0 * f),
            g_tneon.fast_frag_draws / f, g_tneon.pl1_draws / f, g_tneon.pl_draws / f,
            g_tneon.foliage_nosoft_draws / f, g_tneon.foliage_draws / f, g_tneon.merged_saved / f,
            g_tneon.spec_dropped / f, g_tneon.spec_draws / f);
    free(g_tneon.scratch);
    g_tneon.scratch = NULL;
    g_tneon.scratch_cap = 0;
}

static void tneon_init_once(void) {
    if (g_tneon.init) return;
    g_tneon.init = 1;
    g_tneon.actor_pl_cull = mock_toggle_read("actor_pl_cull.txt", "OSK_ACTOR_PL_CULL", 1);
    g_tneon.cpu_skin = mock_toggle_read("cpu_skin.txt", "OSK_CPU_SKIN", 0);
    g_tneon.fast_frag = mock_toggle_read("fast_frag.txt", "OSK_FAST_FRAG", 1);
    g_tneon.pl1_spec = mock_toggle_read("pl1_spec.txt", "OSK_PL1_SPEC", 0);
    g_tneon.foliage_nosoft = mock_toggle_read("foliage_nosoft.txt", "OSK_FOLIAGE_NOSOFT", 0);
    g_tneon.inst_merge = mock_toggle_read("inst_merge.txt", "OSK_INST_MERGE", 0);
    g_tneon.spec_dist = mock_toggle_f32("spec_dist.txt", "OSK_SPEC_DIST", 1500.0f);
    if (g_tneon.actor_pl_cull || g_tneon.cpu_skin || g_tneon.fast_frag || g_tneon.pl1_spec ||
        g_tneon.foliage_nosoft || g_tneon.inst_merge || g_tneon.spec_dist > 0.f) {
        fprintf(stderr, "mock submit: T-NEON toggles actor_pl_cull=%d cpu_skin=%d fast_frag=%d pl1_spec=%d foliage_nosoft=%d inst_merge=%d spec_dist=%.0f (%s)\n",
                g_tneon.actor_pl_cull, g_tneon.cpu_skin, g_tneon.fast_frag, g_tneon.pl1_spec, g_tneon.foliage_nosoft,
                g_tneon.inst_merge, (double)g_tneon.spec_dist, osk_cpuskin_is_neon() ? "NEON" : "scalar");
        atexit(tneon_report);
    }
}

/* The material has a point-light program (gfx_resource.c abi_pair_pl; mirror of GfxSubDraw.program_pl >= 0). */
static int mock_pl_program(const OskMeshHeader *h, const OskMaterial *mt) {
    if (!mt || osk_synth_kind(h)) return 0;
    if ((mt->flags & (OSK_MAT_EFFECT | OSK_MAT_WATER | OSK_MAT_SKY)) || mt->shader_class == OSK_SHADER_LOD ||
        mt->shader_class == OSK_SHADER_EFFECT || mt->shader_class == OSK_SHADER_WATER || mt->shader_class == OSK_SHADER_SKY)
        return 0;
    if (h->vertex_format == OSK_VF_SKINNED) return mt->shader_class != OSK_SHADER_EYE;
    return !((mt->flags & OSK_MAT_GLOW) && mt->glow_key &&
             !(mt->flags & (OSK_MAT_ALPHA_TEST | OSK_MAT_ALPHA_BLEND | OSK_MAT_TREE_ANIM | OSK_MAT_LAYER_PARALLAX)) &&
             (mt->shader_class == OSK_SHADER_LIT || mt->shader_class == OSK_SHADER_LIT_NM));
}

/* ... and it lights 2 of them per pixel (a _pl2 program): the draws the per-pixel cap counts. */
static int mock_pl_per_pixel(const OskMeshHeader *h, const OskMaterial *mt) {
    if (!(mt->flags & OSK_MAT_NORMAL_MAP)) return 0;
    if ((mt->flags & OSK_MAT_ALPHA_TEST) && !(mt->flags & OSK_MAT_AT_SOLID)) return 0;
    if (h->vertex_format == OSK_VF_SKINNED) return 1;
    return h->vertex_format == OSK_VF_STATIC_NM && !(mt->flags & OSK_MAT_MODEL_SPACE_NORMALS) &&
           mt->shader_class != OSK_SHADER_FOLIAGE;
}

/* World sphere of a draw for the point-light tests, as gfx_submit.c draw_point_lit / draw_light_set. */
static f32 mock_pl_sphere(const OskDrawItem *it, const OskMeshHeader *h, f32 c[3]) {
    if (h->vertex_format == OSK_VF_SKINNED) {
        f32 r = osk_actor_pl_sphere(h->sphere, it->world, c);
        return r < 0.f ? 1e6f : r;
    }
    const OskSubmesh *sm = (const OskSubmesh *)((const u8 *)h + h->submesh_offset) + it->submesh;
    if (!(sm->sphere[3] > 0.f)) { f32 r = osk_actor_pl_sphere(h->sphere, it->world, c); return r < 0.f ? 1e6f : r; }
    return osk_draw_world_sphere(it->world, sm->sphere, c);
}

/* T-LIGHTSETS (gfx/gfx_lightset.h; OskFrameView.light_sets), mirror of gfx_submit.c */
static OskLightSets g_ls;
static OskLightSetTable g_lst;
static OskLightCap g_lcap;
static OskLightBoxCache g_lbox;

/* The boxes around a still draw's triangles (world sphere c, r), NULL while they are not known. */
static const OskLightBoxDraw *mock_light_boxes(const OskDrawItem *it, const OskMeshHeader *h, f32 r, OskLightBoxDraw *bx) {
    if (h->vertex_format == OSK_VF_SKINNED || r < OSK_LBOX_MIN_R) return NULL;
    const u32 s = osk_lbox_find(&g_lbox, it->mesh, it->submesh);
    if (s == 0xFFFFu) {
        const OskSubmesh *sm = (const OskSubmesh *)((const u8 *)h + h->submesh_offset) + it->submesh;
        osk_lbox_request(&g_lbox, it->mesh, it->submesh,
                         (const u8 *)h + h->vertex_offset + (size_t)sm->vertex_first * h->vertex_stride, h->vertex_stride,
                         sm->vertex_count, (const u16 *)((const u8 *)h + h->index_offset) + sm->index_first, sm->index_count,
                         h->pos_scale);
        return NULL;
    }
    g_lbox.e[s].frame = g_lbox.frame;
    *bx = (OskLightBoxDraw){&g_lbox.e[s].b, it->world, h->pos_scale, h->pos_bias};
    return g_lbox.e[s].state == OSK_LBOX_READY ? bx : NULL;
}

/* Draws with more than the 4 lights a shader takes (above eps) */
static struct { unsigned long long draws, over; u32 most; } g_l4;
static void mock_count_lights(const f32 c[3], f32 r, const OskLightBoxDraw *bx) {
    u32 n = 0;
    for (u32 m = osk_lset_hits(&g_ls, c, r); m; m &= m - 1u) {
        const u32 i = (u32)__builtin_ctz(m);
        f32 dx = c[0] - g_ls.x[i], dy = c[1] - g_ls.y[i], dz = c[2] - g_ls.z[i], d = sqrtf(dx * dx + dy * dy + dz * dz) - r;
        const f32 d2 = bx ? osk_lbox_dist2(bx, g_ls.x[i], g_ls.y[i], g_ls.z[i]) : d > 0.f ? d * d : 0.f;
        n += g_ls.peak[i] * (1.f - d2 * g_ls.ir2[i]) > g_ls.eps;
    }
    g_l4.draws++;
    g_l4.over += n > OSK_LSET_SLOTS;
    if (n > g_l4.most) g_l4.most = n;
}

/* The light set of a LAND quadrant (gfx_submit.c draw_light_set on a terrain mesh). */
static OskLsetKey mock_terrain_set(const OskDrawItem *it, const OskTerrainHeader *h, f32 sp[4]) {
    osk_lset_terrain_sphere(h, it->submesh, sp);
    if (!osk_lset_hits(&g_ls, sp, sp[3])) return 0;
    const u32 s = osk_lbox_find(&g_lbox, it->mesh, it->submesh);
    OskLightBoxDraw bx;
    const OskLightBoxDraw *b = NULL;
    if (s == 0xFFFFu) {
        osk_lbox_request(&g_lbox, it->mesh, it->submesh, (const u8 *)h + h->quad[it->submesh].vertex_offset, 16,
                         OSK_TERRAIN_QUAD_VERTS * OSK_TERRAIN_QUAD_VERTS, (const u16 *)((const u8 *)h + h->index_offset),
                         h->index_count, h->pos_scale);
    } else {
        g_lbox.e[s].frame = g_lbox.frame;
        bx = (OskLightBoxDraw){&g_lbox.e[s].b, NULL, h->pos_scale, h->pos_bias};
        if (g_lbox.e[s].state == OSK_LBOX_READY) b = &bx;
    }
    const OskLsetKey key = osk_lset_pick(&g_ls, sp, sp[3], 0, b);
    if (key) mock_count_lights(sp, sp[3], b);
    return key;
}

/* Mirror of gfx_submit.c draw_light_set. */
static OskLsetKey mock_light_set(const OskDrawItem *it, const OskMeshHeader *h) {
    f32 c[3];
    const f32 r = mock_pl_sphere(it, h, c);
    if (!osk_lset_hits(&g_ls, c, r)) return 0;
    OskLightBoxDraw bx;
    const OskLightBoxDraw *b = mock_light_boxes(it, h, r, &bx);
    const OskLsetKey key = osk_lset_pick(&g_ls, c, r, h->vertex_format == OSK_VF_SKINNED, b);
    if (key) mock_count_lights(c, r, b);
    return key;
}

static u8 mock_point_lit(const OskDrawItem *it, const OskMeshHeader *h, const OskMaterial *mt) {
    if (!g_view || !g_view->point_light_count || !mock_pl_program(h, mt)) return 0;
    u32 nl = g_view->point_light_count < 4 ? g_view->point_light_count : 4;
    if (h->vertex_format == OSK_VF_SKINNED && !g_tneon.actor_pl_cull) return (u8)((1u << nl) - 1u);
    f32 c[3];
    const f32 r = mock_pl_sphere(it, h, c);
    u8 mask = 0;
    for (u32 l = 0; l < nl; l++) {
        const f32 *L = g_view->point_lights[l];
        f32 dx = c[0] - L[0], dy = c[1] - L[1], dz = c[2] - L[2], rr = r + L[3];
        if (dx * dx + dy * dy + dz * dz < rr * rr) mask |= (u8)(1u << l);
    }
    return mask;
}

/* Point-light report (HOST, always): point-lit draws, light sets and their frame copies, and how much the lamp light on
 * still draws changes while they stay on screen. The light of a draw = the sum of its lights at the nearest point of its
 * boxes (gfx_lightbox.h) or sphere, 1 - d^2 / R^2, as the shaders; a lamp gives up to ~3. switch = the light of a draw
 * came on (> 0.25) or went out (< 0.05); its distance = camera to the draw's brightest lamp. A lamp whose sphere was
 * outside the view before or is after lights nothing on screen: not counted. per-pixel = draws with a _pl2 program; cover
 * = their projected front-facing triangles as a share of the screen (OSK_PL_AREA=1; overdraw counted, so an upper bound). */
#define MS_POP_SET 65536u
static struct { const f32 *world; u32 ms, frame; f32 lamp, lp[4][4], pp[4], top; OskLsetKey key; u8 on, plv; } g_pop[MS_POP_SET];
static u8 g_pl_plv; /* the draw mock_pl_draw is given is lit per vertex */
static OskFrustum g_fr, g_fr_prev;
static struct {
    unsigned long long frames, lit, lit_static, lit_actor, sets, blocks, switches, jumps, modes, mode_hard, sw_dist[3], lights, shed, ppx, plv, terr;
    u32 frame, from, lit_max, sets_max, blocks_max, init;
    double px, area;
} g_plr;
static void pl_report(void) {
    if (!g_plr.frames) return;
    const double f = (double)g_plr.frames;
    fprintf(stderr,
            "T-LIGHTSETS (HOST, %llu frames, light_sets %d): lights %.1f, point-lit draws %.1f/f (max %u; static %.1f actor %.1f), "
            "per pixel %.1f cover %.3f, per vertex %.1f + terrain %.1f, unlit by governor %.1f, cap px %.0f, sets %.1f (max %u), frame copies %.1f (max %u) | still draws: lamp light "
            "switched %llu, jumped %llu (lamp nearer than 1500: %llu, 1500-2500: %llu, farther: %llu) | more than 4 lights: %.2f%% of lit draws, max %u"
            " | a lamp moved between per pixel and per vertex: %llu times, a third of it or more in one frame %llu\n",
            (unsigned long long)g_plr.frames, g_view ? (int)g_view->light_sets : 0, g_plr.lights / f, g_plr.lit / f, g_plr.lit_max,
            g_plr.lit_static / f, g_plr.lit_actor / f, g_plr.ppx / f, g_plr.area / f, (g_plr.lit - g_plr.ppx) / f, g_plr.terr / f,
            g_plr.shed / f, g_plr.px / f, g_plr.sets / f, g_plr.sets_max,
            g_plr.blocks / f, g_plr.blocks_max, g_plr.switches, g_plr.jumps, g_plr.sw_dist[0], g_plr.sw_dist[1], g_plr.sw_dist[2],
            g_l4.draws ? 100.0 * (double)g_l4.over / (double)g_l4.draws : 0.0, g_l4.most,
            g_plr.modes, g_plr.mode_hard);
}

/* The draw's front-facing triangles on screen (either winding, halved), as a share of the screen. */
static double mock_draw_cover(const OskDrawItem *it, const OskMeshHeader *h) {
    const OskSubmesh *sm = (const OskSubmesh *)((const u8 *)h + h->submesh_offset) + it->submesh;
    const u8 *vb = (const u8 *)h + h->vertex_offset + (size_t)sm->vertex_first * h->vertex_stride;
    const u16 *ib = (const u16 *)((const u8 *)h + h->index_offset) + sm->index_first;
    const f32 *M = g_view->view_proj, *W = it->world;
    double sum = 0;
    if (h->vertex_format == OSK_VF_SKINNED || !W) return 0;
    for (u32 t = 0; t + 2 < sm->index_count; t += 3) {
        double p[3][2];
        int ok = 1;
        for (int k = 0; k < 3 && ok; k++) {
            const s16 *q = (const s16 *)(vb + (size_t)ib[t + k] * h->vertex_stride);
            f32 o[3], w[3];
            for (int a = 0; a < 3; a++) o[a] = (f32)q[a] * h->pos_scale[a] + h->pos_bias[a];
            for (int a = 0; a < 3; a++) w[a] = W[a * 4] * o[0] + W[a * 4 + 1] * o[1] + W[a * 4 + 2] * o[2] + W[a * 4 + 3];
            const f32 cw = M[12] * w[0] + M[13] * w[1] + M[14] * w[2] + M[15];
            if (cw < 8.f) { ok = 0; break; }
            for (int a = 0; a < 2; a++) {
                double v = (M[a * 4] * w[0] + M[a * 4 + 1] * w[1] + M[a * 4 + 2] * w[2] + M[a * 4 + 3]) / cw;
                p[k][a] = v < -1 ? -1 : v > 1 ? 1 : v;
            }
        }
        if (ok) sum += fabs((p[1][0] - p[0][0]) * (p[2][1] - p[0][1]) - (p[2][0] - p[0][0]) * (p[1][1] - p[0][1])) * 0.5;
    }
    return sum * 0.25 * 0.5;
}
/* The draw's lamps changed, and only by lamps that came into or left the view: nothing on screen changed. */
static int pop_unseen(f32 now[4][4], f32 was[4][4]) {
    int changed = 0;
    for (int side = 0; side < 2; side++) {
        f32 (*a)[4] = side ? was : now, (*b)[4] = side ? now : was;
        for (int i = 0; i < 4; i++) {
            int in = !(a[i][3] > 0.f);
            for (int j = 0; j < 4 && !in; j++) in = !memcmp(a[i], b[j], sizeof a[i]);
            if (in) continue;
            if (osk_frustum_sphere(side ? &g_fr : &g_fr_prev, a[i], a[i][3])) return 0;
            changed = 1;
        }
    }
    return changed;
}
/* The largest part of one lamp's light that went from per pixel to per vertex or back since the frame before (0..1): the two
 * look different on a rough surface, so a large part at once is a flicker. pp = each slot's part lit per pixel. */
static f32 mock_mode_step(f32 now[4][4], const f32 pp[4], f32 was[4][4], const f32 wpp[4]) {
    f32 most = 0.f;
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4 && now[i][3] > 0.f; j++)
            if (!memcmp(now[i], was[j], sizeof now[i]) && fabsf(pp[i] - wpp[j]) > most) most = fabsf(pp[i] - wpp[j]);
    return most;
}
static void mock_pl_draw(const OskDrawItem *it, const OskMeshHeader *h, u8 mask, OskLsetKey key) {
    if (it->bones || !it->world) return;
    f32 c[3], rgb[3] = {0, 0, 0}, lamp = 0.f, lamp_a = 0.f, lp[4][4], pp[4] = {0, 0, 0, 0};
    memset(lp, 0, sizeof lp);
    const f32 r = mock_pl_sphere(it, h, c);
    OskLightBoxDraw bd;
    const OskLightBoxDraw *bx = NULL;
    if (mask && r >= OSK_LBOX_MIN_R && !(bx = mock_light_boxes(it, h, r, &bd))) return; /* not known yet */
    for (u32 l = 0, k = (u32)key; l < OSK_LSET_SLOTS && mask; l++, k >>= 8) {
        f32 P[3], R, col[3];
        if (g_view->light_sets) {
            if (!k) break;
            const u32 i = (k >> 4) & 15u;
            P[0] = g_ls.x[i]; P[1] = g_ls.y[i]; P[2] = g_ls.z[i]; R = g_ls.r[i];
            for (int j = 0; j < 3; j++) col[j] = g_ls.rgb[i][j] * (f32)(k & 15u) / 15.f;
            if (l < 2 && !g_pl_plv) pp[l] = 1.f - (f32)(osk_lset_mixed(key) >> (l * 4u) & 15u) * (1.f / 8.f);
        } else {
            if (l >= g_view->point_light_count) break;
            memcpy(P, g_view->point_lights[l], sizeof P);
            R = g_view->point_lights[l][3];
            memcpy(col, g_view->point_lights[l] + 4, sizeof col);
        }
        f32 d2;
        if (bx) {
            d2 = osk_lbox_dist2(bx, P[0], P[1], P[2]);
        } else {
            f32 dx = c[0] - P[0], dy = c[1] - P[1], dz = c[2] - P[2], d = sqrtf(dx * dx + dy * dy + dz * dz) - r;
            d2 = d > 0.f ? d * d : 0.f;
        }
        const f32 a = 1.f - d2 / (R * R);
        if (!(a > 0.f)) continue;
        lp[l][0] = P[0]; lp[l][1] = P[1]; lp[l][2] = P[2]; lp[l][3] = R;
        for (int j = 0; j < 3; j++) rgb[j] += col[j] * a;
        if (a * col[0] > lamp_a) {
            f32 dx = P[0] - g_view->cam_pos[0], dy = P[1] - g_view->cam_pos[1], dz = P[2] - g_view->cam_pos[2];
            lamp_a = a * col[0];
            lamp = sqrtf(dx * dx + dy * dy + dz * dz);
        }
    }
    const u32 ms = (it->mesh << 8) ^ it->submesh;
    u32 s = ((u32)((uintptr_t)it->world >> 2) * 2654435761u ^ ms * 0x85EBCA77u) & (MS_POP_SET - 1u);
    for (u32 p = 0; p < 16; p++, s = (s + 1u) & (MS_POP_SET - 1u)) {
        const int same = g_pop[s].world == it->world && g_pop[s].ms == ms;
        if (g_pop[s].frame + 1u >= g_plr.frame && !same) continue;
        f32 top = 0.f;
        for (int j = 0; j < 3; j++)
            if (rgb[j] > top) top = rgb[j];
        if (same && g_pop[s].frame + 1u == g_plr.frame) {
            const u8 on = top > 0.25f ? 1 : top < 0.05f ? 0 : g_pop[s].on;
            if (on != g_pop[s].on && !pop_unseen(lp, g_pop[s].lp)) {
                const f32 lamp_d = on ? lamp : g_pop[s].lamp;
                g_plr.switches++;
                const u32 b = lamp_d <= 0.f ? 3u : lamp_d < 1500.f ? 0u : lamp_d < 2500.f ? 1u : 2u;
                if (b < 3u) g_plr.sw_dist[b]++;
            }
            g_pop[s].on = on;
            const f32 step = mock_mode_step(lp, pp, g_pop[s].lp, g_pop[s].pp);
            g_plr.modes += step > 0.f;
            g_plr.mode_hard += step > 0.3f;
            /* jump: the lamp light of a still draw changed by more than 0.1 from one frame to the next */
            if (fabsf(top - g_pop[s].top) > 0.1f && !pop_unseen(lp, g_pop[s].lp)) {
                static int log = -1;
                if (log < 0) log = getenv("OSK_PL_POP_LOG") != NULL;
                g_plr.jumps++;
                if (log)
                    fprintf(stderr, "PLJUMP f%u mesh %u/%u %.2f -> %.2f key %08x -> %08x plv %u -> %u cam %.0f %.0f %.0f\n",
                            g_plr.frame, it->mesh, it->submesh, (double)g_pop[s].top, (double)top, (unsigned)g_pop[s].key,
                            (unsigned)key, g_pop[s].plv, g_pl_plv, (double)g_view->cam_pos[0], (double)g_view->cam_pos[1],
                            (double)g_view->cam_pos[2]);
                if (log)
                    for (int q = 0; q < 4; q++)
                        fprintf(stderr, "   slot %d was %.0f %.0f %.0f r%.0f  now %.0f %.0f %.0f r%.0f\n", q, (double)g_pop[s].lp[q][0],
                                (double)g_pop[s].lp[q][1], (double)g_pop[s].lp[q][2], (double)g_pop[s].lp[q][3], (double)lp[q][0],
                                (double)lp[q][1], (double)lp[q][2], (double)lp[q][3]);
                if (log) {
                    fprintf(stderr, "   lights:");
                    for (u32 q = 0; q < g_ls.n; q++)
                        fprintf(stderr, " [%u %.0f %.0f %.0f r%.0f p%.2f fade%.2f age%.2f]", q, (double)g_ls.x[q], (double)g_ls.y[q], (double)g_ls.z[q],
                                (double)g_ls.r[q], (double)g_ls.peak[q], (double)g_ls.fade[q], (double)g_ls.age[q]);
                    fprintf(stderr, "\n");
                }
            }
        } else {
            g_pop[s].on = top > 0.15f;
        }
        g_pop[s].world = it->world;
        g_pop[s].ms = ms;
        g_pop[s].lamp = lamp;
        g_pop[s].top = top;
        g_pop[s].key = key;
        g_pop[s].plv = g_pl_plv;
        memcpy(g_pop[s].lp, lp, sizeof lp);
        memcpy(g_pop[s].pp, pp, sizeof pp);
        g_pop[s].frame = g_plr.frame;
        return;
    }
}

/* T-M2: OSK_MOCK_DRAW_STATS=1 prints, at exit, per-frame averages of what draw-structure changes could save (HOST
 * counts only, label HOST):
 *   block runs   = runs of consecutive (world, mesh) items in producer order among the drawn items: per-draw vertex
 *                  blocks built once per run (T-V3b block reuse) instead of once per draw;
 *   unique refs  = distinct (world, mesh) pairs (lower bound of block builds with a whole-frame cache);
 *   same-ref merge = draws of one (world, mesh) with an identical (program, state, textures, material, LOD level) as an
 *                  earlier submesh of that ref: mergeable offline by re-indexing (same vertex buffer, one draw);
 *   instancing   = draws of a (mesh, submesh, LOD level) already drawn this frame (one draw per group would remain),
 *                  all and <= 256 tris;
 *   state-free   = draws whose program, state, textures and material equal the previous draw in submit order. */
typedef struct MsDrawRec {
    u32 pidx;            /* producer index */
    const void *world;
    u32 mesh, submesh, lv, tris;
    s64 prog, state;
    u32 tex0, tex1;
    u64 mat;
} MsDrawRec;
static struct {
    int on, init;
    u64 frames, draws, tris, block_runs, unique_refs, merge_draws, merge_tris, inst_draws, inst_small_draws,
        inst_small_tris, state_free, small64, inst_on_draws, inst_on_items, inst_on_tris;
} g_ds;
static MsDrawRec *g_dr;
static u32 g_dr_cap;
static int cmp_dr_pidx(const void *a, const void *b) {
    const MsDrawRec *x = (const MsDrawRec *)a, *y = (const MsDrawRec *)b;
    return x->pidx < y->pidx ? -1 : x->pidx > y->pidx;
}
static int cmp_dr_ref(const void *a, const void *b) {
    const MsDrawRec *x = (const MsDrawRec *)a, *y = (const MsDrawRec *)b;
    if (x->world != y->world) return (uintptr_t)x->world < (uintptr_t)y->world ? -1 : 1;
    if (x->mesh != y->mesh) return x->mesh < y->mesh ? -1 : 1;
    if (x->prog != y->prog) return x->prog < y->prog ? -1 : 1;
    if (x->state != y->state) return x->state < y->state ? -1 : 1;
    if (x->tex0 != y->tex0) return x->tex0 < y->tex0 ? -1 : 1;
    if (x->tex1 != y->tex1) return x->tex1 < y->tex1 ? -1 : 1;
    if (x->mat != y->mat) return x->mat < y->mat ? -1 : 1;
    if (x->lv != y->lv) return x->lv < y->lv ? -1 : 1;
    return x->pidx < y->pidx ? -1 : x->pidx > y->pidx;
}
static int cmp_dr_inst(const void *a, const void *b) {
    const MsDrawRec *x = (const MsDrawRec *)a, *y = (const MsDrawRec *)b;
    if (x->mesh != y->mesh) return x->mesh < y->mesh ? -1 : 1;
    if (x->submesh != y->submesh) return x->submesh < y->submesh ? -1 : 1;
    if (x->lv != y->lv) return x->lv < y->lv ? -1 : 1;
    return x->pidx < y->pidx ? -1 : x->pidx > y->pidx;
}
static void ds_report(void) {
    if (!g_ds.frames) return;
    double f = (double)g_ds.frames;
    fprintf(stderr,
            "T-M2 draw structure (HOST, %llu frames, per-frame avg): draws %.1f tris %.0f | block runs %.1f (%.1f%% of "
            "draws) unique refs %.1f | same-ref merge -%.1f draws (%.0f tris) | instancing -%.1f draws, <=256 tris "
            "-%.1f (%.0f tris) | state-free draws %.1f | <=64-tri draws %.1f\n",
            (unsigned long long)g_ds.frames, g_ds.draws / f, g_ds.tris / f, g_ds.block_runs / f,
            g_ds.draws ? 100.0 * g_ds.block_runs / g_ds.draws : 0.0, g_ds.unique_refs / f, g_ds.merge_draws / f,
            g_ds.merge_tris / f, g_ds.inst_draws / f, g_ds.inst_small_draws / f, g_ds.inst_small_tris / f,
            g_ds.state_free / f, g_ds.small64 / f);
    if (g_ds.inst_on_items)
        fprintf(stderr, "T-M2 instancing (HOST, OSK_INST): %.1f instanced draws per frame drew %.1f items, %.0f tris\n",
                g_ds.inst_on_draws / f, g_ds.inst_on_items / f, g_ds.inst_on_tris / f);
}
static void ds_frame(u32 n) {
    if (!n) return;
    g_ds.frames++;
    g_ds.draws += n;
    MsDrawRec *r = g_dr;
    for (u32 i = 0; i < n; i++) { g_ds.tris += r[i].tris; g_ds.small64 += r[i].tris <= 64; }
    /* state-free: submit order (as recorded) */
    for (u32 i = 1; i < n; i++)
        g_ds.state_free += r[i].prog == r[i - 1].prog && r[i].state == r[i - 1].state && r[i].tex0 == r[i - 1].tex0 &&
                           r[i].tex1 == r[i - 1].tex1 && r[i].mat == r[i - 1].mat;
    qsort(r, n, sizeof *r, cmp_dr_pidx);
    for (u32 i = 0; i < n; i++) g_ds.block_runs += !i || r[i].world != r[i - 1].world || r[i].mesh != r[i - 1].mesh;
    qsort(r, n, sizeof *r, cmp_dr_ref);
    for (u32 i = 0; i < n; i++) {
        int same_ref = i && r[i].world == r[i - 1].world && r[i].mesh == r[i - 1].mesh;
        g_ds.unique_refs += !same_ref;
        if (same_ref && r[i].world && r[i].prog == r[i - 1].prog && r[i].state == r[i - 1].state &&
            r[i].tex0 == r[i - 1].tex0 && r[i].tex1 == r[i - 1].tex1 && r[i].mat == r[i - 1].mat && r[i].lv == r[i - 1].lv) {
            g_ds.merge_draws++;
            g_ds.merge_tris += r[i].tris;
        }
    }
    qsort(r, n, sizeof *r, cmp_dr_inst);
    for (u32 i = 1; i < n; i++)
        if (r[i].mesh == r[i - 1].mesh && r[i].submesh == r[i - 1].submesh && r[i].lv == r[i - 1].lv) {
            g_ds.inst_draws++;
            if (r[i].tris <= 256) { g_ds.inst_small_draws++; g_ds.inst_small_tris += r[i].tris; }
        }
}

static u8 *s_drawn; /* T-V3b: per list item, drawn this frame (producer order) */
static u32 s_drawn_cap;
typedef struct SortRec { u64 key; u32 idx; } SortRec;
static int cmp_rec(const void *a, const void *b) {
    const SortRec *x = (const SortRec *)a, *y = (const SortRec *)b;
    if (x->key != y->key) return x->key < y->key ? -1 : 1;
    return x->idx < y->idx ? -1 : x->idx > y->idx;
}

/* T-FXANIM (gfx_resource.c gfx_matanim_ub): an animated submesh binds this frame's evaluated copy of its material
 * block, built once per frame per (mesh, submesh). Returns the material-bind identity of the draw (distinct per animated
 * submesh) and evaluates on first use this frame (HOST timing, same header as the Vita path). */
#define MS_ANIM_SET 4096u /* power of two; per-frame (mesh, submesh) set */
static u32 s_anim_key[MS_ANIM_SET], s_anim_stamp[MS_ANIM_SET], s_anim_frame;
static u64 mock_matanim(const OskMeshHeader *h, u32 mesh, u32 submesh, const OskMaterial *mt, u32 mat_index,
                        MockSubmitStats *out) {
    static int off = -1; /* A/B: OSK_MATANIM_OFF=1 = rest state, like ux0:data/opensk/gfx_matanim_off on Vita */
    if (off < 0) off = getenv("OSK_MATANIM_OFF") && *getenv("OSK_MATANIM_OFF") == '1';
    if (off) return 0;
    const OskMatAnimTable *at = osk_matanim_table(h, 0xFFFFFFF0u);
    const OskMatAnimMaterial *am = at ? osk_matanim_find(at, mat_index) : NULL;
    if (!am) return 0;
    u32 key = (mesh << 8) ^ submesh ^ 0x9E3779B9u, slot = ((key * 2654435761u) >> 20) & (MS_ANIM_SET - 1u);
    for (u32 probe = 0; probe < MS_ANIM_SET; probe++, slot = (slot + 1u) & (MS_ANIM_SET - 1u)) {
        if (s_anim_stamp[slot] == s_anim_frame && s_anim_key[slot] == key) break; /* evaluated this frame */
        if (s_anim_stamp[slot] != s_anim_frame) {
            s_anim_stamp[slot] = s_anim_frame;
            s_anim_key[slot] = key;
            struct timespec t0, t1;
            clock_gettime(CLOCK_MONOTONIC, &t0);
            f32 blk[OSK_M_COUNT][4];
            memset(blk, 0, sizeof blk);
            osk_matanim_eval(blk, mt, osk_matanim_tracks(at) + am->track_first, am->track_count, osk_matanim_keys(at),
                             g_view ? g_view->time_seconds : 0.0f, 0);
            clock_gettime(CLOCK_MONOTONIC, &t1);
            out->matanim_evals++;
            out->matanim_ns += (u32)((t1.tv_sec - t0.tv_sec) * 1000000000ll + (t1.tv_nsec - t0.tv_nsec));
            volatile f32 sink = blk[OSK_M_UV][3];
            (void)sink;
            break;
        }
    }
    return (1ull << 62) | ((u64)mesh << 16) | submesh; /* own block: never shared with another draw */
}

void mock_submit_frame(const OskDrawList *list, MockSubmitStats *out) {
    memset(out, 0, sizeof *out);
    if (!list || !list->count) return;
    if (++s_anim_frame == 0) s_anim_frame = 1; /* T-FXANIM per-frame set */
    static SortRec *rec;
    static u8 *s_lv, *s_keep, *s_inst;
    static u32 rec_cap;
    if (list->count > rec_cap) {
        free(rec);
        free(s_lv);
        free(s_keep);
        free(s_inst);
        rec_cap = list->count * 2;
        rec = (SortRec *)malloc(sizeof *rec * rec_cap);
        s_lv = (u8 *)malloc(rec_cap);
        s_keep = (u8 *)malloc(rec_cap);
        s_inst = (u8 *)malloc(rec_cap);
    }
    /* T-SPIKE pass A (mirror of gfx_submit.c): per-mesh LOD level, projected radius, triangles -> governor */
    osk_gov_begin(&g_gov, mock_gov_on());
    static f32 *s_r;
    static u32 *s_tris, r_cap;
    static u8 *s_pl, *s_at; /* T-GOVPL pl_us, T-NEON2 at_us */
    static OskLsetKey *s_lkey;     /* T-LIGHTSETS */
    static u8 *s_lset, *s_plv;
    const int lsets = g_view && g_view->light_sets;
    u32 pl_shed = 0;
    static u32 lbox_frame;
    osk_lbox_begin(&g_lbox, ++lbox_frame); /* light_sets 0: only for the report */
    tneon_init_once();
    if (lsets) {
        osk_lset_begin(&g_ls, g_view, OSK_LSET_SLOTS);
        g_ls.px = osk_lcap_px(&g_lcap, g_view->light_set_cap);
        osk_lset_table_begin(&g_lst);
        osk_lcap_begin(&g_lcap);
    }
    if (list->count > r_cap) {
        free(s_r);
        free(s_tris);
        free(s_pl);
        free(s_at);
        free(s_lkey);
        free(s_lset);
        free(s_plv);
        r_cap = rec_cap;
        s_r = (f32 *)malloc(sizeof *s_r * r_cap);
        s_tris = (u32 *)malloc(sizeof *s_tris * r_cap);
        s_pl = (u8 *)malloc(r_cap);
        s_at = (u8 *)malloc(r_cap);
        s_lkey = (OskLsetKey *)malloc(sizeof *s_lkey * r_cap);
        s_lset = (u8 *)malloc(r_cap);
        s_plv = (u8 *)malloc(r_cap);
    }
    const f32 gov_lod = osk_gov_lod_px(&g_gov, mock_lod_px());
    const f32 gov_lodblk = mock_lodblk_lod_px();
    for (u32 i = 0; i < list->count; i++) {
        const OskDrawItem *it = &list->items[i];
        s_lv[i] = 0;
        s_keep[i] = 0;
        s_r[i] = -1.f;
        s_pl[i] = 0;
        s_at[i] = 0;
        s_lkey[i] = 0;
        s_lset[i] = 0;
        s_plv[i] = 0;
        f32 lpx = -1.f;
        if (it->mesh >= MS_MAX) continue;
        const MsObj *o = &g_obj[it->mesh];
        if (o->kind == 2) {
            if (it->submesh > 3) continue;
            s_tris[i] = ((const OskTerrainHeader *)o->payload)->index_count / 3;
            if (lsets && g_ls.n) { /* T-LIGHTSETS: lit per vertex */
                f32 sp[4];
                const OskLsetKey lk = mock_terrain_set(it, (const OskTerrainHeader *)o->payload, sp);
                s_plv[i] = lk != 0;
                s_lkey[i] = lk;
                s_pl[i] = (u8)((1u << osk_lset_count(lk)) - 1u);
            }
        } else if (o->kind == 1) {
            const OskMeshHeader *h = (const OskMeshHeader *)o->payload;
            if (it->submesh >= h->submesh_count) continue;
            const OskSubmesh *sm = (const OskSubmesh *)(o->payload + h->submesh_offset) + it->submesh;
            const OskMeshLodTable *lt = osk_meshlod_table(h, 0xFFFFFFF0u);
            const OskMaterial *pmt = sm->material < h->material_count
                                         ? (const OskMaterial *)(o->payload + h->material_offset) + sm->material
                                         : NULL;
            if (!lsets) {
                s_pl[i] = pmt ? mock_point_lit(it, h, pmt) : 0;
            } else if (g_ls.n && mock_pl_program(h, pmt)) {
                OskLsetKey lk = mock_light_set(it, h);
                if (lk) {
                    f32 mc[3];
                    const f32 mr = osk_lset_px_sphere(it->world, h->sphere, it->bones != NULL, mc);
                    lpx = osk_lset_px(&g_ls, lk, mc, mr, g_view->cam_pos, mock_proj_scale());
                    const int pp = mock_pl_per_pixel(h, pmt);
                    lk = osk_lset_mode(&g_ls, lk, lpx, pp, &s_plv[i]);
                    if (!pp) lpx = -1.f;
                    s_lkey[i] = lk;
                    s_pl[i] = (u8)((1u << osk_lset_count(lk)) - 1u);
                }
            }
            const f32 mk = g_view ? osk_meshlod_k(it->world, h->sphere, g_view->cam_pos, mock_proj_scale()) : 0.f;
            const int gov_far = !g_view || osk_gov_far(mk, mock_proj_scale()); /* issue #4: near objects keep their detail */
            u32 lv = mock_mesh_lod_px(it, h, lt, it->bones ? g_actor_lod_px : (it->lod && gov_lodblk > 0.f) ? gov_lodblk
                                                                          : gov_far ? gov_lod : mock_lod_px());
            s_lv[i] = (u8)lv;
            u32 tris = sm->index_count / 3;
            if (lv) tris = osk_meshlod_ranges(lt)[(lv - 1) * h->submesh_count + it->submesh].index_count / 3;
            if (it->lod && it->lod_cell_mask) {
                const OskMeshCellRange *ct = osk_mesh_cell_table(h, 0xFFFFFFF0u);
                if (ct) { OskMeshLodRange runs[16]; u32 skipped;
                    osk_mesh_cell_runs(&ct[lv * h->submesh_count + it->submesh], it->lod_cell_mask, runs, &skipped);
                    tris -= skipped;
                }
            }
            s_tris[i] = tris;
            u32 pass = (u32)(it->sort_key >> OSK_SORT_PASS_SHIFT);
            s_at[i] = pass == OSK_PASS_ALPHA_TEST ? 1u : 0u;
            if (g_view && (pass == OSK_PASS_OPAQUE || pass == OSK_PASS_ALPHA_TEST) && !it->lod && !it->bones && gov_far)
                s_r[i] = mock_gov_px(it, h, mk);
            if (s_pl[i] && !lsets && !osk_gov_pl_keep(&g_gov, s_r[i] >= 0.f, s_r[i])) { /* T-GOVPL third lever */
                s_pl[i] = 0;
                pl_shed++;
                osk_gov_pl_shed(&g_gov);
            }
            if (lv && !tris) { s_keep[i] = 1; continue; } /* empty LOD level: no draw (counted as saved below) */
        } else {
            continue;
        }
        s_keep[i] = 2;
        if (lpx >= 0.f && !(s_r[i] >= 0.f && s_r[i] < g_gov.cull_px)) osk_lcap_add(&g_lcap, lpx);
        if (s_lkey[i]) s_lset[i] = (u8)osk_lset_id(&g_lst, s_lkey[i]);
        osk_gov_add_ex(&g_gov, s_r[i] >= 0.f, s_r[i], s_tris[i], s_plv[i] ? 0u : s_pl[i], s_at[i]);
    }
    osk_gov_resolve(&g_gov);
    for (u32 i = 0; i < list->count; i++)
        if (s_keep[i] == 2 && osk_gov_scale_ex(&g_gov, s_r[i] >= 0.f, s_r[i], s_tris[i], s_plv[i] ? 0u : s_pl[i], s_at[i]) <= 0.f)
            s_keep[i] = 0;
    osk_gov_end(&g_gov);
    /* budget: what the frame-cost governor took out of a frame (the game draws all of it) */
    if (g_gov.last.culled_draws) osk_fid_note("budget", "governor.culled_draws");
    if (g_gov.last.pl_shed) osk_fid_note("budget", "governor.pointlight_shed");
    out->gov = g_gov.last;
    if (lsets) osk_lcap_end(&g_lcap, osk_lcap_max(g_view->light_set_cap, g_gov.on ? g_gov.pl_px : 0.0f, g_gov.cfg.pl_max_px));
    if (!g_plr.init) {
        const char *e = getenv("OSK_PL_REPORT_FROM"); /* first frame of the report */
        g_plr.init = 1;
        g_plr.from = e ? (u32)atoi(e) : 0;
        atexit(pl_report);
    }
    if (++g_plr.frame == g_plr.from) {
        const u32 from = g_plr.from;
        memset(&g_plr, 0, sizeof g_plr);
        g_plr.init = 1;
        g_plr.frame = g_plr.from = from;
    }
    u32 lit_now = 0, copies = 0;
    static int s_area = -1;
    if (s_area < 0) s_area = getenv("OSK_PL_AREA") != NULL;
    g_fr_prev = g_fr;
    if (g_view) osk_frustum_from_matrix(&g_fr, g_view->view_proj);
    u8 set_seen[OSK_LSET_MAX + 1][16];
    memset(set_seen, 0, sizeof set_seen);
    int producer = mock_producer_sort();
    const u32 inst_max = producer ? 0u : mock_inst_max();
    u32 nrec = 0;
    for (u32 i = 0; i < list->count; i++) {
        const OskDrawItem *it = &list->items[i];
        s_inst[i] = 0;
        if (!s_keep[i]) continue;
        u64 key = it->sort_key;
        u32 pass = (u32)(key >> OSK_SORT_PASS_SHIFT);
        if (!producer && pass < OSK_PASS_SKY && it->mesh < MS_MAX) {
            const MsObj *o = &g_obj[it->mesh];
            if (o->kind == 2 && it->submesh < 4) {
                const OskGpuTexture *t = o->terr[it->submesh];
                u32 l34 = (t[3] & 0x1FFFu) * 0x9E37u ^ (t[4] & 0x1FFFu);
                key = ((u64)pass << 60) | ((u64)prog_id(1000) << 53) | ((u64)(t[0] & 0x1FFFu) << 40) |
                      ((u64)(t[1] & 0x1FFFu) << 27) | ((u64)(t[2] & 0x1FFFu) << 14) | ((l34 ^ (l34 >> 14)) & 0x3FFFu);
            } else if (o->kind == 1) {
                const OskMeshHeader *h = (const OskMeshHeader *)o->payload;
                if (it->submesh < h->submesh_count) {
                    const OskSubmesh *sm = (const OskSubmesh *)(o->payload + h->submesh_offset) + it->submesh;
                    const OskMaterial *mt = sm->material < h->material_count
                                                ? (const OskMaterial *)(o->payload + h->material_offset) + sm->material
                                                : NULL;
                    u32 flags = mt ? mt->flags : 0, sc = mt ? mt->shader_class : 0;
                    s64 prog = (s64)(sc | (h->vertex_format << 8) | (!!(flags & OSK_MAT_ALPHA_TEST) << 16) |
                                     (!!(flags & OSK_MAT_ALPHA_BLEND) << 17) |
                                     (mt ? ((u32)mt->blend_src << 18 | (u32)mt->blend_dst << 22) : 0));
                    u32 diffuse = o->tex && mt ? o->tex[sm->material].diffuse : 0;
                    u64 mh = fnv64(h->pos_scale, sizeof h->pos_scale, fnv64(h->pos_bias, sizeof h->pos_bias, 1469598103934665603ull));
                    if (mt) mh = fnv64(mt, sizeof *mt, mh);
                    if (it->lod && it->lod_cut && sc == OSK_SHADER_LOD) prog |= (s64)1 << 32; /* T-LODHOLE cut twin */
                    key = ((u64)pass << 60) | ((u64)prog_id(prog) << 53) | ((u64)(diffuse & 0x1FFFu) << 40) |
                          ((mh & 0x3FFFu) << 24) | (key & 0xFFFFFFu);
                    if (s_lset[i] && o->kind != 2) key = (key & ~(u64)0xFFFFFFu) | ((u64)(s_lset[i] < 127u ? s_lset[i] : 127u) << 17) | ((key & 0xFFFFFFu) >> 7); /* T-LIGHTSETS */
                    if (inst_max && (pass == OSK_PASS_OPAQUE || pass == OSK_PASS_ALPHA_TEST) && !it->bones && !it->lod_cell_mask && !it->tint[3] &&
                        s_keep[i] == 2 && s_tris[i] && s_tris[i] <= inst_max && it->submesh < 256u &&
                        mock_inst_program(h, mt) && !s_pl[i]) { /* T-M2 */
                        key = (key & ~(u64)0xFFFFFFu) | ((u64)(it->mesh & 0x1FFFu) << 11) | ((u64)it->submesh << 3) |
                              (u64)(s_lv[i] & 7u);
                        s_inst[i] = 1;
                    }
                }
            }
        }
        rec[nrec].key = key;
        rec[nrec].idx = i;
        nrec++;
    }
    qsort(rec, nrec, sizeof *rec, cmp_rec);
    /* gfx_submit.c terrain_greedy: each next terrain quadrant = the candidate among the next `window` (16; env
     * OSK_MOCK_TERRAIN_GREEDY overrides, 0 = whole run, -1 = off) that changes the fewest of the 5 units. */
    const char *greedy = getenv("OSK_MOCK_TERRAIN_GREEDY");
    int gwin = greedy && *greedy ? atoi(greedy) : 16;
    if (gwin >= 0 && !producer) {
        u32 win = (u32)gwin;
        u32 a = 0;
        while (a < nrec && (u32)(rec[a].key >> OSK_SORT_PASS_SHIFT) != OSK_PASS_TERRAIN) a++;
        u32 b = a;
        while (b < nrec && (u32)(rec[b].key >> OSK_SORT_PASS_SHIFT) == OSK_PASS_TERRAIN) b++;
        u32 cur[5] = {~0u, ~0u, ~0u, ~0u, ~0u};
        for (u32 i = a; i < b; i++) {
            u32 best = i, best_c = 99, lim = win && i + win < b ? i + win : b;
            for (u32 j = i; j < lim; j++) {
                const OskDrawItem *it = &list->items[rec[j].idx];
                const OskGpuTexture *t = g_obj[it->mesh].terr[it->submesh];
                u32 c = 0;
                for (int u = 0; u < 5; u++) c += t[u] != cur[u];
                if (c < best_c) { best_c = c; best = j; }
            }
            if (best != i) {
                SortRec pick = rec[best];
                memmove(&rec[i + 1], &rec[i], (best - i) * sizeof *rec);
                rec[i] = pick;
            }
            const OskDrawItem *it = &list->items[rec[i].idx];
            memcpy(cur, g_obj[it->mesh].terr[it->submesh], sizeof cur);
        }
    }
    if (g_tneon.actor_pl_cull || g_tneon.cpu_skin || g_tneon.fast_frag || g_tneon.pl1_spec ||
        g_tneon.foliage_nosoft || g_tneon.inst_merge || g_tneon.spec_dist > 0.f)
        g_tneon.frames++;
    if (!g_ds.init) {
        g_ds.init = 1;
        const char *e = getenv("OSK_MOCK_DRAW_STATS");
        g_ds.on = e && *e == '1';
        if (g_ds.on) atexit(ds_report);
    }
    u32 n_dr = 0;
    if (g_ds.on && nrec > g_dr_cap) {
        free(g_dr);
        g_dr_cap = nrec * 2;
        g_dr = (MsDrawRec *)malloc(sizeof *g_dr * g_dr_cap);
        if (!g_dr) g_dr_cap = 0;
    }
    if (list->count > s_drawn_cap) {
        free(s_drawn);
        s_drawn_cap = list->count * 2;
        s_drawn = (u8 *)malloc(s_drawn_cap);
        if (!s_drawn) s_drawn_cap = 0;
    }
    if (s_drawn) memset(s_drawn, 0, list->count < s_drawn_cap ? list->count : s_drawn_cap);
    s64 cur_prog = -1, cur_state = -1;
    u32 cur_tex[5] = {~0u, ~0u, ~0u, ~0u, ~0u};
    u64 run_key = 0; /* T-M2 instancing run (gfx_submit.c inst_run) */
    u32 run_mesh = 0, run_sub = 0, run_lv = 0, run_len = 0;
    /* T-NEON2 (Plan #6): same-ref identical-state submesh merge tracking */
    const f32 *mrg_world = NULL;
    u32 mrg_mesh = 0, mrg_tex0 = ~0u, mrg_tex1 = ~0u, mrg_ic = 0, mrg_len = 0, mrg_cskin = 0;
    s64 mrg_prog = -1, mrg_state = -1;
    u64 mrg_mat = ~0ull;
    u8 mrg_pl = 0, mrg_lset = 0;
    u64 cur_mat = ~0ull;
    /* T-D1: OSK_MOCK_DRAW_DUMP=<file.csv> writes the replayed draw list in submit order (every 30th frame, overwritten:
     * the file holds the last one, or one file per dump with %u in the path) for offline draw-count analysis (scripts/draw_dump_report.py). */
    static const char *dump_path;
    static int dump_init;
    static u32 dump_frame;
    if (!dump_init) { dump_init = 1; dump_path = getenv("OSK_MOCK_DRAW_DUMP"); }
    FILE *dump = NULL;
    if (dump_path && *dump_path && (dump_frame++ % 30u) == 29u) {
        char pth[512]; /* a "%u" in the path keeps every dump (frame number), else the file holds the last one */
        if (strstr(dump_path, "%u")) snprintf(pth, sizeof pth, dump_path, (unsigned)dump_frame);
        else snprintf(pth, sizeof pth, "%s", dump_path);
        dump = fopen(pth, "w");
        if (dump) fprintf(dump, "k,mesh,submesh,pass,kind,lod_block,mesh_lod,tris,full_tris,prog,state,tex0,tex1,mat,x,y,z,dist,radius,vertex_count,mat_flags,diffuse_key,tint,skinned,shader,mesh_fp\n");
    }
    for (u32 k = 0; k < nrec; k++) {
        const OskDrawItem *it = &list->items[rec[k].idx];
        if (it->mesh >= MS_MAX) continue;
        const MsObj *o = &g_obj[it->mesh];
        u32 tex[5] = {0, ~0u, ~0u, ~0u, ~0u};
        s64 prog, state = 0;
        u32 tris, range_count = 0, range_skipped = 0;
        u64 mat = ~0ull;
        u32 lv = 0;
        if (o->kind == 2) {
            const OskTerrainHeader *th = (const OskTerrainHeader *)o->payload;
            if (it->submesh > 3) continue;
            prog = s_plv[rec[k].idx] ? 1001 : 1000;
            g_plr.terr += s_plv[rec[k].idx];
            if (s_lset[rec[k].idx]) {
                u8 *seen = &set_seen[s_lset[rec[k].idx]][0];
                copies += !*seen;
                *seen = 1;
            }
            for (int l = 0; l < 5; l++) tex[l] = o->terr[it->submesh][l];
            tris = th->index_count / 3;
            /* producer model: 4 private blocks per terrain; E4: one shared block per z step */
            if (producer) mat = ((u64)it->mesh << 16) | it->submesh;
            else { u32 zs; memcpy(&zs, &th->pos_scale[2], 4); mat = (1ull << 63) | zs; }
        } else if (o->kind == 1) {
            const OskMeshHeader *h = (const OskMeshHeader *)o->payload;
            if (it->submesh >= h->submesh_count) continue;
            const OskSubmesh *sm = (const OskSubmesh *)(o->payload + h->submesh_offset) + it->submesh;
            const OskMaterial *mt = sm->material < h->material_count
                                        ? (const OskMaterial *)(o->payload + h->material_offset) + sm->material
                                        : NULL;
            u32 flags = mt ? mt->flags : 0, sc = mt ? mt->shader_class : 0;
            prog = (s64)(sc | (h->vertex_format << 8) | (!!(flags & OSK_MAT_ALPHA_TEST) << 16) |
                         (!!(flags & OSK_MAT_ALPHA_BLEND) << 17) | (mt ? ((u32)mt->blend_src << 18 | (u32)mt->blend_dst << 22) : 0));
            state = (flags & (OSK_MAT_TWO_SIDED | OSK_MAT_NO_ZWRITE | OSK_MAT_DECAL)) | (!!(flags & OSK_MAT_ALPHA_BLEND) << 20);
            const OskMaterialTextures *t = o->tex && mt ? &o->tex[sm->material] : NULL;
            tex[0] = t ? t->diffuse : 0;
            if ((flags & OSK_MAT_NORMAL_MAP) || sc == OSK_SHADER_LIT_NM) tex[1] = t ? t->normal : 0;
            tris = sm->index_count / 3;
            const OskMeshLodTable *lt = osk_meshlod_table(h, 0xFFFFFFF0u);
            lv = s_lv[rec[k].idx]; /* pass A (T-D1: LOD blocks too, meshes_lodblk.osk; T-SPIKE: governor LOD multiplier) */
            if (lv) {
                const OskMeshLodRange *rg = &osk_meshlod_ranges(lt)[(lv - 1) * h->submesh_count + it->submesh];
                out->mesh_lod_tris_saved += tris - rg->index_count / 3;
                if (!rg->index_count) continue;
                out->mesh_lod_draws[lv - 1]++;
                tris = rg->index_count / 3;
            }
            if (it->lod && it->lod_cell_mask) {
                const OskMeshCellRange *ct = osk_mesh_cell_table(h, 0xFFFFFFF0u);
                if (ct) {
                    OskMeshLodRange runs[16];
                    range_count = osk_mesh_cell_runs(&ct[lv * h->submesh_count + it->submesh], it->lod_cell_mask, runs, &range_skipped);
                    tris -= range_skipped;
                    out->lod_range_draws += range_count;
                    out->lod_range_tris_skipped += range_skipped;
                    if (!range_count) continue;
                }
            }
            if (producer) {
                mat = ((u64)it->mesh << 16) | it->submesh;
            } else { /* content-shared block: same material + dequantisation -> same block */
                mat = fnv64(h->pos_scale, sizeof h->pos_scale, fnv64(h->pos_bias, sizeof h->pos_bias, 1469598103934665603ull));
                if (mt) mat = fnv64(mt, sizeof *mt, mat);
                mat &= ~(3ull << 62);
            }
            if (mt && (h->flags & OSK_MESH_F_MATANIM)) { /* T-FXANIM: this frame's animated copy */
                u64 am = mock_matanim(h, it->mesh, it->submesh, mt, sm->material, out);
                if (am) mat = am;
            }
            if (g_view && mt) { /* point-light report */
                const u32 li = rec[k].idx;
                if (s_pl[li]) {
                    lit_now++;
                    if (mock_pl_per_pixel(h, mt) && !s_plv[li]) {
                        g_plr.ppx++;
                        if (s_area) g_plr.area += mock_draw_cover(it, h);
                    }
                    if (it->bones) g_plr.lit_actor++;
                    else g_plr.lit_static++;
                    if (s_lset[li]) {
                        u8 *seen = &set_seen[s_lset[li]][it->sun_shade >> 4];
                        copies += !*seen;
                        *seen = 1;
                    }
                }
                if (mock_pl_program(h, mt)) { g_pl_plv = s_plv[li]; mock_pl_draw(it, h, s_pl[li], s_lkey[li]); }
            }
            /* T-NEON / T-NEON2 host simulation: exercise NEON skinning & count toggle hits */
            if (g_tneon.actor_pl_cull || g_tneon.cpu_skin || g_tneon.fast_frag || g_tneon.pl1_spec ||
                g_tneon.foliage_nosoft || g_tneon.spec_dist > 0.f) {
                int is_skin = h->vertex_format == OSK_VF_SKINNED;
                int at = (flags & OSK_MAT_ALPHA_TEST) != 0;
                int nm = (h->vertex_format == OSK_VF_STATIC_NM || is_skin) && (flags & OSK_MAT_NORMAL_MAP) && !at &&
                         !(flags & OSK_MAT_MODEL_SPACE_NORMALS);
                if (g_tneon.fast_frag && (nm || (is_skin && (flags & OSK_MAT_NORMAL_MAP) && !at)))
                    g_tneon.fast_frag_draws++;
                u8 plm = s_pl[rec[k].idx];
                if (plm) {
                    g_tneon.pl_draws++;
                    if (g_tneon.pl1_spec && !(plm & (plm - 1u))) g_tneon.pl1_draws++;
                }
                if (g_tneon.spec_dist > 0.f && !is_skin && !plm && nm && (flags & OSK_MAT_SPECULAR) && g_view) {
                    g_tneon.spec_draws++;
                    const f32 *W = it->world;
                    f32 cx = h->sphere[0], cy = h->sphere[1], cz = h->sphere[2], rad = h->sphere[3];
                    if (W) {
                        f32 sx = W[0] * cx + W[1] * cy + W[2] * cz + W[3];
                        f32 sy = W[4] * cx + W[5] * cy + W[6] * cz + W[7];
                        f32 sz = W[8] * cx + W[9] * cy + W[10] * cz + W[11];
                        cx = sx; cy = sy; cz = sz;
                        f32 s2 = W[0] * W[0] + W[4] * W[4] + W[8] * W[8];
                        if (s2 > 0.f) rad *= sqrtf(s2);
                    }
                    f32 dx = cx - g_view->cam_pos[0], dy = cy - g_view->cam_pos[1], dz = cz - g_view->cam_pos[2];
                    f32 lim = g_tneon.spec_dist + (rad > 0.f ? rad : 0.f);
                    if (dx * dx + dy * dy + dz * dz > lim * lim) g_tneon.spec_dropped++;
                }
                int is_fol = !is_skin && !plm && (sc == OSK_SHADER_FOLIAGE || (!nm && (flags & OSK_MAT_TREE_ANIM)));
                if (is_fol) {
                    g_tneon.foliage_draws++;
                    if (g_tneon.foliage_nosoft && (!(flags & OSK_MAT_SOFT_LIGHT) || !mt || !mt->param_h[0]))
                        g_tneon.foliage_nosoft_draws++;
                }
                if (is_skin) {
                    g_tneon.skinned_draws++;
                    int pl = plm != 0;
                    if (g_tneon.actor_pl_cull && g_view && g_view->point_light_count && !pl) g_tneon.pl_culled++;
                    int is_msn = (flags & OSK_MAT_MODEL_SPACE_NORMALS) != 0;
                    int eligible = g_tneon.cpu_skin && !pl && !is_msn && sm->vertex_count > 0 &&
                                   sc != OSK_SHADER_SKIN && sc != OSK_SHADER_FACEGEN && sc != OSK_SHADER_EYE;
                    f32 ht[3] = {1.f, 1.f, 1.f};
                    int use_ht = 0;
                    if (eligible && mt && osk_actorshade_hair_tinted(mt)) {
                        if (it->actor_tint[3]) {
                            f32 ut[4];
                            osk_actorshade_tint_uniform(ut, it->actor_tint);
                            ht[0] = ut[0]; ht[1] = ut[1]; ht[2] = ut[2];
                        } else {
                            osk_material_tint(mt, ht);
                        }
                        if (ht[0] > 1.f || ht[1] > 1.f || ht[2] > 1.f) eligible = 0;
                        else use_ht = 1;
                    }
                    if (eligible) {
                        if (sm->vertex_count > g_tneon.scratch_cap) {
                            free(g_tneon.scratch);
                            g_tneon.scratch = (OskVertStaticNm *)malloc(sm->vertex_count * sizeof(OskVertStaticNm));
                            g_tneon.scratch_cap = g_tneon.scratch ? sm->vertex_count : 0;
                        }
                        if (g_tneon.scratch) {
                            const OskSkinSubmesh *skin_sub = NULL;
                            if ((h->flags & OSK_MESH_F_SKINNED) && h->reserved[0]) {
                                const OskSkinHeader *sk = (const OskSkinHeader *)(o->payload + h->reserved[0]);
                                if (sk->magic == OSK_SKIN_MAGIC && sk->submesh_count == h->submesh_count)
                                    skin_sub = (const OskSkinSubmesh *)(o->payload + sk->palette_offset);
                            }
                            u32 bc = skin_sub ? skin_sub[it->submesh].palette_count : 1u;
                            const OskVertSkinned *sv = (const OskVertSkinned *)(o->payload + h->vertex_offset) + sm->vertex_first;
                            struct timespec ts0, ts1;
                            clock_gettime(CLOCK_MONOTONIC, &ts0);
                            OskCpuSkinPalette pal;
                            f32 out_sc[3];
                            osk_cpuskin_prep_palette(&pal, it->bones, bc, h->pos_scale, h->pos_bias, out_sc);
                            osk_cpuskin_submesh(sv, g_tneon.scratch, sm->vertex_count, &pal, nm, use_ht ? ht : NULL);
                            clock_gettime(CLOCK_MONOTONIC, &ts1);
                            s64 ns = (s64)(ts1.tv_sec - ts0.tv_sec) * 1000000000ll + (s64)(ts1.tv_nsec - ts0.tv_nsec);
                            g_tneon.cskin_draws++;
                            g_tneon.cskin_verts += sm->vertex_count;
                            if (ns > 0) g_tneon.cskin_ns += (u64)ns;
                        }
                    }
                }
            }
        } else {
            continue;
        }
        int merged = 0; /* T-M2: drawn by the open instanced draw (or T-NEON2 same-ref merge) */
        if (s_inst[rec[k].idx]) {
            mrg_world = NULL;
            mrg_len = 0;
            if (run_len && run_len < 64u && rec[k].key == run_key && it->mesh == run_mesh && it->submesh == run_sub &&
                lv == run_lv) {
                merged = 1;
                if (++run_len == 2) { out->inst_draws++; out->inst_items += 2; g_ds.inst_on_tris += 2u * tris; }
                else { out->inst_items++; g_ds.inst_on_tris += tris; }
            } else {
                run_key = rec[k].key;
                run_mesh = it->mesh;
                run_sub = it->submesh;
                run_lv = lv;
                run_len = 1;
            }
        } else {
            run_len = 0;
            if (g_tneon.inst_merge && o->kind == 1 && it->world && !it->lod_cell_mask) {
                const OskMeshHeader *hm = (const OskMeshHeader *)o->payload;
                int is_skin_m = hm->vertex_format == OSK_VF_SKINNED;
                const OskSubmesh *smm = (const OskSubmesh *)(o->payload + hm->submesh_offset) + it->submesh;
                const OskMaterial *mtm = smm->material < hm->material_count
                                             ? (const OskMaterial *)(o->payload + hm->material_offset) + smm->material
                                             : NULL;
                int anim_m = mtm && (hm->flags & OSK_MESH_F_MATANIM) != 0;
                int cskin_m = is_skin_m && g_tneon.cpu_skin && !s_pl[rec[k].idx] && mtm &&
                              !(mtm->flags & OSK_MAT_MODEL_SPACE_NORMALS) && mtm->shader_class != OSK_SHADER_SKIN &&
                              mtm->shader_class != OSK_SHADER_FACEGEN && mtm->shader_class != OSK_SHADER_EYE;
                if ((!is_skin_m || cskin_m) && !anim_m) {
                    u32 ic_k = tris * 3u;
                    if (mrg_len && mrg_len < 16u && mrg_world == it->world && mrg_mesh == it->mesh &&
                        mrg_prog == prog && mrg_state == state && mrg_tex0 == tex[0] && mrg_tex1 == tex[1] &&
                        mrg_mat == mat && mrg_pl == s_pl[rec[k].idx] && mrg_lset == s_lset[rec[k].idx] && mrg_cskin == (u32)cskin_m &&
                        mrg_ic + ic_k <= 16384u) {
                        merged = 1;
                        mrg_len++;
                        mrg_ic += ic_k;
                        g_tneon.merged_saved++;
                    } else {
                        mrg_world = it->world;
                        mrg_mesh = it->mesh;
                        mrg_prog = prog;
                        mrg_state = state;
                        mrg_tex0 = tex[0];
                        mrg_tex1 = tex[1];
                        mrg_mat = mat;
                        mrg_pl = s_pl[rec[k].idx];
                        mrg_lset = s_lset[rec[k].idx];
                        mrg_cskin = (u32)cskin_m;
                        mrg_ic = ic_k;
                        mrg_len = 1;
                    }
                } else {
                    mrg_world = NULL;
                    mrg_len = 0;
                }
            } else {
                mrg_world = NULL;
                mrg_len = 0;
            }
        }
        if (prog != cur_prog) { out->program_changes++; cur_prog = prog; cur_mat = ~0ull; }
        if (mat != ~0ull && mat != cur_mat) { out->material_binds++; cur_mat = mat; }
        if (state != cur_state) { out->state_changes++; cur_state = state; }
        for (int u = 0; u < 5; u++)
            if (tex[u] != ~0u && tex[u] != cur_tex[u]) {
                out->texture_binds++;
                out->terrain_binds += o->kind == 2;
                cur_tex[u] = tex[u];
            }
        if (dump) {
            const f32 *W = it->world;
            f32 wx = W ? W[3] : 0.f, wy = W ? W[7] : 0.f, wz = W ? W[11] : 0.f, rad = 0.f, full = (f32)tris;
            u32 vc = 0, mflags = 0, shc = 0;
            u64 dkey = 0, fp = 0;
            if (o->kind == 1) {
                const OskMeshHeader *h = (const OskMeshHeader *)o->payload;
                const OskSubmesh *sm = (const OskSubmesh *)(o->payload + h->submesh_offset) + it->submesh;
                if (sm->material < h->material_count) {
                    const OskMaterial *dm = (const OskMaterial *)(o->payload + h->material_offset) + sm->material;
                    mflags = dm->flags;
                    dkey = dm->diffuse_key;
                    shc = dm->shader_class;
                }
                if (h->vertex_format == OSK_VF_SKINNED) fp = osk_actorlod_fingerprint(h, 0xFFFFFFF0u); /* T-ACTORLOD */
                f32 sc = W ? sqrtf(W[0] * W[0] + W[4] * W[4] + W[8] * W[8]) : 1.f;
                if (W) { /* sphere centre in world space */
                    wx += W[0] * h->sphere[0] + W[1] * h->sphere[1] + W[2] * h->sphere[2];
                    wy += W[4] * h->sphere[0] + W[5] * h->sphere[1] + W[6] * h->sphere[2];
                    wz += W[8] * h->sphere[0] + W[9] * h->sphere[1] + W[10] * h->sphere[2];
                }
                rad = h->sphere[3] * sc;
                full = (f32)(sm->index_count / 3);
                vc = h->vertex_count;
            }
            f32 dist = 0.f;
            if (g_view) {
                f32 dx = wx - g_view->cam_pos[0], dy = wy - g_view->cam_pos[1], dz = wz - g_view->cam_pos[2];
                dist = sqrtf(dx * dx + dy * dy + dz * dz);
            }
            fprintf(dump, "%u,%u,%u,%u,%u,%u,%u,%u,%.0f,%lld,%lld,%u,%u,%llx,%.0f,%.0f,%.0f,%.0f,%.1f,%u,%x,%llx,%02x%02x%02x%02x,%d,%u,%016llx\n", k, it->mesh,
                    it->submesh, (u32)(rec[k].key >> OSK_SORT_PASS_SHIFT), o->kind, it->lod, lv, tris, (double)full,
                    (long long)prog, (long long)state, tex[0], tex[1], (unsigned long long)mat, (double)wx, (double)wy,
                    (double)wz, (double)dist, (double)rad, vc, mflags, (unsigned long long)dkey, it->tint[0], it->tint[1],
                    it->tint[2], it->tint[3], fp != 0, shc, (unsigned long long)fp);
        }
        if (g_ds.on && n_dr < g_dr_cap) {
            MsDrawRec *d = &g_dr[n_dr++];
            d->pidx = rec[k].idx;
            d->world = it->world;
            d->mesh = it->mesh;
            d->submesh = it->submesh;
            d->lv = lv;
            d->tris = tris;
            d->prog = prog;
            d->state = state;
            d->tex0 = tex[0];
            d->tex1 = tex[1];
            d->mat = mat;
        }
        if (!it->bones && rec[k].idx < s_drawn_cap) s_drawn[rec[k].idx] = 1; /* T-V3b block-run estimate */
        vcs_draw(it->mesh, o->kind, o->payload, it, lv);
        if (o->kind == 1) offview_draw(o->payload, it, lv);
        if (o->kind == 1 && !it->bones && it->pass == OSK_PASS_TRANSLUCENT && g_view) offview_fx(g_view, o->payload, it);
        if (o->kind == 1 && !it->bones) {
            u32 skipped = 0;
            const u32 nr = mock_runs(o, it, lv, tris, &skipped);
            tris -= skipped;
            out->run_tris_skipped += skipped;
            out->run_draws += nr > 1 ? nr - 1 : 0;
            if (nr != 1) range_count = nr;
            if (!nr) continue;
        }
        if (o->kind == 2) out->terrain_draws++;
        else if (it->lod) {
            out->lod_draws += range_count ? range_count : 1;
            out->lod_tris += tris;
            if (it->lod_cut) { out->lod_cut_draws++; out->lod_cut_tris += tris; } /* T-LODHOLE */
        }
        else { out->ref_draws++; out->ref_tris += tris; }
        out->draws += range_count ? range_count : !merged;
        out->triangles += tris;
    }
    if (dump) fclose(dump);
    osk_lbox_run(&g_lbox);
    out->pl_draws = lit_now;
    g_plr.frames++;
    g_plr.lit += lit_now;
    if (lit_now > g_plr.lit_max) g_plr.lit_max = lit_now;
    g_plr.shed += pl_shed;
    g_plr.lights += lsets ? g_ls.n : g_view ? g_view->point_light_count : 0;
    if (lsets) {
        g_plr.px += g_ls.px;
        g_plr.sets += g_lst.n;
        g_plr.blocks += copies;
        if (copies > g_plr.blocks_max) g_plr.blocks_max = copies;
        if (g_lst.n > g_plr.sets_max) g_plr.sets_max = g_lst.n;
    }
    if (g_ds.on) {
        ds_frame(n_dr);
        g_ds.inst_on_draws += out->inst_draws;
        g_ds.inst_on_items += out->inst_items;
    }
    { /* T-V3b: blocks the Vita block cache builds = runs of drawn items with the same (world, mesh) in producer order */
        const void *lw = NULL;
        u32 lm = 0, runs = 0;
        for (u32 i = 0; i < list->count && i < s_drawn_cap; i++) {
            if (!s_drawn[i]) continue;
            const OskDrawItem *it = &list->items[i];
            if (!runs || it->world != lw || it->mesh != lm) runs++;
            lw = it->world;
            lm = it->mesh;
        }
        out->blk_builds = runs;
    }
}

/* T-O1 occlusion oracle helpers */
const void *mock_submit_payload(u32 h, u32 *kind) {
    if (h >= MS_MAX || !g_obj[h].kind) { if (kind) *kind = 0; return NULL; }
    if (kind) *kind = g_obj[h].kind;
    return g_obj[h].payload;
}

const OskMaterialTextures *mock_submit_textures(u32 h) { return h < MS_MAX && g_obj[h].kind == 1 ? g_obj[h].tex : NULL; }

u32 mock_submit_item_tris(const OskDrawItem *it) {
    if (it->mesh >= MS_MAX) return 0;
    const MsObj *o = &g_obj[it->mesh];
    if (o->kind == 2) return ((const OskTerrainHeader *)o->payload)->index_count / 3;
    if (o->kind != 1) return 0;
    const OskMeshHeader *h = (const OskMeshHeader *)o->payload;
    if (it->submesh >= h->submesh_count) return 0;
    const OskSubmesh *sm = (const OskSubmesh *)(o->payload + h->submesh_offset) + it->submesh;
    const OskMeshLodTable *lt = osk_meshlod_table(h, 0xFFFFFFF0u);
    u32 lv = mock_mesh_lod(it, h, lt); /* T-D1: LOD blocks too (meshes_lodblk.osk) */
    u32 tris = lv ? osk_meshlod_ranges(lt)[(lv - 1) * h->submesh_count + it->submesh].index_count / 3 : sm->index_count / 3;
    const OskMeshCellRange *ct = (it->lod && it->lod_cell_mask) ? osk_mesh_cell_table(h, 0xFFFFFFF0u) : NULL;
    if (ct) { OskMeshLodRange runs[16]; u32 skip;
        osk_mesh_cell_runs(&ct[lv * h->submesh_count + it->submesh], it->lod_cell_mask, runs, &skip);
        tris -= skip;
    }
    return tris;
}
