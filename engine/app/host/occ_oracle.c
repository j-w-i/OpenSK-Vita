/* T-O1 HOST occlusion oracle, see occ_oracle.h. HOST only (osk-sim). */
#include "occ_oracle.h"
#include "mock_submit.h"

#include "core/profile.h"
#include "world/occ_neon.h"
#include "world/occlusion.h"
#include "world/world.h"

#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <osk/mesh.h>
#include <osk/mesh_cells.h>
#include <osk/world.h>

#define RMAX (960 * 544)
static int g_w = 960, g_h = 544; /* the picture's size (occ_depth_frame draws smaller ones) */
#define RW g_w
#define RH g_h
#define CLIPG 4.0f

static f32 g_z[RMAX]; /* nearest 1/w */
static u32 g_id[RMAX]; /* debug (OSK_OCC_CREDIT): occluder id of the nearest surface */
static u32 g_cur_id;
#define CRED_MAX 4096
static struct { u32 id; const f32 *world; f32 tris; f32 ext[3]; } g_cred[CRED_MAX];
static u32 g_cred_n;
static f32 g_vp[16], g_near;
static int g_mark; /* debug: visible pixels of the counted group are set to "very near" */

typedef struct V4 { f32 x, y, w; } V4;

static void xform(const f32 *world, const f32 p[3], V4 *o) {
    f32 q[3];
    if (world) {
        q[0] = world[0] * p[0] + world[1] * p[1] + world[2] * p[2] + world[3];
        q[1] = world[4] * p[0] + world[5] * p[1] + world[6] * p[2] + world[7];
        q[2] = world[8] * p[0] + world[9] * p[1] + world[10] * p[2] + world[11];
    } else {
        q[0] = p[0], q[1] = p[1], q[2] = p[2];
    }
    const f32 *m = g_vp;
    o->x = m[0] * q[0] + m[1] * q[1] + m[2] * q[2] + m[3];
    o->y = m[4] * q[0] + m[5] * q[1] + m[6] * q[2] + m[7];
    o->w = m[12] * q[0] + m[13] * q[1] + m[14] * q[2] + m[15];
}

static u32 clipp(const V4 *in, u32 n, V4 *out, f32 a, f32 b, f32 c, f32 d) {
    u32 m = 0;
    for (u32 i = 0; i < n; i++) {
        const V4 *p = &in[i], *q = &in[(i + 1) % n];
        f32 dp = a * p->x + b * p->y + c * p->w + d, dq = a * q->x + b * q->y + c * q->w + d;
        if (dp >= 0.f) out[m++] = *p;
        if ((dp >= 0.f) != (dq >= 0.f)) {
            f32 t = dp / (dp - dq);
            out[m].x = p->x + (q->x - p->x) * t;
            out[m].y = p->y + (q->y - p->y) * t;
            out[m].w = p->w + (q->w - p->w) * t;
            m++;
        }
    }
    return m;
}

