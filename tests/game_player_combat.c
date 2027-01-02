/* engine/game player combat host tests (Agent G1): tap vs hold attacks, power attack stamina, swing window, block
 * facing, stagger, death + revive, sprint drain, fall damage. Synthetic input; the body is not initialised, so action
 * durations are the built-in fallbacks (light 0.9 s, power 1.5 s). */
#include "game/player_combat.h"
#include "game/stats.h"
#include "core_check.h"

#include <math.h>
#include <string.h>

#define DT (1.f / 60.f)

static OskGameSettings S;
static OskCombatGmst G;

static void step(OskPlayerCombat *pc, const OskPlayer *pl, u32 held, u32 pressed) {
    OskInput in;
    memset(&in, 0, sizeof in);
    in.buttons = held, in.pressed = pressed;
    osk_pcombat_update(pc, &in, &S, pl, DT, &G);
}

static void hold(OskPlayerCombat *pc, const OskPlayer *pl, u32 btn, f32 secs) {
    step(pc, pl, btn, btn);
    for (f32 t = DT; t < secs; t += DT) step(pc, pl, btn, 0);
}

static void idle(OskPlayerCombat *pc, const OskPlayer *pl, f32 secs) {
    for (f32 t = 0.f; t < secs; t += DT) step(pc, pl, 0, 0);
}

static void stick(OskPlayerCombat *pc, const OskPlayer *pl, u32 held, u32 pressed, f32 x, f32 y) {
    OskInput in;
    memset(&in, 0, sizeof in);
    in.buttons = held, in.pressed = pressed, in.lx = x, in.ly = S.stick_y_down_positive ? -y : y;
    osk_pcombat_update(pc, &in, &S, pl, DT, &G);
}
/* A weapon in each hand, or nothing in either: whose blow each button is, and what both together are. */
static void two_hands(void) {
    OskPlayer pl;
    memset(&pl, 0, sizeof pl);
    pl.grounded = 1;
    for (int fists = 0; fists < 2; fists++) {
        OskPlayerCombat pc;
        osk_pcombat_init(&pc);
        pc.weapon_drawn = 1, pc.dual_wield = !fists, pc.fists = (u8)fists, pc.weapon.unarmed = (u8)fists;
        pc.weapon_weight = pc.offhand_weight = 9.f;
        pc.av.base[OSK_AV_STAMINA] = pc.av.cur[OSK_AV_STAMINA] = 300.f;
        const u32 both = S.btn_attack | S.btn_block;
        /* the left button: the left hand, never a block */
        hold(&pc, &pl, S.btn_block, 0.04f);
        CHECK(!pc.def.blocking && pc.action == OSK_BODY_ACT_NONE); /* (it waits for the other button: fDualCastChordTime) */
        hold(&pc, &pl, S.btn_block, 0.1f);
        CHECK(!pc.def.blocking && pc.action == OSK_BODY_ACT_ATTACK_L && pc.offhand_swing);
        idle(&pc, &pl, 2.f);
        hold(&pc, &pl, S.btn_attack, 0.1f);
        idle(&pc, &pl, DT);
        CHECK(pc.action == OSK_BODY_ACT_ATTACK_R && !pc.offhand_swing);
        idle(&pc, &pl, 2.f);
        /* both tapped: one blow of both, for no stamina */
        u32 a0 = pc.attacks;
        hold(&pc, &pl, both, 0.1f);
        idle(&pc, &pl, DT);
        CHECK(pc.action == OSK_BODY_ACT_ATTACK_R && pc.both);
        idle(&pc, &pl, 2.f);
        CHECK(pc.attacks == a0 + 1 && pc.av.cur[OSK_AV_STAMINA] > 299.f);
        /* both held: a flurry, left, right, left (one fist's three blows have no hands to tell apart), each for its stamina */
        hold(&pc, &pl, both, 0.4f);
        CHECK(pc.action == OSK_BODY_ACT_POWER && pc.dual_power && !pc.both && osk_pcombat_power_mode(&pc) == OSK_PATK_DUAL);
        CHECK(pc.weapon.power_mult == (fists ? 1.f : 1.5f));
        pc.blow_n = 3, pc.blow_t[1] = pc.blow_t[0] + 0.3f, pc.blow_t[2] = pc.blow_t[0] + 0.6f; /* (the clip's; there is none here) */
        const f32 each = pc.blow_cost;
        u32 n = 0;
        for (int i = 0; i < 120 && pc.action == OSK_BODY_ACT_POWER; i++) {
            if (osk_pcombat_swing_window(&pc, NULL) && pc.action_t >= pc.hit_t) {
                CHECK(pc.offhand_swing == (!fists && n != 1));
                n++;
                CHECK(fabsf(300.f - each * (f32)n - pc.av.cur[OSK_AV_STAMINA]) < 0.01f);
                osk_pcombat_swing_done(&pc, 1);
            }
            idle(&pc, &pl, DT);
        }
        CHECK(n == 3 && pc.hits_dealt == 3);
        /* the left alone, held: a power attack of its own */
        idle(&pc, &pl, 2.f);
        pc.av.cur[OSK_AV_STAMINA] = 300.f;
        hold(&pc, &pl, S.btn_block, 0.4f);
        CHECK(pc.action == OSK_BODY_ACT_POWER && !pc.dual_power && pc.offhand_swing);
        idle(&pc, &pl, 2.f);
    }
}
/* A power attack goes the way the stick does, and the clip carries him: the stick does not. */
static void power_moves(void) {
    static const struct { f32 x, y; u8 dir; s8 side; } k[] = {{0, 0, OSK_PATK_STANDING, 1}, {0, 1, OSK_PATK_FORWARD, 1},
        {-1, 0, OSK_PATK_SIDEWAYS, -1}, {1, 0, OSK_PATK_SIDEWAYS, 1}, {0, -1, OSK_PATK_BACKWARD, 1}};
    for (u32 i = 0; i < sizeof k / sizeof k[0]; i++) {
        OskPlayer pl;
        OskPlayerCombat pc;
        memset(&pl, 0, sizeof pl);
        pl.grounded = 1;
        osk_pcombat_init(&pc);
        pc.weapon_drawn = 1;
        stick(&pc, &pl, S.btn_attack, S.btn_attack, k[i].x, k[i].y);
        for (int f = 0; f < 24; f++) stick(&pc, &pl, S.btn_attack, 0, k[i].x, k[i].y);
        CHECK(pc.action == OSK_BODY_ACT_POWER && pc.power_dir == k[i].dir && pc.driven);
        if (k[i].x != 0.f) CHECK(pc.power_side == k[i].side);
        for (int f = 0; f < 120; f++) stick(&pc, &pl, 0, 0, k[i].x, k[i].y);
        CHECK(pc.action == OSK_BODY_ACT_NONE && !pc.driven);
    }
}

