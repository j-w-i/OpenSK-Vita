/* Shared by the parts of gxmcheck. */
#ifndef OSK_GXC_INTERNAL_H
#define OSK_GXC_INTERNAL_H

#include <psp2/display.h>
#include <psp2/gxm.h>
#include <psp2/kernel/sysmem.h>
#include <string.h>

#include "gxc.h"

/* Written over memory that is handed out for one frame or one draw: a NaN nobody computes. */
#define GXC_POISON 0x7FBADBADu

/* ---- reports --------------------------------------------------------------------------------------------------------- */
int gxc_fault_new(GxcKind k, u64 detail);  /* counts it; 1 the first time */
void gxc_fault_text(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
#define GXC_FAULT(kind, detail, ...)                                                                                       \
    do {                                                                                                                   \
        if (gxc_fault_new(GXC_##kind, (u64)(detail))) gxc_fault_text(__VA_ARGS__);                                         \
    } while (0)

/* ---- memory ---------------------------------------------------------------------------------------------------------- */
enum { GXC_PAYLOAD_UNKNOWN = 0, GXC_PAYLOAD_MESH, GXC_PAYLOAD_TERRAIN, GXC_PAYLOAD_TEXTURE, GXC_PAYLOAD_OTHER };

typedef struct GxcAlloc { /* a memory block, or a piece of one */
    u8 *ptr;
    u32 size;
    u32 gen;        /* changes when the record is used again */
    u32 last_scene; /* newest scene that uses it */
    u32 born;       /* frame */
    u64 id;         /* of a mesh / texture payload: the same after the asset is loaded again */
    u8 live, block, payload, frame_ring;
} GxcAlloc;

typedef struct GxcBlock { /* sceKernelAllocMemBlock */
    SceUID uid;
    u8 *base;
    u32 size, map_size, gpu; /* gpu: the address the GPU sees */
    u32 type;
    u8 live, mapped, usse, pieces, pool;
    char name[31];
    u32 used, peak, count;
    GxcAlloc *whole;         /* the block itself while nobody hands out pieces of it */
    u64 *bits[3];            /* where pieces start: one bit per 16 B, and which words of the level below are not 0 */
    u16 *start;              /* record of the piece that starts there */
} GxcBlock;

GxcBlock *gxc_block_of(const void *p);
GxcBlock *gxc_block_at(u32 i);
u32 gxc_gpu_address(const void *p);             /* 0 = in no block */
void *gxc_cpu_address(u32 gpu);
GxcAlloc *gxc_find_alloc(const void *p);        /* NULL = not mapped or not handed out; reports nothing */
/* The memory p lies in, and how many bytes from p on belong to it. Reports what is wrong with it. */
GxcAlloc *gxc_resolve(const void *p, u32 need, const char *what, u32 *room);
const char *gxc_alloc_text(const GxcAlloc *a, char *buf, size_t cap);
u64 gxc_hash(const void *p, u32 size);
void gxc_memory_reset(void);
void gxc_memory_leaks(void);
u32 gxc_free_kb(int pool);
void gxc_reserve_cdram(u32 bytes);
u32 gxc_frame_now(void);
u32 gxc_frame_epoch(void);
void gxc_payload_parse(GxcAlloc *a);
u32 gxc_free_serial(void); /* changes when memory is given back */

/* ---- scenes in flight ------------------------------------------------------------------------------------------------ */
u32 gxc_scene_now(void);      /* the scene being built, or the one that will be next */
u32 gxc_scene_done(void);     /* the newest scene the GPU has finished */
void gxc_complete_scenes(u32 upto);

/* ---- programs -------------------------------------------------------------------------------------------------------- */
#define GXC_DEFAULT_BUFFER 14
#define GXC_MAX_PARAMS 24
enum { GXC_ROLE_NONE = 0, GXC_ROLE_MODEL, GXC_ROLE_BONES, GXC_ROLE_BLOCK };

struct SceGxmProgramParameter {
    const char *name;
    u8 category, type, comps, buffer, cube, role;
    u16 array;
    u16 resource;
    u64 rows;
};

struct SceGxmProgram {
    char magic[4];
    u32 bytes;
    const char *name;
    u8 fragment, discard;
    u8 nparams;
    u32 default_words;
    u16 buffers;          /* BUFFER[n] read, bit n */
    u16 samplers;         /* units read, bit n */
    u16 cubes;
    u32 varyings;         /* semantics written / read, one bit each */
    u16 buffer_rows[2];   /* size of BUFFER[0], BUFFER[1] in float4 */
    u64 rows[2];          /* ... and which of them are read */
    struct SceGxmProgramParameter param[GXC_MAX_PARAMS];
};

void gxc_programs_load(void);
u32 gxc_program_count(void);
const char *gxc_varying_name(u32 bit);
int gxc_programs_parse(const char *const *lines); /* number of programs, -1 = not a table */

struct SceGxmRegisteredProgram {
    const SceGxmProgram *gxp;
    u32 refs;
    int live;
};

typedef struct GxcAttr { u8 stream, format, comps, elem; u16 offset; } GxcAttr;

struct SceGxmVertexProgram {
    const SceGxmProgram *gxp;
    SceGxmShaderPatcherId id;
    u32 refs, last_scene;
    u32 layout;                 /* hash of attributes and streams: geometry checked for it is good for all with the same */
    u8 nattr, nstream, inst_rows;
    u8 stream_index, stream_inst; /* streams read per vertex / per instance, bit n */
    u8 float_stream;            /* streams with float attributes */
    s8 pos, bones, weights;     /* attributes, -1 = none */
    GxcAttr attr[SCE_GXM_MAX_VERTEX_ATTRIBUTES];
    u16 stride[4], end[4];      /* end: bytes of an element the program reads */
    SceGxmVertexAttribute raw[SCE_GXM_MAX_VERTEX_ATTRIBUTES];
    SceGxmVertexStream raw_stream[4];
    struct SceGxmVertexProgram *next;
};

struct SceGxmFragmentProgram {
    const SceGxmProgram *gxp, *vertex;
    SceGxmShaderPatcherId id;
    u32 refs, last_scene;
    SceGxmOutputRegisterFormat format;
    SceGxmMultisampleMode msaa;
    SceGxmBlendInfo blend;
    u8 has_blend, writes_colour;
    struct SceGxmFragmentProgram *next;
};

/* ---- the context ------------------------------------------------------------------------------------------------------ */
typedef struct GxcTexture { /* a checked descriptor */
    u32 key[4];
    GxcAlloc *mem;
    u32 gen;
    u32 bytes;
    u8 *data;
    u8 set, checked, ok, cube, watch; /* watch: small, written by the CPU: its bytes are compared when the frame is done */
} GxcTexture;

enum {
    GXC_ST_DEPTH_FUNC = 1, GXC_ST_DEPTH_WRITE = 2, GXC_ST_CULL = 4, GXC_ST_VIEWPORT = 8, GXC_ST_BACK_FUNC = 16, GXC_ST_BACK_WRITE = 32,
    GXC_ST_BACK_STENCIL = 64
};

struct SceGxmContext {
    int live;
    SceGxmContextParams params;
    /* the open scene */
    int in_scene;
    u32 flags;
    const SceGxmRenderTarget *target;
    SceGxmSyncObject *vsync, *fsync;
    u32 colour_gpu, colour_bytes, colour_w, colour_h, depth_gpu, depth_bytes;
    int has_depth;
    /* bound */
    const SceGxmVertexProgram *vp;
    const SceGxmFragmentProgram *fp;
    const void *stream[4];
    GxcTexture tex[2][SCE_GXM_MAX_TEXTURE_UNITS]; /* vertex, fragment */
    u32 tex_serial[2];
    const void *ub[2][SCE_GXM_MAX_UNIFORM_BUFFERS];
    void *def[2];
    u8 def_checked[2];
    /* state */
    u32 set;                  /* GXC_ST_* set in this scene */
    u8 depth_func, back_depth_func, depth_write, back_depth_write, two_sided, front_frag, back_frag, cull;
    u8 clip_mode;
    u32 clip[4];
    float vp_off[3], vp_scale[3];
    struct { u8 func, sfail, zfail, pass, read, write, ref; } stencil, back_stencil;
    /* what the last draw was found good for */
    const SceGxmFragmentProgram *tex_fp;
    const SceGxmVertexProgram *tex_vp;
    u32 tex_seen[2], tex_scene, tex_epoch;
};

/* what a report says about the draw being checked */
typedef struct GxcDraw {
    const SceGxmProgram *vgxp, *fgxp;
    const GxcAlloc *mesh;    /* the payload its vertices come from */
    u64 mesh_id;
    int submesh, material;
} GxcDraw;
extern GxcDraw gxc_draw;
void gxc_draw_none(void); /* what follows is about no draw */
extern GxcOptions gxc_opt;
extern GxcStats gxc_st;

/* gxc_check.c */
void gxc_check_draw(SceGxmContext *c, SceGxmPrimitiveType prim, SceGxmIndexFormat fmt, const void *indices, u32 count, u32 wrap);
void gxc_check_reset(void);
void gxc_check_scene_begin(void);
/* gxc_gxm.c */
void gxc_gxm_reset(void);
void gxc_gxm_leaks(void);
void gxc_note_content(const void *p, u32 size, const char *what); /* must stay as it is until this scene is done */
int gxc_rendered_unfinished(u32 gpu, u32 bytes, u32 *scene, int *signals); /* a scene in flight draws into this memory */
/* gxc_kernel.c */
void gxc_kernel_reset(void);
/* gxc_check.c */
u32 gxc_format_bits(SceGxmTextureFormat f, u32 *block); /* bits per pixel (block 1) or per 4x4 block (block 4), 0 = unknown */

static inline int gxc_scene_reached(u32 have, u32 want) { return (s32)(have - want) >= 0; }

#endif
