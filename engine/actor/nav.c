/* engine/actor/nav: see nav.h. Owner: Agent F5. */
#include "actor/nav.h"

#include <osk/actors.h>

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "asset/pak.h"
#include "asset/stream.h"
#include "core/log.h"
#include "core/mem.h"
#include "core/profile.h"
#include "platform/thread.h"

#define MAX_SLOTS 64
#define SLOT_SHIFT 20
#define TRI_MASK ((1u << SLOT_SHIFT) - 1u)
#define NODE_CAP 4096           /* A* nodes per search (hash table 2x) */
#define HEAP_CAP (NODE_CAP * 3) /* open-list entries (N.heap) */
#define HASH_CAP 8192
#define MAX_TICKETS 32
#define CACHE_ENTRIES 16
#define CORRIDOR_MAX NODE_CAP   /* matches A* node pool so valid corridors never overflow */
#define CACHE_CORRIDOR_MAX 512  /* corridors up to this length are cached */
#define FUNNEL_LOCAL_CAP 128    /* stack-local portal buffer for common short paths (reentrant) */
#define NAV_SMOOTHING_STEP_HEIGHT 25.0f /* fSmoothingStepHeight:Pathfinding (FUN_00b8eeb0) */
#define NAV_SMOOTHING_SLOPE 1.0f        /* max walkable smoothing slope tan(45 deg) */

enum { SLOT_FREE = 0, SLOT_LOADING, SLOT_READY, SLOT_FAILED };

typedef struct Slot {
    u64 key;
    u32 world, cell;
    u8 state, road; /* road: some of it is */
    u8 *data;
    u32 size;
    const OskNavHeader *h;
    const f32 *verts;
    const OskNavTri *tris;
    const OskNavLink *links;
    const OskNavFurn *furn;
    const OskNavMarker *markers;
    const u32 *grid, *grid_tris;
    OskStreamId sid;
} Slot;

typedef struct Node {
    u32 id;                     /* slot << SLOT_SHIFT | tri */
    s32 parent;                 /* node index, -1 start */
    f32 g, f;
    f32 pos[3];                 /* entry point (edge midpoint), start point for the start node */
    u8 closed;
} Node;

enum { TK_FREE = 0, TK_QUEUED, TK_RUNNING, TK_DONE, TK_FAILED, TK_BARRED };

#define SHUT_DOORS 8
#define OSK_NAV_MAX_GATES 64
#define SHUT_UPDATES 900u           /* half a minute at 30 a second */
typedef struct Ticket {
    u8 state;
    u8 snapped, hunt, uncut; /* uncut: no way was found round the cuts */
    u8 firm;                 /* (osk_nav_ticket_who) */
    u8 road, leg;            /* (osk_nav_request_marker, osk_nav_ticket_leg) */
    u32 who;                 /* 0: every door lets him through */
    u16 gen;
    f32 from[3], to[3];
    u32 n;
    f32 pts[OSK_NAV_MAX_PATH][3];
} Ticket;

typedef struct CacheEntry {
    u32 start, goal, len, stamp, road;
    u32 tris[CACHE_CORRIDOR_MAX];
} CacheEntry;

static struct {
    int ok;
    OskNavConfig cfg;
    u32 world, cell;            /* location */
    Slot slots[MAX_SLOTS];
    /* search */
    Node *nodes;
    u32 node_count;
    s32 *hash;                  /* node index or -1 */
    u32 *heap;
    u32 heap_n;
    int search_active;
    u32 search_ticket;
    u32 goal_id;
    f32 goal_pos[3];
    u32 search_expansions;
    int search_road, search_full; /* _road: keeps to the roads; _full: it ended at the limit, not for want of a way */
    f32 search_h;               /* what a unit of the way costs at least */
    u32 *corridor;
    u32 corridor_len;
    Ticket tickets[MAX_TICKETS];
    CacheEntry cache[CACHE_ENTRIES];
    u32 cache_stamp;
    OskNavStats stats;
    size_t tracked;
    u8 *route;                  /* OskNavRoute* of the world (NULL: none) */
    u32 route_size, route_world;
    /* dynamic obstacles (closed / locked doors, Havok bodies, osk_nav_add_obstacle): A* does not cross an edge inside one */
    struct { f32 c[3], r, hh; u32 gen; u32 body_handle; u8 used; } obst[OSK_NAV_MAX_OBSTACLES];
    u32 obst_n, obst_gen;
    /* doors that hunts found shut: a line across each, until `until` updates have gone by */
    struct { f32 a[2], b[2], z; u32 until; u8 locked; } shut[SHUT_DOORS];
    u32 updates;
    int search_hunt;            /* the running search keeps out of them: 1 of the locked ones, 2 of all, 4 of the gates */
    OskNavGate gate[OSK_NAV_MAX_GATES];
    u32 gate_n;
    int gated;
    OskNavBar bar[OSK_NAV_MAX_BARS];
    u32 bar_n;
    u64 search_bars;            /* a bit for each the running search keeps out of */
    OskNavPassFn passes;
    void *passes_user;
    OskNavCut cut[OSK_NAV_MAX_CUTS];
    u32 cut_n, search_cuts;     /* search_cuts: a bit for each the running search keeps out of */
    /* multi-cell door-link teleport graph stitching table */
    OskNavDoorEdge door_edges[OSK_NAV_MAX_DOOR_EDGES];
    u32 door_edge_n;
} N;

/* ------------------------------------------------------------------ slots */
/* [off, off + n * elem) lies in the payload and off is 4-aligned (every table is read as u32 / f32) */
static int span_ok(u32 off, u64 n, u64 elem, u32 size) { return !(off & 3u) && (u64)off + n * elem <= size; }

static void slot_bind(Slot *s) {
    const OskNavHeader *h = (const OskNavHeader *)s->data;
    /* Every table the queries index is checked against the payload size before it is dereferenced (a truncated or
     * corrupt cell payload used to be read past its end: only the grid triangle list was checked). */
    if (s->size < sizeof(OskNavHeader) || h->magic != OSK_NAV_MAGIC || h->version != OSK_NAV_VERSION ||
        h->tri_count > TRI_MASK || !span_ok(h->grid_tris_offset, h->grid_tri_count, 4u, s->size) ||
        !span_ok(h->verts_offset, h->vert_count, 12u, s->size) ||
        !span_ok(h->tris_offset, h->tri_count, sizeof(OskNavTri), s->size) ||
        !span_ok(h->links_offset, h->link_count, sizeof(OskNavLink), s->size) ||
        !span_ok(h->furn_offset, h->furn_count, sizeof(OskNavFurn), s->size) ||
        !span_ok(h->markers_offset, h->marker_count, sizeof(OskNavMarker), s->size) ||
        (h->grid_w && (!(h->grid_cell > 0.f) ||
                       !span_ok(h->grid_offset, (u64)h->grid_w * h->grid_h + 1u, 4u, s->size)))) {
        s->state = SLOT_FAILED;
        return;
    }
    {
        const OskNavTri *t = (const OskNavTri *)(s->data + h->tris_offset);
        s->road = 0;
        for (u32 i = 0; i < h->tri_count; i++) {
            s->road |= (t[i].flags & OSK_NAVT_PREFERRED) != 0;
            if (t[i].v[0] >= h->vert_count || t[i].v[1] >= h->vert_count || t[i].v[2] >= h->vert_count ||
                t[i].n[0] >= (s32)h->tri_count || t[i].n[1] >= (s32)h->tri_count || t[i].n[2] >= (s32)h->tri_count) {
                s->state = SLOT_FAILED;
                return;
            }
        }
        if (h->grid_w) {
            const u32 *g = (const u32 *)(s->data + h->grid_offset), *gt = (const u32 *)(s->data + h->grid_tris_offset);
            const u32 nb = (u32)h->grid_w * h->grid_h;
            for (u32 b = 0; b < nb; b++)
                if (g[b] > g[b + 1] || g[b + 1] > h->grid_tri_count) {
                    s->state = SLOT_FAILED;
                    return;
                }
            for (u32 k = 0; k < h->grid_tri_count; k++)
                if (gt[k] >= h->tri_count) {
                    s->state = SLOT_FAILED;
                    return;
                }
        }
        const OskNavFurn *f = (const OskNavFurn *)(s->data + h->furn_offset);
        for (u32 i = 0; i < h->furn_count; i++)
            if ((u32)f[i].marker_first + f[i].marker_count > h->marker_count) {
                s->state = SLOT_FAILED;
                return;
            }
    }
    s->h = h;
    s->verts = (const f32 *)(s->data + h->verts_offset);
    s->tris = (const OskNavTri *)(s->data + h->tris_offset);
    s->links = (const OskNavLink *)(s->data + h->links_offset);
    s->furn = (const OskNavFurn *)(s->data + h->furn_offset);
    s->markers = (const OskNavMarker *)(s->data + h->markers_offset);
    s->grid = (const u32 *)(s->data + h->grid_offset);
    s->grid_tris = (const u32 *)(s->data + h->grid_tris_offset);
    s->state = SLOT_READY;
    N.stats.tris_loaded += h->tri_count;
}

static void cache_clear(void) { memset(N.cache, 0, sizeof N.cache); }

static void slot_free(Slot *s) {
    if (s->state == SLOT_LOADING && s->sid) {
        if (osk_stream_cancel(s->sid) == 0) { s->key = 0; return; } /* the callback will run: it frees data */
    }
    if (s->state == SLOT_READY && s->h) N.stats.tris_loaded -= s->h->tri_count;
    if (s->data) { free(s->data); N.tracked -= s->size; osk_mem_track(OSK_MEM_ACTORS, -(ptrdiff_t)s->size); N.stats.bytes -= s->size; }
    memset(s, 0, sizeof *s);
    cache_clear();
    if (N.search_active && N.tickets[N.search_ticket].state == TK_RUNNING) N.tickets[N.search_ticket].state = TK_QUEUED;
    N.search_active = 0; /* ids may point into this slot: restart the running ticket */
}

static void slot_loaded(void *user, OskStreamId id, OskResult r, void *dst, u32 size) {
    Slot *s = (Slot *)user;
    (void)size;
    if (s->sid != id || s->key == 0) { /* cancelled while in flight */
        free(dst);
        if (s->sid == id) { N.tracked -= s->size; osk_mem_track(OSK_MEM_ACTORS, -(ptrdiff_t)s->size); N.stats.bytes -= s->size; memset(s, 0, sizeof *s); }
        return;
    }
    s->sid = 0;
    if (r != OSK_OK) { s->state = SLOT_FAILED; OSK_LOGW("nav: cell %08x/%08x read failed (%d)", (unsigned)s->world, (unsigned)s->cell, (int)r); return; }
    slot_bind(s);
    if (s->state != SLOT_READY) OSK_LOGW("nav: cell %08x/%08x payload invalid", (unsigned)s->world, (unsigned)s->cell);
}

static Slot *slot_find(u64 key) {
    for (u32 i = 0; i < N.cfg.max_cells; i++)
        if (N.slots[i].key == key && N.slots[i].state != SLOT_FREE) return &N.slots[i];
    return NULL;
}

static Slot *slot_alloc(void) {
    for (u32 i = 0; i < N.cfg.max_cells; i++)
        if (N.slots[i].state == SLOT_FREE && N.slots[i].key == 0) return &N.slots[i];
    return NULL;
}

/* sync = 1: read now (interiors); else stream. Returns the slot (may be LOADING) or NULL. */
static Slot *slot_load(u32 world, u32 cell, int sync) {
    u64 key = osk_nav_cell_key(world, cell);
    Slot *s = slot_find(key);
    if (s) return s;
    OskPak *pak = NULL;
    const OskPakEntry *e = osk_assets_find(key, &pak);
    if (!e) return NULL;
    s = slot_alloc();
    if (!s) return NULL;
    s->data = (u8 *)malloc(e->size + 16);
    if (!s->data) return NULL;
    s->key = key;
    s->world = world;
    s->cell = cell;
    s->size = e->size;
    N.tracked += e->size;
    N.stats.bytes += e->size;
    osk_mem_track(OSK_MEM_ACTORS, (ptrdiff_t)e->size);
    if (sync) {
        if (osk_pak_read_sync(pak, e, 0, s->data, e->size) != (s64)e->size) { s->state = SLOT_FAILED; return s; }
        slot_bind(s);
        return s;
    }
    s->state = SLOT_LOADING;
    s->sid = osk_stream_request_entry(pak, e, 0, s->data, e->size, 0x7ffff000u, slot_loaded, s);
    if (!s->sid) { free(s->data); N.tracked -= s->size; N.stats.bytes -= s->size; osk_mem_track(OSK_MEM_ACTORS, -(ptrdiff_t)s->size); memset(s, 0, sizeof *s); return NULL; }
    return s;
}

