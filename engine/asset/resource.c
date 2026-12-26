#include <osk/mesh_cells.h>
#include "asset/resource.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "asset/asset_shim.h"
#include "asset/lowk.h"
#include "asset/pak.h"
#include "asset/stream.h"
#include "common/draw.h"
#include "core/frame.h"
#include <osk/hash.h>
#include <osk/actorlod.h>
#include <osk/atsolid.h>
#include <osk/lodsnow.h>
#include <osk/skin.h>
#include <osk/textail.h>
#include <osk/world.h>
#include "asset/fx_trim.h"
#include "asset/mesh_runs.h"
#include "asset/skin_view.h"
#include "gfx/gfx_meshlod.h"
#include "world/idle_motion.h"
#include "asset/cart_wheels.h"

#define IDX_BITS 20u
#define IDX_MASK ((1u << IDX_BITS) - 1u)
#define GEN_MASK 0xFFFu
#define NONE 0xFFFFFFFFu
#define MAX_ISSUE 32u
#define MESH_MAX_MATERIALS 256u
#define TERRAIN_DEPS 20u
#define RES_DEFER_GPU_MAX 256u
#define RES_AGAIN_MAX 256u

typedef struct ResDeferGpu {
    u8 kind; /* 0 = destroy, 1 = alloc_cancel */
    u8 type; /* OskResType */
    u32 handle;
    void *cookie;
} ResDeferGpu;

enum {
    F_PENDING = 1u << 0,     /* in pending list */
    F_TAIL = 1u << 1,        /* texture: resident data is a mip tail */
    F_HDR_PENDING = 1u << 2, /* texture: header read in flight */
    F_UPGRADING = 1u << 3,   /* texture: full-chain read in flight while tail resident */
    F_HDR_KNOWN = 1u << 4,
    F_IN_CACHE = 1u << 5,    /* in the per-type LRU cache list (refcount 0, resident) */
    F_DIRTY = 1u << 6,       /* texture gpu handle changed this update (rebind dependents) */
    F_MEMORY = 1u << 7,      /* mesh: created from caller memory (T-CHARGEN); freed on the last release, never cached */
    F_PEND_UPG = 1u << 8     /* in pending[] as a resident texture upgrade (tracked by R.pending_upg_count) */
};

typedef struct ResMeta {
    u16 submesh_count; /* drawn ones; issue #4: the OSK_SUBMESH_WEAPON_BLOOD ones follow them in subs (blood_count) */
    u16 blood_count;
    u16 material_count;
    u16 dep_count;
    u16 lod_cells;
    f32 sphere[4];
    f32 bounds[6]; /* T-L1: object-space AABB (min xyz, max xyz) from the mesh header */
    OskResSubmeshInfo *subs;
    OskMeshBillboard *bb; /* osk/mesh.h [v1.10] CPU copy, NULL = none */
    u32 bb_count;
    u32 *deps; /* texture handles: mesh = material_count*RES_MAT_DEPS (diffuse, normal, glow, env, extra); terrain = 20 */
    f32 *terr_occ; /* terrain: 25 coarse conservative 5x5 heights + [25]=z_min, [26]=z_max (NULL if unavailable) */
    void *mesh_occ; /* mesh: ResMeshOcc* conservative triangle occluder on main heap (NULL if ineligible) */
} ResMeta;

typedef struct ResMeshOcc {
    u16 vert_count, tri_count;
    f32 area_score;
    /* followed by f32 verts[vert_count * 3], then u16 tris[tri_count * 3] */
} ResMeshOcc;

enum { RES_MOCC_MAX_VERTS = 8192u, RES_MOCC_MAX_TRIS = 48u, RES_MOCC_MAX_SUBS = 64u };
typedef struct ResMeshOccScratch {
    OskSubmesh subs[RES_MOCC_MAX_SUBS];
    OskMaterial mats[MESH_MAX_MATERIALS];
    u8 vstage[4096] __attribute__((aligned(16)));
    u16 istage[512];
    f32 vpos[RES_MOCC_MAX_VERTS][3];
} ResMeshOccScratch;

typedef struct ResSlot {
    u64 key;
    void *dst;
    void *cookie;
    ResMeta *meta;
    OskStreamId stream;
    u32 gpu;
    u32 bytes;         /* resident payload bytes */
    u32 pend_bytes;    /* bytes of the outstanding allocation */
    f32 priority;
    u32 touch_frame;
    u32 seen_frame;    /* T-P5: R.frame + 1 of the last osk_res_touch (0 = never touched: acquired only, e.g. at cell load) */
    u32 refcount;
    u32 lru_prev, lru_next; /* slot indices, NONE terminated */
    u32 pend_pos;      /* position in pending[] */
    u32 res_pos;       /* position in resident-with-deps list, NONE if absent */
    u32 wait_pos;      /* position in waiting list, NONE if absent */
    u32 wait_frames;
    u16 gen;
    u16 tex_hdr;       /* header pool index + 1 */
    u16 flags;
    u8 type;
    u8 state;
    u8 first_mip;      /* resident base mip */
    u8 pend_first_mip; /* first mip of the outstanding read */
    u8 ready;          /* mesh/terrain: OSK_RES_DRAW_* of the resident payload (draw gate, T-S1) */
    u8 sidecar;        /* texture: created from the sidecar (tail_idx valid; progressive upgrades/downgrade) */
    u8 whole;          /* texture: a colour table (effect palette), kept at full size whatever its priority */
    u8 settled;        /* resident with all its textures at the last full osk_res_touch */
    u8 lod_stage;      /* mesh (T-ACTORLOD): the outstanding read is 1 = the mesh, its levels follow; 2 = the levels */
    u32 unready_pos;   /* position in the unready list (resident, waiting on textures), NONE if absent */
    u32 dg_pos;        /* position in downgradeable[] list (resident full-res sidecar textures), NONE if absent */
    u32 dep_edges;     /* head of ResDepEdge chain for this mesh/terrain slot (exact reverse-dep rebind), NONE = empty */
    u32 rebind_gen;    /* dedup generation stamp for rebind_dirty() */
    u32 tail_idx;      /* texture: sidecar entry index (valid when sidecar) */
    void *io_occ;      /* IO-thread built occluder (ResMeshOcc* or f32[27]); owned by IO thread while stream in flight */
    void *io_btr_cells;/* IO-thread pre-bucketed OskMeshCellRange[] for L4 .btr meshes */
    u32 io_btr_count;
    u8 *io_skin_mw;    /* IO-thread pre-scanned max_weights (2 or 4) per submesh for <=4-bone skinned meshes */
    u32 io_skin_mw_count;
    void *io_skin_vb;  /* IO-thread malloc'd cached bind-pose VB copy for CPU skinning (claimed by mesh_create) */
    u32 io_skin_vb_bytes;
    OskSkinView *io_skv;  /* spheres around a body's pieces (claimed by mesh_create) */
    OskFxTrim *io_fx;     /* what is needed to leave out the transparent parts of haze (claimed by mesh_create) */
    OskMeshRuns *io_runs; /* index lists cut into runs that a draw can leave out (claimed by mesh_create) */
    u32 io_ls_verts;   /* IO-thread lod_snow_patch vertex count (flushed to R.stats on main thread) */
    u16 io_at_mats;    /* IO-thread at_solid_patch material count */
    u8 io_ls_patched;  /* 1 = lod_snow_patch matched and patched on IO thread */
    u8 io_ls_stale;    /* 1 = lod_snow_patch saw stale entry */
    u8 io_at_stale;    /* 1 = at_solid_patch saw stale entry */
    u8 io_patched;     /* 1 = IO-thread ran lod_snow_patch + at_solid_patch on cached staging buffer */
    u8 io_occ_done;    /* 1 = IO-thread hook ran on cached staging buffer (main thread skips CDRAM read) */
    u8 dep_overflow;   /* 1 = dep edge pool exhausted when added (forces with_deps[] fallback until removed) */
} ResSlot;

typedef struct ResDepEdge {
    u32 user;      /* mesh/terrain slot index */
    u32 tex;       /* texture slot index */
    u32 prev_tex;  /* doubly-linked list on R.dep_head[tex] */
    u32 next_tex;
    u32 next_user; /* singly-linked list on R.slots[user].dep_edges */
} ResDepEdge;

typedef struct ResState {
    int initialized;
    OskResConfig cfg;
    const OskGpuApi *gpu;
    ResSlot *slots;
    u32 *hash;
    u32 hash_mask;
    u32 free_head;
    u32 *pending;
    u32 pending_count;
    u32 pending_upg_count; /* subset of pending[] that are resident texture upgrades */
    u32 upg_stall_frame;   /* R.frame + 1 of last resident texture upgrade budget stall (0 = none; cleared on any free) */
    u32 pending_type[OSK_RES_TYPE_COUNT]; /* per-type pending counts so blocked passes skip immediately */
    u32 *with_deps; /* resident meshes/terrain with dependency lists (rebind scan) */
    u64 *with_deps_bloom; /* 2-hash 64-bit bloom of dep slot indices, parallel to with_deps[] */
    u32 with_deps_count;
    u32 *waiting;
    u32 waiting_count;
    u32 *dirty;
    u32 dirty_count;
    u32 *unready; /* resident meshes/terrain whose textures are not all resident yet (draw gate) */
    u32 unready_count;
    u32 *downgradeable; /* resident sidecar textures above tail mip (compact scan for downgrade_lowest) */
    u32 downgradeable_count;
    OskResHandle *defer_tail; /* sidecar texture handles acquired while RT busy; materialized in osk_res_update */
    u32 defer_tail_count;
    ResDeferGpu defer_gpu[RES_DEFER_GPU_MAX]; /* GPU destroys/cancels deferred while RT busy or explicitly deferred */
    u32 defer_gpu_count;
    struct { OskResHandle h; u32 at, tries; } again[RES_AGAIN_MAX]; /* what the card did not give: asked for again */
    u32 again_count;
    char damaged[64];
    int defer_gpu_explicit;
    u32 *dirty_bits; /* 1-bit-per-slot dirty bitmap (L1-resident fast filter for rebind_dirty) */
    u32 *dep_head; /* per-texture-slot head of ResDepEdge list (exact O(affected) rebind_dirty) */
    ResDepEdge *dep_edges; /* reverse-dependency edge pool */
    u32 dep_edge_cap;
    u32 dep_edge_free;
    u32 dep_overflow_slots;
    u32 rebind_gen;
    /* mip-tail sidecar (osk/textail.h) */
    void *tail_mem;
    const OskTexTailEntry *tail_ents;
    const u8 *tail_data;
    u32 tail_count;
    /* T-ALPHA "alpha test never discards" sidecar (osk/atsolid.h) */
    void *at_mem;
    const OskAtSolidEntry *at_ents;
    u32 at_count;
    /* T-LODSNOW object-LOD normals + snow (osk/lodsnow.h) */
    void *ls_mem;
    const OskLodSnowEntry *ls_ents;
    const u8 *ls_data;
    u32 ls_count, ls_mode, ls_data_size;
    const OskPak *al_pak; /* T-ACTORLOD sidecar (osk/actorlod.h), NULL = none */
    u32 downgrade_frame;
    OskResMeshIoHint cur_io_hint;
    int has_io_hint;
    u32 lru_head[OSK_RES_TYPE_COUNT], lru_tail[OSK_RES_TYPE_COUNT];
    OskTextureHeader *tex_headers;
    u16 *tex_hdr_free;
    u32 tex_hdr_free_count;
    OskShimHeap *meta_heap;
    void *meta_mem;
    u32 frame;
    u32 in_flight;
    u32 upg_in_flight;  /* T-P5: texture upgrade reads outstanding (subset of in_flight) */
    OskResStats stats;
    OskMaterialTextures mat_scratch[MESH_MAX_MATERIALS];
    ResMeshOccScratch *mocc_scratch; /* lazy scratch for runtime conservative mesh occluder builds */
    OskResTimeline *tl; /* T-P5: per slot, parallel to slots (NULL if the allocation failed: no timelines) */
} ResState;

static ResState R;

/* T-P5 timeline stamp: low 32 bits of the clock, bit 0 set so 0 means "not reached". */
static inline u32 tl_now(void) { return (u32)oskshim_time_us() | 1u; }
static inline u32 tl_of(u64 t) { return t ? ((u32)t | 1u) : 0u; }

/* ---------------- handles / hash ---------------- */
static OskResHandle make_handle(u32 idx) { return ((u32)R.slots[idx].gen << IDX_BITS) | idx; }

static ResSlot *slot_of(OskResHandle h, u32 *out_idx) {
    if (!R.initialized || !h) return NULL;
    u32 idx = h & IDX_MASK;
    if (idx >= R.cfg.max_resources) return NULL;
    ResSlot *s = &R.slots[idx];
    if (s->gen != (h >> IDX_BITS) || s->refcount == 0xFFFFFFFFu) return NULL;
    if (out_idx) *out_idx = idx;
    return s;
}

static u32 hash_key(u64 key) { return (u32)((key * 0x9E3779B97F4A7C15ull) >> 32) & R.hash_mask; }

static u32 hash_find(u64 key) {
    for (u32 i = hash_key(key);; i = (i + 1) & R.hash_mask) {
        u32 e = R.hash[i];
        if (!e) return NONE;
        if (R.slots[e - 1].key == key) return e - 1;
    }
}

static void hash_insert(u32 idx) {
    u32 i = hash_key(R.slots[idx].key);
    while (R.hash[i]) i = (i + 1) & R.hash_mask;
    R.hash[i] = idx + 1;
}

static void hash_remove(u64 key) {
    u32 i = hash_key(key);
    while (R.hash[i] && R.slots[R.hash[i] - 1].key != key) i = (i + 1) & R.hash_mask;
    if (!R.hash[i]) return;
    /* backward-shift deletion keeps probe chains intact without tombstones */
    u32 j = i;
    for (;;) {
        R.hash[i] = 0;
        for (;;) {
            j = (j + 1) & R.hash_mask;
            if (!R.hash[j]) return;
            u32 home = hash_key(R.slots[R.hash[j] - 1].key);
            /* move entry j to the hole i if its home is not cyclically in (i, j] */
            if (i <= j ? (home <= i || home > j) : (home <= i && home > j)) break;
        }
        R.hash[i] = R.hash[j];
        i = j;
    }
}

/* ---------------- lists ---------------- */
static void pending_add(u32 idx) {
    ResSlot *s = &R.slots[idx];
    if (s->flags & F_PENDING) return;
    s->flags |= F_PENDING;
    if (s->state == OSK_RES_RESIDENT && s->type == OSK_RES_TEXTURE) {
        s->flags |= F_PEND_UPG;
        R.pending_upg_count++;
    }
    s->pend_pos = R.pending_count;
    R.pending[R.pending_count++] = idx;
    R.pending_type[s->type]++;
}

static void pending_remove(u32 idx) {
    ResSlot *s = &R.slots[idx];
    if (!(s->flags & F_PENDING)) return;
    u32 last = R.pending[--R.pending_count];
    R.pending[s->pend_pos] = last;
    R.slots[last].pend_pos = s->pend_pos;
    if (s->flags & F_PEND_UPG) {
        s->flags &= (u16)~F_PEND_UPG;
        R.pending_upg_count--;
    }
    s->flags &= (u16)~F_PENDING;
    R.pending_type[s->type]--;
}

static void list_add(u32 *list, u32 *count, u32 *pos_field, u32 idx) {
    if (*pos_field != NONE) return;
    *pos_field = *count;
    list[(*count)++] = idx;
}

static inline u64 dep_bloom_bits(u32 ti) {
    return (1ull << (ti & 63u)) | (1ull << (((ti >> 6) ^ (ti * 37u)) & 63u));
}

static void with_deps_add(u32 idx) {
    ResSlot *s = &R.slots[idx];
    if (s->res_pos != NONE) return;
    u64 bloom = 0;
    if (s->meta) {
        const OskResHandle *deps = s->meta->deps;
        const u32 nd = s->meta->dep_count;
        u32 seen[64];
        u32 nseen = 0;
        for (u32 d = 0; d < nd; d++) {
            const OskResHandle dh = deps[d];
            if (!dh) continue;
            const u32 ti = dh & IDX_MASK;
            bloom |= dep_bloom_bits(ti);
            if (!R.dep_edges || !R.dep_head || s->dep_overflow) continue;
            int dup = 0;
            for (u32 k = 0; k < nseen; k++) {
                if (seen[k] == ti) { dup = 1; break; }
            }
            if (!dup && nseen == 64u) {
                for (u32 ei = s->dep_edges; ei != NONE; ei = R.dep_edges[ei].next_user) {
                    if (R.dep_edges[ei].tex == ti) { dup = 1; break; }
                }
            }
            if (dup) continue;
            if (nseen < 64u) seen[nseen++] = ti;
            const u32 ei = R.dep_edge_free;
            if (ei == NONE) {
                s->dep_overflow = 1;
                R.dep_overflow_slots++;
                continue;
            }
            ResDepEdge *e = &R.dep_edges[ei];
            R.dep_edge_free = e->next_user;
            e->user = idx;
            e->tex = ti;
            const u32 hd = R.dep_head[ti];
            e->prev_tex = NONE;
            e->next_tex = hd;
            if (hd != NONE) R.dep_edges[hd].prev_tex = ei;
            R.dep_head[ti] = ei;
            e->next_user = s->dep_edges;
            s->dep_edges = ei;
        }
    }
    const u32 pos = R.with_deps_count++;
    s->res_pos = pos;
    R.with_deps[pos] = idx;
    R.with_deps_bloom[pos] = bloom;
}

static void with_deps_remove(u32 idx) {
    ResSlot *s = &R.slots[idx];
    if (s->res_pos == NONE) return;
    if (s->dep_overflow) {
        s->dep_overflow = 0;
        if (R.dep_overflow_slots) R.dep_overflow_slots--;
    }
    u32 ei = s->dep_edges;
    s->dep_edges = NONE;
    while (ei != NONE) {
        ResDepEdge *e = &R.dep_edges[ei];
        const u32 next_u = e->next_user;
        if (e->prev_tex != NONE) R.dep_edges[e->prev_tex].next_tex = e->next_tex;
        else R.dep_head[e->tex] = e->next_tex;
        if (e->next_tex != NONE) R.dep_edges[e->next_tex].prev_tex = e->prev_tex;
        e->next_user = R.dep_edge_free;
        R.dep_edge_free = ei;
        ei = next_u;
    }
    const u32 last_pos = --R.with_deps_count;
    const u32 last = R.with_deps[last_pos];
    R.with_deps[s->res_pos] = last;
    R.with_deps_bloom[s->res_pos] = R.with_deps_bloom[last_pos];
    R.slots[last].res_pos = s->res_pos;
    s->res_pos = NONE;
}

static void waiting_remove(u32 idx) {
    ResSlot *s = &R.slots[idx];
    if (s->wait_pos == NONE) return;
    u32 last = R.waiting[--R.waiting_count];
    R.waiting[s->wait_pos] = last;
    R.slots[last].wait_pos = s->wait_pos;
    s->wait_pos = NONE;
}

static void unready_remove(u32 idx) {
    ResSlot *s = &R.slots[idx];
    if (s->unready_pos == NONE) return;
    u32 last = R.unready[--R.unready_count];
    R.unready[s->unready_pos] = last;
    R.slots[last].unready_pos = s->unready_pos;
    s->unready_pos = NONE;
}

static void dg_remove(u32 idx) {
    ResSlot *s = &R.slots[idx];
    if (s->dg_pos == NONE) return;
    u32 last = R.downgradeable[--R.downgradeable_count];
    R.downgradeable[s->dg_pos] = last;
    R.slots[last].dg_pos = s->dg_pos;
    s->dg_pos = NONE;
}

static void dg_sync(u32 idx) {
    ResSlot *s = &R.slots[idx];
    const int want = R.tail_count && s->refcount != 0xFFFFFFFFu && s->type == OSK_RES_TEXTURE &&
                     s->state == OSK_RES_RESIDENT && s->sidecar && !s->whole &&
                     s->first_mip < R.tail_ents[s->tail_idx].first_mip;
    if (want) {
        if (s->dg_pos == NONE) list_add(R.downgradeable, &R.downgradeable_count, &s->dg_pos, idx);
    } else {
        dg_remove(idx);
    }
}

static void lru_push(u32 idx) {
    ResSlot *s = &R.slots[idx];
    if (s->flags & F_IN_CACHE) return;
    u32 t = s->type;
    s->flags |= F_IN_CACHE;
    s->lru_next = NONE;
    s->lru_prev = R.lru_tail[t];
    if (R.lru_tail[t] != NONE) R.slots[R.lru_tail[t]].lru_next = idx;
    else R.lru_head[t] = idx;
    R.lru_tail[t] = idx;
}

static void lru_remove(u32 idx) {
    ResSlot *s = &R.slots[idx];
    if (!(s->flags & F_IN_CACHE)) return;
    u32 t = s->type;
    if (s->lru_prev != NONE) R.slots[s->lru_prev].lru_next = s->lru_next;
    else R.lru_head[t] = s->lru_next;
    if (s->lru_next != NONE) R.slots[s->lru_next].lru_prev = s->lru_prev;
    else R.lru_tail[t] = s->lru_prev;
    s->flags &= (u16)~F_IN_CACHE;
}

/* ---------------- slot lifetime ---------------- */
static void tex_hdr_free(ResSlot *s) {
    if (!s->tex_hdr) return;
    R.tex_hdr_free[R.tex_hdr_free_count++] = (u16)(s->tex_hdr - 1);
    s->tex_hdr = 0;
    s->flags &= (u16)~F_HDR_KNOWN;
}

static void slot_free(u32 idx) {
    ResSlot *s = &R.slots[idx];
    pending_remove(idx);
    lru_remove(idx);
    with_deps_remove(idx);
    waiting_remove(idx);
    unready_remove(idx);
    dg_remove(idx);
    tex_hdr_free(s);
    hash_remove(s->key);
    u16 gen = (u16)((s->gen + 1) & GEN_MASK);
    memset(s, 0, sizeof *s);
    s->gen = gen ? gen : 1;
    s->refcount = 0xFFFFFFFFu; /* marks free */
    s->lru_next = R.free_head;
    s->res_pos = s->wait_pos = s->unready_pos = s->dg_pos = s->dep_edges = NONE;
    R.free_head = idx;
    R.stats.slots_used--;
}

