#include "app/vita/trophies.h"

#include <psp2/apputil.h>
#include <psp2/common_dialog.h>
#include <psp2/sysmodule.h>
#include <psp2/system_param.h>
#include <stdatomic.h>
#include <string.h>

#include "core/log.h"
#include "gfx/gfx.h"
#include "platform/thread.h"

/* (VitaSDK has the library but no header) */
typedef struct { char data[9], term; u8 num, pad; } NpCommId;
typedef struct { u32 bits[4]; } TrophyFlags;
typedef struct { int sdk_version; SceCommonDialogParam common; int context, options; u8 reserved[128]; } TrophySetupParam;
int sceNpTrophyInit(void *opt);
int sceNpTrophyTerm(void);
int sceNpTrophyCreateContext(int *context, const NpCommId *id, const void *signature, unsigned long long options);
int sceNpTrophyCreateHandle(int *handle);
int sceNpTrophyDestroyHandle(int handle);
int sceNpTrophyUnlockTrophy(int context, int handle, int id, int *platinum);
int sceNpTrophyGetTrophyUnlockState(int context, int handle, TrophyFlags *flags, u32 *count);
int sceNpTrophySetupDialogInit(const TrophySetupParam *param);
int sceNpTrophySetupDialogGetStatus(void);
int sceNpTrophySetupDialogTerm(void);

static const NpCommId k_id = {{'O', 'S', 'K', 'V', '0', '0', '0', '0', '1'}, 0, 0, 0};
static const u8 k_signature[160] = {0xb9, 0xdd, 0xe1, 0x3b, 0x01, 0x00}; /* (with NoTrpDrm only its head is read) */

static struct {
    int context;
    atomic_int on;       /* the set is there, the thread runs */
    OskSemaphore go;
    _Atomic u32 want[4]; /* asked for */
    _Atomic u32 have[4]; /* the system has it */
} T;

static int teller(void *arg) {
    (void)arg;
    for (;;) {
        osk_sem_wait(&T.go);
        for (u32 id = 0; id < 128u; id++) {
            const u32 bit = 1u << (id & 31u), w = id >> 5;
            if (!(atomic_load(&T.want[w]) & bit) || (atomic_load(&T.have[w]) & bit)) continue;
            int handle = -1, platinum = -1, r = sceNpTrophyCreateHandle(&handle);
            if (r >= 0) {
                r = sceNpTrophyUnlockTrophy(T.context, handle, (int)id, &platinum);
                sceNpTrophyDestroyHandle(handle);
            }
            atomic_fetch_or(&T.have[w], bit); /* (refused as well: asked again after the next load of a save) */
            if (r < 0) OSK_LOGW("trophies: %u refused (%08x)", (unsigned)id, (unsigned)r);
            else OSK_LOGI("trophies: %u unlocked%s", (unsigned)id, platinum >= 0 ? ", and the platinum" : "");
        }
    }
    return 0;
}

static void off(const char *what, int r) {
    OSK_LOGW("trophies: none (%s: %08x); they need the plugin NoTrpDrm", what, (unsigned)r);
    sceNpTrophyTerm();
    sceSysmoduleUnloadModule(SCE_SYSMODULE_NP_TROPHY);
}

/* the set is installed: what has the player already? */
static void ready(void) {
    TrophyFlags f;
    u32 count = 0;
    memset(&f, 0, sizeof f);
    int handle = -1, r = sceNpTrophyCreateHandle(&handle);
    if (r >= 0) {
        r = sceNpTrophyGetTrophyUnlockState(T.context, handle, &f, &count);
        sceNpTrophyDestroyHandle(handle);
    }
    if (r < 0) {
        off("state", r);
        return;
    }
    u32 n = 0;
    for (u32 i = 0; i < 4; i++) atomic_store(&T.have[i], f.bits[i]), n += (u32)__builtin_popcount(f.bits[i]);
    osk_sem_init(&T.go, 1); /* (what was asked for meanwhile) */
    if (!osk_thread_create("trophies", teller, NULL, OSK_PRIO_LOW, OSK_CORE_ANY, 0)) {
        off("thread", -1);
        return;
    }
    atomic_store(&T.on, 1);
    OSK_LOGI("trophies: %u in the set, %u unlocked", (unsigned)count, (unsigned)n);
}

/* osk_gfx_over_picture: the dialog, until the system is done */
static void dialog(const OskGfxPicture *p) {
    if (sceNpTrophySetupDialogGetStatus() == SCE_COMMON_DIALOG_STATUS_RUNNING) {
        SceCommonDialogUpdateParam u;
        memset(&u, 0, sizeof u);
        u.renderTarget.colorSurfaceData = p->pixels;
        u.renderTarget.surfaceType = SCE_GXM_COLOR_SURFACE_LINEAR;
        u.renderTarget.colorFormat = SCE_GXM_COLOR_FORMAT_A8B8G8R8;
        u.renderTarget.width = p->width;
        u.renderTarget.height = p->height;
        u.renderTarget.strideInPixels = p->stride;
        u.displaySyncObject = (SceGxmSyncObject *)p->sync;
        sceCommonDialogUpdate(&u);
        return;
    }
    osk_gfx_over_picture(NULL);
    sceNpTrophySetupDialogTerm();
    ready();
}

void osk_trophies_start(void) {
    int r = sceSysmoduleLoadModule(SCE_SYSMODULE_NP_TROPHY);
    if (r < 0) {
        OSK_LOGW("trophies: none (module: %08x)", (unsigned)r);
        return;
    }
    if ((r = sceNpTrophyInit(NULL)) < 0 || (r = sceNpTrophyCreateContext(&T.context, &k_id, k_signature, 0)) < 0) {
        off("context", r);
        return;
    }
    SceAppUtilInitParam ip;
    SceAppUtilBootParam bp;
    SceCommonDialogConfigParam cfg;
    memset(&ip, 0, sizeof ip);
    memset(&bp, 0, sizeof bp);
    sceAppUtilInit(&ip, &bp);
    sceCommonDialogConfigParamInit(&cfg); /* (the dialog in the Vita's language) */
    int v;
    if (sceAppUtilSystemParamGetInt(SCE_SYSTEM_PARAM_ID_LANG, &v) >= 0) cfg.language = (SceSystemParamLang)v;
    if (sceAppUtilSystemParamGetInt(SCE_SYSTEM_PARAM_ID_ENTER_BUTTON, &v) >= 0) cfg.enterButtonAssign = (SceSystemParamEnterButtonAssign)v;
    sceCommonDialogSetConfigParam(&cfg);
    TrophySetupParam p;
    memset(&p, 0, sizeof p);
    _sceCommonDialogSetMagicNumber(&p.common);
    p.sdk_version = PSP2_SDK_VERSION;
    p.context = T.context;
    if ((r = sceNpTrophySetupDialogInit(&p)) < 0) {
        off("dialog", r);
        return;
    }
    osk_gfx_over_picture(dialog);
}

void osk_trophies_unlock(u32 id) {
    if (!id || id >= 128u) return; /* (the platinum is the system's) */
    const u32 bit = 1u << (id & 31u);
    if ((atomic_fetch_or(&T.want[id >> 5], bit) | atomic_load(&T.have[id >> 5])) & bit) return;
    if (atomic_load(&T.on)) osk_sem_signal(&T.go, 1);
}
