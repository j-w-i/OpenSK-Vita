/* Interactive Skyrim LE Developer Console implementation (see ui_console.h). */
#include "core/log.h"
#include "ui/ui_console.h"

#include <ctype.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <osk/records.h>
#include <osk/records_magic.h>
#include <osk/records_quest.h>

#include "ui/ui_data.h"
#include "ui/ui_internal.h"

#define PLAYER_REF 0x00000014u

typedef struct ConArgs {
    const struct ConCmd *cmd;
    u32 ref;       /* the prefix's reference, else the picked one, 0 = none */
    int player;    /* the prefix was "player." */
    int n;         /* tokens, tok[0] = the command as typed */
    char tok[OSK_CONSOLE_MAX_ARGS][OSK_CONSOLE_ARG_LEN];
} ConArgs;
typedef int (*ConHandler)(const ConArgs *a);
typedef struct ConCmd {
    const char *name;     /* what the callbacks and osk_console_flag are given */
    const char *alias[3]; /* the long name and others TESV.exe takes */
    const char *usage;    /* after the name: arguments - what it does */
    ConHandler run;
    u8 need;              /* arguments it cannot do without */
} ConCmd;

static int c_prid(const ConArgs *a), c_flag(const ConArgs *a), c_coc(const ConArgs *a), c_item(const ConArgs *a), c_remove_all(const ConArgs *a);
static int c_spell(const ConArgs *a), c_perk(const ConArgs *a), c_level(const ConArgs *a), c_advskill(const ConArgs *a);
static int c_av(const ConArgs *a), c_setstage(const ConArgs *a), c_getstage(const ConArgs *a), c_sqt(const ConArgs *a);
static int c_complete(const ConArgs *a), c_race(const ConArgs *a), c_moveto(const ConArgs *a), c_kill(const ConArgs *a);
static int c_resurrect(const ConArgs *a), c_setscale(const ConArgs *a), c_getscale(const ConArgs *a), c_tmm(const ConArgs *a);
static int c_lock(const ConArgs *a), c_enable(const ConArgs *a), c_fov(const ConArgs *a), c_set(const ConArgs *a);
static int c_help(const ConArgs *a), c_save(const ConArgs *a), c_load(const ConArgs *a), c_quit(const ConArgs *a);
static int c_clear(const ConArgs *a), c_app(const ConArgs *a), c_app_ref(const ConArgs *a), c_app_form(const ConArgs *a);