/* ------------------------------------------------------------------ geometry helpers */
static const f32 *vtx(const Slot *s, u32 v) { return s->verts + 3 * v; }

static f32 cross2(const f32 *o, const f32 *a, const f32 *b) {
    return (a[0] - o[0]) * (b[1] - o[1]) - (a[1] - o[1]) * (b[0] - o[0]);
}

static int tri_contains(const Slot *s, u32 t, const f32 p[3], f32 *z) {
    const OskNavTri *tr = &s->tris[t];
    const f32 *a = vtx(s, tr->v[0]), *b = vtx(s, tr->v[1]), *c = vtx(s, tr->v[2]);
    f32 d0 = cross2(a, b, p), d1 = cross2(b, c, p), d2 = cross2(c, a, p);
    if (!((d0 >= 0 && d1 >= 0 && d2 >= 0) || (d0 <= 0 && d1 <= 0 && d2 <= 0))) return 0;
    f32 area = d0 + d1 + d2;
    if (fabsf(area) < 1e-6f) { *z = (a[2] + b[2] + c[2]) / 3.f; return 1; }
    *z = (d1 * a[2] + d2 * b[2] + d0 * c[2]) / area; /* barycentric: weight of a = area(b,c,p) */
    return 1;
}

static void tri_centroid(const Slot *s, u32 t, f32 out[3]) {
    const OskNavTri *tr = &s->tris[t];
    for (int k = 0; k < 3; k++) out[k] = (vtx(s, tr->v[0])[k] + vtx(s, tr->v[1])[k] + vtx(s, tr->v[2])[k]) / 3.f;
}

/* Locate p: containing triangle with the closest height (within max_dz), else the nearest centroid within max_r.
 * When max_r > 128 u (off-navmesh recovery), vertical distance is weighted heavily so ground-level navmesh beats an
 * elevated deck or roof. */
static int locate_within(const f32 p[3], f32 max_r, f32 max_dz, u32 *id, f32 *zout, f32 snap_out[3]) {
    u32 best = 0xFFFFFFFFu;
    f32 best_dz = max_dz, best_z = p[2];
    f32 max_r2 = max_r * max_r;
    f32 near_score = 1e30f;
    u32 near_id = 0xFFFFFFFFu;
    /* What he stands on is in the square of the grid he is in: nearly always there is something, and nothing near is needed. */
    for (u32 si = 0; si < N.cfg.max_cells; si++) {
        const Slot *s = &N.slots[si];
        if (s->state != SLOT_READY || !s->h->grid_w) continue;
        const OskNavHeader *h = s->h;
        const s32 gx = (s32)floorf((p[0] - h->bmin[0]) / h->grid_cell), gy = (s32)floorf((p[1] - h->bmin[1]) / h->grid_cell);
        if (gx < 0 || gy < 0 || gx >= h->grid_w || gy >= h->grid_h) continue;
        const u32 b = (u32)gy * h->grid_w + (u32)gx;
        for (u32 k = s->grid[b]; k < s->grid[b + 1]; k++) {
            const u32 t = s->grid_tris[k];
            f32 z;
            if (!tri_contains(s, t, p, &z)) continue;
            const f32 dz = fabsf(z - p[2]);
            if (dz < best_dz) best_dz = dz, best = (si << SLOT_SHIFT) | t, best_z = z;
        }
    }
    for (u32 si = 0; si < N.cfg.max_cells && best == 0xFFFFFFFFu; si++) {
        const Slot *s = &N.slots[si];
        if (s->state != SLOT_READY || !s->h->grid_w) continue;
        const OskNavHeader *h = s->h;
        if (p[0] < h->bmin[0] - max_r || p[1] < h->bmin[1] - max_r || p[0] > h->bmax[0] + max_r || p[1] > h->bmax[1] + max_r) continue;
        s32 gx = (s32)floorf((p[0] - h->bmin[0]) / h->grid_cell), gy = (s32)floorf((p[1] - h->bmin[1]) / h->grid_cell);
        s32 gr = h->grid_cell > 1.f ? (s32)ceilf(max_r / h->grid_cell) : 1;
        if (gr < 1) gr = 1;
        s32 y0 = gy - gr < 0 ? 0 : gy - gr, y1 = gy + gr >= h->grid_h ? h->grid_h - 1 : gy + gr;
        s32 x0 = gx - gr < 0 ? 0 : gx - gr, x1 = gx + gr >= h->grid_w ? h->grid_w - 1 : gx + gr;
        for (s32 y = y0; y <= y1; y++)
            for (s32 x = x0; x <= x1; x++) {
                u32 b = (u32)y * h->grid_w + (u32)x;
                int centre = x == gx && y == gy;
                for (u32 k = s->grid[b]; k < s->grid[b + 1]; k++) {
                    u32 t = s->grid_tris[k];
                    f32 z;
                    f32 c[3];
                    tri_centroid(s, t, c);
                    f32 dx = c[0] - p[0], dy = c[1] - p[1], dz = c[2] - p[2];
                    f32 d2 = dx * dx + dy * dy;
                    if (!(fabsf(dz) < max_dz && d2 < max_r2) || (centre && tri_contains(s, t, p, &z))) continue; /* (over or under him, too far) */
                    f32 sc = max_r > 128.f ? d2 + 16.f * dz * dz : d2;
                    if (sc < near_score) { near_score = sc; near_id = (si << SLOT_SHIFT) | t; }
                }
            }
    }
    if (best == 0xFFFFFFFFu && near_id != 0xFFFFFFFFu) {
        best = near_id;
        f32 c[3];
        tri_centroid(&N.slots[near_id >> SLOT_SHIFT], near_id & TRI_MASK, c);
        best_z = c[2];
        if (snap_out) memcpy(snap_out, c, 12);
    } else if (best != 0xFFFFFFFFu && snap_out) {
        snap_out[0] = p[0]; snap_out[1] = p[1]; snap_out[2] = best_z;
    }
    if (best == 0xFFFFFFFFu) return 0;
    *id = best;
    if (zout) *zout = best_z;
    return 1;
}

static int locate(const f32 p[3], u32 *id, f32 *zout) {
    return locate_within(p, 128.f, 160.f, id, zout, NULL);
}

/* Neighbour of triangle id across edge k (resolving external links to resident cells). */
static u32 neighbour_any(u32 id, int k) {
    const Slot *s = &N.slots[id >> SLOT_SHIFT];
    s32 n = s->tris[id & TRI_MASK].n[k];
    if (n >= 0) return (id & ~TRI_MASK) | (u32)n;
    if (n == -1) return 0xFFFFFFFFu;
    u32 li = (u32)(-2 - n);
    if (li >= s->h->link_count) return 0xFFFFFFFFu;
    const OskNavLink *l = &s->links[li];
    if (l->target_tri == OSK_NAV_NONE) return 0xFFFFFFFFu;
    u64 key = osk_nav_cell_key(l->target_world, l->target_cell);
    for (u32 si = 0; si < N.cfg.max_cells; si++) {
        const Slot *t = &N.slots[si];
        if (t->key == key && t->state == SLOT_READY) return l->target_tri < t->h->tri_count ? (si << SLOT_SHIFT) | l->target_tri : 0xFFFFFFFFu;
    }
    return 0xFFFFFFFFu;
}

/* The triangle one walks into over edge k. The game's meshes also join the foot of a ledge to its top (2027 such links, a
 * way down each): those lead down only, nobody climbs back up them. */
#define NAV_LEDGE 32.f
static u32 neighbour(u32 id, int k) {
    const u32 nb = neighbour_any(id, k);
    const Slot *s = &N.slots[id >> SLOT_SHIFT];
    const OskNavTri *t = &s->tris[id & TRI_MASK];
    if (nb == 0xFFFFFFFFu || !(t->flags & (OSK_NAVT_EDGE_LINK0 << k))) return nb;
    const f32 z = 0.5f * (vtx(s, t->v[k])[2] + vtx(s, t->v[(k + 1) % 3])[2]);
    const Slot *n = &N.slots[nb >> SLOT_SHIFT];
    const OskNavTri *o = &n->tris[nb & TRI_MASK];
    for (int j = 0; j < 3; j++)
        if (vtx(n, o->v[j])[2] <= z + NAV_LEDGE) return nb;
    return 0xFFFFFFFFu;
}

static void edge_points(u32 id, int k, f32 a[3], f32 b[3]) {
    const Slot *s = &N.slots[id >> SLOT_SHIFT];
    const OskNavTri *t = &s->tris[id & TRI_MASK];
    memcpy(a, vtx(s, t->v[k]), 12);
    memcpy(b, vtx(s, t->v[(k + 1) % 3]), 12);
}

/* An edge midpoint inside a dynamic obstacle (horizontal circle, +-hh vertically) is not crossed. */
static int obst_blocks(const f32 p[3]) {
    for (u32 i = 0; i < N.obst_n; i++) {
        if (!N.obst[i].used) continue;
        const f32 dx = p[0] - N.obst[i].c[0], dy = p[1] - N.obst[i].c[1];
        if (dx * dx + dy * dy <= N.obst[i].r * N.obst[i].r && fabsf(p[2] - N.obst[i].c[2]) <= N.obst[i].hh) return 1;
    }
    return 0;
}

/* The part of p..q (0..1) that lies in cut `c`, made wider by `more`; 0 = none of it. */
static int cut_span(const OskNavCut *c, f32 more, const f32 p[3], const f32 q[3], f32 *t0, f32 *t1) {
    if (fabsf(0.5f * (p[2] + q[2]) - c->c[2]) > c->half[2] + 40.f) return 0;
    const f32 ax[2][2] = {{c->axis[0], c->axis[1]}, {-c->axis[1], c->axis[0]}};
    f32 lo = 0.f, hi = 1.f;
    for (int j = 0; j < 2; j++) {
        const f32 a = (p[0] - c->c[0]) * ax[j][0] + (p[1] - c->c[1]) * ax[j][1], d = (q[0] - p[0]) * ax[j][0] + (q[1] - p[1]) * ax[j][1], h = c->half[j] + more;
        if (fabsf(d) < 1e-4f) { if (fabsf(a) >= h) return 0; continue; }
        const f32 u = (-h - a) / d, v = (h - a) / d;
        if ((u < v ? u : v) > lo) lo = u < v ? u : v;
        if ((u < v ? v : u) < hi) hi = u < v ? v : u;
    }
    if (hi - lo < 1e-4f) return 0;
    *t0 = lo, *t1 = hi;
    return 1;
}
static int cut_crossed(const f32 p[3], const f32 q[3]) {
    f32 a, b;
    for (u32 i = 0; i < N.cut_n; i++) if ((N.search_cuts >> i & 1u) && cut_span(&N.cut[i], 0.f, p, q, &a, &b)) return 1;
    return 0;
}
/* A corner of a cut in the way from p to q that one can go round by: 1 = `by` is it. */
static int cut_corner(const f32 p[3], const f32 q[3], f32 by[3]) {
    const f32 more = N.cfg.agent_radius + 8.f;
    f32 best = 1e18f, a, b;
    for (u32 i = 0; i < N.cut_n; i++) {
        const OskNavCut *c = &N.cut[i];
        if (!(N.search_cuts >> i & 1u) || !cut_span(c, 0.f, p, q, &a, &b)) continue;
        for (int k = 0; k < 4; k++) {
            const f32 u = (k & 1 ? 1.f : -1.f) * (c->half[0] + more), v = (k & 2 ? 1.f : -1.f) * (c->half[1] + more);
            const f32 at[3] = {c->c[0] + u * c->axis[0] - v * c->axis[1], c->c[1] + u * c->axis[1] + v * c->axis[0], 0.5f * (p[2] + q[2])};
            const f32 way = hypotf(at[0] - p[0], at[1] - p[1]) + hypotf(at[0] - q[0], at[1] - q[1]);
            u32 tri;
            f32 z;
            if (way >= best || cut_crossed(p, at) || cut_crossed(at, q) || !locate(at, &tri, &z)) continue;
            best = way, by[0] = at[0], by[1] = at[1], by[2] = z;
        }
    }
    return best < 1e17f;
}
/* Leaves of the edge a..b the wider part beside the cuts. 0 = nobody fits through. */
static int cut_edge(f32 a[3], f32 b[3]) {
    for (u32 i = 0; i < N.cut_n; i++) {
        f32 t0, t1;
        if (!(N.search_cuts >> i & 1u) || !cut_span(&N.cut[i], N.cfg.agent_radius, a, b, &t0, &t1)) continue;
        if (t0 <= 1e-3f && t1 >= 0.999f) return 0;
        const int first = t0 >= 1.f - t1;
        for (int j = 0; j < 3; j++) {
            const f32 at = a[j] + (b[j] - a[j]) * (first ? t0 : t1);
            if (first) b[j] = at; else a[j] = at;
        }
    }
    return 1;
}
/* Those a way from `from` to `to` can keep out of: neither end lies in them. */
static u32 cuts_between(const f32 from[3], const f32 to[3]) {
    u32 m = 0;
    for (u32 i = 0; i < N.cut_n; i++) {
        f32 a, b;
        const f32 f2[3] = {from[0] + 1.f, from[1], from[2]}, t2[3] = {to[0] + 1.f, to[1], to[2]};
        if (!cut_span(&N.cut[i], 0.f, from, f2, &a, &b) && !cut_span(&N.cut[i], 0.f, to, t2, &a, &b)) m |= 1u << i;
    }
    return m;
}
u32 osk_nav_cut_count(void) { return N.cut_n; }
void osk_nav_set_cuts(const OskNavCut *cuts, u32 n) {
    if (n > OSK_NAV_MAX_CUTS) n = OSK_NAV_MAX_CUTS;
    if (n == N.cut_n && (!n || !memcmp(cuts, N.cut, n * sizeof *cuts))) return;
    if (n) memcpy(N.cut, cuts, n * sizeof *cuts);
    N.cut_n = n;
    N.search_cuts = 0; /* (a running search goes on without) */
    cache_clear();
}

