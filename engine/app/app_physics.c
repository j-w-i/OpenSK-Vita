/* engine/app/app_physics: see app_physics.h. */
#include "app/app_physics.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include <osk/hash.h>
#include <osk/physics.h>
#include <osk/world.h>

#include "asset/pak.h"
#include "core/log.h"
#include "core/profile.h"
#include "app/strike_sounds.h"
#include "game/physics.h"
#include "inventory/inventory.h"
#include "save/save.h"
#include "world/world.h"

#define CAND_MAX 3072u    /* loose things in the loaded cells */
#define NEAR_MAX 256u     /* of those, near the player (re-gathered every NEAR_EVERY frames) */
#define NEAR_RADIUS 2600.f
#define NEAR_EVERY 8u
#define MOVED_MAX OSK_WORLD_PHYS_REFS
#define CHARS_MAX 64u
#define SCRIPTED_MAX 64u
#define MOTION_OV_MAX 512u

typedef struct Cand {
    u32 cell_id, ref_index;
    u32 cell_form, ref_form;
    const OskPhysBody *def;
    f32 c[3], r;          /* placement sphere */
    f32 local_c[3];       /* sphere centre in object space (unified across touched / lies_at / frame) */
    s32 moved;            /* index into M.mv, -1 = at its placement */
} Cand;

typedef struct MotionOv {
    u32 ref_form;
    u8 dynamic;           /* 1 = dynamic/inertia/character, 0 = keyframed/fixed */
} MotionOv;

typedef struct Moved {
    u32 cell_form, ref_form;
    u32 cand;             /* index into M.cand + 1 while its cell is loaded, 0 = not loaded */
    u32 body;             /* physics handle, 0 = none (asleep and its slot given away: it lies at `world`) */
    f32 world[12];        /* object -> world, scale included */
    u8 off;               /* left its placement (drawn at `world`) */
    u8 was_awake;         /* its body was awake after the last step (the step that puts it to sleep moves it too) */
    u8 wake;              /* loaded from a save made while it moved: gets an awake body when the player is near */
} Moved;

static struct {
    void *payload;
    u32 size;
    int ok;
    Cand cand[CAND_MAX];
    u32 ncand;
    u32 near[NEAR_MAX];
    f32 near_x[NEAR_MAX];     /* where each lies along x (near[] is sorted by it), and the biggest of them */
    f32 near_rmax;
    u32 nnear;
    Moved mv[MOVED_MAX];
    u32 nmv;
    MotionOv motion_ov[MOTION_OV_MAX];
    u32 nmotion_ov;
    OskPhysChar ch[CHARS_MAX];
    u32 nch;
    u32 frame;
    AppPhysStats st;
    u32 overflow_logged;
} M;

static void *load_payload(u64 key, u32 *size_out) {
    OskPak *pak = NULL;
    const OskPakEntry *e = osk_assets_find(key, &pak);
    if (!e) return NULL;
    void *p = malloc(e->size + 16);
    if (!p) return NULL;
    if (osk_pak_read_sync(pak, e, 0, p, e->size) != (s64)e->size) {
        free(p);
        return NULL;
    }
    *size_out = e->size;
    return p;
}

/* A thing lands or strikes hard: the sound of its material on what it hit (Skyrim: MATT HNAM, the Havok impact data
 * set), louder the harder. A few a frame at most. */
static const OskCollisionWorld *s_col;
static u32 s_impacts;
static void impact(void *user, u32 h, u64 body_user, const f32 at[3], f32 speed, u32 material) {
    (void)user, (void)h, (void)body_user;
    if (s_impacts >= 3u || !s_col) return;
    s_impacts++;
    const f32 g = fminf(1.f, fmaxf(0.15f, (speed - 120.f) / 650.f));
    u16 on = osk_strike_ground(s_col, at);
    if (on == OSK_CSND_NONE) on = osk_strike_plain(0);
    osk_strike_object(material, on, at, g);
}

void app_phys_init(void) {
    app_phys_shutdown();
    M.payload = load_payload(osk_path_key(OSK_PHYSICS_KEY_PATH), &M.size);
    M.ok = M.payload && osk_phys_set_table(M.payload, M.size);
    osk_phys_set_impact_fn(impact, NULL);
    if (M.ok) OSK_LOGI("physics: %u movable meshes (%u KB)", (unsigned)osk_phys_def_count(), (unsigned)(M.size >> 10));
    else {
        OSK_LOGW("physics: no physics.osk, loose things stay where they are placed");
        free(M.payload);
        M.payload = NULL;
    }
}

int app_phys_near(void) { return M.ok && M.nnear > 0; }

void app_phys_shutdown(void) {
    osk_phys_clear();
    osk_phys_set_table(NULL, 0);
    free(M.payload);
    memset(&M, 0, sizeof M);
}

