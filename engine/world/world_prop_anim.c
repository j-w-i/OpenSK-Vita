/* See world_prop.h. One entry per reference that moves or has moved. An entry outlives its cell (a gate left open), bound
 * to it (`cell` != 0) while that is ready. While the reference is away from its placement ("posed") world.c hides the
 * placement and draws what wp_build gives instead, and its collision is this one's to place. */
#include "world/world_prop.h"

#include <math.h>
#include <string.h>

#include "asset/asset_shim.h"
#include "core/frame.h"
#include "world/world_landscape.h"
#include "world/world_prop_int.h"
#include "world/world_prop_seen.h"

#define PARTSETS 128u  /* props with parts of their own in play at once (Saarthal: 25 as one comes in, 23 of them the poles of one trap) */
#define MATRICES 384u  /* per build */
#define EVENTS 64u
#define GRAVE 64u

typedef struct Prop {
    u32 form;              /* 0 = free */
    u32 cell, ref;         /* bound while cell != 0 */
    u64 mesh;              /* of the reference */
    f32 scale;
    /* animation */
    char anim[OSK_PROP_NAME], wait[OSK_PROP_NAME];
    const OskPropAnimHeader *clip; /* of its mesh; only while bound */
    const OskPropSeq *seq;         /* what it plays or stands at the end of; NULL = none */
    u8 source, playing, looping, waited;
    u8 comes;                     /* only while bound: it is to be seen by its clips alone, see comes_and_goes */
    const OskPropSeenModel *known; /* ... one of world_prop_seen.h; only while bound */
    f32 mix, mix_to;              /* what osk_world_prop_show brought it up to of what its clip hides */
    f32 t, dur, speed;
    OskPropMotion motion;
    u8 fitted;
    f32 v, v0, v1;
    u8 parts;              /* PT set + 1 */
    u8 prev;               /* the set drawn until that one is in memory (a word wall's next light), + 1 */
    const OskPropSeq *prev_seq;
    f32 prev_t;
    const OskPropSeq *from_seq; /* how it stood when this sequence began, which comes over from there in `blend` seconds */
    f32 from_t, blend;
    u32 stamp;             /* tick it was started in: it does not move in that one */
    /* translation */
    u8 gliding, held;
    f32 tt, tdur;
    f32 p0[3], p1[3], q0[4], q1[4];
    /* this tick's */
    u8 posed, off, hidden, col_in, col_n, col_todo, hung;
    f32 base[12], world[12]; /* where it is without / with a transform of the whole */
    u32 look;
    u16 ref_flags;
    u32 host; /* the reference it hangs on, 0 = none */
    /* another model (osk_world_ref_set_mesh) */
    u8 swap, swap_flags;
    u64 swap_mesh;
    OskResMesh swap_res;     /* only while bound */
} Prop;

static struct {
    Prop e[OSK_WORLD_PROPS];
    u32 n; /* entries in use are below */
    u32 tick;
    int full; /* said so */
    struct { u32 used, n; u64 key[OSK_PROP_TRACKS]; OskResMesh mesh[OSK_PROP_TRACKS]; } pt[PARTSETS];
    struct { OskResMesh mesh; u32 tick; } grave[GRAVE];
    u32 ngrave;
    f32 m[2][MATRICES][12];
    WpDraw draw[MATRICES];
    u32 ndraw;
    struct { u32 form; char anim[OSK_PROP_NAME], ev[OSK_PROP_NAME]; } q[EVENTS];
    u32 qh, qn;
} P;
static struct { /* survives osk_world_shutdown: the app sets these once */
    OskWorldPropEventFn ev;
    void *ev_user;
    OskWorldPropClipFn clip;
    void *clip_user;
    OskWorldPropMotionFn motion;
    void *motion_user;
    OskWorldPropCollider col;
    int has_col;
    const OskWorldPropAttach *att;
    u32 natt;
} H;

void osk_world_prop_set_event_fn(OskWorldPropEventFn fn, void *user) { H.ev = fn, H.ev_user = user; }
void osk_world_prop_set_clip_fn(OskWorldPropClipFn fn, void *user) { H.clip = fn, H.clip_user = user; }
void osk_world_prop_set_motion_fn(OskWorldPropMotionFn fn, void *user) { H.motion = fn, H.motion_user = user; }
void osk_world_prop_set_attached(const OskWorldPropAttach *list, u32 count) { H.att = list, H.natt = list ? count : 0; }
void osk_world_prop_set_collider(const OskWorldPropCollider *c) {
    memset(&H.col, 0, sizeof H.col);
    H.has_col = c != NULL;
    if (c) H.col = *c;
    wp_pick_collider(c);
    for (u32 i = 0; i < P.n; i++) P.e[i].col_in = P.e[i].col_n = 0, P.e[i].col_todo = 1;
}

/* ---------------- events ---------------- */
static void name_copy(char *d, const char *s) {
    u32 i = 0;
    for (; s && s[i] && i < OSK_PROP_NAME - 1u; i++) d[i] = s[i];
    d[i] = 0;
}
static int name_same(const char *a, const char *b) { /* no case */
    for (;; a++, b++) {
        const char x = *a >= 'A' && *a <= 'Z' ? (char)(*a + 32) : *a, y = *b >= 'A' && *b <= 'Z' ? (char)(*b + 32) : *b;
        if (x != y) return 0;
        if (!x) return 1;
    }
}
static int event_pop(void) {
    if (!P.qn) return 0;
    const u32 form = P.q[P.qh].form;
    char anim[OSK_PROP_NAME], ev[OSK_PROP_NAME]; /* the handler may queue more */
    memcpy(anim, P.q[P.qh].anim, sizeof anim);
    memcpy(ev, P.q[P.qh].ev, sizeof ev);
    P.qh = (P.qh + 1u) % EVENTS;
    P.qn--;
    if (H.ev) H.ev(form, anim, ev, H.ev_user);
    return 1;
}
static void event(u32 form, const char *anim, const char *ev) {
    if (P.qn == EVENTS) event_pop(); /* late is better than never: a script waits for it */
    const u32 k = (P.qh + P.qn++) % EVENTS;
    P.q[k].form = form;
    name_copy(P.q[k].anim, anim);
    name_copy(P.q[k].ev, ev);
}

