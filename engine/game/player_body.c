/* Player body: see player_body.h (Agent G1). */
#include "game/player_body.h"

#include <osk/hash.h>
#include <osk/mesh.h>
#include <osk/skin.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "anim/anim.h"
#include "asset/pak.h"
#include "asset/resource.h"
#include "asset/stream.h"
#include "core/frame.h"
#include "core/log.h"
#include "core/mem.h"
#include "core/profile.h"
#include "game/scabbard.h"
#include "world/cull.h"

#define BMAX_BONES 128
#define BMAX_MESH 16 /* T-CHARGEN: armour + race skin + up to 9 head parts */

enum {
    CL_IDLE = 0, CL_IDLE_ARMED, CL_WALK, CL_WALK_ARMED, CL_RUN, CL_RUN_ARMED, CL_SPRINT, CL_JUMP, CL_FALL, CL_LAND,
    CL_ATT_R, CL_ATT_L, CL_POWER, CL_BLOCK, CL_BLOCK_HIT, CL_STAGGER, CL_EQUIP, CL_UNEQUIP, CL_DEATH,
    CL_DRAW, CL_HOLD, CL_LOOSE,
    CL_SNEAK_IDLE, CL_SNEAK_IDLE_ARMED, CL_SNEAK_IDLE_FISTS, CL_SNEAK_WALK, CL_SNEAK_RUN, /* issue #4: crouched (sneak) */
    CL_SPRINT_SHEATHED, /* CL_SPRINT carries a drawn weapon and goes with the stance */
    CL_COUNT
};
/* action -> clip */
static const int kActClip[OSK_BODY_ACT_COUNT] = {-1, CL_ATT_R, CL_ATT_L, CL_POWER, CL_BLOCK, CL_BLOCK_HIT, CL_STAGGER,
                                                  CL_EQUIP, CL_UNEQUIP, CL_DEATH, CL_DRAW, CL_HOLD, CL_LOOSE};

#define H3 "meshes/actors/character/animations/"
#define H1 "meshes/actors/character/_1stperson/animations/"
static const char *const kClips3[CL_COUNT][3] = {
    {H3 "male/mt_idle.hkx", H3 "mt_idle.hkx", NULL}, {H3 "1hm_idle.hkx", NULL, NULL},
    {H3 "male/mt_walkforward.hkx", H3 "mt_walkforward.hkx", NULL}, {H3 "1hm_walkforward.hkx", NULL, NULL},
    {H3 "male/mt_runforward.hkx", H3 "mt_runforward.hkx", NULL}, {H3 "1hm_runforward.hkx", NULL, NULL},
    {H3 "mt_sprintforwardsword.hkx", NULL, NULL}, {H3 "mt_jump.hkx", NULL, NULL}, {H3 "mt_jumpfall.hkx", NULL, NULL},
    {H3 "mt_jumpland.hkx", NULL, NULL}, {H3 "1hm_attackright.hkx", NULL, NULL}, {H3 "1hm_attackleft.hkx", NULL, NULL},
    {H3 "1hm_attackpower.hkx", NULL, NULL}, {H3 "1hm_blockidle.hkx", NULL, NULL}, {H3 "1hm_blockhit.hkx", NULL, NULL},
    {H3 "1hm_staggerbacksmall.hkx", NULL, NULL}, {H3 "1hm_equip.hkx", NULL, NULL}, {H3 "1hm_unequip.hkx", NULL, NULL},
    {H3 "deathanimationa.hkx", H3 "1hm_staggerbacklargest.hkx", NULL},
    {NULL, NULL, NULL}, {NULL, NULL, NULL}, {NULL, NULL, NULL}, /* bow draw / hold / loose: stance clips */
    /* sneaking: Skyrim's sneak behaviour state (SneakRoot / SneakStart) plays these in the third person */
    {H3 "sneakmtidle.hkx", NULL, NULL}, {H3 "sneak1hm_idle.hkx", NULL, NULL}, {H3 "sneakh2h_idle.hkx", NULL, NULL},
    {H3 "sneakwalk_forward.hkx", NULL, NULL}, {H3 "sneakrun_forward.hkx", NULL, NULL},
    {H3 "male/mt_sprintforward.hkx", H3 "mt_sprintforward.hkx", NULL},
};
static const char *const kClips1[CL_COUNT][3] = {
    {H1 "mt_idle.hkx", NULL, NULL}, {H1 "1hm_idle.hkx", NULL, NULL}, {H1 "1hm_1stp_walk.hkx", NULL, NULL},
    {H1 "1hm_walkforward.hkx", NULL, NULL}, {H1 "1hm_1stp_run.hkx", NULL, NULL}, {H1 "1hm_runforward.hkx", NULL, NULL},
    {H1 "mt_sprintforwardsword.hkx", H1 "mt_sprintforward.hkx", NULL}, {H1 "mt_jump.hkx", NULL, NULL},
    {H1 "mt_jumpfall.hkx", NULL, NULL}, {H1 "mt_jumpland.hkx", NULL, NULL}, {H1 "1hm_attackright.hkx", NULL, NULL},
    {H1 "1hm_attackleft.hkx", NULL, NULL}, {H1 "1hm_attackpower.hkx", NULL, NULL}, {H1 "1hm_blockidle.hkx", NULL, NULL},
    {H1 "1hm_blockhit.hkx", NULL, NULL}, {H1 "1hm_staggerbacksmall.hkx", NULL, NULL}, {H1 "1hm_equip.hkx", NULL, NULL},
    {H1 "1hm_unequip.hkx", NULL, NULL}, {NULL, NULL, NULL},
    {NULL, NULL, NULL}, {NULL, NULL, NULL}, {NULL, NULL, NULL}, /* (bow: stance clips) */
    {NULL, NULL, NULL}, {NULL, NULL, NULL}, {NULL, NULL, NULL}, {NULL, NULL, NULL}, {NULL, NULL, NULL}, /* (sneak: the eye only) */
    {NULL, NULL, NULL}, /* (the arms are out of sight while nothing is drawn) */
};
/* The clips that go with what is fought with (CL_*), by name in each rig's folder; NULL = there is none. */
enum { SC_COUNT = 14 };
static const u8 kStanceSlot[SC_COUNT] = {CL_IDLE_ARMED, CL_WALK_ARMED, CL_RUN_ARMED, CL_SPRINT, CL_ATT_R, CL_ATT_L, CL_POWER,
                                         CL_BLOCK, CL_BLOCK_HIT, CL_EQUIP, CL_UNEQUIP, CL_DRAW, CL_HOLD, CL_LOOSE};
static const char *const kStance3[OSK_STANCE_COUNT][SC_COUNT] = {
    {"1hm_idle", "1hm_walkforward", "1hm_runforward", "mt_sprintforwardsword", "1hm_attackright", "1hm_attackleft", "1hm_attackpower",
     "1hm_blockidle", "1hm_blockhit", "1hm_equip", "1hm_unequip"},
    {"h2h_idle", NULL, NULL, "mt_sprintforwardsword", "h2h_attackright", "h2h_attackleft", "h2h_attackpowerforwardrighthand",
     "1hm_blockidle", "1hm_blockhit", "h2h_equip", "h2h_unequip"},
    {"2hm_idle", "2hm_walkforward", "2hm_runforward", "2hm_sprintforwardsword", "2hm_attackright", "2hm_attackleft", "2hm_attackpower",
     "2hm_blockidle", "2hm_blockhit", "2hw_equip", "2hw_unequip"},
    {"2hw_idle", "2hm_walkforward", "2hm_runforward", "2hw_sprintforwardsword", "2hw_attackright", "2hw_attackleft", "2hw_attackpower",
     "2hw_blockidle", "2hw_blockhit", "2hw_equip", "2hw_unequip"},
    {"bow_idleheld", "bow_walkforward", "bow_runforward", "bow_sprint", NULL, NULL, NULL,
     "bow_blockidle", "bow_blockhit", "bow_equip", "bow_unequip", "bow_drawlight", "bow_idledrawn", "bow_release"},
};
static const char *const kStance1[OSK_STANCE_COUNT][SC_COUNT] = {
    {"1hm_idle", "1hm_walkforward", "1hm_runforward", "mt_sprintforwardsword", "1hm_attackright", "1hm_attackleft", "1hm_attackpower",
     "1hm_blockidle", "1hm_blockhit", "1hm_equip", "1hm_unequip"},
    {"h2h_idle", "h2h_1stp_walk", "h2h_1stp_run", "mt_sprintforward", "h2h_attackright", "h2h_attackleft", "h2h_attackrightpowerforward",
     "1hm_blockidle", "1hm_blockhit", "h2h_equip", "h2h_unequip"},
    {"2hm_idle", "2hm_walkforward", "2hm_runforward", "2hm_sprintforwardsword", "2hm_attackright", "2hm_attackleft", "2hm_attackpower",
     "2hm_blockidle", "2hm_blockhit", "2hw_equip", "2hw_unequip"},
    {"2hw_idle", "2hm_walkforward", "2hm_runforward", "2hw_sprintforwardsword", "2hw_attackright", "2hw_attackleft", "2hw_attackpower",
     "2hw_blockidle", "2hw_blockhit", "2hw_equip", "2hw_unequip"},
    {"bow_idleheld", "bow_walkforward", "bow_runforward", "bow_sprint", NULL, NULL, NULL,
     "bow_blockidle", "bow_blockhit", "bow_equip", "bow_unequip", "bow_drawlight", "bow_idledrawn", "bow_release"},
};
static const char kDir3[] = H3, kDir1[] = H1;
#undef H3
#undef H1

#define CA "meshes/actors/character/character assets/"
static const char *const kMeshes3[] = {
    "meshes/armor/iron/male/cuirasslight_1.nif", "meshes/armor/iron/male/gauntlets_1.nif",
    "meshes/armor/iron/male/boots_1.nif", "meshes/armor/iron/male/helmet.nif",
    "meshes/actors/character/facegendata/facegeom/skyrim.esm/0001bcd8.nif", /* a Nord male FaceGen head (converted) */
    NULL};
static const char *const kMeshes1[] = {
    "meshes/armor/iron/male/1stpersoncuirasslight_1.nif", "meshes/armor/iron/male/gauntlets_1.nif", NULL};
#undef CA

typedef struct BSkin {
    u64 key;
    u64 src_key;
    OskResMesh res;
    u16 submesh_count;
    u8 skin_pending;
    u8 pad_s;
    u32 entries;
    OskSkinSubmesh *subs;
    u16 *entry_skel;
    OskAnimMat34 *entry_inv;
    OskAnimMat34 *pal; /* this frame (frame memory) */
} BSkin;

enum {
    MG_DUAL_IDLE = 0, MG_DUAL_EQUIP, MG_DUAL_UNEQUIP, MG_SPRINT,
    MG_DMAG_PRE_AIM_CON, MG_DMAG_PRE_AIM_CHG, MG_DMAG_AIM_CHG, MG_DMAG_AIM_LOOP, MG_DMAG_AIM_REL,
    MG_DMAG_PRE_SELF_CON, MG_DMAG_PRE_SELF_CHG, MG_DMAG_SELF_CHG, MG_DMAG_SELF_LOOP, MG_DMAG_SELF_REL,
    MG_SHARED_COUNT
};
enum {
    MGH_IDLE = 0, MGH_EQUIP, MGH_UNEQUIP, MGH_WALK, MGH_RUN,
    MGH_PRE_AIM_CON, MGH_AIM_CON, MGH_PRE_SELF_CON, MGH_SELF_CON,
    MGH_PRE_CHARGE, MGH_CHARGE, MGH_READY, MGH_RELEASE,
    MGH_SELF_PRE_CHARGE, MGH_SELF_CHARGE, MGH_SELF_READY, MGH_SELF_RELEASE,
    MGH_PRE_WARD_CHARGE, MGH_WARD_CHARGE, MGH_PRE_WARD_LOOP, MGH_WARD_LOOP, MGH_PRE_READY,
    MGH_COUNT
};
#define MG_HAND_SLOT(h, k) (MG_SHARED_COUNT + (h) * MGH_COUNT + (k))
#define MG_TOTAL (MG_SHARED_COUNT + 2 * MGH_COUNT)

static const char *const kMagShared[MG_SHARED_COUNT] = {
    "dualmagic_idle", "mrh_and_mlh_equip", "mrh_and_mlh_unequip", "magic_sprintforward",
    "dmagpreaimcon", "dmagpreaimconcharge", "dmagaimconcharge", "dmagaimconloop", "dmagaimrelease",
    "dmagpreselfcon", "dmagpreselfconcharge", "dmagselfconcharge", "dmagselfconloop", "dmagselfrelease",
};
static const char *const kMagHand[2][MGH_COUNT][2] = {
    {
        {"mlh_idle", NULL}, {"mlh_equip", NULL}, {"mlh_unequip", NULL},
        {"magic_lhand_1stp_walk", "mag_walkforward"}, {"magic_lhand_1stp_run", "mag_runforward"},
        {"mlh_preaimedcon", NULL}, {"mlh_aimedconcentration", NULL},
        {"mlh_preselfcon", NULL}, {"mlh_selfconcentration", NULL},
        {"mlh_precharge", NULL}, {"mlh_chargeloop", NULL}, {"mlh_readyloop", NULL}, {"mlh_release", NULL},
        {"mlh_selfprecharge", NULL}, {"mlh_selfchargeloop", NULL}, {"mlh_selfreadyloop", NULL}, {"mlh_selfrelease", NULL},
        {"mlh_prewardcharge", NULL}, {"mlh_wardcharge", NULL}, {"mlh_prewardloop", NULL}, {"mlh_wardloop", NULL},
        {"mlh_preready", NULL},
    },
    {
        {"mrh_idle", NULL}, {"mrh_equip", NULL}, {"mrh_unequip", NULL},
        {"magic_rhand_1stp_walk", "mag_walkforward"}, {"magic_rhand_1stp_run", "mag_runforward"},
        {"mrh_preaimedcon", NULL}, {"mrh_aimedconcentration", NULL},
        {"mrh_preselfcon", NULL}, {"mrh_selfconcentration", NULL},
        {"mrh_precharge", NULL}, {"mrh_chargeloop", NULL}, {"mrh_readyloop", NULL}, {"mrh_release", NULL},
        {"mrh_selfprecharge", NULL}, {"mrh_selfchargeloop", NULL}, {"mrh_selfreadyloop", NULL}, {"mrh_selfrelease", NULL},
        {"mrh_prewardcharge", NULL}, {"mrh_wardcharge", NULL}, {"mrh_prewardloop", NULL}, {"mrh_wardloop", NULL},
        {NULL, NULL}, /* the right hand goes straight to MRh_ReadyLoop */
    },
};

typedef struct BMagicCache {
    u8 loaded;
    OskAnimClip clip[MG_TOTAL];
    void *mem[MG_TOTAL];
    u32 size[MG_TOTAL];
    u8 have[MG_TOTAL];
} BMagicCache;

typedef struct BStanceCache {
    u8 loaded;
    OskAnimClip clip[SC_COUNT];
    void *mem[SC_COUNT];
    u32 size[SC_COUNT];
    u8 have[SC_COUNT];
    f32 hit_t[SC_COUNT];
} BStanceCache;

