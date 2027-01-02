// Scenario 38: out of Helgen's cave and on to Riverwood (MQ102), as players do it: beside the guide, ahead of him, at night, into
// the house first. The family has something to say every time, and "Before the Storm" goes on to Whiterun.
#include "ingame_harness.h"
#include <algorithm>

namespace {
constexpr u32 MAIN = 0x4E50D;
constexpr IgV3 CAVE = {11911.f, -71800.f, 5950.f}, SMITHY = {19300.f, -45400.f, 60.f}, ROAD = {23260.f, -44476.f, -8.f};
struct Side { const char *name; u32 quest, guide, host, spouse, house; };
constexpr Side SIDES[] = {{"Hadvar", 0x2BF9C, 0x2BFA2, 0x13482, 0x13483, 0x133C8}, {"Ralof", 0x2610A, 0x2BF9E, 0x13489, 0x1348A, 0x133C7}};

bool back(const std::vector<u8> &img) {
    const u32 done = ig_frame()->transitions_done;
    if (osk_app_load_state(img.data(), (u32)img.size()) != OSK_OK || !ig_settle(done)) return false;
    ig_idle(60);
    return true;
}
bool where(u32 ref, IgV3 *p, u32 *cell) {
    f32 at[3];
    u32 w = 0;
    if (!osk_quest_ref_position(ig_qs(), ref, at, &w, cell)) return false;
    *p = {at[0], at[1], at[2]};
    return true;
}
bool beside(u32 ref) { // he goes to where that one is
    IgV3 p{};
    u32 cell = 0;
    if (!where(ref, &p, &cell)) return false;
    const u32 here = ig_frame()->interior ? ig_frame()->location_form : 0;
    if (cell != here) return ig_travel(cell ? 0 : IG_TAMRIEL, cell, {p.x, p.y, p.z + 10.f}, 0.f);
    const IgV3 me = ig_player();
    if (ig_dist(me, p) > 500.f) ig_stand({p.x + 100.f, p.y, p.z + 20.f}, 0.f);
    return true;
}
// talks as somebody who has not met them: what he has not asked yet, first to last
bool talk(u32 ref, int lines = 400) {
    if (!osk_dialogue_active() && !ig_talk_to(ref)) return false;
    std::vector<u32> asked;
    for (int i = 0; i < lines && osk_dialogue_active(); i++) {
        const OskDialogueView *v = osk_dialogue_view();
        if (v->speaking || !v->nchoices) { ig_press(OSK_BTN_CROSS, 8); continue; }
        int pick = -1;
        for (u32 k = 0; k < v->nchoices && pick < 0; k++) if (std::find(asked.begin(), asked.end(), v->choice_topic[k]) == asked.end()) pick = (int)k;
        if (pick < 0) { osk_dialogue_leave(); break; }
        asked.push_back(v->choice_topic[pick]);
        osk_dialogue_choose((u32)pick), ig_idle(4);
    }
    ig_menus_close();
    return true;
}
// Begun again after another game: nothing of that one is left in the new one
void again() {
    const u32 quests[] = {0x3372B, MAIN, 0x2BF9C, 0x2610A, 0x4E50D, 0x1F251, 0x242BA}; // (Unbound to Before the Storm, Bleak Falls, the College)
    const auto fresh = [&] {
        const u32 done = ig_frame()->transitions_done;
        osk_app_new_game(1);
        ig_settle(done), ig_idle(30);
        std::vector<s32> v{(s32)osk_quest_player_controls(ig_qs())};
        for (const u32 q : quests) v.push_back(osk_quest_get_stage(ig_qs(), q)), v.push_back(osk_quest_is_running(ig_qs(), q));
        return v;
    };
    const std::vector<s32> a = fresh();
    ig_console("setstage MQ101 1000"), ig_idle(120), ig_console("setstage MQ102 10"), ig_idle(60);
    ig_console("setstage 0002BF9C 10"), ig_idle(20), ig_console("setstage 0002BF9C 60"), ig_console("setstage MQ103 10"), ig_console("setstage MG01 10"), ig_idle(60);
    ig_travel(0, SIDES[0].house, {-300.f, -60.f, 10.f}, 0.f), ig_idle(120);
    IG_CHECK(fresh() == a, "a new game after another one begins as the first did");
}
}