static int try_tail(u32 idx);
static void update_ready(u32 idx);
static u32 stream_prio(const ResSlot *s);
static u32 tail_level_bytes(u32 fmt, u32 w, u32 h) {
    switch (fmt) {
    case OSK_TEX_UBC1: case OSK_TEX_UBC4: return ((w + 3) / 4) * ((h + 3) / 4) * 8;
    case OSK_TEX_UBC2: case OSK_TEX_UBC3: case OSK_TEX_UBC5: return ((w + 3) / 4) * ((h + 3) / 4) * 16;
    case OSK_TEX_RGBA8: return w * h * 4;
    case OSK_TEX_RGB565: return w * h * 2;
    case OSK_TEX_L8: return w * h;
    default: return 0;
    }
}

/* Bytes of levels k..mip_count-1 (OSK_TEXTAIL_F_CHAIN_OK entries). */
static u32 tail_chain_bytes(const OskTexTailEntry *t, u32 k) {
    u32 sum = 0;
    for (u32 i = k; i < t->mip_count; i++) {
        u32 w = (u32)t->width >> i, h = (u32)t->height >> i;
        sum += tail_level_bytes(t->format, w ? w : 1, h ? h : 1);
    }
    return sum;
}

/* Wanted resident base level for a sidecar texture at priority p (progressive mips, T-S1): the smallest level
 * whose larger side is >= p * tex_dim_per_priority (full chain when the entry does not allow partial reads);
 * the tail level below tail_upgrade_priority. */
static u32 want_mip(const ResSlot *s, f32 p) {
    const OskTexTailEntry *t = &R.tail_ents[s->tail_idx];
    if (s->whole) return 0;
    if (p < R.cfg.tail_upgrade_priority) return t->first_mip;
    if (!(t->tail_flags & OSK_TEXTAIL_F_CHAIN_OK) || R.cfg.tex_dim_per_priority <= 0.0f) return 0;
    f32 need = p * R.cfg.tex_dim_per_priority;
    u32 big = t->width > t->height ? t->width : t->height, k = 0;
    while (k + 1 < t->first_mip && (f32)(big >> (k + 1)) >= need) k++;
    return k;
}

/* 1 when a resident, not upgrading texture should read a better mip level at priority p. */
static int needs_upgrade(const ResSlot *s, f32 p) {
    if (!s->first_mip) return 0;
    if (!s->sidecar) return p >= R.cfg.tex_upgrade_priority; /* header + tail path: tail -> full chain */
    u32 w = want_mip(s, p);
    return w < s->first_mip; /* smooth 1-mip progressive upgrades instead of jarring 4x jumps */
}

static u32 (*s_scabbards)(u64 mesh_key);
void osk_res_set_scabbards(u32 (*mask)(u64 mesh_key)) { s_scabbards = mask; }
static OskResHandle acquire(u64 key, OskResType type, f32 priority) {
    if (!R.initialized || !key) return 0;
    u32 idx = hash_find(key);
    if (idx == NONE) {
        if (R.free_head == NONE) {
            OSK_LOGE("res: slot table full (%u)", R.cfg.max_resources);
            return 0;
        }
        idx = R.free_head;
        ResSlot *s = &R.slots[idx];
        R.free_head = s->lru_next;
        u16 gen = s->gen;
        memset(s, 0, sizeof *s);
        s->gen = gen;
        s->key = key;
        s->type = (u8)type;
        s->state = OSK_RES_UNLOADED;
        s->lru_prev = s->lru_next = NONE;
        s->res_pos = s->wait_pos = s->unready_pos = s->dg_pos = s->dep_edges = NONE;
        s->touch_frame = R.frame;
        hash_insert(idx);
        R.stats.slots_used++;
        if (R.tl) memset(&R.tl[idx], 0, sizeof R.tl[idx]);
    }
    ResSlot *s = &R.slots[idx];
    if (s->type != type) {
        OSK_LOGE("res: key %016llx requested as type %d but is type %d", (unsigned long long)key, type, s->type);
        return 0;
    }
    s->refcount++;
    lru_remove(idx);
    if (s->touch_frame != R.frame || priority > s->priority) s->priority = priority;
    s->touch_frame = R.frame;
    if (s->state == OSK_RES_UNLOADED && R.tl && !R.tl[idx].want) R.tl[idx].want = tl_now();
    if (s->state == OSK_RES_UNLOADED) {
        if (type == OSK_RES_TEXTURE && R.tail_count && osk_render_busy()) {
            /* T-RTIDLE: avoid mid-frame osk_gfx_rt_sync inside try_tail(); osk_res_update() runs after RT sync. */
            if (!(s->flags & F_PENDING)) {
                pending_add(idx);
                if (R.defer_tail_count < R.cfg.max_resources) R.defer_tail[R.defer_tail_count++] = make_handle(idx);
            }
        } else if (!(type == OSK_RES_TEXTURE && try_tail(idx))) {
            pending_add(idx);
        }
    }
    return make_handle(idx);
}

OskResMesh osk_res_mesh_acquire(u64 key, f32 priority) { return acquire(key, OSK_RES_MESH, priority); }
OskResTexture osk_res_texture_acquire(u64 key, f32 priority) { return acquire(key, OSK_RES_TEXTURE, priority); }
OskResTerrain osk_res_terrain_acquire(u64 key, f32 priority) { return acquire(key, OSK_RES_TERRAIN, priority); }

static void gpu_alloc_cancel_now(u32 type, void *cookie) {
    if (!cookie) return;
    if (type == OSK_RES_MESH) R.gpu->mesh_alloc_cancel(R.gpu->user, cookie);
    else if (type == OSK_RES_TEXTURE) R.gpu->texture_alloc_cancel(R.gpu->user, cookie);
    else R.gpu->terrain_alloc_cancel(R.gpu->user, cookie);
}

static void gpu_destroy_now(u32 type, u32 h) {
    if (!h) return;
    if (type == OSK_RES_MESH) R.gpu->mesh_destroy(R.gpu->user, h);
    else if (type == OSK_RES_TEXTURE) R.gpu->texture_destroy(R.gpu->user, h);
    else R.gpu->terrain_destroy(R.gpu->user, h);
}

static void defer_gpu_flush(void) {
    for (u32 i = 0; i < R.defer_gpu_count; i++) {
        const ResDeferGpu *d = &R.defer_gpu[i];
        if (d->kind == 0) gpu_destroy_now(d->type, d->handle);
        else gpu_alloc_cancel_now(d->type, d->cookie);
    }
    R.defer_gpu_count = 0;
}

void osk_res_set_defer_gpu(int on) {
    if (!R.initialized) return;
    R.defer_gpu_explicit = on != 0;
    if (!R.defer_gpu_explicit && R.defer_gpu_count) defer_gpu_flush();
}

static void gpu_alloc_cancel(u32 type, void *cookie) {
    if (!cookie) return;
    if ((R.defer_gpu_explicit || osk_render_busy()) && R.defer_gpu_count < RES_DEFER_GPU_MAX) {
        R.defer_gpu[R.defer_gpu_count++] = (ResDeferGpu){1, (u8)type, 0, cookie};
        return;
    }
    gpu_alloc_cancel_now(type, cookie);
}

static void gpu_destroy(u32 type, u32 h) {
    if (!h) return;
    if ((R.defer_gpu_explicit || osk_render_busy()) && R.defer_gpu_count < RES_DEFER_GPU_MAX) {
        R.defer_gpu[R.defer_gpu_count++] = (ResDeferGpu){0, (u8)type, h, NULL};
        return;
    }
    gpu_destroy_now(type, h);
}

static void meta_free(ResSlot *s) {
    if (!s->meta) return;
    for (u32 i = 0; i < s->meta->dep_count; i++)
        if (s->meta->deps[i]) osk_res_release(s->meta->deps[i]);
    if (s->meta->mesh_occ) oskshim_free(s->meta->mesh_occ);
    oskshim_heap_free(R.meta_heap, s->meta);
    s->meta = NULL;
}

/* Cancel the outstanding read of a slot. Returns 1 if fully cancelled (allocation returned). */
static int cancel_read(u32 idx) {
    ResSlot *s = &R.slots[idx];
    if (!s->stream) return 1;
    int r = osk_stream_cancel(s->stream);
    if (r == 0) return 0; /* callback will run with OSK_STREAM_CANCELLED */
    s->stream = 0;
    R.in_flight--;
    if (!(s->flags & F_HDR_PENDING)) {
        gpu_alloc_cancel(s->type, s->cookie);
        R.stats.type[s->type].in_flight_bytes -= s->pend_bytes;
    }
    s->cookie = s->dst = NULL;
    s->pend_bytes = 0;
    s->lod_stage = 0;
    if (s->flags & F_UPGRADING) R.upg_in_flight--;
    s->flags &= (u16)~(F_HDR_PENDING | F_UPGRADING);
    return 1;
}

static void unload_resident(u32 idx) {
    ResSlot *s = &R.slots[idx];
    OskResTypeStats *ts = &R.stats.type[s->type];
    gpu_destroy(s->type, s->gpu);
    if (s->type == OSK_RES_TEXTURE && (s->flags & F_TAIL)) R.stats.tex_tail_resident--;
    ts->resident_bytes -= s->bytes;
    ts->resident_count--;
    s->gpu = 0;
    s->bytes = 0;
    s->flags &= (u16)~(F_TAIL | F_DIRTY);
    s->ready = OSK_RES_DRAW_NONE;
    with_deps_remove(idx);
    unready_remove(idx);
    dg_remove(idx);
    meta_free(s);
    R.upg_stall_frame = 0; /* freed resident bytes may unblock pending texture upgrades */
}

void osk_res_release(OskResHandle h) {
    u32 idx;
    ResSlot *s = slot_of(h, &idx);
    if (!s || s->refcount == 0) return;
    if (--s->refcount) return;
    if ((s->flags & F_MEMORY) && s->state == OSK_RES_RESIDENT) { /* no file to reload it from: free now */
        unload_resident(idx);
        slot_free(idx);
        return;
    }
    switch (s->state) {
    case OSK_RES_RESIDENT:
        pending_remove(idx);
        if (!(s->flags & F_UPGRADING) || cancel_read(idx)) lru_push(idx); /* else pushed by the cancel callback */
        break;
    case OSK_RES_UNLOADED:
    case OSK_RES_FAILED: slot_free(idx); break;
    case OSK_RES_QUEUED:
        if (cancel_read(idx)) slot_free(idx);
        else s->state = OSK_RES_EVICTING;
        break;
    case OSK_RES_LOADING:
        waiting_remove(idx);
        gpu_alloc_cancel(s->type, s->cookie);
        R.stats.type[s->type].in_flight_bytes -= s->pend_bytes;
        meta_free(s);
        slot_free(idx);
        break;
    default: break;
    }
}

static int g_touch_ahead; /* osk_res_touch_ahead: wanted soon, not on screen */
static void touch_slot(u32 idx, ResSlot *s, f32 priority) {
    if (!g_touch_ahead) s->seen_frame = R.frame + 1u; /* T-P5: wanted by something on screen this frame */
    /* resident with everything it needs: its place in the cache needs no more than a refresh every few updates (each one
     * walks the mesh's textures, all over memory) */
    if (s->settled && R.frame - s->touch_frame < 4u + (idx & 3u) && priority <= s->priority * 1.25f) return;
    if (s->touch_frame == R.frame && priority <= s->priority) return;
    s->priority = (s->touch_frame == R.frame && s->priority > priority) ? s->priority : priority;
    s->touch_frame = R.frame;
    if (s->stream && s->state == OSK_RES_QUEUED) osk_stream_set_priority(s->stream, stream_prio(s));
    if (s->type == OSK_RES_TEXTURE && s->state == OSK_RES_RESIDENT && s->refcount && (s->flags & F_TAIL) &&
        !(s->flags & (F_UPGRADING | F_PENDING)) && needs_upgrade(s, s->priority))
        pending_add(idx);
    if (s->meta) {
        /* per material slot (RES_MAT_DEPS = 5: diffuse, normal, glow, env, extra); was indexed i & 3 (audit #16) */
        static const f32 kind_w[5] = {1.0f, 0.5f, 0.5f, 0.25f, 0.25f};
        u8 settled = s->state == OSK_RES_RESIDENT;
        const int is_mesh = s->type == OSK_RES_MESH;
        for (u32 i = 0; i < s->meta->dep_count; i++) {
            const OskResHandle dh = s->meta->deps[i];
            if (!dh) continue;
            u32 tidx;
            ResSlot *t = slot_of(dh, &tidx);
            if (t) {
                touch_slot(tidx, t, s->priority * (is_mesh ? kind_w[i % 5u] : 1.0f));
                if (t->state != OSK_RES_RESIDENT || (t->flags & (F_UPGRADING | F_PENDING))) settled = 0;
            } else {
                settled = 0;
            }
        }
        s->settled = settled;
    } else s->settled = s->state == OSK_RES_RESIDENT && s->type != OSK_RES_TEXTURE;
}

void osk_res_touch(OskResHandle h, f32 priority) {
    u32 idx;
    ResSlot *s = slot_of(h, &idx);
    if (s) touch_slot(idx, s, priority);
}

void osk_res_touch_ahead(OskResHandle h, f32 priority) {
    g_touch_ahead = 1;
    osk_res_touch(h, priority);
    g_touch_ahead = 0;
}

/* ---------------- queries ---------------- */
static u32 gpu_if_resident(OskResHandle h, u32 type) {
    ResSlot *s = slot_of(h, NULL);
    if (!s || s->type != type || s->state != OSK_RES_RESIDENT) return 0;
    if (type != OSK_RES_TEXTURE && R.cfg.draw_gate && s->ready < OSK_RES_DRAW_LOW_MIP) return 0; /* textures loading */
    return s->gpu;
}
OskGpuMesh osk_res_mesh_gpu(OskResMesh h) { return gpu_if_resident(h, OSK_RES_MESH); }
OskGpuTexture osk_res_texture_gpu(OskResTexture h) { return gpu_if_resident(h, OSK_RES_TEXTURE); }
OskGpuMesh osk_res_terrain_gpu(OskResTerrain h) { return gpu_if_resident(h, OSK_RES_TERRAIN); }
int osk_res_mesh_occ(OskResMesh h, OskResMeshOcc *out) {
    const ResSlot *s = slot_of(h, NULL);
    if (!s || s->type != OSK_RES_MESH || s->state != OSK_RES_RESIDENT || !s->meta || !s->meta->mesh_occ) return 0;
    const ResMeshOcc *o = (const ResMeshOcc *)s->meta->mesh_occ;
    if (out) {
        const f32 *verts = (const f32 *)(const void *)(o + 1);
        out->verts = verts;
        out->tris = (const u16 *)(const void *)(verts + (u32)o->vert_count * 3u);
        out->vert_count = o->vert_count;
        out->tri_count = o->tri_count;
        out->area_score = o->area_score;
    }
    return 1;
}

const f32 *osk_res_terrain_occ(OskResTerrain h, f32 *z_min, f32 *z_max) {
    const ResSlot *s = slot_of(h, NULL);
    if (!s || s->type != OSK_RES_TERRAIN || s->state != OSK_RES_RESIDENT || !s->meta || !s->meta->terr_occ) return NULL;
    if (z_min) *z_min = s->meta->terr_occ[25];
    if (z_max) *z_max = s->meta->terr_occ[26];
    return s->meta->terr_occ;
}

OskGpuMesh osk_res_mesh_draw_info(OskResMesh h, const OskResSubmeshInfo **subs, u32 *count, f32 sphere[4]) {
    ResSlot *s = slot_of(h, NULL);
    if (!s || s->type != OSK_RES_MESH || s->state != OSK_RES_RESIDENT || !s->meta ||
        (R.cfg.draw_gate && s->ready < OSK_RES_DRAW_LOW_MIP)) {
        if (count) *count = 0;
        return 0;
    }
    if (subs) *subs = s->meta->subs;
    if (count) *count = s->meta->submesh_count;
    if (sphere) memcpy(sphere, s->meta->sphere, sizeof(f32) * 4);
    return s->gpu;
}

static OskGpuMesh mesh_emit_info_slot(const ResSlot *s, const OskResSubmeshInfo **subs, u32 *count,
                                      f32 bmin[3], f32 bmax[3], int *has_bounds, u32 *draw_state_out) {
    if (!s || s->type != OSK_RES_MESH || s->state != OSK_RES_RESIDENT) {
        if (draw_state_out) *draw_state_out = OSK_RES_DRAW_NONE;
        if (count) *count = 0;
        if (has_bounds) *has_bounds = 0;
        return 0;
    }
    if (draw_state_out) *draw_state_out = s->ready;
    if (!s->meta || (R.cfg.draw_gate && s->ready < OSK_RES_DRAW_LOW_MIP)) {
        if (count) *count = 0;
        if (has_bounds) *has_bounds = 0;
        return 0;
    }
    if (subs) *subs = s->meta->subs;
    if (count) *count = s->meta->submesh_count;
    if (bmin && bmax) {
        const f32 *b = s->meta->bounds;
        const int ok = b[0] <= b[3] && b[1] <= b[4] && b[2] <= b[5];
        if (has_bounds) *has_bounds = ok;
        if (ok) {
            bmin[0] = b[0]; bmin[1] = b[1]; bmin[2] = b[2];
            bmax[0] = b[3]; bmax[1] = b[4]; bmax[2] = b[5];
        }
    } else if (has_bounds) {
        *has_bounds = 0;
    }
    return s->gpu;
}

OskGpuMesh osk_res_mesh_emit_info(OskResMesh h, const OskResSubmeshInfo **subs, u32 *count,
                                  f32 bmin[3], f32 bmax[3], int *has_bounds, u32 *draw_state_out) {
    return mesh_emit_info_slot(slot_of(h, NULL), subs, count, bmin, bmax, has_bounds, draw_state_out);
}

OskGpuMesh osk_res_mesh_touch_emit_info(OskResMesh h, f32 priority, int ahead, const OskResSubmeshInfo **subs,
                                        u32 *count, f32 bmin[3], f32 bmax[3], int *has_bounds, u32 *draw_state_out) {
    u32 idx;
    ResSlot *s = slot_of(h, &idx);
    if (s) {
        if (ahead) {
            g_touch_ahead = 1;
            touch_slot(idx, s, priority);
            g_touch_ahead = 0;
        } else {
            touch_slot(idx, s, priority);
        }
    }
    return mesh_emit_info_slot(s, subs, count, bmin, bmax, has_bounds, draw_state_out);
}

u32 osk_res_mesh_blood_subs(OskResMesh h, const OskResSubmeshInfo **subs) {
    ResSlot *s = slot_of(h, NULL);
    if (!s || s->type != OSK_RES_MESH || s->state != OSK_RES_RESIDENT || !s->meta || !s->meta->blood_count ||
        (R.cfg.draw_gate && s->ready < OSK_RES_DRAW_LOW_MIP))
        return 0;
    *subs = s->meta->subs + s->meta->submesh_count;
    return s->meta->blood_count;
}

const OskMeshBillboard *osk_res_mesh_billboards(OskResMesh h, u32 *count) {
    ResSlot *s = slot_of(h, NULL);
    if (!s || s->type != OSK_RES_MESH || !s->meta || !s->meta->bb) {
        if (count) *count = 0;
        return NULL;
    }
    if (count) *count = s->meta->bb_count;
    return s->meta->bb;
}

int osk_res_mesh_has_lod_cells(OskResMesh h) {
    ResSlot *s = slot_of(h, NULL);
    return s && s->type == OSK_RES_MESH && s->meta && s->meta->lod_cells;
}

int osk_res_mesh_bounds(OskResMesh h, f32 mn[3], f32 mx[3]) {
    ResSlot *s = slot_of(h, NULL);
    if (!s || s->type != OSK_RES_MESH || !s->meta) return 0;
    memcpy(mn, s->meta->bounds, sizeof(f32) * 3);
    memcpy(mx, s->meta->bounds + 3, sizeof(f32) * 3);
    return 1;
}

int osk_res_timeline(OskResHandle h, OskResTimeline *out) {
    u32 idx;
    if (!R.tl || !slot_of(h, &idx)) return 0;
    *out = R.tl[idx];
    return 1;
}

OskResState osk_res_state(OskResHandle h) {
    ResSlot *s = slot_of(h, NULL);
    return s ? (OskResState)s->state : OSK_RES_FAILED;
}

u32 osk_res_texture_first_mip(OskResTexture h) {
    ResSlot *s = slot_of(h, NULL);
    return s ? s->first_mip : 0;
}

u32 osk_res_draw_state(OskResHandle h) {
    ResSlot *s = slot_of(h, NULL);
    if (!s || s->state != OSK_RES_RESIDENT) return OSK_RES_DRAW_NONE;
    if (s->type == OSK_RES_TEXTURE) return (s->flags & F_TAIL) ? OSK_RES_DRAW_LOW_MIP : OSK_RES_DRAW_FULL;
    return s->ready;
}

/* ---------------- dependency binding ---------------- */
/* Texture dependencies per mesh material: diffuse, normal, glow, env (or palette), extra (T-CHARS2, mesh v1.8). */
#define RES_MAT_DEPS 5
static u64 res_material_extra_key(const OskMaterial *m) {
    if ((m->flags & OSK_MAT_SUBSURFACE) && (m->shader_class == OSK_SHADER_SKIN || m->shader_class == OSK_SHADER_FACEGEN))
        return m->env_mask_key;
    if (m->shader_class == OSK_SHADER_EYE) return m->env_mask_key;
    if (osk_material_shines(m)) return m->env_mask_key;
    return 0;
}

static u32 dep_ready(u32 h) {
    ResSlot *d = slot_of(h, NULL);
    return !d || d->state == OSK_RES_RESIDENT || d->state == OSK_RES_FAILED;
}

static void build_mesh_textures(const ResMeta *m) {
    for (u32 i = 0; i < m->material_count; i++) {
        OskMaterialTextures *t = &R.mat_scratch[i];
        t->diffuse = osk_res_texture_gpu(m->deps[i * RES_MAT_DEPS + 0]);
        t->normal = osk_res_texture_gpu(m->deps[i * RES_MAT_DEPS + 1]);
        t->glow = osk_res_texture_gpu(m->deps[i * RES_MAT_DEPS + 2]);
        t->env = osk_res_texture_gpu(m->deps[i * RES_MAT_DEPS + 3]);
        t->extra = osk_res_texture_gpu(m->deps[i * RES_MAT_DEPS + 4]);
    }
}

