#include "game/collision.h"
#include "game/actor_sweep.h"

#include <string.h>

#include <osk/mesh.h>

#include "game/game_math.h"

#define CELL_VERTS OSK_TERRAIN_CELL_VERTS
#define CELL_QUADS (CELL_VERTS - 1)
#define BUCKET_SIZE 512.0f
#define BUCKET_HEADS 1024u
#define LARGE_BUCKET_LIMIT 64
#define LEAF_TRIS 4
#define BVH_STACK 64
#define NIL 0xFFFFFFFFu

typedef struct Cell {
    s32 gx, gy;
    u8 used, has_terrain, has_water, landless;
    f32 water;
    f32 zmin, zmax;
    u32 diag[8];
    f32 height[CELL_VERTS * CELL_VERTS];
    u64 texture[4 * OSK_TERRAIN_QUAD_LAYERS]; /* by quadrant and layer */
    u8 top[4][OSK_TERRAIN_QUAD_VERTS * OSK_TERRAIN_QUAD_VERTS]; /* the layer that shows most at each vertex */
} Cell;

typedef struct Instance {
    const OskColShape *shape; /* NULL = free slot */
    f32 world[12], inverse[12];
    f32 min[3], max[3];
    s32 bx0, by0, bx1, by1;
    u32 group, owner;
    u32 next;                 /* free list, or large list */
    u8 large;
    u8 unseen;                /* rays pass */
} Instance;

typedef struct Node {
    u32 inst, next;
    s32 bx, by;
} Node;

struct OskCollisionWorld {
    OskCollisionConfig cfg;
    Cell *cells;
    Instance *inst;
    Node *nodes;
    u32 free_inst, free_node, free_node_count, large_head;
    u32 inst_high; /* one past the highest slot ever used */
    int exterior;
    int has_default_water;
    f32 default_water;
    u32 heads[BUCKET_HEADS];
    u32 revision; /* bumped whenever terrain or instances change (osk_collision_revision) */
    OskCollisionHoleFn hole_fn; /* land not drawn (osk_collision_set_hole_fn), NULL = none */
    void *hole_user;
    OskCollisionWaterFn water_fn;
    void *water_user;
};

/* ======================== shapes ======================== */

size_t osk_colshape_size(u32 vert_count, u32 tri_count) {
    return sizeof(OskColShape) + (size_t)(tri_count + 1) * sizeof(OskColNode) +
           (size_t)vert_count * 12 + (size_t)tri_count * 6 + 16;
}

size_t osk_colshape_scratch_size(u32 tri_count) { return (size_t)tri_count * sizeof(u32); }

typedef struct Builder {
    const f32 *verts;
    const u16 *idx;
    u32 *order;
    OskColNode *nodes;
    u32 node_count;
} Builder;

static f32 tri_centroid(const Builder *b, u32 tri, int axis) {
    const u16 *i = &b->idx[tri * 3];
    return b->verts[i[0] * 3 + axis] + b->verts[i[1] * 3 + axis] + b->verts[i[2] * 3 + axis];
}

/* Quickselect (Hoare partition): order[nth] gets the nth smallest centroid on `axis`. */
static void select_nth(Builder *b, u32 lo, u32 hi, u32 nth, int axis) {
    while (hi - lo > 1) {
        f32 pivot = tri_centroid(b, b->order[lo + (hi - 1 - lo) / 2], axis);
        s32 i = (s32)lo - 1, j = (s32)hi;
        for (;;) {
            do i++; while (tri_centroid(b, b->order[i], axis) < pivot);
            do j--; while (tri_centroid(b, b->order[j], axis) > pivot);
            if (i >= j) break;
            u32 t = b->order[i];
            b->order[i] = b->order[j];
            b->order[j] = t;
        }
        u32 split = (u32)j + 1;
        if (nth < split) hi = split;
        else lo = split;
    }
}

static void build_node(Builder *b, u32 first, u32 count) {
    OskColNode *n = &b->nodes[b->node_count++];
    f32 cmin[3] = { 1e30f, 1e30f, 1e30f }, cmax[3] = { -1e30f, -1e30f, -1e30f };
    for (int a = 0; a < 3; a++) { n->min[a] = 1e30f; n->max[a] = -1e30f; }
    for (u32 t = first; t < first + count; t++) {
        u32 tri = b->order[t];
        for (int a = 0; a < 3; a++) {
            for (int k = 0; k < 3; k++) {
                f32 v = b->verts[b->idx[tri * 3 + k] * 3 + a];
                n->min[a] = gm_minf(n->min[a], v);
                n->max[a] = gm_maxf(n->max[a], v);
            }
            f32 c = tri_centroid(b, tri, a);
            cmin[a] = gm_minf(cmin[a], c);
            cmax[a] = gm_maxf(cmax[a], c);
        }
    }
    if (count <= LEAF_TRIS) {
        n->first = first;
        n->count = count;
        return;
    }
    int axis = 0;
    if (cmax[1] - cmin[1] > cmax[axis] - cmin[axis]) axis = 1;
    if (cmax[2] - cmin[2] > cmax[axis] - cmin[axis]) axis = 2;
    u32 half = count / 2;
    select_nth(b, first, first + count, first + half, axis);
    n->count = 0;
    build_node(b, first, half);
    n->first = b->node_count;
    build_node(b, first + half, count - half);
}

const OskColShape *osk_colshape_build(void *mem, size_t mem_size, const f32 *verts, u32 vert_count,
                                      const u16 *indices, u32 tri_count, void *scratch, size_t scratch_size) {
    if (!mem || !verts || !indices || !scratch || !tri_count || !vert_count || vert_count > 65535u) return NULL;
    if (mem_size < osk_colshape_size(vert_count, tri_count) || scratch_size < osk_colshape_scratch_size(tri_count))
        return NULL;
    if ((uintptr_t)mem & 3u) return NULL;
    for (u32 i = 0; i < tri_count * 3; i++)
        if (indices[i] >= vert_count) return NULL;

    OskColShape *s = (OskColShape *)mem;
    memset(s, 0, sizeof(*s));
    s->magic = OSK_COLSHAPE_MAGIC;
    s->vert_count = vert_count;
    s->tri_count = tri_count;
    s->node_offset = (u32)sizeof(OskColShape);

    Builder b = { verts, indices, (u32 *)scratch, (OskColNode *)((u8 *)mem + s->node_offset), 0 };
    for (u32 i = 0; i < tri_count; i++) b.order[i] = i;
    build_node(&b, 0, tri_count);
    s->node_count = b.node_count;
    memcpy(s->min, b.nodes[0].min, sizeof(s->min));
    memcpy(s->max, b.nodes[0].max, sizeof(s->max));

    s->vert_offset = s->node_offset + b.node_count * (u32)sizeof(OskColNode);
    memcpy((u8 *)mem + s->vert_offset, verts, (size_t)vert_count * 12);
    s->index_offset = s->vert_offset + vert_count * 12;
    u16 *out = (u16 *)((u8 *)mem + s->index_offset);
    for (u32 t = 0; t < tri_count; t++) memcpy(&out[t * 3], &indices[b.order[t] * 3], 6);
    return s;
}

int osk_colshape_ok(const OskColShape *s, u32 size) {
    if (size < sizeof *s || s->magic != OSK_COLSHAPE_MAGIC || !s->tri_count || !s->node_count || (s->node_offset & 3u) ||
        (s->vert_offset & 3u) || (s->index_offset & 1u) || (u64)s->node_offset + (u64)s->node_count * sizeof(OskColNode) > size ||
        (u64)s->vert_offset + (u64)s->vert_count * 12u > size || (u64)s->index_offset + (u64)s->tri_count * 6u > size)
        return 0;
    const OskColNode *n = (const OskColNode *)((const u8 *)s + s->node_offset);
    for (u32 i = 0; i < s->node_count; i++) /* children come after their box: a walk down ends */
        if (n[i].count ? n[i].first > s->tri_count || n[i].count > s->tri_count - n[i].first : n[i].first <= i + 1u || n[i].first >= s->node_count) return 0;
    const u16 *ix = (const u16 *)((const u8 *)s + s->index_offset);
    for (u32 i = 0; i < s->tri_count * 3u; i++)
        if (ix[i] >= s->vert_count) return 0;
    return 1;
}

/* ======================== world ======================== */

static size_t world_layout(const OskCollisionConfig *c, size_t *cells, size_t *inst, size_t *nodes) {
    size_t off = OSK_ALIGN_UP(sizeof(struct OskCollisionWorld), (size_t)16);
    *cells = off;
    off = OSK_ALIGN_UP(off + sizeof(Cell) * c->max_cells, (size_t)16);
    *inst = off;
    off = OSK_ALIGN_UP(off + sizeof(Instance) * c->max_instances, (size_t)16);
    *nodes = off;
    off += sizeof(Node) * c->max_bucket_nodes;
    return off;
}

size_t osk_collision_world_size(const OskCollisionConfig *cfg) {
    size_t a, b, c;
    return world_layout(cfg, &a, &b, &c) + 16;
}

OskCollisionWorld *osk_collision_world_init(void *mem, size_t mem_size, const OskCollisionConfig *cfg) {
    if (!mem || mem_size < osk_collision_world_size(cfg)) return NULL;
    u8 *base = (u8 *)OSK_ALIGN_UP((uintptr_t)mem, (uintptr_t)16);
    OskCollisionWorld *w = (OskCollisionWorld *)base;
    size_t cells, inst, nodes;
    world_layout(cfg, &cells, &inst, &nodes);
    memset(w, 0, sizeof(*w));
    w->cfg = *cfg;
    w->cells = (Cell *)(base + cells);
    w->inst = (Instance *)(base + inst);
    w->nodes = (Node *)(base + nodes);
    osk_collision_world_clear(w);
    return w;
}

void osk_collision_world_clear(OskCollisionWorld *w) {
    memset(w->cells, 0, sizeof(Cell) * w->cfg.max_cells);
    memset(w->inst, 0, sizeof(Instance) * w->cfg.max_instances);
    for (u32 i = 0; i < w->cfg.max_instances; i++) w->inst[i].next = i + 1 < w->cfg.max_instances ? i + 1 : NIL;
    for (u32 i = 0; i < w->cfg.max_bucket_nodes; i++)
        w->nodes[i].next = i + 1 < w->cfg.max_bucket_nodes ? i + 1 : NIL;
    w->free_inst = w->cfg.max_instances ? 0 : NIL;
    w->free_node = w->cfg.max_bucket_nodes ? 0 : NIL;
    w->free_node_count = w->cfg.max_bucket_nodes;
    w->large_head = NIL;
    w->inst_high = 0;
    w->has_default_water = 0;
    for (u32 i = 0; i < BUCKET_HEADS; i++) w->heads[i] = NIL;
    w->revision++;
}

u32 osk_collision_revision(const OskCollisionWorld *w) { return w->revision; }

void osk_collision_set_exterior(OskCollisionWorld *w, int exterior) { w->exterior = exterior; }

/* ---- cells ---- */

static Cell *find_cell(const OskCollisionWorld *w, s32 gx, s32 gy) {
    for (u32 i = 0; i < w->cfg.max_cells; i++) {
        Cell *c = &w->cells[i];
        if (c->used && c->gx == gx && c->gy == gy) return c;
    }
    return NULL;
}

static Cell *get_cell(OskCollisionWorld *w, s32 gx, s32 gy) {
    Cell *c = find_cell(w, gx, gy);
    if (c) return c;
    for (u32 i = 0; i < w->cfg.max_cells; i++) {
        c = &w->cells[i];
        if (!c->used) {
            memset(c, 0, sizeof(*c));
            c->used = 1;
            c->gx = gx;
            c->gy = gy;
            return c;
        }
    }
    return NULL;
}

int osk_collision_add_terrain_heights(OskCollisionWorld *w, s32 gx, s32 gy, const f32 *heights,
                                      const u32 *diag_bits) {
    Cell *c = get_cell(w, gx, gy);
    if (!c) return OSK_ERR_NOMEM;
    memcpy(c->height, heights, sizeof(c->height));
    if (diag_bits) memcpy(c->diag, diag_bits, sizeof(c->diag));
    else memset(c->diag, 0, sizeof(c->diag));
    c->zmin = c->zmax = heights[0];
    for (int i = 1; i < CELL_VERTS * CELL_VERTS; i++) {
        c->zmin = gm_minf(c->zmin, heights[i]);
        c->zmax = gm_maxf(c->zmax, heights[i]);
    }
    c->has_terrain = 1;
    w->revision++;
    return OSK_OK;
}

