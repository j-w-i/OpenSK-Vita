/* quest_journal: quests, general statistics and the system page (save, load, settings, controls, quit). */
#include <stdio.h>
#include <string.h>

#include "game/rec_lookup.h"
#include "hud/hud.h"
#include "game/skills.h"
#include "game/stats.h"
#include "inventory/inventory.h"
#include "quest/quest.h"
#include "ui/ui_swf_int.h"

#define W ui_swf
#define J "QuestJournalFader.Menu_mc"
#define QUESTS J ".QuestsFader.Page_mc"
#define SAVES J ".SystemFader.Page_mc.SaveLoadPanel"
#define MAX_Q 768
#define MAX_T 48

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
    int saving;
    f32 shot_t;
    /* Real interactive controls remapping state */
    int remapping;
    int remap_action;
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
        char title[96];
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
    OskUiJournalObjective o[16];
    u32 n = osk_ui_journal_objectives(qs, quest, o, OSK_ARRAY_COUNT(o));
    for (u32 i = n; i-- > 0;) { /* the newest first */
        if (misc && (o[i].state & (OSK_QOBJ_COMPLETED | OSK_QOBJ_FAILED))) continue;
        char text[256];
        osk_quest_objective_text(qs, quest, o[i].index, text, sizeof text);
        SwfVal e = swf_object(W.p);
        swfm_sets(e, "text", text);
        swfm_setn(e, "formID", quest);
        swfm_setn(e, "instance", 0);
        swfm_setb(e, "active", misc && osk_quest_active(qs, quest));
        swfm_setb(e, "completed", (o[i].state & OSK_QOBJ_COMPLETED) != 0);
        swfm_setb(e, "failed", (o[i].state & OSK_QOBJ_FAILED) != 0);
        OskQuestTarget t[1];
        if (!(o[i].state & (OSK_QOBJ_COMPLETED | OSK_QOBJ_FAILED)) && J_.ntarget < MAX_T && osk_quest_objective_targets(qs, quest, o[i].index, t, 1)) {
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
    if (J_.ntarget > MAX_T - 16) J_.ntarget = 0;
    char text[1600] = " ";
    if (!quest) {
        for (u32 i = 0; i < J_.nmisc; i++) add_objectives(list, J_.misc[i], 1);
    } else {
        add_objectives(list, quest, 0);
        u32 off = osk_quest_journal_entry(qs, quest);
        OskRecLookup strl;
        static char raw[1600];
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

static void stats(SwfVal id) {
    OskQuestSys *qs = W.ctx->quests;
    static const char *const by_type[] = {NULL, "Main Quests Completed", "College of Winterhold Quests Completed", "Thieves' Guild Quests Completed",
                                          "The Dark Brotherhood Quests Completed", "The Companions Quests Completed", "Misc Objectives Completed",
                                          "Daedric Quests Completed", "Side Quests Completed", "Civil War Quests Completed"};
    static const struct { const char *name; u32 faction; } k_holds[] = {
        {"Eastmarch Bounty", 0x000267E3u},   {"Falkreath Bounty", 0x00028170u},
        {"Haafingar Bounty", 0x00029DB0u},   {"Hjaalmarch Bounty", 0x0002816Du},
        {"The Pale Bounty", 0x0002816Eu},    {"The Reach Bounty", 0x0002816Cu},
        {"The Rift Bounty", 0x0002816Bu},    {"Whiterun Bounty", 0x000267EAu},
        {"Winterhold Bounty", 0x0002816Fu},
    };
    int n_type[10] = {0}, quests = 0;
    if (qs) {
        static u32 forms[2048];
        u32 nt = osk_quest_list_touched(qs, forms, OSK_ARRAY_COUNT(forms));
        for (u32 i = 0; i < nt; i++) {
            u32 t = osk_quest_type(qs, forms[i]);
            if (!t || t > 9 || !osk_quest_is_completed(qs, forms[i])) continue;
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
    int n = 0, cat, holds_emitted = 0;
    const char *name;
    s32 v;
    for (u32 i = 0; n + 4 <= (int)OSK_ARRAY_COUNT(a) && (cat = osk_stat_at(i, &name, &v)) >= 0; i++) {
        if (cat == 5 && !holds_emitted) {
            holds_emitted = 1;
            for (u32 h = 0; h < OSK_ARRAY_COUNT(k_holds) && n + 4 <= (int)OSK_ARRAY_COUNT(a); h++) {
                a[n++] = swfm_str(k_holds[h].name);
                a[n++] = swf_num(hold_bounty[h]);
                a[n++] = swf_num(5);
                a[n++] = swf_num(0);
            }
            if (n + 4 > (int)OSK_ARRAY_COUNT(a)) break;
        }
        for (int t = 1; t < 10; t++)
            if (!strcmp(name, by_type[t])) v = n_type[t];
        if (!strcmp(name, "Quests Completed")) v = quests;
        a[n++] = swfm_str(name);
        a[n++] = swf_num(v);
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
        char place[48];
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
    OPT_FADE_ACTOR, OPT_FADE_ITEM, OPT_FADE_OBJECT, OPT_TALK_SIZE
};
/* issue #4: HUD and subtitle size sliders (0..1 on the slider = 1 .. the largest size) */
static f32 clamp01(f32 v) { return v < 0.f ? 0.f : v > 1.f ? 1.f : v; }
static double size_to_slider(f32 v, f32 max) { return v > 1.f ? (double)((v - 1.f) / (max - 1.f)) : 0.0; }
static f32 slider_to_size(double v, f32 max) { return 1.f + (f32)(v < 0 ? 0 : v > 1 ? 1 : v) * (max - 1.f); }
#define TALK_SIZE_RANGE (OSK_DIALOGUE_FONT_SCALE_MAX - OSK_DIALOGUE_FONT_SCALE_MIN)
static const struct { const char *text; double def; } k_volume[] = {
    {"$Master", 1.0}, {"$Music", 0.8}, {"$Effects", 1.0}, {"$Voice", 1.0},
};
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
    case OPT_SAVE_REST: return s->autosave_rest != 0;
    case OPT_SAVE_WAIT: return s->autosave_wait != 0;
    case OPT_SAVE_TRAVEL: return s->autosave_travel != 0;
    case OPT_SAVE_CHAR: return s->autosave_character != 0;
    case OPT_FADE_ACTOR: return (double)s->fade_actor;
    case OPT_FADE_ITEM: return (double)s->fade_item;
    case OPT_FADE_OBJECT: return (double)s->fade_object;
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
    case OPT_SAVE_REST: s->autosave_rest = v != 0; { OskAutosaveConfig ac; osk_save_autosave_get_config(&ac); ac.on_rest = s->autosave_rest; osk_save_autosave_configure(&ac); } break;
    case OPT_SAVE_WAIT: s->autosave_wait = v != 0; { OskAutosaveConfig ac; osk_save_autosave_get_config(&ac); ac.on_wait = s->autosave_wait; osk_save_autosave_configure(&ac); } break;
    case OPT_SAVE_TRAVEL: s->autosave_travel = v != 0; { OskAutosaveConfig ac; osk_save_autosave_get_config(&ac); ac.on_travel = s->autosave_travel; osk_save_autosave_configure(&ac); } break;
    case OPT_SAVE_CHAR: s->autosave_character = v != 0; { OskAutosaveConfig ac; osk_save_autosave_get_config(&ac); ac.on_menu = s->autosave_character; osk_save_autosave_configure(&ac); } break;
    case OPT_FADE_ACTOR: s->fade_actor = f; break;
    case OPT_FADE_ITEM: s->fade_item = f; break;
    case OPT_FADE_OBJECT: s->fade_object = f; break;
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
static int list_has_text(SwfVal list, const char *want) {
    const int n = (int)swf_tonum(W.p, swf_get(W.p, list, "length"));
    for (int i = 0; i < n; i++) {
        char key[8];
        snprintf(key, sizeof key, "%d", i);
        SwfVal e = swf_get(W.p, list, key);
        const char *t = swf_tostr(W.p, swf_get(W.p, e, "text"));
        if (opt_name_eq(t, want)) return 1;
    }
    return 0;
}
static void ensure_opt(SwfVal list, const char *text, int movie_type, int id, double def) {
    if (list_has_text(list, text)) return;
    SwfVal e = swf_object(W.p);
    swfm_sets(e, "text", text);
    swfm_setn(e, "movieType", movie_type);
    swfm_setn(e, "ID", id);
    swfm_setn(e, "value", opt_get(id));
    swfm_setn(e, "defaultVal", def);
    swf_push(W.p, list, e);
}
static void options(SwfVal list) { /* the movie drops the rows that get no ID */
    static const struct { const char *text; int id; double def; } k[] = {
        {"$Invert Y", OPT_INVERT, 0}, {"$Look Sensitivity", OPT_LOOK, 0.5}, {"$Difficulty", OPT_DIFFICULTY, 2},
        {"$Show Floating Markers", OPT_FLOATING, 1}, {"$HUD Opacity", OPT_HUD, 1}, {"$Crosshair", OPT_CROSSHAIR, 1},
        {"$Dialogue Subtitles", OPT_SUB_DIALOGUE, 0}, {"$General Subtitles", OPT_SUB_GENERAL, 0},
        {"$Master", OPT_VOLUME, 1}, {"$Music", OPT_VOLUME + 1, 0.8}, {"$Effects", OPT_VOLUME + 2, 1}, {"$Voice", OPT_VOLUME + 3, 1},
        {"$Save on Rest", OPT_SAVE_REST, 1}, {"$Save on Wait", OPT_SAVE_WAIT, 1},
        {"$Save on Travel", OPT_SAVE_TRAVEL, 1}, {"$Save on Character Menu", OPT_SAVE_CHAR, 1},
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
static void gameplay_options(SwfVal list) {
    options(list);
    ensure_opt(list, "$Save on Rest", 1, OPT_SAVE_REST, 1);
    ensure_opt(list, "$Save on Wait", 1, OPT_SAVE_WAIT, 1);
    ensure_opt(list, "$Save on Travel", 1, OPT_SAVE_TRAVEL, 1);
    ensure_opt(list, "$Save on Character Menu", 1, OPT_SAVE_CHAR, 1);
}
static void audio_options(SwfVal list) {
    options(list);
    for (int i = 0; i < (int)OSK_ARRAY_COUNT(k_volume); i++)
        ensure_opt(list, k_volume[i].text, 0, OPT_VOLUME + i, k_volume[i].def);
}
/* The display page with fade sliders + this port's own HUD/subtitle size rows. */
static void display_options(SwfVal list) {
    options(list);
    ensure_opt(list, "$Actor Fade", 0, OPT_FADE_ACTOR, 1);
    ensure_opt(list, "$Item Fade", 0, OPT_FADE_ITEM, 1);
    ensure_opt(list, "$Object Fade", 0, OPT_FADE_OBJECT, 1);
    ensure_opt(list, "HUD Size", 0, OPT_HUD_SIZE, 0);
    ensure_opt(list, "Subtitle Size", 0, OPT_SUB_SIZE, 0);
    ensure_opt(list, "Dialogue Text Size", 0, OPT_TALK_SIZE,
               (double)((OSK_DIALOGUE_FONT_SCALE_DEFAULT - OSK_DIALOGUE_FONT_SCALE_MIN) / TALK_SIZE_RANGE));
}
static void mappings(SwfVal list) {
    const OskUiSettings *st = osk_ui_settings();
    /* Analog sticks first (non-remappable movement/look), then all OSK_ACT_COUNT remappable Vita button bindings. */
    SwfVal mv = swf_object(W.p);
    swfm_sets(mv, "text", "Move"); swfm_sets(mv, "buttonName", "PS3_LS"); swfm_setn(mv, "sortIndex", 0);
    swf_push(W.p, list, mv);
    SwfVal lk = swf_object(W.p);
    swfm_sets(lk, "text", "Look"); swfm_sets(lk, "buttonName", "PS3_RS"); swfm_setn(lk, "sortIndex", 1);
    swf_push(W.p, list, lk);
    for (int i = 0; i < OSK_ACT_COUNT; i++) {
        SwfVal e = swf_object(W.p);
        swfm_sets(e, "text", osk_ui_controls_action_name(i));
        swfm_sets(e, "buttonName", osk_ui_controls_button_name(st->keybinds[i]));
        swfm_setn(e, "sortIndex", i + 2);
        swfm_setn(e, "actionID", i);
        swf_push(W.p, list, e);
    }
}

static int find_action_by_name(const char *name) {
    if (!name) return -1;
    for (int i = 0; i < OSK_ACT_COUNT; i++)
        if (opt_name_eq(name, osk_ui_controls_action_name(i))) return i;
    return -1;
}

/* ---- the menu ---- */
static void journal_open(void) {
    ui_swf_sound("UIJournalOpen");
    SwfVal plat[2] = {swf_num(3), swf_bool(0)};
    swfm_call(J ".SetPlatform", 2, plat);
    swfm_call(J ".InitExtensions", 0, NULL);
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
        SwfVal v = swfm_str("OpenSK-Vita");
        if (a0.t == SWF_OBJ) swf_method(W.p, a0, "SetText", 1, &v);
    } else if (!strcmp(n, "SetSaveDisabled")) {
        set_disabled(a0, W.ctx->io_busy);
        if (argc > 1) set_disabled(argv[1], osk_save_io_latest() < 0);
    } else if (!strcmp(n, "SAVE") || !strcmp(n, "LOAD")) {
        save_load(n[0] == 'S', a0);
    } else if (!strcmp(n, "PrepSaveGameScreenshot") && argc > 1) {
        const int s = row_slot((int)swf_tonum(W.p, a0));
        if (s >= 0) ui_swf_save_info(argv[1], s);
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
        gameplay_options(a0);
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
    } else if (!strcmp(n, "StartRemapMode")) {
        int act = -1;
        if (argc > 0) {
            if (argv[0].t == SWF_STR) act = find_action_by_name(swf_tostr(W.p, argv[0]));
            else if (argv[0].t == SWF_NUM) {
                int idx = (int)swf_tonum(W.p, argv[0]);
                act = idx >= 2 ? idx - 2 : idx;
            }
        }
        if (act >= 0 && act < OSK_ACT_COUNT) {
            J_.remapping = 1;
            J_.remap_action = act;
        } else {
            SwfVal no = swf_bool(0);
            swf_delegate(W.p, "FinishRemapMode", 1, &no);
        }
    } else if (!strcmp(n, "DefaultControls") || !strcmp(n, "ResetControls")) {
        osk_ui_controls_reset();
        if (W.out) W.out->ev.action = OSK_UI_ACT_OPTIONS_CHANGED;
        if (argc > 0 && a0.t == SWF_OBJ) {
            swf_set(W.p, a0, "length", swf_num(0));
            mappings(a0);
        }
        swf_delegate(W.p, "SettingsSaved", 0, NULL);
    } else if (!strcmp(n, "RequestHelpTopics")) {
        if (a0.t == SWF_OBJ) {
            const u32 nt = osk_ui_tutorial_count();
            for (u32 i = 0; i < nt; i++) {
                SwfVal e = swf_object(W.p);
                swfm_sets(e, "text", osk_ui_tutorial_title(i));
                swfm_sets(e, "body", osk_ui_tutorial_body(i));
                swfm_setn(e, "index", i);
                swf_push(W.p, a0, e);
            }
        }
    } else if (!strcmp(n, "OpenHelpMenu") || !strcmp(n, "ShowTutorial")) {
        u32 topic = argc > 0 ? (u32)swf_tonum(W.p, argv[0]) : 0u;
        osk_ui_open_tutorial(topic);
        swfm_go(OSK_UI_TUTORIAL);
    } else if (!strcmp(n, "CloseMenu")) {
        J_.remapping = 0;
        J_.tab = (int)swf_tonum(W.p, a0);
        if (argc > 1 && argv[1].t == SWF_NUM) J_.quest = (u32)argv[1].n;
        if (W.out && !W.out->done) swfm_go(OSK_UI_NONE);
    }
}
static int journal_buttons(u32 pressed) {
    if (J_.remapping) {
        if (!pressed) return 1;
        if (pressed & OSK_BTN_START) {
            /* Cancel remap mode without changing binding */
            J_.remapping = 0;
            SwfVal no = swf_bool(0);
            swf_delegate(W.p, "FinishRemapMode", 1, &no);
            return 1;
        }
        int ok = osk_ui_controls_remap(J_.remap_action, pressed);
        J_.remapping = 0;
        if (ok && W.out) W.out->ev.action = OSK_UI_ACT_OPTIONS_CHANGED;
        SwfVal a[2] = {swf_bool(ok), swfm_str(ok ? osk_ui_controls_button_name(osk_ui_settings()->keybinds[J_.remap_action]) : "")};
        swf_delegate(W.p, "FinishRemapMode", ok ? 2 : 1, a);
        return 1;
    }
    if (pressed & OSK_BTN_START) {
        swf_delegate(W.p, "StartCloseMenu", 0, NULL);
        return 1;
    }
    return 0;
}
static void journal_tick(f32 dt) {
    const f32 y = W.in ? W.in->ry : 0;
    if (y > -0.5f && y < 0.5f) J_.shot_t = 0;
    else if ((J_.shot_t -= dt) <= 0) {
        J_.shot_t = 0.15f;
        SwfVal a[2] = {swf_num(0), swf_num(y)};
        swf_delegate(W.p, "onRightStickInput", 2, a);
    }
}
const SwfMenu swf_menu_journal = {journal_open, journal_request, journal_buttons, journal_tick, NULL, NULL};