/* What people's ways cost (TESV.exe 0xb61640 and after): on the road next to nothing (fPreferredTriangleMultiplier), through water four times as
 * much as on land, into it and out of it five times. (Ralof and Hadvar cut off the road to Riverwood at the Guardian Stones.) */
#define ROAD_COST 0.01f
/* How much the goal draws the search where there are roads. The original's goes by the road's own cost and looks at the whole town that way;
 * at this the share of the way that is road is the same (Whiterun 80 %, Riverwood 66 %), for an eighth of the places looked at. */
#define ROAD_DRAW 0.5f
#define WATER_COST 4.f
#define SHORE_COST 5.f
static u16 tri_flags(u32 id) { return N.slots[id >> SLOT_SHIFT].tris[id & TRI_MASK].flags; }
static f32 cost_factor(u32 id) {
    u16 f = N.slots[id >> SLOT_SHIFT].tris[id & TRI_MASK].flags;
    if (N.search_road) return (f & OSK_NAVT_WATER) ? WATER_COST : (f & OSK_NAVT_PREFERRED) ? ROAD_COST : 1.f;
    return (f & OSK_NAVT_WATER) ? 3.f : (f & OSK_NAVT_PREFERRED) ? 0.8f : 1.f;
}

/* ------------------------------------------------------------------ A* */
static u32 hash_u32(u32 x) { x ^= x >> 16; x *= 0x7feb352du; x ^= x >> 15; x *= 0x846ca68bu; x ^= x >> 16; return x; }

static s32 node_find(u32 id, int create) {
    u32 h = hash_u32(id) & (HASH_CAP - 1);
    for (;;) {
        s32 ni = N.hash[h];
        if (ni < 0) {
            if (!create || N.node_count >= NODE_CAP) return -1;
            ni = (s32)N.node_count++;
            N.hash[h] = ni;
            Node *n = &N.nodes[ni];
            memset(n, 0, sizeof *n);
            n->id = id;
            n->parent = -1;
            n->g = 1e30f;
            return ni;
        }
        if (N.nodes[ni].id == id) return ni;
        h = (h + 1) & (HASH_CAP - 1);
    }
}

static void heap_push(u32 ni) {
    /* re-pushes (a node whose cost improved) can outnumber the nodes: past the array the push is dropped (the node
     * keeps its improved g; if it is already queued its older entry is popped with it) */
    if (N.heap_n >= HEAP_CAP) return;
    u32 i = N.heap_n++;
    N.heap[i] = ni;
    while (i > 0) {
        u32 p = (i - 1) >> 1;
        if (N.nodes[N.heap[p]].f <= N.nodes[N.heap[i]].f) break;
        u32 t = N.heap[p]; N.heap[p] = N.heap[i]; N.heap[i] = t;
        i = p;
    }
}

static u32 heap_pop(void) {
    u32 top = N.heap[0];
    N.heap[0] = N.heap[--N.heap_n];
    u32 i = 0;
    for (;;) {
        u32 l = 2 * i + 1, r = l + 1, m = i;
        if (l < N.heap_n && N.nodes[N.heap[l]].f < N.nodes[N.heap[m]].f) m = l;
        if (r < N.heap_n && N.nodes[N.heap[r]].f < N.nodes[N.heap[m]].f) m = r;
        if (m == i) break;
        u32 t = N.heap[m]; N.heap[m] = N.heap[i]; N.heap[i] = t;
        i = m;
    }
    return top;
}

static int line_crossed(const f32 *a, const f32 *b, const f32 p[3], const f32 q[3]) {
    const f32 dx = b[0] - a[0], dy = b[1] - a[1], ex = q[0] - p[0], ey = q[1] - p[1];
    const f32 s0 = dx * (p[1] - a[1]) - dy * (p[0] - a[0]), s1 = dx * (q[1] - a[1]) - dy * (q[0] - a[0]);
    const f32 t0 = ex * (a[1] - p[1]) - ey * (a[0] - p[0]), t1 = ex * (b[1] - p[1]) - ey * (b[0] - p[0]);
    return (s0 > 0.f) != (s1 > 0.f) && (t0 > 0.f) != (t1 > 0.f);
}
/* Does the way from p to q lead through a door found shut? */
static int shut_crossed(const f32 p[3], const f32 q[3]) {
    if (N.search_hunt == 4) {
        for (u32 i = 0; i < N.gate_n; i++)
            if (fabsf(0.5f * (p[2] + q[2]) - N.gate[i].z) < 160.f && line_crossed(N.gate[i].a, N.gate[i].b, p, q)) return 1;
        return 0;
    }
    for (u32 i = 0; i < SHUT_DOORS; i++) {
        if (N.shut[i].until <= N.updates || (N.search_hunt < 2 && !N.shut[i].locked) || fabsf(0.5f * (p[2] + q[2]) - N.shut[i].z) > 160.f) continue;
        if (line_crossed(N.shut[i].a, N.shut[i].b, p, q)) return 1;
    }
    return 0;
}
/* ... or through a locked one that is not for him? */
static int bar_crossed(const f32 p[3], const f32 q[3]) {
    for (u32 i = 0; i < N.bar_n; i++)
        if (N.search_bars >> i & 1u && fabsf(0.5f * (p[2] + q[2]) - N.bar[i].z) < 130.f && line_crossed(N.bar[i].a, N.bar[i].b, p, q)) return 1;
    return 0;
}
/* Asked for every way he looks for, and the answer goes through owners, factions and what he carries: kept for a while (a door that is
 * unlocked is no bar any more, and with the bars the answers go). */
#define BARS_KEEP 300u /* updates */
static struct { u32 who, at; u64 m; } s_bars_of[64];
static u64 bars_for(u32 who) {
    if (!who || !N.passes || !N.bar_n) return 0;
    const u32 k = (who ^ who >> 6) & 63u;
    if (s_bars_of[k].who == who && N.updates - s_bars_of[k].at < BARS_KEEP) return s_bars_of[k].m;
    u64 m = 0;
    for (u32 i = 0; i < N.bar_n; i++)
        if (!N.passes(N.passes_user, who, N.bar[i].door)) m |= 1ull << i;
    s_bars_of[k].who = who, s_bars_of[k].at = N.updates, s_bars_of[k].m = m;
    return m;
}
static f32 dist3(const f32 *a, const f32 *b) {
    f32 dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
    return sqrtf(dx * dx + dy * dy + dz * dz);
}

static int search_begin(u32 start, const f32 from[3], u32 goal, const f32 to[3]) {
    memset(N.hash, 0xFF, sizeof(s32) * HASH_CAP);
    N.node_count = 0;
    N.heap_n = 0;
    N.goal_id = goal;
    memcpy(N.goal_pos, to, 12);
    N.search_expansions = 0;
    s32 ni = node_find(start, 1);
    Node *n = &N.nodes[ni];
    n->g = 0.f;
    memcpy(n->pos, from, 12);
    N.search_full = 0;
    N.search_h = 0.8f;
    if (N.search_road) { /* (no road about: straight for it) */
        N.search_h = 1.f;
        for (u32 i = 0; i < MAX_SLOTS; i++) if (N.slots[i].state == SLOT_READY && N.slots[i].road) N.search_h = ROAD_DRAW;
    }
    n->f = dist3(from, to) * N.search_h;
    heap_push((u32)ni);
    N.search_active = 1;
    return 1;
}

/* Runs up to `budget` expansions. Returns 1 found (corridor filled), -1 failed, 0 continue. */
static int search_step(u32 budget, u32 *used) {
    u32 done = 0;
    while (done < budget) {
        if (!N.heap_n || N.search_expansions >= N.cfg.max_expansions) { N.search_full = N.heap_n != 0; N.search_active = 0; *used += done; return -1; }
        u32 ci = heap_pop();
        Node *c = &N.nodes[ci];
        if (c->closed) continue;
        c->closed = 1;
        done++;
        N.search_expansions++;
        if (c->id == N.goal_id) {
            u32 len = 0;
            for (s32 k = (s32)ci; k >= 0 && len < CORRIDOR_MAX; k = N.nodes[k].parent) N.corridor[len++] = N.nodes[k].id;
            for (u32 i = 0; i < len / 2; i++) { u32 t = N.corridor[i]; N.corridor[i] = N.corridor[len - 1 - i]; N.corridor[len - 1 - i] = t; }
            N.corridor_len = len;
            N.search_active = 0;
            *used += done;
            return len > 0 ? 1 : -1;
        }
        u32 cid = c->id;
        f32 cpos[3];
        memcpy(cpos, c->pos, 12);
        f32 cg = c->g;
        for (int k = 0; k < 3; k++) {
            u32 nb = neighbour(cid, k);
            if (nb == 0xFFFFFFFFu) continue;
            f32 a[3], b[3], mid[3];
            edge_points(cid, k, a, b);
            if (N.search_cuts && !cut_edge(a, b)) continue;
            for (int j = 0; j < 3; j++) mid[j] = 0.5f * (a[j] + b[j]);
            if (N.obst_n && obst_blocks(mid)) continue; /* a closed door */
            f32 by[3];
            if (N.search_cuts && ((cut_crossed(cpos, mid) && !cut_corner(cpos, mid, by)) ||
                                  (nb == N.goal_id && cut_crossed(mid, N.goal_pos) && !cut_corner(mid, N.goal_pos, by)))) continue;
            if (N.search_bars && (bar_crossed(cpos, mid) || (nb == N.goal_id && bar_crossed(mid, N.goal_pos)))) continue;
            if (N.search_hunt && (shut_crossed(cpos, mid) || (nb == N.goal_id && shut_crossed(mid, N.goal_pos)))) continue;
            const int shore = N.search_road && ((tri_flags(cid) ^ tri_flags(nb)) & OSK_NAVT_WATER);
            f32 g = cg + dist3(cpos, mid) * (shore ? SHORE_COST : cost_factor(cid));
            s32 ni = node_find(nb, 1);
            if (ni < 0) { N.search_full = 1; N.search_active = 0; *used += done; return -1; } /* node pool exhausted */
            Node *n = &N.nodes[ni];
            if (n->closed || g >= n->g) continue;
            n->g = g;
            n->parent = (s32)ci;
            memcpy(n->pos, mid, 12);
            n->f = g + dist3(mid, N.goal_pos) * (nb != N.goal_id ? N.search_h : N.search_road ? cost_factor(nb) : 1.f);
            heap_push((u32)ni);
        }
    }
    *used += done;
    return 0;
}

/* ------------------------------------------------------------------ funnel */
static int shared_edge(u32 a, u32 b, f32 l[3], f32 r[3]) {
    for (int k = 0; k < 3; k++)
        if (neighbour(a, k) == b) {
            f32 p[3], q[3], c[3];
            edge_points(a, k, p, q);
            if (N.search_cuts) cut_edge(p, q);
            tri_centroid(&N.slots[a >> SLOT_SHIFT], a & TRI_MASK, c);
            if (cross2(c, p, q) > 0.f) { memcpy(r, p, 12); memcpy(l, q, 12); }
            else { memcpy(r, q, 12); memcpy(l, p, 12); }
            /* shrink by the agent radius */
            f32 dx = l[0] - r[0], dy = l[1] - r[1], len = sqrtf(dx * dx + dy * dy);
            f32 sh = N.cfg.agent_radius < len * 0.5f - 1.f ? N.cfg.agent_radius : (len * 0.5f - 1.f > 0.f ? len * 0.5f - 1.f : 0.f);
            if (len > 1e-3f) {
                f32 ux = dx / len, uy = dy / len;
                r[0] += ux * sh; r[1] += uy * sh;
                l[0] -= ux * sh; l[1] -= uy * sh;
            }
            return 1;
        }
    return 0;
}