const char *osk_res_mesh_texture_note(OskResMesh h, u32 material, u32 slot, char *buf, u32 cap) {
    static const char *const kState[] = {"waiting", "queued", "loading", "there", "leaving", "failed"};
    const ResSlot *s = slot_of(h, NULL), *t;
    if (!s || s->type != OSK_RES_MESH || !s->meta || material >= s->meta->material_count || slot >= RES_MAT_DEPS) return NULL;
    if (!(t = slot_of(s->meta->deps[material * RES_MAT_DEPS + slot], NULL))) return NULL;
    snprintf(buf, cap, "%016llx %s%s gpu %x", (unsigned long long)t->key, (u32)t->state < OSK_ARRAY_COUNT(kState) ? kState[t->state] : "?",
             (t->flags & F_TAIL) ? " (tail)" : "", (unsigned)t->gpu);
    return buf;
}

static void build_terrain_textures(const ResMeta *m, OskGpuTexture out[4][5]) {
    for (u32 q = 0; q < 4; q++)
        for (u32 l = 0; l < 5; l++) out[q][l] = osk_res_texture_gpu(m->deps[q * 5 + l]);
}

static void mark_dirty(u32 idx) {
    ResSlot *s = &R.slots[idx];
    if (s->flags & F_DIRTY) return;
    s->flags |= F_DIRTY;
    R.dirty_bits[idx >> 5] |= 1u << (idx & 31u);
    R.dirty[R.dirty_count++] = idx;
}

static void mark_failed(u32 idx, const char *why) {
    ResSlot *s = &R.slots[idx];
    OSK_LOGW("res: %016llx (type %d) failed: %s", (unsigned long long)s->key, s->type, why);
    s->state = OSK_RES_FAILED;
    pending_remove(idx);
    R.stats.failures++;
    if (s->refcount == 0) slot_free(idx);
}

/* A read that failed (the card is away for a moment: the Vita slept, an adapter hiccups) or brought something else than what
 * the converter wrote is not the last word: the resource is asked for again, later each time. */
static void mark_failed_again(u32 idx, const char *why, u32 most) {
    ResSlot *s = &R.slots[idx];
    const OskResHandle h = make_handle(idx);
    const int wanted = s->refcount != 0;
    u32 i = 0;
    OskPak *pak = NULL;
    const char *file = osk_assets_find(s->key, &pak) ? osk_pak_path(pak) : "";
    while (i < R.again_count && R.again[i].h != h) i++;
    if (i < R.again_count || (wanted && R.again_count < RES_AGAIN_MAX)) {
        if (i == R.again_count) R.again[R.again_count++].h = h, R.again[i].tries = 0;
        const u32 n = R.again[i].tries++;
        R.again[i].at = n < most ? R.frame + (30u << (n < 6u ? n : 6u)) : 0;
        if (n == 0 || n == most) OSK_LOGW("res: %s of %s: %s", why, file, n ? "given up" : "tried again");
        if (n >= most) {
            const char *name = strrchr(file, '/');
            if (!R.damaged[0]) snprintf(R.damaged, sizeof R.damaged, "%s", name ? name + 1 : file);
        }
    }
    mark_failed(idx, why);
}
static void again_step(void) {
    for (u32 i = 0; i < R.again_count;) {
        u32 idx;
        ResSlot *s = slot_of(R.again[i].h, &idx);
        if (!s || s->state == OSK_RES_RESIDENT) { /* let go, or it came */
            R.again[i] = R.again[--R.again_count];
            continue;
        }
        if (R.again[i].at && s->state == OSK_RES_FAILED && s->refcount && (s32)(R.frame - R.again[i].at) >= 0) {
            s->state = OSK_RES_UNLOADED;
            pending_add(idx);
        }
        i++;
    }
}
const char *osk_res_damaged(void) { return R.damaged[0] ? R.damaged : NULL; }

static void finish_resident(u32 idx, u32 gpu) {
    ResSlot *s = &R.slots[idx];
    OskResTypeStats *ts = &R.stats.type[s->type];
    ts->in_flight_bytes -= s->pend_bytes;
    if (!gpu) {
        gpu_alloc_cancel(s->type, s->cookie);
        s->cookie = s->dst = NULL;
        s->pend_bytes = 0;
        meta_free(s);
        mark_failed(idx, "gpu create");
        return;
    }
    s->gpu = gpu;
    s->bytes = s->pend_bytes;
    s->pend_bytes = 0;
    s->cookie = s->dst = NULL;
    s->state = OSK_RES_RESIDENT;
    ts->resident_bytes += s->bytes;
    ts->resident_count++;
    ts->loads++;
    if (s->meta && s->meta->dep_count) with_deps_add(idx);
    if (s->type != OSK_RES_TEXTURE) update_ready(idx);
    if (s->refcount == 0) lru_push(idx);
}

static void slot_free_io(ResSlot *s) {
    if (s->io_occ) { oskshim_free(s->io_occ); s->io_occ = NULL; }
    if (s->io_btr_cells) { oskshim_free(s->io_btr_cells); s->io_btr_cells = NULL; }
    if (s->io_skin_mw) { oskshim_free(s->io_skin_mw); s->io_skin_mw = NULL; }
    if (s->io_skin_vb) { free(s->io_skin_vb); s->io_skin_vb = NULL; }
    free(s->io_runs);
    s->io_runs = NULL;
    free(s->io_fx);
    s->io_fx = NULL;
    free(s->io_skv);
    s->io_skv = NULL;
    s->io_btr_count = 0;
    s->io_skin_mw_count = 0;
    s->io_skin_vb_bytes = 0;
    s->io_ls_verts = 0;
    s->io_at_mats = 0;
    s->io_ls_patched = s->io_ls_stale = s->io_at_stale = s->io_patched = 0;
    s->io_occ_done = 0;
}

const OskResMeshIoHint *osk_res_mesh_io_hint(void) {
    return R.has_io_hint ? &R.cur_io_hint : NULL;
}

static void create_with_deps(u32 idx) {
    ResSlot *s = &R.slots[idx];
    waiting_remove(idx);
    u64 t0 = oskshim_time_us();
    u32 gpu;
    if (s->type == OSK_RES_MESH) {
        build_mesh_textures(s->meta);
        if (s->io_btr_cells || s->io_skin_mw || s->io_skin_vb || s->io_runs || s->io_fx || s->io_skv) {
            R.cur_io_hint.btr_cells = s->io_btr_cells;
            R.cur_io_hint.btr_cell_count = s->io_btr_count;
            R.cur_io_hint.skin_mw = s->io_skin_mw;
            R.cur_io_hint.skin_mw_count = s->io_skin_mw_count;
            R.cur_io_hint.skin_vb_ptr = &s->io_skin_vb;
            R.cur_io_hint.skin_vb_bytes = s->io_skin_vb_bytes;
            R.cur_io_hint.runs_ptr = &s->io_runs;
            R.cur_io_hint.fx_ptr = &s->io_fx;
            R.cur_io_hint.skv_ptr = &s->io_skv;
            R.has_io_hint = 1;
        }
        gpu = R.gpu->mesh_create(R.gpu->user, s->cookie, R.mat_scratch);
        R.has_io_hint = 0;
        if (s->io_btr_cells) { oskshim_free(s->io_btr_cells); s->io_btr_cells = NULL; s->io_btr_count = 0; }
        if (s->io_skin_mw) { oskshim_free(s->io_skin_mw); s->io_skin_mw = NULL; s->io_skin_mw_count = 0; }
        if (s->io_skin_vb) { free(s->io_skin_vb); s->io_skin_vb = NULL; s->io_skin_vb_bytes = 0; }
        free(s->io_runs);
        s->io_runs = NULL;
        free(s->io_fx);
        s->io_fx = NULL;
        free(s->io_skv);
        s->io_skv = NULL;
    } else {
        OskGpuTexture lt[4][5];
        build_terrain_textures(s->meta, lt);
        gpu = R.gpu->terrain_create(R.gpu->user, s->cookie, (const OskGpuTexture(*)[5])lt);
    }
    u32 us = (u32)(oskshim_time_us() - t0);
    R.stats.creates++;
    R.stats.create_us_total += us;
    if (us > R.stats.create_us_max) R.stats.create_us_max = us;
    finish_resident(idx, gpu);
}

static int late_binding(u32 type) {
    return type == OSK_RES_MESH ? R.cfg.ext.mesh_set_textures != NULL : R.cfg.ext.terrain_set_textures != NULL;
}

static u8 pass_for(u32 flags) {
    if (flags & OSK_MAT_SKY) return OSK_PASS_SKY;
    if (flags & OSK_MAT_WATER) return OSK_PASS_WATER;
    if (flags & OSK_MAT_ALPHA_BLEND) return OSK_PASS_TRANSLUCENT;
    if (flags & OSK_MAT_ALPHA_TEST) return OSK_PASS_ALPHA_TEST;
    return OSK_PASS_OPAQUE;
}

/* T-ALPHA: marks the listed alpha-tested materials of a just-arrived mesh payload with the OSK_MAT_AT_SOLID hint
 * (before the renderer's mesh_create reads them); the renderer decides per frame whether to draw them opaque
 * (gfx.h osk_gfx_set_at_solid). */
static void at_solid_patch_buf(u64 key, OskMaterial *mats, u32 nmat, u32 *mats_out, int *stale_out) {
    *mats_out = 0;
    *stale_out = 0;
    if (!mats || !R.at_count) return;
    u32 lo = 0, hi = R.at_count;
    while (lo < hi) {
        u32 mid = (lo + hi) >> 1;
        if (R.at_ents[mid].mesh_key < key) lo = mid + 1;
        else hi = mid;
    }
    if (lo >= R.at_count || R.at_ents[lo].mesh_key != key) return;
    const OskAtSolidEntry *a = &R.at_ents[lo];
    const OskPakEntry *e = osk_assets_find(key, NULL);
    if (!e || e->offset != a->src_offset || e->size != a->src_size) {
        *stale_out = 1;
        return;
    }
    u32 n = 0;
    for (u32 i = 0; i < nmat && i < 32; i++) {
        if (!(a->material_mask & (1u << i)) || !(mats[i].flags & OSK_MAT_ALPHA_TEST)) continue;
        mats[i].flags |= OSK_MAT_AT_SOLID;
        n++;
    }
    *mats_out = n;
}

static void at_solid_apply_stats(u32 nmats, int stale) {
    if (stale && !R.stats.at_solid_stale++)
        OSK_LOGE("res: atsolid.osk does not match the mounted mesh paks: its materials stay alpha-tested (slower); "
                 "rebuild it with osk-view --atsolid-scan and copy it with meshes.osk");
    if (nmats) {
        R.stats.at_solid_meshes++;
        R.stats.at_solid_materials += nmats;
    }
}

static void at_solid_patch(u64 key, OskMaterial *mats, u32 nmat) {
    u32 n = 0;
    int stale = 0;
    at_solid_patch_buf(key, mats, nmat, &n, &stale);
    at_solid_apply_stats(n, stale);
}

/* T-LODSNOW: an object-LOD mesh (.bto) listed in lodsnow.osk: its "model-space" normal map is really a tangent-space one,
 * so it is dropped (mode 3 keeps it for lodsnowpx_f) (the block is lit by its vertex normals: lod_v + lit_f), and with snow vertices the vertex colour alpha
 * becomes the snow mark (lodsnow_v). Runs before the renderer's mesh_create and before the textures are acquired. */
static void lod_snow_patch_buf(u64 key, u8 *p, u32 size, u32 *verts_out, int *patched_out, int *stale_out) {
    *verts_out = 0;
    *patched_out = 0;
    *stale_out = 0;
    if (!R.ls_count) return;
    u32 lo = 0, hi = R.ls_count;
    while (lo < hi) {
        u32 mid = (lo + hi) >> 1;
        if (R.ls_ents[mid].mesh_key < key) lo = mid + 1;
        else hi = mid;
    }
    if (lo >= R.ls_count || R.ls_ents[lo].mesh_key != key) return;
    const OskLodSnowEntry *e = &R.ls_ents[lo];
    const OskMeshHeader *h = (const OskMeshHeader *)p;
    if (size != e->src_size || h->vertex_count != e->vertex_count || h->vertex_format != OSK_VF_STATIC ||
        osk_lodsnow_hash(h, sizeof *h) != e->header_hash ||
        (u64)h->vertex_offset + (u64)h->vertex_count * h->vertex_stride > size ||
        (u64)e->data_first + e->data_size > R.ls_data_size) {
        *stale_out = 1;
        return;
    }
    const int snow = R.ls_mode >= 2 && e->data_size, px = R.ls_mode >= 3 && snow,
              as_hd = (e->flags & OSK_LODSNOW_AS_HD) != 0;
    OskMaterial *mats = (OskMaterial *)(void *)(p + h->material_offset);
    for (u32 i = 0; i < h->material_count; i++) {
        if (mats[i].shader_class != OSK_SHADER_LOD) continue;
        if (px && mats[i].normal_key && !(mats[i].flags & OSK_MAT_ALPHA_TEST)) {
            mats[i].flags = (mats[i].flags & ~(u32)OSK_MAT_MODEL_SPACE_NORMALS) | OSK_MAT_NORMAL_MAP;
        } else {
            mats[i].flags &= ~(u32)(OSK_MAT_MODEL_SPACE_NORMALS | OSK_MAT_NORMAL_MAP);
            mats[i].normal_key = 0;
        }
        if (!snow) continue;
        mats[i].flags |= OSK_MAT_LOD_SNOW;
        const f32 *col = k_osk_lodsnow_color[as_hd || (mats[i].flags & OSK_MAT_VERTEX_COLOR)]; /* only the HD shapes have */
        for (u32 k = 0; k < 3; k++) mats[i].specular[k] = col[k];
    }
    *patched_out = 1;
    if (!snow) return;
    u8 *alpha = p + h->vertex_offset + 19; /* OSK_VF_STATIC colour alpha */
    const u32 stride = h->vertex_stride;
    const OskSubmesh *subs = (const OskSubmesh *)(const void *)(p + h->submesh_offset);
    const u8 *d = R.ls_data + e->data_first, *end = d + e->data_size;
    for (u32 v = 0, bare = 1; d < end && v < h->vertex_count; bare ^= 1u) {
        u32 n = 0;
        for (u32 s = 0; d < end && s < 28; s += 7) {
            const u8 b = *d++;
            n |= (u32)(b & 0x7Fu) << s;
            if (!(b & 0x80u)) break;
        }
        if (n > h->vertex_count - v) n = h->vertex_count - v;
        if (bare)
            for (u32 i = 0; i < n; i++) alpha[(v + i) * stride] = 0;
        else if (px || as_hd) /* the plain shapes: the HD rule's alpha that gives theirs (osk/lodsnow.h) */
            for (u32 k = 0; k < h->submesh_count; k++) {
                if (subs[k].material >= h->material_count ||
                    (mats[subs[k].material].flags & (OSK_MAT_LOD_SNOW | OSK_MAT_VERTEX_COLOR)) != OSK_MAT_LOD_SNOW)
                    continue;
                const u32 a = subs[k].vertex_first > v ? subs[k].vertex_first : v;
                const u32 z = subs[k].vertex_first + subs[k].vertex_count < v + n ? subs[k].vertex_first + subs[k].vertex_count : v + n;
                for (u32 i = a; i < z; i++) alpha[i * stride] = as_hd ? OSK_LODSNOW_HD_ALPHA : OSK_LODSNOW_PLAIN_ALPHA;
            }
        v += n;
    }
    *verts_out = e->vertex_count;
}

static void lod_snow_apply_stats(int patched, u32 verts, int stale) {
    if (stale && !R.stats.lod_snow_stale++)
        OSK_LOGE("res: lodsnow.osk does not match the mounted mesh paks: distant rocks keep the old light and no snow; "
                 "rebuild it with osk-lodsnow");
    if (patched) R.stats.lod_snow_meshes++;
    R.stats.lodsnow_vertices += verts;
}

static void lod_snow_patch(u64 key, u8 *p, u32 size) {
    u32 verts = 0;
    int patched = 0, stale = 0;
    lod_snow_patch_buf(key, p, size, &verts, &patched, &stale);
    lod_snow_apply_stats(patched, verts, stale);
}

/* Runtime conservative opaque triangle occluder builder (mirrors tools/oskc/main_occmesh.cpp).
 * Runs once per qualifying large static mesh (>= 200 u) during on_mesh_payload using burst memcpy from CDRAM.
 * Only strictly opaque single-sided submeshes are read; vertices are pushed strictly inward along outward normals
 * by (8.0 + 1.25 * lod_err) and open boundary edges are inset along the surface by 6.0 u -> zero false culls. */
static int mocc_mat_ok(const OskMaterial *mt, const OskSubmesh *sm) {
    if (!mt || !sm) return 0;
    if (mt->flags & (OSK_MAT_ALPHA_TEST | OSK_MAT_ALPHA_BLEND | OSK_MAT_NO_ZWRITE | OSK_MAT_DECAL | OSK_MAT_EFFECT |
                     OSK_MAT_SKY | OSK_MAT_WATER | OSK_MAT_REFRACTION | OSK_MAT_TREE_ANIM | OSK_MAT_TWO_SIDED))
        return 0;
    if (mt->shader_class == OSK_SHADER_FOLIAGE || mt->shader_class == OSK_SHADER_EFFECT ||
        mt->shader_class == OSK_SHADER_SKY || mt->shader_class == OSK_SHADER_WATER || mt->shader_class == OSK_SHADER_LOD)
        return 0;
    if (mt->diffuse_key && mt->diffuse_key == mt->normal_key) return 0;
    if (sm->flags & (OSK_SUBMESH_ANIMATED | OSK_SUBMESH_BILLBOARD | OSK_SUBMESH_WEAPON_BLOOD)) return 0;
    return 1;
}

