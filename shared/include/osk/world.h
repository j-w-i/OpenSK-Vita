/* World payloads v1: world index, cells, terrain. CONTRACT FILE. (contract v1.4: reserved fields only, sizes asserted)
 *
 * Coordinates: Skyrim world units, right-handed, Z up. Exterior cell (x,y) covers
 * [x*4096, (x+1)*4096) x [y*4096, (y+1)*4096). REFR rotations are Skyrim's Euler radians;
 * the rotation matrix is R = Rz(-rz)... NOTE: the converter is the single source of truth for the
 * exact convention; it ALSO emits the final 3x4 world matrix per reference so runtime code never
 * re-derives Bethesda's Euler order.
 *
 * Keys:
 *   world index : osk_synth_key(OSK_ASSET_WORLD,   world_form_id, 0, 0)
 *   ext. cell   : osk_synth_key(OSK_ASSET_CELL,    world_form_id, (u32)(s32)grid_x, (u32)(s32)grid_y)
 *   int. cell   : osk_synth_key(OSK_ASSET_CELL,    0, cell_form_id, 0)
 *   terrain     : osk_synth_key(OSK_ASSET_TERRAIN, world_form_id, (u32)(s32)grid_x, (u32)(s32)grid_y)
 * Form IDs are load-order-resolved (Skyrim.esm = 0x00, Update.esm = 0x01, ...) exactly as the game
 * resolves them, so they can be traced back to records.
 */
#ifndef OSK_WORLD_H
#define OSK_WORLD_H

#include "types.h"
#ifdef __vita__ /* (newlib's sys/types.h makes `quad` a macro, which would rename the field below for whoever includes it later) */
#include <sys/types.h>
#undef quad
#endif

#ifdef __vita__ /* newlib renames every `quad` from there on (OskTerrainHeader.quad), so its own line comes first and goes */
#include <sys/types.h>
#undef quad
#endif

#define OSK_WORLD_MAGIC OSK_FOURCC('O', 'S', 'K', 'W')
#define OSK_CELL_MAGIC OSK_FOURCC('O', 'S', 'K', 'C')
#define OSK_TERRAIN_MAGIC OSK_FOURCC('O', 'S', 'K', 'L')
#define OSK_WORLD_VERSION 1

/* ---------------- World index ---------------- */
typedef struct OskWorldCellEntry {
    s16 grid_x, grid_y;
    u16 flags;          /* OSK_CELLF_* */
    u16 ref_count;      /* number of renderable refs (for budgeting) */
    f32 z_min, z_max;   /* terrain+refs vertical bounds */
} OskWorldCellEntry;    /* 16 B, sorted by (grid_y, grid_x) */

typedef struct OskWorldLodEntry {
    s16 grid_x, grid_y; /* south-west cell of the LOD block */
    u8 level;           /* 4, 8, 16, 32 (cells per side) */
    u8 kind;            /* 0 = terrain .btr (vertices local to the block's SW corner: world = v + (grid_x*4096, grid_y*4096, 0)),
                           1 = objects .bto (vertices already in world space),
                           2 = trees .btt [v1.4]: mesh_key is NOT a mesh but the key of an OSKB tree-billboard block
                               (osk/landscape.h, osk_treelod_key; pak entry type OSK_ASSET_WORLD, stored in the world
                               pak). Runtimes that only draw kinds 0/1 must ignore kind 2. */
    u16 reserved;
    u64 mesh_key;       /* OSK_ASSET_MESH key (kind 0/1); OSKB block key (kind 2) */
} OskWorldLodEntry;     /* 16 B */
OSK_STATIC_ASSERT(sizeof(OskWorldLodEntry) == 16, "OskWorldLodEntry size");

