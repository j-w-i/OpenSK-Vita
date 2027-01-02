// Scenario 67: a fight with many, and hunters of every size in narrow places.
//   - whoever hunts the player over the navmesh of six dungeons gets there, whatever its size, and its body stays out of the walls
//   - what they fight by: their style's own numbers, no more bashes for somebody who staggers, no stagger begun anew in the middle of
//     one, and all of their attacks after a save in the middle of the fight (#289)
//   - a fight with a dozen costs so much a frame for each of them (instructions, as scenario 55 counts them)
// IG_PURSUIT=N: N hunts in each dungeon instead of 4, to compare two builds (the same ones every time); IG_PURSUIT_IN=K: in the Kth dungeon only.
#include "ingame_harness.h"

#include <algorithm>
#include <ctime>
#ifdef __APPLE__
#include <libproc.h>
#include <unistd.h>
#endif

extern "C" {
#include "actor/nav.h"
#include "app/people.h"
#include "quest/quest_internal.h"
#include "game/collision.h"
#include "game/player_combat.h"
}

namespace {
constexpr u32 BANDIT = 0x1BCD8u;
struct Kind { u32 base; const char *name; };
constexpr Kind KINDS[] = {{BANDIT, "bandit"}, {0x55944u, "draugr"}, {0xAFBA2u, "troll"}, {0x23AB7u, "skeever"}, {0x23ABEu, "wolf"}};

double spent() { // instructions (macOS), else microseconds of the processor's time
#ifdef __APPLE__
    rusage_info_v4 r{};
    if (!proc_pid_rusage(getpid(), RUSAGE_INFO_V4, (rusage_info_t *)&r) && r.ri_instructions) return (double)r.ri_instructions;
#endif
    timespec t{};
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t);
    return (double)t.tv_sec * 1e6 + (double)t.tv_nsec * 1e-3;
}
u32 spawn(u32 base, IgV3 at) {
    const f32 p[3] = {at.x, at.y, at.z};
    const u32 ref = osk_quest_spawn(ig_qs(), base, p, 0.f, 0);
    ig_until(600, [&] { OskActorState s; return osk_actors_get_loaded(ref, &s) && osk_combatant_get(ref); });
    return ref;
}
void kill(u32 ref) {
    osk_actors_command(ref, OSK_ACTOR_CMD_DIE);
    if (OskCombatant *c = osk_combatant_get(ref)) c->flags |= OSK_CBT_F_DEAD, c->av.cur[0] = 0.f;
}
bool open_around(const f32 p[3]) { // not in a niche or a coffin
    const f32 o[3] = {p[0], p[1], p[2] + 70.f};
    OskRayHit hit;
    for (int k = 0; k < 8; k++) {
        const f32 d[3] = {std::sin(k * 0.785f), std::cos(k * 0.785f), 0.f};
        if (osk_collision_raycast(osk_app_collision(), o, d, 60.f, &hit)) return false;
    }
    return true;
}
f32 in_wall(const OskActorState &s) { // how far walls reach into the body, at the height of the belt
    const f32 R = s.body_radius > 0.f ? s.body_radius : 22.f, o[3] = {s.pos[0], s.pos[1], s.pos[2] + std::fmax(40.f, 0.5f * s.body_height)};
    f32 deep = 0.f;
    for (int k = 0; k < 8; k++) {
        const f32 d[3] = {std::sin(k * 0.785f), std::cos(k * 0.785f), 0.f};
        OskRayHit hit;
        if (osk_collision_raycast(osk_app_collision(), o, d, R, &hit) && !hit.terrain && std::fabs(hit.normal[2]) < 0.5f) deep = std::fmax(deep, R - hit.distance);
    }
    return deep;
}