#define BMAX_SKIN_CACHE 64
typedef struct BSkinCacheEntry {
    u64 src_key;
    u16 submesh_count;
    u32 entries;
    OskSkinSubmesh *subs;
    u16 *entry_skel;
    OskAnimMat34 *entry_inv;
} BSkinCacheEntry;

typedef struct BRig {
    int ok;
    OskAnimSkeleton skel;  /* the skeleton the body is posed and drawn on */
    OskAnimSkeleton base;  /* the one the clips were converted against (skel_mem); skel is base or extends / matches it */
    void *skel_mem;
    void *alt_mem;         /* skel's payload when it is not base (issue 4: beast tails, the female rig) */
    s16 tail[8];           /* TailBone01.. of skel, root first (procedural sway) */
    u32 tail_n;
    OskAnimClip clip[CL_COUNT];
    void *clip_mem[CL_COUNT];
    u32 clip_size[CL_COUNT];
    u8 have[CL_COUNT];
    f32 hit_t[CL_COUNT];
    BStanceCache stances[OSK_STANCE_COUNT];
    BMagicCache mag;
    BSkinCacheEntry skin_cache[BMAX_SKIN_CACHE];
    u32 skin_cache_n;
    u8 upper[BMAX_BONES], lower[BMAX_BONES];
    u8 arm_l[BMAX_BONES], arm_r[BMAX_BONES];
    int spine;
    int weapon_bone, shield_bone, sheath_bone, cam_bone, quiver_bone;
    int lmag_bone, rmag_bone;
    f32 walk_speed, run_speed, sneak_walk_speed, sneak_run_speed;
    BSkin skin[BMAX_MESH];
    u32 skin_count;
    OskAnimMat34 model[BMAX_BONES];
    f32 world[12];
    OskShadowRig shadow;
    int model_valid;
} BRig;

typedef struct BStatic {
    u64 key;
    OskResMesh res;
    f32 axis_tip[3]; /* blade tip in mesh space (largest bounds extent) */
    u32 scb;         /* issue 4: the scabbard's submeshes (osk_scabbard_mask): left on the sheath while drawn */
    int ok;
    u8 bounds_pending;
} BStatic;

static struct {
    int ok;
    OskBodyConfig cfg;
    BRig r3, r1;
    BStatic weapon, shield, quiver, arrow;
    u32 stance, weapon_anim;
    u32 action;
    f32 action_t;
    OskAnimPose *pa, *pb, *pc, *mag_last, *mag_snap;
    f32 tail_phase; /* 0..2 pi */
    f32 t_idle, t_loco, phase, t_air, t_land, air_grace, walk_w, run_w, sprint_w, air_w, land_w, act_w, sneak_w;
    /* spell hands: the magicbehavior graph phase of each hand (MP_*), its kind and dual flag, and seconds in it */
    u8 mp[2], mp_kind[2], mp_dual[2];
    f32 mp_t[2];
    int mag_node[2]; /* graph node (clip slot and phase) the drawn rig last posed for each hand, -1 none */
    f32 mag_xfade[2], mag_xfade_dur[2], mag_spine_xfade;
    u8 mag_last_valid, mag_was_dmag, mag_prev_fp;
    u32 last_action;
    u8 was_grounded, first_person, hidden, weapon_drawn;
    f32 actor_fade, eff_fade; /* 3rd-person close-camera visibility (0..1; default 1.0) */
    u8 wblood_on;    /* issue #4: the weapon drew blood wblood_t seconds ago (osk_body_weapon_blood) */
    f32 wblood_t;
    f32 hilt[3], tip[3];
    int blade_ok;
    OskBodyStats st;
    size_t tracked;
} B;

/* M1 magic: spell hands hide the drawn weapon (right) / shield (left) and drive per-hand magic poses & hand origins. */
static struct {
    u8 magic[2];
    OskBodyMagicHand hand[2];
    u8 ok[2];
    f32 pos[2][3];
    f32 xform[2][12];
} BH;

/* ------------------------------------------------------------------ loading */
static void *load_payload(u64 key, u32 *size_out) {
    OskPak *pak = NULL;
    const OskPakEntry *e = osk_assets_find(key, &pak);
    if (!e) return NULL;
    void *p = malloc(e->size + 16);
    if (!p) return NULL;
    if (osk_pak_read_sync(pak, e, 0, p, e->size) != (s64)e->size) { free(p); return NULL; }
    B.tracked += e->size;
    if (size_out) *size_out = e->size;
    return p;
}

static int find_bone(const OskAnimSkeleton *s, const char *name) { return osk_anim_skeleton_find(s, osk_anim_name_hash(name)); }

static f32 clip_speed(const OskAnimClip *c, const OskAnimSkeleton *s) {
    if (c->duration <= 0.f) return 0.f;
    f32 d[3] = {0, 0, 0}, yaw = 0.f;
    osk_anim_root_motion(c, s, 0.f, c->duration * 0.999f, 1, d, &yaw);
    return sqrtf(d[0] * d[0] + d[1] * d[1]) / (c->duration * 0.999f);
}

static void hit_event(void *user, const OskAnimEvent *ev, const char *text) {
    f32 *out = (f32 *)user;
    if (text && (!strcmp(text, "HitFrame") || !strcmp(text, "hitframe")) && *out < 0.f) *out = ev->time;
}

static int clip_load(BRig *r, int c, const char *path) {
    u32 size = 0;
    void *p = load_payload(osk_path_key(path), &size);
    if (!p) return 0;
    if (osk_anim_clip_bind(&r->clip[c], p, size) != OSK_OK || !osk_anim_clip_matches(&r->clip[c], &r->base, &r->base)) {
        B.tracked -= size;
        free(p);
        return 0;
    }
    r->clip_mem[c] = p;
    r->clip_size[c] = size;
    r->have[c] = 1;
    r->hit_t[c] = -1.f;
    osk_anim_events(&r->clip[c], 0.f, r->clip[c].duration, 0, hit_event, &r->hit_t[c]);
    return 1;
}
/* Preload a stance's clip set once into r->stances[stance] (cached for the session: zero ux0: I/O on stance switches). */
static void rig_stance_prewarm(BRig *r, u32 stance, const char *dir, const char *const names[SC_COUNT]) {
    if (!r->ok || stance >= OSK_STANCE_COUNT || r->stances[stance].loaded) return;
    BStanceCache *sc = &r->stances[stance];
    sc->loaded = 1;
    for (u32 k = 0; k < SC_COUNT; k++) {
        sc->hit_t[k] = -1.f;
        if (!names[k]) continue;
        char path[160];
        snprintf(path, sizeof path, "%s%s.hkx", dir, names[k]);
        u32 size = 0;
        void *p = load_payload(osk_path_key(path), &size);
        if (!p) continue;
        if (osk_anim_clip_bind(&sc->clip[k], p, size) != OSK_OK || !osk_anim_clip_matches(&sc->clip[k], &r->base, &r->base)) {
            B.tracked -= size;
            free(p);
            continue;
        }
        sc->mem[k] = p;
        sc->size[k] = size;
        sc->have[k] = 1;
        osk_anim_events(&sc->clip[k], 0.f, sc->clip[k].duration, 0, hit_event, &sc->hit_t[k]);
    }
}

/* Switch active stance clips from cache in ~1 us (zero disk I/O after first load / boot prewarm). */
static void rig_stance(BRig *r, u32 stance, const char *dir, const char *const names[SC_COUNT]) {
    if (!r->ok || stance >= OSK_STANCE_COUNT) return;
    if (!r->stances[stance].loaded) rig_stance_prewarm(r, stance, dir, names);
    const BStanceCache *sc = &r->stances[stance];
    for (u32 k = 0; k < SC_COUNT; k++) {
        const int c = kStanceSlot[k];
        if (c == CL_IDLE_ARMED && r->have[CL_IDLE] && !r->clip_mem[CL_IDLE]) continue;
        r->clip[c] = sc->clip[k];
        r->have[c] = sc->have[k];
        r->hit_t[c] = sc->hit_t[k];
    }
}

/* Lazy-load per-hand magic clips once into r->mag (cached for the session: zero I/O after first magic equip). */
static int mag_load_one(BRig *r, int slot, const char *dir, const char *name) {
    if (!name) return 0;
    char path[160];
    snprintf(path, sizeof path, "%s%s.hkx", dir, name);
    u32 size = 0;
    void *p = load_payload(osk_path_key(path), &size);
    if (!p) return 0;
    if (osk_anim_clip_bind(&r->mag.clip[slot], p, size) != OSK_OK || !osk_anim_clip_matches(&r->mag.clip[slot], &r->base, &r->base)) {
        B.tracked -= size;
        free(p);
        return 0;
    }
    r->mag.mem[slot] = p;
    r->mag.size[slot] = size;
    r->mag.have[slot] = 1;
    return 1;
}

static void rig_magic_ensure(BRig *r, const char *dir, int is_first_person) {
    if (!r->ok || r->mag.loaded) return;
    size_t before = B.tracked;
    r->mag.loaded = 1;
    u32 loaded = 0;
    for (int i = 0; i < MG_SHARED_COUNT; i++)
        loaded += (u32)mag_load_one(r, i, dir, kMagShared[i]);
    for (int h = 0; h < 2; h++) {
        for (int k = 0; k < MGH_COUNT; k++) {
            const int slot = MG_HAND_SLOT(h, k);
            /* 3rd person prefers full-body mag_walkforward/mag_runforward over 1st-person *_1stp_* clips */
            const char *a = kMagHand[h][k][0], *b = kMagHand[h][k][1];
            if (!is_first_person && b) { const char *tmp = a; a = b; b = tmp; }
            if (mag_load_one(r, slot, dir, a) || mag_load_one(r, slot, dir, b)) loaded++;
        }
    }
    if (B.tracked > before) osk_mem_track(OSK_MEM_ACTORS, (ptrdiff_t)(B.tracked - before));
    OSK_LOGI("body: loaded %u/%d %s magic clips", loaded, MG_TOTAL, is_first_person ? "1st-person" : "3rd-person");
}

/* Bone indices and the upper / lower body and left / right arm masks of r->skel. */
static void rig_bones(BRig *r) {
    r->weapon_bone = find_bone(&r->skel, "WEAPON");
    r->shield_bone = find_bone(&r->skel, "SHIELD");
    r->sheath_bone = find_bone(&r->skel, "WeaponSword");
    r->cam_bone = find_bone(&r->skel, "Camera1st [Cam1]");
    r->quiver_bone = find_bone(&r->skel, "QUIVER");
    r->lmag_bone = find_bone(&r->skel, "NPC L MagicNode [LMag]");
    r->rmag_bone = find_bone(&r->skel, "NPC R MagicNode [RMag]");
    /* upper body = descendants of the first spine bone (parents are stored before children) */
    int spine = find_bone(&r->skel, "NPC Spine [Spn0]");
    int lclv = find_bone(&r->skel, "NPC L Clavicle [LClv]");
    int rclv = find_bone(&r->skel, "NPC R Clavicle [RClv]");
    int lpld = find_bone(&r->skel, "NPC L Pauldron");
    int rpld = find_bone(&r->skel, "NPC R Pauldron");
    for (u32 b = 0; b < r->skel.bone_count; b++) {
        int p = r->skel.parent[b];
        r->upper[b] = (u8)((int)b == spine || (p >= 0 && r->upper[p]));
        r->lower[b] = !r->upper[b];
        r->arm_l[b] = (u8)((int)b == lclv || (int)b == lpld || (p >= 0 && r->arm_l[p]));
        r->arm_r[b] = (u8)((int)b == rclv || (int)b == rpld || (p >= 0 && r->arm_r[p]));
    }
    r->spine = spine;
    r->tail_n = 0;
    for (u32 i = 1; i <= 8; i++) {
        char nm[16];
        snprintf(nm, sizeof nm, "TailBone%02u", i);
        int b = find_bone(&r->skel, nm);
        if (b < 0) break;
        r->tail[r->tail_n++] = (s16)b;
    }
}

static int rig_load(BRig *r, const char *skeleton, const char *const clips[][3]) {
    memset(r, 0, sizeof *r);
    r->weapon_bone = r->shield_bone = r->sheath_bone = r->cam_bone = r->lmag_bone = r->rmag_bone = -1;
    u32 size = 0;
    u64 skel_key = osk_path_key(skeleton);
    r->skel_mem = load_payload(skel_key, &size);
    if (!r->skel_mem || osk_anim_skeleton_bind(&r->skel, r->skel_mem, size, skel_key) != OSK_OK || r->skel.bone_count > BMAX_BONES) {
        OSK_LOGW("body: skeleton %s missing/invalid", skeleton);
        free(r->skel_mem);
        r->skel_mem = NULL;
        return 0;
    }
    r->base = r->skel;
    for (int c = 0; c < CL_COUNT; c++) {
        r->hit_t[c] = -1.f;
        for (int k = 0; k < 3 && clips[c][k]; k++) {
            if (clip_load(r, c, clips[c][k])) break;
        }
    }
    if (!r->have[CL_IDLE] && r->have[CL_IDLE_ARMED]) { /* 1st person: armed idle doubles as idle */
        r->clip[CL_IDLE] = r->clip[CL_IDLE_ARMED];
        r->have[CL_IDLE] = 1;
    }
    if (!r->have[CL_IDLE]) { OSK_LOGW("body: no idle clip for %s", skeleton); return 0; }
    /* Move initial stance 0 clip buffers into r->stances[0] so rig_stance switches never free/reload them. */
    r->stances[0].loaded = 1;
    for (u32 k = 0; k < SC_COUNT; k++) {
        const int c = kStanceSlot[k];
        r->stances[0].clip[k] = r->clip[c];
        r->stances[0].mem[k] = r->clip_mem[c];
        r->stances[0].size[k] = r->clip_size[c];
        r->stances[0].have[k] = r->have[c];
        r->stances[0].hit_t[k] = r->hit_t[c];
        r->clip_mem[c] = NULL;
        r->clip_size[c] = 0;
    }
    rig_bones(r);
    r->walk_speed = r->have[CL_WALK] ? clip_speed(&r->clip[CL_WALK], &r->base) : 0.f;
    r->run_speed = r->have[CL_RUN] ? clip_speed(&r->clip[CL_RUN], &r->base) : 0.f;
    if (r->walk_speed < 10.f) r->walk_speed = 82.5f; /* male mt_walkforward root motion (docs/anim) */
    if (r->run_speed < r->walk_speed * 1.2f) r->run_speed = 351.f;
    r->sneak_walk_speed = r->have[CL_SNEAK_WALK] ? clip_speed(&r->clip[CL_SNEAK_WALK], &r->skel) : 0.f;
    r->sneak_run_speed = r->have[CL_SNEAK_RUN] ? clip_speed(&r->clip[CL_SNEAK_RUN], &r->skel) : 0.f;
    if (r->sneak_walk_speed < 10.f) r->sneak_walk_speed = r->walk_speed * 0.5f;
    if (r->sneak_run_speed < r->sneak_walk_speed * 1.2f) r->sneak_run_speed = r->sneak_walk_speed * 2.5f;
    u32 n = 0;
    for (int c = 0; c < CL_COUNT; c++) n += r->have[c];
    r->ok = 1;
    OSK_LOGI("body: %s: %u bones, %u/%d clips, walk %.0f run %.0f u/s, sneak %.0f / %.0f u/s, weapon bone %d shield %d cam %d",
             skeleton, r->skel.bone_count, n, CL_COUNT, (double)r->walk_speed, (double)r->run_speed,
             (double)r->sneak_walk_speed, (double)r->sneak_run_speed, r->weapon_bone, r->shield_bone,
             r->cam_bone);
    return (int)n;
}

