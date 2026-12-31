#include "platform/input.h"

#include <string.h>

#define SCRIPT_MAX 256

static OskInput s_script[SCRIPT_MAX];
static u32 s_head, s_count, s_prev;
static f32 s_deadzone = 0.2f;

void osk_input_set_deadzone(f32 deadzone)
{
    s_deadzone = deadzone < 0 ? 0 : (deadzone > 0.9f ? 0.9f : deadzone);
}

void osk_input_touch(u32 wanted) { (void)wanted; }

int osk_input_script_push(const OskInput *state)
{
    if (s_count == SCRIPT_MAX)
        return 0;
    s_script[(s_head + s_count++) % SCRIPT_MAX] = *state;
    return 1;
}

void osk_input_script_clear(void)
{
    s_head = s_count = s_prev = 0;
}

void osk_input_poll(OskInput *out)
{
    memset(out, 0, sizeof *out);
    if (s_count) {
        *out = s_script[s_head];
        s_head = (s_head + 1) % SCRIPT_MAX;
        s_count--;
        osk_input_apply_deadzone(&out->lx, &out->ly, s_deadzone);
        osk_input_apply_deadzone(&out->rx, &out->ry, s_deadzone);
    }
    out->pressed = out->buttons & ~s_prev;
    s_prev = out->buttons;
}
