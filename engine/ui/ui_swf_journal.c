/* quest_journal: quests, general statistics and the system page (save, load, settings, controls, quit). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "core/profile.h"
#include "core/say.h"
#include "game/rec_lookup.h"
#include "hud/hud.h"
#include "game/skills.h"
#include "game/stats.h"
#include "inventory/inventory.h"
#include "quest/quest.h"
#include "ui/ui_data.h"
#include "ui/ui_swf_int.h"

#define W ui_swf
#define J "QuestJournalFader.Menu_mc"
#define QUESTS J ".QuestsFader.Page_mc"
#define SYSTEM J ".SystemFader.Page_mc"
#define SAVES SYSTEM ".SaveLoadPanel"
#define MAX_Q 160
#define MAX_T 96
#define MAX_O 32 /* the longest quests have 24 */

static struct {
    int tab;
    u32 quest;             /* the one shown last */
    u32 form[MAX_Q];       /* listed quests; misc ones apart */
    u8 done[MAX_Q];
    u32 n;
    u32 misc[MAX_Q], nmisc;
    u8 show_misc;
    u32 ncat;
    struct { u32 quest, objective; } target[MAX_T];
    u32 ntarget;
    int slot[OSK_SAVE_TOTAL_SLOTS]; /* save list row -> slot */
    u32 nslot;
    int saving, characters;
    f32 shot_t;
    /* Real interactive controls remapping state */
    int remapping;
    int remap_action;
    int mapped; /* the controls' list has been filled */
    int clearing; /* ... and is up: SQUARE takes a button away */
    int performance; /* the settings' row that opens the page Performance; 0 = this movie has no place for it */
} J_ = {.show_misc = 1};

static u32 today(char *date, size_t n) {
    swfm_date(date, n, W.ctx->hour, W.ctx->day);
    return W.ctx->skills ? W.ctx->skills->level : 1;
}

/* ---- quests ---- */
static int shown_objectives(OskQuestSys *qs, u32 quest) {
    OskUiJournalObjective o[1];
    return (int)osk_ui_journal_objectives(qs, quest, o, 1);
}
static void quest_title(u32 quest, char *out, u32 cap) { osk_quest_fill_text(W.ctx->quests, quest, osk_quest_name(W.ctx->quests, quest), out, cap); }

static void quests_data(SwfVal id, SwfVal list) {
    OskQuestSys *qs = W.ctx->quests;
    J_.n = J_.nmisc = 0;
    if (qs) {
        static u32 forms[2048];
        u32 nt = osk_quest_list_touched(qs, forms, OSK_ARRAY_COUNT(forms));
        for (u32 i = 0; i < nt; i++) {
            const u32 f = forms[i], t = osk_quest_type(qs, f);
            const int done = osk_quest_is_completed(qs, f), run = osk_quest_is_running(qs, f);
            if (!done && !run) continue;
            const char *name = osk_quest_name(qs, f);
            if (t == 6 || t == 0) {
                if (run && !done && J_.nmisc < MAX_Q && shown_objectives(qs, f)) J_.misc[J_.nmisc++] = f;
                continue;
            }
            if (!name[0] || !strcmp(name, osk_quest_edid(qs, f)) || J_.n >= MAX_Q) continue;
            if (!shown_objectives(qs, f) && !osk_quest_journal_entry(qs, f)) continue;
            J_.form[J_.n] = f;
            J_.done[J_.n++] = (u8)(done != 0);
        }
    }
    SwfVal el = swf_get(W.p, list, "entryList");
    for (u32 i = 0; i < J_.n; i++) {
        char title[OSK_NAME_LEN];
        quest_title(J_.form[i], title, sizeof title);
        SwfVal e = swf_object(W.p);
        swfm_sets(e, "text", title);
        swfm_setn(e, "formID", J_.form[i]);
        swfm_setn(e, "instance", 0);
        swfm_setb(e, "active", osk_quest_active(qs, J_.form[i]));
        swfm_setb(e, "completed", J_.done[i]);
        swfm_setn(e, "type", osk_quest_type(qs, J_.form[i]));
        swf_push(W.p, el, e);
    }
    SwfVal a[5] = {swf_num(J_.quest), swf_num(0), swf_bool(J_.nmisc > 0), swf_bool(J_.show_misc), swf_bool(1)};
    swf_respond(W.p, id, 5, a);
}

static void add_objectives(SwfVal list, u32 quest, int misc) {
    OskQuestSys *qs = W.ctx->quests;
    static OskUiJournalObjective o[MAX_O];
    u32 n = osk_ui_journal_objectives(qs, quest, o, OSK_ARRAY_COUNT(o));
    for (u32 i = n; i-- > 0;) { /* the newest first */
        if (misc && (o[i].state & (OSK_QOBJ_COMPLETED | OSK_QOBJ_FAILED))) continue;
        char text[512];
        osk_quest_objective_line(qs, quest, o[i].index, text, sizeof text);
        SwfVal e = swf_object(W.p);
        swfm_sets(e, "text", text);
        swfm_setn(e, "formID", quest);
        swfm_setn(e, "instance", 0);
        swfm_setb(e, "active", misc && osk_quest_active(qs, quest));
        swfm_setb(e, "completed", (o[i].state & OSK_QOBJ_COMPLETED) != 0);
        swfm_setb(e, "failed", (o[i].state & OSK_QOBJ_FAILED) != 0);
        OskQuestTarget t[1];
        if (!(o[i].state & (OSK_QOBJ_COMPLETED | OSK_QOBJ_FAILED)) && osk_quest_steers(qs, quest) && J_.ntarget < MAX_T &&
            osk_quest_objective_targets(qs, quest, o[i].index, t, 1)) {
            J_.target[J_.ntarget].quest = quest;
            J_.target[J_.ntarget].objective = o[i].index;
            swfm_setn(e, "questTargetID", J_.ntarget++);
        }
        swf_push(W.p, list, e);
    }
}
static void objectives(void) {
    SwfVal e = swf_path(W.p, QUESTS ".TitleList_mc.List_mc.selectedEntry");
    OskQuestSys *qs = W.ctx->quests;
    if (e.t != SWF_OBJ || !qs) return;
    const u32 quest = (u32)swf_tonum(W.p, swf_get(W.p, e, "formID"));
    SwfVal list = swf_array(W.p);
    if (J_.ntarget > MAX_T - MAX_O) J_.ntarget = 0;
    char text[3200] = " ";
    if (!quest) {
        for (u32 i = 0; i < J_.nmisc; i++) add_objectives(list, J_.misc[i], 1);
    } else {
        add_objectives(list, quest, 0);
        u32 off = osk_quest_journal_entry(qs, quest);
        OskRecLookup strl;
        static char raw[3200];
        if (off && osk_rec_lookup_open(&strl, OSK_FOURCC('S', 'T', 'R', 'L'))) {
            if (osk_rec_lookup_str(&strl, off, raw, sizeof raw)) osk_quest_fill_text(qs, quest, raw, text, sizeof text);
            osk_rec_lookup_close(&strl);
        }
    }
    swf_set(W.p, e, "objectives", list);
    swfm_sets(e, "description", text);
}

/* ---- statistics ---- */
extern s32 osk_q_bounty(OskQuestSys *qs, u32 faction, int violent); /* engine/quest/quest_more.c */

