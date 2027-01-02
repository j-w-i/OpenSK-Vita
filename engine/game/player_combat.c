/* Player combat: see player_combat.h (Agent G1). */
#include "game/player_combat.h"

#include <math.h>
#include <string.h>

#include "game/combat_perks.h"
#include "game/num.h"
#include "game/rec_lookup.h"

#define REVIVE_S 6.0f /* debug_auto_revive: the player gets back up after this */

void osk_pcombat_init(OskPlayerCombat *pc) {
    memset(pc, 0, sizeof *pc);
    osk_av_init(&pc->av, 100.f, 100.f, 100.f);
    osk_av_set_combat_health_regen(&pc->av, 0.7f); /* NPC_ Player's PCHealRateCombat ability (AbFortifyHealRateCombat 0.7) */
    pc->weapon.weapon_damage = 7.f; /* Iron Sword (WEAP 00012EB7) until the records override it */
    pc->weapon.skill = 15.f;        /* One-handed at character creation (Nord: 15 + racial boost; overridden by the app) */
    pc->weapon.stagger = 0.75f;     /* Iron Sword WEAP DNAM stagger */
    pc->weapon_weight = 9.f;
    pc->weapon_reach = 1.f;
    pc->equip_weight = 9.f;
    pc->def.block_skill = 15.f;
    pc->def.shield = 1;
    pc->def.shield_base_ar = 20.f;  /* Iron Shield base AR until overridden */
    pc->def.weapon_base_dmg = 7.f;
    pc->power_hold_s = 0.3f;
    pc->combat_t = 1e9f;
    pc->death_cam_s = 5.f; /* fPlayerDeathReloadTime */
    pc->time_scale = 1.0f;
    pc->eagle_stamina_dps = 10.0f;
}

f32 osk_pcombat_bow_power(f32 draw_time, f32 bow_speed) {
    static OskRecGmstCache c[3];
    const f32 least = osk_rec_gmst_f32_cached(&c[0], "fArrowMinPower", OSK_BOW_MIN_POWER);
    const f32 from = osk_rec_gmst_f32_cached(&c[1], "fArrowBowMinTime", OSK_BOW_MIN_S);
    const f32 full = osk_rec_gmst_f32_cached(&c[2], "fBowDrawTime", OSK_BOW_DRAW_S);
    if (!isfinite(draw_time)) return least;
    f32 t = draw_time - from;
    if (t <= 0.f) return least;
    f32 spd = (isfinite(bow_speed) && bow_speed > 0.05f) ? bow_speed : 1.0f;
    f32 max_span = (full - from) / spd;
    if (t >= max_span) return 1.0f;
    return least + (1.0f - least) * (t / max_span);
}

OskHit osk_pcombat_make_bash_hit(const OskPlayerCombat *pc, int power_bash, const OskCombatGmst *g) {
    OskHit h;
    memset(&h, 0, sizeof h);
    if (!pc) return h;
    static OskCombatGmst d;
    if (!g) {
        if (!(d.shield_bash_max > 0.f)) osk_combat_gmst_defaults(&d);
        g = &d;
    }
    const int shield = pc->def.shield && !pc->ranged;
    h.kind = OSK_HIT_BASH;
    h.power = (u8)(power_bash != 0);
    h.weapon_damage = osk_combat_bash_damage(shield, shield ? pc->def.shield_base_ar : pc->def.weapon_base_dmg, pc->def.block_skill, 0, g) *
                      (power_bash ? OSK_POWER_BASH_DAMAGE : OSK_BASH_DAMAGE) * (shield && pc->perk_deadly_bash ? 5.f : 1.f);
    h.stagger = power_bash ? OSK_POWER_BASH_STAGGER : OSK_BASH_STAGGER; /* the attack data's; whom it hits says how much of it */
    return h;
}

void osk_pcombat_sync_player(const OskPlayerCombat *pc, OskPlayer *pl) {
    if (!pc || !pl) return;
    pl->blocking = pc->def.blocking;
    const int plain = pc->action == OSK_BODY_ACT_ATTACK_R || pc->action == OSK_BODY_ACT_ATTACK_L;
    pl->attacking = plain ? (u8)(pc->two_handed ? 2 : 1) : (u8)(pc->action == OSK_BODY_ACT_POWER);
    pl->driven = pc->driven, pl->drive[0] = pc->drive[0], pl->drive[1] = pc->drive[1];
    pl->bow_drawn = (u8)(osk_pcombat_drawing(pc) || pc->action == OSK_BODY_ACT_BOW_LOOSE);
    pl->weapon_drawn = pc->weapon_drawn;
    pl->perk_ranger = pc->perk_ranger;
    pl->perk_shield_charge = pc->perk_shield_charge;
}

static int swings(u32 a) { return a == OSK_BODY_ACT_ATTACK_R || a == OSK_BODY_ACT_ATTACK_L || a == OSK_BODY_ACT_POWER; }
static int busy(const OskPlayerCombat *pc) {
    return pc->action != OSK_BODY_ACT_NONE && pc->action != OSK_BODY_ACT_BLOCK;
}

/* The way he goes as the blow begins (IDLE conditions: out of a sprint only with the perk). */
static u8 classify_power_dir(OskPlayerCombat *pc, const OskInput *in, const OskGameSettings *s, const OskPlayer *pl, int left) {
    pc->power_side = 0;
    /* (the swing it takes over from has ended the sprint: attackPowerStart_Sprint) */
    if (pc->from_sprint && swings(pc->action) && pc->action != OSK_BODY_ACT_POWER && (left ? pc->perk_charge_left : pc->perk_charge)) return OSK_PATK_SPRINT;
    if (pl && pl->sprinting) return (left ? pc->perk_charge_left : pc->perk_charge) ? OSK_PATK_SPRINT : OSK_PATK_FORWARD;
    if (!in || !s) return OSK_PATK_STANDING;
    f32 fwd = s->stick_y_down_positive ? -in->ly : in->ly;
    f32 right = in->lx;
    pc->power_side = right < 0.f ? -1 : 1;
    if (fwd > 0.5f) return OSK_PATK_FORWARD;
    if (fwd < -0.5f) return OSK_PATK_BACKWARD;
    if (fabsf(right) > 0.5f) return OSK_PATK_SIDEWAYS;
    return OSK_PATK_STANDING;
}

