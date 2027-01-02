/* engine/magic runtime: see magic.h (Agent M1). */
#include "magic/magic.h"

#include "core/profile.h"
#include "game/combat_perks.h"
#include "game/num.h"
#include "game/perk_engine.h"
#include "game/perks.h"

#include <math.h>
#include <stddef.h>
#include <string.h>

/* ------------------------------------------------------------------ GMST */
void osk_magic_gmst_defaults(OskMagicGmst *g) {
    memset(g, 0, sizeof *g);
    g->skill_cost_base = 0.0025f;
    g->skill_cost_scale = 0.65f;
    g->max_resist = 85.f;
    g->light_forward = 13.f;
    g->light_side = -28.f;
    g->light_height = -60.f;
    g->magicka_regen_delay = 0.5f;
    g->health_regen_delay = g->stamina_regen_delay = 0.5f;
    g->shout_time1 = 0.2f, g->shout_time2 = 0.9f;
    g->regen_delay_max = 5.f;
    g->dual_cost_mult = 2.8f;
    g->dual_effect_mult = 2.2f;
    g->dual_time_mult = 1.f;
    g->ward_angle = 90.f; /* TESV.exe default (no Skyrim.esm record) */
    g->npc_cost_mult = 0.5f;
    g->npc_cost_base = 0.005f;
    g->npc_cost_scale = 0.5f;
    g->tk_distance = 2100.f;
    g->tk_distance_min = 64.f;
    g->tk_throw = 1000.f;
    g->tk_damage_base = 5.f;
    g->tk_damage_mult = 1.f;
    g->tk_dual_damage = 2.f;
    g->tk_dual_throw = 2.f;
    g->guide_spacing = 46.f;
    g->barrier_spacing = 25.f;
    g->hazard_spacing = 0.8f;
    g->hazard_interval = 0.1f;
    g->barrier_height = 500.f;
    g->grab_range = 750.f;
    g->grab_draw_speed = 100.f;
    g->grab_min_distance = 90.f;
    g->grab_throw = 25.f;
    g->pc_cost_mult = 1.f;
    g->dispel_mult = 5.f;
    g->max_summons = 1.f;
    g->player_slow_mult = 0.6f;
    g->tk_distance_mult = 1.f;
}

typedef struct { const char *name; size_t off; } MGmstField;
static const MGmstField kFields[] = {
    {"fMagicCasterPCSkillCostBase", offsetof(OskMagicGmst, skill_cost_base)},
    {"fMagicPCSkillCostScale", offsetof(OskMagicGmst, skill_cost_scale)},
    {"fPlayerMaxResistance", offsetof(OskMagicGmst, max_resist)},
    {"fMagicLightForwardOffset", offsetof(OskMagicGmst, light_forward)},
    {"fMagicLightSideOffset", offsetof(OskMagicGmst, light_side)},
    {"fMagicLightHeightOffset", offsetof(OskMagicGmst, light_height)},
    {"fDamagedMagickaRegenDelay", offsetof(OskMagicGmst, magicka_regen_delay)},
    {"fDamagedHealthRegenDelay", offsetof(OskMagicGmst, health_regen_delay)},
    {"fDamagedStaminaRegenDelay", offsetof(OskMagicGmst, stamina_regen_delay)},
    {"fShoutTime1", offsetof(OskMagicGmst, shout_time1)},
    {"fShoutTime2", offsetof(OskMagicGmst, shout_time2)},
    {"fMagicDualCastingCostMult", offsetof(OskMagicGmst, dual_cost_mult)},
    {"fMagicDualCastingEffectivenessBase", offsetof(OskMagicGmst, dual_effect_mult)},
    {"fMagicDualCastingTimeMult", offsetof(OskMagicGmst, dual_time_mult)},
    {"fWardAngleForExplosions", offsetof(OskMagicGmst, ward_angle)},
    {"fMagicCasterSkillCostMult", offsetof(OskMagicGmst, npc_cost_mult)},
    {"fMagicCasterSkillCostBase", offsetof(OskMagicGmst, npc_cost_base)},
    {"fMagicSkillCostScale", offsetof(OskMagicGmst, npc_cost_scale)},
    {"fMagicTelekinesisBaseDistance", offsetof(OskMagicGmst, tk_distance)},
    {"fMagicTelekinesisDistanceMin", offsetof(OskMagicGmst, tk_distance_min)},
    {"fMagicTelekinesisThrow", offsetof(OskMagicGmst, tk_throw)},
    {"fMagicTelekinesisDamageBase", offsetof(OskMagicGmst, tk_damage_base)},
    {"fMagicTelekinesisDamageMult", offsetof(OskMagicGmst, tk_damage_mult)},
    {"fMagicTelekinesisDualCastDamageMult", offsetof(OskMagicGmst, tk_dual_damage)},
    {"fMagicTelekinesisDualCastThrowMult", offsetof(OskMagicGmst, tk_dual_throw)},
    {"fMagicGuideSpacing", offsetof(OskMagicGmst, guide_spacing)},
    {"fMagicBarrierSpacing", offsetof(OskMagicGmst, barrier_spacing)},
    {"fMagicBarrierHeight", offsetof(OskMagicGmst, barrier_height)},
    {"fHazardSpacingMult", offsetof(OskMagicGmst, hazard_spacing)},
    {"fHazardMinimumSpawnInterval", offsetof(OskMagicGmst, hazard_interval)},
    {"fMagicGrabActorRange", offsetof(OskMagicGmst, grab_range)},
    {"fMagicGrabActorDrawSpeed", offsetof(OskMagicGmst, grab_draw_speed)},
    {"fMagicGrabActorMinDistance", offsetof(OskMagicGmst, grab_min_distance)},
    {"fMagicGrabActorThrowForce", offsetof(OskMagicGmst, grab_throw)},
    {"fMagicCasterPCSkillCostMult", offsetof(OskMagicGmst, pc_cost_mult)},
    {"fMagicDualCastingCostBase", offsetof(OskMagicGmst, dual_cost_base)},
    {"fMagicDualCastingTimeBase", offsetof(OskMagicGmst, dual_time_base)},
    {"fMagicDispelMagnitudeMult", offsetof(OskMagicGmst, dispel_mult)},
    {"iMaxSummonedCreatures", offsetof(OskMagicGmst, max_summons)},
    {"fVATSPlayerMagicTimeSlowdownMult", offsetof(OskMagicGmst, player_slow_mult)},
    {"fMagicTelekinesiDistanceMult", offsetof(OskMagicGmst, tk_distance_mult)},
};

int osk_magic_gmst_set(OskMagicGmst *g, const char *name, f32 value) {
    for (u32 i = 0; i < sizeof kFields / sizeof kFields[0]; i++)
        if (strcmp(kFields[i].name, name) == 0) {
            *(f32 *)((u8 *)g + kFields[i].off) = value;
            g->loaded++;
            return 1;
        }
    return 0;
}
u32 osk_magic_gmst_count(void) { return (u32)(sizeof kFields / sizeof kFields[0]); }
const char *osk_magic_gmst_name(u32 i) { return i < osk_magic_gmst_count() ? kFields[i].name : NULL; }

/* ------------------------------------------------------------------ formulas */
f32 osk_magic_effect_cost(f32 base_cost, f32 magnitude, f32 duration, int concentration) {
    /* TESV.exe 0x59bd10: (magnitude, at least 1) x (seconds x fMagicDurMagBaseCostMult 0.1, also below 1), ^ fMagicCostScale */
    const f32 m = !(magnitude >= 1.f) ? 1.f : magnitude;
    const f32 d = concentration || !(duration >= 1.f) ? 1.f : duration * 0.1f;
    return base_cost * powf(m * d, 1.1f);
}

static int has_perk(const OskMagic *m, u32 perk) {
    return m && perk && m->hooks.has_perk && m->hooks.has_perk(m->hooks.user, perk);
}

void osk_magic_set_perks(OskMagic *m, const OskPerkOwner *o) { if (m) m->perks = o; }
void osk_magic_set_people_perks(OskMagic *m, const OskPerkOwner *(*fn)(u32 ref)) { if (m) m->people_perks = fn; }

f32 osk_magic_cast_loudness(const OskMagic *m, const OskMagicSpell *s, f32 loudness) {
    if (!m || !s) return loudness;
    const f32 v = m->perks ? osk_perk_value2(m->perks, OSK_EP_MOD_SPELL_CASTING_SOUND_EVENT, s->form_id, loudness)
                           : has_perk(m, OSK_PERK_QUIET_CASTING) ? 0.f : loudness;
    return v > 0.f ? v : 0.f;
}

void osk_magic_set_school_cost(OskMagic *m, const f32 pct[5]) {
    if (!m) return;
    if (!pct) { memset(m->school_cost_pct, 0, sizeof m->school_cost_pct); return; }
    memcpy(m->school_cost_pct, pct, sizeof m->school_cost_pct);
}

f32 osk_magic_spell_cost(const OskMagic *m, const OskMagicSpell *s, f32 skill) {
    if (!m || !s) return 0.f;
    const int voice = s->type == OSK_SPEL_POWER || s->type == OSK_SPEL_LESSER_POWER || s->type == OSK_SPEL_VOICE; /* of no school (TESV.exe 0x409980) */
    f32 cost = voice ? s->base_cost : osk_magic_skill_cost(s->base_cost, skill, &m->gmst);
    if (m->perks) cost = osk_perk_value2(m->perks, OSK_EP_MOD_SPELL_COST, s->form_id, cost);
    else cost *= osk_perk_spell_cost_mult(m->hooks.has_perk, m->hooks.user, s->skill, s->min_skill);
    int sidx = s->skill - OSK_AVI_ALTERATION;
    if (!voice && sidx >= 0 && sidx < 5) {
        const f32 red = m->school_cost_pct[sidx];
        if (red >= 100.f) return 0.f; /* free: 1 - 100 * 0.01f is not 0 where the compiler fuses the two */
        if (red > 0.f) cost *= (100.f - red) / 100.f;
    }
    return cost > 1e-3f ? cost : 0.f; /* (-100 % comes out as next to nothing) */
}

f32 osk_magic_skill_cost(f32 base_cost, f32 skill, const OskMagicGmst *g) {
    if (!(skill > 0.f)) skill = 0.f;
    f32 x = skill * g->skill_cost_base;
    f32 k = 1.f - (x > 0.f ? powf(x, g->skill_cost_scale) : 0.f);
    if (k < 0.f) k = 0.f;
    return base_cost * k * g->pc_cost_mult;
}

f32 osk_magic_npc_skill_cost(f32 base_cost, f32 skill, const OskMagicGmst *g) {
    if (!(skill > 0.f)) skill = 0.f;
    const f32 mult = g && g->npc_cost_mult > 0.f ? g->npc_cost_mult : 0.5f;
    const f32 base = g && g->npc_cost_base > 0.f ? g->npc_cost_base : 0.005f;
    const f32 scale = g && g->npc_cost_scale > 0.f ? g->npc_cost_scale : 0.5f;
    f32 x = skill * base;
    f32 k = 1.f - (x > 0.f ? powf(x, scale) : 0.f);
    if (k < 0.f) k = 0.f;
    return base_cost * mult * k;
}

int osk_magic_resist_index(s32 av) {
    switch (av) {
    case 40: return OSK_MAGIC_RES_POISON;
    case 45: return OSK_MAGIC_RES_DISEASE;
    case 41: return OSK_MAGIC_RES_FIRE;
    case 42: return OSK_MAGIC_RES_SHOCK;
    case 43: return OSK_MAGIC_RES_FROST;
    case 44: return OSK_MAGIC_RES_MAGIC;
    default: return -1;
    }
}

/* TESV.exe 0x6e93d0, 0x59bbc0: a poison meets the resistance to poison, everything else that to magic, and both the one the
 * effect names. 100 % stops it; only the player's count for no more than fPlayerMaxResistance. A weakness adds to it. */
f32 osk_magic_resist_mult(const f32 resist[OSK_MAGIC_RES_COUNT], int poison, s32 resist_av, int player, const OskMagicGmst *g) {
    if (!resist) return 1.f;
    const int a = poison ? OSK_MAGIC_RES_POISON : OSK_MAGIC_RES_MAGIC, b = osk_magic_resist_index(resist_av);
    f32 r[2] = {resist[a], b >= 0 && b != a ? resist[b] : 0.f};
    for (int i = 0; i < 2; i++) {
        if (!isfinite(r[i])) r[i] = 0.f;
        if (player && r[i] > g->max_resist) r[i] = g->max_resist;
        if (r[i] >= 100.f) return 0.f;
    }
    return (1.f - r[0] / 100.f) * (1.f - r[1] / 100.f);
}
/* What is left of an effect (0: it does not take). One hostile effect has the whole spell resisted, slowing, fear and staggers too. */
static f32 resisted(const OskMagic *m, const OskMagicSpell *s, const OskMagicEffect *e, const OskMagicTargetInfo *ti, u32 id) {
    int hostile = 0;
    for (u32 k = 0; k < s->effect_count; k++) hostile |= (s->effects[k].flags & OSK_MGEF_F_HOSTILE) != 0;
    return !hostile || s->flags & OSK_SPEL_F_IGNORE_RESIST || s->type == OSK_SPEL_ABILITY ? 1.f : osk_magic_resist_mult(ti->resist, s->type == OSK_SPEL_POISON, e->resist_av, id == 0u, &m->gmst);
}

/* ------------------------------------------------------------------ helpers */
static f32 dot3(const f32 a[3], const f32 b[3]) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
static void madd(f32 o[3], const f32 a[3], const f32 d[3], f32 t) {
    o[0] = a[0] + d[0] * t, o[1] = a[1] + d[1] * t, o[2] = a[2] + d[2] * t;
}
static int av_index(s32 av) {
    return av == OSK_AVI_HEALTH ? OSK_AV_HEALTH : av == OSK_AVI_MAGICKA ? OSK_AV_MAGICKA : av == OSK_AVI_STAMINA ? OSK_AV_STAMINA : -1;
}

/* fDamaged<AV>RegenDelay of the running OskMagic (set by osk_magic_init) */
static f32 s_dmg_delay[3] = {0.5f, 0.5f, 0.5f}, s_dmg_delay_max = 5.f;

void osk_magic_init(OskMagic *m, const OskMagicHooks *hooks, const OskMagicGmst *g) {
    memset(m, 0, sizeof *m);
    if (hooks) m->hooks = *hooks;
    if (g) m->gmst = *g;
    else osk_magic_gmst_defaults(&m->gmst);
    s_dmg_delay[0] = m->gmst.health_regen_delay, s_dmg_delay[1] = m->gmst.magicka_regen_delay;
    s_dmg_delay[2] = m->gmst.stamina_regen_delay, s_dmg_delay_max = m->gmst.regen_delay_max;
    m->words_known = 1;
    m->dual_sync_hand = -1;
    m->rng = 0x6D2B79F5u;
}

static void stop_loop(OskMagic *m, OskMagicCaster *c) {
    if (c->loop_voice && m->hooks.sound_stop) m->hooks.sound_stop(m->hooks.user, c->loop_voice);
    c->loop_voice = c->loop_sndr = 0;
}

int osk_magic_equip(OskMagic *m, int hand, const OskMagicSpell *s) {
    if (hand < 0 || hand >= OSK_MAGIC_HANDS) return 0;
    if (s) {
        if (s->type == OSK_SPEL_VOICE || s->equip == OSK_EQUP_VOICE) return 0;
        if (s->equip == OSK_EQUP_LEFT_HAND && hand != OSK_MAGIC_HAND_LEFT) return 0;
        if (s->equip == OSK_EQUP_RIGHT_HAND && hand != OSK_MAGIC_HAND_RIGHT) return 0;
    }
    OskMagicCaster *c = &m->hand[hand];
    stop_loop(m, c);
    memset(c, 0, sizeof *c);
    c->spell = s;
    m->dual_cast = 0;
    m->hand[0].dual = m->hand[1].dual = 0;
    m->dual_sync_hand = -1;
    m->dual_sync_t = 0.f;
    return 1;
}

f32 osk_magic_wait_left(const OskMagic *m, u32 of) {
    if (of == m->wait_of) return m->shout_cooldown > 0.f ? m->shout_cooldown : 0.f;
    for (u32 i = 0; i < OSK_MAGIC_WAITS; i++)
        if (m->waits[i].left > 0.f && m->waits[i].of == of) return m->waits[i].left;
    return 0.f;
}
void osk_magic_wait_set(OskMagic *m, u32 of, f32 seconds) {
    if (!(seconds > 0.f)) seconds = 0.f;
    if (of == m->wait_of) { m->shout_cooldown = seconds; return; }
    u32 k = 0;
    for (u32 i = 0; i < OSK_MAGIC_WAITS; i++) { /* its own, else a free one, else the one nearest its end */
        if (m->waits[i].left > 0.f && m->waits[i].of == of) { k = i; break; }
        if (m->waits[i].left < m->waits[k].left) k = i;
    }
    m->waits[k].of = of, m->waits[k].left = seconds;
}
static void waits_pass(OskMagic *m, f32 dt) {
    m->shout_cooldown = m->shout_cooldown > dt ? m->shout_cooldown - dt : 0.f;
    for (u32 i = 0; i < OSK_MAGIC_WAITS; i++) m->waits[i].left = m->waits[i].left > dt ? m->waits[i].left - dt : 0.f;
}
void osk_magic_set_shout(OskMagic *m, const OskMagicShout *shout, u32 words_known) {
    const u32 of = shout && shout->power ? shout->form_id : 0u;
    if (of != m->wait_of) {
        const u32 was = m->wait_of;
        const f32 here = m->shout_cooldown, next = osk_magic_wait_left(m, of);
        osk_magic_wait_set(m, of, 0.f);
        m->wait_of = of, m->shout_cooldown = next;
        osk_magic_wait_set(m, was, here);
    }
    m->shout = shout;
    m->words_known = words_known > 3 ? 3 : words_known; /* T-QUEST5: 0 = no word unlocked (the shout does not fire) */
    m->shout_hold = 0.f;
}

void osk_magic_set_targets(OskMagic *m, const OskCombatCapsule *caps, const u32 *ids, u32 n) {
    if (n > OSK_MAGIC_MAX_TARGETS) n = OSK_MAGIC_MAX_TARGETS;
    if (!caps || !ids) n = 0;
    if (n) {
        memcpy(m->caps, caps, n * sizeof *caps);
        memcpy(m->cap_ids, ids, n * sizeof *ids);
    }
    m->cap_n = n;
}

void osk_magic_set_player_capsule(OskMagic *m, const OskCombatCapsule *c) {
    if (!m) return;
    m->player_cap_ok = c != NULL;
    if (c) m->player_cap = *c;
}

/* The actors a spell of `caster` can reach: this frame's capsules, then the player's (id 0) when an NPC casts; never the
 * caster itself. Returns NULL past the end or for the caster's own entry (skip it). */
static u32 tgt_n(const OskMagic *m) { return m->cap_n + (m->player_cap_ok ? 1u : 0u); }
static const OskCombatCapsule *tgt_at(const OskMagic *m, u32 caster, u32 i, u32 *id) {
    const OskCombatCapsule *c = NULL;
    if (i < m->cap_n) *id = m->cap_ids[i], c = &m->caps[i];
    else if (i == m->cap_n && m->player_cap_ok) *id = 0, c = &m->player_cap;
    return c && *id != caster ? c : NULL;
}

static void grip_release(OskMagic *m, int thrown);
static void hazard_over(OskMagic *m, OskMagicHazard *h);
void osk_magic_cancel(OskMagic *m) {
    for (int h = 0; h < OSK_MAGIC_HANDS; h++) {
        OskMagicCaster *c = &m->hand[h];
        stop_loop(m, c);
        c->state = OSK_MAGIC_ST_IDLE;
        c->want_cast = 0;
        c->dual = 0;
        c->t = c->cast_t = 0.f;
        c->stream_len = 0.f;
        c->beam_flash_t = 0.f;
        c->last_target = 0;
        c->fire_pending = 0;
    }
    if (m->tk.held) { /* dropped, not thrown */
        m->tk.speed = m->tk.damage = 0.f;
        m->tk.fresh = 0;
        m->links = 1;
    }
    grip_release(m, 0);
    m->dual_cast = 0;
    m->dual_sync_hand = -1;
    m->dual_sync_t = 0.f;
    m->shout_hold = 0.f;
    m->ward_active = 0;
    m->ward_power = m->ward_max = m->ward_wait = 0.f;
}

static u32 play(OskMagic *m, u32 sndr, const f32 pos[3], int loop) {
    if (!sndr || !m->hooks.sound) return 0;
    return m->hooks.sound(m->hooks.user, sndr, pos, loop);
}

/* What goes on sounding belongs to something and ends with it: a spell held ready or streaming to its hand's state, a flight to what
 * flies. Nobody else has to remember to stop it. (Hazards and other people's streams end theirs themselves.) */
static void voice_over(OskMagic *m, u32 *voice) {
    if (*voice && m->hooks.sound_stop) m->hooks.sound_stop(m->hooks.user, *voice);
    *voice = 0;
}
static void voice_at(OskMagic *m, u32 voice, const f32 pos[3]) {
    if (voice && m->hooks.sound_move) m->hooks.sound_move(m->hooks.user, voice, pos);
}
static void voices_frame(OskMagic *m) {
    for (int h = 0; h < OSK_MAGIC_HANDS; h++) {
        OskMagicCaster *c = &m->hand[h];
        const int both = m->dual_cast || m->both_hands; /* one sound for the two, the left one's */
        const u32 want = !c->spell || (both && h) ? 0u : c->state == OSK_MAGIC_ST_READY ? c->spell->sounds[OSK_MGEF_SND_READY] :
                         c->state == OSK_MAGIC_ST_CASTING ? c->spell->sounds[OSK_MGEF_SND_CAST_LOOP] : 0u;
        const f32 *at = both ? m->dual_origin : c->origin;
        if (want != c->loop_sndr) {
            stop_loop(m, c);
            c->loop_sndr = want, c->loop_voice = play(m, want, at, 1);
        } else voice_at(m, c->loop_voice, at);
    }
    for (u32 i = 0; i < OSK_MAGIC_MAX_PROJ; i++) {
        OskMagicProjectile *p = &m->proj[i];
        if (!p->live) voice_over(m, &p->voice);
        else voice_at(m, p->voice, p->pos);
    }
    for (u32 i = 0; i < OSK_MAGIC_MAX_NPC; i++) if (m->npc[i].live) voice_at(m, m->npc[i].loop_voice, m->npc[i].origin);
}
void osk_magic_place_left(OskMagic *m) {
    for (int h = 0; h < OSK_MAGIC_HANDS; h++) stop_loop(m, &m->hand[h]); /* (heard again in the next frame if it is still held) */
    for (u32 i = 0; i < OSK_MAGIC_MAX_PROJ; i++) m->proj[i].live = 0, voice_over(m, &m->proj[i].voice);
    for (u32 i = 0; i < OSK_MAGIC_MAX_HAZARDS; i++) if (m->hazard[i].live) hazard_over(m, &m->hazard[i]);
    m->hazard_n = 0;
    osk_magic_npc_stop(m, 0, -1);
}

static void flash(OskMagic *m, const OskMagicSpell *s, const f32 pos[3]) {
    const u8 fx = s->fx;
    if (fx >= OSK_MAGIC_FX_COUNT || (s->art & OSK_MAGIC_ART_ON)) return; /* the app draws the spell's own impact */
    m->flash[fx] = 1;
    memcpy(m->flash_pos[fx], pos, sizeof m->flash_pos[fx]);
}

static f32 dual_eff_mult(const OskMagic *m);
static f32 dual_cost_mult(const OskMagic *m);

/* live-effect count of an actor's hash bucket: 0 = certainly none */
static inline u32 bucket_of(u32 id) { return (id ^ (id >> 5) ^ (id >> 12)) & (OSK_MAGIC_ACTIVE_BUCKETS - 1u); }
static inline int no_effects(const OskMagic *m, u32 id) { return !m || !m->bucket[bucket_of(id)]; }

static u32 magic_rand(OskMagic *m) {
    u32 x = m->rng ? m->rng : 0x6D2B79F5u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    m->rng = x;
    return x;
}

#define CLOAK_FOOT 21.3333333f /* 0x10c8e58 */
#define CLOAK_EVERY 0.5f      /* 0x1270d84 */
static void emit_special(OskMagic *m, u32 id, OskMagicSpecialKind kind, u32 spell, u32 mgef, u32 assoc,
                         u8 archetype, u8 active, u8 dual, f32 mag, f32 dur, f32 area, const f32 pos[3]) {
    if (!m->hooks.special) return;
    OskMagicSpecialEvent se;
    memset(&se, 0, sizeof se);
    se.kind = kind;
    se.spell = spell;
    se.mgef = mgef;
    se.assoc = assoc;
    se.archetype = archetype;
    se.active = active;
    se.dual = dual;
    se.magnitude = mag;
    se.duration = dur;
    se.area = area;
    se.caster = m->event_caster;
    se.also_cast = m->also_cast;
    if (pos) memcpy(se.pos, pos, sizeof se.pos);
    m->hooks.special(m->hooks.user, id, &se);
}

static OskMagicSpecialKind special_kind_for_arch(u8 arch) {
    switch (arch) {
    case OSK_MGEF_ARCH_SUMMON: return OSK_MSPEC_SUMMON;
    case OSK_MGEF_ARCH_REANIMATE: return OSK_MSPEC_REANIMATE;
    case OSK_MGEF_ARCH_BOUND_WEAPON: return OSK_MSPEC_BOUND_WEAPON;
    case OSK_MGEF_ARCH_PARALYSIS: return OSK_MSPEC_PARALYZE;
    case OSK_MGEF_ARCH_INVISIBILITY: return OSK_MSPEC_INVISIBILITY;
    case OSK_MGEF_ARCH_ETHEREALIZE: return OSK_MSPEC_ETHEREALIZE;
    case OSK_MGEF_ARCH_SOUL_TRAP: return OSK_MSPEC_SOUL_TRAP;
    case OSK_MGEF_ARCH_CALM: case OSK_MGEF_ARCH_DEMORALIZE:
    case OSK_MGEF_ARCH_FRENZY: case OSK_MGEF_ARCH_RALLY: return OSK_MSPEC_ILLUSION;
    case OSK_MGEF_ARCH_TURN_UNDEAD: return OSK_MSPEC_TURN_UNDEAD;
    case OSK_MGEF_ARCH_BANISH: return OSK_MSPEC_BANISH;
    case OSK_MGEF_ARCH_DETECT_LIFE: return OSK_MSPEC_DETECT_LIFE;
    case OSK_MGEF_ARCH_SLOW_TIME: return OSK_MSPEC_SLOW_TIME;
    case OSK_MGEF_ARCH_COMMAND_SUMMONED: return OSK_MSPEC_COMMAND;
    case OSK_MGEF_ARCH_DARKNESS: return OSK_MSPEC_DARKNESS;
    case OSK_MGEF_ARCH_NIGHT_EYE: return OSK_MSPEC_NIGHT_EYE;
    case OSK_MGEF_ARCH_CONCUSSION: return OSK_MSPEC_CONCUSSION;
    case OSK_MGEF_ARCH_ENHANCE_WEAPON: return OSK_MSPEC_ENHANCE_WEAPON;
    case OSK_MGEF_ARCH_DISGUISE: return OSK_MSPEC_DISGUISE;
    default: return OSK_MSPEC_NONE;
    }
}