static const ConCmd k_cmds[] = {
    /* toggles (c_flag): the state is kept here, the app does the work */
    {"tgm", {"ToggleGodMode"}, "- Toggle god mode", c_flag, 0},
    {"tim", {"ToggleImmortalMode"}, "- Toggle immortal mode", c_flag, 0},
    {"tcl", {"ToggleCollision"}, "- Toggle collision", c_flag, 0},
    {"tfc", {"ToggleFlyCam", "ToggleFreeFlyCamera"}, "- Toggle free camera", c_flag, 0},
    {"tai", {"ToggleAI"}, "- Toggle AI", c_flag, 0},
    {"tcai", {"ToggleCombatAI"}, "- Toggle combat AI", c_flag, 0},
    {"tdetect", {"ToggleDetection"}, "- Toggle detection of the player", c_flag, 0},
    {"tm", {"ToggleMenus"}, "- Toggle the HUD", c_flag, 0},
    {"twf", {"ToggleWireframe"}, "- Toggle wireframe", c_flag, 0},
    {"tb", {"ToggleBorders"}, "- Toggle cell borders", c_flag, 0},
    {"tg", {"ToggleGrass"}, "- Toggle grass", c_flag, 0},
    {"ts", {"ToggleSky"}, "- Toggle the sky", c_flag, 0},
    {"tt", {"ToggleTrees"}, "- Toggle trees", c_flag, 0},
    {"tws", {"ToggleWaterSystem"}, "- Toggle water", c_flag, 0},
    {"tll", {"ToggleLODLand"}, "- Toggle distant land", c_flag, 0},
    /* references */
    {"prid", {"PickRefByID"}, "<ref> - Pick a reference (none: let go)", c_prid, 0},
    {"moveto", {"MoveTo"}, "<ref> - Move to a reference", c_moveto, 1},
    {"kill", {"KillActor"}, "- Kill the actor", c_kill, 0},
    {"killall", {"KillAllActors"}, "- Kill the actors around", c_app, 0},
    {"resurrect", {"ResurrectActor"}, "- Bring the actor back to life", c_resurrect, 0},
    {"resetai", {"ResetAI"}, "- Restart the actor's AI", c_app_ref, 0},
    {"setplayerteammate", {"SetPlayerTeammate"}, "<0|1> - Whether the actor goes with the player and does as told", c_app_ref, 1},
    {"lock", {"LockObject"}, "[level] - Lock the reference", c_lock, 0},
    {"unlock", {"UnlockObject"}, "- Unlock the reference", c_lock, 0},
    {"enable", {NULL}, "- Enable the reference", c_enable, 0},
    {"disable", {NULL}, "- Disable the reference", c_enable, 0},
    {"setscale", {"SetObjectScale"}, "<scale> - Scale the reference", c_setscale, 1},
    {"getscale", {"GetObjectScale"}, "- The reference's scale", c_getscale, 0},
    {"sexchange", {"SexChange"}, "- Change the actor's sex", c_app, 0},
    {"setrace", {NULL}, "<race> - Change the player's race, to its default looks", c_app, 1},
    /* the player and other actors */
    {"additem", {"AddItemToContainer"}, "<form> [count] - Add an item", c_item, 1},
    {"removeitem", {"RemoveItemFromContainer"}, "<form> [count] - Remove an item", c_item, 1},
    {"removeallitems", {"RemoveAllItems"}, "- Take everything away", c_remove_all, 0},
    {"drop", {"Drop"}, "<form> [count] - Drop an item", c_app_form, 1},
    {"equipitem", {"EquipItem"}, "<form> - Put an item on or in hand", c_app_form, 1},
    {"unequipitem", {"UnequipItem"}, "<form> - Take it off", c_app_form, 1},
    {"placeatme", {"PlaceAtMe"}, "<form> [count] [distance] - Make an actor in front of the reference", c_app_form, 1},
    {"pms", {"PlayMagicShaderVisuals"}, "<effect shader> [seconds] - Put a magic effect's look on the reference", c_app_form, 1},
    {"sms", {"StopMagicShaderVisuals"}, "<effect shader> - Take it off", c_app_form, 1},
    {"addspell", {"AddSpellToActor"}, "<form> - Teach a spell", c_spell, 1},
    {"addfac", {"AddToFaction"}, "<faction> [rank] - Put the actor in a faction", c_app_form, 1},
    {"removefac", {"RemoveFromFaction", "RemoveFac"}, "<faction> - Take the actor out of a faction", c_app_form, 1},
    {"removespell", {"RemoveSpellFromActor"}, "<form> - Take a spell away", c_app_form, 1},
    {"addshout", {"AddShoutToActor"}, "<form> - Teach a shout", c_app_form, 1},
    {"addperk", {"AddPerkToActor"}, "<form> - Add a perk", c_perk, 1},
    {"removeperk", {"RemovePerkFromActor"}, "<form> - Take a perk away", c_app_form, 1},
    {"setlevel", {"SetActorLevel"}, "<level> - Set the level", c_level, 1},
    {"advskill", {"AdvancePCSkill", "AdvSkill"}, "<skill> <amount> - Add skill experience", c_advskill, 2},
    {"getav", {"GetActorValue"}, "<av> - An actor value", c_av, 1},
    {"setav", {"SetActorValue"}, "<av> <value> - Set an actor value", c_av, 2},
    {"modav", {"ModActorValue"}, "<av> <delta> - Change an actor value", c_av, 2},
    {"forceav", {"ForceActorValue"}, "<av> <value> - Force an actor value", c_av, 2},
    {"damageav", {"DamageActorValue"}, "<av> <amount> - Damage an actor value (the maximum stays)", c_av, 2},
    {"restoreav", {"RestoreActorValue"}, "<av> <amount> - Restore a damaged actor value", c_av, 2},
    {"psb", {"PlayerSpellBook"}, "- Every spell for the player", c_app, 0},
    {"inv", {"ShowInventory"}, "- What the reference carries", c_app, 0},
    {"showracemenu", {"ShowRaceMenu"}, "- Open the character creator", c_race, 0},
    /* quests */
    {"setstage", {"SetStage"}, "<quest> <stage> - Set a quest's stage", c_setstage, 2},
    {"getstage", {"GetStage"}, "<quest> - A quest's stage", c_getstage, 1},
    {"startquest", {"StartQuest"}, "<quest> - Start a quest", c_app, 1},
    {"stopquest", {"StopQuest"}, "<quest> - Stop a quest", c_app, 1},
    {"completequest", {"CompleteQuest"}, "<quest> - Complete a quest", c_complete, 1},
    {"sqt", {"ShowQuestTargets"}, "- The active quest's targets", c_sqt, 0},
    {"sqv", {"ShowQuestVars"}, "<quest> - A quest's state", c_app, 1},
    {"setpqv", {"SetPapyrusQuestVar"}, "<quest> <variable> <value> - Set a variable of a quest's script", c_app, 3},
    {"sqs", {"ShowQuestStages"}, "<quest> - A quest's stages", c_app, 1},
    {"movetoqt", {"MoveToQuestTarget"}, "[quest] - Go to the quest's target", c_app, 0},
    /* world */
    {"coc", {"CenterOnCell"}, "<cell> - Go to a cell", c_coc, 1},
    {"coe", {"CenterOnExterior", "CenterOnWorld"}, "<x> <y> - Go to an exterior cell", c_app, 2},
    {"tmm", {"ToggleMapMarkers"}, "<0|1> [discovered] [fast travel] - Map markers", c_tmm, 1},
    {"imod", {"ApplyImageSpaceModifier"}, "<form> - Put a screen effect on", c_app_form, 1},
    {"rimod", {"RemoveImageSpaceModifier"}, "<form> - Take a screen effect off", c_app_form, 1},
    {"fw", {"ForceWeather"}, "<weather> - Change the weather at once", c_app_form, 1},
    {"sw", {"SetWeather"}, "<weather> - Change the weather slowly", c_app_form, 1},
    {"rw", {"ReleaseWeatherOverride"}, "- Let the weather go its way", c_app, 0},
    {"sgtm", {"SetGlobalTimeMultiplier"}, "<multiplier> - Speed of the game", c_app, 1},
    {"fov", {"SetCameraFOV"}, "<degrees> [first person] - Field of view", c_fov, 1},
    {"sucsm", {"SetUFOCamSpeedMult"}, "<multiplier> - Speed of the free camera", c_app, 1},
    {"set", {NULL}, "<global> to <value> - Set a global", c_set, 2},
    /* the game */
    {"save", {"SaveGame"}, "[name] - Save", c_save, 0},
    {"load", {"LoadGame"}, "[name] - Load", c_load, 0},
    {"qqq", {"QuitGame"}, "- Quit", c_quit, 0},
    {"clear", {"ClearConsole", "cls"}, "- Empty this log", c_clear, 0},
    {"help", {NULL}, "[text] [0 all|1 commands|2 settings|4 forms] - Search", c_help, 0},
};

static const char *const k_presets[] = {
    "tgm", "tcl", "tfc", "tai", "tcai", "tm", "tmm 1", "showracemenu",
    "set timescale to 20", "player.additem f 1000", "psb", "movetoqt", "unlock", "help"
};

static struct {
    int open;
    u32 target_ref;
    OskConsoleCallbacks cb;
    /* output ring buffer */
    char log[OSK_CONSOLE_LOG_LINES][OSK_CONSOLE_LINE_LEN];
    u32 log_head; /* next write index */
    u32 log_count;
    /* command history */
    char hist[OSK_CONSOLE_HIST_MAX][OSK_CONSOLE_INPUT_LEN];
    u32 hist_count;
    int hist_pos;
    /* current input line */
    char input[OSK_CONSOLE_INPUT_LEN];
    u32 input_len;
    /* Vita D-pad quick preset selector when no hardware keyboard */
    int preset_sel;
    int kb, kr, kc; /* the keyboard: shown, its row and column */
    f32 rep; /* until a held direction counts again */
    u8 flag[OSK_ARRAY_COUNT(k_cmds)]; /* the toggles, by command */
} C;

