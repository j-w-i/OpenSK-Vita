/* engine/magic host tests (Agent M1): cost / resistance formulas against the Skyrim.esm GMSTs and the converted
 * starter spells (values copied from `osk-records dump` of records.osk v1.5), casting state machines, projectiles,
 * shout cooldown, taper (burn), Light, save blob round trip, fx budget. Synthetic targets, no data files. */
#include "core_check.h"
#include "game/perks.h"
#include "magic/magic.h"
#include "magic/magic_fx.h"
#include "save/save.h"

#include <math.h>
#include <string.h>
#include <time.h>

#define NEAR(a, b, eps) CHECK(fabsf((f32)(a) - (f32)(b)) <= (eps))

/* ---- synthetic world: player (id 0) + 2 actors ---- */
static OskActorValues g_av[3];
static f32 g_res[3][OSK_MAGIC_RES_COUNT];
static u32 g_hits[3], g_kills[3], g_first[3];
static f32 g_push[3];
static u32 g_sounds, g_loops, g_stops;
static f32 g_wall = 1e9f; /* static raycast: wall distance along +Y */
static u32 g_perks[16], g_perk_n, g_staggers[3];

static int t_has_perk(void *u, u32 perk) {
    (void)u;
    for (u32 i = 0; i < g_perk_n; i++)
        if (g_perks[i] == perk) return 1;
    return 0;
}
static void give_perk(u32 perk) {
    if (g_perk_n < 16 && !t_has_perk(NULL, perk)) g_perks[g_perk_n++] = perk;
}

static int idx_of(u32 id) { return id == 0 ? 0 : id == 0x1000 ? 1 : id == 0x2000 ? 2 : -1; }
static int t_target(void *u, u32 id, OskMagicTargetInfo *o) {
    (void)u;
    int i = idx_of(id);
    if (i < 0) return 0;
    o->av = &g_av[i];
    memcpy(o->resist, g_res[i], sizeof o->resist);
    o->dead = g_av[i].cur[0] <= 0.f;
    return 1;
}
static void t_hit(void *u, u32 id, const OskMagicHitEvent *e) {
    (void)u;
    int i = idx_of(id);
    if (i < 0) return;
    g_hits[i]++;
    g_kills[i] += e->killed;
    g_first[i] += e->first;
    if (e->archetype == OSK_MGEF_ARCH_STAGGER) {
        g_staggers[i]++;
        g_push[i] = sqrtf(e->push[0] * e->push[0] + e->push[1] * e->push[1]);
    }
}
static int t_ray(void *u, const f32 o[3], const f32 d[3], f32 len, f32 *t) {
    (void)u;
    if (d[1] <= 0.01f) return 0;
    f32 tw = (g_wall - o[1]) / d[1];
    if (tw >= 0.f && tw <= len) { *t = tw; return 1; }
    return 0;
}
static u32 t_sound(void *u, u32 s, const f32 p[3], int loop) { (void)u; (void)p; (void)s; g_sounds++; g_loops += loop; return 7; }
static void t_stop(void *u, u32 v) { (void)u; (void)v; g_stops++; }

static void reset_world(void) {
    for (int i = 0; i < 3; i++) osk_av_init(&g_av[i], 100.f, 100.f, 100.f);
    memset(g_res, 0, sizeof g_res);
    memset(g_hits, 0, sizeof g_hits);
    memset(g_kills, 0, sizeof g_kills);
    memset(g_first, 0, sizeof g_first);
    memset(g_push, 0, sizeof g_push);
    memset(g_staggers, 0, sizeof g_staggers);
    g_perk_n = 0;
    g_sounds = g_loops = g_stops = 0;
    g_wall = 1e9f;
}

/* ---- spells as magic_data.c resolves them from records.osk (osk-records dump, 2026-12-08) ---- */
static OskMagicEffect fx_value(u32 mgef, s16 av, f32 mag, f32 dur, int detrimental, s16 resist) {
    OskMagicEffect e;
    memset(&e, 0, sizeof e);
    e.mgef = mgef;
    e.flags = detrimental ? (OSK_MGEF_F_HOSTILE | OSK_MGEF_F_DETRIMENTAL) : 0;
    e.archetype = OSK_MGEF_ARCH_VALUE_MOD;
    e.av = av, e.second_av = -1, e.resist_av = resist, e.skill = 20;
    e.magnitude = mag, e.duration = dur;
    return e;
}
static void make_flames(OskMagicSpell *s) { /* SPEL 00012FCD: FireDamageConcAimed 8/s, taper 0.3 over 0.1 s, FlamesProjectile */
    memset(s, 0, sizeof *s);
    s->form_id = 0x12FCD;
    strcpy(s->name, "Flames");
    s->cast_type = OSK_CAST_CONCENTRATION, s->delivery = OSK_DELIVERY_AIMED, s->fx = OSK_MAGIC_FX_FIRE;
    s->equip = OSK_EQUP_EITHER_HAND;
    s->base_cost = 14.f;
    s->skill = 20;
    s->effects[0] = fx_value(0x13CA9, OSK_AVI_HEALTH, 8.f, 1.f, 1, 41);
    s->effects[0].taper_weight = 0.3f, s->effects[0].taper_duration = 0.1f;
    s->effects[1] = fx_value(0xF392F, 1, 99.f, 15.f, 0, -1);
    s->effects[1].archetype = OSK_MGEF_ARCH_DEMORALIZE, s->effects[1].skipped = 1; /* perk-gated (MGEF conditions 7) */
    s->effect_count = 2;
    s->proj.form = 0x12FCF, s->proj.type = OSK_PROJ_FLAME, s->proj.speed = 1000.f, s->proj.range = 768.f, s->proj.radius = 10.f;
    s->sounds[OSK_MGEF_SND_CAST_LOOP] = 0x3E5E4;
    s->hand_light.radius = 36.f, s->hand_light.rgb[0] = 1.f;
    s->proj.light.radius = 300.f, s->proj.light.rgb[0] = 1.f;
}
static void make_sparks(OskMagicSpell *s) { /* SPEL 0002DD2A: ShockDamageConcAimed 8/s dual AV magicka weight 1, beam 1024 */
    memset(s, 0, sizeof *s);
    s->form_id = 0x2DD2A;
    s->cast_type = OSK_CAST_CONCENTRATION, s->delivery = OSK_DELIVERY_AIMED, s->fx = OSK_MAGIC_FX_SHOCK;
    s->base_cost = 19.f, s->skill = 20;
    s->effects[0] = fx_value(0x13CAB, OSK_AVI_HEALTH, 8.f, 1.f, 1, 42);
    s->effects[0].archetype = OSK_MGEF_ARCH_DUAL_VALUE_MOD, s->effects[0].second_av = OSK_AVI_MAGICKA, s->effects[0].second_av_weight = 1.f;
    s->effect_count = 1;
    s->proj.form = 0x34190, s->proj.type = OSK_PROJ_BEAM, s->proj.speed = 20000.f, s->proj.range = 1024.f, s->proj.radius = 10.f;
}
static void make_firebolt(OskMagicSpell *s) { /* SPEL 00012FD0: 25 fire, taper 0.3/1 s, missile 2500 u/s, charge 0.5 */
    memset(s, 0, sizeof *s);
    s->form_id = 0x12FD0;
    s->cast_type = OSK_CAST_FIRE_AND_FORGET, s->delivery = OSK_DELIVERY_AIMED, s->fx = OSK_MAGIC_FX_FIRE;
    s->base_cost = 41.f, s->skill = 20, s->charge_time = 0.5f;
    s->effects[0] = fx_value(0x12F03, OSK_AVI_HEALTH, 25.f, 0.f, 1, 41);
    s->effects[0].taper_weight = 0.3f, s->effects[0].taper_duration = 1.f;
    s->effect_count = 1;
    s->proj.form = 0x12E84, s->proj.type = OSK_PROJ_MISSILE, s->proj.speed = 2500.f, s->proj.range = 10000.f, s->proj.radius = 10.f;
    s->proj.light.radius = 300.f;
    s->sounds[OSK_MGEF_SND_RELEASE] = 0x3C8FB;
}
static void make_healing(OskMagicSpell *s) { /* SPEL 00012FCC: RestoreHealthConcSelf 10/s, cost 12/s */
    memset(s, 0, sizeof *s);
    s->form_id = 0x12FCC;
    s->cast_type = OSK_CAST_CONCENTRATION, s->delivery = OSK_DELIVERY_SELF, s->fx = OSK_MAGIC_FX_HEAL;
    s->base_cost = 12.f, s->skill = 22;
    s->effects[0] = fx_value(0x1CEA4, OSK_AVI_HEALTH, 10.f, 1.f, 0, -1);
    s->effects[1] = fx_value(0x4250D, OSK_AVI_STAMINA, 10.f, 1.f, 0, -1);
    s->effects[1].skipped = 1; /* SPEL cond_mask bit 1 (Respite perk) */
    s->effect_count = 2;
}
static void make_candlelight(OskMagicSpell *s) { /* SPEL 00043324: LightFFSelf 60 s, LIGH 0003FA58 radius 450 */
    memset(s, 0, sizeof *s);
    s->form_id = 0x43324;
    s->cast_type = OSK_CAST_FIRE_AND_FORGET, s->delivery = OSK_DELIVERY_SELF, s->fx = OSK_MAGIC_FX_LIGHT;
    s->base_cost = 21.f, s->skill = 18, s->charge_time = 0.5f;
    s->effects[0].mgef = 0x1EA6C, s->effects[0].archetype = OSK_MGEF_ARCH_LIGHT, s->effects[0].magnitude = 5.f;
    s->effects[0].duration = 60.f;
    s->effect_count = 1;
    s->effect_light.radius = 450.f, s->effect_light.rgb[2] = 1.f;
}
static void make_force(OskMagicShout *sh) { /* SHOU 00013E07: Fus/Ro/Dah, recovery 15/20/45, stagger 0.75/1.25/1.5 + damage 2/5/10 */
    memset(sh, 0, sizeof *sh);
    sh->form_id = 0x13E07;
    strcpy(sh->name, "Unrelenting Force");
    const f32 mag[3] = {0.75f, 1.25f, 1.5f}, dmg[3] = {2.f, 5.f, 10.f}, rec[3] = {15.f, 20.f, 45.f};
    for (int k = 0; k < 3; k++) {
        OskMagicSpell *s = &sh->spells[k];
        s->form_id = 0x13E09 + (u32)k;
        s->type = OSK_SPEL_VOICE, s->cast_type = OSK_CAST_FIRE_AND_FORGET, s->delivery = OSK_DELIVERY_AIMED;
        s->fx = OSK_MAGIC_FX_FORCE, s->skill = -1;
        s->effects[0].mgef = 0x13E08, s->effects[0].archetype = OSK_MGEF_ARCH_STAGGER, s->effects[0].magnitude = mag[k];
        s->effects[0].flags = OSK_MGEF_F_HOSTILE;
        s->effects[1] = fx_value(0xEA075, OSK_AVI_HEALTH, dmg[k], 0.f, 1, -1);
        s->effect_count = 2;
        s->proj.form = 0x13DF4, s->proj.type = OSK_PROJ_CONE, s->proj.speed = 1536.f, s->proj.range = 1000.f;
        s->proj.cone_spread = 15.f, s->proj.impact_force = 50.f, s->proj.radius = 16.f;
        sh->recovery[k] = rec[k];
    }
    sh->word_count = 3;
}

