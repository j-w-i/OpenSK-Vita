/* Papyrus VM. Owner: S. See script_vm.h. */
#include "script/script_vm.h"
#include "script/script_check.h"
#include "core/fidelity.h"

#include "core/heap.h"
#include "core/log.h"
#include "core/mem.h"
#include "core/profile.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_CALL_ARGS 64
#define SLICE_INSTRUCTIONS 1024u
/* T-QUEST8: a script that polls in a loop (while !x.Is3DLoaded() ...) took the whole frame budget: in the game every native
 * call there waits for the next frame. A thread that jumped back this often in one run (one frame) goes on in the next. */
#define LOOP_CAP 64u
#define LOOP_LOG 8u

typedef struct ClassRT {
    u32 name; /* 0 = empty slot */
    u8 status; /* 1 loaded, 2 failed, 3 pending (T-P4: payload or parent requested, not resident), 4 loading, 5 released */
    u8 keep;   /* classes_trim: 1 an instance or a thread uses it, 2 a loaded class has it as parent */
    u16 total_vars;
    union { const OskScrClassHeader *h; const u8 *base; }; /* the payload starts with its header */
    u32 used;  /* osk_script_run it was last looked up in (load_class) */
    struct ClassRT *parent;
    u32 *lit; /* literal index -> string handle */
    u32 *set; /* bit per variable: a function of the class or a parent writes it (slots_written) */
    u32 saved; /* osk_script_save: where the variables of an instance of it stand with their names, 0 = none yet */
} ClassRT;

typedef struct Instance {
    ClassRT *cls; /* NULL = free */
    u32 form;
    u16 alias;
    u16 flags;  /* IN_INIT */
    u32 state;
    OskScriptValue *vars;
    u32 next; /* next instance on the same object (index + 1) */
} Instance;

/* its OnInit is queued and has not begun: a script that calls it or reads it now (the engine attaches a reference's scripts
 * when something first touches it; in the game they began long ago) waits until it has */
#define IN_INIT 1u

typedef struct Frame {
    ClassRT *cls;
    const OskScrFunc *fn;
    u32 pc;
    u32 base;
    OskScriptInst inst;
    OskScriptValue self;
} Frame;

enum { ST_FREE = 0, ST_READY, ST_WAIT_TIME, ST_WAIT_LATENT, ST_WAIT_CLASS /* T-P4: re-runs its instruction */,
       ST_WAIT_REAL /* Utility.WaitMenuMode: on the real clock, which runs in menus too (osk_script_tick_real) */,
       ST_WAIT_GAME /* Utility.WaitGameTime: on vm->game_hours (game clock) */ };

typedef struct Stack {
    u8 state;
    u8 yielded;  /* T-QUEST8: done for this run (it looped LOOP_CAP times) */
    u32 loops;   /* backward jumps in this run */
    u16 gen;
    u32 nframes;
    Frame *frames;
    OskScriptValue *regs;
    double wake;
    OskScriptValue pending; /* result delivered when a wait completes */
    /* Papyrus object lock: a thread cut off in the middle of a function (instruction slice / loop cap, not a wait or a
     * latent call) keeps the object it runs on; other threads on that object wait until it gives it up */
    u32 lock_form;
    u16 lock_alias;
    u8 locked;
    u8 lt_flags;             /* OSK_SCRIPT_LATENT_* */
    u32 lt_kind, lt_a, lt_b; /* ST_WAIT_LATENT: what it waits for (osk_script_call_latent; kind 0 = not named); wake: until */
    u32 seq;                 /* start order (vm->start_seq); meaningful while `fresh` */
    OskScriptInst init;      /* runs this instance's OnInit (IN_INIT goes after its first run) */
    u8 fresh;                /* started and not run yet: calls on one object begin in the order they were made */
    u32 ord;                 /* osk_script_load: its place in 'STK2' + 1 ('STKX' entries name it) */
    OskScriptInst loads;     /* runs this instance's OnLoad / OnCellLoad / OnCellAttach (event_held) */
    double loads_t;          /* since */
    u8 timed;                /* it has waited on a clock (Utility.Wait): what it does has its time (native_pace) */
    f32 owed;                /* seconds its natives have taken in the original and here have not yet */
} Stack;
#define NO_WAKE 1e300        /* a latent wait without a time limit */

typedef struct Str {
    const char *p;
    u32 len;
    u8 used, dyn, mark;
} Str;

typedef struct Arr {
    OskScriptValue *data;
    u32 len;
    u8 used, elem, mark;
} Arr;

typedef struct Event {
    OskScriptInst inst;
    u32 name;
    u32 argc;
    OskScriptValue args[OSK_SCRIPT_MAX_EVENT_ARGS];
} Event;

/* T-P4: engine call queued until its classes are resident (per-object FIFO) */
enum { DF_ATTACH = 1, DF_EVENT, DF_EVENT_TO, DF_FRAGMENT, DF_ATTACH_NEW };
typedef struct Defer {
    u8 kind, argc;
    u16 alias;   /* DF_EVENT, DF_ATTACH_NEW: target alias; DF_FRAGMENT: fragment kind */
    u16 index;   /* DF_FRAGMENT: fragment index */
    s16 log;     /* DF_FRAGMENT: quest stage log entry (-1 = any) */
    u32 form;    /* object form id: the ordering key */
    u32 src;     /* DF_ATTACH: bindings form; DF_EVENT_TO: instance handle */
    u32 name;    /* DF_EVENT / DF_EVENT_TO: event name */
    const void *bindings;
    OskScriptValue args[OSK_SCRIPT_MAX_EVENT_ARGS];
} Defer;

typedef struct Timer {
    OskScriptInst inst;
    double when;        /* VM seconds, or game hours for game-time timers */
    f32 interval;
    u32 form;           /* with inst 0: registered on a form without scripts of its own (what listens is a quest alias it fills) */
    u8 used;
    u8 game;            /* T-QUEST2: RegisterFor(Single)UpdateGameTime (OnUpdateGameTime, game hours) */
} Timer;

typedef struct Native {
    OskScriptNativeFn fn;
    void *user;
    u32 calls;
    u8 warned;
    u8 pace; /* PACE_* */
} Native;
enum { PACE_FRAME = 1 /* it takes a frame */, PACE_ACTS = 2 /* and does something, which is more than an answer */ };

struct OskScriptVM {
    OskScriptConfig cfg;
    OskScriptObjectForClassFn obj_for_class;
    void *obj_for_class_user;
    const OskScrIndexHeader *ix;
    const u8 *ixb;
    OskHeap *heap;
    OskHeap *more[8];            /* blocks of their own once it is full (vm_alloc) */
    u8 strs_own, arrs_own;       /* ... and these two (table_grow) */
    u8 timers_own, events_own;   /* ... and these (list_grow) */
    u8 inst_own;                 /* the instance table and object map grew: they are malloc'ed (instances_make_room) */
    u8 full_logged;              /* FULL_*: each said once */
    size_t mem_total;
    /* classes */
    ClassRT *classes;
    u32 class_cap;
    /* instances + object map */
    Instance *inst;
    u32 inst_cap, inst_used, inst_free_scan;
    u64 *objmap_key;
    u32 *objmap_val; /* instance index + 1 of the list head */
    u32 objmap_cap;
    /* stacks */
    Stack *stacks;
    u32 rr;
    u32 loop_cap;                /* backward jumps a thread may make in this run (0 = any) */
    u32 loop_fn[LOOP_LOG], nloop_fn; /* functions logged for it */
    /* events */
    Event *events;
    u32 ev_head, ev_count;
    Timer *timers;
    Str *strs;
    u32 str_free_hint, strs_live;
    Arr *arrs;
    u32 arrs_live;
    Native *natives;
    Native default_native;
    double time;
    double real_time;   /* seconds, also while the game is paused in a menu (Utility.WaitMenuMode, GetCurrentRealTime) */
    u32 rng;            /* Utility.Random* state (seeded at create, saved) */
    u32 start_seq;      /* Stack.seq of the last thread started */
    u32 nlocked;        /* stacks holding an object lock */
    int menu_mode;      /* osk_script_set_menu_mode: a menu pauses the game (Utility.IsInMenuMode) */
    double game_hours;  /* T-QUEST2: game clock for game-time timers (osk_script_set_game_hours) */
    OskScriptStats st;
    u32 err_logged, defects_logged;
    u32 defect_site[32]; /* the places a defect of the data was logged from: each one once (a spell cast all day says it once) */
    const char *err_kind[16];
    u32 err_kind_n[16];
    void (*trace)(void *, u32, u32, u32);
    void (*update_relay)(void *, u32, u32); /* osk_script_set_update_relay */
    void *update_relay_user;
    void *trace_user;
    u32 bn[OSK_SCR_BN_COUNT];
    u32 ev_load[3], ev_use[3];   /* names: OnLoad .., OnActivate .. (event_held) */
    int no_gc; /* Q3: set while osk_script_load restores values (half-built stacks are not GC roots yet) */
    /* T-P4 async classes */
    int async;          /* class loads go through cfg.class_request */
    int defer_bypass;   /* running a queued call: no per-object queue check */
    u32 ntagged;        /* threads in a named latent wait */
    u32 runs;           /* osk_script_run calls (ClassRT.used) */
    int class_over;     /* a class load went over the budget since the last look */
    double trim_at;     /* real time of the next look */
    Defer *defer;       /* FIFO, linear */
    u32 defer_count;
    u32 nstacks, stacks_cap; /* threads there is memory for now / at most (the spare one comes after) */
    u64 run_deadline;   /* non-zero while osk_script_run() has a us budget; checked after native calls */
};

/* ------------------------------------------------------------------------------------------------ */
/* index / names                                                                                     */
/* ------------------------------------------------------------------------------------------------ */

const char *osk_script_name_str(const OskScriptVM *vm, u32 id) {
    if (id >= vm->ix->name_count) return "";
    const u32 *offs = (const u32 *)(vm->ixb + vm->ix->name_off_off);
    return (const char *)(vm->ixb + offs[id]);
}

static int name_eq_ci(const char *a, const char *b, u32 blen) {
    for (u32 i = 0; i < blen; i++) {
        char x = a[i], y = b[i];
        if (y >= 'A' && y <= 'Z') y = (char)(y + 32);
        if (x != y || !x) return 0;
    }
    return a[blen] == 0;
}

static u32 name_lookup(const OskScriptVM *vm, const char *s, u32 len) {
    u32 h = osk_scr_name_hash(s, len);
    const OskScrNameHash *t = (const OskScrNameHash *)(vm->ixb + vm->ix->name_hash_off);
    u32 lo = 0, hi = vm->ix->name_count;
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        if (t[mid].hash < h) lo = mid + 1; else hi = mid;
    }
    for (; lo < vm->ix->name_count && t[lo].hash == h; lo++)
        if (name_eq_ci(osk_script_name_str(vm, t[lo].id), s, len)) return t[lo].id;
    return OSK_SCR_NONE;
}

u32 osk_script_name(const OskScriptVM *vm, const char *s) { return name_lookup(vm, s, (u32)strlen(s)); }

static const OskScrNative *native_tab(const OskScriptVM *vm) { return (const OskScrNative *)(vm->ixb + vm->ix->native_off); }

u32 osk_script_native_find(const OskScriptVM *vm, const char *cls, const char *fn) {
    u32 c = osk_script_name(vm, cls), f = osk_script_name(vm, fn);
    if (c == OSK_SCR_NONE || f == OSK_SCR_NONE) return OSK_SCR_NONE;
    const OskScrNative *t = native_tab(vm);
    u32 lo = 0, hi = vm->ix->native_count;
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        if (t[mid].class_name < c || (t[mid].class_name == c && t[mid].func_name < f)) lo = mid + 1; else hi = mid;
    }
    return (lo < vm->ix->native_count && t[lo].class_name == c && t[lo].func_name == f) ? lo : OSK_SCR_NONE;
}

OskResult osk_script_bind_native(OskScriptVM *vm, const char *cls, const char *fn, OskScriptNativeFn f, void *user) {
    u32 id = osk_script_native_find(vm, cls, fn);
    if (id == OSK_SCR_NONE) return OSK_ERR_NOT_FOUND;
    vm->natives[id].fn = f;
    vm->natives[id].user = user;
    return OSK_OK;
}

OskScriptNativeFn osk_script_native_fn(const OskScriptVM *vm, const char *cls, const char *fn, void **user) {
    const u32 id = osk_script_native_find(vm, cls, fn);
    if (user) *user = id == OSK_SCR_NONE ? NULL : vm->natives[id].user;
    return id == OSK_SCR_NONE ? NULL : vm->natives[id].fn;
}
void osk_script_bind_default(OskScriptVM *vm, OskScriptNativeFn f, void *user) {
    vm->default_native.fn = f;
    vm->default_native.user = user;
}

u32 osk_script_native_count(const OskScriptVM *vm) { return vm->ix->native_count; }
u32 osk_script_native_calls(const OskScriptVM *vm, u32 id) { return id < vm->ix->native_count ? vm->natives[id].calls : 0; }
int osk_script_native_bound(const OskScriptVM *vm, u32 id) { return id < vm->ix->native_count && vm->natives[id].fn; }

const char *osk_script_native_label(const OskScriptVM *vm, u32 id, char *buf, u32 cap) {
    if (id >= vm->ix->native_count) { snprintf(buf, cap, "?"); return buf; }
    const OskScrNative *n = &native_tab(vm)[id];
    snprintf(buf, cap, "%s.%s", osk_script_name_str(vm, n->class_name), osk_script_name_str(vm, n->func_name));
    return buf;
}

/* ------------------------------------------------------------------------------------------------ */
/* memory                                                                                            */
/* ------------------------------------------------------------------------------------------------ */

/* The scripts of every reference the player has come across stay, as in the original: the main quest alone leaves 3600, a
 * whole game many times that. So nothing here has a size a long game outgrows: the heap gets further blocks, the table of
 * instances doubles (instances_make_room). */
#define MORE_HEAP (1u << 20)
#define STACKS_MOST 384u
enum { FULL_HEAP = 1, FULL_INST = 2, FULL_TIMERS = 4, FULL_EVENTS = 8, FULL_STACKS = 16 };
static void *vm_alloc(OskScriptVM *vm, size_t size) {
    void *p = osk_heap_alloc(vm->heap, size, 0);
    for (u32 i = 0; !p && i < OSK_ARRAY_COUNT(vm->more); i++) {
        if (!vm->more[i]) {
            void *mem = size < MORE_HEAP / 2 ? malloc(MORE_HEAP) : NULL;
            vm->more[i] = mem ? osk_heap_create(mem, MORE_HEAP) : NULL; /* it starts at mem */
            if (!vm->more[i]) { free(mem); break; }
            vm->mem_total += MORE_HEAP;
            osk_mem_track(OSK_MEM_SCRIPT, (ptrdiff_t)MORE_HEAP);
            OSK_LOGI("script: heap block %u added (%u KB in all)", i + 1, (unsigned)(vm->mem_total >> 10));
        }
        p = osk_heap_alloc(vm->more[i], size, 0);
    }
    if (!p && !(vm->full_logged & FULL_HEAP)) vm->full_logged |= FULL_HEAP, OSK_LOGE("script: out of memory (%u bytes wanted)", (unsigned)size);
    return p;
}
static void vm_free(OskScriptVM *vm, void *p) {
    for (u32 i = 0; i < OSK_ARRAY_COUNT(vm->more); i++)
        if (vm->more[i] && (uintptr_t)p - (uintptr_t)vm->more[i] < MORE_HEAP) { osk_heap_free(vm->more[i], p); return; }
    osk_heap_free(vm->heap, p);
}

/* ------------------------------------------------------------------------------------------------ */
/* strings / arrays                                                                                  */
/* ------------------------------------------------------------------------------------------------ */

static void gc(OskScriptVM *vm);

/* Twice the size for the string or array table, when a gc() has left it more than three quarters full. 0 = it stays. */
static int table_grow(OskScriptVM *vm, void **t, u32 *cap, u32 live, size_t row, u8 *own, const char *what) {
    if ((u64)live * 4 < (u64)*cap * 3 || *cap >= 262144u) return 0;
    void *n = calloc(*cap * 2u, row);
    if (!n) return 0;
    memcpy(n, *t, *cap * row);
    const size_t add = *own ? *cap * row : *cap * 2u * row; /* the first one stays in the VM's block */
    if (*own) free(*t);
    *t = n, *own = 1, *cap *= 2u;
    vm->mem_total += add;
    osk_mem_track(OSK_MEM_SCRIPT, (ptrdiff_t)add);
    OSK_LOGI("script: %s table -> %u (%u used)", what, *cap, live);
    return 1;
}
/* The same for the timers and the event queue, when they are full: `first` rows of the old one are left out at its start and
 * come last (the queue is a ring). Whoever holds a pointer into the table has to look it up again. */
#define LIST_MAX 16384u
static int list_grow(OskScriptVM *vm, void **t, u32 *cap, u32 first, size_t row, u8 *own, const char *what) {
    char *n = *cap >= LIST_MAX ? NULL : (char *)calloc(*cap * 2u, row);
    if (!n) return 0;
    memcpy(n, (char *)*t + first * row, (*cap - first) * row);
    memcpy(n + (*cap - first) * row, *t, first * row);
    const size_t add = *own ? *cap * row : *cap * 2u * row;
    if (*own) free(*t);
    *t = n, *own = 1, *cap *= 2u;
    vm->mem_total += add;
    osk_mem_track(OSK_MEM_SCRIPT, (ptrdiff_t)add);
    OSK_LOGI("script: %s -> %u", what, *cap);
    return 1;
}

static u32 str_slot(OskScriptVM *vm) {
    for (int pass = 0; pass < 2; pass++) {
        if (pass || vm->no_gc) table_grow(vm, (void **)&vm->strs, &vm->cfg.max_strings, vm->strs_live, sizeof(Str), &vm->strs_own, "string");
        for (u32 n = 0; n < vm->cfg.max_strings; n++) {
            u32 i = (vm->str_free_hint + n) % vm->cfg.max_strings;
            if (!vm->strs[i].used) { vm->str_free_hint = i + 1; return i + 1; }
        }
        if (pass == 0) gc(vm);
    }
    return 0;
}

static u32 str_static(OskScriptVM *vm, const char *p) {
    u32 h = str_slot(vm);
    if (!h) return 0;
    Str *s = &vm->strs[h - 1];
    s->p = p;
    s->len = (u32)strlen(p);
    s->used = 1;
    s->dyn = 0;
    vm->strs_live++;
    return h;
}

static u32 str_new(OskScriptVM *vm, const char *p, u32 len) {
    u32 h = str_slot(vm);
    if (!h) { OSK_LOGE("script: string table full"); return 0; }
    char *m = (char *)vm_alloc(vm, len + 1);
    if (!m) {
        gc(vm);
        m = (char *)vm_alloc(vm, len + 1);
        if (!m) { OSK_LOGE("script: out of heap for string (%u B)", len); return 0; }
    }
    memcpy(m, p, len);
    m[len] = 0;
    Str *s = &vm->strs[h - 1];
    s->p = m;
    s->len = len;
    s->used = 1;
    s->dyn = 1;
    vm->strs_live++;
    return h;
}

static OskScriptValue vstr(u32 handle) {
    OskScriptValue v;
    v.type = OSK_SCR_T_STRING; v.elem = 0; v.aux = 0; v.v.u = handle;
    return v;
}

static const char *str_of(const OskScriptVM *vm, OskScriptValue v) {
    if (v.type != OSK_SCR_T_STRING) return "";
    if (v.aux == 1) return osk_script_name_str(vm, v.v.u); /* state name */
    if (!v.v.u || v.v.u > vm->cfg.max_strings || !vm->strs[v.v.u - 1].used) return "";
    return vm->strs[v.v.u - 1].p;
}

const char *osk_script_string_get(const OskScriptVM *vm, OskScriptValue v) { return str_of(vm, v); }

OskScriptValue osk_script_string(OskScriptVM *vm, const char *s) { return vstr(str_new(vm, s, (u32)strlen(s))); }

static OskScriptValue type_default(u8 type, u8 elem) {
    OskScriptValue v;
    v.type = type; v.elem = elem; v.aux = 0; v.v.u = 0;
    return v;
}

static u32 arr_new(OskScriptVM *vm, u8 elem, u32 len) {
    u32 slot = 0;
    for (int pass = 0; pass < 2 && !slot; pass++) {
        if (pass || vm->no_gc) table_grow(vm, (void **)&vm->arrs, &vm->cfg.max_arrays, vm->arrs_live, sizeof(Arr), &vm->arrs_own, "array");
        for (u32 i = 0; i < vm->cfg.max_arrays; i++)
            if (!vm->arrs[i].used) { slot = i + 1; break; }
        if (!slot && pass == 0) gc(vm);
    }
    if (!slot) { OSK_LOGE("script: array table full"); return 0; }
    OskScriptValue *d = NULL;
    if (len) {
        d = (OskScriptValue *)vm_alloc(vm, len * sizeof(OskScriptValue));
        if (!d) { gc(vm); d = (OskScriptValue *)vm_alloc(vm, len * sizeof(OskScriptValue)); }
        if (!d) { OSK_LOGE("script: out of heap for array"); return 0; }
        for (u32 i = 0; i < len; i++) d[i] = type_default(elem, 0);
    }
    Arr *a = &vm->arrs[slot - 1];
    a->data = d;
    a->len = len;
    a->elem = elem;
    a->used = 1;
    vm->arrs_live++;
    return slot;
}

OskScriptValue osk_script_array_new(OskScriptVM *vm, u8 elem, u32 len) {
    OskScriptValue v = type_default(OSK_SCR_T_ARRAY, elem);
    v.v.u = arr_new(vm, elem, len);
    return v;
}

static Arr *arr_get(OskScriptVM *vm, OskScriptValue v) {
    if (v.type != OSK_SCR_T_ARRAY || !v.v.u || v.v.u > vm->cfg.max_arrays) return NULL;
    Arr *a = &vm->arrs[v.v.u - 1];
    return a->used ? a : NULL;
}

OskScriptValue *osk_script_array_data(OskScriptVM *vm, OskScriptValue arr, u32 *len) {
    Arr *a = arr_get(vm, arr);
    if (len) *len = a ? a->len : 0;
    return a ? a->data : NULL;
}

static void mark_value(OskScriptVM *vm, const OskScriptValue *v) {
    if (v->type == OSK_SCR_T_STRING && v->aux == 0 && v->v.u && v->v.u <= vm->cfg.max_strings) {
        vm->strs[v->v.u - 1].mark = 1;
    } else if (v->type == OSK_SCR_T_ARRAY && v->v.u && v->v.u <= vm->cfg.max_arrays) {
        Arr *a = &vm->arrs[v->v.u - 1];
        if (a->used && !a->mark) {
            a->mark = 1;
            for (u32 i = 0; i < a->len; i++) mark_value(vm, &a->data[i]);
        }
    }
}

/* the threads beyond the first ones, once the last of them are done (their generation stays: an old id finds nothing) */
static void stacks_trim(OskScriptVM *vm) {
    while (vm->nstacks > vm->cfg.max_stacks && vm->stacks[vm->nstacks - 1].state == ST_FREE) {
        Stack *st = &vm->stacks[--vm->nstacks];
        vm_free(vm, st->frames), vm_free(vm, st->regs);
        st->frames = NULL, st->regs = NULL;
    }
    if (vm->nstacks < vm->stacks_cap) vm->full_logged &= (u8)~FULL_STACKS;
}

static void gc(OskScriptVM *vm) {
    if (vm->no_gc) return;
    vm->st.gc_runs++;
    for (u32 i = 0; i < vm->cfg.max_strings; i++) vm->strs[i].mark = 0;
    for (u32 i = 0; i < vm->cfg.max_arrays; i++) vm->arrs[i].mark = 0;
    for (u32 i = 0; i < vm->inst_cap; i++) {
        Instance *in = &vm->inst[i];
        if (!in->cls) continue;
        for (u32 k = 0; k < in->cls->total_vars; k++) mark_value(vm, &in->vars[k]);
    }
    for (u32 s = 0; s <= vm->nstacks; s++) {
        Stack *st = &vm->stacks[s < vm->nstacks ? s : vm->stacks_cap]; /* the spare one too */
        if (st->state == ST_FREE || !st->nframes) continue;
        Frame *top = &st->frames[st->nframes - 1];
        u32 n = top->base + top->fn->reg_count;
        for (u32 k = 0; k < n; k++) mark_value(vm, &st->regs[k]);
        for (u32 f = 0; f < st->nframes; f++) mark_value(vm, &st->frames[f].self);
        mark_value(vm, &st->pending);
    }
    for (u32 e = 0; e < vm->ev_count; e++) {
        Event *ev = &vm->events[(vm->ev_head + e) % vm->cfg.max_events];
        for (u32 k = 0; k < ev->argc; k++) mark_value(vm, &ev->args[k]);
    }
    for (u32 d = 0; d < vm->defer_count; d++)
        for (u32 k = 0; k < vm->defer[d].argc; k++) mark_value(vm, &vm->defer[d].args[k]);
    for (u32 i = 0; i < vm->cfg.max_strings; i++) {
        Str *s = &vm->strs[i];
        if (s->used && s->dyn && !s->mark) {
            vm_free(vm, (void *)s->p);
            s->used = 0;
            s->p = NULL;
            vm->strs_live--;
        }
    }
    for (u32 i = 0; i < vm->cfg.max_arrays; i++) {
        Arr *a = &vm->arrs[i];
        if (a->used && !a->mark) {
            if (a->data) vm_free(vm, a->data);
            a->used = 0;
            a->data = NULL;
            vm->arrs_live--;
        }
    }
}

/* ------------------------------------------------------------------------------------------------ */
/* classes                                                                                           */
/* ------------------------------------------------------------------------------------------------ */

