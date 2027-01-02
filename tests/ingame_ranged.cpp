// Scenario 13: bows and staffs in the player's hands, in the first and the third person.
//   - an arrow drawn and loosed hurts a bandit 500 units off, and one so near that the arrow's point is past it
//   - it takes one arrow; letting the string down (SQUARE while drawn) takes none
//   - an arrow shot into the ground stands there and is taken back
//   - the quiver on the back has every arrow apart, so that they can go one by one
//   - after the last one the bow is not drawn
//   - bound weapons are seen: the bow by its material animation, sword and axe by their enchantment's model
//   - a spell in a staff's hand sends the staff away, a staff the spell, and the other hand keeps what it has
//   - a staff in the right hand and one in the left cast their enchantment from their own charge; an empty one does nothing
//   - a scroll casts from either hand, is used up by it and takes no magicka
//   - a spell or scroll for both hands fills both, and one button casts it
//   - a blade in the left hand beside a staff strikes
//   - how fast the player goes with the hands free, blocking, with the bow drawn and slowed by a drink (MOVT, SpeedMult), and
//     how much slower a bandit comes on that an Ice Spike has struck
#include "ingame_harness.h"

#include <algorithm>

extern "C" {
#include "app/arrows.h"
#include "asset/pak.h"
#include "game/player_body.h"
#include "osk/mesh.h"
#include "osk/skin.h"
}

static const u32 BANDIT = 0x0001BCD8u; // EncBandit01Melee1HNordM
static const u32 BOW = 0x00013985u, ARROW = 0x0001397Du;
static const u32 STAFF = 0x0004DEE1u;  // StaffFrostbite
static const u32 SWORD = 0x00012EB7u;

static bool drawn() { return osk_app_combat_info() && osk_app_combat_info()->weapon_drawn; }
static void ready(bool up) {
    for (int i = 0; i < 3 && drawn() != up; i++) ig_press(OSK_BTN_SQUARE, 60);
}
static void heal() { ig_console("player.restoreav health 1000"); }

// A bandit `dist` away on open ground. 0 when none came up.
static u32 target(f32 hd, f32 dist, f32 health = 2000.f) {
    const IgV3 me = ig_player();
    const f32 p[3] = {me.x + dist * std::sin(hd), me.y + dist * std::cos(hd), me.z + 20.f};
    const u32 ref = osk_quest_spawn(ig_qs(), BANDIT, p, hd + 3.14159f, 0);
    const bool up = ig_until(600, [&] { OskActorState s; return osk_actors_get_loaded(ref, &s) && osk_combatant_get(ref); });
    if (!up) return 0;
    if (OskCombatant *c = osk_combatant_get(ref)) c->av.base[OSK_AV_HEALTH] = c->av.cur[OSK_AV_HEALTH] = health;
    return ref;
}
static IgV3 chest(u32 ref) {
    OskActorState s;
    if (!osk_actors_get_loaded(ref, &s)) return ig_player();
    return {s.pos[0], s.pos[1], s.pos[2] + 0.55f * (s.cap_height > 0.f ? s.cap_height : 100.f)};
}
static void aim_at(u32 ref, int frames) { ig_aim(chest(ref), frames); }
static void out_of_the_way(u32 ref) {
    if (OskCombatant *c = osk_combatant_get(ref)) c->flags |= OSK_CBT_F_DEAD, c->av.cur[OSK_AV_HEALTH] = 0.f;
    osk_actors_command(ref, OSK_ACTOR_CMD_DIE);
    ig_idle(5);
}
static void alone(IgV3 at) { // nobody else near
    for (const OskActorState &o : ig_actors())
        if (o.ref_id != 0x14u && !o.dead && ig_dist({o.pos[0], o.pos[1], o.pos[2]}, at) < 8000.f) out_of_the_way(o.ref_id);
}
// Holds `button` for `frames` with the crosshair kept on `ref`, then lets go.
static void hold_at(u32 ref, u32 button, int frames) {
    heal();
    aim_at(ref, 10);
    OskInput in{};
    in.buttons = in.pressed = button;
    for (int f = 0; f < frames; f++) ig_step_at(chest(ref), in), in.pressed = 0;
    ig_step(OskInput{});
}