static int veq(const f32 *a, const f32 *b) { f32 dx = a[0] - b[0], dy = a[1] - b[1]; return dx * dx + dy * dy < 0.01f; }

static u32 funnel(const u32 *cor, u32 len, const f32 from[3], const f32 to[3], f32 out[][3], u32 max) {
    f32 L_loc[FUNNEL_LOCAL_CAP][3], R_loc[FUNNEL_LOCAL_CAP][3];
    f32 (*L)[3] = L_loc, (*R)[3] = R_loc;
    f32 (*heap_buf)[3] = NULL;
    u32 cap = FUNNEL_LOCAL_CAP;
    if (len + 1 > FUNNEL_LOCAL_CAP) {
        heap_buf = (f32 (*)[3])malloc((size_t)(len + 1) * 2u * sizeof(f32[3]));
        if (heap_buf) {
            L = heap_buf;
            R = heap_buf + (len + 1);
            cap = len + 1;
        }
    }
    u32 np = 0;
    for (u32 i = 0; i + 1 < len && np + 1 < cap; i++)
        if (shared_edge(cor[i], cor[i + 1], L[np], R[np])) np++;
    memcpy(L[np], to, 12);
    memcpy(R[np], to, 12);
    np++;
    u32 n = 0;
    f32 apex[3], left[3], right[3];
    memcpy(apex, from, 12); memcpy(left, from, 12); memcpy(right, from, 12);
    u32 li = 0, ri = 0;
    for (u32 i = 0; i < np && n < max; i++) {
        const f32 *l = L[i], *r = R[i];
        /* right side */
        if (cross2(apex, right, r) >= 0.f) {
            if (veq(apex, right) || cross2(apex, left, r) < 0.f) { memcpy(right, r, 12); ri = i; }
            else {
                memcpy(out[n++], left, 12);
                memcpy(apex, left, 12);
                memcpy(right, apex, 12);
                ri = li;
                i = li;
                continue;
            }
        }
        /* left side */
        if (cross2(apex, left, l) <= 0.f) {
            if (veq(apex, left) || cross2(apex, right, l) > 0.f) { memcpy(left, l, 12); li = i; }
            else {
                memcpy(out[n++], right, 12);
                memcpy(apex, right, 12);
                memcpy(left, apex, 12);
                li = ri;
                i = ri;
                continue;
            }
        }
    }
    if (n < max && (n == 0 || !veq(out[n - 1], to))) memcpy(out[n++], to, 12);
    free(heap_buf);
    return n;
}

/* Skyrim FUN_00b8eeb0 vertical step / slope check: dz^2 <= max(slope^2 * horiz^2, fSmoothingStepHeight^2). */
static int step_slope_ok(const f32 p0[3], const f32 p1[3]) {
    const f32 dx = p1[0] - p0[0], dy = p1[1] - p0[1], dz = p1[2] - p0[2];
    const f32 h2 = dx * dx + dy * dy;
    const f32 slope_sq = NAV_SMOOTHING_SLOPE * NAV_SMOOTHING_SLOPE * h2;
    const f32 step_sq = NAV_SMOOTHING_STEP_HEIGHT * NAV_SMOOTHING_STEP_HEIGHT;
    const f32 lim = slope_sq > step_sq ? slope_sq : step_sq;
    return dz * dz <= lim;
}

static f32 tri_z_at(const Slot *s, u32 t, f32 x, f32 y) {
    const OskNavTri *tr = &s->tris[t];
    const f32 *a = vtx(s, tr->v[0]), *b = vtx(s, tr->v[1]), *c = vtx(s, tr->v[2]);
    const f32 p[3] = {x, y, 0.f};
    const f32 d0 = cross2(a, b, p), d1 = cross2(b, c, p), d2 = cross2(c, a, p);
    const f32 area = d0 + d1 + d2;
    if (fabsf(area) < 1e-6f) return (a[2] + b[2] + c[2]) / 3.f;
    return (d1 * a[2] + d2 * b[2] + d0 * c[2]) / area;
}

static int corridor_has_water(const u32 *cor, u32 len) {
    for (u32 i = 0; i < len; i++) {
        const Slot *s = &N.slots[cor[i] >> SLOT_SHIFT];
        if (s->tris[cor[i] & TRI_MASK].flags & OSK_NAVT_WATER) return 1;
    }
    return 0;
}

/* 2D walk along a -> b through triangle neighbours starting in `start`: 1 when the segment stays on the navmesh,
 * obeys Skyrim's fSmoothingStepHeight (25 u) / slope rule at every edge crossing, and does not enter water unless
 * `allow_water` is set (source A* corridor already used water). cost (may be NULL): of walking it. */
static int seg_cost(u32 start, const f32 a[3], const f32 b[3], int allow_water, f32 *cost) {
    u32 t = start;
    f32 last = -1.f;
    f32 prev[3] = {a[0], a[1], a[2]}, sum = 0.f;
    const f32 whole = cost ? dist3(a, b) : 0.f;
    {
        const Slot *s0 = &N.slots[t >> SLOT_SHIFT];
        if (!allow_water && (s0->tris[t & TRI_MASK].flags & OSK_NAVT_WATER)) return 0;
        f32 z0;
        if (tri_contains(s0, t & TRI_MASK, a, &z0)) prev[2] = z0;
    }
    for (int step = 0; step < 1024; step++) {
        const Slot *s = &N.slots[t >> SLOT_SHIFT];
        const OskNavTri *tr = &s->tris[t & TRI_MASK];
        if (!allow_water && (tr->flags & OSK_NAVT_WATER)) return 0;
        f32 z;
        if (tri_contains(s, t & TRI_MASK, b, &z)) {
            const f32 end_p[3] = {b[0], b[1], z};
            if (cost) *cost = sum + whole * (1.f - (last > 0.f ? last : 0.f)) * cost_factor(t);
            return step_slope_ok(prev, end_p) && fabsf(z - b[2]) <= NAV_SMOOTHING_STEP_HEIGHT;
        }
        int exit_k = -1;
        f32 best = last, best_u = 0.f;
        for (int k = 0; k < 3; k++) {
            const f32 *p = vtx(s, tr->v[k]), *q = vtx(s, tr->v[(k + 1) % 3]);
            f32 rx = b[0] - a[0], ry = b[1] - a[1], sx = q[0] - p[0], sy = q[1] - p[1];
            f32 den = rx * sy - ry * sx;
            if (fabsf(den) < 1e-9f) continue;
            f32 px = p[0] - a[0], py = p[1] - a[1];
            f32 ts = (px * sy - py * sx) / den, us = (px * ry - py * rx) / den;
            if (us < -1e-4f || us > 1.0001f || ts <= best + 1e-6f || ts > 1.0001f) continue;
            best = ts;
            best_u = us < 0.f ? 0.f : us > 1.f ? 1.f : us;
            exit_k = k;
        }
        if (exit_k < 0) return 0;
        const f32 *ep = vtx(s, tr->v[exit_k]), *eq = vtx(s, tr->v[(exit_k + 1) % 3]);
        const f32 cross[3] = {ep[0] + (eq[0] - ep[0]) * best_u, ep[1] + (eq[1] - ep[1]) * best_u,
                              ep[2] + (eq[2] - ep[2]) * best_u};
        if (!step_slope_ok(prev, cross)) return 0;
        u32 nb = neighbour(t, exit_k);
        if (nb == 0xFFFFFFFFu) return 0;
        const Slot *ns = &N.slots[nb >> SLOT_SHIFT];
        if (!allow_water && (ns->tris[nb & TRI_MASK].flags & OSK_NAVT_WATER)) return 0;
        const f32 nb_z = tri_z_at(ns, nb & TRI_MASK, cross[0], cross[1]);
        const f32 edz = nb_z - cross[2];
        if (edz * edz > NAV_SMOOTHING_STEP_HEIGHT * NAV_SMOOTHING_STEP_HEIGHT) return 0;
        prev[0] = cross[0];
        prev[1] = cross[1];
        prev[2] = nb_z;
        if (cost && best > 0.f) sum += whole * (best - (last > 0.f ? last : 0.f)) * cost_factor(t);
        last = best;
        t = nb;
    }
    return 0;
}

static int seg_on_mesh(u32 start, const f32 a[3], const f32 b[3], int allow_water) { return seg_cost(start, a, b, allow_water, NULL); }

/* A straight segment passing through a dynamic obstacle (2D closest point inside the circle, height overlap). */
static int seg_obst(const f32 a[3], const f32 b[3]) {
    const f32 dx = b[0] - a[0], dy = b[1] - a[1], l2 = dx * dx + dy * dy;
    for (u32 i = 0; i < N.obst_n; i++) {
        if (!N.obst[i].used) continue;
        const f32 *c = N.obst[i].c;
        f32 t = l2 > 1e-6f ? ((c[0] - a[0]) * dx + (c[1] - a[1]) * dy) / l2 : 0.f;
        t = t < 0.f ? 0.f : t > 1.f ? 1.f : t;
        const f32 px = a[0] + dx * t - c[0], py = a[1] + dy * t - c[1], pz = a[2] + (b[2] - a[2]) * t - c[2];
        if (px * px + py * py <= N.obst[i].r * N.obst[i].r && fabsf(pz) <= N.obst[i].hh) return 1;
    }
    return 0;
}

/* Nothing that the running search keeps out of lies across it. */
static int seg_free(const f32 a[3], const f32 b[3]) {
    return !(N.obst_n && seg_obst(a, b)) && !(N.search_hunt && shut_crossed(a, b)) && !(N.search_bars && bar_crossed(a, b)) && !(N.search_cuts && cut_crossed(a, b));
}
/* The points a way goes by, ROAD_PTS of them at most: what it costs from one to the next. */
#define ROAD_PTS 64
static void leg_costs(u32 tri, const f32 from[3], f32 pts[][3], u32 n, int allow_water, f32 *cost) {
    const f32 *a = from;
    for (u32 i = 0; i < n; a = pts[i++]) {
        u32 next = tri;
        const int on = locate(pts[i], &next, NULL);
        if (!seg_cost(tri, a, pts[i], allow_water, &cost[i])) cost[i] = dist3(a, pts[i]) * fminf(cost_factor(tri), cost_factor(next));
        if (on) tri = next;
    }
}
/* Drops waypoints that a straight walk on the navmesh can skip (corridors from A* over edge midpoints are not always
 * the one that contains the straight line). */
static u32 shortcut(u32 start_tri, const f32 from[3], f32 pts[][3], u32 n, int allow_water) {
    if (n < 2) return n;
    f32 cur[3];
    u32 cur_tri = start_tri, out = 0;
    memcpy(cur, from, 12);
    u32 i = 0;
    f32 leg[ROAD_PTS];
    const int road = N.search_road && n <= ROAD_PTS; /* only what is no dearer than the way itself: not across the bend of a road */
    if (road) leg_costs(start_tri, from, pts, n, allow_water, leg);
    while (i < n) {
        u32 far = i;
        f32 c = 0.f, way = 0.f;
        for (u32 j = i; road && j < n; j++) way += leg[j];
        for (u32 j = n - 1; j > i; way -= road ? leg[j] : 0.f, j--)
            if (seg_cost(cur_tri, cur, pts[j], allow_water, road ? &c : NULL) && (!road || c <= way * 1.01f + 1.f) && seg_free(cur, pts[j])) { far = j; break; }
        memcpy(pts[out], pts[far], 12);
        memcpy(cur, pts[far], 12);
        out++;
        if (far + 1 >= n) break;
        u32 id;
        if (!locate(cur, &id, NULL)) { /* keep the rest as is */
            for (u32 k = far + 1; k < n; k++) memcpy(pts[out++], pts[k], 12);
            break;
        }
        cur_tri = id;
        i = far + 1;
    }
    return out;
}

/* ... and goes round the corners of what cuts it. */
static u32 round_cuts(const f32 from[3], f32 pts[][3], u32 n, u32 max) {
    f32 by[3];
    for (u32 i = 0; N.search_cuts && i < n && n < max; i++) {
        const f32 *p = i ? pts[i - 1] : from;
        if (!cut_crossed(p, pts[i]) || !cut_corner(p, pts[i], by)) continue;
        memmove(pts[i + 1], pts[i], (size_t)(n - i) * 12);
        memcpy(pts[i], by, 12);
        n++, i++;
    }
    return n;
}

/* ------------------------------------------------------------------ cache */
static CacheEntry *cache_get(u32 s, u32 g) { /* (of the ways of the running search's kind) */
    for (u32 i = 0; i < CACHE_ENTRIES; i++)
        if (N.cache[i].len && N.cache[i].start == s && N.cache[i].goal == g && N.cache[i].road == (u32)N.search_road) { N.cache[i].stamp = ++N.cache_stamp; return &N.cache[i]; }
    return NULL;
}

