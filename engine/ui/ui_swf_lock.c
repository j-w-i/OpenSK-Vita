/* Picking a lock: Skyrim's lockpicking movie over the 3D lock (ui_model.c). The pick stands at an angle, somewhere is the
 * sweet spot; the nearer to it, the further the lock turns. Forcing it further wears the pick out. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "game/play_perks.h"
#include "game/skills.h"
#include "inventory/inventory.h"
#include "ui/ui_data.h"
#include "ui/ui_internal.h"
#include "ui/ui_model.h"
#include "ui/ui_swf_int.h"

#define W ui_swf
#define LOCKPICK 0x0000000Au
#define SKELETON_KEY 0x0003A070u
#define PICK_RANGE 90.f    /* degrees to each side */
#define PICK_SPEED 90.f    /* degrees a second, the stick all the way */
#define LOCK_TURN 0.6f     /* seconds to turn it open */
#define INTRO 1.f          /* a new pick goes in */
#define BREAKS 1.f         /* a broken one falls out */
#define OPEN_WAIT 0.4f

/* By difficulty: Skyrim's own settings (fSweetSpot*, fPartialPick*, degrees; fLockpickBreak*, seconds). */
static const struct { const char *name, *set; f32 sweet, partial, breaks; } k_level[5] = {
    {"Novice", "VeryEasy", 30.f, 22.f, 2.f}, {"Apprentice", "Easy", 15.f, 18.f, 1.f}, {"Adept", "Average", 7.5f, 14.f, 0.75f},
    {"Expert", "Hard", 3.75f, 10.f, 0.5f}, {"Master", "VeryHard", 1.875f, 6.f, 0.25f},
};

/* (Ataxia lowers LockpickingMod, which acts through the perk entry like Fortify Lockpicking) */
void osk_ui_lock_set_penalty(f32 penalty_pct) { (void)penalty_pct; }

/* Novice <= 24, Apprentice 25..49, Adept 50..74, Expert 75..99, Master >= 100 */
int ui_lock_tier(u32 lv) { return lv >= 100 ? 4 : lv >= 75 ? 3 : lv >= 50 ? 2 : lv >= 25 ? 1 : 0; }
static f32 by_tier(const char *prefix, const char *tier, f32 fallback) {
    char name[48];
    snprintf(name, sizeof name, "%s%s", prefix, tier);
    return ui_gmst_f(name, fallback);
}
UiLockTuning ui_lock_tuning(int tier, f32 skill, f32 easier, u32 broken_picks) {
    const int t = tier < 0 ? 0 : tier > 4 ? 4 : tier;
    UiLockTuning u;
    u.sweet = by_tier("fSweetSpot", k_level[t].set, k_level[t].sweet) *
                  (ui_gmst_f("fLockpickSkillSweetSpotBase", 0.82f) + ui_gmst_f("fLockpickSkillSweetSpotMult", 0.006f) * skill) * easier +
              (f32)broken_picks * ui_gmst_f("fLockpickBrokenPicksMult", 0.f);
    u.partial = by_tier("fPartialPick", k_level[t].set, k_level[t].partial) *
                (ui_gmst_f("fLockpickSkillPartialPickBase", 0.775f) + ui_gmst_f("fLockpickSkillPartialPickMult", 0.015f) * skill);
    u.breaks = by_tier("fLockpickBreak", k_level[t].name, k_level[t].breaks) *
               (ui_gmst_f("fLockpickBreakSkillBase", 1.f) + ui_gmst_f("fLockpickBreakSkillMult", 0.005f) * skill);
    if (u.sweet < 0.5f) u.sweet = 0.5f;
    if (u.breaks < 0.05f) u.breaks = 0.05f;
    return u;
}

static struct {
    u32 ref, level, key;
    int diff;
    f32 skill;
    OskLockPerks perks;
    u32 broken_picks;
    f32 angle, spot, sweet, partial, breaks; /* the pick; where it opens, how wide, how wide around that; seconds it lasts */
    f32 turn, health, t, broken;             /* 0..1 of the way round; 1 = new; since it was put in; since it broke (0 = whole) */
    f32 open;                                /* since it opened */
    int held, warned;
} V;