void osk_console_init(void) {
    memset(&C, 0, sizeof C);
    C.hist_pos = -1;
}

void osk_console_set_callbacks(const OskConsoleCallbacks *cb) {
    if (cb) C.cb = *cb;
    else memset(&C.cb, 0, sizeof C.cb);
}

void osk_console_open(int open) {
    C.open = open != 0;
    C.hist_pos = -1;
    C.kb = 0;
}

void osk_console_toggle(void) { osk_console_open(!C.open); }
int osk_console_is_open(void) { return C.open; }

void osk_console_set_target(u32 ref_form_id) { C.target_ref = ref_form_id; }
u32 osk_console_target(void) { return C.target_ref; }

void osk_console_clear_log(void) {
    C.log_head = 0;
    C.log_count = 0;
}

void osk_console_print(const char *fmt, ...) {
    char buf[OSK_CONSOLE_LINE_LEN];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    snprintf(C.log[C.log_head], OSK_CONSOLE_LINE_LEN, "%s", buf);
    C.log_head = (C.log_head + 1u) % OSK_CONSOLE_LOG_LINES;
    if (C.log_count < OSK_CONSOLE_LOG_LINES) C.log_count++;
#ifndef __vita__
    OSK_LOGI("console: %s", buf); /* (what a test script asked for) */
#endif
}

u32 osk_console_log_count(void) { return C.log_count; }

const char *osk_console_log_line(u32 age_from_newest) {
    if (age_from_newest >= C.log_count) return "";
    u32 idx = (C.log_head + OSK_CONSOLE_LOG_LINES - 1u - age_from_newest) % OSK_CONSOLE_LOG_LINES;
    return C.log[idx];
}

static const ConCmd *find_cmd(const char *name) {
    for (u32 i = 0; i < OSK_ARRAY_COUNT(k_cmds); i++) {
        const ConCmd *c = &k_cmds[i];
        if (!strcasecmp(name, c->name)) return c;
        for (u32 k = 0; k < OSK_ARRAY_COUNT(c->alias) && c->alias[k]; k++)
            if (!strcasecmp(name, c->alias[k])) return c;
    }
    return NULL;
}
const char *osk_console_command(const char *name) {
    const ConCmd *c = name ? find_cmd(name) : NULL;
    return c ? c->name : NULL;
}
int osk_console_flag(const char *flag_name) {
    const ConCmd *c = flag_name ? find_cmd(flag_name) : NULL;
    return c && c->run == c_flag ? C.flag[c - k_cmds] : 0;
}

static int parse_hex_u32(const char *s, u32 *out) {
    if (!s || !*s) return 0;
    char *end = NULL;
    unsigned long v = strtoul(s, &end, 16);
    if (end == s || *end != '\0') return 0;
    *out = (u32)v;
    return 1;
}

static int parse_int_s32(const char *s, s32 *out) {
    if (!s || !*s) return 0;
    char *end = NULL;
    long v = strtol(s, &end, 0);
    if (end == s || *end != '\0') return 0;
    *out = (s32)v;
    return 1;
}

static int parse_f32(const char *s, f32 *out) {
    if (!s || !*s) return 0;
    char *end = NULL;
    float v = strtof(s, &end);
    if (end == s || *end != '\0') return 0;
    *out = v;
    return 1;
}

static int ci_contains(const char *hay, const char *needle) {
    if (!needle || !*needle) return 1;
    if (!hay) return 0;
    size_t nlen = strlen(needle);
    for (; *hay; hay++)
        if (strncasecmp(hay, needle, nlen) == 0) return 1;
    return 0;
}

static int tokenize(const char *line, char toks[OSK_CONSOLE_MAX_ARGS][OSK_CONSOLE_ARG_LEN]) {
    const int max = (int)OSK_CONSOLE_ARG_LEN - 1;
    int n = 0;
    const char *p = line;
    while (*p && n < (int)OSK_CONSOLE_MAX_ARGS) {
        while (*p && isspace((unsigned char)*p)) p++;
        if (!*p || *p == ';') break;
        char *dst = toks[n];
        int len = 0;
        if (*p == '"') {
            p++;
            while (*p && *p != '"') { if (len < max) dst[len++] = *p; p++; }
            if (*p == '"') p++;
        } else {
            while (*p && !isspace((unsigned char)*p) && *p != ';') { if (len < max) dst[len++] = *p; p++; }
        }
        dst[len] = '\0';
        n++;
    }
    return n;
}

static void push_history(const char *line) {
    if (!line || !line[0]) return;
    if (C.hist_count > 0 && strcmp(C.hist[(C.hist_count - 1u) % OSK_CONSOLE_HIST_MAX], line) == 0) return;
    snprintf(C.hist[C.hist_count % OSK_CONSOLE_HIST_MAX], OSK_CONSOLE_INPUT_LEN, "%s", line);
    C.hist_count++;
    C.hist_pos = -1;
}

/* ---------------- the commands ---------------- */
static int usage(const ConCmd *c) {
    osk_console_print("Usage: %s %s", c->name, c->usage);
    return 0;
}
static int unavailable(const ConCmd *c) {
    osk_console_print("%s: not available in this game", c->name);
    return 0;
}
static u32 actor_of(const ConArgs *a) { return a->ref ? a->ref : PLAYER_REF; }
/* A reference must have been picked: TESV.exe never takes the player for these. */
static int need_ref(const ConArgs *a) {
    if (a->ref) return 1;
    osk_console_print("%s: no reference picked (prid <ref>)", a->cmd->name);
    return 0;
}
/* A form by its hexadecimal id or its editor id. */
static int parse_form(const char *s, u32 *out) {
    if (!strcasecmp(s, "player")) { *out = PLAYER_REF; return 1; }
    if (parse_hex_u32(s, out)) return 1;
    if (ui_row("EDHX", osk_rec_edid_hash(s), out, sizeof *out) && *out) return 1;
    osk_console_print("No form '%s'", s);
    return 0;
}