/* T-CHARGEN: meshes built on the CPU (osk_res_mesh_from_memory, synthetic key) read their skin palette from the
 * original pak entry they were made from. */
#define BMAX_ALIAS 32
static struct { u64 key, src; } g_alias[BMAX_ALIAS];

void osk_body_alias_mesh(u64 key, u64 src_key) {
    int free_i = -1;
    for (int i = 0; i < BMAX_ALIAS; i++) {
        if (g_alias[i].key == key) { g_alias[i].src = src_key; if (!src_key) g_alias[i].key = 0; return; }
        if (!g_alias[i].key && free_i < 0) free_i = i;
    }
    if (src_key && free_i >= 0) g_alias[free_i].key = key, g_alias[free_i].src = src_key;
}

static u64 alias_src(u64 key) {
    for (int i = 0; i < BMAX_ALIAS; i++)
        if (g_alias[i].key == key) return g_alias[i].src;
    return key;
}

static const BSkinCacheEntry *skin_cache_find(const BRig *r, u64 src_key) {
    if (!r || !r->ok || !src_key) return NULL;
    for (u32 i = 0; i < r->skin_cache_n; i++)
        if (r->skin_cache[i].src_key == src_key) return &r->skin_cache[i];
    return NULL;
}

static const BSkinCacheEntry *skin_cache_insert(BRig *r, u64 src_key, const OskMeshHeader *h, u32 base, const u8 *raw, u32 n) {
    if (!r || !r->ok || !raw || n < sizeof(OskSkinHeader)) return NULL;
    const BSkinCacheEntry *ex = skin_cache_find(r, src_key);
    if (ex) return ex;
    const OskSkinHeader *sh = (const OskSkinHeader *)raw;
    int ok = sh->magic == OSK_SKIN_MAGIC && sh->submesh_count == h->submesh_count && sh->bone_name_offset >= base &&
             sh->inv_bind_offset >= base && sh->palette_offset >= base && sh->palette_index_offset >= base &&
             sh->palette_index_offset - base + 2u * sh->palette_index_count <= n &&
             sh->palette_offset - base + 12u * sh->submesh_count <= n && sh->inv_bind_offset - base + 48u * sh->bone_count <= n &&
             sh->bone_name_offset - base + 4u * sh->bone_count <= n;
    BSkinCacheEntry tmp = {0};
    if (ok) {
        tmp.src_key = src_key;
        tmp.submesh_count = sh->submesh_count;
        tmp.entries = sh->palette_index_count;
        tmp.subs = (OskSkinSubmesh *)malloc(sizeof(OskSkinSubmesh) * tmp.submesh_count);
        tmp.entry_skel = (u16 *)malloc(2u * tmp.entries + 2);
        tmp.entry_inv = (OskAnimMat34 *)malloc(sizeof(OskAnimMat34) * tmp.entries + 4);
        ok = tmp.subs && tmp.entry_skel && tmp.entry_inv;
    }
    if (ok) {
        memcpy(tmp.subs, raw + (sh->palette_offset - base), sizeof(OskSkinSubmesh) * tmp.submesh_count);
        const u16 *mesh_bone = (const u16 *)(raw + (sh->palette_index_offset - base));
        const u32 *name_off = (const u32 *)(raw + (sh->bone_name_offset - base));
        const f32 *inv = (const f32 *)(raw + (sh->inv_bind_offset - base));
        u16 root = r->skel.hdr->root_bone < r->skel.bone_count ? r->skel.hdr->root_bone : 0;
        for (u32 j = 0; j < tmp.entries; j++) {
            u32 b = mesh_bone[j];
            u16 bone = root;
            if (b < sh->bone_count && name_off[b] >= base && name_off[b] - base < n) {
                int k = osk_anim_skeleton_find(&r->skel, osk_anim_name_hash((const char *)(raw + (name_off[b] - base))));
                if (k >= 0) bone = (u16)k;
            }
            tmp.entry_skel[j] = bone;
            memcpy(tmp.entry_inv[j], b < sh->bone_count ? inv + b * 12 : inv, sizeof(OskAnimMat34));
        }
        B.tracked += tmp.entries * (2 + sizeof(OskAnimMat34)) + sizeof(OskSkinSubmesh) * tmp.submesh_count;
    }
    if (!ok) {
        free(tmp.subs); free(tmp.entry_skel); free(tmp.entry_inv);
        return NULL;
    }
    if (r->skin_cache_n < BMAX_SKIN_CACHE) {
        r->skin_cache[r->skin_cache_n] = tmp;
        return &r->skin_cache[r->skin_cache_n++];
    }
    /* Cache full: evict oldest slot 0 */
    BSkinCacheEntry *ev = &r->skin_cache[0];
    B.tracked -= ev->entries * (2 + sizeof(OskAnimMat34)) + sizeof(OskSkinSubmesh) * ev->submesh_count;
    free(ev->subs); free(ev->entry_skel); free(ev->entry_inv);
    memmove(&r->skin_cache[0], &r->skin_cache[1], sizeof(BSkinCacheEntry) * (BMAX_SKIN_CACHE - 1));
    r->skin_cache[BMAX_SKIN_CACHE - 1] = tmp;
    return &r->skin_cache[BMAX_SKIN_CACHE - 1];
}

static const BSkinCacheEntry *skin_cache_get(BRig *r, u64 src_key) {
    const BSkinCacheEntry *hit = skin_cache_find(r, src_key);
    if (hit || !r || !r->ok || !src_key) return hit;
    OskPak *pak = NULL;
    const OskPakEntry *e = osk_assets_find(src_key, &pak);
    OskMeshHeader h;
    if (!e || e->size < sizeof h || osk_pak_read_sync(pak, e, 0, &h, sizeof h) != (s64)sizeof h) return NULL;
    if (h.magic != OSK_MESH_MAGIC || !(h.flags & OSK_MESH_F_SKINNED) || h.vertex_format != OSK_VF_SKINNED ||
        h.reserved[0] == 0 || h.reserved[0] >= e->size)
        return NULL;
    u32 base = h.reserved[0], n = e->size - base;
    u8 *raw = (u8 *)malloc(n);
    if (!raw || osk_pak_read_sync(pak, e, base, raw, n) != (s64)n) { free(raw); return NULL; }
    const BSkinCacheEntry *ce = skin_cache_insert(r, src_key, &h, base, raw, n);
    free(raw);
    return ce;
}

typedef struct BSkinAsyncReq {
    u32 gen;
    u8 is_r1;
    u64 src_key;
    OskStreamId sid;
    u8 *buf;
    struct BSkinAsyncReq *next;
} BSkinAsyncReq;
static u32 s_skin_gen = 1u;
static BSkinAsyncReq *s_skin_reqs;

static void skin_async_cancel_all(void) {
    s_skin_gen++;
    while (s_skin_reqs) {
        BSkinAsyncReq *req = s_skin_reqs;
        s_skin_reqs = req->next;
        req->next = NULL;
        if (req->sid && osk_stream_cancel(req->sid) == 1) {
            free(req->buf);
            free(req);
        }
        /* else callback will run with OSK_STREAM_CANCELLED and free req->buf + req */
    }
}

static void on_skin_stream(void *user, OskStreamId id, OskResult result, void *dst, u32 size) {
    (void)id;
    BSkinAsyncReq *req = (BSkinAsyncReq *)user;
    if (req->gen == s_skin_gen) {
        /* Unlink from active list */
        BSkinAsyncReq **pp = &s_skin_reqs;
        while (*pp && *pp != req) pp = &(*pp)->next;
        if (*pp == req) *pp = req->next;
        if (result == OSK_OK && dst && size >= sizeof(OskMeshHeader)) {
            const OskMeshHeader *h = (const OskMeshHeader *)dst;
            if (h->magic == OSK_MESH_MAGIC && (h->flags & OSK_MESH_F_SKINNED) && h->vertex_format == OSK_VF_SKINNED &&
                h->reserved[0] > 0 && h->reserved[0] < size) {
                BRig *r = req->is_r1 ? &B.r1 : &B.r3;
                if (r->ok) {
                    size_t before = B.tracked;
                    (void)skin_cache_insert(r, req->src_key, h, h->reserved[0], (const u8 *)dst + h->reserved[0],
                                            size - h->reserved[0]);
                    if (B.tracked != before) osk_mem_track(OSK_MEM_ACTORS, (ptrdiff_t)B.tracked - (ptrdiff_t)before);
                }
            }
        }
    }
    free(dst);
    free(req);
}

static int skin_async_start(BRig *r, u64 src_key) {
    if (!r || !r->ok || !src_key || !osk_stream_initialized()) return 0;
    const u8 is_r1 = (r == &B.r1) ? 1u : 0u;
    for (BSkinAsyncReq *q = s_skin_reqs; q; q = q->next)
        if (q->is_r1 == is_r1 && q->src_key == src_key) return 1; /* already in flight */
    OskPak *pak = NULL;
    const OskPakEntry *e = osk_assets_find(src_key, &pak);
    if (!e || e->size < sizeof(OskMeshHeader) || (e->flags & OSK_PAK_F_LZ4)) return 0;
    u8 *buf = (u8 *)malloc(e->size);
    BSkinAsyncReq *req = (BSkinAsyncReq *)malloc(sizeof *req);
    if (!buf || !req) { free(buf); free(req); return 0; }
    req->gen = s_skin_gen;
    req->is_r1 = is_r1;
    req->src_key = src_key;
    req->buf = buf;
    req->sid = osk_stream_request_entry(pak, e, 0, buf, e->size, 0x7ffffe00u, on_skin_stream, req);
    if (!req->sid) { free(buf); free(req); return 0; }
    req->next = s_skin_reqs;
    s_skin_reqs = req;
    return 1;
}

static int skin_populate_from_cache(BSkin *s, const BSkinCacheEntry *ce) {
    s->submesh_count = ce->submesh_count;
    s->entries = ce->entries;
    s->subs = (OskSkinSubmesh *)malloc(sizeof(OskSkinSubmesh) * s->submesh_count);
    s->entry_skel = (u16 *)malloc(2u * s->entries + 2);
    s->entry_inv = (OskAnimMat34 *)malloc(sizeof(OskAnimMat34) * s->entries + 4);
    if (!s->subs || !s->entry_skel || !s->entry_inv) {
        free(s->subs); free(s->entry_skel); free(s->entry_inv);
        s->subs = NULL; s->entry_skel = NULL; s->entry_inv = NULL;
        s->submesh_count = 0; s->entries = 0;
        return 0;
    }
    memcpy(s->subs, ce->subs, sizeof(OskSkinSubmesh) * s->submesh_count);
    memcpy(s->entry_skel, ce->entry_skel, 2u * s->entries);
    memcpy(s->entry_inv, ce->entry_inv, sizeof(OskAnimMat34) * s->entries);
    B.tracked += s->entries * (2 + sizeof(OskAnimMat34)) + sizeof(OskSkinSubmesh) * s->submesh_count;
    s->skin_pending = 0;
    return 1;
}

static int skin_load_key(BRig *r, BSkin *s, u64 key) {
    memset(s, 0, sizeof *s);
    s->key = key;
    s->src_key = alias_src(key);
    const BSkinCacheEntry *ce = skin_cache_find(r, s->src_key);
    if (!ce) {
        /* When streaming is active (in-game play), load uncached armor skin headers asynchronously so equipping
         * newly looted armor never stalls the game thread on ux0: memory card reads. */
        if (B.ok && osk_stream_initialized() && skin_async_start(r, s->src_key)) {
            s->skin_pending = 1;
            s->res = osk_res_mesh_acquire(s->key, 1e6f);
            return 1;
        }
        ce = skin_cache_get(r, s->src_key);
    }
    if (!ce || !skin_populate_from_cache(s, ce)) {
        memset(s, 0, sizeof *s);
        return 0;
    }
    s->res = osk_res_mesh_acquire(s->key, 1e6f);
    return 1;
}

static int skin_load(BRig *r, BSkin *s, const char *path) {
    return skin_load_key(r, s, osk_path_key(path));
}

static void rig_meshes(BRig *r, const char *const *list) {
    for (u32 i = 0; list && list[i] && r->skin_count < BMAX_MESH; i++) {
        if (skin_load(r, &r->skin[r->skin_count], list[i])) r->skin_count++;
        else OSK_LOGW("body: skinned mesh %s missing or not skinned", list[i]);
    }
}

static void skin_cache_clear(BRig *r) {
    for (u32 i = 0; i < r->skin_cache_n; i++) {
        BSkinCacheEntry *ce = &r->skin_cache[i];
        B.tracked -= ce->entries * (2 + sizeof(OskAnimMat34)) + sizeof(OskSkinSubmesh) * ce->submesh_count;
        free(ce->subs); free(ce->entry_skel); free(ce->entry_inv);
    }
    memset(r->skin_cache, 0, sizeof r->skin_cache);
    r->skin_cache_n = 0;
}

/* Issue 4: the skeleton the body is drawn on, by path key (0 = the one the clips were made for). Beast races have
 * TailBone01..05 appended (skeletonbeast(_female).hkx, OSK_SKEL_F_EXTENDS): on the human rig the tail's bones were
 * missing, so its vertices hung on the root bone (on the ground, left behind in a jump). A skeleton the clips cannot
 * play on is refused (returns 0, the rig is unchanged). Load time only (synchronous read). */
static int rig_use_skeleton(BRig *r, u64 key) {
    if (!r->ok) return 0;
    if (!key) key = r->base.key;
    if (r->skel.key == key) return 1;
    OskAnimSkeleton s;
    void *mem = NULL;
    if (key == r->base.key) {
        s = r->base;
    } else {
        u32 size = 0;
        mem = load_payload(key, &size);
        int ok = mem && osk_anim_skeleton_bind(&s, mem, size, key) == OSK_OK && s.bone_count <= BMAX_BONES &&
                 r->have[CL_IDLE] && osk_anim_clip_matches(&r->clip[CL_IDLE], &r->base, &s);
        if (!ok) {
            if (mem) B.tracked -= size;
            free(mem);
            return 0;
        }
    }
    if (r->alt_mem) {
        OskPak *pak = NULL;
        const OskPakEntry *e = osk_assets_find(r->skel.key, &pak);
        if (e) B.tracked -= e->size;
        free(r->alt_mem);
    }
    r->alt_mem = mem;
    r->skel = s;
    rig_bones(r);
    memset(&r->shadow, 0, sizeof r->shadow);
    r->model_valid = 0;
    /* the skins' bones by name again (a bone the old skeleton lacked was bound to the root) */
    skin_async_cancel_all();
    skin_cache_clear(r);
    for (u32 i = 0; i < r->skin_count; i++) {
        BSkin *sk = &r->skin[i];
        if (sk->skin_pending) continue;
        const BSkinCacheEntry *ce = skin_cache_get(r, alias_src(sk->key));
        if (ce && ce->entries == sk->entries) memcpy(sk->entry_skel, ce->entry_skel, 2u * sk->entries);
    }
    OSK_LOGI("body: drawn on %u bones (%016llx), %u tail bones", r->skel.bone_count, (unsigned long long)key, r->tail_n);
    return 1;
}