static void tune(void) {
    const UiLockTuning u = ui_lock_tuning(V.diff, V.skill, V.perks.sweet_spot_mult, V.broken_picks);
    V.sweet = u.sweet;
    V.partial = u.partial;
    V.breaks = u.breaks;
}

static int unbreakable(void) {
    return V.perks.unbreakable || osk_inv_count(osk_inv_player(), SKELETON_KEY) > 0;
}
static int lives(void) { return osk_inv_count(osk_inv_player(), LOCKPICK); }
static void info(void) {
    const int k = OSK_AV_LOCKPICKING - OSK_AV_FIRST_SKILL;
    const OskPlayerSkills *s = W.ctx->skills;
    const f32 lv = s ? osk_skills_base(s, k) : 15.f;
    SwfVal a[5] = {swf_num((int)lv), swf_num((int)lv + 1), swf_num(s ? 100.0 * (double)osk_skills_progress(s, k) : 0), swfm_str(k_level[V.diff].name),
                   swf_num(lives())};
    swfm_call("LockpickingMenu_mc.SetLockInfo", 5, a);
}
static void new_pick(void) {
    V.health = 1;
    V.t = V.turn = V.broken = 0;
    V.angle = 0;
}
/* Locksmith: the first pick goes in at most 45 degrees from where it opens (TESV.exe 0x870560). */
static void first_pick(void) {
    new_pick();
    if (V.perks.start_arc_deg <= 0.f) return;
    const f32 end = PICK_RANGE - V.sweet * 0.5f, lo = fmaxf(V.spot - V.perks.start_arc_deg, -end), hi = fminf(V.spot + V.perks.start_arc_deg, end);
    V.angle = lo + (f32)rand() / (f32)RAND_MAX * (hi - lo);
}
static void lock_open(void) {
    ui_swf_sound("UILockpickingEnter");
    const int k = OSK_AV_LOCKPICKING - OSK_AV_FIRST_SKILL;
    SwfVal plat[2] = {swf_num(3), swf_bool(0)};
    swfm_call("LockpickingMenu_mc.InitExtensions", 0, NULL);
    swfm_call("LockpickingMenu_mc.SetPlatform", 2, plat);
    V.diff = ui_lock_tier(V.level);
    V.skill = W.ctx->skills ? osk_skills_value(W.ctx->skills, k) : 15.f;
    osk_pperk_lock(W.ctx->perks, V.ref, &V.perks);
    V.broken_picks = 0;
    tune();
    V.spot = ((f32)rand() / (f32)RAND_MAX * 2.f - 1.f) * (PICK_RANGE - V.sweet * 0.5f);
    if (!V.key) {
        OskRecLock ulck;
        if (W.ctx && W.ctx->lock_has_key && W.ctx->lock_has_key(V.ref, &V.key)) {
        } else if (ui_row("ULCK", V.ref, &ulck, sizeof ulck)) {
            V.key = ulck.key;
        }
    }
    if (W.ctx && W.ctx->lock_quick_hands) W.ctx->lock_quick_hands(V.ref, V.perks.crime_chance <= 0.f);
    V.open = 0;
    V.held = 0;
    first_pick();
    info();
}

