/* SceGxm bring-up: memory pools, context, display queue, frame fences, deferred frees.
 *
 * Memory placement (see engine/gfx/README.md):
 *   CDRAM (sceKernelAllocMemBlock USER_CDRAM_RW, mapped RW): display buffers, static mesh and texture
 *     payloads (GPU-read-heavy, written once by the IO thread). Falls back to the main pool when full.
 *   Uncached main memory (USER_RW_UNCACHE, mapped): VDM/vertex/fragment rings (default uniform
 *     buffers live there), shader patcher buffer, USSE code, the per-frame ring for CPU-written dynamic
 *     data, the depth buffer (only touched on partial renders: no force load/store), overflow payloads.
 * Nothing the CPU reads back in the frame loop lives in GPU memory: mesh/submesh tables are copied
 * into cached CPU records at create time.
 */
#include "gfx/gfx_bench.h"

#include <arm_neon.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include <psp2/kernel/clib.h>
#include <psp2/kernel/processmgr.h>

#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>

#include "gfx_internal.h"
#include "gfx/gfx_gamma.h"
#include "gfx/gfx_meshlod.h"
#include "core/log.h" /* g_osk_stats_period */

GfxState g_gfx;

static GfxRangeNode s_nodes[GFX_POOL_COUNT - 1][GFX_POOL_NODES];
#define GFX_CDRAM2_NODES 4096
static GfxRangeNode s_nodes_cdram2[GFX_CDRAM2_NODES];
static GfxDeferEntry s_defer_storage[GFX_DEFER_CAP];

/* ------------------------------------------------------------------------------------------------ */
/* log / time                                                                                        */

void gfx_log(const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf - 2, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if (n > (int)sizeof buf - 2) n = (int)sizeof buf - 2;
    if (n == 0 || buf[n - 1] != '\n') { buf[n++] = '\n'; buf[n] = 0; }
    if (g_gfx.cfg.log_fn) g_gfx.cfg.log_fn(buf);
    else sceClibPrintf("%s", buf);
}

u64 gfx_time_us(void) { return sceKernelGetProcessTimeWide(); }

/* ------------------------------------------------------------------------------------------------ */
/* GPU memory pools                                                                                  */

static int pool_create(GfxPool *p, const char *name, SceKernelMemBlockType type, u32 size, u32 gran,
                       GfxRangeNode *nodes, u32 node_cap) {
    size = OSK_ALIGN_UP(size, gran);
    p->name = name;
    p->uid = sceKernelAllocMemBlock(name, type, size, NULL);
    if (p->uid < 0) {
        GFX_LOGE("sceKernelAllocMemBlock(%s, %u KB) failed: 0x%08X", name, size >> 10, p->uid);
        return -1;
    }
    void *base = NULL;
    sceKernelGetMemBlockBase(p->uid, &base);
    int err = sceGxmMapMemory(base, size, SCE_GXM_MEMORY_ATTRIB_READ | SCE_GXM_MEMORY_ATTRIB_WRITE);
    if (err < 0) {
        GFX_LOGE("sceGxmMapMemory(%s) failed: 0x%08X", name, err);
        sceKernelFreeMemBlock(p->uid);
        p->uid = -1;
        return -1;
    }
    p->base = (u8 *)base;
    p->size = size;
    p->nodes = nodes;
    gfx_range_init(&p->range, size, nodes, node_cap);
    GFX_LOGI("pool %s: %u KB @ %p", name, size >> 10, base);
    return 0;
}

static void pool_destroy(GfxPool *p) {
    if (p->uid < 0 || !p->base) return;
    sceGxmUnmapMemory(p->base);
    sceKernelFreeMemBlock(p->uid);
    p->uid = -1;
    p->base = NULL;
}

int gfx_mem_alloc(u32 size, u32 align, int prefer, GfxMem *out) {
    static const int k_order[2][3] = {{GFX_POOL_CDRAM, GFX_POOL_CDRAM2, GFX_POOL_MAIN}, {GFX_POOL_MAIN, -1, -1}};
    if (align < 16) align = 16;
    const int *order = k_order[prefer == GFX_POOL_MAIN];
    for (int attempt = 0; attempt < 3; attempt++) {
        int pi = order[attempt];
        if (pi < 0) break;
        GfxPool *p = &g_gfx.pool[pi];
        if (!p->base) continue;
        u32 off;
        u32 node = gfx_range_alloc(&p->range, size, align, &off);
        if (node != GFX_NONE) {
            out->ptr = p->base + off;
            out->node = node;
            out->pool = (u8)pi;
            return 0;
        }
    }
    out->ptr = NULL;
    out->node = GFX_NONE;
    return -1;
}

void gfx_mem_free_now(const GfxMem *m) {
    if (!m->ptr || m->node == GFX_NONE) return;
    gfx_range_free(&g_gfx.pool[m->pool].range, m->node);
}

void gfx_mem_trim(const GfxMem *m, u32 size) {
    if (!m->ptr || m->node == GFX_NONE) return;
    gfx_range_trim(&g_gfx.pool[m->pool].range, m->node, size);
}

static void retire_frees(void);
static void wait_frame(u32 frame);

/* The last frame whose GPU work may still use memory released now: the frame being built while one is open (its shadow /
 * local-map pre-scenes included), else the last one submitted (end_frame already advanced g_gfx.frame to the next,
 * unsubmitted frame, which cannot reference a block released before it begins). Frame f's fence covers every scene
 * submitted before it (scenes retire in order). */
u32 gfx_release_frame(void) {
    if (g_gfx.frame_open || g_gfx.in_scene) return g_gfx.frame;
    return g_gfx.frame > 0u ? g_gfx.frame - 1u : 0u;
}

void gfx_mem_free_deferred(const GfxMem *m) {
    if (!m->ptr || m->node == GFX_NONE) return;
    while (gfx_defer_push(&g_gfx.defer, gfx_release_frame(), m->pool, m->node) < 0) {
        GFX_LOGI("deferred free queue full: waiting for GPU frame %u", g_gfx.frame - 1);
        wait_frame(g_gfx.frame - 1);
        retire_frees();
        if (g_gfx.defer.count == g_gfx.defer.cap) { /* still full: everything pending is this frame */
            GFX_LOGE("deferred free queue overflow; leaking block");
            return;
        }
    }
}

void *gfx_frame_alloc(u32 size, u32 align) {
    if (align < 4) align = 4;
    u32 off = OSK_ALIGN_UP(g_gfx.ring_used, align);
    if (off + size > g_gfx.ring_seg_size) {
        if (!(g_gfx.ring_fail++ % 1000u))
            GFX_LOGE("frame ring full (%u KB): %u allocations refused", g_gfx.ring_seg_size >> 10, g_gfx.ring_fail);
        return NULL;
    }
    g_gfx.ring_used = off + size;
    if (g_gfx.ring_used > g_gfx.ring_peak) g_gfx.ring_peak = g_gfx.ring_used;
    return g_gfx.ring_seg + off;
}

/* ------------------------------------------------------------------------------------------------ */
/* Frame fences: frame f writes value f into notification slot f % GFX_NOTIFY_SLOTS when its display  */
/* scene's fragment work is done. Scenes complete in order, so slots advance monotonically.          */

static void poll_completed(void) {
    for (;;) {
        u32 next = g_gfx.completed + 1;
        if (next >= g_gfx.frame) break; /* never beyond what was submitted */
        if (g_gfx.notify[next % GFX_NOTIFY_SLOTS] != next) break;
        g_gfx.completed = next;
    }
}

static void wait_frame(u32 frame) {
    if (!frame || (s32)(g_gfx.completed - frame) >= 0) return;
    if ((s32)(frame - g_gfx.frame) >= 0) return; /* not submitted yet */
    SceGxmNotification n;
    n.address = &g_gfx.notify[frame % GFX_NOTIFY_SLOTS];
    n.value = frame;
    sceGxmNotificationWait(&n);
    poll_completed();
    if ((s32)(g_gfx.completed - frame) < 0) g_gfx.completed = frame;
}

static void retire_frees(void) {
    GfxDeferEntry e;
    while (gfx_defer_pop(&g_gfx.defer, g_gfx.completed, &e))
        gfx_range_free(&g_gfx.pool[e.pool].range, e.node);
}

u32 osk_gfx_frame_index(void) { return g_gfx.frame; }
u32 osk_gfx_completed_frame(void) { poll_completed(); return g_gfx.completed; }
void osk_gfx_wait_frame(u32 frame) { wait_frame(frame); retire_frees(); }

/* ------------------------------------------------------------------------------------------------ */
/* Display queue                                                                                     */

typedef struct DisplayData {
    void *address;
    u32 vblanks;
    u32 width, height, pitch; /* T-M3: render size of this frame (the display scaler upscales to the panel) */
    u32 frame;
} DisplayData;

static volatile u32 s_flips_missed; /* display thread writes, stats read */
static atomic_int s_flip_late_us = -1; /* worst arrival after a vblank since gfx_flip_late_take; -1 = no frame shown */

/* osk_gov_feedback's measure (gfx_governor.h). */
int gfx_flip_late_take(void) { return atomic_exchange_explicit(&s_flip_late_us, -1, memory_order_relaxed); }

static void display_show(const DisplayData *d) {
    SceDisplayFrameBuf fb;
    memset(&fb, 0, sizeof fb);
    fb.size = sizeof fb;
    fb.base = d->address;
    fb.pitch = d->pitch;
    fb.pixelformat = SCE_DISPLAY_PIXELFORMAT_A8B8G8R8;
    fb.width = d->width;
    fb.height = d->height;
    sceDisplaySetFrameBuf(&fb, SCE_DISPLAY_SETBUF_NEXTFRAME);
}

