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

/* OSK_FXCOVER=N: at frame N, every blended mesh: how many times it covers the picture (nothing hides it here), and the share
 * of that where all three corners are fully transparent, or too faint to change a colour by one step. */
enum { FX_W = 240, FX_H = 136 };
void offview_fx(const OskFrameView *v, const void *payload, const OskDrawItem *it) {
    static int at = -2;
    if (at == -2) { const char *e = getenv("OSK_FXCOVER"); at = e ? atoi(e) : -1; }
    static u32 frame, seen;
    static const OskFrameView *last;
    static u64 last_t;
    if (at < 0) return;
    u64 t;
    memcpy(&t, &v->time_seconds, 4), t &= 0xFFFFFFFFu;
    if (v != last || t != last_t) last = v, last_t = t, frame++;
    if (frame != (u32)at) return;
    const u8 *base = (const u8 *)payload;
    const OskMeshHeader *h = (const OskMeshHeader *)payload;
    if ((h->vertex_format != OSK_VF_STATIC && h->vertex_format != OSK_VF_STATIC_NM) || it->submesh >= h->submesh_count) return;
    const OskSubmesh *sm = (const OskSubmesh *)(base + h->submesh_offset) + it->submesh;
    const OskMaterial *m = (const OskMaterial *)(base + h->material_offset) + sm->material;
    const u16 *ix = (const u16 *)(base + h->index_offset) + sm->index_first;
    const u8 *vb = base + h->vertex_offset + (size_t)sm->vertex_first * h->vertex_stride;
    double all = 0, zero = 0, faint = 0;
    for (u32 k = 0; k + 2 < sm->index_count; k += 3) {
        f32 c[3][4], amax = 0.f;
        for (int j = 0; j < 3; j++) {
            const u8 *q = vb + (size_t)ix[k + j] * h->vertex_stride;
            s16 qp[3];
            memcpy(qp, q, sizeof qp);
            f32 p[3], w[3], n[3];
            const s8 *qn = (const s8 *)q + 8;
            for (int a = 0; a < 3; a++) p[a] = qp[a] * h->pos_scale[a] + h->pos_bias[a];
            for (int a = 0; a < 3; a++) {
                const f32 *r = it->world ? it->world + a * 4 : NULL;
                w[a] = r ? r[0] * p[0] + r[1] * p[1] + r[2] * p[2] + r[3] : p[a];
                n[a] = r ? r[0] * qn[0] + r[1] * qn[1] + r[2] * qn[2] : qn[a];
            }
            for (int a = 0; a < 4; a++) c[j][a] = v->view_proj[a * 4] * w[0] + v->view_proj[a * 4 + 1] * w[1] + v->view_proj[a * 4 + 2] * w[2] + v->view_proj[a * 4 + 3];
            f32 al = q[19] / 255.f * m->alpha;
            if (m->flags & OSK_MAT_EFFECT_FALLOFF) {
                const f32 d[3] = {w[0] - v->cam_pos[0], w[1] - v->cam_pos[1], w[2] - v->cam_pos[2]};
                const f32 l = sqrtf((n[0] * n[0] + n[1] * n[1] + n[2] * n[2]) * (d[0] * d[0] + d[1] * d[1] + d[2] * d[2]));
                const f32 ndv = l > 0.f ? fabsf(n[0] * d[0] + n[1] * d[1] + n[2] * d[2]) / l : 0.f, cs = m->specular[0], ce = m->specular[1];
                f32 fs = fabsf(cs - ce) > 1e-4f ? (ndv - ce) / (cs - ce) : ndv > cs;
                fs = fs < 0.f ? 0.f : fs > 1.f ? 1.f : fs;
                fs = fs * fs * (3.f - 2.f * fs);
                al *= m->specular[3] + (m->specular[2] - m->specular[3]) * fs;
            }
            amax = fmaxf(amax, al);
        }
        f32 poly[4][4]; /* clipped at the near plane */
        int np = 0;
        for (int j = 0; j < 3; j++) {
            const f32 *a = c[j], *b = c[(j + 1) % 3];
            if (a[3] > 1.f) memcpy(poly[np++], a, 16);
            if ((a[3] > 1.f) != (b[3] > 1.f)) {
                const f32 s = (1.f - a[3]) / (b[3] - a[3]);
                for (int e = 0; e < 4; e++) poly[np][e] = a[e] + s * (b[e] - a[e]);
                np++;
            }
        }
        if (np < 3) continue;
        f32 x[4], y[4], lo = 1e9f, hi = -1e9f;
        for (int j = 0; j < np; j++) {
            x[j] = (poly[j][0] / poly[j][3] * .5f + .5f) * FX_W, y[j] = (.5f - poly[j][1] / poly[j][3] * .5f) * FX_H;
            lo = fminf(lo, y[j]), hi = fmaxf(hi, y[j]);
        }
        double px = 0;
        for (int yy = (int)fmaxf(lo, 0.f); yy < FX_H && yy <= hi; yy++) { /* span of the convex piece on this row */
            f32 xa = 1e9f, xb = -1e9f;
            const f32 yc = yy + .5f;
            for (int j = 0; j < np; j++) {
                const int j2 = (j + 1) % np;
                if ((y[j] <= yc) == (y[j2] <= yc)) continue;
                const f32 xx = x[j] + (yc - y[j]) / (y[j2] - y[j]) * (x[j2] - x[j]);
                xa = fminf(xa, xx), xb = fmaxf(xb, xx);
            }
            xa = fmaxf(xa, 0.f), xb = fminf(xb, FX_W);
            if (xb > xa) px += xb - xa;
        }
        all += px;
        if (amax <= 0.f) zero += px;
        else if (amax < 1.f / 510.f) faint += px;
    }
    if (!seen++) fprintf(stderr, "FXCOVER verts,sub,class,flags,radius,tris,layers,zero%%,faint%%,falloff\n");
    if (all > 0) fprintf(stderr, "FXCOVER %u,%u,%u,%x,%.0f,%u,%.2f,%.0f,%.0f,%.2f %.2f %.2f %.2f a%.2f dst%u\n", h->vertex_count, it->submesh, m->shader_class, m->flags, (double)h->sphere[3], sm->index_count / 3,
                         all / (FX_W * FX_H), 100 * zero / all, 100 * faint / all, (double)m->specular[0], (double)m->specular[1], (double)m->specular[2], (double)m->specular[3], (double)m->alpha, m->blend_dst);
}