/* mode 0: depth write (max 1/w). mode 1: returns pixels with 1/w >= reference (visible; equality = itself). */
static u32 ztri(const V4 *a, const V4 *b, const V4 *c, int two_sided, int mode) {
    V4 p0[16], p1[16];
    p0[0] = *a, p0[1] = *b, p0[2] = *c;
    u32 n = 3;
    n = clipp(p0, n, p1, 0, 0, 1, -g_near); if (n < 3) return 0;
    n = clipp(p1, n, p0, -1, 0, CLIPG, 0); if (n < 3) return 0;
    n = clipp(p0, n, p1, 1, 0, CLIPG, 0); if (n < 3) return 0;
    n = clipp(p1, n, p0, 0, -1, CLIPG, 0); if (n < 3) return 0;
    n = clipp(p0, n, p1, 0, 1, CLIPG, 0); if (n < 3) return 0;
    f32 X[16], Y[16], I[16];
    for (u32 i = 0; i < n; i++) {
        f32 iw = 1.f / p1[i].w;
        X[i] = (p1[i].x * iw * 0.5f + 0.5f) * RW;
        Y[i] = (0.5f - p1[i].y * iw * 0.5f) * RH;
        I[i] = iw;
    }
    f32 ar = 0;
    for (u32 i = 0; i < n; i++) ar += X[i] * Y[(i + 1) % n] - X[(i + 1) % n] * Y[i];
    if (!two_sided && ar >= 0.f) return 0; /* front = CCW in NDC = negative area with y down */
    u32 vis = 0;
    for (u32 t = 1; t + 1 < n; t++) {
        f32 x0 = X[0], y0 = Y[0], i0 = I[0], x1 = X[t], y1 = Y[t], i1 = I[t], x2 = X[t + 1], y2 = Y[t + 1], i2 = I[t + 1];
        f32 area = (x1 - x0) * (y2 - y0) - (y1 - y0) * (x2 - x0);
        if (area == 0.f) continue;
        if (area < 0) { f32 s; s = x1; x1 = x2; x2 = s; s = y1; y1 = y2; y2 = s; s = i1; i1 = i2; i2 = s; area = -area; }
        int bx0 = (int)ceilf(fminf(x0, fminf(x1, x2)) - 0.5f), bx1 = (int)floorf(fmaxf(x0, fmaxf(x1, x2)) - 0.5f);
        int by0 = (int)ceilf(fminf(y0, fminf(y1, y2)) - 0.5f), by1 = (int)floorf(fmaxf(y0, fmaxf(y1, y2)) - 0.5f);
        if (bx0 < 0) bx0 = 0;
        if (by0 < 0) by0 = 0;
        if (bx1 > RW - 1) bx1 = RW - 1;
        if (by1 > RH - 1) by1 = RH - 1;
        for (int py = by0; py <= by1; py++)
            for (int px = bx0; px <= bx1; px++) {
                f32 cx = px + 0.5f, cy = py + 0.5f;
                f32 e0 = (x1 - x0) * (cy - y0) - (y1 - y0) * (cx - x0);
                f32 e1 = (x2 - x1) * (cy - y1) - (y2 - y1) * (cx - x1);
                f32 e2 = (x0 - x2) * (cy - y2) - (y0 - y2) * (cx - x2);
                if (e0 < 0 || e1 < 0 || e2 < 0) continue;
                f32 iw = (e1 * i0 + e2 * i1 + e0 * i2) / area;
                f32 *z = &g_z[py * RW + px];
                if (mode == 0) { if (iw > *z) *z = iw, g_id[py * RW + px] = g_cur_id; }
                else if (iw >= *z * (1.0f - 1e-6f)) { vis++; if (g_mark) *z = 1.0f; }
            }
    }
    return vis;
}

/* ---------------------------------------------------------------- payload access */
static int mat_occluder(const OskMaterial *mt, const OskSubmesh *sm) {
    if (!mt) return 0;
    u32 f = mt->flags;
    if (f & (OSK_MAT_ALPHA_TEST | OSK_MAT_ALPHA_BLEND | OSK_MAT_NO_ZWRITE | OSK_MAT_DECAL | OSK_MAT_EFFECT | OSK_MAT_SKY |
             OSK_MAT_WATER | OSK_MAT_REFRACTION | OSK_MAT_TREE_ANIM))
        return 0;
    if (mt->shader_class == OSK_SHADER_FOLIAGE || mt->shader_class == OSK_SHADER_EFFECT || mt->shader_class == OSK_SHADER_SKY ||
        mt->shader_class == OSK_SHADER_WATER)
        return 0;
    if (mt->diffuse_key && mt->diffuse_key == mt->normal_key) return 0; /* gfx material_skipped */
    if (sm && (sm->flags & (OSK_SUBMESH_ANIMATED | OSK_SUBMESH_BILLBOARD))) return 0;
    return 1;
}
static int mat_drawn(const OskMaterial *mt) { /* gfx material_skipped */
    if (!mt) return 1;
    if ((mt->flags & OSK_MAT_SKY) || mt->shader_class == OSK_SHADER_SKY || (mt->flags & OSK_MAT_REFRACTION)) return 0;
    if (!(mt->flags & OSK_MAT_EFFECT) && mt->diffuse_key && mt->diffuse_key == mt->normal_key) return 0;
    return 1;
}

static void mesh_pos(const OskMeshHeader *h, const u8 *pl, u32 v, f32 p[3]) {
    const s16 *q = (const s16 *)(pl + h->vertex_offset + v * h->vertex_stride);
    for (int k = 0; k < 3; k++) p[k] = q[k] * h->pos_scale[k] + h->pos_bias[k];
}

static int env_i(const char *n, int d) { const char *e = getenv(n); return e && *e ? atoi(e) : d; }