static void display_callback(const void *data) {
    const DisplayData *d = (const DisplayData *)data;
    static u64 last_flip_us;
    if (d->vblanks && last_flip_us) { /* called when the frame is rendered and the previous flip is done */
        const u64 el = gfx_time_us() - last_flip_us;
        const int late = el < 100000u ? (int)el : 100000;
        if (late > atomic_load_explicit(&s_flip_late_us, memory_order_relaxed))
            atomic_store_explicit(&s_flip_late_us, late, memory_order_relaxed);
    }
    display_show(d);
    if (d->vblanks) {
        static int last_vc;
        sceDisplayWaitSetFrameBufMulti(d->vblanks);
        const int vc = sceDisplayGetVcount();
        const int late = vc - last_vc - (int)d->vblanks;
        if (last_vc && late > 0 && late < 60) s_flips_missed += (u32)late; /* longer gaps: loading, suspend */
        last_vc = vc;
        last_flip_us = gfx_time_us();
    } else {
        last_flip_us = 0;
    }
}

/* ------------------------------------------------------------------------------------------------ */
/* Shader patcher host callbacks (init/program creation only, never per frame).                      */

static void *patcher_alloc(void *user, unsigned int size) { (void)user; return malloc(size); }
static void patcher_free(void *user, void *mem) { (void)user; free(mem); }

static SceUID s_usse_uid[3] = {-1, -1, -1};

static void *usse_alloc(int idx, u32 size, int fragment, unsigned int *offset) {
    size = OSK_ALIGN_UP(size, 4096);
    s_usse_uid[idx] = sceKernelAllocMemBlock(fragment ? "osk_fusse" : "osk_vusse", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,
                                             size, NULL);
    if (s_usse_uid[idx] < 0) return NULL;
    void *mem = NULL;
    sceKernelGetMemBlockBase(s_usse_uid[idx], &mem);
    int err = fragment ? sceGxmMapFragmentUsseMemory(mem, size, offset) : sceGxmMapVertexUsseMemory(mem, size, offset);
    if (err < 0) {
        GFX_LOGE("USSE map failed: 0x%08X", err);
        sceKernelFreeMemBlock(s_usse_uid[idx]); /* not mapped: usse_free must not unmap it */
        s_usse_uid[idx] = -1;
        return NULL;
    }
    return mem;
}

static void usse_free(int idx, int fragment) {
    if (s_usse_uid[idx] < 0) return;
    void *mem = NULL;
    sceKernelGetMemBlockBase(s_usse_uid[idx], &mem);
    if (fragment) sceGxmUnmapFragmentUsseMemory(mem);
    else sceGxmUnmapVertexUsseMemory(mem);
    sceKernelFreeMemBlock(s_usse_uid[idx]);
    s_usse_uid[idx] = -1;
}

/* ------------------------------------------------------------------------------------------------ */
/* Init / shutdown                                                                                   */

/* Diagnostics file in ux0:data/opensk/ holding a decimal number (E4/E5 knobs). Returns `def` when absent/empty. */
static u32 diag_file_u32(const char *name, u32 def, int *present) {
    char path[96], buf[16] = {0};
    snprintf(path, sizeof path, "ux0:data/opensk/%s", name);
    SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
    if (present) *present = fd >= 0;
    if (fd < 0) return def;
    sceIoRead(fd, buf, sizeof buf - 1);
    sceIoClose(fd);
    u32 v = (u32)strtoul(buf, NULL, 10);
    return v ? v : def;
}

/* T-VMEM: free CDRAM the OS reports (KB), 0 when the query fails */
static u32 os_free_cdram_kb(void) {
    SceKernelFreeMemorySizeInfo info;
    memset(&info, 0, sizeof info);
    info.size = sizeof info;
    if (sceKernelGetFreeMemorySize(&info) < 0) return 0;
    return (u32)info.size_cdram >> 10;
}

/* T-VMEM: secondary CDRAM pool from the CDRAM still free after init (created last, so GXM's own allocations come
 * first). Leaves `gfx_cdram2_margin_mb` (default 4) free for the system; at most 32 MB; halves the request down to 2 MB
 * when the free space is fragmented. Off with ux0:data/opensk/gfx_cdram2_off (A/B). */
static u32 cdram2_size(u32 more) { /* `more` = what comes back on top of what is free now */
    SceIoStat st;
    if (sceIoGetstat("ux0:data/opensk/gfx_cdram2_off", &st) >= 0) return 0;
    const u32 margin = diag_file_u32("gfx_cdram2_margin_mb", 4, NULL) << 20, free_b = (os_free_cdram_kb() << 10) + more;
    const u32 want = free_b > margin ? free_b - margin : 0;
    return (want > (32u << 20) ? 32u << 20 : want) & ~((256u << 10) - 1u);
}

static void cdram2_create(void) {
    const u32 gran = 256u << 10;
    u32 want = cdram2_size(0);
    while (want >= (2u << 20)) {
        if (pool_create(&g_gfx.pool[GFX_POOL_CDRAM2], "osk_cdram2", SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, want, gran,
                        s_nodes_cdram2, GFX_CDRAM2_NODES) == 0)
            return;
        want = (want / 2) & ~(gran - 1);
    }
    GFX_LOGI("CDRAM2 pool: none (OS free CDRAM %u KB, or gfx_cdram2_off)", os_free_cdram_kb());
}

/* T-ALPHA switch file: a decimal number, "0" included (diag_file_u32 maps 0 to the default). `def` when absent / not a
 * number. */
static u32 diag_file_num(const char *name, u32 def, int *present) {
    char path[96], buf[16] = {0};
    snprintf(path, sizeof path, "ux0:data/opensk/%s", name);
    SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
    if (present) *present = fd >= 0;
    if (fd < 0) return def;
    sceIoRead(fd, buf, sizeof buf - 1);
    sceIoClose(fd);
    return (buf[0] >= '0' && buf[0] <= '9') ? (u32)strtoul(buf, NULL, 10) : def;
}

/* T-NEON2: default-OFF float toggle read from ux0:data/opensk/<file> and env var OSK_<NAME>
 * (same contract as engine/app/app.c's actor_detail_px.txt / OSK_ACTOR_DETAIL_PX). */
static f32 diag_toggle_f32(const char *file, const char *env, f32 def_on, int *from_any) {
    char path[96], buf[64] = {0};
    int seen = 0;
    f32 v = 0.0f;
    snprintf(path, sizeof path, "ux0:data/opensk/%s", file);
    SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
    if (fd >= 0) {
        seen = 1;
        int n = sceIoRead(fd, buf, sizeof buf - 1);
        sceIoClose(fd);
        if (n > 0) {
            f32 x = (f32)strtod(buf, NULL);
            v = x > 0.0f ? (x == 1.0f ? def_on : x) : 0.0f;
        }
    }
    const char *ev = env ? getenv(env) : NULL;
    if (ev && *ev) {
        seen = 1;
        f32 x = (f32)strtod(ev, NULL);
        v = x > 0.0f ? (x == 1.0f ? def_on : x) : 0.0f;
    }
    if (from_any) *from_any = seen;
    return v;
}

/* T-NEON: runtime toggle read from ux0:data/opensk/<file> and env var OSK_<NAME> (same contract as
 * engine/app/app.c's actor_detail_px.txt / OSK_ACTOR_DETAIL_PX); `def` applies when neither is set, and "0"
 * in the file or env turns a default-ON toggle off. */
static u8 diag_value(const char *file, const char *env, u8 def, int *from_file, int *from_env) {
    char path[96], buf[32] = {0};
    int fp = 0, fe = 0;
    u32 v = def;
    snprintf(path, sizeof path, "ux0:data/opensk/%s", file);
    SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
    if (fd >= 0) {
        fp = 1;
        int n = sceIoRead(fd, buf, sizeof buf - 1);
        sceIoClose(fd);
        if (n > 0) {
            const char *s = buf;
            while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
            if (*s >= '0' && *s <= '9') v = (u32)strtoul(s, NULL, 10);
        }
    }
    const char *ev = env ? getenv(env) : NULL;
    if (ev && *ev) {
        fe = 1;
        v = (u32)strtoul(ev, NULL, 10);
    }
    if (from_file) *from_file = fp;
    if (from_env) *from_env = fe;
    return (u8)(v < 255u ? v : 255u);
}
static u8 diag_toggle(const char *file, const char *env, u8 def, int *from_file, int *from_env) {
    return diag_value(file, env, def, from_file, from_env) != 0;
}

#define CHECK(call, what) do { int _e = (call); if (_e < 0) { GFX_LOGE("%s: 0x%08X", what, _e); return OSK_ERR_GPU; } } while (0)

/* T-M3 render sizes (sceDisplay framebuffer sizes; stride rounded up to 64 px) */
static const u16 k_res[GFX_RES_COUNT][2] = {{960, 544}, {720, 408}, {640, 368}, {480, 272}};
static u32 res_index(u32 w, u32 h) {
    for (u32 i = 0; i < GFX_RES_COUNT; i++)
        if (k_res[i][0] == w && k_res[i][1] == h) return i;
    return 0;
}

/* Render target + depth surface for render size `r`; 0 on success. Load-time / on first use only. */
static int res_prepare(u32 r) {
    if (g_gfx.rt_res[r]) return 0;
    SceGxmRenderTargetParams rp;
    memset(&rp, 0, sizeof rp);
    rp.width = k_res[r][0];
    rp.height = k_res[r][1];
    rp.scenesPerFrame = 2; /* the world's, and the HUD's after a blur (gfx_post.c) */
    rp.multisampleMode = SCE_GXM_MULTISAMPLE_NONE;
    rp.driverMemBlock = -1;
    int e = sceGxmCreateRenderTarget(&rp, &g_gfx.rt_res[r]);
    if (e < 0) {
        GFX_LOGE("render target %ux%u: 0x%08X", (unsigned)k_res[r][0], (unsigned)k_res[r][1], e);
        g_gfx.rt_res[r] = NULL;
        return -1;
    }
    return 0;
}

