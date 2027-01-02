/* Papyrus VM (engine/script). Owner: S. Runs compiled scripts (docs/script/script_format.h) in place.
 *
 * - All memory comes from one caller block (OskScriptConfig.mem), tracked under OSK_MEM_SCRIPT. Fixed tables
 *   (instances, stacks, events, timers, strings, arrays, class slots) are carved at create time; variable data
 *   (instance variables, dynamic strings, arrays, per-class literal maps) lives in a TLSF heap inside the block.
 *   Executing an instruction never allocates, except STRCAT / string casts / ARRAY_CREATE (heap; mark-sweep GC of
 *   strings and arrays when a table or the heap is full).
 * - Scripts are cooperative "threads" (stacks). osk_script_run() fires timers, dispatches queued events and runs
 *   ready stacks round-robin until the instruction/time budget is spent; a stack keeps its frames across runs.
 * - Latent natives (Utility.Wait, MoveTo...) suspend their stack: a native returns OSK_SCRIPT_LATENT and the
 *   engine completes it later with osk_script_resume(); osk_script_call_wait() suspends on the VM clock.
 * - Natives are bound by name at runtime (osk_script_bind_native); the VM itself only implements the handful it
 *   needs for its own semantics (Wait, Register/UnregisterForUpdate, Debug.Trace, Random*, GetCurrentRealTime).
 *   Unbound natives call the default handler (logs once per native, returns the type default).
 * - T-P4 async class loading (optional): with OskScriptConfig.class_request set and osk_script_set_async_classes(vm, 1),
 *   a class that is not resident is requested from the loader instead of read synchronously. Nothing waits on it:
 *     - a script thread whose instruction needs it (static call, method/property on a class with no instance, a cast or
 *       call on an object whose scripts are still attaching) is suspended and re-runs that instruction later;
 *     - engine calls that would create instances (osk_script_attach_bound*, osk_script_run_fragment*) are queued per
 *       object (form id) when one of their classes is missing, and every later event / attach / fragment for that
 *       object queues behind them, so per-object order is kept (attach -> OnInit -> stage fragment). The queue runs
 *       at the start of osk_script_run as classes arrive. Engine-side state (quest stages, aliases) is not delayed.
 *   osk_script_save flushes the queue first (synchronous loads: saving is a blocking operation anyway);
 *   osk_script_load and osk_script_reset run synchronously / clear it.
 * - Latent waits survive a save. A native that suspends with osk_script_call_latent names what it waits for (kind, a, b:
 *   forms or hashes, never pointers) and how long at most; the wait is saved with the thread and either goes on after the
 *   load (osk_script_latent_resume finds it by that name) or runs its call again (OSK_SCRIPT_LATENT_RERUN).
 * - Class payloads can go again: with OskScriptConfig.release_class and class_budget set, classes nobody uses (no
 *   instance, no thread inside, no loaded child class) are released least recently used first while the loaded payloads
 *   are over the budget, and read again when something needs them. Nothing is counted while instructions run: the look
 *   happens at the start of osk_script_run, at most once a second, only after a load went over the budget.
 * - Object lock (as the game's VM): one thread at a time runs in an object's scripts. A thread keeps the object while its
 *   turn is cut off, gives it up when it waits, makes a latent call or calls into another object, and needs it again
 *   before it goes on there. It never holds one object while it waits for another.
 * Not thread safe: call from the game thread. */
#ifndef OSK_SCRIPT_VM_H
#define OSK_SCRIPT_VM_H

#include <osk/script.h>

#include <osk/types.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef OskScrValue OskScriptValue;
typedef struct OskScriptVM OskScriptVM;
typedef u32 OskScriptInst; /* instance handle, 0 = none */