static void static_resolve_bounds(BStatic *s) {
    if (!s->ok || !s->bounds_pending || !s->res) return;
    f32 bmin[3], bmax[3];
    if (!osk_res_mesh_bounds(s->res, bmin, bmax)) return;
    int ax = 0;
    f32 best = 0.f;
    for (int i = 0; i < 3; i++) {
        f32 ext = fabsf(bmax[i]) > fabsf(bmin[i]) ? bmax[i] : bmin[i];
        if (fabsf(ext) > fabsf(best)) { best = ext; ax = i; }
    }
    s->axis_tip[0] = s->axis_tip[1] = s->axis_tip[2] = 0.f;
    s->axis_tip[ax] = best;
    s->bounds_pending = 0;
}

static void static_load_key(BStatic *s, u64 key, const char *path) {
    memset(s, 0, sizeof *s);
    if (!key) return;
    if (!osk_assets_find(key, NULL)) {
        OSK_LOGW("body: static mesh %s missing", path ? path : "(by key)");
        return;
    }
    /* Zero synchronous disk I/O on weapon/shield equip: resolve exact axis_tip lazily from resident mesh bounds. */
    s->axis_tip[1] = 64.f;
    s->res = osk_res_mesh_acquire(key, 1e6f);
    s->scb = osk_scabbard_mask(key);
    s->ok = 1;
    s->bounds_pending = 1;
    s->key = key;
    static_resolve_bounds(s);
}

static void static_load(BStatic *s, const char *path) {
    if (!path || !*path) { memset(s, 0, sizeof *s); return; }
    static_load_key(s, osk_path_key(path), path);
}

void osk_body_default_config(OskBodyConfig *cfg) {
    memset(cfg, 0, sizeof *cfg);
    cfg->data_root = "";
    cfg->weapon_mesh = "meshes/weapons/iron/longsword.nif";
    cfg->shield_mesh = "meshes/armor/iron/shield.nif";
    cfg->mount_paks = 1;
}

static void mount(const char *root, const char *name) {
    char path[512];
    snprintf(path, sizeof path, "%s%s", root ? root : "", name);
    if (osk_pak_mount(path)) OSK_LOGI("body: mounted %s", path);
}

OskResult osk_body_init(const OskBodyConfig *cfg) {
    memset(&B, 0, sizeof B);
    B.cfg = *cfg;
    B.actor_fade = B.eff_fade = 1.0f;
    if (cfg->mount_paks) {
        mount(cfg->data_root, "player_anims.osk"); /* 1st-person skeleton + clips (G1) */
        mount(cfg->data_root, "player_moves.osk"); /* ... of fighting with other than a one-handed weapon */
        mount(cfg->data_root, "arrows.osk");       /* arrows in flight */
        mount(cfg->data_root, "player_skin.osk");  /* 1st-person arm meshes + player armour (G1) */
        if (!osk_assets_find(osk_path_key("meshes/actors/character/character assets/skeleton.hkx"), NULL))
            mount(cfg->data_root, "anims.osk");
    }
    B.pa = (OskAnimPose *)calloc(5, sizeof(OskAnimPose));
    if (!B.pa) return OSK_ERR_NOMEM;
    B.pb = B.pa + 1;
    B.pc = B.pa + 2;
    B.mag_last = B.pa + 3;
    B.mag_snap = B.pa + 4;
    B.tracked += sizeof(OskAnimPose) * 5;
    B.st.clips3 = (u32)rig_load(&B.r3, "meshes/actors/character/character assets/skeleton.hkx", kClips3);
    B.st.clips1 = (u32)rig_load(&B.r1, "meshes/actors/character/_1stperson/characterassets/skeletonfirst.hkx", kClips1);
    B.st.ok3 = (u32)B.r3.ok;
    B.st.ok1 = (u32)B.r1.ok;
    if (B.r3.ok) {
        rig_meshes(&B.r3, cfg->meshes_3rd ? cfg->meshes_3rd : kMeshes3);
        /* Prewarm ALL weapon stances + magic clips + early-game armor skin headers behind boot splash -> zero 75-150ms equip hitches! */
        for (u32 st = 1; st < OSK_STANCE_COUNT; st++)
            rig_stance_prewarm(&B.r3, st, kDir3, kStance3[st]);
        rig_magic_ensure(&B.r3, kDir3, 0);
        static const char *const kPre3[] = {
            "meshes/clothes/prisoner/prisonerclothes_1.nif", "meshes/clothes/prisoner/prisonershoes_1.nif",
            "meshes/clothes/prisoner/prisonercuffs_1.nif", "meshes/actors/character/character assets/malebody_1.nif",
            "meshes/actors/character/character assets/malehands_1.nif", "meshes/actors/character/character assets/malefeet_1.nif",
            "meshes/armor/imperial/m/cuirasslight_1.nif", "meshes/armor/imperial/m/bootslight_1.nif",
            "meshes/armor/imperial/m/bracerslight_1.nif", "meshes/armor/imperial/m/helmetlight_1.nif",
            "meshes/armor/stormcloaks/cuirassm_1.nif", "meshes/armor/stormcloaks/bootsm_1.nif",
            "meshes/armor/stormcloaks/gauntletsm_1.nif", "meshes/armor/stormcloaks/helmetm_1.nif",
            "meshes/armor/iron/male/cuirass_1.nif", "meshes/armor/iron/male/boots_1.nif",
            "meshes/armor/iron/male/gauntlets_1.nif", "meshes/armor/iron/male/helmet_1.nif",
            "meshes/clothes/mageapprentice/m/robes_1.nif", "meshes/clothes/mageapprentice/m/hood_1.nif",
            NULL};
        for (u32 i = 0; kPre3[i]; i++) (void)skin_cache_get(&B.r3, osk_path_key(kPre3[i]));
    }
    if (B.r1.ok) {
        rig_meshes(&B.r1, cfg->meshes_1st ? cfg->meshes_1st : kMeshes1);
        for (u32 st = 1; st < OSK_STANCE_COUNT; st++)
            rig_stance_prewarm(&B.r1, st, kDir1, kStance1[st]);
        rig_magic_ensure(&B.r1, kDir1, 1);
        static const char *const kPre1[] = {
            "meshes/clothes/prisoner/1stpersonprisonerclothes_1.nif", "meshes/clothes/prisoner/prisonercuffs_1.nif",
            "meshes/actors/character/character assets/1stpersonmalebody_1.nif",
            "meshes/actors/character/character assets/1stpersonmalehands_1.nif",
            "meshes/armor/imperial/m/1stpersoncuirasslight_1.nif", "meshes/armor/imperial/m/1stpersonbracerslight_1.nif",
            "meshes/armor/stormcloaks/1stpersoncuirassm_1.nif", "meshes/armor/stormcloaks/1stpersongauntletsm_1.nif",
            "meshes/armor/iron/male/1stpersoncuirass_1.nif", "meshes/armor/iron/male/1stpersongauntlets_1.nif",
            "meshes/clothes/mageapprentice/m/1stpersonrobes_1.nif", NULL};
        for (u32 i = 0; kPre1[i]; i++) (void)skin_cache_get(&B.r1, osk_path_key(kPre1[i]));
    }
    static_load(&B.weapon, cfg->weapon_mesh);
    static_load(&B.shield, cfg->shield_mesh);
    osk_mem_track(OSK_MEM_ACTORS, (ptrdiff_t)B.tracked);
    /* Prewarm 1P+3P magic clips after initial mem_track (rig_magic_ensure tracks its own delta): removes the ~507 ms
     * synchronous I/O freeze on the first spell equip in gameplay (112 clips from player_anims.osk / anims.osk). */
    if (B.r1.ok) rig_magic_ensure(&B.r1, kDir1, 1);
    if (B.r3.ok) rig_magic_ensure(&B.r3, kDir3, 0);
    B.ok = B.r3.ok || B.r1.ok;
    B.last_action = OSK_BODY_ACT_COUNT;
    B.mag_node[0] = B.mag_node[1] = -1;
    B.mag_xfade[0] = B.mag_xfade[1] = B.mag_spine_xfade = 1.f;
    B.mag_last_valid = B.mag_was_dmag = 0;
    OSK_LOGI("body: 3rd %s (%u meshes), 1st %s (%u meshes), weapon %s, shield %s, %u KB", B.r3.ok ? "ok" : "missing",
             B.r3.skin_count, B.r1.ok ? "ok" : "missing", B.r1.skin_count, B.weapon.ok ? "ok" : "missing",
             B.shield.ok ? "ok" : "missing", (unsigned)(B.tracked >> 10));
    return OSK_OK;
}

static void rig_free(BRig *r) {
    for (u32 i = 0; i < r->skin_count; i++) {
        if (r->skin[i].res) osk_res_release(r->skin[i].res);
        free(r->skin[i].subs); free(r->skin[i].entry_skel); free(r->skin[i].entry_inv);
    }
    for (int c = 0; c < CL_COUNT; c++) free(r->clip_mem[c]);
    for (u32 st = 0; st < OSK_STANCE_COUNT; st++)
        for (u32 k = 0; k < SC_COUNT; k++) free(r->stances[st].mem[k]);
    for (int k = 0; k < MG_TOTAL; k++) free(r->mag.mem[k]);
    for (u32 i = 0; i < r->skin_cache_n; i++) {
        free(r->skin_cache[i].subs); free(r->skin_cache[i].entry_skel); free(r->skin_cache[i].entry_inv);
    }
    free(r->skel_mem);
    free(r->alt_mem);
}

void osk_body_shutdown(void) {
    skin_async_cancel_all();
    rig_free(&B.r3);
    rig_free(&B.r1);
    if (B.weapon.res) osk_res_release(B.weapon.res);
    if (B.shield.res) osk_res_release(B.shield.res);
    if (B.quiver.res) osk_res_release(B.quiver.res);
    if (B.arrow.res) osk_res_release(B.arrow.res);
    free(B.pa);
    if (B.tracked) osk_mem_track(OSK_MEM_ACTORS, -(ptrdiff_t)B.tracked);
    memset(&B, 0, sizeof B);
    memset(&BH, 0, sizeof BH);
}

/* ------------------------------------------------------------------ equipment (I1) */
static void skin_free(BSkin *s) {
    if (s->res) osk_res_release(s->res);
    B.tracked -= s->entries * (2 + sizeof(OskAnimMat34)) + sizeof(OskSkinSubmesh) * s->submesh_count;
    free(s->subs); free(s->entry_skel); free(s->entry_inv);
    memset(s, 0, sizeof *s);
}

/* Keeps skins already in `keys`, frees the others, loads the missing ones (order = keys order). Returns loaded. */
static u32 rig_set(BRig *r, const u64 *keys, u32 n) {
    if (!r->ok) return 0;
    BSkin old[BMAX_MESH];
    u32 nold = r->skin_count;
    memcpy(old, r->skin, sizeof(BSkin) * nold);
    u8 kept[BMAX_MESH] = {0};
    r->skin_count = 0;
    u32 loaded = 0;
    for (u32 i = 0; i < n && r->skin_count < BMAX_MESH; i++) {
        if (!keys[i]) continue;
        int dup = 0;
        for (u32 k = 0; k < r->skin_count; k++) dup |= r->skin[k].key == keys[i];
        if (dup) continue;
        int found = -1;
        for (u32 k = 0; k < nold && found < 0; k++)
            if (!kept[k] && old[k].key == keys[i]) found = (int)k;
        if (found >= 0) {
            kept[found] = 1;
            r->skin[r->skin_count++] = old[found];
        } else if (skin_load_key(r, &r->skin[r->skin_count], keys[i])) {
            r->skin_count++;
            loaded++;
        } else {
            OSK_LOGW("body: equipment mesh %016llx missing or not skinned", (unsigned long long)keys[i]);
        }
    }
    for (u32 k = 0; k < nold; k++)
        if (!kept[k]) skin_free(&old[k]);
    return loaded;
}

void osk_body_set_equipment(const OskBodyEquip *e) {
    if (!B.ok || !e) return;
    size_t before = B.tracked;
    const u64 was_skel = B.r3.skel.key;
    int skel_ok = 0; /* issue 4: the race's / sex's skeleton (beast tails), the first the clips play on */
    for (u32 i = 0; i < 3 && e->skeletons_3rd[i] && !skel_ok; i++) skel_ok = rig_use_skeleton(&B.r3, e->skeletons_3rd[i]);
    if (!skel_ok) rig_use_skeleton(&B.r3, 0);
    const int reskel = B.r3.skel.key != was_skel;
    u32 l3 = rig_set(&B.r3, e->meshes_3rd, e->count_3rd < BMAX_MESH ? e->count_3rd : BMAX_MESH);
    u32 l1 = rig_set(&B.r1, e->meshes_1st, e->count_1st < BMAX_MESH ? e->count_1st : BMAX_MESH);
    if (B.weapon.key != e->weapon_key) {
        B.wblood_on = 0; /* issue #4: another weapon, clean */
        if (B.weapon.res) osk_res_release(B.weapon.res);
        static_load_key(&B.weapon, e->weapon_key, NULL);
    }
    if (B.shield.key != e->shield_key) {
        if (B.shield.res) osk_res_release(B.shield.res);
        static_load_key(&B.shield, e->shield_key, NULL);
    }
    if (B.quiver.key != e->quiver_key) {
        if (B.quiver.res) osk_res_release(B.quiver.res);
        static_load_key(&B.quiver, e->quiver_key, NULL);
    }
    if (B.arrow.key != e->arrow_key) {
        if (B.arrow.res) osk_res_release(B.arrow.res);
        static_load_key(&B.arrow, e->arrow_key, NULL);
    }
    const u32 stance = osk_body_stance_of(e->weapon_anim, e->weapon_key != 0 || e->weapon_anim);
    if (stance != B.stance) {
        B.stance = stance;
        rig_stance(&B.r3, stance, kDir3, kStance3[stance]);
        rig_stance(&B.r1, stance, kDir1, kStance1[stance]);
    }
    if (e->weapon_anim != B.weapon_anim || reskel) { /* where it hangs when put away */
        static const char *const kSheath[10] = {"WeaponSword", "WeaponSword", "WeaponDagger", "WeaponAxe", "WeaponMace", "WeaponBack", "WeaponBack", "WeaponBow", "WeaponSword", "WeaponBow"};
        B.weapon_anim = e->weapon_anim;
        const char *nm = kSheath[e->weapon_anim < 10 ? e->weapon_anim : 1];
        B.r3.sheath_bone = find_bone(&B.r3.skel, nm);
        B.r1.sheath_bone = find_bone(&B.r1.skel, nm);
    }
    B.blade_ok = 0;
    osk_mem_track(OSK_MEM_ACTORS, (ptrdiff_t)B.tracked - (ptrdiff_t)before);
    OSK_LOGI("body: equipment 3rd %u meshes (%u new), 1st %u (%u new), weapon %s, shield %s", B.r3.skin_count, l3,
             B.r1.skin_count, l1, B.weapon.ok ? "yes" : "none", B.shield.ok ? "yes" : "none");
}

