/* The game's own help: the boxes that explain a thing the first time it is met, and the manual in the journal's system
 * page. Every title and text is a message in the player's data; only which one belongs where is here, as in TESV.exe. */
#include <stdio.h>
#include <string.h>

#include "game/settings.h"
#include "ui/ui_data.h"
#include "ui/ui_help.h"
#include "ui/ui_internal.h"

/* ---- the controls' names in a text: "Press [Activate] to ..." ---- */
const char *osk_ui_controls_touch_name(u32 b) {
    return ui_say(b == OSK_BTN_FRONT_LEFT ? "Screen: left" : b == OSK_BTN_FRONT_RIGHT ? "Screen: right" : b == OSK_BTN_REAR_LEFT ? "Rear pad: left" :
                  b == OSK_BTN_REAR_RIGHT ? "Rear pad: right" : "");
}
static const char *button_word(u32 b) {
    switch (b) {
    case OSK_BTN_CROSS: return "X";
    case OSK_BTN_CIRCLE: return "Circle";
    case OSK_BTN_SQUARE: return "Square";
    case OSK_BTN_TRIANGLE: return "Triangle";
    case OSK_BTN_L: return "L";
    case OSK_BTN_R: return "R";
    case OSK_BTN_UP: return "Up";
    case OSK_BTN_DOWN: return "Down";
    case OSK_BTN_LEFT: return "Left";
    case OSK_BTN_RIGHT: return "Right";
    case OSK_BTN_SELECT: return "Select";
    case OSK_BTN_START: return "Start";
    case OSK_BTN_EXT_L2: return "L2";
    case OSK_BTN_EXT_R2: return "R2";
    case OSK_BTN_EXT_L3: return "L3";
    case OSK_BTN_EXT_R3: return "R3";
    case OSK_BTN_FRONT_LEFT: case OSK_BTN_FRONT_RIGHT: case OSK_BTN_REAR_LEFT: case OSK_BTN_REAR_RIGHT: return osk_ui_controls_touch_name(b);
    default: return NULL;
    }
}
static const char *control_word(const char *t, u32 n, int menu) {
    static const char *const k_fixed[][2] = {
        {"Look", "the right stick"}, {"Move", "the left stick"}, {"Pause", "Start"}, {"Wait", "Select + Triangle"},
        {"Accept", "X"}, {"Cancel", "Circle"}, {"RotatePick", "the left stick"}, {"RotateLock", "the right stick"}, {"LeftEquip", "L"},
        {"RightEquip", "R"}, {"ChargeItem", "Select"}, {"XButton", "Square"}, {"YButton", "Triangle"}, {"NextPage", "R"}, {"PrevPage", "L"},
        {"Rotate", "the right stick"}, {"Left", "Left"}, {"Right", "Right"},
    };
    if (menu && n == 8 && !strncmp(t, "Activate", 8)) return "X"; /* the menus' keys are never moved */
    if (n == 4 && osk_ui_settings()->swap_sticks && (!strncmp(t, "Look", 4) || !strncmp(t, "Move", 4))) return *t == 'L' ? "the left stick" : "the right stick";
    if (n == 4 && !strncmp(t, "Wait", 4) && osk_ui_controls_button(OSK_ACT_WAIT)) return button_word(osk_ui_controls_button(OSK_ACT_WAIT));
    for (u32 i = 0; i < OSK_ARRAY_COUNT(k_fixed); i++)
        if (strlen(k_fixed[i][0]) == n && !strncmp(k_fixed[i][0], t, n)) return k_fixed[i][1];
    for (int i = 0; i < OSK_ACT_ALL; i++) {
        const char *a = osk_ui_controls_action_name(i);
        if (strlen(a) == n && !strncmp(a, t, n)) return button_word(osk_ui_controls_button(i));
    }
    return NULL;
}
static void names(char *out, u32 cap, const char *t, int menu) {
    u32 o = 0;
    while (*t && o + 1 < cap) {
        const char *e = *t == '[' ? strchr(t, ']') : NULL;
        if (!e) {
            if (*t != '\r') out[o++] = *t;
            t++;
            continue;
        }
        const u32 n = (u32)(e - t - 1);
        const char *w = control_word(t + 1, n, menu);
        o += (u32)snprintf(out + o, cap - o, "%.*s", w ? (int)strlen(w) : (int)n, w ? w : t + 1);
        if (o >= cap) o = cap - 1;
        t = e + 1;
    }
    out[o] = 0;
}
void osk_ui_control_names(char *out, u32 cap, const char *text) { names(out, cap, text, 0); }

