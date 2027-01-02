// Places that looked wrong to players: what is drawn there, and what is not there yet.
#include "ingame_harness.h"
#include "inventory/inventory.h"
extern "C" {
#include "quest/quest_internal.h"
}

namespace {
constexpr u32 SOLITUDE = 0x37EDFu;

bool drawn_at(IgV3 at) { // the model itself, not its distant version
    const OskDrawList &d = ig_frame()->draws;
    for (u32 i = 0; i < d.count; i++) {
        const f32 *m = d.items[i].world;
        if (m && !d.items[i].lod && std::fabs(m[3] - at.x) < 1.f && std::fabs(m[7] - at.y) < 1.f && std::fabs(m[11] - at.z) < 1.f) return true;
    }
    return false;
}
struct Distant { int draws = 0, with_it = 0; };
Distant distant_city() { // the distant buildings of cells -16..-13, 24..27: they stand where they are (no matrix), and cells
    const OskDrawList &d = ig_frame()->draws; // around the player are left out of them, 1 << (row * 4 + column). Cell -14,25 is 0x40
    Distant r;
    for (u32 i = 0; i < d.count; i++) {
        const OskDrawItem &it = d.items[i];
        if (it.lod != 4 || (it.world && (it.world[3] != 0.f || it.world[7] != 0.f)) || (it.lod_cell_mask & 0x0222u) != 0x0222u) continue;
        r.draws++, r.with_it += !(it.lod_cell_mask & 0x40u);
    }
    return r;
}
}

// 62: with 3x3 detailed cells (Performance) the ground of half of Solitude belongs to a cell outside them while the player
// stands on it. Its distant version lay over the real lawn from the gate's arch on.
void ig_far_ground(const std::string &data) {
    ig_quality("m3");
    const IgV3 lawn = {-61800.f, 105300.f, -8000.f}, half_a_city = {-55488.f, 104640.f, -8512.f};
    if (!ig_boot(data, SOLITUDE, lawn, 60.f * (f32)M_PI / 180.f, 12.f)) { IG_CHECK(false, "the game starts in Solitude"); return; }
    ig_read_boxes(true);
    ig_idle(60);
    ig_until(600, [&] { return drawn_at(half_a_city) && [] { const Distant c = distant_city(); return c.draws && !c.with_it; }(); });
    IG_CHECK(drawn_at(half_a_city), "the city's ground is drawn although its own cell is two cells away");
    const Distant c = distant_city();
    IG_CHECK(c.draws && !c.with_it, "its distant version is not there (%d draws of the distant city, %d with it)", c.draws, c.with_it);
    const OskWorldStats *w = osk_world_stats();
    ig_note("%u cells in detail, %u draws", w->lod_cells_covered, w->draws);
    ig_travel(SOLITUDE, 0, {-66000.f, 105000.f, -8000.f}, 90.f * (f32)M_PI / 180.f);
    ig_idle(200);
    IG_CHECK(!drawn_at(half_a_city), "from before the gate it is distant as ever (the 3x3 cells stay what they are)");
}

extern "C" {
#include "asset/pak.h"
#include "world/world_landscape.h"
#include <osk/world.h>
}

