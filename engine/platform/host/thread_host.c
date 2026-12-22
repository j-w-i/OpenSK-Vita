#include "platform/thread.h"
#include "core/log.h"
#include "core/mem.h"

#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdio.h>
#include <sys/time.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#endif

struct OskThread {
    atomic_int in_use;
    pthread_t handle;
    OskThreadFn fn;
    void *arg;
    int result;
    u32 stack;
};

static OskThread s_threads[OSK_THREAD_MAX];

static void *trampoline(void *p)
{
    OskThread *t = p;
    t->result = t->fn(t->arg);
    return NULL;
}

OskThread *osk_thread_create(const char *name, OskThreadFn fn, void *arg, int priority,
                             u32 core_mask, u32 stack_size)
{
    (void)priority;
    if (!fn || (core_mask & ~OSK_CORE_ALL))
        return NULL;
    OskThread *t = NULL;
    for (int i = 0; i < OSK_THREAD_MAX && !t; i++) {
        int expected = 0;
        if (atomic_compare_exchange_strong(&s_threads[i].in_use, &expected, 1))
            t = &s_threads[i];
    }
    if (!t) {
        OSK_LOGE("thread %s: no free record", name);
        return NULL;
    }
    t->fn = fn;
    t->arg = arg;
    t->result = 0;
    t->stack = stack_size ? stack_size : OSK_THREAD_DEFAULT_STACK;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
#ifdef OSK_QEMU_USER
    /* scripts/arm32_tests.sh: the Vita's own size, so a thread that needs more faults there too (4 KiB for glibc's thread record) */
    pthread_attr_setstacksize(&attr, t->stack + 4096u);
#else
    /* Host libc needs more stack than the Vita budget figure; never go below 512 KiB. */
    pthread_attr_setstacksize(&attr, t->stack < 512u * 1024u ? 512u * 1024u : t->stack);
#endif
    int rc = pthread_create(&t->handle, &attr, trampoline, t);
    pthread_attr_destroy(&attr);
    if (rc != 0) {
        OSK_LOGE("thread %s: pthread_create failed (%d)", name, rc);
        atomic_store(&t->in_use, 0);
        return NULL;
    }
    osk_mem_track(OSK_MEM_CORE, (ptrdiff_t)t->stack);
    return t;
}

int osk_thread_join(OskThread *t)
{
    if (!t)
        return 0;
    pthread_join(t->handle, NULL);
    int result = t->result;
    osk_mem_track(OSK_MEM_CORE, -(ptrdiff_t)t->stack);
    atomic_store(&t->in_use, 0);
    return result;
}

#ifdef _WIN32
/* winpthreads' nanosleep rounds down to whole milliseconds, so a 100 us sleep became Sleep(0) and
 * polling loops that count iterations ran out early. A high-resolution waitable timer keeps the
 * requested length (Windows 10 1803+); older systems fall back to whole milliseconds, rounded up. */
void osk_thread_sleep_us(u32 us)
{
    static __thread HANDLE timer;
    static __thread int tried;
    if (!tried) {
        tried = 1;
        timer = CreateWaitableTimerExW(NULL, NULL, 0x00000002 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */,
                                       TIMER_ALL_ACCESS);
    }
    if (timer) {
        LARGE_INTEGER due;
        due.QuadPart = -(LONGLONG)us * 10; /* relative, 100 ns units */
        if (SetWaitableTimer(timer, &due, 0, NULL, NULL, FALSE)) {
            WaitForSingleObject(timer, INFINITE);
            return;
        }
    }
    Sleep(us ? (us + 999u) / 1000u : 0);
}
#else
void osk_thread_sleep_us(u32 us)
{
    struct timespec ts = { (time_t)(us / 1000000u), (long)(us % 1000000u) * 1000 };
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
    }
}
#endif

void osk_thread_yield(void) { sched_yield(); }
void osk_thread_describe(const OskThread *t, char *out, u32 cap) { (void)t; if (cap) out[0] = 0; }
int osk_thread_set_cores(OskThread *t, u32 core_mask) { (void)t; (void)core_mask; return -1; }
int osk_thread_current_core(void) { return -1; }
int osk_thread_set_current_cores(u32 core_mask) { (void)core_mask; return -1; }

int osk_core3_probe(char *why, u32 cap)
{
    if (why && cap)
        snprintf(why, cap, "not a Vita");
    return 0;
}

/* ---- primitives ---- */
OSK_STATIC_ASSERT(sizeof(pthread_mutex_t) <= sizeof(OskMutex), "mutex storage");

