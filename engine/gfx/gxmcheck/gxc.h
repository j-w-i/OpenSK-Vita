/* gxmcheck: a stand-in for SceGxm on a computer. It draws nothing; it checks every call and every draw as strictly as the
 * Vita's GPU needs it and reports each fault once, with a count at the end. The renderer (engine/gfx/vita) runs on it
 * unchanged: see README.md. This header is for the program around it (osk-sim, the tests); the renderer never sees it. */
#ifndef OSK_GXC_H
#define OSK_GXC_H

#include <osk/types.h>
#include <stddef.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

/* kind, name in the report, what makes a second report of it new (P program, M mesh and submesh, D the detail), text */
#define GXC_KINDS(X)                                                                                                        \
    /* memory */                                                                                                            \
    X(UNMAPPED, "unmapped-memory", "PMD", "the GPU is given memory that is not mapped for it")                              \
    X(MISALIGNED, "misaligned", "PMD", "an address or size is not aligned as the GPU needs it")                             \
    X(FREED, "freed-memory", "PMD", "the GPU is given memory that was released (or never handed out)")                      \
    X(PAST_END, "past-the-end", "PMD", "the GPU reads past the end of a memory block")                                      \
    X(STALE_FRAME, "stale-frame-memory", "PMD", "frame memory of an earlier frame is used")                                 \
    X(OVERWRITTEN, "overwritten-in-flight", "PMD", "the CPU changed data that a frame in flight may still read")            \
    X(FREED_IN_USE, "freed-in-use", "D", "memory was released or unmapped while a frame in flight may still use it")        \
    X(NEVER_RELEASED, "never-released", "D", "an object is still there at the end")                                         \
    X(BUDGET, "over-budget", "D", "more memory is asked for than the Vita has")                                             \
    X(RING_OVERFLOW, "ring-overflow", "D", "a ring buffer is too small for what is in flight")                              \
    /* geometry */                                                                                                          \
    X(INDEX_RANGE, "index-range", "M", "an index lies past the last vertex")                                                \
    X(INDEX_COUNT, "index-count", "MD", "the number of indices or instances is wrong")                                      \
    X(VERTEX_FORMAT, "vertex-format", "PMD", "a vertex attribute the program reads does not fit the stream")                \
    X(STREAM_UNSET, "stream-unset", "PMD", "a vertex stream the program reads was not set")                                 \
    X(BONE_RANGE, "bone-range", "PM", "a vertex names a bone the program has no matrix for")                                \
    X(BAD_VERTEX, "bad-vertex", "M", "a vertex holds NaN or an infinite value")                                             \
    /* textures */                                                                                                          \
    X(TEXTURE_UNSET, "texture-unset", "PMD", "a texture unit the program reads was not set")                                \
    X(TEXTURE_BAD, "texture-bad", "MD", "a texture's size, format or mips are wrong")                                       \
    X(TEXTURE_KIND, "texture-kind", "PMD", "cube map and flat texture are mixed up")                                        \
    X(TARGET_READ, "target-read", "PD", "a picture is read while it is drawn")                                              \
    /* uniforms */                                                                                                          \
    X(BUFFER_UNSET, "uniform-buffer-unset", "PMD", "a uniform buffer the program reads was not set")                        \
    X(BUFFER_SMALL, "uniform-buffer-small", "PMD", "a uniform buffer is smaller than what the program reads")               \
    X(DEFAULT_UNSET, "default-buffer-unset", "PMD", "no default uniform buffer was reserved for the program")               \
    X(UNIFORM_UNWRITTEN, "uniform-unwritten", "PMD", "a uniform the program reads was never written")                       \
    X(BAD_UNIFORM, "bad-uniform", "PMD", "a uniform is NaN or infinite")                                                    \
    X(MATRIX_SCALE, "matrix-scale", "MD", "a world matrix has no or a huge scale")                                          \
    /* scenes */                                                                                                            \
    X(SCENE_ORDER, "scene-order", "D", "a call comes at the wrong time (inside / outside a scene)")                         \
    X(SURFACE, "surface", "D", "a colour or depth surface or render target is wrong")                                       \
    X(SYNC, "sync", "D", "a sync object, notification or the display queue is used wrongly")                                \
    X(VERTEX_WAIT, "vertex-wait", "D", "a vertex program reads a picture without waiting for it")                          \
    X(THREADS, "threads", "D", "two threads use SceGxm at the same time")                                                   \
    /* state */                                                                                                             \
    X(PROGRAM_UNSET, "program-unset", "D", "a draw without a program")                                                      \
    X(PROGRAM_PAIR, "program-pair", "P", "the fragment program reads what the vertex program does not write")               \
    X(PROGRAM_RELEASED, "program-released", "PD", "a released program is used")                                             \
    X(STATE_UNSET, "state-unset", "PD", "a draw relies on a state nobody set in this scene")                                \
    X(BAD_VALUE, "bad-value", "D", "a call gets a value SceGxm refuses")                                                    \
    X(DRAWS_NOTHING, "draws-nothing", "PMD", "a draw that can show nothing")                                                \
    X(RENDERER, "renderer-error", "D", "the renderer itself logged an error")