/* The page as the original has it (TESV.exe 0x48aff0 fills the table, 0x8a6880 writes it out): in this order, and a line with
 * a '-' only once there is something to count (the forms, the add-ons' quests, what a hold wants for him). */
static const char *const k_page[][32] = {
    {"Locations Discovered", "Dungeons Cleared", "Days Passed", "Hours Slept", "Hours Waiting", "Standing Stones Found", "Gold Found",
     "Most Gold Carried", "Chests Looted", "Skill Increases", "Skill Books Read", "Food Eaten", "Training Sessions", "Books Read",
     "Horses Owned", "Houses Owned", "Stores Invested In", "Barters", "Persuasions", "Bribes", "Intimidations", "Diseases Contracted",
     "-Days as a Vampire", "-Days as a Werewolf", "-Necks Bitten", "-Vampirism Cures", "-Werewolf Transformations", "-Mauls"},
    {"Quests Completed", "Misc Objectives Completed", "Main Quests Completed", "Side Quests Completed", "The Companions Quests Completed",
     "College of Winterhold Quests Completed", "Thieves' Guild Quests Completed", "The Dark Brotherhood Quests Completed",
     "Civil War Quests Completed", "Daedric Quests Completed", "-Dawnguard Quests Completed", "-Dragonborn Quests Completed",
     "Questlines Completed"},
    {"People Killed", "Animals Killed", "Creatures Killed", "Undead Killed", "Daedra Killed", "Automatons Killed", "Favorite Weapon",
     "Critical Strikes", "Sneak Attacks", "Backstabs", "Weapons Disarmed", "Brawls Won", "Bunnies Slaughtered"},
    {"Spells Learned", "Favorite Spell", "Favorite School", "Dragon Souls Collected", "Words Of Power Learned", "Words Of Power Unlocked",
     "Shouts Learned", "Shouts Unlocked", "Shouts Mastered", "Times Shouted", "Favorite Shout"},
    {"Soul Gems Used", "Souls Trapped", "Magic Items Made", "Weapons Improved", "Weapons Made", "Armor Improved", "Armor Made",
     "Potions Mixed", "Potions Used", "Poisons Mixed", "Poisons Used", "Ingredients Harvested", "Ingredients Eaten", "Nirnroots Found",
     "Wings Plucked"},
    {"Total Lifetime Bounty", "Largest Bounty", "Locks Picked", "Pockets Picked", "Items Pickpocketed", "Times Jailed", "Days Jailed",
     "Fines Paid", "Jail Escapes", "Items Stolen", "Assaults", "Murders", "Horses Stolen", "Trespasses", "-Eastmarch Bounty",
     "-Falkreath Bounty", "-Haafingar Bounty", "-Hjaalmarch Bounty", "-The Pale Bounty", "-The Reach Bounty", "-The Rift Bounty",
     "-Tribal Orcs Bounty", "-Whiterun Bounty", "-Winterhold Bounty"},
};
/* What he used most: a name instead of a number (0x8a66c0); nothing used yet: None (sNone). */
static int stat_favorite(const char *line, char *out, u32 cap) {
    static const char *const k[OSK_STAT_FAV_COUNT] = {"Favorite Weapon", "Favorite Spell", "Favorite School", "Favorite Shout"};
    for (u32 i = 0; i < OSK_STAT_FAV_COUNT; i++) {
        if (strcmp(line, k[i])) continue;
        const u32 f = osk_stat_favorite((OskStatFav)i, NULL);
        OskItemInfo it;
        OskUiSpell s;
        memset(&s, 0, sizeof s);
        s.form = f, s.kind = i == OSK_STAT_FAV_SHOUT ? OSK_UI_SHOUT : OSK_UI_SPELL;
        out[0] = 0;
        if (f && i == OSK_STAT_FAV_SCHOOL) snprintf(out, cap, "%s", ui_school_name((int)f));
        else if (f && i != OSK_STAT_FAV_WEAPON) ui_spell_name(&s, out, cap);
        else if (f && osk_items_get(f, &it)) snprintf(out, cap, "%s", it.name);
        if (!out[0]) snprintf(out, cap, "None");
        return 1;
    }
    return 0;
}

static void stats(SwfVal id) {
    OskQuestSys *qs = W.ctx->quests;
    static const char *const by_type[] = {NULL, "Main Quests Completed", "College of Winterhold Quests Completed", "Thieves' Guild Quests Completed",
                                          "The Dark Brotherhood Quests Completed", "The Companions Quests Completed", "Misc Objectives Completed",
                                          "Daedric Quests Completed", "Side Quests Completed", "Civil War Quests Completed",
                                          "Dawnguard Quests Completed", "Dragonborn Quests Completed"};
    static const struct { const char *name; u32 faction; } k_holds[] = {
        {"Eastmarch Bounty", 0x000267E3u},   {"Falkreath Bounty", 0x00028170u},
        {"Haafingar Bounty", 0x00029DB0u},   {"Hjaalmarch Bounty", 0x0002816Du},
        {"The Pale Bounty", 0x0002816Eu},    {"The Reach Bounty", 0x0002816Cu},
        {"The Rift Bounty", 0x0002816Bu},    {"Whiterun Bounty", 0x000267EAu},
        {"Winterhold Bounty", 0x0002816Fu},  {"Tribal Orcs Bounty", 0x00028713u},
    };
    int n_type[OSK_ARRAY_COUNT(by_type)] = {0}, quests = 0;
    if (qs) {
        static u32 forms[2048];
        u32 nt = osk_quest_list_touched(qs, forms, OSK_ARRAY_COUNT(forms));
        for (u32 i = 0; i < nt; i++) {
            u32 t = osk_quest_type(qs, forms[i]);
            if (!t || t >= OSK_ARRAY_COUNT(by_type) || !osk_quest_is_completed(qs, forms[i])) continue;
            n_type[t]++;
            quests += t != 6;
        }
    }
    s32 hold_bounty[OSK_ARRAY_COUNT(k_holds)] = {0};
    s32 total_bounty = 0;
    if (qs) {
        for (u32 h = 0; h < OSK_ARRAY_COUNT(k_holds); h++) {
            s32 b = osk_q_bounty(qs, k_holds[h].faction, 0) + osk_q_bounty(qs, k_holds[h].faction, 1);
            if (b < 0) b = 0;
            hold_bounty[h] = b;
            total_bounty += b;
            osk_stat_max("Largest Bounty", b);
        }
        osk_stat_max("Total Lifetime Bounty", total_bounty);
    }
    const OskUiMarker *mk;
    u32 nm = osk_ui_map_markers(&mk), found = 0;
    for (u32 i = 0; i < nm; i++) found += mk[i].discovered;
    osk_stat_max("Locations Discovered", (s32)found);
    osk_stat_max("Days Passed", (s32)W.ctx->day);
    osk_stat_max("Most Gold Carried", osk_inv_count(osk_inv_player(), OSK_FORM_GOLD));
    SwfVal a[4 * 128];
    int n = 0;
    for (u32 cat = 0; cat < OSK_ARRAY_COUNT(k_page); cat++)
        for (u32 i = 0; i < OSK_ARRAY_COUNT(k_page[0]) && k_page[cat][i] && n + 4 <= (int)OSK_ARRAY_COUNT(a); i++) {
            const int hidden = k_page[cat][i][0] == '-';
            const char *name = k_page[cat][i] + hidden;
            char fav[OSK_NAME_LEN];
            s32 v = osk_stat_get(name);
            for (u32 t = 1; t < OSK_ARRAY_COUNT(by_type); t++)
                if (!strcmp(name, by_type[t])) v = t == 6 && v > n_type[t] ? v : n_type[t]; /* (6: counted as they are done; saves from before 1.5 have only the quests) */
            for (u32 h = 0; h < OSK_ARRAY_COUNT(k_holds); h++)
                if (!strcmp(name, k_holds[h].name)) v = hold_bounty[h];
            if (!strcmp(name, "Quests Completed")) v = quests;
            if (hidden && !v) continue;
            a[n++] = swfm_str(name);
            a[n++] = stat_favorite(name, fav, sizeof fav) ? swfm_str(fav) : swf_num(v);
            a[n++] = swf_num(cat);
            a[n++] = swf_num(0);
        }
    swf_respond(W.p, id, n, a);
}

