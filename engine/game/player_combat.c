/* Player combat: see player_combat.h (Agent G1). */
#include "game/player_combat.h"

#include <math.h>
#include <string.h>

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
    pc->power_hold_s = 0.35f;
    pc->combat_t = 1e9f;
    pc->death_cam_s = 3.5f;
    pc->zoom_fov_mult = 1.0f;
    pc->time_scale = 1.0f;
    pc->eagle_stamina_dps = 15.0f;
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

OskHit osk_pcombat_make_bash_hit(const OskPlayerCombat *pc, int power_bash) {
    OskHit h;
    memset(&h, 0, sizeof h);
    if (!pc) return h;
    int shield = pc->def.shield && !pc->ranged;
    h.kind = OSK_HIT_BASH;
    h.power = (u8)(power_bash != 0);
    h.weapon_damage = osk_combat_bash_damage(shield, pc->ranged, pc->def.shield_base_ar, power_bash,
                                             shield && pc->perk_deadly_bash);
    h.stagger = power_bash ? 1.5f : 0.8f;
    h.disarm = (u8)(power_bash && pc->perk_disarming_bash);
    return h;
}

void osk_pcombat_sync_player(const OskPlayerCombat *pc, OskPlayer *pl) {
    if (!pc || !pl) return;
    pl->blocking = pc->def.blocking;
    pl->attacking = (u8)(pc->action == OSK_BODY_ACT_ATTACK_R || pc->action == OSK_BODY_ACT_ATTACK_L ||
                         pc->action == OSK_BODY_ACT_POWER);
    pl->bow_drawn = (u8)osk_pcombat_drawing(pc);
    pl->weapon_drawn = pc->weapon_drawn;
    pl->perk_ranger = pc->perk_ranger;
    pl->perk_shield_charge = pc->perk_shield_charge;
}

static int busy(const OskPlayerCombat *pc) {
    return pc->action != OSK_BODY_ACT_NONE && pc->action != OSK_BODY_ACT_BLOCK;
}

