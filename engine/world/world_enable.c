/* XESP enable parents (contract v1.4) + external reference state for engine/world (W2).
 *
 * Rule (B6_FORMAT_NOTES.md): a child is enabled iff parent_enabled XOR OSK_ENABLE_PARENT_OPPOSITE. Parents are
 * resolved inside the child's cell (parent_ref_index) or by form id across the ready cells; a parent that is not
 * loaded falls back to the external state callback (quest system: osk_world_set_ref_state_fn), then to the parent
 * callback (T-GLITCH2, osk_world_set_ref_parent_fn: the parent's initial state), else to the child's own initial
 * OSK_REFF_DISABLED flag. A ref's own state: the callback's explicit answer wins (1 disabled, Q3: 0
 * enabled - scripts can enable initially-disabled refs), else its enable parent, else its OSK_REFF_DISABLED flag.
 * Chains are followed up to 8 levels.
 *
 * Per ready cell with candidate refs (refs with an enable parent; with a callback also persistent refs, initially disabled ones and
 * any other that somebody has a word about: a trap that was sprung, a fog that lifted, osk_world_refs_turned) a hidden
 * mask indexed by OskCellRef index is kept in a small heap. Masks are re-evaluated when the set of ready cells
 * changes, when osk_world_ref_state_changed() is called and, with a callback installed, every WE_REEVAL_FRAMES updates (quest scripts enable/disable refs).
 * With a generation counter and osk_world_set_ref_changes_fn (the game) only what was switched is judged again: those refs
 * themselves, and the children of parents whose state came out different. Judging all of them took the Vita 3 to 5 ms at Helgen
 * (1600 refs), each time a script switched anything anywhere, and nearly always nothing in the loaded cells changed. Refs that are
 * initially disabled but have an enable parent are kept renderable by world.c's parse_cell so they can appear.
 */
#include <string.h>

#include "asset/asset_shim.h"
#include "world/world_landscape.h"
#include "world/world_prop_int.h"

#define WE_HEAP_BYTES (384u << 10)
/* Fallback poll for script enable/disable when the quest side does not call osk_world_ref_state_changed() (that call,
 * and the generation gate, re-evaluate on the next update). 30 updates was up to a second of visible lag; the eval
 * itself is one pass over candidate refs of the ready cells. */
#define WE_REEVAL_FRAMES 8
#define WE_MAX_DEPTH 8
#define WE_FORMS 16      /* refs switched between two updates that are looked up one by one; more = all are judged */
#define WE_SWITCHED 64
#define WE_SWEEP 4       /* refs judged again per quiet update whatever happened (all within seconds) */

typedef struct EnableCell {
    const OskWorldCell *cell;
    u8 *mask;                       /* ref_count bytes, 1 = hidden; NULL when the cell has no candidates */
    u8 *cand;                       /* I1: ref_count bytes after mask, 1 = candidate, 2 = item (computed once per cell) */
    u32 *cand_idx;                  /* compact list of candidate ref indices (cand_count entries) */
    const OskCellEnableParent *ep;  /* enable parent table (bounds-checked) */
    u32 ep_count;
    u32 cand_count;
    u32 hidden;
    u8 dirty;                       /* 1 = cell itself must be evaluated on the next we_update */
    u8 has_ext_parent;              /* 1 = at least one enable parent lies outside this cell */
    u8 refs_sorted;                 /* 1 = cell->refs[].form_id is monotonically non-decreasing */
} EnableCell;

static struct {
    int init;
    u32 max_cells;
    EnableCell *cells;      /* indexed by cell id - 1 */
    u8 *heap_mem;
    OskShimHeap *heap;
    OskWorldRefStateFn fn;
    void *user;
    OskWorldRefStateFn parent_fn;   /* T-GLITCH2: unloaded enable parents */
    void *parent_user;
    OskWorldRefCandidateFn cand_fn; /* I1: extra candidates (pickable items) */
    void *cand_user;
    OskWorldRefGenFn gen_fn;        /* T-NEON2: external enable-state generation counter */
    void *gen_user;
    u32 last_gen;
    OskWorldRefChangesFn changes_fn;
    void *changes_user;
    u32 local_gen;
    int has_gen;
    int dirty;
    int full_dirty;
    int relocate;           /* parents_locate() anew */
    u32 sweep_cell, sweep_k;
    u32 judged;             /* refs judged so far (tests) */
    u32 switched_n;         /* > WE_SWITCHED: too many to list */
    OskWorldSwitched switched[WE_SWITCHED];
    u32 last_eval;
    u32 eval_count;
    u32 hidden_total;
} E;

