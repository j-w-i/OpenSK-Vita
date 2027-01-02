/* The halves of the touchscreen and of the rear pad as buttons (settings, Controls). Free of the Vita's calls: tests run it.
 *
 * A finger holds its half's button from landing to lifting, wherever it drifts and whatever other fingers do. A pad that loses sight of
 * it for a moment, or gives it another number, does not let the button go.
 * Hands hold the console all the time, so a finger that merely lies there must do nothing:
 *   the screen: one that lands on the very edge (a thumb off the stick) is none, wherever it goes.
 *   the rear pad: fingers rest on it. One that was there before counts for nothing, nor do several that land together or one
 *     that slides as it lands (a new grip). So a button goes down a tenth of a second after the landing, or when a shorter tap ends. */
#ifndef OSK_PLATFORM_TOUCH_AREAS_H
#define OSK_PLATFORM_TOUCH_AREAS_H
#include <osk/types.h>
#ifdef __cplusplus
extern "C" {
#endif

enum { OSK_TOUCH_LEFT = 1, OSK_TOUCH_RIGHT = 2, OSK_TOUCH_FINGERS = 8 };

typedef struct OskTouchPoint { u8 id; f32 x, y; } OskTouchPoint; /* 0..1 from the top left */
typedef struct OskTouchFinger {
    u8 id;
    u8 half;      /* the half it is a button for; 0 = counts for nothing */
    u8 down;      /* that button is down */
    f32 x, y;     /* where it was seen last */
    f32 x0, y0;   /* ... and where it landed */
    f32 t, gone;  /* seconds since it landed, and since it was seen last */
} OskTouchFinger;
typedef struct OskTouchPad {
    OskTouchFinger finger[OSK_TOUCH_FINGERS];
    u32 n;
    f32 shown[2]; /* a tap is a button held for a moment */
    u8 on;
} OskTouchPad;

/* Once a frame with the fingers there are; returns the halves that are down. */
u32 osk_touch_areas(OskTouchPad *p, int rear, const OskTouchPoint *pt, u32 n, f32 dt);
/* Not listened to: what lies there when it starts again counts for nothing. */
void osk_touch_off(OskTouchPad *p);

#ifdef __cplusplus
}
#endif
#endif
