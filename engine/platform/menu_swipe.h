/* Strokes over the front touchscreen that open and close the character menu's four parts: up Skills, down the map, left magic, right
 * items. Main's job to say where they count (app/vita/swipe_route.h). */
#ifndef OSK_PLATFORM_MENU_SWIPE_H
#define OSK_PLATFORM_MENU_SWIPE_H
#include "platform/input.h"

#define OSK_SWIPE_FAR_PLAY 120 /* pixels of 960x544: in the game a thumb that rolls over the edge of the screen opens nothing */
#define OSK_SWIPE_FAR_MENU 40
#define OSK_SWIPE_US 500000u   /* slower is no stroke */

typedef struct {
    int active, blocked, tracking, id, sx, sy;
    u64 began;
} OskMenuSwipe;

/* A frame of it: `count` fingers, the first is `id` at x, y (pixels, +y down). One finger, one stroke: 0, or the OSK_BTN_DO_ of its
 * way, once. A finger that was there before the first call, or beside another, must be lifted first. */
static inline u32 osk_menu_swipe(OskMenuSwipe *s, int count, int id, int x, int y, int least, u64 us) {
    if (!count) { *s = (OskMenuSwipe){.active = 1}; return 0; }
    if (!s->active || s->blocked || count != 1) { s->blocked = 1; return 0; }
    if (!s->tracking) { s->tracking = 1, s->id = id, s->sx = x, s->sy = y, s->began = us; return 0; }
    if (id != s->id || us - s->began > OSK_SWIPE_US) { s->blocked = 1; return 0; }
    const int dx = x - s->sx, dy = y - s->sy, ax = dx < 0 ? -dx : dx, ay = dy < 0 ? -dy : dy;
    if (ax < least && ay < least) return 0;
    u32 action;
    if (4 * ax >= 5 * ay) action = dx < 0 ? OSK_BTN_DO_MAGIC : OSK_BTN_DO_INVENTORY;
    else if (4 * ay >= 5 * ax) action = dy < 0 ? OSK_BTN_DO_SKILLS : OSK_BTN_DO_MAP;
    else return 0; /* (slanted: it may straighten yet) */
    s->blocked = 1;
    return action;
}

enum { OSK_SWIPE_OFF, OSK_SWIPE_COMPASS, OSK_SWIPE_PLAY, OSK_SWIPE_SKILLS, OSK_SWIPE_MAGIC, OSK_SWIPE_ITEMS, OSK_SWIPE_MAP };
u32 osk_vita_swipe(int mode, const OskInput *in); /* platform/vita/swipe_vita.c: once a frame, OSK_SWIPE_OFF where none count */
#endif
