/* The film before the title (boot_film.h), played with the system's sceAvPlayer. Two threads: one asks for the pictures,
 * makes them RGB and puts them on the screen, the other passes the sound on. No SceGxm: the renderer is still starting. */
#include "app/vita/boot_film.h"

#include "app/film_picture.h"
#include "core/log.h"
#include "core/profile.h"
#include "platform/thread.h"

#include <psp2/audioout.h>
#include <psp2/avplayer.h>
#include <psp2/ctrl.h>
#include <psp2/display.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/sysmodule.h>
#ifndef __APPLE__ /* (the test builds this file on the computer) */
#include <malloc.h>
#endif
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#ifndef BOOT_FILM_START_MS
#define BOOT_FILM_START_MS 4000u /* the first picture is there by then, or there is no film */
#define BOOT_FILM_STILL_MS 3000u /* a film that shows nothing new for so long is over */
#define BOOT_FILM_HUNG_MS 5000u  /* the player itself does not come back: the game goes on without it */
#endif

#define SCREEN_W 960u
#define SCREEN_H 544u
#define SCREEN_BYTES (SCREEN_W * SCREEN_H * 4u)
#define CDRAM_STEP (256u << 10)
#define PHYCONT_STEP (1024u << 10)
/* MEASURED on the Vita, a film of 960x544: the player asks for two pictures in one piece (1.5 MB), then for the decoder's
 * memory (11 MB, on a megabyte). SceGxm wants 16 of the 112 MB of video memory and the renderer's pool 80, so the screens
 * (4 MB) and the decoder go there and the pictures into contiguous main memory, of whose 26 MB the shadow maps leave 4. */
#define GXM_BYTES (16u << 20)
#define POOL_BYTES (80u << 20)
#define CDRAM_MOST (15u << 20)
#define PHYCONT_MOST (3u << 20)
#define BUTTONS (SCE_CTRL_CROSS | SCE_CTRL_CIRCLE | SCE_CTRL_SQUARE | SCE_CTRL_TRIANGLE | SCE_CTRL_START | SCE_CTRL_SELECT)

enum { STARTING, PLAYING, OVER };

static struct {
    SceAvPlayerHandle av;
    OskThread *thread;
    atomic_int state, stop, refused;
    atomic_uint beat; /* counts up while the player answers */
    u32 *screen[2];
    struct { SceUID uid; void *base; u32 bytes; int cdram; } block[24];
    u32 blocks, cdram, phycont, pictures;
    OskMutex lock;
} F;

/* ---- memory ------------------------------------------------------------------------------------------------------ */

static void *block_get(const char *name, u32 bytes, u32 align, int cdram) {
    const u32 step = cdram ? (align > CDRAM_STEP ? align : CDRAM_STEP) : PHYCONT_STEP;
    u32 *held = cdram ? &F.cdram : &F.phycont;
    bytes = OSK_ALIGN_UP(bytes, step);
    if (F.blocks == OSK_ARRAY_COUNT(F.block) || *held + bytes > (cdram ? CDRAM_MOST : PHYCONT_MOST)) return NULL;
    const SceKernelMemBlockType type = cdram ? SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW : SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_PHYCONT_NC_RW;
    SceKernelAllocMemBlockOpt opt;
    memset(&opt, 0, sizeof opt);
    opt.size = sizeof opt;
    opt.attr = SCE_KERNEL_ALLOC_MEMBLOCK_ATTR_HAS_ALIGNMENT;
    opt.alignment = align;
    SceUID uid = sceKernelAllocMemBlock(name, type, bytes, align > (cdram ? CDRAM_STEP : PHYCONT_STEP) ? &opt : NULL);
    if (uid < 0 && align > CDRAM_STEP) uid = sceKernelAllocMemBlock(name, type, bytes, NULL); /* may lie right by itself */
    void *base = NULL;
    if (uid < 0 || sceKernelGetMemBlockBase(uid, &base) < 0 || !base || ((uintptr_t)base & (align - 1u))) {
        OSK_LOGW("film: no %u KB of %s memory (0x%08x)", (unsigned)(bytes >> 10), cdram ? "video" : "contiguous", (unsigned)uid);
        if (uid >= 0) sceKernelFreeMemBlock(uid);
        return NULL;
    }
    F.block[F.blocks].uid = uid;
    F.block[F.blocks].base = base;
    F.block[F.blocks].bytes = bytes;
    F.block[F.blocks++].cdram = cdram;
    *held += bytes;
    return base;
}