/* Derive the per-quad diagonal from the shared 17x17 index buffer. */
static int read_diagonals(const u16 *idx, u32 index_count, u32 diag[8]) {
    memset(diag, 0, 8 * sizeof(u32));
    for (u32 t = 0; t + 2 < index_count; t += 3) {
        u32 x[3], y[3];
        for (int k = 0; k < 3; k++) {
            if (idx[t + k] >= 17 * 17) return 0;
            x[k] = idx[t + k] % 17u;
            y[k] = idx[t + k] / 17u;
        }
        u32 qx = x[0], qy = y[0];
        for (int k = 1; k < 3; k++) {
            if (x[k] < qx) qx = x[k];
            if (y[k] < qy) qy = y[k];
        }
        u32 corners = 0;
        for (int k = 0; k < 3; k++) {
            if (x[k] - qx > 1 || y[k] - qy > 1) return 0;
            corners |= 1u << ((x[k] - qx) + 2 * (y[k] - qy)); /* SW=0 SE=1 NW=2 NE=3 */
        }
        if (qx > 15 || qy > 15) return 0;
        if ((corners & 0x9u) != 0x9u) { /* does not contain both SW and NE: SE-NW diagonal */
            u32 bit = qy * 16 + qx;
            diag[bit >> 5] |= 1u << (bit & 31);
        }
    }
    return 1;
}

int osk_collision_add_terrain(OskCollisionWorld *w, const void *payload, size_t size) {
    const u8 *p = (const u8 *)payload;
    if (!p || size < sizeof(OskTerrainHeader)) return OSK_ERR_FORMAT;
    OskTerrainHeader h;
    memcpy(&h, p, sizeof(h));
    if (h.magic != OSK_TERRAIN_MAGIC || h.version != OSK_WORLD_VERSION || h.vertex_format != OSK_VF_TERRAIN)
        return OSK_ERR_FORMAT;

    const u32 stride = osk_vertex_stride(OSK_VF_TERRAIN);
    const u32 qv = OSK_TERRAIN_QUAD_VERTS;
    f32 heights[CELL_VERTS * CELL_VERTS];
    for (int q = 0; q < 4; q++) {
        size_t off = h.quad[q].vertex_offset;
        if (off > size || (size_t)qv * qv * stride > size - off) return OSK_ERR_FORMAT;
        u32 ox = (q & 1) ? 16 : 0, oy = (q & 2) ? 16 : 0;
        for (u32 j = 0; j < qv; j++) {
            for (u32 i = 0; i < qv; i++) {
                s16 v[3];
                memcpy(v, p + off + (size_t)(j * qv + i) * stride, sizeof(v));
                f32 x = (f32)v[0] * h.pos_scale[0] + h.pos_bias[0];
                f32 y = (f32)v[1] * h.pos_scale[1] + h.pos_bias[1];
                f32 ex = (f32)h.grid_x * OSK_CELL_SIZE + (f32)(ox + i) * OSK_TERRAIN_SPACING;
                f32 ey = (f32)h.grid_y * OSK_CELL_SIZE + (f32)(oy + j) * OSK_TERRAIN_SPACING;
                if (fabsf(x - ex) > 2.0f || fabsf(y - ey) > 2.0f) return OSK_ERR_FORMAT;
                heights[(oy + j) * CELL_VERTS + ox + i] = (f32)v[2] * h.pos_scale[2] + h.pos_bias[2];
            }
        }
    }

    u32 diag[8] = { 0 };
    if (h.index_count) {
        size_t off = h.index_offset;
        if ((off & 1u) || ((uintptr_t)p & 1u) || off > size || (size_t)h.index_count * 2 > size - off)
            return OSK_ERR_FORMAT;
        if (!read_diagonals((const u16 *)(const void *)(p + off), h.index_count, diag)) return OSK_ERR_FORMAT;
    }
    const int r = osk_collision_add_terrain_heights(w, h.grid_x, h.grid_y, heights, diag);
    Cell *c = r == OSK_OK ? find_cell(w, h.grid_x, h.grid_y) : NULL;
    for (u32 q = 0; c && q < 4; q++) {
        memcpy(&c->texture[q * OSK_TERRAIN_QUAD_LAYERS], h.quad[q].layer_keys, sizeof h.quad[q].layer_keys);
        memset(c->top[q], 0, sizeof c->top[q]);
        const size_t off = h.quad[q].weight_offset, n = (size_t)qv * qv;
        if (!off || off > size || n * 4 > size - off) continue;
        for (size_t v = 0; v < n; v++) {
            const u8 *wt = p + off + v * 4;
            int best = 255 - (int)wt[0] - wt[1] - wt[2] - wt[3];
            for (u32 k = 0; k < 4; k++)
                if (wt[k] > best) best = wt[k], c->top[q][v] = (u8)(k + 1);
        }
    }
    return r;
}
u64 osk_collision_terrain_texture(const OskCollisionWorld *w, f32 x, f32 y) {
    if (!w || !isfinite(x) || !isfinite(y)) return 0;
    const s32 gx = (s32)floorf(x / OSK_CELL_SIZE), gy = (s32)floorf(y / OSK_CELL_SIZE);
    const Cell *c = find_cell(w, gx, gy);
    if (!c || !c->has_terrain) return 0;
    s32 i = (s32)floorf((x - (f32)gx * OSK_CELL_SIZE) / OSK_TERRAIN_SPACING + 0.5f);
    s32 j = (s32)floorf((y - (f32)gy * OSK_CELL_SIZE) / OSK_TERRAIN_SPACING + 0.5f);
    if (i < 0) i = 0;
    else if (i > 32) i = 32;
    if (j < 0) j = 0;
    else if (j > 32) j = 32;
    const u32 q = (i >= 16 ? 1u : 0u) | (j >= 16 ? 2u : 0u);
    if (q & 1u) i -= 16;
    if (q & 2u) j -= 16;
    if (i < 0) i = 0;
    else if (i > 16) i = 16;
    if (j < 0) j = 0;
    else if (j > 16) j = 16;
    u8 layer = c->top[q][j * (s32)OSK_TERRAIN_QUAD_VERTS + i];
    if (layer >= OSK_TERRAIN_QUAD_LAYERS) layer = 0;
    return c->texture[q * OSK_TERRAIN_QUAD_LAYERS + layer];
}

void osk_collision_remove_cell(OskCollisionWorld *w, s32 gx, s32 gy) {
    Cell *c = find_cell(w, gx, gy);
    if (c) {
        c->used = 0;
        w->revision++;
    }
}

/* (Bounded: a damaged file can give somebody a place out of all range, or none. The loops over cells would not end.) */
static s32 floor_div(f32 v, f32 size) {
    const f32 q = floorf(v / size);
    return !(q > -8e6f) ? -8000000 : q < 8e6f ? (s32)q : 8000000;
}

typedef struct Quad {
    f32 x0, y0;
    f32 sw, se, nw, ne;
    int flip; /* SE-NW diagonal */
} Quad;

/* Global quad coordinates: quad (qx,qy) covers [qx*128,(qx+1)*128). */
static int get_quad(const OskCollisionWorld *w, s32 qx, s32 qy, const Cell **cache, Quad *q) {
    s32 gx = qx >= 0 ? qx / CELL_QUADS : -((-qx + CELL_QUADS - 1) / CELL_QUADS);
    s32 gy = qy >= 0 ? qy / CELL_QUADS : -((-qy + CELL_QUADS - 1) / CELL_QUADS);
    const Cell *c = *cache;
    if (!c || c->gx != gx || c->gy != gy) {
        c = find_cell(w, gx, gy);
        if (!c) return 0;
        *cache = c;
    }
    if (!c->has_terrain) return 0;
    u32 i = (u32)(qx - gx * CELL_QUADS), j = (u32)(qy - gy * CELL_QUADS);
    const f32 *h = &c->height[j * CELL_VERTS + i];
    q->x0 = (f32)qx * OSK_TERRAIN_SPACING;
    q->y0 = (f32)qy * OSK_TERRAIN_SPACING;
    q->sw = h[0];
    q->se = h[1];
    q->nw = h[CELL_VERTS];
    q->ne = h[CELL_VERTS + 1];
    u32 bit = (j & 15u) * 16 + (i & 15u);
    q->flip = (c->diag[bit >> 5] >> (bit & 31)) & 1u;
    return 1;
}

static void quad_triangles(const Quad *q, f32 tri[2][3][3]) {
    f32 x1 = q->x0 + OSK_TERRAIN_SPACING, y1 = q->y0 + OSK_TERRAIN_SPACING;
    f32 sw[3] = { q->x0, q->y0, q->sw }, se[3] = { x1, q->y0, q->se };
    f32 nw[3] = { q->x0, y1, q->nw }, ne[3] = { x1, y1, q->ne };
    const f32 *a[2][3] = { { sw, se, ne }, { sw, ne, nw } };
    const f32 *b[2][3] = { { sw, se, nw }, { se, ne, nw } };
    for (int t = 0; t < 2; t++)
        for (int k = 0; k < 3; k++) gm_copy(tri[t][k], q->flip ? b[t][k] : a[t][k]);
}

int osk_collision_terrain_height(const OskCollisionWorld *w, f32 x, f32 y, f32 *z, f32 normal[3]) {
    s32 qx = floor_div(x, OSK_TERRAIN_SPACING), qy = floor_div(y, OSK_TERRAIN_SPACING);
    const Cell *cache = NULL;
    Quad q;
    if (!get_quad(w, qx, qy, &cache, &q)) return 0;
    f32 fx = (x - q.x0) / OSK_TERRAIN_SPACING, fy = (y - q.y0) / OSK_TERRAIN_SPACING;
    f32 h, dx, dy;
    if (!q.flip) {
        if (fx >= fy) { dx = q.se - q.sw; dy = q.ne - q.se; }
        else { dx = q.ne - q.nw; dy = q.nw - q.sw; }
        h = q.sw + dx * fx + dy * fy;
    } else if (fx + fy <= 1.0f) {
        dx = q.se - q.sw;
        dy = q.nw - q.sw;
        h = q.sw + dx * fx + dy * fy;
    } else {
        dx = q.ne - q.nw;
        dy = q.ne - q.se;
        h = q.ne - dx * (1.0f - fx) - dy * (1.0f - fy);
    }
    if (z) *z = h;
    if (normal) {
        f32 n[3] = { -dx / OSK_TERRAIN_SPACING, -dy / OSK_TERRAIN_SPACING, 1.0f };
        gm_normalize(normal, n);
    }
    return 1;
}

void osk_collision_set_hole_fn(OskCollisionWorld *w, OskCollisionHoleFn fn, void *user) {
    w->hole_fn = fn;
    w->hole_user = user;
}

int osk_collision_terrain_hole(const OskCollisionWorld *w, f32 x, f32 y) {
    return w && w->exterior && w->hole_fn && w->hole_fn(w->hole_user, x, y);
}

int osk_collision_is_blocked_unloaded(const OskCollisionWorld *w, f32 x, f32 y) {
    if (!w->exterior) return 0;
    const Cell *c = find_cell(w, floor_div(x, OSK_CELL_SIZE), floor_div(y, OSK_CELL_SIZE));
    return !c || !(c->has_terrain || c->landless);
}

int osk_collision_set_landless(OskCollisionWorld *w, s32 gx, s32 gy) {
    Cell *c = get_cell(w, gx, gy);
    if (!c) return OSK_ERR_NOMEM;
    c->landless = 1;
    return OSK_OK;
}

int osk_collision_set_water(OskCollisionWorld *w, s32 gx, s32 gy, f32 height) {
    Cell *c = get_cell(w, gx, gy);
    if (!c) return OSK_ERR_NOMEM;
    c->has_water = 1;
    c->water = height;
    return OSK_OK;
}

void osk_collision_set_default_water(OskCollisionWorld *w, int enabled, f32 height) {
    w->has_default_water = enabled;
    w->default_water = height;
}

void osk_collision_set_water_fn(OskCollisionWorld *w, OskCollisionWaterFn fn, void *user) {
    w->water_fn = fn;
    w->water_user = user;
}

int osk_collision_water_height(const OskCollisionWorld *w, const f32 pos[3], f32 *z) { return osk_collision_water_height_in(w, pos, -1e30f, z); }