void app_phys_reset(void) {
    osk_phys_clear();
    M.nmv = 0;
    M.nmotion_ov = 0;
    for (u32 i = 0; i < M.ncand; i++) M.cand[i].moved = -1;
    osk_world_set_phys_refs(NULL, 0);
}

/* ------------------------------------------------------------------ candidates */
static int motion_ov_get(u32 ref_form) {
    for (u32 i = 0; i < M.nmotion_ov; i++)
        if (M.motion_ov[i].ref_form == ref_form) return (int)M.motion_ov[i].dynamic;
    return -1;
}

static void cand_compute_local_c(Cand *k, const f32 pl[12]) {
    const f32 d[3] = {k->c[0] - pl[3], k->c[1] - pl[7], k->c[2] - pl[11]};
    const f32 s2 = pl[0] * pl[0] + pl[4] * pl[4] + pl[8] * pl[8];
    const f32 inv = s2 > 1e-8f ? 1.f / s2 : 1.f;
    for (int a = 0; a < 3; a++) k->local_c[a] = (pl[a] * d[0] + pl[4 + a] * d[1] + pl[8 + a] * d[2]) * inv;
}

static s32 cand_find(u32 ref_form) {
    for (u32 i = 0; i < M.ncand; i++)
        if (M.cand[i].ref_form == ref_form) return (s32)i;
    return -1;
}
static s32 moved_find(u32 ref_form) {
    for (u32 i = 0; i < M.nmv; i++)
        if (M.mv[i].ref_form == ref_form) return (s32)i;
    return -1;
}

static void moved_drop(u32 i) {
    Moved *m = &M.mv[i];
    if (m->body) osk_phys_remove(m->body);
    if (m->cand) M.cand[m->cand - 1].moved = -1;
    if (i != --M.nmv) {
        M.mv[i] = M.mv[M.nmv];
        if (M.mv[i].cand) M.cand[M.mv[i].cand - 1].moved = (s32)i;
    }
}

static f32 lies_at(const Cand *k, f32 c[3]);
/* A moved thing whose cell has come in (again): it is picked up where it lies, not where it was placed. */
static void pick_where_it_lies(const Cand *k) {
    f32 c[3];
    if (!M.mv[k->moved].off) return;
    lies_at(k, c);
    osk_witems_move_ref(k->cell_id, k->ref_index, c);
}

void app_phys_cell_event(int event, const OskWorldCell *c) {
    if (!M.ok || !c) return;
    /* the cell's entries go (also on READY: the id may be reused) */
    u32 w = 0;
    for (u32 i = 0; i < M.ncand; i++) {
        Cand *k = &M.cand[i];
        if (k->cell_id == c->id) {
            if (k->moved >= 0) { /* it stays where it lies, unloaded: no body, no draw */
                Moved *m = &M.mv[k->moved];
                if (m->body) osk_phys_remove(m->body);
                m->body = 0, m->cand = 0;
            }
            continue;
        }
        if (w != i) {
            M.cand[w] = *k;
            if (k->moved >= 0) M.mv[k->moved].cand = w + 1;
        }
        w++;
    }
    M.ncand = w;
    M.nnear = 0, M.frame = 0; /* gathered again */
    if (event != OSK_WORLD_CELL_READY) return;
    for (u32 i = 0; i < c->ref_count; i++) {
        const OskCellRef *r = &c->refs[i];
        /* Native Skyrim LE movable filtering (TESV.exe 0x004e522c + ESM audit):
         * - STAT/SCOL bases are forced to MOTION_FIXED even if their NIF has a dynamic body (fixed_bases in v3).
         * - REFRs with defaultDisableHavokOnLoad script are keyframed on load (fixed_refs in v3) unless a script
         *   later calls SetMotionType(Motion_Dynamic).
         * - DOOR, CONT, markers and batched statics are never loose movable clutter; ACTI is skipped unless its
         *   Havok body is a dynamic trap (OSK_PHYS_LAYER_TRAP) or explicitly overridden to dynamic. */
        if ((r->flags & (OSK_REFF_MARKER | OSK_REFF_BATCHED | OSK_REFF_DOOR | OSK_REFF_CONTAINER)) ||
            r->mesh_index >= c->mesh_count || !(r->sphere[3] > 0.f))
            continue;
        const int ov = motion_ov_get(r->form_id);
        if (ov != 1 && (osk_phys_is_fixed_base(r->base_form_id) || osk_phys_is_fixed_ref(r->form_id))) continue;
        const OskPhysBody *def = osk_phys_def(c->mesh_keys[r->mesh_index]);
        if (!def) continue;
        if ((r->flags & OSK_REFF_ACTIVATOR) && def->layer != OSK_PHYS_LAYER_TRAP && ov != 1) continue;
        if (M.ncand >= CAND_MAX) {
            if (!M.overflow_logged++) OSK_LOGW("physics: more than %u loose things loaded", CAND_MAX);
            break;
        }
        Cand *k = &M.cand[M.ncand++];
        k->cell_id = c->id, k->ref_index = i;
        k->cell_form = c->form_id, k->ref_form = r->form_id;
        k->def = def;
        memcpy(k->c, r->sphere, 12);
        k->r = r->sphere[3];
        cand_compute_local_c(k, r->world);
        k->moved = moved_find(r->form_id);
        if (k->moved >= 0) M.mv[k->moved].cand = M.ncand, pick_where_it_lies(k);
    }
}