void osk_pcombat_filter_input(const OskPlayerCombat *pc, const OskGameSettings *s, OskInput *in) {
    if (pc->dead) {
        in->buttons = in->pressed = 0;
        in->lx = in->ly = 0.f;
        return;
    }
    int block_no_charge = pc->action == OSK_BODY_ACT_BLOCK && !(pc->def.shield && pc->perk_shield_charge);
    if (pc->av.cur[OSK_AV_STAMINA] < 1.f || block_no_charge || busy(pc)) {
        in->buttons &= ~s->btn_sprint;
        in->pressed &= ~s->btn_sprint;
    }
    if (osk_pcombat_drawing(pc)) in->pressed &= ~s->btn_jump; /* (how fast he goes: OSK_MOVE_BOW) */
    if (pc->action == OSK_BODY_ACT_STAGGER || osk_body_act_down(pc->action)) {
        in->lx = in->ly = 0.f;
        in->pressed &= ~s->btn_jump;
    }
}

OskPowerAttackDir osk_pcombat_power_mode(const OskPlayerCombat *pc) {
    if (!pc) return OSK_PATK_NONE;
    return pc->dual_power ? OSK_PATK_DUAL : (OskPowerAttackDir)pc->power_dir;
}
f32 osk_pcombat_power_damage_mult(OskPowerAttackDir mode) { return mode == OSK_PATK_NONE ? 1.f : mode == OSK_PATK_DUAL ? 1.5f : 2.f; }
f32 osk_pcombat_power_stamina_mult(OskPowerAttackDir mode) { return mode == OSK_PATK_NONE ? 0.f : mode == OSK_PATK_DUAL ? 0.5f : 1.f; }

static f32 xbow_speed(const OskPlayerCombat *pc) { return (pc->speed > 0.05f ? pc->speed : 1.f) * (pc->perk_quick_shot ? 1.3f : 1.f); }
f32 osk_pcombat_reload_progress(const OskPlayerCombat *pc) {
    if (!pc || !pc->crossbow) return 1.f;
    if (pc->xbow_state == OSK_XBOW_FIRED) return 0.f;
    if (pc->xbow_state != OSK_XBOW_RELOADING) return 1.f;
    const f32 spd = xbow_speed(pc);
    const f32 len = (pc->reload_time > 0.f ? pc->reload_time : OSK_XBOW_RELOAD_S) / spd;
    return pc->xbow_t >= len ? 1.f : pc->xbow_t / len;
}

void osk_pcombat_bolt_hit(const OskPlayerCombat *pc, f32 roll, OskHit *h) {
    if (!pc || !h) return;
    if (pc->xbow_armor_pierce && h->armor_pen < OSK_XBOW_ARMOR_PEN) h->armor_pen = OSK_XBOW_ARMOR_PEN;
    if (roll > 0.f && roll <= OSK_XBOW_STAGGER_CHANCE && h->stagger < 1.f) h->stagger = 1.f;
}

int osk_pcombat_avoid_death(OskPlayerCombat *pc) {
    if (!pc || !pc->perk_avoid_death || pc->dead) return 0;
    f32 *cur = &pc->av.cur[OSK_AV_HEALTH];
    const f32 base = pc->av.base[OSK_AV_HEALTH];
    if (*cur <= 0.f || *cur >= base * OSK_AVOID_DEATH_FRAC || pc->game_days < pc->avoid_death_next) return 0;
    *cur = fminf(base, *cur + OSK_AVOID_DEATH_HEAL);
    pc->avoid_death_next = pc->game_days + 1.f;
    pc->avoid_death_event = 1;
    return 1;
}

/* How fast the world runs while the bow is zoomed: actor value BowSpeedBonus when the app gives it, else Steady Hand's rank. */
static f32 zoom_time(const OskPlayerCombat *pc) {
    if (pc->bow_speed_bonus > 0.f) return osk_combat_bow_zoom_time(pc->bow_speed_bonus);
    return pc->perk_steady_hand >= 2 ? 0.50f : pc->perk_steady_hand == 1 ? 0.75f : 1.0f;
}

/* Real seconds in one of the player's while his clock runs slow: the zoom costs stamina by those. */
static f32 zoom_real(const OskPlayerCombat *pc) { return pc->world_time > 0.05f && pc->world_time < 1.f ? 1.f / pc->world_time : 1.f; }