static void cache_put(u32 s, u32 g, const u32 *cor, u32 len) {
    if (len == 0 || len > CACHE_CORRIDOR_MAX) return;
    CacheEntry *e = &N.cache[0];
    for (u32 i = 1; i < CACHE_ENTRIES; i++)
        if (N.cache[i].stamp < e->stamp) e = &N.cache[i];
    e->start = s;
    e->goal = g;
    e->len = len;
    e->road = (u32)N.search_road;
    e->stamp = ++N.cache_stamp;
    memcpy(e->tris, cor, len * 4);
}

/* ------------------------------------------------------------------ API */
void osk_nav_default_config(OskNavConfig *c) {
    memset(c, 0, sizeof *c);
    c->max_cells = 32;
    c->ext_radius = 2;
    c->expansions_per_frame = 1024;
#ifdef __vita__
    c->us_per_frame = 2000; /* (1024 places looked at with doors shut and tables in the way: 20 ms) */
#endif
    c->max_expansions = 4000;
    c->agent_radius = 24.f;
    c->loads_per_update = 2;
}

OskResult osk_nav_init(const OskNavConfig *cfg) {
    osk_nav_shutdown();
    memset(&N, 0, sizeof N);
    if (cfg) N.cfg = *cfg;
    else osk_nav_default_config(&N.cfg);
    if (!N.cfg.max_cells || N.cfg.max_cells > MAX_SLOTS) N.cfg.max_cells = N.cfg.max_cells ? MAX_SLOTS : 32;
    if (!N.cfg.expansions_per_frame) N.cfg.expansions_per_frame = 1024;
    if (!N.cfg.max_expansions || N.cfg.max_expansions > NODE_CAP) N.cfg.max_expansions = N.cfg.max_expansions ? NODE_CAP : 4000;
    if (!N.cfg.loads_per_update) N.cfg.loads_per_update = 2;
    N.nodes = (Node *)malloc(sizeof(Node) * NODE_CAP);
    N.hash = (s32 *)malloc(sizeof(s32) * HASH_CAP);
    N.heap = (u32 *)malloc(sizeof(u32) * NODE_CAP * 3);
    N.corridor = (u32 *)malloc(sizeof(u32) * CORRIDOR_MAX);
    if (!N.nodes || !N.hash || !N.heap || !N.corridor) {
        free(N.nodes); free(N.hash); free(N.heap); free(N.corridor);
        memset(&N, 0, sizeof N);
        return OSK_ERR_NOMEM;
    }
    N.tracked = sizeof(Node) * NODE_CAP + sizeof(s32) * HASH_CAP + sizeof(u32) * NODE_CAP * 3 + sizeof(u32) * CORRIDOR_MAX;
    osk_mem_track(OSK_MEM_ACTORS, (ptrdiff_t)N.tracked);
    N.ok = 1;
    return OSK_OK;
}

static void route_drop(void);
void osk_nav_shutdown(void) {
    if (!N.ok) return;
    for (u32 i = 0; i < MAX_SLOTS; i++)
        if (N.slots[i].state != SLOT_FREE || N.slots[i].key) slot_free(&N.slots[i]);
    if (osk_stream_initialized()) {
        for (u32 spin = 0;; spin++) {
            int busy = 0;
            for (u32 i = 0; i < MAX_SLOTS && !busy; i++)
                if (N.slots[i].state == SLOT_LOADING && N.slots[i].sid) busy = 1;
            if (!busy) break;
            if (spin == 20000) OSK_LOGW("nav: osk_nav_shutdown still draining slow IO");
            osk_stream_pump(10000);
            osk_thread_sleep_us(100);
        }
    }
    route_drop();
    free(N.nodes); free(N.hash); free(N.heap); free(N.corridor);
    osk_mem_track(OSK_MEM_ACTORS, -(ptrdiff_t)(sizeof(Node) * NODE_CAP + sizeof(s32) * HASH_CAP +
                                               sizeof(u32) * NODE_CAP * 3 + sizeof(u32) * CORRIDOR_MAX));
    memset(&N, 0, sizeof N);
}

static void route_drop(void) {
    if (!N.route) return;
    free(N.route);
    osk_mem_track(OSK_MEM_ACTORS, -(ptrdiff_t)N.route_size);
    N.route = NULL;
}
static void route_load(u32 world) {
    OskPak *pak = NULL;
    const OskPakEntry *e = world ? osk_assets_find(osk_nav_route_key(world), &pak) : NULL;
    route_drop();
    N.route_world = world;
    if (!e || e->size < sizeof(OskNavRouteHeader) || !(N.route = (u8 *)malloc(e->size))) return;
    N.route_size = e->size;
    osk_mem_track(OSK_MEM_ACTORS, (ptrdiff_t)e->size);
    const OskNavRouteHeader *h = (const OskNavRouteHeader *)N.route;
    if (osk_pak_read_sync(pak, e, 0, N.route, e->size) != (s64)e->size || h->magic != OSK_NAV_ROUTE_MAGIC || h->node_count > 0xFFFFu ||
        sizeof *h + (u64)h->node_count * sizeof(OskNavRouteNode) + (u64)h->link_count * sizeof(OskNavRouteLink) > e->size)
        route_drop();
}

typedef struct RouteHeap { f32 f; u32 node; } RouteHeap;
static void route_push(RouteHeap *h, u32 *n, f32 f, u32 node) {
    u32 i = (*n)++;
    for (; i && h[(i - 1) / 2].f > f; i = (i - 1) / 2) h[i] = h[(i - 1) / 2];
    h[i].f = f, h[i].node = node;
}
static RouteHeap route_pop(RouteHeap *h, u32 *n) {
    const RouteHeap top = h[0], last = h[--*n];
    u32 i = 0;
    for (u32 c = 1; c < *n; i = c, c = 2 * c + 1) {
        if (c + 1 < *n && h[c + 1].f < h[c].f) c++;
        if (h[c].f >= last.f) break;
        h[i] = h[c];
    }
    h[i] = last;
    return top;
}
static f32 route_dist(const f32 *a, const f32 *b) { /* a climb costs twice */
    const f32 x = a[0] - b[0], y = a[1] - b[1], z = 2.f * (a[2] - b[2]);
    return sqrtf(x * x + y * y + z * z);
}
int osk_nav_route_held(u32 world) { return N.ok && N.route && N.route_world == world; }
u32 osk_nav_route(const f32 from[3], const f32 to[3], f32 pts[][3], u32 max) {
    if (!N.ok || !N.route || !max) return 0;
    const OskNavRouteHeader *h = (const OskNavRouteHeader *)N.route;
    const OskNavRouteNode *nd = (const OskNavRouteNode *)(h + 1);
    const OskNavRouteLink *ln = (const OskNavRouteLink *)(nd + h->node_count);
    const u32 n = h->node_count;
    u32 goal = 0, start[3], starts = 0, hn = 0;
    f32 gd = 1e30f, sd[3];
    for (u32 i = 0; i < n; i++) {
        const f32 d = route_dist(nd[i].pos, to);
        if (d < gd) gd = d, goal = i;
        const f32 s = route_dist(nd[i].pos, from);
        u32 k = starts < 3 ? starts++ : 3;
        for (; k && sd[k - 1] > s; k--)
            if (k < 3) sd[k] = sd[k - 1], start[k] = start[k - 1];
        if (k < 3) sd[k] = s, start[k] = i;
    }
    if (!starts || gd > 12000.f || sd[0] > 12000.f) return 0;
    f32 *g = (f32 *)malloc(n * sizeof *g);
    u16 *prev = (u16 *)malloc(n * sizeof *prev);
    RouteHeap *q = (RouteHeap *)malloc((h->link_count + 4u) * sizeof *q);
    u32 out = 0;
    if (g && prev && q) {
        for (u32 i = 0; i < n; i++) g[i] = 1e30f;
        for (u32 k = 0; k < starts; k++) { /* it may have to go round to the nearest one */
            g[start[k]] = 1.5f * sd[k];
            prev[start[k]] = (u16)start[k];
            route_push(q, &hn, g[start[k]] + 0.8f * dist3(nd[start[k]].pos, to), start[k]);
        }
        int found = 0;
        while (hn && !found) {
            const RouteHeap t = route_pop(q, &hn);
            if (t.node == goal) { found = 1; break; }
            if (t.f > g[t.node] + 0.8f * dist3(nd[t.node].pos, to) + 1.f) continue;
            for (u32 l = 0; l < nd[t.node].link_count; l++) {
                const OskNavRouteLink *k = &ln[nd[t.node].link_first + l];
                const f32 c = g[t.node] + 8.f * (f32)k->cost;
                if (k->node >= n || c >= g[k->node] - 0.01f || hn >= h->link_count + 4u) continue;
                g[k->node] = c;
                prev[k->node] = (u16)t.node;
                route_push(q, &hn, c + 0.8f * dist3(nd[k->node].pos, to), k->node);
            }
        }
        if (found) {
            u32 len = 1, a = goal;
            for (; prev[a] != a && len < n; a = prev[a]) len++;
            u32 skip = 0; /* the first place can lie behind it */
            if (len > 1) {
                u32 b = goal;
                while (prev[b] != a) b = prev[b];
                if (dist3(from, nd[b].pos) < dist3(nd[a].pos, nd[b].pos)) skip = 1;
            }
            for (u32 i = len, c = goal; i-- > skip; c = prev[c])
                if (i - skip < max) memcpy(pts[i - skip], nd[c].pos, sizeof pts[0]);
            out = len - skip < max ? len - skip : max;
            if (out < max) memcpy(pts[out++], to, sizeof pts[0]);
        }
    }
    free(g);
    free(prev);
    free(q);
    return out;
}

void osk_nav_set_location(u32 world, u32 cell) {
    if (!N.ok) return;
    if (N.world == world && N.cell == (world ? 0u : cell) && (world || cell)) return;
    memset(N.obst, 0, sizeof N.obst); /* the old location's doors */
    N.obst_n = 0;
    memset(N.shut, 0, sizeof N.shut);
    for (u32 i = 0; i < N.cfg.max_cells; i++)
        if (N.slots[i].state != SLOT_FREE) slot_free(&N.slots[i]);
    for (u32 i = 0; i < MAX_TICKETS; i++)
        if (N.tickets[i].state == TK_QUEUED || N.tickets[i].state == TK_RUNNING) N.tickets[i].state = TK_FAILED;
    N.search_active = 0;
    N.cut_n = N.search_cuts = 0;
    N.bar_n = 0, N.search_bars = 0;
    if (world && N.route_world != world) route_load(world); /* (indoors the one outside is kept: for who walks there meanwhile) */
    N.world = world;
    N.cell = world ? 0u : cell;
    if (!world && cell) slot_load(0, cell, 0); /* T-P4: streamed (was a sync read on the game thread) */
}

OskResult osk_nav_load_memory(const void *payload, u32 size) {
    if (!N.ok) return OSK_ERR_GENERIC;
    for (u32 i = 0; i < N.cfg.max_cells; i++)
        if (N.slots[i].state != SLOT_FREE) slot_free(&N.slots[i]);
    Slot *s = &N.slots[0];
    s->data = (u8 *)malloc(size + 16);
    if (!s->data) return OSK_ERR_NOMEM;
    memcpy(s->data, payload, size);
    s->size = size;
    N.tracked += size;
    N.stats.bytes += size;
    osk_mem_track(OSK_MEM_ACTORS, (ptrdiff_t)size);
    const OskNavHeader *h = (const OskNavHeader *)payload;
    s->world = h->world;
    s->cell = h->cell;
    s->key = osk_nav_cell_key(h->world, h->cell);
    slot_bind(s);
    N.world = h->world;
    N.cell = h->world ? 0u : h->cell;
    return s->state == SLOT_READY ? OSK_OK : OSK_ERR_FORMAT;
}

