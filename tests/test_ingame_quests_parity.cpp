// Plays the real engine on the real converted Skyrim data: a dungeon, a town, the shops at night, the quest lines. See
// ingame_harness.h for how and for what a KNOWN_GAP is; scripts/ingame_parity_test.py runs it and sums it up.
//   test_ingame_quests_parity [--scenario N]... [--data DIR]
// The data: --data, $OSK_INGAME_DATA, ~/OpenSK-Vita-data. Without any: SKIP, and 0.
#include "ingame_harness.h"

#include <sys/stat.h>

#include <algorithm>
#include <iterator>

void ig_dungeon(const std::string &data);  // 1 Bleak Falls Barrow
void ig_town(const std::string &data);     // 2 Riverwood
void ig_whiterun(const std::string &data); // 3 Whiterun, its shops at night
void ig_quests(const std::string &data);   // 4 the quest lines
void ig_mages(const std::string &data);    // 5 mages fight with spells
void ig_combat(const std::string &data); // 6 blows, bars, what comes back
void ig_character(const std::string &data); // 7 items' worth, the enchanting table
void ig_guild(const std::string &data); // 8 planting, quest items, the kidnapping
void ig_menus(const std::string &data);    // 9 the menus over the game, and when it saves
void ig_placed(const std::string &data);   // 10 things quests make and put somewhere
void ig_voices(const std::string &data);   // 11 people all over Skyrim are heard

// (a number may be missing: its scenario is on another branch)
static const struct { int n; const char *name; void (*run)(const std::string &); } k_scenario[] = {
    {1, "Bleak Falls Barrow", ig_dungeon}, {2, "Riverwood", ig_town}, {3, "Whiterun and night shops", ig_whiterun}, {4, "quest lines", ig_quests},
    {5, "mages", ig_mages}, {6, "combat", ig_combat}, {7, "items' worth and enchanting", ig_character}, {8, "guild work", ig_guild}, {9, "menus and saves", ig_menus}, {10, "placed things", ig_placed}, {11, "voices", ig_voices}};

static bool has(const std::string &p) { struct stat st; return stat(p.c_str(), &st) == 0; }

int main(int argc, char **argv) {
    std::string data;
    std::vector<int> which;
    for (int i = 1; i < argc; i++) {
        if (!std::strcmp(argv[i], "--scenario") && i + 1 < argc) which.push_back(std::atoi(argv[++i]));
        else if (!std::strcmp(argv[i], "--data") && i + 1 < argc) data = argv[++i];
        else {
            std::fprintf(stderr, "usage: %s [--scenario N]... [--data DIR]\n", argv[0]);
            return 2;
        }
    }
    if (data.empty() && std::getenv("OSK_INGAME_DATA")) data = std::getenv("OSK_INGAME_DATA");
    if (data.empty()) data = std::string(std::getenv("HOME") ? std::getenv("HOME") : ".") + "/OpenSK-Vita-data";
    if (data.back() != '/') data += '/';
    for (const char *need : {"records.osk", "interiors.osk", "world_tamriel.osk", "scripts.osk", "quest_ai.osk"})
        if (!has(data + need)) {
            std::printf("SKIP: no converted Skyrim data (%s%s is not there): tools/convert_all.py makes it\n", data.c_str(), need);
            return 0;
        }
    if (which.empty())
        for (const auto &s : k_scenario) which.push_back(s.n);
    int bad = 0;
    for (int n : which) {
        const auto *sc = std::find_if(std::begin(k_scenario), std::end(k_scenario), [&](const auto &s) { return s.n == n; });
        if (sc == std::end(k_scenario)) {
            std::fprintf(stderr, "no scenario %d\n", n);
            return 2;
        }
        g_ig = IgTally();
        std::printf("SCENARIO %d: %s (%s)\n", n, sc->name, data.c_str());
        sc->run(data);
        ig_shutdown();
        std::printf("RESULT scenario=%d pass=%d fail=%d gaps=%d closed=%d\n", n, g_ig.pass, g_ig.fail, g_ig.gaps, g_ig.closed);
        std::fflush(stdout);
        bad += g_ig.fail != 0 || !g_ig.pass;
    }
    return bad ? 1 : 0;
}