/* Moves a held actor value by `delta`: a raise with `fill` also fills the bar by as much, a drop only cuts what no longer
 * fits. Returns what it really moved: a drain stops at 1, and only as much as it took may come back when it ends. The rates
 * of the live effects on a health, magicka or stamina therefore always add up to what separates it from its own maximum. */
static f32 shift_av(OskMagic *m, u32 target, s32 skyrim_av, f32 delta, int fill) {
    if (delta == 0.f) return 0.f;
    const int avi = av_index(skyrim_av);
    OskMagicTargetInfo ti;
    memset(&ti, 0, sizeof ti);
    if (avi >= 0 && m->hooks.target && m->hooks.target(m->hooks.user, target, &ti) && ti.av) {
        const f32 before = ti.av->base[avi], low = before < 1.f ? before : 1.f;
        if (before + delta < low) delta = low - before;
        ti.av->base[avi] = before + delta;
        if (delta > 0.f && fill) ti.av->cur[avi] += delta;
        if (ti.av->cur[avi] > ti.av->base[avi]) ti.av->cur[avi] = ti.av->base[avi];
    }
    if (delta != 0.f && m->hooks.av_mod) m->hooks.av_mod(m->hooks.user, target, skyrim_av, delta);
    return delta;
}

/* Ends `delta` of a held actor value. What a raise cannot give back because a drain already holds the value at its lowest is
 * taken off the drains still running: they give back that much less. */
static void unshift_av(OskMagic *m, u32 target, s32 skyrim_av, f32 delta) {
    f32 rest = shift_av(m, target, skyrim_av, delta, 1) - delta;
    for (u32 i = 0; i < OSK_MAGIC_MAX_ACTIVE && rest > 0.f; i++) {
        OskMagicActive *a = &m->active[i];
        if (a->remaining <= 0.f || a->kind != OSK_MAGIC_ACT_RECOVER || a->target != target || a->skyrim_av != skyrim_av || !(a->rate < 0.f))
            continue;
        const f32 k = rest < -a->rate ? rest : -a->rate;
        a->rate += k;
        rest -= k;
    }
}

/* Peak Value Modifier: of the effects on an actor that share a keyword and an actor value only the strongest counts.
 * The others run on without effect (rate 0, their own delta waits in second_w) and the next strongest takes over when
 * it ends. `held` = what an effect that just ended still added; the newest wins a tie. */
static void peak_settle(OskMagic *m, u32 target, u32 keyword, s16 av, f32 held, const OskMagicActive *newest) {
    OskMagicActive *best = NULL;
    for (u32 i = 0; i < OSK_MAGIC_MAX_ACTIVE; i++) {
        OskMagicActive *a = &m->active[i];
        if (a->remaining <= 0.f || !a->peak || a->target != target || a->assoc != keyword || a->skyrim_av != av) continue;
        held += a->rate;
        a->rate = 0.f;
        const f32 d = best ? fabsf(a->second_w) - fabsf(best->second_w) : 1.f;
        if (d > 0.f || (d == 0.f && a == newest)) best = a;
    }
    if (best) best->rate = held + shift_av(m, target, av, best->second_w - held, 1);
    else unshift_av(m, target, av, -held);
}

static void end_slot(OskMagic *m, OskMagicActive *a) {
    if (a->remaining <= 0.f && a->rate == 0.f && a->kind != OSK_MAGIC_ACT_STATUS) return;
    if (a->kind == OSK_MAGIC_ACT_RECOVER && a->peak) {
        const f32 held = a->rate;
        a->remaining = a->rate = 0.f;
        if (held != 0.f) peak_settle(m, a->target, a->assoc, a->skyrim_av, held, NULL);
        return;
    }
    if (a->kind == OSK_MAGIC_ACT_RECOVER && a->rate != 0.f) {
        const f32 held = a->rate;
        a->rate = 0.f;
        unshift_av(m, a->target, a->skyrim_av, -held);
    } else if (a->kind == OSK_MAGIC_ACT_STATUS) {
        OskMagicSpecialKind sk = special_kind_for_arch(a->archetype);
        const u32 casting = m->event_caster; /* whoever's spell ends this one is still being handled */
        m->event_caster = a->caster;
        if (a->archetype == OSK_MGEF_ARCH_CONCUSSION && a->target == 0) m->concussion.t = 0.f;
        if (sk != OSK_MSPEC_NONE)
            emit_special(m, a->target, sk, a->spell, a->mgef, a->assoc, a->archetype, 0, 0, a->rate, 0.f, a->area, NULL);
        m->event_caster = casting;
    }
    a->remaining = 0.f;
}

static void end_active_slot(OskMagic *m, OskMagicActive *a) {
    const u32 id = a->target, mgef = a->mgef;
    end_slot(m, a);
    if (!m->hooks.over || !mgef) return;
    for (u32 i = 0; i < OSK_MAGIC_MAX_ACTIVE; i++) if (m->active[i].remaining > 0.f && m->active[i].target == id && m->active[i].mgef == mgef) return;
    m->hooks.over(m->hooks.user, id, mgef);
}

static f32 mage_armor_mult(const OskMagic *m, const OskMagicTargetInfo *ti, const OskMagicSpell *s, s32 skyrim_av) {
    if (m->perks || skyrim_av != 39 || s->skill != OSK_AV_ALTERATION) return 1.f; /* AV 39 = DamageResist */
    if (!(ti->type_flags & OSK_MTGT_UNARMORED)) return 1.f;
    static const u32 kMA[3] = {OSK_PERK_MAGE_ARMOR_1, OSK_PERK_MAGE_ARMOR_2, OSK_PERK_MAGE_ARMOR_3};
    const int r = osk_perk_rank_count(m->hooks.has_perk, m->hooks.user, kMA, 3);
    return r >= 3 ? 3.f : r == 2 ? 2.5f : r == 1 ? 2.f : 1.f;
}

f32 osk_magic_ward_absorb_dir(OskMagic *m, f32 incoming_damage, const f32 travel_dir[3], int *ward_broke, f32 *magicka_restored) {
    if (ward_broke) *ward_broke = 0;
    if (magicka_restored) *magicka_restored = 0.f;
    if (!m || !m->ward_active || !(m->ward_power > 0.f) || !(incoming_damage > 0.f)) return incoming_damage > 0.f ? incoming_damage : 0.f;
    /* Enforce fWardAngleForExplosions facing cone when incoming direction is supplied. */
    if (travel_dir) {
        f32 hlen = sqrtf(travel_dir[0] * travel_dir[0] + travel_dir[1] * travel_dir[1]);
        if (hlen > 1e-4f) {
            f32 fwd_x = sinf(m->caster_heading), fwd_y = cosf(m->caster_heading);
            /* Incoming spell travels along travel_dir, so direction from player toward source is -travel_dir. */
            f32 dot = (fwd_x * (-travel_dir[0]) + fwd_y * (-travel_dir[1])) / hlen;
            f32 half_deg = (m->gmst.ward_angle > 0.f ? m->gmst.ward_angle : 90.f) * 0.5f;
            if (dot < cosf(half_deg * 0.017453293f)) return incoming_damage;
        }
    }
    if (magicka_restored) { /* TESV.exe 0x6ecfe6: a share of what the ward took, not of what went through */
        const f32 took = incoming_damage < m->ward_power ? incoming_damage : m->ward_power;
        f32 share = !m->perks && has_perk(m, OSK_PERK_WARD_ABSORB) ? 0.25f : 0.f;
        for (int h = 0; h < OSK_MAGIC_HANDS && m->perks; h++) {
            const OskMagicSpell *w = m->hand[h].spell;
            if (!w || !w->is_ward) continue;
            const f32 v = osk_perk_value2(m->perks, OSK_EP_MODIFY_WARD_MAGICKA_ABSORPTION_PCT, w->form_id, 0.f);
            if (v > share) share = v;
        }
        *magicka_restored = took * share;
    }
    m->ward_wait = 0.5f; /* fMagicAccumulatingModifierEffectHoldDuration (TESV.exe 0x6df1f0): a struck ward fills again after it */
    if (incoming_damage <= m->ward_power) {
        m->ward_power -= incoming_damage;
        m->st.ward_blocks++;
        return 0.f;
    }
    f32 residual = incoming_damage - m->ward_power;
    m->ward_power = 0.f;
    m->ward_active = 0;
    m->ward_broken = 1;
    m->st.ward_breaks++;
    if (ward_broke) *ward_broke = 1;
    /* Shatter stops active ward casting hands. */
    for (int h = 0; h < OSK_MAGIC_HANDS; h++) {
        if (m->hand[h].spell && m->hand[h].spell->is_ward) {
            stop_loop(m, &m->hand[h]);
            m->hand[h].state = OSK_MAGIC_ST_IDLE;
            m->hand[h].t = 0.f;
        }
    }
    return residual;
}

f32 osk_magic_ward_absorb(OskMagic *m, f32 incoming_damage, int *ward_broke, f32 *magicka_restored) {
    return osk_magic_ward_absorb_dir(m, incoming_damage, NULL, ward_broke, magicka_restored);
}

f32 osk_magic_av_bonus(const OskMagic *m, u32 target, s32 skyrim_av) {
    if (!m) return 0.f;
    f32 sum = 0.f;
    for (u32 i = 0; i < OSK_MAGIC_MAX_ACTIVE && !no_effects(m, target); i++) {
        const OskMagicActive *a = &m->active[i];
        if (a->remaining > 0.f && a->kind == OSK_MAGIC_ACT_RECOVER && a->target == target && a->skyrim_av == skyrim_av)
            sum += a->rate;
    }
    return sum;
}

int osk_magic_has_status(const OskMagic *m, u32 target, u8 archetype) {
    if (no_effects(m, target)) return 0;
    for (u32 i = 0; i < OSK_MAGIC_MAX_ACTIVE; i++) {
        const OskMagicActive *a = &m->active[i];
        if (a->remaining > 0.f && a->target == target &&
            ((a->kind == OSK_MAGIC_ACT_STATUS && a->archetype == archetype) ||
             (a->kind == OSK_MAGIC_ACT_CLOAK && archetype == OSK_MGEF_ARCH_CLOAK)))
            return 1;
    }
    return 0;
}

f32 osk_magic_time_scale(const OskMagic *m) {
    if (!m || !m->active_n) return 1.f;
    f32 best = 1.f;
    for (u32 i = 0; i < OSK_MAGIC_MAX_ACTIVE; i++) {
        const OskMagicActive *a = &m->active[i];
        if (a->remaining > 0.f && a->kind == OSK_MAGIC_ACT_STATUS && a->archetype == OSK_MGEF_ARCH_SLOW_TIME) {
            if (a->rate > 0.f && a->rate < best) best = a->rate;
        }
    }
    return best;
}

f32 osk_magic_player_time_scale(const OskMagic *m) { /* TESV.exe 0x66cb82 */
    if (!m || !m->active_n) return 1.f;
    for (u32 i = 0; i < OSK_MAGIC_MAX_ACTIVE; i++) {
        const OskMagicActive *a = &m->active[i];
        if (a->remaining <= 0.f || a->caster || a->kind != OSK_MAGIC_ACT_STATUS || a->archetype != OSK_MGEF_ARCH_SLOW_TIME) continue;
        const f32 v = m->perks ? osk_perk_value2(m->perks, OSK_EP_MODIFY_PLAYER_MAGIC_SLOWDOWN, a->spell, m->gmst.player_slow_mult)
                               : m->gmst.player_slow_mult;
        return v > 0.f ? v : 0.f;
    }
    return 1.f;
}

u32 osk_magic_summon_limit(const OskMagic *m, u32 spell) { /* TESV.exe 0x725849 */
    if (!m) return 1u;
    f32 v = m->gmst.max_summons;
    if (m->perks) v = osk_perk_value2(m->perks, OSK_EP_MODIFY_COMMANDED_ACTOR_LIMIT, spell, v);
    else if (has_perk(m, OSK_PERK_TWIN_SOULS)) v = 2.f;
    return v > 0.f ? osk_u32_of(v + 0.5f) : 0u;
}

f32 osk_magic_telekinesis_damage(const OskMagic *m, u32 target_ref, f32 damage) { /* TESV.exe 0x798dbd */
    const f32 v = m && m->perks ? osk_perk_value2(m->perks, OSK_EP_MODIFY_TELEKINESIS_DAMAGE, target_ref, damage) : damage;
    return v > 0.f ? v : 0.f;
}

int osk_magic_shout_ok(const OskMagic *m) { /* TESV.exe 0x73ca77 */
    if (!m) return 0;
    if (!(m->form_beast || m->form_lord) || !m->perks || !osk_perks_entry_count(m->perks, OSK_EP_MOD_SHOUT_OK)) return 1;
    return osk_perk_value1(m->perks, OSK_EP_MOD_SHOUT_OK, 0.f) > 0.f;
}

void osk_magic_break_invisibility(OskMagic *m, u32 target) {
    if (no_effects(m, target)) return;
    for (u32 i = 0; i < OSK_MAGIC_MAX_ACTIVE; i++) {
        OskMagicActive *a = &m->active[i];
        if (a->remaining > 0.f && a->target == target && a->kind == OSK_MAGIC_ACT_STATUS &&
            a->archetype == OSK_MGEF_ARCH_INVISIBILITY) {
            end_active_slot(m, a);
        }
    }
}

u32 osk_magic_dispel(OskMagic *m, u32 target, f32 max_mag) {
    if (no_effects(m, target)) return 0;
    u32 n = 0;
    for (u32 i = 0; i < OSK_MAGIC_MAX_ACTIVE; i++) {
        OskMagicActive *a = &m->active[i];
        if (a->remaining <= 0.f || a->target != target) continue;
        if (max_mag > 0.f && fabsf(a->peak ? a->second_w : a->rate) > max_mag) continue;
        end_active_slot(m, a);
        n++;
    }
    return n;
}

void osk_magic_died(OskMagic *m, u32 target) {
    if (no_effects(m, target)) return;
    for (u32 i = 0; i < OSK_MAGIC_MAX_ACTIVE; i++) {
        OskMagicActive *a = &m->active[i];
        if (a->remaining > 0.f && a->target == target && !a->outlives) a->remaining = fminf(a->remaining, 1e-5f);
    }
}

u32 osk_magic_dispel_effect(OskMagic *m, u32 target, f32 magnitude) { /* TESV.exe 0x65bc30 */
    if (no_effects(m, target)) return 0;
    u32 n = 0;
    for (u32 i = 0; i < OSK_MAGIC_MAX_ACTIVE; i++) {
        OskMagicActive *a = &m->active[i];
        if (a->remaining <= 0.f || a->target != target || (a->spell_type != OSK_SPEL_SPELL && a->spell_type != OSK_SPEL_SCROLL)) continue;
        if (!(a->cost <= magnitude * m->gmst.dispel_mult)) continue;
        end_active_slot(m, a);
        n++;
    }
    return n;
}

static int spell_is_invisibility(const OskMagicSpell *s) {
    for (u32 k = 0; s && k < s->effect_count; k++)
        if (!s->effects[k].skipped && s->effects[k].archetype == OSK_MGEF_ARCH_INVISIBILITY) return 1;
    return 0;
}

/* ------------------------------------------------------------------ effect application */
/* The live slot of (target, mgef, kind[, actor value for RECOVER][, spell when not 0]), else a fresh one. An actor holds at most
 * OSK_MAGIC_ACTOR_ACTIVE effects and the pool is fixed: the one nearest its end makes room (an NPC's before the player's). */
static OskMagicActive *active_find_or_alloc(OskMagic *m, u32 target, u32 mgef, u8 kind, s32 av, u32 spell) {
    OskMagicActive *free_slot = NULL, *soon = NULL, *weak = NULL;
    u32 mine = 0, in_bucket = 0;
    const u32 b = bucket_of(target);
    if (!m->active_n) free_slot = &m->active[0];
    else for (u32 i = 0; i < OSK_MAGIC_MAX_ACTIVE; i++) {
        OskMagicActive *a = &m->active[i];
        if (a->remaining <= 0.f) {
            if (!free_slot) free_slot = a;
            if (in_bucket >= m->bucket[b]) break; /* nothing more of this actor to find */
            continue;
        }
        in_bucket += bucket_of(a->target) == b;
        if (a->target == target) {
            if (a->mgef == mgef && a->kind == kind && (!spell || a->spell == spell) && (kind != OSK_MAGIC_ACT_RECOVER || a->skyrim_av == av)) return a;
            mine++;
            if (!soon || a->remaining < soon->remaining) soon = a;
        }
        if (!weak || (!weak->target && a->target) || ((weak->target != 0) == (a->target != 0) && a->remaining < weak->remaining)) weak = a;
    }
    if (mine >= OSK_MAGIC_ACTOR_ACTIVE) free_slot = soon;
    else if (!free_slot) free_slot = weak;
    if (free_slot->remaining > 0.f) end_active_slot(m, free_slot);
    memset(free_slot, 0, sizeof *free_slot);
    if (m->bucket[b] < 255u) m->bucket[b]++;
    m->active_n++;
    return free_slot;
}

/* Starts (or refreshes) an effect: everything but its rate / area / remaining is filled. *live = it was running. */
static OskMagicActive *start_active(OskMagic *m, const OskMagicSpell *s, const OskMagicEffect *e, u32 caster, u32 id, u8 kind,
                                    s32 av, f32 mag, int *live) {
    OskMagicActive *a = active_find_or_alloc(m, id, e->mgef, kind, av, e->archetype == OSK_MGEF_ARCH_PEAK_VALUE_MOD ? s->form_id : 0u);
    const int was = a->remaining > 0.f;
    if (live) *live = was;
    if (was && kind == OSK_MAGIC_ACT_RECOVER && a->rate != 0.f && !a->peak) end_active_slot(m, a); /* reverse old before refresh */
    a->target = id, a->spell = s->form_id, a->mgef = e->mgef, a->assoc = e->assoc, a->kind = kind;
    a->av = a->second_av = 255;
    a->archetype = e->archetype;
    a->skyrim_av = (s16)av;
    a->hostile = (u8)((e->flags & OSK_MGEF_F_HOSTILE) != 0);
    a->outlives = (u8)((e->flags & OSK_MGEF_F_NO_DEATH_DISPEL) != 0);
    a->caster = caster;
    a->shader = e->hit_shader;
    a->magnitude = mag;
    a->spell_type = s->type;
    a->cost = s->base_cost;
    a->keyword_n = e->keyword_n;
    memcpy(a->keywords, e->keywords, sizeof a->keywords);
    /* TESV.exe 0x664060 -> 0x663cc0, 0x662c90: what another spell left on them with a keyword of this one's is dispelled */
    for (u32 i = 0; (e->flags & OSK_MGEF_F_ONE_OF_KIND) && i < OSK_MAGIC_MAX_ACTIVE; i++) {
        OskMagicActive *o = &m->active[i];
        if (o == a || !(o->remaining > 0.f) || o->target != id || o->spell == a->spell) continue;
        for (u32 k = 0; k < o->keyword_n; k++)
            for (u32 j = 0; j < a->keyword_n; j++)
                if (o->keywords[k] == a->keywords[j]) o->remaining = 1e-5f; /* (its end is told as any other's) */
    }
    return a;
}

/* Damage `amount` of AV index `avi` on a target; returns health removed (0 for other AVs) and sets *killed. */
/* id: who loses it, 0 the player; by: whose spell it is (who is protected dies of the player's only). TESV.exe FUN_006704b0 -> FUN_006aaeb0: health lost to a spell counts by the difficulty as
 * health lost to a blow does; magicka and stamina do not. */
static f32 hurt(OskMagicTargetInfo *ti, u32 id, u32 by, int avi, f32 amount, u8 *killed) {
    if (!(amount > 0.f) || avi < 0 || (avi == OSK_AV_HEALTH && (ti->av->essential & 2u))) return 0.f;
    if (avi == OSK_AV_HEALTH) amount *= id == 0 ? osk_difficulty_taken : osk_difficulty_dealt;
    f32 before = ti->av->cur[avi];
    f32 after = before - amount;
    if (after < 0.f) after = 0.f;
    if (avi == OSK_AV_HEALTH && (ti->essential == 1 || (ti->essential && by)) && after < 1.f) after = before < 1.f ? before : 1.f;
    ti->av->cur[avi] = after;
    if (avi < 3) { /* TESV.exe: fDamaged<AV>RegenDelay; Health only for who does not mend in combat (NPCs, not the player) */
        f32 d = avi == OSK_AV_HEALTH && ti->av->combat_health_regen_set && ti->av->combat_health_regen_mult != 0.f ? 0.f : s_dmg_delay[avi];
        if (s_dmg_delay_max > 0.f && d > s_dmg_delay_max) d = s_dmg_delay_max;
        if (ti->av->delay[avi] < d) ti->av->delay[avi] = d;
    }
    if (avi == OSK_AV_HEALTH && before > 0.f && after <= 0.f && !(ti->av->essential & 4u) && killed) *killed = 1;
    return avi == OSK_AV_HEALTH ? before - after : 0.f;
}
static f32 heal(OskMagicTargetInfo *ti, int avi, f32 amount) {
    if (!(amount > 0.f) || avi < 0) return 0.f;
    f32 before = ti->av->cur[avi], after = before + amount;
    if (after > ti->av->base[avi]) after = ti->av->base[avi];
    ti->av->cur[avi] = after;
    return after - before;
}

int osk_magic_gate_open(OskMagic *m, const OskMagicGate *g, u32 caster_id, u32 id, const OskMagicTargetInfo *ti) {
    if (!g || !g->on) return 1;
    if (g->perk) {
        const int has = caster_id == 0 && has_perk(m, g->perk);
        if ((g->flags & OSK_MGATE_WITHOUT_PERK) ? has : !has) return 0;
    }
    if ((g->flags & OSK_MGATE_NOT_PLAYER) && id == 0) return 0;
    if ((g->flags & OSK_MGATE_INTERIOR) && !m->interior) return 0;
    if ((g->flags & OSK_MGATE_EXTERIOR) && m->interior) return 0;
    const u8 f = ti->type_flags;
    if (f & g->deny) return 0;
    if (f & OSK_MTGT_TYPED) {
        const int person = !(f & OSK_MTGT_CREATURE_MASK);
        if (g->need && !(f & g->need)) return 0;
        if ((g->flags & OSK_MGATE_PERSON) && !person) return 0;
        if ((g->flags & OSK_MGATE_NOT_PERSON) && person) return 0;
    } else if (g->need && !(f & g->need) && g->perk) {
        return 0; /* unknown creature: only the perk's extra reach is refused */
    }
    if (g->health_below && ti->av &&
        !(ti->av->cur[OSK_AV_HEALTH] < ti->av->base[OSK_AV_HEALTH] * (f32)g->health_below * 0.01f)) return 0;
    if (g->chance && magic_rand(m) % 100u >= g->chance) return 0;
    return 1;
}

/* Do an effect's conditions hold? As the records have them where the app can ask them, else what kGate knows of them. */
static int effect_holds(OskMagic *m, const OskMagicEffect *e, u32 caster_id, u32 id, const OskMagicTargetInfo *ti) {
    const int detects = e->archetype == OSK_MGEF_ARCH_DETECT_LIFE; /* asked of the actors it shows (osk_magic_detects) */
    if (e->asks && !detects && m->hooks.holds) return m->hooks.holds(m->hooks.user, e, caster_id, id);
    if (e->asks && !e->gate.on) return detects;
    OskMagicGate g = e->gate;
    if (detects) g.need = g.deny = 0;
    return osk_magic_gate_open(m, &g, caster_id, id, ti);
}

/* Dual casting an effect: fMagicDualCastingEffectivenessBase on what its "power affects" flags name. Effects built
 * without flags (tests, scripts) scale the duration of timed helpers and the magnitude of everything else. */
static void dual_factors(const OskMagic *m, const OskMagicSpell *s, const OskMagicEffect *e, int dual, f32 *mag, f32 *dur) {
    *mag = *dur = 1.f;
    if (!dual || (s->flags & OSK_SPEL_F_NO_DUAL_MOD)) return;
    const f32 k = dual_eff_mult(m);
    if (e->from_record || (e->flags & (OSK_MGEF_F_POWER_MAGNITUDE | OSK_MGEF_F_POWER_DURATION))) {
        if (e->flags & OSK_MGEF_F_POWER_MAGNITUDE) *mag = k;
        if (e->flags & OSK_MGEF_F_POWER_DURATION) *dur = k;
        return;
    }
    switch (e->archetype) {
    case OSK_MGEF_ARCH_VALUE_MOD: case OSK_MGEF_ARCH_PEAK_VALUE_MOD: case OSK_MGEF_ARCH_DUAL_VALUE_MOD:
    case OSK_MGEF_ARCH_VALUE_AND_PARTS:
        if (((e->flags & OSK_MGEF_F_RECOVER) || av_index(e->av) < 0) && !(e->flags & OSK_MGEF_F_DETRIMENTAL) && e->duration > 0.f &&
            s->cast_type != OSK_CAST_CONCENTRATION) *dur = k;
        else *mag = k;
        break;
    case OSK_MGEF_ARCH_LIGHT: case OSK_MGEF_ARCH_PARALYSIS: case OSK_MGEF_ARCH_INVISIBILITY: case OSK_MGEF_ARCH_ETHEREALIZE:
    case OSK_MGEF_ARCH_SOUL_TRAP: case OSK_MGEF_ARCH_DETECT_LIFE: case OSK_MGEF_ARCH_SLOW_TIME: case OSK_MGEF_ARCH_SUMMON:
    case OSK_MGEF_ARCH_REANIMATE: case OSK_MGEF_ARCH_BOUND_WEAPON: case OSK_MGEF_ARCH_NIGHT_EYE: case OSK_MGEF_ARCH_DARKNESS:
    case OSK_MGEF_ARCH_DISGUISE: case OSK_MGEF_ARCH_ENHANCE_WEAPON: case OSK_MGEF_ARCH_COMMAND_SUMMONED: *dur = k; break;
    default: *mag = k; break;
    }
}

static void put_shader(OskMagic *m, u32 target, u32 efsh, f32 dur) {
    OskMagicShader *slot = NULL;
    for (u32 i = 0; i < OSK_MAGIC_MAX_SHADERS; i++) {
        OskMagicShader *h = &m->shader[i];
        if (h->remaining > 0.f && h->target == target && h->efsh == efsh) {
            if (dur > h->remaining) h->remaining = dur;
            return;
        }
        if (!slot || h->remaining < slot->remaining) slot = h;
    }
    if (slot->remaining <= 0.f) m->shader_n++;
    slot->target = target, slot->efsh = efsh, slot->remaining = dur, slot->age = 0.f;
}

