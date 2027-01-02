// Bleak Falls Barrow, start to finish: MS13 (The Golden Claw) and MQ103 (Bleak Falls Barrow) played by the whole app
// (osk_app_init / osk_app_frame) on the converted data, with the pad: walking, aiming with the stick, Cross, the sword.
// Then what the same code does elsewhere: every claw door of the game, and traps and ambushes of other ruins.
// Needs $OSK_REAL_DATA, $OSK_DATA or ~/OpenSK-Vita-data/ (else skipped, 77). Data converted before the doors / quest_ai / anims_chars4
// tools learnt 'PCLP', the DSTD stage numbers and the creatures' ambush clips is seen as such: what is *seen* to move is
// then not asked for, the quests still are.
// test_bleak_falls_live [part ...]: only those (start enter pillars web arvel crypt claw word boss exit turnin save doors others)
#include "app_test_paks.h"
#include <algorithm>
#include <chrono>
#include <cstdarg>
#include <cstring>
extern "C" {
#include "actor/actor.h"
#include "actor/nav.h"
#include "app/arrows.h"
#include "combat/combat.h"
#include "dialogue/dialogue.h"
#include "inventory/inventory.h"
#include "quest/quest.h"
#include "save/save.h"
#include "script/script_vm.h"
#include "ui/ui_console.h"
#include "world/world_prop.h"
}
enum : u32 { MS13 = 0x39645, MQ102 = 0x4E50D, MQ103 = 0xD0800, DUNGEON_QUEST = 0x354CC, CLAW = 0x39647, DRAGONSTONE = 0xDF202, SWORD = 0x13989,
             GOLD = 0xF, BARROW = 0x371DE, SANCTUM = 0x371DD, TRADER = 0x133C9, DRAGONSREACH = 0x165A3 };
static const OskAppFrame *F;
static bool s_fresh, s_clips, s_talks; // the data: model animations; ambush clips. s_talks: print what is said
#define EXPECT(c) do { if (!(c)) { std::printf("%s:%d: not so: %s (at %.0f %.0f %.0f, MS13 %d, MQ103 %d)\n", __FILE__, __LINE__, #c, F->player_pos[0], F->player_pos[1], F->player_pos[2], stage(MS13), stage(MQ103)); g_failures++; } } while (0)

// ---- the pad ----
static u32 s_watch[3]; // things that may begin to move meanwhile: s_moved, and where the player was then
static bool s_moved;
static const u32 kMace = 0x3E538; // Ansilvund's: the necromancer who comes for a draugr there may run into its tripwire before the player does
static bool s_mace_fell;
static f32 s_moved_at[3], s_least = 1e9f; // s_least: the player's health at its lowest since
static const OskAppFrame *play(const OskInput &in, int n) {
    OskInput one = in;
    for (int i = 0; i < n; i++) {
        F = run(&one, 1);
        one.pressed = 0;
        if (const OskAppCombatInfo *c = osk_app_combat_info()) s_least = std::min(s_least, c->av[0]);
        OskWorldPropState mace{};
        s_mace_fell |= s_watch[0] != kMace && osk_world_prop_state(kMace, &mace) && mace.animating;
        for (u32 r : s_watch) {
            OskWorldPropState st{};
            if (s_moved || !r || !osk_world_prop_state(r, &st) || !st.animating) continue;
            s_moved = true;
            std::memcpy(s_moved_at, F->player_pos, sizeof s_moved_at);
        }
    }
    return F;
}
static const OskAppFrame *idle(int n) { return play(OskInput{}, n); }
static void press(u32 b, int after) { OskInput in{}; in.pressed = in.buttons = b; play(in, 1); idle(after); }
static void settle(u32 done) { for (int i = 0; i < 6000; i++) { idle(1); if (F->transitions_done > done && F->transition == OSK_APP_TRANSITION_NONE) break; } }
template <class C> static bool until(C c, int max) { for (int i = 0; i < max; i++) { if (c()) return true; idle(1); } return c(); }
static int con(const char *fmt, ...) { char b[256]; va_list ap; va_start(ap, fmt); std::vsnprintf(b, sizeof b, fmt, ap); va_end(ap); return osk_console_exec(b); }
static f32 wrap(f32 a) { return std::remainder(a, 6.28318531f); }
static void look(f32 *yaw, f32 *pitch) { const f32 f[3] = {-F->view.view[8], -F->view.view[9], -F->view.view[10]}; *yaw = std::atan2(f[0], f[1]), *pitch = std::asin(f[2]); }
static bool aim(const f32 p[3], int max = 90) { // the right stick, until the view is on p
    for (int i = 0; i < max; i++) {
        f32 yaw, pitch;
        look(&yaw, &pitch);
        const f32 *e = F->view.cam_pos, d[3] = {p[0] - e[0], p[1] - e[1], p[2] - e[2]};
        const f32 dy = wrap(std::atan2(d[0], d[1]) - yaw), dp = std::atan2(d[2], std::hypot(d[0], d[1])) - pitch;
        if (std::fabs(dy) < 0.01f && std::fabs(dp) < 0.01f) return true;
        auto st = [](f32 v) { v *= 8.f; v = v > 1 ? 1 : v < -1 ? -1 : v; return std::fabs(v) < 0.12f ? (v < 0 ? -0.12f : 0.12f) : v; };
        OskInput in{};
        if (std::fabs(dy) >= 0.01f) in.rx = st(dy);
        if (std::fabs(dp) >= 0.01f) in.ry = st(dp);
        play(in, 1);
    }
    return false;
}
static bool walk(f32 x, f32 y, int max = 400, f32 near = 30.f) { // the left stick towards the point
    for (int i = 0; i < max; i++) {
        const f32 dx = x - F->player_pos[0], dy = y - F->player_pos[1];
        if (std::hypot(dx, dy) < near) return true;
        f32 yaw, pitch;
        look(&yaw, &pitch);
        const f32 e = wrap(std::atan2(dx, dy) - yaw);
        OskInput in{};
        in.rx = std::fabs(e) > 0.02f ? std::max(-1.f, std::min(1.f, e * 6.f)) : 0.f;
        in.ly = std::fabs(e) < 0.5f ? 1.f : 0.f;
        play(in, 1);
    }
    return false;
}
static bool march(f32 x, f32 y, f32 z, f32 near = 60.f) { // the same along the navmesh
    const f32 to[3] = {x, y, z};
    const u32 d = F->transitions_done;
    for (int tries = 0; tries < 6; tries++) {
        f32 p[256][3];
        osk_nav_update(F->player_pos);
        const u32 n = osk_nav_find_path(F->player_pos, to, p, 256);
        for (u32 i = 0; i < n; i++) {
            const int m = 40 + (int)(std::hypot(p[i][0] - F->player_pos[0], p[i][1] - F->player_pos[1]) / 4.f);
            const bool ok = walk(p[i][0], p[i][1], m, i + 1 == n ? std::min(near, 30.f) : 24.f);
            if (F->transitions_done != d || F->transition != OSK_APP_TRANSITION_NONE) return true;
            if (!ok) break;
        }
        if (std::hypot(x - F->player_pos[0], y - F->player_pos[1]) < near && std::fabs(z - F->player_pos[2]) < 120.f) return true;
    }
    return false;
}