static int c_prid(const ConArgs *a) {
    if (a->n < 2) {
        C.target_ref = 0;
        osk_console_print("Target cleared");
        return 1;
    }
    u32 r = 0;
    if (!parse_form(a->tok[1], &r)) return 0;
    C.target_ref = r;
    osk_console_print("Target set to %08X", (unsigned)r);
    return 1;
}
static int c_flag(const ConArgs *a) {
    u8 *f = &C.flag[a->cmd - k_cmds];
    int state = !*f;
    if (C.cb.toggle_flag && !C.cb.toggle_flag(C.cb.user, a->cmd->name, &state)) return unavailable(a->cmd);
    *f = state != 0;
    osk_console_print("%s -> %s", a->cmd->alias[0], *f ? "ON" : "OFF");
    return 1;
}
static int c_coc(const ConArgs *a) {
    if (!C.cb.coc) return unavailable(a->cmd);
    const int ok = C.cb.coc(C.cb.user, a->tok[1]);
    osk_console_print(ok ? "Going to %s" : "Unknown cell: %s", a->tok[1]);
    return ok;
}
static int c_remove_all(const ConArgs *a) {
    if (!C.cb.add_item) return unavailable(a->cmd);
    const int ok = C.cb.add_item(C.cb.user, actor_of(a), 0, 0); /* (no form: all of them) */
    osk_console_print(ok ? "Took everything from %08X" : "%08X carries nothing here", (unsigned)actor_of(a));
    return ok;
}
static int c_item(const ConArgs *a) {
    const int remove = !strcmp(a->cmd->name, "removeitem");
    u32 form = 0;
    s32 count = 1;
    if (!C.cb.add_item) return unavailable(a->cmd);
    if (!parse_form(a->tok[1], &form)) return 0;
    if (!form) { osk_console_print("No form '%s'", a->tok[1]); return 0; } /* (0 is "everything" to add_item: removeallitems) */
    if (a->n >= 3 && !parse_int_s32(a->tok[2], &count)) { osk_console_print("Invalid count: %s", a->tok[2]); return 0; }
    if (count < 1) count = 1;
    const int ok = C.cb.add_item(C.cb.user, actor_of(a), form, remove ? -count : count);
    if (ok) osk_console_print("%s %d x %08X (%08X)", remove ? "Removed" : "Added", (int)count, (unsigned)form, (unsigned)actor_of(a));
    else osk_console_print("Failed: %s %08X", a->cmd->name, (unsigned)form);
    return ok;
}
static int c_spell(const ConArgs *a) {
    u32 form = 0;
    if (!C.cb.add_spell) return unavailable(a->cmd);
    if (!parse_form(a->tok[1], &form)) return 0;
    const int ok = C.cb.add_spell(C.cb.user, actor_of(a), form);
    osk_console_print(ok ? "Added spell %08X" : "Failed to add spell %08X", (unsigned)form);
    return ok;
}
static int c_perk(const ConArgs *a) {
    u32 form = 0;
    if (!C.cb.add_perk) return unavailable(a->cmd);
    if (!parse_form(a->tok[1], &form)) return 0;
    const int ok = C.cb.add_perk(C.cb.user, actor_of(a), form);
    osk_console_print(ok ? "Added perk %08X" : "Failed to add perk %08X", (unsigned)form);
    return ok;
}
static int c_level(const ConArgs *a) {
    s32 lvl = 0;
    if (!C.cb.set_level) return unavailable(a->cmd);
    if (!parse_int_s32(a->tok[1], &lvl) || lvl < 1) return usage(a->cmd);
    const int ok = C.cb.set_level(C.cb.user, actor_of(a), lvl);
    if (ok) osk_console_print("Level set to %d", (int)lvl);
    else osk_console_print("Failed to set level");
    return ok;
}
static int c_advskill(const ConArgs *a) {
    f32 amt = 0.0f;
    if (!C.cb.adv_skill) return unavailable(a->cmd);
    if (!parse_f32(a->tok[2], &amt)) return usage(a->cmd);
    const int ok = C.cb.adv_skill(C.cb.user, a->tok[1], amt);
    if (ok) osk_console_print("Advanced %s by %.1f", a->tok[1], (double)amt);
    else osk_console_print("Unknown skill: %s", a->tok[1]);
    return ok;
}
static int c_av(const ConArgs *a) {
    const char *n = a->cmd->name;
    const int op = !strcmp(n, "getav") ? 0 : !strcmp(n, "setav") ? 1 : !strcmp(n, "modav") ? 2 : !strcmp(n, "damageav") ? 4
                 : !strcmp(n, "restoreav") ? 5 : 3;
    f32 val = 0.0f, out = 0.0f;
    if (!C.cb.actor_value) return unavailable(a->cmd);
    if (op && !parse_f32(a->tok[2], &val)) { osk_console_print("Invalid value: %s", a->tok[2]); return 0; }
    if (!C.cb.actor_value(C.cb.user, actor_of(a), op, a->tok[1], val, &out)) {
        osk_console_print("Unknown actor value: %s", a->tok[1]);
        return 0;
    }
    if (!op) osk_console_print("GetActorValue: %s >> %.2f", a->tok[1], (double)out);
    else osk_console_print("%s %s %.2f", n, a->tok[1], (double)val);
    return 1;
}
static int c_setstage(const ConArgs *a) {
    s32 stage = 0;
    if (!C.cb.set_stage) return unavailable(a->cmd);
    if (!parse_int_s32(a->tok[2], &stage)) return usage(a->cmd);
    const int ok = C.cb.set_stage(C.cb.user, a->tok[1], stage);
    if (ok) osk_console_print("Quest %s stage -> %d", a->tok[1], (int)stage);
    else osk_console_print("Quest %s: stage %d not set", a->tok[1], (int)stage);
    return ok;
}
static int c_getstage(const ConArgs *a) {
    s32 stage = 0;
    if (!C.cb.get_stage) return unavailable(a->cmd);
    const int ok = C.cb.get_stage(C.cb.user, a->tok[1], &stage);
    if (ok) osk_console_print("GetStage: %s >> %d", a->tok[1], (int)stage);
    else osk_console_print("Unknown quest: %s", a->tok[1]);
    return ok;
}
static void print_lines(char *s) {
    for (char *e; s && *s; s = e) {
        e = strchr(s, '\n');
        if (e) *e++ = '\0';
        osk_console_print("%s", s);
    }
}
static int c_sqt(const ConArgs *a) {
    char buf[512] = "";
    if (!C.cb.sqt) return unavailable(a->cmd);
    if (!C.cb.sqt(C.cb.user, buf, sizeof buf) || !buf[0]) snprintf(buf, sizeof buf, "No active quest targets.");
    print_lines(buf);
    return 1;
}
static int c_complete(const ConArgs *a) {
    if (!C.cb.complete_quest) return unavailable(a->cmd);
    const int ok = C.cb.complete_quest(C.cb.user, a->tok[1]);
    osk_console_print(ok ? "Completed quest %s" : "Unknown quest: %s", a->tok[1]);
    return ok;
}
static int c_race(const ConArgs *a) {
    if (!C.cb.show_race_menu || !C.cb.show_race_menu(C.cb.user)) return unavailable(a->cmd);
    osk_console_print("Opening the race menu");
    return 1;
}
static int c_moveto(const ConArgs *a) {
    u32 dest = 0;
    if (!C.cb.move_to) return unavailable(a->cmd);
    if (!parse_form(a->tok[1], &dest)) return 0;
    const u32 mover = a->player ? PLAYER_REF : actor_of(a);
    const int ok = C.cb.move_to(C.cb.user, mover, dest);
    if (ok) osk_console_print("Moved %08X to %08X", (unsigned)mover, (unsigned)dest);
    else osk_console_print("MoveTo failed");
    return ok;
}
static int c_kill(const ConArgs *a) {
    if (!C.cb.kill) return unavailable(a->cmd);
    const int ok = C.cb.kill(C.cb.user, actor_of(a));
    osk_console_print(ok ? "Killed %08X" : "Kill failed: %08X", (unsigned)actor_of(a));
    return ok;
}
static int c_resurrect(const ConArgs *a) {
    if (!C.cb.resurrect) return unavailable(a->cmd);
    const int ok = C.cb.resurrect(C.cb.user, actor_of(a));
    osk_console_print(ok ? "Resurrected %08X" : "Resurrect failed: %08X", (unsigned)actor_of(a));
    return ok;
}
static int c_setscale(const ConArgs *a) {
    f32 sc = 0.0f;
    if (!C.cb.set_scale) return unavailable(a->cmd);
    if (!parse_f32(a->tok[1], &sc) || !(sc > 0.0f)) return usage(a->cmd);
    const int ok = C.cb.set_scale(C.cb.user, actor_of(a), sc);
    if (ok) osk_console_print("Scale(%08X) = %.2f", (unsigned)actor_of(a), (double)sc);
    else osk_console_print("SetScale failed");
    return ok;
}
static int c_getscale(const ConArgs *a) {
    f32 sc = 1.0f;
    if (!C.cb.get_scale) return unavailable(a->cmd);
    const int ok = C.cb.get_scale(C.cb.user, actor_of(a), &sc);
    if (ok) osk_console_print("GetScale(%08X) >> %.2f", (unsigned)actor_of(a), (double)sc);
    else osk_console_print("GetScale failed");
    return ok;
}
static int c_tmm(const ConArgs *a) {
    s32 v[3] = {1, 1, 1};
    for (int i = 0; i < 3 && i + 1 < a->n; i++)
        if (!parse_int_s32(a->tok[i + 1], &v[i])) return usage(a->cmd);
    osk_ui_map_show_all(v[0] != 0);
    const int ok = C.cb.tmm ? C.cb.tmm(C.cb.user, v[0] != 0, v[1] != 0, v[2] != 0) : 1;
    osk_console_print("Map markers: show=%d discovered=%d", (int)(v[0] != 0), (int)(v[1] != 0));
    return ok;
}
static int c_lock(const ConArgs *a) {
    const int lock = !strcmp(a->cmd->name, "lock");
    s32 lvl = 50;
    if (!C.cb.set_lock) return unavailable(a->cmd);
    if (!need_ref(a)) return 0;
    if (lock && a->n >= 2 && !parse_int_s32(a->tok[1], &lvl)) return usage(a->cmd);
    const int ok = C.cb.set_lock(C.cb.user, a->ref, lock, lvl);
    if (!ok) osk_console_print("%s failed: %08X", a->cmd->name, (unsigned)a->ref);
    else if (lock) osk_console_print("Locked %08X (level %d)", (unsigned)a->ref, (int)lvl);
    else osk_console_print("Unlocked %08X", (unsigned)a->ref);
    return ok;
}
static int c_enable(const ConArgs *a) {
    const int on = !strcmp(a->cmd->name, "enable");
    if (!C.cb.set_enabled) return unavailable(a->cmd);
    if (!need_ref(a)) return 0;
    const int ok = C.cb.set_enabled(C.cb.user, a->ref, on);
    if (ok) osk_console_print("%s %08X", on ? "Enabled" : "Disabled", (unsigned)a->ref);
    else osk_console_print("%s failed: %08X", a->cmd->name, (unsigned)a->ref);
    return ok;
}
static int c_fov(const ConArgs *a) {
    f32 world = 0.0f, first = 0.0f;
    if (!C.cb.set_fov) return unavailable(a->cmd);
    if (!parse_f32(a->tok[1], &world) || (a->n >= 3 && !parse_f32(a->tok[2], &first))) return usage(a->cmd);
    const int ok = C.cb.set_fov(C.cb.user, world, first);
    osk_console_print(ok ? "FOV -> %.1f" : "FOV %.1f is out of range", (double)world);
    return ok;
}
static int c_set(const ConArgs *a) { /* set <global> to <value> */
    f32 val = 0.0f;
    const int at = a->n >= 4 && !strcasecmp(a->tok[2], "to") ? 3 : 2;
    if (!parse_f32(a->tok[at], &val)) return usage(a->cmd);
    const int clock = !strcasecmp(a->tok[1], "timescale");
    if (clock) osk_ui_settings()->timescale = val;
    if (!C.cb.set_global && !clock) return unavailable(a->cmd);
    const int ok = C.cb.set_global ? C.cb.set_global(C.cb.user, a->tok[1], val) : 1;
    if (ok) osk_console_print("Global %s = %.3f", a->tok[1], (double)val);
    else osk_console_print("Unknown global: %s", a->tok[1]);
    return ok;
}
static int c_save(const ConArgs *a) {
    const char *nm = a->n >= 2 ? a->tok[1] : "quicksave";
    if (!C.cb.save_game) return unavailable(a->cmd);
    const int ok = C.cb.save_game(C.cb.user, nm);
    osk_console_print(ok ? "Saving '%s'..." : "Save failed: %s", nm);
    return ok;
}
static int c_load(const ConArgs *a) {
    const char *nm = a->n >= 2 ? a->tok[1] : "quicksave";
    if (!C.cb.load_game) return unavailable(a->cmd);
    const int ok = C.cb.load_game(C.cb.user, nm);
    osk_console_print(ok ? "Loading '%s'..." : "Load failed: %s", nm);
    return ok;
}
static int c_quit(const ConArgs *a) {
    if (!C.cb.quit_game) return unavailable(a->cmd);
    osk_console_print("Quitting...");
    return C.cb.quit_game(C.cb.user);
}
static int c_clear(const ConArgs *a) {
    (void)a;
    osk_console_clear_log();
    return 1;
}