static ResMeshOcc *mesh_occ_build(const u8 *pl, u32 sz) {
    OskMeshHeader hdr;
    if (sz < sizeof hdr) return NULL;
    memcpy(&hdr, pl, sizeof hdr);
    if ((hdr.vertex_format != OSK_VF_STATIC && hdr.vertex_format != OSK_VF_STATIC_NM) ||
        (hdr.flags & OSK_MESH_F_LODCELLS) || hdr.vertex_stride < 6u || hdr.vertex_stride > 64u ||
        !hdr.submesh_count || hdr.submesh_count > RES_MOCC_MAX_SUBS || !hdr.material_count ||
        hdr.material_count > MESH_MAX_MATERIALS)
        return NULL;
    const f32 ex = hdr.bounds_max[0] - hdr.bounds_min[0];
    const f32 ey = hdr.bounds_max[1] - hdr.bounds_min[1];
    const f32 ez = hdr.bounds_max[2] - hdr.bounds_min[2];
    f32 max_ext = ex > ey ? ex : ey;
    if (ez > max_ext) max_ext = ez;
    if (max_ext < 200.0f) return NULL;
    for (u32 i = 0; i < 3u; i++) /* (a damaged header: its positions would not fit the grid below) */
        if (!(fabsf(hdr.pos_bias[i]) + 32768.0f * fabsf(hdr.pos_scale[i]) < 1e8f)) return NULL;
    if ((u64)hdr.vertex_offset + (u64)hdr.vertex_count * hdr.vertex_stride > sz ||
        (u64)hdr.index_offset + (u64)hdr.index_count * 2u > sz)
        return NULL;

    if (!R.mocc_scratch) return NULL;
    ResMeshOccScratch *sc = R.mocc_scratch;
    if ((u64)hdr.submesh_offset + (u64)hdr.submesh_count * sizeof(OskSubmesh) > sz ||
        (u64)hdr.material_offset + (u64)hdr.material_count * sizeof(OskMaterial) > sz)
        return NULL;
    memcpy(sc->subs, pl + hdr.submesh_offset, (size_t)hdr.submesh_count * sizeof(OskSubmesh));
    memcpy(sc->mats, pl + hdr.material_offset, (size_t)hdr.material_count * sizeof(OskMaterial));

    int any_ok = 0;
    for (u32 s = 0; s < hdr.submesh_count; s++) {
        const OskSubmesh *sm = &sc->subs[s];
        if (sm->material < hdr.material_count && mocc_mat_ok(&sc->mats[sm->material], sm) &&
            sm->vertex_count > 0u && sm->vertex_count <= RES_MOCC_MAX_VERTS && sm->index_count >= 3u) {
            any_ok = 1;
            break;
        }
    }
    if (!any_ok) return NULL;

    /* Prefer highest per-mesh LOD level when present (already meshopt-simplified with locked borders). */
    OskMeshLodRange lod_ranges[RES_MOCC_MAX_SUBS];
    int use_lod = 0;
    f32 lod_err = 0.0f;
    if ((hdr.flags & OSK_MESH_F_LODS) && hdr.reserved[0] &&
        (u64)hdr.reserved[0] + sizeof(OskMeshLodTable) <= sz) {
        OskMeshLodTable lt;
        memcpy(&lt, pl + hdr.reserved[0], sizeof lt);
        if (lt.magic == OSK_MESH_LOD_MAGIC && lt.level_count > 0u && lt.level_count <= OSK_MESH_MAX_LODS &&
            lt.submesh_count == hdr.submesh_count) {
            const u32 lv = lt.level_count - 1u;
            const u64 roff = (u64)hdr.reserved[0] + sizeof(OskMeshLodTable) +
                             (u64)lv * hdr.submesh_count * sizeof(OskMeshLodRange);
            if (roff + (u64)hdr.submesh_count * sizeof(OskMeshLodRange) <= sz) {
                memcpy(lod_ranges, pl + roff, (size_t)hdr.submesh_count * sizeof(OskMeshLodRange));
                u32 ltris = 0;
                for (u32 s = 0; s < hdr.submesh_count; s++) {
                    const OskSubmesh *sm = &sc->subs[s];
                    if (sm->material < hdr.material_count && mocc_mat_ok(&sc->mats[sm->material], sm))
                        ltris += lod_ranges[s].index_count / 3u;
                }
                if (ltris > 0u) {
                    use_lod = 1;
                    lod_err = lt.error[lv] > 0.0f ? lt.error[lv] : 0.0f;
                }
            }
        }
    }

    typedef struct {
        f32 p[3][3];
        f32 area;
    } CandTri;
    CandTri best[RES_MOCC_MAX_TRIS];
    u32 nb = 0;
    u32 min_slot = 0;
    f32 min_area = 0.0f;
    const u32 stride = hdr.vertex_stride;
    const u32 per = sizeof(sc->vstage) / stride;
    const f32 sx = hdr.pos_scale[0], sy = hdr.pos_scale[1], szc = hdr.pos_scale[2];
    const f32 bx = hdr.pos_bias[0], by = hdr.pos_bias[1], bz = hdr.pos_bias[2];

    for (u32 s = 0; s < hdr.submesh_count; s++) {
        const OskSubmesh *sm = &sc->subs[s];
        if (sm->material >= hdr.material_count || !mocc_mat_ok(&sc->mats[sm->material], sm)) continue;
        if (!sm->vertex_count || sm->vertex_count > RES_MOCC_MAX_VERTS) continue;
        const u32 ifirst = use_lod ? lod_ranges[s].index_first : sm->index_first;
        const u32 icount = use_lod ? lod_ranges[s].index_count : sm->index_count;
        if (icount < 3u || (u64)hdr.index_offset + ((u64)ifirst + icount) * 2u > sz) continue;
        if ((u64)hdr.vertex_offset + ((u64)sm->vertex_first + sm->vertex_count) * stride > sz) continue;
        /* Burst-copy submesh vertices from CDRAM once and dequantize positions. */
        for (u32 v0 = 0; v0 < sm->vertex_count; v0 += per) {
            const u32 cnt = sm->vertex_count - v0 < per ? sm->vertex_count - v0 : per;
            memcpy(sc->vstage, pl + hdr.vertex_offset + (size_t)(sm->vertex_first + v0) * stride,
                   (size_t)(cnt - 1u) * stride + 6u);
            for (u32 j = 0; j < cnt; j++) {
                s16 q[3];
                memcpy(q, sc->vstage + (size_t)j * stride, 6u);
                sc->vpos[v0 + j][0] = (f32)q[0] * sx + bx;
                sc->vpos[v0 + j][1] = (f32)q[1] * sy + by;
                sc->vpos[v0 + j][2] = (f32)q[2] * szc + bz;
            }
        }
        /* Burst-copy submesh indices in 512-u16 (1 KB) chunks, keeping the top 48 largest non-sliver triangles. */
        const u32 nt_sub = icount / 3u;
        const u32 lim_tris = nt_sub > 4096u ? 4096u : nt_sub;
        for (u32 t0 = 0; t0 < lim_tris;) {
            const u32 batch_t = (lim_tris - t0) < 170u ? (lim_tris - t0) : 170u; /* 170 * 3 = 510 <= 512 */
            memcpy(sc->istage, pl + hdr.index_offset + (size_t)(ifirst + t0 * 3u) * 2u, (size_t)batch_t * 6u);
            for (u32 b = 0; b < batch_t; b++) {
                const u32 i0 = sc->istage[b * 3u + 0u];
                const u32 i1 = sc->istage[b * 3u + 1u];
                const u32 i2 = sc->istage[b * 3u + 2u];
                if (i0 >= sm->vertex_count || i1 >= sm->vertex_count || i2 >= sm->vertex_count ||
                    i0 == i1 || i1 == i2 || i2 == i0)
                    continue;
                const f32 *p0 = sc->vpos[i0], *p1 = sc->vpos[i1], *p2 = sc->vpos[i2];
                const f32 e0x = p1[0] - p0[0], e0y = p1[1] - p0[1], e0z = p1[2] - p0[2];
                const f32 e1x = p2[0] - p0[0], e1y = p2[1] - p0[1], e1z = p2[2] - p0[2];
                const f32 cx = e0y * e1z - e0z * e1y;
                const f32 cy = e0z * e1x - e0x * e1z;
                const f32 cz = e0x * e1y - e0y * e1x;
                const f32 a2_sq = cx * cx + cy * cy + cz * cz;
                if (a2_sq < 160000.0f) continue; /* area < 200 u^2 */
                const f32 area2 = sqrtf(a2_sq);
                const f32 area = 0.5f * area2;
                if (nb == RES_MOCC_MAX_TRIS && area <= min_area) continue;
                const f32 e2x = p2[0] - p1[0], e2y = p2[1] - p1[1], e2z = p2[2] - p1[2];
                const f32 l0 = e0x * e0x + e0y * e0y + e0z * e0z;
                const f32 l1 = e1x * e1x + e1y * e1y + e1z * e1z;
                const f32 l2 = e2x * e2x + e2y * e2y + e2z * e2z;
                f32 lm = l0 > l1 ? l0 : l1;
                if (l2 > lm) lm = l2;
                /* alt = area2 / sqrt(lm) >= 18.0 <=> a2_sq >= 324.0 * lm */
                if (a2_sq < 324.0f * lm) continue;
                u32 dst;
                if (nb < RES_MOCC_MAX_TRIS) {
                    dst = nb++;
                } else {
                    dst = min_slot;
                }
                memcpy(best[dst].p[0], p0, 12u);
                memcpy(best[dst].p[1], p1, 12u);
                memcpy(best[dst].p[2], p2, 12u);
                best[dst].area = area;
                if (nb == RES_MOCC_MAX_TRIS) {
                    min_area = best[0].area;
                    min_slot = 0;
                    for (u32 k = 1u; k < RES_MOCC_MAX_TRIS; k++) {
                        if (best[k].area < min_area) {
                            min_area = best[k].area;
                            min_slot = k;
                        }
                    }
                }
            }
            t0 += batch_t;
        }
    }

    if (!nb) return NULL;
    f32 total_area = 0.0f;
    for (u32 t = 0; t < nb; t++) total_area += best[t].area;
    if (total_area < 25000.0f) return NULL;

    /* Compact and weld vertices of the <= 48 kept triangles (<= 144 vertices). */
    f32 cv[RES_MOCC_MAX_TRIS * 3u][3];
    s32 qv[RES_MOCC_MAX_TRIS * 3u][3];
    u16 ct[RES_MOCC_MAX_TRIS * 3u];
    f32 old_n[RES_MOCC_MAX_TRIS][3];
    u32 nv = 0, nt = 0;
    for (u32 t = 0; t < nb; t++) {
        u16 tri_i[3];
        for (u32 k = 0; k < 3u; k++) {
            const f32 *p = best[t].p[k];
            const s32 qx = (s32)floorf(p[0] * 0.5f + 0.5f);
            const s32 qy = (s32)floorf(p[1] * 0.5f + 0.5f);
            const s32 qz = (s32)floorf(p[2] * 0.5f + 0.5f);
            u32 found = nv;
            for (u32 v = 0; v < nv; v++) {
                if (qv[v][0] == qx && qv[v][1] == qy && qv[v][2] == qz) { found = v; break; }
            }
            if (found == nv) {
                cv[nv][0] = p[0]; cv[nv][1] = p[1]; cv[nv][2] = p[2];
                qv[nv][0] = qx; qv[nv][1] = qy; qv[nv][2] = qz;
                nv++;
            }
            tri_i[k] = (u16)found;
        }
        if (tri_i[0] == tri_i[1] || tri_i[1] == tri_i[2] || tri_i[2] == tri_i[0]) continue;
        ct[nt * 3u + 0u] = tri_i[0];
        ct[nt * 3u + 1u] = tri_i[1];
        ct[nt * 3u + 2u] = tri_i[2];
        nt++;
    }
    if (!nv || !nt) return NULL;

    /* Area-weighted outward vertex normals, interior centroid sums, and open-border edge detection. */
    f32 vnorm[RES_MOCC_MAX_TRIS * 3u][3];
    f32 csum[RES_MOCC_MAX_TRIS * 3u][3];
    f32 cw[RES_MOCC_MAX_TRIS * 3u];
    u8 is_border[RES_MOCC_MAX_TRIS * 3u];
    memset(vnorm, 0, nv * sizeof vnorm[0]);
    memset(csum, 0, nv * sizeof csum[0]);
    memset(cw, 0, nv * sizeof cw[0]);
    memset(is_border, 0, nv);

    u32 edges[RES_MOCC_MAX_TRIS * 3u];
    u8 edge_cnt[RES_MOCC_MAX_TRIS * 3u];
    u32 nedges = 0;

    for (u32 t = 0; t < nt; t++) {
        const u16 i0 = ct[t * 3u + 0u], i1 = ct[t * 3u + 1u], i2 = ct[t * 3u + 2u];
        const f32 *p0 = cv[i0], *p1 = cv[i1], *p2 = cv[i2];
        const f32 e0x = p1[0] - p0[0], e0y = p1[1] - p0[1], e0z = p1[2] - p0[2];
        const f32 e1x = p2[0] - p0[0], e1y = p2[1] - p0[1], e1z = p2[2] - p0[2];
        const f32 nx = e0y * e1z - e0z * e1y, ny = e0z * e1x - e0x * e1z, nz = e0x * e1y - e0y * e1x;
        const f32 l = sqrtf(nx * nx + ny * ny + nz * nz);
        old_n[t][0] = l > 1e-4f ? nx / l : 0.0f;
        old_n[t][1] = l > 1e-4f ? ny / l : 0.0f;
        old_n[t][2] = l > 1e-4f ? nz / l : 0.0f;
        if (l < 1e-4f) continue;
        const f32 a = 0.5f * l;
        const f32 cx = (p0[0] + p1[0] + p2[0]) * (1.0f / 3.0f);
        const f32 cy = (p0[1] + p1[1] + p2[1]) * (1.0f / 3.0f);
        const f32 cz = (p0[2] + p1[2] + p2[2]) * (1.0f / 3.0f);
        const u16 idx3[3] = {i0, i1, i2};
        for (u32 k = 0; k < 3u; k++) {
            const u16 vi = idx3[k];
            vnorm[vi][0] += nx; vnorm[vi][1] += ny; vnorm[vi][2] += nz;
            csum[vi][0] += cx * a; csum[vi][1] += cy * a; csum[vi][2] += cz * a;
            cw[vi] += a;
            const u16 vj = idx3[(k + 1u) % 3u];
            const u32 ek = vi < vj ? (((u32)vi << 16) | vj) : (((u32)vj << 16) | vi);
            u32 ei = 0;
            for (; ei < nedges; ei++)
                if (edges[ei] == ek) { edge_cnt[ei]++; break; }
            if (ei == nedges) {
                edges[nedges] = ek;
                edge_cnt[nedges] = 1u;
                nedges++;
            }
        }
    }
    for (u32 ei = 0; ei < nedges; ei++) {
        if (edge_cnt[ei] == 1u) {
            is_border[edges[ei] >> 16] = 1u;
            is_border[edges[ei] & 0xFFFFu] = 1u;
        }
    }

    const f32 inward = 8.0f + lod_err * 1.25f;
    for (u32 v = 0; v < nv; v++) {
        const f32 nl = sqrtf(vnorm[v][0] * vnorm[v][0] + vnorm[v][1] * vnorm[v][1] + vnorm[v][2] * vnorm[v][2]);
        f32 nx = 0.0f, ny = 0.0f, nz = 0.0f;
        if (nl > 1e-4f) {
            nx = vnorm[v][0] / nl; ny = vnorm[v][1] / nl; nz = vnorm[v][2] / nl;
            cv[v][0] -= nx * inward;
            cv[v][1] -= ny * inward;
            cv[v][2] -= nz * inward;
        }
        if (is_border[v] && cw[v] > 1e-4f) {
            f32 dx = csum[v][0] / cw[v] - cv[v][0];
            f32 dy = csum[v][1] / cw[v] - cv[v][1];
            f32 dz = csum[v][2] / cw[v] - cv[v][2];
            const f32 dn = dx * nx + dy * ny + dz * nz;
            dx -= nx * dn; dy -= ny * dn; dz -= nz * dn;
            const f32 dl = sqrtf(dx * dx + dy * dy + dz * dz);
            if (dl > 1e-3f) {
                f32 pull = 6.0f;
                if (pull > dl * 0.35f) pull = dl * 0.35f;
                cv[v][0] += dx * (pull / dl);
                cv[v][1] += dy * (pull / dl);
                cv[v][2] += dz * (pull / dl);
            }
        }
    }

    /* Post-push validation: drop any triangle that flipped winding or shrank degenerate. */
    u32 out_nt = 0;
    f32 out_area = 0.0f;
    for (u32 t = 0; t < nt; t++) {
        const u16 i0 = ct[t * 3u + 0u], i1 = ct[t * 3u + 1u], i2 = ct[t * 3u + 2u];
        const f32 *p0 = cv[i0], *p1 = cv[i1], *p2 = cv[i2];
        const f32 e0x = p1[0] - p0[0], e0y = p1[1] - p0[1], e0z = p1[2] - p0[2];
        const f32 e1x = p2[0] - p0[0], e1y = p2[1] - p0[1], e1z = p2[2] - p0[2];
        const f32 nx = e0y * e1z - e0z * e1y, ny = e0z * e1x - e0x * e1z, nz = e0x * e1y - e0y * e1x;
        const f32 l = sqrtf(nx * nx + ny * ny + nz * nz);
        if (l < 240.0f) continue; /* area < 120 u^2 */
        if (nx * old_n[t][0] + ny * old_n[t][1] + nz * old_n[t][2] <= 0.1f * l) continue;
        ct[out_nt * 3u + 0u] = i0;
        ct[out_nt * 3u + 1u] = i1;
        ct[out_nt * 3u + 2u] = i2;
        out_nt++;
        out_area += 0.5f * l;
    }
    if (!out_nt || out_area < 25000.0f) return NULL;

    const size_t osize = sizeof(ResMeshOcc) + (size_t)nv * 3u * sizeof(f32) + (size_t)out_nt * 3u * sizeof(u16);
    ResMeshOcc *res = (ResMeshOcc *)oskshim_alloc(osize);
    if (!res) return NULL;
    res->vert_count = (u16)nv;
    res->tri_count = (u16)out_nt;
    res->area_score = out_area;
    f32 *dv = (f32 *)(void *)(res + 1);
    u16 *dt = (u16 *)(void *)(dv + nv * 3u);
    memcpy(dv, cv, (size_t)nv * 3u * sizeof(f32));
    memcpy(dt, ct, (size_t)out_nt * 3u * sizeof(u16));
    return res;
}

/* Mesh payload resident: validate, cache draw info, acquire textures. Returns 0 on bad payload. */
static int on_mesh_payload(u32 idx) {
    ResSlot *s = &R.slots[idx];
    const u8 *p = (const u8 *)s->dst;
    u32 size = s->pend_bytes;
    if (size < sizeof(OskMeshHeader)) return 0;
    OskMeshHeader hdr;
    memcpy(&hdr, p, sizeof hdr); /* single burst read from uncached CDRAM */
    const OskMeshHeader *h = &hdr;
    if (h->magic != OSK_MESH_MAGIC || h->version != OSK_MESH_VERSION || !h->submesh_count ||
        h->material_count > MESH_MAX_MATERIALS ||
        (u64)h->submesh_offset + (u64)h->submesh_count * sizeof(OskSubmesh) > size ||
        (u64)h->material_offset + (u64)h->material_count * sizeof(OskMaterial) > size ||
        (u64)h->vertex_offset + (u64)h->vertex_count * h->vertex_stride > size ||
        (u64)h->index_offset + (u64)h->index_count * 2u > size || ((h->vertex_offset | h->index_offset) & 3u))
        return 0;
    u32 nsub = h->submesh_count, nmat = h->material_count, nbb = 0;
    const OskMeshBillboard *bb = osk_mesh_billboards((const OskMeshHeader *)p, size, &nbb);
    if (nbb > 255) nbb = 255; /* OskResSubmeshInfo.billboard is a byte */
    size_t bytes = sizeof(ResMeta) + nsub * sizeof(OskResSubmeshInfo) + nmat * RES_MAT_DEPS * sizeof(u32) +
                   nbb * sizeof(OskMeshBillboard);
    ResMeta *m = (ResMeta *)oskshim_heap_alloc(R.meta_heap, bytes);
    if (!m) {
        OSK_LOGE("res: meta heap exhausted (%u used)", (u32)oskshim_heap_used(R.meta_heap));
        return 0;
    }
    memset(m, 0, bytes);
    m->submesh_count = (u16)nsub;
    if (s->io_patched) {
        lod_snow_apply_stats(s->io_ls_patched, s->io_ls_verts, s->io_ls_stale);
        at_solid_apply_stats(s->io_at_mats, s->io_at_stale);
        s->io_patched = 0;
    } else {
        if (R.ls_count) lod_snow_patch(s->key, (u8 *)s->dst, size);
        if (R.at_count) at_solid_patch(s->key, (OskMaterial *)(void *)((u8 *)s->dst + h->material_offset), nmat);
    }
    OskMaterial mats_stack[64];
    OskMaterial *mats_heap = NULL;
    const OskMaterial *mats = NULL;
    if (nmat) {
        OskMaterial *mdst = nmat <= 64u ? mats_stack : (mats_heap = (OskMaterial *)malloc((size_t)nmat * sizeof(OskMaterial)));
        if (mdst) {
            memcpy(mdst, p + h->material_offset, (size_t)nmat * sizeof(OskMaterial));
            mats = mdst;
        } else {
            mats = (const OskMaterial *)(p + h->material_offset);
        }
    }
    OskSubmesh subs_stack[64];
    OskSubmesh *subs_heap = NULL;
    const OskSubmesh *subs = NULL;
    {
        OskSubmesh *sdst = nsub <= 64u ? subs_stack : (subs_heap = (OskSubmesh *)malloc((size_t)nsub * sizeof(OskSubmesh)));
        if (sdst) {
            memcpy(sdst, p + h->submesh_offset, (size_t)nsub * sizeof(OskSubmesh));
            subs = sdst;
        } else {
            subs = (const OskSubmesh *)(p + h->submesh_offset);
        }
    }
    for (u32 i = 0; i < nsub; i++) /* a damaged one would have the GPU read past the buffers */
        if ((u64)subs[i].vertex_first + subs[i].vertex_count > h->vertex_count || (u64)subs[i].index_first + subs[i].index_count > h->index_count) {
            free(mats_heap), free(subs_heap);
            oskshim_heap_free(R.meta_heap, m);
            return 0;
        }
    int btr_l4 = 0;
#ifdef __vita__
    if (h->vertex_format == OSK_VF_STATIC && nmat > 0 && nsub > 0 &&
        mats[0].shader_class == OSK_SHADER_LOD && (mats[0].flags & OSK_MAT_MODEL_SPACE_NORMALS) &&
        !(h->flags & OSK_MESH_F_LODCELLS) && h->reserved[1] == 0) {
        f32 sx = h->bounds_max[0] - h->bounds_min[0], sy = h->bounds_max[1] - h->bounds_min[1];
        if (sx >= 14000.0f && sx <= 17000.0f && sy >= 14000.0f && sy <= 17000.0f &&
            h->bounds_min[0] >= -512.0f && h->bounds_min[1] >= -512.0f)
            btr_l4 = 1;
    }
#endif
    m->lod_cells = (osk_mesh_cell_table((const OskMeshHeader *)p, size) != NULL) || btr_l4;
    m->material_count = (u16)nmat;
    m->dep_count = (u16)(nmat * RES_MAT_DEPS);
    memcpy(m->sphere, h->sphere, sizeof m->sphere);
    memcpy(m->bounds, h->bounds_min, sizeof(f32) * 3);
    memcpy(m->bounds + 3, h->bounds_max, sizeof(f32) * 3);
    m->subs = (OskResSubmeshInfo *)(m + 1);
    m->deps = (u32 *)(m->subs + nsub);
    if (nbb) { /* after the deps: u32 aligned, the records hold only u16/u8/f32 */
        m->bb = (OskMeshBillboard *)(void *)(m->deps + nmat * RES_MAT_DEPS);
        memcpy(m->bb, bb, nbb * sizeof *bb);
        m->bb_count = nbb;
    }
    s->meta = m;
    for (u32 i = 0; i < nmat; i++) {
        /* slot 3: palette texture (env_mask_key) for greyscale-to-palette effects (contract v1.3, E3), else env */
        const u64 slot3 = (mats[i].flags & (OSK_MAT_PALETTE_COLOR | OSK_MAT_PALETTE_ALPHA)) ? mats[i].env_mask_key
                                                                                            : mats[i].env_key;
        /* slot 4 (T-CHARS2, mesh v1.8): derived skin subsurface + specular texture / eye env mask (env_mask_key) */
        const u64 slot4 = res_material_extra_key(&mats[i]);
        const u64 keys[RES_MAT_DEPS] = {mats[i].diffuse_key, mats[i].normal_key, mats[i].glow_key, slot3, slot4};
        for (u32 k = 0; k < RES_MAT_DEPS; k++)
            m->deps[i * RES_MAT_DEPS + k] = keys[k] ? osk_res_texture_acquire(keys[k], s->priority) : 0;
        const u32 pal = m->deps[i * RES_MAT_DEPS + 3];
        if (pal && (mats[i].flags & (OSK_MAT_PALETTE_COLOR | OSK_MAT_PALETTE_ALPHA))) {
            u32 pi = pal & IDX_MASK;
            R.slots[pi].whole = 1;
            dg_remove(pi);
        }
    }
    const u32 scb = s_scabbards ? s_scabbards(s->key) : 0;
    u32 nblood = 0;
    for (u32 i = 0; i < nsub; i++) nblood += (subs[i].flags & OSK_SUBMESH_WEAPON_BLOOD) != 0;
    for (u32 i = 0, at = 0, bt = nsub - nblood; i < nsub; i++) {
        /* issue #4: weapon blood is listed after the rest, out of what osk_res_mesh_draw_info gives */
        OskResSubmeshInfo *o = &m->subs[(subs[i].flags & OSK_SUBMESH_WEAPON_BLOOD) ? bt++ : at++];
        u32 mi = subs[i].material < nmat ? subs[i].material : 0;
        const OskMaterial *mt = nmat ? &mats[mi] : NULL;
        u32 tex = nmat ? (m->deps[mi * RES_MAT_DEPS] & IDX_MASK) : IDX_MASK;
        o->submesh = (u16)i;
        o->pass = mt ? pass_for(mt->flags) : OSK_PASS_OPAQUE;
        o->shader = mt ? mt->shader_class : OSK_SHADER_LIT;
        o->soft = mt && (mt->flags & OSK_MAT_SOFT_EFFECT) && (mt->flags & OSK_MAT_EFFECT) ? subs[i].sphere[3] : 0.f;
        o->no_sun = (subs[i].flags & OSK_SUBMESH_NO_SUN) != 0;
        o->arrow = (u8)OSK_SUBMESH_ARROW(subs[i].flags);
        o->scabbard = i < 32u && (scb >> i & 1u);
        o->billboard = 0;
        o->idle = osk_idle_class(s->key, &subs[i]);
        for (u32 b = 0; b < nbb; b++)
            if (m->bb[b].submesh == i) o->billboard = (u8)(b + 1);
        o->material_sort = ((tex & 0xFFFFFu) << 10) | (idx & 0x3FFu);
    }
    free(mats_heap);
    free(subs_heap);
    m->submesh_count = (u16)(nsub - nblood);
    m->blood_count = (u16)nblood;
    if (s->io_occ_done) {
        m->mesh_occ = s->io_occ;
        s->io_occ = NULL;
        s->io_occ_done = 0;
    }
    return 1;
}