int osk_collision_water_height_in(const OskCollisionWorld *w, const f32 pos[3], f32 was, f32 *z) {
    const Cell *c = find_cell(w, floor_div(pos[0], OSK_CELL_SIZE), floor_div(pos[1], OSK_CELL_SIZE));
    f32 s[OSK_COL_WATER_MAX + 1];
    u32 n = 0, open = 0;
    if (w->water_fn) n = w->water_fn(w->water_user, pos[0], pos[1], s, &open);
    if ((c && c->has_water) || w->has_default_water) open |= 1u << n, s[n++] = c && c->has_water ? c->water : w->default_water;
    int over = 0, under = 0;
    f32 above = 0.f, below = 0.f;
    for (u32 i = 0; i < n; i++) {
        if (s[i] <= pos[2]) {
            if (!under || s[i] > below) below = s[i], under = 1;
            continue;
        }
        if (over && s[i] >= above) continue;
        if (!((open >> i) & 1u) && s[i] - pos[2] > 40.f && fabsf(s[i] - was) > 32.f) { /* (from above the step one stands on) */
            const f32 o[3] = {pos[0], pos[1], pos[2] + 32.f}, up[3] = {0.f, 0.f, 1.f};
            OskRayHit h;
            if (osk_collision_raycast(w, o, up, s[i] - o[2] - 4.f, &h)) continue;
        }
        above = s[i], over = 1;
    }
    if (over || under) *z = over ? above : below;
    return over || under;
}

/* ---- instances + broadphase ---- */

static u32 bucket_hash(s32 bx, s32 by) {
    return (((u32)bx * 73856093u) ^ ((u32)by * 19349663u)) & (BUCKET_HEADS - 1);
}

u32 osk_collision_add_instance(OskCollisionWorld *w, const OskColShape *shape, const f32 *world,
                               u32 group, u32 owner) {
    static const f32 identity[12] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0 };
    if (!shape || shape->magic != OSK_COLSHAPE_MAGIC || w->free_inst == NIL) return 0;
    if (!world) world = identity;
    u32 slot = w->free_inst;
    Instance *in = &w->inst[slot];
    f32 inverse[12];
    if (!gm_affine_inverse(inverse, world)) return 0;

    f32 mn[3] = { 1e30f, 1e30f, 1e30f }, mx[3] = { -1e30f, -1e30f, -1e30f };
    for (int c = 0; c < 8; c++) {
        f32 p[3] = { (c & 1) ? shape->max[0] : shape->min[0], (c & 2) ? shape->max[1] : shape->min[1],
                     (c & 4) ? shape->max[2] : shape->min[2] };
        gm_xform_point(p, world, p);
        for (int a = 0; a < 3; a++) {
            mn[a] = gm_minf(mn[a], p[a]);
            mx[a] = gm_maxf(mx[a], p[a]);
        }
    }
    for (int a = 0; a < 3; a++) /* rejects NaN and absurd transforms from bad data */
        if (!(mn[a] > -1e7f && mx[a] < 1e7f && mn[a] <= mx[a])) return 0;
    s32 bx0 = floor_div(mn[0], BUCKET_SIZE), by0 = floor_div(mn[1], BUCKET_SIZE);
    s32 bx1 = floor_div(mx[0], BUCKET_SIZE), by1 = floor_div(mx[1], BUCKET_SIZE);
    s64 buckets = (s64)(bx1 - bx0 + 1) * (by1 - by0 + 1);
    int large = buckets > LARGE_BUCKET_LIMIT;
    if (!large && (u32)buckets > w->free_node_count) return 0;

    w->free_inst = in->next;
    in->shape = shape;
    memcpy(in->world, world, sizeof(in->world));
    memcpy(in->inverse, inverse, sizeof(in->inverse));
    gm_copy(in->min, mn);
    gm_copy(in->max, mx);
    in->bx0 = bx0; in->by0 = by0; in->bx1 = bx1; in->by1 = by1;
    in->group = group;
    in->owner = owner;
    in->large = (u8)large;
    in->unseen = 0;
    if (slot + 1 > w->inst_high) w->inst_high = slot + 1;
    w->revision++;
    if (large) {
        in->next = w->large_head;
        w->large_head = slot;
    } else {
        in->next = NIL;
        for (s32 by = by0; by <= by1; by++) {
            for (s32 bx = bx0; bx <= bx1; bx++) {
                u32 n = w->free_node;
                w->free_node = w->nodes[n].next;
                w->free_node_count--;
                u32 h = bucket_hash(bx, by);
                w->nodes[n] = (Node){ slot, w->heads[h], bx, by };
                w->heads[h] = n;
            }
        }
    }
    return slot + 1;
}

void osk_collision_set_unseen(OskCollisionWorld *w, u32 id) {
    if (id && id <= w->cfg.max_instances) w->inst[id - 1].unseen = 1;
}

void osk_collision_remove_instance(OskCollisionWorld *w, u32 id) {
    if (!id || id > w->cfg.max_instances) return;
    u32 slot = id - 1;
    Instance *in = &w->inst[slot];
    if (!in->shape) return;
    if (in->large) {
        for (u32 *link = &w->large_head; *link != NIL; link = &w->inst[*link].next) {
            if (*link == slot) {
                *link = in->next;
                break;
            }
        }
    } else {
        for (s32 by = in->by0; by <= in->by1; by++) {
            for (s32 bx = in->bx0; bx <= in->bx1; bx++) {
                for (u32 *link = &w->heads[bucket_hash(bx, by)]; *link != NIL; link = &w->nodes[*link].next) {
                    Node *n = &w->nodes[*link];
                    if (n->inst == slot && n->bx == bx && n->by == by) {
                        u32 freed = *link;
                        *link = n->next;
                        n->next = w->free_node;
                        w->free_node = freed;
                        w->free_node_count++;
                        break;
                    }
                }
            }
        }
    }
    in->shape = NULL;
    in->next = w->free_inst;
    w->free_inst = slot;
    w->revision++;
}

u32 osk_collision_remove_owner(OskCollisionWorld *w, u32 group, u32 owner) {
    u32 n = 0;
    for (u32 i = 0; i < w->inst_high; i++)
        if (w->inst[i].shape && w->inst[i].group == group && w->inst[i].owner == owner) osk_collision_remove_instance(w, i + 1), n++;
    return n;
}

u32 osk_collision_remove_group(OskCollisionWorld *w, u32 group) {
    u32 n = 0;
    for (u32 i = 0; i < w->inst_high; i++) {
        if (w->inst[i].shape && w->inst[i].group == group) {
            osk_collision_remove_instance(w, i + 1);
            n++;
        }
    }
    return n;
}

static int aabb_overlap(const f32 amin[3], const f32 amax[3], const f32 bmin[3], const f32 bmax[3]) {
    return amin[0] <= bmax[0] && amax[0] >= bmin[0] && amin[1] <= bmax[1] && amax[1] >= bmin[1] &&
           amin[2] <= bmax[2] && amax[2] >= bmin[2];
}

typedef void (*InstanceFn)(void *user, const Instance *in);

static void for_instances(const OskCollisionWorld *w, const f32 mn[3], const f32 mx[3], InstanceFn fn, void *user) {
    s32 bx0 = floor_div(mn[0], BUCKET_SIZE), by0 = floor_div(mn[1], BUCKET_SIZE);
    s32 bx1 = floor_div(mx[0], BUCKET_SIZE), by1 = floor_div(mx[1], BUCKET_SIZE);
    if ((s64)(bx1 - bx0 + 1) * (by1 - by0 + 1) > (s64)w->inst_high) { /* huge query: scan instances */
        for (u32 i = 0; i < w->inst_high; i++) {
            const Instance *in = &w->inst[i];
            if (in->shape && aabb_overlap(mn, mx, in->min, in->max)) fn(user, in);
        }
        return;
    }
    for (u32 i = w->large_head; i != NIL; i = w->inst[i].next)
        if (aabb_overlap(mn, mx, w->inst[i].min, w->inst[i].max)) fn(user, &w->inst[i]);
    for (s32 by = by0; by <= by1; by++) {
        for (s32 bx = bx0; bx <= bx1; bx++) {
            for (u32 n = w->heads[bucket_hash(bx, by)]; n != NIL; n = w->nodes[n].next) {
                const Node *node = &w->nodes[n];
                if (node->bx != bx || node->by != by) continue;
                const Instance *in = &w->inst[node->inst];
                /* report only from the first shared bucket, so no visited marks are needed */
                if (bx != (in->bx0 > bx0 ? in->bx0 : bx0) || by != (in->by0 > by0 ? in->by0 : by0)) continue;
                if (aabb_overlap(mn, mx, in->min, in->max)) fn(user, in);
            }
        }
    }
}

/* ---- triangle gathering ---- */

/* shape/tri: the instance's part and its triangle index (BVH leaf order); NULL / OSK_COL_TRI_NONE for terrain. */
typedef void (*TriFn)(void *user, const f32 a[3], const f32 b[3], const f32 c[3], u32 owner, int terrain,
                      const OskColShape *shape, u32 tri);

typedef struct TriQuery {
    const f32 *min, *max;
    TriFn fn;
    void *user;
} TriQuery;

static void visit_instance_tris(void *user, const Instance *in) {
    const TriQuery *q = (const TriQuery *)user;
    const OskColShape *s = in->shape;
    const OskColNode *nodes = (const OskColNode *)((const u8 *)s + s->node_offset);
    const f32 *verts = (const f32 *)(const void *)((const u8 *)s + s->vert_offset);
    const u16 *idx = (const u16 *)(const void *)((const u8 *)s + s->index_offset);

    /* query box in object space (conservative) */
    f32 mn[3] = { 1e30f, 1e30f, 1e30f }, mx[3] = { -1e30f, -1e30f, -1e30f };
    for (int c = 0; c < 8; c++) {
        f32 p[3] = { (c & 1) ? q->max[0] : q->min[0], (c & 2) ? q->max[1] : q->min[1],
                     (c & 4) ? q->max[2] : q->min[2] };
        gm_xform_point(p, in->inverse, p);
        for (int a = 0; a < 3; a++) {
            mn[a] = gm_minf(mn[a], p[a]);
            mx[a] = gm_maxf(mx[a], p[a]);
        }
    }

    u32 stack[BVH_STACK];
    int sp = 0;
    stack[sp++] = 0;
    while (sp) {
        u32 ni = stack[--sp];
        const OskColNode *n = &nodes[ni];
        if (!aabb_overlap(mn, mx, n->min, n->max)) continue;
        if (!n->count) {
            if (sp + 2 <= BVH_STACK) {
                stack[sp++] = n->first;
                stack[sp++] = ni + 1;
            }
            continue;
        }
        for (u32 t = n->first; t < n->first + n->count; t++) {
            f32 a[3], b[3], c[3];
            { /* outside the query box in object space: not worth transforming (most of a leaf is) */
                const f32 *va = &verts[idx[t * 3 + 0] * 3], *vb = &verts[idx[t * 3 + 1] * 3], *vc = &verts[idx[t * 3 + 2] * 3];
                int out = 0;
                for (int k = 0; k < 3 && !out; k++)
                    out = gm_maxf(va[k], gm_maxf(vb[k], vc[k])) < mn[k] || gm_minf(va[k], gm_minf(vb[k], vc[k])) > mx[k];
                if (out) continue;
            }
            gm_xform_point(a, in->world, &verts[idx[t * 3 + 0] * 3]);
            gm_xform_point(b, in->world, &verts[idx[t * 3 + 1] * 3]);
            gm_xform_point(c, in->world, &verts[idx[t * 3 + 2] * 3]);
            q->fn(q->user, a, b, c, in->owner, 0, s, t);
        }
    }
}

static void for_triangles(const OskCollisionWorld *w, const f32 mn[3], const f32 mx[3], TriFn fn, void *user) {
    s32 qx0 = floor_div(mn[0], OSK_TERRAIN_SPACING), qy0 = floor_div(mn[1], OSK_TERRAIN_SPACING);
    s32 qx1 = floor_div(mx[0], OSK_TERRAIN_SPACING), qy1 = floor_div(mx[1], OSK_TERRAIN_SPACING);
    const Cell *cache = NULL;
    for (s32 qy = qy0; qy <= qy1; qy++) {
        for (s32 qx = qx0; qx <= qx1; qx++) {
            Quad q;
            if (!get_quad(w, qx, qy, &cache, &q)) continue;
            if (gm_maxf(gm_maxf(q.sw, q.se), gm_maxf(q.nw, q.ne)) < mn[2] ||
                gm_minf(gm_minf(q.sw, q.se), gm_minf(q.nw, q.ne)) > mx[2])
                continue;
            f32 t[2][3][3];
            quad_triangles(&q, t);
            fn(user, t[0][0], t[0][1], t[0][2], OSK_COL_OWNER_NONE, 1, NULL, OSK_COL_TRI_NONE);
            fn(user, t[1][0], t[1][1], t[1][2], OSK_COL_OWNER_NONE, 1, NULL, OSK_COL_TRI_NONE);
        }
    }
    TriQuery tq = { mn, mx, fn, user };
    for_instances(w, mn, mx, visit_instance_tris, &tq);
}

