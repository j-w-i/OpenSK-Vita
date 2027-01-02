/* World items: pickable ref index of the loaded cells, taken set, activation picking, dropped items and the WITM
 * save blob (see inventory.h). Agent I1. */
#include "inventory/inventory.h"
#include "inventory/inv_internal.h"

#include <osk/world.h>

#include <math.h>
#include <string.h>

#include "core/log.h"
#include "core/profile.h"
#include "world/world.h"

typedef struct IndexEnt {
    u32 cell_id;
    u32 ref, base;
    u16 ref_index;
    u8 type;          /* OSK_WTARGET_ITEM / CONTAINER */
    u8 kind;
    f32 sphere[4];
} IndexEnt;           /* 36 B */

enum { CHANGES = 16 };
static struct {
    IndexEnt idx[OSK_WITEMS_INDEX_MAX];
    u32 nidx;
    u32 taken[OSK_WITEMS_TAKEN_MAX]; /* sorted */
    u8 stands[OSK_WITEMS_TAKEN_MAX]; /* per taken ref: a plant, still there without its crop (not saved: from the index) */
    u32 ntaken;
    u32 revision;
    u32 change[CHANGES], change_rev[CHANGES]; /* which reference each of the last revisions was about */
    OskDroppedItem drop[OSK_WITEMS_DROPPED_MAX];
    u32 drop_serial[OSK_WITEMS_DROPPED_MAX]; /* bumped by each drop into the pile (not saved) */
    u16 drop_x[OSK_WITEMS_DROPPED_MAX];      /* extra data entry of the pile, 0 = none */
    struct { u32 ref, form; u16 flags, xid; } put[OSK_WITEMS_PUT_MAX]; /* what a reference is that a script made of the player's (ref 0 = free) */
    u32 put_next;
    u32 space_world, space_cell;
    f32 player_pos[3], player_heading;
    OskWitemsStats st;
} W;

static void free_drop(u32 i) {
    inv_xd_free(W.drop_x[i]);
    W.drop_x[i] = 0;
    memset(&W.drop[i], 0, sizeof W.drop[i]);
}

/* ---- things of the player's that a script put into the world */
static void free_put(u32 i) {
    inv_xd_free(W.put[i].xid);
    memset(&W.put[i], 0, sizeof W.put[i]);
}
static int put_of(u32 ref) {
    for (u32 i = 0; ref && i < OSK_WITEMS_PUT_MAX; i++) if (W.put[i].ref == ref) return (int)i;
    return -1;
}
u32 osk_witems_put_form(u32 ref) { const int i = put_of(ref); return i < 0 ? 0 : W.put[i].form; }
int osk_witems_put_ref(u32 ref, u32 item) {
    OskInventory *inv = osk_inv_player();
    int at = -1, worn = 0;
    for (u32 i = 0; i < inv->n; i++) { /* the one he holds or wears */
        const OskInvStack *s = &inv->s[i];
        if (s->form != item && osk_item_base(s->form) != item) continue;
        const int w = (s->flags & (OSK_INVF_EQUIP_R | OSK_INVF_EQUIP_L)) != 0;
        if (at < 0 || w > worn) at = (int)i, worn = w;
    }
    if (!ref || at < 0) return 0;
    const OskInvStack s = inv->s[at];
    const u16 flags = (u16)(s.flags & OSK_INVF_STOLEN), xid = (u16)inv_xd_clone(inv_xid(&s));
    if (osk_inv_remove_at(inv, (u32)at, 1) != 1) { inv_xd_free(xid); return 0; }
    if (s.form == item && !flags && !xid) return 1; /* like any other */
    u32 i = 0;
    while (i < OSK_WITEMS_PUT_MAX && W.put[i].ref) i++;
    if (i == OSK_WITEMS_PUT_MAX) free_put(i = W.put_next++ % OSK_WITEMS_PUT_MAX); /* (the oldest is a plain one from now on) */
    W.put[i].ref = ref, W.put[i].form = s.form, W.put[i].flags = flags, W.put[i].xid = xid;
    return 1;
}

/* The levelled lists dropped in a save from before issue #29: what each gives lies in its place. */
u32 inv_drops_unlist(void) {
    u32 n = 0;
    for (u32 i = 0; i < OSK_WITEMS_DROPPED_MAX; i++) {
        if (!W.drop[i].used || !inv_is_lvli(W.drop[i].form)) continue;
        const OskDroppedItem was = W.drop[i];
        OskInvStack st[16];
        OskInventory got;
        osk_inv_init(&got, st, 16);
        osk_inv_add(&got, was.form, was.count, 0);
        free_drop(i);
        for (u32 g = 0, k = 0; g < got.n && k < OSK_WITEMS_DROPPED_MAX; k++) {
            if (W.drop[k].used) continue;
            W.drop[k] = was;
            W.drop[k].form = got.s[g].form, W.drop[k].count = got.s[g].count;
            g++;
        }
        n++;
    }
    return n;
}