static OskMagic g_m;
static OskMagicFrameIn g_in;
/* T-QUEST5: quest event hooks */
static u32 g_casts[4], g_ncast, g_eff_id[8], g_eff_mgef[8], g_neff;
static void t_cast(void *u, u32 spell) { (void)u; if (g_ncast < 4) g_casts[g_ncast] = spell; g_ncast++; }
static void t_effect(void *u, u32 id, u32 spell, u32 mgef) {
    (void)u, (void)spell;
    if (g_neff < 8) g_eff_id[g_neff] = id, g_eff_mgef[g_neff] = mgef;
    g_neff++;
}

static void setup(void) {
    reset_world();
    g_ncast = g_neff = 0;
    OskMagicHooks h = {NULL, t_target, t_hit, t_ray, t_sound, t_stop, NULL, t_cast, t_effect, t_has_perk};
    osk_magic_init(&g_m, &h, NULL);
    memset(&g_in, 0, sizeof g_in);
    g_in.dt = 1.f / 30.f;
    g_in.ready = 1;
    g_in.caster_av = &g_av[0];
    g_in.caster_height = 120.f;
    for (int h2 = 0; h2 < 2; h2++) g_in.hand[h2][0] = (h2 ? 20.f : -20.f), g_in.hand[h2][2] = 100.f;
    g_in.aim_origin[2] = 120.f;
    g_in.aim_dir[1] = 1.f;
    for (int k = 0; k < 5; k++) g_in.skill[k] = 15.f;
    /* actor 0x1000 at 300 u ahead, 0x2000 at 900 u ahead and 400 u to the side */
    OskCombatCapsule c[2] = {{{0.f, 300.f, 0.f}, 30.f, 120.f, 1}, {{400.f, 900.f, 0.f}, 30.f, 120.f, 2}};
    u32 ids[2] = {0x1000, 0x2000};
    osk_magic_set_targets(&g_m, c, ids, 2);
}

static void run(f32 seconds) {
    int n = (int)(seconds / g_in.dt + 0.5f);
    for (int i = 0; i < n; i++) osk_magic_update(&g_m, &g_in);
}

static void test_formulas(void) {
    OskMagicGmst g;
    osk_magic_gmst_defaults(&g);
    /* auto-calc formula reproduces the stored SPIT costs of the starter set */
    NEAR(osk_magic_effect_cost(1.5f, 8.f, 1.f, 1), 14.8f, 0.1f);   /* Flames: stored 14 */
    NEAR(osk_magic_effect_cost(1.95f, 8.f, 1.f, 1), 19.2f, 0.1f);  /* Sparks: stored 19 */
    NEAR(osk_magic_effect_cost(1.2f, 25.f, 0.f, 0), 41.4f, 0.1f);  /* Firebolt: stored 41 */
    NEAR(osk_magic_effect_cost(0.5f, 5.f, 60.f, 0), 21.0f, 0.2f);  /* Candlelight: stored 21 */
    /* skill reduction: 1 - (skill * 0.0025)^0.65 */
    NEAR(osk_magic_skill_cost(100.f, 0.f, &g), 100.f, 1e-3f);
    NEAR(osk_magic_skill_cost(100.f, 100.f, &g), 100.f * (1.f - powf(0.25f, 0.65f)), 1e-2f); /* 59.4 */
    NEAR(osk_magic_skill_cost(41.f, 15.f, &g), 41.f * (1.f - powf(0.0375f, 0.65f)), 1e-3f);    /* Firebolt at 15: 35.8 */
    /* resistance */
    f32 r[4] = {50.f, 0.f, 0.f, 0.f};
    NEAR(osk_magic_resist_mult(r, 41, &g), 0.5f, 1e-5f);
    NEAR(osk_magic_resist_mult(r, 42, &g), 1.f, 1e-5f);
    r[0] = 100.f;
    NEAR(osk_magic_resist_mult(r, 41, &g), 0.15f, 1e-5f); /* capped at 85 */
    r[3] = 20.f;
    NEAR(osk_magic_resist_mult(r, 41, &g), 0.15f * 0.8f, 1e-5f);
    CHECK(osk_magic_resist_index(43) == OSK_MAGIC_RES_FROST && osk_magic_resist_index(24) == -1);
    CHECK(osk_magic_gmst_set(&g, "fMagicPCSkillCostScale", 0.5f) == 1 && g.skill_cost_scale == 0.5f);
    CHECK(osk_magic_gmst_set(&g, "fNope", 1.f) == 0);
}

