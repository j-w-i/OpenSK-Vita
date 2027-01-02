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
    we_shutdown();
    printf("world enable tests ok\n");
    return 0;
}
