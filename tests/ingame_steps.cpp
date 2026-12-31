// Scenario 23: steps to every side.
//   - in the third person, whichever way he goes, hands free, sword, greatsword, spell or crouched, the foot on the ground
//     stays where it was put down (the clip for that way, at the speed he goes)
#include "ingame_harness.h"

extern "C" {
#include "game/player_body.h"
}

namespace {
constexpr IgV3 AT = {4000.f, -20000.f, -5170.f};
constexpr int WALK_AND_RUN = 2;
const char *const kWay[8] = {"forward", "forward right", "right", "back right", "back", "back left", "left", "forward left"};

// How fast the foot that is down slides, of how fast he goes; and how fast that is.
f32 slide(int way, f32 push, f32 *pace) {
    OskInput in{};
    const f32 a = (f32)way * 0.785398f;
    ig_stand(AT, 1.571f - a), ig_idle(20); // (over the same ground each time)
    in.lx = push * std::sin(a), in.ly = push * std::cos(a);
    for (int i = 0; i < 60; i++) ig_step(in);
    f32 l0[3], r0[3], l[3], r[3], sum = 0.f;
    const IgV3 from = ig_player();
    if (!osk_body_bone_pos("NPC L Foot [Lft ]", l0) || !osk_body_bone_pos("NPC R Foot [Rft ]", r0)) return 9.f;
    constexpr int N = 90;
    for (int i = 0; i < N; i++) {
        ig_step(in);
        osk_body_bone_pos("NPC L Foot [Lft ]", l), osk_body_bone_pos("NPC R Foot [Rft ]", r);
        sum += fminf(std::hypot(l[0] - l0[0], l[1] - l0[1]), std::hypot(r[0] - r0[0], r[1] - r0[1]));
        memcpy(l0, l, sizeof l), memcpy(r0, r, sizeof r);
    }
    const IgV3 to = ig_player();
    const f32 went = std::hypot(to.x - from.x, to.y - from.y);
    *pace = went / ((f32)N * IG_DT);
    return went > 1.f ? sum / went : 9.f;
}
void all_ways(const char *what) {
    for (int k = 0; k < WALK_AND_RUN; k++) {
        const f32 most = k ? 0.56f : 0.36f; // (running, both feet are in the air part of the time)
        std::string line;
        f32 worst = 0.f;
        int at = 0;
        for (int way = 0; way < 8; way++) {
            f32 pace = 0.f;
            const f32 s = slide(way, k ? 1.f : 0.45f, &pace);
            char one[64];
            snprintf(one, sizeof one, "  %s %.2f (%.0f/s)", kWay[way], (double)s, (double)pace);
            line += one;
            if (s > worst) worst = s, at = way;
        }
        ig_note("%s, %s:%s", what, k ? "run" : "walk", line.c_str());
        IG_CHECK(worst < most, "%s, %s: no foot slides (worst %s, %.2f of the way)", what, k ? "run" : "walk", kWay[at], (double)worst);
    }
}
// Issue #209: while he stands with his hands free, the right stick swings the view round him and he stays as he is, so his face is
// seen; walking off he turns to where it looks, and with a weapon out he turns with it.
f32 body_yaw() { // from his shoulders
    f32 l[3], r[3];
    if (!osk_body_bone_pos("NPC L UpperArm [LUar]", l) || !osk_body_bone_pos("NPC R UpperArm [RUar]", r)) return 0.f;
    return std::atan2(-(r[1] - l[1]), r[0] - l[0]);
}
f32 view_yaw() { const f32 *v = ig_frame()->view.view; return std::atan2(-v[8], -v[9]); }
f32 between(f32 a, f32 b) { return std::fabs(std::remainder(a - b, 6.2831853f)); }
void half_round() { // the stick held until the view looks the other way
    OskInput in{};
    in.rx = 1.f;
    const f32 from = view_yaw();
    for (int i = 0; i < 300 && between(view_yaw(), from) < 3.f; i++) ig_step(in);
    ig_idle(10);
}
void look_round() {
    ig_stand(AT, 0.f), ig_idle(60);
    const f32 was = body_yaw();
    IG_CHECK(between(was, view_yaw()) < 0.5f, "the view is behind him (%.2f, %.2f)", (double)was, (double)view_yaw());
    half_round();
    IG_CHECK(between(body_yaw(), was) < 0.35f && between(view_yaw(), was) > 2.6f, "hands free, the view looks him in the face (%.2f, %.2f)", (double)body_yaw(), (double)view_yaw());
    OskInput in{};
    in.ly = 1.f;
    const IgV3 a = ig_player();
    for (int i = 0; i < 45; i++) ig_step(in);
    const IgV3 b = ig_player();
    IG_CHECK(between(body_yaw(), view_yaw()) < 0.5f && between(std::atan2(b.x - a.x, b.y - a.y), view_yaw()) < 0.3f, "walking off he turns to where it looks (%.2f, %.2f)", (double)body_yaw(), (double)view_yaw());
}
} // namespace

void ig_steps(const std::string &data) { // 23
    if (!ig_boot(data, IG_TAMRIEL, AT, 0.f, 13.f)) { IG_CHECK(false, "the game starts in the hills"); return; }
    ig_until(900, ig_arrived), ig_idle(60);
    ig_console("tgm"), ig_console("killall"), ig_console("player.forceav stamina 5000"), ig_read_boxes(true);
    osk_app_test_view(3), ig_idle(60);
    look_round();
    all_ways("hands free");
    ig_press(OSK_BTN_DOWN, 30);
    all_ways("crouched");
    ig_press(OSK_BTN_DOWN, 30);
    ig_arm(IG_SWORD, 0x12EB7u), osk_app_test_view(3), ig_idle(60);
    half_round();
    IG_CHECK(between(body_yaw(), view_yaw()) < 0.9f, "sword in hand he turns with the view (%.2f, %.2f)", (double)body_yaw(), (double)view_yaw());
    all_ways("sword in hand");
    ig_arm(IG_SWORD, 0x1359Du), osk_app_test_view(3), ig_idle(60);
    all_ways("greatsword in hand");
    ig_arm(IG_BOW, 0x13985u), osk_app_test_view(3), ig_idle(60);
    all_ways("bow in hand");
    ig_arm(IG_SPELL, 0x12FCDu), osk_app_test_view(3), ig_idle(60);
    all_ways("spell in hand");
}
