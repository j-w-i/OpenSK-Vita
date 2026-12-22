/* Frame sequences (gfx/gfx_bench.h): every frame of a stretch, shrunk by the GPU into memory while the game runs at full
 * speed, written to the card afterwards. A flicker lives between two frames: single pictures miss it, and pictures written
 * one by one (route_shots.txt) stall the game, which makes the governor and the lamp cap behave as in no real scene.
 *
 * Two box reductions 2:1 by the transfer unit (div 2: 480 x 272, 510 KB a frame; div 4: 240 x 136, 128 KB). */
#include <stdatomic.h>
#include <string.h>

#include <psp2/io/fcntl.h>
#include <psp2/kernel/sysmem.h>

#include "gfx/gfx_bench.h"
#include "gfx_internal.h"

#define SEQ_HALF_W (GFX_W / 2u)
#define SEQ_HALF_H (GFX_H / 2u)

static struct {
    SceUID uid;
    u8 *mem;       /* the frames, then one half-size picture (div 4) */
    u32 cap, div, w, h, bytes;
    atomic_uint n; /* frames taken */
    atomic_int on;
    u32 frame[1024]; /* gfx frame number of each */
} S = {.uid = -1};

int gfx_seq_init(u32 frames, u32 div) {
    if (S.mem || !frames) return -1;
    S.div = div == 2u ? 2u : 4u;
    S.w = GFX_W / S.div;
    S.h = GFX_H / S.div;
    S.bytes = S.w * S.h * 4u;
    if (frames > 1024u) frames = 1024u;
    for (; frames >= 16u; frames = frames * 3u / 4u) {
        const u32 size = OSK_ALIGN_UP(frames * S.bytes + (S.div == 4u ? SEQ_HALF_W * SEQ_HALF_H * 4u : 0u), 1u << 20);
        S.uid = sceKernelAllocMemBlock("osk_seq", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, size, NULL);
        if (S.uid < 0) continue;
        void *p = NULL;
        sceKernelGetMemBlockBase(S.uid, &p);
        if (sceGxmMapMemory(p, size, SCE_GXM_MEMORY_ATTRIB_READ | SCE_GXM_MEMORY_ATTRIB_WRITE) >= 0) {
            S.mem = (u8 *)p;
            S.cap = frames;
            GFX_LOGI("seq: room for %u frames of %u x %u", (unsigned)frames, (unsigned)S.w, (unsigned)S.h);
            return (int)frames;
        }
        sceKernelFreeMemBlock(S.uid);
        S.uid = -1;
    }
    GFX_LOGE("seq: no memory");
    return -1;
}

void gfx_seq_record(int on) { atomic_store(&S.on, on && S.mem); }
u32 gfx_seq_count(void) { return atomic_load(&S.n); }

/* After sceGxmEndScene, on the thread that submits: the copy waits for the picture by its sync object. */
void gfx_seq_grab(void) {
    if (!atomic_load_explicit(&S.on, memory_order_relaxed)) return;
    const u32 i = atomic_load(&S.n), b = g_gfx.back;
    if (i >= S.cap || g_gfx.disp_w[b] != GFX_W || g_gfx.disp_h[b] != GFX_H) return;
    u8 *dst = S.mem + (size_t)i * S.bytes, *half = S.div == 4u ? S.mem + (size_t)S.cap * S.bytes : dst;
    int err = sceGxmTransferDownscale(SCE_GXM_TRANSFER_FORMAT_U8U8U8U8_ABGR, g_gfx.disp_mem[b].ptr, 0, 0, GFX_W, GFX_H,
                                      (int)(g_gfx.disp_stride[b] * 4u), SCE_GXM_TRANSFER_FORMAT_U8U8U8U8_ABGR, half, 0, 0,
                                      (int)(SEQ_HALF_W * 4u), g_gfx.disp_sync[b], SCE_GXM_TRANSFER_FRAGMENT_SYNC, NULL);
    if (err >= 0 && S.div == 4u)
        err = sceGxmTransferDownscale(SCE_GXM_TRANSFER_FORMAT_U8U8U8U8_ABGR, half, 0, 0, SEQ_HALF_W, SEQ_HALF_H,
                                      (int)(SEQ_HALF_W * 4u), SCE_GXM_TRANSFER_FORMAT_U8U8U8U8_ABGR, dst, 0, 0, (int)(S.w * 4u),
                                      NULL, 0, NULL);
    if (err < 0) {
        GFX_LOGE("seq: transfer 0x%08X", (unsigned)err);
        atomic_store(&S.on, 0);
        return;
    }
    S.frame[i] = g_gfx.frame;
    atomic_store(&S.n, i + 1u);
}

/* "OSKSEQ1\0", w, h, frames, div; the frames' numbers; the frames (RGBA, top row first). Starts over afterwards. */
int gfx_seq_write(const char *path) {
    atomic_store(&S.on, 0);
    osk_gfx_rt_sync();
    osk_gfx_wait_frame(g_gfx.frame - 1u);
    sceGxmTransferFinish();
    const u32 n = atomic_load(&S.n);
    if (!n) return -1;
    SceUID fd = sceIoOpen(path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    if (fd < 0) return -1;
    const u32 hdr[4] = {S.w, S.h, n, S.div};
    int ok = sceIoWrite(fd, "OSKSEQ1", 8) == 8 && sceIoWrite(fd, hdr, sizeof hdr) == (int)sizeof hdr &&
             sceIoWrite(fd, S.frame, n * 4u) == (int)(n * 4u);
    for (u32 at = 0, all = n * S.bytes; ok && at < all;) {
        const u32 k = all - at < (1u << 20) ? all - at : (1u << 20);
        ok = sceIoWrite(fd, S.mem + at, k) == (int)k;
        at += k;
    }
    sceIoClose(fd);
    atomic_store(&S.n, 0);
    return ok ? (int)n : -1;
}
