/* The halves of the touchscreen and of the rear pad as buttons (settings, Controls). Free of the Vita's calls: tests run it.
 *
 * Hands hold the console all the time, so a finger that merely lies there must do nothing:
 *   the screen: a touch that begins well inside one half is held down until it is lifted. One that begins in the margin
 *     (a thumb off the stick) or in the strip between the halves is none, wherever it goes.
 *   the rear pad: fingers rest on it, so only a tap counts: one finger, shortly, on the spot. A new grip sets down several
 *     at once, stays or slides. */
#ifndef OSK_PLATFORM_TOUCH_AREAS_H
#define OSK_PLATFORM_TOUCH_AREAS_H
#include <osk/types.h>
#ifdef __cplusplus
extern "C" {
#endif

enum { OSK_TOUCH_LEFT = 1, OSK_TOUCH_RIGHT = 2, OSK_TOUCH_FINGERS = 8 };

typedef struct OskTouchPoint { u8 id; f32 x, y; } OskTouchPoint; /* id: the same from landing to lifting; 0..1 from the top left */
typedef struct OskTouchPad {
    struct { u8 id, half; f32 x, y, t; } finger[OSK_TOUCH_FINGERS]; /* half 0 = counts for nothing */
    u32 n;
    f32 quiet;   /* seconds since a finger landed */
    f32 shown[2]; /* the rear pad's tap is a button held for a moment */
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
