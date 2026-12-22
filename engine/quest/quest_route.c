/* The way a quest marker shows (issue #21): from the player to the target over the teleport doors, as someone on foot
 * would go. Doors are the nodes, what lies between two of them in a space is the straight distance. The search runs
 * backward from the target, so it stays small: a target's space has few doors.
 *
 * What cannot be walked counts as a long detour instead of being left out, so there is a way whenever doors lead there
 * at all, and the last resort is the best of the bad ones:
 *   - from one region of a space to another that no navmesh joins ('RGNR': a drop leads one way only, so the way out at
 *     the end of Bleak Falls Barrow is no way in),
 *   - through a door no navmesh leads up to ('DNAV'), or a locked one (unless the target says markers ignore locks),
 *   - through a door for minimal use ('DNAV'): Ustengrav's hidden back door lies behind a lever that hangs on its far side,
 *   - through a disabled door (the Black Door talks in its place until the Dark Brotherhood lets one in).
 * Without those tables (an older quest_ai.osk) every space counts as one region. */
#include "quest/quest_internal.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "osk/records_ai.h"

#define COST_MINIMAL 6.0e5f /* a back way ("minimal use"): only when there is no other. The way out at a dungeon's end has the flag on
                             * its outer side alone, so from within it is a door like any */
#define COST_LOCKED 1.0e6f  /* more than any walk: the worlds are 5e5 across */
#define COST_NO_NAVMESH 4.0e6f
#define COST_NO_WAY 1.6e7f
#define COST_DISABLED 6.4e7f
#define COST_DOOR 5.0e5f    /* a door more, when there is no way on foot anyway: then distances mean little */
#define NO_DOOR 0xFFFFu

enum { N_SEEN = 1, N_DONE = 2, N_CHECKED = 4 /* locks and the like are in the cost */ };
typedef struct Node {
    f32 cost;     /* from in front of this door to the target */
    u16 next;     /* door to take after it */
    u16 heap;     /* place in the heap */
    u8 state;
} Node;

/* The doors by the space they lead to. The tables never change while the game runs (quest_app.c keeps them). */
static struct {
    const void *tab, *tab_nav;
    u32 n;
    const u32 *keys;
    const OskRecDoor *row;
    const OskRecDoorNav **nav; /* [n] */
    u16 *by_dest;              /* [n] rows sorted by dest space */
    u8 *blind;                 /* [n] comes from a space that nothing but the region it leads to has doors into */
    u8 *marker;          /* a PrisonMarker (DOOR 00000004): the jail's way out of the cell, nobody walks through it */
    u8 *leads;                 /* 'RGNR' as bits [regions * regions] */
    u32 regions;
    Node *node;
    u16 *heap;
    u32 nheap;
} R;

static u32 dest_space(const OskRecDoor *d) { return d->dest_cell ? d->dest_cell : d->dest_world; }
static u32 door_space(const OskRecDoor *d) { return d->cell ? d->cell : d->world; }

static const OskRecDoor *g_sort;
static int by_dest(const void *a, const void *b) {
    const u16 x = *(const u16 *)a, y = *(const u16 *)b;
    const u32 sx = dest_space(&g_sort[x]), sy = dest_space(&g_sort[y]);
    return sx != sy ? (sx < sy ? -1 : 1) : (int)x - (int)y;
}

