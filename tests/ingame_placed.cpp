// Scenario 10: things a quest makes and puts somewhere (aliases "create at", ObjectReference.PlaceAtMe). No cell holds
// them, so they have to be drawn, found by the crosshair, taken with CROSS, and still be right after a save, a load and a
// walk out and back in. Andurs' Amulet of Arkay (FreeformWhiterunQuest04) is one the player has to take to go on.
#include "ingame_harness.h"

extern "C" {
#include "game/rec_lookup.h"
}

static const u32 ARKAY = 0x94E3C, CATACOMBS = 0x94BAB, AMULET = 0x94E3E, BREEZEHOME = 0x165A8;
static const u32 COLLEGE = 0x5D2E9, COUNTENANCE = 0x1380F;
static const IgV3 AMULET_AT = {-746.f, -3907.f, -413.f}, NOTES_AT = {79.f, 392.f, -384.f};

static bool where(u32 ref, IgV3 *at) {
    f32 p[3];
    u32 w = 0, c = 0;
    if (!osk_quest_ref_position(ig_qs(), ref, p, &w, &c)) return false;
    *at = {p[0], p[1], p[2]};
    return true;
}
static bool drawn(IgV3 at) { // a mesh hangs right below that marker, or in it: the thing (it lies on what is there)
    const OskDrawList &d = ig_frame()->draws;
    for (u32 i = 0; i < d.count; i++) {
        const f32 *m = d.items[i].world;
        if (m && std::hypot(m[3] - at.x, m[7] - at.y) < 0.5f && m[11] < at.z + 9.f && m[11] > at.z - 130.f) return true;
    }
    return false;
}
static IgV3 lies(IgV3 at) { // ... where
    const OskDrawList &d = ig_frame()->draws;
    for (u32 i = 0; i < d.count; i++) {
        const f32 *m = d.items[i].world;
        if (m && std::hypot(m[3] - at.x, m[7] - at.y) < 0.5f && m[11] < at.z + 9.f && m[11] > at.z - 130.f) return {m[3], m[7], m[11]};
    }
    return at;
}
static bool offered(u32 ref, IgV3 marker) { // from somewhere around it the crosshair is on it
    for (f32 d : {70.f, 110.f})
        for (int k = 0; k < 8; k++) {
            const IgV3 at = lies(marker);
            const f32 h = (f32)k * (f32)M_PI / 4.f;
            const IgV3 from = {at.x - std::sin(h) * d, at.y - std::cos(h) * d, at.z + 20.f};
            ig_stand(from, h);
            const IgV3 p = ig_player();
            if (std::fabs(p.z - at.z) > 150.f || std::hypot(p.x - from.x, p.y - from.y) > 60.f) continue;
            if (ig_aim({at.x, at.y, at.z + 3.f}, 25) == ref) return true;
        }
    return false;
}
static s32 has(u32 form) { return osk_inv_count(osk_inv_player(), form); }
static void reload(const std::vector<u8> &b) {
    const u32 done = ig_frame()->transitions_done;
    IG_CHECK(osk_app_load_state(b.data(), (u32)b.size()) == OSK_OK, "the save loads (%zu bytes)", b.size());
    ig_settle(done);
    ig_idle(60);
}

// The Horn of Jurgen Windcaller (MQ105) never lies about: on its stand in Ustengrav is a note, a thing of the cell that
// the player takes, and the horn, which the quest makes and keeps disabled, goes into the player's bag by script later.
static void horn() {
    static const u32 MQ105 = 0x242BA, MQ105USTENGRAV = 0x713DC, NOTE_REF = 0xC65AE, NOTE = 0x3031F, HORN = 0x3292F;
    osk_quest_start(ig_qs(), MQ105), osk_quest_set_stage(ig_qs(), MQ105, 160);
    ig_idle(60);
    IG_CHECK(ig_travel(0, 0x152AA, {10659.f, 3000.f, -944.f}, 0.f), "Ustengrav's depths load");
    osk_quest_set_stage(ig_qs(), MQ105, 190); // the tomb has been seen
    ig_idle(60);
    IG_CHECK(ig_approach(NOTE_REF), "the crosshair offers the note on the horn's stand (\"%s\")", ig_prompt().c_str());
    IG_CHECK(has(HORN) == 0, "no horn yet");
    ig_press(OSK_BTN_CROSS, 60);
    ig_menus_close();
    ig_idle(30);
    IG_CHECK(osk_quest_get_stage(ig_qs(), MQ105) == 200 && osk_quest_get_stage(ig_qs(), MQ105USTENGRAV) == 20, "read: the quest goes on (stages %d, %d; %d carried)",
             (int)osk_quest_get_stage(ig_qs(), MQ105), (int)osk_quest_get_stage(ig_qs(), MQ105USTENGRAV), (int)has(NOTE));
    osk_quest_set_stage(ig_qs(), MQ105, 220); // Delphine hands the horn over
    ig_idle(60);
    IG_CHECK(has(HORN) == 1, "the horn is in the bag (%d)", (int)has(HORN));
}