typedef struct OskScriptConfig {
    void *mem;
    size_t mem_size;
    u32 max_classes;      /* loaded class slots (power of two recommended), default 1024 */
    u32 max_instances;    /* default 4096 */
    u32 max_stacks;       /* concurrent script threads: no more than this; 0 = 64, and further ones (up to 384) as they are needed */
    u32 stack_values;     /* registers per stack, default 512 */
    u32 max_frames;       /* call depth per stack, default 48 */
    u32 max_events;       /* queued events, default 256 */
    u32 max_timers;       /* update registrations, default 512 */
    u32 max_strings;      /* string handles, default 16384 */
    u32 max_arrays;       /* default 1024 */
    /* Class payload loader: returns the in-place class payload for a name id, or NULL. Payloads must stay valid
     * while the VM lives, or until release_class gives them back. */
    const void *(*load_class)(void *user, u32 class_name_id, u64 key, u32 *size);
    void *loader_user;
    /* Optional engine type check used by casts to the engine's types (Actor, Quest...): 0 no, 1 yes, 2 yes and the class is
     * the engine's even if its script declares no natives (Activator, Key, Book...). NULL = always succeeds. */
    int (*form_is_a)(void *user, u32 form_id, u16 alias, u32 class_name_id);
    void *host_user;
    /* Optional: called when script code needs an instance on (form, alias) that does not exist (cast or call to a
     * script type). The engine may create instances (e.g. osk_script_attach_bound) and return nonzero; the VM then
     * retries the lookup. Called at most once per lookup. */
    int (*attach_on_demand)(void *user, OskScriptVM *vm, u32 form_id, u16 alias);
    int auto_state_begin_event; /* 1: send OnBeginState when an instance starts in its auto state (unverified) */
    /* T-P4: optional asynchronous class request. Returns 1 when load_class can now return the payload without
     * blocking (resident, or known to be missing), 0 while the read is in flight (it starts the read on the first
     * call; repeated calls must be cheap). Used only while async classes are on (osk_script_set_async_classes). */
    int (*class_request)(void *user, u32 class_name_id, u64 key);
    u32 max_deferred;           /* T-P4: queued engine calls waiting for classes, default 128 (full: run synchronously) */
    /* Optional: the VM is done with a payload load_class returned (it asks again when it needs the class). */
    void (*release_class)(void *user, u32 class_name_id, u64 key);
    u32 class_budget;           /* bytes of loaded payloads above which unused classes go (0 = keep them all) */
} OskScriptConfig;

enum { OSK_SCRIPT_DONE = 0, OSK_SCRIPT_LATENT = 1, OSK_SCRIPT_ERROR = -1 };
#define OSK_SCRIPT_STACK_DEFERRED 0xFFFF0000u /* T-P4: fragment queued (see osk_script_run_fragment) */

typedef struct OskScriptCall {
    OskScriptVM *vm;
    OskScriptValue self;     /* receiver (None for global natives) */
    const OskScriptValue *args;
    u32 argc;
    OskScriptValue ret;      /* native writes its result here (pre-set to the declared type's default) */
    u32 native_id;
    u32 stack;               /* stack id, for osk_script_resume after OSK_SCRIPT_LATENT */
    OskScriptInst caller;    /* instance whose code made the call (0 for global contexts) */
} OskScriptCall;

typedef int (*OskScriptNativeFn)(OskScriptCall *call, void *user);

typedef struct OskScriptStats {
    u64 instructions;        /* total executed */
    u64 native_calls, script_calls, events_dispatched, events_dropped;
    u64 loop_yields;         /* T-QUEST8: busy loops put off to the next run (LOOP_CAP) */
    u32 errors;              /* runtime errors (None receiver, missing function, bad index...) */
    u32 script_defects;      /* None receivers through a local the function never assigns: the original script
                                fails the same way (not counted in errors) */
    u32 unbound_native_calls;
    u32 stacks_live, stacks_waiting, stacks_peak;
    u32 instances, strings_live, arrays_live, gc_runs;
    u32 classes_loaded;
    size_t heap_used, heap_peak, mem_total;
    size_t fixed_bytes; /* tables carved at create (instances, stacks, events, strings...) */
    u32 stacks_restored, stacks_dropped_on_load; /* Q3: script threads restored from saves / dropped (class changed) */
    /* T-P4 async classes */
    u32 classes_pending;     /* requested, not resident yet (now) */
    u32 class_requests;      /* classes requested asynchronously (total) */
    u32 class_suspends;      /* script instructions suspended on a missing class / attaching object (total) */
    u32 stacks_class_wait;   /* script threads suspended on classes (now) */
    u32 deferred_now, deferred_peak; /* queued engine calls (now / peak) */
    u32 deferred_total, deferred_forced_sync; /* queued (total) / queue full, ran synchronously (total) */
    u32 class_bytes, class_bytes_peak;       /* loaded class payloads */
    u32 class_evictions, class_reloads;      /* classes released / needed again after that (total) */
} OskScriptStats;