/* ------------------------------------------------------------------ in a save */
#define PHYS_VERSION 2u /* (1 was osk_save_put_phys's, never written by the game) */
#define PHYS_F_AWAKE 1u
typedef struct PhysHead { u32 moved, moved_size, motion, pad; } PhysHead;
typedef struct PhysMoved { u32 ref, cell, flags; f32 world[12]; } PhysMoved;
typedef struct PhysMotion { u32 ref, dynamic; } PhysMotion;
OSK_STATIC_ASSERT(sizeof(PhysHead) == 16 && sizeof(PhysMoved) == 60 && sizeof(PhysMotion) == 8, "PHYS layout");

void app_phys_save(OskSaveWriter *w) {
    PhysHead h = {0, sizeof(PhysMoved), M.nmotion_ov, 0};
    for (u32 i = 0; i < M.nmv; i++) h.moved += M.mv[i].off;
    if (!h.moved && !h.motion) return;
    u32 room = 0;
    const u32 need = (u32)sizeof h + h.moved * (u32)sizeof(PhysMoved) + h.motion * (u32)sizeof(PhysMotion);
    u8 *p = osk_save_begin(w, OSK_SAVE_CHUNK_PHYS, PHYS_VERSION, &room);
    if (!p || room < need) {
        if (p) osk_save_end(w, 0);
        w->overflow = 1;
        return;
    }
    memcpy(p, &h, sizeof h), p += sizeof h;
    for (u32 i = 0; i < M.nmv; i++) {
        const Moved *m = &M.mv[i];
        if (!m->off) continue;
        PhysMoved o = {m->ref_form, m->cell_form, m->wake || (m->body && m->was_awake) ? PHYS_F_AWAKE : 0u, {0}};
        memcpy(o.world, m->world, sizeof o.world);
        memcpy(p, &o, sizeof o), p += sizeof o;
    }
    for (u32 i = 0; i < M.nmotion_ov; i++) {
        const PhysMotion o = {M.motion_ov[i].ref_form, M.motion_ov[i].dynamic};
        memcpy(p, &o, sizeof o), p += sizeof o;
    }
    osk_save_end(w, need);
}

void app_phys_load(const OskSaveImage *img) {
    u32 size = 0, ver = 0;
    const u8 *p = (const u8 *)osk_save_find(img, OSK_SAVE_CHUNK_PHYS, &size, &ver);
    PhysHead h;
    if (!M.ok || !p || ver != PHYS_VERSION || size < sizeof h) return;
    memcpy(&h, p, sizeof h), p += sizeof h;
    if (h.moved_size < sizeof(PhysMoved) || (u64)sizeof h + (u64)h.moved * h.moved_size + (u64)h.motion * sizeof(PhysMotion) > size) return;
    for (u32 i = 0; i < h.moved; i++, p += h.moved_size) {
        PhysMoved o;
        memcpy(&o, p, sizeof o);
        int ok = o.ref != 0 && M.nmv < MOVED_MAX && moved_find(o.ref) < 0;
        for (int k = 0; k < 12 && ok; k++) ok = isfinite(o.world[k]);
        if (!ok) continue;
        Moved *m = &M.mv[M.nmv++];
        memset(m, 0, sizeof *m);
        m->ref_form = o.ref, m->cell_form = o.cell, m->off = 1, m->wake = (o.flags & PHYS_F_AWAKE) != 0;
        memcpy(m->world, o.world, sizeof m->world);
        const s32 ci = cand_find(o.ref); /* (its cell can be loaded already) */
        if (ci >= 0) m->cand = (u32)ci + 1u, M.cand[ci].moved = (s32)(M.nmv - 1u), pick_where_it_lies(&M.cand[ci]);
    }
    for (u32 i = 0; i < h.motion && i < MOTION_OV_MAX; i++, p += sizeof(PhysMotion)) {
        PhysMotion o;
        memcpy(&o, p, sizeof o);
        if (o.ref) M.motion_ov[M.nmotion_ov++] = (MotionOv){o.ref, o.dynamic != 0};
    }
}

/* ------------------------------------------------------------------ bodies */
static void ref_world(const Cand *k, f32 out[12]) {
    const OskWorldCell *c = osk_world_cell(k->cell_id);
    if (c && k->ref_index < c->ref_count) memcpy(out, c->refs[k->ref_index].world, 48);
}