/* The index is used where the pak loaded it: its class rows (u64 key) need not sit on an 8 byte boundary, so they are
 * copied out, never pointed at. 1 = found. */
static int class_dir(const OskScriptVM *vm, u32 name, OskScrClassDir *out) {
    const u8 *d = vm->ixb + vm->ix->class_off;
    u32 lo = 0, hi = vm->ix->class_count;
    while (lo < hi) {
        const u32 mid = (lo + hi) / 2;
        u32 n;
        memcpy(&n, d + (size_t)mid * sizeof *out + offsetof(OskScrClassDir, name), sizeof n);
        if (n < name) lo = mid + 1; else hi = mid;
    }
    if (lo >= vm->ix->class_count) return 0;
    memcpy(out, d + (size_t)lo * sizeof *out, sizeof *out);
    return out->name == name;
}

static ClassRT *class_slot(OskScriptVM *vm, u32 name, int create) {
    u32 mask = vm->class_cap - 1;
    for (u32 i = (name * 2654435761u) & mask, n = 0; n < vm->class_cap; i = (i + 1) & mask, n++) {
        if (vm->classes[i].name == name) return &vm->classes[i];
        if (!vm->classes[i].name) {
            if (!create) return NULL;
            vm->classes[i].name = name;
            return &vm->classes[i];
        }
    }
    return NULL;
}

/* Returns the loaded class, or NULL when it is missing / bad (status 2) or, in async mode, not resident yet (status 3:
 * requested from the loader; call again later). Resumable: the payload is kept once obtained, a parent still pending
 * keeps the class pending. */
static ClassRT *load_class(OskScriptVM *vm, u32 name, int depth) {
    if (!name || name == OSK_SCR_NONE || depth > 64) return NULL;
    ClassRT *c = class_slot(vm, name, 1);
    if (!c) { OSK_LOGE("script: class table full"); return NULL; }
    if (c->status == 1) { c->used = vm->runs; return c; }
    if (c->status == 2 || c->status == 4) return NULL; /* failed / cycle */
    if (c->status == 5) { c->status = 0; vm->st.class_reloads++; }
    OskScrClassDir d;
    if (!class_dir(vm, name, &d) || !vm->cfg.load_class) { c->status = 2; return NULL; }
    if (!c->h) {
        if (vm->async && vm->cfg.class_request && !vm->cfg.class_request(vm->cfg.loader_user, name, d.key)) {
            if (c->status != 3) vm->st.class_requests++;
            c->status = 3;
            return NULL;
        }
        u32 size = 0;
        const OskScrClassHeader *h = (const OskScrClassHeader *)vm->cfg.load_class(vm->cfg.loader_user, name, d.key, &size);
        const char *bad = osk_scr_check_class(h, size);
        if (bad) {
            OSK_LOGE("script: bad class payload for %s (%s, size %u, magic %08x version %u hsize %u)",
                     osk_script_name_str(vm, name), h ? bad : "no payload", (unsigned)size,
                     h && size >= 12 ? (unsigned)h->magic : 0u, h && size >= 12 ? (unsigned)h->version : 0u,
                     h && size >= 12 ? (unsigned)h->size : 0u);
            c->status = 2;
            return NULL;
        }
        c->h = h;
        vm->st.class_bytes += h->size;
        if (vm->st.class_bytes > vm->st.class_bytes_peak) vm->st.class_bytes_peak = vm->st.class_bytes;
        if (vm->cfg.class_budget && vm->cfg.release_class && vm->st.class_bytes > vm->cfg.class_budget) vm->class_over = 1;
    }
    c->status = 4;
    ClassRT *parent = NULL;
    if (c->h->parent) {
        parent = load_class(vm, c->h->parent, depth + 1);
        ClassRT *pc = parent ? NULL : class_slot(vm, c->h->parent, 0);
        if (pc && pc->status == 3) { c->status = 3; return NULL; } /* parent requested: retry later */
    }
    if (parent && c->h->var_base != parent->total_vars) { /* (its variables would lie over the parent's) */
        OSK_LOGE("script: %s does not fit its parent %s", osk_script_name_str(vm, name), osk_script_name_str(vm, c->h->parent));
        c->status = 2;
        return NULL;
    }
    c->parent = parent;
    c->total_vars = (u16)(c->h->var_base + c->h->var_count);
    if (c->h->str_count) {
        c->lit = (u32 *)vm_alloc(vm, c->h->str_count * sizeof(u32));
        if (!c->lit) { OSK_LOGE("script: out of heap loading %s", osk_script_name_str(vm, name)); c->status = 2; return NULL; }
        const u32 *offs = (const u32 *)(c->base + c->h->str_off);
        for (u32 i = 0; i < c->h->str_count; i++) c->lit[i] = str_static(vm, (const char *)(c->base + offs[i]));
    }
    c->status = 1;
    c->used = vm->runs;
    vm->st.classes_loaded++;
    return c;
}

/* Gives the payload of a class nobody uses back. Its string literals live in the payload: those some variable, register,
 * event or array still holds (marked by the gc() of this pass) become strings of their own under the same handle. Returns the
 * bytes released, 0 when there was no memory for those. */
static u32 class_release(OskScriptVM *vm, ClassRT *c) {
    const u32 n = c->lit ? c->h->str_count : 0;
    for (u32 i = 0; i < n; i++) {
        Str *t = c->lit[i] ? &vm->strs[c->lit[i] - 1] : NULL;
        if (!t || !t->mark) continue;
        char *m = (char *)vm_alloc(vm, t->len + 1);
        if (!m) {
            const u32 *offs = (const u32 *)(c->base + c->h->str_off);
            for (u32 k = 0; k < i; k++) {
                Str *q = c->lit[k] ? &vm->strs[c->lit[k] - 1] : NULL;
                if (!q || !q->mark) continue;
                vm_free(vm, (void *)q->p);
                q->p = (const char *)(c->base + offs[k]);
                q->dyn = 0;
            }
            return 0;
        }
        memcpy(m, t->p, t->len + 1);
        t->p = m;
        t->dyn = 1;
    }
    for (u32 i = 0; i < n; i++) {
        Str *t = c->lit[i] ? &vm->strs[c->lit[i] - 1] : NULL;
        if (!t || t->mark) continue;
        t->used = 0;
        t->p = NULL;
        vm->strs_live--;
    }
    if (c->lit) vm_free(vm, c->lit);
    if (c->set) vm_free(vm, c->set);
    c->set = NULL;
    const u32 size = c->h->size;
    OskScrClassDir d;
    const int known = class_dir(vm, c->name, &d);
    c->lit = NULL;
    c->h = NULL;
    c->parent = NULL;
    c->total_vars = 0;
    c->status = 5; /* the slot stays (the table is probed linearly) */
    vm->st.class_bytes -= size;
    vm->st.class_evictions++;
    vm->st.classes_loaded--;
    vm->cfg.release_class(vm->cfg.loader_user, c->name, known ? d.key : 0);
    return size;
}

/* Releases up to `max` classes while more than `target` bytes are loaded; only ones not looked up for `age` runs. */
static size_t classes_trim(OskScriptVM *vm, size_t target, u32 max, u32 age) {
    if (!vm->cfg.release_class || vm->no_gc || vm->st.class_bytes <= target) return 0;
    for (u32 i = 0; i < vm->class_cap; i++) vm->classes[i].keep = 0;
    for (u32 i = 0; i < vm->inst_cap; i++)
        for (ClassRT *c = vm->inst[i].cls; c && !(c->keep & 1); c = c->parent) c->keep |= 1, c->used = vm->runs;
    for (u32 i = 0; i <= vm->nstacks; i++) {
        const Stack *st = &vm->stacks[i < vm->nstacks ? i : vm->stacks_cap];
        for (u32 f = 0; st->state != ST_FREE && f < st->nframes; f++)
            for (ClassRT *c = st->frames[f].cls; c && !(c->keep & 1); c = c->parent) c->keep |= 1, c->used = vm->runs;
    }
    size_t freed = 0;
    int marked = 0;
    for (u32 n = 0; n < max && vm->st.class_bytes > target; n++) {
        ClassRT *lru = NULL;
        for (u32 i = 0; i < vm->class_cap; i++) vm->classes[i].keep &= 1;
        for (u32 i = 0; i < vm->class_cap; i++)
            if (vm->classes[i].status == 1 && vm->classes[i].parent) vm->classes[i].parent->keep |= 2;
        for (u32 i = 0; i < vm->class_cap; i++) {
            ClassRT *c = &vm->classes[i];
            if (c->status != 1 || c->keep || vm->runs - c->used < age) continue;
            if (!lru || vm->runs - c->used > vm->runs - lru->used) lru = c;
        }
        if (!lru) break;
        if (!marked) { gc(vm); marked = 1; } /* which literals are still held */
        const u32 got = class_release(vm, lru);
        if (!got) break;
        freed += got;
    }
    return freed;
}
size_t osk_script_trim_classes(OskScriptVM *vm, size_t target) { return vm ? classes_trim(vm, target, vm->class_cap, 0) : 0; }
int osk_script_class_loaded(const OskScriptVM *vm, u32 name) {
    const ClassRT *c = class_slot((OskScriptVM *)vm, name, 0);
    return c && c->status == 1;
}

/* T-P4: 1 = class loaded (or failed for good: callers then behave as without async loading), 0 = still loading */
static int class_ready(OskScriptVM *vm, u32 name) {
    if (load_class(vm, name, 0)) return 1;
    ClassRT *c = class_slot(vm, name, 0);
    return !(c && c->status == 3);
}

static int class_pending(OskScriptVM *vm, u32 name) {
    ClassRT *c = class_slot(vm, name, 0);
    return c && c->status == 3;
}

/* T-P4: object has queued engine calls (its scripts are still attaching) */
static int obj_deferred(const OskScriptVM *vm, u32 form) {
    if (vm->defer_bypass) return 0;
    for (u32 i = 0; i < vm->defer_count; i++)
        if (vm->defer[i].form == form) return 1;
    return 0;
}

static inline const OskScrTypeRef *typeref(const ClassRT *c, u32 idx) {
    return &((const OskScrTypeRef *)(c->base + c->h->type_off))[idx];
}
static inline const OskScrFunc *funcs(const ClassRT *c) { return (const OskScrFunc *)(c->base + c->h->func_off); }
static inline const u32 *code(const ClassRT *c) { return (const u32 *)(c->base + c->h->code_off); }

static const OskScrState *find_state(const ClassRT *c, u32 state) {
    const OskScrState *s = (const OskScrState *)(c->base + c->h->state_off);
    u32 lo = 0, hi = c->h->state_count;
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        if (s[mid].name < state) lo = mid + 1; else hi = mid;
    }
    return (lo < c->h->state_count && s[lo].name == state) ? &s[lo] : NULL;
}

static const OskScrFunc *state_method(const ClassRT *c, const OskScrState *s, u32 name) {
    if (!s) return NULL;
    const OskScrMethod *m = (const OskScrMethod *)(c->base + s->method_off);
    u32 lo = 0, hi = s->method_count;
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        if (m[mid].name < name) lo = mid + 1; else hi = mid;
    }
    return (lo < s->method_count && m[lo].name == name) ? &funcs(c)[m[lo].func] : NULL;
}

/* State-aware lookup (Papyrus): the current state is looked for through the whole class chain (a parent's state of
 * that name overrides a derived class's empty-state function), then the empty state from the most derived class. */
static const OskScrFunc *find_method(ClassRT *c, u32 state, u32 name, ClassRT **owner) {
    if (state) {
        ClassRT *k = c;
        for (int d = 0; k && d < 64; k = k->parent, d++) {
            const OskScrFunc *f = state_method(k, find_state(k, state), name);
            if (f) { *owner = k; return f; }
        }
    }
    for (int d = 0; c && d < 64; c = c->parent, d++) {
        const OskScrFunc *f = state_method(c, find_state(c, 0), name);
        if (f) { *owner = c; return f; }
    }
    return NULL;
}

static const OskScrProp *find_prop(ClassRT *c, u32 name, ClassRT **owner) {
    for (int d = 0; c && d < 64; c = c->parent, d++) {
        const OskScrProp *p = (const OskScrProp *)(c->base + c->h->prop_off);
        u32 lo = 0, hi = c->h->prop_count;
        while (lo < hi) {
            u32 mid = (lo + hi) / 2;
            if (p[mid].name < name) lo = mid + 1; else hi = mid;
        }
        if (lo < c->h->prop_count && p[lo].name == name) { *owner = c; return &p[lo]; }
    }
    return NULL;
}

static int class_is_a(const ClassRT *c, u32 name) {
    for (int d = 0; c && d < 64; c = c->parent, d++)
        if (c->name == name) return 1;
    return 0;
}

/* ------------------------------------------------------------------------------------------------ */
/* instances                                                                                         */
/* ------------------------------------------------------------------------------------------------ */

static inline u64 obj_key(u32 form, u16 alias) { return ((u64)alias << 32) | form | (1ull << 63); }

static u32 *objmap_slot(OskScriptVM *vm, u32 form, u16 alias, int create) {
    u64 k = obj_key(form, alias);
    u32 mask = vm->objmap_cap - 1;
    u32 i = (u32)((k * 0x9E3779B97F4A7C15ull) >> 40) & mask;
    for (u32 n = 0; n < vm->objmap_cap; i = (i + 1) & mask, n++) {
        if (vm->objmap_key[i] == k) return &vm->objmap_val[i];
        if (!vm->objmap_key[i]) {
            if (!create) return NULL;
            vm->objmap_key[i] = k;
            vm->objmap_val[i] = 0;
            return &vm->objmap_val[i];
        }
    }
    return NULL;
}

/* Between runs and while a save loads (nobody holds a pointer into the table then): twice the size once `used` instances
 * take three quarters of it. */
#define INST_MAX 65536u
static void instances_make_room(OskScriptVM *vm, u32 used) {
    u32 cap = vm->inst_cap;
    while ((u64)used * 4 >= (u64)cap * 3 && cap < INST_MAX) cap *= 2;
    if (cap == vm->inst_cap) return;
    u32 map = 1;
    while (map < cap * 2) map <<= 1;
    Instance *t = (Instance *)calloc(cap, sizeof *t);
    u64 *key = (u64 *)calloc(map, sizeof *key);
    u32 *val = (u32 *)calloc(map, sizeof *val);
    if (!t || !key || !val) { /* as before: full at its old size */
        free(t), free(key), free(val);
        return;
    }
    memcpy(t, vm->inst, vm->inst_cap * sizeof *t);
    u64 *old_key = vm->objmap_key;
    u32 *old_val = vm->objmap_val;
    const u32 old_map = vm->objmap_cap;
    vm->objmap_key = key, vm->objmap_val = val, vm->objmap_cap = map;
    for (u32 i = 0; i < old_map; i++)
        if (old_key[i]) *objmap_slot(vm, (u32)old_key[i], (u16)(old_key[i] >> 32), 1) = old_val[i];
    const size_t was = vm->inst_own ? vm->inst_cap * sizeof *t + old_map * 12u : 0u, now = cap * sizeof *t + map * 12u;
    if (vm->inst_own) free(vm->inst), free(old_key), free(old_val);
    OSK_LOGI("script: instance table %u -> %u (%u used)", vm->inst_cap, cap, vm->inst_used);
    if (vm->inst_used == vm->inst_cap) vm->inst_free_scan = vm->inst_cap;
    vm->inst = t, vm->inst_cap = cap, vm->inst_own = 1;
    vm->mem_total += now - was;
    osk_mem_track(OSK_MEM_SCRIPT, (ptrdiff_t)now - (ptrdiff_t)was);
}

static Instance *inst_get(const OskScriptVM *vm, OskScriptInst h) {
    if (!h || h > vm->inst_cap) return NULL;
    Instance *in = &vm->inst[h - 1];
    return in->cls ? in : NULL;
}

static OskScriptInst find_instance(const OskScriptVM *vm, u32 form, u16 alias, u32 class_name) {
    u32 *head = objmap_slot((OskScriptVM *)vm, form, alias, 0);
    if (!head) return 0;
    for (u32 h = *head; h; h = vm->inst[h - 1].next)
        if (!class_name || class_is_a(vm->inst[h - 1].cls, class_name)) return h;
    return 0;
}

/* lookup used by script code: may ask the engine to attach scripts on demand */
static OskScriptInst find_instance_rt(OskScriptVM *vm, u32 form, u16 alias, u32 class_name) {
    OskScriptInst h = find_instance(vm, form, alias, class_name);
    if (!h && vm->cfg.attach_on_demand && form && vm->cfg.attach_on_demand(vm->cfg.host_user, vm, form, alias))
        h = find_instance(vm, form, alias, class_name);
    return h;
}

OskScriptInst osk_script_instance_find(const OskScriptVM *vm, u32 form_id, u16 alias, u32 class_name_id) {
    return find_instance(vm, form_id, alias, class_name_id);
}

/* Where a None object came from, kept in OskScriptValue.elem (objects do not use it) while the value is copied about:
 * UNBOUND: an object property the game's data gives no value (or None) and none of its script's functions sets either;
 * CAST: a cast to a script class that is not among the scripts of an object whose scripts are attached, or to an engine
 * type that the object is not of ("akActionRef as Actor" when a trigger did it); LINK: the linked
 * reference of one the data links to nothing. A call or property access on such a None fails in the game too:
 * rt_error_recv reports it apart from the engine's errors. */
enum { NONE_PLAIN = 0, NONE_UNBOUND = 1, NONE_CAST = 2, NONE_LINK = 3 };
static OskScriptValue none_from(u8 why) {
    OskScriptValue v = type_default(OSK_SCR_T_OBJECT, 0);
    v.elem = why;
    return v;
}
static u8 none_why(OskScriptValue v) { return (v.type == OSK_SCR_T_OBJECT || v.type == OSK_SCR_T_NONE) && !v.v.u ? v.elem : NONE_PLAIN; }
OskScriptValue osk_script_none_unlinked(void) { return none_from(NONE_LINK); }
static const u32 *slots_written(OskScriptVM *vm, ClassRT *c);
/* the object properties of an instance whose variables were just initialised */
static void mark_unbound(OskScriptVM *vm, ClassRT *cls, OskScriptValue *vars) {
    const u32 *set = slots_written(vm, cls);
    for (const ClassRT *c = cls; set && c; c = c->parent) {
        const OskScrProp *p = (const OskScrProp *)(c->base + c->h->prop_off);
        for (u32 i = 0; i < c->h->prop_count; i++) {
            const u32 k = p[i].var_slot;
            if (k < cls->total_vars && vars[k].type == OSK_SCR_T_OBJECT && !vars[k].v.u && !(set[k >> 5] >> (k & 31) & 1)) vars[k].elem = NONE_UNBOUND;
        }
    }
}
static OskScriptValue init_value(OskScriptVM *vm, ClassRT *c, const OskScrVar *v) {
    OskScriptValue r = v->init;
    const OskScrTypeRef *t = typeref(c, v->type);
    if (r.type == OSK_SCR_T_STRING) r.v.u = (r.v.u < c->h->str_count) ? c->lit[r.v.u] : 0;
    else if (r.type == OSK_SCR_T_NONE && t->type != OSK_SCR_T_NONE) r = type_default(t->type, t->elem);
    return r;
}

OskScriptInst osk_script_instance_create(OskScriptVM *vm, u32 form_id, u16 alias, u32 class_name_id) {
    ClassRT *c = load_class(vm, class_name_id, 0);
    if (!c) return 0;
    OskScriptInst existing = 0;
    u32 *head = objmap_slot(vm, form_id, alias, 0);
    if (head)
        for (u32 h = *head; h; h = vm->inst[h - 1].next)
            if (vm->inst[h - 1].cls == c) existing = h;
    if (existing) return existing;
    u32 idx = OSK_SCR_NONE;
    for (u32 n = 0; n < vm->inst_cap; n++) {
        u32 i = (vm->inst_free_scan + n) % vm->inst_cap;
        if (!vm->inst[i].cls) { idx = i; vm->inst_free_scan = i + 1; break; }
    }
    if (idx == OSK_SCR_NONE) {
        if (!(vm->full_logged & FULL_INST)) vm->full_logged |= FULL_INST, OSK_LOGE("script: instance table full (%u)", vm->inst_cap);
        return 0;
    }
    OskScriptValue *vars = NULL;
    if (c->total_vars) {
        vars = (OskScriptValue *)vm_alloc(vm, c->total_vars * sizeof(OskScriptValue));
        if (!vars) { OSK_LOGE("script: out of heap for instance vars"); return 0; }
        memset(vars, 0, c->total_vars * sizeof(OskScriptValue)); /* a parent class that could not be read leaves its own unset */
        for (ClassRT *k = c; k; k = k->parent) {
            const OskScrVar *v = (const OskScrVar *)(k->base + k->h->var_off);
            for (u32 i = 0; i < k->h->var_count; i++) vars[k->h->var_base + i] = init_value(vm, k, &v[i]);
        }
        mark_unbound(vm, c, vars);
    }
    head = objmap_slot(vm, form_id, alias, 1);
    if (!head) { OSK_LOGE("script: object map full"); if (vars) vm_free(vm, vars); return 0; }
    Instance *in = &vm->inst[idx];
    in->cls = c;
    in->form = form_id;
    in->alias = alias;
    in->flags = 0;
    in->vars = vars;
    in->state = 0;
    for (ClassRT *k = c; k && !in->state; k = k->parent) in->state = k->h->auto_state;
    /* append to keep attach order */
    in->next = 0;
    if (!*head) *head = idx + 1;
    else {
        u32 h = *head;
        while (vm->inst[h - 1].next) h = vm->inst[h - 1].next;
        vm->inst[h - 1].next = idx + 1;
    }
    vm->inst_used++;
    if (in->state && vm->cfg.auto_state_begin_event && vm->bn[OSK_SCR_BN_ONBEGINSTATE])
        osk_script_send_event_to(vm, idx + 1, vm->bn[OSK_SCR_BN_ONBEGINSTATE], NULL, 0);
    return idx + 1;
}

static int run_setter(OskScriptVM *vm, ClassRT *owner, const OskScrProp *p, OskScriptInst h, OskScriptValue v);

OskResult osk_script_instance_set_property(OskScriptVM *vm, OskScriptInst h, u32 prop, OskScriptValue v) {
    Instance *in = inst_get(vm, h);
    if (!in) return OSK_ERR_NOT_FOUND;
    ClassRT *owner;
    const OskScrProp *p = find_prop(in->cls, prop, &owner);
    if (!p) return OSK_ERR_NOT_FOUND;
    if (p->var_slot == 0xFFFF) /* a full property: its value goes through the script's own Set */
        return p->setter == OSK_SCR_NONE ? OSK_ERR_UNSUPPORTED : run_setter(vm, owner, p, h, v) ? OSK_OK : OSK_ERR_GENERIC;
    if (p->var_slot >= in->cls->total_vars) return OSK_ERR_UNSUPPORTED;
    const OskScrTypeRef *t = typeref(owner, p->type);
    if (t->type == OSK_SCR_T_FLOAT && v.type == OSK_SCR_T_INT) v = osk_script_float((f32)v.v.i);
    if (t->type == OSK_SCR_T_INT && v.type == OSK_SCR_T_FLOAT) v = osk_script_int((s32)v.v.f);
    if (t->type == OSK_SCR_T_OBJECT && v.type == OSK_SCR_T_OBJECT && v.v.u && !v.aux && vm->obj_for_class) {
        const u32 f = vm->obj_for_class(vm->obj_for_class_user, v.v.u, t->class_name);
        if (f) v.v.u = f;
    }
    if (none_why(v) == NONE_UNBOUND) { /* the data says None: for good only if no function sets it */
        const u32 *set = slots_written(vm, in->cls);
        if (!set || (set[p->var_slot >> 5] >> (p->var_slot & 31) & 1)) v.elem = NONE_PLAIN;
    }
    in->vars[p->var_slot] = v;
    return OSK_OK;
}

static int var_slot_by_name(const ClassRT *c, u32 name) {
    for (int d = 0; c && d < 64; c = c->parent, d++) {
        const OskScrVar *v = (const OskScrVar *)(c->base + c->h->var_off);
        for (u32 i = 0; i < c->h->var_count; i++)
            if (v[i].name == name) return c->h->var_base + (int)i;
    }
    return -1;
}

OskResult osk_script_instance_get_var(const OskScriptVM *vm, OskScriptInst h, u32 name, OskScriptValue *out) {
    Instance *in = inst_get(vm, h);
    if (!in) return OSK_ERR_NOT_FOUND;
    int s = var_slot_by_name(in->cls, name);
    if (s < 0) return OSK_ERR_NOT_FOUND;
    *out = in->vars[s];
    return OSK_OK;
}

/* Q2: first instance on (form, alias) that has a variable with that name (condition GetVMQuestVariable). */
OskResult osk_script_form_get_var(const OskScriptVM *vm, u32 form_id, u16 alias, u32 name, OskScriptValue *out) {
    if (name == OSK_SCR_NONE) return OSK_ERR_NOT_FOUND;
    u32 *head = objmap_slot((OskScriptVM *)vm, form_id, alias, 0);
    if (!head) return OSK_ERR_NOT_FOUND;
    for (u32 h = *head; h; h = vm->inst[h - 1].next) {
        Instance *in = &vm->inst[h - 1];
        if (!in->cls) continue;
        int s = var_slot_by_name(in->cls, name);
        if (s >= 0) { *out = in->vars[s]; return OSK_OK; }
    }
    return OSK_ERR_NOT_FOUND;
}

int osk_script_form_in_state(const OskScriptVM *vm, u32 form_id, u16 alias, u32 state) {
    const u32 *head = state != OSK_SCR_NONE ? objmap_slot((OskScriptVM *)vm, form_id, alias, 0) : NULL;
    for (u32 h = head ? *head : 0; h; h = vm->inst[h - 1].next)
        if (vm->inst[h - 1].cls && vm->inst[h - 1].state == state) return 1;
    return 0;
}

