/* See mesh_runs.h. */
#include "asset/mesh_runs.h"

#include <stdlib.h>
#include <string.h>

#include "gfx/gfx_meshlod.h"

typedef struct Tri {
    s32 c[3]; /* three times its middle */
    u32 id;
} Tri;

static inline int tri_less(const Tri *a, const Tri *b, int ax) { return a->c[ax] != b->c[ax] ? a->c[ax] < b->c[ax] : a->id < b->id; }

/* The k smallest along the axis to the front (quickselect, middle of three). */
static void select_k(Tri *t, u32 n, u32 k, int ax) {
    u32 lo = 0, hi = n - 1u;
    while (lo < hi) {
        const u32 mid = lo + (hi - lo) / 2u;
        Tri x;
#define SWAP(i, j) (x = t[i], t[i] = t[j], t[j] = x)
        if (tri_less(&t[mid], &t[lo], ax)) SWAP(mid, lo);
        if (tri_less(&t[hi], &t[lo], ax)) SWAP(hi, lo);
        if (tri_less(&t[hi], &t[mid], ax)) SWAP(hi, mid);
        const Tri p = t[mid];
        u32 i = lo, j = hi;
        while (i <= j) {
            while (tri_less(&t[i], &p, ax)) i++;
            while (tri_less(&p, &t[j], ax)) j--;
            if (i <= j) {
                SWAP(i, j);
                i++;
                if (!j) break;
                j--;
            }
        }
#undef SWAP
        if (k <= j) hi = j;
        else if (k >= i) lo = i;
        else return;
    }
}

/* Halves the triangles across their longest side, at a whole number of runs, until each part is one run. */
static void split(Tri *t, u32 n) {
    while (n > OSK_RUN_TRIS) {
        s32 lo[3], hi[3];
        for (int a = 0; a < 3; a++) lo[a] = hi[a] = t[0].c[a];
        for (u32 i = 1; i < n; i++)
            for (int a = 0; a < 3; a++) {
                if (t[i].c[a] < lo[a]) lo[a] = t[i].c[a];
                if (t[i].c[a] > hi[a]) hi[a] = t[i].c[a];
            }
        int ax = 0;
        for (int a = 1; a < 3; a++)
            if (hi[a] - lo[a] > hi[ax] - lo[ax]) ax = a;
        const u32 runs = (n + OSK_RUN_TRIS - 1u) / OSK_RUN_TRIS, k = runs / 2u * OSK_RUN_TRIS;
        select_k(t, n, k, ax);
        split(t, k);
        t += k;
        n -= k;
    }
}

static void run_box(OskMeshRun *r, const u16 *ix, u32 count, const u8 *vb, u32 stride) {
    s16 p[3];
    memcpy(p, vb + (size_t)ix[0] * stride, sizeof p);
    for (int a = 0; a < 3; a++) r->lo[a] = r->hi[a] = p[a];
    for (u32 i = 1; i < count; i++) {
        memcpy(p, vb + (size_t)ix[i] * stride, sizeof p);
        for (int a = 0; a < 3; a++) {
            if (p[a] < r->lo[a]) r->lo[a] = p[a];
            if (p[a] > r->hi[a]) r->hi[a] = p[a];
        }
    }
}

/* Lists too short to be cut are one run: their box alone. */
static inline u32 list_runs(u32 index_count) {
    const u32 t = index_count / 3u;
    return t < OSK_RUN_MIN_TRIS ? 1u : (t + OSK_RUN_TRIS - 1u) / OSK_RUN_TRIS;
}