static void test_flames(void) {
    OskMagicSpell s;
    make_flames(&s);
    setup();
    CHECK(osk_magic_equip(&g_m, OSK_MAGIC_HAND_RIGHT, &s));
    g_in.held[1] = 1;
    run(1.0f);
    CHECK(g_m.hand[1].state == OSK_MAGIC_ST_CASTING);
    /* 8 dmg/s for ~1 s (first frame casts too) + taper; skipped perk effect never applied */
    CHECK(g_av[1].cur[0] < 100.f - 7.5f && g_av[1].cur[0] > 100.f - 10.5f);
    CHECK(g_av[2].cur[0] == 100.f); /* off-axis actor untouched */
    CHECK(g_first[1] == 1 && g_hits[1] > 20);
    CHECK(g_m.st.effects_skipped > 0);
    /* magicka: cost 14/s * (1 - 0.0375^0.65) = 12.2/s */
    f32 per_s = osk_magic_skill_cost(14.f, 15.f, &g_m.gmst);
    NEAR(100.f - g_av[0].cur[1], per_s * 1.0f, per_s * 0.08f);
    CHECK(g_loops == 1);
    f32 lights[4][8];
    CHECK(osk_magic_lights(&g_m, lights, 4) == 1 && lights[0][3] == 300.f); /* stream light */
    g_in.held[1] = 0;
    run(0.5f);
    CHECK(g_m.hand[1].state == OSK_MAGIC_ST_IDLE && g_stops == 1);
    /* fire resistance halves it */
    setup();
    g_res[1][OSK_MAGIC_RES_FIRE] = 50.f;
    osk_magic_equip(&g_m, OSK_MAGIC_HAND_LEFT, &s);
    g_in.held[0] = 1;
    run(1.0f);
    CHECK(g_av[1].cur[0] < 100.f - 3.5f && g_av[1].cur[0] > 100.f - 5.5f);
    /* a wall between caster and target blocks the stream */
    setup();
    g_wall = 150.f;
    osk_magic_equip(&g_m, OSK_MAGIC_HAND_LEFT, &s);
    g_in.held[0] = 1;
    run(1.0f);
    CHECK(g_av[1].cur[0] == 100.f && g_m.hand[0].stream_len < 160.f);
    /* out of magicka: stops */
    setup();
    g_av[0].cur[1] = 3.f;
    osk_magic_equip(&g_m, OSK_MAGIC_HAND_LEFT, &s);
    g_in.held[0] = 1;
    run(1.0f);
    CHECK(g_m.hand[0].state != OSK_MAGIC_ST_CASTING && g_av[0].cur[1] < 1.f);
}

static void test_sparks(void) {
    OskMagicSpell s;
    make_sparks(&s);
    setup();
    osk_magic_equip(&g_m, OSK_MAGIC_HAND_RIGHT, &s);
    g_in.held[1] = 1;
    run(1.0f);
    CHECK(g_av[1].cur[0] < 92.5f && g_av[1].cur[0] > 89.f);
    NEAR(100.f - g_av[1].cur[1], 100.f - g_av[1].cur[0], 0.01f); /* magicka damaged by the same amount (weight 1) */
    /* on Legendary they lose a quarter of the health, and as much magicka as ever (TESV.exe FUN_006704b0) */
    const f32 hp = 100.f - g_av[1].cur[0], mp = 100.f - g_av[1].cur[1];
    OskCombatGmst cg;
    osk_combat_gmst_defaults(&cg);
    osk_combat_set_difficulty(OSK_DIFF_LEGENDARY, &cg);
    setup();
    osk_magic_equip(&g_m, OSK_MAGIC_HAND_RIGHT, &s);
    g_in.held[1] = 1;
    run(1.0f);
    NEAR(100.f - g_av[1].cur[0], hp * 0.25f, 0.02f);
    NEAR(100.f - g_av[1].cur[1], mp, 0.02f);
    osk_combat_set_difficulty(OSK_DIFF_ADEPT, &cg);
}

static void test_firebolt(void) {
    OskMagicSpell s;
    make_firebolt(&s);
    setup();
    osk_magic_equip(&g_m, OSK_MAGIC_HAND_RIGHT, &s);
    g_in.held[1] = 1;
    run(0.3f);
    CHECK(g_m.hand[1].state == OSK_MAGIC_ST_CHARGING);
    g_in.held[1] = 0; /* released before charged: cancelled, nothing spent */
    run(0.1f);
    CHECK(g_m.hand[1].state == OSK_MAGIC_ST_IDLE && g_av[0].cur[1] == 100.f && g_m.st.projectiles_fired == 0);
    g_in.held[1] = 1;
    run(0.6f);
    CHECK(g_m.hand[1].state == OSK_MAGIC_ST_READY);
    g_in.held[1] = 0;
    run(1.f / 30.f);
    /* the bolt leaves at the release clip's SpellFire_Event (MRh_Release 0.167 s), not with the button; paid then */
    CHECK(g_m.st.projectiles_fired == 0 && g_m.hand[1].state == OSK_MAGIC_ST_RELEASE && g_av[0].cur[1] == 100.f);
    run(OSK_MAGIC_SPELLFIRE_AIMED + 1.f / 30.f);
    CHECK(g_m.st.projectiles_fired == 1 && g_m.st.live_projectiles == 1 && g_m.hand[1].fired == 1);
    NEAR(100.f - g_av[0].cur[1], osk_magic_skill_cost(41.f, 15.f, &g_m.gmst), 0.01f);
    f32 lights[4][8];
    CHECK(osk_magic_lights(&g_m, lights, 4) >= 1);
    run(0.3f); /* 300 u at 2500 u/s: hit within 0.12 s */
    CHECK(g_m.st.projectile_hits == 1 && g_m.st.live_projectiles == 0);
    NEAR(g_av[1].cur[0], 75.f, 0.01f + 7.5f); /* 25 instant, then the 7.5 burn over 1 s */
    run(1.2f);
    NEAR(g_av[1].cur[0], 100.f - 25.f - 7.5f, 0.05f);
    CHECK(g_hits[1] >= 2 && g_first[1] == 1);
    /* not enough magicka: fizzles, nothing fired */
    setup();
    g_av[0].cur[1] = 10.f;
    osk_magic_equip(&g_m, OSK_MAGIC_HAND_RIGHT, &s);
    g_in.held[1] = 1;
    run(0.2f);
    CHECK(g_m.st.fizzles == 1 && g_m.hand[1].state == OSK_MAGIC_ST_IDLE);
    /* kill: 4 bolts on a 100-health target; dead targets take nothing more */
    setup();
    osk_magic_equip(&g_m, OSK_MAGIC_HAND_RIGHT, &s);
    g_av[0].cur[1] = 1000.f, g_av[0].base[1] = 1000.f;
    for (int k = 0; k < 4; k++) {
        g_in.held[1] = 1;
        run(0.6f);
        g_in.held[1] = 0;
        run(0.5f);
    }
    run(1.5f);
    CHECK(g_kills[1] == 1 && g_av[1].cur[0] == 0.f);
}

/* A staff (its enchantment as the spell): paid from the hand's staff charge, never magicka; it leaves at the staff release
 * clip's SpellFire_Event; empty, it does nothing. NPC casts: an NPC's Firebolt reaches the player capsule and another
 * NPC, its magicka pays (Skyrim's NPC cost), and without the magicka it is not cast. */
static void test_staff_and_npc_casts(void) {
    OskMagicSpell s;
    make_firebolt(&s);
    s.staff = 1;
    setup();
    osk_magic_equip(&g_m, OSK_MAGIC_HAND_RIGHT, &s);
    CHECK(!osk_magic_can_dual_cast(&g_m));
    g_m.hand[1].staff_charge = 50.f, g_m.hand[1].staff_cost = 20.f;
    for (int k = 0; k < 2; k++) {
        g_in.held[1] = 1;
        run(0.6f);
        g_in.held[1] = 0;
        run(OSK_MAGIC_SPELLFIRE_AIMED + 1.f / 30.f);
        CHECK(g_m.hand[1].fired == (u32)k); /* (not yet: the staff's release is slower) */
        run(OSK_MAGIC_SPELLFIRE_STAFF - OSK_MAGIC_SPELLFIRE_AIMED + 2.f / 30.f);
        CHECK(g_m.hand[1].fired == (u32)k + 1);
    }
    NEAR(g_m.hand[1].staff_charge, 10.f, 0.01f);
    NEAR(g_m.hand[1].staff_spent, 40.f, 0.01f);
    CHECK(g_av[0].cur[1] == 100.f);
    g_in.held[1] = 1; /* 10 left, 20 a cast: nothing */
    run(0.2f);
    CHECK(g_m.st.fizzles == 1 && g_m.hand[1].state == OSK_MAGIC_ST_IDLE);
    g_in.held[1] = 0;
    run(0.1f);

    /* NPC 0x2000 at (400, 900) casts at the player (feet at the origin) */
    make_firebolt(&s);
    setup();
    const OskCombatCapsule pc = {{0.f, 0.f, 0.f}, 22.f, 128.f, 0x14};
    osk_magic_set_player_capsule(&g_m, &pc);
    f32 o[3] = {400.f, 870.f, 100.f}, d[3] = {-400.f, -870.f, -10.f};
    f32 l = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    for (int k = 0; k < 3; k++) d[k] /= l;
    const f32 cost = osk_magic_npc_cost(&g_m, &s, 15.f);
    CHECK(cost > 0.f && cost < s.base_cost);
    CHECK(osk_magic_npc_cast(&g_m, &s, 0x2000, 1, 15.f, o, d, 0.f));
    NEAR(100.f - g_av[2].cur[1], cost, 0.01f);
    CHECK(g_m.npc_casts == 1);
    run(1.f);
    CHECK(g_m.npc_hits_player == 1 && g_first[0] == 1 && g_av[0].cur[0] < 80.f);
    CHECK(g_hits[2] == 0); /* never its caster */
    /* at the other NPC (0x1000 at (0, 300)) */
    d[0] = -400.f, d[1] = -570.f, d[2] = 0.f;
    l = sqrtf(d[0] * d[0] + d[1] * d[1]);
    d[0] /= l, d[1] /= l;
    CHECK(osk_magic_npc_cast(&g_m, &s, 0x2000, 1, 15.f, o, d, 0.f));
    run(1.f);
    CHECK(g_first[1] == 1 && g_av[1].cur[0] < 80.f);
    /* no magicka: no spell */
    g_av[2].cur[1] = cost * 0.5f;
    CHECK(!osk_magic_npc_cast(&g_m, &s, 0x2000, 1, 15.f, o, d, 0.f));
    CHECK(g_m.npc_casts == 2);
}

