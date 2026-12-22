/* The sleep / wait menu's movie. */
#include <string.h>

#include "ui/ui_internal.h"
#include "ui/ui_swf_int.h"

#define W ui_swf
#define HOUR_S 0.4f        /* real seconds an hour takes */
#define SLEEP_FADER_S 0.7f /* fSleepFaderTime:Interface (Skyrim EXE default) */

static struct {
    int sleep, left; /* hours still to go */
    int first;
    int fade_phase;  /* 0 idle, 1 fading out, 2 ticking hours, 3 fading in */
    f32 t, fade_t, fade;
} V;

f32 osk_ui_wait_fade(void) { return V.fade; }

static void time_text(void) {
    char b[96];
    swfm_date(b, sizeof b, W.ctx->hour, W.ctx->day);
    char *year = strstr(b, ", 4E");
    if (year) *year = 0;
    SwfVal v = swfm_str(b);
    swfm_call("SleepWaitMenu_mc.SetCurrentTime", 1, &v);
}
static void hours(int n) {
    swf_set(W.p, swf_path(W.p, "SleepWaitMenu_mc.HoursSlider"), "value", swf_num(n));
    swfm_call("SleepWaitMenu_mc.sliderChange", 0, NULL);
}

static void wait_open(void) {
    SwfVal plat[2] = {swf_num(3), swf_bool(0)}, sl = swf_bool(V.sleep);
    V.left = 0;
    V.t = 0.f;
    V.fade_phase = 0;
    V.fade_t = 0.f;
    V.fade = 0.f;
    swfm_call("SleepWaitMenu_mc.InitExtensions", 0, NULL);
    swfm_call("SleepWaitMenu_mc.SetPlatform", 2, plat);
    swfm_call("SleepWaitMenu_mc.SetSleeping", 1, &sl);
    hours(1);
    time_text();
}
static void wait_close(void) {
    V.left = 0;
    V.fade_phase = 0;
    V.fade_t = 0.f;
    V.fade = 0.f;
}
static void wait_request(const char *n, SwfVal id, int argc, const SwfVal *argv) {
    int h = argc > 0 ? (int)swf_tonum(W.p, argv[0]) : 1;
    (void)id;
    if (!strcmp(n, "OK")) {
        V.left = h > 0 ? h : 1;
        V.first = 1;
        V.t = 0.f;
        V.fade_phase = 1;
        V.fade_t = 0.f;
        if (W.out) W.out->ev.action = OSK_UI_ACT_WAIT_BEGIN, W.out->ev.slot = V.sleep;
    } else if (!strcmp(n, "Cancel")) swfm_go(OSK_UI_NONE);
}
static int wait_buttons(u32 pressed) {
    int d = 0;
    if (V.left || V.fade_phase) {
        if (pressed & OSK_BTN_CIRCLE) {
            V.left = 0;
            V.fade_phase = 0;
            V.fade = 0.f;
            swfm_go(OSK_UI_NONE);
        }
        return 1;
    }
    if (pressed & OSK_BTN_LEFT) d = -1;
    if (pressed & OSK_BTN_RIGHT) d = 1;
    if (pressed & OSK_BTN_L) d = -4;
    if (pressed & OSK_BTN_R) d = 4;
    if (d) {
        SwfVal v = swf_num(d);
        swfm_call("SleepWaitMenu_mc.modifySliderValue", 1, &v);
    }
    return d != 0;
}
static void wait_tick(f32 dt) {
    if (V.fade_phase == 1) {
        V.fade_t += dt;
        V.fade = V.fade_t < SLEEP_FADER_S ? V.fade_t / SLEEP_FADER_S : 1.f;
        if (V.fade_t >= SLEEP_FADER_S) V.fade_phase = 2, V.t = 0.f;
        time_text();
        return;
    }
    if (V.fade_phase == 3) {
        V.fade_t += dt;
        V.fade = V.fade_t < SLEEP_FADER_S ? 1.f - V.fade_t / SLEEP_FADER_S : 0.f;
        if (V.fade_t >= SLEEP_FADER_S) {
            V.fade_phase = 0;
            V.fade = 0.f;
            swfm_go(OSK_UI_NONE);
        }
        time_text();
        return;
    }
    if (!V.left || (V.t += dt) < HOUR_S) {
        time_text();
        return;
    }
    V.t -= HOUR_S;
    W.out->ev.action = OSK_UI_ACT_WAIT_HOUR;
    W.out->ev.slot = V.sleep | (V.first ? OSK_UI_HOUR_FIRST : 0) | (V.left == 1 ? OSK_UI_HOUR_LAST : 0);
    V.first = 0;
    if (--V.left == 0) {
        V.fade_phase = 3;
        V.fade_t = 0.f;
    } else hours(V.left);
}
const SwfMenu swf_menu_wait = {wait_open, wait_request, wait_buttons, wait_tick, wait_close, NULL};

void osk_ui_open_wait(int sleep) {
    V.sleep = sleep;
    osk_ui_open(OSK_UI_WAIT);
}