/* ------------------------------------------------------------------ timing API */
f32 osk_body_action_duration(u32 a) {
    static const f32 kFallback[OSK_BODY_ACT_COUNT] = {0.f, 0.9f, 0.9f, 1.5f, 1.f, 0.6f, 1.0f, 1.0f, 1.0f, 2.5f, 1.6667f, 1.f, 0.8f};
    if (a >= OSK_BODY_ACT_COUNT || a == OSK_BODY_ACT_NONE) return 0.f;
    if ((a == OSK_BODY_ACT_EQUIP || a == OSK_BODY_ACT_UNEQUIP) && (BH.magic[0] || BH.magic[1]) &&
        (BH.magic[1] || !B.weapon.ok)) {
        const BRig *r = B.r1.ok && B.r1.mag.loaded ? &B.r1 : (B.r3.ok && B.r3.mag.loaded ? &B.r3 : NULL);
        if (r) {
            const int eq = a == OSK_BODY_ACT_EQUIP;
            const int dual = eq ? MG_DUAL_EQUIP : MG_DUAL_UNEQUIP;
            const int hl = MG_HAND_SLOT(0, eq ? MGH_EQUIP : MGH_UNEQUIP);
            const int hr = MG_HAND_SLOT(1, eq ? MGH_EQUIP : MGH_UNEQUIP);
            if (BH.magic[0] && BH.magic[1] && r->mag.have[dual]) return r->mag.clip[dual].duration;
            if (BH.magic[0] && r->mag.have[hl]) return r->mag.clip[hl].duration;
            if (BH.magic[1] && r->mag.have[hr]) return r->mag.clip[hr].duration;
        }
        return 0.4f;
    }
    int c = kActClip[a];
    if (B.r3.ok && B.r3.have[c]) return B.r3.clip[c].duration;
    return kFallback[a];
}

f32 osk_body_action_hit_time(u32 a) {
    if (a >= OSK_BODY_ACT_COUNT || a == OSK_BODY_ACT_NONE) return 0.f;
    int c = kActClip[a];
    if (B.r3.ok && B.r3.have[c] && B.r3.hit_t[c] >= 0.f) return B.r3.hit_t[c];
    return 0.4f * osk_body_action_duration(a);
}

u32 osk_body_action_events(u32 a, f32 t0, f32 t1, OskAnimEventFn fn, void *user) {
    if (a >= OSK_BODY_ACT_COUNT || a == OSK_BODY_ACT_NONE || t1 <= t0) return 0;
    const int c = kActClip[a];
    return B.r3.ok && B.r3.have[c] ? osk_anim_events(&B.r3.clip[c], t0, t1 - t0, 0, fn, user) : 0;
}

int osk_body_blade(f32 hilt[3], f32 tip[3]) {
    if (!B.blade_ok) return 0;
    memcpy(hilt, B.hilt, sizeof B.hilt);
    memcpy(tip, B.tip, sizeof B.tip);
    return 1;
}

const OskBodyStats *osk_body_stats(void) { return &B.st; }

/* ------------------------------------------------------------------ animation */
static f32 approach(f32 v, f32 target, f32 rate, f32 dt) {
    f32 s = rate * dt;
    return v < target ? (v + s > target ? target : v + s) : (v - s < target ? target : v - s);
}

/* out[b] = nlerp(out[b], src[b], w) only for masked bones. */
static void blend_masked(OskAnimPose *out, const OskAnimPose *src, f32 w, const u8 *mask, u32 n) {
    if (w >= 1.f) {
        for (u32 b = 0; b < n; b++) {
            if (!mask[b]) continue;
            out->qx[b] = src->qx[b];
            out->qy[b] = src->qy[b];
            out->qz[b] = src->qz[b];
            out->qw[b] = src->qw[b];
            out->tx[b] = src->tx[b];
            out->ty[b] = src->ty[b];
            out->tz[b] = src->tz[b];
            out->s[b] = src->s[b];
        }
        return;
    }
    for (u32 b = 0; b < n; b++) {
        if (!mask[b]) continue;
        f32 d = out->qx[b] * src->qx[b] + out->qy[b] * src->qy[b] + out->qz[b] * src->qz[b] + out->qw[b] * src->qw[b];
        f32 s = d < 0.f ? -w : w, iw = 1.f - w;
        f32 x = out->qx[b] * iw + src->qx[b] * s, y = out->qy[b] * iw + src->qy[b] * s;
        f32 z = out->qz[b] * iw + src->qz[b] * s, q = out->qw[b] * iw + src->qw[b] * s;
        f32 l = sqrtf(x * x + y * y + z * z + q * q);
        l = l > 1e-8f ? 1.f / l : 0.f;
        out->qx[b] = x * l, out->qy[b] = y * l, out->qz[b] = z * l, out->qw[b] = q * l;
        out->tx[b] += (src->tx[b] - out->tx[b]) * w;
        out->ty[b] += (src->ty[b] - out->ty[b]) * w;
        out->tz[b] += (src->tz[b] - out->tz[b]) * w;
        out->s[b] += (src->s[b] - out->s[b]) * w;
    }
}

static void sample_into(const BRig *r, int c, f32 t, int loop, OskAnimPose *p) {
    osk_anim_pose_bind(&r->skel, p);
    osk_anim_sample(&r->clip[c], osk_anim_time(&r->clip[c], t, loop), p);
}

/* Which way a bone points in the model, in a pose (x y z w). */
static void bone_turn(const BRig *r, const OskAnimPose *p, int bone, f32 q[4]) {
    q[0] = q[1] = q[2] = 0.f, q[3] = 1.f;
    for (int b = bone; b >= 0; b = r->skel.parent[b]) { /* q = local(b) * q */
        const f32 ax = p->qx[b], ay = p->qy[b], az = p->qz[b], aw = p->qw[b], x = q[0], y = q[1], z = q[2], w = q[3];
        q[0] = aw * x + ax * w + ay * z - az * y;
        q[1] = aw * y - ax * z + ay * w + az * x;
        q[2] = aw * z + ax * y - ay * x + az * w;
        q[3] = aw * w - ax * x - ay * y - az * z;
    }
}
/* The upper body of `act` over legs that do something else: its spine keeps the way it points (an archer's hips are
 * turned aside, and the aim with them). */
static void spine_keep(const BRig *r, const OskAnimPose *legs, OskAnimPose *act) {
    const int s = r->spine;
    if (s < 0 || r->skel.parent[s] < 0) return;
    f32 want[4], par[4];
    bone_turn(r, act, s, want);
    bone_turn(r, legs, r->skel.parent[s], par);
    const f32 ax = -par[0], ay = -par[1], az = -par[2], aw = par[3], x = want[0], y = want[1], z = want[2], w = want[3];
    act->qx[s] = aw * x + ax * w + ay * z - az * y;
    act->qy[s] = aw * y - ax * z + ay * w + az * x;
    act->qz[s] = aw * z + ax * y - ay * x + az * w;
    act->qw[s] = aw * w - ax * x - ay * y - az * z;
}

/* Issue 4: Skyrim moves a beast tail by physics; the clips have no tail tracks and the bind pose holds it straight out
 * behind. Each tail bone turns in its own frame (x = across the body, y = the tail's up, z = along it): down at the root
 * and curling back out along the tail, lifted on the move and in the air, with a side-to-side wave travelling down it.
 * 5 bones, two quaternion products each, before the model matrices. */
static void quat_post(OskAnimPose *p, int b, f32 x, f32 y, f32 z, f32 w) { /* local(b) = local(b) * (x y z w) */
    const f32 ax = p->qx[b], ay = p->qy[b], az = p->qz[b], aw = p->qw[b];
    p->qx[b] = aw * x + ax * w + ay * z - az * y;
    p->qy[b] = aw * y - ax * z + ay * w + az * x;
    p->qz[b] = aw * z + ax * y - ay * x + az * w;
    p->qw[b] = aw * w - ax * x - ay * y - az * z;
}
/* The sway's own clock: its speed follows the gait, so the angle is what adds up. (speed * time since the start jumps by
 * whole turns a second when the speed changes, the more the longer the game has run.) */
static void tail_tick(f32 dt) {
    const f32 turn = 2.f * 3.14159265f;
    B.tail_phase += turn * (0.40f + 0.50f * B.walk_w) * dt;
    B.tail_phase -= turn * floorf(B.tail_phase / turn);
}
static void tail_pose(const BRig *r, OskAnimPose *p) {
    if (!r->tail_n) return;
    const f32 move = B.walk_w, air = B.air_w;
    const f32 amp = 0.10f + 0.10f * move;
    for (u32 i = 0; i < r->tail_n; i++) {
        const f32 pitch = i == 0 ? 1.20f - 0.45f * move - 0.50f * air : -0.10f - 0.04f * move;
        const f32 yaw = amp * sinf(B.tail_phase - 0.8f * (f32)i);
        quat_post(p, r->tail[i], sinf(0.5f * pitch), 0.f, 0.f, cosf(0.5f * pitch));
        quat_post(p, r->tail[i], 0.f, sinf(0.5f * yaw), 0.f, cosf(0.5f * yaw));
    }
}

/* The sprint of a rig: with the weapon in hand, or arms free. -1 = it has none. */
static int sprint_clip(const BRig *r, int armed) {
    if (!armed && r->have[CL_SPRINT_SHEATHED]) return CL_SPRINT_SHEATHED;
    return r->have[CL_SPRINT] ? CL_SPRINT : r->have[CL_SPRINT_SHEATHED] ? CL_SPRINT_SHEATHED : -1;
}

static f32 loco_time(const BRig *r, const OskAnimClip *c) {
    /* 1st-person *_1stp_walk / *_1stp_run / magic_sprintforward clips are multi-stride continuous loops (1.6..12 s),
     * not single-cycle 3rd-person gait clips: multiplying by 3P B.phase would speed them up 2.4x-14x! */
    return (r == &B.r1 && c->duration > 1.3f) ? B.t_loco : B.phase * c->duration;
}

static void sample_mag_into(const BRig *r, int slot, f32 t, int loop, OskAnimPose *p) {
    osk_anim_pose_bind(&r->skel, p);
    osk_anim_sample(&r->mag.clip[slot], osk_anim_time(&r->mag.clip[slot], t, loop), p);
}

/* Spell casting follows Skyrim's magicbehavior.hkx (1st and 3rd person alike, Animations.bsa): every magic clip plays
 * at speed 1.0, a pre clip hands over to its loop at its Out event, and the graph's states blend over its variables
 * (blendDefault 0.2 s; 2FrameBlendTransition 0.067 s; "none" cuts). Each hand is in one graph phase (MP_*), kept
 * from the magic state; a fire-and-forget release plays its whole clip, up to its Equipped_Event. */
enum { MP_IDLE = 0, MP_CHARGE, MP_READY, MP_CAST, MP_RELEASE };
#define MAG_BLEND 0.2f     /* blendDefault: DefaultBlendTransition / CastBlendTransition */
#define MAG_BLEND_2F 0.067f /* 2FrameBlendTransition: PreAimedCon -> AimedConcentration */

/* Out event times (animationdatasinglefile.txt, the same in both projects); 0 = the clip's end. The 1st-person clips
 * carry no events, so the times are here; a clip shorter than its time hands over at its end. */
#define MAG_OUT_PRECHARGE 4.333f      /* MRh/MLh_PreChargeOut */
#define MAG_OUT_SELF_PRECHARGE 0.5f   /* MRh_SelfPreCharge MRh_PreChargeOut */
#define MAG_OUT_PREREADY 0.5f         /* MLh_PreReady MLh_PreAimedOut */
#define MAG_OUT_PREAIMEDCON 0.2997f   /* MRh/MLh_PreAimedCon Pre(AimedConcentration|Charge)Out */
#define MAG_OUT_PRESELFCON 0.5f       /* MRh/MLh_PreSelfCon PreSelfConOut */
#define MAG_OUT_PREWARDCHARGE 0.4667f /* MRh/MLh_PreWardCharge PreChargeOut */
#define MAG_OUT_PREWARDLOOP 0.2333f   /* MRh/MLh_PreWardLoop PreWardLoopOut */
#define MAG_OUT_DMAG_AIM_FF 0.466f    /* DMagPreAimConCharge, aimed fire-and-forget */
#define MAG_OUT_DMAG_CHARGE 0.533f    /* DMagPreAimConCharge (aimed conc, ward) / DMagPreSelfConCharge */
#define MAG_OUT_DMAG_SELFCON 0.3667f  /* DMagPreSelfCon */

typedef struct MagPick {
    int slot;      /* MG_* clip, -1 none */
    f32 t;         /* its local time */
    u8 loop, idle; /* the clip loops; the hand is at rest (locomotion may move it) */
    int pre;       /* the pre clip this loop follows in its graph state, -1 none */
    f32 pre_blend; /* blend from that pre clip into the loop (0 = cut) */
} MagPick;

/* One graph state: pre plays once (local time t) until its Out time, then loop runs; either may be -1. */
static void mag_chain(const BRig *r, MagPick *p, int pre, f32 out, int loop, f32 pre_blend, f32 t) {
    const u8 *have = r->mag.have;
    if (pre >= 0 && have[pre]) {
        f32 o = r->mag.clip[pre].duration;
        if (out > 0.f && out < o) o = out;
        if (t < o || loop < 0 || !have[loop]) {
            p->slot = pre, p->t = t, p->loop = 0;
            return;
        }
        t -= o;
        p->pre = pre, p->pre_blend = pre_blend;
    }
    if (loop >= 0 && have[loop]) p->slot = loop, p->t = t, p->loop = 1;
}

static int mag_is_dmag(int slot) { return slot >= MG_DMAG_PRE_AIM_CON && slot < MG_SHARED_COUNT; }

/* Seconds a fire-and-forget release of hand h (kind, dual) lasts: its clip up to the Equipped_Event (its end). */
static f32 mag_release_len(int h, u8 kind, int dual) {
    const BRig *r = B.r1.ok && B.r1.mag.loaded ? &B.r1 : (B.r3.ok && B.r3.mag.loaded ? &B.r3 : NULL);
    const int self = kind == OSK_BODY_MAG_SELF_FF;
    const int s = dual ? (self ? MG_DMAG_SELF_REL : MG_DMAG_AIM_REL) : MG_HAND_SLOT(h, self ? MGH_SELF_RELEASE : MGH_RELEASE);
    return r && r->mag.have[s] ? r->mag.clip[s].duration : 0.f;
}

/* The clip, time and loop of hand h (0 left, 1 right) on rig r. A dual-cast clip (dmag*) poses both arms and the upper
 * body; the right hand then follows the left. */