static void terrain_occ_build(const OskTerrainHeader *h, const u8 *pl, u32 sz, f32 out[27]) {
    /* Exact conservative 5x5 coarse lower-bound heightfield (mirrors tools/oskc/occ_terrain.cpp, safety = 8.0 u,
     * conservative for BOTH quad diagonal splits). Burst-copies each 4624 B quad once from uncached CDRAM to stack. */
    f32 H[33][33];
    u8 set[33][33];
    memset(set, 0, sizeof set);
    u8 qbuf[17u * 17u * 16u];
    const f32 z_scale = h->pos_scale[2], z_bias = h->pos_bias[2];
    for (u32 q = 0; q < 4u; q++) {
        const u32 ox = (q & 1u) * 16u, oy = (q >> 1u) * 16u;
        memcpy(qbuf, pl + h->quad[q].vertex_offset, sizeof qbuf);
        const s16 *vb = (const s16 *)(const void *)qbuf;
        for (u32 vy = 0; vy < 17u; vy++) {
            for (u32 vx = 0; vx < 17u; vx++) {
                const f32 z = (f32)vb[(vy * 17u + vx) * 8u + 2u] * z_scale + z_bias;
                const u32 x = ox + vx, y = oy + vy;
                if (!set[y][x] || z < H[y][x]) {
                    H[y][x] = z;
                    set[y][x] = 1;
                }
            }
        }
    }
    f32 C[5][5];
    for (u32 iy = 0; iy < 5u; iy++)
        for (u32 ix = 0; ix < 5u; ix++)
            C[iy][ix] = H[iy * 8u][ix * 8u] - 8.0f;
    for (int iter = 0; iter < 64; iter++) {
        int changed = 0;
        for (int qy = 0; qy < 4; qy++) {
            for (int qx = 0; qx < 4; qx++) {
                for (int odd = 0; odd < 2; odd++) {
                    for (int dy = 0; dy <= 8; dy++) {
                        const f32 v = (f32)dy * 0.125f;
                        for (int dx = 0; dx <= 8; dx++) {
                            const f32 u = (f32)dx * 0.125f;
                            const f32 fine_z = H[qy * 8 + dy][qx * 8 + dx] - 8.0f;
                            const f32 h00 = C[qy][qx], h10 = C[qy][qx + 1], h01 = C[qy + 1][qx], h11 = C[qy + 1][qx + 1];
                            f32 interp;
                            if (!odd) {
                                interp = (u >= v) ? (h00 + (h10 - h00) * u + (h11 - h10) * v)
                                                  : (h00 + (h11 - h01) * u + (h01 - h00) * v);
                            } else {
                                interp = (u + v <= 1.0f) ? (h00 + (h10 - h00) * u + (h01 - h00) * v)
                                                         : (h11 + (h01 - h11) * (1.0f - u) + (h10 - h11) * (1.0f - v));
                            }
                            if (interp <= fine_z) continue;
                            const f32 excess = interp - fine_z + 0.25f;
                            if (!odd) {
                                C[qy][qx] -= excess;
                                C[qy + 1][qx + 1] -= excess;
                                if (u >= v) C[qy][qx + 1] -= excess;
                                else C[qy + 1][qx] -= excess;
                            } else {
                                C[qy][qx + 1] -= excess;
                                C[qy + 1][qx] -= excess;
                                if (u + v <= 1.0f) C[qy][qx] -= excess;
                                else C[qy + 1][qx + 1] -= excess;
                            }
                            changed = 1;
                        }
                    }
                }
            }
        }
        if (!changed) break;
    }
    (void)sz;
    f32 zmin = 1e30f, zmax = -1e30f;
    for (u32 iy = 0; iy < 5u; iy++) {
        for (u32 ix = 0; ix < 5u; ix++) {
            const f32 z = C[iy][ix];
            out[iy * 5u + ix] = z;
            if (z < zmin) zmin = z;
            if (z > zmax) zmax = z;
        }
    }
    out[25] = zmin;
    out[26] = zmax;
}

static int on_terrain_payload(u32 idx) {
    ResSlot *s = &R.slots[idx];
    /* Burst-copy the small header from uncached CDRAM once so we never do repeated uncached reads. */
    if (s->pend_bytes < sizeof(OskTerrainHeader)) return 0;
    OskTerrainHeader hdr;
    memcpy(&hdr, s->dst, sizeof hdr);
    const OskTerrainHeader *h = &hdr;
    if (h->magic != OSK_TERRAIN_MAGIC || h->version != OSK_WORLD_VERSION || !osk_terrain_sound(h, s->pend_bytes)) return 0;
    int can_occ = (h->vertex_format == OSK_VF_TERRAIN);
    for (u32 q = 0; can_occ && q < 4u; q++)
        if ((u64)h->quad[q].vertex_offset + 17u * 17u * 16u > s->pend_bytes) can_occ = 0;
    size_t bytes = sizeof(ResMeta) + TERRAIN_DEPS * sizeof(u32) + (can_occ ? 27u * sizeof(f32) : 0u);
    ResMeta *m = (ResMeta *)oskshim_heap_alloc(R.meta_heap, bytes);
    if (!m) return 0;
    memset(m, 0, bytes);
    m->dep_count = TERRAIN_DEPS;
    m->deps = (u32 *)(m + 1);
    if (can_occ) {
        m->terr_occ = (f32 *)(m->deps + TERRAIN_DEPS);
        if (s->io_occ_done) {
            if (s->io_occ) {
                memcpy(m->terr_occ, s->io_occ, 27u * sizeof(f32));
                oskshim_free(s->io_occ);
                s->io_occ = NULL;
            } else {
                m->terr_occ = NULL;
            }
            s->io_occ_done = 0;
        } else {
            terrain_occ_build(h, (const u8 *)s->dst, s->pend_bytes, m->terr_occ);
        }
    } else if (s->io_occ_done) {
        if (s->io_occ) { oskshim_free(s->io_occ); s->io_occ = NULL; }
        s->io_occ_done = 0;
    }
    s->meta = m;
    for (u32 q = 0; q < 4; q++)
        for (u32 l = 0; l < 5; l++) {
            u64 k = h->quad[q].layer_keys[l];
            m->deps[q * 5 + l] = k ? osk_res_texture_acquire(k, s->priority) : 0;
        }
    return 1;
}

static int deps_all_ready(const ResMeta *m) {
    for (u32 i = 0; i < m->dep_count; i++)
        if (m->deps[i] && !dep_ready(m->deps[i])) return 0;
    return 1;
}

/* OSK_RES_DRAW_WAIT_TEX / LOW_MIP / FULL for a payload-resident mesh/terrain. */
static u8 deps_state(const ResMeta *m) {
    u8 st = OSK_RES_DRAW_FULL;
    if (!m) return st;
    for (u32 i = 0; i < m->dep_count; i++) {
        if (!m->deps[i]) continue;
        const ResSlot *d = slot_of(m->deps[i], NULL);
        if (!d || d->state == OSK_RES_FAILED) continue; /* renderer default: a data problem, not streaming */
        if (d->state != OSK_RES_RESIDENT) return OSK_RES_DRAW_WAIT_TEX;
        if (d->flags & F_TAIL) st = OSK_RES_DRAW_LOW_MIP;
    }
    return st;
}

static void update_ready(u32 idx) {
    ResSlot *s = &R.slots[idx];
    s->ready = deps_state(s->meta);
    if (R.tl && s->ready >= OSK_RES_DRAW_LOW_MIP && !R.tl[idx].ready) R.tl[idx].ready = tl_now();
    if (s->ready == OSK_RES_DRAW_WAIT_TEX) list_add(R.unready, &R.unready_count, &s->unready_pos, idx);
    else unready_remove(idx);
}

/* ---------------- T-ACTORLOD: reduced-detail levels of skinned meshes (osk/actorlod.h) ---------------- */
void osk_res_set_actor_lod_pak(const OskPak *pak) { R.al_pak = pak; }

/* The sidecar entry of a mesh, or NULL. */
static const OskPakEntry *actor_lod_entry(u64 mesh_key) {
    const OskPakEntry *e = R.al_pak ? osk_pak_find(R.al_pak, osk_actorlod_key(mesh_key)) : NULL;
    return e && e->type == OSK_ASSET_ACTORLOD && !(e->flags & OSK_PAK_F_LZ4) && e->size > sizeof(OskActorLodHeader) ? e : NULL;
}

static void actor_lod_reject(const ResSlot *s, const char *why) {
    if (!R.stats.actor_lod_rejected++)
        OSK_LOGW("res: actorlod.osk: mesh %016llx: %s; such meshes stay at full detail (rebuild the file with osk-actorlod)",
                 (unsigned long long)s->key, why);
}

static void on_read_done(void *user, OskStreamId id, OskResult result, void *dst, u32 size);

/* The mesh read finished (stage 1): starts the read of its levels into the tail of the same allocation. 0 = carry on
 * without them. */
static int actor_lod_read(u32 idx, u32 mesh_size) {
    ResSlot *s = &R.slots[idx];
    const OskPakEntry *e = actor_lod_entry(s->key);
    u32 off;
    if (!e || osk_actorlod_alloc_size(mesh_size, e->size, &off) != s->pend_bytes) return 0; /* paks changed meanwhile */
    OskStreamId id = osk_stream_request_entry(R.al_pak, e, 0, (u8 *)s->dst + off, e->size, stream_prio(s), on_read_done,
                                              (void *)(uintptr_t)make_handle(idx));
    if (!id) return 0;
    s->stream = id;
    s->lod_stage = 2;
    R.in_flight++;
    return 1;
}

/* Stage 2 done: checks the levels against the mesh and turns them on. */
static void actor_lod_attach(u32 idx, u32 lod_size) {
    ResSlot *s = &R.slots[idx];
    const OskPakEntry *e = osk_assets_find(s->key, NULL);
    u32 off;
    const char *why = !e || osk_actorlod_alloc_size(e->size, lod_size, &off) != s->pend_bytes
                          ? "stale (the mesh changed)"
                          : osk_actorlod_attach(s->dst, e->size, off, lod_size, s->key);
    if (why) {
        actor_lod_reject(s, why);
        return;
    }
    if (!R.stats.actor_lod_meshes++) OSK_LOGI("res: T-ACTORLOD: first skinned mesh with reduced-detail levels loaded (%016llx)", (unsigned long long)s->key);
    R.stats.actor_lod_bytes += s->pend_bytes - e->size;
}

/* IO-thread hooks (run on writable cached S.bounce BEFORE copying to uncached CDRAM -> 0.00 ms main-thread CDRAM read!).
 * Only touch the dedicated R.mocc_scratch and the in-flight slot's io_* fields (never freed while in flight). */
static void res_io_hook_mesh(void *user, void *cached_data, u32 size) {
    ResSlot *s = (ResSlot *)user;
    u8 *pl = (u8 *)cached_data;
    osk_cart_wheels_split(s->key, pl, size);
    if (size >= sizeof(OskMeshHeader)) {
        const OskMeshHeader *h = (const OskMeshHeader *)pl;
        if (h->magic == OSK_MESH_MAGIC && h->version == OSK_MESH_VERSION && h->submesh_count &&
            h->material_count <= MESH_MAX_MATERIALS &&
            (u64)h->submesh_offset + (u64)h->submesh_count * sizeof(OskSubmesh) <= size &&
            (u64)h->material_offset + (u64)h->material_count * sizeof(OskMaterial) <= size) {
            /* 0. Patch lodsnow + atsolid in cached RAM BEFORE burst-copying to uncached CDRAM (eliminates 1.0..1.76 ms
             * per-.bto byte-wise uncached CDRAM writes on Core 0). */
            u32 ls_verts = 0, at_mats = 0;
            int ls_patched = 0, ls_stale = 0, at_stale = 0;
            if (R.ls_count) lod_snow_patch_buf(s->key, pl, size, &ls_verts, &ls_patched, &ls_stale);
            if (R.at_count) at_solid_patch_buf(s->key, (OskMaterial *)(void *)(pl + h->material_offset),
                                               h->material_count, &at_mats, &at_stale);
            s->io_ls_verts = ls_verts;
            s->io_at_mats = (u16)at_mats;
            s->io_ls_patched = (u8)ls_patched;
            s->io_ls_stale = (u8)ls_stale;
            s->io_at_stale = (u8)at_stale;
            s->io_patched = 1;
        }
    }
    s->io_occ = mesh_occ_build(pl, size);
    if (size >= sizeof(OskMeshHeader)) {
        const OskMeshHeader *h = (const OskMeshHeader *)pl;
        if (h->magic == OSK_MESH_MAGIC && h->version == OSK_MESH_VERSION && h->submesh_count &&
            h->material_count <= MESH_MAX_MATERIALS &&
            (u64)h->submesh_offset + (u64)h->submesh_count * sizeof(OskSubmesh) <= size &&
            (u64)h->material_offset + (u64)h->material_count * sizeof(OskMaterial) <= size &&
            (u64)h->vertex_offset + (u64)h->vertex_count * h->vertex_stride <= size &&
            (u64)h->index_offset + (u64)h->index_count * 2u <= size) {
            const OskSubmesh *sm = (const OskSubmesh *)(pl + h->submesh_offset);
            /* 1. Pre-scan bone_wt[2..3] for <=4-bone skinned submeshes in cached RAM (avoids 2-3 ms CDRAM scan on Core 0). */
            if (h->vertex_format == OSK_VF_SKINNED && h->vertex_stride == 32u && (h->flags & OSK_MESH_F_SKINNED) &&
                h->reserved[0] && !(h->reserved[0] & 3u) && (u64)h->reserved[0] + sizeof(OskSkinHeader) <= size) {
                const OskSkinHeader *sk = (const OskSkinHeader *)(pl + h->reserved[0]);
                if (sk->magic == OSK_SKIN_MAGIC && sk->version == OSK_SKIN_VERSION &&
                    sk->submesh_count == h->submesh_count && !(sk->palette_offset & 3u) &&
                    (u64)sk->palette_offset + (u64)sk->submesh_count * sizeof(OskSkinSubmesh) <= size) {
                    const OskSkinSubmesh *ssub = (const OskSkinSubmesh *)(pl + sk->palette_offset);
                    int need_scan = 0;
                    for (u32 i = 0; i < h->submesh_count; i++) {
                        if (ssub[i].palette_count >= 2u && ssub[i].palette_count <= 4u) { need_scan = 1; break; }
                    }
                    if (need_scan) {
                        u8 *mw = (u8 *)oskshim_alloc(h->submesh_count);
                        if (mw) {
                            for (u32 i = 0; i < h->submesh_count; i++) {
                                u32 bc = ssub[i].palette_count;
                                if (bc < 2u || bc > 4u || (u64)sm[i].vertex_first + sm[i].vertex_count > h->vertex_count) {
                                    mw[i] = 0;
                                    continue;
                                }
                                u8 w = 2u;
                                const u8 *svb = pl + h->vertex_offset + (size_t)sm[i].vertex_first * 32u;
                                for (u32 vi = 0; vi < sm[i].vertex_count; vi++) {
                                    const u8 *wt = svb + (size_t)vi * 32u + 28u;
                                    if (wt[2] | wt[3]) { w = 4u; break; }
                                }
                                mw[i] = w;
                            }
                            s->io_skin_mw = mw;
                            s->io_skin_mw_count = h->submesh_count;
                        }
                    }
                }
            }
#ifdef __vita__
            const OskMaterial *mats = (const OskMaterial *)(pl + h->material_offset);
            /* 1b. Pre-copy bind-pose vertex buffer for CPU skinning from cached IO buffer (eliminates 0.9..1.4 ms
             * uncached CDRAM read on Core 0 inside api_mesh_create). Claimed by api_mesh_create or freed if unused. */
            if (h->vertex_format == OSK_VF_SKINNED && h->vertex_count && h->vertex_stride == 32u) {
                int want_cskin = (h->material_count == 0);
                for (u32 mi = 0; mi < h->material_count && !want_cskin; mi++) {
                    const OskMaterial *mt = &mats[mi];
                    if ((mt->flags & (OSK_MAT_EFFECT | OSK_MAT_MODEL_SPACE_NORMALS | OSK_MAT_SKY | OSK_MAT_REFRACTION)) ||
                        mt->shader_class == OSK_SHADER_FACEGEN || mt->shader_class == OSK_SHADER_SKIN ||
                        mt->shader_class == OSK_SHADER_EYE || mt->shader_class == OSK_SHADER_EFFECT)
                        continue;
                    want_cskin = 1;
                }
                if (want_cskin) {
                    const u32 vb_bytes = h->vertex_count * h->vertex_stride;
                    void *cvb = malloc(vb_bytes);
                    if (cvb) {
                        memcpy(cvb, pl + h->vertex_offset, vb_bytes);
                        s->io_skin_vb = cvb;
                        s->io_skin_vb_bytes = vb_bytes;
                    }
                }
            }
            /* 2. Bucket L4 .btr terrain LOD triangles into 4x4 cell index runs IN PLACE in cached S.bounce BEFORE
             * copying to CDRAM -> eliminates 2.6..3.4 ms uncached CDRAM read+bucket+write on Core 0! */
            if (!osk_mesh_cell_table(h, size) && h->reserved[1] == 0 && h->vertex_format == OSK_VF_STATIC &&
                h->vertex_stride >= 8u && h->material_count > 0 && mats[0].shader_class == OSK_SHADER_LOD &&
                (mats[0].flags & OSK_MAT_MODEL_SPACE_NORMALS)) {
                const f32 sx = h->bounds_max[0] - h->bounds_min[0], sy = h->bounds_max[1] - h->bounds_min[1];
                if (sx >= 14000.0f && sx <= 17000.0f && sy >= 14000.0f && sy <= 17000.0f &&
                    h->bounds_min[0] >= -512.0f && h->bounds_min[1] >= -512.0f) {
                    const OskMeshLodTable *lt = osk_meshlod_table(h, size);
                    const OskMeshLodRange *lr = lt ? osk_meshlod_ranges(lt) : NULL;
                    u32 lod_lv = lt ? (u32)lt->level_count : 0u;
                    if (lt && lr) {
                        for (u32 l = 0; l < lod_lv * (u32)lt->submesh_count; l++) {
                            if ((u64)h->index_offset + ((u64)lr[l].index_first + lr[l].index_count) * 2u > size) {
                                lod_lv = 0;
                                lr = NULL;
                                break;
                            }
                        }
                    }
                    const u32 cell_levels = 1u + lod_lv;
                    const u32 total_cr = cell_levels * h->submesh_count;
                    OskMeshCellRange *cpu = (OskMeshCellRange *)oskshim_alloc((size_t)total_cr * sizeof(OskMeshCellRange));
                    if (cpu) {
                        u16 *ib_base = (u16 *)(pl + h->index_offset);
                        const f32 sx3 = h->pos_scale[0] * (1.0f / (3.0f * 4096.0f)), bx = h->pos_bias[0] * (1.0f / 4096.0f);
                        const f32 sy3 = h->pos_scale[1] * (1.0f / (3.0f * 4096.0f)), by = h->pos_bias[1] * (1.0f / 4096.0f);
                        int ok = 1;
                        for (u32 si = 0; si < h->submesh_count && ok; si++) {
                            if ((u64)sm[si].vertex_first + sm[si].vertex_count > h->vertex_count ||
                                (u64)sm[si].index_first + sm[si].index_count > h->index_count) {
                                ok = 0;
                                break;
                            }
                            u32 max_ic = 0;
                            for (u32 lv = 0; lv < cell_levels; lv++) {
                                const u32 count = lv == 0 ? sm[si].index_count
                                                          : lr[(lv - 1u) * h->submesh_count + si].index_count;
                                if (count >= 3u && (count % 3u) == 0u && count > max_ic) max_ic = count;
                            }
                            if (!max_ic) {
                                for (u32 lv = 0; lv < cell_levels; lv++) {
                                    const u32 first = lv == 0 ? sm[si].index_first
                                                              : lr[(lv - 1u) * h->submesh_count + si].index_first;
                                    const u32 count = lv == 0 ? sm[si].index_count
                                                              : lr[(lv - 1u) * h->submesh_count + si].index_count;
                                    OskMeshCellRange *cr = &cpu[lv * h->submesh_count + si];
                                    cr->offsets[0] = first;
                                    for (u32 c = 1; c <= OSK_MESH_LOD_CELLS; c++) cr->offsets[c] = first + count;
                                }
                                continue;
                            }
                            const u8 *vb_cpu = pl + h->vertex_offset + (size_t)sm[si].vertex_first * h->vertex_stride;
                            const u32 vcnt = sm[si].vertex_count, vstr = h->vertex_stride;
                            u8 *scratch = (u8 *)oskshim_alloc((size_t)max_ic * sizeof(u16) + (max_ic / 3u));
                            if (!scratch) { ok = 0; break; }
                            u16 *tmp = (u16 *)scratch;
                            u8 *tcell = (u8 *)(tmp + max_ic);
                            for (u32 lv = 0; lv < cell_levels; lv++) {
                                const u32 first = lv == 0 ? sm[si].index_first
                                                          : lr[(lv - 1u) * h->submesh_count + si].index_first;
                                const u32 count = lv == 0 ? sm[si].index_count
                                                          : lr[(lv - 1u) * h->submesh_count + si].index_count;
                                OskMeshCellRange *cr = &cpu[lv * h->submesh_count + si];
                                if (count < 3u || (count % 3u) != 0u) {
                                    cr->offsets[0] = first;
                                    for (u32 c = 1; c <= OSK_MESH_LOD_CELLS; c++) cr->offsets[c] = first + count;
                                    continue;
                                }
                                const u32 ntri = count / 3u;
                                u16 *src_cpu = ib_base + first;
                                u32 cnt[OSK_MESH_LOD_CELLS] = {0};
                                for (u32 t = 0; t < ntri; t++) {
                                    u16 i0 = src_cpu[t * 3u], i1 = src_cpu[t * 3u + 1u], i2 = src_cpu[t * 3u + 2u];
                                    u32 c = 0;
                                    if (i0 < vcnt && i1 < vcnt && i2 < vcnt) {
                                        const s16 *p0 = (const s16 *)(vb_cpu + (size_t)i0 * vstr);
                                        const s16 *p1 = (const s16 *)(vb_cpu + (size_t)i1 * vstr);
                                        const s16 *p2 = (const s16 *)(vb_cpu + (size_t)i2 * vstr);
                                        s32 gx = (s32)floorf((f32)((s32)p0[0] + p1[0] + p2[0]) * sx3 + bx);
                                        s32 gy = (s32)floorf((f32)((s32)p0[1] + p1[1] + p2[1]) * sy3 + by);
                                        if (gx < 0) gx = 0; else if (gx > 3) gx = 3;
                                        if (gy < 0) gy = 0; else if (gy > 3) gy = 3;
                                        c = (u32)(gy * 4 + gx);
                                    }
                                    tcell[t] = (u8)c;
                                    cnt[c]++;
                                }
                                u32 pos[OSK_MESH_LOD_CELLS];
                                u32 acc = 0;
                                cr->offsets[0] = first;
                                for (u32 c = 0; c < OSK_MESH_LOD_CELLS; c++) {
                                    pos[c] = acc;
                                    acc += cnt[c] * 3u;
                                    cr->offsets[c + 1u] = first + acc;
                                }
                                for (u32 t = 0; t < ntri; t++) {
                                    u32 dst_i = pos[tcell[t]];
                                    tmp[dst_i] = src_cpu[t * 3u];
                                    tmp[dst_i + 1u] = src_cpu[t * 3u + 1u];
                                    tmp[dst_i + 2u] = src_cpu[t * 3u + 2u];
                                    pos[tcell[t]] = dst_i + 3u;
                                }
                                memcpy(src_cpu, tmp, (size_t)count * sizeof(u16));
                            }
                            oskshim_free(scratch);
                        }
                        if (ok) {
                            s->io_btr_cells = cpu;
                            s->io_btr_count = total_cr;
                        } else {
                            oskshim_free(cpu);
                        }
                    }
                }
            }
#endif
            s->io_runs = osk_mesh_runs_build(pl, size); /* (after the cells of a distant block's ground are in order) */
            s->io_fx = osk_fx_trim_build(pl, size);
            s->io_skv = osk_skin_view_build(pl, size);
        }
    }
    s->io_occ_done = 1;
}