/* ---------------- meshes of parts ---------------- */
static void grave_run(int all) {
    u32 k = 0;
    for (u32 i = 0; i < P.ngrave; i++)
        if (all || !g_osk_render_sync || P.tick - P.grave[i].tick >= 3u) osk_res_release(P.grave[i].mesh);
        else P.grave[k++] = P.grave[i];
    P.ngrave = k;
}
static void mesh_drop(OskResMesh m) { /* the render thread may still draw it */
    if (!m) return;
    if (!g_osk_render_sync) {
        osk_res_release(m);
        return;
    }
    if (P.ngrave == GRAVE) {
        osk_render_sync();
        grave_run(1);
    }
    P.grave[P.ngrave].mesh = m;
    P.grave[P.ngrave++].tick = P.tick;
}
static void set_out(u8 *set) {
    if (!*set) return;
    const u32 s = *set - 1u;
    for (u32 i = 0; i < P.pt[s].n; i++) mesh_drop(P.pt[s].mesh[i]);
    memset(&P.pt[s], 0, sizeof P.pt[s]);
    *set = 0;
}
static void parts_out(Prop *p) { set_out(&p->parts), set_out(&p->prev); }
/* All of a set's meshes are in memory (or never will be). */
static int set_ready(u8 set) {
    int all = set != 0;
    for (u32 k = 0; set && k < P.pt[set - 1u].n; k++) {
        const OskResMesh h = P.pt[set - 1u].mesh[k];
        if (!h) continue;
        osk_res_touch(h, 1.0f);
        all &= osk_res_mesh_gpu(h) != 0 || osk_res_state(h) == OSK_RES_FAILED;
    }
    return all;
}
static u64 track_mesh(const OskPropTrack *t) { return (u64)t->mesh[1] << 32 | t->mesh[0]; }
static const OskPropTrack *prop_tracks(const Prop *p, u32 *n) {
    *n = p->clip && p->seq ? p->seq->track_count : 0;
    return *n ? osk_prop_anim_tracks(p->clip, p->seq) : NULL;
}
/* Track i of what it plays, now (as osk_prop_anim_sample): on the way over from how it stood before, if its graph blends. */
static int track_now(const Prop *p, const OskPropTrack *t, u32 i, f32 m[12]) {
    const int on = osk_prop_anim_sample(p->clip, &t[i], p->t, m);
    if (on < 0 || p->t >= p->blend) return on;
    f32 a[12], qa[4], qb[4], q[4], pos[3];
    if (p->from_seq && p->from_seq->track_count == p->seq->track_count) {
        if (osk_prop_anim_sample(p->clip, &osk_prop_anim_tracks(p->clip, p->from_seq)[i], p->from_t, a) < 0) return on; /* (it was not to be seen) */
    } else osk_prop_anim_sample(p->clip, &(OskPropTrack){.key_count = 0}, 0.f, a);
    const f32 v = p->t / p->blend, u = v * v * (3.f - 2.f * v);
    osk_m34_to_quat(a, 1.f, qa), osk_m34_to_quat(m, 1.f, qb), osk_quat_slerp(qa, qb, u, q);
    for (int k = 0; k < 3; k++) pos[k] = a[k * 4 + 3] + (m[k * 4 + 3] - a[k * 4 + 3]) * u;
    osk_m34_from_quat(q, pos, 1.f, m);
    return 1;
}
/* The track that moves the mesh as a whole, if that is all the sequence does. */
static const OskPropTrack *whole_track(const Prop *p) {
    u32 n;
    const OskPropTrack *t = prop_tracks(p, &n);
    for (u32 i = 0; i < n; i++)
        if (!track_mesh(&t[i])) return &t[i];
    return NULL;
}
/* It waits for its hour (world_prop_seen.h): no meshes of parts are wanted for it. */
static int waits_unseen(const Prop *p) {
    const OskPropSeen *c = p->known && p->seq && p->mix_to <= 0.f ? osk_prop_seen_clip(p->known, osk_prop_anim_name(p->clip, p->seq->name)) : NULL;
    return c && !c->top && !c->first && !c->last;
}
static void parts_in(Prop *p) {
    u32 n;
    const OskPropTrack *t = prop_tracks(p, &n);
    if (!n || whole_track(p) || waits_unseen(p)) {
        parts_out(p);
        return;
    }
    if (p->parts) {
        const u32 s = p->parts - 1u;
        u32 i = 0;
        while (i < n && i < P.pt[s].n && P.pt[s].key[i] == track_mesh(&t[i])) i++;
        if (i == n && P.pt[s].n == n) return;
    }
    u32 s = 0;
    while (s < PARTSETS && P.pt[s].used) s++;
    if (s == PARTSETS) {
        parts_out(p);
        OSK_LOGW("world: no room for the parts of prop %08x", (unsigned)p->form);
        return;
    }
    P.pt[s].used = 1;
    P.pt[s].n = n;
    for (u32 i = 0; i < n; i++) {
        P.pt[s].key[i] = track_mesh(&t[i]);
        P.pt[s].mesh[i] = t[i].sphere[3] < 0.f ? 0 : osk_res_mesh_acquire(P.pt[s].key[i], 1.0f); /* (< 0: it only stands in the way) */
    }
    if (set_ready(p->parts)) set_out(&p->prev), p->prev = p->parts; /* after: what both have stays in memory */
    else set_out(&p->parts);
    p->parts = (u8)(s + 1u);
}

u32 osk_world_prop_part_sets(u32 *of) {
    u32 n = 0;
    for (u32 s = 0; s < PARTSETS; s++) n += P.pt[s].used != 0;
    if (of) *of = PARTSETS;
    return n;
}