void osk_witems_reset(void) {
    for (u32 i = 0; i < OSK_WITEMS_DROPPED_MAX; i++) free_drop(i);
    for (u32 i = 0; i < OSK_WITEMS_PUT_MAX; i++) free_put(i);
    u32 nidx = W.nidx;
    static IndexEnt keep[OSK_WITEMS_INDEX_MAX]; /* the index describes loaded cells: survives a reset */
    memcpy(keep, W.idx, sizeof(IndexEnt) * nidx);
    u32 sw = W.space_world, sc = W.space_cell, rev = W.revision;
    f32 pp[3] = {W.player_pos[0], W.player_pos[1], W.player_pos[2]}, ph = W.player_heading;
    memset(&W, 0, sizeof W);
    memcpy(W.idx, keep, sizeof(IndexEnt) * nidx);
    W.nidx = nidx;
    W.space_world = sw, W.space_cell = sc;
    memcpy(W.player_pos, pp, sizeof pp), W.player_heading = ph;
    W.revision = rev + 1;
    inv_loot_reset();
    osk_stand_in_reset();
    inv_merchant_reset();
}

u32 osk_inventory_static_bytes(void) {
    return (u32)(sizeof W + OSK_INV_PLAYER_CAP * sizeof(OskInvStack) +
                 inv_loot_bytes() + inv_xd_bytes() + 512u * (sizeof(OskItemInfo) + 8u));
}

/* ------------------------------------------------------------------ taken set */
static int taken_pos(u32 ref, u32 *pos) {
    u32 lo = 0, hi = W.ntaken;
    while (lo < hi) {
        u32 mid = (lo + hi) >> 1;
        if (W.taken[mid] < ref) lo = mid + 1;
        else hi = mid;
    }
    *pos = lo;
    return lo < W.ntaken && W.taken[lo] == ref;
}

int osk_witems_is_taken(u32 ref) {
    u32 p;
    return ref && taken_pos(ref, &p);
}

int osk_witems_is_gone(u32 ref) {
    u32 p;
    return ref && taken_pos(ref, &p) && !W.stands[p];
}

static void changed(u32 ref) { /* ref 0: of no cell, something dropped */
    W.revision++;
    W.change[W.revision % CHANGES] = ref, W.change_rev[W.revision % CHANGES] = W.revision;
}
u32 osk_witems_changes(u32 since, u32 *refs, u32 max) {
    const u32 n = W.revision - since;
    if (n > max || n > CHANGES) return max + 1u;
    for (u32 k = 0; k < n; k++) {
        const u32 rev = since + 1u + k;
        if (W.change_rev[rev % CHANGES] != rev) return max + 1u;
        refs[k] = W.change[rev % CHANGES];
    }
    return n;
}

/* A loaded ref is a plant that stays: if it was picked, it is not gone. */
static void plant_stands(u32 ref) {
    u32 p;
    if (!taken_pos(ref, &p) || W.stands[p]) return;
    W.stands[p] = 1;
    changed(ref); /* the world may have hidden it already */
}
void osk_witems_stands(u32 ref) { plant_stands(ref); }
static void index_stands(u32 ref) { /* 0 = every plant of the index */
    for (u32 i = 0; i < W.nidx; i++)
        if (W.idx[i].type == OSK_WTARGET_USE && W.idx[i].kind == OSK_WUSE_PLANT && (!ref || W.idx[i].ref == ref)) plant_stands(W.idx[i].ref);
}

void osk_witems_set_taken(u32 ref, int taken) {
    u32 p;
    int have = taken_pos(ref, &p);
    if (taken && !have) {
        if (W.ntaken >= OSK_WITEMS_TAKEN_MAX) {
            static u32 told;
            if (!told++) OSK_LOGW("items: taken-ref set full (%u)", OSK_WITEMS_TAKEN_MAX);
            return;
        }
        memmove(&W.taken[p + 1], &W.taken[p], (W.ntaken - p) * 4u);
        memmove(&W.stands[p + 1], &W.stands[p], W.ntaken - p);
        W.taken[p] = ref;
        W.stands[p] = 0;
        W.ntaken++;
        changed(ref);
        index_stands(ref);
    } else if (!taken && have) {
        memmove(&W.taken[p], &W.taken[p + 1], (W.ntaken - p - 1) * 4u);
        memmove(&W.stands[p], &W.stands[p + 1], W.ntaken - p - 1);
        W.ntaken--;
        changed(ref);
    }
}

u32 osk_witems_taken_count(void) { return W.ntaken; }
u32 osk_witems_revision(void) { return W.revision; }

/* ------------------------------------------------------------------ index */
static u8 (*s_use_fn)(u32 base);
void osk_witems_set_use_fn(u8 (*fn)(u32 base)) { s_use_fn = fn; }

