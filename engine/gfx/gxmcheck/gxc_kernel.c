/* gxmcheck: the few system calls the renderer makes besides SceGxm and memory blocks: time, the display, its switch files. */
#include "gxc_internal.h"

#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <stdarg.h>
#include <stdatomic.h>

/* A clock of its own: a microsecond for every look at it, and the display's refreshes. Runs then repeat exactly, and a
 * loaded computer does not look like a slow Vita to the renderer's governor. */
static atomic_ullong s_time;
static u32 s_vcount;
#define VBLANK_US 16683ull

SceUInt64 sceKernelGetProcessTimeWide(void) { return atomic_fetch_add_explicit(&s_time, 1, memory_order_relaxed) + 1u; }

int sceDisplaySetFrameBuf(const SceDisplayFrameBuf *fb, SceDisplaySetBufSync sync) {
    (void)sync;
    if (!fb) return 0;
    const GxcAlloc *a = gxc_find_alloc(fb->base);
    if (!a || (u32)(fb->base ? a->ptr + a->size - (u8 *)fb->base : 0) < fb->pitch * fb->height * 4u)
        GXC_FAULT(SURFACE, 1, "the display is given %ux%u (pitch %u) at %p, which is not a whole picture in GPU memory", fb->width, fb->height,
                  fb->pitch, fb->base);
    if (fb->pitch < fb->width || (fb->pitch & 63u))
        GXC_FAULT(SURFACE, 2, "the display is given a pitch of %u for a width of %u (a multiple of 64 is needed)", fb->pitch, fb->width);
    return 0;
}
int sceDisplayWaitSetFrameBufMulti(unsigned int n) {
    s_vcount += n ? n : 1u;
    const u64 t = atomic_load(&s_time), at = (u64)s_vcount * VBLANK_US;
    if (at > t) atomic_store(&s_time, at);
    else s_vcount = (u32)(t / VBLANK_US);
    return 0;
}
int sceDisplayGetVcount(void) { return (int)s_vcount; }

int sceKernelGetThreadId(void) {
    static atomic_int next = 0x40020000;
    static _Thread_local int id;
    if (!id) id = atomic_fetch_add(&next, 1) + 1;
    return id;
}

int sceClibPrintf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    const int n = vprintf(fmt, ap);
    va_end(ap);
    return n;
}

int sceKernelGetFreeMemorySize(SceKernelFreeMemorySizeInfo *info) {
    info->size_cdram = (int)(gxc_free_kb(GXC_MEM_CDRAM) << 10);
    info->size_user = (int)(gxc_free_kb(GXC_MEM_MAIN) << 10);
    info->size_phycont = (int)(gxc_free_kb(GXC_MEM_PHYCONT) << 10);
    return 0;
}

/* ---- files: ux0:data/opensk/NAME is NAME in GxcOptions.files, everything else is absent. Nothing is written. ---------- */
#define NO_FILE ((int)0x80010002)
static FILE *s_file[16];

static FILE *file_open(const char *path) {
    static const char k_root[] = "ux0:data/opensk/";
    if (!gxc_opt.files || strncmp(path, k_root, sizeof k_root - 1u)) return NULL;
    char p[512];
    snprintf(p, sizeof p, "%s/%s", gxc_opt.files, path + sizeof k_root - 1u);
    return fopen(p, "rb");
}
SceUID sceIoOpen(const char *path, int flags, SceMode mode) {
    (void)mode;
    if (flags & SCE_O_WRONLY) return NO_FILE;
    for (int i = 0; i < 16; i++)
        if (!s_file[i]) return (s_file[i] = file_open(path)) ? i + 1 : NO_FILE;
    return NO_FILE;
}
int sceIoClose(SceUID fd) {
    if (fd < 1 || fd > 16 || !s_file[fd - 1]) return NO_FILE;
    fclose(s_file[fd - 1]);
    s_file[fd - 1] = NULL;
    return 0;
}
SceSSize sceIoRead(SceUID fd, void *buf, SceSize n) {
    return fd < 1 || fd > 16 || !s_file[fd - 1] ? NO_FILE : (SceSSize)fread(buf, 1, n, s_file[fd - 1]);
}
SceSSize sceIoWrite(SceUID fd, const void *buf, SceSize n) {
    (void)fd, (void)buf, (void)n;
    return NO_FILE;
}
int sceIoGetstat(const char *path, SceIoStat *st) {
    FILE *f = file_open(path);
    if (!f) return NO_FILE;
    memset(st, 0, sizeof *st);
    fseek(f, 0, SEEK_END);
    st->st_size = ftell(f);
    fclose(f);
    return 0;
}

void gxc_kernel_reset(void) {
    atomic_store(&s_time, 1000000u);
    s_vcount = 0;
    for (int i = 0; i < 16; i++)
        if (s_file[i]) fclose(s_file[i]), s_file[i] = NULL;
}