/* ---------------- entries ---------------- */
static void anim_end(Prop *p);
static Prop *prop_find(u32 form) {
    for (u32 i = 0; form && i < P.n; i++)
        if (P.e[i].form == form) return &P.e[i];
    return NULL;
}
static const OskCellRef *prop_ref(const Prop *p) {
    const OskWorldCell *c = p->cell ? osk_world_cell(p->cell) : NULL;
    return c && p->ref < c->ref_count ? &c->refs[p->ref] : NULL;
}
static void col_release(Prop *p, int at_rest) {
    const OskCellRef *r = prop_ref(p);
    if (p->col_in && H.has_col && H.col.release && r)
        H.col.release(H.col.user, (u32)(p - P.e), p->cell, p->ref, at_rest, p->mesh, r->world);
    p->col_in = p->col_n = p->col_todo = 0;
}
static void swap_in(Prop *p) {
    if (p->swap_res || !p->swap || !p->swap_mesh) return;
    p->swap_res = osk_res_mesh_acquire(p->swap_mesh, 1.0f);
}
static void swap_out(Prop *p) {
    mesh_drop(p->swap_res);
    p->swap_res = 0;
}
/* A word the Greybeards lay on the floor (fxgreybeardshout*.nif), Valthume's pool of blood: Skyrim's graph for these begins with
 * "Wait", where nothing is to be seen, "Play" brings the thing up, "Away" takes it back. All that is done to its material, of
 * which the converted clips hold nothing: it stood there at once and for ever. */
static int comes_and_goes(const Prop *p) {
    static const char *const kClips[4] = {"Wait", "Play", "Idle", "Away"};
    if (!p->clip) return 0;
    if (p->known) return 1;
    for (int i = 0; i < 4; i++) {
        const OskPropSeq *q = osk_prop_anim_find(p->clip, kClips[i]);
        if (!q || !name_same(osk_prop_anim_name(p->clip, q->name), kClips[i])) return 0;
    }
    return 1;
}
/* How much of it is seen now, 0..1. The letters come from a tenth to the half of "Play", and are gone where "Away" ends. */
static f32 comes_seen(const Prop *p) {
    if (!p->comes || !p->seq) return 1.f;
    const f32 at = p->dur > 0.f ? p->t / p->dur : 1.f;
    if (p->known) {
        const OskPropSeen *c = osk_prop_seen_clip(p->known, osk_prop_anim_name(p->clip, p->seq->name));
        const f32 s = c ? osk_prop_seen_at(c, at) : 1.f;
        return s + (1.f - s) * p->mix;
    }
    const f32 k = name_same(p->anim, "Wait") ? 0.f : name_same(p->anim, "Play") ? (at - .1f) * (1.f / .45f) : name_same(p->anim, "Away") ? 1.f - at : 1.f;
    return k < 0.f ? 0.f : k > 1.f ? 1.f : k;
}
static void prop_unbind(Prop *p) {
    parts_out(p);
    swap_out(p);
    p->cell = 0;
    p->clip = NULL;
    p->known = NULL;
    p->comes = 0;
    p->seq = p->from_seq = NULL, p->blend = 0.f;
    p->hidden = p->posed = 0;
}
static void prop_free(Prop *p) {
    if (p->cell) {
        col_release(p, !p->off);
        if (p->hidden) w_ref_set_prop(p->cell, p->ref, 0);
        prop_unbind(p);
    }
    memset(p, 0, sizeof *p);
    while (P.n && !P.e[P.n - 1].form) P.n--;
}
static void prop_bind(Prop *p, u32 cell, u32 ref) {
    const OskWorldCell *c = osk_world_cell(cell);
    const OskCellRef *r = &c->refs[ref];
    p->cell = cell;
    p->ref = ref;
    p->mesh = r->mesh_index < c->mesh_count ? c->mesh_keys[r->mesh_index] : 0;
    p->scale = r->scale > 0.f ? r->scale : 1.f;
    p->ref_flags = r->flags;
    p->look = (u32)osk_world_snow_lookup(r->base_form_id) | osk_world_shade_lookup(r->form_id) << 8;
    memcpy(p->base, r->world, sizeof p->base);
    memcpy(p->world, r->world, sizeof p->world);
    u32 size = 0;
    const void *payload = H.clip && p->mesh ? H.clip(H.clip_user, p->mesh, r->base_form_id, &size) : NULL;
    p->clip = payload ? osk_prop_anim_bind(payload, size) : NULL;
    if (payload && !p->clip) OSK_LOGW("world: bad animation payload for mesh %016llx", (unsigned long long)p->mesh);
    p->known = osk_prop_seen_model(p->mesh);
    p->comes = (u8)comes_and_goes(p);
    p->seq = p->clip && p->source == OSK_PROP_PLAY_TRACK ? osk_prop_anim_find(p->clip, p->anim) : NULL;
    if (p->source == OSK_PROP_PLAY_TRACK && !p->seq && p->playing) anim_end(p); /* other data than it was left with */
    if (p->seq) parts_in(p);
    swap_in(p);
    w_ref_unbatch(cell, ref);
    p->col_todo = 1;
}
static int at_rest(const Prop *p) { return !p->playing && !p->gliding && !p->held && !p->posed && p->v == 0.f && !p->swap; }
static Prop *prop_new(u32 form) { /* unbound */
    u32 i = 0;
    while (i < OSK_WORLD_PROPS && P.e[i].form) i++;
    for (u32 k = 0; i == OSK_WORLD_PROPS && k < OSK_WORLD_PROPS; k++) /* one that stands as it was placed */
        if (at_rest(&P.e[k]) && P.e[k].stamp != P.tick) prop_free(&P.e[k]), i = k;
    if (i == OSK_WORLD_PROPS) {
        if (!P.full) OSK_LOGW("world: too many props moved, %08x and others stay", (unsigned)form);
        P.full = 1;
        return NULL;
    }
    Prop *p = &P.e[i];
    memset(p, 0, sizeof *p);
    p->form = form;
    if (P.n < i + 1u) P.n = i + 1u;
    return p;
}
static Prop *prop_get(u32 form) {
    Prop *p = prop_find(form);
    if (p && p->cell) return p;
    u32 cell, ref;
    if (!form || !w_ref_find(form, &cell, &ref)) return NULL;
    if (!p && !(p = prop_new(form))) return NULL;
    prop_bind(p, cell, ref);
    return p;
}
/* What hangs on it goes with it from now on. */
static void kids_in(const Prop *p, int depth) {
    for (u32 i = 0; i < H.natt; i++) {
        if (H.att[i].on != p->form || H.att[i].ref == p->form) continue;
        Prop *k = prop_get(H.att[i].ref);
        if (!k) continue;
        k->host = p->form;
        k->stamp = P.tick;
        if (depth < 4) kids_in(k, depth + 1);
    }
}

