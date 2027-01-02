// Scenario 62: things in dungeons as they stand, sound and break: turned pillars and rings, webs, tripwires, people held.
#include "ingame_harness.h"

#include <unistd.h>

#include <algorithm>

#include "audio/audio.h"
#include "common/draw.h"
#include "osk/records_subrec.h"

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

extern "C" int osk_q_destruction_stage(const OskQuestSys *qs, u32 ref); // quest_ai.c

static u32 g_begun;
static std::vector<u64> begun() { // the sounds that began since it was asked last
    u64 k[32];
    const u32 n = osk_audio_started(k, 32), more = std::min(n - g_begun, 32u);
    g_begun = n;
    return {k, k + more};
}
static void hush() { // played faster than time goes, what was heard before is still sounding: until there is room
    OskAudioStats st;
    for (int i = 0; i < 60 && (osk_audio_get_stats(&st), st.active_voices > 8); i++) usleep(50000);
}
static bool heard(const std::vector<u64> &k, u32 sound) {
    const OskSoundDesc *d = osk_audio_find_desc(sound);
    for (u32 i = 0; d && i < d->file_count; i++) if (std::find(k.begin(), k.end(), osk_audio_desc_key(d, i)) != k.end()) return true;
    return false;
}

// What closes an opening is left out no sooner than the wall it is in: the rings of a claw door came in one by one as one walked up
// the hall (#291). (How the renderer weighs that: gfx_test_governor.c.)
static void shutting() {
    struct Place { const char *name; u32 cell; IgV3 at, door; f32 near; int n; };
    static const Place k[] = {{"Bleak Falls Sanctum", 0x371DD, {2400, -330, -240}, {128, -320, -256}, 160.f, 4}};
    for (const Place &p : k) {
        if (!ig_travel(0, p.cell, p.at, std::atan2(p.door.x - p.at.x, p.door.y - p.at.y))) { IG_CHECK(false, "%s loads", p.name); continue; }
        ig_idle(120);
        const OskDrawList &d = ig_frame()->draws;
        int parts = 0, shut = 0;
        for (u32 i = 0; i < d.count; i++) {
            const f32 *m = d.items[i].world;
            if (!m || ig_dist({m[3], m[7], m[11]}, p.door) > p.near) continue;
            parts++, shut += osk_draw_shuts(&d.items[i]);
        }
        IG_CHECK(shut >= p.n, "%s: the %d parts of the door %.0f away are drawn as a building is (%d of %d)", p.name, p.n, ig_dist(p.at, p.door), shut, parts);
    }
}

// A thing that goes from one destruction stage to the next goes off as its record says (#285: a web over a doorway was gone without a
// sound or a shred; no gas, oil lamp or oil pool had its blast): the explosion's sound is heard and, where it does harm, felt.
static void breaking() {
    struct Thing { const char *name; u32 ref, world, cell; IgV3 at; u32 sound; };
    static const Thing k[] = {
        {"a strip of web", 0x9D681, 0, 0x67F2A, {9019, 943, -2146}, 0x3E5DD},
        {"gas", 0x10BE98, 0, 0x152C3, {2503, 10529, -830}, 0x2518E},
        {"an oil pool", 0x92B57, 0, 0x152C0, {-1358, 4317, -608}, 0x42526},
        {"an oil lamp", 0x92B67, 0, 0x152C0, {-1514, 4217, -388}, 0x8BBC6},
        {"a Falmer in the ice", 0x2012453, 0, 0x200384F, {3857, -4026, 6790}, 0x2010DA8},
        {"a chaurus in the ice", 0x201241E, 0, 0x200384F, {4381, 3146, 6785}, 0x2010DA9},
        {"the bridge of Darkfall Cave", 0x20048BC, 0, 0x2004346, {-2865, -1873, -861}, 0x20175DF},
    };
    u32 cell = 0;
    for (const Thing &t : k) {
        f32 p[3];
        u32 w = 0, c = 0;
        if (t.ref >> 24 && !osk_quest_ref_position(ig_qs(), t.ref, p, &w, &c)) continue; // (without the add-on)
        if (cell != t.cell && !ig_travel(t.world, t.cell, {t.at.x + 60.f, t.at.y, t.at.z + 10.f}, 0.f)) { IG_CHECK(false, "%s: its place loads", t.name); continue; }
        cell = t.cell;
        ig_stand({t.at.x + 60.f, t.at.y, t.at.z + 10.f}, 0.f);
        ig_idle(60);
        hush(), begun();
        osk_quest_damage_object(ig_qs(), t.ref, 1e7f, 0);
        bool is = false;
        for (int f = 0; f < 90 && !is; f += 3) ig_idle(3), osk_quest_damage_object(ig_qs(), t.ref, 1e7f, 0), is = heard(begun(), t.sound);
        IG_CHECK(is, "%s goes off: %08X is heard", t.name, t.sound);
    }
    // a lamp over a gallery of Ragnvald comes down, lights the oil it falls into, and that the oil beside it, all along
    if (!ig_travel(0, 0x1522A, {1084, 5300, -125}, (f32)M_PI)) { IG_CHECK(false, "Ragnvald loads"); return; }
    ig_idle(60);
    osk_quest_activate(ig_qs(), 0xBF8A2, 0x14);
    int under = 0, far = 0;
    f32 low = 1e9f;
    for (int f = 0; f < 400 && far < 2; f++) {
        f32 m[12];
        ig_idle(1);
        if (osk_world_ref_matrix(0xBF8A2, m)) low = std::min(low, m[11]);
        under = std::max(under, osk_q_destruction_stage(ig_qs(), 0xBF8A4)), far = std::max(far, osk_q_destruction_stage(ig_qs(), 0xBF89F));
    }
    IG_CHECK(low < -90.f, "an oil lamp that is struck falls to the floor (104 -> %.0f)", low);
    IG_CHECK(under >= 2, "... and lights the oil there (stage %d)", under);
    IG_CHECK(far >= 2, "... which lights the next, to the end of the gallery (stage %d)", far);
    // a web over a doorway of Ysgramor's Tomb, with a sword
    const IgV3 web = {-6017.f, -648.f, -1700.f};
    if (!ig_travel(0, 0x15254, {-6017, -560, -1785}, (f32)M_PI)) { IG_CHECK(false, "Ysgramor's Tomb loads"); return; }
    ig_console("tai");
    ig_arm(IG_SWORD);
    int rips = 0, stone = 0;
    for (int blow = 0; blow < 4 && rips < 2; blow++) { // (the first blow leaves it hanging, whatever it does: its stage caps the damage)
        ig_stand({-6017, -570, -1785}, (f32)M_PI);
        ig_aim(web, 30);
        hush(), begun();
        ig_press(OSK_BTN_R, 1);
        std::vector<u64> all;
        for (int f = 0; f < 60; f++) { ig_idle(1); for (u64 s : begun()) all.push_back(s); }
        rips += heard(all, 0x3E5DD), stone += heard(all, 0x3C7A5);
        if (!blow) IG_CHECK(rips == 1, "a web over a doorway rips at the first blow");
    }
    IG_CHECK(rips == 2, "... and again when it gives way");
    IG_CHECK(!stone, "... and does not sound like stone or metal (%d blows)", stone);
    ig_console("tai");
    ig_lower();
}