/* The decoder wants whole blocks of its own (a piece of a larger one gives no pictures), so none of the renderer's pools. */
static void *frame_get(void *arg, u32 align, u32 bytes) {
    (void)arg;
    if (!align || (align & (align - 1u))) align = 1u;
    osk_mutex_lock(&F.lock);
    void *p = block_get("osk_film", bytes, align, 0);
    if (!p) p = block_get("osk_film", bytes, align, 1);
    if (!p) atomic_store(&F.refused, 1);
    osk_mutex_unlock(&F.lock);
    OSK_LOGI("film: %u KB for the decoder, aligned to %u bytes: %s", (unsigned)(bytes >> 10), (unsigned)align,
             !p ? "REFUSED" : F.block[F.blocks - 1u].cdram ? "video memory" : "contiguous memory");
    return p;
}
static void frame_free(void *arg, void *p) { (void)arg, (void)p; } /* osk_boot_film_free, when the renderer is ready for it */
static void *heap_get(void *arg, u32 align, u32 bytes) { (void)arg; return memalign(align < 16u ? 16u : align, bytes); }
static void heap_free(void *arg, void *p) { (void)arg; free(p); }

/* Do the renderer's two pieces still fit beside it? With a smaller pool it would make do for the whole game. */
static int renderer_fits(void) {
    const u32 want[2] = {POOL_BYTES, GXM_BYTES};
    SceUID uid[2];
    int ok = 1;
    for (int i = 0; i < 2; i++) ok &= (uid[i] = sceKernelAllocMemBlock("osk_film_try", SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, want[i], NULL)) >= 0;
    for (int i = 0; i < 2; i++)
        if (uid[i] >= 0) sceKernelFreeMemBlock(uid[i]);
    if (!ok) OSK_LOGW("film: the renderer's video memory does not fit beside it (0x%08x, 0x%08x)", (unsigned)uid[0], (unsigned)uid[1]);
    return ok;
}

void osk_boot_film_free(void) {
    if (atomic_load(&F.state) != OVER) return; /* the player hangs: what it holds stays where it is */
    for (u32 i = 0; i < F.blocks; i++) sceKernelFreeMemBlock(F.block[i].uid);
    F.blocks = F.cdram = F.phycont = 0;
}

/* ---- picture ----------------------------------------------------------------------------------------------------- */

static void show(const u32 *pixels) {
    SceDisplayFrameBuf fb;
    memset(&fb, 0, sizeof fb);
    fb.size = sizeof fb;
    fb.base = (void *)pixels;
    fb.pitch = fb.width = SCREEN_W;
    fb.height = SCREEN_H;
    fb.pixelformat = SCE_DISPLAY_PIXELFORMAT_A8B8G8R8;
    sceDisplaySetFrameBuf(&fb, SCE_DISPLAY_SETBUF_NEXTFRAME);
    sceDisplayWaitSetFrameBufMulti(1); /* the other one is off the screen after this */
}

static u32 buttons(void) {
    SceCtrlData pad;
    memset(&pad, 0, sizeof pad);
    if (sceCtrlPeekBufferPositiveExt2(0, &pad, 1) < 0 && sceCtrlPeekBufferPositiveExt2(1, &pad, 1) < 0 &&
        sceCtrlPeekBufferPositive(0, &pad, 1) < 0)
        return 0;
    return pad.buttons & BUTTONS;
}

/* ---- sound ------------------------------------------------------------------------------------------------------- */

