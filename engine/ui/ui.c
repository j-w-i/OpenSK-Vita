/* Menus: state machine, navigation and text rendering. See ui.h. Owner: U1. */
#include "ui/ui.h"

#include <osk/utf8.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stddef.h>
#include <string.h>

#include "core/say.h"
#include "game/settings.h"
#include "game/skills.h"
#include "quest/quest.h"
#include "ui/ui_data.h"
#include "ui/ui_internal.h"
#include "ui/ui_swf_int.h"
#include "ui/menu_art.h"

/* Layout: 960x544, 12 px glyph advance, 18 px line pitch (gfx debug text). */
#define GW 12
#define LH 18
#define SCREEN_W 960
#define SCREEN_H 544

#define C_WHITE 0xffffffffu
#define C_GOLD 0xff40d0ffu
#define STATUS_FADE_S 0.4f /* the status line's last moments */
#define C_DIM 0xff909090u
#define C_RED 0xff5050ffu
#define C_GREEN 0xff60ff60u
#define C_TITLE 0xff80e8ffu
#define C_BAR 0x90603818u

#define MAX_JQ 64
#define MAX_JO 16

static const f32 k_timescales[] = {1.f, 5.f, 10.f, 20.f, 40.f, 100.f, 500.f};
static const f32 k_map_scales[] = {256.f, 512.f, 1024.f, 2048.f, 4096.f, 8192.f};
/* T-SKILLS: what the Skills screen shows for skill i (k_skills order = actor value order 6..23). */
typedef struct SkillRow { int level; f32 progress; int mod_sign; } SkillRow;
static SkillRow skill_row(const OskUiContext *c, int i) {
    SkillRow r = {15, 0.f, 0};
    const OskPlayerSkills *s = c ? c->skills : NULL;
    if (!s) return r;
    f32 v = osk_skills_value(s, i);
    r.level = (int)floorf(v + 1e-3f);
    r.progress = osk_skills_progress(s, i);
    r.mod_sign = s->mod[i] > 0.f ? 1 : s->mod[i] < 0.f ? -1 : 0;
    return r;
}
static u32 ui_char_level(const OskUiContext *c) { return c && c->skills ? c->skills->level : 1u; }
static f32 ui_level_progress(const OskUiContext *c) { return c && c->skills ? osk_skills_level_progress(c->skills) : 0.f; }

static const char *k_skills[18] = {
    "ONE-HANDED", "TWO-HANDED", "ARCHERY", "BLOCK", "SMITHING", "HEAVY ARMOR",
    "LIGHT ARMOR", "PICKPOCKET", "LOCKPICKING", "SNEAK", "ALCHEMY", "SPEECH",
    "ALTERATION", "CONJURATION", "DESTRUCTION", "ILLUSION", "RESTORATION", "ENCHANTING"
};

typedef struct Menu {
    int sel, scroll;
} Menu;

static struct {
    OskUiScreen screen, root; /* root: TITLE or PAUSE (where CIRCLE returns to) */
    Menu m[OSK_UI_SCREEN_COUNT];
    OskUiSettings settings;
    char msg[96];
    f32 msg_t;
    /* d-pad auto repeat */
    u32 held;
    f32 repeat_t;
    /* save confirm */
    int confirm_slot;
    /* journal cache (rebuilt when the journal opens) */
    OskUiJournalQuest jq[MAX_JQ];
    u32 njq;
    OskUiJournalObjective jo[MAX_JO];
    u32 njo;
    u32 jo_quest;
    /* map view */
    int map_scale;
    f32 map_center[2];
    int map_follow, map_all;
    OskUiScreen inv_back; /* I1: where the inventory / container screens return to (NONE = game) */
    /* Credits */
    f32 credits_y;
    /* QuantityMenu popup */
    struct {
        int active;
        char prompt[64];
        s32 min_v, max_v, val;
        OskUiQuantityFn fn;
        void *user;
    } qty;
} U;

/* ---- Controls Remapping (defaults, conflict swap, button art names) ---- */
static const char *const k_action_names[OSK_ACT_ALL] = { /* the menu's own words */
    "Left Attack/Block", "Right Attack/Block", "Activate", "Ready Weapon", "Tween Menu",
    "Toggle POV", "Jump", "Sprint", "Shout", "Sneak", "Journal",
    "Favorites", "Wait", "Quick Inventory", "Quick Magic", "Quick Map", "Quick Stats"
};
OSK_STATIC_ASSERT(OSK_ACT_MORE <= sizeof((OskUiSettings *)0)->more_binds / sizeof(u32), "more_binds has room for every action");
#define PAD_BUTTONS (OSK_BTN_CROSS | OSK_BTN_CIRCLE | OSK_BTN_SQUARE | OSK_BTN_TRIANGLE | OSK_BTN_L | OSK_BTN_R | OSK_BTN_START | \
                     OSK_BTN_SELECT | OSK_BTN_UP | OSK_BTN_DOWN | OSK_BTN_LEFT | OSK_BTN_RIGHT)
#define EXT_BUTTONS (OSK_BTN_EXT_L2 | OSK_BTN_EXT_R2 | OSK_BTN_EXT_L3 | OSK_BTN_EXT_R3) /* a PlayStation 3 or 4 controller's */
static u32 *bind_of(OskUiSettings *s, int action) { return action < OSK_ACT_COUNT ? &s->keybinds[action] : &s->more_binds[action - OSK_ACT_COUNT]; }

void osk_ui_controls_defaults(u32 out_binds[OSK_ACT_ALL]) {
    if (!out_binds) return;
    memset(out_binds, 0, OSK_ACT_ALL * sizeof *out_binds);
    out_binds[OSK_ACT_LEFT_HAND]  = OSK_BTN_L;
    out_binds[OSK_ACT_RIGHT_HAND] = OSK_BTN_R;
    out_binds[OSK_ACT_ACTIVATE]   = OSK_BTN_CROSS;
    out_binds[OSK_ACT_READY]      = OSK_BTN_SQUARE;
    out_binds[OSK_ACT_TWEEN]      = OSK_BTN_SELECT;
    out_binds[OSK_ACT_POV]        = OSK_BTN_LEFT;
    out_binds[OSK_ACT_JUMP]       = OSK_BTN_TRIANGLE;
    out_binds[OSK_ACT_SPRINT]     = OSK_BTN_CIRCLE;
    out_binds[OSK_ACT_SHOUT]      = OSK_BTN_RIGHT;
    out_binds[OSK_ACT_SNEAK]      = OSK_BTN_DOWN;
    out_binds[OSK_ACT_JOURNAL]    = OSK_BTN_START;
    out_binds[OSK_ACT_FAVORITES]  = OSK_BTN_UP;
}
static void default_binds(OskUiSettings *s) {
    u32 b[OSK_ACT_ALL];
    osk_ui_controls_defaults(b);
    memset(s->more_binds, 0, sizeof s->more_binds);
    for (int i = 0; i < OSK_ACT_ALL; i++) *bind_of(s, i) = b[i];
}

const char *osk_ui_controls_action_name(int action) {
    return (action >= 0 && action < OSK_ACT_ALL) ? k_action_names[action] : "";
}
u32 osk_ui_controls_button(int action) { return action >= 0 && action < OSK_ACT_ALL ? *bind_of(&U.settings, action) : 0; }

/* Frames of the menu's button pictures. Its PlayStation 3 has L1 and L2 and no pictures of the direction pad: the
 * keyboard's keys are what is written on the Vita. */
const char *osk_ui_controls_button_name(u32 vita_btn) {
    switch (vita_btn) {
    case OSK_BTN_CIRCLE:   return "PS3_B";
    case OSK_BTN_SQUARE:   return "PS3_X";
    case OSK_BTN_TRIANGLE: return "PS3_Y";
    case OSK_BTN_L:        return "L";
    case OSK_BTN_R:        return "R";
    case OSK_BTN_START:    return "PS3_Start";
    case OSK_BTN_SELECT:   return "PS3_Back";
    case OSK_BTN_UP:       return "Up";
    case OSK_BTN_DOWN:     return "Down";
    case OSK_BTN_LEFT:     return "Left";
    case OSK_BTN_RIGHT:    return "Right";
    case OSK_BTN_CROSS:    return "PS3_A";
    case OSK_BTN_EXT_L2:   return "PS3_LT";
    case OSK_BTN_EXT_R2:   return "PS3_RT";
    case OSK_BTN_EXT_L3:   return "PS3_L3";
    case OSK_BTN_EXT_R3:   return "PS3_R3";
    default:               return "UnknownKey"; /* the menu's empty key: a touch half's name is written in it, or it is hidden */
    }
}

int osk_ui_controls_remap(int action, u32 vita_btn) {
    if (action < 0 || action >= OSK_ACT_ALL) return 0;
    u32 bit = vita_btn & (PAD_BUTTONS | EXT_BUTTONS | OSK_BTN_TOUCH);
    if (!bit) return 0;
    /* Isolate lowest set bit if multiple pressed */
    bit &= (u32)(-(s32)bit);
    u32 *mine = bind_of(&U.settings, action);
    const u32 prev = *mine;
    if (prev == bit) { /* its own once more: the actions that can do without a button give it back */
        if (action >= OSK_ACT_COUNT) *mine = 0;
        return 1;
    }
    /* Conflict swap: if another action already uses `bit`, give it `prev`. */
    for (int i = 0; i < OSK_ACT_ALL; i++) {
        u32 *other = bind_of(&U.settings, i);
        if (i == action || *other != bit) continue;
        if (!prev && i == OSK_ACT_JOURNAL) return 0; /* this list would be out of reach */
        *other = prev;
        break;
    }
    *mine = bit;
    return 1;
}

