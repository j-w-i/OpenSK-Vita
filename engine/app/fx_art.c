/* The game's own effect models at gameplay events: see fx_art.h (issue #4). */
#include "app/fx_art.h"

#include "app/app_physics.h"
#include "app/cast_art.h"
#include "asset/pak.h"
#include "asset/resource.h"
#include "core/frame.h"
#include "core/log.h"
#include "fx/particles.h"
#include "game/physics.h"
#include "gfx/gfx.h"
#include "magic/magic_bolt.h"
#include "world/billboard.h"

#include <osk/hash.h>

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define ART_MAX 48
#define CASTS 24 /* models with states at once: in hands, on bodies, in flight */
#define CLOCKS (ART_MAX + 32 + CASTS * 4)

typedef struct Art {
    u32 id;         /* 0 = free */
    u64 model;
    OskFxId fx;
    OskResMesh mesh;
    OskArtTime time;
    f32 m[12];
    f32 age, life, stopped; /* stopped: seconds since it stopped, < 0 while it lives */
    u32 sequence; /* osk_art_sequence */
    u32 next;     /* ... and the one after it, from the age `turns` on */
    f32 turns;
    f32 force, from[3]; /* osk_art_burst, until its balls are thrown */
    u8 flags;
    u8 cast; /* 1 + its Cast, 0 = a model without states */
    u8 copy;
    u8 events; /* what it calls out: so many from `event` on; `said`: up to there in the sequence `saying` */
    u32 event, saying;
    f32 said;
} Art;
typedef struct Cast {
    OskCastPlay play;
    u8 what, fired;
    OskResMesh part[OSK_CAST_PARTS];
} Cast;

static struct {
    Art a[ART_MAX];
    u32 gen;
    /* Deferred osk_gfx_mesh_anim_time queue: populated in frame_sim (osk_art_draw) and flushed after
     * osk_gfx_rt_record() / osk_gfx_rt_sync() on Vita so GPU mesh state is never mutated concurrently with RT. */
    OskGpuMesh anim_mesh[CLOCKS];
    f32 anim_time[CLOCKS];
    u8 anim_state[CLOCKS];
    u32 anim_n;
    Cast cast[CASTS]; /* play.m NULL = free */
    OskCastTable table;
    void *payload;
    OskArtEventFn on_event;
} S;

/* What explosions throw out of their models (OSK_PSYS_BALL, OSK_BILLBOARD_BALL), on spheres of the physics. */
#define BALLS_FLY 20 /* of one model: any more go along with their neighbour (the physics keep OSK_PHYS_AWAKE awake at once) */
static struct Ball {
    OskArtId art;
    u32 body, number;     /* number: its emitters' ball + 1, 0 = none */
    u8 own;               /* the body is this one's */
    f32 pivot[3];         /* its middle in the model */
    f32 at[3], rest[3];   /* where the body, and the ball, were put */
} s_ball[64];

static Art *find(OskArtId id) {
    if (!id) return NULL;
    const u32 slot = (id & 0xFFu) - 1u;
    return slot < ART_MAX && S.a[slot].id == id ? &S.a[slot] : NULL;
}

static int has_mesh(u64 model) { return model && osk_assets_find(model, NULL) != NULL; }

int osk_art_has(u64 model) { return model && (osk_particles_fx_has(model) || has_mesh(model)); }

void osk_art_cast_init(void) {
    OskPak *pak = NULL;
    const OskPakEntry *e = osk_assets_find(osk_path_key(OSK_CASTART_KEY_PATH), &pak);
    if (S.payload || !e || !(S.payload = malloc(e->size))) return;
    if (osk_pak_read_sync(pak, e, 0, S.payload, e->size) == (s64)e->size && osk_cast_table(&S.table, S.payload, e->size)) {
        OSK_LOGI("art: %u casting models with states", S.table.models);
        return;
    }
    OSK_LOGW("art: the casting models' states cannot be used");
    free(S.payload), S.payload = NULL;
}
static void drop(Art *a) { /* what it has loaded */
    if (a->mesh) osk_res_release(a->mesh), a->mesh = 0;
    if (!a->cast) return;
    Cast *c = &S.cast[a->cast - 1];
    for (u32 i = 0; i < OSK_CAST_PARTS; i++) if (c->part[i]) osk_res_release(c->part[i]);
    memset(c, 0, sizeof *c);
    a->cast = 0;
}
void osk_art_cast_shutdown(void) {
    for (u32 k = 0; k < ART_MAX; k++) if (S.a[k].id && S.a[k].cast) drop(&S.a[k]), S.a[k].id = 0;
    free(S.payload), S.payload = NULL;
    memset(&S.table, 0, sizeof S.table);
}