static void test_healing_light(void) {
    OskMagicSpell h, c;
    make_healing(&h);
    make_candlelight(&c);
    setup();
    g_av[0].cur[0] = 40.f;
    osk_magic_equip(&g_m, OSK_MAGIC_HAND_LEFT, &h);
    osk_magic_equip(&g_m, OSK_MAGIC_HAND_RIGHT, &c);
    g_in.held[0] = 1;
    run(2.0f);
    CHECK(g_av[0].cur[0] > 59.f && g_av[0].cur[0] < 61.5f); /* 10/s */
    CHECK(g_av[0].cur[2] == 100.f);                          /* Respite effect skipped */
    g_in.held[0] = 0;
    g_in.held[1] = 1;
    run(0.6f);
    g_in.held[1] = 0;
    run(0.1f);
    CHECK(osk_magic_light_remaining(&g_m, NULL) == 0.f); /* a self spell leaves at MRh_SelfRelease's SpellFire (0.367 s) */
    run(OSK_MAGIC_SPELLFIRE_SELF + 1.f / 30.f);
    u32 sp = 0;
    f32 rem = osk_magic_light_remaining(&g_m, &sp);
    CHECK(sp == 0x43324 && rem > 59.f && rem <= 60.f);
    f32 lights[4][8];
    u32 nl = osk_magic_lights(&g_m, lights, 4);
    CHECK(nl >= 1 && lights[0][3] == 450.f && lights[0][2] > 100.f); /* orb above the caster */
    run(61.f);
    CHECK(osk_magic_light_remaining(&g_m, NULL) == 0.f);
    osk_magic_restore_light(&g_m, &c, 12.f);
    NEAR(osk_magic_light_remaining(&g_m, NULL), 12.f, 1e-4f);
    CHECK(!osk_magic_equip(&g_m, OSK_MAGIC_HAND_LEFT, &(OskMagicSpell){.type = OSK_SPEL_VOICE}));
}

static void test_shout(void) {
    static OskMagicShout sh;
    make_force(&sh);
    setup();
    osk_magic_set_shout(&g_m, &sh, 3);
    g_in.shout_held = 1; /* tap: Fus */
    run(0.1f);
    g_in.shout_held = 0;
    run(1.f / 30.f);
    CHECK(g_m.shouts == 1 && g_m.shout_level_last == 1);
    NEAR(g_m.shout_cooldown, 15.f, 0.05f);
    run(0.5f); /* wave front reaches 300 u in 0.2 s; the side actor at 984 u is outside the 15 deg cone */
    CHECK(g_hits[1] == 1 && g_hits[2] == 0);
    NEAR(g_av[1].cur[0], 98.f, 1e-3f);
    NEAR(g_push[1], 0.75f * 50.f * 8.f, 0.5f);
    g_in.shout_held = 1; /* on cooldown: fizzles */
    run(0.1f);
    g_in.shout_held = 0;
    run(1.f / 30.f);
    CHECK(g_m.shouts == 1 && g_m.st.fizzles == 1);
    run(15.f);
    CHECK(g_m.shout_cooldown == 0.f);
    g_in.shout_held = 1; /* fShoutTime2: held 0.9 s the full shout goes off by itself */
    run(0.8f);
    CHECK(g_m.shouts == 1);
    run(0.2f);
    CHECK(g_m.shouts == 2 && g_m.shout_level_last == 3);
    NEAR(g_m.shout_cooldown, 45.f - 0.1f, 0.2f);
    g_in.shout_held = 0;
    run(1.f);
    NEAR(g_av[1].cur[0], 98.f - 10.f, 1e-3f);
    /* words known caps the level */
    setup();
    osk_magic_set_shout(&g_m, &sh, 1);
    g_in.shout_held = 1;
    run(1.5f);
    g_in.shout_held = 0;
    run(1.f / 30.f);
    CHECK(g_m.shouts == 1 && g_m.shout_level_last == 1);
    /* held or let go, by the words known: when it goes off and with how many */
    static const struct { u32 known; f32 hold; u32 while_held, words; } K[] = {
        {3, 0.15f, 0, 1}, {3, 0.3f, 0, 2}, {3, 0.8f, 0, 2}, {3, 1.f, 1, 3}, {2, 0.15f, 0, 1}, {2, 0.3f, 0, 2}, {2, 1.f, 1, 2}, {1, 0.15f, 0, 1}, {1, 0.3f, 1, 1}};
    for (u32 i = 0; i < OSK_ARRAY_COUNT(K); i++) {
        setup();
        osk_magic_set_shout(&g_m, &sh, K[i].known);
        g_in.shout_held = 1;
        run(K[i].hold);
        CHECK(g_m.shouts == K[i].while_held);
        g_in.shout_held = 0;
        run(1.f / 30.f);
        CHECK(g_m.shouts == 1 && g_m.shout_level_last == K[i].words);
    }
}

/* T-QUEST5: OnSpellCast / OnMagicEffectApply hooks: one cast per shout (the level's spell), one effect event per
 * effect at first contact only; no word unlocked = no shout */
static void test_quest_hooks(void) {
    static OskMagicShout sh;
    make_force(&sh);
    setup();
    osk_magic_set_shout(&g_m, &sh, 3);
    g_in.shout_held = 1;
    run(0.1f);
    g_in.shout_held = 0;
    run(1.f);
    CHECK(g_ncast == 1 && g_casts[0] == sh.spells[0].form_id);
    CHECK(g_neff == sh.spells[0].effect_count && g_eff_id[0] == 0x1000 && g_eff_mgef[0] == sh.spells[0].effects[0].mgef);
    setup();
    osk_magic_set_shout(&g_m, &sh, 0);
    g_in.shout_held = 1;
    run(1.5f);
    g_in.shout_held = 0;
    run(1.f / 30.f);
    CHECK(g_m.shouts == 0 && g_ncast == 0 && g_neff == 0);
}