/* place in by_dest of the first door into `space` (or of where it would be) */
static u32 first_into(u32 space) {
    u32 lo = 0, hi = R.n;
    while (lo < hi) {
        const u32 mid = (lo + hi) / 2;
        if (dest_space(&R.row[R.by_dest[mid]]) < space) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

static int route_open(const OskQuestSys *qs) {
    if (!qs->t.door) return 0;
    if (R.tab == qs->t.door && R.tab_nav == qs->t.dnav) return R.n != 0;
    const OskRecTableHeader *h = (const OskRecTableHeader *)qs->t.door;
    free(R.nav), free(R.by_dest), free(R.node), free(R.heap), free(R.blind), free(R.leads), free(R.marker);
    memset(&R, 0, sizeof R);
    R.tab = qs->t.door;
    R.tab_nav = qs->t.dnav;
    osk_q_route_reset();
    const u32 n = h->count < NO_DOOR ? h->count : NO_DOOR - 1u;
    R.keys = (const u32 *)((const u8 *)R.tab + h->keys_offset);
    R.row = (const OskRecDoor *)((const u8 *)R.tab + h->rows_offset);
    R.nav = (const OskRecDoorNav **)calloc(n + 1u, sizeof *R.nav);
    R.by_dest = (u16 *)malloc((n + 1u) * sizeof *R.by_dest);
    R.node = (Node *)malloc((n + 1u) * sizeof *R.node);
    R.heap = (u16 *)malloc((n + 1u) * sizeof *R.heap);
    R.blind = (u8 *)malloc(n + 1u);
    R.marker = (u8 *)calloc(n + 1u, 1);
    if (!R.nav || !R.by_dest || !R.node || !R.heap || !R.blind || !R.marker) {
        OSK_LOGE("quest: no memory for the marker routes of %u doors", (unsigned)n);
        return 0; /* n = 0: not tried again */
    }
    R.n = n;
    static const OskRecDoorNav none;
    for (u32 i = 0; i < n; i++) {
        R.by_dest[i] = (u16)i;
        R.nav[i] = qs->t.dnav ? (const OskRecDoorNav *)osk_rec_find(qs->t.dnav, R.keys[i]) : NULL;
        if (!R.nav[i]) R.nav[i] = &none;
        const OskRecRefLoc *l = qs->t.refl ? (const OskRecRefLoc *)osk_rec_find(qs->t.refl, R.keys[i]) : NULL;
        R.marker[i] = l && l->base == 0x00000004u;
        if (R.nav[i]->stand >= R.regions) R.regions = R.nav[i]->stand + 1u;
        if (R.nav[i]->arrive >= R.regions) R.regions = R.nav[i]->arrive + 1u;
    }
    g_sort = R.row;
    qsort(R.by_dest, n, sizeof *R.by_dest, by_dest);
    for (u32 i = 0; i < n; i++) {
        R.blind[i] = 1;
        for (u32 at = first_into(door_space(&R.row[i])); R.blind[i] && at < n; at++) {
            const u16 e = R.by_dest[at];
            if (dest_space(&R.row[e]) != door_space(&R.row[i])) break;
            R.blind[i] = door_space(&R.row[e]) == dest_space(&R.row[i]) && R.nav[e]->stand == R.nav[i]->arrive;
        }
    }
    const OskRecTableHeader *rh = (const OskRecTableHeader *)qs->t.rgnr;
    R.leads = rh && R.regions ? (u8 *)calloc((R.regions * R.regions + 7u) / 8u, 1) : NULL;
    for (u32 i = 0; R.leads && i < rh->count; i++) {
        const u32 from = ((const u32 *)((const u8 *)rh + rh->keys_offset))[i];
        const OskRecList l = ((const OskRecList *)((const u8 *)rh + rh->rows_offset))[i];
        const u32 *to = (const u32 *)osk_rec_list(rh, l, 1);
        for (u32 k = 0; k < l.count && from < R.regions; k++)
            if (to[k] < R.regions) R.leads[(from * R.regions + to[k]) >> 3] |= (u8)(1u << ((from * R.regions + to[k]) & 7u));
    }
    return n != 0;
}

/* ---------------------------------------------------------------- regions */
static u32 region_at(const OskQuestSys *qs, u32 space, const f32 pos[3]) {
    const OskRecRegionMap *m = qs->t.rgnp && space ? (const OskRecRegionMap *)osk_rec_find(qs->t.rgnp, space) : NULL;
    if (!m) return 0;
    const OskRecRegionPoint *p = (const OskRecRegionPoint *)osk_rec_list(qs->t.rgnp, m->points, 2);
    f32 bd = m->main ? OSK_REGION_NEAR * OSK_REGION_NEAR : 1e30f;
    u32 best = m->main, i = 0, n = m->points.count;
    if (m->main) { /* sorted by x: only those near enough */
        for (u32 hi = n; i < hi;) {
            const u32 mid = (i + hi) / 2;
            if ((f32)p[mid].pos[0] * OSK_REGION_UNIT < pos[0] - OSK_REGION_NEAR) i = mid + 1;
            else hi = mid;
        }
    }
    for (; i < n; i++) {
        if (m->main && (f32)p[i].pos[0] * OSK_REGION_UNIT > pos[0] + OSK_REGION_NEAR) break;
        const f32 dx = (f32)p[i].pos[0] * OSK_REGION_UNIT - pos[0], dy = (f32)p[i].pos[1] * OSK_REGION_UNIT - pos[1];
        const f32 dz = ((f32)p[i].pos[2] * OSK_REGION_UNIT - pos[2]) * 2.f; /* the floor above is farther than the next room */
        const f32 d = dx * dx + dy * dy + dz * dz;
        if (d < bd) { bd = d; best = p[i].region; }
    }
    return best;
}
static int region_leads(u32 from, u32 to) {
    if (!from || !to || from == to) return 1;
    const u32 bit = from * R.regions + to;
    return R.leads && from < R.regions && to < R.regions && (R.leads[bit >> 3] >> (bit & 7u) & 1u);
}
static f32 walk(const f32 a[3], u32 ra, const f32 b[3], u32 rb) {
    const f32 d[3] = {a[0] - b[0], a[1] - b[1], a[2] - b[2]};
    return sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]) + (region_leads(ra, rb) ? 0.f : COST_NO_WAY);
}

