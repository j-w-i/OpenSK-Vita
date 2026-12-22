/* When the game saves by itself, the quick save, and what both say. The front end (main_vita.c, the tests' harness) owns
 * the frame: it calls osk_app_saves_frame once a frame and hands every finished write to osk_app_saves_written. The
 * rules for each kind of autosave are in save/save.h; osk_app_saves_now is for those made before something happens. */
#ifndef OSK_APP_SAVES_H
#define OSK_APP_SAVES_H

#include "app/app.h"
#include "save/save.h"
#include "ui/ui.h"

#ifdef __cplusplus
extern "C" {
#endif

/* img: where a save is put together, `cap` bytes, also used by the caller between frames. extra: more chunks (the map). */
void osk_app_saves_init(u8 *img, u32 cap, OskAppSaveExtraFn extra, void *user);

typedef struct OskAppSavesFrame {
    const OskUiContext *ctx;
    f32 real_s;       /* since the last frame, loading screens and all: Skyrim's autosave clock never stops */
    int transition;   /* OskAppFrame.transition */
    int reading;      /* a save is being loaded */
    int off;          /* no game to save: the title screen, a benchmark, a capture */
} OskAppSavesFrame;
void osk_app_saves_frame(const OskAppSavesFrame *f);

/* 1 = it is being written, 0 = the card is still busy (nothing was said: ask again), -1 = it cannot be saved (the
 * player was told why). */
int osk_app_saves_make(int slot, const OskUiContext *c);
/* The quick save: says so at once, saves as soon as the quests still starting are done. */
void osk_app_saves_quick(void);
/* An autosave made this moment, before the player leaves (OSK_AUTOSAVE_TRAVEL): 1 = made, or turned off in the
 * settings; 0 = not possible now. */
int osk_app_saves_now(OskAutosaveReason why);
void osk_app_saves_written(const OskSaveIoResult *r);
int osk_app_saves_busy(void);            /* one is being written */
int osk_app_saves_allowed(void);         /* 0: the dead, and where a script forbids it (Game.SetInChargen) */
void osk_app_saves_index(u32 highest);   /* save numbers go on above this one */

#ifdef __cplusplus
}
#endif
#endif