/* Every variable of the scripts on (form, alias), base classes first: for the console's ShowQuestVars and the test scripts. */
void osk_script_form_each_var(const OskScriptVM *vm, u32 form_id, u16 alias, void (*fn)(void *user, const char *cls, const char *name, const OskScriptValue *v), void *user) {
    u32 *head = objmap_slot((OskScriptVM *)vm, form_id, alias, 0);
    for (u32 h = head ? *head : 0; h; h = vm->inst[h - 1].next) {
        const Instance *in = &vm->inst[h - 1];
        const ClassRT *c = in->cls;
        for (int d = 0; c && d < 64; c = c->parent, d++) {
            const OskScrVar *v = (const OskScrVar *)(c->base + c->h->var_off);
            for (u32 i = 0; i < c->h->var_count; i++) fn(user, osk_script_name_str(vm, in->cls->h->name), osk_script_name_str(vm, v[i].name), &in->vars[c->h->var_base + i]);
        }
    }
}

/* The console's SetPQV: a number or a truth value of a property or variable, by its name. */
OskResult osk_script_form_set_number(OskScriptVM *vm, u32 form_id, const char *name, f32 x) {
    char auto_var[128];
    snprintf(auto_var, sizeof auto_var, "::%s_var", name);
    const u32 id[2] = { osk_script_name(vm, auto_var), osk_script_name(vm, name) };
    u32 *head = objmap_slot(vm, form_id, 0, 0);
    for (u32 h = head ? *head : 0; h; h = vm->inst[h - 1].next) {
        Instance *in = &vm->inst[h - 1];
        for (u32 k = 0; k < 2 && in->cls; k++) {
            const int s = id[k] != OSK_SCR_NONE ? var_slot_by_name(in->cls, id[k]) : -1;
            if (s < 0) continue;
            OskScriptValue *v = &in->vars[s];
            if (v->type == OSK_SCR_T_INT) v->v.i = (s32)x;
            else if (v->type == OSK_SCR_T_FLOAT) v->v.f = x;
            else if (v->type == OSK_SCR_T_BOOL) v->v.i = x != 0.f;
            else return OSK_ERR_UNSUPPORTED;
            return OSK_OK;
        }
    }
    return OSK_ERR_NOT_FOUND;
}

u32 osk_script_instance_state(const OskScriptVM *vm, OskScriptInst h) {
    Instance *in = inst_get(vm, h);
    return in ? in->state : 0;
}
/* T-QUEST2 (debug traces): the instance's form and script class name ("" when gone) */
u32 osk_script_instance_form(const OskScriptVM *vm, OskScriptInst h, const char **class_name) {
    Instance *in = inst_get(vm, h);
    if (class_name) *class_name = in ? osk_script_name_str(vm, in->cls->name) : "";
    return in ? in->form : 0;
}

/* ------------------------------------------------------------------------------------------------ */
/* value helpers                                                                                     */
/* ------------------------------------------------------------------------------------------------ */

static inline int is_none(OskScriptValue v) {
    return v.type == OSK_SCR_T_NONE || ((v.type == OSK_SCR_T_OBJECT || v.type == OSK_SCR_T_ARRAY) && !v.v.u);
}

static int truthy(OskScriptVM *vm, OskScriptValue v) {
    switch (v.type) {
    case OSK_SCR_T_INT:
    case OSK_SCR_T_BOOL: return v.v.i != 0;
    case OSK_SCR_T_FLOAT: return v.v.f != 0.0f;
    case OSK_SCR_T_STRING: return str_of(vm, v)[0] != 0;
    case OSK_SCR_T_OBJECT: return v.v.u != 0;
    case OSK_SCR_T_ARRAY: { Arr *a = arr_get(vm, v); return a && a->len > 0; }
    default: return 0;
    }
}

static inline f32 as_f(OskScriptValue v) {
    return v.type == OSK_SCR_T_FLOAT ? v.v.f : (f32)v.v.i;
}
static inline s32 as_i(OskScriptValue v) {
    return v.type == OSK_SCR_T_FLOAT ? (s32)v.v.f : v.v.i;
}

static int ci_cmp(const char *a, const char *b) {
    for (;; a++, b++) {
        int x = (u8)*a, y = (u8)*b;
        if (x >= 'A' && x <= 'Z') x += 32;
        if (y >= 'A' && y <= 'Z') y += 32;
        if (x != y || !x) return x - y;
    }
}

static inline int is_num(u8 t) { return t == OSK_SCR_T_INT || t == OSK_SCR_T_FLOAT || t == OSK_SCR_T_BOOL; }

/* <0, 0, >0 ; for non-orderable types returns 0 when equal else CMP_UNORDERED (neither less nor greater: `a > b` and
 * `a >= b` of two different objects are false, as `<` and `<=` are) */
#define CMP_UNORDERED 0x40000000
static int compare(OskScriptVM *vm, OskScriptValue a, OskScriptValue b) {
    /* T-QUEST8: what a failed call gave (None) counts as 0 next to a number: MG04's Quaranir script asks an unset quest
     * for its stage, and None >= 40 made him vanish for good */
    if (is_none(a) && is_num(b.type)) a = osk_script_int(0);
    else if (is_none(b) && is_num(a.type)) b = osk_script_int(0);
    if (is_num(a.type) && is_num(b.type)) {
        if (a.type == OSK_SCR_T_FLOAT || b.type == OSK_SCR_T_FLOAT) {
            f32 x = as_f(a), y = as_f(b);
            return x < y ? -1 : x > y ? 1 : 0;
        }
        return a.v.i < b.v.i ? -1 : a.v.i > b.v.i ? 1 : 0;
    }
    if (a.type == OSK_SCR_T_STRING && b.type == OSK_SCR_T_STRING) return ci_cmp(str_of(vm, a), str_of(vm, b));
    if (is_none(a) && is_none(b)) return 0;
    if (is_none(a) || is_none(b)) return CMP_UNORDERED;
    if (a.type == OSK_SCR_T_OBJECT && b.type == OSK_SCR_T_OBJECT) return a.v.u == b.v.u && a.aux == b.aux ? 0 : CMP_UNORDERED;
    if (a.type == OSK_SCR_T_ARRAY && b.type == OSK_SCR_T_ARRAY) return a.v.u == b.v.u ? 0 : CMP_UNORDERED;
    return CMP_UNORDERED;
}
static inline int cmp_lt(int r) { return r < 0; }
static inline int cmp_le(int r) { return r <= 0; }
static inline int cmp_gt(int r) { return r > 0 && r != CMP_UNORDERED; }
static inline int cmp_ge(int r) { return r >= 0 && r != CMP_UNORDERED; }

/* Text of a value without allocating: strings point into the string store, everything else is formatted into buf.
 * STRCAT reads both operands this way: a temporary string from converting the first operand is not rooted, and
 * creating a second one could run the GC (str_slot / str_new) and free or reuse it under the first pointer. */
static const char *str_view(const OskScriptVM *vm, OskScriptValue v, char buf[48]) {
    switch (v.type) {
    case OSK_SCR_T_STRING: return str_of(vm, v);
    case OSK_SCR_T_INT: snprintf(buf, 48, "%d", (int)v.v.i); break;
    case OSK_SCR_T_FLOAT: snprintf(buf, 48, "%f", (double)v.v.f); break;
    case OSK_SCR_T_BOOL: snprintf(buf, 48, "%s", v.v.i ? "True" : "False"); break;
    case OSK_SCR_T_OBJECT:
        if (!v.v.u) snprintf(buf, 48, "None");
        else if (v.aux) snprintf(buf, 48, "[Alias <%u> on %08X]", (unsigned)(v.aux - 1), (unsigned)v.v.u);
        else snprintf(buf, 48, "[Form <%08X>]", (unsigned)v.v.u);
        break;
    case OSK_SCR_T_ARRAY: snprintf(buf, 48, v.v.u ? "[Array]" : "None"); break;
    default: snprintf(buf, 48, "None"); break;
    }
    return buf;
}
static OskScriptValue to_string(OskScriptVM *vm, OskScriptValue v) {
    if (v.type == OSK_SCR_T_STRING) return v;
    char buf[48];
    const char *t = str_view(vm, v, buf);
    return vstr(str_new(vm, t, (u32)strlen(t)));
}

/* ------------------------------------------------------------------------------------------------ */
/* execution                                                                                         */
/* ------------------------------------------------------------------------------------------------ */

static void rt_error(OskScriptVM *vm, const Frame *fr, const char *what, u32 name) {
    vm->st.errors++;
    for (u32 k = 0; k < 16; k++) {
        if (!vm->err_kind[k]) vm->err_kind[k] = what;
        if (vm->err_kind[k] == what) { vm->err_kind_n[k]++; break; }
    }
    if (vm->err_logged < 32) {
        vm->err_logged++;
        OSK_LOGW("script error: %s '%s' in %s.%s @%u on %08x/%u", what, name != OSK_SCR_NONE ? osk_script_name_str(vm, name) : "",
                 fr ? osk_script_name_str(vm, fr->cls->name) : "?", fr ? osk_script_name_str(vm, fr->fn->name) : "?",
                 fr ? fr->pc : 0, fr && fr->self.type == OSK_SCR_T_OBJECT ? (unsigned)fr->self.v.u : 0u, fr ? (unsigned)fr->self.aux : 0u);
    }
}

/* A None receiver read from a local register that the function never writes (only ever used as a receiver):
 * the original script has the same defect (e.g. PF_dunCGAlduinCShoutStrafe01P_0010158D.Fragment_2 sets
 * `myQuest.dragonInScene1Ready` on a declared but never assigned local), so Skyrim's VM fails it the same way.
 * Reported apart from engine errors. Runs only on the error path (scans the one function's code). */
static int local_never_set(const Frame *fr, u32 w) {
    if (OSK_SCR_OPERAND_KIND(w) != OSK_SCR_OPK_REG || OSK_SCR_OPERAND_INDEX(w) < fr->fn->param_count) return 0;
    const u32 *c = code(fr->cls) + fr->fn->code_start, *end = c + fr->fn->code_words;
    while (c < end) {
        const u32 op = c[0] & 0xFF, argc = (c[0] >> 8) & 0xFF;
        const int recv = op == OSK_SCR_OP_PROPGET || op == OSK_SCR_OP_PROPSET || op == OSK_SCR_OP_CALLMETHOD;
        for (u32 j = 0; j < argc && c + 1 + j < end; j++)
            if (c[1 + j] == w && !(recv && j == 1)) return 0;
        c += 1 + argc;
    }
    return 1;
}
static u32 call_dest(const u32 *ip);
/* the operand an instruction writes (0xFFFFFFFF = none) */
static u32 op_dest(const u32 *ip) {
    const u32 op = ip[0] & 0xFF, argc = (ip[0] >> 8) & 0xFF;
    switch (op) {
    case OSK_SCR_OP_CALLMETHOD: case OSK_SCR_OP_CALLSTATIC: case OSK_SCR_OP_CALLNATIVE: case OSK_SCR_OP_PROPGET: case OSK_SCR_OP_CALLPARENT:
        return call_dest(ip);
    case OSK_SCR_OP_NOP: case OSK_SCR_OP_JMP: case OSK_SCR_OP_JMPT: case OSK_SCR_OP_JMPF: case OSK_SCR_OP_RETURN: case OSK_SCR_OP_PROPSET:
    case OSK_SCR_OP_ARRAY_SETELEMENT: return 0xFFFFFFFFu;
    case OSK_SCR_OP_ARRAY_FINDELEMENT: case OSK_SCR_OP_ARRAY_RFINDELEMENT: return argc > 1 ? ip[2] : 0xFFFFFFFFu;
    default: return argc ? ip[1] : 0xFFFFFFFFu;
    }
}
/* The variables a function of the class (or of a parent) writes: None there may be the engine's fault (an OnInit that came
 * too late). Read off the code once per class. */
static const u32 *slots_written(OskScriptVM *vm, ClassRT *c) {
    if (c->set || !c->total_vars) return c->set;
    const u32 bytes = ((c->total_vars + 31u) >> 5) * 4u;
    u32 *set = (u32 *)vm_alloc(vm, bytes);
    if (!set) return NULL;
    memset(set, 0, bytes);
    for (const ClassRT *k = c; k; k = k->parent)
        for (u32 f = 0; f < k->h->func_count; f++) {
            const OskScrFunc *fn = &funcs(k)[f];
            if (fn->flags & OSK_SCR_FF_NATIVE) continue;
            const u32 *ip = code(k) + fn->code_start, *end = ip + fn->code_words;
            for (; ip < end; ip += 1 + ((ip[0] >> 8) & 0xFF)) {
                u32 slot = OSK_SCR_NONE;
                const u32 w = op_dest(ip);
                if (w != 0xFFFFFFFFu && OSK_SCR_OPERAND_KIND(w) == OSK_SCR_OPK_VAR) slot = OSK_SCR_OPERAND_INDEX(w);
                else if ((ip[0] & 0xFF) == OSK_SCR_OP_PROPSET) {
                    ClassRT *owner;
                    const OskScrProp *p = find_prop(c, OSK_SCR_OPERAND_INDEX(ip[1]), &owner);
                    if (p && p->var_slot != 0xFFFF) slot = p->var_slot;
                }
                if (slot < c->total_vars) set[slot >> 5] |= 1u << (slot & 31);
            }
        }
    return c->set = set;
}
/* The local in operand `w` is set only inside a block that was skipped because a None of the data was tested ("While
 * CurrentLink: LastLink = CurrentLink ..." on a property left empty, then LastLink.IsEnabled()). */
static int local_skipped(OskScriptVM *vm, const Frame *fr, const OskScriptValue *regs, u32 w) {
    if (OSK_SCR_OPERAND_KIND(w) != OSK_SCR_OPK_REG || OSK_SCR_OPERAND_INDEX(w) < fr->fn->param_count) return 0;
    const u32 *start = code(fr->cls) + fr->fn->code_start, *end = start + fr->fn->code_words, *lo = NULL, *hi = NULL;
    for (const u32 *ip = start; ip < end; ip += 1 + ((ip[0] >> 8) & 0xFF))
        if (op_dest(ip) == w) { if (!lo) lo = ip; hi = ip; }
    if (!lo) return 0;
    for (const u32 *ip = start; ip < lo; ip += 1 + ((ip[0] >> 8) & 0xFF)) {
        if ((ip[0] & 0xFF) != OSK_SCR_OP_JMPF || start + OSK_SCR_OPERAND_INDEX(ip[2]) <= hi) continue;
        const u32 k = OSK_SCR_OPERAND_KIND(ip[1]), i = OSK_SCR_OPERAND_INDEX(ip[1]);
        const Instance *in = inst_get(vm, fr->inst);
        if (k == OSK_SCR_OPK_REG ? none_why(regs[fr->base + i]) : k == OSK_SCR_OPK_VAR && in && i < in->cls->total_vars && none_why(in->vars[i])) return 1;
    }
    return 0;
}
/* A call / property access on None. Returns the None it gives (what comes of a None of the data is one too). */
static OskScriptValue rt_error_recv(OskScriptVM *vm, const Stack *st, const Frame *fr, const char *what, u32 name, u32 w, OskScriptValue recv) {
    const u8 why = none_why(recv);
    const int data = why != NONE_PLAIN, skip = !data && local_skipped(vm, fr, st->regs, w), local = !data && !skip && local_never_set(fr, w);
    if (!local && !data && !skip) { rt_error(vm, fr, what, name); return osk_script_none(); }
    vm->st.script_defects++;
    const u32 site = (fr->cls->name * 2654435761u) ^ (fr->fn->name * 40503u) ^ fr->pc;
    int seen = 0;
    for (u32 i = 0; i < vm->defects_logged && !seen; i++) seen = vm->defect_site[i] == site;
    if (!seen && vm->defects_logged < 32) {
        vm->defect_site[vm->defects_logged++] = site;
        char b[96];
        if (local) snprintf(b, sizeof b, "through local %u that the function never assigns", (unsigned)OSK_SCR_OPERAND_INDEX(w));
        else snprintf(b, sizeof b, "%s", skip ? "through a local set only when a property has a value the data leaves out"
                                         : why == NONE_CAST ? "cast to what the object is not"
                                         : why == NONE_LINK ? "through a link the reference does not have" : "through a property the data leaves empty");
        OSK_LOGI("script: %s '%s' in %s.%s @%u on %08x %s (the original script fails the same way)", what,
                 name != OSK_SCR_NONE ? osk_script_name_str(vm, name) : "", osk_script_name_str(vm, fr->cls->name),
                 osk_script_name_str(vm, fr->fn->name), fr->pc, (unsigned)fr->self.v.u, b);
    }
    return data ? none_from(why) : osk_script_none();
}

static inline OskScriptValue rd(OskScriptVM *vm, Stack *st, Frame *fr, u32 w) {
    u32 i = OSK_SCR_OPERAND_INDEX(w);
    switch (OSK_SCR_OPERAND_KIND(w)) {
    case OSK_SCR_OPK_REG: return st->regs[fr->base + i];
    case OSK_SCR_OPK_VAR: {
        Instance *in = inst_get(vm, fr->inst);
        if (in && i < in->cls->total_vars) return in->vars[i];
        rt_error(vm, fr, "variable access without instance", OSK_SCR_NONE);
        return osk_script_none();
    }
    case OSK_SCR_OPK_CONST: return ((const OskScrValue *)(fr->cls->base + fr->cls->h->const_off))[i];
    case OSK_SCR_OPK_STR: return vstr(i < fr->cls->h->str_count ? fr->cls->lit[i] : 0);
    case OSK_SCR_OPK_SELF: return fr->self;
    case OSK_SCR_OPK_STATE: {
        Instance *in = inst_get(vm, fr->inst);
        OskScriptValue v = vstr(0);
        if (in) { v.aux = 1; v.v.u = in->state; }
        return v;
    }
    case OSK_SCR_OPK_IMM: return osk_script_int(osk_scr_operand_imm(w));
    case OSK_SCR_OPK_BOOL: return osk_script_bool((int)i);
    default: return osk_script_none();
    }
}

#ifndef __vita__
/* OSK_VM_TRACE=40298cb,4038b7d: what the scripts on these run, and which state they go to */
static int traced(const Instance *in) {
    static u32 f[16], n = 99;
    if (n == 99) {
        const char *e = getenv("OSK_VM_TRACE");
        for (n = 0; e && *e && n < 16;) {
            char *end;
            f[n++] = (u32)strtoul(e, &end, 16);
            e = *end ? end + 1 : end;
        }
    }
    for (u32 i = 0; in && i < n; i++) if (f[i] == in->form) return 1;
    return 0;
}
#endif
static inline void wr(OskScriptVM *vm, Stack *st, Frame *fr, u32 w, OskScriptValue v) {
    u32 i = OSK_SCR_OPERAND_INDEX(w);
    switch (OSK_SCR_OPERAND_KIND(w)) {
    case OSK_SCR_OPK_REG: st->regs[fr->base + i] = v; return;
    case OSK_SCR_OPK_VAR: {
        Instance *in = inst_get(vm, fr->inst);
        if (in && i < in->cls->total_vars) in->vars[i] = v;
        else rt_error(vm, fr, "variable write without instance", OSK_SCR_NONE);
        return;
    }
    case OSK_SCR_OPK_STATE: {
        Instance *in = inst_get(vm, fr->inst);
        if (!in) return;
        const char *s = str_of(vm, v);
        u32 id = s[0] ? name_lookup(vm, s, (u32)strlen(s)) : 0;
        in->state = id == OSK_SCR_NONE ? 0xFFFFFFF0u /* unknown state: no state functions */ : id;
        if (v.type == OSK_SCR_T_STRING && v.aux == 1) in->state = v.v.u;
#ifndef __vita__
        if (traced(in)) OSK_LOGI("VM %08x %s: state \"%s\"", (unsigned)in->form, osk_script_name_str(vm, in->cls->name), s);
#endif
        return;
    }
    default: return; /* NONE / constants: discard */
    }
}

/* dest operand of the call-like instruction at ip, or 0xFFFFFFFF (discard) */
static u32 call_dest(const u32 *ip) {
    switch (ip[0] & 0xFF) {
    case OSK_SCR_OP_CALLMETHOD:
    case OSK_SCR_OP_CALLSTATIC:
    case OSK_SCR_OP_CALLNATIVE:
    case OSK_SCR_OP_PROPGET: return ip[3];
    case OSK_SCR_OP_CALLPARENT: return ip[2];
    default: return OSK_SCR_OPERAND(OSK_SCR_OPK_NONE, 0);
    }
}

/* finish the call-like instruction of the top frame: write result, advance */
static void finish_call(OskScriptVM *vm, Stack *st, OskScriptValue v) {
    Frame *fr = &st->frames[st->nframes - 1];
    const u32 *ip = code(fr->cls) + fr->fn->code_start + fr->pc;
    wr(vm, st, fr, call_dest(ip), v);
    fr->pc += 1 + ((ip[0] >> 8) & 0xFF);
}

static OskScriptValue coerce(OskScriptValue v, const OskScrTypeRef *t) {
    if (t->type == OSK_SCR_T_FLOAT && v.type == OSK_SCR_T_INT) return osk_script_float((f32)v.v.i);
    if (t->type == OSK_SCR_T_INT && v.type == OSK_SCR_T_FLOAT) return osk_script_int((s32)v.v.f);
    if (t->type == OSK_SCR_T_OBJECT && v.type == OSK_SCR_T_NONE) return type_default(OSK_SCR_T_OBJECT, 0);
    return v;
}

static int push_frame(OskScriptVM *vm, Stack *st, ClassRT *c, const OskScrFunc *fn, OskScriptInst inst,
                      OskScriptValue self, const OskScriptValue *args, u32 argc) {
    u32 base = 0;
    if (st->nframes) {
        Frame *top = &st->frames[st->nframes - 1];
        base = top->base + top->fn->reg_count;
    }
    if (st->nframes >= vm->cfg.max_frames || base + fn->reg_count > vm->cfg.stack_values) {
        rt_error(vm, st->nframes ? &st->frames[st->nframes - 1] : NULL, "stack overflow calling", fn->name);
        return -1;
    }
    OskScriptValue *regs = st->regs + base;
    const u32 *rt = (const u32 *)(c->base + fn->reg_type_off);
    for (u32 i = 0; i < fn->reg_count; i++) {
        const OskScrTypeRef *t = typeref(c, rt[i]);
        regs[i] = (i < fn->param_count && i < argc) ? coerce(args[i], t) : type_default(t->type, t->elem);
    }
    Frame *fr = &st->frames[st->nframes++];
    fr->cls = c;
    fr->fn = fn;
    fr->pc = 0;
    fr->base = base;
    fr->inst = inst;
    fr->self = self;
    vm->st.script_calls++;
#ifndef __vita__
    if (traced(inst_get(vm, inst))) OSK_LOGI("VM %08x %s.%s, depth %u", (unsigned)inst_get(vm, inst)->form, osk_script_name_str(vm, c->name), osk_script_name_str(vm, fn->name), (unsigned)st->nframes);
#endif
    if (vm->trace) vm->trace(vm->trace_user, c->name, fn->name, st->nframes);
    return 0;
}

/* A thread can wait for days (WIDeadBodyCleanupScript: every townsperson who died), so a long game has more of them than any
 * table made for the usual handful: it gets further ones, one at a time (the memory goes back in stacks_trim). 64 waiting
 * ones used to be the end of every script in the game. */
static int stack_more(OskScriptVM *vm) {
    if (vm->nstacks >= vm->stacks_cap) {
        if (!(vm->full_logged & FULL_STACKS)) OSK_LOGW("script: all %u threads are busy", (unsigned)vm->nstacks);
        vm->full_logged |= FULL_STACKS;
        return 0;
    }
    Stack *st = &vm->stacks[vm->nstacks];
    if (!st->frames) {
        Frame *f = (Frame *)vm_alloc(vm, sizeof(Frame) * vm->cfg.max_frames);
        OskScriptValue *r = f ? (OskScriptValue *)vm_alloc(vm, sizeof(OskScriptValue) * vm->cfg.stack_values) : NULL;
        if (!r) { if (f) vm_free(vm, f); return 0; }
        memset(f, 0, sizeof(Frame) * vm->cfg.max_frames);
        memset(r, 0, sizeof(OskScriptValue) * vm->cfg.stack_values);
        st->frames = f, st->regs = r;
    }
    vm->nstacks++;
    return 1;
}
static int stack_free_any(OskScriptVM *vm) {
    for (u32 i = 0; i < vm->nstacks; i++) if (vm->stacks[i].state == ST_FREE) return 1;
    return stack_more(vm);
}
static Stack *stack_alloc(OskScriptVM *vm, u32 *id) {
    if (!stack_free_any(vm)) return NULL;
    for (u32 i = 0; i < vm->nstacks; i++) {
        Stack *st = &vm->stacks[i];
        if (st->state == ST_FREE) {
            st->state = ST_READY;
            st->yielded = 0;
            st->loops = 0;
            st->nframes = 0;
            st->lt_kind = 0;
            st->fresh = 0;
            st->init = 0;
            st->timed = 0;
            st->owed = 0.f;
            st->gen = (u16)(st->gen + 1);
            if (!st->gen) st->gen = 1;
            *id = ((u32)st->gen << 16) | (i + 1);
            u32 live = 0;
            for (u32 k = 0; k < vm->nstacks; k++) live += vm->stacks[k].state != ST_FREE;
            if (live > vm->st.stacks_peak) vm->st.stacks_peak = live;
            return st;
        }
    }
    return NULL;
}