static void stream_cells(const f32 focus[3]) {
    if (!N.world || !focus) return;
    s32 cx = (s32)floorf(focus[0] / OSK_CELL_SIZE), cy = (s32)floorf(focus[1] / OSK_CELL_SIZE), R = N.cfg.ext_radius;
    /* drop far cells */
    for (u32 i = 0; i < N.cfg.max_cells; i++) {
        Slot *s = &N.slots[i];
        if (s->state == SLOT_FREE) continue;
        s32 gx = (s16)(s->cell >> 16), gy = (s16)(s->cell & 0xFFFF);
        if (s->world != N.world || abs(gx - cx) > R + 1 || abs(gy - cy) > R + 1) slot_free(s);
    }
    /* all of them here, or not in the game: looked for again when he is in another cell, else now and then */
    static struct { u32 world, at; s32 cx, cy; } done;
    if (done.world == N.world && done.cx == cx && done.cy == cy && N.updates - done.at < 16u) return;
    u32 issued = 0;
    for (s32 r = 0; r <= R && issued < N.cfg.loads_per_update; r++) /* nearest rings first */
        for (s32 y = cy - r; y <= cy + r && issued < N.cfg.loads_per_update; y++)
            for (s32 x = cx - r; x <= cx + r && issued < N.cfg.loads_per_update; x++) {
                if (abs(x - cx) != r && abs(y - cy) != r) continue;
                u64 key = osk_nav_cell_key(N.world, osk_rec_grid_key(x, y));
                if (slot_find(key) || !osk_assets_find(key, NULL)) continue;
                if (slot_load(N.world, osk_rec_grid_key(x, y), 0)) issued++;
            }
    done.world = issued ? 0u : N.world, done.at = N.updates, done.cx = cx, done.cy = cy;
}

static void ticket_finish(Ticket *t, const u32 *cor, u32 len) {
    const int allow_water = corridor_has_water(cor, len);
    u32 n = shortcut(cor[0], t->from, t->pts, funnel(cor, len, t->from, t->to, t->pts, OSK_NAV_MAX_PATH), allow_water);
    n = round_cuts(t->from, t->pts, n, OSK_NAV_MAX_PATH);
    if (t->snapped && n > 0 && !veq(t->pts[0], t->from)) {
        u32 keep = n < OSK_NAV_MAX_PATH ? n : OSK_NAV_MAX_PATH - 1;
        memmove(t->pts[1], t->pts[0], (size_t)keep * 12);
        memcpy(t->pts[0], t->from, 12);
        n = keep + 1;
    }
    t->n = n;
    t->state = t->n ? TK_DONE : TK_FAILED;
}

void osk_nav_update(const f32 focus[3]) {
    if (!N.ok) return;
    u64 t0 = osk_time_us();
    N.updates++;
    stream_cells(focus);
    static int trace = -1;
    if (trace < 0) trace = getenv("OSK_NAV_TRACE") != NULL;
    u32 used = 0;
    while (used < N.cfg.expansions_per_frame) {
        if (used && N.cfg.us_per_frame && osk_time_us() - t0 >= N.cfg.us_per_frame) break; /* the rest next time */
        if (!N.search_active) { /* start the next queued ticket */
            Ticket *t = NULL;
            u32 ti = 0;
            for (u32 i = 0; i < MAX_TICKETS; i++)
                if (N.tickets[i].state == TK_QUEUED) { t = &N.tickets[i]; ti = i; break; }
            if (!t) break;
            u32 s, g;
            f32 zs, zg, snap[3];
            N.stats.queries++;
            t->snapped = 0;
            int has_s = locate(t->from, &s, &zs);
            if (!has_s && locate_within(t->from, 512.f, 160.f, &s, &zs, snap)) {
                memcpy(t->from, snap, 12);
                t->snapped = 1;
                has_s = 1;
            }
            int has_g = locate(t->to, &g, &zg);
            if (!has_g && locate_within(t->to, 256.f, 160.f, &g, &zg, snap)) {
                memcpy(t->to, snap, 12);
                has_g = 1;
            }
            used++; /* (finding the two ends takes its time as well) */
            if (!has_s || !has_g) { t->state = TK_FAILED; N.stats.queries_failed++; continue; }
            t->from[2] = zs;
            t->to[2] = zg;
            N.search_hunt = t->hunt;
            N.search_bars = bars_for(t->who);
            N.search_cuts = t->uncut ? 0u : cuts_between(t->from, t->to);
            N.search_road = t->road;
            /* as in the original (bUseStraightLineCheckFirst, 0xb66780): straight there if one can walk so, be there a road or not */
            if (t->road && !t->leg && s != g && seg_on_mesh(s, t->from, t->to, 0) && seg_free(t->from, t->to)) { u32 c1[1] = {g}; ticket_finish(t, c1, 1); continue; }
            const CacheEntry *ce = t->hunt || N.search_bars ? NULL : cache_get(s, g);
            if (ce) { N.stats.cache_hits++; ticket_finish(t, ce->tris, ce->len); continue; }
            if (s == g && t->firm && N.search_bars && bar_crossed(t->from, t->to)) { t->state = TK_BARRED; continue; }
            if (s == g) { u32 c1[1] = {s}; ticket_finish(t, c1, 1); continue; }
            t->state = TK_RUNNING;
            N.search_ticket = ti;
            search_begin(s, t->from, g, t->to);
        }
        Ticket *t = &N.tickets[N.search_ticket];
        const u32 most = N.cfg.us_per_frame ? 48u : N.cfg.expansions_per_frame, left = used < N.cfg.expansions_per_frame ? N.cfg.expansions_per_frame - used : 1u;
        int r = search_step(left < most ? left : most, &used);
        if (r == 0) continue;
        if (t->state != TK_RUNNING) continue; /* cancelled meanwhile */
        if (trace) OSK_LOGI("nav: %s after %u places, for %08x%s, (%.0f %.0f %.0f) to (%.0f %.0f %.0f)", r > 0 ? "way" : "none", (unsigned)N.search_expansions, (unsigned)t->who, N.search_cuts ? " round tables" : "", (double)t->from[0], (double)t->from[1], (double)t->from[2], (double)t->to[0], (double)t->to[1], (double)t->to[2]);
        if (r > 0) {
            u32 s = N.corridor[0], g = N.corridor[N.corridor_len - 1];
            if (!t->hunt && !N.search_bars) cache_put(s, g, N.corridor, N.corridor_len);
            ticket_finish(t, N.corridor, N.corridor_len);
        } else if (t->road && N.search_full) { /* too far for that: as the crow flies, more or less */
            t->road = 0, t->state = TK_QUEUED;
        } else if (N.search_cuts) {
            t->uncut = 1, t->state = TK_QUEUED;
            if (trace) {
                u32 best = 0;
                for (u32 i = 1; i < N.node_count; i++) if (dist3(N.nodes[i].pos, t->to) < dist3(N.nodes[best].pos, t->to)) best = i;
                OSK_LOGI("nav: no way round the %u cuts from (%.0f %.0f %.0f) to (%.0f %.0f %.0f): %u places, as far as (%.0f %.0f)", N.cut_n, (double)t->from[0], (double)t->from[1], (double)t->from[2],
                         (double)t->to[0], (double)t->to[1], (double)t->to[2], N.search_expansions, (double)N.nodes[best].pos[0], (double)N.nodes[best].pos[1]);
            }
        } else if (N.search_bars) {
            if (t->firm) t->state = TK_BARRED;
            else t->who = 0, t->uncut = 0, t->state = TK_QUEUED;
        } else {
            t->state = TK_FAILED;
            N.stats.queries_failed++;
        }
    }
    N.stats.expansions_last = used;
    u32 q = 0, loaded = 0, pending = 0;
    for (u32 i = 0; i < MAX_TICKETS; i++) q += N.tickets[i].state == TK_QUEUED || N.tickets[i].state == TK_RUNNING;
    for (u32 i = 0; i < N.cfg.max_cells; i++) { loaded += N.slots[i].state == SLOT_READY; pending += N.slots[i].state == SLOT_LOADING; }
    N.stats.queue = q;
    N.stats.cells_loaded = loaded;
    N.stats.cells_pending = pending;
    N.stats.update_us = (u32)(osk_time_us() - t0);
}

int osk_nav_locate(const f32 p[3], f32 *out_z) {
    u32 id;
    return N.ok && locate(p, &id, out_z);
}
int osk_nav_over(const f32 p[3], f32 *out_z) {
    u32 id;
    return N.ok && locate_within(p, 1.f, 160.f, &id, out_z, NULL);
}

int osk_nav_stands(const f32 p[3]) {
    for (int k = 0; k < 9; k++) {
        const f32 a = 0.7853982f * (f32)k, r = k < 8 ? 32.f : 0.f, q[3] = {p[0] + sinf(a) * r, p[1] + cosf(a) * r, p[2]};
        f32 z;
        if (osk_nav_over(q, &z) && fabsf(z - p[2]) < 40.f) return 1;
    }
    return 0;
}
int osk_nav_is_at(u32 world, u32 cell) { return N.ok && N.world == world && N.cell == (world ? 0u : cell); }

int osk_nav_footing(const f32 p[3], f32 radius, int (*solid)(void *user, const f32 c[3]), void *user, f32 out[3]) {
    struct { f32 score, c[3]; } near[24];
    u32 n = 0;
    if (!N.ok) return 0;
    for (u32 si = 0; si < N.cfg.max_cells; si++) {
        const Slot *s = &N.slots[si];
        if (s->state != SLOT_READY) continue;
        const OskNavHeader *h = s->h;
        if (p[0] < h->bmin[0] - radius || p[1] < h->bmin[1] - radius || p[0] > h->bmax[0] + radius || p[1] > h->bmax[1] + radius) continue;
        for (u32 t = 0; t < h->tri_count; t++) {
            if (s->tris[t].flags & OSK_NAVT_WATER) continue;
            f32 c[3];
            tri_centroid(s, t, c);
            const f32 dx = c[0] - p[0], dy = c[1] - p[1], dz = c[2] - p[2], d2 = dx * dx + dy * dy;
            if (d2 > radius * radius) continue;
            const f32 sc = d2 + 4.f * dz * dz;
            if (n == OSK_ARRAY_COUNT(near) && sc >= near[n - 1].score) continue;
            u32 k = n < OSK_ARRAY_COUNT(near) ? n++ : n - 1;
            for (; k > 0 && near[k - 1].score > sc; k--) near[k] = near[k - 1];
            near[k].score = sc;
            memcpy(near[k].c, c, 12);
        }
    }
    for (u32 k = 0; k < n; k++)
        if (solid(user, near[k].c)) {
            memcpy(out, near[k].c, 12);
            return 1;
        }
    return 0;
}

u32 osk_nav_request(const f32 from[3], const f32 to[3]) {
    if (!N.ok) return 0;
    u32 a, b;
    if ((!locate(from, &a, NULL) && !locate_within(from, 512.f, 160.f, &a, NULL, NULL)) ||
        (!locate(to, &b, NULL) && !locate_within(to, 256.f, 160.f, &b, NULL, NULL)))
        return 0;
    for (u32 i = 0; i < MAX_TICKETS; i++) {
        Ticket *t = &N.tickets[i];
        if (t->state != TK_FREE) continue;
        t->state = TK_QUEUED;
        t->snapped = t->hunt = t->uncut = t->firm = t->road = t->leg = 0;
        t->who = 0;
        t->gen++;
        if (!t->gen) t->gen = 1;
        memcpy(t->from, from, 12);
        memcpy(t->to, to, 12);
        t->n = 0;
        return ((u32)t->gen << 8) | (i + 1);
    }
    return 0;
}
static u32 keep_to_road(u32 tk) {
    if (tk) N.tickets[(tk & 0xFFu) - 1u].road = 1;
    return tk;
}
u32 osk_nav_request_marker(const f32 from[3], const f32 to[3]) {
    const u32 tk = osk_nav_request(from, to);
    u32 id;
    f32 on[3];
    if (tk) return keep_to_road(tk);
    if (!N.ok || locate(to, &id, NULL) || locate_within(to, 256.f, 160.f, &id, NULL, NULL) || !locate_within(to, 256.f, 512.f, &id, NULL, on)) return 0;
    return keep_to_road(osk_nav_request(from, on));
}
void osk_nav_ticket_leg(u32 tk) {
    const u32 i = (tk & 0xFFu) - 1u;
    if (tk && i < MAX_TICKETS) N.tickets[i].leg = 1;
}
u32 osk_nav_request_hunt(const f32 from[3], const f32 to[3], int opens) {
    const u32 tk = osk_nav_request(from, to);
    int any = 0;
    for (u32 i = 0; i < SHUT_DOORS; i++) any |= N.shut[i].until > N.updates;
    if (tk) N.tickets[(tk & 0xFFu) - 1u].hunt = (u8)(!any ? 0 : opens ? 1 : 2);
    return tk;
}
void osk_nav_set_bars(const OskNavBar *b, u32 n, OskNavPassFn passes, void *user) {
    N.passes = passes, N.passes_user = user;
    n = n < OSK_NAV_MAX_BARS ? n : OSK_NAV_MAX_BARS;
    if (n == N.bar_n && (!n || !memcmp(N.bar, b, n * sizeof *b))) return;
    if (n) memcpy(N.bar, b, n * sizeof *b);
    N.bar_n = n;
    memset(s_bars_of, 0, sizeof s_bars_of);
    if (N.search_active && N.search_bars) { /* (its bits are of the old ones: once more) */
        N.search_active = 0;
        if (N.tickets[N.search_ticket].state == TK_RUNNING) N.tickets[N.search_ticket].state = TK_QUEUED;
    }
}
void osk_nav_ticket_who(u32 tk, u32 who, int firm) {
    const u32 i = (tk & 0xFFu) - 1u;
    if (tk && i < MAX_TICKETS) N.tickets[i].who = who, N.tickets[i].firm = (u8)(firm != 0);
}
void osk_nav_shut_door(const f32 p[3], const f32 n[2], int locked) {
    const f32 l = sqrtf(n[0] * n[0] + n[1] * n[1]);
    if (!N.ok || l < 0.1f) return;
    u32 at = 0;
    int again = 0;
    for (u32 i = 0; i < SHUT_DOORS; i++) {
        const f32 mx = 0.5f * (N.shut[i].a[0] + N.shut[i].b[0]) - p[0], my = 0.5f * (N.shut[i].a[1] + N.shut[i].b[1]) - p[1];
        if (N.shut[i].until > N.updates && mx * mx + my * my < 64.f * 64.f && fabsf(N.shut[i].z - p[2]) < 100.f) { at = i, again = 1; break; } /* that one again */
        if (N.shut[i].until < N.shut[at].until) at = i;
    }
    const f32 tx = -n[1] / l * 200.f, ty = n[0] / l * 200.f; /* (the leaf of the widest: 260 across, found anywhere on it) */
    N.shut[at].a[0] = p[0] - tx, N.shut[at].a[1] = p[1] - ty, N.shut[at].b[0] = p[0] + tx, N.shut[at].b[1] = p[1] + ty;
    N.shut[at].locked = (u8)(locked || (again && N.shut[at].locked));
    N.shut[at].z = p[2], N.shut[at].until = N.updates + SHUT_UPDATES;
}