/* how far round it goes with the pick where it is */
static f32 limit(void) {
    const f32 off = fabsf(V.angle - V.spot) - V.sweet * 0.5f;
    if (off <= 0) return 1;
    return off < V.partial ? 0.08f + 0.85f * (1 - off / V.partial) : 0.08f;
}
static void lock_tick(f32 dt) {
    if (dt > 0.1f) dt = 0.1f;
    if (V.open > 0) {
        if ((V.open += dt) < OPEN_WAIT) return;
        if (V.key && V.perks.key_chance > 0.f && (f32)rand() / (f32)RAND_MAX < V.perks.key_chance && osk_inv_count(osk_inv_player(), V.key) <= 0) {
            OskItemInfo kit;
            osk_inv_add(osk_inv_player(), V.key, 1, 0);
            if (osk_items_get(V.key, &kit)) {
                char msg[96];
                snprintf(msg, sizeof msg, "%s added (Wax Key)", kit.name);
                osk_ui_notice(msg);
            }
        }
        if (W.ctx->picked) W.ctx->picked(V.ref);
        swfm_go(OSK_UI_NONE);
        return;
    }
    if (V.broken > 0) {
        if ((V.broken += dt) < BREAKS) return;
        if (lives() <= 0) {
            osk_ui_notice("You are out of lockpicks.");
            swfm_go(OSK_UI_NONE);
            return;
        }
        new_pick();
    }
    V.t += dt;
    if (V.t < INTRO * 0.8f) return;
    const OskInput *in = W.in;
    const f32 rx = in->rx, ry = in->ry;
    const int turning = rx * rx + ry * ry > 0.16f || in->buttons & (OSK_BTN_R | OSK_BTN_CROSS);
    if (turning) {
        const f32 max = limit();
        if (!V.held) ui_swf_sound("UILockpickingCylinderTurn");
        V.held = 1;
        V.turn += dt / LOCK_TURN;
        if (V.turn >= 1 && max >= 1) {
            V.turn = 1;
            V.open = 0.001f;
            ui_swf_sound("UILockpickingUnlock");
            return;
        }
        if (V.turn >= max) {
            V.turn = max;
            if (!unbreakable()) V.health -= dt / V.breaks;
            if (V.held == 1) ui_swf_sound("UILockpickingCylinderStop"), V.held = 2;
        }
        if (V.health <= 0 && !unbreakable()) {
            V.broken = 0.001f;
            V.broken_picks++;
            tune();
            V.turn = 0;
            V.held = 0;
            ui_swf_sound("UILockpickingPickBreak");
            osk_inv_remove(osk_inv_player(), LOCKPICK, 1);
            if (W.ctx->pick_broke) W.ctx->pick_broke();
            info();
        }
        return;
    }
    V.held = 0;
    if ((V.turn -= dt * 2.5f / LOCK_TURN) > 0) return;
    V.turn = 0;
    f32 x = fabsf(in->lx) > 0.12f ? in->lx : 0;
    if (in->buttons & OSK_BTN_LEFT) x = -0.4f;
    if (in->buttons & OSK_BTN_RIGHT) x = 0.4f;
    V.angle += x * fabsf(x) * PICK_SPEED * dt;
    if (V.angle < -PICK_RANGE) V.angle = -PICK_RANGE;
    if (V.angle > PICK_RANGE) V.angle = PICK_RANGE;
}
static void lock_request(const char *n, SwfVal id, int argc, const SwfVal *argv) { (void)n, (void)id, (void)argc, (void)argv; }
static int lock_buttons(u32 pressed) {
    if (pressed & (OSK_BTN_CIRCLE | OSK_BTN_START) && V.open <= 0) swfm_go(OSK_UI_NONE);
    return 1;
}
const SwfMenu swf_menu_lock = {lock_open, lock_request, lock_buttons, lock_tick, NULL, NULL};

void osk_ui_lock_pose(OskUiLockPose *p) {
    p->pick = V.angle;
    p->turn = V.turn;
    p->intro = V.t / INTRO;
    p->broken = V.broken / BREAKS;
    p->strain = V.held == 2 ? 1.f - V.health : 0;
}
void osk_ui_open_lock_ex(u32 ref, u32 level, u32 key_form) {
    memset(&V, 0, sizeof V);
    V.ref = ref;
    V.level = level;
    V.key = key_form;
    V.health = 1;
    osk_ui_open(OSK_UI_LOCK);
}
void osk_ui_open_lock(u32 ref, u32 level) {
    osk_ui_open_lock_ex(ref, level, 0);
}