static void hazard_over(OskMagic *m, OskMagicHazard *h) {
    h->live = 0;
    if (h->voice && m->hooks.sound_stop) m->hooks.sound_stop(m->hooks.user, h->voice);
    h->voice = 0;
}
/* TESV.exe 0x796ee0 */
int osk_magic_place_hazard(OskMagic *m, const OskMagicHazardDef *def, u32 caster_id, u32 spell, u8 fx, const f32 pos[3], const f32 normal[3], int how,
                           f32 duration, int dual) {
    if (!m || !def) return 0;
    if (how == OSK_HAZARD_LEFT && m->hazard_wait > 0.f) return 0;
    OskMagicHazard *slot = NULL, *oldest = NULL, *oldest_same = NULL;
    u32 same = 0;
    const f32 life = (def->flags & OSK_HAZD_F_INHERIT_DURATION) && duration > 0.f ? duration : def->lifetime > 0.f ? def->lifetime : duration > 0.f ? duration : 10.f;
    const f32 radius = def->radius > 0.f ? def->radius : 64.f, sp = how == OSK_HAZARD_STANDS ? m->gmst.barrier_spacing : m->gmst.hazard_spacing * radius;
    for (u32 i = 0; i < OSK_MAGIC_MAX_HAZARDS; i++) {
        OskMagicHazard *h = &m->hazard[i];
        if (!h->live) { if (!slot) slot = h; continue; }
        if (!oldest || h->remaining < oldest->remaining) oldest = h;
        if (h->def != def || h->caster != caster_id) continue;
        same++;
        if (!oldest_same || h->remaining < oldest_same->remaining) oldest_same = h;
        const f32 dx = h->pos[0] - pos[0], dy = h->pos[1] - pos[1], dz = h->pos[2] - pos[2];
        if (how == OSK_HAZARD_PUT || dx * dx + dy * dy + dz * dz >= sp * sp) continue;
        if (how == OSK_HAZARD_STANDS) h->remaining = life;
        return 0;
    }
    if (def->limit && !caster_id && same >= def->limit) slot = oldest_same; /* (whoever else casts may have any number) */
    else if (!slot) slot = oldest;
    if (!slot->live) m->hazard_n++;
    else hazard_over(m, slot);
    memset(slot, 0, sizeof *slot);
    slot->def = def, slot->caster = caster_id, slot->spell = spell, slot->fx = fx, slot->live = 1, slot->dual = (u8)(dual != 0);
    memcpy(slot->pos, pos, sizeof slot->pos);
    if (normal) memcpy(slot->normal, normal, sizeof slot->normal);
    else slot->normal[2] = 1.f;
    slot->radius = radius;
    slot->remaining = life;
    slot->tick = def->interval;
    slot->voice = play(m, def->sound, pos, 1);
    if (how != OSK_HAZARD_STANDS) m->hazard_wait = m->gmst.hazard_interval;
    return 1;
}

static void special_at(OskMagic *m, u32 id, OskMagicSpecialKind kind, const OskMagicSpell *s, u32 mgef, u8 arch, u8 active, u8 dual,
                       f32 mag, f32 area, const f32 pos[3], const f32 dir[3], f32 speed, f32 damage) {
    if (!m->hooks.special) return;
    OskMagicSpecialEvent se;
    memset(&se, 0, sizeof se);
    se.kind = kind, se.spell = s ? s->form_id : 0, se.mgef = mgef, se.archetype = arch, se.active = active, se.dual = dual;
    se.magnitude = mag, se.area = area, se.speed = speed, se.damage = damage, se.caster = m->event_caster;
    if (pos) memcpy(se.pos, pos, sizeof se.pos);
    if (dir) memcpy(se.dir, dir, sizeof se.dir);
    m->hooks.special(m->hooks.user, id, &se);
}

/* One frame of holding a thing with Telekinesis: pick it up, then keep it at its distance along the aim. */
static int tk_hold(OskMagic *m, const OskMagicSpell *s, const OskMagicEffect *e, f32 mag, int dual) {
    const OskMagicGmst *g = &m->gmst;
    int started = 0;
    if (!m->tk.held) {
        /* TESV.exe 0x733db1: the reach; 0x66f1ed: the multiplier of the damage, the dual cast's own in place of the other */
        const f32 reach = g->tk_distance_mult * (m->perks ? osk_perk_value1(m->perks, OSK_EP_MODIFY_TELEKINESIS_DISTANCE, g->tk_distance) : g->tk_distance);
        f32 dmult = dual ? g->tk_dual_damage : g->tk_damage_mult;
        if (m->perks) dmult = osk_perk_value1(m->perks, OSK_EP_MODIFY_TELEKINESIS_DAMAGE_MULT, dmult);
        OskMagicRefInfo ri;
        memset(&ri, 0, sizeof ri);
        if (!m->hooks.aim_ref || !m->hooks.aim_ref(m->hooks.user, OSK_MREF_ITEM, m->aim_origin, m->aim_dir, reach, &ri) || !ri.ref)
            return 0;
        memset(&m->tk, 0, sizeof m->tk);
        m->tk.ref = ri.ref, m->tk.spell = s->form_id, m->tk.mgef = e->mgef, m->tk.held = 1, m->tk.dual = (u8)dual;
        m->tk.dist = ri.dist < g->tk_distance_min ? g->tk_distance_min : ri.dist > reach ? reach : ri.dist;
        m->tk.damage = (g->tk_damage_base + mag) * dmult;
        m->tk.speed = g->tk_throw * (dual ? g->tk_dual_throw : 1.f);
        special_at(m, ri.ref, OSK_MSPEC_TELEKINESIS, s, e->mgef, e->archetype, 1, (u8)dual, mag, m->tk.dist, ri.pos, m->aim_dir, 0.f, m->tk.damage);
        started = 1;
    }
    m->tk.fresh = 1;
    memcpy(m->tk.dir, m->aim_dir, sizeof m->tk.dir);
    madd(m->tk.pos, m->aim_origin, m->aim_dir, m->tk.dist);
    m->links = 1;
    return 1 + started;
}

#define GRIP_FORCE_TO_SPEED 69.99125f /* fMagicGrabActorThrowForce is PushActorAway's force: m/s (osk_actors_throw) */
static void grip_release(OskMagic *m, int thrown) {
    if (!m->grip.held) return;
    m->grip.held = 0;
    const f32 speed = thrown ? m->gmst.grab_throw * GRIP_FORCE_TO_SPEED : 0.f;
    OskMagicSpell s;
    s.form_id = m->grip.spell;
    special_at(m, m->grip.target, OSK_MSPEC_GRAB_ACTOR, &s, m->grip.mgef, OSK_MGEF_ARCH_GRAB_ACTOR, 0, 0, 0.f, 0.f, m->grip.pos,
               m->grip.dir, speed, 0.f);
}
static int ray_target(const OskMagic *m, const OskMagicSpell *s, u32 caster, const f32 o[3], const f32 dir[3], f32 range, f32 r, f32 *dist, u32 *id);
/* Whom a grip cast on oneself seizes: the one it holds, else who lives in front of the crosshair within fMagicGrabActorRange and
 * fits the effect's conditions, no child, nobody who cannot be paralysed (TESV.exe 0x65c4e0). at: where the ray meets them. */
static u32 grip_at(const OskMagic *m, const OskMagicSpell *s, const OskMagicEffect *e, f32 at[3]) {
    f32 d;
    u32 id = 0;
    OskMagicTargetInfo ti;
    memset(&ti, 0, sizeof ti);
    if (m->grip.held && m->grip.spell == s->form_id) id = m->grip.target, d = m->grip.dist;
    else if (ray_target(m, s, 0, m->aim_origin, m->aim_dir, m->gmst.grab_range + m->aim_past, 10.f, &d, &id) < 0) return 0;
    if (!id || (m->hooks.target && (!m->hooks.target(m->hooks.user, id, &ti) || ti.dead))) return 0;
    if (!m->grip.held && m->hooks.holds && !m->hooks.holds(m->hooks.user, e, 0u, id)) return 0;
    madd(at, m->aim_origin, m->aim_dir, d);
    return id;
}
/* One frame of Vampiric Grip on `id`: the victim is drawn in along the aim until it hangs in front of the caster. */
static void grip_hold(OskMagic *m, const OskMagicSpell *s, const OskMagicEffect *e, u32 id, f32 mag, const f32 pos[3]) {
    if (m->grip.held && m->grip.target != id) grip_release(m, 0);
    if (!m->grip.held) {
        memset(&m->grip, 0, sizeof m->grip);
        m->grip.target = id, m->grip.spell = s->form_id, m->grip.mgef = e->mgef, m->grip.held = 1;
        f32 d[3] = {0.f, 0.f, 0.f};
        if (pos) d[0] = pos[0] - m->aim_origin[0], d[1] = pos[1] - m->aim_origin[1], d[2] = pos[2] - m->aim_origin[2];
        m->grip.dist = sqrtf(dot3(d, d));
        special_at(m, id, OSK_MSPEC_GRAB_ACTOR, s, e->mgef, e->archetype, 1, 0, mag, 0.f, pos, m->aim_dir, 0.f, 0.f);
    }
    m->grip.dist -= m->gmst.grab_draw_speed * m->dt;
    if (m->grip.dist < m->gmst.grab_min_distance + m->aim_past) m->grip.dist = m->gmst.grab_min_distance + m->aim_past;
    madd(m->grip.pos, m->aim_origin, m->aim_dir, m->grip.dist);
    m->grip.pos[2] -= 96.f; /* aimed at the chest: feet position */
    memcpy(m->grip.dir, m->aim_dir, sizeof m->grip.dir);
    m->grip.fresh = 1;
    m->links = 1;
}

/* Clairvoyance: keeps the trail to the tracked quest target; the path is asked for twice a second at most. */
static void guide_hold(OskMagic *m, const OskMagicSpell *s, const OskMagicEffect *e, f32 dt, int dual) {
    const int started = m->guide.remaining <= 0.f;
    if (started) m->guide.query_t = 0.f, m->guide.n = 0;
    m->guide.spell = s->form_id;
    m->guide.remaining = 10.f; /* HAZD ClairvoyanceHazard lifetime */
    m->links = 1;
    m->guide.query_t -= dt;
    if (m->guide.query_t <= 0.f) {
        f32 c[32][3];
        u32 n = m->hooks.guide_path ? m->hooks.guide_path(m->hooks.user, m->caster_pos, c, 32) : 0, o = 0;
        if (n > 32) n = 32;
        const f32 sp = m->gmst.guide_spacing > 1.f ? m->gmst.guide_spacing : 46.f;
        f32 carry = sp;
        for (u32 i = 0; i + 1 < n && o < OSK_MAGIC_GUIDE_MAX; i++) {
            f32 d[3] = {c[i + 1][0] - c[i][0], c[i + 1][1] - c[i][1], c[i + 1][2] - c[i][2]};
            const f32 len = sqrtf(dot3(d, d));
            if (len < 1e-3f) continue;
            f32 at = carry;
            for (; at <= len && o < OSK_MAGIC_GUIDE_MAX; at += sp) {
                const f32 k = at / len;
                for (int a = 0; a < 3; a++) m->guide.path[o][a] = c[i][a] + d[a] * k;
                o++;
            }
            carry = at - len;
        }
        m->guide.n = o;
        m->guide.query_t = 0.5f;
    }
    if (started)
        special_at(m, 0, OSK_MSPEC_GUIDE, s, e->mgef, e->archetype, 1, (u8)dual, 0.f, 0.f, m->caster_pos, m->aim_dir, 0.f, 0.f);
}

static void end_by_type(OskMagic *m, u32 id, u8 spell_type, u8 archetype) {
    if (no_effects(m, id)) return;
    for (u32 i = 0; i < OSK_MAGIC_MAX_ACTIVE; i++) {
        OskMagicActive *a = &m->active[i];
        if (a->remaining > 0.f && a->target == id && ((spell_type && a->spell_type == spell_type) || (archetype && a->archetype == archetype)))
            end_active_slot(m, a);
    }
}

#define ALL_EFFECTS 0xffffffffu
#define WARD_MAX 1.3f /* fMagicWardPowerMaxBase (Skyrim.esm) */
static u32 bits_if(const OskMagicSpell *s, int area) { /* effects with an area (or without one) */
    u32 b = 0;
    for (u32 k = 0; k < s->effect_count; k++) if ((s->effects[k].area > 0u) == (area != 0)) b |= 1u << k;
    return b;
}

/* Perk entries on one effect, in the order of TESV.exe 0x654a90: "Mod Spell Duration" and "Mod Spell Magnitude" of the caster,
 * then "Mod Incoming Spell Duration" and "Mod Incoming Spell Magnitude" of the target. Either may be NULL. */
static void entry_factors(const OskPerkOwner *po, const OskPerkOwner *to, const OskMagicSpell *s, const OskMagicEffect *e, u32 target_ref,
                          f32 *mag, f32 *kdur) {
    if (!po && !to) return;
    if (e->duration > 0.f) {
        f32 d = e->duration;
        if (po) d = osk_perk_value3(po, OSK_EP_MOD_SPELL_DURATION, s->form_id, target_ref, d);
        if (to) d = osk_perk_value2(to, OSK_EP_MOD_INCOMING_SPELL_DURATION, s->form_id, d);
        *kdur *= d > 0.f ? d / e->duration : 0.f;
    }
    /* (one of no strength too: Survival Mode's penalties get all of theirs from a perk) */
    if (po) *mag = osk_perk_value3(po, OSK_EP_MOD_SPELL_MAGNITUDE, s->form_id, target_ref, *mag);
    if (to) *mag = osk_perk_value2(to, OSK_EP_MOD_INCOMING_SPELL_MAGNITUDE, s->form_id, *mag);
    if (*mag < 0.f) *mag = 0.f;
}

#define MAX_AMOUNT 1e9f /* of a magnitude or duration: past any game value, and sums of them stay finite */

/* Applies the effects in `only` to one actor. base: 1 for a fire and forget cast, dt for a concentration frame. */
/* A hostile spell's damage against an NPC holding a ward (its cast slot's pool, the player's rules: the front
 * fWardAngleForExplosions, the pool breaks when spent). Returns what goes through. */
static f32 npc_ward_absorb(OskMagic *m, u32 id, f32 dmg, const f32 travel_dir[3], int *broke) {
    for (u32 k = 0; k < OSK_MAGIC_MAX_NPC; k++) {
        OskMagicNpcCast *w = &m->npc[k];
        if (!w->live || w->caster != id || !w->ward || !(w->ward_power > 0.f) || !(dmg > 0.f)) continue;
        if (travel_dir) { /* the ward faces the NPC's aim */
            const f32 hl = sqrtf(travel_dir[0] * travel_dir[0] + travel_dir[1] * travel_dir[1]);
            const f32 al = sqrtf(w->dir[0] * w->dir[0] + w->dir[1] * w->dir[1]);
            if (hl > 1e-4f && al > 1e-4f) {
                const f32 dot = (w->dir[0] * -travel_dir[0] + w->dir[1] * -travel_dir[1]) / (hl * al);
                const f32 half = (m->gmst.ward_angle > 0.f ? m->gmst.ward_angle : 90.f) * 0.5f;
                if (dot < cosf(half * 0.017453293f)) return dmg;
            }
        }
        if (dmg <= w->ward_power) { w->ward_power -= dmg; m->st.ward_blocks++; return 0.f; }
        dmg -= w->ward_power;
        w->ward_power = 0.f;
        w->live = 0; /* shattered: the hand drops */
        if (w->loop_voice && m->hooks.sound_stop) m->hooks.sound_stop(m->hooks.user, w->loop_voice);
        w->loop_voice = 0;
        m->st.ward_breaks++;
        if (broke) *broke = 1;
        return dmg;
    }
    return dmg;
}

/* What a spell teaches the player (TESV.exe 0x4098a0 and its callers). Each effect teaches for itself, OskMagicEffect.xp:
 *  - most kinds once for every one they are put on (fire and forget), or every second while held (the costliest effect);
 *  - the kinds with bit 7 in the table of kinds (0x123b400) by what they do: a changed value by the share of it that really
 *    changed (no healing at full health, 0x66ff50), a summoned or raised helper and a bound weapon once their master fights,
 *    armour and wards only in a fight, water breathing only under water (0x66ff10), Detect Life for each one it shows.
 * Powers, shouts, scrolls and staffs teach nothing, a dual cast as much as a single one. */
enum { XP_NOW = 0, XP_IN_COMBAT = 1, XP_UNDER_WATER = 2 };
static int xp_by_work(u8 archetype) {
    switch (archetype) {
    case OSK_MGEF_ARCH_VALUE_MOD: case OSK_MGEF_ARCH_DUAL_VALUE_MOD: case OSK_MGEF_ARCH_BOUND_WEAPON: case OSK_MGEF_ARCH_SUMMON:
    case OSK_MGEF_ARCH_DETECT_LIFE: case OSK_MGEF_ARCH_TELEKINESIS: case OSK_MGEF_ARCH_REANIMATE:
    case OSK_MGEF_ARCH_ACCUMULATE_MAGNITUDE: case OSK_MGEF_ARCH_PEAK_VALUE_MOD: return 1;
    default: return 0;
    }
}
static int xp_need(const OskMagicEffect *e) {
    switch (e->archetype) {
    case OSK_MGEF_ARCH_BOUND_WEAPON: case OSK_MGEF_ARCH_SUMMON: case OSK_MGEF_ARCH_REANIMATE: return XP_IN_COMBAT;
    case OSK_MGEF_ARCH_DETECT_LIFE: case OSK_MGEF_ARCH_TELEKINESIS: return XP_NOW;
    default: return !xp_by_work(e->archetype) ? XP_NOW : e->av == 39 || e->av == 63 ? XP_IN_COMBAT : e->av == 57 ? XP_UNDER_WATER : XP_NOW;
    }
}
static int xp_met(const OskMagic *m, int need) { return need == XP_NOW || (need == XP_IN_COMBAT ? m->in_combat : m->underwater); }
/* share: of one use (a held spell: the seconds). left: how long a fire and forget effect can still earn it. */
static void teach(OskMagic *m, const OskMagicSpell *s, const OskMagicEffect *e, f32 share, f32 left) {
    if (!m->hooks.skill_use || s->staff || s->type == OSK_SPEL_POWER || s->type == OSK_SPEL_LESSER_POWER || s->type == OSK_SPEL_VOICE) return;
    if (!(e->xp * share > 0.f) || e->skill < OSK_AVI_ALTERATION || e->skill > OSK_AVI_RESTORATION) return;
    const int need = xp_need(e);
    if (xp_met(m, need)) { m->hooks.skill_use(m->hooks.user, e->skill, e->xp * share); return; }
    if (!(left > 0.f)) return;
    int at = 0;
    for (int i = 0; i < 8; i++) {
        if (m->xp_wait[i].left > 0.f && m->xp_wait[i].mgef == e->mgef) { at = i; break; }
        if (m->xp_wait[i].left < m->xp_wait[at].left) at = i;
    }
    m->xp_wait[at].mgef = e->mgef, m->xp_wait[at].skill = e->skill, m->xp_wait[at].need = (u8)need;
    m->xp_wait[at].xp = e->xp * share, m->xp_wait[at].left = left;
}
static void teach_waiting(OskMagic *m, f32 dt) {
    for (int i = 0; i < 8; i++) {
        if (!(m->xp_wait[i].left > 0.f)) continue;
        m->xp_wait[i].left -= dt;
        if (!xp_met(m, m->xp_wait[i].need)) continue;
        m->xp_wait[i].left = 0.f;
        if (m->hooks.skill_use) m->hooks.skill_use(m->hooks.user, m->xp_wait[i].skill, m->xp_wait[i].xp);
    }
}
static const OskMagicEffect *first_effect(const OskMagicSpell *s, u32 of, u8 archetype) {
    for (u32 k = 0; k < s->effect_count; k++) if ((of & (1u << k)) && s->effects[k].archetype == archetype) return &s->effects[k];
    return NULL;
}
static int costliest(const OskMagicSpell *s, const OskMagicEffect *e) {
    for (u32 k = 0; k < s->effect_count; k++) if (!s->effects[k].skipped && s->effects[k].xp > e->xp) return 0;
    return 1;
}

int osk_magic_would_kill(OskMagic *m, const OskMagicSpell *s, int dual, u32 id) {
    OskMagicTargetInfo ti;
    memset(&ti, 0, sizeof ti);
    if (!s || !id || s->cast_type == OSK_CAST_CONCENTRATION || !m->hooks.target || !m->hooks.target(m->hooks.user, id, &ti) || !ti.av || ti.dead || ti.essential || ti.av->essential) return 0;
    if (!(s->flags & OSK_SPEL_F_NO_ABSORB) && ti.absorb_chance > 0.f) return 0;
    const OskPerkOwner *po = m->perks;
    f32 sum = 0.f;
    for (u32 k = 0; k < s->effect_count; k++) {
        const OskMagicEffect *e = &s->effects[k];
        const int hurts = e->archetype == OSK_MGEF_ARCH_VALUE_MOD || e->archetype == OSK_MGEF_ARCH_DUAL_VALUE_MOD || e->archetype == OSK_MGEF_ARCH_VALUE_AND_PARTS || e->archetype == OSK_MGEF_ARCH_ABSORB;
        if (e->skipped || !hurts || !(e->flags & OSK_MGEF_F_DETRIMENTAL) || e->flags & OSK_MGEF_F_RECOVER || e->av < 0 || av_index(e->av) != OSK_AV_HEALTH) continue;
        if ((e->duration > 0.f && e->archetype != OSK_MGEF_ARCH_ABSORB) || !effect_holds(m, e, 0, id, &ti)) continue;
        f32 kmag, kdur;
        dual_factors(m, s, e, dual, &kmag, &kdur);
        f32 mag = e->magnitude * kmag;
        entry_factors(po, ti.perks, s, e, id, &mag, &kdur);
        if (!po) mag *= osk_perk_element_mult(m->hooks.has_perk, m->hooks.user, e->resist_av) * ((ti.type_flags & OSK_MTGT_UNDEAD) && has_perk(m, OSK_PERK_NECROMAGE) ? 1.25f : 1.f);
        sum += mag * resisted(m, s, e, &ti, id);
    }
    return sum * osk_difficulty_dealt >= ti.av->cur[OSK_AV_HEALTH] && sum > 0.f;
}