typedef struct GatherQuery {
    OskColTri *out;
    u32 n, max;
} GatherQuery;
static void gather_tri(void *user, const f32 a[3], const f32 b[3], const f32 c[3], u32 owner, int terrain,
                       const OskColShape *shape, u32 tri) {
    GatherQuery *g = (GatherQuery *)user;
    (void)terrain;
    if (g->n >= g->max) return;
    OskColTri *t = &g->out[g->n++];
    gm_copy(t->v[0], a), gm_copy(t->v[1], b), gm_copy(t->v[2], c);
    t->owner = owner, t->shape = shape, t->tri = tri;
}
u32 osk_collision_gather(const OskCollisionWorld *w, const f32 mn[3], const f32 mx[3], OskColTri *out, u32 max) {
    GatherQuery g = {out, 0, max};
    if (!w || !out || !max) return 0;
    for_triangles(w, mn, mx, gather_tri, &g);
    return g.n;
}

/* ======================== closest points ======================== */

/* Ericson, Real-Time Collision Detection 5.1.5 */
static void closest_on_tri(f32 out[3], const f32 p[3], const f32 a[3], const f32 b[3], const f32 c[3]) {
    f32 ab[3], ac[3], ap[3], bp[3], cp[3];
    gm_sub(ab, b, a);
    gm_sub(ac, c, a);
    gm_sub(ap, p, a);
    f32 d1 = gm_dot(ab, ap), d2 = gm_dot(ac, ap);
    if (d1 <= 0 && d2 <= 0) { gm_copy(out, a); return; }
    gm_sub(bp, p, b);
    f32 d3 = gm_dot(ab, bp), d4 = gm_dot(ac, bp);
    if (d3 >= 0 && d4 <= d3) { gm_copy(out, b); return; }
    f32 vc = d1 * d4 - d3 * d2;
    if (vc <= 0 && d1 >= 0 && d3 <= 0) {
        f32 d13 = d1 - d3;
        gm_madd(out, a, ab, d13 > 1e-12f ? d1 / d13 : 0.f);
        return;
    }
    gm_sub(cp, p, c);
    f32 d5 = gm_dot(ab, cp), d6 = gm_dot(ac, cp);
    if (d6 >= 0 && d5 <= d6) { gm_copy(out, c); return; }
    f32 vb = d5 * d2 - d1 * d6;
    if (vb <= 0 && d2 >= 0 && d6 <= 0) {
        f32 d26 = d2 - d6;
        gm_madd(out, a, ac, d26 > 1e-12f ? d2 / d26 : 0.f);
        return;
    }
    f32 va = d3 * d6 - d5 * d4;
    if (va <= 0 && (d4 - d3) >= 0 && (d5 - d6) >= 0) {
        f32 bc[3], den = (d4 - d3) + (d5 - d6);
        gm_sub(bc, c, b);
        gm_madd(out, b, bc, den > 1e-12f ? (d4 - d3) / den : 0.f);
        return;
    }
    f32 sum = va + vb + vc;
    if (!(sum > 1e-12f) || !isfinite(sum)) { gm_copy(out, a); return; }
    f32 denom = 1.0f / sum;
    gm_madd(out, a, ab, vb * denom);
    gm_madd(out, out, ac, vc * denom);
}

/* Ericson 5.1.9, segments p1q1 and p2q2. Returns squared distance. */
f32 osk_closest_seg_seg(const f32 p1[3], const f32 q1[3], const f32 p2[3], const f32 q2[3], f32 c1[3], f32 c2[3]) {
    f32 d1[3], d2[3], r[3];
    gm_sub(d1, q1, p1);
    gm_sub(d2, q2, p2);
    gm_sub(r, p1, p2);
    f32 a = gm_dot(d1, d1), e = gm_dot(d2, d2), f = gm_dot(d2, r), s = 0, t = 0;
    if (a <= 1e-10f && e <= 1e-10f) {
        /* both degenerate */
    } else if (a <= 1e-10f) {
        t = gm_clampf(f / e, 0, 1);
    } else {
        f32 c = gm_dot(d1, r);
        if (e <= 1e-10f) {
            s = gm_clampf(-c / a, 0, 1);
        } else {
            f32 b = gm_dot(d1, d2), denom = a * e - b * b;
            s = denom > 1e-10f ? gm_clampf((b * f - c * e) / denom, 0, 1) : 0;
            t = (b * s + f) / e;
            if (t < 0) {
                t = 0;
                s = gm_clampf(-c / a, 0, 1);
            } else if (t > 1) {
                t = 1;
                s = gm_clampf((b - c) / a, 0, 1);
            }
        }
    }
    gm_madd(c1, p1, d1, s);
    gm_madd(c2, p2, d2, t);
    f32 d[3];
    gm_sub(d, c1, c2);
    return gm_dot(d, d);
}

/* Segment/ray vs triangle (Moller-Trumbore, two-sided). Returns t along d, or -1. */
static f32 ray_tri(const f32 o[3], const f32 d[3], const f32 a[3], const f32 b[3], const f32 c[3], f32 max_t) {
    f32 e1[3], e2[3], p[3], s[3], q[3];
    gm_sub(e1, b, a);
    gm_sub(e2, c, a);
    gm_cross(p, d, e2);
    f32 det = gm_dot(e1, p);
    if (fabsf(det) < 1e-9f) return -1;
    f32 inv = 1.0f / det;
    gm_sub(s, o, a);
    f32 u = gm_dot(s, p) * inv;
    if (u < -1e-5f || u > 1.00001f) return -1;
    gm_cross(q, s, e1);
    f32 v = gm_dot(d, q) * inv;
    if (v < -1e-5f || u + v > 1.00001f) return -1;
    f32 t = gm_dot(e2, q) * inv;
    return (t >= 0 && t <= max_t) ? t : -1;
}

static f32 closest_seg_tri(const f32 p[3], const f32 q[3], const f32 a[3], const f32 b[3], const f32 c[3],
                           f32 on_seg[3], f32 on_tri[3]) {
    f32 d[3];
    gm_sub(d, q, p);
    f32 t = ray_tri(p, d, a, b, c, 1.0f);
    if (t >= 0) {
        gm_madd(on_seg, p, d, t);
        gm_copy(on_tri, on_seg);
        return 0;
    }
    f32 best, tp[3], v[3], c1[3], c2[3];
    closest_on_tri(on_tri, p, a, b, c);
    gm_copy(on_seg, p);
    gm_sub(v, p, on_tri);
    best = gm_dot(v, v);
    closest_on_tri(tp, q, a, b, c);
    gm_sub(v, q, tp);
    if (gm_dot(v, v) < best) {
        best = gm_dot(v, v);
        gm_copy(on_seg, q);
        gm_copy(on_tri, tp);
    }
    const f32 *edge[3][2] = { { a, b }, { b, c }, { c, a } };
    for (int i = 0; i < 3; i++) {
        f32 d2 = osk_closest_seg_seg(p, q, edge[i][0], edge[i][1], c1, c2);
        if (d2 < best) {
            best = d2;
            gm_copy(on_seg, c1);
            gm_copy(on_tri, c2);
        }
    }
    return sqrtf(best);
}

/* ======================== raycast ======================== */

typedef struct RayQuery {
    const f32 *origin, *dir; /* dir unit */
    f32 best;
    f32 normal[3];
    u32 owner;
    int terrain, found;
    const OskColShape *shape;
    u32 tri;
    int floors; /* invisible boxes count, for who is above them */
} RayQuery;

static void ray_consider(RayQuery *r, const f32 a[3], const f32 b[3], const f32 c[3], u32 owner, int terrain) {
    f32 t = ray_tri(r->origin, r->dir, a, b, c, r->best);
    if (t < 0) return;
    f32 e1[3], e2[3], n[3];
    gm_sub(e1, b, a);
    gm_sub(e2, c, a);
    gm_cross(n, e1, e2);
    gm_normalize(n, n);
    if (gm_dot(n, r->dir) > 0) gm_scale(n, n, -1);
    r->best = t;
    gm_copy(r->normal, n);
    r->owner = owner;
    r->terrain = terrain;
    r->found = 1;
    r->shape = NULL;
    r->tri = OSK_COL_TRI_NONE;
}

static int ray_box(const f32 o[3], const f32 d[3], const f32 mn[3], const f32 mx[3], f32 max_t) {
    f32 t0 = 0, t1 = max_t;
    for (int a = 0; a < 3; a++) {
        if (fabsf(d[a]) < 1e-12f) {
            if (o[a] < mn[a] || o[a] > mx[a]) return 0;
            continue;
        }
        f32 inv = 1.0f / d[a], n = (mn[a] - o[a]) * inv, f = (mx[a] - o[a]) * inv;
        if (n > f) { f32 s = n; n = f; f = s; }
        t0 = gm_maxf(t0, n);
        t1 = gm_minf(t1, f * 1.00001f);
        if (t0 > t1) return 0;
    }
    return 1;
}

static void ray_instance(void *user, const Instance *in) {
    RayQuery *r = (RayQuery *)user;
    if ((in->unseen && !r->floors) || !ray_box(r->origin, r->dir, in->min, in->max, r->best)) return;
    const OskColShape *s = in->shape;
    const OskColNode *nodes = (const OskColNode *)((const u8 *)s + s->node_offset);
    const f32 *verts = (const f32 *)(const void *)((const u8 *)s + s->vert_offset);
    const u16 *idx = (const u16 *)(const void *)((const u8 *)s + s->index_offset);
    /* object-space ray; the direction is not renormalised so t stays in world units */
    f32 o[3], d[3];
    gm_xform_point(o, in->inverse, r->origin);
    gm_xform_vec(d, in->inverse, r->dir);
    if (in->unseen && o[0] > s->min[0] && o[0] < s->max[0] && o[1] > s->min[1] && o[1] < s->max[1] && o[2] > s->min[2] && o[2] < s->max[2]) return; /* (in it: its bottom is no floor) */
    u32 stack[BVH_STACK];
    int sp = 0;
    stack[sp++] = 0;
    while (sp) {
        u32 ni = stack[--sp];
        const OskColNode *n = &nodes[ni];
        if (!ray_box(o, d, n->min, n->max, r->best)) continue;
        if (!n->count) {
            if (sp + 2 <= BVH_STACK) {
                stack[sp++] = n->first;
                stack[sp++] = ni + 1;
            }
            continue;
        }
        for (u32 t = n->first; t < n->first + n->count; t++) {
            f32 dist = ray_tri(o, d, &verts[idx[t * 3] * 3], &verts[idx[t * 3 + 1] * 3],
                               &verts[idx[t * 3 + 2] * 3], r->best);
            if (dist < 0) continue;
            f32 a[3], b[3], c[3];
            gm_xform_point(a, in->world, &verts[idx[t * 3] * 3]);
            gm_xform_point(b, in->world, &verts[idx[t * 3 + 1] * 3]);
            gm_xform_point(c, in->world, &verts[idx[t * 3 + 2] * 3]);
            f32 e1[3], e2[3], nrm[3];
            gm_sub(e1, b, a);
            gm_sub(e2, c, a);
            gm_cross(nrm, e1, e2);
            gm_normalize(nrm, nrm);
            if (gm_dot(nrm, r->dir) > 0) gm_scale(nrm, nrm, -1);
            r->best = dist;
            gm_copy(r->normal, nrm);
            r->owner = in->owner;
            r->terrain = 0;
            r->found = 1;
            r->shape = s;
            r->tri = t;
        }
    }
}

