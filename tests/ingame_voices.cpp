// Scenario 11: people all over Skyrim are heard. The voices were once converted for Riverwood and Whiterun only: everybody
// else moved on without a sound. One from each of the big quest lines and holds is visited, spoken to with CROSS, and says
// the first line: its file is in a mounted pak, it plays, and the line lasts as long as the clip. (Nothing is heard: the
// host's sound device is a null device.)
#include "ingame_harness.h"

#include <sys/stat.h>

static const struct { u32 ref; const char *who; } k_people[] = {
    {0x0001C1A1u, "Tolfdir (College)"},          {0x0001C1B9u, "Mirabelle Ervine (College)"},
    {0x000886B3u, "Arngeir (High Hrothgar)"},    {0x00019DFDu, "Esbern (Riften)"},
    {0x0001B131u, "Ulfric Stormcloak (Windhelm)"}, {0x00020545u, "Brynjolf (Riften)"},
    {0x0001BDE8u, "Astrid (Dark Brotherhood)"},  {0x00035F5Du, "Markarth City Guard"}};

void ig_voices(const std::string &data) {
    struct stat st;
    if (stat((data + "voices_quests.osk").c_str(), &st) != 0) {
        IG_CHECK(true, "SKIP: this data was converted before voices_quests.osk (scripts/convert_all.py, stage voices)");
        return;
    }
    if (!ig_boot(data, IG_TAMRIEL, {23260.f, -44476.f, -8.f}, 2.3f, 12.f)) { IG_CHECK(false, "the game starts by Riverwood"); return; }
    ig_read_boxes(true);
    ig_idle(60);
    for (const auto &p : k_people) {
        f32 at[3];
        u32 world = 0, cell = 0;
        bool placed = false, walked = false;
        OskActorState now;
        for (int k = 0; k < 3 && !walked; k++) { // (their day may take them to another cell while the player is on the way)
            placed = osk_quest_ref_position(ig_qs(), p.ref, at, &world, &cell) != 0;
            if (!placed) break;
            ig_menus_close();
            if (!ig_travel(world, world ? 0u : cell, {at[0] + 90.f, at[1], at[2] + 10.f}, 0.f)) continue;
            ig_idle(30);
            walked = osk_actors_get_loaded(p.ref, &now) && ig_talk_to(p.ref);
        }
        if (!placed) { IG_CHECK(false, "%s is somewhere", p.who); continue; }
        // who cannot be reached with CROSS (in a scene with somebody else, not up yet) is spoken to from right beside them
        if (!walked && osk_actors_get_loaded(p.ref, &now)) {
            ig_stand({now.pos[0] + 90.f, now.pos[1], now.pos[2] + 10.f}, 0.f);
            ig_idle(5);
        }
        const bool talks = walked || osk_dialogue_begin(p.ref);
        u64 key = 0;
        bool played = false, timed = false;
        f32 line = 0.f;
        ig_until(240, [&] {
            const OskDialogueView *v = osk_dialogue_view();
            if (!osk_dialogue_active() || !v->speaking) return false;
            if (!key) key = v->voice_key;
            if (v->voice_key != key) return true;
            played |= v->voice_playing && v->voice_state == OSK_VOICE_PLAYING;
            timed |= v->line_timed_by_clip != 0;
            line = v->line_seconds;
            return played && timed;
        });
        const f32 clip = key ? osk_audio_clip_duration(key) : -1.f;
        ig_note("%s: %s, clip %.2f s, line %.2f s", p.who, walked ? "spoken to" : "spoken to without CROSS", (double)clip, (double)line);
        IG_CHECK(talks, "%s talks", p.who);
        IG_CHECK(key && osk_audio_clip_exists(key), "%s: the line's file is in a pak", p.who);
        IG_CHECK(played, "%s: it plays", p.who);
        IG_CHECK(timed && line >= clip && line < clip + 1.f, "%s: the line (%.2f s) lasts as long as the clip (%.2f s)", p.who, (double)line, (double)clip);
        osk_dialogue_end();
        ig_idle(10);
    }
}
