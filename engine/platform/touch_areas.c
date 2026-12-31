#include "platform/touch_areas.h"

#include <math.h>
#include <string.h>

#define FRONT_MARGIN .08f /* 9 mm beside the sticks and buttons */
#define FRONT_EDGE .04f   /* top and bottom */
#define REAR_MARGIN .06f
#define STRIP .05f        /* to either side of the middle */
#define LANDED .015f      /* a touch of one frame is none */
#define TAP_LONGEST .3f
#define TAP_SLIDES .05f
#define TAP_ALONE .1f     /* no other finger lands this shortly before or during it */
#define TAP_SHOWN .05f

static u8 half_of(const OskTouchPoint *t, int rear) {
    const f32 m = rear ? REAR_MARGIN : FRONT_MARGIN;
    if (!(t->x >= m && t->x <= 1.f - m && t->y >= FRONT_EDGE && t->y <= 1.f - FRONT_EDGE)) return 0;
    return t->x < .5f - STRIP ? OSK_TOUCH_LEFT : t->x > .5f + STRIP ? OSK_TOUCH_RIGHT : 0;
}

u32 osk_touch_areas(OskTouchPad *p, int rear, const OskTouchPoint *pt, u32 n, f32 dt) {
    const OskTouchPad was = *p;
    u32 down = 0, landed = 0, stayed = 0; /* bits of was.finger */
    if (n > OSK_TOUCH_FINGERS) n = OSK_TOUCH_FINGERS;
    if (!(dt > 0.f)) dt = 0.f;
    p->n = n;
    p->on = 1;
    p->quiet += dt;
    for (u32 i = 0; i < n; i++) {
        u32 k = 0;
        while (k < was.n && was.finger[k].id != pt[i].id) k++;
        if (k < was.n) {
            stayed |= 1u << k;
            p->finger[i] = was.finger[k];
            p->finger[i].t += dt;
            if (rear && (fabsf(pt[i].x - p->finger[i].x) > TAP_SLIDES || fabsf(pt[i].y - p->finger[i].y) > TAP_SLIDES)) p->finger[i].half = 0;
        } else {
            p->finger[i].id = pt[i].id, p->finger[i].x = pt[i].x, p->finger[i].y = pt[i].y, p->finger[i].t = 0.f;
            p->finger[i].half = was.on ? half_of(&pt[i], rear) : 0;
            landed++;
        }
    }
    if (!rear) {
        for (u32 i = 0; i < n; i++)
            if (p->finger[i].t >= LANDED) down |= p->finger[i].half;
        return down;
    }
    for (int h = 0; h < 2; h++)
        if (p->shown[h] > 0.f) p->shown[h] -= dt;
    if (landed) { /* a new grip: neither those that were there nor several at once are a tap */
        for (u32 i = 0; i < n; i++)
            if (landed > 1 || p->finger[i].t > 0.f || p->quiet < TAP_ALONE) p->finger[i].half = 0;
        p->quiet = 0.f;
    } else {
        for (u32 k = 0; k < was.n; k++)
            if (!(stayed >> k & 1u) && was.finger[k].half && was.finger[k].t >= LANDED && was.finger[k].t <= TAP_LONGEST)
                p->shown[was.finger[k].half - 1] = TAP_SHOWN;
    }
    for (int h = 0; h < 2; h++)
        if (p->shown[h] > 0.f) down |= 1u << h;
    return down;
}

void osk_touch_off(OskTouchPad *p) { memset(p, 0, sizeof *p); }