/* Switches the frame being begun to render size `r` (render target, depth surface, back buffer colour surface). */
static void res_apply(u32 r) {
    if (r >= GFX_RES_COUNT || (r && res_prepare(r) < 0)) r = 0;
    const u32 w = k_res[r][0], h = k_res[r][1], stride = OSK_ALIGN_UP(w, 64);
    if (r != g_gfx.res || !g_gfx.rt) {
        g_gfx.res = r;
        g_gfx.rt = g_gfx.rt_res[r];
        g_gfx.rw = w;
        g_gfx.rh = h;
        g_gfx.rstride = stride;
        /* depth lives on-chip (no force load/store): only the surface description changes, the memory is full size */
        u32 dw = OSK_ALIGN_UP(w, SCE_GXM_TILE_SIZEX);
        sceGxmDepthStencilSurfaceInit(&g_gfx.depth, SCE_GXM_DEPTH_STENCIL_FORMAT_S8D24, SCE_GXM_DEPTH_STENCIL_SURFACE_TILED,
                                      dw, g_gfx.depth_mem.ptr, NULL);
        sceGxmDepthStencilSurfaceSetBackgroundDepth(&g_gfx.depth, 1.0f);
        sceGxmDepthStencilSurfaceSetBackgroundStencil(&g_gfx.depth, 0);
        if (g_gfx.dbg & OSK_GFX_DBG_DEPTH_FORCE_STORE) /* E5 matrix row active across a size change */
            sceGxmDepthStencilSurfaceSetForceStoreMode(&g_gfx.depth, SCE_GXM_DEPTH_STENCIL_FORCE_STORE_ENABLED);
        GFX_LOGI("render size %ux%u (stride %u)", (unsigned)w, (unsigned)h, (unsigned)stride);
    }
    const u32 b = g_gfx.back;
    if (g_gfx.disp_w[b] != w || g_gfx.disp_h[b] != h) {
        sceGxmColorSurfaceInit(&g_gfx.disp_surf[b], SCE_GXM_COLOR_FORMAT_A8B8G8R8, SCE_GXM_COLOR_SURFACE_LINEAR,
                               SCE_GXM_COLOR_SURFACE_SCALE_NONE, SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, w, h, stride,
                               g_gfx.disp_mem[b].ptr);
        g_gfx.disp_w[b] = w;
        g_gfx.disp_h[b] = h;
        g_gfx.disp_stride[b] = stride;
    }
}

void osk_gfx_set_render_size(u32 w, u32 h) { g_gfx.res_next = res_index(w, h); }
void osk_gfx_render_size_default(void) { g_gfx.res_next = g_gfx.res_def; }
void osk_gfx_render_size(u32 *w, u32 *h) {
    if (w) *w = g_gfx.rw ? g_gfx.rw : GFX_W;
    if (h) *h = g_gfx.rh ? g_gfx.rh : GFX_H;
}
void osk_gfx_set_point_light_cap(u32 n) { g_gfx.pl_cap = n > 4 ? 4 : n; }
void osk_gfx_quality_defaults(void) {
    g_gfx.res_next = g_gfx.res_def;
    g_gfx.pl_cap = 4;
    g_gfx.mesh_lod_px = g_gfx.mesh_lod_def;
    g_gfx.lodblk_lod_px = g_gfx.lodblk_lod_def;
    g_gfx.spec_dist = g_gfx.spec_dist_def;
    osk_gfx_set_vblank_interval(g_gfx.vblank_def);
}
void osk_gfx_set_pacing(u32 pacing) {
    if (g_gfx.cfg.pacing == pacing) return;
    g_gfx.cfg.pacing = pacing;
    GFX_LOGI("pacing %s", pacing == OSK_GFX_PACING_40 ? "40 fps (alternating 2/1 vblank waits)" : "vblank interval");
}

/* How far off a mesh and a distant block may be, by the configuration; the files of an A/B run win. */
static void lod_defaults(void) {
    SceIoStat st;
    const u32 def10 = g_gfx.cfg.mesh_lod_px > 0.0f ? (u32)(g_gfx.cfg.mesh_lod_px * 10.0f + 0.5f) : 20u;
    g_gfx.mesh_lod_px = (f32)diag_file_u32("gfx_mesh_lod_px", def10, NULL) * 0.1f;
    if (sceIoGetstat("ux0:data/opensk/gfx_mesh_lod_off", &st) >= 0) g_gfx.mesh_lod_px = 0.0f;
    g_gfx.mesh_lod_def = g_gfx.mesh_lod_px;
    g_gfx.lodblk_lod_px = diag_toggle_f32("lodblk_opt.txt", "OSK_LODBLK_OPT", 12.0f, NULL);
    if (!(g_gfx.lodblk_lod_px > 0.0f) && sceIoGetstat("ux0:data/opensk/lodblk_opt.txt", &st) < 0)
        g_gfx.lodblk_lod_px = g_gfx.cfg.lodblk_px > 0.0f ? g_gfx.cfg.lodblk_px : OSK_LODBLK_PX;
    g_gfx.lodblk_lod_def = g_gfx.lodblk_lod_px;
}

void osk_gfx_set_detail(const OskGfxConfig *cfg) {
    osk_gfx_rt_sync();
    osk_gfx_set_pacing(cfg->pacing);
    osk_gfx_set_vblank_interval(cfg->vblank_interval);
    g_gfx.vblank_def = cfg->vblank_interval;
    g_gfx.cfg.mesh_lod_px = cfg->mesh_lod_px, g_gfx.cfg.lodblk_px = cfg->lodblk_px, g_gfx.cfg.nm_lod_px = cfg->nm_lod_px;
    g_gfx.cfg.gov_budget_ms = cfg->gov_budget_ms, g_gfx.cfg.gov_base_ms = cfg->gov_base_ms, g_gfx.cfg.gov_auto_ms = cfg->gov_auto_ms;
    g_gfx.cfg.gov_max_px = cfg->gov_max_px, g_gfx.cfg.gov_lod_max = cfg->gov_lod_max;
    lod_defaults();
    g_gfx.nm_lod_px_def = cfg->nm_lod_px > 0.0f ? cfg->nm_lod_px : 0.0f;
    osk_gfx_set_nm_lod(g_gfx.nm_lod_px_def);
    gfx_governor_again();
    GFX_LOGI("detail: %u vblanks a frame, mesh LOD %.1f px, distant blocks %.1f px, normal maps from %.0f px", (unsigned)cfg->vblank_interval,
             (double)g_gfx.mesh_lod_px, (double)g_gfx.lodblk_lod_px, (double)g_gfx.nm_lod_px_def);
}