OskScriptVM *osk_script_vm_create(const OskScriptConfig *cfg, const void *index, u32 index_size);
void osk_script_vm_destroy(OskScriptVM *vm);

/* ---- names / natives ---- */
u32 osk_script_name(const OskScriptVM *vm, const char *s);        /* name id or OSK_SCR_NONE */
const char *osk_script_name_str(const OskScriptVM *vm, u32 id);
u32 osk_script_native_find(const OskScriptVM *vm, const char *cls, const char *fn); /* OSK_SCR_NONE if absent */
OskResult osk_script_bind_native(OskScriptVM *vm, const char *cls, const char *fn, OskScriptNativeFn f, void *user);
/* What a native is bound to now (NULL: nothing), for a binding that adds to another one. */
OskScriptNativeFn osk_script_native_fn(const OskScriptVM *vm, const char *cls, const char *fn, void **user);
void osk_script_bind_default(OskScriptVM *vm, OskScriptNativeFn f, void *user);
u32 osk_script_native_count(const OskScriptVM *vm);
u32 osk_script_native_calls(const OskScriptVM *vm, u32 native_id); /* runtime call counter */
int osk_script_native_bound(const OskScriptVM *vm, u32 native_id);
const char *osk_script_native_label(const OskScriptVM *vm, u32 native_id, char *buf, u32 cap);

/* ---- instances ---- */
/* Creates a script instance on object (form, alias). Loads the class chain. Does not send OnInit. */
OskScriptInst osk_script_instance_create(OskScriptVM *vm, u32 form_id, u16 alias, u32 class_name_id);
OskScriptInst osk_script_instance_find(const OskScriptVM *vm, u32 form_id, u16 alias, u32 class_name_id);
/* Sets a property by name (auto properties write the backing variable; full properties are skipped). */
OskResult osk_script_instance_set_property(OskScriptVM *vm, OskScriptInst inst, u32 prop_name_id, OskScriptValue v);
OskResult osk_script_instance_get_var(const OskScriptVM *vm, OskScriptInst inst, u32 var_name_id, OskScriptValue *out);
/* First instance attached to (form, alias) with a variable of that name (any script class). */
OskResult osk_script_form_get_var(const OskScriptVM *vm, u32 form_id, u16 alias, u32 var_name_id, OskScriptValue *out);
int osk_script_form_in_state(const OskScriptVM *vm, u32 form_id, u16 alias, u32 state_name_id); /* a script of it is in that state */
void osk_script_form_each_var(const OskScriptVM *vm, u32 form_id, u16 alias, void (*fn)(void *user, const char *cls, const char *name, const OskScriptValue *v), void *user);
OskResult osk_script_form_set_number(OskScriptVM *vm, u32 form_id, const char *name, f32 x); /* the console's SetPQV */
u32 osk_script_instance_state(const OskScriptVM *vm, OskScriptInst inst);
/* T-QUEST2 (debug traces): form of an instance and its script class name ("" when the instance is gone) */
u32 osk_script_instance_form(const OskScriptVM *vm, OskScriptInst inst, const char **class_name);
/* Instantiates every script the bindings attach to form_id (alias scripts of quests too), applying VMAD property
 * values. Returns the number of instances created. */
/* T-QUEST8: the form's bound scripts start over (a quest that runs again): every variable of the instances on (form, alias)
 * back to its initial value, the state to the auto state, then the VMAD property values. No instance is created. */
void osk_script_reinit_object(OskScriptVM *vm, u32 form_id, u16 alias);
void osk_script_reapply_bound(OskScriptVM *vm, const void *bindings, u32 form_id);
u32 osk_script_attach_bound(OskScriptVM *vm, const void *bindings, u32 form_id);
/* Attaches the scripts bound to src_form onto object form_id (base object -> reference). */
u32 osk_script_attach_bound_as(OskScriptVM *vm, const void *bindings, u32 src_form, u32 form_id);
/* Reference activation: base object's scripts + the reference's own VMAD (reference property values win). */
u32 osk_script_attach_reference(OskScriptVM *vm, const void *bindings, u32 ref_form_id, u32 base_form_id);
/* A new instance set of a form that has many at once (a magic effect on each of those it is on): its bound scripts on
 * object (form, alias) as they begin, whatever ran there before. */
