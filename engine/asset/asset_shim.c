/* PRIVATE SHIM implementation, see asset_shim.h. To be deleted when core/platform land. */
#include "asset/asset_shim.h"

#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/profile.h"

/* ---------------- log / time (delegated) ---------------- */
void oskshim_log_set_level(int min_level) { osk_log_set_level(min_level); }

void oskshim_log(int level, const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    osk_log(level, "%s", buf);
}

u64 oskshim_time_us(void) { return osk_time_us(); }
void oskshim_sleep_us(u32 us) { osk_thread_sleep_us(us); }

/* ---------------- allocation ---------------- */
static atomic_uint_fast64_t g_alloc_count;

void *oskshim_alloc(size_t size) {
    atomic_fetch_add(&g_alloc_count, 1);
    size = OSK_ALIGN_UP(size ? size : 1, (size_t)64);
#ifdef _WIN32
    void *p = _aligned_malloc(size, 64);
#else
    void *p = aligned_alloc(64, size);
#endif
    if (p) memset(p, 0, size);
    return p;
}

#ifdef _WIN32
void oskshim_free(void *p) { _aligned_free(p); }
#else
void oskshim_free(void *p) { free(p); }
#endif

u64 oskshim_alloc_count(void) { return (u64)atomic_load(&g_alloc_count); }

/* ---------------- heap: first-fit, boundary tags via prev_size ---------------- */
typedef struct HeapBlock {
    u32 size;      /* including header */
    u32 prev_size; /* physical predecessor size, 0 = first */
    u32 free;
    u32 pad;
    struct HeapBlock *next_free;
    struct HeapBlock *prev_free;
} HeapBlock;
#define HEAP_HDR 32u
OSK_STATIC_ASSERT(sizeof(HeapBlock) <= HEAP_HDR, "heap header");

struct OskShimHeap {
    u8 *base;
    u32 size;
    u32 used;
    HeapBlock *free_list;
};

static void heap_unlink(OskShimHeap *h, HeapBlock *b) {
    if (b->prev_free) b->prev_free->next_free = b->next_free;
    else h->free_list = b->next_free;
    if (b->next_free) b->next_free->prev_free = b->prev_free;
    b->next_free = b->prev_free = NULL;
}

static void heap_link(OskShimHeap *h, HeapBlock *b) {
    b->prev_free = NULL;
    b->next_free = h->free_list;
    if (h->free_list) h->free_list->prev_free = b;
    h->free_list = b;
}

static HeapBlock *heap_next_phys(OskShimHeap *h, HeapBlock *b) {
    u8 *n = (u8 *)b + b->size;
    return n < h->base + h->size ? (HeapBlock *)n : NULL;
}

OskShimHeap *oskshim_heap_create(void *mem, size_t size) {
    uintptr_t p = OSK_ALIGN_UP((uintptr_t)mem, (uintptr_t)16);
    size -= (size_t)(p - (uintptr_t)mem);
    if (size < sizeof(OskShimHeap) + 2 * HEAP_HDR) return NULL;
    OskShimHeap *h = (OskShimHeap *)p;
    uintptr_t base = OSK_ALIGN_UP(p + sizeof(OskShimHeap), (uintptr_t)16);
    size_t avail = (size - (base - p)) & ~(size_t)15;
    if (avail > 0xFFFFFFF0u) avail = 0xFFFFFFF0u;
    h->base = (u8 *)base;
    h->size = (u32)avail;
    h->used = 0;
    h->free_list = NULL;
    HeapBlock *b = (HeapBlock *)h->base;
    memset(b, 0, sizeof *b);
    b->size = (u32)avail;
    b->free = 1;
    heap_link(h, b);
    return h;
}

void *oskshim_heap_alloc(OskShimHeap *h, size_t size) {
    atomic_fetch_add(&g_alloc_count, 1);
    if (!h || size == 0 || size > 0x7FFFFFFF) return NULL;
    u32 need = (u32)OSK_ALIGN_UP(size, (size_t)16) + HEAP_HDR;
    for (HeapBlock *b = h->free_list; b; b = b->next_free) {
        if (b->size < need) continue;
        heap_unlink(h, b);
        if (b->size - need >= HEAP_HDR + 64) {
            HeapBlock *r = (HeapBlock *)((u8 *)b + need);
            memset(r, 0, sizeof *r);
            r->size = b->size - need;
            r->prev_size = need;
            r->free = 1;
            HeapBlock *n = heap_next_phys(h, r);
            if (n) n->prev_size = r->size;
            b->size = need;
            heap_link(h, r);
        }
        b->free = 0;
        h->used += b->size;
        return (u8 *)b + HEAP_HDR;
    }
    return NULL;
}

