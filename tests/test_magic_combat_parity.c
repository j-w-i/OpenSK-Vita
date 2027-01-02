/* Skyrim LE parity of magic, combat, archery, afflictions and the two beast forms: all 47 effect archetypes of
 * TESV.exe's table, dual casting, barrier walls, live effect queries, power attack modes, crossbows, arrow recovery,
 * brawls, killmoves, diseases, vampirism, werewolf and Vampire Lord. Synthetic targets and records; the last part
 * reads the converted records.osk when there is one ($OSK_DATA or ~/OpenSK-Vita-data) and is skipped otherwise. */
#include "core_check.h"

#include <math.h>
#include <stddef.h>
#include <string.h>
#include <sys/stat.h>

#include "app/arrows.h"
#include "asset/pak.h"
#include <osk/records.h>
#include "game/blessings.h"
#include "game/perk_engine.h"
#include "game/perks.h"
#include "game/player_combat.h"
#include "game/skills.h"
#include "game/stats.h"
#include "magic/magic.h"
#include "magic/magic_data.h"

#define NEAR(a, b, eps) CHECK(fabsf((f32)(a) - (f32)(b)) <= (eps))
#define DT (1.f / 30.f)
#define FOE 0x1000u
#define ALLY 0x2000u

/* ------------------------------------------------------------------ magic: a world of the player and two actors */
static OskActorValues g_av[3];
static f32 g_res[3][OSK_MAGIC_RES_COUNT], g_level[3], g_moved[3][256];
static u8 g_type[3], g_dead[3];
static const OskPerkOwner *g_owner[3];
static OskMagicSpecialEvent g_ev[64];
static u32 g_ev_id[64], g_ev_n;
static OskMagicHitEvent g_hit[3];
static u32 g_hits[3], g_perks[8], g_perk_n, g_paths;
static f32 g_floor = -1e9f; /* a floor at this height for the raycasts */
static OskMagicRefInfo g_ref;
static u32 g_ref_asked;

static int idx(u32 id) { return id == 0 ? 0 : id == FOE ? 1 : id == ALLY ? 2 : -1; }
static int w_target(void *u, u32 id, OskMagicTargetInfo *o) {
    (void)u;
    const int i = idx(id);
    if (i < 0) return 0;
    o->av = &g_av[i];
    memcpy(o->resist, g_res[i], sizeof o->resist);
    o->dead = (u8)(g_dead[i] || g_av[i].cur[0] <= 0.f);
    o->type_flags = g_type[i];
    o->level = g_level[i];
    o->perks = g_owner[i];
    return 1;
}
static void w_hit(void *u, u32 id, const OskMagicHitEvent *e) {
    (void)u;
    const int i = idx(id);
    if (i >= 0) g_hits[i]++, g_hit[i] = *e;
}
static int w_ray(void *u, const f32 o[3], const f32 d[3], f32 len, f32 *t) {
    (void)u;
    if (d[2] >= -1e-4f || o[2] < g_floor) return 0;
    const f32 k = (g_floor - o[2]) / d[2];
    if (k > len) return 0;
    *t = k;
    return 1;
}
static int w_perk(void *u, u32 perk) {
    (void)u;
    for (u32 i = 0; i < g_perk_n; i++) if (g_perks[i] == perk) return 1;
    return 0;
}
static void w_avmod(void *u, u32 id, s32 av, f32 d) {
    (void)u;
    if (idx(id) >= 0 && av >= 0 && av < 256) g_moved[idx(id)][av] += d;
}
static void w_special(void *u, u32 id, const OskMagicSpecialEvent *e) {
    (void)u;
    if (g_ev_n < 64) g_ev_id[g_ev_n] = id, g_ev[g_ev_n++] = *e;
}
static int w_aim(void *u, u32 kinds, const f32 from[3], const f32 dir[3], f32 range, OskMagicRefInfo *o) {
    (void)u, (void)from, (void)dir;
    g_ref_asked = kinds;
    if (!g_ref.ref || !(g_ref.kind & kinds) || g_ref.dist > range) return 0;
    *o = g_ref;
    return 1;
}
static u32 w_path(void *u, const f32 from[3], f32 (*out)[3], u32 cap) {
    (void)u;
    g_paths++;
    if (cap < 3) return 0;
    for (int k = 0; k < 3; k++) out[0][k] = out[1][k] = out[2][k] = from[k];
    out[1][1] += 460.f;
    out[2][1] += 460.f, out[2][0] += 460.f;
    return 3;
}

static OskMagic M;
static OskCombatCapsule g_caps[2];
static OskMagicFrameIn F;

static void world(void) {
    for (int i = 0; i < 3; i++) osk_av_init(&g_av[i], 100.f, 100.f, 100.f), g_level[i] = 10.f;
    memset(g_res, 0, sizeof g_res), memset(g_moved, 0, sizeof g_moved), memset(g_type, 0, sizeof g_type);
    memset(g_owner, 0, sizeof g_owner), memset(g_dead, 0, sizeof g_dead), memset(g_hits, 0, sizeof g_hits), memset(g_hit, 0, sizeof g_hit);
    g_ev_n = g_perk_n = g_paths = g_ref_asked = 0;
    memset(&g_ref, 0, sizeof g_ref);
    g_floor = -1e9f;
    OskMagicHooks h;
    memset(&h, 0, sizeof h);
    h.target = w_target, h.hit = w_hit, h.raycast = w_ray, h.has_perk = w_perk, h.av_mod = w_avmod, h.special = w_special;
    h.aim_ref = w_aim, h.guide_path = w_path;
    OskMagicGmst g;
    osk_magic_gmst_defaults(&g);
    osk_magic_init(&M, &h, &g);
    const u32 ids[2] = {FOE, ALLY};
    memset(g_caps, 0, sizeof g_caps);
    for (int i = 0; i < 2; i++) g_caps[i].radius = 22.f, g_caps[i].height = 128.f, g_caps[i].id = ids[i];
    g_caps[0].feet[1] = 400.f;
    g_caps[1].feet[0] = 3000.f;
    osk_magic_set_targets(&M, g_caps, ids, 2);
    memset(&F, 0, sizeof F);
    F.dt = DT, F.ready = 1, F.caster_height = 120.f;
    F.caster_av = &g_av[0];
    for (int i = 0; i < 2; i++) F.hand[i][2] = 96.f;
    F.aim_origin[2] = 96.f, F.aim_dir[1] = 1.f;
}
static void run(f32 secs) { for (f32 t = 0.f; t < secs - DT * 0.5f; t += DT) osk_magic_update(&M, &F); }

static OskMagicEffect effect(u8 arch, s16 av, f32 mag, f32 dur, u32 flags) {
    OskMagicEffect e;
    memset(&e, 0, sizeof e);
    e.mgef = 0x100u + arch, e.archetype = arch, e.flags = flags;
    e.av = av, e.second_av = e.resist_av = e.skill = -1;
    e.magnitude = mag, e.duration = dur;
    return e;
}
static OskMagicSpell spell(OskMagicEffect e, u8 cast, u8 delivery) {
    OskMagicSpell s;
    memset(&s, 0, sizeof s);
    s.form_id = 0x900u + e.archetype, s.cast_type = cast, s.delivery = delivery, s.equip = OSK_EQUP_EITHER_HAND;
    s.skill = -1, s.base_cost = 10.f, s.effect_count = 1, s.effects[0] = e;
    return s;
}
static u32 cast_on(const OskMagicSpell *s, u32 caster, u32 target) {
    const f32 pos[3] = {0.f, 400.f, 64.f}, dir[3] = {0.f, 1.f, 0.f};
    return osk_magic_apply_spell_from(&M, s, caster, target, 1.f, pos, dir, 1);
}
static const OskMagicSpecialEvent *event(OskMagicSpecialKind k, int active, u32 *id) {
    for (u32 i = g_ev_n; i-- > 0;)
        if (g_ev[i].kind == k && g_ev[i].active == active) { if (id) *id = g_ev_id[i]; return &g_ev[i]; }
    return NULL;
}
#define HOSTILE (OSK_MGEF_F_HOSTILE | OSK_MGEF_F_DETRIMENTAL)

/* no archetype of the table falls through: each does something to somebody */
static void test_all_archetypes(void) {
    for (u32 a = 0; a < OSK_MGEF_ARCH_COUNT; a++) {
        world();
        OskMagicEffect e = effect((u8)a, OSK_AVI_HEALTH, 50.f, 5.f, 0);
        u32 who = FOE, caster = 0;
        u8 cast = OSK_CAST_FIRE_AND_FORGET;
        e.assoc = 0xABCu;
        if (a == OSK_MGEF_ARCH_REANIMATE || a == OSK_MGEF_ARCH_WEREWOLF_FEED) g_dead[1] = 1;
        if (a == OSK_MGEF_ARCH_GUIDE || a == OSK_MGEF_ARCH_TELEKINESIS || a == OSK_MGEF_ARCH_ACCUMULATE_MAGNITUDE) who = 0;
        if (a == OSK_MGEF_ARCH_ACCUMULATE_MAGNITUDE || a == OSK_MGEF_ARCH_TELEKINESIS || a == OSK_MGEF_ARCH_GRAB_ACTOR) cast = OSK_CAST_CONCENTRATION;
        if (a == OSK_MGEF_ARCH_ABSORB) e.flags = HOSTILE, e.duration = 0.f;
        g_ref.ref = 0x77u, g_ref.kind = a == OSK_MGEF_ARCH_TELEKINESIS ? OSK_MREF_ITEM : OSK_MREF_DOOR, g_ref.dist = 300.f;
        g_ref.lock_level = a == OSK_MGEF_ARCH_OPEN ? 25 : 0;
        const OskMagicSpell s = spell(e, cast, who ? OSK_DELIVERY_AIMED : OSK_DELIVERY_SELF);
        const int lock = a == OSK_MGEF_ARCH_LOCK || a == OSK_MGEF_ARCH_OPEN;
        const u32 n = lock ? osk_magic_apply_to_ref(&M, &s, caster, &g_ref, 0, F.aim_dir) : cast_on(&s, caster, who);
        if (n != 1u) fprintf(stderr, "archetype %u: %u effects\n", a, n);
        CHECK(n == 1u);
        CHECK(M.st.unsupported == 0);
    }
    CHECK(OSK_MGEF_ARCH_COUNT == 47);
}

static void test_new_archetypes(void) {
    u32 id = 0;
    /* 9 Disarm: up to the level of its magnitude */
    world();
    OskMagicSpell s = spell(effect(OSK_MGEF_ARCH_DISARM, -1, 12.f, 0.f, OSK_MGEF_F_HOSTILE), OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_AIMED);
    CHECK(cast_on(&s, 0, FOE) == 1 && event(OSK_MSPEC_DISARM, 1, &id) && id == FOE);
    g_ev_n = 0, g_level[1] = 13.f;
    CHECK(cast_on(&s, 0, FOE) == 0 && !event(OSK_MSPEC_DISARM, 1, NULL));

    /* 10 Command Summoned: only summoned ones; they answer to the caster */
    world();
    s = spell(effect(OSK_MGEF_ARCH_COMMAND_SUMMONED, -1, 15.f, 0.f, 0), OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_AIMED);
    g_type[1] = OSK_MTGT_TYPED;
    CHECK(cast_on(&s, ALLY, FOE) == 0);
    g_type[1] = OSK_MTGT_TYPED | OSK_MTGT_SUMMONED;
    CHECK(cast_on(&s, ALLY, FOE) == 1);
    CHECK(event(OSK_MSPEC_COMMAND, 1, &id) && id == FOE && event(OSK_MSPEC_COMMAND, 1, NULL)->caster == ALLY);
    g_level[1] = 16.f;
    CHECK(cast_on(&s, 0, FOE) == 0);

    /* 13 Darkness: light taken away for a time */
    world();
    s = spell(effect(OSK_MGEF_ARCH_DARKNESS, -1, 40.f, 1.f, 0), OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_SELF);
    NEAR(osk_magic_light_mult(&M, 0), 1.f, 1e-6f);
    CHECK(cast_on(&s, 0, 0) == 1);
    NEAR(osk_magic_light_mult(&M, 0), 0.6f, 1e-5f);
    NEAR(osk_magic_light_mult(&M, FOE), 1.f, 1e-6f);
    run(1.2f);
    NEAR(osk_magic_light_mult(&M, 0), 1.f, 1e-6f);

    /* 14 Night Eye: fades in, a second use ends it */
    world();
    s = spell(effect(OSK_MGEF_ARCH_NIGHT_EYE, -1, 0.f, 60.f, 0), OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_SELF);
    cast_on(&s, 0, 0);
    CHECK(osk_magic_night_eye(&M) == 0.f);
    run(0.25f);
    CHECK(osk_magic_night_eye(&M) > 0.3f && osk_magic_night_eye(&M) < 0.8f);
    run(0.5f);
    NEAR(osk_magic_night_eye(&M), 1.f, 1e-5f);
    cast_on(&s, 0, 0);
    CHECK(event(OSK_MSPEC_NIGHT_EYE, 0, NULL));
    run(0.7f);
    CHECK(osk_magic_night_eye(&M) == 0.f && !M.links);

    /* 15 Lock / 16 Open: up to the magnitude; a lock that needs its key stays shut */
    world();
    s = spell(effect(OSK_MGEF_ARCH_OPEN, -1, 50.f, 0.f, 0), OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_AIMED);
    OskMagicRefInfo door = {0x55u, OSK_MREF_DOOR, 50, {0.f, 100.f, 0.f}, 100.f, 0.f};
    CHECK(osk_magic_apply_to_ref(&M, &s, 0, &door, 0, F.aim_dir) == 1 && event(OSK_MSPEC_OPEN, 1, &id) && id == 0x55u);
    door.lock_level = 75;
    CHECK(osk_magic_apply_to_ref(&M, &s, 0, &door, 0, F.aim_dir) == 0);
    door.lock_level = 255;
    s.effects[0].magnitude = 1000.f;
    CHECK(osk_magic_apply_to_ref(&M, &s, 0, &door, 0, F.aim_dir) == 0);
    s = spell(effect(OSK_MGEF_ARCH_LOCK, -1, 50.f, 0.f, 0), OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_AIMED);
    door.lock_level = 0, door.kind = OSK_MREF_CONTAINER;
    CHECK(osk_magic_apply_to_ref(&M, &s, 0, &door, 0, F.aim_dir) == 1);
    NEAR(event(OSK_MSPEC_LOCK, 1, NULL)->magnitude, 50.f, 1e-5f);
    door.lock_level = 75;
    CHECK(osk_magic_apply_to_ref(&M, &s, 0, &door, 0, F.aim_dir) == 0); /* never weakens a lock */

    /* 15 / 16 cast from the hand go to what the crosshair is on */
    world();
    s = spell(effect(OSK_MGEF_ARCH_OPEN, -1, 50.f, 0.f, 0), OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_AIMED);
    g_ref.ref = 0x56u, g_ref.kind = OSK_MREF_DOOR, g_ref.lock_level = 25, g_ref.dist = 100.f;
    CHECK(osk_magic_equip(&M, OSK_MAGIC_HAND_RIGHT, &s));
    F.held[OSK_MAGIC_HAND_RIGHT] = 1;
    run(0.2f);
    F.held[OSK_MAGIC_HAND_RIGHT] = 0;
    run(0.25f); /* leaves at the release clip's SpellFire_Event, 0.167 s */
    CHECK(event(OSK_MSPEC_OPEN, 1, &id) && id == 0x56u && (g_ref_asked & OSK_MREF_DOOR));

    /* 28 Cure Addiction: ends addictions, leaves the rest */
    world();
    OskMagicSpell skooma = spell(effect(OSK_MGEF_ARCH_VALUE_MOD, OSK_AVI_SPEED_MULT, 10.f, 600.f, OSK_MGEF_F_DETRIMENTAL), OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_SELF);
    skooma.type = OSK_SPEL_ADDICTION;
    OskMagicSpell oak = spell(effect(OSK_MGEF_ARCH_VALUE_MOD, 39, 40.f, 600.f, OSK_MGEF_F_RECOVER), OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_SELF);
    oak.effects[0].mgef = 0x777u;
    cast_on(&skooma, 0, 0), cast_on(&oak, 0, 0);
    NEAR(g_moved[0][OSK_AVI_SPEED_MULT], -10.f, 1e-4f);
    s = spell(effect(OSK_MGEF_ARCH_CURE_ADDICTION, -1, 0.f, 0.f, 0), OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_SELF);
    CHECK(cast_on(&s, 0, 0) == 1);
    NEAR(g_moved[0][OSK_AVI_SPEED_MULT], 0.f, 1e-4f);
    NEAR(osk_magic_av_bonus(&M, 0, 39), 40.f, 1e-4f);
    CHECK(event(OSK_MSPEC_CURE, 1, NULL)->archetype == OSK_MGEF_ARCH_CURE_ADDICTION);

    /* 30 Concussion: the player's camera sways and settles; an actor staggers */
    world();
    f32 sh[3];
    s = spell(effect(OSK_MGEF_ARCH_CONCUSSION, -1, 1.f, 2.f, OSK_MGEF_F_HOSTILE), OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_AIMED);
    CHECK(osk_magic_camera_shake(&M, sh) == 0.f);
    cast_on(&s, FOE, 0);
    run(0.2f);
    CHECK(osk_magic_camera_shake(&M, sh) > 0.5f && fabsf(sh[0]) + fabsf(sh[1]) + fabsf(sh[2]) > 0.f);
    run(2.f);
    CHECK(osk_magic_camera_shake(&M, sh) == 0.f);
    cast_on(&s, 0, FOE);
    CHECK(g_hit[1].archetype == OSK_MGEF_ARCH_STAGGER && g_hit[1].magnitude >= 0.5f);

    /* 31 Value and Parts: the second value (a limb) follows the weight */
    world();
    OskMagicEffect vp = effect(OSK_MGEF_ARCH_VALUE_AND_PARTS, OSK_AVI_HEALTH, 20.f, 0.f, HOSTILE);
    vp.second_av = 80, vp.second_av_weight = 0.5f; /* a limb's condition is no health bar: held as a modifier */
    s = spell(vp, OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_AIMED);
    CHECK(cast_on(&s, 0, FOE) == 1);
    NEAR(g_av[1].cur[OSK_AV_HEALTH], 80.f, 1e-3f);
    NEAR(g_moved[1][80], -10.f, 1e-3f);

    /* 39 Enhance Weapon (Elemental Fury): plain melee weapons only */
    world();
    s = spell(effect(OSK_MGEF_ARCH_ENHANCE_WEAPON, -1, 1.5f, 15.f, 0), OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_SELF);
    cast_on(&s, 0, 0);
    NEAR(osk_magic_weapon_speed_mult(&M, 0, 0, 0), 1.5f, 1e-5f);
    NEAR(osk_magic_weapon_speed_mult(&M, 0, 1, 0), 1.f, 1e-5f);
    NEAR(osk_magic_weapon_speed_mult(&M, 0, 0, 1), 1.f, 1e-5f);
    run(15.1f);
    NEAR(osk_magic_weapon_speed_mult(&M, 0, 0, 0), 1.f, 1e-5f);

    /* 43 Spawn Scripted Ref */
    world();
    OskMagicEffect sp = effect(OSK_MGEF_ARCH_SPAWN_SCRIPTED_REF, -1, 0.f, 10.f, 0);
    sp.assoc = 0x7430Du;
    s = spell(sp, OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_AIMED);
    CHECK(cast_on(&s, 0, FOE) == 1 && event(OSK_MSPEC_SPAWN_REF, 1, NULL)->assoc == 0x7430Du);
    NEAR(event(OSK_MSPEC_SPAWN_REF, 1, NULL)->pos[1], 400.f, 1e-3f);

    /* 44 Disguise: shows a faction until broken */
    world();
    OskMagicEffect dg = effect(OSK_MGEF_ARCH_DISGUISE, -1, 0.f, 60.f, 0);
    dg.assoc = 0xFACu;
    s = spell(dg, OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_SELF);
    u32 fac = 1;
    CHECK(!osk_magic_disguise(&M, 0, &fac) && fac == 0);
    cast_on(&s, 0, 0);
    CHECK(osk_magic_disguise(&M, 0, &fac) && fac == 0xFACu);
    osk_magic_break_disguise(&M, 0);
    CHECK(!osk_magic_disguise(&M, 0, NULL) && event(OSK_MSPEC_DISGUISE, 0, NULL));

    /* 26 Werewolf Feed: the dead only */
    world();
    s = spell(effect(OSK_MGEF_ARCH_WEREWOLF_FEED, -1, 50.f, 0.f, 0), OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_CONTACT);
    CHECK(cast_on(&s, 0, FOE) == 0);
    g_dead[1] = 1;
    CHECK(cast_on(&s, 0, FOE) == 1 && event(OSK_MSPEC_WEREWOLF_FEED, 1, &id) && id == FOE);

    /* 36 Werewolf / 46 Vampire Lord: the same power starts and ends the form; never both */
    world();
    s = spell(effect(OSK_MGEF_ARCH_WEREWOLF, -1, 0.f, 0.f, 0), OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_SELF);
    OskMagicSpell lord = spell(effect(OSK_MGEF_ARCH_VAMPIRE_LORD, -1, 0.f, 0.f, 0), OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_SELF);
    cast_on(&s, 0, 0);
    CHECK(event(OSK_MSPEC_WEREWOLF, 1, NULL) && cast_on(&lord, 0, 0) == 0);
    cast_on(&s, 0, 0);
    CHECK(event(OSK_MSPEC_WEREWOLF, 0, NULL));
    osk_magic_set_forms(&M, 0, 1);
    cast_on(&lord, 0, 0);
    CHECK(event(OSK_MSPEC_VAMPIRE_LORD, 0, NULL) && !event(OSK_MSPEC_VAMPIRE_LORD, 1, NULL));
}

