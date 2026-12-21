/* See app_sound.h. */
#include "app/app_sound.h"

#include <string.h>

#include "audio/soundscape.h"
#include "game/stats.h"
#include "ui/ui.h"

static struct {
    u8 known, dead, skills;
    s32 words, cleared;
} S;

/* A place found: by its map marker (TNAM). Not over the music of a fight. */
static const char *place_music(int marker) {
    switch (marker) {
    case 1: return "MUSDiscoveryCity";
    case 2: return "MUSDiscoveryTown";
    case 4: case 7: case 8: case 12: case 15: return "MUSDiscoveryDungeon";
    default: return "MUSDiscoveryGeneric";
    }
}

void app_sound_frame(int player_dead) {
    const u8 dead = player_dead != 0, skills = osk_ui_screen() == OSK_UI_SKILLS;
    const s32 words = osk_stat_get("Words Of Power Learned"), cleared = osk_stat_get("Dungeons Cleared");
    const int found = osk_ui_map_take_found(), level = osk_ui_take_levelup_opened();
    if (S.known) { /* (a loaded game's counters are not news) */
        if (found >= 0 && !osk_soundscape_in_combat_music()) osk_soundscape_music_event(place_music(found), 1);
        if (words > S.words) osk_soundscape_music_event("MUSSpecialWordOfPower", 1);
        if (cleared > S.cleared) osk_soundscape_music_event("MUSDungeonCleared", 1);
        if (dead && !S.dead) osk_soundscape_music_event("MUSSpecialDeath", 1);
    }
    if (level) osk_soundscape_music_event("MUSSpecialSuccess", 1);
    if (skills != S.skills) osk_soundscape_music_event("MUSSkillsMenu", skills);
    S.known = 1;
    S.dead = dead, S.skills = skills;
    S.words = words, S.cleared = cleared;
}

void app_sound_reset(void) {
    if (S.dead) osk_soundscape_music_event("MUSSpecialDeath", 0);
    osk_soundscape_music(0, 0);
    S.known = S.dead = 0;
}

void app_sound_save(OskSaveWriter *w) {
    u32 forms[OSK_SOUNDSCAPE_SCRIPT_MUSIC];
    const u32 n = osk_soundscape_script_music(forms, OSK_ARRAY_COUNT(forms));
    if (n) osk_save_put(w, OSK_SAVE_CHUNK_MUSIC, 1, forms, n * (u32)sizeof forms[0]);
}

void app_sound_load(const OskSaveImage *img) {
    u32 size = 0, form;
    const u8 *p = (const u8 *)osk_save_find(img, OSK_SAVE_CHUNK_MUSIC, &size, NULL);
    for (u32 i = 0; p && i < size / 4u && i < OSK_SOUNDSCAPE_SCRIPT_MUSIC; i++) {
        memcpy(&form, p + i * 4u, sizeof form);
        if (form) osk_soundscape_music(form, 1);
    }
}
