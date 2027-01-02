#include "app/app_saves.h"

#include <stdlib.h>
#include <string.h>

#include "dialogue/dialogue.h"
#include "game/skills.h"
#include "chargen/chargen.h"
#include "core/log.h"
#include "core/profile.h"
#include "quest/quest.h"
#include "ui/ui_data.h"

#define IMG_MAX (32u << 20)
#define WAIT_MAX_S 10.f /* for quests still starting; then their rest is done on the game thread */

static struct {
    u8 *img;
    u32 cap;
    int own;          /* img was made here */
    OskAppSaveExtraFn extra;
    void *user;
    const OskUiContext *ctx;
    u32 index, serialise_us;
    int writing;      /* the slot, -1 none */
    int quick, off, reading;
    f32 held_s;
    int posed;        /* frames since the picture was asked for, 0 = it was not */
} S = {.writing = -1};
static OskAppSavesPicture s_pic;
void osk_app_saves_picture(const OskAppSavesPicture *p) { s_pic = *p; }

void osk_app_saves_init(u8 *img, u32 cap, OskAppSaveExtraFn extra, void *user) {
    if (S.own) free(S.img);
    memset(&S, 0, sizeof S);
    if (!img) img = (u8 *)malloc(cap), S.own = img != NULL;
    S.img = img, S.cap = img ? cap : 0, S.extra = extra, S.user = user;
    S.writing = -1;
    S.off = 1;
}
u8 *osk_app_saves_image(u32 *cap) {
    if (cap) *cap = S.cap;
    return S.img;
}
u32 osk_app_saves_put(const OskSaveMeta *m) {
    for (;;) {
        const u32 n = S.img ? osk_app_save_state(S.img, S.cap, m, S.extra, S.user) : 0;
        if (n || !S.img || S.cap > IMG_MAX / 2u) return n;
        u8 *more = (u8 *)malloc(S.cap * 2u);
        if (!more) return 0;
        if (S.own) free(S.img);
        S.img = more, S.own = 1, S.cap *= 2u;
        OSK_LOGI("save: image buffer %u KB", (unsigned)(S.cap >> 10));
    }
}
int osk_app_saves_busy(void) { return S.writing >= 0; }
void osk_app_saves_index(u32 highest) { if (highest > S.index) S.index = highest; }

int osk_app_saves_allowed(void) {
    int no_save = 0;
    if (osk_quest_app_sys()) (void)osk_quest_in_chargen(osk_quest_app_sys(), &no_save, NULL, NULL);
    return !no_save && !osk_app_player_dead();
}

static void say_failed(OskResult r) { /* NOMEM: the memory card is full */
    if (r == OSK_ERR_NOMEM) osk_app_message(ui_text("sSaveGameOutOfDiskSpace", "Save failed: the memory card is full."));
    else osk_app_message(ui_text("sSaveFailed", "Save failed."));
}

int osk_app_saves_make(int slot, const OskUiContext *c) {
    if (!osk_app_saves_allowed()) {
        if (!osk_save_slot_is_auto(slot)) osk_app_message(ui_text("sCantSaveNow", "You cannot save right now."));
        return -1;
    }
    if (!S.img || osk_save_io_busy()) return 0;
    char label[48];
    osk_ui_location_label(label, sizeof label, c);
    OskSaveMeta m;
    memset(&m, 0, sizeof m);
    m.label = label;
    m.save_index = S.index + 1;
    const OskCgLook *look = osk_app_player_look();
    const OskPlayerSkills *sk = osk_app_player_skills();
    m.name = look && look->name[0] ? look->name : "Prisoner";
    m.race = look && look->race ? look->race : 0x13746u;
    m.level = sk ? sk->level : 1;
    m.flags = slot == OSK_SAVE_SLOT_QUICK ? OSK_SAVEF_QUICK : osk_save_slot_is_auto(slot) ? OSK_SAVEF_AUTO : 0;
    if (s_pic.take) m.picture = s_pic.take(&m.picture_w, &m.picture_h);
    const u64 t0 = osk_time_us();
    const u32 n = osk_app_saves_put(&m);
    S.serialise_us = (u32)(osk_time_us() - t0);
    if (!n) {
        say_failed(OSK_ERR_GENERIC);
        OSK_LOGW("save: the state does not fit");
        return -1;
    }
    const OskResult r = osk_save_io_write(slot, S.img, n);
    if (r == OSK_ERR_BUSY) return 0;
    if (r != OSK_OK) return say_failed(OSK_ERR_GENERIC), -1; /* (NOMEM here: no buffer) */
    S.index = m.save_index;
    S.writing = slot;
    if (osk_save_slot_is_auto(slot)) osk_app_message(ui_text("sAutoSaving", "Autosaving..."));
    return 1;
}