typedef enum GxcKind {
#define X(id, name, key, text) GXC_##id,
    GXC_KINDS(X)
#undef X
    GXC_KIND_COUNT
} GxcKind;

typedef struct GxcOptions {
    int gpu_lag;       /* frames the GPU is behind: -1 = as late as SceGxm allows (finds the most), 0 = done at once, N */
    u32 cdram_kb;      /* free for the game; 0 = the Vita's (110 MB) */
    u32 main_kb;       /* 0 = the Vita's with extended memory (365 MB) */
    u32 phycont_kb;    /* 0 = the Vita's (26 MB) */
    int quiet;         /* faults are counted, not printed */
    const char *files; /* folder that stands for ux0:data/opensk/ (the renderer's switch files), NULL = it is empty */
    /* where the player is, for the report */
    void (*place)(char *out, size_t cap);
    /* name of the mesh whose payload starts at p (size bytes) */
    void (*mesh_name)(const void *p, u32 size, char *out, size_t cap);
} GxcOptions;

/* Forgets everything, objects and memory included. Call before osk_gfx_init (or the first SceGxm call). */
void gxc_reset(const GxcOptions *opt);

u32 gxc_faults(GxcKind k);       /* times this kind was seen */
u32 gxc_distinct(GxcKind k);     /* different ones */
u32 gxc_faults_total(void);      /* different ones of all kinds */
const char *gxc_kind_name(GxcKind k);
const char *gxc_last_report(void); /* text of the newest report line */

/* The end: checks for objects that are left, then prints the table, the peaks and the rings. */
void gxc_check_leaks(void);
void gxc_summary(FILE *f);
/* One line per different fault, tab separated: kind, count, mesh, submesh, material, program, place, text, and what makes
 * it one fault (P, M, D as above; merge_faults.py). */
int gxc_write_faults(const char *path);

typedef struct GxcMemStat { u32 size, used, peak, allocs, refused; } GxcMemStat;
enum { GXC_MEM_CDRAM, GXC_MEM_MAIN, GXC_MEM_PHYCONT, GXC_MEM_COUNT };
typedef struct GxcStats {
    u64 frames, scenes, draws, indices, instances;
    u64 draws_offscreen;                     /* wholly outside the view: work for nothing, no fault */
    GxcMemStat mem[GXC_MEM_COUNT];           /* memory blocks */
    struct { u32 size, peak_scene, peak_flight, stalls; } ring[3]; /* vertex, fragment, VDM (estimated) */
    struct { u32 size, peak, refused; } frame_ring;                /* the renderer's own, per frame */
    u32 in_flight_peak;                      /* scenes */
    u32 programs, textures;
    u32 left_with_pool;                      /* pieces that were not given back one by one but went with their memory block */
} GxcStats;
const GxcStats *gxc_stats(void);

/* ---- what the build's hooks tell the checker (gxc_hooks.c) and what the tests tell it themselves -------------------- */
void gxc_note_alloc(void *p, u32 size);        /* a piece of a mapped block was handed out ... */
void gxc_note_free(void *p);                   /* ... and given back */
void gxc_note_frame_alloc(void *p, u32 size, u32 frame); /* memory good for one frame */
void gxc_note_frame_ring(u32 seg_size, int refused);
void gxc_note_frame(u32 frame);                /* the frame being built (a new one when it differs) */
void gxc_note_renderer_error(const char *text);

#ifdef __cplusplus
}
#endif
#endif