// What sets a trap off shows it (#297): a tripwire tears and drops from its pegs, the boards that hold a rockfall break, strings of
// bones swing, the trigger on a chest's lid and on a door springs; and the cap of its pipe lets a Dwarven spider out.
static void wires() {
    const u32 wire = 0xD5486;
    const auto pose = [&] { u64 k = 0; return osk_world_ref_mesh(wire, &k, nullptr) ? k : 0; };
    if (!ig_travel(0, 0x15208, {4763, 3330, -1015}, 0.f)) { IG_CHECK(false, "Snow Veil Sanctum loads"); return; }
    ig_idle(60);
    IG_CHECK(!pose(), "a tripwire is whole until somebody walks into it");
    std::vector<u64> seen;
    hush(), begun();
    bool heard_it = false;
    for (int f = 0; f < 180; f++) {
        ig_walk_to({4763, 3600, -1015}, 20.f, 1);
        heard_it |= heard(begun(), 0x3CC33);
        if (const u64 k = pose(); k && (seen.empty() || seen.back() != k)) seen.push_back(k);
    }
    IG_CHECK(heard_it, "... then it snaps");
    IG_CHECK(seen.size() >= 4, "... and its two halves fall to the floor (%d pictures of it)", (int)seen.size());
    const u64 lies = pose();
    std::vector<u8> img = ig_save();
    IG_CHECK(load_image(img) && lies && pose() == lies, "... and lie there in a save (%016llx, %016llx)", (unsigned long long)lies, (unsigned long long)pose());

    const auto plays = [](u32 ref, const char *anim) { OskWorldPropState st{}; return osk_world_prop_state(ref, &st) && st.anim && !strcasecmp(st.anim, anim); };
    struct Thing { const char *name; u32 ref, cell; IgV3 at; u32 by; const char *anim; };
    static const Thing k[] = {
        {"the boards of a rockfall break", 0x72644, 0x15294, {-930, 4271, 969}, 0x72644, "Break"},
        {"the trigger on a chest springs as it is opened", 0xA7BF2, 0x15286, {4040, 3480, -545}, 0x9108D, "Trigger01"},
        {"... and that on a door", 0x1054B3, 0x4624F, {1700, 1184, 1670}, 0x9C009, "Trigger01"},
        {"the cap of a pipe lets its spider out", 0xA2199, 0x152C3, {2378, 6436, -490}, 0xA219A, "Exit"},
    };
    for (const Thing &t : k) {
        if (!ig_travel(0, t.cell, t.at, 0.f)) { IG_CHECK(false, "%s: its place loads", t.name); continue; }
        ig_idle(60);
        osk_quest_activate(ig_qs(), t.by, 0x14);
        bool is = false;
        for (int f = 0; f < 120 && !is; f++) ig_idle(1), is = plays(t.ref, t.anim);
        IG_CHECK(is, "%s", t.name);
        osk_ui_open(OSK_UI_NONE);
    }
    if (!ig_travel(0, 0x15251, {757, 2288, -1840}, 0.f)) { IG_CHECK(false, "Lost Knife Hideout loads"); return; }
    ig_idle(60);
    ig_stand({794, 2283, -1800}, 0.f);
    ig_idle(30);
    IG_CHECK(plays(0x5931A, "Fall"), "a string of bones swings as one brushes it");
}