static int sound_main(void *arg) {
    static s16 s_buf[3][2048 * 2]; /* the one that plays, the one that waits, the one being filled */
    int port = -1, tried = 0, k = 0;
    u32 grain = 0;
    (void)arg;
    while (!atomic_load(&F.stop)) {
        SceAvPlayerFrameInfo f;
        memset(&f, 0, sizeof f);
        if (!sceAvPlayerGetAudioData(F.av, &f) || !f.pData) {
            osk_thread_sleep_us(2000);
            continue;
        }
        const u32 ch = f.details.audio.channelCount == 1 ? 1u : 2u, rate = f.details.audio.sampleRate, n = f.details.audio.size / (2u * ch);
        if (!tried) { /* not the MAIN port, that one is the game's: it runs at 48 kHz only */
            tried = 1;
            grain = n;
            port = n && n <= 2048u ? sceAudioOutOpenPort(SCE_AUDIO_OUT_PORT_TYPE_BGM, (int)n, (int)rate, ch == 1u ? SCE_AUDIO_OUT_MODE_MONO : SCE_AUDIO_OUT_MODE_STEREO) : -1;
            OSK_LOGI("film: sound %u Hz, %u channels, %u at a time, port 0x%08x", (unsigned)rate, (unsigned)ch, (unsigned)n, (unsigned)port);
        }
        if (port < 0 || n != grain) { /* the pictures follow the sound: its time passes all the same */
            osk_thread_sleep_us(rate ? (u32)((u64)n * 1000000u / rate) : 10000u);
            continue;
        }
        memcpy(s_buf[k], f.pData, n * 2u * ch);
        sceAudioOutOutput(port, s_buf[k]);
        k = (k + 1) % 3;
    }
    if (port >= 0) sceAudioOutReleasePort(port);
    return 0;
}

/* ---- the film ---------------------------------------------------------------------------------------------------- */

static int film_main(void *arg) {
    OskThread *sound = osk_thread_create("osk_film_snd", sound_main, NULL, OSK_PRIO_HIGH, OSK_CORE_ANY, 0);
    const u64 t0 = osk_time_us();
    u64 last = t0, work = 0;
    u32 down = buttons(), back = 0;
    const char *why = "stopped";
    (void)arg;
    while (!atomic_load(&F.stop)) {
        SceAvPlayerFrameInfo f;
        memset(&f, 0, sizeof f);
        const int got = sceAvPlayerGetVideoData(F.av, &f) && f.pData;
        const u64 now = osk_time_us();
        atomic_fetch_add(&F.beat, 1);
        if (got) {
            const u32 w = f.details.video.width, h = f.details.video.height;
            if (!w || !h || w > SCREEN_W || h > SCREEN_H || (w & 63u) || (h & 15u)) {
                OSK_LOGW("film: %ux%u, but 960x544 is wanted (README.md)", (unsigned)w, (unsigned)h);
                why = "wrong size";
                break;
            }
            if (!F.pictures && !renderer_fits()) { /* the decoder has all its memory now, and nothing is on the screen yet */
                why = "no room";
                break;
            }
            film_picture(f.pData, w, h, F.screen[back] + (SCREEN_H - h) / 2u * SCREEN_W + (SCREEN_W - w) / 2u, SCREEN_W);
            work += osk_time_us() - now;
            show(F.screen[back]);
            back ^= 1u;
            last = now;
            if (!F.pictures++) {
                OSK_LOGI("film: first picture, %ux%u, after %u ms", (unsigned)w, (unsigned)h, (unsigned)((now - t0) / 1000u));
                atomic_store(&F.state, PLAYING);
            }
        } else if (F.pictures && !sceAvPlayerIsActive(F.av)) {
            why = "at its end";
            break;
        } else if (atomic_load(&F.refused) && now - t0 > 300000u) { /* the player says nothing about it */
            why = "no memory";
            break;
        } else if (now - last > (F.pictures ? BOOT_FILM_STILL_MS : BOOT_FILM_START_MS) * 1000ull) {
            why = "stands still";
            break;
        }
        const u32 b = buttons();
        if (b & ~down) {
            why = "button";
            break;
        }
        down = b;
        osk_thread_sleep_us(3000);
    }
    if (F.pictures) { /* black until the title is there */
        memset(F.screen[back], 0, SCREEN_BYTES);
        show(F.screen[back]);
    }
    atomic_store(&F.stop, 1);
    osk_thread_join(sound);
    sceAvPlayerStop(F.av);
    sceAvPlayerClose(F.av); /* the module stays: its threads may still be on their way out */
    OSK_LOGI("film: over (%s) after %u ms, %u pictures, %u us of work each", why, (unsigned)((osk_time_us() - t0) / 1000u), (unsigned)F.pictures,
             (unsigned)(F.pictures ? work / F.pictures : 0u));
    atomic_store(&F.state, OVER);
    return 0;
}