/* 20 Telekinesis, 25 Guide, 45 Grab Actor: held spells that cost magicka while they last */
static void test_held(void) {
    u32 id = 0;
    f32 at[3];
    world();
    OskMagicSpell s = spell(effect(OSK_MGEF_ARCH_TELEKINESIS, -1, 1.f, 0.f, 0), OSK_CAST_CONCENTRATION, OSK_DELIVERY_SELF);
    g_ref.ref = 0x70u, g_ref.kind = OSK_MREF_ITEM, g_ref.dist = 500.f;
    CHECK(osk_magic_equip(&M, OSK_MAGIC_HAND_RIGHT, &s));
    F.held[OSK_MAGIC_HAND_RIGHT] = 1;
    run(1.f);
    CHECK(event(OSK_MSPEC_TELEKINESIS, 1, &id) && id == 0x70u);
    CHECK(osk_magic_telekinesis(&M, at) == 0x70u);
    NEAR(at[1], 500.f, 1.f);
    CHECK(g_av[0].cur[OSK_AV_MAGICKA] < 92.f && g_av[0].cur[OSK_AV_MAGICKA] > 85.f); /* 10 a second */
    u32 grabs = 0;
    for (u32 i = 0; i < g_ev_n; i++) grabs += g_ev[i].kind == OSK_MSPEC_TELEKINESIS;
    CHECK(grabs == 1);
    F.held[OSK_MAGIC_HAND_RIGHT] = 0;
    run(0.2f);
    const OskMagicSpecialEvent *e = event(OSK_MSPEC_TELEKINESIS, 0, &id);
    CHECK(e && id == 0x70u && !osk_magic_telekinesis(&M, NULL));
    NEAR(e->speed, 1000.f, 1e-3f); /* fMagicTelekinesisThrow */
    NEAR(e->damage, 6.f, 1e-3f);   /* (5 + magnitude 1) */
    NEAR(e->dir[1], 1.f, 1e-4f);

    /* Clairvoyance: a trail of points 46 units apart, asked for twice a second at most */
    world();
    s = spell(effect(OSK_MGEF_ARCH_GUIDE, -1, 0.f, 0.f, 0), OSK_CAST_CONCENTRATION, OSK_DELIVERY_SELF);
    osk_magic_equip(&M, OSK_MAGIC_HAND_LEFT, &s);
    F.held[OSK_MAGIC_HAND_LEFT] = 1;
    run(1.f);
    const f32 (*p)[3] = NULL;
    u32 n = osk_magic_guide(&M, &p);
    CHECK(n >= 18 && n <= 20 && g_paths >= 2 && g_paths <= 3);
    for (u32 i = 1; i < n; i++) {
        const f32 dx = p[i][0] - p[i - 1][0], dy = p[i][1] - p[i - 1][1];
        CHECK(fabsf(dx) + fabsf(dy) < 46.5f && fabsf(dx) + fabsf(dy) > 45.5f);
    }
    F.held[OSK_MAGIC_HAND_LEFT] = 0;
    run(10.3f);
    CHECK(osk_magic_guide(&M, NULL) == 0 && event(OSK_MSPEC_GUIDE, 0, NULL));

    /* Vampiric Grip: drawn in to 90 units, unhurt, thrown when let go */
    world();
    s = spell(effect(OSK_MGEF_ARCH_GRAB_ACTOR, -1, 5.f, 0.f, OSK_MGEF_F_HOSTILE), OSK_CAST_CONCENTRATION, OSK_DELIVERY_AIMED);
    s.proj.form = 1, s.proj.type = OSK_PROJ_BEAM, s.proj.range = 750.f, s.proj.radius = 10.f;
    s.base_cost = 1.f;
    osk_magic_equip(&M, OSK_MAGIC_HAND_RIGHT, &s);
    F.held[OSK_MAGIC_HAND_RIGHT] = 1;
    run(0.5f);
    CHECK(event(OSK_MSPEC_GRAB_ACTOR, 1, &id) && id == FOE && osk_magic_grip(&M, at) == FOE);
    const f32 y0 = at[1];
    run(1.f);
    osk_magic_grip(&M, at);
    NEAR(y0 - at[1], 100.f, 5.f); /* fMagicGrabActorDrawSpeed */
    run(3.f);
    osk_magic_grip(&M, at);
    NEAR(at[1], 90.f, 1.f); /* fMagicGrabActorMinDistance */
    CHECK(g_av[1].cur[OSK_AV_HEALTH] == g_av[1].base[OSK_AV_HEALTH]);
    F.held[OSK_MAGIC_HAND_RIGHT] = 0;
    run(0.1f);
    e = event(OSK_MSPEC_GRAB_ACTOR, 0, &id);
    CHECK(e && id == FOE && e->speed > 100.f && e->damage >= 0.f && e->dir[1] > 0.99f && !osk_magic_grip(&M, NULL));

    /* as the spell is: cast on oneself, it seizes who is in front of the crosshair */
    world();
    s = spell(effect(OSK_MGEF_ARCH_GRAB_ACTOR, -1, 1.f, 0.f, 0), OSK_CAST_CONCENTRATION, OSK_DELIVERY_SELF);
    s.base_cost = 1.f;
    osk_magic_equip(&M, OSK_MAGIC_HAND_LEFT, &s);
    F.held[OSK_MAGIC_HAND_LEFT] = 1;
    run(0.5f);
    CHECK(osk_magic_grip(&M, at) == FOE && osk_magic_actor_has_effect(&M, 0, s.effects[0].mgef));
    F.held[OSK_MAGIC_HAND_LEFT] = 0;
    run(0.1f);
    CHECK(!osk_magic_grip(&M, NULL) && !osk_magic_actor_has_effect(&M, 0, s.effects[0].mgef));
}

/* ------------------------------------------------------------------ what each archetype does to the world */
static void test_status_archetypes(void) {
    u32 id = 0;
    OskMagicSpell s;
    const OskMagicSpecialEvent *e;

    /* 2 Dispel: takes back the spells that cost little enough for its magnitude; dearer ones, powers and other actors keep theirs */
    world();
    OskMagicSpell weak = spell(effect(OSK_MGEF_ARCH_VALUE_MOD, 39, 40.f, 60.f, OSK_MGEF_F_RECOVER), OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_SELF);
    OskMagicSpell strong = spell(effect(OSK_MGEF_ARCH_VALUE_MOD, 39, 100.f, 60.f, OSK_MGEF_F_RECOVER), OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_SELF);
    strong.effects[0].mgef = 0x701u;
    weak.base_cost = 250.f, strong.base_cost = 251.f; /* fMagicDispelMagnitudeMult: 5 of cost for each point */
    cast_on(&weak, FOE, FOE), cast_on(&strong, FOE, FOE), cast_on(&weak, ALLY, ALLY);
    NEAR(g_moved[1][39], 140.f, 1e-3f);
    s = spell(effect(OSK_MGEF_ARCH_DISPEL, -1, 50.f, 0.f, 0), OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_AIMED);
    CHECK(cast_on(&s, 0, FOE) == 1 && event(OSK_MSPEC_DISPEL, 1, &id) && id == FOE);
    NEAR(g_moved[1][39], 100.f, 1e-3f);
    NEAR(g_moved[2][39], 40.f, 1e-3f);
    CHECK(osk_magic_gmst_set(&M.gmst, "fMagicDispelMagnitudeMult", 6.f));
    cast_on(&s, 0, FOE);
    NEAR(g_moved[1][39], 0.f, 1e-3f);
    weak.type = OSK_SPEL_LESSER_POWER; /* not a spell */
    cast_on(&weak, FOE, FOE), cast_on(&s, 0, FOE);
    NEAR(g_moved[1][39], 40.f, 1e-3f);

    /* 8 Frenzy, 38 Rally: up to the level of the magnitude, for the duration, ends with an event */
    static const u8 mind[2] = {OSK_MGEF_ARCH_FRENZY, OSK_MGEF_ARCH_RALLY};
    for (int i = 0; i < 2; i++) {
        world();
        s = spell(effect(mind[i], -1, 10.f, 2.f, 0), OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_AIMED);
        g_level[1] = 11.f;
        CHECK(cast_on(&s, 0, FOE) == 0 && !osk_magic_has_status(&M, FOE, mind[i]) && !event(OSK_MSPEC_ILLUSION, 1, NULL));
        g_level[1] = 10.f;
        CHECK(cast_on(&s, 0, FOE) == 1 && osk_magic_has_status(&M, FOE, mind[i]));
        e = event(OSK_MSPEC_ILLUSION, 1, &id);
        CHECK(e && id == FOE && e->archetype == mind[i]);
        NEAR(e ? e->duration : 0.f, 2.f, 1e-4f);
        run(1.9f);
        CHECK(osk_magic_has_status(&M, FOE, mind[i]));
        run(0.2f);
        e = event(OSK_MSPEC_ILLUSION, 0, &id);
        CHECK(!osk_magic_has_status(&M, FOE, mind[i]) && e && id == FOE && e->archetype == mind[i]);
    }

    /* 24 Turn Undead, 42 Banish: the right creature only, up to the level; banishing is done at once */
    static const struct { u8 arch, type; OskMagicSpecialKind kind; } turn[2] = {
        {OSK_MGEF_ARCH_TURN_UNDEAD, OSK_MTGT_UNDEAD, OSK_MSPEC_TURN_UNDEAD}, {OSK_MGEF_ARCH_BANISH, OSK_MTGT_SUMMONED, OSK_MSPEC_BANISH}};
    for (int i = 0; i < 2; i++) {
        world();
        s = spell(effect(turn[i].arch, -1, 10.f, 3.f, OSK_MGEF_F_HOSTILE), OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_AIMED);
        g_type[1] = OSK_MTGT_TYPED;
        CHECK(cast_on(&s, 0, FOE) == 0 && !event(turn[i].kind, 1, NULL));
        g_type[1] = (u8)(OSK_MTGT_TYPED | turn[i].type);
        g_level[1] = 10.5f;
        CHECK(cast_on(&s, 0, FOE) == 0 && !event(turn[i].kind, 1, NULL));
        g_level[1] = 10.f;
        CHECK(cast_on(&s, 0, FOE) == 1 && event(turn[i].kind, 1, &id) && id == FOE);
        CHECK(osk_magic_has_status(&M, FOE, turn[i].arch) == (i == 0));
        run(3.1f);
        CHECK((event(turn[i].kind, 0, NULL) != NULL) == (i == 0) && M.active_n == 0);
    }

    /* 11 Invisibility: lasts, and the next spell or an attack ends it */
    world();
    s = spell(effect(OSK_MGEF_ARCH_INVISIBILITY, -1, 0.f, 20.f, 0), OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_SELF);
    cast_on(&s, 0, 0);
    CHECK(osk_magic_has_status(&M, 0, OSK_MGEF_ARCH_INVISIBILITY));
    NEAR(event(OSK_MSPEC_INVISIBILITY, 1, NULL)->duration, 20.f, 1e-4f);
    run(19.5f);
    CHECK(osk_magic_has_status(&M, 0, OSK_MGEF_ARCH_INVISIBILITY) && !event(OSK_MSPEC_INVISIBILITY, 0, NULL));
    run(0.7f);
    CHECK(!osk_magic_has_status(&M, 0, OSK_MGEF_ARCH_INVISIBILITY) && event(OSK_MSPEC_INVISIBILITY, 0, NULL));
    cast_on(&s, 0, 0), cast_on(&s, FOE, FOE);
    OskMagicSpell heal_self = spell(effect(OSK_MGEF_ARCH_VALUE_MOD, OSK_AVI_HEALTH, 10.f, 0.f, 0), OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_SELF);
    osk_magic_equip(&M, OSK_MAGIC_HAND_RIGHT, &heal_self);
    F.held[OSK_MAGIC_HAND_RIGHT] = 1;
    run(1.f);
    F.held[OSK_MAGIC_HAND_RIGHT] = 0;
    run(0.45f); /* a self spell leaves at SpellFire 0.367 s */
    CHECK(!osk_magic_has_status(&M, 0, OSK_MGEF_ARCH_INVISIBILITY));
    CHECK(osk_magic_has_status(&M, FOE, OSK_MGEF_ARCH_INVISIBILITY));
    osk_magic_break_invisibility(&M, FOE);
    CHECK(!osk_magic_has_status(&M, FOE, OSK_MGEF_ARCH_INVISIBILITY));

    /* 17 Bound Weapon: the conjured weapon is named, and taken away when the time is up */
    world();
    OskMagicEffect b = effect(OSK_MGEF_ARCH_BOUND_WEAPON, -1, 0.f, 2.f, 0);
    b.assoc = 0x424F7u;
    s = spell(b, OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_SELF);
    CHECK(cast_on(&s, 0, 0) == 1);
    e = event(OSK_MSPEC_BOUND_WEAPON, 1, &id);
    CHECK(e && id == 0 && e->assoc == 0x424F7u);
    NEAR(e ? e->duration : 0.f, 2.f, 1e-4f);
    run(1.9f);
    CHECK(!event(OSK_MSPEC_BOUND_WEAPON, 0, NULL));
    run(0.2f);
    e = event(OSK_MSPEC_BOUND_WEAPON, 0, NULL);
    CHECK(e && e->assoc == 0x424F7u);

    /* 19 Detect Life: the living within its area, not the dead nor what is too far */
    world();
    OskMagicEffect d = effect(OSK_MGEF_ARCH_DETECT_LIFE, -1, 0.f, 5.f, 0);
    d.area = 100, d.gate.on = 1, d.gate.deny = OSK_MTGT_UNDEAD;
    s = spell(d, OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_SELF);
    CHECK(!osk_magic_detects(&M, OSK_MTGT_TYPED, 0, 100.f));
    CHECK(cast_on(&s, 0, 0) == 1);
    CHECK(osk_magic_detects(&M, OSK_MTGT_TYPED, 0, 2133.f) && !osk_magic_detects(&M, OSK_MTGT_TYPED, 0, 2134.f));
    CHECK(!osk_magic_detects(&M, OSK_MTGT_TYPED | OSK_MTGT_UNDEAD, 0, 100.f));
    run(5.1f);
    CHECK(!osk_magic_detects(&M, OSK_MTGT_TYPED, 0, 100.f));

    /* 22 Reanimate: the dead up to the level, for the duration */
    world();
    s = spell(effect(OSK_MGEF_ARCH_REANIMATE, -1, 10.f, 2.f, 0), OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_AIMED);
    CHECK(cast_on(&s, 0, FOE) == 0);
    g_dead[1] = 1, g_level[1] = 11.f;
    CHECK(cast_on(&s, 0, FOE) == 0 && !event(OSK_MSPEC_REANIMATE, 1, NULL));
    g_level[1] = 10.f;
    CHECK(cast_on(&s, 0, FOE) == 1 && event(OSK_MSPEC_REANIMATE, 1, &id) && id == FOE);
    g_dead[1] = 0; /* it walks again */
    run(2.1f);
    CHECK(event(OSK_MSPEC_REANIMATE, 0, &id) && id == FOE);

    /* 23 Soul Trap: the mark is there when the target dies in time, and gone after it */
    world();
    s = spell(effect(OSK_MGEF_ARCH_SOUL_TRAP, -1, 0.f, 3.f, OSK_MGEF_F_HOSTILE), OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_AIMED);
    CHECK(cast_on(&s, 0, FOE) == 1 && event(OSK_MSPEC_SOUL_TRAP, 1, &id) && id == FOE && event(OSK_MSPEC_SOUL_TRAP, 1, NULL)->caster == 0);
    run(2.8f);
    g_dead[1] = 1;
    CHECK(osk_magic_has_status(&M, FOE, OSK_MGEF_ARCH_SOUL_TRAP) && !osk_magic_has_status(&M, ALLY, OSK_MGEF_ARCH_SOUL_TRAP));
    run(0.3f);
    CHECK(!osk_magic_has_status(&M, FOE, OSK_MGEF_ARCH_SOUL_TRAP));

    /* 27 Cure Paralysis, 29 Cure Poison: end that and nothing else */
    world();
    OskMagicSpell para = spell(effect(OSK_MGEF_ARCH_PARALYSIS, -1, 0.f, 30.f, OSK_MGEF_F_HOSTILE), OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_AIMED);
    OskMagicSpell venom = spell(effect(OSK_MGEF_ARCH_VALUE_MOD, OSK_AVI_HEALTH, 2.f, 30.f, HOSTILE), OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_AIMED);
    OskMagicSpell burn = venom;
    venom.type = OSK_SPEL_POISON, burn.form_id = 0x990u, burn.effects[0].mgef = 0x991u;
    cast_on(&para, 0, FOE), cast_on(&venom, 0, FOE), cast_on(&burn, 0, FOE);
    run(1.f);
    NEAR(g_av[1].cur[OSK_AV_HEALTH], 96.f, 0.2f);
    s = spell(effect(OSK_MGEF_ARCH_CURE_PARALYSIS, -1, 0.f, 0.f, 0), OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_AIMED);
    CHECK(cast_on(&s, 0, FOE) == 1 && event(OSK_MSPEC_PARALYZE, 0, &id) && id == FOE);
    CHECK(!osk_magic_has_status(&M, FOE, OSK_MGEF_ARCH_PARALYSIS) && osk_magic_actor_has_spell(&M, FOE, venom.form_id));
    cast_on(&para, 0, FOE);
    s = spell(effect(OSK_MGEF_ARCH_CURE_POISON, -1, 0.f, 0.f, 0), OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_AIMED);
    CHECK(cast_on(&s, 0, FOE) == 1 && event(OSK_MSPEC_CURE, 1, NULL)->archetype == OSK_MGEF_ARCH_CURE_POISON);
    CHECK(osk_magic_has_status(&M, FOE, OSK_MGEF_ARCH_PARALYSIS));
    CHECK(!osk_magic_actor_has_effect(&M, FOE, venom.effects[0].mgef) && osk_magic_actor_has_effect(&M, FOE, 0x991u));
    const f32 hp = g_av[1].cur[OSK_AV_HEALTH];
    run(1.f);
    NEAR(hp - g_av[1].cur[OSK_AV_HEALTH], 2.f, 0.1f); /* only the burn is left */

    /* 35 Cloak: every half second its own spell reaches who is within its magnitude in feet, not who is outside */
    world();
    OskMagicEffect c = effect(OSK_MGEF_ARCH_CLOAK, OSK_AVI_HEALTH, 10.f, 3.f, OSK_MGEF_F_HOSTILE);
    c.assoc = 0x2B385u;
    s = spell(c, OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_SELF);
    g_caps[0].feet[1] = 213.f, g_caps[1].feet[0] = 214.f; /* 10 ft = 213.3 units */
    const u32 ids[2] = {FOE, ALLY};
    osk_magic_set_targets(&M, g_caps, ids, 2);
    cast_on(&s, 0, 0);
    int reached = 0;
    for (int half = 0; half < 10; half++) {
        g_ev_n = 0;
        run(0.5f);
        const OskMagicSpecialEvent *t = event(OSK_MSPEC_CLOAK_TICK, 1, &id);
        reached += t && id == FOE && t->assoc == 0x2B385u && t->caster == 0 && t->magnitude == 0.5f;
    }
    CHECK(reached == 6); /* three seconds in all */
    NEAR(g_av[1].cur[OSK_AV_HEALTH], 100.f, 1e-4f); /* (what it does is that spell's) */

    /* 40 Spawn Hazard: burns who stands in it for its lifetime, once every interval */
    world();
    OskMagicSpell burning = spell(effect(OSK_MGEF_ARCH_VALUE_MOD, OSK_AVI_HEALTH, 5.f, 0.f, HOSTILE), OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_AIMED);
    OskMagicHazardDef hz;
    memset(&hz, 0, sizeof hz);
    hz.form = 0x55u, hz.radius = 100.f, hz.lifetime = 2.f, hz.interval = 0.5f, hz.payload = burning;
    OskMagicEffect he = effect(OSK_MGEF_ARCH_SPAWN_HAZARD, -1, 0.f, 0.f, 0);
    he.assoc = 0x55u;
    s = spell(he, OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_AIMED);
    s.hazard = &hz;
    CHECK(cast_on(&s, 0, FOE) == 1 && M.hazard_n == 1 && event(OSK_MSPEC_HAZARD, 1, NULL)->assoc == 0x55u);
    NEAR(M.hazard[0].pos[1], 400.f, 1e-3f);
    run(1.9f);
    CHECK(g_av[1].cur[OSK_AV_HEALTH] <= 85.f && g_av[1].cur[OSK_AV_HEALTH] >= 80.f && M.hazard_n == 1);
    NEAR(g_av[2].cur[OSK_AV_HEALTH], 100.f, 1e-4f);
    run(0.2f);
    CHECK(M.hazard_n == 0);

    /* 41 Etherealize: no hostile magic gets through while it lasts, a friendly spell does */
    world();
    s = spell(effect(OSK_MGEF_ARCH_ETHEREALIZE, -1, 0.f, 2.f, 0), OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_SELF);
    OskMagicSpell bolt = spell(effect(OSK_MGEF_ARCH_VALUE_MOD, OSK_AVI_HEALTH, 30.f, 0.f, HOSTILE), OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_AIMED);
    cast_on(&s, 0, 0);
    CHECK(event(OSK_MSPEC_ETHEREALIZE, 1, NULL) && cast_on(&bolt, FOE, 0) == 0);
    NEAR(g_av[0].cur[OSK_AV_HEALTH], 100.f, 1e-4f);
    g_av[0].cur[OSK_AV_HEALTH] = 50.f;
    CHECK(cast_on(&heal_self, ALLY, 0) == 1);
    NEAR(g_av[0].cur[OSK_AV_HEALTH], 60.f, 1e-4f);
    run(2.1f);
    CHECK(event(OSK_MSPEC_ETHEREALIZE, 0, NULL) && cast_on(&bolt, FOE, 0) == 1);
    NEAR(g_av[0].cur[OSK_AV_HEALTH], 30.f, 1e-3f);
}