static OskArtId start(u64 model, const f32 world[12], f32 life, const OskArtTime *time, const OskCastModel *states, u32 copy);
OskArtId osk_art_start(u64 model, const f32 world[12], f32 life, const OskArtTime *time) {
    static u32 turn; /* its meshes' clocks: another copy each time */
    const OskCastModel *m = model ? osk_cast_model(&S.table, model) : NULL;
    const OskArtId id = m && (m->graph == OSK_CAST_GRAPH_LOOP || (m->graph == OSK_CAST_GRAPH_ONCE && !(time && time->hold > 0.f))) ? start(model, world, life, time, m, turn++ % OSK_CAST_COPIES) : 0;
    return id ? id : start(model, world, life, time, NULL, 0);
}
OskArtId osk_art_start_cast(u64 model, const f32 world[12], u32 copy) {
    const OskCastModel *m = model ? osk_cast_model(&S.table, model) : NULL;
    return m && copy < OSK_CAST_COPIES ? start(model, world, 0.f, NULL, m, copy) : 0;
}
void osk_art_cast(OskArtId id, u32 what, int fired) {
    const Art *a = find(id);
    if (!a || !a->cast) return;
    Cast *c = &S.cast[a->cast - 1];
    c->what = (u8)what, c->fired |= (u8)(fired != 0);
}

/* What the graphs of Skyrim's effect models without states start them with (IdleOnLoad, Autoplay, the explosions' ...): the
 * particles keep to its times. 0 = none of them. */
static u32 plays(u64 model) {
    static const char *const name[] = OSK_CAST_ONCE_NAMES;
    for (u32 k = 0; k < sizeof name / sizeof *name; k++) {
        const u32 clip = (u32)osk_path_key(name[k]);
        if (osk_particles_fx_has_clip(model, clip)) return clip;
    }
    return 0;
}

