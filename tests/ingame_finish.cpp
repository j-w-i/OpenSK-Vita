// tests/ingame_finish.cpp: the player's last blow plays the animation for two (app_killmove.inc.h): it begins only where the blow would
// kill, both take part, the enemy dies of it, nothing strikes the player meanwhile, and afterwards everything is as before.
#include "ingame_harness.h"
#include <cmath>
#include <cstring>
#include <string>
extern "C" {
#include "actor/actor.h"
#include "combat/combat.h"
#include "dialogue/dialogue.h"
#include "game/player_body.h"
}

static const IgV3 kAt = {4000.f, -20900.f, -5256.f};

static bool strike(u32 r, IgArm with) { // from the front, and once more while it does not begin
    int held = 0;
    for (int n = 0; n < 12 && !osk_app_finishing(); n++) {
        OskActorState s;
        if (!osk_actors_get_loaded(r, &s) || s.dead) return false;
        const f32 dx = ig_player().x - s.pos[0], dy = ig_player().y - s.pos[1], w = std::atan2(dx, dy);
        ig_stand(IgV3{s.pos[0] + std::sin(w) * 95.f, s.pos[1] + std::cos(w) * 95.f, s.pos[2] + 10.f}, w + 3.14159265f);
        for (int i = 0; i < 12; i++) {
            if (!osk_actors_get_loaded(r, &s)) return false;
            OskInput in{};
            // (stood elsewhere the move chosen is forgotten, and who staggers chooses no other: the blow waits for that)
            if (osk_app_combat_info()->action == OSK_BODY_ACT_STAGGER && held++ < 240) i = 0;
            if (i > 8) in.buttons = OSK_BTN_R, in.pressed = i == 9 ? (u32)OSK_BTN_R : 0u;
            ig_step_at(IgV3{s.pos[0], s.pos[1], s.pos[2] + 60.f}, in);
            if (osk_app_finishing()) return true;
        }
        ig_idle(with == IG_SWORD ? 12 : 20);
    }
    return osk_app_finishing() != 0;
}