static u32 scripted[SCRIPTED_MAX], nscripted;
static int is_scripted(u32 ref_form) {
    for (u32 i = 0; i < nscripted; i++)
        if (scripted[i] == ref_form) return 1;
    return 0;
}

void app_phys_scripted(const u32 *ref_forms, u32 n) {
    nscripted = n > SCRIPTED_MAX ? SCRIPTED_MAX : n;
    if (nscripted) memcpy(scripted, ref_forms, nscripted * sizeof *scripted);
    for (u32 i = M.nmv; i-- > 0;)
        if (is_scripted(M.mv[i].ref_form)) moved_drop(i);
}

/* The body of candidate `ci` (made, asleep or awake, from where it lies). */
static u32 body_of(u32 ci, int wake) {
    Cand *k = &M.cand[ci];
    if (nscripted && is_scripted(k->ref_form)) return 0;
    if (motion_ov_get(k->ref_form) == 0) return 0; /* Motion_Keyframed / Motion_Fixed override */
    if (k->moved < 0) {
        if (M.nmv >= MOVED_MAX) { /* forget the oldest thing that lies still out of reach (back to its placement) */
            u32 drop = MOVED_MAX;
            for (u32 i = 0; i < M.nmv && drop == MOVED_MAX; i++)
                if (!M.mv[i].cand) drop = i;
            for (u32 i = 0; i < M.nmv && drop == MOVED_MAX; i++)
                if (!M.mv[i].body || !osk_phys_awake(M.mv[i].body)) drop = i;
            if (drop == MOVED_MAX) return 0;
            moved_drop(drop);
        }
        Moved *m = &M.mv[M.nmv];
        memset(m, 0, sizeof *m);
        m->cell_form = k->cell_form, m->ref_form = k->ref_form;
        m->cand = ci + 1;
        ref_world(k, m->world);
        k->moved = (s32)M.nmv++;
    }
    Moved *m = &M.mv[k->moved];
    if (m->body && osk_phys_user(m->body) != (u64)k->ref_form) m->body = 0; /* its slot went to another */
    if (!m->body) m->body = osk_phys_add(k->def, m->world, (u64)k->ref_form, wake);
    else if (wake) osk_phys_spin(m->body, (const f32[3]){0, 0, 0}); /* wakes it */
    return m->body;
}

/* ObjectReference.SetMotionType for non-cart Havok clutter/props (1/2/3/6/7 dynamic, 4/5 keyframed/fixed).
 * Dynamic wakes/unfreezes even fixed_refs (defaultDisableHavokOnLoad) props in loaded cells; Keyframed freezes/removes
 * any active body so the prop stays put. */
void app_phys_set_motion_type(u32 ref_form, s32 mode) {
    if (!ref_form) return;
    const u8 dyn = (mode == 1 || mode == 2 || mode == 3 || mode == 6 || mode == 7) ? 1u : 0u;
    u32 slot = M.nmotion_ov;
    for (u32 i = 0; i < M.nmotion_ov; i++)
        if (M.motion_ov[i].ref_form == ref_form) { slot = i; break; }
    if (slot == M.nmotion_ov) {
        if (M.nmotion_ov < MOTION_OV_MAX) M.nmotion_ov++;
        else {
            memmove(&M.motion_ov[0], &M.motion_ov[1], (MOTION_OV_MAX - 1u) * sizeof M.motion_ov[0]);
            slot = MOTION_OV_MAX - 1u;
        }
    }
    M.motion_ov[slot].ref_form = ref_form;
    M.motion_ov[slot].dynamic = dyn;
    if (!M.ok) return;
    osk_phys_set_motion_type(ref_form, !dyn);
    if (!dyn) {
        const s32 mi = moved_find(ref_form);
        if (mi >= 0 && M.mv[mi].body) {
            osk_phys_remove(M.mv[mi].body);
            M.mv[mi].body = 0;
        }
        return;
    }
    s32 ci = cand_find(ref_form);
    if (ci < 0 && M.ncand < CAND_MAX) {
        const OskWorldCell *cells[64];
        const u32 nc = osk_world_ready_cells(cells, 64);
        for (u32 c_i = 0; c_i < nc && ci < 0; c_i++) {
            const OskWorldCell *c = cells[c_i];
            for (u32 r_i = 0; r_i < c->ref_count; r_i++) {
                const OskCellRef *r = &c->refs[r_i];
                if (r->form_id != ref_form) continue;
                if (r->mesh_index >= c->mesh_count || !(r->sphere[3] > 0.f)) break;
                const OskPhysBody *def = osk_phys_def(c->mesh_keys[r->mesh_index]);
                if (!def) break;
                Cand *k = &M.cand[M.ncand];
                k->cell_id = c->id, k->ref_index = r_i;
                k->cell_form = c->form_id, k->ref_form = r->form_id;
                k->def = def;
                memcpy(k->c, r->sphere, 12);
                k->r = r->sphere[3];
                cand_compute_local_c(k, r->world);
                k->moved = moved_find(r->form_id);
                ci = (s32)M.ncand++;
                if (k->moved >= 0) M.mv[k->moved].cand = (u32)ci + 1u;
                M.nnear = 0, M.frame = 0;
                break;
            }
        }
    }
    if (ci >= 0) body_of((u32)ci, 1);
}

