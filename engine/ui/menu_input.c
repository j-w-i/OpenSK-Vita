#include "ui/menu_input.h"

#include "game/settings.h"

void osk_menu_let_go(u32 *held, OskInput *in, int playing) {
    if (!playing) {
        *held = in->buttons;
        return;
    }
    *held &= in->buttons & ~in->pressed;
    in->buttons &= ~*held;
}

OskMenuShortcut osk_menu_input(OskMenuInput *s, const OskInput *in, f32 dt, int enabled) {
    OskMenuShortcut out = OSK_MENU_SHORTCUT_NONE;
    int select = (in->buttons & OSK_BTN_SELECT) != 0;
    if (select && !(s->previous & OSK_BTN_SELECT)) s->hold = 0.f, s->used = 0;
    if (!enabled) s->used = 1; /* no release action may leak out of another menu/transition */
    if (enabled && select) {
        if (in->buttons & OSK_BTN_START) s->used = 1;
        if (!s->used) {
            if (in->buttons & OSK_BTN_SQUARE) out = OSK_MENU_SHORTCUT_MAGIC;
            else if (in->buttons & OSK_BTN_TRIANGLE) out = OSK_MENU_SHORTCUT_WAIT;
            else if (in->buttons & OSK_BTN_L) out = OSK_MENU_SHORTCUT_CAMERA;
            else if (in->buttons & (OSK_BTN_LEFT | OSK_BTN_DO_KEY1)) out = OSK_MENU_SHORTCUT_KEY1;
            else if (in->buttons & (OSK_BTN_RIGHT | OSK_BTN_EXT_R2 | OSK_BTN_DO_KEY2)) out = OSK_MENU_SHORTCUT_KEY2; /* (d-pad right is the shout's button) */
            else {
                if (dt > 0.f) s->hold += dt;
                if (s->hold >= .35f) out = OSK_MENU_SHORTCUT_INVENTORY;
            }
        }
        if (out) s->used = 1;
    }
    if (enabled && !select && (s->previous & OSK_BTN_SELECT) && !s->used) out = OSK_MENU_SHORTCUT_TWEEN;
    if (enabled && !out) { /* buttons the player gave these to (settings, Controls) */
        const u32 p = in->pressed;
        out = p & OSK_BTN_DO_WAIT ? OSK_MENU_SHORTCUT_WAIT : p & OSK_BTN_DO_INVENTORY ? OSK_MENU_SHORTCUT_INVENTORY : p & OSK_BTN_DO_MAGIC ? OSK_MENU_SHORTCUT_MAGIC :
              p & OSK_BTN_DO_MAP ? OSK_MENU_SHORTCUT_MAP : p & OSK_BTN_DO_SKILLS ? OSK_MENU_SHORTCUT_SKILLS :
              p & OSK_BTN_DO_KEY1 ? OSK_MENU_SHORTCUT_KEY1 : p & OSK_BTN_DO_KEY2 ? OSK_MENU_SHORTCUT_KEY2 : OSK_MENU_SHORTCUT_NONE;
    }
    s->previous = in->buttons;
    if (!select) s->hold = 0.f;
    return out;
}