typedef struct PlKey { s32 n[3], d; u32 t; f32 area; } PlKey;
static int cmp_plkey(const void *a, const void *b) {
    const PlKey *x = (const PlKey *)a, *y = (const PlKey *)b;
    for (int k = 0; k < 3; k++) if (x->n[k] != y->n[k]) return x->n[k] < y->n[k] ? -1 : 1;
    if (x->d != y->d) return x->d < y->d ? -1 : 1;
    return x->t < y->t ? -1 : x->t > y->t;
}
static u8 *planar_keep(const OskMeshHeader *h, const u8 *pl, const OskSubmesh *sm, const u16 *ix, f32 min_area) {
    u32 nt = sm->index_count / 3;
    if (!nt) return NULL;
    PlKey *k = (PlKey *)malloc(nt * sizeof *k);
    u8 *keep = (u8 *)calloc(nt, 1);
    for (u32 t = 0; t < nt; t++) {
        f32 p[3][3];
        for (int j = 0; j < 3; j++) mesh_pos(h, pl, sm->vertex_first + ix[t * 3 + j], p[j]);
        f32 e1[3] = {p[1][0] - p[0][0], p[1][1] - p[0][1], p[1][2] - p[0][2]};
        f32 e2[3] = {p[2][0] - p[0][0], p[2][1] - p[0][1], p[2][2] - p[0][2]};
        f32 n[3] = {e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]};
        f32 l = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
        k[t].t = t, k[t].area = 0.5f * l;
        if (l <= 0.f) { k[t].n[0] = k[t].n[1] = k[t].n[2] = 0x7fffffff; k[t].d = 0; continue; }
        for (int j = 0; j < 3; j++) n[j] /= l, k[t].n[j] = (s32)lrintf(n[j] * 64.f);
        k[t].d = (s32)lrintf((n[0] * p[0][0] + n[1] * p[0][1] + n[2] * p[0][2]) / 4.f);
    }
    qsort(k, nt, sizeof *k, cmp_plkey);
    for (u32 a = 0; a < nt;) {
        u32 b = a;
        f32 sum = 0.f;
        while (b < nt && !memcmp(k[b].n, k[a].n, sizeof k[a].n) && k[b].d == k[a].d) sum += k[b++].area;
        if (sum >= min_area && k[a].n[0] != 0x7fffffff)
            for (u32 c = a; c < b; c++) keep[k[c].t] = 1;
        a = b;
    }
    free(k);
    return keep;
}

static u16 g_cells; /* the item's lod_cell_mask: a distant block's cells that are not drawn, the real ones are there */
/* rasterise one submesh (mode 0 depth, 1 count visible) */
static u32 draw_submesh(const u8 *pl, u32 sub, const f32 *world, int mode, int force_two_sided) {
    const OskMeshHeader *h = (const OskMeshHeader *)pl;
    if (sub >= h->submesh_count || h->vertex_format == OSK_VF_SKINNED) return 0;
    const OskSubmesh *sm = (const OskSubmesh *)(pl + h->submesh_offset) + sub;
    const OskMaterial *mt = sm->material < h->material_count ? (const OskMaterial *)(pl + h->material_offset) + sm->material : NULL;
    int two = force_two_sided || (mt && (mt->flags & OSK_MAT_TWO_SIDED));
    const u16 *ix = (const u16 *)(pl + h->index_offset) + sm->index_first;
    u32 vis = 0;
    /* debug (OSK_OCC_PLANAR_MIN=area): depth pass writes only triangles whose coplanar group in this submesh has at
     * least this object-space area (upper bound of a planar-polygon occluder scheme) */
    static f32 planar_min = -1.f;
    if (planar_min < 0.f) planar_min = (f32)env_i("OSK_OCC_PLANAR_MIN", 0);
    u8 *keep = NULL;
    if (mode == 0 && planar_min > 0.f) keep = planar_keep(h, pl, sm, ix, planar_min);
    OskMeshLodRange runs[16];
    u32 run_n = 1, skipped = 0;
    const OskMeshCellRange *ct = g_cells ? osk_mesh_cell_table(h, 0xFFFFFFF0u) : NULL;
    if (ct) run_n = osk_mesh_cell_runs(&ct[sub], g_cells, runs, &skipped);
    else runs[0].index_first = sm->index_first, runs[0].index_count = sm->index_count;
    for (u32 r = 0; r < run_n; r++)
    for (u32 t = runs[r].index_first - sm->index_first, end = t + runs[r].index_count; t + 2 < end; t += 3) {
        if (keep && !keep[t / 3]) continue;
        V4 v[3];
        for (int k = 0; k < 3; k++) {
            f32 p[3];
            mesh_pos(h, pl, sm->vertex_first + ix[t + k], p);
            xform(world, p, &v[k]);
        }
        vis += ztri(&v[0], &v[1], &v[2], two, mode);
    }
    free(keep);
    return vis;
}

static void draw_terrain(const OskTerrainHeader *th, int mode) {
    const u8 *pl = (const u8 *)th;
    const u16 *ix = (const u16 *)(pl + th->index_offset);
    for (u32 q = 0; q < 4; q++) {
        const s16 *vb = (const s16 *)(pl + th->quad[q].vertex_offset);
        for (u32 t = 0; t + 2 < th->index_count; t += 3) {
            V4 v[3];
            for (int k = 0; k < 3; k++) {
                const s16 *s = vb + ix[t + k] * 8;
                f32 p[3] = {s[0] * th->pos_scale[0] + th->pos_bias[0], s[1] * th->pos_scale[1] + th->pos_bias[1],
                            s[2] * th->pos_scale[2] + th->pos_bias[2]};
                xform(NULL, p, &v[k]);
            }
            ztri(&v[0], &v[1], &v[2], 0, mode);
        }
    }
}


