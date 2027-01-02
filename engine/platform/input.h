/* Buttons and analog sticks. Sticks are -1..1 after a radial deadzone: +x = right, +y = UP
 * (stick pushed forward). `pressed` holds buttons that went down since the previous poll. */
#ifndef OSK_PLATFORM_INPUT_H
#define OSK_PLATFORM_INPUT_H

#include <osk/types.h>

/* Same bit values as SceCtrl. */
enum {
    OSK_BTN_SELECT = 0x0001,
    OSK_BTN_START = 0x0008,
    OSK_BTN_UP = 0x0010,
    OSK_BTN_RIGHT = 0x0020,
    OSK_BTN_DOWN = 0x0040,
    OSK_BTN_LEFT = 0x0080,
    OSK_BTN_L = 0x0100,
    OSK_BTN_R = 0x0200,
    OSK_BTN_TRIANGLE = 0x1000,
    OSK_BTN_CIRCLE = 0x2000,
    OSK_BTN_CROSS = 0x4000,
    OSK_BTN_SQUARE = 0x8000,
    /* beyond SceCtrl's: the halves of the touchscreen and of the rear pad (touch_areas.h), while asked for */
    OSK_BTN_FRONT_LEFT = 0x01000000,
    OSK_BTN_FRONT_RIGHT = 0x02000000,
    OSK_BTN_REAR_LEFT = 0x04000000,
    OSK_BTN_REAR_RIGHT = 0x08000000,
    OSK_BTN_TOUCH = 0x0F000000,
    /* what osk_ui_controls_apply makes of buttons with an action the pad has none for (menu_input.h) */
    OSK_BTN_DO_WAIT = 0x00100000,
    OSK_BTN_DO_INVENTORY = 0x00200000,
    OSK_BTN_DO_MAGIC = 0x00400000,
    OSK_BTN_DO_MAP = 0x00800000,
    OSK_BTN_DO_SKILLS = 0x00080000,
    OSK_BTN_DO_KEY1 = 0x00010000, /* the favorites' quick keys */
    OSK_BTN_DO_KEY2 = 0x00020000
};

typedef struct OskInput {
    u32 buttons, pressed;
    f32 lx, ly, rx, ry;
} OskInput;

/* Main thread only. */
void osk_input_poll(OskInput *out);
void osk_input_set_deadzone(f32 deadzone); /* 0..0.9, default 0.2 */
void osk_input_touch(u32 wanted);          /* the OSK_BTN_TOUCH ones to listen to from the next poll on; 0 = the pads are off */
/* Radial deadzone with rescaling: magnitude `deadzone` maps to 0, 1 stays 1. */
void osk_input_apply_deadzone(f32 *x, f32 *y, f32 deadzone);
/* Raw 0..255 axis to -1..1. */
static inline f32 osk_input_axis(u8 raw) { return ((f32)raw - 127.5f) * (1.0f / 127.5f); }

#if defined(OSK_HOST)
/* Test scripting: each poll consumes one queued state (buttons/sticks as given; `pressed` is
 * computed). With an empty queue the poll returns neutral input. Holds up to 256 states. */
int osk_input_script_push(const OskInput *state);
void osk_input_script_clear(void);
#endif

#endif