OskResult osk_gfx_init(const OskGfxConfig *cfg) {
    if (g_gfx.initialised) return OSK_OK;
    memset(&g_gfx, 0, sizeof g_gfx);
    for (int i = 0; i < GFX_POOL_COUNT; i++) g_gfx.pool[i].uid = -1;
    g_gfx.cskin_uid = -1;
    if (cfg) g_gfx.cfg = *cfg;
    /* CDRAM pool (E5): default 80 MB with fallbacks (the first engine hardware run filled 64 + 32 MB of pools and spilt
     * assets into slower main memory); an explicit cfg size is tried alone. */
    u32 cdram_try[3] = {g_gfx.cfg.cdram_bytes, 0, 0};
    if (!g_gfx.cfg.cdram_bytes) {
        u32 mb = diag_file_u32("gfx_cdram_mb", 80, NULL);
        if (mb < 16) mb = 16;
        if (mb > 104) mb = 104;
        cdram_try[0] = mb << 20;
        cdram_try[1] = mb > 72 ? 72u << 20 : 0;
        cdram_try[2] = mb > 64 ? 64u << 20 : 0;
    }
    if (!g_gfx.cfg.main_gpu_bytes) g_gfx.cfg.main_gpu_bytes = GFX_MAIN_POOL_BYTES;
    if (!g_gfx.cfg.frame_ring_bytes) g_gfx.cfg.frame_ring_bytes = 256u << 10;
    if (!g_gfx.cfg.clear_rgba) g_gfx.cfg.clear_rgba = 0xFF402820u;

    SceGxmInitializeParams ip;
    memset(&ip, 0, sizeof ip);
    ip.displayQueueMaxPendingCount = GFX_MAX_PENDING_SWAPS;
    ip.displayQueueCallback = display_callback;
    ip.displayQueueCallbackDataSize = sizeof(DisplayData);
    /* parameter buffer: default 16 MiB; ux0:data/opensk/gfx_param_buffer_mb overrides it for partial-render
     * experiments (E5: osk_gfx_depth_probe_* tells whether a frame overflowed it) */
    {
        u32 mb = diag_file_u32("gfx_param_buffer_mb", SCE_GXM_DEFAULT_PARAMETER_BUFFER_SIZE >> 20, NULL);
        if (mb < 1) mb = 1;
        if (mb > 64) mb = 64;
        ip.parameterBufferSize = mb << 20;
        g_gfx.param_buffer_bytes = ip.parameterBufferSize;
    }
    CHECK(sceGxmInitialize(&ip), "sceGxmInitialize");
    g_gfx.os_free_cdram_kb[0] = os_free_cdram_kb();

    {
        int ok = -1;
        for (int i = 0; i < 3 && ok < 0 && cdram_try[i]; i++) {
            ok = pool_create(&g_gfx.pool[GFX_POOL_CDRAM], "osk_cdram", SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW,
                             cdram_try[i], 256u << 10, s_nodes[GFX_POOL_CDRAM], GFX_POOL_NODES);
            if (ok < 0 && i + 1 < 3 && cdram_try[i + 1]) GFX_LOGI("CDRAM pool: retrying with %u MB", cdram_try[i + 1] >> 20);
        }
        if (ok < 0) return OSK_ERR_NOMEM;
        g_gfx.cfg.cdram_bytes = g_gfx.pool[GFX_POOL_CDRAM].size;
    }
    while (pool_create(&g_gfx.pool[GFX_POOL_MAIN], "osk_gpumain", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,
                       g_gfx.cfg.main_gpu_bytes, 4096, s_nodes[GFX_POOL_MAIN], GFX_POOL_NODES) < 0) {
        if (g_gfx.cfg.main_gpu_bytes <= GFX_MAIN_POOL_BYTES) return OSK_ERR_NOMEM;
        g_gfx.cfg.main_gpu_bytes = GFX_MAIN_POOL_BYTES; /* do without the spare part */
    }
    gfx_defer_init(&g_gfx.defer, s_defer_storage, GFX_DEFER_CAP);

    /* ---- context ---- */
    /* T-SPIKE A/B: ring sizes in KB from ux0:data/opensk/gfx_vdm_ring_kb / gfx_vertex_ring_kb / gfx_fragment_ring_kb
     * (HARDWARE: the approach's gxm_stall frames block in sceGxmDraw with the GPU still on the previous frame; larger
     * rings test whether ring space, rather than GPU throughput, is what blocks). Defaults unchanged. */
    const u32 vdm_size = OSK_ALIGN_UP(diag_file_u32("gfx_vdm_ring_kb", 256u, NULL), 4) << 10;
    const u32 vert_size = OSK_ALIGN_UP(diag_file_u32("gfx_vertex_ring_kb", 4096, NULL), 4) << 10; /* default uniform buffers */
    const u32 frag_size = OSK_ALIGN_UP(diag_file_u32("gfx_fragment_ring_kb", 1024, NULL), 4) << 10;
    if (vdm_size != SCE_GXM_DEFAULT_VDM_RING_BUFFER_SIZE || vert_size != (4u << 20) || frag_size != (1u << 20))
        GFX_LOGI("diag: rings VDM %u KB, vertex %u KB, fragment %u KB", vdm_size >> 10, vert_size >> 10, frag_size >> 10);
    GfxMem vdm, vring, fring;
    if (gfx_mem_alloc(vdm_size, 4096, GFX_POOL_MAIN, &vdm) || gfx_mem_alloc(vert_size, 4096, GFX_POOL_MAIN, &vring) ||
        gfx_mem_alloc(frag_size, 4096, GFX_POOL_MAIN, &fring)) {
        GFX_LOGE("ring buffer allocation failed");
        return OSK_ERR_NOMEM;
    }
    unsigned int fusse_off = 0;
    void *fusse = usse_alloc(0, SCE_GXM_DEFAULT_FRAGMENT_USSE_RING_BUFFER_SIZE, 1, &fusse_off);
    if (!fusse) return OSK_ERR_NOMEM;
    g_gfx.ctx_host_mem = malloc(SCE_GXM_MINIMUM_CONTEXT_HOST_MEM_SIZE);
    SceGxmContextParams cp;
    memset(&cp, 0, sizeof cp);
    cp.hostMem = g_gfx.ctx_host_mem;
    cp.hostMemSize = SCE_GXM_MINIMUM_CONTEXT_HOST_MEM_SIZE;
    cp.vdmRingBufferMem = vdm.ptr;
    cp.vdmRingBufferMemSize = vdm_size;
    cp.vertexRingBufferMem = vring.ptr;
    cp.vertexRingBufferMemSize = vert_size;
    cp.fragmentRingBufferMem = fring.ptr;
    cp.fragmentRingBufferMemSize = frag_size;
    cp.fragmentUsseRingBufferMem = fusse;
    cp.fragmentUsseRingBufferMemSize = SCE_GXM_DEFAULT_FRAGMENT_USSE_RING_BUFFER_SIZE;
    cp.fragmentUsseRingBufferOffset = fusse_off;
    CHECK(sceGxmCreateContext(&cp, &g_gfx.ctx), "sceGxmCreateContext");
    g_gfx.rings_bytes = vdm_size + vert_size + frag_size;

    /* ---- display render target, colour buffers, depth ---- */
    SceGxmRenderTargetParams rp;
    memset(&rp, 0, sizeof rp);
    rp.width = GFX_W;
    rp.height = GFX_H;
    rp.scenesPerFrame = 2; /* the world's, and the HUD's after a blur (gfx_post.c) */
    rp.multisampleMode = SCE_GXM_MULTISAMPLE_NONE;
    rp.driverMemBlock = -1;
    CHECK(sceGxmCreateRenderTarget(&rp, &g_gfx.rt_res[0]), "sceGxmCreateRenderTarget");
    g_gfx.rt = g_gfx.rt_res[0];
    g_gfx.rw = GFX_W;
    g_gfx.rh = GFX_H;
    g_gfx.rstride = GFX_STRIDE;
    g_gfx.pl_cap = 4;

    const u32 fb_size = 4u * GFX_STRIDE * GFX_H;
    for (int i = 0; i < GFX_DISPLAY_BUFFERS; i++) {
        if (gfx_mem_alloc(fb_size, 256u << 10, GFX_POOL_CDRAM, &g_gfx.disp_mem[i])) {
            GFX_LOGE("display buffer %d allocation failed", i);
            return OSK_ERR_NOMEM;
        }
        memset(g_gfx.disp_mem[i].ptr, 0, fb_size);
        CHECK(sceGxmColorSurfaceInit(&g_gfx.disp_surf[i], SCE_GXM_COLOR_FORMAT_A8B8G8R8, SCE_GXM_COLOR_SURFACE_LINEAR,
                                     SCE_GXM_COLOR_SURFACE_SCALE_NONE, SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, GFX_W, GFX_H,
                                     GFX_STRIDE, g_gfx.disp_mem[i].ptr),
              "sceGxmColorSurfaceInit");
        g_gfx.disp_w[i] = GFX_W;
        g_gfx.disp_h[i] = GFX_H;
        g_gfx.disp_stride[i] = GFX_STRIDE;
        CHECK(sceGxmSyncObjectCreate(&g_gfx.disp_sync[i]), "sceGxmSyncObjectCreate");
    }
    {
        u32 dw = OSK_ALIGN_UP(GFX_W, SCE_GXM_TILE_SIZEX), dh = OSK_ALIGN_UP(GFX_H, SCE_GXM_TILE_SIZEY);
        if (gfx_mem_alloc(4 * dw * dh, SCE_GXM_DEPTHSTENCIL_SURFACE_ALIGNMENT, GFX_POOL_MAIN, &g_gfx.depth_mem)) {
            GFX_LOGE("depth buffer allocation failed");
            return OSK_ERR_NOMEM;
        }
        CHECK(sceGxmDepthStencilSurfaceInit(&g_gfx.depth, SCE_GXM_DEPTH_STENCIL_FORMAT_S8D24,
                                            SCE_GXM_DEPTH_STENCIL_SURFACE_TILED, dw, g_gfx.depth_mem.ptr, NULL),
              "sceGxmDepthStencilSurfaceInit");
        /* No force load/store: depth lives on-chip and is cleared for free via the background value. */
        sceGxmDepthStencilSurfaceSetBackgroundDepth(&g_gfx.depth, 1.0f);
        sceGxmDepthStencilSurfaceSetBackgroundStencil(&g_gfx.depth, 0);
    }
    g_gfx.front = 0;
    g_gfx.back = 1;

    /* ---- notifications ---- */
    g_gfx.notify = sceGxmGetNotificationRegion();
    for (int i = 0; i < GFX_NOTIFY_SLOTS; i++) g_gfx.notify[i] = 0;
    g_gfx.frame = 1;
    g_gfx.completed = 0;

    /* ---- frame ring ---- */
    g_gfx.light_sets = diag_toggle("light_sets.txt", "OSK_LIGHT_SETS", 1, NULL, NULL) ? 1u : 0u;
    if (g_gfx.light_sets) g_gfx.cfg.frame_ring_bytes += GFX_LSET_BLOCKS * 1024u;
    g_gfx.ring_seg_size = OSK_ALIGN_UP(g_gfx.cfg.frame_ring_bytes, 256);
    if (gfx_mem_alloc(g_gfx.ring_seg_size * GFX_FRAMES_IN_FLIGHT, 256, GFX_POOL_MAIN, &g_gfx.ring_mem)) {
        GFX_LOGE("frame ring allocation failed");
        return OSK_ERR_NOMEM;
    }

    /* ---- shader patcher ---- */
    const u32 pbuf_size = 1024u << 10, vusse_size = 1280u << 10, fusse_size = 256u << 10;
    GfxMem pbuf;
    if (gfx_mem_alloc(pbuf_size, 4096, GFX_POOL_MAIN, &pbuf)) return OSK_ERR_NOMEM;
    g_gfx.patcher_bytes = pbuf_size;
    unsigned int voff = 0, foff = 0;
    void *vusse = usse_alloc(1, vusse_size, 0, &voff);
    void *fusse2 = usse_alloc(2, fusse_size, 1, &foff);
    if (!vusse || !fusse2) return OSK_ERR_NOMEM;
    SceGxmShaderPatcherParams pp;
    memset(&pp, 0, sizeof pp);
    pp.hostAllocCallback = patcher_alloc;
    pp.hostFreeCallback = patcher_free;
    pp.bufferMem = pbuf.ptr;
    pp.bufferMemSize = pbuf_size;
    pp.vertexUsseMem = vusse;
    pp.vertexUsseMemSize = vusse_size;
    pp.vertexUsseOffset = voff;
    pp.fragmentUsseMem = fusse2;
    pp.fragmentUsseMemSize = fusse_size;
    pp.fragmentUsseOffset = foff;
    CHECK(sceGxmShaderPatcherCreate(&pp, &g_gfx.patcher), "sceGxmShaderPatcherCreate");

    {   /* T-V3 A/B: pre-T-V3 static vertex programs for the whole run (OSK_GFX_DBG_VS_LEGACY); before the prewarm */
        SceIoStat st;
        if (sceIoGetstat("ux0:data/opensk/gfx_vs_legacy", &st) >= 0) g_gfx.dbg_sticky |= OSK_GFX_DBG_VS_LEGACY;
    }
    {   /* T-NEON runtime toggles (before prewarm + mesh creation): file + OSK_* env var. actor_pl_cull and fast_frag
         * default ON (HARDWARE d6bd4b5 m3: -1.5..-1.8 ms GPU at bridge / city / market, screenshots equivalent);
         * cpu_skin default OFF (with actor_pl_cull it costs +9..+22 ms CPU on the Vita: 0.6 Mverts/s kernel). */
        int ff0 = 0, fe0 = 0, ff1 = 0, fe1 = 0, ff2 = 0, fe2 = 0;
        g_gfx.actor_pl_cull = diag_toggle("actor_pl_cull.txt", "OSK_ACTOR_PL_CULL", 1, &ff0, &fe0);
        g_gfx.cpu_skin = diag_toggle("cpu_skin.txt", "OSK_CPU_SKIN", 0, &ff1, &fe1);
        g_gfx.fast_frag = diag_toggle("fast_frag.txt", "OSK_FAST_FRAG", 1, &ff2, &fe2);
        g_gfx.pl1_spec = diag_toggle("pl1_spec.txt", "OSK_PL1_SPEC", 1, NULL, NULL);
        g_gfx.tree_shade = diag_toggle("tree_shade.txt", "OSK_TREE_SHADE", 1, NULL, NULL);
        g_gfx.foliage_nosoft = diag_toggle("foliage_nosoft.txt", "OSK_FOLIAGE_NOSOFT", 1, NULL, NULL);
        g_gfx.effect_fast = diag_toggle("effect_fast.txt", "OSK_EFFECT_FAST", 1, NULL, NULL); /* T-EFFECT2: hw29, -3.3 ms at waterfalls, same picture */
        GFX_LOGI("T-EFFECT2: effect_fast %s", g_gfx.effect_fast ? "ON" : "off");
        int sd_seen = 0;
        g_gfx.spec_dist = diag_toggle_f32("spec_dist.txt", "OSK_SPEC_DIST", 600.0f, &sd_seen);
        if (!sd_seen) g_gfx.spec_dist = 600.0f;
        g_gfx.spec_dist_def = g_gfx.spec_dist;
        int ga_seen = 0;
        g_gfx.gov_at_us = diag_toggle_f32("gov_at.txt", "OSK_GOV_AT", 14.0f, &ga_seen);
        if (!ga_seen) g_gfx.gov_at_us = 14.0f;
        if (g_gfx.pl1_spec || g_gfx.foliage_nosoft || g_gfx.spec_dist > 0.0f || g_gfx.gov_at_us > 0.0f)
            GFX_LOGI("T-NEON2: pl1_spec %s, foliage_nosoft %s, spec_dist %.0f u, gov_at %.1f us",
                     g_gfx.pl1_spec ? "ON" : "off", g_gfx.foliage_nosoft ? "ON" : "off",
                     (double)g_gfx.spec_dist, (double)g_gfx.gov_at_us);
        if (g_gfx.cpu_skin) {
            /* Dedicated uncached MAIN-memory ring (0 B CDRAM, outside GFX_POOL_MAIN asset overflow pool). */
            u32 total = OSK_ALIGN_UP(GFX_CSKIN_RING_SEG * GFX_FRAMES_IN_FLIGHT, 4096u);
            SceUID uid = sceKernelAllocMemBlock("osk_cskin_ring", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, total, NULL);
            void *base = NULL;
            if (uid >= 0) sceKernelGetMemBlockBase(uid, &base);
            if (uid >= 0 && base &&
                sceGxmMapMemory(base, total, SCE_GXM_MEMORY_ATTRIB_READ | SCE_GXM_MEMORY_ATTRIB_WRITE) >= 0) {
                g_gfx.cskin_uid = uid;
                g_gfx.cskin_base = (u8 *)base;
                g_gfx.cskin_seg = (u8 *)base;
                g_gfx.cskin_seg_size = GFX_CSKIN_RING_SEG;
            } else {
                if (uid >= 0) sceKernelFreeMemBlock(uid);
                GFX_LOGE("T-NEON: failed to allocate %u KB uncached MAIN ring for cpu_skin; falling back to GPU skinning",
                         total >> 10);
                g_gfx.cpu_skin = 0;
            }
        }
        GFX_LOGI("T-NEON: actor_pl_cull %s%s, cpu_skin %s%s (%u KB x %u MAIN, 0 B CDRAM), fast_frag %s%s",
                 g_gfx.actor_pl_cull ? "ON" : "off", (ff0 || fe0) ? " (toggle)" : "",
                 g_gfx.cpu_skin ? "ON" : "off", (ff1 || fe1) ? " (toggle)" : "",
                 g_gfx.cskin_seg_size >> 10, GFX_FRAMES_IN_FLIGHT,
                 g_gfx.fast_frag ? "ON" : "off", (ff2 || fe2) ? " (toggle)" : "");
    }
    if (gfx_programs_init() < 0) return OSK_ERR_GPU;
    if (gfx_resources_init() < 0) return OSK_ERR_NOMEM;
    if (gfx_text_init() < 0) return OSK_ERR_GPU;
    gfx_post_init();
    gfx_decal_init();
    if (gfx_sky_init() < 0) return OSK_ERR_NOMEM;
    if (gfx_shadow_init() < 0) GFX_LOGE("shadow: init failed, continuing without near shadows");
    {   /* diagnostics: A/B the state sort without rebuilding (file presence = producer order) */
        SceIoStat st;
        if (sceIoGetstat("ux0:data/opensk/gfx_world_order", &st) >= 0) g_gfx.cfg.flags |= OSK_GFX_F_WORLD_ORDER;
        if (sceIoGetstat("ux0:data/opensk/gfx_sort_legacy", &st) >= 0) g_gfx.sort_legacy = 1;
        /* sampled GPU timing for route runs on hardware: the file holds the period in frames (empty = 30).
         * T-P3: clean samples (display queue drained first) - without it a vsync-bound scene reads ~one display
         * interval (riverwood_interior 30.6 ms on HARDWARE run 1/2) instead of its GPU time; gfx_gpu_timing_raw
         * keeps the old method for A/B. Sampled frames are flagged (route CSV gpu_sampled) and excluded from
         * hitch_attribution.window_unsampled. */
        int timing_file = 0;
        u32 period = diag_file_u32("gfx_gpu_timing", 30, &timing_file);
        if (timing_file) osk_gfx_set_gpu_timing_ex(period, sceIoGetstat("ux0:data/opensk/gfx_gpu_timing_raw", &st) < 0);
        /* T-E6 per-mesh LOD threshold, tenths of a pixel (default 10 = 1.0 px); gfx_mesh_lod_off (any content) = full
         * detail (A/B captures; the gpu matrix uses its mesh_lod_off variant instead) */
        lod_defaults();
        if (g_gfx.lodblk_lod_px > 0.0f)
            GFX_LOGI("T-NEON2: lodblk_opt ON (lodblk LOD threshold %.1f px)", (double)g_gfx.lodblk_lod_px);
        GFX_LOGI("mesh LOD threshold %.1f px", (double)g_gfx.mesh_lod_px);
        if (g_gfx.sort_legacy) GFX_LOGI("diag: legacy sort key (gfx_sort_legacy)");
        if (g_gfx.dbg_sticky & OSK_GFX_DBG_VS_LEGACY) GFX_LOGI("diag: T-V3 legacy static vertex programs (gfx_vs_legacy)");
        /* T-D1 A/B: distant LOD blocks always at full detail (pre-T-D1), whole run */
        if (sceIoGetstat("ux0:data/opensk/gfx_lodblk_off", &st) >= 0) {
            g_gfx.dbg_sticky |= OSK_GFX_DBG_LODBLK_LOD_OFF;
            GFX_LOGI("diag: T-D1 LOD blocks at full detail (gfx_lodblk_off)");
        }
        /* T-V3b: submit CPU parts for the run, GFX_V3B_* bit mask ("0" = the T-V3 submit path, "0xF" = all; default all) */
        g_gfx.v3b = GFX_V3B_ALL;
        {
            SceUID fd = sceIoOpen("ux0:data/opensk/gfx_v3b.txt", SCE_O_RDONLY, 0);
            if (fd >= 0) {
                char buf[16] = {0};
                sceIoRead(fd, buf, sizeof buf - 1);
                sceIoClose(fd);
                g_gfx.v3b = (u32)strtoul(buf, NULL, 0) & GFX_V3B_ALL;
                GFX_LOGI("diag: T-V3b submit parts 0x%X (gfx_v3b.txt; 1 builder, 2 block cache, 4 prefetch, 8 LOD ranges)",
                         (unsigned)g_gfx.v3b);
            }
        }
        /* T-M2: static instancing for the run, max triangles per instance ("0" = off; default GFX_INST_DEFAULT_TRIS) */
        g_gfx.inst_merge = diag_toggle("inst_merge.txt", "OSK_INST_MERGE", 1, NULL, NULL);
        g_gfx.mesh_runs = diag_value("mesh_runs.txt", "OSK_MESH_RUNS", 15, NULL, NULL);
        g_gfx.inst_max_tris = g_gfx.inst_merge ? 2048u : GFX_INST_DEFAULT_TRIS;
        {
            SceUID fd = sceIoOpen("ux0:data/opensk/gfx_inst.txt", SCE_O_RDONLY, 0);
            if (fd >= 0) {
                char buf[16] = {0};
                sceIoRead(fd, buf, sizeof buf - 1);
                sceIoClose(fd);
                g_gfx.inst_max_tris = (u32)strtoul(buf, NULL, 0);
            }
            GFX_LOGI("T-M2 instancing %s (max %u tris per instance%s%s)", g_gfx.inst_max_tris ? "on" : "off",
                     (unsigned)g_gfx.inst_max_tris, fd >= 0 ? ", gfx_inst.txt" : "",
                     g_gfx.inst_merge ? ", T-NEON2 inst_merge ON" : "");
        }
        {   /* T-ALPHA run defaults (INTERFACES.md "T-ALPHA"): alpha-test depth pre-pass, alpha-test front-to-back bands,
             * normal-map program LOD radius in px. HARDWARE matrix 5d2bc9a (BENCHMARK_RESULTS "T-ALPHA HARDWARE"): bands
             * -0.17..-0.28 ms outdoors / neutral elsewhere -> on by default; at_solid 2 cost-neutral (-0.16..+0.12 ms) and
             * restores Skyrim's normal maps on walkways / thatch -> 2 by default (no effect without atsolid.osk);
             * pre-pass +1.2..+7.7 ms outdoors -> off; nm_lod <= -0.45 ms with visible loss -> off. "0" in a file = off. */
            int f0, f1, f2;
            u32 pre = diag_file_num("gfx_at_prepass.txt", 0, &f0);
            g_gfx.at_prepass_def = (u8)(pre > 2 ? 2 : pre);
            /* T-M3: the quality profile's values are the defaults (cfg 0 = the engine default: bands on, at_solid 2
             * = material program, from the HARDWARE A/B 21c5a8c; cfg N = mode N - 1); the switch files still win */
            const u32 ord_def = g_gfx.cfg.at_order ? g_gfx.cfg.at_order - 1u : 1u;
            const u32 sol_def = g_gfx.cfg.at_solid ? g_gfx.cfg.at_solid - 1u : 2u;
            g_gfx.at_order_def = diag_file_num("gfx_at_order.txt", ord_def, &f1) != 0;
            g_gfx.nm_lod_px_def = (f32)diag_file_num("gfx_nm_lod.txt", g_gfx.cfg.nm_lod_px > 0.0f ? (u32)g_gfx.cfg.nm_lod_px : 0u, &f2);
            int f3 = 0;
            u32 sol = diag_file_num("gfx_at_solid.txt", sol_def, &f3);
            g_gfx.at_solid_def = (u8)(sol > 2 ? 2 : sol);
            osk_gfx_talpha_defaults();
            static const char *const k_pre[3] = {"off", "on (late: after opaque + terrain)", "on (early: before opaque)"};
            GFX_LOGI("T-ALPHA: alpha-test depth pre-pass %s%s, alpha-test front-to-back bands %s%s, normal-map program LOD "
                     "%s (radius < %.0f px)%s", k_pre[g_gfx.at_prepass_def], f0 ? " (gfx_at_prepass.txt)" : "",
                     g_gfx.at_order_def ? "on" : "off", f1 ? " (gfx_at_order.txt)" : "",
                     g_gfx.nm_lod_px_def > 0.0f ? "on" : "off", (double)g_gfx.nm_lod_px_def, f2 ? " (gfx_nm_lod.txt)" : "");
            static const char *const k_sol[3] = {"off", "1 (same image)", "2 (material program, normal maps)"};
            GFX_LOGI("T-ALPHA: never-discarding alpha test drawn opaque %s%s", k_sol[g_gfx.at_solid_def],
                     f3 ? " (gfx_at_solid.txt)" : "");
        }
        { /* T-CPU60 (INTERFACES.md "T-CPU60"): submit prep on the job workers (0 serial, 1 parallel, 2 parallel + serial
           * check every frame); cached per-draw blocks built with this frame's camera (0 = the pre-T-CPU60 order, which
           * built them with the previous frame's) */
            int fp = 0, fb = 0;
            u32 pp = diag_file_num("gfx_par_prep.txt", 1, &fp);
            g_gfx.par_prep = (u8)(pp > 2 ? 2 : pp);
            g_gfx.blk_fresh = diag_file_num("gfx_blk_fresh.txt", 1, &fb) != 0;
            int ff = 0;
            extern int g_gfx_mip_nearest;
            extern int g_gfx_tex_sharp;
            extern int g_gfx_lod_light; /* T-LODLIGHT */
            g_gfx_lod_light = (int)diag_file_num("lod_light.txt", 3, &ff);
            GFX_LOGI("lod_light %d (1 = terrain LOD, 2 = tree LOD, 0 = before)", g_gfx_lod_light);
            g_gfx_tex_sharp = diag_toggle("tex_sharp.txt", "OSK_TEX_SHARP", 0, NULL, NULL);
            g_gfx_mip_nearest = diag_file_num("tex_mip_nearest.txt", 1, &ff) != 0; /* single-cycle bilinear nearest-mip on SGX543 TPU */
            if (!g_gfx_mip_nearest) GFX_LOGI("tex_mip_nearest OFF (trilinear via tex_mip_nearest.txt)");
            ff = 0;
            g_gfx.bind_filter = (u8)(diag_file_num("gfx_bind_filter.txt", 7, &ff) & 7u);
            GFX_LOGI("T-CPU60: bind filter %u (1 = only the changed vertex / fragment program, 2 = uniform buffers kept "
                     "across program changes, 4 = default uniform buffers written again only when they change)%s", (unsigned)g_gfx.bind_filter, ff ? " (gfx_bind_filter.txt)" : "");
            static const char *const k_pp[3] = {"serial", "parallel", "parallel + serial check"};
            GFX_LOGI("T-CPU60: submit prep %s%s, cached blocks with the %s frame's camera%s", k_pp[g_gfx.par_prep],
                     fp ? " (gfx_par_prep.txt)" : "", g_gfx.blk_fresh ? "current" : "previous",
                     fb ? " (gfx_blk_fresh.txt)" : "");
        }
        gfx_drawblock_selftime();
        gfx_matanim_selftime(); /* T-FXANIM */
        gfx_actorshade_init(); /* T-CHARS2 A/B switches */
        if (g_gfx.cpu_skin) gfx_cpuskin_selftime(); /* T-NEON */
    }

    { /* T-M3: run default render size (quality profile); its target is created now, not on the first frame */
        g_gfx.vblank_def = g_gfx.cfg.vblank_interval;
        g_gfx.res_def = res_index(g_gfx.cfg.render_w, g_gfx.cfg.render_h);
        if (g_gfx.res_def && res_prepare(g_gfx.res_def) < 0) g_gfx.res_def = 0;
        g_gfx.res_next = g_gfx.res_def;
        GFX_LOGI("T-M3: render size %ux%u, pacing %s", (unsigned)k_res[g_gfx.res_def][0], (unsigned)k_res[g_gfx.res_def][1],
                 g_gfx.cfg.pacing == OSK_GFX_PACING_40 ? "40 fps (alternating 2/1 vblank waits)" : "vblank interval");
    }
    g_gfx.stats.gpu_frame_ms = -1.0f;
    g_gfx_extra.scene_ms = -1.0f;
    gfx_publish_frame();
    g_gfx.initialised = 1;
    if (!g_gfx.cfg.boot_cdram_bytes) cdram2_create(); /* T-VMEM: last, after every fixed GXM / gfx allocation */
    g_gfx.os_free_cdram_kb[1] = os_free_cdram_kb();
    for (int i = 0; i < GFX_POOL_COUNT; i++) g_gfx.fixed_kb[i] = g_gfx.pool[i].range.used_bytes >> 10;
    GFX_LOGI("init OK: %ux%u (display buffers), %u display buffers, CDRAM %u + %u KB, main %u KB (gfx-held %u + %u KB), ring %u KB x %u, "
             "param buffer %u KB, 1 scene/frame, depth S8D24 no force load/store, vblank %u",
             GFX_W, GFX_H, GFX_DISPLAY_BUFFERS, g_gfx.pool[GFX_POOL_CDRAM].size >> 10, g_gfx.pool[GFX_POOL_CDRAM2].size >> 10,
             g_gfx.pool[GFX_POOL_MAIN].size >> 10, g_gfx.fixed_kb[GFX_POOL_CDRAM], g_gfx.fixed_kb[GFX_POOL_MAIN],
             g_gfx.ring_seg_size >> 10, GFX_FRAMES_IN_FLIGHT, g_gfx.param_buffer_bytes >> 10, g_gfx.cfg.vblank_interval);
    SceKernelFreeMemorySizeInfo fm;
    memset(&fm, 0, sizeof fm);
    fm.size = sizeof fm;
    sceKernelGetFreeMemorySize(&fm);
    GFX_LOGI("T-VMEM: OS free CDRAM %u KB after sceGxmInitialize, %u KB after the pools; main %u KB, phycont %u KB",
             g_gfx.os_free_cdram_kb[0], g_gfx.os_free_cdram_kb[1], (u32)fm.size_user >> 10, (u32)fm.size_phycont >> 10);
    return OSK_OK;
}