static int s_we_gen_gate = 0; /* T-NEON2: default OFF (cpu_opt.txt / OSK_CPU_OPT) */

void osk_world_enable_set_gen_gate(int on) {
    s_we_gen_gate = on ? 1 : 0;
    if (E.init) E.dirty = E.full_dirty = 1;
}
int osk_world_enable_gen_gate(void) { return s_we_gen_gate; }
u32 osk_world_enable_eval_count(void) { return E.init ? E.eval_count : 0u; }

void osk_world_set_ref_gen_fn(OskWorldRefGenFn fn, void *user) {
    E.gen_fn = fn;
    E.gen_user = user;
    E.has_gen = 0;
    E.local_gen++;
    E.dirty = E.full_dirty = 1;
}

void osk_world_set_ref_changes_fn(OskWorldRefChangesFn fn, void *user) {
    E.changes_fn = fn;
    E.changes_user = user;
    E.dirty = E.full_dirty = 1;
}

static void cell_setup(EnableCell *ec);
static void parents_cell(u32 id, int ready);
static void parents_drop(void);

static void setup_all(void) { /* candidate sets depend on the installed callbacks: rebuild for loaded cells */
    if (!E.init) return;
    for (u32 ci = 0; ci < E.max_cells; ci++)
        if (E.cells[ci].cell) cell_setup(&E.cells[ci]);
}

void osk_world_set_ref_state_fn(OskWorldRefStateFn fn, void *user) {
    E.fn = fn;
    E.user = user;
    E.local_gen++;
    E.dirty = E.full_dirty = 1;
    setup_all();
}

void osk_world_set_ref_parent_fn(OskWorldRefStateFn fn, void *user) {
    E.parent_fn = fn;
    E.parent_user = user;
    E.local_gen++;
    E.dirty = E.full_dirty = 1;
}

/* I1: pickable items (taken refs disappear through the state callback) are candidates besides persistent refs. */
void osk_world_set_ref_candidate_fn(OskWorldRefCandidateFn fn, void *user) {
    E.cand_fn = fn;
    E.cand_user = user;
    E.local_gen++;
    E.dirty = E.full_dirty = 1;
    setup_all();
}

void osk_world_ref_state_changed(void) {
    E.local_gen++;
    E.dirty = E.full_dirty = 1;
}

OskResult we_init(u32 max_cells) {
    memset(&E, 0, sizeof E);
    E.max_cells = max_cells;
    E.cells = (EnableCell *)oskshim_alloc(sizeof(EnableCell) * (max_cells + 1));
    E.heap_mem = (u8 *)oskshim_alloc(WE_HEAP_BYTES);
    E.heap = E.heap_mem ? oskshim_heap_create(E.heap_mem, WE_HEAP_BYTES) : NULL;
    if (!E.cells || !E.heap) {
        oskshim_free(E.cells);
        oskshim_free(E.heap_mem);
        memset(&E, 0, sizeof E);
        return OSK_ERR_NOMEM;
    }
    E.init = 1;
    parents_drop();
    E.dirty = E.full_dirty = 1;
    return OSK_OK;
}

void we_shutdown(void) {
    if (!E.init) return;
    oskshim_free(E.cells);
    oskshim_free(E.heap_mem);
    memset(&E, 0, sizeof E);
}

