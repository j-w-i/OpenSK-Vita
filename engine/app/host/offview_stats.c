/* See offview_stats.h. */
#include "app/host/offview_stats.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <osk/mesh.h>
#include <osk/skin.h>

#include "gfx/gfx_meshlod.h"

enum { K_REF, K_BLOCK, K_SKIN, K_CATS };
static const char *const k_name[K_CATS] = {"ref", "block", "skinned"};
enum { N_SIZES = 3 };
static const u32 k_size[N_SIZES] = {64, 128, 256};

typedef struct Row {
    u32 draws, tris, off, back;        /* off: all three corners beyond one plane; back: of the rest, facing away */
    u32 whole;                         /* triangles of draws that lie outside as a whole */
    u32 skip[N_SIZES], runs[N_SIZES];  /* triangles skipped, draw calls added */
} Row;

static struct {
    int init, live;
    FILE *f;
    u32 frame;
    f32 plane[5][4], cam[3];
    Row row[K_CATS];
} O;

void offview_frame(const OskFrameView *v) {
    if (!O.init) {
        O.init = 1;
        const char *p = getenv("OSK_OFFVIEW");
        O.f = p && *p ? fopen(p, "w") : NULL;
        if (O.f) fprintf(O.f, "frame,cat,draws,tris,off,back,skip64,runs64,skip128,runs128,skip256,runs256,whole\n");
    }
    if (!O.f) return;
    if (O.live)
        for (int k = 0; k < K_CATS; k++) {
            const Row *r = &O.row[k];
            fprintf(O.f, "%u,%s,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u\n", (unsigned)O.frame, k_name[k], r->draws, r->tris,
                    r->off, r->back, r->skip[0], r->runs[0], r->skip[1], r->runs[1], r->skip[2], r->runs[2], r->whole);
        }
    fflush(O.f);
    memset(O.row, 0, sizeof O.row);
    O.live = ++O.frame % 30u == 0;
    const f32 *m = v->view_proj;
    memcpy(O.cam, v->cam_pos, sizeof O.cam);
    for (int i = 0; i < 4; i++) {
        O.plane[0][i] = m[12 + i] + m[i];
        O.plane[1][i] = m[12 + i] - m[i];
        O.plane[2][i] = m[12 + i] + m[4 + i];
        O.plane[3][i] = m[12 + i] - m[4 + i];
        O.plane[4][i] = m[12 + i]; /* behind the eye */
    }
    for (int k = 0; k < 5; k++) {
        const f32 l = sqrtf(O.plane[k][0] * O.plane[k][0] + O.plane[k][1] * O.plane[k][1] + O.plane[k][2] * O.plane[k][2]);
        for (int i = 0; i < 4 && l > 0.f; i++) O.plane[k][i] /= l;
    }
}

static u32 outside(const f32 p[3], f32 r) { /* bit k: beyond plane k */
    u32 b = 0;
    for (int k = 0; k < 5; k++)
        if (O.plane[k][0] * p[0] + O.plane[k][1] * p[1] + O.plane[k][2] * p[2] + O.plane[k][3] < -r) b |= 1u << k;
    return b;
}