u32 gfx_cdram2_kb(void) {
    if (g_gfx.pool[GFX_POOL_CDRAM2].base || !g_gfx.cfg.boot_cdram_bytes) return g_gfx.pool[GFX_POOL_CDRAM2].size >> 10;
    return cdram2_size(g_gfx.cfg.boot_cdram_bytes) >> 10;
}

void osk_gfx_boot_over(void (*give_back)(void)) {
    DisplayData d;
    memset(&d, 0, sizeof d);
    d.address = g_gfx.disp_mem[g_gfx.front].ptr; /* black since init */
    d.pitch = GFX_STRIDE;
    d.width = GFX_W;
    d.height = GFX_H;
    display_show(&d);
    sceDisplayWaitSetFrameBufMulti(1);
    if (give_back) give_back();
    if (!g_gfx.cfg.boot_cdram_bytes) return;
    g_gfx.cfg.boot_cdram_bytes = 0;
    cdram2_create();
    g_gfx.os_free_cdram_kb[1] = os_free_cdram_kb();
    GFX_LOGI("T-VMEM: CDRAM2 %u KB after the film, OS free CDRAM %u KB", g_gfx.pool[GFX_POOL_CDRAM2].size >> 10, g_gfx.os_free_cdram_kb[1]);
}

void osk_gfx_shutdown(void) {
    if (!g_gfx.initialised) return;
    osk_gfx_rt_sync(); /* T-RT: the render thread's frame finishes before anything it uses goes away */
    /* Shutdown is the one place a full GPU drain is allowed. */
    sceGxmDisplayQueueFinish();
    sceGxmFinish(g_gfx.ctx);
    gfx_shadow_shutdown();
    gfx_post_shutdown();
    gfx_localmap_shutdown(); /* its UI images and pictures go back before the texture tables do */
    gfx_submit_shutdown();
    gfx_text_shutdown();
    gfx_resources_shutdown();
    gfx_programs_shutdown();
    sceGxmShaderPatcherDestroy(g_gfx.patcher);
    for (int i = 0; i < GFX_DISPLAY_BUFFERS; i++) sceGxmSyncObjectDestroy(g_gfx.disp_sync[i]);
    for (int r = 0; r < GFX_RES_COUNT; r++)
        if (g_gfx.rt_res[r]) sceGxmDestroyRenderTarget(g_gfx.rt_res[r]);
    sceGxmDestroyContext(g_gfx.ctx);
    usse_free(0, 1);
    usse_free(1, 0);
    usse_free(2, 1);
    for (int i = 0; i < GFX_POOL_COUNT; i++) pool_destroy(&g_gfx.pool[i]);
    if (g_gfx.cskin_uid >= 0 && g_gfx.cskin_base) {
        sceGxmUnmapMemory(g_gfx.cskin_base);
        sceKernelFreeMemBlock(g_gfx.cskin_uid);
        g_gfx.cskin_uid = -1;
        g_gfx.cskin_base = g_gfx.cskin_seg = NULL;
    }
    free(g_gfx.ctx_host_mem);
    sceGxmTerminate();
    g_gfx.initialised = 0;
}