/* ---------------------------------------------------------------- search */
static void heap_put(u32 at, u16 d) { R.heap[at] = d; R.node[d].heap = (u16)at; }
static void heap_up(u32 at) {
    const u16 d = R.heap[at];
    for (; at && R.node[R.heap[(at - 1) / 2]].cost > R.node[d].cost; at = (at - 1) / 2) heap_put(at, R.heap[(at - 1) / 2]);
    heap_put(at, d);
}
static u16 heap_pop(void) {
    const u16 top = R.heap[0], d = R.heap[--R.nheap];
    u32 at = 0;
    for (u32 c; (c = 2 * at + 1) < R.nheap; at = c) {
        if (c + 1 < R.nheap && R.node[R.heap[c + 1]].cost < R.node[R.heap[c]].cost) c++;
        if (R.node[R.heap[c]].cost >= R.node[d].cost) break;
        heap_put(at, R.heap[c]);
    }
    if (R.nheap) heap_put(at, d);
    return top;
}
/* The doors into `space`, where one goes on from `pos` (region `reg`) for `cost` more by way of door `next`. */
static void doors_into(u32 space, const f32 pos[3], u32 reg, f32 cost, u16 next, u32 pspace, f32 per_door, f32 limit) {
    for (u32 at = first_into(space); at < R.n && dest_space(&R.row[R.by_dest[at]]) == space; at++) {
        const u16 d = R.by_dest[at];
        Node *n = &R.node[d];
        if ((n->state & (N_DONE | N_CHECKED)) || R.marker[d] || (R.blind[d] && door_space(&R.row[d]) != pspace)) continue;
        const f32 c = cost + per_door + walk(R.row[d].dest_pos, R.nav[d]->arrive, pos, reg);
        if (c >= limit || ((n->state & N_SEEN) && c >= n->cost)) continue;
        n->cost = c;
        n->next = next;
        if (!(n->state & N_SEEN)) {
            n->state = N_SEEN;
            R.heap[R.nheap] = d;
            heap_up(R.nheap++);
        } else heap_up(n->heap);
    }
}

/* The way on from a door of `space` (region `reg`) by `next` comes back to where one could have walked from there: a cave
 * with two mouths, Blackreach under half of Skyrim. However short, that is not the way to anywhere. */
static int loops(u32 space, u32 reg, u16 next, u32 tspace, u32 treg) {
    for (; next != NO_DOOR; next = R.node[next].next)
        if (door_space(&R.row[next]) == space && region_leads(reg, R.nav[next]->stand)) return 1;
    return space == tspace && region_leads(reg, treg);
}

static void way_add(OskQuestTarget *t, u32 world, const f32 pos[3], u32 door) {
    if (!world) return;
    if (t->nway == OSK_QUEST_WAY) memmove(&t->way[0], &t->way[1], sizeof t->way[0] * --t->nway);
    t->way[t->nway].world = world;
    t->way[t->nway].door = door;
    memcpy(t->way[t->nway++].pos, pos, 12);
}

/* The ways found last. One is looked for again when the player or the target is in another space or region; when one of
 * them only moved on there, or some door changed, a HUD refresh does one of them at a time (33 us on average, 290 us at
 * worst on an M-series Mac; not measured on the Vita). */
#define MOVED_ON 512.f
static struct Way {
    u32 ref, tspace, pspace, treg, preg, gen;
    f32 to[3], from[3];
    u8 used, locks, found;
    OskQuestTarget t;
} g_way[32];
static u32 g_next, g_renew = ~0u;

void osk_q_route_reset(void) { memset(g_way, 0, sizeof g_way); }
void osk_q_route_budget(u32 renewals) { g_renew = renewals; }

static int near_to(const f32 a[3], const f32 b[3]) {
    const f32 d[3] = {a[0] - b[0], a[1] - b[1], a[2] - b[2]};
    return d[0] * d[0] + d[1] * d[1] + d[2] * d[2] < MOVED_ON * MOVED_ON;
}

static int search(const OskQuestSys *qs, int ignore_locks, u32 tspace, u32 treg, u32 pspace, u32 preg, OskQuestTarget *t);