static void player_event(void *arg, int32_t id, int32_t source, void *data) {
    (void)arg, (void)source, (void)data;
    OSK_LOGI("film: event 0x%x", (unsigned)id); /* 1 stopped, 2 ready, 3 playing, 0x20 a warning */
}

static int player_open(const char *path) {
    int rc = sceSysmoduleLoadModule(SCE_SYSMODULE_AVPLAYER);
    if (rc < 0) {
        OSK_LOGW("film: the system's player does not load (0x%08x)", (unsigned)rc);
        return 0;
    }
    SceAvPlayerInitData d;
    memset(&d, 0, sizeof d);
    d.memoryReplacement.allocate = heap_get;
    d.memoryReplacement.deallocate = heap_free;
    d.memoryReplacement.allocateTexture = frame_get;
    d.memoryReplacement.deallocateTexture = frame_free;
    d.eventReplacement.eventCallback = player_event;
    d.basePriority = 0x80; /* before the game's threads (0xA0), which load meanwhile */
    d.numOutputVideoFrameBuffers = 2;
    d.autoStart = SCE_TRUE;
    F.av = sceAvPlayerInit(&d);
    if (!F.av || ((u32)F.av >> 16) == 0x806Au) { /* the handle is an address: a negative one is no error */
        OSK_LOGW("film: sceAvPlayerInit 0x%08x", (unsigned)F.av);
        sceSysmoduleUnloadModule(SCE_SYSMODULE_AVPLAYER);
        return 0;
    }
    if ((rc = sceAvPlayerAddSource(F.av, path)) >= 0 &&
        (F.thread = osk_thread_create("osk_film", film_main, NULL, OSK_PRIO_HIGH, OSK_CORE_1 | OSK_CORE_2, 0)))
        return 1;
    OSK_LOGW("film: %s does not open (0x%08x)", path, (unsigned)rc);
    sceAvPlayerClose(F.av);
    sceSysmoduleUnloadModule(SCE_SYSMODULE_AVPLAYER);
    return 0;
}

u32 osk_boot_film_start(const char *path) {
    SceIoStat st;
    if (sceIoGetstat(path, &st) < 0) return 0;
    memset(&F, 0, sizeof F);
    osk_mutex_init(&F.lock);
    u32 *screen = (u32 *)block_get("osk_film_screen", 2u * SCREEN_BYTES, CDRAM_STEP, 1);
    if (!screen) return 0;
    F.screen[0] = screen;
    F.screen[1] = screen + SCREEN_W * SCREEN_H;
    memset(screen, 0, 2u * SCREEN_BYTES);
    if (!player_open(path)) {
        atomic_store(&F.state, OVER);
        osk_boot_film_free();
        return 0;
    }
    /* The decoder takes its memory on its way to the first picture. The renderer's pool, one piece of 80 MB, comes after
     * that, and what is free at the end is one piece again. */
    for (u32 ms = 0; ms < BOOT_FILM_START_MS && atomic_load(&F.state) == STARTING; ms += 5u) osk_thread_sleep_us(5000);
    if (atomic_load(&F.state) == STARTING) osk_boot_film_wait(1);
    if (atomic_load(&F.state) == OVER && !F.pictures) osk_boot_film_free(); /* nothing of it is on the screen */
    OSK_LOGI("film: holds %u KB of video memory, %u KB of contiguous memory", (unsigned)(F.cdram >> 10), (unsigned)(F.phycont >> 10));
    return F.cdram;
}

void osk_boot_film_wait(int now) {
    if (!F.thread) return;
    if (now) atomic_store(&F.stop, 1);
    u32 beat = atomic_load(&F.beat), still = 0;
    while (atomic_load(&F.state) != OVER) {
        osk_thread_sleep_us(5000);
        const u32 b = atomic_load(&F.beat);
        still = b == beat ? still + 5u : 0u;
        beat = b;
        if (still > BOOT_FILM_HUNG_MS) {
            OSK_LOGE("film: the system's player does not answer, the game goes on without it");
            atomic_store(&F.stop, 1);
            F.thread = NULL;
            return;
        }
    }
    osk_thread_join(F.thread);
    F.thread = NULL;
}