/* MAGC chunk round trip through the engine/save container (CRC per chunk), then restore into a fresh runtime. */
static void test_save(void) {
    static OskMagicShout sh;
    OskMagicSpell f, c;
    make_force(&sh);
    make_flames(&f);
    make_candlelight(&c);
    setup();
    osk_magic_set_shout(&g_m, &sh, 3);
    osk_magic_equip(&g_m, OSK_MAGIC_HAND_RIGHT, &c);
    g_in.held[1] = 1; /* cast Candlelight, then shout Fus */
    run(0.6f);
    g_in.held[1] = 0;
    run(OSK_MAGIC_SPELLFIRE_SELF + 1.f / 30.f);
    osk_magic_equip(&g_m, OSK_MAGIC_HAND_RIGHT, &f);
    g_in.shout_held = 1;
    run(0.1f);
    g_in.shout_held = 0;
    run(2.f);
    const u32 known[3] = {0x12FCD, 0, 0x43324};
    OskMagicSave a;
    osk_magic_save_fill(&g_m, known, 3, &a);
    CHECK(a.version == OSK_MAGIC_SAVE_VERSION && a.equipped[1] == 0x12FCD && a.equipped[0] == 0 && a.shout == 0x13E07);
    CHECK(a.words_known == 3 && a.shout_level_last == 1 && a.known_count == 2 && a.known[1] == 0x43324);
    NEAR(a.shout_cooldown, 15.f - 2.f, 0.1f);
    CHECK(a.light_spell == 0x43324 && a.light_remaining > 57.f && a.light_remaining < 58.f);
    static u8 buf[4096];
    OskSaveWriter w;
    osk_save_writer_init(&w, buf, sizeof buf);
    osk_save_put(&w, OSK_SAVE_CHUNK_MAGIC, OSK_MAGIC_SAVE_VERSION, &a, (u32)sizeof a);
    u32 size = osk_save_finish(&w, NULL);
    CHECK(size > sizeof a);
    OskSaveImage img;
    CHECK(osk_save_parse(buf, size, &img) == OSK_OK);
    u32 csz = 0, ver = 0;
    const void *p = osk_save_find(&img, OSK_SAVE_CHUNK_MAGIC, &csz, &ver);
    CHECK(p && csz == sizeof(OskMagicSave) && ver == OSK_MAGIC_SAVE_VERSION);
    OskMagicSave b;
    CHECK(osk_magic_save_parse(p, csz, &b) && memcmp(&a, &b, sizeof a) == 0);
    /* fresh runtime: the caller equips + sets the shout, then apply restores cooldown and Light */
    setup();
    osk_magic_set_shout(&g_m, &sh, b.words_known);
    osk_magic_equip(&g_m, OSK_MAGIC_HAND_RIGHT, &f);
    osk_magic_save_apply(&g_m, &b, &c);
    NEAR(g_m.shout_cooldown, a.shout_cooldown, 1e-4f);
    CHECK(g_m.shout_level_last == 1);
    u32 sp = 0;
    NEAR(osk_magic_light_remaining(&g_m, &sp), a.light_remaining, 1e-4f);
    CHECK(sp == 0x43324);
    OskMagicSave again;
    osk_magic_save_fill(&g_m, known, 3, &again);
    CHECK(memcmp(&again, &a, sizeof a) == 0);
    /* corrupt / foreign payloads are rejected */
    OskMagicSave bad = a;
    bad.version = 99;
    CHECK(!osk_magic_save_parse(&bad, sizeof bad, &b));
    bad = a, bad.known_count = OSK_MAGIC_SAVE_KNOWN + 1;
    CHECK(!osk_magic_save_parse(&bad, sizeof bad, &b));
    bad = a, bad.shout_cooldown = NAN;
    CHECK(!osk_magic_save_parse(&bad, sizeof bad, &b));
    CHECK(!osk_magic_save_parse(&a, sizeof a - 4, &b));
    /* backward-compatible loading of legacy v1 (104-byte, 16-known) MAGC chunk */
    {
        struct {
            u32 version, equipped[2], shout, words_known;
            f32 shout_cooldown;
            u32 shout_level_last, light_spell;
            f32 light_remaining;
            u32 known_count, known[16];
        } v1;
        memset(&v1, 0, sizeof v1);
        v1.version = OSK_MAGIC_SAVE_VERSION_V1;
        v1.equipped[1] = 0x12FCD;
        v1.shout = 0x13E07;
        v1.words_known = 2;
        v1.known_count = 2;
        v1.known[0] = 0x12FCD;
        v1.known[1] = 0x43324;
        OskMagicSave parsed_v1;
        CHECK(osk_magic_save_parse(&v1, sizeof v1, &parsed_v1));
        CHECK(parsed_v1.version == OSK_MAGIC_SAVE_VERSION && parsed_v1.known_count == 2 &&
              parsed_v1.known[1] == 0x43324 && parsed_v1.active_count == 0);
    }
    buf[size - 3] ^= 0x5A; /* chunk CRC catches a flipped payload byte */
    CHECK(osk_save_parse(buf, size, &img) != OSK_OK);
    /* cooldown longer than the shout's recovery is clamped */
    bad = a, bad.shout_cooldown = 500.f, bad.light_spell = 0;
    osk_magic_save_apply(&g_m, &bad, &c);
    NEAR(g_m.shout_cooldown, 15.f, 1e-4f);
    CHECK(osk_magic_light_remaining(&g_m, NULL) == 0.f);
}

static void test_fx_budget(void) {
    OskMagicSpell s;
    make_flames(&s);
    setup();
    osk_magic_equip(&g_m, OSK_MAGIC_HAND_RIGHT, &s);
    g_in.held[1] = 1;
    OskMagicFxConfig cfg;
    osk_magic_fx_default_config(&cfg);
    osk_magic_fx_init(NULL, &cfg); /* no GPU: candidates only, no draws */
    for (int i = 0; i < 30; i++) {
        osk_magic_update(&g_m, &g_in);
        osk_magic_fx_update(&g_m, g_in.dt);
    }
    CHECK(osk_magic_fx_stats()->particles > 10 && osk_magic_fx_stats()->particles <= 64);
    osk_magic_fx_shutdown();
}

static void test_cast_on_raise_and_ready(void) {
    OskMagicSpell h, b;
    make_healing(&h);
    make_firebolt(&b);
    setup();
    g_av[0].cur[0] = 50.f;
    osk_magic_equip(&g_m, OSK_MAGIC_HAND_LEFT, &h);
    osk_magic_equip(&g_m, OSK_MAGIC_HAND_RIGHT, &b);
    /* Pressing & holding Healing while hands are lowered (!ready) latches want_cast and casts as soon as hands rise */
    g_in.ready = 0;
    g_in.held[0] = 1;
    run(0.25f);
    CHECK(g_m.hand[0].state == OSK_MAGIC_ST_IDLE && g_m.hand[0].want_cast == 1);
    CHECK(g_av[0].cur[0] == 50.f);
    g_in.ready = 1;
    run(1.0f);
    CHECK(g_m.hand[0].state == OSK_MAGIC_ST_CASTING && g_av[0].cur[0] > 59.f);
    /* Sheathing (!ready) mid-cast immediately stops concentration casting even while button stays held */
    g_in.ready = 0;
    f32 mp_before = g_av[0].cur[1];
    run(0.3f);
    CHECK(g_m.hand[0].state == OSK_MAGIC_ST_IDLE && g_av[0].cur[1] >= mp_before - 0.1f);
    g_in.held[0] = 0;
    run(0.1f);
    /* Tapping and releasing while !ready clears want_cast so raising hands later stays idle */
    g_in.held[0] = 1;
    run(0.05f);
    g_in.held[0] = 0;
    run(0.05f);
    g_in.ready = 1;
    run(0.2f);
    CHECK(g_m.hand[0].state == OSK_MAGIC_ST_IDLE && g_m.hand[0].want_cast == 0);
    /* Fire-and-forget: hold while !ready -> charges on ready -> sheathing before release cancels without firing */
    g_in.ready = 0;
    g_in.held[1] = 1;
    run(0.1f);
    g_in.ready = 1;
    run(0.6f);
    CHECK(g_m.hand[1].state == OSK_MAGIC_ST_READY && g_m.st.projectiles_fired == 0);
    g_in.ready = 0;
    run(0.1f);
    g_in.held[1] = 0;
    run(0.1f);
    CHECK(g_m.hand[1].state == OSK_MAGIC_ST_IDLE && g_m.st.projectiles_fired == 0);
}

static void bench(void) {
    OskMagicSpell f, b;
    make_flames(&f);
    make_firebolt(&b);
    setup();
    OskCombatCapsule caps[32];
    u32 ids[32];
    for (int i = 0; i < 32; i++) {
        caps[i] = (OskCombatCapsule){{(f32)(i % 8) * 120.f - 420.f, 300.f + (f32)(i / 8) * 200.f, 0.f}, 30.f, 120.f, (u32)i};
        ids[i] = 0x9000 + (u32)i; /* unknown to the target hook: geometry only */
    }
    osk_magic_set_targets(&g_m, caps, ids, 32);
    osk_magic_equip(&g_m, 0, &f);
    osk_magic_equip(&g_m, 1, &b);
    g_av[0].cur[1] = g_av[0].base[1] = 1e9f;
    OskMagicFxConfig cfg;
    osk_magic_fx_default_config(&cfg);
    osk_magic_fx_init(NULL, &cfg);
    const int frames = 3000;
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (int i = 0; i < frames; i++) {
        g_in.held[0] = 1;
        g_in.held[1] = (i % 24) < 18;
        osk_magic_update(&g_m, &g_in);
        osk_magic_fx_update(&g_m, g_in.dt);
    }
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double us = ((double)(t1.tv_sec - t0.tv_sec) * 1e6 + (double)(t1.tv_nsec - t0.tv_nsec) / 1e3) / frames;
    printf("HOST bench: magic update + fx update, flames + firebolt vs 32 capsules: %.2f us/frame (%u bolts fired)\n", us,
           g_m.st.projectiles_fired);
    osk_magic_fx_shutdown();
}