int osk_ui_controls_clear(int action) {
    if (action < 0 || action >= OSK_ACT_ALL || action == OSK_ACT_JOURNAL) return 0;
    *bind_of(&U.settings, action) = 0;
    return 1;
}

void osk_ui_controls_reset(void) { default_binds(&U.settings), U.settings.swap_sticks = 0; }

u32 osk_ui_controls_touch(int playing) {
    if (ui_journal_remapping()) return OSK_BTN_TOUCH;
    u32 b = 0;
    for (int i = 0; playing && i < OSK_ACT_ALL; i++) b |= *bind_of(&U.settings, i);
    return b & OSK_BTN_TOUCH;
}

/* ---- QuantityMenu popup ---- */
void osk_ui_set_quantity_threshold(s32 threshold) {
    U.settings.quantity_threshold = threshold < 2 ? 2 : threshold;
}
s32 osk_ui_quantity_threshold(void) {
    return U.settings.quantity_threshold >= 2 ? U.settings.quantity_threshold : 5;
}
int osk_ui_quantity_active(void) { return U.qty.active; }
s32 osk_ui_quantity_value(void) { return U.qty.val; }

int osk_ui_open_quantity(const char *prompt, s32 min_val, s32 max_val, s32 initial, OskUiQuantityFn fn, void *user) {
    if (max_val < 1) return 0;
    if (min_val < 1) min_val = 1;
    if (min_val > max_val) min_val = max_val;
    if (initial < min_val) initial = min_val;
    if (initial > max_val) initial = max_val;
    U.qty.active = 1;
    osk_ui_sanitize(U.qty.prompt, sizeof U.qty.prompt, prompt && prompt[0] ? prompt : "HOW MANY?");
    U.qty.min_v = min_val;
    U.qty.max_v = max_val;
    U.qty.val = initial;
    U.qty.fn = fn;
    U.qty.user = user;
    return 1;
}

int ui_quantity_update(u32 pressed) {
    if (!U.qty.active) return 0;
    const s32 span = U.qty.max_v - U.qty.min_v;
    const s32 big = span >= 50 ? span / 10 : 5;
    if (pressed & OSK_BTN_LEFT) U.qty.val = U.qty.val > U.qty.min_v ? U.qty.val - 1 : U.qty.min_v;
    if (pressed & OSK_BTN_RIGHT) U.qty.val = U.qty.val < U.qty.max_v ? U.qty.val + 1 : U.qty.max_v;
    if (pressed & OSK_BTN_L) {
        U.qty.val -= big;
        if (U.qty.val < U.qty.min_v) U.qty.val = U.qty.min_v;
    }
    if (pressed & OSK_BTN_R) {
        U.qty.val += big;
        if (U.qty.val > U.qty.max_v) U.qty.val = U.qty.max_v;
    }
    if (pressed & OSK_BTN_CROSS) {
        OskUiQuantityFn fn = U.qty.fn;
        void *user = U.qty.user;
        const s32 amt = U.qty.val;
        U.qty.active = 0;
        if (fn) fn(user, amt);
        return 1;
    }
    if (pressed & OSK_BTN_CIRCLE) {
        OskUiQuantityFn fn = U.qty.fn;
        void *user = U.qty.user;
        U.qty.active = 0;
        if (fn) fn(user, 0);
        return 1;
    }
    return 1;
}

void ui_quantity_draw(const OskUiDraw *d) {
    if (!U.qty.active || !d || !d->text) return;
    const int cols = 42, rows = 8;
    const int x = (SCREEN_W - cols * GW) / 2, y0 = (SCREEN_H - rows * LH) / 2;
    ui_panel(d, x, y0, cols, rows, 2);
    char line[96];
    snprintf(line, sizeof line, "%s", U.qty.prompt);
    d->text(d->user, x + 24, y0 + LH, C_TITLE, line);
    const int bar_w = 24;
    const f32 frac = U.qty.max_v > U.qty.min_v ? (f32)(U.qty.val - U.qty.min_v) / (f32)(U.qty.max_v - U.qty.min_v) : 1.0f;
    int fill = (int)floorf(frac * (f32)bar_w + 0.5f);
    if (fill < 0) fill = 0;
    if (fill > bar_w) fill = bar_w;
    ui_bar(d, x + 24, y0 + 3 * LH, bar_w);
    if (fill > 0) {
        char b[25];
        memset(b, 0x7f, (size_t)fill);
        b[fill] = 0;
        d->text(d->user, x + 24, y0 + 3 * LH, C_GOLD, b);
    }
    snprintf(line, sizeof line, "%d / %d", (int)U.qty.val, (int)U.qty.max_v);
    d->text(d->user, x + 24 + (bar_w + 2) * GW, y0 + 3 * LH, C_WHITE, line);
    d->text(d->user, x + 24, y0 + 6 * LH, C_DIM, "$; +-1   L/R JUMP   ~ OK   } CANCEL");
}

/* ---- CreditsMenu ---- */
static const char *const k_credits[] = {
    "O P E N S K   V I T A",
    "",
    "A NATIVE PLAYSTATION VITA ENGINE FOR",
    "THE ELDER SCROLLS V: SKYRIM",
    "",
    "--- ENGINE ARCHITECTURE ---",
    "NATIVE SCEGXM RENDERER & SHADER PIPELINE",
    "ARM NEON SIMD SKINNING & OCCLUSION",
    "HAVOK RIGID-BODY & RAGDOLL PHYSICS",
    "PAPYRUS PEX VIRTUAL MACHINE & QUEST ENGINE",
    "I3DL2 ACOUSTIC SPACE & SOUNDSCAPE MIXER",
    "SCALEFORM AS2 INTERFACE RUNTIME",
    "",
    "--- ORIGINAL GAME ---",
    "THE ELDER SCROLLS V: SKYRIM",
    "BETHESDA GAME STUDIOS",
    "",
    "ALL GAME ASSETS ARE CONVERTED FROM",
    "THE USER`S OWN LEGITIMATE COPY OF SKYRIM.",
    "",
    "THANK YOU FOR PLAYING!",
};

void osk_ui_open_credits(void) {
    U.credits_y = 0.0f;
    osk_ui_open(OSK_UI_CREDITS);
}

/* ------------------------------------------------------------------ helpers */
void osk_ui_sanitize(char *dst, u32 cap, const char *src) {
    u32 n = 0;
    if (!cap) return;
    for (; src && *src && n + 1 < cap; src++) {
        char c = *src;
        if (c == ',') c = '.';
        else if (c == '\'') c = '`';
        else if (c == ';') c = ':';           /* ';' is the d-pad-right glyph */
        else if ((unsigned char)c < 32 || c == 127) c = ' '; /* (the letters beyond ASCII are UTF-8) */
        dst[n++] = c;
    }
    dst[n] = 0;
    osk_utf8_trim(dst);
}

static void textf(const OskUiDraw *d, int x, int y, u32 rgba, const char *fmt, ...) __attribute__((format(printf, 5, 6)));
static void textf(const OskUiDraw *d, int x, int y, u32 rgba, const char *fmt, ...) {
    char buf[128];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (buf[0]) d->text(d->user, x, y, rgba, buf);
}

/* Translucent panel: one backing quad per row (a line of spaces draws no glyphs). layers 2 = 75 % black. */
static void panel(const OskUiDraw *d, int x, int y, int cols, int rows, int layers) {
    char sp[96];
    if (cols > 95) cols = 95;
    memset(sp, ' ', (size_t)cols);
    sp[cols] = 0;
    for (int l = 0; l < layers; l++)
        for (int r = 0; r < rows; r++) d->text(d->user, x, y + r * LH, 0, sp);
}

static void bar(const OskUiDraw *d, int x, int y, int cols) {
    char b[96];
    if (cols > 95) cols = 95;
    memset(b, 0x7f, (size_t)cols); /* glyph 127 = solid cell */
    b[cols] = 0;
    d->text(d->user, x, y, C_BAR, b);
}

/* shared with ui_inventory.c (ui_internal.h) */
void ui_panel(const OskUiDraw *d, int x, int y, int cols, int rows, int layers) { panel(d, x, y, cols, rows, layers); }
void ui_bar(const OskUiDraw *d, int x, int y, int cols) { bar(d, x, y, cols); }

static void fmt_playtime(char *out, size_t cap, u64 ms) {
    u64 m = ms / 60000u;
    snprintf(out, cap, "%uH %02uM", (unsigned)(m / 60u), (unsigned)(m % 60u));
}

static void fmt_clock(char *out, size_t cap, f32 hour, u32 day) {
    int h = (int)hour, mi = (int)((hour - (f32)h) * 60.f);
    snprintf(out, cap, "DAY %u %02d:%02d", (unsigned)(day + 1), h % 24, mi % 60);
}