// ---- the world ----
static OskQuestSys *QS() { return osk_quest_app_sys(); }
static int stage(u32 q) { return osk_quest_get_stage(QS(), q); }
static f32 hp() { const OskAppCombatInfo *c = osk_app_combat_info(); return c ? c->av[0] : -1.f; }
static s32 has(u32 form) { return osk_inv_count(osk_inv_player(), form); }
static s32 var(u32 ref, const char *name) {
    OskScriptVM *vm = osk_quest_app_vm();
    OskScriptValue v{};
    return osk_script_form_get_var(vm, ref, 0, osk_script_name(vm, name), &v) == OSK_OK ? v.v.i : -999;
}
static bool mid(u32 ref, f32 p[3]) {
    const OskWorldCell *cells[64];
    const u32 n = osk_world_ready_cells(cells, 64);
    for (u32 i = 0; i < n; i++)
        for (u32 k = 0; k < cells[i]->ref_count; k++)
            if (cells[i]->refs[k].form_id == ref) { std::memcpy(p, cells[i]->refs[k].sphere, 12); return true; }
    return false;
}
static OskWorldPropState prop(u32 ref) { OskWorldPropState st{}; osk_world_prop_state(ref, &st); return st; }
static bool plays(u32 ref) { return prop(ref).animating != 0; }
static void where(u32 ref, f32 p[3]) { f32 m[12]{}; osk_world_ref_matrix(ref, m); p[0] = m[3], p[1] = m[7], p[2] = m[11]; }
static f32 turned(u32 ref) { f32 m[12]{}; osk_world_ref_matrix(ref, m); return std::atan2(m[4], m[0]) * 57.29578f; }
static void travel(u32 cell, f32 x, f32 y, f32 z, f32 h) {
    const u32 d = F ? F->transitions_done : 0;
    const f32 p[3] = {x, y, z};
    CHECK_EQ(osk_app_travel(0, cell, p, h), OSK_OK);
    settle(d);
    idle(30);
}
static void go(f32 x, f32 y, f32 z) { const f32 p[3] = {x, y, z}; osk_app_teleport(p, 0.f); idle(20); }
static bool use(u32 ref, f32 x, f32 y, f32 z, f32 up, int after) { // stands there, aims at the thing, Cross
    f32 p[3];
    if (!mid(ref, p)) return false;
    go(x, y, z);
    p[2] += up;
    aim(p);
    idle(3);
    const bool ok = osk_app_item_info()->prompt[0] || F->door_target == ref;
    press(OSK_BTN_CROSS, after);
    return ok;
}
static bool use_by(u32 ref, f32 dx, f32 dy, f32 dz, f32 up, int after) { f32 p[3]; return mid(ref, p) && use(ref, p[0] + dx, p[1] + dy, p[2] + dz, up, after); }
static bool onto(u32 pad) { // on foot onto it
    f32 p[3];
    if (!mid(pad, p)) return false;
    for (int i = 0; i < 12; i++) {
        const f32 a = .5236f * i, q[3] = {p[0] + std::sin(a) * 120, p[1] + std::cos(a) * 120, p[2]};
        f32 z;
        if (!osk_nav_locate(q, &z) || std::fabs(z - p[2]) > 60) continue;
        go(q[0], q[1], z + 4);
        if (walk(p[0], p[1], 120, 12.f)) return true;
    }
    return false;
}

// ---- people ----
static bool fight(u32 ref, int max) {
    for (int i = 0; i < max; i++) {
        OskActorState a{};
        if (osk_quest_ref_dead(QS(), ref)) return true;
        if (!osk_actors_get(ref, &a)) { idle(10); continue; }
        // a big body (the giant spider, radius 109) keeps the player further off than a man's: the blade still reaches it
        const f32 near = 170.f + (a.cap_radius > 40.f ? a.cap_radius - 40.f : 0.f);
        if (std::hypot(a.pos[0] - F->player_pos[0], a.pos[1] - F->player_pos[1]) > near) { walk(a.pos[0], a.pos[1], 20, near - 10.f); continue; }
        const f32 t[3] = {a.pos[0], a.pos[1], a.pos[2] + 40.f};
        aim(t, 30);
        press(OSK_BTN_R, 30);
    }
    OskActorState a{};
    if (!osk_quest_ref_dead(QS(), ref) && osk_actors_get(ref, &a)) // where it got to, for the log
        std::printf("fight %x: alive at %.0f %.0f %.0f (combat %d moving %d radius %.0f), the player at %.0f %.0f %.0f\n", ref, a.pos[0], a.pos[1],
                    a.pos[2], a.combat, a.moving, a.cap_radius, F->player_pos[0], F->player_pos[1], F->player_pos[2]);
    return osk_quest_ref_dead(QS(), ref);
}
static bool search(u32 ref) { // the body under the crosshair, Cross, everything into the pack (the transfer screen's "take all")
    OskActorState a{};
    for (int i = 0; i < 16 && osk_actors_get(ref, &a); i++) {
        const f32 w = i * .7854f, r = i < 8 ? 70.f : 110.f, q[3] = {a.pos[0] + std::sin(w) * r, a.pos[1] + std::cos(w) * r, a.pos[2]};
        f32 z;
        if (!osk_nav_locate(q, &z) || std::fabs(z - a.pos[2]) > 60) continue;
        go(q[0], q[1], z + 4);
        for (f32 up : {10.f, 25.f, 0.f}) {
            const f32 b[3] = {a.pos[0], a.pos[1], a.pos[2] + up};
            aim(b);
            idle(3);
            if (osk_app_item_info()->target_ref != ref) continue;
            press(OSK_BTN_CROSS, 3);
            OskAppLootRequest r2{};
            if (!osk_app_take_loot_request(&r2)) continue;
            OskInventory *c = osk_loot_open(r2.ref, r2.base, r2.kind);
            while (c && c->n) {
                const OskInvStack s = c->s[c->n - 1];
                const s32 n = osk_inv_transfer(c, (u32)(c->n - 1), s.count, osk_inv_player(), 0);
                if (n <= 0) break;
                osk_app_item_acquired(s.form, n, r2.ref, 0);
            }
            osk_loot_touch(r2.ref);
            idle(30);
            return true;
        }
    }
    return false;
}
static void hear(int n) { // what is said about the player meanwhile
    std::string last;
    for (int i = 0; i < n; i++) {
        idle(1);
        const OskDialogueView *v = osk_dialogue_view();
        const char *t = v->active ? v->line : v->subtitle;
        if (s_talks && t && t[0] && last != t) last = t, std::printf("    %s\n", t);
    }
}
static bool talk(u32 ref, std::vector<const char *> want) { // Cross on them; takes the first line not taken yet with one of `want` in it, else leaves
    OskActorState a{};
    for (int t = 0; t < 8 && !osk_dialogue_active(); t++) {
        if (!osk_actors_get(ref, &a)) return false;
        if (t || std::hypot(a.pos[0] - F->player_pos[0], a.pos[1] - F->player_pos[1]) > 130.f)
            for (int i = 0; i < 12; i++) {
                const f32 w = .5236f * (i + t), q[3] = {a.pos[0] + std::sin(w) * 90, a.pos[1] + std::cos(w) * 90, a.pos[2]};
                f32 z;
                if (!osk_nav_locate(q, &z) || std::fabs(z - a.pos[2]) > 80) continue; // (who sits is above the floor)
                go(q[0], q[1], z + 2);
                break;
            }
        osk_actors_get(ref, &a);
        const f32 at[3] = {a.pos[0], a.pos[1], a.pos[2] + (t & 1 ? 60.f : 100.f)};
        aim(at, 60);
        press(OSK_BTN_CROSS, 10);
    }
    std::vector<u32> took;
    const bool met = osk_dialogue_active();
    for (int i = 0; i < 6000 && osk_dialogue_active(); i++) {
        const OskDialogueView *v = osk_dialogue_view();
        if (v->speaking || !v->nchoices) { if (i % 20 == 19) osk_dialogue_skip(); idle(1); continue; }
        int pick = -1;
        for (const char *w : want)
            for (u32 k = 0; k < v->nchoices && pick < 0; k++)
                if (std::strstr(v->choices[k], w) && std::find(took.begin(), took.end(), v->choice_topic[k]) == took.end()) pick = (int)k;
        if (pick < 0) { press(OSK_BTN_CIRCLE, 30); continue; }
        if (s_talks) std::printf("    > %s\n", v->choices[pick]);
        took.push_back(v->choice_topic[pick]);
        osk_dialogue_choose((u32)pick);
        idle(10);
    }
    return met;
}
// A part run by itself begins where the one before it ends.
static void need(u32 quest, int st) {
    if (quest == MQ103 && stage(MQ103) < 10) con("setstage MQ102 160"), idle(60);
    if (stage(quest) < st) { con("setstage %X %d", quest, st); idle(5); }
}
static void armed() {
    con("player.setav health 100000");
    con("player.setav carryweight 9000");
    if (!has(SWORD)) con("player.additem %08X 1", SWORD);
    con("player.equipitem %08X", SWORD);
}