static void test_dual_cast_and_new_spells(void) {
    OskMagicSpell f, b, h, c;
    make_flames(&f);
    make_firebolt(&b);
    make_healing(&h);
    make_candlelight(&c);

    /* 1a. WITHOUT Destruction Dual Casting perk: holding L+R on Flames casts BOTH hands independently (NEVER dual_cast) */
    setup();
    g_av[0].cur[1] = g_av[0].base[1] = 500.f;
    g_av[1].cur[0] = g_av[1].base[0] = 500.f;
    osk_magic_equip(&g_m, OSK_MAGIC_HAND_LEFT, &f);
    osk_magic_equip(&g_m, OSK_MAGIC_HAND_RIGHT, &f);
    CHECK(!osk_magic_can_dual_cast(&g_m));
    g_in.held[0] = g_in.held[1] = 1;
    run(1.0f);
    CHECK(g_m.dual_cast == 0 && g_m.hand[0].dual == 0 && g_m.hand[1].dual == 0);
    CHECK(g_m.hand[0].state == OSK_MAGIC_ST_CASTING && g_m.hand[1].state == OSK_MAGIC_ST_CASTING);

    /* 1b. Wrong school's Dual Casting perk (Restoration Dual Casting on Flames): STILL locked */
    give_perk(OSK_PERK_REST_DUAL_CAST);
    CHECK(!osk_magic_can_dual_cast(&g_m));

    /* 1c. WITH Destruction Dual Casting perk (0x153CF): dual-cast Concentration Flames -> 2.2x damage, 2.8x cost, 1 point light */
    setup();
    give_perk(OSK_PERK_DEST_DUAL_CAST);
    g_av[0].cur[1] = g_av[0].base[1] = 500.f;
    g_av[1].cur[0] = g_av[1].base[0] = 500.f;
    osk_magic_equip(&g_m, OSK_MAGIC_HAND_LEFT, &f);
    osk_magic_equip(&g_m, OSK_MAGIC_HAND_RIGHT, &f);
    CHECK(osk_magic_can_dual_cast(&g_m));
    g_in.held[0] = 1;
    run(0.05f); /* stagger within 0.15s sync window */
    g_in.held[1] = 1;
    run(1.0f);
    CHECK(g_m.dual_cast == 1 && g_m.hand[0].dual == 1 && g_m.hand[1].dual == 1);
    const f32 dual_dmg = 500.f - g_av[1].cur[0];
    const f32 dual_mp = 500.f - g_av[0].cur[1];
    CHECK(dual_dmg > 14.f && dual_dmg < 26.f); /* ~2.2x of single ~8/s */
    CHECK(dual_mp > 25.f && dual_mp < 45.f);   /* ~2.8x of single ~12/s */
    f32 dlights[4][8];
    CHECK(osk_magic_lights(&g_m, dlights, 4) == 1); /* dual cast uses 1 point light, not 2 */

    /* 1d. Responsive concentration release: releasing L while holding R transitions smoothly to R single cast;
     * releasing both returns IMMEDIATELY to IDLE on the release frame (no 0.25s lockout!) and re-press resumes immediately */
    g_in.held[0] = 0;
    run(1.f / 30.f);
    CHECK(g_m.dual_cast == 0 && g_m.hand[0].state == OSK_MAGIC_ST_IDLE);
    run(1.f / 30.f);
    CHECK(g_m.hand[1].state == OSK_MAGIC_ST_CASTING);
    g_in.held[1] = 0;
    run(1.f / 30.f);
    CHECK(g_m.hand[1].state == OSK_MAGIC_ST_IDLE); /* immediate return to idle, zero 0.25s hang */
    g_in.held[1] = 1;
    run(1.f / 30.f);
    CHECK(g_m.hand[1].state == OSK_MAGIC_ST_CASTING); /* immediate re-cast on next frame */

    /* 1e. Out-of-magicka dual cast does NOT auto-stutter while triggers stay held */
    setup();
    give_perk(OSK_PERK_DEST_DUAL_CAST);
    g_av[0].cur[1] = 2.f;
    osk_magic_equip(&g_m, OSK_MAGIC_HAND_LEFT, &f);
    osk_magic_equip(&g_m, OSK_MAGIC_HAND_RIGHT, &f);
    g_in.held[0] = g_in.held[1] = 1;
    run(0.3f);
    CHECK(g_m.dual_cast == 0 && g_m.hand[0].state == OSK_MAGIC_ST_IDLE && g_m.hand[1].state == OSK_MAGIC_ST_IDLE);
    g_av[0].cur[1] = 100.f; /* regen returns while triggers remain held */
    run(0.3f);
    CHECK(g_m.dual_cast == 0); /* requires fresh press, no stutter loop */

    /* 2a. Firebolt WITHOUT Destruction Dual Casting: fires 2 independent projectiles */
    setup();
    g_av[0].cur[1] = g_av[0].base[1] = 500.f;
    g_av[1].cur[0] = g_av[1].base[0] = 200.f;
    osk_magic_equip(&g_m, OSK_MAGIC_HAND_LEFT, &b);
    osk_magic_equip(&g_m, OSK_MAGIC_HAND_RIGHT, &b);
    g_in.held[0] = g_in.held[1] = 1;
    run(0.6f);
    CHECK(g_m.dual_cast == 0 && g_m.hand[0].state == OSK_MAGIC_ST_READY && g_m.hand[1].state == OSK_MAGIC_ST_READY);
    g_in.held[0] = g_in.held[1] = 0;
    run(OSK_MAGIC_SPELLFIRE_AIMED + 1.f / 30.f); /* the spell leaves at the release clip's SpellFire_Event */
    CHECK(g_m.st.projectiles_fired == 2);

    /* 2b. Firebolt WITH Destruction Dual Casting + Impact: 1 supercharged p->dual projectile (2.2x dmg) + stagger */
    setup();
    give_perk(OSK_PERK_DEST_DUAL_CAST);
    give_perk(OSK_PERK_IMPACT);
    g_av[0].cur[1] = g_av[0].base[1] = 500.f;
    g_av[1].cur[0] = g_av[1].base[0] = 200.f;
    osk_magic_equip(&g_m, OSK_MAGIC_HAND_LEFT, &b);
    osk_magic_equip(&g_m, OSK_MAGIC_HAND_RIGHT, &b);
    g_in.held[0] = g_in.held[1] = 1;
    run(0.6f);
    CHECK(g_m.dual_cast == 1 && g_m.hand[0].state == OSK_MAGIC_ST_READY && g_m.hand[1].state == OSK_MAGIC_ST_READY);
    g_in.held[0] = g_in.held[1] = 0;
    run(OSK_MAGIC_SPELLFIRE_AIMED + 1.f / 30.f); /* the spell leaves at the release clip's SpellFire_Event */
    CHECK(g_m.st.projectiles_fired == 1);
    int found_dual = 0;
    for (u32 i = 0; i < OSK_MAGIC_MAX_PROJ; i++)
        if (g_m.proj[i].live && g_m.proj[i].dual) found_dual = 1;
    CHECK(found_dual == 1);
    run(0.5f);
    CHECK(g_av[1].cur[0] < 150.f); /* 25 * 2.2 = 55 damage (plus taper) */
    CHECK(g_staggers[1] >= 1);     /* Impact perk staggered target */

    /* 2c. Magic school perks: Novice Destruction (0.5x cost), Augmented Flames (1.5x dmg), Regeneration + Respite, Stability */
    setup();
    const f32 base_cost = osk_magic_spell_cost(&g_m, &f, 15.f);
    give_perk(OSK_PERK_DEST_NOVICE);
    NEAR(osk_magic_spell_cost(&g_m, &f, 15.f), base_cost * 0.5f, 1e-3f);
    give_perk(OSK_PERK_AUG_FLAMES_1);
    give_perk(OSK_PERK_AUG_FLAMES_2);
    g_av[0].cur[1] = g_av[0].base[1] = 500.f;
    g_av[1].cur[0] = g_av[1].base[0] = 500.f;
    osk_magic_equip(&g_m, OSK_MAGIC_HAND_RIGHT, &f);
    g_in.held[1] = 1;
    run(1.0f);
    CHECK(500.f - g_av[1].cur[0] > 11.f); /* 8 * 1.5 = 12/s + taper */
    /* Regeneration (+50% healing) + Respite (restores Stamina) */
    setup();
    give_perk(OSK_PERK_REGENERATION);
    give_perk(OSK_PERK_RESPITE);
    g_av[0].cur[0] = 20.f;
    g_av[0].cur[2] = 20.f;
    osk_magic_equip(&g_m, OSK_MAGIC_HAND_LEFT, &h);
    g_in.held[0] = 1;
    run(1.0f);
    CHECK(g_av[0].cur[0] > 34.f && g_av[0].cur[0] < 37.f); /* 10 * 1.5 = 15 HP restored */
    CHECK(g_av[0].cur[2] > 34.f && g_av[0].cur[2] < 37.f); /* Respite restored 15 Stamina too */
    /* Stability (+50% Alteration duration) + Alteration Dual Casting (2.2x duration) on Candlelight */
    setup();
    give_perk(OSK_PERK_STABILITY);
    give_perk(OSK_PERK_ALT_DUAL_CAST);
    g_av[0].cur[1] = g_av[0].base[1] = 500.f;
    osk_magic_equip(&g_m, OSK_MAGIC_HAND_LEFT, &c);
    osk_magic_equip(&g_m, OSK_MAGIC_HAND_RIGHT, &c);
    g_in.held[0] = g_in.held[1] = 1;
    run(0.6f);
    g_in.held[0] = g_in.held[1] = 0;
    run(OSK_MAGIC_SPELLFIRE_SELF + 1.f / 30.f);
    const f32 cl_rem = osk_magic_light_remaining(&g_m, NULL);
    CHECK(cl_rem > 190.f && cl_rem <= 198.f); /* 60 * 2.2 * 1.5 = 198 s */

    /* 3. Fire-and-Forget Beam (Lightning Bolt): triggers post-release beam_flash_t visual timer */
    OskMagicSpell lb = b;
    lb.form_id = 0x2DD29;
    lb.fx = OSK_MAGIC_FX_SHOCK;
    lb.proj.type = OSK_PROJ_BEAM;
    lb.proj.range = 1500.f;
    setup();
    osk_magic_equip(&g_m, OSK_MAGIC_HAND_RIGHT, &lb);
    g_in.held[1] = 1;
    run(0.6f);
    g_in.held[1] = 0;
    run(OSK_MAGIC_SPELLFIRE_AIMED + 1.f / 30.f); /* the spell leaves at the release clip's SpellFire_Event */
    CHECK(g_m.hand[1].beam_flash_t > 0.15f && g_m.hand[1].beam_flash_len > 100.f);

    /* 4. Lesser Ward (Accumulate Magnitude): supported archetype, does not bump unsupported count */
    OskMagicSpell w;
    memset(&w, 0, sizeof w);
    w.form_id = 0x13018;
    w.type = OSK_SPEL_SPELL;
    w.cast_type = OSK_CAST_CONCENTRATION;
    w.delivery = OSK_DELIVERY_SELF;
    w.fx = OSK_MAGIC_FX_WARD;
    w.is_ward = 1;
    w.base_cost = 15.f;
    w.skill = OSK_AVI_RESTORATION;
    w.effect_count = 1;
    w.effects[0] = (OskMagicEffect){.mgef = 0x13017, .archetype = OSK_MGEF_ARCH_ACCUMULATE_MAGNITUDE, .magnitude = 40.f};
    setup();
    osk_magic_equip(&g_m, OSK_MAGIC_HAND_LEFT, &w);
    g_in.held[0] = 1;
    run(0.5f);
    CHECK(g_m.hand[0].state == OSK_MAGIC_ST_CASTING && g_m.st.unsupported == 0 && g_m.st.effects_applied > 0);

    /* 5. Mixed hands (Healing L + Flames R): NEVER enters dual_cast, both cast independently */
    setup();
    give_perk(OSK_PERK_DEST_DUAL_CAST);
    give_perk(OSK_PERK_REST_DUAL_CAST);
    g_av[0].cur[0] = 50.f;
    osk_magic_equip(&g_m, OSK_MAGIC_HAND_LEFT, &h);
    osk_magic_equip(&g_m, OSK_MAGIC_HAND_RIGHT, &f);
    g_in.held[0] = g_in.held[1] = 1;
    run(0.6f);
    CHECK(g_m.dual_cast == 0 && g_m.hand[0].dual == 0 && g_m.hand[1].dual == 0);
    CHECK(g_m.hand[0].state == OSK_MAGIC_ST_CASTING && g_m.hand[1].state == OSK_MAGIC_ST_CASTING);
    CHECK(g_av[0].cur[0] > 54.f && g_av[1].cur[0] < 97.f);
}