/* ---- saves ---- */
static int newer(const OskSaveHeader *a, const OskSaveHeader *b) {
    return a->save_index != b->save_index ? a->save_index > b->save_index : a->timestamp > b->timestamp;
}
/* Fills the movie's save list, newest first. Returns how many. */
u32 ui_swf_save_list(SwfVal list, int *slots) {
    u32 n = 0;
    for (int s = 0; s < OSK_SAVE_TOTAL_SLOTS; s++) {
        const OskSaveSlotInfo *si = osk_save_io_slot(s);
        if (!si || (!si->valid && !si->corrupt)) continue;
        u32 at = n++;
        while (at > 0 && si->valid && newer(&si->hdr, &osk_save_io_slot(slots[at - 1])->hdr)) slots[at] = slots[at - 1], at--;
        slots[at] = s;
    }
    for (u32 i = 0; i < n; i++) {
        const OskSaveSlotInfo *si = osk_save_io_slot(slots[i]);
        SwfVal e = swf_object(W.p);
        char place[96];
        if (slots[i] == OSK_SAVE_SLOT_QUICK) snprintf(place, sizeof place, "Quicksave");
        else if (osk_save_slot_is_auto(slots[i]))
            snprintf(place, sizeof place, "Autosave %d", slots[i] - OSK_SAVE_SLOT_AUTO_BASE + 1);
        else snprintf(place, sizeof place, "%.32s", si->valid && si->hdr.label[0] ? si->hdr.label : "Skyrim");
        swfm_sets(e, "text", place);
        swfm_setn(e, "fileNum",
                  (slots[i] == OSK_SAVE_SLOT_QUICK || osk_save_slot_is_auto(slots[i])) ? 0
                  : si->valid ? si->hdr.save_index % 1000u : (u32)slots[i]);
        swfm_setb(e, "corrupt", !si->valid);
        swfm_setb(e, "obsolete", 0);
        swf_push(W.p, list, e);
    }
    return n;
}
/* What the panel under the picture says about the highlighted save. */
void ui_swf_save_info(SwfVal e, int slot) {
    const OskSaveSlotInfo *si = osk_save_io_slot(slot);
    if (!si || !si->valid) return;
    char b[96];
    const char *name = osk_save_name(&si->hdr);
    swfm_sets(e, "name", name[0] ? name : "Prisoner");
    swfm_sets(e, "raceName", W.ctx->race_name ? W.ctx->race_name(osk_save_race(&si->hdr)) : "");
    swfm_setn(e, "level", osk_save_level(&si->hdr) ? osk_save_level(&si->hdr) : 1);
    const u32 min = (u32)(si->hdr.playtime_ms / 60000u);
    snprintf(b, sizeof b, "%ud.%uh.%um", (unsigned)(min / 1440u), (unsigned)(min / 60u % 24u), (unsigned)(min % 60u));
    swfm_sets(e, "playTime", b);
    swfm_date(b, sizeof b, si->hdr.game_hour, si->hdr.game_day);
    swfm_sets(e, "dateString", b);
}
static int s_save_img;
int ui_swf_save_shown(void) { return s_save_img; }
void ui_swf_save_picture(int slot) {
    if (s_save_img > 0) ui_swf_image_free(s_save_img);
    s_save_img = 0;
    const OskSaveSlotInfo *si = slot >= 0 ? osk_save_io_slot(slot) : NULL;
    if (!si || !si->valid) return;
    enum { MOST = 512 * 288 };
    const u64 t0 = osk_time_us();
    char path[320];
    OskSaveThumbHeader h;
    osk_save_slot_path(slot, path, sizeof path);
    u8 *px = (u8 *)malloc(MOST * 3), *rgba = NULL;
    if (px && osk_save_read_file_thumb(path, &h, px, MOST * 3, NULL) == OSK_OK && (u32)h.width * h.height <= MOST) {
        const u32 n = (u32)h.width * h.height * 4u;
        rgba = (u8 *)malloc(n);
        if (rgba && osk_save_thumb_to_rgba(&h, px, rgba, n)) {
            const SwfImage im = {h.width, h.height, 0, rgba};
            s_save_img = ui_swf_image(&im);
        }
        OSK_LOGI("save picture: slot %d %ux%u in %u us", slot, h.width, h.height, (unsigned)(osk_time_us() - t0));
    }
    free(rgba);
    free(px);
}
void ui_swf_save_picture_away(void) { ui_swf_save_picture(-1); }
static int free_slot(void) { /* an empty manual slot (1..64), else the oldest manual slot */
    int old = OSK_SAVE_MANUAL_FIRST;
    for (int s = OSK_SAVE_MANUAL_FIRST; s < OSK_SAVE_MANUAL_FIRST + OSK_SAVE_MANUAL_SLOTS; s++) {
        const OskSaveSlotInfo *si = osk_save_io_slot(s);
        if (!si || (!si->valid && !si->corrupt)) return s;
        if (newer(&osk_save_io_slot(old)->hdr, &si->hdr)) old = s;
    }
    return old;
}
static void save_load(int saving, SwfVal list) {
    J_.saving = saving;
    swf_set(W.p, list, "length", swf_num(0));
    J_.nslot = ui_swf_save_list(list, J_.slot);
    SwfVal yes = swf_bool(1);
    swf_delegate(W.p, "onSaveLoadBatchComplete", 1, &yes);
}