static u8 classify_power_dir(const OskInput *in, const OskGameSettings *s, const OskPlayer *pl) {
    if (pl && pl->sprinting) return OSK_PATK_SPRINT;
    if (!in || !s) return OSK_PATK_STANDING;
    f32 fwd = s->stick_y_down_positive ? -in->ly : in->ly;
    f32 right = in->lx;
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
    if (osk_pcombat_drawing(pc)) { /* with the string drawn one walks unless Ranger perk is held */
        if (!pc->perk_ranger) in->lx *= 0.45f, in->ly *= 0.45f;
        in->pressed &= ~s->btn_jump;
    }
    if (pc->action == OSK_BODY_ACT_STAGGER) {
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

int osk_pcombat_critical_shot(OskPerkHasFn has, void *u, f32 *chance, f32 *mult) {
    static const struct { u32 perk; f32 chance, mult; } k[3] = {
        {OSK_PERK_CRIT_SHOT_3, 0.20f, 1.5f}, {OSK_PERK_CRIT_SHOT_2, 0.15f, 1.25f}, {OSK_PERK_CRIT_SHOT_1, 0.10f, 1.f}};
    for (int i = 0; has && i < 3; i++)
        if (has(u, k[i].perk)) {
            if (chance) *chance = k[i].chance;
            if (mult) *mult = k[i].mult;
            return 3 - i;
        }
    return 0;
}

void osk_pcombat_strike_perks(OskPowerAttackDir mode, int skill_av, OskPerkHasFn has, void *u, f32 roll, OskHit *h,
                              OskStrikePerks *out) {
    OskStrikePerks o;
    memset(&o, 0, sizeof o);
    const int one = skill_av == OSK_AV_ONE_HANDED, two = skill_av == OSK_AV_TWO_HANDED;
    const int proc25 = roll > 0.f && roll <= 0.25f;
    if (has && h) {
        if (skill_av == OSK_AV_MARKSMAN) {
            f32 c = 0.f, m = 1.f;
            if (osk_pcombat_critical_shot(has, u, &c, &m)) {
                if (c > h->crit_chance) h->crit_chance = c;
                if (m > h->crit_mult) h->crit_mult = m;
            }
            if (roll > 0.f && roll <= 0.15f && has(u, OSK_PERK_BULLSEYE)) o.paralyze_s = 10.f;
        } else if (one || two) {
            o.decap_perk = (u8)(has(u, one ? OSK_PERK_SAVAGE_STRIKE : OSK_PERK_DEV_BLOW) != 0);
            switch (mode) {
            case OSK_PATK_DUAL: /* the dual power attack's event has the Standing keyword */
                if (has(u, OSK_PERK_DUAL_SAVAGERY)) h->weapon_damage *= 1.5f;
                /* fall through */
            case OSK_PATK_STANDING:
                if (o.decap_perk) h->weapon_damage *= 1.25f;
                break;
            case OSK_PATK_SPRINT:
                if (has(u, one ? OSK_PERK_CRIT_CHARGE : OSK_PERK_GREAT_CRIT_CHARGE)) {
                    h->crit_chance = 1.f;
                    h->crit_mult = (h->crit_mult > 0.f ? h->crit_mult : 1.f) * 2.f;
                    o.crit_charge = 1;
                }
                break;
            case OSK_PATK_SIDEWAYS:
                o.sweep = (u8)(two && has(u, OSK_PERK_SWEEP));
                break;
            case OSK_PATK_BACKWARD:
                if (proc25 && one && has(u, OSK_PERK_PARALYZING_STRIKE)) o.paralyze_s = 2.f; /* SPEL 0x000C1E99 */
                if (proc25 && two && has(u, OSK_PERK_WARMASTER)) o.stagger = 1.f;            /* SPEL 0x00106254 */
                break;
            default: break;
            }
        }
    }
    if (out) *out = o;
}

f32 osk_pcombat_reload_progress(const OskPlayerCombat *pc) {
    if (!pc || !pc->crossbow) return 1.f;
    if (pc->xbow_state == OSK_XBOW_FIRED) return 0.f;
    if (pc->xbow_state != OSK_XBOW_RELOADING) return 1.f;
    const f32 spd = (pc->speed > 0.05f ? pc->speed : 1.f) * (pc->perk_quick_shot ? 1.3f : 1.f);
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

static void start(OskPlayerCombat *pc, u32 action) {
    pc->action = action;
    pc->action_t = 0.f;
    const int attack = action == OSK_BODY_ACT_ATTACK_R || action == OSK_BODY_ACT_ATTACK_L || action == OSK_BODY_ACT_POWER || action == OSK_BODY_ACT_BOW_DRAW;
    f32 spd = (pc->dual_wield && pc->offhand_swing && pc->offhand_speed > 0.f) ? osk_combat_weapon_speed(pc->offhand_speed, pc->left_speed_mult)
              : (pc->speed > 0.f ? pc->speed : 1.f);
    if (action == OSK_BODY_ACT_BOW_DRAW && pc->perk_quick_shot) spd *= 1.30f;
    if (pc->dual_wield && attack && action != OSK_BODY_ACT_BOW_DRAW) {
        if (pc->perk_dual_flurry >= 2) spd *= 1.35f;
        else if (pc->perk_dual_flurry == 1) spd *= 1.20f;
    }
    pc->rate = attack ? spd : 1.f;
    pc->action_len = osk_body_action_duration(action) / pc->rate;
    pc->hit_t = osk_body_action_hit_time(action) / pc->rate;
    pc->let_go = 0;
    pc->hit_resolved = 0;
}
void osk_pcombat_kill(OskPlayerCombat *pc) {
    if (!pc || pc->dead) return;
    if (pc->essential) {
        pc->av.cur[OSK_AV_HEALTH] = 1.f;
        pc->downed = 1;
        start(pc, OSK_BODY_ACT_STAGGER);
        pc->attack_queued = 0;
        return;
    }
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
    pc->bash_held = 0;
    pc->bash_event = 0;
    pc->def.blocking = 0;
    pc->shield_charging = 0;
    pc->eagle_zoom = 0;
    pc->zoom_fov_mult = 1.f;
    pc->time_scale = 1.f;
    pc->hostiles_engaged = 0;
    pc->in_combat = 0;
    pc->combat_t = 1e9f;
}

/* TESV.exe FUN_0059a540: attack data stamina mult * penalty * (weight + 20), the weapon being the one of the right hand. */
static void start_power(OskPlayerCombat *pc, f32 weight, const OskCombatGmst *g) {
    const OskPowerAttackDir mode = osk_pcombat_power_mode(pc);
    const f32 am = (pc->power_stamina_mult > 0.f ? pc->power_stamina_mult : 1.f) * osk_pcombat_power_stamina_mult(mode);
    pc->weapon.power_mult = pc->offhand_weapon.power_mult = osk_pcombat_power_damage_mult(mode);
    pc->weapon.power_dir = pc->offhand_weapon.power_dir = (u8)mode;
    start(pc, OSK_BODY_ACT_POWER);
    osk_av_spend(&pc->av, OSK_AV_STAMINA, osk_combat_power_attack_cost_ex(weight, am, pc->perk_power_stance, g), g);
}

/* Stamina for Eagle Eye, which ends with it. TESV.exe FUN_0074ef80: emptying it that way waits fBowZoomStaminaRegenDelay
 * (3 s), not the 5 s of any other. */
static void eagle_drain(OskPlayerCombat *pc, f32 dt, const OskCombatGmst *g) {
    const f32 was = pc->av.delay[OSK_AV_STAMINA], zoom = g->bow_zoom_stamina_regen_delay > 0.f ? g->bow_zoom_stamina_regen_delay : 3.f;
    if (!osk_av_damage(&pc->av, OSK_AV_STAMINA, (pc->eagle_stamina_dps > 0.f ? pc->eagle_stamina_dps : 15.f) * dt, g)) return;
    pc->av.delay[OSK_AV_STAMINA] = was > zoom ? was : zoom;
    pc->eagle_zoom = 0;
    pc->zoom_fov_mult = pc->time_scale = 1.f;
}

/* Crossbow: attack held = aim (Eagle Eye works as with a bow), let go = the bolt flies at full power, then reload. */
static void update_crossbow(OskPlayerCombat *pc, u32 held, u32 *pressed, const OskGameSettings *s, f32 dt, const OskCombatGmst *g) {
    const int busy_now = busy(pc) && pc->action != OSK_BODY_ACT_BOW_LOOSE;
    if (pc->xbow_state == OSK_XBOW_NONE) pc->xbow_state = pc->has_ammo ? OSK_XBOW_READY : OSK_XBOW_FIRED;
    pc->eagle_zoom = 0;
    pc->zoom_fov_mult = 1.0f;
    pc->time_scale = 1.0f;
    switch (pc->xbow_state) {
    case OSK_XBOW_READY:
        if ((*pressed & s->btn_block) && !busy_now && pc->av.cur[OSK_AV_STAMINA] > 0.f) {
            osk_av_spend(&pc->av, OSK_AV_STAMINA, osk_combat_bash_cost_ex(0, g), g);
            pc->bash_event = 1;
            pc->attacks++;
            pc->combat_t = 0.f;
        } else if ((*pressed & s->btn_attack) && !busy_now) {
            if (pc->has_ammo) pc->xbow_state = OSK_XBOW_AIMING;
            else pc->no_ammo = 1;
        }
        break;
    case OSK_XBOW_AIMING:
        if (busy_now) { pc->xbow_state = OSK_XBOW_READY; break; }
        if (*pressed & s->btn_ready) { pc->xbow_state = OSK_XBOW_READY; *pressed &= ~s->btn_ready; break; }
        if (held & s->btn_attack) {
            if (pc->perk_eagle_eye && (held & s->btn_block) && pc->av.cur[OSK_AV_STAMINA] > 0.f) {
                pc->eagle_zoom = 1;
                pc->zoom_fov_mult = pc->bow_zoom_fov > 0.f ? pc->bow_zoom_fov : 0.6f;
                pc->time_scale = zoom_time(pc);
                eagle_drain(pc, dt, g);
            }
            break;
        }
        pc->shot = pc->shot_bolt = 1;
        pc->shot_power = 1.f; /* no draw curve */
        pc->shot_power_shot = pc->perk_power_shot;
        pc->shot_bullseye = pc->perk_bullseye;
        pc->attacks++;
        pc->combat_t = 0.f;
        start(pc, OSK_BODY_ACT_BOW_LOOSE);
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
    /* whatever took the last of the health (a blow, a fall, water, a spell, poison, a script): the player dies of it */
    if (!pc->dead && pc->av.base[OSK_AV_HEALTH] > 0.f && pc->av.cur[OSK_AV_HEALTH] <= 0.f) osk_pcombat_kill(pc);
    if (pc->dead) {
        pc->action = OSK_BODY_ACT_DEATH;
        pc->action_t += dt;
        pc->dead_t += dt;
        pc->def.blocking = 0;
        pc->eagle_zoom = 0;
        pc->zoom_fov_mult = 1.0f;
        pc->time_scale = 1.0f;
        pc->shield_charging = 0;
        f32 cam_s = pc->death_cam_s > 0.f ? pc->death_cam_s : 3.5f;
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
    const int swimming = pl && pl->swimming;
    if (swimming) {
        /* Skyrim LE forbids attacking, shooting, blocking, and bashing while swimming. */
        if (osk_pcombat_drawing(pc) || pc->action == OSK_BODY_ACT_BLOCK) pc->action = OSK_BODY_ACT_NONE;
        pc->attack_held = 0;
        pc->bash_held = 0;
        pc->attack_queued = 0;
        pc->def.blocking = 0;
        pc->eagle_zoom = 0;
        pc->zoom_fov_mult = 1.0f;
        pc->time_scale = 1.0f;
        pc->shield_charging = 0;
        held &= ~(s->btn_attack | s->btn_block);
        pressed &= ~(s->btn_attack | s->btn_block);
    }
    if ((pressed & s->btn_ready) && !busy(pc) && pc->xbow_state != OSK_XBOW_AIMING) start(pc, pc->weapon_drawn ? OSK_BODY_ACT_UNEQUIP : OSK_BODY_ACT_EQUIP);
    if (!pc->crossbow) pc->xbow_state = OSK_XBOW_NONE;
    if (pc->ranged && pc->crossbow) {
        if (pc->weapon_drawn && !swimming) update_crossbow(pc, held, &pressed, s, dt, g);
        else if (pc->xbow_state == OSK_XBOW_AIMING) pc->xbow_state = OSK_XBOW_READY;
        if (!pc->weapon_drawn || swimming) pc->eagle_zoom = 0, pc->zoom_fov_mult = pc->time_scale = 1.0f;
    } else if (pc->ranged && pc->weapon_drawn && !swimming) {
        /* Bow: hold attack draws string, release fires immediately at Skyrim LE draw power (min 0.35),
         * ready cancels draw without sheathing, block activates Eagle Eye (+ Steady Hand) while drawing
         * or triggers Bow Bash when not drawing. */
        if (osk_pcombat_drawing(pc)) {
            if (!(held & s->btn_attack)) pc->let_go = 1;
            if (pressed & s->btn_ready) {
                /* Draw-cancel: lower bow back to ready stance without sheathing */
                pc->action = OSK_BODY_ACT_NONE;
                pc->action_t = 0.f;
                pc->let_go = 0;
                pc->eagle_zoom = 0;
                pc->zoom_fov_mult = 1.0f;
                pc->time_scale = 1.0f;
                pressed &= ~s->btn_ready;
            } else if (pc->let_go) {
                f32 bspd = (pc->speed > 0.f ? pc->speed : 1.f) * (pc->perk_quick_shot ? 1.30f : 1.0f);
                pc->shot = 1;
                pc->shot_bolt = 0;
                pc->shot_power = pc->action == OSK_BODY_ACT_BOW_HOLD ? 1.0f : osk_pcombat_bow_power(pc->action_t, bspd);
                pc->shot_power_shot = (u8)(pc->perk_power_shot && pc->shot_power >= 0.5f);
                pc->shot_bullseye = pc->perk_bullseye;
                pc->eagle_zoom = 0;
                pc->zoom_fov_mult = 1.0f;
                pc->time_scale = 1.0f;
                pc->attacks++;
                pc->combat_t = 0.f;
                start(pc, OSK_BODY_ACT_BOW_LOOSE);
            } else if (pc->perk_eagle_eye && (held & s->btn_block) && pc->av.cur[OSK_AV_STAMINA] > 0.f) {
                pc->eagle_zoom = 1;
                pc->zoom_fov_mult = pc->bow_zoom_fov > 0.f ? pc->bow_zoom_fov : 0.6f;
                pc->time_scale = zoom_time(pc);
                eagle_drain(pc, dt, g);
            } else {
                pc->eagle_zoom = 0;
                pc->zoom_fov_mult = 1.0f;
                pc->time_scale = 1.0f;
            }
        } else {
            pc->eagle_zoom = 0;
            pc->zoom_fov_mult = 1.0f;
            pc->time_scale = 1.0f;
            if ((pressed & s->btn_block) && !busy(pc) && pc->av.cur[OSK_AV_STAMINA] > 0.f) {
                /* Bow Bash */
                osk_av_spend(&pc->av, OSK_AV_STAMINA, osk_combat_bash_cost_ex(0, g), g);
                pc->bash_event = 1;
                pc->attacks++;
                pc->combat_t = 0.f;
            } else if (pressed & s->btn_attack) {
                if (pc->action == OSK_BODY_ACT_BOW_LOOSE) pc->attack_queued = 1;
                else if (!busy(pc)) {
                    if (pc->has_ammo) start(pc, OSK_BODY_ACT_BOW_DRAW);
                    else pc->no_ammo = 1;
                }
            }
        }
        pressed &= ~s->btn_attack;
        pc->attack_held = 0;
    } else {
        pc->eagle_zoom = 0;
        pc->zoom_fov_mult = 1.0f;
        pc->time_scale = 1.0f;
    }

    /* Dual-wielding offhand attack (btn_block = left hand) and dual power attack (both btn_attack + btn_block held). */
    if (!swimming && pc->dual_wield && !pc->ranged) {
        if (pressed & s->btn_block) {
            pc->offhand_held = 1;
            pc->offhand_hold_t = 0.f;
            if (!pc->weapon_drawn && !busy(pc)) { start(pc, OSK_BODY_ACT_EQUIP); pc->offhand_held = 0; }
        }
        if (pc->offhand_held) {
            pc->offhand_hold_t += dt;
            int released = !(held & s->btn_block);
            int power = pc->offhand_hold_t >= pc->power_hold_s;
            int both = (held & s->btn_attack) != 0;
            if (released || power) {
                pc->offhand_held = 0;
                if (both && power) pc->attack_held = 0;
                if (pc->weapon_drawn && (!busy(pc) || (pc->action_t > pc->hit_t + 0.12f && pc->action != OSK_BODY_ACT_STAGGER &&
                                                       pc->action != OSK_BODY_ACT_EQUIP && pc->action != OSK_BODY_ACT_UNEQUIP))) {
                    if (power && pc->av.cur[OSK_AV_STAMINA] > 0.f) {
                        pc->power_dir = classify_power_dir(in, s, pl);
                        pc->offhand_swing = (u8)!both;
                        pc->dual_power = (u8)(both != 0);
                        start_power(pc, both ? pc->weapon_weight : pc->offhand_weight, g);
                    } else {
                        pc->power_dir = OSK_PATK_NONE;
                        pc->offhand_swing = 1;
                        pc->dual_power = 0;
                        start(pc, OSK_BODY_ACT_ATTACK_L);
                    }
                    pc->attacks++;
                    pc->combat_t = 0.f;
                }
            }
        }
    } else {
        pc->offhand_held = 0;
    }

    /* Bash while holding block (shield / weapon bash, Power Bash, Disarming Bash) */
    if (!swimming && pc->weapon_drawn && !pc->ranged && !pc->dual_wield && pc->action == OSK_BODY_ACT_BLOCK) {
        if (pressed & s->btn_attack) {
            pc->bash_held = 1;
            pc->bash_hold_t = 0.f;
            pressed &= ~s->btn_attack;
        }
    }
    if (pc->bash_held) {
        pc->bash_hold_t += dt;
        int rel = !(held & s->btn_attack);
        int pbash = pc->perk_power_bash && pc->bash_hold_t >= pc->power_hold_s;
        if (rel || pbash || !(held & s->btn_block)) {
            pc->bash_held = 0;
            if ((held & s->btn_block) && pc->av.cur[OSK_AV_STAMINA] > 0.f) {
                osk_av_spend(&pc->av, OSK_AV_STAMINA, osk_combat_bash_cost_ex(pbash, g), g);
                pc->bash_event = (u8)(pbash ? 2 : 1);
                pc->attacks++;
                pc->combat_t = 0.f;
            }
        }
    }

    if (pressed & s->btn_attack) {
        pc->attack_held = 1;
        pc->hold_t = 0.f;
        if (!pc->weapon_drawn && !busy(pc)) { start(pc, OSK_BODY_ACT_EQUIP); pc->attack_held = 0; }
    }
    if (pc->attack_held) {
        pc->hold_t += dt;
        int released = !(held & s->btn_attack);
        int power = pc->hold_t >= pc->power_hold_s;
        if (released || power) {
            pc->attack_held = 0;
            if (pc->weapon_drawn) {
                if (!busy(pc) || (pc->action_t > pc->hit_t + 0.12f && pc->action != OSK_BODY_ACT_STAGGER &&
                                  pc->action != OSK_BODY_ACT_EQUIP && pc->action != OSK_BODY_ACT_UNEQUIP)) {
                    if (power && pc->av.cur[OSK_AV_STAMINA] > 0.f) {
                        int dual_p = pc->dual_wield && ((held & s->btn_block) != 0);
                        if (dual_p) pc->offhand_held = 0;
                        pc->power_dir = classify_power_dir(in, s, pl);
                        pc->offhand_swing = 0;
                        pc->dual_power = (u8)dual_p;
                        start_power(pc, pc->weapon_weight, g);
                    } else {
                        pc->power_dir = OSK_PATK_NONE;
                        pc->offhand_swing = 0;
                        pc->dual_power = 0;
                        start(pc, pc->dual_wield ? OSK_BODY_ACT_ATTACK_R
                                                 : (pc->swing_left ? OSK_BODY_ACT_ATTACK_L : OSK_BODY_ACT_ATTACK_R));
                        if (!pc->dual_wield) pc->swing_left ^= 1;
                    }
                    pc->attacks++;
                    pc->combat_t = 0.f;
                } else if (busy(pc)) {
                    pc->attack_queued = 1; /* chain after the current swing's hit frame */
                }
            }
        }
    }
    /* block & Shield Charge (disabled while dual-wielding two weapons) */
    int want_block = !swimming && pc->weapon_drawn && !pc->ranged && !pc->dual_wield && (held & s->btn_block) && !pc->attack_held;
    if (want_block && pc->action == OSK_BODY_ACT_NONE) start(pc, OSK_BODY_ACT_BLOCK);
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
        pc->action_t += dt;
        if (pc->action == OSK_BODY_ACT_EQUIP && pc->action_t >= pc->action_len * 0.5f) pc->weapon_drawn = 1;
        if (pc->action == OSK_BODY_ACT_UNEQUIP && pc->action_t >= pc->action_len * 0.5f) pc->weapon_drawn = 0;
        if (pc->action != OSK_BODY_ACT_BLOCK && pc->action != OSK_BODY_ACT_BOW_HOLD && pc->action_t >= pc->action_len) {
            u32 was = pc->action;
            pc->action = OSK_BODY_ACT_NONE;
            if (was == OSK_BODY_ACT_BLOCK_HIT && want_block) start(pc, OSK_BODY_ACT_BLOCK);
            if (was == OSK_BODY_ACT_BOW_DRAW) {
                const u8 go = pc->let_go;
                start(pc, OSK_BODY_ACT_BOW_HOLD);
                pc->let_go = go;
            } else if (pc->ranged && pc->crossbow) {
                /* the next press was kept for the reload (update_crossbow) */
            } else if (pc->attack_queued && pc->ranged && !swimming) {
                pc->attack_queued = 0;
                if (pc->weapon_drawn && pc->has_ammo) {
                    start(pc, OSK_BODY_ACT_BOW_DRAW);
                    pc->let_go = !(held & s->btn_attack);
                }
            } else if (pc->attack_queued && pc->weapon_drawn && !swimming) {
                pc->attack_queued = 0;
                pc->power_dir = OSK_PATK_NONE;
                pc->dual_power = pc->offhand_swing = 0;
                start(pc, pc->swing_left && !pc->dual_wield ? OSK_BODY_ACT_ATTACK_L : OSK_BODY_ACT_ATTACK_R);
                if (!pc->dual_wield) pc->swing_left ^= 1;
                pc->attacks++;
                pc->combat_t = 0.f;
            }
        }
    }
    osk_av_regen(&pc->av, pc->in_combat, dt, g);
}

int osk_pcombat_swing_window(const OskPlayerCombat *pc, int *power) {
    u32 a = pc->action;
    if (a != OSK_BODY_ACT_ATTACK_R && a != OSK_BODY_ACT_ATTACK_L && a != OSK_BODY_ACT_POWER) return 0;
    if (pc->hit_resolved) return 0;
    if (power) *power = a == OSK_BODY_ACT_POWER;
    return pc->action_t >= pc->hit_t - 0.1f && pc->action_t <= pc->hit_t + 0.12f;
}

void osk_pcombat_swing_done(OskPlayerCombat *pc, u32 targets_hit) {
    pc->hit_resolved = 1;
    if (targets_hit) {
        pc->hits_dealt += targets_hit;
        pc->combat_t = 0.f;
    }
}

OskHitResult osk_pcombat_take_hit(OskPlayerCombat *pc, const OskHit *hit, const f32 from[3], const OskPlayer *pl,
                                  const OskCombatGmst *g) {
    OskDefense d = pc->def;
    d.blocking = (u8)(pc->def.blocking && pl && osk_combat_facing(pl->pos, pl->heading, from, 1.05f));
    OskHitResult r;
    if (pc->dead) { memset(&r, 0, sizeof r); return r; }
    OskHit scaled = *hit;
    scaled.weapon_damage *= osk_difficulty_taken;
    scaled.crit_damage *= osk_difficulty_taken; /* the whole blow (osk_combat_difficulty_mult), not only what is no critical */
    r = osk_combat_resolve(&scaled, &d, &pc->av, g);
    pc->hits_taken++;
    pc->combat_t = 0.f;
    if (r.killed) {
        osk_pcombat_kill(pc);
    } else if (r.guard_break) {
        start(pc, OSK_BODY_ACT_STAGGER);
        pc->attack_queued = 0;
    } else if (r.block_hit) {
        start(pc, OSK_BODY_ACT_BLOCK_HIT);
    } else if (r.stagger) {
        start(pc, OSK_BODY_ACT_STAGGER);
        pc->attack_queued = 0;
    }
    if (pc->perk_avoid_death) osk_pcombat_avoid_death(pc);
    return r;
}
