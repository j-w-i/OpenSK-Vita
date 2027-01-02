/* Q3: world enable masks with the three-state external ref state (quest system: default / enabled by script /
 * disabled by script) on a synthetic cell. Exercises engine/world/world_enable.c directly (no streaming, no GPU). */
#include <math.h>
#include <string.h>

#include "core_check.h"
#include "world/world_landscape.h"

enum { R_PERS_OFF = 0x101, R_PERS_ON = 0x102, R_CHILD = 0x103, R_PLAIN = 0x104, R_PLAIN_OFF = 0x105 };

static struct { u32 form; int state; } g_state[8];
static int state_fn(void *user, u32 form) {
    (void)user;
    for (int i = 0; i < 8; i++)
        if (g_state[i].form == form) return g_state[i].state;
    return -1;
}
static int parent_fn(void *user, u32 form) { /* T-GLITCH2: initial state of parents outside the ready cells */
    (void)user;
    return form == 0x201 ? 0 : form == 0x202 ? 1 : -1;
}
static int cand_fn(void *user, const OskCellRef *r) { /* R_PLAIN a loose item, R_PLAIN_OFF a coin purse */
    (void)user;
    return r->form_id == R_PLAIN ? OSK_WORLD_CAND_ITEM : r->form_id == R_PLAIN_OFF ? OSK_WORLD_CAND_REF : 0;
}
static u32 g_word;
static int word_fn(void *user, const OskCellRef *r) { (void)user; return g_word && r->form_id == g_word ? OSK_WORLD_CAND_REF : 0; } /* what scripts had a word about */
static u32 g_test_gen = 1;
static u32 gen_fn(void *user) { (void)user; return g_test_gen; }
static void set_state(u32 form, int s) {
    for (int i = 0; i < 8; i++)
        if (g_state[i].form == form || !g_state[i].form) { g_state[i].form = form; g_state[i].state = s; return; }
}

static int hidden(u32 cell_id, u32 ri) {
    const u8 *m = we_mask(cell_id);
    return m ? m[ri] : 0;
}

/* Only what was switched is judged again: cells full of children of each other's and of unloaded parents come, go and are
 * switched at random, and after every update each mask is what judging everything would give, and the list of what
 * appeared or went is exact. */