// 63: every placed thing of the game: does the engine show it? Written to $OSK_SHOWN_OUT, a section each for the start of a
// game and for $OSK_SHOWN_AFTER ("quest.stage quest.stage,quest.stage": one section more per word), one line a thing:
// form id, 1 = shown, 0 = not, - = nothing to see; and "on" or "off" when the quests know better than its records.
// scripts/shown_check.py holds that against the plugins.
static void shown_all(FILE *out, const char *title, u32 slot) {
    std::fprintf(out, "@ %s\n", title);
    std::vector<u8> mem;
    const char *only = std::getenv("OSK_SHOWN_ONLY"); // form ids in eight digits: just these
    u32 cells = 0, shown = 0, things = 0, masks = 0;
    for (u32 i = 0; i < ig_qs()->ref_cap; i++) // people too, who are in no cell's table: a carriage goes with its driver
        if (const RefState &r = ig_qs()->refs[i]; r.form && r.flags & (RS_DISABLED_SET | RS_DELETED)) std::fprintf(out, "%08x - %s\n", r.form, r.flags & RS_DELETED ? "GONE" : r.flags & RS_DISABLED ? "OFF" : "ON");
    for (u32 p = 0; p < osk_pak_mount_count(); p++) {
        OskPak *pak = osk_pak_mounted(p);
        const OskPakEntry *e = osk_pak_entries(pak);
        for (u32 i = 0, n = osk_pak_entry_count(pak); i < n; i++) {
            OskPak *from = nullptr;
            if (e[i].type != OSK_ASSET_CELL || osk_assets_find(e[i].key, &from) != &e[i] || from != pak) continue; // (a later pak has its own)
            mem.resize((e[i].size + 15u) & ~15u);
            if (osk_pak_read_sync(pak, &e[i], 0, mem.data(), e[i].size) != (s64)e[i].size) continue;
            OskWorldCell c = {};
            c.hdr = (const OskCellHeader *)mem.data();
            if (c.hdr->magic != OSK_CELL_MAGIC) continue;
            c.id = slot, c.form_id = c.hdr->form_id, c.grid_x = c.hdr->grid_x, c.grid_y = c.hdr->grid_y;
            c.refs = (const OskCellRef *)(mem.data() + c.hdr->ref_offset), c.ref_count = c.hdr->ref_count;
            we_cell_event(slot, &c, 1, e[i].size);
            osk_world_enable_catch_up();
            osk_world_ref_state_changed();
            we_update(0x40000000u + i);
            const u8 *hid = we_mask(slot);
            masks += hid != nullptr;
            for (u32 k = 0; k < c.ref_count; k++) {
                const OskCellRef &r = c.refs[k];
                const bool solid = r.mesh_index < c.hdr->mesh_count && r.sphere[3] > 0.f && !(r.flags & OSK_REFF_MARKER)
                                   && !(r.flags & OSK_REFF_FLORA && osk_witems_is_taken(r.form_id)); // (a picked plant stands once its cell is loaded, not in here)
                const bool on = solid && !(hid && hid[k]);
                const int said = osk_quest_ref_enable_state(ig_qs(), r.form_id);
                char id[12];
                std::snprintf(id, sizeof id, "%08x", r.form_id);
                const RefState *own = osk_q_ref(ig_qs(), r.form_id, 0);
                const char *how = own && own->flags & RS_DELETED ? " GONE" : !(r.flags & OSK_REFF_FLORA) && osk_witems_is_gone(r.form_id) ? " TAKEN" : osk_quest_ref_elsewhere(ig_qs(), r.form_id) ? " AWAY"
                                  : own && own->flags & RS_DISABLED_SET ? (own->flags & RS_DISABLED ? " OFF" : " ON") : said < 0 ? "" : said == OSK_QREF_DISABLED ? " off" : " on";
                if (!only || std::strstr(only, id)) std::fprintf(out, "%s %c%s\n", id, solid ? '0' + on : '-', how); // (in capitals: said of itself)
                shown += on, things++;
            }
            we_cell_event(slot, &c, 0, 0);
            cells++;
        }
    }
    ig_note("%s: %u cells, %u things, %u of them shown", title, cells, things, shown);
    IG_CHECK(cells > 1000 && masks > 100, "the cells are read (%u), and the engine has an answer for %u of them", cells, masks);
}

void ig_shown(const std::string &data) {
    ig_quality("m3");
    if (!ig_boot(data, IG_TAMRIEL, {19000.f, -8000.f, -3500.f}, 0.f, 12.f) || !ig_travel(0, 0x165A8, {0.f, 0.f, 100.f}, 0.f)) { IG_CHECK(false, "the game starts"); return; } // (in a house: one cell is loaded)
    ig_read_boxes(true);
    ig_console("tgm");
    ig_idle(300); // the quests that start with a game have run their scripts
    const char *path = std::getenv("OSK_SHOWN_OUT"), *after = std::getenv("OSK_SHOWN_AFTER");
    FILE *out = std::fopen(path ? path : "/dev/null", "w");
    if (!out) { IG_CHECK(false, "%s can be written", path); return; }
    const u32 slot = 40; // (an interior has one cell)
    shown_all(out, "start", slot);
    if (const char *list = std::getenv("OSK_SHOWN_SAVES")) { // files of saves, one a line: a section each
        char name[1024];
        for (FILE *l = std::fopen(list, "r"); l && std::fgets(name, sizeof name, l);) {
            name[std::strcspn(name, "\n")] = 0;
            std::vector<u8> b;
            if (FILE *f = std::fopen(name, "rb")) {
                for (int c; (c = std::fgetc(f)) != EOF;) b.push_back((u8)c);
                std::fclose(f);
            }
            const u32 done = ig_frame()->transitions_done;
            if (b.empty() || osk_app_load_state(b.data(), (u32)b.size()) != OSK_OK || !ig_settle(done) || !ig_travel(0, 0x165A8, {0.f, 0.f, 100.f}, 0.f)) { ig_note("%s does not load", name); continue; }
            ig_idle(60);
            shown_all(out, std::strrchr(name, '/') ? std::strrchr(name, '/') + 1 : name, slot);
        }
    }
    std::string words = after ? after : "";
    for (size_t at = 0; at < words.size();) {
        size_t end = words.find(' ', at);
        if (end == std::string::npos) end = words.size();
        const std::string word = words.substr(at, end - at);
        for (size_t a = 0; a < word.size();) {
            size_t b = word.find(',', a);
            if (b == std::string::npos) b = word.size();
            u32 quest = 0;
            int stage = 0;
            if (std::sscanf(word.substr(a, b - a).c_str(), "%x.%d", &quest, &stage) == 2) {
                osk_quest_start(ig_qs(), quest);
                osk_quest_set_stage(ig_qs(), quest, stage);
                ig_idle(120);
            }
            a = b + 1;
        }
        shown_all(out, word.c_str(), slot);
        at = end + 1;
    }
    std::fclose(out);
}

