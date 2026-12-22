/* Save slots + worker thread: file IO never runs on the game thread. One job at a time; the game thread polls.
 * Owner: U1. */
#include "save/save.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "core/mem.h"
#include "core/profile.h"
#include "platform/thread.h"

static struct {
    int ok;
    char dir[256];
    OskThread *thread;
    OskSemaphore wake;
    atomic_int state;        /* 0 idle, 1 queued/running, 2 done (result waiting for poll) */
    atomic_int quit;
    /* job (written by the game thread while idle, read by the worker) */
    int op, slot;
    u8 *wbuf;                /* write image copy */
    u32 wcap, wsize;
    u8 *rbuf;                /* worker read buffer */
    u32 rcap;
    u8 *rpub;                /* main-thread published read copy (never aliased by worker after poll) */
    u32 rpub_cap;
    /* result (written by the worker before state = 2) */
    OskSaveIoResult res;
    OskSaveSlotInfo slots[OSK_SAVE_TOTAL_SLOTS];
    OskSaveSlotInfo slots_work[OSK_SAVE_TOTAL_SLOTS];
} IO;

const char *osk_save_io_dir(void) { return IO.dir; }

void osk_save_slot_path(int slot, char *out, size_t cap) {
    if (slot == OSK_SAVE_SLOT_QUICK) snprintf(out, cap, "%squicksave.oss", IO.dir);
    else if (slot == OSK_SAVE_SLOT_SETTINGS) snprintf(out, cap, "%ssettings.oss", IO.dir);
    else if (osk_save_slot_is_auto(slot))
        snprintf(out, cap, "%sautosave%d.oss", IO.dir, slot - OSK_SAVE_SLOT_AUTO_BASE + 1);
    else snprintf(out, cap, "%sslot%d.oss", IO.dir, slot);
}

static void scan_slots(void) {
    for (int s = 0; s < OSK_SAVE_TOTAL_SLOTS; s++) {
        char path[320];
        OskSaveSlotInfo *si = &IO.slots_work[s];
        memset(si, 0, sizeof *si);
        osk_save_slot_path(s, path, sizeof path);
        /* the header only (its CRC, the file size): listing slots never reads whole saves; a load still
         * checks every chunk (osk_save_read_file) */
        OskResult r = osk_save_read_header(path, &si->hdr);
        if (r == OSK_OK) si->valid = 1;
        else {
            memset(&si->hdr, 0, sizeof si->hdr);
            if (r != OSK_ERR_NOT_FOUND) si->corrupt = 1;
        }
    }
}

static int worker(void *arg) {
    (void)arg;
    for (;;) {
        osk_sem_wait(&IO.wake);
        if (atomic_load(&IO.quit)) break;
        u64 t0 = osk_time_us();
        OskSaveIoResult r;
        memset(&r, 0, sizeof r);
        r.op = IO.op;
        r.slot = IO.slot;
        char path[320];
        osk_save_slot_path(IO.slot, path, sizeof path);
        switch (IO.op) {
        case OSK_SAVE_OP_WRITE:
            r.result = osk_save_write_file(path, IO.wbuf, IO.wsize);
            r.size = IO.wsize;
            scan_slots();
            break;
        case OSK_SAVE_OP_READ: {
            const u64 want = osk_save_file_size(path);
            if (want > IO.rcap && want < (64u << 20)) { /* a long game's: more than any before */
                u8 *nb = (u8 *)realloc(IO.rbuf, (size_t)want);
                if (nb) osk_mem_track(OSK_MEM_CORE, (ptrdiff_t)want - (ptrdiff_t)IO.rcap), IO.rbuf = nb, IO.rcap = (u32)want;
            }
            s64 n = osk_save_read_file(path, IO.rbuf, IO.rcap);
            r.result = n < 0 ? (OskResult)n : OSK_OK;
            if (n >= 0) { r.data = IO.rbuf; r.size = (u32)n; }
            break;
        }
        case OSK_SAVE_OP_DELETE:
            r.result = osk_save_remove_file(path);
            scan_slots();
            break;
        case OSK_SAVE_OP_SCAN:
        default:
            scan_slots();
            r.result = OSK_OK;
            break;
        }
        r.io_us = (u32)(osk_time_us() - t0);
        IO.res = r;
        atomic_store_explicit(&IO.state, 2, memory_order_release);
    }
    return 0;
}