/* 2D grid walk over terrain quads in ray order; stops at the first hit. */
static void ray_terrain(const OskCollisionWorld *w, RayQuery *r) {
    const f32 *o = r->origin, *d = r->dir;
    s32 qx = floor_div(o[0], OSK_TERRAIN_SPACING), qy = floor_div(o[1], OSK_TERRAIN_SPACING);
    s32 sx = d[0] > 0 ? 1 : -1, sy = d[1] > 0 ? 1 : -1;
    f32 tx = 1e30f, ty = 1e30f, dtx = 1e30f, dty = 1e30f;
    if (fabsf(d[0]) > 1e-9f) {
        tx = ((f32)(qx + (sx > 0)) * OSK_TERRAIN_SPACING - o[0]) / d[0];
        dtx = OSK_TERRAIN_SPACING / fabsf(d[0]);
    }
    if (fabsf(d[1]) > 1e-9f) {
        ty = ((f32)(qy + (sy > 0)) * OSK_TERRAIN_SPACING - o[1]) / d[1];
        dty = OSK_TERRAIN_SPACING / fabsf(d[1]);
    }
    const Cell *cache = NULL;
    f32 entry = 0;
    for (int i = 0; i < 8192 && entry <= r->best; i++) {
        Quad q;
        if (get_quad(w, qx, qy, &cache, &q)) {
            f32 t[2][3][3];
            quad_triangles(&q, t);
            ray_consider(r, t[0][0], t[0][1], t[0][2], OSK_COL_OWNER_NONE, 1);
            ray_consider(r, t[1][0], t[1][1], t[1][2], OSK_COL_OWNER_NONE, 1);
        }
        if (tx < ty) {
            entry = tx;
            tx += dtx;
            qx += sx;
        } else {
            entry = ty;
            ty += dty;
            qy += sy;
        }
    }
}

static int raycast(const OskCollisionWorld *w, const f32 origin[3], const f32 dir[3], f32 max_dist, OskRayHit *hit, int floors) {
    f32 d[3];
    if (gm_normalize(d, dir) < 1e-6f || !(max_dist > 0)) return 0;
    RayQuery r;
    memset(&r, 0, sizeof(r));
    r.origin = origin;
    r.dir = d;
    r.best = max_dist;
    r.owner = OSK_COL_OWNER_NONE;
    r.floors = floors;
    ray_terrain(w, &r);
    f32 mn[3], mx[3];
    for (int a = 0; a < 3; a++) {
        f32 end = origin[a] + d[a] * r.best;
        mn[a] = gm_minf(origin[a], end);
        mx[a] = gm_maxf(origin[a], end);
    }
    for_instances(w, mn, mx, ray_instance, &r);
    if (!r.found) return 0;
    if (hit) {
        hit->distance = r.best;
        gm_madd(hit->point, origin, d, r.best);
        gm_copy(hit->normal, r.normal);
        hit->owner = r.owner;
        hit->terrain = (u8)r.terrain;
        hit->shape = r.shape;
        hit->tri = r.tri;
    }
    return 1;
}
int osk_collision_raycast(const OskCollisionWorld *w, const f32 origin[3], const f32 dir[3], f32 max_dist, OskRayHit *hit) {
    return raycast(w, origin, dir, max_dist, hit, 0);
}
int osk_collision_floor(const OskCollisionWorld *w, const f32 origin[3], f32 max_dist, OskRayHit *hit) {
    return raycast(w, origin, (const f32[3]){0.f, 0.f, -1.f}, max_dist, hit, 1);
}

/* ======================== capsule sweep ======================== */

typedef struct ScaleQuery {
    const OskColShape *shape;
    u32 owner;
    f32 scale;
} ScaleQuery;

static void scale_instance(void *user, const Instance *in) {
    ScaleQuery *q = (ScaleQuery *)user;
    if (q->shape && (in->shape != q->shape || in->owner != q->owner)) return;
    const f32 *m = in->world; /* a turn and one scale: every row is as long */
    q->scale = gm_maxf(q->scale, sqrtf(m[0] * m[0] + m[1] * m[1] + m[2] * m[2]));
}

f32 osk_collision_scale_in(const OskCollisionWorld *w, const f32 mn[3], const f32 mx[3], const OskColShape *shape, u32 owner) {
    ScaleQuery q = { shape, owner, 1.f };
    for_instances(w, mn, mx, scale_instance, &q);
    return q.scale;
}

typedef struct SweepQuery {
    const OskCollisionWorld *world;
    const f32 *feet, *motion;
    f32 radius, seg_len, target, tol, motion_len, backoff;
    f32 best_t, wall_step;
    OskStairNav nav_floor;
    OskSweepHit hit;
    int found;
} SweepQuery;

/* A capsule can reach the next riser before its centre gets onto the
 * first tread. Exempt only this low face, and only if real walkable tops
 * lead from the feet to just beyond it. A tall face, a single ledge or a
 * thin wall interleaved with stairs still takes part in the same sweep.
 * Floor queries use the ray visitor and do not start another sweep. */
static int sweep_stair(const SweepQuery *s, const f32 contact[3], f32 top, const OskColShape *shape, u32 owner) {
    if (top > s->wall_step + 64.f || s->motion_len > 128.f) return 0;
    const f32 x = contact[0], y = contact[1], len = sqrtf(x*x + y*y);
    /* A scaled, single riser gets the player's scaled-step ceiling only
     * when this very collision piece is enlarged and has a solid tread. */
    if (shape && top<=38.05f && top>s->wall_step && s->wall_step>=31.99f) {
        const f32 lo[3]={s->feet[0]+x-1.f,s->feet[1]+y-1.f,s->feet[2]+top-1.f};
        const f32 hi[3]={lo[0]+2.f,lo[1]+2.f,lo[2]+2.f};
        if (top<=s->wall_step*osk_collision_scale_in(s->world,lo,hi,shape,owner)+.05f) {
            const f32 fx=len>.1f ? x/len : s->motion[0]/s->motion_len;
            const f32 fy=len>.1f ? y/len : s->motion[1]/s->motion_len;
            const f32 o[3]={s->feet[0]+x+3.f*fx,s->feet[1]+y+3.f*fy,s->feet[2]+top+2.f};
            OskRayHit h;
            if (osk_collision_floor(s->world,o,3.f,&h) && h.normal[2]>=.97f &&
                fabsf(h.point[2]-s->feet[2]-top)<=1.f) return 1;
        }
    }
    if (len < 4.f || len > 96.f || top > s->wall_step + 1.3f * len ||
        x*s->motion[0] + y*s->motion[1] <= 0.f) return 0;
    const int count = (int)ceilf((len + 2.f) / 10.f);
    f32 z = s->feet[2];
    int climbs = 0;
    for (int i = 1; i <= count; ++i) {
        const f32 k = (len + 2.f) * (f32)i / ((f32)count * len);
        const f32 o[3] = {s->feet[0] + k*x, s->feet[1] + k*y, z + s->wall_step + 0.5f};
        OskRayHit h;
        if (!osk_collision_floor(s->world, o, s->wall_step + 1.f, &h) ||
            h.normal[2] < 0.6156615f || h.point[2] > z + s->wall_step + 0.05f) return 0;
        if (h.point[2] > z + 1.f) ++climbs;
        z = h.point[2];
    }
    return climbs >= 2 && fabsf(z - s->feet[2] - top) <= 1.f;
}


/* The front of a capsule can meet the lip of the next step while the
 * feet are still below the first. On some stone stairs a short bevel
 * is steeper than the walkable slope. A ray there sees the floor below.
 * Test the treads bracketing THIS face instead of treating the bevel as
 * floor or discarding the entire object. Nav alone never grants a step. */
static int sweep_treads(const SweepQuery *s, const f32 at[3], const f32 face[3],
                        f32 top, u32 owner) {
    if (!s->nav_floor || s->motion_len > 18.f || s->wall_step < 1.f ||
        top > 3.f*s->wall_step + .1f || at[2] < 0.f) return 0;
    /* Orient the horizontal axis into the face. Only rising fronts. */
    const f32 xy = hypotf(face[0],face[1]);
    const f32 dot = face[0]*s->motion[0] + face[1]*s->motion[1];
    if (fabsf(dot) < .12f*s->motion_len || dot*face[2] > .01f*s->motion_len) return 0;
    const f32 k = (dot > 0.f ? 1.f : -1.f) / xy;
    const f32 dx = face[0]*k, dy = face[1]*k;
    const f32 x = s->feet[0]+at[0], y = s->feet[1]+at[1], z = s->feet[2];
    f32 h[2], nav[2];
    /* The raw hit may be well above the feet. Look across the nose in
     * both directions, allowing a narrow join or the steep connecting
     * strip, never a long unsupported span. */
    for (int side=0; side<2; ++side) {
        int found=0;
        for (int j=1; j<=5; ++j) {
            const f32 d=(side ? 4.f : -4.f)*j;
            f32 p[3]={x+d*dx,y+d*dy,z+top+s->wall_step+1.f};
            OskRayHit hit;
            if (!osk_collision_floor(s->world,p,2.f*s->wall_step+2.f,&hit)) {
                if (j>1) return 0;
                continue;
            }
            if (hit.terrain || hit.normal[2] < .48f) return 0;
            if (hit.normal[2] < .85f) {
                if (hit.owner!=owner) return 0;
                continue;
            }
            h[side]=p[2]=hit.point[2];
            if (hit.owner!=owner && (side || fabsf(p[2]-z)>2.f)) {
                if (j==1) continue;
                return 0;
            }
            if (!s->nav_floor(p,&nav[side])) return 0;
            if (fabsf(nav[side]-p[2])>24.f) {
                /* A smoothed navigation ramp can lag the first point
                 * past a riser. Check one more point on this tread. */
                if (side && j==1 && hit.owner==owner && p[2]>nav[side] &&
                    p[2]-nav[side]<=s->wall_step+.1f) continue;
                return 0;
            }
            found=1;
            break;
        }
        if (!found) return 0;
    }
    if (h[0] < z-3.f || h[0] > z+s->wall_step+.1f ||
        h[1]-h[0] < 4.f || h[1]-h[0] > s->wall_step+.1f ||
        z+top > h[1]+.5f || z+at[2] < h[0]-.5f || nav[1] < nav[0]+1.f) return 0;
    /* A high contact needs an intervening step within the footprint.
     * Check its support from the current feet, including the initial rise. */
    f32 last=z;
    int n=(int)ceilf(hypotf(at[0],at[1])/8.f);
    for (int i=1; i<n; ++i) {
        const f32 t=(f32)i/(f32)n;
        f32 p[3]={s->feet[0]+at[0]*t,s->feet[1]+at[1]*t,last+s->wall_step+.5f};
        OskRayHit hit;
        if (!osk_collision_floor(s->world,p,s->wall_step+4.f,&hit) ||
            hit.normal[2]<.48f || hit.point[2]>last+s->wall_step+.1f) return 0;
        last=hit.point[2];
    }
    return h[1] <= last+s->wall_step+.1f;
}

/* Conservative advancement of the capsule's core segment against one triangle. Both shapes are
 * convex and the motion is a pure translation, so advancing by gap/approach never overshoots.
 * Coordinates are relative to the start position to keep float precision far from the origin. */
static void sweep_tri(void *user, const f32 wa[3], const f32 wb[3], const f32 wc[3], u32 owner, int terrain,
                      const OskColShape *shape, u32 tri) {
    SweepQuery *s = (SweepQuery *)user;
    f32 a[3], b[3], c[3];
    gm_sub(a, wa, s->feet);
    gm_sub(b, wb, s->feet);
    gm_sub(c, wc, s->feet);

    f32 face[3], e1[3], e2[3];
    gm_sub(e1, b, a);
    gm_sub(e2, c, a);
    gm_cross(face, e1, e2);
    if (gm_normalize(face, face) < 1e-6f) return;

    /* Filter before finding the nearest hit. A stair tread or floor must
     * never mask a wall behind it. A negative limit is the regular sweep. */
    if (s->wall_step >= 0.f && (fabsf(face[2]) >= 0.6156615f ||
        gm_maxf(a[2], gm_maxf(b[2], c[2])) <= s->wall_step)) return;

    const f32 *m = s->motion;
    f32 t = 0, n[3], on_seg[3], on_tri[3];
    for (int it = 0;; it++) {
        f32 p[3] = { m[0] * t, m[1] * t, m[2] * t + s->radius };
        f32 q[3] = { p[0], p[1], p[2] + s->seg_len };
        f32 d = closest_seg_tri(p, q, a, b, c, on_seg, on_tri);
        if (d > 1e-4f) {
            gm_sub(n, on_seg, on_tri);
            gm_scale(n, n, 1.0f / d);
        } else {
            gm_copy(n, face);
            if (gm_dot(n, m) > 0) gm_scale(n, n, -1);
        }
        f32 approach = -gm_dot(m, n);
        if (approach <= 1e-4f * s->motion_len) return; /* parallel or separating: never gets closer */
        f32 gap = d - s->target;
        if (gap <= s->tol || it >= 32) {
            /* stop `skin` short although contact is detected at half that distance */
            t = gm_maxf(0, t - s->backoff / approach);
            break;
        }
        t += gap / approach;
        if (t > 1.0f || (s->found && t > s->best_t + s->backoff / approach)) return;
    }
    if (t > s->best_t + 1e-6f) return;
    if (s->wall_step > 0.f) {
        const f32 top = gm_maxf(a[2], gm_maxf(b[2], c[2]));
        if (sweep_stair(s, on_tri, top, shape, owner)) return;
        if (!terrain && shape && s->nav_floor && sweep_treads(s,on_tri,face,top,owner)) return;
    }
    if (s->found) {
        if (t > s->best_t + 1e-6f) return;
        /* simultaneous contacts: report the most floor-like one */
        if (t > s->best_t - 1e-6f && n[2] <= s->hit.normal[2]) return;
    }
    s->found = 1;
    s->best_t = t;
    s->hit.t = t;
    gm_copy(s->hit.normal, n);
    if (gm_dot(face, n) < 0) gm_scale(face, face, -1);
    gm_copy(s->hit.face_normal, face);
    gm_add(s->hit.point, on_tri, s->feet);
    s->hit.owner = owner;
    s->hit.terrain = (u8)terrain;
    s->hit.shape = shape;
    s->hit.tri = tri;
}