void app_phys_char(const f32 feet[3], f32 radius, f32 height, const f32 vel[3]) {
    if (M.nch >= CHARS_MAX) return;
    OskPhysChar *c = &M.ch[M.nch++];
    memcpy(c->feet, feet, 12);
    c->radius = radius, c->height = height;
    memcpy(c->vel, vel, 12);
}

/* The NEAR_MAX nearest loose things about the player, sorted along x (a walker looks only at those across from it). */
static void gather_near(const f32 p[3]) {
    f32 near_d2[NEAR_MAX];
    u32 n = 0, worst = 0;
    f32 worst_d2 = -1.f;
    for (u32 i = 0; i < M.ncand; i++) {
        const Cand *k = &M.cand[i];
        f32 cur[3];
        lies_at(k, cur);
        const f32 dx = cur[0] - p[0], dy = cur[1] - p[1], dz = cur[2] - p[2], r = NEAR_RADIUS + k->r;
        const f32 d2 = dx * dx + dy * dy + dz * dz;
        if (d2 >= r * r) continue;
        if (n < NEAR_MAX) {
            M.near[n] = i;
            M.near_x[n] = cur[0];
            near_d2[n] = d2;
            if (d2 > worst_d2) worst_d2 = d2, worst = n;
            n++;
        } else if (d2 < worst_d2) {
            M.near[worst] = i;
            M.near_x[worst] = cur[0];
            near_d2[worst] = d2;
            worst = 0;
            worst_d2 = near_d2[0];
            for (u32 j = 1; j < NEAR_MAX; j++)
                if (near_d2[j] > worst_d2) worst_d2 = near_d2[j], worst = j;
        }
    }
    /* Sort the retained nearest set along x for sweep-and-prune binary search. */
    static const u32 kGaps[] = {109u, 41u, 19u, 5u, 1u};
    for (u32 g = 0; g < sizeof kGaps / sizeof kGaps[0]; g++) {
        const u32 gap = kGaps[g];
        for (u32 i = gap; i < n; i++) {
            const u32 ci = M.near[i];
            const f32 x = M.near_x[i];
            u32 j = i;
            for (; j >= gap && M.near_x[j - gap] > x; j -= gap) {
                M.near[j] = M.near[j - gap];
                M.near_x[j] = M.near_x[j - gap];
            }
            M.near[j] = ci;
            M.near_x[j] = x;
        }
    }
    f32 rmax = 0.f;
    for (u32 i = 0; i < n; i++)
        if (M.cand[M.near[i]].r > rmax) rmax = M.cand[M.near[i]].r;
    M.nnear = n;
    M.near_rmax = rmax;
}

/* Is `k` (or where it lies now) in reach of a moving character? */
static int touched(const Cand *k, const OskPhysChar *ch) {
    f32 c[3];
    lies_at(k, c);
    const f32 dx = c[0] - ch->feet[0], dy = c[1] - ch->feet[1], rr = k->r + ch->radius + 16.f;
    if (dx * dx + dy * dy > rr * rr) return 0;
    return !(c[2] + k->r < ch->feet[2] - 8.f || c[2] - k->r > ch->feet[2] + ch->height);
}