OskResult osk_save_io_init(const char *dir, u32 read_cap) {
    memset(&IO, 0, sizeof IO);
    snprintf(IO.dir, sizeof IO.dir, "%s", dir);
    if (osk_savefs_mkdir(IO.dir) != OSK_OK) OSK_LOGW("save: cannot create %s", IO.dir);
    IO.rcap = read_cap ? read_cap : (4u << 20);
    IO.rbuf = (u8 *)malloc(IO.rcap);
    if (!IO.rbuf) return OSK_ERR_NOMEM;
    osk_mem_track(OSK_MEM_CORE, (ptrdiff_t)IO.rcap);
    IO.wbuf = (u8 *)malloc(IO.rcap); /* now, not at the first save: hours later the heap may have no such piece left */
    if (IO.wbuf) IO.wcap = IO.rcap, osk_mem_track(OSK_MEM_CORE, (ptrdiff_t)IO.wcap);
    osk_sem_init(&IO.wake, 0);
    IO.thread = osk_thread_create("osk_save_io", worker, NULL, OSK_PRIO_LOW, OSK_CORE_ANY, 32u * 1024u);
    if (!IO.thread) {
        osk_mem_track(OSK_MEM_CORE, -(ptrdiff_t)IO.rcap - (ptrdiff_t)IO.wcap);
        free(IO.rbuf), free(IO.wbuf);
        IO.rbuf = IO.wbuf = NULL, IO.wcap = 0;
        return OSK_ERR_GENERIC;
    }
    IO.ok = 1;
    OSK_LOGI("save: dir %s", IO.dir);
    return OSK_OK;
}

void osk_save_io_shutdown(void) {
    if (!IO.ok) return;
    while (atomic_load(&IO.state) == 1) osk_thread_sleep_us(1000); /* let a running write finish */
    atomic_store(&IO.quit, 1);
    osk_sem_signal(&IO.wake, 1);
    osk_thread_join(IO.thread);
    osk_sem_destroy(&IO.wake);
    osk_mem_track(OSK_MEM_CORE, -(ptrdiff_t)IO.rcap);
    osk_mem_track(OSK_MEM_CORE, -(ptrdiff_t)IO.rpub_cap);
    osk_mem_track(OSK_MEM_CORE, -(ptrdiff_t)IO.wcap);
    free(IO.rbuf);
    free(IO.rpub);
    free(IO.wbuf);
    memset(&IO, 0, sizeof IO);
}

int osk_save_io_busy(void) { return IO.ok && atomic_load(&IO.state) != 0; }

static OskResult submit(int op, int slot) {
    if (!IO.ok) return OSK_ERR_GENERIC;
    if (slot < 0 || slot > OSK_SAVE_SLOT_SETTINGS) return OSK_ERR_NOT_FOUND;
    if (atomic_load(&IO.state) != 0) return OSK_ERR_BUSY;
    IO.op = op;
    IO.slot = slot;
    atomic_store(&IO.state, 1);
    osk_sem_signal(&IO.wake, 1);
    return OSK_OK;
}

OskResult osk_save_io_write(int slot, const void *image, u32 size) {
    if (!IO.ok) return OSK_ERR_GENERIC;
    if (atomic_load(&IO.state) != 0) return OSK_ERR_BUSY;
    if (size > IO.wcap) {
        u8 *nb = (u8 *)realloc(IO.wbuf, size);
        if (!nb) return OSK_ERR_NOMEM;
        osk_mem_track(OSK_MEM_CORE, (ptrdiff_t)size - (ptrdiff_t)IO.wcap);
        IO.wbuf = nb;
        IO.wcap = size;
    }
    memcpy(IO.wbuf, image, size);
    IO.wsize = size;
    return submit(OSK_SAVE_OP_WRITE, slot);
}

OskResult osk_save_io_read(int slot) { return submit(OSK_SAVE_OP_READ, slot); }
OskResult osk_save_io_scan(void) { return submit(OSK_SAVE_OP_SCAN, 0); }
OskResult osk_save_io_delete(int slot) { return submit(OSK_SAVE_OP_DELETE, slot); }