static void start(OskPlayerCombat *pc, u32 action) {
    pc->action = action;
    pc->action_t = 0.f;
    pc->blow_n = pc->blow_i = pc->blow_paid = 0, pc->driven = 0;
    const int attack = action == OSK_BODY_ACT_ATTACK_R || action == OSK_BODY_ACT_ATTACK_L || action == OSK_BODY_ACT_POWER || action == OSK_BODY_ACT_BOW_DRAW;
    f32 spd = (pc->dual_wield && pc->offhand_swing && pc->offhand_speed > 0.f) ? osk_combat_weapon_speed(pc->offhand_speed, pc->left_speed_mult)
              : (pc->speed > 0.f ? pc->speed : 1.f);
    if (pc->dual_wield && attack && action != OSK_BODY_ACT_BOW_DRAW) {
        if (pc->perk_dual_flurry >= 2) spd *= 1.35f;
        else if (pc->perk_dual_flurry == 1) spd *= 1.20f;
    }
    if (attack && action != OSK_BODY_ACT_BOW_DRAW && pc->speed_mult > 0.f && !(pc->offhand_swing && pc->left_speed_mult > 0.f)) spd *= pc->speed_mult;
    if (action == OSK_BODY_ACT_POWER && pc->dual_power && pc->daggers) spd = 1.f; /* (DWDagDag_SpecialAttackPower has no speed bound to it) */
    pc->rate = attack && action != OSK_BODY_ACT_BOW_DRAW ? spd : 1.f; /* (a draw's clock: draw_tick) */
    pc->action_len = osk_body_action_duration(action) / pc->rate;
    pc->hit_t = osk_body_action_hit_time(action) / pc->rate;
    if (pc->crossbow && action == OSK_BODY_ACT_BOW_LOOSE) pc->rate = xbow_speed(pc), pc->action_len = OSK_XBOW_LOOSE_S / pc->rate;
    pc->next_t = swings(action) ? osk_body_action_next_time(action) / pc->rate : pc->hit_t + 0.12f;
    /* (a one-handed power attack: from AttackWinStart on it takes as long whatever the weapon's speed) */
    if (action == OSK_BODY_ACT_POWER && !pc->fists && !pc->dual_power && !pc->two_handed && pc->power_dir == OSK_PATK_STANDING && pc->next_t > 0.f)
        pc->action_len = pc->next_t + osk_body_action_duration(action) - pc->next_t * pc->rate;
    pc->let_go = 0;
    pc->shot_pending = 0;
    pc->bash_pending = 0;
    pc->hit_resolved = 0;
    if (swings(action)) {
        osk_body_action_heard(action, pc->heard_t);
        pc->heard_t[0] /= pc->rate, pc->heard_t[1] /= pc->rate;
        pc->blow_n = (u8)osk_body_action_hits(action, pc->blow_t, OSK_ARRAY_COUNT(pc->blow_t));
        for (u32 i = 0; i < pc->blow_n; i++) pc->blow_t[i] /= pc->rate;
        if (!(action == OSK_BODY_ACT_POWER && pc->dual_power)) pc->blow_n = 1; /* (one HitFrame; the converter may have the clip's twice) */
        pc->hit_t = pc->blow_t[0];
    }
}
/* The weapon comes out; hands: only what is new in them, while they are up. */
static void take_out(OskPlayerCombat *pc, u32 hands, int bound) {
    pc->swap = (u8)hands;
    osk_body_set_swap(hands, bound);
    start(pc, OSK_BODY_ACT_EQUIP);
}
/* Begins a blow: which hand's, a power attack of which kind (OSK_PATK_NONE: a light one). */
static void start_blow(OskPlayerCombat *pc, u32 action, int left, int both, const OskPlayer *pl) {
    const int power = action == OSK_BODY_ACT_POWER, dash = pl && pl->sprinting && (left ? pc->perk_charge_left : pc->perk_charge);
    const OskBodyBlow b = {.power = power ? pc->power_dir : 0, .side = pc->power_side, .left = (u8)left, .both = (u8)both, .daggers = pc->daggers,
                           .thrust = pc->thrust, .sneaking = (u8)(pl && pl->sneaking), .sprint = (u8)(!power && !both && dash)};
    pc->offhand_swing = (u8)(left || (both && !pc->fists)); /* (a flurry begins with the left) */
    pc->dual_power = (u8)(power && both);
    pc->both = (u8)(both && !power);
    osk_body_set_blow(&b);
    start(pc, action);
    pc->driven = (u8)(power || b.sprint);
}

/* weaponSpeedMult of the bow: Quick Shot's ability adds 30%. */
static f32 bow_speed(const OskPlayerCombat *pc) {
    return (pc->speed > 0.f ? pc->speed : 1.f) * (pc->perk_quick_shot ? 1.30f : 1.f) * (pc->speed_mult > 0.f ? pc->speed_mult : 1.f);
}
/* The draw's clip time: nocking (twice as fast with Quick Shot), then the pull at the weapon's speed. */
static f32 draw_tick(const OskPlayerCombat *pc, f32 t, f32 dt) {
    const f32 nock = pc->perk_quick_shot ? 2.f : 1.f;
    if (t < OSK_BOW_NOCKED_S) {
        const f32 left = (OSK_BOW_NOCKED_S - t) / nock;
        if (dt < left) return t + dt * nock;
        dt -= left, t = OSK_BOW_NOCKED_S;
    }
    return t + dt * bow_speed(pc);
}
static void start_bash(OskPlayerCombat *pc, int power, const OskCombatGmst *g) {
    osk_av_spend(&pc->av, OSK_AV_STAMINA, osk_combat_bash_cost_ex(power, g), g);
    start(pc, power ? OSK_BODY_ACT_BASH_POWER : OSK_BODY_ACT_BASH);
    pc->bash_pending = (u8)(power ? 2 : 1);
    pc->attacks++;
    pc->combat_t = 0.f;
}
int osk_pcombat_swap(OskPlayerCombat *pc, u32 hands, int bound) {
    if (!pc->weapon_drawn || !hands || pc->dead || pc->action == OSK_BODY_ACT_UNEQUIP || pc->action == OSK_BODY_ACT_STAGGER || osk_body_act_down(pc->action)) return 0;
    pc->attack_held = pc->offhand_held = 0;
    pc->attack_queued = pc->shot_pending = pc->bash_pending = 0;
    take_out(pc, hands, bound);
    return 1;
}
int osk_pcombat_in_hand(const OskPlayerCombat *pc) {
    return pc->weapon_drawn && !(pc->action == OSK_BODY_ACT_EQUIP && pc->swap & 2u && pc->action_t < pc->hit_t);
}
int osk_pcombat_put_away(OskPlayerCombat *pc) {
    if (!pc->weapon_drawn) return 1;
    if (osk_pcombat_drawing(pc)) pc->action = OSK_BODY_ACT_NONE;
    if (!busy(pc)) start(pc, OSK_BODY_ACT_UNEQUIP);
    return 0;
}
void osk_pcombat_kill(OskPlayerCombat *pc) {
    if (!pc || pc->dead) return;
    pc->av.cur[OSK_AV_HEALTH] = 0.f;
    pc->dead = 1;
    pc->dead_t = 0.f;
    pc->reload_requested = 0;
    start(pc, OSK_BODY_ACT_DEATH);
}

void osk_pcombat_revive(OskPlayerCombat *pc) {
    if (!pc) return;
    if (pc->av.cur[OSK_AV_HEALTH] <= 0.f) pc->av.cur[OSK_AV_HEALTH] = pc->av.base[OSK_AV_HEALTH];
    pc->dead = 0;
    pc->dead_t = 0.f;
    pc->reload_requested = 0;
    start(pc, OSK_BODY_ACT_NONE);
    pc->attack_queued = 0;
    pc->attack_held = 0;
    pc->offhand_held = 0;
    pc->bash_event = 0;
    pc->def.blocking = 0;
    pc->shield_charging = 0;
    pc->eagle_zoom = 0;
    pc->time_scale = 1.f;
    pc->hostiles_engaged = 0;
    pc->in_combat = 0;
    pc->combat_t = 1e9f;
}