// ================================================================ MS13 and MQ103 begin
static void start() {
    travel(TRADER, 0, 0, 0, 0);
    hear(700); // Lucan and Camilla quarrel as one comes in
    EXPECT(stage(MS13) >= 5 && stage(MS13) < 10);
    EXPECT(talk(0x13487, {"something happen", "could help"}));
    idle(60);
    EXPECT(stage(MS13) == 10);
    con("setstage MQ102 160"); // what came before (Balgruuf has heard of the dragon)
    idle(60);
    EXPECT(stage(MQ103) == 10 || stage(MQ103) == 20);
    travel(DRAGONSREACH, 868, 1800, -80, 0);
    EXPECT(until([] { return stage(MQ103) >= 20; }, 1500));
    EXPECT(talk(0x1A67E, {"Where am I going"}));
    idle(60);
    EXPECT(stage(MQ103) >= 50 && stage(MQ103) < 60);
}
// The barrow's door on the mountain
static void enter() {
    need(MS13, 10), need(MQ103, 50);
    const f32 out[3] = {-2900, -43355, 6141};
    u32 d = F->transitions_done;
    CHECK_EQ(osk_app_travel(0x3C, 0, out, 1.8f), OSK_OK);
    settle(d), idle(60);
    EXPECT(!F->interior);
    d = F->transitions_done;
    EXPECT(use(0x15DA5, -2900, -43355, 6145, 0, 1));
    settle(d), idle(60);
    EXPECT(F->interior && F->location_form == BARROW);
    EXPECT(stage(MQ103) == 60);
}
// ================================================================ issue #28: pillars, lever, gate
static void pillars() {
    const u32 P[3] = {0xAA8CB, 0xAA8CC, 0xAA8CD}, LEVER = 0xAA8C3, GATE = 0x3B9F1;
    // TrapDartWeapon01 (0x142E3): 1 damage, and TrapDartPoisonWeapEnch01: 3 health a second for 7 s, one poison at a time. Meanwhile
    // the Nord's health comes back by 0.7 % of the whole a second (0.49 % in a fight): at 100 one dart takes 7 * (3 - 0.7) = 16 and
    // its own. At 400 it would be 7 * (3 - 2.8) = 1.4: next to nothing, unless somebody fights the player meanwhile.
    con("player.setav health 100");
    travel(BARROW, 5500, -640, -760, 1.57f);
    const f32 h = s_least = hp();
    u32 flew = 0;
    for (int n = 0; n < 4 && s_least >= h - 14.f; n++) { // (who stands between two of them is missed)
        EXPECT(use_by(LEVER, 122, 0, 0, 0, 1)); // as they stand: wrong
        for (int i = 0; i < 240; i++) idle(1), flew = std::max(flew, osk_arrows_flying());
    }
    EXPECT(flew > 0);
    EXPECT(s_least < h - 14.f && s_least > 0.f); // the darts, and their poison
    con("player.setav health 100000");
    go(4992, -1380, -750);
    EXPECT(!walk(4992, -1660, 200)); // shut
    use_by(GATE, 0, 150, -90, 0, 20); // and not to be opened by hand (XAPD: its parent only)
    EXPECT(!osk_app_item_info()->prompt[0] && !F->door_target);
    go(4992, -1380, -750);
    EXPECT(!walk(4992, -1660, 200));
    for (int k = 0; k < 3; k++)
        for (int n = k < 2 ? 2 : 1; n > 0; n--) { // snake, snake, whale
            const f32 was = turned(P[k]);
            EXPECT(use_by(P[k], -110, 0, -60, 0, 20));
            if (s_fresh) EXPECT(plays(P[k]));
            idle(60);
            if (s_fresh) EXPECT(std::fabs(std::fabs(wrap((turned(P[k]) - was) / 57.29578f)) - 2.0944f) < 0.1f); // a third of the way round
        }
    EXPECT(var(LEVER, "::numPillarsSolved_var") == 3);
    EXPECT(use_by(LEVER, 80, 0, 0, 0, 120));
    EXPECT(prop(GATE).anim && !strcasecmp(prop(GATE).anim, "open"));
    for (u32 r = 0x3B9F7; r <= 0x3B9F9; r++) con("prid %08X", r), con("kill"), con("prid"); // the tunnel's skeevers, who come through it at him
    go(4992, -1380, -750);
    EXPECT(walk(4992, -1660, 200)); // open, and nothing in the way
}
// ================================================================ webs, the spider
static void web() {
    armed();
    need(MS13, 10);
    travel(BARROW, 2300, -2600, -1777, 3.14f);
    const f32 w[3] = {2302, -2775, -1727};
    go(2302, -2680, -1770);
    if (s_fresh) EXPECT(!walk(2340, -3000, 120)); // it bars the way
    go(2302, -2680, -1770);
    press(OSK_BTN_SQUARE, 60); // the sword
    for (int i = 0; i < 4; i++) { aim(w, 40); press(OSK_BTN_R, 45); }
    if (!s_fresh) { go(2340, -3000, -1770); }
    EXPECT(walk(2340, -3000, 300));
    const f32 h = hp();
    f32 low = h;
    for (int i = 0; i < 200; i++) idle(1), low = std::min(low, hp());
    EXPECT(fight(0x3A1E1, 120));
    idle(60);
    EXPECT(stage(MS13) >= 30);
}
static void arvel() {
    armed();
    need(MS13, 10), need(MS13, 30);
    travel(BARROW, 3780, -3310, -1777, 1.57f);
    idle(90);
    press(OSK_BTN_SQUARE, 60);
    OskActorState a{};
    EXPECT(osk_actors_get(0x39655, &a) && std::hypot(a.pos[0] - 3918, a.pos[1] + 3314) < 60.f); // he hangs in it
    if (!s_fresh) { con("setstage MS13 35"); con("player.additem %08X 1", CLAW); need(MS13, 40); return; }
    const f32 w[3] = {3918, -3314, -1700};
    for (int i = 0; i < 6 && stage(MS13) < 35; i++) { aim(w); press(OSK_BTN_R, 60); }
    EXPECT(stage(MS13) >= 35); // cut down
    EXPECT(until([] { OskActorState b{}; return osk_actors_get(0x39655, &b) && std::hypot(b.pos[0] - 3918, b.pos[1] + 3314) > 400.f; }, 1500)); // and off he runs
    for (int i = 0; i < 80 && !osk_quest_ref_dead(QS(), 0x39655); i++) { // the draugr have him, or the sword
        idle(30);
        if (osk_actors_get(0x39655, &a) && std::hypot(a.pos[0] - F->player_pos[0], a.pos[1] - F->player_pos[1]) > 1500) walk(a.pos[0], a.pos[1], 60, 600.f);
    }
    for (int i = 0; i < 12 && !osk_quest_ref_dead(QS(), 0x39655); i++) { // (he gets away round corners)
        if (osk_actors_get(0x39655, &a) && std::hypot(a.pos[0] - F->player_pos[0], a.pos[1] - F->player_pos[1]) > 400)
            for (int k = 0; k < 4; k++) { // beside him, on whichever side there is a floor (where he waits, at MS13ArvelRun02MarkerREF, there is none to the north)
                go(a.pos[0] + (k == 1 ? 90.f : k == 2 ? -90.f : 0.f), a.pos[1] + (k == 0 ? 120.f : k == 3 ? -90.f : 0.f), a.pos[2] + 4);
                f32 floor; // (behind the wall of the blades' hall he only fell out of the world)
                if (std::fabs(F->player_pos[2] - a.pos[2]) < 60.f && osk_nav_over(F->player_pos, &floor)) break;
            }
        fight(0x39655, 25);
    }
    EXPECT(osk_quest_ref_dead(QS(), 0x39655));
    idle(240);
    EXPECT(search(0x39655));
    EXPECT(has(CLAW) == 1);
    EXPECT(stage(MS13) == 40);
}
// ================================================================ the crypt: sarcophagus, plate, blades
static f32 least_hp(int n) { f32 l = hp(); for (int i = 0; i < n; i++) idle(1), l = std::min(l, hp()); return l; }
static void crypt() {
    armed();
    need(MS13, 10), need(MS13, 40);
    if (s_fresh && s_clips) { // who waits upright behind the lid
        travel(BARROW, 2650, -8800, -2550, 1.57f);
        idle(60);
        OskActorState a{};
        f32 at[3] = {0, 0, 0};
        EXPECT(osk_actors_get(0xE9986, &a));
        std::memcpy(at, a.pos, sizeof at);
        idle(60);
        EXPECT(osk_actors_get(0xE9986, &a) && std::hypot(a.pos[0] - at[0], a.pos[1] - at[1]) < 2.f && !a.combat);
        go(3296, -8392, -2540); // the trigger before it
        EXPECT(until([] { return prop(0xE9988).anim && !strcasecmp(prop(0xE9988).anim, "OpenStart"); }, 200));
        go(2700, -8800, -2540);
        EXPECT(until([] { OskActorState b{}; return osk_actors_get(0xE9986, &b) && b.combat; }, 400));
        EXPECT(until([&] { OskActorState b{}; return osk_actors_get(0xE9986, &b) && std::hypot(b.pos[0] - at[0], b.pos[1] - at[1]) > 150.f; }, 900)); // he comes for one
        con("prid E9986"), con("setav health 60"), con("prid"); // (the converter may have made a Deathlord of him)
        EXPECT(fight(0xE9986, 200));
    }
    if (s_fresh) { // the plate and the wall of spikes it lets go
        travel(BARROW, 8700, -5340, -2050, 4.71f);
        con("killall");
        con("player.setav health 5000");
        idle(210); // let the spike wall finish resetting if Arvel or a draugr just stepped on plate 0x567F2
        con("player.setav health 5000");
        // (by what is missing of the whole: Survival Mode's cold takes some of the whole, and gives it back filled as it eases)
        const auto missing = [] { const OskAppCombatInfo *c = osk_app_combat_info(); return c ? c->av_max[0] - c->av[0] : 0.f; };
        const f32 rest = turned(0x54B15);
        EXPECT(onto(0x567F2));
        f32 most = 0.f, lost = 0.f;
        for (int i = 0; i < 90; i++) idle(1), most = std::max(most, std::fabs(wrap((turned(0x54B15) - rest) / 57.29578f))), lost = std::max(lost, missing());
        EXPECT(most > 1.f);
        if (lost <= 20.f) std::printf("spikes: %.0f lost, turned %.1f, at %.0f %.0f\n", lost, most, F->player_pos[0], F->player_pos[1]);
        EXPECT(lost > 20.f);
    }
    { // the blades
        const u32 B[3] = {0x3AC33, 0x3AC35, 0x3AC37}, CHAIN = 0xFDA45;
        travel(BARROW, 8700, -5340, -2050, 3.14f);
        con("killall");
        idle(30);
        // a draugr on his way to the fight just now can have walked through the box before the player (2 of 10 runs): once
        // set off they swing, so only blades still at rest say something here
        if (s_fresh && (plays(B[0]) || plays(B[1]) || plays(B[2]))) std::printf("blades: somebody else set them off\n");
        std::memcpy(s_watch, B, sizeof s_watch), s_moved = false;
        EXPECT(march(6700, -7168, -2304, 80.f)); // down the hall, through the box that sets them off
        std::memset(s_watch, 0, sizeof s_watch);
        if (s_fresh) {
            EXPECT(s_moved);
            const f32 on[3] = {s_moved_at[0], s_moved_at[1], s_moved_at[2] + 4.f}, under[3] = {6464, -7168, -2300}, h = 5000.f;
            go(8700, -5340, -2050);
            idle(200);
            con("player.setav health 5000");
            go(on[0], on[1], on[2]); // in again
            EXPECT(until([&] { return plays(B[0]); }, 120));
            osk_app_teleport(under, 0);
            con("killall");
            EXPECT(least_hp(150) < h - 20.f); // struck, pushed about,
            EXPECT(F->player_pos[2] > -2400.f && F->player_pos[2] < -2200.f); // and never out of the world
            const int loops = var(0x86018, "::TriggerType_var");
            (void)loops;
            EXPECT(use_by(CHAIN, 0, 90, -100, 0, 60)); // the chain at the far end holds them
            if (!until([&] { return !plays(B[0]) && !plays(B[1]) && !plays(B[2]); }, 300)) EXPECT(!"the chain stops the blades");
            con("player.setav health 5000");
            idle(30);
            osk_app_teleport(under, 0);
            idle(10);
            const f32 h2 = hp();
            EXPECT(least_hp(150) >= h2 - 1.f);
            EXPECT(march(6100, -7168, -2304, 80.f)); // past them
        }
    }
    con("player.setav health 100000");
    const u32 d = F->transitions_done; // down into the Sanctum
    travel(BARROW, 1250, -11328, -2680, 4.71f);
    const u32 d2 = F->transitions_done;
    EXPECT(d2 > d);
    EXPECT(use(0x38DFB, 1088, -11090, -2675, 0, 1));
    settle(d2), idle(60);
    EXPECT(F->interior && F->location_form == SANCTUM);
    EXPECT(std::hypot(F->player_pos[0] - 7173, F->player_pos[1] - 1250) < 100.f);
}
// ================================================================ claw doors
struct ClawDoor { u32 cell; f32 x, y, z, rot; u32 keyhole, base, ring[3]; u8 turns[3]; u32 claw; const char *name; };
// what stands before it: `by` units out from the door, `side` along it
static void before(const ClawDoor &d, f32 by, f32 p[3], f32 up) { p[0] = d.x - std::cos(d.rot) * by, p[1] = d.y + std::sin(d.rot) * by, p[2] = d.z + up; }
static bool door_press(const ClawDoor &d, f32 up) {
    f32 t[3];
    before(d, 20.f, t, 85.f + up);
    aim(t, 90);
    idle(3);
    const bool ok = osk_app_item_info()->prompt[0] != 0;
    press(OSK_BTN_CROSS, 20);
    return ok;
}
static bool open_claw_door(const ClawDoor &d) {
    const int was = g_failures;
    f32 at[3], past[3];
    before(d, 110.f, at, 16.f), before(d, -330.f, past, 16.f);
    go(at[0], at[1], at[2]);
    if (d.claw && !has(d.claw)) con("player.additem %08X 1", d.claw);
    EXPECT(!walk(past[0], past[1], 120));
    go(at[0], at[1], at[2]);
    const f32 up[3] = {25.f, 45.f, 80.f};
    for (int k = 0; k < 3; k++)
        for (int n = 0; n < d.turns[k]; n++) {
            EXPECT(door_press(d, up[k]));
            if (s_fresh) EXPECT(plays(d.ring[k]));
            idle(130);
        }
    EXPECT(var(d.keyhole, "::numRingsSolved_var") == 3);
    EXPECT(door_press(d, 0.f));
    idle(800);
    if (s_fresh) { // sunk into the floor
        f32 m[3];
        where(d.base, m);
        EXPECT(m[2] < d.z - 200.f || prop(d.base).moved);
    }
    bool open = false;
    for (int i = 0; i < 6 && !open; i++) { // (its parts come off the disk first)
        if (i) idle(120), go(at[0], at[1], at[2]);
        open = walk(past[0], past[1], 300);
    }
    if (s_fresh) EXPECT(open); // (old data has no word of how far they sink: Reachwater Rock's stay in the way)
    else if (!open) return false;
    if (g_failures != was) std::printf("  ^ the door of %s\n", d.name);
    return g_failures == was;
}
static const ClawDoor kBleakFalls = {SANCTUM, 128, -320, -256, 3.1416f, 0x4E2B9, 0x4E2B8, {0x4E2BC, 0x4E2BB, 0x4E2BA}, {2, 2, 2}, CLAW, "Bleak Falls Barrow"};
static void claw() {
    con("player.setav health 100000");
    need(MS13, 10), need(MS13, 40);
    travel(SANCTUM, 700, -320, -250, 4.71f);
    go(238, -320, -240);
    if (!has(CLAW)) con("player.additem %08X 1", CLAW);
    EXPECT(door_press(kBleakFalls, 0.f)); // the rings are wrong: it stays shut
    idle(300);
    EXPECT(var(0x4E2B9, "::puzzleSolved_var") == 0);
    EXPECT(stage(MS13) == 40);
    open_claw_door(kBleakFalls);
    EXPECT(stage(MS13) == 50);
}
// ================================================================ the word wall, the Overlord, the way out
static void word() {
    con("player.setav health 100000");
    need(MS13, 10), need(MS13, 40), need(MS13, 50);
    travel(SANCTUM, 238, -320, -240, 4.71f);
    go(-7500, -330, 560);
    const f32 wall[3] = {-7876, 188, 652};
    aim(wall);
    EXPECT(osk_quest_global(QS(), 0x7096D) == 0.f);
    EXPECT(walk(-7760, 40, 300, 40.f));
    EXPECT(until([] { return stage(MS13) == 60; }, 900));
    EXPECT(osk_quest_global(QS(), 0x7096D) == 1.f); // WWUnrelentingForce: Fus
    idle(500);
}
static void boss() {
    armed();
    need(MS13, 10), need(MS13, 40), need(MS13, 50), need(MQ103, 60);
    if (stage(MS13) < 60) word();
    press(OSK_BTN_SQUARE, 60);
    const u32 LORD = 0x9BCD6, LID = 0x48DED;
    if (s_clips) {
        OskActorState a{};
        EXPECT(osk_actors_get(LORD, &a) && !a.combat && std::hypot(a.pos[0] + 7228, a.pos[1] + 615) < 20.f); // in his coffin
    }
    EXPECT(walk(-7488, -107, 300, 40.f)); // away from the wall: he has heard
    EXPECT(until([&] { OskActorState a{}; return osk_actors_get(LORD, &a) && a.combat; }, 600));
    if (s_fresh) EXPECT(until([&] { return prop(LID).anim && !strcasecmp(prop(LID).anim, "OpenStart"); }, 200));
    EXPECT(until([&] { OskActorState a{}; return osk_actors_get(LORD, &a) && std::hypot(a.pos[0] - F->player_pos[0], a.pos[1] - F->player_pos[1]) < 250.f; }, 1800)); // out, and over here
    EXPECT(fight(LORD, 250));
    idle(200);
    EXPECT(search(LORD));
    EXPECT(has(DRAGONSTONE) == 1);
    EXPECT(stage(MQ103) == 180);
}
static void leave() {
    need(MS13, 10), need(MS13, 60), need(MQ103, 60), need(MQ103, 180);
    if (F->location_form != SANCTUM) travel(SANCTUM, 238, -320, -240, 4.71f);
    go(-10180, -550, 1725);
    EXPECT(!walk(-10440, -550, 150)); // the rock
    EXPECT(use(0x460CA, -10080, -580, 1709, 0, 300)); // the handle by it
    EXPECT(march(-13278, -496, 1600, 120.f)); // down the tunnel
    EXPECT(stage(DUNGEON_QUEST) == 90);
    const u32 d = F->transitions_done;
    for (int i = 0; i < 600 && F->transitions_done == d && F->transition == OSK_APP_TRANSITION_NONE; i++) walk(-14185, -442, 1, 20.f); // out by itself, 600 units before the door's middle
    settle(d), idle(60);
    EXPECT(F->transitions_done == d + 1); // (and not in again)
    EXPECT(!F->interior && F->location_form == 0x3C);
    EXPECT(std::hypot(F->player_pos[0] + 12906, F->player_pos[1] + 47802) < 200.f);
}
static void turnin() {
    need(MS13, 10), need(MS13, 60), need(MQ103, 60), need(MQ103, 180);
    if (!has(CLAW)) con("player.additem %08X 1", CLAW);
    if (!has(DRAGONSTONE)) con("player.additem %08X 1", DRAGONSTONE);
    travel(TRADER, 0, 0, 0, 0);
    hear(120);
    const s32 gold = has(GOLD);
    EXPECT(talk(0x13487, {"golden claw"}));
    idle(120);
    EXPECT(stage(MS13) >= 100 && osk_quest_is_completed(QS(), MS13));
    EXPECT(has(CLAW) == 0);
    EXPECT(has(GOLD) >= gold + 400); // LvlQuestReward02Medium, a levelled list
    travel(DRAGONSREACH, 1146, 1800, -80, 0);
    hear(1500);
    EXPECT(talk(0x1A67E, {"What next"}));
    EXPECT(until([] { return stage(MQ103) >= 190; }, 6000));
    EXPECT(has(DRAGONSTONE) == 0);
}
// ================================================================ a save in the middle of it, loaded by another run of the game, which plays on to the end
static std::string s_dir, s_self;
static bool s_played; // all of the barrow has been
static void boot() {
    static OskGpuApi api;
    api = mock_gpu();
    OskAppConfig cfg;
    osk_app_default_config(&cfg);
    cfg.gpu = &api, cfg.data_root = s_dir.c_str(), cfg.no_audio = 1;
    CHECK_EQ(osk_app_init(&cfg), OSK_OK);
    F = nullptr;
    F = run(nullptr, 1);
    settle(0);
    osk_console_init();
    osk_app_install_console_callbacks();
    idle(60);
}
static void save() {
    if (!s_played) { pillars(); web(); arvel(); claw(); word(); boss(); }
    travel(SANCTUM, -200, -320, -240, 4.71f);
    const int ms = stage(MS13), mq = stage(MQ103);
    const s32 stones = has(DRAGONSTONE), claws = has(CLAW);
    EXPECT(stones == 1 && claws == 1);
    std::vector<u8> b(8u << 20);
    OskSaveMeta m{};
    const u32 n = osk_app_save_state(b.data(), (u32)b.size(), &m, nullptr, nullptr);
    EXPECT(n > 0);
    const std::string file = "bleak_falls_live_" + std::to_string(std::chrono::system_clock::now().time_since_epoch().count()) + ".sav"; // (several may run at once)
    FILE *f = std::fopen(file.c_str(), "wb");
    EXPECT(f && std::fwrite(b.data(), 1, n, f) == n);
    if (f) std::fclose(f);
    std::fflush(stdout);
    EXPECT(std::system(("\"" + s_self + "\" load " + file).c_str()) == 0); // and the rest of the quests in it
    std::remove(file.c_str());
    EXPECT(stage(MS13) == ms && stage(MQ103) == mq);
}
static void loaded(const char *file) {
    std::vector<u8> b(8u << 20);
    FILE *f = std::fopen(file, "rb");
    const u32 n = f ? (u32)std::fread(b.data(), 1, b.size(), f) : 0;
    if (f) std::fclose(f);
    EXPECT(n > 0 && stage(MS13) < 50 && !has(CLAW));
    const u32 d = F->transitions_done;
    CHECK_EQ(osk_app_load_state(b.data(), n), OSK_OK);
    until([&] { return F->transitions_done > d && F->transition == OSK_APP_TRANSITION_NONE; }, 2000);
    idle(60);
    EXPECT(F->location_form == SANCTUM && std::hypot(F->player_pos[0] + 200, F->player_pos[1] + 320) < 60.f);
    EXPECT(stage(MS13) == 60 && stage(MQ103) == 180);
    EXPECT(has(DRAGONSTONE) == 1 && has(CLAW) == 1);
    go(238, -320, -240); // the claw door stands open
    EXPECT(walk(-200, -320, 300));
    if (s_fresh) { f32 p[3]; where(0x4E2B8, p); EXPECT(p[2] < -256.f - 200.f || prop(0x4E2B8).moved); }
    EXPECT(osk_quest_ref_dead(QS(), 0x9BCD6));
    travel(BARROW, 4992, -1380, -750, 3.14f); // the gate too
    EXPECT(walk(4992, -1660, 200));
    EXPECT(var(0xAA8C3, "::numPillarsSolved_var") == 3);
    if (s_fresh) {
        for (u32 p : {0xAA8CBu, 0xAA8CCu, 0xAA8CDu}) EXPECT(prop(p).anim && prop(p).anim[0]); // as they were turned
        travel(BARROW, 2302, -2680, -1770, 3.14f); // the web is gone
        EXPECT(walk(2340, -3000, 300));
        EXPECT(osk_quest_ref_dead(QS(), 0x3A1E1) && osk_quest_ref_dead(QS(), 0x39655));
    }
}
// ================================================================ the same elsewhere
static const ClawDoor kDoors[] = {
    {0x336FB, -1216, -4736, 6784, 3.1416f, 0x8CDF7, 0x8CDF8, {0x8CDF6, 0x8CDF5, 0x8CDF4}, {2, 2, 2}, 0x8CDFA, "Valthume"},
    {0x2954D, 0, 3648, -672, 4.7124f, 0x5AF4E, 0x5AF4F, {0x5AF4B, 0x5AF4C, 0x5AF4D}, {1, 1, 2}, 0x5AF48, "Korvanjund"},
    {0xA73F4, 4000, 14208, 1824, 4.7124f, 0xAB36C, 0xAB370, {0xAB36D, 0xAB36E, 0xAB36F}, {1, 0, 1}, 0xAB375, "Skuldafn"},
    {0x1529D, -496, 208, -1136, 0.f, 0x4B03C, 0x4B03D, {0x4B039, 0x4B03A, 0x4B03B}, {2, 2, 0}, 0x4B56C, "Dead Men's Respite"},
    {0x15280, -2928, 8160, -1072, 3.1416f, 0xAD5A9, 0xAD5A5, {0xAD5A8, 0xAD5A7, 0xAD5A6}, {2, 1, 1}, 0xAB7BB, "Folgunthur"},
    {0x22F52, 1344, 2560, 1760, 1.5708f, 0x7C25C, 0x7C25D, {0x7C25B, 0x7C25A, 0x7C259}, {1, 2, 1}, 0x7C260, "Forelhost"},
    {0x151F5, 6317, -2182, -634, 0.7854f, 0xB638A, 0xB6389, {0xB6388, 0xB6387, 0xB6386}, {2, 1, 1}, 0xB634C, "Yngol Barrow"},
    {0x6CCBB, -2784, 6384, -1696, 3.1416f, 0x6F028, 0x6F024, {0x6F027, 0x6F026, 0x6F025}, {2, 0, 1}, 0x663D7, "Shroud Hearth Barrow"},
    {0x15226, -1240, -5624, 1436, 4.7124f, 0xED404, 0xED406, {0xED403, 0xED402, 0xED401}, {2, 2, 1}, 0xED417, "Reachwater Rock (emerald)"},
    {0x15226, -1240, -2568, 1428, 4.7124f, 0xED3FD, 0xED3FF, {0xED3FC, 0xED3FB, 0xED3FA}, {2, 0, 2}, 0xAB7BB, "Reachwater Rock (ivory)"},
};
static void doors() {
    con("player.setav health 100000");
    int open = 0;
    for (const ClawDoor &d : kDoors) {
        f32 at[3];
        before(d, 110.f, at, 16.f);
        travel(d.cell, at[0], at[1], at[2], 0.f);
        con("killall");
        open += open_claw_door(d);
    }
    EXPECT(open == (int)OSK_ARRAY_COUNT(kDoors) || (!s_fresh && open >= 8));
    { // Snow Veil Sanctum's has no claw: its handle is on the far side (last of all: a scene of its quest takes the player away)
        const ClawDoor d = {0x25E24, 4181, -3264, 441, 1.5708f, 0xCEE2B, 0xCEE2C, {0, 0, 0}, {0, 0, 0}, 0, "Snow Veil Sanctum"};
        f32 at[3], past[3], p[3];
        before(d, 110.f, at, 16.f), before(d, -220.f, past, 16.f);
        travel(d.cell, at[0], at[1], at[2], 0.f);
        con("killall");
        EXPECT(!walk(past[0], past[1], 120));
        EXPECT(mid(0xCEE27, p) && use(0xCEE27, p[0] + 90, p[1], p[2] - 90, 0, 800));
        go(at[0], at[1], at[2]);
        EXPECT(walk(past[0], past[1], 300));
    }
    std::printf("claw doors elsewhere: %d of %d open\n", open, (int)OSK_ARRAY_COUNT(kDoors));
}
struct Trap { u32 cell, pad, moves; bool hurts; const char *name; bool wire = false; };
static const Trap kTraps[] = { // pad 0: there is no plate, it is set off by itself
    {0x563E2, 0x93049, 0x93049, true, "bear trap, Fort Snowhawk"},
    {0x1CE8A, 0x103994, 0x103994, true, "bear trap, Fort Neugrad"},
    {0x37CC6, 0x50C2B, 0x50C22, true, "metal plate and spears, Mercer Frey's house"},
    {0x37CC6, 0x50EF3, 0x50EF3, true, "fire plate, Mercer Frey's house"},
    {0x152C0, 0x3E539, 0x3E538, true, "tripwire and mace, Ansilvund", true},
    {0x275D8, 0x7AFE3, 0x7AFE2, true, "tripwire and Falmer wall, Tolvald's Cave", true},
    {0x151FA, 0x5CF0F, 0x5CEDD, false, "metal plate and wooden wall, Serpent's Bluff"},
    {0x58B4C, 0x50021, 0x50021, false, "Dwemer plate, Nchuand-Zel"},
    {0x1523F, 0x2016D, 0x2016E, false, "Dwemer plate and spears, Mzulft"},
    {0x1523F, 0, 0xAF33E, false, "Dwemer piston, Mzulft"},
    {0x7614C, 0, 0x76317, true, "Dwemer thresher, Irkngthand"},
    {0x36A72, 0, 0x8C3BF, true, "Dwemer thresher, Markarth"},
    {0x15286, 0, 0x914BA, false, "rock chute, Faldar's Tooth"},
    {0x15257, 0, 0x61BE9, false, "Dwemer ballista, Raldbthar"},
};
// away: those of the cell who would fight the ambusher before it wakes. Ansilvund's storm warlocks (3E4D2, 3E4D3: only
// WarlockFaction, neutral to DraugrFaction, Very Aggressive AI) attack the alcove draugr on sight by Skyrim's rules;
// what is looked at here is the trigger waking it.
struct Ambush { u32 cell, ref; const char *name; u32 away[2]; };
static const Ambush kAmbushes[] = {
    {0x152C0, 0x93C1C, "draugr, Ansilvund", {0x3E4D2, 0x3E4D3}}, {0x58B4C, 0x9C1F5, "Dwarven spider, Nchuand-Zel", {}}, {0x58B4C, 0x9C1F1, "Dwarven sphere, Nchuand-Zel", {}}, {0x275D8, 0x3C9E3, "Falmer, Tolvald's Cave", {}},
    {0x67F2A, 0x9D631, "frostbite spider, Snapleg Cave", {}}, {0x1FC66, 0x9812D, "centurion, Shimmermist Cave", {}},
};
static bool placed(u32 cell, u32 ref, f32 p[3]) { // the cell in, then where the ref is
    if (F->location_form != cell) travel(cell, 0, 0, 0, 0);
    if (!mid(ref, p)) return false;
    return true;
}
// A tripwire counts down its TriggerCount, a property with functions of its own: 0 where the machine binds only the automatic ones.
static bool counts(u32 pad) {
    const OskScriptVM *vm = osk_quest_vm(QS());
    const u32 id = osk_script_name(vm, "Count");
    OskScriptValue v{};
    return id == OSK_SCR_NONE || osk_script_form_get_var(vm, pad, 0, id, &v) != OSK_OK || v.v.i > 0;
}
static void others() {
    if (!s_fresh || !s_clips) return;
    con("player.setav health 100000");
    for (const Ambush &m : kAmbushes) {
        const int was = g_failures;
        OskActorState a{};
        f32 at[3] = {0, 0, 0};
        for (u32 w : m.away)
            if (w) con("prid %08X", w), con("disable"), con("prid");
        if (F->location_form != m.cell) travel(m.cell, 0, 0, 0, 0);
        bool here = osk_quest_ref_position(QS(), m.ref, at, nullptr, nullptr);
        if (here) go(at[0] + 250, at[1], at[2] + 20), here = until([&] { return osk_actors_get(m.ref, &a) != 0; }, 300);
        EXPECT(here);
        if (here) {
            idle(60);
            osk_actors_get(m.ref, &a);
            std::memcpy(at, a.pos, sizeof at);
            idle(60);
            osk_quest_activate(QS(), m.ref, 0x14u); // what its trigger does
            EXPECT(until([&] { return osk_actors_get(m.ref, &a) && (a.combat >= 3 || std::hypot(a.pos[0] - at[0], a.pos[1] - at[1]) > 120.f); }, 900)); // out and about
        }
        std::printf("  %-48s %s (%.0f %.0f %.0f -> %.0f %.0f %.0f combat %d)\n", m.name, g_failures == was ? "ok" : "FAILED", at[0], at[1], at[2], a.pos[0], a.pos[1], a.pos[2], a.combat);
    }
    for (const Trap &t : kTraps) {
        const int was = g_failures;
        f32 p[3];
        con("player.setav health 3000");
        const bool here = placed(t.cell, t.pad ? t.pad : t.moves, p);
        EXPECT(here);
        if (!t.pad) osk_quest_ref_position(QS(), t.moves, p, nullptr, nullptr); // (the middle of a blade is under the floor)
        if (here) {
            go(p[0], p[1] + (t.pad ? 160 : 40), p[2] + 10); // (its cell's things come in)
            con("killall");
            idle(60);
            until([] { return hp() > 2999.f; }, 1200); // (what came before has healed: else that hides the blow)
            con("player.setav healratemult 0"); // (3000 health mends 21 a second, more than a fire plate's burn)
            s_watch[0] = t.moves, s_moved = false;
            const f32 h = s_least = hp();
            if (t.pad) EXPECT(onto(t.pad));
            else { // whoever stands before it
                f32 z, q[3] = {p[0] + 40, p[1], p[2] + 10};
                osk_nav_update(p);
                for (int i = 0; i < 32; i++) {
                    const f32 w[3] = {p[0] + (30 + 10 * (i / 8)) * std::cos(i * 0.785f), p[1] + (30 + 10 * (i / 8)) * std::sin(i * 0.785f), p[2] + 20};
                    if (osk_nav_locate(w, &z) && std::fabs(z - p[2]) < 80) { q[0] = w[0], q[1] = w[1], q[2] = z + 4; break; }
                }
                go(q[0], q[1], q[2]), idle(20), osk_quest_activate(QS(), t.moves, 0x14u);
                // (it strikes who stands there as it comes up; the one of Irkngthand goes on and off by itself besides, and to use one that runs stops it)
                for (int n = 0; n < 6 && t.hurts && (idle(100), s_least >= h - 4.f); n++) go(q[0], q[1], q[2]), osk_quest_activate(QS(), t.moves, 0x14u);
            }
            idle(150);
            if (t.moves == kMace && s_mace_fell) std::printf("  (someone else set it off before: %s)\n", t.name);
            else if (t.wire && !counts(t.pad)) std::printf("  (the property TriggerCount is not bound: %s)\n", t.name);
            else {
                if (t.moves) EXPECT(s_moved);
                if (t.hurts) EXPECT(s_least < h - 4.f);
            }
            s_watch[0] = 0;
            con("player.setav healratemult 100");
        }
        std::printf("  %-48s %s (at %.0f %.0f %.0f, the player %.0f %.0f %.0f)\n", t.name, g_failures == was ? "ok" : "FAILED", p[0], p[1], p[2], F->player_pos[0], F->player_pos[1], F->player_pos[2]);
    }
    con("player.setav health 100000");
}