void osk_app_saves_written(const OskSaveIoResult *r) {
    OSK_LOGI("save: slot %d %u bytes: serialise %u us (game thread), write %u us (worker) -> %d", r->slot, r->size,
             S.serialise_us, r->io_us, (int)r->result);
    if (r->result == OSK_OK) osk_save_autosave_note_saved(); /* (Skyrim says nothing when it worked) */
    else say_failed(r->result);
    S.writing = -1;
}

static int can_write(void) { return !S.off && !S.reading && S.writing < 0 && !osk_save_io_busy(); }

void osk_app_saves_quick(void) {
    if (S.quick || S.off) return;
    if (!osk_app_saves_allowed()) {
        osk_app_message(ui_text("sCantSaveNow", "You cannot save right now."));
        return;
    }
    S.quick = 1;
    osk_app_message(ui_text("sQuickSaving", "Quicksaving..."));
}

int osk_app_saves_now(OskAutosaveReason why) {
    int slot = -1;
    if (!can_write() || !S.ctx) return 0;
    if (!osk_app_saves_allowed() || !osk_save_request_autosave(why)) return 1;
    if (!osk_save_take_autosave_request(&slot, &why)) return 0;
    if (osk_app_saves_make(slot, S.ctx) == 1) return 1;
    return 0;
}

void osk_app_saves_frame(const OskAppSavesFrame *f) {
    S.ctx = f->ctx;
    S.off = f->off;
    S.reading = f->reading;
    const int posed = S.posed;
    S.posed = 0;
    const OskUiScreen sc = osk_ui_screen();
    const int menu = !f->off && (sc == OSK_UI_TWEEN || sc == OSK_UI_INVENTORY || sc == OSK_UI_MAGIC || sc == OSK_UI_SKILLS || sc == OSK_UI_MAP);
    const OskAppCombatInfo *ci = osk_app_combat_info();
    osk_save_autosave_set_player((int)ci->in_combat, ci->av_max[0] > 0.f ? ci->av[0] / ci->av_max[0] : 1.f);
    osk_save_autosave_tick(f->real_s, menu);
    if (f->off || f->reading) { S.quick = 0; return; }
    /* a load door's and a journey's while the screen is still black: no hitch to see */
    if (f->transition != OSK_APP_TRANSITION_NONE && f->transition != OSK_APP_TRANSITION_FADE_IN) return;
    if (osk_ui_live()) return; /* the crafting menu is one of those that do not allow it (TESV.exe 0x84eaf0: no kAllowSaving) */
    if (osk_dialogue_active()) return; /* nor in the middle of a conversation: what an answer sets off comes after its last line, and a load does not go on talking */
    const int quick = S.quick && f->transition == OSK_APP_TRANSITION_NONE;
    const int want = can_write() && (quick || osk_save_autosave_waiting());
    /* A save finishes the quests still starting on the game thread first (1.1 s after a load door): it waits for them
     * (they get a loading screen's share of the frame meanwhile). Under a menu nothing starts, and the wait that is
     * being saved before would be over. */
    const int settled = want && (posed || osk_app_save_settled() || osk_app_is_paused() || S.held_s >= WAIT_MAX_S);
    S.held_s = want && !settled ? S.held_s + (f->real_s < 0.1f ? f->real_s : 0.1f) : 0.f;
    if (!settled) return;
    /* Its picture: the next frame's, there two or three frames later. Under a menu it is that of the world behind it, there a
     * moment after the menu opens. */
    if (s_pic.want) {
        u16 w, h;
        const int menu_up = osk_app_is_paused();
        if (posed < 8 && ((!posed && !menu_up) || !s_pic.take(&w, &h))) {
            if (!posed && !menu_up) s_pic.want();
            S.posed = posed + 1;
            return;
        }
    }
    if (quick) {
        if (osk_app_saves_make(OSK_SAVE_SLOT_QUICK, f->ctx)) S.quick = 0;
        return;
    }
    int slot = -1;
    OskAutosaveReason why = OSK_AUTOSAVE_NONE;
    if (osk_save_take_autosave_request(&slot, &why) && !osk_app_saves_make(slot, f->ctx)) (void)osk_save_request_autosave(why);
}
