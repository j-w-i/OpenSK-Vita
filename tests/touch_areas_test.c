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
static u32 held(int rear, const OskTouchPoint *pt, u32 n, int frames) { /* ... and only those that were down in every one */
    u32 r = ~0u;
    while (frames-- > 0) r &= osk_touch_areas(&P, rear, pt, n, DT);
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
    run(0, &b, 1, 3);
    CHECK(osk_touch_areas(&P, 0, &b, 1, DT) == OSK_TOUCH_RIGHT);
    run(0, NULL, 0, 3);
    CHECK(run(0, NULL, 0, 5) == 0);
    /* everywhere but on the very edge, the middle as well */
    for (int i = 0; i < 20; i++) {
        OskTouchPoint t = {(u8)(40 + i), .04f + .92f * (f32)i / 19.f, i & 1 ? .04f : .96f};
        run(0, &t, 1, 2);
        CHECK(held(0, &t, 1, 90) == (i < 10 ? OSK_TOUCH_LEFT : OSK_TOUCH_RIGHT));
        run(0, NULL, 0, 4);
    }
    /* the pad does not see the finger for two frames, and has another number for it afterwards */
    a = (OskTouchPoint){60, .3f, .5f};
    run(0, &a, 1, 30);
    CHECK(held(0, NULL, 0, 2) == OSK_TOUCH_LEFT);
    a = (OskTouchPoint){61, .33f, .52f};
    CHECK(held(0, &a, 1, 30) == OSK_TOUCH_LEFT);
    run(0, NULL, 0, 3);
    CHECK(run(0, NULL, 0, 5) == 0);
    /* a thumb off the stick, a finger over the top edge, a brush of one frame */
    a = (OskTouchPoint){3, .02f, .8f};
    CHECK(run(0, &a, 1, 5) == 0);
    a.x = .3f;
    CHECK(run(0, &a, 1, 60) == 0);
    run(0, NULL, 0, 5);
    a = (OskTouchPoint){5, .3f, .01f};
    CHECK(run(0, &a, 1, 20) == 0);
    run(0, NULL, 0, 5);
    CHECK(tap(0, 6, .3f, 1) == 0);
    /* a finger that lay there when it began (a menu was closed with it) */
    osk_touch_off(&P);
    a = (OskTouchPoint){7, .3f, .5f};
    CHECK(run(0, &a, 1, 60) == 0);
    run(0, NULL, 0, 5);
    CHECK(tap(0, 8, .3f, 6) == OSK_TOUCH_LEFT);

    /* the rear pad: a tap, at 60 and at 30 frames a second */
    osk_touch_off(&P), run(1, NULL, 0, 20);
    CHECK(tap(1, 1, .3f, 6) == OSK_TOUCH_LEFT);
    CHECK(tap(1, 2, .8f, 10) == OSK_TOUCH_RIGHT);
    a = (OskTouchPoint){3, .3f, .5f};
    osk_touch_areas(&P, 1, &a, 1, 1 / 30.f), osk_touch_areas(&P, 1, &a, 1, 1 / 30.f);
    osk_touch_areas(&P, 1, NULL, 0, 1 / 30.f);
    CHECK(osk_touch_areas(&P, 1, NULL, 0, 1 / 30.f) == OSK_TOUCH_LEFT);
    run(1, NULL, 0, 20);
    CHECK(run(1, NULL, 0, 20) == 0); /* it ends by itself */
    /* while other fingers rest on the pad */
    {
        const OskTouchPoint rest[3] = {{10, .2f, .3f}, {11, .75f, .3f}, {12, .25f, .6f}};
        CHECK(run(1, rest, 2, 60) == 0);
        CHECK(run(1, rest, 3, 5) == 0);
        CHECK(run(1, rest, 2, 5) == OSK_TOUCH_LEFT); /* a tap */
        run(1, rest, 2, 5);
        CHECK(run(1, rest, 2, 600) == 0);
        run(1, rest, 3, 7);
        CHECK(held(1, rest, 3, 300) == OSK_TOUCH_LEFT); /* held */
        run(1, rest, 2, 4);
        CHECK(run(1, rest, 2, 60) == 0);
        /* one that rests is lost for a moment and comes back under another number */
        for (int i = 0; i < 10; i++) {
            OskTouchPoint r[2] = {rest[0], {(u8)(70 + i), .76f, .33f}};
            CHECK(run(1, rest, 1, 6) == 0);
            CHECK(run(1, r, 2, 20) == 0);
        }
        CHECK(run(1, NULL, 0, 30) == 0); /* the hand goes away */
    }
    /* a new grip: fingers set down together or one after the other, one that stays, one that slides */
    {
        const OskTouchPoint grip[3] = {{20, .2f, .3f}, {21, .2f, .5f}, {22, .22f, .7f}};
        CHECK((run(1, grip, 3, 6) | run(1, NULL, 0, 30)) == 0);
        CHECK((run(1, grip, 1, 3) | run(1, grip, 2, 3) | run(1, grip, 3, 3) | run(1, NULL, 0, 30)) == 0);
    }
    /* held as long as it lies there, wherever it drifts, whatever comes beside it (issue #298) */
    a = (OskTouchPoint){30, .3f, .5f};
    CHECK(run(1, &a, 1, 5) == 0); /* not yet: it may be a grip */
    run(1, &a, 1, 3);
    for (int i = 0; i < 300; i++) {
        a.x = .3f + .002f * (f32)(i % 100), a.y = .5f - .003f * (f32)(i % 100);
        CHECK(osk_touch_areas(&P, 1, &a, 1, DT) == OSK_TOUCH_LEFT);
    }
    {
        OskTouchPoint both[3] = {a, {32, .7f, .5f}, {33, .8f, .3f}};
        CHECK((held(1, both, 2, 60) & OSK_TOUCH_LEFT) && held(1, both, 2, 60) == (OSK_TOUCH_LEFT | OSK_TOUCH_RIGHT));
        CHECK(held(1, both, 3, 60) == (OSK_TOUCH_LEFT | OSK_TOUCH_RIGHT));
    }
    run(1, NULL, 0, 4);
    CHECK(run(1, NULL, 0, 20) == 0);
    { /* one after the other, quickly: each is a tap */
        OskTouchPoint l = {34, .3f, .5f}, r = {35, .7f, .5f};
        CHECK((run(1, &l, 1, 4) | run(1, NULL, 0, 2) | run(1, &r, 1, 4) | run(1, NULL, 0, 20)) == (OSK_TOUCH_LEFT | OSK_TOUCH_RIGHT));
    }
    a = (OskTouchPoint){31, .3f, .5f};
    u32 r = run(1, &a, 1, 4);
    a.y = .7f;
    r |= run(1, &a, 1, 4) | run(1, NULL, 0, 20);
    CHECK(r == 0);
    printf("touch_areas_test: %s\n", g_fail ? "FAILED" : "ok");
    return g_fail != 0;
}