/* The rest go to the app by name. */
static int send_app(const ConArgs *a, u32 ref, const char *const *argv, int argc) {
    char out[1024] = "";
    const int r = C.cb.command ? C.cb.command(C.cb.user, a->cmd->name, ref, argc, argv, out, sizeof out) : -1;
    if (r < 0) return unavailable(a->cmd);
    if (out[0]) print_lines(out);
    else osk_console_print(r ? "%s: done" : "%s failed", a->cmd->name);
    return r > 0;
}
static int app_args(const ConArgs *a, const char *argv[OSK_CONSOLE_MAX_ARGS]) {
    for (int i = 1; i < a->n; i++) argv[i - 1] = a->tok[i];
    return a->n - 1;
}
static int c_app(const ConArgs *a) {
    const char *argv[OSK_CONSOLE_MAX_ARGS] = {0};
    const int argc = app_args(a, argv);
    return send_app(a, actor_of(a), argv, argc);
}
static int c_app_ref(const ConArgs *a) { return need_ref(a) ? c_app(a) : 0; }
static int c_app_form(const ConArgs *a) { /* the first argument is a form: handed on as its id */
    const char *argv[OSK_CONSOLE_MAX_ARGS] = {0};
    const int argc = app_args(a, argv);
    char id[12];
    u32 form = 0;
    if (!parse_form(a->tok[1], &form)) return 0;
    snprintf(id, sizeof id, "%08X", (unsigned)form);
    argv[0] = id;
    return send_app(a, actor_of(a), argv, argc);
}