void osk_script_attach_new(OskScriptVM *vm, const void *bindings, u32 form_id, u16 alias);
/* Something of (form, alias) runs, waits or is queued (its timers do not count). */
int osk_script_object_busy(const OskScriptVM *vm, u32 form_id, u16 alias);
const OskScrBindForm *osk_script_bindings_find(const void *bindings, u32 form_id);
/* Starts the fragment function bound to (form, kind, index) (quest stage, dialogue begin/end, ...).
 * Returns the stack id (>0) or 0 if no fragment / no instance; OSK_SCRIPT_STACK_DEFERRED when the call was queued
 * for a class still loading (T-P4; nonzero, not a live stack id). */
u32 osk_script_run_fragment(OskScriptVM *vm, const void *bindings, u32 form_id, u16 kind, u16 index);
/* Same with arguments (topic info fragments take ObjectReference akSpeakerRef). */
u32 osk_script_run_fragment_args(OskScriptVM *vm, const void *bindings, u32 form_id, u16 kind, u16 index,
                                 const OskScriptValue *args, u32 argc);
/* Quest stage fragment of one log entry (`log` < 0 = the first fragment of the stage, as osk_script_run_fragment). */
u32 osk_script_run_fragment_log(OskScriptVM *vm, const void *bindings, u32 form_id, u16 kind, u16 index, s32 log);

/* ---- events & calls ---- */
static inline OskScriptValue osk_script_obj(u32 form_id, u16 alias) {
    OskScriptValue v; v.type = OSK_SCR_T_OBJECT; v.elem = 0; v.aux = alias; v.v.u = form_id; return v;
}
static inline OskScriptValue osk_script_int(s32 i) { OskScriptValue v; v.type = OSK_SCR_T_INT; v.elem = 0; v.aux = 0; v.v.i = i; return v; }
static inline OskScriptValue osk_script_float(f32 f) { OskScriptValue v; v.type = OSK_SCR_T_FLOAT; v.elem = 0; v.aux = 0; v.v.f = f; return v; }
static inline OskScriptValue osk_script_bool(int b) { OskScriptValue v; v.type = OSK_SCR_T_BOOL; v.elem = 0; v.aux = 0; v.v.i = b ? 1 : 0; return v; }
static inline OskScriptValue osk_script_none(void) { OskScriptValue v; v.type = OSK_SCR_T_NONE; v.elem = 0; v.aux = 0; v.v.u = 0; return v; }
OskScriptValue osk_script_none_unlinked(void); /* None for a link the data gives a reference none of: using it is the script's defect, not the engine's */

#define OSK_SCRIPT_MAX_EVENT_ARGS 12 /* the longest vanilla events (OnTrapHit, OnTrapHitStart) have ten */
/* Queues an event for every script instance on `target` (all scripts attached to the object). */
OskResult osk_script_send_event(OskScriptVM *vm, OskScriptValue target, u32 event_name_id, const OskScriptValue *args, u32 argc);
/* Queues an event (or any method call) for one instance. */
/* T-QUEST7: 1 when a script on `target` handles the event (a non-empty handler in its current state). */
int osk_script_handles(OskScriptVM *vm, OskScriptValue target, u32 event_name_id);
/* T-QUEST8: the event to the scripts of `target` that handle it in their current state (the others never see it). */
void osk_script_send_event_handled(OskScriptVM *vm, OskScriptValue target, u32 name, const OskScriptValue *args, u32 argc);
/* ... to the scripts of the object that aren't in the middle of that very event already (load events after a saved game is read) */
void osk_script_send_event_again(OskScriptVM *vm, OskScriptValue target, u32 name);
OskResult osk_script_send_event_to(OskScriptVM *vm, OskScriptInst inst, u32 event_name_id, const OskScriptValue *args, u32 argc);
/* Starts a call immediately on a new stack (runs at the next osk_script_run). Returns stack id or 0. */
u32 osk_script_call(OskScriptVM *vm, OskScriptInst inst, u32 func_name_id, const OskScriptValue *args, u32 argc);
/* Starts a script-defined global function: Class.Func(args). */
u32 osk_script_call_static(OskScriptVM *vm, u32 class_name_id, u32 func_name_id, const OskScriptValue *args, u32 argc);