enum { FC = 6, FR = 60, FN = FC * FR, FFAR = 20 }; /* forms 0x1000 + k, the last FFAR of no cell */
static union { OskCellHeader h; u8 b[4096]; } f_buf[FC];
static OskCellRef f_refs[FC][FR];
static OskWorldCell f_cell[FC];
static u32 f_of[FN + FFAR]; /* form index -> cell * FR + ref */
static int f_state[FN + FFAR], f_in[FC];
static u32 f_log[64], f_nlog, f_seed = 12345;
static u32 f_rnd(u32 n) { f_seed = f_seed * 1664525u + 1013904223u; return (f_seed >> 8) % n; }
static int f_state_fn(void *u, u32 form) { (void)u; return form >= 0x1000u && form < 0x1000u + FN + FFAR ? f_state[form - 0x1000u] : -1; }
static int f_parent_fn(void *u, u32 form) { (void)u; return form % 3u == 0 ? -1 : (int)(form % 3u) - 1; }
static u8 f_word[FN + FFAR]; /* a script had a word about it: asked about from then on, whatever it is */
static int f_cand_fn(void *u, const OskCellRef *r) { (void)u; return f_word[r->form_id - 0x1000u] ? OSK_WORLD_CAND_REF : 0; }
static int f_asked(const OskCellRef *r) { return (r->flags & (OSK_REFF_ENABLE_PARENT | OSK_REFF_PERSISTENT | OSK_REFF_DISABLED)) || f_word[r->form_id - 0x1000u]; }
static u32 f_changes(void *u, u32 *out, u32 max) {
    (void)u;
    const u32 n = f_nlog;
    for (u32 i = 0; i < n && i < max; i++) out[i] = f_log[i];
    f_nlog = 0;
    return n;
}
static int f_want(u32 k, int depth) { /* the rule, by hand */
    if (f_state[k] >= 0) return f_state[k];
    const u32 c = f_of[k] / FR, i = f_of[k] % FR;
    const OskCellRef *r = &f_refs[c][i];
    if ((r->flags & OSK_REFF_ENABLE_PARENT) && depth < 8) {
        const OskCellEnableParent *ep = (const OskCellEnableParent *)(f_buf[c].b + 512);
        while (ep->ref_index != i) ep++;
        const u32 p = ep->parent_form_id - 0x1000u;
        int v;
        if (p < FN && f_in[f_of[p] / FR]) v = f_want(p, depth + 1);
        else if ((v = f_state[p]) < 0) v = f_parent_fn(NULL, ep->parent_form_id);
        if (v >= 0) return v ^ ((ep->flags & OSK_ENABLE_PARENT_OPPOSITE) != 0);
    }
    return (r->flags & OSK_REFF_DISABLED) != 0;
}
static void test_only_what_was_switched(void) {
    for (u32 k = 0; k < FN + FFAR; k++) f_state[k] = -1;
    for (u32 c = 0; c < FC; c++) {
        OskCellEnableParent *ep = (OskCellEnableParent *)(f_buf[c].b + 512);
        u32 n = 0;
        for (u32 i = 0; i < FR; i++) {
            const u32 k = c & 1u ? c + (FR - 1u - i) * FC : c + i * FC; /* (not sorted in every other cell) */
            OskCellRef *r = &f_refs[c][i];
            f_of[k] = c * FR + i;
            r->form_id = 0x1000u + k;
            r->flags = (u16)((f_rnd(3) ? 0 : OSK_REFF_DISABLED) | (f_rnd(3) ? 0 : OSK_REFF_PERSISTENT));
            if (k < FC || !f_rnd(2)) continue;
            const u32 p = f_rnd(5) ? f_rnd(f_rnd(3) ? 12u : k) % k : FN + f_rnd(FFAR); /* (many children of a few) */
            r->flags |= OSK_REFF_ENABLE_PARENT;
            ep[n].ref_index = i, ep[n].parent_form_id = 0x1000u + p;
            ep[n].flags = f_rnd(2) ? OSK_ENABLE_PARENT_OPPOSITE : 0;
            ep[n].parent_ref_index = p < FN && p % FC == c ? (c & 1u ? FR - 1u - p / FC : p / FC) : 0xFFFFFFFFu;
            n++;
        }
        f_buf[c].h.enable_parent_count = n, f_buf[c].h.enable_parent_offset = 512;
        f_cell[c].id = c + 1u, f_cell[c].hdr = &f_buf[c].h, f_cell[c].refs = f_refs[c], f_cell[c].ref_count = FR;
    }
    osk_world_set_ref_state_fn(f_state_fn, NULL);
    osk_world_set_ref_parent_fn(f_parent_fn, NULL);
    osk_world_set_ref_candidate_fn(f_cand_fn, NULL);
    osk_world_set_ref_gen_fn(gen_fn, NULL);
    osk_world_set_ref_changes_fn(f_changes, NULL);
    osk_world_enable_set_gen_gate(1);
    static u8 was[FC][FR];
    OskWorldSwitched sw[64];
    (void)osk_world_enable_switched(sw, 64); /* (the tests before this one) */
    u32 frame = 100000, wrong = 0, list_wrong = 0, seen = 0, judged = 0, cands = 0;
    for (int round = 0; round < 6000; round++) {
        u8 came[FC] = {0};
        if (!f_rnd(4)) {
            const u32 c = f_rnd(FC);
            f_in[c] = !f_in[c], came[c] = 1;
            we_cell_event(c + 1u, &f_cell[c], f_in[c], sizeof f_buf[c]);
        }
        const u32 many = f_rnd(20) ? f_rnd(3) : 20u; /* (now and then more than are looked up one by one) */
        for (u32 i = 0; i < many; i++) {
            const u32 k = f_rnd(2) ? f_rnd(12) : f_rnd(FN + FFAR);
            f_state[k] = (int)f_rnd(3) - 1;
            f_log[f_nlog++] = 0x1000u + k;
            f_word[k] = 1;
        }
        if (many) osk_world_refs_turned(f_log, f_nlog);
        if (many) g_test_gen++;
        const u32 j0 = osk_world_enable_judged(), e0 = osk_world_enable_eval_count();
        if (f_rnd(2)) we_update(++frame);
        else osk_world_enable_catch_up();
        if (many && many < 20u && !memchr(came, 1, sizeof came) && osk_world_enable_eval_count() != e0) {
            judged += osk_world_enable_judged() - j0;
            for (u32 c = 0; c < FC; c++)
                for (u32 i = 0; f_in[c] && i < FR; i++) cands += (u32)f_asked(&f_refs[c][i]);
        }
        const u32 nsw = osk_world_enable_switched(sw, 64);
        u32 diff = 0;
        for (u32 c = 0; c < FC; c++)
            for (u32 i = 0; i < FR; i++) {
                const u32 k = f_refs[c][i].form_id - 0x1000u;
                const int cand = f_in[c] && f_asked(&f_refs[c][i]);
                const int h = cand ? f_want(k, 0) : 0;
                wrong += hidden(c + 1u, i) != h;
                if (!came[c] && h != was[c][i]) {
                    diff++;
                    int listed = nsw == 0xFFFFFFFFu;
                    for (u32 s = 0; s < nsw && !listed; s++) listed = sw[s].cell == c + 1u && sw[s].ref == i;
                    list_wrong += !listed;
                }
                was[c][i] = (u8)h;
            }
        if (nsw != 0xFFFFFFFFu) list_wrong += nsw != diff;
        seen += diff;
    }
    printf("switched at random: %u refs changed, %u masks wrong, %u listings wrong; %u of %u refs judged\n", seen, wrong, list_wrong, judged, cands);
    CHECK(seen > 1000 && wrong == 0 && list_wrong == 0);
    CHECK(judged * 4u < cands);
    /* a change nobody reports is found within seconds */
    for (u32 c = 0; c < FC; c++) if (!f_in[c]) f_in[c] = 1, we_cell_event(c + 1u, &f_cell[c], 1, sizeof f_buf[c]);
    we_update(++frame);
    for (u32 k = 0; k < FN; k++) f_state[k] = f_state[k] < 0 ? -1 : !f_state[k];
    for (int i = 0; i < 300; i++) we_update(++frame);
    for (u32 k = wrong = 0; k < FN; k++) {
        const OskCellRef *r = &f_refs[f_of[k] / FR][f_of[k] % FR];
        if (f_asked(r)) wrong += hidden(f_of[k] / FR + 1u, f_of[k] % FR) != f_want(k, 0);
    }
    CHECK(wrong == 0);
    for (u32 c = 0; c < FC; c++) we_cell_event(c + 1u, &f_cell[c], 0, 0);
    osk_world_enable_set_gen_gate(0);
    osk_world_set_ref_changes_fn(NULL, NULL);
    osk_world_set_ref_gen_fn(NULL, NULL);
    osk_world_set_ref_parent_fn(NULL, NULL);
    osk_world_set_ref_state_fn(NULL, NULL);
}