// The fastest he went (units a second) in the last frames of a run straight on from `at`.
static f32 pace(IgV3 at, f32 hd, u32 button) {
    ig_stand(at, hd);
    ig_idle(15);
    OskInput in{};
    in.buttons = in.pressed = button;
    if (button) for (int i = 0; i < 30; i++) ig_step(in), in.pressed = 0;
    in.ly = 1.f;
    f32 top = 0.f;
    for (int i = 0; i < 36; i++) {
        const IgV3 a = ig_player();
        ig_step(in);
        const IgV3 b = ig_player();
        if (i >= 20) top = std::fmax(top, std::hypot(b.x - a.x, b.y - a.y) / IG_DT);
    }
    ig_step(OskInput{});
    ig_idle(20);
    return top;
}
static f32 burden(bool out) { // what he wears and holds: fMoveEncumEffect 0.3 with a weapon out, else 0.15, of 115
    OskInvEquipStats e;
    osk_inv_equip_stats(&e);
    return 1.f - (out ? 0.3f : 0.15f) * std::fmin(e.equip_weight, 115.f) / 115.f;
}
static f32 comes_on(u32 ref) {
    f32 top = 0.f;
    for (int i = 0; i < 12; i++) {
        OskActorState a, b;
        const bool ok = osk_actors_get_loaded(ref, &a);
        ig_step(OskInput{});
        if (ok && osk_actors_get_loaded(ref, &b) && a.combat != 3 && b.combat != 3) top = // (a blow carries it on at its own pace)
            std::fmax(top, std::hypot(b.pos[0] - a.pos[0], b.pos[1] - a.pos[1]) / IG_DT);
    }
    return top;
}
static s32 sap_resist() { // what of him resists its slowing: the frost's in Skyrim.esm, nothing in Dawnguard.esm
    OskRecMgef m;
    return ui_row("MGEF", 0xE3CBA, &m, sizeof m) ? (s32)m.resist_av : 43;
}
static void paces(IgV3 at, f32 hd) {
    const auto goes = [&](const char *how, f32 v, f32 want) { IG_CHECK(std::fabs(v - want) < 0.03f * want + 2.f, "%s: %.0f units a second (%.0f)", how, (double)v, (double)want); };
    ig_arm(IG_SWORD);
    osk_inv_equip_hand(SWORD, 1, 0);
    osk_inv_equip_hand(STAFF, 1, 0);
    ig_idle(10);
    f32 v = pace(at, hd, OSK_BTN_L);
    goes("behind a raised blade", v, 81.f * burden(true));
    ig_arm(IG_BOW);
    v = pace(at, hd, OSK_BTN_R);
    goes("with the bow drawn", v, 135.f * burden(true));
    ig_lower();
    ig_idle(30);
    v = pace(at, hd, 0);
    goes("with the hands free", v, 370.f * burden(false));
    const u32 SAP = 0x000AED90u, SPIKE = 0x0002B96Cu; // Sleeping Tree Sap: SpeedMult -25 for 45 s, less what resists it; Ice Spike: -50 for 3 s
    osk_inv_add(osk_inv_player(), SAP, 1, 0);
    IG_CHECK(osk_inv_use(SAP) == OSK_OK, "Sleeping Tree Sap is drunk");
    ig_idle(30);
    goes("after Sleeping Tree Sap", pace(at, hd, 0), 370.f * (1.f - 0.25f * app_magic_player_resists(sap_resist())) * burden(false));

    ig_stand(at, hd);
    app_magic_learn(SPIKE);
    ig_console("player.setav magicka 1000");
    ig_arm(IG_SPELL, SPIKE);
    alone(at); // (else it fights whoever passes by)
    const u32 b = target(hd, 1500.f);
    IG_CHECK(b != 0, "a bandit to slow");
    if (!b) return;
    heal();
    ig_until(600, [&] { OskActorState s; const IgV3 p = ig_player(); aim_at(b, 1); return osk_actors_get_loaded(b, &s) && s.combat == 4 && std::hypot(s.pos[0] - p.x, s.pos[1] - p.y) < 1150.f; }), ig_idle(20); // (it walks up until it has seen him)
    const f32 was = comes_on(b);
    // (a Nord's is 25: what resists the frost and the spell resists the slowing, TESV.exe 0x6e93d0)
    const f32 slow = 50.f * (1.f - app_magic_npc_resists(b, 43) / 100.f) * (1.f - app_magic_npc_resists(b, 44) / 100.f), want = (1.f - slow / 100.f) * was;
    f32 now = 0.f, by = 0.f;
    const auto back = [&] { OskActorState s; if (osk_actors_get_loaded(b, &s)) ig_stand({s.pos[0] - 1100.f * std::sin(hd), s.pos[1] - 1100.f * std::cos(hd), at.z}, hd); };
    for (int go = 0; go < 4 && std::fabs(now - want) >= 0.08f * was; go++) { // (hit close by it is at its next blow, not on its way)
        if (go) back(), ig_until(120, [&] { OskActorState s; return osk_actors_get_loaded(b, &s) && s.combat == 4 && app_magic_av_bonus(b, 30) > -1.f; });
        for (int k = 0; k < 4 && app_magic_av_bonus(b, 30) > -1.f; k++) {
            hold_at(b, OSK_BTN_R, 24);
            ig_until(20, [&] { return app_magic_av_bonus(b, 30) < -1.f; });
        }
        by = app_magic_av_bonus(b, 30), now = 0.f;
        for (int k = 0; k < 6 && app_magic_av_bonus(b, 30) < -1.f; k++) now = std::fmax(now, comes_on(b)); // (it staggers first)
    }
    IG_CHECK(slow > 0.f && std::fabs(by + slow) < 0.5f, "an Ice Spike takes %.0f off the bandit's SpeedMult (%.0f)", (double)slow, (double)by);
    IG_CHECK(was > 200.f && std::fabs(now - want) < 0.08f * was, "it comes on that much slower: %.0f -> %.0f units a second", (double)was, (double)now);
    out_of_the_way(b);
    ig_stand(at, hd);
}