/* 0 = not a candidate, 1 = candidate, 2 = candidate that is a pickable item (world.c: item fade range) */
static int candidate(const OskCellRef *r) {
    if ((r->flags & OSK_REFF_MARKER) && r->base_form_id != 0x21u) return 0; /* 21: CollisionMarker, the invisible walls */
    const int cand = E.fn && E.cand_fn ? E.cand_fn(E.cand_user, r) : 0;
    if (cand) return cand == OSK_WORLD_CAND_REF ? 1 : 2;
    if (r->flags & OSK_REFF_ENABLE_PARENT) return 1;
    return E.fn && (r->flags & (OSK_REFF_PERSISTENT | OSK_REFF_DISABLED));
}
int we_ref_candidate(const OskCellRef *r) { return E.init && candidate(r) != 0; }

/* Candidate flags + hidden mask of a ready cell (once per cell, or when the callbacks change). */
static void cell_setup(EnableCell *ec) {
    const OskWorldCell *c = ec->cell;
    if (ec->mask) oskshim_heap_free(E.heap, ec->mask);
    ec->mask = ec->cand = NULL;
    ec->cand_idx = NULL;
    ec->cand_count = 0;
    ec->hidden = 0;
    ec->dirty = 1;
    ec->has_ext_parent = 0;
    for (u32 k = 0; k < ec->ep_count; k++) {
        if (ec->ep[k].parent_ref_index >= c->ref_count && ec->ep[k].parent_form_id) {
            ec->has_ext_parent = 1;
            break;
        }
    }
    u8 sorted = 1;
    u32 prev_form = 0;
    u32 n = 0, rc = c->ref_count ? c->ref_count : 1;
    /* Stack scratch avoids a second candidate() pass for almost all cells (typical n < 256). */
    u32 stack_idx[512];
    u8 stack_cd[512];
    for (u32 i = 0; i < c->ref_count; i++) {
        const u32 fid = c->refs[i].form_id;
        if (fid < prev_form) sorted = 0;
        prev_form = fid;
        const int cd = candidate(&c->refs[i]);
        if (!cd) continue;
        if (n < 512u) {
            stack_idx[n] = i;
            stack_cd[n] = (u8)cd;
        }
        n++;
    }
    ec->refs_sorted = sorted;
    if (!n) return;
    const u32 off_idx = (2u * rc + 3u) & ~3u;
    u8 *tmp = (u8 *)oskshim_heap_alloc(E.heap, off_idx + n * (u32)sizeof(u32));
    if (!tmp) {
        OSK_LOGW("world: enable-state heap full (cell %08x)", (unsigned)c->form_id);
        return;
    }
    memset(tmp, 0, off_idx);
    u8 *cand = tmp + rc;
    u32 *cidx = (u32 *)(void *)(tmp + off_idx);
    if (n <= 512u) {
        for (u32 k = 0; k < n; k++) {
            cand[stack_idx[k]] = stack_cd[k];
            cidx[k] = stack_idx[k];
        }
    } else {
        u32 w = 0;
        for (u32 i = 0; i < c->ref_count && w < n; i++) {
            const int cd = candidate(&c->refs[i]);
            if (!cd) continue;
            cand[i] = (u8)cd;
            cidx[w++] = i;
        }
        n = w;
    }
    ec->mask = tmp;
    ec->cand = cand;
    ec->cand_idx = cidx;
    ec->cand_count = n;
}

void we_cell_event(u32 id, const OskWorldCell *c, int ready, u32 payload_size) {
    if (!E.init || !id || id > E.max_cells) return;
    EnableCell *ec = &E.cells[id - 1];
    if (!ready) {
        if (ec->mask) oskshim_heap_free(E.heap, ec->mask);
        parents_cell(id, 0);
        memset(ec, 0, sizeof *ec);
        E.dirty = 1;
        return;
    }
    /* A cell can be reported ready again (reload / re-stream) while its previous mask is still allocated: free it
     * before the entry is cleared, or every reload leaks 2*ref_count bytes of the small enable heap until it fills. */
    if (ec->mask) oskshim_heap_free(E.heap, ec->mask);
    if (ec->cell) parents_cell(id, 0);
    memset(ec, 0, sizeof *ec);
    ec->cell = c;
    const OskCellHeader *h = c->hdr;
    if (h->enable_parent_count && !(h->enable_parent_offset & 3u) && h->enable_parent_offset >= sizeof *h &&
        (u64)h->enable_parent_offset + (u64)h->enable_parent_count * sizeof(OskCellEnableParent) <= payload_size) {
        ec->ep = (const OskCellEnableParent *)((const u8 *)h + h->enable_parent_offset);
        ec->ep_count = h->enable_parent_count;
    }
    cell_setup(ec);
    parents_cell(id, 1);
    E.dirty = 1;
}