/* 34 Peak Value Modifier: of the effects with one keyword on one value the strongest counts */
static OskMagicSpell peak(u32 form, u32 keyword, s16 av, f32 mag, f32 dur) {
    OskMagicEffect e = effect(OSK_MGEF_ARCH_PEAK_VALUE_MOD, av, mag, dur, OSK_MGEF_F_RECOVER);
    e.assoc = keyword, e.mgef = form + 1u;
    OskMagicSpell s = spell(e, OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_SELF);
    s.form_id = form;
    return s;
}
static void test_peak(void) {
    enum { ARMOR = 0x1EA72u, OTHER = 0x1EA73u };
    const OskMagicSpell oak = peak(0x100u, ARMOR, 39, 40.f, 6.f), iron = peak(0x200u, ARMOR, 39, 80.f, 3.f), stone = peak(0x300u, ARMOR, 39, 60.f, 4.f);

    /* the stronger takes over, the weaker runs on and comes back */
    world();
    cast_on(&oak, 0, 0);
    NEAR(g_moved[0][39], 40.f, 1e-3f);
    cast_on(&iron, 0, 0);
    NEAR(g_moved[0][39], 80.f, 1e-3f);
    cast_on(&stone, 0, 0);
    NEAR(g_moved[0][39], 80.f, 1e-3f);
    NEAR(osk_magic_av_bonus(&M, 0, 39), 80.f, 1e-3f);
    CHECK(osk_magic_actor_has_spell(&M, 0, oak.form_id) && osk_magic_actor_has_spell(&M, 0, stone.form_id));
    run(3.2f);
    NEAR(g_moved[0][39], 60.f, 1e-3f);
    run(1.f);
    NEAR(g_moved[0][39], 40.f, 1e-3f);
    NEAR(osk_magic_av_bonus(&M, 0, 39), 40.f, 1e-3f);
    run(2.f);
    NEAR(g_moved[0][39], 0.f, 1e-3f);
    CHECK(M.active_n == 0);

    /* the weaker one that ended meanwhile does not come back; casting the same spell again renews it, no more */
    world();
    const OskMagicSpell brief = peak(0x400u, ARMOR, 39, 70.f, 1.f);
    cast_on(&brief, 0, 0), cast_on(&iron, 0, 0), cast_on(&iron, 0, 0);
    NEAR(g_moved[0][39], 80.f, 1e-3f);
    run(2.f);
    cast_on(&iron, 0, 0);
    run(2.5f);
    NEAR(g_moved[0][39], 80.f, 1e-3f);
    run(0.7f);
    NEAR(g_moved[0][39], 0.f, 1e-3f);

    /* flag 0x100 (a shrine's blessing, a cloak): what another spell left with a keyword of its own goes, the rest stays */
    world();
    OskMagicSpell arkay = peak(0x110u, 0u, 24, 25.f, 60.f), kynareth = peak(0x120u, 0u, 26, 25.f, 60.f), alone = peak(0x130u, 0u, 25, 25.f, 60.f);
    arkay.effects[0].flags |= OSK_MGEF_F_ONE_OF_KIND, kynareth.effects[0].flags |= OSK_MGEF_F_ONE_OF_KIND;
    arkay.effects[0].keywords[0] = kynareth.effects[0].keywords[0] = 0xFB98Cu, alone.effects[0].keywords[0] = 0xB62E4u;
    arkay.effects[0].keyword_n = kynareth.effects[0].keyword_n = alone.effects[0].keyword_n = 1;
    cast_on(&arkay, 0, 0), cast_on(&alone, 0, 0), cast_on(&arkay, FOE, FOE), cast_on(&kynareth, 0, 0), run(0.1f);
    CHECK(!osk_magic_actor_has_spell(&M, 0, arkay.form_id) && osk_magic_actor_has_spell(&M, FOE, arkay.form_id));
    CHECK(osk_magic_actor_has_spell(&M, 0, kynareth.form_id) && osk_magic_actor_has_spell(&M, 0, alone.form_id));
    cast_on(&kynareth, 0, 0), run(0.1f);
    CHECK(osk_magic_actor_has_spell(&M, 0, kynareth.form_id));

    /* another keyword, value or actor, or no keyword at all: they add up */
    world();
    const OskMagicSpell k2 = peak(0x500u, OTHER, 39, 10.f, 9.f), v2 = peak(0x600u, ARMOR, 40, 7.f, 9.f);
    OskMagicSpell n1 = peak(0x700u, 0u, 39, 1.f, 9.f), n2 = peak(0x800u, 0u, 39, 2.f, 9.f);
    n2.effects[0].mgef = n1.effects[0].mgef; /* one effect out of two spells */
    cast_on(&oak, 0, 0), cast_on(&k2, 0, 0), cast_on(&v2, 0, 0), cast_on(&iron, FOE, FOE);
    NEAR(g_moved[0][39], 50.f, 1e-3f);
    NEAR(g_moved[0][40], 7.f, 1e-3f);
    NEAR(g_moved[1][39], 80.f, 1e-3f);
    cast_on(&n1, 0, 0), cast_on(&n2, 0, 0);
    NEAR(g_moved[0][39], 53.f, 1e-3f);

    /* a drain of a greater size beats a fortify, sign and all */
    world();
    OskMagicSpell drain = peak(0x900u, ARMOR, 39, 50.f, 1.f);
    drain.effects[0].flags |= OSK_MGEF_F_DETRIMENTAL;
    cast_on(&oak, 0, 0), cast_on(&drain, 0, 0);
    NEAR(g_moved[0][39], -50.f, 1e-3f);
    run(1.1f);
    NEAR(g_moved[0][39], 40.f, 1e-3f);

    /* fortified health: the bar grows by the difference only, and no more than fits is left at the end */
    world();
    const OskMagicSpell h20 = peak(0xA00u, ARMOR, OSK_AVI_HEALTH, 20.f, 9.f), h50 = peak(0xB00u, ARMOR, OSK_AVI_HEALTH, 50.f, 1.f);
    cast_on(&h20, 0, 0);
    g_av[0].cur[OSK_AV_HEALTH] = 60.f;
    cast_on(&h50, 0, 0);
    NEAR(g_av[0].base[OSK_AV_HEALTH], 150.f, 1e-3f);
    NEAR(g_av[0].cur[OSK_AV_HEALTH], 90.f, 1e-3f);
    g_av[0].cur[OSK_AV_HEALTH] = 150.f;
    run(1.1f);
    NEAR(g_av[0].base[OSK_AV_HEALTH], 120.f, 1e-3f);
    NEAR(g_av[0].cur[OSK_AV_HEALTH], 120.f, 1e-3f);

    /* Dispel reads the waiting one's own strength and lets it take over */
    world();
    cast_on(&oak, 0, 0), cast_on(&stone, 0, 0), cast_on(&iron, 0, 0);
    CHECK(osk_magic_dispel(&M, 0, 50.f) == 1);
    NEAR(g_moved[0][39], 80.f, 1e-3f);
    run(3.1f);
    NEAR(g_moved[0][39], 60.f, 1e-3f);
    cast_on(&iron, 0, 0);
    CHECK(osk_magic_dispel(&M, 0, 0.f) == 2);
    NEAR(g_moved[0][39], 0.f, 1e-3f);

    /* a saved game keeps who waits and who counts */
    cast_on(&oak, 0, 0), cast_on(&iron, 0, 0);
    OskMagicSave sv, back;
    osk_magic_save_fill(&M, NULL, 0, &sv);
    CHECK(sv.active_count == 2 && osk_magic_save_parse(&sv, sizeof sv, &back));
    world();
    osk_magic_save_apply(&M, &back, NULL);
    NEAR(g_moved[0][39], 80.f, 1e-3f);
    run(3.2f);
    NEAR(g_moved[0][39], 40.f, 1e-3f);
    run(3.f);
    NEAR(g_moved[0][39], 0.f, 1e-3f);
}

/* ------------------------------------------------------------------ the player's perk entries on spells (PRKE) */
enum { PK_COST = 0xC1, PK_MAG, PK_DUR, PK_QUIET, PK_N = 4 };
static int only_subject(void *u, const OskRecCond *c, u32 subject) { (void)u; return osk_perk_cond_compare(c, subject == c->param1, c->value.f); }
/* A 'PRKE' table in memory: four perks of one multiplying entry each; the condition is on tab `tab`: subject == only. */
static const void *perk_table(void) {
    static const struct { u8 ep, tab; f32 v; u32 only; } k[PK_N] = {
        {OSK_EP_MOD_SPELL_COST, 1, 0.5f, 0x900u}, {OSK_EP_MOD_SPELL_MAGNITUDE, 2, 1.25f, FOE},
        {OSK_EP_MOD_SPELL_DURATION, 1, 1.5f, 0x900u}, {OSK_EP_MOD_SPELL_CASTING_SOUND_EVENT, 1, 0.f, 0x900u}};
    static struct {
        OskRecTableHeader h;
        u32 keys[PK_N];
        OskRecPerkEntries rows[PK_N];
        u32 lists[PK_N * (8 + 9) + 8];
    } t;
    memset(&t, 0, sizeof t);
    t.h.magic = OSK_RECORDS_MAGIC, t.h.version = OSK_RECORDS_VERSION, t.h.rec_type = OSK_FOURCC('P', 'R', 'K', 'E');
    t.h.count = PK_N, t.h.row_size = sizeof t.rows[0];
    t.h.keys_offset = (u32)((u8 *)t.keys - (u8 *)&t), t.h.rows_offset = (u32)((u8 *)t.rows - (u8 *)&t), t.h.lists_offset = (u32)((u8 *)t.lists - (u8 *)&t);
    t.h.lists_count = sizeof t.lists / 4;
    CHECK(sizeof(OskRecPerkEntry) == 32 && sizeof(OskRecPerkCond) == 36);
    for (u32 i = 0; i < PK_N; i++) {
        OskRecPerkEntry e;
        OskRecPerkCond c;
        memset(&e, 0, sizeof e), memset(&c, 0, sizeof c);
        e.type = OSK_PERK_ENTRY_POINT, e.entry_point = k[i].ep, e.function = OSK_EPF_MULTIPLY, e.value[0] = k[i].v;
        e.cond_tabs = (u8)osk_perk_ep_tabs(k[i].ep), e.cond_count = 1;
        c.tab = k[i].tab, c.cond.op = OSK_COND_EQ, c.cond.param1 = k[i].only, c.cond.value.f = 1.f;
        memcpy(t.lists + i * 8, &e, sizeof e);
        memcpy(t.lists + (4 + i) * 9, &c, sizeof c); /* entries end at word 32, conditions start at word 36 */
        t.keys[i] = PK_COST + i;
        t.rows[i].entries.first = i, t.rows[i].entries.count = 1;
        t.rows[i].conds.first = 4 + i, t.rows[i].conds.count = 1;
    }
    return &t;
}
static void test_perk_entries(void) {
    static const OskPerkFns fns = {.cond = only_subject};
    OskPerkActive act[8];
    u32 perks[8];
    OskPerkOwner o;
    osk_perks_init(&o, 0x14, perk_table(), &fns, act, 8, perks, 8);
    OskMagicSpell s = spell(effect(OSK_MGEF_ARCH_VALUE_MOD, 39, 40.f, 10.f, OSK_MGEF_F_RECOVER), OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_AIMED), other;
    CHECK(s.form_id == 0x900u);
    s.base_cost = 100.f, s.skill = OSK_AVI_ALTERATION;
    other = s, other.form_id = 0x901u;
    const OskMagicActive *a[2];

    /* 38 cost, 55 sound: entries without a perk change nothing; the condition is on the spell */
    world();
    osk_magic_set_perks(&M, &o);
    NEAR(osk_magic_spell_cost(&M, &s, 0.f), 100.f, 1e-3f);
    NEAR(osk_magic_cast_loudness(&M, &s, 60.f), 60.f, 1e-4f);
    for (u32 i = 0; i < PK_N; i++) CHECK(osk_perks_add(&o, PK_COST + i, 0) && osk_perks_entry_count(&o, i == 0 ? 38 : i == 1 ? 29 : i == 2 ? 30 : 55) == 1);
    NEAR(osk_magic_spell_cost(&M, &s, 0.f), 50.f, 1e-3f);
    NEAR(osk_magic_spell_cost(&M, &other, 0.f), 100.f, 1e-3f);
    NEAR(osk_magic_cast_loudness(&M, &s, 60.f), 0.f, 1e-4f);
    NEAR(osk_magic_cast_loudness(&M, &other, 60.f), 60.f, 1e-4f);
    /* 29 magnitude: on this target; 30 duration: of this spell */
    cast_on(&s, 0, FOE), cast_on(&other, 0, ALLY);
    CHECK(osk_magic_actor_effects(&M, FOE, a, 2) == 1);
    NEAR(a[0]->magnitude, 50.f, 1e-3f);
    NEAR(a[0]->remaining, 15.f, 1e-3f);
    NEAR(g_moved[1][39], 50.f, 1e-3f);
    CHECK(osk_magic_actor_effects(&M, ALLY, a, 2) == 1);
    NEAR(a[0]->magnitude, 40.f, 1e-3f);
    NEAR(a[0]->remaining, 10.f, 1e-3f);
    /* the player's, not another caster's */
    world();
    osk_magic_set_perks(&M, &o);
    cast_on(&s, ALLY, FOE);
    NEAR(g_moved[1][39], 40.f, 1e-3f);

    /* with entries the same perks asked by name do not count twice; without them they do count */
    world();
    g_perks[g_perk_n++] = OSK_PERK_STABILITY, g_perks[g_perk_n++] = OSK_PERK_QUIET_CASTING;
    cast_on(&s, 0, FOE);
    osk_magic_actor_effects(&M, FOE, a, 2);
    NEAR(a[0]->remaining, 15.f, 1e-3f);
    NEAR(a[0]->magnitude, 40.f, 1e-3f);
    NEAR(osk_magic_cast_loudness(&M, &other, 60.f), 0.f, 1e-4f);
    osk_magic_set_perks(&M, &o);
    cast_on(&s, 0, FOE);
    osk_magic_actor_effects(&M, FOE, a, 2);
    NEAR(a[0]->remaining, 15.f, 1e-3f);
    NEAR(osk_magic_cast_loudness(&M, &other, 60.f), 60.f, 1e-4f);
}