/* When a press counts (#297; TESV.exe's AttackBlockHandler and 1HM_AttackBehavior): a swing took until the button was let go to
 * begin, and a power attack or a block waited for the swings before it. */
static void buttons(void) {
    OskPlayer pl;
    OskPlayerCombat pc;
    memset(&pl, 0, sizeof pl);
    pl.grounded = 1;
    osk_pcombat_init(&pc);
    pc.weapon_drawn = 1;
    /* the press is the swing, and held on for 0.3 s the power attack takes over from it */
    step(&pc, &pl, S.btn_attack, S.btn_attack);
    CHECK(pc.action == OSK_BODY_ACT_ATTACK_R && pc.attacks == 1);
    for (f32 t = DT; t < 0.28f; t += DT) step(&pc, &pl, S.btn_attack, 0);
    CHECK(pc.action == OSK_BODY_ACT_ATTACK_R);
    for (int i = 0; i < 3; i++) step(&pc, &pl, S.btn_attack, 0);
    CHECK(pc.action == OSK_BODY_ACT_POWER && pc.attacks == 2);
    CHECK(pc.hit_t - pc.action_t < 0.27f && pc.hit_t - pc.action_t > 0.2f); /* (it takes over with the arm up: an iron sword's lands 0.27 s later) */
    /* nothing follows a power attack but what is pressed once it is over; held on, the next one two seconds after the first */
    for (f32 t = 0.f; t < 0.86f; t += DT) step(&pc, &pl, S.btn_attack, 0);
    hold(&pc, &pl, S.btn_attack, 0.1f);
    CHECK(pc.action == OSK_BODY_ACT_POWER && pc.attacks == 2);
    idle(&pc, &pl, 1.f);
    CHECK(pc.action == OSK_BODY_ACT_NONE && pc.attacks == 2);
    pc.av.cur[OSK_AV_STAMINA] = 100.f;
    hold(&pc, &pl, S.btn_attack, 2.2f);
    CHECK(pc.attacks == 4 && pc.action == OSK_BODY_ACT_NONE);
    for (int i = 0; i < 10; i++) step(&pc, &pl, S.btn_attack, 0);
    CHECK(pc.attacks == 5 && pc.action == OSK_BODY_ACT_POWER);
    idle(&pc, &pl, 2.f);
    /* pressed before the weapon swings (0.26 s here) a second press is none; after it, the swing follows; a third is no more */
    u32 a0 = pc.attacks;
    hold(&pc, &pl, S.btn_attack, 0.05f);
    idle(&pc, &pl, 0.05f);
    hold(&pc, &pl, S.btn_attack, 0.05f);
    idle(&pc, &pl, 2.f);
    CHECK(pc.attacks == a0 + 1);
    hold(&pc, &pl, S.btn_attack, 0.05f);
    idle(&pc, &pl, 0.3f);
    for (int i = 0; i < 3; i++) hold(&pc, &pl, S.btn_attack, 0.03f), idle(&pc, &pl, 0.03f);
    idle(&pc, &pl, 3.f);
    CHECK(pc.attacks == a0 + 3);
    /* a power attack cuts into a swing, also with the next one already asked for */
    pc.av.cur[OSK_AV_STAMINA] = 100.f;
    hold(&pc, &pl, S.btn_attack, 0.05f);
    step(&pc, &pl, 0, 0);
    hold(&pc, &pl, S.btn_attack, 0.35f);
    CHECK(pc.action == OSK_BODY_ACT_POWER && !pc.attack_queued);
    idle(&pc, &pl, 2.f);
    /* a block comes as the swing lets go (0.6 s here), instead of the swing that was to follow */
    a0 = pc.attacks;
    hold(&pc, &pl, S.btn_attack, 0.05f);
    idle(&pc, &pl, 0.3f);
    hold(&pc, &pl, S.btn_attack, 0.05f);
    CHECK(pc.attack_queued);
    step(&pc, &pl, S.btn_block, S.btn_block);
    for (f32 t = 0.f; t < 0.22f; t += DT) step(&pc, &pl, S.btn_block, 0);
    CHECK(pc.action == OSK_BODY_ACT_BLOCK && pc.def.blocking && pc.attacks == a0 + 1);
    idle(&pc, &pl, 1.f);
    CHECK(pc.action == OSK_BODY_ACT_NONE && pc.attacks == a0 + 1);
    /* two blades: a hand's power attack takes over from its own swing, not from the other's; both hands' waits its turn */
    pc.dual_wield = 1, pc.offhand_speed = 1.f, pc.av.cur[OSK_AV_STAMINA] = 100.f;
    hold(&pc, &pl, S.btn_attack, 0.08f);
    CHECK(pc.action == OSK_BODY_ACT_ATTACK_R);
    hold(&pc, &pl, S.btn_block, 0.4f);
    CHECK(pc.action == OSK_BODY_ACT_ATTACK_R);
    idle(&pc, &pl, 2.f);
    hold(&pc, &pl, S.btn_attack, 0.08f);
    hold(&pc, &pl, S.btn_attack | S.btn_block, 0.35f);
    CHECK(pc.action == OSK_BODY_ACT_ATTACK_R && pc.attack_queued == (OSK_PRESS_BOTH | OSK_PRESS_POWER));
    idle(&pc, &pl, 0.3f);
    CHECK(pc.action == OSK_BODY_ACT_POWER && pc.dual_power);
}