typedef struct TableSweep {
    SweepQuery query;
    const OskRayHit *top;
    f32 rim_top;
    int rim;
} TableSweep;

static void table_obstacle(void *user,const f32 a[3],const f32 b[3],const f32 c[3],
                           u32 owner,int terrain,const OskColShape *shape,u32 tri) {
    TableSweep *s=user;
    /* Skip only the embedded instance up to its top. An adjacent wall,
     * even one sharing the owner's ID, still stops the correction. */
    if (!terrain && shape==s->top->shape && owner==s->top->owner) {
        const f32 high=gm_maxf(a[2],gm_maxf(b[2],c[2]));
        if (!s->rim && high<=s->top->point[2]+1.f) return;
        if (s->rim && high<=s->rim_top+1.f) {
            /* Only the sloping face through the starting axis and its
             * coplanar triangles can be separating. A neighbouring wall
             * or post in the same collision object still blocks travel. */
            const f32 *n=s->top->normal;
            const f32 plane=gm_dot(n,s->top->point);
            if (tri==s->top->tri ||
                (fabsf(gm_dot(n,a)-plane)<.25f && fabsf(gm_dot(n,b)-plane)<.25f &&
                 fabsf(gm_dot(n,c)-plane)<.25f)) return;
        }
    }
    sweep_tri(&s->query,a,b,c,owner,terrain,shape,tri);
}

static void capsule_bounds(const OskCapsule *cap, const f32 feet[3], const f32 motion[3], f32 pad, f32 mn[3],
                           f32 mx[3]) {
    for (int a = 0; a < 3; a++) {
        f32 lo = feet[a], hi = feet[a];
        if (a < 2) {
            lo -= cap->radius;
            hi += cap->radius;
        } else {
            hi += cap->height;
        }
        f32 m = motion ? motion[a] : 0;
        mn[a] = lo + gm_minf(0, m) - pad;
        mx[a] = hi + gm_maxf(0, m) + pad;
    }
}

static int clear_overlap(const OskCollisionWorld *w,const OskCapsule *cap,const f32 feet[3],
                          const f32 motion[3],const OskRayHit *top,int rim,f32 rim_top) {
    TableSweep s;
    memset(&s,0,sizeof s);
    s.top=top; s.rim=rim; s.rim_top=rim_top;
    SweepQuery *q=&s.query;
    q->world=w; q->feet=feet; q->motion=motion; q->motion_len=gm_len(motion);
    q->radius=cap->radius; q->seg_len=gm_maxf(0.f,cap->height-2.f*cap->radius);
    q->wall_step=-1.f; q->target=q->radius; q->tol=.01f; q->best_t=1.f;
    /* Lift 2 units off floor contact for the cross sweep. The caller
     * independently checks support under every segment and final fit. */
    const f32 raised[3]={feet[0],feet[1],feet[2]+2.f};
    q->feet=raised;
    f32 mn[3],mx[3];
    capsule_bounds(cap,raised,motion,1.f,mn,mx);
    for_triangles(w,mn,mx,table_obstacle,&s);
    return !q->found;
}

int osk_actor_clear_table(const OskCollisionWorld *w,const OskCapsule *cap,const f32 feet[3],
                          const f32 motion[3],const OskRayHit *top) {
    return clear_overlap(w,cap,feet,motion,top,0,0.f);
}

int osk_actor_clear_rim(const OskCollisionWorld *w,const OskCapsule *cap,const f32 feet[3],
                        const f32 motion[3],const OskRayHit *rim,f32 top) {
    if (gm_dot(rim->normal,motion)<=0.f) return 0;
    return clear_overlap(w,cap,feet,motion,rim,1,top);
}

static int sweep_capsule(const OskCollisionWorld *w, const OskCapsule *cap, const f32 feet[3],
                         const f32 motion[3], f32 skin, f32 wall_step, OskStairNav nav, OskSweepHit *hit) {
    SweepQuery s;
    memset(&s, 0, sizeof(s));
    s.world = w;
    s.wall_step = wall_step;
    s.nav_floor = nav;
    s.feet = feet;
    s.motion = motion;
    s.motion_len = gm_len(motion);
    if (!(s.motion_len > 1e-6f)) return 0;
    s.radius = cap->radius;
    s.seg_len = gm_maxf(0, cap->height - 2 * cap->radius);
    /* Contact is detected at half the skin, rest is at the full skin. The band between them lets a
     * resting capsule slide across the internal edges of a flat surface without catching. */
    s.target = cap->radius + skin * 0.5f;
    s.backoff = skin * 0.5f;
    s.tol = gm_maxf(skin * 0.125f, 0.01f);
    s.best_t = 1.0f;
    f32 mn[3], mx[3];
    capsule_bounds(cap, feet, motion, skin + 1.0f, mn, mx);
    for_triangles(w, mn, mx, sweep_tri, &s);
    if (s.found && hit) *hit = s.hit;
    return s.found;
}

int osk_collision_sweep_capsule(const OskCollisionWorld *w, const OskCapsule *cap, const f32 feet[3],
                                const f32 motion[3], f32 skin, OskSweepHit *hit) {
    return sweep_capsule(w, cap, feet, motion, skin, -1.f, NULL, hit);
}

/* A horizontal sweep above a step can miss a wall beside the lower
 * tread. The only new volume when lowering an upright capsule is the
 * path of its bottom sphere. Query that whole column before committing
 * the step, including long falls from a navigation link. */
typedef struct DescentCheck {
    const OskCollisionWorld *world;
    const f32 *feet;
    f32 end[3], radius, step, nearest, dx, dy;
    f32 *normal;
} DescentCheck;

static void descent_tri(void *user, const f32 wa[3], const f32 wb[3], const f32 wc[3], u32 owner,
                        int terrain, const OskColShape *shape, u32 tri) {
    (void)owner; (void)terrain; (void)shape; (void)tri;
    DescentCheck *s = user;
    if (gm_maxf(wa[2],gm_maxf(wb[2],wc[2])) <= s->feet[2]+s->step+.05f) return;
    f32 a[3],b[3],c[3],face[3],e1[3],e2[3];
    gm_sub(a,wa,s->feet); gm_sub(b,wb,s->feet); gm_sub(c,wc,s->feet);
    gm_sub(e1,b,a); gm_sub(e2,c,a); gm_cross(face,e1,e2);
    if (gm_normalize(face,face)<1e-6f || fabsf(face[2])>=.6156615f) return;
    const f32 start[3]={0,0,s->radius};
    f32 axis[3],contact[3];
    const f32 d=closest_seg_tri(start,s->end,a,b,c,axis,contact);
    if (d>=s->nearest) return;
    /* A large body may still overlap the nose of the previous tread
     * behind it. Only discount a receding riser one step above the
     * departure, well behind the feet, on an ordinary step down. */
    if (s->end[2]-s->radius<=s->step+.05f &&
        gm_maxf(a[2],gm_maxf(b[2],c[2]))<=s->end[2]-s->radius+s->step+.05f &&
        contact[0]*s->dx+contact[1]*s->dy < -.6f*s->radius &&
        fabsf(face[0]*s->dx+face[1]*s->dy)>.7f) {
        /* A receding side wall has no matching tread on its far side. */
        const f32 top=gm_maxf(wa[2],gm_maxf(wb[2],wc[2]));
        const f32 behind[3]={s->feet[0]+contact[0]-3.f*s->dx,s->feet[1]+contact[1]-3.f*s->dy,top+2.f};
        OskRayHit tread;
        if (osk_collision_floor(s->world,behind,3.f,&tread) && tread.normal[2]>=.85f &&
            fabsf(tread.point[2]-top)<=1.f) return;
    }
    s->nearest=d;
    if (s->normal) {
        const f32 l=hypotf(contact[0],contact[1]);
        s->normal[0]=l>.01f ? -contact[0]/l : face[0];
        s->normal[1]=l>.01f ? -contact[1]/l : face[1];
    }
}
int osk_actor_descent_blocked(const OskCollisionWorld *w, const OskCapsule *cap, const f32 feet[3],
                              const f32 from[3], f32 step_height, f32 normal[2]) {
    const f32 from_z=from[2],dx=feet[0]-from[0],dy=feet[1]-from[1];
    if (!w || from_z<=feet[2]) return 0;
    const f32 dir=1.f/gm_maxf(hypotf(dx,dy),.001f);
    const f32 r=cap->radius, limit=r-.05f;
    DescentCheck s={w,feet,{0,0,r+(from_z-feet[2])},r,step_height,limit,dx*dir,dy*dir,normal};
    const f32 mn[3]={feet[0]-r,feet[1]-r,feet[2]};
    const f32 mx[3]={feet[0]+r,feet[1]+r,from_z+2.f*r};
    for_triangles(w,mn,mx,descent_tri,&s);
    return s.nearest<limit;
}

int osk_actor_sweep_wall(const OskCollisionWorld *w, const OskCapsule *cap, const f32 feet[3],
                         const f32 motion[3], f32 step_height, OskSweepHit *hit) {
    return sweep_capsule(w, cap, feet, motion, 1.f, step_height, NULL, hit);
}

int osk_actor_sweep_ascent(const OskCollisionWorld *w, const OskCapsule *cap, const f32 feet[3],
                           const f32 motion[3], f32 step_height, OskStairNav nav, OskSweepHit *hit) {
    return sweep_capsule(w, cap, feet, motion, 1.f, step_height, nav, hit);
}

int osk_collision_ground_probe(const OskCollisionWorld *w, const OskCapsule *cap, const f32 feet[3],
                               f32 max_dist, f32 skin, OskSweepHit *hit) {
    f32 m[3] = { 0, 0, -max_dist };
    return osk_collision_sweep_capsule(w, cap, feet, m, skin, hit);
}

typedef struct PenQuery {
    const f32 *feet;
    f32 radius, seg_len;
    f32 depth;
    f32 normal[3];
} PenQuery;

static void pen_tri(void *user, const f32 wa[3], const f32 wb[3], const f32 wc[3], u32 owner, int terrain,
                    const OskColShape *shape, u32 tri) {
    (void)shape;
    (void)tri;
    PenQuery *p = (PenQuery *)user;
    f32 a[3], b[3], c[3], on_seg[3], on_tri[3], n[3];
    gm_sub(a, wa, p->feet);
    gm_sub(b, wb, p->feet);
    gm_sub(c, wc, p->feet);
    f32 s0[3] = { 0, 0, p->radius }, s1[3] = { 0, 0, p->radius + p->seg_len };
    f32 d = closest_seg_tri(s0, s1, a, b, c, on_seg, on_tri);
    f32 depth = p->radius - d;
    if (depth <= p->depth) return;
    if (d > 1e-4f) {
        gm_sub(n, on_seg, on_tri);
        gm_scale(n, n, 1.0f / d);
    } else { /* the axis crosses the triangle: push towards the side holding the capsule centre */
        f32 e1[3], e2[3], mid[3] = { 0, 0, p->radius + p->seg_len * 0.5f }, rel[3];
        gm_sub(e1, b, a);
        gm_sub(e2, c, a);
        gm_cross(n, e1, e2);
        if (gm_normalize(n, n) < 1e-6f) return;
        gm_sub(rel, mid, a);
        f32 side = gm_dot(rel, n);
        if (side < 0 || (side == 0 && n[2] < 0)) gm_scale(n, n, -1);
    }
    p->depth = depth;
    gm_copy(p->normal, n);
}