/* ------------------------------------------------------------------------------------------------ */
/* Frame                                                                                             */

void osk_gfx_begin_frame(void) {
    if (!g_gfx.initialised || g_gfx.in_scene) return;
    g_gfx.frame_open = 1;
    g_gfx.frame_t0 = gfx_time_us();
    /* T-P3 wait_begin_us: only the waits (this frame's ring segment, a GPU timing drain, sceGxmBeginScene's display
     * buffer sync), not the local map / shadow scenes rendered in between */
    u64 wait_us = 0;
    poll_completed();
    /* The ring segment for this frame was last used by frame - GFX_FRAMES_IN_FLIGHT. */
    if (g_gfx.frame > GFX_FRAMES_IN_FLIGHT) wait_frame(g_gfx.frame - GFX_FRAMES_IN_FLIGHT);
    wait_us += gfx_time_us() - g_gfx.frame_t0;
    retire_frees();
    gfx_dbg_begin_frame(); /* E5 debug variants: switch state between frames (waits for the GPU only on a change) */
    g_gfx.ring_seg = (u8 *)g_gfx.ring_mem.ptr + (g_gfx.frame % GFX_FRAMES_IN_FLIGHT) * g_gfx.ring_seg_size;
    g_gfx.ring_used = 0;
    if (g_gfx.cskin_base) {
        g_gfx.cskin_seg = g_gfx.cskin_base + (g_gfx.frame % GFX_FRAMES_IN_FLIGHT) * g_gfx.cskin_seg_size;
        g_gfx.cskin_used = 0;
    }
    /* Sampled GPU timing (osk_gfx_set_gpu_timing): drain the previous frame so the GPU is idle when this frame's
     * scene is submitted; end_frame then waits for this frame alone. Perturbs only the sampled frame. */
    g_gfx.gpu_timing_frame = 0;
    if (g_gfx.gpu_timing_period && !(g_gfx.cfg.flags & OSK_GFX_F_GPU_SYNC_TIMING) &&
        g_gfx.frame % g_gfx.gpu_timing_period == 0) {
        const u64 w0 = gfx_time_us();
        wait_frame(g_gfx.frame - 1);
        /* clean samples (E5): no queued flips either, so the scene never waits for a display buffer */
        if (g_gfx.gpu_timing_clean) sceGxmDisplayQueueFinish();
        wait_us += gfx_time_us() - w0;
        g_gfx.gpu_timing_frame = 1;
    }

    memset(&g_gfx.stats_building, 0, sizeof g_gfx.stats_building);
    memset(&g_gfx_extra_building, 0, sizeof g_gfx_extra_building);
    res_apply(g_gfx.res_next); /* T-M3 render size (no-op unless it or the back buffer's surface changes) */
    gfx_localmap_render();
    gfx_glow_render();
    g_gfx.begin_scene_us = gfx_time_us();
    g_gfx.shadow_wait = 0;
    gfx_shadow_render();
    gfx_unseen_begin();
    /* a same-frame shadow blur (FRAGMENT_SET_DEPENDENCY): this scene's vertex shaders sample it, so they wait for it */
    const unsigned scene_flags = g_gfx.shadow_wait ? SCE_GXM_SCENE_VERTEX_WAIT_FOR_DEPENDENCY : 0u;
    g_gfx.shadow_wait = 0;
    const u64 b0 = gfx_time_us();
    sceGxmBeginScene(g_gfx.ctx, scene_flags, g_gfx.rt, NULL, NULL, g_gfx.disp_sync[g_gfx.back], &g_gfx.disp_surf[g_gfx.back],
                     &g_gfx.depth);
    wait_us += gfx_time_us() - b0;
    g_gfx_extra_building.wait_begin_us = (u32)wait_us; /* T-P3 */
    g_gfx.in_scene = 1;
    /* D3D-style clip z (D-007): NDC z in [0, 1] maps 1:1 to depth; y flipped for window space */
    if (g_gfx.dbg & OSK_GFX_DBG_QUARTER_VIEWPORT) /* E5: same geometry into a 480x272 corner (fill vs vertex split) */
        sceGxmSetViewport(g_gfx.ctx, g_gfx.rw * 0.25f, g_gfx.rw * 0.25f, g_gfx.rh * 0.25f, -(f32)g_gfx.rh * 0.25f, 0.0f, 1.0f);
    else
        sceGxmSetViewport(g_gfx.ctx, g_gfx.rw * 0.5f, g_gfx.rw * 0.5f, g_gfx.rh * 0.5f, -(f32)g_gfx.rh * 0.5f, 0.0f, 1.0f);
    gfx_state_reset();
    gfx_text_begin_frame();
    if (!(g_gfx.cfg.flags & OSK_GFX_F_NO_CLEAR)) gfx_clear_screen();
}