/* ---------------- animation ---------------- */
static void ref_bounds(const Prop *p, const OskCellRef *r, f32 mn[3], f32 mx[3]) {
    const OskResMesh m = w_ref_mesh(p->cell, p->ref);
    if (m && osk_res_mesh_bounds(m, mn, mx)) return;
    const f32 d[3] = {r->sphere[0] - r->pos[0], r->sphere[1] - r->pos[1], r->sphere[2] - r->pos[2]}, k = 1.f / (p->scale * p->scale);
    for (int a = 0; a < 3; a++) {
        const f32 c = (r->world[a] * d[0] + r->world[4 + a] * d[1] + r->world[8 + a] * d[2]) * k;
        mn[a] = c - r->sphere[3] / p->scale, mx[a] = c + r->sphere[3] / p->scale;
    }
}
int osk_world_prop_play(u32 ref_id, const char *anim, const char *wait_event, f32 speed, u32 flags) {
    if (!anim || !anim[0]) return OSK_PROP_PLAY_NONE;
    Prop *p = prop_get(ref_id);
    const OskCellRef *r = p ? prop_ref(p) : NULL;
    if (!r) return OSK_PROP_PLAY_NONE;
    if (p->seq && p->seq->flags & OSK_PROP_SEQ_LAST) return OSK_PROP_PLAY_NONE;
    if (p->playing && p->looping && name_same(anim, "stop") && !osk_prop_anim_find(p->clip, anim)) { /* what turns on stands where it has got to */
        p->playing = p->looping = 0;
        p->dur = p->t > 1e-3f ? p->t : 1e-3f;
        p->col_todo = 1;
        return OSK_PROP_PLAY_TRACK;
    }
    const OskPropSeq *seq = NULL;
    int source = OSK_PROP_PLAY_TIMED;
    f32 dur = 1.f, to = p->v;
    if (p->clip) {
        seq = osk_prop_anim_find(p->clip, anim);
        if (!seq) return OSK_PROP_PLAY_NONE;
        source = OSK_PROP_PLAY_TRACK;
        dur = seq->duration;
    } else {
        if (!p->fitted || ((p->motion.cls == OSK_PROP_STILL || p->motion.cls == OSK_PROP_AUTO) && p->v == 0.f)) {
            memset(&p->motion, 0, sizeof p->motion);
            if (!H.motion || !H.motion(H.motion_user, r, p->mesh, &p->motion)) memset(&p->motion, 0, sizeof p->motion);
            if (p->motion.cls == OSK_PROP_AUTO) p->motion.cls = (u8)osk_prop_class_of_anim(anim, (r->flags & OSK_REFF_DOOR) != 0);
            if (p->motion.cls == OSK_PROP_AUTO) p->motion.cls = OSK_PROP_STILL;
            f32 mn[3], mx[3];
            ref_bounds(p, r, mn, mx);
            osk_prop_motion_fit(&p->motion, mn, mx);
            p->fitted = 1;
        }
        if (osk_prop_motion_target(&p->motion, anim, p->v, &to)) {
            const f32 way = fabsf(to - p->v);
            source = OSK_PROP_PLAY_MOTION;
            dur = p->motion.seconds * (way < 1.f ? 1.f : way); /* also when it is there already: a script counts on the time */
        }
    }
    if (p->playing) event(p->form, p->anim, OSK_PROP_EV_INTERRUPTED);
    name_copy(p->anim, anim);
    name_copy(p->wait, wait_event);
    if (set_ready(p->parts)) p->prev_seq = p->seq, p->prev_t = p->t;
    p->from_seq = p->seq, p->from_t = p->t;
    p->blend = seq && !(flags & OSK_PROP_PLAYF_INSTANT) ? (f32)(seq->flags >> OSK_PROP_SEQ_BLEND_SHIFT) / 16.f : 0.f;
    p->seq = seq;
    p->source = (u8)source;
    p->playing = 1;
    p->looping = seq && (seq->flags & OSK_PROP_SEQ_LOOP) && seq->duration > 0.f;
    p->waited = 0;
    p->t = flags & OSK_PROP_PLAYF_INSTANT ? dur : 0.f;
    p->dur = dur;
    p->speed = speed > 0.f ? speed : 1.f;
    p->v0 = p->v;
    p->v1 = to;
    p->stamp = P.tick;
    parts_in(p);
    kids_in(p, 0);
    return source;
}

f32 osk_world_prop_seen(u32 ref_id) {
    const Prop *p = prop_find(ref_id);
    return p && p->cell ? comes_seen(p) : 1.f;
}
void osk_world_prop_show(u32 ref_id, f32 to, int now) {
    Prop *p = prop_find(ref_id);
    if (!p) return;
    to = to < 0.f ? 0.f : to > 1.f ? 1.f : to;
    if (p->mix_to <= 0.f && to > 0.f) p->mix_to = to, parts_in(p);
    p->mix_to = to;
    if (now) p->mix = to;
}
/* Text keys passed in [t0, t1) (t1 too at the end). */
static void text_keys(Prop *p, f32 t0, f32 t1, int end) {
    if (!p->clip || !p->seq) return;
    const OskPropTextKey *k = osk_prop_anim_text(p->clip, p->seq);
    for (u32 i = 0; i < p->seq->text_count; i++) {
        if (k[i].t < t0 || (k[i].t >= t1 && !(end && k[i].t <= t1))) continue;
        const char *n = osk_prop_anim_name(p->clip, k[i].name);
        if (name_same(n, "start") || name_same(n, "end")) continue;
        if (p->wait[0] && name_same(n, p->wait)) {
            if (p->waited) continue;
            p->waited = 1;
        }
        event(p->form, p->anim, n);
    }
}
static void anim_waited(Prop *p) {
    if (p->wait[0] && !p->waited && !name_same(p->wait, OSK_PROP_EV_END)) event(p->form, p->anim, p->wait);
    p->waited = 1;
}
static void anim_end(Prop *p) {
    p->t = p->dur;
    p->v = p->v1;
    p->playing = 0;
    anim_waited(p);
    event(p->form, p->anim, OSK_PROP_EV_END);
}
static void anim_step(Prop *p, f32 dt) {
    const f32 t0 = p->t;
    f32 t1 = t0 + dt * p->speed;
    if (p->looping) {
        for (u32 laps = 0; t1 >= p->dur && laps < 8; laps++) {
            text_keys(p, laps ? 0.f : t0, p->dur, 1);
            anim_waited(p);
            t1 -= p->dur;
            if (t1 < p->dur) text_keys(p, 0.f, t1, 0);
            p->blend = 0.f;
        }
        if (t1 >= p->dur) t1 = 0.f;
        else if (t0 + dt * p->speed < p->dur) text_keys(p, t0, t1, 0);
        p->t = t1;
        return;
    }
    if (t1 >= p->dur) {
        text_keys(p, t0, p->dur, 1);
        anim_end(p);
        return;
    }
    text_keys(p, t0, t1, 0);
    p->t = t1;
    const f32 u = t1 / p->dur;
    p->v = p->v0 + (p->v1 - p->v0) * (u * u * (3.f - 2.f * u));
}