static void mag_pick(const BRig *r, int h, const OskBodyFrame *f, MagPick *p) {
    const u8 *have = r->mag.have;
    const int both = BH.magic[0] && BH.magic[1];
    const u8 ph = B.mp[h], kd = B.mp_kind[h];
    const f32 t = B.mp_t[h];
    p->slot = p->pre = -1;
    p->t = B.t_idle, p->loop = 1, p->idle = 0, p->pre_blend = 0.f;
#define HS(k) MG_HAND_SLOT(h, k)
    if (ph == MP_IDLE && (f->action == OSK_BODY_ACT_UNEQUIP || f->action == OSK_BODY_ACT_EQUIP)) {
        const int eq = f->action == OSK_BODY_ACT_EQUIP;
        const int s = both && have[eq ? MG_DUAL_EQUIP : MG_DUAL_UNEQUIP] ? (eq ? MG_DUAL_EQUIP : MG_DUAL_UNEQUIP)
                                                                           : HS(eq ? MGH_EQUIP : MGH_UNEQUIP);
        if (have[s]) { /* osk_body_action_duration is this clip's length: speed 1 */
            const f32 d3 = osk_body_action_duration(f->action), d = r->mag.clip[s].duration;
            p->slot = s, p->t = d3 > 0.f ? f->action_t * d / d3 : f->action_t, p->loop = 0;
            return;
        }
    }
    if (ph != MP_IDLE && both && B.mp_dual[h]) { /* Dual_CastBehavior */
        switch (ph) {
        case MP_CHARGE:
            if (kd == OSK_BODY_MAG_AIMED_FF) mag_chain(r, p, MG_DMAG_PRE_AIM_CHG, MAG_OUT_DMAG_AIM_FF, MG_DMAG_AIM_CHG, 0.f, t);
            else if (kd == OSK_BODY_MAG_SELF_FF) mag_chain(r, p, MG_DMAG_PRE_SELF_CHG, MAG_OUT_DMAG_CHARGE, MG_DMAG_SELF_CHG, 0.f, t);
            else if (kd != OSK_BODY_MAG_SELF_CONC) mag_chain(r, p, MG_DMAG_PRE_AIM_CHG, MAG_OUT_DMAG_CHARGE, MG_DMAG_AIM_CHG, 0.f, t);
            break; /* dual self concentration charges in the idle pose (its charge state has no clip) */
        case MP_READY: mag_chain(r, p, -1, 0.f, kd == OSK_BODY_MAG_SELF_FF ? MG_DMAG_SELF_CHG : MG_DMAG_AIM_CHG, 0.f, t); break;
        case MP_CAST:
            if (kd == OSK_BODY_MAG_AIMED_CONC) mag_chain(r, p, MG_DMAG_PRE_AIM_CON, 0.f, MG_DMAG_AIM_LOOP, 0.f, t);
            else mag_chain(r, p, MG_DMAG_PRE_SELF_CON, MAG_OUT_DMAG_SELFCON, MG_DMAG_SELF_LOOP, 0.f, t); /* self conc, ward */
            break;
        default: mag_chain(r, p, kd == OSK_BODY_MAG_SELF_FF ? MG_DMAG_SELF_REL : MG_DMAG_AIM_REL, 0.f, -1, 0.f, t); break;
        }
    } else {
        switch (ph) {
        case MP_CHARGE:
            if (kd == OSK_BODY_MAG_AIMED_FF) mag_chain(r, p, HS(MGH_PRE_CHARGE), MAG_OUT_PRECHARGE, HS(MGH_CHARGE), 0.f, t);
            else if (kd == OSK_BODY_MAG_SELF_FF) /* only the right hand has a self pre-charge state */
                mag_chain(r, p, h ? HS(MGH_SELF_PRE_CHARGE) : -1, MAG_OUT_SELF_PRECHARGE, HS(MGH_SELF_CHARGE), 0.f, t);
            else if (kd == OSK_BODY_MAG_AIMED_CONC) mag_chain(r, p, -1, 0.f, HS(MGH_CHARGE), 0.f, t);
            else if (kd == OSK_BODY_MAG_SELF_CONC) mag_chain(r, p, -1, 0.f, HS(MGH_WARD_CHARGE), 0.f, t);
            else mag_chain(r, p, HS(MGH_PRE_WARD_CHARGE), MAG_OUT_PREWARDCHARGE, HS(MGH_WARD_CHARGE), 0.f, t);
            break;
        case MP_READY:
            if (kd == OSK_BODY_MAG_SELF_FF) mag_chain(r, p, -1, 0.f, HS(MGH_SELF_READY), 0.f, t);
            else mag_chain(r, p, HS(MGH_PRE_READY), MAG_OUT_PREREADY, HS(MGH_READY), 0.f, t); /* left: MLh_PreReady */
            break;
        case MP_CAST:
            if (kd == OSK_BODY_MAG_AIMED_CONC)
                mag_chain(r, p, HS(MGH_PRE_AIM_CON), MAG_OUT_PREAIMEDCON, HS(MGH_AIM_CON), MAG_BLEND_2F, t);
            else if (kd == OSK_BODY_MAG_SELF_CONC) mag_chain(r, p, HS(MGH_PRE_SELF_CON), MAG_OUT_PRESELFCON, HS(MGH_SELF_CON), 0.f, t);
            else mag_chain(r, p, HS(MGH_PRE_WARD_LOOP), MAG_OUT_PREWARDLOOP, HS(MGH_WARD_LOOP), 0.f, t);
            break;
        case MP_RELEASE:
            mag_chain(r, p, HS(kd == OSK_BODY_MAG_SELF_FF ? MGH_SELF_RELEASE : MGH_RELEASE), 0.f, -1, 0.f, t);
            break;
        default: break;
        }
    }
    if (p->slot >= 0) return;
    p->slot = p->pre = -1;
    p->t = B.t_idle, p->loop = 1, p->idle = 1;
    if (both && have[MG_DUAL_IDLE]) p->slot = MG_DUAL_IDLE;
    else if (have[HS(MGH_IDLE)]) p->slot = HS(MGH_IDLE);
#undef HS
}

/* Graph phase of each spell hand from the magic state (osk_body_update, once a frame). */
static void mag_phases_update(const OskBodyFrame *f, f32 dt) {
    for (int h = 0; h < 2; h++) {
        const u8 st = BH.magic[h] ? BH.hand[h].state : OSK_BODY_MAG_NONE;
        const u8 kd = BH.hand[h].kind;
        u8 ph = MP_IDLE;
        if (st == OSK_BODY_MAG_CHARGING) ph = MP_CHARGE;
        else if (st == OSK_BODY_MAG_READY) ph = MP_READY;
        else if (st == OSK_BODY_MAG_CASTING) ph = MP_CAST;
        else if (st == OSK_BODY_MAG_RELEASE && B.mp[h] == MP_READY) ph = MP_RELEASE; /* concentration ends to the ready pose */
        if (ph == MP_IDLE && B.mp[h] == MP_RELEASE && BH.magic[h] && (f->weapon_drawn || f->action != OSK_BODY_ACT_NONE))
            ph = MP_RELEASE; /* the magic state is idle again after 0.22 s; the clip plays on to its Equipped_Event */
        if (ph != MP_RELEASE) B.mp_kind[h] = kd, B.mp_dual[h] = BH.hand[h].dual; /* (a release keeps what was cast) */
        if (ph != B.mp[h]) {
            B.mp[h] = ph, B.mp_t[h] = 0.f;
        } else {
            B.mp_t[h] += dt;
        }
        if (ph == MP_CHARGE || ph == MP_READY || ph == MP_CAST) B.mp_t[h] = BH.hand[h].t; /* the magic state's own clock */
        if (B.mp[h] == MP_RELEASE && B.mp_t[h] >= mag_release_len(h, B.mp_kind[h], B.mp_dual[h])) B.mp[h] = MP_IDLE, B.mp_t[h] = 0.f;
    }
}

/* osk_body_trace (osk-sim OSK_BODY_TRACE): one log line a frame for the drawn rig: the magic clip of each hand, its time,
 * the blend, and where the magic nodes are (model space), to measure snaps between casting states. */
static int s_body_trace;
void osk_body_trace(int on) { s_body_trace = on; }
static const char *mag_slot_name(int slot) {
    if (slot < 0) return "-";
    if (slot < MG_SHARED_COUNT) return kMagShared[slot];
    const int h = (slot - MG_SHARED_COUNT) / MGH_COUNT, k = (slot - MG_SHARED_COUNT) % MGH_COUNT;
    return kMagHand[h][k][0] ? kMagHand[h][k][0] : "?";
}
static void body_trace_line(const BRig *r, const OskBodyFrame *f, const int clip[2], const f32 t[2], const f32 blend[2]) {
    static u32 frame;
    frame++;
    if (!s_body_trace) return;
    f32 p[2][3] = {{0}};
    for (int h = 0; h < 2; h++) {
        const int b = h ? r->rmag_bone : r->lmag_bone;
        if (b >= 0) p[h][0] = r->model[b][3], p[h][1] = r->model[b][7], p[h][2] = r->model[b][11];
    }
    OSK_LOGI("bodytrace %u %s L %d/%d %s %.3f %.2f | R %d/%d %s %.3f %.2f | lmag %.2f %.2f %.2f rmag %.2f %.2f %.2f", frame,
             f->first_person ? "1P" : "3P", BH.hand[0].state, BH.hand[0].kind, mag_slot_name(clip[0]), (double)t[0], (double)blend[0],
             BH.hand[1].state, BH.hand[1].kind, mag_slot_name(clip[1]), (double)t[1], (double)blend[1], (double)p[0][0], (double)p[0][1],
             (double)p[0][2], (double)p[1][0], (double)p[1][1], (double)p[1][2]);
}