/* ------------------------------------------------------------------ settings: the default, and that the number is used */
static f32 tk_drop(const char *set, f32 v, f32 dist, int dual, int what) { /* what: 0 distance, 1 damage, 2 speed; < 0 nothing held */
    world();
    if (set) CHECK(osk_magic_gmst_set(&M.gmst, set, v));
    OskMagicSpell s = spell(effect(OSK_MGEF_ARCH_TELEKINESIS, -1, 1.f, 0.f, 0), OSK_CAST_CONCENTRATION, OSK_DELIVERY_SELF);
    s.skill = OSK_AVI_ALTERATION;
    g_ref.ref = 0x70u, g_ref.kind = OSK_MREF_ITEM, g_ref.dist = dist;
    if (dual) g_perks[g_perk_n++] = osk_perk_dual_cast_for_skill(OSK_AVI_ALTERATION), osk_magic_equip(&M, OSK_MAGIC_HAND_LEFT, &s);
    osk_magic_equip(&M, OSK_MAGIC_HAND_RIGHT, &s);
    F.held[OSK_MAGIC_HAND_RIGHT] = 1, F.held[OSK_MAGIC_HAND_LEFT] = (u8)dual;
    run(0.5f);
    f32 at[3] = {0.f, 0.f, 0.f};
    if (!osk_magic_telekinesis(&M, at)) return -1.f;
    if (!what) return at[1];
    F.held[0] = F.held[1] = 0;
    run(0.2f);
    const OskMagicSpecialEvent *e = event(OSK_MSPEC_TELEKINESIS, 0, NULL);
    return !e ? -1.f : what == 1 ? e->damage : e->speed;
}
static void test_settings(void) {
    OskMagicGmst g;
    osk_magic_gmst_defaults(&g);
    static const struct { const char *name; size_t off; f32 def; } k[] = {
        {"fMagicTelekinesisBaseDistance", offsetof(OskMagicGmst, tk_distance), 2100.f},
        {"fMagicTelekinesisDistanceMin", offsetof(OskMagicGmst, tk_distance_min), 64.f},
        {"fMagicTelekinesisDualCastDamageMult", offsetof(OskMagicGmst, tk_dual_damage), 2.f},
        {"fMagicTelekinesisDualCastThrowMult", offsetof(OskMagicGmst, tk_dual_throw), 2.f},
        {"fMagicTelekinesisDamageBase", offsetof(OskMagicGmst, tk_damage_base), 5.f},
        {"fMagicTelekinesisDamageMult", offsetof(OskMagicGmst, tk_damage_mult), 1.f},
        {"fMagicTelekinesisThrow", offsetof(OskMagicGmst, tk_throw), 1000.f},
        {"fMagicGrabActorThrowForce", offsetof(OskMagicGmst, grab_throw), 25.f},
        {"fMagicBarrierSpacing", offsetof(OskMagicGmst, barrier_spacing), 25.f},
        {"fMagicBarrierHeight", offsetof(OskMagicGmst, barrier_height), 500.f},
        {"fWardAngleForExplosions", offsetof(OskMagicGmst, ward_angle), 90.f}, /* TESV.exe */
        {"fDamagedMagickaRegenDelay", offsetof(OskMagicGmst, magicka_regen_delay), 0.5f}};
    for (u32 i = 0; i < sizeof k / sizeof k[0]; i++) {
        f32 *f = (f32 *)(void *)((u8 *)&g + k[i].off);
        NEAR(*f, k[i].def, 1e-5f);
        CHECK(osk_magic_gmst_set(&g, k[i].name, 7.5f));
        NEAR(*f, 7.5f, 0.f);
    }
    /* Telekinesis */
    NEAR(tk_drop(NULL, 0.f, 2090.f, 0, 0), 2090.f, 1.f);
    NEAR(tk_drop(NULL, 0.f, 2110.f, 0, 0), -1.f, 0.f);
    NEAR(tk_drop("fMagicTelekinesisBaseDistance", 2200.f, 2110.f, 0, 0), 2110.f, 1.f);
    NEAR(tk_drop(NULL, 0.f, 10.f, 0, 0), 64.f, 0.5f);
    NEAR(tk_drop("fMagicTelekinesisDistanceMin", 80.f, 10.f, 0, 0), 80.f, 0.5f);
    NEAR(tk_drop(NULL, 0.f, 500.f, 0, 1), 6.f, 1e-3f);
    NEAR(tk_drop(NULL, 0.f, 500.f, 1, 2), 2000.f, 1e-2f);
    NEAR(tk_drop("fMagicTelekinesisDualCastThrowMult", 3.f, 500.f, 1, 2), 3000.f, 1e-2f);
    const f32 d2 = tk_drop(NULL, 0.f, 500.f, 1, 1), d3 = tk_drop("fMagicTelekinesisDualCastDamageMult", 3.f, 500.f, 1, 1);
    CHECK(d2 > 6.f);
    NEAR(d3 / d2, 1.5f, 1e-4f);
    /* a ward shields 45 degrees to either side (fWardAngleForExplosions 90, halved: TESV.exe) */
    world();
    M.ward_active = 1, M.ward_power = M.ward_max = 50.f, M.caster_heading = 0.f;
    const f32 in59[3] = {-sinf(44.f * 0.0174533f), -cosf(44.f * 0.0174533f), 0.f}, in61[3] = {-sinf(46.f * 0.0174533f), -cosf(46.f * 0.0174533f), 0.f};
    NEAR(osk_magic_ward_absorb_dir(&M, 10.f, in59, NULL, NULL), 0.f, 1e-4f);
    NEAR(osk_magic_ward_absorb_dir(&M, 10.f, in61, NULL, NULL), 10.f, 1e-4f);
    CHECK(osk_magic_gmst_set(&M.gmst, "fWardAngleForExplosions", 130.f));
    NEAR(osk_magic_ward_absorb_dir(&M, 10.f, in61, NULL, NULL), 0.f, 1e-4f);
    /* casting holds the magicka back for half a second */
    world();
    OskMagicSpell s = spell(effect(OSK_MGEF_ARCH_VALUE_MOD, OSK_AVI_HEALTH, 1.f, 0.f, 0), OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_SELF);
    osk_magic_equip(&M, OSK_MAGIC_HAND_RIGHT, &s);
    F.held[OSK_MAGIC_HAND_RIGHT] = 1;
    for (int i = 0; i < 60 && g_av[0].cur[OSK_AV_MAGICKA] >= 100.f; i++) { run(DT); F.held[OSK_MAGIC_HAND_RIGHT] = 0; }
    CHECK(g_av[0].cur[OSK_AV_MAGICKA] < 100.f);
    NEAR(g_av[0].delay[OSK_AV_MAGICKA], 0.5f, 1e-4f);
}

/* The other entry points of the magic module, over the same kind of table. */
typedef struct PkRow { u8 ep, fn, tab; f32 v; u32 only, form; } PkRow;
enum { PK2 = 0xD00, PK2_MAX = 16 };
static const void *perk_table2(const PkRow *k, u32 n) { /* perk PK2 + entry point: one entry, on tab `tab` subject == only (0: no condition) */
    static struct {
        OskRecTableHeader h;
        u32 keys[PK2_MAX];
        OskRecPerkEntries rows[PK2_MAX];
        u32 lists[PK2_MAX * (9 + 9) + 9];
    } t;
    const u32 c0 = (PK2_MAX * 8 + 8) / 9; /* conditions are rows of nine words */
    memset(&t, 0, sizeof t);
    t.h.magic = OSK_RECORDS_MAGIC, t.h.version = OSK_RECORDS_VERSION, t.h.rec_type = OSK_FOURCC('P', 'R', 'K', 'E');
    t.h.count = n, t.h.row_size = sizeof t.rows[0];
    t.h.keys_offset = (u32)((u8 *)t.keys - (u8 *)&t), t.h.rows_offset = (u32)((u8 *)t.rows - (u8 *)&t), t.h.lists_offset = (u32)((u8 *)t.lists - (u8 *)&t);
    t.h.lists_count = sizeof t.lists / 4;
    for (u32 i = 0; i < n; i++) {
        OskRecPerkEntry e;
        OskRecPerkCond c;
        memset(&e, 0, sizeof e), memset(&c, 0, sizeof c);
        e.type = OSK_PERK_ENTRY_POINT, e.entry_point = k[i].ep, e.function = k[i].fn, e.value[0] = k[i].v, e.form = k[i].form;
        e.cond_tabs = (u8)osk_perk_ep_tabs(k[i].ep), e.cond_count = k[i].only != 0;
        c.tab = k[i].tab, c.cond.op = OSK_COND_EQ, c.cond.param1 = k[i].only, c.cond.value.f = 1.f;
        memcpy(t.lists + i * 8, &e, sizeof e);
        memcpy(t.lists + (c0 + i) * 9, &c, sizeof c);
        t.keys[i] = PK2 + k[i].ep; /* ascending: the rows are in the order of their entry points */
        t.rows[i].entries.first = i, t.rows[i].entries.count = 1;
        t.rows[i].conds.first = c0 + i, t.rows[i].conds.count = k[i].only != 0;
    }
    return &t;
}
static f32 tk_perk(const OskPerkOwner *o, f32 dist, int what) { /* the thing held (0: how far, -1 none) or let go (1: its damage) */
    world();
    osk_magic_set_perks(&M, o);
    OskMagicSpell s = spell(effect(OSK_MGEF_ARCH_TELEKINESIS, -1, 1.f, 0.f, 0), OSK_CAST_CONCENTRATION, OSK_DELIVERY_SELF);
    g_ref.ref = 0x70u, g_ref.kind = OSK_MREF_ITEM, g_ref.dist = dist;
    osk_magic_equip(&M, OSK_MAGIC_HAND_RIGHT, &s);
    F.held[OSK_MAGIC_HAND_RIGHT] = 1;
    run(0.5f);
    f32 at[3] = {0.f, 0.f, 0.f};
    if (!osk_magic_telekinesis(&M, at)) return -1.f;
    if (!what) return at[1];
    F.held[OSK_MAGIC_HAND_RIGHT] = 0;
    run(0.2f);
    const OskMagicSpecialEvent *e = event(OSK_MSPEC_TELEKINESIS, 0, NULL);
    return e ? e->damage : -1.f;
}
static f32 rune_flies(const OskPerkOwner *o, u32 form, f32 floor_at) { /* a target-location spell aimed 45 degrees down: 1 = it got there */
    world();
    osk_magic_set_perks(&M, o);
    g_floor = floor_at;
    OskMagicSpell s = spell(effect(OSK_MGEF_ARCH_SUMMON, -1, 1.f, 10.f, 0), OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_TARGET_LOCATION);
    s.form_id = form, s.effects[0].assoc = 0xABCu;
    s.proj.form = 1, s.proj.type = OSK_PROJ_LOBBER, s.proj.speed = 2000.f, s.proj.range = 4096.f, s.range = 400.f / OSK_MAGIC_FOOT;
    osk_magic_equip(&M, OSK_MAGIC_HAND_RIGHT, &s);
    F.aim_dir[0] = 0.f, F.aim_dir[1] = F.aim_dir[2] = -0.70710678f, F.aim_dir[1] = 0.70710678f;
    F.held[OSK_MAGIC_HAND_RIGHT] = 1;
    run(0.2f);
    F.held[OSK_MAGIC_HAND_RIGHT] = 0;
    f32 far = 0.f;
    for (int i = 0; i < 90; i++) {
        for (u32 p = 0; p < OSK_MAGIC_MAX_PROJ; p++) if (M.proj[p].range > far) far = M.proj[p].range;
        run(DT);
    }
    return far;
}
static void test_more_perk_entries(void) {
    static const PkRow k[] = {
        {OSK_EP_MODIFY_TELEKINESIS_DISTANCE, OSK_EPF_MULTIPLY, 0, 2.f, 0, 0},
        {OSK_EP_MODIFY_TELEKINESIS_DAMAGE_MULT, OSK_EPF_MULTIPLY, 0, 3.f, 0, 0},
        {OSK_EP_MODIFY_TELEKINESIS_DAMAGE, OSK_EPF_ADD, 1, 7.f, FOE, 0},
        {OSK_EP_MOD_SECONDARY_VALUE_WEIGHT, OSK_EPF_MULTIPLY, 1, 2.f, 0x900u, 0},
        {OSK_EP_MOD_INCOMING_SPELL_MAGNITUDE, OSK_EPF_MULTIPLY, 1, 0.5f, 0x900u, 0},
        {OSK_EP_MOD_INCOMING_SPELL_DURATION, OSK_EPF_MULTIPLY, 1, 0.25f, 0x900u, 0},
        {OSK_EP_APPLY_REANIMATE_SPELL, OSK_EPF_SELECT_SPELL, 1, 0.f, 0x900u + OSK_MGEF_ARCH_REANIMATE, 0xDEAu},
        {OSK_EP_MODIFY_COMMANDED_ACTOR_LIMIT, OSK_EPF_SET, 1, 2.f, 0x900u, 0},
        {OSK_EP_MODIFY_PLAYER_MAGIC_SLOWDOWN, OSK_EPF_SET, 1, 1.f, 0x900u + OSK_MGEF_ARCH_SLOW_TIME, 0},
        {OSK_EP_MODIFY_WARD_MAGICKA_ABSORPTION_PCT, OSK_EPF_SET, 1, 0.25f, 0x900u, 0},
        {OSK_EP_CAN_DUAL_CAST_SPELL, OSK_EPF_SET, 1, 1.f, 0x900u, 0},
        {OSK_EP_MOD_SHOUT_OK, OSK_EPF_SET, 1, 0.f, 0, 0},
        {OSK_EP_MODIFY_SPELL_RANGE_LOC, OSK_EPF_MULTIPLY, 1, 5.f, 0x900u, 0}};
    enum { N = sizeof k / sizeof k[0] };
    static const OskPerkFns fns = {.cond = only_subject};
    OskPerkActive act[PK2_MAX], act2[4];
    u32 perks[PK2_MAX], perks2[4];
    OskPerkOwner o, foe, none;
    const void *t = perk_table2(k, N);
    osk_perks_init(&o, 0x14, t, &fns, act, PK2_MAX, perks, PK2_MAX);
    osk_perks_init(&foe, FOE, t, &fns, act2, 4, perks2, 4);
    osk_perks_init(&none, 0x14, t, &fns, NULL, 0, NULL, 0);
    for (u32 i = 0; i < N; i++) CHECK(osk_perks_add(&o, PK2 + k[i].ep, 0) && osk_perks_entry_count(&o, k[i].ep) == 1);
    const OskMagicActive *a[2];

    /* 23 reach, 24 damage multiplier: (5 + 1) x 1 x 3; 25 against whom it hits */
    NEAR(tk_perk(&none, 3000.f, 0), -1.f, 0.f);
    NEAR(tk_perk(&o, 3000.f, 0), 3000.f, 1.f);
    NEAR(tk_perk(&o, 4300.f, 0), -1.f, 0.f);
    NEAR(tk_perk(&none, 500.f, 1), 6.f, 1e-3f);
    NEAR(tk_perk(&o, 500.f, 1), 18.f, 1e-3f);
    NEAR(osk_magic_telekinesis_damage(&M, FOE, 18.f), 25.f, 1e-3f);
    NEAR(osk_magic_telekinesis_damage(&M, ALLY, 18.f), 18.f, 1e-3f);
    osk_magic_set_perks(&M, NULL);
    NEAR(osk_magic_telekinesis_damage(&M, FOE, 18.f), 18.f, 1e-3f);

    /* 31: what Frostbite does to stamina besides health */
    OskMagicEffect e = effect(OSK_MGEF_ARCH_DUAL_VALUE_MOD, OSK_AVI_HEALTH, 10.f, 0.f, HOSTILE);
    e.second_av = OSK_AVI_STAMINA, e.second_av_weight = 1.f;
    OskMagicSpell s = spell(e, OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_AIMED);
    for (int i = 0; i < 3; i++) {
        world();
        osk_magic_set_perks(&M, i ? &o : &none);
        s.form_id = i == 2 ? 0x901u : 0x900u;
        cast_on(&s, 0, FOE);
        NEAR(g_av[1].cur[OSK_AV_HEALTH], 90.f, 1e-3f);
        NEAR(g_av[1].cur[OSK_AV_STAMINA], i == 1 ? 80.f : 90.f, 1e-3f);
    }

    /* 41, 42: the one a spell lands on, whoever cast it; the player's perks do nothing for others */
    s = spell(effect(OSK_MGEF_ARCH_VALUE_MOD, 39, 40.f, 8.f, OSK_MGEF_F_RECOVER), OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_AIMED);
    s.form_id = 0x900u;
    world();
    osk_magic_set_perks(&M, &o);
    cast_on(&s, FOE, 0);
    CHECK(osk_magic_actor_effects(&M, 0, a, 2) == 1);
    NEAR(a[0]->magnitude, 20.f, 1e-3f);
    NEAR(a[0]->remaining, 2.f, 1e-3f);
    cast_on(&s, 0, FOE);
    CHECK(osk_magic_actor_effects(&M, FOE, a, 2) == 1);
    NEAR(a[0]->magnitude, 40.f, 1e-3f);
    NEAR(a[0]->remaining, 8.f, 1e-3f);
    g_owner[1] = &foe;
    CHECK(osk_perks_add(&foe, PK2 + OSK_EP_MOD_INCOMING_SPELL_MAGNITUDE, 0) && osk_perks_add(&foe, PK2 + OSK_EP_MOD_INCOMING_SPELL_DURATION, 0));
    world();
    g_owner[1] = &foe;
    cast_on(&s, 0, FOE);
    CHECK(osk_magic_actor_effects(&M, FOE, a, 2) == 1);
    NEAR(a[0]->magnitude, 20.f, 1e-3f);
    NEAR(a[0]->remaining, 2.f, 1e-3f);

    /* 53: the spell that goes onto a raised body */
    s = spell(effect(OSK_MGEF_ARCH_REANIMATE, -1, 20.f, 60.f, 0), OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_AIMED);
    for (int i = 0; i < 3; i++) {
        world();
        g_dead[1] = 1;
        osk_magic_set_perks(&M, i ? &o : &none);
        CHECK(cast_on(&s, i == 2 ? ALLY : 0u, FOE) == 1);
        const OskMagicSpecialEvent *ev = event(OSK_MSPEC_REANIMATE, 1, NULL);
        CHECK(ev && ev->also_cast == (i == 1 ? 0xDEAu : 0u));
    }

    /* 68 */
    world();
    CHECK(osk_magic_summon_limit(&M, 0x900u) == 1);
    g_perks[g_perk_n++] = OSK_PERK_TWIN_SOULS;
    CHECK(osk_magic_summon_limit(&M, 0x900u) == 2);
    osk_magic_set_perks(&M, &o);
    CHECK(osk_magic_summon_limit(&M, 0x900u) == 2 && osk_magic_summon_limit(&M, 0x901u) == 1); /* and not by name */
    CHECK(osk_magic_gmst_set(&M.gmst, "iMaxSummonedCreatures", 4.f) && osk_magic_summon_limit(&M, 0x901u) == 4);

    /* 70: the world at a third, the player at 0.6 or not slowed */
    s = spell(effect(OSK_MGEF_ARCH_SLOW_TIME, -1, 0.3f, 10.f, 0), OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_SELF);
    for (int i = 0; i < 2; i++) {
        world();
        osk_magic_set_perks(&M, i ? &o : &none);
        NEAR(osk_magic_player_time_scale(&M), 1.f, 0.f);
        cast_on(&s, 0, 0);
        CHECK(osk_magic_time_scale(&M) < 1.f);
        NEAR(osk_magic_player_time_scale(&M), i ? 1.f : 0.6f, 1e-5f);
        CHECK(osk_magic_gmst_set(&M.gmst, "fVATSPlayerMagicTimeSlowdownMult", 0.8f));
        NEAR(osk_magic_player_time_scale(&M), i ? 1.f : 0.8f, 1e-5f);
    }

    /* 71: a quarter of what the ward of that spell took */
    for (int i = 0; i < 3; i++) {
        world();
        osk_magic_set_perks(&M, i ? &o : &none);
        s = spell(effect(OSK_MGEF_ARCH_VALUE_MOD, 39, 40.f, 0.f, OSK_MGEF_F_RECOVER), OSK_CAST_CONCENTRATION, OSK_DELIVERY_SELF);
        s.is_ward = 1, s.form_id = i == 2 ? 0x901u : 0x900u;
        osk_magic_equip(&M, OSK_MAGIC_HAND_LEFT, &s);
        M.ward_active = 1, M.ward_power = M.ward_max = 40.f;
        f32 back = -1.f;
        NEAR(osk_magic_ward_absorb(&M, 30.f, NULL, &back), 0.f, 1e-3f);
        NEAR(back, i == 1 ? 7.5f : 0.f, 1e-3f);
        NEAR(osk_magic_ward_absorb(&M, 30.f, NULL, &back), 20.f, 1e-3f); /* 10 left: the rest went through */
        NEAR(back, i == 1 ? 2.5f : 0.f, 1e-3f);
    }

    /* 75 */
    for (int i = 0; i < 4; i++) {
        world();
        g_perks[g_perk_n++] = osk_perk_dual_cast_for_skill(OSK_AV_DESTRUCTION);
        osk_magic_set_perks(&M, i == 0 ? NULL : i == 1 ? &none : &o);
        s = spell(effect(OSK_MGEF_ARCH_VALUE_MOD, OSK_AVI_HEALTH, 10.f, 0.f, HOSTILE), OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_AIMED);
        s.skill = OSK_AV_DESTRUCTION, s.form_id = i == 3 ? 0x901u : 0x900u;
        osk_magic_equip(&M, OSK_MAGIC_HAND_LEFT, &s), osk_magic_equip(&M, OSK_MAGIC_HAND_RIGHT, &s);
        CHECK(osk_magic_can_dual_cast(&M) == (i == 0 || i == 2));
    }

    /* 82: asked of a beast or a Vampire Lord only */
    world();
    osk_magic_set_perks(&M, &o);
    CHECK(osk_magic_shout_ok(&M));
    osk_magic_set_forms(&M, 1, 0);
    CHECK(!osk_magic_shout_ok(&M));
    OskMagicShout sh;
    memset(&sh, 0, sizeof sh);
    sh.word_count = 1, sh.recovery[0] = 20.f;
    sh.spells[0] = spell(effect(OSK_MGEF_ARCH_VALUE_MOD, OSK_AVI_HEALTH, 1.f, 0.f, 0), OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_SELF);
    osk_magic_set_shout(&M, &sh, 1);
    F.shout_held = 1, run(0.1f), F.shout_held = 0, run(0.1f);
    CHECK(M.shouts == 0 && M.st.fizzles == 1);
    osk_magic_set_perks(&M, &none);
    F.shout_held = 1, run(0.1f), F.shout_held = 0, F.shout_cooldown_mult = 0.5f, run(DT);
    CHECK(M.shouts == 1);
    NEAR(M.shout_cooldown, 10.f, 0.05f); /* ShoutRecoveryMult */

    /* 88 */
    NEAR(rune_flies(&none, 0x900u, 0.f), 400.f, 1e-2f);
    NEAR(rune_flies(&o, 0x900u, 0.f), 2000.f, 1e-2f);
    NEAR(rune_flies(&o, 0x901u, 0.f), 400.f, 1e-2f);
    world();

    /* 82 again: an entry that says yes (Dragonborn's beast form) lets the beast shout */
    static const PkRow yes[] = {{OSK_EP_MOD_SHOUT_OK, OSK_EPF_SET, 1, 1.f, 0, 0}};
    osk_perks_init(&o, 0x14, perk_table2(yes, 1), &fns, act, PK2_MAX, perks, PK2_MAX);
    CHECK(osk_perks_add(&o, PK2 + OSK_EP_MOD_SHOUT_OK, 0));
    osk_magic_set_perks(&M, &o);
    osk_magic_set_forms(&M, 1, 0);
    CHECK(osk_magic_shout_ok(&M));
    world();
}