/* ---------------- translation ---------------- */
static void glide_at(const Prop *p, f32 u, f32 out[12]) {
    f32 pos[3], q[4];
    for (int a = 0; a < 3; a++) pos[a] = p->p0[a] + (p->p1[a] - p->p0[a]) * u;
    osk_quat_slerp(p->q0, p->q1, u, q);
    osk_m34_from_quat(q, pos, p->scale, out);
}
static void base_matrix(const Prop *p, const OskCellRef *r, f32 out[12]) {
    f32 pos[3], rot[3];
    if (p->gliding) glide_at(p, p->tt / p->tdur, out);
    else if (w_script_moved(p->form, pos, rot)) w_euler_matrix(pos, rot, p->scale, out); /* a MoveTo, or a save's */
    else if (p->held) glide_at(p, 1.f, out);
    else memcpy(out, r->world, 12 * sizeof out[0]);
}
int osk_world_ref_translate_to(u32 ref_id, const f32 pos[3], const f32 rot[3], f32 speed, f32 rot_speed) {
    for (int a = 0; a < 3; a++)
        if (!(fabsf(pos[a]) < 1e7f) || (rot && !(fabsf(rot[a]) < 1e6f))) return 0;
    Prop *p = prop_get(ref_id);
    const OskCellRef *r = p ? prop_ref(p) : NULL;
    if (!r) return 0;
    f32 from[12], to[12];
    base_matrix(p, r, from);
    if (p->gliding) event(p->form, OSK_PROP_TRANSLATE, OSK_PROP_EV_STOPPED);
    for (int a = 0; a < 3; a++) p->p0[a] = from[a * 4 + 3], p->p1[a] = pos[a];
    osk_m34_to_quat(from, p->scale, p->q0);
    if (rot) {
        w_euler_matrix(pos, rot, 1.f, to);
        osk_m34_to_quat(to, 1.f, p->q1);
    } else {
        memcpy(p->q1, p->q0, sizeof p->q1);
    }
    const f32 d[3] = {p->p1[0] - p->p0[0], p->p1[1] - p->p0[1], p->p1[2] - p->p0[2]};
    const f32 way = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]), turn = osk_quat_angle(p->q0, p->q1);
    f32 s = speed > 0.f ? way / speed : 0.f;
    if (speed > 0.f && rot_speed > 0.f && turn / rot_speed > s) s = turn / rot_speed;
    p->tdur = s > 1e-4f ? s : 1e-4f;
    p->tt = s > 1e-4f ? 0.f : p->tdur;
    p->gliding = p->held = 1;
    p->stamp = P.tick;
    kids_in(p, 0);
    return 1;
}
int osk_world_ref_stop_translation(u32 ref_id) {
    Prop *p = prop_find(ref_id);
    if (!p || !p->gliding) return 0;
    f32 m[12];
    glide_at(p, p->tt / p->tdur, m);
    for (int a = 0; a < 3; a++) p->p1[a] = m[a * 4 + 3];
    osk_m34_to_quat(m, p->scale, p->q1);
    p->gliding = 0;
    event(p->form, OSK_PROP_TRANSLATE, OSK_PROP_EV_STOPPED);
    return 1;
}