static int (*s_box_fn)(u32 cell_id, u32 ref_index, u32 ref, f32 mn[3], f32 mx[3], f32 world[12]);
void osk_witems_set_box_fn(int (*fn)(u32, u32, u32, f32 *, f32 *, f32 *)) { s_box_fn = fn; }

int osk_witems_ref_candidate(const OskCellRef *r) {
    if (r->flags & OSK_REFF_MARKER) return 0;
    if (osk_items_kind(r->base_form_id) != OSK_ITEM_NONE) return OSK_WORLD_CAND_ITEM;
    return s_use_fn && s_use_fn(r->base_form_id) == OSK_WUSE_PICKUP ? OSK_WORLD_CAND_REF : 0;
}

void osk_witems_cell_event(int ready, const OskWorldCell *c) {
    if (!c) return;
    u64 t0 = osk_time_us();
    u32 w = 0;
    for (u32 i = 0; i < W.nidx; i++) /* drop the cell's entries (also on READY: the id may be reused) */
        if (W.idx[i].cell_id != c->id) W.idx[w++] = W.idx[i];
    W.nidx = w;
    if (ready) {
        struct { u32 base; u8 type, kind; } memo[128];
        memset(memo, 0, sizeof memo);
        for (u32 i = 0; i < c->ref_count && i < 0xFFFFu; i++) {
            const OskCellRef *r = &c->refs[i];
            if ((r->flags & OSK_REFF_MARKER) || !(r->sphere[3] > 0.f)) continue;
            u8 type = 0, kind = 0;
            const u32 bf = r->base_form_id;
            if (r->flags & OSK_REFF_CONTAINER) {
                type = OSK_WTARGET_CONTAINER;
            } else if (bf) {
                const u32 slot = (bf * 2654435761u) >> 25;
                if (memo[slot].base == bf) {
                    type = memo[slot].type;
                    kind = memo[slot].kind;
                } else {
                    if (osk_items_is_container(bf)) type = OSK_WTARGET_CONTAINER;
                    else if ((kind = osk_items_kind(bf)) != OSK_ITEM_NONE) type = OSK_WTARGET_ITEM;
                    else if (s_use_fn && (kind = s_use_fn(bf)) != 0) type = OSK_WTARGET_USE;
                    memo[slot].base = bf;
                    memo[slot].type = type;
                    memo[slot].kind = kind;
                }
            }
            if (!type) continue;
            if (W.nidx >= OSK_WITEMS_INDEX_MAX) { W.st.index_overflow++; continue; }
            IndexEnt *e = &W.idx[W.nidx++];
            e->cell_id = c->id;
            e->ref = r->form_id;
            e->base = r->base_form_id;
            e->ref_index = (u16)i;
            e->type = type;
            e->kind = kind;
            memcpy(e->sphere, r->sphere, sizeof e->sphere);
            if (type == OSK_WTARGET_USE && kind == OSK_WUSE_PLANT) plant_stands(e->ref);
        }
    }
    W.st.indexed = W.nidx;
    W.st.last_index_us = (u32)(osk_time_us() - t0);
}

/* A stand-in's model is in: the sphere it really has. */
void osk_witems_ref_sphere(u32 cell_id, u32 ref_index, const f32 sphere[4]) {
    for (u32 i = 0; i < W.nidx; i++)
        if (W.idx[i].cell_id == cell_id && W.idx[i].ref_index == ref_index) {
            memcpy(W.idx[i].sphere, sphere, 16);
            return;
        }
}

/* The physics moved a ref: its pick sphere goes along (until the cell is indexed again). */
void osk_witems_move_ref(u32 cell_id, u32 ref_index, const f32 c[3]) {
    for (u32 i = 0; i < W.nidx; i++)
        if (W.idx[i].cell_id == cell_id && W.idx[i].ref_index == ref_index) {
            memcpy(W.idx[i].sphere, c, 12);
            return;
        }
}

/* ------------------------------------------------------------------ picking */
void osk_witems_set_player(const f32 pos[3], f32 heading, u32 world, u32 cell) {
    memcpy(W.player_pos, pos, sizeof W.player_pos);
    W.player_heading = heading;
    W.space_world = world;
    W.space_cell = cell;
}

/* Ray (unit dir) vs sphere: distance along the ray to the closest approach if the ray passes within r. */
static int ray_sphere(const f32 o[3], const f32 d[3], const f32 c[3], f32 r, f32 *t_out, f32 *miss_out) {
    f32 v[3] = {c[0] - o[0], c[1] - o[1], c[2] - o[2]};
    f32 t = v[0] * d[0] + v[1] * d[1] + v[2] * d[2];
    if (t < -r) return 0;
    f32 p[3] = {o[0] + d[0] * t - c[0], o[1] + d[1] * t - c[1], o[2] + d[2] * t - c[2]};
    f32 m2 = p[0] * p[0] + p[1] * p[1] + p[2] * p[2];
    if (m2 > r * r) return 0;
    *t_out = t;
    *miss_out = sqrtf(m2) / (r > 1e-3f ? r : 1e-3f);
    return 1;
}