// 64: effects that wait for a word from their quest stood there from the start: Hermaeus Mora's arms at the exit of Septimus'
// outpost and at his box (Dragonborn has faces for them), the light in Nightingale Hall, the blood seal before Sky Haven Temple.
// (engine/world/world_prop_seen.h)
namespace {
bool call_bool(u32 form, const char *script, const char *fn, bool on) {
    OskScriptVM *vm = osk_quest_app_vm();
    OskScriptValue v = osk_script_bool(on);
    const OskScriptInst at = osk_script_instance_find(vm, form, 0, osk_script_name(vm, script));
    return at && osk_script_call(vm, at, osk_script_name(vm, fn), &v, 1);
}
bool comes_to(u32 ref, f32 seen) { return ig_until(900, [&] { return std::fabs(osk_world_prop_seen(ref) - seen) < 0.02f; }); }
}
void ig_waits(const std::string &data) {
    constexpr u32 OUTPOST = 0x2D4E4u, DA04 = 0x2D512u, ARMS = 0xF5AFEu, ARMS_BOX = 0xF5B05u, FACE = 0x0403D22Eu, FACES_BOX = 0x0403D22Cu;
    if (!ig_boot(data, IG_TAMRIEL, {19000.f, -8000.f, -3500.f}, 0.f, 12.f) || !ig_travel(0, OUTPOST, {-768.f, -877.f, 124.f}, 0.f)) { IG_CHECK(false, "the game starts"); return; }
    ig_read_boxes(true);
    ig_console("tgm");
    ig_idle(120);
    IG_CHECK(osk_world_prop_seen(ARMS) == 0.f && osk_world_prop_seen(ARMS_BOX) == 0.f, "nothing is seen of Hermaeus Mora in the outpost (%.2f at the exit, %.2f at the box)", (double)osk_world_prop_seen(ARMS), (double)osk_world_prop_seen(ARMS_BOX));
    osk_quest_start(ig_qs(), DA04);
    ig_idle(60);
    const bool faces = ig_ref(FACE, nullptr);
    if (faces) {
        int seen = 0;
        for (u32 f = 0x0403D22Du; f <= 0x0403D233u; f++) seen += osk_world_prop_seen(f) > 0.f;
        IG_CHECK(!seen, "nor of his faces at the box (%d are)", seen);
        IG_CHECK(call_bool(FACES_BOX, "DLC2HermaeusMoraFaceFXSCRIPT", "ChangeState", true) && comes_to(FACE, 1.f), "the faces come up when the quest shows them (%.2f)", (double)osk_world_prop_seen(FACE));
        IG_CHECK(call_bool(FACES_BOX, "DLC2HermaeusMoraFaceFXSCRIPT", "ChangeState", false) && comes_to(FACE, 0.f), "and go again (%.2f)", (double)osk_world_prop_seen(FACE));
    }
    const auto play = [](u32 ref, const char *say) { u32 hidden; osk_app_test_prop(ref, say, &hidden, nullptr); }; // as a script's PlayAnimation
    if (!faces) IG_CHECK(call_bool(DA04, "DA04QuestScript", "EnableHM", true) && comes_to(ARMS, 1.f), "the arms come up when the quest shows them (%.2f)", (double)osk_world_prop_seen(ARMS));
    else play(ARMS, "PlayAnim02"), IG_CHECK(comes_to(ARMS, 1.f), "the arms come up when their word is said (%.2f)", (double)osk_world_prop_seen(ARMS));
    ig_idle(240);
    IG_CHECK(osk_world_prop_seen(ARMS) == 1.f, "they stay");
    const std::vector<u8> there = ig_save();
    if (!faces) call_bool(DA04, "DA04QuestScript", "EnableHM", false);
    else play(ARMS, "PlayAnim01");
    IG_CHECK(comes_to(ARMS, 0.f), "they go again (%.2f)", (double)osk_world_prop_seen(ARMS));
    const u32 done = ig_frame()->transitions_done;
    IG_CHECK(osk_app_load_state(there.data(), (u32)there.size()) == OSK_OK && ig_settle(done), "the game saved while they were there is read");
    ig_idle(60);
    IG_CHECK(osk_world_prop_seen(ARMS) == 1.f && osk_world_prop_seen(ARMS_BOX) == 0.f, "there they are, and only they (%.2f, %.2f)", (double)osk_world_prop_seen(ARMS), (double)osk_world_prop_seen(ARMS_BOX));
    static const struct { u32 cell, ref; IgV3 at; const char *what; } k_else[] = {
        {0x39850u, 0x1065E4u, {4933.f, 11715.f, -336.f}, "the beams of Nightingale Hall"},
        {0x2E521u, 0x101BD3u, {1217.f, -643.f, -1787.f}, "the birds in the Twilight Sepulcher"},
        {0x54B6Fu, 0x105D2Bu, {-3383.f, 6720.f, 2176.f}, "the beam of Mzulft's oculory"},
        {0x161EBu, 0x0632D8u, {4560.f, 2352.f, 8214.f}, "a brazier's flames in Sky Haven Temple"},
    };
    for (const auto &e : k_else) {
        const bool there_now = ig_travel(0, e.cell, e.at, 0.f);
        ig_idle(30);
        IG_CHECK(there_now && ig_ref(e.ref, nullptr) && osk_world_prop_seen(e.ref) == 0.f, "%s cannot be seen yet (%.2f)", e.what, (double)osk_world_prop_seen(e.ref));
    }
}