/* What the player set in the settings' control list: his buttons become the ones the game listens to. L2, R2, L3 and R3 of a
 * controller do what they always did (sprint, shout, sneak, the view) beside the pad's own, until they are given something.
 * Left and right on the direction pad are the favorites' quick keys wherever no action has them, as on the original's controllers
 * (controlmap.txt: Hotkey1, Hotkey2). */
void osk_ui_controls_apply(OskInput *in) {
    static const u32 more[OSK_ACT_MORE] = {OSK_BTN_UP, OSK_BTN_DO_WAIT, OSK_BTN_DO_INVENTORY, OSK_BTN_DO_MAGIC, OSK_BTN_DO_MAP, OSK_BTN_DO_SKILLS};
    u32 plain[OSK_ACT_ALL], all = OSK_BTN_TOUCH, used = 0;
    const u32 b = in->buttons, p = in->pressed;
    osk_ui_controls_defaults(plain);
    for (int i = 0; i < OSK_ACT_ALL; i++) all |= plain[i] | osk_ui_controls_button(i), used |= osk_ui_controls_button(i);
    all |= OSK_BTN_LEFT | OSK_BTN_RIGHT;
    in->buttons &= ~all, in->pressed &= ~all;
    for (int i = 0; i < OSK_ACT_ALL; i++) {
        const u32 to = i >= OSK_ACT_COUNT ? more[i - OSK_ACT_COUNT] : i == OSK_ACT_SHOUT ? OSK_BTN_EXT_R2 : plain[i], mine = osk_ui_controls_button(i);
        if (b & mine) in->buttons |= to;
        if (p & mine) in->pressed |= to;
    }
    for (int k = 0; k < 2; k++) {
        const u32 pad = k ? OSK_BTN_RIGHT : OSK_BTN_LEFT, to = k ? OSK_BTN_DO_KEY2 : OSK_BTN_DO_KEY1;
        if (used & pad) continue;
        if (b & pad) in->buttons |= to;
        if (p & pad) in->pressed |= to;
    }
    if (osk_ui_settings()->swap_sticks) {
        const f32 x = in->lx, y = in->ly;
        in->lx = in->rx, in->ly = in->ry, in->rx = x, in->ry = y;
    }
}

/* ---- the manual, in the order of the console's form list (FLST 00000165) ---- */
static const u32 k_manual[] = {
    0x170EF, 0xF7EA4, 0xF810F, 0xF810D, 0xF8111, 0x10D9A7, 0x10D9AD, 0xF8113, 0xFCEF0, 0x10DEA8, 0x10FC32, 0x10C330, 0xF7EA2, 0x10E003,
    0xF7EA5, 0x10D9A2, 0x10D9A9, 0xF7CBA, 0x10D9AE, 0x10D9A6, 0x10D9A5, 0xF77EE, 0x10D9AF, 0x10D9A8, 0xCF27F, 0xCF289, 0x10D9AA, 0x10D9AC,
    0x10D9AB, 0x10705D, 0xF81DC, 0x106BD6, 0x184, 0xF627A, 0xCF288, 0x10701F, 0xCF2C1, 0x10701E, 0x10D9A4, 0x10C1D6, 0x10D9A3, 0x10C332,
};
static int message(u32 form, char *title, u32 tcap, char *text, u32 cap, int menu) {
    static char raw[OSK_UI_HELP_TEXT];
    OskRecMesg m;
    if (!ui_row("MESG", form, &m, sizeof m)) return 0;
    if (title) ui_stru(m.title, title, tcap);
    if (text) ui_stru(m.text, raw, sizeof raw), names(text, cap, raw, menu);
    return 1;
}
u32 osk_ui_help_count(void) { return OSK_ARRAY_COUNT(k_manual); }
int osk_ui_help_topic(u32 i, char *title, u32 tcap, char *text, u32 cap) {
    return i < OSK_ARRAY_COUNT(k_manual) && message(k_manual[i], title, tcap, text, cap, 0);
}

