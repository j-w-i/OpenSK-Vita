// tests/ingame_weapons.cpp: what the hands hold and how.
//   80  a weapon in each hand: both stay in view while he walks and runs in the first person, and the left one points the way it
//       does at rest whatever he does (1HMLeftHand_1stP_WalkBlend, DW_ShieldAdjustment), in both views
//   81  when the attack and block buttons count (AttackBlockHandler, 1HM_AttackBehavior): the press strikes, held on it is a power
//       attack that cuts into the swing, and a block comes as the swing lets go
//   82  what is worn on the arms is there in first person too: every glove, sleeve and robe, on every race and sex
//   83  after a bow, a greatsword or a master spell the other hand gets back what it had (engine/inventory/hands.c)
//   84  the sounds that go on until they are stopped: a spell held ready, one that streams, what flies, what burns on the ground.
//       Each is heard while it lasts, and none is left however it ends
//   85  the charge of enchanted weapons: one without an amount of its own (bound weapons, the Ebony Blade) has none and never runs
//       out, and a strike takes what the enchantment costs (TESV.exe 0x44ffd0, 0x406ef0, 0x6ecc90)
#include "ingame_harness.h"

#include <algorithm>
#include <chrono>
#include <thread>
#include <unistd.h>

extern "C" {
#include "anim/anim.h"
#include "asset/pak.h"
#include "game/favorites.h"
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

void ig_two_weapons(const std::string &data) { // 80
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

void ig_attack_buttons(const std::string &data) { // 81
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

void ig_arms(const std::string &data) { // 82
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

namespace {
struct Hands { u32 left, right; };
Hands hands_now() { // (items first: the magic gives a hand up a frame after an item has come into it)
    OskInvEquipStats e;
    osk_inv_equip_stats(&e);
    const u32 l = e.offhand_weapon ? e.offhand_weapon : e.shield ? e.shield : e.torch, r = e.weapon;
    return {l ? l : app_magic_held(OSK_APP_HAND_LEFT), r ? r : app_magic_held(OSK_APP_HAND_RIGHT)};
}
bool hands_are(u32 left, u32 right) {
    const Hands h = hands_now();
    if (h.left != left || h.right != right) ig_note("left %08x right %08x, not %08x and %08x", h.left, h.right, left, right);
    return h.left == left && h.right == right;
}
void into(u32 form, bool left, bool on = true) { // as the menus do it
    if (osk_items_kind(form)) osk_inv_equip_hand(form, left ? 1 : 0, on);
    else app_magic_hold(form, left ? OSK_APP_HAND_LEFT : OSK_APP_HAND_RIGHT, on);
    ig_idle(10);
}
} // namespace

void ig_hands_back(const std::string &data) { // 83
    if (!ig_boot(data, IG_TAMRIEL, AT, 0.f, 13.f)) { IG_CHECK(false, "the game starts in the hills"); return; }
    ig_until(900, ig_arrived), ig_idle(60);
    ig_console("tgm"), ig_console("killall"), ig_console("tai"), ig_read_boxes(true);
    OskInventory *inv = osk_inv_player();
    constexpr u32 SHIELD = 0x12EB6, GREATSWORD = 0x1359D, BOW = 0x13985, TORCH = 0x1D4EC, FLAMES = 0x12FCD, HEALING = 0x12FCC, STORM = 0x7A82B, BOUND_BOW = 0x211ED, ARROW = 0x1397D;
    for (u32 f : {SWORD, AXE, DAGGER, SHIELD, GREATSWORD, BOW, TORCH}) if (!osk_inv_count(inv, f)) osk_inv_add(inv, f, 1, 0);
    osk_inv_add(inv, ARROW, 50, 0);
    for (u32 f : {FLAMES, HEALING, STORM, BOUND_BOW}) app_magic_learn(f);
    const auto clear = [&] { osk_inv_hands_forget(), osk_inv_empty_hands(), app_magic_hold(0, OSK_APP_HAND_LEFT, 0), app_magic_hold(0, OSK_APP_HAND_RIGHT, 0), osk_inv_hands_forget(), ig_idle(10); };
    // {left, right}, something for both hands, then one of the two again: the other one comes by itself
    const struct { u32 left, right; const char *what; } had[] = {{SHIELD, SWORD, "sword and shield"}, {TORCH, SWORD, "sword and torch"}, {FLAMES, SWORD, "sword and Flames"}, {AXE, SWORD, "two weapons"},
        {HEALING, FLAMES, "two spells"}, {SHIELD, FLAMES, "Flames and shield"}};
    for (const auto &h : had) {
        int ok = 0;
        for (u32 both : {BOW, GREATSWORD, STORM}) {
            for (int first = 0; first < 2; first++) {
                clear(), into(h.right, false), into(h.left, true);
                if (!hands_are(h.left, h.right)) break;
                into(both, false);
                into(first ? h.left : h.right, first != 0);
                ok += hands_are(h.left, h.right);
            }
            // from one to another, then back; put away: both come back
            into(both, false), into(both == BOW ? GREATSWORD : BOW, false), into(h.right, false), ok += hands_are(h.left, h.right);
            into(both, false), into(both, false, false), ok += hands_are(h.left, h.right);
        }
        IG_CHECK(ok == 12, "%s, then a bow, a greatsword or a master spell: what the other hand had comes back (%d of 12)", h.what, ok);
    }
    // another weapon than before: the shield comes with it, once; a hand that was empty stays empty
    clear(), into(SWORD, false), into(SHIELD, true), into(BOW, false), into(DAGGER, false);
    IG_CHECK(hands_are(SHIELD, DAGGER), "a dagger after the bow: the shield comes back with it");
    into(SHIELD, true, false), into(SWORD, false);
    IG_CHECK(hands_are(0, SWORD), "the shield put off by himself stays off");
    into(BOW, false), into(SWORD, false);
    IG_CHECK(hands_are(0, SWORD), "sword alone, bow, sword: the left hand stays empty");
    clear(), into(SWORD, false), into(SHIELD, true), into(BOW, false), osk_inv_remove(inv, SHIELD, osk_inv_count(inv, SHIELD)), into(SWORD, false);
    IG_CHECK(hands_are(0, SWORD), "the shield was sold meanwhile: nothing comes");
    osk_inv_add(inv, SHIELD, 1, 0);
    // a dropped bow
    clear(), into(SWORD, false), into(SHIELD, true), into(BOW, false), osk_inv_remove(inv, BOW, osk_inv_count(inv, BOW)), ig_idle(10);
    IG_CHECK(hands_are(SHIELD, SWORD), "the bow is gone: sword and shield are back");
    osk_inv_add(inv, BOW, 1, 0);
    // out of the favorites menu
    clear(), into(SWORD, false), into(SHIELD, true);
    for (u32 f : {SWORD, BOW}) if (!osk_favorite(f)) osk_favorite_toggle(f);
    for (const char *name : {"Hunting Bow", "Iron Sword"}) {
        osk_ui_open(OSK_UI_FAVORITES);
        const u32 want = !strcmp(name, "Hunting Bow") ? BOW : SWORD, *list, count = osk_favorites(&list);
        int place = 0;
        while (place < (int)count && list[place] != want) place++;
        const auto at = [] { return (int)ig_movie("MenuHolder.Menu_mc.selectedIndex"); };
        bool up = ig_menu_up(OSK_UI_FAVORITES);
        for (int i = 0; up && i < 12 && at() != place; i++) ig_press(i < 6 ? OSK_BTN_DOWN : OSK_BTN_UP, 8);
        up = up && at() == place;
        IG_CHECK(up, "%s is among the favorites", name);
        ig_press(OSK_BTN_CROSS, 20), ig_menus_close(), ig_idle(10);
        if (!strcmp(name, "Hunting Bow")) IG_CHECK(hands_are(0, BOW), "the bow out of the favorites");
    }
    IG_CHECK(hands_are(SHIELD, SWORD), "the sword out of the favorites: the shield is back");
    // a brawl: bare hands for it, and the weapons back after it (EquipItem, UnequipItem of "Unarmed")
    ig_console("player.equipitem 1f4"), ig_idle(10);
    const bool bare = hands_are(0, 0);
    ig_console("player.unequipitem 1f4"), ig_idle(10);
    IG_CHECK(bare && hands_are(SHIELD, SWORD), "bare hands for a brawl, sword and shield after it");
    // Bound Bow with a shield in the other hand; put away it is over
    clear(), into(SHIELD, true), into(BOUND_BOW, false);
    for (int i = 0; i < 3 && !osk_app_combat_info()->weapon_drawn; i++) ig_press(OSK_BTN_SQUARE, 60);
    ig_console("player.restoreav magicka 1000");
    OskInput cast{};
    cast.buttons = cast.pressed = OSK_BTN_R;
    for (int i = 0; i < 90; i++) ig_step(cast), cast.pressed = 0;
    const bool bow = ig_until(120, [] { const u32 w = hands_now().right; return osk_inv_two_handed(w) != 0; });
    IG_CHECK(bow, "Bound Bow is in his hands (%08x)", hands_now().right);
    ig_idle(60), ig_lower(), ig_idle(60);
    IG_CHECK(hands_are(SHIELD, BOUND_BOW), "put away it is over: the spell and the shield are back");
    // what comes back is in the save
    clear(), into(FLAMES, true), into(SWORD, false), into(BOW, false);
    std::vector<u8> was(1 << 17);
    const u32 n = osk_inv_save(was.data(), (u32)was.size());
    osk_inv_hands_forget();
    IG_CHECK(n && osk_inv_load(was.data(), n) == OSK_OK, "the bag is saved and loaded");
    into(SWORD, false);
    IG_CHECK(hands_are(FLAMES, SWORD), "saved with the bow out: Flames come back after loading too");
}

// ---------------------------------------------------------------- 84: sounds that go on
namespace {
std::set<u32> g_place; // the records of the loops the place itself makes
std::vector<OskAudioLoop> loops_now() {
    OskAudioLoop all[64];
    const u32 n = std::min(osk_audio_loops(all, 64), 64u);
    std::vector<OskAudioLoop> r;
    for (u32 i = 0; i < n; i++)
        if (all[i].sndr && all[i].category != OSK_SCAT_MUSIC && !g_place.count(all[i].sndr)) r.push_back(all[i]);
    return r;
}
bool goes_on(u32 sndr) {
    for (const OskAudioLoop &l : loops_now()) if (l.sndr == sndr) return true;
    return false;
}
bool quiet(const char *when, int frames = 20) {
    const bool ok = ig_until(frames, [] { return loops_now().empty(); });
    for (const OskAudioLoop &l : loops_now()) ig_note("%s: %08x still sounds at %.0f %.0f %.0f", when, l.sndr, (double)l.pos[0], (double)l.pos[1], (double)l.pos[2]);
    for (const OskAudioLoop &l : loops_now()) osk_audio_stop(l.voice, 0.f); // (the next check starts from silence)
    return ok;
}
void drawn_with(u32 spell) {
    app_magic_hold(spell, OSK_APP_HAND_RIGHT, 1), ig_idle(10);
    for (int i = 0; i < 3 && !osk_app_combat_info()->weapon_drawn; i++) ig_press(OSK_BTN_SQUARE, 60);
    ig_console("player.restoreav magicka 3000"), ig_console("player.restoreav health 3000");
}
} // namespace

void ig_loops_end(const std::string &data) { // 84
    if (!ig_boot(data, IG_TAMRIEL, AT, 0.f, 13.f)) { IG_CHECK(false, "the game starts in the hills"); return; }
    ig_until(900, ig_arrived), ig_idle(60);
    ig_console("killall"), ig_console("tai"), ig_read_boxes(true);
    ig_console("player.setav magicka 3000"), ig_console("player.setav health 3000");
    app_magic_hold(0, OSK_APP_HAND_LEFT, 0), app_magic_hold(0, OSK_APP_HAND_RIGHT, 0), osk_inv_empty_hands(), ig_lower(), ig_idle(60);
    for (int i = 0; i < 120; i++) { // wind, water, a fire near by
        OskAudioLoop all[64];
        for (u32 k = 0, n = std::min(osk_audio_loops(all, 64), 64u); k < n; k++) g_place.insert(all[k].sndr);
        ig_idle(1);
    }
    constexpr u32 FIREBOLT = 0x12FD0, ICE_SPIKE = 0x2B96C, LIGHTNING = 0x2DD29, OAKFLESH = 0x5AD5C, FAMILIAR = 0x640B6, COURAGE = 0x4DEE8, HEAL_OTHER = 0x12FD2, FLAMES = 0x12FCD, FROSTBITE = 0x2B96B, SPARKS = 0x2DD2A,
                  HEALING = 0x12FCC, WARD = 0x13018, SPECTRAL = 0xAB23D, ICE_STORM = 0x45F9C, PARALYZE = 0x5AD5F, FIREBALL = 0x1C789, WALL = 0x35D7F, FIRE_RUNE = 0x5DB90;
    for (u32 f : {FIREBOLT, ICE_SPIKE, LIGHTNING, OAKFLESH, FAMILIAR, COURAGE, HEAL_OTHER, FLAMES, FROSTBITE, SPARKS, HEALING, WARD, SPECTRAL, ICE_STORM, PARALYZE, FIREBALL, WALL, FIRE_RUNE}) app_magic_learn(f);
    const OskMagic *m = app_magic_state();
    const auto state = [&] { return m->hand[1].state; };
    const auto sound_of = [&](u32 k) { return m->hand[1].spell ? m->hand[1].spell->sounds[k] : 0u; };
    const auto looping = [](u32 sndr) { const OskSoundDesc *d = sndr ? osk_audio_find_desc(sndr) : nullptr; return d && (d->flags & OSK_SDESC_LOOP); };
    // holds the button till the spell is ready (or streams) and for a while; 1: its loop is heard, 0 it is not, -1 it has none
    OskInput in{};
    const auto holds = [&](u32 spell) {
        drawn_with(spell);
        in = OskInput{}, in.buttons = in.pressed = OSK_BTN_R;
        for (int i = 0; i < 200 && state() != OSK_MAGIC_ST_READY && state() != OSK_MAGIC_ST_CASTING; i++) ig_step(in), in.pressed = 0;
        const u32 s = state() == OSK_MAGIC_ST_READY ? sound_of(OSK_MGEF_SND_READY) : state() == OSK_MAGIC_ST_CASTING ? sound_of(OSK_MGEF_SND_CAST_LOOP) : 0u;
        for (int i = 0; i < 20; i++) ig_step(in);
        if (!s) ig_note("%08x: state %d", spell, (int)state());
        return !looping(s) ? -1 : goes_on(s) ? 1 : 0;
    };
    const IgV3 sky = {AT.x + 200.f, AT.y + 3000.f, AT.z + 2500.f};
    const struct { const char *what; std::function<void()> end; } ends[] = {
        {"let go", [&] { ig_step(OskInput{}), ig_idle(150); }},
        {"the hands put away", [&] { in.buttons |= OSK_BTN_SQUARE, in.pressed = OSK_BTN_SQUARE, ig_step(in), ig_idle(60), ig_lower(), ig_idle(30); }},
        {"another spell in that hand", [&] { app_magic_hold(OAKFLESH, OSK_APP_HAND_RIGHT, 1), ig_idle(30); }},
        {"a sword in that hand", [&] { osk_inv_equip_hand(SWORD, 0, 1), ig_idle(30), osk_inv_equip_hand(SWORD, 0, 0); }},
        {"a menu, and let go in it", [&] { osk_ui_open(OSK_UI_INVENTORY), ig_idle(40), ig_menus_close(), ig_idle(150); }}};
    osk_inv_add(osk_inv_player(), SWORD, 1, 0);
    for (const auto &e : ends) {
        int heard = 0, had = 0, left = 0;
        for (u32 f : {FIREBOLT, ICE_SPIKE, LIGHTNING, FAMILIAR, COURAGE, HEAL_OTHER, FLAMES, FROSTBITE, SPARKS, HEALING, WARD}) {
            ig_aim(sky, 20);
            OskAudioStats was{}, now{};
            osk_audio_get_stats(&was);
            int h = holds(f);
            osk_audio_get_stats(&now);
            /* (the mixer runs by the clock and the test about fifty times as fast: on a busy computer the voices of the spells before are
             * not free again yet, and a sound is refused. Then once more, with a moment for it.) */
            if (h == 0 && now.rejected_plays + now.dropped_commands + now.stolen_voices != was.rejected_plays + was.dropped_commands + was.stolen_voices) {
                ig_note("%08x: refused, %u voices at work", f, now.active_voices);
                ig_step(OskInput{}), ig_idle(60), std::this_thread::sleep_for(std::chrono::milliseconds(300));
                h = holds(f);
            }
            had += h >= 0, heard += h > 0;
            if (h == 0) ig_note("%08x: nothing is heard of it while it is held (%u voices at work)", f, now.active_voices);
            e.end();
            if (!quiet(e.what)) left++, ig_note("... of %08x", f);
        }
        IG_CHECK(had >= 9 && heard == had, "%s: till then %d of %d spells were heard", e.what, heard, had);
        IG_CHECK(!left, "%s: of %d spells something went on sounding", e.what, left);
    }
    // what flies: heard as long as it does, from where it is; then it has struck, or is gone
    for (const auto &[f, what] : {std::pair<u32, const char *>{SPECTRAL, "Spectral Arrow"}, {ICE_SPIKE, "Ice Spike"}, {PARALYZE, "Paralyze"}, {ICE_STORM, "Ice Storm"}, {FIREBALL, "Fireball"}})
        for (int up = 1; up >= 0; up--) {
            ig_aim(up ? sky : IgV3{AT.x, AT.y + 260.f, AT.z - 60.f}, 30);
            std::this_thread::sleep_for(std::chrono::milliseconds(200)); // (the mixer, see above)
            holds(f);
            const u32 was = m->st.projectiles_fired;
            f32 far_ = 0.f;
            bool heard = false, loops = false;
            ig_step(OskInput{});
            for (int i = 0; i < 300; i++) {
                ig_idle(1);
                bool any = false;
                for (const OskMagicProjectile &p : m->proj) {
                    if (!p.live || !p.def) continue;
                    any = true, loops = looping(p.def->sound);
                    for (const OskAudioLoop &l : loops_now())
                        if (l.sndr == p.def->sound) heard = true, far_ = std::fmax(far_, ig_dist({l.pos[0], l.pos[1], l.pos[2]}, {p.pos[0], p.pos[1], p.pos[2]}));
                }
                if (m->st.projectiles_fired > was && !any) break;
            }
            IG_CHECK(m->st.projectiles_fired > was, "%s %s is let go", what, up ? "into the sky" : "at the ground");
            if (up) IG_CHECK(heard == loops && far_ < 150.f, "%s: %s in flight, %.0f units from it", what, heard ? "heard" : "silent", (double)far_);
            ig_until(900, [&] { for (const OskMagicHazard &z : m->hazard) if (z.live) return false; return true; }); // (what it left burns for a while)
            IG_CHECK(quiet(what), "%s %s: silent once it is gone", what, up ? "into the sky" : "at the ground");
        }
    // fire on the ground, and arrows in the air, when he goes elsewhere
    const IgV3 inn = {0.f, 0.f, 64.f};
    const auto fills = [&] {
        OskAudioStats st; // (sounds last as long as they do, the game runs faster here: first those of before have to end, or they take the voices)
        for (int i = 0; i < 100 && (osk_audio_get_stats(&st), st.active_voices > 8); i++) usleep(50000), ig_idle(1);
        const auto burns = [&] { for (const OskMagicHazard &z : m->hazard) if (z.live && looping(z.def->sound)) return true; return false; };
        for (int k = 0; k < 4 && !burns(); k++) { // (the view comes round to the ground)
            ig_aim({AT.x, AT.y + 300.f, AT.z - 20.f}, 30), holds(WALL);
            for (int i = 0; i < 60 && !burns(); i++) ig_step(in);
            ig_step(OskInput{}), ig_idle(5);
        }
        ig_aim(sky, 20), holds(SPECTRAL);
        const u32 was = m->st.projectiles_fired;
        ig_step(OskInput{}), ig_until(60, [&] { return m->st.projectiles_fired > was; }), ig_idle(2);
        return burns() && loops_now().size() >= 2;
    };
    IG_CHECK(fills(), "fire on the ground and an arrow in the air are heard (%d)", (int)loops_now().size());
    const auto back = [&] { ig_travel(IG_TAMRIEL, 0, AT, 0.f), ig_idle(60); };
    // a place's own loops are not those of its neighbour: only what was heard out here counts
    std::set<u32> ours;
    for (const OskAudioLoop &l : loops_now()) ours.insert(l.sndr);
    const auto left_over = [&] { int n = 0; for (const OskAudioLoop &l : loops_now()) n += ours.count(l.sndr) != 0; return n; };
    IG_CHECK(ig_travel(0, 0x133C6, inn, 0.f), "into an inn");
    IG_CHECK(!left_over(), "through a door: nothing of it is heard any more (%d)", left_over());
    back(), quiet("back");
    const std::vector<u8> img = ig_save();
    IG_CHECK(fills(), "again (%d)", (int)loops_now().size());
    const u32 done = ig_frame()->transitions_done;
    IG_CHECK(!img.empty() && osk_app_load_state(img.data(), (u32)img.size()) == OSK_OK && ig_settle(done), "a save is loaded meanwhile");
    IG_CHECK(!left_over(), "after loading nothing of it is heard any more (%d)", left_over());
    quiet("loaded");
    // he dies with a spell in his hand
    ig_until(600, ig_arrived), ig_idle(30);
    const int h = holds(FIREBOLT);
    ig_console("player.kill");
    for (int i = 0; i < 60; i++) ig_step(in);
    IG_CHECK(h > 0 && quiet("dead"), "he dies with a spell held: silent");
}

// ---------------------------------------------------------------- 85: charges
void ig_charges(const std::string &data) { // 85
    if (!ig_boot(data, IG_TAMRIEL, AT, 0.f, 13.f)) { IG_CHECK(false, "the game starts in the hills"); return; }
    ig_until(900, ig_arrived), ig_idle(60);
    ig_console("killall"), ig_console("tai"), ig_read_boxes(true);
    ig_console("player.setav magicka 3000"), ig_console("player.restoreav magicka 3000");
    // Bound Sword as one casts it: struck with often, it neither shows a charge nor loses its enchantment
    constexpr u32 BOUND_SWORD = 0x211EB, GEM = 0x2E504; // (a filled black soul gem)
    OskInventory *inv = osk_inv_player();
    osk_inv_empty_hands(), app_magic_learn(BOUND_SWORD);
    for (int again = 0; again < 2; again++) {
        app_magic_hold(0, OSK_APP_HAND_LEFT, 0), app_magic_hold(BOUND_SWORD, OSK_APP_HAND_RIGHT, 1), ig_idle(10);
        for (int i = 0; i < 3 && !osk_app_combat_info()->weapon_drawn; i++) ig_press(OSK_BTN_SQUARE, 60);
        ig_console("player.restoreav magicka 3000");
        ig_hold(OSK_BTN_R, 90), ig_step(OskInput{});
        u32 form = 0;
        ig_until(120, [&] { OskInvEquipStats e; osk_inv_equip_stats(&e); return (form = e.weapon) != 0; });
        IG_CHECK(form != 0, "a bound sword is in his hand (%08x)", form);
        if (!form) return;
        f32 cur = 0.f, mx = 0.f;
        IG_CHECK(!osk_inv_weapon_charge(form, &cur, &mx, nullptr), "%s: no charge is shown of it (%.0f of %.0f)", again ? "cast again" : "a bound sword", (double)cur, (double)mx);
        int works = 0, dry = 0;
        for (int i = 0; i < 60; i++) { OskWeaponStrikeResult r; osk_inv_weapon_strike_hand(form, 0, &r), works += r.triggered_ench, dry += r.depleted; }
        IG_CHECK(works == 60 && !dry, "60 strikes: its enchantment works at %d, %d say that it is empty", works, dry);
        osk_inv_add(inv, GEM, 1, 0);
        IG_CHECK(osk_inv_weapon_recharge(form, GEM) != OSK_OK, "a soul gem is not spent on it");
        ig_lower(), ig_idle(60);
    }
    // all there are
    OskRecLookup weap;
    if (!osk_rec_lookup_open(&weap, OSK_FOURCC('W', 'E', 'A', 'P'))) { IG_CHECK(false, "the weapons are there"); return; }
    u32 none = 0, without = 0, charged = 0, wrong = 0, free_ = 0, count = 0;
    for (u32 i = 0; i < weap.hdr.count; i++) {
        OskRecWeap row;
        const u32 form = weap.keys[i];
        OskItemInfo it;
        if (!osk_rec_lookup_row_at(&weap, i, &row, sizeof row) || !row.enchantment || !osk_items_get(form, &it)) continue;
        const u32 holds = osk_quest_app_enchant_amount(form);
        const f32 takes = osk_ench_cost(row.enchantment);
        f32 cur = 0.f, mx = 0.f, cost = -1.f;
        const int has = osk_inv_weapon_charge(form, &cur, &mx, &cost);
        OskWeaponStrikeResult r;
        bool ok;
        if (!holds) {
            none++;
            ok = !has;
            int works = 0;
            for (int k = 0; k < 40; k++) osk_inv_weapon_strike(form, &r), works += r.triggered_ench;
            if (takes < 1.f) ok = ok && (works == 40 || !it.enchantment), free_ += works == 40;
            else if (takes >= 2.f) ok = ok && works == 0; // (Destruction 15 takes off about an eighth)
            without += ok;
        } else {
            count++;
            ok = has && mx == (f32)holds && std::fabs(cost - takes) < 0.01f;
            charged += ok;
        }
        if (!ok && wrong++ < 8) ig_note("%08x %s: holds %u, its record %u; a strike takes %.1f, its enchantment costs %.1f", form, it.name, (unsigned)mx, holds, (double)cost, (double)takes);
    }
    IG_CHECK(none > 15 && without == none, "%u of %u weapons without a charge have none, and %u of them work all the same", without, none, free_);
    IG_CHECK(count > 1500 && charged == count, "%u of %u others hold what their record says, and a strike takes what their enchantment costs", charged, count);
    osk_rec_lookup_close(&weap);
    // one of them, struck with until it is empty: then it does nothing any more, and a gem fills it
    constexpr u32 SHOCK_AXE = 0x896C7; // (Iron Battleaxe of ..., 1000; its record names 1 a strike, its effects come to 14)
    if (!osk_inv_count(inv, SHOCK_AXE)) osk_inv_add(inv, SHOCK_AXE, 1, 0);
    osk_inv_equip_hand(SHOCK_AXE, 0, 1), ig_idle(5);
    OskWeaponStrikeResult r;
    int strikes = 0;
    while (strikes < 2000 && osk_inv_weapon_strike_hand(SHOCK_AXE, 0, &r) && r.triggered_ench) strikes++;
    IG_CHECK(strikes > 60 && strikes < 110, "an iron battleaxe of shock lasts for %d strikes", strikes);
    osk_inv_add(inv, GEM, 1, 0);
    IG_CHECK(osk_inv_weapon_recharge(SHOCK_AXE, GEM) == OSK_OK && osk_inv_weapon_strike_hand(SHOCK_AXE, 0, &r) && r.triggered_ench, "a soul gem, and it works again");
}