static Stack *stack_get(const OskScriptVM *vm, u32 id) {
    u32 i = (id & 0xFFFF);
    if (!i || i > vm->nstacks) return NULL;
    Stack *st = &vm->stacks[i - 1];
    return (st->state != ST_FREE && st->gen == (id >> 16)) ? st : NULL;
}

int osk_script_stack_alive(const OskScriptVM *vm, u32 stack) { return stack_get(vm, stack) != NULL; }

static void do_return(OskScriptVM *vm, Stack *st, OskScriptValue v) {
    st->nframes--;
    if (!st->nframes) { st->state = ST_FREE; return; }
    finish_call(vm, st, v);
}

/* In the original a native waits for the game's own thread, one a frame, but for a few that answer at once. Here all of them
 * answer at once, which is what a frame's budget wants. Where a script counts time it shows: the slabs of light in Vahlok's
 * tomb, each lit by the one before after a quarter of a second and seven natives, outran a sprinting player. So a thread that
 * has waited on a clock pays those frames, before the next thing it does or on top of its next wait. */
#define NATIVE_FRAME (1.f / 60.f)
#include "script/script_instant.inc.h"
static int word_eq(const char *w, u32 n, const char *s) { /* s in any case against a word in lower case */
    for (u32 i = 0; i < n; i++) if ((char)(s[i] >= 'A' && s[i] <= 'Z' ? s[i] + 32 : s[i]) != w[i] || !s[i]) return 0;
    return !s[n];
}
static u8 native_pace(const char *cls, const char *fn) {
    static const char *const answers[] = {"get", "is", "has", "find", "count", "can", "calculate", "would", "random", "registerfor", "unregisterfor", "wait", "trace"};
    for (u32 i = 0; i < OSK_ARRAY_COUNT(k_instant); i++) {
        const char *p = k_instant[i], *e = strchr(p, ' ');
        if (!word_eq(p, (u32)(e - p), cls)) continue;
        for (p = e + 1; (e = strchr(p, ' ')); p = e + 1) if (word_eq(p, (u32)(e - p), fn)) return 0;
        break;
    }
    if (word_eq("wait", 4, fn) || word_eq("waitmenumode", 12, fn) || word_eq("waitgametime", 12, fn)) return 0;
    for (u32 i = 0; i < OSK_ARRAY_COUNT(answers); i++) {
        u32 k = 0;
        while (answers[i][k] && (fn[k] | 32) == answers[i][k]) k++;
        if (!answers[i][k]) return PACE_FRAME;
    }
    return PACE_FRAME | PACE_ACTS;
}

/* The thread's top frame changed: a call into another object gives this one's lock up, and the object it enters or comes
 * back to has to be free. 1 = another thread holds it: the thread stops here until it is. Only asked while there are locks. */
static int lock_moved(OskScriptVM *vm, Stack *st);

static int call_native(OskScriptVM *vm, Stack *st, u32 sid, Frame *fr, u32 id, OskScriptValue self, OskScriptInst caller,
                       const OskScriptValue *args, u32 argc) {
    if (id >= vm->ix->native_count) { rt_error(vm, fr, "bad native id", OSK_SCR_NONE); finish_call(vm, st, osk_script_none()); return 0; }
    Native *n = &vm->natives[id];
    const OskScrNative *nd = &native_tab(vm)[id];
    OskScriptCall c;
    c.vm = vm;
    c.self = self;
    c.args = args;
    c.argc = argc;
    c.ret = type_default(nd->ret_type, 0);
    if (nd->ret_type == OSK_SCR_T_STRING) c.ret = vstr(0);
    c.native_id = id;
    c.stack = sid;
    c.caller = caller;
#ifndef __vita__
    if (traced(inst_get(vm, fr->inst))) {
        char t[96];
        OSK_LOGI("VM %08x   calls %s on %08x, first argument %08x", (unsigned)inst_get(vm, fr->inst)->form, osk_script_native_label(vm, id, t, sizeof t), (unsigned)self.v.u, argc ? (unsigned)args[0].v.u : 0u);
    }
#endif
    if (n->pace & PACE_FRAME) {
        if (st->timed && n->pace & PACE_ACTS && st->owed > 0.f) { /* (what it does comes that much later: from this call on again) */
            st->state = ST_WAIT_CLASS;
            st->wake = vm->time + st->owed - 0.002;
            st->owed = 0.f;
            return 1;
        }
        st->owed += NATIVE_FRAME;
    }
    n->calls++;
    vm->st.native_calls++;
    int r;
    static int slow = -1; /* OSK_VM_SLOW=200: natives that take longer than so many us */
    if (slow < 0) slow = getenv("OSK_VM_SLOW") ? atoi(getenv("OSK_VM_SLOW")) : 0;
    if (n->fn) {
        const u64 t0 = slow ? osk_time_us() : 0;
        r = n->fn(&c, n->user);
        const u32 took = slow ? (u32)(osk_time_us() - t0) : 0u;
        if (took > (u32)slow) {
            char t[96];
            OSK_LOGI("VM slow: %s %u us on %08x", osk_script_native_label(vm, id, t, sizeof t), took, (unsigned)c.self.v.u);
        }
    }
    else {
        vm->st.unbound_native_calls++;
        {
            char fb[96];
            osk_fid_note("native.unbound", osk_script_native_label(vm, id, fb, sizeof fb));
        }
        if (!n->warned && !vm->default_native.fn) {
            char b[96];
            n->warned = 1;
            OSK_LOGW("script: unbound native %s", osk_script_native_label(vm, id, b, sizeof b));
        }
        r = vm->default_native.fn ? vm->default_native.fn(&c, vm->default_native.user) : OSK_SCRIPT_DONE;
    }
    if (r == OSK_SCRIPT_LATENT) {
        if (st->state == ST_READY) { st->state = ST_WAIT_LATENT; st->lt_kind = 0; st->wake = NO_WAKE; }
        st->pending = c.ret;
        return 1;
    }
    finish_call(vm, st, c.ret);
    return 0;
}

/* T-P4: the instruction needs a class still loading (or an object whose scripts are still attaching): park the
 * thread without advancing pc; osk_script_run makes it ready again and the instruction re-runs. Nothing has been
 * written by the instruction at the points this is used. */
#define SUSPEND_CLASS()                 \
    do {                                \
        st->state = ST_WAIT_CLASS;      \
        st->wake = 0;                   \
        vm->st.class_suspends++;        \
        return;                         \
    } while (0)

/* A cast to a class of the engine's own. Most declare natives (NATIVE_BASE); Activator, Key, Book, Container and others
 * declare nothing at all, and only the host can tell them from a script the object does not have (it answers 2). */
static int host_type(const OskScriptVM *vm, const OskScrClassDir *d, OskScriptValue x, u32 cls) {
    if (!vm->cfg.form_is_a) return (d->flags & OSK_SCR_CF_NATIVE_BASE) != 0;
    return vm->cfg.form_is_a(vm->cfg.host_user, x.v.u, x.aux, cls) >= ((d->flags & OSK_SCR_CF_NATIVE_BASE) ? 1 : 2);
}

static void loop_yield(OskScriptVM *vm, Stack *st, const Frame *fr) {
    st->yielded = 1;
    vm->st.loop_yields++;
    for (u32 i = 0; i < vm->nloop_fn; i++) if (vm->loop_fn[i] == fr->fn->name) return;
    if (vm->nloop_fn >= LOOP_LOG) return;
    vm->loop_fn[vm->nloop_fn++] = fr->fn->name;
    OSK_LOGI("script: %s.%s loops without waiting: %u turns a frame", osk_script_name_str(vm, fr->cls->name), osk_script_name_str(vm, fr->fn->name), LOOP_CAP);
}
static void exec(OskScriptVM *vm, Stack *st, u32 sid, u64 *budget) {
    OskScriptValue args[MAX_CALL_ARGS];
    while (*budget && st->state == ST_READY && st->nframes) {
        Frame *fr = &st->frames[st->nframes - 1];
        if (fr->pc >= fr->fn->code_words) {
            do_return(vm, st, osk_script_none());
            if (vm->nlocked && lock_moved(vm, st)) return;
            continue;
        }
        const u32 *ip = code(fr->cls) + fr->fn->code_start + fr->pc;
        const u32 h = ip[0], op = h & 0xFF, argc = (h >> 8) & 0xFF, aux = h >> 16;
        const u32 *a = ip + 1;
        const u32 next = fr->pc + 1 + argc;
        (*budget)--;
        vm->st.instructions++;
        OskScriptValue x, y;
        switch (op) {
        case OSK_SCR_OP_NOP: break;
        case OSK_SCR_OP_IADD: x = rd(vm, st, fr, a[1]); y = rd(vm, st, fr, a[2]); wr(vm, st, fr, a[0], osk_script_int((s32)((u32)as_i(x) + (u32)as_i(y)))); break;
        case OSK_SCR_OP_ISUB: x = rd(vm, st, fr, a[1]); y = rd(vm, st, fr, a[2]); wr(vm, st, fr, a[0], osk_script_int((s32)((u32)as_i(x) - (u32)as_i(y)))); break;
        case OSK_SCR_OP_IMUL: x = rd(vm, st, fr, a[1]); y = rd(vm, st, fr, a[2]); wr(vm, st, fr, a[0], osk_script_int((s32)((u32)as_i(x) * (u32)as_i(y)))); break;
        case OSK_SCR_OP_IDIV:
        case OSK_SCR_OP_IMOD:
            x = rd(vm, st, fr, a[1]);
            y = rd(vm, st, fr, a[2]);
            if (!as_i(y)) { rt_error(vm, fr, "integer division by zero", OSK_SCR_NONE); wr(vm, st, fr, a[0], osk_script_int(0)); }
            else if (as_i(y) == -1) /* INT_MIN / -1 overflows: wrap as the game's 32-bit arithmetic does */
                wr(vm, st, fr, a[0], osk_script_int(op == OSK_SCR_OP_IDIV ? (s32)(0u - (u32)as_i(x)) : 0));
            else wr(vm, st, fr, a[0], osk_script_int(op == OSK_SCR_OP_IDIV ? as_i(x) / as_i(y) : as_i(x) % as_i(y)));
            break;
        case OSK_SCR_OP_FADD: x = rd(vm, st, fr, a[1]); y = rd(vm, st, fr, a[2]); wr(vm, st, fr, a[0], osk_script_float(as_f(x) + as_f(y))); break;
        case OSK_SCR_OP_FSUB: x = rd(vm, st, fr, a[1]); y = rd(vm, st, fr, a[2]); wr(vm, st, fr, a[0], osk_script_float(as_f(x) - as_f(y))); break;
        case OSK_SCR_OP_FMUL: x = rd(vm, st, fr, a[1]); y = rd(vm, st, fr, a[2]); wr(vm, st, fr, a[0], osk_script_float(as_f(x) * as_f(y))); break;
        case OSK_SCR_OP_FDIV:
            x = rd(vm, st, fr, a[1]);
            y = rd(vm, st, fr, a[2]);
            if (as_f(y) == 0.0f) { rt_error(vm, fr, "float division by zero", OSK_SCR_NONE); wr(vm, st, fr, a[0], osk_script_float(0.0f)); }
            else wr(vm, st, fr, a[0], osk_script_float(as_f(x) / as_f(y)));
            break;
        case OSK_SCR_OP_NOT: wr(vm, st, fr, a[0], osk_script_bool(!truthy(vm, rd(vm, st, fr, a[1])))); break;
        case OSK_SCR_OP_INEG: wr(vm, st, fr, a[0], osk_script_int((s32)(0u - (u32)as_i(rd(vm, st, fr, a[1]))))); break;
        case OSK_SCR_OP_FNEG: wr(vm, st, fr, a[0], osk_script_float(-as_f(rd(vm, st, fr, a[1])))); break;
        case OSK_SCR_OP_ASSIGN: wr(vm, st, fr, a[0], rd(vm, st, fr, a[1])); break;
        case OSK_SCR_OP_CAST: {
            const OskScrTypeRef *t = typeref(fr->cls, aux);
            x = rd(vm, st, fr, a[1]);
            switch (t->type) {
            case OSK_SCR_T_INT:
                y = x.type == OSK_SCR_T_STRING ? osk_script_int(atoi(str_of(vm, x)))
                    : is_num(x.type) ? osk_script_int(as_i(x)) : osk_script_int(0);
                break;
            case OSK_SCR_T_FLOAT:
                y = x.type == OSK_SCR_T_STRING ? osk_script_float((f32)atof(str_of(vm, x)))
                    : is_num(x.type) ? osk_script_float(as_f(x)) : osk_script_float(0);
                break;
            case OSK_SCR_T_BOOL: y = osk_script_bool(truthy(vm, x)); break;
            case OSK_SCR_T_STRING: y = to_string(vm, x); break;
            case OSK_SCR_T_OBJECT:
                y = type_default(OSK_SCR_T_OBJECT, 0);
                if (x.type == OSK_SCR_T_OBJECT && x.v.u) {
                    /* A script class needs an instance of it (or a subclass) on the object, else None.
                     * Engine base types (classes that declare natives: Form, Actor, Quest...) ask the engine. */
                    OskScrClassDir d;
                    const int known = class_dir(vm, t->class_name, &d);
                    if (find_instance_rt(vm, x.v.u, x.aux, t->class_name)) y = x;
                    else if (vm->defer_count && obj_deferred(vm, x.v.u)) SUSPEND_CLASS();
                    else if (known && host_type(vm, &d, x, t->class_name)) y = x;
                    else if (known && ((d.flags & OSK_SCR_CF_NATIVE_BASE) || find_instance(vm, x.v.u, x.aux, 0))) y.elem = NONE_CAST;
                } else y.elem = none_why(x);
                break;
            case OSK_SCR_T_ARRAY: {
                /* an array casts to an array of its own element type (object arrays: elements of that class or None) */
                y = type_default(OSK_SCR_T_ARRAY, t->elem);
                Arr *ar = x.type == OSK_SCR_T_ARRAY ? arr_get(vm, x) : NULL;
                if (!ar || (t->elem && ar->elem && ar->elem != t->elem)) break;
                int ok = 1;
                if (t->elem == OSK_SCR_T_OBJECT && t->class_name && t->class_name != OSK_SCR_NONE) {
                    OskScrClassDir d;
                    const int known = class_dir(vm, t->class_name, &d);
                    for (u32 i = 0; ok && i < ar->len; i++) {
                        OskScriptValue e = ar->data[i];
                        if (e.type != OSK_SCR_T_OBJECT || !e.v.u || find_instance_rt(vm, e.v.u, e.aux, t->class_name)) continue;
                        if (vm->defer_count && obj_deferred(vm, e.v.u)) SUSPEND_CLASS();
                        ok = known && host_type(vm, &d, e, t->class_name);
                    }
                }
                if (ok) y = x;
                break;
            }
            default: y = x; break;
            }
            wr(vm, st, fr, a[0], y);
            break;
        }
        case OSK_SCR_OP_CMP_EQ: wr(vm, st, fr, a[0], osk_script_bool(compare(vm, rd(vm, st, fr, a[1]), rd(vm, st, fr, a[2])) == 0)); break;
        case OSK_SCR_OP_CMP_LT: wr(vm, st, fr, a[0], osk_script_bool(cmp_lt(compare(vm, rd(vm, st, fr, a[1]), rd(vm, st, fr, a[2]))))); break;
        case OSK_SCR_OP_CMP_LE: wr(vm, st, fr, a[0], osk_script_bool(cmp_le(compare(vm, rd(vm, st, fr, a[1]), rd(vm, st, fr, a[2]))))); break;
        case OSK_SCR_OP_CMP_GT: wr(vm, st, fr, a[0], osk_script_bool(cmp_gt(compare(vm, rd(vm, st, fr, a[1]), rd(vm, st, fr, a[2]))))); break;
        case OSK_SCR_OP_CMP_GE: wr(vm, st, fr, a[0], osk_script_bool(cmp_ge(compare(vm, rd(vm, st, fr, a[1]), rd(vm, st, fr, a[2]))))); break;
        case OSK_SCR_OP_JMP: {
            const u32 to = OSK_SCR_OPERAND_INDEX(a[0]);
            const int back = to <= fr->pc;
            fr->pc = to;
            if (back && vm->loop_cap && ++st->loops >= vm->loop_cap) { loop_yield(vm, st, fr); return; }
            continue;
        }
        case OSK_SCR_OP_JMPT:
            if (truthy(vm, rd(vm, st, fr, a[0]))) {
                const u32 to = OSK_SCR_OPERAND_INDEX(a[1]);
                const int back = to <= fr->pc;
                fr->pc = to;
                if (back && vm->loop_cap && ++st->loops >= vm->loop_cap) { loop_yield(vm, st, fr); return; }
                continue;
            }
            break;
        case OSK_SCR_OP_JMPF:
            if (!truthy(vm, rd(vm, st, fr, a[0]))) {
                const u32 to = OSK_SCR_OPERAND_INDEX(a[1]);
                const int back = to <= fr->pc;
                fr->pc = to;
                if (back && vm->loop_cap && ++st->loops >= vm->loop_cap) { loop_yield(vm, st, fr); return; }
                continue;
            }
            break;
        case OSK_SCR_OP_RETURN:
            do_return(vm, st, rd(vm, st, fr, a[0]));
            if (vm->nlocked && lock_moved(vm, st)) return;
            continue;
        case OSK_SCR_OP_STRCAT: {
            /* no allocation until both operands are copied (see str_view) */
            char t1[48], t2[48];
            const char *s1 = str_view(vm, rd(vm, st, fr, a[1]), t1);
            const char *s2 = str_view(vm, rd(vm, st, fr, a[2]), t2);
            u32 l1 = (u32)strlen(s1), l2 = (u32)strlen(s2);
            char tmp[512];
            char *buf = (l1 + l2 < sizeof tmp) ? tmp : (char *)vm_alloc(vm, l1 + l2 + 1);
            if (!buf) { rt_error(vm, fr, "strcat out of memory", OSK_SCR_NONE); wr(vm, st, fr, a[0], vstr(0)); break; }
            memcpy(buf, s1, l1);
            memcpy(buf + l1, s2, l2);
            wr(vm, st, fr, a[0], vstr(str_new(vm, buf, l1 + l2)));
            if (buf != tmp) vm_free(vm, buf);
            break;
        }
        case OSK_SCR_OP_CALLNATIVE:
        case OSK_SCR_OP_CALLMETHOD:
        case OSK_SCR_OP_CALLPARENT:
        case OSK_SCR_OP_CALLSTATIC: {
            u32 fixed = op == OSK_SCR_OP_CALLPARENT ? 2 : 3;
            u32 n = argc - fixed;
            if (n > MAX_CALL_ARGS) { rt_error(vm, fr, "too many arguments", OSK_SCR_NONE); fr->pc = next; continue; }
            for (u32 i = 0; i < n; i++) args[i] = rd(vm, st, fr, a[fixed + i]);
            if (op == OSK_SCR_OP_CALLNATIVE) {
                OskScriptValue self = rd(vm, st, fr, a[1]);
                OskScriptInst caller = fr->inst;
                if (self.type == OSK_SCR_T_OBJECT && !(self.v.u == fr->self.v.u && self.aux == fr->self.aux))
                    caller = find_instance(vm, self.v.u, self.aux, aux ? typeref(fr->cls, aux)->class_name : 0);
                call_native(vm, st, sid, fr, (u32)osk_scr_operand_imm(a[0]), self, caller, args, n);
                if (vm->run_deadline && osk_time_us() >= vm->run_deadline) return;
                continue;
            }
            ClassRT *owner = NULL;
            const OskScrFunc *f = NULL;
            OskScriptInst inst = 0;
            OskScriptValue self = osk_script_none();
            u32 fname = OSK_SCR_OPERAND_INDEX(op == OSK_SCR_OP_CALLSTATIC ? a[1] : a[0]);
            if (op == OSK_SCR_OP_CALLMETHOD) {
                self = rd(vm, st, fr, a[1]);
                if (self.type != OSK_SCR_T_OBJECT || !self.v.u) {
                    finish_call(vm, st, rt_error_recv(vm, st, fr, "method call on None", fname, a[1], self));
                    continue;
                }
                u32 scls = typeref(fr->cls, aux)->class_name;
                inst = (self.v.u == fr->self.v.u && self.aux == fr->self.aux && fr->inst &&
                        class_is_a(inst_get(vm, fr->inst)->cls, scls))
                           ? fr->inst
                           : find_instance_rt(vm, self.v.u, self.aux, scls);
                Instance *in = inst_get(vm, inst);
                if ((!in && vm->defer_count && obj_deferred(vm, self.v.u)) || (in && (in->flags & IN_INIT) && inst != fr->inst)) SUSPEND_CLASS();
                f = in ? find_method(in->cls, in->state, fname, &owner) : NULL;
                if (!f) {
                    ClassRT *sc = load_class(vm, scls, 0);
                    if (!sc && class_pending(vm, scls)) SUSPEND_CLASS();
                    if (sc) f = find_method(sc, 0, fname, &owner);
                    if (f && !in) inst = 0;
                }
            } else if (op == OSK_SCR_OP_CALLPARENT) {
                Instance *in = inst_get(vm, fr->inst);
                inst = fr->inst;
                self = fr->self;
                if (fr->cls->parent) f = find_method(fr->cls->parent, in ? in->state : 0, fname, &owner);
            } else {
                ClassRT *sc = load_class(vm, OSK_SCR_OPERAND_INDEX(a[0]), 0);
                if (!sc && class_pending(vm, OSK_SCR_OPERAND_INDEX(a[0]))) SUSPEND_CLASS();
                if (sc) f = state_method(sc, find_state(sc, 0), fname);
                owner = sc;
            }
            if (!f) {
                rt_error(vm, fr, "function not found", fname);
                finish_call(vm, st, osk_script_none());
                continue;
            }
            if (f->flags & OSK_SCR_FF_NATIVE) {
                call_native(vm, st, sid, fr, f->native_id, self, inst ? inst : fr->inst, args, n);
                if (vm->run_deadline && osk_time_us() >= vm->run_deadline) return;
                continue;
            }
            if (push_frame(vm, st, owner, f, inst, self, args, n)) finish_call(vm, st, osk_script_none());
            else if (vm->nlocked && lock_moved(vm, st)) return;
            continue;
        }
        case OSK_SCR_OP_PROPGET:
        case OSK_SCR_OP_PROPSET: {
            u32 pname = OSK_SCR_OPERAND_INDEX(a[0]);
            OskScriptValue obj = rd(vm, st, fr, a[1]);
            if (obj.type != OSK_SCR_T_OBJECT || !obj.v.u) {
                x = rt_error_recv(vm, st, fr, "property access on None", pname, a[1], obj);
                if (op == OSK_SCR_OP_PROPGET) wr(vm, st, fr, a[2], x);
                break;
            }
            u32 scls = typeref(fr->cls, aux)->class_name;
            /* several scripts can share one object (quest + its fragment script): the static type picks one */
            OskScriptInst inst = (obj.v.u == fr->self.v.u && obj.aux == fr->self.aux && fr->inst &&
                                  class_is_a(inst_get(vm, fr->inst)->cls, scls))
                                     ? fr->inst
                                     : find_instance_rt(vm, obj.v.u, obj.aux, scls);
            Instance *in = inst_get(vm, inst);
            if ((!in && vm->defer_count && obj_deferred(vm, obj.v.u)) || (in && (in->flags & IN_INIT) && inst != fr->inst)) SUSPEND_CLASS();
            ClassRT *owner = NULL;
            ClassRT *c = in ? in->cls : load_class(vm, scls, 0);
            if (!c && class_pending(vm, scls)) SUSPEND_CLASS();
            const OskScrProp *p = c ? find_prop(c, pname, &owner) : NULL;
            if (!p) {
                rt_error(vm, fr, "property not found", pname);
                if (op == OSK_SCR_OP_PROPGET) wr(vm, st, fr, a[2], osk_script_none());
                break;
            }
            if (p->var_slot != 0xFFFF) {
                if (!in || p->var_slot >= in->cls->total_vars) {
                    rt_error(vm, fr, "auto property without instance", pname);
                    if (op == OSK_SCR_OP_PROPGET) wr(vm, st, fr, a[2], osk_script_none());
                } else if (op == OSK_SCR_OP_PROPGET) wr(vm, st, fr, a[2], in->vars[p->var_slot]);
                else in->vars[p->var_slot] = rd(vm, st, fr, a[2]);
                break;
            }
            u32 fi = op == OSK_SCR_OP_PROPGET ? p->getter : p->setter;
            if (fi == OSK_SCR_NONE) { rt_error(vm, fr, "property has no accessor", pname); break; }
            x = rd(vm, st, fr, a[2]);
            if (push_frame(vm, st, owner, &funcs(owner)[fi], inst, obj, &x, op == OSK_SCR_OP_PROPSET))
                finish_call(vm, st, osk_script_none());
            else if (vm->nlocked && lock_moved(vm, st)) return;
            continue;
        }
        case OSK_SCR_OP_ARRAY_CREATE: {
            const OskScrTypeRef *t = typeref(fr->cls, aux);
            s32 n = as_i(rd(vm, st, fr, a[1]));
            if (n <= 0 || n > 128) { rt_error(vm, fr, "bad array size", OSK_SCR_NONE); wr(vm, st, fr, a[0], type_default(OSK_SCR_T_ARRAY, t->elem)); break; }
            wr(vm, st, fr, a[0], osk_script_array_new(vm, t->elem, (u32)n));
            break;
        }
        case OSK_SCR_OP_ARRAY_LENGTH: {
            Arr *ar = arr_get(vm, rd(vm, st, fr, a[1]));
            wr(vm, st, fr, a[0], osk_script_int(ar ? (s32)ar->len : 0));
            break;
        }
        case OSK_SCR_OP_ARRAY_GETELEMENT: {
            Arr *ar = arr_get(vm, rd(vm, st, fr, a[1]));
            s32 i = as_i(rd(vm, st, fr, a[2]));
            if (!ar || i < 0 || (u32)i >= ar->len) { rt_error(vm, fr, "array index out of range", OSK_SCR_NONE); wr(vm, st, fr, a[0], osk_script_none()); }
            else wr(vm, st, fr, a[0], ar->data[i]);
            break;
        }
        case OSK_SCR_OP_ARRAY_SETELEMENT: {
            Arr *ar = arr_get(vm, rd(vm, st, fr, a[0]));
            s32 i = as_i(rd(vm, st, fr, a[1]));
            if (!ar || i < 0 || (u32)i >= ar->len) rt_error(vm, fr, "array index out of range", OSK_SCR_NONE);
            else ar->data[i] = rd(vm, st, fr, a[2]);
            break;
        }
        case OSK_SCR_OP_ARRAY_FINDELEMENT:
        case OSK_SCR_OP_ARRAY_RFINDELEMENT: {
            Arr *ar = arr_get(vm, rd(vm, st, fr, a[0]));
            x = rd(vm, st, fr, a[2]);
            s32 start = as_i(rd(vm, st, fr, a[3])), found = -1;
            if (ar) {
                if (op == OSK_SCR_OP_ARRAY_FINDELEMENT) {
                    for (s32 i = start < 0 ? 0 : start; i < (s32)ar->len; i++)
                        if (!compare(vm, ar->data[i], x)) { found = i; break; }
                } else {
                    for (s32 i = (start < 0 || start >= (s32)ar->len) ? (s32)ar->len - 1 : start; i >= 0; i--)
                        if (!compare(vm, ar->data[i], x)) { found = i; break; }
                }
            }
            wr(vm, st, fr, a[1], osk_script_int(found));
            break;
        }
        default:
            rt_error(vm, fr, "bad opcode", OSK_SCR_NONE);
            do_return(vm, st, osk_script_none());
            continue;
        }
        fr->pc = next;
    }
}