int osk_q_route(const OskQuestSys *qs, int ignore_locks, OskQuestTarget *t) {
    const u32 pspace = qs->player_cell ? qs->player_cell : qs->player_world, tspace = t->cell ? t->cell : t->world;
    const int doors = route_open(qs);
    t->nway = 0;
    if (!tspace || !doors) {
        way_add(t, t->cell ? 0 : t->world, t->pos, 0);
        return tspace && tspace == pspace;
    }
    const u32 treg = region_at(qs, tspace, t->pos), preg = region_at(qs, pspace, qs->player_pos);
    if (tspace == pspace && region_leads(preg, treg)) {
        way_add(t, t->cell ? 0 : t->world, t->pos, 0);
        return 1;
    }
    const u32 gen = qs->enable_gen + qs->lock_gen;
    struct Way *w = NULL;
    for (u32 i = 0; i < sizeof g_way / sizeof g_way[0] && !w; i++)
        if (g_way[i].used && g_way[i].ref == t->alias_ref && g_way[i].locks == (ignore_locks != 0)) w = &g_way[i];
    if (w && w->tspace == tspace && w->pspace == pspace && w->treg == treg && w->preg == preg) {
        int keep = w->gen == gen && near_to(w->to, t->pos) && near_to(w->from, qs->player_pos);
        if (!keep && !g_renew) keep = 1;
        else if (!keep) g_renew--;
        if (keep) {
            if (w->t.door) {
                memcpy(t->pos, w->t.pos, 12);
                t->world = w->t.world;
                t->cell = w->t.cell;
                t->door = w->t.door;
                t->approx = 1;
            }
            t->nway = w->t.nway;
            memcpy(t->way, w->t.way, sizeof t->way);
            return w->found;
        }
    }
    if (!w) w = &g_way[g_next++ % (sizeof g_way / sizeof g_way[0])];
    *w = (struct Way){t->alias_ref, tspace, pspace, treg, preg, gen, {t->pos[0], t->pos[1], t->pos[2]},
                      {qs->player_pos[0], qs->player_pos[1], qs->player_pos[2]}, 1, ignore_locks != 0, 0, {0}};
    w->found = (u8)search(qs, ignore_locks, tspace, treg, pspace, preg, t);
    w->t = *t;
    return w->found;
}

static int search(const OskQuestSys *qs, int ignore_locks, u32 tspace, u32 treg, u32 pspace, u32 preg, OskQuestTarget *t) {
    const u32 tworld = t->cell ? 0 : t->world;
    const f32 to[3] = {t->pos[0], t->pos[1], t->pos[2]};
    const int here = tspace == pspace;
    const f32 direct = here ? walk(qs->player_pos, preg, to, treg) : 1e30f;
    f32 best = direct, per_door = 0.f;
    u16 first = NO_DOOR;
again:
    for (u32 i = 0; i < R.n; i++) R.node[i].state = 0;
    R.nheap = 0;
    doors_into(tspace, to, treg, 0.f, NO_DOOR, pspace, per_door, best);
    while (R.nheap) {
        const u16 d = heap_pop();
        Node *n = &R.node[d];
        const OskRecDoor *r = &R.row[d];
        if (n->cost >= best) break;
        if (!(n->state & N_CHECKED)) {
            f32 more = 0.f;
            if (osk_quest_ref_disabled(qs, R.keys[d])) more += COST_DISABLED;
            if (!ignore_locks && osk_q_ref_is_locked(qs, R.keys[d])) more += COST_LOCKED;
            if ((R.nav[d]->flags & OSK_DNAV_F_NO_NAVMESH) != 0) more += COST_NO_NAVMESH;
            if ((R.nav[d]->flags & OSK_DNAV_F_MINIMAL) != 0) more += COST_MINIMAL;
            n->state |= N_CHECKED;
            if (more > 0.f) { /* back in line behind the open ones */
                n->cost += more;
                R.heap[R.nheap] = d;
                heap_up(R.nheap++);
                continue;
            }
        }
        n->state |= N_DONE;
        const u32 space = door_space(r), reg = R.nav[d]->stand;
        if (loops(space, reg, n->next, tspace, treg)) continue;
        if (space == pspace) {
            const f32 c = n->cost + walk(qs->player_pos, preg, r->pos, reg);
            if (c < best) { best = c; first = d; }
        }
        doors_into(space, r->pos, reg, n->cost, d, pspace, per_door, best);
    }
    if (best >= COST_NO_WAY && first != NO_DOOR && per_door == 0.f) {
        per_door = COST_DOOR;
        best = direct;
        first = NO_DOOR;
        goto again;
    }
    if (!here && first == NO_DOOR) {
        way_add(t, tworld, to, 0);
        return 0;
    }
    for (u16 d = first; d != NO_DOOR; d = R.node[d].next) way_add(t, R.row[d].cell ? 0 : R.row[d].world, R.row[d].pos, R.keys[d]);
    way_add(t, tworld, to, 0);
    if (first == NO_DOOR) return 1;
    memcpy(t->pos, R.row[first].pos, 12);
    t->world = R.row[first].cell ? 0 : R.row[first].world;
    t->cell = R.row[first].cell;
    t->door = R.keys[first];
    t->approx = 1;
    return 1;
}