// Whirlwind Sprint: what its clips move him, 1000, 1500 and 2000 units by the words said.
static void sprints(IgV3 at, f32 hd) {
    const u32 SPRINT = 0x0002F7BAu, WORD[3] = {0x0002F7BBu, 0x0002F7BCu, 0x0002F7BDu};
    ig_lower();
    for (int k = 0; k < 3; k++) {
        osk_quest_set_word_state(ig_qs(), WORD[k], 3);
        ig_arm(IG_SHOUT, SPRINT);
        ig_stand(at, hd);
        app_magic_set_voice_recovery(0.f);
        ig_idle(20);
        const u32 n = app_magic_state()->shouts;
        const IgV3 a = ig_player();
        OskInput in{};
        in.buttons = in.pressed = OSK_BTN_SQUARE;
        for (int i = 0; i < 90 && app_magic_state()->shouts == n; i++) ig_step(in), in.pressed = 0;
        ig_step(OskInput{});
        ig_until(40, [&] { return app_magic_state()->shouts > n; });
        ig_idle(40);
        const IgV3 b = ig_player();
        const f32 d = std::hypot(b.x - a.x, b.y - a.y), want = 1000.f + 500.f * k;
        IG_CHECK(std::fabs(d - want) < 0.05f * want, "%d word(s) of Whirlwind Sprint: %.0f units (%.0f)", k + 1, (double)d, (double)want);
    }
}