void hunts() {
    static const struct { u32 cell; const char *name; } D[] = {{0x371DEu, "Bleak Falls Temple"}, {0x2A03Au, "Dustman's Cairn"}, {0x41777u, "Swindler's Den"}, {0x270ABu, "Ustengrav"}, {0x15280u, "Folgunthur"}, {0xBA599u, "Broken Oar Grotto"}};
    const int want = getenv("IG_PURSUIT") ? atoi(getenv("IG_PURSUIT")) : 4, only = getenv("IG_PURSUIT_IN") ? atoi(getenv("IG_PURSUIT_IN")) : 0;
    int tried = 0, got = 0, frames = 0, in = 0;
    f32 all = 0.f, worst = 0.f;
    double cost = 0.;
    for (const auto &d : D) {
        if (only && &d != &D[only - 1]) continue;
        if (!ig_travel(0, d.cell, {0.f, 0.f, 0.f}, 0.f)) { ig_note("%s: not entered", d.name); continue; }
        ig_idle(30);
        std::vector<IgV3> spot;
        for (const OskActorState &a : ig_actors())
            for (int k = 0; k < 17; k++) {
                const f32 out = k ? 90.f + 60.f * (f32)((k - 1) / 8) : 0.f;
                f32 p[3] = {a.pos[0] + out * std::sin(k * 0.785f), a.pos[1] + out * std::cos(k * 0.785f), a.pos[2] + 8.f};
                if (!osk_nav_locate(p, &p[2]) || std::fabs(p[2] - a.pos[2]) > 80.f || !open_around(p)) continue;
                spot.push_back({p[0], p[1], p[2]});
                break;
            }
        for (const OskActorState &a : ig_actors()) osk_actors_command(a.ref_id, OSK_ACTOR_CMD_DIE);
        int here = 0;
        for (size_t step = 1; step < spot.size() && here < want; step++)
            for (size_t i = 0; i < spot.size() && here < want; i++) {
                const size_t k = (i + step) % spot.size();
                const f32 a[3] = {spot[i].x, spot[i].y, spot[i].z}, b[3] = {spot[k].x, spot[k].y, spot[k].z}, dd = ig_dist(spot[i], spot[k]);
                f32 pts[64][3];
                if (dd < 400.f || dd > 1800.f) continue;
                const u32 n = osk_nav_find_path(a, b, pts, 64);
                f32 way = n ? std::hypot(pts[0][0] - a[0], pts[0][1] - a[1]) : 0.f;
                for (u32 j = 1; j < n; j++) way += std::hypot(pts[j][0] - pts[j - 1][0], pts[j][1] - pts[j - 1][1]);
                if (n < 3 || way > 3000.f) continue; // (straight there: no test)
                const Kind &kind = KINDS[here++ % 5];
                ig_stand({b[0], b[1], b[2] + 4.f}, 0.f);
                const u32 h = spawn(kind.base, {a[0], a[1], a[2] + 4.f});
                OskCombatant *c = osk_combatant_get(h);
                if (!c) continue;
                c->flags |= OSK_CBT_F_HOSTILE | OSK_CBT_F_IN_COMBAT;
                bool there = false;
                f32 deep = 0.f, sum = 0.f;
                int f = 0;
                OskActorState s{};
                const double c0 = spent();
                for (; f < 30 * 25 && !there; f++) {
                    c->lost_t = c->far_t = 0.f; // (it knows where the player is)
                    ig_idle(1);
                    if (!osk_actors_get_loaded(h, &s)) continue;
                    const f32 w = in_wall(s);
                    deep = std::fmax(deep, w), sum += w, in += w > 0.35f * s.body_radius;
                    const IgV3 p = ig_player();
                    there = std::hypot(s.pos[0] - p.x, s.pos[1] - p.y) < 190.f && std::fabs(s.pos[2] - p.z) < 120.f;
                }
                cost += spent() - c0;
                if (ig_dist(ig_player(), spot[k]) > 400.f) { kill(h); continue; } // (no floor where the player was put)
                tried++, got += there, frames += f, all += sum, worst = std::fmax(worst, deep);
                ig_note("%s, %s: %4.0f to go, %.0f up: %s after %.1f s, in walls %.1f (most %.1f)%s", d.name, kind.name, (double)way, (double)(b[2] - a[2]), there ? "there" : "NOT there", f / 30.,
                        (double)(sum / (f32)f), (double)deep, there ? "" : (" at " + std::to_string((int)s.pos[0]) + " " + std::to_string((int)s.pos[1]) + " " + std::to_string((int)s.pos[2])).c_str());
                kill(h);
            }
    }
    ig_note("hunts: %d of %d there, %.1f s each, %.2f units in walls on the way (most %.1f), deep in them %.1f%% of it, %.0f a frame", got, tried, frames / 30. / tried, (double)(all / (f32)frames), (double)worst, 100. * in / frames, cost / frames);
    IG_CHECK(tried >= (only ? 3 : 15) && got * 10 >= tried * 9, "hunters of five sizes reach the player: %d of %d", got, tried);
}

