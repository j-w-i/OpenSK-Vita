#include "platform/input.h"
#include "platform/touch_areas.h"

#include <psp2/ctrl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/touch.h>
#include <string.h>

/* Canonical extended bits matching OskGameSettings (OSK_BTN_EXT_* in game/settings.h):
 *   0x0002 = L3 (rear bottom-left / DS4 L3: Sneak)
 *   0x0004 = R3 (rear bottom-right / DS4 R3: View toggle)
 *   0x0400 = L2 (rear top-left / DS4 L2: Sprint)
 *   0x0800 = R2 (rear top-right / DS4 R2: Dedicated Shout / Power, no Square conflict) */
#define VITA_EXT_L3 0x0002u
#define VITA_EXT_R3 0x0004u
#define VITA_EXT_L2 0x0400u
#define VITA_EXT_R2 0x0800u

static u32 s_prev;
static f32 s_deadzone = 0.2f;
static int s_inited;
static int s_back_touch_ok;
static s32 s_bx0 = 0, s_bx1 = 1920, s_by0 = 108, s_by1 = 889;

static void vita_input_lazy_init(void)
{
    if (s_inited) return;
    s_inited = 1;
    (void)sceCtrlSetSamplingModeExt(SCE_CTRL_MODE_ANALOG_WIDE);
    /* Handheld Vita rear touchpad is opt-in only (ux0:data/opensk/rear_touch.txt): holding the Vita naturally rests
     * fingers on the back panel, causing unintended Sneak (L3), Shout (R2), and View Toggle (R3) triggers. Physical
     * PSTV/DS3/DS4 L2/R2/L3/R3 buttons remain active via sceCtrlPeekBufferPositiveExt2. */
    SceIoStat st;
    if (sceIoGetstat("ux0:data/opensk/rear_touch.txt", &st) >= 0 &&
        sceTouchSetSamplingState(SCE_TOUCH_PORT_BACK, SCE_TOUCH_SAMPLING_STATE_START) >= 0) {
        s_back_touch_ok = 1;
        SceTouchPanelInfo info;
        if (sceTouchGetPanelInfo(SCE_TOUCH_PORT_BACK, &info) >= 0 &&
            info.maxAaX > info.minAaX && info.maxAaY > info.minAaY) {
            s_bx0 = info.minAaX;
            s_bx1 = info.maxAaX;
            s_by0 = info.minAaY;
            s_by1 = info.maxAaY;
        }
    }
}

/* ---- the halves as buttons (settings, Controls) ---- */
static u32 s_touch;
static struct { OskTouchPad pad; int on; u32 down; f32 x0, y0, w, h; } s_side[2]; /* front, rear */
static u64 s_touch_at;

void osk_input_touch(u32 wanted) { s_touch = wanted & OSK_BTN_TOUCH; }

static u32 poll_touch_areas(void)
{
    static const u32 port[2] = {SCE_TOUCH_PORT_FRONT, SCE_TOUCH_PORT_BACK};
    static const u32 bits[2][2] = {{OSK_BTN_FRONT_LEFT, OSK_BTN_FRONT_RIGHT}, {OSK_BTN_REAR_LEFT, OSK_BTN_REAR_RIGHT}};
    const u64 now = sceKernelGetProcessTimeWide();
    const f32 dt = s_touch_at ? (f32)(now - s_touch_at) * 1e-6f : 0.f;
    u32 down = 0;
    s_touch_at = s_touch ? now : 0;
    for (int k = 0; k < 2; k++) {
        if (!(s_touch & (bits[k][0] | bits[k][1]))) {
            osk_touch_off(&s_side[k].pad), s_side[k].down = 0;
            continue;
        }
        if (!s_side[k].on) {
            SceTouchPanelInfo info;
            s_side[k].on = -1;
            if (sceTouchSetSamplingState(port[k], SCE_TOUCH_SAMPLING_STATE_START) >= 0 && sceTouchGetPanelInfo(port[k], &info) >= 0 &&
                info.maxAaX > info.minAaX && info.maxAaY > info.minAaY) {
                s_side[k].on = 1;
                s_side[k].x0 = (f32)info.minAaX, s_side[k].w = (f32)(info.maxAaX - info.minAaX);
                s_side[k].y0 = (f32)info.minAaY, s_side[k].h = (f32)(info.maxAaY - info.minAaY);
            }
        }
        SceTouchData td;
        if (s_side[k].on < 0) continue;
        if (sceTouchPeek(port[k], &td, 1) > 0) { /* (no news: as it was, a held button is not let go) */
            OskTouchPoint pt[OSK_TOUCH_FINGERS];
            const u32 n = td.reportNum > OSK_TOUCH_FINGERS ? OSK_TOUCH_FINGERS : td.reportNum;
            for (u32 i = 0; i < n; i++)
                pt[i] = (OskTouchPoint){td.report[i].id, ((f32)td.report[i].x - s_side[k].x0) / s_side[k].w, ((f32)td.report[i].y - s_side[k].y0) / s_side[k].h};
            const u32 half = osk_touch_areas(&s_side[k].pad, k, pt, n, dt);
            s_side[k].down = (half & OSK_TOUCH_LEFT ? bits[k][0] : 0u) | (half & OSK_TOUCH_RIGHT ? bits[k][1] : 0u);
        }
        down |= s_side[k].down;
    }
    return down & s_touch;
}