void osk_ui_location_label(char *out, size_t cap, const OskUiContext *c) {
    f32 dist = 0;
    const OskUiMarker *m = c->interior_cell ? NULL : osk_ui_map_nearest(c->player_pos, c->world_form, 0, &dist);
    if (c->place && c->place[0]) snprintf(out, cap, "%s", c->place);
    else if (m && dist < 12000.f) snprintf(out, cap, "%s", m->at.name);
    else snprintf(out, cap, "Skyrim"); /* the wilds, as the original names a save there */
}

/* ------------------------------------------------------------------ state */
void osk_ui_init(void) {
    osk_say = ui_say;
    memset(&U, 0, sizeof U);
    U.settings.timescale = 20.f;
    U.settings.hud = 0; /* T-HUD: the original has no debug overlay (Settings > DEBUG HUD turns it on) */
    U.settings.invert_y = 0;
    U.settings.music_volume = 0.8f;
    U.settings.look = U.settings.brightness = 0.5f;
    U.settings.eye_swing = OSK_EYE_SWING_DEFAULT;
    U.settings.difficulty = 2;
    U.settings.floating_markers = U.settings.crosshair = 1;
    /* general subtitles are off until turned on, as in the original (bGeneralSubtitles=0); a conversation shows its lines
     * until turned off (bDialogueSubtitles=0 there): it always has here */
    U.settings.subtitles_dialogue = 1, U.settings.subtitles_general = 0;
    U.settings.hud_opacity = U.settings.master_volume = U.settings.effects_volume = U.settings.voice_volume = 1.f;
    U.settings.hud_scale = U.settings.subtitle_scale = 1.f;
    U.settings.autosave_rest = U.settings.autosave_wait = U.settings.autosave_travel = U.settings.autosave_character = 1;
    U.settings.fade_actor = U.settings.fade_item = U.settings.fade_object = 1.f;
    default_binds(&U.settings);
    U.settings.quantity_threshold = 5; /* Skyrim.esm iInventoryAskQuantityAt */
    U.settings.dialogue_font_scale = OSK_DIALOGUE_FONT_SCALE_DEFAULT;
    U.settings.autosave_minutes = 15; /* fAutosaveEveryXMins */
    U.map_scale = 3;
    U.map_follow = 1;
    U.confirm_slot = -1;
}


OskUiSettings *osk_ui_settings(void) { return &U.settings; }
f32 osk_ui_gamma(void) { return 1.4f + U.settings.brightness * (0.6f - 1.4f); }
static f32 dialogue_scale(f32 v) {
    if (!isfinite(v)) return OSK_DIALOGUE_FONT_SCALE_DEFAULT;
    return v < OSK_DIALOGUE_FONT_SCALE_MIN ? OSK_DIALOGUE_FONT_SCALE_MIN : v > OSK_DIALOGUE_FONT_SCALE_MAX ? OSK_DIALOGUE_FONT_SCALE_MAX : v;
}
void osk_ui_set_dialogue_font_scale(f32 scale) { U.settings.dialogue_font_scale = dialogue_scale(scale); }
f32 osk_ui_dialogue_font_scale(void) { return dialogue_scale(U.settings.dialogue_font_scale); }
OskUiScreen osk_ui_screen(void) { return U.screen; }
int osk_ui_over_world(void) {
    switch (U.screen) {
    case OSK_UI_NONE: case OSK_UI_TITLE: case OSK_UI_CREDITS: return 0;
    /* these open from the title screen too */
    case OSK_UI_SAVE: case OSK_UI_LOAD: case OSK_UI_SETTINGS: case OSK_UI_CONFIRM_QUIT: return U.root != OSK_UI_TITLE;
    /* only ever in a game. U.root says nothing here: it is the menu last gone through, which after New Game or Continue
     * is still the title (Favorites, waiting, books, locks ... open straight from the game) */
    default: return 1;
    }
}
int osk_ui_active(void) { return U.screen != OSK_UI_NONE || osk_ui_box_active() || U.qty.active; }
int osk_ui_live(void) { return U.screen == OSK_UI_CRAFT; }
int osk_ui_pauses(void) { return (U.screen != OSK_UI_NONE && !osk_ui_live()) || osk_ui_box_active() || U.qty.active; }

static void (*s_notice)(const char *);
void osk_ui_set_notice(void (*fn)(const char *)) { s_notice = fn; }
void osk_ui_notice(const char *text) {
    text = ui_say(text);
    if (s_notice) s_notice(text);
    else osk_ui_message(text, 3.f);
}

void osk_ui_message(const char *msg, f32 seconds) {
    osk_ui_sanitize(U.msg, sizeof U.msg, ui_say(msg));
    U.msg_t = seconds;
}

void osk_ui_tick_status(f32 dt) {
    if (U.msg_t > 0.f) U.msg_t -= dt;
}

static void enter(OskUiScreen s) {
    U.screen = s;
    U.confirm_slot = -1;
    if (s == OSK_UI_TITLE || s == OSK_UI_PAUSE || s == OSK_UI_TWEEN) U.root = s;
    if (s == OSK_UI_SAVE || s == OSK_UI_LOAD || s == OSK_UI_JOURNAL || s == OSK_UI_SETTINGS || s == OSK_UI_CONFIRM_QUIT)
        U.m[s].sel = U.m[s].scroll = 0;
    if (s == OSK_UI_JOURNAL) U.njq = 0, U.jo_quest = 0, U.njo = 0; /* rebuilt on the next update */
    if (s == OSK_UI_MAP) U.map_follow = 1;
    if ((s == OSK_UI_SAVE || s == OSK_UI_LOAD || s == OSK_UI_TITLE) && !osk_save_io_busy()) osk_save_io_scan();
}

void ui_enter_screen(OskUiScreen s, OskUiScreen back) {
    U.inv_back = back;
    enter(s);
}

void osk_ui_open(OskUiScreen s) {
    /* Direct shortcuts have no parent compass. In the text fallback
     * Circle must not return to a stale title or pause screen. */
    if (U.screen == OSK_UI_NONE && (s == OSK_UI_SKILLS || s == OSK_UI_MAP)) U.root = OSK_UI_NONE;
    if (s == OSK_UI_PAUSE) U.m[s].sel = 0;
    if (s == OSK_UI_TWEEN) U.m[s].sel = 0; /* None: the original unhighlighted compass */
    if (s == OSK_UI_TITLE) U.m[s].sel = osk_save_io_latest() >= 0 ? 0 : 1;
    enter(s);
}

/* ------------------------------------------------------------------ menus */
enum { P_RESUME, P_QUICKSAVE, P_SAVE, P_LOAD, P_INVENTORY, P_JOURNAL, P_MAP, P_SETTINGS, P_QUIT, P_COUNT };
static const char *k_pause[P_COUNT] = {"RESUME", "QUICK SAVE", "SAVE GAME", "LOAD GAME", "INVENTORY", "JOURNAL", "MAP",
                                       "SETTINGS", "QUIT TO TITLE"};
enum { T_CONTINUE, T_NEW, T_LOAD, T_SETTINGS, T_COUNT };
static const char *k_title[T_COUNT] = {"CONTINUE", "NEW GAME", "LOAD GAME", "SETTINGS"};
enum { S_TIMESCALE, S_HUD, S_INVERT, S_MUSIC, S_CHARACTER, S_BACK, S_COUNT }; /* S_CHARACTER: T-CHARGEN race menu */

static int nav(Menu *m, u32 pressed, int count) {
    if (count <= 0) return 0;
    if (pressed & OSK_BTN_UP) m->sel = (m->sel + count - 1) % count;
    if (pressed & OSK_BTN_DOWN) m->sel = (m->sel + 1) % count;
    if (m->sel >= count) m->sel = count - 1;
    return m->sel;
}

static int slot_rows(int load) { return load ? 4 : 3; }
static int row_slot(int load, int row) { return load ? row : row + 1; } /* save list hides the quick slot */

static int timescale_index(f32 ts) {
    int best = 0;
    for (int i = 0; i < (int)(sizeof k_timescales / sizeof k_timescales[0]); i++)
        if (fabsf(k_timescales[i] - ts) < fabsf(k_timescales[best] - ts)) best = i;
    return best;
}

static void journal_refresh(const OskUiContext *c) {
    if (!U.njq && c->quests) U.njq = osk_ui_journal_build(c->quests, U.jq, MAX_JQ);
    Menu *m = &U.m[OSK_UI_JOURNAL];
    if (U.njq && m->sel < (int)U.njq && U.jq[m->sel].form != U.jo_quest) {
        U.jo_quest = U.jq[m->sel].form;
        U.njo = osk_ui_journal_objectives(c->quests, U.jo_quest, U.jo, MAX_JO);
    }
}

static void open_section(OskUiScreen to) {
    if (to == OSK_UI_INVENTORY) {
        ui_inv_enter(OSK_UI_INVENTORY);
        ui_enter_screen(OSK_UI_INVENTORY, OSK_UI_TWEEN);
    } else enter(to);
}