static void dump_pgm(const char *path, const f32 *z, u32 w, u32 h) { /* debug: OSK_OCC_DUMP=dir */
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "P5 %u %u 255\n", w, h);
    for (u32 i = 0; i < w * h; i++) {
        f32 d = z[i] > 0.f ? 1.f / z[i] : 1e9f; /* view depth */
        int v = d >= 1e8f ? 0 : (int)(255.f - 230.f * fminf(1.f, logf(1.f + d / 64.f) / logf(1.f + 40000.f / 64.f)));
        fputc(v, f);
    }
    fclose(f);
}

/* ---------------------------------------------------------------- frame */
typedef struct Grp { const f32 *world; u32 mesh; u32 first, n; } Grp;
typedef struct ItemRef { const f32 *world; u32 mesh; u32 idx; } ItemRef;
static int cmp_itemref(const void *a, const void *b) {
    const ItemRef *x = (const ItemRef *)a, *y = (const ItemRef *)b;
    if (x->world != y->world) return x->world < y->world ? -1 : 1;
    if (x->mesh != y->mesh) return x->mesh < y->mesh ? -1 : 1;
    return x->idx < y->idx ? -1 : x->idx > y->idx;
}

static u32 group_visible(const OskDrawList *list, const ItemRef *ir, const Grp *g) {
    u32 vis = 0;
    for (u32 k = 0; k < g->n; k++) {
        const OskDrawItem *it = &list->items[ir[g->first + k].idx];
        u32 kind;
        const u8 *pl = (const u8 *)mock_submit_payload(it->mesh, &kind);
        if (kind != 1) continue;
        const OskMeshHeader *h = (const OskMeshHeader *)pl;
        const OskSubmesh *sm = (const OskSubmesh *)(pl + h->submesh_offset) + it->submesh;
        const OskMaterial *mt = sm->material < h->material_count ? (const OskMaterial *)(pl + h->material_offset) + sm->material : NULL;
        if (!mat_drawn(mt)) continue;
        g_cells = it->lod ? it->lod_cell_mask : 0;
        vis += draw_submesh(pl, it->submesh, it->world, 1, 0);
        g_cells = 0;
    }
    return vis;
}

static f32 g_credit_tris;
static int full_box_hidden(const f32 *world, const f32 mn[3], const f32 mx[3]) {
    f32 minx = 1e30f, maxx = -1e30f, miny = 1e30f, maxy = -1e30f, maxi = 0;
    for (int k = 0; k < 8; k++) {
        f32 p[3] = {(k & 1) ? mx[0] : mn[0], (k & 2) ? mx[1] : mn[1], (k & 4) ? mx[2] : mn[2]};
        V4 v;
        xform(world, p, &v);
        if (v.w < g_near) return 0;
        f32 iw = 1.f / v.w, x = (v.x * iw * 0.5f + 0.5f) * RW, y = (0.5f - v.y * iw * 0.5f) * RH;
        minx = fminf(minx, x), maxx = fmaxf(maxx, x), miny = fminf(miny, y), maxy = fmaxf(maxy, y), maxi = fmaxf(maxi, iw);
    }
    int x0 = (int)floorf(minx), x1 = (int)floorf(maxx), y0 = (int)floorf(miny), y1 = (int)floorf(maxy);
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > RW - 1) x1 = RW - 1;
    if (y1 > RH - 1) y1 = RH - 1;
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++)
            if (!(g_z[y * RW + x] > maxi)) return 0;
    if (g_credit_tris > 0.f) { /* debug: credit the hidden tris to the occluders by footprint share */
        f32 share = g_credit_tris / (f32)((x1 - x0 + 1) * (y1 - y0 + 1));
        for (int y = y0; y <= y1; y++)
            for (int x = x0; x <= x1; x++) {
                u32 id = g_id[y * RW + x];
                for (u32 k = 0; k < g_cred_n; k++)
                    if (g_cred[k].id == id) { g_cred[k].tris += share; break; }
            }
    }
    return 1;
}

