// Scenario 62: things in dungeons as they stand, sound and break: turned pillars and rings, webs, tripwires, people held.
#include "ingame_harness.h"

static bool load_image(const std::vector<u8> &img) {
    const u32 done = ig_frame()->transitions_done;
    const bool ok = osk_app_load_state(img.data(), (u32)img.size()) == OSK_OK && ig_settle(done);
    ig_idle(60);
    return ok;
}
// The save as one of 1.4 has it, or one that lost them: it says nothing of where things stand.
static bool without_things(std::vector<u8> &img) {
    const u32 tag = OSK_SAVE_CHUNK_WSTA;
    for (size_t i = sizeof(OskSaveHeader); i + sizeof(OskSaveChunk) <= img.size(); i += 4) {
        OskSaveChunk c;
        memcpy(&c, &img[i], sizeof c);
        if (c.fourcc != tag || i + sizeof c + c.size > img.size()) continue;
        if (osk_crc32(osk_crc32(0, &c, 12), &img[i + sizeof c], c.size) != c.crc) continue;
        c.version = 0xFFFF;
        c.crc = osk_crc32(osk_crc32(0, &c, 12), &img[i + sizeof c], c.size);
        memcpy(&img[i], &c, sizeof c);
        return true;
    }
    return false;
}

// Every pillar and ring that does not begin on the side it was placed on stands on the side its script says (#287: the one in the
// middle of Bleak Falls Temple jumped there on its first use), on entering and in a save that does not say so.
static void turned() {
    struct Place { const char *name; u32 cell; IgV3 at; int n; };
    static const Place k[] = {
        {"Bleak Falls Temple", 0x371DE, {5330, -640, -760}, 1}, {"Bleak Falls Sanctum", 0x371DD, {128, -60, -250}, 1},
        {"Ansilvund", 0x152C0, {1400, 1300, -740}, 1},          {"Geirmund's Hall", 0xA5A71, {488, -1300, -1480}, 1},
        {"Saarthal", 0x1AEC3, {6350, -5950, 510}, 1},           {"Folgunthur", 0x15280, {8300, 8200, 780}, 1},
        {"Shroud Hearth Barrow", 0x6CCBB, {-1750, -1700, -1810}, 1}, {"Halldir's Cairn", 0x15265, {2000, -800, 260}, 1},
        {"Skuldafn", 0xA0877, {256, 6900, 775}, 1},
    };
    for (const Place &p : k) {
        if (!ig_travel(0, p.cell, p.at, 0.f)) { IG_CHECK(false, "%s loads", p.name); continue; }
        ig_idle(240);
        const auto look = [&](const char *when) {
            OskScriptVM *vm = osk_quest_app_vm();
            const OskWorldCell *cells[8];
            const u32 nc = osk_world_ready_cells(cells, 8);
            int seen = 0, wrong = 0;
            for (u32 c = 0; c < nc; c++)
                for (u32 i = 0; i < cells[c]->ref_count; i++)
                    for (int s = 2; s <= 3; s++) {
                        char at[16], start[16];
                        snprintf(at, sizeof at, "position0%d", s), snprintf(start, sizeof start, "StartState0%d", s);
                        const u32 ref = cells[c]->refs[i].form_id;
                        OskWorldPropState st{};
                        if (!osk_script_form_in_state(vm, ref, 0, osk_script_name(vm, at))) continue;
                        seen++;
                        if (osk_world_prop_state(ref, &st) && st.moved && st.anim && !strcasecmp(st.anim, start)) continue;
                        wrong++, ig_note("%s, %s: %08X is at %s, its model in \"%s\"", p.name, when, ref, at, st.anim ? st.anim : "");
                    }
            IG_CHECK(seen >= p.n && !wrong, "%s, %s: %d pillars and rings are turned, %d of them not to be seen so", p.name, when, seen, wrong);
        };
        look("on entering");
        std::vector<u8> img = ig_save();
        IG_CHECK(load_image(img), "%s: saved and loaded", p.name);
        look("loaded");
        IG_CHECK(without_things(img) && load_image(img), "%s: a save without where things stand is loaded", p.name);
        look("from a save that does not say");
    }
}

void ig_dungeon_things(const std::string &data) {
    if (!ig_boot(data, IG_TAMRIEL, {23260.f, -44476.f, -8.f}, 2.3f, 12.f)) { IG_CHECK(false, "the engine starts"); return; }
    const char *only = std::getenv("OSK_INGAME_ONLY");
    ig_read_boxes(true);
    ig_idle(60);
    ig_console("tgm");
    if (!only || !std::strcmp(only, "turned")) turned();
    ig_shutdown();
}