/* The second half of the magic settings: each changes what it is there for. */
static void test_more_settings(void) {
    OskMagicGmst g;
    osk_magic_gmst_defaults(&g);
    static const struct { const char *name; size_t off; f32 def; } k[] = {
        {"fMagicCasterPCSkillCostMult", offsetof(OskMagicGmst, pc_cost_mult), 1.f}, {"fMagicDualCastingCostBase", offsetof(OskMagicGmst, dual_cost_base), 0.f},
        {"fMagicDualCastingTimeBase", offsetof(OskMagicGmst, dual_time_base), 0.f}, {"fMagicDispelMagnitudeMult", offsetof(OskMagicGmst, dispel_mult), 5.f},
        {"iMaxSummonedCreatures", offsetof(OskMagicGmst, max_summons), 1.f}, {"fVATSPlayerMagicTimeSlowdownMult", offsetof(OskMagicGmst, player_slow_mult), .6f},
        {"fMagicTelekinesiDistanceMult", offsetof(OskMagicGmst, tk_distance_mult), 1.f}};
    for (u32 i = 0; i < sizeof k / sizeof k[0]; i++) {
        f32 *f = (f32 *)(void *)((u8 *)&g + k[i].off);
        NEAR(*f, k[i].def, 1e-5f);
        CHECK(osk_magic_gmst_set(&g, k[i].name, 7.5f));
        NEAR(*f, 7.5f, 0.f);
    }
    NEAR(tk_drop("fMagicTelekinesiDistanceMult", 2.f, 3000.f, 0, 0), 3000.f, 1.f);
    osk_magic_gmst_defaults(&g);
    const f32 c = osk_magic_skill_cost(100.f, 50.f, &g);
    g.pc_cost_mult = 0.5f;
    NEAR(osk_magic_skill_cost(100.f, 50.f, &g), c * 0.5f, 1e-4f);
    /* dual casting costs 2.8 x 10 and takes its time; the bases come on top */
    f32 left[3], when[3];
    for (int i = 0; i < 3; i++) {
        world();
        if (i == 1) osk_magic_gmst_set(&M.gmst, "fMagicDualCastingCostBase", 9.f);
        if (i == 2) osk_magic_gmst_set(&M.gmst, "fMagicDualCastingTimeBase", 1.f);
        g_perks[g_perk_n++] = osk_perk_dual_cast_for_skill(OSK_AVI_RESTORATION);
        OskMagicSpell s = spell(effect(OSK_MGEF_ARCH_VALUE_MOD, OSK_AVI_HEALTH, 1.f, 0.f, 0), OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_SELF);
        s.skill = OSK_AVI_RESTORATION, s.charge_time = 0.5f;
        osk_magic_equip(&M, OSK_MAGIC_HAND_LEFT, &s), osk_magic_equip(&M, OSK_MAGIC_HAND_RIGHT, &s);
        F.held[0] = F.held[1] = 1;
        when[i] = 0.f;
        while (g_av[0].cur[OSK_AV_MAGICKA] >= 100.f && when[i] < 5.f) {
            run(DT), when[i] += DT;
            if (when[i] > (i == 2 ? 1.7f : 0.7f)) F.held[0] = F.held[1] = 0;
        }
        left[i] = g_av[0].cur[OSK_AV_MAGICKA];
        CHECK(when[i] < 5.f);
    }
    NEAR(left[0] - left[1], 9.f, 1e-2f);
    NEAR(left[0], left[2], 1e-2f);
    CHECK(when[2] > when[0] + 0.8f);
}

/* Resistances (TESV.exe 0x6e93d0): magic's or, for a poison, poison's, and the one the effect names. */
static void test_resistances(void) {
    OskMagicGmst g;
    osk_magic_gmst_defaults(&g);
    f32 r[OSK_MAGIC_RES_COUNT] = {0};
    static const struct { s32 av; int i; } k[] = {{40, OSK_MAGIC_RES_POISON}, {41, OSK_MAGIC_RES_FIRE}, {42, OSK_MAGIC_RES_SHOCK},
                                                  {43, OSK_MAGIC_RES_FROST}, {44, OSK_MAGIC_RES_MAGIC}, {45, OSK_MAGIC_RES_DISEASE}};
    for (u32 i = 0; i < 6; i++) CHECK(osk_magic_resist_index(k[i].av) == k[i].i);
    CHECK(osk_magic_resist_index(39) == -1 && osk_magic_resist_index(46) == -1);
    r[OSK_MAGIC_RES_FIRE] = 50.f, r[OSK_MAGIC_RES_MAGIC] = 20.f, r[OSK_MAGIC_RES_POISON] = 30.f;
    NEAR(osk_magic_resist_mult(r, 0, 41, 1, &g), 0.5f * 0.8f, 1e-5f);
    NEAR(osk_magic_resist_mult(r, 1, 40, 1, &g), 0.7f, 1e-5f);        /* a poison */
    NEAR(osk_magic_resist_mult(r, 1, -1, 1, &g), 0.7f, 1e-5f);        /* one that names no resistance (paralysis) is a poison still */
    NEAR(osk_magic_resist_mult(r, 0, 40, 1, &g), 0.7f * 0.8f, 1e-5f); /* a chaurus spits a spell */
    NEAR(osk_magic_resist_mult(r, 0, -1, 1, &g), 0.8f, 1e-5f);
    r[OSK_MAGIC_RES_FIRE] = 200.f, r[OSK_MAGIC_RES_POISON] = 100.f;
    NEAR(osk_magic_resist_mult(r, 0, 41, 1, &g), 0.15f * 0.8f, 1e-5f); /* the player's: 85 at most */
    NEAR(osk_magic_resist_mult(r, 1, 40, 1, &g), 0.15f, 1e-5f);
    NEAR(osk_magic_resist_mult(r, 0, 41, 0, &g), 0.f, 1e-5f);          /* others can be immune */
    NEAR(osk_magic_resist_mult(r, 1, 40, 0, &g), 0.f, 1e-5f);
    /* and in a spell: a poison does not care about magic resistance, a weakness makes it worse */
    OskMagicEffect e = effect(OSK_MGEF_ARCH_VALUE_MOD, OSK_AVI_HEALTH, 20.f, 0.f, HOSTILE);
    e.resist_av = 40;
    OskMagicSpell s = spell(e, OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_AIMED);
    s.type = OSK_SPEL_POISON;
    static const struct { f32 poison, magic, took; } w[] = {{0.f, 50.f, 20.f}, {50.f, 0.f, 10.f}, {-50.f, 0.f, 30.f}, {100.f, 0.f, 0.f}};
    for (u32 i = 0; i < 4; i++) {
        world();
        g_res[1][OSK_MAGIC_RES_POISON] = w[i].poison, g_res[1][OSK_MAGIC_RES_MAGIC] = w[i].magic;
        cast_on(&s, 0, FOE);
        NEAR(100.f - g_av[1].cur[OSK_AV_HEALTH], w[i].took, 1e-3f);
    }
}

static void test_queries(void) {
    world();
    OskMagicEffect e = effect(OSK_MGEF_ARCH_VALUE_MOD, 39, 40.f, 2.f, OSK_MGEF_F_RECOVER);
    e.keywords[0] = 0x1EA72u, e.keyword_n = 1, e.hit_shader = 0xEF5u; /* MagicArmorSpell */
    OskMagicSpell s = spell(e, OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_SELF);
    const u32 who[2] = {0, ALLY};
    for (int i = 0; i < 2; i++) { /* the player and an NPC alike */
        CHECK(!osk_magic_actor_has_effect(&M, who[i], e.mgef) && !osk_magic_actor_has_keyword(&M, who[i], 0x1EA72u));
        cast_on(&s, who[i], who[i]);
        CHECK(osk_magic_actor_has_effect(&M, who[i], e.mgef) && osk_magic_actor_has_spell(&M, who[i], s.form_id));
        CHECK(osk_magic_actor_has_keyword(&M, who[i], 0x1EA72u) && !osk_magic_actor_has_keyword(&M, who[i], 0x1234u));
        NEAR(osk_magic_actor_active_magnitude(&M, who[i], e.mgef), 40.f, 1e-4f);
        f32 age = -1.f;
        CHECK(osk_magic_actor_shader(&M, who[i], &age) == 0xEF5u && age == 0.f);
    }
    CHECK(!osk_magic_actor_has_effect(&M, FOE, e.mgef));
    run(2.2f);
    CHECK(!osk_magic_actor_has_effect(&M, 0, e.mgef) && !osk_magic_actor_has_effect(&M, ALLY, e.mgef));
    CHECK(M.active_n == 0 && M.shader_n == 0 && osk_magic_actor_shader(&M, 0, NULL) == 0);
    NEAR(g_moved[2][39], 0.f, 1e-4f);

    /* a flood of effects stays inside the pools and takes back all it gave */
    world();
    for (u32 i = 0; i < 200; i++) {
        e.mgef = 0x5000u + i, e.av = 39;
        s = spell(e, OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_SELF);
        cast_on(&s, 0, i % 3 == 0 ? 0u : i % 3 == 1 ? FOE : ALLY);
    }
    const OskMagicActive *list[64];
    for (int i = 0; i < 2; i++) CHECK(osk_magic_actor_effects(&M, who[i], list, 64) <= OSK_MAGIC_ACTOR_ACTIVE);
    NEAR(g_moved[0][39], 40.f * (f32)osk_magic_actor_effects(&M, 0, list, 64), 1e-2f);
    run(2.2f);
    NEAR(g_moved[0][39], 0.f, 1e-2f);
    CHECK(M.active_n == 0);
}

static void test_dual_and_perks(void) {
    world();
    NEAR(M.gmst.dual_cost_mult, 2.8f, 1e-6f);
    NEAR(M.gmst.dual_effect_mult, 2.2f, 1e-6f);
    NEAR(M.gmst.dual_time_mult, 1.f, 1e-6f);
    OskMagicEffect e = effect(OSK_MGEF_ARCH_VALUE_MOD, OSK_AVI_HEALTH, 10.f, 0.f, HOSTILE | OSK_MGEF_F_POWER_MAGNITUDE);
    e.from_record = 1, e.resist_av = OSK_AVI_RESIST_FIRE;
    OskMagicSpell s = spell(e, OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_AIMED);
    s.skill = 20, s.charge_time = 0.1f;
    s.proj.form = 0x10, s.proj.type = OSK_PROJ_MISSILE, s.proj.speed = 2000.f, s.proj.range = 5000.f, s.proj.radius = 10.f;
    s.has_dual = 1, s.proj_dual = s.proj, s.proj_dual.form = 0x11, s.proj_dual.speed = 1000.f;
    osk_magic_equip(&M, 0, &s), osk_magic_equip(&M, 1, &s);
    CHECK(!osk_magic_can_dual_cast(&M));
    g_perks[g_perk_n++] = osk_perk_dual_cast_for_skill(20);
    CHECK(osk_magic_can_dual_cast(&M));
    F.held[0] = F.held[1] = 1;
    run(0.4f);
    F.held[0] = F.held[1] = 0;
    run(OSK_MAGIC_SPELLFIRE_AIMED + DT); /* DualMagic_AimRelease's SpellFire_Event */
    int seen = 0;
    for (u32 i = 0; i < OSK_MAGIC_MAX_PROJ; i++)
        if (M.proj[i].live) { CHECK(M.proj[i].dual && M.proj[i].def && M.proj[i].def->form == 0x11); seen++; }
    CHECK(seen == 1); /* one projectile, the DUAL record's */
    NEAR(100.f - g_av[0].cur[OSK_AV_MAGICKA], osk_magic_spell_cost(&M, &s, 0.f) * 2.8f, 0.01f);
    run(0.6f);
    NEAR(g_av[1].cur[OSK_AV_HEALTH], 78.f, 1e-2f);

    /* what is doubled follows the record's flags */
    const f32 pos[3] = {0.f, 0.f, 0.f};
    OskMagicEffect pa = effect(OSK_MGEF_ARCH_PARALYSIS, -1, 0.f, 10.f, OSK_MGEF_F_POWER_DURATION);
    pa.from_record = 1;
    s = spell(pa, OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_AIMED);
    osk_magic_apply_spell(&M, &s, FOE, 2.2f, pos, F.aim_dir, 1);
    NEAR(event(OSK_MSPEC_PARALYZE, 1, NULL)->duration, 22.f, 1e-3f);
    s.effects[0].flags = 0;
    osk_magic_apply_spell(&M, &s, FOE, 2.2f, pos, F.aim_dir, 1);
    NEAR(event(OSK_MSPEC_PARALYZE, 1, NULL)->duration, 10.f, 1e-3f);

    /* Necromage: 25% stronger, half as long again, on the undead only */
    world();
    g_perks[g_perk_n++] = OSK_PERK_NECROMAGE;
    s = spell(effect(OSK_MGEF_ARCH_VALUE_MOD, 39, 40.f, 10.f, OSK_MGEF_F_RECOVER), OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_SELF);
    const OskMagicActive *a[4];
    cast_on(&s, 0, 0);
    CHECK(osk_magic_actor_effects(&M, 0, a, 4) == 1);
    NEAR(a[0]->magnitude, 40.f, 1e-4f);
    g_type[0] = OSK_MTGT_TYPED | OSK_MTGT_UNDEAD;
    cast_on(&s, 0, 0);
    CHECK(osk_magic_actor_effects(&M, 0, a, 4) == 1);
    NEAR(a[0]->magnitude, 50.f, 1e-4f);
    NEAR(a[0]->remaining, 15.f, 1e-4f);

    /* perk-gated extras: Intense Flames (fear), Deep Freeze (paralysis), Disintegrate (ash), under the health limit */
    static const struct { u32 perk; u8 arch, below; OskMagicSpecialKind kind; } k[2] = {
        {OSK_PERK_INTENSE_FLAMES, OSK_MGEF_ARCH_DEMORALIZE, 20, OSK_MSPEC_ILLUSION},
        {OSK_PERK_DEEP_FREEZE, OSK_MGEF_ARCH_PARALYSIS, 20, OSK_MSPEC_PARALYZE}};
    for (int i = 0; i < 2; i++) {
        world();
        OskMagicEffect x = effect(k[i].arch, -1, 99.f, 15.f, OSK_MGEF_F_HOSTILE);
        x.gate.on = 1, x.gate.perk = k[i].perk, x.gate.health_below = k[i].below;
        s = spell(x, OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_AIMED);
        g_av[1].cur[OSK_AV_HEALTH] = 10.f;
        CHECK(cast_on(&s, 0, FOE) == 0);
        g_perks[g_perk_n++] = k[i].perk;
        CHECK(cast_on(&s, 0, FOE) == 1 && event(k[i].kind, 1, NULL));
        g_av[1].cur[OSK_AV_HEALTH] = 50.f;
        CHECK(cast_on(&s, 0, FOE) == 0);
        g_av[1].cur[OSK_AV_HEALTH] = 10.f;
        CHECK(cast_on(&s, ALLY, FOE) == 0); /* the player's perk, not an NPC's */
    }
    world();
    OskMagicEffect x = effect(OSK_MGEF_ARCH_VALUE_MOD, OSK_AVI_HEALTH, 500.f, 0.f, HOSTILE);
    x.gate.on = 1, x.gate.perk = OSK_PERK_DISINTEGRATE, x.gate.health_below = 15;
    s = spell(x, OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_AIMED);
    g_perks[g_perk_n++] = OSK_PERK_DISINTEGRATE;
    CHECK(cast_on(&s, 0, FOE) == 0);
    g_av[1].cur[OSK_AV_HEALTH] = 14.f;
    CHECK(cast_on(&s, 0, FOE) == 1 && g_hit[1].killed && event(OSK_MSPEC_DISINTEGRATE, 1, NULL));
}