static u32 bsearch_ref(const OskCellRef *r, u32 n, u32 form);
static int new_word(const EnableCell *ec, const u32 *forms, u32 n) {
    const OskCellRef *r = ec->cell->refs;
    for (u32 k = 0; k < n; k++) {
        u32 i = 0;
        if (ec->refs_sorted) i = bsearch_ref(r, ec->cell->ref_count, forms[k]);
        else while (i < ec->cell->ref_count && r[i].form_id != forms[k]) i++;
        if (i < ec->cell->ref_count && !(ec->cand && ec->cand[i]) && candidate(&r[i])) return 1;
    }
    return 0;
}
/* ... and only what is different from before is switched: the cell itself is not new. */
static void cell_setup_more(EnableCell *ec) {
    u8 *old = ec->mask;
    const u8 fresh = ec->dirty == 1;
    ec->mask = NULL;
    cell_setup(ec);
    if (!ec->mask && old) { /* (no room for both) */
        oskshim_heap_free(E.heap, old);
        cell_setup(ec);
        return;
    }
    for (u32 i = 0; old && i < ec->cell->ref_count; i++) ec->hidden += ec->mask[i] = old[i];
    if (old) oskshim_heap_free(E.heap, old);
    if (!fresh) ec->dirty = 2;
}
void osk_world_refs_turned(const u32 *forms, u32 n) {
    for (u32 ci = 0; E.init && ci < E.max_cells; ci++) {
        EnableCell *ec = &E.cells[ci];
        if (!ec->cell || (forms && !new_word(ec, forms, n))) continue;
        cell_setup_more(ec);
        w_cell_lights_mark(ci + 1u);
        E.dirty = 1;
    }
}

static const OskCellEnableParent *find_ep(const EnableCell *ec, u32 ref_index) {
    u32 lo = 0, hi = ec->ep_count; /* sorted by ref_index */
    while (lo < hi) {
        u32 mid = (lo + hi) >> 1;
        if (ec->ep[mid].ref_index < ref_index) lo = mid + 1;
        else hi = mid;
    }
    return lo < ec->ep_count && ec->ep[lo].ref_index == ref_index ? &ec->ep[lo] : NULL;
}

/* Parents outside their child's cell, located once per evaluation. Uses binary search on sorted cell refs
 * (O(EP.n * log(ref_count))) instead of scanning all ~40,000 loaded refs on every cell load/unload. */