/* ---------------- a step ---------------- */
/* Transform of the whole mesh on top of `base`; 1 = not the identity. */
static int whole_pose(const Prop *p, f32 m[12]) {
    const OskPropTrack *t = whole_track(p);
    if (t) return track_now(p, t, 0, m);
    if (p->clip || !p->fitted) return 0;
    return osk_prop_motion_at(&p->motion, p->v, m);
}
static int tracks_posed(const Prop *p) {
    u32 n;
    const OskPropTrack *t = prop_tracks(p, &n);
    f32 m[12];
    for (u32 i = 0; i < n; i++)
        if (t[i].flags & OSK_PROP_TRACK_LIT || track_now(p, t, i, m)) return 1;
    return 0;
}
static int passable(const Prop *p) { /* a door that stands open, or swings: one walks through its leaf */
    const OskPropTrack *t = whole_track(p);
    return t ? (t->flags & OSK_PROP_TRACK_PASSABLE) != 0 : !p->clip && p->fitted && p->motion.cls == OSK_PROP_HINGE && p->v != 0.f;
}
static u32 solid_parts(const Prop *p, int pose, OskWorldPropPart *out) {
    u32 n, k = 0;
    const OskPropTrack *t = prop_tracks(p, &n);
    if (p->off) return 0;
    if (!pose || !n || whole_track(p)) {
        const u64 mesh = !p->swap ? p->mesh : p->swap_flags & OSK_PROP_MESHF_SOLID ? p->swap_mesh : 0;
        if (!mesh || (pose && passable(p))) return 0;
        out[0].mesh = mesh;
        memcpy(out[0].world, p->world, sizeof out[0].world);
        return 1;
    }
    for (u32 i = 0; i < n; i++) {
        f32 m[12];
        if (t[i].flags & OSK_PROP_TRACK_PASSABLE || track_now(p, t, i, m) < 0) continue;
        out[k].mesh = track_mesh(&t[i]);
        osk_m34_mul(p->base, m, out[k++].world);
    }
    return k;
}
/* On from where it stands by itself to where the thing it hangs on has taken it: as far as that is from its placement. */
static void host_move(const Prop *p, f32 m[12]) {
    const Prop *h = prop_find(p->host);
    const OskCellRef *r = h ? prop_ref(h) : NULL;
    if (!r || !h->posed || !memcmp(h->world, r->world, sizeof h->world)) return;
    f32 d[12];
    const f32 k = 1.f / (h->scale * h->scale);
    for (int a = 0; a < 3; a++) {
        for (int b = 0; b < 3; b++)
            d[a * 4 + b] = (h->world[a * 4] * r->world[b * 4] + h->world[a * 4 + 1] * r->world[b * 4 + 1] + h->world[a * 4 + 2] * r->world[b * 4 + 2]) * k;
        d[a * 4 + 3] = h->world[a * 4 + 3] - (d[a * 4] * r->world[3] + d[a * 4 + 1] * r->world[7] + d[a * 4 + 2] * r->world[11]);
    }
    osk_m34_mul(d, m, m);
}
/* Where it is now, whether world.c still draws the placement, and what one bumps into. */
static void prop_pose(Prop *p) {
    const OskCellRef *r = prop_ref(p);
    if (!r) return;
    f32 base[12], m[12];
    base_matrix(p, r, base);
    if (p->host) host_move(p, base);
    const int off = we_ref_off(p->cell, p->ref), whole = whole_pose(p, m), pose = whole || (p->seq && tracks_posed(p));
    const int away = memcmp(base, r->world, sizeof base) != 0;
    if (memcmp(base, p->base, sizeof base) || off != p->off) p->col_todo = 1;
    if (p->playing || pose != (p->posed == 2)) p->col_todo = 1;
    memcpy(p->base, base, sizeof base);
    if (whole) osk_m34_mul(base, m, p->world);
    else memcpy(p->world, base, sizeof base);
    p->off = (u8)off;
    p->posed = (u8)(pose ? 2 : away || p->swap || (p->comes && p->seq)); /* 2: by an animation, 1: elsewhere only (or drawn with another model, or not all of it) */
    if (p->posed && !p->hidden) p->hidden = (u8)w_ref_set_prop(p->cell, p->ref, 1);
    if (!p->posed && p->hidden) w_ref_set_prop(p->cell, p->ref, 0), p->hidden = 0;
    if (!p->posed && !p->playing) parts_out(p);
    if (p->prev && set_ready(p->parts)) set_out(&p->prev);
    if (!H.has_col || !H.col.place) return;
    if (!p->posed) {
        if (p->col_in) col_release(p, !p->off);
        return;
    }
    if (!p->col_todo) return;
    OskWorldPropPart parts[OSK_PROP_TRACKS];
    const u32 n = solid_parts(p, pose, parts);
    if (p->col_in && !n && !p->col_n) { /* nothing was in, nothing is */
        p->col_todo = 0;
        return;
    }
    if (!H.col.place(H.col.user, (u32)(p - P.e), p->cell, p->ref, parts, n)) return;
    p->col_in = 1;
    p->col_n = (u8)n;
    p->col_todo = 0;
}
static void hung_pose(Prop *p, int depth) { /* after what it hangs on */
    Prop *h = p->hung && depth < 4 ? prop_find(p->host) : NULL;
    if (h) hung_pose(h, depth + 1);
    if (p->hung && p->cell) prop_pose(p);
    p->hung = 0;
}
void wp_update(f32 dt) {
    u32 hung = 0;
    P.tick++;
    grave_run(0);
    for (u32 i = 0; i < P.n; i++) {
        Prop *p = &P.e[i];
        if (!p->form) continue;
        if (p->stamp != P.tick) { /* what is due at once comes while the game stands still (a load), too */
            if (p->gliding && (dt > 0.f || p->tt >= p->tdur)) {
                p->tt += dt;
                if (p->tt >= p->tdur) {
                    p->gliding = 0;
                    event(p->form, OSK_PROP_TRANSLATE, OSK_PROP_EV_ARRIVED);
                }
            }
            if (p->playing && (dt > 0.f || (!p->looping && p->t >= p->dur))) {
                anim_step(p, dt);
                if (!p->playing) p->col_todo = 1;
            }
            if (p->mix != p->mix_to) p->mix = p->mix < p->mix_to ? fminf(p->mix + dt, p->mix_to) : fmaxf(p->mix - dt, p->mix_to);
        }
        if (p->host) p->hung = 1, hung++;
        else if (p->cell) prop_pose(p);
        for (u32 k = P.qn; k && event_pop(); k--) {} /* with everything in its place; may start, stop or clear any */
    }
    for (u32 i = 0; hung && i < P.n; i++) if (P.e[i].hung) hung_pose(&P.e[i], 0);
    for (u32 k = P.qn; k && event_pop(); k--) {} /* of references that went with their cell */
}

/* ---------------- cells ---------------- */
void wp_cell_event(const OskWorldCell *c, int ready) {
    if (!ready) {
        for (u32 i = 0; i < P.n; i++) {
            Prop *p = &P.e[i];
            if (!p->form || p->cell != c->id) continue;
            if (p->gliding) p->gliding = 0, event(p->form, OSK_PROP_TRANSLATE, OSK_PROP_EV_ARRIVED);
            if (p->playing && !p->looping) anim_end(p);
            col_release(p, 0);
            prop_unbind(p);
        }
        return;
    }
    u32 want[32] = {0}, any = 0; /* the forms of entries whose cell is away */
    for (u32 i = 0; i < P.n; i++)
        if (P.e[i].form && !P.e[i].cell) want[P.e[i].form >> 5 & 31u] |= 1u << (P.e[i].form & 31u), any++;
    for (u32 k = 0; any && k < c->ref_count; k++) {
        const u32 f = c->refs[k].form_id;
        if (!f || !(want[f >> 5 & 31u] >> (f & 31u) & 1u)) continue;
        Prop *p = prop_find(f);
        if (!p || p->cell) continue;
        prop_bind(p, c->id, k);
        any--;
    }
    for (u32 i = 0; H.natt && i < P.n; i++) /* (what came back moved, or moves) */
        if (P.e[i].form && P.e[i].cell == c->id && !P.e[i].host && !at_rest(&P.e[i])) kids_in(&P.e[i], 0);
}
void osk_world_prop_clear(u32 ref_id) {
    Prop *p = prop_find(ref_id);
    if (p) prop_free(p);
}
void osk_world_prop_clear_all(void) {
    for (u32 i = 0; i < OSK_WORLD_PROPS; i++)
        if (P.e[i].form) prop_free(&P.e[i]);
    P.qn = 0;
}
void wp_shutdown(void) { /* after osk_world_close */
    osk_world_prop_clear_all();
    grave_run(1);
    memset(&P, 0, sizeof P);
}