void osk_mutex_init(OskMutex *m) { pthread_mutex_init((pthread_mutex_t *)m, NULL); }
void osk_mutex_destroy(OskMutex *m) { pthread_mutex_destroy((pthread_mutex_t *)m); }
void osk_mutex_lock(OskMutex *m) { pthread_mutex_lock((pthread_mutex_t *)m); }
int osk_mutex_trylock(OskMutex *m) { return pthread_mutex_trylock((pthread_mutex_t *)m) == 0; }
void osk_mutex_unlock(OskMutex *m) { pthread_mutex_unlock((pthread_mutex_t *)m); }

/* Semaphores and events share a mutex + condition + counter. */
typedef struct Waitable {
    pthread_mutex_t mutex;
    pthread_cond_t cond;
    u32 count;
    int manual;
} Waitable;

OSK_STATIC_ASSERT(sizeof(Waitable) <= sizeof(OskSemaphore), "semaphore storage");
OSK_STATIC_ASSERT(sizeof(Waitable) <= sizeof(OskEvent), "event storage");

static void waitable_init(Waitable *w, u32 count, int manual)
{
    pthread_mutex_init(&w->mutex, NULL);
    pthread_cond_init(&w->cond, NULL);
    w->count = count;
    w->manual = manual;
}

static void waitable_destroy(Waitable *w)
{
    pthread_cond_destroy(&w->cond);
    pthread_mutex_destroy(&w->mutex);
}

/* timeout_us < 0: wait forever. `consume` removes one unit on success. */
static int waitable_wait(Waitable *w, s64 timeout_us, int consume)
{
    struct timespec until = { 0, 0 };
    if (timeout_us >= 0) {
        struct timeval now;
        gettimeofday(&now, NULL);
        s64 ns = (s64)now.tv_usec * 1000 + timeout_us * 1000;
        until.tv_sec = now.tv_sec + (time_t)(ns / 1000000000);
        until.tv_nsec = (long)(ns % 1000000000);
    }
    pthread_mutex_lock(&w->mutex);
    int ok = 1;
    while (!w->count) {
        if (timeout_us < 0)
            pthread_cond_wait(&w->cond, &w->mutex);
        else if (pthread_cond_timedwait(&w->cond, &w->mutex, &until) == ETIMEDOUT) {
            ok = w->count != 0;
            break;
        }
    }
    if (ok && consume)
        w->count--;
    pthread_mutex_unlock(&w->mutex);
    return ok;
}

void osk_sem_init(OskSemaphore *s, u32 initial) { waitable_init((Waitable *)s, initial, 0); }
void osk_sem_destroy(OskSemaphore *s) { waitable_destroy((Waitable *)s); }

void osk_sem_signal(OskSemaphore *s, u32 count)
{
    Waitable *w = (Waitable *)s;
    pthread_mutex_lock(&w->mutex);
    w->count += count;
    if (count == 1)
        pthread_cond_signal(&w->cond);
    else
        pthread_cond_broadcast(&w->cond);
    pthread_mutex_unlock(&w->mutex);
}

void osk_sem_wait(OskSemaphore *s) { waitable_wait((Waitable *)s, -1, 1); }
int osk_sem_wait_timeout(OskSemaphore *s, u32 us) { return waitable_wait((Waitable *)s, us, 1); }

void osk_event_init(OskEvent *e, int manual_reset) { waitable_init((Waitable *)e, 0, manual_reset); }
void osk_event_destroy(OskEvent *e) { waitable_destroy((Waitable *)e); }

void osk_event_set(OskEvent *e)
{
    Waitable *w = (Waitable *)e;
    pthread_mutex_lock(&w->mutex);
    w->count = 1;
    if (w->manual)
        pthread_cond_broadcast(&w->cond);
    else
        pthread_cond_signal(&w->cond);
    pthread_mutex_unlock(&w->mutex);
}

void osk_event_reset(OskEvent *e)
{
    Waitable *w = (Waitable *)e;
    pthread_mutex_lock(&w->mutex);
    w->count = 0;
    pthread_mutex_unlock(&w->mutex);
}

void osk_event_wait(OskEvent *e)
{
    Waitable *w = (Waitable *)e;
    waitable_wait(w, -1, !w->manual);
}

int osk_event_wait_timeout(OskEvent *e, u32 us)
{
    Waitable *w = (Waitable *)e;
    return waitable_wait(w, us, !w->manual);
}
