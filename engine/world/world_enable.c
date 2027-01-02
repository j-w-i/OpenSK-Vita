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
 * changes, when osk_world_ref_state_changed() is called and, with a callback installed, every WE_REEVAL_FRAMES updates (quest scripts enable/disable refs). Refs that are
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
    u32 local_gen;
    int has_gen;
    int dirty;
    int full_dirty;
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

static void cell_setup(EnableCell *ec);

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
        memset(ec, 0, sizeof *ec);
        E.dirty = 1;
        return;
    }
    /* A cell can be reported ready again (reload / re-stream) while its previous mask is still allocated: free it
     * before the entry is cleared, or every reload leaks 2*ref_count bytes of the small enable heap until it fills. */
    if (ec->mask) oskshim_heap_free(E.heap, ec->mask);
    memset(ec, 0, sizeof *ec);
    ec->cell = c;
    const OskCellHeader *h = c->hdr;
    if (h->enable_parent_count && !(h->enable_parent_offset & 3u) && h->enable_parent_offset >= sizeof *h &&
        (u64)h->enable_parent_offset + (u64)h->enable_parent_count * sizeof(OskCellEnableParent) <= payload_size) {
        ec->ep = (const OskCellEnableParent *)((const u8 *)h + h->enable_parent_offset);
        ec->ep_count = h->enable_parent_count;
    }
    cell_setup(ec);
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
void osk_world_refs_turned(const u32 *forms, u32 n) {
    for (u32 ci = 0; E.init && ci < E.max_cells; ci++) {
        EnableCell *ec = &E.cells[ci];
        if (!ec->cell || (forms && !new_word(ec, forms, n))) continue;
        cell_setup(ec);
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
    u32 n;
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
static void parents_locate(void) {
    if (EP.n) {
        for (u32 k = 0; k < EP.n; k++) EP.e[EP.slots[k]].form = 0;
        EP.n = 0;
    }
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

static int ref_hidden(u32 ci, u32 ri, int depth) {
    const EnableCell *ec = &E.cells[ci];
    const OskCellRef *r = &ec->cell->refs[ri];
    int ext = ext_state(r->form_id);
    if (ext >= 0) return ext; /* Q3: explicit script state (enabled overrides the initial flag and parents) */
    if ((r->flags & OSK_REFF_ENABLE_PARENT) && depth < WE_MAX_DEPTH) {
        const OskCellEnableParent *ep = find_ep(ec, ri);
        if (ep) {
            int opposite = (ep->flags & OSK_ENABLE_PARENT_OPPOSITE) != 0, parent, pext;
            u32 pci = ci, pri = ep->parent_ref_index;
            if (pri < ec->cell->ref_count || find_ref(ep->parent_form_id, &pci, &pri))
                parent = ref_hidden(pci, pri, depth + 1);
            else if ((pext = ext_state(ep->parent_form_id)) >= 0)
                parent = pext; /* unloaded parent with an explicit script state: enabled (0) wins over its ESM flag */
            else if ((parent = E.parent_fn ? E.parent_fn(E.parent_user, ep->parent_form_id) : -1) < 0)
                return (r->flags & OSK_REFF_DISABLED) != 0; /* parent unknown: initial state */
            return parent ^ opposite;
        }
    }
    return (r->flags & OSK_REFF_DISABLED) != 0;
}

void we_update(u32 frame) {
    if (!E.init) return;
    int full = E.full_dirty;
    if (s_we_gen_gate && E.gen_fn) {
        u32 g = E.gen_fn(E.gen_user);
        if (!E.dirty && E.has_gen && g == E.last_gen) return;
        if (!E.has_gen || g != E.last_gen) full = 1;
        E.last_gen = g;
        E.has_gen = 1;
    } else if (!E.dirty && !(E.fn && frame - E.last_eval >= WE_REEVAL_FRAMES)) {
        return;
    } else if (E.fn && frame - E.last_eval >= WE_REEVAL_FRAMES) {
        full = 1;
    }
    E.dirty = 0;
    E.full_dirty = 0;
    E.last_eval = frame;
    E.eval_count++;
    E.hidden_total = 0;
    parents_locate();
    for (u32 ci = 0; ci < E.max_cells; ci++) {
        EnableCell *ec = &E.cells[ci];
        if (!ec->cell || !ec->mask) continue;
        if (full || ec->dirty) {
            ec->hidden = 0;
            const u32 *cidx = ec->cand_idx;
            const u32 nc = ec->cand_count;
            for (u32 k = 0; k < nc; k++) {
                const u32 i = cidx[k];
                u8 h = (u8)ref_hidden(ci, i, 0);
                ec->mask[i] = h;
                ec->hidden += h;
            }
            ec->dirty = 0;
        } else if (ec->has_ext_parent) {
            /* Cell load/unload without an external-state gen change can only affect refs that have an enable parent. */
            const OskCellEnableParent *ep = ec->ep;
            for (u32 k = 0; k < ec->ep_count; k++) {
                const u32 i = ep[k].ref_index;
                if (i >= ec->cell->ref_count || !ec->cand[i]) continue;
                const u8 old_h = ec->mask[i];
                const u8 new_h = (u8)ref_hidden(ci, i, 0);
                if (new_h != old_h) {
                    ec->mask[i] = new_h;
                    ec->hidden = ec->hidden + new_h - old_h;
                }
            }
        }
        E.hidden_total += ec->hidden;
    }
}

void osk_world_enable_catch_up(void) {
    if (!E.init || !E.gen_fn || (E.has_gen && E.gen_fn(E.gen_user) == E.last_gen && !E.dirty)) return;
    E.dirty = E.full_dirty = 1;
    we_update(E.last_eval);
    E.last_gen = E.gen_fn(E.gen_user), E.has_gen = 1;
}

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