void app_phys_frame(const OskCollisionWorld *col, f32 dt, const f32 player_pos[3]) {
    const u64 t0 = osk_time_us();
    if (!M.ok || !col) { M.nch = 0; return; }
    OSK_ZONE_BEGIN("physics");
    s_col = col, s_impacts = 0;
    if (player_pos && (M.frame++ % NEAR_EVERY) == 0u) gather_near(player_pos);
    if (dt > 0.f)
        for (u32 i = 0; i < M.nmv; i++) { /* it was falling when the save was made */
            if (!M.mv[i].wake || !M.mv[i].cand) continue;
            const f32 *at = M.mv[i].world;
            const f32 dx = player_pos ? at[3] - player_pos[0] : 0.f, dy = player_pos ? at[7] - player_pos[1] : 0.f;
            if (dx * dx + dy * dy > NEAR_RADIUS * NEAR_RADIUS) continue;
            M.mv[i].wake = 0;
            body_of(M.mv[i].cand - 1u, 1);
        }
    /* characters walking into loose things: a body for each (asleep: the solver wakes it if the capsule really
     * reaches it) */
    if (dt > 0.f && M.nnear)
        for (u32 j = 0; j < M.nch; j++) {
            const OskPhysChar *ch = &M.ch[j];
            if (ch->vel[0] * ch->vel[0] + ch->vel[1] * ch->vel[1] < 25.f) continue; /* standing still */
            const f32 reach = M.near_rmax + ch->radius + 16.f + 64.f, x0 = ch->feet[0] - reach, x1 = ch->feet[0] + reach;
            u32 lo = 0, hi = M.nnear; /* (+64: what moved since the sort) */
            while (lo < hi) {
                const u32 m = (lo + hi) >> 1;
                if (M.near_x[m] < x0) lo = m + 1;
                else hi = m;
            }
            for (u32 i = lo; i < M.nnear && M.near_x[i] <= x1; i++) {
                const Cand *k = &M.cand[M.near[i]];
                if (!osk_phys_char_can_push(k->def)) continue;
                if (k->moved >= 0 && M.mv[k->moved].body && osk_phys_user(M.mv[k->moved].body) == (u64)k->ref_form) continue;
                if (touched(k, ch)) body_of(M.near[i], 0);
            }
        }
    if (dt > 0.f && M.nnear) { /* what moves runs into what lies still: a body for each (asleep) it could reach */
        u32 hs[OSK_PHYS_SLOTS]; /* every body (64 missed awake ones in slots 64..95) */
        const u32 nh = osk_phys_list(hs, OSK_PHYS_SLOTS);
        for (u32 j = 0; j < nh; j++) {
            f32 c[3], r;
            if (!osk_phys_awake(hs[j]) || !osk_phys_sphere(hs[j], c, &r)) continue;
            const f32 reach = r + M.near_rmax + 48.f + 64.f, x0 = c[0] - reach, x1 = c[0] + reach;
            u32 lo = 0, hi = M.nnear;
            while (lo < hi) {
                const u32 m = (lo + hi) >> 1;
                if (M.near_x[m] < x0) lo = m + 1;
                else hi = m;
            }
            for (u32 i = lo; i < M.nnear && M.near_x[i] <= x1; i++) {
                const Cand *k = &M.cand[M.near[i]];
                if (k->moved >= 0 && M.mv[k->moved].body && osk_phys_user(M.mv[k->moved].body) == (u64)k->ref_form) continue;
                f32 p[3];
                lies_at(k, p);
                const f32 dx = p[0] - c[0], dy = p[1] - c[1], dz = p[2] - c[2], rr = r + k->r + 48.f;
                if (dx * dx + dy * dy + dz * dz < rr * rr) body_of(M.near[i], 0);
            }
        }
    }
    const u64 t1 = osk_time_us();
    osk_phys_step(col, dt, M.ch, M.nch);
    M.st.step_us = (f32)(osk_time_us() - t1);
    M.nch = 0;
    /* where they are now: drawn there, picked there; taken ones are gone */
    OskWorldPhysRef out[MOVED_MAX];
    u32 n = 0;
    for (u32 i = 0; i < M.nmv;) {
        Moved *m = &M.mv[i];
        if (osk_witems_is_taken(m->ref_form)) {
            moved_drop(i);
            continue;
        }
        if (m->body && osk_phys_user(m->body) != (u64)m->ref_form) m->body = 0;
        const int awake = m->body && osk_phys_awake(m->body);
        /* also on the step it fell asleep in: that step still moved it, and its pose was otherwise left one step
         * behind (drawn and picked a little off where the body lies) */
        const int sync = awake || (m->body && m->was_awake);
        m->was_awake = (u8)awake;
        if (sync) {
            osk_phys_matrix(m->body, m->world);
            if (!m->off && m->cand) { /* moved at all? (a body that only woke and slept again is not "off") */
                f32 rw[12] = {0};
                ref_world(&M.cand[m->cand - 1], rw);
                f32 d = 0.f;
                for (int k = 0; k < 12; k++) d += fabsf(m->world[k] - rw[k]);
                m->off = d > 0.5f;
            }
            if (m->off && m->cand) {
                const Cand *k = &M.cand[m->cand - 1];
                f32 c[3];
                lies_at(k, c);
                osk_witems_move_ref(k->cell_id, k->ref_index, c);
            }
        }
        if (m->off && m->cand && n < MOVED_MAX) {
            const Cand *k = &M.cand[m->cand - 1];
            out[n].cell_id = k->cell_id, out[n].ref_index = k->ref_index;
            memcpy(out[n].world, m->world, 48);
            n++;
        }
        i++;
    }
    osk_world_set_phys_refs(out, n);
    const OskPhysStats *ps = osk_phys_stats();
    M.st.candidates = M.ncand, M.st.near = M.nnear, M.st.moved = n, M.st.bodies = ps->bodies, M.st.awake = ps->awake;
    M.st.us = (f32)(osk_time_us() - t0);
    OSK_ZONE_END();
}