/* TESV.exe FUN_0059a540: attack data stamina mult * penalty * (weight + 20), the weapon being the one of the right hand. */
static void start_power(OskPlayerCombat *pc, f32 weight, int left, int both, const OskInput *in, const OskGameSettings *s, const OskPlayer *pl,
                        const OskCombatGmst *g) {
    pc->power_dir = classify_power_dir(pc, in, s, pl, left);
    start_blow(pc, OSK_BODY_ACT_POWER, left, both, pl);
    const OskPowerAttackDir mode = osk_pcombat_power_mode(pc);
    const int combo = both && pc->fists; /* attackPowerStartH2HCombo: three plain blows for the stamina of three power attacks */
    const f32 am = (pc->power_stamina_mult > 0.f ? pc->power_stamina_mult : 1.f) * (combo ? 1.f : osk_pcombat_power_stamina_mult(mode));
    pc->weapon.power_mult = pc->offhand_weapon.power_mult = combo ? 1.f : osk_pcombat_power_damage_mult(mode);
    pc->weapon.power_dir = pc->offhand_weapon.power_dir = (u8)mode;
    pc->blow_cost = osk_combat_power_attack_cost_ex(weight, am, pc->perk_power_stance, g);
    pc->attacks++;
    pc->combat_t = 0.f;
    pc->attack_queued = 0;
}
static void start_light(OskPlayerCombat *pc, int left, int both, const OskPlayer *pl) {
    const int hands = pc->dual_wield || pc->fists; /* each button has its hand; else the one weapon swings to and fro */
    pc->power_dir = OSK_PATK_NONE, pc->power_side = 0;
    pc->from_sprint = (u8)(pl && pl->sprinting);
    start_blow(pc, left || (!hands && pc->swing_left) ? OSK_BODY_ACT_ATTACK_L : OSK_BODY_ACT_ATTACK_R, left, both, pl);
    if (!hands) pc->swing_left ^= 1;
    pc->attacks++;
    pc->combat_t = 0.f;
    pc->attack_queued = 0;
}
/* The attack buttons (TESV.exe 0x774cb0, AttackBlockHandler): the press itself is the swing, and what holds on is a power attack
 * after power_hold_s and again every POWER_AGAIN_S, whether or not the last one was let in. What is let in is the behaviour
 * graph's to say (1HM_AttackBehavior): a swing follows a swing from AttackWinStart on if it was pressed after weaponSwing, and
 * an earlier press is none; a power attack takes over from a swing of the same hand at once; after a power attack there is
 * nothing until it is over, but what both hands do (that waits for AttackWinStart, whenever it was pressed). */
#define CHORD_S 0.05f       /* fDualCastChordTime: so long the first button waits for the other */
#define POWER_AGAIN_S 2.f   /* fSubsequentPowerAttackDelay */
#define POWER_CUT_S 0.3333f /* the power attack of who stands still begins so far into its clip, those of who moves at the start of theirs
                               (measured in the original: an iron sword's lands 0.27 s after it takes over, a dagger's 0.20, a mace's 0.33,
                               a greatsword's 0.65; forward the sword's 0.75, back 1.0, to a side 0.65) */
static void press(OskPlayerCombat *pc, u8 who, f32 since, const OskPlayer *pl) {
    const int left = who == OSK_PRESS_LEFT, both = who == OSK_PRESS_BOTH, other = pc->fists && left != pc->offhand_swing;
    if (!pc->attack_held) pc->attack_held = who, pc->hold_t = since, pc->power_n = 0;
    if (busy(pc)) {
        if (!swings(pc->action)) return;
        if (!(both && !pc->fists) && (pc->action == OSK_BODY_ACT_POWER || pc->action_t < pc->heard_t[other])) return;
        if (pc->action_t < pc->next_t) { pc->attack_queued = who; return; }
    }
    start_light(pc, left, both, pl);
}
static void press_power(OskPlayerCombat *pc, const OskInput *in, const OskGameSettings *s, const OskPlayer *pl, const OskCombatGmst *g) {
    const int left = pc->attack_held == OSK_PRESS_LEFT, both = pc->attack_held == OSK_PRESS_BOTH;
    if (!pc->weapon_drawn || pc->av.cur[OSK_AV_STAMINA] <= 0.f || pc->action == OSK_BODY_ACT_BLOCK) return;
    if (busy(pc)) {
        const int light = swings(pc->action) && pc->action != OSK_BODY_ACT_POWER;
        if (both && !pc->fists) {
            if (!swings(pc->action)) return;
            if (!pc->both && pc->action_t < pc->next_t) { pc->attack_queued = OSK_PRESS_BOTH | OSK_PRESS_POWER; return; }
        } else if (!light || (!both && (pc->both || left != pc->offhand_swing))) return;
    }
    start_power(pc, left ? pc->offhand_weight : pc->weapon_weight, left, both, in, s, pl, g);
    if (!pc->fists && !both && pc->power_dir == OSK_PATK_STANDING && !(pl && pl->sneaking)) pc->action_t = POWER_CUT_S / pc->rate;
}

/* Stamina for Eagle Eye, which ends with it. TESV.exe FUN_0074ef80: emptying it that way waits fBowZoomStaminaRegenDelay
 * (3 s), not the 5 s of any other. */
static void eagle_drain(OskPlayerCombat *pc, f32 dt, const OskCombatGmst *g) {
    const f32 was = pc->av.delay[OSK_AV_STAMINA], zoom = g->bow_zoom_stamina_regen_delay > 0.f ? g->bow_zoom_stamina_regen_delay : 3.f;
    if (!osk_av_damage(&pc->av, OSK_AV_STAMINA, (pc->eagle_stamina_dps > 0.f ? pc->eagle_stamina_dps : 10.f) * dt * zoom_real(pc), g)) return;
    pc->av.delay[OSK_AV_STAMINA] = was > zoom ? was : zoom;
    pc->eagle_zoom = 0;
    pc->zoom_spent = 1; /* the block button has to be pressed again */
    pc->time_scale = 1.f;
}