int main(void) {
    osk_game_settings_defaults(&S);
    osk_combat_gmst_defaults(&G);
    two_hands();
    power_moves();
    OskPlayer pl;
    memset(&pl, 0, sizeof pl);
    pl.grounded = 1;
    OskPlayerCombat pc;
    osk_pcombat_init(&pc);
    CHECK(!pc.weapon_drawn);

    /* attack with the weapon sheathed draws it first */
    hold(&pc, &pl, S.btn_attack, 0.05f);
    CHECK(pc.action == OSK_BODY_ACT_EQUIP);
    idle(&pc, &pl, 1.2f);
    CHECK(pc.weapon_drawn && pc.action == OSK_BODY_ACT_NONE);

    /* tap = light attack (right, then left), no stamina */
    hold(&pc, &pl, S.btn_attack, 0.1f);
    idle(&pc, &pl, DT);
    CHECK(pc.action == OSK_BODY_ACT_ATTACK_R);
    CHECK(fabsf(pc.av.cur[OSK_AV_STAMINA] - 100.f) < 1e-3f);
    /* swing window opens around the hit frame (0.4 * 0.9 s = 0.36 s) */
    int power = -1, opened = 0;
    for (int i = 0; i < 60; i++) {
        if (osk_pcombat_swing_window(&pc, &power)) { opened = 1; break; }
        idle(&pc, &pl, DT);
    }
    CHECK(opened && power == 0);
    CHECK(pc.action_t >= pc.hit_t - 0.1f - 1e-4f);
    osk_pcombat_swing_done(&pc, 1);
    CHECK(!osk_pcombat_swing_window(&pc, NULL)); /* one outcome per swing */
    /* TESV.exe: the player is in combat while enemies fight them, not because they swung (the regen rates go by it) */
    CHECK(pc.hits_dealt == 1 && !pc.in_combat);
    pc.hostiles_engaged = 1;
    idle(&pc, &pl, 1.0f);
    CHECK(pc.action == OSK_BODY_ACT_NONE && pc.in_combat);
    pc.hostiles_engaged = 0;
    idle(&pc, &pl, DT);
    CHECK(!pc.in_combat);
    hold(&pc, &pl, S.btn_attack, 0.1f);
    idle(&pc, &pl, DT);
    CHECK(pc.action == OSK_BODY_ACT_ATTACK_L);
    idle(&pc, &pl, 1.0f);

    /* hold = power attack: (fStaminaAttackWeaponBase + weight) x fPowerAttackStaminaPenalty 2 = 58 */
    hold(&pc, &pl, S.btn_attack, 0.4f);
    CHECK(pc.action == OSK_BODY_ACT_POWER);
    CHECK(pc.av.cur[OSK_AV_STAMINA] > 99.f); /* paid as it lands, not as it begins */
    while (pc.action_t < pc.hit_t) idle(&pc, &pl, DT);
    CHECK(fabsf(pc.av.cur[OSK_AV_STAMINA] - 42.f) < 0.5f);
    CHECK(osk_pcombat_swing_window(&pc, &power) == 0 || power == 1);
    idle(&pc, &pl, 1.6f);
    CHECK(pc.action == OSK_BODY_ACT_NONE);
    CHECK(pc.attacks == 4); /* (the press of the last was a swing first) */

    /* chained attack: tap during the swing after the hit frame queues the next one */
    hold(&pc, &pl, S.btn_attack, 0.05f);
    idle(&pc, &pl, 0.55f);
    u32 a0 = pc.attacks;
    hold(&pc, &pl, S.btn_attack, 0.05f);
    idle(&pc, &pl, DT);
    CHECK(pc.attacks == a0 + 1);
    idle(&pc, &pl, 2.0f);

    /* hammering the button is no faster than the clip lets one blow follow the other (0.67 x 0.9 s) */
    a0 = pc.attacks;
    for (int i = 0; i < 600; i++) step(&pc, &pl, i % 4 < 2 ? S.btn_attack : 0, i % 4 == 0 ? S.btn_attack : 0);
    CHECK(pc.attacks - a0 >= 15 && pc.attacks - a0 <= 17);
    /* ... nor is the blade in the left hand (alone beside a staff or spell, or one of two), whichever buttons are hammered */
    idle(&pc, &pl, 2.0f);
    pc.dual_wield = 1, pc.offhand_speed = 1.f;
    a0 = pc.attacks;
    for (int i = 0; i < 600; i++) step(&pc, &pl, i % 4 < 2 ? S.btn_block : 0, i % 4 == 0 ? S.btn_block : 0);
    CHECK(pc.attacks - a0 >= 15 && pc.attacks - a0 <= 17 && pc.offhand_swing && pc.action == OSK_BODY_ACT_ATTACK_L);
    idle(&pc, &pl, 2.0f);
    a0 = pc.attacks;
    for (int i = 0; i < 600; i++) {
        const u32 b = i % 8 < 4 ? S.btn_block : S.btn_attack;
        step(&pc, &pl, i % 4 < 2 ? b : 0, i % 4 == 0 ? b : 0);
    }
    CHECK(pc.attacks - a0 >= 15 && pc.attacks - a0 <= 17);
    pc.dual_wield = 0;
    idle(&pc, &pl, 2.0f);
    buttons();

    /* block: held L with weapon drawn; incoming hit from the front is blocked, from behind it is not */
    pl.pos[0] = pl.pos[1] = pl.pos[2] = 0.f;
    pl.heading = 0.f;
    step(&pc, &pl, S.btn_block, S.btn_block);
    CHECK(pc.action == OSK_BODY_ACT_BLOCK && pc.def.blocking);
    OskHit wolf = {.weapon_damage = 6.f, .npc_attacker = 1};
    f32 front[3] = {0, 80, 0}, back[3] = {0, -80, 0};
    OskHitResult r = osk_pcombat_take_hit(&pc, &wolf, front, &pl, &G);
    CHECK(r.block_hit && r.blocked > 0.f);
    CHECK(pc.action == OSK_BODY_ACT_BLOCK_HIT);
    for (int i = 0; i < 80; i++) step(&pc, &pl, S.btn_block, 0);
    CHECK(pc.action == OSK_BODY_ACT_BLOCK); /* back to block while held */
    r = osk_pcombat_take_hit(&pc, &wolf, back, &pl, &G);
    CHECK(!r.block_hit && r.damage > 0.f);
    idle(&pc, &pl, 0.1f);
    CHECK(pc.action == OSK_BODY_ACT_NONE);

    /* power attack received unblocked: stagger, movement masked */
    wolf.power = 1, wolf.stagger = 0.4f, wolf.rng_roll = 0.1f;
    r = osk_pcombat_take_hit(&pc, &wolf, front, &pl, &G);
    CHECK(r.stagger && pc.action == OSK_BODY_ACT_STAGGER);
    OskInput in = {S.btn_sprint | S.btn_jump, S.btn_jump, 0.f, 1.f, 0.f, 0.f};
    osk_pcombat_filter_input(&pc, &S, &in);
    CHECK(in.ly == 0.f && !(in.pressed & S.btn_jump) && !(in.buttons & S.btn_sprint));
    idle(&pc, &pl, 0.5f);
    const f32 into = pc.action_t;
    r = osk_pcombat_take_hit(&pc, &wolf, front, &pl, &G);
    CHECK(r.stagger && into > 0.4f && pc.action_t == into); /* a second one does not begin it anew (#289) */
    idle(&pc, &pl, 0.7f);
    CHECK(pc.action == OSK_BODY_ACT_NONE);

    /* regen back to full out of combat */
    idle(&pc, &pl, 12.f);
    CHECK(!pc.in_combat);
    idle(&pc, &pl, 60.f);
    CHECK(pc.av.cur[OSK_AV_HEALTH] > 99.9f && pc.av.cur[OSK_AV_STAMINA] > 99.9f);

    /* sprint drain: 7 * (1 + 0.02 * 9) = 8.26 stamina/s; empty stamina masks sprint */
    pl.sprinting = 1;
    idle(&pc, &pl, 1.0f);
    CHECK(fabsf(pc.av.cur[OSK_AV_STAMINA] - (100.f - 8.26f)) < 0.3f);
    idle(&pc, &pl, 15.f);
    CHECK(pc.av.cur[OSK_AV_STAMINA] < 1.f);
    in.buttons = S.btn_sprint;
    in.pressed = S.btn_sprint;
    osk_pcombat_filter_input(&pc, &S, &in);
    CHECK(!(in.buttons & S.btn_sprint));
    pl.sprinting = 0;
    /* no power attack (stamina 0): it stays the light one */
    hold(&pc, &pl, S.btn_attack, 0.4f);
    CHECK(pc.action == OSK_BODY_ACT_ATTACK_R || pc.action == OSK_BODY_ACT_ATTACK_L);
    idle(&pc, &pl, 70.f);

    /* fall damage: 1000 units => (400 * 0.1)^1.45 ~ 210 => dead; signals reload_requested (no auto-revive by default) */
    pl.landed = 1;
    pl.last_fall_height = 700.f;
    pl.submersion = 0.8f; /* deep water (>= 0.7) -> 0 fall damage */
    step(&pc, &pl, 0, 0);
    pl.landed = 0;
    pl.submersion = 0.f;
    CHECK(pc.last_fall_damage == 0.f && !pc.dead);

    pl.landed = 1;
    pl.last_fall_height = 700.f;
    pc.perk_cushioned = 1;
    pc.wearing_heavy_armor = 1;
    step(&pc, &pl, 0, 0);
    pl.landed = 0;
    CHECK(fabsf(pc.last_fall_damage - 0.5f * powf(10.f, 1.45f)) < 0.05f && !pc.dead);
    pc.perk_cushioned = 0;

    pl.landed = 1;
    pl.last_fall_height = 1000.f;
    step(&pc, &pl, 0, 0);
    pl.landed = 0;
    CHECK(pc.dead && pc.action == OSK_BODY_ACT_DEATH && !pc.reload_requested);
    in.buttons = S.btn_attack;
    in.lx = 1.f;
    osk_pcombat_filter_input(&pc, &S, &in);
    CHECK(in.buttons == 0 && in.lx == 0.f);
    r = osk_pcombat_take_hit(&pc, &wolf, front, &pl, &G);
    CHECK(r.damage == 0.f); /* no hits on the dead */
    idle(&pc, &pl, 5.2f);
    CHECK(pc.dead && pc.reload_requested); /* stays dead and requests save reload */
    /* optional debug auto-revive override */
    pc.debug_auto_revive = 1;
    idle(&pc, &pl, 3.0f);
    CHECK(!pc.dead && pc.av.cur[OSK_AV_HEALTH] == pc.av.base[OSK_AV_HEALTH]);
    pc.debug_auto_revive = 0;

    pc.weapon_drawn = 0;
    osk_pcombat_sync_player(&pc, &pl);
    CHECK(!pl.weapon_drawn);
    pc.weapon_drawn = 1;
    osk_pcombat_sync_player(&pc, &pl);
    CHECK(pl.weapon_drawn); /* his armour slows him more now */

    /* whatever took the health (a spell, poison, a script), the player dies of it, also without moving (no OskPlayer, as
     * behind a door's fade), and can play again after a load: no state of the dead is left */
    osk_pcombat_init(&pc);
    pc.weapon_drawn = 1;
    hold(&pc, &pl, S.btn_attack, 0.1f);
    pc.av.cur[OSK_AV_HEALTH] = 0.f;
    step(&pc, NULL, 0, 0);
    CHECK(pc.dead && pc.action == OSK_BODY_ACT_DEATH && !pc.reload_requested);
    osk_pcombat_kill(&pc); /* dies once: the death camera does not begin again */
    idle(&pc, NULL, 2.f);
    osk_pcombat_kill(&pc);
    idle(&pc, NULL, 3.2f);
    CHECK(pc.dead && pc.reload_requested);
    osk_pcombat_revive(&pc);
    CHECK(!pc.dead && !pc.reload_requested && pc.av.cur[OSK_AV_HEALTH] == pc.av.base[OSK_AV_HEALTH]);
    idle(&pc, &pl, 5.f);
    CHECK(!pc.dead && !pc.reload_requested && pc.action == OSK_BODY_ACT_NONE);
    memset(&in, 0, sizeof in);
    in.lx = 1.f;
    osk_pcombat_filter_input(&pc, &S, &in);
    CHECK(in.lx == 1.f); /* walks again */

    /* bow draw power formula, quick-release, draw-cancel, Eagle Eye + Steady Hand, Quick Shot, Ranger */
    CHECK(fabsf(osk_pcombat_bow_power(0.2f, 1.0f) - 0.35f) < 1e-5f);
    CHECK(fabsf(osk_pcombat_bow_power(0.8f, 1.0f) - 0.35f) < 1e-5f);
    CHECK(fabsf(osk_pcombat_bow_power(0.8f + 0.5f * (1.6667f - 0.8f), 1.0f) - 0.675f) < 1e-3f);
    CHECK(fabsf(osk_pcombat_bow_power(1.6667f, 1.0f) - 1.0f) < 1e-5f);
    CHECK(fabsf(osk_pcombat_bow_power(0.8f + (1.6667f - 0.8f) / 1.3f, 1.3f) - 1.0f) < 1e-4f);

    osk_pcombat_init(&pc);
    pc.weapon_drawn = 1;
    pc.ranged = 1;
    pc.has_ammo = 1;
    pc.perk_eagle_eye = 1;
    pc.perk_steady_hand = 2;
    pc.perk_ranger = 1;
    /* quick release (< 0.8s) fires at 0.35f power, but not before the arrow is nocked and the string is drawn some way
     * (InitiateWinBegin), and when the release clip lets it fly */
    hold(&pc, &pl, S.btn_attack, 0.2f);
    step(&pc, &pl, 0, 0);
    CHECK(!pc.shot && pc.action == OSK_BODY_ACT_BOW_DRAW);
    idle(&pc, &pl, OSK_BOW_LET_GO_S - 0.2f - 3 * DT);
    CHECK(!pc.shot && pc.action == OSK_BODY_ACT_BOW_DRAW);
    idle(&pc, &pl, OSK_BOW_FLIES_S + 5 * DT);
    CHECK(pc.shot == 1 && fabsf(pc.shot_power - 0.35f) < 1e-4f);
    pc.shot = 0;
    idle(&pc, &pl, 1.5f);
    /* draw + Eagle Eye + Steady Hand + Ranger filter + draw-cancel keeps bow drawn */
    step(&pc, &pl, S.btn_attack, S.btn_attack);
    step(&pc, &pl, S.btn_attack | S.btn_block, S.btn_block);
    CHECK(pc.eagle_zoom == 1 && fabsf(pc.time_scale - 0.50f) < 1e-4f);
    /* the view narrows by 0.6 x 50 degrees, slowly at first; it lasts while the arrow leaves and is over with the attack */
    const f32 fov = 65.f * 3.14159265f / 180.f;
    CHECK(pc.zoom_amt < 0.1f && osk_pcombat_zoom_fov(&pc, fov) > 0.9f);
    hold(&pc, &pl, S.btn_attack | S.btn_block, 1.f);
    CHECK(fabsf(pc.zoom_amt - 0.6f) < 0.02f && fabsf(osk_pcombat_zoom_fov(&pc, fov) - 35.f / 65.f) < 0.02f);
    step(&pc, &pl, S.btn_block, 0);
    step(&pc, &pl, S.btn_block, 0);
    CHECK(pc.action == OSK_BODY_ACT_BOW_LOOSE && pc.eagle_zoom && pc.zoom_amt > 0.5f);
    pc.shot = 0;
    idle(&pc, &pl, 1.5f);
    CHECK(!pc.eagle_zoom && pc.zoom_amt == 0.f && osk_pcombat_zoom_fov(&pc, fov) == 1.f && pc.time_scale == 1.f);
    /* ten stamina a second of the player's own time, however slowly the world runs */
    for (int slow = 0; slow < 2; slow++) {
        pc.av.cur[OSK_AV_STAMINA] = 100.f;
        pc.world_time = slow ? 0.5f : 1.f;
        step(&pc, &pl, S.btn_attack, S.btn_attack);
        hold(&pc, &pl, S.btn_attack, 0.5f);
        const f32 had = pc.av.cur[OSK_AV_STAMINA];
        for (int i = 0; i < 30; i++) step(&pc, &pl, S.btn_attack | S.btn_block, i ? 0 : S.btn_block);
        CHECK(fabsf(had - pc.av.cur[OSK_AV_STAMINA] - 30.f * DT * (slow ? 20.f : 10.f)) < 0.1f);
        step(&pc, &pl, 0, 0);
        idle(&pc, &pl, 1.5f);
        pc.shot = 0;
    }
    pc.world_time = 0.f;
    /* used up, it does not come back before the button is pressed again */
    pc.av.cur[OSK_AV_STAMINA] = 0.5f;
    step(&pc, &pl, S.btn_attack, S.btn_attack);
    hold(&pc, &pl, S.btn_attack | S.btn_block, 0.3f);
    CHECK(!pc.eagle_zoom && pc.zoom_spent);
    pc.av.cur[OSK_AV_STAMINA] = 50.f;
    step(&pc, &pl, S.btn_attack | S.btn_block, 0);
    CHECK(!pc.eagle_zoom);
    step(&pc, &pl, S.btn_attack, 0);
    step(&pc, &pl, S.btn_attack | S.btn_block, S.btn_block);
    CHECK(pc.eagle_zoom);
    OskInput rin = {0, 0, 1.f, -1.f, 0.f, 0.f};
    osk_pcombat_filter_input(&pc, &S, &rin);
    CHECK(fabsf(rin.lx - 1.f) < 1e-4f); /* Ranger keeps full speed */
    step(&pc, &pl, S.btn_attack | S.btn_ready, S.btn_ready);
    CHECK(pc.action == OSK_BODY_ACT_NONE && pc.weapon_drawn && !pc.shot); /* draw cancelled, NOT sheathed */

    /* swimming forbids attacking, shooting, and blocking */
    pl.swimming = 1;
    step(&pc, &pl, S.btn_attack, S.btn_attack);
    CHECK(pc.action == OSK_BODY_ACT_NONE);
    pc.ranged = 0;
    step(&pc, &pl, S.btn_block, S.btn_block);
    CHECK(!pc.def.blocking);
    pl.swimming = 0;

    /* directional power attacks + bashing (Bash / Power Bash / Deadly Bash / Disarming Bash) */
    osk_pcombat_init(&pc);
    pc.weapon_drawn = 1;
    pc.perk_power_bash = 1;
    pc.perk_deadly_bash = 1;
    step(&pc, &pl, S.btn_block, S.btn_block);
    step(&pc, &pl, S.btn_block | S.btn_attack, S.btn_attack);
    CHECK(pc.action == OSK_BODY_ACT_BASH_INTRO && !pc.bash_event); /* the arm goes back while the button is held */
    for (int i = 0; i < 60 && !pc.bash_event; i++) step(&pc, &pl, S.btn_block | S.btn_attack, 0);
    CHECK(pc.bash_event == 2 && pc.action == OSK_BODY_ACT_BASH_POWER); /* Power Bash: at the blow's HitFrame */
    OskHit bh = osk_pcombat_make_bash_hit(&pc, 1, NULL);
    CHECK(bh.kind == OSK_HIT_BASH && bh.weapon_damage > 17.f && bh.weapon_damage < 19.f); /* 20 x (0.1 + 0.15 x 15%) x 1.5 x 5 */
    pc.bash_event = 0;
    idle(&pc, &pl, 0.5f);
    /* forward power attack classification */
    OskInput fwd_pa = {S.btn_attack, S.btn_attack, 0.f, -1.f, 0.f, 0.f};
    osk_pcombat_update(&pc, &fwd_pa, &S, &pl, DT, &G);
    fwd_pa.pressed = 0;
    for (int i = 0; i < 25; i++) osk_pcombat_update(&pc, &fwd_pa, &S, &pl, DT, &G);
    CHECK(pc.action == OSK_BODY_ACT_POWER && pc.power_dir == OSK_PATK_FORWARD);

    /* combat stats helpers */
    osk_stats_reset();
    osk_stat_record_kill(OSK_STAT_KILL_PERSON);
    osk_stat_record_hit(1, 1, 1, 1);
    osk_stat_record_brawl_won();
    CHECK(osk_stat_get("People Killed") == 1 && osk_stat_get("Critical Strikes") == 1 &&
          osk_stat_get("Sneak Attacks") == 1 && osk_stat_get("Backstabs") == 1 &&
          osk_stat_get("Weapons Disarmed") == 1 && osk_stat_get("Brawls Won") == 1);

    CHECK(fabsf(osk_pcombat_reach(&pc, &G) - 141.f) < 1e-3f);
    printf("player combat ok\n");
    return 0;
}