/* ---------------- draws ---------------- */
static void draw_add(u32 flip, const Prop *p, OskResMesh mesh, const f32 world[12], const f32 sphere[4], int part, f32 clock) {
    if (P.ndraw == MATRICES || !mesh) return;
    f32 *m = P.m[flip & 1u][P.ndraw];
    WpDraw *d = &P.draw[P.ndraw++];
    memcpy(m, world, 12 * sizeof m[0]);
    d->mesh = mesh;
    d->world = m;
    memcpy(d->sphere, sphere, sizeof d->sphere);
    d->form = p->form;
    d->look = p->look;
    d->ref_flags = p->ref_flags;
    d->part = (u8)part;
    d->clock = clock;
    d->fade = 0;
}
static void whole_sphere(const Prop *p, const OskCellRef *r, f32 o[4]) { /* the placement's, carried along */
    const f32 d[3] = {r->sphere[0] - r->world[3], r->sphere[1] - r->world[7], r->sphere[2] - r->world[11]}, k = 1.f / (p->scale * p->scale);
    f32 c[3];
    for (int a = 0; a < 3; a++) c[a] = (r->world[a] * d[0] + r->world[4 + a] * d[1] + r->world[8 + a] * d[2]) * k;
    osk_m34_point(p->world, c, o);
    o[3] = r->sphere[3];
}
/* Its parts are not in memory yet, and the whole mesh has one that is not to be seen now (the claw in a puzzle door): it comes in
 * a moment later than the rest of its cell. */
static int parts_wait(const Prop *p) {
    u32 n;
    const OskPropTrack *t = p->posed == 2 && p->parts && !p->swap && !set_ready(p->parts) ? prop_tracks(p, &n) : NULL;
    f32 m[12];
    for (u32 i = 0; t && i < n; i++) if (osk_prop_anim_sample(p->clip, &t[i], p->t, m) < 0) return 1;
    return 0;
}
u32 wp_build(u32 flip, const WpDraw **out) {
    P.ndraw = 0;
    for (u32 i = 0; i < P.n; i++) {
        const Prop *p = &P.e[i];
        const OskCellRef *r = p->form && p->posed && p->hidden && !p->off ? prop_ref(p) : NULL;
        if (!r || w_door_shown(p->form)) continue;
        const f32 seen = comes_seen(p);
        if (seen <= 0.f) continue;
        const u32 first = P.ndraw;
        f32 s[4];
        int parts = p->posed == 2 && p->parts;
        if (parts) { /* all of them at once; until then as it was: the parts of the last sequence, or the mesh */
            const int last = !set_ready(p->parts);
            const u8 set = last ? p->prev : p->parts;
            const OskPropSeq *seq = last ? p->prev_seq : p->seq;
            const f32 at = last ? p->prev_t : p->t;
            parts = seq && set_ready(set);
            const OskPropTrack *t = parts ? osk_prop_anim_tracks(p->clip, seq) : NULL;
            for (u32 k = 0; parts && k < seq->track_count && k < P.pt[set - 1u].n; k++) {
                f32 m[12];
                if ((last ? osk_prop_anim_sample(p->clip, &t[k], at, m) : track_now(p, t, k, m)) < 0) continue;
                osk_m34_mul(p->base, m, m);
                osk_m34_point(m, t[k].sphere, s);
                s[3] = t[k].sphere[3] * p->scale;
                draw_add(flip, p, P.pt[set - 1u].mesh[k], m, s, 1, t[k].flags & OSK_PROP_TRACK_LIT ? at : -1.f);
            }
        }
        if (seen < 1.f) for (u32 k = first; k < P.ndraw; k++) P.draw[k].fade = (u8)(1.f + seen * 253.f);
        if (parts || parts_wait(p)) continue;
        whole_sphere(p, r, s);
        if (p->swap) { /* another model: its own bounds once it has come in */
            f32 mn[3], mx[3];
            if (p->swap_res && osk_res_mesh_bounds(p->swap_res, mn, mx)) {
                const f32 c[3] = {(mn[0] + mx[0]) * .5f, (mn[1] + mx[1]) * .5f, (mn[2] + mx[2]) * .5f};
                const f32 e[3] = {mx[0] - c[0], mx[1] - c[1], mx[2] - c[2]};
                osk_m34_point(p->world, c, s);
                s[3] = sqrtf(e[0] * e[0] + e[1] * e[1] + e[2] * e[2]) * p->scale;
            }
            if (p->swap_res) osk_res_touch(p->swap_res, 1.0f);
            draw_add(flip, p, p->swap_res, p->world, s, 1, -1.f);
            continue;
        }
        draw_add(flip, p, w_ref_mesh(p->cell, p->ref), p->world, s, 0, -1.f);
        if (seen < 1.f && P.ndraw > first) P.draw[P.ndraw - 1u].fade = (u8)(1.f + seen * 253.f);
    }
    *out = P.draw;
    return P.ndraw;
}
u32 wp_draws(const WpDraw **out) {
    *out = P.draw;
    return P.ndraw;
}
u32 osk_world_prop_clocks(OskWorldPropClock *out, u32 max) {
    u32 n = 0;
    for (u32 i = 0; i < P.ndraw && n < max; i++)
        if (P.draw[i].clock >= 0.f) out[n].mesh = osk_res_mesh_gpu(P.draw[i].mesh), out[n].seconds = P.draw[i].clock, n += out[n].mesh != 0;
    return n;
}
int wp_draws_form(u32 form) {
    const Prop *p = P.n ? prop_find(form) : NULL;
    return p && p->cell && p->hidden;
}