static int w_foe(void *user, u32 caster, u32 id) { return user = NULL, caster == 0 && id == FOE; }
/* What a spell that strikes leaves (IPCT NAM2), by the rules of TESV.exe 0x796ee0 / 0x796350 / 0x796af0. */
static void test_hazards_left(void) {
    static OskMagicHazardDef fire;
    memset(&fire, 0, sizeof fire);
    fire.form = 0x3E073u, fire.limit = 12, fire.radius = 38.4f, fire.lifetime = 5.f, fire.interval = 0.3f;
    fire.payload = spell(effect(OSK_MGEF_ARCH_VALUE_MOD, OSK_AVI_HEALTH, 3.f, 0.f, HOSTILE), OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_AIMED);
    f32 at[3] = {0.f, 2000.f, 0.f};
    const f32 wall[3] = {1.f, 0.f, 0.f};
    world();
    M.hooks.foe = w_foe;
    CHECK(osk_magic_place_hazard(&M, &fire, 0, 0, 0, at, wall, OSK_HAZARD_LEFT, 0.f, 0) == 1);
    CHECK(M.hazard[0].normal[0] == 1.f && M.hazard[0].remaining == 5.f);
    at[0] = 500.f;
    CHECK(osk_magic_place_hazard(&M, &fire, 0, 0, 0, at, NULL, OSK_HAZARD_LEFT, 0.f, 0) == 0); /* not within a tenth of a second */
    run(0.2f);
    at[0] = 30.f; /* 0.8 * 38.4 = 30.7 */
    CHECK(osk_magic_place_hazard(&M, &fire, 0, 0, 0, at, NULL, OSK_HAZARD_LEFT, 0.f, 0) == 0);
    CHECK(M.hazard[0].remaining < 4.9f); /* it does not burn on for that */
    CHECK(osk_magic_place_hazard(&M, &fire, FOE, 0, 0, at, NULL, OSK_HAZARD_LEFT, 0.f, 0) == 1); /* somebody else's */
    run(0.2f);
    at[0] = 31.f;
    CHECK(osk_magic_place_hazard(&M, &fire, 0, 0, 0, at, NULL, OSK_HAZARD_LEFT, 0.f, 0) == 1);
    for (int i = 0; i < 14; i++) { /* the player's thirteenth puts the oldest out */
        run(0.12f);
        at[0] += 40.f;
        CHECK(osk_magic_place_hazard(&M, &fire, 0, 0, 0, at, NULL, OSK_HAZARD_LEFT, 0.f, 0) == 1);
    }
    CHECK(M.hazard_n == 13); /* 12 and the foe's */
    for (int i = 0; i < 14; i++) { /* whoever else casts has no such limit */
        run(0.12f);
        at[0] += 40.f;
        CHECK(osk_magic_place_hazard(&M, &fire, FOE, 0, 0, at, NULL, OSK_HAZARD_LEFT, 0.f, 0) == 1);
    }
    CHECK(M.hazard_n > 20);
    run(5.2f);
    CHECK(M.hazard_n == 0);

    /* whom it burns: a foe of whoever left it, whose place is within the radius of its own */
    world();
    M.hooks.foe = w_foe;
    memcpy(at, g_caps[0].feet, sizeof at), at[0] += 38.f;
    memcpy(g_caps[1].feet, at, sizeof at);
    const u32 ids[2] = {FOE, ALLY};
    osk_magic_set_targets(&M, g_caps, ids, 2);
    CHECK(osk_magic_place_hazard(&M, &fire, 0, 0, 0, at, NULL, OSK_HAZARD_LEFT, 0.f, 0) == 1);
    run(0.29f);
    NEAR(g_av[1].cur[OSK_AV_HEALTH], 100.f, 1e-3f); /* not at once */
    run(0.62f);
    NEAR(g_av[1].cur[OSK_AV_HEALTH], 91.f, 0.2f);
    NEAR(g_av[2].cur[OSK_AV_HEALTH], 100.f, 1e-3f); /* no friend */
    g_caps[0].feet[2] = 10.f;
    osk_magic_set_targets(&M, g_caps, ids, 2);
    run(1.f);
    NEAR(g_av[1].cur[OSK_AV_HEALTH], 91.f, 0.2f); /* a step too far, or too high */

    /* what stands in the world is told so again and again and burns on */
    world();
    CHECK(osk_magic_place_hazard(&M, &fire, OSK_MAGIC_NOBODY, 0, 0, at, NULL, OSK_HAZARD_STANDS, 0.f, 0) == 1);
    run(1.f);
    CHECK(osk_magic_place_hazard(&M, &fire, OSK_MAGIC_NOBODY, 0, 0, at, NULL, OSK_HAZARD_STANDS, 0.f, 0) == 0 && M.hazard[0].remaining == 5.f);
}

static void test_walls_and_beams(void) {
    static OskMagicHazardDef wall;
    world();
    memset(&wall, 0, sizeof wall);
    OskMagicEffect burn = effect(OSK_MGEF_ARCH_VALUE_MOD, OSK_AVI_HEALTH, 10.f, 1.f, HOSTILE);
    burn.mgef = 0x8F3F0u;
    wall.form = 0x8F3F1u, wall.limit = 10, wall.radius = 64.f, wall.lifetime = 5.f, wall.interval = 0.3f;
    wall.payload = spell(burn, OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_AIMED);
    OskMagicSpell s = spell(effect(OSK_MGEF_ARCH_VALUE_MOD, OSK_AVI_HEALTH, 0.f, 0.f, HOSTILE), OSK_CAST_CONCENTRATION, OSK_DELIVERY_AIMED);
    s.hazard = &wall, s.base_cost = 5.f;
    s.proj.form = 0x20, s.proj.type = OSK_PROJ_BARRIER, s.proj.range = 400.f, s.proj.radius = 10.f;
    g_caps[0].feet[1] = 4000.f; /* out of the stream */
    const u32 ids[2] = {FOE, ALLY};
    osk_magic_set_targets(&M, g_caps, ids, 2);
    g_floor = 0.f;
    osk_magic_equip(&M, OSK_MAGIC_HAND_RIGHT, &s);
    F.held[OSK_MAGIC_HAND_RIGHT] = 1;
    for (int i = 0; i < 60; i++) { /* swept sideways: a strip, not a pile */
        const f32 a = -0.7f + (f32)i * 0.02f;
        F.aim_dir[0] = sinf(a), F.aim_dir[1] = cosf(a);
        osk_magic_update(&M, &F);
    }
    F.held[OSK_MAGIC_HAND_RIGHT] = 0;
    CHECK(M.hazard_n >= 6 && M.hazard_n <= 10); /* one every tenth of a second at most, and none too near another */
    for (u32 i = 0; i < OSK_MAGIC_MAX_HAZARDS; i++)
        for (u32 j = i + 1; j < OSK_MAGIC_MAX_HAZARDS; j++) {
            if (!M.hazard[i].live || !M.hazard[j].live) continue;
            const f32 dx = M.hazard[i].pos[0] - M.hazard[j].pos[0], dy = M.hazard[i].pos[1] - M.hazard[j].pos[1];
            CHECK(dx * dx + dy * dy >= 51.1f * 51.1f); /* fHazardSpacingMult of the radius */
            NEAR(M.hazard[i].pos[2], 0.f, 0.5f);
        }
    /* someone walks into it and burns; the caster standing in it does not */
    for (u32 i = 0; i < OSK_MAGIC_MAX_HAZARDS; i++)
        if (M.hazard[i].live) { memcpy(g_caps[0].feet, M.hazard[i].pos, 12), memcpy(F.caster_pos, M.hazard[i].pos, 12); break; }
    osk_magic_set_targets(&M, g_caps, ids, 2);
    run(1.f);
    NEAR(g_av[1].cur[OSK_AV_HEALTH], 90.f, 1.5f); /* 10 a second, however many pieces overlap */
    NEAR(g_av[0].cur[OSK_AV_HEALTH], 100.f, 1e-3f);
    NEAR(g_av[2].cur[OSK_AV_HEALTH], 100.f, 1e-3f);
    run(5.f);
    CHECK(M.hazard_n == 0);

    /* beam to draw while held */
    world();
    s = spell(effect(OSK_MGEF_ARCH_VALUE_MOD, OSK_AVI_HEALTH, 8.f, 0.f, HOSTILE), OSK_CAST_CONCENTRATION, OSK_DELIVERY_AIMED);
    s.proj.form = 0x21, s.proj.type = OSK_PROJ_BEAM, s.proj.range = 1024.f, s.proj.radius = 10.f;
    osk_magic_equip(&M, OSK_MAGIC_HAND_RIGHT, &s);
    OskMagicBeam b;
    CHECK(!osk_magic_beam(&M, OSK_MAGIC_HAND_RIGHT, &b));
    F.held[OSK_MAGIC_HAND_RIGHT] = 1;
    run(0.2f);
    CHECK(osk_magic_beam(&M, OSK_MAGIC_HAND_RIGHT, &b) && b.held && b.fade == 1.f);
    CHECK(b.len > 340.f && b.len <= 400.5f); /* ends at the target */
    F.held[OSK_MAGIC_HAND_RIGHT] = 0;
    run(0.1f);
    CHECK(!osk_magic_beam(&M, OSK_MAGIC_HAND_RIGHT, &b));
}

/* ------------------------------------------------------------------ combat */
static OskGameSettings S;
static OskCombatGmst G;
static f32 g_lx, g_ly;
static void pc_step(OskPlayerCombat *pc, const OskPlayer *pl, u32 held, u32 pressed) {
    OskInput in;
    memset(&in, 0, sizeof in);
    in.buttons = held, in.pressed = pressed, in.lx = g_lx, in.ly = S.stick_y_down_positive ? -g_ly : g_ly;
    osk_pcombat_update(pc, &in, &S, pl, DT, &G);
}
static void pc_hold(OskPlayerCombat *pc, const OskPlayer *pl, u32 btn, f32 secs) {
    pc_step(pc, pl, btn, btn);
    for (f32 t = DT; t < secs; t += DT) pc_step(pc, pl, btn, 0);
}
static void pc_idle(OskPlayerCombat *pc, const OskPlayer *pl, f32 secs) {
    for (f32 t = 0.f; t < secs; t += DT) pc_step(pc, pl, 0, 0);
}

/* LeftWeaponSpeedMult times the left weapon alone; BowSpeedBonus slows the world while the bow is zoomed */
/* a dead body does not stop what is cast over it, held or thrown, but what is made for the dead finds it */
static void test_over_the_dead(void) {
    for (int k = 0; k < 3; k++) {
        world();
        g_caps[0].feet[1] = 120.f, g_dead[1] = 1; /* FOE lies in front of ALLY */
        g_caps[1].feet[0] = 0.f, g_caps[1].feet[1] = 400.f;
        const u32 ids[2] = {FOE, ALLY};
        osk_magic_set_targets(&M, g_caps, ids, 2);
        OskMagicSpell s = spell(k == 2 ? effect(OSK_MGEF_ARCH_REANIMATE, -1, 10.f, 9.f, 0) : effect(OSK_MGEF_ARCH_VALUE_MOD, OSK_AVI_HEALTH, 20.f, 0.f, HOSTILE),
                                k ? OSK_CAST_FIRE_AND_FORGET : OSK_CAST_CONCENTRATION, OSK_DELIVERY_AIMED);
        s.proj.form = 0x77u, s.proj.type = k ? OSK_PROJ_MISSILE : OSK_PROJ_FLAME;
        s.proj.speed = 1000.f, s.proj.range = 768.f, s.proj.radius = 10.f;
        CHECK(osk_magic_equip(&M, OSK_MAGIC_HAND_RIGHT, &s));
        F.held[OSK_MAGIC_HAND_RIGHT] = 1;
        run(1.5f);
        F.held[OSK_MAGIC_HAND_RIGHT] = 0;
        run(1.5f);
        if (k == 2) { u32 id = 0; CHECK(event(OSK_MSPEC_REANIMATE, 1, &id) && id == FOE); }
        else CHECK(g_av[2].cur[OSK_AV_HEALTH] < 95.f);
    }
}
static void test_speed_values(void) {
    osk_game_settings_defaults(&S);
    osk_combat_gmst_defaults(&G);
    OskPlayer pl;
    memset(&pl, 0, sizeof pl);
    pl.grounded = 1;
    for (int left = 0; left < 2; left++) {
        OskPlayerCombat pc;
        osk_pcombat_init(&pc);
        pc.weapon_drawn = pc.dual_wield = 1;
        pc.speed = 1.1f, pc.offhand_speed = 1.2f, pc.left_speed_mult = 1.5f;
        const u32 b = left ? S.btn_block : S.btn_attack;
        pc_step(&pc, &pl, b, b);
        pc_step(&pc, &pl, 0, 0);
        CHECK(pc.offhand_swing == left);
        NEAR(pc.rate, left ? 1.8f : 1.1f, 1e-5f);
    }
    static const struct { f32 av; u8 perk; f32 want; } z[] = {{0.f, 0, 1.f}, {0.f, 1, 0.75f}, {0.f, 2, 0.5f}, {1.f, 2, 1.f}, {0.25f, 0, 0.25f}};
    for (u32 i = 0; i < sizeof z / sizeof z[0]; i++) {
        OskPlayerCombat pc;
        osk_pcombat_init(&pc);
        pc.weapon_drawn = pc.ranged = pc.has_ammo = pc.perk_eagle_eye = 1;
        pc.perk_steady_hand = z[i].perk, pc.bow_speed_bonus = z[i].av;
        pc_step(&pc, &pl, S.btn_attack, S.btn_attack);
        pc_step(&pc, &pl, S.btn_attack | S.btn_block, S.btn_block);
        CHECK(pc.eagle_zoom == 1);
        NEAR(pc.time_scale, z[i].want, 1e-5f);
    }
}

static void test_power_attacks(void) {
    osk_game_settings_defaults(&S);
    osk_combat_gmst_defaults(&G);
    static const struct { f32 lx, ly; u8 sprint, perk, want; } k[] = {
        {0.f, 0.f, 0, 0, OSK_PATK_STANDING}, {0.f, 1.f, 0, 0, OSK_PATK_FORWARD}, {1.f, 0.f, 0, 0, OSK_PATK_SIDEWAYS},
        {-1.f, 0.f, 0, 0, OSK_PATK_SIDEWAYS}, {0.f, -1.f, 0, 0, OSK_PATK_BACKWARD}, {0.f, 1.f, 1, 1, OSK_PATK_SPRINT},
        {0.f, 1.f, 1, 0, OSK_PATK_FORWARD}}; /* (out of a sprint: with Critical Charge alone) */
    for (u32 i = 0; i < sizeof k / sizeof k[0]; i++) {
        OskPlayer pl;
        memset(&pl, 0, sizeof pl);
        pl.grounded = 1, pl.sprinting = k[i].sprint;
        OskPlayerCombat pc;
        osk_pcombat_init(&pc);
        pc.weapon_drawn = 1, pc.perk_charge = k[i].perk;
        g_lx = k[i].lx, g_ly = k[i].ly;
        pc_hold(&pc, &pl, S.btn_attack, 0.45f);
        CHECK(pc.action == OSK_BODY_ACT_POWER && osk_pcombat_power_mode(&pc) == (OskPowerAttackDir)k[i].want);
        NEAR(pc.weapon.power_mult, 2.f, 1e-5f);
        CHECK(pc.weapon.power_dir == k[i].want);
    }
    g_lx = g_ly = 0.f;
    NEAR(osk_pcombat_power_damage_mult(OSK_PATK_DUAL), 1.5f, 1e-6f); /* RACE ATKD */
    NEAR(osk_pcombat_power_stamina_mult(OSK_PATK_DUAL), 0.5f, 1e-6f);
    NEAR(osk_combat_bash_cost(0), 35.f, 1e-6f);
    NEAR(osk_combat_bash_cost(1), 55.f, 1e-6f);

    OskHit h;
    memset(&h, 0, sizeof h);
    h.weapon_damage = 10.f, h.crit_damage = 5.f, h.crit_chance = 0.15f, h.crit_mult = 1.25f;
    /* a critical reaches the damage: 5 x 1.25 */
    OskDefense none;
    memset(&none, 0, sizeof none);
    OskActorValues av;
    osk_av_init(&av, 100.f, 100.f, 100.f);
    h.kind = OSK_HIT_ARROW, h.skill = 0.f;
    h.rng_roll = 0.9f;
    const f32 plain = osk_combat_resolve(&h, &none, &av, &G).raw;
    h.rng_roll = 0.1f;
    const OskHitResult r = osk_combat_resolve(&h, &none, &av, &G);
    CHECK(r.critical);
    NEAR(r.raw - plain, 6.25f, 1e-3f);

    /* Avoid Death: once a day, not from zero */
    OskPlayerCombat pc;
    osk_pcombat_init(&pc);
    pc.perk_avoid_death = 1;
    pc.av.cur[OSK_AV_HEALTH] = 5.f;
    CHECK(osk_pcombat_avoid_death(&pc) && pc.av.cur[OSK_AV_HEALTH] == 100.f && pc.avoid_death_event);
    pc.av.cur[OSK_AV_HEALTH] = 5.f;
    CHECK(!osk_pcombat_avoid_death(&pc));
    pc.game_days = 1.01f;
    CHECK(osk_pcombat_avoid_death(&pc));

    /* hit zones: the base game's multipliers are all 1; a mod's count */
    OskBodyPartData bp;
    osk_combat_bptd_default(&bp);
    OskCombatCapsule c;
    memset(&c, 0, sizeof c);
    c.radius = 22.f, c.height = 128.f;
    const f32 hi[3] = {0.f, 0.f, 120.f}, mid[3] = {0.f, 0.f, 80.f}, lo[3] = {0.f, 0.f, 20.f};
    CHECK(osk_combat_hitzone_at(&bp, &c, hi) == OSK_ZONE_HEAD && osk_combat_hitzone_at(&bp, &c, mid) == OSK_ZONE_TORSO);
    CHECK(osk_combat_hitzone_at(&bp, &c, lo) == OSK_ZONE_LIMB);
    memset(&h, 0, sizeof h);
    h.weapon_damage = 10.f, h.skill = 0.f, h.rng_roll = 1.f;
    osk_combat_apply_hitzone(&h, NULL, OSK_ZONE_HEAD);
    const f32 d1 = osk_combat_resolve(&h, &none, &av, &G).raw;
    bp.damage_mult[OSK_ZONE_HEAD] = 2.f;
    osk_combat_apply_hitzone(&h, &bp, OSK_ZONE_HEAD);
    NEAR(osk_combat_resolve(&h, &none, &av, &G).raw, d1 * 2.f, 1e-3f);
}