static OskArtId start(u64 model, const f32 world[12], f32 life, const OskArtTime *time, const OskCastModel *states, u32 copy) {
    if (!model) return 0;
    const int ptc = osk_particles_fx_has(model), mesh = !states && has_mesh(model);
    u32 cast = 0;
    while (states && cast < CASTS && S.cast[cast].play.m) cast++;
    if ((!ptc && !mesh && !(states && states->parts)) || cast == CASTS) return 0;
    Art *a = NULL;
    for (u32 k = 0; k < ART_MAX && !a; k++)
        if (!S.a[k].id) a = &S.a[k];
    if (!a) { /* full: take the one stopped longest ago */
        for (u32 k = 0; k < ART_MAX; k++)
            if (S.a[k].stopped >= 0.f && (!a || S.a[k].stopped > a->stopped)) a = &S.a[k];
        if (!a) return 0;
        drop(a);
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
    u32 ne = 0;
    const OskCastEvent *ev = osk_cast_events(&S.table, model, &ne);
    if (ev) a->event = (u32)(ev - S.table.event), a->events = (u8)(ne < 255u ? ne : 255u);
    a->copy = states && states->graph != OSK_CAST_GRAPH_LOOP && states->graph != OSK_CAST_GRAPH_ONCE ? (u8)copy : 2u;
    if (states) {
        Cast *c = &S.cast[cast];
        a->cast = (u8)(cast + 1);
        c->play.m = states;
        for (u32 i = 0; i < states->parts; i++) c->part[i] = osk_res_mesh_acquire(S.table.part[states->part_first + i].mesh ^ copy, 1e5f);
        osk_cast_step(&S.table, &c->play, OSK_CAST_DO_HOLD, 0, 0.f);
        if (a->fx) osk_particles_fx_clip(a->fx, c->play.clip->name, 0.f);
    }
    if (!a->fx && !a->mesh && !a->cast) {
        memset(a, 0, sizeof *a);
        return 0;
    }
    if (a->fx && !states) {
        /* Skyrim's AutoPlay.hkx goes on to AutoLoop when AutoPlay is over: the power that goes from a Greybeard to the player is
         * all in there, its AutoPlay is one frame of nothing. */
        const u32 first = (u32)osk_path_key("AutoPlay"), loop = (u32)osk_path_key("AutoLoop"), clip = plays(model);
        if ((!clip || clip == first) && osk_particles_fx_has_clip(model, loop)) a->next = loop, a->turns = clip ? osk_particles_fx_clip_takes(model, first) : 0.f;
        osk_art_sequence(id, clip ? clip : a->next);
    }
    return id;
}

static int ending(const Art *a) { /* whether it has a sequence to end with */
    const u32 g = a->cast ? S.cast[a->cast - 1].play.m->graph : 0u;
    return a->cast && (g == OSK_CAST_GRAPH_LOOP || g == OSK_CAST_GRAPH_WARD);
}
void osk_art_move(OskArtId id, const f32 world[12]) {
    Art *a = find(id);
    if (!a) return;
    memcpy(a->m, world, sizeof a->m);
    if (a->fx && (a->stopped < 0.f || ending(a))) osk_particles_fx_move(a->fx, world);
}

OskArtId osk_art_burst(u64 model, const f32 world[12], const f32 c[3], f32 force) {
    const OskArtId id = osk_art_start(model, world, fmaxf(3.f, osk_particles_fx_lasts(model)), NULL);
    Art *a = find(id);
    if (a) a->force = fmaxf(force, 1e-6f), memcpy(a->from, c, sizeof a->from);
    return id;
}
static int same_place(const f32 a[3], const f32 b[3]) { return fabsf(a[0] - b[0]) + fabsf(a[1] - b[1]) + fabsf(a[2] - b[2]) < 0.1f; }
static void throw_balls(Art *a) { /* (once its shapes are there) */
    OskFxBall b[48];
    const Cast *cast = a->cast ? &S.cast[a->cast - 1] : NULL;
    const u32 meshes = cast ? cast->play.m->parts : a->mesh ? 1u : 0u;
    for (u32 i = 0; i < meshes; i++)
        if (!osk_res_mesh_draw_info(cast ? cast->part[i] : a->mesh, NULL, NULL, NULL)) return;
    const f32 force = a->force;
    a->force = 0.f;
    u32 n = a->fx ? osk_particles_fx_balls(a->model, b, OSK_ARRAY_COUNT(b)) : 0;
    for (u32 i = 0; i < n; i++) b[i].number++;
    for (u32 q = 0; q < meshes; q++) {
        u32 nbb = 0;
        const OskMeshBillboard *bb = osk_res_mesh_billboards(cast ? cast->part[q] : a->mesh, &nbb);
        for (u32 i = 0; i < nbb; i++) {
            if (bb[i].mode != OSK_BILLBOARD_BALL) continue;
            u32 k = 0;
            while (k < n && !same_place(b[k].at, bb[i].pivot)) k++;
            if (k < n) continue;
            if (n == OSK_ARRAY_COUNT(b)) break;
            memset(&b[n], 0, sizeof b[n]);
            memcpy(b[n].at, bb[i].pivot, sizeof b[n].at);
            b[n].radius = bb[i].facing[0], b[n].mass = bb[i].facing[1], b[n].friction = bb[i].facing[2];
            b[n].restitution = bb[i].up[0], b[n].lin_damp = bb[i].up[1], b[n].ang_damp = bb[i].up[2];
            n++;
        }
    }
    struct Ball *got[OSK_ARRAY_COUNT(b)];
    u32 fly = 0;
    for (u32 i = 0, k = 0; i < n; i++) {
        while (k < OSK_ARRAY_COUNT(s_ball) && s_ball[k].art) k++;
        if (k == OSK_ARRAY_COUNT(s_ball)) return;
        struct Ball *s = &s_ball[k];
        f32 w[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
        for (int r = 0; r < 3; r++) s->rest[r] = w[r * 4 + 3] = a->m[r * 4] * b[i].at[0] + a->m[r * 4 + 1] * b[i].at[1] + a->m[r * 4 + 2] * b[i].at[2] + a->m[r * 4 + 3];
        s->number = b[i].number, s->own = fly < BALLS_FLY;
        memcpy(s->pivot, b[i].at, sizeof s->pivot);
        if (s->own) {
            s->body = osk_phys_add_sphere(b[i].radius, b[i].mass, w, APP_PHYS_BALL | a->id);
            if (!s->body) return;
            osk_phys_set_surface(s->body, OSK_PHYS_LAYER_DEBRIS_SMALL, b[i].friction, b[i].restitution);
            osk_phys_set_damping(s->body, b[i].lin_damp, b[i].ang_damp);
            app_phys_explode_body(s->body, a->from, force, b[i].mass);
            memcpy(s->at, s->rest, sizeof s->at);
            fly++;
        } else {
            u32 best = 0;
            f32 bd = 1e30f;
            for (u32 j = 0; j < i; j++) {
                f32 d = 0.f;
                for (int r = 0; r < 3; r++) d += (got[j]->rest[r] - s->rest[r]) * (got[j]->rest[r] - s->rest[r]);
                if (got[j]->own && d < bd) bd = d, best = j;
            }
            s->body = got[best]->body;
            memcpy(s->at, got[best]->at, sizeof s->at);
        }
        s->art = a->id;
        got[i] = s;
    }
}
/* How far a ball has gone and turned: p' = m p, about where it rested. */
static int ball_moved(const struct Ball *s, f32 m[12]) {
    f32 w[12];
    if (!osk_phys_matrix(s->body, w)) return 0;
    for (int r = 0; r < 3; r++) {
        memcpy(m + r * 4, w + r * 4, 3 * sizeof *m);
        m[r * 4 + 3] = w[r * 4 + 3] - s->at[r] + s->rest[r] - (w[r * 4] * s->rest[0] + w[r * 4 + 1] * s->rest[1] + w[r * 4 + 2] * s->rest[2]);
    }
    return 1;
}
/* The place of the shapes of `bb` in the world: on their ball, or turned to the camera. 1 = on a ball. */
static int shapes_at(f32 out[12], const Art *a, const f32 m[12], const OskMeshBillboard *bb, const OskFrameView *view) {
    f32 b[12];
    for (u32 i = 0; bb->mode == OSK_BILLBOARD_BALL && i < OSK_ARRAY_COUNT(s_ball); i++) {
        if (s_ball[i].art != a->id || !same_place(s_ball[i].pivot, bb->pivot)) continue;
        if (!ball_moved(&s_ball[i], b)) break;
        for (int r = 0; r < 3; r++)
            for (int q = 0; q < 4; q++) out[r * 4 + q] = b[r * 4] * m[q] + b[r * 4 + 1] * m[4 + q] + b[r * 4 + 2] * m[8 + q] + (q == 3 ? b[r * 4 + 3] : 0.f);
        return 1;
    }
    osk_billboard_world(out, m, bb, view->cam_pos, view->view);
    return bb->mode == OSK_BILLBOARD_BALL;
}
static void balls_frame(void) {
    for (u32 k = 0; k < ART_MAX; k++)
        if (S.a[k].id && S.a[k].force > 0.f) throw_balls(&S.a[k]);
    for (u32 i = 0; i < OSK_ARRAY_COUNT(s_ball); i++) {
        struct Ball *s = &s_ball[i];
        if (!s->art) continue;
        const Art *a = find(s->art);
        f32 m[12], off[3];
        if (!a || !ball_moved(s, m)) { /* (its shapes and flames fade out where they are) */
            if (s->own) osk_phys_remove(s->body);
            s->art = 0;
            continue;
        }
        if (!s->number || a->stopped >= 0.f) continue;
        for (int r = 0; r < 3; r++) off[r] = m[r * 4] * s->rest[0] + m[r * 4 + 1] * s->rest[1] + m[r * 4 + 2] * s->rest[2] + m[r * 4 + 3] - s->rest[r];
        osk_particles_fx_ball(a->fx, s->number - 1u, off);
    }
}

void osk_art_sequence(OskArtId id, u32 name) {
    Art *a = find(id);
    if (!a || a->cast || !a->fx) return;
    a->sequence = name;
    osk_particles_fx_clip(a->fx, name, a->age);
}

static void stop(Art *a, int over) { /* over: its time is; its particles know that by themselves (osk_particles_fx_start) */
    a->stopped = 0.f;
    if (ending(a)) S.cast[a->cast - 1].what = OSK_CAST_DO_END; /* its last sequence first */
    else if (a->fx && !over) osk_particles_fx_stop(a->fx);
}
void osk_art_stop(OskArtId id) {
    Art *a = find(id);
    if (a && a->stopped < 0.f) stop(a, 0);
}

int osk_art_alive(OskArtId id) {
    const Art *a = find(id);
    return a && a->stopped < 0.f;
}

void osk_art_on_event(OskArtEventFn fn) { S.on_event = fn; }
f32 osk_art_event_time(u64 model, const char *name) {
    u32 n = 0;
    const OskCastEvent *e = osk_cast_events(&S.table, model, &n);
    for (u32 i = 0; i < n; i++) if (!strcmp(e[i].name, name)) return e[i].t;
    return -1.f;
}
f32 osk_art_length(u64 model) {
    const OskCastModel *m = osk_cast_model(&S.table, model);
    const OskCastClip *c = m && m->graph == OSK_CAST_GRAPH_ONCE ? &S.table.clip[m->clip_first] : NULL;
    return c ? (c->stop - c->start) / c->frequency : 0.f;
}
static void call_out(Art *a, u32 clip, f32 t) { /* it is at t of that sequence (0 = the only one it has) */
    if (clip != a->saying) a->saying = clip, a->said = -1.f;
    if (!a->said && !clip) a->said = -1.f;
    for (u32 i = 0; i < a->events; i++) {
        const OskCastEvent *e = &S.table.event[a->event + i];
        if ((clip && e->clip != clip) || e->t <= a->said || e->t > t) continue;
        if (S.on_event && strcmp(e->name, OSK_CAST_PLACE_ACTOR)) S.on_event(e->name, e->form, (const f32[3]){a->m[3], a->m[7], a->m[11]}, a->copy < 2);
    }
    a->said = t;
}

void osk_art_frame(f32 dt) {
    balls_frame();
    for (u32 k = 0; k < ART_MAX; k++) {
        Art *a = &S.a[k];
        if (!a->id) continue;
        a->age += dt;
        if (a->stopped < 0.f && a->life > 0.f && a->age >= a->life) stop(a, 1);
        if (a->cast && (a->stopped < 0.f || ending(a) || S.cast[a->cast - 1].play.m->graph == OSK_CAST_GRAPH_ONCE)) {
            Cast *c = &S.cast[a->cast - 1];
            osk_cast_step(&S.table, &c->play, c->what, c->fired, dt);
            c->fired = 0;
            if (a->fx) osk_particles_fx_clip(a->fx, c->play.clip->name, c->play.t);
            if (a->events) call_out(a, c->play.clip->name, c->play.t);
        } else if (a->events && !a->cast && a->stopped < 0.f) call_out(a, 0, a->age);
        if (a->next && a->fx && a->age >= a->turns) osk_particles_fx_clip(a->fx, a->next, a->age - a->turns);
        else if (a->sequence && a->fx) osk_particles_fx_clip(a->fx, a->sequence, a->age);
        if (a->stopped >= 0.f) {
            a->stopped += dt;
            const int mesh_gone = ending(a) ? osk_cast_ended(&S.cast[a->cast - 1].play) : (!a->mesh && !a->cast) || a->stopped >= a->time.linger;
            if (mesh_gone && ending(a) && a->fx) osk_particles_fx_stop(a->fx);
            if (mesh_gone) drop(a);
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

static void clock_add(OskGpuMesh mesh, f32 seconds, u32 state) {
    if (S.anim_n < CLOCKS) S.anim_mesh[S.anim_n] = mesh, S.anim_state[S.anim_n] = (u8)state, S.anim_time[S.anim_n++] = seconds;
}
static OskDrawItem *item(OskDrawList *out, const OskResSubmeshInfo *sub, OskGpuMesh g, const f32 *world) {
    const u32 pass = sub->pass;
    OskDrawItem *it = &out->items[out->count++];
    memset(it, 0, sizeof *it);
    it->sort_key = ((u64)(pass & 0xFu) << OSK_SORT_PASS_SHIFT) | ((u64)(sub->shader & 0x3Fu) << OSK_SORT_SHADER_SHIFT) |
                   ((u64)(sub->material_sort & 0x3FFFFFFFu) << OSK_SORT_MATERIAL_SHIFT);
    it->mesh = g;
    it->submesh = sub->submesh;
    it->pass = (u8)pass;
    it->snow = OSK_DRAW_BODY;
    it->world = world;
    return it;
}
/* A glow that turns to the camera and stands in the ground or a wall would end there in a straight line: the game fades it out
 * against the depth of the scene, which is not to be had here. Like the particles (particle_v.cg) it is drawn a third of its
 * size nearer the eye and as much smaller: the same picture, tested against what is there a little further on. */
static void nearer(f32 w[12], f32 radius, const f32 cam[3]) {
    const f32 s = sqrtf(w[0] * w[0] + w[4] * w[4] + w[8] * w[8]), d[3] = {w[3] - cam[0], w[7] - cam[1], w[11] - cam[2]};
    const f32 l = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (!(l > 1.f)) return;
    const f32 p = 0.35f * radius * s / l, k = 1.f - (p < 0.5f ? p : 0.5f);
    for (int r = 0; r < 3; r++) {
        for (int c = 0; c < 3; c++) w[r * 4 + c] *= k;
        w[r * 4 + 3] = cam[r] + d[r] * k;
    }
}
static void cast_draw(const Art *a, const Cast *c, const OskFrameView *view, OskDrawList *out) {
    for (u32 i = 0; i < c->play.m->parts; i++) {
        if (!c->part[i]) continue;
        osk_res_touch(c->part[i], 1e5f);
        const OskResSubmeshInfo *subs = NULL;
        u32 n = 0, nbb = 0;
        const OskGpuMesh g = osk_res_mesh_draw_info(c->part[i], &subs, &n, NULL);
        f32 over[12], at[3];
        if (!g || !osk_cast_part(&S.table, &c->play, i, over, at)) continue;
        clock_add(g, c->play.t, c->play.clip->state);
        const OskMeshBillboard *bb = osk_res_mesh_billboards(c->part[i], &nbb);
        for (u32 k = 0; k < n && out->count < out->capacity; k++) {
            f32 *w = (f32 *)osk_frame_alloc(12 * sizeof(f32), 16), in[12];
            int ball = 0;
            if (!w) return;
            memcpy(in, a->m, sizeof in);
            if (subs[k].billboard && view && subs[k].billboard <= nbb) {
                f32 m[12];
                memcpy(m, in, sizeof m);
                for (int r = 0; r < 3; r++) m[r * 4 + 3] += in[r * 4] * at[0] + in[r * 4 + 1] * at[1] + in[r * 4 + 2] * at[2];
                ball = shapes_at(in, a, m, &bb[subs[k].billboard - 1], view);
            }
            for (int r = 0; r < 3; r++)
                for (int q = 0; q < 4; q++) w[r * 4 + q] = in[r * 4] * over[q] + in[r * 4 + 1] * over[4 + q] + in[r * 4 + 2] * over[8 + q] + (q == 3 ? in[r * 4 + 3] : 0.f);
            if (subs[k].billboard && !ball && subs[k].soft > 0.f && view) nearer(w, subs[k].soft, view->cam_pos);
            item(out, &subs[k], g, w);
        }
    }
}

void osk_art_draw(const OskFrameView *view, OskDrawList *out) {
    S.anim_n = 0;
    for (u32 k = 0; k < ART_MAX; k++) {
        Art *a = &S.a[k];
        if (a->id && a->cast) cast_draw(a, &S.cast[a->cast - 1], view, out);
        if (a->id && a->stopped < 0.f) osk_bolt_draw(a->model, a->m, 0.f, a->age, 1.f, a->id, view, out); /* the arcs of a shock explosion, impact, rune, wall */
        if (!a->id || !a->mesh) continue;
        osk_res_touch(a->mesh, 1e5f);
        const OskResSubmeshInfo *subs = NULL;
        u32 n = 0;
        OskGpuMesh g = osk_res_mesh_draw_info(a->mesh, &subs, &n, NULL);
        if (!g) continue;
        const f32 t = osk_art_eval_time(&a->time, a->age, a->stopped);
        clock_add(g, t, 0);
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
                        if (!shapes_at(bw, a, a->m, &bb[subs[i].billboard - 1], view) && subs[i].soft > 0.f) nearer(bw, subs[i].soft, view->cam_pos);
                        mw = bw;
                    }
                }
            }
            item(out, &subs[i], g, mw);
        }
    }
}

void osk_art_clock(OskGpuMesh mesh, f32 seconds) {
    clock_add(mesh, seconds, 0);
}

int osk_art_clock_of(OskGpuMesh mesh, f32 *seconds, u32 *state) {
    for (u32 i = S.anim_n; i-- > 0;)
        if (S.anim_mesh[i] == mesh) { *seconds = S.anim_time[i], *state = S.anim_state[i]; return 1; }
    return 0;
}
void osk_art_flush_anim_times(void) {
#if defined(__vita__) || defined(OSK_GXMCHECK)
    for (u32 i = 0; i < S.anim_n; i++) {
        if (S.anim_state[i]) osk_gfx_mesh_anim_state(S.anim_mesh[i], S.anim_state[i], S.anim_time[i]);
        else osk_gfx_mesh_anim_time(S.anim_mesh[i], S.anim_time[i]);
    }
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
