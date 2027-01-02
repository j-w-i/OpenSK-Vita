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
void ig_ranged(const std::string &data);   // 13 bows and staffs
void ig_grab(const std::string &data);     // 14 carrying things, dragging bodies
void ig_water(const std::string &data);    // 15 swimming
void ig_horses(const std::string &data);   // 16 riding
void ig_stables(const std::string &data);  // 17 a horse bought, stolen, given
void ig_own_horse(const std::string &data); // 18 it waits, goes home, dies; saves
void ig_carriage(const std::string &data); // 19 a carriage to another town
void ig_orders(const std::string &data);   // 20 a follower is told what to do
void ig_werewolf(const std::string &data); // 21 the player as a werewolf
void ig_disarm(const std::string &data);   // 22 weapons out of hands, people who run
void ig_steps(const std::string &data);    // 23 steps to every side
void ig_effects(const std::string &data);  // 24 what blows and spells carry
void ig_attacks(const std::string &data);  // 25 every kind's attacks
void ig_guards(const std::string &data);   // 26 shields and guards
void ig_threats(const std::string &data);  // 31 creatures and camps that threaten before they attack
void ig_shot_shown(const std::string &data); // 32 the camera that goes with a killing arrow
void ig_vampire(const std::string &data);  // 27 vampirism
void ig_ways(const std::string &data);     // 28 a wall that swings, ramps steep for a few steps
void ig_finish(const std::string &data);   // 30 finishing moves
void ig_alike(const std::string &data);    // 33 what the side-by-side check found
void ig_rest(const std::string &data);     // 34 animals at their idle markers
void ig_dungeon_things(const std::string &data); // 62 pillars, webs, tripwires, people held
void ig_gates(const std::string &data);    // 35 gates across saved games
void ig_visions(const std::string &data);  // 36 scenes that take the controls, interrupted
void ig_visions_others(const std::string &data); // 37 ... in other quests
void ig_arrival(const std::string &data); // 38 from Helgen to Riverwood
void ig_lessons(const std::string &data); // 39 the smiths' lessons
void ig_gear(const std::string &data); // 40 what followers wear
void ig_pickup(const std::string &data); // 41 things picked up
void ig_fines(const std::string &data); // 42 fines and jails
void ig_letgo(const std::string &data); // 52 guards let go
void ig_doors(const std::string &data); // 53 through the door
void ig_home(const std::string &data);   // 60 a home of Hearthfire's
void ig_addons(const std::string &data); // 61 the add-ons' stations and menus
void ig_mannequins(const std::string &data); // 66 mannequins stand
void ig_stations(const std::string &data); // 68 the world goes on while he works at a station
void ig_books(const std::string &data); // 69 every book has its text on its pages
void ig_forms(const std::string &data);  // 71 what a werewolf and a vampire lord learn
void ig_far_ground(const std::string &data); // 76 huge objects of cells further off
void ig_shown(const std::string &data);      // 63 what is enabled, of everything placed
void ig_waits(const std::string &data);      // 64 effects of which nothing is seen until their hour
void ig_sailing(const std::string &data);    // 77 the ship to Solstheim and back
void ig_landings(const std::string &data);   // 78 where carriages, ferries and ships put one down
void ig_turned(const std::string &data);     // 65 placed things that scripts turn on and off
void ig_pursuit(const std::string &data); // 67 hunters of every size, a fight with many
void ig_two_weapons(const std::string &data); // 80 a weapon in each hand
void ig_attack_buttons(const std::string &data); // 81 the attack and block buttons
void ig_arms(const std::string &data); // 82 gloves and sleeves in first person
void ig_hands_back(const std::string &data); // 83 what the other hand gets back
void ig_loops_end(const std::string &data); // 84 sounds that go on
void ig_charges(const std::string &data); // 85 the charge of enchanted weapons
void ig_lies(const std::string &data);    // 86 how things lie about, and crystals that rise
void ig_numbers(const std::string &data); // 87 blows, people and times as measured in the original
void ig_works(const std::string &data); // 43 veins and chopping blocks
void ig_eating(const std::string &data); // 44 eating ingredients
void ig_falls(const std::string &data); // 45 down from a bridge
void ig_cries(const std::string &data); // 46 what is let out in a fight
void ig_bodies(const std::string &data); // 47 dragons and mammoths are solid
void ig_bucket(const std::string &data); // 48 a bucket over a merchant's head
void ig_beginning(const std::string &data); // 72 what a frame of the first cart ride costs
void ig_grown(const std::string &data); // 55 a frame costs the same however much a save holds
void ig_strays(const std::string &data); // 49 nobody comes along who is somewhere else
void ig_restoration(const std::string &data); // 50 what Fortify Restoration raises
void ig_markers(const std::string &data); // 54 people hoe, sweep, look about where the markers are
void ig_controls(const std::string &data); // 70 the player's own buttons, held touches, quick keys
void ig_roars(const std::string &data); // 51 the shouts and roars of dragons
void ig_brawl(const std::string &data);    // 29 a fist fight with a mage
void ig_mages(const std::string &data);    // 5 mages fight with spells
void ig_combat(const std::string &data); // 6 blows, bars, what comes back
void ig_character(const std::string &data); // 7 items' worth, the enchanting table
void ig_guild(const std::string &data); // 8 planting, quest items, the kidnapping
void ig_menus(const std::string &data);    // 9 the menus over the game, and when it saves
void ig_placed(const std::string &data);   // 10 things quests make and put somewhere
void ig_voices(const std::string &data);   // 11 people all over Skyrim are heard
void ig_gate(const std::string &data);     // 12 into Whiterun the first time