// 65: what a script turned off and is neither persistent nor has an enable parent stayed: the fog of Sovngarde after the shout,
// sprung traps, the mist in Nchardak. What one turned on stayed away: the barricades of a siege.
namespace {
bool there(u32 ref) { // in the tables of what is drawn, and for everybody else who asks
    const OskWorldCell *cell = nullptr;
    u32 i = 0;
    return ig_ref(ref, nullptr, &cell, &i) && osk_world_ref_enabled(cell->id, i);
}
bool model_drawn(u32 ref) {
    IgV3 at;
    return ig_ref(ref, &at) && ig_until(300, [&] { return drawn_at(at); });
}
void turn(u32 ref, bool off) { osk_quest_ref_set_disabled(ig_qs(), ref, off), ig_idle(20); } // as Enable and Disable do
}
void ig_turned(const std::string &data) {
    constexpr u32 FOG = 0x91AFEu, LAMP = 0x85E0Au, BARRICADE = 0x52CDAu, SOVNGARDE = 0x2EE41u;
    ig_quality("m3");
    const IgV3 barricade = {30674.f, 61834.f, -9595.f};
    if (!ig_boot(data, IG_TAMRIEL, {barricade.x, barricade.y - 500.f, barricade.z + 60.f}, 0.f, 12.f)) { IG_CHECK(false, "the game starts"); return; }
    ig_read_boxes(true);
    ig_console("tgm");
    ig_idle(60);
    IG_CHECK(!there(BARRICADE), "Fort Dunstad's gate has no barricade before the battle for it");
    turn(BARRICADE, false);
    IG_CHECK(there(BARRICADE) && model_drawn(BARRICADE), "a script puts it up: there it is");
    turn(BARRICADE, true);
    IG_CHECK(!there(BARRICADE) && !model_drawn(BARRICADE), "and away again");
    IG_CHECK(ig_travel(0, 0xA73F4u, {512.f, 8600.f, 1400.f}, 0.f) && there(LAMP), "an oil lamp hangs in Skuldafn");
    turn(LAMP, true);
    IG_CHECK(!there(LAMP), "one that fell is gone");
    IG_CHECK(ig_travel(SOVNGARDE, 0, {61714.f, 73200.f, 7990.f}, 0.f) && there(FOG), "the fog lies over Sovngarde");
    turn(FOG, true);
    IG_CHECK(!there(FOG), "it lifts");
    const std::vector<u8> lifted = ig_save();
    turn(FOG, false);
    IG_CHECK(there(FOG), "(it can come back)");
    const u32 done = ig_frame()->transitions_done;
    IG_CHECK(osk_app_load_state(lifted.data(), (u32)lifted.size()) == OSK_OK && ig_settle(done) && (ig_idle(30), !there(FOG)), "and in the game saved without it there is none");
    IG_CHECK(ig_travel(0, 0xA73F4u, {512.f, 8600.f, 1400.f}, 0.f) && !there(LAMP), "nor is the lamp, coming back to it");
}