int osk_ui_level_ready(const OskUiContext *c) {
    return c && c->level_up && c->skills && !c->level_barred && osk_skills_level_waiting(c->skills);
}
OskUiEvent osk_ui_update(const OskInput *in, const OskUiContext *c, f32 dt) {
    OskUiEvent ev = {OSK_UI_ACT_NONE, 0};
    if (!in || !osk_ui_active()) return ev;
    /* d-pad auto repeat (0.35 s, then every 0.1 s) */
    const u32 dpad = OSK_BTN_UP | OSK_BTN_DOWN | OSK_BTN_LEFT | OSK_BTN_RIGHT;
    u32 pressed = in->pressed;
    u32 h = in->buttons & dpad;
    if (U.screen != OSK_UI_MAP) { /* the left stick moves through menus too */
        u32 st = in->ly > 0.6f ? OSK_BTN_UP : in->ly < -0.6f ? OSK_BTN_DOWN : in->lx < -0.6f ? OSK_BTN_LEFT : in->lx > 0.6f ? OSK_BTN_RIGHT : 0;
        if (!h && st) {
            h = st;
            if (st != U.held) pressed |= st;
        }
    }
    if (h && h == U.held) {
        U.repeat_t -= dt;
        if (U.repeat_t <= 0.f) { pressed |= h; U.repeat_t = 0.1f; }
    } else {
        U.held = h;
        U.repeat_t = 0.35f;
    }
    int ok = (pressed & OSK_BTN_CROSS) != 0, back = (pressed & OSK_BTN_CIRCLE) != 0;
    int left = (pressed & OSK_BTN_LEFT) != 0, right = (pressed & OSK_BTN_RIGHT) != 0;
    if (ui_box_update(in, pressed, c, dt) || ui_quantity_update(pressed) || U.screen == OSK_UI_NONE) return ev;
    /* Process a stroke delivered to the character compass. Go straight to the
     * section without a synthetic confirm reaching the next screen. */
    if (U.screen == OSK_UI_TWEEN && !ok && !back && !(pressed & (OSK_BTN_SELECT | OSK_BTN_START | dpad))) {
        OskUiScreen to = OSK_UI_NONE;
        if (pressed & OSK_BTN_DO_SKILLS) to = OSK_UI_SKILLS;
        else if (pressed & OSK_BTN_DO_MAGIC) to = OSK_UI_MAGIC;
        else if (pressed & OSK_BTN_DO_INVENTORY) to = OSK_UI_INVENTORY;
        else if (pressed & OSK_BTN_DO_MAP) to = OSK_UI_MAP;
        if (to != OSK_UI_NONE) { open_section(to); return ev; }
    }
    SwfResult sr;
    if (ui_swf_update(U.screen, in, pressed, c, dt, &sr)) { /* Skyrim's own menu */
        ev = sr.ev;
        if (sr.done && sr.to == OSK_UI_NONE) {
            U.screen = OSK_UI_NONE;
            if (ev.action == OSK_UI_ACT_NONE) ev.action = OSK_UI_ACT_RESUME;
        } else if (sr.done) {
            open_section(sr.to);
        }
        return ev;
    }
    if (U.screen == OSK_UI_MAGIC) { /* no movie */
        U.screen = OSK_UI_NONE;
        ev.action = OSK_UI_ACT_MAGIC;
        return ev;
    }
    if (U.screen == OSK_UI_INVENTORY || U.screen == OSK_UI_CONTAINER || U.screen == OSK_UI_GIFT) { /* I1 (ui_inventory.c) */
        int start = (pressed & OSK_BTN_START) != 0;
        if (start || ui_inv_update(U.screen, pressed, dt)) {
            if ((U.inv_back == OSK_UI_PAUSE || U.inv_back == OSK_UI_TWEEN) && !start) enter(U.inv_back);
            else { U.screen = OSK_UI_NONE; ev.action = OSK_UI_ACT_RESUME; }
        }
        return ev;
    }
    if (U.screen == OSK_UI_CREDITS) {
        f32 speed = 28.0f;
        if (in->buttons & OSK_BTN_DOWN) speed = 96.0f;
        else if (in->buttons & OSK_BTN_UP) speed = -64.0f;
        U.credits_y += speed * dt;
        const f32 max_y = (f32)(OSK_ARRAY_COUNT(k_credits) * LH + 280);
        if (U.credits_y < 0.0f) U.credits_y = 0.0f;
        if (U.credits_y > max_y || (pressed & (OSK_BTN_CIRCLE | OSK_BTN_START | OSK_BTN_CROSS))) {
            enter(U.root == OSK_UI_TITLE ? OSK_UI_TITLE : OSK_UI_PAUSE);
        }
        return ev;
    }
    if ((pressed & OSK_BTN_START) && (U.root == OSK_UI_PAUSE || U.root == OSK_UI_TWEEN)) {
        U.screen = OSK_UI_NONE;
        ev.action = OSK_UI_ACT_RESUME;
        return ev;
    }
    Menu *m = &U.m[U.screen];
    switch (U.screen) {
    case OSK_UI_TWEEN:
        if (back || (pressed & OSK_BTN_SELECT)) {
            U.screen = OSK_UI_NONE; ev.action = OSK_UI_ACT_RESUME; break;
        }
        if (pressed & OSK_BTN_UP) m->sel = 1;
        else if (pressed & OSK_BTN_LEFT) m->sel = 2;
        else if (pressed & OSK_BTN_RIGHT) m->sel = 3;
        else if (pressed & OSK_BTN_DOWN) m->sel = 4;
        if (ok) {
            if (m->sel == 1) enter(OSK_UI_SKILLS);
            else if (m->sel == 2) enter(OSK_UI_MAGIC);
            else if (m->sel == 3) open_section(OSK_UI_INVENTORY);
            else if (m->sel == 4) enter(OSK_UI_MAP);
        }
        break;
    case OSK_UI_SKILLS:
        if (osk_ui_level_ready(c)) {
            if (pressed & OSK_BTN_LEFT && m->sel > 0) m->sel--;
            if (pressed & OSK_BTN_RIGHT && m->sel < 2) m->sel++;
            if (m->sel < 0 || m->sel > 2) m->sel = 0;
            if (ok) c->level_up(m->sel);
        }
        if (back) enter(U.root);
        break;
    case OSK_UI_TITLE: {
        int s = nav(m, pressed, T_COUNT);
        if (ok) {
            if (s == T_CONTINUE && osk_save_io_latest() >= 0 && !c->io_busy) {
                ev.action = OSK_UI_ACT_CONTINUE;
                ev.slot = osk_save_io_latest();
            } else if (s == T_NEW) {
                ev.action = OSK_UI_ACT_NEW_GAME;
            } else if (s == T_LOAD) {
                enter(OSK_UI_LOAD);
            } else if (s == T_SETTINGS) {
                enter(OSK_UI_SETTINGS);
            }
        }
        break;
    }
    case OSK_UI_PAUSE: {
        int s = nav(m, pressed, P_COUNT);
        if (back) { U.screen = OSK_UI_NONE; ev.action = OSK_UI_ACT_RESUME; break; }
        if (!ok) break;
        switch (s) {
        case P_RESUME: U.screen = OSK_UI_NONE; ev.action = OSK_UI_ACT_RESUME; break;
        case P_QUICKSAVE:
            if (!c->io_busy) { ev.action = OSK_UI_ACT_SAVE; ev.slot = OSK_SAVE_SLOT_QUICK; }
            break;
        case P_SAVE: enter(OSK_UI_SAVE); break;
        case P_LOAD: enter(OSK_UI_LOAD); break;
        case P_INVENTORY: ui_inv_enter(OSK_UI_INVENTORY); ui_enter_screen(OSK_UI_INVENTORY, OSK_UI_PAUSE); break;
        case P_JOURNAL: enter(OSK_UI_JOURNAL); break;
        case P_MAP: enter(OSK_UI_MAP); break;
        case P_SETTINGS: enter(OSK_UI_SETTINGS); break;
        case P_QUIT: enter(OSK_UI_CONFIRM_QUIT); break;
        default: break;
        }
        break;
    }
    case OSK_UI_SAVE:
    case OSK_UI_LOAD: {
        int load = U.screen == OSK_UI_LOAD;
        int before = m->sel;
        int r = nav(m, pressed, slot_rows(load));
        if (r != before) U.confirm_slot = -1;
        if (back) { enter(U.root); break; }
        if (!ok || c->io_busy) break;
        int slot = row_slot(load, r);
        const OskSaveSlotInfo *si = osk_save_io_slot(slot);
        if (load) {
            if (si && si->valid) { ev.action = OSK_UI_ACT_LOAD; ev.slot = slot; }
            else osk_ui_message(si && si->corrupt ? "SAVE IS CORRUPT" : "EMPTY SLOT", 2.f);
        } else if (si && (si->valid || si->corrupt) && U.confirm_slot != slot) {
            U.confirm_slot = slot; /* second CROSS overwrites */
        } else {
            ev.action = OSK_UI_ACT_SAVE;
            ev.slot = slot;
            U.confirm_slot = -1;
        }
        break;
    }
    case OSK_UI_JOURNAL: {
        journal_refresh(c);
        nav(m, pressed, (int)U.njq);
        if (m->sel < m->scroll) m->scroll = m->sel;
        if (m->sel >= m->scroll + 10) m->scroll = m->sel - 9;
        journal_refresh(c);
        if (back) enter(U.root);
        break;
    }
    case OSK_UI_MAP: {
        f32 step = k_map_scales[U.map_scale] * 4.f;
        if (pressed & (OSK_BTN_LEFT | OSK_BTN_RIGHT | OSK_BTN_UP | OSK_BTN_DOWN)) {
            if (U.map_follow) { U.map_center[0] = c->player_pos[0]; U.map_center[1] = c->player_pos[1]; }
            U.map_follow = 0;
            if (pressed & OSK_BTN_LEFT) U.map_center[0] -= step;
            if (pressed & OSK_BTN_RIGHT) U.map_center[0] += step;
            if (pressed & OSK_BTN_UP) U.map_center[1] += step * 1.5f;
            if (pressed & OSK_BTN_DOWN) U.map_center[1] -= step * 1.5f;
        }
        if ((pressed & OSK_BTN_L) && U.map_scale > 0) U.map_scale--;
        if ((pressed & OSK_BTN_R) && U.map_scale < (int)(sizeof k_map_scales / sizeof k_map_scales[0]) - 1) U.map_scale++;
        if (pressed & OSK_BTN_SQUARE) U.map_follow = 1;
        if (pressed & OSK_BTN_TRIANGLE) U.map_all = !U.map_all;
        if (back) enter(U.root);
        break;
    }
    case OSK_UI_SETTINGS: {
        int s = nav(m, pressed, S_COUNT);
        int d = right - left, changed = 0;
        if (ok && s == S_CHARACTER) {
            ev.action = OSK_UI_ACT_RACE_MENU;
            break;
        }
        if (ok && s != S_BACK && !d) d = 1;
        if (d) {
            OskUiSettings *st = &U.settings;
            switch (s) {
            case S_TIMESCALE: {
                int i = timescale_index(st->timescale) + d, n = (int)(sizeof k_timescales / sizeof k_timescales[0]);
                st->timescale = k_timescales[i < 0 ? 0 : i >= n ? n - 1 : i];
                changed = 1;
                break;
            }
            case S_HUD: st->hud = !st->hud; changed = 1; break;
            case S_INVERT: st->invert_y = !st->invert_y; changed = 1; break;
            case S_MUSIC: {
                int v = (int)lroundf(st->music_volume * 10.f) + d;
                st->music_volume = (f32)(v < 0 ? 0 : v > 10 ? 10 : v) / 10.f;
                changed = 1;
                break;
            }
            default: break;
            }
        }
        if (changed) ev.action = OSK_UI_ACT_OPTIONS_CHANGED;
        if (back || (ok && s == S_BACK)) enter(U.root);
        break;
    }
    case OSK_UI_CONFIRM_QUIT: {
        int s = nav(m, pressed, 2);
        if (back || (ok && s == 0)) enter(OSK_UI_PAUSE);
        else if (ok && s == 1) {
            enter(OSK_UI_TITLE);
            U.m[OSK_UI_TITLE].sel = osk_save_io_latest() >= 0 ? 0 : 1;
            ev.action = OSK_UI_ACT_QUIT_TITLE;
        }
        break;
    }
    default: break;
    }
    return ev;
}