// An ancient frost dragon's breath: 100 points of cold a second at Adept, less the player's own resistance, and as much
// stamina. Its slow asks for anybody but the player (GetIsID Player != 1), so the player keeps the full pace.
// Which of its ways it goes is chance: not `last`, and one that did not show them all says so (0), and another comes.
static int breath(IgV3 at, f32 hd, bool last) {
    ig_lower();
    ig_stand(at, hd);
    ig_console("player.setav health 3000");
    ig_console("player.setav stamina 3000");
    heal();
    alone(at); // (it would go after them, whoever happens to be on the road there)
    const f32 p[3] = {at.x + 1200.f * std::sin(hd), at.y + 1200.f * std::cos(hd), at.z + 60.f};
    const u32 d = osk_quest_spawn(ig_qs(), 0x000F811Eu, p, hd + 3.14159f, 0); // EncDragon05Frost
    IG_CHECK(ig_until(900, [&] { OskActorState s; return osk_actors_get_loaded(d, &s) && osk_combatant_get(d); }), "a dragon comes");
    f32 lost[2] = {0.f, 0.f}, secs = 0.f, was[2] = {0.f, 0.f};
    std::vector<f32> quarter; // (the middle one of seven: another's blow in the same frame is no breath)
    f32 slow = 0.f;
    // (its breath is one of its ways: what the player loses together with stamina, and no bite's jump of 200 and more, nor a wolf's, nor its
    // storm of ice, which takes a little every frame)
    for (int i = 0; i < 30 * 180 && secs < 1.75f; i++) {
        for (int k = 0; k < 2; k++) was[k] = osk_app_combat_info()->av[k * 2];
        ig_step(OskInput{});
        const f32 dh = was[0] - osk_app_combat_info()->av[0], ds = was[1] - osk_app_combat_info()->av[2];
        slow = std::fmin(slow, app_magic_av_bonus(0, 30));
        if (dh > 5.f && dh < 60.f && ds > 10.f) quarter.push_back(dh), lost[1] += ds, secs += 0.25f;
        if (i % 60 == 0) heal();
    }
    std::sort(quarter.begin(), quarter.end());
    lost[0] = quarter.empty() ? 0.f : quarter[quarter.size() / 2] * 4.f * secs;
    if (secs < 1.f && !last) return out_of_the_way(d), 0;
    const f32 want = 100.f * (1.f - app_magic_player_resist()[OSK_MAGIC_RES_FROST] * 0.01f); // VoiceDragonFrost05
    IG_CHECK(secs >= 1.f && std::fabs(lost[0] / secs - want) < 0.1f * want, "its breath takes %.0f health a second (%.0f)", (double)(lost[0] / std::fmax(secs, 0.25f)), (double)want);
    IG_CHECK(lost[1] / std::fmax(secs, 0.25f) > 0.5f * want, "and %.0f stamina", (double)(lost[1] / std::fmax(secs, 0.25f)));
    IG_CHECK(slow == 0.f, "and does not slow the player (%.0f)", (double)slow);
    // its other shouts: the ice storm (200 points) and Unrelenting Force; and the breath burns whoever stands in it
    const u32 casts = app_magic_state()->npc_casts;
    u32 b = osk_quest_spawn(ig_qs(), BANDIT, p, hd, 0);
    f32 cold = 0.f, thrown = 0.f, other = 1e9f;
    for (int i = 0; i < 30 * 500 && (cold < 60.f || thrown < 400.f || other > 1990.f); i++) {
        const f32 h0 = osk_app_combat_info()->av[0];
        const IgV3 w0 = ig_player();
        if (i % 1200 == 1199 && other > 1990.f) { // (that one has gone after a wolf)
            const f32 q[3] = {w0.x + 200.f, w0.y, w0.z + 40.f};
            out_of_the_way(b), b = osk_quest_spawn(ig_qs(), BANDIT, q, hd, 0), other = 1e9f;
        }
        if (b && i % 1200 == 1199 && other <= 1990.f) out_of_the_way(b), b = 0; // (he has had his share: what is left is for the player)
        ig_step(OskInput{});
        const f32 dh = h0 - osk_app_combat_info()->av[0]; // (200 points over a second, less the player's resistance: a little every frame)
        if (dh > 1.f && dh < 8.f) cold += dh;
        thrown = std::fmax(thrown, 30.f * std::hypot(ig_player().x - w0.x, ig_player().y - w0.y));
        if (OskCombatant *c = osk_combatant_get(b)) {
            if (!c->regen_done || c->av.cur[0] > other) c->regen_done = 1;
            if (other > 1e8f) c->av.base[0] = c->av.cur[0] = 2000.f, other = 2000.f;
            other = std::fmin(other, c->av.cur[0]);
        }
        if (i % 60 == 0) heal();
    }
    if (!last && (cold < 60.f || thrown < 400.f || other >= 1990.f)) return out_of_the_way(b), out_of_the_way(d), 0;
    IG_CHECK(app_magic_state()->npc_casts >= casts + 2 && cold >= 60.f, "it throws its storm of ice: %.0f points of cold (%u shouts let go)", (double)cold, app_magic_state()->npc_casts - casts);
    IG_CHECK(thrown >= 400.f, "Unrelenting Force throws the player: %.0f a second", (double)thrown);
    IG_CHECK(other < 1990.f, "its shouts harm a bandit who stands by: %.0f of 2000", (double)other);
    out_of_the_way(b);
    out_of_the_way(d);
    return 1;
}