int main(int argc, char **argv) {
    const char *e = std::getenv("OSK_REAL_DATA");
    if (!e || !*e) e = std::getenv("OSK_DATA");  /* what the rest of the suite is told, so one variable is enough */
    const char *home = std::getenv("HOME");
    s_dir = e && *e ? e : std::string(home ? home : "") + "/OpenSK-Vita-data/";
    if (s_dir.back() != '/') s_dir += '/';
    struct stat sb;
    for (const char *f : {"interiors.osk", "scripts.osk", "quest_ai.osk", "doors.osk", "anims.osk", "navmesh.osk"})
        if (stat((s_dir + f).c_str(), &sb)) { std::printf("no %s%s: skipped\n", s_dir.c_str(), f); return 77; }
    s_self = argv[0];
    s_talks = std::getenv("OSK_TEST_TALK") != nullptr;
    boot();
    s_fresh = osk_assets_find(osk_synth_key(OSK_ASSET_RECORDS, OSK_REC_KIND_TABLE, OSK_FOURCC('P', 'C', 'L', 'P'), 0), nullptr) != nullptr;
    s_clips = osk_assets_find(osk_path_key("meshes/actors/draugr/animations/alcove_idle.hkx"), nullptr) != nullptr;
    if (!s_fresh || !s_clips) std::printf("old data (%s%s): what moves is not looked at\n", s_fresh ? "" : "doors.osk has no PCLP ", s_clips ? "" : "anims_chars4.osk has no ambush clips");
    if (argc == 3 && !std::strcmp(argv[1], "load")) { // what `save` starts
        loaded(argv[2]), leave(), turnin();
        std::printf("  in the loaded game: %s (MS13 %d, MQ103 %d)\n", g_failures ? "FAILED" : "ok", stage(MS13), stage(MQ103));
        std::fflush(stdout);
        osk_app_shutdown();
        return g_failures != 0;
    }
    static const struct { const char *name; void (*fn)(); } kParts[] = {{"start", start}, {"enter", enter}, {"pillars", pillars}, {"web", web}, {"arvel", arvel}, {"crypt", crypt}, {"claw", claw},
        {"word", word}, {"boss", boss}, {"save", save}, {"exit", leave}, {"turnin", turnin}, {"others", others}, {"doors", doors}};
    for (const auto &p : kParts) {
        bool on = argc < 2;
        for (int i = 1; i < argc; i++) on |= !std::strcmp(argv[i], p.name);
        if (!on) continue;
        const int was = g_failures;
        p.fn();
        s_played |= p.fn == boss;
        std::printf("%-8s %s (MS13 %d, MQ103 %d)\n", p.name, g_failures == was ? "ok" : "FAILED", stage(MS13), stage(MQ103));
        std::fflush(stdout);
    }
    osk_app_shutdown();
    return g_failures != 0;
}