static f32 g_av_mod_sum = 0.f;
static u32 g_spec_count = 0;
static OskMagicSpecialKind g_last_spec = OSK_MSPEC_NONE;
static f32 g_tgt_absorb = 0.f;
static f32 g_tgt_level = 1.f;
static u8 g_tgt_flags = 0;

static int t_target_ext(void *u, u32 id, OskMagicTargetInfo *o) {
    if (!t_target(u, id, o)) return 0;
    o->absorb_chance = (id == 0x1000) ? g_tgt_absorb : 0.f;
    o->level = g_tgt_level;
    o->type_flags = g_tgt_flags;
    return 1;
}
static void t_av_mod(void *u, u32 id, s32 av, f32 delta) {
    (void)u; (void)id; (void)av;
    g_av_mod_sum += delta;
}
static void t_special(void *u, u32 id, const OskMagicSpecialEvent *e) {
    (void)u; (void)id;
    g_spec_count++;
    g_last_spec = e->kind;
}

static void test_parity_archetypes_and_save(void) {
    /* 1. NPC magic skill cost curve: base * 0.5 * (1 - sqrt(skill * 0.005)) */
    OskMagicGmst g;
    osk_magic_gmst_defaults(&g);
    NEAR(osk_magic_npc_skill_cost(100.f, 0.f, &g), 50.f, 1e-3f);
    NEAR(osk_magic_npc_skill_cost(100.f, 50.f, &g), 25.f, 1e-3f);
    NEAR(osk_magic_npc_skill_cost(100.f, 100.f, &g), 50.f * (1.f - sqrtf(0.5f)), 1e-3f);

    /* 2. RECOVER (Oakflesh +40 DamageResist, Mage Armor 3 -> +120, cleanly reversed on expiry) */
    setup();
    g_m.hooks.target = t_target_ext;
    g_m.hooks.av_mod = t_av_mod;
    g_m.hooks.special = t_special;
    g_av_mod_sum = 0.f;
    g_spec_count = 0;
    g_tgt_absorb = 0.f;
    g_tgt_level = 1.f;
    g_tgt_flags = OSK_MTGT_UNARMORED;
    give_perk(OSK_PERK_MAGE_ARMOR_1);
    give_perk(OSK_PERK_MAGE_ARMOR_2);
    give_perk(OSK_PERK_MAGE_ARMOR_3);

    OskMagicSpell flesh;
    memset(&flesh, 0, sizeof flesh);
    flesh.form_id = 0x5AD5C;
    flesh.cast_type = OSK_CAST_FIRE_AND_FORGET;
    flesh.delivery = OSK_DELIVERY_SELF;
    flesh.skill = OSK_AVI_ALTERATION;
    flesh.effect_count = 1;
    flesh.effects[0] = (OskMagicEffect){
        .mgef = 0x5AD5E, .flags = OSK_MGEF_F_RECOVER, .archetype = OSK_MGEF_ARCH_VALUE_MOD,
        .av = 39, .second_av = -1, .resist_av = -1, .skill = OSK_AVI_ALTERATION,
        .magnitude = 40.f, .duration = 1.0f
    };
    CHECK(osk_magic_apply_spell(&g_m, &flesh, 0, 1.f, g_in.caster_pos, NULL, 1) == 1);
    NEAR(g_av_mod_sum, 120.f, 1e-2f);
    NEAR(osk_magic_av_bonus(&g_m, 0, 39), 120.f, 1e-2f);
    run(1.2f); /* expires -> cleanly undone */
    NEAR(g_av_mod_sum, 0.f, 1e-2f);
    NEAR(osk_magic_av_bonus(&g_m, 0, 39), 0.f, 1e-2f);

    /* 3. ABSORB heals caster on damage dealt */
    g_av[0].cur[OSK_AV_HEALTH] = 50.f;
    g_av[1].cur[OSK_AV_HEALTH] = 100.f;
    OskMagicSpell vamp;
    memset(&vamp, 0, sizeof vamp);
    vamp.form_id = 0x8D5BF;
    vamp.cast_type = OSK_CAST_FIRE_AND_FORGET;
    vamp.delivery = OSK_DELIVERY_AIMED;
    vamp.effect_count = 1;
    vamp.effects[0] = (OskMagicEffect){
        .mgef = 0x8D5B0, .flags = OSK_MGEF_F_HOSTILE | OSK_MGEF_F_DETRIMENTAL,
        .archetype = OSK_MGEF_ARCH_ABSORB, .av = OSK_AVI_HEALTH, .second_av = -1, .resist_av = -1,
        .magnitude = 20.f, .duration = 0.f
    };
    CHECK(osk_magic_apply_spell(&g_m, &vamp, 0x1000, 1.f, g_in.caster_pos, NULL, 1) == 1);
    NEAR(g_av[1].cur[OSK_AV_HEALTH], 80.f, 1e-2f);
    NEAR(g_av[0].cur[OSK_AV_HEALTH], 70.f, 1e-2f);

    /* 4. Functional Ward absorbs spell damage and shatters when exceeded */
    OskMagicSpell ward;
    memset(&ward, 0, sizeof ward);
    ward.form_id = 0x13018;
    ward.cast_type = OSK_CAST_CONCENTRATION;
    ward.delivery = OSK_DELIVERY_SELF;
    ward.is_ward = 1;
    ward.base_cost = 10.f;
    ward.skill = OSK_AVI_RESTORATION;
    ward.effect_count = 1;
    ward.effects[0] = (OskMagicEffect){.mgef = 0x13017, .archetype = OSK_MGEF_ARCH_ACCUMULATE_MAGNITUDE, .magnitude = 40.f};
    osk_magic_equip(&g_m, OSK_MAGIC_HAND_LEFT, &ward);
    g_in.held[0] = 1;
    run(0.6f);
    CHECK(g_m.ward_active && g_m.ward_power >= 39.f);
    int broke = 0;
    f32 mp_gain = 0.f;
    NEAR(osk_magic_ward_absorb(&g_m, 25.f, &broke, &mp_gain), 0.f, 1e-2f);
    CHECK(!broke && g_m.ward_power <= 16.f);
    f32 resid = osk_magic_ward_absorb(&g_m, 30.f, &broke, &mp_gain);
    CHECK(broke && resid >= 14.f && !g_m.ward_active);
    g_in.held[0] = 0;

    /* 5. Spell Absorption (100% chance negates spell and restores Magicka) */
    g_tgt_absorb = 100.f;
    g_av[1].cur[OSK_AV_HEALTH] = 100.f;
    g_av[1].cur[OSK_AV_MAGICKA] = 20.f;
    vamp.base_cost = 35.f;
    CHECK(osk_magic_apply_spell(&g_m, &vamp, 0x1000, 1.f, g_in.caster_pos, NULL, 1) == 0);
    NEAR(g_av[1].cur[OSK_AV_HEALTH], 100.f, 1e-2f);
    NEAR(g_av[1].cur[OSK_AV_MAGICKA], 55.f, 1e-2f);
    g_tgt_absorb = 0.f;

    /* 6. Illusion level cap, Invisibility break on cast, Slow Time, Dispel, Save > 16 known + active effects */
    OskMagicSpell calm;
    memset(&calm, 0, sizeof calm);
    calm.form_id = 0x4DEEB;
    calm.cast_type = OSK_CAST_FIRE_AND_FORGET;
    calm.delivery = OSK_DELIVERY_AIMED;
    calm.effect_count = 1;
    calm.effects[0] = (OskMagicEffect){.mgef = 0x4DEEC, .archetype = OSK_MGEF_ARCH_CALM, .magnitude = 10.f, .duration = 30.f};
    g_tgt_level = 15.f;
    CHECK(osk_magic_apply_spell(&g_m, &calm, 0x1000, 1.f, g_in.caster_pos, NULL, 1) == 0); /* resisted */
    CHECK(osk_magic_apply_spell(&g_m, &calm, 0x1000, 2.2f, g_in.caster_pos, NULL, 1) == 1); /* dual-cast 22 >= 15 */
    CHECK(osk_magic_has_status(&g_m, 0x1000, OSK_MGEF_ARCH_CALM));

    OskMagicSpell slow;
    memset(&slow, 0, sizeof slow);
    slow.form_id = 0x48ACA;
    slow.cast_type = OSK_CAST_FIRE_AND_FORGET;
    slow.delivery = OSK_DELIVERY_SELF;
    slow.effect_count = 1;
    slow.effects[0] = (OskMagicEffect){.mgef = 0x48ACB, .archetype = OSK_MGEF_ARCH_SLOW_TIME, .magnitude = 0.3f, .duration = 10.f};
    CHECK(osk_magic_apply_spell(&g_m, &slow, 0, 1.f, g_in.caster_pos, NULL, 1) == 1);
    NEAR(osk_magic_time_scale(&g_m), 0.3f, 1e-3f);

    /* Save v2 with 40 known spells + active effects round-trip */
    u32 many[40];
    for (u32 i = 0; i < 40; i++) many[i] = 0x10000u + i;
    OskMagicSave sv, sv2;
    osk_magic_save_fill(&g_m, many, 40, &sv);
    CHECK(sv.known_count == 40 && sv.known[39] == 0x10027u && sv.active_count >= 2);
    CHECK(osk_magic_save_parse(&sv, sizeof sv, &sv2));
    CHECK(sv2.known_count == 40 && sv2.active_count == sv.active_count);
    CHECK(osk_magic_dispel(&g_m, 0, 0.f) >= 1);
    NEAR(osk_magic_time_scale(&g_m), 1.0f, 1e-3f);
    osk_magic_save_apply(&g_m, &sv2, NULL);
    NEAR(osk_magic_time_scale(&g_m), 0.3f, 1e-3f);
}