/* ------------------------------------------------------------------ drawing */
#define PX 216 /* default panel: 44 columns centred */
#define PCOLS 44

static void header(const OskUiDraw *d, int y, const char *title) {
    textf(d, PX + (PCOLS * GW - (int)strlen(title) * GW) / 2, y, C_TITLE, "%s", title);
}

static void item(const OskUiDraw *d, int x, int y, int cols, int selected, int enabled, const char *s) {
    if (selected) bar(d, x - 6, y, cols);
    textf(d, x, y, !enabled ? C_DIM : selected ? C_GOLD : C_WHITE, "%s%s", selected ? "> " : "  ", s);
}

static void footer(const OskUiDraw *d, int y, const char *s) { textf(d, PX + 6, y, C_DIM, "%s", s); }

static void draw_list_menu(const OskUiDraw *d, const char *title, const char *const *items, int n, int sel,
                           const int *enabled, const char *sub) {
    int rows = n + 6 + (sub ? 1 : 0);
    int y0 = (SCREEN_H - rows * LH) / 2;
    panel(d, PX, y0, PCOLS, rows, 2);
    header(d, y0 + LH, title);
    int y = y0 + 2 * LH + 6;
    if (sub) { textf(d, PX + (PCOLS * GW - (int)strlen(sub) * GW) / 2, y, C_DIM, "%s", sub); y += LH; }
    y += LH / 2;
    for (int i = 0; i < n; i++, y += LH) item(d, PX + 24, y, PCOLS - 3, i == sel, enabled ? enabled[i] : 1, items[i]);
    footer(d, y + LH / 2, "~ SELECT   } BACK   @& MOVE");
}

static void slot_line(char *out, size_t cap, int slot, const OskSaveSlotInfo *si, int confirm) {
    char name[12];
    if (slot == OSK_SAVE_SLOT_QUICK) snprintf(name, sizeof name, "QUICK");
    else if (osk_save_slot_is_auto(slot)) snprintf(name, sizeof name, "AUTO %d", slot - OSK_SAVE_SLOT_AUTO_BASE + 1);
    else snprintf(name, sizeof name, "SLOT %d", slot);
    if (confirm) { snprintf(out, cap, "%-7s OVERWRITE? PRESS ~ AGAIN", name); return; }
    if (!si || (!si->valid && !si->corrupt)) { snprintf(out, cap, "%-7s - EMPTY -", name); return; }
    if (si->corrupt) { snprintf(out, cap, "%-7s CORRUPT (WILL NOT LOAD)", name); return; }
    char clock[24], play[16], label[17];
    fmt_clock(clock, sizeof clock, si->hdr.game_hour, si->hdr.game_day);
    fmt_playtime(play, sizeof play, si->hdr.playtime_ms);
    osk_ui_sanitize(label, sizeof label, si->hdr.label);
    snprintf(out, cap, "%-7s %-16s %s %s", name, label, clock, play);
}

static void draw_slots(const OskUiDraw *d, const OskUiContext *c, int load) {
    int n = slot_rows(load), rows = n + 7;
    int x = 120, cols = 60, y0 = (SCREEN_H - rows * LH) / 2;
    panel(d, x, y0, cols, rows, 2);
    const char *t = load ? "LOAD GAME" : "SAVE GAME";
    textf(d, x + (cols * GW - (int)strlen(t) * GW) / 2, y0 + LH, C_TITLE, "%s", t);
    int y = y0 + 3 * LH;
    for (int r = 0; r < n; r++, y += LH) {
        int slot = row_slot(load, r);
        const OskSaveSlotInfo *si = osk_save_io_slot(slot);
        char line[96];
        slot_line(line, sizeof line, slot, si, !load && U.confirm_slot == slot);
        int en = load ? (si && si->valid) : 1;
        item(d, x + 24, y, cols - 3, r == U.m[U.screen].sel, en, line);
    }
    y += LH / 2;
    textf(d, x + 30, y, C_DIM, "%s", c->io_busy ? "WORKING..." : load ? "~ LOAD   } BACK" : "~ SAVE   } BACK");
}

static void draw_journal(const OskUiDraw *d, const OskUiContext *c) {
    int x = 96, cols = 64, rows = 26, y0 = 40;
    panel(d, x, y0, cols, rows, 2);
    textf(d, x + (cols * GW - 7 * GW) / 2, y0 + LH, C_TITLE, "JOURNAL");
    int y = y0 + 3 * LH;
    if (!c->quests) { textf(d, x + 24, y, C_DIM, "QUESTS ARE DISABLED (NO RECORDS.OSK)"); return; }
    if (!U.njq) { textf(d, x + 24, y, C_DIM, "NO ACTIVE QUESTS"); return; }
    const Menu *m = &U.m[OSK_UI_JOURNAL];
    for (int i = m->scroll; i < (int)U.njq && i < m->scroll + 10; i++, y += LH) {
        char line[80];
        snprintf(line, sizeof line, "%-44s %s", U.jq[i].name, U.jq[i].completed ? "DONE" : U.jq[i].objective_count ? "" : "...");
        item(d, x + 24, y, cols - 3, i == m->sel, !U.jq[i].completed, line);
    }
    y = y0 + 14 * LH;
    textf(d, x + 24, y, C_TITLE, "OBJECTIVES");
    y += LH + 4;
    if (!U.njo && m->sel < (int)U.njq && c->quests)
        textf(d, x + 24, y, C_DIM, "IN PROGRESS - STAGE %d (NO OBJECTIVE SHOWN YET)", osk_quest_get_stage(c->quests, U.jq[m->sel].form));
    for (u32 i = 0; i < U.njo && i < 9; i++, y += LH) {
        const OskUiJournalObjective *o = &U.jo[i];
        const char *box = (o->state & OSK_QOBJ_FAILED) ? "[!]" : (o->state & OSK_QOBJ_COMPLETED) ? "[X]" : "[ ]";
        u32 col = (o->state & OSK_QOBJ_FAILED) ? C_RED : (o->state & OSK_QOBJ_COMPLETED) ? C_DIM : C_WHITE;
        textf(d, x + 24, y, col, "%s %.56s", box, o->text);
    }
    textf(d, x + 24, y0 + (rows - 1) * LH - 4, C_DIM, "@& QUEST   } BACK   %u QUESTS", (unsigned)U.njq);
}

