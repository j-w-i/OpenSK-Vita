/* The game's own effect models at gameplay events: see fx_art.h (issue #4). */
#include "app/fx_art.h"

#include "asset/pak.h"
#include "asset/resource.h"
#include "core/frame.h"
#include "fx/particles.h"
#include "gfx/gfx.h"
#include "world/billboard.h"

#include <math.h>
#include <string.h>

#define ART_MAX 48

typedef struct Art {
    u32 id;         /* 0 = free */
    u64 model;
    OskFxId fx;
    OskResMesh mesh;
    OskArtTime time;
    f32 m[12];
    f32 age, life, stopped; /* stopped: seconds since it stopped, < 0 while it lives */
    u8 flags;
} Art;

static struct {
    Art a[ART_MAX];
    u32 gen;
    /* Deferred osk_gfx_mesh_anim_time queue: populated in frame_sim (osk_art_draw) and flushed after
     * osk_gfx_rt_record() / osk_gfx_rt_sync() on Vita so GPU mesh state is never mutated concurrently with RT. */
    OskGpuMesh anim_mesh[ART_MAX];
    f32 anim_time[ART_MAX];
    u32 anim_n;
} S;

static Art *find(OskArtId id) {
    if (!id) return NULL;
    const u32 slot = (id & 0xFFu) - 1u;
    return slot < ART_MAX && S.a[slot].id == id ? &S.a[slot] : NULL;
}

static int has_mesh(u64 model) { return model && osk_assets_find(model, NULL) != NULL; }

int osk_art_has(u64 model) { return model && (osk_particles_fx_has(model) || has_mesh(model)); }

OskArtId osk_art_start(u64 model, const f32 world[12], f32 life, const OskArtTime *time) {
    if (!model) return 0;
    const int ptc = osk_particles_fx_has(model), mesh = has_mesh(model);
    if (!ptc && !mesh) return 0;
    Art *a = NULL;
    for (u32 k = 0; k < ART_MAX && !a; k++)
        if (!S.a[k].id) a = &S.a[k];
    if (!a) { /* full: take the one stopped longest ago */
        for (u32 k = 0; k < ART_MAX; k++)
            if (S.a[k].stopped >= 0.f && (!a || S.a[k].stopped > a->stopped)) a = &S.a[k];
        if (!a) return 0;
        if (a->mesh) osk_res_release(a->mesh);
    }
    if (!++S.gen) S.gen = 1;
    const u32 id = (S.gen << 8) | (u32)(a - S.a + 1); /* the slot in the low byte */
    memset(a, 0, sizeof *a);
    a->id = id;
    a->model = model;
    if (time) a->time = *time;
    memcpy(a->m, world, sizeof a->m);
    a->life = life;
    a->stopped = -1.f;
    if (ptc) a->fx = osk_particles_fx_start(model, world, life);
    if (mesh) a->mesh = osk_res_mesh_acquire(model, 1e5f);
    if (!a->fx && !a->mesh) {
        memset(a, 0, sizeof *a);
        return 0;
    }
    return id;
}

void osk_art_move(OskArtId id, const f32 world[12]) {
    Art *a = find(id);
    if (!a) return;
    memcpy(a->m, world, sizeof a->m);
    if (a->fx && a->stopped < 0.f) osk_particles_fx_move(a->fx, world);
}

void osk_art_stop(OskArtId id) {
    Art *a = find(id);
    if (!a || a->stopped >= 0.f) return;
    a->stopped = 0.f;
    if (a->fx) osk_particles_fx_stop(a->fx);
}

int osk_art_alive(OskArtId id) {
    const Art *a = find(id);
    return a && a->stopped < 0.f;
}

void osk_art_set_age(OskArtId id, f32 age) {
    Art *a = find(id);
    if (a) a->age = age;
}

int osk_art_drawn(OskArtId id) {
    const Art *a = find(id);
    return a && (!a->mesh || osk_res_mesh_draw_info(a->mesh, NULL, NULL, NULL));
}

void osk_art_frame(f32 dt) {
    for (u32 k = 0; k < ART_MAX; k++) {
        Art *a = &S.a[k];
        if (!a->id) continue;
        a->age += dt;
        if (a->stopped < 0.f && a->life > 0.f && a->age >= a->life) osk_art_stop(a->id);
        if (a->stopped >= 0.f) {
            a->stopped += dt;
            const int mesh_gone = !a->mesh || a->stopped >= a->time.linger;
            if (mesh_gone && a->mesh) {
                osk_res_release(a->mesh);
                a->mesh = 0;
            }
            if (mesh_gone) a->id = 0; /* its particles fly out by themselves */
        }
    }
}

f32 osk_art_eval_time(const OskArtTime *time, f32 age, f32 stopped) {
    if (!time || time->hold <= 0.f) return age;
    if (stopped >= 0.f) return time->release + stopped;
    if (time->loop_start > 0.f && time->hold > time->loop_start && age > time->loop_start)
        return time->loop_start + fmodf(age - time->loop_start, time->hold - time->loop_start);
    return fminf(age, time->hold);
}