static void stack_set_lock(OskScriptVM *vm, Stack *st);
#define SETTER_INSTRUCTIONS 4096u
/* A placed value of a property with a Set function of its own (TrapTriggerBase.TriggerType: "any of these sets the trap
 * off"). The function runs here and now, as the game fills an object's properties before its first event. Every thread
 * busy (a new game attaches thousands of scripts): the spare one, which can't wait. 1 = done or under way. */
static int run_setter(OskScriptVM *vm, ClassRT *owner, const OskScrProp *p, OskScriptInst h, OskScriptValue v) {
    const Instance *in = inst_get(vm, h);
    const OskScrFunc *f = &funcs(owner)[p->setter];
    if (f->flags & OSK_SCR_FF_NATIVE) return 0;
    u32 id = 0;
    Stack *st = stack_alloc(vm, &id);
    const int spare = !st;
    if (spare) {
        st = &vm->stacks[vm->stacks_cap]; /* no id: a native that would wait is told its thread is gone */
        if (st->state != ST_FREE) return 0;
        st->state = ST_READY;
        st->nframes = st->loops = 0;
        st->yielded = 0;
    }
    if (push_frame(vm, st, owner, f, h, osk_script_obj(in->form, in->alias), &v, 1)) { st->state = ST_FREE; return 0; }
    u64 left = SETTER_INSTRUCTIONS;
    exec(vm, st, id, &left);
    if (st->state == ST_FREE) return 1;
    if (!spare) { stack_set_lock(vm, st); return 1; } /* it waits for something: goes on as any thread */
    OSK_LOGW("script: %s.%s did not finish on the spare thread", osk_script_name_str(vm, owner->name), osk_script_name_str(vm, p->name));
    st->state = ST_FREE;
    return 0;
}

/* ------------------------------------------------------------------------------------------------ */
/* events, calls, timers                                                                             */
/* ------------------------------------------------------------------------------------------------ */

static Defer *defer_push(OskScriptVM *vm, u8 kind, u32 form, const OskScriptValue *args, u32 argc) {
    if (vm->defer_count >= vm->cfg.max_deferred || argc > OSK_SCRIPT_MAX_EVENT_ARGS) return NULL;
    Defer *d = &vm->defer[vm->defer_count++];
    memset(d, 0, sizeof *d);
    d->kind = kind;
    d->form = form;
    d->argc = (u8)argc;
    for (u32 i = 0; i < argc; i++) d->args[i] = args[i];
    vm->st.deferred_total++;
    if (vm->defer_count > vm->st.deferred_peak) vm->st.deferred_peak = vm->defer_count;
    return d;
}

OskResult osk_script_send_event_to(OskScriptVM *vm, OskScriptInst inst, u32 name, const OskScriptValue *args, u32 argc) {
    if (!inst_get(vm, inst) || argc > OSK_SCRIPT_MAX_EVENT_ARGS) return OSK_ERR_GENERIC;
    if (vm->defer_count && obj_deferred(vm, inst_get(vm, inst)->form)) { /* T-P4: behind the object's queued calls */
        Defer *d = defer_push(vm, DF_EVENT_TO, inst_get(vm, inst)->form, args, argc);
        if (d) { d->src = inst; d->name = name; return OSK_OK; }
    }
    if (vm->ev_count >= vm->cfg.max_events) {
        if (!list_grow(vm, (void **)&vm->events, &vm->cfg.max_events, vm->ev_head, sizeof(Event), &vm->events_own, "event queue")) {
            vm->st.events_dropped++;
            if (!(vm->full_logged & FULL_EVENTS)) vm->full_logged |= FULL_EVENTS, OSK_LOGE("script: event queue full (%u)", vm->cfg.max_events);
            return OSK_ERR_NOMEM;
        }
        vm->ev_head = 0;
    }
    Event *e = &vm->events[(vm->ev_head + vm->ev_count) % vm->cfg.max_events];
    vm->ev_count++;
    e->inst = inst;
    e->name = name;
    e->argc = argc;
    for (u32 i = 0; i < argc; i++) e->args[i] = args[i];
    if (name == vm->bn[OSK_SCR_BN_ONINIT]) inst_get(vm, inst)->flags |= IN_INIT;
    return OSK_OK;
}

OskResult osk_script_send_event(OskScriptVM *vm, OskScriptValue target, u32 name, const OskScriptValue *args, u32 argc) {
    if (target.type != OSK_SCR_T_OBJECT || !target.v.u) return OSK_ERR_GENERIC;
    if (vm->defer_count && obj_deferred(vm, target.v.u)) { /* T-P4: its scripts are still attaching */
        Defer *d = defer_push(vm, DF_EVENT, target.v.u, args, argc);
        if (d) { d->alias = target.aux; d->name = name; return OSK_OK; }
    }
    u32 *head = objmap_slot(vm, target.v.u, target.aux, 0);
    if (!head) return OSK_ERR_NOT_FOUND;
    OskResult r = OSK_OK;
    for (u32 h = *head; h; h = vm->inst[h - 1].next) {
        OskResult e = osk_script_send_event_to(vm, h, name, args, argc);
        if (e) r = e;
    }
    return r;
}

/* T-QUEST8: the scripts of `target` that have a handler for the event in the state they are in NOW (they may be in another
 * one when the queue gets to it). An object's script that activates itself does so in a state without OnActivate and
 * goes back to the first one right after: defaultButtonSCRIPT ("inactive"; Activate(self); "active") heard itself over
 * and over, the whole frame budget, every frame. */
void osk_script_send_event_handled(OskScriptVM *vm, OskScriptValue target, u32 name, const OskScriptValue *args, u32 argc) {
    if (target.type != OSK_SCR_T_OBJECT || !target.v.u || name == OSK_SCR_NONE) return;
    u32 *head = objmap_slot(vm, target.v.u, target.aux, 0);
    for (u32 h = head ? *head : 0; h; h = vm->inst[h - 1].next) {
        ClassRT *owner;
        const OskScrFunc *f = find_method(vm->inst[h - 1].cls, vm->inst[h - 1].state, name, &owner);
        if (f && !(f->flags & OSK_SCR_FF_NATIVE) && f->code_words) osk_script_send_event_to(vm, h, name, args, argc);
    }
}

/* Would this load event take back what the script has come to since? It gives a variable a fixed value (or another variable's)
 * that it has no longer, or sends the script to a state it has left. */
static int undoes(OskScriptVM *vm, const Instance *in, const ClassRT *k, const OskScrFunc *f) {
    const u32 *ip = code(k) + f->code_start, *end = ip + f->code_words;
    for (; ip < end; ip += 1 + ((ip[0] >> 8) & 0xFF)) {
        const u32 op = ip[0] & 0xFF, argc = (ip[0] >> 8) & 0xFF;
        if (op == OSK_SCR_OP_ASSIGN && argc > 1 && OSK_SCR_OPERAND_KIND(ip[1]) == OSK_SCR_OPK_VAR && OSK_SCR_OPERAND_INDEX(ip[1]) < in->cls->total_vars) {
            const u32 i = OSK_SCR_OPERAND_INDEX(ip[2]);
            const OskScriptValue is = in->vars[OSK_SCR_OPERAND_INDEX(ip[1])];
            OskScriptValue to;
            switch (OSK_SCR_OPERAND_KIND(ip[2])) {
            case OSK_SCR_OPK_VAR: if (i >= in->cls->total_vars) continue; to = in->vars[i]; break;
            case OSK_SCR_OPK_CONST: to = ((const OskScrValue *)(k->base + k->h->const_off))[i]; break;
            case OSK_SCR_OPK_IMM: to = osk_script_int(osk_scr_operand_imm(ip[2])); break;
            case OSK_SCR_OPK_BOOL: to = osk_script_bool((int)i); break;
            default: continue;
            }
            if (is.type == to.type && (is.type == OSK_SCR_T_INT || is.type == OSK_SCR_T_BOOL || is.type == OSK_SCR_T_FLOAT) && is.v.u != to.v.u) return 1;
        } else if (op == OSK_SCR_OP_CALLMETHOD && argc > 3 && OSK_SCR_OPERAND_KIND(ip[2]) == OSK_SCR_OPK_SELF && OSK_SCR_OPERAND_KIND(ip[4]) == OSK_SCR_OPK_STR &&
                   !strcasecmp(osk_script_name_str(vm, OSK_SCR_OPERAND_INDEX(ip[1])), "GotoState")) {
            const u32 i = OSK_SCR_OPERAND_INDEX(ip[4]);
            const char *to = str_of(vm, vstr(i < k->h->str_count ? k->lit[i] : 0)), *is = in->state ? osk_script_name_str(vm, in->state) : "";
            if (strcasecmp(to ? to : "", is ? is : "")) return 1;
        }
    }
    return 0;
}

/* An event for things that load again as a saved game is read: a script whose thread from the save is still in that very
 * event (a dust emitter's OnLoad is a loop until it unloads) goes on with it and gets no second one.
 * The original sends none at all to what was there already when the game was saved (Mzark's lenses keep their place, the forge's
 * battle goes on). Here most things still hear it, for sounds and effects that the save does not hold; but nobody whom it would
 * set back (undoes). */
void osk_script_send_event_again(OskScriptVM *vm, OskScriptValue target, u32 name) {
    if (target.type != OSK_SCR_T_OBJECT || !target.v.u || name == OSK_SCR_NONE) return;
    u32 *head = objmap_slot(vm, target.v.u, target.aux, 0);
    if (!head) { osk_script_send_event(vm, target, name, NULL, 0); return; }
    for (u32 h = *head; h; h = vm->inst[h - 1].next) {
        u32 busy = 0;
        for (u32 i = 0; i < vm->nstacks && !busy; i++) {
            const Stack *st = &vm->stacks[i];
            busy = st->state != ST_FREE && st->nframes && st->frames[0].inst == h && st->frames[0].fn->name == name;
        }
        ClassRT *owner = NULL;
        const OskScrFunc *f = busy ? NULL : find_method(vm->inst[h - 1].cls, vm->inst[h - 1].state, name, &owner);
        if (busy || (f && owner && !(f->flags & OSK_SCR_FF_NATIVE) && undoes(vm, &vm->inst[h - 1], owner, f))) continue;
        osk_script_send_event_to(vm, h, name, NULL, 0);
    }
}

int osk_script_handles(OskScriptVM *vm, OskScriptValue target, u32 name) {
    if (target.type != OSK_SCR_T_OBJECT || !target.v.u || name == OSK_SCR_NONE) return 0;
    u32 *head = objmap_slot(vm, target.v.u, target.aux, 0);
    for (u32 h = head ? *head : 0; h; h = vm->inst[h - 1].next) {
        ClassRT *owner;
        const OskScrFunc *f = find_method(vm->inst[h - 1].cls, vm->inst[h - 1].state, name, &owner);
        if (f && !(f->flags & OSK_SCR_FF_NATIVE) && f->code_words) return 1;
    }
    return 0;
}

static u32 start_call(OskScriptVM *vm, OskScriptInst inst, u32 fname, const OskScriptValue *args, u32 argc, int skip_empty) {
    Instance *in = inst_get(vm, inst);
    if (!in) return 0;
    const int init = fname == vm->bn[OSK_SCR_BN_ONINIT] && (in->flags & IN_INIT);
    if (init) in->flags &= (u16)~IN_INIT; /* unless it starts (below) */
    ClassRT *owner;
    const OskScrFunc *f = find_method(in->cls, in->state, fname, &owner);
    if (!f || (f->flags & OSK_SCR_FF_NATIVE)) return 0;
    if (skip_empty && f->code_words == 0) return 0;
    u32 id;
    Stack *st = stack_alloc(vm, &id);
    if (!st) return 0;
    if (push_frame(vm, st, owner, f, inst, osk_script_obj(in->form, in->alias), args, argc)) {
        st->state = ST_FREE;
        return 0;
    }
    st->fresh = 1;
    st->seq = ++vm->start_seq;
    st->init = init ? inst : 0;
    if (init) in->flags |= IN_INIT;
    st->loads = fname == vm->ev_load[0] || fname == vm->ev_load[1] || fname == vm->ev_load[2] ? inst : 0;
    st->loads_t = vm->time;
    return id;
}
/* The events queued for the scripts of one form (its aliases too), started now and in order: a call the engine makes on it
 * directly (a fragment) comes after them, as in the game's one queue. A quest's start-up stage ran before its OnInit
 * otherwise (CWResetGarrisonScript.OnInit fills the CWs its stage 0 reads). 0 = no free thread for the rest. */
static int events_first(OskScriptVM *vm, u32 form) {
    for (u32 n = 0; n < vm->ev_count; n++) {
        Event *e = &vm->events[(vm->ev_head + n) % vm->cfg.max_events];
        const Instance *in = e->inst ? inst_get(vm, e->inst) : NULL;
        if (!in || in->form != form) continue;
        if (!stack_free_any(vm)) return 0;
        const Event now = *e;
        e->inst = 0; /* its place in the ring stays, empty */
        start_call(vm, now.inst, now.name, now.args, now.argc, 1);
        vm->st.events_dispatched++;
    }
    return 1;
}
/* What is used, stepped on or hit has long been loaded in the game. Here a thing out of doors gets its load events when it is
 * first touched, so the touch waits until they are through: they set the state it answers in (Karthspire's pillars swallowed
 * their first turn, ore veins and traps their first use). 5 s at most: some wait for something themselves. */
#define LOAD_HOLD_S 5.0
static int event_held(const OskScriptVM *vm, u32 n) {
    const Event *e = &vm->events[(vm->ev_head + n) % vm->cfg.max_events];
    if (e->name == OSK_SCR_NONE || (e->name != vm->ev_use[0] && e->name != vm->ev_use[1] && e->name != vm->ev_use[2])) return 0;
    for (u32 i = 0; i < vm->nstacks; i++)
        if (vm->stacks[i].state != ST_FREE && vm->stacks[i].loads == e->inst && vm->time - vm->stacks[i].loads_t < LOAD_HOLD_S) return 1;
    return 0;
}
static int stack_blocked(const OskScriptVM *vm, const Stack *st);
/* The thread to begin next: new threads begin in the order they were made (a script sets the stages of two quests, and the
 * second one's fragment reads the alias the first one's fills: MQ102B 10, then MQ102 14). One that waits for an object
 * somebody holds lets those of other forms go first. NULL = none can now. */
static Stack *first_fresh(OskScriptVM *vm) {
    Stack *best = NULL;
    for (u32 i = 0; i < vm->nstacks; i++) {
        Stack *o = &vm->stacks[i];
        if (o->fresh && o->state == ST_READY && !o->yielded && (!best || (s32)(o->seq - best->seq) < 0) && !stack_blocked(vm, o)) best = o;
    }
    for (u32 i = 0; best && vm->nlocked && i < vm->nstacks; i++) {
        const Stack *o = &vm->stacks[i];
        if (o != best && o->fresh && o->state == ST_READY && !o->yielded && o->nframes && (s32)(o->seq - best->seq) < 0 &&
            o->frames[0].self.v.u == best->frames[0].self.v.u)
            return NULL;
    }
    return best;
}

u32 osk_script_call(OskScriptVM *vm, OskScriptInst inst, u32 fname, const OskScriptValue *args, u32 argc) {
    return start_call(vm, inst, fname, args, argc, 0);
}

u32 osk_script_call_static(OskScriptVM *vm, u32 cls, u32 fname, const OskScriptValue *args, u32 argc) {
    ClassRT *c = load_class(vm, cls, 0);
    if (!c) return 0;
    const OskScrFunc *f = state_method(c, find_state(c, 0), fname);
    if (!f || (f->flags & OSK_SCR_FF_NATIVE)) return 0;
    u32 id;
    Stack *st = stack_alloc(vm, &id);
    if (!st) return 0;
    if (push_frame(vm, st, c, f, 0, osk_script_none(), args, argc)) { st->state = ST_FREE; return 0; }
    return id;
}

static void latent_done(OskScriptVM *vm, Stack *st, OskScriptValue ret) {
    if (st->lt_kind) vm->ntagged--;
    st->lt_kind = 0;
    st->state = ST_READY;
    finish_call(vm, st, ret);
}
OskResult osk_script_resume(OskScriptVM *vm, u32 stack, OskScriptValue ret) {
    Stack *st = stack_get(vm, stack);
    if (!st || st->state != ST_WAIT_LATENT) return OSK_ERR_GENERIC;
    latent_done(vm, st, ret);
    return OSK_OK;
}

int osk_script_call_latent(OskScriptCall *call, u32 kind, u32 a, u32 b, f32 seconds, u32 flags) {
    Stack *st = stack_get(call->vm, call->stack);
    if (!st) return OSK_SCRIPT_DONE;
    st->state = ST_WAIT_LATENT;
    st->lt_kind = kind;
    st->lt_a = a;
    st->lt_b = b;
    st->lt_flags = (u8)flags;
    st->wake = seconds > 0 ? call->vm->time + seconds : NO_WAKE;
    if (kind) call->vm->ntagged++;
    return OSK_SCRIPT_LATENT;
}
u32 osk_script_latent_resume(OskScriptVM *vm, u32 kind, u32 a, u32 b, OskScriptValue ret) {
    u32 n = 0;
    for (u32 i = 0; vm->ntagged && kind && i < vm->nstacks; i++) {
        Stack *st = &vm->stacks[i];
        if (st->state != ST_WAIT_LATENT || st->lt_kind != kind || st->lt_a != a || st->lt_b != b) continue;
        latent_done(vm, st, ret);
        n++;
    }
    return n;
}
u32 osk_script_latent_count(const OskScriptVM *vm, u32 kind) {
    if (!kind || !vm->ntagged) return vm->ntagged;
    u32 n = 0;
    for (u32 i = 0; i < vm->nstacks; i++) n += vm->stacks[i].state == ST_WAIT_LATENT && vm->stacks[i].lt_kind == kind;
    return n;
}

int osk_script_latent_on(const OskScriptVM *vm, u32 kind, u32 a) {
    for (u32 i = 0; vm->ntagged && i < vm->nstacks; i++)
        if (vm->stacks[i].state == ST_WAIT_LATENT && vm->stacks[i].lt_kind == kind && vm->stacks[i].lt_a == a) return 1;
    return 0;
}

int osk_script_call_wait(OskScriptCall *call, f32 seconds) {
    Stack *st = stack_get(call->vm, call->stack);
    if (!st) return OSK_SCRIPT_DONE;
    st->state = ST_WAIT_TIME;
    st->wake = call->vm->time + (seconds > 0 ? seconds : 0) + st->owed;
    st->timed = 1, st->owed = 0.f;
    return OSK_SCRIPT_LATENT;
}

int osk_script_call_wait_game(OskScriptCall *call, f32 hours) {
    Stack *st = stack_get(call->vm, call->stack);
    if (!st) return OSK_SCRIPT_DONE;
    st->state = ST_WAIT_GAME;
    st->wake = call->vm->game_hours + (hours > 0 ? (double)hours : 0.0);
    return OSK_SCRIPT_LATENT;
}

double osk_script_time(const OskScriptVM *vm) { return vm->time; }

/* T-QUEST7: update registrations belong to the object (form, alias), not to the script that registered: the game keeps
 * one registration per object and sends OnUpdate to every script on it. MQ106's stage-155 fragment (QF_MQ106 script)
 * registers the quest, and only MQ106Script (another script on the same quest) has the OnUpdate that sets stage 160. */
static int timer_same_obj(OskScriptVM *vm, OskScriptInst a, OskScriptInst b) {
    if (a == b) return 1;
    const Instance *x = inst_get(vm, a), *y = inst_get(vm, b);
    return x && y && x->form == y->form && x->alias == y->alias;
}
static int timer_is(OskScriptVM *vm, const Timer *t, OskScriptInst inst, u32 form) {
    return inst ? timer_same_obj(vm, t->inst, inst) : !t->inst && t->form == form;
}
/* `inst` 0: on the form itself */
static int timer_set(OskScriptVM *vm, OskScriptInst inst, u32 form, f32 delay, f32 interval, u8 game) {
    Timer *free_t = NULL;
    for (u32 i = 0; i < vm->cfg.max_timers; i++) {
        Timer *t = &vm->timers[i];
        if (t->used && t->game == game && timer_is(vm, t, inst, form)) { free_t = t; break; }
        if (!t->used && !free_t) free_t = t;
    }
    if (!free_t) {
        const u32 n = vm->cfg.max_timers;
        if (!list_grow(vm, (void **)&vm->timers, &vm->cfg.max_timers, 0, sizeof(Timer), &vm->timers_own, "timer table")) {
            if (!(vm->full_logged & FULL_TIMERS)) vm->full_logged |= FULL_TIMERS, OSK_LOGE("script: timer table full (%u)", n);
            return -1;
        }
        free_t = &vm->timers[n];
    }
    free_t->used = 1;
    free_t->inst = inst;
    free_t->form = inst ? 0 : form;
    free_t->game = game;
    free_t->when = (game ? vm->game_hours : vm->time) + delay;
    free_t->interval = interval;
    return 0;
}

static void timer_clear(OskScriptVM *vm, OskScriptInst inst, u32 form, u8 game) {
    for (u32 i = 0; i < vm->cfg.max_timers; i++)
        if (vm->timers[i].used && vm->timers[i].game == game && timer_is(vm, &vm->timers[i], inst, form)) vm->timers[i].used = 0;
}

void osk_script_object_unregister(OskScriptVM *vm, u32 form, u16 alias) {
    for (u32 i = 0; vm && i < vm->cfg.max_timers; i++) {
        const Instance *in = vm->timers[i].used ? inst_get(vm, vm->timers[i].inst) : NULL;
        if (in && in->form == form && in->alias == alias) vm->timers[i].used = 0;
    }
}
void osk_script_set_game_hours(OskScriptVM *vm, double hours) { if (vm) vm->game_hours = hours; }
double osk_script_game_hours(const OskScriptVM *vm) { return vm ? vm->game_hours : 0; }
double osk_script_next_game_timer(const OskScriptVM *vm, u32 form) {
    double best = -1;
    for (u32 i = 0; vm && i < vm->cfg.max_timers; i++) {
        const Timer *t = &vm->timers[i];
        if (!t->used || !t->game || (best >= 0 && t->when >= best)) continue;
        const Instance *in = form ? inst_get(vm, t->inst) : NULL;
        if (form && (!in || in->form != form)) continue;
        best = t->when;
    }
    return best;
}
int osk_script_has_timer(const OskScriptVM *vm, u32 form) {
    for (u32 i = 0; vm && i < vm->cfg.max_timers; i++) {
        const Instance *in = vm->timers[i].used && !vm->timers[i].game ? inst_get(vm, vm->timers[i].inst) : NULL;
        if (in && in->form == form) return 1;
    }
    return 0;
}
void osk_script_drop_timers(OskScriptVM *vm, u32 form) {
    for (u32 i = 0; vm && i < vm->cfg.max_timers; i++) {
        const Instance *in = vm->timers[i].used ? inst_get(vm, vm->timers[i].inst) : NULL;
        if (in ? in->form == form : vm->timers[i].used && !vm->timers[i].inst && vm->timers[i].form == form) vm->timers[i].used = 0;
    }
}

/* VM-implemented natives */
static int n_wait(OskScriptCall *c, void *u) { return osk_script_call_wait(c, c->argc ? as_f(c->args[0]) : 0); }
/* An update is registered on the object the call is made on, whoever makes it: that object's scripts hear it, and those of the
 * quest aliases it fills (osk_script_set_update_relay). DGIntimidateQuest, T03 and MS14 register a person, and only the
 * person's alias has the OnUpdate; a person has no scripts of its own then. */