void occ_oracle_frame(const OskDrawList *list, const OskFrameView *view, const f32 *const *culled_world,
                      const u32 *culled_mesh, u32 n_culled, OccOracleResult *acc) {
    memcpy(g_vp, view->view_proj, sizeof g_vp);
    g_near = view->z_near > 0.f ? view->z_near : 1.f;
    for (u32 i = 0; i < (u32)(RW * RH); i++) g_z[i] = 0.f;
    acc->frames++;
    /* 1. reference depth: opaque occluders */
    static u32 terr_seen[4096];
    u32 nterr = 0;
    const int src = env_i("OSK_OCC_REF_SRC", 0); /* debug: 0 all occluders, 1 terrain only, 2 meshes only */
    for (u32 i = 0; i < list->count; i++) {
        const OskDrawItem *it = &list->items[i];
        if (it->pass != OSK_PASS_OPAQUE && it->pass != OSK_PASS_TERRAIN) continue;
        u32 kind;
        const u8 *pl = (const u8 *)mock_submit_payload(it->mesh, &kind);
        if (kind == 2 && src != 2) {
            u32 seen = 0;
            for (u32 k = 0; k < nterr; k++) seen |= terr_seen[k] == it->mesh;
            if (seen || nterr >= 4096) continue;
            terr_seen[nterr++] = it->mesh;
            g_cur_id = 0x80000000u | it->mesh;
            draw_terrain((const OskTerrainHeader *)pl, 0); /* all 4 quadrants (off-screen ones add nothing) */
        } else if (kind == 1 && src != 1) {
            const OskMeshHeader *h = (const OskMeshHeader *)pl;
            if (it->submesh >= h->submesh_count || it->bones) continue;
            const OskSubmesh *sm = (const OskSubmesh *)(pl + h->submesh_offset) + it->submesh;
            const OskMaterial *mt = sm->material < h->material_count ? (const OskMaterial *)(pl + h->material_offset) + sm->material : NULL;
            if (!mat_occluder(mt, sm)) continue;
            g_cur_id = 0;
            if (env_i("OSK_OCC_CREDIT", 0)) { /* id per (world, mesh) */
                u32 k = 0;
                while (k < g_cred_n && !(g_cred[k].world == it->world && (g_cred[k].id & 0xFFFFF) == it->mesh)) k++;
                if (k == g_cred_n && g_cred_n < CRED_MAX) {
                    g_cred[k].id = (k << 20) | it->mesh, g_cred[k].world = it->world, g_cred[k].tris = 0;
                    for (int a = 0; a < 3; a++) g_cred[k].ext[a] = h->bounds_max[a] - h->bounds_min[a];
                    g_cred_n++;
                }
                if (k < g_cred_n) g_cur_id = g_cred[k].id;
            }
            g_cells = it->lod ? it->lod_cell_mask : 0;
            draw_submesh(pl, it->submesh, it->world, 0, 0);
            g_cells = 0;
        }
    }
    for (u32 i = 0; i < (u32)(RW * RH); i++) acc->occ_terrain_px += g_z[i] > 0.f;
    /* 2. static ref groups */
    static ItemRef *ir;
    static Grp *gr;
    static u32 cap;
    if (list->count > cap) {
        free(ir), free(gr);
        cap = list->count * 2;
        ir = (ItemRef *)malloc(sizeof *ir * cap);
        gr = (Grp *)malloc(sizeof *gr * cap);
    }
    u32 n = 0;
    for (u32 i = 0; i < list->count; i++) {
        const OskDrawItem *it = &list->items[i];
        if (it->bones || !it->world || it->pass > OSK_PASS_ALPHA_TEST || it->pass == OSK_PASS_TERRAIN) continue;
        u32 kind;
        const u8 *pl = (const u8 *)mock_submit_payload(it->mesh, &kind);
        if (kind != 1 || ((const OskMeshHeader *)pl)->vertex_format == OSK_VF_SKINNED) continue;
        ir[n].world = it->world, ir[n].mesh = it->mesh, ir[n].idx = i, n++;
    }
    /* translucent submeshes belong to their ref's group; translucent-only refs form their own group (the runtime
     * culls them too, so they are checked as well) */
    for (u32 i = 0; i < list->count; i++) {
        const OskDrawItem *it = &list->items[i];
        if (it->pass != OSK_PASS_TRANSLUCENT || !it->world || it->bones) continue;
        u32 kind;
        const u8 *pl = (const u8 *)mock_submit_payload(it->mesh, &kind);
        if (kind != 1 || ((const OskMeshHeader *)pl)->vertex_format == OSK_VF_SKINNED) continue;
        ir[n].world = it->world, ir[n].mesh = it->mesh, ir[n].idx = i, n++;
    }
    qsort(ir, n, sizeof *ir, cmp_itemref);
    u32 ng = 0;
    for (u32 i = 0; i < n;) {
        u32 j = i;
        while (j < n && ir[j].world == ir[i].world && ir[j].mesh == ir[i].mesh) j++;
        gr[ng].world = ir[i].world, gr[ng].mesh = ir[i].mesh, gr[ng].first = i, gr[ng].n = j - i;
        ng++;
        i = j;
    }
    /* 3. runtime culls reported by the world (measure mode) */
    static u8 *rt_hidden;
    static u32 rt_cap;
    if (ng > rt_cap) { free(rt_hidden); rt_cap = ng * 2; rt_hidden = (u8 *)malloc(rt_cap); }
    memset(rt_hidden, 0, ng);
    const char *dd0 = getenv("OSK_OCC_DUMP");
    if (dd0) {
        char pth[512];
        u32 bw, bh;
        const f32 *b = osk_world_occ_neon_active() ? osk_occ_neon_buffer(&bw, &bh) : osk_occ_buffer(&bw, &bh);
        snprintf(pth, sizeof pth, "%s/occ_rt_%u.pgm", dd0, acc->frames);
        dump_pgm(pth, b, bw, bh);
        snprintf(pth, sizeof pth, "%s/occ_ref_%u.pgm", dd0, acc->frames);
        dump_pgm(pth, g_z, RW, RH);
    }
    for (u32 c = 0; c < n_culled; c++) { /* world-reported culls (measure mode) */
        int found = 0;
        for (u32 g = 0; g < ng && !found; g++)
            if (gr[g].world == culled_world[c] && gr[g].mesh == culled_mesh[c]) rt_hidden[g] = 1, found = 1;
        if (!found) acc->rt_missing++;
    }
    { /* OSK_OCC_AT="x y": what is seen at that pixel, and whether the game leaves it out */
        static int at[2] = {-2, 0};
        const char *e = getenv("OSK_OCC_AT");
        if (at[0] == -2 && (!e || sscanf(e, "%d %d", &at[0], &at[1]) != 2)) at[0] = -1;
        if (at[0] >= 0 && at[0] < RW && at[1] >= 0 && at[1] < RH) {
            const f32 z = g_z[at[1] * RW + at[0]];
            printf("occ at: depth %.0f\n", z > 0.f ? (double)(1.f / z) : 0.);
            for (u32 g = 0; g < ng; g++) {
                f32 *px = &g_z[at[1] * RW + at[0]];
                static f32 keep[RMAX];
                memcpy(keep, g_z, sizeof keep);
                g_mark = 1;
                group_visible(list, ir, &gr[g]);
                g_mark = 0;
                const int hit = *px == 1.0f;
                memcpy(g_z, keep, sizeof keep);
                if (hit) printf("occ at: mesh %u at (%.0f %.0f %.0f) lod %u %s\n", gr[g].mesh, (double)gr[g].world[3], (double)gr[g].world[7],
                                (double)gr[g].world[11], list->items[ir[gr[g].first].idx].lod, rt_hidden[g] ? "LEFT OUT" : "drawn");
            }
        }
    }
    /* 4. evaluate */
    for (u32 g = 0; g < ng; g++) {
        u32 draws = 0, tris = 0;
        for (u32 k = 0; k < gr[g].n; k++) {
            draws++;
            tris += mock_submit_item_tris(&list->items[ir[gr[g].first + k].idx]);
        }
        acc->refs++, acc->ref_draws += draws, acc->ref_tris += tris;
        u32 vis = group_visible(list, ir, &gr[g]);
        if (env_i("OSK_OCC_LIST", 0) && vis > (u32)env_i("OSK_OCC_LIST", 0)) {
            u32 kind;
            const u8 *pl = (const u8 *)mock_submit_payload(gr[g].mesh, &kind);
            const OskMeshHeader *h = (const OskMeshHeader *)pl;
            printf("occ ref mesh %u vis %u px ext %.0f %.0f %.0f tris %u subs:", gr[g].mesh, vis,
                   (double)(h->bounds_max[0] - h->bounds_min[0]), (double)(h->bounds_max[1] - h->bounds_min[1]),
                   (double)(h->bounds_max[2] - h->bounds_min[2]), h->index_count / 3);
            for (u32 s2 = 0; s2 < h->submesh_count; s2++) {
                const OskSubmesh *sm = (const OskSubmesh *)(pl + h->submesh_offset) + s2;
                const OskMaterial *mt = (const OskMaterial *)(pl + h->material_offset) + sm->material;
                printf(" [%u tris fl %x sc %u sf %x]", sm->index_count / 3, mt->flags, mt->shader_class, sm->flags);
            }
            printf("\n");
        }
        if (!vis) acc->hidden_refs++, acc->hidden_draws += draws, acc->hidden_tris += tris;
        u32 kind;
        const OskMeshHeader *h = (const OskMeshHeader *)mock_submit_payload(gr[g].mesh, &kind);
        g_credit_tris = env_i("OSK_OCC_CREDIT", 0) ? (f32)tris : 0.f;
        int fbh = full_box_hidden(gr[g].world, h->bounds_min, h->bounds_max);
        g_credit_tris = 0.f;
        if (fbh) acc->box_refs++, acc->box_draws += draws, acc->box_tris += tris;
        if (rt_hidden[g]) {
            acc->rt_refs++, acc->rt_draws += draws, acc->rt_tris += tris;
            if (vis) {
                acc->rt_false++, acc->rt_false_px += vis;
                if (vis > acc->rt_false_px_max) acc->rt_false_px_max = vis;
                const char *dd = getenv("OSK_OCC_DUMP");
                if (dd && vis >= (u32)env_i("OSK_OCC_DUMP_MINPX", 60)) { /* debug images: ref visible px marked */
                    static int dumped;
                    if (dumped++ < 3) {
                        static f32 zc[RMAX];
                        memcpy(zc, g_z, sizeof zc);
                        /* mark: rasterise the group with mode 1 writing 1e9 where visible */
                        for (u32 k = 0; k < gr[g].n; k++) {
                            const OskDrawItem *it = &list->items[ir[gr[g].first + k].idx];
                            u32 kd;
                            const u8 *pl2 = (const u8 *)mock_submit_payload(it->mesh, &kd);
                            (void)pl2;
                        }
                        char pth[512];
                        snprintf(pth, sizeof pth, "%s/false_%d_ref.pgm", dd, dumped);
                        dump_pgm(pth, g_z, RW, RH);
                        u32 bw, bh;
                        const f32 *b = osk_occ_buffer(&bw, &bh);
                        snprintf(pth, sizeof pth, "%s/false_%d_rt.pgm", dd, dumped);
                        dump_pgm(pth, b, bw, bh);
                        const OskMeshHeader *hh = (const OskMeshHeader *)mock_submit_payload(gr[g].mesh, &kind);
                        printf("occ dump %d: mesh %u bounds %.0f %.0f %.0f .. %.0f %.0f %.0f\n", dumped, gr[g].mesh,
                               (double)hh->bounds_min[0], (double)hh->bounds_min[1], (double)hh->bounds_min[2],
                               (double)hh->bounds_max[0], (double)hh->bounds_max[1], (double)hh->bounds_max[2]);
                        g_mark = 1;
                        group_visible(list, ir, &gr[g]);
                        g_mark = 0;
                        snprintf(pth, sizeof pth, "%s/false_%d_vis.pgm", dd, dumped);
                        dump_pgm(pth, g_z, RW, RH);
                        memcpy(g_z, zc, sizeof zc);
                    }
                }
                if (env_i("OSK_OCC_VERBOSE", 0))
                    printf("occ FALSE CULL: mesh %u at (%.0f %.0f %.0f) %u visible px, camera %.0f %.0f %.0f\n", gr[g].mesh, (double)gr[g].world[3],
                           (double)gr[g].world[7], (double)gr[g].world[11], vis, (double)view->cam_pos[0], (double)view->cam_pos[1], (double)view->cam_pos[2]);
            }
        }
    }
}