#define WE_PARENTS 1024u /* power of two; kept at most 3/4 full, the rest are looked up one by one */
static struct {
    u32 n, n0; /* n0: as many as the loaded cells needed when it was made */
    u16 slots[WE_PARENTS]; /* active indices into e[] */
    struct { u32 form; u32 ci, ri; } e[WE_PARENTS]; /* form 0 = free; ci 0xFFFFFFFF = not in a ready cell */
} EP;
static u32 parent_slot(u32 form) {
    u32 h = (form * 0x9E3779B1u) >> 22;
    while (EP.e[h].form && EP.e[h].form != form) h = (h + 1u) & (WE_PARENTS - 1u);
    return h;
}
static u32 bsearch_ref(const OskCellRef *r, u32 n, u32 form) {
    u32 lo = 0, hi = n;
    while (lo < hi) {
        const u32 mid = (lo + hi) >> 1;
        if (r[mid].form_id < form) lo = mid + 1u;
        else hi = mid;
    }
    return lo < n && r[lo].form_id == form ? lo : 0xFFFFFFFFu;
}
static u32 find_in(const EnableCell *ec, u32 form) {
    const OskCellRef *r = ec->cell->refs;
    const u32 n = ec->cell->ref_count;
    if (ec->refs_sorted) return bsearch_ref(r, n, form);
    for (u32 i = 0; i < n; i++)
        if (r[i].form_id == form) return i;
    return 0xFFFFFFFFu;
}
/* A cell came or went: only it is looked through, and only its own new parents in all of them. */
static void parents_cell(u32 id, int ready) {
    const EnableCell *c = &E.cells[id - 1u];
    for (u32 k = 0; k < EP.n; k++) {
        const u32 h = EP.slots[k];
        if (!ready && EP.e[h].ci == id - 1u) EP.e[h].ci = 0xFFFFFFFFu;
        if (!ready || EP.e[h].ci != 0xFFFFFFFFu) continue;
        const u32 ri = find_in(c, EP.e[h].form);
        if (ri != 0xFFFFFFFFu) EP.e[h].ci = id - 1u, EP.e[h].ri = ri;
    }
    for (u32 k = 0; ready && c->has_ext_parent && k < c->ep_count; k++) {
        const u32 f = c->ep[k].parent_form_id;
        if (c->ep[k].parent_ref_index < c->cell->ref_count || !f) continue;
        const u32 h = parent_slot(f);
        if (EP.e[h].form) continue;
        if (EP.n >= WE_PARENTS * 3u / 4u) { E.relocate = 1; return; }
        EP.e[h].form = f, EP.e[h].ci = 0xFFFFFFFFu;
        EP.slots[EP.n++] = (u16)h;
        for (u32 ci = 0; ci < E.max_cells && EP.e[h].ci == 0xFFFFFFFFu; ci++) {
            const u32 ri = E.cells[ci].cell ? find_in(&E.cells[ci], f) : 0xFFFFFFFFu;
            if (ri != 0xFFFFFFFFu) EP.e[h].ci = ci, EP.e[h].ri = ri;
        }
    }
}
static void parents_drop(void) {
    for (u32 k = 0; k < EP.n; k++) EP.e[EP.slots[k]].form = 0;
    EP.n = 0;
}
static void parents_find_all(void);
static void parents_locate(void) {
    parents_drop();
    parents_find_all();
    EP.n0 = EP.n;
}
static void parents_find_all(void) {
    for (u32 ci = 0; ci < E.max_cells; ci++) {
        const EnableCell *ec = &E.cells[ci];
        if (!ec->cell || !ec->mask || !ec->has_ext_parent) continue;
        for (u32 k = 0; k < ec->ep_count; k++) {
            const u32 f = ec->ep[k].parent_form_id;
            if (ec->ep[k].parent_ref_index < ec->cell->ref_count || !f || EP.n >= WE_PARENTS * 3u / 4u) continue;
            const u32 h = parent_slot(f);
            if (EP.e[h].form) continue;
            EP.e[h].form = f;
            EP.e[h].ci = 0xFFFFFFFFu;
            EP.slots[EP.n++] = (u16)h;
        }
    }
    if (!EP.n) return;
    u32 unresolved = EP.n;
    for (u32 ci = 0; ci < E.max_cells && unresolved; ci++) {
        const EnableCell *ec = &E.cells[ci];
        if (!ec->cell || !ec->cell->ref_count) continue;
        const OskCellRef *r = ec->cell->refs;
        const u32 n = ec->cell->ref_count;
        if (ec->refs_sorted && unresolved * 16u < n) {
            for (u32 k = 0; k < EP.n && unresolved; k++) {
                const u32 h = EP.slots[k];
                if (EP.e[h].ci != 0xFFFFFFFFu) continue;
                const u32 ri = bsearch_ref(r, n, EP.e[h].form);
                if (ri != 0xFFFFFFFFu) {
                    EP.e[h].ci = ci;
                    EP.e[h].ri = ri;
                    unresolved--;
                }
            }
        } else {
            for (u32 i = 0; i < n; i++) {
                if (!r[i].form_id) continue;
                const u32 h = parent_slot(r[i].form_id);
                if (!EP.e[h].form || EP.e[h].ci != 0xFFFFFFFFu) continue;
                EP.e[h].ci = ci;
                EP.e[h].ri = i;
                if (--unresolved == 0) break;
            }
        }
    }
}