/* ------------------------------------------------------------------ blows */
static f32 lies_at(const Cand *k, f32 c[3]) {
    if (k->moved >= 0 && M.mv[k->moved].off) {
        const f32 *w = M.mv[k->moved].world;
        const f32 *lo = k->local_c;
        for (int a = 0; a < 3; a++)
            c[a] = w[a * 4] * lo[0] + w[a * 4 + 1] * lo[1] + w[a * 4 + 2] * lo[2] + w[a * 4 + 3];
        return k->r;
    }
    memcpy(c, k->c, 12);
    return k->r;
}

/* Native Skyrim LE fGameplayImpulse* layer multipliers (Skyrim.esm GMSTs):
 * fGameplayImpulseMinMass = 5.0, MultClutter = 1.0, MultDebrisLarge = 1.0, MultProp = 0.1, MultTrap = 0.15. */
static f32 gameplay_impulse_scale(const OskPhysBody *def) {
    const f32 mass = def->mass > 5.f ? def->mass : 5.f;
    f32 lmult = 1.f;
    if (def->layer == OSK_PHYS_LAYER_PROPS) lmult = 0.1f;
    else if (def->layer == OSK_PHYS_LAYER_TRAP) lmult = 0.15f;
    return fminf(1.5f, fmaxf(0.05f, lmult * sqrtf(5.f / mass)));
}

u32 app_phys_blast(const f32 c[3], f32 radius, const f32 dir[3], f32 speed, f32 lift) {
    if (!M.ok) return 0;
    u32 hit = 0;
    for (u32 i = 0; i < M.ncand; i++) {
        const Cand *k = &M.cand[i];
        f32 p[3];
        lies_at(k, p);
        f32 d[3] = {p[0] - c[0], p[1] - c[1], p[2] - c[2]};
        const f32 l = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        if (l > radius + k->r) continue;
        const u32 h = body_of(i, 1);
        if (!h) continue;
        const f32 mk = gameplay_impulse_scale(k->def);
        const f32 f = speed * mk * (1.f - 0.5f * (l / (radius > 1.f ? radius : 1.f)));
        f32 v[3];
        if (dir) for (int a = 0; a < 3; a++) v[a] = dir[a] * f;
        else {
            const f32 il = l > 1e-3f ? 1.f / l : 0.f;
            for (int a = 0; a < 3; a++) v[a] = d[a] * il * f;
        }
        v[2] += lift;
        f32 at[3] = {p[0] - (dir ? dir[0] : d[0] / (l > 1e-3f ? l : 1.f)) * k->r * 0.3f, p[1], p[2] + k->r * 0.2f}; /* low and near side: it tumbles */
        osk_phys_push(h, at, v);
        hit++;
    }
    return hit;
}

u32 app_phys_wave(const f32 origin[3], const f32 dir[3], f32 from_d, f32 to_d, f32 half, f32 speed, f32 lift) {
    if (!M.ok || to_d <= from_d) return 0;
    u32 hit = 0;
    const f32 ch = cosf(half);
    for (u32 i = 0; i < M.ncand; i++) {
        const Cand *k = &M.cand[i];
        f32 p[3];
        lies_at(k, p);
        const f32 to[3] = {p[0] - origin[0], p[1] - origin[1], p[2] - origin[2]};
        const f32 d = sqrtf(to[0] * to[0] + to[1] * to[1] + to[2] * to[2]);
        if (d <= from_d || d > to_d + k->r || d < 1.f) continue;
        const f32 ca = (to[0] * dir[0] + to[1] * dir[1] + to[2] * dir[2]) / d, widen = asinf(k->r < d ? k->r / d : 1.f);
        if (ca < cosf(fminf(half + widen, 3.1f)) && ca < ch) continue;
        const u32 h = body_of(i, 1);
        if (!h) continue;
        const f32 mk = gameplay_impulse_scale(k->def);
        /* along the wave, spreading from its axis, nearer ones harder */
        const f32 f = speed * mk * (1.f - 0.4f * fminf(1.f, d / (to_d > 1.f ? to_d : 1.f)));
        f32 v[3];
        for (int a = 0; a < 3; a++) v[a] = (dir[a] * 0.7f + to[a] / d * 0.3f) * f;
        v[2] += lift * mk;
        const f32 at[3] = {p[0] - dir[0] * k->r * 0.3f, p[1] - dir[1] * k->r * 0.3f, p[2] + k->r * 0.3f};
        osk_phys_push(h, at, v);
        hit++;
    }
    return hit;
}