void ig_finish(const std::string &data) { // 30
    if (!ig_boot(data, IG_TAMRIEL, kAt, 0.f, 13.f)) { IG_CHECK(false, "the game starts in the hills"); return; }
    ig_until(900, ig_arrived), ig_idle(60);
    ig_console("killall"), ig_read_boxes(true);
    ig_arm(IG_SWORD);
    static const struct { u32 base; const char *what, *move; int camera = -1; } kFoes[] = { // 22: through his own eyes
        {0x0001BCD8u, "bandit", "1hmkillmoveshortb"}, {0x00055944u, "draugr", "1hmkillmovedraugrb"}, {0x00023ABEu, "wolf", "1hmkillmovewolfa"},
        {0x00023A8Au, "bear", "1hmkillmovebeara"},    {0x00023AAEu, "giant", "1hmkillmovegiantb"},   {0x0001BCD8u, "bandit", "1hmkillmovedecapslash"},
        {0x0001BCD8u, "bandit", nullptr},            {0x0001BCD8u, "bandit", "1hmkillmoveshortb", 22}, {0x00023ABEu, "wolf", "1hmkillmovewolfa", 22},
    };
    u32 r = 0;
    { // nobody whom the blow leaves alive
        ig_stand(kAt, 0.f), ig_console("tgm");
        const f32 p[3] = {kAt.x, kAt.y + 250.f, kAt.z + 40.f};
        osk_app_finish_with(kFoes[0].move, -1);
        r = osk_quest_spawn(ig_qs(), 0x0001BCD8u, p, 3.14159f, 0);
        ig_until(300, [&] { return osk_combatant_get(r) != nullptr; });
        if (OskCombatant *c = osk_combatant_get(r)) c->av.cur[0] = c->av.base[0] = 5000.f;
        IG_CHECK(!strike(r, IG_SWORD) && ig_health(r) > 0.f, "a bandit whom the blow does not kill is struck as ever (%.0f left)", (double)ig_health(r));
        ig_console("killall"), ig_idle(60), ig_console("tgm");
    }
    ig_console("player.setav onehanded 100000");
    for (const auto &f : kFoes) {
        ig_stand(kAt, 0.f), ig_idle(5);
        const f32 p[3] = {kAt.x, kAt.y + 250.f, kAt.z + 40.f};
        const bool view = ig_frame()->fp_count > 0;
        osk_app_finish_with(f.move ? f.move : "-", f.camera);
        r = osk_quest_spawn(ig_qs(), f.base, p, 3.14159f, 0);
        ig_until(300, [&] { OskActorState s; return osk_combatant_get(r) && osk_actors_get_loaded(r, &s); });
        ig_console("player.restoreav health 10000");
        const bool on = strike(r, IG_SWORD);
        const u32 hits = osk_app_combat_info()->hits_taken;
        IG_CHECK(on, "%s: %s begins", f.what, f.move ? f.move : "a finishing move");
        if (!on) { ig_console("killall"), ig_idle(60); continue; }
        int frames = 0;
        f32 most = 0.f, head = 0.f;
        int own = 0;
        const IgV3 from = ig_player();
        while (osk_app_finishing() && frames++ < 900) {
            OskInput in{}; // (he may press what he likes)
            in.ly = 1.f, in.buttons = in.pressed = frames % 40 == 0 ? (u32)OSK_BTN_R : 0u;
            ig_step(in);
            OskActorState s;
            own += ig_frame()->fp_count > 0;
            const f32 *e = ig_frame()->view.cam_pos;
            head = std::fmax(head, ig_dist(IgV3{e[0], e[1], e[2]}, IgV3{ig_player().x, ig_player().y, ig_player().z + 120.f}));
            if (osk_actors_get_loaded(r, &s) && !s.dead) most = std::fmax(most, std::hypot(s.pos[0] - ig_player().x, s.pos[1] - ig_player().y));
        }
        IG_CHECK(!osk_app_finishing() && frames > 20, "%s: it is over after %.1f s", f.what, (double)((f32)frames * IG_DT));
        IG_CHECK(ig_health(r) <= 0.f, "%s: dead of it", f.what);
        if (f.camera == 22) IG_CHECK(view && own + 2 >= frames && head > 5.f && head < 110.f, "%s: seen through his own eyes (%d of %d frames), his head goes with it (%.0f)", f.what, own, frames, (double)head);
        IG_CHECK(osk_app_combat_info()->hits_taken == hits, "%s: nothing strikes the player meanwhile", f.what);
        IG_CHECK(most < 260.f, "%s: the two stay together (%.0f apart at most)", f.what, (double)most);
        ig_idle(10);
        IG_CHECK((ig_frame()->fp_count > 0) == view, "%s: the view is his own again", f.what);
        ig_hold(0, 30, 0.f, 1.f);
        IG_CHECK(ig_dist(from, ig_player()) > 30.f, "%s: he walks again", f.what);
        ig_console("killall"), ig_idle(60);
    }
    osk_app_finish_with("-", -1);
    { // a dragon, down on its feet: up onto its head, and its soul is his as ever
        ig_stand(kAt, 0.f), ig_idle(5);
        const f32 p[3] = {kAt.x, kAt.y + 900.f, kAt.z + 40.f};
        s32 souls = (s32)osk_app_dragon_souls();
        ig_console("player.restoreav health 10000"), ig_console("tgm");
        const auto comes = [&] {
            r = osk_quest_spawn(ig_qs(), 0x0001CA03u, p, 3.14159f, 0);
            ig_until(300, [&] { OskActorState s; return osk_combatant_get(r) && osk_actors_get_loaded(r, &s); });
        };
        comes();
        for (int n = 0; n < 40 && !osk_app_finishing(); n++) {
            OskActorState s;
            if (ig_health(r) <= 0.f) ig_console("killall"), ig_idle(60), souls = (s32)osk_app_dragon_souls(), comes(); // (no room for the move on that side: the blow alone killed it)
            osk_actors_dragon_rend(r, 60.f);
            if (!ig_until(600, [&] { return osk_actors_can_pair(r) == 1; }) || !osk_actors_get_loaded(r, &s) || s.dead) continue;
            const f32 side = s.heading + (f32)(n % 5 - 2) * 0.4f; // (on a level with it: the move is for no more than 35 up or down)
            ig_stand(IgV3{s.pos[0] + std::sin(side) * 420.f, s.pos[1] + std::cos(side) * 420.f, s.pos[2] + 10.f}, side + 3.14159265f);
            ig_idle(20);
            if (std::fabs(ig_player().z - s.pos[2]) < 34.f && osk_actors_can_pair(r)) ig_hold(OSK_BTN_R, 1), ig_idle(8);
        }
        const bool on = osk_app_finishing() != 0;
        IG_CHECK(on, "a dragon: a finishing move begins");
        int frames = 0;
        OskActorState s{};
        f32 most = 0.f, high = 0.f, at[3];
        while (osk_app_finishing() && frames++ < 1500) {
            ig_idle(1);
            if (osk_actors_get_loaded(r, &s) && frames > 30 && !s.dead) most = std::fmax(most, std::fabs(std::hypot(s.pos[0] - ig_player().x, s.pos[1] - ig_player().y) - 394.f));
            if (osk_body_bone_pos("NPC Spine1 [Spn1]", at)) high = std::fmax(high, at[2] - ig_player().z);
        }
        IG_CHECK(on && !osk_app_finishing() && most < 12.f, "it is over after %.1f s, and it kept still (%.0f)", (double)((f32)frames * IG_DT), (double)most);
        IG_CHECK(ig_health(r) <= 0.f && osk_actors_get_loaded(r, &s) && s.dead, "it is dead of it (he was %.0f high)", (double)high);
        const bool soul = ig_until(1800, [&] { return (s32)osk_app_dragon_souls() > souls; }) != 0;
        IG_CHECK(soul, "its soul is his (%d, %d before)", (int)osk_app_dragon_souls(), (int)souls);
        const IgV3 from = ig_player();
        ig_hold(0, 30, 0.f, -1.f);
        IG_CHECK(ig_dist(from, ig_player()) > 30.f, "he walks again");
        ig_console("tgm"), ig_console("killall"), ig_idle(60);
    }
    { // whoever dies while speaking to the player speaks no more, and the player is free
        ig_lower(), ig_idle(30);
        const u32 trader = 0x0001A672u; // Belethor
        if (ig_travel(0, 0x000165B3u, IgV3{120.f, -140.f, 74.f}, 0.f)) {
            ig_idle(60);
            const bool talks = ig_talk_to(trader);
            IG_CHECK(talks && osk_dialogue_active(), "Belethor talks");
            ig_console("killall"), ig_idle(20);
            OskActorState s;
            IG_CHECK(!osk_dialogue_active(), "he dies: the talk is over (dead %d)", osk_actors_get(trader, &s) ? s.dead : -1);
        }
    }
    { // and the others do the same to him: a bandit whose next ordinary blow would be his death
        IG_CHECK(ig_travel(IG_TAMRIEL, 0, kAt, 0.f), "the hills again"), ig_idle(60);
        ig_console("killall"), ig_arm(IG_SWORD), ig_idle(60);
        const std::vector<u8> before = ig_save();
        const bool own = ig_frame()->fp_count > 0;
        auto loads = [&] { const int ok = osk_app_load_state(before.data(), (u32)before.size()) == OSK_OK; ig_until(900, ig_arrived), ig_idle(60); return ok; };
        osk_app_finish_with("1hmkillmoved", -1);
        for (int again = 0, tries = 0; again < 2; again++) { // the first one is killed half way through
            const char *what = again ? "a bandit finishes him" : "a bandit who dies of something else half way";
            ig_stand(kAt, 0.f), ig_idle(5);
            const f32 p[3] = {kAt.x, kAt.y + 250.f, kAt.z + 40.f};
            r = osk_quest_spawn(ig_qs(), 0x0001BCD8u, p, 3.14159f, 0);
            bool on = false;
            for (int n = 0; n < 1800 && !on && !osk_app_player_dead(); n++) {
                if (n % 30 == 0) ig_console("player.restoreav health 10000"), ig_console(n < tries * 40 ? "player.damageav health 1" : "player.damageav health 99"); // (another of its blows each time: it fights the same after a load)
                ig_idle(1), on = osk_app_finishing() != 0;
            }
            if (!on && tries++ < 25) { (void)loads(), ig_console("killall"), ig_idle(60), again--; continue; } // (a power attack is none of these, and kills him as well)
            IG_CHECK(on && !osk_app_player_dead(), "%s: the move begins", what);
            if (!on) break;
            ig_idle(10);
            OskActorState s;
            IG_CHECK(ig_frame()->fp_count == 0 && osk_actors_get_loaded(r, &s) && std::hypot(s.pos[0] - ig_player().x, s.pos[1] - ig_player().y) < 160.f, "%s: seen from outside, the two together", what);
            const f32 apart = std::hypot(s.pos[0] - ig_player().x, s.pos[1] - ig_player().y);
            IG_CHECK(apart > 25.f, "%s: one before the other (%.0f apart)", what, (double)apart);
            if (!again) {
                ig_console("killall"), ig_idle(20);
                IG_CHECK(!osk_app_finishing() && !osk_app_player_dead() && (ig_frame()->fp_count > 0) == own, "%s: he is let go", what);
                const IgV3 at = ig_player();
                ig_hold(0, 30, 0.f, 1.f);
                IG_CHECK(ig_dist(at, ig_player()) > 30.f, "%s: he walks again", what);
                continue;
            }
            int n = 0;
            for (; n < 1500 && !osk_app_death_over(); n++) ig_idle(1);
            f32 lies[3];
            IG_CHECK(osk_app_player_dead() && osk_app_death_over(), "%s: he is dead of it, and it is over after %.1f s", what, (double)((f32)n * IG_DT));
            IG_CHECK(osk_body_bone_pos("NPC Spine1 [Spn1]", lies) && lies[2] - ig_player().z < 45.f, "%s: he lies there", what);
            IG_CHECK(loads(), "the save loads");
            IG_CHECK(!osk_app_player_dead() && (ig_frame()->fp_count > 0) == own, "he lives, and sees with his own eyes");
        }
        ig_console("killall"), ig_idle(60);
    }
    { // his own death: the view leaves his eyes at once, stays by him (the camera has a way of its own) and looks at him, limp, going down; at half speed at first
        IG_CHECK(ig_travel(IG_TAMRIEL, 0, kAt, 0.f), "back in the hills"), ig_idle(60);
        ig_arm(IG_SWORD), ig_idle(30);
        const bool own = ig_frame()->fp_count > 0;
        osk_app_test_die();
        ig_idle(3);
        auto eye = [] { const f32 *p = ig_frame()->view.cam_pos; return IgV3{p[0], p[1], p[2]}; };
        const IgV3 at = eye(), me = ig_player();
        IG_CHECK(own && ig_frame()->fp_count == 0 && ig_dist(at, me) > 90.f && ig_dist(at, me) < 420.f, "dead, he is seen from beside him (%.0f away; through his eyes before: %d)", (double)ig_dist(at, me), own);
        f32 up[3], lies[3];
        IG_CHECK(osk_body_bone_pos("NPC Spine1 [Spn1]", up) && up[2] - me.z > 60.f, "he still stands (%.0f high)", (double)(up[2] - me.z));
        int n = 3;
        f32 jump = 0.f;
        for (IgV3 was = at; n < 1200 && !osk_app_death_over(); n++) ig_idle(1), jump = std::fmax(jump, ig_dist(was, eye())), was = eye();
        IG_CHECK(osk_body_bone_pos("NPC Spine1 [Spn1]", lies) && lies[2] - me.z < 45.f, "he lies on the ground (%.0f high)", (double)(lies[2] - me.z));
        IG_CHECK(jump < 3.f && ig_dist(eye(), me) < 420.f, "the view glides (%.1f in a frame at most, %.0f in all)", (double)jump, (double)ig_dist(at, eye()));
        IG_CHECK(std::fabs((f32)n * IG_DT - 6.25f) < 0.2f, "after %.1f s the last save is loaded", (double)((f32)n * IG_DT));
    }
    // Dragonrend on one that is out over the edge of Dragonsreach's porch: it comes down where the player can get at it, not on the rocks
    // 2600 units below (there Odahviing stood for good, and MQ301 went no further)
    if (ig_travel(0x00046033u, 0, {30351.f, 3829.f, -200.f}, 1.57f)) {
        ig_console("player.restoreav health 10000"), ig_console("tgm");
        const IgV3 me = ig_player();
        const f32 out[3] = {me.x + 2700.f, me.y - 500.f, me.z + 900.f};
        const u32 r2 = osk_quest_spawn(ig_qs(), 0x0001CA03u, out, 4.7f, 0);
        OskActorState s{};
        ig_until(600, [&] { return osk_combatant_get(r2) && osk_actors_get_loaded(r2, &s); });
        ig_until(1200, [&] { return osk_actors_get_loaded(r2, &s) && s.combat != 0; });
        osk_actors_dragon_rend(r2, 30.f);
        IG_CHECK(ig_until(900, [&] { return osk_actors_get_loaded(r2, &s) && !s.flies; }), "it comes down");
        ig_idle(60);
        osk_actors_get_loaded(r2, &s);
        IG_CHECK(std::fabs(s.pos[2] - me.z) < 400.f, "on the porch, not on the rocks below (%.0f %.0f %.0f, he is at %.0f %.0f %.0f)", (double)s.pos[0], (double)s.pos[1], (double)s.pos[2],
                 (double)me.x, (double)me.y, (double)me.z);
        ig_console("killall");
    } else IG_CHECK(false, "to Dragonsreach's porch");
}