/* Locates a ref by form id among the ready cells. */
static int find_ref(u32 form, u32 *cell_idx, u32 *ref_idx) {
    const u32 h = form ? parent_slot(form) : 0;
    if (form && EP.e[h].form) {
        if (EP.e[h].ci == 0xFFFFFFFFu) return 0;
        *cell_idx = EP.e[h].ci;
        *ref_idx = EP.e[h].ri;
        return 1;
    }
    for (u32 ci = 0; ci < E.max_cells; ci++) {
        const EnableCell *ec = &E.cells[ci];
        if (!ec->cell) continue;
        const OskCellRef *r = ec->cell->refs;
        for (u32 i = 0, n = ec->cell->ref_count; i < n; i++)
            if (r[i].form_id == form) {
                *cell_idx = ci;
                *ref_idx = i;
                return 1;
            }
    }
    return 0;
}

/* -1 unknown / default, 0 enabled, 1 disabled */
static int ext_state(u32 form) {
    if (!E.fn || !form) return -1;
    int v = E.fn(E.user, form);
    return v == 0 || v == 1 ? v : -1;
}

int we_has_state_fn(void) { return E.fn != NULL; }

int we_ref_state_known(void) { return E.fn != NULL || E.parent_fn != NULL; }

int we_enable_gen(u32 *out) {
    if (!E.gen_fn) return 0;
    if (out) *out = E.gen_fn(E.gen_user) ^ (E.local_gen * 2654435761u);
    return 1;
}

int osk_world_ref_form_state(void *user, u32 form_id) {
    (void)user;
    return we_ref_state(form_id);
}

int we_ref_state(u32 form) {
    int v = ext_state(form); /* explicit script state first (Enable() of an initially disabled ref) */
    if (v >= 0 || !E.parent_fn || !form) return v;
    v = E.parent_fn(E.parent_user, form); /* else its resolved initial state (quest REFL table) */
    return v == 0 || v == 1 ? v : -1;
}

static int ref_hidden(u32 ci, u32 ri, int depth);
/* 0 enabled, 1 disabled, 2 unknown (the child keeps its initial state) */
static int parent_state(u32 ci, const OskCellEnableParent *ep, int depth) {
    u32 pci = ci, pri = ep->parent_ref_index;
    int v;
    if (pri < E.cells[ci].cell->ref_count || find_ref(ep->parent_form_id, &pci, &pri)) return ref_hidden(pci, pri, depth);
    if ((v = ext_state(ep->parent_form_id)) >= 0) return v; /* unloaded parent with an explicit script state: enabled (0) wins over its ESM flag */
    v = E.parent_fn ? E.parent_fn(E.parent_user, ep->parent_form_id) : -1;
    return v < 0 ? 2 : v != 0;
}

static int ref_hidden(u32 ci, u32 ri, int depth) {
    const EnableCell *ec = &E.cells[ci];
    const OskCellRef *r = &ec->cell->refs[ri];
    int ext = ext_state(r->form_id);
    if (ext >= 0) return ext; /* Q3: explicit script state (enabled overrides the initial flag and parents) */
    if ((r->flags & OSK_REFF_ENABLE_PARENT) && depth < WE_MAX_DEPTH) {
        const OskCellEnableParent *ep = find_ep(ec, ri);
        const int parent = ep ? parent_state(ci, ep, depth + 1) : 2;
        if (parent != 2) return parent ^ ((ep->flags & OSK_ENABLE_PARENT_OPPOSITE) != 0);
    }
    return (r->flags & OSK_REFF_DISABLED) != 0;
}