#define MAP_COLS 40
#define MAP_ROWS 22

static char marker_key(u32 i) { return i < 9 ? (char)('1' + i) : (char)('A' + (i - 9)); }

static void draw_map(const OskUiDraw *d, const OskUiContext *c) {
    int x0 = 48, y0 = 40, legend_x = x0 + MAP_COLS * GW + 24, cols = MAP_COLS + 32;
    panel(d, x0 - 12, y0 - LH, cols, MAP_ROWS + 4, 2);
    f32 scale = k_map_scales[U.map_scale], yscale = scale * (f32)LH / (f32)GW;
    f32 cx = U.map_follow ? c->player_pos[0] : U.map_center[0], cy = U.map_follow ? c->player_pos[1] : U.map_center[1];
    if (U.map_follow) U.map_center[0] = cx, U.map_center[1] = cy;
    /* grid: a dot at every 4th column/row */
    for (int r = 0; r < MAP_ROWS; r++) {
        char row[MAP_COLS + 1];
        for (int k = 0; k < MAP_COLS; k++) row[k] = (r % 4 == 0 && k % 4 == 0) ? '.' : ' ';
        row[MAP_COLS] = 0;
        d->text(d->user, x0, y0 + r * LH, 0xff505050u, row);
    }
    /* markers by distance from the view centre, keyed 1..9 A..Z in the legend */
    const OskUiMarker *mk;
    u32 nm = osk_ui_map_markers(&mk);
    const OskUiMarker *shown[35];
    f32 sd[35];
    u32 ns = 0;
    for (u32 i = 0; i < nm; i++) {
        const OskUiMarker *m = &mk[i];
        if (m->at.world != c->world_form || (!m->discovered && !U.map_all) || osk_ui_map_off(m)) continue;
        f32 dx = (m->at.pos[0] - cx) / scale, dy = (cy - m->at.pos[1]) / yscale;
        if (fabsf(dx) >= MAP_COLS / 2 || fabsf(dy) >= MAP_ROWS / 2) continue;
        f32 dist = dx * dx + dy * dy;
        u32 at = ns < 35 ? ns++ : 35;
        while (at > 0 && sd[at - 1] > dist) {
            if (at < 35) shown[at] = shown[at - 1], sd[at] = sd[at - 1];
            at--;
        }
        if (at < 35) shown[at] = m, sd[at] = dist;
    }
    for (u32 i = 0; i < ns; i++) {
        const OskUiMarker *m = shown[i];
        int col = (int)floorf((m->at.pos[0] - cx) / scale + MAP_COLS / 2), row = (int)floorf((cy - m->at.pos[1]) / yscale + MAP_ROWS / 2);
        char k[2] = {marker_key(i), 0};
        d->text(d->user, x0 + col * GW, y0 + row * LH, m->discovered ? C_GOLD : C_DIM, k);
        if (i < 22) {
            f32 ddx = m->at.pos[0] - c->player_pos[0], ddy = m->at.pos[1] - c->player_pos[1];
            textf(d, legend_x, y0 + (int)i * LH, m->discovered ? C_WHITE : C_DIM, "%c %-18.18s %4.0fM", k[0], m->at.name,
                  (double)(sqrtf(ddx * ddx + ddy * ddy) / 70.f));
        }
    }
    if (!ns) textf(d, legend_x, y0, C_DIM, "NO LOCATIONS NEARBY");
    /* player arrow (quadrant of the heading) */
    if (!c->interior_cell) {
        f32 px = (c->player_pos[0] - cx) / scale + MAP_COLS / 2, py = (cy - c->player_pos[1]) / yscale + MAP_ROWS / 2;
        if (px >= 0 && px < MAP_COLS && py >= 0 && py < MAP_ROWS) {
            f32 hd = fmodf(c->player_heading, 6.2831853f);
            if (hd < 0) hd += 6.2831853f;
            int q = (int)floorf((hd + 0.785398f) / 1.570796f) & 3;
            static const char arrows[4] = {'@', ';', '&', '$'}; /* north, east, south, west */
            char a[2] = {arrows[q], 0};
            d->text(d->user, x0 + (int)px * GW, y0 + (int)py * LH, C_GREEN, a);
        }
    }
    char loc[48];
    osk_ui_location_label(loc, sizeof loc, c);
    textf(d, x0, y0 + MAP_ROWS * LH + 6, C_DIM, "%s  1 CHAR = %.0f M  %s", loc, (double)(scale / 70.f),
          c->interior_cell ? "(INTERIOR: SHOWING LAST EXTERIOR)" : "");
    textf(d, x0, y0 + MAP_ROWS * LH + 6 + LH, C_DIM, "@&$; PAN  L/R ZOOM  [] CENTRE  ^ %s  } BACK",
          U.map_all ? "DISCOVERED ONLY" : "SHOW ALL");
}

static void draw_settings(const OskUiDraw *d) {
    const OskUiSettings *s = &U.settings;
    char rows[S_COUNT][64];
    snprintf(rows[S_TIMESCALE], 64, "TIME SCALE       $ %-4.0f;", (double)s->timescale);
    snprintf(rows[S_HUD], 64, "DEBUG HUD        $ %-4s;", s->hud ? "ON" : "OFF");
    snprintf(rows[S_INVERT], 64, "INVERT LOOK Y    $ %-4s;", s->invert_y ? "ON" : "OFF");
    snprintf(rows[S_MUSIC], 64, "MUSIC VOLUME     $ %3d%%;", (int)lroundf(s->music_volume * 100.f));
    snprintf(rows[S_CHARACTER], 64, "CHARACTER (RACE MENU)");
    snprintf(rows[S_BACK], 64, "BACK");
    const char *items[S_COUNT] = {rows[0], rows[1], rows[2], rows[3], rows[4], rows[5]};
    draw_list_menu(d, "SETTINGS", items, S_COUNT, U.m[OSK_UI_SETTINGS].sel, NULL, "$; CHANGE");
}

void osk_ui_draw_status(const OskUiDraw *d) {
    if (U.msg_t <= 0.f || !U.msg[0]) return;
    const f32 k = U.msg_t < STATUS_FADE_S ? U.msg_t / STATUS_FADE_S : 1.f;
    const u32 rgba = (C_GOLD & 0x00ffffffu) | (u32)((f32)(C_GOLD >> 24) * k + 0.5f) << 24;
    textf(d, (SCREEN_W - (int)strlen(U.msg) * GW) / 2, SCREEN_H - 48, rgba, "%s", U.msg);
}

void osk_ui_map_show_all(int on) { U.map_all = on != 0; }
int ui_map_all(void) { return U.map_all; }