static int cmp_cred(const void *a, const void *b) {
    f32 x = ((const f32 *)((const u8 *)a + offsetof(__typeof__(g_cred[0]), tris)))[0];
    f32 y = ((const f32 *)((const u8 *)b + offsetof(__typeof__(g_cred[0]), tris)))[0];
    return (x < y) - (x > y);
}

/* OSK_VOID=N: in an interior, every Nth frame, how much of the picture nothing is drawn in (rooms wrongly left out) */
void occ_depth_frame(const OskDrawList *list, const OskFrameView *view, int w, int h, const f32 **z, const u32 **item) {
    memcpy(g_vp, view->view_proj, sizeof g_vp);
    g_near = view->z_near > 0.f ? view->z_near : 1.f;
    g_w = w, g_h = h;
    memset(g_z, 0, (size_t)(w * h) * sizeof g_z[0]);
    memset(g_id, 0xFF, (size_t)(w * h) * sizeof g_id[0]);
    for (u32 i = 0; i < list->count; i++) {
        const OskDrawItem *it = &list->items[i];
        u32 kind;
        const u8 *pl = (const u8 *)mock_submit_payload(it->mesh, &kind);
        g_cur_id = i;
        if (kind == 2) draw_terrain((const OskTerrainHeader *)pl, 0);
        if (kind != 1 || it->bones || it->particles) continue;
        const OskMeshHeader *mh = (const OskMeshHeader *)pl;
        if (it->submesh >= mh->submesh_count) continue;
        const OskSubmesh *sm = (const OskSubmesh *)(pl + mh->submesh_offset) + it->submesh;
        const OskMaterial *mt = sm->material < mh->material_count ? (const OskMaterial *)(pl + mh->material_offset) + sm->material : NULL;
        if (!mat_drawn(mt) || (mt && (mt->flags & (OSK_MAT_EFFECT | OSK_MAT_ALPHA_BLEND)))) continue;
        g_cells = it->lod ? it->lod_cell_mask : 0;
        draw_submesh(pl, it->submesh, it->world, 0, 0);
        g_cells = 0;
    }
    g_cur_id = 0, g_w = 960, g_h = 544;
    *z = g_z, *item = g_id;
}