/* Pose of one rig into r->model. scale_t: 1st-person action clips are played over the 3rd-person clip's duration. */
static void rig_pose(BRig *r, const OskBodyFrame *f, int armed, f32 dt) {
    u32 n = r->skel.bone_count;
    int idle = armed && r->have[CL_IDLE_ARMED] ? CL_IDLE_ARMED : CL_IDLE;
    int walk = armed && r->have[CL_WALK_ARMED] ? CL_WALK_ARMED : CL_WALK;
    int run = armed && r->have[CL_RUN_ARMED] ? CL_RUN_ARMED : CL_RUN;
    sample_into(r, idle, B.t_idle, 1, B.pa);
    if (r->have[walk] && B.walk_w > 0.f) {
        const int pure_run = r->have[run] && B.run_w >= 0.995f;
        if (!pure_run) {
            const OskAnimClip *wc = &r->clip[walk];
            /* Align 3P walk phase (+0.20) with run clip foot plants so walk<->run crossfades never cancel stride. */
            f32 wt = (r == &B.r3 && r->have[run]) ? fmodf(B.phase + 0.20f, 1.f) * wc->duration : loco_time(r, wc);
            sample_into(r, walk, wt, 1, B.pb);
            osk_anim_blend(B.pa, B.pa, B.pb, B.walk_w, n);
        }
        if (r->have[run] && B.run_w > 0.f) {
            sample_into(r, run, loco_time(r, &r->clip[run]), 1, B.pb);
            osk_anim_blend(B.pa, B.pa, B.pb, pure_run ? B.walk_w : B.run_w * B.walk_w, n);
            const int sprint = sprint_clip(r, armed);
            if (sprint >= 0 && B.sprint_w > 0.f) {
                sample_into(r, sprint, loco_time(r, &r->clip[sprint]), 1, B.pb);
                osk_anim_blend(B.pa, B.pa, B.pb, B.sprint_w * B.walk_w, n);
            }
        }
    }
    if (B.sneak_w > 0.f && r->have[CL_SNEAK_IDLE]) { /* crouched: the same gait weights on the sneak clips */
        OskAnimPose *s = B.pc;
        const int si = armed && B.stance == OSK_STANCE_FISTS && r->have[CL_SNEAK_IDLE_FISTS] ? CL_SNEAK_IDLE_FISTS
                       : armed && r->have[CL_SNEAK_IDLE_ARMED] ? CL_SNEAK_IDLE_ARMED : CL_SNEAK_IDLE;
        sample_into(r, si, B.t_idle, 1, s);
        if (r->have[CL_SNEAK_WALK] && B.walk_w > 0.f) {
            sample_into(r, CL_SNEAK_WALK, B.phase * r->clip[CL_SNEAK_WALK].duration, 1, B.pb);
            osk_anim_blend(s, s, B.pb, B.walk_w, n);
            if (r->have[CL_SNEAK_RUN] && B.run_w > 0.f) {
                sample_into(r, CL_SNEAK_RUN, B.phase * r->clip[CL_SNEAK_RUN].duration, 1, B.pb);
                osk_anim_blend(s, s, B.pb, B.run_w * B.walk_w, n);
            }
        }
        osk_anim_blend(B.pa, B.pa, s, B.sneak_w, n);
    }
    if (B.air_w > 0.f && (r->have[CL_JUMP] || r->have[CL_FALL])) {
        int c = (B.t_air < (r->have[CL_JUMP] ? r->clip[CL_JUMP].duration : 0.f) || !r->have[CL_FALL]) ? CL_JUMP : CL_FALL;
        f32 t = c == CL_JUMP ? B.t_air : B.t_air - (r->have[CL_JUMP] ? r->clip[CL_JUMP].duration : 0.f);
        sample_into(r, c, t, c == CL_FALL, B.pb);
        osk_anim_blend(B.pa, B.pa, B.pb, B.air_w, n);
    }
    if (B.land_w > 0.f && r->have[CL_LAND]) {
        sample_into(r, CL_LAND, B.t_land, 0, B.pb);
        osk_anim_blend(B.pa, B.pa, B.pb, B.land_w, n);
    }
    u32 a = f->action;
    if (a > OSK_BODY_ACT_NONE && a < OSK_BODY_ACT_COUNT && B.act_w > 0.f) {
        int c = kActClip[a];
        if (r->have[c]) {
            f32 d3 = osk_body_action_duration(a), d = r->clip[c].duration;
            f32 t = d3 > 0.f ? f->action_t * d / d3 : f->action_t;
            if (a == OSK_BODY_ACT_BOW_HOLD) t = f->action_t;
            sample_into(r, c, t, a == OSK_BODY_ACT_BLOCK || a == OSK_BODY_ACT_BOW_HOLD, B.pb);
            if (a == OSK_BODY_ACT_DEATH) osk_anim_blend(B.pa, B.pa, B.pb, B.act_w, n);
            else if (r == &B.r1) osk_anim_blend(B.pa, B.pa, B.pb, B.act_w, n); /* (the arms and where the eyes are, as one) */
            else { /* on the spot with the whole body, else the upper part alone */
                const f32 stand = (1.f - B.walk_w) * (1.f - B.air_w);
                if (stand > 0.f) blend_masked(B.pa, B.pb, B.act_w * stand, r->lower, n);
                spine_keep(r, B.pa, B.pb);
                blend_masked(B.pa, B.pb, B.act_w, r->upper, n);
            }
        }
    }
    /* Per-hand magic animation overlay (left arm = r->arm_l, right arm = r->arm_r, or r->upper for dmag* dual casts):
     * keeps spell hands in Skyrim's open-palm magic stance & per-spell casting clips instead of punching or weapon grip.
     * A change of graph state blends from the pose last drawn (B.mag_snap) with the graph's smooth curve. */
    const int active_rig = f->first_person ? (r == &B.r1) : (r == &B.r3);
    int trace_clip[2] = {-1, -1};
    f32 trace_t[2] = {0, 0};
    if (active_rig && B.mag_prev_fp != (u8)f->first_person) {
        B.mag_prev_fp = (u8)f->first_person;
        B.mag_last_valid = 0;
        B.mag_was_dmag = 0;
        B.mag_node[0] = B.mag_node[1] = -1;
        B.mag_xfade[0] = B.mag_xfade[1] = B.mag_spine_xfade = 1.f;
    }
    if ((armed || a == OSK_BODY_ACT_EQUIP || a == OSK_BODY_ACT_UNEQUIP) && (BH.magic[0] || BH.magic[1]) &&
        a != OSK_BODY_ACT_DEATH && r->mag.loaded) {
        /* When both hands hold spells, seat the upper torso in dualmagic_idle rather than sword+shield 1hm_idle so the
         * spine never lurches when entering/exiting converged dual-cast clips or finishing equip/stagger actions. */
        if (BH.magic[0] && BH.magic[1] && r->mag.have[MG_DUAL_IDLE]) {
            const f32 dual_w = (a == OSK_BODY_ACT_NONE) ? 1.f : (1.f - B.act_w);
            if (dual_w > 0.f) {
                sample_mag_into(r, MG_DUAL_IDLE, B.t_idle, 1, B.pb);
                blend_masked(B.pa, B.pb, dual_w, r->upper, n);
            }
        }
        const u8 *masks[2] = {r->arm_l, r->arm_r};
        int frame_dmag = 0;
        for (int h = 0; h < 2; h++) {
            if (!BH.magic[h]) {
                /* In 1st person, if only one hand holds a spell and the other hand has no weapon/shield, keep the
                 * empty hand relaxed (mt_idle) instead of raising a clenched punching fist! */
                const int empty = h ? !B.weapon.ok : !B.shield.ok;
                const int hand_busy = (a != OSK_BODY_ACT_NONE && a != OSK_BODY_ACT_EQUIP && a != OSK_BODY_ACT_UNEQUIP);
                if (r == &B.r1 && empty && !hand_busy && r->have[CL_IDLE]) {
                    sample_into(r, CL_IDLE, B.t_idle, 1, B.pb);
                    blend_masked(B.pa, B.pb, 1.f, masks[h], n);
                }
                continue;
            }
            if (frame_dmag) continue; /* the dual-cast clip already posed both arms */
            MagPick pk;
            mag_pick(r, h, f, &pk);
            if (pk.slot < 0) continue;
            const int is_dmag = mag_is_dmag(pk.slot);
            trace_clip[h] = pk.slot, trace_t[h] = pk.t;
            if (is_dmag) frame_dmag = 1, trace_clip[1] = pk.slot, trace_t[1] = pk.t;
            u8 dmag_mask[BMAX_BONES];
            if (is_dmag) {
                for (u32 i = 0; i < n; i++) dmag_mask[i] = r->upper[i] | r->arm_l[i] | r->arm_r[i];
            }
            const u8 *mask = is_dmag ? dmag_mask : masks[h];
            if (active_rig) {
                const int node = pk.slot * 8 + B.mp[h];
                if (node != B.mag_node[h] || (is_dmag && B.mag_node[1] != node)) {
                    /* inside one graph state the pre clip hands over to its loop with that state's transition; any
                     * other change is a graph transition (blendDefault) */
                    const int prev = B.mag_node[h];
                    const f32 dur = prev >= 0 && (prev & 7) == B.mp[h] && prev / 8 == pk.pre ? pk.pre_blend : MAG_BLEND;
                    if (B.mag_last_valid && dur > 0.f) {
                        blend_masked(B.mag_snap, B.mag_last, 1.f, mask, n);
                        B.mag_xfade[h] = 0.f, B.mag_xfade_dur[h] = dur;
                        if (is_dmag) B.mag_xfade[1] = 0.f, B.mag_xfade_dur[1] = dur, B.mag_spine_xfade = 0.f;
                    } /* else a cut: a blend under way goes on */
                    B.mag_node[h] = node;
                    if (is_dmag) B.mag_node[1] = node;
                }
                if (B.mag_xfade[h] < 1.f) {
                    B.mag_xfade[h] += B.mag_xfade_dur[h] > 0.f ? dt / B.mag_xfade_dur[h] : 1.f;
                    if (B.mag_xfade[h] > 1.f) B.mag_xfade[h] = 1.f;
                    if (is_dmag) B.mag_xfade[1] = B.mag_xfade[h];
                }
            }
            sample_mag_into(r, pk.slot, pk.t, pk.loop, B.pb);
            if (pk.idle && B.walk_w > 0.f) {
                const int mw = MG_HAND_SLOT(h, MGH_WALK), mr = MG_HAND_SLOT(h, MGH_RUN);
                if (r->mag.have[mw]) {
                    sample_mag_into(r, mw, loco_time(r, &r->mag.clip[mw]), 1, B.pc);
                    blend_masked(B.pb, B.pc, B.walk_w, mask, n);
                    if (r->mag.have[mr] && B.run_w > 0.f) {
                        sample_mag_into(r, mr, loco_time(r, &r->mag.clip[mr]), 1, B.pc);
                        blend_masked(B.pb, B.pc, B.run_w * B.walk_w, mask, n);
                    }
                    if (r->mag.have[MG_SPRINT] && B.sprint_w > 0.f) {
                        sample_mag_into(r, MG_SPRINT, loco_time(r, &r->mag.clip[MG_SPRINT]), 1, B.pc);
                        blend_masked(B.pb, B.pc, B.sprint_w * B.walk_w, mask, n);
                    }
                }
            }
            if (active_rig && B.mag_last_valid && B.mag_xfade[h] < 1.f) {
                const f32 u = B.mag_xfade[h], sm = u * u * (3.f - 2.f * u); /* hkbBlendCurve BLEND_CURVE_SMOOTH */
                *B.pc = *B.mag_snap;
                blend_masked(B.pc, B.pb, sm, mask, n);
                blend_masked(B.pa, B.pc, 1.f, mask, n);
            } else {
                blend_masked(B.pa, B.pb, 1.f, mask, n);
            }
        }
        if (active_rig) {
            if (B.mag_was_dmag && !frame_dmag && B.mag_last_valid) {
                blend_masked(B.mag_snap, B.mag_last, 1.f, r->upper, n);
                B.mag_spine_xfade = 0.f;
            }
            if (!frame_dmag && B.mag_spine_xfade < 1.f) {
                B.mag_spine_xfade += dt / MAG_BLEND;
                if (B.mag_spine_xfade > 1.f) B.mag_spine_xfade = 1.f;
            }
            if (!frame_dmag && B.mag_last_valid && B.mag_spine_xfade < 1.f) {
                u8 spine_only[BMAX_BONES];
                for (u32 i = 0; i < n; i++) spine_only[i] = (u8)(r->upper[i] && !r->arm_l[i] && !r->arm_r[i]);
                const f32 u = B.mag_spine_xfade, sm = u * u * (3.f - 2.f * u);
                *B.pc = *B.mag_snap;
                blend_masked(B.pc, B.pa, sm, spine_only, n);
                blend_masked(B.pa, B.pc, 1.f, spine_only, n);
            }
            B.mag_was_dmag = (u8)frame_dmag;
            *B.mag_last = *B.pa;
            B.mag_last_valid = 1;
        }
    } else if (active_rig) {
        B.mag_last_valid = 0;
        B.mag_was_dmag = 0;
        B.mag_node[0] = B.mag_node[1] = -1;
        B.mag_xfade[0] = B.mag_xfade[1] = B.mag_spine_xfade = 1.f;
    }
    tail_pose(r, B.pa);
    osk_anim_model_matrices(&r->skel, B.pa, r->model);
    r->model_valid = 1;
    if (active_rig) body_trace_line(r, f, trace_clip, trace_t, B.mag_xfade);
}

static void mat34_mul(const f32 *a, const f32 *b, f32 *o) {
    for (int r = 0; r < 3; r++) {
        for (int c = 0; c < 3; c++) o[r * 4 + c] = a[r * 4] * b[c] + a[r * 4 + 1] * b[4 + c] + a[r * 4 + 2] * b[8 + c];
        o[r * 4 + 3] = a[r * 4] * b[3] + a[r * 4 + 1] * b[7] + a[r * 4 + 2] * b[11] + a[r * 4 + 3];
    }
}

static void mat34_point(const f32 *m, const f32 p[3], f32 o[3]) {
    for (int r = 0; r < 3; r++) o[r] = m[r * 4] * p[0] + m[r * 4 + 1] * p[1] + m[r * 4 + 2] * p[2] + m[r * 4 + 3];
}

static void heading_world(f32 *w, f32 heading, const f32 pos[3]) {
    f32 c = cosf(heading), s = sinf(heading);
    w[0] = c;  w[1] = s; w[2] = 0;  w[3] = pos[0];
    w[4] = -s; w[5] = c; w[6] = 0;  w[7] = pos[1];
    w[8] = 0;  w[9] = 0; w[10] = 1; w[11] = pos[2];
}

void osk_body_weapon_blood(void) {
    if (!B.wblood_on) OSK_LOGI("body: weapon bloody (blood submeshes %u)", B.weapon.res ? osk_res_mesh_blood_subs(B.weapon.res, &(const OskResSubmeshInfo *){NULL}) : 0u);
    B.wblood_on = 1, B.wblood_t = 0.f;
}
static void body_magic_ensure_loaded(void) {
    if (!B.ok || (!BH.magic[0] && !BH.magic[1])) return;
    if (B.r1.ok && !B.r1.mag.loaded) rig_magic_ensure(&B.r1, kDir1, 1);
    if (B.r3.ok && !B.r3.mag.loaded) rig_magic_ensure(&B.r3, kDir3, 0);
}
void osk_body_set_magic_hands(int left, int right) {
    BH.magic[0] = left != 0;
    BH.magic[1] = right != 0;
    for (int h = 0; h < 2; h++) {
        if (!BH.magic[h]) memset(&BH.hand[h], 0, sizeof BH.hand[h]);
        else if (BH.hand[h].state == OSK_BODY_MAG_NONE) BH.hand[h].state = OSK_BODY_MAG_IDLE;
    }
    body_magic_ensure_loaded();
}
void osk_body_set_magic_state(const OskBodyMagicHand hands[2]) {
    if (!hands) return;
    for (int h = 0; h < 2; h++) {
        BH.hand[h] = hands[h];
        BH.magic[h] = hands[h].state != OSK_BODY_MAG_NONE;
    }
    body_magic_ensure_loaded();
}

int osk_body_hand_pos(int hand, f32 out[3]) {
    if (hand < 0 || hand > 1 || !BH.ok[hand]) return 0;
    memcpy(out, BH.pos[hand], sizeof BH.pos[hand]);
    return 1;
}

int osk_body_hand_xform(int hand, f32 out[12]) {
    if (hand < 0 || hand > 1 || !BH.ok[hand]) return 0;
    memcpy(out, BH.xform[hand], sizeof BH.xform[hand]);
    return 1;
}

static void body_hands_update(const BRig *r) {
    BH.ok[0] = BH.ok[1] = 0;
    if (!r || !r->ok || !r->model_valid) return;
    for (int h = 0; h < 2; h++) {
        int b = BH.magic[h] ? (h ? r->rmag_bone : r->lmag_bone) : -1;
        if (b < 0) b = h ? r->weapon_bone : r->shield_bone;
        if (b < 0) continue;
        f32 wm[12], o[3] = {0, 0, 0};
        mat34_mul(r->world, r->model[b], wm);
        memcpy(BH.xform[h], wm, sizeof wm);
        mat34_point(wm, o, BH.pos[h]);
        BH.ok[h] = 1;
    }
}