int osk_collision_depenetrate(const OskCollisionWorld *w, const OskCapsule *cap, f32 feet[3], f32 skin) {
    int applied = 0;
    for (int it = 0; it < 4; it++) {
        PenQuery p;
        memset(&p, 0, sizeof(p));
        p.feet = feet;
        p.radius = cap->radius;
        p.seg_len = gm_maxf(0, cap->height - 2 * cap->radius);
        p.depth = 0.01f;
        f32 mn[3], mx[3];
        capsule_bounds(cap, feet, NULL, 1.0f, mn, mx);
        for_triangles(w, mn, mx, pen_tri, &p);
        if (p.depth <= 0.01f) break;
        gm_madd(feet, feet, p.normal, p.depth + skin);
        applied++;
    }
    return applied;
}

void osk_collision_move_slide(const OskCollisionWorld *w, const OskCapsule *cap, f32 feet[3],
                              const f32 motion[3], f32 skin, f32 walk_cos, int steep_as_wall,
                              OskSlideResult *out) {
    OskSlideResult res;
    memset(&res, 0, sizeof(res));
    f32 rem[3], planes[5][3];
    int nplanes = 0;
    gm_copy(rem, motion);
    for (int it = 0; it < 5; it++) {
        if (gm_dot(rem, rem) < 1e-8f) break;
        OskSweepHit h;
        if (!osk_collision_sweep_capsule(w, cap, feet, rem, skin, &h)) {
            gm_add(feet, feet, rem);
            break;
        }
        gm_madd(feet, feet, rem, h.t);
        gm_scale(rem, rem, 1.0f - h.t);

        f32 n[3];
        gm_copy(n, h.normal);
        /* When deflecting, only a truly shallow contact may lift the capsule; ledge edges count as
         * walls and are left to the controller's step-up. When falling, the edge of a walkable
         * face is somewhere to land. */
        int walkable = n[2] >= walk_cos || (!steep_as_wall && h.face_normal[2] >= walk_cos && n[2] > 0.01f);
        if (walkable) {
            res.hit_ground = 1;
            gm_copy(res.ground_normal, h.face_normal);
        } else if (n[2] <= -0.5f) {
            res.hit_ceiling = 1;
        } else {
            res.hit_wall = 1;
        }
        if (steep_as_wall && !walkable && n[2] > -0.5f) {
            f32 flat[3] = { n[0], n[1], 0 };
            if (gm_normalize(flat, flat) > 1e-3f) gm_copy(n, flat);
        }
        gm_copy(planes[nplanes++], n);

        /* find a remaining motion that does not run into any contact plane seen so far */
        f32 v[3];
        int ok = 0;
        for (int i = 0; i < nplanes && !ok; i++) {
            f32 into = gm_dot(rem, planes[i]);
            gm_madd(v, rem, planes[i], into < 0 ? -into : 0);
            ok = 1;
            for (int j = 0; j < nplanes; j++)
                if (j != i && gm_dot(v, planes[j]) < -1e-4f) ok = 0;
        }
        if (!ok) {
            /* No single-plane slide fits: slide along a crease (the line two planes share) that runs into none of
             * the others. Two planes: their crease. Three or more (a corner, or a crease plus a small step / seam
             * triangle): every pair's crease is tried; only a true corner, where none fits, stops the motion. */
            for (int i = 0; i < nplanes && !ok; i++)
                for (int j = i + 1; j < nplanes && !ok; j++) {
                    f32 crease[3];
                    gm_cross(crease, planes[i], planes[j]);
                    if (gm_normalize(crease, crease) < 1e-3f) continue; /* (nearly) the same plane twice */
                    gm_scale(v, crease, gm_dot(rem, crease));
                    ok = 1;
                    for (int k = 0; k < nplanes; k++)
                        if (k != i && k != j && gm_dot(v, planes[k]) < -1e-4f) ok = 0;
                }
            if (!ok) break;
        }
        if (gm_dot(v, motion) <= 0) break; /* never turn back on the requested motion */
        gm_copy(rem, v);
    }
    if (out) *out = res;
}

int osk_collision_capsule_overlaps_aabb(const f32 feet[3], f32 radius, f32 height,
                                        const f32 box_center[3], const f32 box_half[3]) {
    if (!feet || !box_center || !box_half || radius < 0.f || height < 0.f) return 0;
    const f32 mn_z = box_center[2] - box_half[2];
    const f32 mx_z = box_center[2] + box_half[2];
    if (feet[2] + height < mn_z || feet[2] > mx_z) return 0;
    const f32 cx = feet[0] < box_center[0] - box_half[0] ? box_center[0] - box_half[0]
                 : feet[0] > box_center[0] + box_half[0] ? box_center[0] + box_half[0] : feet[0];
    const f32 cy = feet[1] < box_center[1] - box_half[1] ? box_center[1] - box_half[1]
                 : feet[1] > box_center[1] + box_half[1] ? box_center[1] + box_half[1] : feet[1];
    const f32 dx = feet[0] - cx, dy = feet[1] - cy;
    return (dx * dx + dy * dy) <= radius * radius;
}

/* ======================== bodies ======================== */

/* BSBound "BBX" of the skeleton .nif files of Skyrim - Meshes.bsa (half x, half y, 2 * half z), by actor folder. The
 * flame atronach has none: a person's. */
static const struct { const char *dir; u8 cls; f32 x, y, h; } kBodies[] = {
    {"character", OSK_BODY_HUMANOID, 22.f, 14.f, 128.f},
    {"draugr", OSK_BODY_HUMANOID, 29.2f, 34.8f, 144.f},
    {"falmer", OSK_BODY_HUMANOID, 24.f, 24.f, 146.f},
    {"hagraven", OSK_BODY_HUMANOID, 24.f, 24.f, 128.f},
    {"spriggan", OSK_BODY_HUMANOID, 24.f, 40.9f, 154.8f},
    {"troll", OSK_BODY_HUMANOID, 40.f, 36.f, 128.f},
    {"werewolfbeast", OSK_BODY_HUMANOID, 22.f, 14.f, 128.f},
    {"dragonpriest", OSK_BODY_HUMANOID, 26.8f, 18.2f, 149.8f},
    {"wisp", OSK_BODY_HUMANOID, 26.8f, 30.4f, 133.8f},
    {"witchlight", OSK_BODY_HUMANOID, 30.f, 30.f, 130.4f},
    {"atronachflame", OSK_BODY_HUMANOID, 22.f, 14.f, 128.f},
    {"atronachstorm", OSK_BODY_HUMANOID, 31.5f, 31.5f, 176.8f},
    {"atronachfrost", OSK_BODY_LARGE, 33.f, 33.f, 167.4f},
    {"dwarvenspherecenturion", OSK_BODY_HUMANOID, 32.f, 40.f, 128.f},
    {"dwarvensteamcenturion", OSK_BODY_LARGE, 64.f, 64.f, 224.f},
    {"giant", OSK_BODY_LARGE, 50.f, 50.f, 268.8f}, /* (its controller; the bounds, 35.8 by 25.3, are narrower than its legs) */
    {"mammoth", OSK_BODY_LARGE, 107.1f, 264.7f, 388.6f},
    {"horse", OSK_BODY_HORSE, 31.8f, 103.3f, 169.f},
    {"canine", OSK_BODY_QUADRUPED, 20.1f, 74.2f, 78.8f},
    {"bear", OSK_BODY_QUADRUPED, 65.f, 100.f, 98.4f},
    {"sabrecat", OSK_BODY_QUADRUPED, 27.8f, 100.2f, 109.8f},
    {"deer", OSK_BODY_QUADRUPED, 39.f, 105.2f, 179.8f},
    {"cow", OSK_BODY_QUADRUPED, 25.7f, 90.4f, 100.f},
    {"goat", OSK_BODY_QUADRUPED, 12.3f, 59.7f, 78.f},
    {"horker", OSK_BODY_QUADRUPED, 70.1f, 114.1f, 100.f},
    {"skeever", OSK_BODY_QUADRUPED, 15.2f, 62.3f, 56.8f},
    {"icewraith", OSK_BODY_QUADRUPED, 12.5f, 80.f, 135.f},
    {"frostbitespider", OSK_BODY_SPIDER, 47.5f, 67.4f, 89.2f},
    {"dwarvenspider", OSK_BODY_SPIDER, 44.9f, 44.9f, 59.4f},
    {"chaurus", OSK_BODY_SPIDER, 38.1f, 119.1f, 120.4f},
    {"mudcrab", OSK_BODY_SPIDER, 39.7f, 41.3f, 56.2f},
    {"chicken", OSK_BODY_SMALL, 9.4f, 17.4f, 35.8f},
    {"hare", OSK_BODY_SMALL, 5.6f, 18.5f, 26.4f},
    {"slaughterfish", OSK_BODY_SMALL, 35.3f, 35.3f, 22.4f},
    {"dragon", OSK_BODY_DRAGON, 320.f, 352.f, 384.f},
    /* Dawnguard and Dragonborn */
    {"vampirelord", OSK_BODY_HUMANOID, 22.f, 14.f, 145.f},
    {"vampirebrute", OSK_BODY_HUMANOID, 27.5f, 27.5f, 140.f},
    {"chaurusflyer", OSK_BODY_HUMANOID, 58.f, 57.1f, 198.6f},
    {"benthiclurker", OSK_BODY_LARGE, 35.8f, 25.3f, 268.8f},
    {"boarriekling", OSK_BODY_QUADRUPED, 40.9f, 99.3f, 141.4f},
    {"dwarvenballistacenturion", OSK_BODY_SPIDER, 32.3f, 35.1f, 127.8f},
    {"hmdaedra", OSK_BODY_HUMANOID, 32.f, 44.f, 177.2f},
    {"netch", OSK_BODY_LARGE, 79.4f, 109.7f, 432.4f},
    {"riekling", OSK_BODY_HUMANOID, 22.1f, 18.2f, 94.f},
    {"scrib", OSK_BODY_SPIDER, 57.1f, 77.4f, 79.4f},
};

/* The capsules of the "Capsule01" phantom (layer L_CHARCONTROLLER) in the skeletons of dragon and mammoth, right, ahead and up:
 * the shape their character controllers have in the original, which is what people and the player run into. The other skeletons
 * have one upright capsule, about as wide as the bounds above. */
static const struct { f32 a[3], b[3], r; } kSolids[2][9] = {
    {{{0.f, 62.f, 192.f}, {0.f, -296.f, 192.f}, 96.f}, {{-232.f, -18.f, 128.f}, {-232.f, -94.f, 128.f}, 90.f}, {{234.f, -20.f, 128.f}, {234.f, -96.f, 128.f}, 90.f},
     {{83.f, -224.f, 47.f}, {83.f, -224.f, 47.f}, 47.f}, {{-82.f, -224.f, 47.f}, {-82.f, -224.f, 47.f}, 47.f}, {{-193.f, 171.f, 96.f}, {-193.f, 171.f, 96.f}, 90.f},
     {{193.f, 173.f, 96.f}, {193.f, 171.f, 96.f}, 90.f}, {{78.f, 253.f, 113.f}, {-78.f, 253.f, 113.f}, 48.f}},
    {{{0.f, 0.f, 242.f}, {0.f, 0.f, 89.f}, 89.f}, {{0.f, -179.f, 204.f}, {0.f, -179.f, 70.f}, 70.f}, {{0.f, -57.f, 218.f}, {0.f, -141.f, 194.f}, 96.f},
     {{0.f, 155.f, 261.f}, {0.f, 103.f, 315.f}, 45.f}, {{0.f, 131.f, 123.f}, {0.f, 131.f, 46.f}, 46.f}, {{74.f, 225.f, 140.f}, {31.f, 162.f, 193.f}, 36.f},
     {{-71.f, 227.f, 140.f}, {-31.f, 163.f, 193.f}, 36.f}}};