void offview_draw(const void *payload, const OskDrawItem *it, u32 lv) {
    if (!O.live) return;
    const u8 *base = (const u8 *)payload;
    const OskMeshHeader *h = (const OskMeshHeader *)payload;
    const int skin = h->vertex_format == OSK_VF_SKINNED && it->bones;
    if ((h->vertex_format != OSK_VF_STATIC && h->vertex_format != OSK_VF_STATIC_NM && !skin) || it->submesh >= h->submesh_count) return;
    const OskSubmesh *sm = (const OskSubmesh *)(base + h->submesh_offset) + it->submesh;
    u32 first = sm->index_first, count = sm->index_count;
    const OskMeshLodTable *lt = osk_meshlod_table(h, 0xFFFFFFF0u);
    if (lv && lt) {
        const OskMeshLodRange *rg = &osk_meshlod_ranges(lt)[(lv - 1) * h->submesh_count + it->submesh];
        first = rg->index_first, count = rg->index_count;
    }
    const u16 *ix = (const u16 *)(base + h->index_offset) + first;
    const u8 *vb = base + h->vertex_offset + (size_t)sm->vertex_first * h->vertex_stride;
    Row *row = &O.row[skin ? K_SKIN : it->lod ? K_BLOCK : K_REF];
    const u32 nt = count / 3;
    row->draws++, row->tris += nt;
    f32(*w)[3] = (f32(*)[3])malloc(sizeof(f32[3]) * count + 4);
    if (!w) return;
    for (u32 i = 0; i < count; i++) {
        s16 q[3];
        memcpy(q, vb + (size_t)ix[i] * h->vertex_stride, sizeof q);
        f32 p[3];
        for (int a = 0; a < 3; a++) p[a] = (f32)q[a] * h->pos_scale[a] + h->pos_bias[a];
        if (skin) {
            u8 bi[8];
            memcpy(bi, vb + (size_t)ix[i] * h->vertex_stride + 24, sizeof bi);
            f32 o[3] = {0, 0, 0};
            for (int k = 0; k < 4; k++) {
                const f32 *b = it->bones + bi[k] * 12u, wt = (f32)bi[4 + k] / 255.f;
                for (int a = 0; a < 3 && bi[4 + k]; a++) o[a] += wt * (b[a * 4] * p[0] + b[a * 4 + 1] * p[1] + b[a * 4 + 2] * p[2] + b[a * 4 + 3]);
            }
            memcpy(p, o, sizeof p);
        }
        for (int a = 0; a < 3; a++)
            w[i][a] = it->world ? it->world[a * 4] * p[0] + it->world[a * 4 + 1] * p[1] + it->world[a * 4 + 2] * p[2] + it->world[a * 4 + 3] : p[a];
    }
    u32 all = 31;
    for (u32 i = 0; i < count; i++) all &= outside(w[i], 0);
    if (all) row->whole += nt;
    for (u32 t = 0; t < nt; t++) {
        const f32 *a = w[t * 3], *b = w[t * 3 + 1], *c = w[t * 3 + 2];
        if (outside(a, 0) & outside(b, 0) & outside(c, 0)) { row->off++; continue; }
        const f32 e[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]}, g[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
        const f32 n[3] = {e[1] * g[2] - e[2] * g[1], e[2] * g[0] - e[0] * g[2], e[0] * g[1] - e[1] * g[0]};
        if (n[0] * (O.cam[0] - a[0]) + n[1] * (O.cam[1] - a[1]) + n[2] * (O.cam[2] - a[2]) <= 0.f) row->back++;
    }
    for (int s = 0; s < N_SIZES; s++) {
        if (nt < k_size[s] * 2) continue;
        int drawn = 0;
        u32 runs = 0;
        for (u32 t = 0; t < nt; t += k_size[s]) {
            const u32 e = t + k_size[s] < nt ? t + k_size[s] : nt;
            f32 lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f}, c[3], r2 = 0.f;
            for (u32 i = t * 3; i < e * 3; i++)
                for (int a = 0; a < 3; a++) lo[a] = fminf(lo[a], w[i][a]), hi[a] = fmaxf(hi[a], w[i][a]);
            for (int a = 0; a < 3; a++) c[a] = (lo[a] + hi[a]) * 0.5f;
            for (u32 i = t * 3; i < e * 3; i++) {
                const f32 d[3] = {w[i][0] - c[0], w[i][1] - c[1], w[i][2] - c[2]};
                r2 = fmaxf(r2, d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
            }
            const int vis = !outside(c, sqrtf(r2));
            if (!vis) row->skip[s] += e - t;
            else if (!drawn) runs++;
            drawn = vis;
        }
        if (runs > 1) row->runs[s] += runs - 1;
    }
    free(w);
}
