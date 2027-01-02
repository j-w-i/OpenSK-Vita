#include "core/frame.h"
#include "world/world.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <osk/hash.h>
#include <osk/landhide.h>
#include <osk/sunshade.h>
#include <osk/lightfix.h>
#include <osk/occluder.h>
#include <osk/occmesh.h>
#include <osk/pvs.h>
#include <osk/world.h>

#include "asset/asset_shim.h"
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#include "core/neon_cmp.h"
#define OSK_WORLD_NEON 1
#endif

#include "world/billboard.h"
#include "world/idle_motion.h"
#include "world/land_seams.h"
#include "world/cull.h"
#include "world/light_slots.h"
#include "world/lod_select.h"
#include "world/occ_async.h"
#include "world/occ_neon.h"
#include "world/occlusion.h"
#include "world/world_landscape.h"
#include "world/world_clouds.h"
#include "world/world_prop_int.h"
#include "world/world_sunmap.h"

#define NONE 0xFFFFFFFFu
#define OSK_WORLD_MAX_ROOMS 64 /* one bit each in a u64 (Skyrim.esm: at most 40 in a cell) */
#define OSK_WORLD_MAX_PORTALS 512
#define ROOM_NONE 0xFFu
#define RANGE_OUT 0xFFFFFFFFu
/* cell_reaches: how near a huge object has to come to the camera, in and out again; the smallest model drawn for it */
#define REACH_IN 2048.f
#define REACH_OUT 2560.f
#define REACH_MIN_R 400.f
/* range_in with this bit (and not RANGE_OUT): fading out since fade_clock value (low 31 bits) */
#define RANGE_FO_BIT 0x80000000u
#define FADE_MTX_MAX 512u /* T-S1: fading refs per build (more draw unscaled) */

enum { C_NONE = 0, C_QUEUED, C_READY, C_MISSING, C_DYING, C_PARSING };
enum { MODE_CLOSED = 0, MODE_EXTERIOR, MODE_INTERIOR };

#define CELL_BIG_MAX 12u
typedef struct CellSlot {
    u8 used;
    u8 cstate;
    s16 gx, gy;
    u32 entry;             /* world cell entry, NONE for interiors */
    u32 next_free;
    OskStreamId stream;
    u8 *payload;
    u32 payload_size;
    const OskCellRef *refs;
    u32 nren, n4;
    f32 *sx, *sy, *sz, *sr;
    u16 *ref_mesh, *ref_src;
    /* O1 static batches: SoA = [nunb unbatched | pad][batched | pad]; n4a = start of the batched segment */
    u16 *ref_batch;        /* per SoA entry: batch index, 0xFFFF = drawn individually */
    u32 nunb, n4a, nbatch;
    const OskCellBatch *batches;
    OskResMesh *batch_res, *batch_lod_res;
    u8 *batch_fallback;    /* 1 = batch mesh unavailable: its refs are drawn individually */
    OskResMesh *mesh_res;
    u32 *mesh_ready_frame; /* T-S1: W.frame + 1 when the mesh was first seen drawable (0 = not yet), fade-in */
    u32 *mesh_wait_frame;  /* T-S1: W.frame + 1 when a ref of the mesh was first visible but not drawable */
    u32 *mesh_wait_last;   /* T-S1: last W.frame + 1 it was seen visible + not drawable (a gap restarts the wait) */
    f32 *mesh_max_r;       /* max enabled ref sphere radius per mesh (structural preload & atomic LOD gate) */
    u32 mesh_count;
    u8 *soa;
    f32 bmin[3], bmax[3];
    OskResTerrain terrain;
    f32 tz_min, tz_max;
    /* R1: OSKX side table + public view */
    u8 *ext;
    u32 ext_size;
    u8 ext_reading;        /* the outstanding stream request is the OSKX read (OSKC already parsed) */
    u8 parsed;             /* C_PARSING: unpacked, the rest of the game hears of it in the next step */
    OskWorldCell info;
    /* R1: interior room/portal culling, ref -> room (0xFF = not in any room: always drawn) */
    u64 *ref_room;         /* nren sets of rooms (bit = room), parallel to the SoA (cell heap), NULL when unused */
    u64 *light_room;       /* light_count sets of rooms touched by each interior light sphere (cell heap) */
    u64 t_request;         /* T-R2: OSKC request time (cell settle metric) */
    u8 settled;
    u64 t_vis_loading;     /* T-P5: first build with the cell's box in view while its detail was wanted, not ready */
    u64 t_ready;           /* T-P5: cell_ready time */
    /* T-O1 occlusion: OSKO boxes of this cell (exterior, table matches the payload) and per source ref the
     * build_draws counter of the last build that drew it at full scale */
    u32 occ_first, occ_count;
    u32 *ref_stamp;        /* ref_count entries (inside soa) */
    u16 *mesh_occ;         /* T-NEON2 (occ_neon): mesh_count entries -> OskOccMeshEntry index, 0xFFFF = none */
    u32 *occ_hid;          /* T-CORE3 per SoA entry: (result id << 2) | hidden class of the last result that hid it; NULL = off */
    s32 occ_terr;          /* T-NEON2 (occ_neon): OskOccTerrainCell index, -1 = none */
    u32 *range_in;         /* T-FADERANGE per SoA entry: 0 = not judged yet, RANGE_OUT = beyond its fade range, 1 = in
                            * range (drawn at full size), RANGE_FO_BIT | fade_clock = fading out, else the W.fade_in_clock
                            * value (>= 2, 31 bits) its fade-in ramp started at */
    u32 ref_total;
    u32 fr_frame;          /* T-FADERANGE: W.frame of the last build that judged this cell's fade ranges (0 = never) */
    u32 *ref_look;         /* n4 entries (inside soa): OskDrawItem.snow | osk_world_shade_lookup << 8 of the ref; NULL = no ref of the cell has any */
    u16 *ref_emit;         /* n4 entries (inside soa): pre-resolved emittance curve index (0xFFFF = none); NULL = no unbatched emit */
    u32 pvs_gen, pvs_bit;  /* T-PVS: first bit of this cell's refs, valid while pvs_gen == PV.gen (bit NONE = no data) */
    u8 has_emit;           /* some unbatched ref is in the external-emittance table (world_emit.c) */
    u16 nstand, *stand;    /* stand-ins whose sphere is a guess (stand_ins) */
    u16 ntwin, *twin;      /* meshes whose plants look otherwise once they are picked (twins); their slots follow the table's: ref_mesh, mesh_res */
    u16 turn[4];           /* its refs with a part that turns by itself (idle_motion.h): that part's shadow moves */
    u8 nturn;
    u8 halo_done;          /* 1 = preload_halo found all large meshes & batches GPU-resident; re-verified periodically */
    /* T-W3: last build_draws that drew this cell's refs (0 = never); a cell drawn again after a gap scales in */
    u32 drawn_frame;
    u8 reentered;
    double lod_cov_time;    /* simulation time when drawn detail first became drawable */
    double lod_fade_time;   /* simulation time of lod_fade_frame (the .bto overlap window counts from it) */
    double lod_ready_time;  /* T-BLOTCH: simulation time when the cell was first ready and drawn */
    u32 lod_ready_frame;    /* T-BLOTCH: W.frame + 1 then (0 = not ready and drawn now) */
    u32 lod_fade_frame;     /* W.frame + 1 when structural meshes became drawable (atomic tree/obj cross-fade start) */
    u32 wm_gen;            /* T-INTROVIS: WM.gen of the last moved-ref scan of this cell (0 = not scanned) */
    u32 *phys_bits;        /* refs the physics moved (bit per OskCellRef index, cell heap; NULL = none so far) */
    u32 *prop_bits;        /* the same for props away from their placement (world_prop_anim.c) */
    u8 lod_object_cov;  /* object LOD suppression after the handoff delay; tree gate remains lod_cov */
    u8 lod_cov;            /* T-LODHOLE: drawn and every acquired mesh / batch drawable: hides this cell's object + tree LOD */
    u8 drawn;              /* T-FLICKER: full detail drawn (exterior): set inside the wanted squares, kept while inside the
                            * keep region (see cell_drawn_update) */
    u16 drawn_out;         /* 1 while continuously outside the wanted squares (since drawn_out_t) before retiring s->drawn */
    double drawn_out_t;    /* W.lod_sim_time it left the wanted squares */
    u8 drawn_far;          /* drawn only because a huge object of it reaches close to the camera (cell_reaches): its large models */
    u8 nbig;
    u16 big[CELL_BIG_MAX]; /* SoA entries of its largest objects */
} CellSlot;

typedef struct LodActive {
    u32 entry;
    OskResMesh mesh;
    u32 selected_frame;
    u32 prefetch_frame; /* last frame touched as a loading child of a held parent block (not drawn until split) */
    f32 *world;    /* T-L1: .btr (kind 0) vertices are local to the block's SW corner (osk/world.h): translation.
                    * A LodMtx slot: its address stays the same while the block is active (gfx keys LOD state by it) */
    OskLodCut cut; /* T-LODHOLE: hidden cells of a partly covered object block (valid when cut_on) */
    u16 cut_land;  /* terrain: its cells that are cut out (the others of cut.rows, at the edge of the real land, stay under it) */
    u8 cut_all;    /* every cell of it is covered: drawn for the edge only */
    u8 cut_on;     /* set by lod_emit for this frame's selection */
} LodActive;
/* A freed slot is not reused for two frames: the render thread may still be drawing the list that points to it. */
typedef struct LodMtx {
    f32 m[12];
    u32 freed; /* W.frame it was freed at */
    u32 used;
} LodMtx;
#define LOD_MTX_SPARE 512u /* a block freed this frame may still be drawn by the render thread: too few spares made the
                            * game wait for it in mid-frame when many blocks changed at once */

/* T-P4: worldspace indexes stay resident once read (the init world is read at init), and the index of every door
 * destination world is prefetched through osk_stream when a cell with that door becomes ready. A world change
 * during play (interior -> exterior, Tamriel <-> WhiterunWorld door) then does no synchronous card read on the game
 * thread. Only a teleport to a world never seen through a door still reads synchronously (counted by the P3
 * sync IO counters). */
#define WIDX_MAX 16
typedef struct WorldIdx {
    u64 key;
    u8 *mem;          /* NULL while pending */
    u32 size;
    OskStreamId sid;  /* pending prefetch */
    u8 *pend_buf;     /* its buffer (ours again after a successful cancel) */
} WorldIdx;

typedef struct WorldState {
    double lod_sim_time;
    double cart_way; /* how far the cart being drawn has driven: its wheels (0 for everything else) */
    f32 sim_dt;
    u32 fade_clock;         /* range fade-out clock: + min(dt / 2, 0.1) * 65536 per update (Skyrim's fade-out step) */
    u32 fade_in_clock;      /* range fade-in clock: + min(dt / fFadeInTime 1.2, 0.1) * 65536 per update */
    u32 dfade_clock;        /* T-S1 detail / LOD cross-fade clock: + min(dt / (fade_frames / 30 Hz), 0.1) * 65536 per update */
    u32 dfade_ring[512];    /* dfade_clock at each stamp (W.frame + 1) & 511: fade progress from a frame stamp, in time */
    f32 due_at[2];          /* exterior_due: camera xy of the last streaming update (reset on every open) */
    int initialized;
    WorldIdx widx[WIDX_MAX];
    u32 widx_count, widx_prefetched;
    int index_uncached, index_resident;
    OskWorldConfig cfg;
    int mode;
    /* index */
    u8 *index_mem;
    const OskWorldHeader *hdr;
    const OskWorldCellEntry *cells_idx;
    const OskWorldLodEntry *lods;
    u32 world_form;
    u32 terrain_world;
    s32 min_x, min_y, grid_w, grid_h;
    u32 *grid;       /* entry + 1 */
    u16 *entry_slot; /* slot + 1 */
    u64 *lod_hkeys;  /* O(1) open-addressing hash table for lod_find() (size = lod_hmask + 1) */
    u32 *lod_hvals;  /* entry + 1 (0 = empty) */
    u32 lod_hmask;
    f32 *lod_z;      /* 2 per entry */
    u32 *lod_active_idx; /* active + 1 */
    u8 *derived_mem;
    u32 interior_form;
    u32 interior_slot;
    /* cells */
    CellSlot *cells;
    u32 max_cells;
    u32 free_head;
    u32 cells_used;
    u32 cell_inflight;
    u8 *cell_heap_mem;
    OskShimHeap *cell_heap;
    u16 *scratch;
    /* lod */
    LodActive *lod_active;
    LodMtx *lod_mtx; /* max_lod_active + LOD_MTX_SPARE */
    u32 lod_mtx_next;
    u32 lod_active_count;
    s32 lod_root[4]; /* LOD quadtree root rect (cells, inclusive): the grid widened to every terrain/object LOD entry */
    s32 lod_near[4]; /* T-L1: loaded-cell rect (x0, y0, x1, y1, inclusive) that no LOD block above L4 may overlap */
    s32 loaded_rect[4]; /* exact inclusive cell rect of all W.cells[i].used slots */
    u8 loaded_rect_valid;
    s32 lod_cov_box[4]; /* tight inclusive rect of active W.cells with terrain/detail/object coverage (per lod_update) */
    int lod_cov_valid;
    /* frame */
    u32 frame;
    u32 lod_frame;          /* W.frame at the last lod_update: what it chose is drawn until the next one */
    u32 open_frame;         /* W.frame at the last osk_world_open* (fade grace) */
    u32 unseen;             /* frames since the last build that nobody was to see (osk_world_unseen): no gap in what is seen */
    f32 (*fade_mtx)[12];    /* T-S1: per-build scaled matrices of fading refs (this build's half of fade_mem) */
    f32 (*fade_mem)[12];    /* two halves: the render thread still reads the last build's while this one is written */
    u32 mtx_flip;
    u64 build_t[512];       /* T-P5: build_draws start time per stamp (W.frame + 1) & 511 (appear attribution) */
    u64 build_now;          /* T-P5: start time of the current build */
    u32 fade_mtx_count;
    u64 incomplete_t0;      /* wall clock start of the current incomplete streak */
    u32 incomplete_f0;
    f32 cam[3];
    f32 proj_scale;
    s32 cx, cy, px, py;
    f32 vel_s[2];           /* T-FLICKER: smoothed camera velocity (x, y) for the prediction square */
    f32 look_fwd[2];        /* smoothed horizontal camera gaze direction for predictive streaming */
    s32 gcx, gcy;           /* T-GRIDHYST: retained grid-centre cell (valid when grid_valid) */
    u8 grid_valid;
    OskFrustum frustum;
    OskWorldStats stats;
    /* R1 */
    OskWorldCellListener listener;
    void *listener_user;
    int portal_culling_off;
    /* interior rooms/portals (single interior cell) */
    u32 room_count, portal_count;
    int room_cull; /* the rooms are joined up, so they can hide each other */
    int room_vis_ok; /* 1 when room_visible holds a valid cull set for the current frame */
    u32 room_cache_frame;   /* W.frame + 1 of the last rooms_update traversal (0 = none) */
    f32 room_cache_in[19];  /* its camera + view-projection: a second call with the same inputs reuses the result */
    f32 room_volume[OSK_WORLD_MAX_ROOMS];
    u32 room_form[OSK_WORLD_MAX_ROOMS];
    f32 room_obb[OSK_WORLD_MAX_ROOMS][16]; /* centre[3], axis/len^2 x3 (9), half[3], pad */
    f32 room_aabb[OSK_WORLD_MAX_ROOMS][6];
    f32 room_v[OSK_WORLD_MAX_ROOMS][8][3]; /* padded OBB corners for screen-space scissor bounds */
    u8 portal_rooms[OSK_WORLD_MAX_PORTALS][2]; /* room index or 0xFF (outside / unknown) */
    u64 portal_from[OSK_WORLD_MAX_PORTALS][2]; /* bit = room the portal can be looked through from, per side */
    f32 portal_obb[OSK_WORLD_MAX_PORTALS][16];
    f32 portal_aabb[OSK_WORLD_MAX_PORTALS][6];
    f32 portal_v[OSK_WORLD_MAX_PORTALS][8][3]; /* padded portal OBB corners for 2D scissor narrowing */
    u64 room_links[OSK_WORLD_MAX_ROOMS]; /* XLRM: rooms that are one with this one (no portal between them) */
    u64 room_visible; /* bit = room */
    u64 room_full;    /* bit = visible room whose 2D portal scissor covers the full screen */
    f32 room_planes[OSK_WORLD_MAX_ROOMS][4][4]; /* inward world-space frustum planes of each scissored room */
    u32 shade_hour;   /* OSK_SUNSHADE_X: where the light is now */
    u8 (*sun_probe)(u32 key, const f32 p[3]); /* osk_world_set_sun_probe */
    u64 last_world_key; /* T-WORLD: last exterior world opened (drop_cache_on_switch) */
    /* Zero-cost Skyrim LE world parity state (updated once on cell enter / recenter / view setup) */
    OskWorldFadeCtxMults fade_ctx_mults;
    OskWorldFadeContext fade_ctx;
    f32 ctx_mult_obj, ctx_mult_item, ctx_mult_actor; /* pre-resolved active context multipliers */
    f32 cam_lod_scale;                               /* camera FOV LOD scale C (1 multiply in view setup) */
    f32 land_drop_amount;                            /* fLODLandDropAmount:LOD (230.0) */
    f32 land_lod_fade_secs;                          /* fLandLOFadeSeconds:Display (15.0) */
    f32 lod_origin_old[2], lod_origin_new[2];        /* smoothed horizontal grid-origin transition */
    f32 lod_origin_t;                                /* 0..1 transition progress (denominator 5 * fLandLOFadeSeconds) */
} WorldState;

typedef struct OccCand { /* T-O1: a visible ref whose emission waits for the occlusion test */
    const f32 *wm;
    OskResMesh m;
    f32 dist;
    u16 slot, i;
    const u8 *tint;        /* external emittance, NULL = none */
    u32 look;              /* as CellSlot.ref_look */
    u32 sv;                /* OskDrawItem.sun_verts */
    u8 fade;               /* 0 = opaque, 1..254 = screen-door dither fade-in */
} OccCand;
#define OCC_CAND_MAX 4096u

static struct {
    u8 *mem;
    const OskOccluderCell *cells;
    const OskOccluderBox *boxes;
    const OskOccluderContrib *contrib;
    u32 cell_count, box_count, contrib_count;
    int off;               /* osk_world_set_occlusion(0) */
    /* T-NEON2 (Plan #8, occ_neon.txt): conservative triangle + terrain occluder table (OSOM) */
    int neon_on;
    int neon_ready;
    u8 *nm_mem;
    const OskOccMeshEntry *nm_meshes;
    const f32 *nm_verts;
    const u16 *nm_tris;
    const OskOccTerrainCell *nm_terr;
    u32 nm_mesh_count, nm_vert_count, nm_tri_count, nm_terr_count;
    u32 build;             /* build_draws counter (ref stamps; never 0) */
    OccCand *cand;
    const f32 **dbg_world; /* measure mode: refs the test hid in the last build */
    u32 *dbg_mesh;
    u32 dbg_n;
} WO;

/* T-CORE3 (osk_world_set_occ_async): the occ_neon test on a thread of its own (world/occ_async.h). The game thread fills a
 * copy of what it is about to draw and never waits; the answer is used from the next frame on, until it is too old. */
static struct {
    u32 cores;             /* affinity wanted; 0 = off */
    OskOccAsync *buf;      /* the copy + the results, allocated when the occluder table loaded */
    int fill;              /* this build adds its objects to buf */
    u32 id;                /* last result taken over (0 = none usable) */
    u32 next_id, gen, buf_gen, age;
    int use;               /* the results hold for this build's camera */
    int use_edge;          /* ... also for objects that reached past the screen edge */
    f32 vp[16], cam[3];    /* camera of the result */
    f32 buf_vp[16], buf_cam[3], prev_cam[3];
    u32 *lod_hid;          /* same stamp as CellSlot.occ_hid, per LOD index entry */
    u32 lod_cap;
    u32 jobs, skipped, us_max, stall_frames; /* log line */
    int rest;        /* osk_world_set_occ_rest */
    u32 sent, delay; /* builds since the job went off; how many the last one took */
    u64 begun; u32 frame_us;
    u64 us_sum, hid_sum;
} OA;

static WorldState W;

/* T-INTROVIS: script-moved refs (osk_world_set_moved_refs), drawn at their moved transform (block at the end) */
static int wm_hidden(const OskCellRef *r);
static void wm_emit(const OskFrameView *v, OskDrawList *out);
static void wm_clear(void);
/* doors that stand open or swing (osk_world_set_doors, at the end too) */
static int dw_hidden(const OskCellRef *r);
static inline int ph_hidden(const CellSlot *s, u32 ri) { return s->phys_bits && (s->phys_bits[ri >> 5] >> (ri & 31u) & 1u); }
static void ph_emit(const OskFrameView *v, OskDrawList *out);
static void ph_clear(void);
/* props that move or stand moved (world_prop_anim.c) */
static inline int pr_hidden(const CellSlot *s, u32 ri) { return s->prop_bits && (s->prop_bits[ri >> 5] >> (ri & 31u) & 1u); }
static void pr_emit(const OskFrameView *v, OskDrawList *out);
static void clouds_emit(const OskFrameView *v, OskDrawList *out);
static void dw_emit(const OskFrameView *v, OskDrawList *out);
static void dw_clear(void);

/* ---------------- helpers ---------------- */
static inline s32 floor_div_cell(f32 v) { return (s32)floorf(v / OSK_CELL_SIZE); }
/* T-GRIDHYST: the cell of coordinate v, held at the retained grid centre c while v is within lim of that centre
 * cell's middle (lim <= 0: plain floor_div_cell). */
static inline s32 hyst_cell(f32 v, s32 c, f32 lim) {
    if (lim > 0.0f && fabsf(v - ((f32)c + 0.5f) * OSK_CELL_SIZE) < lim) return c;
    return floor_div_cell(v);
}

/* T-S1 fade progress (0..65536 = done) since the frame stamp `stamp` (W.frame + 1 when the fade began), measured on the
 * time clock dfade_clock rather than in frames: fade_frames is the length at 30 Hz, so at 20 fps a fade no longer
 * takes 50 % longer (and at 60 fps half as long). Older than the ring: done. */
static inline u32 dfade_progress(u32 stamp) {
    if (W.frame + 1u - stamp >= 511u) return 65536u;
    const u32 p = W.dfade_clock - W.dfade_ring[stamp & 511u];
    return p > 65536u ? 65536u : p;
}
/* fade parameter t in (0, 1] matching the frame-based (age + 1) / (fade_frames + 1) exactly at 30 Hz */
static inline f32 dfade_t(u32 p) {
    const f32 n = (f32)W.cfg.fade_frames;
    return ((f32)p * (1.0f / 65536.0f) * n + 1.0f) / (n + 1.0f);
}
static inline s32 align_down(s32 v, s32 a) { return v & ~(a - 1); }

static u32 grid_entry(s32 gx, s32 gy) {
    if (W.mode != MODE_EXTERIOR) return NONE;
    s32 x = gx - W.min_x, y = gy - W.min_y;
    if (x < 0 || y < 0 || x >= W.grid_w || y >= W.grid_h) return NONE;
    u32 e = W.grid[(u32)y * (u32)W.grid_w + (u32)x];
    return e ? e - 1 : NONE;
}

static u64 lod_key(u32 level, s32 bx, s32 by, u32 kind) {
    return ((u64)level << 40) | ((u64)(u16)(s16)bx << 24) | ((u64)(u16)(s16)by << 8) | (u64)kind;
}

static inline u32 lod_hash_slot(u64 k, u32 mask) {
    u64 h = k ^ (k >> 33);
    h *= 0xff51afd7ed558ccdULL;
    h ^= h >> 33;
    return (u32)h & mask;
}

static u32 lod_find(u32 level, s32 bx, s32 by, u32 kind) {
    const u32 mask = W.lod_hmask;
    if (!mask || !W.lod_hvals) return NONE;
    const u64 k = lod_key(level, bx, by, kind);
    u32 slot = lod_hash_slot(k, mask);
    for (;;) {
        const u32 v = W.lod_hvals[slot];
        if (!v) return NONE;
        if (W.lod_hkeys[slot] == k) return v - 1u;
        slot = (slot + 1u) & mask;
    }
}

static u64 make_sort_key(u32 pass, u32 shader, u32 material, f32 dist, const OskFrameView *v) {
    f32 range = v->z_far > v->z_near ? v->z_far - v->z_near : 1.0f;
    f32 t = (dist - v->z_near) / range;
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    u32 d = (u32)(t * 16777215.0f);
    if (pass == OSK_PASS_TRANSLUCENT) {
        /* strict back-to-front: depth only */
        d = 0xFFFFFFu - d;
        shader = 0;
        material = 0;
    }
    return ((u64)(pass & 0xFu) << OSK_SORT_PASS_SHIFT) | ((u64)(shader & 0x3Fu) << OSK_SORT_SHADER_SHIFT) |
           ((u64)(material & 0x3FFFFFFFu) << OSK_SORT_MATERIAL_SHIFT) | (u64)d;
}

/* ---------------- cell slots ---------------- */
static u32 slot_alloc(void) {
    if (W.free_head == NONE) return NONE;
    u32 idx = W.free_head;
    CellSlot *s = &W.cells[idx];
    W.free_head = s->next_free;
    memset(s, 0, sizeof *s);
    s->used = 1;
    s->entry = NONE;
    W.cells_used++;
    return idx;
}

static void slot_free(u32 idx) {
    CellSlot *s = &W.cells[idx];
    if (s->entry != NONE && W.entry_slot) W.entry_slot[s->entry] = 0;
    memset(s, 0, sizeof *s);
    s->next_free = W.free_head;
    W.free_head = idx;
    W.cells_used--;
}

static f32 cell_dist(s32 gx, s32 gy) {
    f32 dx = ((f32)gx + 0.5f) * OSK_CELL_SIZE - W.cam[0], dy = ((f32)gy + 0.5f) * OSK_CELL_SIZE - W.cam[1];
    return sqrtf(dx * dx + dy * dy);
}

/* T-RT: the draw list being submitted may point at this cell's matrices: the memory is freed after osk_render_sync
 * (osk_world_render_idle), at once without a render thread. */
static void *s_grave[1024];
static u32 s_grave_n;
void osk_world_render_idle(void) {
    for (u32 i = 0; i < s_grave_n; i++) oskshim_heap_free(W.cell_heap, s_grave[i]);
    s_grave_n = 0;
}
/* T-RTIDLE: GPU objects can only be made or freed while the render thread is idle (gfx waits for it). Doing that in the
 * middle of a frame made the game thread wait there and then run the rest of the frame with nothing in parallel: 214
 * frames of 20.5 ms per route run (HARDWARE hw20). The tree LOD blocks are updated after the frame's own wait instead. */
static u8 s_wl_due;
static u8 s_sv_due;
void osk_world_idle_update(void) {
    if (s_wl_due) {
        s_wl_due = 0;
        if (W.initialized && W.mode != MODE_CLOSED) wl_update(W.cam, W.frame);
    }
    if (s_sv_due) {
        s_sv_due = 0;
        if (W.initialized && W.mode != MODE_CLOSED)
            w_sunverts_update(W.mode == MODE_EXTERIOR ? W.world_form : 0, W.cam);
    }
}
static void cell_free(void *p) {
    if (!p) return;
    if (g_osk_render_sync) {
        if (s_grave_n == OSK_ARRAY_COUNT(s_grave)) {
            osk_render_sync();
            osk_world_render_idle();
        }
        s_grave[s_grave_n++] = p;
        return;
    }
    oskshim_heap_free(W.cell_heap, p);
}

static void free_detail_memory(CellSlot *s) {
    if (s->mesh_res) {
        for (u32 i = 0; i < s->mesh_count; i++)
            if (s->mesh_res[i]) osk_res_release(s->mesh_res[i]);
        for (u32 i = 0; i < s->nbatch; i++) {
            if (s->batch_res[i]) osk_res_release(s->batch_res[i]);
            if (s->batch_lod_res[i]) osk_res_release(s->batch_lod_res[i]);
        }
    }
    cell_free(s->soa);
    cell_free(s->payload);
    cell_free(s->ext);
    cell_free((u8 *)s->ref_room);
    cell_free((u8 *)s->light_room);
    cell_free((u8 *)s->phys_bits);
    cell_free((u8 *)s->prop_bits);
    s->phys_bits = s->prop_bits = NULL;
    s->soa = s->payload = s->ext = NULL;
    s->ref_room = NULL;
    s->light_room = NULL;
    s->ext_size = 0;
    s->ext_reading = s->parsed = 0;
    s->mesh_res = NULL;
    s->refs = NULL;
    s->nren = s->n4 = s->mesh_count = 0;
    s->nunb = s->n4a = s->nbatch = 0;
    s->batches = NULL;
    s->batch_res = s->batch_lod_res = NULL;
    s->batch_fallback = NULL;
    s->ref_batch = NULL;
    s->ref_look = NULL;
    s->ref_emit = NULL;
    s->has_emit = 0;
    s->halo_done = 0;
    s->ref_stamp = NULL;
    s->mesh_occ = NULL;
    s->occ_hid = NULL;
    s->occ_terr = -1;
    s->ref_total = s->occ_first = s->occ_count = 0;
    s->fr_frame = 0;
    memset(&s->info, 0, sizeof s->info);
}

/* Drawn refs: not markers, with a sphere; initially disabled ones only when an enable parent or a script may enable them
 * (W2: world_enable.c masks the disabled ones per frame). */
static inline int ref_renderable(const OskCellRef *r) {
    if ((r->flags & OSK_REFF_MARKER) || !(r->sphere[3] > 0)) return 0;
    /* Q3: with a quest state source, initially-disabled refs can be enabled by scripts (masked until then): by a property, or
     * the barricade of the siege of Solitude, which finds its other half through a linked reference */
    return !(r->flags & OSK_REFF_DISABLED) || (r->flags & OSK_REFF_ENABLE_PARENT) || we_has_state_fn();
}

static u64 shown_key(u64 key);
/* A batch whose meshes are missing / failed: acquire the individual meshes of its refs and draw them instead. */
static void batch_fallback(CellSlot *s, u32 b) {
    if (s->batch_fallback[b]) return;
    s->batch_fallback[b] = 1;
    W.stats.batch_fallbacks++;
    const OskCellHeader *h = (const OskCellHeader *)s->payload;
    const u64 *mesh_keys = (const u64 *)(s->payload + h->mesh_offset);
    for (u32 k = s->n4a; k < s->n4; k++) {
        if (s->ref_batch[k] != b) continue;
        u16 m = s->ref_mesh[k];
        if (m < s->mesh_count && !s->mesh_res[m] && shown_key(mesh_keys[m])) {
            f32 dx = s->sx[k] - W.cam[0], dy = s->sy[k] - W.cam[1], dz = s->sz[k] - W.cam[2];
            s->mesh_res[m] = osk_res_mesh_acquire(mesh_keys[m], osk_res_priority(sqrtf(dx * dx + dy * dy + dz * dz), s->sr[k], W.proj_scale, 1.0f));
        }
    }
}

/* Keeps the batch version(s) needed at camera distance `dist` acquired: the full mesh near, the LOD far, both inside
 * a +-15% band around lod_distance (no pop while the other version streams in). */
static void batch_select(CellSlot *s, u32 b, f32 dist) {
    const OskCellBatch *cb = &s->batches[b];
    int lod_ok = cb->lod_key && W.cfg.batch_lod_enabled;
    int need_full = !lod_ok || dist < cb->lod_distance * 1.15f;
    int need_lod = lod_ok && dist > cb->lod_distance * 0.85f;
    f32 p = osk_res_priority(dist, cb->sphere[3], W.proj_scale, 1.0f);
    if (need_full && !s->batch_res[b]) s->batch_res[b] = osk_res_mesh_acquire(cb->mesh_key, p);
    if (need_lod && !s->batch_lod_res[b]) s->batch_lod_res[b] = osk_res_mesh_acquire(cb->lod_key, p);
    /* release the unneeded version once the needed one is drawable */
    if (!need_full && s->batch_res[b] && osk_res_mesh_gpu(s->batch_lod_res[b])) {
        osk_res_release(s->batch_res[b]);
        s->batch_res[b] = 0;
    }
    if (!need_lod && s->batch_lod_res[b] && osk_res_mesh_gpu(s->batch_res[b])) {
        osk_res_release(s->batch_lod_res[b]);
        s->batch_lod_res[b] = 0;
    }
}

/* Stand-ins (world.h): the cell's tables get what they are. A model each has a place of its own in a longer copy of the
 * mesh table behind the payload, and behind that the references whose sphere is still a guess. */
static struct { OskWorldCellComesFn comes; OskWorldStandInFn what; OskWorldStandInBoundsFn bounds; void *user; } s_stand;
void osk_world_set_stand_in_fns(OskWorldCellComesFn comes, OskWorldStandInFn what, OskWorldStandInBoundsFn bounds, void *user) {
    s_stand.comes = comes, s_stand.what = what, s_stand.bounds = bounds, s_stand.user = user;
}
static void stand_ins(CellSlot *s) {
    s->nstand = 0;
    if (!s_stand.what) return;
    OskCellHeader *h = (OskCellHeader *)(void *)s->payload;
    OskCellRef *refs = (OskCellRef *)(void *)(s->payload + h->ref_offset);
    OskWorldStandIn si;
    u32 n = 0;
    if (h->ref_count > W.cfg.max_refs_per_cell) return;
    memset(W.scratch, 0, h->ref_count * sizeof *W.scratch);
    const u64 *had = (const u64 *)(const void *)(s->payload + h->mesh_offset);
    for (u32 i = 0; i < h->ref_count; i++) {
        if (!s_stand.what(s_stand.user, &refs[i], refs[i].mesh_index < h->mesh_count ? had[refs[i].mesh_index] : 0, &si)) continue;
        if (si.base && si.mesh) { W.scratch[i] = 1, n++; continue; }
        refs[i].mesh_index = 0xFFFFu, refs[i].sphere[3] = 0.f;
        refs[i].flags |= OSK_REFF_MARKER;
    }
    if (!n || h->mesh_count + n >= 0xFFFFu) return;
    const u32 keys = OSK_ALIGN_UP(s->payload_size, 16u), idx = keys + (h->mesh_count + n) * 8u, size = OSK_ALIGN_UP(idx + n * 2u, 16u);
    u8 *p = (u8 *)oskshim_heap_alloc(W.cell_heap, size);
    if (!p) return; /* no room: they are left out this time */
    memcpy(p, s->payload, s->payload_size);
    memcpy(p + keys, s->payload + h->mesh_offset, h->mesh_count * 8u);
    oskshim_heap_free(W.cell_heap, s->payload);
    s->payload = p, s->payload_size = size;
    h = (OskCellHeader *)(void *)p, refs = (OskCellRef *)(void *)(p + h->ref_offset);
    h->mesh_offset = keys;
    u64 *key = (u64 *)(void *)(p + keys);
    s->stand = (u16 *)(void *)(p + idx);
    for (u32 i = 0; i < h->ref_count && s->nstand < n; i++) {
        if (!W.scratch[i] || !s_stand.what(s_stand.user, &refs[i], refs[i].mesh_index < h->mesh_count ? key[refs[i].mesh_index] : 0, &si) || !si.base || !si.mesh) continue;
        const f32 k = refs[i].scale > 0.f ? refs[i].scale : 1.f;
        key[h->mesh_count] = si.mesh;
        refs[i].base_form_id = si.base;
        refs[i].mesh_index = (u16)h->mesh_count++;
        refs[i].flags = (u16)((refs[i].flags & ~(u32)OSK_REFF_MARKER) | OSK_REFF_SPHERE_ESTIMATED);
        memcpy(refs[i].sphere, refs[i].pos, 12);
        refs[i].sphere[3] = si.radius * k;
        s->stand[s->nstand++] = (u16)i;
    }
}
/* Their models have come in: how big they are, and where their middle is. */
static void stand_in_bounds(u32 idx) {
    CellSlot *s = &W.cells[idx];
    OskCellRef *refs = (OskCellRef *)(void *)(s->payload + ((const OskCellHeader *)s->payload)->ref_offset);
    for (u32 j = 0; j < s->nstand;) {
        const u16 i = s->stand[j];
        OskCellRef *r = &refs[i];
        f32 mn[3], mx[3], c[3], q = 0.f;
        if (r->mesh_index >= s->mesh_count || !s->mesh_res[r->mesh_index] || !osk_res_mesh_bounds(s->mesh_res[r->mesh_index], mn, mx)) { j++; continue; }
        for (int a = 0; a < 3; a++) c[a] = 0.5f * (mn[a] + mx[a]), q += (mx[a] - mn[a]) * (mx[a] - mn[a]) * 0.25f;
        for (int a = 0; a < 3; a++) r->sphere[a] = r->world[a * 4] * c[0] + r->world[a * 4 + 1] * c[1] + r->world[a * 4 + 2] * c[2] + r->world[a * 4 + 3];
        r->sphere[3] = sqrtf(q) * (r->scale > 0.f ? r->scale : 1.f);
        r->flags &= (u16)~OSK_REFF_SPHERE_ESTIMATED;
        for (u32 k = 0; k < s->nunb; k++)
            if (s->ref_src[k] == i) {
                s->sx[k] = r->sphere[0], s->sy[k] = r->sphere[1], s->sz[k] = r->sphere[2], s->sr[k] = r->sphere[3];
                break;
            }
        if (s_stand.bounds) s_stand.bounds(s_stand.user, idx + 1, i, r->sphere);
        s->stand[j] = s->stand[--s->nstand];
    }
}

/* Plants look otherwise once they are picked (osk/mesh.h OSK_PICKED_KEY). A mesh of the cell's that has such a look gets a
 * slot behind the table's, and the entries of picked plants name that one; it is read when the first one is picked. */
enum { TWINS_MAX = 64 };
static struct { OskWorldPickedFn picked; OskWorldPickedGenFn gen; void *user; u32 last, waits; } s_pick;
void osk_world_set_picked_fns(OskWorldPickedFn picked, OskWorldPickedGenFn gen, void *user) {
    s_pick.picked = picked, s_pick.gen = gen, s_pick.user = user, s_pick.last = 0, s_pick.waits = 1;
}
static u32 twins_find(const OskCellHeader *h, const OskCellRef *refs, const u64 *keys, u16 *out) {
    u32 n = 0;
    if (!s_pick.picked || h->mesh_count > W.cfg.max_refs_per_cell || h->mesh_count + TWINS_MAX >= 0xFFFFu) return 0;
    memset(W.scratch, 0, h->mesh_count * sizeof *W.scratch);
    for (u32 i = 0; i < h->ref_count && n < TWINS_MAX; i++) {
        const u32 m = refs[i].mesh_index;
        OskPak *pak;
        if (!(refs[i].flags & OSK_REFF_FLORA) || m >= h->mesh_count || W.scratch[m]) continue;
        W.scratch[m] = 1;
        if (keys[m] && osk_assets_find(keys[m] ^ OSK_PICKED_KEY, &pak)) out[n++] = (u16)m;
    }
    return n;
}
static u32 twin_slot(const CellSlot *s, const OskCellRef *r) { /* what the plant is drawn with now */
    if (!(r->flags & OSK_REFF_FLORA)) return r->mesh_index;
    for (u32 j = 0; j < s->ntwin; j++)
        if (s->twin[j] == r->mesh_index) return s_pick.picked && s_pick.picked(s_pick.user, r->form_id) ? s->mesh_count - s->ntwin + j : r->mesh_index;
    return r->mesh_index;
}
/* A model only the editor shows: the marker where a gargoyle waits is its statue once more, in plain red (Dawnguard). Its shape
 * has not the name by which the converter leaves such ones out. */
static u64 shown_key(u64 key) {
    static u64 marker;
    if (!marker) marker = osk_path_key("meshes/dlc01/furniture/invisible/gargoyleambushmarker01.nif");
    return key == marker ? 0u : key;
}
static u64 slot_key(const CellSlot *s, u32 m) {
    const u64 *keys = (const u64 *)(s->payload + ((const OskCellHeader *)s->payload)->mesh_offset);
    const u32 own = s->mesh_count - s->ntwin;
    return m < own ? shown_key(keys[m]) : m < s->mesh_count ? keys[s->twin[m - own]] ^ OSK_PICKED_KEY : 0;
}
/* Something was picked, or has grown again: a plant changes once its other look is there. */
static void twins_update(void) {
    if (!s_pick.gen) return;
    const u32 g = s_pick.gen(s_pick.user);
    if (g == s_pick.last && !s_pick.waits) return;
    s_pick.last = g, s_pick.waits = 0;
    for (u32 c = 0; c < W.max_cells; c++) {
        CellSlot *s = &W.cells[c];
        if (!s->used || s->cstate != C_READY || !s->ntwin) continue;
        for (u32 k = 0; k < s->nunb; k++) {
            const u32 m = twin_slot(s, &s->refs[s->ref_src[k]]);
            if (m == s->ref_mesh[k]) continue;
            if (!s->mesh_res[m]) s->mesh_res[m] = osk_res_mesh_acquire(slot_key(s, m), 1.0f);
            osk_res_touch(s->mesh_res[m], 1.0f);
            if (osk_res_mesh_gpu(s->mesh_res[m])) s->ref_mesh[k] = (u16)m;
            else if (osk_res_state(s->mesh_res[m]) != OSK_RES_FAILED) s_pick.waits = 1;
        }
    }
}

static int idle_motion_on(void);
static int parse_cell(u32 idx) {
    CellSlot *s = &W.cells[idx];
    const OskCellHeader *h = (const OskCellHeader *)s->payload;
    u32 size = s->payload_size;
    if (size < sizeof *h || h->magic != OSK_CELL_MAGIC || h->version != OSK_WORLD_VERSION ||
        (u64)h->ref_offset + (u64)h->ref_count * sizeof(OskCellRef) > size ||
        (u64)h->mesh_offset + (u64)h->mesh_count * sizeof(u64) > size || (h->mesh_offset & 7u) || (h->ref_offset & 3u)) {
        OSK_LOGE("world: bad cell payload (%d,%d)", s->gx, s->gy);
        return 0;
    }
    if (s_stand.comes) s_stand.comes(s_stand.user, h, (const OskCellRef *)(s->payload + h->ref_offset));
    stand_ins(s);
    h = (const OskCellHeader *)s->payload, size = s->payload_size;
    const OskCellRef *refs = (const OskCellRef *)(s->payload + h->ref_offset);
    const u64 *mesh_keys = (const u64 *)(s->payload + h->mesh_offset);
    u16 twin[TWINS_MAX];
    const u32 ntwin = twins_find(h, refs, mesh_keys, twin), nmesh = h->mesh_count + ntwin;
    /* O1 static batches (osk/world.h v1.4): validated table, else the cell is drawn ref by ref */
    const OskCellBatchTable *bt = NULL;
    u32 nbatch = 0;
    if (W.mode == MODE_EXTERIOR && W.cfg.batches_enabled && h->ref_count <= W.cfg.max_refs_per_cell) {
        u32 toff = osk_cell_batch_table_offset(h);
        if (toff && !(toff & 15u) && (u64)toff + sizeof(OskCellBatchTable) <= size) {
            bt = (const OskCellBatchTable *)(s->payload + toff);
            if (bt->magic == OSK_CELL_BATCH_MAGIC && bt->batch_count && bt->batch_count <= 0xFFFEu &&
                (u64)toff + sizeof *bt + (u64)bt->batch_count * sizeof(OskCellBatch) <= size && !(bt->ref_offset & 1u) &&
                (u64)bt->ref_offset + (u64)bt->ref_count * 2 <= size) {
                nbatch = bt->batch_count;
            } else {
                W.stats.batch_failures++;
                bt = NULL;
            }
        }
    }
    const OskCellBatch *batches = nbatch ? (const OskCellBatch *)(bt + 1) : NULL;
    /* source ref -> batch (W.scratch is free during parsing; ref_count <= max_refs_per_cell checked above) */
    u16 *src_batch = W.scratch;
    if (nbatch) {
        const u16 *list = (const u16 *)(s->payload + bt->ref_offset);
        for (u32 i = 0; i < h->ref_count; i++) src_batch[i] = 0xFFFFu;
        for (u32 b = 0; b < nbatch; b++) {
            const OskCellBatch *cb = &batches[b];
            if ((u64)cb->ref_first + cb->ref_count > bt->ref_count) continue; /* bad batch: its refs stay individual */
            for (u32 j = 0; j < cb->ref_count; j++) {
                u16 ri = list[cb->ref_first + j];
                if (ri < h->ref_count && (refs[ri].flags & OSK_REFF_BATCHED)) src_batch[ri] = (u16)b;
            }
        }
    }
#define REF_RENDERABLE(r) ((r)->mesh_index < h->mesh_count && ref_renderable(r))
    u32 nren = 0, nbat = 0;
    int want_look = 0; /* some ref of the cell carries projected snow or stands in the shade */
    int want_emit = 0; /* some unbatched ref is in the external-emittance table (pre-resolved into s->ref_emit) */
    const int snow_on = osk_world_snow_count() != 0;
    const int emit_on = osk_world_emit_count() || osk_world_cloud_count();
    for (u32 i = 0; i < h->ref_count; i++) {
        const OskCellRef *r = &refs[i];
        if (!REF_RENDERABLE(r)) continue;
        nren++;
        if (!want_look) want_look = (snow_on && osk_world_snow_lookup(r->base_form_id)) || osk_world_shade_lookup(r->form_id);
        const int is_bat = nbatch && src_batch[i] != 0xFFFFu;
        nbat += is_bat;
        if (!want_emit && emit_on && !is_bat) want_emit = osk_world_emit_ref_curve(r->form_id, r->base_form_id, r->flags) >= 0;
    }
    if (nren > W.cfg.max_refs_per_cell) {
        OSK_LOGW("world: cell (%d,%d) has %u renderable refs, clamped to %u", s->gx, s->gy, nren,
                 W.cfg.max_refs_per_cell);
        nren = W.cfg.max_refs_per_cell;
    }
    if (nbat > nren) nbat = nren;
    /* SoA layout: [unbatched refs | pad to 4][batched refs | pad to 4]. Without batches the second segment is empty. */
    u32 nunb = nren - nbat;
    u32 n4a = OSK_ALIGN_UP(nunb, 4u);
    u32 n4 = n4a + OSK_ALIGN_UP(nbat, 4u);
    size_t bytes = (size_t)n4 * 4 * sizeof(f32) + (size_t)n4 * 3 * sizeof(u16) + 16 + nmesh * sizeof(OskResMesh) +
                   4 * nmesh * sizeof(u32) + (size_t)nbatch * (2 * sizeof(OskResMesh) + 1) + 16 +
                   (size_t)h->ref_count * sizeof(u32) + 4 + (size_t)n4 * sizeof(u32);
    /* T-NEON2 occ_neon: the mesh -> occluder map covers both exteriors and interiors (runtime mesh_occ fills gaps). */
    int want_occ = (W.mode == MODE_EXTERIOR || W.mode == MODE_INTERIOR) && WO.nm_mesh_count;
    if (want_occ) bytes += (size_t)nmesh * sizeof(u16) + 4;
    bytes += (size_t)ntwin * sizeof(u16) + 2;
    const u32 nhid = (W.mode == MODE_EXTERIOR || W.mode == MODE_INTERIOR) && OA.buf ? n4 : 0u; /* T-CORE3 */
    bytes += (size_t)nhid * sizeof(u32);
    if (want_look) bytes += (size_t)n4 * sizeof(u32) + 4;
    if (want_emit) bytes += (size_t)n4 * sizeof(u16) + 2;
    u8 *soa = (u8 *)oskshim_heap_alloc(W.cell_heap, bytes ? bytes : 16);
    if (!soa) {
        W.stats.cell_heap_stalls++;
        return -1;
    }
    s->soa = soa;
    s->sx = (f32 *)soa;
    s->sy = s->sx + n4;
    s->sz = s->sy + n4;
    s->sr = s->sz + n4;
    s->ref_mesh = (u16 *)(s->sr + n4);
    s->ref_src = s->ref_mesh + n4;
    s->ref_batch = s->ref_src + n4;
    s->mesh_res = (OskResMesh *)OSK_ALIGN_UP((uintptr_t)(s->ref_batch + n4), (uintptr_t)8);
    s->mesh_ready_frame = (u32 *)(s->mesh_res + nmesh);
    s->mesh_wait_frame = s->mesh_ready_frame + nmesh;
    s->mesh_wait_last = s->mesh_wait_frame + nmesh;
    s->mesh_max_r = (f32 *)(void *)(s->mesh_wait_last + nmesh);
    s->batch_res = (OskResMesh *)(s->mesh_max_r + nmesh);
    s->batch_lod_res = s->batch_res + nbatch;
    s->batch_fallback = (u8 *)(s->batch_lod_res + nbatch);
    s->ref_stamp = (u32 *)OSK_ALIGN_UP((uintptr_t)(s->batch_fallback + nbatch), (uintptr_t)4);
    s->ref_total = h->ref_count;
    memset(s->ref_stamp, 0, (size_t)h->ref_count * sizeof(u32));
    s->range_in = s->ref_stamp + h->ref_count;
    s->pvs_gen = 0;
    memset(s->range_in, 0, (size_t)n4 * sizeof(u32));
    s->occ_hid = nhid ? s->range_in + n4 : NULL;
    if (nhid) memset(s->occ_hid, 0, (size_t)nhid * sizeof(u32));
    s->mesh_occ = want_occ ? (u16 *)(s->range_in + n4 + nhid) : NULL;
    s->ref_look = want_look ? (u32 *)OSK_ALIGN_UP((uintptr_t)((u16 *)(s->range_in + n4 + nhid) + (want_occ ? nmesh : 0u)), (uintptr_t)4) : NULL;
    if (want_look) memset(s->ref_look, 0, (size_t)n4 * sizeof(u32));
    {
        uintptr_t tail = want_look ? (uintptr_t)(s->ref_look + n4)
                                   : (uintptr_t)((u16 *)(s->range_in + n4 + nhid) + (want_occ ? nmesh : 0u));
        s->ref_emit = want_emit ? (u16 *)OSK_ALIGN_UP(tail, (uintptr_t)2) : NULL;
        if (want_emit) memset(s->ref_emit, 0xFF, (size_t)n4 * sizeof(u16)), tail = (uintptr_t)(s->ref_emit + n4);
        s->twin = (u16 *)OSK_ALIGN_UP(tail, (uintptr_t)2), s->ntwin = (u16)ntwin;
        memcpy(s->twin, twin, ntwin * sizeof *twin);
    }
    s->halo_done = 0;
    s->occ_terr = -1;
    if (want_occ) {
        for (u32 m = 0; m < nmesh; m++) s->mesh_occ[m] = 0xFFFFu;
        for (u32 m = 0; m < h->mesh_count; m++) {
            u64 mk = mesh_keys[m];
            if (!mk) continue;
            u32 lo = 0, hi = WO.nm_mesh_count;
            while (lo < hi) {
                u32 mid = (lo + hi) >> 1;
                if (WO.nm_meshes[mid].mesh_key < mk) lo = mid + 1;
                else hi = mid;
            }
            if (lo < WO.nm_mesh_count && WO.nm_meshes[lo].mesh_key == mk) s->mesh_occ[m] = (u16)lo;
        }
    }
    if (W.mode == MODE_EXTERIOR && WO.nm_terr_count) {
        u32 tw = W.terrain_world ? W.terrain_world : W.world_form;
        u32 lo = 0, hi = WO.nm_terr_count;
        while (lo < hi) {
            u32 mid = (lo + hi) >> 1;
            const OskOccTerrainCell *tc = &WO.nm_terr[mid];
            if (tc->world_form_id < tw || (tc->world_form_id == tw && tc->grid_y < s->gy) ||
                (tc->world_form_id == tw && tc->grid_y == s->gy && tc->grid_x < s->gx))
                lo = mid + 1;
            else
                hi = mid;
        }
        if (lo < WO.nm_terr_count && WO.nm_terr[lo].world_form_id == tw && WO.nm_terr[lo].grid_x == s->gx &&
            WO.nm_terr[lo].grid_y == s->gy)
            s->occ_terr = (s32)lo;
    }
    s->mesh_count = nmesh;
    s->refs = refs;
    s->batches = batches;
    s->nbatch = nbatch;
    memset(s->mesh_res, 0, (5u * nmesh + 2u * nbatch) * sizeof(OskResMesh)); /* + ready/wait/max_r */
    memset(s->batch_fallback, 0, nbatch);
    u32 ka = 0, kb = n4a;
    s->nturn = 0;
    for (u32 i = 0; i < h->ref_count && ka + (kb - n4a) < nren; i++) {
        const OskCellRef *r = &refs[i];
        if (!REF_RENDERABLE(r)) continue;
        u16 b = nbatch ? src_batch[i] : 0xFFFFu;
        u32 k;
        if (b != 0xFFFFu) {
            if (kb - n4a >= nbat) continue;
            k = kb++;
        } else {
            if (ka >= nunb) continue;
            k = ka++;
            if (s->nturn < OSK_ARRAY_COUNT(s->turn) && idle_motion_on() && osk_idle_rotor(mesh_keys[r->mesh_index]))
                s->turn[s->nturn++] = (u16)i;
        }
        s->sx[k] = r->sphere[0];
        s->sy[k] = r->sphere[1];
        s->sz[k] = r->sphere[2];
        s->sr[k] = r->sphere[3];
        const OskIdleHawk *hawk = b == 0xFFFFu ? osk_idle_hawk(mesh_keys[r->mesh_index]) : NULL;
        if (hawk) { /* seen wherever on its round it is */
            f32 all[4];
            osk_idle_hawk_sphere(hawk, r->world, r->scale > 0.f ? r->scale : 1.f, all);
            s->sx[k] = all[0], s->sy[k] = all[1], s->sz[k] = all[2], s->sr[k] = all[3];
        }
        s->ref_mesh[k] = (u16)(b == 0xFFFFu && ntwin ? twin_slot(s, r) : r->mesh_index);
        s->ref_src[k] = (u16)i;
        s->ref_batch[k] = b;
        if (want_look) s->ref_look[k] = (u32)(osk_world_snow_lookup(r->base_form_id) | osk_world_shade_lookup(r->form_id) << 8);
    }
#undef REF_RENDERABLE
    for (u32 k = 0; k < n4; k++) {
        if ((k >= ka && k < n4a) || k >= kb) {
            s->sx[k] = s->sy[k] = s->sz[k] = 0;
            s->sr[k] = OSK_CULL_PAD_RADIUS;
            s->ref_mesh[k] = 0;
            s->ref_src[k] = 0;
            s->ref_batch[k] = 0xFFFFu;
        }
    }
    s->nren = ka + (kb - n4a);
    s->nunb = ka;
    s->n4a = n4a;
    s->n4 = n4;
    /* acquire each mesh used by an unbatched ref with the max projected-size priority over its refs (meshes of batched
     * refs are only acquired if their batch fails, see batch_fallback) */
    f32 *best = (f32 *)(void *)s->mesh_wait_last; /* not in use yet; cleared again below */
    for (u32 m = 0; m < nmesh; m++) best[m] = -1.0f;
    for (u32 j = 0; j < ka; j++) {
        f32 dx = s->sx[j] - W.cam[0], dy = s->sy[j] - W.cam[1], dz = s->sz[j] - W.cam[2];
        f32 p = osk_res_priority(sqrtf(dx * dx + dy * dy + dz * dz), s->sr[j], W.proj_scale, 1.0f);
        u16 mi = s->ref_mesh[j];
        if (p > best[mi]) best[mi] = p;
        if (!(refs[s->ref_src[j]].flags & (OSK_REFF_DISABLED | OSK_REFF_ENABLE_PARENT)) && s->sr[j] > s->mesh_max_r[mi])
            s->mesh_max_r[mi] = s->sr[j];
    }
    s->nbig = 0;
    for (u32 j = 0; j < ka; j++) { /* the ones that can reach over a whole cell (cell_reaches) */
        if (s->sr[j] < OSK_CELL_SIZE - REACH_OUT) continue;
        u32 k = s->nbig;
        if (k < CELL_BIG_MAX) s->nbig++;
        else {
            k = 0;
            for (u32 b = 1; b < CELL_BIG_MAX; b++)
                if (s->sr[s->big[b]] < s->sr[s->big[k]]) k = b;
            if (s->sr[j] <= s->sr[s->big[k]]) continue;
        }
        s->big[k] = (u16)j;
    }
    for (u32 m = 0; m < nmesh; m++)
        if (best[m] >= 0 && slot_key(s, m)) s->mesh_res[m] = osk_res_mesh_acquire(slot_key(s, m), best[m]);
    memset(best, 0, nmesh * sizeof(f32));
    for (u32 b = 0; b < nbatch; b++) {
        const OskCellBatch *cb = &batches[b];
        f32 dx = cb->sphere[0] - W.cam[0], dy = cb->sphere[1] - W.cam[1], dz = cb->sphere[2] - W.cam[2];
        f32 d = sqrtf(dx * dx + dy * dy + dz * dz);
        (void)d;
        if (!cb->mesh_key) batch_fallback(s, b);
        else batch_select(s, b, d);
    }
    s->has_emit = 0;
    if (emit_on) { /* external emittance: pre-resolve curve index for unbatched refs, count batched */
        for (u32 j = 0; j < s->nren; j++) {
            u32 k = j < ka ? j : n4a + (j - ka);
            s32 ci = osk_world_emit_ref_curve(refs[s->ref_src[k]].form_id, refs[s->ref_src[k]].base_form_id, refs[s->ref_src[k]].flags);
            if (ci < 0) continue;
            if (k < n4a) {
                s->has_emit = 1;
                if (s->ref_emit) s->ref_emit[k] = (u16)ci;
            } else {
                W.stats.emit_batched++;
            }
        }
    }
    memcpy(s->bmin, h->bounds_min, sizeof s->bmin);
    memcpy(s->bmax, h->bounds_max, sizeof s->bmax);
    if (!(s->bmin[0] <= s->bmax[0] && s->bmin[1] <= s->bmax[1] && s->bmin[2] <= s->bmax[2])) {
        s->bmin[0] = s->bmin[1] = s->bmin[2] = 1e30f;
        s->bmax[0] = s->bmax[1] = s->bmax[2] = -1e30f;
        for (u32 j = 0; j < n4; j++) {
            if (s->sr[j] < 0) continue; /* padding */
            f32 c[3] = {s->sx[j], s->sy[j], s->sz[j]};
            for (int a = 0; a < 3; a++) {
                if (c[a] - s->sr[j] < s->bmin[a]) s->bmin[a] = c[a] - s->sr[j];
                if (c[a] + s->sr[j] > s->bmax[a]) s->bmax[a] = c[a] + s->sr[j];
            }
        }
    }
    /* T-O1: occluder boxes of this cell when the OSKO table was built from this exact payload */
    s->occ_first = s->occ_count = 0;
    if (W.mode == MODE_EXTERIOR && WO.cell_count) {
        u32 lo = 0, hi = WO.cell_count;
        while (lo < hi) {
            u32 mid = (lo + hi) >> 1;
            if (WO.cells[mid].cell_form_id < h->form_id) lo = mid + 1;
            else hi = mid;
        }
        if (lo < WO.cell_count && WO.cells[lo].cell_form_id == h->form_id) {
            const OskOccluderCell *oc = &WO.cells[lo];
            if (oc->cell_src_size == size && oc->ref_count == h->ref_count) {
                s->occ_first = oc->first_box;
                s->occ_count = oc->box_count;
            } else {
                W.stats.occ_stale_cells++;
            }
        }
    }
    return 1;
}

static u64 cell_key(const CellSlot *s);
static void build_rooms(u32 idx);

/* Bounds-checks an OSKX payload against its cell (offsets, counts, alignment). */
static int ext_valid(const CellSlot *s) {
    const OskCellExtHeader *x = (const OskCellExtHeader *)s->ext;
    u32 n = s->ext_size;
    if (!x || n < sizeof *x || x->magic != OSK_CELLX_MAGIC || x->version != OSK_CELLX_VERSION) return 0;
    if (x->cell_key != cell_key(s)) return 0;
#define SEC_OK(cnt, off, sz, al) ((cnt) == 0 || (((off) & ((al) - 1)) == 0 && (u64)(off) + (u64)(cnt) * (sz) <= n))
    return SEC_OK(x->door_count, x->door_offset, sizeof(OskDoorLink), 8) &&
           SEC_OK(x->light_count, x->light_offset, sizeof(OskCellLightExt), 4) &&
           SEC_OK(x->prim_count, x->prim_offset, sizeof(OskCellPrim), 4) &&
           SEC_OK(x->list_count, x->list_offset, sizeof(u32), 4);
#undef SEC_OK
}

/* ---------------- lights.osk (osk/lightfix.h) ---------------- */
static struct {
    OskLightFixHeader *mem;
    const OskLightFixEntry *e;
    u16 *level; /* each light's brightness, 65535 = full (flicker) */
    u32 n;
} LF;

static void light_fix_load(void) {
    OskPak *pak;
    const OskPakEntry *e = osk_assets_find(osk_synth_key(OSK_ASSET_RAW, OSK_LIGHTFIX_MAGIC, 0, 0), &pak);
    if (LF.mem || !e || e->size < sizeof(OskLightFixHeader) || (e->flags & OSK_PAK_F_LZ4)) return;
    OskLightFixHeader *h = (OskLightFixHeader *)oskshim_alloc(e->size);
    if (!h) return;
    if (osk_pak_read_sync(pak, e, 0, h, e->size) != (s64)e->size || h->magic != OSK_LIGHTFIX_MAGIC ||
        h->version != OSK_LIGHTFIX_VERSION || h->entry_size != sizeof(OskLightFixEntry) ||
        (u64)sizeof *h + (u64)h->count * sizeof(OskLightFixEntry) > e->size) {
        OSK_LOGW("world: lights.osk unreadable");
        oskshim_free(h);
        return;
    }
    LF.level = (u16 *)oskshim_alloc(h->count ? (size_t)h->count * sizeof(u16) : sizeof(u16));
    if (!LF.level) {
        oskshim_free(h);
        return;
    }
    memset(LF.level, 0xFF, (size_t)h->count * sizeof(u16));
    LF.mem = h;
    LF.e = (const OskLightFixEntry *)(h + 1);
    LF.n = h->count;
    OSK_LOGI("world: radius and brightness of %u lights", (unsigned)LF.n);
}

static const OskLightFixEntry *light_fix_find(u32 form) {
    u32 lo = 0, hi = LF.n;
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        if (LF.e[mid].form_id < form) lo = mid + 1; else hi = mid;
    }
    return lo < LF.n && LF.e[lo].form_id == form ? &LF.e[lo] : NULL;
}

static void light_fix_apply(OskCellLight *l, u32 count) {
    for (u32 i = 0; LF.n && i < count; i++) {
        const OskLightFixEntry *e = light_fix_find(l[i].form_id);
        if (e) l[i].radius = e->radius, l[i].fade = e->fade;
    }
}

/* Fires and candles, as measured in the real game (its light constants of two street fires of strength 1, every frame for
 * half a minute, and an inn's candles and hearth; sums of sines): a light takes 0.26..0.6 of its flicker strength off its brightness, in two
 * waves, 1.15 and 4.8 a second for a LIGH period value of 1 (17 s and 4 s for the street fires' 0.05), each at its own phase. Only lights within 1024 units of the player do it
 * (fFlickeringLightDistance); a farther one keeps the brightness it had, full if the player never came near. Here a light
 * takes a second to reach the waves, where the real one jumps. */
#define FLICKER_DIST 1024.f
static f32 light_flicker(const OskLightFixEntry *e, f32 dist) {
    u16 *st = &LF.level[e - LF.e];
    if (dist < FLICKER_DIST) {
        u32 h = e->form_id * 2654435761u;
        h = (h ^ (h >> 15)) * 2246822519u;
        const f32 ph = (f32)(h & 0xFFFFu) * (6.2831853f / 65536.f), ph2 = (f32)(h >> 16) * (6.2831853f / 65536.f);
        const f32 t = (f32)(W.frame & 0x3FFFFu) * (1.f / 60.f) * e->rate;
        f32 strength = e->flicker < 1.f ? e->flicker : 1.f;
        f32 want = 1.f - strength * (0.426f - 0.088f * sinf(7.2f * t + ph) - 0.094f * sinf(30.4f * t + ph2));
        f32 d = want * 65535.f - (f32)*st;
        if (d > 6000.f) d = 600.f;
        if (d < -6000.f) d = -600.f;
        *st = (u16)((f32)*st + d);
    }
    return (f32)*st * (1.f / 65535.f);
}

/* A placed light is a ref like any other: initially disabled, switched by its enable parent or by a script (hearths of
 * empty houses, siege and festival fires). Its REFR may also name an external emittance (XEMI: every street fire of Whiterun and
 * Solitude), whose colour of the hour multiplies the light's. Such lights get a spare bit of their LIGH flags, so the
 * per-frame light list looks these up for them only. */
#define LIGHT_LOOKUP 0x10u

static u32 light_ref(const OskWorldCell *c, u32 form) { /* refs are sorted by form id */
    u32 lo = 0, hi = c->ref_count;
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        if (c->refs[mid].form_id < form) lo = mid + 1; else hi = mid;
    }
    return lo < c->ref_count && c->refs[lo].form_id == form ? lo : 0xFFFFFFFFu;
}

static void light_state_mark(const OskWorldCell *c, OskCellLight *l, u32 count) {
    for (u32 i = 0; i < count; i++) {
        u32 r = light_ref(c, l[i].form_id);
        l[i].color[3] &= (u8)~LIGHT_LOOKUP;
        if ((r != 0xFFFFFFFFu &&
             (c->refs[r].flags & (OSK_REFF_DISABLED | OSK_REFF_ENABLE_PARENT | OSK_REFF_PERSISTENT) || we_ref_candidate(&c->refs[r]))) ||
            osk_world_emit_light(l[i].form_id))
            l[i].color[3] |= LIGHT_LOOKUP;
    }
}

static void fill_info(u32 idx) {
    CellSlot *s = &W.cells[idx];
    OskWorldCell *c = &s->info;
    const OskCellHeader *h = (const OskCellHeader *)s->payload;
    memset(c, 0, sizeof *c);
    c->id = idx + 1;
    c->form_id = h->form_id;
    c->interior = W.mode == MODE_INTERIOR;
    c->grid_x = c->interior ? 0 : s->gx;
    c->grid_y = c->interior ? 0 : s->gy;
    c->hdr = h;
    c->refs = (const OskCellRef *)(s->payload + h->ref_offset);
    c->ref_count = h->ref_count;
    c->mesh_keys = (const u64 *)(s->payload + h->mesh_offset);
    c->mesh_count = h->mesh_count;
    if (h->light_count && !(h->light_offset & 3u) &&
        (u64)h->light_offset + (u64)h->light_count * sizeof(OskCellLight) <= s->payload_size) {
        c->lights = (const OskCellLight *)(s->payload + h->light_offset);
        c->light_count = h->light_count;
        light_fix_apply((OskCellLight *)(void *)(s->payload + h->light_offset), h->light_count);
        light_state_mark(c, (OskCellLight *)(void *)(s->payload + h->light_offset), h->light_count);
    }
    if (s->ext) {
        const OskCellExtHeader *x = (const OskCellExtHeader *)s->ext;
        c->ext = x;
        c->doors = x->door_count ? (const OskDoorLink *)(s->ext + x->door_offset) : NULL;
        c->door_count = x->door_count;
        if (x->light_count && x->light_count == c->light_count)
            c->light_ext = (const OskCellLightExt *)(s->ext + x->light_offset);
        c->prims = x->prim_count ? (const OskCellPrim *)(s->ext + x->prim_offset) : NULL;
        c->prim_count = x->prim_count;
        c->links = x->list_count ? (const u32 *)(s->ext + x->list_offset) : NULL;
        c->link_count = x->list_count;
    }
}

static void widx_prefetch_doors(const OskWorldCell *c);

static void cell_ready(u32 idx) {
    CellSlot *s = &W.cells[idx];
    s->cstate = C_READY;
    s->wm_gen = 0;
    W.stats.cell_loads++;
    s->t_ready = oskshim_time_us();
    if (s->t_vis_loading) { /* T-P5: the cell was in view while nothing of it could draw */
        u64 us = s->t_ready - s->t_vis_loading;
        W.stats.cell_late_events++;
        W.stats.cell_late_us_sum += us;
        if (us > W.stats.cell_late_us_max) W.stats.cell_late_us_max = (u32)(us > 0xFFFFFFFFu ? 0xFFFFFFFFu : us);
    }
    fill_info(idx);
    widx_prefetch_doors(&s->info); /* T-P4 */
    we_cell_event(idx + 1, &s->info, 1, s->payload_size);
    if (W.mode == MODE_INTERIOR) build_rooms(idx);
    wp_cell_event(&s->info, 1);
    if (W.listener) W.listener(W.listener_user, OSK_WORLD_CELL_READY, &s->info);
    /* w_sunmap_fill_heights reads only static WO.nm_terr, so cell loads never change the sunmap heightfield. */
}

/* Frees whatever a queued (not yet ready) cell holds: the raw OSKC payload, or after parsing also the SoA,
 * mesh references and the OSKX buffer. */
static void drop_partial(CellSlot *s) {
    if (s->soa) {
        free_detail_memory(s);
    } else {
        oskshim_heap_free(W.cell_heap, s->payload);
        oskshim_heap_free(W.cell_heap, s->ext);
        s->payload = s->ext = NULL;
        s->ext_reading = 0;
    }
}

static void on_cell_read(void *user, OskStreamId id, OskResult result, void *dst, u32 size);

static void finish_cell_read(u32 idx, int split) {
    CellSlot *s = &W.cells[idx];
    s->cstate = C_QUEUED;
    if (s->parsed) {
        s->parsed = 0;
        cell_ready(idx);
        return;
    }
    if (s->ext_reading) {
        s->ext_reading = 0;
        if (!ext_valid(s)) {
            OSK_LOGW("world: bad OSKX for cell %08x", ((const OskCellHeader *)s->payload)->form_id);
            W.stats.ext_failures++;
            oskshim_heap_free(W.cell_heap, s->ext);
            s->ext = NULL;
            s->ext_size = 0;
        }
        cell_ready(idx);
        return;
    }
    int r = parse_cell(idx);
    if (r != 1) {
        drop_partial(s);
        s->cstate = r < 0 ? C_NONE : C_MISSING; /* heap full: retry later */
        return;
    }
    const OskCellHeader *h = (const OskCellHeader *)s->payload;
    if ((h->flags & OSK_CELLF_HAS_EXT) || W.mode == MODE_INTERIOR) {
        u64 ck = cell_key(s);
        OskPak *pak;
        const OskPakEntry *e =
            osk_assets_find(osk_synth_key(OSK_ASSET_RECORDS, OSK_CELLX_KIND, (u32)ck, (u32)(ck >> 32)), &pak);
        if (e && e->type == OSK_ASSET_RECORDS && e->size >= sizeof(OskCellExtHeader)) {
            u8 *buf = (u8 *)oskshim_heap_alloc(W.cell_heap, e->size);
            OskStreamId xid = 0;
            if (buf)
                xid = osk_stream_request_entry(pak, e, 0, buf, e->size, W.cfg.cell_stream_priority + 200000u,
                                               on_cell_read, (void *)(uintptr_t)idx);
            if (!xid) { /* heap or request pool full: retry the whole cell later */
                oskshim_heap_free(W.cell_heap, buf);
                W.stats.cell_heap_stalls += buf == NULL;
                drop_partial(s);
                s->cstate = C_NONE;
                return;
            }
            s->ext = buf;
            s->ext_size = e->size;
            s->ext_reading = 1;
            s->stream = xid;
            W.cell_inflight++;
            return; /* stays C_QUEUED until the side table arrives */
        }
        if (h->flags & OSK_CELLF_HAS_EXT) W.stats.ext_failures++;
    }
    if (split) s->parsed = 1, s->cstate = C_PARSING;
    else cell_ready(idx);
}

/* The cells that were read since the last frame. Near a border up to seven arrive at once, and each costs the Vita
 * milliseconds twice: to unpack it, and for the rest of the game to go through what lies in it. In play one of the two is
 * done per frame, the cell closest to the camera first; they come from the ring outside the drawn cells, so nothing is seen
 * later for it. Interiors and loading screens take everything at once. */
static int s_cells_hurry, s_cells_came; /* (one was taken in this frame: none is let go in it) */
void osk_world_cells_hurry(int on) { s_cells_hurry = on; }

static void cells_take_in(void) {
    const int all = s_cells_hurry || W.mode != MODE_EXTERIOR;
    u32 next = NONE;
    f32 near2 = 0.f;
    s_cells_came = 0;
    for (u32 i = 0; i < W.max_cells; i++) {
        const CellSlot *s = &W.cells[i];
        if (!s->used || s->cstate != C_PARSING) continue;
        if (all) {
            finish_cell_read(i, 0);
            continue;
        }
        const f32 dx = ((f32)s->gx + 0.5f) * OSK_CELL_SIZE - W.cam[0], dy = ((f32)s->gy + 0.5f) * OSK_CELL_SIZE - W.cam[1];
        const f32 d2 = dx * dx + dy * dy;
        if (next == NONE || d2 < near2) next = i, near2 = d2;
    }
    if (next != NONE) finish_cell_read(next, 1), s_cells_came = 1;
}

static void on_cell_read(void *user, OskStreamId id, OskResult result, void *dst, u32 size) {
    u32 idx = (u32)(uintptr_t)user;
    CellSlot *s = &W.cells[idx];
    W.cell_inflight--;
    s->stream = 0;
    (void)id;
    (void)dst;
    (void)size;
    if (s->cstate == C_DYING || result != OSK_OK) {
        drop_partial(s);
        s->cstate = (s->cstate == C_DYING || result == OSK_STREAM_CANCELLED) ? C_NONE : C_MISSING;
        return;
    }
    /* T-RTIDLE: when the render thread is active, osk_stream_pump() runs post-sync past vblank; deferring CPU-only
     * parse_cell()/cell_ready() (~1.0..1.6 ms) to the start of the next osk_world_update() runs it ~0.2 ms later in
     * parallel with Core 1 rendering (0-frame latency, zero post-sync jitter). */
    if (g_osk_render_sync) {
        s->cstate = C_PARSING;
        return;
    }
    finish_cell_read(idx, 0);
}

static u64 cell_key(const CellSlot *s) {
    if (W.mode == MODE_INTERIOR) return osk_synth_key(OSK_ASSET_CELL, 0, W.interior_form, 0);
    return osk_synth_key(OSK_ASSET_CELL, W.world_form, (u32)(s32)s->gx, (u32)(s32)s->gy);
}

static int request_detail(u32 idx, f32 prio) {
    CellSlot *s = &W.cells[idx];
    OskPak *pak;
    const OskPakEntry *e = osk_assets_find(cell_key(s), &pak);
    if (!e || e->type != OSK_ASSET_CELL) {
        s->cstate = C_MISSING;
        return 0;
    }
    u8 *buf = (u8 *)oskshim_heap_alloc(W.cell_heap, e->size);
    if (!buf) {
        W.stats.cell_heap_stalls++;
        return 0;
    }
    f32 p = prio < 0 ? 0 : prio;
    OskStreamId id = osk_stream_request_entry(pak, e, 0, buf, e->size, W.cfg.cell_stream_priority + (u32)p,
                                              on_cell_read, (void *)(uintptr_t)idx);
    if (!id) {
        oskshim_heap_free(W.cell_heap, buf);
        return 0;
    }
    s->payload = buf;
    s->payload_size = e->size;
    s->stream = id;
    s->cstate = C_QUEUED;
    s->t_request = oskshim_time_us();
    s->settled = 0;
    s->lod_cov = s->lod_object_cov = 0;
    s->lod_ready_frame = 0;
    W.cell_inflight++;
    return 1;
}

static void unload_detail(u32 idx) {
    CellSlot *s = &W.cells[idx];
    s->t_vis_loading = 0;
    switch (s->cstate) {
    case C_QUEUED:
        if (osk_stream_cancel(s->stream) == 1) {
            drop_partial(s);
            s->stream = 0;
            s->cstate = C_NONE;
            W.cell_inflight--;
        } else {
            s->cstate = C_DYING;
        }
        break;
    case C_READY:
        W.stats.cell_unload_unsettled += !s->settled;
        if (W.listener) W.listener(W.listener_user, OSK_WORLD_CELL_UNLOADING, &s->info);
        wp_cell_event(&s->info, 0);
        we_cell_event(idx + 1, &s->info, 0, 0);
        free_detail_memory(s);
        s->cstate = C_NONE;
        W.stats.cell_unloads++;
        break;
    case C_PARSING:
        drop_partial(s);
        s->cstate = C_NONE;
        break;
    case C_MISSING: s->cstate = C_NONE; break;
    default: break;
    }
}

/* ---------------- LOD ---------------- */
/* T-L1: world matrix of a LOD block. Kind 0 (.btr) vertices are local to the block's SW corner; kind 1 (.bto) are
 * already in world space (identity). */
static void lod_block_world(const OskWorldLodEntry *le, f32 w[12]) {
    memset(w, 0, 12 * sizeof(f32));
    w[0] = w[5] = w[10] = 1.0f;
    if (le->kind == 0) {
        w[3] = (f32)le->grid_x * OSK_CELL_SIZE;
        w[7] = (f32)le->grid_y * OSK_CELL_SIZE;
    }
}

typedef struct Rect { s32 x0, y0, x1, y1; } Rect;
static int cell_detail_drawn(const CellSlot *s);

/* T-LODHOLE: the exterior cell (x, y) hides its tree LOD (world_landscape.c). lod_cell_hide 0 = the pre-T-LODHOLE
 * test (any ready cell, also hysteresis-ring cells that are not drawn and cells whose meshes still stream). */
int w_cell_hides_lod(s32 x, s32 y) {
    if (!W.initialized || W.mode != MODE_EXTERIOR) return 0;
    u32 e = grid_entry(x, y);
    if (e == NONE || !W.entry_slot[e]) return 0;
    const CellSlot *s = &W.cells[W.entry_slot[e] - 1];
    return W.cfg.lod_cell_hide ? s->lod_cov : s->cstate == C_READY;
}

u8 w_cell_lod_fade(s32 x, s32 y) {
    if (!W.initialized || W.mode != MODE_EXTERIOR) return 0;
    u32 e = grid_entry(x, y);
    if (e == NONE || !W.entry_slot[e]) return 0;
    const CellSlot *s = &W.cells[W.entry_slot[e] - 1];
    if (W.cfg.lod_cell_hide ? s->lod_cov : (s->cstate == C_READY)) return 255u;
    if (W.cfg.fade_frames && s->lod_fade_frame && W.frame - W.open_frame >= W.cfg.fade_grace_frames) {
        const u32 p = dfade_progress(s->lod_fade_frame);
        if (p < 65536u) {
            f32 t = dfade_t(p);
            f32 k = (1.0f - t) * (1.0f - t); /* exact complement of incoming ease-out 1-(1-t)^2! */
            u32 a = (u32)(k * 253.0f + 1.5f);
            if (a > 254u) a = 254u;
            return (u8)a;
        }
        return 255u; /* never snap back to solid 0 once atomic fade-out completes */
    }
    return 0;
}

/* Whether a cell's own land is drawn (also where there is none to draw). */
static int cell_land_drawn(s32 x, s32 y) {
    const u32 e = grid_entry(x, y);
    if (e == NONE) return 0;
    if (!(W.cells_idx[e].flags & OSK_CELLF_HAS_TERRAIN)) return 1;
    if (!W.entry_slot[e]) return 0;
    const CellSlot *s = &W.cells[W.entry_slot[e] - 1];
    return s->terrain && osk_res_terrain_gpu(s->terrain);
}

/* The distant land's edges do not meet the real land's: its shape is simpler, and the sky showed through slits between
 * them. So a covered cell with a neighbour that is not covered keeps its distant land too, a little deeper (the
 * renderer's depth bias). Returns the cells of an L4 block without any such neighbour. */
static u32 land_inner(u32 mask, s32 bx, s32 by) {
    u32 in = 0;
    for (u32 k = 0; k < 16; k++) {
        if (!(mask >> k & 1u)) continue;
        int all = 1;
        for (s32 dy = -1; dy <= 1 && all; dy++)
            for (s32 dx = -1; dx <= 1 && all; dx++) all = cell_land_drawn(bx + (s32)(k & 3u) + dx, by + (s32)(k >> 2) + dy);
        if (all) in |= 1u << k;
    }
    return in;
}

/* Returns 0 = block visible, 1 = hidden (fully replaced), 2 = partly covered (objects, lod_cell_hide 1: *mask = the
 * covered cells, bit (y - by) * 4 + (x - bx), level 4 only). Uses W.lod_cov_box,
 * so blocks outside the loaded-cell rect resolve in O(1) instead of scanning up to 32x32 grid entries per block. */
static u32 lod_block_cover(u32 level, s32 bx, s32 by, u32 kind, u32 *mask) {
    int any_detail = 0;
    u32 m = 0, ncov = 0;
    *mask = 0;
    /* T-L1: only cells inside the grid can be loaded (loop clipped to it, so L16/L32 blocks are cheap). Terrain: a block
     * reaching outside the grid has cells without real terrain, so it is never fully replaced (it used to be hidden,
     * leaving a hole, e.g. the L4 row y -16..-14 below the region edge y -13). */
    s32 x0 = bx > W.min_x ? bx : W.min_x, y0 = by > W.min_y ? by : W.min_y;
    s32 x1 = bx + (s32)level < W.min_x + W.grid_w ? bx + (s32)level : W.min_x + W.grid_w;
    s32 y1 = by + (s32)level < W.min_y + W.grid_h ? by + (s32)level : W.min_y + W.grid_h;
    if (x0 >= x1 || y0 >= y1) return 0;
    s32 ix0 = x0, iy0 = y0, ix1 = x1, iy1 = y1;
    if (!W.lod_cov_valid) {
        ix1 = ix0;
    } else {
        if (W.lod_cov_box[0] > ix0) ix0 = W.lod_cov_box[0];
        if (W.lod_cov_box[1] > iy0) iy0 = W.lod_cov_box[1];
        if (W.lod_cov_box[2] + 1 < ix1) ix1 = W.lod_cov_box[2] + 1;
        if (W.lod_cov_box[3] + 1 < iy1) iy1 = W.lod_cov_box[3] + 1;
    }
    if (ix0 >= ix1 || iy0 >= iy1) return 0u;
    for (s32 y = iy0; y < iy1; y++)
        for (s32 x = ix0; x < ix1; x++) {
            u32 e = grid_entry(x, y);
            if (e == NONE || !W.entry_slot[e]) continue;
            const CellSlot *s = &W.cells[W.entry_slot[e] - 1];
            if (kind == 0) {
                if (!(W.cells_idx[e].flags & OSK_CELLF_HAS_TERRAIN)) continue;
                if (s->terrain && osk_res_terrain_gpu(s->terrain)) {
                    ncov++;
                    if (level == 4) m |= 1u << ((u32)(y - by) * 4u + (u32)(x - bx));
                }
            } else {
                if (!W.cfg.lod_cell_hide && s->cstate == C_READY && cell_detail_drawn(s)) any_detail = 1;
                if (!W.cfg.lod_cell_hide ? s->lod_cov : s->lod_object_cov) { /* lod_cov is kept in every mode (hole metric) */
                    ncov++;
                    if (level == 4) m |= 1u << ((u32)(y - by) * 4u + (u32)(x - bx));
                }
            }
        }
    if (kind == 0) {
        if (level == 4) *mask = m;
        /* Fully replaced: every one of its cells has its own ground. A walled city's world has ground for a few of its cells
         * only; the rest is seen in the distant land (#200: a hole in the marsh below Solitude, 438 blocks in 13 worlds). */
        if (ncov == level * level) return 1u;
        /* Partially covered L4 terrain LOD block: cut out cells already drawn by full-detail terrain
         * (via lod_cell_mask or lodmsn_cut_v/f) -> eliminates terrain-to-LOD overlap & Z-fighting seams! */
        if (level == 4 && ncov && W.cfg.lod_cell_hide) {
            *mask = m;
            return 2u;
        }
        return 0u;
    }
    /* pre-T-LODHOLE: the whole object block hidden as soon as any of its cells shows full-detail refs; its cells
     * without drawable full detail are holes (stat lod_hole_cells) */
    if (!W.cfg.lod_cell_hide) {
        if (any_detail) W.stats.lod_hole_cells += level * level - ncov;
        return any_detail ? 1u : 0u;
    }
    if (!ncov) return 0;
    if (ncov == level * level) return 1; /* every cell of the block (all inside the grid) covers its part */
    /* partly covered: L4 only (T-L1 lod_near keeps L8+ blocks off every resident cell); anything else is drawn whole
     * (doubled, never a hole) */
    *mask = level == 4 ? m : 0u;
    return 2;
}

static f32 *lod_mtx_take(void) {
    const u32 n = W.cfg.max_lod_active + LOD_MTX_SPARE;
    for (int pass = 0; pass < 2; pass++) {
        for (u32 k = 0; k < n; k++) {
            LodMtx *x = &W.lod_mtx[W.lod_mtx_next];
            W.lod_mtx_next = W.lod_mtx_next + 1u < n ? W.lod_mtx_next + 1u : 0u;
            if (x->used || (!pass && x->freed && W.frame - x->freed < 2u)) continue;
            x->used = 1;
            return x->m;
        }
        osk_render_sync(); /* every spare slot was freed just now */
    }
    return W.lod_mtx[0].m; /* not reached: more slots than active blocks */
}

static LodActive *lod_ensure_active(u32 e, u32 level, f32 dist_cells, f32 prio_mult) {
    u32 a = W.lod_active_idx[e];
    if (!a) {
        if (W.lod_active_count >= W.cfg.max_lod_active) return NULL;
        f32 prio = osk_res_priority(dist_cells * OSK_CELL_SIZE, (f32)level * OSK_CELL_SIZE * 0.7f, W.proj_scale, prio_mult);
        OskResMesh m = osk_res_mesh_acquire(W.lods[e].mesh_key, prio);
        if (!m) return NULL;
        LodActive *la = &W.lod_active[W.lod_active_count++];
        la->entry = e;
        la->mesh = m;
        la->selected_frame = ~0u;
        la->prefetch_frame = 0;
        la->world = lod_mtx_take();
        la->cut_on = 0;
        lod_block_world(&W.lods[e], la->world);
        a = W.lod_active_count;
        W.lod_active_idx[e] = a;
    }
    return &W.lod_active[a - 1];
}

/* Seamless parent-hold LOD split: while a currently resident parent block (L8/L16/L32) wants to split into its 4
 * children, prefetch all existing children in parallel and keep drawing the parent until every child is GPU-drawable
 * (or fully covered by loaded cells / failed). Eliminates bright sky flashes through distant mountains during travel. */
/* 1 when any loaded cell inside block (level, bx, by) already draws its real terrain or covers its object LOD. Only the
 * loaded-cell rect (W.lod_near) can hold such cells, so the scan is that small intersection, not level^2 cells. */
static int lod_block_any_covered(u32 level, s32 bx, s32 by) {
    s32 x0 = bx > W.lod_near[0] ? bx : W.lod_near[0], y0 = by > W.lod_near[1] ? by : W.lod_near[1];
    s32 x1 = bx + (s32)level - 1 < W.lod_near[2] ? bx + (s32)level - 1 : W.lod_near[2];
    s32 y1 = by + (s32)level - 1 < W.lod_near[3] ? by + (s32)level - 1 : W.lod_near[3];
    for (s32 y = y0; y <= y1; y++)
        for (s32 x = x0; x <= x1; x++) {
            u32 e = grid_entry(x, y);
            if (e == NONE || !W.entry_slot[e]) continue;
            const CellSlot *s = &W.cells[W.entry_slot[e] - 1];
            if ((W.cells_idx[e].flags & OSK_CELLF_HAS_TERRAIN) && s->terrain && osk_res_terrain_gpu(s->terrain)) return 1;
            if (!W.cfg.lod_cell_hide ? (s->cstate == C_READY && cell_detail_drawn(s)) : s->lod_object_cov) return 1;
        }
    return 0;
}

static int lod_split_ready(void *user, u32 level, s32 bx, s32 by, f32 dist_cells) {
    (void)user;
    /* An L8+ parent cannot be cut per cell (lod_block_cover: L4 only), so holding it whole over loaded cells drew it
     * through their buildings and terrain (Z-fighting): split at once, the children stream in like on a cold start. */
    if (level > 4u && lod_block_any_covered(level, bx, by)) return 1;
    int parent_drawable = 0;
    for (u32 kind = 0; kind < 2; kind++) {
        u32 pe = lod_find(level, bx, by, kind);
        if (pe == NONE) continue;
        u32 pa = W.lod_active_idx[pe];
        if (pa && osk_res_mesh_gpu(W.lod_active[pa - 1].mesh)) {
            parent_drawable = 1;
            break;
        }
    }
    if (!parent_drawable) return 1; /* cold boot / teleport: stream target leaf directly instead of stalling on parent */
    const u32 clvl = level / 2;
    const s32 h = (s32)clvl;
    int all_ready = 1;
    for (u32 c = 0; c < 4; c++) {
        const s32 cx = bx + (c & 1u ? h : 0);
        const s32 cy = by + (c & 2u ? h : 0);
        for (u32 kind = 0; kind < 2; kind++) {
            u32 ce = lod_find(clvl, cx, cy, kind);
            if (ce == NONE) continue;
            u32 mask = 0;
            if (lod_block_cover(clvl, cx, cy, kind, &mask) == 1) continue; /* already replaced by real cells */
            LodActive *la = lod_ensure_active(ce, clvl, dist_cells, 0.75f);
            if (!la) {
                all_ready = 0;
                continue;
            }
            la->prefetch_frame = W.frame;
            if (osk_res_mesh_gpu(la->mesh) || osk_res_state(la->mesh) == OSK_RES_FAILED) continue;
            f32 prio = osk_res_priority(dist_cells * OSK_CELL_SIZE, (f32)clvl * OSK_CELL_SIZE * 0.7f, W.proj_scale, 0.75f);
            osk_res_touch_ahead(la->mesh, prio);
            all_ready = 0;
        }
    }
    return all_ready;
}

static void lod_emit_kind(u32 level, s32 bx, s32 by, f32 dist_cells, u32 kind_mask) {
    const f32 prio_mult = dist_cells > 16.0f ? 0.25f : 0.5f;
    for (u32 kind = 0; kind < 2; kind++) {
        if (!(kind_mask & (1u << kind))) continue;
        u32 e = lod_find(level, bx, by, kind);
        if (e == NONE) continue;
        u32 mask;
        u32 cov = lod_block_cover(level, bx, by, kind, &mask);
        u32 land = mask;
        const u8 all = cov == 1;
        if (kind == 0 && level == 4 && mask && W.cfg.lod_cell_hide == 1) {
            land = land_inner(mask, bx, by);
            if (cov == 1 && land != mask) cov = 2;
        }
        if (cov == 1) {
            W.stats.lod_hidden++;
            continue;
        }
        W.stats.lod_selected++;
        W.stats.lod_partial += cov == 2;
        LodActive *la = lod_ensure_active(e, level, dist_cells, prio_mult);
        if (!la) continue;
        la->selected_frame = W.frame;
        /* T-LODHOLE mode 1: cut the covered cells out of a partly covered block (mode 2 = drawn whole, A/B control) */
        la->cut_on = (u8)(cov == 2 && mask && (W.cfg.lod_cell_hide == 1 || W.cfg.lod_cell_hide == 3));
        if (la->cut_on) {
            la->cut.origin[0] = (f32)bx * OSK_CELL_SIZE;
            la->cut.origin[1] = (f32)by * OSK_CELL_SIZE;
            la->cut.inv_cell = 1.0f / OSK_CELL_SIZE;
            la->cut.cells = 4.0f;
            la->cut_land = (u16)land;
            la->cut_all = all;
            for (u32 r = 0; r < 4; r++) la->cut.rows[r] = (f32)((mask >> (r * 4u)) & 0xFu);
        }
    }
}

static int lod_has(void *user, u32 level, s32 x, s32 y, u32 kind) {
    (void)user;
    return lod_find(level, x, y, kind) != NONE;
}

static void lod_emit_cb(void *user, u32 level, s32 x, s32 y, f32 dist_cells) {
    (void)user;
    lod_emit_kind(level, x, y, dist_cells, 3u);
}

static void lod_emit_obj_cb(void *user, u32 level, s32 x, s32 y, f32 dist_cells) {
    (void)user;
    lod_emit_kind(level, x, y, dist_cells, 2u);
}

static void lod_release(u32 i) {
    LodActive *la = &W.lod_active[i];
    LodMtx *x = (LodMtx *)la->world; /* m is its first member */
    x->used = 0;
    x->freed = W.frame ? W.frame : 1u;
    osk_res_release(la->mesh);
    W.lod_active_idx[la->entry] = 0;
    W.lod_active[i] = W.lod_active[--W.lod_active_count];
    if (i < W.lod_active_count) W.lod_active_idx[W.lod_active[i].entry] = i + 1;
}

static void lod_update(void) {
    W.stats.lod_selected = W.stats.lod_hidden = W.stats.lod_partial = W.stats.lod_hole_cells = 0;
    W.lod_frame = W.frame;
    if (!W.cfg.lod_enabled || W.mode != MODE_EXTERIOR || !W.hdr->lod_count) return;
    /* Compute tight bounding box of all resident cells that can cover terrain or object LOD -> O(1) lod_block_cover. */
    W.lod_cov_valid = 0;
    for (u32 i = 0; i < W.max_cells; i++) {
        const CellSlot *s = &W.cells[i];
        if (!s->used) continue;
        if (!((s->terrain && osk_res_terrain_gpu(s->terrain)) || s->cstate == C_READY || s->lod_cov || s->lod_object_cov))
            continue;
        if (!W.lod_cov_valid) {
            W.lod_cov_box[0] = W.lod_cov_box[2] = s->gx;
            W.lod_cov_box[1] = W.lod_cov_box[3] = s->gy;
            W.lod_cov_valid = 1;
        } else {
            if (s->gx < W.lod_cov_box[0]) W.lod_cov_box[0] = s->gx;
            if (s->gy < W.lod_cov_box[1]) W.lod_cov_box[1] = s->gy;
            if (s->gx > W.lod_cov_box[2]) W.lod_cov_box[2] = s->gx;
            if (s->gy > W.lod_cov_box[3]) W.lod_cov_box[3] = s->gy;
        }
    }
    OskLodSelect sel;
    memset(&sel, 0, sizeof sel);
    sel.cam_x = W.cam[0] / OSK_CELL_SIZE;
    sel.cam_y = W.cam[1] / OSK_CELL_SIZE;
    memcpy(sel.switch_cells, W.cfg.lod_switch_cells, sizeof sel.switch_cells);
    sel.obj_radius_cells = W.cfg.lod_obj_radius_cells;
    sel.near_x0 = W.lod_near[0], sel.near_y0 = W.lod_near[1], sel.near_x1 = W.lod_near[2], sel.near_y1 = W.lod_near[3];
    sel.has = lod_has;
    sel.split_ready = lod_split_ready;
    sel.emit = lod_emit_cb;
    sel.emit_obj = W.cfg.lod_obj_radius_cells > 0.0f ? lod_emit_obj_cb : NULL;
    /* roots: the L32 blocks over the converted grid, or (lod_radius_cells > 0) every L32 block closer than that */
    f32 rad = W.cfg.lod_radius_cells;
    s32 x0, y0, x1, y1;
    if (rad > 0.0f) {
        x0 = align_down((s32)floorf(sel.cam_x - rad), 32), y0 = align_down((s32)floorf(sel.cam_y - rad), 32);
        x1 = (s32)ceilf(sel.cam_x + rad), y1 = (s32)ceilf(sel.cam_y + rad);
    } else {
        x0 = align_down(W.lod_root[0], 32), y0 = align_down(W.lod_root[1], 32);
        x1 = W.lod_root[2], y1 = W.lod_root[3];
    }
    for (s32 by = y0; by <= y1; by += 32)
        for (s32 bx = x0; bx <= x1; bx += 32)
            if (!(rad > 0.0f) || osk_lod_block_dist(sel.cam_x, sel.cam_y, bx, by, 32) < rad)
                osk_lod_select_block(&sel, 32, bx, by);
    for (u32 i = 0; i < W.lod_active_count;) {
        u32 sf = W.lod_active[i].selected_frame == ~0u ? 0u : W.lod_active[i].selected_frame;
        u32 last = sf > W.lod_active[i].prefetch_frame ? sf : W.lod_active[i].prefetch_frame;
        if (W.frame - last > W.cfg.lod_linger_frames) lod_release(i);
        else i++;
    }
}

/* ---------------- update ---------------- */
static inline int in_rect(const Rect *r, s32 x, s32 y) { return x >= r->x0 && x <= r->x1 && y >= r->y0 && y <= r->y1; }
static Rect square(s32 cx, s32 cy, s32 rad) { Rect r = {cx - rad, cy - rad, cx + rad, cy + rad}; return r; }
static Rect terrain_rect(s32 cx, s32 cy, s32 rad) {
    Rect r = square(cx, cy, rad);
    if (W.cfg.lod_align_terrain) {
        r.x0 = align_down(r.x0, 4);
        r.y0 = align_down(r.y0, 4);
        r.x1 = align_down(r.x1, 4) + 3;
        r.y1 = align_down(r.y1, 4) + 3;
    }
    return r;
}

static Rect rect_union(Rect a, Rect b) {
    Rect r = {a.x0 < b.x0 ? a.x0 : b.x0, a.y0 < b.y0 ? a.y0 : b.y0, a.x1 > b.x1 ? a.x1 : b.x1, a.y1 > b.y1 ? a.y1 : b.y1};
    return r;
}

/* T-W3: a ready exterior cell draws its refs (and hides its object LOD block) only once it has been inside the wanted
 * detail squares; cells kept by hysteresis that never were stay resident for a cheap return.
 * T-FLICKER: the drawn state is sticky (cell_drawn_update). Before, it was "inside the wanted squares this frame", and the
 * prediction square moves with the camera velocity: a speed change (start / stop / sprint, a route's alternating free-cam
 * steps) flipped the cells ahead between full detail and object LOD every frame, restarting their fade-in (HARDWARE + HOST
 * riverwood_whiterun_flythrough: ~390 refs and ~210 fading refs on, then off, on alternate frames). */
static int cell_detail_drawn(const CellSlot *s) {
    if (W.mode != MODE_EXTERIOR || W.cfg.draw_keep_ring) return 1;
    return s->drawn;
}

/* A huge object belongs to one cell and reaches over several: the ground of half of Solitude, a mountain. With 3x3 detailed
 * cells its own cell can be outside them while the player stands on it, and then he saw its distant version at his feet, over
 * the real ground of the cells around him ("this spot in Solitude is always glitched"). Such a cell is drawn too, with its
 * large models only (preload_halo has them in memory), so that its distant version goes away. */
static int cell_reaches(const CellSlot *s) {
    if (!s->nbig || s->cstate != C_READY) return 0;
    const f32 reach = s->drawn_far ? REACH_OUT : REACH_IN;
    const u8 *hid = we_mask((u32)(s - W.cells) + 1u);
    for (u32 b = 0; b < s->nbig; b++) {
        const u32 i = s->big[b];
        const f32 dx = W.cam[0] - s->sx[i], dy = W.cam[1] - s->sy[i], dz = W.cam[2] - s->sz[i], r = s->sr[i] + reach;
        if (dx * dx + dy * dy + dz * dz > r * r || (hid && hid[s->ref_src[i]])) continue;
        f32 mn[3], mx[3], d2 = 0.f;
        const OskResMesh m = s->mesh_res[s->ref_mesh[i]];
        if (!m || !osk_res_mesh_gpu(m) || !osk_res_mesh_bounds(m, mn, mx)) continue;
        /* the camera in the model's space, where its box is straight */
        const f32 *w = s->refs[s->ref_src[i]].world;
        const f32 p[3] = {W.cam[0] - w[3], W.cam[1] - w[7], W.cam[2] - w[11]};
        const f32 s2 = w[0] * w[0] + w[4] * w[4] + w[8] * w[8];
        if (s2 < 1e-6f) continue;
        for (u32 k = 0; k < 3; k++) {
            const f32 q = (w[k] * p[0] + w[4 + k] * p[1] + w[8 + k] * p[2]) / s2;
            const f32 o = q < mn[k] ? mn[k] - q : q > mx[k] ? q - mx[k] : 0.f;
            d2 += o * o;
        }
        if (d2 * s2 < reach * reach) return 1;
    }
    return 0;
}

/* T-FLICKER: enter the drawn set inside the wanted squares (camera + prediction), leave it only outside the keep region
 * (the same region that keeps the cell resident), so a cell is hidden when it would be unloaded anyway and never flips with
 * the velocity. Cells passed behind stay drawn while within detail_radius + hysteresis (mostly frustum-culled). */
static void cell_drawn_update(const Rect *wd_c, const Rect *wd_p, const Rect *kd_c) {
    for (u32 i = 0; i < W.max_cells; i++) {
        CellSlot *s = &W.cells[i];
        if (!s->used) continue;
        if (in_rect(wd_c, s->gx, s->gy) || in_rect(wd_p, s->gx, s->gy)) {
            s->drawn = 1;
            s->drawn_out = 0;
            s->drawn_far = 0;
        } else if ((!s->drawn || s->drawn_far || s->drawn_out) && in_rect(kd_c, s->gx, s->gy) && cell_reaches(s)) {
            s->drawn_far |= !s->drawn || W.lod_sim_time - s->drawn_out_t >= 3.0;
            s->drawn = 1;
        } else if (s->drawn_far || !in_rect(kd_c, s->gx, s->gy)) {
            s->drawn = 0;
            s->drawn_out = 0;
            s->drawn_far = 0;
        } else if (s->drawn) {
            /* Retire stale outer-ring cells after 3 simulation seconds continuously outside active 3x3 + velocity draw
             * window (cell remains resident in RAM via kd_c hysteresis; prevents 15-21 cells staying drawn while idle).
             * Timed, not counted: this runs every cfg.update_every updates (and on jumps), so 90 ticks were 6 s at 2. */
            if (!s->drawn_out) {
                s->drawn_out = 1;
                s->drawn_out_t = W.lod_sim_time;
            } else if (W.lod_sim_time - s->drawn_out_t >= 3.0) {
                s->drawn = 0;
                s->drawn_out = 0;
            }
        }
    }
}

/* T-LODHOLE: every mesh / static batch a ready cell has acquired is drawable (OSK_RES_DRAW_LOW_MIP or better) or failed:
 * the T-R2 settle test, plus the batches (a batch draws once either its full or its LOD version is drawable; a failed one
 * falls back to its refs, whose meshes are then in mesh_res). */
static int res_done(OskResMesh h) {
    return !h || osk_res_draw_state(h) >= OSK_RES_DRAW_LOW_MIP || osk_res_state(h) == OSK_RES_FAILED;
}
/* T-BLOTCH: only a mesh that some ref is waiting on (seen visible and not drawable within the last 30 updates) blocks the
 * cover. Meshes of refs nobody looks at (disabled by an enable parent, out of view, beyond their fade range) are never
 * touched, so never loaded: requiring them kept the object LOD drawn under ready cells for good (HARDWARE 7281dc5
 * blotch matrix: Whiterun, 10 of 16 drawn cells "streaming" all route long, the LOD ground poking through the
 * detail as dark patches; lod_off removed them). */
static int mesh_waited(const CellSlot *s, u32 m) {
    u32 wl = s->mesh_wait_last[m];
    return wl && wl + 30u + W.unseen >= W.frame + 1u;
}
static int cell_meshes_drawable(const CellSlot *s) {
    for (u32 m = 0; m < s->mesh_count; m++) {
        if (!res_done(s->mesh_res[m]) &&
            (mesh_waited(s, m) || (W.cfg.preload_halo && s->mesh_max_r && s->mesh_max_r[m] >= 180.0f)))
            return 0;
    }
    for (u32 b = 0; b < s->nbatch; b++) {
        if (s->batch_fallback[b]) continue;
        OskResMesh f = s->batch_res[b], l = s->batch_lod_res[b];
        if (!f && !l) continue; /* no batch mesh: falls back on its first build */
        if ((f && osk_res_draw_state(f) >= OSK_RES_DRAW_LOW_MIP) || (l && osk_res_draw_state(l) >= OSK_RES_DRAW_LOW_MIP))
            continue;
        if ((!f || osk_res_state(f) == OSK_RES_FAILED) && (!l || osk_res_state(l) == OSK_RES_FAILED)) continue;
        return 0;
    }
    return 1;
}

/* A ref on screen still waits for its mesh right now: hiding the cell's LOD would leave a hole where a building stood
 * (Dragonsreach vanished while its meshes were blocked by the memory budget), so the timeout is longer. */
static int cell_waits_visible(const CellSlot *s) {
    for (u32 m = 0; m < s->mesh_count; m++)
        if (!res_done(s->mesh_res[m]) && s->mesh_wait_last[m] && s->mesh_wait_last[m] + 3u + W.unseen >= W.frame + 1u) return 1;
    return 0;
}

/* T-LODHOLE: per-cell LOD coverage for this update (before lod_update). Sticky while the cell stays drawn: rechecked
 * (meshes may have been evicted meanwhile) when it is drawn again after leaving the wanted squares or reloading. */
static void lod_cover_update(void) {
    u32 cov = 0, streaming = 0;
    for (u32 i = 0; i < W.max_cells; i++) {
        CellSlot *s = &W.cells[i];
        if (!s->used) continue;
        if (s->cstate != C_READY || !cell_detail_drawn(s)) {
            s->lod_cov = s->lod_object_cov = 0;
            s->lod_ready_frame = s->lod_fade_frame = 0;
            continue;
        }
        if (!s->lod_ready_frame) {
            s->lod_ready_frame = W.frame + 1u;
            s->lod_ready_time = W.lod_sim_time;
        }
        /* Atomic LOD handoff: keep .bto/.btt 100% solid until ALL structural meshes & batches are GPU-ready
         * (or safety timeout elapses), then cross-fade out over fade_frames while 3D detail dissolves in! */
        double age = W.lod_sim_time - s->lod_ready_time;
        const int use_fade = W.cfg.fade_frames && W.frame - W.open_frame >= W.cfg.fade_grace_frames;
        if (!s->lod_fade_frame && W.frame + 1u >= s->lod_ready_frame + 3u &&
            (cell_meshes_drawable(s) || age >= W.cfg.lod_cover_timeout * (cell_waits_visible(s) ? 5.0 : 1.0))) {
            s->lod_fade_frame = W.frame + 1u;
            s->lod_fade_time = W.lod_sim_time;
        }
        if (!s->lod_cov && s->lod_fade_frame && (!use_fade || dfade_progress(s->lod_fade_frame) >= 65536u)) {
            s->lod_cov = 1;
            s->lod_cov_time = W.lod_sim_time;
        }
        /* The .bto overlap window (fFadeInTime 1.2 s) runs from the handoff start, concurrently with the cross-fade:
         * counting it from lod_cov (= after the fade finished) kept object LOD over finished detail for fade + 1.2 s. */
        s->lod_object_cov = s->lod_cov &&
            W.lod_sim_time - s->lod_fade_time + 1e-6 >= W.cfg.lod_object_delay;
        cov += s->lod_cov;
        streaming += !s->lod_cov;
    }
    W.stats.lod_cells_covered = cov;
    W.stats.lod_cells_streaming = streaming;
}

#define MAX_CANDIDATES 64

/* Streaming and the choice of distant land blocks follow the camera, which hardly moves in a frame: cfg.update_every. */
static int exterior_due(const f32 cam[3]) {
    const f32 dx = cam[0] - W.due_at[0], dy = cam[1] - W.due_at[1];
    if (W.cfg.update_every > 1u && W.frame % W.cfg.update_every && W.grid_valid && dx * dx + dy * dy < 512.f * 512.f) return 0;
    W.due_at[0] = cam[0], W.due_at[1] = cam[1];
    return 1;
}

void osk_world_fade_ctx_defaults(OskWorldFadeCtxMults *m) {
    if (!m) return;
    m->obj_complex = 1.0f;  m->item_complex = 1.0f;  m->actor_complex = 1.0f;
    m->obj_city = 1.0f;     m->item_city = 1.0f;     m->actor_city = 1.0f;
    m->obj_interior = 1.0f; m->item_interior = 1.0f; m->actor_interior = 1.0f;
    m->sky_cell = 1.0f;
}

static void resolve_fade_ctx(void) {
    const OskWorldFadeCtxMults *m = &W.fade_ctx_mults;
    switch (W.fade_ctx) {
    case OSK_FADE_CTX_COMPLEX:
        W.ctx_mult_obj = m->obj_complex; W.ctx_mult_item = m->item_complex; W.ctx_mult_actor = m->actor_complex; break;
    case OSK_FADE_CTX_CITY:
        W.ctx_mult_obj = m->obj_city; W.ctx_mult_item = m->item_city; W.ctx_mult_actor = m->actor_city; break;
    case OSK_FADE_CTX_INTERIOR:
        W.ctx_mult_obj = m->obj_interior; W.ctx_mult_item = m->item_interior; W.ctx_mult_actor = m->actor_interior; break;
    case OSK_FADE_CTX_SKYCELL:
        W.ctx_mult_obj = m->sky_cell; W.ctx_mult_item = m->sky_cell; W.ctx_mult_actor = m->sky_cell; break;
    default:
        W.ctx_mult_obj = 1.0f; W.ctx_mult_item = 1.0f; W.ctx_mult_actor = 1.0f; break;
    }
    if (W.ctx_mult_obj <= 0.f) W.ctx_mult_obj = 1.0f;
    if (W.ctx_mult_item <= 0.f) W.ctx_mult_item = 1.0f;
    if (W.ctx_mult_actor <= 0.f) W.ctx_mult_actor = 1.0f;
}

void osk_world_set_fade_ctx_mults(const OskWorldFadeCtxMults *m) {
    if (m) W.fade_ctx_mults = *m;
    else osk_world_fade_ctx_defaults(&W.fade_ctx_mults);
    resolve_fade_ctx();
}

void osk_world_set_fade_context(OskWorldFadeContext ctx) {
    W.fade_ctx = ctx;
    resolve_fade_ctx();
}

OskWorldFadeContext osk_world_fade_context(void) { return W.fade_ctx; }

void osk_world_active_fade_mults(f32 *out_obj, f32 *out_item, f32 *out_actor) {
    const f32 mo = W.ctx_mult_obj > 0.f ? W.ctx_mult_obj : 1.0f;
    const f32 mi = W.ctx_mult_item > 0.f ? W.ctx_mult_item : 1.0f;
    const f32 ma = W.ctx_mult_actor > 0.f ? W.ctx_mult_actor : 1.0f;
    if (out_obj) *out_obj = mo;
    if (out_item) *out_item = mi;
    if (out_actor) *out_actor = ma;
}

f32 osk_world_compute_fov_lod_scale(f32 proj_y) {
    /* Default Skyrim LE Hor+ FOV = 65 deg (4:3) -> vertical tan(fov_y/2) = tan(32.5 deg) * 0.75 = 0.47780270
     * (matching camera.c:205 & ui_swf_map.c:111), proj_y_ref = 2.092914.
     * C = tan(fov_y / 2) / tan_ref = 1 / (proj_y * 0.47780270). Zooming in (larger proj_y) lowers C. */
    if (!isfinite(proj_y) || proj_y < 0.1f) return 1.0f;
    f32 c = 1.0f / (proj_y * 0.47780270f);
    if (c < 0.25f) c = 0.25f;
    else if (c > 4.0f) c = 4.0f;
    return c;
}

f32 osk_world_camera_lod_scale(void) {
    return W.cam_lod_scale > 0.f ? W.cam_lod_scale : 1.0f;
}

void osk_world_set_land_lod_params(f32 drop_amount, f32 fade_seconds) {
    W.land_drop_amount = (isfinite(drop_amount) && drop_amount >= 0.f) ? drop_amount : 230.0f;
    W.land_lod_fade_secs = (isfinite(fade_seconds) && fade_seconds > 0.f) ? fade_seconds : 15.0f;
}

void osk_world_lod_grid_origin(f32 out_origin[2], f32 *out_drop_amount, f32 *out_blend_t) {
    const f32 t = W.lod_origin_t < 0.f ? 0.f : W.lod_origin_t > 1.f ? 1.f : W.lod_origin_t;
    if (out_origin) {
        out_origin[0] = W.lod_origin_old[0] + (W.lod_origin_new[0] - W.lod_origin_old[0]) * t;
        out_origin[1] = W.lod_origin_old[1] + (W.lod_origin_new[1] - W.lod_origin_old[1]) * t;
    }
    if (out_drop_amount) *out_drop_amount = W.land_drop_amount > 0.f ? W.land_drop_amount : 230.0f;
    if (out_blend_t) *out_blend_t = t;
}

f32 osk_world_fade_range_limit(f32 radius, int category) {
    if (!W.initialized || W.mode != MODE_EXTERIOR || W.cfg.fade_range <= 0.0f) return 0.0f;
    const f32 grid = OSK_FADE_GRID;
    f32 mult = category == OSK_WORLD_FADE_ITEM ? W.cfg.fade_range_mult_items
             : category == OSK_WORLD_FADE_ACTOR ? W.cfg.fade_range_mult_actors : 5.0f;
    if (mult <= 0.0f) mult = 5.0f;
    const f32 ctx_m = category == OSK_WORLD_FADE_ITEM ? (W.ctx_mult_item > 0.f ? W.ctx_mult_item : 1.f)
                    : category == OSK_WORLD_FADE_ACTOR ? (W.ctx_mult_actor > 0.f ? W.ctx_mult_actor : 1.f)
                    : (W.ctx_mult_obj > 0.f ? W.ctx_mult_obj : 1.f);
    const f32 inv_c = 1.0f / osk_world_camera_lod_scale();
    /* the distance a drawn ref leaves its range (Skyrim's fade score 0.3, scaled by sub-context M and 1/C) */
    return osk_fade_range(radius, grid, 0, W.cfg.fade_range * W.cfg.fade_range_mult * (mult / 5.0f) * ctx_m * inv_c, W.cfg.range_hyst).exit;
}

void osk_world_set_frame_dt(f32 dt) { W.sim_dt = dt >= 0.f && dt <= 1.f ? dt : 1.f / 30.f; }

void osk_world_unseen(void) { W.unseen++; }

/* The land of a cell meets that of the cells around it (land_seams.h), once, as soon as it is there; two cells a frame. */
#define LAND_SEAMS_A_FRAME 2u
static void land_seams_update(void) {
    for (u32 i = 0, done = 0; i < W.max_cells && done < LAND_SEAMS_A_FRAME; i++) {
        const CellSlot *s = &W.cells[i];
        u8 *met, *its;
        OskTerrainHeader *h = s->used && s->terrain ? osk_res_terrain_land(s->terrain, &met) : NULL;
        if (!h || *met) continue;
        OskTerrainHeader *n[3][3] = {{NULL}};
        for (u32 j = 0; j < W.max_cells; j++) {
            const CellSlot *o = &W.cells[j];
            const s32 x = o->gx - s->gx + 1, y = o->gy - s->gy + 1;
            if (!o->used || !o->terrain || (u32)x > 2u || (u32)y > 2u || j == i) continue;
            OskTerrainHeader *t = osk_res_terrain_land(o->terrain, &its);
            if (t && *its) n[y][x] = t;
        }
        osk_land_seams_inside(h);
        if (n[1][0]) osk_land_seams_between(n[1][0], h, 0);
        if (n[1][2]) osk_land_seams_between(h, n[1][2], 0);
        if (n[0][1]) osk_land_seams_between(n[0][1], h, 1);
        if (n[2][1]) osk_land_seams_between(h, n[2][1], 1);
        n[1][1] = h;
        for (u32 k = 0; k < 4; k++) {
            OskTerrainHeader **lo = &n[k >> 1][k & 1u], **hi = &n[(k >> 1) + 1u][k & 1u];
            osk_land_seams_corner((OskTerrainHeader *const[4]){lo[0], lo[1], hi[0], hi[1]});
        }
        *met = 1, done++;
    }
}

void osk_world_update(const f32 cam_pos[3], const f32 cam_vel[3]) {
    if (!W.initialized) return;
    W.lod_sim_time += W.sim_dt;
    W.fade_clock += (u32)(fminf(W.sim_dt * 0.5f, 0.1f) * 65536.0f + 0.5f);
    W.fade_in_clock += osk_fade_clock_step(W.sim_dt, 1.2f); /* fFadeInTime */
    if (W.cfg.fade_frames) W.dfade_clock += osk_fade_clock_step(W.sim_dt, (f32)W.cfg.fade_frames * (1.0f / 30.0f));
    u64 t0 = oskshim_time_us();
    W.frame++;
    W.dfade_ring[(W.frame + 1u) & 511u] = W.dfade_clock;
    memcpy(W.cam, cam_pos, sizeof W.cam);
    cells_take_in();
    if (W.mode == MODE_INTERIOR) {
        CellSlot *s = &W.cells[W.interior_slot];
        if (s->used && s->cstate == C_NONE) request_detail(W.interior_slot, 1000.0f);
    } else if (W.mode == MODE_EXTERIOR && exterior_due(cam_pos)) {
        s32 cx = floor_div_cell(cam_pos[0]), cy = floor_div_cell(cam_pos[1]);
        f32 hlim = 0.0f; /* > 0: the hysteresis band the predicted cells below are held to as well */
        /* T-GRIDHYST (clean-room behaviour report: Skyrim keeps its loaded-grid centre until the camera is a full cell
         * (5x5 grid) / 0.75 cell (3x3 grid) from the centre cell's middle on X or Y, i.e. 2048 / 1024 units past the
         * edge; before, the detail / terrain squares followed the camera cell at once, so a path along a cell edge
         * shifted the grid back and forth). Jumps (teleports) recentre at once. world_grid_hyst.txt / OSK_WORLD_GRID_HYST=0:
         * off. */
        if (W.cfg.grid_hyst) {
            /* The preload halo does not change the rule: it used to shrink the 3x3 band to 0.54 cell (164 units past the
             * edge), so pacing along a cell border re-centred the grid back and forth. The halo already holds the next
             * ring resident, so a full 0.75 cell (1024 units past the edge) costs no extra loads. */
            const f32 lim = OSK_CELL_SIZE * (W.cfg.detail_radius <= 1 ? 0.75f : 1.0f);
            if (!W.grid_valid || fabsf(cam_pos[0] - ((f32)W.gcx + 0.5f) * OSK_CELL_SIZE) >= lim ||
                fabsf(cam_pos[1] - ((f32)W.gcy + 0.5f) * OSK_CELL_SIZE) >= lim) {
                const s32 prev_gcx = W.gcx, prev_gcy = W.gcy;
                const u8 was_valid = W.grid_valid;
                W.gcx = cx, W.gcy = cy;
                W.grid_valid = 1;
                /* REPORT_behaviour.md: update smoothed horizontal grid-origin once on recenter (0 per-frame loop cost!).
                 * Large multi-cell shifts (> 1 cell on either axis) collapse old/new origins immediately. */
                const f32 nx = ((f32)cx + 0.5f) * OSK_CELL_SIZE;
                const f32 ny = ((f32)cy + 0.5f) * OSK_CELL_SIZE;
                if (!was_valid || abs(cx - prev_gcx) > 1 || abs(cy - prev_gcy) > 1) {
                    W.lod_origin_old[0] = W.lod_origin_new[0] = nx;
                    W.lod_origin_old[1] = W.lod_origin_new[1] = ny;
                    W.lod_origin_t = 1.0f;
                } else {
                    f32 cur_o[2];
                    osk_world_lod_grid_origin(cur_o, NULL, NULL);
                    W.lod_origin_old[0] = cur_o[0];
                    W.lod_origin_old[1] = cur_o[1];
                    W.lod_origin_new[0] = nx;
                    W.lod_origin_new[1] = ny;
                    W.lod_origin_t = 0.0f;
                }
            }
            cx = W.gcx, cy = W.gcy;
            hlim = lim;
        }
        /* Advance smoothed grid-origin transition scalar (2 float ops, 0 loop cost). Denominator: 5 * fLandLOFadeSeconds. */
        if (W.lod_origin_t < 1.0f) {
            const f32 denom = 5.0f * (W.land_lod_fade_secs > 0.f ? W.land_lod_fade_secs : 15.0f);
            W.lod_origin_t += W.sim_dt / denom;
            if (W.lod_origin_t >= 1.0f) W.lod_origin_t = 1.0f;
        }
        /* T-FLICKER: the prediction uses a smoothed velocity so frame-to-frame speed changes do not flip squares */
        if (cam_vel) {
            f32 ix = cam_vel[0], iy = cam_vel[1], il = sqrtf(ix * ix + iy * iy);
            if (il > 8192.0f) ix *= 8192.0f / il, iy *= 8192.0f / il; /* a teleport is not a velocity */
            const f32 alpha = W.cfg.preload_halo ? 0.28f : 0.15f;
            W.vel_s[0] += (ix - W.vel_s[0]) * alpha;
            W.vel_s[1] += (iy - W.vel_s[1]) * alpha;
        }
        f32 vx = W.vel_s[0], vy = W.vel_s[1];
        f32 vl = sqrtf(vx * vx + vy * vy);
        f32 maxl = W.cfg.prefetch_max_cells * OSK_CELL_SIZE;
        /* Velocity-only prediction drives drawn detail + terrain windows; separate preload ring (wd_preload + wd_halo)
         * streams cells and structural meshes into RAM ahead of the draw ring with ZERO extra GPU draws! */
        f32 vox = vx * W.cfg.prefetch_seconds, voy = vy * W.cfg.prefetch_seconds;
        f32 vol = sqrtf(vox * vox + voy * voy);
        if (vol > maxl) vox *= maxl / vol, voy *= maxl / vol;
        /* T-GRIDHYST: a predicted point still inside the retained centre's band maps to that centre, not to the raw
         * cell under it: standing (or idling) next to a border used to put wd_draw_p on the camera's raw cell, which
         * re-loaded and re-drew the far row on every crossing and undid the hysteresis above. */
        s32 vpx = hyst_cell(cam_pos[0] + vox, cx, hlim), vpy = hyst_cell(cam_pos[1] + voy, cy, hlim);

        f32 psec = W.cfg.preload_seconds > W.cfg.prefetch_seconds ? W.cfg.preload_seconds : W.cfg.prefetch_seconds;
        f32 pmaxl = (W.cfg.preload_max_cells > W.cfg.prefetch_max_cells ? W.cfg.preload_max_cells : W.cfg.prefetch_max_cells) * OSK_CELL_SIZE;
        f32 ox = vx * psec, oy = vy * psec;
        if (W.cfg.look_prefetch_cells > 0.0f && vl < 600.0f) {
            const f32 ll = sqrtf(W.look_fwd[0] * W.look_fwd[0] + W.look_fwd[1] * W.look_fwd[1]);
            if (ll > 0.1f) {
                const f32 blend = 1.0f - vl * (1.0f / 600.0f);
                const f32 ahead = (W.cfg.look_prefetch_cells * OSK_CELL_SIZE) * blend / ll;
                ox += W.look_fwd[0] * ahead;
                oy += W.look_fwd[1] * ahead;
            }
        }
        f32 ol = sqrtf(ox * ox + oy * oy);
        if (ol > pmaxl) ox *= pmaxl / ol, oy *= pmaxl / ol;
        s32 px = hyst_cell(cam_pos[0] + ox, cx, hlim), py = hyst_cell(cam_pos[1] + oy, cy, hlim);
        f32 dirx = vl > 1.0f ? vx / vl : W.look_fwd[0], diry = vl > 1.0f ? vy / vl : W.look_fwd[1];
        W.cx = cx, W.cy = cy, W.px = vpx, W.py = vpy;
        s32 rd = (s32)W.cfg.detail_radius, rt = (s32)W.cfg.terrain_radius, hy = (s32)W.cfg.hysteresis;
        Rect wd_c = square(cx, cy, rd), wd_p = square(px, py, rd), wd_draw_p = square(vpx, vpy, rd);
        Rect wd_halo = W.cfg.preload_halo ? square(cx, cy, rd + 1) : wd_c;
        Rect wt_c = terrain_rect(cx, cy, rt), wt_p = terrain_rect(vpx, vpy, rt);
        Rect kd_c = square(cx, cy, rd + hy), kt_c = terrain_rect(cx, cy, rt + hy);
        Rect bb = rect_union(rect_union(wt_c, wt_p), rect_union(wd_draw_p, rect_union(wd_p, wd_halo)));

        u32 cand[MAX_CANDIDATES];
        f32 candp[MAX_CANDIDATES];
        u32 ncand = 0;
        for (s32 y = bb.y0; y <= bb.y1; y++)
            for (s32 x = bb.x0; x <= bb.x1; x++) {
                int want_draw_d = in_rect(&wd_c, x, y) || in_rect(&wd_draw_p, x, y);
                int want_d = want_draw_d || in_rect(&wd_p, x, y) || in_rect(&wd_halo, x, y);
                int want_t = want_draw_d || in_rect(&wt_c, x, y) || in_rect(&wt_p, x, y);
                if (!want_t && !want_d) continue;
                u32 e = grid_entry(x, y);
                if (e == NONE) continue;
                u32 idx;
                if (W.entry_slot[e]) {
                    idx = W.entry_slot[e] - 1u;
                } else {
                    idx = slot_alloc();
                    if (idx == NONE) continue;
                    W.cells[idx].gx = (s16)x;
                    W.cells[idx].gy = (s16)y;
                    W.cells[idx].entry = e;
                    const OskWorldCellEntry *ce = &W.cells_idx[e];
                    W.cells[idx].tz_min = ce->z_min <= ce->z_max ? ce->z_min : -20000.0f;
                    W.cells[idx].tz_max = ce->z_min <= ce->z_max ? ce->z_max : 60000.0f;
                    W.entry_slot[e] = (u16)(idx + 1);
                }
                CellSlot *s = &W.cells[idx];
                f32 d = cell_dist(x, y);
                f32 ccx = ((f32)x + 0.5f) * OSK_CELL_SIZE - cam_pos[0], ccy = ((f32)y + 0.5f) * OSK_CELL_SIZE - cam_pos[1];
                f32 ahead = d > 1.0f ? (ccx * dirx + ccy * diry) / d : 0;
                /* priority: drawn cells first, then nearer preload cells ahead of motion */
                f32 prio = (want_draw_d ? 120000.0f : 100000.0f) - d / OSK_CELL_SIZE * 1000.0f + ahead * 2000.0f;
                if (want_t && (W.cells_idx[e].flags & OSK_CELLF_HAS_TERRAIN)) {
                    f32 rp = osk_res_priority(d, 2900.0f, W.proj_scale, 1.0f) * (1.0f + 0.5f * (ahead > 0 ? ahead : 0));
                    u8 *met;
                    if (s->terrain)
                        osk_res_touch(s->terrain, rp);
                    else {
                        s->terrain = osk_res_terrain_acquire(
                            osk_synth_key(OSK_ASSET_TERRAIN, W.terrain_world, (u32)x, (u32)y), rp);
                        /* still there from before, but not what lies around it: that came anew, or comes */
                        if (s->terrain && osk_res_terrain_land(s->terrain, &met)) *met = 0;
                    }
                }
                if (want_d && s->cstate == C_NONE) {
                    /* keep the best MAX_CANDIDATES by priority (insertion into a small sorted array) */
                    if (ncand == MAX_CANDIDATES && prio <= candp[ncand - 1]) continue;
                    u32 j = ncand < MAX_CANDIDATES ? ncand++ : ncand - 1;
                    while (j > 0 && candp[j - 1] < prio) {
                        cand[j] = cand[j - 1];
                        candp[j] = candp[j - 1];
                        j--;
                    }
                    cand[j] = idx;
                    candp[j] = prio;
                }
            }
        for (u32 i = 0; i < ncand && W.cell_inflight < W.cfg.max_cell_requests; i++) request_detail(cand[i], candp[i]);

        /* unload outside the keep regions (hysteresis) unless still wanted by the prediction/preload */
        u32 unloaded = s_cells_came && oskshim_heap_used(W.cell_heap) < W.cfg.cell_heap_bytes / 8u * 7u;
        for (u32 i = 0; i < W.max_cells; i++) {
            CellSlot *s = &W.cells[i];
            if (!s->used) continue;
            int keep_d = in_rect(&kd_c, s->gx, s->gy) || in_rect(&wd_draw_p, s->gx, s->gy) ||
                         in_rect(&wd_p, s->gx, s->gy) || in_rect(&wd_halo, s->gx, s->gy);
            /* T-INTROVIS: terrain refs are held for the wanted draw/terrain regions only (never preload halo), plus the
             * terrain keep square kt_c (terrain_radius + hysteresis) so a step back over an edge does not reload them. */
            int keep_t = in_rect(&wd_c, s->gx, s->gy) || in_rect(&wd_draw_p, s->gx, s->gy) ||
                         in_rect(&wt_c, s->gx, s->gy) || in_rect(&wt_p, s->gx, s->gy) || in_rect(&kt_c, s->gx, s->gy);
            if (!keep_d && s->cstate != C_NONE && s->cstate != C_DYING) {
                /* one ready cell per update: a step over a cell edge drops a row of them, 2-4 ms each */
                if (s->cstate == C_READY && unloaded++) continue;
                unload_detail(i);
            }
            if (!keep_t && s->terrain) {
                osk_res_release(s->terrain);
                s->terrain = 0;
            }
            if (!s->terrain && (s->cstate == C_NONE || (s->cstate == C_MISSING && !keep_d))) slot_free(i);
        }
        /* Exact bounding box of all currently allocated cell slots for O(1) lod_block_cover skip. */
        W.loaded_rect[0] = 0x7FFFFFFF;
        W.loaded_rect[1] = 0x7FFFFFFF;
        W.loaded_rect[2] = -0x7FFFFFFF;
        W.loaded_rect[3] = -0x7FFFFFFF;
        for (u32 i = 0; i < W.max_cells; i++) {
            const CellSlot *s = &W.cells[i];
            if (!s->used) continue;
            if (s->gx < W.loaded_rect[0]) W.loaded_rect[0] = s->gx;
            if (s->gy < W.loaded_rect[1]) W.loaded_rect[1] = s->gy;
            if (s->gx > W.loaded_rect[2]) W.loaded_rect[2] = s->gx;
            if (s->gy > W.loaded_rect[3]) W.loaded_rect[3] = s->gy;
        }
        W.loaded_rect_valid = 1;
        /* T-L1: every cell that may hold resident terrain or refs (keep regions + velocity prediction): no LOD block above L4
         * may overlap it, whatever lod_switch_cells says */
        Rect nr = rect_union(rect_union(kt_c, wt_p), rect_union(kd_c, wd_draw_p));
        W.lod_near[0] = nr.x0, W.lod_near[1] = nr.y0, W.lod_near[2] = nr.x1, W.lod_near[3] = nr.y1;
        Rect kd_k = rect_union(kd_c, wd_draw_p);
        cell_drawn_update(&wd_c, &wd_draw_p, &kd_k);
        lod_cover_update();
        lod_update();
        land_seams_update();
    }
    if (g_osk_render_sync) s_wl_due = 1; /* T-RTIDLE: osk_world_idle_update */
    else wl_update(cam_pos, W.frame);
    we_update(W.frame);
    twins_update();
    wp_update(W.sim_dt);
    /* stats */
    OskWorldStats *st = &W.stats;
    { /* T-R2 cell settle: first update with every acquired mesh of a ready cell drawable (or failed) */
        u64 now = 0;
        for (u32 i = 0; i < W.max_cells; i++) {
            CellSlot *s = &W.cells[i];
            if (s->used && s->cstate == C_READY && s->nstand && !((W.frame + i) & 3u)) stand_in_bounds(i);
            if (!s->used || s->cstate != C_READY || s->settled) continue;
            u32 m = 0;
            for (; m < s->mesh_count; m++) {
                OskResMesh h = s->mesh_res[m];
                if (h && osk_res_draw_state(h) < OSK_RES_DRAW_LOW_MIP && osk_res_state(h) != OSK_RES_FAILED) break;
            }
            if (m < s->mesh_count) continue;
            if (!now) now = oskshim_time_us();
            u32 ms = (u32)((now - s->t_request) / 1000u);
            s->settled = 1;
            st->cell_settle_ring[st->cell_settle_events % 32u] = (u16)(ms > 65535u ? 65535u : ms);
            st->cell_settle_events++;
            st->cell_settle_ms_sum += ms;
            if (ms > st->cell_settle_ms_max) st->cell_settle_ms_max = ms;
        }
    }
    st->cells_active = W.cells_used;
    st->cells_detail_ready = st->cells_detail_queued = st->cells_terrain = st->cells_terrain_resident = 0;
    st->cells_with_ext = 0;
    for (u32 i = 0; i < W.max_cells; i++) {
        const CellSlot *s = &W.cells[i];
        if (!s->used) continue;
        st->cells_detail_ready += s->cstate == C_READY;
        st->cells_with_ext += s->cstate == C_READY && s->ext != NULL;
        st->cells_detail_queued += (s->cstate == C_QUEUED || s->cstate == C_PARSING);
        st->cells_terrain += s->terrain != 0;
        st->cells_terrain_resident += osk_res_terrain_gpu(s->terrain) != 0;
    }
    st->cell_heap_used = (u32)oskshim_heap_used(W.cell_heap);
    st->pending_cell_requests = W.cell_inflight;
    st->lod_active = W.lod_active_count;
    st->update_us = (u32)(oskshim_time_us() - t0);
}

/* ---------------- interior rooms / portals (R1) ----------------
 * RoomMarker / PortalMarker primitives (OSKX OskCellPrim) give oriented boxes. XPRM bounds are treated as
 * HALF extents (unverified, B3): if they are full extents the boxes are twice as large, which only makes
 * the culling more conservative. Each renderable ref belongs to every room box its bounding sphere touches and is
 * drawn when any of them is visible; a ref that touches no room is always drawn. Per frame: every room the camera
 * is in -> flood fill through portals whose box intersects the view frustum (no portal-frustum narrowing yet), and
 * through room links (XLRM: rooms joined without a portal; 184 of the 200 cells with rooms in Skyrim.esm have
 * them). Camera outside every room -> no culling. */
static void obb_from(const f32 *m, const f32 ext[3], f32 out[16], f32 aabb[6]) {
    out[0] = m[3];
    out[1] = m[7];
    out[2] = m[11];
    for (int a = 0; a < 3; a++) {
        f32 cx = m[a], cy = m[4 + a], cz = m[8 + a]; /* column a */
        f32 l2 = cx * cx + cy * cy + cz * cz;
        if (l2 < 1e-12f) l2 = 1e-12f;
        out[3 + a * 3 + 0] = cx / l2;
        out[3 + a * 3 + 1] = cy / l2;
        out[3 + a * 3 + 2] = cz / l2;
        out[12 + a] = fabsf(ext[a]);
    }
    for (int r = 0; r < 3; r++) {
        f32 h = fabsf(m[r * 4 + 0]) * fabsf(ext[0]) + fabsf(m[r * 4 + 1]) * fabsf(ext[1]) + fabsf(m[r * 4 + 2]) * fabsf(ext[2]);
        aabb[r] = out[r] - h;
        aabb[3 + r] = out[r] + h;
    }
}

static int obb_contains(const f32 o[16], f32 x, f32 y, f32 z) {
    f32 d[3] = {x - o[0], y - o[1], z - o[2]};
    for (int a = 0; a < 3; a++) {
        f32 l = d[0] * o[3 + a * 3] + d[1] * o[4 + a * 3] + d[2] * o[5 + a * 3];
        if (fabsf(l) > o[12 + a]) return 0;
    }
    return 1;
}

static f32 obb_dist2(const f32 o[16], f32 x, f32 y, f32 z) {
    f32 d[3] = {x - o[0], y - o[1], z - o[2]}, out2 = 0.0f;
    for (int a = 0; a < 3; a++) {
        const f32 *ax = &o[3 + a * 3];
        f32 inv2 = ax[0] * ax[0] + ax[1] * ax[1] + ax[2] * ax[2]; /* 1 / scale^2 */
        f32 l = fabsf(d[0] * ax[0] + d[1] * ax[1] + d[2] * ax[2]) - o[12 + a];
        if (l > 0.0f) out2 += l * l / (inv2 > 1e-12f ? inv2 : 1e-12f);
    }
    return out2;
}

static int obb_touches(const f32 o[16], f32 x, f32 y, f32 z, f32 radius) {
    return obb_dist2(o, x, y, z) <= radius * radius;
}

static void obb_corners(const f32 *m, const f32 ext[3], f32 pad, f32 out[8][3]) {
    f32 u[3][3];
    for (int a = 0; a < 3; a++) {
        f32 cx = m[a], cy = m[4 + a], cz = m[8 + a];
        f32 len = sqrtf(cx * cx + cy * cy + cz * cz);
        f32 sc = len > 1e-6f ? (fabsf(ext[a]) + pad / len) : 0.f;
        u[a][0] = cx * sc;
        u[a][1] = cy * sc;
        u[a][2] = cz * sc;
    }
    for (int i = 0; i < 8; i++) {
        f32 sx = (i & 1) ? 1.f : -1.f;
        f32 sy = (i & 2) ? 1.f : -1.f;
        f32 sz = (i & 4) ? 1.f : -1.f;
        out[i][0] = m[3] + sx * u[0][0] + sy * u[1][0] + sz * u[2][0];
        out[i][1] = m[7] + sx * u[0][1] + sy * u[1][1] + sz * u[2][1];
        out[i][2] = m[11] + sx * u[0][2] + sy * u[1][2] + sz * u[2][2];
    }
}

static u32 room_index(u32 form) {
    for (u32 r = 0; r < W.room_count; r++)
        if (W.room_form[r] == form) return r;
    return ROOM_NONE;
}

static void build_rooms(u32 idx) {
    CellSlot *s = &W.cells[idx];
    const OskWorldCell *c = &s->info;
    W.room_count = W.portal_count = 0;
    W.room_cache_frame = 0;
    W.room_cull = W.room_vis_ok = 0;
    W.room_visible = 0;
    if (!c->prim_count) {
        OSK_LOGI("world: interior %08x: no room culling (no markers in the cell)", c->form_id);
        return;
    }
    for (u32 i = 0; i < c->prim_count && W.room_count < OSK_WORLD_MAX_ROOMS; i++) {
        const OskCellPrim *p = &c->prims[i];
        if (p->kind != OSK_PRIM_ROOM) continue;
        W.room_form[W.room_count] = p->ref_form_id;
        obb_from(p->world, p->extents, W.room_obb[W.room_count], W.room_aabb[W.room_count]);
        obb_corners(p->world, p->extents, 32.0f, W.room_v[W.room_count]);
        W.room_volume[W.room_count] = fabsf(p->extents[0] * p->extents[1] * p->extents[2]);
        W.room_count++;
    }
    for (u32 i = 0; i < c->prim_count && W.portal_count < OSK_WORLD_MAX_PORTALS; i++) {
        const OskCellPrim *p = &c->prims[i];
        if (p->kind != OSK_PRIM_PORTAL) continue;
        W.portal_rooms[W.portal_count][0] = (u8)room_index(p->link_a);
        W.portal_rooms[W.portal_count][1] = (u8)room_index(p->link_b);
        obb_from(p->world, p->extents, W.portal_obb[W.portal_count], W.portal_aabb[W.portal_count]);
        obb_corners(p->world, p->extents, 24.0f, W.portal_v[W.portal_count]);
        W.portal_count++;
    }
    /* A portal to a room this cell's data does not hold (converted before room markers without XRMR were kept, or more
     * rooms than the table): what lies beyond would never be drawn. */
    u32 unknown = 0;
    for (u32 i = 0; i < c->prim_count; i++) {
        const OskCellPrim *p = &c->prims[i];
        if (p->kind == OSK_PRIM_PORTAL) /* 0 = leads nowhere */
            unknown += (p->link_a && room_index(p->link_a) == ROOM_NONE) || (p->link_b && room_index(p->link_b) == ROOM_NONE);
    }
    if (unknown) {
        OSK_LOGW("world: interior %08x: no room culling (%u of %u portals lead to unknown rooms)", c->form_id, unknown,
                 W.portal_count);
        return;
    }
    u32 linked = 0;
    memset(W.room_links, 0, sizeof W.room_links);
    for (u32 i = 0; i < c->prim_count; i++) {
        const OskCellPrim *p = &c->prims[i];
        if (p->kind != OSK_PRIM_ROOM) continue;
        u32 a = room_index(p->ref_form_id);
        for (u32 k = 0; a != ROOM_NONE && c->links && k < p->link_b && p->link_a + k < c->link_count; k++) {
            u32 b = room_index(c->links[p->link_a + k]);
            if (b == ROOM_NONE || b == a) continue;
            W.room_links[a] |= (u64)1 << b;
            W.room_links[b] |= (u64)1 << a;
            linked++;
        }
    }
    /* Linked rooms are one room cut in pieces. Each piece is linked with every other of its room, also where the data names them
     * only by way of a third: in Glenmoril Coven all six name the middle one, and the chamber beside the eye was seen only as
     * far as it stood behind that. */
    for (u32 r = 0; r < W.room_count; r++) {
        u64 one = (u64)1 << r;
        for (u64 todo = one; todo;) {
            const u64 more = W.room_links[__builtin_ctzll(todo)] & ~one;
            todo = (todo & (todo - 1u)) | more;
            one |= more;
        }
        W.room_links[r] = one & ~((u64)1 << r); /* a later one finds the same pieces: the others' links only grew */
    }
    /* A portal names only one of the pieces, not always the one it stands in: both doorways of Dragonsreach's upper floor
     * name its right half. It opens to every piece it touches. */
    for (u32 p = 0; p < W.portal_count; p++)
        for (u32 e = 0; e < 2; e++) {
            const u32 named = W.portal_rooms[p][e];
            u64 from = named == ROOM_NONE ? 0 : (u64)1 << named;
            const u64 one = named == ROOM_NONE ? 0 : from | W.room_links[named];
            for (u64 m = one; m; m &= m - 1u) {
                const u32 r = (u32)__builtin_ctzll(m);
                int touches = obb_touches(W.room_obb[r], W.portal_obb[p][0], W.portal_obb[p][1], W.portal_obb[p][2], 32.0f);
                for (u32 k = 0; k < 8 && !touches; k++)
                    touches = obb_contains(W.room_obb[r], W.portal_v[p][k][0], W.portal_v[p][k][1], W.portal_v[p][k][2]);
                if (touches) from |= (u64)1 << r;
            }
            W.portal_from[p][e] = from;
        }
    if (!W.room_count || !(W.portal_count || linked)) {
        /* T-P3: say why there is no room culling (ROOMS 0/0 on the HUD): marker kinds present in the cell */
        u32 nk[6] = {0};
        for (u32 i = 0; i < c->prim_count; i++) nk[c->prims[i].kind < 6 ? c->prims[i].kind : 0]++;
        OSK_LOGI("world: interior %08x: no room culling (%u prims: rooms %u portals %u planes %u multibounds %u other %u)",
                 c->form_id, c->prim_count, nk[OSK_PRIM_ROOM], nk[OSK_PRIM_PORTAL], nk[OSK_PRIM_PLANE],
                 nk[OSK_PRIM_MULTIBOUND], nk[OSK_PRIM_OTHER]);
        return;
    }
    s->ref_room = (u64 *)oskshim_heap_alloc(W.cell_heap, (s->n4 ? s->n4 : 16) * sizeof(u64));
    if (!s->ref_room) {
        return;
    }
    W.room_cull = 1;
    u32 assigned = 0;
    for (u32 k = 0; k < s->n4; k++) {
        s->ref_room[k] = 0;
        if (k >= s->nren) continue;
        for (u32 r = 0; r < W.room_count; r++)
            if (obb_touches(W.room_obb[r], s->sx[k], s->sy[k], s->sz[k], s->sr[k] + 32.0f)) s->ref_room[k] |= (u64)1 << r;
        assigned += s->ref_room[k] != 0;
    }
    if (c->light_count) {
        s->light_room = (u64 *)oskshim_heap_alloc(W.cell_heap, c->light_count * sizeof(u64));
        if (s->light_room) {
            for (u32 k = 0; k < c->light_count; k++) {
                const OskCellLight *l = &c->lights[k];
                u64 mask = 0;
                f32 rad = (l->radius > 0.f ? l->radius : 0.f) + 32.0f;
                for (u32 r = 0; r < W.room_count; r++)
                    if (obb_touches(W.room_obb[r], l->pos[0], l->pos[1], l->pos[2], rad)) mask |= (u64)1 << r;
                s->light_room[k] = mask;
            }
        }
    }
    OSK_LOGI("world: interior %08x rooms %u portals %u links %u, %u/%u refs in rooms", c->form_id, W.room_count,
             W.portal_count, linked, assigned, s->nren);
}

u32 osk_world_room_at(const f32 pos[3]) {
    u32 best = ROOM_NONE;
    if (W.mode != MODE_INTERIOR) return 0;
    for (u32 r = 0; r < W.room_count; r++)
        if (obb_contains(W.room_obb[r], pos[0], pos[1], pos[2]) &&
            (best == ROOM_NONE || W.room_volume[r] < W.room_volume[best]))
            best = r;
    return best == ROOM_NONE ? 0 : W.room_form[best];
}

static inline int room_mask_visible_sphere(u64 mask, f32 x, f32 y, f32 z, f32 rad) {
    u64 m = mask & W.room_visible;
    if (!m) return 0;
    if (m & W.room_full) return 1;
    while (m) {
        const u32 r = (u32)__builtin_ctzll(m);
        m &= m - 1u;
        const f32 (*pl)[4] = W.room_planes[r];
        if (pl[0][0] * x + pl[0][1] * y + pl[0][2] * z + pl[0][3] >= -rad &&
            pl[1][0] * x + pl[1][1] * y + pl[1][2] * z + pl[1][3] >= -rad &&
            pl[2][0] * x + pl[2][1] * y + pl[2][2] * z + pl[2][3] >= -rad &&
            pl[3][0] * x + pl[3][1] * y + pl[3][2] * z + pl[3][3] >= -rad)
            return 1;
    }
    return 0;
}

int osk_world_room_visible_sphere(const f32 pos[3], f32 radius) {
    if (W.mode != MODE_INTERIOR || W.portal_culling_off || !W.room_cull || !W.room_vis_ok) return 1;
    u64 mask = 0;
    f32 rad = (radius > 0.f ? radius : 0.f) + 32.0f;
    for (u32 r = 0; r < W.room_count; r++)
        if (obb_touches(W.room_obb[r], pos[0], pos[1], pos[2], rad)) mask |= (u64)1 << r;
    return !mask || room_mask_visible_sphere(mask, pos[0], pos[1], pos[2], rad);
}

static int project_obb_rect(const f32 v[8][3], const f32 obb[16], const f32 cam[3], f32 near_pad,
                            const f32 vp[16], const f32 cur[4], f32 out[4]) {
    static const u8 k_edges[12][2] = {
        {0, 1}, {2, 3}, {4, 5}, {6, 7},
        {0, 2}, {1, 3}, {4, 6}, {5, 7},
        {0, 4}, {1, 5}, {2, 6}, {3, 7},
    };
    if (obb_touches(obb, cam[0], cam[1], cam[2], near_pad)) {
        out[0] = cur[0]; out[1] = cur[1]; out[2] = cur[2]; out[3] = cur[3];
        return 1;
    }
    f32 c[8][4];
    int behind = 0, beyond_far = 0;
    const f32 eps = 1e-3f;
    for (int i = 0; i < 8; i++) {
        f32 x = v[i][0], y = v[i][1], z = v[i][2];
        c[i][0] = vp[0] * x + vp[1] * y + vp[2] * z + vp[3];
        c[i][1] = vp[4] * x + vp[5] * y + vp[6] * z + vp[7];
        c[i][2] = vp[8] * x + vp[9] * y + vp[10] * z + vp[11];
        c[i][3] = vp[12] * x + vp[13] * y + vp[14] * z + vp[15];
        if (c[i][3] <= eps) behind++;
        if (c[i][2] > c[i][3]) beyond_far++;
    }
    if (behind == 8 || beyond_far == 8) return 0;

    f32 x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    for (int i = 0; i < 8; i++) {
        if (c[i][3] > eps) {
            f32 invw = 1.f / c[i][3];
            f32 nx = c[i][0] * invw, ny = c[i][1] * invw;
            if (nx < x0) x0 = nx;
            if (nx > x1) x1 = nx;
            if (ny < y0) y0 = ny;
            if (ny > y1) y1 = ny;
        }
    }
    if (behind > 0) {
        const f32 inv_eps = 1.f / eps;
        for (int e = 0; e < 12; e++) {
            int a = k_edges[e][0], b = k_edges[e][1];
            int in_a = c[a][3] > eps, in_b = c[b][3] > eps;
            if (in_a == in_b) continue;
            f32 t = (eps - c[a][3]) / (c[b][3] - c[a][3]);
            f32 nx = (c[a][0] + t * (c[b][0] - c[a][0])) * inv_eps;
            f32 ny = (c[a][1] + t * (c[b][1] - c[a][1])) * inv_eps;
            if (nx < x0) x0 = nx;
            if (nx > x1) x1 = nx;
            if (ny < y0) y0 = ny;
            if (ny > y1) y1 = ny;
        }
    }
    out[0] = x0 > cur[0] ? x0 : cur[0];
    out[1] = y0 > cur[1] ? y0 : cur[1];
    out[2] = x1 < cur[2] ? x1 : cur[2];
    out[3] = y1 < cur[3] ? y1 : cur[3];
    return out[0] < out[2] && out[1] < out[3];
}

/* Returns 1 when room culling applies this frame (room_visible filled).
 * Traverses portals and XLRM links with exact 2D NDC scissor narrowing so rooms down winding corridors
 * behind opaque walls are culled instead of flood-filling the entire dungeon. */
static int rooms_update(const f32 cam[3], const f32 vp[16]) {
    if (W.mode != MODE_INTERIOR || W.portal_culling_off || !W.room_cull || !vp) {
        W.room_vis_ok = 0;
        W.room_cache_frame = 0;
        return 0;
    }
    /* build_draws and the light pick both ask in the same frame with the same view: traverse once */
    if (W.room_cache_frame == W.frame + 1u && !memcmp(W.room_cache_in, cam, 3 * sizeof(f32)) &&
        !memcmp(W.room_cache_in + 3, vp, 16 * sizeof(f32)))
        return W.room_vis_ok;
    W.room_cache_frame = W.frame + 1u;
    memcpy(W.room_cache_in, cam, 3 * sizeof(f32));
    memcpy(W.room_cache_in + 3, vp, 16 * sizeof(f32));
    /* Ring queue: `queued` keeps a room in it at most once, so <= 64 entries are ever pending. The old linear 256-slot
     * queue stopped propagating a widened scissor once 256 pushes had happened (rooms behind wrongly culled). */
    u8 queue[OSK_WORLD_MAX_ROOMS];
#define RQ_PUSH(x) (queue[qt++ & (OSK_WORLD_MAX_ROOMS - 1u)] = (u8)(x))
    u32 qh = 0, qt = 0, pops = 0;
    u64 vis = 0, queued = 0;
    f32 rect[OSK_WORLD_MAX_ROOMS][4];
    for (u32 r = 0; r < W.room_count; r++)
        if (obb_touches(W.room_obb[r], cam[0], cam[1], cam[2], 32.0f)) {
            vis |= (u64)1 << r;
            queued |= (u64)1 << r;
            rect[r][0] = -1.f; rect[r][1] = -1.f; rect[r][2] = 1.f; rect[r][3] = 1.f;
            RQ_PUSH(r);
        }
    if (!qt) {
        /* Camera slipped slightly past a room box boundary (e.g. narrow doorway/cave seam or spline clipping a wall):
         * instead of dropping room culling and rendering all 35+ rooms at once, seed the nearest room(s) within
         * min_dist + 96 u with full scissor when the camera is still within 256 u of the interior's rooms. */
        f32 d2[OSK_WORLD_MAX_ROOMS];
        f32 best_d2 = 1e30f;
        for (u32 r = 0; r < W.room_count; r++) {
            d2[r] = obb_dist2(W.room_obb[r], cam[0], cam[1], cam[2]);
            if (d2[r] < best_d2) best_d2 = d2[r];
        }
        if (best_d2 <= 768.0f * 768.0f) {
            const f32 lim = sqrtf(best_d2) + 128.0f;
            const f32 lim2 = lim * lim;
            for (u32 r = 0; r < W.room_count; r++)
                if (d2[r] <= lim2) {
                    vis |= (u64)1 << r;
                    queued |= (u64)1 << r;
                    rect[r][0] = -1.f; rect[r][1] = -1.f; rect[r][2] = 1.f; rect[r][3] = 1.f;
                    RQ_PUSH(r);
                }
        }
        if (!qt) {
            W.room_vis_ok = 0;
            return 0;
        }
    }
    while (qh != qt && pops++ < 64u * OSK_WORLD_MAX_ROOMS) { /* rects only grow (by > 1e-3): bounded anyway */
        u32 r = queue[qh++ & (OSK_WORLD_MAX_ROOMS - 1u)];
        queued &= ~((u64)1 << r);
        const f32 cur[4] = {rect[r][0], rect[r][1], rect[r][2], rect[r][3]};
        /* XLRM room links (open doorway/seam without explicit portal): narrow by target room OBB. */
        u64 links = W.room_links[r];
        for (u32 o = 0; links && o < W.room_count; o++) {
            if (!(links >> o & 1u)) continue;
            f32 nr[4];
            if (!project_obb_rect(W.room_v[o], W.room_obb[o], cam, 64.f, vp, cur, nr)) continue;
            if (!(vis >> o & 1u)) {
                vis |= (u64)1 << o;
                rect[o][0] = nr[0]; rect[o][1] = nr[1]; rect[o][2] = nr[2]; rect[o][3] = nr[3];
                queued |= (u64)1 << o;
                RQ_PUSH(o);
            } else {
                int grew = 0;
                if (nr[0] < rect[o][0] - 1e-3f) { rect[o][0] = nr[0]; grew = 1; }
                if (nr[1] < rect[o][1] - 1e-3f) { rect[o][1] = nr[1]; grew = 1; }
                if (nr[2] > rect[o][2] + 1e-3f) { rect[o][2] = nr[2]; grew = 1; }
                if (nr[3] > rect[o][3] + 1e-3f) { rect[o][3] = nr[3]; grew = 1; }
                if (grew && !(queued >> o & 1u)) {
                    queued |= (u64)1 << o;
                    RQ_PUSH(o);
                }
            }
        }
        /* Explicit portals: narrow the 2D visibility window through the padded portal OBB. */
        for (u32 q = 0; q < 2 * W.portal_count; q++) {
            const u32 p = q >> 1, side = q & 1u;
            const u32 other = W.portal_from[p][side] >> r & 1u ? W.portal_rooms[p][side ^ 1u] : ROOM_NONE;
            if (other == ROOM_NONE || other == r) continue;
            f32 nr[4];
            if (!project_obb_rect(W.portal_v[p], W.portal_obb[p], cam, 80.f, vp, cur, nr)) continue;
            if (!(vis >> other & 1u)) {
                vis |= (u64)1 << other;
                rect[other][0] = nr[0]; rect[other][1] = nr[1]; rect[other][2] = nr[2]; rect[other][3] = nr[3];
                queued |= (u64)1 << other;
                RQ_PUSH(other);
            } else {
                int grew = 0;
                if (nr[0] < rect[other][0] - 1e-3f) { rect[other][0] = nr[0]; grew = 1; }
                if (nr[1] < rect[other][1] - 1e-3f) { rect[other][1] = nr[1]; grew = 1; }
                if (nr[2] > rect[other][2] + 1e-3f) { rect[other][2] = nr[2]; grew = 1; }
                if (nr[3] > rect[other][3] + 1e-3f) { rect[other][3] = nr[3]; grew = 1; }
                if (grew && !(queued >> other & 1u)) {
                    queued |= (u64)1 << other;
                    RQ_PUSH(other);
                }
            }
        }
    }
#undef RQ_PUSH
    W.room_visible = vis;
    /* Build conservative 2D sub-frustum scissor planes for each room seen through a narrower portal window. */
    u64 full = 0;
    for (u64 vm = vis; vm; vm &= vm - 1u) {
        const u32 r = (u32)__builtin_ctzll(vm);
        const f32 x0 = rect[r][0] > -0.98f ? rect[r][0] - 0.02f : -1.f;
        const f32 y0 = rect[r][1] > -0.98f ? rect[r][1] - 0.02f : -1.f;
        const f32 x1 = rect[r][2] < 0.98f ? rect[r][2] + 0.02f : 1.f;
        const f32 y1 = rect[r][3] < 0.98f ? rect[r][3] + 0.02f : 1.f;
        if (x0 <= -0.999f && y0 <= -0.999f && x1 >= 0.999f && y1 >= 0.999f) {
            full |= (u64)1 << r;
            continue;
        }
        const f32 *r0 = &vp[0], *r1 = &vp[4], *r3 = &vp[12];
        f32 (*pl)[4] = W.room_planes[r];
        for (int c = 0; c < 4; c++) {
            pl[0][c] = r0[c] - x0 * r3[c]; /* nx >= x0 */
            pl[1][c] = x1 * r3[c] - r0[c]; /* nx <= x1 */
            pl[2][c] = r1[c] - y0 * r3[c]; /* ny >= y0 */
            pl[3][c] = y1 * r3[c] - r1[c]; /* ny <= y1 */
        }
        int ok = 1;
        for (int k = 0; k < 4; k++) {
            const f32 len = sqrtf(pl[k][0] * pl[k][0] + pl[k][1] * pl[k][1] + pl[k][2] * pl[k][2]);
            if (len > 1e-6f) {
                const f32 inv = 1.f / len;
                pl[k][0] *= inv; pl[k][1] *= inv; pl[k][2] *= inv; pl[k][3] *= inv;
            } else {
                ok = 0;
            }
        }
        if (!ok) full |= (u64)1 << r;
    }
    W.room_full = full;
    W.room_vis_ok = 1;
    return 1;
}

/* ---------------- draw building ---------------- */
/* Land quadrants the game does not draw (osk/landhide.h, optional landhide.osk): the whole table, plus the current
 * world's range (a handful of entries: only the walled cities have any). */
static struct {
    void *mem;
    const OskLandHideEntry *e;
    u32 count, first, n;
    u32 world;
} LH;

static void land_hide_load(void) {
    oskshim_free(LH.mem);
    memset(&LH, 0, sizeof LH);
    OskPak *pak;
    const OskPakEntry *e = osk_assets_find(osk_synth_key(OSK_ASSET_RAW, OSK_LANDHIDE_MAGIC, 0, 0), &pak);
    if (!e || e->size < sizeof(OskLandHideHeader) || (e->flags & OSK_PAK_F_LZ4)) return;
    OskLandHideHeader *h = (OskLandHideHeader *)oskshim_alloc(e->size);
    if (!h) return;
    if (osk_pak_read_sync(pak, e, 0, h, e->size) != (s64)e->size || h->magic != OSK_LANDHIDE_MAGIC ||
        h->version != OSK_LANDHIDE_VERSION || h->entry_size != sizeof(OskLandHideEntry) ||
        (u64)sizeof *h + (u64)h->count * sizeof(OskLandHideEntry) > e->size) {
        OSK_LOGW("world: landhide.osk unreadable");
        oskshim_free(h);
        return;
    }
    LH.mem = h;
    LH.e = (const OskLandHideEntry *)(h + 1);
    LH.count = h->count;
    OSK_LOGI("world: %u cells with hidden land", LH.count);
}

static u32 land_hide_mask(s32 gx, s32 gy) {
    if (!LH.count) return 0;
    if (LH.world != W.world_form) {
        LH.world = W.world_form;
        LH.first = LH.n = 0;
        for (u32 i = 0; i < LH.count; i++)
            if (LH.e[i].world_form_id == W.world_form && !LH.n++) LH.first = i;
    }
    for (u32 i = 0; i < LH.n; i++)
        if (LH.e[LH.first + i].grid_x == gx && LH.e[LH.first + i].grid_y == gy) return LH.e[LH.first + i].quads;
    return 0;
}

int osk_world_land_hole(void *user, f32 x, f32 y) {
    (void)user;
    if (!W.initialized || W.mode != MODE_EXTERIOR || !LH.count) return 0;
    const s32 gx = floor_div_cell(x), gy = floor_div_cell(y);
    const u32 m = land_hide_mask(gx, gy);
    if (!m) return 0;
    const f32 hs = OSK_CELL_SIZE * 0.5f;
    const u32 q = (x - (f32)gx * OSK_CELL_SIZE >= hs ? 1u : 0u) | (y - (f32)gy * OSK_CELL_SIZE >= hs ? 2u : 0u);
    return (m >> q) & 1u;
}

static int push_item(OskDrawList *out, u64 key, OskGpuMesh mesh, u16 sub, u8 pass, const f32 *world) {
    if (out->count >= out->capacity) {
        W.stats.draws_overflow++;
        return 0;
    }
    OskDrawItem *it = &out->items[out->count++];
    memset(it->tint, 0, sizeof it->tint);
    memset(it->actor_tint, 0, sizeof it->actor_tint);
    it->sun_shade = 0; /* T-CHARS3 */
    it->lod_cell_mask = 0;
    it->snow = 0;
    it->sort_key = key;
    it->mesh = mesh;
    it->submesh = sub;
    it->pass = pass;
    it->lod = 0;
    it->world = world;
    it->bones = NULL;
    W.stats.draws++;
    return 1;
}

/* OSK_IDLE_MOTION=0 (env.txt on a device) keeps wheels and flags at rest, to compare. */
static int idle_motion_on(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("OSK_IDLE_MOTION");
        on = !(e && e[0] == '0');
    }
    return on;
}

static const u8 k_shuts[4] = {1, 0, 0, 0}; /* osk_draw_shuts: doors, and what a script moves or opens */
static int emit_mesh_ready(OskDrawList *out, OskResMesh m, OskGpuMesh g, const OskResSubmeshInfo *subs, u32 n, u32 ds,
                           const f32 *world, f32 dist, const OskFrameView *v, u8 lod, const u8 *tint, u32 look,
                           u32 sun_verts, u8 dither_fade) {
    if (!g) {
        W.stats.refs_pending++;
        W.stats.refs_wait_tex += ds == OSK_RES_DRAW_WAIT_TEX;
        return 0;
    }
    W.stats.refs_placeholder += ds == OSK_RES_DRAW_WAIT_TEX; /* only possible with the draw gate off */
    W.stats.refs_low_mip += ds == OSK_RES_DRAW_LOW_MIP;
    const u32 sun = look >> 8;
    const int hourly = (sun & OSK_SUNSHADE_BY_HOUR) != 0;
    u8 shade = (u8)((hourly ? sun >> (2u * W.shade_hour) & 3u : sun & 3u) * 85u);
    /* Near static meshes receive smooth per-pixel/per-vertex real-time EVSM shadows (never single-point
     * coarse sunmap shading at the mesh pivot, which created razor-sharp dark seams across open courtyards). */
    W.stats.refs_shaded += shade != 0;
    u32 nbb = 0;
    const OskMeshBillboard *bb = NULL;
    for (u32 i = 0; i < n; i++) {
        if (subs[i].scabbard) continue; /* (TESV.exe 0x4739e0: a loose weapon has none) */
        /* The distant land has no ground under its water: without it one looks through a hole at the sky. Only what
         * the fog hides completely is left out (a block's corner is 23 cells from its middle), and nothing on the map. */
        if (lod >= 32u && subs[i].pass == OSK_PASS_WATER && v && !v->world_map &&
            v->fog_max >= 1.0f && dist > v->fog_far + 23.0f * OSK_CELL_SIZE)
            continue;
        const f32 *wi = world;
        if (subs[i].billboard && v) { /* issue #4: flame cards, glows and haze planes turn to the camera */
            if (!bb) bb = osk_res_mesh_billboards(m, &nbb);
            f32 *bw = subs[i].billboard <= nbb ? (f32 *)osk_frame_alloc(12 * sizeof(f32), 16) : NULL;
            if (bw) {
                osk_billboard_world(bw, world, &bb[subs[i].billboard - 1], v->cam_pos, v->view);
                wi = bw;
                W.stats.billboards++;
            }
        }
        if (subs[i].idle && idle_motion_on()) { /* wheels turn, flags sway */
            f32 *iw = (f32 *)osk_frame_alloc(12 * sizeof(f32), 16);
            if (iw) {
                osk_idle_world(iw, wi, subs[i].idle, subs[i].idle == OSK_IDLE_CART_FRONT || subs[i].idle == OSK_IDLE_CART_REAR ? W.cart_way : W.lod_sim_time);
                wi = iw;
            }
        }
        if (!push_item(out, make_sort_key(subs[i].pass, subs[i].shader, subs[i].material_sort, dist, v), g,
                       subs[i].submesh, subs[i].pass, wi))
            return 1;
        OskDrawItem *di = &out->items[out->count - 1];
        di->lod = lod;
        if (!lod) di->dither_fade = dither_fade;
        di->sun_shade = (subs[i].no_sun && W.mode == MODE_EXTERIOR) || (!hourly && subs[i].submesh < OSK_SUNSHADE_SUBS && sun >> (2u + subs[i].submesh) & 1u) ? 255 : shade;
        di->snow = (u8)look;
        di->sun_verts = sun_verts;
        if (tint) {
            memcpy(di->tint, tint, 4);
            W.stats.draws_emit += tint[3] != 0;
        }
        if (lod) W.stats.draws_lod++;
    }
    return 1;
}

/* Returns 1 when drawn. */
static int emit_mesh(OskDrawList *out, OskResMesh m, const f32 *world, f32 dist, const OskFrameView *v, u8 lod,
                     const u8 *tint, u32 look, u32 sun_verts, u8 dither_fade) {
    const OskResSubmeshInfo *subs;
    u32 n, ds = OSK_RES_DRAW_NONE;
    OskGpuMesh g = osk_res_mesh_emit_info(m, &subs, &n, NULL, NULL, NULL, &ds);
    return emit_mesh_ready(out, m, g, subs, n, ds, world, dist, v, lod, tint, look, sun_verts, dither_fade);
}

int w_emit_lod(OskDrawList *out, OskResMesh m, const f32 *world, f32 dist, const OskFrameView *v, u8 level) {
    return emit_mesh(out, m, world, dist, v, level, NULL, 0, 0, 0);
}

/* T-P5: splits one appear event into the phases of osk/world.h OskWorldAppearPhases. wf = first-visible stamp. */
static void ap_add(OskWorldAppearPhases *a, const u64 ph[OSK_AP_PHASES], u64 total, u32 lat, int have_want, u64 lead,
                   int at_ready, u64 cell_pre, int faded) {
    a->events++;
    a->frames_sum += lat;
    a->total_us += total;
    u32 dom = 0;
    for (u32 k = 0; k < OSK_AP_PHASES; k++) {
        a->phase_us[k] += ph[k];
        if (ph[k] > a->phase_max_us[k]) a->phase_max_us[k] = (u32)(ph[k] > 0xFFFFFFFFu ? 0xFFFFFFFFu : ph[k]);
        if (ph[k] > ph[dom]) dom = k;
    }
    a->dominant[dom]++;
    u64 ms = total / 1000u;
    u32 b = 0;
    while (b < OSK_AP_HIST - 1 && ms >= (16ull << b)) b++;
    a->hist[b]++;
    if (have_want) a->lead_us += lead;
    else a->req_after_visible++;
    if (at_ready) {
        a->at_cell_ready++;
        a->cell_pre_us += cell_pre;
    }
    a->faded += (u32)faded;
}

#if !defined(__vita__)
/* HOST: OSK_APPEAR_TRACE=path writes one CSV line per appear event at osk_world_shutdown (kept in memory). */
typedef struct ApTrace {
    u64 t_vis, t_draw, cell_vis, cell_ready, key;
    OskResTimeline tl;
    f32 px, radius, dist;
    s32 gx, gy;
    u32 lat, faded;
} ApTrace;
static ApTrace *s_ap;
static u32 s_ap_n, s_ap_cap;
static int s_ap_on = -1;
static void ap_trace(const ApTrace *t) {
    if (s_ap_on < 0) {
        s_ap_on = getenv("OSK_APPEAR_TRACE") != NULL;
        if (s_ap_on) {
            s_ap_cap = 1u << 17;
            s_ap = (ApTrace *)malloc(sizeof(ApTrace) * s_ap_cap);
            if (!s_ap) s_ap_on = 0;
        }
    }
    if (s_ap_on && s_ap_n < s_ap_cap) s_ap[s_ap_n++] = *t;
}
static void ap_trace_dump(void) {
    const char *path = getenv("OSK_APPEAR_TRACE");
    if (!s_ap || !path) return;
    FILE *f = fopen(path, "w");
    if (f) {
        fprintf(f, "t_vis_us,t_draw_us,want,issue,io_start,io_done,cb,ready,cell_vis_us,cell_ready_us,gx,gy,key,px,radius,"
                   "dist,lat_frames,faded\n");
        for (u32 i = 0; i < s_ap_n; i++) {
            const ApTrace *t = &s_ap[i];
            fprintf(f, "%llu,%llu,%u,%u,%u,%u,%u,%u,%llu,%llu,%d,%d,%016llx,%.2f,%.1f,%.0f,%u,%u\n",
                    (unsigned long long)t->t_vis, (unsigned long long)t->t_draw, t->tl.want, t->tl.issue, t->tl.io_start,
                    t->tl.io_done, t->tl.cb, t->tl.ready, (unsigned long long)t->cell_vis,
                    (unsigned long long)t->cell_ready, t->gx, t->gy, (unsigned long long)t->key, (double)t->px,
                    (double)t->radius, (double)t->dist, t->lat, t->faded);
        }
        fclose(f);
        fprintf(stderr, "[appear_trace] %u events -> %s\n", s_ap_n, path);
    }
    free(s_ap);
    s_ap = NULL;
    s_ap_n = 0;
    s_ap_on = -1;
}
#else
#define ap_trace_dump() ((void)0)
#endif

/* OSK_LATE_TRACE=PATH: PATH<n>.csv for each route and the rest of the session (on the Vita a line of env.txt; vita_usb.py
 * fetches ux0:data/opensk/bench_late<n>.csv): a line for each reference of a loaded cell when it is first drawn: how far away it was,
 * the distance it should appear at, and since when its cell was wanted. */
typedef struct LtRow { u64 t, t_want, t_vis, t_ready, key; u32 form, wait; f32 r, dist, enter; s32 gx, gy; u8 vwd, was_out; } LtRow;
static struct { LtRow *e; u32 *seen; u64 *gen; u32 n; int on; } s_lt = {NULL, NULL, NULL, 0, -1};
#define LT_ROWS (1u << 15)
static void late_trace(const CellSlot *s, const OskCellRef *ref, u32 i, u32 mi, f32 dist, f32 enter, int was_out) {
    if (s_lt.on < 0) {
        s_lt.on = getenv("OSK_LATE_TRACE") != NULL;
        if (s_lt.on) s_lt.e = (LtRow *)malloc(sizeof(LtRow) * LT_ROWS), s_lt.seen = (u32 *)calloc(LT_ROWS, 4), s_lt.gen = (u64 *)calloc(LT_ROWS, 8);
        if (!s_lt.e || !s_lt.seen || !s_lt.gen) s_lt.on = 0;
    }
    if (!s_lt.on || s_lt.n >= LT_ROWS / 2u) return;
    u32 h = (ref->form_id * 2654435761u) >> 17;
    while (s_lt.seen[h] && s_lt.seen[h] != ref->form_id) h = (h + 1u) & (LT_ROWS - 1u);
    if (s_lt.seen[h] == ref->form_id && s_lt.gen[h] == s->t_ready) return;
    s_lt.seen[h] = ref->form_id, s_lt.gen[h] = s->t_ready;
    LtRow *o = &s_lt.e[s_lt.n++];
    *o = (LtRow){oskshim_time_us(), s->t_request, s->t_vis_loading, s->t_ready, 0, ref->form_id, 0, s->sr[i], dist, enter, s->gx, s->gy,
                 (ref->flags & OSK_REFF_VISIBLE_DISTANT) != 0, (u8)was_out};
    o->key = s->payload ? ((const u64 *)(s->payload + ((const OskCellHeader *)s->payload)->mesh_offset))[mi] : 0;
    o->wait = s->mesh_wait_frame[mi] && s->mesh_wait_last[mi] + 2u >= W.frame + 1u ? W.frame + 1u - s->mesh_wait_frame[mi] : 0;
}
void osk_world_late_trace_dump(void) {
    static u32 s_files;
    char path[300];
    if (s_lt.on > 0) snprintf(path, sizeof path, "%s%u.csv", getenv("OSK_LATE_TRACE"), (unsigned)s_files++);
    FILE *f = s_lt.on > 0 ? fopen(path, "w") : NULL;
    if (f) {
        fprintf(f, "t_ms,form,key,gx,gy,r,dist,enter,want_ms,vis_ms,ready_ms,wait_frames,vwd,was_out\n");
        for (u32 i = 0; i < s_lt.n; i++) {
            const LtRow *o = &s_lt.e[i];
            fprintf(f, "%.0f,%08x,%016llx,%d,%d,%.0f,%.0f,%.0f,%.0f,%.0f,%.0f,%u,%u,%u\n", (double)o->t / 1e3, (unsigned)o->form, (unsigned long long)o->key,
                    o->gx, o->gy, (double)o->r, (double)o->dist, (double)o->enter, o->t_want ? (double)(o->t - o->t_want) / 1e3 : -1.0,
                    o->t_vis ? (double)(o->t - o->t_vis) / 1e3 : -1.0, (double)(o->t - o->t_ready) / 1e3, o->wait, o->vwd, o->was_out);
        }
        fclose(f);
    }
    free(s_lt.e), free(s_lt.seen), free(s_lt.gen);
    s_lt.e = NULL, s_lt.seen = NULL, s_lt.gen = NULL, s_lt.n = 0, s_lt.on = -1;
}


static void appear_attribute(CellSlot *s, u32 i, u32 mi, u32 wf, u32 lat, int fade) {
    OskResTimeline tl;
    if (!osk_res_timeline(s->mesh_res[mi], &tl)) return;
    u64 now = W.build_now;
    u64 t_vis = lat < 512u ? W.build_t[wf & 511u] : 0;
    if (!t_vis || t_vis > now) return;
    /* stamps are the low 32 bits of the same clock: rebuild absolute times relative to now (wrap-safe < 71 min) */
    const u32 now32 = (u32)now;
#define ABS_T(x) ((x) ? now - (u64)(u32)(now32 - (x)) : 0)
    const u64 st[OSK_AP_PHASES] = {ABS_T(tl.issue), ABS_T(tl.io_start), ABS_T(tl.io_done), ABS_T(tl.cb), ABS_T(tl.ready),
                                   now};
    u64 want = ABS_T(tl.want);
#undef ABS_T
    u64 ph[OSK_AP_PHASES], prev = t_vis;
    for (u32 k = 0; k < OSK_AP_PHASES; k++) {
        u64 b = st[k] > prev ? st[k] : prev; /* unreached (0) or before visible: no time in this phase */
        if (b > now) b = now;
        ph[k] = b - prev;
        prev = b;
    }
    int have_want = want && want <= t_vis;
    u64 prev_build = lat < 511u ? W.build_t[(wf - 1u) & 511u] : 0;
    int at_ready = s->t_ready && prev_build && prev_build <= s->t_ready && s->t_ready <= t_vis;
    u64 cell_pre = at_ready && s->t_vis_loading && s->t_vis_loading < s->t_ready ? s->t_ready - s->t_vis_loading : 0;
    f32 dx = s->sx[i] - W.cam[0], dy = s->sy[i] - W.cam[1], dz = s->sz[i] - W.cam[2];
    f32 dist = sqrtf(dx * dx + dy * dy + dz * dz);
    f32 px = osk_res_priority(dist, s->sr[i], W.proj_scale, 1.0f);
    int faded = fade && s->sr[i] <= W.cfg.fade_max_radius;
    ap_add(&W.stats.appear_ph, ph, now - t_vis, lat, have_want, t_vis - want, at_ready, cell_pre, faded);
    if (px >= 8.0f) ap_add(&W.stats.appear_ph_big, ph, now - t_vis, lat, have_want, t_vis - want, at_ready, cell_pre, faded);
#if !defined(__vita__)
    ApTrace t;
    memset(&t, 0, sizeof t);
    t.t_vis = t_vis;
    t.t_draw = now;
    t.cell_vis = at_ready ? s->t_vis_loading : 0;
    t.cell_ready = s->t_ready;
    t.key = s->mesh_count && s->payload ? slot_key(s, mi) : 0;
    t.tl = tl;
    t.px = px;
    t.radius = s->sr[i];
    t.dist = dist;
    t.gx = s->gx;
    t.gy = s->gy;
    t.lat = lat;
    t.faded = (u32)faded;
    ap_trace(&t);
#endif
}

/* T-S1 fade-in: 4x4 Bayer screen-door dither opacity (0 = opaque, 1..254 = dithered fade-in at 1:1 scale, zero zoom-in!). */
static u8 fade_alpha(CellSlot *s, u32 i, u32 mi) {
    u32 *rf = &s->mesh_ready_frame[mi];
    if (!*rf) {
        int fade = W.cfg.fade_frames && W.frame - W.open_frame >= W.cfg.fade_grace_frames;
        u32 wf = s->mesh_wait_frame[mi];
        if (wf && s->mesh_wait_last[mi] + 1u + W.unseen < W.frame + 1u) wf = 0; /* not visible last frame: no visible wait */
        int cell_just_drawn = s->lod_ready_frame && (W.frame + 1u - s->lod_ready_frame) <= W.cfg.fade_frames;
        int pop = wf || cell_just_drawn || (s->t_vis_loading && s->t_ready && s->t_ready >= W.build_t[W.frame & 511u]) || s->reentered;
        if (fade && s->sr[i] <= W.cfg.fade_max_radius) {
            if (pop || W.cfg.fade_unseen) W.stats.fade_starts++;
            else W.stats.fade_skipped_unseen++;
        }
        if (!pop && !W.cfg.fade_unseen) fade = 0;
        *rf = fade ? W.frame + 1u : 1u;
        if (wf) {
            u32 lat = W.frame + 1u - wf;
            W.stats.appear_events++;
            W.stats.appear_frames_sum += lat;
            if (lat > W.stats.appear_frames_max) W.stats.appear_frames_max = lat;
            f32 dx = s->sx[i] - W.cam[0], dy = s->sy[i] - W.cam[1], dz = s->sz[i] - W.cam[2];
            if (osk_res_priority(sqrtf(dx * dx + dy * dy + dz * dz), s->sr[i], W.proj_scale, 1.0f) >= 8.0f) {
                W.stats.appear_big_events++;
                W.stats.appear_big_frames_sum += lat;
                if (lat > W.stats.appear_big_frames_max) W.stats.appear_big_frames_max = lat;
            }
            W.stats.appear_hist[lat < 2 ? 0 : lat < 4 ? 1 : lat < 8 ? 2 : lat < 16 ? 3 : lat < 32 ? 4 : lat < 64 ? 5 : 6]++;
            appear_attribute(s, i, mi, wf, lat, fade);
        }
    }
    if (*rf == 1u || s->sr[i] > W.cfg.fade_max_radius) return 0;
    const u32 p = dfade_progress(*rf);
    if (p >= 65536u) return 0;
    f32 t = dfade_t(p);
    f32 k = 1.0f - (1.0f - t) * (1.0f - t); /* ease-out dither dissolve */
    u32 a = (u32)(k * 253.0f + 1.5f);
    if (a > 254u) a = 254u;
    W.stats.refs_fading++;
    return (u8)a;
}

/* T-FADERANGE: screen-door dither fade-in (1:1 scale, zero zoom-in!) by Skyrim's min(dt / fFadeInTime 1.2, 0.1) per update:
 * range_in holds the W.fade_in_clock value (31 bits, >= 2) the ramp started at. */
static inline u32 range_fade_in_stamp(u32 progress) { return osk_fade_in_stamp(W.fade_in_clock, progress); }
static u8 range_fade_alpha(CellSlot *s, u32 i) {
    const u32 p = osk_fade_in_progress(W.fade_in_clock, s->range_in[i]);
    if (p >= 65536u) {
        s->range_in[i] = 1u;
        return 0;
    }
    f32 k = (f32)p * (1.0f / 65536.0f);
    u32 a = (u32)(k * 253.0f + 1.5f);
    if (a > 254u) a = 254u;
    W.stats.refs_range_fading++;
    return (u8)a;
}

static const u32 *s_vanish;
static u32 s_vanish_n;
void osk_world_set_vanishing(const u32 *forms, u32 n) { s_vanish = forms, s_vanish_n = n; }
static int vanishing(u32 form) {
    for (u32 i = 0; i < s_vanish_n; i++) if (s_vanish[i] == form) return 1;
    return 0;
}
/* Range fade-out (Skyrim fades objects out linearly by min(dt / 2, 0.1) per frame instead of popping them): dither
 * opacity of a ref fading out since clock value `start`; 0 = finished (now out of range). */
static u8 range_fade_out_alpha(u32 start) {
    const u32 p = (W.fade_clock - start) & 0x7FFFFFFFu;
    if (p >= 65536u) return 0;
    u32 a = (u32)((f32)(65536u - p) * (253.0f / 65536.0f) + 1.0f);
    if (a > 254u) a = 254u;
    W.stats.refs_range_fading++;
    return (u8)a;
}

/* ---------------- T-O1 occlusion (osk/occluder.h runtime rules) ---------------- */
/* Smallest world-space LOD error the renderer may draw for ref r: a level with error e (x ref scale) is drawn only when
 * e * scale * proj_scale / distance < lod_px, and that distance (to the mesh sphere's surface) is at most
 * |ref sphere centre - cam| + ref radius. A level whose world error is >= this bound cannot be drawn. */
static f32 lod_error_bound(const OskCellRef *r, const f32 cam[3]) {
    f32 dx = r->sphere[0] - cam[0], dy = r->sphere[1] - cam[1], dz = r->sphere[2] - cam[2];
    return W.cfg.occlusion_lod_px * (sqrtf(dx * dx + dy * dy + dz * dz) + r->sphere[3]) / W.proj_scale;
}

/* 0 = usable, else the rejection reason (OskWorldStats.occ_reject index) */
static int occ_box_usable(const CellSlot *s, const OskOccluderBox *b, const f32 cam[3]) {
    const OskCellRef *refs = s->refs;
    if (b->ref_index >= s->ref_total || refs[b->ref_index].form_id != b->ref_form_id) return 1;
    if (s->ref_stamp[b->ref_index] != WO.build) { /* frame ref not drawn at full scale */
        const f32 *sp = refs[b->ref_index].sphere;
        return osk_frustum_sphere(&W.frustum, sp, sp[3]) == OSK_CULL_OUT ? 2 : 8;
    }
    const f32 *w = refs[b->ref_index].world;
    /* camera in object space (inverse of the 3x4) */
    f32 a = w[0], bb = w[1], c = w[2], d = w[4], e = w[5], f = w[6], g = w[8], hh = w[9], i = w[10];
    f32 A = e * i - f * hh, B = -(d * i - f * g), C = d * hh - e * g, det = a * A + bb * B + c * C;
    if (fabsf(det) < 1e-12f) return 1;
    f32 p[3] = {cam[0] - w[3], cam[1] - w[7], cam[2] - w[11]}, inv = 1.0f / det;
    f32 co[3] = {(A * p[0] - (bb * i - c * hh) * p[1] + (bb * f - c * e) * p[2]) * inv,
                 (B * p[0] + (a * i - c * g) * p[1] - (a * f - c * d) * p[2]) * inv,
                 (C * p[0] - (a * hh - bb * g) * p[1] + (a * e - bb * d) * p[2]) * inv};
    if (co[2] < b->cam_z_min || co[2] > b->cam_z_max) return 3;
    if (co[0] >= b->keep_min[0] && co[0] <= b->keep_max[0] && co[1] >= b->keep_min[1] && co[1] <= b->keep_max[1] &&
        co[2] >= b->keep_min[2] && co[2] <= b->keep_max[2])
        return 4;
    if ((u64)b->contrib_first + b->contrib_count > WO.contrib_count) return 1;
    const OskOccluderContrib *cl = WO.contrib + b->contrib_first;
    for (u32 k = 0; k < b->contrib_count; k++) {
        u32 ri = cl[k].ref_index;
        if (ri >= s->ref_total) return 1;
        const OskCellRef *r = &refs[ri];
        if (s->ref_stamp[ri] == WO.build) {
            if (W.cfg.occlusion_lod_px > 0.0f && cl[k].lod_err < 3e38f && lod_error_bound(r, cam) > cl[k].lod_err) return 5;
        } else if (osk_frustum_sphere(&W.frustum, r->sphere, r->sphere[3]) != OSK_CULL_OUT) {
            return 6; /* in view but not drawn at full scale (loading, fading, hidden, size-culled) */
        }
    }
    return 0;
}

static void occ_cull_and_emit(const OskFrameView *v, OskDrawList *out, u32 ncand) {
    OskWorldStats *st = &W.stats;
    u64 t0 = oskshim_time_us();
    osk_occ_set_resolution(W.cfg.occlusion_width, W.cfg.occlusion_height);
    osk_occ_begin(v->view_proj, v->cam_pos, v->z_near > 0.0f ? v->z_near : 1.0f);
    for (u32 ci = 0; ci < W.max_cells; ci++) {
        const CellSlot *s = &W.cells[ci];
        if (!s->used || s->cstate != C_READY || !s->occ_count || !s->ref_stamp) continue;
        if (osk_frustum_aabb(&W.frustum, s->bmin, s->bmax) == OSK_CULL_OUT) continue;
        for (u32 k = 0; k < s->occ_count; k++) {
            const OskOccluderBox *b = &WO.boxes[s->occ_first + k];
            st->occ_boxes_considered++;
            int why = occ_box_usable(s, b, v->cam_pos);
            if (!why && !osk_occ_add_box(s->refs[b->ref_index].world, b->min, b->max)) why = 7; /* off screen / near */
            if (why < 9) st->occ_reject[why]++;
            st->occ_boxes_used += why == 0;
        }
    }
    osk_occ_finish();
    int measure = W.cfg.occlusion_measure != 0;
    for (u32 k = 0; k < ncand; k++) {
        const OccCand *c = &WO.cand[k];
        if (st->occ_boxes_used && c->m) {
            const OskResSubmeshInfo *subs;
            u32 n;
            OskGpuMesh g = osk_res_mesh_draw_info(c->m, &subs, &n, NULL);
            f32 mn[3], mx[3];
            if (g && osk_res_mesh_bounds(c->m, mn, mx)) {
                st->occ_refs_tested++;
                for (int a = 0; a < 3; a++) mn[a] -= 2.0f, mx[a] += 2.0f; /* vertex sway (foliage, tree anim) */
                if (osk_occ_test_obb(c->wm, mn, mx)) {
                    st->occ_refs_culled++;
                    st->occ_draws_culled += n;
                    if (measure && WO.dbg_world && WO.dbg_n < OCC_CAND_MAX) {
                        WO.dbg_world[WO.dbg_n] = c->wm;
                        WO.dbg_mesh[WO.dbg_n++] = (u32)g;
                    }
                    if (!measure) continue;
                }
            }
        }
        emit_mesh(out, c->m, c->wm, c->dist, v, 0, c->tint, c->look, c->sv, c->fade);
    }
    st->occ_us = (u32)(oskshim_time_us() - t0);
}

static void occ_load(void) {
    OskPak *pak;
    const OskPakEntry *e = osk_assets_find(osk_synth_key(OSK_ASSET_OCCLUDER, 0, 0, 0), &pak);
    if (!e) return;
    if (e->type != OSK_ASSET_OCCLUDER || e->size < sizeof(OskOccluderHeader) || (e->flags & OSK_PAK_F_LZ4)) {
        OSK_LOGW("world: occluder table entry invalid");
        return;
    }
    u8 *mem = (u8 *)oskshim_alloc(e->size);
    if (!mem) {
        OSK_LOGW("world: no memory for the occluder table (%u bytes)", e->size);
        return;
    }
    const OskOccluderHeader *h = (const OskOccluderHeader *)mem;
    int ok = osk_pak_read_sync(pak, e, 0, mem, e->size) == (s64)e->size && h->magic == OSK_OCCLUDER_MAGIC &&
             h->version == OSK_OCCLUDER_VERSION && h->header_size == sizeof *h && !(h->cell_offset & 3u) &&
             !(h->box_offset & 3u) && !(h->contrib_offset & 3u) &&
             (u64)h->cell_offset + (u64)h->cell_count * sizeof(OskOccluderCell) <= e->size &&
             (u64)h->box_offset + (u64)h->box_count * sizeof(OskOccluderBox) <= e->size &&
             (u64)h->contrib_offset + (u64)h->contrib_count * sizeof(OskOccluderContrib) <= e->size;
    const OskOccluderCell *cells = ok ? (const OskOccluderCell *)(mem + h->cell_offset) : NULL;
    for (u32 i = 0; ok && i < h->cell_count; i++)
        ok = (u64)cells[i].first_box + cells[i].box_count <= h->box_count &&
             (i == 0 || cells[i].cell_form_id > cells[i - 1].cell_form_id);
    if (!ok) {
        OSK_LOGW("world: occluder table unreadable or malformed");
        oskshim_free(mem);
        return;
    }
    WO.mem = mem;
    WO.cells = cells;
    WO.boxes = (const OskOccluderBox *)(mem + h->box_offset);
    WO.contrib = (const OskOccluderContrib *)(mem + h->contrib_offset);
    WO.cell_count = h->cell_count;
    WO.box_count = h->box_count;
    WO.contrib_count = h->contrib_count;
    W.stats.occ_table_cells = h->cell_count;
    W.stats.occ_table_boxes = h->box_count;
    OSK_LOGI("world: occluder table: %u cells, %u boxes, %u KB", h->cell_count, h->box_count, e->size >> 10);
}

void osk_world_set_occlusion(int enabled) { WO.off = !enabled; }

/* ---------------- T-PVS: precomputed visibility (osk/pvs.h, optional pvs.osk) ----------------
 * The table of the open worldspace is read in the background (a city: ~0.5 MB). While the camera stands in a covered
 * sub-voxel, the refs and distant blocks whose bit is 0 are not drawn. No table, another place, changed data: draws as before. */
static struct {
    u8 *mem;
    const OskPvsHeader *h;
    const OskPvsCell *cells;
    const OskPvsView *views;
    const u16 *remap;
    OskStreamId sid;
    u8 *pend;
    u32 pend_size, world;
    u32 gen;         /* changes with every table (CellSlot.pvs_gen; never 0) */
    u8 lod_ok, off;
    const u8 *bits;  /* this build's set, NULL = cull nothing */
    const OskPvsView *last;
} PV = {.gen = 1};

void osk_world_set_pvs(int enabled) { PV.off = !enabled; }

static void pvs_done(void *user, OskStreamId id, OskResult r, void *dst, u32 size) {
    (void)user;
    if (PV.sid != id) { /* the world was closed meanwhile */
        oskshim_free(dst);
        return;
    }
    PV.sid = 0;
    PV.pend = NULL;
    const OskPvsHeader *h = (const OskPvsHeader *)dst;
    const int ok = r == OSK_OK && h->magic == OSK_PVS_MAGIC && h->version == OSK_PVS_VERSION && h->header_size == sizeof *h &&
                   h->world_form_id == PV.world && h->view_xy >= 16.0f && h->view_z >= 16.0f && !(h->view_offset & 7u) &&
                   !(h->cell_offset & 3u) && !(h->remap_offset & 1u) && h->set_bytes == (h->var_count + 7u) / 8u &&
                   (u64)h->remap_offset + (u64)h->bit_count * 2u <= size &&
                   (u64)h->cell_offset + (u64)h->cell_count * sizeof(OskPvsCell) <= size &&
                   (u64)h->view_offset + (u64)h->view_count * sizeof(OskPvsView) <= size &&
                   (u64)h->set_offset + (u64)h->set_count * h->set_bytes <= size &&
                   (u64)h->lod_first_bit + h->lod_count <= h->bit_count;
    if (!ok) {
        OSK_LOGW("world: visibility table unreadable (%d)", (int)r);
        oskshim_free(dst);
        return;
    }
    PV.mem = (u8 *)dst;
    PV.h = h;
    PV.cells = (const OskPvsCell *)(PV.mem + h->cell_offset);
    PV.views = (const OskPvsView *)(PV.mem + h->view_offset);
    PV.remap = (const u16 *)(PV.mem + h->remap_offset);
    u32 bad = 0;
    for (u32 i = 0; i < h->view_count; i++) bad |= PV.views[i].set >= h->set_count;
    for (u32 i = 0; i < h->bit_count; i++) bad |= PV.remap[i] != 0xFFFFu && PV.remap[i] >= h->var_count;
    if (bad) {
        OSK_LOGW("world: visibility table damaged");
        oskshim_free(PV.mem);
        PV.mem = NULL;
        PV.h = NULL;
        return;
    }
    PV.lod_ok = W.hdr && W.hdr->lod_count == h->lod_count && osk_pvs_lod_hash(W.lods, h->lod_count) == h->lod_hash;
    OSK_LOGI("world: visibility table: %u places, %u sets, %u KB%s", h->view_count, h->set_count, size >> 10,
             PV.lod_ok ? "" : " (distant blocks changed: refs only)");
}

static void pvs_close(void) {
    if (PV.sid) {
        OskStreamId id = PV.sid;
        PV.sid = 0; /* a read in progress frees its buffer in pvs_done */
        if (osk_stream_cancel(id) == 1) oskshim_free(PV.pend);
        PV.pend = NULL;
    }
    oskshim_free(PV.mem);
    PV.mem = NULL;
    PV.h = NULL;
    PV.bits = NULL;
    PV.last = NULL;
    if (++PV.gen == 0) PV.gen = 1;
}

static void pvs_open(u32 world_form) {
    pvs_close();
    OskPak *pak;
    const OskPakEntry *e = osk_assets_find(osk_synth_key(OSK_ASSET_PVS, world_form, 0, 0), &pak);
    if (!e || e->type != OSK_ASSET_PVS || e->size < sizeof(OskPvsHeader) || (e->flags & OSK_PAK_F_LZ4)) return;
    u8 *m = (u8 *)oskshim_alloc(e->size);
    if (!m) return;
    PV.world = world_form;
    PV.pend = m;
    PV.sid = osk_stream_request_entry(pak, e, 0, m, e->size, W.cfg.cell_stream_priority + 100000u, pvs_done, NULL);
    if (!PV.sid) {
        oskshim_free(m);
        PV.pend = NULL;
    }
}

/* The set of the camera's place, or NULL. */
static const u8 *pvs_select(const f32 cam[3]) {
    if (!PV.h || PV.off || W.mode != MODE_EXTERIOR) return NULL;
    const f32 fx = cam[0] / PV.h->view_xy, fy = cam[1] / PV.h->view_xy, fz = cam[2] / PV.h->view_z;
    if (!(fabsf(fx) < 30000.0f && fabsf(fy) < 30000.0f && fabsf(fz) < 30000.0f)) return NULL;
    const s32 x = (s32)floorf(fx), y = (s32)floorf(fy), z = (s32)floorf(fz);
    const OskPvsView *v = PV.last;
    if (!v || v->x != x || v->y != y || v->z != z) v = PV.last = osk_pvs_find(PV.views, PV.h->view_count, x, y, z);
    if (!v) return NULL;
    u32 sx = (u32)((fx - (f32)x) * 4.0f), sy = (u32)((fy - (f32)y) * 4.0f), sz = (u32)((fz - (f32)z) * 4.0f);
    if (sx > 3u) sx = 3u;
    if (sy > 3u) sy = 3u;
    if (sz > 3u) sz = 3u;
    if (!((v->covered >> (sx + 4u * sy + 16u * sz)) & 1u)) return NULL;
    return PV.mem + PV.h->set_offset + v->set * PV.h->set_bytes;
}

/* First bit of a loaded cell's refs, NONE when the table does not know this cell's data. */
static u32 pvs_cell_bit(CellSlot *s) {
    if (s->pvs_gen == PV.gen) return s->pvs_bit;
    s->pvs_gen = PV.gen;
    s->pvs_bit = NONE;
    for (u32 i = 0; i < PV.h->cell_count; i++) {
        const OskPvsCell *c = &PV.cells[i];
        if (c->grid_x != s->gx || c->grid_y != s->gy) continue;
        if (c->ref_count == s->ref_total && (u64)c->first_bit + c->ref_count <= PV.h->bit_count &&
            osk_pvs_refs_hash(s->refs, s->ref_total) == c->hash)
            s->pvs_bit = c->first_bit;
        else OSK_LOGW("world: visibility table is older than cell (%d,%d)", s->gx, s->gy);
        break;
    }
    return s->pvs_bit;
}
static inline int pvs_hidden(u32 obj) {
    const u32 b = PV.remap[obj];
    return b != 0xFFFFu && !((PV.bits[b >> 3] >> (b & 7u)) & 1u);
}

/* ---------------- T-NEON2 (Plan #8): NEON software triangle + terrain occlusion ---------------- */
void osk_world_set_occ_neon(int enabled) { WO.neon_on = enabled != 0; }
int osk_world_occ_neon_active(void) { return WO.neon_ready && WO.neon_on && !WO.off; }
int osk_world_occ_neon_test_aabb(const f32 mn[3], const f32 mx[3]) {
    if (WO.off || W.cfg.occlusion_measure) return 0;
    if (WO.neon_ready && WO.neon_on) return osk_occ_neon_test_aabb(mn, mx);
    if (OA.buf && OA.use) {
        const int h = osk_occ_neon_test_pub_aabb(mn, mx, 1.5f);
        return h == 1 || (h == 2 && OA.use_edge);
    }
    return 0;
}

/* The area of a mesh's shape in the table. */
static f32 occ_table_area(u64 key) {
    u32 lo = 0, hi = WO.nm_mesh_count;
    while (lo < hi) {
        const u32 mid = (lo + hi) >> 1;
        if (WO.nm_meshes[mid].mesh_key < key) lo = mid + 1;
        else hi = mid;
    }
    return lo < WO.nm_mesh_count && WO.nm_meshes[lo].mesh_key == key ? WO.nm_meshes[lo].area_score : 0.f;
}

static void occ_neon_load(void) {
    OskPak *pak;
    const OskPakEntry *e = osk_assets_find(osk_synth_key(OSK_ASSET_OCCMESH, 0, 0, 0), &pak);
    if (!e) return;
    if (e->type != OSK_ASSET_OCCMESH || e->size < sizeof(OskOccMeshHeader) || (e->flags & OSK_PAK_F_LZ4)) {
        OSK_LOGW("world: occmesh table entry invalid");
        return;
    }
    u8 *mem = (u8 *)oskshim_alloc(e->size);
    if (!mem) {
        OSK_LOGW("world: no memory for occmesh table (%u bytes)", e->size);
        return;
    }
    const OskOccMeshHeader *h = (const OskOccMeshHeader *)mem;
    int ok = osk_pak_read_sync(pak, e, 0, mem, e->size) == (s64)e->size && h->magic == OSK_OCCMESH_MAGIC &&
             h->version == OSK_OCCMESH_VERSION && h->header_size == sizeof *h && !(h->mesh_offset & 3u) &&
             !(h->vert_offset & 3u) && !(h->tri_offset & 1u) && !(h->cell_offset & 3u) &&
             (u64)h->mesh_offset + (u64)h->mesh_count * sizeof(OskOccMeshEntry) <= e->size &&
             (u64)h->vert_offset + (u64)h->vert_count * 3u * sizeof(f32) <= e->size &&
             (u64)h->tri_offset + (u64)h->tri_count * 3u * sizeof(u16) <= e->size &&
             (u64)h->cell_offset + (u64)h->cell_count * sizeof(OskOccTerrainCell) <= e->size;
    if (!ok) {
        OSK_LOGW("world: occmesh table unreadable or malformed");
        oskshim_free(mem);
        return;
    }
    if (!osk_occ_neon_init()) { /* raster / Hi-Z buffers (~150 KB heap, only while occ_neon is on) */
        OSK_LOGW("world: no memory for the occ_neon buffers");
        oskshim_free(mem);
        return;
    }
    WO.nm_mem = mem;
    WO.nm_meshes = (const OskOccMeshEntry *)(mem + h->mesh_offset);
    WO.nm_verts = (const f32 *)(mem + h->vert_offset);
    WO.nm_tris = (const u16 *)(mem + h->tri_offset);
    WO.nm_terr = (const OskOccTerrainCell *)(mem + h->cell_offset);
    WO.nm_mesh_count = h->mesh_count;
    WO.nm_vert_count = h->vert_count;
    WO.nm_tri_count = h->tri_count;
    WO.nm_terr_count = h->cell_count;
    osk_res_set_occluder_have(occ_table_area);
    OSK_LOGI("T-NEON2: occmesh loaded (%u meshes, %u verts, %u tris, %u terrain cells, %u KB)", h->mesh_count,
             h->vert_count, h->tri_count, h->cell_count, e->size >> 10);
}

typedef struct OccNeonPick {
    u32 cand_idx;
    u16 occ_idx;
    f32 score;
} OccNeonPick;

static int cmp_occ_pick(const void *a, const void *b) {
    f32 sa = ((const OccNeonPick *)a)->score, sb = ((const OccNeonPick *)b)->score;
    return (sa < sb) - (sa > sb);
}

/* ---------------- T-CORE3: the same test on another thread, used from the next frame on ---------------- */
#define OA_MOVE 12.0f      /* tighter camera drift bound so parallax never falsely hides visible walls/props */
#define OA_AGE 3u          /* builds */
#define OA_STEP 100.0f     /* longest step per build that counts as movement */
#define OA_NEAR 384.0f     /* nearer occluders are cut off: a small step changes what they hide too much */
#define OA_PAD 3.0f        /* conservative test rectangle growth, buffer pixels */

void osk_world_set_occ_async(u32 core_mask) { OA.cores = core_mask; }
void osk_world_set_occ_rest(int rest) { OA.rest = rest; }

static inline int oa_hidden(u32 stamp) {
    return OA.use && (stamp >> 2) == OA.id && ((stamp & 3u) == 1u || ((stamp & 3u) == 2u && OA.use_edge));
}

static void oa_drop(void) { /* the world closes: results of anything in flight are for objects that are gone */
    OA.gen++;
    OA.id = 0;
    OA.use = OA.fill = 0;
}

static void oa_take_results(void) {
    const OskOccAsync *b = OA.buf;
    OA.jobs++;
    OA.us_sum += b->us;
    OA.hid_sum += b->hidden;
    if (b->us > OA.us_max) OA.us_max = b->us;
    if (OA.jobs % 1800u == 0u) {
        OSK_LOGI("T-CORE3: 1800 jobs, %u us mean, %u us max, %u objects hidden per job, %u builds without a fresh answer",
                 (u32)(OA.us_sum / 1800u), OA.us_max, (u32)(OA.hid_sum / 1800u), OA.skipped);
        OA.us_sum = OA.hid_sum = 0;
        OA.us_max = OA.skipped = 0;
    }
    if (OA.buf_gen != OA.gen) return; /* another world */
    OA.id = ++OA.next_id & 0x3FFFFFFFu;
    if (!OA.id) OA.id = OA.next_id = 1;
    OA.age = 0;
    memcpy(OA.vp, OA.buf_vp, sizeof OA.vp);
    memcpy(OA.cam, OA.buf_cam, sizeof OA.cam);
    for (u32 k = 0; k < b->count; k++) {
        const OskOccAsyncObj *o = &b->obj[k];
        if (!o->hidden) continue;
        const u32 stamp = (OA.id << 2) | o->hidden;
        if (o->lod) {
            if (o->index < OA.lod_cap) OA.lod_hid[o->index] = stamp;
        } else {
            const CellSlot *s = &W.cells[o->slot];
            if (s->used && s->cstate == C_READY && s->occ_hid && s->occ_hid == o->tag && s->t_ready == o->t_ready && o->index < s->n4)
                s->occ_hid[o->index] = stamp;
        }
    }
}

/* Whether the answer there is stays good until one asked for in the next build comes: then nothing is collected in this one (which
 * costs a millisecond and more in a town). While he turns, new things come into view that no answer knows: every second build. */
static int oa_lasts(const OskFrameView *v) {
    const u32 delay = OA.delay ? OA.delay : 1u;
    if (!OA.id || OA.age + delay >= OA_AGE) return 0;
    f32 l2 = 0.0f, d2 = 0.0f;
    for (u32 k = 0; k < 3; k++) {
        const f32 d = v->cam_pos[k] + (v->cam_pos[k] - OA.prev_cam[k]) * (f32)delay - OA.cam[k];
        l2 += d * d;
    }
    for (u32 r = 0; r < 2; r++)
        for (u32 c = 0; c < 3; c++) {
            const f32 d = v->view_proj[r * 4 + c] - OA.vp[r * 4 + c];
            d2 += d * d;
        }
    return l2 <= OA_MOVE * OA_MOVE && (d2 < 0.008f * 0.008f || OA.sent < 2u);
}

static void oa_begin(const OskFrameView *v) {
    OA.use = OA.use_edge = OA.fill = 0;
    const u64 now = oskshim_time_us();
    const u32 since = now - OA.begun < 33333u ? now - OA.begun > 16667u ? (u32)(now - OA.begun) : 16667u : 33333u;
    OA.begun = now;
    OA.frame_us = OA.frame_us ? (OA.frame_us * 15u + since) / 16u : since;
    OA.sent++;
    if (!OA.buf || (W.mode != MODE_EXTERIOR && W.mode != MODE_INTERIOR) || WO.off || WO.neon_on || v->local_map) return;
    const int st = osk_occ_async_poll();
    if (st < 0) { /* the test of an earlier build is still running */
        OA.skipped++;
        OA.stall_frames++;
        if (OA.stall_frames == 60u || OA.stall_frames == 120u) osk_occ_async_stalled(OA.stall_frames == 120u);
        if (OA.stall_frames == 120u) osk_res_move_occluders();
        if (OA.stall_frames == 300u) {
            OSK_LOGW("T-CORE3: the occlusion thread has not answered for 300 frames; drawing everything");
            osk_occ_async_stalled(0);
        }
    } else {
        if (OA.stall_frames >= 300u) OSK_LOGI("T-CORE3: the occlusion thread answers again");
        OA.stall_frames = 0;
        if (st > 0) {
            OA.delay = OA.sent;
            OA.buf->most_tris = osk_occ_async_fit(OA.buf->most_tris, OA.buf->us, OA.frame_us);
            oa_take_results();
            osk_occ_neon_publish();
        }
        osk_res_keep_shapes(0);
        if (W.hdr && W.hdr->lod_count > OA.lod_cap) {
            u32 *p = (u32 *)oskshim_alloc((size_t)W.hdr->lod_count * sizeof(u32)); /* zeroed */
            if (p) {
                oskshim_free(OA.lod_hid);
                OA.lod_hid = p;
                OA.lod_cap = W.hdr->lod_count;
            }
        }
        OA.fill = OA.rest ? OA.sent >= 12u : !oa_lasts(v);
        OA.buf_gen = OA.gen;
        /* looked at from where the camera will be when the answer is used: as many more steps like the last one as the last answer took */
        const f32 ahead = OA.delay > 3u ? 3.0f : OA.delay ? (f32)OA.delay : 1.0f;
        f32 step[3], l2 = 0.0f;
        for (u32 k = 0; k < 3; k++) step[k] = v->cam_pos[k] - OA.prev_cam[k], l2 += step[k] * step[k];
        const f32 steps = l2 > OA_STEP * OA_STEP ? 0.0f : ahead; /* (a jump is no movement) */
        for (u32 k = 0; k < 3; k++) step[k] *= steps;
        memcpy(OA.buf_vp, v->view_proj, sizeof OA.buf_vp);
        for (u32 k = 0; k < 3; k++) OA.buf_cam[k] = v->cam_pos[k] + step[k];
        for (u32 r = 0; r < 4; r++)
            OA.buf_vp[r * 4 + 3] -= OA.buf_vp[r * 4] * step[0] + OA.buf_vp[r * 4 + 1] * step[1] + OA.buf_vp[r * 4 + 2] * step[2];
        const f32 step_d = sqrtf(l2) * ahead;
        f32 near_w = W.mode == MODE_INTERIOR ? (96.0f + step_d * 14.0f) : (160.0f + step_d * 16.0f);
        if (near_w > OA_NEAR) near_w = OA_NEAR;
        if (v->z_near > near_w) near_w = v->z_near;
        if (OA.fill) osk_occ_async_reset(OA.buf, OA.buf_vp, OA.buf_cam, near_w, OA_PAD), osk_res_keep_shapes(1);
    }
    memcpy(OA.prev_cam, v->cam_pos, sizeof OA.prev_cam);
    if (OA.id && (OA.rest || OA.age++ < OA_AGE)) {
        const f32 dx = v->cam_pos[0] - OA.cam[0], dy = v->cam_pos[1] - OA.cam[1], dz = v->cam_pos[2] - OA.cam[2];
        f32 d2 = 0.0f; /* turning: for what was not all on the screen */
        for (u32 r = 0; r < 2; r++)
            for (u32 c = 0; c < 3; c++) {
                const f32 d = v->view_proj[r * 4 + c] - OA.vp[r * 4 + c];
                d2 += d * d;
            }
        /* What is hidden from a place stays so whichever way he looks: only the place counts. (Until 1.3 turning dropped the
         * answers, and all that was behind a wall was drawn just when he looked around.) */
        OA.use = dx * dx + dy * dy + dz * dz <= OA_MOVE * OA_MOVE;
        OA.use_edge = OA.use && d2 < 0.008f * 0.008f;
    }
}

/* Its own shape, up to some hundred triangles, or the table's of at most 96: which one, by how much of the picture it hides. */
static int occ_own(f32 area, f32 dist) { return area >= 0.2f * (dist * dist + 2500.0f); }

/* One drawable ref of this build (`full` = drawn where and how the cell has it: it may hide others). */
static void oa_add_ref_bounds(u32 ci, u32 i, u32 mi, OskResMesh m, const f32 bmin[3], const f32 bmax[3], const f32 *wm, f32 dist, int full) {
    /* (an activator, a container or what a quest switches hides too, as long as the cell draws it at rest: the front of the
     * Forgotten Vale's castle is part of an activator of 29 shapes, and the hall behind it was all drawn, 22 ms of it) */
    const u16 bad_flags = OSK_REFF_MARKER | OSK_REFF_FLORA | OSK_REFF_LIGHT | OSK_REFF_DISABLED | OSK_REFF_BATCHED | OSK_REFF_DOOR;
    const CellSlot *s = &W.cells[ci];
    if (!s->occ_hid || OA.buf->count >= OSK_OCC_ASYNC_MAX) return;
    OskOccAsyncObj *o = &OA.buf->obj[OA.buf->count];
    for (u32 a = 0; a < 3; a++) o->mn[a] = bmin[a] - 4.0f, o->mx[a] = bmax[a] + 4.0f;
    memcpy(o->world, wm, sizeof o->world);
    o->tag = s->occ_hid;
    o->t_ready = s->t_ready;
    o->slot = (u16)ci;
    o->index = i;
    o->lod = o->hidden = 0;
    o->score = 0.0f;
    o->parts = NULL;
    o->part_count = 0;
    const OskCellRef *r = &s->refs[s->ref_src[i]];
    const u16 oi = s->mesh_occ ? s->mesh_occ[mi] : 0xFFFFu;
    if (full && !(r->flags & bad_flags)) {
        const f32 sc = r->scale > 0.0f ? r->scale : 1.0f;
        OskResMeshOcc own;
        /* (its surfaces are some eight times half its box at the most: what is too small by far is not looked up, its shape
         * lies in a place of its own in memory) */
        const f32 ex = bmax[0] - bmin[0], ey = bmax[1] - bmin[1], ez = bmax[2] - bmin[2], most = 8.0f * sc * sc * (ex * ey + ey * ez + ez * ex);
        if (most < 0.008f * (dist * dist + 2500.0f)) {
            /* hides too little to be used */
        } else if (oi < WO.nm_mesh_count && !(m && occ_own(most, dist) && osk_res_mesh_occ(m, &own) && occ_own(own.area_score * sc * sc, dist))) {
            const OskOccMeshEntry *oe = &WO.nm_meshes[oi];
            o->score = oe->area_score * sc * sc / (dist * dist + 2500.0f);
            o->verts = WO.nm_verts + oe->first_vert * 3u;
            o->tris = WO.nm_tris + oe->first_tri * 3u;
            o->vert_count = (u16)oe->vert_count;
            o->tri_count = (u16)oe->tri_count;
        } else if (m) {
            OskResMeshOcc mo;
            if (osk_res_mesh_occ(m, &mo)) {
                const f32 score = mo.area_score * sc * sc / (dist * dist + 2500.0f);
                if (score >= 0.008f) {
                    o->score = score;
                    o->verts = mo.verts;
                    o->tris = mo.tris;
                    o->parts = mo.parts;
                    o->part_count = mo.part_count;
                    o->vert_count = mo.vert_count;
                    o->tri_count = mo.tri_count;
                }
            }
        }
    }
    OA.buf->count++;
}

static void oa_add_lod(u32 entry, const f32 mn[3], const f32 mx[3]) {
    if (entry >= OA.lod_cap || OA.buf->count >= OSK_OCC_ASYNC_MAX) return;
    OskOccAsyncObj *o = &OA.buf->obj[OA.buf->count++];
    memcpy(o->mn, mn, sizeof o->mn);
    memcpy(o->mx, mx, sizeof o->mx);
    o->index = entry;
    o->lod = 1;
    o->hidden = 0;
    o->score = 0.0f;
}

static void oa_submit(const OskFrameView *v) {
    OA.fill = 0;
    for (u32 ci = 0; ci < W.max_cells && OA.buf->terr_count < OSK_OCC_ASYNC_TERR; ci++) {
        const CellSlot *s = &W.cells[ci];
        if (!s->used || s->cstate != C_READY || !s->terrain || !osk_res_terrain_gpu(s->terrain)) continue;
        if (land_hide_mask(s->gx, s->gy)) continue; /* the land is not (all) drawn here */
        const f32 *th = NULL;
        f32 tz_min = 0.0f, tz_max = 0.0f;
        if (s->occ_terr >= 0) {
            const OskOccTerrainCell *tc = &WO.nm_terr[s->occ_terr];
            th = tc->h;
            tz_min = tc->z_min;
            tz_max = tc->z_max;
        } else {
            th = osk_res_terrain_occ(s->terrain, &tz_min, &tz_max);
        }
        if (!th) continue;
        const f32 x0 = (f32)s->gx * OSK_CELL_SIZE, y0 = (f32)s->gy * OSK_CELL_SIZE;
        const f32 mn[3] = {x0, y0, tz_min}, mx[3] = {x0 + OSK_CELL_SIZE, y0 + OSK_CELL_SIZE, tz_max};
        if (osk_frustum_aabb(&W.frustum, mn, mx) == OSK_CULL_OUT) continue;
        const f32 dx = x0 + 2048.0f - v->cam_pos[0], dy = y0 + 2048.0f - v->cam_pos[1];
        if (dx * dx + dy * dy > (OSK_CELL_SIZE * 3.0f) * (OSK_CELL_SIZE * 3.0f)) continue;
        OskOccAsyncTerr *t = &OA.buf->terr[OA.buf->terr_count++];
        t->x0 = x0;
        t->y0 = y0;
        memcpy(t->h, th, sizeof t->h);
    }
    for (u32 ci = 0; ci < W.max_cells && OA.buf->plane_count < OSK_OCC_ASYNC_PLANES; ci++) {
        const CellSlot *s = &W.cells[ci];
        if (!s->used || s->cstate != C_READY || !s->info.prims || !s->info.prim_count) continue;
        if (W.mode == MODE_EXTERIOR) {
            const f32 dx = (f32)s->gx * OSK_CELL_SIZE + 2048.0f - v->cam_pos[0];
            const f32 dy = (f32)s->gy * OSK_CELL_SIZE + 2048.0f - v->cam_pos[1];
            if (dx * dx + dy * dy > (OSK_CELL_SIZE * 2.5f) * (OSK_CELL_SIZE * 2.5f)) continue;
        }
        for (u32 k = 0; k < s->info.prim_count && OA.buf->plane_count < OSK_OCC_ASYNC_PLANES; k++) {
            const OskCellPrim *p = &s->info.prims[k];
            if (p->kind != OSK_PRIM_PLANE) continue;
            if (p->ref_index < s->info.ref_count &&
                (s->refs[p->ref_index].flags & (OSK_REFF_DISABLED | OSK_REFF_ENABLE_PARENT)))
                continue;
            const int is_box = (p->prim_type == 1u);
            const int is_quad = ((p->prim_type == 3u || p->prim_type == 4u) && fabsf(p->extents[1]) <= 4.0f);
            if (!is_box && !is_quad) continue;
            const f32 hx = fabsf(p->extents[0]) - 8.0f;
            const f32 hy = is_box ? (fabsf(p->extents[1]) - 8.0f) : 0.0f;
            const f32 hz = fabsf(p->extents[2]) - 8.0f;
            if (is_box ? (hx < 16.0f || hy < 16.0f || hz < 16.0f) : (hx < 24.0f || hz < 24.0f)) continue;
            f32 obb[16], aabb[6];
            obb_from(p->world, p->extents, obb, aabb);
            if (osk_frustum_aabb(&W.frustum, aabb, aabb + 3) == OSK_CULL_OUT) continue;
            if (obb_touches(obb, v->cam_pos[0], v->cam_pos[1], v->cam_pos[2], 48.0f)) continue;
            OskOccAsyncPlane *pl = &OA.buf->planes[OA.buf->plane_count++];
            memcpy(pl->world, p->world, sizeof pl->world);
            pl->ext[0] = hx;
            pl->ext[1] = hy;
            pl->ext[2] = hz;
            pl->is_box = (u8)is_box;
        }
    }
    osk_occ_async_submit();
    OA.sent = 0;
}

static void occ_neon_cull_and_emit(const OskFrameView *v, OskDrawList *out, u32 ncand) {
    OskWorldStats *st = &W.stats;
    u64 t0 = oskshim_time_us();
    osk_occ_neon_begin(v->view_proj, v->cam_pos, v->z_near > 0.0f ? v->z_near : 1.0f);

    /* (the test on the game's own thread is for the Mac: this list is not made on the Vita) */
    static OskOccAsyncObj *s_obj;
    if (!s_obj) s_obj = (OskOccAsyncObj *)oskshim_alloc(OCC_CAND_MAX * sizeof *s_obj);
    if (!s_obj) return;
    if (ncand > OCC_CAND_MAX) ncand = OCC_CAND_MAX;

    const u16 bad_flags = OSK_REFF_MARKER | OSK_REFF_FLORA | OSK_REFF_LIGHT | OSK_REFF_DISABLED | OSK_REFF_BATCHED | OSK_REFF_DOOR; /* (as in oa_add_ref_bounds) */
    u32 nobj = 0;
    for (u32 k = 0; k < ncand; k++) {
        const OccCand *c = &WO.cand[k];
        const CellSlot *s = &W.cells[c->slot];
        if (!s->ref_stamp) continue;
        u32 ri = s->ref_src[c->i];
        if (s->ref_stamp[ri] != WO.build) continue; /* not drawn at full scale */
        if (s->refs[ri].flags & bad_flags) continue;
        const u16 oi = s->mesh_occ ? s->mesh_occ[s->ref_mesh[c->i]] : 0xFFFFu;
        const f32 sc = s->refs[ri].scale > 0.0f ? s->refs[ri].scale : 1.0f;
        OskResMeshOcc own;
        const int have = c->m && osk_res_mesh_occ(c->m, &own);
        OskOccAsyncObj *o = &s_obj[nobj];
        memset(o, 0, sizeof *o);
        memcpy(o->world, c->wm, sizeof o->world);
        if (oi < WO.nm_mesh_count && !(have && occ_own(own.area_score * sc * sc, c->dist))) {
            const OskOccMeshEntry *oe = &WO.nm_meshes[oi];
            o->score = oe->area_score, o->verts = WO.nm_verts + oe->first_vert * 3u, o->tris = WO.nm_tris + oe->first_tri * 3u;
            o->vert_count = (u16)oe->vert_count, o->tri_count = (u16)oe->tri_count;
        } else if (have) {
            o->score = own.area_score, o->verts = own.verts, o->tris = own.tris, o->parts = own.parts;
            o->vert_count = own.vert_count, o->tri_count = own.tri_count, o->part_count = own.part_count;
        } else continue;
        o->score *= sc * sc / (c->dist * c->dist + 2500.0f);
        nobj += o->score >= 0.008f;
    }
    st->occ_boxes_considered = nobj;
    st->occ_boxes_used = osk_occ_draw_best(s_obj, nobj, v->cam_pos, v->z_near > 0.0f ? v->z_near : 1.0f, OSK_OCC_ASYNC_TRIS_MOST, NULL);

    /* Conservative coarse 5x5 terrain cells (closest in-frustum loaded cells with terrain; dynamic fallback covers
     * non-Tamriel worldspaces like Karthspire, WhiterunWorld, SolitudeWorld, RiftenWorld, Sovngarde, SkuldafnWorld). */
    {
        u32 terr_used = 0;
        for (u32 ci = 0; ci < W.max_cells && terr_used < 9u; ci++) {
            const CellSlot *s = &W.cells[ci];
            if (!s->used || s->cstate != C_READY || !s->terrain) continue;
            if (!osk_res_terrain_gpu(s->terrain)) continue; /* terrain not drawn this frame */
            if (land_hide_mask(s->gx, s->gy)) continue;     /* hidden land (cities/caves) must never occlude */
            const f32 *th = NULL;
            f32 tz_min = 0.0f, tz_max = 0.0f;
            if (s->occ_terr >= 0) {
                const OskOccTerrainCell *tc = &WO.nm_terr[s->occ_terr];
                th = tc->h;
                tz_min = tc->z_min;
                tz_max = tc->z_max;
            } else {
                th = osk_res_terrain_occ(s->terrain, &tz_min, &tz_max);
            }
            if (!th) continue;
            f32 x0 = (f32)s->gx * OSK_CELL_SIZE, y0 = (f32)s->gy * OSK_CELL_SIZE;
            f32 mn[3] = {x0, y0, tz_min}, mx[3] = {x0 + OSK_CELL_SIZE, y0 + OSK_CELL_SIZE, tz_max};
            if (osk_frustum_aabb(&W.frustum, mn, mx) == OSK_CULL_OUT) continue;
            f32 dx = x0 + 2048.0f - v->cam_pos[0], dy = y0 + 2048.0f - v->cam_pos[1];
            if (dx * dx + dy * dy > (OSK_CELL_SIZE * 3.0f) * (OSK_CELL_SIZE * 3.0f)) continue;
            if (osk_occ_neon_add_terrain(x0, y0, th)) {
                terr_used++;
                st->occ_boxes_used++;
            }
        }
    }

    osk_occ_neon_finish();
    osk_occ_neon_publish();
    WO.neon_ready = st->occ_boxes_used > 0;

    int measure = W.cfg.occlusion_measure != 0;
    for (u32 k = 0; k < ncand; k++) {
        const OccCand *c = &WO.cand[k];
        if (WO.neon_ready && c->m) {
            const OskResSubmeshInfo *subs;
            u32 n;
            OskGpuMesh g = osk_res_mesh_draw_info(c->m, &subs, &n, NULL);
            f32 mn[3], mx[3];
            if (g && osk_res_mesh_bounds(c->m, mn, mx)) {
                st->occ_refs_tested++;
                for (int a = 0; a < 3; a++) mn[a] -= 4.0f, mx[a] += 4.0f;
                if (osk_occ_neon_test_obb(c->wm, mn, mx)) {
                    st->occ_refs_culled++;
                    st->occ_draws_culled += n;
                    if (measure && WO.dbg_world && WO.dbg_n < OCC_CAND_MAX) {
                        WO.dbg_world[WO.dbg_n] = c->wm;
                        WO.dbg_mesh[WO.dbg_n++] = (u32)g;
                    }
                    if (!measure) continue;
                }
            }
        }
        emit_mesh(out, c->m, c->wm, c->dist, v, 0, c->tint, c->look, c->sv, c->fade);
    }
    st->occ_us = (u32)(oskshim_time_us() - t0);
}

/* Conservative 1D azimuthal terrain-ridge horizon culler for far horizon blocks (L16/L32 > 16 cells):
 * Stamps guaranteed terrain floor (z_min - 256) of nearby cells (1.5..15 cells) into 128 azimuth bins, shrinking
 * angular spans inward by 1 bin so edges never over-occlude. Queries expand outward by 1 bin and test bmax[2] + 512
 * against the minimum horizon elevation across the span -> zero false positives, culls blocks hidden behind mountain
 * ranges (e.g. Helgen valley) in ~3 us with zero extra data. */
#define HORIZ_BINS 128u
#define HORIZ_TWO_PI 6.28318530718f
static f32 s_horiz_elev[HORIZ_BINS];
static int s_horiz_valid;
static f32 s_horiz_cam[3];

static void horiz_build(const f32 cam[3]) {
    s_horiz_valid = 0;
    if (W.mode != MODE_EXTERIOR || !W.hdr || !W.cells_idx || !(W.cfg.lod_obj_radius_cells > 0.0f)) return;
    for (u32 b = 0; b < HORIZ_BINS; b++) s_horiz_elev[b] = -1e9f;
    s_horiz_cam[0] = cam[0]; s_horiz_cam[1] = cam[1]; s_horiz_cam[2] = cam[2];
    const s32 cgx = (s32)floorf(cam[0] / OSK_CELL_SIZE), cgy = (s32)floorf(cam[1] / OSK_CELL_SIZE);
    const f32 inv_2pi = (f32)HORIZ_BINS / HORIZ_TWO_PI;
    /* Stamp conservative 2x2-cell terrain floor tiles (min z_min of all 4 cells) from 2..14 cells so every tile spans
     * multiple azimuth bins without gaps while staying strictly below actual terrain elevation. */
    for (s32 gy = (cgy - 12) & ~1; gy <= cgy + 12; gy += 2) {
        for (s32 gx = (cgx - 12) & ~1; gx <= cgx + 12; gx += 2) {
            s32 dgx = gx + 1 - cgx, dgy = gy + 1 - cgy;
            if (dgx * dgx + dgy * dgy < 4 || dgx * dgx + dgy * dgy > 196) continue;
            f32 z_fl = 1e30f;
            int ok = 1;
            for (int oy = 0; oy < 2 && ok; oy++) {
                for (int ox = 0; ox < 2; ox++) {
                    u32 e = grid_entry(gx + ox, gy + oy);
                    if (e == NONE || !(W.cells_idx[e].flags & OSK_CELLF_HAS_TERRAIN)) { ok = 0; break; }
                    if (W.cells_idx[e].z_min < z_fl) z_fl = W.cells_idx[e].z_min;
                }
            }
            if (!ok) continue;
            z_fl -= 256.0f;
            if (z_fl < cam[2] - 6000.0f) continue;
            f32 x0 = (f32)gx * OSK_CELL_SIZE - cam[0], y0 = (f32)gy * OSK_CELL_SIZE - cam[1];
            f32 x1 = x0 + 2.0f * OSK_CELL_SIZE, y1 = y0 + 2.0f * OSK_CELL_SIZE;
            f32 d_near, d_far;
            osk_rect_dist_range(x0, y0, x1, y1, &d_near, &d_far);
            if (d_far < 2.0f * OSK_CELL_SIZE || d_far > 15.5f * OSK_CELL_SIZE) continue;
            /* floor elevation: a floor below the camera is lowest (most negative) at the tile's NEAR edge */
            f32 el = osk_horiz_elev_floor(z_fl - cam[2], d_near, d_far);
            f32 ang[4] = {atan2f(y0, x0), atan2f(y0, x1), atan2f(y1, x0), atan2f(y1, x1)};
            f32 a0 = ang[0], a1 = ang[0];
            for (int c = 1; c < 4; c++) {
                f32 da = ang[c] - ang[0];
                if (da > 3.14159265f) da -= HORIZ_TWO_PI;
                else if (da < -3.14159265f) da += HORIZ_TWO_PI;
                f32 ac = ang[0] + da;
                if (ac < a0) a0 = ac;
                if (ac > a1) a1 = ac;
            }
            /* Only stamp bins fully covered by the 2x2 cell interior (ceil..floor-1). */
            s32 b0 = (s32)ceilf((a0 + 3.14159265f) * inv_2pi);
            s32 b1 = (s32)floorf((a1 + 3.14159265f) * inv_2pi) - 1;
            for (s32 b = b0; b <= b1; b++) {
                u32 idx = (u32)((b % (s32)HORIZ_BINS + (s32)HORIZ_BINS) % (s32)HORIZ_BINS);
                if (el > s_horiz_elev[idx]) s_horiz_elev[idx] = el;
            }
        }
    }
    s_horiz_valid = 1;
}

int w_horizon_occluded(const f32 mn[3], const f32 mx[3]) {
    if (!s_horiz_valid) return 0;
    f32 x0 = mn[0] - s_horiz_cam[0], y0 = mn[1] - s_horiz_cam[1];
    f32 x1 = mx[0] - s_horiz_cam[0], y1 = mx[1] - s_horiz_cam[1];
    f32 d_min, d_max;
    osk_rect_dist_range(x0, y0, x1, y1, &d_min, &d_max);
    if (d_min < 16.0f * OSK_CELL_SIZE) return 0; /* strictly beyond max ridge distance (15 cells) */
    /* top elevation: a top below the camera (downhill) is highest (least negative) at the block's FAR edge */
    f32 top_el = osk_horiz_elev_top(mx[2] + 512.0f - s_horiz_cam[2], d_min, d_max);
    f32 ang[4] = {atan2f(y0, x0), atan2f(y0, x1), atan2f(y1, x0), atan2f(y1, x1)};
    f32 a0 = ang[0], a1 = ang[0];
    for (int c = 1; c < 4; c++) {
        f32 da = ang[c] - ang[0];
        if (da > 3.14159265f) da -= HORIZ_TWO_PI;
        else if (da < -3.14159265f) da += HORIZ_TWO_PI;
        f32 ac = ang[0] + da;
        if (ac < a0) a0 = ac;
        if (ac > a1) a1 = ac;
    }
    if (a1 - a0 >= 3.0f) return 0;
    const f32 inv_2pi = (f32)HORIZ_BINS / HORIZ_TWO_PI;
    s32 b0 = (s32)floorf((a0 + 3.14159265f) * inv_2pi) - 1; /* expand outward by 1 bin */
    s32 b1 = (s32)floorf((a1 + 3.14159265f) * inv_2pi) + 1;
    f32 min_h = 1e9f;
    for (s32 b = b0; b <= b1; b++) {
        u32 idx = (u32)((b % (s32)HORIZ_BINS + (s32)HORIZ_BINS) % (s32)HORIZ_BINS);
        if (s_horiz_elev[idx] < min_h) min_h = s_horiz_elev[idx];
    }
    return top_el < min_h;
}

u32 osk_world_build_draws(const OskFrameView *v, OskDrawList *out) {
    if (!W.initialized || W.mode == MODE_CLOSED || !out) return 0;
    u64 t0 = oskshim_time_us();
    W.build_now = t0;
    W.build_t[(W.frame + 1u) & 511u] = t0; /* T-P5: stamp W.frame + 1 = the first-visible stamps of this build */
    u32 start = out->count;
    if (v && !v->local_map) {
        f32 fx = -v->view[8], fy = -v->view[9];
        f32 fl = sqrtf(fx * fx + fy * fy);
        if (fl > 0.01f) {
            W.look_fwd[0] += (fx / fl - W.look_fwd[0]) * 0.15f;
            W.look_fwd[1] += (fy / fl - W.look_fwd[1]) * 0.15f;
        }
    }
    OskWorldStats *st = &W.stats;
    st->cells_tested = st->cells_culled = st->cells_inside = st->cells_ring_hidden = 0;
    st->refs_tested = st->refs_visible = st->refs_culled_frustum = st->refs_culled_size = st->refs_pending = 0;
    st->draws = st->draws_overflow = st->draws_terrain = st->draws_lod = st->lod_culled = st->draws_emit = st->billboards = 0;
    st->lod_cut_draws = st->lod_waiting = 0;
    W.stats.refs_shaded = 0;
    st->batches_tested = st->batches_visible = st->batch_draws = st->batch_lod = st->refs_batched = 0;
    st->refs_placeholder = st->refs_wait_tex = st->refs_low_mip = st->refs_fading = st->refs_range_fading = 0;
    st->occ_boxes_considered = st->occ_boxes_used = st->occ_refs_tested = st->occ_refs_culled = st->occ_draws_culled = 0;
    st->occ_us = 0;
    memset(st->occ_reject, 0, sizeof st->occ_reject);
    W.fade_mtx_count = 0;
    W.mtx_flip ^= 1u;
    W.fade_mtx = W.fade_mem ? W.fade_mem + W.mtx_flip * FADE_MTX_MAX : NULL;
    WO.dbg_n = 0;
    WO.neon_ready = 0;
    if (++WO.build == 0) WO.build = 1;
    int occ_neon = (W.mode == MODE_EXTERIOR || W.mode == MODE_INTERIOR) && WO.neon_on && !WO.off && WO.cand;
    /* T-CORE3 -> T-NEON2 switch: the async job rasterises into the same occ_neon buffers on its own thread. While one
     * is still in flight the same-frame test stays off (nothing here waits for it); its result is dropped. */
    if (occ_neon && OA.buf && osk_occ_async_poll() < 0) occ_neon = 0;
    int occ_box = !occ_neon && W.mode == MODE_EXTERIOR && WO.box_count && !WO.off && W.cfg.occlusion_enabled && WO.cand;
    if (v->local_map) occ_neon = occ_box = 0;
    int occ_on = occ_neon || occ_box;
    oa_begin(v); /* T-CORE3 */
    u32 ncand = 0;
    PV.bits = v->local_map ? NULL : pvs_select(v->cam_pos);

    osk_frustum_from_matrix(&W.frustum, v->view_proj);
    f32 fov = v->fov_y > 0.01f ? v->fov_y : 1.134f;
    W.proj_scale = W.cfg.viewport_height / (2.0f * tanf(fov * 0.5f));
    f32 kpx = W.cfg.min_screen_px / W.proj_scale;
    OskCullParams cp;
    cp.frustum = &W.frustum;
    cp.cam[0] = v->cam_pos[0];
    cp.cam[1] = v->cam_pos[1];
    cp.cam[2] = v->cam_pos[2];
    cp.size_k = kpx * kpx;

    int rooms_on = !v->local_map && rooms_update(v->cam_pos, v->view_proj);
    {
        static const f32 xs[OSK_SUNSHADE_HOURS] = OSK_SUNSHADE_X;
        const f32 x = v->sun_dir[2] > 0.05f ? v->sun_dir[0] / v->sun_dir[2] * 150.f : 0.f;
        u32 h = W.shade_hour;
        for (u32 i = 0; i < OSK_SUNSHADE_HOURS; i++)
            if (fabsf(xs[i] - x) + 8.f < fabsf(xs[h] - x)) h = i;
        W.shade_hour = h;
        if (!v->local_map) {
            if (g_osk_render_sync) s_sv_due = 1; /* defer GPU alloc/free to idle window after rt_sync (fixes 18 ms stall) */
            else w_sunverts_update(W.mode == MODE_EXTERIOR ? W.world_form : 0, v->cam_pos);
        }
    }
    st->refs_culled_range = 0;
    /* Camera FOV LOD scale C computed ONCE per frame in view setup (1 multiply; 0.000 ms per-object overhead!). */
    W.cam_lod_scale = osk_world_compute_fov_lod_scale(v->proj[5]);
    const f32 inv_cam_c = 1.0f / W.cam_lod_scale;
    const f32 ctx_o = W.ctx_mult_obj > 0.f ? W.ctx_mult_obj : 1.0f;
    const f32 ctx_i = W.ctx_mult_item > 0.f ? W.ctx_mult_item : 1.0f;
    int fr_on = W.cfg.fade_range > 0.0f && W.mode == MODE_EXTERIOR && !v->local_map;
    f32 fr_k = W.cfg.fade_range * W.cfg.fade_range_mult * ctx_o * inv_cam_c;
    /* Skyrim's category multipliers (Objects 5, Items 3) relative to the objects one, so the quality scale of
     * fade_range_mult carries over to items */
    f32 fr_k_item = W.cfg.fade_range * W.cfg.fade_range_mult *
                    (W.cfg.fade_range_mult_items > 0.0f ? W.cfg.fade_range_mult_items / 5.0f : 1.0f) * ctx_i * inv_cam_c;
    f32 fr_hyst = W.cfg.range_hyst; /* 0 (default): Skyrim's 0.3 / 0.7 fade score band (osk_fade_range) */
    const f32 fr_grid = OSK_FADE_GRID;
    st->rooms_total = rooms_on ? W.room_count : 0;
    st->rooms_visible = 0;
    st->refs_culled_room = 0;
    st->refs_hidden_enable = 0;
    if (rooms_on)
        for (u32 r = 0; r < W.room_count; r++) st->rooms_visible += (u32)(W.room_visible >> r & 1u);

    const Rect wd_c = square(W.cx, W.cy, (s32)W.cfg.detail_radius), wd_p = square(W.px, W.py, (s32)W.cfg.detail_radius);
    for (u32 ci = 0; ci < W.max_cells; ci++) {
        CellSlot *s = &W.cells[ci];
        if (!s->used) continue;
        if (W.mode == MODE_EXTERIOR && s->cstate != C_READY && s->cstate != C_MISSING && !s->t_vis_loading &&
            (in_rect(&wd_c, s->gx, s->gy) || in_rect(&wd_p, s->gx, s->gy))) {
            /* T-P5: a wanted cell whose refs are not known yet: is its box (grid square x index z range) in view? */
            f32 mn[3] = {(f32)s->gx * OSK_CELL_SIZE, (f32)s->gy * OSK_CELL_SIZE, s->tz_min};
            f32 mx[3] = {mn[0] + OSK_CELL_SIZE, mn[1] + OSK_CELL_SIZE, s->tz_max + 4096.0f};
            if (osk_frustum_aabb(&W.frustum, mn, mx) != OSK_CULL_OUT) s->t_vis_loading = t0;
        }
        int ring_hidden = s->cstate == C_READY && s->nren && !cell_detail_drawn(s); /* T-W3: terrain still drawn */
        st->cells_ring_hidden += (u32)ring_hidden;
        /* 360-deg & preload structural mesh warm-up (zero GPU draw cost): ensures walls, watchtowers, cliffs,
         * farmhouses, bridges & trees are already GPU-resident BEFORE entering the draw ring or camera frustum! */
        if (W.mode == MODE_EXTERIOR && W.cfg.preload_halo && s->cstate == C_READY && !v->local_map &&
            ((!ring_hidden && !s->lod_cov) || (ring_hidden && (W.frame & 3u) == (ci & 3u))) &&
            (!s->halo_done || (W.frame & 31u) == (ci & 31u))) {
            f32 cd = cell_dist(s->gx, s->gy);
            if (cd < OSK_CELL_SIZE * 3.5f) {
                const f32 w_mult = ring_hidden ? 0.55f : 0.85f;
                u32 missing = 0;
                for (u32 m = 0; m < s->mesh_count; m++) {
                    if (s->mesh_max_r && s->mesh_max_r[m] >= 180.0f && s->mesh_res[m] && !osk_res_mesh_gpu(s->mesh_res[m])) {
                        f32 rp = osk_res_priority(cd, s->mesh_max_r[m], W.proj_scale, w_mult);
                        osk_res_touch_ahead(s->mesh_res[m], rp);
                        missing++;
                    }
                }
                for (u32 b = 0; b < s->nbatch; b++) {
                    if (s->batch_fallback[b]) continue;
                    OskResMesh bm = s->batch_res[b] ? s->batch_res[b] : s->batch_lod_res[b];
                    if (bm && !osk_res_mesh_gpu(bm)) {
                        f32 rp = osk_res_priority(cd, s->batches[b].sphere[3], W.proj_scale, w_mult);
                        osk_res_touch_ahead(bm, rp);
                        missing++;
                    }
                }
                s->halo_done = missing == 0;
            }
        }
        if (s->cstate == C_READY && s->nren && !ring_hidden) {
            /* T-W3: drawn again after a gap (left the wanted squares and came back): reset the per-mesh first-drawable
             * frames so its refs scale in like a cell that just became ready, instead of popping over the LOD block */
            s->reentered = s->drawn_frame && s->drawn_frame + 1u + W.unseen < W.frame;
            if (s->reentered) {
                memset(s->mesh_ready_frame, 0, s->mesh_count * sizeof(u32));
                s->halo_done = 0;
            }
            s->drawn_frame = W.frame;
            st->cells_tested++;
            int c = osk_frustum_aabb(&W.frustum, s->bmin, s->bmax);
            if (c == OSK_CULL_OUT) {
                st->cells_culled++;
            } else {
                st->cells_inside += c == OSK_CULL_IN;
                cp.test_planes = c == OSK_CULL_IN ? 0 : 6;
                /* T-FADERANGE stale reset (Skyrim drops a fade state not updated for 20 frames): a cell out of view
                 * for longer comes back judged afresh (0 = no fade-in / fade-out), not resuming a ramp from long ago
                 * or fading out refs that were last seen in range. */
                if (fr_on) {
                    if (s->fr_frame && W.frame - s->fr_frame > 20u + W.unseen) memset(s->range_in, 0, (size_t)s->n4 * sizeof(u32));
                    s->fr_frame = W.frame;
                }
                /* O1 static batches: draw resident batches; a batch that is not drawable yet (loading) hides its
                 * refs like any loading mesh, a failed one falls back to its refs. */
                u32 any_fallback = 0;
                for (u32 b = 0; b < s->nbatch; b++) {
                    const OskCellBatch *cb = &s->batches[b];
                    if (!s->batch_fallback[b] &&
                        ((s->batch_res[b] && osk_res_state(s->batch_res[b]) == OSK_RES_FAILED) ||
                         (s->batch_lod_res[b] && osk_res_state(s->batch_lod_res[b]) == OSK_RES_FAILED)))
                        batch_fallback(s, b); /* batch payload missing / bad: draw its refs */
                    if (s->batch_fallback[b]) {
                        any_fallback = 1;
                        continue;
                    }
                    st->batches_tested++;
                    f32 dx = cb->sphere[0] - cp.cam[0], dy = cb->sphere[1] - cp.cam[1], dz = cb->sphere[2] - cp.cam[2];
                    f32 dist = sqrtf(dx * dx + dy * dy + dz * dz);
                    batch_select(s, b, dist);
                    if (cp.test_planes && osk_frustum_sphere(&W.frustum, cb->sphere, cb->sphere[3]) == OSK_CULL_OUT) continue;
                    if (cb->sphere[3] * cb->sphere[3] < cp.size_k * dist * dist) continue;
                    f32 prio = osk_res_priority(dist, cb->sphere[3], W.proj_scale, 1.0f);
                    OskResMesh full = s->batch_res[b], lod = s->batch_lod_res[b];
                    if (full) osk_res_touch(full, prio);
                    if (lod) osk_res_touch(lod, prio);
                    int want_lod = lod && W.cfg.batch_lod_enabled && dist > cb->lod_distance;
                    OskResMesh m = want_lod ? lod : full;
                    if (!m || !osk_res_mesh_gpu(m)) m = m == full ? lod : full; /* whichever version is resident */
                    if (!m || !osk_res_mesh_gpu(m)) {
                        st->refs_pending++;
                        continue;
                    }
                    st->batches_visible++;
                    st->batch_lod += m == lod;
                    u32 before = out->count;
                    emit_mesh(out, m, cb->world, dist, v, 0, NULL, 0, 0, 0);
                    st->batch_draws += out->count - before;
                }
                /* refs: the unbatched segment always, the batched segment only when some batch fell back */
                const u8 *hid = we_mask(ci + 1); /* W2: enable parents / quest-disabled refs */
                const u32 pv_bit = PV.bits ? pvs_cell_bit(s) : NONE;
                const u8 *cat = fr_on ? we_cand(ci + 1) : NULL; /* 2 = pickable item (fLODFadeOutMultItems) */
                const void *sv_cell = W.mode == MODE_EXTERIOR ? w_sunverts_cell(s->gx, s->gy) : NULL;
                const u64 *sv_mkeys = sv_cell && s->payload
                    ? (const u64 *)(s->payload + ((const OskCellHeader *)s->payload)->mesh_offset) : NULL;
                u32 seg_n4[2] = {s->n4a, any_fallback ? s->n4 - s->n4a : 0};
                u32 seg_off[2] = {0, s->n4a};
                for (u32 sg = 0; sg < 2; sg++) {
                    if (!seg_n4[sg]) continue;
                    u32 o = seg_off[sg];
                    u32 sc = 0;
                    u32 nv = osk_cull_spheres(s->sx + o, s->sy + o, s->sz + o, s->sr + o, seg_n4[sg], &cp, W.scratch, &sc);
                    u32 nreal = sg == 0 ? s->nunb : s->nren - s->nunb;
                    st->refs_tested += nreal;
                    st->refs_culled_size += sc;
                    st->refs_culled_frustum += nreal - nv - sc;
                    for (u32 k = 0; k < nv; k++) {
                        const u32 i = W.scratch[k] + o;
                        if (sg == 1 && !s->batch_fallback[s->ref_batch[i]]) continue; /* drawn by its batch */
                        st->refs_visible++;
                        const u32 src_i = s->ref_src[i];
                        if (hid && hid[src_i]) {
                            st->refs_hidden_enable++;
                            continue;
                        }
                        const OskCellRef *ref = &s->refs[src_i];
                        if (s->drawn_far && s->sr[i] < REACH_MIN_R) { /* fades in once the cell is drawn whole */
                            s->range_in[i] = RANGE_OUT;
                            continue;
                        }
                        if (dw_hidden(ref)) continue;
                        if (wm_hidden(ref)) continue; /* T-INTROVIS: drawn where a script moved it */
                        if (ph_hidden(s, src_i)) continue; /* drawn where the physics put it (ph_emit) */
                        if (pr_hidden(s, src_i)) continue; /* drawn where its animation has it (pr_emit) */
                        if (rooms_on && s->ref_room && s->ref_room[i] &&
                            !room_mask_visible_sphere(s->ref_room[i], s->sx[i], s->sy[i], s->sz[i], s->sr[i] + 16.0f)) {
                            st->refs_culled_room++;
                            continue;
                        }
                        const u32 mi = s->ref_mesh[i];
                        const OskResMesh m = s->mesh_res[mi];
                        const f32 dx = s->sx[i] - cp.cam[0], dy = s->sy[i] - cp.cam[1], dz = s->sz[i] - cp.cam[2];
                        const f32 dist = sqrtf(dx * dx + dy * dy + dz * dz);
                        u8 fo_a = 0; /* range fade-out dither (0 = not fading out) */
                        f32 lt_enter = 0.f;
                        int lt_out = 0;
                        if (fr_on) { /* T-FADERANGE: Skyrim's per-object fade range (dither cross-fade) */
                            /* Visible-When-Distant / Is-Full-LOD refs never go out of range (osk_fade_range) */
                            const OskFadeRange frg = osk_fade_range(
                                s->sr[i], fr_grid, (ref->flags & OSK_REFF_VISIBLE_DISTANT) != 0,
                                cat && cat[src_i] == 2u ? fr_k_item : fr_k, fr_hyst);
                            const f32 thr = frg.exit, r = s->sr[i];
                            u32 *ri = &s->range_in[i];
                            lt_enter = frg.enter, lt_out = *ri == RANGE_OUT;
                            const int fading_out = *ri != RANGE_OUT && (*ri & RANGE_FO_BIT);
                            /* hysteresis: a drawn ref leaves beyond frg.exit (score 0.3), one out of range (or fading
                             * out) comes back inside frg.enter (score 0.7) */
                            if ((*ri == RANGE_OUT || fading_out ? dist > frg.enter : dist > thr) || (s_vanish_n && vanishing(ref->form_id))) {
                                if (*ri != RANGE_OUT && *ri && W.cfg.range_fade_out && m && osk_res_mesh_gpu(m)) {
                                    if (!fading_out) *ri = RANGE_FO_BIT | (W.fade_clock & 0x7FFFFFFEu);
                                    fo_a = range_fade_out_alpha(*ri & 0x7FFFFFFFu);
                                }
                                if (!fo_a) {
                                    *ri = RANGE_OUT;
                                    st->refs_culled_range++;
                                    /* Pre-warm meshes & textures up to 1.75x draw threshold so they are resident before fade-in! */
                                    if (m && dist <= thr * 1.75f)
                                        osk_res_touch_ahead(m, osk_res_priority(dist, r, W.proj_scale, 0.75f));
                                    continue;
                                }
                            } else if (fading_out) { /* back inside while fading out: fade in from where it is */
                                const u32 p = (W.fade_clock - *ri) & 0x7FFFFFFFu;
                                const u32 vis = p >= 65536u ? 0u : 65536u - p; /* 0..65536 */
                                /* the fade-in clock carries the visibility as progress: no frame arithmetic, which
                                 * underflowed into RANGE_FO_BIT in the first frames after boot */
                                *ri = W.cfg.range_fade_frames && vis < 65536u ? range_fade_in_stamp(vis) : 1u;
                            } else if (*ri == RANGE_OUT) {
                                *ri = W.cfg.range_fade_frames ? range_fade_in_stamp(0u) : 1u;
                            } else if (!*ri) {
                                *ri = 1u; /* first judged in range (cell load, turning): no fade-in */
                            }
                        }
                        const int pv_hid = pv_bit != NONE && pvs_hidden(pv_bit + src_i);
                        const f32 rprio = osk_res_priority(dist, s->sr[i], W.proj_scale, 1.0f);
                        const f32 *wm = ref->world;
                        const OskResSubmeshInfo *em_subs = NULL;
                        u32 em_n = 0, em_ds = OSK_RES_DRAW_NONE;
                        f32 em_bmin[3], em_bmax[3];
                        int em_has_bounds = 0;
                        const OskGpuMesh gpu = m ? osk_res_mesh_touch_emit_info(
                                                       m, pv_hid ? rprio * 0.5f : rprio, pv_hid, &em_subs, &em_n,
                                                       OA.fill ? em_bmin : NULL, OA.fill ? em_bmax : NULL,
                                                       OA.fill ? &em_has_bounds : NULL, &em_ds)
                                                 : 0;
                        u8 dither_a = 0;
                        (void)lt_enter, (void)lt_out;
                        if (gpu) {
                            if (!pv_hid) late_trace(s, ref, i, mi, dist, lt_enter, lt_out);
                            dither_a = fade_alpha(s, i, mi);
                            if (fo_a) dither_a = dither_a && dither_a < fo_a ? dither_a : fo_a;
                            else if (!dither_a && fr_on && s->range_in[i] > 1u && !(s->range_in[i] & RANGE_FO_BIT))
                                dither_a = range_fade_alpha(s, i);
                        }
                        else if (m && !s->mesh_ready_frame[mi] && !pv_hid) {
                            if (!s->mesh_wait_frame[mi] || s->mesh_wait_last[mi] + 1u + W.unseen < W.frame + 1u)
                                s->mesh_wait_frame[mi] = W.frame + 1u; /* (re)start: first visible, or after a gap */
                            s->mesh_wait_last[mi] = W.frame + 1u;
                        }
                        if (pv_hid) { /* T-PVS: behind the houses and walls from anywhere near here */
                            st->occ_refs_culled++;
                            if (!W.cfg.occlusion_measure) continue;
                            if (WO.dbg_world && WO.dbg_n < OCC_CAND_MAX && gpu) {
                                WO.dbg_world[WO.dbg_n] = wm;
                                WO.dbg_mesh[WO.dbg_n++] = (u32)gpu;
                            }
                        }
                        const u8 *tint = (s->ref_emit && s->ref_emit[i] != 0xFFFFu)
                            ? osk_world_emit_curve_color(s->ref_emit[i])
                            : (s->has_emit && !s->ref_emit ? osk_world_emit_lookup(ref->form_id) : NULL);
                        if (tint && !tint[3]) continue; /* a cloud bank: this weather has none of it, or clouds_emit draws it */
                        if (!tint && ref->flags & (OSK_REFF_DOOR | OSK_REFF_ACTIVATOR)) tint = k_shuts;
                        const u32 look = s->ref_look ? s->ref_look[i] : 0;
                        const u32 sv = sv_mkeys && dist < OSK_CELL_SIZE * 2.f
                            ? w_sunverts_find_in(sv_cell, ref->form_id, sv_mkeys[mi]) : 0;
                        if (occ_on) { /* T-O1: stamp opaque drawable refs (occluder contributors), defer emission */
                            if (!dither_a && gpu)
                                s->ref_stamp[src_i] = WO.build;
                            if (ncand < OCC_CAND_MAX) {
                                OccCand *c = &WO.cand[ncand++];
                                c->wm = wm, c->m = m, c->dist = dist, c->slot = (u16)ci, c->i = (u16)i, c->tint = tint, c->look = look, c->sv = sv, c->fade = dither_a;
                                continue;
                            }
                        }
                        if ((OA.fill || OA.use) && s->occ_hid && gpu) { /* T-CORE3 */
                            if (OA.fill && em_has_bounds) oa_add_ref_bounds(ci, i, mi, m, em_bmin, em_bmax, wm, dist, !dither_a);
                            /* Never stale-async-occlude nearby geometry right in front of the camera. */
                            const f32 oa_min_d = W.mode == MODE_INTERIOR ? 180.0f : 320.0f;
                            if ((dist - s->sr[i] > oa_min_d) && oa_hidden(s->occ_hid[i])) {
                                st->occ_refs_culled++;
                                st->occ_draws_culled += em_n;
                                if (!W.cfg.occlusion_measure) continue;
                                if (WO.dbg_world && WO.dbg_n < OCC_CAND_MAX) { /* HOST oracle: drawn, and reported */
                                    WO.dbg_world[WO.dbg_n] = wm;
                                    WO.dbg_mesh[WO.dbg_n++] = (u32)gpu;
                                }
                            }
                        }
                        emit_mesh_ready(out, m, gpu, em_subs, em_n, em_ds, wm, dist, v, 0, tint, look, sv, dither_a);
                    }
                }
                st->refs_batched += s->nren - s->nunb;
            }
        }
        if (s->terrain) {
            OskGpuMesh tg = osk_res_terrain_gpu(s->terrain);
            if (!tg) continue;
            const u32 hide = land_hide_mask(s->gx, s->gy);
            f32 x0 = (f32)s->gx * OSK_CELL_SIZE, y0 = (f32)s->gy * OSK_CELL_SIZE, hs = OSK_CELL_SIZE * 0.5f;
            for (u32 q = 0; q < 4; q++) {
                if (hide & (1u << q)) continue; /* the game draws no land here (walled cities: the ground is meshes) */
                f32 mn[3] = {x0 + (q & 1) * hs, y0 + (q >> 1) * hs, s->tz_min - 8.0f};
                f32 mx[3] = {mn[0] + hs, mn[1] + hs, s->tz_max + 8.0f};
                if (osk_frustum_aabb(&W.frustum, mn, mx) == OSK_CULL_OUT) continue;
                f32 dx = mn[0] + hs * 0.5f - cp.cam[0], dy = mn[1] + hs * 0.5f - cp.cam[1];
                f32 dist = sqrtf(dx * dx + dy * dy);
                if (push_item(out, make_sort_key(OSK_PASS_TERRAIN, 0, 0, dist, v), tg, (u16)q, OSK_PASS_TERRAIN, NULL))
                    st->draws_terrain++;
            }
        }
    }
    if (occ_neon) occ_neon_cull_and_emit(v, out, ncand);
    else if (occ_box) occ_cull_and_emit(v, out, ncand);
    wm_emit(v, out); /* T-INTROVIS: script-moved refs */
    dw_emit(v, out);
    ph_emit(v, out);
    pr_emit(v, out);
    const u64 tc = oskshim_time_us();
    clouds_emit(v, out);
    st->clouds_us = (u32)(oskshim_time_us() - tc);
    /* distant LOD */
    horiz_build(cp.cam);
    for (u32 i = 0; i < W.lod_active_count && !v->local_map; i++) {
        LodActive *la = &W.lod_active[i];
        if (la->selected_frame != W.lod_frame) continue;
        const OskWorldLodEntry *le = &W.lods[la->entry];
        if (PV.bits && PV.lod_ok && pvs_hidden(PV.h->lod_first_bit + la->entry)) {
            st->lod_culled++;
            continue;
        }
        f32 mn[3] = {(f32)le->grid_x * OSK_CELL_SIZE, (f32)le->grid_y * OSK_CELL_SIZE, W.lod_z[la->entry * 2]};
        f32 mx[3] = {mn[0] + le->level * OSK_CELL_SIZE, mn[1] + le->level * OSK_CELL_SIZE, W.lod_z[la->entry * 2 + 1]};
        /* T-L1: the cell index only bounds blocks inside the converted region (elsewhere default land height +- one
         * cell), and .bto objects (mountains) rise far above it or reach past the footprint: widen the box by the
         * mesh's AABB, so a visible block is never culled */
        f32 bmn[3] = {1.0f, 0.0f, 0.0f}, bmx[3] = {0.0f, 0.0f, 0.0f};
        if (osk_res_mesh_bounds(la->mesh, bmn, bmx) && bmn[0] <= bmx[0]) {
            const f32 off[3] = {la->world[3], la->world[7], 0.0f};
            for (u32 k = 0; k < 3; k++) {
                if (bmn[k] + off[k] < mn[k]) mn[k] = bmn[k] + off[k];
                if (bmx[k] + off[k] > mx[k]) mx[k] = bmx[k] + off[k];
            }
        }
        if (osk_frustum_aabb(&W.frustum, mn, mx) == OSK_CULL_OUT) {
            st->lod_culled++;
            continue;
        }
        if (le->level >= 16 && w_horizon_occluded(mn, mx)) {
            st->lod_culled++;
            continue;
        }
        f32 dx = (mn[0] + mx[0]) * 0.5f - cp.cam[0], dy = (mn[1] + mx[1]) * 0.5f - cp.cam[1];
        f32 dist = sqrtf(dx * dx + dy * dy);
        /* Distant flat L16 .bto blocks (> 16 cells, vertical silhouette < 14 px): skip sub-pixel flat plains/fences
         * while keeping every towering mountain peak, castle, arch, and ruin (40..300 px tall). */
        if (le->kind == 1 && le->level >= 16 && bmn[0] <= bmx[0] && dist > 16.0f * OSK_CELL_SIZE &&
            (bmx[2] - bmn[2]) * W.proj_scale < 14.0f * dist) {
            st->lod_culled++;
            continue;
        }
        /* Same-frame conservative occ_neon (eroded >=7.5 px, zero lag) can safely cull occluded .bto of any level;
         * 1-frame-lagged OA stays restricted to L4 .bto to avoid skyline cracks during fast camera spins. */
        if (le->kind != 0 && occ_neon && osk_world_occ_neon_active() && bmn[0] <= bmx[0] &&
            osk_occ_neon_test_aabb(mn, mx)) {
            st->lod_culled++;
            st->occ_draws_culled++;
            continue;
        }
        if (le->kind != 0 && le->level <= 4 && (OA.fill || OA.use) && bmn[0] <= bmx[0] && osk_res_mesh_gpu(la->mesh)) {
            if (OA.fill) oa_add_lod(la->entry, mn, mx);
            if (la->entry < OA.lod_cap && oa_hidden(OA.lod_hid[la->entry])) {
                st->lod_culled++;
                st->occ_draws_culled++;
                if (!W.cfg.occlusion_measure) continue;
                if (WO.dbg_world && WO.dbg_n < OCC_CAND_MAX) { /* HOST oracle: drawn, and reported */
                    WO.dbg_world[WO.dbg_n] = la->world;
                    WO.dbg_mesh[WO.dbg_n++] = (u32)osk_res_mesh_gpu(la->mesh);
                }
            }
        }
        st->lod_waiting += !osk_res_mesh_gpu(la->mesh) && osk_res_state(la->mesh) != OSK_RES_FAILED;
        u32 before = out->count;
        osk_res_touch(la->mesh, osk_res_priority(dist, (f32)le->level * OSK_CELL_SIZE * 0.7f, W.proj_scale, dist > 16.0f * OSK_CELL_SIZE ? 0.25f : 0.5f));
        emit_mesh(out, la->mesh, la->world, dist, v, (u8)le->level, NULL, 0, 0, 0);
        if (la->cut_on) {
            OskLodCut *cut = NULL;
            /* v1.9: new paks keep the normal pass and expand the covered mask into index runs at submit. */
            const int ranges = W.cfg.lod_cell_hide == 1 && osk_res_mesh_has_lod_cells(la->mesh);
            if (la->cut_all && !ranges) { /* old data: the renderer cannot leave its cells out by themselves */
                out->count = before;
                continue;
            }
            u32 mask = 0;
            if (ranges) for (u32 r = 0; r < 4; r++) mask |= (u32)la->cut.rows[r] << (4u * r);
            /* T-LODHOLE: a partly covered object block: the renderer discards its fragments over the covered cells. The
             * opaque draws move to the alpha-test pass, with the other discard draws, after the opaque + terrain passes
             * (a punch-through draw among them would flush the tiles' deferred opaque fragments early). */
            for (u32 j = before; j < out->count; j++) {
                OskDrawItem *it = &out->items[j];
                if (ranges) {
                    it->lod_cell_mask = le->kind == 0 && it->pass != OSK_PASS_WATER ? la->cut_land : (u16)mask;
                    continue; /* normal pass + program; renderer expands after selecting the mesh LOD level */
                }
                st->lod_cut_draws++;
                if (!cut && (cut = (OskLodCut *)osk_frame_alloc(sizeof *cut, 16))) *cut = la->cut;
                it->lod_cut = cut; /* frame copy: the next lod_update rewrites la->cut */
                if (it->pass == OSK_PASS_OPAQUE) {
                    it->pass = OSK_PASS_ALPHA_TEST;
                    it->sort_key = (it->sort_key & ~((u64)0xFu << OSK_SORT_PASS_SHIFT)) |
                                   ((u64)OSK_PASS_ALPHA_TEST << OSK_SORT_PASS_SHIFT);
                }
            }
        }
    }
    if (OA.buf && OA.id) { /* the last answer: its time on the other thread, and how many objects it looked at */
        st->occ_us = OA.buf->last_us;
        st->occ_refs_tested = OA.buf->last_tested;
        st->occ_boxes_used = OA.buf->last_meshes;
    }
    wl_build_draws(v, &W.frustum, out, st); /* W2: tree LOD billboards + water planes (before oa_submit so OA tests trees!) */
    if (OA.fill) oa_submit(v);
    /* T-S1 time to scene complete: streak of builds with visible objects not drawable or cells/terrain loading */
    u64 now = oskshim_time_us();
    int complete = st->refs_pending == 0 && st->cells_detail_queued == 0 && st->pending_cell_requests == 0 &&
                   st->cells_terrain_resident >= st->cells_terrain;
    if (!complete) {
        if (st->scene_complete || !W.incomplete_t0) {
            W.incomplete_t0 = now;
            W.incomplete_f0 = W.frame;
        }
        st->incomplete_ms = (u32)((now - W.incomplete_t0) / 1000u);
        st->incomplete_frames = W.frame - W.incomplete_f0;
    } else if (!st->scene_complete && W.incomplete_t0) {
        st->last_complete_ms = (u32)((now - W.incomplete_t0) / 1000u);
        st->last_complete_frames = W.frame - W.incomplete_f0;
        st->complete_events++;
        st->incomplete_ms = st->incomplete_frames = 0;
    }
    st->scene_complete = (u32)complete;
    st->build_us = (u32)(oskshim_time_us() - t0);
    W.unseen = 0;
    return out->count - start;
}

const OskWorldStats *osk_world_stats(void) {
    W.stats.res = osk_res_stats();
    W.stats.stream = osk_stream_stats();
    return &W.stats;
}

u32 osk_world_cell_state(s32 gx, s32 gy) {
    if (!W.initialized) return 0;
    for (u32 i = 0; i < W.max_cells; i++) {
        const CellSlot *s = &W.cells[i];
        if (!s->used || s->gx != gx || s->gy != gy) continue;
        if (W.mode == MODE_INTERIOR) return s->cstate == C_READY ? 2u : 0u;
        return (s->terrain ? 1u : 0u) | (s->cstate == C_READY ? 2u : 0u);
    }
    return 0;
}

int w_lod_occluded(u32 entry, const f32 bmin[3], const f32 bmax[3]) {
    if (PV.bits && PV.lod_ok && W.hdr && entry < W.hdr->lod_count && pvs_hidden(PV.h->lod_first_bit + entry)) return 1;
    if (bmin[0] <= bmax[0]) {
        if (osk_world_occ_neon_active() && !WO.off && osk_occ_neon_test_aabb(bmin, bmax)) return 1;
        if (OA.fill || OA.use) {
            if (OA.fill) oa_add_lod(entry, bmin, bmax);
            if (entry < OA.lod_cap && oa_hidden(OA.lod_hid[entry])) return 1;
        }
    }
    return 0;
}

/* ---------------- open / close ---------------- */
void osk_world_close(void) {
    if (!W.initialized) return;
    osk_render_sync();
    w_sunverts_close();
    w_clouds_close();
    wm_clear(); /* T-INTROVIS */
    dw_clear();
    ph_clear();
    oa_drop();
    wl_close();
    pvs_close();
    while (W.lod_active_count) lod_release(W.lod_active_count - 1);
    for (u32 i = 0; i < W.max_cells; i++) {
        CellSlot *s = &W.cells[i];
        if (!s->used) continue;
        unload_detail(i);
        if (s->terrain) osk_res_release(s->terrain);
        s->terrain = 0;
    }
    for (int spin = 0; W.cell_inflight && spin < 100000; spin++) {
        osk_stream_pump(1000);
        if (W.cell_inflight) oskshim_sleep_us(100);
    }
    for (u32 i = 0; i < W.max_cells; i++)
        if (W.cells[i].used) slot_free(i);
    if (W.index_uncached) oskshim_free(W.index_mem); /* else owned by the resident index cache (widx) */
    W.index_uncached = 0;
    oskshim_free(W.derived_mem);
    W.index_mem = W.derived_mem = NULL;
    W.lod_hkeys = NULL;
    W.lod_hvals = NULL;
    W.lod_hmask = 0;
    W.hdr = NULL;
    W.cells_idx = NULL;
    W.lods = NULL;
    W.grid = NULL;
    W.entry_slot = NULL;
    W.room_count = W.portal_count = 0;
    W.room_cache_frame = 0;
    W.room_cull = W.room_vis_ok = 0;
    W.room_visible = 0;
    W.mode = MODE_CLOSED;
}

/* ---------------- T-P4 resident worldspace indexes ---------------- */
static WorldIdx *widx_find(u64 key) {
    for (u32 i = 0; i < W.widx_count; i++)
        if (W.widx[i].key == key) return &W.widx[i];
    return NULL;
}

static void widx_done(void *user, OskStreamId id, OskResult r, void *dst, u32 size) {
    u32 i = (u32)(uintptr_t)user;
    WorldIdx *x = i < W.widx_count ? &W.widx[i] : NULL;
    if (!x || x->sid != id) { /* cancelled / shut down */
        oskshim_free(dst);
        return;
    }
    x->sid = 0;
    x->pend_buf = NULL;
    if (r != OSK_OK) { /* forget it: osk_world_open reads it again (and reports the error) */
        oskshim_free(dst);
        x->key = 0;
        return;
    }
    x->mem = (u8 *)dst;
    x->size = size;
    OSK_LOGI("world: door destination index %016llx prefetched (%u B)", (unsigned long long)x->key, size);
}

/* A pending prefetch is needed now (or at shutdown): take it back from the IO thread or wait for its read. */
static void widx_drop_pending(WorldIdx *x) {
    OskStreamId id = x->sid;
    if (osk_stream_cancel(id) == 1) { /* not started: no callback, free the buffer we gave it */
        oskshim_free(x->pend_buf);
        x->pend_buf = NULL;
        x->sid = 0;
        x->key = 0;
        return;
    }
    for (int spin = 0; x->sid == id && spin < 200000; spin++) osk_stream_pump(1000);
}

static void widx_prefetch(u32 world_form) {
    u64 key = osk_synth_key(OSK_ASSET_WORLD, world_form, 0, 0);
    if (!world_form || widx_find(key)) return;
    WorldIdx *x = widx_find(0); /* a failed slot */
    if (!x) {
        if (W.widx_count >= WIDX_MAX) return;
        x = &W.widx[W.widx_count++];
    }
    OskPak *pak;
    const OskPakEntry *e = osk_assets_find(key, &pak);
    u8 *m = (e && e->type == OSK_ASSET_WORLD) ? (u8 *)oskshim_alloc(e->size) : NULL;
    memset(x, 0, sizeof *x);
    if (!m) return;
    x->key = key;
    x->pend_buf = m;
    x->sid = osk_stream_request_entry(pak, e, 0, m, e->size, W.cfg.cell_stream_priority + 300000u, widx_done,
                                      (void *)(uintptr_t)(x - W.widx));
    if (!x->sid) {
        oskshim_free(m);
        memset(x, 0, sizeof *x);
        return;
    }
    W.widx_prefetched++;
}

static void widx_prefetch_doors(const OskWorldCell *c) {
    for (u32 k = 0; k < c->door_count; k++) {
        const OskDoorLink *l = &c->doors[k];
        if (l->dest_world_form_id && !(l->flags & OSK_DOORLINK_DEST_UNRESOLVED)) widx_prefetch(l->dest_world_form_id);
    }
}

/* Resident index for an open: prefetched / previously opened, else read now (synchronously) and kept. */
static u8 *widx_get(const OskPak *pak, const OskPakEntry *e, u64 key) {
    WorldIdx *x = widx_find(key);
    if (x && x->sid) widx_drop_pending(x);
    x = widx_find(key);
    if (x && x->mem && x->size == e->size) {
        W.index_resident = 1;
        return x->mem;
    }
    W.index_resident = 0;
    if (!x) {
        x = widx_find(0);
        if (!x && W.widx_count < WIDX_MAX) x = &W.widx[W.widx_count++];
    }
    u8 *m = (u8 *)oskshim_alloc(e->size);
    if (!m) return NULL;
    if (osk_pak_read_sync(pak, e, 0, m, e->size) != (s64)e->size) {
        oskshim_free(m);
        return NULL;
    }
    if (!x) { /* cache full (WIDX_MAX worlds): owned by the open world, freed at close */
        W.index_uncached = 1;
        return m;
    }
    if (x->mem) oskshim_free(x->mem);
    memset(x, 0, sizeof *x);
    x->key = key;
    x->mem = m;
    x->size = e->size;
    return m;
}

u32 osk_world_lod_blocks(u32 world_form, const OskWorldLodEntry **out) {
    const u64 key = osk_synth_key(OSK_ASSET_WORLD, world_form, 0, 0);
    OskPak *pak = NULL;
    const OskPakEntry *e = osk_assets_find(key, &pak);
    if (!W.initialized || !e || (!widx_find(key) && !widx_find(0) && W.widx_count >= WIDX_MAX)) return 0;
    const u32 resident = W.index_resident;
    const u8 *mem = widx_get(pak, e, key);
    W.index_resident = resident; /* about the open world */
    const OskWorldHeader *h = (const OskWorldHeader *)mem;
    if (!mem || e->size < sizeof *h || h->magic != OSK_WORLD_MAGIC || h->version != OSK_WORLD_VERSION || (h->lod_offset & 7u) ||
        (u64)h->lod_offset + (u64)h->lod_count * sizeof(OskWorldLodEntry) > e->size)
        return 0;
    *out = (const OskWorldLodEntry *)(mem + h->lod_offset);
    return h->lod_count;
}

/* O(1) open-addressing hash table replaces binary search in lod_find() (eliminates 14-step RAM chases in lod_update). */

OskResult osk_world_open(u64 world_key) {
    if (!W.initialized) return OSK_ERR_GENERIC;
    osk_world_close();
    W.vel_s[0] = W.vel_s[1] = 0.0f; /* T-FLICKER: no prediction carried over from the previous place */
    W.look_fwd[0] = W.look_fwd[1] = 0.0f;
    W.grid_valid = 0;               /* T-GRIDHYST */
    W.due_at[0] = W.due_at[1] = 0.0f;
    if (W.cfg.drop_cache_on_switch && W.last_world_key && W.last_world_key != world_key) {
        const u64 t_drop = oskshim_time_us();
        u32 n = osk_res_drop_cached();
        OSK_LOGI("world: switch, dropped %u cached residency items (%u us)", n, (u32)(oskshim_time_us() - t_drop));
    }
    const u64 t_open = oskshim_time_us();
    OskPak *pak;
    const OskPakEntry *e = osk_assets_find(world_key, &pak);
    if (!e || e->type != OSK_ASSET_WORLD) {
        OSK_LOGE("world: index %016llx not found", (unsigned long long)world_key);
        return OSK_ERR_NOT_FOUND;
    }
    u8 *mem = widx_get(pak, e, world_key);
    if (!mem) { /* no room (or it could not be read): the other worlds' lists make some, and once more; without it everything is black */
        for (u32 k = 0; k < W.widx_count; k++) {
            WorldIdx *x = &W.widx[k];
            if (x->sid) widx_drop_pending(x);
            if (x->mem) oskshim_free(x->mem), memset(x, 0, sizeof *x);
        }
        mem = widx_get(pak, e, world_key);
        OSK_LOGW("world: no room for the list of world %016llx, %s", (unsigned long long)world_key, mem ? "there is now" : "even without the others");
    }
    if (!mem) return OSK_ERR_NOMEM;
    const OskWorldHeader *h = (const OskWorldHeader *)mem;
    if (e->size < sizeof *h || h->magic != OSK_WORLD_MAGIC || h->version != OSK_WORLD_VERSION ||
        (u64)h->cell_offset + (u64)h->cell_count * sizeof(OskWorldCellEntry) > e->size ||
        (u64)h->lod_offset + (u64)h->lod_count * sizeof(OskWorldLodEntry) > e->size || (h->lod_offset & 7u) ||
        (h->cell_offset & 3u) || h->max_x < h->min_x || h->max_y < h->min_y) {
        OSK_LOGE("world: bad index payload");
        if (W.index_uncached) oskshim_free(mem);
        W.index_uncached = 0;
        return OSK_ERR_FORMAT;
    }
    W.index_mem = mem;
    W.hdr = h;
    W.cells_idx = (const OskWorldCellEntry *)(mem + h->cell_offset);
    W.lods = (const OskWorldLodEntry *)(mem + h->lod_offset);
    W.world_form = h->world_form_id;
    /* WhiterunWorld & co. (PNAM bit 0 "use parent land") reference the parent's terrain keys (B3). */
    W.terrain_world = ((h->reserved[1] & 1u) && h->reserved[0]) ? h->reserved[0] : h->world_form_id;
    W.min_x = h->min_x;
    W.min_y = h->min_y;
    W.grid_w = h->max_x - h->min_x + 1;
    W.grid_h = h->max_y - h->min_y + 1;
    u32 ncell = h->cell_count, nlod = h->lod_count;
    W.lod_root[0] = W.min_x, W.lod_root[1] = W.min_y;
    W.lod_root[2] = h->max_x, W.lod_root[3] = h->max_y;
    /* The converter writes LOD blocks for a margin around the converted cells (and a child world using its parent's LOD,
     * WhiterunWorld -> Tamriel, has a tiny grid): root over all of them, or the tree LOD (same margin) floats over a
     * horizon without terrain. */
    for (u32 i = 0; i < nlod; i++) {
            const OskWorldLodEntry *l = &W.lods[i];
            if (l->kind > 1 || !l->level) continue;
            s32 lx1 = l->grid_x + (s32)l->level - 1, ly1 = l->grid_y + (s32)l->level - 1;
            if (l->grid_x < W.lod_root[0]) W.lod_root[0] = l->grid_x;
            if (l->grid_y < W.lod_root[1]) W.lod_root[1] = l->grid_y;
            if (lx1 > W.lod_root[2]) W.lod_root[2] = lx1;
            if (ly1 > W.lod_root[3]) W.lod_root[3] = ly1;
        }
    u32 hcap = 0;
    if (nlod) {
        hcap = 16u;
        while (hcap < nlod * 2u) hcap <<= 1;
    }
    size_t gbytes = (size_t)W.grid_w * (size_t)W.grid_h * sizeof(u32);
    size_t bytes = gbytes + ncell * sizeof(u16) + 8 + (size_t)hcap * (sizeof(u64) + sizeof(u32)) +
                   nlod * (sizeof(u32) + 2 * sizeof(f32)) + 64;
    W.derived_mem = (u8 *)oskshim_alloc(bytes);
    if (!W.derived_mem) {
        if (W.index_uncached) oskshim_free(mem);
        W.index_uncached = 0;
        W.index_mem = NULL;
        return OSK_ERR_NOMEM;
    }
    u8 *p = W.derived_mem;
    W.lod_hkeys = hcap ? (u64 *)p : NULL;
    p += (size_t)hcap * sizeof(u64);
    W.lod_z = (f32 *)p;
    p += nlod * 2 * sizeof(f32);
    W.grid = (u32 *)p;
    p += gbytes;
    W.lod_hvals = hcap ? (u32 *)p : NULL;
    p += (size_t)hcap * sizeof(u32);
    W.lod_hmask = hcap ? hcap - 1u : 0u;
    W.lod_active_idx = (u32 *)p;
    p += nlod * sizeof(u32);
    W.entry_slot = (u16 *)p;
    p += ncell * sizeof(u16);
    W.mode = MODE_EXTERIOR;
    W.open_frame = W.frame;
    W.incomplete_t0 = 0;
    for (u32 i = 0; i < ncell; i++) {
        const OskWorldCellEntry *c = &W.cells_idx[i];
        s32 x = c->grid_x - W.min_x, y = c->grid_y - W.min_y;
        if (x < 0 || y < 0 || x >= W.grid_w || y >= W.grid_h) continue;
        W.grid[(u32)y * (u32)W.grid_w + (u32)x] = i + 1;
    }
    /* O(1) LOD lookup hash table (open addressing, <=50% load factor). */
    for (u32 i = 0; i < nlod; i++) {
        const OskWorldLodEntry *l = &W.lods[i];
        const u64 k = lod_key(l->level, l->grid_x, l->grid_y, l->kind);
        u32 slot = lod_hash_slot(k, W.lod_hmask);
        while (W.lod_hvals[slot]) slot = (slot + 1u) & W.lod_hmask;
        W.lod_hkeys[slot] = k;
        W.lod_hvals[slot] = i + 1u;
    }
    for (u32 i = 0; i < nlod; i++) {
        const OskWorldLodEntry *l = &W.lods[i];
        /* vertical bounds from the cells the block covers */
        f32 zmn = 1e30f, zmx = -1e30f;
        for (s32 y = l->grid_y; y < l->grid_y + l->level; y++)
            for (s32 x = l->grid_x; x < l->grid_x + l->level; x++) {
                u32 ce = grid_entry(x, y);
                if (ce == NONE) continue;
                if (W.cells_idx[ce].z_min > W.cells_idx[ce].z_max) continue;
                if (W.cells_idx[ce].z_min < zmn) zmn = W.cells_idx[ce].z_min;
                if (W.cells_idx[ce].z_max > zmx) zmx = W.cells_idx[ce].z_max;
            }
        if (zmn > zmx) {
            zmn = h->default_land_height - OSK_CELL_SIZE;
            zmx = h->default_land_height + OSK_CELL_SIZE;
        }
        W.lod_z[i * 2] = zmn;
        W.lod_z[i * 2 + 1] = zmx;
    }
    wl_open(h, W.lods, W.world_form, 0);
    pvs_open(W.world_form);
    W.stats.open_us = (u32)(oskshim_time_us() - t_open);
    W.stats.index_bytes = e->size;
    W.stats.derived_bytes = (u32)bytes;
    OSK_LOGI("world: opened %.32s (%u cells, %u LOD blocks, grid %dx%d, LOD roots x[%d..%d] y[%d..%d], index %s %u KB + %u KB "
             "derived, %u prefetched, %u us)",
             h->editor_id, ncell, nlod, W.grid_w, W.grid_h, W.lod_root[0], W.lod_root[2], W.lod_root[1], W.lod_root[3],
             W.index_resident ? "resident" : "read", e->size >> 10,
             (u32)(bytes >> 10), W.widx_prefetched, W.stats.open_us);
    W.last_world_key = world_key;
    return OSK_OK;
}

OskResult osk_world_open_interior(u32 cell_form_id) {
    if (!W.initialized) return OSK_ERR_GENERIC;
    osk_world_close();
    W.due_at[0] = W.due_at[1] = 0.0f;
    W.mode = MODE_INTERIOR;
    W.open_frame = W.frame;
    W.incomplete_t0 = 0;
    W.interior_form = cell_form_id;
    W.terrain_world = 0;
    W.room_count = W.portal_count = 0;
    W.room_cache_frame = 0;
    u32 idx = slot_alloc();
    if (idx == NONE) return OSK_ERR_GENERIC;
    W.interior_slot = idx;
    if (!osk_assets_find(osk_synth_key(OSK_ASSET_CELL, 0, cell_form_id, 0), NULL)) {
        OSK_LOGE("world: interior cell %08x not found", cell_form_id);
        slot_free(idx);
        W.mode = MODE_CLOSED;
        return OSK_ERR_NOT_FOUND;
    }
    wl_open(NULL, NULL, cell_form_id, 1);
    return OSK_OK;
}

/* ---------------- init ---------------- */
void osk_world_default_config(OskWorldConfig *c) {
    memset(c, 0, sizeof *c);
    c->detail_radius = 2;
    c->terrain_radius = 4;
    c->hysteresis = 1;
    c->prefetch_seconds = 1.5f;
    c->prefetch_max_cells = 1.5f;
    c->look_prefetch_cells = 0.0f;
    c->lod_align_terrain = 1;
    c->lod_enabled = 1;
    c->lod_switch_cells[0] = 5; /* HARDWARE A/B 2026-12-08 (bd4ebda): {5,8,32} vs {8,16,32} -0.3..-2.7 ms GPU on all poses */
    c->lod_switch_cells[1] = 8;
    c->lod_switch_cells[2] = 32;
    c->lod_radius_cells = 0.0f;
    c->lod_linger_frames = 120;
    c->update_every = 1;
    c->batches_enabled = 1;
    c->batch_lod_enabled = 1;
    c->max_lod_active = 512;
    c->cell_heap_bytes = 12u << 20;
    c->max_cell_requests = 4;
    c->max_refs_per_cell = 8192;
    c->min_screen_px = 1.0f;
    c->viewport_height = 544.0f;
    c->cell_stream_priority = 0x40000000u;
    c->tree_lod_enabled = 1;
    c->tree_lod_cells = 16.0f;
    c->tree_far_cells = 0.0f;
    c->tree_far_density = 0.30f;
    c->water_enabled = 1;
    c->fade_frames = 14;
    c->fade_max_radius = 4096.0f;
    c->fade_grace_frames = 30;
    c->fade_unseen = 0;
    c->draw_keep_ring = 0;
    c->grid_hyst = 1;
    c->fade_range = 1.0f;
    c->fade_range_mult = 5.0f;
    c->range_fade_frames = 30;
    c->fade_range_mult_items = 3.0f;
    c->fade_range_mult_actors = 6.0f;
    c->range_hyst = 0.0f; /* Skyrim's fade score band (osk_fade_range); (0, 1] = legacy enter = hyst * exit */
    c->range_fade_out = 1;
    c->lod_cover_timeout = 2.0f;
#ifndef __vita__
    {
        const char *fr = getenv("OSK_WORLD_FADE_RANGE");
        if (fr && *fr) c->fade_range = (f32)atof(fr);
    }
#else
    {
        FILE *ff = fopen("ux0:data/opensk/world_fade_range.txt", "r");
        if (ff) {
            char b[32] = {0};
            if (fgets(b, sizeof b, ff)) c->fade_range = (f32)atof(b);
            fclose(ff);
        }
    }
#endif
#ifndef __vita__
    {
        const char *gh = getenv("OSK_WORLD_GRID_HYST");
        if (gh && *gh == '0') c->grid_hyst = 0;
    }
#else
    {
        FILE *gf = fopen("ux0:data/opensk/world_grid_hyst.txt", "r");
        if (gf) {
            if (fgetc(gf) == '0') c->grid_hyst = 0;
            fclose(gf);
        }
    }
#endif
    c->drop_cache_on_switch = 1;
#ifndef __vita__
    {
        const char *kc = getenv("OSK_WORLD_KEEP_CACHE");
        if (kc && *kc == '1') c->drop_cache_on_switch = 0;
    }
#else
    {
        FILE *kc = fopen("ux0:data/opensk/world_keep_cache.txt", "r");
        if (kc) {
            c->drop_cache_on_switch = 0;
            fclose(kc);
        }
    }
#endif
#ifndef __vita__
    {
        const char *kr = getenv("OSK_WORLD_DRAW_KEEP_RING");
        if (kr && *kr == '1') c->draw_keep_ring = 1;
    }
#else
    {
        FILE *kf = fopen("ux0:data/opensk/draw_keep_ring.txt", "r");
        if (kf) {
            c->draw_keep_ring = 1;
            fclose(kf);
        }
    }
#endif
#ifndef __vita__
    { /* T-P5 A/B: OSK_WORLD_FADE_UNSEEN=1 scales in refs that never popped (pre-T-P5) */
        const char *fu = getenv("OSK_WORLD_FADE_UNSEEN");
        if (fu && *fu == '1') c->fade_unseen = 1;
    }
#else
    {
        FILE *ff = fopen("ux0:data/opensk/fade_unseen.txt", "r");
        if (ff) {
            c->fade_unseen = 1;
            fclose(ff);
        }
    }
#endif
    c->lod_object_delay = 1.2f;
#ifndef __vita__
    { const char *e = getenv("OSK_LOD_OBJECT_DELAY"); if (e) c->lod_object_delay = fmaxf(0.f, (f32)atof(e)); }
#else
    { FILE *f = fopen("ux0:data/opensk/lod_object_delay.txt", "r");
      f32 delay; if (f) { if (fscanf(f, "%f", &delay) == 1 && delay >= 0.f) c->lod_object_delay = delay; fclose(f); } }
#endif
    c->lod_cell_hide = 1; /* T-LODHOLE */
#ifndef __vita__
    {
        const char *lh = getenv("OSK_LOD_CELL_HIDE");
        if (lh && *lh >= '0' && *lh <= '3') c->lod_cell_hide = (u32)(*lh - '0');
    }
#else
    {
        FILE *lf = fopen("ux0:data/opensk/lod_cell_hide.txt", "r");
        if (lf) {
            int ch = fgetc(lf);
            if (ch >= '0' && ch <= '3') c->lod_cell_hide = (u32)(ch - '0');
            fclose(lf);
        }
    }
#endif
    c->occlusion_enabled = 1;
    c->occlusion_measure = 0;
    c->occlusion_lod_px = 2.0f;
    c->occlusion_width = 128;
    c->occlusion_height = 72;
}

void osk_world_set_reach(const OskWorldConfig *c) {
    W.cfg.detail_radius = c->detail_radius, W.cfg.terrain_radius = c->terrain_radius;
    if (W.cfg.terrain_radius < W.cfg.detail_radius) W.cfg.terrain_radius = W.cfg.detail_radius;
    W.cfg.preload_halo = c->preload_halo;
    memcpy(W.cfg.lod_switch_cells, c->lod_switch_cells, sizeof W.cfg.lod_switch_cells);
    W.cfg.lod_radius_cells = c->lod_radius_cells, W.cfg.lod_obj_radius_cells = c->lod_obj_radius_cells;
    W.cfg.tree_lod_cells = c->tree_lod_cells, W.cfg.tree_far_cells = c->tree_far_cells;
    W.cfg.fade_range_mult = c->fade_range_mult, W.cfg.fade_range_mult_items = c->fade_range_mult_items;
    W.cfg.min_screen_px = c->min_screen_px;
    wl_set_reach(c);
}

OskResult osk_world_init(const OskWorldConfig *cfg) {
    if (W.initialized) return OSK_ERR_BUSY;
    memset(&W, 0, sizeof W);
    W.sim_dt = 1.f / 30.f;
    osk_world_fade_ctx_defaults(&W.fade_ctx_mults);
    W.fade_ctx = OSK_FADE_CTX_DEFAULT;
    W.ctx_mult_obj = W.ctx_mult_item = W.ctx_mult_actor = 1.0f;
    W.cam_lod_scale = 1.0f;
    W.land_drop_amount = 230.0f;
    W.land_lod_fade_secs = 15.0f;
    W.lod_origin_t = 1.0f;
    if (cfg) W.cfg = *cfg;
    else osk_world_default_config(&W.cfg);
    if (W.cfg.terrain_radius < W.cfg.detail_radius) W.cfg.terrain_radius = W.cfg.detail_radius;
    if (W.cfg.max_refs_per_cell == 0 || W.cfg.max_refs_per_cell > 65532) W.cfg.max_refs_per_cell = 65532;
    if (!W.cfg.max_cells) {
        f32 pm = W.cfg.preload_max_cells > W.cfg.prefetch_max_cells ? W.cfg.preload_max_cells : W.cfg.prefetch_max_cells;
        u32 r = W.cfg.terrain_radius + W.cfg.hysteresis + (W.cfg.lod_align_terrain ? 3u : 0u) +
                (u32)ceilf(pm) + (W.cfg.preload_halo ? 2u : 1u);
        W.max_cells = (2 * r + 1) * (2 * r + 1);
    } else {
        W.max_cells = W.cfg.max_cells;
    }
    if (W.max_cells > 65535) W.max_cells = 65535;
    W.cells = (CellSlot *)oskshim_alloc(sizeof(CellSlot) * W.max_cells);
    W.scratch = (u16 *)oskshim_alloc(sizeof(u16) * (OSK_ALIGN_UP(W.cfg.max_refs_per_cell, 4u) + 4));
    W.lod_active = (LodActive *)oskshim_alloc(sizeof(LodActive) * (W.cfg.max_lod_active + 1));
    W.lod_mtx = (LodMtx *)oskshim_alloc(sizeof(LodMtx) * (W.cfg.max_lod_active + LOD_MTX_SPARE));
    if (W.lod_mtx) memset(W.lod_mtx, 0, sizeof(LodMtx) * (W.cfg.max_lod_active + LOD_MTX_SPARE));
    W.cell_heap_mem = (u8 *)oskshim_alloc(W.cfg.cell_heap_bytes);
    W.cell_heap = W.cell_heap_mem ? oskshim_heap_create(W.cell_heap_mem, W.cfg.cell_heap_bytes) : NULL;
    W.fade_mem = W.cfg.fade_frames ? (f32(*)[12])oskshim_alloc(sizeof(f32) * 12 * FADE_MTX_MAX * 2) : NULL; /* optional */
    W.fade_mtx = W.fade_mem;
    if (!W.cells || !W.scratch || !W.lod_active || !W.lod_mtx || !W.cell_heap) {
        oskshim_free(W.cells);
        oskshim_free(W.scratch);
        oskshim_free(W.lod_active);
        oskshim_free(W.lod_mtx);
        oskshim_free(W.cell_heap_mem);
        oskshim_free(W.fade_mem);
        memset(&W, 0, sizeof W);
        return OSK_ERR_NOMEM;
    }
    W.free_head = NONE;
    for (u32 i = W.max_cells; i-- > 0;) {
        W.cells[i].next_free = W.free_head;
        W.free_head = i;
    }
    W.proj_scale = W.cfg.viewport_height / (2.0f * tanf(1.134f * 0.5f));
    land_hide_load();
    light_fix_load();
    if (wl_init(&W.cfg) != OSK_OK || we_init(W.max_cells) != OSK_OK) OSK_LOGW("world: landscape/enable state disabled (no memory)");
    if (W.cfg.occlusion_enabled || WO.neon_on || OA.cores) {
        int off = WO.off, neon_on = WO.neon_on;
        memset(&WO, 0, sizeof WO);
        WO.off = off;
        WO.neon_on = neon_on;
        if (W.cfg.occlusion_enabled) occ_load();
        if (WO.neon_on || OA.cores) occ_neon_load();
        if ((WO.neon_on || OA.cores) && !WO.nm_mem) osk_occ_neon_init();
        if (OA.cores && !WO.neon_on) {
            OA.buf = osk_occ_async_start(OA.cores);
            if (OA.buf) OSK_LOGI("T-CORE3: occlusion test on its own thread (cores 0x%x)", OA.cores);
            else OSK_LOGW("T-CORE3: the occlusion thread did not start");
        }
        if (WO.box_count || WO.neon_on || W.cfg.occlusion_measure) {
            WO.cand = (OccCand *)oskshim_alloc(sizeof(OccCand) * OCC_CAND_MAX);
            if (W.cfg.occlusion_measure) {
                WO.dbg_world = (const f32 **)oskshim_alloc(sizeof(const f32 *) * OCC_CAND_MAX);
                WO.dbg_mesh = (u32 *)oskshim_alloc(sizeof(u32) * OCC_CAND_MAX);
                if (!WO.dbg_world || !WO.dbg_mesh) {
                    oskshim_free(WO.dbg_world);
                    oskshim_free(WO.dbg_mesh);
                    WO.dbg_world = NULL;
                    WO.dbg_mesh = NULL;
                }
            }
            if (!WO.cand) OSK_LOGW("world: occlusion disabled (no memory)");
        }
    }
    OSK_LOGI("world: T-LODRANGE object handoff delay %.3f simulation seconds", (double)W.cfg.lod_object_delay);
    OSK_LOGI("world: T-LODHOLE lod_cell_hide %u (%s)", W.cfg.lod_cell_hide,
             W.cfg.lod_cell_hide == 0 ? "pre-T-LODHOLE: object block hidden when any cell is ready"
             : W.cfg.lod_cell_hide == 2 ? "per settled cell, partly covered blocks drawn whole"
             : W.cfg.lod_cell_hide == 3 ? "per settled cell, forced fragment cut"
                                        : "per settled cell, cell ranges with cut fallback");
    W.initialized = 1;
    return OSK_OK;
}

void osk_world_shutdown(void) {
    if (!W.initialized) return;
    ap_trace_dump();
    osk_world_late_trace_dump();
    osk_world_close();
    wp_shutdown();
    wl_shutdown();
    oskshim_free(LF.mem);
    oskshim_free(LF.level);
    memset(&LF, 0, sizeof LF);
    we_shutdown();
    oskshim_free(W.cells);
    oskshim_free(W.scratch);
    oskshim_free(W.lod_active);
        oskshim_free(W.lod_mtx);
    oskshim_free(W.cell_heap_mem);
    oskshim_free(W.fade_mem);
    oskshim_free(WO.mem);
    oa_drop();
    if (osk_occ_async_stop()) { /* 0 = its thread is stuck with the table: leave both */
        osk_res_keep_shapes(0);
        oskshim_free(WO.nm_mem);
        if (WO.nm_mem) osk_occ_neon_shutdown();
    }
    oskshim_free(OA.lod_hid);
    OA.buf = NULL;
    OA.lod_hid = NULL;
    OA.lod_cap = 0;
    oskshim_free(WO.cand);
    oskshim_free(WO.dbg_world);
    oskshim_free(WO.dbg_mesh);
    {
        int off = WO.off, neon_on = WO.neon_on;
        memset(&WO, 0, sizeof WO);
        WO.off = off;
        WO.neon_on = neon_on;
    }
    for (u32 i = 0; i < W.widx_count; i++) {
        WorldIdx *x = &W.widx[i];
        if (x->sid) widx_drop_pending(x);
        oskshim_free(x->mem);
    }
    memset(&W, 0, sizeof W);
}

/* ---------------- cell data access (R1) ---------------- */
void osk_world_set_cell_listener(OskWorldCellListener fn, void *user) {
    W.listener = fn;
    W.listener_user = user;
}

const OskWorldCell *osk_world_cell(u32 id) {
    if (!W.initialized || !id || id > W.max_cells) return NULL;
    const CellSlot *s = &W.cells[id - 1];
    return (s->used && s->cstate == C_READY) ? &s->info : NULL;
}

u32 osk_world_ready_cells(const OskWorldCell **out, u32 max) {
    u32 n = 0;
    if (!W.initialized) return 0;
    for (u32 i = 0; i < W.max_cells && n < max; i++)
        if (W.cells[i].used && W.cells[i].cstate == C_READY) out[n++] = &W.cells[i].info;
    return n;
}

u32 osk_world_terrain_only_cells(s16 (*xy)[2], u32 max) {
    u32 n = 0;
    if (!W.initialized || W.mode != MODE_EXTERIOR) return 0;
    for (u32 i = 0; i < W.max_cells && n < max; i++) {
        const CellSlot *s = &W.cells[i];
        if (!s->used || s->cstate == C_READY || !s->terrain || !osk_res_terrain_gpu(s->terrain)) continue;
        xy[n][0] = (s16)s->gx;
        xy[n++][1] = (s16)s->gy;
    }
    return n;
}

int osk_world_mode(void) { return W.initialized ? W.mode : MODE_CLOSED; }

u32 osk_world_current_form(void) {
    if (!W.initialized) return 0;
    return W.mode == MODE_INTERIOR ? W.interior_form : W.mode == MODE_EXTERIOR ? W.world_form : 0;
}

u32 osk_world_terrain_world(void) { return (W.initialized && W.mode == MODE_EXTERIOR) ? W.terrain_world : 0; }

u32 osk_world_flags(void) { return (W.initialized && W.mode == MODE_EXTERIOR && W.hdr) ? W.hdr->flags : 0; }

int osk_world_ready_at(const f32 pos[3]) {
    if (!W.initialized || W.mode == MODE_CLOSED) return 0;
    if (W.mode == MODE_INTERIOR) {
        const CellSlot *s = &W.cells[W.interior_slot];
        return s->used && (s->cstate == C_READY || s->cstate == C_MISSING);
    }
    u32 e = grid_entry(floor_div_cell(pos[0]), floor_div_cell(pos[1]));
    if (e == NONE) return 1;
    if (!W.entry_slot[e]) return 0;
    const CellSlot *s = &W.cells[W.entry_slot[e] - 1];
    return s->cstate == C_READY || s->cstate == C_MISSING;
}

static f32 door_radius(const OskCellRef *r) {
    f32 rad = r->sphere[3];
    if (r->flags & OSK_REFF_SPHERE_ESTIMATED) rad = 96.f; /* placeholder sphere: assume a door-sized object */
    return rad < 32.f ? 32.f : rad > 192.f ? 192.f : rad;
}

const OskDoorLink *osk_world_pick_door(const f32 o[3], const f32 d[3], f32 reach, const OskCellRef **ref_out,
                                       u32 *cell_id_out, f32 *dist_out) {
    const OskDoorLink *best = NULL;
    const OskCellRef *best_ref = NULL;
    u32 best_cell = 0;
    f32 best_t = 1e30f;
    if (!W.initialized) return NULL;
    for (u32 i = 0; i < W.max_cells; i++) {
        const CellSlot *s = &W.cells[i];
        if (!s->used || s->cstate != C_READY || !s->info.door_count) continue;
        const OskWorldCell *c = &s->info;
        for (u32 k = 0; k < c->door_count; k++) {
            const OskDoorLink *l = &c->doors[k];
            if (l->ref_index >= c->ref_count || (l->flags & OSK_DOORLINK_DEST_UNRESOLVED)) continue;
            const OskCellRef *r = &c->refs[l->ref_index];
            /* the live enable state (Enable()/Disable(), enable parents, opposite-of-parent), not the plugin flag; the
             * static flag still applies when the enable tracker has no state for this cell */
            if (we_cand(i + 1u) ? we_ref_off(i + 1u, l->ref_index) : (r->flags & OSK_REFF_DISABLED) != 0) continue;
            f32 rad = door_radius(r);
            f32 v[3] = {r->sphere[0] - o[0], r->sphere[1] - o[1], r->sphere[2] - o[2]};
            f32 t = v[0] * d[0] + v[1] * d[1] + v[2] * d[2];
            f32 c2 = v[0] * v[0] + v[1] * v[1] + v[2] * v[2];
            f32 perp2 = c2 - t * t;
            if (perp2 > rad * rad) continue;
            if (sqrtf(c2) - rad > reach) continue; /* sphere surface out of reach */
            /* He looks towards it. Close by, inside its sphere, every way he looked hit it, also with his back to it (come in by
             * a door he read "Open Skyrim" wherever he looked, and CROSS took him out again): there it is the way he faces that
             * counts, 45 degrees to either side (not up or down: its middle may be at his chest). */
            if (c2 > rad * rad) {
                if (t <= 0.f) continue;
            } else {
                const f32 h = v[0] * d[0] + v[1] * d[1];
                if (h < 0.f || h * h < 0.5f * (v[0] * v[0] + v[1] * v[1]) * (d[0] * d[0] + d[1] * d[1])) continue;
            }
            if (t < best_t) {
                best_t = t;
                best = l;
                best_ref = r;
                best_cell = c->id;
            }
        }
    }
    if (ref_out) *ref_out = best_ref;
    if (cell_id_out) *cell_id_out = best_cell;
    if (dist_out) *dist_out = best ? best_t : 0.f;
    return best;
}

const OskDoorLink *osk_world_door_for_ref(u32 cell_id, u32 ref_index) {
    const OskWorldCell *c = osk_world_cell(cell_id);
    if (!c) return NULL;
    for (u32 k = 0; k < c->door_count; k++)
        if (c->doors[k].ref_index == ref_index && !(c->doors[k].flags & OSK_DOORLINK_DEST_UNRESOLVED)) return &c->doors[k];
    return NULL;
}

/* draw.h point_lights[8]: the cone of a shadow spotlight. It shines along its own X axis; dir = the other way (unit). */
static f32 light_cone(const OskWorldCell *c, const OskCellLightExt *x, f32 dir[3]) {
    dir[0] = dir[1] = 0.f, dir[2] = 1.f;
    if (!(x->flags & 0x400u) || x->ref_index >= c->ref_count) return 0.f;
    const f32 *w = c->refs[x->ref_index].world;
    const f32 l = sqrtf(w[0] * w[0] + w[4] * w[4] + w[8] * w[8]);
    if (!(l > 1e-6f)) return 0.f;
    for (int a = 0; a < 3; a++) dir[a] = -w[a * 4] / l;
    f32 fov = x->fov + x->fov_offset;
    /* Outdoors a slanted one shines all round, as before: at the summit's vision of the past (MQ206LightRedRim) the snow is red
     * all around the lamp in the original too, and was nearly grey here with the beams. */
    if (!c->interior && dir[2] < 0.85f) return 0.f;
    /* A slanted one this wide (five lamps, the torch before Helgen Keep's fire among them) does too: the programs that know
     * beams are twice as long, and it reaches most of the room (HARDWARE, at that fire: 15.5 -> 16.5 ms of GPU time). */
    if (fov > 110.f && dir[2] < 0.85f) return 0.f;
    fov = fov < 10.f ? 10.f : fov > 170.f ? 170.f : fov;
    const f32 t = tanf(fov * (0.5f * 3.14159265f / 180.f));
    return (x->falloff_exponent < 3.f ? -1.f : 1.f) / (t * t);
}

u32 osk_world_light_candidates(const f32 cam[3], f32 range_pad, const f32 *view_proj, OskLightCand *out, u32 max) {
    u32 n = 0;
    OskFrustum fr;
    if (!W.initialized) return 0;
    if (max > OSK_LSLOT_CAND) max = OSK_LSLOT_CAND;
    if (view_proj) {
        osk_frustum_from_matrix(&fr, view_proj);
        if (W.mode == MODE_INTERIOR && !W.portal_culling_off && W.room_cull)
            rooms_update(cam, view_proj);
    }
    const int rooms_on = W.mode == MODE_INTERIOR && !W.portal_culling_off && W.room_cull && W.room_vis_ok;
    for (u32 i = 0; i < W.max_cells; i++) {
        const CellSlot *s = &W.cells[i];
        if (!s->used || s->cstate != C_READY || !s->info.light_count) continue;
        const OskWorldCell *c = &s->info;
        for (u32 k = 0; k < c->light_count; k++) {
            /* C2: a light none of whose rooms is seen stays a candidate at a quarter of its score. Dropping it made the
             * lamps of a room the portal scissor lets in and out light the walls of the seen room on and off as the
             * camera moved (Helgen Keep's hearth light on the stones round the fireplace: 19.6 -> 5.4 in one frame). */
            const int unseen_room = rooms_on && s->light_room && s->light_room[k] && !(s->light_room[k] & W.room_visible);
            const OskCellLight *l = &c->lights[k];
            /* negative / off by default (exterior cells have no ext table: the low byte of the LIGH flags) */
            if ((l->color[3] | (c->light_ext ? c->light_ext[k].flags : 0)) & (0x4u | 0x20u)) continue;
            if (!(l->radius > 0.f) || l->fade < 0.f) continue;
            f32 dx = l->pos[0] - cam[0], dy = l->pos[1] - cam[1], dz = l->pos[2] - cam[2];
            f32 dist = sqrtf(dx * dx + dy * dy + dz * dz);
            if (dist > l->radius + range_pad) continue;
            if (view_proj) { /* a light whose sphere misses the view lights nothing in it */
                if (!osk_frustum_sphere(&fr, l->pos, l->radius)) continue;
            }
            const u8 *em = NULL;
            if (l->color[3] & LIGHT_LOOKUP) {
                u32 r = light_ref(c, l->form_id);
                if (r != 0xFFFFFFFFu && we_ref_off(i + 1, r)) continue;
                em = osk_world_emit_light(l->form_id);
            }
            f32 fade = l->fade > 0.f ? l->fade : 1.f;
            /* as the sun and the ambient: the renderer works on the colours as stored */
            f32 rgb[3] = {(f32)l->color[0] * (fade / 255.f), (f32)l->color[1] * (fade / 255.f), (f32)l->color[2] * (fade / 255.f)};
            if (em)
                for (int a = 0; a < 3; a++) rgb[a] *= (f32)em[a] * (1.f / 255.f);
            f32 lum = 0.2126f * rgb[0] + 0.7152f * rgb[1] + 0.0722f * rgb[2];
            f32 sc = lum * l->radius / (dist + 0.25f * l->radius + 1.f);
            if (unseen_room) sc *= 0.25f;
            if (!(sc > 0.f) || !max) continue;
            if (n == max && sc <= out[n - 1].score) continue;
            f32 level = 1.f;
            if (l->color[3] & 0xC8u) { /* flicker, slow flicker, pulse */
                const OskLightFixEntry *e = light_fix_find(l->form_id);
                if (e && e->flicker > 0.f) {
                    level = light_flicker(e, dist);
                    for (int a = 0; a < 3; a++) rgb[a] *= level;
                }
            }
            u32 j = n < max ? n++ : n - 1;
            for (; j > 0 && out[j - 1].score < sc; j--) out[j] = out[j - 1];
            OskLightCand *o = &out[j];
            /* the REFR form id; a light record without one falls back to its position */
            o->id = l->form_id ? (u64)l->form_id : ((u64)1 << 32 | (u32)((s32)l->pos[0] * 73856093 ^ (s32)l->pos[1] * 19349663));
            o->score = sc;
            o->level = level;
            for (int a = 0; a < 3; a++) o->l[a] = l->pos[a], o->l[4 + a] = rgb[a];
            o->l[3] = l->radius;
            f32 f = range_pad > 0.f ? (l->radius + range_pad - dist) / (0.4f * range_pad) : 1.f;
            o->l[7] = f > 1.f ? 1.f : f;
            o->dir[0] = o->dir[1] = 0.f, o->dir[2] = 1.f;
            o->l[8] = c->light_ext ? light_cone(c, &c->light_ext[k], o->dir) : 0.f;
            o->shadow = (u8)(c->light_ext && (c->light_ext[k].flags & 0x1C00u));
        }
    }
    return n;
}

u32 osk_world_pick_lights(const f32 cam[3], f32 range_pad, f32 out[][9], u32 max) {
    OskLightCand c[OSK_LSLOT_CAND];
    u32 n = osk_world_light_candidates(cam, range_pad, NULL, c, max);
    for (u32 i = 0; i < n; i++) {
        osk_light_cand_plain(&c[i]);
        memcpy(out[i], c[i].l, sizeof c[i].l);
        out[i][7] = 0.f;
    }
    return n;
}

void osk_world_set_portal_culling(int enabled) { W.portal_culling_off = !enabled; }

u32 osk_world_occ_debug(const f32 *const **worlds, const u32 **meshes) {
    if (worlds) *worlds = (const f32 *const *)WO.dbg_world;
    if (meshes) *meshes = WO.dbg_mesh;
    return WO.dbg_world ? WO.dbg_n : 0;
}

/* ---------------- T-INTROVIS: script-moved refs ----------------
 * A quest moves some non-actor refs (MQ101: the prisoner carts tethered to their horses). Their cell keeps drawing them
 * at the placement, so the cart stood still while its riders rolled away. The app passes the moved refs each frame;
 * a ref is looked up once in the ready cells (form id -> mesh key, placement, scale), its mesh acquired here (so it
 * stays when the placement cell unloads), the placement hidden, and the mesh drawn at the moved transform (same
 * rotation convention as the converter's REFR matrix: R = Rx(-x) Ry(-y) Rz(-z), scale of the placement). Cost: one
 * flag test per visible ref while the list is not empty (+ a compare over at most WM_MAX forms for persistent refs),
 * one sphere test and one emit per moved ref. */
#define WM_MAX 32 /* (the pipes, jets and water of Irkngthand: 19) */
static struct {
    u32 n;
    struct {
        u32 form;
        f32 pos[3], rot[3];
        u8 found, tried, snow;
        u8 dead;        /* dropped: kept in place (the render thread may still read world[]) until reclaimed */
        u32 dead_frame; /* W.frame it was dropped at */
        u64 key;
        OskResMesh mesh;
        double way;     /* driven so far, forwards (units) */
        f32 scale, center[3], radius; /* placement scale, sphere centre in the ref's local frame (unscaled), radius */
        f32 world[2][12];             /* this and the last build's matrix (the draw items point here) */
    } e[WM_MAX];
    u32 gen; /* bumped by a new entry: every ready cell is scanned (again) */
    u64 may; /* a bit for the last six of every form in the list */
} WM;

/* A script moves things that are not persistent, too: what its own script is about, as it loads (three of the four statues that
 * rise from the water at the end of Ustengrav stood there before). Which forms may be meant is told by six bits of theirs. */
static int wm_hidden(const OskCellRef *r) {
    if (!(WM.may >> (r->form_id & 63u) & 1u)) return 0;
    for (u32 i = 0; i < WM.n; i++)
        if (WM.e[i].found && !WM.e[i].dead && WM.e[i].form == r->form_id) return 1;
    return 0;
}

/* T-RT: a dropped moved-ref / door entry is not swap-deleted while a submitted draw list may still point at its world[]
 * matrices (the render thread draws the last build while the game thread runs the next frame): it is tombstoned and
 * its slot (and mesh reference) reclaimed two updates later, or at once without a render thread. */
static inline int rt_reclaimable(u32 dead_frame) { return !g_osk_render_sync || W.frame - dead_frame >= 2u; }

static void wm_matrix(const f32 pos[3], const f32 rot[3], f32 scale, f32 out[12]) {
    f32 cx = cosf(rot[0]), sx = sinf(rot[0]), cy = cosf(rot[1]), sy = sinf(rot[1]), cz = cosf(rot[2]), sz = sinf(rot[2]);
    const f32 r[9] = {cy * cz, cy * sz, -sy, sx * sy * cz - cx * sz, sx * sy * sz + cx * cz, sx * cy,
                      cx * sy * cz + sx * sz, cx * sy * sz - sx * cz, cx * cy};
    for (int i = 0; i < 3; i++) {
        out[i * 4 + 0] = r[i * 3 + 0] * scale;
        out[i * 4 + 1] = r[i * 3 + 1] * scale;
        out[i * 4 + 2] = r[i * 3 + 2] * scale;
        out[i * 4 + 3] = pos[i];
    }
}

/* Looks the unresolved forms up in the ready cells: each cell once when it becomes ready, all again after a new entry,
 * one cell per build. (It rescanned every ref of every cell each 30 builds, found or not: HARDWARE f9ca2ff a 7-11 ms
 * game-thread spike every 30 frames of the whiterun_city route.) */
static void wm_resolve(void) {
    int want = 0;
    for (u32 i = 0; i < WM.n; i++) {
        if (WM.e[i].dead) continue;
        want |= !WM.e[i].found;
        if (!WM.e[i].tried) {
            WM.e[i].tried = 1;
            WM.gen++;
        }
    }
    if (!want) return;
    for (u32 ci = 0; ci < W.max_cells; ci++) {
        CellSlot *s = &W.cells[ci];
        if (!s->used || s->cstate != C_READY || !s->refs || s->wm_gen == WM.gen) continue;
        s->wm_gen = WM.gen;
        const OskCellHeader *h = (const OskCellHeader *)s->payload;
        const u64 *keys = (const u64 *)(s->payload + h->mesh_offset);
        for (u32 j = 0; j < s->ref_total; j++) {
            const OskCellRef *r = &s->refs[j];
            if (!(WM.may >> (r->form_id & 63u) & 1u) || r->mesh_index >= h->mesh_count || !keys[r->mesh_index]) continue;
            for (u32 i = 0; i < WM.n; i++) {
                if (WM.e[i].found || WM.e[i].dead || WM.e[i].form != r->form_id) continue;
                f32 sc = r->scale > 0.f ? r->scale : 1.f, d[3] = {r->sphere[0] - r->pos[0], r->sphere[1] - r->pos[1], r->sphere[2] - r->pos[2]};
                for (int a = 0; a < 3; a++) /* local = M^T d / s^2 (M = s R) */
                    WM.e[i].center[a] = (r->world[a] * d[0] + r->world[4 + a] * d[1] + r->world[8 + a] * d[2]) / (sc * sc);
                WM.e[i].radius = r->sphere[3];
                WM.e[i].snow = osk_world_snow_lookup(r->base_form_id);
                WM.e[i].scale = sc;
                WM.e[i].key = keys[r->mesh_index];
                WM.e[i].mesh = osk_res_mesh_acquire(WM.e[i].key, 1.0f);
                WM.e[i].found = WM.e[i].mesh != 0;
                OSK_LOGI("world: moved ref %08x drawn at its script position (mesh %016llx, placement %.0f %.0f %.0f)",
                         (unsigned)r->form_id, (unsigned long long)WM.e[i].key, (double)r->pos[0], (double)r->pos[1], (double)r->pos[2]);
            }
        }
        return; /* one cell per build */
    }
}

static void wm_reclaim(u32 i) {
    if (WM.e[i].mesh) osk_res_release(WM.e[i].mesh);
    memset(&WM.e[i], 0, sizeof WM.e[0]);
}

void osk_world_set_moved_refs(const OskWorldMovedRef *refs, u32 count) {
    if (count > WM_MAX) count = WM_MAX;
    for (u32 i = 0; i < WM.n; i++) { /* drop entries no longer listed (tombstone, see rt_reclaimable) */
        if (WM.e[i].dead) continue;
        u32 k = 0;
        while (k < count && refs[k].form_id != WM.e[i].form) k++;
        if (k < count) continue;
        WM.e[i].dead = 1;
        WM.e[i].found = 0;
        WM.e[i].dead_frame = W.frame;
    }
    while (WM.n && WM.e[WM.n - 1].dead && rt_reclaimable(WM.e[WM.n - 1].dead_frame)) wm_reclaim(--WM.n);
    for (u32 k = 0; k < count; k++) {
        u32 i = 0;
        while (i < WM.n && (WM.e[i].dead || WM.e[i].form != refs[k].form_id)) i++;
        if (i == WM.n) {
            u32 f = 0; /* a reclaimable tombstone first, else a new slot */
            while (f < WM.n && !(WM.e[f].dead && rt_reclaimable(WM.e[f].dead_frame))) f++;
            if (f < WM.n) {
                wm_reclaim(f);
                i = f;
            } else {
                if (WM.n >= WM_MAX) break;
                memset(&WM.e[WM.n], 0, sizeof WM.e[0]);
                WM.n++;
            }
            WM.e[i].form = refs[k].form_id;
        } else {
            const f32 fwd = (refs[k].pos[0] - WM.e[i].pos[0]) * sinf(refs[k].rot[2]) + (refs[k].pos[1] - WM.e[i].pos[1]) * cosf(refs[k].rot[2]);
            if (fabsf(fwd) < 100.f) WM.e[i].way += fwd; /* (further in a frame: it was put there) */
        }
        memcpy(WM.e[i].pos, refs[k].pos, sizeof WM.e[i].pos);
        memcpy(WM.e[i].rot, refs[k].rot, sizeof WM.e[i].rot);
    }
    WM.may = 0;
    for (u32 i = 0; i < WM.n; i++) if (!WM.e[i].dead) WM.may |= (u64)1 << (WM.e[i].form & 63u);
}

static void wm_emit(const OskFrameView *v, OskDrawList *out) {
    if (!WM.n) return;
    wm_resolve();
    for (u32 i = 0; i < WM.n; i++) {
        if (!WM.e[i].found || WM.e[i].dead || wp_draws_form(WM.e[i].form)) continue;
        f32 *m = WM.e[i].world[W.mtx_flip];
        wm_matrix(WM.e[i].pos, WM.e[i].rot, WM.e[i].scale, m);
        f32 c[3];
        for (int a = 0; a < 3; a++)
            c[a] = m[a * 4] * WM.e[i].center[0] + m[a * 4 + 1] * WM.e[i].center[1] + m[a * 4 + 2] * WM.e[i].center[2] + m[a * 4 + 3];
        if (osk_frustum_sphere(&W.frustum, c, WM.e[i].radius) == OSK_CULL_OUT) continue;
        f32 dx = c[0] - v->cam_pos[0], dy = c[1] - v->cam_pos[1], dz = c[2] - v->cam_pos[2];
        f32 dist = sqrtf(dx * dx + dy * dy + dz * dz);
        osk_res_touch(WM.e[i].mesh, osk_res_priority(dist, WM.e[i].radius, W.proj_scale, 1.0f));
        const u32 first = out->count;
        W.cart_way = WM.e[i].way / (WM.e[i].scale > 0.f ? WM.e[i].scale : 1.f);
        emit_mesh(out, WM.e[i].mesh, m, dist, v, 0, NULL, WM.e[i].snow, 0, 0);
        W.cart_way = 0.;
        if (W.sun_probe && W.mode == MODE_EXTERIOR) {
            for (int a = 0; a < 3; a++) c[a] += v->sun_dir[a] * (WM.e[i].radius < 60.f ? WM.e[i].radius : 60.f); /* out of itself */
            const u8 shade = W.sun_probe(WM.e[i].form, c);
            for (u32 k = first; k < out->count; k++) out->items[k].sun_shade = shade;
        }
    }
}

static void wm_clear(void) {
    for (u32 i = 0; i < WM.n; i++)
        if (WM.e[i].mesh) osk_res_release(WM.e[i].mesh);
    memset(&WM, 0, sizeof WM);
}

/* ---------------- refs the physics moved (osk_world_set_phys_refs) ---------------- */
static struct {
    u32 n;
    struct {
        u32 cell, ref;
        f32 at[12];
        f32 world[2][12]; /* this and the last build's (the draw items point here) */
    } e[OSK_WORLD_PHYS_REFS];
} PHW;

static void ph_clear(void) { PHW.n = 0; }

static CellSlot *ph_cell(u32 id) {
    if (!W.initialized || !id || id > W.max_cells) return NULL;
    CellSlot *s = &W.cells[id - 1];
    return s->used && s->cstate == C_READY && s->refs ? s : NULL;
}

void osk_world_set_phys_refs(const OskWorldPhysRef *refs, u32 count) {
    if (count > OSK_WORLD_PHYS_REFS) count = OSK_WORLD_PHYS_REFS;
    for (u32 i = 0; i < PHW.n; i++) { /* the old set's bits (a cell that went away took its bits along) */
        CellSlot *s = ph_cell(PHW.e[i].cell);
        if (s && s->phys_bits && PHW.e[i].ref < s->ref_total) s->phys_bits[PHW.e[i].ref >> 5] &= ~(1u << (PHW.e[i].ref & 31u));
    }
    u32 n = 0;
    for (u32 k = 0; k < count; k++) {
        CellSlot *s = ph_cell(refs[k].cell_id);
        const u32 ri = refs[k].ref_index;
        if (!s || ri >= s->ref_total || (s->refs[ri].flags & OSK_REFF_BATCHED)) continue; /* a batch cannot lose one ref */
        if (!s->phys_bits) {
            const u32 words = (s->ref_total + 31u) >> 5;
            s->phys_bits = (u32 *)oskshim_heap_alloc(W.cell_heap, words * 4u);
            if (!s->phys_bits) continue;
            memset(s->phys_bits, 0, words * 4u);
        }
        s->phys_bits[ri >> 5] |= 1u << (ri & 31u);
        PHW.e[n].cell = refs[k].cell_id, PHW.e[n].ref = ri; /* world[] untouched: last build's items read it */
        memcpy(PHW.e[n].at, refs[k].world, sizeof PHW.e[n].at);
        n++;
    }
    PHW.n = n;
}

static void ph_emit(const OskFrameView *v, OskDrawList *out) {
    for (u32 i = 0; i < PHW.n; i++) {
        CellSlot *s = ph_cell(PHW.e[i].cell);
        if (!s) continue;
        const OskCellRef *r = &s->refs[PHW.e[i].ref];
        if (r->mesh_index >= s->mesh_count) continue;
        const OskResMesh m = s->mesh_res[r->mesh_index];
        if (!m) continue;
        f32 *w = PHW.e[i].world[W.mtx_flip];
        memcpy(w, PHW.e[i].at, sizeof PHW.e[i].at);
        /* the placement's sphere, carried along (centre relative to the origin is kept by the rotation's frame) */
        f32 d[3] = {r->sphere[0] - r->pos[0], r->sphere[1] - r->pos[1], r->sphere[2] - r->pos[2]}, lo[3], c[3];
        const f32 sc = r->scale > 0.f ? r->scale : 1.f;
        for (int a = 0; a < 3; a++) lo[a] = (r->world[a] * d[0] + r->world[4 + a] * d[1] + r->world[8 + a] * d[2]) / (sc * sc);
        for (int a = 0; a < 3; a++) c[a] = w[a * 4] * lo[0] + w[a * 4 + 1] * lo[1] + w[a * 4 + 2] * lo[2] + w[a * 4 + 3];
        const f32 rad = r->sphere[3];
        if (osk_frustum_sphere(&W.frustum, c, rad) == OSK_CULL_OUT) continue;
        const f32 dx = c[0] - v->cam_pos[0], dy = c[1] - v->cam_pos[1], dz = c[2] - v->cam_pos[2], dist = sqrtf(dx * dx + dy * dy + dz * dz);
        osk_res_touch(m, osk_res_priority(dist, rad, W.proj_scale, 1.0f));
        const u32 look = (u32)osk_world_snow_lookup(r->base_form_id) | osk_world_shade_lookup(r->form_id) << 8;
        emit_mesh(out, m, w, dist, v, 0, NULL, look, 0, 0);
    }
}

/* ---------------- doors that stand open or swing (osk_world_set_doors) ---------------- */
static struct {
    u32 n, walls;
    struct {
        u32 form, parts, look;
        u8 slot, hold, show; /* show: drawn (it and the form's others are in) */
        u8 ready;
        u8 dead;        /* dropped: tombstoned until rt_reclaimable (render thread may read world[]) */
        u32 dead_frame;
        OskResMesh mesh[OSK_WORLD_DOOR_PARTS];
        f32 sphere[OSK_WORLD_DOOR_PARTS][4];
        f32 at[OSK_WORLD_DOOR_PARTS][12];
        f32 world[2][OSK_WORLD_DOOR_PARTS][12]; /* this and the last build's (the draw items point here) */
    } e[OSK_WORLD_DOORS];
} DW;

static int dw_hidden(const OskCellRef *r) {
    if (!DW.n || !((r->flags & OSK_REFF_DOOR) || DW.walls)) return 0;
    for (u32 i = 0; i < DW.n; i++)
        if (!DW.e[i].dead && !DW.e[i].hold && DW.e[i].form == r->form_id) return DW.e[i].show;
    return 0;
}
static void dw_drop(u32 i) {
    for (u32 k = 0; k < DW.e[i].parts; k++)
        if (DW.e[i].mesh[k]) osk_res_release(DW.e[i].mesh[k]);
    memset(&DW.e[i], 0, sizeof DW.e[i]);
}
void osk_world_set_doors(const OskWorldDoor *d, u32 count) {
    if (count > OSK_WORLD_DOORS) count = OSK_WORLD_DOORS;
    for (u32 i = 0; i < DW.n; i++) { /* tombstone dropped doors (see rt_reclaimable) */
        if (DW.e[i].dead) continue;
        u32 k = 0;
        while (k < count && (d[k].form_id != DW.e[i].form || d[k].slot != DW.e[i].slot)) k++;
        if (k < count) continue;
        DW.e[i].dead = 1;
        DW.e[i].ready = DW.e[i].show = 0;
        DW.e[i].dead_frame = W.frame;
    }
    while (DW.n && DW.e[DW.n - 1].dead && rt_reclaimable(DW.e[DW.n - 1].dead_frame)) dw_drop(--DW.n);
    DW.walls = 0;
    for (u32 k = 0; k < count; k++) {
        u32 i = 0;
        DW.walls += d[k].wall;
        while (i < DW.n && (DW.e[i].dead || DW.e[i].form != d[k].form_id || DW.e[i].slot != d[k].slot)) i++;
        if (i == DW.n) {
            u32 f = 0;
            while (f < DW.n && !(DW.e[f].dead && rt_reclaimable(DW.e[f].dead_frame))) f++;
            if (f < DW.n) {
                dw_drop(f);
                i = f;
            } else {
                if (DW.n >= OSK_WORLD_DOORS) break;
                DW.n++;
            }
            DW.e[i].form = d[k].form_id;
            DW.e[i].slot = d[k].slot;
            DW.e[i].parts = d[k].parts < OSK_WORLD_DOOR_PARTS ? d[k].parts : OSK_WORLD_DOOR_PARTS;
            DW.e[i].look = (u32)osk_world_snow_lookup(d[k].base_form_id) | osk_world_shade_lookup(d[k].form_id) << 8;
            for (u32 p = 0; p < DW.e[i].parts; p++) DW.e[i].mesh[p] = osk_res_mesh_acquire(d[k].part[p].mesh, 1.0f);
        }
        DW.e[i].hold = d[k].hold;
        for (u32 p = 0; p < DW.e[i].parts; p++) {
            memcpy(DW.e[i].at[p], d[k].part[p].world, sizeof d[k].part[p].world);
            memcpy(DW.e[i].sphere[p], d[k].part[p].sphere, sizeof d[k].part[p].sphere);
        }
    }
}
static void dw_emit(const OskFrameView *v, OskDrawList *out) {
    for (u32 i = 0; i < DW.n; i++) { /* all of a form at once */
        u8 show = !DW.e[i].dead && !DW.e[i].hold;
        for (u32 k = 0; k < DW.n && show; k++) show = DW.e[k].form != DW.e[i].form || DW.e[k].dead || DW.e[k].hold || DW.e[k].ready;
        DW.e[i].show = show;
    }
    for (u32 i = 0; i < DW.n; i++) {
        if (DW.e[i].dead) continue;
        u8 ready = 1;
        memcpy(DW.e[i].world[W.mtx_flip], DW.e[i].at, sizeof DW.e[i].at);
        for (u32 p = 0; p < DW.e[i].parts; p++) ready &= DW.e[i].mesh[p] && osk_res_mesh_gpu(DW.e[i].mesh[p]);
        for (u32 p = 0; p < DW.e[i].parts; p++) {
            const f32 *c = DW.e[i].sphere[p];
            const f32 dx = c[0] - v->cam_pos[0], dy = c[1] - v->cam_pos[1], dz = c[2] - v->cam_pos[2], dist = sqrtf(dx * dx + dy * dy + dz * dz);
            osk_res_touch(DW.e[i].mesh[p], osk_res_priority(dist, c[3] < 0.f ? 64.f : c[3], W.proj_scale, 1.0f));
            if (DW.e[i].show && c[3] >= 0.f && osk_frustum_sphere(&W.frustum, c, c[3]) != OSK_CULL_OUT) emit_mesh(out, DW.e[i].mesh[p], DW.e[i].world[W.mtx_flip][p], dist, v, 0, k_shuts, DW.e[i].look, 0, 0);
        }
        DW.e[i].ready = ready; /* the placement goes in the next build, as these come */
    }
}
void osk_world_set_sun_probe(u8 (*fn)(u32 key, const f32 p[3])) { W.sun_probe = fn; }
static void dw_clear(void) {
    while (DW.n) dw_drop(--DW.n);
}

/* ---------------- props (world_prop_anim.c): draws and what it needs of the cells ---------------- */
static void pr_emit(const OskFrameView *v, OskDrawList *out) {
    const WpDraw *d;
    const u32 n = wp_build(W.mtx_flip, &d);
    for (u32 i = 0; i < n; i++) {
        const f32 *c = d[i].sphere, rad = c[3];
        if (osk_frustum_sphere(&W.frustum, c, rad) == OSK_CULL_OUT) continue;
        const f32 dx = c[0] - v->cam_pos[0], dy = c[1] - v->cam_pos[1], dz = c[2] - v->cam_pos[2], dist = sqrtf(dx * dx + dy * dy + dz * dz);
        osk_res_touch(d[i].mesh, osk_res_priority(dist, rad, W.proj_scale, 1.0f));
        if (!v->local_map) {
            const f32 far_at = d[i].ref_flags & OSK_REFF_VISIBLE_DISTANT ? 0.f : osk_world_fade_range_limit(rad, OSK_WORLD_FADE_OBJECT);
            if ((far_at > 0.f && dist > far_at) || !osk_world_room_visible_sphere(c, rad)) continue;
        }
        const u8 *glow = osk_world_emit_lookup(d[i].form);
        const u32 first = out->count;
        emit_mesh(out, d[i].mesh, d[i].world, dist, v, 0, glow ? glow : k_shuts, d[i].look, 0, d[i].fade);
        if (!d[i].fade) continue;
        for (u32 k = first; k < out->count; k++) { /* what is blended has no dither: its own alpha goes */
            OskDrawItem *it = &out->items[k];
            if (it->pass != OSK_PASS_TRANSLUCENT) continue;
            if (!it->tint[3]) it->tint[0] = it->tint[1] = it->tint[2] = it->tint[3] = 255;
            it->tint[3] = (u8)((u32)it->tint[3] * d[i].fade / 255u), it->dither_fade = 0, it->snow = OSK_DRAW_BODY;
        }
    }
}

/* From here on they go as lists, one draw item each (OskManyDraw): beyond all that is loaded, where hardly anything else is seen
 * through. 286 of them, an item each, took 3.5 ms of the render thread's time on the way to Riverwood.
 * Which there are is worked out for a view somewhat wider than this one and holds for some frames: from place to place and through
 * their models it was half a millisecond, in every frame. The renderer leaves out those beyond the picture's edge. */
#define CLOUDS_FAR (5.f * OSK_CELL_SIZE)
#define CLOUDS_KEEP 8u         /* frames at the most (osk_res_touch: what is in use) */
#define CLOUDS_STEP 100.f      /* so far he may go, */
#define CLOUDS_TURN 0.995f     /* and so far turn (cosine, 0.1 of a radian) */
#define CLOUDS_WIDER 0.2f      /* the wider view: its sides turned out by that */
#define CLOUDS_MOST 512u
int g_osk_world_clouds; /* off: up to 3 ms of the graphics chip and 2 ms of the render thread; script word "clouds 1" */
static struct {
    WCloudDraw d[CLOUDS_MOST];
    OskManyOne one[CLOUDS_MOST]; /* of d[0 .. many) */
    struct { u32 first, count; } list[4];
    u32 n, many, lists, age, world, dropped;
    f32 cam[3], ahead[3], left[3];
    u8 kept;
} CE;
static void clouds_wider(OskFrustum *f) {
    const f32 c = cosf(CLOUDS_WIDER), s = sinf(CLOUDS_WIDER);
    for (int i = 0; i < 6; i++) {
        f32 *p = f->p[i];
        if (i < 4) {
            for (int k = 0; k < 3; k++) p[k] = p[k] * c + f->p[4][k] * s;
            const f32 l = sqrtf(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]), q = l > 0.f ? 1.f / l : 1.f;
            for (int k = 0; k < 3; k++) p[k] *= q;
            p[3] = -(p[0] * CE.cam[0] + p[1] * CE.cam[1] + p[2] * CE.cam[2]);
        }
        p[3] += CLOUDS_STEP;
    }
}
static void clouds_look(const OskFrameView *v) {
    static const f32 k_slice[] = {24.f * OSK_CELL_SIZE, 10.f * OSK_CELL_SIZE, CLOUDS_FAR}; /* (so that what else is seen through in between keeps its order) */
    static struct { OskGpuMesh gpu; u16 submesh; u8 plain, known; OskResMesh mesh; f32 asks; } m[W_CLOUD_MODELS]; /* their models */
    static u8 k_used[W_CLOUD_MODELS];
    OskFrustum f = W.frustum;
    memcpy(CE.cam, v->cam_pos, sizeof CE.cam);
    memcpy(CE.ahead, f.p[4], sizeof CE.ahead), memcpy(CE.left, f.p[0], sizeof CE.left);
    clouds_wider(&f);
    CE.world = W.world_form, CE.age = 0, CE.many = CE.lists = 0;
    CE.n = w_clouds_draws(W.world_form, v->cam_pos, v->z_far + CLOUDS_STEP, &f, CE.d, CLOUDS_MOST);
    CE.dropped = w_clouds_dropped();
    CE.kept = 1;
    memset(m, 0, sizeof m);
    u32 models = 0, i = 0;
    for (u32 s = 0; s < sizeof k_slice / sizeof *k_slice; s++) {
        const u32 first = i;
        for (; i < CE.n && CE.d[i].dist >= k_slice[s]; i++) {
            const WCloudDraw *d = &CE.d[i];
            const u32 k = d->model;
            if (!m[k].known) {
                const OskResSubmeshInfo *subs = NULL;
                u32 n = 0, wait = 0;
                m[k].gpu = osk_res_mesh_emit_info(d->mesh, &subs, &n, NULL, NULL, NULL, &wait);
                m[k].plain = m[k].gpu && n == 1u && !subs[0].billboard && !subs[0].idle && subs[0].pass == OSK_PASS_TRANSLUCENT;
                m[k].submesh = m[k].plain ? subs[0].submesh : 0;
                m[k].mesh = d->mesh, m[k].known = 1, k_used[models++] = (u8)k;
            }
            const f32 asks = osk_res_priority(d->dist, d->radius, W.proj_scale, 1.0f);
            if (asks > m[k].asks) m[k].asks = asks; /* (each model is told once: 290 places, 50 models) */
            OskManyOne *o = &CE.one[i];
            memset(o, 0, sizeof *o);
            CE.kept &= m[k].plain; /* (one not there yet, or of another kind: looked at again in the next frame) */
            o->mesh = m[k].plain ? m[k].gpu : 0, o->world = d->world, o->ball = d->ball, o->model = (u16)k, o->submesh = m[k].submesh, o->id = (u16)d->id;
        }
        if (i > first) CE.list[CE.lists].first = first, CE.list[CE.lists++].count = i - first;
    }
    CE.many = i;
    for (u32 k = 0; k < models; k++) osk_res_touch(m[k_used[k]].mesh, m[k_used[k]].asks);
}
static void clouds_emit(const OskFrameView *v, OskDrawList *out) {
    if (W.mode != MODE_EXTERIOR || v->world_map || v->local_map || !g_osk_world_clouds) return;
    const f32 *a = W.frustum.p[4], *l = W.frustum.p[0], dx = v->cam_pos[0] - CE.cam[0], dy = v->cam_pos[1] - CE.cam[1], dz = v->cam_pos[2] - CE.cam[2];
    if (!CE.kept || ++CE.age >= CLOUDS_KEEP || CE.world != W.world_form || CE.dropped != w_clouds_dropped() || dx * dx + dy * dy + dz * dz > CLOUDS_STEP * CLOUDS_STEP ||
        a[0] * CE.ahead[0] + a[1] * CE.ahead[1] + a[2] * CE.ahead[2] < CLOUDS_TURN || l[0] * CE.left[0] + l[1] * CE.left[1] + l[2] * CE.left[2] < CLOUDS_TURN)
        clouds_look(v);
    OskManyOne *one = CE.many ? (OskManyOne *)osk_frame_alloc(CE.many * sizeof(OskManyOne), 16) : NULL;
    if (one) {
        memcpy(one, CE.one, CE.many * sizeof *one);
        for (u32 i = 0; i < CE.many; i++) memcpy(one[i].tint, CE.d[i].tint, 4);
    }
    for (u32 s = 0; s < CE.lists && one; s++) {
        const u32 from = CE.list[s].first, end = from + CE.list[s].count;
        u32 plain = from, at = out->count;
        while (plain < end && !one[plain].mesh) plain++; /* (the first one there: what the renderer sets up) */
        for (u32 i = from; i < end && !CE.kept; i++) { /* (not there yet: counted as such) */
            if (one[i].mesh) continue;
            const u32 before = out->count;
            emit_mesh(out, CE.d[i].mesh, CE.d[i].world, CE.d[i].dist, v, 0, CE.d[i].tint, 0, 0, 0);
            W.stats.draws_cloud += out->count - before;
        }
        if (plain == end) continue;
        OskManyDraw *many = (OskManyDraw *)osk_frame_alloc(sizeof *many, 16);
        const WCloudDraw *d = &CE.d[plain];
        at = out->count;
        if (many) emit_mesh(out, d->mesh, d->world, d->dist, v, 0, d->tint, 0, 0, 0);
        if (!many || out->count != at + 1u) continue; /* (full) */
        many->one = one + plain, many->count = end - plain;
        out->items[at].many = many, out->items[at].snow = OSK_DRAW_MANY;
        W.stats.draws_cloud += many->count;
    }
    for (u32 i = CE.many; i < CE.n; i++) {
        osk_res_touch(CE.d[i].mesh, osk_res_priority(CE.d[i].dist, CE.d[i].radius, W.proj_scale, 1.0f));
        W.stats.draws_cloud += (u32)emit_mesh(out, CE.d[i].mesh, CE.d[i].world, CE.d[i].dist, v, 0, CE.d[i].tint, 0, 0, 0);
    }
}

int w_ref_find(u32 form, u32 *cell_id, u32 *ref_index) {
    if (!W.initialized || W.mode == MODE_CLOSED) return 0;
    for (int pass = 0; pass < 2; pass++) /* they are sorted by form id; a table that is not is looked through */
        for (u32 i = 0; i < W.max_cells; i++) {
            const CellSlot *s = &W.cells[i];
            if (!s->used || s->cstate != C_READY) continue;
            u32 k = pass ? 0 : light_ref(&s->info, form);
            for (; pass && k < s->info.ref_count && s->info.refs[k].form_id != form; k++) {}
            if (k >= s->info.ref_count) continue;
            *cell_id = i + 1u;
            *ref_index = k;
            return 1;
        }
    return 0;
}
int osk_world_ref_looks_picked(u32 ref) {
    u32 cell, ri;
    const CellSlot *s = w_ref_find(ref, &cell, &ri) ? ph_cell(cell) : NULL;
    for (u32 k = 0; s && s->ntwin && k < s->nunb; k++)
        if (s->ref_src[k] == ri) return s->ref_mesh[k] >= s->mesh_count - s->ntwin && s->mesh_res[s->ref_mesh[k]] && osk_res_state(s->mesh_res[s->ref_mesh[k]]) != OSK_RES_FAILED;
    return 0;
}
OskResMesh w_ref_mesh(u32 cell_id, u32 ri) {
    const CellSlot *s = ph_cell(cell_id);
    return s && ri < s->ref_total && s->refs[ri].mesh_index < s->mesh_count ? s->mesh_res[s->refs[ri].mesh_index] : 0;
}
int w_ref_set_prop(u32 cell_id, u32 ri, int on) {
    CellSlot *s = ph_cell(cell_id);
    if (!s || ri >= s->ref_total) return 0;
    if (!s->prop_bits) {
        const u32 bytes = ((s->ref_total + 31u) >> 5) * 4u;
        if (!on) return 1;
        s->prop_bits = (u32 *)oskshim_heap_alloc(W.cell_heap, bytes);
        if (!s->prop_bits) return 0;
        memset(s->prop_bits, 0, bytes);
    }
    if (on) s->prop_bits[ri >> 5] |= 1u << (ri & 31u);
    else s->prop_bits[ri >> 5] &= ~(1u << (ri & 31u));
    return 1;
}
/* One of a static batch moves: the batch's references are drawn one by one from here on. */
void w_ref_unbatch(u32 cell_id, u32 ri) {
    CellSlot *s = ph_cell(cell_id);
    if (!s || !s->nbatch || ri >= s->ref_total || !(s->refs[ri].flags & OSK_REFF_BATCHED)) return;
    for (u32 k = s->n4a; k < s->n4; k++)
        if (s->ref_src[k] == ri && s->ref_batch[k] != 0xFFFFu) {
            batch_fallback(s, s->ref_batch[k]);
            return;
        }
}
void w_cell_lights_mark(u32 cell_id) {
    CellSlot *s = ph_cell(cell_id);
    if (!s || !s->payload) return;
    const OskCellHeader *h = (const OskCellHeader *)s->payload;
    if (s->info.light_count) light_state_mark(&s->info, (OskCellLight *)(void *)(s->payload + h->light_offset), h->light_count);
}
int w_script_moved(u32 form, f32 pos[3], f32 rot[3]) {
    for (u32 i = 0; i < WM.n; i++) {
        if (WM.e[i].dead || WM.e[i].form != form) continue;
        memcpy(pos, WM.e[i].pos, sizeof WM.e[i].pos);
        memcpy(rot, WM.e[i].rot, sizeof WM.e[i].rot);
        return 1;
    }
    return 0;
}
int w_script_moved_at(u32 i, u32 *form, f32 pos[3], f32 rot[3]) {
    if (i >= WM.n) return 0;
    *form = WM.e[i].dead ? 0u : WM.e[i].form;
    memcpy(pos, WM.e[i].pos, sizeof WM.e[i].pos);
    memcpy(rot, WM.e[i].rot, sizeof WM.e[i].rot);
    return 1;
}
void w_euler_matrix(const f32 pos[3], const f32 rot[3], f32 scale, f32 out[12]) { wm_matrix(pos, rot, scale, out); }
int w_door_shown(u32 form) {
    for (u32 i = 0; i < DW.n; i++)
        if (!DW.e[i].dead && DW.e[i].show && DW.e[i].form == form) return 1;
    return 0;
}
u32 w_cell_slots(void) { return W.initialized ? W.max_cells : 0; }
int w_cell_refs(u32 slot, WCellRefs *o) {
    const CellSlot *s = &W.cells[slot];
    if (!s->used || s->cstate != C_READY || !s->refs) return 0;
    o->cell = &s->info;
    o->x = s->sx, o->y = s->sy, o->z = s->sz, o->r = s->sr;
    o->src = s->ref_src;
    o->n4 = s->n4;
    o->bits[0] = s->prop_bits, o->bits[1] = s->phys_bits;
    memcpy(o->bmin, s->bmin, sizeof o->bmin);
    memcpy(o->bmax, s->bmax, sizeof o->bmax);
    return 1;
}
int w_phys_moved(u32 i, u32 *cell_id, u32 *ref_index, const f32 **world) {
    if (i >= PHW.n) return 0;
    *cell_id = PHW.e[i].cell, *ref_index = PHW.e[i].ref, *world = PHW.e[i].at;
    return 1;
}

/* Dynamic Macro Sun-Visibility heightfield + building canopy sampler (world_sunmap.h). */
static const OskOccTerrainCell *sunmap_find_terr(u32 tw, s32 gx, s32 gy) {
    u32 lo = 0, hi = WO.nm_terr_count;
    while (lo < hi) {
        u32 mid = lo + (hi - lo) / 2u;
        const OskOccTerrainCell *tc = &WO.nm_terr[mid];
        int cmp = (tc->world_form_id < tw) ? -1 : (tc->world_form_id > tw) ? 1
                  : (tc->grid_y < gy) ? -1 : (tc->grid_y > gy) ? 1 /* OSOM is sorted (world, grid_y, grid_x) */
                  : (tc->grid_x < gx) ? -1 : (tc->grid_x > gx) ? 1 : 0;
        if (cmp < 0) lo = mid + 1u;
        else hi = mid;
    }
    if (lo < WO.nm_terr_count && WO.nm_terr[lo].world_form_id == tw && WO.nm_terr[lo].grid_x == gx &&
        WO.nm_terr[lo].grid_y == gy)
        return &WO.nm_terr[lo];
    return NULL;
}

void w_sunmap_fill_heights(f32 origin_x, f32 origin_y, f32 step, u32 size, f32 *h_terr, f32 *h_canopy) {
    if (!h_terr || !h_canopy || !size) return;
    static const f32 k_no_terr = -1.0e9f;
    if (!W.initialized || W.mode != MODE_EXTERIOR) {
        for (u32 i = 0; i < size * size; i++) h_terr[i] = h_canopy[i] = k_no_terr;
        return;
    }
    const u32 tw = W.terrain_world ? W.terrain_world : W.world_form; /* same key as cell_load's occ_terr lookup */
    const f32 span = (f32)size * step;
    const s32 gx0 = floor_div_cell(origin_x);
    const s32 gy0 = floor_div_cell(origin_y);
    const s32 gx1 = floor_div_cell(origin_x + span - 1.0f);
    const s32 gy1 = floor_div_cell(origin_y + span - 1.0f);

    /* Unmapped cells (outside occmesh terrain coverage, e.g. walled-city borders) use k_no_terr so they
     * stay sunlit and never fabricate +1300u phantom border cliffs from default_land_height or ref z_max. */
    for (u32 i = 0; i < size * size; i++) h_terr[i] = k_no_terr;

    /* Fill pure terrain elevation cell by cell from 5x5 occ_neon terrain cells. Real-time EVSM handles all
     * buildings, platforms, walls, arches and trees; stamping static bounding spheres into h_canopy turned
     * flat city roads and terraces (sr >= 1400) into 600-1000u tall fake occluders over sunlit plazas. */
    for (s32 gy = gy0; gy <= gy1; gy++) {
        const f32 cy0 = (f32)gy * OSK_CELL_SIZE;
        s32 ty0 = (s32)floorf((cy0 - origin_y) / step);
        s32 ty1 = (s32)ceilf((cy0 + OSK_CELL_SIZE - origin_y) / step);
        if (ty0 < 0) ty0 = 0;
        if (ty1 > (s32)size) ty1 = (s32)size;
        if (ty0 >= ty1) continue;
        for (s32 gx = gx0; gx <= gx1; gx++) {
            const f32 cx0 = (f32)gx * OSK_CELL_SIZE;
            s32 tx0 = (s32)floorf((cx0 - origin_x) / step);
            s32 tx1 = (s32)ceilf((cx0 + OSK_CELL_SIZE - origin_x) / step);
            if (tx0 < 0) tx0 = 0;
            if (tx1 > (s32)size) tx1 = (s32)size;
            if (tx0 >= tx1) continue;

            const OskOccTerrainCell *tc = WO.nm_terr_count ? sunmap_find_terr(tw, gx, gy) : NULL;
            if (tc) {
                for (s32 ty = ty0; ty < ty1; ty++) {
                    f32 wy = origin_y + ((f32)ty + 0.5f) * step;
                    f32 ly = (wy - cy0) * (4.0f / OSK_CELL_SIZE);
                    if (ly < 0.0f) ly = 0.0f;
                    if (ly > 3.999f) ly = 3.999f;
                    u32 iy = (u32)ly;
                    f32 fy = ly - (f32)iy;
                    for (s32 tx = tx0; tx < tx1; tx++) {
                        f32 wx = origin_x + ((f32)tx + 0.5f) * step;
                        f32 lx = (wx - cx0) * (4.0f / OSK_CELL_SIZE);
                        if (lx < 0.0f) lx = 0.0f;
                        if (lx > 3.999f) lx = 3.999f;
                        u32 ix = (u32)lx;
                        f32 fx = lx - (f32)ix;
                        f32 h00 = tc->h[iy * 5u + ix];
                        f32 h10 = tc->h[iy * 5u + ix + 1u];
                        f32 h01 = tc->h[(iy + 1u) * 5u + ix];
                        f32 h11 = tc->h[(iy + 1u) * 5u + ix + 1u];
                        f32 hx0 = h00 + (h10 - h00) * fx;
                        f32 hx1 = h01 + (h11 - h01) * fx;
                        h_terr[(u32)ty * size + (u32)tx] = hx0 + (hx1 - hx0) * fy;
                    }
                }
            }
        }
    }
    memcpy(h_canopy, h_terr, (size_t)size * size * sizeof(f32));
}

/* Frustum-independent light-space shadow caster emission: iterates loaded cells, batches, unbatched refs,
 * quest-moved props (prisoner carts!), and swinging doors against ONLY the directional light prism.
 * Objects exiting the camera frustum or behind the camera keep casting rock-solid shadows! */
enum { CAST_ALL, CAST_RESTS, CAST_TURNS }; /* of a mill or a wheel: what stands still, or what turns, as it is now */
static void emit_shadow_mesh(OskDrawList *out, OskResMesh m, const f32 *world, int part) {
    if (!m || !world) return;
    const OskResSubmeshInfo *subs;
    u32 n;
    OskGpuMesh g = osk_res_mesh_draw_info(m, &subs, &n, NULL);
    if (!g) return;
    for (u32 i = 0; i < n; i++) {
        if ((subs[i].pass != OSK_PASS_OPAQUE && subs[i].pass != OSK_PASS_ALPHA_TEST) || subs[i].scabbard) continue;
        if (subs[i].idle == OSK_IDLE_HAWK || subs[i].idle == OSK_IDLE_HAWK_NEST) continue; /* (shadows know the place it is stored at only) */
        if (out->shadow_caster_count >= out->shadow_caster_capacity) return;
        const int turns = subs[i].idle >= 1u && subs[i].idle <= OSK_IDLE_ROTORS;
        const int cart = (subs[i].idle == OSK_IDLE_CART_FRONT || subs[i].idle == OSK_IDLE_CART_REAR) && W.cart_way != 0.;
        if (part != CAST_ALL && turns != (part == CAST_TURNS)) continue;
        const f32 *wi = world;
        if ((part == CAST_TURNS || cart) && idle_motion_on()) {
            f32 *iw = (f32 *)osk_frame_alloc(12 * sizeof(f32), 16);
            if (iw) osk_idle_world(iw, world, subs[i].idle, cart ? W.cart_way : W.lod_sim_time), wi = iw;
        }
        OskDrawItem *it = &out->shadow_casters[out->shadow_caster_count++];
        memset(it, 0, sizeof *it);
        it->mesh = g;
        it->submesh = subs[i].submesh;
        it->pass = subs[i].pass;
        it->world = wi;
    }
}
static int cell_turns(const CellSlot *s, u32 ri) {
    for (u32 k = 0; k < s->nturn; k++) if (s->turn[k] == ri) return 1;
    return 0;
}

/* 4-wide NEON + portable light-space shadow prism sphere culler.
 * Padding lanes in s->sr[] hold OSK_CULL_PAD_RADIUS (-1e30f) < 48.0f so they are always rejected. */
static u32 cull_shadow_spheres(const f32 *sx, const f32 *sy, const f32 *sz, const f32 *sr, u32 n4,
                               const f32 R[3], f32 ro, const f32 U[3], f32 uo, const f32 L[3], f32 lo,
                               f32 rad, f32 z_min_pad, f32 z_max_pad, u16 *out) {
    u32 nv = 0;
#ifdef OSK_WORLD_NEON
    const float32x4_t vRx = vdupq_n_f32(R[0]), vRy = vdupq_n_f32(R[1]), vRz = vdupq_n_f32(R[2]), vRo = vdupq_n_f32(ro);
    const float32x4_t vUx = vdupq_n_f32(U[0]), vUy = vdupq_n_f32(U[1]), vUz = vdupq_n_f32(U[2]), vUo = vdupq_n_f32(uo);
    const float32x4_t vLx = vdupq_n_f32(-L[0]), vLy = vdupq_n_f32(-L[1]), vLz = vdupq_n_f32(-L[2]), vLo = vdupq_n_f32(lo);
    const float32x4_t vRad = vdupq_n_f32(rad), vMinR = vdupq_n_f32(40.0f);
    const float32x4_t vZmin = vdupq_n_f32(z_min_pad), vZmax = vdupq_n_f32(z_max_pad);
    for (u32 k = 0; k < n4; k += 4) {
        const float32x4_t vr = vld1q_f32(sr + k);
        uint32x4_t m = osk_vcgeq_f32(vr, vMinR);
        const float32x4_t vx = vld1q_f32(sx + k), vy = vld1q_f32(sy + k), vz = vld1q_f32(sz + k);
        const float32x4_t lim = vaddq_f32(vRad, vr);
        const float32x4_t lx = vabsq_f32(vmlaq_f32(vmlaq_f32(vmlaq_f32(vRo, vRx, vx), vRy, vy), vRz, vz));
        m = vandq_u32(m, osk_vcleq_f32(lx, lim));
        const float32x4_t ly = vabsq_f32(vmlaq_f32(vmlaq_f32(vmlaq_f32(vUo, vUx, vx), vUy, vy), vUz, vz));
        m = vandq_u32(m, osk_vcleq_f32(ly, lim));
        const float32x4_t lz = vmlaq_f32(vmlaq_f32(vmlaq_f32(vLo, vLx, vx), vLy, vy), vLz, vz);
        m = vandq_u32(m, osk_vcleq_f32(lz, vaddq_f32(vZmax, vr)));
        m = vandq_u32(m, osk_vcgeq_f32(lz, vsubq_f32(vZmin, vr)));
        const u64 mb = vget_lane_u64(vreinterpret_u64_u16(vmovn_u32(m)), 0);
        if (!mb) continue;
        out[nv] = (u16)k;       nv += (u32)(mb & 1u);
        out[nv] = (u16)(k + 1); nv += (u32)((mb >> 16) & 1u);
        out[nv] = (u16)(k + 2); nv += (u32)((mb >> 32) & 1u);
        out[nv] = (u16)(k + 3); nv += (u32)((mb >> 48) & 1u);
    }
#else
    for (u32 k = 0; k < n4; k++) {
        const f32 r = sr[k];
        if (r < 40.0f) continue;
        const f32 lim = rad + r;
        if (fabsf(R[0] * sx[k] + R[1] * sy[k] + R[2] * sz[k] + ro) > lim) continue;
        if (fabsf(U[0] * sx[k] + U[1] * sy[k] + U[2] * sz[k] + uo) > lim) continue;
        const f32 lz = lo - (L[0] * sx[k] + L[1] * sy[k] + L[2] * sz[k]);
        if (lz > z_max_pad + r || lz < z_min_pad - r) continue;
        out[nv++] = (u16)k;
    }
#endif
    return nv;
}

u32 osk_world_build_shadow_casters_ex(const OskFrameView *v, f32 radius, OskDrawList *out, u32 flags) {
    if (!W.initialized || W.mode != MODE_EXTERIOR || !v || !out || !out->shadow_casters || !out->shadow_caster_capacity)
        return 0;
    if (v->interior || v->world_map || v->local_map || v->sun_dir[2] <= 0.05f || radius <= 1.0f || !flags) return 0;

    f32 L[3] = {v->sun_dir[0], v->sun_dir[1], v->sun_dir[2]};
    f32 ll = sqrtf(L[0] * L[0] + L[1] * L[1] + L[2] * L[2]);
    if (ll < 1e-6f) return 0;
    L[0] /= ll; L[1] /= ll; L[2] /= ll;
    f32 up0[3] = {0.f, 0.f, 1.f};
    if (fabsf(L[2]) > 0.98f) { up0[0] = 0.f; up0[1] = 1.f; up0[2] = 0.f; }
    f32 R[3] = {up0[1] * L[2] - up0[2] * L[1], up0[2] * L[0] - up0[0] * L[2], up0[0] * L[1] - up0[1] * L[0]};
    f32 rl = sqrtf(R[0] * R[0] + R[1] * R[1] + R[2] * R[2]);
    if (rl > 1e-6f) { R[0] /= rl; R[1] /= rl; R[2] /= rl; }
    f32 U[3] = {L[1] * R[2] - L[2] * R[1], L[2] * R[0] - L[0] * R[2], L[0] * R[1] - L[1] * R[0]};

    f32 cen[3];
    osk_shadow_center(v, cen);
    /* The renderer's box (gfx_shadow.c) stays put while the camera moves up to its recentre distance, and its cached layer
     * is rebuilt when the set of casters inside it changes: the margin keeps that set independent of the camera. */
    const f32 rad = radius + 800.0f;
    const f32 z_min_pad = -5500.0f;  /* tall trees/hills/towers upwind toward the sun still cast into the box */
    const f32 z_max_pad = 2600.0f;
    const f32 aR[3] = {fabsf(R[0]), fabsf(R[1]), fabsf(R[2])};
    const f32 aU[3] = {fabsf(U[0]), fabsf(U[1]), fabsf(U[2])};
    const f32 ro = -(R[0] * cen[0] + R[1] * cen[1] + R[2] * cen[2]);
    const f32 uo = -(U[0] * cen[0] + U[1] * cen[1] + U[2] * cen[2]);
    const f32 lo = (L[0] * cen[0] + L[1] * cen[1] + L[2] * cen[2]);
    const u32 start = out->shadow_caster_count;

    if (flags & OSK_WORLD_SH_STATIC) for (u32 ci = 0; ci < W.max_cells; ci++) {
        const CellSlot *s = &W.cells[ci];
        if (!s->used) continue;
        /* Terrain-only cells (no OSKC detail loaded: the outer terrain ring) still put their ground in the shadow map,
         * or EVSM compared casters against cleared depth there (a hard shadow edge where the detail ring ends). */
        if (s->cstate != C_READY || !s->nren) goto terrain;
        /* Fast light-space AABB reject for the whole cell */
        const f32 cc[3] = {0.5f * (s->bmin[0] + s->bmax[0]) - cen[0],
                           0.5f * (s->bmin[1] + s->bmax[1]) - cen[1],
                           0.5f * (s->bmin[2] + s->bmax[2]) - cen[2]};
        const f32 he[3] = {0.5f * (s->bmax[0] - s->bmin[0]),
                           0.5f * (s->bmax[1] - s->bmin[1]),
                           0.5f * (s->bmax[2] - s->bmin[2])};
        const f32 clx = R[0] * cc[0] + R[1] * cc[1] + R[2] * cc[2];
        const f32 er = aR[0] * he[0] + aR[1] * he[1] + aR[2] * he[2];
        if (fabsf(clx) > rad + er) goto terrain;
        const f32 cly = U[0] * cc[0] + U[1] * cc[1] + U[2] * cc[2];
        const f32 eu = aU[0] * he[0] + aU[1] * he[1] + aU[2] * he[2];
        if (fabsf(cly) > rad + eu) goto terrain;

        u32 any_fallback = 0;
        for (u32 b = 0; b < s->nbatch; b++) {
            if (s->batch_fallback[b]) { any_fallback = 1; continue; }
            const OskCellBatch *cb = &s->batches[b];
            const f32 r = cb->sphere[3];
            const f32 dx = cb->sphere[0] - cen[0], dy = cb->sphere[1] - cen[1], dz = cb->sphere[2] - cen[2];
            if (fabsf(R[0] * dx + R[1] * dy + R[2] * dz) > rad + r) continue;
            if (fabsf(U[0] * dx + U[1] * dy + U[2] * dz) > rad + r) continue;
            const f32 lz = -(L[0] * dx + L[1] * dy + L[2] * dz);
            if (lz > z_max_pad + r || lz < z_min_pad - r) continue;
            OskResMesh m = s->batch_res[b];
            if (!m || !osk_res_mesh_gpu(m)) m = s->batch_lod_res[b];
            if (m && osk_res_mesh_gpu(m)) emit_shadow_mesh(out, m, cb->world, CAST_ALL);
        }

        const u8 *hid = we_mask(ci + 1);
        const u32 seg_n4[2] = {s->n4a, any_fallback ? s->n4 - s->n4a : 0};
        const u32 seg_off[2] = {0, s->n4a};
        for (u32 sg = 0; sg < 2; sg++) {
            const u32 o = seg_off[sg], n4 = seg_n4[sg];
            if (!n4) continue;
            const u32 nv = cull_shadow_spheres(s->sx + o, s->sy + o, s->sz + o, s->sr + o, n4,
                                               R, ro, U, uo, L, lo, rad, z_min_pad, z_max_pad, W.scratch);
            for (u32 k = 0; k < nv; k++) {
                const u32 i = o + W.scratch[k];
                if (sg == 1 && !s->batch_fallback[s->ref_batch[i]]) continue;
                const u32 ri = s->ref_src[i];
                if (hid && hid[ri]) continue;
                if (dw_hidden(&s->refs[ri]) || wm_hidden(&s->refs[ri]) || ph_hidden(s, ri) || pr_hidden(s, ri)) continue;
                OskResMesh m = s->mesh_res[s->ref_mesh[i]];
                if (!m || !osk_res_mesh_gpu(m)) continue;
                emit_shadow_mesh(out, m, s->refs[ri].world, cell_turns(s, ri) ? CAST_RESTS : CAST_ALL);
            }
        }
        /* Emit nearby terrain quadrants into shadow map so EVSM blurs casters against real ground depth
         * (giving exact linear 1-f anti-aliased penumbra on grass/roads + real-time hillside self-shadowing!).
         * Each quadrant is tested on its own light-space box, so terrain-only cells far from the shadow box cost 4 tests. */
    terrain:
        if (s->terrain) {
            OskGpuMesh tg = osk_res_terrain_gpu(s->terrain);
            if (tg) {
                const f32 x0 = (f32)s->gx * OSK_CELL_SIZE, y0 = (f32)s->gy * OSK_CELL_SIZE, hs = OSK_CELL_SIZE * 0.5f;
                const f32 tcz = 0.5f * (s->tz_min + s->tz_max) - cen[2];
                const f32 thz = 0.5f * (s->tz_max - s->tz_min) + 16.f;
                const f32 tcx = x0 + hs - cen[0], tcy = y0 + hs - cen[1];
                const f32 cer = aR[0] * hs + aR[1] * hs + aR[2] * thz;
                if (fabsf(R[0] * tcx + R[1] * tcy + R[2] * tcz) > rad + cer) continue;
                const f32 ceu = aU[0] * hs + aU[1] * hs + aU[2] * thz;
                if (fabsf(U[0] * tcx + U[1] * tcy + U[2] * tcz) > rad + ceu) continue;
                const u32 hide = land_hide_mask(s->gx, s->gy);
                const f32 qhe[3] = {hs * 0.5f, hs * 0.5f, thz};
                const f32 qer = aR[0] * qhe[0] + aR[1] * qhe[1] + aR[2] * qhe[2];
                const f32 qeu = aU[0] * qhe[0] + aU[1] * qhe[1] + aU[2] * qhe[2];
                for (u32 q = 0; q < 4; q++) {
                    if (hide & (1u << q)) continue;
                    if (out->shadow_caster_count >= out->shadow_caster_capacity) break;
                    const f32 qc[3] = {x0 + (q & 1) * hs + hs * 0.5f - cen[0],
                                       y0 + (q >> 1) * hs + hs * 0.5f - cen[1],
                                       tcz};
                    if (fabsf(R[0] * qc[0] + R[1] * qc[1] + R[2] * qc[2]) > rad + qer) continue;
                    if (fabsf(U[0] * qc[0] + U[1] * qc[1] + U[2] * qc[2]) > rad + qeu) continue;
                    OskDrawItem *it = &out->shadow_casters[out->shadow_caster_count++];
                    memset(it, 0, sizeof *it);
                    it->mesh = tg;
                    it->submesh = (u16)q;
                    it->pass = OSK_PASS_TERRAIN;
                }
            }
        }
    }

    out->shadow_static_count = out->shadow_caster_count;

    /* The sails of windmills and the wheels of water mills: they are no part of the layer that is kept */
    for (u32 ci = 0; ci < W.max_cells; ci++) {
        const CellSlot *s = &W.cells[ci];
        if (!s->used || s->cstate != C_READY || !s->nren || !s->nturn) continue;
        const u8 *hid = we_mask(ci + 1);
        for (u32 k = 0; k < s->nturn; k++) {
            const u32 ri = s->turn[k];
            const OskCellRef *r = &s->refs[ri];
            if ((hid && hid[ri]) || dw_hidden(r) || wm_hidden(r) || ph_hidden(s, ri) || pr_hidden(s, ri)) continue;
            const f32 dx = r->sphere[0] - cen[0], dy = r->sphere[1] - cen[1], dz = r->sphere[2] - cen[2], rr = r->sphere[3];
            if (fabsf(R[0] * dx + R[1] * dy + R[2] * dz) > rad + rr) continue;
            if (fabsf(U[0] * dx + U[1] * dy + U[2] * dz) > rad + rr) continue;
            const OskResMesh m = s->mesh_res[r->mesh_index];
            if (m && osk_res_mesh_gpu(m)) emit_shadow_mesh(out, m, r->world, CAST_TURNS);
        }
    }

    /* Moved props (prisoner carts in MQ101, quest-moved props) — NEVER frustum-culled! */
    for (u32 i = 0; i < WM.n; i++) {
        if (!WM.e[i].found || !WM.e[i].mesh || wp_draws_form(WM.e[i].form)) continue;
        const f32 *m = WM.e[i].world[W.mtx_flip];
        f32 c[3];
        for (int a = 0; a < 3; a++)
            c[a] = m[a * 4] * WM.e[i].center[0] + m[a * 4 + 1] * WM.e[i].center[1] + m[a * 4 + 2] * WM.e[i].center[2] + m[a * 4 + 3];
        const f32 dx = c[0] - cen[0], dy = c[1] - cen[1], dz = c[2] - cen[2], r = WM.e[i].radius;
        if (fabsf(R[0] * dx + R[1] * dy + R[2] * dz) > rad + r) continue;
        if (fabsf(U[0] * dx + U[1] * dy + U[2] * dz) > rad + r) continue;
        W.cart_way = WM.e[i].way / (WM.e[i].scale > 0.f ? WM.e[i].scale : 1.f);
        emit_shadow_mesh(out, WM.e[i].mesh, m, CAST_ALL);
        W.cart_way = 0.;
    }

    /* Refs the physics moved (knocked-over props, thrown items): their placement is hidden (ph_hidden) above, so
     * without this they cast no shadow at all. Same sphere transform as ph_emit; the matrix slot is the one this
     * build's draw items use. */
    for (u32 i = 0; i < PHW.n; i++) {
        const CellSlot *s = ph_cell(PHW.e[i].cell);
        if (!s) continue;
        const OskCellRef *r = &s->refs[PHW.e[i].ref];
        if (r->mesh_index >= s->mesh_count || r->sphere[3] < 32.0f) continue;
        const OskResMesh m = s->mesh_res[r->mesh_index];
        if (!m || !osk_res_mesh_gpu(m)) continue;
        f32 *w = PHW.e[i].world[W.mtx_flip];
        memcpy(w, PHW.e[i].at, sizeof PHW.e[i].at); /* identical to what ph_emit wrote this build */
        f32 d[3] = {r->sphere[0] - r->pos[0], r->sphere[1] - r->pos[1], r->sphere[2] - r->pos[2]}, lo[3], c[3];
        const f32 sc = r->scale > 0.f ? r->scale : 1.f;
        for (int a = 0; a < 3; a++) lo[a] = (r->world[a] * d[0] + r->world[4 + a] * d[1] + r->world[8 + a] * d[2]) / (sc * sc);
        for (int a = 0; a < 3; a++) c[a] = w[a * 4] * lo[0] + w[a * 4 + 1] * lo[1] + w[a * 4 + 2] * lo[2] + w[a * 4 + 3] - cen[a];
        const f32 pr = r->sphere[3];
        if (fabsf(R[0] * c[0] + R[1] * c[1] + R[2] * c[2]) > rad + pr) continue;
        if (fabsf(U[0] * c[0] + U[1] * c[1] + U[2] * c[2]) > rad + pr) continue;
        emit_shadow_mesh(out, m, w, CAST_ALL);
    }

    /* Props away from their placement: the matrices pr_emit gave this build */
    {
        const WpDraw *pd;
        const u32 np = wp_draws(&pd);
        for (u32 i = 0; i < np; i++) {
            const f32 dx = pd[i].sphere[0] - cen[0], dy = pd[i].sphere[1] - cen[1], dz = pd[i].sphere[2] - cen[2], pr = pd[i].sphere[3];
            if (pr < 32.0f || !osk_res_mesh_gpu(pd[i].mesh)) continue;
            if (fabsf(R[0] * dx + R[1] * dy + R[2] * dz) > rad + pr) continue;
            if (fabsf(U[0] * dx + U[1] * dy + U[2] * dz) > rad + pr) continue;
            emit_shadow_mesh(out, pd[i].mesh, pd[i].world, CAST_ALL);
        }
    }

    /* Swinging / open doors */
    for (u32 i = 0; i < DW.n; i++) {
        if (!DW.e[i].show) continue;
        for (u32 p = 0; p < DW.e[i].parts; p++) {
            const f32 *c = DW.e[i].sphere[p];
            const f32 dx = c[0] - cen[0], dy = c[1] - cen[1], dz = c[2] - cen[2];
            if (c[3] < 0.f) continue;
            if (fabsf(R[0] * dx + R[1] * dy + R[2] * dz) > rad + c[3]) continue;
            if (fabsf(U[0] * dx + U[1] * dy + U[2] * dz) > rad + c[3]) continue;
            emit_shadow_mesh(out, DW.e[i].mesh[p], DW.e[i].world[W.mtx_flip][p], CAST_ALL);
        }
    }

    return out->shadow_caster_count - start;
}

u32 osk_world_build_shadow_casters(const OskFrameView *v, f32 radius, OskDrawList *out) {
    return osk_world_build_shadow_casters_ex(v, radius, out, OSK_WORLD_SH_MOVERS | OSK_WORLD_SH_STATIC);
}