static int for_the_dead(const OskMagicSpell *s) {
    for (u32 k = 0; k < s->effect_count; k++)
        if (s->effects[k].archetype == OSK_MGEF_ARCH_REANIMATE || s->effects[k].archetype == OSK_MGEF_ARCH_WEREWOLF_FEED) return 1;
    return 0;
}
static u32 apply_ex(OskMagic *m, const OskMagicSpell *s, u32 caster_id, u32 id, f32 base, int dual, u32 only,
                    const f32 pos[3], const f32 dir[3], int first) {
    if (!s || !m->hooks.target) return 0;
    OskMagicTargetInfo ti;
    memset(&ti, 0, sizeof ti);
    if (!m->hooks.target(m->hooks.user, id, &ti) || !ti.av) return 0;
    if (!isfinite(base)) base = 0.f;
    const int caster_is_player = (caster_id == 0);
    const int fire_forget = s->cast_type != OSK_CAST_CONCENTRATION;
    const u8 is_dual = dual ? 1 : 0;
    m->event_caster = caster_id;

    /* which effects act on this target now */
    u32 go = 0;
    int any_hostile = 0;
    for (u32 k = 0; k < s->effect_count; k++) {
        const OskMagicEffect *e = &s->effects[k];
        if (!(only & (1u << k))) continue;
        if (ti.dead && !for_the_dead(s)) continue; /* (what a raising spell has besides is for the one it raised) */
        if (e->skipped) { m->st.effects_skipped++; continue; }
        if (!effect_holds(m, e, caster_id, id, &ti)) { m->st.effects_skipped++; continue; }
        go |= 1u << k;
        any_hostile |= (e->flags & OSK_MGEF_F_HOSTILE) != 0;
    }
    if (!go) return 0;

    /* Etherealize immunity against hostile spells. */
    if (any_hostile && osk_magic_has_status(m, id, OSK_MGEF_ARCH_ETHEREALIZE)) return 0;

    /* Spell Absorption (AV AbsorbChance): negate incoming spell and restore Magicka by unreduced base_cost. */
    if (s->delivery != OSK_DELIVERY_SELF && !(s->flags & OSK_SPEL_F_NO_ABSORB) && ti.absorb_chance > 0.f) {
        f32 chance = ti.absorb_chance > 100.f ? 100.f : ti.absorb_chance;
        if (chance >= 100.f || (f32)(magic_rand(m) % 10000u) * 0.01f < chance) {
            f32 mp_gain = heal(&ti, OSK_AV_MAGICKA, s->base_cost > 0.f ? s->base_cost : 10.f);
            m->st.absorbed++;
            if (m->hooks.hit) {
                OskMagicHitEvent aev;
                memset(&aev, 0, sizeof aev);
                aev.spell = s->form_id;
                aev.first = (u8)first;
                aev.absorbed = 1;
                aev.restored = mp_gain;
                aev.caster = caster_id;
                if (pos) memcpy(aev.pos, pos, sizeof aev.pos);
                m->hooks.hit(m->hooks.user, id, &aev);
            }
            return 0;
        }
    }

    if (first && m->hooks.effect)
        for (u32 k = 0; k < s->effect_count; k++)
            if (go & (1u << k)) m->hooks.effect(m->hooks.user, id, s->form_id, s->effects[k].mgef);
    OskMagicHitEvent ev;
    memset(&ev, 0, sizeof ev);
    ev.spell = s->form_id;
    ev.first = (u8)first;
    ev.caster = caster_id;
    if (pos) memcpy(ev.pos, pos, sizeof ev.pos);
    /* Only apply player perks when the caster is the player (never when an enemy casts at the player!). */
    const OskPerkOwner *po = caster_is_player ? m->perks : m->people_perks ? m->people_perks(caster_id) : NULL; /* its entries, or else the perks by name */
    const int by_name = caster_is_player && !po;
    const OskPerkOwner *to = id == 0 ? m->perks : ti.perks;
    const u32 target_ref = id || !po ? id : caster_is_player ? po->ref : 0x14u;
    f32 pmag = 1.f, pdur = (by_name && s->skill == OSK_AV_ALTERATION && has_perk(m, OSK_PERK_STABILITY)) ? 1.5f : 1.f;
    if (by_name && (ti.type_flags & OSK_MTGT_UNDEAD) && has_perk(m, OSK_PERK_NECROMAGE)) pmag = 1.25f, pdur *= 1.5f;
    u32 applied = 0;
    for (u32 k = 0; k < s->effect_count; k++) {
        if (!(go & (1u << k))) continue;
        const OskMagicEffect *e = &s->effects[k];
        OskMagicEffect fixed;
        if (!(fabsf(e->magnitude) <= MAX_AMOUNT) || !(fabsf(e->duration) <= MAX_AMOUNT) ||
            !(fabsf(e->second_av_weight) <= MAX_AMOUNT)) { /* a broken record */
            fixed = *e;
            fixed.magnitude = osk_f32_in(e->magnitude, e->magnitude < 0.f ? -MAX_AMOUNT : 0.f, MAX_AMOUNT);
            fixed.duration = osk_f32_in(e->duration, 0.f, MAX_AMOUNT);
            fixed.second_av_weight = osk_f32_in(e->second_av_weight, e->second_av_weight < 0.f ? -MAX_AMOUNT : 0.f, MAX_AMOUNT);
            e = &fixed;
        }
        f32 kmag, kdur;
        dual_factors(m, s, e, dual, &kmag, &kdur);
        f32 mag = e->magnitude * kmag * pmag;                 /* per cast, or per second */
        entry_factors(po, to, s, e, target_ref, &mag, &kdur);
        const f32 left = resisted(m, s, e, &ti, id);
        const int blow = (e->archetype == OSK_MGEF_ARCH_VALUE_MOD || e->archetype == OSK_MGEF_ARCH_DUAL_VALUE_MOD || e->archetype == OSK_MGEF_ARCH_VALUE_AND_PARTS || e->archetype == OSK_MGEF_ARCH_ABSORB) &&
                         !(e->flags & OSK_MGEF_F_RECOVER) && av_index(e->av) >= 0;
        if (!(left > 0.f) && !blow) continue; /* (no poison paralyses the dead; a blow that does nothing is felt all the same) */
        mag *= left;
        f32 weight2 = e->second_av_weight;                    /* TESV.exe 0x65bde9: "Mod Secondary Value Weight" */
        if (po && e->second_av >= 0) weight2 = osk_perk_value3(po, OSK_EP_MOD_SECONDARY_VALUE_WEIGHT, s->form_id, target_ref, weight2);
        const f32 amount = mag * base;                        /* this call's share */
        const f32 durk = kdur * pdur;
        const u32 applied0 = applied;
        f32 shown = e->duration * durk;                       /* how long the hit shader plays */
        f32 worked = 1.f, lasts = shown;                      /* the share of the effect that really happened, for experience */
        switch (e->archetype) {
        case OSK_MGEF_ARCH_VALUE_MOD:
        case OSK_MGEF_ARCH_PEAK_VALUE_MOD:
        case OSK_MGEF_ARCH_DUAL_VALUE_MOD:
        case OSK_MGEF_ARCH_VALUE_AND_PARTS: /* the second value is a limb's condition (or any other value) */
        case OSK_MGEF_ARCH_ABSORB: {
            const int avi = av_index(e->av);
            const int two = (e->archetype == OSK_MGEF_ARCH_DUAL_VALUE_MOD || e->archetype == OSK_MGEF_ARCH_VALUE_AND_PARTS) && e->second_av >= 0;
            const int avi2 = two ? av_index(e->second_av) : -1;
            const int det = (e->flags & OSK_MGEF_F_DETRIMENTAL) != 0;
            const int is_recover = (e->flags & OSK_MGEF_F_RECOVER) != 0;
            if (e->av < 0) { m->st.unsupported++; continue; }
            /* Recover (Armor Flesh, Fortify AV, Weakness/Drain) OR non-vital AV (DamageResist, Resist*, SpeedMult, etc.):
             * held for the duration, undone when it ends */
            const int first_mod = is_recover || avi < 0, second_mod = two && (is_recover || avi2 < 0);
            for (int w = 0; w < 2; w++) {
                if (!(w ? second_mod : first_mod)) continue;
                const s32 av = w ? e->second_av : e->av;
                const int ai = w ? avi2 : avi;
                f32 v = mag * (fire_forget ? base : 1.f) * (w ? weight2 : 1.f);
                if (!det && caster_is_player) v *= mage_armor_mult(m, &ti, s, av);
                const f32 delta = det ? -v : v;
                OskMagicActive *a = start_active(m, s, e, caster_id, id, OSK_MAGIC_ACT_RECOVER, av, v, NULL);
                a->av = (u8)(ai < 0 ? 255 : ai);
                a->remaining = (e->duration > 0.f ? e->duration : (fire_forget ? 60.f : 0.25f)) * durk;
                if (e->archetype == OSK_MGEF_ARCH_PEAK_VALUE_MOD && e->assoc) {
                    a->peak = 1, a->second_w = delta;
                    peak_settle(m, id, e->assoc, (s16)av, 0.f, a);
                    continue;
                }
                a->rate = shift_av(m, id, av, delta, 1);
            }
            if (first_mod) {
                applied++;
                break;
            }
            if (det) {
                const f32 elem_mult = by_name ? osk_perk_element_mult(m->hooks.has_perk, m->hooks.user, e->resist_av) : 1.f;
                if (avi == OSK_AV_HEALTH && id) worked = osk_difficulty_dealt < 1.f ? osk_difficulty_dealt : 1.f; /* measured after it */
                if (!(left > 0.f)) worked = 0.f;
                if (fire_forget && e->duration > 0.f && e->archetype != OSK_MGEF_ARCH_ABSORB) { /* damage over time */
                    const f32 rate = amount * elem_mult;
                    OskMagicActive *a = start_active(m, s, e, caster_id, id, OSK_MAGIC_ACT_VALUE, e->av, rate, NULL);
                    a->av = (u8)avi, a->second_av = (u8)(avi2 < 0 ? 255 : avi2), a->second_w = weight2;
                    a->rate = -rate, a->remaining = e->duration * durk;
                } else {
                    f32 amt = amount * elem_mult;
                    if (id == 0 && (e->flags & OSK_MGEF_F_HOSTILE) && m->ward_active && m->ward_power > 0.f) {
                        int wb = 0;
                        f32 ward_mp = 0.f;
                        amt = osk_magic_ward_absorb_dir(m, amt, dir, &wb, &ward_mp);
                        if (wb) {
                            ev.ward_broke = 1;
                            if (ev.magnitude < 1.2f) ev.magnitude = 1.2f; /* ward shatter staggers the caster */
                        }
                        if (ward_mp > 0.f) heal(&ti, OSK_AV_MAGICKA, ward_mp);
                    } else if (id != 0 && (e->flags & OSK_MGEF_F_HOSTILE)) {
                        int wb = 0;
                        amt = npc_ward_absorb(m, id, amt, dir, &wb);
                        if (wb) {
                            ev.ward_broke = 1;
                            if (ev.magnitude < 1.2f) ev.magnitude = 1.2f;
                        }
                    }
                    f32 dealt_hp = hurt(&ti, id, caster_id, avi, amt, &ev.killed);
                    ev.damage += dealt_hp;
                    if (avi2 >= 0) hurt(&ti, id, caster_id, avi2, amt * weight2, NULL);
                    if (ev.killed && e->gate.perk == OSK_PERK_DISINTEGRATE)
                        emit_special(m, id, OSK_MSPEC_DISINTEGRATE, s->form_id, e->mgef, 0, e->archetype, 1, is_dual, amt, 0.f, 0.f, pos);
                    /* Absorb archetype: restore caster's matching AV (Health/Magicka/Stamina) by absorbed amount. */
                    if (e->archetype == OSK_MGEF_ARCH_ABSORB && id != caster_id && amt > 0.f) {
                        OskMagicTargetInfo caster_ti;
                        memset(&caster_ti, 0, sizeof caster_ti);
                        if (m->hooks.target(m->hooks.user, caster_id, &caster_ti) && caster_ti.av && !caster_ti.dead) {
                            f32 absorbed_amt = (avi == OSK_AV_HEALTH) ? dealt_hp : amt;
                            f32 restored = heal(&caster_ti, avi, absorbed_amt);
                            ev.restored += restored;
                            if (avi == OSK_AV_HEALTH) m->st.healed += restored;
                        }
                    }
                    if (e->taper_weight > 0.f && e->taper_duration > 0.f && amt > 0.f) { /* lingering "burn" */
                        OskMagicActive *a = start_active(m, s, e, caster_id, id, OSK_MAGIC_ACT_TAPER, e->av, amt, NULL);
                        a->av = (u8)avi;
                        a->rate += amt * e->taper_weight * e->taper_duration / (e->taper_curve + 1.f); /* weight * (1 - t / duration) ^ curve a second */
                        a->second_w = e->taper_curve;
                        a->remaining = e->taper_duration;
                        a->hostile = 1;
                    }
                    m->st.damage_dealt += amt;
                }
            } else {
                const f32 rest_bless = (caster_is_player && s->skill == OSK_AV_RESTORATION && m->restoration_mag_pct != 0.f)
                                           ? (1.f + m->restoration_mag_pct * 0.01f) : 1.f;
                const f32 heal_mult = ((by_name && avi == OSK_AV_HEALTH && s->skill == OSK_AV_RESTORATION &&
                                        has_perk(m, OSK_PERK_REGENERATION)) ? 1.5f : 1.f) * rest_bless;
                if (fire_forget && e->duration > 0.f) {
                    OskMagicActive *a = start_active(m, s, e, caster_id, id, OSK_MAGIC_ACT_VALUE, e->av, amount * heal_mult, NULL);
                    a->av = (u8)avi, a->rate = amount * heal_mult, a->remaining = e->duration * durk;
                    worked = avi >= 0 && ti.av->cur[avi] < ti.av->base[avi] ? 1.f : 0.f;
                } else {
                    const f32 raw = amount * heal_mult;
                    f32 h = heal(&ti, avi, raw);
                    worked = raw > 0.f ? h / raw : 0.f;
                    ev.restored += h;
                    if (avi2 >= 0) ev.restored += heal(&ti, avi2, raw * weight2);
                    if (avi == OSK_AV_HEALTH) {
                        m->st.healed += h;
                        /* Respite perk: healing spells also restore Stamina by the same amount. */
                        if (caster_is_player && s->skill == OSK_AV_RESTORATION && has_perk(m, OSK_PERK_RESPITE))
                            heal(&ti, OSK_AV_STAMINA, raw);
                    }
                }
            }
            applied++;
            break;
        }
        case OSK_MGEF_ARCH_LIGHT: {
            OskMagicActive *a = start_active(m, s, e, caster_id, id, OSK_MAGIC_ACT_LIGHT, -1, mag, NULL);
            a->remaining = (e->duration > 0.f ? e->duration : 60.f) * durk;
            a->light = s->effect_light;
            if (id == 0) m->light_pos[0] = m->light_pos[1] = m->light_pos[2] = -1e9f; /* orb snaps next update */
            applied++;
            break;
        }
        case OSK_MGEF_ARCH_STAGGER: {
            ev.magnitude = e->magnitude > ev.magnitude ? e->magnitude : ev.magnitude;
            ev.archetype = OSK_MGEF_ARCH_STAGGER;
            applied++;
            break;
        }
        case OSK_MGEF_ARCH_ACCUMULATE_MAGNITUDE: { /* Functional Wards: build protective ward pool up to magnitude */
            const f32 max_w = e->magnitude > 0.f ? mag : 40.f;
            if (id == 0) {
                m->ward_active = 1;
                /* its magnitude every second, up to fMagicWardPowerMaxBase 1.3 times it (TESV.exe 0x6545a0, 0x59c000) */
                const f32 before = m->ward_power, step = max_w * (base > 0.f ? base : 0.033f);
                if (max_w * WARD_MAX > m->ward_max) m->ward_max = max_w * WARD_MAX;
                if (m->ward_wait > 0.f) m->ward_wait -= base;
                else m->ward_power += step;
                if (m->ward_power > m->ward_max) m->ward_power = m->ward_max;
                worked = step > 0.f && m->ward_power > before ? (m->ward_power - before) / step : 0.f;
                ev.magnitude = m->ward_power;
            } else { /* an NPC's ward: the same pool in its cast slot */
                OskMagicNpcCast *w = NULL;
                for (u32 k2 = 0; k2 < OSK_MAGIC_MAX_NPC && !w; k2++)
                    if (m->npc[k2].live && m->npc[k2].caster == id && m->npc[k2].spell == s) w = &m->npc[k2];
                if (w) {
                    w->ward = 1;
                    if (max_w * WARD_MAX > w->ward_max) w->ward_max = max_w * WARD_MAX;
                    w->ward_power += max_w * (base > 0.f ? base : 0.033f);
                    if (w->ward_power > w->ward_max) w->ward_power = w->ward_max;
                    ev.magnitude = w->ward_power;
                }
            }
            ev.archetype = OSK_MGEF_ARCH_ACCUMULATE_MAGNITUDE;
            applied++;
            break;
        }
        case OSK_MGEF_ARCH_CLOAK: {
            OskMagicActive *a = start_active(m, s, e, caster_id, id, OSK_MAGIC_ACT_CLOAK, -1, mag, NULL);
            a->av = OSK_AV_HEALTH;
            a->resist_av = e->resist_av;
            a->rate = 0.f, a->second_w = 0.f; /* (second_w: until it reaches out next) */
            a->area = mag * CLOAK_FOOT;       /* its magnitude is its reach in feet (0x65a6b0) */
            a->remaining = s->cast_type == OSK_CAST_CONSTANT ? 1e9f : (e->duration > 0.f ? e->duration : 60.f) * durk;
            a->hostile = 1;
            applied++;
            break;
        }
        case OSK_MGEF_ARCH_NIGHT_EYE:
            if (fire_forget && osk_magic_has_status(m, id, OSK_MGEF_ARCH_NIGHT_EYE)) { /* a second use ends it */
                end_by_type(m, id, 0, OSK_MGEF_ARCH_NIGHT_EYE);
                applied++;
                break;
            }
            m->links = 1;
            /* fall through */
        case OSK_MGEF_ARCH_COMMAND_SUMMONED:
            if (e->archetype == OSK_MGEF_ARCH_COMMAND_SUMMONED &&
                (((ti.type_flags & OSK_MTGT_TYPED) && !(ti.type_flags & OSK_MTGT_SUMMONED)) || (e->magnitude > 0.f && ti.level > mag))) {
                ev.resisted = 1;
                break;
            }
            /* fall through */
        case OSK_MGEF_ARCH_PARALYSIS:
        case OSK_MGEF_ARCH_INVISIBILITY:
        case OSK_MGEF_ARCH_ETHEREALIZE:
        case OSK_MGEF_ARCH_SOUL_TRAP:
        case OSK_MGEF_ARCH_DETECT_LIFE:
        case OSK_MGEF_ARCH_DARKNESS:
        case OSK_MGEF_ARCH_ENHANCE_WEAPON:
        case OSK_MGEF_ARCH_DISGUISE:
        case OSK_MGEF_ARCH_CONCUSSION:
        case OSK_MGEF_ARCH_SLOW_TIME: {
            const u8 ar = e->archetype;
            const f32 def_dur = !fire_forget ? 0.25f : ar == OSK_MGEF_ARCH_PARALYSIS ? 5.f : ar == OSK_MGEF_ARCH_CONCUSSION ? 3.f
                                : ar == OSK_MGEF_ARCH_COMMAND_SUMMONED ? 86400.f : 30.f;
            const f32 final_dur = (e->duration > 0.f ? e->duration : def_dur) * durk;
            f32 val = mag;
            if (ar == OSK_MGEF_ARCH_SLOW_TIME) val = e->magnitude > 0.f && e->magnitude < 1.f ? e->magnitude : 0.25f;
            if (ar == OSK_MGEF_ARCH_ENHANCE_WEAPON) val = e->magnitude <= 0.f ? 1.3f : e->magnitude < 1.f ? 1.f + e->magnitude : e->magnitude;
            int live = 0;
            OskMagicActive *a = start_active(m, s, e, caster_id, id, OSK_MAGIC_ACT_STATUS, -1, val, &live);
            a->rate = val;
            a->area = (f32)e->area;
            a->remaining = final_dur;
            if (ar == OSK_MGEF_ARCH_SLOW_TIME && id == 0) a->remaining *= osk_magic_player_time_scale(m); /* real seconds: its own clock is the slowed player's */
            if (ar == OSK_MGEF_ARCH_DETECT_LIFE) a->need = e->gate.need, a->deny = e->gate.deny, a->enemies = (e->gate.flags & OSK_MGATE_ENEMY) != 0;
            if (ar == OSK_MGEF_ARCH_CONCUSSION) {
                if (id == 0) m->concussion.t = m->concussion.duration = final_dur, m->concussion.magnitude = val > 0.f ? val : 1.f, m->links = 1;
                else {
                    ev.archetype = OSK_MGEF_ARCH_STAGGER;
                    if (ev.magnitude < 0.5f) ev.magnitude = 0.5f;
                }
            }
            if (fire_forget || !live) /* a held spell announces itself once */
                emit_special(m, id, special_kind_for_arch(ar), s->form_id, e->mgef, e->assoc, ar, 1, is_dual, val,
                             fire_forget || e->duration > 0.f ? final_dur : 3600.f, (f32)e->area, pos);
            applied++;
            break;
        }
        case OSK_MGEF_ARCH_SUMMON:
        case OSK_MGEF_ARCH_REANIMATE:
        case OSK_MGEF_ARCH_BOUND_WEAPON: {
            if (e->archetype == OSK_MGEF_ARCH_REANIMATE && (!ti.dead || (e->magnitude > 0.f && ti.level > mag))) { ev.resisted = 1, go = 0; break; } /* (nobody for the rest of it) */
            f32 final_dur = (e->duration > 0.f ? e->duration : 60.f) * durk;
            if (by_name && e->archetype == OSK_MGEF_ARCH_SUMMON && has_perk(m, OSK_PERK_ATROMANCY)) final_dur *= 2.f;
            OskMagicActive *a = start_active(m, s, e, caster_id, id, OSK_MAGIC_ACT_STATUS, -1, mag, NULL);
            a->rate = e->magnitude;
            a->remaining = final_dur;
            m->also_cast = po && e->archetype == OSK_MGEF_ARCH_REANIMATE ? osk_cperk_reanimate_spell(po, s->form_id, id) : 0u;
            emit_special(m, id, special_kind_for_arch(e->archetype), s->form_id, e->mgef, e->assoc, e->archetype, 1,
                         is_dual, fire_forget ? amount : mag, final_dur, (f32)e->area, pos);
            m->also_cast = 0;
            applied++;
            break;
        }
        case OSK_MGEF_ARCH_CALM:
        case OSK_MGEF_ARCH_DEMORALIZE:
        case OSK_MGEF_ARCH_FRENZY:
        case OSK_MGEF_ARCH_RALLY:
        case OSK_MGEF_ARCH_TURN_UNDEAD:
        case OSK_MGEF_ARCH_BANISH: {
            f32 ill_bless = (caster_is_player && s->skill == OSK_AV_ILLUSION && m->illusion_mag_pct != 0.f)
                                ? (1.f + m->illusion_mag_pct * 0.01f) : 1.f;
            const f32 max_lv = (e->magnitude > 0.f ? mag : 6.f * kmag) * (fire_forget ? base : 1.f) * ill_bless;
            const f32 tgt_lv = ti.level > 0.f ? ti.level : 1.f;
            int type_ok = 1;
            if (ti.type_flags & OSK_MTGT_TYPED) {
                if (e->archetype == OSK_MGEF_ARCH_TURN_UNDEAD && !(ti.type_flags & OSK_MTGT_UNDEAD)) type_ok = 0;
                if (e->archetype == OSK_MGEF_ARCH_BANISH && !(ti.type_flags & OSK_MTGT_SUMMONED)) type_ok = 0;
            }
            if (type_ok && tgt_lv <= max_lv) {
                const f32 final_dur = (e->duration > 0.f ? e->duration : 30.f) * durk;
                if (e->archetype != OSK_MGEF_ARCH_BANISH) {
                    OskMagicActive *a = start_active(m, s, e, caster_id, id, OSK_MAGIC_ACT_STATUS, -1, max_lv, NULL);
                    a->rate = max_lv;
                    a->remaining = final_dur;
                }
                emit_special(m, id, special_kind_for_arch(e->archetype), s->form_id, e->mgef, e->assoc, e->archetype, 1,
                             is_dual, max_lv, final_dur, (f32)e->area, pos);
                applied++;
            } else {
                ev.resisted = 1;
            }
            break;
        }
        case OSK_MGEF_ARCH_DISPEL: {
            osk_magic_dispel_effect(m, id, mag);
            emit_special(m, id, OSK_MSPEC_DISPEL, s->form_id, e->mgef, 0, e->archetype, 1, is_dual, e->magnitude, 0.f, 0.f, pos);
            applied++;
            break;
        }
        case OSK_MGEF_ARCH_CURE_DISEASE:
        case OSK_MGEF_ARCH_CURE_POISON:
        case OSK_MGEF_ARCH_CURE_ADDICTION:
        case OSK_MGEF_ARCH_CURE_PARALYSIS: {
            const u8 ar = e->archetype;
            end_by_type(m, id, ar == OSK_MGEF_ARCH_CURE_DISEASE ? OSK_SPEL_DISEASE : ar == OSK_MGEF_ARCH_CURE_POISON ? OSK_SPEL_POISON
                               : ar == OSK_MGEF_ARCH_CURE_ADDICTION ? OSK_SPEL_ADDICTION : 0,
                        ar == OSK_MGEF_ARCH_CURE_PARALYSIS ? OSK_MGEF_ARCH_PARALYSIS : 0);
            emit_special(m, id, OSK_MSPEC_CURE, s->form_id, e->mgef, 0, ar, 1, is_dual, e->magnitude, 0.f, 0.f, pos);
            applied++;
            break;
        }
        case OSK_MGEF_ARCH_SPAWN_HAZARD: {
            if (s->hazard && pos) osk_magic_place_hazard(m, s->hazard, caster_id, s->form_id, s->fx, pos, NULL, OSK_HAZARD_PUT, e->duration * durk, is_dual);
            emit_special(m, id, OSK_MSPEC_HAZARD, s->form_id, e->mgef, e->assoc, e->archetype, 1, is_dual,
                         amount, e->duration * kdur, (f32)e->area, pos);
            applied++;
            break;
        }
        case OSK_MGEF_ARCH_SCRIPT: {
            if (fire_forget && e->duration > 0.f) { /* it is on them for as long as its script runs: HasMagicEffect, and its perk */
                OskMagicActive *a = start_active(m, s, e, caster_id, id, OSK_MAGIC_ACT_STATUS, -1, mag, NULL);
                a->rate = mag;
                a->remaining = e->duration * kdur;
            }
            emit_special(m, id, OSK_MSPEC_SCRIPT, s->form_id, e->mgef, e->assoc, e->archetype, 1, is_dual,
                         amount, e->duration * kdur, (f32)e->area, pos);
            applied++;
            break;
        }
        case OSK_MGEF_ARCH_DISARM: /* magnitude = the highest level it disarms */
            if (e->magnitude > 0.f && ti.level > mag) { ev.resisted = 1; break; }
            emit_special(m, id, OSK_MSPEC_DISARM, s->form_id, e->mgef, 0, e->archetype, 1, is_dual, mag, 0.f, 0.f, pos);
            applied++;
            break;
        case OSK_MGEF_ARCH_LOCK: /* doors and containers: osk_magic_apply_to_ref; an actor has no lock */
        case OSK_MGEF_ARCH_OPEN:
            break;
        case OSK_MGEF_ARCH_TELEKINESIS:
            if (caster_is_player && tk_hold(m, s, e, mag, dual)) applied++;
            break;
        case OSK_MGEF_ARCH_GRAB_ACTOR:
            if (caster_is_player) {
                f32 at[3] = {0.f, 0.f, 0.f};
                const u32 who = id ? id : grip_at(m, s, e, at);
                if (who) grip_hold(m, s, e, who, mag, id ? pos : at), applied++;
            }
            break;
        case OSK_MGEF_ARCH_GUIDE:
            if (caster_is_player) guide_hold(m, s, e, fire_forget ? 0.5f : base, dual), applied++;
            break;
        case OSK_MGEF_ARCH_WEREWOLF_FEED:
            if (!ti.dead) break;
            emit_special(m, id, OSK_MSPEC_WEREWOLF_FEED, s->form_id, e->mgef, e->assoc, e->archetype, 1, 0, mag, e->duration, 0.f, pos);
            applied++;
            break;
        case OSK_MGEF_ARCH_WEREWOLF:
        case OSK_MGEF_ARCH_VAMPIRE_LORD: {
            const int lord = e->archetype == OSK_MGEF_ARCH_VAMPIRE_LORD;
            u8 on = 1;
            if (id == 0) { /* the player's power also ends the form; one form at a time */
                if (lord ? m->form_beast : m->form_lord) { ev.resisted = 1; break; }
                on = lord ? !m->form_lord : !m->form_beast;
                if (lord) m->form_lord = on;
                else m->form_beast = on;
            }
            emit_special(m, id, lord ? OSK_MSPEC_VAMPIRE_LORD : OSK_MSPEC_WEREWOLF, s->form_id, e->mgef, e->assoc, e->archetype, on, 0,
                         mag, e->duration, 0.f, pos);
            applied++;
            break;
        }
        case OSK_MGEF_ARCH_SPAWN_SCRIPTED_REF:
            emit_special(m, id, OSK_MSPEC_SPAWN_REF, s->form_id, e->mgef, e->assoc, e->archetype, 1, is_dual, amount, e->duration * durk,
                         (f32)e->area, pos ? pos : m->caster_pos);
            applied++;
            break;
        default: m->st.unsupported++; break;
        }
        if (applied != applied0) {
            if (e->flags & OSK_MGEF_F_HOSTILE) ev.hostile = 1;
            if (!ev.mgef) {
                ev.mgef = e->mgef;
                if (ev.archetype != OSK_MGEF_ARCH_STAGGER && ev.archetype != OSK_MGEF_ARCH_ACCUMULATE_MAGNITUDE) ev.archetype = e->archetype;
            }
            if (caster_is_player) {
                if (e->archetype == OSK_MGEF_ARCH_DETECT_LIFE) worked = costliest(s, e) && e == first_effect(s, go, e->archetype) ? (f32)m->detected : 0.f;
                else if (e->archetype == OSK_MGEF_ARCH_TELEKINESIS) worked = m->tk.held ? 1.f : 0.f;
                else if (!fire_forget && !xp_by_work(e->archetype)) worked = s->delivery != OSK_DELIVERY_AIMED && costliest(s, e) ? 1.f : 0.f;
                teach(m, s, e, worked * (fire_forget ? 1.f : base), !fire_forget ? 0.f : lasts > 0.f ? lasts : 60.f);
            }
            if (e->hit_shader) {
                if (!ev.hit_shader) ev.hit_shader = e->hit_shader;
                put_shader(m, id, e->hit_shader, !fire_forget ? 0.3f : shown > 1.f ? shown : 1.f);
            }
        }
    }
    /* Impact perk: dual-cast Destruction spells stagger hostile targets on impact. */
    if (caster_is_player && applied && id != 0 && ev.hostile && ev.damage > 0.f && s->skill == OSK_AV_DESTRUCTION &&
        s->cast_type == OSK_CAST_FIRE_AND_FORGET && dual && has_perk(m, OSK_PERK_IMPACT)) {
        ev.archetype = OSK_MGEF_ARCH_STAGGER;
        if (ev.magnitude < 0.5f) ev.magnitude = 0.5f;
    }
    m->st.effects_applied += applied;
    if (applied && first && id == 0 && caster_id) m->npc_hits_player++;
    if (applied && m->hooks.hit) m->hooks.hit(m->hooks.user, id, &ev);
    return applied;
}