/* The block button zooms a drawn bow in, and while its arrow leaves too if it was zoomed already. */
static int zoom_wanted(const OskPlayerCombat *pc, u32 held, const OskGameSettings *s) {
    return pc->perk_eagle_eye && !pc->zoom_spent && (held & s->btn_block) && pc->av.cur[OSK_AV_STAMINA] > 0.f;
}
static void zoom_in(OskPlayerCombat *pc, f32 dt, const OskCombatGmst *g) {
    pc->eagle_zoom = 1;
    pc->time_scale = zoom_time(pc);
    eagle_drain(pc, dt, g);
}

/* Bow_Direction_Behavior's bowZoomAmt: slow to start, then quick, and at once back when the attack is over. */
static void zoom_move(OskPlayerCombat *pc, f32 dt) {
    if (!osk_pcombat_drawing(pc) && pc->action != OSK_BODY_ACT_BOW_LOOSE && pc->xbow_state != OSK_XBOW_AIMING) { pc->zoom_amt = 0.f; return; }
    const f32 to = pc->eagle_zoom ? (pc->bow_zoom > 0.f ? pc->bow_zoom : 0.6f) : 0.f;
    const f32 ease = fmaxf(0.1f, 1.f - cosf(pc->zoom_amt * 1.57f)), k = fminf(1.f, 40.f * dt * ease);
    pc->zoom_amt = osk_f32_in(pc->zoom_amt + k * (to - pc->zoom_amt), 0.f, 1.f);
}
f32 osk_pcombat_zoom_fov(const OskPlayerCombat *pc, f32 fov) {
    const f32 z = pc && isfinite(pc->zoom_amt) ? pc->zoom_amt * OSK_BOW_ZOOM_FOV : 0.f;
    return fov > z ? fmaxf(0.1f, 1.f - z / fov) : 1.f;
}

/* Crossbow: attack held = aim (Eagle Eye works as with a bow), let go = the bolt flies at full power, then reload. */
static void update_crossbow(OskPlayerCombat *pc, u32 held, u32 *pressed, const OskGameSettings *s, f32 dt, const OskCombatGmst *g) {
    const int busy_now = busy(pc) && pc->action != OSK_BODY_ACT_BOW_LOOSE;
    if (pc->xbow_state == OSK_XBOW_NONE) pc->xbow_state = OSK_XBOW_READY; /* (drawn, it has its bolt: crossbow_equip's arrowAttach) */
    pc->eagle_zoom = 0;
    pc->time_scale = 1.0f;
    switch (pc->xbow_state) {
    case OSK_XBOW_READY:
        if ((*pressed & s->btn_block) && !busy_now && pc->av.cur[OSK_AV_STAMINA] > 0.f) {
            start(pc, OSK_BODY_ACT_BASH_INTRO);
        } else if ((*pressed & s->btn_attack) && !busy_now) {
            if (pc->has_ammo) pc->xbow_state = OSK_XBOW_AIMING;
            else pc->no_ammo = 1;
        }
        break;
    case OSK_XBOW_AIMING:
        if (busy_now) { pc->xbow_state = OSK_XBOW_READY; break; }
        if (*pressed & s->btn_ready) { pc->xbow_state = OSK_XBOW_READY; *pressed &= ~s->btn_ready; break; }
        if (held & s->btn_attack) {
            if (zoom_wanted(pc, held, s)) zoom_in(pc, dt, g);
            break;
        }
        pc->shot_power = 1.f; /* no draw curve */
        pc->shot_power_shot = pc->perk_power_shot;
        pc->shot_bullseye = pc->perk_bullseye;
        pc->attacks++;
        pc->combat_t = 0.f;
        start(pc, OSK_BODY_ACT_BOW_LOOSE);
        pc->shot_pending = 1;
        pc->xbow_state = OSK_XBOW_FIRED;
        pc->xbow_t = 0.f;
        break;
    case OSK_XBOW_FIRED:
        if (*pressed & s->btn_attack) {
            if (!pc->has_ammo) pc->no_ammo = 1;
            else pc->attack_queued = 1;
        }
        if (pc->action == OSK_BODY_ACT_BOW_LOOSE || busy_now || !pc->has_ammo) break;
        if (pc->xbow_manual_reload && !pc->attack_queued) break;
        pc->attack_queued = 0;
        pc->xbow_state = OSK_XBOW_RELOADING;
        pc->xbow_t = 0.f;
        break;
    case OSK_XBOW_RELOADING:
        if (!pc->has_ammo) { pc->xbow_state = OSK_XBOW_FIRED; break; }
        if (busy_now) break; /* staggered or sheathing: the crank waits */
        pc->xbow_t += dt;
        if (osk_pcombat_reload_progress(pc) >= 1.f) { pc->xbow_state = OSK_XBOW_READY; pc->xbow_t = 0.f; }
        break;
    default: pc->xbow_state = OSK_XBOW_NONE; break;
    }
    *pressed &= ~s->btn_attack;
    pc->attack_held = 0;
}

