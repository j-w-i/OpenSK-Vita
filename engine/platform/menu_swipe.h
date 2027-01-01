#ifndef OSK_PLATFORM_MENU_SWIPE_H
#define OSK_PLATFORM_MENU_SWIPE_H
#include "platform/input.h"

typedef struct {
    int active, blocked, tracking, id, sx, sy;
    u64 began;
} OskMenuSwipe;

/* One front-panel stroke, in display pixels (+y down). No screen zones.
 * A touch carried into the menu or across a modal must be lifted first. */
static inline u32 osk_menu_swipe(OskMenuSwipe *s, int enabled, int count, int id,
                                 int x, int y, u64 us)
{
    if (!enabled) { *s = (OskMenuSwipe){0}; return 0; }
    if (!count) { *s = (OskMenuSwipe){.active = 1}; return 0; }
    if (!s->active || s->blocked || count != 1) { s->blocked = 1; return 0; }
    if (!s->tracking) {
        s->tracking = 1;
        s->id = id;
        s->sx = x;
        s->sy = y;
        s->began = us;
        return 0;
    }
    if (id != s->id || us - s->began > 500000u) { s->blocked = 1; return 0; }
    const int dx = x - s->sx, dy = y - s->sy;
    const int ax = dx < 0 ? -dx : dx, ay = dy < 0 ? -dy : dy;
    /* Allow a slightly diagonal start to straighten before committing. */
    if (ax < 20 && ay < 20) return 0;
    u32 action;
    if (4*ax >= 5*ay) action = dx < 0 ? OSK_BTN_DO_MAGIC : OSK_BTN_DO_INVENTORY;
    else if (4*ay >= 5*ax) action = dy < 0 ? OSK_BTN_DO_SKILLS : OSK_BTN_DO_MAP;
    else return 0;
    s->blocked = 1;
    return action;
}

/* Reset the stroke on every change of input owner, even across two
 * screens that both support swiping. */
enum {
    OSK_SWIPE_OFF, OSK_SWIPE_COMPASS, OSK_SWIPE_PLAY,
    OSK_SWIPE_SKILLS, OSK_SWIPE_MAGIC, OSK_SWIPE_ITEMS, OSK_SWIPE_MAP
};
u32 osk_vita_tween_swipe(int mode, OskInput *in);
#endif