int osk_ui_build_art(OskHudList *o, const OskUiContext *c) {
    memset(o, 0, sizeof *o);
    const OskHudView *v = ui_menu_art();
    if (!v) return 0;
    if (U.screen == OSK_UI_TWEEN && osk_hud_view_sprite(v, "tween_compass") &&
        osk_hud_view_sprite(v, "text_tween_map")) {
        osk_hud_rect(o, 0, 0, 960, 544, 0xa0000000u);
        ui_menu_sprite(o, "tween_compass");
        int selected = U.m[OSK_UI_TWEEN].sel;
        if (selected) {
            char name[32]; snprintf(name, sizeof name, "tween_select%d", selected);
            ui_menu_sprite(o, name);
        }
        const char *anchors[] = {"text_tween_skills", "text_tween_magic", "text_tween_items", "text_tween_map"};
        const char *labels[] = {"SKILLS", "MAGIC", "ITEMS", "MAP"};
        for (int i = 0; i < 4; i++) ui_menu_anchor(o, anchors[i], selected == i + 1 ? 1.f : .5f, labels[i]);
        ui_menu_sprite(o, "tween_bottom");
        char date[32]; fmt_clock(date, sizeof date, c->hour, c->day);
        ui_menu_anchor(o, "text_tween_date", 1.f, date);
        return 1;
    }
    if (U.screen == OSK_UI_SKILLS && osk_hud_view_sprite(v, "sys_chrome") &&
        osk_hud_view_sprite(v, "tween_meter_empty")) {
        osk_hud_rect(o, 0, 0, 960, 544, 0xc0000000u);
        ui_menu_sprite(o, "sys_chrome");
        ui_menu_anchor(o, "text_sys_StatsTab", 1.f, "SKILLS");
        const OskHudSprite *meter = osk_hud_view_sprite(v, "tween_meter_empty");
        const OskHudSprite *full = osk_hud_view_sprite(v, "tween_meter_full"); /* T-SKILLS bake; older menus.osk: none */
        for (int i = 0; i < 18; i++) {
            f32 x = 147.f + (i / 6) * 231.f, y = 105.f + (i % 6) * 45.f;
            SkillRow r = skill_row(c, i);
            char num[8];
            snprintf(num, sizeof num, "%d", r.level);
            u32 col = r.mod_sign > 0 ? 0xff60ff60u : r.mod_sign < 0 ? 0xff5050ffu : 0xffffffffu; /* fortified / damaged */
            osk_hud_view_text_font(v, o, "$EverywhereMediumFont", 15.f, x, y, 170.f, 0, 0xffffffffu, k_skills[i]);
            osk_hud_view_text_font(v, o, "$EverywhereBoldFont", 15.f, x + 170.f, y, 30.f, 1, col, num);
            f32 dx = x - meter->x, dy = y + 25.f - meter->y;
            osk_hud_view_sprite_at(v, o, meter, dx, dy, 0xffffffffu);
            if (full && r.progress > 0.f)
                osk_hud_view_sprite_span(v, o, full, dx + meter->x - full->x, dy + meter->y - full->y, 0.f,
                                         full->fill_x0 + (full->fill_x1 - full->fill_x0) * r.progress, 0xffffffffu);
            else if (r.progress > 0.f) /* no full-meter art: a thin bar under the track */
                osk_hud_rect(o, x, y + 25.f + meter->h + 1.f, (f32)meter->w * r.progress, 2.f, 0xc0e0e0e0u);
        }
        { /* character level + level progress where the original shows it: the tween bottom bar's LevelProgressBar */
            char lv[24];
            snprintf(lv, sizeof lv, "LEVEL %u", (unsigned)ui_char_level(c));
            f32 lp = ui_level_progress(c);
            if (osk_hud_view_sprite(v, "tween_bottom")) ui_menu_sprite(o, "tween_bottom");
            osk_hud_view_text_font(v, o, "$EverywhereMediumFont", 15.f, meter->x - 190.f, meter->y, 180.f, 1, 0xffffffffu, lv);
            osk_hud_view_sprite_at(v, o, meter, 0.f, 0.f, 0xffffffffu);
            if (full && lp > 0.f)
                osk_hud_view_sprite_span(v, o, full, 0.f, 0.f, 0.f, full->fill_x0 + (full->fill_x1 - full->fill_x0) * lp, 0xffffffffu);
            else if (lp > 0.f)
                osk_hud_rect(o, meter->x, meter->y + meter->h + 1.f, (f32)meter->w * lp, 2.f, 0xc0e0e0e0u);
        }
        if (osk_ui_level_ready(c)) {
            static const char *const kAttr[3] = {"HEALTH", "MAGICKA", "STAMINA"};
            const int sel = (U.m[OSK_UI_SKILLS].sel >= 0 && U.m[OSK_UI_SKILLS].sel < 3) ? U.m[OSK_UI_SKILLS].sel : 0;
            char hint[96];
            snprintf(hint, sizeof hint, "LEVEL UP (+10 %s)  L/R: Pick  Cross: Confirm  Circle: Back", kAttr[sel]);
            ui_menu_anchor(o, "text_sys_hint", 1.f, hint);
        } else {
            char hint[64];
            snprintf(hint, sizeof hint, "Perks: %u   Circle: Back", c->skills ? (unsigned)c->skills->perk_points : 0u);
            ui_menu_anchor(o, "text_sys_hint", .6f, hint);
        }
        return 1;
    }
    if (U.screen == OSK_UI_TITLE && osk_hud_view_sprite(v, "title_logo") &&
        osk_hud_view_sprite(v, "title_arrow") && osk_hud_view_sprite(v, "text_title_5")) {
        int enabled[T_COUNT] = {osk_save_io_latest() >= 0 && !c->io_busy, 1, 1, 1};
        ui_menu_title(o, k_title, T_COUNT, U.m[OSK_UI_TITLE].sel, enabled);
        return 1;
    }
    if ((U.screen == OSK_UI_PAUSE || U.screen == OSK_UI_SAVE || U.screen == OSK_UI_LOAD ||
         U.screen == OSK_UI_SETTINGS) && osk_hud_view_sprite(v, "sys_chrome") &&
         osk_hud_view_sprite(v, "text_sys_cat6") && osk_hud_view_sprite(v, "text_sys_setting5")) {
        char date[32];
        fmt_clock(date, sizeof date, c->hour, c->day);
        if (U.root == OSK_UI_TITLE) osk_hud_rect(o, 0, 0, 960, 544, 0xff000000u);
        ui_menu_system(o, date);
        if (U.screen == OSK_UI_PAUSE) {
            ui_menu_system_categories(o, k_pause, P_COUNT, U.m[OSK_UI_PAUSE].sel);
            ui_menu_anchor(o, "text_sys_hint", 1.f, U.msg_t > 0 ? U.msg : "Cross: Select     Circle / Start: Resume");
        } else if (U.screen == OSK_UI_SAVE || U.screen == OSK_UI_LOAD) {
            int load = U.screen == OSK_UI_LOAD;
            const char *category[1] = {load ? "LOAD" : "SAVE"};
            ui_menu_system_categories(o, category, 1, 0);
            int selected = U.m[U.screen].sel;
            for (int row = 0; row < slot_rows(load); row++) {
                int slot = row_slot(load, row);
                const OskSaveSlotInfo *si = osk_save_io_slot(slot);
                char label[64], anchor[32];
                if (slot == OSK_SAVE_SLOT_QUICK) snprintf(label, sizeof label, "QUICKSAVE");
                else if (osk_save_slot_is_auto(slot)) snprintf(label, sizeof label, "AUTOSAVE %d", slot - OSK_SAVE_SLOT_AUTO_BASE + 1);
                else snprintf(label, sizeof label, "SAVE %d", slot);
                if (!si || (!si->valid && !si->corrupt)) strncat(label, "  EMPTY", sizeof label - strlen(label) - 1);
                else if (si->corrupt) strncat(label, "  CORRUPT", sizeof label - strlen(label) - 1);
                snprintf(anchor, sizeof anchor, "text_sys_slot%d", row);
                ui_menu_anchor(o, anchor, load && (!si || !si->valid) ? .25f : row == selected ? 1.f : .3f, label);
            }
            int slot = row_slot(load, selected);
            const OskSaveSlotInfo *si = osk_save_io_slot(slot);
            if (si && si->valid) {
                char label[48], play[24], savedate[32];
                osk_ui_sanitize(label, sizeof label, si->hdr.label);
                fmt_playtime(play, sizeof play, si->hdr.playtime_ms);
                fmt_clock(savedate, sizeof savedate, si->hdr.game_hour, si->hdr.game_day);
                ui_menu_anchor(o, "text_sys_info", 1.f, label);
                ui_menu_anchor(o, "text_sys_playtime", 1.f, play);
                ui_menu_anchor(o, "text_sys_savedate", 1.f, savedate);
            }
            ui_menu_anchor(o, "text_sys_hint", 1.f, U.msg_t > 0 ? U.msg : c->io_busy ? "WORKING..." :
                !load && U.confirm_slot == slot ? "Overwrite this save? Press Cross again." : "Cross: Select     Circle: Back");
        } else {
            const char *category[1] = {"SETTINGS"};
            ui_menu_system_categories(o, category, 1, 0);
            const char *labels[S_COUNT] = {"TIME SCALE", "DEBUG HUD", "INVERT Y", "MUSIC", "CHARACTER", "BACK"};
            for (int row = 0; row < S_COUNT; row++) {
                char anchor[32]; snprintf(anchor, sizeof anchor, "text_sys_setting%d", row);
                f32 alpha = row == U.m[OSK_UI_SETTINGS].sel ? 1.f : .45f;
                ui_menu_anchor(o, anchor, alpha, labels[row]);
                if (row == S_TIMESCALE || row == S_MUSIC) {
                    char value[24];
                    if (row == S_TIMESCALE) snprintf(value, sizeof value, "%.0f", (double)U.settings.timescale);
                    else snprintf(value, sizeof value, "%d%%", (int)lroundf(U.settings.music_volume * 100.f));
                    snprintf(anchor, sizeof anchor, "sys_step%d", row); ui_menu_sprite(o, anchor);
                    snprintf(anchor, sizeof anchor, "text_sys_value%d", row); ui_menu_anchor(o, anchor, alpha, value);
                } else if (row == S_HUD || row == S_INVERT) {
                    int on = row == S_HUD ? U.settings.hud : U.settings.invert_y;
                    snprintf(anchor, sizeof anchor, "sys_check%d_%d", row, on != 0); ui_menu_sprite(o, anchor);
                }
            }
            ui_menu_anchor(o, "text_sys_hint", 1.f, U.msg_t > 0 ? U.msg : "Left / Right: Change     Cross: Select     Circle: Back");
        }
        return 1;
    }
    return 0;
}

