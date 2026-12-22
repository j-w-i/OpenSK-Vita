// Plays the real engine on the real converted Skyrim data: a dungeon, a town, the shops at night, the quest lines. See
// ingame_harness.h for how and for what a KNOWN_GAP is; scripts/ingame_parity_test.py runs it and sums it up.
//   test_ingame_quests_parity [--scenario 1..9]... [--data DIR]
// The data: --data, $OSK_INGAME_DATA, ~/OpenSK-Vita-data. Without any: SKIP, and 0.
#include "ingame_harness.h"

#include <sys/stat.h>

void ig_dungeon(const std::string &data);  // 1 Bleak Falls Barrow
void ig_town(const std::string &data);     // 2 Riverwood
void ig_whiterun(const std::string &data); // 3 Whiterun, its shops at night
void ig_quests(const std::string &data);   // 4 the quest lines
void ig_mages(const std::string &data);    // 5 mages fight with spells
void ig_combat(const std::string &data); // 6 blows, bars, what comes back
void ig_character(const std::string &data); // 7 items' worth, the enchanting table
void ig_guild(const std::string &data); // 8 planting, quest items, the kidnapping
void ig_menus(const std::string &data); // 9 the menus over the game, and when it saves

static const struct { const char *name; void (*run)(const std::string &); } k_scenario[9] = {
    {"Bleak Falls Barrow", ig_dungeon}, {"Riverwood", ig_town}, {"Whiterun and night shops", ig_whiterun}, {"quest lines", ig_quests},
    {"mages", ig_mages}, {"combat", ig_combat}, {"items' worth and enchanting", ig_character}, {"guild work", ig_guild}, {"menus and saves", ig_menus}};

static bool has(const std::string &p) { struct stat st; return stat(p.c_str(), &st) == 0; }

int main(int argc, char **argv) {
    std::string data;
    std::vector<int> which;
    for (int i = 1; i < argc; i++) {
        if (!std::strcmp(argv[i], "--scenario") && i + 1 < argc) which.push_back(std::atoi(argv[++i]));
        else if (!std::strcmp(argv[i], "--data") && i + 1 < argc) data = argv[++i];
        else {
            std::fprintf(stderr, "usage: %s [--scenario 1..9]... [--data DIR]\n", argv[0]);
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
    if (which.empty()) which = {1, 2, 3, 4, 5, 6, 7, 8, 9};
    int bad = 0;
    for (int n : which) {
        if (n < 1 || n > 9) return 2;
        g_ig = IgTally();
        std::printf("SCENARIO %d: %s (%s)\n", n, k_scenario[n - 1].name, data.c_str());
        k_scenario[n - 1].run(data);
        ig_shutdown();
        std::printf("RESULT scenario=%d pass=%d fail=%d gaps=%d closed=%d\n", n, g_ig.pass, g_ig.fail, g_ig.gaps, g_ig.closed);
        std::fflush(stdout);
        bad += g_ig.fail != 0 || !g_ig.pass;
    }
    return bad ? 1 : 0;
}