u32 osk_body_solid(u32 solid, f32 scale, const f32 pos[3], f32 heading, f32 z0, f32 z1, f32 r, OskBodyRound *out, u32 cap) {
    const f32 sh = sinf(heading) * scale, ch = cosf(heading) * scale;
    u32 n = 0;
    if (!solid || solid > OSK_ARRAY_COUNT(kSolids) || !(scale > 0.f)) return 0;
    for (u32 i = 0; i < OSK_ARRAY_COUNT(kSolids[0]); i++) {
        const f32 *a = kSolids[solid - 1u][i].a, *b = kSolids[solid - 1u][i].b, R = kSolids[solid - 1u][i].r * scale;
        const f32 l = hypotf(b[0] - a[0], b[1] - a[1]) * scale;
        if (!(R > 0.f)) break;
        const u32 k = l > 1.f ? 1u + (u32)ceilf(l / (0.6f * R)) : 1u; /* (one behind the other: no hollow is deeper than a hand) */
        for (u32 j = 0; j < k && n < cap; j++) {
            const f32 t = k > 1u ? (f32)j / (f32)(k - 1u) : 0.f;
            const f32 lo = pos[2] + scale * (k > 1u ? a[2] + (b[2] - a[2]) * t : gm_minf(a[2], b[2])), hi = k > 1u ? lo : pos[2] + scale * gm_maxf(a[2], b[2]);
            const f32 gap = gm_maxf(0.f, gm_maxf(lo - z1, z0 - hi)), in = (R + r) * (R + r) - gap * gap;
            if (in <= r * r) continue;
            const f32 x = a[0] + (b[0] - a[0]) * t, y = a[1] + (b[1] - a[1]) * t;
            out[n].x = pos[0] + ch * x + sh * y, out[n].y = pos[1] - sh * x + ch * y, out[n++].radius = sqrtf(in) - r;
        }
    }
    return n;
}
f32 osk_body_solid_reach(u32 solid, f32 scale, const f32 pos[3], f32 heading, f32 z0, f32 z1, f32 r, f32 dx, f32 dy) {
    OskBodyRound c[40];
    const u32 n = osk_body_solid(solid, scale, pos, heading, z0, z1, r, c, OSK_ARRAY_COUNT(c));
    const f32 l = hypotf(dx, dy);
    f32 far_ = 0.f;
    if (!(l > 1e-3f)) return 0.f;
    dx /= l, dy /= l;
    for (u32 i = 0; i < n; i++) { /* where the line from its middle leaves the circle */
        const f32 x = c[i].x - pos[0], y = c[i].y - pos[1], R = c[i].radius + r, along = x * dx + y * dy, off2 = x * x + y * y - along * along;
        if (off2 < R * R) far_ = gm_maxf(far_, along + sqrtf(R * R - off2));
    }
    return far_;
}

static int path_char(char c) { return c == '\\' ? '/' : c >= 'A' && c <= 'Z' ? c + 32 : c; }

int osk_body_shape(const char *skeleton, OskBodyShape *out) {
    u32 found = 0;
    int known = 0;
    for (u32 i = 0; skeleton && i < OSK_ARRAY_COUNT(kBodies) && !known; i++) /* the folder: a whole path component ... */
        for (const char *p = skeleton; *p && !known; p++) {
            if (path_char(*p) != '/') continue;
            const char *a = p + 1, *d = kBodies[i].dir;
            while (*d && path_char(*a) == *d) a++, d++;
            if (*d || path_char(*a) != '/') continue;
            /* ... right above "character assets..." (the dogs', wolves' and women's have names behind it) */
            static const char tail[] = "/character assets";
            u32 k = 0, j = 0;
            while (tail[k] && (path_char(a[j]) == tail[k] || tail[k] == ' ')) j += path_char(a[j]) == tail[k], k++; /* (the netch's has no space) */
            if (!tail[k]) found = i, known = 1;
        }
    memset(out, 0, sizeof *out);
    out->cls = kBodies[found].cls;
    out->radius = kBodies[found].x;
    out->half_len = gm_maxf(0.f, kBodies[found].y - kBodies[found].x);
    out->height = kBodies[found].h;
    out->solid = out->cls == OSK_BODY_DRAGON ? 1 : !strcmp(kBodies[found].dir, "mammoth") ? 2 : 0;
    return known;
}

void osk_body_capsule(const OskBodyShape *s, f32 scale, OskCapsule *out) {
    out->radius = (s->radius + 0.5f * s->half_len) * scale;
    out->height = s->height * scale;
    if (out->height < 2.f * out->radius) out->height = 2.f * out->radius;
}

static void body_ends(const OskBody *b, const f32 rel[2], f32 p[2], f32 d[2]) { /* tail, and tail to nose */
    const f32 s = sinf(b->heading) * b->half_len, c = cosf(b->heading) * b->half_len;
    p[0] = rel[0] - s, p[1] = rel[1] - c;
    d[0] = 2.f * s, d[1] = 2.f * c;
}

static f32 clamp01(f32 x) { return x < 0.f ? 0.f : x > 1.f ? 1.f : x; }

f32 osk_bodies_overlap(const OskBody *a, const OskBody *b, f32 n[2]) {
    n[0] = 1.f, n[1] = 0.f;
    if (a->pos[2] >= b->pos[2] + b->height || b->pos[2] >= a->pos[2] + a->height) return -1e30f;
    const f32 reach = a->radius + b->radius, zero[2] = {0.f, 0.f};
    const f32 c[2] = {a->pos[0] - b->pos[0], a->pos[1] - b->pos[1]}; /* (relative to b: exact far from the origin) */
    f32 p[2], u[2], q[2], v[2];
    body_ends(a, c, p, u);
    body_ends(b, zero, q, v);
    /* closest points of the two segments, p + s u and q + t v */
    const f32 w[2] = {p[0] - q[0], p[1] - q[1]};
    const f32 uu = u[0] * u[0] + u[1] * u[1], vv = v[0] * v[0] + v[1] * v[1], uv = u[0] * v[0] + u[1] * v[1];
    const f32 uw = u[0] * w[0] + u[1] * w[1], vw = v[0] * w[0] + v[1] * w[1];
    f32 s = 0.f, t = 0.f;
    if (uu < 1e-4f) {
        t = vv < 1e-4f ? 0.f : clamp01(vw / vv);
    } else if (vv < 1e-4f) {
        s = clamp01(-uw / uu);
    } else {
        const f32 den = uu * vv - uv * uv;
        s = den > 1e-4f * uu * vv ? clamp01((uv * vw - uw * vv) / den) : 0.5f;
        t = (uv * s + vw) / vv;
        if (t < 0.f) t = 0.f, s = clamp01(-uw / uu);
        else if (t > 1.f) t = 1.f, s = clamp01((uv - uw) / uu);
    }
    const f32 d[2] = {w[0] + s * u[0] - t * v[0], w[1] + s * u[1] - t * v[1]};
    const f32 l = sqrtf(d[0] * d[0] + d[1] * d[1]);
    if (l > 0.05f) {
        n[0] = d[0] / l, n[1] = d[1] / l;
        return reach - l;
    }
    /* One's axis lies on the other's: out across the longer body, to the side its middle is on already. */
    const OskBody *across = a->half_len > b->half_len ? a : b;
    const f32 side[2] = {cosf(across->heading), -sinf(across->heading)};
    const f32 at = c[0] * side[0] + c[1] * side[1];
    const f32 sign = at < -0.01f ? -1.f : 1.f;
    n[0] = side[0] * sign, n[1] = side[1] * sign;
    return reach;
}

/* Moves one body by `want` along the level direction d, sliding along walls; returns how far it got that way. */
static f32 body_move(const OskCollisionWorld *w, OskBody *b, u32 i, const f32 d[2], f32 want, OskBodyGroundFn ground, void *user) {
    if (want > b->max_move - b->moved) want = b->max_move - b->moved;
    if (!(b->inv_mass > 0.f) || want <= 1e-3f) return 0.f;
    f32 by[2] = {d[0] * want, d[1] * want};
    if (w) { /* from a step's height up, as wide as the body is */
        const f32 lift = gm_minf(32.f, 0.4f * b->height);
        OskCapsule cap = {b->radius, b->height - lift};
        if (cap.radius > 0.5f * cap.height) cap.radius = 0.5f * cap.height;
        const f32 from[3] = {b->pos[0], b->pos[1], b->pos[2] + lift}, m[3] = {by[0], by[1], 0.f};
        f32 at[3] = {from[0], from[1], from[2]};
        osk_collision_move_slide(w, &cap, at, m, 0.5f, 2.f, 1, NULL); /* (2: no floor here, all of it is wall) */
        by[0] = at[0] - from[0], by[1] = at[1] - from[1];
    }
    const f32 got = by[0] * d[0] + by[1] * d[1], l = sqrtf(by[0] * by[0] + by[1] * by[1]);
    if (got <= 1e-3f) return 0.f;
    f32 to[3] = {b->pos[0] + by[0], b->pos[1] + by[1], b->pos[2]};
    if (ground && !ground(user, i, to)) return 0.f;
    gm_copy(b->pos, to);
    b->moved += l;
    return got;
}

u32 osk_bodies_separate(const OskCollisionWorld *w, OskBody *b, u32 n, OskBodyGroundFn ground, void *user) {
    static u32 turn;
    u32 pairs = 0;
    turn++;
    for (u32 i = 0; i < n; i++) b[i].moved = 0.f, b[i].contact = 0;
    for (int it = 0; it < 8; it++) {
        int any = 0;
        for (u32 i = 0; i < n; i++)
            for (u32 j = i + 1; j < n; j++) {
                OskBody *a = &b[i], *o = &b[j];
                if (a->group && a->group == o->group) continue;
                if (a->unseen && o->unseen && ((u32)a->unseen + o->unseen + turn) & 3u) continue;
                const f32 r = a->radius + a->half_len + o->radius + o->half_len + OSK_BODY_TOUCH;
                const f32 dx = a->pos[0] - o->pos[0], dy = a->pos[1] - o->pos[1];
                if (fabsf(dx) > r || fabsf(dy) > r) continue;
                f32 d[2];
                const f32 depth = osk_bodies_overlap(a, o, d);
                if (depth <= -OSK_BODY_TOUCH) continue;
                a->contact = o->contact = 1;
                if (depth <= 0.05f) continue;
                if (!it) pairs++;
                const f32 im = a->inv_mass + o->inv_mass;
                if (!(im > 0.f)) continue;
                const f32 e[2] = {-d[0], -d[1]};
                f32 left = depth;
                f32 got = body_move(w, a, i, d, left * a->inv_mass / im, ground, user);
                left -= got;
                f32 other = body_move(w, o, j, e, left, ground, user);
                left -= other;
                if (left > 0.05f && o->inv_mass > 0.f && a->inv_mass > 0.f) got += body_move(w, a, i, d, left, ground, user);
                /* someone walking into another steps round him: to the side he is on, or always the same one */
                for (int k = 0; k < 2; k++) {
                    OskBody *m = k ? o : a;
                    const f32 *out = k ? e : d, by = k ? other : got;
                    if (!(m->side > 0.f) || by <= 0.f) continue;
                    const f32 fx = sinf(m->heading), fy = cosf(m->heading);
                    if (fx * out[0] + fy * out[1] > -0.3f) continue; /* not the way he is going */
                    const f32 sd[2] = {out[1], -out[0]};
                    const f32 sg = sd[0] * fx + sd[1] * fy < -0.02f ? -1.f : 1.f;
                    const f32 way[2] = {sd[0] * sg, sd[1] * sg};
                    body_move(w, m, k ? j : i, way, by * m->side, ground, user);
                }
                any |= got + other > 0.01f;
            }
        if (!any) break;
    }
    return pairs;
}

int osk_body_fit_walls(const OskCollisionWorld *w, f32 pos[3], f32 heading, f32 reach, f32 probe_height) {
    if (!w || !(reach > 0.f)) return 0;
    const f32 f[3] = {sinf(heading), cosf(heading), 0.f}, r[3] = {-f[0], -f[1], 0.f};
    const f32 o[3] = {pos[0], pos[1], pos[2] + probe_height};
    OskRayHit h;
    /* (a slope is no wall: the body tilts with it) */
    const f32 front = osk_collision_raycast(w, o, f, reach, &h) && fabsf(h.normal[2]) < 0.5f ? h.distance : reach;
    const f32 back = osk_collision_raycast(w, o, r, reach, &h) && fabsf(h.normal[2]) < 0.5f ? h.distance : reach;
    f32 by = 0.f;
    if (front < reach && back < reach) by = 0.5f * (front - back);
    else if (front < reach) { /* back off, as far as there is room behind */
        const f32 need = reach - front;
        const f32 room = osk_collision_raycast(w, o, r, reach + need, &h) && fabsf(h.normal[2]) < 0.5f ? h.distance - reach : need;
        by = -(room < need ? 0.5f * (need + room) : need);
    } else if (back < reach) {
        const f32 need = reach - back;
        const f32 room = osk_collision_raycast(w, o, f, reach + need, &h) && fabsf(h.normal[2]) < 0.5f ? h.distance - reach : need;
        by = room < need ? 0.5f * (need + room) : need;
    }
    if (fabsf(by) < 0.5f) return 0;
    pos[0] += f[0] * by, pos[1] += f[1] * by;
    return 1;
}