typedef struct OskWorldHeader {
    u32 magic;          /* OSK_WORLD_MAGIC */
    u16 version;
    u16 flags;
    u32 world_form_id;
    char editor_id[32];
    s16 min_x, min_y, max_x, max_y; /* grid bounds of converted cells */
    f32 default_water_height;
    f32 default_land_height;
    u32 cell_count;
    u32 cell_offset;    /* OskWorldCellEntry[] */
    u32 lod_count;
    u32 lod_offset;     /* OskWorldLodEntry[] */
    u32 reserved[4];    /* B3: [0] parent world (WNAM), [1] PNAM use-parent flags, [2] world whose LOD blocks the LOD
                           entries reference; [3] unused. Water / tree LOD / grass tables: osk/landscape.h [v1.4]. */
} OskWorldHeader;
OSK_STATIC_ASSERT(sizeof(OskWorldHeader) == 92, "OskWorldHeader size");

/* ---------------- Cell ---------------- */
enum {
    OSK_CELLF_EXTERIOR = 1u << 0,
    OSK_CELLF_INTERIOR = 1u << 1,
    OSK_CELLF_HAS_TERRAIN = 1u << 2,
    OSK_CELLF_HAS_WATER = 1u << 3
};

enum {
    OSK_REFF_PERSISTENT = 1u << 0,
    OSK_REFF_DISABLED = 1u << 1,    /* initially disabled */
    OSK_REFF_VISIBLE_DISTANT = 1u << 2,
    OSK_REFF_LIGHT = 1u << 3,       /* base is LIGH with a mesh */
    OSK_REFF_DOOR = 1u << 4,
    OSK_REFF_ACTIVATOR = 1u << 5,
    OSK_REFF_CONTAINER = 1u << 6,
    OSK_REFF_FLORA = 1u << 7,       /* TREE/FLOR: foliage */
    OSK_REFF_MARKER = 1u << 8,      /* editor marker, never rendered */
    OSK_REFF_ENABLE_PARENT = 1u << 9, /* [v1.4] ref has an XESP enable parent: entry in the cell's OskCellEnableParent
                                         table (OskCellHeader.enable_parent_offset) */
    OSK_REFF_SPHERE_ESTIMATED = 1u << 15 /* sphere is a placeholder (mesh bounds unknown at conversion) */
};

typedef struct OskCellRef {
    u32 form_id;        /* REFR form id */
    u32 base_form_id;   /* STAT/MSTT/TREE/FURN/DOOR/... */
    u16 mesh_index;     /* index into cell mesh table, 0xFFFF = no mesh */
    u16 flags;          /* OSK_REFF_* */
    f32 pos[3];
    f32 rot[3];         /* source Euler radians, kept for traceability/save-games */
    f32 scale;
    f32 world[12];      /* row-major 3x4 object->world matrix (rotation*scale | translation) */
    f32 sphere[4];      /* world-space bounding sphere */
} OskCellRef;           /* 104 B */
OSK_STATIC_ASSERT(sizeof(OskCellRef) == 104, "OskCellRef size");

typedef struct OskCellLight {
    u32 form_id;
    f32 pos[3];
    f32 radius;
    u8 color[4];        /* rgb, [3] = low 8 bits of LIGH flags */
    f32 fade;
} OskCellLight;         /* 28 B */

/* [v1.4] XESP enable parent. Skyrim enables/disables a child ref together with its parent REFR/ACHR: the child is
 * enabled iff parent_enabled XOR (flags & OSK_ENABLE_PARENT_OPPOSITE). The parent may live in another cell (often the
 * world's persistent cell, which the converter distributes by position) or be an actor; resolve by form id.
 * Table sorted by ref_index (16-byte aligned section of the OSKC payload). */
enum {
    OSK_ENABLE_PARENT_OPPOSITE = 1u << 0, /* XESP flag 0x01 "Set Enable State to Opposite of Parent" */
    OSK_ENABLE_PARENT_POP_IN = 1u << 1    /* XESP flag 0x02 "Pop In" (no fade when the state changes) */
};
typedef struct OskCellEnableParent {
    u32 ref_index;        /* index into this cell's OskCellRef table */
    u32 parent_form_id;   /* load-order-resolved form id of the parent reference */
    u32 flags;            /* OSK_ENABLE_PARENT_* (XESP flags byte) */
    u32 parent_ref_index; /* parent's index in this cell's ref table, 0xFFFFFFFF if it is not in this cell */
} OskCellEnableParent;  /* 16 B */
OSK_STATIC_ASSERT(sizeof(OskCellEnableParent) == 16, "OskCellEnableParent size");