/* ---- settings ---- */
enum {
    OPT_INVERT = 1, OPT_LOOK, OPT_DIFFICULTY, OPT_FLOATING, OPT_HUD, OPT_CROSSHAIR, OPT_SUB_DIALOGUE, OPT_SUB_GENERAL,
    OPT_VOLUME,
    OPT_HUD_SIZE = OPT_VOLUME + 4, OPT_SUB_SIZE,
    OPT_SAVE_REST, OPT_SAVE_WAIT, OPT_SAVE_TRAVEL, OPT_SAVE_CHAR,
    OPT_FADE_ACTOR, OPT_FADE_ITEM, OPT_FADE_OBJECT, OPT_TALK_SIZE, OPT_FOV,
    OPT_SHADOWS, OPT_MODE, OPT_FPS, OPT_MOUNTAINS, OPT_CLOUDS, OPT_BRIGHT, OPT_EYE, OPT_SURVIVAL
};
/* issue #4: HUD and subtitle size sliders (0..1 on the slider = 1 .. the largest size) */
static f32 clamp01(f32 v) { return v < 0.f ? 0.f : v > 1.f ? 1.f : v; }
static double size_to_slider(f32 v, f32 max) { return v > 1.f ? (double)((v - 1.f) / (max - 1.f)) : 0.0; }
static f32 slider_to_size(double v, f32 max) { return 1.f + (f32)(v < 0 ? 0 : v > 1 ? 1 : v) * (max - 1.f); }
#define TALK_SIZE_RANGE (OSK_DIALOGUE_FONT_SCALE_MAX - OSK_DIALOGUE_FONT_SCALE_MIN)
static const struct { const char *text; double def; } k_volume[] = {
    {"$Master", 1.0}, {"$Music", 0.8}, {"$Effects", 1.0}, {"$Voice", 1.0},
};
/* "Save on Pause", a stepper: 5 to 60 minutes, then Disabled. */
static const u8 k_save_mins[] = {5, 10, 15, 30, 45, 60};
#define SAVE_STEPS ((int)OSK_ARRAY_COUNT(k_save_mins))
static int save_step(const OskUiSettings *s) {
    int i = 0;
    if (!s->autosave_character) return SAVE_STEPS;
    while (i + 1 < SAVE_STEPS && s->autosave_minutes > k_save_mins[i]) i++;
    return i;
}
static double opt_get(int id) {
    const OskUiSettings *s = osk_ui_settings();
    switch (id) {
    case OPT_INVERT: return s->invert_y != 0;
    case OPT_LOOK: return (double)s->look;
    case OPT_DIFFICULTY: return s->difficulty;
    case OPT_FLOATING: return s->floating_markers != 0;
    case OPT_HUD: return (double)s->hud_opacity;
    case OPT_CROSSHAIR: return s->crosshair != 0;
    case OPT_SUB_DIALOGUE: return s->subtitles_dialogue != 0;
    case OPT_SUB_GENERAL: return s->subtitles_general != 0;
    case OPT_VOLUME: return (double)s->master_volume;
    case OPT_VOLUME + 1: return (double)s->music_volume;
    case OPT_VOLUME + 2: return (double)s->effects_volume;
    case OPT_VOLUME + 3: return (double)s->voice_volume;
    case OPT_HUD_SIZE: return size_to_slider(s->hud_scale, OSK_HUD_SCALE_MAX);
    case OPT_SUB_SIZE: return size_to_slider(s->subtitle_scale, OSK_HUD_SUBTITLE_SCALE_MAX);
    case OPT_TALK_SIZE: return (double)((osk_ui_dialogue_font_scale() - OSK_DIALOGUE_FONT_SCALE_MIN) / TALK_SIZE_RANGE);
    case OPT_FOV: return s->fov > OSK_FOV_MIN ? (double)((s->fov - OSK_FOV_MIN) / (OSK_FOV_MAX - OSK_FOV_MIN)) : 0.0;
    case OPT_SAVE_REST: return s->autosave_rest != 0;
    case OPT_SAVE_WAIT: return s->autosave_wait != 0;
    case OPT_SAVE_TRAVEL: return s->autosave_travel != 0;
    case OPT_SAVE_CHAR: return save_step(s);
    case OPT_FADE_ACTOR: return (double)s->fade_actor;
    case OPT_FADE_ITEM: return (double)s->fade_item;
    case OPT_FADE_OBJECT: return (double)s->fade_object;
    case OPT_SHADOWS: return !s->no_shadows;
    case OPT_MODE: return s->mode == 1 ? 0 : s->mode == 2 ? 2 : 1; /* the row's order */
    case OPT_FPS: return s->fps_counter != 0;
    case OPT_MOUNTAINS: return s->fine_mountains;
    case OPT_CLOUDS: return s->mountain_clouds != 0;
    case OPT_BRIGHT: return (double)s->brightness;
    case OPT_EYE: return (double)s->eye_swing;
    case OPT_SURVIVAL: return W.ctx && W.ctx->survival;
    default: return 0;
    }
}
static void opt_set(int id, double v) {
    OskUiSettings *s = osk_ui_settings();
    const f32 f = clamp01((f32)v);
    switch (id) {
    case OPT_INVERT: s->invert_y = v != 0; break;
    case OPT_LOOK: s->look = f; break;
    case OPT_DIFFICULTY: s->difficulty = (int)v < 0 ? 0 : (int)v > 5 ? 5 : (int)v; break;
    case OPT_FLOATING: s->floating_markers = v != 0; break;
    case OPT_HUD: s->hud_opacity = f; break;
    case OPT_CROSSHAIR: s->crosshair = v != 0; break;
    case OPT_SUB_DIALOGUE: s->subtitles_dialogue = v != 0; break;
    case OPT_SUB_GENERAL: s->subtitles_general = v != 0; break;
    case OPT_VOLUME: s->master_volume = f; break;
    case OPT_VOLUME + 1: s->music_volume = f; break;
    case OPT_VOLUME + 2: s->effects_volume = f; break;
    case OPT_VOLUME + 3: s->voice_volume = f; break;
    case OPT_HUD_SIZE: s->hud_scale = slider_to_size(v, OSK_HUD_SCALE_MAX); break;
    case OPT_SUB_SIZE: s->subtitle_scale = slider_to_size(v, OSK_HUD_SUBTITLE_SCALE_MAX); break;
    case OPT_TALK_SIZE: osk_ui_set_dialogue_font_scale(OSK_DIALOGUE_FONT_SCALE_MIN + f * TALK_SIZE_RANGE); break;
    case OPT_FOV: s->fov = f > 0.f ? OSK_FOV_MIN + f * (OSK_FOV_MAX - OSK_FOV_MIN) : 0.f; break;
    case OPT_SAVE_REST: s->autosave_rest = v != 0; break;
    case OPT_SAVE_WAIT: s->autosave_wait = v != 0; break;
    case OPT_SAVE_TRAVEL: s->autosave_travel = v != 0; break;
    case OPT_SAVE_CHAR:
        s->autosave_character = v < SAVE_STEPS;
        if (s->autosave_character) s->autosave_minutes = k_save_mins[v > 0 ? (int)v : 0];
        break;
    case OPT_FADE_ACTOR: s->fade_actor = f; break;
    case OPT_FADE_ITEM: s->fade_item = f; break;
    case OPT_FADE_OBJECT: s->fade_object = f; break;
    case OPT_SHADOWS: s->no_shadows = v == 0; break;
    case OPT_MODE: s->mode = v < 0.5 ? 1 : v < 1.5 ? 0 : 2; break;
    case OPT_FPS: s->fps_counter = v != 0; break;
    case OPT_MOUNTAINS: s->fine_mountains = v != 0; break;
    case OPT_CLOUDS: s->mountain_clouds = v != 0; break;
    case OPT_BRIGHT: s->brightness = f; break;
    case OPT_EYE: s->eye_swing = f; break;
    case OPT_SURVIVAL: if (W.ctx && W.ctx->set_survival) W.ctx->set_survival(v != 0); break; /* (kept in the save, not with the settings) */
    default: return;
    }
    if (W.out) W.out->ev.action = OSK_UI_ACT_OPTIONS_CHANGED;
}
static int opt_name_eq(const char *a, const char *b) {
    if (!a || !b) return 0;
    if (!strcmp(a, b)) return 1;
    if (a[0] == '$') a++;
    if (b[0] == '$') b++;
    return !strcmp(a, b);
}
static int list_has_text(SwfVal list, const char *want, SwfVal *at) {
    const int n = (int)swf_tonum(W.p, swf_get(W.p, list, "length"));
    for (int i = 0; i < n; i++) {
        char key[8];
        snprintf(key, sizeof key, "%d", i);
        SwfVal e = swf_get(W.p, list, key);
        const char *t = swf_tostr(W.p, swf_get(W.p, e, "text"));
        if (opt_name_eq(t, want)) {
            if (at) *at = e;
            return 1;
        }
    }
    return 0;
}
static void ensure_opt(SwfVal list, const char *text, int movie_type, int id, double def) {
    SwfVal e;
    const int there = list_has_text(list, text, &e); /* (the Special Edition's movie has its Survival Mode row, and drops it without an ID) */
    if (!there) {
        e = swf_object(W.p);
        swfm_sets(e, "text", text);
        swfm_setn(e, "movieType", movie_type);
    }
    swfm_setn(e, "ID", id);
    swfm_setn(e, "value", opt_get(id));
    swfm_setn(e, "defaultVal", def);
    if (!there) swf_push(W.p, list, e);
}
/* One that steps through the words of `step` (the movie's list has an entry's own "options" shown). */
static void ensure_steps(SwfVal list, const char *text, const char *const *step, u32 n, int id, double def) {
    if (list_has_text(list, text, NULL)) return;
    ensure_opt(list, text, 1, id, def);
    char key[12];
    snprintf(key, sizeof key, "%d", (int)swf_tonum(W.p, swf_get(W.p, list, "length")) - 1);
    SwfVal o = swf_array(W.p);
    for (u32 i = 0; i < n; i++) swf_push(W.p, o, swfm_str(step[i]));
    swf_set(W.p, swf_get(W.p, list, key), "options", o);
}
static void options(SwfVal list) { /* the movie drops the rows that get no ID */
    static const struct { const char *text; int id; double def; } k[] = {
        {"$Invert Y", OPT_INVERT, 0}, {"$Look Sensitivity", OPT_LOOK, 0.5}, {"$Difficulty", OPT_DIFFICULTY, 2},
        {"$Show Floating Markers", OPT_FLOATING, 1}, {"$HUD Opacity", OPT_HUD, 1}, {"$Crosshair", OPT_CROSSHAIR, 1},
        {"$Dialogue Subtitles", OPT_SUB_DIALOGUE, 0}, {"$General Subtitles", OPT_SUB_GENERAL, 0},
        {"$Brightness", OPT_BRIGHT, 0.5},
        {"$Master", OPT_VOLUME, 1}, {"$Music", OPT_VOLUME + 1, 0.8}, {"$Effects", OPT_VOLUME + 2, 1}, {"$Voice", OPT_VOLUME + 3, 1},
        {"$Save on Rest", OPT_SAVE_REST, 1}, {"$Save on Wait", OPT_SAVE_WAIT, 1},
        {"$Save on Travel", OPT_SAVE_TRAVEL, 1}, {"$Save on Pause", OPT_SAVE_CHAR, 2},
        {"$Actor Fade", OPT_FADE_ACTOR, 1}, {"$Item Fade", OPT_FADE_ITEM, 1}, {"$Object Fade", OPT_FADE_OBJECT, 1},
    };
    const int n = (int)swf_tonum(W.p, swf_get(W.p, list, "length"));
    for (int i = 0; i < n; i++) {
        char key[8];
        snprintf(key, sizeof key, "%d", i);
        SwfVal e = swf_get(W.p, list, key);
        const char *t = swf_tostr(W.p, swf_get(W.p, e, "text"));
        for (u32 j = 0; j < OSK_ARRAY_COUNT(k); j++)
            if (opt_name_eq(t, k[j].text)) {
                swfm_setn(e, "ID", k[j].id);
                swfm_setn(e, "value", opt_get(k[j].id));
                swfm_setn(e, "defaultVal", k[j].def);
            }
    }
}
static void audio_options(SwfVal list) {
    options(list);
    for (int i = 0; i < (int)OSK_ARRAY_COUNT(k_volume); i++)
        ensure_opt(list, k_volume[i].text, 0, OPT_VOLUME + i, k_volume[i].def);
}
static void performance_options(SwfVal list) {
    static const char *const mode[] = {"Visuals", "Performance", "Battery"};
    ensure_opt(list, "FPS Counter", 2, OPT_FPS, 0);
    ensure_steps(list, "Graphics Mode", mode, OSK_ARRAY_COUNT(mode), OPT_MODE, 1);
    ensure_opt(list, "Shadows", 2, OPT_SHADOWS, 1);
    ensure_opt(list, "Distant Mountains", 2, OPT_MOUNTAINS, 1);
    ensure_opt(list, "Mountain Clouds", 2, OPT_CLOUDS, 0);
}
/* The movie's page of settings has three rows and knows what each opens. A fourth, Performance: the list gets one more line, and
 * the page's own handler, which opens whatever is in the options' list for a row it does not know, finds ours in there. */
