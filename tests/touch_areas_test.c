/* The touchscreen's and the rear pad's halves as buttons: what presses them, and what a hand that only holds the Vita does not. */
#include <stdio.h>

#include "platform/touch_areas.h"

static int g_fail;
#define CHECK(c) do { if (!(c)) printf("FAIL %d: %s\n", __LINE__, #c), g_fail++; } while (0)
#define DT (1.f / 60.f)

static OskTouchPad P;
static u32 run(int rear, const OskTouchPoint *pt, u32 n, int frames) { /* every half that was down in one of them */
    u32 r = 0;
    while (frames-- > 0) r |= osk_touch_areas(&P, rear, pt, n, DT);
    return r;
}
static u32 tap(int rear, u8 id, f32 x, int frames) { /* down for so many frames, then away */
    const OskTouchPoint t = {id, x, .5f};
    const u32 r = run(rear, &t, 1, frames);
    return r | run(rear, NULL, 0, 10);
}
int main(void) {
    /* the screen: held as long as the finger lies there */
    osk_touch_off(&P), run(0, NULL, 0, 1);
    OskTouchPoint a = {1, .3f, .5f}, b = {2, .7f, .5f};
    CHECK(run(0, &a, 1, 1) == 0); /* not yet: one frame may be a brush */
    CHECK(osk_touch_areas(&P, 0, &a, 1, DT) == OSK_TOUCH_LEFT);
    a.x = .7f; /* it slides over: still the left's */
    for (int i = 0; i < 120; i++) CHECK(osk_touch_areas(&P, 0, &a, 1, DT) == OSK_TOUCH_LEFT);
    {
        const OskTouchPoint both[2] = {a, b};
        CHECK(run(0, both, 2, 3) == (OSK_TOUCH_LEFT | OSK_TOUCH_RIGHT));
    }
    CHECK(osk_touch_areas(&P, 0, &b, 1, DT) == OSK_TOUCH_RIGHT);
    CHECK(run(0, NULL, 0, 5) == 0);
    /* a thumb off the stick, the strip in the middle, a finger over the top edge, a brush of one frame */
    a = (OskTouchPoint){3, .03f, .8f};
    CHECK(run(0, &a, 1, 5) == 0);
    a.x = .3f;
    CHECK(run(0, &a, 1, 60) == 0);
    run(0, NULL, 0, 2);
    CHECK(tap(0, 4, .5f, 20) == 0);
    a = (OskTouchPoint){5, .3f, .01f};
    CHECK(run(0, &a, 1, 20) == 0);
    run(0, NULL, 0, 2);
    CHECK(tap(0, 6, .3f, 1) == 0);
    /* a finger that lay there when it began (a menu was closed with it) */
    osk_touch_off(&P);
    a = (OskTouchPoint){7, .3f, .5f};
    CHECK(run(0, &a, 1, 60) == 0);
    run(0, NULL, 0, 1);
    CHECK(tap(0, 8, .3f, 6) == OSK_TOUCH_LEFT);

    /* the rear pad: a tap, at 60 and at 30 frames a second */
    osk_touch_off(&P), run(1, NULL, 0, 20);
    CHECK(tap(1, 1, .3f, 6) == OSK_TOUCH_LEFT);
    CHECK(tap(1, 2, .8f, 10) == OSK_TOUCH_RIGHT);
    a = (OskTouchPoint){3, .3f, .5f};
    osk_touch_areas(&P, 1, &a, 1, 1 / 30.f), osk_touch_areas(&P, 1, &a, 1, 1 / 30.f);
    CHECK(osk_touch_areas(&P, 1, NULL, 0, 1 / 30.f) == OSK_TOUCH_LEFT);
    run(1, NULL, 0, 20);
    CHECK(run(1, NULL, 0, 20) == 0); /* it ends by itself */
    /* while other fingers rest on the pad */
    {
        const OskTouchPoint rest[3] = {{10, .2f, .3f}, {11, .75f, .3f}, {12, .25f, .6f}};
        run(1, rest, 2, 60);
        CHECK(run(1, rest, 3, 6) == 0);
        CHECK(run(1, rest, 2, 5) == OSK_TOUCH_LEFT);
        CHECK(run(1, rest, 2, 600) == 0);
        CHECK(run(1, NULL, 0, 30) == 0); /* the hand goes away */
    }
    /* a new grip: fingers set down together or one after the other, one that stays, one that slides */
    {
        const OskTouchPoint grip[3] = {{20, .2f, .3f}, {21, .2f, .5f}, {22, .22f, .7f}};
        CHECK((run(1, grip, 3, 6) | run(1, NULL, 0, 30)) == 0);
        CHECK((run(1, grip, 1, 3) | run(1, grip, 2, 3) | run(1, grip, 3, 3) | run(1, NULL, 0, 30)) == 0);
    }
    CHECK(tap(1, 30, .3f, 40) == 0);
    run(1, NULL, 0, 20);
    a = (OskTouchPoint){31, .3f, .5f};
    u32 r = run(1, &a, 1, 4);
    a.y = .7f;
    r |= run(1, &a, 1, 4) | run(1, NULL, 0, 20);
    CHECK(r == 0);
    printf("touch_areas_test: %s\n", g_fail ? "FAILED" : "ok");
    return g_fail != 0;
}