void oskshim_heap_free(OskShimHeap *h, void *p) {
    if (!h || !p) return;
    HeapBlock *b = (HeapBlock *)((u8 *)p - HEAP_HDR);
    if (b->free) return;
    h->used -= b->size;
    b->free = 1;
    HeapBlock *n = heap_next_phys(h, b);
    if (n && n->free) {
        heap_unlink(h, n);
        b->size += n->size;
        HeapBlock *nn = heap_next_phys(h, b);
        if (nn) nn->prev_size = b->size;
    }
    if (b->prev_size) {
        HeapBlock *pv = (HeapBlock *)((u8 *)b - b->prev_size);
        if (pv->free) {
            heap_unlink(h, pv);
            pv->size += b->size;
            HeapBlock *nn = heap_next_phys(h, pv);
            if (nn) nn->prev_size = pv->size;
            b = pv;
        }
    }
    heap_link(h, b);
}

size_t oskshim_heap_used(const OskShimHeap *h) { return h ? h->used : 0; }

size_t oskshim_heap_largest_free(const OskShimHeap *h) {
    size_t m = 0;
    for (HeapBlock *b = h ? h->free_list : NULL; b; b = b->next_free)
        if (b->size - HEAP_HDR > m) m = b->size - HEAP_HDR;
    return m;
}

/* ---------------- threads / sync / files (delegated to platform) ---------------- */
typedef struct ShimTramp { OskShimThreadFn fn; void *arg; } ShimTramp;
static ShimTramp g_tramp[OSK_THREAD_MAX];
static atomic_uint g_tramp_next;

static int shim_thread_entry(void *p) {
    ShimTramp *t = (ShimTramp *)p;
    t->fn(t->arg);
    return 0;
}

OskResult oskshim_thread_create(OskShimThread *t, const char *name, OskShimThreadFn fn, void *arg, int priority,
                                u32 core_mask, u32 stack_size) {
    ShimTramp *tr = &g_tramp[atomic_fetch_add(&g_tramp_next, 1) % OSK_THREAD_MAX];
    tr->fn = fn;
    tr->arg = arg;
    t->t = osk_thread_create(name, shim_thread_entry, tr, priority, core_mask, stack_size);
    return t->t ? OSK_OK : OSK_ERR_GENERIC;
}
void oskshim_thread_join(OskShimThread *t) { if (t->t) { osk_thread_join(t->t); t->t = NULL; } }
void oskshim_mutex_init(OskShimMutex *m) { osk_mutex_init(&m->m); }
void oskshim_mutex_destroy(OskShimMutex *m) { osk_mutex_destroy(&m->m); }
void oskshim_mutex_lock(OskShimMutex *m) { osk_mutex_lock(&m->m); }
void oskshim_mutex_unlock(OskShimMutex *m) { osk_mutex_unlock(&m->m); }
void oskshim_sema_init(OskShimSema *s, int initial) { osk_sem_init(&s->s, (u32)initial); }
void oskshim_sema_destroy(OskShimSema *s) { osk_sem_destroy(&s->s); }
void oskshim_sema_wait(OskShimSema *s) { osk_sem_wait(&s->s); }
void oskshim_sema_signal(OskShimSema *s) { osk_sem_signal(&s->s, 1); }
OskResult oskshim_file_open(OskShimFile *f, const char *path) { return osk_file_open(&f->f, path); }
s64 oskshim_file_size(OskShimFile *f) { return (s64)osk_file_size(&f->f); }
s64 oskshim_file_read_at(OskShimFile *f, void *dst, u32 size, u64 offset) {
    s64 n = osk_file_read_at(&f->f, offset, dst, size);
    return (n >= 0 && n != (s64)size) ? OSK_ERR_IO : n;
}
void oskshim_file_close(OskShimFile *f) { osk_file_close(&f->f); }