static void res_io_hook_terrain(void *user, void *cached_data, u32 size) {
    ResSlot *s = (ResSlot *)user;
    const u8 *pl = (const u8 *)cached_data;
    s->io_occ = NULL;
    if (size >= sizeof(OskTerrainHeader)) {
        const OskTerrainHeader *h = (const OskTerrainHeader *)pl;
        int can_occ = (h->magic == OSK_TERRAIN_MAGIC && h->version == OSK_WORLD_VERSION &&
                       h->vertex_format == OSK_VF_TERRAIN);
        for (u32 q = 0; can_occ && q < 4u; q++)
            if ((u64)h->quad[q].vertex_offset + 17u * 17u * 16u > size) can_occ = 0;
        if (can_occ) {
            f32 *out = (f32 *)oskshim_alloc(27u * sizeof(f32));
            if (out) {
                terrain_occ_build(h, pl, size, out);
                s->io_occ = out;
            }
        }
    }
    s->io_occ_done = 1;
}

/* ---------------- stream completion ---------------- */
static void on_read_done(void *user, OskStreamId id, OskResult result, void *dst, u32 size) {
    OskResHandle h = (OskResHandle)(uintptr_t)user;
    u32 idx;
    ResSlot *s = slot_of(h, &idx);
    if (!s || s->stream != id) return; /* cannot happen: slots with reads in flight are never freed */
    s->stream = 0;
    R.in_flight--;
    int hdr = (s->flags & F_HDR_PENDING) != 0;
    int upgrade = (s->flags & F_UPGRADING) != 0;
    if (upgrade) R.upg_in_flight--;
    s->flags &= (u16)~(F_HDR_PENDING | F_UPGRADING);
    const u8 lod_stage = s->lod_stage;
    s->lod_stage = 0;

    if (result == OSK_STREAM_CANCELLED || s->state == OSK_RES_EVICTING) {
        slot_free_io(s);
        if (!hdr) {
            gpu_alloc_cancel(s->type, s->cookie);
            R.stats.type[s->type].in_flight_bytes -= s->pend_bytes;
        }
        s->cookie = s->dst = NULL;
        s->pend_bytes = 0;
        if (s->state == OSK_RES_RESIDENT) {
            if (s->refcount == 0) lru_push(idx); /* upgrade cancelled by release */
        } else if (s->state == OSK_RES_EVICTING || s->state == OSK_RES_QUEUED) {
            if (s->refcount) {
                s->state = OSK_RES_UNLOADED;
                pending_add(idx);
            } else {
                slot_free(idx);
            }
        }
        return;
    }
    if (lod_stage == 1 && result == OSK_OK && actor_lod_read(idx, size)) return;
    if (lod_stage == 2) {
        if (result == OSK_OK) actor_lod_attach(idx, size);
        else actor_lod_reject(s, "read error");
        result = OSK_OK; /* the mesh itself is here */
    }
    if (result != OSK_OK) {
        slot_free_io(s);
        if (!hdr) {
            gpu_alloc_cancel(s->type, s->cookie);
            R.stats.type[s->type].in_flight_bytes -= s->pend_bytes;
        }
        s->cookie = s->dst = NULL;
        s->pend_bytes = 0;
        if (upgrade) return; /* keep the tail */
        mark_failed_again(idx, "read error", 12);
        return;
    }
    if (R.tl && !upgrade) {
        u64 tq, ts, td;
        osk_stream_callback_times(&tq, &ts, &td);
        R.tl[idx].io_start = tl_of(ts);
        R.tl[idx].io_done = tl_of(td);
        R.tl[idx].cb = tl_now();
    }
    if (hdr) {
        const OskTextureHeader *th = &R.tex_headers[s->tex_hdr - 1];
        if (th->magic != OSK_TEXTURE_MAGIC || th->version != OSK_TEXTURE_VERSION || th->mip_count == 0 ||
            th->mip_count > OSK_TEXTURE_MAX_MIPS || th->data_offset < sizeof *th) { /* (the tail's buffer begins with the header) */
            mark_failed_again(idx, "bad texture header", 3);
            return;
        }
        s->flags |= F_HDR_KNOWN;
        s->state = OSK_RES_UNLOADED;
        pending_add(idx);
        return;
    }
    switch (s->type) {
    case OSK_RES_TEXTURE: {
        const OskTextureHeader *th = (const OskTextureHeader *)s->dst;
        if (s->pend_bytes < sizeof *th || th->magic != OSK_TEXTURE_MAGIC || th->data_offset < sizeof *th || th->data_offset >= s->pend_bytes) {
            gpu_alloc_cancel(s->type, s->cookie);
            R.stats.type[s->type].in_flight_bytes -= s->pend_bytes;
            s->cookie = s->dst = NULL;
            s->pend_bytes = 0;
            if (!upgrade) mark_failed_again(idx, "bad texture payload", 3);
            return;
        }
        u32 gpu = R.gpu->texture_create(R.gpu->user, s->cookie, s->pend_first_mip);
        if (upgrade) {
            OskResTypeStats *ts = &R.stats.type[OSK_RES_TEXTURE];
            ts->in_flight_bytes -= s->pend_bytes;
            if (!gpu) {
                gpu_alloc_cancel(s->type, s->cookie);
            } else {
                gpu_destroy(OSK_RES_TEXTURE, s->gpu); /* renderer defers the real free by frame fences */
                ts->resident_bytes += s->pend_bytes - s->bytes;
                s->gpu = gpu;
                s->bytes = s->pend_bytes;
                s->first_mip = s->pend_first_mip; /* progressive upgrades may stop above level 0 */
                if (!s->first_mip) {
                    s->flags &= (u16)~F_TAIL;
                    R.stats.tex_tail_resident--;
                }
                mark_dirty(idx);
                dg_sync(idx);
                R.stats.tex_upgrades++;
                if (s->refcount && needs_upgrade(s, s->priority)) pending_add(idx); /* came closer meanwhile */
            }
            s->cookie = s->dst = NULL;
            s->pend_bytes = 0;
            return;
        }
        s->first_mip = s->pend_first_mip;
        if (s->first_mip) {
            s->flags |= F_TAIL;
            R.stats.tex_tail_resident++;
        }
        finish_resident(idx, gpu);
        if (gpu) {
            mark_dirty(idx);
            dg_sync(idx);
        } else if (s->first_mip) {
            R.stats.tex_tail_resident--;
        }
        break;
    }
    case OSK_RES_MESH:
    case OSK_RES_TERRAIN: {
        int ok = s->type == OSK_RES_MESH ? on_mesh_payload(idx) : on_terrain_payload(idx);
        if (!ok) {
            slot_free_io(s);
            gpu_alloc_cancel(s->type, s->cookie);
            R.stats.type[s->type].in_flight_bytes -= s->pend_bytes;
            s->cookie = s->dst = NULL;
            s->pend_bytes = 0;
            meta_free(s);
            mark_failed_again(idx, "bad payload", 3);
            return;
        }
        if (late_binding(s->type) || deps_all_ready(s->meta)) {
            create_with_deps(idx);
        } else {
            s->state = OSK_RES_LOADING;
            s->wait_frames = 0;
            list_add(R.waiting, &R.waiting_count, &s->wait_pos, idx);
        }
        break;
    }
    default: break;
    }
    (void)dst;
    (void)size;
}


/* T-CHARGEN: a mesh built on the CPU (a morphed head). The OSKM payload is copied into a renderer mesh allocation and
 * goes through the normal path (material textures acquired, draw gate); the slot is never cached or evicted and is
 * freed on its last release. `key` must not be in use (callers use a synthetic key per build). */
static int ensure_budget(u32 type, u32 bytes, u32 *evictions_left, f32 priority);
static void *gpu_alloc(u32 type, u32 size, void **cookie);
OskResMesh osk_res_mesh_from_memory(u64 key, const void *payload, u32 size, f32 priority) {
    if (!R.initialized || !key || !payload || !size || hash_find(key) != NONE || R.free_head == NONE) return 0;
    u32 ev = 16;
    if (!ensure_budget(OSK_RES_MESH, size, &ev, priority)) {
        /* the player's own body and face come first: they may go over (the pools keep headroom). In Helgen, where the
         * streamed meshes fill the budget, the character creator showed a bald head and no body. */
        if (priority < OSK_RES_PRIORITY_MUST) {
            OSK_LOGW("res: mesh_from_memory %u bytes over budget", size);
            return 0;
        }
    }
    void *cookie = NULL;
    void *dst = gpu_alloc(OSK_RES_MESH, size, &cookie);
    if (!dst) return 0;
    memcpy(dst, payload, size);
    u32 idx = R.free_head;
    ResSlot *s = &R.slots[idx];
    R.free_head = s->lru_next;
    u16 gen = s->gen;
    memset(s, 0, sizeof *s);
    s->gen = gen;
    s->key = key;
    s->type = OSK_RES_MESH;
    s->flags = F_MEMORY;
    s->lru_prev = s->lru_next = NONE;
    s->res_pos = s->wait_pos = s->unready_pos = s->dg_pos = s->dep_edges = NONE;
    s->touch_frame = R.frame;
    s->priority = priority;
    s->refcount = 1;
    s->dst = dst;
    s->cookie = cookie;
    s->pend_bytes = size;
    hash_insert(idx);
    R.stats.slots_used++;
    if (R.tl) memset(&R.tl[idx], 0, sizeof R.tl[idx]);
    R.stats.type[OSK_RES_MESH].in_flight_bytes += size;
    if (!on_mesh_payload(idx)) {
        gpu_alloc_cancel(OSK_RES_MESH, cookie);
        R.stats.type[OSK_RES_MESH].in_flight_bytes -= size;
        meta_free(s);
        slot_free(idx);
        return 0;
    }
    if (late_binding(OSK_RES_MESH) || deps_all_ready(s->meta)) {
        create_with_deps(idx);
    } else {
        s->state = OSK_RES_LOADING;
        s->wait_frames = 0;
        list_add(R.waiting, &R.waiting_count, &s->wait_pos, idx);
    }
    return make_handle(idx); /* a failed create leaves it FAILED until released */
}

/* ---------------- budget / issue ---------------- */
static int evict_one(u32 type) {
    u32 idx = R.lru_head[type];
    if (idx == NONE) return 0;
    lru_remove(idx); /* cached slots never have a read in flight (see release / cancel callback) */
    unload_resident(idx);
    R.stats.type[type].evictions++;
    slot_free(idx);
    return 1;
}

/* Frees room for `type`. Cached (unreferenced) meshes and terrain keep their texture dependencies acquired, so once
 * every resident texture is pinned that way the texture LRU is empty and texture requests would block forever while
 * the mesh budget is not under pressure (T-E5: after the routes, 106-160 requests stayed pending at every pose with
 * tex 53099/53248 KB and 6 texture evictions in total). Evicting the oldest cached mesh/terrain releases its textures
 * into the texture LRU. Returns 1 when something was evicted. */
static int evict_for(u32 type) {
    if (evict_one(type)) return 1;
    if (type != OSK_RES_TEXTURE) return 0;
    return evict_one(OSK_RES_MESH) || evict_one(OSK_RES_TERRAIN);
}

u32 osk_res_drop_cached(void) {
    if (!R.initialized) return 0;
    defer_gpu_flush();
    u32 n = 0;
    /* meshes and terrain first: their texture dependencies go to the texture LRU when the last user is dropped */
    while (evict_one(OSK_RES_MESH)) n++;
    while (evict_one(OSK_RES_TERRAIN)) n++;
    while (evict_one(OSK_RES_TEXTURE)) n++;
    R.stats.cache_drops += n;
    return n;
}

static u32 downgrade_lowest(f32 below, u32 need);

/* Issue-order priority (T-S1): decays with the updates since the last touch, so pending requests of refs that left
 * the view (or were only acquired at cell load and never seen) lose to visible ones. */
static inline f32 decayed_priority_inv(const ResSlot *s, f32 inv_decay) {
    if (inv_decay <= 0.0f) return s->priority;
    f32 age = (f32)(R.frame - s->touch_frame);
    f32 k = 1.0f / (1.0f + age * inv_decay);
    return s->priority * (k < 0.25f ? 0.25f : k);
}

static f32 decayed_priority(const ResSlot *s) {
    if (R.cfg.stale_decay_frames <= 0.0f) return s->priority;
    f32 age = (f32)(R.frame - s->touch_frame);
    f32 k = 1.0f / (1.0f + age / R.cfg.stale_decay_frames);
    return s->priority * (k < 0.25f ? 0.25f : k);
}

/* T-P5: a read that makes something drawable (not an upgrade of a resident texture) for an object on screen: touched in
 * the last or the current update (osk_res_touch comes from visibility; an acquire alone, e.g. at cell load, does not
 * count). */
static int visible_need(const ResSlot *s) {
    return s->state != OSK_RES_RESIDENT && s->seen_frame && R.frame + 1u - s->seen_frame <= 1u;
}

/* Class weight of a request: upgrades are cosmetic (the tail is already drawn, x0.25, T-S1); a payload that makes an
 * on-screen object drawable is weighted visible_boost (T-P5), so it outranks off-screen prefetch and texture upgrades of
 * up to boost / 0.25 = 256 times its projected size. */
static f32 class_weight(const ResSlot *s) {
    if (s->state == OSK_RES_RESIDENT) return R.cfg.stale_decay_frames > 0.0f ? 0.25f : 1.0f;
    return visible_need(s) ? R.cfg.visible_boost : 1.0f;
}

static f32 eff_priority(const ResSlot *s) {
    return decayed_priority(s) * class_weight(s);
}

static u64 res_used(u32 type) {
    const OskResTypeStats *ts = &R.stats.type[type];
    return (u64)ts->resident_bytes + ts->in_flight_bytes;
}

#define MUST_SEE 24.f /* (osk_res_priority: about the half height in pixels) */
#define MUST_SEE_BYTES (4u << 20)
static int ensure_budget(u32 type, u32 bytes, u32 *evictions_left, f32 priority) {
    OskResTypeStats *ts = &R.stats.type[type];
    if (!R.cfg.shared_mesh_texture || type == OSK_RES_TERRAIN) {
        while ((u64)ts->resident_bytes + ts->in_flight_bytes + bytes > R.cfg.budget[type]) {
            if (*evictions_left && evict_for(type)) {
                (*evictions_left)--;
                continue;
            }
            /* textures: nothing cached left -> drop low-importance full chains back to their tail */
            u64 over = (u64)ts->resident_bytes + ts->in_flight_bytes + bytes - R.cfg.budget[type];
            if (type != OSK_RES_TEXTURE || !downgrade_lowest(priority * 0.5f, (u32)over)) return 0;
        }
        return 1;
    }
    /* T-WORLD shared mesh + texture budget: both come out of the same renderer pools (osk_gfx_suggest_budgets splits
     * them 3:5), and dense places (Windhelm / Helgen on the whole map) need more meshes than the mesh share while
     * textures sit below theirs. A type may exceed its own budget by up to a quarter of the other's, never the sum.
     * Over its own budget, its own cached entries go first; over the sum, the borrower's cached entries go first. */
    const u32 other = type == OSK_RES_MESH ? OSK_RES_TEXTURE : OSK_RES_MESH;
    const u64 total = (u64)R.cfg.budget[OSK_RES_MESH] + R.cfg.budget[OSK_RES_TEXTURE];
    const u64 cap = (u64)R.cfg.budget[type] + R.cfg.budget[other] / 4u;
    for (;;) {
        u64 own = res_used(type) + bytes, comb = res_used(OSK_RES_MESH) + res_used(OSK_RES_TEXTURE) + bytes;
        int own_ok = own <= R.cfg.budget[type], comb_ok = comb <= total;
        if (own_ok && comb_ok) return 1;
        if (*evictions_left) {
            int ev = 0;
            if (!own_ok) ev = evict_for(type);
            if (!ev && !comb_ok) {
                int other_borrows = res_used(other) > R.cfg.budget[other];
                ev = other_borrows ? (evict_one(other) || evict_for(type)) : (evict_for(type) || evict_one(other));
            }
            if (ev) {
                (*evictions_left)--;
                continue;
            }
        }
        if (comb_ok && own <= cap) { /* nothing cached to give back: borrow */
            R.stats.budget_borrows++;
            return 1;
        }
        /* textures over budget, or a mesh blocked by borrowed texture memory: drop low-importance full chains back to
         * their tail */
        u64 over = !comb_ok ? comb - total : own - cap;
        if ((type == OSK_RES_TEXTURE || !comb_ok) && downgrade_lowest(priority * 0.5f, (u32)(over > 0xFFFFFFFFu ? 0xFFFFFFFFu : over)))
            continue;
        /* a mesh that is large on screen (someone who walks up, the player's clothes) does not wait for ever behind what
         * a dense place holds already: the pools keep more room than the budgets say */
        if (type == OSK_RES_MESH && priority >= MUST_SEE && comb <= total + MUST_SEE_BYTES && own <= cap + MUST_SEE_BYTES) return 1;
        return 0;
    }
}

static void *gpu_alloc(u32 type, u32 size, void **cookie) {
    if (type == OSK_RES_MESH) return R.gpu->mesh_alloc(R.gpu->user, size, cookie);
    if (type == OSK_RES_TEXTURE) return R.gpu->texture_alloc(R.gpu->user, size, cookie);
    return R.gpu->terrain_alloc(R.gpu->user, size, cookie);
}

static f32 class_weight(const ResSlot *s);
static u32 stream_prio(const ResSlot *s) {
    /* upgrades (resident tail -> full chain) queue behind reads that make objects drawable (T-S1); reads for objects on
     * screen ahead of prefetch (T-P5). Same class weights as the residency issue order. */
    f32 p = s->priority * 16.0f * class_weight(s);
    return R.cfg.stream_priority_base + (p <= 0 ? 0u : p > 1e7f ? 10000000u : (u32)p);
}

/* Header + tail read path (pre-T-S1): only without the sidecar, whose tails need no read at all. */
static int tex_tail_enabled(void) { return R.cfg.tex_tail_max_dim && R.cfg.ext.mesh_set_textures && !R.tail_count; }

/* ---------------- mip-tail sidecar (T-S1, osk/textail.h) ---------------- */
static const OskTexTailEntry *tail_find(u64 key) {
    u32 lo = 0, hi = R.tail_count;
    while (lo < hi) {
        u32 mid = (lo + hi) >> 1;
        if (R.tail_ents[mid].key < key) lo = mid + 1;
        else hi = mid;
    }
    return lo < R.tail_count && R.tail_ents[lo].key == key ? &R.tail_ents[lo] : NULL;
}

/* Sidecar entry for a texture key if it matches the mounted pak entry (NULL: none or stale). */
static const OskTexTailEntry *tail_for(u64 key, int count_stale) {
    if (!R.tail_count) return NULL;
    const OskTexTailEntry *t = tail_find(key);
    if (!t) return NULL;
    const OskPakEntry *e = osk_assets_find(key, NULL);
    if (!e || e->type != OSK_ASSET_TEXTURE || e->offset != t->src_offset || e->size != t->src_size) {
        if (count_stale) R.stats.tail_stale++;
        return NULL;
    }
    return t;
}

#define TAIL_PREFIX 128u /* OskTextureHeader, data_offset 128 (texture.h) */

/* Header for a buffer [TAIL_PREFIX bytes][levels k..] of a sidecar texture. */
static void tail_header(const OskTexTailEntry *t, void *dst) {
    OskTextureHeader h;
    memset(&h, 0, sizeof h);
    h.magic = OSK_TEXTURE_MAGIC;
    h.version = OSK_TEXTURE_VERSION;
    h.flags = t->flags;
    h.width = t->width;
    h.height = t->height;
    h.mip_count = t->mip_count;
    h.format = t->format;
    h.layout = t->layout;
    h.tex_class = t->tex_class;
    h.src_width = t->width;
    h.src_height = t->height;
    h.data_offset = TAIL_PREFIX;
    /* the full chain size: a buffer shorter than data_offset + data_size tells the renderer it holds only the tail
     * (level first_mip at data_offset), see OskGpuApi.texture_create; first_mip 0 = complete texture */
    h.data_size = t->full_data_size;
    h.face_size = t->full_data_size;
    memset(dst, 0, TAIL_PREFIX);
    memcpy(dst, &h, sizeof h);
}

