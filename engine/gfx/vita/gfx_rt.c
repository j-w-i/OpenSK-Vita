/* T-RT render thread: one frame's scene (begin_frame, submit, UI flush, end_frame) runs on its own core while the game
 * thread builds the next frame's draw list.
 *   game thread:    ... osk_gfx_rt_sync() | streaming, residency, gfx setters, UI record | osk_gfx_rt_kick() | next frame ...
 *   render thread:                                                                        | begin .. submit .. end |
 * The kicked list lives in frame memory, which stays valid for one more osk_frame_next. Every gfx entry point that creates
 * or destroys GPU objects calls osk_gfx_rt_sync first, so the object tables and pools never change under the render
 * thread. World memory the list points to: core/frame.h osk_render_sync. */
#include "gfx_internal.h"

#include <psp2/kernel/threadmgr.h>
#include <stdatomic.h>

#include "core/frame.h"
#include "core/log.h"
#include "platform/thread.h"

static struct {
    int on;
    atomic_int busy;
    atomic_int publish;        /* end_frame ran on the render thread: the game thread publishes its stats (gfx_publish_frame) */
    _Atomic SceUID tid;
    OskSemaphore go;
    OskEvent idle;
    OskFrameView view;
    OskDrawList list;
    int over;                  /* osk_gfx_rt_over, for the next kick */
    OskFrameView over_view;
    OskDrawList over_list;
    u32 busy_us, wait_us;      /* last frame's */
    u32 wait_acc;
} RT;

static int rt_main(void *arg) {
    (void)arg;
    atomic_store_explicit(&RT.tid, sceKernelGetThreadId(), memory_order_release);
    for (;;) {
        osk_sem_wait(&RT.go);
        u64 t0 = gfx_time_us();
        gfx_shadow_set_inputs(&RT.view, &RT.list);
        osk_gfx_begin_frame();
        osk_gfx_submit(&RT.view, &RT.list);
        if (RT.over) osk_gfx_submit_over(&RT.over_view, &RT.over_list);
        RT.over = 0;
        osk_gfx_end_frame();
        RT.busy_us = (u32)(gfx_time_us() - t0);
        atomic_store_explicit(&RT.busy, 0, memory_order_release);
        osk_event_set(&RT.idle);
    }
    return 0;
}

static int gfx_rt_busy(void) {
    return RT.on && atomic_load_explicit(&RT.busy, memory_order_acquire) != 0;
}

int osk_gfx_rt_start(u32 core_mask, int priority) {
    if (RT.on) return 1;
    osk_sem_init(&RT.go, 0);
    osk_event_init(&RT.idle, 1);
    osk_event_set(&RT.idle);
    if (!osk_thread_create("osk_render", rt_main, NULL, priority, core_mask, 256u * 1024u)) return 0;
    RT.on = 1;
    g_osk_render_sync = osk_gfx_rt_sync;
    g_osk_render_busy = gfx_rt_busy;
    return 1;
}

int osk_gfx_rt_on(void) { return RT.on; }

/* 1 on the thread that owns the open scene: when T-RT is off or idle (RT.busy == 0, after osk_gfx_rt_sync), serial
 * frames (title/startup menu, pause/inventory/map/magic/skills/loading/boot splash) run directly on the game thread;
 * while a kicked T-RT frame is in flight (RT.busy != 0), only the render thread (RT.tid) owns the scene. */
int gfx_rt_render_side(void) {
    if (!RT.on) return 1;
    if (!atomic_load_explicit(&RT.busy, memory_order_acquire)) return 1;
    return sceKernelGetThreadId() == atomic_load_explicit(&RT.tid, memory_order_acquire);
}

void gfx_rt_frame_done(void) {
    if (RT.on && sceKernelGetThreadId() == atomic_load_explicit(&RT.tid, memory_order_acquire))
        atomic_store_explicit(&RT.publish, 1, memory_order_relaxed);
    else
        gfx_publish_frame();
}

void osk_gfx_rt_sync(void) {
    if (!RT.on) return;
    if (atomic_load_explicit(&RT.busy, memory_order_acquire)) {
        if (sceKernelGetThreadId() == atomic_load_explicit(&RT.tid, memory_order_acquire)) return;
        u64 t0 = gfx_time_us();
        while (atomic_load_explicit(&RT.busy, memory_order_acquire)) osk_event_wait(&RT.idle);
        RT.wait_acc += (u32)(gfx_time_us() - t0);
    }
    /* the render thread is idle (its busy = 0 store released the frame): publish what it finished */
    if (atomic_load_explicit(&RT.publish, memory_order_relaxed) && atomic_exchange_explicit(&RT.publish, 0, memory_order_acquire))
        gfx_publish_frame();
}

int osk_gfx_rt_record(void) {
    if (!RT.on) return 0;
    osk_gfx_rt_sync();
    return gfx_text_record_begin();
}

void osk_gfx_rt_over(const OskFrameView *view, const OskDrawList *list) {
    osk_gfx_rt_sync();
    RT.over_view = *view;
    RT.over_list = *list;
    RT.over = 1;
}
void osk_gfx_rt_kick(const OskFrameView *view, const OskDrawList *list) {
    osk_gfx_rt_sync();
    gfx_text_record_end();
    RT.view = *view;
    RT.list = *list;
    RT.wait_us = RT.wait_acc;
    RT.wait_acc = 0;
    osk_event_reset(&RT.idle);
    atomic_store_explicit(&RT.busy, 1, memory_order_release);
    osk_sem_signal(&RT.go, 1);
}

void osk_gfx_rt_times(u32 *busy_us, u32 *wait_us) {
    *busy_us = RT.busy_us;
    *wait_us = RT.wait_us;
}