/* What each parent's state was when its children were judged last. */
static struct {
    u32 n, pass;
    struct { u32 form, pass; u8 state, changed; } e[WE_PARENTS];
} PT;
static void parents_forget(void) { memset(&PT, 0, sizeof PT); }
static u32 parent_form(u32 ci, const OskCellEnableParent *ep) {
    const OskWorldCell *c = E.cells[ci].cell;
    return ep->parent_ref_index < c->ref_count ? c->refs[ep->parent_ref_index].form_id : ep->parent_form_id;
}
static u32 pt_slot(u32 form) {
    u32 h = (form * 0x9E3779B1u) >> 22;
    while (PT.e[h].form && PT.e[h].form != form) h = (h + 1u) & (WE_PARENTS - 1u);
    return h;
}
static int parent_changed(u32 ci, const OskCellEnableParent *ep) { /* judged once per update */
    const u32 f = parent_form(ci, ep), h = f ? pt_slot(f) : 0;
    if (!f) return 1;
    if (!PT.e[h].form) {
        if (PT.n >= WE_PARENTS * 3u / 4u) return 1;
        PT.n++;
        PT.e[h].form = f, PT.e[h].state = 3;
    } else if (PT.e[h].pass == PT.pass) {
        return PT.e[h].changed;
    }
    const u8 st = (u8)parent_state(ci, ep, 1);
    PT.e[h].changed = st != PT.e[h].state;
    PT.e[h].state = st, PT.e[h].pass = PT.pass;
    return PT.e[h].changed;
}

static void judge(u32 ci, u32 i, int fresh) {
    EnableCell *ec = &E.cells[ci];
    const u8 was = ec->mask[i], h = (u8)ref_hidden(ci, i, 0);
    E.judged++;
    if (h == was) return;
    ec->mask[i] = h;
    ec->hidden = ec->hidden + h - was;
    if (fresh) return;
    if (E.switched_n < WE_SWITCHED) E.switched[E.switched_n].cell = ci + 1u, E.switched[E.switched_n].ref = i;
    if (E.switched_n <= WE_SWITCHED) E.switched_n++;
}
static void judge_form(u32 form) {
    const u32 h = pt_slot(form);
    if (PT.e[h].form) PT.e[h].state = 3; /* its children too, whatever it is now */
    for (u32 ci = 0; ci < E.max_cells; ci++) {
        const EnableCell *ec = &E.cells[ci];
        if (!ec->cell || !ec->mask || ec->dirty) continue;
        const OskCellRef *r = ec->cell->refs;
        const u32 n = ec->cell->ref_count;
        if (ec->refs_sorted) {
            const u32 i = bsearch_ref(r, n, form);
            if (i != 0xFFFFFFFFu && ec->cand[i]) judge(ci, i, 0);
        } else {
            for (u32 i = 0; i < n; i++)
                if (r[i].form_id == form && ec->cand[i]) judge(ci, i, 0);
        }
    }
}
/* Nothing was reported: a few are judged all the same, in turn, for a change nobody told of. */
static void sweep(void) {
    u32 left = WE_SWEEP;
    for (u32 k = 0; k < E.max_cells && left; k++) {
        if (E.sweep_cell >= E.max_cells) E.sweep_cell = 0;
        const EnableCell *ec = &E.cells[E.sweep_cell];
        const u32 n = ec->cell && ec->mask ? ec->cand_count : 0;
        for (; E.sweep_k < n && left; left--) judge(E.sweep_cell, ec->cand_idx[E.sweep_k++], 0);
        if (E.sweep_k < n) break;
        E.sweep_cell++, E.sweep_k = 0;
    }
    if (left < WE_SWEEP) {
        E.hidden_total = 0;
        for (u32 ci = 0; ci < E.max_cells; ci++) E.hidden_total += E.cells[ci].cell ? E.cells[ci].hidden : 0u;
    }
}