/* Allocates + creates a GPU texture from a sidecar tail. Returns the handle (0 on allocation/create failure). */
static u32 tail_create(const OskTexTailEntry *t, u32 *bytes_out) {
    u32 size = TAIL_PREFIX + t->tail_size;
    void *cookie = NULL;
    u8 *dst = (u8 *)R.gpu->texture_alloc(R.gpu->user, size, &cookie);
    if (!dst) {
        R.stats.gpu_alloc_failures++;
        return 0;
    }
    tail_header(t, dst);
    memcpy(dst + TAIL_PREFIX, R.tail_data + t->tail_offset, t->tail_size);
    u32 gpu = R.gpu->texture_create(R.gpu->user, cookie, t->first_mip);
    if (!gpu) {
        R.gpu->texture_alloc_cancel(R.gpu->user, cookie);
        return 0;
    }
    *bytes_out = size;
    return gpu;
}

/* New texture slot: become resident from the sidecar at once (no storage read). Returns 1 on success. */
static int try_tail(u32 idx) {
    ResSlot *s = &R.slots[idx];
    const OskTexTailEntry *t = tail_for(s->key, 1);
    if (!t) return 0;
    u32 bytes = 0, gpu = tail_create(t, &bytes);
    if (!gpu) return 0;
    OskResTypeStats *ts = &R.stats.type[OSK_RES_TEXTURE];
    s->sidecar = 1;
    s->tail_idx = (u32)(t - R.tail_ents);
    s->gpu = gpu;
    s->bytes = bytes;
    s->state = OSK_RES_RESIDENT;
    s->first_mip = t->first_mip;
    ts->resident_bytes += bytes;
    ts->resident_count++;
    R.stats.tail_hits++;
    if (t->first_mip) {
        s->flags |= F_TAIL;
        R.stats.tex_tail_resident++;
        if (needs_upgrade(s, s->priority)) pending_add(idx);
    }
    return 1;
}

/* Screen-importance eviction (T-S1): replaces up to 8 of the lowest-priority full-resolution textures whose
 * priority is below `below` with their sidecar tail. Scans only R.downgradeable[] (~300 entries vs 8192 slots). */
static u32 downgrade_lowest(f32 below, u32 need) {
    if (!R.tail_count || !R.downgradeable_count || R.downgrade_frame == R.frame + 1u) return 0;
    R.downgrade_frame = R.frame + 1u;
    enum { K = 1 };
    u32 cand[K] = {0};
    f32 cp[K] = {0};
    u32 n = 0;
    for (u32 j = 0; j < R.downgradeable_count; j++) {
        const u32 i = R.downgradeable[j];
        const ResSlot *s = &R.slots[i];
        if ((s->flags & F_UPGRADING) || s->stream || s->whole) continue;
        f32 age = (f32)(R.frame - s->touch_frame);
        f32 p = s->refcount ? s->priority / (1.0f + age * 0.125f) : 0.0f;
        if (p >= below) continue;
        n = osk_lowk_insert(cand, cp, n, K, i, p);
    }
    u32 freed = 0;
    for (u32 c = 0; c < n && freed < need; c++) {
        ResSlot *s = &R.slots[cand[c]];
        const OskTexTailEntry *t = &R.tail_ents[s->tail_idx];
        if (!t->first_mip || s->first_mip >= t->first_mip) continue;
        u32 bytes = 0, gpu = tail_create(t, &bytes);
        if (!gpu) break;
        gpu_destroy(OSK_RES_TEXTURE, s->gpu); /* fenced by the renderer */
        R.stats.type[OSK_RES_TEXTURE].resident_bytes -= s->bytes - bytes;
        freed += s->bytes - bytes;
        s->gpu = gpu;
        s->bytes = bytes;
        if (!(s->flags & F_TAIL)) R.stats.tex_tail_resident++;
        s->first_mip = t->first_mip;
        s->flags |= F_TAIL;
        R.stats.tex_downgrades++;
        dg_remove(cand[c]);
        mark_dirty(cand[c]);
    }
    return freed;
}

u32 osk_res_load_atsolid(void) {
    if (!R.initialized) return 0;
    oskshim_free(R.at_mem);
    R.at_mem = NULL;
    R.at_ents = NULL;
    R.at_count = 0;
    R.stats.at_solid_entries = 0;
    OskPak *pak;
    const OskPakEntry *e = osk_assets_find(osk_synth_key(OSK_ASSET_ATSOLID, 0, 0, 0), &pak);
    if (!e) return 0;
    if (e->type != OSK_ASSET_ATSOLID || e->size < sizeof(OskAtSolidHeader) || (e->flags & OSK_PAK_F_LZ4)) {
        OSK_LOGW("res: atsolid sidecar entry invalid");
        return 0;
    }
    void *mem = oskshim_alloc(e->size);
    if (!mem) {
        OSK_LOGW("res: no memory for the atsolid sidecar (%u bytes)", e->size);
        return 0;
    }
    const OskAtSolidHeader *h = (const OskAtSolidHeader *)mem;
    if (osk_pak_read_sync(pak, e, 0, mem, e->size) != (s64)e->size || h->magic != OSK_ATSOLID_MAGIC ||
        h->version != OSK_ATSOLID_VERSION ||
        (u64)h->entry_offset + (u64)h->entry_count * sizeof(OskAtSolidEntry) > e->size) {
        OSK_LOGW("res: atsolid sidecar unreadable or malformed");
        oskshim_free(mem);
        return 0;
    }
    const OskAtSolidEntry *ents = (const OskAtSolidEntry *)((const u8 *)mem + h->entry_offset);
    for (u32 i = 1; i < h->entry_count; i++)
        if (ents[i].mesh_key <= ents[i - 1].mesh_key) {
            OSK_LOGW("res: atsolid sidecar not sorted at %u", i);
            oskshim_free(mem);
            return 0;
        }
    R.at_mem = mem;
    R.at_ents = ents;
    R.at_count = h->entry_count;
    R.stats.at_solid_entries = h->entry_count;
    OSK_LOGI("res: T-ALPHA atsolid.osk: %u meshes, %u alpha-tested materials that never discard (OSK_MAT_AT_SOLID)",
             h->entry_count, h->materials);
    return h->entry_count;
}

u32 osk_res_load_lodsnow(u32 mode) {
    if (!R.initialized) return 0;
    oskshim_free(R.ls_mem);
    R.ls_mem = NULL;
    R.ls_count = 0;
    R.ls_mode = mode;
    if (!mode) return 0;
    OskPak *pak;
    const OskPakEntry *e = osk_assets_find(osk_path_key(OSK_LODSNOW_KEY_PATH), &pak);
    if (!e) return 0;
    void *mem = e->size >= sizeof(OskLodSnowHeader) && !(e->flags & OSK_PAK_F_LZ4) ? oskshim_alloc(e->size) : NULL;
    const OskLodSnowHeader *h = (const OskLodSnowHeader *)mem;
    if (!mem || osk_pak_read_sync(pak, e, 0, mem, e->size) != (s64)e->size || h->magic != OSK_LODSNOW_MAGIC ||
        h->version != OSK_LODSNOW_VERSION || (h->entry_offset & 7u) ||
        (u64)h->entry_offset + (u64)h->entry_count * sizeof(OskLodSnowEntry) > e->size ||
        (u64)h->data_offset + h->data_size > e->size) {
        OSK_LOGW("res: lodsnow.osk unreadable or malformed");
        oskshim_free(mem);
        return 0;
    }
    R.ls_mem = mem;
    R.ls_ents = (const OskLodSnowEntry *)(const void *)((const u8 *)mem + h->entry_offset);
    R.ls_data = (const u8 *)mem + h->data_offset;
    R.ls_data_size = h->data_size;
    R.ls_count = h->entry_count;
    OSK_LOGI("res: T-LODSNOW lodsnow.osk: %u distant-object meshes, %s", h->entry_count,
             mode >= 3 ? "own normals and snow per pixel" : mode == 2 ? "own normals and snow" : "own normals, no snow");
    return h->entry_count;
}

u32 osk_res_load_tails(void) {
    if (!R.initialized) return 0;
    oskshim_free(R.tail_mem);
    R.tail_mem = NULL;
    R.tail_ents = NULL;
    R.tail_data = NULL;
    R.tail_count = 0;
    R.stats.tail_entries = R.stats.tail_bytes = 0;
    OskPak *pak;
    const OskPakEntry *e = osk_assets_find(osk_synth_key(OSK_ASSET_TEXTAIL, 0, 0, 0), &pak);
    if (!e) return 0;
    if (e->type != OSK_ASSET_TEXTAIL || e->size < sizeof(OskTexTailHeader) || (e->flags & OSK_PAK_F_LZ4)) {
        OSK_LOGW("res: texture tail sidecar entry invalid");
        return 0;
    }
    void *mem = oskshim_alloc(e->size);
    if (!mem) {
        OSK_LOGW("res: no memory for the texture tail sidecar (%u bytes)", e->size);
        return 0;
    }
    const OskTexTailHeader *h = (const OskTexTailHeader *)mem;
    if (osk_pak_read_sync(pak, e, 0, mem, e->size) != (s64)e->size || h->magic != OSK_TEXTAIL_MAGIC ||
        h->version != OSK_TEXTAIL_VERSION || (u64)h->entry_offset + (u64)h->entry_count * sizeof(OskTexTailEntry) > e->size ||
        (u64)h->data_offset + h->data_size > e->size) {
        OSK_LOGW("res: texture tail sidecar unreadable or malformed");
        oskshim_free(mem);
        return 0;
    }
    const OskTexTailEntry *ents = (const OskTexTailEntry *)((const u8 *)mem + h->entry_offset);
    for (u32 i = 0; i < h->entry_count; i++)
        if ((u64)ents[i].tail_offset + ents[i].tail_size > h->data_size || ents[i].first_mip >= ents[i].mip_count ||
            (i && ents[i].key <= ents[i - 1].key)) {
            OSK_LOGW("res: texture tail sidecar entry %u invalid", i);
            oskshim_free(mem);
            return 0;
        }
    R.tail_mem = mem;
    R.tail_ents = ents;
    R.tail_data = (const u8 *)mem + h->data_offset;
    R.tail_count = h->entry_count;
    R.stats.tail_entries = h->entry_count;
    R.stats.tail_bytes = e->size;
    OSK_LOGI("res: texture tail sidecar: %u tails (max %u px), %u KB", h->entry_count, h->max_dim, e->size >> 10);
    /* A sidecar of another texture pak layout (same size, other offsets: one of the two was copied without the other)
     * silently disables the instant low mip levels and the downgrades that free texture memory: things pop in late and,
     * over budget, requests block for good (HARDWARE 31e2d6d Whiterun). Sampled check. */
    u32 sampled = 0, stale = 0;
    for (u32 i = 0, step = h->entry_count / 256u + 1u; i < h->entry_count; i += step) {
        const OskPakEntry *te = osk_assets_find(ents[i].key, NULL);
        if (!te) continue;
        sampled++;
        stale += te->type != OSK_ASSET_TEXTURE || te->offset != ents[i].src_offset || te->size != ents[i].src_size;
    }
    if (stale * 4u > sampled)
        OSK_LOGE("res: textures_tail.osk does not match the mounted texture paks (%u of %u sampled entries stale): slow "
                 "pop-in and missing objects; copy textures.osk and textures_tail.osk together", stale, sampled);
    return R.tail_count;
}

/* Returns 1 issued, 0 blocked by budget/alloc (stop issuing this type), -1 failed/skipped. */
static int issue(u32 idx, u32 *evictions_left) {
    ResSlot *s = &R.slots[idx];
    OskPak *pak;
    const OskPakEntry *e = osk_assets_find(s->key, &pak);
    static const u16 want_type[OSK_RES_TYPE_COUNT] = {OSK_ASSET_MESH, OSK_ASSET_TEXTURE, OSK_ASSET_TERRAIN};
    if (!e || e->type != want_type[s->type]) {
        pending_remove(idx);
        mark_failed(idx, e ? "wrong asset type" : "not found in any pak");
        return -1;
    }
    int upgrade = s->state == OSK_RES_RESIDENT;
    u32 offset = 0, read_size = e->size, alloc_size = e->size, first_mip = 0, prefix = 0;
    if (s->type == OSK_RES_TEXTURE && !upgrade && tex_tail_enabled() && !(s->flags & F_HDR_KNOWN)) {
        if (!s->tex_hdr && R.tex_hdr_free_count) s->tex_hdr = (u16)(R.tex_hdr_free[--R.tex_hdr_free_count] + 1);
        if (s->tex_hdr) {
            /* stage 1: read the 128-byte header into CPU memory to plan a mip-tail read */
            const u32 t_issue = tl_now(); /* before the request: the IO thread may start it at once */
            OskStreamId id = osk_stream_request_entry(pak, e, 0, &R.tex_headers[s->tex_hdr - 1],
                                                      sizeof(OskTextureHeader), stream_prio(s), on_read_done,
                                                      (void *)(uintptr_t)make_handle(idx));
            if (!id) return 0;
            pending_remove(idx);
            R.stats.requests_issued++;
            if (R.tl) R.tl[idx].issue = t_issue;
            s->stream = id;
            s->state = OSK_RES_QUEUED;
            s->flags |= F_HDR_PENDING;
            R.in_flight++;
            return 1;
        }
    }
    if (s->type == OSK_RES_TEXTURE && !upgrade && (s->flags & F_HDR_KNOWN)) {
        const OskTextureHeader *th = &R.tex_headers[s->tex_hdr - 1];
        u32 k = 0;
        if (!(th->flags & OSK_TEXF_CUBE) && th->mip_count > 1 && s->priority < R.cfg.tex_upgrade_priority) {
            while (k + 1 < th->mip_count &&
                   ((u32)th->width >> k > R.cfg.tex_tail_max_dim || (u32)th->height >> k > R.cfg.tex_tail_max_dim))
                k++;
        }
        if (k > 0 && th->mip_offset[k] < th->data_size && (u64)th->data_offset + th->data_size <= e->size) {
            first_mip = k;
            prefix = th->data_offset;
            offset = th->data_offset + th->mip_offset[k];
            read_size = th->data_size - th->mip_offset[k];
            alloc_size = prefix + read_size;
        }
    }
    if (s->type == OSK_RES_MESH && R.al_pak) { /* T-ACTORLOD: room for the levels behind the mesh */
        const OskPakEntry *al = actor_lod_entry(s->key);
        u32 off;
        if (al) alloc_size = osk_actorlod_alloc_size(e->size, al->size, &off);
    }
    const OskTexTailEntry *tail = NULL;
    if (s->type == OSK_RES_TEXTURE && upgrade && s->sidecar) {
        /* progressive upgrade (T-S1): read only levels k.. (one range at the end of the payload) */
        tail = &R.tail_ents[s->tail_idx];
        if (e->offset != tail->src_offset || e->size != tail->src_size) { /* pak changed under us: full chain */
            tail = NULL;
        } else {
            u32 k = want_mip(s, s->priority);
            if (k >= s->first_mip) k = s->first_mip - 1u;
            if (k > 0) {
                u32 bytes = tail_chain_bytes(tail, k);
                first_mip = k;
                prefix = TAIL_PREFIX;
                offset = tail->src_data_offset + tail->full_data_size - bytes;
                read_size = bytes;
                alloc_size = prefix + read_size;
            } else {
                tail = NULL; /* full payload read */
            }
        }
    }
    if (!ensure_budget(s->type, alloc_size, evictions_left, eff_priority(s))) {
        if (!(s->flags & F_PENDING)) return -1; /* freed by a mesh eviction (its last reference) */
        R.stats.budget_stalls++;
        return 0;
    }
    if (!(s->flags & F_PENDING)) return -1; /* evict_for released this slot's last reference */
    void *cookie = NULL;
    void *dst = gpu_alloc(s->type, alloc_size, &cookie);
    if (!dst) {
        /* renderer heap exhausted: free something of this type for next time */
        if (*evictions_left && evict_for(s->type)) (*evictions_left)--;
        else if (s->type == OSK_RES_TEXTURE) downgrade_lowest(eff_priority(s) * 0.5f, alloc_size);
        R.stats.budget_stalls++;
        R.stats.gpu_alloc_failures++;
        return 0;
    }
    if (prefix && tail) {
        tail_header(tail, dst);
    } else if (prefix) {
        /* mip-tail layout: [header region (data_offset bytes)][levels first_mip..] so the renderer
         * finds level first_mip at payload + data_offset */
        memset(dst, 0, prefix);
        memcpy(dst, &R.tex_headers[s->tex_hdr - 1], sizeof(OskTextureHeader));
    }
    s->io_occ = NULL;
    s->io_btr_cells = NULL;
    s->io_btr_count = 0;
    s->io_skin_mw = NULL;
    s->io_skin_mw_count = 0;
    s->io_skin_vb = NULL;
    s->io_skin_vb_bytes = 0;
    s->io_runs = NULL;
    s->io_fx = NULL;
    s->io_skv = NULL;
    s->io_ls_verts = 0;
    s->io_at_mats = 0;
    s->io_ls_patched = s->io_ls_stale = s->io_at_stale = s->io_patched = 0;
    s->io_occ_done = 0;
    OskStreamIoHook io_hook = NULL;
    if (!upgrade && s->type == OSK_RES_MESH) io_hook = res_io_hook_mesh;
    else if (s->type == OSK_RES_TERRAIN) io_hook = res_io_hook_terrain;
    const u32 t_issue = tl_now(); /* before the request: the IO thread may start it at once */
    OskStreamId id = osk_stream_request_entry_hook(pak, e, offset, (u8 *)dst + prefix, read_size, stream_prio(s),
                                                   on_read_done, (void *)(uintptr_t)make_handle(idx), io_hook,
                                                   io_hook ? s : NULL);
    if (!id) {
        gpu_alloc_cancel(s->type, cookie);
        return 0;
    }
    pending_remove(idx);
    R.stats.requests_issued++;
    s->stream = id;
    s->dst = dst;
    s->cookie = cookie;
    s->pend_bytes = alloc_size;
    s->lod_stage = s->type == OSK_RES_MESH && alloc_size > read_size;
    s->pend_first_mip = (u8)first_mip;
    R.stats.type[s->type].in_flight_bytes += alloc_size;
    R.in_flight++;
    if (upgrade) {
        s->flags |= F_UPGRADING;
        R.upg_in_flight++;
    } else {
        s->state = OSK_RES_QUEUED;
    }
    if (R.tl && !upgrade && !(s->flags & F_HDR_KNOWN)) R.tl[idx].issue = t_issue; /* hdr path: stage 1 counts */
    return 1;
}

/* ---------------- update ---------------- */
static void rebind_slot(ResSlot *s) {
    if (!late_binding(s->type) || !s->meta) return;
    if (s->unready_pos == NONE) s->ready = deps_state(s->meta); /* low mip <-> full after up/downgrades */
    if (s->type == OSK_RES_MESH) {
        build_mesh_textures(s->meta);
        R.cfg.ext.mesh_set_textures(R.gpu->user, s->gpu, R.mat_scratch);
    } else {
        OskGpuTexture lt[4][5];
        build_terrain_textures(s->meta, lt);
        R.cfg.ext.terrain_set_textures(R.gpu->user, s->gpu, (const OskGpuTexture(*)[5])lt);
    }
    R.stats.rebinds++;
}

static void rebind_dirty(void) {
    if (!R.dep_overflow_slots && R.dep_edges && R.dep_head) {
        if (++R.rebind_gen == 0u) {
            for (u32 i = 0; i < R.cfg.max_resources; i++) R.slots[i].rebind_gen = 0;
            R.rebind_gen = 1u;
        }
        const u32 gen = R.rebind_gen;
        for (u32 di = 0; di < R.dirty_count; di++) {
            const u32 ti = R.dirty[di];
            for (u32 ei = R.dep_head[ti]; ei != NONE; ei = R.dep_edges[ei].next_tex) {
                ResSlot *s = &R.slots[R.dep_edges[ei].user];
                if (s->rebind_gen == gen) continue;
                s->rebind_gen = gen;
                rebind_slot(s);
            }
        }
    } else {
        const u32 *db = R.dirty_bits;
        const u64 *bloom = R.with_deps_bloom;
        const u32 nwd = R.with_deps_count;
        const int single = R.dirty_count == 1u;
        u64 mask = 0;
        if (single) {
            mask = dep_bloom_bits(R.dirty[0]);
        } else {
            for (u32 i = 0; i < R.dirty_count; i++) mask |= 1ull << (R.dirty[i] & 63u);
        }
        for (u32 i = 0; i < nwd; i++) {
            if (single ? ((bloom[i] & mask) != mask) : !(bloom[i] & mask)) continue;
            ResSlot *s = &R.slots[R.with_deps[i]];
            if (!late_binding(s->type) || !s->meta) continue;
            int dirty = 0;
            const OskResHandle *deps = s->meta->deps;
            const u32 nd = s->meta->dep_count;
            for (u32 d = 0; d < nd; d++) {
                const OskResHandle dh = deps[d];
                if (!dh) continue;
                const u32 ti = dh & IDX_MASK;
                if (!(db[ti >> 5] & (1u << (ti & 31u)))) continue;
                const ResSlot *t = slot_of(dh, NULL);
                if (t && (t->flags & F_DIRTY)) { dirty = 1; break; }
            }
            if (!dirty) continue;
            rebind_slot(s);
        }
    }
    for (u32 i = 0; i < R.dirty_count; i++) {
        const u32 di = R.dirty[i];
        R.slots[di].flags &= (u16)~F_DIRTY;
        R.dirty_bits[di >> 5] &= ~(1u << (di & 31u));
    }
    R.dirty_count = 0;
}