void osk_pcombat_update(OskPlayerCombat *pc, const OskInput *in, const OskGameSettings *s, const OskPlayer *pl, f32 dt,
                        const OskCombatGmst *g) {
    dt = isfinite(dt) ? osk_f32_in(dt, 0.f, 60.f) : 0.f;
    pc->combat_t = fminf(pc->combat_t + dt, 1e9f);
    /* TESV.exe: the player is in combat while enemies are in combat with them, and only then (the regen multipliers,
     * the music and the HUD go by it); swinging at the air or a blow some time ago does not count. */
    pc->in_combat = (u8)(pc->hostiles_engaged > 0);
    /* fall damage (on landing): respects water submersion >= 0.7, height_scale, and Cushioned Heavy Armor perk */
    if (pl && pl->landed && !pc->dead) {
        f32 d = osk_combat_fall_damage_ex(pl->last_fall_height, 0, pl->height_scale, pl->submersion,
                                          pc->perk_cushioned && pc->wearing_heavy_armor, g);
        pc->last_fall_damage = d;
        if (d > 0.f) osk_av_damage(&pc->av, OSK_AV_HEALTH, d, g);
    }
    /* underwater drowning damage */
    if (pl && pl->drown_damage > 0.f && !pc->dead) osk_av_damage(&pc->av, OSK_AV_HEALTH, pl->drown_damage, g);
    if (pc->immortal && pc->av.cur[OSK_AV_HEALTH] < 1.f) pc->av.cur[OSK_AV_HEALTH] = 1.f;
    /* whatever took the last of the health (a blow, a fall, water, a spell, poison, a script): the player dies of it */
    if (!pc->dead && pc->av.base[OSK_AV_HEALTH] > 0.f && pc->av.cur[OSK_AV_HEALTH] <= 0.f) osk_pcombat_kill(pc);
    if (pc->dead) {
        pc->action = OSK_BODY_ACT_DEATH;
        pc->action_t += dt;
        pc->dead_t += dt;
        pc->def.blocking = 0;
        pc->eagle_zoom = 0;
        pc->time_scale = 1.0f;
        pc->shield_charging = 0;
        pc->zoom_amt = 0.f;
        f32 cam_s = pc->death_cam_s > 0.f ? pc->death_cam_s : 5.f;
        if (pc->dead_t >= cam_s) {
            if (pc->debug_auto_revive) {
                if (pc->dead_t > REVIVE_S) {
                    pc->av.cur[0] = pc->av.base[0], pc->av.cur[1] = pc->av.base[1], pc->av.cur[2] = pc->av.base[2];
                    osk_pcombat_revive(pc);
                }
            } else {
                pc->reload_requested = 1;
            }
        }
        return;
    }
    /* sprint drain */
    if (pl && pl->sprinting) osk_av_drain_sprint(&pc->av, osk_combat_sprint_drain(pc->equip_weight, g) * dt, g);
    /* buttons */
    u32 held = in ? in->buttons : 0, pressed = in ? in->pressed : 0;
    if (!(held & s->btn_block)) pc->zoom_spent = 0;
    const int swimming = pl && pl->swimming;
    if (swimming) {
        /* Skyrim LE forbids attacking, shooting, blocking, and bashing while swimming. */
        if (osk_pcombat_drawing(pc) || pc->action == OSK_BODY_ACT_BLOCK) pc->action = OSK_BODY_ACT_NONE;
        pc->attack_held = 0;
        pc->attack_queued = 0;
        pc->def.blocking = 0;
        pc->eagle_zoom = 0;
        pc->time_scale = 1.0f;
        pc->shield_charging = 0;
        held &= ~(s->btn_attack | s->btn_block);
        pressed &= ~(s->btn_attack | s->btn_block);
    }
    if ((pressed & s->btn_ready) && !busy(pc) && pc->xbow_state != OSK_XBOW_AIMING) pc->weapon_drawn ? start(pc, OSK_BODY_ACT_UNEQUIP) : take_out(pc, 0, 0);
    if (!pc->crossbow) pc->xbow_state = OSK_XBOW_NONE;
    if (pc->ranged && pc->crossbow) {
        if (pc->weapon_drawn && !swimming) update_crossbow(pc, held, &pressed, s, dt, g);
        else if (pc->xbow_state == OSK_XBOW_AIMING) pc->xbow_state = OSK_XBOW_READY;
        if (!pc->weapon_drawn || swimming) pc->eagle_zoom = 0, pc->time_scale = 1.0f;
    } else if (pc->ranged && pc->weapon_drawn && !swimming) {
        /* Bow: hold attack draws string, release fires immediately at Skyrim LE draw power (min 0.35),
         * ready cancels draw without sheathing, block activates Eagle Eye (+ Steady Hand) while drawing
         * or triggers Bow Bash when not drawing. */
        if (pressed & s->btn_attack) pc->bow_held_s = 0.f;
        if (osk_pcombat_drawing(pc)) {
            if (!(held & s->btn_attack)) pc->let_go = 1;
            if (!pc->let_go) pc->bow_held_s += dt;
            if (pressed & s->btn_ready) {
                /* Draw-cancel: lower bow back to ready stance without sheathing */
                pc->action = OSK_BODY_ACT_NONE;
                pc->action_t = 0.f;
                pc->let_go = 0;
                pc->eagle_zoom = 0;
                pc->time_scale = 1.0f;
                pressed &= ~s->btn_ready;
            } else if (pc->let_go && (pc->action == OSK_BODY_ACT_BOW_HOLD || pc->action_t >= OSK_BOW_LET_GO_S)) {
                pc->shot_bolt = 0;
                pc->shot_power = osk_pcombat_bow_power(pc->bow_held_s, bow_speed(pc));
                pc->shot_power_shot = (u8)(pc->perk_power_shot && pc->shot_power >= 0.5f);
                pc->shot_bullseye = pc->perk_bullseye;
                pc->attacks++;
                pc->combat_t = 0.f;
                start(pc, OSK_BODY_ACT_BOW_LOOSE);
                pc->shot_pending = 1;
            } else if (zoom_wanted(pc, held, s)) {
                zoom_in(pc, dt, g);
            } else {
                pc->eagle_zoom = 0;
                pc->time_scale = 1.0f;
            }
        } else {
            if (pc->eagle_zoom && pc->action == OSK_BODY_ACT_BOW_LOOSE && zoom_wanted(pc, held, s)) zoom_in(pc, dt, g);
            else pc->eagle_zoom = 0, pc->time_scale = 1.0f;
            if ((pressed & s->btn_block) && !busy(pc) && pc->av.cur[OSK_AV_STAMINA] > 0.f) {
                start(pc, OSK_BODY_ACT_BASH_INTRO);
            } else if (pressed & s->btn_attack) {
                if (pc->action == OSK_BODY_ACT_BOW_LOOSE) pc->attack_queued = 1, pc->let_go = 0;
                else if (!busy(pc)) {
                    if (pc->has_ammo) start(pc, OSK_BODY_ACT_BOW_DRAW);
                    else pc->no_ammo = 1;
                }
            }
        }
        if (pc->attack_queued && pc->action == OSK_BODY_ACT_BOW_LOOSE) { /* pressed again: held or let go since */
            if (!(held & s->btn_attack)) pc->let_go = 1;
            if (!pc->let_go) pc->bow_held_s += dt;
        }
        pressed &= ~s->btn_attack;
        pc->attack_held = 0;
    } else {
        pc->eagle_zoom = 0;
        pc->time_scale = 1.0f;
    }

    /* Each hand has its weapon, or its fist (btn_block = the left hand's); both buttons together: both strike. */
    const int hands = pc->dual_wield || (pc->fists && pc->weapon_drawn), two = pc->fists || !pc->weapon.unarmed;

    /* Bash while holding block (shield / weapon bash, Power Bash, Disarming Bash) */
    if (!swimming && pc->weapon_drawn && !pc->ranged && !hands && pc->action == OSK_BODY_ACT_BLOCK) {
        if ((pressed & s->btn_attack) && pc->av.cur[OSK_AV_STAMINA] > 0.f) start(pc, OSK_BODY_ACT_BASH_INTRO);
        pressed &= ~s->btn_attack;
    }
    /* The arm goes back (…BashIntro) until its bashRelease and while the button is held; held on with Power Bash, it is one.
     * A bow bashes with the block button. */
    if (pc->action == OSK_BODY_ACT_BASH_INTRO) {
        const u32 btn = pc->ranged ? s->btn_block : s->btn_attack;
        const int pbash = pc->perk_power_bash && (held & btn) && pc->action_t >= pc->power_hold_s;
        if (swimming || !pc->weapon_drawn) pc->action = OSK_BODY_ACT_NONE;
        else if (pbash || (!(held & btn) && pc->action_t >= pc->hit_t)) start_bash(pc, pbash, g);
        pressed &= ~s->btn_attack;
        pc->attack_held = 0;
    }

    if (swimming || pc->ranged) pc->attack_held = pc->offhand_held = 0;
    else {
        const u8 down = (u8)((pressed & s->btn_attack ? OSK_PRESS_RIGHT : 0) | (hands && (pressed & s->btn_block) ? OSK_PRESS_LEFT : 0));
        if (pc->attack_held) {
            const u32 btn = (pc->attack_held & OSK_PRESS_RIGHT ? s->btn_attack : 0u) | (pc->attack_held & OSK_PRESS_LEFT ? s->btn_block : 0u);
            if ((held & btn) != btn || (pressed & btn)) pc->attack_held = 0;
            else if ((pc->hold_t += dt) > pc->power_hold_s + POWER_AGAIN_S * (f32)pc->power_n) pc->power_n++, press_power(pc, in, s, pl, g);
        }
        if (!hands || !pc->weapon_drawn) pc->offhand_held = 0;
        if (down && !pc->weapon_drawn) {
            if (!busy(pc)) take_out(pc, 0, 0);
        } else if (hands && two && down) {
            pc->offhand_held |= down, pc->offhand_hold_t = 0.f;
            if (pc->offhand_held == OSK_PRESS_BOTH) pc->offhand_held = 0, press(pc, OSK_PRESS_BOTH, 0.f, pl);
        } else if (pc->offhand_held) {
            const u8 who = pc->offhand_held;
            pc->offhand_hold_t += dt;
            if (!(held & (who == OSK_PRESS_LEFT ? s->btn_block : s->btn_attack)) || pc->offhand_hold_t > CHORD_S)
                pc->offhand_held = 0, press(pc, who, pc->offhand_hold_t, pl);
        } else
            for (u8 who = OSK_PRESS_RIGHT; who <= OSK_PRESS_LEFT; who++)
                if (down & who) press(pc, who, 0.f, pl);
    }
    /* block & Shield Charge (disabled while dual-wielding two weapons) */
    const int want_block = !swimming && pc->weapon_drawn && !pc->ranged && !hands && (held & s->btn_block);
    if (want_block && swings(pc->action)) pc->attack_queued = 0; /* AttackWinStart with iWantBlock: the block, not the next swing */
    if (want_block && (pc->action == OSK_BODY_ACT_NONE || (swings(pc->action) && pc->action_t >= pc->next_t))) start(pc, OSK_BODY_ACT_BLOCK);
    if (!want_block && pc->action == OSK_BODY_ACT_BLOCK) pc->action = OSK_BODY_ACT_NONE;
    pc->def.blocking = (u8)(pc->action == OSK_BODY_ACT_BLOCK || pc->action == OSK_BODY_ACT_BLOCK_HIT);
    if (pc->action == OSK_BODY_ACT_BLOCK && pc->def.shield && pc->perk_shield_charge &&
        (held & s->btn_sprint) && pc->av.cur[OSK_AV_STAMINA] > 0.f) {
        pc->shield_charging = 1;
        pc->bash_event = 3;
        if (!pl || !pl->sprinting)
            osk_av_drain_sprint(&pc->av, osk_combat_sprint_drain(pc->equip_weight, g) * dt, g);
    } else {
        pc->shield_charging = 0;
    }
    /* action clock */
    if (pc->action != OSK_BODY_ACT_NONE) {
        const f32 before = pc->action_t;
        pc->action_t = pc->action == OSK_BODY_ACT_BOW_DRAW ? draw_tick(pc, pc->action_t, dt) : pc->action_t + dt;
        if (pc->driven) {
            f32 d[2];
            osk_body_action_move(pc->action, before * pc->rate, pc->action_t * pc->rate, d);
            for (int i = 0; i < 2; i++) pc->drive[i] = dt > 0.f ? d[i] / dt : 0.f;
        }
        /* a power attack costs its stamina as it lands, each blow of a flurry again (TESV.exe 0x6e74a0) */
        for (; pc->action == OSK_BODY_ACT_POWER && pc->blow_paid < pc->blow_n && pc->action_t >= pc->blow_t[pc->blow_paid]; pc->blow_paid++)
            osk_av_spend(&pc->av, OSK_AV_STAMINA, pc->blow_cost, g);
        /* (hit_t of these two: weaponDraw and weaponSheathe, when the hand has it or has it no more) */
        if (pc->action == OSK_BODY_ACT_EQUIP && pc->action_t >= pc->hit_t) pc->weapon_drawn = 1;
        if (pc->action == OSK_BODY_ACT_UNEQUIP && pc->action_t >= pc->hit_t) pc->weapon_drawn = 0;
        if (pc->shot_pending && pc->action == OSK_BODY_ACT_BOW_LOOSE &&
            pc->action_t >= (pc->crossbow ? OSK_XBOW_FLIES_S / pc->rate : pc->first_person || (pl && pl->sneaking) ? OSK_BOW_FLIES_LATE_S : OSK_BOW_FLIES_S))
            pc->shot = 1, pc->shot_bolt = pc->crossbow, pc->shot_pending = 0;
        if (pc->bash_pending && (pc->action == OSK_BODY_ACT_BASH || pc->action == OSK_BODY_ACT_BASH_POWER) && pc->action_t >= pc->hit_t)
            pc->bash_event = pc->bash_pending, pc->bash_pending = 0;
        /* pressed during the shot or the swing before */
        const int follows = pc->attack_queued && (swings(pc->action) ? pc->action_t >= pc->next_t
                                                  : pc->action == OSK_BODY_ACT_BOW_LOOSE && !pc->crossbow && pc->action_t >= OSK_BOW_AGAIN_S);
        if (follows || (pc->action != OSK_BODY_ACT_BLOCK && pc->action != OSK_BODY_ACT_BOW_HOLD && pc->action != OSK_BODY_ACT_BASH_INTRO &&
                        pc->action_t >= pc->action_len)) {
            u32 was = pc->action;
            pc->action = OSK_BODY_ACT_NONE, pc->driven = 0;
            if ((was == OSK_BODY_ACT_BLOCK_HIT || was == OSK_BODY_ACT_BASH || was == OSK_BODY_ACT_BASH_POWER) && want_block) start(pc, OSK_BODY_ACT_BLOCK);
            if (was == OSK_BODY_ACT_FALL) start(pc, OSK_BODY_ACT_GET_UP);
            else if (was == OSK_BODY_ACT_BOW_DRAW) {
                const u8 go = pc->let_go;
                start(pc, OSK_BODY_ACT_BOW_HOLD);
                pc->let_go = go;
            } else if (pc->ranged && pc->crossbow) {
                /* the next press was kept for the reload (update_crossbow) */
            } else if (pc->attack_queued && pc->ranged && !swimming) {
                pc->attack_queued = 0;
                if (pc->weapon_drawn && pc->has_ammo) {
                    const u8 go = pc->let_go;
                    start(pc, OSK_BODY_ACT_BOW_DRAW);
                    pc->let_go = go;
                } else if (!pc->has_ammo) pc->no_ammo = 1;
            } else if (pc->attack_queued && pc->weapon_drawn && !swimming) {
                const u8 who = pc->attack_queued;
                pc->attack_queued = 0;
                if (who & OSK_PRESS_POWER && pc->av.cur[OSK_AV_STAMINA] > 0.f) start_power(pc, pc->weapon_weight, 0, 1, in, s, pl, g);
                else start_light(pc, hands && who == OSK_PRESS_LEFT, hands && (who & OSK_PRESS_BOTH) == OSK_PRESS_BOTH, pl);
            }
        }
    }
    zoom_move(pc, dt);
    osk_av_regen(&pc->av, pc->in_combat, dt, g);
}