static u32 g_summon_on, g_summon_off, g_summon_assoc;
static void t_summon_special(void *u, u32 id, const OskMagicSpecialEvent *e) {
    (void)u; (void)id;
    if (!e || e->kind != OSK_MSPEC_SUMMON) return;
    if (e->active) { g_summon_on++; g_summon_assoc = e->assoc; }
    else g_summon_off++;
}

static void test_summon_lifecycle(void) {
    setup();
    g_summon_on = g_summon_off = g_summon_assoc = 0;
    g_m.hooks.special = t_summon_special;

    OskMagicSpell conj;
    memset(&conj, 0, sizeof conj);
    conj.form_id = 0x640B6;
    conj.cast_type = OSK_CAST_FIRE_AND_FORGET;
    conj.delivery = OSK_DELIVERY_SELF;
    conj.skill = OSK_AV_CONJURATION;
    conj.effect_count = 1;
    conj.effects[0].mgef = 0x640B4;
    conj.effects[0].archetype = OSK_MGEF_ARCH_SUMMON;
    conj.effects[0].assoc = 0x640B6;
    conj.effects[0].duration = 1.0f;

    CHECK(osk_magic_apply_spell(&g_m, &conj, 0, 1.f, g_in.caster_pos, NULL, 1) == 1);
    CHECK(g_summon_on == 1 && g_summon_assoc == 0x640B6 && g_summon_off == 0);
    run(1.2f);
    CHECK(g_summon_off == 1);
}

int main(void) {
    test_formulas();
    test_flames();
    test_sparks();
    test_firebolt();
    test_healing_light();
    test_shout();
    test_quest_hooks();
    test_save();
    test_fx_budget();
    test_cast_on_raise_and_ready();
    test_dual_cast_and_new_spells();
    test_parity_archetypes_and_save();
    test_summon_lifecycle();
    test_staff_and_npc_casts();
    bench();
    printf("test_magic: OK\n");
    return 0;
}