void rules(IgV3 at) {
    ig_stand(at, 0.f), ig_idle(30);
    const u32 b = spawn(BANDIT, {at.x + 110.f, at.y, at.z + 30.f});
    OskCombatant *c = osk_combatant_get(b);
    IG_CHECK(c != nullptr, "a bandit");
    if (!c) return;
    OskCombatStyle cs{};
    IG_CHECK(app_person_combat_style(b, BANDIT, &cs), "it has a combat style");
    IG_CHECK(cs.attack_staggered_mult < 1.f && cs.bash_attack_mult < 1.4f && cs.strafe > 0.5f, "its numbers are its record's: strikes who staggers %.2f, bashes a blow %.2f, goes round %.2f",
             (double)cs.attack_staggered_mult, (double)cs.bash_attack_mult, (double)cs.strafe);
    // it staggers again and again: each of them ends
    int on = 0, ends = 0;
    for (int f = 0, was = 0; f < 240; f++) {
        if (f % 10 == 0) osk_actors_command(b, OSK_ACTOR_CMD_STAGGER);
        ig_idle(1);
        OskActorHeard h{};
        osk_actors_heard(b, &h);
        on += h.staggers, ends += was && !h.staggers, was = h.staggers;
    }
    IG_CHECK(ends >= 2, "who is struck while it staggers does not begin anew: %d staggers ended in 8 s (%d frames of them)", ends, on);
    // the player staggers all the time: that is no reason to bash him
    c->flags |= OSK_CBT_F_HOSTILE | OSK_CBT_F_IN_COMBAT, c->av.cur[0] = c->av.base[0] = 1e5f;
    cs.bash_mult = 0.01f, cs.bash_recoiled_mult = 1e5f, cs.bash_attack_mult = cs.bash_power_attack_mult = 1.f, cs.strafe = cs.fallback_mult = 0.f;
    int bashes = 0, staggers = 0;
    for (int f = 0, was = 0; f < 30 * 20; f++) {
        osk_actors_set_combat_style(b, &cs);
        ig_qs()->wf.push_actor_away(ig_qs()->wf.user, 0, IG_PLAYER, 0.f);
        ig_idle(1);
        OskActorCombatInfo ci{};
        const int now = osk_actors_combat_info(b, &ci) && ci.tactic == OSK_TACTIC_BASH;
        bashes += now && !was, was = now, staggers += osk_app_combat_info()->action == OSK_BODY_ACT_STAGGER;
    }
    IG_CHECK(staggers > 300 && bashes <= 1, "no more bashes because he staggers: %d in 20 s", bashes);
    // saved in the middle of it
    osk_actors_set_combat_style(b, nullptr);
    const u32 had = c->atk.n, done = ig_frame()->transitions_done;
    const std::vector<u8> img = ig_save();
    IG_CHECK(osk_app_load_state(img.data(), (u32)img.size()) == OSK_OK && ig_settle(done), "saved and loaded in the middle of a fight");
    ig_idle(60);
    c = osk_combatant_get(b);
    IG_CHECK(had > 0 && c && c->atk.n == had, "it still knows its %u attacks (%d)", had, c ? (int)c->atk.n : -1);
    kill(b), ig_idle(30);
}

double a_frame(int stretches) { // the middle one of stretches of 30 frames
    std::vector<double> c;
    for (int i = 0; i < stretches; i++) {
        const double a = spent();
        ig_idle(30);
        c.push_back((spent() - a) / 30.);
    }
    std::sort(c.begin(), c.end());
    return c[c.size() / 2];
}
double crowd(const char *where, IgV3 at, f32 ring) {
    ig_stand(at, 0.f), ig_idle(60);
    std::vector<u32> them;
    for (int k = 0; k < 12; k++) {
        f32 p[3] = {at.x + ring * std::sin(k * 0.5236f), at.y + ring * std::cos(k * 0.5236f), at.z + 30.f};
        them.push_back(spawn(BANDIT, {p[0], p[1], p[2]}));
    }
    ig_idle(60);
    const double calm = a_frame(9);
    for (u32 r : them) if (OskCombatant *c = osk_combatant_get(r)) c->flags |= OSK_CBT_F_HOSTILE | OSK_CBT_F_IN_COMBAT, c->av.cur[0] = c->av.base[0] = 1e5f;
    ig_idle(240);
    std::vector<double> x;
    u32 h0 = osk_app_combat_info()->hits_taken;
    for (int k = 0; k < 8; k++) { // he moves about, so that they come after him
        ig_hold(0, 30, k & 1 ? 1.f : -1.f, k & 2 ? 1.f : -1.f);
        x.push_back(a_frame(5));
    }
    std::sort(x.begin(), x.end());
    int fight = 0;
    for (u32 r : them) { OskActorCombatInfo ci; fight += osk_actors_combat_info(r, &ci) != 0; }
    const double c = x[x.size() / 2];
    ig_note("%s, a dozen: %.0f a frame at peace, %.0f fighting (%u blows taken, %d there)", where, calm, c, osk_app_combat_info()->hits_taken - h0, fight);
    for (u32 r : them) kill(r);
    ig_idle(60);
    return c;
}
} // namespace

void ig_pursuit(const std::string &data) { // 67
    const IgV3 at = {4000.f, -20000.f, -5215.f};
    if (!ig_boot(data, IG_TAMRIEL, at, 0.f, 13.f)) { IG_CHECK(false, "the game starts in the hills"); return; }
    ig_until(900, ig_arrived), ig_idle(60);
    ig_console("tgm"), ig_console("killall"), ig_read_boxes(true), ig_console("set timescale to 0");
    ig_hurry(true);
    if (!getenv("IG_PURSUIT_IN")) rules(at), ig_hurry(true), crowd("the hills", at, 420.f);
    hunts();
}