OskMeshRuns *osk_mesh_runs_build(void *payload, u32 size) {
    u8 *pl = (u8 *)payload;
    const OskMeshHeader *h = (const OskMeshHeader *)payload;
    if (size < sizeof *h || h->magic != OSK_MESH_MAGIC || h->version != OSK_MESH_VERSION || !h->submesh_count ||
        (h->vertex_format != OSK_VF_STATIC && h->vertex_format != OSK_VF_STATIC_NM) || h->vertex_stride < 8u ||
        (u64)h->submesh_offset + (u64)h->submesh_count * sizeof(OskSubmesh) > size ||
        (u64)h->material_offset + (u64)h->material_count * sizeof(OskMaterial) > size ||
        (u64)h->vertex_offset + (u64)h->vertex_count * h->vertex_stride > size ||
        (u64)h->index_offset + (u64)h->index_count * 2u > size || (h->index_offset & 1u) || osk_mesh_cell_table(h, size))
        return NULL;
    const OskSubmesh *sm = (const OskSubmesh *)(pl + h->submesh_offset);
    const OskMaterial *mt = (const OskMaterial *)(pl + h->material_offset);
    const OskMeshLodTable *lt = osk_meshlod_table(h, size);
    const OskMeshLodRange *lr = lt ? osk_meshlod_ranges(lt) : NULL;
    const u32 ns = h->submesh_count, levels = 1u + (lt ? lt->level_count : 0u);
    u16 *ib = (u16 *)(pl + h->index_offset);
    u32 total = 0, most = 0;
#define LIST(k, first, count) \
    const u32 first = (k) < ns ? sm[k].index_first : lr[(k) - ns].index_first, count = (k) < ns ? sm[k].index_count : lr[(k) - ns].index_count
    for (u32 k = 0; k < levels * ns; k++) { /* all of it is looked at before anything moves */
        const OskSubmesh *s = &sm[k % ns];
        LIST(k, first, count);
        if ((u64)s->vertex_first + s->vertex_count > h->vertex_count ||
            (u64)h->index_offset + ((u64)first + count) * 2u > size || count % 3u) return NULL;
        if (!count) continue;
        for (u32 j = 0; j < k; j++) { /* lists that share a part: none can be reordered without the other */
            LIST(j, f, c);
            if (c && f < first + count && first < f + c && !(f == first && c == count && j % ns == k % ns)) return NULL;
        }
        for (u32 i = 0; i < count; i++)
            if (ib[first + i] >= s->vertex_count) return NULL;
        total += list_runs(count);
        if (count > most) most = count;
    }
    if (!total) return NULL;
    const u32 nk = levels * ns, bytes = (u32)(sizeof(OskMeshRuns) + (nk + 1u) * 4u + total * sizeof(OskMeshRun));
    OskMeshRuns *r = (OskMeshRuns *)malloc(bytes);
    Tri *tri = (Tri *)malloc(most / 3u * (sizeof(Tri) + sizeof(u32)) + most * sizeof(u16));
    if (!r || !tri) {
        free(r);
        free(tri);
        return NULL;
    }
    u32 *place = (u32 *)(tri + most / 3u); /* the run of each triangle */
    u16 *copy = (u16 *)(place + most / 3u);
    r->bytes = bytes;
    r->submeshes = (u16)ns;
    r->levels = (u16)levels;
    u32 *firsts = (u32 *)(r + 1);
    OskMeshRun *run = (OskMeshRun *)(firsts + nk + 1u);
    u32 at = 0;
    for (u32 k = 0; k < nk; k++) {
        const OskSubmesh *s = &sm[k % ns];
        LIST(k, first, count);
        firsts[k] = at;
        if (!count) continue;
        const u32 nr = list_runs(count);
        u16 *ix = ib + first;
        const u8 *vb = pl + h->vertex_offset + (size_t)s->vertex_first * h->vertex_stride;
        int done = nr == 1u;
        for (u32 j = k % ns; j < k; j += ns) { /* a level may be the full list again: in runs already */
            LIST(j, f, c);
            done |= f == first && c == count;
        }
        const u32 flags = s->material < h->material_count ? mt[s->material].flags : 0u;
        if (!done && !(flags & (OSK_MAT_ALPHA_BLEND | OSK_MAT_EFFECT))) {
            const u32 n = count / 3u;
            for (u32 t = 0; t < n; t++) {
                s32 c[3] = {0, 0, 0};
                for (u32 v = 0; v < 3u; v++) {
                    s16 p[3];
                    memcpy(p, vb + (size_t)ix[t * 3u + v] * h->vertex_stride, sizeof p);
                    for (int a = 0; a < 3; a++) c[a] += p[a];
                }
                for (int a = 0; a < 3; a++) /* the sides are quantised apart: compare them in units */
                    tri[t].c[a] = (s32)((f32)c[a] * h->pos_scale[a] * 16.f);
                tri[t].id = t;
            }
            split(tri, n);
            for (u32 t = 0; t < n; t++) place[tri[t].id] = t / OSK_RUN_TRIS;
            /* the triangles of a run keep the order they had (made for the vertex cache); tri[] counts what each run has */
            for (u32 t = 0; t < nr; t++) tri[t].id = t * OSK_RUN_TRIS;
            memcpy(copy, ix, count * sizeof *ix);
            for (u32 t = 0; t < n; t++) memcpy(&ix[tri[place[t]].id++ * 3u], &copy[t * 3u], 3u * sizeof *ix);
        }
        const u32 len = nr == 1u ? count : OSK_RUN_TRIS * 3u;
        for (u32 i = 0; i < count; i += len) run_box(&run[at++], &ix[i], count - i < len ? count - i : len, vb, h->vertex_stride);
    }
    firsts[nk] = at;
    free(tri);
    return r;
#undef LIST
}

