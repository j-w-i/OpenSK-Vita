#pragma once
#include "platform/menu_swipe.h"
#include "ui/menu_input.h"
#include "ui/ui.h"

/* Both UI renderers use the same screen state.
 * No remembered opening gesture is needed when a button opened a section. */
static inline int swipe_context(OskUiScreen screen, int blocked, int paused, int legacy_magic)
{
    if (blocked) return OSK_SWIPE_OFF;
    switch (screen) {
    case OSK_UI_NONE:
        if (legacy_magic) return OSK_SWIPE_MAGIC;
        return paused ? OSK_SWIPE_OFF : OSK_SWIPE_PLAY;
    case OSK_UI_TWEEN: return OSK_SWIPE_COMPASS;
    case OSK_UI_SKILLS: return OSK_SWIPE_SKILLS;
    case OSK_UI_MAGIC: return OSK_SWIPE_MAGIC;
    case OSK_UI_INVENTORY: return OSK_SWIPE_ITEMS;
    case OSK_UI_MAP: return OSK_SWIPE_MAP;
    default: return OSK_SWIPE_OFF;
    }
}

static inline int swipe_closes(int mode, u32 action)
{
    switch (mode) {
    case OSK_SWIPE_SKILLS: return action == OSK_BTN_DO_MAP;
    case OSK_SWIPE_MAGIC: return action == OSK_BTN_DO_INVENTORY;
    case OSK_SWIPE_ITEMS: return action == OSK_BTN_DO_MAGIC;
    case OSK_SWIPE_MAP: return action == OSK_BTN_DO_SKILLS;
    default: return 0;
    }
}

/* Feed only the shortcut reader. Never send a fake button to gameplay,
 * and let a physical button or SELECT chord take priority. */
static inline OskMenuShortcut swipe_shortcut(OskMenuInput *state, const OskInput *in,
                                            f32 dt, int enabled, int mode, u32 action)
{
    if (mode == OSK_SWIPE_PLAY && action && !in->pressed && !(in->buttons & OSK_BTN_SELECT)) {
        OskInput request = *in;
        request.pressed = action;
        return osk_menu_input(state, &request, dt, enabled);
    }
    return osk_menu_input(state, in, dt, enabled);
}