void osk_ui_draw(const OskUiDraw *d, const OskUiContext *c) {
    char sub[80], clock[24], play[16], loc[48];
    switch (U.screen) {
    case OSK_UI_TWEEN: {
        static const char *choices[] = {"SKILLS (UP)", "MAGIC (LEFT)", "ITEMS (RIGHT)", "MAP (DOWN)"};
        draw_list_menu(d, "TWEEN", choices, 4, U.m[OSK_UI_TWEEN].sel - 1, NULL, "D-PAD: CHOOSE   CROSS: OPEN   CIRCLE: RESUME");
        break;
    }
    case OSK_UI_SKILLS:
        panel(d, 120, 60, 59, 24, 2);
        textf(d, 432, 76, C_WHITE, "SKILLS");
        for (int i = 0; i < 18; i++) {
            int x = 138 + (i / 6) * 240, y = 120 + (i % 6) * 48;
            SkillRow r = skill_row(c, i);
            textf(d, x, y, r.mod_sign > 0 ? C_GREEN : r.mod_sign < 0 ? C_RED : C_WHITE, "%-12s %3d", k_skills[i], r.level);
            bar(d, x, y + 20, 16);
            int n = (int)floorf(r.progress * 16.f + 0.5f);
            if (n > 0) { char b[17]; memset(b, 0x7f, (size_t)n); b[n] = 0; d->text(d->user, x, y + 20, C_GOLD, b); }
        }
        {
            f32 lp = ui_level_progress(c);
            int n = (int)floorf(lp * 24.f + 0.5f);
            textf(d, 180, 420, C_WHITE, "LEVEL %u", (unsigned)ui_char_level(c));
            bar(d, 312, 420, 24);
            if (n > 0) { char b[25]; memset(b, 0x7f, (size_t)n); b[n] = 0; d->text(d->user, 312, 420, C_GOLD, b); }
        }
        textf(d, 180, 450, C_DIM, "} BACK");
        break;
    case OSK_UI_TITLE: {
        int latest = osk_save_io_latest();
        int en[T_COUNT] = {latest >= 0 && !c->io_busy, 1, 1, 1};
        if (latest >= 0) {
            const OskSaveSlotInfo *si = osk_save_io_slot(latest);
            char label[24];
            osk_ui_sanitize(label, sizeof label, si->hdr.label);
            fmt_playtime(play, sizeof play, si->hdr.playtime_ms);
            snprintf(sub, sizeof sub, "LAST SAVE: %s  %s", label, play);
        } else {
            snprintf(sub, sizeof sub, "NO SAVED GAMES");
        }
        draw_list_menu(d, "O P E N S K   V I T A", k_title, T_COUNT, U.m[OSK_UI_TITLE].sel, en, sub);
        textf(d, (SCREEN_W - 46 * GW) / 2, 40, C_DIM, "NATIVE GXM ENGINE - SKYRIM CONTENT CONVERTED");
        break;
    }
    case OSK_UI_PAUSE:
        osk_ui_location_label(loc, sizeof loc, c);
        fmt_clock(clock, sizeof clock, c->hour, c->day);
        fmt_playtime(play, sizeof play, c->playtime_ms);
        snprintf(sub, sizeof sub, "%.18s  %s  %s", loc, clock, play);
        draw_list_menu(d, "PAUSED", k_pause, P_COUNT, U.m[OSK_UI_PAUSE].sel, NULL, sub);
        break;
    case OSK_UI_SAVE: draw_slots(d, c, 0); break;
    case OSK_UI_LOAD: draw_slots(d, c, 1); break;
    case OSK_UI_JOURNAL: draw_journal(d, c); break;
    case OSK_UI_MAP: draw_map(d, c); break;
    case OSK_UI_SETTINGS: draw_settings(d); break;
    case OSK_UI_INVENTORY:
    case OSK_UI_CONTAINER:
    case OSK_UI_GIFT: ui_inv_draw(U.screen, d); break;
    case OSK_UI_CREDITS: {
        panel(d, 120, 24, 60, 28, 2);
        const int base_y = 440 - (int)U.credits_y;
        for (u32 i = 0; i < OSK_ARRAY_COUNT(k_credits); i++) {
            const int y = base_y + (int)i * (LH + 4);
            if (y < 36 || y > 476) continue;
            const char *ln = k_credits[i];
            if (!ln[0]) continue;
            const int x = (SCREEN_W - (int)strlen(ln) * GW) / 2;
            d->text(d->user, x, y, ln[0] == '-' ? C_TITLE : i == 0 ? C_GOLD : C_WHITE, ln);
        }
        d->text(d->user, 220, 504, C_DIM, "@& SPEED   ~ / } EXIT CREDITS");
        break;
    }
    case OSK_UI_CONFIRM_QUIT: {
        static const char *yn[2] = {"NO - KEEP PLAYING", "YES - QUIT TO TITLE"};
        draw_list_menu(d, "QUIT TO TITLE?", yn, 2, U.m[OSK_UI_CONFIRM_QUIT].sel, NULL, "UNSAVED PROGRESS WILL BE LOST");
        break;
    }
    default: break;
    }
    ui_quantity_draw(d);
    osk_ui_draw_status(d);
}

/* ------------------------------------------------------------------ settings file */
#define CHUNK_SETTINGS OSK_FOURCC('S', 'E', 'T', 'T')

void osk_ui_settings_from_ini(const OskIniOverrides *ini) {
    OskUiSettings *s = &U.settings;
    if (!ini) return;
    s->autosave_rest = ini->save_on_rest, s->autosave_wait = ini->save_on_wait, s->autosave_travel = ini->save_on_travel;
    s->autosave_character = ini->save_on_pause && ini->autosave_every_x_mins > 0.f;
    if (ini->autosave_every_x_mins >= 1.f) s->autosave_minutes = (s32)ini->autosave_every_x_mins;
    osk_ui_set_quantity_threshold(ini->inventory_ask_quantity_at);
}
u32 osk_ui_settings_image(void *buf, u32 cap) {
    OskSaveWriter w;
    osk_save_writer_init(&w, buf, cap);
    osk_save_put(&w, CHUNK_SETTINGS, 2, &U.settings, sizeof U.settings);
    OskSaveMeta m;
    memset(&m, 0, sizeof m);
    m.label = "settings";
    return osk_save_finish(&w, &m);
}

int osk_ui_settings_from_image(const void *data, u32 size) {
    OskSaveImage img;
    if (osk_save_parse(data, size, &img) != OSK_OK) return 0;
    u32 n = 0, version = 0;
    const void *p = osk_save_find(&img, CHUNK_SETTINGS, &n, &version);
    if (!p || n < 16) return 0;
    OskUiSettings s = U.settings; /* a file from before the newer settings keeps their defaults */
    memcpy(&s, p, n < sizeof s ? n : sizeof s);
    if (version < 2) s.subtitles_dialogue = 1; /* the switch did nothing then, and the lines were always there */
    if (!(s.timescale >= 0.f && s.timescale <= 10000.f) || !(s.music_volume >= 0.f && s.music_volume <= 1.f)) return 0;
    if (!(s.hud_scale >= 1.f && s.hud_scale <= 4.f)) s.hud_scale = 1.f; /* osk_hud_set_scale clamps the rest */
    if (!(s.subtitle_scale >= 1.f && s.subtitle_scale <= 4.f)) s.subtitle_scale = 1.f;
    if (!(s.fade_actor >= 0.f && s.fade_actor <= 1.f)) s.fade_actor = 1.f;
    if (!(s.fade_item >= 0.f && s.fade_item <= 1.f)) s.fade_item = 1.f;
    if (!(s.fade_object >= 0.f && s.fade_object <= 1.f)) s.fade_object = 1.f;
    if (!(s.look >= 0.f && s.look <= 1.f)) s.look = 0.5f;
    if (!(s.brightness >= 0.f && s.brightness <= 1.f)) s.brightness = 0.5f;
    if (!(s.eye_swing >= 0.f && s.eye_swing <= 1.f)) s.eye_swing = OSK_EYE_SWING_DEFAULT;
    if (s.difficulty < 0 || s.difficulty > 5) s.difficulty = 2;
    if (!(s.hud_opacity >= 0.f && s.hud_opacity <= 1.f)) s.hud_opacity = 1.f;
    if (!(s.master_volume >= 0.f && s.master_volume <= 1.f)) s.master_volume = 1.f;
    if (!(s.effects_volume >= 0.f && s.effects_volume <= 1.f)) s.effects_volume = 1.f;
    if (!(s.voice_volume >= 0.f && s.voice_volume <= 1.f)) s.voice_volume = 1.f;
    s.dialogue_font_scale = dialogue_scale(s.dialogue_font_scale);
    if (!(s.fov >= OSK_FOV_MIN && s.fov <= OSK_FOV_MAX)) s.fov = 0.f;
    if (s.quantity_threshold < 2) s.quantity_threshold = 5;
    if (s.autosave_minutes < 1 || s.autosave_minutes > 1440) s.autosave_minutes = 15;
    u32 used = 0;
    for (int i = 0; i < OSK_ACT_COUNT; i++) used |= s.keybinds[i];
    if (!used) default_binds(&s);
    else if (n < offsetof(OskUiSettings, more_binds) + sizeof s.more_binds) { /* from before these: the button the others leave */
        memset(s.more_binds, 0, sizeof s.more_binds);
        const u32 left = PAD_BUTTONS & ~used;
        s.more_binds[OSK_ACT_FAVORITES - OSK_ACT_COUNT] = left & OSK_BTN_UP ? OSK_BTN_UP : left & (u32)(-(s32)left);
    }
    s.swap_sticks = s.swap_sticks != 0;
    U.settings = s;
    return 1;
}