int main(void) {
    static union { OskCellHeader h; u8 b[4096]; } buf;
    memset(&buf, 0, sizeof buf);
    OskCellEnableParent *ep = (OskCellEnableParent *)(buf.b + 512);
    ep[0].ref_index = 2;
    ep[0].parent_form_id = R_PERS_ON;
    ep[0].flags = OSK_ENABLE_PARENT_OPPOSITE;
    ep[0].parent_ref_index = 1;
    buf.h.enable_parent_count = 1;
    buf.h.enable_parent_offset = 512;
    OskCellRef refs[5];
    memset(refs, 0, sizeof refs);
    const u32 forms[5] = {R_PERS_OFF, R_PERS_ON, R_CHILD, R_PLAIN, R_PLAIN_OFF};
    const u16 flags[5] = {OSK_REFF_PERSISTENT | OSK_REFF_DISABLED, OSK_REFF_PERSISTENT, OSK_REFF_ENABLE_PARENT, 0,
                          OSK_REFF_DISABLED};
    for (int i = 0; i < 5; i++) {
        refs[i].form_id = forms[i];
        refs[i].flags = flags[i];
        refs[i].sphere[3] = 50.f;
    }
    OskWorldCell cell;
    memset(&cell, 0, sizeof cell);
    cell.id = 1;
    cell.form_id = 0xC0;
    cell.hdr = &buf.h;
    cell.refs = refs;
    cell.ref_count = 5;

    CHECK(we_init(8) == OSK_OK);
    /* no state source: only enable-parent children are candidates; child = opposite of an enabled parent -> hidden */
    CHECK(!we_has_state_fn());
    we_cell_event(1, &cell, 1, sizeof buf);
    u32 frame = 1;
    we_update(frame);
    CHECK(!hidden(1, 0) && !hidden(1, 1) && hidden(1, 2) && !hidden(1, 3) && we_hidden_count() == 1);

    /* state source answering "default" for everything: persistent refs keep their initial state */
    osk_world_set_ref_state_fn(state_fn, NULL);
    CHECK(we_has_state_fn());
    we_cell_event(1, &cell, 1, sizeof buf); /* candidates are counted when the cell becomes ready */
    we_update(++frame);
    CHECK(hidden(1, 0) && !hidden(1, 1) && hidden(1, 2) && hidden(1, 4) && we_hidden_count() == 3);

    /* scripts: Enable() the initially disabled persistent ref, Disable() the parent -> the opposite child appears */
    set_state(R_PERS_OFF, 0);
    set_state(R_PERS_ON, 1);
    frame += 30; /* re-evaluated every 30 updates while a state source is installed */
    we_update(frame);
    CHECK(!hidden(1, 0) && hidden(1, 1) && !hidden(1, 2) && we_hidden_count() == 2);

    /* an explicit state on the child wins over its parent */
    set_state(R_CHILD, 1);
    frame += 30;
    we_update(frame);
    CHECK(hidden(1, 2));
    set_state(R_CHILD, 0);
    set_state(R_PERS_ON, 0);
    frame += 30;
    we_update(frame);
    CHECK(!hidden(1, 1) && !hidden(1, 2)); /* explicitly enabled although its enabled parent says "opposite" */

    /* a ref that is neither persistent nor has an enable parent: nobody asks about it, until somebody has a word about it (a
     * fog that lifts, a trap that was sprung). One that is initially disabled can be enabled. */
    set_state(R_PLAIN, 1);
    set_state(R_PLAIN_OFF, 0);
    osk_world_set_ref_candidate_fn(word_fn, NULL);
    we_cell_event(1, &cell, 1, sizeof buf);
    we_update(frame += 30);
    CHECK(!hidden(1, 3) && !hidden(1, 4));
    g_word = R_PLAIN;
    we_update(frame += 30);
    CHECK(!hidden(1, 3) && !we_ref_off(1, 3));
    const u32 elsewhere = 0x999, it = R_PLAIN;
    osk_world_refs_turned(&elsewhere, 1);
    we_update(++frame);
    CHECK(!hidden(1, 3));
    osk_world_refs_turned(&it, 1);
    we_update(++frame);
    CHECK(hidden(1, 3) && we_ref_off(1, 3) && !hidden(1, 4));
    g_word = 0;
    we_cell_event(1, &cell, 1, sizeof buf);
    g_word = R_PLAIN;
    osk_world_refs_turned(NULL, 0); /* a game was loaded */
    we_update(++frame);
    CHECK(hidden(1, 3));
    osk_world_set_ref_candidate_fn(NULL, NULL);

    osk_world_set_ref_state_fn(NULL, NULL);
    we_cell_event(1, &cell, 0, 0);

    /* T-GLITCH2: parents in no ready cell (Whiterun's Civil War markers in an unloaded cell). Without a parent source the
     * children keep their own flag: both the intact and the destroyed variant are drawn. With it (the parent's initial
     * state from the quest REFL table), only the variant whose parent is enabled. */
    {
        enum { M_ON = 0x201, M_OFF = 0x202, C_INTACT = 0x203, C_DESTROYED = 0x204, C_OPP = 0x205 };
        static union { OskCellHeader h; u8 b[4096]; } b2;
        memset(&b2, 0, sizeof b2);
        OskCellEnableParent *e2 = (OskCellEnableParent *)(b2.b + 512);
        const u32 par[3] = {M_ON, M_OFF, M_OFF}, fl[3] = {0, 0, OSK_ENABLE_PARENT_OPPOSITE};
        for (u32 i = 0; i < 3; i++) {
            e2[i].ref_index = i;
            e2[i].parent_form_id = par[i];
            e2[i].flags = fl[i];
            e2[i].parent_ref_index = 0xFFFFFFFFu;
        }
        b2.h.enable_parent_count = 3;
        b2.h.enable_parent_offset = 512;
        OskCellRef r2[3];
        memset(r2, 0, sizeof r2);
        const u32 f2[3] = {C_INTACT, C_DESTROYED, C_OPP};
        for (int i = 0; i < 3; i++) {
            r2[i].form_id = f2[i];
            r2[i].flags = OSK_REFF_ENABLE_PARENT;
            r2[i].sphere[3] = 50.f;
        }
        OskWorldCell c2;
        memset(&c2, 0, sizeof c2);
        c2.id = 2;
        c2.form_id = 0xC1;
        c2.hdr = &b2.h;
        c2.refs = r2;
        c2.ref_count = 3;
        we_cell_event(2, &c2, 1, sizeof b2);
        we_update(++frame);
        CHECK(!hidden(2, 0) && !hidden(2, 1) && !hidden(2, 2)); /* old rule: everything drawn */
        osk_world_set_ref_parent_fn(parent_fn, NULL);
        we_update(++frame);
        CHECK(!hidden(2, 0) && hidden(2, 1) && !hidden(2, 2)); /* destroyed hidden, opposite-of-disabled shown */
        /* A script enabled the unloaded parent M_OFF (initially disabled) and disabled M_ON: the explicit state wins over
         * the parents' ESM initial state (before, only an explicit "disabled" was read; "enabled" fell through to it). */
        memset(g_state, 0, sizeof g_state);
        set_state(M_OFF, 0);
        set_state(M_ON, 1);
        osk_world_set_ref_state_fn(state_fn, NULL);
        we_update(++frame);
        CHECK(hidden(2, 0) && !hidden(2, 1) && hidden(2, 2));
        osk_world_set_ref_state_fn(NULL, NULL);
        memset(g_state, 0, sizeof g_state);
        osk_world_set_ref_parent_fn(NULL, NULL);
        we_cell_event(2, &c2, 0, 0);
    }

    /* T-NEON2: generation-gated rescans (cpu_opt.txt / OSK_CPU_OPT). */
    {
        memset(g_state, 0, sizeof g_state);
        g_test_gen = 10;
        osk_world_set_ref_state_fn(state_fn, NULL);
        osk_world_set_ref_gen_fn(gen_fn, NULL);
        osk_world_enable_set_gen_gate(1);
        we_cell_event(1, &cell, 1, sizeof buf);
        u32 ev0 = osk_world_enable_eval_count();
        we_update(++frame);
        CHECK(osk_world_enable_eval_count() == ev0 + 1);
        CHECK(hidden(1, 0) && !hidden(1, 1) && hidden(1, 2));
        /* Advance 200 frames without bumping generation: 0 rescans! */
        for (int k = 0; k < 200; k++) we_update(++frame);
        CHECK(osk_world_enable_eval_count() == ev0 + 1);
        /* Mutate state and bump generation: rescans immediately on next frame (no 30-frame wait). */
        set_state(R_PERS_OFF, 0);
        set_state(R_PERS_ON, 1);
        g_test_gen++;
        we_update(++frame);
        CHECK(osk_world_enable_eval_count() == ev0 + 2);
        CHECK(!hidden(1, 0) && hidden(1, 1) && !hidden(1, 2));
        /* Explicit osk_world_ref_state_changed() still forces a rescan even without gen bump. */
        set_state(R_CHILD, 1);
        osk_world_ref_state_changed();
        we_update(++frame);
        CHECK(osk_world_enable_eval_count() == ev0 + 3);
        CHECK(hidden(1, 2));
        /* Who asks in between (the collision) gets what is so now, with the gate and without; nothing is done while nothing changed */
        for (int gate = 1; gate >= 0; gate--) {
            osk_world_enable_set_gen_gate(gate);
            osk_world_enable_catch_up();
            const int off = !hidden(1, 0);
            set_state(R_PERS_OFF, off);
            g_test_gen++;
            CHECK(hidden(1, 0) == !off);
            osk_world_enable_catch_up();
            CHECK(hidden(1, 0) == off);
            const u32 ev = osk_world_enable_eval_count();
            osk_world_enable_catch_up();
            CHECK(osk_world_enable_eval_count() == ev);
        }
        osk_world_enable_set_gen_gate(0);
        osk_world_set_ref_gen_fn(NULL, NULL);
        osk_world_set_ref_state_fn(NULL, NULL);
        we_cell_event(1, &cell, 0, 0);
    }
    /* Repeated ready events for a loaded cell (re-stream without an unload) must free the previous mask: 40000 reloads
     * of a 5-ref cell would fill the 192 KB enable heap many times over if the mask leaked. */
    {
        we_cell_event(1, &cell, 1, sizeof buf);
        for (int k = 0; k < 40000; k++) we_cell_event(1, &cell, 1, sizeof buf);
        we_update(++frame);
        CHECK(hidden(1, 2)); /* mask still allocated: the child of the enabled parent (opposite) stays hidden */
        we_cell_event(1, &cell, 0, 0);
    }
    /* Fallback poll without a state-changed call: re-evaluated within WE_REEVAL_FRAMES (8) updates. */
    {
        memset(g_state, 0, sizeof g_state);
        osk_world_set_ref_state_fn(state_fn, NULL);
        we_cell_event(1, &cell, 1, sizeof buf);
        we_update(++frame);
        CHECK(!hidden(1, 1));
        set_state(R_PERS_ON, 1);
        frame += 8;
        we_update(frame);
        CHECK(hidden(1, 1));
        osk_world_set_ref_state_fn(NULL, NULL);
        we_cell_event(1, &cell, 0, 0);
    }
    /* issue #16: things picked up. Both kinds vanish when their state says taken (also when the cell comes back); only the
     * loose item fades at the items' distance (2). */
    {
        memset(g_state, 0, sizeof g_state);
        set_state(R_PLAIN_OFF, 0);
        osk_world_set_ref_state_fn(state_fn, NULL);
        osk_world_set_ref_candidate_fn(cand_fn, NULL);
        we_cell_event(1, &cell, 1, sizeof buf);
        we_update(++frame);
        CHECK(we_cand(1)[3] == 2 && we_cand(1)[4] == 1);
        CHECK(!hidden(1, 3) && !hidden(1, 4));
        set_state(R_PLAIN, 1), set_state(R_PLAIN_OFF, 1);
        osk_world_ref_state_changed();
        we_update(++frame);
        CHECK(hidden(1, 3) && hidden(1, 4));
        we_cell_event(1, &cell, 0, 0);
        we_cell_event(1, &cell, 1, sizeof buf);
        we_update(++frame);
        CHECK(hidden(1, 3) && hidden(1, 4));
        osk_world_set_ref_candidate_fn(NULL, NULL);
        osk_world_set_ref_state_fn(NULL, NULL);
        we_cell_event(1, &cell, 0, 0);
    }
    test_only_what_was_switched();
    we_shutdown();
    printf("world enable tests ok\n");
    return 0;
}
