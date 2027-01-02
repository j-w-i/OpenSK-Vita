/* The front touchscreen's strokes (platform/menu_swipe.h). Reads the panel only while they count; the halves that are buttons are
 * input_vita.c's. */
#include "platform/menu_swipe.h"

#include <psp2/kernel/processmgr.h>
#include <psp2/touch.h>

u32 osk_vita_swipe(int mode, const OskInput *in) {
    static OskMenuSwipe s;
    static int was, on, w = 1920, h = 1088;
    if (mode != was) was = mode, s = (OskMenuSwipe){0}; /* (a finger from before must be lifted first) */
    if (!mode) return 0;
    if (!on) {
        SceTouchPanelInfo info;
        on = sceTouchSetSamplingState(SCE_TOUCH_PORT_FRONT, SCE_TOUCH_SAMPLING_STATE_START) >= 0 ? 1 : -1;
        if (sceTouchGetPanelInfo(SCE_TOUCH_PORT_FRONT, &info) >= 0 && info.maxAaX > info.minAaX && info.maxAaY > info.minAaY)
            w = info.maxAaX - info.minAaX + 1, h = info.maxAaY - info.minAaY + 1;
    }
    SceTouchData td;
    if (on < 0 || sceTouchPeek(SCE_TOUCH_PORT_FRONT, &td, 1) <= 0) return 0;
    if (in->buttons | in->pressed) { s = (OskMenuSwipe){0}; return 0; } /* a hand busy with the buttons brushes the screen */
    const int one = td.reportNum == 1;
    return osk_menu_swipe(&s, (int)td.reportNum, one ? td.report[0].id : 0, one ? td.report[0].x * 960 / w : 0, one ? td.report[0].y * 544 / h : 0,
                          mode == OSK_SWIPE_PLAY ? OSK_SWIPE_FAR_PLAY : OSK_SWIPE_FAR_MENU, sceKernelGetProcessTimeWide());
}