static void test_crossbow(void) {
    OskPlayer pl;
    memset(&pl, 0, sizeof pl);
    pl.grounded = 1;
    OskPlayerCombat pc;
    osk_pcombat_init(&pc);
    pc.weapon_drawn = pc.ranged = pc.crossbow = pc.has_ammo = 1;
    pc_idle(&pc, &pl, 0.1f);
    CHECK(pc.xbow_state == OSK_XBOW_READY);
    pc_hold(&pc, &pl, S.btn_attack, 0.1f);
    CHECK(pc.xbow_state == OSK_XBOW_AIMING && !pc.shot);
    pc_step(&pc, &pl, 0, 0);
    CHECK(!pc.shot);
    pc_idle(&pc, &pl, 0.15f);
    CHECK(pc.shot && pc.shot_bolt); /* no draw: at arrowRelease, at full power */
    NEAR(pc.shot_power, 1.f, 1e-6f);
    pc.shot = 0;
    pc_hold(&pc, &pl, S.btn_attack, 0.1f); /* empty: nothing to fire */
    pc_step(&pc, &pl, 0, 0);
    CHECK(!pc.shot && osk_pcombat_reload_progress(&pc) < 1.f);
    f32 t = 0.f;
    while (osk_pcombat_reload_progress(&pc) < 1.f && t < 5.f) pc_step(&pc, &pl, 0, 0), t += DT;
    CHECK(t > 2.4f && t < 2.85f);
    pc_idle(&pc, &pl, 0.1f);
    CHECK(pc.xbow_state == OSK_XBOW_READY);
    /* by hand: it waits for the button */
    pc.xbow_manual_reload = 1;
    pc_hold(&pc, &pl, S.btn_attack, 0.1f);
    pc_idle(&pc, &pl, 0.15f);
    CHECK(pc.shot);
    pc.shot = 0;
    pc_idle(&pc, &pl, 4.f);
    CHECK(pc.xbow_state == OSK_XBOW_FIRED);
    pc_hold(&pc, &pl, S.btn_attack, 0.1f);
    pc_idle(&pc, &pl, 2.7f);
    CHECK(pc.xbow_state == OSK_XBOW_READY && !pc.shot);

    OskHit h;
    memset(&h, 0, sizeof h);
    osk_pcombat_bolt_hit(&pc, 0.5f, &h);
    CHECK(h.stagger >= 1.f && h.armor_pen == 0.f);
    pc.xbow_armor_pierce = 1, h.stagger = 0.f;
    osk_pcombat_bolt_hit(&pc, 0.51f, &h);
    CHECK(h.stagger == 0.f);
    NEAR(h.armor_pen, 0.5f, 1e-6f);
}

static OskArrowHit g_ah;
static u32 g_ah_n;
static int arrow_hit(void *u, const OskArrowHit *h) { (void)u; g_ah = *h, g_ah_n++; return 1; }
static void shoot(u32 ammo, u8 bolt, const OskArrowWorld *w) {
    OskArrowFire f;
    memset(&f, 0, sizeof f);
    f.shooter = OSK_ARROW_PLAYER, f.ammo = ammo, f.dir[1] = 1.f, f.from[2] = 90.f, f.damage = 10.f, f.bolt = bolt, f.place = w->place;
    osk_arrows_fire_ex(&f);
    for (int i = 0; i < 20; i++) osk_arrows_update(w, DT, arrow_hit, NULL);
}
static int wall_200(const f32 o[3], const f32 d[3], f32 len, OskRayHit *hit) {
    const f32 t = d[1] > 1e-4f ? (200.f - o[1]) / d[1] : -1.f;
    if (t < 0.f || t > len) return 0;
    memset(hit, 0, sizeof *hit);
    hit->distance = t;
    for (int k = 0; k < 3; k++) hit->point[k] = o[k] + d[k] * t;
    return 1;
}
static void test_arrows(void) {
    OskCombatCapsule c;
    memset(&c, 0, sizeof c);
    c.feet[1] = 300.f, c.radius = 22.f, c.height = 128.f;
    const u32 ref = FOE;
    OskArrowWorld w;
    memset(&w, 0, sizeof w);
    w.caps = &c, w.cap_ref = &ref, w.cap_n = 1, w.place = 1;
    osk_arrows_clear();
    /* how fast one leaves the bow, by how far it is drawn and the bow's speed: the game settings' defaults worked by hand */
    static const struct { f32 power, bow, speed, gravity; } k[] = {
        {1.f, 0.f, 3600.f, 240.345f}, {1.f, 0.5f, 3600.f, 240.345f}, {1.f, 1.f, 2520.f, 240.345f}, {1.f, 0.75f, 3060.f, 240.345f},
        {0.35f, 0.f, 720.f, 865.242f}, {0.1f, 0.f, 720.f, 865.242f}, {0.675f, 0.f, 2160.f, 552.7935f}, {0.675f, 1.f, 1512.f, 552.7935f}};
    for (u32 i = 0; i < sizeof k / sizeof k[0]; i++) {
        f32 v = 3600.f, g = 0.35f * OSK_ARROW_GRAV_UNIT;
        osk_arrow_launch(k[i].power, k[i].bow, &v, &g);
        NEAR(v, k[i].speed, 0.05f);
        NEAR(g, k[i].gravity, 0.05f);
    }
    OskArrowRecovery rc = {-1, -1, 0};
    CHECK(osk_arrow_recovery_chance(&rc, 1) == 33); /* iArrowInventoryChance */
    rc.hunters = 1;
    CHECK(osk_arrow_recovery_chance(&rc, 1) == 99 && osk_arrow_recovery_chance(&rc, 0) == 33);
    u32 ammo[4], count[4];
    for (int pass = 0; pass < 2; pass++) {
        rc.hunters = pass;
        osk_arrows_set_recovery(&rc);
        osk_arrows_seed(7u);
        for (int i = 0; i < 400; i++) shoot(0x1397Du, 0, &w);
        CHECK(osk_arrows_attached(FOE) == OSK_MAX_ATTACHED_ARROWS); /* the ring keeps the newest */
        CHECK(osk_arrows_recover_actor(FOE, ammo, count, 4) == 1 && ammo[0] == 0x1397Du);
        if (pass) CHECK(count[0] >= 385 && count[0] <= 400);
        else CHECK(count[0] >= 100 && count[0] <= 164);
        CHECK(osk_arrows_attached(FOE) == 0 && osk_arrows_recover_actor(FOE, ammo, count, 4) == 0);
    }
    shoot(0xBF1u, 1, &w);
    CHECK(g_ah.bolt && g_ah.victim == FOE && g_ah.zone == OSK_ZONE_TORSO);
    NEAR(g_ah.speed, OSK_BOLT_SPEED, 1e-3f);
    CHECK(OSK_BOLT_SPEED > OSK_ARROW_SPEED);
    rc.chance_pct = 0, rc.hunters = 0;
    osk_arrows_set_recovery(&rc);
    osk_arrows_clear();
    shoot(0x1397Du, 0, &w);
    CHECK(osk_arrows_attached(FOE) == 1 && osk_arrows_recover_actor(FOE, ammo, count, 4) == 0);
    /* one that stands in a wall is taken by looking at it, not past it, from afar or through a wall */
    osk_arrows_clear();
    w.cap_n = 0, w.thing = wall_200;
    shoot(0x1397Du, 0, &w);
    for (int i = 0; i < 3000; i++) osk_arrows_update(&w, 0.1f, arrow_hit, NULL);
    CHECK(osk_arrows_stuck() == 1);
    const f32 eye[3] = {60.f, 180.f, 90.f}, at[3] = {-1.f, 0.f, 0.f}, past[3] = {-0.8f, 0.6f, 0.f};
    OskArrowPick pk;
    CHECK(!osk_arrows_pick(eye, past, 150.f, 1e9f, &pk) && !osk_arrows_pick(eye, at, 40.f, 1e9f, &pk));
    CHECK(!osk_arrows_pick(eye, at, 150.f, 10.f, &pk));
    CHECK(osk_arrows_pick(eye, at, 150.f, 1e9f, &pk) && pk.ammo_form == 0x1397Du);
    NEAR(pk.dist, 60.f, 0.5f);
    CHECK(osk_arrows_take(pk.slot, 0, count) == 0x1397Du && count[0] == 1 && osk_arrows_stuck() == 0);
    CHECK(!osk_arrows_pick(eye, at, 150.f, 1e9f, &pk));
    /* somebody at arm's length, nearer than the arrow on the string reaches */
    osk_arrows_clear();
    const f32 body[3] = {0.f, 0.f, 90.f}, fwd[3] = {0.f, 1.f, 0.f};
    OskArrowFire f;
    memset(&f, 0, sizeof f);
    f.from[0] = 4.f, f.from[1] = 112.f, f.from[2] = 80.f;
    osk_arrow_from_body(body, fwd, f.from);
    CHECK(f.from[0] == 4.f && fabsf(f.from[1]) < 1e-3f && f.from[2] == 80.f);
    c.feet[1] = 70.f, w.cap_n = 1, w.thing = NULL;
    const f32 chest[3] = {0.f, 70.f, 80.f};
    osk_arrow_aim(f.from, chest, 3600.f, f.dir);
    f.shooter = OSK_ARROW_PLAYER, f.ammo = 0x1397Du, f.place = w.place;
    g_ah_n = 0;
    osk_arrows_fire_ex(&f);
    osk_arrows_update(&w, DT, arrow_hit, NULL);
    CHECK(g_ah_n == 1 && g_ah.victim == FOE);
    osk_arrows_set_recovery(NULL);
    osk_arrows_clear();
}

static void test_brawl(void) {
    OskBrawl b;
    memset(&b, 0, sizeof b);
    OskActorValues me, foe;
    OskHitResult r;
    osk_av_init(&me, 100.f, 100.f, 100.f), osk_av_init(&foe, 100.f, 100.f, 100.f);
    CHECK(osk_combat_brawl_start(&b, FOE) && !osk_combat_brawl_start(&b, ALLY));
    CHECK(osk_combat_brawl_with(&b, FOE) && !osk_combat_brawl_with(&b, ALLY));
    memset(&r, 0, sizeof r);
    foe.cur[OSK_AV_HEALTH] = 50.f;
    CHECK(osk_combat_brawl_check(&b, 0x14u, FOE, OSK_BRAWL_HIT_FISTS, &foe, &r) == OSK_BRAWL_ACTIVE);
    foe.cur[OSK_AV_HEALTH] = 0.f, r.killed = 1; /* a blow that would kill: the opponent yields instead */
    CHECK(osk_combat_brawl_check(&b, 0x14u, FOE, OSK_BRAWL_HIT_FISTS, &foe, &r) == OSK_BRAWL_WON);
    NEAR(foe.cur[OSK_AV_HEALTH], 10.f, 1e-4f);
    CHECK(!r.killed);
    OskBrawlResult e = osk_combat_brawl_end(&b, &me, &foe);
    CHECK(e.player_won && !e.report_assault && !e.opponent_hostile && !osk_combat_brawl_active(&b));
    /* losing */
    osk_combat_brawl_start(&b, FOE);
    me.cur[OSK_AV_HEALTH] = 3.f;
    CHECK(osk_combat_brawl_check(&b, FOE, 0x14u, OSK_BRAWL_HIT_FISTS, &me, &r) == OSK_BRAWL_LOST);
    e = osk_combat_brawl_end(&b, &me, &foe);
    CHECK(!e.player_won && !e.report_assault && me.cur[OSK_AV_HEALTH] >= 10.f);
    /* steel, arrows, spells and shouts break the rules */
    for (int how = OSK_BRAWL_HIT_WEAPON; how <= OSK_BRAWL_HIT_SHOUT; how++) {
        osk_combat_brawl_start(&b, FOE);
        foe.cur[OSK_AV_HEALTH] = 80.f;
        CHECK(osk_combat_brawl_check(&b, 0x14u, FOE, how, &foe, &r) == OSK_BRAWL_FORFEIT);
        e = osk_combat_brawl_end(&b, &me, &foe);
        CHECK(e.report_assault && e.opponent_hostile && !e.player_won);
    }
    osk_combat_brawl_start(&b, FOE);
    CHECK(osk_combat_brawl_check(&b, ALLY, FOE, OSK_BRAWL_HIT_FISTS, &foe, &r) == OSK_BRAWL_ABORTED);
    osk_combat_brawl_end(&b, &me, &foe);
    osk_combat_brawl_start(&b, FOE);
    CHECK(osk_combat_brawl_update(&b, 1.f, 5000.f) == OSK_BRAWL_ABORTED);
    osk_combat_brawl_end(&b, &me, &foe);
}

static void test_would_kill(void) {
    /* a dry run leaves nothing behind */
    OskHit h;
    OskDefense none;
    OskActorValues av;
    OskHitResult r;
    memset(&h, 0, sizeof h), memset(&none, 0, sizeof none);
    osk_av_init(&av, 10.f, 10.f, 10.f);
    h.weapon_damage = 50.f;
    CHECK(osk_combat_would_kill(&h, &none, &av, &G, &r) && av.cur[OSK_AV_HEALTH] == 10.f);
}

/* ------------------------------------------------------------------ afflictions */
static void test_diseases(void) {
    OskBlessings b;
    OskBlessingBonuses bo;
    osk_blessings_init(&b);
    osk_blessings_disease_clear_defs();
    /* the mod's own: two payloads, turns into another one after 24 hours */
    OskDiseaseDef d, d2;
    memset(&d, 0, sizeof d);
    d.spell_form = 0x05001234u, d.incubation_h = 24.f, d.becomes_form = 0x05001235u, d.payload_count = 2;
    d.payload[0].av = 24, d.payload[0].delta = -15.f;
    d.payload[1].av = 99, d.payload[1].delta = -3.f;
    d2 = d, d2.spell_form = 0x05001235u, d2.incubation_h = 0.f, d2.becomes_form = 0, d2.duration_h = 48.f, d2.payload[0].delta = -40.f;
    CHECK(osk_blessings_disease_register(&d) && osk_blessings_disease_register(&d2));
    CHECK(!osk_blessings_contract_form(&b, d.spell_form, 60.f, 0.5f) && osk_blessings_contract_form(&b, d.spell_form, 60.f, 0.39f));
    CHECK(!osk_blessings_contract_form(&b, d.spell_form, 0.f, 0.f)); /* once */
    CHECK(osk_blessings_has_disease_form(&b, d.spell_form) && osk_blessings_disease_count(&b) == 1);
    NEAR(osk_blessings_disease_av(&b, 99), -3.f, 1e-5f);
    osk_blessings_compute(&b, 0, &bo);
    NEAR(bo.health_bonus, -15.f, 1e-4f);
    /* with a built-in one beside it */
    CHECK(osk_blessings_contract_form(&b, OSK_DISEASE_SPEL_ROCKJOINT, 0.f, 0.f) && osk_blessings_disease_count(&b) == 2);
    osk_blessings_advance_game_hours(&b, 25.f);
    CHECK(!osk_blessings_has_disease_form(&b, d.spell_form) && osk_blessings_has_disease_form(&b, d2.spell_form));
    OskBlessingsSave sv;
    osk_blessings_save_fill(&b, &sv);
    OskBlessings b2;
    osk_blessings_init(&b2);
    CHECK(osk_blessings_save_apply(&b2, &sv, sizeof sv) && osk_blessings_has_disease_form(&b2, d2.spell_form));
    osk_blessings_advance_game_hours(&b, 49.f);
    CHECK(!osk_blessings_has_disease_form(&b, d2.spell_form)); /* ran its course */
    CHECK(osk_blessings_activate_shrine(&b2, OSK_SHRINE_TALOS) == 2 && osk_blessings_disease_count(&b2) == 0);
    u32 ev = osk_blessings_take_events(&b2);
    CHECK((ev & OSK_BEV_DISEASE_CURED) && !osk_blessings_take_events(&b2));
    /* who carries what */
    CHECK(osk_blessings_disease_chance(OSK_DISEASE_ATAXIA) == 2.f && osk_blessings_disease_chance(OSK_DISEASE_COUNT) == 0.f);
}