typedef struct OskCellHeader {
    u32 magic;          /* OSK_CELL_MAGIC */
    u16 version;
    u16 flags;          /* OSK_CELLF_* */
    u32 form_id;        /* CELL form id */
    u32 world_form_id;  /* 0 for interiors */
    s16 grid_x, grid_y;
    f32 bounds_min[3];  /* world-space AABB of terrain + refs */
    f32 bounds_max[3];
    f32 water_height;
    u32 ref_count;
    u32 ref_offset;         /* OskCellRef[] */
    u32 mesh_count;
    u32 mesh_offset;        /* u64 mesh_keys[mesh_count] (8-aligned) */
    u32 light_count;
    u32 light_offset;       /* OskCellLight[] */
    u64 terrain_key;        /* 0 = none */
    u8 ambient[4];          /* interiors: XCLL ambient rgb */
    u8 directional[4];      /* interiors: XCLL directional rgb */
    u8 fog_near_color[4];
    u8 fog_far_color[4];
    f32 fog_near, fog_far;
    u32 lighting_template;  /* LTMP form id */
    char editor_id[32];
    /* [v1.4] (were reserved[0..2], zero in older paks) */
    u32 enable_parent_count;  /* OskCellEnableParent[] entries */
    u32 enable_parent_offset; /* from payload start, 16-aligned, 0 if count == 0 */
    u32 water_form_id;        /* WATR form id of this cell's water: CELL XCWT, else the world default (WRLD NAM2);
                                 0 = none/unknown. Parameters: OSKQ water table (osk/landscape.h) */
    u32 reserved;
} OskCellHeader;
OSK_STATIC_ASSERT(sizeof(OskCellHeader) == 160, "OskCellHeader size");

/* ---------------- Terrain (one exterior cell) ----------------
 * LAND = 33x33 vertex grid over the cell (spacing 128 units). The converter splits it into the 4
 * Skyrim quadrants (17x17 vertices each, shared edges duplicated) because each quadrant has its own
 * base texture + alpha layers.
 * Per quadrant q:
 *   vertices: 289 OSK_VF_TERRAIN vertices @ quad[q].vertex_offset, row-major (y rows, x columns)
 *   weights : 289 u8[4] @ quad[q].weight_offset = opacity of layer_keys[1..4] (layer 0 = base, implied
 *             1 - sum, the converter keeps the 4 strongest additional layers and renormalises; the
 *             dropped-layer count is recorded in dropped_layers for validation)
 * Indices: all quadrants share one 17x17 grid topology (16*16 quads = 512 tris = 1536 u16 indices).
 * The converter MUST emit it at index_offset (index_count = 1536) with the exact diagonal choice
 * Skyrim uses; render and collision both read it, nobody re-derives the triangulation.
 */
#define OSK_TERRAIN_QUAD_VERTS 17
#define OSK_TERRAIN_QUAD_LAYERS 5

typedef struct OskTerrainQuad {
    u64 layer_keys[OSK_TERRAIN_QUAD_LAYERS]; /* texture keys; [0] = base (BTXT), 0 = unused */
    u32 vertex_offset;
    u32 weight_offset;
    u8 layer_count;     /* including base */
    u8 dropped_layers;
    u16 reserved;
    u32 reserved2;
} OskTerrainQuad;       /* 56 B */

