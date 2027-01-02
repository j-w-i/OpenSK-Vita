// tests/ingame_weapons.cpp: what the hands hold and how.
//   70  a weapon in each hand: both stay in view while he walks and runs in the first person, and the left one points the way it
//       does at rest whatever he does (1HMLeftHand_1stP_WalkBlend, DW_ShieldAdjustment), in both views
//   71  when the attack and block buttons count (AttackBlockHandler, 1HM_AttackBehavior): the press strikes, held on it is a power
//       attack that cuts into the swing, and a block comes as the swing lets go
//   72  what is worn on the arms is there in first person too: every glove, sleeve and robe, on every race and sex
#include "ingame_harness.h"

#include <algorithm>

extern "C" {
#include "anim/anim.h"
#include "asset/pak.h"
#include "game/player_body.h"
#include "game/rec_lookup.h"
#include "osk/actors.h"
#include "osk/mesh.h"
#include "osk/records.h"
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

namespace {
// What he does, frame by frame, for a row of presses: {frame, buttons from then on}.
struct Did { int attack = -1, power = -1, block = -1, blows = 0; };
Did play(std::initializer_list<std::pair<int, u32>> row, int frames) {
    Did d;
    OskInput in{};
    u32 was = osk_app_combat_info()->action;
    for (int i = 0; i < frames; i++) {
        in.pressed = 0;
        for (const auto &r : row)
            if (r.first == i) in.pressed = r.second & ~in.buttons, in.buttons = r.second;
        ig_step(in);
        const u32 a = osk_app_combat_info()->action;
        if (a != was) {
            d.blows += a == OSK_BODY_ACT_ATTACK_R || a == OSK_BODY_ACT_ATTACK_L || a == OSK_BODY_ACT_POWER;
            if (d.attack < 0 && (a == OSK_BODY_ACT_ATTACK_R || a == OSK_BODY_ACT_ATTACK_L)) d.attack = i;
            if (d.power < 0 && a == OSK_BODY_ACT_POWER) d.power = i;
            if (d.block < 0 && a == OSK_BODY_ACT_BLOCK) d.block = i;
        }
        was = a;
    }
    ig_idle(150);
    ig_console("player.restoreav stamina 1000");
    return d;
}
} // namespace

void ig_attack_buttons(const std::string &data) { // 71
    if (!ig_boot(data, IG_TAMRIEL, AT, 0.f, 13.f)) { IG_CHECK(false, "the game starts in the hills"); return; }
    ig_until(900, ig_arrived), ig_idle(60);
    ig_console("tgm"), ig_console("killall"), ig_console("tai"), ig_read_boxes(true);
    OskInventory *inv = osk_inv_player();
    constexpr u32 SHIELD = 0x12EB6, GREATSWORD = 0x1359D, WARHAMMER = 0x13981;
    for (u32 f : {SWORD, DAGGER, SHIELD, GREATSWORD, WARHAMMER}) osk_inv_add(inv, f, 2, 0);
    // opens: when the swing lets the next thing follow, in frames of 1/30 s: AttackWinStart of its clip at the weapon's speed
    const struct { u32 right, left; int opens; const char *what; } kinds[] = {{SWORD, SHIELD, 26, "sword and shield"}, {DAGGER, 0, 20, "a dagger"}, {GREATSWORD, 0, 22, "a greatsword"},
        {WARHAMMER, 0, 38, "a warhammer"}, {SWORD, SWORD, 26, "two swords"}, {0, 0, 21, "fists"}};
    for (const auto &k : kinds) {
        ig_lower(), osk_inv_empty_hands();
        if (k.right) osk_inv_equip_hand(k.right, 0, 1);
        if (k.left == SHIELD) osk_inv_equip(k.left, 1);
        else if (k.left) osk_inv_equip_hand(k.left, 1, 1);
        ig_stand(AT, 1.571f), ig_idle(10);
        for (int i = 0; i < 3 && !osk_app_combat_info()->weapon_drawn; i++) ig_press(OSK_BTN_SQUARE, 60);
        ig_idle(60);
        const bool each = k.left == SWORD || !k.right; // (a button for each hand: no block)
        const int late = each ? 2 : 0;                 // (... which waits 0.05 s for the other button)
        const Did held = play({{0, OSK_BTN_R}, {20, 0}}, 30);
        IG_CHECK(held.attack >= 0 && held.attack <= late && held.power >= 9 && held.power <= 11, "%s, held: the swing begins after %d frames, the power attack takes over after %d", k.what, held.attack, held.power);
        // tapped twice early, then held: a swing, and the power attack out of it, not after it
        const Did then = play({{0, OSK_BTN_R}, {3, 0}, {5, OSK_BTN_R}, {25, 0}}, 35);
        IG_CHECK(then.attack <= late && then.power >= 14 && then.power <= 16 && then.blows == 2, "%s, a tap and then held from frame 5 on: a power attack at %d, %d blows in all", k.what, then.power, then.blows);
        if (each) continue;
        const Did guard = play({{0, OSK_BTN_R}, {3, 0}, {8, OSK_BTN_L}}, 75);
        IG_CHECK(abs(guard.block - k.opens) <= 2 && guard.blows == 1, "%s, a tap and then the block: it is up at frame %d (the swing lets go at %d), %d blows", k.what, guard.block, k.opens, guard.blows);
        const Did mash = play({{0, OSK_BTN_R}, {3, 0}, {k.opens - 6, OSK_BTN_R}, {k.opens - 4, 0}, {k.opens - 2, OSK_BTN_L}}, 75);
        IG_CHECK(abs(mash.block - k.opens) <= 2 && mash.blows == 1, "%s, two taps and then the block: it is up at frame %d, %d blows", k.what, mash.block, mash.blows);
    }
}

namespace {
// The mesh there is of a file, 0 none, and whether bones carry it.
u64 worn_mesh(const char *path, bool *skinned) {
    const u64 k = osk_path_key(path);
    OskPak *pak = nullptr;
    const OskPakEntry *e = osk_assets_find(k, &pak);
    OskMeshHeader h{};
    *skinned = e && osk_pak_read_sync(pak, e, 0, &h, sizeof h) == (s64)sizeof h && h.vertex_format == OSK_VF_SKINNED;
    return e ? k : 0;
}
} // namespace

void ig_arms(const std::string &data) { // 72
    if (!ig_boot(data, IG_TAMRIEL, AT, 0.f, 13.f)) { IG_CHECK(false, "the game starts in the hills"); return; }
    ig_until(900, ig_arrived), ig_idle(60);
    ig_console("tgm"), ig_console("killall"), ig_console("tai"), ig_read_boxes(true);
    constexpr u32 BODY = 0x4, HANDS = 0x8, FOREARMS = 0x10, RING = 0x40; // (of the slots first person shows)
    static const u32 races[] = {0x13740, 0x13741, 0x13742, 0x13743, 0x13744, 0x13745, 0x13746, 0x13747, 0x13748, 0x13749,
                                0x8883A, 0x8883C, 0x8883D, 0x88840, 0x88844, 0x88845, 0x88846, 0x88884, 0xA82B9, 0x88794};
    OskRecLookup armo, arma;
    if (!osk_rec_lookup_open(&armo, OSK_FOURCC('A', 'R', 'M', 'O')) || !osk_rec_lookup_open(&arma, OSK_FOURCC('A', 'R', 'M', 'A'))) { IG_CHECK(false, "the armour tables are there"); return; }
    // every piece there is, on everyone one can play: what the others see on his arms he sees too
    u32 pieces = 0, seen = 0, lost = 0, hats = 0;
    std::vector<u32> gloves, sleeves;
    for (u32 i = 0; i < armo.hdr.count; i++) {
        OskRecArmo row;
        const u32 form = armo.keys[i];
        if (!osk_rec_lookup_row_at(&armo, i, &row, sizeof row) || row.flags & OSK_RARMO_NOT_PLAYABLE || form == 0xD64 || (form & 0xFFFFFFu) == 0x3CF35) continue; // (what there is to put on: not SkinNaked, DLC2DummyHelmet)
        u32 ad[24];
        const u32 n = osk_rec_lookup_list(&armo, row.addons, 1, ad, 24);
        bool counted = false;
        for (u32 race : races)
            for (int female = 0; female < 2; female++) {
                u32 want = 0;
                for (u32 k = 0; k < n; k++) {
                    OskRecArma a;
                    u32 more[64];
                    if (!osk_rec_lookup_row(&arma, ad[k], &a, sizeof a) || !(a.biped_flags & (BODY | HANDS | FOREARMS | RING))) continue;
                    bool his = a.race == race;
                    const u32 m = osk_rec_lookup_list(&arma, a.races, 1, more, 64);
                    for (u32 r = 0; r < m; r++) his = his || more[r] == race;
                    const u64 third = a.model_key[female && a.model[1] ? 1 : 0];
                    want += his && third && osk_assets_find(third, nullptr);
                }
                char path[8][OSK_ITEM_PATH];
                u32 slots = 0, got = 0;
                const u32 p = osk_items_armor_paths(form, race, female, 1, path, 8, &slots);
                for (u32 k = 0; k < p; k++) {
                    bool bones;
                    got += worn_mesh(path[k], &bones) != 0 && bones;
                }
                if (!want) { hats += p != 0 && !(row.biped_flags & 0x8000025Cu); continue; }
                counted = true, seen++;
                if (got >= want) continue;
                if (lost++ < 12) {
                    OskItemInfo it;
                    osk_items_get(form, &it);
                    ig_note("%08x %s, race %x %s: %u of %u (%s)", form, it.name, race, female ? "F" : "M", got, want, p ? path[0] : "nothing");
                }
            }
        pieces += counted;
        if (counted && row.biped_flags & HANDS) gloves.push_back(form);
        else if (counted && row.biped_flags & BODY) sleeves.push_back(form);
    }
    IG_CHECK(pieces > 300 && gloves.size() > 60 && !lost && !hats, "%u pieces for body, arms and hands, %u pairs of gloves, on every race and sex (%u): %u are not there in first person, %u helmets and boots are", pieces,
             (u32)gloves.size(), seen, lost, hats);
    // put on, one after another: drawn on the arms, and not the bare hands or arms
    OskInventory *inv = osk_inv_player();
    OskInvEquipStats es;
    osk_inv_equip_stats(&es);
    for (u32 i = 0; i < es.worn_count; i++) osk_inv_equip(es.worn[i], 0);
    osk_inv_add(inv, SWORD, 1, 0), osk_inv_equip_hand(SWORD, 0, 1);
    for (int i = 0; i < 3 && !osk_app_combat_info()->weapon_drawn; i++) ig_press(OSK_BTN_SQUARE, 60);
    view(true), ig_idle(30);
    const auto drawn = [](u64 key) {
        const OskResMesh m = osk_res_mesh_acquire(key, 1.f);
        const OskGpuMesh g = osk_res_mesh_gpu(m);
        bool is = false;
        const OskDrawList &d = ig_frame()->draws;
        for (u32 i = 0; g && i < d.count; i++) is = is || d.items[i].mesh == g;
        osk_res_release(m);
        return is;
    };
    const u64 hands = osk_path_key("meshes/actors/character/character assets/1stpersonmalehands_1.nif"), body = osk_path_key("meshes/actors/character/character assets/1stpersonmalebody_1.nif");
    IG_CHECK(drawn(hands) && drawn(body), "bare hands and arms with nothing on");
    sleeves.resize(std::min<size_t>(sleeves.size(), 60));
    std::set<u64> tried;
    for (int part = 0; part < 2; part++) {
        u32 worn = 0, missed = 0;
        for (u32 form : part ? sleeves : gloves) {
            char path[1][OSK_ITEM_PATH];
            if (!osk_items_armor_paths(form, 0x13746, 0, 0, path, 1, nullptr) || !tried.insert(osk_path_key(path[0])).second) continue; // (one of each look)
            if (!osk_items_armor_paths(form, 0x13746, 0, 1, path, 1, nullptr)) path[0][0] = 0;
            osk_inv_add(inv, form, 1, 0), osk_inv_equip(form, 1);
            const u64 key = osk_path_key(path[0]), bare = part ? body : hands;
            const bool on = ig_until(90, [&] { return drawn(key) && !drawn(bare); });
            worn++;
            if (!on && missed++ < 12) ig_note("%08x is not on his %s: %s", form, part ? "arms" : "hands", path[0]);
            osk_inv_equip(form, 0);
        }
        IG_CHECK(worn > 20 && !missed, "%u kinds of %s put on, %u of them not seen in first person", worn, part ? "armour and robes" : "gloves", missed);
    }
    osk_rec_lookup_close(&armo), osk_rec_lookup_close(&arma);
}