/* ---------------- help: the commands, the game settings and the forms that match ---------------- */
enum { HELP_COMMANDS = 1, HELP_SETTINGS = 2, HELP_FORMS = 4, HELP_MAX = 40 };
static u32 help_commands(const char *flt) {
    u32 n = 0;
    for (u32 i = 0; i < OSK_ARRAY_COUNT(k_cmds); i++) {
        const ConCmd *c = &k_cmds[i];
        int hit = !flt || ci_contains(c->name, flt) || ci_contains(c->usage, flt);
        for (u32 k = 0; !hit && k < OSK_ARRAY_COUNT(c->alias) && c->alias[k]; k++) hit = ci_contains(c->alias[k], flt);
        if (!hit) continue;
        if (c->alias[0] && strcasecmp(c->alias[0], c->name)) osk_console_print("  %s (%s) %s", c->alias[0], c->name, c->usage);
        else osk_console_print("  %s %s", c->name, c->usage);
        n++;
    }
    return n;
}
/* The game settings the plugins carry (the rest have TESV.exe's values and no record). */
static u32 help_settings(const char *flt, u32 room) {
    const OskRecLookup *tab = ui_tab("GMST");
    u32 n = 0, more = 0;
    for (u32 i = 0; tab && i < tab->hdr.count; i++) {
        OskRecGmst g;
        char name[80], t[80];
        if (!osk_rec_lookup_row_at(tab, i, &g, sizeof g)) continue;
        ui_strp(g.name, name, sizeof name);
        if (!name[0] || !ci_contains(name, flt)) continue;
        if (n >= room) { more++; continue; }
        if (g.type == 'f') osk_console_print("GMST: %s = %.4f", name, (double)g.v.f);
        else if (g.type == 's') ui_strp(g.v.s, t, sizeof t), osk_console_print("GMST: %s = \"%s\"", name, t);
        else osk_console_print("GMST: %s = %d", name, (int)g.v.i);
        n++;
    }
    if (more) osk_console_print("... and %u more settings", (unsigned)more);
    return n + more;
}
static const struct { char type[5]; u16 size, name, edid; } k_help_tab[] = {
#define T_ITEM(t, s) {t, sizeof(s), offsetof(OskRecItem, name), 0xffffu}
    T_ITEM("WEAP", OskRecWeap), T_ITEM("ARMO", OskRecArmo), T_ITEM("AMMO", OskRecAmmo), T_ITEM("MISC", OskRecItem),
    T_ITEM("KEYM", OskRecItem), T_ITEM("ALCH", OskRecAlch), T_ITEM("INGR", OskRecIngr), T_ITEM("BOOK", OskRecBook),
    T_ITEM("SLGM", OskRecSlgm),
#undef T_ITEM
    {"SPEL", sizeof(OskRecSpel), offsetof(OskRecSpel, name), 0xffffu},
    {"SHOU", sizeof(OskRecShou), offsetof(OskRecShou, name), 0xffffu},
    {"MGEF", sizeof(OskRecMgef), offsetof(OskRecMgef, name), 0xffffu},
    {"ENCH", sizeof(OskRecEnch), offsetof(OskRecEnch, name), 0xffffu},
    {"NPC_", sizeof(OskRecNpc), offsetof(OskRecNpc, name), 0xffffu},
    {"RACE", sizeof(OskRecRace), offsetof(OskRecRace, name), 0xffffu},
    {"QUST", sizeof(OskRecQust), offsetof(OskRecQust, name), offsetof(OskRecQust, edid)},
    {"KYWD", sizeof(OskRecKywd), 0xffffu, offsetof(OskRecKywd, edid)},
};
static const char *rec_str(const u8 *row, u32 size, u16 at, char *buf, u32 cap) {
    OskRecStr s;
    buf[0] = 0;
    if (at == 0xffffu || at + sizeof s > size) return buf;
    memcpy(&s, row + at, sizeof s);
    ui_strp(s, buf, cap);
    return buf;
}
static u32 help_forms(const char *flt, u32 room) {
    u32 n = 0, more = 0, form = 0;
    if (ui_row("EDHX", osk_rec_edid_hash(flt), &form, sizeof form) && form) {
        osk_console_print("FORM: %s (%08X)", flt, (unsigned)form);
        n++;
    }
    for (u32 t = 0; t < OSK_ARRAY_COUNT(k_help_tab); t++) {
        const OskRecLookup *tab = ui_tab(k_help_tab[t].type);
        _Alignas(8) u8 row[512];
        if (!tab || tab->hdr.row_size > sizeof row) continue;
        const u32 size = tab->hdr.row_size < k_help_tab[t].size ? tab->hdr.row_size : k_help_tab[t].size;
        for (u32 i = 0; i < tab->hdr.count; i++) {
            char name[96], edid[64];
            if (!osk_rec_lookup_row_at(tab, i, row, sizeof row)) continue;
            rec_str(row, size, k_help_tab[t].name, name, sizeof name);
            rec_str(row, size, k_help_tab[t].edid, edid, sizeof edid);
            if (!(name[0] && ci_contains(name, flt)) && !(edid[0] && ci_contains(edid, flt))) continue;
            if (n >= room) { more++; continue; }
            osk_console_print("%s: %s%s(%08X) '%s'", k_help_tab[t].type, edid, edid[0] ? " " : "", (unsigned)tab->keys[i], name);
            n++;
        }
    }
    if (more) osk_console_print("... and %u more forms", (unsigned)more);
    return n + more;
}
static int c_help(const ConArgs *a) {
    const char *flt = a->n >= 2 && a->tok[1][0] ? a->tok[1] : NULL;
    s32 what = 0;
    if (a->n >= 3 && !parse_int_s32(a->tok[2], &what)) return usage(a->cmd);
    if (what == 0) what = HELP_COMMANDS | HELP_SETTINGS | HELP_FORMS;
    u32 n = 0;
    /* (the log's newest lines are the ones seen: forms first, commands last) */
    if (flt && (what & HELP_FORMS)) n += help_forms(flt, HELP_MAX);
    if (flt && (what & HELP_SETTINGS)) n += help_settings(flt, HELP_MAX / 2);
    if (what & HELP_COMMANDS) n += help_commands(flt);
    if (!n) osk_console_print("Nothing matches '%s'", flt ? flt : "");
    return 1;
}