void occ_void_frame(const OskDrawList *list, const OskFrameView *view, u32 frame) {
    memcpy(g_vp, view->view_proj, sizeof g_vp);
    g_near = view->z_near > 0.f ? view->z_near : 1.f;
    for (u32 i = 0; i < (u32)(RW * RH); i++) g_z[i] = 0.f;
    for (u32 i = 0; i < list->count; i++) {
        const OskDrawItem *it = &list->items[i];
        u32 kind;
        const u8 *pl = (const u8 *)mock_submit_payload(it->mesh, &kind);
        if (kind != 1 || it->bones) continue;
        const OskMeshHeader *h = (const OskMeshHeader *)pl;
        if (it->submesh >= h->submesh_count) continue;
        const OskSubmesh *sm = (const OskSubmesh *)(pl + h->submesh_offset) + it->submesh;
        const OskMaterial *mt = sm->material < h->material_count ? (const OskMaterial *)(pl + h->material_offset) + sm->material : NULL;
        if (mt && (mt->flags & OSK_MAT_EFFECT)) continue;
        draw_submesh(pl, it->submesh, it->world, 0, 0);
    }
    u32 n = 0, x0 = RW, x1 = 0, y0 = RH, y1 = 0;
    for (u32 y = 0; y < (u32)RH; y++)
        for (u32 x = 0; x < (u32)RW; x++)
            if (g_z[y * RW + x] <= 0.f) {
                n++;
                if (x < x0) x0 = x;
                if (x > x1) x1 = x;
                if (y < y0) y0 = y;
                if (y > y1) y1 = y;
            }
    if (n < 500) return;
    printf("VOID f%u %u px (%u..%u, %u..%u) at %.0f %.0f %.0f look %.2f %.2f %.2f items %u rooms %u\n", frame, n, x0, x1, y0, y1, (double)view->cam_pos[0],
           (double)view->cam_pos[1], (double)view->cam_pos[2], (double)g_vp[12], (double)g_vp[13], (double)g_vp[14], list->count, osk_world_stats()->rooms_visible);
    const char *dir = getenv("OSK_VOID_DUMP");
    if (dir && n > 4000) {
        char pth[512];
        snprintf(pth, sizeof pth, "%s/void_%06u.pgm", dir, frame);
        dump_pgm(pth, g_z, RW, RH);
    }
}