void osk_art_set_flags(OskArtId id, u8 flags) {
    Art *a = find(id);
    if (a) a->flags = flags;
}

void osk_art_scale(f32 m[12], f32 s) {
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 3; c++) m[r * 4 + c] *= s;
}

void osk_art_draw(const OskFrameView *view, OskDrawList *out) {
    S.anim_n = 0;
    for (u32 k = 0; k < ART_MAX; k++) {
        Art *a = &S.a[k];
        if (!a->id || !a->mesh) continue;
        osk_res_touch(a->mesh, 1e5f);
        const OskResSubmeshInfo *subs = NULL;
        u32 n = 0;
        OskGpuMesh g = osk_res_mesh_draw_info(a->mesh, &subs, &n, NULL);
        if (!g) continue;
        const f32 t = osk_art_eval_time(&a->time, a->age, a->stopped);
        if (S.anim_n < ART_MAX) {
            S.anim_mesh[S.anim_n] = g;
            S.anim_time[S.anim_n] = t;
            S.anim_n++;
        }
        const OskMeshBillboard *bb = NULL;
        u32 nbb = 0;
        f32 *w = (f32 *)osk_frame_alloc(12 * sizeof(f32), 16);
        if (!w) return;
        memcpy(w, a->m, sizeof a->m);
        for (u32 i = 0; i < n && out->count < out->capacity; i++) {
            if ((a->flags & OSK_ART_F_BILLBOARD_ONLY) && !subs[i].billboard) continue;
            f32 *mw = w;
            if (subs[i].billboard && view) {
                if (!bb) bb = osk_res_mesh_billboards(a->mesh, &nbb);
                if (subs[i].billboard <= nbb) {
                    f32 *bw = (f32 *)osk_frame_alloc(12 * sizeof(f32), 16);
                    if (bw) {
                        osk_billboard_world(bw, a->m, &bb[subs[i].billboard - 1], view->cam_pos, view->view + 4);
                        mw = bw;
                    }
                }
            }
            const u32 pass = subs[i].pass;
            OskDrawItem *it = &out->items[out->count++];
            memset(it, 0, sizeof *it);
            it->sort_key = ((u64)(pass & 0xFu) << OSK_SORT_PASS_SHIFT) | ((u64)(subs[i].shader & 0x3Fu) << OSK_SORT_SHADER_SHIFT) |
                           ((u64)(subs[i].material_sort & 0x3FFFFFFFu) << OSK_SORT_MATERIAL_SHIFT);
            it->mesh = g;
            it->submesh = subs[i].submesh;
            it->pass = (u8)pass;
            it->snow = OSK_DRAW_BODY;
            it->world = mw;
        }
    }
}

void osk_art_flush_anim_times(void) {
#ifdef __vita__
    for (u32 i = 0; i < S.anim_n; i++) osk_gfx_mesh_anim_time(S.anim_mesh[i], S.anim_time[i]);
#endif
    S.anim_n = 0;
}

void osk_art_frame_at(f32 m[12], const f32 p[3], const f32 a[3], int col) {
    f32 h[3] = {0.f, 0.f, 1.f};
    if (fabsf(a[2]) > 0.9f) h[0] = 1.f, h[2] = 0.f;
    f32 x[3], o[3];
    if (col == 1) { /* X = a x h, Z = X x a */
        x[0] = a[1] * h[2] - a[2] * h[1], x[1] = a[2] * h[0] - a[0] * h[2], x[2] = a[0] * h[1] - a[1] * h[0];
    } else { /* X = h x a, Y = a x X */
        x[0] = h[1] * a[2] - h[2] * a[1], x[1] = h[2] * a[0] - h[0] * a[2], x[2] = h[0] * a[1] - h[1] * a[0];
    }
    const f32 l = sqrtf(x[0] * x[0] + x[1] * x[1] + x[2] * x[2]);
    for (int k = 0; k < 3; k++) x[k] = l > 1e-6f ? x[k] / l : (f32)(k == 0);
    if (col == 1) o[0] = x[1] * a[2] - x[2] * a[1], o[1] = x[2] * a[0] - x[0] * a[2], o[2] = x[0] * a[1] - x[1] * a[0];
    else o[0] = a[1] * x[2] - a[2] * x[1], o[1] = a[2] * x[0] - a[0] * x[2], o[2] = a[0] * x[1] - a[1] * x[0];
    for (int r = 0; r < 3; r++) {
        m[r * 4 + 0] = x[r];
        m[r * 4 + 1] = col == 1 ? a[r] : o[r];
        m[r * 4 + 2] = col == 1 ? o[r] : a[r];
        m[r * 4 + 3] = p[r];
    }
}