void ig_ranged(const std::string &data) {
    const IgV3 at = {23950.f, -42700.f, -31.f};
    const f32 hd = 0.6f;
    if (!ig_boot(data, IG_TAMRIEL, at, hd, 12.f)) { IG_CHECK(false, "the game starts by Riverwood"); return; }
    ig_read_boxes(true);
    ig_idle(90);
    OskInventory *inv = osk_inv_player();
    ig_console("player.setav health 3000");

    // ---- the quiver (arrows.osk): "Arrow:0", "Arrow1" ... "Arrow5" of the iron one, and what holds them
    const u64 quiver = osk_path_key("meshes/weapons/iron/ironarrow.nif") ^ OSK_QUIVER_KEY;
    IG_CHECK(osk_assets_find(quiver, nullptr) != nullptr, "the iron arrows' quiver with its arrows apart is there");
    if (osk_assets_find(quiver, nullptr)) {
        const OskResMesh q = osk_res_mesh_acquire(quiver, 1e6f);
        const OskResSubmeshInfo *subs = nullptr;
        u32 n = 0, seen = 0;
        ig_until(120, [&] { return osk_res_mesh_draw_info(q, &subs, &n, nullptr) != 0; });
        for (u32 i = 0; i < n; i++) seen |= 1u << subs[i].arrow;
        IG_CHECK(n == 7 && seen == 0x7F, "one submesh each for its six arrows and one for the rest (%u, %02x)", (unsigned)n, (unsigned)seen);
        osk_res_release(q);
    }

    // ---- bows
    osk_inv_add(inv, BOW, 1, 0);
    osk_inv_add(inv, ARROW, 20, 0);
    osk_inv_equip(BOW, 1);
    osk_inv_equip(ARROW, 1);
    app_magic_weapon_taken();
    ig_idle(10);
    ig_console("tcai"); // (a power attack of theirs would take the string out of his hand)
    for (int view = 0; view < 2; view++) {
        const char *in = view ? "third person" : "first person";
        if (view) ig_press(OSK_BTN_LEFT, 30);
        for (f32 dist : {500.f, 80.f}) {
            ig_stand(at, hd);
            const u32 b = target(hd, dist);
            IG_CHECK(b != 0, "%s: a bandit %.0f units off", in, (double)dist);
            if (!b) continue;
            ready(true);
            aim_at(b, 30);
            const s32 n = osk_inv_count(inv, ARROW);
            const f32 h0 = ig_health(b);
            hold_at(b, OSK_BTN_R, 55);
            ig_until(60, [&] { return ig_health(b) < h0 - 1.f; });
            IG_CHECK(ig_health(b) < h0 - 1.f, "%s: the arrow hurts the bandit %.0f units off (%.1f -> %.1f)", in, (double)dist, (double)h0, (double)ig_health(b));
            IG_CHECK(osk_inv_count(inv, ARROW) == n - 1, "%s: it took one arrow (%d -> %d)", in, (int)n, (int)osk_inv_count(inv, ARROW));
            ig_idle(20);
            out_of_the_way(b);
        }
        // the string let down
        ready(true);
        const s32 n = osk_inv_count(inv, ARROW);
        const u32 fly = osk_arrows_flying() + osk_arrows_stuck();
        ig_hold(OSK_BTN_R, 40);
        OskInput down{};
        down.buttons = OSK_BTN_R | OSK_BTN_SQUARE, down.pressed = OSK_BTN_SQUARE;
        ig_step(down);
        ig_idle(60);
        IG_CHECK(osk_inv_count(inv, ARROW) == n && osk_arrows_flying() + osk_arrows_stuck() <= fly,
                 "%s: the string let down keeps the arrow (%d -> %d)", in, (int)n, (int)osk_inv_count(inv, ARROW));
    }
    ig_press(OSK_BTN_LEFT, 30); // (first person again)
    ig_console("tcai");

    // an arrow in the ground, taken back
    ig_stand({at.x - 300.f * std::sin(hd), at.y - 300.f * std::cos(hd), at.z + 30.f}, hd);
    ig_idle(30);
    ready(true);
    {
        const IgV3 me = ig_player();
        const IgV3 spot = {me.x + 90.f * std::sin(hd), me.y + 90.f * std::cos(hd), me.z};
        ig_aim(spot, 60);
        const u32 s0 = osk_arrows_stuck();
        const s32 n = osk_inv_count(inv, ARROW);
        ig_hold(OSK_BTN_R, 55);
        ig_idle(30);
        IG_CHECK(osk_arrows_stuck() == s0 + 1 && osk_inv_count(inv, ARROW) == n - 1, "an arrow stands in the ground (%u -> %u)", s0, osk_arrows_stuck());
        ig_idle(20);
        ig_press(OSK_BTN_CROSS, 20);
        IG_CHECK(osk_arrows_stuck() == s0 && osk_inv_count(inv, ARROW) == n, "and is taken back (%d -> %d)", (int)n - 1, (int)osk_inv_count(inv, ARROW));
    }

    // the last one
    osk_inv_remove(inv, ARROW, osk_inv_count(inv, ARROW) - 1);
    ig_aim({at.x + 2000.f * std::sin(hd), at.y + 2000.f * std::cos(hd), at.z + 600.f}, 40);
    ig_hold(OSK_BTN_R, 55);
    ig_idle(40);
    IG_CHECK(osk_inv_count(inv, ARROW) == 0, "the last arrow is shot (%d left)", (int)osk_inv_count(inv, ARROW));
    const u32 fly = osk_arrows_flying() + osk_arrows_stuck();
    ig_hold(OSK_BTN_R, 10);
    ig_idle(40);
    IG_CHECK(osk_arrows_flying() + osk_arrows_stuck() <= fly && osk_app_combat_info()->action != OSK_BODY_ACT_BOW_DRAW &&
                 osk_app_combat_info()->action != OSK_BODY_ACT_BOW_HOLD, "without arrows the bow is not drawn and shoots nothing");

    // ---- staffs
    ready(false);
    osk_inv_add(inv, STAFF, 1, 0);
    for (int left = 0; left < 2; left++) {
        const char *hand = left ? "left" : "right";
        const u32 button = left ? OSK_BTN_L : OSK_BTN_R;
        ready(false);
        if (left) osk_inv_equip(SWORD, 1), osk_inv_equip_hand(STAFF, 1, 1);
        else osk_inv_equip(STAFF, 1);
        app_magic_weapon_taken();
        ig_idle(10);
        ig_stand(at, hd);
        const u32 b = target(hd, 350.f, 200.f);
        IG_CHECK(b != 0, "a bandit for the staff in the %s hand", hand);
        if (!b) continue;
        ready(true);
        aim_at(b, 30);
        f32 c0 = 0.f, c1 = 0.f, mx = 0.f, cost = 0.f;
        osk_inv_weapon_charge(STAFF, &c0, &mx, &cost);
        const f32 h0 = ig_health(b);
        hold_at(b, button, 90);
        ig_idle(15);
        osk_inv_weapon_charge(STAFF, &c1, nullptr, nullptr);
        IG_CHECK(ig_health(b) < h0 - 3.f, "the staff in the %s hand hurts the bandit (%.1f -> %.1f)", hand, (double)h0, (double)ig_health(b));
        IG_CHECK(c1 < c0 && mx > 0.f, "from its charge (%.0f -> %.0f of %.0f)", (double)c0, (double)c1, (double)mx);
        if (left) { // used up: it casts nothing
            osk_inv_weapon_charge_hand(STAFF, 1, c1, nullptr, nullptr, nullptr);
            const f32 h1 = ig_health(b);
            hold_at(b, button, 45);
            IG_CHECK(ig_health(b) > h1 - 1.f, "used up, it does nothing (%.1f -> %.1f)", (double)h1, (double)ig_health(b));
        }
        out_of_the_way(b);
    }

    // ---- one thing a hand
    const u32 FLAMES = 0x00012FCDu;
    ready(false);
    osk_inv_add(inv, STAFF, 1, 0);
    for (int h = 0; h < 2; h++) { // 0 left, 1 right (osk_inv_equip_hand: 0 right)
        const auto staff_in = [&](int hand) { OskInvEquipStats e; osk_inv_equip_stats(&e); return (hand ? e.weapon : e.offhand_weapon) == STAFF; };
        osk_inv_equip_hand(STAFF, 0, 1), osk_inv_equip_hand(STAFF, 1, 1);
        ig_idle(10);
        IG_CHECK(staff_in(0) && staff_in(1) && !app_magic_held(0) && !app_magic_held(1), "a staff in either hand");
        app_magic_hold(FLAMES, h, 1);
        ig_idle(10);
        IG_CHECK(!staff_in(h) && app_magic_held(h) == FLAMES && staff_in(!h) && !app_magic_held(!h), "a spell in the %s hand sends that staff away", h ? "right" : "left");
        osk_inv_equip_hand(STAFF, !h, 1);
        ig_idle(10);
        IG_CHECK(staff_in(h) && !app_magic_held(h), "a staff there sends the spell away");
    }

    const u32 DAGGER = 0x0001397Eu, GREATSWORD = 0x0001359Du;
    osk_inv_add(inv, DAGGER, 1, 0), osk_inv_add(inv, GREATSWORD, 1, 0);
    for (int h = 0; h < 2; h++) { // all inside the menus: the spell over the dagger, then the dagger again
        const auto in_hand = [&](int hand) { OskInvEquipStats e; osk_inv_equip_stats(&e); return hand ? e.weapon : e.offhand_weapon; };
        app_magic_hold(0, 0, 0), app_magic_hold(0, 1, 0);
        osk_inv_equip_hand(DAGGER, !h, 1);
        ig_idle(10);
        app_magic_hold(FLAMES, h, 1);
        IG_CHECK(!in_hand(h) && app_magic_held(h) == FLAMES, "a spell in the %s hand puts the dagger away", h ? "right" : "left");
        osk_inv_equip_hand(DAGGER, !h, 1);
        ig_idle(10);
        IG_CHECK(in_hand(h) == DAGGER && !app_magic_held(h), "the same dagger again puts the spell away");
        app_magic_hold(FLAMES, h, 1);
        ig_idle(10);
        osk_inv_equip_hand(GREATSWORD, 0, 1);
        ig_idle(10);
        IG_CHECK(in_hand(1) == GREATSWORD && !app_magic_held(0) && !app_magic_held(1), "so does a greatsword, from either hand");
    }

    // ---- bound weapons
    IG_CHECK(app_magic_enchant_art(0x00069CE7u) == osk_path_key("meshes/weapons/boundweapons/boundswordencheffects.nif") &&
                 app_magic_enchant_art(0x000C5BE2u) == osk_path_key("meshes/weapons/boundweapons/boundaxeencheffects.nif") &&
                 osk_assets_find(app_magic_enchant_art(0x00069CE7u), nullptr) && osk_assets_find(app_magic_enchant_art(0x000C5BE2u), nullptr),
             "the bound sword and battleaxe have the model of their enchantment");
    {
        OskPak *pak = nullptr;
        const OskPakEntry *e = osk_assets_find(osk_path_key("meshes/weapons/boundweapons/boundbow.nif") ^ OSK_BOW_SKIN_KEY, &pak);
        OskMeshHeader h{};
        IG_CHECK(e && osk_pak_read_sync(pak, e, 0, &h, sizeof h) == (s64)sizeof h && (h.flags & OSK_MESH_F_MATANIM) && h.reserved[1],
                 "the bending bound bow has the animation it is seen by");
    }

    { // ---- something else in a hand that is up: it is taken out, the other hand left alone
        ready(true);
        const auto taken = [&](const char *what, f32 lasts) { // seconds the hands are busy with it
            int n = 0;
            ig_idle(2);
            while (osk_app_combat_info()->action == OSK_BODY_ACT_EQUIP && n < 200) ig_idle(1), n++;
            IG_CHECK(fabsf((f32)n / 30.f - lasts) < 0.12f && drawn(), "%s is taken out in %.2f s (%.2f)", what, (double)lasts, (double)n / 30.0);
        };
        osk_inv_hands_forget(); // (or the spell from before comes back by itself: scenario 73)
        osk_inv_equip_hand(SWORD, 0, 1), taken("a sword", 1.43f);
        osk_inv_equip_hand(DAGGER, 0, 1), taken("a dagger", 1.03f);
        app_magic_hold(FLAMES, 0, 1), taken("a spell beside it", 0.5f);
        osk_inv_equip_hand(GREATSWORD, 0, 1), taken("a greatsword", 1.41f);
        osk_inv_hands_forget();
        osk_inv_equip_hand(GREATSWORD, 0, 0), osk_inv_equip_hand(SWORD, 0, 1), taken("the sword again", 1.43f);
        app_magic_hold(FLAMES, 0, 1), taken("the spell again", 0.5f);
        app_magic_hold(FLAMES, 0, 0), taken("nothing", 0.f);
    }

    // ---- a blade in the left hand beside a staff
    ready(false);
    osk_inv_add(inv, SWORD, 2, 0);
    osk_inv_equip(STAFF, 1);
    osk_inv_equip_hand(SWORD, 1, 1);
    app_magic_weapon_taken();
    ig_idle(10);
    ig_stand(at, hd);
    if (const u32 b = target(hd, 90.f)) {
        ready(true);
        aim_at(b, 30);
        const f32 h0 = ig_health(b);
        for (int k = 0; k < 4 && ig_health(b) > h0 - 1.f; k++) hold_at(b, OSK_BTN_L, 3), ig_idle(30);
        IG_CHECK(ig_health(b) < h0 - 1.f, "the sword in the left hand beside a staff strikes (%.1f -> %.1f)", (double)h0, (double)ig_health(b));
        out_of_the_way(b);
    } else IG_CHECK(false, "a bandit for the sword in the left hand");
    paces(at, hd);
    sprints(at, hd);
    for (int k = 0; k < 3 && !breath(at, hd, k == 2); k++) {}

    // ---- scrolls: each cast takes one and no magicka; the hand keeps the next one, after the last it is empty
    ig_lower();
    ig_stand(at, hd);
    const u32 BOLT = 0x00096598u, OAK = 0x0009659Cu; // Scroll of Firebolt, Scroll of Oakflesh
    for (int left = 0; left < 2; left++) {
        const char *hand = left ? "left" : "right";
        const u32 button = left ? OSK_BTN_L : OSK_BTN_R;
        const auto held = [&] { OskInvEquipStats e; osk_inv_equip_stats(&e); return left ? e.offhand_scroll : e.scroll; };
        ready(false);
        osk_inv_equip_hand(STAFF, 0, 0), osk_inv_equip_hand(STAFF, 1, 0);
        osk_inv_add(inv, BOLT, 2, 0);
        app_magic_hold(FLAMES, left ? 0 : 1, 1);
        osk_inv_equip_hand(BOLT, left, 1);
        ig_idle(10);
        IG_CHECK(held() == BOLT && !app_magic_held(left ? 0 : 1), "a scroll in the %s hand sends the spell away", hand);
        ig_stand(at, hd);
        const u32 b = target(hd, 350.f, 500.f);
        IG_CHECK(b != 0, "a bandit for the scroll in the %s hand", hand);
        if (!b) continue;
        ig_console("tai"); // (he runs off to fight somebody else)
        ready(true);
        aim_at(b, 30);
        for (int k = 1; k >= 0; k--) {
            ig_console("player.restoreav magicka 1000");
            ig_idle(5);
            const f32 h0 = ig_health(b), m0 = osk_app_combat_info()->av[1];
            hold_at(b, button, 45);
            IG_CHECK(ig_until(60, [&] { return osk_inv_count(inv, BOLT) == k; }), "a cast takes one scroll: %d left", (int)osk_inv_count(inv, BOLT));
            IG_CHECK(ig_until(90, [&] { return ig_health(b) < h0 - 5.f; }), "the firebolt from the %s hand hurts the bandit (%.0f -> %.0f)", hand, (double)h0, (double)ig_health(b));
            IG_CHECK(osk_app_combat_info()->av[1] > m0 - 0.5f, "it takes no magicka (%.0f -> %.0f)", (double)m0, (double)osk_app_combat_info()->av[1]);
            ig_idle(30);
            IG_CHECK(held() == (k ? BOLT : 0u), "the %s hand holds %s", hand, k ? "the next one" : "none");
            IG_CHECK(app_magic_held(left ? 0 : 1) == (k ? 0u : FLAMES), "%s", k ? "not yet its spell from before" : "but its spell from before again");
        }
        ig_console("tai");
        const f32 h1 = ig_health(b);
        ig_idle(30);
        IG_CHECK(ig_health(b) >= h1 - 1.f, "after the last one nothing is cast");
        app_magic_hold(0, left ? 0 : 1, 0);
        out_of_the_way(b);
    }
    { // the same two in both hands: the one that casts is empty then; what it does stays on the caster
        ready(false);
        osk_inv_add(inv, OAK, 2, 0);
        osk_inv_equip_hand(OAK, 0, 1), osk_inv_equip_hand(OAK, 1, 1);
        ready(true);
        ig_hold(OSK_BTN_R, 60);
        ig_idle(40);
        OskInvEquipStats e;
        osk_inv_equip_stats(&e);
        IG_CHECK(osk_inv_count(inv, OAK) == 1 && !e.scroll && e.offhand_scroll == OAK, "of two in both hands the right one is used (%d left, right %08X, left %08X)",
                 (int)osk_inv_count(inv, OAK), (unsigned)e.scroll, (unsigned)e.offhand_scroll);
        IG_CHECK(app_magic_actor_has_spell(0x14u, OAK), "Oakflesh from the scroll is on the player");
        ready(false);
        osk_inv_equip_hand(OAK, 1, 0);
        ig_console("player.dispelallspells");
    }
    { // a spell for both hands (Dragonhide): it fills both, either button charges it alone, letting go too early casts nothing
        const u32 HIDE = 0x000CDB70u, HIDES = 0x000E0CD6u;
        const auto hold_for = [&](u32 b, int n) { ig_hold(b, n), ig_step(OskInput{}), ig_idle(30); };
        ready(false);
        ig_console("player.setav magicka 3000");
        ig_console("player.restoreav magicka 3000");
        ig_console("player.addspell CDB70");
        app_magic_hold(FLAMES, 0, 1);
        app_magic_hold(HIDE, 1, 1);
        IG_CHECK(app_magic_held(0) == HIDE && app_magic_held(1) == HIDE, "a spell for both hands is in both");
        ready(true);
        ig_idle(20);
        hold_for(OSK_BTN_L, 60);
        IG_CHECK(!app_magic_actor_has_spell(0x14u, HIDE), "let go after 2 of its 3 seconds: nothing");
        const f32 m0 = osk_app_combat_info()->av[1];
        const u32 n = app_magic_state()->st.casts;
        hold_for(OSK_BTN_L, 100);
        IG_CHECK(app_magic_actor_has_spell(0x14u, HIDE) && app_magic_state()->st.casts == n + 1, "the left button alone casts it, once");
        const f32 took = m0 - osk_app_combat_info()->av[1], want = osk_magic_spell_cost(app_magic_state(), app_magic_state()->hand[0].spell, 15.f);
        IG_CHECK(took > 0.7f * want && took < 1.05f * want, "for its own cost, not a dual cast's: %.0f (%.0f)", (double)took, (double)want);
        app_magic_hold(FLAMES, 0, 1);
        IG_CHECK(app_magic_held(0) == FLAMES && !app_magic_held(1), "another spell in one hand sends it from both");
        osk_inv_add(inv, HIDES, 2, 0);
        osk_inv_equip_hand(HIDES, 0, 1);
        ig_idle(10);
        OskInvEquipStats e;
        osk_inv_equip_stats(&e);
        IG_CHECK(e.scroll == HIDES && e.offhand_scroll == HIDES && !app_magic_held(0), "its scroll is in both hands too");
        for (int k = 1; k >= 0; k--) {
            hold_for(OSK_BTN_R, 100);
            osk_inv_equip_stats(&e);
            IG_CHECK(osk_inv_count(inv, HIDES) == k && e.scroll == (k ? HIDES : 0u) && e.offhand_scroll == e.scroll, "a cast takes one: %d left", (int)osk_inv_count(inv, HIDES));
        }
        ig_idle(30);
        IG_CHECK(app_magic_held(0) == FLAMES && !app_magic_held(1), "after the last one the left hand has its spell from before again");
        ig_console("player.dispelallspells");
    }
    ig_budget("bows and staffs");
    ig_shutdown();
}