#ifndef __vita__
static void res_debug_dump(void);
#endif
void osk_res_update(void) {
    if (!R.initialized) return;
    R.stats.budget_stalls = 0;

    /* 0. T-RTIDLE: flush GPU frees/cancels and sidecar tails deferred while the render thread was busy. */
    if (R.defer_gpu_count) defer_gpu_flush();
    if (R.defer_tail_count) {
        for (u32 i = 0; i < R.defer_tail_count; i++) {
            u32 idx;
            ResSlot *s = slot_of(R.defer_tail[i], &idx);
            if (!s || s->type != OSK_RES_TEXTURE || s->state != OSK_RES_UNLOADED) continue;
            pending_remove(idx);
            if (try_tail(idx)) mark_dirty(idx);
            else pending_add(idx);
        }
        R.defer_tail_count = 0;
    }

    if (R.again_count) again_step();

    /* 1. meshes/terrain waiting for textures (v1 binding) */
    for (u32 i = 0; i < R.waiting_count;) {
        u32 idx = R.waiting[i];
        ResSlot *s = &R.slots[idx];
        if (deps_all_ready(s->meta) || ++s->wait_frames > R.cfg.tex_wait_frames) {
            create_with_deps(idx); /* removes from waiting (swap) */
            continue;
        }
        i++;
    }

    /* 2. late binding: push changed texture handles to dependents */
    if (R.dirty_count) rebind_dirty();

    /* 2b. draw gate: resident meshes/terrain whose textures were still loading */
    for (u32 i = 0; i < R.unready_count;) {
        u32 idx = R.unready[i];
        update_ready(idx); /* removes from the list (swap) once every texture is resident/failed */
        if (R.unready_count > i && R.unready[i] == idx) i++;
    }

    /* 3. issue the highest-priority pending requests */
    u32 evictions_left = R.cfg.max_evict_per_update;
    u32 slots_free = R.cfg.max_in_flight > R.in_flight ? R.cfg.max_in_flight - R.in_flight : 0;
    u32 k = slots_free < R.cfg.max_issue_per_update ? slots_free : R.cfg.max_issue_per_update;
    /* A type blocked by the memory budget is left out and the selection runs again (at most once per type): its requests
     * used to fill the whole top-K, so the other types got no read at all while it stayed blocked. */
    u32 blocked = 0;
    /* upgrades may use more slots while nothing waits to become drawable: with 4 the card idles between updates and up
     * to a hundred objects kept their low mips for seconds */
    u32 upg_cap = R.cfg.max_upgrades_in_flight;
    if (upg_cap && upg_cap < R.cfg.max_upgrades_idle && R.in_flight == R.upg_in_flight &&
        R.pending_count == R.pending_upg_count) {
        upg_cap = R.cfg.max_upgrades_idle;
    }
    const int upg_stalled = R.upg_stall_frame && (R.frame + 1u - R.upg_stall_frame) < 60u;
    const f32 inv_decay = R.cfg.stale_decay_frames > 0.0f ? 1.0f / R.cfg.stale_decay_frames : 0.0f;
    for (u32 pass = 0; pass < OSK_RES_TYPE_COUNT && k && R.pending_count; pass++) {
        u32 avail = 0;
        for (u32 t = 0; t < OSK_RES_TYPE_COUNT; t++)
            if (!(blocked & (1u << t))) avail += R.pending_type[t];
        if (!avail) break;
        const int upg_full = (upg_cap && R.upg_in_flight >= upg_cap) || upg_stalled;
        const int skip_upg = upg_full || (blocked & (1u << OSK_RES_TEXTURE)) != 0;
        const int prune_upg = !skip_upg || (R.frame & 63u) == 0u;
        /* When only resident texture upgrades remain pending and upgrades are full/stalled, skip the O(pending) scan
         * except on periodic prune frames (unloaded meshes/textures/terrain still issue immediately on frame 0). */
        if (skip_upg && !prune_upg && R.pending_count == R.pending_upg_count) break;
        const u32 blocked_before = blocked;
        u32 issued = 0;
        u32 top[MAX_ISSUE];
        f32 topp[MAX_ISSUE];
        u32 n = 0;
        for (u32 i = 0; i < R.pending_count;) {
            u32 idx = R.pending[i];
            ResSlot *ps = &R.slots[idx];
            f32 dp = -1.0f;
            if (ps->state == OSK_RES_RESIDENT && ps->type == OSK_RES_TEXTURE && !(ps->flags & F_UPGRADING)) {
                if (!ps->refcount) {
                    pending_remove(idx);
                    continue;
                }
                if (skip_upg && !prune_upg) {
                    i++;
                    continue;
                }
                dp = decayed_priority_inv(ps, inv_decay);
                if (!needs_upgrade(ps, dp)) {
                    pending_remove(idx); /* upgrade no longer wanted (out of view / far); a later touch re-adds it */
                    continue;
                }
            }
            i++;
            if (blocked & (1u << ps->type)) continue;
            /* T-P5: texture upgrades never hold more than max_upgrades_in_flight of the in-flight slots, so a ref that
             * comes into view finds a free slot instead of waiting behind long full-chain reads */
            if (ps->state == OSK_RES_RESIDENT && upg_full) continue;
            if (dp < 0.0f) dp = decayed_priority_inv(ps, inv_decay);
            f32 p = dp * class_weight(ps);
            if (n == k && p <= topp[n - 1]) continue;
            u32 j = n < k ? n++ : n - 1;
            while (j > 0 && topp[j - 1] < p) {
                top[j] = top[j - 1];
                topp[j] = topp[j - 1];
                j--;
            }
            top[j] = idx;
            topp[j] = p;
        }
        for (u32 i = 0; i < n; i++) {
            /* an earlier issue may have evicted a mesh whose release freed this pending slot */
            if (!(R.slots[top[i]].flags & F_PENDING)) continue;
            u32 type = R.slots[top[i]].type;
            if (blocked & (1u << type)) continue;
            if (R.slots[top[i]].state == OSK_RES_RESIDENT && upg_cap && R.upg_in_flight >= upg_cap) continue;
            const int was_upg = (R.slots[top[i]].state == OSK_RES_RESIDENT && type == OSK_RES_TEXTURE);
            int r = issue(top[i], &evictions_left);
            if (r == 0) {
                blocked |= 1u << type;
                if (was_upg) R.upg_stall_frame = R.frame + 1u;
            }
            issued += r > 0;
        }
        k -= issued < k ? issued : k;
        if (blocked == blocked_before) break;
    }
    /* Rebind immediately if issue() downgraded live textures or created sidecar tails: downgrade_lowest() destroys
     * the old GPU texture handle synchronously, so deferring rebind to the next frame caused 1-frame white flashes
     * (default white fallback texture) on any visible mesh referencing a downgraded texture! */
    if (R.dirty_count) rebind_dirty();
#ifndef __vita__
    res_debug_dump();
#endif
    R.frame++;
}

#ifndef __vita__
/* T-INTROVIS debug (HOST only): OSK_RES_DUMP=1 prints the pending queue and the resident mix every 600 updates. */
static void res_debug_dump(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("OSK_RES_DUMP"); on = e ? atoi(e) : 0; } /* 1 = every 600 updates, N = every N */
    if (on <= 0 || R.frame % (u32)(on == 1 ? 600 : on)) return;
    u32 pn[3][3] = {{0}}; /* type x {unloaded, resident upgrade, other} */
    u64 pb[3] = {0};
    for (u32 i = 0; i < R.pending_count; i++) {
        const ResSlot *s = &R.slots[R.pending[i]];
        u32 c = s->state == OSK_RES_UNLOADED ? 0 : s->state == OSK_RES_RESIDENT ? 1 : 2;
        pn[s->type][c]++;
        if (i < 12) {
            const OskPakEntry *e = osk_assets_find(s->key, NULL);
            OSK_LOGI("RESDUMP f%u pend t%u st%u ref%u vis%d p %.1f eff %.1f mip %u size %u", R.frame, s->type, s->state,
                     s->refcount, visible_need(s), s->priority, eff_priority(s), s->first_mip, e ? e->size : 0);
        }
        (void)pb;
    }
    u32 rn[3] = {0}, lru[3] = {0}, tail = 0, full = 0;
    u64 rb[3] = {0}, lrub[3] = {0}, fullb = 0;
    for (u32 i = 0; i < R.cfg.max_resources; i++) {
        const ResSlot *s = &R.slots[i];
        if (s->refcount == 0xFFFFFFFFu || s->state != OSK_RES_RESIDENT || s->type > 2) continue;
        rn[s->type]++; rb[s->type] += s->bytes;
        if (!s->refcount) { lru[s->type]++; lrub[s->type] += s->bytes; }
        if (s->type == OSK_RES_TEXTURE) {
            if (s->flags & F_TAIL) tail++;
            else if (s->refcount) { full++; fullb += s->bytes; }
        }
    }
    OSK_LOGI("RESDUMP f%u pending mesh %u/%u/%u tex %u/%u/%u terr %u/%u/%u (unloaded/upgrade/other) | resident mesh %u (%u KB, cached %u %u KB) "
             "tex %u (%u KB, cached %u %u KB, tail %u, full+ref %u %u KB) terr %u | budgets %u/%u KB",
             R.frame, pn[0][0], pn[0][1], pn[0][2], pn[1][0], pn[1][1], pn[1][2], pn[2][0], pn[2][1], pn[2][2], rn[0],
             (u32)(rb[0] >> 10), lru[0], (u32)(lrub[0] >> 10), rn[1], (u32)(rb[1] >> 10), lru[1], (u32)(lrub[1] >> 10), tail, full,
             (u32)(fullb >> 10), rn[2], R.cfg.budget[0] >> 10, R.cfg.budget[1] >> 10);
}
#endif

const OskResStats *osk_res_stats(void) {
    R.stats.pending = R.pending_count;
    R.stats.in_flight = R.in_flight;
    R.stats.waiting_deps = R.waiting_count;
    R.stats.gate_waiting = R.unready_count;
    R.stats.upgrades_in_flight = R.upg_in_flight;
    R.stats.meta_heap_used = (u32)oskshim_heap_used(R.meta_heap);
    for (u32 t = 0; t < OSK_RES_TYPE_COUNT; t++) R.stats.type[t].budget_bytes = R.cfg.budget[t];
    return &R.stats;
}

/* ---------------- init / shutdown ---------------- */
void osk_res_default_config(OskResConfig *cfg) {
    memset(cfg, 0, sizeof *cfg);
    cfg->max_resources = 8192;
    cfg->budget[OSK_RES_MESH] = 48u << 20;
    cfg->budget[OSK_RES_TEXTURE] = 96u << 20;
    cfg->budget[OSK_RES_TERRAIN] = 16u << 20;
    cfg->max_in_flight = 16;
    cfg->max_issue_per_update = 8;
    cfg->max_evict_per_update = 32;
    cfg->meta_heap_bytes = 2u << 20;
    cfg->max_tex_headers = 2048;
    cfg->tex_tail_max_dim = 64;
    cfg->tex_upgrade_priority = 24.0f;
    cfg->tex_wait_frames = 60;
    cfg->draw_gate = 1;
    cfg->tail_upgrade_priority = 2.0f;
    cfg->tex_dim_per_priority = 8.0f;
    cfg->stale_decay_frames = 8.0f;
    cfg->visible_boost = 64.0f;       /* T-P5 (HOST card sweep 4/16/64: 64 best, 3 runs) */
    cfg->max_upgrades_in_flight = 4;  /* T-P5 */
    cfg->max_upgrades_idle = 10;
    /* T-WORLD: mesh and texture budgets shared (see ensure_budget). A/B: HOST OSK_RES_SHARED=0, Vita
     * ux0:data/opensk/res_shared_budget.txt = "0". */
    cfg->shared_mesh_texture = 1;
    {
#ifndef __vita__
        const char *sh = getenv("OSK_RES_SHARED");
        if (sh && *sh == '0') cfg->shared_mesh_texture = 0;
#else
        FILE *shf = fopen("ux0:data/opensk/res_shared_budget.txt", "r");
        if (shf) {
            int c = fgetc(shf);
            if (c == '0') cfg->shared_mesh_texture = 0;
            fclose(shf);
        }
#endif
        if (!cfg->shared_mesh_texture) OSK_LOGW("res: separate mesh / texture budgets (res_shared_budget 0)");
    }
    /* Measurement knob (T-S1 before/after): pre-T-S1 behaviour = no draw gate, no issue-order decay (textures_tail.osk
     * is still used if mounted). HOST: OSK_RES_LEGACY=1. Vita/EMULATOR: ux0:data/opensk/res_legacy.txt exists. */
#ifndef __vita__
    const char *legacy = getenv("OSK_RES_LEGACY");
    int legacy_on = legacy && *legacy == '1';
#else
    FILE *lf = fopen("ux0:data/opensk/res_legacy.txt", "r");
    int legacy_on = lf != NULL;
    if (lf) fclose(lf);
#endif
    if (legacy_on) {
        cfg->draw_gate = 0;
        cfg->stale_decay_frames = 0.0f;
        cfg->visible_boost = 1.0f;
        cfg->max_upgrades_in_flight = 0;
        OSK_LOGW("res: legacy mode (no draw gate, no issue-order decay)");
    }
    cfg->stream_priority_base = 0;
    /* T-R2 measurement knob: outstanding residency requests (more queued requests = more coalescing partners for
     * the stream thread). HOST: OSK_RES_IN_FLIGHT=N; Vita: ux0:data/opensk/res_in_flight.txt = "N". */
    unsigned inf = 0;
#ifndef __vita__
    const char *ie = getenv("OSK_RES_IN_FLIGHT");
    if (ie) inf = (unsigned)strtoul(ie, NULL, 10);
#else
    FILE *inff = fopen("ux0:data/opensk/res_in_flight.txt", "r");
    if (inff) {
        if (fscanf(inff, "%u", &inf) != 1) inf = 0;
        fclose(inff);
    }
#endif
    if (inf >= 1 && inf <= 256) {
        cfg->max_in_flight = inf;
        OSK_LOGW("res: max_in_flight %u (res_in_flight override)", inf);
    }
    /* T-P5 A/B knob: "visible_boost max_upgrades_in_flight max_issue_per_update" (any prefix; "1 0" = pre-T-P5 order).
     * HOST: OSK_RES_P5="16 4 8"; Vita: ux0:data/opensk/res_p5.txt. */
    {
        float vb = -1.0f;
        unsigned uc = 0xFFFFFFFFu, mi = 0;
        int got = 0;
#ifndef __vita__
        const char *pe = getenv("OSK_RES_P5");
        if (pe) got = sscanf(pe, "%f %u %u", &vb, &uc, &mi);
#else
        FILE *pf = fopen("ux0:data/opensk/res_p5.txt", "r");
        if (pf) {
            got = fscanf(pf, "%f %u %u", &vb, &uc, &mi);
            fclose(pf);
        }
#endif
        if (got >= 1 && vb >= 1.0f && vb <= 1024.0f) cfg->visible_boost = vb;
        if (got >= 2 && uc <= 256) cfg->max_upgrades_in_flight = uc;
        if (got >= 3 && mi >= 1 && mi <= 32) cfg->max_issue_per_update = mi;
        if (got >= 1)
            OSK_LOGW("res: visible_boost %.1f, max_upgrades_in_flight %u, max_issue_per_update %u (res_p5 override)",
                     (double)cfg->visible_boost, cfg->max_upgrades_in_flight, cfg->max_issue_per_update);
    }
}

OskResult osk_res_init(const OskResConfig *cfg) {
    if (R.initialized) return OSK_ERR_BUSY;
    if (!cfg || !cfg->gpu) return OSK_ERR_GENERIC;
    memset(&R, 0, sizeof R);
    R.cfg = *cfg;
    R.gpu = cfg->gpu;
    /* OskGpuApi v2 late binding takes effect unless the caller overrides it via cfg->ext. */
    if (R.gpu && !R.cfg.ext.mesh_set_textures) R.cfg.ext.mesh_set_textures = R.gpu->mesh_set_textures;
    if (R.gpu && !R.cfg.ext.terrain_set_textures) R.cfg.ext.terrain_set_textures = R.gpu->terrain_set_textures;
    if (R.cfg.max_resources == 0 || R.cfg.max_resources > (1u << IDX_BITS)) R.cfg.max_resources = 8192;
    if (R.cfg.max_issue_per_update > MAX_ISSUE) R.cfg.max_issue_per_update = MAX_ISSUE;
    if (R.cfg.max_tex_headers > 0xFFFE) R.cfg.max_tex_headers = 0xFFFE;
    u32 n = R.cfg.max_resources;
    u32 hcap = 1;
    while (hcap < n * 2) hcap <<= 1;
    const u32 db_words = (n + 31u) >> 5;
    R.slots = (ResSlot *)oskshim_alloc(sizeof(ResSlot) * n);
    R.hash = (u32 *)oskshim_alloc(sizeof(u32) * hcap);
    R.pending = (u32 *)oskshim_alloc(sizeof(u32) * (n * 8 + db_words));
    R.with_deps_bloom = (u64 *)oskshim_alloc(sizeof(u64) * n);
    R.dep_edge_cap = n * 3u;
    R.dep_edges = (ResDepEdge *)oskshim_alloc(sizeof(ResDepEdge) * R.dep_edge_cap);
    R.tex_headers = (OskTextureHeader *)oskshim_alloc(sizeof(OskTextureHeader) * (R.cfg.max_tex_headers + 1));
    R.tex_hdr_free = (u16 *)oskshim_alloc(sizeof(u16) * (R.cfg.max_tex_headers + 1));
    R.meta_mem = oskshim_alloc(R.cfg.meta_heap_bytes);
    R.meta_heap = R.meta_mem ? oskshim_heap_create(R.meta_mem, R.cfg.meta_heap_bytes) : NULL;
    if (!R.slots || !R.hash || !R.pending || !R.with_deps_bloom || !R.tex_headers || !R.tex_hdr_free || !R.meta_heap) {
        oskshim_free(R.slots);
        oskshim_free(R.hash);
        oskshim_free(R.pending);
        oskshim_free(R.with_deps_bloom);
    oskshim_free(R.dep_edges);
        oskshim_free(R.tex_headers);
        oskshim_free(R.tex_hdr_free);
        oskshim_free(R.meta_mem);
        memset(&R, 0, sizeof R);
        return OSK_ERR_NOMEM;
    }
    R.with_deps = R.pending + n;
    R.waiting = R.pending + 2 * n;
    R.dirty = R.pending + 3 * n;
    R.unready = R.pending + 4 * n;
    R.downgradeable = R.pending + 5 * n;
    R.defer_tail = R.pending + 6 * n;
    R.dep_head = R.pending + 7 * n;
    R.dirty_bits = R.pending + 8 * n;
    memset(R.dirty_bits, 0, sizeof(u32) * db_words);
    for (u32 i = 0; i < n; i++) R.dep_head[i] = NONE;
    if (R.dep_edges && R.dep_edge_cap) {
        for (u32 i = 0; i + 1u < R.dep_edge_cap; i++) R.dep_edges[i].next_user = i + 1u;
        R.dep_edges[R.dep_edge_cap - 1u].next_user = NONE;
        R.dep_edge_free = 0;
    } else {
        R.dep_edge_free = NONE;
    }
    R.hash_mask = hcap - 1;
    R.free_head = NONE;
    for (u32 i = n; i-- > 0;) {
        R.slots[i].gen = 1;
        R.slots[i].refcount = 0xFFFFFFFFu;
        R.slots[i].res_pos = R.slots[i].wait_pos = R.slots[i].unready_pos = R.slots[i].dg_pos = R.slots[i].dep_edges = NONE;
        R.slots[i].lru_next = R.free_head;
        R.free_head = i;
    }
    for (u32 i = 0; i < R.cfg.max_tex_headers; i++) R.tex_hdr_free[R.tex_hdr_free_count++] = (u16)i;
    for (u32 t = 0; t < OSK_RES_TYPE_COUNT; t++) R.lru_head[t] = R.lru_tail[t] = NONE;
    R.tl = (OskResTimeline *)oskshim_alloc(sizeof(OskResTimeline) * n); /* T-P5, 24 B per slot (optional) */
    if (R.tl) memset(R.tl, 0, sizeof(OskResTimeline) * n);
    else OSK_LOGW("res: no memory for request timelines (pop-in attribution off)");
    R.mocc_scratch = (ResMeshOccScratch *)oskshim_alloc(sizeof *R.mocc_scratch);
    R.initialized = 1;
    osk_res_load_tails();
    osk_res_load_atsolid();
    return OSK_OK;
}

void osk_res_shutdown(void) {
    if (!R.initialized) return;
    R.defer_gpu_explicit = 0;
    defer_gpu_flush();
    /* 1. cancel everything in flight; drain cancelled callbacks */
    for (u32 i = 0; i < R.cfg.max_resources; i++) {
        ResSlot *s = &R.slots[i];
        if (s->refcount == 0xFFFFFFFFu || !s->stream) continue;
        if (cancel_read(i)) {
            if (s->state == OSK_RES_QUEUED) s->state = OSK_RES_UNLOADED;
        } else if (s->state != OSK_RES_RESIDENT) {
            s->state = OSK_RES_EVICTING;
        }
    }
    for (int spin = 0; R.in_flight && spin < 100000; spin++) {
        osk_stream_pump(1000);
        if (R.in_flight) oskshim_sleep_us(100);
    }
    /* 2. destroy dependents before their textures, then everything else */
    R.defer_tail_count = 0;
    defer_gpu_flush();
    for (u32 pass = 0; pass < 2; pass++)
        for (u32 i = 0; i < R.cfg.max_resources; i++) {
            ResSlot *s = &R.slots[i];
            if (s->refcount == 0xFFFFFFFFu) continue;
            if (pass == 0 && s->type == OSK_RES_TEXTURE) continue;
            if (s->state == OSK_RES_RESIDENT) unload_resident(i);
            else if (s->state == OSK_RES_LOADING) {
                gpu_alloc_cancel(s->type, s->cookie);
                meta_free(s);
            }
        }
    defer_gpu_flush();
    oskshim_free(R.slots);
    oskshim_free(R.hash);
    oskshim_free(R.pending);
    oskshim_free(R.with_deps_bloom);
    oskshim_free(R.dep_edges);
    oskshim_free(R.tex_headers);
    oskshim_free(R.tex_hdr_free);
    oskshim_free(R.meta_mem);
    oskshim_free(R.tail_mem);
    oskshim_free(R.ls_mem);
    oskshim_free(R.at_mem);
    oskshim_free(R.mocc_scratch);
    oskshim_free(R.tl);
    memset(&R, 0, sizeof R);
}