/* Furniture: what small things lie in, on or in front of. */
static int big_target(u32 type, u8 kind) {
    return type == OSK_WTARGET_CONTAINER || (type == OSK_WTARGET_USE && (kind == OSK_WUSE_BED || kind == OSK_WUSE_BENCH));
}
/* The crosshair is on the thing itself, not just within the forgiving radius the ray is tested with: `off` = how far the
 * ray passes its centre. Long things (a bow's sphere) count near their middle only. */
static int crosshair_on(f32 off, f32 radius) { return off <= (radius < 8.f ? 8.f : radius > 16.f ? 16.f : radius); }

/* What the ray goes into (its box, a little larger: a fork is thin). */
#define PICK_BOX 2.f
#define PICK_BOXES 24u
typedef struct PickBox { OskWorldItemTarget t; f32 at, volume, mn[3], mx[3], inv[9], pos[3], mid[3], sphere[4]; int big; } PickBox;
static void into_box(const PickBox *b, const f32 p[3], f32 out[3]) { /* world -> object */
    const f32 d[3] = {p[0] - b->pos[0], p[1] - b->pos[1], p[2] - b->pos[2]};
    for (int k = 0; k < 3; k++) out[k] = b->inv[3 * k] * d[0] + b->inv[3 * k + 1] * d[1] + b->inv[3 * k + 2] * d[2];
}
static int pick_box(const IndexEnt *e, const f32 eye[3], const f32 dir[3], PickBox *b) {
    f32 m[12];
    if (!s_box_fn || !s_box_fn(e->cell_id, e->ref_index, e->ref, b->mn, b->mx, m)) return 0;
    const f32 s2 = m[0] * m[0] + m[4] * m[4] + m[8] * m[8]; /* a turn and one scale */
    if (!(s2 > 1e-6f)) return 0;
    const f32 grow = PICK_BOX / sqrtf(s2), far_eye[3] = {eye[0] + dir[0], eye[1] + dir[1], eye[2] + dir[2]};
    b->volume = s2 * sqrtf(s2);
    for (int k = 0; k < 3; k++) {
        b->pos[k] = m[4 * k + 3];
        for (int j = 0; j < 3; j++) b->inv[3 * k + j] = m[4 * j + k] / s2;
        b->volume *= b->mx[k] - b->mn[k] + 2.f * grow;
    }
    f32 o[3], q[3], t0 = 0.f, t1 = 1e9f;
    into_box(b, eye, o), into_box(b, far_eye, q);
    for (int k = 0; k < 3; k++) {
        const f32 d = q[k] - o[k], lo = b->mn[k] - grow, hi = b->mx[k] + grow;
        b->mid[k] = m[4 * k] * 0.5f * (b->mn[0] + b->mx[0]) + m[4 * k + 1] * 0.5f * (b->mn[1] + b->mx[1]) + m[4 * k + 2] * 0.5f * (b->mn[2] + b->mx[2]) + b->pos[k];
        if (fabsf(d) < 1e-7f) {
            if (o[k] < lo || o[k] > hi) return 0;
            continue;
        }
        const f32 a = (lo - o[k]) / d, z = (hi - o[k]) / d;
        t0 = fmaxf(t0, fminf(a, z)), t1 = fminf(t1, fmaxf(a, z));
        if (t0 > t1) return 0;
    }
    b->at = t0;
    return 1;
}
static int lies_in(const PickBox *what, const PickBox *in) { /* or on it */
    f32 p[3];
    into_box(in, what->mid, p);
    for (int k = 0; k < 3; k++)
        if (p[k] < in->mn[k] - 4.f || p[k] > in->mx[k] + 4.f) return 0;
    return what->volume < in->volume;
}
/* The first box on the ray, or what lies in that: the cup on a tray, the apple in a basket. */
static const PickBox *first_box(const PickBox *b, u32 n) {
    const PickBox *r = NULL;
    for (u32 i = 0; i < n; i++)
        if (!r || b[i].at < r->at) r = &b[i];
    for (u32 pass = 0; r && pass < 4; pass++) {
        const PickBox *in = NULL;
        for (u32 i = 0; i < n; i++)
            if (&b[i] != r && lies_in(&b[i], r) && (!in || b[i].at < in->at)) in = &b[i];
        if (!in) break;
        r = in;
    }
    return r;
}

