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

static struct {
    IndexEnt idx[OSK_WITEMS_INDEX_MAX];
    u32 nidx;
    u32 taken[OSK_WITEMS_TAKEN_MAX]; /* sorted */
    u8 stands[OSK_WITEMS_TAKEN_MAX]; /* per taken ref: a plant, still there without its crop (not saved: from the index) */
    u32 ntaken;
    u32 revision;
    OskDroppedItem drop[OSK_WITEMS_DROPPED_MAX];
    u32 drop_serial[OSK_WITEMS_DROPPED_MAX]; /* bumped by each drop into the pile (not saved) */
    u16 drop_x[OSK_WITEMS_DROPPED_MAX];      /* extra data entry of the pile, 0 = none */
    u32 space_world, space_cell;
    f32 player_pos[3], player_heading;
    OskWitemsStats st;
} W;

static void free_drop(u32 i) {
    inv_xd_free(W.drop_x[i]);
    W.drop_x[i] = 0;
    memset(&W.drop[i], 0, sizeof W.drop[i]);
}

void inv_drops_forms(void (*fn)(u32 form)) {
    for (u32 i = 0; i < OSK_WITEMS_DROPPED_MAX; i++) if (W.drop[i].used) fn(W.drop[i].form);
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

/* A loaded ref is a plant that stays: if it was picked, it is not gone. */
static void plant_stands(u32 ref) {
    u32 p;
    if (!taken_pos(ref, &p) || W.stands[p]) return;
    W.stands[p] = 1;
    W.revision++; /* the world may have hidden it already */
}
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
        W.revision++;
        index_stands(ref);
    } else if (!taken && have) {
        memmove(&W.taken[p], &W.taken[p + 1], (W.ntaken - p - 1) * 4u);
        memmove(&W.stands[p], &W.stands[p + 1], W.ntaken - p - 1);
        W.ntaken--;
        W.revision++;
    }
}

u32 osk_witems_taken_count(void) { return W.ntaken; }
u32 osk_witems_revision(void) { return W.revision; }

/* ------------------------------------------------------------------ index */
static u8 (*s_use_fn)(u32 base);
void osk_witems_set_use_fn(u8 (*fn)(u32 base)) { s_use_fn = fn; }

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

int osk_witems_pick(const f32 eye[3], const f32 dir[3], f32 reach, f32 occluder, OskWorldItemTarget *out) {
    u64 t0 = osk_time_us();
    memset(out, 0, sizeof *out);
    f32 best = 1e30f, best_on = 1e30f;
    OskWorldItemTarget on; /* the best small thing right under the crosshair */
    f32 in[4] = {0};       /* the sphere of the furniture in *out */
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
        if (score >= best && !hot) continue;
        OskWorldItemTarget c;
        memset(&c, 0, sizeof c);
        c.type = e->type;
        c.ref = e->ref;
        c.base = e->base;
        c.kind = e->kind;
        c.count = 1;
        c.dist = t;
        c.cell = osk_world_cell(e->cell_id) ? osk_world_cell(e->cell_id)->form_id : 0;
        memcpy(c.pos, e->sphere, sizeof c.pos);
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
        if (score >= best && !hot) continue;
        OskWorldItemTarget n;
        memset(&n, 0, sizeof n);
        n.type = OSK_WTARGET_DROPPED;
        n.ref = 0xFF000000u | i;
        n.base = d->form;
        n.kind = osk_items_kind(d->form);
        n.count = d->count;
        n.dist = t;
        memcpy(n.pos, d->pos, sizeof n.pos);
        if (hot) best_on = score, on = n;
        if (score < best) best = score, *out = n;
    }
    /* issue #16: an open cupboard's middle is nearer, or nearer the crosshair, than the potion on its shelf. Behind the
     * furniture is another matter: what is out of it there keeps the score's order. */
    if (on.type != OSK_WTARGET_NONE && big_target(out->type, out->kind)) {
        const f32 d[3] = {on.pos[0] - in[0], on.pos[1] - in[1], on.pos[2] - in[2]};
        if (on.dist <= out->dist || d[0] * d[0] + d[1] * d[1] + d[2] * d[2] <= in[3] * in[3]) *out = on;
    }
    W.st.last_pick_us = (u32)(osk_time_us() - t0);
    return out->type != OSK_WTARGET_NONE;
}

s32 osk_witems_take(const OskWorldItemTarget *t) {
    OskInventory *inv = osk_inv_player();
    if (t->type == OSK_WTARGET_ITEM) {
        if (osk_witems_is_taken(t->ref)) return 0;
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
            W.revision++;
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
    if (s.flags & OSK_INVF_QUEST) return 0;
    if (count > s.count) count = s.count;
    const u16 drop_flags = (u16)(s.flags & OSK_INVF_STOLEN);
    const u32 own = inv_xid(&s);
    OskDroppedItem *d = NULL;
    for (u32 i = 0; i < OSK_WITEMS_DROPPED_MAX && !d; i++) /* merge with a pile of the same item & stolen flag right here */
        if (W.drop[i].used && W.drop[i].form == s.form && W.drop[i].flags == drop_flags && inv_xd_equal(W.drop_x[i], own) &&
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
    W.revision++;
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
        if (!(x.has & OSK_XD_DROPPER)) x.has |= OSK_XD_DROPPER, x.dropper = OSK_FORM_PLAYER; /* only the player drops piles */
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
 * extra data. */
#define WITM_MAGIC OSK_FOURCC('O', 'S', 'W', 'I')
u32 osk_witems_save(void *dst, u32 cap) {
    u32 nd = 0, nx = 0;
    for (u32 i = 0; i < OSK_WITEMS_DROPPED_MAX; i++) {
        OskItemExtra x;
        nd += W.drop[i].used, nx += W.drop[i].used && inv_xd_get(W.drop_x[i], &x);
    }
    const u32 need = 20u + W.ntaken * 4u + nd * (u32)sizeof(OskDroppedItem) + nx * INV_XD_SAVED;
    if (cap < need) return 0;
    u8 *p = (u8 *)dst;
    const u32 head[4] = {WITM_MAGIC, 2, W.ntaken, nd};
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
    return need;
}

OskResult osk_witems_load(const void *src, u32 size) {
    const u8 *p = (const u8 *)src;
    u32 head[4], nx = 0;
    if (size < sizeof head) return OSK_ERR_FORMAT;
    INV_GET(p, head);
    const u32 ver = head[1], nt = head[2], nd = head[3];
    if (head[0] != WITM_MAGIC || (ver != 1 && ver != 2) || nt > OSK_WITEMS_TAKEN_MAX || nd > OSK_WITEMS_DROPPED_MAX) return OSK_ERR_FORMAT;
    const u32 body = 16u + nt * 4u + nd * (u32)sizeof(OskDroppedItem);
    if (size < body + (ver == 2 ? 4u : 0u)) return OSK_ERR_FORMAT;
    if (ver == 2) memcpy(&nx, (const u8 *)src + body, 4);
    if (nx > nd || (nx && size < body + 4u + nx * INV_XD_SAVED)) return OSK_ERR_FORMAT;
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
        memcpy(&W.drop[i], p, sizeof W.drop[i]);
        W.drop[i].used = 1;
        p += sizeof W.drop[i];
    }
    p += 4;
    for (u32 i = 0; i < nx; i++) {
        u32 at;
        OskItemExtra x;
        INV_GET(p, at);
        INV_GET(p, x);
        if (at < nd && !W.drop_x[at]) W.drop_x[at] = (u16)inv_xd_new(&x);
    }
    W.revision++;
    return OSK_OK;
}