static SwfVal settings_press(SwfPlayer *p, SwfVal page, int argc, const SwfVal *argv) {
    if ((int)swf_tonum(p, swf_get(p, swf_get(p, page, "SettingsList"), "selectedIndex")) == J_.performance) {
        SwfVal rows = swf_array(p);
        performance_options(rows);
        swf_set(p, swf_path(p, SYSTEM ".OptionsListsPanel.OptionsLists.List_mc"), "entryList", rows);
    }
    return swf_method(p, page, "onOwnCategoryPress", argc, argv);
}
static void performance_page(void) {
    const SwfVal page = swf_path(W.p, SYSTEM), list = swf_get(W.p, page, "SettingsList"), rows = swf_get(W.p, list, "entryList");
    const SwfVal press = swf_get(W.p, page, "onSettingsCategoryPress"), options = swf_path(W.p, SYSTEM ".OptionsListsPanel.OptionsLists.List_mc");
    const int n = rows.t == SWF_OBJ ? (int)swf_tonum(W.p, swf_get(W.p, rows, "length")) : 0;
    J_.performance = 0;
    if (n < 1 || press.t != SWF_OBJ || options.t != SWF_OBJ) return;
    char line[16], next[16];
    snprintf(line, sizeof line, "Entry%d", n - 1), snprintf(next, sizeof next, "Entry%d", n);
    const SwfVal last = swf_get(W.p, list, line);
    if (last.t == SWF_OBJ && swf_get(W.p, list, next).t != SWF_OBJ) {
        const SwfVal a[2] = {swf_string(W.p, next), swf_method(W.p, list, "getNextHighestDepth", 0, NULL)};
        swf_method(W.p, last, "duplicateMovieClip", 2, a);
        const SwfVal more = swf_get(W.p, list, next);
        if (more.t == SWF_OBJ) {
            swfm_setn(more, "clipIndex", n);
            swfm_setn(list, "iMaxItemsShown", n + 1);
            swfm_setn(list, "fListHeight", swf_tonum(W.p, swf_get(W.p, list, "fListHeight")) * (n + 1) / n);
            const SwfVal border = swf_get(W.p, list, "border"); /* where it takes that from again */
            if (border.t == SWF_OBJ) swfm_setn(border, "_height", swf_tonum(W.p, swf_get(W.p, border, "_height")) * (n + 1) / n);
        }
    }
    SwfVal e = swf_object(W.p);
    swfm_sets(e, "text", "Performance");
    swf_push(W.p, rows, e);
    swf_method(W.p, list, "InvalidateData", 0, NULL);
    swf_set(W.p, page, "onOwnCategoryPress", press);
    swf_set(W.p, page, "onSettingsCategoryPress", swf_func(W.p, settings_press));
    J_.performance = n;
}
/* The display page with fade sliders + this port's own HUD/subtitle size rows. */
static void display_options(SwfVal list) {
    options(list);
    ensure_opt(list, "$Actor Fade", 0, OPT_FADE_ACTOR, 1);
    ensure_opt(list, "$Item Fade", 0, OPT_FADE_ITEM, 1);
    ensure_opt(list, "$Object Fade", 0, OPT_FADE_OBJECT, 1);
    ensure_opt(list, "Eye Adaptation", 0, OPT_EYE, (double)OSK_EYE_SWING_DEFAULT);
    ensure_opt(list, "Field of View", 0, OPT_FOV, 0);
    if (!J_.performance) performance_options(list);
    ensure_opt(list, "HUD Size", 0, OPT_HUD_SIZE, 0);
    ensure_opt(list, "Subtitle Size", 0, OPT_SUB_SIZE, 0);
    ensure_opt(list, "Dialogue Text Size", 0, OPT_TALK_SIZE,
               (double)((OSK_DIALOGUE_FONT_SCALE_DEFAULT - OSK_DIALOGUE_FONT_SCALE_MIN) / TALK_SIZE_RANGE));
}
static const char *const k_stick[2] = {"Move", "Look"};
static const char *stick_name(int i) { return i == (osk_ui_settings()->swap_sticks != 0) ? "PS3_LS" : "PS3_RS"; }
static void mappings(SwfVal list) {
    /* the sticks first: they can only change places. (The game has no words for them: only where it speaks English.) */
    for (int i = 0; i < 2 && !strcmp(osk_say("Create"), "Create"); i++) {
        SwfVal e = swf_object(W.p);
        swfm_sets(e, "text", k_stick[i]), swfm_sets(e, "buttonName", stick_name(i)), swfm_setn(e, "sortIndex", i);
        swf_push(W.p, list, e);
    }
    for (int i = 0; i < OSK_ACT_ALL; i++) {
        SwfVal e = swf_object(W.p);
        swfm_sets(e, "text", osk_ui_controls_action_name(i));
        swfm_sets(e, "buttonName", osk_ui_controls_button_name(osk_ui_controls_button(i)));
        swfm_setn(e, "sortIndex", i + 2);
        swfm_setn(e, "actionID", i);
        swf_push(W.p, list, e);
    }
}