int osk_witems_pick(const f32 eye[3], const f32 dir[3], f32 reach, f32 occluder, OskWorldItemTarget *out) {
    u64 t0 = osk_time_us();
    memset(out, 0, sizeof *out);
    f32 best = 1e30f, best_on = 1e30f;
    OskWorldItemTarget on; /* the best small thing right under the crosshair */
    f32 in[4] = {0};       /* the sphere of the furniture in *out */
    PickBox box[PICK_BOXES];
    u32 boxes = 0;
    memset(&on, 0, sizeof on);
    W.st.picks++;
    for (u32 i = 0; i < W.nidx; i++) {
        const IndexEnt *e = &W.idx[i];
        if (e->type != OSK_WTARGET_CONTAINER && osk_witems_is_taken(e->ref)) continue; /* taken, or a plant already picked */
        W.st.pick_tests++;
        /* small items get a forgiving radius; big containers are capped so the aim matters */
        f32 r = e->sphere[3];
        if (r < 14.f) r = 14.f;
        if (r > 64.f) r = 64.f;
        f32 t, miss;
        if (!ray_sphere(eye, dir, e->sphere, r, &t, &miss)) continue;
        f32 near_t = t - r * 0.5f;
        /* static collision in front only occludes when it is clearly before the target: hits near the target are
         * its support / container / own collision (items in carts, baskets, on shelves) */
        f32 slack = r * 1.5f > 40.f ? r * 1.5f : 40.f;
        if (near_t > reach || occluder < t - slack) continue;
        if (osk_world_cell(e->cell_id) && !osk_world_ref_enabled(e->cell_id, e->ref_index)) continue; /* script-disabled / enable parent */
        f32 score = t + miss * 24.f; /* prefer what the crosshair is on */
        const int big = big_target(e->type, e->kind), hot = !big && score < best_on && crosshair_on(miss * r, e->sphere[3]);
        const int boxed = boxes < PICK_BOXES && pick_box(e, eye, dir, &box[boxes]) && box[boxes].at <= reach && occluder >= box[boxes].at - 10.f;
        if (score >= best && !hot && !boxed) continue;
        if (e->type == OSK_WTARGET_ITEM && !osk_item_shown(e->base)) continue;
        OskWorldItemTarget c;
        memset(&c, 0, sizeof c);
        c.type = e->type;
        c.ref = e->ref;
        c.base = e->base;
        c.kind = e->kind;
        c.count = osk_placed_count(e->ref);
        c.dist = t;
        c.cell = osk_world_cell(e->cell_id) ? osk_world_cell(e->cell_id)->form_id : 0;
        memcpy(c.pos, e->sphere, sizeof c.pos);
        if (boxed) box[boxes].t = c, box[boxes].big = big, memcpy(box[boxes].sphere, e->sphere, sizeof in), boxes++;
        if (hot) best_on = score, on = c;
        if (score < best) {
            best = score, *out = c;
            if (big) memcpy(in, e->sphere, sizeof in);
        }
    }
    for (u32 i = 0; i < OSK_WITEMS_DROPPED_MAX; i++) {
        const OskDroppedItem *d = &W.drop[i];
        if (!d->used || d->world != W.space_world || d->cell != W.space_cell) continue;
        W.st.pick_tests++;
        f32 c[3] = {d->pos[0], d->pos[1], d->pos[2] + 8.f}, t, miss;
        if (!ray_sphere(eye, dir, c, 20.f, &t, &miss) || t - 10.f > reach || occluder < t - 40.f) continue;
        f32 score = t + miss * 24.f;
        const int hot = score < best_on && crosshair_on(miss * 20.f, 8.f);
        if ((score >= best && !hot) || !osk_item_shown(d->form)) continue; /* (a giant's club lies there, no more) */
        OskWorldItemTarget n;
        memset(&n, 0, sizeof n);
        n.type = OSK_WTARGET_DROPPED;
        n.ref = 0xFF000000u | i;
        n.base = d->form;
        n.kind = osk_items_kind(d->form);
        n.count = d->count;
        n.dist = t;
        memcpy(n.pos, d->pos, sizeof n.pos);
        if (hot && boxes < PICK_BOXES) {
            static const f32 as_is[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
            PickBox *b = &box[boxes++];
            b->t = n, b->big = 0, b->at = fmaxf(0.f, t - 8.f), b->volume = 16.f * 16.f * 16.f;
            memcpy(b->inv, as_is, sizeof as_is), memcpy(b->pos, c, 12), memcpy(b->mid, c, 12);
            for (int k = 0; k < 3; k++) b->mn[k] = -8.f, b->mx[k] = 8.f;
        }
        if (hot) best_on = score, on = n;
        if (score < best) best = score, *out = n;
    }
    const PickBox *first = first_box(box, boxes);
    if (first) {
        *out = first->t;
        if (first->big) memcpy(in, first->sphere, sizeof in);
    }
    /* issue #16: an open cupboard's middle is nearer, or nearer the crosshair, than the potion on its shelf. Behind the
     * furniture is another matter: what is out of it there keeps the score's order. */
    if (on.type != OSK_WTARGET_NONE && big_target(out->type, out->kind)) {
        const f32 d[3] = {on.pos[0] - in[0], on.pos[1] - in[1], on.pos[2] - in[2]};
        if (on.dist <= out->dist || d[0] * d[0] + d[1] * d[1] + d[2] * d[2] <= in[3] * in[3]) *out = on;
    }
    out->met = -1.f;
    for (u32 i = 0; i < boxes; i++)
        if (box[i].t.type == out->type && box[i].t.ref == out->ref) out->met = box[i].at;
    W.st.last_pick_us = (u32)(osk_time_us() - t0);
    return out->type != OSK_WTARGET_NONE;
}

u32 osk_witems_fallen_of(u32 from) {
    for (u32 i = 0; from && i < OSK_WITEMS_DROPPED_MAX; i++)
        if (W.drop[i].used && W.drop[i].from == from) return i + 1u;
    return 0;
}
void osk_witems_fallen_gone(u32 from) {
    for (u32 i; (i = osk_witems_fallen_of(from)) != 0; changed(0)) free_drop(i - 1u);
}
void inv_fallen_sync(u32 from, const OskInventory *inv) { /* the body was gone through */
    const u32 i = osk_witems_fallen_of(from);
    if (i && osk_inv_find(inv, W.drop[i - 1u].form) < 0) osk_witems_fallen_gone(from);
}
#define FALLEN_MAX 48u /* so many lie about: then the farthest is only on its body again */
u32 osk_witems_fallen(u32 from, u32 from_base, u32 form, const f32 pos[3]) {
    u32 at = 0, n = 0, far = 0;
    f32 most = -1.f;
    if (!from || !form) return 0;
    osk_witems_fallen_gone(from);
    for (u32 i = 0; i < OSK_WITEMS_DROPPED_MAX; i++) {
        const OskDroppedItem *d = &W.drop[i];
        if (!d->used) { if (!at) at = i + 1u; continue; }
        if (!d->from) continue;
        const f32 x = d->pos[0] - pos[0], y = d->pos[1] - pos[1], away = d->world != W.space_world || d->cell != W.space_cell ? 1e30f : x * x + y * y;
        n++;
        if (away > most) most = away, far = i + 1u;
    }
    if (far && (!at || n >= FALLEN_MAX)) free_drop(far - 1u), at = far;
    if (!at) return 0;
    OskDroppedItem *d = &W.drop[at - 1u];
    memset(d, 0, sizeof *d);
    d->used = 1, d->form = form, d->count = 1, d->from = from, d->from_base = from_base;
    memcpy(d->pos, pos, sizeof d->pos);
    d->world = W.space_world, d->cell = W.space_cell;
    W.drop_serial[at - 1u]++;
    changed(0);
    return at;
}

s32 osk_witems_take(const OskWorldItemTarget *t) { return osk_witems_take_to(t, osk_inv_player()); }
s32 osk_witems_take_to(const OskWorldItemTarget *t, OskInventory *inv) {
    if (t->type == OSK_WTARGET_ITEM) {
        if (osk_witems_is_taken(t->ref)) return 0;
        const int put = put_of(t->ref);
        if (put >= 0) {
            const s32 n = inv_add_id(inv, W.put[put].form, 1, W.put[put].flags, W.put[put].xid);
            if (n <= 0) return n;
            W.put[put].xid = 0; /* the inventory's now */
            free_put((u32)put);
            osk_witems_set_taken(t->ref, 1);
            return n;
        }
        OskItemExtra x;
        if (t->owned && t->owner) memset(&x, 0, sizeof x), x.has = OSK_XD_OWNER, x.owner = t->owner;
        s32 n = osk_inv_add_extra(inv, t->base, t->count > 0 ? t->count : 1, t->owned ? OSK_INVF_STOLEN : 0,
                                  t->owned && t->owner ? &x : NULL);
        if (n > 0) osk_witems_set_taken(t->ref, 1);
        return n;
    }
    if (t->type == OSK_WTARGET_DROPPED) {
        u32 i = t->ref & 0xFFFFu;
        if (i >= OSK_WITEMS_DROPPED_MAX || !W.drop[i].used) return 0;
        OskDroppedItem *d = &W.drop[i];
        if (d->from) { /* out of its owner's things */
            const u32 from = d->from, form = d->form;
            OskInventory *own = osk_loot_open(from, d->from_base, OSK_CONT_KIND_CORPSE);
            const int at = own ? osk_inv_find(own, form) : -1;
            const s32 n = at >= 0 ? osk_inv_transfer(own, (u32)at, 1, inv, 0) : osk_inv_add(inv, form, 1, 0);
            if (n > 0) osk_witems_fallen_gone(from), osk_loot_touch(from);
            return n;
        }
        OskItemExtra x;
        if (inv_xd_get(W.drop_x[i], &x) & OSK_XD_DROPPER) { /* nobody's drop any more */
            x.has &= ~(u32)OSK_XD_DROPPER;
            W.drop_x[i] = (u16)inv_xd_set(W.drop_x[i], &x);
        }
        s32 n = inv_add_id(inv, d->form, d->count, d->flags, W.drop_x[i]);
        if (n > 0) {
            W.drop_x[i] = 0; /* the inventory's now */
            d->count -= n;
            if (d->count <= 0) free_drop(i);
            changed(0);
        }
        return n;
    }
    return 0;
}

s32 osk_witems_drop(u32 idx, s32 count) {
    OskInventory *inv = osk_inv_player();
    const u32 world = W.space_world, cell = W.space_cell;
    f32 pos[3] = {W.player_pos[0] + sinf(W.player_heading) * 48.f, W.player_pos[1] + cosf(W.player_heading) * 48.f,
                  W.player_pos[2]};
    if (idx >= inv->n || count <= 0) return 0;
    OskInvStack s = inv->s[idx];
    if (osk_inv_quest_item(&s)) return 0;
    if (count > s.count) count = s.count;
    const u16 drop_flags = (u16)(s.flags & OSK_INVF_STOLEN);
    const u32 own = inv_xid(&s);
    OskDroppedItem *d = NULL;
    for (u32 i = 0; i < OSK_WITEMS_DROPPED_MAX && !d; i++) /* merge with a pile of the same item & stolen flag right here */
        if (W.drop[i].used && !W.drop[i].from && W.drop[i].form == s.form && W.drop[i].flags == drop_flags && inv_xd_equal(W.drop_x[i], own) &&
            W.drop[i].world == world && W.drop[i].cell == cell &&
            fabsf(W.drop[i].pos[0] - pos[0]) < 1.f && fabsf(W.drop[i].pos[1] - pos[1]) < 1.f)
            d = &W.drop[i];
    for (u32 i = 0; i < OSK_WITEMS_DROPPED_MAX && !d; i++)
        if (!W.drop[i].used) d = &W.drop[i];
    if (!d) return 0;
    if (!d->used) {
        memset(d, 0, sizeof *d);
        d->used = 1;
        d->form = s.form;
        memcpy(d->pos, pos, sizeof d->pos);
        d->world = world;
        d->cell = cell;
        d->flags = drop_flags;
        W.drop_x[d - W.drop] = (u16)inv_xd_clone(own);
    }
    s32 n = osk_inv_remove_at(inv, idx, count);
    d->count += n;
    if (n > 0) W.drop_serial[d - W.drop]++;
    if (d->count <= 0) free_drop((u32)(d - W.drop));
    changed(0);
    return n;
}

u32 osk_witems_drop_serial(u32 i) { return i < OSK_WITEMS_DROPPED_MAX ? W.drop_serial[i] : 0u; }
void osk_witems_set_dropped_pos(u32 i, const f32 pos[3]) {
    if (i < OSK_WITEMS_DROPPED_MAX && W.drop[i].used) memcpy(W.drop[i].pos, pos, sizeof W.drop[i].pos);
}
const OskDroppedItem *osk_witems_dropped(u32 i) {
    return i < OSK_WITEMS_DROPPED_MAX && W.drop[i].used ? &W.drop[i] : NULL;
}

u32 osk_witems_dropped_extra(u32 i, OskItemExtra *out) {
    OskItemExtra x;
    memset(&x, 0, sizeof x);
    if (i < OSK_WITEMS_DROPPED_MAX && W.drop[i].used) {
        inv_xd_get(W.drop_x[i], &x);
        if (!W.drop[i].from && !(x.has & OSK_XD_DROPPER)) x.has |= OSK_XD_DROPPER, x.dropper = OSK_FORM_PLAYER; /* only the player drops piles */
    }
    if (out) *out = x;
    return x.has;
}

void osk_witems_stats(OskWitemsStats *o) {
    W.st.indexed = W.nidx;
    W.st.indexed_items = W.st.indexed_containers = 0;
    for (u32 i = 0; i < W.nidx; i++) {
        W.st.indexed_items += W.idx[i].type == OSK_WTARGET_ITEM;
        W.st.indexed_containers += W.idx[i].type == OSK_WTARGET_CONTAINER;
    }
    W.st.taken = W.ntaken;
    W.st.dropped = 0;
    for (u32 i = 0; i < OSK_WITEMS_DROPPED_MAX; i++) W.st.dropped += W.drop[i].used;
    W.st.containers_stored = osk_loot_stored();
    *o = W.st;
}

/* ------------------------------------------------------------------ WITM blob
 * v1: magic, version, taken, piles; the taken refs; the piles. v2: then a count and {pile, OskItemExtra} of those with
 * extra data. v3: a pile has `from` and `from_base` (OLD_PILE bytes before). v4: then a count and {SavedPut, OskItemExtra}. */
typedef struct SavedPut { u32 ref, form, flags; } SavedPut;
#define PUT_SAVED ((u32)(sizeof(SavedPut) + sizeof(OskItemExtra)))
#define OLD_PILE 32u
#define WITM_MAGIC OSK_FOURCC('O', 'S', 'W', 'I')
u32 osk_witems_save(void *dst, u32 cap) {
    u32 nd = 0, nx = 0, np = 0;
    for (u32 i = 0; i < OSK_WITEMS_PUT_MAX; i++) np += W.put[i].ref != 0;
    for (u32 i = 0; i < OSK_WITEMS_DROPPED_MAX; i++) {
        OskItemExtra x;
        nd += W.drop[i].used, nx += W.drop[i].used && inv_xd_get(W.drop_x[i], &x);
    }
    const u32 need = 20u + W.ntaken * 4u + nd * (u32)sizeof(OskDroppedItem) + nx * INV_XD_SAVED + 4u + np * PUT_SAVED;
    if (cap < need) return 0;
    u8 *p = (u8 *)dst;
    const u32 head[4] = {WITM_MAGIC, 4, W.ntaken, nd};
    INV_PUT(p, head);
    memcpy(p, W.taken, W.ntaken * 4u);
    p += W.ntaken * 4u;
    for (u32 i = 0; i < OSK_WITEMS_DROPPED_MAX; i++)
        if (W.drop[i].used) { memcpy(p, &W.drop[i], sizeof W.drop[i]); p += sizeof W.drop[i]; }
    INV_PUT(p, nx);
    for (u32 i = 0, at = 0; i < OSK_WITEMS_DROPPED_MAX; i++) {
        if (!W.drop[i].used) continue;
        OskItemExtra x;
        if (inv_xd_get(W.drop_x[i], &x)) { INV_PUT(p, at); INV_PUT(p, x); }
        at++;
    }
    INV_PUT(p, np);
    for (u32 i = 0; i < OSK_WITEMS_PUT_MAX; i++) {
        if (!W.put[i].ref) continue;
        const SavedPut s = {W.put[i].ref, W.put[i].form, W.put[i].flags};
        OskItemExtra x;
        memset(&x, 0, sizeof x);
        inv_xd_get(W.put[i].xid, &x);
        INV_PUT(p, s);
        INV_PUT(p, x);
    }
    return need;
}

OskResult osk_witems_load(const void *src, u32 size) {
    const u8 *p = (const u8 *)src;
    u32 head[4], nx = 0, np = 0;
    if (size < sizeof head) return OSK_ERR_FORMAT;
    INV_GET(p, head);
    const u32 ver = head[1], nt = head[2], nd = head[3];
    if (head[0] != WITM_MAGIC || ver < 1 || ver > 4 || nt > OSK_WITEMS_TAKEN_MAX || nd > OSK_WITEMS_DROPPED_MAX) return OSK_ERR_FORMAT;
    const u32 pile = ver < 3 ? OLD_PILE : (u32)sizeof(OskDroppedItem), body = 16u + nt * 4u + nd * pile;
    if (size < body + (ver >= 2 ? 4u : 0u)) return OSK_ERR_FORMAT;
    if (ver >= 2) memcpy(&nx, (const u8 *)src + body, 4);
    if (nx > nd || (nx && size < body + 4u + nx * INV_XD_SAVED)) return OSK_ERR_FORMAT;
    const u32 puts = body + 4u + nx * INV_XD_SAVED;
    if (ver >= 4) {
        if (size < puts + 4u) return OSK_ERR_FORMAT;
        memcpy(&np, (const u8 *)src + puts, 4);
        if (np > OSK_WITEMS_PUT_MAX || size < puts + 4u + np * PUT_SAVED) return OSK_ERR_FORMAT;
    }
    for (u32 i = 1; i < nt; i++) { /* must be strictly ascending */
        u32 a, b;
        memcpy(&a, p + (i - 1) * 4u, 4);
        memcpy(&b, p + i * 4u, 4);
        if (a >= b) return OSK_ERR_FORMAT;
    }
    memcpy(W.taken, p, nt * 4u);
    W.ntaken = nt;
    memset(W.stands, 0, sizeof W.stands);
    index_stands(0);
    p += nt * 4u;
    for (u32 i = 0; i < OSK_WITEMS_DROPPED_MAX; i++) free_drop(i);
    for (u32 i = 0; i < nd; i++) {
        memcpy(&W.drop[i], p, pile);
        W.drop[i].used = 1;
        p += pile;
    }
    p += 4;
    for (u32 i = 0; i < nx; i++) {
        u32 at;
        OskItemExtra x;
        INV_GET(p, at);
        INV_GET(p, x);
        if (at < nd && !W.drop_x[at]) W.drop_x[at] = (u16)inv_xd_new(&x);
    }
    for (u32 i = 0; i < OSK_WITEMS_PUT_MAX; i++) free_put(i);
    W.put_next = 0;
    p += 4;
    for (u32 i = 0; i < np; i++) {
        SavedPut s;
        OskItemExtra x;
        INV_GET(p, s);
        INV_GET(p, x);
        W.put[i].ref = s.ref, W.put[i].form = s.form, W.put[i].flags = (u16)s.flags, W.put[i].xid = (u16)inv_xd_new(&x);
    }
    W.revision++;
    return OSK_OK;
}