u32 osk_magic_apply_spell_from(OskMagic *m, const OskMagicSpell *s, u32 caster_id, u32 id, f32 scale,
                               const f32 pos[3], const f32 dir[3], int first) {
    const int dual = scale > 1.5f; /* the old interface: a fire and forget spell's effectiveness means it was dual cast */
    return apply_ex(m, s, caster_id, id, dual ? scale / dual_eff_mult(m) : scale, dual, ALL_EFFECTS, pos, dir, first);
}

u32 osk_magic_apply_spell(OskMagic *m, const OskMagicSpell *s, u32 id, f32 scale, const f32 pos[3], const f32 dir[3],
                          int first) {
    u32 inferred_caster = 0;
    if (id == 0 && s && s->delivery != OSK_DELIVERY_SELF) {
        for (u32 k = 0; k < s->effect_count; k++)
            if (!s->effects[k].skipped && (s->effects[k].flags & OSK_MGEF_F_HOSTILE)) { inferred_caster = 1u; break; }
    }
    return osk_magic_apply_spell_from(m, s, inferred_caster, id, scale, pos, dir, first);
}

/* Kinds of reference (OSK_MREF_*) a spell can be aimed at besides living actors. */
static u32 ref_kinds(const OskMagicSpell *s) {
    u32 k = 0;
    for (u32 i = 0; i < s->effect_count; i++) {
        if (s->effects[i].skipped) continue;
        switch (s->effects[i].archetype) {
        case OSK_MGEF_ARCH_LOCK: case OSK_MGEF_ARCH_OPEN: k |= OSK_MREF_DOOR | OSK_MREF_CONTAINER; break;
        case OSK_MGEF_ARCH_REANIMATE: case OSK_MGEF_ARCH_WEREWOLF_FEED: k |= OSK_MREF_CORPSE; break;
        default: break;
        }
    }
    return k;
}

u32 osk_magic_apply_to_ref(OskMagic *m, const OskMagicSpell *s, u32 caster_id, const OskMagicRefInfo *ri, int dual, const f32 dir[3]) {
    if (!m || !s || !ri || !ri->ref) return 0;
    if (ri->kind & OSK_MREF_CORPSE) return apply_ex(m, s, caster_id, ri->ref, 1.f, dual, ALL_EFFECTS, ri->pos, dir, 1);
    m->event_caster = caster_id;
    u32 applied = 0;
    for (u32 k = 0; k < s->effect_count; k++) {
        const OskMagicEffect *e = &s->effects[k];
        if (e->skipped || (e->asks && !e->gate.on) || (e->gate.perk && !((e->gate.flags & OSK_MGATE_WITHOUT_PERK) ? !has_perk(m, e->gate.perk) : has_perk(m, e->gate.perk)))) continue;
        f32 km, kd;
        dual_factors(m, s, e, dual, &km, &kd);
        const f32 mag = e->magnitude * km;
        if (!(ri->kind & (OSK_MREF_DOOR | OSK_MREF_CONTAINER))) continue;
        if (e->archetype == OSK_MGEF_ARCH_OPEN) { /* up to the magnitude; 255 = only its key */
            if (ri->lock_level <= 0 || ri->lock_level >= 255 || (f32)ri->lock_level > mag) continue;
        } else if (e->archetype == OSK_MGEF_ARCH_LOCK) {
            if ((f32)ri->lock_level >= mag) continue;
        } else continue;
        emit_special(m, ri->ref, e->archetype == OSK_MGEF_ARCH_OPEN ? OSK_MSPEC_OPEN : OSK_MSPEC_LOCK, s->form_id, e->mgef, e->assoc,
                     e->archetype, 1, (u8)(dual != 0), mag, 0.f, 0.f, ri->pos);
        applied++;
    }
    m->st.effects_applied += applied;
    return applied;
}

