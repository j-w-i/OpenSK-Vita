/* Save file system primitives, Vita (SceIo). sceIoRename does not replace an existing file, so replace() goes by way of a
 * .bak (osk_save_replace_steps). Owner: U1. */
#include "save/save.h"

#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/rtc.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

OskResult osk_savefs_mkdir(const char *path) {
    char p[512];
    snprintf(p, sizeof p, "%s", path);
    size_t n = strlen(p);
    if (n && p[n - 1] == '/') p[n - 1] = 0;
    for (char *s = strchr(p, ':') ? strchr(p, ':') + 2 : p + 1; *s; s++) { /* mkdir -p after "ux0:" */
        if (*s != '/') continue;
        *s = 0;
        sceIoMkdir(p, 0777);
        *s = '/';
    }
    sceIoMkdir(p, 0777);
    SceIoStat st;
    return sceIoGetstat(p, &st) >= 0 ? OSK_OK : OSK_ERR_IO;
}

OskResult osk_savefs_remove(const char *path) {
    SceIoStat st;
    if (sceIoGetstat(path, &st) < 0) return OSK_OK;
    return sceIoRemove(path) >= 0 ? OSK_OK : OSK_ERR_IO;
}

static int fs_exists(const char *path) {
    SceIoStat st;
    return sceIoGetstat(path, &st) >= 0;
}
static OskResult fs_rename(const char *from, const char *to) { return sceIoRename(from, to) >= 0 ? OSK_OK : OSK_ERR_IO; }

OskResult osk_savefs_replace(const char *tmp, const char *dst) {
    static const OskSaveFsOps ops = {fs_exists, fs_rename, osk_savefs_remove};
    const OskResult r = osk_save_replace_steps(&ops, tmp, dst);
    char dev[16];
    const char *colon = strchr(dst, ':');
    if (colon && (size_t)(colon - dst) + 2 <= sizeof dev) { /* the directory too: the player may switch off right away */
        memcpy(dev, dst, (size_t)(colon - dst) + 1);
        dev[colon - dst + 1] = 0;
        sceIoSync(dev, 0);
    }
    return r;
}

#define ERRNO_ENOSPC ((int)0x8001001C)
OskResult osk_savefs_write(const char *path, const void *data, u32 size) {
    SceUID fd = sceIoOpen(path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    if (fd < 0) return (int)fd == ERRNO_ENOSPC ? OSK_ERR_NOMEM : OSK_ERR_IO;
    const u8 *p = (const u8 *)data;
    while (size) {
        int w = sceIoWrite(fd, p, size > (256u << 10) ? (256u << 10) : size);
        if (w <= 0) { /* (a card without room takes a part, then nothing) */
            sceIoClose(fd);
            return w == 0 || w == ERRNO_ENOSPC ? OSK_ERR_NOMEM : OSK_ERR_IO;
        }
        p += w;
        size -= (u32)w;
    }
    const int synced = sceIoSyncByFd(fd, 0);
    return sceIoClose(fd) >= 0 && synced >= 0 ? OSK_OK : OSK_ERR_IO;
}

u64 osk_savefs_now(void) {
    SceDateTime t;
    if (sceRtcGetCurrentClock(&t, 0) < 0) return 0;
    time_t tt = 0;
    if (sceRtcGetTime_t(&t, &tt) < 0) return 0;
    return (u64)tt;
}