static void reg_update(OskScriptCall *c, f32 delay, f32 interval, u8 game) {
    OskScriptInst inst = c->caller;
    u32 form = 0;
    if (c->self.type == OSK_SCR_T_OBJECT && c->self.v.u) {
        const Instance *in = inst_get(c->vm, inst);
        if (!in || in->form != c->self.v.u || in->alias != c->self.aux) {
            inst = find_instance(c->vm, c->self.v.u, c->self.aux, 0);
            if (!c->self.aux) form = c->self.v.u;
        }
    }
    if (!inst && !form) return;
    if (delay < 0) timer_clear(c->vm, inst, form, game);
    else timer_set(c->vm, inst, form, delay, interval, game);
}
static f32 reg_delay(const OskScriptCall *c) {
    const f32 t = c->argc ? as_f(c->args[0]) : 0;
    return t > 0 ? t : 0;
}
static int n_reg_single(OskScriptCall *c, void *u) { reg_update(c, reg_delay(c), 0, 0); return OSK_SCRIPT_DONE; }
static int n_reg_update(OskScriptCall *c, void *u) {
    const f32 i = reg_delay(c);
    reg_update(c, i, i > 0 ? i : 0.001f, 0);
    return OSK_SCRIPT_DONE;
}
static int n_unreg_update(OskScriptCall *c, void *u) { reg_update(c, -1, 0, 0); return OSK_SCRIPT_DONE; }
/* T-QUEST2: game-time timers (hours of game time; OnUpdateGameTime) */
static int n_reg_single_gt(OskScriptCall *c, void *u) { reg_update(c, reg_delay(c), 0, 1); return OSK_SCRIPT_DONE; }
static int n_reg_update_gt(OskScriptCall *c, void *u) {
    const f32 i = reg_delay(c);
    reg_update(c, i, i > 0 ? i : 0.01f, 1);
    return OSK_SCRIPT_DONE;
}
static int n_unreg_update_gt(OskScriptCall *c, void *u) { reg_update(c, -1, 0, 1); return OSK_SCRIPT_DONE; }
static int n_trace(OskScriptCall *c, void *u) {
    OSK_LOGI("[papyrus] %s", c->argc ? str_of(c->vm, c->args[0]) : "");
    c->ret = osk_script_bool(1);
    return OSK_SCRIPT_DONE;
}
static u32 rng(OskScriptVM *vm) {
    u32 x = vm->rng ? vm->rng : 0x12345678u;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    return vm->rng = x;
}
void osk_script_seed(OskScriptVM *vm, u32 seed) { if (vm) vm->rng = seed ? seed : 0x12345678u; }
u32 osk_script_rng_state(const OskScriptVM *vm) { return vm ? vm->rng : 0; }
static int n_randint(OskScriptCall *c, void *u) {
    s32 lo = c->argc > 0 ? as_i(c->args[0]) : 0, hi = c->argc > 1 ? as_i(c->args[1]) : 100;
    c->ret = osk_script_int(hi >= lo ? lo + (s32)(rng(c->vm) % (u32)(hi - lo + 1)) : lo);
    return OSK_SCRIPT_DONE;
}
static int n_randf(OskScriptCall *c, void *u) {
    f32 lo = c->argc > 0 ? as_f(c->args[0]) : 0, hi = c->argc > 1 ? as_f(c->args[1]) : 1;
    c->ret = osk_script_float(lo + (hi - lo) * (f32)(rng(c->vm) & 0xFFFFFF) / (f32)0xFFFFFF);
    return OSK_SCRIPT_DONE;
}
static int n_realtime(OskScriptCall *c, void *u) { c->ret = osk_script_float((f32)c->vm->real_time); return OSK_SCRIPT_DONE; }
static int n_wait_menu(OskScriptCall *c, void *u) {
    f32 s = c->argc ? as_f(c->args[0]) : 0;
    Stack *st = stack_get(c->vm, c->stack);
    if (!st) return OSK_SCRIPT_DONE;
    st->state = ST_WAIT_REAL;
    st->wake = c->vm->real_time + (s > 0 ? s : 0);
    st->pending = c->ret;
    return OSK_SCRIPT_LATENT;
}
static int n_menu_mode(OskScriptCall *c, void *u) { c->ret = osk_script_bool(c->vm->menu_mode); return OSK_SCRIPT_DONE; }
static int n_formid(OskScriptCall *c, void *u) { c->ret = osk_script_int((s32)c->self.v.u); return OSK_SCRIPT_DONE; }

static void bind_builtins(OskScriptVM *vm) {
    osk_script_bind_native(vm, "Utility", "Wait", n_wait, NULL);
    osk_script_bind_native(vm, "Utility", "WaitMenuMode", n_wait_menu, NULL);
    osk_script_bind_native(vm, "Utility", "IsInMenuMode", n_menu_mode, NULL);
    osk_script_bind_native(vm, "Utility", "RandomInt", n_randint, NULL);
    osk_script_bind_native(vm, "Utility", "RandomFloat", n_randf, NULL);
    osk_script_bind_native(vm, "Utility", "GetCurrentRealTime", n_realtime, NULL);
    osk_script_bind_native(vm, "Debug", "Trace", n_trace, NULL);
    osk_script_bind_native(vm, "Form", "GetFormID", n_formid, NULL);
    static const char *owners[] = {"Form", "Alias", "ActiveMagicEffect"};
    for (u32 i = 0; i < 3; i++) {
        osk_script_bind_native(vm, owners[i], "RegisterForSingleUpdate", n_reg_single, NULL);
        osk_script_bind_native(vm, owners[i], "RegisterForUpdate", n_reg_update, NULL);
        osk_script_bind_native(vm, owners[i], "UnregisterForUpdate", n_unreg_update, NULL);
        osk_script_bind_native(vm, owners[i], "RegisterForSingleUpdateGameTime", n_reg_single_gt, NULL);
        osk_script_bind_native(vm, owners[i], "RegisterForUpdateGameTime", n_reg_update_gt, NULL);
        osk_script_bind_native(vm, owners[i], "UnregisterForUpdateGameTime", n_unreg_update_gt, NULL);
    }
}

static int bound_ready(OskScriptVM *vm, const void *bindings, u32 src_form);
static const OskScrBindFrag *frag_find(const void *bindings, u32 form_id, u16 kind, u16 index, s32 log);
static u32 run_fragment(OskScriptVM *vm, const void *bindings, u32 form_id, u16 kind, u16 index, s32 log,
                        const OskScriptValue *args, u32 argc);

/* T-P4: runs queued engine calls whose classes have arrived, oldest first; a call still waiting blocks the later calls
 * on the same object only, a quest stage's fragment all later ones of its kind (stage_queued). */
static u32 process_deferred(OskScriptVM *vm, u64 t0, u32 budget_us) {
    u32 blocked[32], nb = 0, ran = 0;
    int stages = 0; /* a stage's fragment waits */
    for (u32 i = 0; i < vm->defer_count;) {
        if (budget_us && osk_time_us() - t0 >= budget_us) break;
        Defer *d = &vm->defer[i];
        int blk = 0;
        for (u32 k = 0; k < nb && !blk; k++) blk = blocked[k] == d->form;
        const int stage = d->kind == DF_FRAGMENT && d->alias == OSK_SCR_FK_STAGE;
        if (stage && stages) blk = 1;
        int ready = 0;
        if (!blk) {
            if (d->kind == DF_FRAGMENT && !stack_free_any(vm)) ready = 0; /* every thread busy: keep it queued */
            else if (!vm->async) ready = 1;
            else if (d->kind == DF_ATTACH || d->kind == DF_ATTACH_NEW) ready = bound_ready(vm, d->bindings, d->src);
            else if (d->kind == DF_FRAGMENT) {
                const OskScrBindFrag *fg = frag_find(d->bindings, d->form, d->alias, d->index, d->log);
                ready = (!fg || class_ready(vm, fg->class_name)) && bound_ready(vm, d->bindings, d->form);
            } else ready = 1;
        }
        if (!ready) {
            stages |= stage;
            if (!blk) {
                if (nb == 32) break; /* too many waiting objects: keep the rest in order for the next run */
                blocked[nb++] = d->form;
            }
            i++;
            continue;
        }
        Defer op = *d;
        memmove(d, d + 1, (vm->defer_count - i - 1) * sizeof(Defer));
        vm->defer_count--;
        vm->defer_bypass = 1;
        switch (op.kind) {
        case DF_ATTACH: osk_script_attach_bound_as(vm, op.bindings, op.src, op.form); break;
        case DF_ATTACH_NEW: osk_script_attach_new(vm, op.bindings, op.form, op.alias); break;
        case DF_EVENT: osk_script_send_event(vm, osk_script_obj(op.form, op.alias), op.name, op.args, op.argc); break;
        case DF_EVENT_TO: osk_script_send_event_to(vm, op.src, op.name, op.args, op.argc); break;
        case DF_FRAGMENT: run_fragment(vm, op.bindings, op.form, op.alias, op.index, op.log, op.args, op.argc); break;
        default: break;
        }
        vm->defer_bypass = 0;
        ran++;
    }
    return ran;
}

void osk_script_set_object_resolver(OskScriptVM *vm, OskScriptObjectForClassFn fn, void *user) {
    if (!vm) return;
    vm->obj_for_class = fn;
    vm->obj_for_class_user = user;
}

void osk_script_set_async_classes(OskScriptVM *vm, int on) {
    if (!on && vm->async) osk_script_flush_deferred(vm);
    vm->async = on && vm->cfg.class_request;
}

u32 osk_script_flush_deferred(OskScriptVM *vm) {
    int a = vm->async;
    vm->async = 0;
    u32 n = process_deferred(vm, 0, 0);
    for (u32 i = 0; i < vm->nstacks; i++)
        if (vm->stacks[i].state == ST_WAIT_CLASS) vm->stacks[i].state = ST_READY;
    vm->async = a;
    return n;
}

static void wake_real(OskScriptVM *vm) {
    for (u32 i = 0; i < vm->nstacks; i++) {
        Stack *st = &vm->stacks[i];
        if (st->state == ST_WAIT_REAL && st->wake <= vm->real_time) {
            st->state = ST_READY;
            finish_call(vm, st, st->pending);
        }
    }
}
void osk_script_tick_real(OskScriptVM *vm, f32 dt) {
    if (!vm || dt <= 0) return;
    vm->real_time += dt;
    wake_real(vm);
}
void osk_script_set_menu_mode(OskScriptVM *vm, int on) { if (vm) vm->menu_mode = on != 0; }
int osk_script_menu_mode(const OskScriptVM *vm) { return vm && vm->menu_mode; }
double osk_script_real_time(const OskScriptVM *vm) { return vm ? vm->real_time : 0; }

/* the object the thread's current function runs on (its lock) */
static int stack_object(const Stack *st, u32 *form, u16 *alias) {
    if (!st->nframes) return 0;
    const Frame *fr = &st->frames[st->nframes - 1];
    if (fr->self.type != OSK_SCR_T_OBJECT || !fr->self.v.u) return 0;
    *form = fr->self.v.u, *alias = fr->self.aux;
    return 1;
}
/* 1 when another thread holds the lock of the object `st` would run on */
static int stack_blocked(const OskScriptVM *vm, const Stack *st) {
    u32 f;
    u16 al;
    if (!vm->nlocked || st->locked || !stack_object(st, &f, &al)) return 0;
    for (u32 i = 0; i < vm->nstacks; i++) {
        const Stack *o = &vm->stacks[i];
        if (o != st && o->locked && o->lock_form == f && o->lock_alias == al) return 1;
    }
    return 0;
}
static int lock_moved(OskScriptVM *vm, Stack *st) {
    u32 f = 0;
    u16 al = 0;
    if (st->state != ST_READY) return 0;
    const int on = stack_object(st, &f, &al);
    if (st->locked) {
        if (on && st->lock_form == f && st->lock_alias == al) return 0;
        st->locked = 0;
        vm->nlocked--;
    }
    return on && stack_blocked(vm, st);
}
static void stack_set_lock(OskScriptVM *vm, Stack *st) {
    u32 f = 0;
    u16 al = 0;
    /* cut off mid-function (still ready): it keeps the object; a wait, a latent call or the end gives it up, and a thread
     * that stopped at an object another one has does not have it */
    int keep = st->state == ST_READY && stack_object(st, &f, &al);
    if (keep && vm->nlocked && (!st->locked || st->lock_form != f || st->lock_alias != al)) {
        if (st->locked) { st->locked = 0; vm->nlocked--; }
        keep = !stack_blocked(vm, st);
    }
    if (st->locked && !keep) vm->nlocked--;
    if (!st->locked && keep) vm->nlocked++;
    st->locked = (u8)keep;
    st->lock_form = f, st->lock_alias = al;
}

u64 osk_script_run(OskScriptVM *vm, f32 dt, u32 budget_us, u64 max_instructions) {
    vm->time += dt;
    if (dt > 0) vm->real_time += dt;
    vm->runs++;
    if (vm->class_over && vm->real_time >= vm->trim_at) { /* a few at a time; classes used lately stay (no back and forth) */
        /* nothing to give back (every class is in use): look again later */
        vm->trim_at = vm->real_time + (classes_trim(vm, vm->cfg.class_budget, 8, 300) ? 1.0 : 10.0);
        vm->class_over = vm->st.class_bytes > vm->cfg.class_budget;
    }
    instances_make_room(vm, vm->inst_used);
    if (vm->runs % 600 == 0) stacks_trim(vm);
    wake_real(vm);
    u64 t0 = budget_us ? osk_time_us() : 0;
    vm->run_deadline = budget_us ? t0 + budget_us : 0;
    if (vm->defer_count) process_deferred(vm, t0, budget_us);
    for (u32 i = 0; i < vm->nstacks; i++) /* T-P4: retry the instruction (re-suspends while still loading) */
        if (vm->stacks[i].state == ST_WAIT_CLASS && vm->stacks[i].wake <= vm->time) vm->stacks[i].state = ST_READY;
    vm->loop_cap = budget_us ? LOOP_CAP : 0; /* without a frame budget (tests, loading): to the end */
    for (u32 i = 0; i < vm->nstacks; i++) vm->stacks[i].yielded = 0, vm->stacks[i].loops = 0;
    u64 start_instr = vm->st.instructions;
    /* timers -> OnUpdate */
    for (u32 i = 0; i < vm->cfg.max_timers; i++) {
        Timer *t = &vm->timers[i];
        if (!t->used || t->when > (t->game ? vm->game_hours : vm->time)) continue;
        OskScriptInst inst = t->inst;
        const u32 form = t->form;
        u8 game = t->game;
        if (t->interval > 0) {
            double now = game ? vm->game_hours : vm->time;
            t->when += t->interval;
            if (t->when <= now) t->when = now + t->interval; /* waited / slept / hitched past several */
        } else t->used = 0;
        const Instance *tin = inst_get(vm, inst); /* T-QUEST7: every script on the registered object */
        u32 ev = vm->bn[game ? OSK_SCR_BN_ONUPDATEGAMETIME : OSK_SCR_BN_ONUPDATE];
        const u32 of = tin ? (tin->alias ? 0 : tin->form) : inst ? 0 : form; /* (an alias's own registration is its own) */
        if (!inst) osk_script_send_event(vm, osk_script_obj(form, 0), ev, NULL, 0);
        else if (!tin || osk_script_send_event(vm, osk_script_obj(tin->form, tin->alias), ev, NULL, 0) == OSK_ERR_NOT_FOUND)
            osk_script_send_event_to(vm, inst, ev, NULL, 0);
        if (of && vm->update_relay) vm->update_relay(vm->update_relay_user, of, ev);
    }
    /* waits */
    for (u32 i = 0; i < vm->nstacks; i++) {
        Stack *st = &vm->stacks[i];
        if ((st->state == ST_WAIT_TIME && st->wake <= vm->time) ||
            (st->state == ST_WAIT_GAME && st->wake <= vm->game_hours)) {
            st->state = ST_READY;
            finish_call(vm, st, st->pending);
        } else if (st->state == ST_WAIT_LATENT && st->wake <= vm->time) latent_done(vm, st, st->pending);
    }
    u64 budget = max_instructions ? max_instructions : ~0ull;
    for (;;) {
        /* dispatch events while stacks are free */
        for (u32 n = 0; n < vm->ev_count && stack_free_any(vm); n++) {
            Event *e = &vm->events[(vm->ev_head + n) % vm->cfg.max_events];
            if (!e->inst || event_held(vm, n)) continue;
            const Event now = *e; /* (starting it can queue others and move the queue) */
            e->inst = 0;
            start_call(vm, now.inst, now.name, now.args, now.argc, 1);
            vm->st.events_dispatched++;
        }
        while (vm->ev_count && !vm->events[vm->ev_head].inst) vm->ev_head = (vm->ev_head + 1) % vm->cfg.max_events, vm->ev_count--;
        int ran = 0;
        for (u32 n = 0; n < vm->nstacks && budget; n++) {
            u32 i = (vm->rr + n) % vm->nstacks;
            Stack *st = &vm->stacks[i];
            if (st->state != ST_READY || st->yielded) continue;
            if (st->fresh) { /* this turn goes to the one that is next to begin */
                st = first_fresh(vm);
                if (!st) continue;
                i = (u32)(st - vm->stacks);
            } else if (stack_blocked(vm, st)) continue;
            st->fresh = 0;
            u64 slice = budget < SLICE_INSTRUCTIONS ? budget : SLICE_INSTRUCTIONS;
            u64 left = slice;
            exec(vm, st, ((u32)st->gen << 16) | (i + 1), &left);
            if (st->init) { /* begun, whatever it waits for now: two scripts that start together may call each other */
                Instance *in = inst_get(vm, st->init);
                if (in) in->flags &= (u16)~IN_INIT;
                st->init = 0;
            }
            stack_set_lock(vm, st);
            budget -= slice - left;
            ran = 1;
            if (budget_us && osk_time_us() - t0 >= budget_us) { vm->rr = i + 1; goto out; }
        }
        if (!ran || !budget) break;
    }
out:
    vm->run_deadline = 0;
    return vm->st.instructions - start_instr;
}

/* ------------------------------------------------------------------------------------------------ */
/* bindings                                                                                          */
/* ------------------------------------------------------------------------------------------------ */

const OskScrBindForm *osk_script_bindings_find(const void *bindings, u32 form_id) {
    const OskScrBindHeader *h = (const OskScrBindHeader *)bindings;
    if (!h || h->magic != OSK_SCR_MAGIC_BIND) return NULL;
    const OskScrBindForm *f = (const OskScrBindForm *)((const u8 *)bindings + h->form_off);
    u32 lo = 0, hi = h->form_count;
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        if (f[mid].form_id < form_id) lo = mid + 1; else hi = mid;
    }
    return (lo < h->form_count && f[lo].form_id == form_id) ? &f[lo] : NULL;
}

static OskScriptValue bind_value(OskScriptVM *vm, const u8 *b, OskScrValue v) {
    if (v.type == OSK_SCR_T_STRING) return vstr(str_static(vm, (const char *)(b + v.v.u)));
    if (v.type == OSK_SCR_T_ARRAY) {
        const OskScrBindArray *a = (const OskScrBindArray *)(b + v.v.u);
        const OskScrValue *src = (const OskScrValue *)(a + 1);
        OskScriptValue arr = osk_script_array_new(vm, (u8)a->elem, a->count);
        u32 n;
        OskScriptValue *d = osk_script_array_data(vm, arr, &n);
        for (u32 i = 0; i < n; i++) d[i] = src[i].type == OSK_SCR_T_STRING ? vstr(str_static(vm, (const char *)(b + src[i].v.u))) : src[i];
        return arr;
    }
    if (v.type == OSK_SCR_T_OBJECT && !v.v.u) return none_from(NONE_UNBOUND);
    return v;
}

u32 osk_script_attach_bound(OskScriptVM *vm, const void *bindings, u32 form_id) {
    return osk_script_attach_bound_as(vm, bindings, form_id, form_id);
}

u32 osk_script_attach_reference(OskScriptVM *vm, const void *bindings, u32 ref_form_id, u32 base_form_id) {
    /* base object scripts first, then the reference's own VMAD: same class -> same instance, ref values win */
    u32 n = base_form_id ? osk_script_attach_bound_as(vm, bindings, base_form_id, ref_form_id) : 0;
    return n + osk_script_attach_bound_as(vm, bindings, ref_form_id, ref_form_id);
}

/* T-P4: requests every class of the form's bound scripts; 1 when all are loaded */
static int bound_ready(OskScriptVM *vm, const void *bindings, u32 src_form) {
    const OskScrBindForm *f = osk_script_bindings_find(bindings, src_form);
    if (!f) return 1;
    const OskScrBindAttach *at = (const OskScrBindAttach *)((const u8 *)bindings + f->attach_off);
    int ok = 1;
    for (u32 i = 0; i < f->attach_count; i++) ok &= class_ready(vm, at[i].class_name);
    return ok;
}

static const OskScrBindFrag *frag_find(const void *bindings, u32 form_id, u16 kind, u16 index, s32 log) {
    const OskScrBindForm *f = osk_script_bindings_find(bindings, form_id);
    if (!f) return NULL;
    const OskScrBindFrag *fr = (const OskScrBindFrag *)((const u8 *)bindings + f->frag_off);
    for (u32 i = 0; i < f->frag_count; i++)
        if (fr[i].kind == kind && fr[i].index == index && (log < 0 || fr[i].log == log)) return &fr[i];
    return NULL;
}

/* T-P4: runs `stmt` with synchronous class loads (deferred queue full) */
#define WITH_SYNC_CLASSES(stmt)          \
    do {                                 \
        int _a = vm->async;              \
        vm->async = 0;                   \
        vm->st.deferred_forced_sync++;   \
        stmt;                            \
        vm->async = _a;                  \
    } while (0)

/* The reference has this script of its base's taken away. (The Helgen cave's drawbridge swaps its base's two-state script
 * for one of its own: with both, one raised it again as the other let it down.) */
static int bound_removed(const void *bindings, u32 ref, u32 class_name) {
    const OskScrBindForm *f = osk_script_bindings_find(bindings, ref);
    const OskScrBindAttach *at = f ? (const OskScrBindAttach *)((const u8 *)bindings + f->attach_off) : NULL;
    for (u32 i = 0; f && i < f->attach_count; i++)
        if (at[i].alias == OSK_SCR_ATTACH_REMOVED && at[i].class_name == class_name) return 1;
    return 0;
}

u32 osk_script_attach_bound_as(OskScriptVM *vm, const void *bindings, u32 src_form, u32 form_id) {
    const OskScrBindForm *f = osk_script_bindings_find(bindings, src_form);
    if (!f) return 0;
    if (vm->async && !vm->defer_bypass && (obj_deferred(vm, form_id) || !bound_ready(vm, bindings, src_form))) {
        Defer *d = defer_push(vm, DF_ATTACH, form_id, NULL, 0);
        if (d) {
            d->src = src_form;
            d->bindings = bindings;
            return 0;
        }
        u32 made = 0;
        WITH_SYNC_CLASSES(made = osk_script_attach_bound_as(vm, bindings, src_form, form_id));
        return made;
    }
    const u8 *b = (const u8 *)bindings;
    const OskScrBindAttach *at = (const OskScrBindAttach *)(b + f->attach_off);
    u32 made = 0;
    for (u32 i = 0; i < f->attach_count; i++) {
        if (at[i].alias == OSK_SCR_ATTACH_REMOVED || (src_form != form_id && bound_removed(bindings, form_id, at[i].class_name))) continue;
        OskScriptInst inst = osk_script_instance_create(vm, form_id, at[i].alias, at[i].class_name);
        if (!inst) continue;
        made++;
        const OskScrBindProp *p = (const OskScrBindProp *)(b + at[i].prop_off);
        for (u32 k = 0; k < at[i].prop_count; k++)
            osk_script_instance_set_property(vm, inst, p[k].name, bind_value(vm, b, p[k].value));
    }
    return made;
}

void osk_script_reinit_object(OskScriptVM *vm, u32 form_id, u16 alias) {
    u32 *head = objmap_slot(vm, form_id, alias, 0);
    for (u32 h = head ? *head : 0; h; h = vm->inst[h - 1].next) {
        Instance *in = &vm->inst[h - 1];
        if (!in->cls) break;
        in->state = 0;
        for (ClassRT *k = in->cls; k; k = k->parent) {
            const OskScrVar *v = (const OskScrVar *)(k->base + k->h->var_off);
            for (u32 i = 0; i < k->h->var_count; i++) in->vars[k->h->var_base + i] = init_value(vm, k, &v[i]);
            if (!in->state) in->state = k->h->auto_state;
        }
        if (in->vars) mark_unbound(vm, in->cls, in->vars);
    }
}

void osk_script_attach_new(OskScriptVM *vm, const void *bindings, u32 form_id, u16 alias) {
    const OskScrBindForm *f = osk_script_bindings_find(bindings, form_id);
    if (!f) return;
    if (vm->async && !vm->defer_bypass && (obj_deferred(vm, form_id) || !bound_ready(vm, bindings, form_id))) {
        Defer *d = defer_push(vm, DF_ATTACH_NEW, form_id, NULL, 0);
        if (d) {
            d->src = form_id;
            d->alias = alias;
            d->bindings = bindings;
            return;
        }
        WITH_SYNC_CLASSES(osk_script_attach_new(vm, bindings, form_id, alias));
        return;
    }
    osk_script_object_unregister(vm, form_id, alias);
    osk_script_reinit_object(vm, form_id, alias);
    const u8 *b = (const u8 *)bindings;
    const OskScrBindAttach *at = (const OskScrBindAttach *)(b + f->attach_off);
    for (u32 i = 0; i < f->attach_count; i++) {
        if (at[i].alias) continue;
        const OskScriptInst inst = osk_script_instance_create(vm, form_id, alias, at[i].class_name);
        const OskScrBindProp *p = (const OskScrBindProp *)(b + at[i].prop_off);
        for (u32 k = 0; inst && k < at[i].prop_count; k++) osk_script_instance_set_property(vm, inst, p[k].name, bind_value(vm, b, p[k].value));
    }
}
int osk_script_object_busy(const OskScriptVM *vm, u32 form_id, u16 alias) {
    if (!vm) return 0;
    for (u32 i = 0; i < vm->defer_count; i++) {
        const Defer *d = &vm->defer[i];
        const Instance *in = d->kind == DF_EVENT_TO ? inst_get(vm, d->src) : NULL;
        if (d->form == form_id && (in ? in->alias == alias : d->alias == alias)) return 1;
    }
    for (u32 i = 0; i < vm->ev_count; i++) {
        const Instance *in = inst_get(vm, vm->events[(vm->ev_head + i) % vm->cfg.max_events].inst);
        if (in && in->form == form_id && in->alias == alias) return 1;
    }
    for (u32 i = 0; i < vm->nstacks; i++) {
        const Stack *st = &vm->stacks[i];
        for (u32 k = 0; st->state && k < st->nframes; k++)
            if (st->frames[k].self.type == OSK_SCR_T_OBJECT && st->frames[k].self.v.u == form_id && st->frames[k].self.aux == alias) return 1;
    }
    return 0;
}