typedef struct OskTerrainHeader {
    u32 magic;          /* OSK_TERRAIN_MAGIC */
    u16 version;
    u16 vertex_format;  /* OSK_VF_TERRAIN */
    u32 world_form_id;
    s16 grid_x, grid_y;
    f32 z_min, z_max;
    f32 pos_scale[3];   /* world pos = q * scale + bias */
    f32 pos_bias[3];
    u32 index_offset;   /* shared 17x17 topology, u16[index_count] */
    u32 index_count;
    OskTerrainQuad quad[4]; /* 0 = SW, 1 = SE, 2 = NW, 3 = NE (Skyrim quadrant order) */
    u32 reserved[4];
} OskTerrainHeader;
/* Do the vertices, weights and indices lie inside a payload of `size` bytes (a damaged file)? */
static inline int osk_terrain_sound(const OskTerrainHeader *h, u32 size) {
    if ((u64)h->index_offset + (u64)h->index_count * 2u > size || (h->index_offset & 1u)) return 0;
    for (int q = 0; q < 4; q++)
        if ((u64)h->quad[q].vertex_offset + 17u * 17u * 16u > size || (u64)h->quad[q].weight_offset + 17u * 17u * 4u > size ||
            (h->quad[q].vertex_offset & 3u) || h->quad[q].layer_count > OSK_TERRAIN_QUAD_LAYERS) return 0;
    return 1;
}

/* ---------------- Static batches (contract v1.4 addition, Agent O1, 2026-12-08; no layout above changes) ----------
 * Exterior cells only. Produced by `osk-batch` (tools/oskc/batch_build.cpp) as a post-pass over the world pak.
 * A batch = small static refs of one cell sub-square (quadrant by default) merged in world space into one OSKM
 * (one vertex format, one submesh per distinct material), geometry stored relative to the batch centre: draw it
 * with OskCellBatch.world (identity rotation, translation = centre).
 *
 * Location: the LAST u32 of OskCellHeader (word 38, byte 152: OskCellHeader.reserved since v1.4) holds the
 * payload offset of an OskCellBatchTable (16-aligned), 0 = no batches. The table, its OskCellBatch[] and the u16 ref
 * list are appended at the END of the OSKC payload (after every other section), so a tool can strip them by
 * truncating at that offset. Every listed ref has OSK_REFF_BATCHED.
 *
 * OSK_REFF_BATCHED (OskCellRef.flags bit 10): the ref's rendering is merged into one of the cell's batches. The ref
 * keeps its collision / activation / door / light role (only rendering is batched). Runtimes draw the batch and skip
 * the ref, and draw the ref itself when the batch mesh is unavailable (missing / failed). */
#define OSK_REFF_BATCHED (1u << 10)
#define OSK_CELL_BATCH_MAGIC OSK_FOURCC('O', 'S', 'B', 'T')
#define OSK_CELL_BATCH_WORD 38u /* u32 index of the batch table offset inside OskCellHeader */
OSK_STATIC_ASSERT(offsetof(OskCellHeader, reserved) == OSK_CELL_BATCH_WORD * 4u, "batch table word");

static inline u32 osk_cell_batch_table_offset(const OskCellHeader *h) {
    return ((const u32 *)(const void *)h)[OSK_CELL_BATCH_WORD];
}

typedef struct OskCellBatchTable {
    u32 magic;          /* OSK_CELL_BATCH_MAGIC */
    u32 batch_count;    /* OskCellBatch entries following this header */
    u32 ref_offset;     /* payload offset of the u16 ref index list (indices into the OSKC ref table) */
    u32 ref_count;      /* entries in that list (sum of OskCellBatch.ref_count) */
} OskCellBatchTable;    /* 16 B, followed by OskCellBatch[batch_count] */

typedef struct OskCellBatch {
    u64 mesh_key;       /* OSK_ASSET_MESH (synthetic key, payload in the world pak) */
    u64 lod_key;        /* simplified version of mesh_key (same materials/submesh order), 0 = none */
    f32 world[12];      /* row-major 3x4 batch->world (identity rotation | centre) */
    f32 sphere[4];      /* world-space bounding sphere of the batched geometry */
    f32 lod_distance;   /* draw lod_key when the camera is farther than this from the sphere centre (units) */
    u32 ref_first;      /* first entry in the ref index list */
    u16 ref_count;      /* refs merged */
    u16 flags;          /* reserved, 0 */
    u32 tri_count;      /* triangles of mesh_key (statistics) */
} OskCellBatch;         /* 96 B */
OSK_STATIC_ASSERT(sizeof(OskCellBatchTable) == 16, "OskCellBatchTable size");
OSK_STATIC_ASSERT(sizeof(OskCellBatch) == 96, "OskCellBatch size");

#endif