void osk_run_sides(OskRunView *v, const f32 m[16]) {
    for (int k = 0; k < 4; k++) { /* w + x, w - x, w + y, w - y */
        const f32 sign = k & 1 ? -1.f : 1.f, *r = m + (k >> 1) * 4;
        v->x[k] = m[12] + sign * r[0];
        v->y[k] = m[13] + sign * r[1];
        v->z[k] = m[14] + sign * r[2];
        v->w[k] = m[15] + sign * r[3];
    }
}

int osk_run_sphere(const OskRunView *v, const f32 c[3], f32 r) {
    int in = 1;
    for (int k = 0; k < 4; k++) {
        const f32 d = v->x[k] * c[0] + v->y[k] * c[1] + v->z[k] * c[2] + v->w[k];
        if (d * d >= r * r * (v->x[k] * v->x[k] + v->y[k] * v->y[k] + v->z[k] * v->z[k])) {
            if (d < -1.f) return -1; /* a unit to spare for rounding */
            in &= d > 0.f;
        } else in = 0;
    }
    return in;
}

#if defined(__ARM_NEON)
#include <arm_neon.h>
void osk_run_view(OskRunView *v, const OskRunView *s, const f32 *w, const f32 scale[3], const f32 bias[3]) {
    static const f32 k_id[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    if (!w) w = k_id;
    const float32x4_t x = vld1q_f32(s->x), y = vld1q_f32(s->y), z = vld1q_f32(s->z);
    float32x4_t d = vld1q_f32(s->w);
    d = vmlaq_n_f32(vmlaq_n_f32(vmlaq_n_f32(d, x, w[3]), y, w[7]), z, w[11]);
    f32 *out[3] = {v->x, v->y, v->z};
    for (int c = 0; c < 3; c++) {
        const float32x4_t q = vmlaq_n_f32(vmlaq_n_f32(vmulq_n_f32(x, w[c]), y, w[4 + c]), z, w[8 + c]);
        vst1q_f32(out[c], vmulq_n_f32(q, scale[c]));
        d = vmlaq_n_f32(d, q, bias[c]);
    }
    vst1q_f32(v->w, d);
}

static inline int run_outside(const OskRunView *v, const OskMeshRun *r) {
    const float32x4_t x = vld1q_f32(v->x), y = vld1q_f32(v->y), z = vld1q_f32(v->z);
    float32x4_t d = vld1q_f32(v->w);
    d = vaddq_f32(d, vmaxq_f32(vmulq_n_f32(x, (f32)r->lo[0]), vmulq_n_f32(x, (f32)r->hi[0])));
    d = vaddq_f32(d, vmaxq_f32(vmulq_n_f32(y, (f32)r->lo[1]), vmulq_n_f32(y, (f32)r->hi[1])));
    d = vaddq_f32(d, vmaxq_f32(vmulq_n_f32(z, (f32)r->lo[2]), vmulq_n_f32(z, (f32)r->hi[2])));
    const uint32x4_t o = vcltq_f32(d, vdupq_n_f32(-1.f)); /* a unit to spare for rounding */
    const uint32x2_t t = vorr_u32(vget_low_u32(o), vget_high_u32(o));
    return (vget_lane_u32(t, 0) | vget_lane_u32(t, 1)) != 0;
}
#else
void osk_run_view(OskRunView *v, const OskRunView *s, const f32 *w, const f32 scale[3], const f32 bias[3]) {
    static const f32 k_id[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    if (!w) w = k_id;
    for (int k = 0; k < 4; k++) {
        const f32 x = s->x[k], y = s->y[k], z = s->z[k];
        f32 q[3];
        for (int c = 0; c < 3; c++) q[c] = x * w[c] + y * w[4 + c] + z * w[8 + c];
        v->w[k] = s->w[k] + x * w[3] + y * w[7] + z * w[11] + q[0] * bias[0] + q[1] * bias[1] + q[2] * bias[2];
        v->x[k] = q[0] * scale[0], v->y[k] = q[1] * scale[1], v->z[k] = q[2] * scale[2];
    }
}

static inline int run_outside(const OskRunView *v, const OskMeshRun *r) {
    for (int k = 0; k < 4; k++) {
        const f32 x = v->x[k], y = v->y[k], z = v->z[k];
        if (v->w[k] + x * (f32)(x > 0.f ? r->hi[0] : r->lo[0]) + y * (f32)(y > 0.f ? r->hi[1] : r->lo[1]) +
            z * (f32)(z > 0.f ? r->hi[2] : r->lo[2]) < -1.f) return 1; /* a unit to spare for rounding */
    }
    return 0;
}
#endif

void osk_run_view_rect(OskRunView *v, const f32 m[12], const f32 rect[4], f32 half, const f32 scale[3], const f32 bias[3]) {
    for (int k = 0; k < 4; k++) {
        const f32 *r = m + (k >> 1) * 4, g = k & 1 ? -half : half;
        v->x[k] = g * r[0] * scale[0], v->y[k] = g * r[1] * scale[1], v->z[k] = g * r[2] * scale[2];
        v->w[k] = g * (r[3] - rect[k] + r[0] * bias[0] + r[1] * bias[1] + r[2] * bias[2]);
    }
}

int osk_mesh_runs_any(const OskRunView *v, const OskMeshRun *run, u32 n) {
    for (u32 i = 0; i < n; i++)
        if (!run_outside(v, &run[i])) return 1;
    return n == 0;
}

u32 osk_mesh_runs_visible(const OskRunView *v, const OskMeshRun *run, u32 n, u32 index_count, OskRunSpan *out, u32 cap) {
    u32 ns = 0;
    int open = 0;
    for (u32 i = 0; i < n; i++) {
        if (run_outside(v, &run[i])) {
            open = 0;
            continue;
        }
        const u32 first = i * OSK_RUN_TRIS * 3u, end = n > 1u && first + OSK_RUN_TRIS * 3u < index_count ? first + OSK_RUN_TRIS * 3u : index_count;
        if (!open && ns < cap) {
            out[ns++].first = first;
            open = 1;
        }
        out[ns - 1u].count = end - out[ns - 1u].first;
    }
    return ns;
}