void osk_nav_set_gates(const OskNavGate *g, u32 n) {
    N.gate_n = n < OSK_NAV_MAX_GATES ? n : OSK_NAV_MAX_GATES;
    if (N.gate_n) memcpy(N.gate, g, N.gate_n * sizeof *g);
}
int osk_nav_gated(void) { return N.gated; }

static Ticket *ticket_of(u32 tk) {
    u32 i = (tk & 0xFF) - 1;
    if (!tk || i >= MAX_TICKETS || N.tickets[i].gen != (u16)(tk >> 8)) return NULL;
    return &N.tickets[i];
}

int osk_nav_poll(u32 tk, f32 pts[][3], u32 max, u32 *n) {
    Ticket *t = ticket_of(tk);
    if (!t || t->state == TK_FREE) return -1;
    if (t->state == TK_QUEUED || t->state == TK_RUNNING) return 0;
    if (t->state == TK_FAILED) { t->state = TK_FREE; return -1; }
    if (t->state == TK_BARRED) { t->state = TK_FREE; return -2; }
    u32 k = t->n < max ? t->n : max;
    memcpy(pts, t->pts, (size_t)k * 12);
    *n = k;
    t->state = TK_FREE;
    return 1;
}

void osk_nav_cancel(u32 tk) {
    Ticket *t = ticket_of(tk);
    if (!t) return;
    /* the ticket whose search is running: stop that search too, or osk_nav_update kept expanding it and then wrote
     * its result into a ticket that may since have been handed out again */
    if (N.search_active && t == &N.tickets[N.search_ticket]) N.search_active = 0;
    t->state = TK_FREE;
}

static OskNavRefStateFn s_ref_state_fn; /* outside N: survives osk_nav_init */
static void *s_ref_state_user;
void osk_nav_set_ref_state_fn(OskNavRefStateFn fn, void *user) {
    s_ref_state_fn = fn;
    s_ref_state_user = user;
}

u32 osk_nav_find_path(const f32 from[3], const f32 to[3], f32 pts[][3], u32 max) {
    if (!N.ok) return 0;
    u64 t0 = osk_time_us();
    u32 s, g;
    f32 a[3], b[3], snap[3];
    memcpy(a, from, 12);
    memcpy(b, to, 12);
    N.stats.queries++;
    int snapped = 0;
    int has_s = locate(a, &s, &a[2]);
    if (!has_s && locate_within(a, 512.f, 160.f, &s, &a[2], snap)) {
        memcpy(a, snap, 12);
        snapped = 1;
        has_s = 1;
    }
    int has_g = locate(b, &g, &b[2]);
    if (!has_g && locate_within(b, 256.f, 160.f, &g, &b[2], snap)) {
        memcpy(b, snap, 12);
        has_g = 1;
    }
    if (!has_g && !N.world) { /* a pull chain hangs higher: from the floor under it (Nightcaller Temple's 0009ef2e, 280 up). Outdoors that
                               * is a storey without a map: Helgen's inn, into which he leaps from the tower, and not the street below */
        const f32 low[3] = {to[0], to[1], to[2] - 320.f};
        if (locate_within(low, 64.f, 160.f, &g, &b[2], snap)) memcpy(b, snap, 12), has_g = 1;
    }
    if (has_g && b[2] > to[2] + 90.f) { /* (only the floor above it: a thing on a counter is reached from the floor it stands on) */
        const f32 low[3] = {to[0], to[1], to[2] - 90.f};
        u32 under;
        f32 z;
        if (locate_within(low, 192.f, 89.f, &under, &z, snap)) g = under, memcpy(b, snap, 12), b[2] = z;
    }
    if (!has_s || !has_g) { N.stats.queries_failed++; return 0; }
    u32 n = 0;
    N.search_road = 0;
    if (s == g) {
        N.search_cuts = 0;
        u32 c1[1] = {s};
        n = funnel(c1, 1, a, b, pts, max);
    } else {
        int was = N.search_active; /* a synchronous query aborts a running ticket search: requeue it */
        if (was && N.tickets[N.search_ticket].state == TK_RUNNING) N.tickets[N.search_ticket].state = TK_QUEUED;
        int r;
        const u32 cuts = cuts_between(a, b);
        N.gated = 0;
        N.search_bars = 0;
        N.search_hunt = N.gate_n ? 4 : 0;
        for (N.search_cuts = cuts;;) { /* round everything, through the cuts, through what is shut */
            search_begin(s, a, g, b);
            u32 used = 0;
            while ((r = search_step(N.cfg.max_expansions, &used)) == 0) {}
            if (r > 0) break;
            if (N.search_cuts) N.search_cuts = 0;
            else if (N.search_hunt) N.search_hunt = 0, N.gated = 1, N.search_cuts = cuts;
            else break;
        }
        if (r > 0) n = round_cuts(a, pts, shortcut(s, a, pts, funnel(N.corridor, N.corridor_len, a, b, pts, max),
                                corridor_has_water(N.corridor, N.corridor_len)), max);
        else N.stats.queries_failed++;
    }
    if (snapped && n > 0 && max > 0 && !veq(pts[0], a)) {
        u32 keep = n < max ? n : max - 1;
        if (keep) memmove(pts[1], pts[0], (size_t)keep * 12);
        memcpy(pts[0], a, 12);
        n = keep + 1;
    }
    u32 us = (u32)(osk_time_us() - t0);
    if (us > N.stats.max_query_us) N.stats.max_query_us = us;
    return n;
}

u32 osk_nav_furniture(const f32 p[3], f32 radius, u32 kind_mask, OskNavFurnView *out, u32 max) {
    u32 n = 0;
    if (!N.ok) return 0;
    f32 r2 = radius * radius;
    for (u32 si = 0; si < N.cfg.max_cells && n < max; si++) {
        const Slot *s = &N.slots[si];
        if (s->state != SLOT_READY) continue;
        for (u32 i = 0; i < s->h->furn_count && n < max; i++) {
            const OskNavFurn *f = &s->furn[i];
            /* the live state (Enable()/Disable() by a script, enable parents) wins over the converter's flag */
            const int st = s_ref_state_fn && f->ref ? s_ref_state_fn(s_ref_state_user, f->ref) : -1;
            if (st == 1 || (st != 0 && (f->flags & OSK_FURNF_DISABLED))) continue;
            if (!((kind_mask ? kind_mask : ~(1u << OSK_FURN_MARKER)) & (1u << f->kind))) continue;
            f32 dx = f->pos[0] - p[0], dy = f->pos[1] - p[1], dz = f->pos[2] - p[2];
            if (dx * dx + dy * dy > r2 || fabsf(dz) > 384.f) continue;
            out[n].furn = f;
            out[n].markers = s->markers + f->marker_first;
            out[n].cell_slot = si;
            n++;
        }
    }
    return n;
}

const OskNavFurn *osk_nav_furniture_ref(u32 ref) {
    for (u32 si = 0; N.ok && ref && si < N.cfg.max_cells; si++)
        for (u32 i = 0; N.slots[si].state == SLOT_READY && i < N.slots[si].h->furn_count; i++)
            if (N.slots[si].furn[i].ref == ref) return &N.slots[si].furn[i];
    return NULL;
}

const OskNavStats *osk_nav_stats(void) { return &N.stats; }

/* ------------------------------------------------------------------ dynamic obstacles, water */
u32 osk_nav_add_obstacle(const f32 pos[3], f32 radius, f32 half_height) {
    if (!pos || radius <= 0.f) return 0;
    u32 i = 0;
    while (i < N.obst_n && N.obst[i].used) i++;
    if (i >= OSK_NAV_MAX_OBSTACLES) return 0;
    if (i == N.obst_n) N.obst_n++;
    memcpy(N.obst[i].c, pos, 12);
    N.obst[i].r = radius;
    N.obst[i].hh = half_height > 0.f ? half_height : 128.f;
    N.obst[i].gen = ++N.obst_gen;
    N.obst[i].body_handle = 0u;
    N.obst[i].used = 1;
    cache_clear(); /* cached corridors may run through it */
    return (i + 1u) | ((N.obst[i].gen & 0xFFFFu) << 16);
}
void osk_nav_remove_obstacle(u32 h) {
    const u32 i = (h & 0xFFFFu) - 1u;
    if (!h || i >= N.obst_n || !N.obst[i].used || (N.obst[i].gen & 0xFFFFu) != (h >> 16)) return;
    N.obst[i].used = 0;
    while (N.obst_n && !N.obst[N.obst_n - 1].used) N.obst_n--;
    cache_clear();
}
void osk_nav_clear_obstacles(void) {
    if (!N.obst_n) return;
    memset(N.obst, 0, sizeof N.obst);
    N.obst_n = 0;
    cache_clear();
}
u32 osk_nav_obstacle_count(void) {
    u32 n = 0;
    for (u32 i = 0; i < N.obst_n; i++) n += N.obst[i].used;
    return n;
}
int osk_nav_blocked(const f32 p[3]) { return p && N.obst_n && obst_blocks(p); }

int osk_nav_water(const f32 p[3], f32 *surface_z) {
    u32 id;
    f32 z;
    if (!p || !locate_within(p, 64.f, 512.f, &id, &z, NULL)) return 0;
    if (!(N.slots[id >> SLOT_SHIFT].tris[id & TRI_MASK].flags & OSK_NAVT_WATER)) return 0;
    if (surface_z) *surface_z = z;
    return 1;
}

f32 osk_nav_area_near(const f32 p[3], f32 radius) {
    if (!N.ok || !p || !(radius > 0.f)) return 0.f;
    const f32 r2 = radius * radius;
    u32 seen[64];
    u32 nseen = 0;
    f32 area = 0.f;
    for (u32 si = 0; si < N.cfg.max_cells; si++) {
        const Slot *s = &N.slots[si];
        if (s->state != SLOT_READY || !s->h->grid_w) continue;
        const OskNavHeader *h = s->h;
        if (p[0] < h->bmin[0] - radius || p[1] < h->bmin[1] - radius || p[0] > h->bmax[0] + radius || p[1] > h->bmax[1] + radius)
            continue;
        s32 gx = (s32)floorf((p[0] - h->bmin[0]) / h->grid_cell), gy = (s32)floorf((p[1] - h->bmin[1]) / h->grid_cell);
        s32 gr = h->grid_cell > 1.f ? (s32)ceilf(radius / h->grid_cell) : 1;
        if (gr < 1) gr = 1;
        s32 y0 = gy - gr < 0 ? 0 : gy - gr, y1 = gy + gr >= h->grid_h ? h->grid_h - 1 : gy + gr;
        s32 x0 = gx - gr < 0 ? 0 : gx - gr, x1 = gx + gr >= h->grid_w ? h->grid_w - 1 : gx + gr;
        for (s32 y = y0; y <= y1; y++)
            for (s32 x = x0; x <= x1; x++) {
                u32 b = (u32)y * h->grid_w + (u32)x;
                for (u32 k = s->grid[b]; k < s->grid[b + 1]; k++) {
                    u32 t = s->grid_tris[k];
                    const OskNavTri *tr = &s->tris[t];
                    if (tr->flags & OSK_NAVT_WATER) continue;
                    const u32 tid = (si << SLOT_SHIFT) | t;
                    int dup = 0;
                    for (u32 m = 0; m < nseen; m++)
                        if (seen[m] == tid) { dup = 1; break; }
                    if (dup) continue;
                    f32 c[3];
                    tri_centroid(s, t, c);
                    const f32 dx = c[0] - p[0], dy = c[1] - p[1];
                    if (dx * dx + dy * dy > r2 || fabsf(c[2] - p[2]) > 160.f) continue;
                    if (nseen < 64) seen[nseen++] = tid;
                    const f32 *va = vtx(s, tr->v[0]), *vb = vtx(s, tr->v[1]), *vc = vtx(s, tr->v[2]);
                    area += 0.5f * fabsf(cross2(va, vb, vc));
                }
            }
    }
    return area;
}