void osk_input_set_deadzone(f32 deadzone)
{
    s_deadzone = deadzone < 0 ? 0 : (deadzone > 0.9f ? 0.9f : deadzone);
}

static u32 poll_rear_touch_quadrants(void)
{
    if (!s_back_touch_ok) return 0u;
    SceTouchData td;
    if (sceTouchPeek(SCE_TOUCH_PORT_BACK, &td, 1) <= 0 || td.reportNum == 0) return 0u;
    const s32 mx = (s_bx0 + s_bx1) / 2;
    const s32 my = (s_by0 + s_by1) / 2;
    const s32 dx = (s_bx1 - s_bx0) / 16; /* center dead-strip avoids accidental edge triggers */
    const s32 dy = (s_by1 - s_by0) / 12;
    u32 n = td.reportNum > SCE_TOUCH_MAX_REPORT ? SCE_TOUCH_MAX_REPORT : td.reportNum;
    u32 ext = 0u;
    for (u32 i = 0; i < n; i++) {
        const s32 x = td.report[i].x;
        const s32 y = td.report[i].y;
        const int left = x < mx - dx;
        const int right = x > mx + dx;
        const int top = y < my - dy;
        const int bot = y > my + dy;
        if (top && left) ext |= VITA_EXT_L2;
        else if (top && right) ext |= VITA_EXT_R2;
        else if (bot && left) ext |= VITA_EXT_L3;
        else if (bot && right) ext |= VITA_EXT_R3;
    }
    return ext;
}

void osk_input_poll(OskInput *out)
{
    SceCtrlData pad;
    memset(out, 0, sizeof *out);
    vita_input_lazy_init();

    u32 btns = 0u;
    /* Try Ext2 first (supports PSTV + DS3/DS4 L1/R1/L2/R2/L3/R3; on handheld Vita L1/R1 are the physical L/R triggers). */
    int got_ext2 = sceCtrlPeekBufferPositiveExt2(0, &pad, 1) >= 0;
    if (!got_ext2) got_ext2 = sceCtrlPeekBufferPositiveExt2(1, &pad, 1) >= 0;
    if (got_ext2) {
        /* Keep Select, Start, D-Pad, and face buttons verbatim. */
        btns = pad.buttons & 0xF0F9u;
        if (pad.buttons & SCE_CTRL_L1) btns |= OSK_BTN_L;
        if (pad.buttons & SCE_CTRL_R1) btns |= OSK_BTN_R;
        if ((pad.buttons & SCE_CTRL_L2) || pad.lt > 64) btns |= VITA_EXT_L2;
        if ((pad.buttons & SCE_CTRL_R2) || pad.rt > 64) btns |= VITA_EXT_R2;
        if (pad.buttons & SCE_CTRL_L3) btns |= VITA_EXT_L3;
        if (pad.buttons & SCE_CTRL_R3) btns |= VITA_EXT_R3;
    } else {
        if (sceCtrlPeekBufferPositive(0, &pad, 1) < 0) {
            s_prev = 0;
            return;
        }
        btns = pad.buttons & 0xF3F9u;
    }

    if (!(s_touch & (OSK_BTN_REAR_LEFT | OSK_BTN_REAR_RIGHT))) btns |= poll_rear_touch_quadrants(); /* the settings go before the file */
    btns |= poll_touch_areas();

    out->buttons = btns;
    out->pressed = out->buttons & ~s_prev;
    s_prev = out->buttons;
    out->lx = osk_input_axis(pad.lx);
    out->ly = -osk_input_axis(pad.ly);
    out->rx = osk_input_axis(pad.rx);
    out->ry = -osk_input_axis(pad.ry);
    osk_input_apply_deadzone(&out->lx, &out->ly, s_deadzone);
    osk_input_apply_deadzone(&out->rx, &out->ry, s_deadzone);
}