void osk_body_update(const OskBodyFrame *f, f32 dt) {
    if (!B.ok) return;
    u64 t0 = osk_time_us();
    B.first_person = f->first_person;
    B.hidden = f->hidden;
    B.weapon_drawn = f->weapon_drawn;
    B.action = f->action;
    B.action_t = f->action_t;
    {
        f32 fo = f->actor_fade_out < 0.f ? 0.f : f->actor_fade_out > 1.f ? 1.f : f->actor_fade_out;
        B.eff_fade = B.actor_fade * (1.f - fo);
    }
    if (B.wblood_on && !osk_weapon_blood_alpha(B.wblood_t += dt)) B.wblood_on = 0; /* issue #4: dried off */
    /* locomotion weights from ground speed (3rd-person clip speeds) */
    const BRig *L = B.r3.ok ? &B.r3 : &B.r1;
    /* Ignore brief <=0.12 s ungrounding on terrain ripples when not jumping so running never stutters into land/idle. */
    if (f->grounded) {
        if (!B.was_grounded && B.air_grace > 0.12f) B.t_land = 0.f, B.land_w = 1.f;
        B.air_grace = 0.f;
    } else {
        if (f->jumped) B.air_grace = 0.25f, B.t_air = 0.f;
        else if (B.was_grounded) B.t_air = 1e3f; /* walked off a ledge: fall loop */
        B.air_grace += dt;
        B.t_air += dt;
    }
    const int eff_ground = f->grounded || (!f->jumped && B.air_grace <= 0.12f);
    const int sneak = f->sneaking && eff_ground && L->have[CL_SNEAK_IDLE];
    B.sneak_w = approach(B.sneak_w, sneak ? 1.f : 0.f, 5.f, dt);
    /* gait speeds: discrete walk vs run selection (matching Skyrim LE) so armor weight / slight speed reductions
     * never trap the body in an out-of-phase walk+run blend that produces choppy short steps. */
    f32 ws = L->walk_speed + (L->sneak_walk_speed - L->walk_speed) * B.sneak_w;
    f32 rs = L->run_speed + (L->sneak_run_speed - L->run_speed) * B.sneak_w, sp = eff_ground ? f->speed : 0.f;
    f32 want_walk = sp < 5.f ? 0.f : sp >= ws ? 1.f : sp / ws;
    f32 want_run = sp > ws * 1.45f ? 1.f : 0.f;
    f32 want_sprint = f->sprinting && !sneak && sp > rs * 0.95f ? 1.f : 0.f;
    B.walk_w = approach(B.walk_w, want_walk, 8.f, dt);
    B.run_w = approach(B.run_w, want_run, 7.f, dt);
    B.sprint_w = approach(B.sprint_w, want_sprint, 6.f, dt);
    B.t_land += dt;
    if (B.t_land > 0.35f) B.land_w = approach(B.land_w, 0.f, 4.f, dt);
    B.air_w = approach(B.air_w, eff_ground ? 0.f : 1.f, 8.f, dt);
    B.was_grounded = f->grounded;
    /* clocks */
    B.t_idle += dt;
    tail_tick(dt);
    const OskAnimClip *wc = L->have[CL_WALK] ? &L->clip[CL_WALK] : &L->clip[CL_IDLE];
    const OskAnimClip *rc = L->have[CL_RUN] ? &L->clip[CL_RUN] : wc;
    f32 cycle = wc->duration + (rc->duration - wc->duration) * B.run_w;
    const int sc = sprint_clip(L, f->weapon_drawn);
    if (sc >= 0 && B.sprint_w > 0.f) cycle += (L->clip[sc].duration - cycle) * B.sprint_w;
    if (B.sneak_w > 0.f && L->have[CL_SNEAK_WALK]) { /* the crouched gait's own cycle */
        const f32 sw = L->clip[CL_SNEAK_WALK].duration, sr = L->have[CL_SNEAK_RUN] ? L->clip[CL_SNEAK_RUN].duration : sw;
        cycle += (sw + (sr - sw) * B.run_w - cycle) * B.sneak_w;
    }
    if (cycle > 0.f && B.walk_w > 0.f) {
        /* playback rate follows actual speed vs the active gait speed (including 500 u/s sprint) with a tight cap so
         * fast movement never speeds the leg cycle into frantic baby steps. */
        f32 clip_v = ws + (rs - ws) * B.run_w;
        if (B.sprint_w > 0.f) clip_v += (500.f - clip_v) * B.sprint_w;
        f32 rate = clip_v > 1.f && sp > 1.f ? sp / clip_v : 1.f;
        if (rate > 1.25f) rate = 1.25f;
        if (rate < 0.65f) rate = 0.65f;
        B.phase += dt * rate / cycle;
        B.phase -= floorf(B.phase);
        B.t_loco += dt * rate;
    }
    body_magic_ensure_loaded();
    mag_phases_update(f, dt);
    /* action blend in/out */
    if (f->action != B.last_action) {
        if (B.last_action == OSK_BODY_ACT_COUNT || f->action == OSK_BODY_ACT_DEATH) B.act_w = f->action ? 1.f : 0.f;
        B.last_action = f->action;
    }
    f32 want_act = f->action != OSK_BODY_ACT_NONE ? 1.f : 0.f;
    if (f->action != OSK_BODY_ACT_NONE && f->action != OSK_BODY_ACT_BLOCK && f->action != OSK_BODY_ACT_DEATH &&
        f->action != OSK_BODY_ACT_BOW_DRAW && f->action != OSK_BODY_ACT_BOW_HOLD) {
        f32 d = osk_body_action_duration(f->action);
        if (d > 0.f && f->action_t > d - 0.12f) want_act = 0.f; /* ease out at the end */
    }
    B.act_w = approach(B.act_w, want_act, 8.f, dt);
    int armed = f->weapon_drawn;
    /* 3rd-person rig is only needed when visible in 3rd person or for 1st-person melee blade sweep. */
    const int need_blade = B.weapon.ok && armed && B.r3.weapon_bone >= 0 && B.stance != OSK_STANCE_BOW;
    const int r3_drawn = !f->hidden && !f->first_person;
    if (B.r3.ok) {
        heading_world(B.r3.world, f->heading, f->pos);
        B.blade_ok = 0;
        if (r3_drawn || need_blade || !B.r3.model_valid) {
            rig_pose(&B.r3, f, armed, dt);
            /* blade from the WEAPON bone (drawn) */
            if (need_blade) {
                if (B.weapon.bounds_pending) static_resolve_bounds(&B.weapon);
                f32 wm[12], o[3] = {0, 0, 0};
                mat34_mul(B.r3.world, B.r3.model[B.r3.weapon_bone], wm);
                mat34_point(wm, o, B.hilt);
                mat34_point(wm, B.weapon.axis_tip, B.tip);
                B.blade_ok = 1;
            }
        }
    } else {
        B.blade_ok = 0;
    }
    const int fp_drawn = f->weapon_drawn || f->action == OSK_BODY_ACT_EQUIP || f->action == OSK_BODY_ACT_UNEQUIP ||
                         BH.magic[0] || BH.magic[1] || B.mp[0] != MP_IDLE || B.mp[1] != MP_IDLE ||
                         f->action != OSK_BODY_ACT_NONE;
    const int r1_drawn = f->first_person && !f->hidden && fp_drawn;
    if (B.r1.ok && f->first_person && !f->hidden && (fp_drawn || !B.r1.model_valid)) {
        rig_pose(&B.r1, f, 1, dt);
        /* first person: skeleton placed so that the camera bone sits at the eye, rotated by yaw then pitch */
        f32 cam[3] = {0.f, 0.f, 120.f};
        if (B.r1.cam_bone >= 0) cam[0] = B.r1.model[B.r1.cam_bone][3], cam[1] = B.r1.model[B.r1.cam_bone][7], cam[2] = B.r1.model[B.r1.cam_bone][11];
        f32 cy = cosf(f->yaw), sy = sinf(f->yaw), cp = cosf(f->pitch), spp = sinf(f->pitch);
        /* R = Ryaw * Rpitch: Rpitch about +X (forward +Y tilts to +Z for pitch > 0) */
        f32 R[9] = {cy, sy * cp, -sy * spp, -sy, cy * cp, -cy * spp, 0.f, spp, cp};
        f32 *w = B.r1.world;
        for (int r = 0; r < 3; r++) {
            w[r * 4 + 0] = R[r * 3 + 0];
            w[r * 4 + 1] = R[r * 3 + 1];
            w[r * 4 + 2] = R[r * 3 + 2];
            w[r * 4 + 3] = f->eye[r] - (R[r * 3] * cam[0] + R[r * 3 + 1] * cam[1] + R[r * 3 + 2] * cam[2]);
        }
    }
    /* palettes (frame memory) for the rig that will be drawn */
    BRig *dr = f->first_person ? &B.r1 : &B.r3;
    const int dr_drawn = f->first_person ? r1_drawn : r3_drawn;
    B.st.palette_bones = 0;
    B.st.meshes = B.st.meshes_ready = B.st.meshes_failed = 0;
    for (int k = 0; k < 2; k++) {
        BRig *r = k ? &B.r1 : &B.r3;
        for (u32 m = 0; m < r->skin_count; m++) {
            BSkin *s = &r->skin[m];
            s->pal = NULL;
            if (s->skin_pending) {
                const BSkinCacheEntry *ce = skin_cache_find(r, s->src_key);
                if (ce) {
                    size_t before = B.tracked;
                    skin_populate_from_cache(s, ce);
                    if (B.tracked != before) osk_mem_track(OSK_MEM_ACTORS, (ptrdiff_t)B.tracked - (ptrdiff_t)before);
                }
            }
            B.st.meshes++;
            osk_res_touch(s->res, 1e6f);
            if (!s->skin_pending && osk_res_mesh_gpu(s->res)) B.st.meshes_ready++;
            else if (osk_res_state(s->res) == OSK_RES_FAILED) B.st.meshes_failed++;
            if (r != dr || !dr_drawn || s->skin_pending || !r->model_valid || f->hidden || !osk_res_mesh_gpu(s->res)) continue;
            s->pal = (OskAnimMat34 *)osk_frame_alloc(sizeof(OskAnimMat34) * (s->entries ? s->entries : 1), 16);
            if (!s->pal) continue;
            osk_anim_skin_matrices((const OskAnimMat34 *)r->model, s->entry_skel, (const OskAnimMat34 *)s->entry_inv,
                                   s->entries, s->pal);
            B.st.palette_bones += s->entries;
        }
    }
    if (B.weapon.res) osk_res_touch(B.weapon.res, 1e6f);
    if (B.shield.res) osk_res_touch(B.shield.res, 1e6f);
    body_hands_update(dr); /* M1 */
    B.st.update_us = (u32)(osk_time_us() - t0);
}

/* ------------------------------------------------------------------ draws */
static u8 g_skin[4]; /* OskDrawItem.actor_tint of the player's skin */
void osk_body_set_skin(const u8 rgba[4]) { memcpy(g_skin, rgba, 4); }
void osk_body_set_actor_fade(f32 visibility) {
    if (!isfinite(visibility)) return;
    B.actor_fade = visibility < 0.f ? 0.f : visibility > 1.f ? 1.f : visibility;
}

static u8 g_film[4]; /* what effect shaders lay over the player; [3]: how much of the body they have eaten */
void osk_body_set_film(const u8 rgb[3], u8 less) {
    if (rgb) memcpy(g_film, rgb, 3);
    else memset(g_film, 0, 3);
    g_film[3] = less;
}

static int emit(OskDrawList *out, OskGpuMesh g, const OskResSubmeshInfo *sub, const f32 *w, const f32 *bones) {
    if (out->count >= out->capacity) return 0;
    OskDrawItem *it = &out->items[out->count++];
    memset(it->tint, 0, sizeof it->tint);
    memset(it->actor_tint, 0, sizeof it->actor_tint);
    if (sub->shader == OSK_SHADER_SKIN) memcpy(it->actor_tint, g_skin, 4);
    it->sun_shade = 0; /* T-CHARS3 */
    u16 dither = 0u;
    const f32 there = B.eff_fade * (1.f - (f32)g_film[3] / 255.f);
    const int film = (g_film[0] | g_film[1] | g_film[2]) != 0;
    if (!B.first_person && (there < 0.995f || film)) {
        int df = (int)(there * 254.0f + 0.5f);
        if (df < 1) df = 1;
        if (df > 254) df = 254;
        dither = (u16)df;
        if (film && sub->pass != OSK_PASS_TRANSLUCENT) memcpy(it->tint, g_film, 3), it->tint[3] = 255;
    }
    it->dither_fade = dither;
    it->snow = OSK_DRAW_BODY;
    u32 pass = sub->pass;
    u32 shader = pass == OSK_PASS_TRANSLUCENT ? 0 : sub->shader;
    u32 mat = pass == OSK_PASS_TRANSLUCENT ? 0 : sub->material_sort;
    u32 dd = pass == OSK_PASS_TRANSLUCENT ? 0xFFFFFFu : 0u;
    it->sort_key = ((u64)(pass & 0xFu) << OSK_SORT_PASS_SHIFT) | ((u64)(shader & 0x3Fu) << OSK_SORT_SHADER_SHIFT) |
                   ((u64)(mat & 0x3FFFFFFFu) << OSK_SORT_MATERIAL_SHIFT) | (u64)dd;
    it->mesh = g;
    it->submesh = sub->submesh;
    it->pass = (u8)pass;
    it->lod = 0;
    it->world = w;
    it->bones = bones;
    return 1;
}

/* `drop`: submesh bits left out (issue 4: the scabbard of a drawn weapon, or all but it); `blood`: the weapon blood's
 * alpha (issue #4), 0 = none */
static void emit_static(OskDrawList *out, const BStatic *s, const f32 *rig_world, const f32 *bone, int solid, u32 drop, u8 blood) {
    if (!s->ok || !s->res) return;
    const OskResSubmeshInfo *subs = NULL;
    u32 n = 0;
    OskGpuMesh g = osk_res_mesh_draw_info(s->res, &subs, &n, NULL);
    if (!g) return;
    f32 *w = (f32 *)osk_frame_alloc(12 * sizeof(f32), 16);
    if (!w) return;
    mat34_mul(rig_world, bone, w);
    for (u32 k = 0; k < n; k++)
        if (!(solid && subs[k].pass == OSK_PASS_TRANSLUCENT) && !(subs[k].submesh < 32 && (drop >> subs[k].submesh & 1)) &&
            emit(out, g, &subs[k], w, NULL))
            B.st.draws++;
    const u32 bn = blood ? osk_res_mesh_blood_subs(s->res, &subs) : 0;
    for (u32 k = 0; k < bn; k++)
        if (emit(out, g, &subs[k], w, NULL)) {
            OskDrawItem *it = &out->items[out->count - 1];
            it->tint[0] = it->tint[1] = it->tint[2] = 255, it->tint[3] = blood;
            B.st.draws++;
        }
}

u32 osk_body_shadows(OskShadowCap *out, u32 max) {
    BRig *r = &B.r3;
    if (!B.ok || B.hidden || B.first_person || !r->ok || !r->model_valid) return 0;
    return osk_shadow_rig_caps(&r->shadow, &r->skel, (const f32(*)[12])r->model, r->world, 0, out, max);
}

u32 osk_body_build_draws(const OskFrameView *v, OskDrawList *out) {
    B.st.draws = 0;
    if (!B.ok || !out || B.hidden) return 0;
    u64 t0 = osk_time_us();
    int fp = B.first_person;
    BRig *r = fp ? &B.r1 : &B.r3;
    if (!r->ok || !r->model_valid) return 0;
    if (fp && !B.weapon_drawn && B.action != OSK_BODY_ACT_EQUIP && B.action != OSK_BODY_ACT_UNEQUIP) return 0; /* hide arms while sheathed */
    if (!fp && B.eff_fade <= 0.05f) return 0; /* 3P camera pulled against head: hide opaque body */
    if (!fp && v) { /* out of view or camera inside the 3P body/head capsule (free camera or tight indoor corner) */
        const f32 dx = v->cam_pos[0] - r->world[3], dy = v->cam_pos[1] - r->world[7], dz = v->cam_pos[2] - r->world[11];
        if (dx * dx + dy * dy < 32.f * 32.f && dz >= -16.f && dz <= 155.f) return 0;
        OskFrustum fr;
        const f32 c[3] = {r->world[3], r->world[7], r->world[11] + 70.f};
        osk_frustum_from_matrix(&fr, v->view_proj);
        if (!osk_frustum_sphere(&fr, c, 180.f)) return 0;
    }
    f32 *w = (f32 *)osk_frame_alloc(12 * sizeof(f32), 16);
    if (!w) return 0;
    memcpy(w, r->world, sizeof r->world);
    for (u32 m = 0; m < r->skin_count; m++) {
        BSkin *s = &r->skin[m];
        if (!s->pal) continue;
        const OskResSubmeshInfo *subs = NULL;
        u32 n = 0;
        OskGpuMesh g = osk_res_mesh_draw_info(s->res, &subs, &n, NULL);
        if (!g) continue;
        for (u32 k = 0; k < n; k++) {
            u32 sm = subs[k].submesh;
            if (sm >= s->submesh_count || s->subs[sm].palette_count == 0) continue;
            if (emit(out, g, &subs[k], w, (const f32 *)s->pal[s->subs[sm].palette_first])) B.st.draws++;
        }
    }
    const int bow = B.stance == OSK_STANCE_BOW && !BH.magic[0] && !BH.magic[1];
    const int drawn_or_eq = B.weapon_drawn || B.action == OSK_BODY_ACT_EQUIP || B.action == OSK_BODY_ACT_UNEQUIP;
    int wb = drawn_or_eq ? (bow ? r->shield_bone : r->weapon_bone) : r->sheath_bone; /* a bow is held in the left hand */
    const u32 scb = B.weapon_drawn ? B.weapon.scb : 0; /* issue 4: the blade leaves its scabbard on the hip / back */
    const u8 blood = B.wblood_on ? osk_weapon_blood_alpha(B.wblood_t) : 0; /* issue #4 */
    if (wb >= 0 && !(drawn_or_eq && BH.magic[1])) emit_static(out, &B.weapon, w, r->model[wb], 0, scb, blood); /* M1: spell in hand */
    if (scb && !fp && r->sheath_bone >= 0) emit_static(out, &B.weapon, w, r->model[r->sheath_bone], 0, ~scb, 0);
    if (r->shield_bone >= 0 && (drawn_or_eq || !fp) && !BH.magic[0]) emit_static(out, &B.shield, w, r->model[r->shield_bone], 0, 0, 0);
    if (bow && !fp && r->quiver_bone >= 0) emit_static(out, &B.quiver, w, r->model[r->quiver_bone], 0, 0, 0);
    if (bow && B.weapon_drawn && r->weapon_bone >= 0 && (B.action == OSK_BODY_ACT_BOW_HOLD || (B.action == OSK_BODY_ACT_BOW_DRAW && B.action_t > 0.35f)))
        emit_static(out, &B.arrow, w, r->model[r->weapon_bone], 1, 0, 0);
    B.st.build_us = (u32)(osk_time_us() - t0);
    return B.st.draws;
}
