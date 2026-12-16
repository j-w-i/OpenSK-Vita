/* Job system: fixed worker threads, bounded lock-free MPMC queue, completion counters.
 * The implementation lives in engine/platform/jobs.c (only platform creates threads), so link
 * osk_platform to use it.
 *
 * - osk_jobs_submit never blocks and never drops: if the queue is full or the system is not
 *   initialised, the job runs immediately on the calling thread.
 * - osk_jobs_wait runs queued jobs (any counter) on the calling thread while it waits.
 * - Jobs may submit jobs. A job must not wait on its own counter. A wait inside a job runs other
 *   jobs on the same stack (workers have 64 KiB), so keep nesting shallow. */
#ifndef OSK_CORE_JOBS_H
#define OSK_CORE_JOBS_H

#include <osk/types.h>
#include <stdatomic.h>

#define OSK_JOBS_MAX_WORKERS 4
#define OSK_JOBS_QUEUE_SIZE 1024 /* power of two */

typedef void (*OskJobFn)(void *arg);

/* Zero-initialise before first use. Reusable after osk_jobs_wait returns. */
typedef struct OskJobCounter {
#if defined(__cplusplus) && !defined(__clang__) && __cplusplus <= 202002L
    /* g++ before C++23 has no C atomics: same size and alignment (host tests that include this from C++) */
    alignas(int) volatile int pending;
#else
    atomic_int pending;
#endif
} OskJobCounter;

/* `workers` is clamped to OSK_JOBS_MAX_WORKERS; 0 = everything runs on the waiting thread.
 * Vita: workers are pinned round-robin to cores 1 and 2. */
OskResult osk_jobs_init(u32 workers);
/* Drains the queue, then stops and joins the workers. */
void osk_jobs_shutdown(void);
/* `counter` may be NULL (fire and forget). */
void osk_jobs_submit(OskJobFn fn, void *arg, OskJobCounter *counter);
void osk_jobs_wait(OskJobCounter *counter);
u32 osk_jobs_worker_count(void);
/* Jobs run inline because the queue was full (tuning signal). */
u32 osk_jobs_overflow_count(void);

/* T-CPU60 parallel-for regions (game thread only, one region at a time, not from inside a job).
 * [0, count) is cut into chunks of `grain` items; fn(ctx, begin, end) runs once per chunk, on the calling thread and on
 * up to `max_helpers` workers (helpers that wake up after the work is gone simply return). Chunks are claimed in order
 * from one atomic counter, so which thread runs a chunk varies but every chunk runs exactly once: fn must write only
 * per-item outputs. osk_jobs_par_end runs the remaining chunks on the caller, then waits for the helpers that joined;
 * after it returns no helper touches ctx. Between begin and end the caller may do unrelated work (overlap).
 * Without workers (osk_jobs_init(0) or not initialised) everything runs on the caller in chunk order. */
typedef void (*OskParForFn)(void *ctx, u32 begin, u32 end);
/* T-RT: region 0 belongs to the game thread, region 1 to the render thread (each its own; both may be open at once). */
void osk_jobs_par_begin_r(u32 region, OskParForFn fn, void *ctx, u32 count, u32 grain, u32 max_helpers);
void osk_jobs_par_end_r(u32 region);
static inline void osk_jobs_par_for_r(u32 region, OskParForFn fn, void *ctx, u32 count, u32 grain, u32 max_helpers)
{
    osk_jobs_par_begin_r(region, fn, ctx, count, grain, max_helpers);
    osk_jobs_par_end_r(region);
}
static inline void osk_jobs_par_begin(OskParForFn fn, void *ctx, u32 count, u32 grain, u32 max_helpers)
{
    osk_jobs_par_begin_r(0, fn, ctx, count, grain, max_helpers);
}
static inline void osk_jobs_par_end(void) { osk_jobs_par_end_r(0); }
/* core mask for every worker, set before osk_jobs_init (0 = worker i on core 1 + i % 2) */
extern u32 g_osk_jobs_cores;
static inline void osk_jobs_par_for(OskParForFn fn, void *ctx, u32 count, u32 grain, u32 max_helpers)
{
    osk_jobs_par_begin(fn, ctx, count, grain, max_helpers);
    osk_jobs_par_end();
}
typedef struct OskJobsParStats {
    u32 regions;        /* cumulative */
    u32 chunks;         /* cumulative chunks run */
    u32 helper_chunks;  /* of which on a worker */
    u32 wait_us;        /* cumulative caller wait in osk_jobs_par_end after its own chunks */
} OskJobsParStats;
void osk_jobs_par_stats(OskJobsParStats *out);

#endif