int osk_pcombat_swing_window(const OskPlayerCombat *pc, int *power) {
    u32 a = pc->action;
    if (a != OSK_BODY_ACT_ATTACK_R && a != OSK_BODY_ACT_ATTACK_L && a != OSK_BODY_ACT_POWER) return 0;
    if (pc->hit_resolved) return 0;
    if (power) *power = a == OSK_BODY_ACT_POWER;
    /* held on, it is about to be a power attack, which the swing's blow does not come before (a dagger's would, by a frame) */
    if (a != OSK_BODY_ACT_POWER && pc->attack_held && pc->hold_t <= pc->power_hold_s && !pc->power_n && pc->av.cur[OSK_AV_STAMINA] > 0.f) return 0;
    return pc->action_t >= pc->hit_t - (pc->first_person ? 0.f : 0.1f) && pc->action_t <= pc->hit_t + 0.12f;
}

void osk_pcombat_swing_done(OskPlayerCombat *pc, u32 targets_hit) {
    if (pc->blow_i + 1 < pc->blow_n) { /* a flurry: left, right, left (the clips' HitFrame.Left, HitFrame, HitFrame.Left) */
        pc->hit_t = pc->blow_t[++pc->blow_i];
        if (!pc->fists) pc->offhand_swing ^= 1;
    } else pc->hit_resolved = 1;
    if (targets_hit) {
        pc->hits_dealt += targets_hit;
        pc->combat_t = 0.f;
    }
}