#define MAPPINGS SYSTEM ".InputMappingPanel.List_mc"
/* The movie has pictures of buttons only: a touch half is written out beside its action, and an action without a button has none
 * (the movie's own for a key it does not know is "???"). It makes a row's picture anew whenever the list moves. */
static void mapping_rows(void) {
    const SwfVal list = swf_path(W.p, MAPPINGS), entries = swf_get(W.p, list, "entryList");
    for (int i = 0; i < 12; i++) {
        char row[16], at[16];
        snprintf(row, sizeof row, "Entry%d", i);
        const SwfVal clip = swf_get(W.p, list, row);
        if (clip.t != SWF_OBJ) return;
        const SwfVal art = swf_get(W.p, clip, "ButtonArt"), label = swf_get(W.p, clip, "textField"), index = swf_get(W.p, clip, "itemIndex");
        SwfVal said = swf_get(W.p, clip, "touchHalf");
        const char *word = "";
        if (index.t == SWF_NUM) {
            snprintf(at, sizeof at, "%d", (int)index.n);
            const SwfVal e = swf_get(W.p, entries, at), id = e.t == SWF_OBJ ? swf_get(W.p, e, "actionID") : swf_undef();
            const u32 b = id.t == SWF_NUM ? osk_ui_controls_button((int)id.n) : 0;
            if (id.t == SWF_NUM && (!b || (b & OSK_BTN_TOUCH)) && art.t == SWF_OBJ) swf_set(W.p, art, "_visible", swf_bool(0));
            word = osk_ui_controls_touch_name(b);
        }
        if (said.t != SWF_OBJ) {
            if (!word[0] || label.t != SWF_OBJ) continue;
            const SwfVal a[6] = {swf_string(W.p, "touchHalf"), swf_method(W.p, clip, "getNextHighestDepth", 0, NULL), swf_num(208),
                                 swf_get(W.p, label, "_y"), swf_num(300), swf_get(W.p, label, "_height")};
            swf_method(W.p, clip, "createTextField", 6, a);
            said = swf_get(W.p, clip, "touchHalf");
            if (said.t != SWF_OBJ) continue;
        }
        const SwfVal f = swf_method(W.p, label, "getTextFormat", 0, NULL);
        swf_set(W.p, said, "text", swf_string(W.p, word));
        if (f.t == SWF_OBJ) swf_set(W.p, f, "align", swf_string(W.p, "left")), swf_method(W.p, said, "setTextFormat", 1, &f);
        swf_set(W.p, said, "_alpha", swf_get(W.p, label, "_alpha"));
    }
}
/* A button was given away, maybe swapped with another action: the list's entries are the game's to change. */
static void mappings_changed(void) {
    const SwfVal list = swf_path(W.p, MAPPINGS), entries = swf_get(W.p, list, "entryList");
    for (int i = 0; i < OSK_ACT_ALL + 2; i++) {
        char at[16];
        snprintf(at, sizeof at, "%d", i);
        const SwfVal e = entries.t == SWF_OBJ ? swf_get(W.p, entries, at) : swf_undef(), id = e.t == SWF_OBJ ? swf_get(W.p, e, "actionID") : swf_undef();
        if (id.t == SWF_NUM) swfm_sets(e, "buttonName", osk_ui_controls_button_name(osk_ui_controls_button((int)id.n)));
        else if (e.t == SWF_OBJ && i < 2) swfm_sets(e, "buttonName", stick_name(i));
    }
    if (list.t == SWF_OBJ) swf_method(W.p, list, "UpdateList", 0, NULL);
}

static int find_action_by_name(const char *name) {
    if (!name) return -1;
    for (int i = 0; i < OSK_ACT_ALL; i++)
        if (opt_name_eq(name, osk_ui_controls_action_name(i))) return i;
    for (int i = 0; i < 2; i++)
        if (opt_name_eq(name, k_stick[i])) return OSK_ACT_ALL + i;
    return -1;
}

int ui_journal_remapping(void) { return J_.remapping && ui_swf.menu == &swf_menu_journal; }