void osk_script_reapply_bound(OskScriptVM *vm, const void *bindings, u32 form_id) {
    const OskScrBindForm *f = osk_script_bindings_find(bindings, form_id);
    if (!f) return;
    const u8 *b = (const u8 *)bindings;
    const OskScrBindAttach *at = (const OskScrBindAttach *)(b + f->attach_off);
    for (u32 i = 0; i < f->attach_count; i++) {
        OskScriptInst inst = find_instance(vm, form_id, at[i].alias, at[i].class_name);
        const OskScrBindProp *p = (const OskScrBindProp *)(b + at[i].prop_off);
        for (u32 k = 0; inst && k < at[i].prop_count; k++)
            osk_script_instance_set_property(vm, inst, p[k].name, bind_value(vm, b, p[k].value));
    }
}

/* Stages set one after another begin their fragments in that order, whatever quest they belong to: the first may still
 * have to come from the card. Out of Helgen's cave MQ102A's stage 10 names Hadvar MQ102's friend and MQ102's stage 14,
 * whose class was there, asked for him first: he was not put outside and walked the whole way (Vita only). */
static int stage_queued(const OskScriptVM *vm) {
    for (u32 i = 0; i < vm->defer_count; i++)
        if (vm->defer[i].kind == DF_FRAGMENT && vm->defer[i].alias == OSK_SCR_FK_STAGE) return 1;
    return 0;
}
u32 osk_script_run_fragment(OskScriptVM *vm, const void *bindings, u32 form_id, u16 kind, u16 index) {
    return osk_script_run_fragment_args(vm, bindings, form_id, kind, index, NULL, 0);
}

u32 osk_script_run_fragment_args(OskScriptVM *vm, const void *bindings, u32 form_id, u16 kind, u16 index,
                                 const OskScriptValue *args, u32 argc) {
    return run_fragment(vm, bindings, form_id, kind, index, -1, args, argc);
}
u32 osk_script_run_fragment_log(OskScriptVM *vm, const void *bindings, u32 form_id, u16 kind, u16 index, s32 log) {
    return run_fragment(vm, bindings, form_id, kind, index, log, NULL, 0);
}
static u32 run_fragment(OskScriptVM *vm, const void *bindings, u32 form_id, u16 kind, u16 index, s32 log,
                        const OskScriptValue *args, u32 argc) {
    const OskScrBindForm *f = osk_script_bindings_find(bindings, form_id);
    if (!f) return 0;
    const OskScrBindFrag *fg = frag_find(bindings, form_id, kind, index, log);
    if (!fg) return 0;
    /* Queue it (in order per object) while its class is still loading (T-P4) or while every script thread is busy (a
     * new game starts hundreds of quests at once): a dropped stage fragment breaks the quest. */
    const int seats = events_first(vm, form_id) && stack_free_any(vm);
    if (!vm->defer_bypass && (obj_deferred(vm, form_id) || !seats || (kind == OSK_SCR_FK_STAGE && stage_queued(vm)) ||
                              (vm->async && (!class_ready(vm, fg->class_name) ||
                                             (f->attach_count && !bound_ready(vm, bindings, form_id)))))) {
        Defer *d = defer_push(vm, DF_FRAGMENT, form_id, args, argc);
        if (d) {
            d->alias = kind;
            d->index = index;
            d->log = (s16)log;
            d->bindings = bindings;
            return OSK_SCRIPT_STACK_DEFERRED;
        }
        if (vm->async) { /* queue full: load the class now */
            u32 id = 0;
            WITH_SYNC_CLASSES(id = run_fragment(vm, bindings, form_id, kind, index, log, args, argc));
            return id;
        }
        OSK_LOGW("script: deferred queue full, fragment %08X %u/%u dropped", form_id, kind, index);
        return 0;
    }
    OskScriptInst inst = find_instance(vm, form_id, 0, fg->class_name);
    if (!inst && f->attach_count) {
        /* T-QUEST3: first fragment of a form that is not attached yet (INFO, SCEN, PACK fragments): attach its VMAD
         * scripts with their property values. A bare instance left every property None (TIF fragments calling
         * SetStage on their quest property did nothing: FreeformMarkarthD, FreeformWhiterunQuest02..05, ...) */
        int byp = vm->defer_bypass;
        vm->defer_bypass = 1;
        WITH_SYNC_CLASSES(osk_script_attach_bound_as(vm, bindings, form_id, form_id));
        vm->defer_bypass = byp;
        inst = find_instance(vm, form_id, 0, fg->class_name);
    }
    if (!inst) inst = osk_script_instance_create(vm, form_id, 0, fg->class_name);
    if (!inst) return 0;
    return osk_script_call(vm, inst, fg->func_name, args, argc);
}

/* ------------------------------------------------------------------------------------------------ */
/* persistence                                                                                       */
/* ------------------------------------------------------------------------------------------------ */

typedef struct W {
    u8 *p;
    u32 n, cap;
    int overflow;
    u32 *seen; /* SEEN places of strings written before, by hash (NULL: every string in full) */
} W;
#define SEEN 4096u
#define STR_BEFORE 0xFFFFu /* in place of a string's length: a u32 follows, where in the blob the string stands in full */
#define VARS_BEFORE 0x8000u /* in an instance's variable count: a u32 follows, where another instance of its class has its
                             * variables, in the same order and with their names; here only the values */
#define SAVE_VERSION_PLAIN OSK_SCR_VERSION /* has neither */
#define SAVE_VERSION 2u

static void w_bytes(W *w, const void *d, u32 k) {
    if (w->n + k > w->cap) { w->overflow = 1; return; }
    memcpy(w->p + w->n, d, k);
    w->n += k;
}
static void w_u32(W *w, u32 v) { w_bytes(w, &v, 4); }
static void w_u16(W *w, u16 v) { w_bytes(w, &v, 2); }
static void w_u8(W *w, u8 v) { w_bytes(w, &v, 1); }
static void w_str(W *w, const char *s) {
    size_t n = strlen(s);
    const u16 l = (u16)(n < STR_BEFORE ? n : STR_BEFORE - 1u);
    if (w->seen && l > 4u) {
        u32 *at = &w->seen[osk_scr_name_hash(s, l) % SEEN];
        u16 k = 0;
        if (*at) memcpy(&k, w->p + *at, 2);
        if (*at && k == l && !memcmp(w->p + *at + 2, s, l)) { w_u16(w, STR_BEFORE); w_u32(w, *at); return; }
        if (w->n + 2u + l <= w->cap) *at = w->n;
    }
    w_u16(w, l);
    w_bytes(w, s, l);
}

/* Value encoding: u8 type, then: int/float/bool u32 raw; string: str; object: u32 form, u16 alias;
 * array: u8 elem, u32 n, values (no nested arrays in Papyrus). */
static void w_value(W *w, OskScriptVM *vm, OskScriptValue v) {
    w_u8(w, v.type);
    switch (v.type) {
    case OSK_SCR_T_INT: case OSK_SCR_T_FLOAT: case OSK_SCR_T_BOOL: w_u32(w, v.v.u); break;
    case OSK_SCR_T_STRING: w_str(w, str_of(vm, v)); break;
    case OSK_SCR_T_OBJECT: w_u32(w, v.v.u); w_u16(w, v.aux); break;
    case OSK_SCR_T_ARRAY: {
        Arr *a = arr_get(vm, v);
        w_u8(w, v.elem);
        w_u32(w, a ? a->len : 0xFFFFFFFFu);
        if (a) for (u32 i = 0; i < a->len; i++) w_value(w, vm, a->data[i]);
        break;
    }
    default: break;
    }
}

/* STKX has an entry for it: a named latent wait, a wait on the real clock, an object lock */
static int stack_extra(const Stack *st) {
    if (st->state == ST_FREE || !st->nframes) return 0;
    return (st->state == ST_WAIT_LATENT && st->lt_kind) || st->state == ST_WAIT_REAL || st->locked;
}

u32 osk_script_save(OskScriptVM *vm, void *out, u32 cap) {
    if (vm->defer_count) osk_script_flush_deferred(vm); /* T-P4: the blob has no queue: attach/run them now */
    W w = {(u8 *)out, 0, cap, 0, (u32 *)calloc(SEEN, sizeof(u32))};
    for (u32 i = 0; i < vm->class_cap; i++) vm->classes[i].saved = 0;
    u32 ngt = 0; /* T-QUEST2: game-time timers go to an extra 'TIMG' section, written only when there are any (saves without
                  * them keep the 3-section layout older builds read) */
    for (u32 i = 0; i < vm->cfg.max_timers; i++) ngt += vm->timers[i].used && vm->timers[i].game;
    u32 nev = 0; /* queued events (dispatched after the load) */
    for (u32 i = 0; i < vm->ev_count; i++) nev += inst_get(vm, vm->events[(vm->ev_head + i) % vm->cfg.max_events].inst) != NULL;
    u32 nsx = 0; /* threads 'STK2' does not say enough about */
    for (u32 i = 0; i < vm->nstacks; i++) nsx += stack_extra(&vm->stacks[i]);
    OskScrSaveHeader h = {OSK_SCR_MAGIC_SAVE, SAVE_VERSION, 0, (ngt ? 4u : 3u) + 1u + (nev ? 1u : 0u) + (nsx ? 1u : 0u)};
    w_bytes(&w, &h, sizeof h);
    /* VMST (first: the timers and waits below are relative to its clock): VM clock, real clock, random state */
    w_u32(&w, OSK_FOURCC('V', 'M', 'S', 'T'));
    w_u32(&w, 1);
    w_bytes(&w, &vm->time, 8);
    w_bytes(&w, &vm->real_time, 8);
    w_u32(&w, vm->rng);
    /* INST */
    w_u32(&w, OSK_FOURCC('I', 'N', 'S', 'T'));
    w_u32(&w, vm->inst_used);
    for (u32 i = 0; i < vm->inst_cap; i++) {
        Instance *in = &vm->inst[i];
        if (!in->cls) continue;
        w_u32(&w, in->form);
        w_u16(&w, in->alias);
        w_str(&w, osk_script_name_str(vm, in->cls->name));
        w_str(&w, in->state == 0xFFFFFFF0u ? "" : osk_script_name_str(vm, in->state));
        const u32 before = in->cls->total_vars < VARS_BEFORE ? in->cls->saved : 0;
        w_u16(&w, (u16)(in->cls->total_vars | (before ? VARS_BEFORE : 0u)));
        if (before) w_u32(&w, before);
        else in->cls->saved = w.n;
        for (ClassRT *c = in->cls; c; c = c->parent) {
            const OskScrVar *v = (const OskScrVar *)(c->base + c->h->var_off);
            for (u32 k = 0; k < c->h->var_count; k++) {
                if (!before) w_str(&w, osk_script_name_str(vm, v[k].name));
                w_value(&w, vm, in->vars[c->h->var_base + k]);
            }
        }
    }
    /* TIMR: (form, alias, class) of the instance, remaining, interval */
    u32 nt = 0;
    for (u32 i = 0; i < vm->cfg.max_timers; i++) nt += vm->timers[i].used && !vm->timers[i].game;
    w_u32(&w, OSK_FOURCC('T', 'I', 'M', 'R'));
    w_u32(&w, nt);
    for (u32 i = 0; i < vm->cfg.max_timers; i++) {
        Timer *t = &vm->timers[i];
        if (!t->used || t->game) continue;
        Instance *in = inst_get(vm, t->inst);
        w_u32(&w, in ? in->form : t->inst ? 0 : t->form);
        w_u16(&w, in ? in->alias : 0);
        w_str(&w, in ? osk_script_name_str(vm, in->cls->name) : "");
        f32 rem = (f32)(t->when - vm->time), iv = t->interval;
        w_bytes(&w, &rem, 4);
        w_bytes(&w, &iv, 4);
    }
    if (ngt) { /* TIMG: same entry layout, remaining / interval in game hours */
        w_u32(&w, OSK_FOURCC('T', 'I', 'M', 'G'));
        w_u32(&w, ngt);
        for (u32 i = 0; i < vm->cfg.max_timers; i++) {
            Timer *t = &vm->timers[i];
            if (!t->used || !t->game) continue;
            Instance *in = inst_get(vm, t->inst);
            w_u32(&w, in ? in->form : t->inst ? 0 : t->form);
            w_u16(&w, in ? in->alias : 0);
            w_str(&w, in ? osk_script_name_str(vm, in->cls->name) : "");
            f32 rem = (f32)(t->when - vm->game_hours), iv = t->interval;
            w_bytes(&w, &rem, 4);
            w_bytes(&w, &iv, 4);
        }
    }
    /* STK2 (Q3): live script threads, restorable: state, wait left, pending result, frames (class, function index +
     * name, pc, register base, instance (form, alias, class), self) and the registers in use. Replaces 'STAK' (v1
     * call chains only; still read and skipped). */
    u32 ns = 0;
    for (u32 i = 0; i < vm->nstacks; i++) ns += vm->stacks[i].state != ST_FREE && vm->stacks[i].nframes;
    w_u32(&w, OSK_FOURCC('S', 'T', 'K', '2'));
    w_u32(&w, ns);
    for (u32 i = 0; i < vm->nstacks; i++) {
        Stack *st = &vm->stacks[i];
        if (st->state == ST_FREE || !st->nframes) continue;
        /* a WaitMenuMode wait comes back as an ordinary wait of what was left */
        w_u8(&w, st->state == ST_WAIT_REAL ? (u8)ST_WAIT_TIME : st->state);
        f32 left = st->state == ST_WAIT_TIME ? (f32)(st->wake - vm->time)
                   : st->state == ST_WAIT_REAL ? (f32)(st->wake - vm->real_time)
                   : st->state == ST_WAIT_GAME ? (f32)(st->wake - vm->game_hours) : 0.f;
        w_bytes(&w, &left, 4);
        w_value(&w, vm, st->pending);
        w_u32(&w, st->nframes);
        for (u32 f = 0; f < st->nframes; f++) {
            const Frame *fr = &st->frames[f];
            Instance *in = inst_get(vm, fr->inst);
            w_str(&w, osk_script_name_str(vm, fr->cls->name));
            w_u32(&w, (u32)(fr->fn - funcs(fr->cls)));
            w_str(&w, osk_script_name_str(vm, fr->fn->name));
            w_u32(&w, fr->pc);
            w_u32(&w, fr->base);
            w_u32(&w, in ? in->form : 0);
            w_u16(&w, in ? in->alias : 0);
            w_str(&w, in ? osk_script_name_str(vm, in->cls->name) : "");
            w_value(&w, vm, fr->self);
        }
        const Frame *top = &st->frames[st->nframes - 1];
        u32 nregs = top->base + top->fn->reg_count;
        w_u32(&w, nregs);
        for (u32 k = 0; k < nregs; k++) w_value(&w, vm, st->regs[k]);
    }
    if (nsx) { /* STKX: place in STK2, size of the rest, state, latent wait (kind, a, b, flags, time left or < 0), lock */
        w_u32(&w, OSK_FOURCC('S', 'T', 'K', 'X'));
        w_u32(&w, nsx);
        u32 ord = 0;
        for (u32 i = 0; i < vm->nstacks; i++) {
            const Stack *st = &vm->stacks[i];
            if (st->state == ST_FREE || !st->nframes) continue;
            ord++;
            if (!stack_extra(st)) continue;
            const int lat = st->state == ST_WAIT_LATENT && st->lt_kind;
            const f32 left = lat && st->wake < NO_WAKE ? (f32)(st->wake - vm->time) : -1.f;
            w_u32(&w, ord);
            w_u16(&w, 1 + 4 * 4 + 1 + 1 + 4 + 2);
            w_u8(&w, st->state);
            w_u32(&w, lat ? st->lt_kind : 0);
            w_u32(&w, lat ? st->lt_a : 0);
            w_u32(&w, lat ? st->lt_b : 0);
            w_bytes(&w, &left, 4);
            w_u8(&w, lat ? st->lt_flags : 0);
            w_u8(&w, st->locked);
            w_u32(&w, st->lock_form);
            w_u16(&w, st->lock_alias);
        }
    }
    if (nev) { /* EVNT: (form, alias, class) of the receiving instance, event name, arguments */
        w_u32(&w, OSK_FOURCC('E', 'V', 'N', 'T'));
        w_u32(&w, nev);
        for (u32 i = 0; i < vm->ev_count; i++) {
            const Event *e = &vm->events[(vm->ev_head + i) % vm->cfg.max_events];
            Instance *in = inst_get(vm, e->inst);
            if (!in) continue;
            w_u32(&w, in->form);
            w_u16(&w, in->alias);
            w_str(&w, osk_script_name_str(vm, in->cls->name));
            w_str(&w, osk_script_name_str(vm, e->name));
            w_u8(&w, (u8)e->argc);
            for (u32 k = 0; k < e->argc; k++) w_value(&w, vm, e->args[k]);
        }
    }
    free(w.seen);
    if (w.overflow) return 0;
    memcpy((u8 *)out + offsetof(OskScrSaveHeader, size), &w.n, sizeof w.n); /* (`out` lies anywhere in a save) */
    return w.n;
}

typedef struct R {
    const u8 *p;
    u32 n, pos;
    int bad;
    u32 *strs; /* osk_script_load: SEEN handles of strings made so far, by hash (NULL: none kept) */
} R;
static void r_bytes(R *r, void *d, u32 k) {
    if (r->bad || k > r->n - r->pos) { r->bad = 1; memset(d, 0, k); return; }
    memcpy(d, r->p + r->pos, k);
    r->pos += k;
}
static u32 r_u32(R *r) { u32 v; r_bytes(r, &v, 4); return v; }
static u16 r_u16(R *r) { u16 v; r_bytes(r, &v, 2); return v; }
static u8 r_u8(R *r) { u8 v; r_bytes(r, &v, 1); return v; }
/* returns a pointer into the buffer (not NUL-terminated) */
static const char *r_str(R *r, u16 *len) {
    *len = r_u16(r);
    if (*len == STR_BEFORE) {
        const u32 at = r_u32(r);
        u16 l = 0;
        if (!r->bad && at < r->pos) memcpy(&l, r->p + at, 2); /* (the 6 bytes just read lie behind it) */
        if (!l || l == STR_BEFORE || l > r->pos - at - 2u) { r->bad = 1; *len = 0; return ""; }
        *len = l;
        return (const char *)r->p + at + 2;
    }
    if (r->bad || *len > r->n - r->pos) { r->bad = 1; *len = 0; return ""; }
    const char *s = (const char *)r->p + r->pos;
    r->pos += *len;
    return s;
}
/* An instance's variable count: *names stands at the variables that have the names (VARS_BEFORE), .p NULL = this one's own. */
static u16 r_var_count(R *r, R *names) {
    u16 n = r_u16(r);
    memset(names, 0, sizeof *names);
    if (!(n & VARS_BEFORE)) return n;
    *names = *r;
    names->pos = r_u32(r);
    if (r->bad || names->pos >= r->pos) { r->bad = 1; return 0; }
    names->n = r->pos;
    return (u16)(n & ~VARS_BEFORE);
}

static OskScriptValue r_value_depth(R *r, OskScriptVM *vm, int depth) {
    OskScriptValue v = osk_script_none();
    v.type = r_u8(r);
    if (r->bad) return v;
    switch (v.type) {
    case OSK_SCR_T_INT: case OSK_SCR_T_FLOAT: case OSK_SCR_T_BOOL: v.v.u = r_u32(r); break;
    case OSK_SCR_T_STRING: { /* equal ones share a handle (strings never change): thousands of scripts hold the same few */
        u16 l;
        const char *s = r_str(r, &l);
        u32 *had = r->strs ? &r->strs[osk_scr_name_hash(s, l) % SEEN] : NULL;
        const Str *t = had && *had ? &vm->strs[*had - 1] : NULL;
        if (t && t->used && t->len == l && !memcmp(t->p, s, l)) { v = vstr(*had); break; }
        v = vstr(l ? str_new(vm, s, l) : 0);
        if (had) *had = v.v.u;
        break;
    }
    case OSK_SCR_T_OBJECT: v.v.u = r_u32(r); v.aux = r_u16(r); break;
    case OSK_SCR_T_ARRAY: {
        u8 elem = r_u8(r);
        u32 n = r_u32(r);
        v = type_default(OSK_SCR_T_ARRAY, elem);
        if (r->bad || n == 0xFFFFFFFFu) break;
        if (depth >= 4 || n > r->n - r->pos) { r->bad = 1; break; }
        if (n <= 4096u) {
            v = osk_script_array_new(vm, elem, n);
            u32 len = 0;
            OskScriptValue *d = osk_script_array_data(vm, v, &len);
            for (u32 i = 0; i < n && !r->bad; i++) {
                OskScriptValue e = r_value_depth(r, vm, depth + 1);
                if (d && i < len) d[i] = e;
            }
        } else {
            /* Drain oversized array elements so the save stream stays synchronized */
            for (u32 i = 0; i < n && !r->bad; i++) (void)r_value_depth(r, vm, depth + 1);
        }
        break;
    }
    default: break;
    }
    return v;
}
static OskScriptValue r_value(R *r, OskScriptVM *vm) { return r_value_depth(r, vm, 0); }

/* One STK2 entry. Returns 1 when the thread was restored (0: entry consumed but dropped, e.g. a class changed). */
static int load_stack(OskScriptVM *vm, R *r, u32 ord) {
    u8 state = r_u8(r);
    f32 left;
    r_bytes(r, &left, 4);
    OskScriptValue pending = r_value(r, vm);
    u32 nf = r_u32(r);
    int ok = nf > 0 && nf <= vm->cfg.max_frames && !r->bad;
    u32 id = 0;
    Stack *st = ok ? stack_alloc(vm, &id) : NULL;
    if (st) st->state = ST_FREE; /* not live (GC, dispatch) until complete */
    ok = st != NULL;
    u32 max_reg_end = 0;
    char why[96] = "";
    for (u32 f = 0; f < nf && !r->bad; f++) {
        u16 l, cl, fl;
        const char *cn = r_str(r, &cl);
        u32 cls_name = name_lookup(vm, cn, cl);
        u32 fidx = r_u32(r);
        const char *fnn = r_str(r, &fl);
        u32 fn_name = name_lookup(vm, fnn, fl);
        u32 pc = r_u32(r), base = r_u32(r), iform = r_u32(r);
        u16 ialias = r_u16(r);
        const char *icn = r_str(r, &l);
        u32 icls = l ? name_lookup(vm, icn, l) : OSK_SCR_NONE;
        OskScriptValue self = r_value(r, vm);
        if (!ok || f >= vm->cfg.max_frames) { ok = 0; continue; }
        ClassRT *c = cls_name != OSK_SCR_NONE ? load_class(vm, cls_name, 0) : NULL;
        const OskScrFunc *fn = NULL;
        if (c && fidx < c->h->func_count && funcs(c)[fidx].name == fn_name) fn = &funcs(c)[fidx];
        if (!fn) ok = 0;
        /* pc == code_words is a frame at its end (an empty fragment queued but not run yet): exec returns from it */
        if (ok && (pc > fn->code_words || base > vm->cfg.stack_values || fn->reg_count > vm->cfg.stack_values - base)) ok = 0;
        OskScriptInst inst = icls != OSK_SCR_NONE ? find_instance(vm, iform, ialias, icls) : 0;
        if (icls != OSK_SCR_NONE && !inst) ok = 0;
        if (!ok) {
            if (!why[0]) snprintf(why, sizeof why, "%.*s.%.*s on %08x/%u: %s", cl > 40 ? 40 : (int)cl, cn, fl > 24 ? 24 : (int)fl, fnn,
                                  (unsigned)iform, (unsigned)ialias, !c ? "no class" : !fn ? "no function" : (icls != OSK_SCR_NONE && !inst) ? "no instance" : !st ? "no free thread" : "frame");
            continue;
        }
        u32 reg_end = base + fn->reg_count;
        if (reg_end > max_reg_end) max_reg_end = reg_end;
        Frame *fr = &st->frames[f];
        fr->cls = c;
        fr->fn = fn;
        fr->pc = pc;
        fr->base = base;
        fr->inst = inst;
        fr->self = self;
    }
    u32 nregs = r_u32(r);
    if (nregs > r->n - r->pos) { r->bad = 1; ok = 0; }
    if (ok && (nregs > vm->cfg.stack_values || nregs < max_reg_end)) ok = 0;
    for (u32 k = 0; k < nregs && !r->bad; k++) {
        OskScriptValue v = r_value(r, vm);
        if (ok) st->regs[k] = v;
    }
    if (!ok || r->bad) {
        if (st) st->state = ST_FREE;
        OSK_LOGW("script: a saved script thread could not be restored (scripts changed?) %s", why);
        return 0;
    }
    st->nframes = nf;
    st->pending = pending;
    st->ord = ord;
    if (state == ST_WAIT_TIME) {
        st->state = ST_WAIT_TIME;
        st->wake = vm->time + (left > 0 ? left : 0);
    } else if (state == ST_WAIT_GAME) {
        st->state = ST_WAIT_GAME;
        st->wake = vm->game_hours + (left > 0 ? (double)left : 0.0);
    } else if (state == ST_WAIT_LATENT) { /* the engine call it waited on is gone: complete it with its default result
                                           * (unless 'STKX' says what it was: load_stack_extra) */
        st->state = ST_WAIT_TIME;
        st->wake = vm->time;
    } else {
        st->state = ST_READY;
    }
    vm->st.stacks_restored++;
    return 1;
}