OskHitResult osk_pcombat_take_hit(OskPlayerCombat *pc, const OskHit *hit, const f32 from[3], const OskPlayer *pl,
                                  const OskCombatGmst *g) {
    return osk_pcombat_take_blow(pc, hit, NULL, from, pl, g);
}
void osk_pcombat_stagger(OskPlayerCombat *pc) {
    if (pc->dead || pc->action == OSK_BODY_ACT_STAGGER || osk_body_act_down(pc->action)) return; /* (TESV.exe 0x6bd700: who staggers does not begin anew) */
    start(pc, OSK_BODY_ACT_STAGGER);
    pc->attack_queued = 0;
}
void osk_pcombat_knock_down(OskPlayerCombat *pc, f32 from_t, f32 lies) {
    if (pc->dead) return;
    start(pc, OSK_BODY_ACT_FALL);
    pc->action_t = from_t;
    pc->action_len += lies;
    pc->attack_queued = 0;
}
OskHitResult osk_pcombat_take_blow(OskPlayerCombat *pc, const OskHit *hit, const OskBlow *blow, const f32 from[3], const OskPlayer *pl,
                                   const OskCombatGmst *g) {
    OskDefense d = pc->def;
    OskHit h;
    d.blocking = (u8)(pc->def.blocking && pl && osk_combat_facing(pl->pos, pl->heading, from, 1.05f));
    OskHitResult r;
    if (pc->dead || pc->spared) { memset(&r, 0, sizeof r); return r; }
    d.health_mult = osk_difficulty_taken; /* of what comes through: blocking costs no more stamina on Legendary */
    if (blow) h = *hit, osk_cperk_prepare_hit(blow, &h, &d, g), hit = &h;
    r = osk_combat_resolve(hit, &d, &pc->av, g);
    if (pc->immortal && r.killed) r.killed = 0, pc->av.cur[OSK_AV_HEALTH] = 1.f;
    pc->hits_taken++;
    pc->combat_t = 0.f;
    if (r.killed) {
        osk_pcombat_kill(pc);
    } else if (osk_body_act_down(pc->action)) { /* (he lies already) */
    } else if (r.stagger) {
        osk_pcombat_stagger(pc);
    } else if (r.block_hit) {
        start(pc, OSK_BODY_ACT_BLOCK_HIT);
    }
    if (pc->perk_avoid_death) osk_pcombat_avoid_death(pc);
    return r;
}