/* ------------------------------------------------------------------ Havok-body navcut hooks */
u32 osk_nav_add_body_obstacle(u32 body_handle, const f32 pos[3], f32 radius, f32 half_height) {
    if (!body_handle || !pos || radius <= 0.f) return 0u;
    for (u32 i = 0; i < N.obst_n; i++) {
        if (N.obst[i].used && N.obst[i].body_handle == body_handle) {
            osk_nav_update_body_obstacle(body_handle, pos, radius, half_height);
            return (i + 1u) | ((N.obst[i].gen & 0xFFFFu) << 16);
        }
    }
    u32 h = osk_nav_add_obstacle(pos, radius, half_height);
    if (h) {
        u32 idx = (h & 0xFFFFu) - 1u;
        if (idx < OSK_NAV_MAX_OBSTACLES) N.obst[idx].body_handle = body_handle;
    }
    return h;
}

void osk_nav_update_body_obstacle(u32 body_handle, const f32 pos[3], f32 radius, f32 half_height) {
    if (!body_handle || !pos) return;
    for (u32 i = 0; i < N.obst_n; i++) {
        if (!N.obst[i].used || N.obst[i].body_handle != body_handle) continue;
        const f32 dx = pos[0] - N.obst[i].c[0], dy = pos[1] - N.obst[i].c[1], dz = pos[2] - N.obst[i].c[2];
        const f32 nr = radius > 0.f ? radius : N.obst[i].r;
        const f32 nhh = half_height > 0.f ? half_height : N.obst[i].hh;
        const int moved = (dx * dx + dy * dy + dz * dz > 64.f) || fabsf(nr - N.obst[i].r) > 4.f;
        memcpy(N.obst[i].c, pos, 12);
        N.obst[i].r = nr;
        N.obst[i].hh = nhh;
        if (moved) cache_clear();
        return;
    }
}

void osk_nav_remove_body_obstacle(u32 body_handle) {
    if (!body_handle) return;
    for (u32 i = 0; i < N.obst_n; i++) {
        if (!N.obst[i].used || N.obst[i].body_handle != body_handle) continue;
        N.obst[i].used = 0;
        N.obst[i].body_handle = 0u;
        while (N.obst_n && !N.obst[N.obst_n - 1].used) N.obst_n--;
        cache_clear();
        return;
    }
}

/* ------------------------------------------------------------------ Multi-cell door-link stitching */
int osk_nav_register_door_link(const OskNavDoorEdge *edge) {
    if (!edge || !edge->door_ref) return 0;
    for (u32 i = 0; i < N.door_edge_n; i++) {
        if (N.door_edges[i].door_ref == edge->door_ref) {
            N.door_edges[i] = *edge;
            return 1;
        }
    }
    if (N.door_edge_n >= OSK_NAV_MAX_DOOR_EDGES) return 0;
    N.door_edges[N.door_edge_n++] = *edge;
    return 1;
}

void osk_nav_clear_door_links(void) {
    N.door_edge_n = 0u;
}

u32 osk_nav_door_link_count(void) {
    return N.door_edge_n;
}

static int nav_space_eq(u32 w1, u32 c1, u32 w2, u32 c2) {
    return w1 ? (w1 == w2 && c2 == 0u) : (w2 == 0u && c1 == c2);
}

u32 osk_nav_find_door_route(u32 from_world, u32 from_cell, const f32 from_pos[3],
                            u32 to_world, u32 to_cell, const f32 to_pos[3],
                            int allow_locked, OskNavDoorEdge *out_hops, u32 max_hops) {
    if (nav_space_eq(from_world, from_cell, to_world, to_cell) || !N.door_edge_n || !out_hops || !max_hops)
        return 0u;
    /* Dijkstra over door edges (node i = state after taking door_edges[i]). Zero heap allocation. */
    f32 dist[OSK_NAV_MAX_DOOR_EDGES];
    s16 prev[OSK_NAV_MAX_DOOR_EDGES];
    u8 vis[OSK_NAV_MAX_DOOR_EDGES];
    const u32 n = N.door_edge_n;
    for (u32 i = 0; i < n; i++) {
        dist[i] = 1e30f;
        prev[i] = -1;
        vis[i] = 0;
        const OskNavDoorEdge *e = &N.door_edges[i];
        if (e->locked && !allow_locked) continue;
        if (nav_space_eq(e->from_world, e->from_cell, from_world, from_cell)) {
            f32 d = 0.f;
            if (from_pos) {
                const f32 dx = e->from_pos[0] - from_pos[0], dy = e->from_pos[1] - from_pos[1];
                d = sqrtf(dx * dx + dy * dy);
            }
            dist[i] = d + (e->cost > 0.f ? e->cost : 256.f);
        }
    }

    s32 best_goal = -1;
    f32 best_total = 1e30f;
    for (u32 iter = 0; iter < n; iter++) {
        s32 u = -1;
        f32 bd = 1e30f;
        for (u32 i = 0; i < n; i++) {
            if (!vis[i] && dist[i] < bd) { bd = dist[i]; u = (s32)i; }
        }
        if (u < 0) break;
        vis[u] = 1;
        const OskNavDoorEdge *eu = &N.door_edges[u];
        if (nav_space_eq(eu->to_world, eu->to_cell, to_world, to_cell)) {
            f32 tail = 0.f;
            if (to_pos) {
                const f32 dx = to_pos[0] - eu->to_pos[0], dy = to_pos[1] - eu->to_pos[1];
                tail = sqrtf(dx * dx + dy * dy);
            }
            if (dist[u] + tail < best_total) {
                best_total = dist[u] + tail;
                best_goal = u;
            }
            continue;
        }
        for (u32 v = 0; v < n; v++) {
            if (vis[v]) continue;
            const OskNavDoorEdge *ev = &N.door_edges[v];
            if (ev->locked && !allow_locked) continue;
            if (!nav_space_eq(eu->to_world, eu->to_cell, ev->from_world, ev->from_cell)) continue;
            const f32 dx = ev->from_pos[0] - eu->to_pos[0], dy = ev->from_pos[1] - eu->to_pos[1];
            const f32 w = sqrtf(dx * dx + dy * dy) + (ev->cost > 0.f ? ev->cost : 256.f);
            if (dist[u] + w < dist[v]) {
                dist[v] = dist[u] + w;
                prev[v] = (s16)u;
            }
        }
    }
    if (best_goal < 0) return 0u;
    u32 chain[OSK_NAV_MAX_DOOR_EDGES];
    u32 len = 0u;
    for (s32 cur = best_goal; cur >= 0 && len < OSK_NAV_MAX_DOOR_EDGES; cur = prev[cur]) {
        chain[len++] = (u32)cur;
    }
    u32 out_n = len < max_hops ? len : max_hops;
    for (u32 k = 0; k < out_n; k++) {
        out_hops[k] = N.door_edges[chain[len - 1u - k]];
    }
    return out_n;
}

/* ------------------------------------------------------------------ Tactical cover-edge query */
int osk_nav_find_cover(const f32 actor_pos[3], const f32 threat_pos[3], f32 search_radius,
                       OskNavCoverLosFn los_fn, void *los_user, f32 out_cover_pos[3]) {
    if (!N.ok || !actor_pos || !threat_pos || !out_cover_pos || !(search_radius > 0.f)) return 0;
    const f32 r2 = search_radius * search_radius;
    const f32 t_eye[3] = {threat_pos[0], threat_pos[1], threat_pos[2] + 96.f};
    f32 best_score = -1e30f;
    f32 best_pos[3] = {0.f, 0.f, 0.f};
    int found = 0;
    u32 checked = 0u;

    for (u32 si = 0; si < N.cfg.max_cells && checked < 64u; si++) {
        const Slot *s = &N.slots[si];
        if (s->state != SLOT_READY || !s->h->grid_w) continue;
        const OskNavHeader *h = s->h;
        if (actor_pos[0] < h->bmin[0] - search_radius || actor_pos[1] < h->bmin[1] - search_radius ||
            actor_pos[0] > h->bmax[0] + search_radius || actor_pos[1] > h->bmax[1] + search_radius)
            continue;
        s32 gx = (s32)floorf((actor_pos[0] - h->bmin[0]) / h->grid_cell);
        s32 gy = (s32)floorf((actor_pos[1] - h->bmin[1]) / h->grid_cell);
        s32 gr = h->grid_cell > 1.f ? (s32)ceilf(search_radius / h->grid_cell) : 1;
        if (gr < 1) gr = 1;
        s32 y0 = gy - gr < 0 ? 0 : gy - gr, y1 = gy + gr >= h->grid_h ? h->grid_h - 1 : gy + gr;
        s32 x0 = gx - gr < 0 ? 0 : gx - gr, x1 = gx + gr >= h->grid_w ? h->grid_w - 1 : gx + gr;

        for (s32 y = y0; y <= y1 && checked < 64u; y++) {
            for (s32 x = x0; x <= x1 && checked < 64u; x++) {
                const u32 b = (u32)y * h->grid_w + (u32)x;
                for (u32 k = s->grid[b]; k < s->grid[b + 1] && checked < 64u; k++) {
                    const u32 t = s->grid_tris[k];
                    const OskNavTri *tr = &s->tris[t];
                    if (tr->flags & OSK_NAVT_WATER) continue;
                    /* Look for triangles with a boundary edge (neighbor == -1, i.e. wall/pillar/cover edge). */
                    int cover_edge = -1;
                    for (int e = 0; e < 3; e++) {
                        if (tr->n[e] == -1) { cover_edge = e; break; }
                    }
                    if (cover_edge < 0) continue;
                    f32 c[3];
                    tri_centroid(s, t, c);
                    const f32 adx = c[0] - actor_pos[0], ady = c[1] - actor_pos[1];
                    const f32 ad2 = adx * adx + ady * ady;
                    if (ad2 > r2 || fabsf(c[2] - actor_pos[2]) > 192.f) continue;
                    if (N.obst_n && obst_blocks(c)) continue;
                    checked++;

                    /* Candidate cover spot slightly inset from the boundary edge midpoint toward the triangle center. */
                    const f32 *va = vtx(s, tr->v[cover_edge]);
                    const f32 *vb = vtx(s, tr->v[(cover_edge + 1) % 3]);
                    f32 mid[3] = {0.5f * (va[0] + vb[0]), 0.5f * (va[1] + vb[1]), 0.5f * (va[2] + vb[2])};
                    f32 cand[3] = {mid[0] * 0.7f + c[0] * 0.3f, mid[1] * 0.7f + c[1] * 0.3f, c[2]};
                    /* Outward edge normal (CCW triangle: right-hand normal of va->vb points outward into wall/cover). */
                    f32 ex = vb[0] - va[0], ey = vb[1] - va[1];
                    f32 el = sqrtf(ex * ex + ey * ey);
                    if (el < 1e-3f) continue;
                    f32 nx = ey / el, ny = -ex / el; /* points from triangle interior toward wall */
                    f32 tx = threat_pos[0] - cand[0], ty = threat_pos[1] - cand[1];
                    f32 td = sqrtf(tx * tx + ty * ty);
                    if (td < 1.f) continue;
                    /* Wall sits between actor and threat when outward normal points toward threat (dot > 0). */
                    const f32 align = (nx * tx + ny * ty) / td;
                    f32 score = align * 200.f - sqrtf(ad2) * 0.35f + (td > 256.f ? 60.f : -80.f);
                    if (los_fn) {
                        const f32 c_eye[3] = {cand[0], cand[1], cand[2] + 80.f};
                        if (!los_fn(los_user, t_eye, c_eye)) score += 500.f; /* verified occluded! */
                        else score -= 150.f;
                    }
                    if (!found || score > best_score) {
                        best_score = score;
                        memcpy(best_pos, cand, 12);
                        found = 1;
                    }
                }
            }
        }
    }
    if (!found) return 0;
    memcpy(out_cover_pos, best_pos, 12);
    return 1;
}

#include "actor/nav_gap.inc.h"