int osk_console_exec(const char *cmdline) {
    if (!cmdline) return 0;
    while (*cmdline && isspace((unsigned char)*cmdline)) cmdline++;
    if (!*cmdline) return 0;
    push_history(cmdline);
    osk_console_print("> %s", cmdline);

    ConArgs a;
    memset(&a, 0, sizeof a);
    a.n = tokenize(cmdline, a.tok);
    if (a.n <= 0) return 0;
    a.ref = C.target_ref;

    /* "player.additem", "00013478.kill" */
    const char *cmd = a.tok[0];
    char *dot = strchr(a.tok[0], '.');
    if (dot) {
        *dot = '\0';
        a.player = !strcasecmp(a.tok[0], "player");
        if (a.player) a.ref = PLAYER_REF;
        else if (!parse_hex_u32(a.tok[0], &a.ref)) {
            osk_console_print("Invalid reference prefix '%s'", a.tok[0]);
            return 0;
        }
        cmd = dot + 1;
    }
    a.cmd = find_cmd(cmd);
    if (!a.cmd) {
        osk_console_print("Script command \"%s\" not found.", cmd);
        return 0;
    }
    return a.n <= (int)a.cmd->need ? usage(a.cmd) : a.cmd->run(&a);
}

void osk_console_char(char ch) {
    if (ch == '\r' || ch == '\n') {
        if (C.input_len > 0) {
            char copy[OSK_CONSOLE_INPUT_LEN];
            snprintf(copy, sizeof copy, "%s", C.input);
            C.input[0] = '\0';
            C.input_len = 0;
            osk_console_exec(copy);
        }
        return;
    }
    if (ch == '\b' || ch == 127) {
        if (C.input_len > 0) C.input[--C.input_len] = '\0';
        return;
    }
    if ((unsigned char)ch >= 32 && (unsigned char)ch < 127 && C.input_len + 1u < OSK_CONSOLE_INPUT_LEN) {
        C.input[C.input_len++] = ch;
        C.input[C.input_len] = '\0';
    }
}

void osk_console_set_input(const char *text) {
    if (!text) { C.input[0] = '\0'; C.input_len = 0; return; }
    snprintf(C.input, sizeof C.input, "%s", text);
    C.input_len = (u32)strlen(C.input);
}

const char *osk_console_input(void) { return C.input; }

/* The keyboard. What commands are made of (the debug font has no more; letter case never matters to them); the last row in words. */
static const char *const kKeyRow[] = {"1234567890-", "qwertyuiop\"", "asdfghjkl._", "zxcvbnm:=/+"};
static const char *const kKeyWord[] = {"SPACE", "DELETE", "CLEAR", "RUN"};
enum { KEY_ROWS = OSK_ARRAY_COUNT(kKeyRow), KEY_COLS = 11, KEY_WORDS = OSK_ARRAY_COUNT(kKeyWord) };
static int word_at(int c) { return c * KEY_WORDS / KEY_COLS; } /* the word under a column of letters */
static int word_col(int w) { return (w * KEY_COLS + KEY_WORDS - 1) / KEY_WORDS; }

