#include "platform/touch_areas.h"

#include <math.h>
#include <string.h>

#define FRONT_MARGIN .03f /* 3 mm beside the sticks and buttons */
#define FRONT_EDGE .02f   /* top and bottom */
#define REAR_MARGIN .05f  /* where the fingers come round the sides */
#define LANDED .015f      /* a touch of one frame is none */
#define LOST .04f         /* not seen for so long: lifted */
#define LOST_REST .12f    /* ... a resting one, which comes and goes with the grip */
#define SAME_X .08f       /* one that lands this near to a lost one is that one (9 mm) */
#define SAME_Y .14f
#define GRIP .1f          /* the rear pad: so long it is open whether a landing is a new grip */
#define GRIP_SLIDES .05f
#define TAP_SHOWN .05f

static u8 half_of(const OskTouchPoint *t, int rear) {
    const f32 m = rear ? REAR_MARGIN : FRONT_MARGIN;
    if (!(t->x >= m && t->x <= 1.f - m && t->y >= FRONT_EDGE && t->y <= 1.f - FRONT_EDGE)) return 0;
    return t->x < .5f ? OSK_TOUCH_LEFT : OSK_TOUCH_RIGHT;
}
static void seen(OskTouchFinger *f, const OskTouchPoint *t) { f->id = t->id, f->x = t->x, f->y = t->y, f->gone = 0.f; }

u32 osk_touch_areas(OskTouchPad *p, int rear, const OskTouchPoint *pt, u32 n, f32 dt) {
    u32 known = 0, found = 0, down = 0; /* known: bits of pt; found: of p->finger */
    int landed = 0;
    if (n > OSK_TOUCH_FINGERS) n = OSK_TOUCH_FINGERS;
    if (!(dt > 0.f)) dt = 0.f;
    for (u32 k = 0; k < p->n; k++) p->finger[k].t += dt, p->finger[k].gone += dt;
    for (u32 i = 0; i < n; i++)
        for (u32 k = 0; k < p->n && !(known >> i & 1u); k++)
            if (!(found >> k & 1u) && p->finger[k].id == pt[i].id) seen(&p->finger[k], &pt[i]), known |= 1u << i, found |= 1u << k;
    for (u32 i = 0; i < n; i++) /* the same finger under a new number */
        for (u32 k = 0; k < p->n && !(known >> i & 1u); k++)
            if (!(found >> k & 1u) && fabsf(p->finger[k].x - pt[i].x) < SAME_X && fabsf(p->finger[k].y - pt[i].y) < SAME_Y)
                seen(&p->finger[k], &pt[i]), known |= 1u << i, found |= 1u << k;

    for (int h = 0; h < 2; h++)
        if (p->shown[h] > 0.f) p->shown[h] -= dt;
    u32 kept = 0;
    for (u32 k = 0; k < p->n; k++) { /* lifted */
        const OskTouchFinger f = p->finger[k];
        if (f.gone > (rear && !f.half ? LOST_REST : LOST)) {
            if (rear && f.half && !f.down && f.t - f.gone >= LANDED) p->shown[f.half - 1] = TAP_SHOWN;
        } else p->finger[kept++] = f;
    }
    p->n = kept;
    for (u32 i = 0; i < n; i++) {
        if (known >> i & 1u) continue;
        if (p->n == OSK_TOUCH_FINGERS) break;
        OskTouchFinger *f = &p->finger[p->n++];
        memset(f, 0, sizeof *f);
        seen(f, &pt[i]);
        f->x0 = f->x, f->y0 = f->y;
        f->half = p->on ? half_of(&pt[i], rear) : 0;
        landed = 1;
    }
    p->on = 1;

    if (rear && landed) { /* a new grip: more than one finger lands */
        u32 fresh = 0;
        for (u32 k = 0; k < p->n; k++) fresh += p->finger[k].t < GRIP && p->finger[k].gone <= 0.f;
        for (u32 k = 0; k < p->n && fresh > 1; k++)
            if (!p->finger[k].down && p->finger[k].t < GRIP && p->finger[k].gone <= 0.f) p->finger[k].half = 0;
    }
    for (u32 k = 0; k < p->n; k++) {
        OskTouchFinger *f = &p->finger[k];
        if (rear && !f->down && (fabsf(f->x - f->x0) > GRIP_SLIDES || fabsf(f->y - f->y0) > GRIP_SLIDES)) f->half = 0;
        if (f->half && f->gone <= 0.f && f->t >= (rear ? GRIP - .001f : LANDED)) f->down = 1;
        if (f->down) down |= f->half;
    }
    for (int h = 0; h < 2; h++)
        if (p->shown[h] > 0.f) down |= 1u << h;
    return down;
}

void osk_touch_off(OskTouchPad *p) { memset(p, 0, sizeof *p); }