void ig_placed(const std::string &data) {
    IG_CHECK(ig_boot(data, IG_TAMRIEL, {19000.f, -8000.f, -3500.f}, 0.f, 12.f), "the game starts");
    ig_read_boxes(true);
    ig_console("tgm"); // (the catacombs have draugr, and the dead are offered nothing)
    horn();
    osk_quest_start(ig_qs(), ARKAY), osk_quest_set_stage(ig_qs(), ARKAY, 10);
    ig_idle(60);
    const u32 ref = osk_quest_alias_ref(ig_qs(), ARKAY, 8);
    IgV3 at = AMULET_AT;
    IG_CHECK(ref != 0 && where(ref, &at) && ig_dist(at, AMULET_AT) < 1.f, "the quest has made the amulet %08X, at its marker", ref);
    IG_CHECK(ig_travel(0, CATACOMBS, {AMULET_AT.x + 90.f, AMULET_AT.y, AMULET_AT.z + 20.f}, 0.f), "the catacombs load");
    ig_idle(90);
    where(ref, &at);
    const IgV3 lie = lies(at);
    ig_note("the amulet %08X is %sdrawn, %.1f below its marker", ref, drawn(at) ? "" : "not ", (double)(at.z - lie.z));
    const bool on = offered(ref, at);
    if (!osk_rec_plcm_ready()) { // everything stays as it was
        IG_CHECK(!on && !drawn(at), "data without the table of placed things: nothing new is drawn or offered");
        ig_note("the rest needs the effects stage again (STAGE_FORMAT effects 6)");
        return;
    }
    IG_CHECK(on, "the crosshair offers the amulet %08X (\"%s\")", ref, ig_prompt().c_str());
    if (!on) return;
    IG_CHECK(drawn(at), "it is drawn");

    // a save while it lies there: there after the load, once
    std::vector<u8> before = ig_save();
    reload(before);
    IG_CHECK(osk_quest_alias_ref(ig_qs(), ARKAY, 8) == ref && offered(ref, at), "after a load it is offered again (\"%s\")", ig_prompt().c_str());

    const s32 had = has(AMULET);
    ig_press(OSK_BTN_CROSS, 30);
    IG_CHECK(has(AMULET) == had + 1, "CROSS takes it (%d, had %d)", (int)has(AMULET), (int)had);
    IG_CHECK(osk_quest_get_stage(ig_qs(), ARKAY) == 20, "the quest notices (stage %d)", (int)osk_quest_get_stage(ig_qs(), ARKAY));
    IG_CHECK(!offered(ref, at) && !drawn(at), "it is gone from its place");
    std::vector<u8> after = ig_save();
    reload(after);
    IG_CHECK(has(AMULET) == had + 1 && !offered(ref, at) && !drawn(at), "after a load too (%d carried)", (int)has(AMULET));
    IG_CHECK(ig_travel(0, BREEZEHOME, {0.f, 0.f, 100.f}, 0.f) && ig_travel(0, CATACOMBS, {AMULET_AT.x + 90.f, AMULET_AT.y, AMULET_AT.z + 20.f}, 0.f), "out and back in");
    ig_idle(60);
    IG_CHECK(has(AMULET) == had + 1 && !offered(ref, at) && !drawn(at), "it stays gone (%d carried)", (int)has(AMULET));

    // left lying: still there after a walk out and back in; the older save brings it back
    reload(before);
    IG_CHECK(has(AMULET) == had && ig_travel(0, BREEZEHOME, {0.f, 0.f, 100.f}, 0.f), "the save from before it was taken, and out");
    IG_CHECK(ig_travel(0, CATACOMBS, {AMULET_AT.x + 90.f, AMULET_AT.y, AMULET_AT.z + 20.f}, 0.f) && offered(ref, at), "back in: it lies there (\"%s\")", ig_prompt().c_str());

    // a disabled one shows only once a script enables it
    osk_quest_start(ig_qs(), COLLEGE);
    ig_idle(60);
    const u32 notes = osk_quest_alias_ref(ig_qs(), COLLEGE, 2);
    IgV3 nat = NOTES_AT;
    IG_CHECK(notes && where(notes, &nat), "the college's notes are made (%08X)", notes);
    char line[64];
    std::snprintf(line, sizeof line, "prid %08X", notes);
    ig_console(line), ig_console("disable");
    IG_CHECK(ig_travel(0, COUNTENANCE, {nat.x + 90.f, nat.y, nat.z + 20.f}, 0.f), "the Hall of Countenance loads");
    ig_idle(60);
    IG_CHECK(!offered(notes, nat), "disabled, the notes are not to be found");
    ig_console(line), ig_console("enable");
    ig_idle(30);
    IG_CHECK(offered(notes, nat), "enabled, they are (\"%s\")", ig_prompt().c_str());

    ig_budget("placed things");
}