static void viewport_z(f32 zoff, f32 zscale) { /* of the picture being drawn: the screen's, or the local map's */
    const int map = g_gfx.in_localmap && !g_gfx.in_over; /* (in_over: an item over the screen's own picture) */
    const f32 k = (g_gfx.dbg & OSK_GFX_DBG_QUARTER_VIEWPORT) && !map ? 0.25f : 0.5f;
    const f32 x = (f32)(map ? GFX_LOCALMAP_W : g_gfx.rw) * k, y = (f32)(map ? GFX_LOCALMAP_H : g_gfx.rh) * k;
    sceGxmSetViewport(g_gfx.ctx, x, x, y, -y, zoff, zscale);
}
void gfx_viewport_depth(f32 zscale) { viewport_z(0.0f, zscale); }

void gfx_viewport_far(void) { /* every fragment at depth 0.99999: behind all geometry, in front of the cleared 1.0 */
    viewport_z(0.99999f, 0.0f);
}

static void (*_Atomic s_over_picture)(const OskGfxPicture *p);
void osk_gfx_over_picture(void (*fn)(const OskGfxPicture *p)) { atomic_store(&s_over_picture, fn); }

void osk_gfx_end_frame(void) {
    if (!g_gfx.in_scene) return;
    gfx_glow_mix();
    const int post = gfx_post_wanted();
    if (post || gfx_save_picture_wanted()) {
        sceGxmEndScene(g_gfx.ctx, NULL, NULL);
        if (gfx_save_picture_wanted()) gfx_save_picture_copy();
        if (post) gfx_post_copy();
        /* (a frame that keeps its depth for the menu's blur keeps the world's: this scene has none) */
        sceGxmBeginScene(g_gfx.ctx, 0, g_gfx.rt, NULL, NULL, g_gfx.disp_sync[g_gfx.back], &g_gfx.disp_surf[g_gfx.back],
                         g_gfx.dbg & OSK_GFX_DBG_DEPTH_FORCE_STORE ? NULL : &g_gfx.depth);
        sceGxmSetViewport(g_gfx.ctx, g_gfx.rw * 0.5f, g_gfx.rw * 0.5f, g_gfx.rh * 0.5f, -(f32)g_gfx.rh * 0.5f, 0.0f, 1.0f);
        gfx_state_reset();
        if (post) gfx_post_mix();
    }
    gfx_blood_draw();
    gfx_fade_screen();
    gfx_text_flush();
    g_gfx.gamma_shown = osk_gamma_on(g_gfx.gamma) && g_gfx.prog_gamma >= 0 ? g_gfx.gamma : 1.0f;
    gfx_gamma_screen(g_gfx.gamma_shown, 0);

    SceGxmNotification n;
    n.address = &g_gfx.notify[g_gfx.frame % GFX_NOTIFY_SLOTS];
    n.value = g_gfx.frame;
    *n.address = 0; /* slot was last used GFX_NOTIFY_SLOTS frames ago (long completed) */
    u64 end_t0 = gfx_time_us();
    sceGxmEndScene(g_gfx.ctx, NULL, &n);
    g_gfx.end_scene_us = gfx_time_us();
    g_gfx.in_scene = 0;
    gfx_light_pass();
    void (*over)(const OskGfxPicture *p) = atomic_load_explicit(&s_over_picture, memory_order_relaxed);
    if (over) {
        const u32 b = g_gfx.back;
        const OskGfxPicture p = {g_gfx.disp_mem[b].ptr, g_gfx.disp_w[b], g_gfx.disp_h[b], g_gfx.disp_stride[b], g_gfx.disp_sync[b]};
        over(&p);
    }
    sceGxmPadHeartbeat(&g_gfx.disp_surf[g_gfx.back], g_gfx.disp_sync[g_gfx.back]);
    gfx_seq_grab();

    DisplayData d;
    d.address = g_gfx.disp_mem[g_gfx.back].ptr;
    d.vblanks = g_gfx.cfg.vblank_interval;
    /* T-M3 40 fps on the 60 Hz panel: 2, 1, 2, 1 ... vblanks per flip (judder: frames are shown for 33.3 / 16.7 ms
     * alternately; the Vita main feeds the simulation the 2-frame mean dt so motion steps stay even) */
    if (g_gfx.cfg.pacing == OSK_GFX_PACING_40 && d.vblanks) d.vblanks = (g_gfx.frame & 1u) ? 2u : 1u; /* 0 = matrix */
    d.width = g_gfx.disp_w[g_gfx.back];
    d.height = g_gfx.disp_h[g_gfx.back];
    d.pitch = g_gfx.disp_stride[g_gfx.back];
    d.frame = g_gfx.frame;
    sceGxmDisplayQueueAddEntry(g_gfx.disp_sync[g_gfx.front], g_gfx.disp_sync[g_gfx.back], &d);
    g_gfx_extra_building.wait_end_us = (u32)(gfx_time_us() - end_t0); /* T-P3 */
    g_gfx_extra_building.flips_missed = s_flips_missed;
    g_gfx.front = g_gfx.back;
    g_gfx.back = (g_gfx.back + 1) % GFX_DISPLAY_BUFFERS;

    OskRenderStats *s = &g_gfx.stats_building;
    s->gpu_frame_ms = -1.0f;
    g_gfx_extra_building.scene_ms = -1.0f;
    g_gfx_extra_building.debug_flags = g_gfx.dbg;
    if ((g_gfx.cfg.flags & OSK_GFX_F_GPU_SYNC_TIMING) || g_gfx.gpu_timing_frame) {
        g_gfx.frame++;
        wait_frame(g_gfx.frame - 1);
        u64 done = gfx_time_us();
        s->gpu_frame_ms = (float)(done - g_gfx.end_scene_us) / 1000.0f;
        g_gfx_extra_building.scene_ms = (float)(done - g_gfx.begin_scene_us) / 1000.0f;
    } else {
        g_gfx.frame++;
    }
    g_gfx.frame_open = 0;
    u32 used = 0, total = 0;
    for (int i = 0; i < GFX_POOL_COUNT; i++) used += g_gfx.pool[i].range.used_bytes, total += g_gfx.pool[i].size;
    s->gpu_mem_used_kb = used >> 10;
    s->gpu_mem_total_kb = total >> 10;
    g_gfx.stats = *s;
    g_gfx_extra = g_gfx_extra_building;
    gfx_rt_frame_done(); /* T-RT: publish for game-thread readers (here, or at the next osk_gfx_rt_sync) */
    if (g_gfx.frame % g_osk_stats_period == 0) { /* counters are exact; times are only meaningful on hardware (EMULATOR in Vita3K) */
        u32 mb_u, mb_r, mb_z, mb_p;
        gfx_matblock_stats(&mb_u, &mb_r, &mb_z, &mb_p);
        GFX_LOGI("stats f%u: draws %u tris %u prog %u tex %u ub %u (+%u reused) transl %u skin %u sky %u pl %u skip %u sh %u/%u/%uus submit %.2f ms%s",
                 g_gfx.frame, s->draw_calls, s->triangles, s->program_changes, s->texture_changes, g_gfx_extra.ub_binds, g_gfx_extra.ub_reuses,
                 g_gfx_extra.translucent_draws, g_gfx_extra.skinned_draws, g_gfx_extra.sky_draws, g_gfx_extra.point_lights,
                 g_gfx_skipped_submeshes, g_gfx_extra.shadow_draws, g_gfx_extra.shadow_tris, g_gfx_extra.shadow_us,
                 (double)s->cpu_submit_ms,
                 (g_gfx.cfg.flags & OSK_GFX_F_WORLD_ORDER) ? " (world order)" : (g_gfx.sort_legacy ? " (legacy sort)" : ""));
        if (g_gfx.cpu_skin || g_gfx.inst_merge || g_gfx.pl1_spec || g_gfx.spec_dist > 0.0f) /* T-NEON / T-NEON2 */
            GFX_LOGI("T-NEON f%u: cpu_skin %u draws %u verts %u us (%.2f us/vert, %u fallback), merged_saved %u, pl1 %u, "
                     "spec_dropped %u, foliage_nosoft %u",
                     g_gfx.frame, g_gfx_extra.cpu_skin_draws, g_gfx_extra.cpu_skin_verts, g_gfx_extra.cpu_skin_us,
                     g_gfx_extra.cpu_skin_verts ? (double)g_gfx_extra.cpu_skin_us / (double)g_gfx_extra.cpu_skin_verts : 0.0,
                     g_gfx_extra.cpu_skin_fallback, g_gfx_extra.merged_draws_saved, g_gfx_extra.pl1_draws,
                     g_gfx_extra.spec_dropped_draws, g_gfx_extra.foliage_nosoft_draws);
        if (g_gfx_extra.lset_lights) /* T-LIGHTSETS */
            GFX_LOGI("T-LIGHTSETS f%u: lights %u sets %u frame copies %u, reached %u draws, cap radius %.1f px, pl_draws %u (+ %u per vertex), boxes built %u",
                     g_gfx.frame, g_gfx_extra.lset_lights, g_gfx_extra.lset_sets, g_gfx_extra.lset_blocks,
                     g_gfx_extra.lset_lit, (double)g_gfx_extra.lset_px, g_gfx_extra.pl_draws, g_gfx_extra.plv_draws, g_gfx_extra.lset_boxes);
        GFX_LOGI("stats2 f%u: terrain draws %u tex %u | matblocks unique %u refs %u cached %u pages %u | sort %u us draw %u us "
                 "(%.2f us/draw) gpu %.2f ms | matanim %u evals %u live",
                 g_gfx.frame, g_gfx_extra.terrain_draws, g_gfx_extra.terrain_tex_binds, mb_u, mb_r, mb_z, mb_p,
                 g_gfx_extra.sort_us, g_gfx_extra.draw_us,
                 s->draw_calls ? (double)(g_gfx_extra.sort_us + g_gfx_extra.draw_us) / s->draw_calls : 0.0,
                 (double)s->gpu_frame_ms, g_gfx_extra.matanim_evals, gfx_matanim_live());
        { /* what the frame's cost was held with, and what the list would have cost: tells a slow scene's cause from a played log */
            const OskGovStats *gv = &g_gfx_extra.gov;
            GFX_LOGI("stats3 f%u: governor cull %.1f px, LOD x%.1f, lamps under %.0f px off | list %.1f ms kept %.1f ms | dropped %u draws %u tris of %u / %u | lamp-lit %u, cut-out %u | screens missed %u, worst arrival %d us",
                     g_gfx.frame, (double)gv->cull_px, (double)gv->lod_mult, (double)gv->pl_px, (double)gv->pred_ms, (double)gv->kept_ms,
                     gv->culled_draws, gv->culled_tris, gv->draws, gv->tris, gv->pl, gv->at, g_gfx_extra.flips_missed,
                     g_gfx_extra.flip_late_us);
        }
    }
    /* E5 static audit once a minute (first one with per-object details): mip chains, main-memory spill, pool use */
    if (g_gfx.frame % (g_osk_stats_period * 6u) == 0) osk_gfx_audit(NULL, g_gfx.frame == g_osk_stats_period * 6u);
}

void gfx_publish_frame(void) {
    g_gfx.stats_pub = g_gfx.stats;
    g_gfx_extra_pub = g_gfx_extra;
}

const OskRenderStats *osk_gfx_stats(void) { return &g_gfx.stats_pub; }

void osk_gfx_set_gpu_timing(u32 period) { osk_gfx_set_gpu_timing_ex(period, 0); }

void osk_gfx_set_gpu_timing_ex(u32 period, int clean) {
    if (period == g_gfx.gpu_timing_period && (clean != 0) == g_gfx.gpu_timing_clean) return;
    g_gfx.gpu_timing_period = period;
    g_gfx.gpu_timing_clean = clean != 0;
    GFX_LOGI("gpu timing: %s (period %u frames%s)", period ? "sampled" : "off", period,
             clean ? ", display queue drained" : "");
}

void osk_gfx_set_vblank_interval(u32 vblanks) {
    if (g_gfx.cfg.vblank_interval == vblanks) return;
    g_gfx.cfg.vblank_interval = vblanks;
    GFX_LOGI("vblank interval %u", vblanks);
}