void we_update(u32 frame) {
    if (!E.init) return;
    int full = E.full_dirty;
    u32 forms[WE_FORMS], nforms = 0;
    if (s_we_gen_gate && E.gen_fn) {
        u32 g = E.gen_fn(E.gen_user);
        if (!E.dirty && E.has_gen && g == E.last_gen) {
            sweep();
            return;
        }
        if (!E.has_gen || g != E.last_gen) {
            nforms = E.changes_fn ? E.changes_fn(E.changes_user, forms, WE_FORMS) : WE_FORMS + 1u;
            if (!E.has_gen || nforms > WE_FORMS) full = 1;
        }
        E.last_gen = g;
        E.has_gen = 1;
    } else if (!E.dirty && !(E.fn && frame - E.last_eval >= WE_REEVAL_FRAMES)) {
        return;
    } else if (E.fn && frame - E.last_eval >= WE_REEVAL_FRAMES) {
        full = 1;
    }
    if (E.relocate || full || EP.n > 2u * EP.n0 + 64u) parents_locate(); /* (or most are those of cells long gone) */
    E.dirty = 0;
    E.full_dirty = 0;
    E.relocate = 0;
    E.last_eval = frame;
    E.eval_count++;
    E.hidden_total = 0;
    if (full || PT.n >= WE_PARENTS * 3u / 4u) parents_forget();
    PT.pass++;
    for (u32 k = 0; k < nforms && !full; k++)
        if (forms[k]) judge_form(forms[k]);
    for (u32 ci = 0; ci < E.max_cells; ci++) {
        EnableCell *ec = &E.cells[ci];
        if (!ec->cell || !ec->mask) continue;
        const int all = full || ec->dirty;
        for (u32 k = 0; k < ec->cand_count && all; k++) judge(ci, ec->cand_idx[k], ec->dirty == 1);
        for (u32 k = 0; k < ec->ep_count; k++) {
            const u32 i = ec->ep[k].ref_index;
            if (parent_changed(ci, &ec->ep[k]) && !all && i < ec->cell->ref_count && ec->cand[i]) judge(ci, i, 0);
        }
        ec->dirty = 0;
        E.hidden_total += ec->hidden;
    }
}

void osk_world_enable_catch_up(void) {
    if (!E.init || !E.gen_fn || (E.has_gen && E.gen_fn(E.gen_user) == E.last_gen && !E.dirty)) return;
    E.dirty = 1;
    if (!s_we_gen_gate) E.full_dirty = 1;
    we_update(E.last_eval);
    E.last_gen = E.gen_fn(E.gen_user), E.has_gen = 1;
}

u32 osk_world_enable_switched(OskWorldSwitched *out, u32 max) {
    const u32 n = E.switched_n;
    E.switched_n = 0;
    if (n > WE_SWITCHED || n > max) return 0xFFFFFFFFu;
    memcpy(out, E.switched, n * sizeof *out);
    return n;
}
u32 osk_world_enable_judged(void) { return E.judged; }

const u8 *we_mask(u32 id) {
    if (!E.init || !id || id > E.max_cells) return NULL;
    const EnableCell *ec = &E.cells[id - 1];
    return ec->hidden ? ec->mask : NULL;
}

int we_ref_off(u32 id, u32 ri) {
    if (!E.init || !id || id > E.max_cells) return 0;
    const EnableCell *ec = &E.cells[id - 1];
    if (!ec->cell || ri >= ec->cell->ref_count) return 0;
    if (ec->cand && ec->cand[ri]) return ec->mask[ri];
    return (ec->cell->refs[ri].flags & OSK_REFF_DISABLED) != 0;
}

u32 we_hidden_count(void) { return E.hidden_total; }

const u8 *we_cand(u32 id) {
    if (!E.init || !id || id > E.max_cells) return NULL;
    return E.cells[id - 1].cand;
}

int osk_world_ref_enabled(u32 cell_id, u32 ref_index) {
    const OskWorldCell *c = osk_world_cell(cell_id);
    if (!c || ref_index >= c->ref_count) return 0;
    if (E.init && c->refs[ref_index].flags & OSK_REFF_MARKER && (!E.cells[cell_id - 1].cand || !E.cells[cell_id - 1].cand[ref_index]))
        return !ref_hidden(cell_id - 1, ref_index, 0); /* never drawn, so not in the mask: an automatic door a quest has yet to open (TG09) */
    return !we_ref_off(cell_id, ref_index);
}