/* One STKX entry: the thread restored from that place of STK2 goes on with its real wait. */
static void load_stack_extra(OskScriptVM *vm, R *r) {
    const u32 ord = r_u32(r), size = r_u16(r), end = r->pos + size;
    const u8 state = r_u8(r);
    const u32 kind = r_u32(r), a = r_u32(r), b = r_u32(r);
    f32 left;
    r_bytes(r, &left, 4);
    const u8 flags = r_u8(r), locked = r_u8(r);
    const u32 lform = r_u32(r);
    const u16 lalias = r_u16(r);
    if (r->bad || end < r->pos || end > r->n) { r->bad = 1; return; }
    r->pos = end; /* newer builds may say more */
    Stack *st = NULL;
    for (u32 i = 0; i < vm->nstacks && !st; i++)
        if (vm->stacks[i].state != ST_FREE && vm->stacks[i].ord == ord) st = &vm->stacks[i];
    if (!st) return; /* dropped: a script changed */
    if (state == ST_WAIT_REAL && st->state == ST_WAIT_TIME) {
        st->state = ST_WAIT_REAL;
        st->wake += vm->real_time - vm->time;
    } else if (state == ST_WAIT_LATENT && kind) {
        if (flags & OSK_SCRIPT_LATENT_RERUN) st->state = ST_READY; /* its pc is still at the call */
        else {
            st->state = ST_WAIT_LATENT;
            st->lt_kind = kind, st->lt_a = a, st->lt_b = b, st->lt_flags = flags;
            st->wake = left >= 0.f ? vm->time + left : NO_WAKE;
            vm->ntagged++;
        }
    } else if (locked && st->state == ST_READY) {
        st->locked = 1, st->lock_form = lform, st->lock_alias = lalias;
        vm->nlocked++;
    }
}

/* Walks a value without a VM (osk_script_save_check): the same bytes r_value_depth takes. */
static void r_skip_value(R *r, int depth) {
    u16 l;
    switch (r_u8(r)) {
    case OSK_SCR_T_INT: case OSK_SCR_T_FLOAT: case OSK_SCR_T_BOOL: r_u32(r); break;
    case OSK_SCR_T_STRING: r_str(r, &l); break;
    case OSK_SCR_T_OBJECT: r_u32(r), r_u16(r); break;
    case OSK_SCR_T_ARRAY: {
        r_u8(r);
        const u32 n = r_u32(r);
        if (r->bad || n == 0xFFFFFFFFu) break;
        if (depth >= 4 || n > r->n - r->pos) { r->bad = 1; break; }
        for (u32 i = 0; i < n && !r->bad; i++) r_skip_value(r, depth + 1);
        break;
    }
    default: break;
    }
}
static void r_skip(R *r, u32 k) {
    if (r->bad || k > r->n - r->pos) r->bad = 1;
    else r->pos += k;
}

/* Would osk_script_load take all of it? Changes nothing: a load asks before it drops the running session. */
OskResult osk_script_save_check(const void *data, u32 size) {
    R r = {(const u8 *)data, size, 0, 0, NULL};
    OskScrSaveHeader h;
    u16 l;
    r_bytes(&r, &h, sizeof h);
    if (r.bad || h.magic != OSK_SCR_MAGIC_SAVE || (h.version != SAVE_VERSION_PLAIN && h.version != SAVE_VERSION)) return OSK_ERR_FORMAT;
    for (u32 s = 0; s < h.section_count && !r.bad; s++) {
        const u32 tag = r_u32(&r), count = r_u32(&r);
        for (u32 i = 0; i < count && !r.bad; i++) {
            if (tag == OSK_FOURCC('I', 'N', 'S', 'T')) {
                r_skip(&r, 6);
                r_str(&r, &l), r_str(&r, &l);
                R names;
                for (u32 k = r_var_count(&r, &names); k && !r.bad; k--) {
                    r_str(names.p ? &names : &r, &l), r_skip_value(&r, 0);
                    if (names.p) r_skip_value(&names, 0), r.bad |= names.bad;
                }
            } else if (tag == OSK_FOURCC('T', 'I', 'M', 'R') || tag == OSK_FOURCC('T', 'I', 'M', 'G')) {
                r_skip(&r, 6), r_str(&r, &l), r_skip(&r, 8);
            } else if (tag == OSK_FOURCC('V', 'M', 'S', 'T')) {
                r_skip(&r, 20);
            } else if (tag == OSK_FOURCC('E', 'V', 'N', 'T')) {
                r_skip(&r, 6), r_str(&r, &l), r_str(&r, &l);
                for (u32 k = r_u8(&r); k && !r.bad; k--) r_skip_value(&r, 0);
            } else if (tag == OSK_FOURCC('S', 'T', 'K', '2')) {
                r_skip(&r, 5), r_skip_value(&r, 0);
                for (u32 f = r_u32(&r); f && !r.bad; f--) {
                    r_str(&r, &l), r_skip(&r, 4), r_str(&r, &l), r_skip(&r, 14), r_str(&r, &l);
                    r_skip_value(&r, 0);
                }
                for (u32 k = r_u32(&r); k && !r.bad; k--) r_skip_value(&r, 0);
            } else if (tag == OSK_FOURCC('S', 'T', 'K', 'X')) {
                r_skip(&r, 4);
                l = r_u16(&r);
                if (l < 25u) r.bad = 1; /* what load_stack_extra reads of it */
                r_skip(&r, l);
            } else if (tag == OSK_FOURCC('S', 'T', 'A', 'K')) {
                r_skip(&r, 1);
                for (u32 f = r_u32(&r); f && !r.bad; f--) r_str(&r, &l), r_str(&r, &l), r_skip(&r, 4);
            } else return OSK_ERR_FORMAT;
        }
    }
    return r.bad ? OSK_ERR_FORMAT : OSK_OK;
}

#define SAVED_VARS 1024u
/* The value the data gives a variable of `in`, for those the save does not know: the script has got properties since (a DLC
 * that came later, as Dragonborn's on the quest of the dragons' souls: Miraak took none and stayed a ghost). */
static void bound_unsaved(OskScriptVM *vm, const void *bindings, u32 src_form, OskScriptInst h, const u32 *saved) {
    const Instance *in = inst_get(vm, h);
    const OskScrBindForm *f = src_form && in ? osk_script_bindings_find(bindings, src_form) : NULL;
    if (!f) return;
    const u8 *b = (const u8 *)bindings;
    const OskScrBindAttach *at = (const OskScrBindAttach *)(b + f->attach_off);
    for (u32 i = 0; i < f->attach_count; i++) {
        if (at[i].class_name != in->cls->name || (at[i].alias != in->alias && (at[i].alias || f->kind == OSK_SCR_BK_QUST))) continue;
        const OskScrBindProp *p = (const OskScrBindProp *)(b + at[i].prop_off);
        for (u32 k = 0; k < at[i].prop_count; k++) {
            ClassRT *owner;
            const OskScrProp *cp = find_prop(in->cls, p[k].name, &owner);
            if (cp && cp->var_slot < in->cls->total_vars && cp->var_slot < SAVED_VARS && !(saved[cp->var_slot >> 5] >> (cp->var_slot & 31) & 1))
                osk_script_instance_set_property(vm, h, p[k].name, bind_value(vm, b, p[k].value));
        }
    }
}
u32 osk_script_attach_missing(OskScriptVM *vm, const void *bindings, u32 src_form, u32 form_id, u32 event) {
    const OskScrBindForm *f = osk_script_bindings_find(bindings, src_form);
    const u8 *b = (const u8 *)bindings;
    const OskScrBindAttach *at = f ? (const OskScrBindAttach *)(b + f->attach_off) : NULL;
    const int async = vm->async;
    u32 made = 0;
    vm->async = 0;
    for (u32 i = 0; f && i < f->attach_count; i++) {
        if (at[i].alias == OSK_SCR_ATTACH_REMOVED || (src_form != form_id && bound_removed(bindings, form_id, at[i].class_name)) ||
            find_instance(vm, form_id, at[i].alias, at[i].class_name)) continue;
        const OskScriptInst inst = osk_script_instance_create(vm, form_id, at[i].alias, at[i].class_name);
        const OskScrBindProp *p = (const OskScrBindProp *)(b + at[i].prop_off);
        for (u32 k = 0; inst && k < at[i].prop_count; k++) osk_script_instance_set_property(vm, inst, p[k].name, bind_value(vm, b, p[k].value));
        if (inst && event != OSK_SCR_NONE) osk_script_send_event_to(vm, inst, event, NULL, 0);
        made += inst != 0;
    }
    vm->async = async;
    return made;
}

static void r_skip_value(R *r, int depth);
OskResult osk_script_load(OskScriptVM *vm, const void *data, u32 size) { return osk_script_load_bound(vm, data, size, NULL, NULL, NULL); }
OskResult osk_script_load_bound(OskScriptVM *vm, const void *data, u32 size, const void *bindings, OskScriptBaseOfFn base_of, void *user) {
    R r = {(const u8 *)data, size, 0, 0, NULL};
    OskScrSaveHeader h;
    r_bytes(&r, &h, sizeof h);
    if (r.bad || h.magic != OSK_SCR_MAGIC_SAVE || (h.version != SAVE_VERSION_PLAIN && h.version != SAVE_VERSION)) return OSK_ERR_FORMAT;
    char name[256];
    r.strs = (u32 *)calloc(SEEN, sizeof(u32));
    vm->no_gc = 1;
    int async = vm->async; /* T-P4: a load is a loading screen: classes load synchronously */
    vm->async = 0;
    for (u32 s = 0; s < h.section_count && !r.bad; s++) {
        u32 tag = r_u32(&r), count = r_u32(&r);
        if (tag == OSK_FOURCC('I', 'N', 'S', 'T') && count < r.n) instances_make_room(vm, vm->inst_used + count);
        for (u32 i = 0; i < count && !r.bad; i++) {
            if (tag == OSK_FOURCC('I', 'N', 'S', 'T')) {
                u32 form = r_u32(&r);
                u16 alias = r_u16(&r), l;
                const char *cn = r_str(&r, &l);
                u32 cls = name_lookup(vm, cn, l);
                const char *sn = r_str(&r, &l);
                u32 state = l ? name_lookup(vm, sn, l) : 0;
                R names;
                u16 nv = r_var_count(&r, &names);
                OskScriptInst inst = cls != OSK_SCR_NONE ? osk_script_instance_create(vm, form, alias, cls) : 0;
                Instance *in = inst_get(vm, inst);
                if (in) in->state = state == OSK_SCR_NONE ? 0xFFFFFFF0u : state;
                ClassRT *vc = in ? in->cls : NULL;
                u32 vk = 0, known = 0, saved[SAVED_VARS / 32u] = {0};
                for (u16 k = 0; k < nv && !r.bad; k++) {
                    const char *vn = r_str(names.p ? &names : &r, &l);
                    OskScriptValue v = r_value(&r, vm);
                    if (names.p) r_skip_value(&names, 0), r.bad |= names.bad;
                    if (!in) continue;
                    u32 vid = name_lookup(vm, vn, l);
                    int slot = -1;
                    /* osk_script_save emits vars in class-chain order (child -> parent). Match the expected class-chain
                     * slot first so a shadowed parent variable restores to its own slot instead of overwriting the child's. */
                    while (vc && vk >= vc->h->var_count) { vc = vc->parent; vk = 0; }
                    if (vc && vid != OSK_SCR_NONE) {
                        const OskScrVar *vs = (const OskScrVar *)(vc->base + vc->h->var_off);
                        if (vs[vk].name == vid) {
                            slot = (int)(vc->h->var_base + vk);
                            vk++;
                        }
                    }
                    if (slot < 0 && vid != OSK_SCR_NONE) slot = var_slot_by_name(in->cls, vid);
                    if (slot >= 0) in->vars[slot] = v, known++;
                    if (slot >= 0 && slot < (int)SAVED_VARS) saved[slot >> 5] |= 1u << (slot & 31);
                }
                if (in && bindings && !r.bad && known < in->cls->total_vars) {
                    const u32 base = base_of && !alias ? base_of(user, form) : 0;
                    if (base != form) bound_unsaved(vm, bindings, base, inst, saved);
                    bound_unsaved(vm, bindings, form, inst, saved); /* (the reference's own word goes over its base's) */
                }
            } else if (tag == OSK_FOURCC('T', 'I', 'M', 'R') || tag == OSK_FOURCC('T', 'I', 'M', 'G')) {
                u32 form = r_u32(&r);
                u16 alias = r_u16(&r), l;
                const char *cn = r_str(&r, &l);
                f32 rem, iv;
                r_bytes(&r, &rem, 4);
                r_bytes(&r, &iv, 4);
                u32 cls = name_lookup(vm, cn, l);
                OskScriptInst inst = cls != OSK_SCR_NONE ? find_instance(vm, form, alias, cls) : 0;
                if (inst || (!l && !alias && form)) timer_set(vm, inst, form, rem, iv, tag == OSK_FOURCC('T', 'I', 'M', 'G'));
            } else if (tag == OSK_FOURCC('V', 'M', 'S', 'T')) {
                double t, rt;
                r_bytes(&r, &t, 8);
                r_bytes(&r, &rt, 8);
                u32 seed = r_u32(&r);
                if (!r.bad) {
                    vm->time = t;
                    vm->real_time = rt;
                    if (seed) vm->rng = seed;
                }
            } else if (tag == OSK_FOURCC('E', 'V', 'N', 'T')) {
                u32 form = r_u32(&r);
                u16 alias = r_u16(&r), l;
                const char *cn = r_str(&r, &l);
                u32 cls = name_lookup(vm, cn, l);
                const char *en = r_str(&r, &l);
                u32 ev = name_lookup(vm, en, l);
                u8 argc = r_u8(&r);
                OskScriptValue args[OSK_SCRIPT_MAX_EVENT_ARGS];
                for (u32 k = 0; k < argc && !r.bad; k++) {
                    OskScriptValue v = r_value(&r, vm);
                    if (k < OSK_SCRIPT_MAX_EVENT_ARGS) args[k] = v;
                }
                OskScriptInst inst = cls != OSK_SCR_NONE ? find_instance(vm, form, alias, cls) : 0;
                if (inst && ev != OSK_SCR_NONE && !r.bad)
                    osk_script_send_event_to(vm, inst, ev, args, argc < OSK_SCRIPT_MAX_EVENT_ARGS ? argc : OSK_SCRIPT_MAX_EVENT_ARGS);
            } else if (tag == OSK_FOURCC('S', 'T', 'K', '2')) {
                if (!i) for (u32 k = 0; k < vm->nstacks; k++) vm->stacks[k].ord = 0;
                if (!load_stack(vm, &r, i + 1)) vm->st.stacks_dropped_on_load++;
            } else if (tag == OSK_FOURCC('S', 'T', 'K', 'X')) {
                load_stack_extra(vm, &r);
            } else if (tag == OSK_FOURCC('S', 'T', 'A', 'K')) {
                u16 l;
                r_u8(&r);
                u32 nf = r_u32(&r);
                for (u32 f = 0; f < nf && !r.bad; f++) { r_str(&r, &l); r_str(&r, &l); r_u32(&r); }
                /* a v1 save: only the call chains are in it, no registers: nothing to go on with (newer saves have STK2) */
            } else {
                vm->no_gc = 0;
                vm->async = async;
                free(r.strs);
                return OSK_ERR_FORMAT;
            }
        }
    }
    (void)name;
    free(r.strs);
    vm->no_gc = 0;
    vm->async = async;
    return r.bad ? OSK_ERR_FORMAT : OSK_OK;
}

/* Q3: back to the state right after create + binds (classes, literal maps, natives and the clock stay): every
 * instance (variables freed), the object map, all stacks (generation bumped so old stack ids die), queued events and
 * timers go; a GC pass then frees every dynamic string and array (nothing references them any more). */
void osk_script_reset(OskScriptVM *vm) {
    if (!vm) return;
    for (u32 i = 0; i < vm->inst_cap; i++) {
        Instance *in = &vm->inst[i];
        if (in->cls && in->vars) vm_free(vm, in->vars);
        memset(in, 0, sizeof *in);
    }
    vm->inst_used = 0;
    vm->inst_free_scan = 0;
    memset(vm->objmap_key, 0, sizeof(u64) * vm->objmap_cap);
    memset(vm->objmap_val, 0, sizeof(u32) * vm->objmap_cap);
    for (u32 s = 0; s < vm->nstacks; s++) {
        Stack *st = &vm->stacks[s];
        st->state = ST_FREE;
        st->nframes = 0;
        st->wake = 0;
        st->pending = osk_script_none();
        st->locked = 0;
        st->lt_kind = 0;
        st->gen = (u16)(st->gen + 1);
        if (!st->gen) st->gen = 1;
    }
    vm->rr = 0;
    vm->nlocked = 0;
    vm->ntagged = 0;
    vm->ev_head = vm->ev_count = 0;
    vm->defer_count = 0; /* T-P4 */
    memset(vm->timers, 0, sizeof(Timer) * vm->cfg.max_timers);
    gc(vm);
}

/* ------------------------------------------------------------------------------------------------ */
/* create / destroy / stats                                                                          */
/* ------------------------------------------------------------------------------------------------ */

static u32 pow2(u32 v) { u32 p = 1; while (p < v) p <<= 1; return p; }

#define CARVE(ptr, type, count)                                                          \
    do {                                                                                 \
        size_t _sz = OSK_ALIGN_UP(sizeof(type) * (size_t)(count), (size_t)16);           \
        if (used + _sz > cfg->mem_size) { OSK_LOGE("script: VM memory too small"); return NULL; } \
        ptr = (type *)(base + used);                                                     \
        memset(ptr, 0, _sz);                                                             \
        used += _sz;                                                                     \
    } while (0)

OskScriptVM *osk_script_vm_create(const OskScriptConfig *in_cfg, const void *index, u32 index_size) {
    const OskScrIndexHeader *ix = (const OskScrIndexHeader *)index;
    const char *bad = osk_scr_check_index(ix, index_size);
    if (bad) {
        OSK_LOGE("script: bad index payload (%s)", bad);
        return NULL;
    }
    OskScriptConfig c = *in_cfg;
    if (!c.max_classes) c.max_classes = 1024;
    c.max_classes = pow2(c.max_classes);
    if (!c.max_instances) c.max_instances = 4096;
    const u32 stacks_cap = c.max_stacks ? c.max_stacks : STACKS_MOST;
    if (!c.max_stacks) c.max_stacks = 64;
    if (!c.stack_values) c.stack_values = 512;
    if (!c.max_frames) c.max_frames = 48;
    if (!c.max_events) c.max_events = 256;
    if (!c.max_timers) c.max_timers = 512;
    if (!c.max_strings) c.max_strings = 16384;
    if (!c.max_arrays) c.max_arrays = 1024;
    if (!c.max_deferred) c.max_deferred = 128;
    const OskScriptConfig *cfg = &c;
    u8 *base = (u8 *)OSK_ALIGN_UP((uintptr_t)c.mem, (uintptr_t)16);
    size_t used = (size_t)(base - (u8 *)c.mem);
    OskScriptVM *vm;
    CARVE(vm, OskScriptVM, 1);
    vm->cfg = c;
    vm->ix = ix;
    vm->ixb = (const u8 *)index;
    vm->class_cap = c.max_classes;
    CARVE(vm->classes, ClassRT, c.max_classes);
    vm->inst_cap = c.max_instances;
    CARVE(vm->inst, Instance, c.max_instances);
    vm->objmap_cap = pow2(c.max_instances * 2);
    CARVE(vm->objmap_key, u64, vm->objmap_cap);
    CARVE(vm->objmap_val, u32, vm->objmap_cap);
    CARVE(vm->stacks, Stack, stacks_cap + 1); /* the last one: run_setter's spare; those between: stack_more */
    vm->stacks_cap = stacks_cap;
    vm->nstacks = c.max_stacks;
    for (u32 i = 0; i <= c.max_stacks; i++) {
        Stack *st = &vm->stacks[i < c.max_stacks ? i : stacks_cap];
        CARVE(st->frames, Frame, c.max_frames);
        CARVE(st->regs, OskScriptValue, c.stack_values);
    }
    CARVE(vm->events, Event, c.max_events);
    CARVE(vm->timers, Timer, c.max_timers);
    CARVE(vm->strs, Str, c.max_strings);
    CARVE(vm->arrs, Arr, c.max_arrays);
    CARVE(vm->natives, Native, ix->native_count ? ix->native_count : 1);
    CARVE(vm->defer, Defer, c.max_deferred);
    if (c.mem_size - used < 64 * 1024) { OSK_LOGE("script: VM memory too small for heap"); return NULL; }
    vm->heap = osk_heap_create((u8 *)c.mem + used, c.mem_size - used);
    if (!vm->heap) return NULL;
    vm->mem_total = c.mem_size;
    vm->st.fixed_bytes = used;
    for (u32 i = 0; i < OSK_SCR_BN_COUNT; i++) vm->bn[i] = ix->builtin_names[i];
    static const char *const kLoad[3] = {"onload", "oncellload", "oncellattach"}, *const kUse[3] = {"onactivate", "ontriggerenter", "onhit"};
    for (u32 i = 0; i < 3; i++) vm->ev_load[i] = osk_script_name(vm, kLoad[i]), vm->ev_use[i] = osk_script_name(vm, kUse[i]);
    osk_mem_track(OSK_MEM_SCRIPT, (ptrdiff_t)c.mem_size);
    for (u32 i = 0; i < ix->native_count; i++) vm->natives[i].pace = native_pace(osk_script_name_str(vm, native_tab(vm)[i].class_name), osk_script_name_str(vm, native_tab(vm)[i].func_name));
    bind_builtins(vm);
    { /* Utility.Random*: a different sequence every session (the game's are not repeatable either); OSK_SCRIPT_SEED=n
       * fixes it for replays / comparisons */
        const char *e = getenv("OSK_SCRIPT_SEED");
        u32 seed = e && *e ? (u32)strtoul(e, NULL, 0) : (u32)(osk_time_us() * 2654435761ull) ^ (u32)(uintptr_t)vm;
        osk_script_seed(vm, seed);
    }
    return vm;
}

void osk_script_vm_destroy(OskScriptVM *vm) {
    if (!vm) return;
    osk_mem_track(OSK_MEM_SCRIPT, -(ptrdiff_t)vm->mem_total);
    if (vm->inst_own) free(vm->inst), free(vm->objmap_key), free(vm->objmap_val);
    if (vm->strs_own) free(vm->strs);
    if (vm->arrs_own) free(vm->arrs);
    if (vm->timers_own) free(vm->timers);
    if (vm->events_own) free(vm->events);
    for (u32 i = 0; i < OSK_ARRAY_COUNT(vm->more); i++) free(vm->more[i]);
}

u32 osk_script_error_kinds(const OskScriptVM *vm, const char **what, u32 *count, u32 cap) {
    u32 n = 0;
    for (u32 k = 0; k < 16 && vm->err_kind[k] && n < cap; k++, n++) { what[n] = vm->err_kind[k]; count[n] = vm->err_kind_n[k]; }
    return n;
}

void osk_script_set_update_relay(OskScriptVM *vm, void (*fn)(void *, u32, u32), void *user) {
    vm->update_relay = fn;
    vm->update_relay_user = user;
}
void osk_script_set_trace(OskScriptVM *vm, void (*fn)(void *, u32, u32, u32), void *user) {
    vm->trace = fn;
    vm->trace_user = user;
}

void osk_script_stats(const OskScriptVM *vm, OskScriptStats *out) {
    *out = vm->st;
    out->fixed_bytes = vm->st.fixed_bytes;
    out->instances = vm->inst_used;
    out->strings_live = vm->strs_live;
    out->arrays_live = vm->arrs_live;
    u32 live = 0, waiting = 0;
    for (u32 i = 0; i < vm->nstacks; i++) {
        live += vm->stacks[i].state != ST_FREE;
        waiting += vm->stacks[i].state == ST_WAIT_TIME || vm->stacks[i].state == ST_WAIT_LATENT ||
                   vm->stacks[i].state == ST_WAIT_CLASS || vm->stacks[i].state == ST_WAIT_REAL ||
                   vm->stacks[i].state == ST_WAIT_GAME;
        out->stacks_class_wait += vm->stacks[i].state == ST_WAIT_CLASS;
    }
    out->deferred_now = vm->defer_count;
    for (u32 i = 0; i < vm->class_cap; i++) out->classes_pending += vm->classes[i].name && vm->classes[i].status == 3;
    out->stacks_live = live;
    out->stacks_waiting = waiting;
    OskHeapStats hs;
    osk_heap_stats(vm->heap, &hs);
    out->heap_used = hs.used;
    out->heap_peak = hs.peak_used;
    for (u32 i = 0; i < OSK_ARRAY_COUNT(vm->more) && vm->more[i]; i++)
        osk_heap_stats(vm->more[i], &hs), out->heap_used += hs.used, out->heap_peak += hs.peak_used;
    out->mem_total = vm->mem_total;
}