static void test_vampire(void) {
    OskBlessings b;
    OskBlessingBonuses o;
    osk_blessings_init(&b);
    CHECK(osk_blessings_contract_form(&b, OSK_DISEASE_SPEL_SANGUINARE, 0.f, 0.f));
    osk_blessings_advance_game_hours(&b, 71.f);
    CHECK(b.vampire_stage == 0);
    osk_blessings_advance_game_hours(&b, 1.5f);
    CHECK(b.vampire_stage == 1 && (osk_blessings_take_events(&b) & OSK_BEV_VAMPIRE_TURNED));
    static const u32 servant[4] = {OSK_VAMP_POWER_SERVANT_1, OSK_VAMP_POWER_SERVANT_2, OSK_VAMP_POWER_SERVANT_3, OSK_VAMP_POWER_SERVANT_4};
    for (u32 st = 1; st <= 4; st++) {
        CHECK(b.vampire_stage == st);
        osk_blessings_compute(&b, 0, &o);
        const f32 q = 25.f * (f32)st;
        NEAR(o.frost_resist_pct, q, 1e-4f);
        NEAR(o.fire_resist_pct, -q, 1e-4f);
        NEAR(o.disease_resist_pct, 100.f, 1e-4f);
        NEAR(o.vampire_drain_dps, 1.f + (f32)st, 1e-4f);
        CHECK(o.vampire_servant_form == servant[st - 1] && o.vampire_sight_form == OSK_VAMP_POWER_SIGHT);
        CHECK((o.vampire_seduction_form != 0) == (st >= 2) && (o.vampire_embrace_form != 0) == (st == 4));
        CHECK(!o.sunlight_no_regen && (o.attacked_on_sight & OSK_HOSTILE_VAMPIRE) == (st == 4 ? OSK_HOSTILE_VAMPIRE : 0u));
        const f32 h0 = o.health_bonus, m0 = o.magicka_bonus, s0 = o.stamina_bonus;
        osk_blessings_compute(&b, 1, &o);
        NEAR(h0 - o.health_bonus, 15.f * (f32)st, 1e-4f);
        NEAR(m0 - o.magicka_bonus, 15.f * (f32)st, 1e-4f);
        NEAR(s0 - o.stamina_bonus, 15.f * (f32)st, 1e-4f);
        CHECK(o.sunlight_no_regen);
        osk_blessings_set_player(&b, 10, 1, 0); /* a stage never comes in the middle of a fight */
        osk_blessings_advance_game_hours(&b, 24.5f);
        CHECK(b.vampire_stage == st);
        osk_blessings_set_player(&b, 10, 0, 0);
        osk_blessings_advance_game_hours(&b, 0.01f);
    }
    osk_blessings_set_dawnguard(&b, 1);
    osk_blessings_compute(&b, 0, &o);
    CHECK(!(o.attacked_on_sight & OSK_HOSTILE_VAMPIRE));
    CHECK(osk_blessings_vampire_can_feed(&b, 1, 1, 0, 0) && osk_blessings_vampire_can_feed(&b, 1, 0, 1, 0));
    CHECK(!osk_blessings_vampire_can_feed(&b, 1, 0, 0, 0) && !osk_blessings_vampire_can_feed(&b, 0, 1, 0, 0));
    const s32 necks = osk_stat_get("Necks Bitten");
    CHECK(osk_blessings_vampire_feed(&b) && b.vampire_stage == 1 && osk_stat_get("Necks Bitten") == necks + 1);
    CHECK(osk_blessings_cure_vampirism(&b) && b.vampire_stage == 0 && !osk_blessings_vampire_feed(&b));
}

static void test_werewolf(void) {
    OskBlessings b;
    OskBlessingBonuses o;
    osk_blessings_init(&b);
    CHECK(!osk_blessings_beast_form_start(&b));
    osk_blessings_set_werewolf(&b, 1);
    osk_blessings_set_player(&b, 10, 0, 0);
    CHECK(!osk_blessings_contract_form(&b, OSK_DISEASE_SPEL_ATAXIA, 0.f, 0.f)); /* Hircine's blood: no disease */
    CHECK(osk_blessings_beast_form_start(&b));
    NEAR(b.beast_form_time_left_s, 150.f, 1e-4f);
    osk_blessings_compute(&b, 0, &o);
    CHECK(o.forced_unarmed && o.beast_form_active && (o.attacked_on_sight & OSK_HOSTILE_WEREWOLF) && o.sprint_speed > 500.f);
    const f32 claw = o.claw_damage;
    NEAR(claw, OSK_BEAST_UNARMED, 1e-4f);
    osk_blessings_set_player(&b, 46, 0, 0);
    osk_blessings_compute(&b, 0, &o);
    NEAR(o.claw_damage, OSK_BEAST_UNARMED + 60.f, 1e-4f);
    f32 heal = 0.f;
    CHECK(osk_blessings_beast_feed_corpse(&b, 1, 0, &heal) && heal == 50.f);
    NEAR(b.beast_form_time_left_s, 180.f, 1e-4f);
    CHECK(!osk_blessings_beast_feed_corpse(&b, 0, 1, &heal)); /* animals need Savage Feeding */
    CHECK(osk_blessings_form_perk_cost(0) == 5 && osk_blessings_form_perk_cost(1) == 7 && osk_blessings_form_perk_cost(10) == 25 &&
          osk_blessings_form_perk_cost(11) == 0);
    CHECK(!osk_blessings_wolf_perk_take(&b, OSK_WP_BESTIAL_STRENGTH_1));
    for (int i = 0; i < 4; i++) osk_blessings_beast_form_feed(&b);
    CHECK(b.wolf_points == 1 && (osk_blessings_take_events(&b) & OSK_BEV_WOLF_PERK));
    CHECK(!osk_blessings_wolf_perk_take(&b, OSK_WP_BESTIAL_STRENGTH_2)); /* the first rank comes first */
    CHECK(osk_blessings_wolf_perk_take(&b, OSK_WP_BESTIAL_STRENGTH_1));
    osk_blessings_compute(&b, 0, &o);
    NEAR(o.claw_damage, (OSK_BEAST_UNARMED + 60.f) * 1.25f, 0.01f);
    for (int i = 0; i < 200; i++) osk_blessings_beast_form_feed(&b);
    CHECK(b.wolf_earned == OSK_WP_COUNT && b.wolf_points == OSK_WP_COUNT - 1);
    for (int pass = 0; pass < 11; pass++)
        for (u32 p = 0; p < OSK_WP_COUNT; p++) osk_blessings_wolf_perk_take(&b, (OskWolfPerk)p);
    for (u32 p = 0; p < OSK_WP_COUNT; p++)
        CHECK(osk_blessings_has_wolf_perk(&b, (OskWolfPerk)p) && osk_blessings_wolf_perk_info((OskWolfPerk)p)->name);
    CHECK(b.wolf_points == 0);
    CHECK(osk_blessings_beast_feed_corpse(&b, 0, 1, &heal) && heal == 100.f); /* Savage Feeding, Gorging */
    OskHowlInfo w;
    CHECK(osk_blessings_set_howl(&b, OSK_HOWL_TERROR));
    osk_blessings_howl(&b, &w);
    CHECK(w.fear && w.shout_form == OSK_LYCAN_HOWL_TERROR);
    osk_blessings_set_howl(&b, OSK_HOWL_HUNT), osk_blessings_howl(&b, &w);
    CHECK(w.detect && w.shows_state);
    osk_blessings_set_howl(&b, OSK_HOWL_BROTHERHOOD), osk_blessings_howl(&b, &w);
    CHECK(w.summon_count == 2 && w.summons == 2);
    b.beast_form_time_left_s = 20.f;
    osk_blessings_take_events(&b);
    osk_blessings_update_real_time(&b, 6.f);
    CHECK(osk_blessings_take_events(&b) & OSK_BEV_BEAST_WARN);
    osk_blessings_set_player(&b, 46, 0, 1); /* a killmove plays: the form waits for its end */
    osk_blessings_update_real_time(&b, 60.f);
    CHECK(b.beast_form_active);
    osk_blessings_set_player(&b, 46, 0, 0);
    osk_blessings_update_real_time(&b, 0.1f);
    CHECK(!b.beast_form_active && (osk_blessings_take_events(&b) & OSK_BEV_BEAST_END));
    NEAR(osk_blessings_revert_health(5.f, 200.f), 70.f, 1e-4f);
    osk_blessings_compute(&b, 0, &o);
    CHECK(!o.forced_unarmed && o.claw_damage == 0.f);
}

static void test_vampire_lord(void) {
    OskBlessings b;
    OskBlessingBonuses o;
    OskLordPowerInfo p;
    osk_blessings_init(&b);
    CHECK(!osk_blessings_lord_start(&b));
    osk_blessings_set_vampire_lord(&b, 1); /* Harkon's bite */
    osk_blessings_set_player(&b, 20, 0, 0);
    CHECK(b.vampire_stage == 1 && osk_blessings_lord_start(&b) && b.lord_stance == OSK_VL_HOVER);
    osk_blessings_compute(&b, 0, &o);
    CHECK(o.vampire_lord_active && o.forced_unarmed && (o.attacked_on_sight & OSK_HOSTILE_VAMPIRE_LORD) && o.claw_damage > 0.f);
    CHECK(osk_blessings_lord_power(&b, OSK_VLP_DRAIN_LIFE, &p) && p.magnitude > 0.f);
    CHECK(osk_blessings_lord_power(&b, OSK_VLP_RAISE_DEAD, &p) && osk_blessings_lord_power(&b, OSK_VLP_BATS, &p) && p.cost == 25.f);
    static const OskLordPower gated[] = {OSK_VLP_VAMPIRIC_GRIP, OSK_VLP_SUMMON_GARGOYLE, OSK_VLP_CORPSE_CURSE, OSK_VLP_MIST_FORM,
                                         OSK_VLP_SUPERNATURAL_REFLEXES, OSK_VLP_DETECT_ALL};
    for (u32 i = 0; i < sizeof gated / sizeof gated[0]; i++) CHECK(!osk_blessings_lord_power(&b, gated[i], &p) && !osk_blessings_lord_select(&b, gated[i]));
    CHECK(osk_blessings_lord_toggle_stance(&b) == OSK_VL_GROUND);
    CHECK(!osk_blessings_lord_power(&b, OSK_VLP_DRAIN_LIFE, &p) && osk_blessings_lord_power(&b, OSK_VLP_BATS, &p)); /* claws on the ground */
    CHECK(osk_blessings_lord_toggle_stance(&b) == OSK_VL_HOVER);
    for (int i = 0; i < 200; i++) osk_blessings_lord_kill(&b, i & 1, 1, 1);
    CHECK(b.lord_earned == OSK_LP_COUNT && b.lord_bites == 100);
    for (int pass = 0; pass < 11; pass++)
        for (u32 k = 0; k < OSK_LP_COUNT; k++) osk_blessings_lord_perk_take(&b, (OskLordPerk)k);
    for (u32 k = 0; k < OSK_LP_COUNT; k++) CHECK(osk_blessings_has_lord_perk(&b, (OskLordPerk)k));
    for (u32 i = 0; i < sizeof gated / sizeof gated[0]; i++) CHECK(osk_blessings_lord_power(&b, gated[i], &p) && osk_blessings_lord_select(&b, gated[i]));
    CHECK(osk_blessings_lord_power(&b, OSK_VLP_BATS, &p));
    NEAR(p.cost, 25.f * 0.67f, 1e-3f); /* Unearthly Will */
    CHECK(osk_blessings_lord_kill(&b, 1, 1, 1) && !osk_blessings_lord_kill(&b, 0, 1, 1)); /* Blood Healing: bites */
    OskBlessingsSave sv;
    osk_blessings_save_fill(&b, &sv);
    OskBlessings c;
    osk_blessings_init(&c);
    CHECK(osk_blessings_save_apply(&c, &sv, sizeof sv) && c.lord_perks == b.lord_perks && c.lord_active && c.lord_bites == b.lord_bites);
    CHECK(!osk_blessings_save_apply(&c, &sv, 10));
    osk_blessings_lord_end(&b);
    CHECK(!b.lord_active && osk_blessings_lord_toggle_stance(&b) == -1);
}

static void test_speech_and_stats(void) {
    OskSpeechGmst g;
    osk_speech_defaults(&g);
    CHECK(osk_speech_intimidate(&g, 50.f, 20, 15.f, 10, 2, 1.f) && !osk_speech_intimidate(&g, 15.f, 5, 50.f, 40, 2, 1.f));
    CHECK(!osk_speech_intimidate(&g, 100.f, 50, 0.f, 10, 4, 1.f)); /* the foolhardy never give in */
    CHECK(osk_speech_bribe_cost(&g, 100.f, 10, 15.f, 10, 2, 1.f) < osk_speech_bribe_cost(&g, 15.f, 10, 15.f, 10, 2, 1.f));
    const s32 p = osk_stat_get("Persuasions"), i = osk_stat_get("Intimidations"), b = osk_stat_get("Bribes"), w = osk_stat_get("Brawls Won");
    osk_stat_record_speech(OSK_STAT_PERSUADE), osk_stat_record_speech(OSK_STAT_INTIMIDATE), osk_stat_record_speech(OSK_STAT_BRIBE);
    osk_stat_record_brawl_won();
    CHECK(osk_stat_get("Persuasions") == p + 1 && osk_stat_get("Intimidations") == i + 1 && osk_stat_get("Bribes") == b + 1 &&
          osk_stat_get("Brawls Won") == w + 1);
    OskBlessings v;
    osk_blessings_init(&v);
    osk_blessings_vampire_infect(&v, 1);
    const s32 days = osk_stat_get("Days as a Vampire");
    osk_blessings_advance_game_hours(&v, 49.f);
    CHECK(osk_stat_get("Days as a Vampire") == days + 2);
    osk_blessings_set_werewolf(&v, 1);
    const s32 wd = osk_stat_get("Days as a Werewolf");
    osk_blessings_advance_game_hours(&v, 25.f);
    CHECK(osk_stat_get("Days as a Werewolf") == wd + 1);
}

/* ------------------------------------------------------------------ the game's own records */
static void test_records(void) {
    char path[1024];
    const char *d = getenv("OSK_DATA"), *home = getenv("HOME");
    if (d) snprintf(path, sizeof path, "%s/records.osk", d);
    else snprintf(path, sizeof path, "%s/OpenSK-Vita-data/records.osk", home ? home : ".");
    struct stat st;
    if (stat(path, &st)) { printf("no %s: records part skipped\n", path); return; }
    OskPak *pak = osk_pak_mount(path);
    CHECK(pak);
    static OskMagicData D;
    CHECK(osk_magic_data_open(&D));
    OskMagicSpell s;
    /* Flames: the fear of Intense Flames is compiled, not skipped */
    CHECK(osk_magic_load_spell(&D, 0x12FCDu, &s) && s.effect_count == 2 && !s.effects[1].skipped);
    CHECK(s.effects[1].gate.on && s.effects[1].gate.perk == OSK_PERK_INTENSE_FLAMES && s.effects[1].gate.health_below == 20);
    /* the three walls leave their hazards */
    static const u32 walls[3] = {0x35D7Fu, 0x35D80u, 0x35D81u};
    for (int i = 0; i < 3; i++) {
        CHECK(osk_magic_load_spell(&D, walls[i], &s) && s.hazard);
        CHECK(s.hazard->limit == 10 && s.hazard->lifetime == 30.f && s.hazard->payload.effect_count >= 1);
        NEAR(s.hazard->interval, 0.3f, 1e-5f);
    }
    CHECK(osk_magic_load_spell(&D, 0x1A4CCu, &s) && s.effects[0].archetype == OSK_MGEF_ARCH_TELEKINESIS && s.cast_type == OSK_CAST_CONCENTRATION);
    CHECK(osk_magic_load_spell(&D, 0x21143u, &s) && s.effects[0].archetype == OSK_MGEF_ARCH_GUIDE);
    CHECK(osk_magic_load_spell(&D, OSK_VAMP_POWER_SIGHT, &s) && s.effects[0].archetype == OSK_MGEF_ARCH_NIGHT_EYE);
    CHECK(osk_magic_load_spell(&D, OSK_LYCAN_POWER_BEAST, &s));
    int wolf = 0;
    for (u32 i = 0; i < s.effect_count; i++) wolf |= s.effects[i].archetype == OSK_MGEF_ARCH_WEREWOLF;
    CHECK(wolf);
    /* every spell of the game loads, and no effect has an archetype outside the table */
    const OskMagicHazardDef *ml = osk_magic_load_hazard(&D, 0x0003FA51u); /* what Magelight leaves: nothing but a light */
    CHECK(ml && ml->light.radius == 450.f && ml->model && !ml->payload.effect_count && ml->limit == 1 && ml->flags & OSK_HAZD_F_INHERIT_DURATION);
    const OskMagicHazardDef *ff = osk_magic_load_hazard(&D, 0x0003E074u);
    CHECK(ff && ff->lifetime == 7.f && ff->payload.effect_count && ff->sound && ff->model);
    const OskMagicHazardDef *gc = osk_magic_load_hazard(&D, 0x000FEAD3u);
    CHECK(gc && osk_magic_load_hazard(&D, 0x000FEAD3u) == gc);
    /* explosions: the effect's own goes off even without a projectile (Fire Storm; a giant's slam), the projectile's is another matter */
    CHECK(osk_magic_load_spell(&D, 0x7A82Bu, &s) && s.expl_own && s.expl && s.art_expl && s.delivery == OSK_DELIVERY_SELF);
    CHECK(osk_magic_load_spell(&D, 0x104D43u, &s) && s.expl_own && s.expl == 0x104D46u && s.delivery == OSK_DELIVERY_CONTACT);
    CHECK(osk_magic_load_spell(&D, 0x12FCDu, &s) && !s.expl_own);
    const int survival = osk_magic_load_spell(&D, 0x05000990u, &s);
    osk_magic_data_close(&D);
    static const u32 ills[] = {OSK_DISEASE_SPEL_ROCKJOINT, OSK_DISEASE_SPEL_WITBANE, OSK_DISEASE_SPEL_ATAXIA, OSK_DISEASE_SPEL_BONE_BREAK_FEVER,
                               OSK_DISEASE_SPEL_BRAIN_ROT, OSK_DISEASE_SPEL_RATTLES, OSK_DISEASE_SPEL_SANGUINARE};
    for (u32 i = 0; i < sizeof ills / sizeof ills[0]; i++) { /* the built-in table says what the records say */
        OskDiseaseDef def;
        CHECK(osk_blessings_disease_load(ills[i], &def) && def.payload_count >= 1);
        OskBlessings b;
        osk_blessings_init(&b);
        osk_blessings_contract_form(&b, ills[i], 0.f, 0.f);
        /* (Survival Mode's plugin gives each a second effect, for when the mode is off or on) */
        for (u32 k = 0; k < (survival ? 1u : def.payload_count); k++) NEAR(osk_blessings_disease_av(&b, def.payload[k].av), def.payload[k].delta, 1e-3f);
        CHECK(def.becomes_vampire == (ills[i] == OSK_DISEASE_SPEL_SANGUINARE));
    }
    osk_pak_unmount(pak);
}

int main(void) {
    test_all_archetypes();
    test_over_the_dead();
    test_new_archetypes();
    test_held();
    test_status_archetypes();
    test_peak();
    test_perk_entries();
    test_settings();
    test_more_perk_entries();
    test_more_settings();
    test_resistances();
    test_queries();
    test_dual_and_perks();
    test_hazards_left();
    test_walls_and_beams();
    test_speed_values();
    test_power_attacks();
    test_crossbow();
    test_arrows();
    test_brawl();
    test_would_kill();
    test_diseases();
    test_vampire();
    test_werewolf();
    test_vampire_lord();
    test_speech_and_stats();
    test_records();
    printf("magic and combat parity: all passed\n");
    return 0;
}
