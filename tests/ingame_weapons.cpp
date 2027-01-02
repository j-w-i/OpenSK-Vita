// tests/ingame_weapons.cpp: what the hands hold and how.
//   70  a weapon in each hand: both stay in view while he walks and runs in the first person, and the left one points the way it
//       does at rest whatever he does (1HMLeftHand_1stP_WalkBlend, DW_ShieldAdjustment), in both views
#include "ingame_harness.h"

extern "C" {
#include "anim/anim.h"
#include "game/player_body.h"
}

namespace {
constexpr IgV3 AT = {4000.f, -20000.f, -5170.f};
constexpr u32 SWORD = 0x12EB7, AXE = 0x13790, DAGGER = 0x1397E, MACE = 0x13982;

// A bone in another one's axes.
bool beside(const char *bone, const char *of, f32 at[3], f32 way[9]) {
    f32 b[12], o[12];
    if (!osk_body_node_xform(osk_anim_name_hash(bone), b) || !osk_body_node_xform(osk_anim_name_hash(of), o)) return false;
    for (int r = 0; r < 3; r++) {
        at[r] = 0.f;
        for (int k = 0; k < 3; k++) at[r] += o[k * 4 + r] * (b[k * 4 + 3] - o[k * 4 + 3]);
        for (int c = 0; c < 3; c++) {
            way[r * 3 + c] = 0.f;
            for (int k = 0; k < 3; k++) way[r * 3 + c] += o[k * 4 + r] * b[k * 4 + c];
        }
    }
    return true;
}
f32 turned(const f32 a[9], const f32 b[9]) { // degrees between two bases
    f32 tr = 0.f, n = 0.f;
    for (int i = 0; i < 9; i++) tr += a[i] * b[i], n += a[i] * a[i];
    return std::acos(std::fmax(-1.f, std::fmin(1.f, (tr * 3.f / std::fmax(n, 1e-6f) - 1.f) * 0.5f))) * 57.29578f;
}
bool own_eyes() { // (only that body has the camera's bone)
    f32 m[12];
    return osk_body_node_xform(osk_anim_name_hash("Camera1st [Cam1]"), m) != 0;
}
void view(bool first) {
    for (int i = 0; i < 4 && own_eyes() != first; i++) ig_press(OSK_BTN_LEFT, 20);
}
struct Seen { f32 sunk_r = 0.f, sunk_l = 0.f, turn = 0.f; };
// The worst of it over some frames: how far each hand sinks below where it is at rest, and how the left blade turns in its hand.
Seen watch(OskInput in, int frames, int skip, const f32 rest_r[3], const f32 rest_l[3], const f32 held[9]) {
    Seen s;
    for (int i = 0; i < frames; i++) {
        ig_step(in), in.pressed = 0;
        f32 p[3], w[9];
        if (i < skip) continue;
        if (beside("NPC R Hand [RHnd]", "Camera1st [Cam1]", p, w)) s.sunk_r = std::fmax(s.sunk_r, std::hypot(p[0] - rest_r[0], std::hypot(p[1] - rest_r[1], p[2] - rest_r[2])));
        if (beside("NPC L Hand [LHnd]", "Camera1st [Cam1]", p, w)) s.sunk_l = std::fmax(s.sunk_l, std::hypot(p[0] - rest_l[0], std::hypot(p[1] - rest_l[1], p[2] - rest_l[2])));
        if (beside("SHIELD", "NPC L Hand [LHnd]", p, w)) s.turn = std::fmax(s.turn, turned(held, w));
    }
    return s;
}
} // namespace

void ig_two_weapons(const std::string &data) { // 70
    if (!ig_boot(data, IG_TAMRIEL, AT, 0.f, 13.f)) { IG_CHECK(false, "the game starts in the hills"); return; }
    ig_until(900, ig_arrived), ig_idle(60);
    ig_console("tgm"), ig_console("killall"), ig_console("tai"), ig_read_boxes(true);
    OskInventory *inv = osk_inv_player();
    for (u32 f : {SWORD, AXE, DAGGER, MACE}) osk_inv_add(inv, f, 2, 0);
    const struct { u32 right, left; const char *what; } pairs[] = {
        {SWORD, AXE, "sword and axe"}, {SWORD, SWORD, "two swords"}, {DAGGER, DAGGER, "two daggers"}, {MACE, SWORD, "mace and sword"}, {0, DAGGER, "a dagger in the left hand alone"}};
    for (int first = 1; first >= 0; first--) {
        for (const auto &p : pairs) {
            ig_lower(), osk_inv_empty_hands();
            if (p.right) osk_inv_equip_hand(p.right, 0, 1);
            osk_inv_equip_hand(p.left, 1, 1);
            ig_stand(AT, 1.571f), ig_idle(10);
            for (int i = 0; i < 3 && !osk_app_combat_info()->weapon_drawn; i++) ig_press(OSK_BTN_SQUARE, 60);
            view(first != 0), ig_idle(60);
            f32 r[3], l[3], held[9], w[9];
            if (!beside("SHIELD", "NPC L Hand [LHnd]", r, held) || (first && (!beside("NPC R Hand [RHnd]", "Camera1st [Cam1]", r, w) || !beside("NPC L Hand [LHnd]", "Camera1st [Cam1]", l, w)))) {
                IG_CHECK(false, "%s: the hands are up", p.what);
                continue;
            }
            const char *eyes = first ? "first person" : "third person";
            OskInput walk{}, run{}, jump{}, blow{};
            walk.ly = 0.45f, run.ly = 1.f, jump.buttons = jump.pressed = OSK_BTN_TRIANGLE, blow.buttons = blow.pressed = OSK_BTN_R;
            const Seen a = watch(walk, 90, 30, r, l, held), b = (ig_stand(AT, 1.571f), watch(run, 90, 30, r, l, held));
            ig_stand(AT, 1.571f), ig_idle(40);
            const f32 z = ig_player().z;
            f32 top = 0.f;
            Seen c;
            for (int i = 0; i < 40; i++) {
                const Seen s = watch(i < 2 ? jump : OskInput{}, 1, 0, r, l, held);
                c.turn = std::fmax(c.turn, s.turn), top = std::fmax(top, ig_player().z - z);
            }
            ig_idle(40);
            Seen d;
            for (int i = 0; i < 40; i++) d.turn = std::fmax(d.turn, watch(i < 2 ? blow : OskInput{}, 1, 0, r, l, held).turn);
            ig_idle(60);
            // (the original's 1HM_1stP_Walk and _Run hold the sword within 4 units of 1HM_Idle; 1HMLeftHand_1stP_Walk drops it by 35)
            if (first) IG_CHECK(a.sunk_r < 8.f && a.sunk_l < 8.f && b.sunk_r < 8.f && b.sunk_l < 8.f, "%s, %s: the hands stay up, %.1f and %.1f units off walking, %.1f and %.1f running",
                                p.what, eyes, (double)a.sunk_r, (double)a.sunk_l, (double)b.sunk_r, (double)b.sunk_l);
            IG_CHECK(top > 20.f && a.turn < 3.f && b.turn < 3.f && c.turn < 3.f && d.turn < 3.f, "%s, %s: the left one turns in its hand by %.0f degrees walking, %.0f running, %.0f jumping (%.0f high), %.0f at a blow",
                     p.what, eyes, (double)a.turn, (double)b.turn, (double)c.turn, (double)top, (double)d.turn);
        }
    }
}