void ig_arrival(const std::string &data) {
    if (!ig_boot(data, IG_TAMRIEL, CAVE, 1.57f, 9.f)) { IG_CHECK(false, "the game starts"); return; }
    ig_read_boxes(true);
    ig_hurry(true);
    ig_idle(30);
    if (!std::getenv("IG_FROM") && !std::getenv("IG_ONLY")) {
        again();
        const u32 done = ig_frame()->transitions_done;
        osk_app_new_game(0), ig_settle(done), ig_idle(30); // (the third one, without the cart he would be tied to)
    }
    ig_console("tgm"), ig_idle(30);
    ig_console("setstage MQ101 1000"), ig_idle(120), ig_console("setstage MQ102 10"), ig_idle(120); // (its first stage takes the controls away: over before MQ102 gives them back)
    IG_CHECK(!osk_quest_player_controls(ig_qs()) && ig_travel(IG_TAMRIEL, 0, CAVE, 1.57f), "out of the cave, his hands free");
    std::vector<u8> first = ig_save();
    const char *from = std::getenv("IG_FROM"); // a saved game to begin from: the cave's end of a real run
    if (from) {
        first.clear();
        if (FILE *f = std::fopen(from, "rb")) { u8 b[65536]; for (size_t n; (n = std::fread(b, 1, sizeof b, f)) > 0;) first.insert(first.end(), b, b + n); std::fclose(f); }
        if (!back(first)) { IG_CHECK(false, "%s loads", from); return; }
        ig_note("%s: MQ101 %d, MQ102 %d, MQ102A %d, MQ102B %d, controls %X", from, osk_quest_get_stage(ig_qs(), 0x3372B), osk_quest_get_stage(ig_qs(), MAIN), osk_quest_get_stage(ig_qs(), 0x2BF9C), osk_quest_get_stage(ig_qs(), 0x2610A), (unsigned)osk_quest_player_controls(ig_qs()));
    }
    // The guide keeps to the road, which goes round by the lake at the Guardian Stones, and jogs (the original: x 3126 there at the most westerly,
    // 254 to 273 a second). They set out from the bend above the stones: at the cave's end whoever is left of Helgen fights them in a game begun like this
    for (const Side &s : SIDES) {
        if (from || (std::getenv("IG_ONLY") && std::string(s.name) + ", by the road" != std::getenv("IG_ONLY"))) continue;
        if (!back(first)) { IG_CHECK(false, "loads"); return; }
        char set[64];
        for (const int stage : {10, 20, 35}) std::snprintf(set, sizeof set, "setstage %08X %d", (unsigned)s.quest, stage), ig_console(set), ig_idle(20);
        const f32 bend[3] = {5169.f, -62769.f, 3110.f};
        osk_quest_put_ref(ig_qs(), s.guide, bend, 0.f, IG_TAMRIEL, 0);
        ig_travel(IG_TAMRIEL, 0, {bend[0] + 150.f, bend[1], bend[2] + 20.f}, 0.f), ig_idle(60);
        f32 west = 1e9f;
        std::vector<f32> pace;
        IgV3 was{}, now{};
        u32 cell = 1;
        bool past = false;
        for (int k = 0; k < 180 && !past; k++) {
            beside(s.guide);
            const bool had = where(s.guide, &was, &cell) && !cell;
            ig_idle(30);
            if (!had || !where(s.guide, &now, &cell) || cell) continue;
            if (now.y > -59500.f) west = std::min(west, now.x);
            past = now.y > -55500.f;
            const f32 v = ig_dist(was, now); // (30 frames: a second)
            if (v > 20.f) pace.push_back(v);
            if (std::getenv("IG_TELL")) ig_note("%d s: %.0f %.0f %.0f, %.0f a second, package %08X", k, (double)now.x, (double)now.y, (double)now.z, (double)v, (unsigned)osk_quest_ai_current_package(ig_qs(), s.guide));
        }
        std::sort(pace.begin(), pace.end());
        const f32 mid = pace.empty() ? 0.f : pace[pace.size() / 2];
        IG_CHECK(past && west < 3800.f, "%s keeps to the road at the Guardian Stones (as far west as %.0f, at %.0f %.0f in the end)", s.name, (double)west, (double)now.x, (double)now.y);
        IG_CHECK(mid > 230.f && mid < 300.f, "%s jogs ahead (%.0f a second)", s.name, (double)mid);
    }
    for (const Side &s : SIDES) {
        const auto st = [&] { return osk_quest_get_stage(ig_qs(), s.quest); };
        const auto tell = [&](const char *what) {
            IgV3 g{}, h{};
            u32 gc = 0, hc = 0;
            where(s.guide, &g, &gc), where(s.host, &h, &hc);
            const IgV3 p = ig_player();
            ig_note("%s, %s: stage %d (main %d), he %.0f %.0f in %X, the guide %.0f %.0f in %X, the host %.0f %.0f in %X", s.name, what, st(), osk_quest_get_stage(ig_qs(), MAIN), (double)p.x, (double)p.y,
                    ig_frame()->interior ? ig_frame()->location_form : 0, (double)g.x, (double)g.y, gc, (double)h.x, (double)h.y, hc);
        };
        struct Way { const char *name; int hour; std::function<void()> go; };
        const Way ways[] = {
            {"beside the guide", 9, [&] { for (int k = 0; k < 900 && st() < 40; k++) beside(s.guide), ig_idle(30); }},
            {"asking all the way", 9, [&] { // whoever is near is talked to every few seconds, on the walk and in their scenes: each answers, and it goes on
                int yes = 0, no = 0;
                for (int k = 0; k < 900 && st() < 40; k++) {
                    beside(s.guide), ig_idle(30);
                    if (k % 6 || osk_dialogue_active()) continue;
                    ig_talk_to(s.guide) ? yes++ : no++;
                    for (int n = 0; n < 40 && osk_dialogue_active(); n++) osk_dialogue_leave(), ig_idle(6);
                }
                IG_CHECK(yes >= 5 && no * 5 <= yes, "%s: the guide answers on the way (%d times, %d not)", s.name, yes, no);
            }},
            {"ahead of him", 9, [&] { ig_travel(IG_TAMRIEL, 0, ROAD, 2.3f); }},
            {"ahead of him, at night", 1, [&] { ig_travel(IG_TAMRIEL, 0, ROAD, 2.3f); }},
            {"into the house first", 9, [&] { ig_travel(IG_TAMRIEL, 0, ROAD, 2.3f), ig_idle(60), ig_travel(0, s.house, {-300.f, -60.f, 10.f}, 0.f); }},
        };
        for (const Way &w : ways) {
            const std::string name = std::string(s.name) + ", " + w.name;
            if (std::getenv("IG_ONLY") && name.find(std::getenv("IG_ONLY")) == std::string::npos) continue;
            if (!back(first)) { IG_CHECK(false, "loads"); return; }
            char set[64];
            if (from && st() < 1) continue; // (he went with the other)
            if (!from) {
                std::snprintf(set, sizeof set, "setstage %08X 10", (unsigned)s.quest), ig_console(set), ig_idle(20);
                ig_console("setstage MQ102 14"), ig_idle(60);
            }
            std::snprintf(set, sizeof set, "set gamehour to %d", w.hour), ig_console(set), ig_idle(60);
            tell("out of the cave");
            w.go();
            ig_idle(200);
            tell(w.name);
            // then he looks for the family, and talks to them whenever they are to be found
            int answered = 0, silent = 0;
            for (int k = 0; k < 24 && st() < 50; k++) {
                if (!beside(s.host)) break;
                ig_idle(150);
                const bool ok = talk(s.host);
                answered += ok, silent += !ok;
                if (k % 6 == 0) tell(ok ? "talked" : "no answer");
            }
            bool other = false; // (gone into the house meanwhile, or out of it)
            for (int k = 0; k < 8 && st() >= 50 && !other; k++) other = beside(s.spouse) && (ig_idle(100), talk(s.spouse));
            IG_CHECK(other, "%s: and the other one of the house has a word too", name.c_str());
            IG_CHECK(st() >= 50, "%s: the family helps (stage %d; answered %d times, %d not)", name.c_str(), st(), answered, silent);
        }
    }
    ig_shutdown();
}
