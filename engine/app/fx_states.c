/* Behaviour graph states of placed models: see fx_states.h. */
#include "app/fx_states.h"

#include "app/fx_art.h"
#include "asset/pak.h"
#include "asset/resource.h"
#include "core/log.h"
#include "core/math.h"
#include "world/world.h"
#include "world/world_prop.h"

#include <osk/fx_states.h>

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define FXS_REFS 64
#define FXS_NEAR 5000.f /* its effects are drawn from here on (the detail cells reach 4096) */

typedef struct FxRef {
    u32 ref;                /* 0 = free */
    u32 cell, idx;          /* cell 0 = not loaded */
    u32 used;               /* S.tick when something last happened to it */
    const OskFxGraph *g;    /* NULL until its cell is in */
    u16 state[OSK_FXG_MACHINES];
    f32 t[OSK_FXG_MACHINES];
    OskArtId art[OSK_FXG_MACHINES];
    u8 hides, quiet;        /* the placed mesh / its particles are left out */
} FxRef;

static struct {
    void *table;
    u32 size, tick;
    FxRef e[FXS_REFS];
} S;

void osk_fx_states_init(void) {
    OskPak *pak = NULL;
    const OskPakEntry *e = osk_assets_find(osk_path_key(OSK_FXG_KEY_PATH), &pak);
    osk_fx_states_shutdown();
    if (!e || e->size < sizeof(OskFxTable) || e->size > 4u << 20 || !(S.table = malloc(e->size))) return;
    S.size = e->size;
    if (osk_pak_read_sync(pak, e, 0, S.table, e->size) != (s64)e->size) { osk_fx_states_shutdown(); return; }
    OSK_LOGI("app: effect states of %u models", (unsigned)((const OskFxTable *)S.table)->count);
}

static void art_off(FxRef *r) {
    for (u32 m = 0; m < OSK_FXG_MACHINES; m++) osk_art_stop(r->art[m]), r->art[m] = 0;
    if (r->hides) osk_world_ref_hide(r->ref, 0);
    r->hides = r->quiet = 0;
}
void osk_fx_states_reset(void) {
    for (u32 i = 0; i < FXS_REFS; i++)
        if (S.e[i].ref) art_off(&S.e[i]);
    memset(S.e, 0, sizeof S.e);
}
void osk_fx_states_shutdown(void) {
    osk_fx_states_reset();
    free(S.table);
    memset(&S, 0, sizeof S);
}

static const OskCellRef *placed(const FxRef *r) {
    const OskWorldCell *c = r->cell ? osk_world_cell(r->cell) : NULL;
    return c && c->refs && r->idx < c->ref_count && c->refs[r->idx].form_id == r->ref ? &c->refs[r->idx] : NULL;
}
static int look_up(FxRef *r) {
    const OskWorldCell *cells[64];
    const u32 n = osk_world_ready_cells(cells, 64);
    for (u32 c = 0; c < n; c++)
        for (u32 i = 0; i < cells[c]->ref_count; i++) {
            const OskCellRef *p = &cells[c]->refs[i];
            if (p->form_id != r->ref) continue;
            const OskFxGraph *g = p->mesh_index < cells[c]->mesh_count ? osk_fxg_find(S.table, S.size, cells[c]->mesh_keys[p->mesh_index]) : NULL;
            if (!g) return 0;
            if (r->g != g) /* new, or of a save: states it does not have rest */
                for (u32 m = 0; m < g->machine_count; m++) {
                    const OskFxMachine *q = &osk_fxg_machines(g)[m];
                    if (r->state[m] < q->state_first || r->state[m] >= q->state_first + q->state_count) r->state[m] = q->rest;
                }
            r->g = g, r->cell = cells[c]->id, r->idx = i;
            return 1;
        }
    return 0;
}

static int at_rest(const FxRef *r) {
    for (u32 m = 0; r->g && m < r->g->machine_count; m++)
        if (r->state[m] != osk_fxg_machines(r->g)[m].rest) return 0;
    return r->g != NULL;
}
static void enter(FxRef *r, u32 m, u32 state) {
    osk_art_stop(r->art[m]); /* (its particles fly out) */
    r->art[m] = 0;
    r->state[m] = (u16)state;
    r->t[m] = 0.f;
}

f32 osk_fx_states_event(u32 ref, const char *event) {
    if (!S.table || !ref || !event || !event[0]) return 0.f;
    FxRef *r = NULL, *low = &S.e[0];
    for (u32 i = 0; i < FXS_REFS && !r; i++) {
        if (S.e[i].ref == ref) r = &S.e[i];
        else if (low->ref && (!S.e[i].ref || S.e[i].used < low->used)) low = &S.e[i];
    }
    if (!r || !placed(r)) {
        FxRef n;
        if (r) n = *r;
        else memset(&n, 0, sizeof n), n.ref = ref, memset(n.state, 0xFF, sizeof n.state);
        if (!look_up(&n)) return 0.f;
        if (!r) {
            r = low;
            if (r->ref) art_off(r); /* full: the one nothing happened to for longest rests */
        }
        *r = n;
    }
    r->used = ++S.tick;
    const u64 key = osk_path_key(event);
    const OskFxGraph *g = r->g;
    const OskFxMachine *q = osk_fxg_machines(g);
    const OskFxState *st = osk_fxg_states(g);
    const OskFxLink *l = osk_fxg_links(g);
    f32 sec = 0.f;
    int heard = 0;
    for (u32 pass = 0; pass < 2 && !heard; pass++) /* the word first, then a sequence's name */
        for (u32 m = 0; m < g->machine_count; m++) {
            const OskFxState *now = &st[r->state[m]];
            s32 to = -1;
            for (u32 i = 0; !pass && i < now->link_count && to < 0; i++)
                if (l[now->link_first + i].event == key) to = l[now->link_first + i].to;
            for (u32 i = 0; !pass && i < q[m].link_count && to < 0; i++)
                if (l[q[m].link_first + i].event == key) to = l[q[m].link_first + i].to;
            for (u32 i = 0; pass && i < q[m].state_count && to < 0; i++)
                if (st[q[m].state_first + i].name == key) to = (s32)(q[m].state_first + i);
            if (to < 0) continue;
            heard = 1;
            enter(r, m, (u32)to);
            sec = fmaxf(sec, st[to].seconds);
        }
#ifdef OSK_HOST
    if (getenv("OSK_EVENT_TRACE")) OSK_LOGI("fx: %08x hears %s: %s, %.2f s", (unsigned)ref, event, heard ? "goes to its state" : "nothing", (double)sec);
#endif
    if (!heard && at_rest(r)) memset(r, 0, sizeof *r);
    return sec;
}