/* ---- the first time ---- */
static const struct { u32 form; u8 menu; } k_first[OSK_HELP_COUNT] = {
    [OSK_HELP_LOCKPICKING] = {0x17C, 1}, [OSK_HELP_FORGE] = {0xF7C3F, 1}, [OSK_HELP_COOKING] = {0x10D9A4, 1}, [OSK_HELP_SMELTER] = {0xFFCDD, 1},
    [OSK_HELP_TANNING] = {0x10701D, 1}, [OSK_HELP_ENCHANTING] = {0xF77ED, 1}, [OSK_HELP_GRINDSTONE] = {0xF7C3E, 1},
    [OSK_HELP_WORKBENCH] = {0xF7C3D, 1}, [OSK_HELP_ALCHEMY] = {0xF7C3C, 1}, [OSK_HELP_BARTER] = {0x10705B, 1}, [OSK_HELP_LEVEL_UP] = {0x178, 1},
    [OSK_HELP_WORLD_MAP] = {0xF7EA6, 1}, [OSK_HELP_JOURNAL] = {0xF7EA3, 1}, [OSK_HELP_LOW_HEALTH] = {0x10CC2A, 0},
    [OSK_HELP_LOW_MAGICKA] = {0x10CC2C, 0}, [OSK_HELP_LOW_STAMINA] = {0x10CC2B, 0}, [OSK_HELP_JAIL] = {0x10E000, 0},
    [OSK_HELP_FOLLOWER] = {0x10E004, 0}, [OSK_HELP_RECHARGE] = {0x10F718, 1}, [OSK_HELP_FAVORITES] = {0x10FE3D, 0},
};
static u32 s_seen;
static int s_on;
OSK_STATIC_ASSERT(OSK_HELP_COUNT <= 32, "the first-time boxes seen are bits of one word in the save");

void osk_ui_help_enable(int on) { s_on = on; }
u32 osk_ui_help_seen(void) { return s_seen; }
void osk_ui_help_set_seen(u32 bits) { s_seen = bits; }
void osk_ui_help_first(OskUiHelp what) {
    char title[96], text[1024];
    if (!s_on || (u32)what >= OSK_HELP_COUNT || s_seen >> what & 1u) return;
    if (!message(k_first[what].form, title, sizeof title, text, sizeof text, k_first[what].menu)) return;
    if (ui_help_box(title, text)) s_seen |= 1u << what;
}
void ui_help_menu(OskUiScreen s) {
    if (s == OSK_UI_LOCK) osk_ui_help_first(OSK_HELP_LOCKPICKING);
    else if (s == OSK_UI_BARTER) osk_ui_help_first(OSK_HELP_BARTER);
    else if (s == OSK_UI_MAP) osk_ui_help_first(OSK_HELP_WORLD_MAP);
    else if (s == OSK_UI_PAUSE) osk_ui_help_first(OSK_HELP_JOURNAL);
}
void ui_help_bench(u32 keyword) {
    static const struct { u32 keyword; OskUiHelp what; } k[] = {
        {0x88105, OSK_HELP_FORGE}, {0xF46CE, OSK_HELP_FORGE}, {0xA5CB3, OSK_HELP_COOKING}, {0xA5CCE, OSK_HELP_SMELTER}, {0x7866A, OSK_HELP_TANNING},
        {0x88108, OSK_HELP_GRINDSTONE}, {0xADB78, OSK_HELP_WORKBENCH},
    };
    for (u32 i = 0; i < OSK_ARRAY_COUNT(k); i++)
        if (k[i].keyword == keyword) osk_ui_help_first(k[i].what);
}