void occ_oracle_print(const char *tag, const OccOracleResult *r) {
    if (g_cred_n) {
        qsort(g_cred, g_cred_n, sizeof g_cred[0], cmp_cred);
        for (u32 k = 0; k < g_cred_n && k < 25; k++)
            printf("occ credit: mesh %u at (%.0f %.0f %.0f) ext %.0f %.0f %.0f hidden tris credited %.0f\n", g_cred[k].id & 0xFFFFF,
                   (double)g_cred[k].world[3], (double)g_cred[k].world[7], (double)g_cred[k].world[11], (double)g_cred[k].ext[0],
                   (double)g_cred[k].ext[1], (double)g_cred[k].ext[2], (double)g_cred[k].tris);
    }
    f32 f = r->frames ? 1.f / (f32)r->frames : 0.f;
    printf("HOST occ oracle %s (%u frames, per-frame avg): static refs %.0f draws %.0f tris %.0f | hidden (0 px) refs %.0f "
           "draws %.0f (%.1f%%) tris %.0f (%.1f%%) | exact AABB test refs %.0f draws %.0f tris %.0f (%.1f%%) | runtime culled "
           "refs %.0f draws %.0f (%.1f%%) tris %.0f (%.1f%%) | false culls %u total, px sum %u max %u, missing %u\n",
           tag, r->frames, r->refs * f, r->ref_draws * f, r->ref_tris * f, r->hidden_refs * f, r->hidden_draws * f,
           r->ref_draws ? 100.0 * r->hidden_draws / r->ref_draws : 0.0, r->hidden_tris * f,
           r->ref_tris ? 100.0 * r->hidden_tris / r->ref_tris : 0.0, r->box_refs * f, r->box_draws * f, r->box_tris * f,
           r->ref_tris ? 100.0 * r->box_tris / r->ref_tris : 0.0, r->rt_refs * f, r->rt_draws * f,
           r->ref_draws ? 100.0 * r->rt_draws / r->ref_draws : 0.0, r->rt_tris * f,
           r->ref_tris ? 100.0 * r->rt_tris / r->ref_tris : 0.0, r->rt_false, r->rt_false_px, r->rt_false_px_max, r->rt_missing);
}