/* ---------------- another model ---------------- */
int osk_world_ref_set_mesh(u32 ref_id, u64 mesh_key, u32 flags) {
    if (!ref_id) return 0;
    Prop *p = prop_get(ref_id);
    if (!p) p = prop_find(ref_id);
    if (!p && !(p = prop_new(ref_id))) return 0; /* its cell is away: it takes it when the cell comes */
    flags &= OSK_PROP_MESHF_SOLID;
    if (p->swap && p->swap_mesh == mesh_key && p->swap_flags == flags) return 1;
    if (p->cell) swap_out(p);
    p->swap = 1, p->swap_mesh = mesh_key, p->swap_flags = (u8)flags;
    if (p->cell) {
        swap_in(p);
        w_ref_unbatch(p->cell, p->ref);
    }
    p->col_todo = 1;
    p->stamp = P.tick;
    return 1;
}
int osk_world_ref_restore_mesh(u32 ref_id) {
    Prop *p = prop_find(ref_id);
    if (!p || !p->swap) return 0;
    swap_out(p);
    p->swap = 0, p->swap_mesh = 0, p->swap_flags = 0;
    p->col_todo = 1;
    if (!p->cell && at_rest(p) && !p->held && p->v == 0.f && p->source != OSK_PROP_PLAY_TRACK) prop_free(p); /* nothing else to keep */
    return 1;
}
int osk_world_ref_mesh(u32 ref_id, u64 *mesh_key, u32 *flags) {
    const Prop *p = prop_find(ref_id);
    const int on = p && p->swap;
    if (mesh_key) *mesh_key = on ? p->swap_mesh : 0;
    if (flags) *flags = on ? p->swap_flags : 0;
    return on;
}
u32 osk_world_ref_mesh_swaps(OskWorldMeshSwap *out, u32 max) {
    u32 n = 0;
    for (u32 i = 0; i < P.n; i++) {
        if (!P.e[i].form || !P.e[i].swap) continue;
        if (out && n < max) out[n].ref_id = P.e[i].form, out[n].flags = P.e[i].swap_flags, out[n].mesh = P.e[i].swap_mesh;
        n++;
    }
    return n;
}

/* ---------------- queries ---------------- */
int osk_world_prop_state(u32 ref_id, OskWorldPropState *o) {
    const Prop *p = prop_find(ref_id);
    if (!p) return 0;
    o->anim = p->anim;
    o->time = p->t;
    o->duration = p->dur;
    o->value = p->v;
    o->source = p->source;
    o->animating = p->playing;
    o->translating = p->gliding;
    o->moved = p->cell ? p->posed != 0 : p->held || p->v != 0.f || p->source == OSK_PROP_PLAY_TRACK;
    o->owns_collision = p->col_in;
    o->last = p->seq && p->seq->flags & OSK_PROP_SEQ_LAST;
    return 1;
}
int osk_world_ref_matrix(u32 ref_id, f32 out[12]) {
    const Prop *p = prop_find(ref_id);
    if (p && p->cell) {
        memcpy(out, p->world, sizeof p->world);
        return 1;
    }
    u32 cell, ref;
    if (!ref_id || !w_ref_find(ref_id, &cell, &ref)) return 0;
    f32 pos[3], rot[3];
    const OskCellRef *r = &osk_world_cell(cell)->refs[ref];
    if (w_script_moved(ref_id, pos, rot)) w_euler_matrix(pos, rot, r->scale > 0.f ? r->scale : 1.f, out);
    else memcpy(out, r->world, sizeof r->world);
    return 1;
}
int osk_world_ref_bounds(u32 cell_id, u32 ref_index, f32 mn[3], f32 mx[3]) {
    const OskResMesh h = w_ref_mesh(cell_id, ref_index);
    if (!h || !osk_res_mesh_bounds(h, mn, mx)) return 0;
    return mx[0] > mn[0] || mx[1] > mn[1] || mx[2] > mn[2];
}
int w_moved_to(u32 form, f32 pos[3]) {
    const Prop *p = prop_find(form);
    f32 rot[3];
    if (!p || !p->cell) return w_script_moved(form, pos, rot);
    for (int k = 0; k < 3; k++) pos[k] = p->world[4 * k + 3];
    return 1;
}
u64 osk_world_ref_model(u32 ref_id) {
    u32 cell, ref;
    if (!ref_id || !w_ref_find(ref_id, &cell, &ref)) return 0;
    const OskWorldCell *c = osk_world_cell(cell);
    return c->refs[ref].mesh_index < c->mesh_count ? c->mesh_keys[c->refs[ref].mesh_index] : 0;
}
static const Prop *prop_at(u32 cell, u32 ref) {
    for (u32 i = 0; i < P.n; i++)
        if (P.e[i].form && P.e[i].cell == cell && P.e[i].ref == ref) return &P.e[i];
    return NULL;
}
int osk_world_prop_owns_collision(u32 cell_id, u32 ref_index) {
    const Prop *p = cell_id ? prop_at(cell_id, ref_index) : NULL;
    return p && p->col_in;
}
int wp_moved(u32 cell_id, u32 ref_index, f32 world[12], int *whole, int *solid) {
    const Prop *p = prop_at(cell_id, ref_index);
    if (!p || !p->posed) return 0;
    memcpy(world, p->world, sizeof p->world);
    *whole = !(p->posed == 2 && p->seq && p->seq->track_count && !whole_track(p));
    *solid = !p->col_in || p->col_n;
    return 1;
}
u32 wp_moved_parts(u32 cell_id, u32 ref_index, OskWorldPropPart *out, f32 (*sphere)[4], u32 max) {
    const Prop *p = prop_at(cell_id, ref_index);
    u32 n = 0;
    const OskPropTrack *t = p ? prop_tracks(p, &n) : NULL;
    if (n > max) n = max;
    for (u32 i = 0; i < n; i++) {
        f32 m[12];
        const int gone = osk_prop_anim_sample(p->clip, &t[i], p->t, m) < 0;
        osk_m34_mul(p->base, m, out[i].world);
        out[i].mesh = gone || t[i].flags & OSK_PROP_TRACK_PASSABLE ? 0 : track_mesh(&t[i]);
        osk_m34_point(out[i].world, t[i].sphere, sphere[i]);
        sphere[i][3] = gone ? -1.f : t[i].sphere[3] * p->scale;
    }
    return n;
}
u32 wp_moved_list(u32 (*cr)[2], u32 max) {
    u32 n = 0;
    for (u32 i = 0; i < P.n && n < max; i++)
        if (P.e[i].form && P.e[i].cell && P.e[i].hidden) cr[n][0] = P.e[i].cell, cr[n++][1] = P.e[i].ref;
    return n;
}