/* ---- the menu ---- */
static void journal_open(void) {
    J_.mapped = J_.clearing = 0;
    ui_swf_sound("UIJournalOpen");
    SwfVal plat[2] = {swf_num(3), swf_bool(0)};
    swfm_call(J ".SetPlatform", 2, plat);
    swfm_call(J ".InitExtensions", 0, NULL);
    performance_page();
    SwfVal a[2] = {swf_num(J_.tab), swf_bool(0)};
    swf_delegate(W.p, "RestoreSavedSettings", 2, a);
}
static int row_slot(int row) { return row >= 0 && row < (int)J_.nslot ? J_.slot[row] : -1; }
static void set_disabled(SwfVal e, int off) {
    if (e.t == SWF_OBJ) swfm_setb(e, "disabled", off);
}
static void journal_request(const char *n, SwfVal id, int argc, const SwfVal *argv) {
    const SwfVal a0 = argc ? argv[0] : swf_undef();
    if (!strcmp(n, "RequestPlayerInfo")) {
        char date[96];
        const u32 level = today(date, sizeof date);
        const OskPlayerSkills *sk = W.ctx->skills;
        SwfVal a[3] = {swfm_str(date), swf_num(level), swf_num(sk ? 100.0 * (double)osk_skills_level_progress(sk) : 0)};
        swf_respond(W.p, id, 3, a);
    } else if (!strcmp(n, "RequestQuestsData")) {
        quests_data(id, a0);
    } else if (!strcmp(n, "RequestObjectivesData")) {
        objectives();
    } else if (!strcmp(n, "ToggleQuestActiveStatus") && argc) {
        const u32 q = (u32)swf_tonum(W.p, a0);
        const int on = !osk_quest_active(W.ctx->quests, q);
        osk_quest_set_active(W.ctx->quests, q, on);
        SwfVal v = swf_bool(on);
        swf_respond(W.p, id, 1, &v);
    } else if (!strcmp(n, "ToggleShowMiscObjectives")) {
        J_.show_misc = (u8)swf_tobool(W.p, a0);
    } else if (!strcmp(n, "ShowTargetOnMap")) {
        const u32 t = (u32)swf_tonum(W.p, a0);
        OskQuestTarget q;
        if (t < J_.ntarget && osk_quest_objective_targets(W.ctx->quests, J_.target[t].quest, J_.target[t].objective, &q, 1)) {
            u32 door;
            const f32 *at = ui_map_quest_at(&q, &door);
            if (at) ui_map_look_at(at);
            swfm_go(OSK_UI_MAP);
        }
    } else if (!strcmp(n, "updateStats")) {
        stats(id);
    } else if (!strcmp(n, "SetVersionText")) {
        SwfVal v = swfm_str(W.ctx && W.ctx->version ? W.ctx->version : "OpenSK-Vita");
        if (a0.t == SWF_OBJ) { /* the movie has it dark grey, at a third and 8 pixels high: not to be read on a Vita */
            swf_method(W.p, a0, "SetText", 1, &v);
            swf_set(W.p, a0, "textColor", swf_num(0xB0B0B0));
            swf_set(W.p, a0, "_alpha", swf_num(300));
            swf_set(W.p, a0, "_xscale", swf_num(135)), swf_set(W.p, a0, "_yscale", swf_num(135));
            swf_set(W.p, a0, "_y", swf_num(swf_tonum(W.p, swf_get(W.p, a0, "_y")) - 8));
        }
    } else if (!strcmp(n, "SetSaveDisabled")) {
        for (int i = 0; i < argc; i++) { /* save and load; the Special Edition has a quicksave before them and its downloads after */
            SwfVal t = argv[i].t == SWF_OBJ ? swf_get(W.p, argv[i], "text") : swf_undef();
            const char *row = t.t == SWF_STR ? swf_tostr(W.p, t) : "";
            if (!strcmp(row, "$SAVE") || !strcmp(row, "$QUICKSAVE")) set_disabled(argv[i], W.ctx->io_busy);
            else if (!strcmp(row, "$LOAD")) set_disabled(argv[i], osk_save_io_latest() < 0);
            else if (!strcmp(row, "$INSTALLED CONTENT")) set_disabled(argv[i], 1);
        }
        /* A line of the movie that has shown such an entry stays grey under the next one, unless that says it can be chosen. */
        const SwfVal rows = swf_path(W.p, SYSTEM ".CategoryList.entryList");
        const int nrow = rows.t == SWF_OBJ ? (int)swf_tonum(W.p, swf_get(W.p, rows, "length")) : 0;
        for (int i = 0; i < nrow; i++) {
            char key[12];
            snprintf(key, sizeof key, "%d", i);
            const SwfVal e = swf_get(W.p, rows, key);
            if (e.t == SWF_OBJ && swf_get(W.p, e, "disabled").t == SWF_UNDEF) set_disabled(e, 0);
        }
    } else if (!strcmp(n, "QuickSave")) {
        if (W.out) W.out->ev = (OskUiEvent){OSK_UI_ACT_SAVE, OSK_SAVE_SLOT_QUICK};
    } else if (!strcmp(n, "SAVE") || !strcmp(n, "LOAD")) {
        save_load(n[0] == 'S', a0);
    } else if (!strcmp(n, "PopulateCharacterList")) {
        J_.characters = 1;
    } else if (!strcmp(n, "PrepSaveGameScreenshot") && argc > 1) {
        const int s = row_slot((int)swf_tonum(W.p, a0));
        if (s >= 0) ui_swf_save_info(argv[1], s);
        ui_swf_save_picture(s);
        swf_delegate(W.p, "ScreenshotReady", 0, NULL);
    } else if (!strcmp(n, "SaveGame")) { /* row 0 of the movie's list is "new save" */
        const int row = (int)swf_tonum(W.p, a0), s = row <= 0 ? free_slot() : row_slot(row - 1);
        if (W.out && s >= 0) W.out->ev = (OskUiEvent){OSK_UI_ACT_SAVE, s};
    } else if (!strcmp(n, "IsOKtoLoad")) {
        swf_delegate(W.p, "ConfirmOKToLoad", 0, NULL);
    } else if (!strcmp(n, "LoadGame")) {
        const int s = row_slot((int)swf_tonum(W.p, a0));
        const OskSaveSlotInfo *si = s >= 0 ? osk_save_io_slot(s) : NULL;
        if (W.out && si && si->valid) W.out->ev = (OskUiEvent){OSK_UI_ACT_LOAD, s};
        else swf_delegate(W.p, "BackOutFromLoadGame", 0, NULL);
    } else if (!strcmp(n, "DeleteSave")) {
        const int row = (int)swf_tonum(W.p, a0), s = row_slot(row);
        if (s >= 0 && osk_save_io_delete(s) == OSK_OK) {
            for (u32 i = (u32)row; i + 1 < J_.nslot; i++) J_.slot[i] = J_.slot[i + 1];
            J_.nslot--;
        }
    } else if (!strcmp(n, "RequestIsOnPC")) {
        SwfVal no = swf_bool(0);
        swf_respond(W.p, id, 1, &no);
    } else if (!strcmp(n, "QuitToMainMenu")) {
        swfm_go(OSK_UI_TITLE);
        if (W.out) W.out->ev.action = OSK_UI_ACT_QUIT_TITLE;
    } else if (!strcmp(n, "RequestGameplayOptions")) {
        options(a0);
        if (W.ctx->survival_allowed) ensure_opt(a0, "$Survival Mode", 2, OPT_SURVIVAL, 0);
    } else if (!strcmp(n, "RequestDisplayOptions")) {
        display_options(a0);
    } else if (!strcmp(n, "RequestAudioOptions")) {
        audio_options(a0);
    } else if (!strcmp(n, "OptionChange") && argc > 1) {
        opt_set((int)swf_tonum(W.p, a0), swf_tonum(W.p, argv[1]));
    } else if (!strcmp(n, "SaveSettings") || !strcmp(n, "SaveControls")) {
        if (W.out) W.out->ev.action = OSK_UI_ACT_OPTIONS_CHANGED;
        swf_delegate(W.p, "SettingsSaved", 0, NULL);
    } else if (!strcmp(n, "RequestInputMappings")) {
        mappings(a0);
        J_.mapped = 1;
    } else if (!strcmp(n, "StartRemapMode")) {
        int act = -1;
        if (argc > 0) {
            if (argv[0].t == SWF_STR) act = find_action_by_name(swf_tostr(W.p, argv[0]));
            else if (argv[0].t == SWF_NUM) {
                int idx = (int)swf_tonum(W.p, argv[0]);
                act = idx >= 2 ? idx - 2 : idx;
            }
        }
        if (act >= 0 && act < OSK_ACT_ALL + 2) {
            J_.remapping = 1;
            J_.remap_action = act;
        } else {
            SwfVal no = swf_bool(0);
            swf_delegate(W.p, "FinishRemapMode", 1, &no);
        }
    } else if (!strcmp(n, "ResetControlsToDefaults")) { /* the movie empties its list next and asks for the new one */
        osk_ui_controls_reset();
        if (W.out) W.out->ev.action = OSK_UI_ACT_OPTIONS_CHANGED;
    } else if (!strcmp(n, "PopulateHelpTopics")) {
        char title[OSK_NAME_LEN];
        for (u32 i = 0, k = osk_ui_help_count(); i < k; i++)
            if (a0.t == SWF_OBJ && osk_ui_help_topic(i, title, sizeof title, NULL, 0)) {
                SwfVal e = swf_object(W.p);
                swfm_sets(e, "text", title);
                swfm_setn(e, "index", i);
                swf_push(W.p, a0, e);
            }
    } else if (!strcmp(n, "RequestHelpText") && argc > 2) { /* a topic: its title's and its text's fields */
        static char title[OSK_NAME_LEN], text[OSK_UI_HELP_TEXT];
        if (osk_ui_help_topic((u32)swf_tonum(W.p, a0), title, sizeof title, text, sizeof text)) {
            swf_set(W.p, argv[1], "text", swfm_str(title));
            swf_set(W.p, argv[2], "text", swfm_str(text));
        }
    } else if (!strcmp(n, "CloseMenu")) {
        J_.remapping = 0;
        J_.tab = (int)swf_tonum(W.p, a0);
        if (argc > 1 && argv[1].t == SWF_NUM) J_.quest = (u32)argv[1].n;
        if (W.out && !W.out->done) swfm_go(OSK_UI_NONE);
    }
}
static int journal_buttons(u32 pressed) {
    if (J_.remapping) {
        const int stick = J_.remap_action - OSK_ACT_ALL; /* 0 = walking, 1 = looking: the stick that is pushed is the one for it */
        if (stick >= 0 && W.in) {
            const int left = W.in->lx * W.in->lx + W.in->ly * W.in->ly > 0.5f, right = W.in->rx * W.in->rx + W.in->ry * W.in->ry > 0.5f;
            if (left != right) {
                osk_ui_settings()->swap_sticks = stick == left;
                J_.remapping = 0;
                if (W.out) W.out->ev.action = OSK_UI_ACT_OPTIONS_CHANGED;
                const SwfVal a[2] = {swf_bool(1), swfm_str(stick_name(stick))};
                mappings_changed();
                swf_delegate(W.p, "FinishRemapMode", 2, a);
                return 1;
            }
        }
        if (!pressed) return 1;
        if (pressed & OSK_BTN_START) {
            /* Cancel remap mode without changing binding */
            J_.remapping = 0;
            SwfVal no = swf_bool(0);
            swf_delegate(W.p, "FinishRemapMode", 1, &no);
            return 1;
        }
        if (stick >= 0) return 1;
        int ok = osk_ui_controls_remap(J_.remap_action, pressed);
        J_.remapping = 0;
        if (ok && W.out) W.out->ev.action = OSK_UI_ACT_OPTIONS_CHANGED;
        SwfVal a[2] = {swf_bool(ok), swfm_str(ok ? osk_ui_controls_button_name(osk_ui_controls_button(J_.remap_action)) : "")};
        if (ok) mappings_changed();
        swf_delegate(W.p, "FinishRemapMode", ok ? 2 : 1, a);
        return 1;
    }
    if (J_.clearing && pressed & OSK_BTN_SQUARE) {
        const SwfVal at = swf_get(W.p, swf_path(W.p, MAPPINGS ".selectedEntry"), "actionID");
        const int ok = at.t == SWF_NUM && osk_ui_controls_clear((int)at.n);
        if (ok && W.out) W.out->ev.action = OSK_UI_ACT_OPTIONS_CHANGED;
        if (ok) mappings_changed();
        const SwfVal a[2] = {swf_bool(ok), swfm_str("UnknownKey")}; /* (the sticks and the journal: "That button is reserved.") */
        swf_delegate(W.p, "FinishRemapMode", ok ? 2 : 1, a);
        return 1;
    }
    if (pressed & OSK_BTN_START) {
        swf_delegate(W.p, "StartCloseMenu", 0, NULL);
        return 1;
    }
    return 0;
}
/* The movie's bottom bar says what TRIANGLE does in the controls' list; its last place is free there: the second, of the Special Edition's
 * three (the second is $Cancel) the third. */
