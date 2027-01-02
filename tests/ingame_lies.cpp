// Scenario 86: how things lie and open (#307): arrows as many as there are, corpses and game as they were left, what is left of a
// ghost, and the crystals of Kilkreath, which rise when they are used and send their light on.
#include "ingame_harness.h"

extern "C" {
#include "asset/pak.h"
#include "osk/mesh.h"
}

static u64 mesh_of(u32 ref) {
    IgV3 at;
    const OskWorldCell *c = nullptr;
    u32 i = 0;
    if (!ig_ref(ref, &at, &c, &i) || c->refs[i].mesh_index >= c->mesh_count) return 0;
    return c->mesh_keys[c->refs[i].mesh_index];
}
static bool has_mesh(u64 key) { return osk_assets_find(key, nullptr) != nullptr; }
static u32 drawn_near(IgV3 at, f32 dist) { // things drawn whose middle is that near
    const OskDrawList &d = ig_frame()->draws;
    u32 n = 0;
    for (u32 i = 0; i < d.count; i++)
        if (const f32 *m = d.items[i].world) n += std::hypot(m[3] - at.x, m[7] - at.y) < dist && std::fabs(m[11] - at.z) < dist;
    return n;
}
// A light that is stretched to where it goes: the most any thing drawn is longer along than across.
static f32 stretched() {
    const OskDrawList &d = ig_frame()->draws;
    f32 most = 0.f;
    for (u32 i = 0; i < d.count; i++) {
        const f32 *m = d.items[i].world;
        if (!m) continue;
        const f32 x = std::sqrt(m[0] * m[0] + m[4] * m[4] + m[8] * m[8]), y = std::sqrt(m[1] * m[1] + m[5] * m[5] + m[9] * m[9]);
        if (x > 0.f) most = std::max(most, y / x);
    }
    return most;
}

static void arrows() {
    const u64 iron = osk_path_key("meshes/weapons/iron/ironarrow.nif");
    if (!has_mesh(iron ^ OSK_STACK_KEY(1))) { ig_note("data from before the doors stage 17: arrows lie about in quivers"); return; }
    IG_CHECK(ig_travel(0, 0x169FE, {77.f, -640.f, 20.f}, 3.1f), "Solitude's fletcher");
    ig_idle(60);
    IG_CHECK(mesh_of(0x6368E) == (iron ^ OSK_STACK_KEY(1)), "the arrow on the table is one arrow without a quiver");
    IG_CHECK(has_mesh(iron ^ OSK_STACK_KEY(3)) && !has_mesh(iron ^ OSK_STACK_KEY(6)), "three have a quiver with three, six the whole one");
    ig_stand({-150.f, -500.f, 20.f}, 0.f);
    ig_console("player.additem 1397d 9");
    const s32 had = osk_inv_count(osk_inv_player(), 0x1397D);
    std::string said;
    ig_console("player.drop 1397d 1", &said);
    ig_idle(60);
    IG_CHECK(osk_inv_count(osk_inv_player(), 0x1397D) == had - 1, "one is dropped (%s)", said.c_str());
}

static void left() {
    if (!has_mesh(osk_path_key(OSK_POSED_KEY_PATH))) { ig_note("data from before the doors stage 17: corpses stand in the floor"); return; }
    const u64 imperial = osk_path_key("meshes/clutter/deadsoldiers/desecratedimperial.nif");
    IG_CHECK(ig_travel(0, 0x15255, {2012.f, 1830.f, 96.f}, 0.f), "Kilkreath Temple");
    ig_idle(60);
    const u64 a = mesh_of(0x10E8D9), b = mesh_of(0x10E8C9);
    IG_CHECK(a && a != imperial && b && b != imperial && a != b, "each corpse lies as it was left");
    IG_CHECK(ig_approach(0x10E8D9), "and is offered to be searched (\"%s\")", ig_prompt().c_str());
}

static void crystals() {
    IgV3 at;
    IG_CHECK(ig_travel(0, 0x15255, {2250.f, 2950.f, 110.f}, 0.f) && ig_ref(0xC4DE6, &at), "the first crystal's pedestal");
    ig_idle(60);
    osk_quest_activate(ig_qs(), 0xC4DE6, 0x14);
    OskAppPropAnim pa;
    IG_CHECK(ig_until(120, [&] { return osk_app_prop_anim(0xC4DE6, &pa) != 0 || osk_app_prop_anim(0xC5834, &pa) != 0; }), "used, it rises");
    f32 most = 0.f;
    IG_CHECK(ig_until(900, [&] { most = std::max(most, stretched()); return most > 1.2f; }), "and its light reaches the next one (%.2f times as long as its model)", most);
}

// A ghost that dies leaves a pool: as big as it gets, not the small one it begins with.
static void remains() {
    const IgV3 me = ig_player();
    const f32 p[3] = {me.x + 60.f, me.y, me.z + 2.f};
    const u32 ref = osk_quest_spawn(ig_qs(), 0x10D6EF, p, 0.f, 0);
    ig_idle(90);
    IG_CHECK(ref && drawn_near({p[0], p[1], p[2]}, 2.f) > 0, "the black remains of a shade are drawn");
}

// A voice out of a thing: Meridia's at her statue (#307: who was no person was heard by nobody).
static void voice() {
    ig_console("startquest DA09");
    ig_idle(30);
    const bool went = ig_travel(IG_TAMRIEL, 0, {-93700.f, 98750.f, -6850.f}, 0.f);
    OskDialogueStats a{}, b{};
    osk_dialogue_stats(&a);
    IG_CHECK(went && ig_until(300, [&] { osk_dialogue_stats(&b); return b.voiced_lines > a.voiced_lines; }), "Meridia's voice is heard at her statue");
}

void ig_lies(const std::string &data) {
    if (!ig_boot(data, IG_TAMRIEL, {23260.f, -44476.f, -8.f}, 2.3f, 12.f)) { IG_CHECK(false, "the engine starts"); return; }
    ig_read_boxes(true);
    ig_console("tgm"), ig_console("tcai");
    arrows();
    left();
    remains();
    crystals();
    voice();
    ig_shutdown();
}