/* ------------------------------------------------------------------ queries */
#define FOR_ACTOR(m, who, a) \
    if (!no_effects((m), (who))) \
        for (const OskMagicActive *a = (m)->active, *a##_end = (m)->active + OSK_MAGIC_MAX_ACTIVE; a < a##_end; a++) \
            if (a->remaining > 0.f && a->target == (who))

int osk_magic_actor_has_effect(const OskMagic *m, u32 target, u32 mgef) {
    if (!target && m->grip.held && m->grip.mgef == mgef) return 1;
    FOR_ACTOR(m, target, a) if (a->mgef == mgef) return 1;
    return 0;
}
int osk_magic_actor_has_spell(const OskMagic *m, u32 target, u32 spell) {
    FOR_ACTOR(m, target, a) if (a->spell == spell) return 1;
    return 0;
}
int osk_magic_actor_has_keyword(const OskMagic *m, u32 target, u32 kywd) {
    FOR_ACTOR(m, target, a)
        for (u32 k = 0; k < a->keyword_n && k < OSK_MAGIC_EFFECT_KW; k++)
            if (a->keywords[k] == kywd) return 1;
    return 0;
}
f32 osk_magic_actor_active_magnitude(const OskMagic *m, u32 target, u32 mgef) {
    f32 best = 0.f;
    FOR_ACTOR(m, target, a) if (a->mgef == mgef && a->magnitude > best) best = a->magnitude;
    return best;
}
u32 osk_magic_actor_effects(const OskMagic *m, u32 target, const OskMagicActive **out, u32 cap) {
    u32 n = 0;
    FOR_ACTOR(m, target, a) {
        if (out && n < cap) out[n] = a;
        n++;
    }
    return out && n > cap ? cap : n;
}
u32 osk_magic_actor_shader(const OskMagic *m, u32 target, f32 *age) {
    u32 efsh = 0;
    f32 best = 1e9f;
    for (u32 i = 0; m && m->shader_n && i < OSK_MAGIC_MAX_SHADERS; i++) {
        const OskMagicShader *h = &m->shader[i];
        if (h->remaining > 0.f && h->target == target && h->age < best) efsh = h->efsh, best = h->age;
    }
    if (age) *age = efsh ? best : 0.f;
    return efsh;
}
f32 osk_magic_light_mult(const OskMagic *m, u32 target) {
    f32 k = 1.f;
    FOR_ACTOR(m, target, a)
        if (a->kind == OSK_MAGIC_ACT_STATUS && a->archetype == OSK_MGEF_ARCH_DARKNESS) k *= a->rate >= 100.f ? 0.f : 1.f - a->rate * 0.01f;
    return k;
}
f32 osk_magic_weapon_speed_mult(const OskMagic *m, u32 target, int ranged, int enchanted) {
    f32 k = 1.f;
    if (ranged || enchanted) return 1.f;
    FOR_ACTOR(m, target, a)
        if (a->kind == OSK_MAGIC_ACT_STATUS && a->archetype == OSK_MGEF_ARCH_ENHANCE_WEAPON && a->rate > k) k = a->rate;
    return k;
}
u32 osk_magic_detects(const OskMagic *m, u8 type_flags, int hostile, f32 dist) {
    u32 shader = 0;
    FOR_ACTOR(m, 0u, a) {
        if (a->kind != OSK_MAGIC_ACT_STATUS || a->archetype != OSK_MGEF_ARCH_DETECT_LIFE || (a->enemies && !hostile)) continue;
        if (dist > (a->area > 0.f ? a->area * 21.333f : 1200.f)) continue;
        if ((type_flags & a->deny) || (a->need && !(type_flags & a->need))) continue;
        if (!shader || a->enemies) shader = a->shader ? a->shader : 1u;
    }
    return shader;
}
int osk_magic_disguise(const OskMagic *m, u32 target, u32 *faction) {
    FOR_ACTOR(m, target, a)
        if (a->kind == OSK_MAGIC_ACT_STATUS && a->archetype == OSK_MGEF_ARCH_DISGUISE) {
            if (faction) *faction = a->assoc;
            return 1;
        }
    if (faction) *faction = 0;
    return 0;
}
void osk_magic_break_disguise(OskMagic *m, u32 target) { end_by_type(m, target, 0, OSK_MGEF_ARCH_DISGUISE); }
f32 osk_magic_camera_shake(const OskMagic *m, f32 out[3]) {
    if (out) out[0] = out[1] = out[2] = 0.f;
    if (!m || m->concussion.t <= 0.f || m->concussion.duration <= 0.f) return 0.f;
    const f32 k = m->concussion.t / m->concussion.duration, t = m->concussion.duration - m->concussion.t;
    f32 amp = m->concussion.magnitude;
    if (amp > 1.f) amp = 1.f;
    amp *= k;
    if (out) { /* [ASSUMED] sway: three unrelated slow swings, 4 degrees at most */
        out[0] = 0.05f * amp * sinf(t * 7.3f);
        out[1] = 0.05f * amp * sinf(t * 5.1f + 1.3f);
        out[2] = 0.07f * amp * sinf(t * 3.7f + 0.6f);
    }
    return amp;
}
int osk_magic_beam(const OskMagic *m, int hand, OskMagicBeam *out) {
    if (!m || hand < 0 || hand >= OSK_MAGIC_HANDS) return 0;
    const OskMagicCaster *c = &m->hand[hand];
    const OskMagicSpell *s = c->spell;
    if (!s) return 0;
    const int held = c->state == OSK_MAGIC_ST_CASTING && s->cast_type == OSK_CAST_CONCENTRATION && s->delivery != OSK_DELIVERY_SELF &&
                     (s->proj.type & OSK_PROJ_BEAM) && c->stream_len > 0.f;
    if (!held && c->beam_flash_t <= 0.f) return 0;
    if (held && c->dual && hand == 1) return 0; /* both hands feed one beam */
    if (!out) return 1;
    memset(out, 0, sizeof *out);
    out->held = (u8)held;
    out->dual = held ? c->dual : c->beam_flash_dual;
    out->fx = s->fx;
    out->art = out->dual && s->art_proj_dual ? s->art_proj_dual : s->art_proj;
    memcpy(out->origin, held ? (c->dual ? m->dual_origin : c->origin) : c->beam_flash_origin, sizeof out->origin);
    memcpy(out->dir, held ? (c->dual ? m->dual_dir : c->dir) : c->beam_flash_dir, sizeof out->dir);
    out->len = held ? c->stream_len : c->beam_flash_len;
    out->fade = held ? 1.f : c->beam_flash_t / c->beam_flash_s;
    out->age = held ? c->t : c->beam_flash_s - c->beam_flash_t;
    return 1;
}
static void splash(OskMagic *m, const OskMagicSpell *s, u32 caster, int dual, const f32 at[3], const f32 along[3], int struck, u32 whom);

/* ------------------------------------------------------------------ targeting */
/* Nearest capsule touched by the segment origin + dir * [0, range] with radius r; static world occludes. 1: an actor
 * (*id), -2: the world, -1: nothing. `caster` is never struck, nor are the dead, but by spells
 * made for them. */
static int ray_target(const OskMagic *m, const OskMagicSpell *s, u32 caster, const f32 o[3], const f32 dir[3], f32 range, f32 r, f32 *dist, u32 *id) {
    f32 b[3];
    madd(b, o, dir, range);
    int best = -1, corpses = -1;
    f32 bd = range;
    *id = 0;
    for (u32 i = 0, n = tgt_n(m); i < n; i++) {
        u32 cid;
        const OskCombatCapsule *c = tgt_at(m, caster, i, &cid);
        if (!c) continue;
        f32 q0[3] = {c->feet[0], c->feet[1], c->feet[2] + c->radius};
        f32 q1[3] = {c->feet[0], c->feet[1], c->feet[2] + (c->height > 2.f * c->radius ? c->height - c->radius : c->radius)};
        f32 s_, t;
        f32 d2 = osk_combat_seg_seg_dist2(o, b, q0, q1, &s_, &t);
        f32 rr = r + c->radius;
        if (!(d2 <= rr * rr)) continue;
        f32 along = s_ * range;
        if (!(along < bd)) continue;
        OskMagicTargetInfo ti;
        memset(&ti, 0, sizeof ti);
        if (corpses < 0) corpses = for_the_dead(s);
        if (!corpses && m->hooks.target && m->hooks.target(m->hooks.user, cid, &ti) && ti.dead) continue;
        bd = along, best = 1, *id = cid;
    }
    if (best >= 0 && m->hooks.raycast) {
        f32 t;
        if (m->hooks.raycast(m->hooks.user, o, dir, bd, &t) && t < bd - 8.f) { *dist = t; return -2; } /* blocked */
    }
    if (best < 0 && m->hooks.raycast) {
        f32 t;
        if (m->hooks.raycast(m->hooks.user, o, dir, range, &t)) { *dist = t; return -2; }
    }
    *dist = bd;
    return best;
}

/* magicka spent casting: regen pauses fDamagedMagickaRegenDelay (Skyrim.esm 0.5 s) */
static void drain(OskActorValues *av, f32 amount, const OskMagicGmst *g) {
    av->cur[OSK_AV_MAGICKA] -= amount;
    if (av->cur[OSK_AV_MAGICKA] < 0.f) av->cur[OSK_AV_MAGICKA] = 0.f;
    if (av->delay[OSK_AV_MAGICKA] < g->magicka_regen_delay) av->delay[OSK_AV_MAGICKA] = g->magicka_regen_delay;
}

/* What a cast takes from the caster: the staff's charge for a staff, else magicka. */
static void pay(OskMagic *m, OskMagicCaster *c, const OskMagicFrameIn *in, f32 amount) {
    if (c->spell && c->spell->staff) {
        c->staff_charge = c->staff_charge > amount ? c->staff_charge - amount : 0.f;
        c->staff_spent += amount;
    } else if (in->caster_av) drain(in->caster_av, amount, &m->gmst);
}

static f32 skill_of(const OskMagicSpell *s, const OskMagicFrameIn *in) {
    int i = s->skill - OSK_AVI_ALTERATION;
    return i >= 0 && i < 5 ? in->skill[i] : 0.f;
}

/* A spell cast on oneself: effects with an area reach the others in it (Fire Storm, Harmony, Grand Healing), the rest the
 * caster. Returns bit 0 = the caster was affected, bit 1 = somebody else was. */
static u32 apply_self(OskMagic *m, const OskMagicSpell *s, u32 caster, f32 base, int dual, const f32 at[3], int first) {
    if (first && s->expl_own && m->hooks.burst) m->hooks.burst(m->hooks.user, s, caster, at); /* (0x660fd0) */
    u32 around = 0; /* never the caster himself (seen in the original: Aura Whisper; Grand Healing has a second effect for him) */
    f32 reach = 0.f;
    for (u32 k = 0; k < s->effect_count; k++) {
        const OskMagicEffect *e = &s->effects[k];
        if (e->skipped || !e->area) continue;
        switch (e->archetype) { /* for these the area is a size, not a set of targets */
        case OSK_MGEF_ARCH_DETECT_LIFE: case OSK_MGEF_ARCH_SPAWN_HAZARD: case OSK_MGEF_ARCH_CLOAK: case OSK_MGEF_ARCH_SLOW_TIME:
        case OSK_MGEF_ARCH_GUIDE: case OSK_MGEF_ARCH_SUMMON: case OSK_MGEF_ARCH_DARKNESS: case OSK_MGEF_ARCH_TELEKINESIS:
        case OSK_MGEF_ARCH_LIGHT: continue;
        default: break;
        }
        around |= 1u << k;
        if ((f32)e->area * OSK_MAGIC_FOOT > reach) reach = (f32)e->area * OSK_MAGIC_FOOT;
    }
    u32 hit = apply_ex(m, s, caster, caster, base, dual, ~around, at, NULL, first) ? 1u : 0u;
    if (!around) return hit;
    for (u32 ci = 0, n = tgt_n(m); ci < n; ci++) {
        u32 cid;
        const OskCombatCapsule *c = tgt_at(m, caster, ci, &cid);
        if (!c) continue;
        const f32 cc[3] = {c->feet[0], c->feet[1], c->feet[2] + c->height * 0.5f};
        const f32 from[3] = {at[0], at[1], at[2] + 64.f};
        f32 to[3] = {cc[0] - from[0], cc[1] - from[1], cc[2] - from[2]};
        const f32 dist = sqrtf(dot3(to, to));
        if (dist > reach + c->radius || dist < 1e-3f) continue;
        u32 in = 0;
        for (u32 k = 0; k < s->effect_count; k++)
            if ((around & (1u << k)) && dist <= (f32)s->effects[k].area * OSK_MAGIC_FOOT + c->radius) in |= 1u << k;
        for (int k = 0; k < 3; k++) to[k] /= dist;
        f32 wt;
        if (!(s->flags & OSK_SPEL_F_AREA_IGNORES_LOS) && m->hooks.raycast && dist > c->radius + 8.f &&
            m->hooks.raycast(m->hooks.user, from, to, dist - c->radius, &wt)) continue;
        if (apply_ex(m, s, caster, cid, base, dual, in, cc, to, first)) hit |= 2u;
    }
    return hit;
}

/* TESV.exe 0x660f60: how far away a rune or a summon can be put (Rune Master x5, Summoner x2 and x3). */
static f32 location_range(const OskMagic *m, const OskMagicSpell *s, f32 range) {
    if (m->perks) return osk_perk_value2(m->perks, OSK_EP_MODIFY_SPELL_RANGE_LOC, s->form_id, range);
    for (u32 k = 0; k < s->effect_count; k++)
        if (s->effects[k].archetype == OSK_MGEF_ARCH_SUMMON) return range * osk_perk_summon_range_mult(m->hooks.has_perk, m->hooks.user);
    return range;
}

/* TESV.exe 0x660480: that far (SPIT's range in feet, 5000 units if it says none). Whoever aims it by hand and has nothing there that
 * near, the sky or a hillside beyond it, casts nothing: the hand stays full and it costs nothing (measured in the game). */
static f32 player_location_range(const OskMagic *m, const OskMagicSpell *s) {
    return location_range(m, s, s->range > 0.f ? s->range * OSK_MAGIC_FOOT : 5000.f);
}
static int location_ok(const OskMagic *m, const OskMagicSpell *s, const f32 o[3], const f32 dir[3]) {
    f32 d;
    u32 id;
    return s->delivery != OSK_DELIVERY_TARGET_LOCATION || !m->hooks.raycast ||
           ray_target(m, s, 0, o, dir, player_location_range(m, s), s->proj.radius > 0.f ? s->proj.radius : 10.f, &d, &id) != -1;
}

static OskMagicProjectile *spawn_projectile_ex(OskMagic *m, const OskMagicSpell *s, const f32 o[3], const f32 dir[3], int wave, int dual) {
    OskMagicProjectile *p = NULL;
    for (u32 i = 0; i < OSK_MAGIC_MAX_PROJ && !p; i++)
        if (!m->proj[i].live) p = &m->proj[i];
    if (!p) { /* pool full: recycle the oldest */
        p = &m->proj[0];
        for (u32 i = 1; i < OSK_MAGIC_MAX_PROJ; i++)
            if (m->proj[i].age > p->age) p = &m->proj[i];
    }
    voice_over(m, &p->voice);
    memset(p, 0, sizeof *p);
    p->spell = s;
    p->live = 1;
    p->kind = (u8)wave;
    p->fx = s->fx;
    p->dual = (u8)(dual != 0);
    const OskMagicProjDef *pd = p->def = dual && s->has_dual ? &s->proj_dual : &s->proj;
    memcpy(p->pos, o, sizeof p->pos);
    memcpy(p->origin, o, sizeof p->origin);
    memcpy(p->dir, dir, sizeof p->dir);
    f32 v = pd->speed > 0.f ? pd->speed : 1500.f;
    madd(p->vel, (f32[3]){0, 0, 0}, dir, v);
    p->range = pd->range > 0.f ? pd->range : 4096.f;
    if (s->delivery == OSK_DELIVERY_TARGET_LOCATION) p->range = location_range(m, s, p->range);
    if (!wave && p->range > 6000.f && s->delivery != OSK_DELIVERY_TARGET_LOCATION) p->range = 6000.f; /* slice budget: missiles live <= 6000 units */
    p->serial = ++m->st.projectiles_fired;
    p->voice = play(m, pd->sound, o, 2);
    return p;
}
static void spawn_projectile(OskMagic *m, const OskMagicSpell *s, const f32 o[3], const f32 dir[3], int wave) {
    spawn_projectile_ex(m, s, o, dir, wave, 0);
}

f32 osk_magic_spellfire_delay(const OskMagicSpell *s) {
    if (s && s->staff == OSK_MAGIC_BY_STAFF) return OSK_MAGIC_SPELLFIRE_STAFF;
    if (s && s->equip == OSK_EQUP_BOTH_HANDS) return OSK_MAGIC_SPELLFIRE_BOTH;
    return s && s->delivery == OSK_DELIVERY_SELF ? OSK_MAGIC_SPELLFIRE_SELF : OSK_MAGIC_SPELLFIRE_AIMED;
}

#define SPELLFIRE_EPS 1e-3f /* frame times that add up to the event within float error reach it */
#define DUAL_SYNC_WINDOW 0.15f /* Skyrim dual-cast simultaneous press window */

static f32 dual_cost_mult(const OskMagic *m) { return m->gmst.dual_cost_mult > 0.f ? m->gmst.dual_cost_mult : 2.8f; }
static f32 dual_eff_mult(const OskMagic *m) { return m->gmst.dual_effect_mult > 0.f ? m->gmst.dual_effect_mult : 2.2f; }
static f32 dual_time_mult(const OskMagic *m) { return m->gmst.dual_time_mult > 0.f ? m->gmst.dual_time_mult : 1.f; }

/* Fire-and-forget release (single or dual). */
static void cast_release_ex(OskMagic *m, OskMagicCaster *c, const OskMagicFrameIn *in, const f32 origin[3],
                            const f32 dir[3], int dual) {
    const OskMagicSpell *s = c->spell;
    const f32 cost = s->staff ? c->staff_cost : osk_magic_spell_cost(m, s, skill_of(s, in)) * (dual ? dual_cost_mult(m) : 1.f) + (dual ? m->gmst.dual_cost_base : 0.f);
    pay(m, c, in, cost);
    play(m, s->sounds[OSK_MGEF_SND_RELEASE], origin, 0);
    c->casts++;
    m->st.casts++;
    if (m->hooks.cast) m->hooks.cast(m->hooks.user, s->form_id); /* T-QUEST5 */
    if (!spell_is_invisibility(s)) osk_magic_break_invisibility(m, 0);
    if (s->delivery == OSK_DELIVERY_SELF) {
        apply_self(m, s, 0, 1.f, dual, in->caster_pos, 1);
        flash(m, s, origin);
        return;
    }
    const u32 kinds = ref_kinds(s);
    if (kinds && m->hooks.aim_ref) { /* a lock or a corpse under the crosshair */
        OskMagicRefInfo ri;
        memset(&ri, 0, sizeof ri);
        const f32 range = s->delivery == OSK_DELIVERY_CONTACT ? 192.f : s->proj.range > 0.f && s->proj.range < 4096.f ? s->proj.range : 4096.f;
        if (m->hooks.aim_ref(m->hooks.user, kinds, m->aim_origin, m->aim_dir, range, &ri) && osk_magic_apply_to_ref(m, s, 0, &ri, dual, dir)) {
            flash(m, s, ri.pos);
            return;
        }
    }
    u16 t = s->proj.form ? s->proj.type : 0;
    if (t & (OSK_PROJ_MISSILE | OSK_PROJ_LOBBER | OSK_PROJ_ARROW) || s->delivery == OSK_DELIVERY_TARGET_LOCATION) {
        OskMagicProjectile *p = spawn_projectile_ex(m, s, origin, dir, 0, dual);
        if (s->delivery == OSK_DELIVERY_TARGET_LOCATION) p->range = player_location_range(m, s);
    } else if (t & OSK_PROJ_CONE) {
        spawn_projectile_ex(m, s, origin, dir, 1, dual);
    } else { /* beam / flame / target actor / contact: hitscan */
        f32 range = s->delivery == OSK_DELIVERY_CONTACT ? 192.f : (s->proj.range > 0.f ? s->proj.range : 2048.f), d;
        u32 tid;
        int i = ray_target(m, s, 0, origin, dir, range, s->proj.radius > 0.f ? s->proj.radius : 10.f, &d, &tid);
        f32 hp[3];
        madd(hp, origin, dir, d);
        if (i >= 0) {
            apply_ex(m, s, 0, tid, 1.f, dual, ALL_EFFECTS, hp, dir, 1);
            flash(m, s, hp);
        }
        if (i != -1) splash(m, s, 0, dual, hp, dir, i >= 0, tid);
        c->stream_len = d;
        if (t & OSK_PROJ_BEAM) { /* Lightning Bolt / Chain Lightning: the bolt stays in sight and pales */
            c->beam_flash_t = c->beam_flash_s = osk_magic_flash_s(s);
            c->beam_flash_len = d > 1.f ? d : range;
            c->bolt = s, c->bolt_struck = i >= 0 ? 1 : i == -2 ? 3 : 0, c->bolt_who = i >= 0 ? tid : 0u;
            c->beam_flash_dual = (u8)(dual != 0);
            memcpy(c->beam_flash_origin, origin, sizeof c->beam_flash_origin);
            memcpy(c->beam_flash_dir, dir, sizeof c->beam_flash_dir);
        }
    }
}

/* One concentration frame (single or dual). */
static void cast_concentrate_ex(OskMagic *m, OskMagicCaster *c, const OskMagicFrameIn *in, const f32 origin[3],
                                const f32 dir[3], int dual) {
    const OskMagicSpell *s = c->spell;
    if (m->hooks.cast && c->cast_t <= in->dt) m->hooks.cast(m->hooks.user, s->form_id); /* T-QUEST5: first frame */
    if (!spell_is_invisibility(s)) osk_magic_break_invisibility(m, 0);
    if (s->delivery == OSK_DELIVERY_SELF) {
        apply_self(m, s, 0, in->dt, dual, in->caster_pos, c->cast_t <= in->dt);
        return;
    }
    if (m->grip.held && m->grip.spell == s->form_id) { /* Vampiric Grip: the one held, wherever the aim goes */
        c->stream_len = m->grip.dist;
        if (!apply_ex(m, s, 0, m->grip.target, in->dt, dual, ALL_EFFECTS, m->grip.pos, dir, 0)) grip_release(m, 0);
        return;
    }
    u16 t = s->proj.form ? s->proj.type : 0;
    f32 range = s->delivery == OSK_DELIVERY_CONTACT ? 192.f : (s->proj.range > 0.f ? s->proj.range : 1024.f);
    /* flames: a widening stream ([ASSUMED] radius + 24 units); beams: the projectile radius */
    f32 r = (s->proj.radius > 0.f ? s->proj.radius : 10.f) + ((t & OSK_PROJ_FLAME) ? 24.f : 0.f) + (dual ? 8.f : 0.f);
    f32 d;
    u32 id;
    int i = ray_target(m, s, 0, origin, dir, range, r, &d, &id);
    c->stream_len = d;
    if (i >= 0) {
        f32 hp[3];
        madd(hp, origin, dir, d);
        apply_ex(m, s, 0, id, in->dt, dual, ALL_EFFECTS, hp, dir, id != c->last_target);
        if (id != c->last_target) flash(m, s, hp);
        c->last_target = id;
    } else {
        c->last_target = 0;
        /* Wall of Flames / Frost / Storms: the stream leaves a burning strip where it meets the world; a barrier projectile
         * also when it ends over the ground */
        if (s->hazard) {
            f32 at[3], gt;
            madd(at, origin, dir, d);
            int ok = i == -2;
            if (!ok && (t & OSK_PROJ_BARRIER) && m->hooks.raycast) {
                const f32 down[3] = {0.f, 0.f, -1.f};
                ok = m->hooks.raycast(m->hooks.user, at, down, m->gmst.barrier_height, &gt);
                if (ok) at[2] -= gt;
            }
            if (ok) osk_magic_place_hazard(m, s->hazard, 0, s->form_id, s->fx, at, NULL, OSK_HAZARD_LEFT, 0.f, dual);
        }
    }
}

static void aim_from(const f32 origin[3], const OskMagicFrameIn *in, f32 out_dir[3]) {
    f32 tgt[3], d[3];
    madd(tgt, in->aim_origin, in->aim_dir, 1500.f);
    d[0] = tgt[0] - origin[0], d[1] = tgt[1] - origin[1], d[2] = tgt[2] - origin[2];
    f32 l = sqrtf(dot3(d, d));
    if (l > 1.f) out_dir[0] = d[0] / l, out_dir[1] = d[1] / l, out_dir[2] = d[2] / l;
    else memcpy(out_dir, in->aim_dir, 12);
}

int osk_magic_can_dual_cast(const OskMagic *m) {
    if (!m) return 0;
    const OskMagicSpell *s0 = m->hand[0].spell, *s1 = m->hand[1].spell;
    if (!s0 || !s1 || s0->form_id != s1->form_id || (s0->flags & OSK_SPEL_F_NO_DUAL_MOD) || s0->staff || s0->equip == OSK_EQUP_BOTH_HANDS)
        return 0; /* (no staff or scroll is dual cast) */
    if (m->perks) return osk_perk_value2(m->perks, OSK_EP_CAN_DUAL_CAST_SPELL, s0->form_id, 0.f) != 0.f; /* TESV.exe 0x6ea1b7 */
    const u32 perk = osk_perk_dual_cast_for_skill(s0->skill);
    return perk && has_perk(m, perk);
}

int osk_magic_converged(const OskMagic *m) {
    return m->dual_cast && m->hand[0].spell && (!m->both_hands || m->hand[0].state == OSK_MAGIC_ST_CASTING);
}
int osk_magic_two_handed(const OskMagic *m) {
    const OskMagicSpell *a = m ? m->hand[0].spell : NULL, *b = m ? m->hand[1].spell : NULL;
    return a && b && a->form_id == b->form_id && a->equip == OSK_EQUP_BOTH_HANDS;
}

/* What a cast with both hands takes and what there is: magicka, or the scroll. */
static f32 both_hands_cost(const OskMagic *m, const OskMagicFrameIn *in, int dual, f32 *has) {
    const OskMagicCaster *c = &m->hand[0];
    *has = c->spell->staff ? c->staff_charge : in->caster_av ? in->caster_av->cur[OSK_AV_MAGICKA] : 1e9f;
    if (c->spell->staff) return c->staff_cost > 0.f ? c->staff_cost : 1e-3f;
    if (in->free) return 0.f;
    const f32 cost = osk_magic_spell_cost(m, c->spell, skill_of(c->spell, in));
    return dual ? cost * dual_cost_mult(m) + m->gmst.dual_cost_base : cost;
}
static void update_dual_hands(OskMagic *m, const OskMagicFrameIn *in) {
    OskMagicCaster *c0 = &m->hand[0], *c1 = &m->hand[1];
    const OskMagicSpell *s = c0->spell;
    const int two = m->both_hands, dual = !two;
    const int h0 = in->held[0] != 0, h1 = in->held[1] != 0, held = two ? h0 || h1 : h0 && h1;
    const int p0 = h0 && !c0->held, p1 = h1 && !c1->held;
    c0->held = (u8)h0;
    c1->held = (u8)h1;
    if (p0) c0->want_cast = 1;
    if (p1) c1->want_cast = 1;
    if (!h0) c0->want_cast = 0;
    if (!h1) c1->want_cast = 0;
    c0->fizzled = c1->fizzled = 0;
    for (int h = 0; h < OSK_MAGIC_HANDS; h++) {
        memcpy(m->hand[h].origin, in->hand[h], sizeof m->hand[h].origin);
        if (s->delivery != OSK_DELIVERY_SELF) aim_from(m->hand[h].origin, in, m->hand[h].dir);
        else memcpy(m->hand[h].dir, in->aim_dir, sizeof m->hand[h].dir);
    }
    for (int k = 0; k < 3; k++) m->dual_origin[k] = 0.5f * (in->hand[0][k] + in->hand[1][k]);
    if (s->delivery != OSK_DELIVERY_SELF) aim_from(m->dual_origin, in, m->dual_dir);
    else memcpy(m->dual_dir, in->aim_dir, sizeof m->dual_dir);

    f32 mp, cost = both_hands_cost(m, in, dual, &mp);
    const int conc = s->cast_type == OSK_CAST_CONCENTRATION;
    c0->t += in->dt;
    c1->t = c0->t;

    if (!in->ready) {
        stop_loop(m, c0);
        stop_loop(m, c1);
        c0->state = c1->state = OSK_MAGIC_ST_IDLE;
        c0->dual = c1->dual = 0;
        c0->stream_len = c1->stream_len = 0.f;
        m->dual_cast = 0;
        return;
    }

    switch (c0->state) {
    case OSK_MAGIC_ST_CHARGING:
        if (!held) {
            c0->state = c1->state = OSK_MAGIC_ST_IDLE;
            c0->dual = c1->dual = 0;
            m->dual_cast = 0;
            /* If one hand is still held on a concentration spell, let it seamlessly cast single-handed. */
            if (conc) {
                if (h0 && !h1) c0->want_cast = 1;
                if (h1 && !h0) c1->want_cast = 1;
            }
            break;
        }
        if (c0->t < (two ? s->charge_time : s->charge_time * dual_time_mult(m) + m->gmst.dual_time_base)) break;
        if (conc) {
            c0->state = c1->state = OSK_MAGIC_ST_CASTING;
            c0->t = c1->t = 0.f;
            c0->casts++;
            m->st.casts++;
            play(m, s->sounds[OSK_MGEF_SND_RELEASE], m->dual_origin, 0);
        } else {
            c0->state = c1->state = OSK_MAGIC_ST_READY;
            c0->t = c1->t = 0.f;
            break;
        }
        /* fall through */
    case OSK_MAGIC_ST_CASTING: {
        const int oom = cost > 0.f && (mp < cost * in->dt || mp <= 0.f); /* what is free can always be cast */
        if (!held || oom) {
            stop_loop(m, c0);
            stop_loop(m, c1);
            c0->state = c1->state = OSK_MAGIC_ST_IDLE;
            c0->dual = c1->dual = 0;
            c0->t = c1->t = 0.f;
            c0->stream_len = c1->stream_len = 0.f;
            c0->last_target = c1->last_target = 0;
            c0->want_cast = c1->want_cast = 0;
            m->dual_cast = 0;
            /* If the player let go of only ONE trigger (not out of magicka), smoothly continue with the still-held hand. */
            if (!oom) {
                if (h0 && !h1) c0->want_cast = 1;
                if (h1 && !h0) c1->want_cast = 1;
            }
            break;
        }
        pay(m, c0, in, cost * in->dt);
        c0->cast_t += in->dt;
        c1->cast_t = c0->cast_t;
        cast_concentrate_ex(m, c0, in, m->dual_origin, m->dual_dir, dual);
        c1->stream_len = c0->stream_len;
        break;
    }
    case OSK_MAGIC_ST_READY:
        if (!held && !location_ok(m, s, m->dual_origin, m->dual_dir)) {
            c0->state = c1->state = OSK_MAGIC_ST_IDLE;
            c0->t = c1->t = 0.f;
            c0->dual = c1->dual = 0;
            c0->want_cast = c1->want_cast = 0;
            m->dual_cast = 0;
            break;
        }
        if (!held) { /* DualMagic_AimRelease / SelfRelease starts; the spell leaves at its SpellFire_Event */
            c0->state = c1->state = OSK_MAGIC_ST_RELEASE;
            c0->t = c1->t = 0.f;
            c0->want_cast = c1->want_cast = 0;
            c0->fire_pending = 1;
            c0->fire_at = c1->fire_at = osk_magic_spellfire_delay(s);
        }
        if (c0->state != OSK_MAGIC_ST_RELEASE) break;
        /* fall through */
    case OSK_MAGIC_ST_RELEASE:
        if (c0->fire_pending && c0->t + SPELLFIRE_EPS >= c0->fire_at) {
            c0->fire_pending = 0;
            if (mp >= cost && location_ok(m, s, m->dual_origin, m->dual_dir)) cast_release_ex(m, c0, in, m->dual_origin, m->dual_dir, dual), c0->fired++;
            else { c0->fizzled = c1->fizzled = 1; m->st.fizzles++; }
        }
        if (!c0->fire_pending && c0->t + SPELLFIRE_EPS >= c0->fire_at) {
            c0->state = c1->state = OSK_MAGIC_ST_IDLE;
            c0->dual = c1->dual = 0;
            m->dual_cast = 0;
        }
        break;
    default:
        c0->state = c1->state = OSK_MAGIC_ST_IDLE;
        c0->dual = c1->dual = 0;
        m->dual_cast = 0;
        break;
    }
}

/* A button pressed with a spell for both hands in them: both begin (RitualSpell_ChargeLoop). */
static void start_both_hands(OskMagic *m, const OskMagicFrameIn *in) {
    int pressed = 0;
    for (int h = 0; h < OSK_MAGIC_HANDS; h++) {
        OskMagicCaster *c = &m->hand[h];
        const int held = in->held[h] != 0;
        if (held && !c->held) c->want_cast = 1;
        if (!held) c->want_cast = 0;
        pressed |= c->want_cast;
        c->held = (u8)held, c->fizzled = 0, c->dual = 0, c->state = OSK_MAGIC_ST_IDLE;
        memcpy(c->origin, in->hand[h], sizeof c->origin);
        memcpy(c->dir, in->aim_dir, sizeof c->dir);
    }
    if (!pressed || !in->ready) return;
    const OskMagicSpell *s = m->hand[0].spell;
    const int conc = s->cast_type == OSK_CAST_CONCENTRATION;
    f32 mp, cost = both_hands_cost(m, in, 0, &mp);
    m->hand[0].want_cast = m->hand[1].want_cast = 0;
    if (cost > 0.f && (mp < (conc ? cost * 0.1f : cost) || mp <= 0.f)) {
        m->hand[1].fizzled = 1;
        m->st.fizzles++;
        return;
    }
    m->dual_cast = 1;
    for (int h = 0; h < OSK_MAGIC_HANDS; h++) {
        OskMagicCaster *c = &m->hand[h];
        c->state = OSK_MAGIC_ST_CHARGING;
        c->t = c->cast_t = 0.f;
        c->last_target = 0;
    }
    if (!conc) play(m, s->sounds[OSK_MGEF_SND_CHARGE], in->hand[0], 0);
}

static void update_hand(OskMagic *m, int h, const OskMagicFrameIn *in) {
    OskMagicCaster *c = &m->hand[h];
    const OskMagicSpell *s = c->spell;
    int held = in->held[h] != 0;
    int pressed = held && !c->held;
    c->held = (u8)held;
    if (pressed) c->want_cast = 1;
    if (!held) c->want_cast = 0;
    c->fizzled = 0;
    c->dual = 0;
    memcpy(c->origin, in->hand[h], sizeof c->origin);
    memcpy(c->dir, in->aim_dir, sizeof c->dir);
    if (!s) { c->state = OSK_MAGIC_ST_IDLE; c->want_cast = 0; return; }
    if (s->delivery != OSK_DELIVERY_SELF) aim_from(c->origin, in, c->dir);
    f32 cost = s->staff ? c->staff_cost : in->free ? 0.f : osk_magic_spell_cost(m, s, skill_of(s, in));
    f32 mp = s->staff ? c->staff_charge : in->caster_av ? in->caster_av->cur[OSK_AV_MAGICKA] : 1e9f;
    if (s->staff && !(cost > 0.f)) cost = 1e-3f; /* (a staff with nothing left does nothing, whatever its cost) */
    int conc = s->cast_type == OSK_CAST_CONCENTRATION;
    c->t += in->dt;
    switch (c->state) {
    case OSK_MAGIC_ST_RELEASE:
        if (c->fire_pending && !in->ready) c->fire_pending = 0; /* put away before it left: nothing is cast */
        if (c->fire_pending && c->t + SPELLFIRE_EPS >= c->fire_at) { /* SpellFire_Event of the release clip */
            c->fire_pending = 0;
            if (mp >= cost && location_ok(m, s, c->origin, c->dir)) cast_release_ex(m, c, in, c->origin, c->dir, 0), c->fired++;
            else { c->fizzled = 1; m->st.fizzles++; }
        }
        if (c->fire_pending || c->t + SPELLFIRE_EPS < c->fire_at) break;
        /* fall through */
    case OSK_MAGIC_ST_IDLE:
        c->state = OSK_MAGIC_ST_IDLE;
        c->stream_len = 0.f;
        if (!c->want_cast || !in->ready) break;
        c->want_cast = 0;
        if (cost > 0.f && (mp < (conc ? cost * 0.1f : cost) || mp <= 0.f)) { /* not enough magicka (Skyrim: the bar flashes) */
            c->fizzled = 1;
            m->st.fizzles++;
            break;
        }
        c->state = OSK_MAGIC_ST_CHARGING;
        c->t = 0.f;
        c->cast_t = 0.f;
        c->last_target = 0;
        if (!conc) play(m, s->sounds[OSK_MGEF_SND_CHARGE], c->origin, 0);
        /* zero charge time casts this frame */
        /* fall through */
    case OSK_MAGIC_ST_CHARGING:
        if (!held || !in->ready) { c->state = OSK_MAGIC_ST_IDLE; c->t = 0.f; break; }
        if (c->t < s->charge_time) break;
        if (conc) {
            c->state = OSK_MAGIC_ST_CASTING;
            c->t = 0.f;
            c->casts++;
            m->st.casts++;
            play(m, s->sounds[OSK_MGEF_SND_RELEASE], c->origin, 0);
        } else {
            c->state = OSK_MAGIC_ST_READY;
            c->t = 0.f;
            break;
        }
        /* fallthrough */
    case OSK_MAGIC_ST_CASTING:
        if (!held || !in->ready || (cost > 0.f && (mp < cost * in->dt || mp <= 0.f))) {
            stop_loop(m, c);
            if (held && in->ready) c->fizzled = 1, m->st.fizzles++; /* it ran dry */
            c->state = OSK_MAGIC_ST_IDLE;
            c->t = 0.f;
            c->stream_len = 0.f;
            c->last_target = 0;
            break;
        }
        pay(m, c, in, cost * in->dt);
        c->cast_t += in->dt;
        cast_concentrate_ex(m, c, in, c->origin, c->dir, 0);
        break;
    case OSK_MAGIC_ST_READY:
        if (!in->ready) { c->state = OSK_MAGIC_ST_IDLE; c->t = 0.f; break; }
        if (!held && !location_ok(m, s, c->origin, c->dir)) { c->state = OSK_MAGIC_ST_IDLE; c->t = 0.f; break; }
        if (!held) { /* the release clip starts; the spell leaves at its SpellFire_Event */
            c->state = OSK_MAGIC_ST_RELEASE;
            c->t = 0.f;
            c->fire_pending = 1;
            c->fire_at = osk_magic_spellfire_delay(s);
            if (c->fire_at <= 0.f) { /* (no delay: this frame) */
                c->fire_pending = 0;
                if (mp >= cost && location_ok(m, s, c->origin, c->dir)) cast_release_ex(m, c, in, c->origin, c->dir, 0), c->fired++;
                else { c->fizzled = 1; m->st.fizzles++; }
            }
        }
        break;
    default: c->state = OSK_MAGIC_ST_IDLE; break;
    }
}

static void fire_shout(OskMagic *m, u32 level, const OskMagicFrameIn *in) {
    const OskMagicSpell *s = &m->shout->spells[level - 1];
    f32 o[3] = {in->caster_pos[0], in->caster_pos[1], in->caster_pos[2] + (in->caster_height > 0.f ? in->caster_height : 120.f) - 10.f};
    f32 dir[3] = {sinf(in->caster_heading), cosf(in->caster_heading), 0.f};
    if (in->aim_dir[0] * in->aim_dir[0] + in->aim_dir[1] * in->aim_dir[1] > 1e-4f) memcpy(dir, in->aim_dir, sizeof dir);
    f32 cd_mult = in->shout_cooldown_mult > 0.f && !m->shout->power ? in->shout_cooldown_mult : 1.f; /* (the voice's) */
    m->shout_cooldown = m->shout->recovery[level - 1] * cd_mult;
    m->shout_level_last = (u8)level;
    m->shouts++;
    m->st.casts++;
    if (m->hooks.cast) m->hooks.cast(m->hooks.user, s->form_id); /* T-QUEST5 */
    osk_magic_break_invisibility(m, 0);
    play(m, s->sounds[OSK_MGEF_SND_RELEASE], o, 0);
    /* a Self shout lands on the shouter whatever projectile its effect names (Call Dragon's third word, 13DF4: it went
     * out as a cone and its script, the story event that brings Odahviing, never ran) */
    if (s->delivery == OSK_DELIVERY_SELF) apply_self(m, s, 0, 1.f, 0, in->caster_pos, 1);
    else if (s->proj.form && (s->proj.type & OSK_PROJ_CONE)) spawn_projectile(m, s, o, dir, 1);
    else if (s->proj.form || s->delivery == OSK_DELIVERY_TARGET_LOCATION) spawn_projectile(m, s, o, dir, 0); /* (Call of Valor's hero comes where it lands) */
    else { /* aimed without a projectile: hitscan along the aim, never the caster */
        f32 d;
        u32 tid;
        int i = ray_target(m, s, 0, o, dir, s->proj.range > 0.f ? s->proj.range : 1000.f, 32.f, &d, &tid);
        if (i >= 0) {
            f32 hp[3];
            madd(hp, o, dir, d);
            osk_magic_apply_spell(m, s, tid, 1.f, hp, dir, 1);
        }
    }
}

static void update_shout(OskMagic *m, const OskMagicFrameIn *in) {
    waits_pass(m, in->dt);
    if (!m->shout || !m->shout->word_count) return;
    u32 maxl = m->words_known < m->shout->word_count ? m->words_known : m->shout->word_count;
    if (!maxl) { m->shout_hold = 0.f; return; } /* T-QUEST5: no word of it unlocked yet */
    if (in->shout_held) {
        m->shout_hold += in->dt;
        if (m->shout_hold <= (maxl > 1 ? m->gmst.shout_time2 : m->gmst.shout_time1)) return; /* then it goes off by itself */
    } else if (m->shout_hold <= 0.f) {
        m->shout_hold = 0.f; /* let go of a shout that fired itself: the next hold counts again */
        return;
    }
    u32 level = in->shout_held ? maxl : m->shout_hold <= m->gmst.shout_time1 ? 1 : 2;
    if (level > maxl) level = maxl;
    m->shout_hold = in->shout_held ? -1e9f : 0.f; /* fired: ignore the rest of this hold */
    if (m->shout_cooldown > 0.f || !osk_magic_shout_ok(m)) { m->st.fizzles++; return; }
    /* a lesser power costs the magicka its record says, a greater one never does (seen in the original: Mist Form, Dread Cloak) */
    const OskMagicSpell *s = &m->shout->spells[level - 1];
    const f32 cost = m->shout->power && s->type == OSK_SPEL_LESSER_POWER && !in->free ? osk_magic_spell_cost(m, s, skill_of(s, in)) : 0.f;
    if (cost > 0.f && in->caster_av) {
        if (in->caster_av->cur[OSK_AV_MAGICKA] < cost) { m->st.fizzles++, m->voice_poor = 1; return; }
        drain(in->caster_av, cost, &m->gmst);
    }
    fire_shout(m, level, in);
}

/* ------------------------------------------------------------------ NPC casters */
f32 osk_magic_npc_cost(const OskMagic *m, const OskMagicSpell *s, f32 skill) {
    if (!m || !s || s->staff) return 0.f; /* a staff spends its charge (the caller's) */
    return osk_magic_npc_skill_cost(s->base_cost, skill, &m->gmst);
}

static OskActorValues *npc_av(OskMagic *m, u32 caster) {
    OskMagicTargetInfo ti;
    memset(&ti, 0, sizeof ti);
    if (!caster || !m->hooks.target || !m->hooks.target(m->hooks.user, caster, &ti) || ti.dead) return NULL;
    return ti.av;
}

static void npc_slot_end(OskMagic *m, OskMagicNpcCast *c) {
    if (c->loop_voice && m->hooks.sound_stop) m->hooks.sound_stop(m->hooks.user, c->loop_voice);
    memset(c, 0, sizeof *c);
}

/* A fire-and-forget spell leaving an NPC's hand: the player's release without the player's perks, XP or crosshair. */
static void npc_release(OskMagic *m, const OskMagicSpell *s, u32 caster, const f32 origin[3], const f32 dir[3], const f32 feet[3]) {
    play(m, s->sounds[OSK_MGEF_SND_RELEASE], origin, 0);
    m->st.casts++;
    m->npc_casts++;
    if (!spell_is_invisibility(s)) osk_magic_break_invisibility(m, caster);
    if (s->delivery == OSK_DELIVERY_SELF) {
        apply_self(m, s, caster, 1.f, 0, feet, 1);
        flash(m, s, origin);
        return;
    }
    const u16 t = s->proj.form ? s->proj.type : 0;
    if (t & (OSK_PROJ_MISSILE | OSK_PROJ_LOBBER | OSK_PROJ_ARROW) || s->delivery == OSK_DELIVERY_TARGET_LOCATION) {
        spawn_projectile_ex(m, s, origin, dir, 0, 0)->caster = caster;
    } else if (t & OSK_PROJ_CONE) {
        spawn_projectile_ex(m, s, origin, dir, 1, 0)->caster = caster;
    } else { /* beam / flame / target actor / contact: hitscan */
        const f32 range = s->delivery == OSK_DELIVERY_CONTACT ? 192.f : (s->proj.range > 0.f ? s->proj.range : 2048.f);
        f32 d = range;
        u32 tid;
        const int hit = ray_target(m, s, caster, origin, dir, range, s->proj.radius > 0.f ? s->proj.radius : 10.f, &d, &tid);
        if (t & OSK_PROJ_BEAM) { /* to be seen: the oldest makes room */
            u32 k = 0;
            for (u32 i = 1; i < OSK_MAGIC_NPC_FLASH; i++)
                if (m->npc_flash[i].t < m->npc_flash[k].t) k = i;
            m->npc_flash[k].t = m->npc_flash[k].s = osk_magic_flash_s(s), m->npc_flash[k].art = s->art_proj, m->npc_flash[k].len = d > 1.f ? d : range;
            m->npc_flash[k].spell = s, m->npc_flash[k].struck = hit >= 0 ? (tid ? 2 : 1) : hit == -2 ? 3 : 0, m->npc_flash[k].who = hit >= 0 ? tid : 0u;
            memcpy(m->npc_flash[k].origin, origin, 12), memcpy(m->npc_flash[k].dir, dir, 12);
        }
        f32 hp[3];
        madd(hp, origin, dir, d);
        if (hit >= 0) {
            apply_ex(m, s, caster, tid, 1.f, 0, ALL_EFFECTS, hp, dir, 1);
            flash(m, s, hp);
        }
        if (hit != -1) splash(m, s, caster, 0, hp, dir, hit >= 0, tid);
    }
}

static OskMagicNpcCast *npc_hold(OskMagic *m, const OskMagicSpell *s, u32 caster, int hand, f32 skill, const f32 origin[3],
                                 const f32 dir[3], f32 hold) {
    /* concentration: a slot of its own per caster and hand; a second cast of the same hand takes it over */
    OskMagicNpcCast *c = NULL, *free_slot = NULL;
    for (u32 i = 0; i < OSK_MAGIC_MAX_NPC; i++) {
        OskMagicNpcCast *q = &m->npc[i];
        if (q->live && q->caster == caster && q->hand == (u8)hand) c = q;
        else if (!q->live && !free_slot) free_slot = q;
    }
    if (c && c->spell != s) npc_slot_end(m, c);
    if (!c || !c->live) c = c ? c : free_slot;
    if (!c) { m->st.fizzles++; return NULL; }
    if (!c->live) {
        memset(c, 0, sizeof *c);
        c->live = 1;
        c->spell = s;
        c->caster = c->by = caster;
        c->hand = (u8)hand;
        c->last_target = (u32)-1; /* 0 is the player */
        c->loop_voice = play(m, s->sounds[OSK_MGEF_SND_CAST_LOOP], origin, 1);
        m->st.casts++;
    }
    c->skill = skill;
    c->left = hold > 0.f ? hold : 0.f;
    memcpy(c->origin, origin, sizeof c->origin);
    memcpy(c->dir, dir, sizeof c->dir);
    return c;
}

int osk_magic_npc_cast(OskMagic *m, const OskMagicSpell *s, u32 caster, int hand, f32 skill, const f32 origin[3],
                       const f32 dir[3], f32 hold) {
    if (!m || !s || !caster || !origin || !dir) return 0;
    OskActorValues *av = npc_av(m, caster);
    if (!av) return 0;
    const f32 cost = osk_magic_npc_cost(m, s, skill);
    const f32 mp = av->cur[OSK_AV_MAGICKA];
    if (s->cast_type != OSK_CAST_CONCENTRATION) {
        if (cost > 0.f && mp < cost) { m->st.fizzles++; return 0; }
        drain(av, cost, &m->gmst);
        f32 feet[3] = {origin[0], origin[1], origin[2]};
        for (u32 i = 0; i < m->cap_n; i++)
            if (m->cap_ids[i] == caster) memcpy(feet, m->caps[i].feet, sizeof feet);
        npc_release(m, s, caster, origin, dir, feet);
        return 1;
    }
    if (cost > 0.f && !(mp > 0.f)) { m->st.fizzles++; return 0; }
    return npc_hold(m, s, caster, hand, skill, origin, dir, hold) != NULL;
}

int osk_magic_thing_cast(OskMagic *m, const OskMagicSpell *s, u32 caster, const f32 origin[3], const f32 dir[3], f32 hold) {
    if (!m || !s || !origin || !dir) return 0;
    if (s->cast_type != OSK_CAST_CONCENTRATION) {
        npc_release(m, s, caster, origin, dir, origin);
        return 1;
    }
    OskMagicNpcCast *c = caster ? npc_hold(m, s, caster, OSK_MAGIC_HAND_RIGHT, 0.f, origin, dir, hold) : NULL;
    if (c) c->thing = 1;
    return c != NULL;
}

void osk_magic_thing_blame(OskMagic *m, u32 caster, u32 by) {
    for (u32 i = 0; m && i < OSK_MAGIC_MAX_NPC; i++)
        if (m->npc[i].live && m->npc[i].caster == caster) m->npc[i].by = by;
}
void osk_magic_npc_aim(OskMagic *m, u32 caster, int hand, const f32 origin[3], const f32 dir[3], f32 left) {
    if (!m) return;
    for (u32 i = 0; i < OSK_MAGIC_MAX_NPC; i++) {
        OskMagicNpcCast *c = &m->npc[i];
        if (!c->live || c->caster != caster || (hand >= 0 && c->hand != (u8)hand)) continue;
        if (origin) memcpy(c->origin, origin, sizeof c->origin);
        if (dir) memcpy(c->dir, dir, sizeof c->dir);
        if (left >= 0.f) c->left = left;
    }
}

void osk_magic_npc_stop(OskMagic *m, u32 caster, int hand) {
    if (!m) return;
    for (u32 i = 0; i < OSK_MAGIC_MAX_NPC; i++)
        if (m->npc[i].live && (!caster || m->npc[i].caster == caster) && (hand < 0 || m->npc[i].hand == (u8)hand))
            npc_slot_end(m, &m->npc[i]);
}

const OskMagicNpcCast *osk_magic_npc_get(const OskMagic *m, u32 caster, int hand) {
    if (!m) return NULL;
    for (u32 i = 0; i < OSK_MAGIC_MAX_NPC; i++)
        if (m->npc[i].live && m->npc[i].caster == caster && (hand < 0 || m->npc[i].hand == (u8)hand)) return &m->npc[i];
    return NULL;
}

/* One frame of every NPC's held cast: magicka per second (the NPC cost), then the stream, ward or self spell. */
static void update_npc_casts(OskMagic *m, f32 dt) {
    for (u32 i = 0; i < OSK_MAGIC_NPC_FLASH; i++)
        if (m->npc_flash[i].t > 0.f) m->npc_flash[i].t -= dt;
    for (u32 i = 0; i < OSK_MAGIC_MAX_NPC; i++) {
        OskMagicNpcCast *c = &m->npc[i];
        if (!c->live) continue;
        const OskMagicSpell *s = c->spell;
        OskActorValues *av = c->thing ? NULL : npc_av(m, c->caster);
        const f32 cost = c->thing ? 0.f : osk_magic_npc_cost(m, s, c->skill) * dt;
        if ((!av && !c->thing) || c->left <= 0.f || (cost > 0.f && av->cur[OSK_AV_MAGICKA] < cost)) { npc_slot_end(m, c); continue; }
        if (av) drain(av, cost, &m->gmst);
        const int first = c->t <= 0.f;
        c->t += dt;
        c->left -= dt;
        m->event_caster = c->caster;
        if (s->delivery == OSK_DELIVERY_SELF) {
            f32 feet[3] = {c->origin[0], c->origin[1], c->origin[2]};
            for (u32 k = 0; k < m->cap_n; k++)
                if (m->cap_ids[k] == c->caster) memcpy(feet, m->caps[k].feet, sizeof feet);
            apply_self(m, s, c->caster, dt, 0, feet, first);
            continue;
        }
        const u16 t = s->proj.form ? s->proj.type : 0;
        const f32 range = s->delivery == OSK_DELIVERY_CONTACT ? 192.f : (s->proj.range > 0.f ? s->proj.range : 1024.f);
        const f32 r = (s->proj.radius > 0.f ? s->proj.radius : 10.f) + ((t & OSK_PROJ_FLAME) ? 24.f : 0.f);
        f32 d;
        u32 id;
        const int hit = ray_target(m, s, c->caster, c->origin, c->dir, range, r, &d, &id);
        c->stream_len = d;
        if (hit >= 0) {
            f32 hp[3];
            madd(hp, c->origin, c->dir, d);
            const u32 by = id == c->by ? c->caster : c->by;
            m->event_caster = by;
            apply_ex(m, s, by, id, dt, 0, ALL_EFFECTS, hp, c->dir, id != c->last_target);
            if (id != c->last_target) flash(m, s, hp);
            c->last_target = id;
        } else {
            c->last_target = (u32)-1;
            if (s->hazard && hit == -2) {
                f32 at[3];
                madd(at, c->origin, c->dir, d);
                osk_magic_place_hazard(m, s->hazard, c->caster, s->form_id, s->fx, at, NULL, OSK_HAZARD_LEFT, 0.f, 0);
            }
        }
    }
}

/* ------------------------------------------------------------------ runes */
static void rune_blow(OskMagic *m, OskMagicRune *r) {
    r->live = 0, r->blown = 1;
    const f32 reach = r->def->blast > 0.f ? r->def->blast : r->def->proximity;
    for (u32 i = 0, n = tgt_n(m); i < n; i++) {
        u32 id;
        const OskCombatCapsule *c = tgt_at(m, r->caster, i, &id);
        if (!c) continue;
        const f32 at[3] = {c->feet[0], c->feet[1], c->feet[2] + c->height * 0.5f};
        f32 to[3] = {at[0] - r->pos[0], at[1] - r->pos[1], at[2] - r->pos[2]}, t;
        const f32 d = sqrtf(dot3(to, to));
        if (d > reach + c->radius) continue;
        for (int k = 0; k < 3; k++) to[k] = d > 1.f ? to[k] / d : (f32)(k == 2);
        if (m->hooks.raycast && d > c->radius + 16.f) {
            f32 from[3];
            madd(from, r->pos, to, 8.f);
            if (m->hooks.raycast(m->hooks.user, from, to, d - c->radius - 16.f, &t)) continue; /* behind a wall */
        }
        apply_ex(m, r->spell, r->caster, id, 1.f, r->dual, ALL_EFFECTS, at, to, 1);
        m->st.projectile_hits++;
    }
    if (!r->spell->expl) play(m, r->spell->sounds[OSK_MGEF_SND_HIT], r->pos, 0); /* (else the explosion's: the app) */
    flash(m, r->spell, r->pos);
}
static void rune_place(OskMagic *m, const OskMagicProjectile *p, const OskMagicProjDef *def, const f32 at[3]) {
    OskMagicRune *r = NULL;
    u32 of_his = 0;
    for (u32 i = 0; i < OSK_MAGIC_MAX_RUNES; i++) {
        OskMagicRune *o = &m->rune[i];
        if (o->live && o->caster == p->caster) r = o, of_his++; /* iMaxPlayerRunes 1: the one before is gone */
    }
    for (u32 i = 0; i < OSK_MAGIC_MAX_RUNES && !of_his; i++) {
        OskMagicRune *o = &m->rune[i];
        if (!r || (!o->live && r->live) || (o->live == r->live && o->serial < r->serial)) r = o;
    }
    memset(r, 0, sizeof *r);
    r->spell = p->spell, r->def = def, r->caster = p->caster, r->dual = p->dual, r->live = 1, r->serial = ++m->rune_serial;
    memcpy(r->pos, at, sizeof r->pos), memcpy(r->dir, p->dir, sizeof r->dir);
}
static void update_runes(OskMagic *m, f32 dt) {
    for (u32 k = 0; k < OSK_MAGIC_MAX_RUNES; k++) {
        OskMagicRune *r = &m->rune[k];
        if (!r->live) continue;
        r->age += dt;
        for (u32 i = 0, n = tgt_n(m); i < n; i++) {
            u32 id;
            const OskCombatCapsule *c = tgt_at(m, r->caster, i, &id);
            if (!c || (m->hooks.foe && !m->hooks.foe(m->hooks.user, r->caster, id))) continue;
            const f32 dx = c->feet[0] - r->pos[0], dy = c->feet[1] - r->pos[1], top = c->feet[2] + c->height,
                      dz = r->pos[2] < c->feet[2] ? c->feet[2] - r->pos[2] : r->pos[2] > top ? r->pos[2] - top : 0.f, near = r->def->proximity + c->radius;
            if (dx * dx + dy * dy + dz * dz > near * near) continue;
            rune_blow(m, r);
            break;
        }
    }
}

/* ------------------------------------------------------------------ projectiles */
#define CONE_GROUND_S 0.1f   /* TESV.exe fConeProjectileEnvironmentTimer, ... */
#define CONE_GROUND_U 500.f  /* ... fConeProjectileEnvironmentDistance (0x78f040) */
static void contact(OskMagic *m, const OskMagicProjectile *p, const f32 at[3], const f32 dir[3], u32 who, int world) {
    if (m->contact_n >= OSK_MAGIC_MAX_CONTACTS) return;
    OskMagicContact *c = &m->contact[m->contact_n++];
    c->spell = p->spell, c->who = who, c->caster = p->caster, c->world = (u8)world;
    memcpy(c->at, at, sizeof c->at), memcpy(c->dir, dir, sizeof c->dir);
}
/* Somebody stands between a burst and whom it would reach: bodies shelter as walls do, also the one that was struck. It looks
 * from 24 units on (fExplosionLOSBufferDistance; TESV.exe 0x791670), so whoever stands beside the struck one is in the open. */
#define BURST_LOOKS_FROM 24.f
static int sheltered(const OskMagic *m, u32 caster, u32 id, const f32 at[3], const f32 to[3], f32 dist, const f32 centre[3]) {
    f32 a[3];
    if (dist <= BURST_LOOKS_FROM) return 0;
    madd(a, at, to, BURST_LOOKS_FROM);
    for (u32 i = 0, n = tgt_n(m); i < n; i++) {
        u32 o;
        const OskCombatCapsule *c = tgt_at(m, caster, i, &o);
        if (!c || o == id) continue;
        OskCombatCapsule body = *c;
        body.radius *= 0.5f; /* (a capsule leaves room to walk past; the body in it is half as wide) */
        if (osk_combat_seg_capsule(a, centre, 0.f, &body)) return 1;
    }
    return 0;
}
/* What has an area reaches whoever is near the one, or the place, that was struck (Fireball, Ice Storm, Chain Lightning). */
static void splash(OskMagic *m, const OskMagicSpell *s, u32 caster, int dual, const f32 at[3], const f32 along[3], int struck, u32 whom) {
    f32 reach = 0.f, hp[3];
    for (u32 k = 0; k < s->effect_count; k++)
        if (!s->effects[k].skipped && s->effects[k].area > 0u) reach = fmaxf(reach, (f32)s->effects[k].area * OSK_MAGIC_FOOT);
    if (!(reach > 0.f) || s->delivery == OSK_DELIVERY_TARGET_LOCATION) return;
    memcpy(hp, at, sizeof hp);
    for (u32 ci = 0, n = tgt_n(m); struck && ci < n; ci++) { /* `at` is somewhere inside the one struck: it bursts where it touched that one */
        u32 cid;
        const OskCombatCapsule *c = tgt_at(m, caster, ci, &cid);
        if (!c || cid != whom) continue;
        const f32 x = at[0] - c->feet[0], y = at[1] - c->feet[1], l2 = along[0] * along[0] + along[1] * along[1];
        const f32 in = c->radius * c->radius - x * x - y * y, pd = x * along[0] + y * along[1];
        if (in > 0.f && l2 > 1e-3f) madd(hp, at, along, -(pd + sqrtf(pd * pd + l2 * in)) / l2);
        break;
    }
    const u32 wide = bits_if(s, 1); /* an effect without an area stays with the one that was struck */
    for (u32 ci = 0, n = tgt_n(m); ci < n; ci++) {
        u32 cid;
        const OskCombatCapsule *c = tgt_at(m, caster, ci, &cid);
        if (!c || (struck && cid == whom)) continue;
        f32 cc[3] = {c->feet[0], c->feet[1], c->feet[2] + c->height * 0.5f}, to[3] = {cc[0] - hp[0], cc[1] - hp[1], cc[2] - hp[2]}, wt = 0.f;
        const f32 dist = sqrtf(dot3(to, to));
        const f32 feet[3] = {c->feet[0] - hp[0], c->feet[1] - hp[1], c->feet[2] - hp[2]};
        if (dot3(feet, feet) >= reach * reach) continue; /* (from where one stands: TESV.exe 0x7928d0) */
        for (int k = 0; k < 3; k++) to[k] = dist > 1e-3f ? to[k] / dist : along[k];
        if (m->hooks.raycast && dist > c->radius + 8.f && m->hooks.raycast(m->hooks.user, hp, to, dist - c->radius, &wt)) continue;
        if (sheltered(m, caster, cid, hp, to, dist, cc)) continue;
        if (apply_ex(m, s, caster, cid, 1.f, dual, wide, cc, to, 1) && !struck) m->st.projectile_hits++;
    }
}
static void update_projectiles(OskMagic *m, f32 dt) {
    for (u32 pi = 0; pi < OSK_MAGIC_MAX_PROJ; pi++) {
        OskMagicProjectile *p = &m->proj[pi];
        if (!p->live) continue;
        const OskMagicSpell *s = p->spell;
        const OskMagicProjDef *pd = p->def ? p->def : &s->proj;
        p->age += dt;
        f32 v = pd->speed > 0.f ? pd->speed : 1500.f;
        if (p->kind == 1) { /* cone wave: hits every capsule the front passes inside the cone */
            f32 front = p->travelled + v * dt;
            f32 half = (pd->cone_spread > 0.f ? pd->cone_spread : 15.f) * 0.0174533f;
            for (u32 i = 0, n = tgt_n(m); i < n && p->hit_n < OSK_MAGIC_WAVE_HITS; i++) {
                u32 cid;
                const OskCombatCapsule *c = tgt_at(m, p->caster, i, &cid);
                if (!c) continue;
                f32 to[3] = {c->feet[0] - p->origin[0], c->feet[1] - p->origin[1], c->feet[2] + c->height * 0.5f - p->origin[2]};
                f32 d = sqrtf(dot3(to, to));
                if (d > front || d > p->range || d < 1.f) continue;
                f32 cosang = dot3(to, p->dir) / d, widen = asinf(c->radius < d ? c->radius / d : 1.f);
                if (cosang < cosf(half + widen)) continue;
                int seen = 0;
                for (u32 k = 0; k < p->hit_n; k++) seen |= p->hit_ids[k] == cid;
                if (seen) continue;
                p->hit_ids[p->hit_n++] = cid;
                f32 t;
                f32 n[3] = {to[0] / d, to[1] / d, to[2] / d};
                if (m->hooks.raycast && m->hooks.raycast(m->hooks.user, p->origin, n, d - c->radius, &t)) continue; /* behind a wall */
                f32 hp[3] = {c->feet[0], c->feet[1], c->feet[2] + c->height * 0.5f};
                apply_ex(m, s, p->caster, cid, 1.f, p->dual, ALL_EFFECTS, hp, n, 1);
                splash(m, s, p->caster, p->dual, hp, n, 1, cid);
                m->st.wave_hits++;
                contact(m, p, hp, n, cid, 0);
                play(m, s->sounds[OSK_MGEF_SND_HIT], hp, 0);
            }
            p->travelled = front;
            madd(p->pos, p->origin, p->dir, front);
            if ((p->below_t += dt) >= CONE_GROUND_S) { /* the ground below it */
                static const f32 down[3] = {0.f, 0.f, -1.f};
                f32 t;
                p->below_t = 0.f;
                if (m->hooks.raycast && m->hooks.raycast(m->hooks.user, p->pos, down, CONE_GROUND_U, &t)) {
                    const f32 g[3] = {p->pos[0], p->pos[1], p->pos[2] - t};
                    contact(m, p, g, p->dir, 0u, 1);
                }
            }
            if (front >= p->range) p->live = 0;
            continue;
        }
        /* missile (with gravity arc for OSK_PROJ_LOBBER) */
        const int is_lobber = (pd->type & OSK_PROJ_LOBBER) != 0;
        f32 step_dir[3] = {p->dir[0], p->dir[1], p->dir[2]};
        f32 step = v * dt;
        if (is_lobber) {
            const f32 grav = (pd->gravity > 0.f || pd->proximity > 0.f ? pd->gravity : 1.0f) * 980.f; /* (a rune flies straight) */
            p->vel[2] -= grav * dt;
            const f32 sp = sqrtf(dot3(p->vel, p->vel));
            step = sp * dt;
            if (sp > 1e-3f) {
                step_dir[0] = p->vel[0] / sp;
                step_dir[1] = p->vel[1] / sp;
                step_dir[2] = p->vel[2] / sp;
                memcpy(p->dir, step_dir, sizeof p->dir);
            }
        }
        f32 r = pd->radius > 0.f ? pd->radius : 10.f, d;
        u32 tid;
        int i = ray_target(m, s, p->caster, p->pos, step_dir, step, r, &d, &tid);
        if (i != -1) { /* actor (>= 0) or static (-2) */
            f32 hp[3];
            madd(hp, p->pos, step_dir, d);
            const u32 pc = p->caster;
            if (pd->proximity > 0.f) {
                rune_place(m, p, pd, hp);
                play(m, s->sounds[OSK_MGEF_SND_HIT], hp, 0);
                memcpy(p->pos, hp, sizeof p->pos);
                p->live = 0, p->struck = 0;
                continue;
            }
            if (i >= 0) {
                apply_ex(m, s, pc, tid, 1.f, p->dual, ALL_EFFECTS, hp, step_dir, 1);
                m->st.projectile_hits++;
            } else if (i == -2 && s->delivery == OSK_DELIVERY_TARGET_LOCATION) {
                /* TargetLocation / Rune / Summon / Hazard placement on ground/wall impact. */
                OskMagicTargetInfo none;
                memset(&none, 0, sizeof none);
                m->event_caster = pc;
                int placed = 0;
                for (u32 k = 0; k < s->effect_count; k++) {
                    const OskMagicEffect *e = &s->effects[k];
                    if (e->skipped) continue; /* asked of the caster: nobody is where it lands (Durnehviir, the soul horse, Karstaag) */
                    if (e->asks && m->hooks.holds ? !m->hooks.holds(m->hooks.user, e, pc, pc)
                                                  : (e->asks && !e->gate.on) || !osk_magic_gate_open(m, &e->gate, pc, 1u, &none)) continue;
                    f32 km, kd;
                    dual_factors(m, s, e, p->dual, &km, &kd);
                    f32 mag = e->magnitude * km;
                    if (!pc) entry_factors(m->perks, NULL, s, e, 0u, &mag, &kd);
                    if (e->archetype == OSK_MGEF_ARCH_SUMMON || e->archetype == OSK_MGEF_ARCH_SPAWN_SCRIPTED_REF) {
                        const int sum = e->archetype == OSK_MGEF_ARCH_SUMMON;
                        const f32 dur = (e->duration > 0.f ? e->duration : 60.f) * kd * (sum && !pc && !m->perks && has_perk(m, OSK_PERK_ATROMANCY) ? 2.f : 1.f);
                        emit_special(m, 0, sum ? OSK_MSPEC_SUMMON : OSK_MSPEC_SPAWN_REF, s->form_id, e->mgef, e->assoc, e->archetype, 1,
                                     p->dual, mag, dur, (f32)e->area, hp);
                    } else {
                        if (s->hazard && !placed)
                            placed = osk_magic_place_hazard(m, s->hazard, pc, s->form_id, s->fx, hp, NULL, OSK_HAZARD_PUT, e->duration * kd, p->dual);
                        emit_special(m, 0, OSK_MSPEC_HAZARD, s->form_id, e->mgef, e->assoc, e->archetype, 1, p->dual,
                                     mag, e->duration * kd, (f32)e->area, hp);
                    }
                    m->st.effects_applied++;
                    if (!pc && (!xp_by_work(e->archetype) || e->archetype == OSK_MGEF_ARCH_SUMMON)) /* a rune teaches when it goes off */
                        teach(m, s, e, 1.f, (e->duration > 0.f ? e->duration : 60.f) * kd);
                }
            }
            splash(m, s, p->caster, p->dual, hp, step_dir, i >= 0, tid);
            play(m, s->sounds[OSK_MGEF_SND_HIT], hp, 0);
            flash(m, s, hp);
            memcpy(p->pos, hp, sizeof p->pos);
            p->live = 0;
            p->struck = i == -2 ? 2 : 1, p->struck_who = i >= 0 ? tid : 0u;
            continue;
        }
        madd(p->pos, p->pos, step_dir, step);
        p->travelled += step;
        if (p->travelled >= p->range || p->age > 8.f) p->live = 0;
    }
}

/* ------------------------------------------------------------------ active effects */
static void recount_active(OskMagic *m) {
    u32 n = 0;
    memset(m->bucket, 0, sizeof m->bucket);
    for (u32 i = 0; i < OSK_MAGIC_MAX_ACTIVE; i++)
        if (m->active[i].remaining > 0.f) m->bucket[bucket_of(m->active[i].target)]++, n++;
    m->active_n = n;
}

#define LONG_STEP 30.f /* that much at once is time nobody lived through (osk_magic_time_passes): a cloak reaches nobody in it */
static void update_active(OskMagic *m, const OskMagicFrameIn *in, f32 wdt) {
    u32 n = 0;
    m->st.active = 0;
    if (!m->active_n) return;
    for (u32 i = 0, left = m->active_n; i < OSK_MAGIC_MAX_ACTIVE && left; i++) {
        OskMagicActive *a = &m->active[i];
        if (a->remaining <= 0.f) continue;
        left--;
        m->event_caster = a->caster;
        const f32 step = a->target ? wdt : in->dt, dt = step < a->remaining ? step : a->remaining;
        if (a->kind == OSK_MAGIC_ACT_LIGHT) {
            a->remaining -= step;
            if (a->target == 0) { /* Candlelight orb: beside and above the caster's head ([ASSUMED] eye + 30 units) */
                f32 fx = sinf(in->caster_heading), fy = cosf(in->caster_heading);
                f32 eye = in->caster_height > 0.f ? in->caster_height : 120.f;
                f32 want[3] = {in->caster_pos[0] + fx * m->gmst.light_forward + fy * m->gmst.light_side,
                               in->caster_pos[1] + fy * m->gmst.light_forward - fx * m->gmst.light_side,
                               in->caster_pos[2] + eye + 30.f};
                f32 k = in->dt * 6.f > 1.f ? 1.f : in->dt * 6.f;
                f32 dx = want[0] - m->light_pos[0], dy = want[1] - m->light_pos[1], dz = want[2] - m->light_pos[2];
                if (dx * dx + dy * dy + dz * dz <= 400.f * 400.f) m->light_pos[0] += dx * k, m->light_pos[1] += dy * k, m->light_pos[2] += dz * k;
                else memcpy(m->light_pos, want, sizeof want); /* teleport / first frame */
            }
            n++;
            continue;
        }
        if (a->kind == OSK_MAGIC_ACT_RECOVER) {
            a->remaining -= step;
            if (a->remaining <= 0.f) end_active_slot(m, a);
            else n++;
            continue;
        }
        if (a->kind == OSK_MAGIC_ACT_STATUS) {
            a->remaining -= step;
            if (a->remaining <= 0.f) end_active_slot(m, a);
            else n++;
            continue;
        }
        if (a->kind == OSK_MAGIC_ACT_CLOAK) {
            a->remaining -= step;
            /* the wearer's feet: the player's, or an NPC's capsule (Flame Cloak on a mage) */
            const f32 *at = a->target == 0 ? in->caster_pos : NULL;
            for (u32 ci = 0; !at && ci < m->cap_n; ci++)
                if (m->cap_ids[ci] == a->target) at = m->caps[ci].feet;
            /* Every half second its own spell (MGEF associated item) reaches everybody around: 0x65a950, 0x65a6b0. Whoever
             * runs the module casts it (CLOAK_TICK), after this loop: it may start effects. */
            if (at && dt > 0.f && step < LONG_STEP && (a->second_w -= dt) <= 0.f) {
                a->second_w = CLOAK_EVERY;
                const f32 r2 = a->area * a->area;
                for (u32 ci = 0, nt = tgt_n(m); ci < nt; ci++) {
                    u32 cid;
                    const OskCombatCapsule *cc = tgt_at(m, a->target, ci, &cid);
                    if (!cc) continue;
                    const f32 dx = cc->feet[0] - at[0], dy = cc->feet[1] - at[1], dz = cc->feet[2] - at[2];
                    OskMagicTargetInfo cti;
                    memset(&cti, 0, sizeof cti);
                    if (dx * dx + dy * dy + dz * dz > r2 || !m->hooks.target || !m->hooks.target(m->hooks.user, cid, &cti) || !cti.av || cti.dead)
                        continue;
                    m->event_caster = a->target;
                    emit_special(m, cid, OSK_MSPEC_CLOAK_TICK, a->spell, a->mgef, a->assoc, a->archetype, 1, 0, CLOAK_EVERY, CLOAK_EVERY, a->area,
                                 cc->feet);
                }
            }
            if (a->remaining > 0.f) n++;
            else a->remaining = 0.f;
            continue;
        }
        OskMagicTargetInfo ti;
        memset(&ti, 0, sizeof ti);
        if (!m->hooks.target || !m->hooks.target(m->hooks.user, a->target, &ti) || !ti.av || ti.dead) {
            a->remaining = 0.f;
            continue;
        }
        OskMagicHitEvent ev;
        memset(&ev, 0, sizeof ev);
        ev.spell = a->spell, ev.mgef = a->mgef, ev.hostile = a->hostile, ev.caster = a->caster; /* (whose burn it is: not the player's) */
        if (a->kind == OSK_MAGIC_ACT_TAPER) {
            f32 amt = a->rate * (dt < a->remaining ? 1.f - powf(1.f - dt / a->remaining, a->second_w + 1.f) : 1.f);
            a->rate -= amt;
            ev.damage = hurt(&ti, a->target, a->caster, a->av, amt, &ev.killed);
            m->st.damage_dealt += amt;
        } else if (a->rate < 0.f) {
            f32 amt = -a->rate * dt;
            ev.damage = hurt(&ti, a->target, a->caster, a->av, amt, &ev.killed);
            if (a->second_av != 255) hurt(&ti, a->target, a->caster, a->second_av, amt * a->second_w, NULL);
            m->st.damage_dealt += amt;
        } else {
            ev.restored = heal(&ti, a->av, a->rate * dt);
            if (a->av == OSK_AV_HEALTH) m->st.healed += ev.restored;
        }
        a->remaining -= step;
        if (m->hooks.hit && (ev.damage > 0.f || ev.killed)) m->hooks.hit(m->hooks.user, a->target, &ev);
        if (a->remaining > 0.f) n++;
    }
    m->st.active = n;
    if (n != m->active_n) recount_active(m);
}

/* Telekinesis and Vampiric Grip last as long as their spell keeps asking for them; trails, shakes and night eye fade. */
static void update_links(OskMagic *m, f32 dt) {
    if (m->tk.held) {
        if (!m->tk.fresh) { /* let go: it flies where the caster looks */
            m->tk.held = 0;
            OskMagicSpell s;
            s.form_id = m->tk.spell;
            m->event_caster = 0;
            special_at(m, m->tk.ref, OSK_MSPEC_TELEKINESIS, &s, m->tk.mgef, OSK_MGEF_ARCH_TELEKINESIS, 0, m->tk.dual, 0.f, m->tk.dist,
                       m->tk.pos, m->tk.dir, m->tk.speed, m->tk.damage);
        }
        m->tk.fresh = 0;
    }
    if (m->grip.held) {
        m->event_caster = 0;
        if (!m->grip.fresh) grip_release(m, 1);
        m->grip.fresh = 0;
    }
    if (m->guide.remaining > 0.f) {
        m->guide.remaining -= dt;
        if (m->guide.remaining <= 0.f) {
            m->guide.remaining = 0.f;
            m->guide.n = 0;
            OskMagicSpell s;
            s.form_id = m->guide.spell;
            m->event_caster = 0;
            special_at(m, 0, OSK_MSPEC_GUIDE, &s, 0, OSK_MGEF_ARCH_GUIDE, 0, 0, 0.f, 0.f, NULL, NULL, 0.f, 0.f);
        }
    }
    if (m->concussion.t > 0.f) m->concussion.t = m->concussion.t > dt ? m->concussion.t - dt : 0.f;
    const f32 want = osk_magic_has_status(m, 0, OSK_MGEF_ARCH_NIGHT_EYE) ? 1.f : 0.f, step = dt / OSK_MAGIC_NIGHT_EYE_FADE_S;
    if (m->night_eye < want) m->night_eye = m->night_eye + step > 1.f ? 1.f : m->night_eye + step;
    else if (m->night_eye > want) m->night_eye = m->night_eye - step < 0.f ? 0.f : m->night_eye - step;
    m->links = m->tk.held || m->grip.held || m->guide.remaining > 0.f || m->concussion.t > 0.f || m->night_eye > 0.f || want > 0.f;
}

/* Ground hazards: each applies its spell to whoever stands in it, every interval. */
static void update_hazards(OskMagic *m, f32 dt) {
    u32 live = 0;
    for (u32 i = 0; i < OSK_MAGIC_MAX_HAZARDS; i++) {
        OskMagicHazard *h = &m->hazard[i];
        if (!h->live) continue;
        h->remaining -= dt;
        if (h->remaining <= 0.f) { hazard_over(m, h); continue; }
        live++;
        h->tick -= dt;
        if (h->tick > 0.f) continue;
        h->tick += h->def->interval > 0.05f ? h->def->interval : 0.3f;
        if (h->tick < 0.f) h->tick = 0.f;
        const OskMagicSpell *s = &h->def->payload;
        if (!s->effect_count) continue;
        int hostile = 0;
        for (u32 k = 0; k < s->effect_count; k++) hostile |= !s->effects[k].skipped && (s->effects[k].flags & OSK_MGEF_F_HOSTILE);
        const f32 *cp = m->caster_pos;
        for (u32 ci = 0; ci <= m->cap_n; ci++) {
            const int player = ci == m->cap_n; /* never burnt by one's own wall, but healed in one's own circle */
            if (player ? (hostile && h->caster == 0) : (h->def->flags & OSK_HAZD_F_PLAYER_ONLY) != 0) continue;
            const f32 *ft = player ? cp : m->caps[ci].feet;
            const f32 dx = ft[0] - h->pos[0], dy = ft[1] - h->pos[1], dz = ft[2] - h->pos[2];
            if (dx * dx + dy * dy + dz * dz > h->radius * h->radius) continue; /* TESV.exe 0x796350: from place to place */
            const f32 at[3] = {ft[0], ft[1], ft[2] + 32.f}, up[3] = {0.f, 0.f, 1.f};
            const u32 id = player ? 0u : m->cap_ids[ci];
            if (id && id == h->caster) continue;
            if (hostile && h->caster != OSK_MAGIC_NOBODY && m->hooks.foe && !m->hooks.foe(m->hooks.user, h->caster, id)) continue; /* no friend's */
            apply_ex(m, s, h->caster, id, 1.f, 0, ALL_EFFECTS, at, up, 0);
        }
    }
    m->hazard_n = live;
}

#define MAX_STEP_S 86400.f /* a day in one step ends whatever runs */
static void update_shaders(OskMagic *m, f32 dt) {
    u32 n = 0;
    for (u32 i = 0; i < OSK_MAGIC_MAX_SHADERS; i++) {
        OskMagicShader *h = &m->shader[i];
        if (h->remaining <= 0.f) continue;
        h->age += dt;
        h->remaining -= dt;
        if (h->remaining > 0.f) n++;
    }
    m->shader_n = n;
}

void osk_magic_time_passes(OskMagic *m, f32 seconds) {
    if (!(seconds > 0.f)) return;
    if (seconds > MAX_STEP_S) seconds = MAX_STEP_S;
    waits_pass(m, seconds);
    OskMagicFrameIn in;
    memset(&in, 0, sizeof in);
    in.dt = seconds;
    in.caster_heading = m->caster_heading;
    memcpy(in.caster_pos, m->caster_pos, sizeof in.caster_pos);
    update_active(m, &in, seconds);
    for (u32 i = 0; i < OSK_MAGIC_MAX_HAZARDS; i++)
        if (m->hazard[i].live && m->hazard[i].remaining > 0.f) m->hazard[i].remaining = m->hazard[i].remaining > seconds ? m->hazard[i].remaining - seconds : 1e-5f; /* (the next update ends it) */
    if (m->shader_n) update_shaders(m, seconds);
}

void osk_magic_update(OskMagic *m, const OskMagicFrameIn *in) {
    u64 t0 = osk_time_us();
    OskMagicFrameIn capped;
    if (!(in->dt >= 0.f && in->dt <= MAX_STEP_S)) {
        capped = *in;
        capped.dt = osk_f32_in(in->dt, 0.f, MAX_STEP_S);
        in = &capped;
    }
    memset(m->flash, 0, sizeof m->flash);
    m->ready = in->ready;
    m->in_combat = in->in_combat;
    m->underwater = in->underwater;
    m->detected = in->detected;
    m->caster_heading = in->caster_heading;
    memcpy(m->caster_pos, in->caster_pos, sizeof m->caster_pos);
    m->restoration_mag_pct = in->restoration_mag_pct;
    m->illusion_mag_pct = in->illusion_mag_pct;
    m->interior = in->interior;
    memcpy(m->aim_origin, in->aim_origin, sizeof m->aim_origin);
    m->aim_past = fmaxf(0.f, (in->caster_pos[0] - in->aim_origin[0]) * in->aim_dir[0] + (in->caster_pos[1] - in->aim_origin[1]) * in->aim_dir[1] +
                             (in->caster_pos[2] + in->caster_height - in->aim_origin[2]) * in->aim_dir[2]);
    memcpy(m->aim_dir, in->aim_dir, sizeof m->aim_dir);
    m->dt = in->dt;
    if (in->dt > 0.f) {
        for (int h = 0; h < OSK_MAGIC_HANDS; h++) {
            if (m->hand[h].beam_flash_t > 0.f) {
                m->hand[h].beam_flash_t -= in->dt;
                if (m->hand[h].beam_flash_t < 0.f) m->hand[h].beam_flash_t = 0.f;
            }
        }
        /* Dual-casting detection: same spell in both hands + school Dual Casting perk + both triggers within DUAL_SYNC_WINDOW. */
        if (!m->dual_cast && in->ready && osk_magic_can_dual_cast(m)) {
            const int h0 = in->held[0] != 0, h1 = in->held[1] != 0;
            const int p0 = h0 && !m->hand[0].held, p1 = h1 && !m->hand[1].held;
            if (m->dual_sync_hand >= 0) {
                m->dual_sync_t += in->dt;
                if (m->dual_sync_t > DUAL_SYNC_WINDOW || !in->held[m->dual_sync_hand]) m->dual_sync_hand = -1;
            }
            const int both_fresh = (p0 && p1) || (m->dual_sync_hand == 0 && p1) || (m->dual_sync_hand == 1 && p0) ||
                                   (h0 && h1 && m->hand[0].state == OSK_MAGIC_ST_IDLE && m->hand[1].state == OSK_MAGIC_ST_IDLE &&
                                    (m->hand[0].want_cast || m->hand[1].want_cast));
            if (both_fresh) {
                const OskMagicSpell *s = m->hand[0].spell;
                const int conc = s->cast_type == OSK_CAST_CONCENTRATION;
                const f32 cost = in->free ? 0.f : osk_magic_spell_cost(m, s, skill_of(s, in)) * dual_cost_mult(m) + m->gmst.dual_cost_base;
                const f32 mp = in->caster_av ? in->caster_av->cur[OSK_AV_MAGICKA] : 1e9f;
                if (!(cost > 0.f) || (mp >= (conc ? cost * 0.1f : cost) && mp > 0.f)) {
                    const int was_casting = conc && (m->hand[0].state == OSK_MAGIC_ST_CASTING || m->hand[1].state == OSK_MAGIC_ST_CASTING);
                    u32 keep_voice = 0, keep_sndr = 0;
                    f32 keep_cast_t = 0.f;
                    if (was_casting) {
                        keep_voice = m->hand[0].loop_voice ? m->hand[0].loop_voice : m->hand[1].loop_voice;
                        keep_cast_t = m->hand[0].cast_t > m->hand[1].cast_t ? m->hand[0].cast_t : m->hand[1].cast_t;
                        keep_sndr = m->hand[0].loop_voice ? m->hand[0].loop_sndr : m->hand[1].loop_sndr;
                        if (m->hand[0].loop_voice) stop_loop(m, &m->hand[1]); /* (two of them: one goes on) */
                        m->hand[0].loop_voice = m->hand[1].loop_voice = m->hand[1].loop_sndr = 0;
                    } else {
                        stop_loop(m, &m->hand[0]);
                        stop_loop(m, &m->hand[1]);
                    }
                    m->dual_cast = 1;
                    m->dual_sync_hand = -1;
                    for (int h = 0; h < OSK_MAGIC_HANDS; h++) {
                        m->hand[h].state = was_casting ? OSK_MAGIC_ST_CASTING : OSK_MAGIC_ST_CHARGING;
                        m->hand[h].dual = 1;
                        m->hand[h].want_cast = 0;
                        m->hand[h].t = 0.f;
                        m->hand[h].cast_t = was_casting ? keep_cast_t : 0.f;
                        m->hand[h].last_target = 0;
                    }
                    if (was_casting) m->hand[0].loop_voice = keep_voice, m->hand[0].loop_sndr = keep_sndr;
                    else if (!conc) play(m, s->sounds[OSK_MGEF_SND_CHARGE], in->hand[0], 0);
                }
            } else if (p0 && !h1 && (m->hand[0].state == OSK_MAGIC_ST_IDLE || m->hand[0].state == OSK_MAGIC_ST_RELEASE)) {
                m->dual_sync_hand = 0;
                m->dual_sync_t = 0.f;
            } else if (p1 && !h0 && (m->hand[1].state == OSK_MAGIC_ST_IDLE || m->hand[1].state == OSK_MAGIC_ST_RELEASE)) {
                m->dual_sync_hand = 1;
                m->dual_sync_t = 0.f;
            }
        } else if (!osk_magic_can_dual_cast(m)) {
            m->dual_sync_hand = -1;
        }
        m->ward_active = 0;
        m->ward_broken = 0;
        if (!m->dual_cast) m->both_hands = (u8)osk_magic_two_handed(m);
        if (m->both_hands && !m->dual_cast) start_both_hands(m, in);
        if (m->dual_cast) update_dual_hands(m, in);
        else if (!m->both_hands) for (int h = 0; h < OSK_MAGIC_HANDS; h++) update_hand(m, h, in);
        if (!m->ward_active) m->ward_power = m->ward_max = m->ward_wait = 0.f;
        if (m->links) update_links(m, in->dt);
        teach_waiting(m, in->dt);
        update_shout(m, in);
        const f32 wdt = in->dt * (in->world > 0.f ? in->world : 1.f); /* the world's */
        update_npc_casts(m, wdt);
        update_projectiles(m, wdt);
        update_active(m, in, wdt);
        update_runes(m, wdt);
        if (m->hazard_wait > 0.f) m->hazard_wait -= wdt;
        if (m->hazard_n) update_hazards(m, wdt);
        if (m->shader_n) update_shaders(m, wdt);
    }
    voices_frame(m);
    u32 live = 0;
    for (u32 i = 0; i < OSK_MAGIC_MAX_PROJ; i++) live += m->proj[i].live;
    m->st.live_projectiles = live;
    m->st.update_us = (u32)(osk_time_us() - t0);
}

/* ------------------------------------------------------------------ lights */
static u32 push_light(f32 (*out)[8], u32 n, u32 cap, const f32 p[3], const OskMagicLightDef *l, f32 scale) {
    if (n >= cap || !l || l->radius <= 0.f) return n;
    out[n][0] = p[0], out[n][1] = p[1], out[n][2] = p[2], out[n][3] = l->radius * scale;
    out[n][4] = l->rgb[0], out[n][5] = l->rgb[1], out[n][6] = l->rgb[2], out[n][7] = 0.f;
    return n + 1;
}

u32 osk_magic_lights(const OskMagic *m, f32 (*out)[8], u32 cap) {
    u32 n = 0;
    for (u32 i = 0; i < OSK_MAGIC_MAX_ACTIVE; i++) /* Light effects first (Candlelight lights the scene) */
        if (m->active[i].remaining > 0.f && m->active[i].kind == OSK_MAGIC_ACT_LIGHT && m->active[i].target == 0) {
            n = push_light(out, n, cap, m->light_pos, &m->active[i].light, 1.f);
            break;
        }
    for (u32 i = 0; i < OSK_MAGIC_MAX_PROJ; i++)
        if (m->proj[i].live && m->proj[i].kind == 0) n = push_light(out, n, cap, m->proj[i].pos, m->proj[i].def ? &m->proj[i].def->light : &m->proj[i].spell->proj.light, 1.f);
    for (u32 i = 0; m->hazard_n && i < OSK_MAGIC_MAX_HAZARDS; i++) { /* LightSpellHazard.nif: AttachLight floats 32 above what it lies on */
        const OskMagicHazard *h = &m->hazard[i];
        if (!h->live || h->def->light.radius <= 0.f) continue;
        f32 at[3];
        madd(at, h->pos, h->normal, 32.f);
        n = push_light(out, n, cap, at, &h->def->light, 1.f);
    }
    if (osk_magic_converged(m) && m->hand[0].state != OSK_MAGIC_ST_IDLE) {
        const OskMagicCaster *c = &m->hand[0];
        if (c->state == OSK_MAGIC_ST_CASTING && c->stream_len > 0.f && c->spell->proj.light.radius > 0.f) {
            f32 mid[3];
            madd(mid, m->dual_origin, m->dual_dir, c->stream_len * 0.5f);
            n = push_light(out, n, cap, mid, &c->spell->proj.light, 1.15f);
        } else {
            n = push_light(out, n, cap, m->dual_origin, &c->spell->hand_light, 2.2f);
        }
    } else {
        for (int h = 0; h < OSK_MAGIC_HANDS; h++) {
            const OskMagicCaster *c = &m->hand[h];
            if (!c->spell || c->state == OSK_MAGIC_ST_IDLE) continue;
            if (c->state == OSK_MAGIC_ST_CASTING && c->stream_len > 0.f && c->spell->proj.light.radius > 0.f) {
                f32 mid[3]; /* stream light half way along the flames / beam */
                madd(mid, c->origin, c->dir, c->stream_len * 0.5f);
                n = push_light(out, n, cap, mid, &c->spell->proj.light, 1.f);
            } else {
                n = push_light(out, n, cap, c->origin, &c->spell->hand_light, 2.f); /* hand lights are tiny (30-50 u) */
            }
        }
    }
    return n;
}

f32 osk_magic_light_remaining(const OskMagic *m, u32 *spell) {
    for (u32 i = 0; i < OSK_MAGIC_MAX_ACTIVE; i++)
        if (m->active[i].remaining > 0.f && m->active[i].kind == OSK_MAGIC_ACT_LIGHT && m->active[i].target == 0) {
            if (spell) *spell = m->active[i].spell;
            return m->active[i].remaining;
        }
    if (spell) *spell = 0;
    return 0.f;
}

void osk_magic_restore_light(OskMagic *m, const OskMagicSpell *s, f32 remaining) {
    if (!s || remaining <= 0.f) return;
    for (u32 k = 0; k < s->effect_count; k++) {
        if (s->effects[k].archetype != OSK_MGEF_ARCH_LIGHT) continue;
        OskMagicActive *a = start_active(m, s, &s->effects[k], 0, 0, OSK_MAGIC_ACT_LIGHT, -1, s->effects[k].magnitude, NULL);
        a->remaining = remaining;
        a->light = s->effect_light;
        m->light_pos[0] = m->light_pos[1] = m->light_pos[2] = -1e9f; /* snaps next update */
        return;
    }
}

/* ------------------------------------------------------------------ save blob ('MAGC') */
typedef struct MagicSaveV1 {
    u32 version;
    u32 equipped[OSK_MAGIC_HANDS];
    u32 shout;
    u32 words_known;
    f32 shout_cooldown;
    u32 shout_level_last;
    u32 light_spell;
    f32 light_remaining;
    u32 known_count;
    u32 known[OSK_MAGIC_SAVE_KNOWN_V1];
} MagicSaveV1;

void osk_magic_save_fill(const OskMagic *m, const u32 *known, u32 known_n, OskMagicSave *out) {
    memset(out, 0, sizeof *out);
    out->version = OSK_MAGIC_SAVE_VERSION;
    for (int h = 0; h < OSK_MAGIC_HANDS; h++) out->equipped[h] = m->hand[h].spell ? m->hand[h].spell->form_id : 0;
    out->shout = m->shout ? m->shout->form_id : 0;
    out->words_known = m->shout ? m->words_known : 0;
    out->shout_cooldown = m->shout_cooldown > 0.f ? m->shout_cooldown : 0.f;
    out->shout_level_last = m->shout_level_last;
    out->light_remaining = osk_magic_light_remaining(m, &out->light_spell);
    if (known)
        for (u32 i = 0; i < known_n && out->known_count < OSK_MAGIC_SAVE_KNOWN; i++)
            if (known[i]) out->known[out->known_count++] = known[i];
    for (u32 i = 0; i < OSK_MAGIC_MAX_ACTIVE * 2u && out->active_count < OSK_MAGIC_SAVE_ACTIVE; i++) { /* the player's first */
        const OskMagicActive *a = &m->active[i % OSK_MAGIC_MAX_ACTIVE];
        if (a->remaining <= 0.f || a->kind == OSK_MAGIC_ACT_LIGHT || (a->target != 0) != (i >= OSK_MAGIC_MAX_ACTIVE)) continue;
        OskMagicSavedEffect *se = &out->active[out->active_count++];
        se->target = a->target;
        se->spell = a->spell;
        se->mgef = a->mgef;
        se->assoc = a->assoc;
        se->kind = a->kind;
        se->av = a->av;
        se->second_av = a->second_av;
        se->hostile = a->hostile;
        se->archetype = a->archetype;
        se->pad[0] = a->spell_type, se->pad[1] = a->peak;
        se->skyrim_av = a->skyrim_av;
        se->resist_av = a->resist_av;
        se->rate = a->rate;
        se->second_w = a->second_w;
        se->remaining = a->remaining;
        se->area = a->area;
        OskMagicSavedSource *so = &out->source[out->active_count - 1u];
        so->caster = a->caster, so->cost = a->cost, so->magnitude = a->magnitude;
        memcpy(so->keywords, a->keywords, sizeof so->keywords);
        so->keyword_n = a->keyword_n, so->need = a->need, so->deny = a->deny, so->known = 1;
    }
}

static int in_range(f32 v, f32 lim) { return v >= -lim && v <= lim; } /* NaN is not */

int osk_magic_save_parse(const void *data, u32 size, OskMagicSave *out) {
    if (!data || size < 4u) return 0;
    u32 ver = 0;
    memcpy(&ver, data, 4);
    if (ver == OSK_MAGIC_SAVE_VERSION_V1) {
        if (size < sizeof(MagicSaveV1)) return 0;
        MagicSaveV1 v1;
        memcpy(&v1, data, sizeof v1);
        if (v1.known_count > OSK_MAGIC_SAVE_KNOWN_V1 || v1.words_known > 3 || v1.shout_level_last > 3) return 0;
        if (!(v1.shout_cooldown >= 0.f && v1.shout_cooldown < 1e5f) ||
            !(v1.light_remaining >= 0.f && v1.light_remaining < 1e5f))
            return 0;
        memset(out, 0, sizeof *out);
        out->version = OSK_MAGIC_SAVE_VERSION;
        for (int h = 0; h < OSK_MAGIC_HANDS; h++) out->equipped[h] = v1.equipped[h];
        out->shout = v1.shout;
        out->words_known = v1.words_known;
        out->shout_cooldown = v1.shout_cooldown;
        out->shout_level_last = v1.shout_level_last;
        out->light_spell = v1.light_spell;
        out->light_remaining = v1.light_remaining;
        out->known_count = v1.known_count;
        memcpy(out->known, v1.known, v1.known_count * sizeof(u32));
        return 1;
    }
    if (ver != OSK_MAGIC_SAVE_VERSION || (size < sizeof *out && size != offsetof(OskMagicSave, source))) return 0;
    OskMagicSave s;
    memset(&s, 0, sizeof s); /* saves before `source` end there */
    memcpy(&s, data, size < sizeof s ? offsetof(OskMagicSave, source) : sizeof s);
    if (s.known_count > OSK_MAGIC_SAVE_KNOWN || s.active_count > OSK_MAGIC_SAVE_ACTIVE ||
        s.words_known > 3 || s.shout_level_last > 3)
        return 0;
    if (!(s.shout_cooldown >= 0.f && s.shout_cooldown < 1e5f) ||
        !(s.light_remaining >= 0.f && s.light_remaining < 1e5f))
        return 0;
    for (u32 i = 0; i < s.active_count; i++) {
        const OskMagicSavedEffect *se = &s.active[i];
        if (!(se->remaining > 0.f && se->remaining < 1e6f) || se->kind > OSK_MAGIC_ACT_CLOAK) return 0;
        const int vital = se->av < OSK_AV_COUNT, timed = se->kind == OSK_MAGIC_ACT_VALUE || se->kind == OSK_MAGIC_ACT_TAPER;
        if ((!vital && (timed || se->av != 255)) || (se->second_av >= OSK_AV_COUNT && se->second_av != 255)) return 0;
        if (!in_range(se->rate, MAX_AMOUNT) || !in_range(se->second_w, MAX_AMOUNT) || !in_range(se->area, MAX_AMOUNT)) return 0;
        OskMagicSavedSource *so = &s.source[i];
        if (so->known > 1 || so->keyword_n > OSK_MAGIC_EFFECT_KW || !in_range(so->cost, MAX_AMOUNT) || !in_range(so->magnitude, MAX_AMOUNT)) return 0;
    }
    *out = s;
    return 1;
}

void osk_magic_save_apply(OskMagic *m, const OskMagicSave *s, const OskMagicSpell *light_spell) {
    m->shout_cooldown = 0.f;
    memset(m->waits, 0, sizeof m->waits); /* (the caller sets the powers' it saved) */
    m->shout_level_last = 0;
    m->shout_hold = 0.f;
    if (m->shout && s->shout == m->shout->form_id && s->shout_level_last >= 1 && s->shout_level_last <= 3) {
        f32 rec = m->shout->recovery[s->shout_level_last - 1];
        m->shout_level_last = (u8)s->shout_level_last;
        m->shout_cooldown = s->shout_cooldown < rec ? s->shout_cooldown : rec;
    }
    /* Clear all existing active effects (reversing any active RECOVER modifiers first). */
    for (u32 i = 0; i < OSK_MAGIC_MAX_ACTIVE; i++) {
        if (m->active[i].remaining > 0.f) end_active_slot(m, &m->active[i]);
        memset(&m->active[i], 0, sizeof m->active[i]);
    }
    recount_active(m);
    osk_magic_place_left(m);
    memset(m->hazard, 0, sizeof m->hazard);
    memset(m->shader, 0, sizeof m->shader);
    memset(&m->tk, 0, sizeof m->tk);
    memset(&m->grip, 0, sizeof m->grip);
    memset(&m->guide, 0, sizeof m->guide);
    memset(&m->concussion, 0, sizeof m->concussion);
    memset(m->proj, 0, sizeof m->proj); /* what was in the air, and what others were casting */
    osk_magic_npc_stop(m, 0, -1);
    m->hazard_n = m->shader_n = 0;
    m->night_eye = 0.f;
    m->links = 0;
    if (light_spell && light_spell->form_id == s->light_spell && s->light_remaining > 0.f)
        osk_magic_restore_light(m, light_spell, s->light_remaining);
    for (u32 i = 0; i < s->active_count && i < OSK_MAGIC_SAVE_ACTIVE; i++) {
        const OskMagicSavedEffect *se = &s->active[i];
        if (se->remaining <= 0.f || se->kind == OSK_MAGIC_ACT_LIGHT) continue;
        OskMagicActive *a = active_find_or_alloc(m, se->target, se->mgef, se->kind, se->skyrim_av,
                                                 se->archetype == OSK_MGEF_ARCH_PEAK_VALUE_MOD ? se->spell : 0u);
        a->target = se->target;
        a->spell = se->spell;
        a->mgef = se->mgef;
        a->assoc = se->assoc;
        a->kind = se->kind;
        a->av = se->av;
        a->second_av = se->second_av;
        a->hostile = se->hostile;
        a->archetype = se->archetype;
        a->skyrim_av = se->skyrim_av;
        a->resist_av = se->resist_av;
        a->rate = se->rate;
        a->second_w = se->second_w;
        a->remaining = se->remaining;
        a->area = se->area;
        a->spell_type = se->pad[0];
        a->peak = (u8)(se->pad[1] == 1u && a->kind == OSK_MAGIC_ACT_RECOVER);
        a->magnitude = fabsf(a->peak ? a->second_w : a->rate);
        const OskMagicSavedSource *so = &s->source[i];
        if (so->known) {
            a->caster = so->caster, a->cost = so->cost, a->magnitude = so->magnitude;
            memcpy(a->keywords, so->keywords, sizeof a->keywords);
            a->keyword_n = so->keyword_n, a->need = so->need, a->deny = so->deny;
        }
        if (a->kind == OSK_MAGIC_ACT_STATUS && a->archetype == OSK_MGEF_ARCH_NIGHT_EYE && a->target == 0) m->links = 1;
        if (a->kind == OSK_MAGIC_ACT_RECOVER) a->rate = shift_av(m, a->target, a->skyrim_av, a->rate, 0);
    }
    for (u32 i = 0; i < OSK_MAGIC_MAX_ACTIVE; i++) /* a full save may have left out the strongest of a group */
        if (m->active[i].remaining > 0.f && m->active[i].peak)
            peak_settle(m, m->active[i].target, m->active[i].assoc, m->active[i].skyrim_av, 0.f, NULL);
}