static void clear_button(void) {
    const SwfVal page = swf_path(W.p, SYSTEM), bar = swf_get(W.p, page, "BottomBar_mc");
    const int up = bar.t == SWF_OBJ && (int)swfm_getn(SYSTEM ".iCurrentState") == 6; /* INPUT_MAPPING_STATE */
    if (up == J_.clearing) return;
    J_.clearing = up;
    const SwfVal place = swf_num(swf_get(W.p, bar, "GamePadButton3_mc").t == SWF_OBJ ? 3 : 2);
    if (up) {
        const SwfVal art = swf_object(W.p), a[3] = {place, swfm_str(osk_say("Clear")), art};
        swfm_sets(art, "PCArt", "PS3_X"), swfm_sets(art, "XBoxArt", "360_X"), swfm_sets(art, "PS3Art", "PS3_X");
        swf_method(W.p, bar, "SetButtonInfo", 3, a);
    }
    const SwfVal v[3] = {place, swf_bool(up), swf_num(100)};
    swf_method(W.p, bar, "SetButtonVisibility", 3, v);
}
static void journal_tick(f32 dt) {
    if (J_.mapped) mapping_rows(), clear_button();
    if (J_.characters) { /* the Special Edition's step of choosing whose saves: through it and back to all of them */
        const int at = (int)swfm_getn(SYSTEM ".iCurrentState");
        SwfVal yes = swf_bool(1);
        if (J_.characters == 1 && at == 16) J_.characters = 2, swf_delegate(W.p, "onFillCharacterListComplete", 1, &yes);
        else if (at == 17) J_.characters = 0, save_load(0, swf_path(W.p, SYSTEM ".SaveLoadListHolder.List_mc.entryList"));
        else if (at == 0) J_.characters = 0; /* left */
    }
    const f32 y = W.in ? W.in->ry : 0;
    if (y > -0.5f && y < 0.5f) J_.shot_t = 0;
    else if ((J_.shot_t -= dt) <= 0) {
        J_.shot_t = 0.15f;
        SwfVal a[2] = {swf_num(0), swf_num(y)};
        swf_delegate(W.p, "onRightStickInput", 2, a);
    }
}
const SwfMenu swf_menu_journal = {journal_open, journal_request, journal_buttons, journal_tick, ui_swf_save_picture_away, NULL};