int osk_save_io_poll(OskSaveIoResult *out) {
    if (!IO.ok || atomic_load_explicit(&IO.state, memory_order_acquire) != 2) return 0;
    *out = IO.res;
    if (IO.res.op == OSK_SAVE_OP_READ && IO.res.result == OSK_OK && IO.res.data && IO.res.size) {
        if (IO.res.size > IO.rpub_cap) {
            u8 *nb = (u8 *)realloc(IO.rpub, IO.res.size);
            if (nb) {
                osk_mem_track(OSK_MEM_CORE, (ptrdiff_t)IO.res.size - (ptrdiff_t)IO.rpub_cap);
                IO.rpub = nb;
                IO.rpub_cap = IO.res.size;
            } /* no memory: the worker's own buffer, good until the next request */
        }
        if (IO.res.size <= IO.rpub_cap) {
            memcpy(IO.rpub, IO.rbuf, IO.res.size);
            out->data = IO.rpub;
        }
    } else if (IO.res.op == OSK_SAVE_OP_READ) {
        out->data = NULL;
    }
    if (IO.res.op != OSK_SAVE_OP_READ) memcpy(IO.slots, IO.slots_work, sizeof IO.slots);
    atomic_store_explicit(&IO.state, 0, memory_order_release);
    return 1;
}

const OskSaveSlotInfo *osk_save_io_slot(int slot) {
    if (slot < 0 || slot >= OSK_SAVE_TOTAL_SLOTS) return NULL;
    return &IO.slots[slot];
}

static int slot_newer(int a, int b) { /* of two valid slots; equals: the lower slot */
    const OskSaveHeader *x = &IO.slots[a].hdr, *y = &IO.slots[b].hdr;
    if (x->save_index != y->save_index) return x->save_index > y->save_index;
    if (x->timestamp != y->timestamp) return x->timestamp > y->timestamp;
    return a < b;
}
int osk_save_io_latest_before(int slot) {
    int best = -1;
    if (slot >= OSK_SAVE_TOTAL_SLOTS) return -1;
    for (int s = 0; s < OSK_SAVE_TOTAL_SLOTS; s++) {
        if (s == slot || !IO.slots[s].valid || (slot >= 0 && !slot_newer(slot, s))) continue;
        if (best < 0 || slot_newer(s, best)) best = s;
    }
    return best;
}
int osk_save_io_latest(void) { return osk_save_io_latest_before(-1); }

OskReloadStep osk_save_reload_tick(OskSaveReload *r, int wanted, int *slot) {
    if (!wanted) { memset(r, 0, sizeof *r); return OSK_RELOAD_NOTHING; }
    if (r->reading || r->gave_up || osk_save_io_busy()) return OSK_RELOAD_NOTHING;
    const int s = osk_save_io_latest_before(r->tried - 1);
    if (s < 0) { r->gave_up = 1; return OSK_RELOAD_NONE_LEFT; }
    if (osk_save_io_read(s) != OSK_OK) return OSK_RELOAD_NOTHING; /* the next tick asks again */
    r->tried = s + 1;
    r->reading = 1;
    if (slot) *slot = s;
    return OSK_RELOAD_READING;
}
void osk_save_reload_failed(OskSaveReload *r) { r->reading = 0; }

u32 osk_save_io_max_index(void) {
    u32 best = 0;
    for (int s = 0; s < OSK_SAVE_TOTAL_SLOTS; s++) {
        const OskSaveSlotInfo *si = &IO.slots[s];
        if (si->valid && si->hdr.save_index > best) best = si->hdr.save_index;
    }
    return best;
}

/* ------------------------------------------------------------------ rotating autosave scheduler */
static struct {
    int inited;
    OskAutosaveConfig cfg;
    OskAutosaveReason pending;
    f32 menu_elapsed_sec;  /* since the last save of any kind */
    int prev_in_menu;
    int player_in_combat;
    f32 player_health;     /* fraction of the maximum */
    int cursor; /* fallback ring cursor 0..OSK_SAVE_AUTO_SLOTS-1 when slots are unwritten */
} AUTO;

static void auto_ensure_init(void) {
    if (AUTO.inited) return;
    AUTO.inited = 1;
    AUTO.cfg.enabled = 1;
    AUTO.cfg.on_rest = 1;
    AUTO.cfg.on_wait = 1;
    AUTO.cfg.on_travel = 1;
    AUTO.cfg.on_menu = 1;
    AUTO.cfg.every_x_mins = 15.0f;
    AUTO.cfg.pause_health_limit = 0.25f;
    AUTO.player_health = 1.0f;
}

void osk_save_autosave_configure(const OskAutosaveConfig *cfg) {
    auto_ensure_init();
    if (!cfg) return;
    AUTO.cfg = *cfg;
}

void osk_save_autosave_get_config(OskAutosaveConfig *out) {
    auto_ensure_init();
    if (out) *out = AUTO.cfg;
}

void osk_save_autosave_reset(void) {
    memset(&AUTO, 0, sizeof AUTO);
    auto_ensure_init();
}