// (a number may be missing: its scenario is on another branch)
static const struct { int n; const char *name; void (*run)(const std::string &); } k_scenario[] = {
    {1, "Bleak Falls Barrow", ig_dungeon}, {2, "Riverwood", ig_town}, {3, "Whiterun and night shops", ig_whiterun}, {4, "quest lines", ig_quests},
    {5, "mages", ig_mages}, {6, "combat", ig_combat}, {7, "items' worth and enchanting", ig_character}, {8, "guild work", ig_guild}, {9, "menus and saves", ig_menus}, {10, "placed things", ig_placed}, {11, "voices", ig_voices}, {12, "Whiterun's gate", ig_gate}, {13, "bows and staffs", ig_ranged}, {14, "carrying", ig_grab}, {15, "swimming", ig_water}, {16, "horses", ig_horses}, {17, "horses to buy", ig_stables}, {18, "one's own horse", ig_own_horse}, {19, "carriages", ig_carriage}, {20, "a follower's orders", ig_orders}, {21, "the werewolf", ig_werewolf}, {22, "disarmed, frightened", ig_disarm}, {23, "steps to every side", ig_steps}, {24, "what blows and spells carry", ig_effects}, {25, "every kind's attacks", ig_attacks}, {26, "guards", ig_guards}, {27, "vampirism", ig_vampire}, {28, "ways out", ig_ways}, {29, "a brawl", ig_brawl}, {30, "finishing moves", ig_finish}, {31, "who warns first", ig_threats}, {32, "an arrow's flight", ig_shot_shown}, {33, "as the original", ig_alike}, {34, "animals at rest", ig_rest}, {35, "gates and saves", ig_gates}, {36, "visions", ig_visions}, {37, "more visions", ig_visions_others}, {38, "arriving in Riverwood", ig_arrival}, {39, "the craftsmen's lessons", ig_lessons}, {40, "what followers wear", ig_gear}, {41, "things picked up", ig_pickup}, {42, "fines and jails", ig_fines}, {43, "veins and chopping blocks", ig_works}, {44, "eating ingredients", ig_eating}, {45, "falling", ig_falls}, {46, "cries in a fight", ig_cries}, {47, "large bodies", ig_bodies}, {48, "a bucket over his head", ig_bucket}, {49, "strays", ig_strays}, {50, "Fortify Restoration", ig_restoration}, {51, "the roars of dragons", ig_roars}, {52, "guards let go", ig_letgo}, {53, "through the door", ig_doors}, {54, "people at the idle markers", ig_markers}, {55, "a game played for long", ig_grown}, {60, "a home of Hearthfire's", ig_home}, {61, "the add-ons' stations and menus", ig_addons}, {62, "things in dungeons", ig_dungeon_things}, {63, "what is there at the start", ig_shown}, {64, "effects before their hour", ig_waits}, {65, "turned on and off by scripts", ig_turned}, {66, "mannequins", ig_mannequins}, {67, "hunters and crowds", ig_pursuit}, {68, "at the stations", ig_stations}, {69, "books", ig_books}, {70, "the player's own buttons", ig_controls}, {71, "a form's perks", ig_forms}, {72, "the first cart ride", ig_beginning}, {76, "the ground of a whole city", ig_far_ground}, {77, "journeys by ship", ig_sailing}, {78, "where journeys end", ig_landings}, {80, "a weapon in each hand", ig_two_weapons}, {81, "the attack and block buttons", ig_attack_buttons}, {82, "gloves and sleeves in first person", ig_arms}, {83, "what the other hand gets back", ig_hands_back}, {84, "sounds that go on", ig_loops_end}, {85, "the charge of enchanted weapons", ig_charges}, {86, "how things lie and open", ig_lies}, {87, "the original's numbers", ig_numbers}};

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