// 32: the arrow (or the spell) that is about to kill the last one of a fight is shown: the camera flies with it, then stays with whom it
// struck, the world slowed meanwhile; and only then.
static int shoot(u32 r, bool spell) { // 0: the camera did not go along
    OskActorState s;
    if (!osk_actors_get_loaded(r, &s)) return 0;
    const auto chest = [&] { osk_actors_get_loaded(r, &s); return IgV3{s.pos[0], s.pos[1], s.pos[2] + 70.f}; };
    ig_aim(chest(), 40);
    OskInput in{};
    in.buttons = in.pressed = OSK_BTN_R;
    for (int f = 0; f < 70; f++) ig_step_at(chest(), in), in.pressed = 0;
    ig_step(OskInput{});
    for (int f = 0; f < (spell ? 60 : 12); f++) {
        if (osk_app_shot_shown()) return 1;
        ig_step(OskInput{});
    }
    return 0;
}
void ig_shot_shown(const std::string &data) {
    if (!ig_boot(data, IG_TAMRIEL, kAt, 0.f, 13.f)) { IG_CHECK(false, "the game starts in the hills"); return; }
    ig_until(900, ig_arrived), ig_idle(60);
    ig_console("killall"), ig_read_boxes(true), ig_console("tcai");
    ig_console("player.additem 13985 1"), ig_console("player.additem 1397D 50"), ig_console("player.setav marksman 100000");
    static const struct { const char *what; f32 dist; int spell, camera, foes, health; bool shown; } kCase[] = {
        {"an arrow", 700.f, 0, 0, 1, 50, true},           {"an arrow, the other camera", 700.f, 0, 1, 1, 50, true}, {"a Firebolt", 600.f, 1, 1, 1, 5, true},
        {"an arrow that does not kill", 700.f, 0, 1, 1, 100000000, false}, {"a Firebolt that does not kill", 600.f, 1, 1, 1, 5000, false},
    };
    bool spell = false;
    ig_arm(IG_BOW);
    for (const auto &k : kCase) {
        if (k.spell != (int)spell) { spell = k.spell != 0; ig_lower(), ig_idle(30), ig_arm(spell ? IG_SPELL : IG_BOW, spell ? 0x00012FD0u : 0u); }
        ig_stand(kAt, 0.f), ig_idle(30);
        ig_console("player.restoreav health 10000"), ig_console("player.restoreav magicka 10000");
        const f32 p[3] = {kAt.x, kAt.y + k.dist, kAt.z + 60.f};
        const u32 r = osk_quest_spawn(ig_qs(), 0x0001BCD8u, p, 0.f, 0);
        ig_until(600, [&] { OskActorState s; return osk_combatant_get(r) && osk_actors_get_loaded(r, &s); });
        ig_idle(30);
        if (OskCombatant *c = osk_combatant_get(r)) c->av.cur[0] = c->av.base[0] = (f32)k.health;
        osk_app_finish_with("-", k.camera);
        const bool own = ig_frame()->fp_count > 0;
        int on = 0;
        for (int n = 0; n < 3 && !on && ig_health(r) > 0.f; n++) on = shoot(r, spell); // (the first may come before the bow is up)
        IG_CHECK((on != 0) == k.shown, "%s: the camera %s", k.what, on ? "goes along" : "stays");
        if (!on) { ig_idle(60), ig_console("killall"), ig_idle(60); continue; }
        int flies = 0, after = 0;
        f32 off = 0.f, near = 1e9f, at[3];
        for (; osk_app_shot_shown() == 1 && flies < 400; flies++) ig_idle(1);
        const bool dead = ig_health(r) <= 0.f;
        for (; osk_app_shot_shown() == 2 && after < 400; after++) {
            ig_idle(1);
            OskActorState s;
            if (after < 5 || !osk_app_shot_shown() || !osk_actors_get_loaded(r, &s)) continue;
            for (int i = 0; i < 3; i++) at[i] = ig_frame()->view.cam_pos[i] - s.pos[i];
            const f32 d = std::sqrt(at[0] * at[0] + at[1] * at[1] + at[2] * at[2]);
            off = std::fmax(off, d), near = std::fmin(near, d);
        }
        IG_CHECK(dead && flies > 3, "%s: it flies %.2f s and kills", k.what, (double)((f32)flies * IG_DT));
        IG_CHECK(std::fabs((f32)after * IG_DT - 4.f) < 0.15f, "%s: the view stays there for %.1f s", k.what, (double)((f32)after * IG_DT));
        IG_CHECK(near > 60.f && off < 420.f, "%s: beside the dead one (%.0f to %.0f away)", k.what, (double)near, (double)off);
        ig_idle(5);
        const f32 *c = ig_frame()->view.cam_pos;
        IG_CHECK((ig_frame()->fp_count > 0) == own && ig_dist(IgV3{c[0], c[1], c[2]}, ig_player()) < 400.f, "%s: then the view is his own again", k.what);
        const IgV3 from = ig_player();
        ig_hold(0, 30, 0.f, 1.f);
        IG_CHECK(ig_dist(from, ig_player()) > 30.f, "%s: he walks again", k.what);
        ig_console("killall"), ig_idle(60);
    }
    osk_app_finish_with("-", -1);
}
