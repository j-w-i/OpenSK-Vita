// Scenario 87: trophies. The game's own scripts award them (Game.AddAchievement): here the quest stages are reached, things
// are counted, skills and levels are gained, and every time the one trophy comes, and not before. Then a game is loaded as
// one from before there were any, and what it shows to be earned is told.
#include "ingame_harness.h"

extern "C" {
#include "game/skills.h"
#include "game/stats.h"
#include <osk/script.h>
}

namespace {
int g_told[128];
void on_trophy(u32 id) { if (id < 128) g_told[id]++; }
void forget() { std::memset(g_told, 0, sizeof g_told); }
std::string told() {
    std::string s;
    for (int i = 0; i < 128; i++) if (g_told[i]) s += (s.empty() ? "" : " ") + std::to_string(i);
    return s;
}
bool comes(u32 id, int frames = 240) { return ig_until(frames, [&] { return g_told[id] != 0; }); }
bool wanted(const char *n) { const char *o = std::getenv("IG_ONLY"); return !o || std::strstr(n, o); }
bool back(const std::vector<u8> &img) {
    const u32 done = ig_frame()->transitions_done;
    if (osk_app_load_state(img.data(), (u32)img.size()) != OSK_OK || !ig_settle(done)) return false;
    ig_idle(60);
    return true;
}

void call(u32 quest, const char *script, const char *fn, std::vector<OskScriptValue> a = {}) { // what another script would call
    OskScriptVM *vm = osk_quest_vm(ig_qs());
    osk_script_attach_bound(vm, osk_quest_bindings(ig_qs()), quest), ig_idle(5); // (nothing where it is there already)
    osk_script_call(vm, osk_script_instance_find(vm, quest, 0, osk_script_name(vm, script)), osk_script_name(vm, fn), a.data(), (u32)a.size());
    ig_idle(10);
}
constexpr u32 ACHIEVEMENTS = 0xFC85D;

struct Stage { u32 id; const char *name; u32 quest; std::vector<u32> stages; };
const Stage STAGES[] = {
    {1, "Unbound", 0x3372B, {900}}, {2, "Bleak Falls Barrow", 0xD0800, {190}}, {3, "The Way of the Voice", 0x242BA, {160}},
    {4, "Diplomatic Immunity", 0x35D5F, {250}}, {5, "Alduin's Wall", 0x36192, {280}}, {6, "Elder Knowledge", 0x2D516, {100}},
    {7, "The Fallen", 0x44C56, {220}}, {8, "Dragonslayer", 0x46EF2, {200}}, {9, "Take Up Arms", 0x4B2D9, {100}},
    {10, "Blood Oath", 0x1CEF4, {30}}, {11, "Glory of the Dead", 0x1CEF6, {200}}, {12, "Gatekeeper", 0x1F251, {30}},
    {13, "Revealing the Unseen", 0x1F256, {200}}, {14, "The Eye of Magnus", 0x1F258, {200}}, {15, "Taking Care of Business", 0x1F326, {200}},
    {16, "Darkness Returns", 0x21555, {200}}, {17, "One with the Shadows", 0xD7D69, {200}}, {18, "With Friends Like These...", 0x1EA51, {200}},
    {19, "Bound Until Death", 0x1EA54, {200}}, {20, "Hail Sithis!", 0x1EA59, {200}}, {21, "Taking Sides", 0xD517A, {200}},
    {23, "Hero of Skyrim", 0xD1444, {330}}, {32, "Wanted", 0xFCC2F, {10}}, {33, "Married", 0x7404E, {100}},
    {51, "Awakening", 0x0200352A, {200}}, {52, "Beyond Death", 0x02002850, {200}}, {53, "Kindred Judgment", 0x02007C25, {200}},
    {54, "Lost to the Ages", 0x02005817, {100, 255}}, {55, "Soul Tear", 0x0200C73A, {60}}, {62, "Landowner", 0x0300305E, {100}},
    {66, "Outlander", 0x04016E02, {100}}, {67, "The Temple of Miraak", 0x04017F8F, {200}}, {68, "The Path of Knowledge", 0x04016E1F, {550}},
    {69, "At the Summit of Apocrypha", 0x040179D7, {550}}, {74, "Raven Rock Owner", 0x04018B14, {200}},
};
// Every quest's stage by itself, each from the same morning: what its fragment awards is this trophy and no other.
void stages(const std::vector<u8> &first, int part) {
    int n = 0;
    for (const Stage &s : STAGES) {
        if (n++ % 3 != part) continue;
        if (!back(first)) { IG_CHECK(false, "the first morning again"); return; }
        forget();
        for (u32 st : s.stages) {
            if (!osk_quest_set_stage(ig_qs(), s.quest, st)) { // (it starts only where others have ended: the stage's fragment alone)
                OskScriptVM *vm = osk_quest_vm(ig_qs());
                osk_script_attach_bound(vm, osk_quest_bindings(ig_qs()), s.quest);
                osk_script_run_fragment(vm, osk_quest_bindings(ig_qs()), s.quest, OSK_SCR_FK_STAGE, (u16)st);
            }
            ig_idle(20);
        }
        const bool ok = comes(s.id);
        IG_CHECK(ok, "%u %s: comes with %08X %u (told: %s)", (unsigned)s.id, s.name, (unsigned)s.quest, (unsigned)s.stages.back(), told().c_str());
    }
}

// What is counted: one less is not enough.
void count(u32 id, const char *name, const char *stat, int n) {
    forget();
    osk_stat_add(stat, n - 1 - osk_stat_get(stat)), ig_idle(40);
    const bool early = g_told[id] != 0;
    osk_stat_add(stat, 1);
    IG_CHECK(comes(id, 60) && !early, "%u %s: with %d \"%s\", not with %d (told: %s)", (unsigned)id, name, n, stat, n - 1, told().c_str());
}
void counts() {
    count(25, "Hero of the People", "Misc Objectives Completed", 50);
    forget();
    osk_stat_add("Locks Picked", 50), ig_idle(40);
    IG_CHECK(!g_told[27], "50 locks alone are no Thief");
    count(27, "Thief", "Pockets Picked", 50);
    count(37, "Delver", "Dungeons Cleared", 50);
    count(40, "Reader", "Skill Books Read", 50);
    count(43, "Dragon Soul", "Dragon Souls Collected", 1);
    count(44, "Dragon Hunter", "Dragon Souls Collected", 20);
    count(45, "Words of Power", "Shouts Mastered", 1);
    count(46, "Thu'um Master", "Shouts Learned", 20);
    forget();
    osk_stat_add("Armor Made", 1), osk_stat_add("Magic Items Made", 1), ig_idle(40);
    IG_CHECK(!g_told[34], "an armour and an enchantment are no Artificer");
    count(34, "Artificer", "Potions Mixed", 1);
    count(72, "Stalhrim Crafter", "StalhrimItemsCrafted", 1); // (a line the journal does not list)
    static const char *const HOLDS[] = {"Eastmarch Bounty", "Falkreath Bounty", "Haafingar Bounty", "Hjaalmarch Bounty", "The Pale Bounty", "The Reach Bounty", "The Rift Bounty", "Whiterun Bounty"};
    for (const char *h : HOLDS) osk_stat_set(h, 1000);
    count(35, "Master Criminal", "Winterhold Bounty", 1000);
    // what scripts count
    auto calls = [](const char *fn, int arg = -1) { call(ACHIEVEMENTS, "achievementsscript", fn, arg < 0 ? std::vector<OskScriptValue>{} : std::vector<OskScriptValue>{osk_script_int(arg)}); };
    forget();
    for (int i = 0; i < 9; i++) calls("incsidequests");
    const bool early = g_told[24] != 0;
    calls("incsidequests");
    IG_CHECK(comes(24) && !early, "24 Sideways: with the tenth");
    calls("inchardworker", 1), calls("inchardworker", 2);
    IG_CHECK(!g_told[26], "wood and ore are not all of a Hard Worker's");
    calls("inchardworker", 3);
    IG_CHECK(comes(26), "26 Hard Worker: wood, ore and a meal");
    calls("incdaedricartifacts");
    IG_CHECK(comes(41) && !g_told[42], "41 Daedric Influence: with the first artifact");
    for (int i = 0; i < 14; i++) calls("incdaedricartifacts");
    IG_CHECK(comes(42), "42 Oblivion Walker: with the fifteenth");
}

// A skill's height, not how often one rose; the level; gold; places.
void character() {
    forget();
    osk_stat_add("Skill Increases", 150), ig_idle(40);
    IG_CHECK(!g_told[38], "150 increases are no Skill Master");
    OskPlayerSkills *s = app_skills();
    const int SMITHING = 4;
    osk_skills_increment(s, SMITHING, 99 - (int)osk_skills_base(s, SMITHING)), ig_idle(40);
    IG_CHECK(!g_told[38], "Smithing %.0f is not enough", (double)osk_skills_base(s, SMITHING));
    osk_skills_increment(s, SMITHING, 1);
    IG_CHECK(comes(38), "38 Skill Master: a skill at 100");
    static const struct { u32 id, level; } LEVELS[] = {{47, 5}, {48, 10}, {49, 25}, {50, 50}};
    for (const auto &l : LEVELS) {
        bool early = false;
        while (s->level < l.level) {
            early = early || g_told[l.id];
            s->level_xp = 1e6f;
            if (!osk_app_level_up((int)(s->level % 3))) { IG_CHECK(false, "a level gained"); return; }
            ig_idle(10);
        }
        IG_CHECK(comes(l.id) && !early, "%u: at level %u and not before", (unsigned)l.id, (unsigned)l.level);
    }
    ig_console("player.additem f 99000"), ig_idle(60);
    IG_CHECK(!g_told[36], "99,000 gold are not enough");
    ig_console("player.additem f 1000");
    IG_CHECK(comes(36), "36 Golden Touch: 100,000 gold carried");
    const OskUiMarker *m;
    const u32 n = osk_ui_map_markers(&m);
    u32 here = 0, known = 0;
    for (u32 i = 0; i < n; i++) known += m[i].discovered;
    for (u32 i = 0; i < n && known < 99; i++) {
        if (m[i].discovered || (m[i].at.world == IG_TAMRIEL && std::hypot(m[i].at.pos[0] - 18000.f, m[i].at.pos[1] + 48000.f) < 40000.f)) continue;
        osk_ui_map_travel(m[i].at.ref, 1), known++;
    }
    ig_idle(40);
    IG_CHECK(!g_told[39], "%u places are not enough", (unsigned)known);
    for (u32 i = 0; i < n && !here; i++)
        if (!m[i].discovered && m[i].at.world == IG_TAMRIEL) here = ig_travel(IG_TAMRIEL, 0, {m[i].at.arrive[0], m[i].at.arrive[1], m[i].at.arrive[2] + 20.f}, 0.f) && ig_until(200, [&] { return m[i].discovered != 0; });
    IG_CHECK(here && comes(39), "39 Explorer: the hundredth place, by walking there (told: %s)", told().c_str());
}

// A stone's blessing and the stones found; what people are talked into: as the scripts of the things themselves do it.
void things() {
    forget();
    osk_stat_add("Persuasions", 1), osk_stat_add("Bribes", 1), ig_idle(40);
    IG_CHECK(!g_told[28], "talked round and bribed is not all of it");
    call(0x5A6DC, "favordialoguescript", "intimidate", {osk_script_obj(0x13475, 0)});
    IG_CHECK(comes(28), "28 Snake Tongue: talked round, bribed and now frightened");
}

// The Guardian Stones: found by walking up, a blessing by touch and "Yes".
void stones() {
    forget();
    osk_stat_add("Standing Stones Found", 12), ig_idle(40);
    IG_CHECK(!g_told[30], "12 stones are not enough");
    const u32 done = ig_frame()->transitions_done;
    ig_console("player.moveto f9651"); // the ground between the three of them, which counts them
    ig_settle(done), ig_idle(120);
    IG_CHECK(comes(30), "30 Standing Stones: among the Guardian Stones, %d found (told: %s)", (int)osk_stat_get("Standing Stones Found"), told().c_str());
    const OskWorldCell *cells[64];
    const u32 n = osk_world_ready_cells(cells, 64);
    u32 stone = 0;
    for (u32 c = 0; c < n && !stone; c++)
        for (u32 i = 0; i < cells[c]->ref_count && !stone; i++) {
            const OskCellRef &r = cells[c]->refs[i];
            if (r.base_form_id >= 0xD232D && r.base_form_id <= 0xD2339 && ig_dist({r.pos[0], r.pos[1], r.pos[2]}, ig_player()) < 3000.f) stone = r.form_id;
        }
    ig_read_boxes(false);
    IG_CHECK(stone && !g_told[29] && ig_approach(stone), "a stone offers its sign (\"%s\")", ig_prompt().c_str());
    ig_press(OSK_BTN_CROSS);
    ig_until(120, [] { return osk_ui_box_active() != 0; });
    ig_idle(30), ig_box_answer(0);
    IG_CHECK(comes(29), "29 Blessed: with \"Yes\" (told: %s)", told().c_str());
    ig_read_boxes(true);
}

// What the scripts of add-ons and the war say, called as the game's own events call them.
void scripts() {
    static const u32 FORT[] = {0x19185}, CW = 0x19E53;
    forget();
    call(CW, "cwscript", "addcivilwarachievment", {osk_script_int(2), osk_script_obj(CW, 0)});
    IG_CHECK(!g_told[22], "22 War Hero: not for another place");
    call(CW, "cwscript", "addcivilwarachievment", {osk_script_int(2), osk_script_obj(FORT[0], 0)});
    IG_CHECK(comes(22), "22 War Hero: Fort Sungard");
    for (int i = 0; i < 4; i++) call(0x04016E21, "dlc2bookdungeoncontrollerscript", "incrementbookfinished");
    IG_CHECK(!g_told[71], "four Black Books are not enough");
    call(0x04016E21, "dlc2bookdungeoncontrollerscript", "incrementbookfinished");
    IG_CHECK(comes(71), "71 Hidden Knowledge: the fifth (told: %s)", told().c_str());
    count(75, "Solstheim Explorer", "Solstheim Locations Discovered", 30);
}

// Loaded as a game from before the trophies: what it shows is told, by itself.
void older() {
    OskQuestSys *qs = ig_qs();
    forget();
    ig_idle(30);
    IG_CHECK(told().empty(), "nothing is told of a new morning (%s)", told().c_str());
    static const u32 DONE[] = {1, 2, 12, 15, 62, 66};
    for (const Stage &s : STAGES) for (u32 id : DONE) if (s.id == id) for (u32 st : s.stages) osk_quest_set_stage(qs, s.quest, st), ig_idle(20);
    osk_stat_add("Misc Objectives Completed", 60), osk_stat_add("Side Quests Completed", 12), osk_stat_add("Standing Stones Found", 13), osk_stat_add("Houses Owned", 1);
    osk_stat_add("Persuasions", 2), osk_stat_add("Bribes", 2), osk_stat_add("Intimidations", 2), osk_stat_add("Jail Escapes", 1);
    for (int i = 0; i < 2; i++) call(ACHIEVEMENTS, "achievementsscript", "incdaedricartifacts");
    osk_skills_increment(app_skills(), 4, 85), app_skills()->level = 26;
    ig_idle(120);
    const std::vector<u8> img = ig_save();
    forget();
    IG_CHECK(back(img), "the save is loaded");
    ig_idle(120);
    static const u32 EARNED[] = {1, 2, 12, 15, 24, 25, 28, 30, 31, 32, 38, 41, 47, 48, 49, 62, 66}, NOT[] = {3, 8, 20, 26, 27, 36, 42, 50, 54, 57, 58, 64, 70, 71, 73, 75};
    for (u32 id : EARNED) IG_CHECK(g_told[id], "%u is told after loading", (unsigned)id);
    for (u32 id : NOT) IG_CHECK(!g_told[id], "%u is not", (unsigned)id);
    ig_note("told after loading: %s", told().c_str());
}
} // namespace

void ig_trophies(const std::string &data) {
    if (!ig_boot(data, IG_TAMRIEL, {18000.f, -48000.f, 200.f}, 0.f, 9.f)) { IG_CHECK(false, "the game starts"); return; }
    ig_read_boxes(true);
    osk_app_on_trophy(on_trophy);
    ig_idle(120);
    const std::vector<u8> first = ig_save();
    if (wanted("counts") && back(first)) counts();
    if (wanted("character") && back(first)) character();
    if (wanted("things") && back(first)) things();
    if (wanted("stones") && back(first)) stones();
    if (wanted("scripts") && back(first)) scripts();
    if (wanted("older") && back(first)) older();
    for (int p = 0; p < 3; p++) if (wanted(("stages" + std::to_string(p)).c_str())) stages(first, p);
    osk_app_on_trophy(nullptr);
    ig_shutdown();
}
