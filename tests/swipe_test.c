/* Strokes over the touchscreen (issue #289): which way opens what, what is no stroke, and who owns the screen. */
#include <stdio.h>

#include "app/vita/swipe_route.h"

static int g_fail;
#define CHECK(c) do { if (!(c)) printf("FAIL %d: %s\n", __LINE__, #c), g_fail++; } while (0)
#define FRAME 16667u

static OskMenuSwipe S;
static u64 T;
/* A finger from the middle of the screen over dx, dy in so many frames, then away. */
static u32 stroke(int dx, int dy, int frames, int least) {
    u32 r = 0;
    for (int f = 0; f <= frames; f++) r |= osk_menu_swipe(&S, 1, 1, 480 + dx * f / frames, 272 + dy * f / frames, least, T += FRAME);
    return r | osk_menu_swipe(&S, 0, 0, 0, 0, least, T += FRAME);
}
static int play(int front_bound) { return swipe_context(OSK_UI_NONE, 0, 0, 0, front_bound); }
int main(void) {
    S = (OskMenuSwipe){0};
    CHECK(stroke(0, -200, 6, OSK_SWIPE_FAR_PLAY) == 0); /* it lay there before */
    CHECK(stroke(0, -200, 6, OSK_SWIPE_FAR_PLAY) == OSK_BTN_DO_SKILLS);
    CHECK(stroke(0, 200, 6, OSK_SWIPE_FAR_PLAY) == OSK_BTN_DO_MAP);
    CHECK(stroke(-200, 30, 6, OSK_SWIPE_FAR_PLAY) == OSK_BTN_DO_MAGIC);
    CHECK(stroke(200, 30, 6, OSK_SWIPE_FAR_PLAY) == OSK_BTN_DO_INVENTORY);
    /* a tap, a thumb rolling over the edge, a slow drag, a second finger */
    CHECK(stroke(3, 2, 4, OSK_SWIPE_FAR_PLAY) == 0);
    CHECK(stroke(60, 20, 6, OSK_SWIPE_FAR_PLAY) == 0 && stroke(60, 20, 6, OSK_SWIPE_FAR_MENU) == OSK_BTN_DO_INVENTORY);
    CHECK(stroke(200, 0, 90, OSK_SWIPE_FAR_PLAY) == 0);
    osk_menu_swipe(&S, 1, 1, 400, 200, 40, T += FRAME), osk_menu_swipe(&S, 2, 1, 420, 200, 40, T += FRAME);
    CHECK(osk_menu_swipe(&S, 1, 1, 700, 200, 40, T += FRAME) == 0);
    osk_menu_swipe(&S, 0, 0, 0, 0, 40, T += FRAME);
    CHECK(stroke(200, 0, 6, OSK_SWIPE_FAR_PLAY) == OSK_BTN_DO_INVENTORY);
    /* a half of the screen that is a button is that button and nothing else in the game; menus have no such buttons */
    CHECK(play(0) == OSK_SWIPE_PLAY && play(1) == OSK_SWIPE_OFF);
    CHECK(swipe_context(OSK_UI_TWEEN, 0, 1, 0, 0) == OSK_SWIPE_COMPASS && swipe_context(OSK_UI_JOURNAL, 0, 1, 0, 1) == OSK_SWIPE_OFF);
    CHECK(swipe_context(OSK_UI_NONE, 0, 1, 0, 0) == OSK_SWIPE_OFF && swipe_context(OSK_UI_MAP, 1, 1, 0, 0) == OSK_SWIPE_OFF);
    /* back the way it came closes */
    CHECK(swipe_closes(OSK_SWIPE_SKILLS, OSK_BTN_DO_MAP) && swipe_closes(OSK_SWIPE_MAGIC, OSK_BTN_DO_INVENTORY));
    CHECK(!swipe_closes(OSK_SWIPE_MAP, OSK_BTN_DO_MAP) && !swipe_closes(OSK_SWIPE_PLAY, OSK_BTN_DO_MAP));
    /* and a button goes before a stroke */
    OskMenuInput mi = {0};
    OskInput in = {0};
    CHECK(swipe_shortcut(&mi, &in, .016f, 1, OSK_SWIPE_PLAY, OSK_BTN_DO_MAP) == OSK_MENU_SHORTCUT_MAP);
    in.buttons = in.pressed = OSK_BTN_SELECT;
    CHECK(swipe_shortcut(&mi, &in, .016f, 1, OSK_SWIPE_PLAY, OSK_BTN_DO_MAP) != OSK_MENU_SHORTCUT_MAP);
    printf("swipe_test: %s\n", g_fail ? "FAILED" : "ok");
    return g_fail != 0;
}