/* Advances the VM clock by dt seconds (timers, waits), dispatches events, runs stacks until all are blocked or
 * the budget is spent (max_instructions == 0: unlimited; budget_us == 0: no time limit). Returns instructions run. */
u64 osk_script_run(OskScriptVM *vm, f32 dt, u32 budget_us, u64 max_instructions);
/* Completes a latent native: writes `ret` to the call's destination and makes the stack ready. */
OskResult osk_script_resume(OskScriptVM *vm, u32 stack, OskScriptValue ret);
/* From inside a native: suspend the calling stack for `seconds` of VM time; return its result. */
int osk_script_call_wait(OskScriptCall *call, f32 seconds);
/* From inside a native: suspend the calling stack for `hours` of game clock time (Utility.WaitGameTime). */
int osk_script_call_wait_game(OskScriptCall *call, f32 hours);
int osk_script_stack_alive(const OskScriptVM *vm, u32 stack);
/* From inside a native: suspend the calling stack until osk_script_resume(stack) or osk_script_latent_resume(kind, a, b);
 * return its result. After `seconds` of VM time (<= 0: no limit) it goes on with call->ret as it is now. The wait is saved
 * with the thread: after a load it goes on waiting under the same name with the time that was left, or, with
 * OSK_SCRIPT_LATENT_RERUN, makes its call again with the same arguments (a message box is shown again, an actor sets out
 * again). kind: the engine's own number, not 0. */
enum { OSK_SCRIPT_LATENT_RERUN = 1 };
int osk_script_call_latent(OskScriptCall *call, u32 kind, u32 a, u32 b, f32 seconds, u32 flags);
/* Completes every such wait for (kind, a, b) with `ret`. Returns how many. */
u32 osk_script_latent_resume(OskScriptVM *vm, u32 kind, u32 a, u32 b, OskScriptValue ret);
/* How many threads wait in osk_script_call_latent (of `kind`; 0 = any): cheap, for callers that can skip work. */
u32 osk_script_latent_count(const OskScriptVM *vm, u32 kind);
int osk_script_latent_on(const OskScriptVM *vm, u32 kind, u32 a); /* one of them waits for (kind, a, anything) */
/* RAM pressure: releases classes nobody uses, least recently used first, until at most `target_bytes` of payloads are
 * loaded (needs release_class). Returns the bytes released. Not from inside a native. */
size_t osk_script_trim_classes(OskScriptVM *vm, size_t target_bytes);
/* 1 when the class is loaded now (tests, tools) */
int osk_script_class_loaded(const OskScriptVM *vm, u32 class_name_id);
/* Real clock: advances with osk_script_run's dt and, while the game is paused in a menu (osk_script_run not called or
 * called with dt 0), with osk_script_tick_real. Utility.WaitMenuMode and GetCurrentRealTime use it. */
void osk_script_tick_real(OskScriptVM *vm, f32 dt);
double osk_script_real_time(const OskScriptVM *vm);
/* Utility.IsInMenuMode */
void osk_script_set_menu_mode(OskScriptVM *vm, int on);
int osk_script_menu_mode(const OskScriptVM *vm);
/* Utility.RandomInt / RandomFloat state (saved with the VM; seeded at create, or from OSK_SCRIPT_SEED) */
void osk_script_seed(OskScriptVM *vm, u32 seed);
u32 osk_script_rng_state(const OskScriptVM *vm);
double osk_script_time(const OskScriptVM *vm);
/* T-QUEST2: game clock (hours) for RegisterFor(Single)UpdateGameTime timers; the quest system sets it every update.
 * next_game_timer: the earliest pending game-time timer (game hours), -1 = none (a player "waits" until then). */
void osk_script_set_game_hours(OskScriptVM *vm, double hours);
double osk_script_game_hours(const OskScriptVM *vm);
void osk_script_object_unregister(OskScriptVM *vm, u32 form, u16 alias); /* no OnUpdate or OnUpdateGameTime comes any more: it is gone */
double osk_script_next_game_timer(const OskScriptVM *vm, u32 form); /* form != 0: only that object's scripts (quest + its aliases) */
int osk_script_has_timer(const OskScriptVM *vm, u32 form); /* that object's scripts wait for an update in real time (RegisterForUpdate) */
void osk_script_drop_timers(OskScriptVM *vm, u32 form); /* a quest that stops: neither it nor its aliases are updated any more */