static void history(int step) { /* 1: older */
    const int maxh = (int)(C.hist_count < OSK_CONSOLE_HIST_MAX ? C.hist_count : OSK_CONSOLE_HIST_MAX);
    if (step > 0 ? C.hist_pos + 1 >= maxh : C.hist_pos < 0) return;
    C.hist_pos += step;
    osk_console_set_input(C.hist_pos < 0 ? "" : C.hist[(C.hist_count - 1u - (u32)C.hist_pos) % OSK_CONSOLE_HIST_MAX]);
}

static void keyboard(u32 p) { /* p: pressed, with the repeats of a held direction */
    if (p & OSK_BTN_UP) C.kr = (C.kr + KEY_ROWS) % (KEY_ROWS + 1);
    if (p & OSK_BTN_DOWN) C.kr = (C.kr + 1) % (KEY_ROWS + 1);
    const int side = (p & OSK_BTN_RIGHT ? 1 : 0) - (p & OSK_BTN_LEFT ? 1 : 0);
    if (C.kr == KEY_ROWS && side) C.kc = word_col((word_at(C.kc) + side + KEY_WORDS) % KEY_WORDS);
    else C.kc = (C.kc + side + KEY_COLS) % KEY_COLS;
    if (p & OSK_BTN_CROSS) {
        if (C.kr < KEY_ROWS) osk_console_char(kKeyRow[C.kr][C.kc]);
        else switch (word_at(C.kc)) {
        case 0: osk_console_char(' '); break;
        case 1: osk_console_char('\b'); break;
        case 2: osk_console_set_input(""); break;
        default: osk_console_char('\n'); break;
        }
    }
    if (p & OSK_BTN_SQUARE) osk_console_char('\b');
    if (p & OSK_BTN_TRIANGLE) osk_console_char(' ');
    if (p & OSK_BTN_START) osk_console_char('\n');
    if (p & OSK_BTN_L) history(1);
    if (p & OSK_BTN_R) history(-1);
}

void osk_console_update(const OskInput *in, f32 dt) {
    if (!C.open || !in) return;
    u32 p = in->pressed;
    const u32 again = OSK_BTN_UP | OSK_BTN_DOWN | OSK_BTN_LEFT | OSK_BTN_RIGHT | (C.kb ? OSK_BTN_SQUARE : 0u);
    if (p & again) C.rep = 0.4f;
    else if (in->buttons & again && (C.rep -= dt) <= 0.f) C.rep = 0.08f, p |= in->buttons & again;
    if (p & OSK_BTN_SELECT) {
        osk_console_open(0);
        return;
    }
    if (C.kb) {
        if (p & OSK_BTN_CIRCLE) C.kb = 0;
        else keyboard(p);
        return;
    }
    if (p & OSK_BTN_CIRCLE) {
        osk_console_open(0);
        return;
    }
    if (p & OSK_BTN_SQUARE) {
        C.kb = 1;
        return;
    }
    const int np = (int)OSK_ARRAY_COUNT(k_presets);
    if (p & OSK_BTN_LEFT) C.preset_sel = (C.preset_sel + np - 1) % np;
    if (p & OSK_BTN_RIGHT) C.preset_sel = (C.preset_sel + 1) % np;
    if (p & OSK_BTN_UP) history(1);
    if (p & OSK_BTN_DOWN) history(-1);
    if (p & OSK_BTN_TRIANGLE) osk_console_set_input(k_presets[C.preset_sel]);
    if (p & OSK_BTN_CROSS) {
        if (C.input_len == 0) osk_console_set_input(k_presets[C.preset_sel]);
        osk_console_char('\n');
    }
}

void osk_console_draw(const OskUiDraw *d) {
    if (!C.open || !d || !d->text) return;
    const int x = 24, y0 = 260, cols = 76, rows = 15, keys = C.kb ? KEY_ROWS + 1 : 0;
    ui_panel(d, x, y0, cols, rows, 2);
    char hdr[96], san[96];
    if (C.target_ref) snprintf(hdr, sizeof hdr, "CONSOLE  [TARGET %08X]   PRESET: %s", (unsigned)C.target_ref, k_presets[C.preset_sel]);
    else snprintf(hdr, sizeof hdr, "CONSOLE  [NO TARGET]   PRESET: %s", k_presets[C.preset_sel]);
    osk_ui_sanitize(san, sizeof san, hdr);
    d->text(d->user, x + 8, y0 + 4, 0xff80e8ffu, san);
    /* the newest lines of the log, from top to bottom */
    const u32 room = 11u - (u32)keys, vis = C.log_count < room ? C.log_count : room;
    for (u32 i = 0; i < vis; i++) {
        osk_ui_sanitize(san, sizeof san, osk_console_log_line(vis - 1u - i));
        d->text(d->user, x + 8, y0 + (int)(1 + i) * UI_LH + 4, 0xffffffffu, san);
    }
    char prompt[96];
    snprintf(prompt, sizeof prompt, "> %s_", C.input + (C.input_len > 70u ? C.input_len - 70u : 0u)); /* (its end is where one types) */
    osk_ui_sanitize(san, sizeof san, prompt);
    d->text(d->user, x + 8, y0 + (12 - keys) * UI_LH + 6, 0xff40d0ffu, san);
    for (int r = 0; r < keys; r++) {
        const int y = y0 + (13 - keys + r) * UI_LH + 6;
        for (int c = 0; c < (r < KEY_ROWS ? KEY_COLS : KEY_WORDS); c++) {
            const int on = r == C.kr && (r < KEY_ROWS ? c == C.kc : c == word_at(C.kc));
            char k[16];
            if (r < KEY_ROWS) snprintf(k, sizeof k, on ? "[%c]" : " %c ", kKeyRow[r][c]);
            else snprintf(k, sizeof k, on ? "[%s]" : " %s ", kKeyWord[c]);
            d->text(d->user, x + 8 + (r < KEY_ROWS ? c * 5 : word_col(c) * 5) * UI_GW, y, on ? 0xff40d0ffu : 0xffffffffu, k);
        }
    }
    d->text(d->user, x + 8, y0 + 13 * UI_LH + 6, 0xff909090u,
            C.kb ? "$;@& KEY  ~ TYPE  SQUARE DELETE  ^ SPACE  START RUN  L/R HIST  } BACK" : "$; PRESET  ^ LOAD  ~ RUN  SQUARE KEYBOARD  @& HIST  } CLOSE");
}