void osk_save_autosave_drop(void) {
    AUTO.pending = OSK_AUTOSAVE_NONE; /* (the clock goes on: TESV.exe sets it when it starts and with every save, not on a load) */
}

static int auto_reason_allowed(OskAutosaveReason reason) {
    auto_ensure_init();
    if (!AUTO.cfg.enabled && reason != OSK_AUTOSAVE_REQUEST_SAVE) return 0;
    switch (reason) {
    case OSK_AUTOSAVE_CELL:
    case OSK_AUTOSAVE_TRAVEL: return AUTO.cfg.on_travel != 0;
    case OSK_AUTOSAVE_WAIT: return AUTO.cfg.on_wait != 0;
    case OSK_AUTOSAVE_REST: return AUTO.cfg.on_rest != 0;
    case OSK_AUTOSAVE_MENU_TIMER: return AUTO.cfg.on_menu != 0 && AUTO.cfg.every_x_mins > 0.0f;
    case OSK_AUTOSAVE_SCRIPT:
    case OSK_AUTOSAVE_REQUEST_SAVE: return 1;
    default: return 0;
    }
}

int osk_save_request_autosave(OskAutosaveReason reason) {
    if (!auto_reason_allowed(reason)) return 0;
    AUTO.pending = reason;
    return 1;
}

void osk_save_autosave_note_saved(void) {
    auto_ensure_init();
    AUTO.menu_elapsed_sec = 0.0f;
}

void osk_save_autosave_set_player(int in_combat, f32 health_frac) {
    auto_ensure_init();
    AUTO.player_in_combat = in_combat ? 1 : 0;
    AUTO.player_health = health_frac;
}

void osk_save_autosave_tick(f32 dt_sec, int in_character_menu) {
    auto_ensure_init();
    if (dt_sec > 0.0f) AUTO.menu_elapsed_sec += dt_sec;
    int entered_menu = in_character_menu && !AUTO.prev_in_menu;
    AUTO.prev_in_menu = in_character_menu ? 1 : 0;
    if (entered_menu && AUTO.cfg.enabled && AUTO.cfg.on_menu && AUTO.cfg.every_x_mins > 0.0f) {
        if (AUTO.menu_elapsed_sec >= AUTO.cfg.every_x_mins * 60.0f && !AUTO.player_in_combat &&
            AUTO.player_health > AUTO.cfg.pause_health_limit) {
            osk_save_request_autosave(OSK_AUTOSAVE_MENU_TIMER);
        }
    }
}

int osk_save_next_auto_slot(void) {
    auto_ensure_init();
    if (IO.ok) {
        int all_valid = 1;
        for (int i = 0; i < OSK_SAVE_AUTO_SLOTS; i++) {
            int s = OSK_SAVE_SLOT_AUTO_BASE + ((AUTO.cursor + i) % OSK_SAVE_AUTO_SLOTS);
            if (!IO.slots[s].valid) { all_valid = 0; return s; }
        }
        if (all_valid) {
            int oldest = OSK_SAVE_SLOT_AUTO_BASE;
            for (int i = 1; i < OSK_SAVE_AUTO_SLOTS; i++) {
                int s = OSK_SAVE_SLOT_AUTO_BASE + i;
                const OskSaveHeader *a = &IO.slots[s].hdr, *b = &IO.slots[oldest].hdr;
                if (a->save_index < b->save_index ||
                    (a->save_index == b->save_index && a->timestamp < b->timestamp))
                    oldest = s;
            }
            return oldest;
        }
    }
    return OSK_SAVE_SLOT_AUTO_BASE + (AUTO.cursor % OSK_SAVE_AUTO_SLOTS);
}

int osk_save_autosave_waiting(void) {
    auto_ensure_init();
    return AUTO.pending != OSK_AUTOSAVE_NONE;
}

int osk_save_take_autosave_request(int *out_slot, OskAutosaveReason *out_reason) {
    auto_ensure_init();
    if (AUTO.pending == OSK_AUTOSAVE_NONE) return 0;
    int slot = osk_save_next_auto_slot();
    OskAutosaveReason reason = AUTO.pending;
    AUTO.pending = OSK_AUTOSAVE_NONE;
    AUTO.cursor = ((slot - OSK_SAVE_SLOT_AUTO_BASE) + 1) % OSK_SAVE_AUTO_SLOTS;
    if (out_slot) *out_slot = slot;
    if (out_reason) *out_reason = reason;
    return 1;
}