void app_phys_through(const f32 from[3], const f32 to[3], const f32 vel[3]) {
    if (!M.ok || !M.nnear) return;
    const f32 d[3] = {to[0] - from[0], to[1] - from[1], to[2] - from[2]}, dd = d[0] * d[0] + d[1] * d[1] + d[2] * d[2];
    if (dd < 1e-6f) return;
    const f32 x0 = fminf(from[0], to[0]) - M.near_rmax - 64.f, x1 = fmaxf(from[0], to[0]) + M.near_rmax + 64.f;
    u32 lo = 0, hi = M.nnear;
    while (lo < hi) {
        const u32 m = (lo + hi) >> 1;
        if (M.near_x[m] < x0) lo = m + 1;
        else hi = m;
    }
    s32 best = -1;
    f32 bt = 2.f;
    for (u32 i = lo; i < M.nnear && M.near_x[i] <= x1; i++) {
        const Cand *k = &M.cand[M.near[i]];
        f32 p[3];
        lies_at(k, p);
        f32 t = ((p[0] - from[0]) * d[0] + (p[1] - from[1]) * d[1] + (p[2] - from[2]) * d[2]) / dd;
        t = t < 0.f ? 0.f : t > 1.f ? 1.f : t;
        const f32 q[3] = {from[0] + d[0] * t - p[0], from[1] + d[1] * t - p[1], from[2] + d[2] * t - p[2]}, rr = k->r * 0.6f;
        if (q[0] * q[0] + q[1] * q[1] + q[2] * q[2] < rr * rr && t < bt) bt = t, best = (s32)M.near[i];
    }
    if (best < 0) return;
    const Cand *k = &M.cand[best];
    /* what nothing light can move (>= fMoveLimitMass, small debris, non-collidable / projectile layers) stays put */
    if (!osk_phys_char_can_push(k->def)) return;
    const u32 h = body_of((u32)best, 1);
    if (!h) return;
    /* havok: the arrow's momentum (~0.1 kg) into the thing's mass, times Skyrim's per-layer gameplay impulse factor */
    const f32 mass = k->def->mass > 0.1f ? k->def->mass : 0.1f,
              f = fminf(1.f, 0.1f / mass) * fminf(1.f, gameplay_impulse_scale(k->def));
    const f32 v[3] = {vel[0] * f, vel[1] * f, vel[2] * f}, at[3] = {from[0] + d[0] * bt, from[1] + d[1] * bt, from[2] + d[2] * bt};
    osk_phys_push(h, at, v);
}

int app_phys_hit(const f32 at[3], const f32 vel[3], f32 reach) {
    if (!M.ok) return 0;
    s32 best = -1;
    f32 bd = 1e30f;
    for (u32 i = 0; i < M.ncand; i++) {
        f32 p[3];
        const f32 r = lies_at(&M.cand[i], p);
        const f32 dx = p[0] - at[0], dy = p[1] - at[1], dz = p[2] - at[2], d = sqrtf(dx * dx + dy * dy + dz * dz) - r;
        if (d < reach && d < bd) bd = d, best = (s32)i;
    }
    if (best < 0) return 0;
    const u32 h = body_of((u32)best, 1);
    if (!h) return 0;
    /* a blow carries a share of the striking thing's momentum: Skyrim's arrows knock a cup off a table, not across
     * the room */
    const f32 mass = M.cand[best].def->mass > 0.1f ? M.cand[best].def->mass : 0.1f, k = fminf(0.6f, 0.35f * sqrtf(2.f / mass));
    const f32 v[3] = {vel[0] * k, vel[1] * k, vel[2] * k + 40.f};
    osk_phys_push(h, at, v);
    return 1;
}

void app_phys_set_water_flow(const f32 flow_vel[3]) {
    osk_phys_set_water_flow(flow_vel);
}

int app_phys_grab_apply(u32 ref_form, const f32 vel[3], const f32 ang_vel[3]) {
    if (!M.ok || !ref_form) return 0;
    u32 h = osk_phys_find((u64)ref_form);
    if (!h) {
        for (u32 i = 0; i < M.ncand; i++) {
            if (M.cand[i].ref_form == ref_form) {
                h = body_of(i, 1);
                break;
            }
        }
    }
    if (!h) return 0;
    if (vel) {
        f32 cur_v[3] = {0}, cur_w[3] = {0};
        osk_phys_velocity(h, cur_v, cur_w);
        const f32 dv[3] = {vel[0] - cur_v[0], vel[1] - cur_v[1], vel[2] - cur_v[2]};
        osk_phys_push(h, NULL, dv);
    }
    if (ang_vel) {
        f32 cur_v[3] = {0}, cur_w[3] = {0};
        osk_phys_velocity(h, cur_v, cur_w);
        const f32 dw[3] = {ang_vel[0] - cur_w[0], ang_vel[1] - cur_w[1], ang_vel[2] - cur_w[2]};
        osk_phys_spin(h, dw);
    }
    return 1;
}

void app_phys_stats(AppPhysStats *out) { *out = M.st; }