// Who is held hangs, kneels or is chained in what holds them (#286: Arvel sat in the spider's web as on a chair when the quest had
// him before he was looked at): in a web, in the shackles of a wall, captives on their knees; and bound hands until they are cut.
static void held() {
    const auto hand = [](u32 ref) { f32 m[12] = {0}; return osk_actors_node_xform(ref, osk_anim_name_hash("NPC R Hand [RHnd]"), m) ? m[11] : 0.f; };
    const auto head = [](u32 ref) { f32 p[3] = {0}; return osk_actors_head(ref, p) ? p[2] : 0.f; };
    f32 feet[3] = {0};
    if (!ig_travel(0, 0x371DE, {3700, -3313, -1785}, 1.57f)) { IG_CHECK(false, "Bleak Falls Temple loads"); return; }
    ig_idle(60);
    int sat = 0;
    for (int k = 0; k < 8; k++) { // (whose turn it was to be looked at first was chance)
        ig_console("39655.disable");
        ig_idle(31);
        ig_console("39655.enable");
        ig_idle(120);
        sat += !osk_actors_position(0x39655, feet, nullptr) || fabsf(feet[0] - 3918) > 8 || fabsf(feet[2] + 1779) > 8;
    }
    IG_CHECK(!sat, "Arvel hangs in the web and does not sit on it (%d of 8 times; %.0f %.0f %.0f)", sat, (double)feet[0], (double)feet[1], (double)feet[2]);

    struct One { const char *name; u32 ref, cell; IgV3 at; bool up; };
    static const One k[] = {
        {"a captive of the abandoned shack kneels", 0x2E3F1, 0x50F1E, {2250, 1150, 7530}, false},
        {"... the second", 0x2E3F2, 0x50F1E, {2250, 1150, 7530}, false},
        {"... and the third", 0x2E3F3, 0x50F1E, {2250, 1150, 7530}, false},
        {"a victim in the Dawnstar sanctuary hangs in the shackles", 0x15D0F, 0x193EE, {3790, 4420, 5710}, true},
        {"... and another", 0x37DAB, 0x193EE, {3790, 4420, 5710}, true},
        {"Thorald Gray-Mane hangs in his in Northwatch Keep", 0x39C8D, 0x15235, {-44, -6329, -430}, true},
    };
    u32 in = 0;
    for (const One &o : k) {
        if (in != o.cell && !ig_travel(0, o.cell, o.at, 0.f)) { IG_CHECK(false, "%s: the place loads", o.name); continue; }
        in = o.cell;
        char say[64];
        snprintf(say, sizeof say, "%x.enable", (unsigned)o.ref), ig_console(say);
        ig_idle(60);
        const int here = osk_actors_position(o.ref, feet, nullptr);
        ig_stand(o.at, atan2f(feet[0] - o.at.x, feet[1] - o.at.y)); // (who is out of sight is not posed)
        ig_idle(90);
        const f32 h = head(o.ref) - feet[2], r = hand(o.ref) - feet[2];
        IG_CHECK(here && (o.up ? r > h : h < 95.f), "%s (head %.0f and hand %.0f over the floor)", o.name, (double)h, (double)r);
    }
    // Roggvir on Solitude's scaffold: a script binds his hands as he comes in
    if (!ig_travel(0x37EDF, 0, {-64700, 105000, -8200}, 0.8f)) { IG_CHECK(false, "Solitude loads"); return; }
    const auto bound = [&] {
        OskActorInfo a;
        for (u32 i = 0; i < 128; i++) if (osk_actors_debug_info(i, &a) && a.npc_id == 0xA3BDB) return (int)a.tied;
        return -1;
    };
    int is = -1;
    for (int f = 0; f < 600 && is != 1; f++) ig_idle(1), is = bound();
    IG_CHECK(is == 1, "Roggvir's hands are bound (%d)", is);
}

void ig_dungeon_things(const std::string &data) {
    if (!ig_boot(data, IG_TAMRIEL, {23260.f, -44476.f, -8.f}, 2.3f, 12.f)) { IG_CHECK(false, "the engine starts"); return; }
    const char *only = std::getenv("OSK_INGAME_ONLY");
    ig_read_boxes(true);
    ig_idle(60);
    ig_console("tgm");
    if (!only || !std::strcmp(only, "turned")) turned();
    if (!only || !std::strcmp(only, "shutting")) shutting();
    if (!only || !std::strcmp(only, "breaking")) breaking();
    if (!only || !std::strcmp(only, "wires")) wires();
    if (!only || !std::strcmp(only, "held")) held();
    ig_shutdown();
}