/* ---- strings & arrays ---- */
OskScriptValue osk_script_string(OskScriptVM *vm, const char *s); /* copies */
const char *osk_script_string_get(const OskScriptVM *vm, OskScriptValue v); /* "" if not a string */
OskScriptValue osk_script_array_new(OskScriptVM *vm, u8 elem, u32 len);
OskScriptValue *osk_script_array_data(OskScriptVM *vm, OskScriptValue arr, u32 *len);

/* ---- persistence: instances, variables, states, timers, queued events and live script threads ('STK2': frames, registers,
 * wait state; 'STKX': what a latent call waits for, real-time waits, object locks; saves without either load as before) ----
 * A thread waiting on a latent native that did not name its wait resumes with the native's default result. */
/* Writes a save blob (format in script_format.h). Returns bytes written, or 0 if cap is too small. */
u32 osk_script_save(OskScriptVM *vm, void *out, u32 cap);
/* Restores instances/variables/states/timers into a VM created from the same scripts. */
OskResult osk_script_load(OskScriptVM *vm, const void *data, u32 size);
/* ... and a property the save does not know (its script has got it since: a DLC that came later) gets the data's value.
 * base_of: the form a reference's scripts come from (0: none). */
typedef u32 (*OskScriptBaseOfFn)(void *user, u32 form);
OskResult osk_script_load_bound(OskScriptVM *vm, const void *data, u32 size, const void *bindings, OskScriptBaseOfFn base_of, void *user);
/* The scripts src_form has in the data and form_id not yet, made now; `event` (OnInit; OSK_SCR_NONE: none) goes to each. */
u32 osk_script_attach_missing(OskScriptVM *vm, const void *bindings, u32 src_form, u32 form_id, u32 event);
OskResult osk_script_save_check(const void *data, u32 size); /* would osk_script_load take it? changes nothing */
/* Q3: drops all runtime state (instances + variables, stacks, queued events, timers, dynamic strings/arrays); keeps
 * loaded classes, bound natives and the VM clock. Call before osk_script_load to restore a save into a used VM. */
void osk_script_reset(OskScriptVM *vm);

/* T-P4: async class loading on/off (needs OskScriptConfig.class_request; off = every load is synchronous, the
 * behaviour before T-P4). Turn it on after init (start-game quests load synchronously). */
void osk_script_set_async_classes(OskScriptVM *vm, int on);
/* Optional: the object a VMAD (data) value stands for in a property of class class_name_id; 0 = the value itself. The
 * game fills an Actor / ObjectReference property that the data gives a unique ActorBase with that actor's reference
 * (dunDarklightQST's stage 16 trigger waits for "TriggerActor" = Illia's NPC_ record). Set by the quest system. */
typedef u32 (*OskScriptObjectForClassFn)(void *user, u32 form_id, u32 class_name_id);
void osk_script_set_object_resolver(OskScriptVM *vm, OskScriptObjectForClassFn fn, void *user);
/* T-P4: runs every queued engine call now, loading their classes synchronously, and wakes threads suspended on
 * classes. Called by osk_script_save; returns the number of calls run. */
u32 osk_script_flush_deferred(OskScriptVM *vm);

void osk_script_stats(const OskScriptVM *vm, OskScriptStats *out);
/* Runtime error histogram by kind (static strings). Returns the number of kinds written. */
u32 osk_script_error_kinds(const OskScriptVM *vm, const char **what, u32 *count, u32 cap);
/* Per-call trace hook (host tools): called for every script function entered. */
/* OnUpdate / OnUpdateGameTime of a form (`event`), for the quest aliases it fills: the VM knows only the form's own scripts. */
void osk_script_set_update_relay(OskScriptVM *vm, void (*fn)(void *user, u32 form, u32 event), void *user);
void osk_script_set_trace(OskScriptVM *vm, void (*fn)(void *user, u32 class_name, u32 func_name, u32 depth), void *user);

#ifdef __cplusplus
}
#endif

#endif