int osk_fx_states_particles(u32 cell_id, u32 ref_index) {
    if (S.tick)
        for (u32 i = 0; i < FXS_REFS; i++)
            if (S.e[i].quiet && S.e[i].cell == cell_id && S.e[i].idx == ref_index) return 0;
    return osk_world_ref_enabled(cell_id, ref_index);
}

void osk_fx_states_frame(f32 dt, const OskFrameView *view) {
    static u32 s_turn;
    if (!S.tick) return;
    s_turn++;
    for (u32 i = 0; i < FXS_REFS; i++) {
        FxRef *r = &S.e[i];
        if (!r->ref) continue;
        const OskCellRef *p = placed(r);
        if (!p) {
            if (r->cell) art_off(r), r->cell = 0;
            if (s_turn % FXS_REFS != i || !look_up(r)) continue; /* its cell is away */
            p = placed(r);
        }
        const OskFxMachine *q = osk_fxg_machines(r->g);
        const OskFxState *st = osk_fxg_states(r->g);
        for (u32 m = 0; m < r->g->machine_count; m++) {
            r->t[m] += dt;
            const OskFxState *now = &st[r->state[m]];
            if (now->end != 0xFFFFu && r->t[m] >= now->seconds) enter(r, m, now->end);
        }
        if (at_rest(r)) {
            art_off(r);
            memset(r, 0, sizeof *r);
            continue;
        }
        f32 w[12], d2 = 0.f;
        for (int a = 0; a < 3; a++) d2 += (p->sphere[a] - view->cam_pos[a]) * (p->sphere[a] - view->cam_pos[a]);
        const f32 far_at = FXS_NEAR + p->sphere[3];
        if (d2 > far_at * far_at || !osk_world_ref_enabled(r->cell, r->idx) || !osk_world_ref_matrix(r->ref, w)) {
            art_off(r);
            continue;
        }
        int hides = 0, quiet = 0;
        for (u32 m = 0; m < r->g->machine_count; m++) {
            const OskFxState *now = &st[r->state[m]];
            if (!now->model || r->state[m] == q[m].rest) continue;
            quiet |= (now->flags & OSK_FXST_PARTICLES) != 0;
            if (r->art[m]) osk_art_move(r->art[m], w);
            else if ((r->art[m] = osk_art_start(now->model, w, 0.f, NULL)) != 0) osk_art_set_age(r->art[m], r->t[m]);
            hides |= (now->flags & OSK_FXST_WHOLE) && osk_art_drawn(r->art[m]);
        }
        if (hides != r->hides) r->hides = (u8)(osk_world_ref_hide(r->ref, hides) && hides);
        r->quiet = (u8)quiet;
    }
}

typedef struct FxSave { u32 ref; u16 machines, reserved; u16 state[OSK_FXG_MACHINES]; f32 t[OSK_FXG_MACHINES]; } FxSave;
u32 osk_fx_states_save(void *dst, u32 room) {
    FxSave *o = (FxSave *)dst;
    u32 n = 0;
    for (u32 i = 0; i < FXS_REFS; i++) {
        const FxRef *r = &S.e[i];
        if (!r->ref || (r->g && at_rest(r))) continue;
        if (o) {
            if ((n + 1u) * sizeof *o > room) break;
            memset(&o[n], 0, sizeof *o);
            o[n].ref = r->ref, o[n].machines = r->g ? r->g->machine_count : 0;
            memcpy(o[n].state, r->state, sizeof r->state);
            memcpy(o[n].t, r->t, sizeof r->t);
        }
        n++;
    }
    return n * (u32)sizeof(FxSave);
}
int osk_fx_states_load(const void *src, u32 size) {
    osk_fx_states_reset();
    if (!src || size % sizeof(FxSave) || size / sizeof(FxSave) > FXS_REFS) return !src;
    for (u32 i = 0; i < size / sizeof(FxSave); i++) {
        FxSave o;
        memcpy(&o, (const u8 *)src + i * sizeof o, sizeof o);
        if (!o.ref) continue;
        FxRef *r = &S.e[i];
        r->ref = o.ref, r->used = ++S.tick;
        memcpy(r->state, o.state, sizeof r->state);
        for (u32 m = 0; m < OSK_FXG_MACHINES; m++) r->t[m] = o.t[m] >= 0.f && o.t[m] < 1e6f ? o.t[m] : 0.f;
    }
    return 1;
}
