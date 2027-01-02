/* Papyrus, quest, condition, story manager and speech parity (engine/script, engine/quest, engine/dialogue).
 * Everything is synthetic and built here: an index, script classes whose functions call one native each, OSKR tables for a
 * few people, quests, story nodes and topics. The expected numbers are TESV.exe's: the condition function list is its
 * script function table (opcode 0x1000 + index, the entries with an evaluator), the event members its BGSStoryManager
 * registrations, the bribe / intimidation numbers its two formulas with its default settings. */
#include "core_check.h"
#include "dialogue/dialogue.h"
#include "game/perk_engine.h"
#include "game/rec_lookup.h"
#include "game/stats.h"
#include "quest/quest.h"
#include "script/script_vm.h"

#include <osk/actor_values.h>
#include <osk/packages.h>
#include <osk/records_ai.h>
#include <osk/records_dialogue.h>
#include <osk/records_door.h>
#include <osk/records_magic.h>
#include <osk/records_quest.h>
#include <osk/records_subrec.h>
#include <osk/script.h>

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FCC(s) OSK_FOURCC((s)[0], (s)[1], (s)[2], (s)[3])
#define PLAYER 0x14u
#define AV_SPEECH 17 /* Speechcraft */
enum { /* the world */
    ANNA = 0x200, BORIS = 0x201, CRATE = 0x210, NPC_ANNA = 0x300, NPC_BORIS = 0x301, BASE_CRATE = 0x310, NPC_PLAYER = 7,
    TOWN = 0x400, FACTION = 0x410, VOICE_A = 0x420, VOICE_B = 0x421, VOICES = 0x422, CLASS_A = 0x430, CELL = 0x440,
    EFFECT = 0x500, KEYWORD = 0x501, SHADER = 0x502, WEATHER = 0x503, MESG = 0x504, SOUND = 0x505, INGR = 0x506, LIST = 0x507, ASSOC = 0x508,
    SWORD = 0x509, HORSE = 0x50A, SPELL = 0x50B,
    Q_STORY = 0x1000, Q_FAIL = 0x1100, Q_FAIL2 = 0x1101, Q_PLAIN = 0x1200, Q_TALK = 0x1201, SM_EVENT = 0x2000, SM_NODE = 0x2100, SM_EXTRA = 0x2200,
    T_HELLO = 0x3000, T_PERSUADE, T_BRIBE, T_THREAT, T_BRAWL, T_PLAIN, I_HELLO = 0x3100, I_YES, I_NO, I_BRIBE, I_THREAT, I_BRAWL, I_PLAIN
};

/* ---------------------------------------------------------------- tables */
static u32 pad4(u32 n) { return (n + 3u) & ~3u; }
static void *table(const char *type, u32 row, u32 n, const u32 *keys, const void *rows, const u32 *lists, u32 nl) {
    const u32 ko = sizeof(OskRecTableHeader), ro = (ko + n * 4u + 7u) & ~7u, lo = pad4(ro + n * row);
    u8 *b = (u8 *)calloc(1, lo + nl * 4u + 16u);
    OskRecTableHeader h;
    memset(&h, 0, sizeof h);
    h.magic = OSK_RECORDS_MAGIC, h.version = OSK_RECORDS_VERSION, h.rec_type = FCC(type);
    h.count = n, h.row_size = row, h.keys_offset = keys ? ko : 0, h.rows_offset = ro, h.lists_offset = lo, h.lists_count = nl;
    memcpy(b, &h, sizeof h);
    for (u32 i = 1; keys && i < n; i++) CHECK(keys[i - 1] < keys[i]);
    if (keys) memcpy(b + ko, keys, n * 4u);
    if (n * row) memcpy(b + ro, rows, n * row);
    if (nl) memcpy(b + lo, lists, nl * 4u);
    return b;
}
typedef struct Pool { char b[4096]; u32 n; } Pool;
static u32 pool_add(Pool *p, const char *s) {
    if (!p->n) p->n = 1;
    const u32 at = p->n, len = (u32)strlen(s) + 1u;
    CHECK(at + len <= sizeof p->b);
    memcpy(p->b + at, s, len);
    p->n += len;
    return at;
}

/* ---------------------------------------------------------------- scripts */
#define MAX_NAMES 2400
static char s_name[MAX_NAMES][64];
static u32 s_names = 1; /* 0 = "" */
static u32 name_id(const char *s) {
    char low[64];
    u32 n = 0;
    for (; s[n] && n < 63; n++) low[n] = (char)(s[n] >= 'A' && s[n] <= 'Z' ? s[n] + 32 : s[n]);
    low[n] = 0;
    for (u32 i = 0; i < s_names; i++) if (!strcmp(s_name[i], low)) return i;
    CHECK(s_names < MAX_NAMES);
    memcpy(s_name[s_names], low, n + 1);
    return s_names++;
}
/* Natives the tests call: class, function, arguments (i f b s o), result (n i f b s o), 1 = global. */
typedef struct Nat { const char *cls, *fn, *args; char ret; u8 global; } Nat;
static const Nat kNat[] = {
    {"test", "put", "o", 'n', 1}, {"test", "nap", "i", 'i', 1},
    {"utility", "wait", "f", 'n', 1}, {"utility", "waitgametime", "f", 'n', 1}, {"utility", "gametimetostring", "f", 's', 1},
    {"objectreference", "playgamebryoanimation", "sbf", 'b', 0}, {"objectreference", "playsyncedanimationandwaitss", "ssoss", 'b', 0}, {"objectreference", "gettriggerobjectcount", "", 'i', 0},
    {"objectreference", "isactivatechild", "o", 'b', 0}, {"objectreference", "playanimationandwait", "ss", 'b', 0}, {"objectreference", "waitforanimationevent", "s", 'b', 0},
    {"message", "show", "fffffffff", 'i', 0}, {"sound", "playandwait", "o", 'b', 0}, {"actor", "pathtoreference", "of", 'b', 0},
    {"actor", "showgiftmenu", "bobb", 'i', 0},
    {"effectshader", "play", "of", 'n', 0}, {"effectshader", "stop", "o", 'n', 0}, {"actor", "setallowflying", "b", 'n', 0}, {"actor", "isallowedtofly", "", 'b', 0},
    {"objectreference", "setdestroyed", "b", 'n', 0}, {"game", "requestsave", "", 'n', 1}, {"game", "requestautosave", "", 'n', 1},
    {"game", "setinchargen", "bbb", 'n', 1}, {"game", "addachievement", "i", 'n', 1}, {"game", "precachechargen", "", 'n', 1}, {"game", "precachechargenclear", "", 'n', 1},
    {"objectreference", "adddependentanimatedobjectreference", "o", 'b', 0}, {"objectreference", "removedependentanimatedobjectreference", "o", 'b', 0},
    {"objectreference", "hasnode", "s", 'b', 0}, {"objectreference", "playimpacteffect", "osffffbb", 'b', 0}, {"weather", "getclassification", "", 'i', 0},
    {"quest", "isstarting", "", 'b', 0}, {"quest", "isstopping", "", 'b', 0}, {"quest", "start", "", 'b', 0}, {"quest", "stop", "", 'n', 0}, {"quest", "isrunning", "", 'b', 0},
    {"actor", "getequippeditemtype", "i", 'i', 0}, {"actor", "hasmagiceffect", "o", 'b', 0}, {"actor", "hasmagiceffectwithkeyword", "o", 'b', 0},
    {"objectreference", "setscale", "f", 'n', 0}, {"objectreference", "getscale", "", 'f', 0}, {"objectreference", "setactorowner", "o", 'n', 0}, {"objectreference", "getactorowner", "", 'o', 0},
    {"objectreference", "applyhavokimpulse", "ffff", 'n', 0}, {"objectreference", "createdetectionevent", "oi", 'n', 0}, {"objectreference", "calculateencounterlevel", "i", 'i', 0},
    {"actor", "drawweapon", "", 'n', 0}, {"actor", "isweapondrawn", "", 'b', 0}, {"actor", "startsneaking", "", 'n', 0}, {"actor", "issneaking", "", 'b', 0},
    {"actor", "setunconscious", "b", 'n', 0}, {"actor", "isunconscious", "", 'b', 0}, {"actor", "setdontmove", "b", 'n', 0},
    {"actor", "setexpressionoverride", "ii", 'n', 0}, {"actor", "clearexpressionoverride", "", 'n', 0}, {"actor", "setdoingfavor", "b", 'n', 0}, {"actor", "isdoingfavor", "", 'b', 0},
    {"actor", "startdeferredkill", "", 'n', 0}, {"actor", "enddeferredkill", "", 'n', 0}, {"actor", "getkiller", "", 'o', 0}, {"actor", "unequipall", "", 'n', 0},
    {"actor", "setrelationshiprank", "oi", 'n', 0}, {"actor", "getrelationshiprank", "o", 'i', 0}, {"actor", "hasassociation", "oo", 'b', 0},
    {"actor", "hasfamilyrelationship", "o", 'b', 0}, {"actor", "hasparentrelationship", "o", 'b', 0},
    {"actor", "getbribeamount", "", 'i', 0}, {"actor", "getgoldamount", "", 'i', 0}, {"actor", "setbribed", "b", 'n', 0}, {"actor", "isbribed", "", 'b', 0},
    {"actor", "willintimidatesucceed", "", 'b', 0}, {"actor", "setintimidated", "b", 'n', 0}, {"actor", "isintimidated", "", 'b', 0},
    {"actor", "setactorvalue", "sf", 'n', 0}, {"actor", "getactorvalue", "s", 'f', 0}, {"actor", "getactorvaluepercentage", "s", 'f', 0},
    {"actor", "damageactorvalue", "sf", 'n', 0}, {"actor", "restoreactorvalue", "sf", 'n', 0}, {"actor", "modactorvalue", "sf", 'n', 0}, {"actor", "forceactorvalue", "sf", 'n', 0},
    {"game", "addperkpoints", "i", 'n', 1}, {"game", "getgamesettingfloat", "s", 'f', 1}, {"game", "getgamesettingint", "s", 'i', 1}, {"game", "getgamesettingstring", "s", 's', 1},
    {"game", "getplayerslastriddenhorse", "", 'o', 1}, {"game", "servetime", "", 'n', 1}, {"game", "triggerscreenblood", "i", 'n', 1}, {"game", "quittomainmenu", "", 'n', 1},
    {"game", "disableplayercontrols", "bbbbbbbbi", 'n', 1}, {"game", "enableplayercontrols", "bbbbbbbbi", 'n', 1},
    {"game", "ismovementcontrolsenabled", "", 'b', 1}, {"game", "isfightingcontrolsenabled", "", 'b', 1}, {"game", "iscamswitchcontrolsenabled", "", 'b', 1},
    {"game", "islookingcontrolsenabled", "", 'b', 1}, {"game", "issneakingcontrolsenabled", "", 'b', 1}, {"game", "ismenucontrolsenabled", "", 'b', 1},
    {"game", "isactivatecontrolsenabled", "", 'b', 1}, {"game", "isjournalcontrolsenabled", "", 'b', 1}, {"game", "isfasttravelcontrolsenabled", "", 'b', 1},
    {"math", "sin", "f", 'f', 1}, {"math", "cos", "f", 'f', 1}, {"math", "tan", "f", 'f', 1}, {"math", "asin", "f", 'f', 1}, {"math", "acos", "f", 'f', 1},
    {"math", "atan", "f", 'f', 1}, {"math", "degreestoradians", "f", 'f', 1}, {"math", "radianstodegrees", "f", 'f', 1},
    {"math", "logicaland", "ii", 'i', 1}, {"math", "logicalor", "ii", 'i', 1}, {"math", "logicalxor", "ii", 'i', 1}, {"math", "logicalnot", "i", 'i', 1},
    {"ingredient", "learneffect", "i", 'n', 0}, {"ingredient", "learnnexteffect", "", 'i', 0}, {"ingredient", "learnalleffects", "", 'n', 0},
    {"leveleditem", "addform", "oii", 'n', 0}, {"leveleditem", "revert", "", 'n', 0},
    {"spell", "remotecast", "ooo", 'n', 0}, {"weapon", "fire", "oo", 'n', 0}, {"debug", "setgodmode", "b", 'n', 1}, {"debug", "quitgame", "", 'n', 1},
    /* the town's (test_town_natives) */
    {"actor", "setcriticalstage", "i", 'n', 0}, {"actor", "sendtrespassalarm", "o", 'n', 0}, {"actor", "playidle", "o", 'b', 0}, {"form", "getformid", "", 'i', 0}, {"form", "getgoldvalue", "", 'i', 0}, {"form", "haskeyword", "o", 'b', 0}, {"form", "playerknows", "", 'b', 0},
    {"quest", "setcurrentstageid", "i", 'b', 0}, {"quest", "getcurrentstageid", "", 'i', 0}, {"quest", "isstagedone", "i", 'b', 0}, {"quest", "iscompleted", "", 'b', 0},
    {"quest", "completequest", "", 'n', 0}, {"quest", "isstopped", "", 'b', 0}, {"quest", "isactive", "", 'b', 0}, {"quest", "setactive", "b", 'n', 0}, {"quest", "reset", "", 'n', 0},
    {"quest", "setobjectivedisplayed", "ibb", 'n', 0}, {"quest", "setobjectivecompleted", "ib", 'n', 0}, {"quest", "setobjectivefailed", "ib", 'n', 0},
    {"quest", "isobjectivedisplayed", "i", 'b', 0}, {"quest", "isobjectivecompleted", "i", 'b', 0}, {"quest", "isobjectivefailed", "i", 'b', 0},
    {"quest", "completeallobjectives", "", 'n', 0}, {"quest", "failallobjectives", "", 'n', 0}, {"quest", "getalias", "i", 'o', 0}, {"quest", "updatecurrentinstanceglobal", "o", 'b', 0},
    {"referencealias", "getreference", "", 'o', 0}, {"referencealias", "forcerefto", "o", 'n', 0}, {"referencealias", "clear", "", 'n', 0},
    {"locationalias", "getlocation", "", 'o', 0}, {"locationalias", "forcelocationto", "o", 'n', 0}, {"locationalias", "clear", "", 'n', 0},
    {"alias", "getowningquest", "", 'o', 0}, {"scene", "getowningquest", "", 'o', 0}, {"scene", "start", "", 'n', 0}, {"scene", "forcestart", "", 'n', 0}, {"scene", "stop", "", 'n', 0},
    {"scene", "isplaying", "", 'b', 0}, {"scene", "isactioncomplete", "i", 'b', 0},
    {"globalvariable", "getvalue", "", 'f', 0}, {"globalvariable", "setvalue", "f", 'n', 0},
    {"utility", "randomint", "ii", 'i', 1}, {"utility", "randomfloat", "ff", 'f', 1}, {"utility", "getcurrentgametime", "", 'f', 1}, {"utility", "getcurrentrealtime", "", 'f', 1},
    {"utility", "isinmenumode", "", 'b', 1}, {"utility", "waitmenumode", "f", 'n', 1},
    {"math", "abs", "f", 'f', 1}, {"math", "floor", "f", 'i', 1}, {"math", "ceiling", "f", 'i', 1}, {"math", "pow", "ff", 'f', 1}, {"math", "sqrt", "f", 'f', 1},
    {"math", "leftshift", "ii", 'i', 1}, {"math", "rightshift", "ii", 'i', 1},
    {"formlist", "addform", "o", 'n', 0}, {"formlist", "find", "o", 'i', 0}, {"formlist", "getat", "i", 'o', 0}, {"formlist", "getsize", "", 'i', 0}, {"formlist", "hasform", "o", 'b', 0},
    {"formlist", "removeaddedform", "o", 'n', 0}, {"formlist", "revert", "", 'n', 0},
    {"faction", "getreaction", "o", 'i', 0}, {"faction", "setreaction", "oi", 'n', 0}, {"faction", "modreaction", "oi", 'n', 0}, {"faction", "setally", "obb", 'n', 0}, {"faction", "setenemy", "obb", 'n', 0},
    {"faction", "setplayerenemy", "b", 'n', 0}, {"faction", "setplayerexpelled", "b", 'n', 0}, {"faction", "isplayerexpelled", "", 'b', 0},
    {"faction", "getcrimegold", "", 'i', 0}, {"faction", "getcrimegoldviolent", "", 'i', 0}, {"faction", "getcrimegoldnonviolent", "", 'i', 0}, {"faction", "setcrimegold", "i", 'n', 0},
    {"faction", "setcrimegoldviolent", "i", 'n', 0}, {"faction", "modcrimegold", "ib", 'n', 0}, {"faction", "canpaycrimegold", "", 'b', 0}, {"faction", "playerpaycrimegold", "bb", 'n', 0},
    {"faction", "sendplayertojail", "bb", 'n', 0}, {"faction", "getinfamy", "", 'i', 0}, {"faction", "getinfamyviolent", "", 'i', 0}, {"faction", "getinfamynonviolent", "", 'i', 0},
    {"faction", "getstolenitemvaluecrime", "", 'i', 0}, {"faction", "getstolenitemvaluenocrime", "", 'i', 0},
    {"location", "getkeyworddata", "o", 'f', 0}, {"location", "setkeyworddata", "of", 'n', 0}, {"location", "iscleared", "", 'b', 0}, {"location", "setcleared", "b", 'n', 0},
    {"location", "ischild", "o", 'b', 0}, {"location", "hascommonparent", "oo", 'b', 0}, {"location", "hasreftype", "o", 'b', 0}, {"location", "isloaded", "", 'b', 0},
    {"location", "getreftypealivecount", "o", 'i', 0}, {"location", "getreftypedeadcount", "o", 'i', 0},
    {"objectreference", "getpositionx", "", 'f', 0}, {"objectreference", "getpositiony", "", 'f', 0}, {"objectreference", "getpositionz", "", 'f', 0},
    {"objectreference", "getanglex", "", 'f', 0}, {"objectreference", "getangley", "", 'f', 0}, {"objectreference", "getanglez", "", 'f', 0},
    {"objectreference", "setposition", "fff", 'n', 0}, {"objectreference", "setangle", "fff", 'n', 0}, {"objectreference", "getdistance", "o", 'f', 0}, {"objectreference", "getheadingangle", "o", 'f', 0},
    {"objectreference", "enable", "b", 'n', 0}, {"objectreference", "disable", "b", 'n', 0}, {"objectreference", "enablenowait", "b", 'n', 0}, {"objectreference", "disablenowait", "b", 'n', 0},
    {"objectreference", "isdisabled", "", 'b', 0}, {"objectreference", "delete", "", 'n', 0}, {"objectreference", "isdeleted", "", 'b', 0},
    {"objectreference", "lock", "bb", 'n', 0}, {"objectreference", "islocked", "", 'b', 0}, {"objectreference", "getlocklevel", "", 'i', 0}, {"objectreference", "setlocklevel", "i", 'n', 0},
    {"objectreference", "islockbroken", "", 'b', 0}, {"objectreference", "setopen", "b", 'n', 0}, {"objectreference", "getopenstate", "", 'i', 0},
    {"objectreference", "additem", "oib", 'n', 0}, {"objectreference", "removeitem", "oibo", 'n', 0}, {"objectreference", "getitemcount", "o", 'i', 0}, {"objectreference", "removeallitems", "obb", 'n', 0},
    {"objectreference", "dropobject", "oi", 'o', 0}, {"objectreference", "getlinkedref", "o", 'o', 0}, {"objectreference", "getnthlinkedref", "i", 'o', 0},
    {"objectreference", "getbaseobject", "", 'o', 0}, {"objectreference", "getparentcell", "", 'o', 0}, {"objectreference", "getworldspace", "", 'o', 0}, {"objectreference", "getcurrentlocation", "", 'o', 0},
    {"objectreference", "geteditorlocation", "", 'o', 0}, {"objectreference", "getvoicetype", "", 'o', 0}, {"objectreference", "hasreftype", "o", 'b', 0},
    {"objectreference", "setfactionowner", "o", 'n', 0}, {"objectreference", "getfactionowner", "", 'o', 0},
    {"objectreference", "blockactivation", "b", 'n', 0}, {"objectreference", "isactivationblocked", "", 'b', 0}, {"objectreference", "is3dloaded", "", 'b', 0},
    {"objectreference", "setanimationvariablebool", "sb", 'n', 0}, {"objectreference", "setanimationvariableint", "si", 'n', 0}, {"objectreference", "setanimationvariablefloat", "sf", 'n', 0},
    {"objectreference", "getanimationvariablebool", "s", 'b', 0}, {"objectreference", "getanimationvariableint", "s", 'i', 0}, {"objectreference", "getanimationvariablefloat", "s", 'f', 0},
    {"objectreference", "ignorefriendlyhits", "b", 'n', 0}, {"objectreference", "isignoringfriendlyhits", "", 'b', 0}, {"objectreference", "damageobject", "f", 'n', 0},
    {"objectreference", "getcurrentdestructionstage", "", 'i', 0}, {"objectreference", "cleardestruction", "", 'n', 0}, {"objectreference", "placeatme", "oibb", 'o', 0},
    {"objectreference", "placeactoratme", "oio", 'o', 0}, {"objectreference", "moveto", "offfb", 'n', 0}, {"objectreference", "movetomyeditorlocation", "", 'n', 0},
    {"objectreference", "isfurnitureinuse", "b", 'b', 0}, {"objectreference", "getcurrentscene", "", 'o', 0}, {"objectreference", "isindialoguewithplayer", "", 'b', 0},
    {"objectreference", "reset", "o", 'n', 0}, {"objectreference", "processtraphit", "offfffffiif", 'n', 0}, {"objectreference", "getitemhealthpercent", "", 'f', 0},
    {"objectreference", "ismapmarkervisible", "", 'b', 0}, {"objectreference", "addtomap", "b", 'n', 0}, {"objectreference", "pushactoraway", "of", 'n', 0}, {"objectreference", "activate", "ob", 'b', 0},
    {"actor", "getlevel", "", 'i', 0}, {"actor", "getrace", "", 'o', 0}, {"actor", "setrace", "o", 'n', 0}, {"actor", "getleveledactorbase", "", 'o', 0}, {"actor", "isdead", "", 'b', 0},
    {"actor", "kill", "o", 'n', 0}, {"actor", "killsilent", "o", 'n', 0}, {"actor", "resurrect", "", 'n', 0}, {"actor", "getbaseactorvalue", "s", 'f', 0}, {"actor", "resethealthandlimbs", "", 'n', 0},
    {"actor", "isinfaction", "o", 'b', 0}, {"actor", "getfactionrank", "o", 'i', 0}, {"actor", "setfactionrank", "oi", 'n', 0}, {"actor", "modfactionrank", "oi", 'n', 0},
    {"actor", "removefromfaction", "o", 'n', 0}, {"actor", "removefromallfactions", "", 'n', 0}, {"actor", "getfactionreaction", "o", 'i', 0},
    {"actor", "setplayerteammate", "bb", 'n', 0}, {"actor", "isplayerteammate", "", 'b', 0}, {"actor", "setghost", "b", 'n', 0}, {"actor", "isghost", "", 'b', 0}, {"actor", "setrestrained", "b", 'n', 0},
    {"actor", "addspell", "ob", 'b', 0}, {"actor", "removespell", "o", 'b', 0}, {"actor", "hasspell", "o", 'b', 0}, {"actor", "addshout", "o", 'b', 0}, {"actor", "removeshout", "o", 'b', 0},
    {"actor", "equipshout", "o", 'n', 0}, {"actor", "getequippedshout", "", 'o', 0}, {"actor", "equipspell", "oi", 'n', 0}, {"actor", "unequipspell", "oi", 'n', 0}, {"actor", "getequippedspell", "i", 'o', 0},
    {"actor", "equipitem", "obb", 'n', 0}, {"actor", "unequipitem", "obb", 'n', 0}, {"actor", "isequipped", "o", 'b', 0}, {"actor", "getequippedweapon", "b", 'o', 0}, {"actor", "getequippedshield", "", 'o', 0},
    {"actor", "wornhaskeyword", "o", 'b', 0}, {"actor", "addperk", "o", 'n', 0}, {"actor", "removeperk", "o", 'n', 0}, {"actor", "hasperk", "o", 'b', 0},
    {"actor", "startcombat", "o", 'n', 0}, {"actor", "stopcombat", "", 'n', 0}, {"actor", "stopcombatalarm", "", 'n', 0}, {"actor", "isincombat", "", 'b', 0}, {"actor", "getcombatstate", "", 'i', 0},
    {"actor", "getcombattarget", "", 'o', 0}, {"actor", "ishostiletoactor", "o", 'b', 0}, {"actor", "ischild", "", 'b', 0}, {"actor", "isguard", "", 'b', 0}, {"actor", "isalerted", "", 'b', 0}, {"actor", "setalert", "b", 'n', 0},
    {"actor", "getcrimefaction", "", 'o', 0}, {"actor", "setcrimefaction", "o", 'n', 0}, {"actor", "isessential", "", 'b', 0}, {"actor", "isarrested", "", 'b', 0}, {"actor", "isbleedingout", "", 'b', 0},
    {"actor", "isdetectedby", "o", 'b', 0}, {"actor", "haslos", "o", 'b', 0}, {"actor", "getlowestrelationshiprank", "", 'i', 0}, {"actor", "gethighestrelationshiprank", "", 'i', 0},
    {"actor", "getlightlevel", "", 'f', 0}, {"actor", "getsitstate", "", 'i', 0}, {"actor", "getsleepstate", "", 'i', 0}, {"actor", "isrunning", "", 'b', 0}, {"actor", "issprinting", "", 'b', 0}, {"actor", "isflying", "", 'b', 0},
    {"actor", "getflyingstate", "", 'i', 0}, {"actor", "isonmount", "", 'b', 0}, {"actor", "isinkillmove", "", 'b', 0}, {"actor", "iscommandedactor", "", 'b', 0},
    {"actor", "setnobleedoutrecovery", "b", 'n', 0}, {"actor", "getnobleedoutrecovery", "", 'b', 0}, {"actor", "setvoicerecoverytime", "f", 'n', 0}, {"actor", "getvoicerecoverytime", "", 'f', 0},
    {"actor", "setplayercontrols", "b", 'n', 0}, {"actor", "getplayercontrols", "", 'b', 0}, {"actor", "setforcedlandingmarker", "o", 'n', 0}, {"actor", "getforcedlandingmarker", "", 'o', 0},
    {"actor", "isplayerslastriddenhorse", "", 'b', 0}, {"actor", "getdialoguetarget", "", 'o', 0}, {"actor", "setattackactoronsight", "b", 'n', 0}, {"actor", "getcurrentpackage", "", 'o', 0},
    {"actorbase", "getsex", "", 'i', 0}, {"actorbase", "getrace", "", 'o', 0}, {"actorbase", "getclass", "", 'o', 0}, {"actorbase", "isunique", "", 'b', 0}, {"actorbase", "isessential", "", 'b', 0},
    {"actorbase", "isprotected", "", 'b', 0}, {"actorbase", "isinvulnerable", "", 'b', 0}, {"actorbase", "setessential", "b", 'n', 0}, {"actorbase", "setprotected", "b", 'n', 0},
    {"actorbase", "setinvulnerable", "b", 'n', 0}, {"actorbase", "getdeadcount", "", 'i', 0},
    {"cell", "isinterior", "", 'b', 0}, {"cell", "isattached", "", 'b', 0}, {"cell", "setactorowner", "o", 'n', 0}, {"cell", "getactorowner", "", 'o', 0}, {"cell", "setfactionowner", "o", 'n', 0},
    {"cell", "getfactionowner", "", 'o', 0}, {"cell", "setpublic", "b", 'n', 0},
    {"game", "getplayer", "", 'o', 1}, {"game", "getform", "i", 'o', 1}, {"game", "getformfromfile", "is", 'o', 1}, {"game", "incrementstat", "si", 'n', 1}, {"game", "querystat", "s", 'i', 1},
    {"game", "teachword", "o", 'n', 1}, {"game", "unlockword", "o", 'n', 1}, {"game", "iswordunlocked", "o", 'b', 1}, {"game", "calculatefavorcost", "i", 'i', 1},
    {"game", "findclosestreferenceoftype", "offff", 'o', 1}, {"game", "findrandomreferenceoftype", "offff", 'o', 1}, {"game", "findclosestreferenceofanytypeinlist", "offff", 'o', 1},
    {"game", "findrandomreferenceofanytypeinlist", "offff", 'o', 1}, {"game", "findclosestactor", "ffff", 'o', 1}, {"game", "findrandomactor", "ffff", 'o', 1},
    {"game", "enablefasttravel", "b", 'n', 1}, {"game", "isfasttravelenabled", "", 'b', 1}, {"game", "fasttravel", "o", 'n', 1}, {"game", "setbeastform", "b", 'n', 1}, {"game", "clearprison", "", 'n', 1},
    {"game", "getplayergrabbedref", "", 'o', 1}, {"game", "setplayeraidriven", "b", 'n', 1}, {"game", "forcethirdperson", "", 'n', 1}, {"game", "forcefirstperson", "", 'n', 1},
    {"game", "fadeoutgame", "bbffb", 'n', 1}, {"game", "shakecamera", "off", 'n', 1}, {"game", "advanceskill", "sf", 'n', 1}, {"game", "incrementskill", "s", 'n', 1}, {"game", "incrementskillby", "si", 'n', 1},
    {"keyword", "sendstoryevent", "oooii", 'n', 0}, {"keyword", "sendstoryeventandwait", "oooii", 'b', 0},
    {"debug", "notification", "s", 'n', 1}, {"debug", "messagebox", "s", 'n', 1},
    {"spell", "ishostile", "", 'b', 0}, {"potion", "ishostile", "", 'b', 0}, {"magiceffect", "getassociatedskill", "", 's', 0}, {"spell", "cast", "oo", 'n', 0},
    {"leveledactor", "addform", "oi", 'n', 0}, {"leveledactor", "revert", "", 'n', 0}, {"leveledspell", "addform", "oi", 'n', 0}, {"leveledspell", "revert", "", 'n', 0},
    {"weather", "forceactive", "b", 'n', 0}, {"weather", "setactive", "bb", 'n', 0}, {"weather", "releaseoverride", "", 'n', 1}, {"weather", "getcurrentweather", "", 'o', 1},
    {"weather", "getcurrentweathertransition", "", 'f', 1}, {"weather", "findweather", "i", 'o', 1}, {"imagespacemodifier", "apply", "f", 'n', 0}, {"imagespacemodifier", "remove", "", 'n', 0},
    {"imagespacemodifier", "popto", "of", 'n', 0}, {"imagespacemodifier", "applycrossfade", "f", 'n', 0}, {"imagespacemodifier", "removecrossfade", "f", 'n', 1},
    {"musictype", "add", "", 'n', 0}, {"musictype", "remove", "", 'n', 0}, {"sound", "play", "o", 'i', 0}, {"sound", "stopinstance", "i", 'n', 1},
    {"visualeffect", "play", "ofo", 'n', 0}, {"visualeffect", "stop", "o", 'n', 0},
    {"form", "registerforlos", "oo", 'n', 0}, {"form", "unregisterforlos", "oo", 'n', 0}, {"form", "registerforsinglelosgain", "oo", 'n', 0},
    {"form", "registerforsingleloslost", "oo", 'n', 0}, {"form", "registerforsleep", "", 'n', 0}, {"form", "unregisterforsleep", "", 'n', 0},
    {"form", "registerforanimationevent", "os", 'b', 0}, {"form", "unregisterforanimationevent", "os", 'n', 0}, {"form", "registerfortrackedstatsevent", "", 'n', 0},
    {"form", "unregisterfortrackedstatsevent", "", 'n', 0}, {"activemagiceffect", "dispel", "", 'n', 0}, {"activemagiceffect", "getcasteractor", "", 'o', 0},
    {"activemagiceffect", "gettargetactor", "", 'o', 0}, {"activemagiceffect", "addinventoryeventfilter", "o", 'n', 0},
    {"activemagiceffect", "removeinventoryeventfilter", "o", 'n', 0}, {"activemagiceffect", "removeallinventoryeventfilters", "", 'n', 0},
    {"objectreference", "addinventoryeventfilter", "o", 'n', 0}, {"objectreference", "removeinventoryeventfilter", "o", 'n', 0},
    {"objectreference", "removeallinventoryeventfilters", "", 'n', 0}, {"referencealias", "addinventoryeventfilter", "o", 'n', 0},
    {"referencealias", "removeinventoryeventfilter", "o", 'n', 0}, {"referencealias", "removeallinventoryeventfilters", "", 'n', 0},
    {"actor", "allowbleedoutdialogue", "b", 'n', 0}, {"actor", "allowpcdialogue", "b", 'n', 0}, {"actor", "clearextraarrows", "", 'n', 0},
    {"actor", "keepoffsetfromactor", "offffffff", 'n', 0}, {"actor", "clearkeepoffsetfromactor", "", 'n', 0}, {"actor", "setlookat", "ob", 'n', 0},
    {"actor", "clearlookat", "", 'n', 0}, {"actor", "setheadtracking", "b", 'n', 0}, {"actor", "dismount", "", 'b', 0}, {"actor", "docombatspellapply", "oo", 'n', 0},
    {"actor", "enableai", "b", 'n', 0}, {"actor", "evaluatepackage", "", 'n', 0}, {"actor", "movetopackagelocation", "", 'n', 0}, {"actor", "openinventory", "b", 'n', 0},
    {"actor", "showbartermenu", "", 'n', 0}, {"actor", "playsubgraphanimation", "s", 'n', 0}, {"actor", "setsubgraphfloatvariable", "sf", 'n', 0},
    {"actor", "sendassaultalarm", "", 'n', 0}, {"actor", "setnotshowonstealthmeter", "b", 'n', 0}, {"actor", "setoutfit", "ob", 'n', 0},
    {"actor", "setplayerresistingarrest", "", 'n', 0}, {"actor", "setvehicle", "o", 'n', 0}, {"actor", "startvampirefeed", "o", 'n', 0},
    {"actor", "startcannibal", "o", 'n', 0}, {"actor", "trapsoul", "o", 'b', 0}, {"actor", "unequipitemslot", "i", 'n', 0}, {"actor", "unequipshout", "o", 'n', 0},
    {"actor", "isalarmed", "", 'b', 0}, {"actor", "isarrestingtarget", "", 'b', 0}, {"actor", "isbeingridden", "", 'b', 0}, {"actor", "istrespassing", "", 'b', 0},
    {"actor", "cleararrested", "", 'n', 0}, {"actor", "clearforcedmovement", "", 'n', 0}, {"actor", "forcemovementdirection", "fff", 'n', 0},
    {"actor", "forcemovementdirectionramp", "ffff", 'n', 0}, {"actor", "forcemovementspeed", "f", 'n', 0}, {"actor", "forcemovementspeedramp", "ff", 'n', 0},
    {"actor", "forcemovementrotationspeed", "fff", 'n', 0}, {"actor", "forcemovementrotationspeedramp", "ffff", 'n', 0}, {"actor", "forcetargetangle", "fff", 'n', 0},
    {"actor", "forcetargetdirection", "fff", 'n', 0}, {"actor", "forcetargetspeed", "f", 'n', 0}, {"actor", "setalpha", "fb", 'n', 0}, {"actor", "seteyetexture", "o", 'n', 0},
    {"actor", "setallowflyingex", "bbb", 'n', 0}, {"actor", "playidlewithtarget", "oo", 'b', 0}, {"actor", "dispelallspells", "", 'b', 0},
    {"actor", "dispelspell", "o", 'b', 0}, {"actor", "attachashpile", "o", 'n', 0}, {"actor", "unlockowneddoorsincell", "", 'n', 0}, {"actorbase", "setoutfit", "ob", 'n', 0},
    {"actorbase", "getgiftfilter", "", 'o', 0}, {"cell", "setfogcolor", "iiiiii", 'n', 0}, {"cell", "setfogplanes", "ff", 'n', 0}, {"cell", "setfogpower", "f", 'n', 0},
    {"cell", "reset", "", 'n', 0}, {"faction", "sendassaultalarm", "", 'n', 0}, {"faction", "isfactionincrimegroup", "o", 'b', 0},
    {"message", "showashelpmessage", "sffi", 'n', 0}, {"objectreference", "forceaddragdolltoworld", "", 'n', 0}, {"objectreference", "forceremoveragdollfromworld", "", 'n', 0},
    {"objectreference", "getwidth", "", 'f', 0}, {"objectreference", "getlength", "", 'f', 0}, {"objectreference", "getheight", "", 'f', 0},
    {"objectreference", "getmass", "", 'f', 0}, {"objectreference", "getkey", "", 'o', 0}, {"objectreference", "interruptcast", "", 'n', 0},
    {"objectreference", "knockareaeffect", "ff", 'n', 0}, {"objectreference", "say", "oob", 'n', 0}, {"objectreference", "sendstealalarm", "o", 'n', 0},
    {"objectreference", "setmotiontype", "ib", 'n', 0}, {"objectreference", "setnofavorallowed", "b", 'n', 0}, {"objectreference", "setactorcause", "o", 'n', 0},
    {"objectreference", "translateto", "ffffffff", 'n', 0}, {"objectreference", "splinetranslateto", "fffffffff", 'n', 0},
    {"objectreference", "splinetranslatetorefnode", "osfff", 'n', 0}, {"objectreference", "stoptranslation", "", 'n', 0}, {"objectreference", "tethertohorse", "o", 'n', 0},
    {"objectreference", "movetonode", "os", 'n', 0}, {"objectreference", "movetointeractionlocation", "o", 'n', 0}, {"objectreference", "playterraineffect", "ss", 'n', 0},
    {"objectreference", "playsyncedanimationss", "sos", 'b', 0}, {"objectreference", "canfasttraveltomarker", "", 'b', 0},
    {"objectreference", "isfurnituremarkerinuse", "ib", 'b', 0}, {"package", "gettemplate", "", 'o', 0}, {"soundcategory", "mute", "", 'n', 0},
    {"soundcategory", "unmute", "", 'n', 0}, {"soundcategory", "pause", "", 'n', 0}, {"soundcategory", "unpause", "", 'n', 0}, {"soundcategory", "setvolume", "f", 'n', 0},
    {"soundcategory", "setfrequency", "f", 'n', 0}, {"spell", "preload", "", 'n', 0}, {"spell", "unload", "", 'n', 0}, {"weather", "getoutgoingweather", "", 'o', 1},
    {"weather", "getskymode", "", 'i', 1}, {"shaderparticlegeometry", "apply", "f", 'n', 0}, {"shaderparticlegeometry", "remove", "f", 'n', 0},
    {"debug", "centeroncell", "s", 'n', 1}, {"debug", "centeroncellandwait", "s", 'f', 1}, {"debug", "playermovetoandwait", "s", 'f', 1},
    {"debug", "sendanimationevent", "os", 'n', 1}, {"debug", "setfootik", "b", 'n', 1}, {"debug", "toggleai", "", 'n', 1}, {"debug", "togglecollisions", "", 'n', 1},
    {"debug", "togglemenus", "", 'n', 1}, {"debug", "trace", "si", 'n', 1}, {"debug", "dbsendplayerposition", "", 'n', 1}, {"debug", "showrefposition", "o", 'n', 1},
    {"debug", "getconfigname", "", 's', 1}, {"debug", "getplatformname", "", 's', 1}, {"debug", "getversionnumber", "", 's', 1}, {"debug", "openuserlog", "s", 'b', 1},
    {"debug", "traceuser", "ssi", 'b', 1}, {"debug", "takescreenshot", "s", 'n', 1}, {"game", "cleartempeffects", "", 'n', 1}, {"game", "hidetitlesequencemenu", "", 'n', 1},
    {"game", "showtitlesequencemenu", "", 'n', 1}, {"game", "starttitlesequence", "s", 'n', 1}, {"game", "sendwerewolftransformation", "", 'n', 1},
    {"game", "sethudcartmode", "b", 'n', 1}, {"game", "setplayerreportcrime", "b", 'n', 1}, {"game", "setsittingrotation", "f", 'n', 1},
    {"game", "setsungazeimagespacemodifier", "o", 'n', 1}, {"game", "shakecontroller", "fff", 'n', 1}, {"game", "showfirstpersongeometry", "b", 'n', 1},
    {"game", "showlimitedracemenu", "", 'n', 1}, {"game", "showracemenu", "", 'n', 1}, {"game", "showtrainingmenu", "o", 'n', 1}, {"game", "getrealhourspassed", "", 'f', 1},
    {"game", "getsunpositionx", "", 'f', 1}, {"game", "getsunpositiony", "", 'f', 1}, {"game", "getsunpositionz", "", 'f', 1}, {"game", "isplayersungazing", "", 'b', 1},
    {"game", "playbink", "sbbbb", 'n', 1}, {"game", "addhavokballandsocketconstraint", "ososffffff", 'b', 1}, {"game", "removehavokconstraints", "osos", 'b', 1},
    {"game", "requestmodel", "s", 'n', 1}, {"game", "setallowflyingmountlandingrequests", "b", 'n', 1}, {"game", "setcameratarget", "o", 'n', 1},
    {"game", "usinggamepad", "", 'b', 1}, {"message", "resethelpmessage", "s", 'n', 1}, {"sound", "setinstancevolume", "if", 'n', 1}, {"utility", "setinibool", "sb", 'n', 1},
    {"utility", "setinifloat", "sf", 'n', 1}, {"utility", "setiniint", "si", 'n', 1}, {"utility", "setinistring", "ss", 'n', 1}, {"utility", "getaverageframerate", "", 'f', 1},
    {"utility", "getminframerate", "", 'f', 1}, {"utility", "getmaxframerate", "", 'f', 1}, {"utility", "getcurrentmemory", "", 'i', 1},
    {"utility", "getbudgetcount", "", 'i', 1}, {"utility", "overbudget", "i", 'b', 1}};
#define NNAT ((u32)(sizeof kNat / sizeof kNat[0]))
/* The story manager's events and the members their OnStory* event hands over (r R refs, l L locations, k form, v V numbers). */
static const struct { const char *type, *event, *args; } kEvents[] = {
    {"KILL", "onstorykillactor", "rRlvV"}, {"CLOC", "onstorychangelocation", "rlL"}, {"SCPT", "onstoryscript", "klrRvV"}, {"ADIA", "onstorydialogue", "lrR"},
    {"AIPL", "onstoryaddtoplayer", "rRlkv"}, {"REMP", "onstoryremovefromplayer", "rRlkv"}, {"LEVL", "onstoryincreaselevel", "v"}, {"CAST", "onstorycastmagic", "rRlk"},
    {"CRFT", "onstorycraftitem", "rlk"}, {"JAIL", "onstoryjail", "rklv"}, {"ASSU", "onstoryassaultactor", "rRlv"}, {"ARRT", "onstoryarrest", "rRlv"},
    {"TRES", "onstorytrespass", "rRlv"}, {"PFIN", "onstorypayfine", "rRkv"}, {"BRIB", "onstorybribenpc", "r"}, {"INTM", "onstoryintimidatenpc", "r"},
    {"FLAT", "onstoryflatternpc", "r"}, {"PRFV", "onstoryplayergetsfavor", "r"}, {"NVPE", "onstorynewvoicepower", "rk"}, {"DEAD", "onstorydiscoverdeadbody", "rRl"},
    {"ESJA", "onstoryescapejail", "lk"}, {"STIJ", "onstoryservedtime", "lkvV"}, {"CHRR", "onstoryrelationshipchange", "rRvV"}, {"LOCK", "onstorypicklock", "rR"},
    {"AFAV", "onstoryactivateactor", "lr"}, {"AHEL", "onstoryhello", "lrR"}, {"INFC", "onstoryinfection", "rk"}, {"CURE", "onstorycure", "k"},
    {"SKIL", "onstoryincreaseskill", "s"}, {"ADCR", "onstorycrimegold", "rRkvV"}, {"QSTR", "onstoryqueststart", ""}};
#define NEV ((u32)(sizeof kEvents / sizeof kEvents[0]))

/* Events a script on a reference, an alias or a magic effect hears (class t_ev). */
enum { EV_SLIDE_NEAR, EV_SLIDE_DONE, EV_SLIDE_FAILED, EV_ADDED, EV_REMOVED, EV_GAIN_LOS, EV_LOST_LOS, EV_SLEEP, EV_WAKE, EV_ANIM, EV_STAT, EV_DYING, EV_TRAP_START,
       EV_TRAP, EV_TRAP_STOP, EV_FX_START, EV_FX_FINISH, EV_ATTACHED, EV_DETACHED, EV_BOW_SHOT, NHEAR };
static const struct { const char *event, *args; } kHear[NHEAR] = {
    {"ontranslationalmostcomplete", ""}, {"ontranslationcomplete", ""}, {"ontranslationfailed", ""}, {"onitemadded", "oioo"}, {"onitemremoved", "oioo"},
    {"ongainlos", "oo"}, {"onlostlos", "oo"}, {"onsleepstart", "ff"}, {"onsleepstop", "b"}, {"onanimationevent", "os"}, {"ontrackedstatsevent", "si"}, {"ondying", "o"},
    {"ontraphitstart", "offffffibi"}, {"ontraphit", "offffffibi"}, {"ontraphitstop", "o"}, {"oneffectstart", "oo"}, {"oneffectfinish", "oo"},
    {"onattachedtocell", ""}, {"ondetachedfromcell", ""}, {"onplayerbowshot", "oofb"}};

typedef struct Fn { u32 name, nparam, nreg, ncode, flags; u8 reg[16]; u32 code[96]; } Fn;
static Fn s_fn[960];
static u8 type_of(char c) {
    switch (c) { case 'i': return OSK_SCR_T_INT; case 'f': return OSK_SCR_T_FLOAT; case 'b': return OSK_SCR_T_BOOL; case 's': return OSK_SCR_T_STRING; case 'o': return OSK_SCR_T_OBJECT; default: return OSK_SCR_T_NONE; }
}
static u32 s_native_row[NNAT]; /* kNat index -> id in the index's table */
static u32 nat(const char *cls, const char *fn) {
    for (u32 i = 0; i < NNAT; i++) if (!strcmp(kNat[i].cls, cls) && !strcmp(kNat[i].fn, fn)) return i;
    printf("no native %s.%s in kNat\n", cls, fn);
    CHECK(0);
    return 0;
}
#define REG(n) OSK_SCR_OPERAND(OSK_SCR_OPK_REG, n)
#define IMM(n) OSK_SCR_OPERAND(OSK_SCR_OPK_IMM, n)
#define NONE_OP OSK_SCR_OPERAND(OSK_SCR_OPK_NONE, 0)
static void emit(Fn *f, u32 w) { CHECK(f->ncode < 96); f->code[f->ncode++] = w; }
static void emit_native(Fn *f, u32 k, u32 self, u32 dest, const u32 *args, u32 n) {
    emit(f, OSK_SCR_INSN(OSK_SCR_OP_CALLNATIVE, 3 + n, 0));
    emit(f, IMM(s_native_row[k]));
    emit(f, self);
    emit(f, dest);
    for (u32 i = 0; i < n; i++) emit(f, args[i]);
}
static void emit_put(Fn *f, u32 value) { emit_native(f, 0, NONE_OP, NONE_OP, &value, 1); }
static void emit_ret(Fn *f) { emit(f, OSK_SCR_INSN(OSK_SCR_OP_RETURN, 1, 0)); emit(f, NONE_OP); }
static int by_name(const void *a, const void *b) { const u32 x = ((const OskScrMethod *)a)->name, y = ((const OskScrMethod *)b)->name; return x < y ? -1 : x > y; }
/* one class payload; `extra` bytes of padding make it as big as a test wants */
static OskScrClassHeader *make_class(const char *name, const Fn *fn, u32 nfn, u32 extra) {
    const u32 cap = 4096u + nfn * 800u + extra;
    u8 *b = (u8 *)calloc(1, cap);
    u32 p = sizeof(OskScrClassHeader);
    OskScrClassHeader h;
    memset(&h, 0, sizeof h);
    h.magic = OSK_SCR_MAGIC_CLASS, h.version = OSK_SCR_VERSION, h.name = name_id(name);
    h.type_count = 6, h.type_off = p;
    for (u32 i = 0; i < 6; i++, p += sizeof(OskScrTypeRef)) { OskScrTypeRef t = {(u8)i, 0, 0, 0}; memcpy(b + p, &t, sizeof t); }
    h.var_off = h.prop_off = h.const_off = h.str_off = p;
    h.state_count = 1, h.state_off = p;
    OskScrState st = {0, nfn, p + (u32)sizeof(OskScrState)};
    memcpy(b + p, &st, sizeof st);
    p += sizeof st;
    OskScrMethod *m = (OskScrMethod *)(void *)(b + p);
    for (u32 i = 0; i < nfn; i++) m[i].name = fn[i].name, m[i].func = i;
    qsort(m, nfn, sizeof *m, by_name);
    p += nfn * (u32)sizeof *m;
    h.func_count = nfn, h.func_off = p;
    OskScrFunc *f = (OskScrFunc *)(void *)(b + p);
    p += nfn * (u32)sizeof *f;
    for (u32 i = 0; i < nfn; i++) {
        f[i].name = fn[i].name, f[i].flags = (u16)fn[i].flags, f[i].param_count = (u16)fn[i].nparam, f[i].reg_count = (u16)fn[i].nreg;
        f[i].native_id = OSK_SCR_NONE, f[i].max_args = 10, f[i].reg_type_off = p;
        for (u32 r = 0; r < fn[i].nreg; r++, p += 4) { const u32 t = fn[i].reg[r]; memcpy(b + p, &t, 4); }
    }
    h.code_off = p;
    for (u32 i = 0; i < nfn; i++) {
        f[i].code_start = h.code_words, f[i].code_words = fn[i].ncode;
        memcpy(b + p, fn[i].code, fn[i].ncode * 4u);
        p += fn[i].ncode * 4u;
        h.code_words += fn[i].ncode;
    }
    if (!strcmp(name, "t_ev")) { /* two variables a condition can ask for */
        OskScrVar v[2];
        memset(v, 0, sizeof v);
        v[0].name = name_id("speed"), v[0].type = v[0].init.type = OSK_SCR_T_FLOAT, v[0].init.v.f = 2.75f;
        v[1].name = name_id("::isopen_var"), v[1].type = v[1].init.type = OSK_SCR_T_INT, v[1].init.v.i = 7;
        h.var_off = p, h.var_count = 2;
        memcpy(b + p, v, sizeof v);
        p += sizeof v;
    }
    h.size = p + extra;
    CHECK(h.size <= cap);
    memcpy(b, &h, sizeof h);
    return (OskScrClassHeader *)(void *)b;
}
#define MAX_CLS 16
static OskScrClassHeader *s_cls[MAX_CLS];
static u32 s_ncls;
static void *s_index, *s_bind;
static u32 s_index_size;
static int by_native(const void *a, const void *b) {
    const OskScrNative *x = (const OskScrNative *)a, *y = (const OskScrNative *)b;
    return x->class_name != y->class_name ? (x->class_name < y->class_name ? -1 : 1) : x->func_name < y->func_name ? -1 : x->func_name > y->func_name;
}
static int by_hash(const void *a, const void *b) {
    const OskScrNameHash *x = (const OskScrNameHash *)a, *y = (const OskScrNameHash *)b;
    return x->hash != y->hash ? (x->hash < y->hash ? -1 : 1) : x->id < y->id ? -1 : x->id > y->id;
}
static int by_class(const void *a, const void *b) { const u32 x = ((const OskScrClassDir *)a)->name, y = ((const OskScrClassDir *)b)->name; return x < y ? -1 : x > y; }

#define LOCAL_MARK 4242 /* a local every calling function keeps over its call */
static void make_scripts(void) {
    OskScrNative n[NNAT];
    memset(n, 0, sizeof n);
    for (u32 i = 0; i < NNAT; i++) {
        n[i].class_name = name_id(kNat[i].cls), n[i].func_name = name_id(kNat[i].fn), n[i].flags = kNat[i].global ? OSK_SCR_FF_GLOBAL | OSK_SCR_FF_NATIVE : OSK_SCR_FF_NATIVE;
        n[i].param_count = (u8)strlen(kNat[i].args), n[i].ret_type = type_of(kNat[i].ret);
    }
    qsort(n, NNAT, sizeof n[0], by_native);
    for (u32 i = 0; i < NNAT; i++)
        for (u32 k = 0; k < NNAT; k++)
            if (n[k].class_name == name_id(kNat[i].cls) && n[k].func_name == name_id(kNat[i].fn)) s_native_row[i] = k;
    /* t_call: c<i>(self, args...): local = 4242, result = native(args), put(result), put(local) */
    for (u32 i = 0; i < NNAT; i++) {
        Fn *f = &s_fn[i];
        char nm[16];
        snprintf(nm, sizeof nm, "c%u", (unsigned)i);
        const u32 na = (u32)strlen(kNat[i].args);
        memset(f, 0, sizeof *f);
        f->name = name_id(nm), f->flags = OSK_SCR_FF_GLOBAL, f->nparam = na + 1, f->nreg = na + 3;
        f->reg[0] = OSK_SCR_T_OBJECT;
        u32 a[16];
        for (u32 k = 0; k < na; k++) f->reg[k + 1] = type_of(kNat[i].args[k]), a[k] = REG(k + 1);
        f->reg[na + 1] = OSK_SCR_T_INT, f->reg[na + 2] = type_of(kNat[i].ret);
        emit(f, OSK_SCR_INSN(OSK_SCR_OP_ASSIGN, 2, 0)), emit(f, REG(na + 1)), emit(f, IMM(LOCAL_MARK));
        emit_native(f, i, kNat[i].global ? NONE_OP : REG(0), kNat[i].ret == 'n' ? NONE_OP : REG(na + 2), a, na);
        emit_put(f, REG(na + 2));
        emit_put(f, REG(na + 1));
        emit_ret(f);
    }
    s_cls[s_ncls++] = make_class("t_call", s_fn, NNAT, 0);
    /* t_obj: slow: put 1, wait, put 3; quick: put 2; busy: put 1, put 3 */
    memset(s_fn, 0, sizeof s_fn);
    s_fn[0].name = name_id("slow"), s_fn[1].name = name_id("quick"), s_fn[2].name = name_id("nap2"), s_fn[2].nreg = 1, s_fn[2].reg[0] = OSK_SCR_T_INT;
    u32 one = IMM(1);
    emit_put(&s_fn[0], IMM(1)), emit_native(&s_fn[0], nat("utility", "wait"), NONE_OP, NONE_OP, &one, 1), emit_put(&s_fn[0], IMM(3)), emit_ret(&s_fn[0]);
    emit_put(&s_fn[1], IMM(2)), emit_ret(&s_fn[1]);
    u32 seven = IMM(7);
    emit_native(&s_fn[2], nat("test", "nap"), NONE_OP, REG(0), &seven, 1), emit_put(&s_fn[2], REG(0)), emit_ret(&s_fn[2]);
    s_cls[s_ncls++] = make_class("t_obj", s_fn, 3, 0);
    /* t_story: one function per OnStory* event that puts its arguments */
    memset(s_fn, 0, sizeof s_fn);
    for (u32 i = 0; i < NEV; i++) {
        Fn *f = &s_fn[i];
        f->name = name_id(kEvents[i].event), f->nparam = f->nreg = (u32)strlen(kEvents[i].args);
        for (u32 k = 0; k < f->nparam; k++) {
            const char c = kEvents[i].args[k];
            f->reg[k] = c == 'v' || c == 'V' ? OSK_SCR_T_INT : c == 's' ? OSK_SCR_T_STRING : OSK_SCR_T_OBJECT;
            emit_put(f, REG(k));
        }
        emit_ret(f);
    }
    Fn *init = &s_fn[NEV];
    init->name = name_id("oninit"), emit_put(init, IMM(777)), emit_ret(init);
    s_cls[s_ncls++] = make_class("t_story", s_fn, NEV + 1, 0);
    /* t_ev: one function per event below that puts its number and its arguments */
    memset(s_fn, 0, sizeof s_fn);
    for (u32 i = 0; i < NHEAR; i++) {
        Fn *f = &s_fn[i];
        f->name = name_id(kHear[i].event), f->nparam = f->nreg = (u32)strlen(kHear[i].args);
        emit_put(f, IMM(9000 + i));
        for (u32 k = 0; k < f->nparam; k++) f->reg[k] = type_of(kHear[i].args[k]), emit_put(f, REG(k));
        emit_ret(f);
    }
    s_cls[s_ncls++] = make_class("t_ev", s_fn, NHEAR, 0);
    /* t_big0..5: 20 KB each */
    memset(s_fn, 0, sizeof s_fn);
    for (u32 i = 0; i < 6; i++) {
        char nm[16];
        snprintf(nm, sizeof nm, "t_big%u", (unsigned)i);
        memset(&s_fn[0], 0, sizeof s_fn[0]);
        s_fn[0].name = name_id("go"), s_fn[0].flags = OSK_SCR_FF_GLOBAL;
        emit_put(&s_fn[0], IMM(100 + i)), emit_native(&s_fn[0], nat("utility", "wait"), NONE_OP, NONE_OP, &one, 1), emit_put(&s_fn[0], IMM(200 + i)), emit_ret(&s_fn[0]);
        s_cls[s_ncls++] = make_class(nm, s_fn, 1, 20000);
    }
    /* bindings: t_story on the quests of the story manager */
    u32 forms[NEV + 2], nf = 0;
    for (u32 i = 0; i < NEV; i++) forms[nf++] = Q_STORY + i;
    forms[nf++] = Q_FAIL, forms[nf++] = Q_FAIL2;
    const u32 bsz = (u32)(sizeof(OskScrBindHeader) + nf * (sizeof(OskScrBindForm) + sizeof(OskScrBindAttach)));
    u8 *b = (u8 *)calloc(1, bsz);
    OskScrBindHeader bh = {OSK_SCR_MAGIC_BIND, OSK_SCR_VERSION, bsz, nf, sizeof(OskScrBindHeader), 0, {0, 0}};
    memcpy(b, &bh, sizeof bh);
    for (u32 i = 0; i < nf; i++) {
        const u32 at = (u32)(sizeof bh + nf * sizeof(OskScrBindForm) + i * sizeof(OskScrBindAttach));
        OskScrBindForm f = {forms[i], OSK_SCR_BK_QUST, 1, at, 0, at};
        OskScrBindAttach a = {name_id("t_story"), 0, 0, at};
        memcpy(b + sizeof bh + i * sizeof f, &f, sizeof f);
        memcpy(b + at, &a, sizeof a);
    }
    s_bind = b;
    /* names the engine looks up */
    static const char *const kMore[] = {"onbeginstate", "onendstate", "actor", "quest", "form", "referencealias", "locationalias", "alias", "ondeath", "ondying", "onactivate"};
    for (u32 i = 0; i < OSK_ARRAY_COUNT(kMore); i++) name_id(kMore[i]);
    /* index */
    const u32 cap = 1024u + s_names * (4u + 8u + 48u) + NNAT * (u32)sizeof(OskScrNative) + MAX_CLS * (u32)sizeof(OskScrClassDir);
    u8 *x = (u8 *)calloc(1, cap);
    OskScrIndexHeader h;
    memset(&h, 0, sizeof h);
    u32 p = (u32)sizeof h;
    h.magic = OSK_SCR_MAGIC_INDEX, h.version = OSK_SCR_VERSION;
    h.class_count = s_ncls, p = (p + 7u) & ~7u, h.class_off = p;
    OskScrClassDir *cd = (OskScrClassDir *)(void *)(x + p);
    for (u32 i = 0; i < s_ncls; i++) cd[i].name = s_cls[i]->name, cd[i].size = s_cls[i]->size, cd[i].key = osk_scr_class_key(s_cls[i]->name);
    qsort(cd, s_ncls, sizeof *cd, by_class);
    p += s_ncls * (u32)sizeof *cd;
    h.native_count = NNAT, h.native_off = p;
    memcpy(x + p, n, sizeof n);
    p += (u32)sizeof n;
    h.name_count = s_names, h.name_off_off = p, p += s_names * 4u;
    OskScrNameHash *nh = (OskScrNameHash *)(void *)(x + p);
    h.name_hash_off = p, p += s_names * 8u;
    for (u32 i = 0; i < s_names; i++) {
        const u32 len = (u32)strlen(s_name[i]);
        nh[i].hash = osk_scr_name_hash(s_name[i], len), nh[i].id = i;
        memcpy(x + h.name_off_off + 4u * i, &p, 4);
        memcpy(x + p, s_name[i], len + 1);
        p += len + 1;
    }
    qsort(nh, s_names, sizeof *nh, by_hash);
    h.builtin_names[OSK_SCR_BN_ONINIT] = name_id("oninit");
    h.builtin_names[OSK_SCR_BN_ONBEGINSTATE] = name_id("onbeginstate");
    h.builtin_names[OSK_SCR_BN_ONENDSTATE] = name_id("onendstate");
    h.size = s_index_size = pad4(p);
    CHECK(h.size <= cap);
    memcpy(x, &h, sizeof h);
    s_index = x;
}
static int s_loads, s_releases;
static const void *load_class(void *user, u32 name, u64 key, u32 *size) {
    (void)user, (void)key;
    for (u32 i = 0; i < s_ncls; i++) if (s_cls[i]->name == name) { s_loads++; *size = s_cls[i]->size; return s_cls[i]; }
    return NULL;
}
static void release_class(void *user, u32 name, u64 key) { (void)user, (void)name, (void)key; s_releases++; }

/* what the scripts put */
static OskScriptValue s_log[256];
static char s_text[256][24];
static u32 s_nlog;
static int n_put(OskScriptCall *c, void *u) {
    (void)u;
    if (s_nlog < 256) {
        s_log[s_nlog] = c->args[0];
        snprintf(s_text[s_nlog++], 24, "%s", c->args[0].type == OSK_SCR_T_STRING ? osk_script_string_get(c->vm, c->args[0]) : "");
    }
    return OSK_SCRIPT_DONE;
}
static int n_nap(OskScriptCall *c, void *u) { (void)u; return osk_script_call_latent(c, 99, (u32)c->args[0].v.i, 5, 2.f, 0); }
#define VM_MEM (3u << 20)
static struct { OskScriptVM *vm; void *mem; } s_vms[4];
static void free_vm(OskScriptVM *vm) {
    osk_script_vm_destroy(vm);
    for (u32 i = 0; i < 4; i++) if (s_vms[i].vm == vm) { free(s_vms[i].mem); s_vms[i].vm = NULL; s_vms[i].mem = NULL; }
}
static OskScriptVM *make_vm(u32 budget) {
    OskScriptConfig cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.load_class = load_class;
    cfg.release_class = release_class;
    cfg.class_budget = budget;
    cfg.max_instances = 512, cfg.max_stacks = 32, cfg.max_classes = 64;
    cfg.mem = malloc(VM_MEM), cfg.mem_size = VM_MEM;
    OskScriptVM *vm = osk_script_vm_create(&cfg, s_index, s_index_size);
    CHECK(vm);
    u32 slot = 0;
    while (slot < 4 && s_vms[slot].vm) slot++;
    CHECK(slot < 4);
    s_vms[slot].vm = vm, s_vms[slot].mem = cfg.mem;
    CHECK(!osk_script_bind_native(vm, "test", "put", n_put, NULL));
    CHECK(!osk_script_bind_native(vm, "test", "nap", n_nap, NULL));
    return vm;
}
static u32 s_self_aux; /* alias id + 1 while the natives of an alias are called */
static u32 begin(OskScriptVM *vm, const char *cls, const char *fn, u32 self, const OskScriptValue *a, u32 n) {
    const u32 i = nat(cls, fn);
    char nm[16];
    OskScriptValue v[13];
    snprintf(nm, sizeof nm, "c%u", (unsigned)i);
    CHECK(n == strlen(kNat[i].args));
    v[0] = osk_script_obj(self, s_self_aux);
    for (u32 k = 0; k < n; k++) v[k + 1] = a[k];
    s_nlog = 0;
    const u32 id = osk_script_call_static(vm, osk_script_name(vm, "t_call"), osk_script_name(vm, nm), v, n + 1);
    CHECK(id);
    return id;
}

/* ---------------------------------------------------------------- records */
static OskQuestTables s_t;
static OskRecCond *s_cond;  /* the condition pool: 0..7 scratch, then the topics' */
static Pool s_strp, s_strd;
static void make_tables(void) {
    memset(&s_t, 0, sizeof s_t);
    /* people and things */
    static const u32 rk[] = {PLAYER, ANNA, BORIS, CRATE};
    OskRecRefLoc r[4];
    memset(r, 0, sizeof r);
    for (u32 i = 0; i < 4; i++) r[i].cell = CELL, r[i].scale = 1.f, r[i].flags = OSK_REFL_PERSISTENT, r[i].pos[0] = 100.f * (f32)i, r[i].location = TOWN;
    r[0].base = NPC_PLAYER, r[1].base = NPC_ANNA, r[2].base = NPC_BORIS, r[3].base = BASE_CRATE;
    r[0].flags |= OSK_REFL_ACTOR, r[1].flags |= OSK_REFL_ACTOR, r[2].flags |= OSK_REFL_ACTOR;
    r[1].rot[2] = 1.5707963f, r[3].scale = 2.f;
    s_t.refl = table("REFL", sizeof r[0], 4, rk, r, NULL, 0);
    static const u32 nk[] = {NPC_PLAYER, NPC_ANNA, NPC_BORIS};
    OskRecNpc np[3];
    memset(np, 0, sizeof np);
    np[0].name = pool_add(&s_strp, "Prisoner"), np[1].name = pool_add(&s_strp, "Anna"), np[2].name = pool_add(&s_strp, "Boris");
    for (u32 i = 0; i < 3; i++) np[i].level = (s16)(i ? 10 : 1), np[i].klass = CLASS_A, np[i].race = 0x13746, np[i].ai[1] = 2, np[i].voice = VOICE_A;
    np[1].acbs_flags = 1, np[2].ai[1] = 4, np[2].ai[3] = 3, np[2].voice = VOICE_B;
    s_t.npc = table("NPC_", sizeof np[0], 3, nk, np, NULL, 0);
    static const u32 fk[] = {NPC_PLAYER, NPC_ANNA, NPC_BORIS, BASE_CRATE, TOWN, FACTION, VOICE_A, VOICE_B, VOICES};
    const u32 ft[] = {FCC("NPC_"), FCC("NPC_"), FCC("NPC_"), FCC("ACTI"), FCC("LCTN"), FCC("FACT"), FCC("VTYP"), FCC("VTYP"), FCC("FLST")};
    s_t.fdir = table("FDIR", 4, 9, fk, ft, NULL, 0);
    static const u32 flk[] = {VOICES};
    OskRecFlst fl = {{0, 1}};
    u32 fll[] = {VOICE_B};
    s_t.flst = table("FLST", sizeof fl, 1, flk, &fl, fll, 1);
    static const u32 lk[] = {TOWN};
    OskRecLctn lc;
    memset(&lc, 0, sizeof lc);
    s_t.lctn = table("LCTN", sizeof lc, 1, lk, &lc, NULL, 0);
    static const u32 ak[] = {BASE_CRATE}; /* it opens like a gate does: three seconds */
    OskRecDoorAnim da;
    memset(&da, 0, sizeof da);
    da.flags = OSK_DOORF_SCRIPTED, da.open_s = da.close_s = 3.f;
    s_t.dran = table("DRAN", sizeof da, 1, ak, &da, NULL, 0);
    static const u32 gk[] = {0xD16A3, 0xD16A4, 0xD16A5, 0xD1953, 0xD1954};
    OskRecGlob g[5];
    memset(g, 0, sizeof g);
    static const f32 gv[5] = {10, 25, 50, 75, 100};
    for (u32 i = 0; i < 5; i++) g[i].value = gv[i], g[i].type = 'f';
    s_t.glob = table("GLOB", sizeof g[0], 5, gk, g, NULL, 0);
    /* quests: one per event; two with a required alias nobody can fill (after one that can); two ordinary ones */
    enum { NQ = NEV + 4 };
    u32 qk[NQ];
    OskRecQust q[NQ];
    OskRecQcnd qc[NQ];
    OskRecQuestAlias al[5];
    memset(q, 0, sizeof q), memset(qc, 0, sizeof qc), memset(al, 0, sizeof al);
    for (u32 i = 0; i < NEV; i++) qk[i] = Q_STORY + i, q[i].event = FCC(kEvents[i].type);
    qk[NEV] = Q_FAIL, qk[NEV + 1] = Q_FAIL2, qk[NEV + 2] = Q_PLAIN, qk[NEV + 3] = Q_TALK;
    u32 ql[4 * 16 + 4 * 16 + 4];
    memset(ql, 0, sizeof ql);
    for (u32 i = 0; i < 4; i++) {
        al[i].id = i & 1, al[i].name = pool_add(&s_strp, i & 1 ? "Nobody" : "Somebody"), al[i].alias_ref = -1;
        al[i].fill = i & 1 ? OSK_QFILL_FROM_EVENT : OSK_QFILL_FORCED_REF;
        al[i].forced = al[i].resolved = i & 1 ? 0 : (u32)ANNA;
    }
    al[4] = al[0];
    memcpy(ql, al, 5 * sizeof al[0]);
    q[NEV + 2].aliases.first = 4, q[NEV + 2].aliases.count = 1;
    q[NEV].aliases.first = 0, q[NEV].aliases.count = 2, q[NEV + 1].aliases.first = 2, q[NEV + 1].aliases.count = 2;
    q[NEV].event = q[NEV + 1].event = FCC("SCPT");
    s_t.qust = table("QUST", sizeof q[0], NQ, qk, q, ql, 80);
    s_t.qcnd = table("QCND", sizeof qc[0], NQ, qk, qc, NULL, 0);
    /* story tree: event -> quest; the script event's: node(Q_FAIL), branch(node(Q_FAIL2, the event's quest)) */
    OskRecSmnd sm[2 * NEV + 3];
    u32 sk[2 * NEV + 3], sl[NEV + 2], ns = 0;
    memset(sm, 0, sizeof sm);
    u32 scpt = 0;
    for (u32 i = 0; i < NEV; i++) { sk[ns] = SM_EVENT + i, sm[ns].type = OSK_SM_EVENT, sm[ns++].event = FCC(kEvents[i].type); if (!strcmp(kEvents[i].type, "SCPT")) scpt = i; }
    for (u32 i = 0; i < NEV; i++) sk[ns] = SM_NODE + i, sm[ns].type = OSK_SM_QUEST, sm[ns].parent = SM_EVENT + i, sm[ns].quests.first = i, sm[ns++].quests.count = 1, sl[i] = Q_STORY + i;
    sm[2 * NEV - 1].cond.first = 9, sm[2 * NEV - 1].cond.count = 1;
    sl[NEV] = Q_FAIL2, sl[NEV + 1] = Q_STORY + scpt;
    OskRecSmnd *node = &sm[NEV + scpt];
    sl[scpt] = Q_FAIL; /* first child: only the quest that cannot start */
    sk[ns] = SM_EXTRA, sm[ns].type = OSK_SM_BRANCH, sm[ns].parent = SM_EVENT + scpt, sm[ns++].prev = SM_NODE + scpt;
    sk[ns] = SM_EXTRA + 1, sm[ns].type = OSK_SM_QUEST, sm[ns].parent = SM_EXTRA, sm[ns].quests.first = NEV, sm[ns++].quests.count = 2;
    CHECK(node->quests.first == scpt);
    /* the game's own faults in the tree, on two events that must still start their quests: an empty node that names the
     * same place as the first event's (and comes first), and a "previous sibling" that is under another event */
    const u32 e1 = scpt ? 0 : 1, e2 = scpt == e1 + 1 ? e1 + 2 : e1 + 1;
    sk[ns] = SM_EXTRA + 2, sm[ns].type = OSK_SM_QUEST, sm[ns].parent = SM_EVENT + e1, sm[ns++].quests = sm[NEV + e1].quests;
    sm[NEV + e1].quests.count = 0;
    sm[NEV + e2].prev = SM_NODE + scpt;
    s_t.smnd = table("SMND", sizeof sm[0], ns, sk, sm, sl, NEV + 2);
    /* topics */
    OskRecCond c[16];
    memset(c, 0, sizeof c);
    for (u32 i = 0; i < 16; i++) c[i].param3 = -1;
    c[8].func = OSK_CF_GET_ACTOR_VALUE, c[8].param1 = AV_SPEECH, c[8].op = OSK_COND_GE, c[8].flags = OSK_COND_F_USE_GLOBAL, c[8].value.glob = 0xD16A4, c[8].run_on = OSK_COND_RUN_REFERENCE, c[8].reference = PLAYER;
    /* 'QSTR' (a quest started): its quest wants that to be Q_PLAIN (Q1), or every start would start it */
    c[9].func = OSK_CF_GET_EVENT_DATA, c[9].param1 = 0x31510000u, c[9].param2 = Q_PLAIN, c[9].value.f = 1.f;
    s_t.cndp = table("CNDP", sizeof c[0], 16, NULL, c, NULL, 0);
    s_cond = (OskRecCond *)(void *)((u8 *)(size_t)s_t.cndp + ((const OskRecTableHeader *)s_t.cndp)->rows_offset);
    static const u32 tk[] = {T_HELLO, T_PERSUADE, T_BRIBE, T_THREAT, T_BRAWL, T_PLAIN}, ik[] = {I_HELLO, I_YES, I_NO, I_BRIBE, I_THREAT, I_BRAWL, I_PLAIN};
    static const char *const kPrompt[] = {"", "Let me through. (Persuade)", "Take this. (<BribeCost> gold)", "Or else. (Intimidate)", "A hundred says I win. (Brawl)", "Goodbye."};
    static const u32 first[] = {0, 1, 3, 4, 5, 6}, count[] = {1, 2, 1, 1, 1, 1};
    OskRecDial d[6];
    OskRecInfo in[7];
    u32 il[7], rl[7 * 4];
    memset(d, 0, sizeof d), memset(in, 0, sizeof in);
    for (u32 i = 0; i < 6; i++) {
        d[i].name = kPrompt[i][0] ? pool_add(&s_strp, kPrompt[i]) : 0;
        d[i].quest = Q_TALK, d[i].subtype = i ? FCC("CUST") : FCC("HELO"), d[i].priority = 50.f, d[i].branch = i ? 0x3200 + i : 0;
        d[i].branch_flags = i ? OSK_DIAL_BRANCH_START | 1u : 0, d[i].infos.first = first[i], d[i].infos.count = count[i];
        for (u32 k = 0; k < count[i]; k++) in[first[i] + k].topic = tk[i];
    }
    static const u32 emo[7][2] = {{5, 50}, {6, 80}, {1, 100}, {2, 10}, {3, 70}, {7, 20}, {4, 30}};
    for (u32 i = 0; i < 7; i++) {
        char line[24];
        snprintf(line, sizeof line, "Line %u", (unsigned)i);
        il[i] = ik[i];
        rl[4 * i] = pool_add(&s_strd, line), rl[4 * i + 1] = emo[i][0] | emo[i][1] << 8, rl[4 * i + 2] = 1, rl[4 * i + 3] = 0;
        in[i].responses.first = i, in[i].responses.count = 1;
    }
    in[1].cond.first = 8, in[1].cond.count = 1;
    s_t.dial = table("DIAL", sizeof d[0], 6, tk, d, il, 7);
    s_t.info = table("INFO", sizeof in[0], 7, ik, in, rl, 28);
    s_t.strp = table("STRP", 1, s_strp.n, NULL, s_strp.b, NULL, 0);
    s_t.strd = table("STRD", 1, s_strd.n, NULL, s_strd.b, NULL, 0);
}

/* ---------------------------------------------------------------- the world around the quests */
typedef struct World { OskScriptVM *vm; OskQuestSys *qs; void *mem; } World;
static World W;
static struct {
    int action[OSK_QDO_COUNT], service, service_n, saves, fx_kw;
    u32 a, b, ref, nf, stack, shown;
    f32 f[10];
    char s[64];
    int refuse; /* the game does none of it */
    s32 amount;
    f32 level[3], speech[3]; /* player, Anna, Boris */
    s32 gold;
    int checks, check_kind, check_passed;
    f32 light;
} G;
static int cb_action(void *u, int what, u32 ref, u32 a, u32 b, const f32 *f, u32 nf, const char *s) {
    (void)u;
    G.action[what]++, G.ref = ref, G.a = a, G.b = b, G.nf = nf;
    for (u32 i = 0; i < nf && i < OSK_ARRAY_COUNT(G.f); i++) G.f[i] = f[i];
    snprintf(G.s, sizeof G.s, "%s", s ? s : "");
    if (what == OSK_QDO_GIFT_MENU) memcpy(&G.stack, f, 4);
    return !G.refuse;
}
static int cb_query(void *u, int what, u32 ref, u32 a, u32 b, const char *s, f32 *v) {
    (void)u, (void)ref, (void)b;
    if (what == OSK_QASK_HAS_NODE) { *v = !strcmp(s, "NPC Head"); return 1; }
    if (what == OSK_QASK_ENCOUNTER_LEVEL) { *v = 10.f + (f32)a; return 1; }
    return 0;
}
static int cb_effect(void *u, u32 ref, u32 mgef, u32 keyword) { (void)u; G.fx_kw += keyword != 0; return ref == BORIS && (mgef == EFFECT || keyword == KEYWORD); }
static s32 cb_weather(void *u, u32 w) { (void)u; return w == WEATHER ? 3 : -1; }
static s32 cb_eqtype(void *u, u32 actor, int hand) { (void)u; return actor == PLAYER ? (hand ? 7 : 10) : actor == BORIS ? (hand ? 5 : 0) : -1; }
static int cb_path(void *u, u32 actor, u32 target, f32 run, u32 stack) { (void)u, (void)run; G.ref = actor, G.a = target, G.stack = stack, G.shown++; return 1; }
static int cb_save(void *u, int autosave) { (void)u; G.saves += autosave ? 10 : 1; return 1; }
static int cb_rel(void *u, u32 a, u32 b, u32 i, OskQuestRelation *o) { /* Anna is Boris' mother, and his friend */
    (void)u;
    if (i || !((a == NPC_ANNA && (b == NPC_BORIS || !b)) || (a == NPC_BORIS && (b == NPC_ANNA || !b)))) return 0;
    o->rank = 1, o->assoc = ASSOC, o->family = 1, o->parent = a == NPC_ANNA;
    return 1;
}
static OskPerkOwner s_owner; /* the player's perks: the engine's own runtime over PRKE records (test_perk_speech) */
static f32 cb_perk(void *u, u32 actor, int entry, u32 target, f32 v) { (void)u; return actor == PLAYER && osk_perk_ep_tabs(entry) == 2 ? osk_perk_value2(&s_owner, entry, target, v) : v; }
static void cb_service(void *u, int s, u32 actor, s32 amount) { (void)u, (void)actor; G.service = s, G.amount = amount, G.service_n++; }
static int cb_gmst(void *u, const char *n, f32 *f, s32 *i, const char **s) {
    (void)u;
    if (!strcmp(n, "fTest")) { *f = 2.5f; return 1; }
    if (!strcmp(n, "iTest")) { *i = 12; return 1; }
    if (!strcmp(n, "sTest")) { *s = "words"; return 1; }
    return 0;
}
static int who(u32 a) { return a == PLAYER ? 0 : a == ANNA ? 1 : a == BORIS ? 2 : -1; }
static int av_get(void *u, u32 a, int av, int base, f32 *out) { (void)u, (void)base; if (av != AV_SPEECH || who(a) < 0) return 0; *out = G.speech[who(a)]; return 1; }
static s32 av_level(void *u, u32 a) { (void)u; return who(a) < 0 ? -1 : (s32)G.level[who(a)]; }
static s32 item_count(void *u, u32 c, u32 item) { (void)u; return c == PLAYER && item == 0xF ? G.gold : -1; }
enum { LVL_GOLD = 0x520, LVL_TWO = 0x521, LVL_NOTHING = 0x522, GOLD = 0xF, AXE = 0x523 }; /* issue #29: levelled lists */
static int item_roll(void *u, u32 list, s32 count, u32 *form, s32 *n, u32 cap) {
    (void)u;
    CHECK(cap >= 2 && count > 0);
    if (list == LVL_GOLD) { form[0] = GOLD, n[0] = 250 * count; return 1; }
    if (list == LVL_TWO) { form[0] = AXE, n[0] = count, form[1] = GOLD, n[1] = 5; return 2; }
    return list == LVL_NOTHING ? 0 : -1;
}
static s32 held(World *w, u32 ref, u32 item) {
    u32 it[32];
    s32 n[32], sum = 0;
    for (u32 i = 0, k = osk_quest_held_items(w->qs, ref, it, n, 32); i < k; i++) {
        CHECK(it[i] < LVL_GOLD || it[i] > LVL_NOTHING); /* never the list itself */
        if (it[i] == item) sum += n[i];
    }
    return sum;
}
static int world_cond(void *u, u32 func, u32 ref, u32 p1, u32 p2, f32 *v) {
    (void)u, (void)p1, (void)p2;
    if (func == 711 && ref == PLAYER) { *v = G.light; return 1; }
    return 0;
}
static int h_message(void *u, u32 form, const f32 *a, u32 n, u32 stack) { (void)u, (void)form, (void)a, (void)n; G.stack = stack, G.shown++; return 1; }
static int h_sound(void *u, u32 form, u32 ref, u32 stack) { (void)u, (void)form, (void)ref; G.stack = stack, G.shown++; return 1; }
static void world_open(World *w, int callbacks, u32 slice_us) {
    w->vm = make_vm(0);
    OskQuestConfig cfg;
    osk_quest_default_config(&cfg);
    cfg.vm = w->vm, cfg.bindings = s_bind, cfg.tables = s_t, cfg.assume_loaded = 1, cfg.start_slice_us = slice_us, cfg.instant_scenes = 0;
    cfg.hooks.message_show = h_message, cfg.hooks.sound_wait = h_sound;
    cfg.mem_size = osk_quest_sys_mem_size(&cfg);
    cfg.mem = w->mem = malloc(cfg.mem_size);
    w->qs = osk_quest_sys_create(&cfg);
    CHECK(w->qs);
    static const OskQuestAvFns av = {av_get, NULL, NULL, av_level, NULL};
    OskQuestItemFns it;
    OskQuestWorldFns wf;
    memset(&it, 0, sizeof it), memset(&wf, 0, sizeof wf);
    it.count = item_count, it.roll = item_roll, wf.condition = world_cond;
    osk_quest_sys_set_av_fns(w->qs, &av);
    osk_quest_sys_set_item_fns(w->qs, &it);
    osk_quest_sys_set_world_fns(w->qs, &wf);
    if (callbacks) {
        OskQuestCallbacks cb;
        memset(&cb, 0, sizeof cb);
        cb.action = cb_action, cb.query = cb_query, cb.active_effect = cb_effect, cb.weather_class = cb_weather, cb.equipped_type = cb_eqtype;
        cb.path_to = cb_path, cb.save_request = cb_save, cb.relationship = cb_rel, cb.perk_entry = cb_perk, cb.service = cb_service, cb.game_setting = cb_gmst;
        osk_quest_sys_set_callbacks(w->qs, &cb);
    }
    const f32 pos[3] = {0, 0, 0};
    osk_quest_sys_set_player(w->qs, pos, 0, CELL);
    osk_quest_sys_set_player_location(w->qs, TOWN);
}
static void world_close(World *w) { osk_quest_sys_destroy(w->qs); free_vm(w->vm); free(w->mem); memset(w, 0, sizeof *w); }
/* calls a native from a script and returns what the script got (s_said: as a string) */
static const char *s_said;
static OskScriptValue call(const char *cls, const char *fn, u32 self, u32 n, const OskScriptValue *a) {
    const u32 id = begin(W.vm, cls, fn, self, a, n);
    osk_script_run(W.vm, 0.f, 0, 0);
    for (u32 i = 1; i < s_nlog && !osk_script_stack_alive(W.vm, id); i++) /* an event the call raised may have put things too */
        if (s_log[i].type == OSK_SCR_T_INT && s_log[i].v.i == LOCAL_MARK) { s_said = s_text[i - 1]; return s_log[i - 1]; }
    printf("%s.%s: the call did not come back\n", cls, fn);
    CHECK(0);
    return s_log[0];
}
#define O(x) osk_script_obj((x), 0)
#define I(x) osk_script_int(x)
#define F(x) osk_script_float(x)
#define B(x) osk_script_bool(x)
#define S(x) osk_script_string(W.vm, (x))
#define ARGS(...) (OskScriptValue[]){__VA_ARGS__}
#define CALL(cls, fn, self, ...) call(cls, fn, self, (u32)(sizeof(ARGS(__VA_ARGS__)) / sizeof(OskScriptValue)), ARGS(__VA_ARGS__))
#define CALL0(cls, fn, self) call(cls, fn, self, 0, NULL)
static int near(f32 a, f32 b) { return fabsf(a - b) < 1e-3f * (1.f + fabsf(b)); }

/* ---------------------------------------------------------------- 1: the VM */
static u8 s_blob[4 << 20];
static u32 find_tag(const u8 *b, u32 n, const char *tag) { for (u32 i = 0; i + 4 <= n; i++) if (!memcmp(b + i, tag, 4)) return i; return 0; }
static void test_vm_saves(void) {
    OskScriptVM *vm = make_vm(0);
    /* a named latent wait: goes on waiting after the load with the time it had left, and can be answered */
    const OskScriptValue seven = I(7);
    for (int mode = 0; mode < 3; mode++) { /* 0 answered, 1 times out, 2 a save without the section */
        osk_script_reset(vm);
        begin(vm, "test", "nap", 0, &seven, 1);
        osk_script_run(vm, 0.f, 0, 0), osk_script_run(vm, 0.5f, 0, 0);
        CHECK(s_nlog == 0 && osk_script_latent_count(vm, 99) == 1 && osk_script_latent_count(vm, 0) == 1 && !osk_script_latent_count(vm, 98));
        u32 n = osk_script_save(vm, s_blob, sizeof s_blob);
        const u32 at = find_tag(s_blob, n, "STKX");
        CHECK(n && at);
        if (mode == 2) { /* as written before there was one */
            OskScrSaveHeader h;
            memcpy(&h, s_blob, sizeof h);
            h.section_count--, h.size -= n - at;
            memcpy(s_blob, &h, sizeof h);
            n = at;
        }
        OskScriptVM *v2 = make_vm(0);
        CHECK(!osk_script_load(v2, s_blob, n));
        OskScriptStats st;
        osk_script_stats(v2, &st);
        CHECK(st.stacks_restored == 1 && !st.stacks_dropped_on_load);
        s_nlog = 0;
        if (mode == 2) { osk_script_run(v2, 0.f, 0, 0); CHECK(s_nlog == 2 && s_log[0].v.i == 0 && s_log[1].v.i == LOCAL_MARK); }
        else {
            osk_script_run(v2, 1.f, 0, 0);
            CHECK(!s_nlog && osk_script_latent_count(v2, 99) == 1);
            if (mode == 0) CHECK(!osk_script_latent_resume(v2, 99, 8, 5, I(1)) && osk_script_latent_resume(v2, 99, 7, 5, I(31)) == 1);
            else osk_script_run(v2, 0.6f, 0, 0);
            osk_script_run(v2, 0.f, 0, 0);
            CHECK(s_nlog == 2 && s_log[0].v.i == (mode ? 0 : 31) && s_log[1].v.i == LOCAL_MARK && !osk_script_latent_count(v2, 0));
        }
        free_vm(v2);
    }
    /* Utility.Wait needs nothing new in the save: older builds read it, and the rest of the time is kept */
    osk_script_reset(vm);
    const OskScriptInst ob = osk_script_instance_create(vm, 0x900, 0, osk_script_name(vm, "t_obj"));
    CHECK(ob);
    s_nlog = 0;
    osk_script_send_event_to(vm, ob, osk_script_name(vm, "slow"), NULL, 0);
    osk_script_run(vm, 0.f, 0, 0);
    osk_script_run(vm, 0.6f, 0, 0);
    CHECK(s_nlog == 1);
    const u32 n = osk_script_save(vm, s_blob, sizeof s_blob);
    CHECK(n && !find_tag(s_blob, n, "STKX"));
    OskScriptVM *v2 = make_vm(0);
    CHECK(!osk_script_load(v2, s_blob, n));
    osk_script_run(v2, 0.3f, 0, 0);
    CHECK(s_nlog == 1);
    osk_script_run(v2, 0.2f, 0, 0);
    CHECK(s_nlog == 2 && s_log[1].v.i == 3);
    free_vm(v2);
    /* cut short files are refused, not run */
    for (u32 cut = 8; cut < n; cut += 7) { OskScriptVM *v = make_vm(0); osk_script_load(v, s_blob, cut); osk_script_run(v, 1.f, 0, 1000); free_vm(v); }
    free_vm(vm);
}
static void test_vm_locks(void) { /* a latent call lets the object's other events in; they do not mix otherwise */
    OskScriptVM *vm = make_vm(0);
    const OskScriptInst a = osk_script_instance_create(vm, 0x900, 0, osk_script_name(vm, "t_obj"));
    s_nlog = 0;
    osk_script_send_event_to(vm, a, osk_script_name(vm, "slow"), NULL, 0);
    osk_script_send_event_to(vm, a, osk_script_name(vm, "quick"), NULL, 0);
    for (int i = 0; i < 8; i++) osk_script_run(vm, 0.25f, 0, 0);
    CHECK(s_nlog == 3 && s_log[0].v.i == 1 && s_log[1].v.i == 2 && s_log[2].v.i == 3);
    /* cut off by the budget in the middle of a function: the object's next event waits for the end of it */
    s_nlog = 0;
    osk_script_send_event_to(vm, a, osk_script_name(vm, "quick"), NULL, 0);
    osk_script_send_event_to(vm, a, osk_script_name(vm, "slow"), NULL, 0);
    for (int i = 0; i < 40; i++) osk_script_run(vm, 0.1f, 0, 1);
    CHECK(s_nlog == 3 && s_log[0].v.i == 2 && s_log[1].v.i == 1 && s_log[2].v.i == 3);
    free_vm(vm);
}
static void test_vm_lru(void) {
    OskScriptVM *vm = make_vm(0);
    OskScriptStats st;
    const u32 go = osk_script_name(vm, "go");
    u32 big[6];
    s_nlog = 0, s_loads = s_releases = 0;
    for (u32 i = 0; i < 6; i++) {
        char nm[16];
        snprintf(nm, sizeof nm, "t_big%u", (unsigned)i);
        big[i] = osk_script_name(vm, nm);
        if (i < 5) CHECK(osk_script_call_static(vm, big[i], go, NULL, 0));
        osk_script_run(vm, 0.f, 0, 0), osk_script_run(vm, i < 4 ? 2.f : 0.f, 0, 0); /* the fifth is still waiting */
    }
    CHECK(osk_script_instance_create(vm, 0x901, 0, big[5]));
    osk_script_call_static(vm, big[0], go, NULL, 0); /* the first is the one used last */
    osk_script_run(vm, 0.f, 0, 0), osk_script_run(vm, 0.9f, 0, 0);
    osk_script_stats(vm, &st);
    CHECK(st.class_bytes > 120000 && !st.class_evictions && s_releases == 0);
    /* room for four: the two used longest ago go */
    CHECK(osk_script_trim_classes(vm, st.class_bytes - 30000) >= 40000);
    CHECK(!osk_script_class_loaded(vm, big[1]) && !osk_script_class_loaded(vm, big[2]) && osk_script_class_loaded(vm, big[3]));
    osk_script_trim_classes(vm, 0);
    CHECK(!osk_script_class_loaded(vm, big[3]) && osk_script_class_loaded(vm, big[0]) && osk_script_class_loaded(vm, big[4]) && osk_script_class_loaded(vm, big[5]));
    CHECK(s_releases == 3);
    osk_script_run(vm, 1.f, 0, 0); /* the waiting ones go on */
    /* and back on demand */
    const int loads = s_loads;
    s_nlog = 0;
    CHECK(osk_script_call_static(vm, big[2], go, NULL, 0));
    osk_script_run(vm, 0.f, 0, 0), osk_script_run(vm, 1.1f, 0, 0);
    CHECK(s_loads == loads + 1 && s_nlog == 2 && s_log[0].v.i == 102 && s_log[1].v.i == 202);
    osk_script_stats(vm, &st);
    CHECK(st.class_evictions == 3 && st.class_reloads == 1 && !st.errors);
    free_vm(vm);
    /* by itself, over the budget: classes not used for a while */
    vm = make_vm(50000);
    for (u32 i = 0; i < 4; i++) osk_script_call_static(vm, big[i], go, NULL, 0);
    for (u32 i = 0; i < 900; i++) osk_script_run(vm, 0.033f, 0, 0);
    osk_script_stats(vm, &st);
    CHECK(st.class_evictions >= 2 && st.class_bytes <= 50000);
    free_vm(vm);
}
/* Waits of the game's own natives over a quest save. */
static void test_latent_natives(void) {
    enum { WAIT, GAMETIME, ANIM_EVENT, PLAY_ANIM, MESSAGE, SOUND_WAIT, PATH, GIFT, N };
    for (int k = 0; k < N; k++) {
        memset(&G, 0, sizeof G);
        world_open(&W, 1, 0);
        const OskScriptValue f1 = F(1.f), f2 = F(2.f), two[2] = {S("Open"), S("Done")}, gift[4] = {B(1), O(0), B(0), B(0)}, to[2] = {O(CRATE), F(1.f)}, at = O(CRATE);
        OskScriptValue nine[9];
        for (int i = 0; i < 9; i++) nine[i] = F(0.f);
        switch (k) {
        case WAIT: begin(W.vm, "utility", "wait", 0, &f1, 1); break;
        case GAMETIME: begin(W.vm, "utility", "waitgametime", 0, &f2, 1); break;
        case ANIM_EVENT: begin(W.vm, "objectreference", "waitforanimationevent", CRATE, &two[1], 1); break;
        case PLAY_ANIM: begin(W.vm, "objectreference", "playanimationandwait", CRATE, two, 2); break;
        case MESSAGE: begin(W.vm, "message", "show", MESG, nine, 9); break;
        case SOUND_WAIT: begin(W.vm, "sound", "playandwait", SOUND, &at, 1); break;
        case PATH: begin(W.vm, "actor", "pathtoreference", ANNA, to, 2); break;
        default: begin(W.vm, "actor", "showgiftmenu", ANNA, gift, 4); break;
        }
        osk_quest_sys_update(W.qs, 0.f, 0);
        osk_quest_sys_update(W.qs, 0.5f, 0);
        osk_quest_sys_update(W.qs, 0.1f, 0);
        if (s_nlog) { printf("latent %d did not wait\n", k); CHECK(0); }
        const u32 shown = G.shown + (u32)G.action[OSK_QDO_GIFT_MENU], n = osk_quest_save(W.qs, s_blob, sizeof s_blob);
        CHECK(n);
        world_close(&W);
        world_open(&W, 1, 0);
        CHECK(!osk_quest_load(W.qs, s_blob, n));
        osk_quest_sys_update(W.qs, 0.05f, 0);
        s32 want = 0;
        const u32 again = G.shown + (u32)G.action[OSK_QDO_GIFT_MENU];
        if (k != SOUND_WAIT) CHECK(s_nlog == 0);
        switch (k) {
        case WAIT: osk_quest_sys_update(W.qs, 0.2f, 0); CHECK(!s_nlog); osk_quest_sys_update(W.qs, 0.5f, 0); break;
        case GAMETIME: osk_quest_sys_update(W.qs, 200.f, 0); CHECK(!s_nlog); osk_quest_sys_update(W.qs, 170.f, 0); break;
        case ANIM_EVENT: case PLAY_ANIM: osk_quest_anim_event(W.qs, CRATE, "Other"); CHECK(!s_nlog); osk_quest_anim_event(W.qs, CRATE, "done"); want = 1; break;
        case MESSAGE: CHECK(again == shown + 1); osk_quest_message_done(W.qs, G.stack, 2); want = 2; break;
        case SOUND_WAIT: want = 1; break; /* it is over */
        case PATH: CHECK(again == shown + 1 && G.a == CRATE); osk_quest_path_done(W.qs, G.stack, 1); want = 1; break;
        default: CHECK(again == shown + 1); osk_quest_gift_menu_done(W.qs, G.stack, 35); want = 35; break;
        }
        osk_quest_sys_update(W.qs, 0.01f, 0);
        if (s_nlog != 2 || s_log[0].v.i != want || s_log[1].v.i != LOCAL_MARK) { printf("latent %d: %u values, %d\n", k, (unsigned)s_nlog, (int)s_log[0].v.i); CHECK(0); }
        world_close(&W);
    }
    /* nobody sends the event: false, after a while, not for ever */
    world_open(&W, 1, 0);
    const OskScriptValue ev = S("Never");
    begin(W.vm, "objectreference", "waitforanimationevent", ANNA, &ev, 1);
    for (int i = 0; i < 100; i++) osk_quest_sys_update(W.qs, 0.1f, 0);
    CHECK(s_nlog == 2 && !s_log[0].v.i);
    world_close(&W);
}

/* ---------------------------------------------------------------- 2: natives */
static void test_natives(void) {
    memset(&G, 0, sizeof G);
    G.level[0] = 20, G.level[1] = G.level[2] = 10, G.speech[0] = 40, G.speech[1] = G.speech[2] = 15;
    world_open(&W, 1, 0);
    for (u32 i = 0; i < NNAT; i++) if (!osk_script_native_bound(W.vm, s_native_row[i])) { printf("unbound: %s.%s\n", kNat[i].cls, kNat[i].fn); CHECK(0); }
    /* what were stubs */
    u32 sh[4];
    f32 left[4];
    CALL("effectshader", "play", SHADER, O(ANNA), F(3.f));
    CHECK(G.action[OSK_QDO_SHADER] == 1 && G.ref == ANNA && G.a == SHADER && G.b == 1);
    CHECK(osk_quest_effect_shaders(W.qs, ANNA, sh, left, 4) == 1 && sh[0] == SHADER && near(left[0], 3.f));
    osk_quest_sys_update(W.qs, 4.f, 0);
    CHECK(osk_quest_effect_shaders(W.qs, ANNA, sh, left, 4) == 0);
    CALL("effectshader", "play", SHADER, O(ANNA), F(-1.f));
    osk_quest_sys_update(W.qs, 60.f, 0);
    CHECK(osk_quest_effect_shaders(W.qs, ANNA, sh, left, 4) == 1 && left[0] < 0);
    CALL("effectshader", "stop", SHADER, O(ANNA));
    CHECK(osk_quest_effect_shaders(W.qs, ANNA, sh, left, 4) == 0 && G.b == 0);
    CHECK(CALL0("actor", "isallowedtofly", ANNA).v.i == 1);
    CALL("actor", "setallowflying", ANNA, B(0));
    CHECK(CALL0("actor", "isallowedtofly", ANNA).v.i == 0 && CALL0("actor", "isallowedtofly", BORIS).v.i == 1);
    CALL("objectreference", "setdestroyed", CRATE, B(1));
    CHECK(osk_quest_actor_state(W.qs, CRATE) & OSK_QAS_DESTROYED);
    CALL0("game", "requestsave", 0), CALL0("game", "requestautosave", 0);
    CHECK(G.saves == 11 && !osk_quest_take_save_request(W.qs));
    int a = 0, b = 0, c = 0;
    CHECK(!osk_quest_in_chargen(W.qs, &a, &b, &c));
    CALL("game", "setinchargen", 0, B(1), B(0), B(1));
    CHECK(osk_quest_in_chargen(W.qs, &a, &b, &c) && a && !b && c);
    CALL("game", "addachievement", 0, I(5));
    CHECK(G.action[OSK_QDO_ACHIEVEMENT] == 1 && G.a == 5);
    CALL0("game", "precachechargen", 0);
    CHECK(G.action[OSK_QDO_CHARGEN_PRECACHE] == 1 && G.a == 1);
    CALL0("game", "precachechargenclear", 0);
    CHECK(G.action[OSK_QDO_CHARGEN_PRECACHE] == 2 && G.a == 0);
    CHECK(CALL("objectreference", "adddependentanimatedobjectreference", CRATE, O(ANNA)).v.i == 1);
    CHECK(CALL("objectreference", "adddependentanimatedobjectreference", CRATE, O(BORIS)).v.i == 1);
    u32 dep[4];
    CHECK(osk_quest_dependent_refs(W.qs, CRATE, dep, 4) == 2);
    CHECK(CALL("objectreference", "removedependentanimatedobjectreference", CRATE, O(ANNA)).v.i == 1);
    CHECK(osk_quest_dependent_refs(W.qs, CRATE, dep, 4) == 1 && dep[0] == BORIS);
    CHECK(CALL("objectreference", "hasnode", ANNA, S("NPC Head")).v.i == 1 && CALL("objectreference", "hasnode", ANNA, S("Tail")).v.i == 0);
    CHECK(CALL("objectreference", "playimpacteffect", ANNA, O(EFFECT), S("NPC Head"), F(0), F(0), F(-1), F(512), B(1), B(0)).v.i == 1);
    CHECK(G.action[OSK_QDO_IMPACT] == 1 && G.f[2] == -1.f && G.f[3] == 512.f && !strcmp(G.s, "NPC Head"));
    CHECK(CALL0("weather", "getclassification", WEATHER).v.i == 3 && CALL0("weather", "getclassification", 0x999).v.i == -1);
    CHECK(CALL("actor", "getequippeditemtype", PLAYER, I(1)).v.i == 7 && CALL("actor", "getequippeditemtype", PLAYER, I(0)).v.i == 10);
    CHECK(CALL("actor", "getequippeditemtype", BORIS, I(1)).v.i == 5);
    CHECK(CALL("actor", "hasmagiceffect", BORIS, O(EFFECT)).v.i == 1 && CALL("actor", "hasmagiceffect", ANNA, O(EFFECT)).v.i == 0);
    CHECK(CALL("actor", "hasmagiceffectwithkeyword", BORIS, O(KEYWORD)).v.i == 1 && G.fx_kw);
    /* a quest's life */
    CHECK(!CALL0("quest", "isrunning", Q_PLAIN).v.i && CALL0("quest", "start", Q_PLAIN).v.i == 1);
    CHECK(CALL0("quest", "isrunning", Q_PLAIN).v.i && !CALL0("quest", "isstarting", Q_PLAIN).v.i && !CALL0("quest", "isstopping", Q_PLAIN).v.i);
    CALL0("quest", "stop", Q_PLAIN);
    osk_quest_sys_update(W.qs, 0.1f, 0);
    CHECK(!osk_quest_is_running(W.qs, Q_PLAIN));
    /* actors */
    CALL0("actor", "drawweapon", ANNA);
    CHECK(G.action[OSK_QDO_DRAW_WEAPON] == 1 && CALL0("actor", "isweapondrawn", ANNA).v.i == 1 && !CALL0("actor", "isweapondrawn", BORIS).v.i);
    CALL0("actor", "startsneaking", ANNA);
    CHECK(CALL0("actor", "issneaking", ANNA).v.i == 1);
    CALL("actor", "setunconscious", ANNA, B(1));
    CHECK(CALL0("actor", "isunconscious", ANNA).v.i == 1);
    CALL("actor", "setunconscious", ANNA, B(0));
    CHECK(!CALL0("actor", "isunconscious", ANNA).v.i);
    CALL("actor", "setdontmove", ANNA, B(1));
    CHECK(osk_quest_actor_state(W.qs, ANNA) & OSK_QAS_DONT_MOVE);
    s32 mood = -1, strength = -1;
    CALL("actor", "setexpressionoverride", ANNA, I(5), I(60));
    CHECK(osk_quest_expression(W.qs, ANNA, &mood, &strength) && mood == 5 && strength == 60);
    CALL0("actor", "clearexpressionoverride", ANNA);
    CHECK(!osk_quest_expression(W.qs, ANNA, &mood, &strength));
    CALL("actor", "setdoingfavor", ANNA, B(1));
    CHECK(CALL0("actor", "isdoingfavor", ANNA).v.i == 1 && G.service == OSK_QSVC_FAVOR && G.amount == 1);
    CALL0("actor", "unequipall", ANNA);
    CHECK(G.action[OSK_QDO_UNEQUIP_ALL] == 1);
    CHECK(CALL("actor", "getrelationshiprank", ANNA, O(BORIS)).v.i == 1); /* the record's */
    CALL("actor", "setrelationshiprank", ANNA, O(BORIS), I(-3));
    CHECK(CALL("actor", "getrelationshiprank", ANNA, O(BORIS)).v.i == -3);
    CHECK(CALL("actor", "hasassociation", ANNA, O(ASSOC), O(BORIS)).v.i == 1 && !CALL("actor", "hasassociation", ANNA, O(ASSOC), O(PLAYER)).v.i);
    CHECK(CALL("actor", "hasfamilyrelationship", BORIS, O(ANNA)).v.i == 1);
    CHECK(CALL("actor", "hasparentrelationship", ANNA, O(BORIS)).v.i != CALL("actor", "hasparentrelationship", BORIS, O(ANNA)).v.i);
    CALL("actor", "setactorvalue", ANNA, S("Health"), F(200.f));
    CALL("actor", "damageactorvalue", ANNA, S("Health"), F(50.f));
    CHECK(near(CALL("actor", "getactorvalue", ANNA, S("Health")).v.f, 150.f) && near(CALL("actor", "getactorvaluepercentage", ANNA, S("Health")).v.f, 0.75f));
    CALL("actor", "restoreactorvalue", ANNA, S("Health"), F(500.f));
    CHECK(near(CALL("actor", "getactorvalue", ANNA, S("Health")).v.f, 200.f)); /* never over the maximum */
    /* a killed actor under StartDeferredKill dies at its end */
    CALL0("actor", "startdeferredkill", BORIS);
    osk_quest_actor_hit(W.qs, BORIS, PLAYER, 0); /* (who struck last did it, when nobody says) */
    CHECK(!osk_quest_actor_killed(W.qs, BORIS, 0) && !osk_quest_ref_dead(W.qs, BORIS) && (osk_quest_actor_state(W.qs, BORIS) & OSK_QAS_DEFERRED_DEAD));
    CALL0("actor", "enddeferredkill", BORIS);
    CHECK(osk_quest_ref_dead(W.qs, BORIS) && CALL0("actor", "getkiller", BORIS).v.u == PLAYER);
    /* references */
    CHECK(near(CALL0("objectreference", "getscale", CRATE).v.f, 2.f));
    CALL("objectreference", "setscale", CRATE, F(0.5f));
    CHECK(near(CALL0("objectreference", "getscale", CRATE).v.f, 0.5f) && near(osk_quest_ref_scale(W.qs, CRATE), 0.5f) && G.action[OSK_QDO_SCALE] == 1);
    CALL("objectreference", "setactorowner", CRATE, O(NPC_ANNA));
    CHECK(CALL0("objectreference", "getactorowner", CRATE).v.u == NPC_ANNA);
    CALL("objectreference", "applyhavokimpulse", CRATE, F(1), F(0), F(0), F(80));
    CHECK(G.action[OSK_QDO_HAVOK_IMPULSE] == 1 && G.f[3] == 80.f);
    CALL("objectreference", "createdetectionevent", CRATE, O(ANNA), I(25));
    CHECK(G.action[OSK_QDO_DETECTION] == 1 && G.a == ANNA && G.b == 25);
    CHECK(CALL("objectreference", "calculateencounterlevel", CRATE, I(4)).v.i == 14);
    /* game, maths, debug */
    CHECK(CALL("game", "getgamesettingfloat", 0, S("fTest")).v.f == 2.5f && CALL("game", "getgamesettingint", 0, S("iTest")).v.i == 12);
    CALL("game", "getgamesettingstring", 0, S("sTest"));
    CHECK(!strcmp(s_said, "words"));
    CALL("game", "addperkpoints", 0, I(3));
    CHECK(G.action[OSK_QDO_PERK_POINTS] == 1 && G.a == 3);
    osk_quest_set_last_horse(W.qs, HORSE);
    CHECK(CALL0("game", "getplayerslastriddenhorse", 0).v.u == HORSE);
    CALL0("game", "servetime", 0), CALL("game", "triggerscreenblood", 0, I(10)), CALL0("game", "quittomainmenu", 0), CALL("debug", "setgodmode", 0, B(1)), CALL0("debug", "quitgame", 0);
    CHECK(G.action[OSK_QDO_SERVE_TIME] && G.action[OSK_QDO_SCREEN_BLOOD] && G.action[OSK_QDO_MAIN_MENU] && G.action[OSK_QDO_GOD_MODE] && G.action[OSK_QDO_QUIT]);
    static const char *const kCtl[] = {"ismovementcontrolsenabled", "isfightingcontrolsenabled", "iscamswitchcontrolsenabled", "islookingcontrolsenabled",
                                       "issneakingcontrolsenabled", "ismenucontrolsenabled", "isactivatecontrolsenabled", "isjournalcontrolsenabled"};
    for (u32 i = 0; i < 8; i++) {
        OskScriptValue d[9];
        for (u32 k = 0; k < 8; k++) d[k] = B(k == i);
        d[8] = I(0);
        CHECK(CALL0("game", kCtl[i], 0).v.i == 1);
        call("game", "disableplayercontrols", 0, 9, d);
        for (u32 k = 0; k < 8; k++) CHECK(CALL0("game", kCtl[k], 0).v.i == (k != i));
        call("game", "enableplayercontrols", 0, 9, d);
    }
    CHECK(near(CALL("math", "sin", 0, F(30.f)).v.f, 0.5f) && near(CALL("math", "cos", 0, F(60.f)).v.f, 0.5f) && near(CALL("math", "tan", 0, F(45.f)).v.f, 1.f)); /* degrees */
    CHECK(near(CALL("math", "asin", 0, F(0.5f)).v.f, 30.f) && near(CALL("math", "acos", 0, F(0.5f)).v.f, 60.f) && near(CALL("math", "atan", 0, F(1.f)).v.f, 45.f));
    CHECK(near(CALL("math", "degreestoradians", 0, F(180.f)).v.f, 3.14159265f) && near(CALL("math", "radianstodegrees", 0, F(3.14159265f)).v.f, 180.f));
    CHECK(CALL("math", "logicaland", 0, I(12), I(10)).v.i == 8 && CALL("math", "logicalor", 0, I(12), I(10)).v.i == 14);
    CHECK(CALL("math", "logicalxor", 0, I(12), I(10)).v.i == 6 && CALL("math", "logicalnot", 0, I(0)).v.i == -1);
    CALL("ingredient", "learneffect", INGR, I(2));
    CHECK(osk_quest_ingredient_known(W.qs, INGR) == 4);
    CHECK(CALL0("ingredient", "learnnexteffect", INGR).v.i == 0 && CALL0("ingredient", "learnnexteffect", INGR).v.i == 1 && CALL0("ingredient", "learnnexteffect", INGR).v.i == 3);
    CHECK(osk_quest_ingredient_known(W.qs, INGR) == 15);
    u32 form = 0;
    s32 lv = 0, cnt = 0;
    CALL("leveleditem", "addform", LIST, O(SWORD), I(5), I(2));
    CHECK(osk_quest_leveled_added(W.qs, LIST, 0, &form, &lv, &cnt) == 1 && form == SWORD && lv == 5 && cnt == 2);
    CALL0("leveleditem", "revert", LIST);
    CHECK(!osk_quest_leveled_added(W.qs, LIST, 0, &form, &lv, &cnt));
    CALL("weapon", "fire", SWORD, O(CRATE), O(0)), CALL("spell", "remotecast", SPELL, O(CRATE), O(ANNA), O(BORIS));
    CHECK(G.action[OSK_QDO_FIRE_WEAPON] == 1 && G.action[OSK_QDO_REMOTE_CAST] == 1 && G.ref == CRATE && G.a == SPELL && G.b == BORIS);
    /* what scripts set is in the save */
    CALL("objectreference", "setscale", CRATE, F(0.25f)), CALL("actor", "setexpressionoverride", ANNA, I(3), I(40));
    const u32 n = osk_quest_save(W.qs, s_blob, sizeof s_blob);
    CHECK(n);
    world_close(&W);
    world_open(&W, 0, 0); /* and with no callbacks at all: state, defaults, nothing crashes */
    CHECK(!osk_quest_load(W.qs, s_blob, n));
    CHECK(near(osk_quest_ref_scale(W.qs, CRATE), 0.25f) && osk_quest_expression(W.qs, ANNA, &mood, &strength) && mood == 3 && strength == 40);
    CHECK(!CALL0("actor", "isallowedtofly", ANNA).v.i && osk_quest_ingredient_known(W.qs, INGR) == 15 && CALL0("game", "getplayerslastriddenhorse", 0).v.u == HORSE);
    CALL0("game", "requestautosave", 0);
    CHECK(osk_quest_take_save_request(W.qs) == 2 && osk_quest_take_save_request(W.qs) == 0);
    CHECK(CALL0("weather", "getclassification", WEATHER).v.i == -1 && CALL("objectreference", "hasnode", ANNA, S("NPC Head")).v.i == 1); /* a thing that is there has the nodes scripts name */
    CHECK(!CALL("actor", "pathtoreference", ANNA, O(0), F(1.f)).v.i);
    OskScriptStats st;
    osk_script_stats(W.vm, &st);
    CHECK(!st.unbound_native_calls);
    world_close(&W);
}

/* ---------------------------------------------------------------- 3: conditions */
/* TESV.exe: the 395 functions of the script function table with a condition evaluator */
static const u16 kExe[][2] = {
    {0, 1}, {5, 6}, {8, 8}, {10, 12}, {14, 14}, {18, 18}, {24, 27}, {32, 32}, {35, 36}, {39, 39}, {41, 50}, {53, 53}, {56, 56}, {58, 75}, {77, 77}, {79, 81}, {84, 84},
    {91, 91}, {98, 99}, {101, 103}, {106, 112}, {116, 118}, {122, 123}, {125, 125}, {127, 136}, {141, 150}, {152, 154}, {157, 157}, {159, 159}, {161, 163}, {170, 170},
    {172, 172}, {175, 176}, {180, 182}, {185, 185}, {190, 190}, {192, 193}, {195, 195}, {197, 197}, {199, 199}, {203, 203}, {214, 215}, {219, 219}, {223, 230}, {235, 235},
    {237, 237}, {242, 242}, {244, 244}, {246, 250}, {254, 255}, {258, 259}, {261, 267}, {274, 274}, {277, 278}, {280, 280}, {282, 282}, {285, 289}, {300, 300}, {304, 306},
    {309, 310}, {312, 315}, {318, 318}, {320, 320}, {323, 323}, {325, 325}, {327, 327}, {329, 329}, {332, 332}, {338, 339}, {353, 354}, {358, 362}, {365, 368}, {370, 370},
    {372, 373}, {375, 376}, {378, 378}, {381, 381}, {390, 391}, {396, 398}, {402, 403}, {407, 410}, {414, 416}, {426, 427}, {429, 430}, {432, 432}, {434, 435}, {437, 437},
    {444, 450}, {453, 454}, {458, 459}, {463, 463}, {465, 465}, {470, 470}, {473, 473}, {476, 477}, {479, 479}, {487, 488}, {491, 491}, {493, 495}, {497, 497}, {499, 501},
    {503, 503}, {508, 508}, {513, 513}, {515, 525}, {528, 528}, {530, 530}, {533, 535}, {543, 543}, {547, 547}, {550, 550}, {552, 552}, {554, 555}, {560, 563}, {565, 572},
    {574, 574}, {576, 577}, {579, 580}, {584, 584}, {589, 592}, {594, 598}, {600, 606}, {608, 608}, {610, 627}, {629, 633}, {635, 642}, {644, 647}, {650, 652}, {654, 657},
    {659, 660}, {664, 664}, {672, 676}, {678, 678}, {680, 684}, {691, 694}, {696, 707}, {709, 711}, {713, 716}, {718, 726}, {730, 733}};
static int in_exe(u32 f) { for (u32 i = 0; i < OSK_ARRAY_COUNT(kExe); i++) if (f >= kExe[i][0] && f <= kExe[i][1]) return 1; return 0; }
/* does `func(p1, p2) op value` hold for subj; *known = the evaluator has the function */
static int cond(u32 func, u32 p1, u32 p2, u32 subj, u32 target, int op, f32 value, int *known) {
    OskRecCond *c = &s_cond[0];
    memset(c, 0, sizeof *c);
    c->op = (u8)op, c->func = (u16)func, c->value.f = value, c->param1 = p1, c->param2 = p2, c->param3 = -1;
    const OskCondCtx ctx = {.quest = Q_TALK, .subject = subj, .target = target};
    const OskRecCondRef r = {0, 1};
    OskQuestQ2Stats a, b;
    osk_quest_q2_stats(W.qs, &a);
    const int ok = osk_quest_cond_eval(W.qs, r, &ctx);
    osk_quest_q2_stats(W.qs, &b);
    if (known) *known = a.cond_unknown == b.cond_unknown;
    return ok;
}
static int is(u32 func, u32 p1, u32 p2, u32 subj, f32 value) {
    int k = 0;
    const int r = cond(func, p1, p2, subj, 0, OSK_COND_EQ, value, &k);
    if (!k) { printf("condition %u is not known\n", (unsigned)func); CHECK(0); }
    return r;
}
/* issue #29: a reward that is a levelled list, given by AddItem, as a form list's item, or as a reference made of it */
static void test_list_rewards(void) {
    memset(&G, 0, sizeof G);
    world_open(&W, 1, 0);
    CALL("objectreference", "additem", CRATE, O(LVL_GOLD), I(1), B(0));
    CHECK(held(&W, CRATE, GOLD) == 250);
    CALL("objectreference", "additem", CRATE, O(LVL_TWO), I(2), B(0));
    CHECK(held(&W, CRATE, GOLD) == 255 && held(&W, CRATE, AXE) == 2);
    CALL("objectreference", "additem", CRATE, O(LVL_NOTHING), I(1), B(0));
    CALL("objectreference", "additem", CRATE, O(VOICES), I(3), B(0)); /* (any form list will do) */
    CHECK(held(&W, CRATE, VOICE_B) == 3 && held(&W, CRATE, VOICES) == 0);
    CALL("objectreference", "removeitem", CRATE, O(VOICES), I(2), B(0), O(0));
    CHECK(held(&W, CRATE, VOICE_B) == 1);
    const u32 ref = CALL("objectreference", "placeatme", ANNA, O(LVL_GOLD), I(1), B(0), B(0)).v.u;
    CHECK(ref && CALL0("objectreference", "getbaseobject", ref).v.u == GOLD);
    CALL("objectreference", "additem", ANNA, O(ref), I(1), B(0));
    CHECK(held(&W, ANNA, GOLD) == 250);
    world_close(&W);
}
static void test_conditions(void) {
    memset(&G, 0, sizeof G);
    G.level[0] = 20, G.level[1] = G.level[2] = 10, G.speech[0] = 40, G.speech[1] = G.speech[2] = 15, G.light = 73.f;
    world_open(&W, 1, 0);
    u32 n = 0, bad = 0;
    for (u32 f = 0; f < 760; f++) {
        n += (u32)in_exe(f);
        int any = 0;
        for (int i = 0; i < 4; i++) { /* nobody, the player, somebody, a thing: none of them may crash it */
            static const u32 who4[4] = {0, PLAYER, ANNA, CRATE};
            int known = 0;
            cond(f, i == 2 ? ANNA : 0, 0, who4[i], PLAYER, OSK_COND_EQ, 1.f, &known);
            any |= known;
        }
        /* about a package's data (325, 611, 612), an event (576) or a script's variable (629, 630) that is not there */
        const int nothing = f == 325 || f == 611 || f == 612 || f == 576 || f == 629 || f == 630;
        if (f == 734) { bad += !any; continue; } /* IsOverEncumbered, which only the Special Edition has */
        if (any != (in_exe(f) && !nothing)) { printf("condition %u: known %d, in TESV.exe %d\n", (unsigned)f, any, in_exe(f)); bad++; }
    }
    CHECK(n == 395 && !bad);
    /* with the numbers they have in the game */
    CHECK(is(1 /* GetDistance */, ANNA, 0, PLAYER, 100.f) && is(24 /* GetScale */, 0, 0, CRATE, 2.f));
    CHECK(is(8 /* GetAngle */, 'Z', 0, ANNA, 90.f) && is(6 /* GetPos */, 'X', 0, BORIS, 200.f) && is(10 /* GetStartingPos */, 'X', 0, BORIS, 200.f));
    CHECK(is(70 /* GetIsSex */, 1, 0, ANNA, 1.f) && is(68 /* GetIsClass */, CLASS_A, 0, ANNA, 1.f) && is(129 /* GetPCIsClass */, CLASS_A, 0, ANNA, 1.f) && is(129, TOWN, 0, ANNA, 0.f));
    CHECK(is(426 /* GetIsVoiceType */, VOICE_B, 0, BORIS, 1.f) && is(426, VOICES, 0, BORIS, 1.f) && is(426, VOICES, 0, ANNA, 0.f)); /* a list of voices */
    CHECK(is(80 /* GetLevel */, 0, 0, ANNA, 10.f) && is(14 /* GetActorValue */, AV_SPEECH, 0, PLAYER, 40.f));
    CHECK(is(698 /* IsAllowedToFly */, 0, 0, ANNA, 1.f));
    osk_quest_set_actor_state(W.qs, ANNA, OSK_QAS_NO_FLY | OSK_QAS_UNCONSCIOUS, 1);
    CHECK(is(698, 0, 0, ANNA, 0.f) && is(242 /* GetUnconscious */, 0, 0, ANNA, 1.f) && is(242, 0, 0, BORIS, 0.f));
    CHECK(is(503 /* GetAllowWorldInteractions */, 0, 0, BORIS, 1.f) && is(503, 0, 0, ANNA, 0.f));
    CHECK(is(258 /* HasAssociationType */, BORIS, ASSOC, ANNA, 1.f) && is(258, BORIS, KEYWORD, ANNA, 0.f) && is(259 /* HasFamilyRelationship */, ANNA, 0, BORIS, 1.f));
    CHECK(is(617 /* HasAssociationTypeAny */, ASSOC, 0, BORIS, 1.f) && is(615 /* GetHighestRelationshipRank */, 0, 0, ANNA, 1.f) && is(403 /* GetRelationshipRank */, ANNA, 0, BORIS, 1.f));
    CHECK(is(214 /* HasMagicEffect */, EFFECT, 0, BORIS, 1.f) && is(699 /* HasMagicEffectKeyword */, KEYWORD, 0, BORIS, 1.f) && is(699, KEYWORD, 0, ANNA, 0.f));
    CHECK(is(711 /* GetLightLevel: the game answers */, 0, 0, PLAYER, 73.f) && is(555 /* HasLoaded3D */, 0, 0, CRATE, 1.f) && is(640 /* GetActorValuePercent */, OSK_AV_IDX_HEALTH, 0, ANNA, 1.f));
    CHECK(is(43 /* SameRace */, ANNA, 0, BORIS, 1.f) && is(44 /* SameSex */, ANNA, 0, BORIS, 0.f) && is(353 /* IsActor */, 0, 0, ANNA, 1.f) && is(353, 0, 0, CRATE, 0.f));
    /* GetEventData: the event's keyword (K1) is this one; its first reference has this base */
    OskStoryEvent e;
    memset(&e, 0, sizeof e);
    e.type = FCC("SCPT"), e.ref1 = ANNA, e.keyword = KEYWORD;
    const OskCondCtx ectx = {.quest = Q_TALK, .subject = ANNA, .event = &e};
    const OskRecCondRef er = {0, 1};
    for (u32 i = 0; i < 2; i++) {
        memset(&s_cond[0], 0, sizeof s_cond[0]);
        s_cond[0].func = OSK_CF_GET_EVENT_DATA, s_cond[0].value.f = 1.f, s_cond[0].param1 = 0x314B0000u, s_cond[0].param2 = i ? SWORD : KEYWORD, s_cond[0].param3 = -1;
        CHECK(osk_quest_cond_eval(W.qs, er, &ectx) == !i);
    }
    CALL0("actor", "drawweapon", ANNA);
    CHECK(is(263 /* IsWeaponOut */, 0, 0, ANNA, 1.f) && is(263, 0, 0, BORIS, 0.f));
    osk_quest_actor_killed(W.qs, BORIS, PLAYER);
    CHECK(is(46 /* GetDead */, 0, 0, BORIS, 1.f) && is(408 /* IsKiller */, PLAYER, 0, BORIS, 1.f));
    world_close(&W);
    /* no relationship records: not known (passes), never a made-up "no" */
    world_open(&W, 0, 0);
    static const u16 kRel[] = {258, 259, 261, 615, 616, 617, 618};
    for (u32 i = 0; i < OSK_ARRAY_COUNT(kRel); i++) { int k = 1; CHECK(cond(kRel[i], BORIS, ASSOC, ANNA, 0, OSK_COND_EQ, 1.f, &k) && !k); }
    world_close(&W);
}

/* ---------------------------------------------------------------- 4: story manager */
static u32 raise_event(u32 i, OskStoryEvent *e) { /* through the entry point the game uses; e: what the quest should hear */
    OskQuestSys *q = W.qs;
    memset(e, 0, sizeof *e);
    e->type = FCC(kEvents[i].type);
#define EV(r1, r2, l1, l2, k1, v1, v2) (e->ref1 = (r1), e->ref2 = (r2), e->loc1 = (l1), e->loc2 = (l2), e->keyword = (k1), e->value1 = (v1), e->value2 = (v2))
    switch (e->type) {
    case OSK_FOURCC('K', 'I', 'L', 'L'): EV(BORIS, PLAYER, TOWN, 0, 0, 1 /* a crime */, 0); return osk_quest_actor_killed(q, BORIS, PLAYER);
    case OSK_FOURCC('C', 'L', 'O', 'C'): EV(PLAYER, 0, 0, TOWN, 0, 0, 0); return osk_quest_player_changed_location(q, 0, TOWN);
    case OSK_FOURCC('S', 'C', 'P', 'T'): EV(ANNA, BORIS, TOWN, 0, KEYWORD, 3, 4); return osk_quest_story_event(q, e);
    case OSK_FOURCC('A', 'D', 'I', 'A'): EV(ANNA, BORIS, TOWN, 0, 0, 0, 0); return osk_quest_story_dialogue(q, TOWN, ANNA, BORIS);
    case OSK_FOURCC('A', 'I', 'P', 'L'): EV(ANNA, CRATE, TOWN, 0, SWORD, 5, 1); return osk_quest_item_acquired(q, SWORD, 1, ANNA, CRATE, 5);
    case OSK_FOURCC('R', 'E', 'M', 'P'): EV(PLAYER, CRATE, TOWN, 0, SWORD, 2, 0); return osk_quest_story_item_removed(q, PLAYER, CRATE, 0, SWORD, 2);
    case OSK_FOURCC('L', 'E', 'V', 'L'): EV(PLAYER, 0, 0, 0, 0, 12, 0); return osk_quest_story_level_up(q, 12);
    case OSK_FOURCC('C', 'A', 'S', 'T'): EV(PLAYER, ANNA, TOWN, 0, SPELL, 0, 0); return osk_quest_story_cast(q, PLAYER, ANNA, SPELL);
    case OSK_FOURCC('C', 'R', 'F', 'T'): EV(CRATE, 0, TOWN, 0, SWORD, 0, 0); return osk_quest_story_craft(q, CRATE, SWORD);
    case OSK_FOURCC('J', 'A', 'I', 'L'): EV(ANNA, 0, TOWN, 0, FACTION, 40, 0); return osk_quest_story_jail(q, ANNA, FACTION, TOWN, 40);
    case OSK_FOURCC('A', 'S', 'S', 'U'): EV(ANNA, PLAYER, TOWN, 0, 0, 1, 0); return osk_quest_story_assault(q, ANNA, PLAYER, 1);
    case OSK_FOURCC('A', 'R', 'R', 'T'): EV(ANNA, PLAYER, TOWN, 0, 0, 5, 0); return osk_quest_story_arrest(q, ANNA, PLAYER, TOWN, 5);
    case OSK_FOURCC('T', 'R', 'E', 'S'): EV(ANNA, PLAYER, TOWN, 0, 0, 3, 0); return osk_quest_story_trespass(q, ANNA, PLAYER, TOWN, 3);
    case OSK_FOURCC('P', 'F', 'I', 'N'): EV(PLAYER, ANNA, 0, 0, FACTION, 40, 0); return osk_quest_story_pay_fine(q, PLAYER, ANNA, FACTION, 40);
    case OSK_FOURCC('B', 'R', 'I', 'B'): EV(ANNA, 0, 0, 0, 0, 0, 0); return osk_quest_story_bribe(q, ANNA, 30);
    case OSK_FOURCC('I', 'N', 'T', 'M'): EV(ANNA, 0, 0, 0, 0, 0, 0); return osk_quest_story_intimidate(q, ANNA);
    case OSK_FOURCC('F', 'L', 'A', 'T'): EV(ANNA, 0, 0, 0, 0, 0, 0); return osk_quest_story_flatter(q, ANNA);
    case OSK_FOURCC('P', 'R', 'F', 'V'): EV(ANNA, 0, 0, 0, 0, 0, 0); return osk_quest_story_player_favor(q, ANNA);
    case OSK_FOURCC('N', 'V', 'P', 'E'): EV(PLAYER, 0, 0, 0, SPELL, 0, 0); return osk_quest_story_voice_power(q, PLAYER, SPELL);
    case OSK_FOURCC('D', 'E', 'A', 'D'): EV(ANNA, BORIS, TOWN, 0, 0, 0, 0); return osk_quest_story_dead_body(q, ANNA, BORIS);
    case OSK_FOURCC('E', 'S', 'J', 'A'): EV(0, 0, TOWN, 0, FACTION, 0, 0); return osk_quest_story_escape_jail(q, TOWN, FACTION);
    case OSK_FOURCC('S', 'T', 'I', 'J'): EV(0, 0, TOWN, 0, FACTION, 40, 7); return osk_quest_story_served_time(q, TOWN, FACTION, 40, 7);
    case OSK_FOURCC('C', 'H', 'R', 'R'): EV(ANNA, PLAYER, 0, 0, 0, 0, 1); return osk_quest_story_relationship(q, ANNA, PLAYER, 0, 1);
    case OSK_FOURCC('L', 'O', 'C', 'K'): EV(PLAYER, CRATE, 0, 0, 0, 0, 0); return osk_quest_story_pick_lock(q, PLAYER, CRATE);
    case OSK_FOURCC('A', 'F', 'A', 'V'): EV(ANNA, 0, TOWN, 0, 0, 0, 0); return osk_quest_story_activate_actor(q, TOWN, ANNA);
    case OSK_FOURCC('A', 'H', 'E', 'L'): EV(ANNA, BORIS, TOWN, 0, 0, 0, 0); return osk_quest_story_hello(q, TOWN, ANNA, BORIS);
    case OSK_FOURCC('I', 'N', 'F', 'C'): EV(ANNA, 0, 0, 0, SPELL, 0, 0); return osk_quest_story_infection(q, ANNA, SPELL);
    case OSK_FOURCC('C', 'U', 'R', 'E'): EV(0, 0, 0, 0, SPELL, 0, 0); return osk_quest_story_cure(q, SPELL);
    case OSK_FOURCC('S', 'K', 'I', 'L'): EV(0, 0, 0, 0, 0, AV_SPEECH, 0); return osk_quest_story_skill_up(q, AV_SPEECH);
    case OSK_FOURCC('A', 'D', 'C', 'R'): EV(ANNA, PLAYER, 0, 0, FACTION, 40, 4); return osk_quest_story_crime_gold(q, ANNA, PLAYER, FACTION, 40, 4);
    case OSK_FOURCC('Q', 'S', 'T', 'R'): return osk_quest_start(q, Q_PLAIN) && osk_quest_is_running(q, Q_STORY + i); /* any quest that starts */
    default: CHECK(0); return 0;
    }
}
static void test_story(u32 slice_us) {
    CHECK(NEV == 31);
    for (u32 i = 0; i < NEV; i++) {
        memset(&G, 0, sizeof G);
        world_open(&W, 1, slice_us);
        s_nlog = 0;
        OskStoryEvent e;
        const u32 started = raise_event(i, &e);
        for (int k = 0; k < 20; k++) osk_quest_sys_update(W.qs, 0.033f, 0);
        if (started != 1 || !osk_quest_is_running(W.qs, Q_STORY + i)) { printf("%s did not start its quest (%u)\n", kEvents[i].type, (unsigned)started); CHECK(0); }
        /* OnInit, then the event with its members in the game's order */
        const char *a = kEvents[i].args;
        CHECK(s_nlog == 1 + strlen(a) && s_log[0].v.i == 777);
        for (u32 k = 0; a[k]; k++) {
            const OskScriptValue v = s_log[k + 1];
            const u32 want = a[k] == 'r' ? e.ref1 : a[k] == 'R' ? e.ref2 : a[k] == 'l' ? e.loc1 : a[k] == 'L' ? e.loc2 : a[k] == 'k' ? e.keyword : a[k] == 'v' ? (u32)e.value1 : (u32)e.value2;
            if (a[k] == 's' ? strcmp(s_text[k + 1], "Speechcraft") != 0 && strcmp(s_text[k + 1], "speechcraft") != 0 : v.v.u != want) {
                printf("%s argument %u: %x '%s', not %x\n", kEvents[i].event, (unsigned)k, (unsigned)v.v.u, s_text[k + 1], (unsigned)want);
                CHECK(0);
            }
        }
        if (e.type == FCC("SCPT")) {
            /* two quests before it had a required alias nobody fills: as if they had never been tried */
            OskQuestQ2Stats st;
            osk_quest_q2_stats(W.qs, &st);
            CHECK(st.starts_failed == 2 && st.story_quests_started == 1);
            for (u32 q = Q_FAIL; q <= Q_FAIL2; q++) {
                CHECK(!osk_quest_is_running(W.qs, q) && !osk_quest_get_stage(W.qs, q) && !osk_quest_is_completed(W.qs, q));
                CHECK(!osk_quest_alias_ref(W.qs, q, 0) && !osk_quest_alias_ref(W.qs, q, 1));
            }
            u32 touched[8];
            CHECK(osk_quest_list_touched(W.qs, touched, 8) == 1 && touched[0] == Q_STORY + i);
            CHECK(!osk_quest_start(W.qs, Q_FAIL) && !osk_quest_is_running(W.qs, Q_FAIL)); /* Quest.Start says so too */
        }
        CHECK(osk_quest_starts_pending(W.qs) == 0);
        world_close(&W);
    }
    /* nothing listens: nothing happens */
    world_open(&W, 0, slice_us);
    CHECK(!osk_quest_story_send(W.qs, FCC("NONE"), PLAYER, 0, 0, 0, 0, 0, 0));
    world_close(&W);
}

/* ---------------------------------------------------------------- 5: speech */
static void on_check(void *u, int kind, int passed, u32 speaker, u32 info) { (void)u, (void)speaker, (void)info; G.checks++, G.check_kind = kind, G.check_passed = passed; }
static void test_speech(void) {
    memset(&G, 0, sizeof G);
    G.level[0] = 20, G.level[1] = G.level[2] = 10, G.speech[0] = 40, G.speech[1] = G.speech[2] = 15;
    world_open(&W, 1, 0);
    /* bribe: fBribeScale (1 + morality * fBribeMoralityMult) (player level + level * 0.1 + (100 - speech difference) * 0.1) ^ 1.4 */
    const f32 base = 20.f + 10.f * 0.1f + (100.f - 25.f) * 0.1f;
    CHECK(osk_quest_bribe_cost(W.qs, ANNA) == (s32)(0.5f * powf(base, 1.4f)) && osk_quest_bribe_cost(W.qs, BORIS) == (s32)(0.5f * 4.f * powf(base, 1.4f)));
    CHECK(CALL0("actor", "getbribeamount", ANNA).v.i == osk_quest_bribe_cost(W.qs, ANNA));
    G.gold = osk_quest_bribe_cost(W.qs, ANNA) - 1;
    CHECK(is(654, 0, 0, ANNA, 0.f) && CALL0("actor", "getgoldamount", PLAYER).v.i == G.gold);
    G.gold++;
    CHECK(is(654 /* GetBribeSuccess */, 0, 0, ANNA, 1.f) && is(654, 0, 0, BORIS, 0.f));
    CALL("actor", "setbribed", ANNA, B(1));
    CHECK(CALL0("actor", "isbribed", ANNA).v.i == 1 && is(402 /* IsBribedbyPlayer */, 0, 0, ANNA, 1.f) && G.service == OSK_QSVC_BRIBED && G.amount == G.gold);
    osk_quest_wait(W.qs, 30.f);
    osk_quest_sys_update(W.qs, 0.1f, 0);
    CHECK(!CALL0("actor", "isbribed", ANNA).v.i); /* for a day */
    /* threat: level * confidence multiplier (1 average, 100 foolhardy) <= player level * (1 + speech difference / 100) ^ 1.5, times the perk */
    CHECK(is(655 /* GetIntimidateSuccess */, 0, 0, ANNA, 1.f) && is(655, 0, 0, BORIS, 0.f) && CALL0("actor", "willintimidatesucceed", ANNA).v.i == 1);
    G.level[1] = 28.f; /* 20 * 1.25 ^ 1.5 = 27.95 */
    CHECK(is(655, 0, 0, ANNA, 0.f));
    /* (with a perk that says more of it: test_perk_speech) */
    CALL("actor", "setintimidated", ANNA, B(1));
    CHECK(CALL0("actor", "isintimidated", ANNA).v.i == 1 && G.service == OSK_QSVC_INTIMIDATED);
    static const f32 need[5] = {10, 25, 50, 75, 100};
    for (int i = 0; i < 5; i++) CHECK(osk_quest_persuade_skill(W.qs, i) == need[i]);
    /* the conversation */
    CHECK(osk_quest_start(W.qs, Q_TALK));
    OskDialogueConfig dc;
    osk_dialogue_default_config(&dc);
    dc.use_audio = 0, dc.speech_check = on_check;
    CHECK(!osk_dialogue_init(W.qs, &dc));
    OskDialogueCheck k;
    CHECK(osk_dialogue_check(T_PERSUADE, I_YES, ANNA, &k) == OSK_QSPEECH_PERSUADE && k.passes && k.need == 25);
    CHECK(osk_dialogue_check(T_PERSUADE, I_NO, ANNA, &k) == OSK_QSPEECH_PERSUADE && !k.passes && k.need == 25);
    CHECK(osk_dialogue_check(T_BRIBE, I_BRIBE, ANNA, &k) == OSK_QSPEECH_BRIBE && k.need == osk_quest_bribe_cost(W.qs, ANNA));
    CHECK(osk_dialogue_check(T_THREAT, I_THREAT, ANNA, &k) == OSK_QSPEECH_INTIMIDATE && osk_dialogue_check(T_BRAWL, I_BRAWL, ANNA, &k) == OSK_QSPEECH_BRAWL);
    CHECK(osk_dialogue_check(T_PLAIN, I_PLAIN, ANNA, &k) == OSK_QSPEECH_NONE);
    static const int emo[2][2] = {{6, 80}, {1, 100}};
    const OskDialogueInput none = {0, 0, 0, 0, 0};
    for (int fails = 0; fails < 2; fails++) {
        int t = -2, v = -2;
        G.speech[0] = fails ? 24.f : 40.f, G.checks = 0;
        CHECK(!osk_dialogue_emotion(ANNA, &t, &v) && osk_dialogue_begin(ANNA));
        const OskDialogueView *w = osk_dialogue_view();
        CHECK(w->speaking && w->info == I_HELLO && w->emotion == 5 && w->emotion_value == 50); /* happy */
        CHECK(osk_dialogue_emotion(ANNA, &t, &v) && t == 5 && v == 50 && !osk_dialogue_emotion(BORIS, &t, &v));
        CHECK(is(434 /* GetDialogueEmotion */, 0, 0, ANNA, 5.f) && is(435 /* GetDialogueEmotionValue */, 0, 0, ANNA, 50.f));
        for (int i = 0; i < 400 && osk_dialogue_view()->speaking; i++) osk_dialogue_update(0.05f, &none);
        w = osk_dialogue_view();
        CHECK(!w->speaking && w->emotion == -1 && w->nchoices == 5 && !osk_dialogue_emotion(ANNA, &t, &v));
        u32 at = 99;
        for (u32 i = 0; i < w->nchoices; i++) if (w->choice_topic[i] == T_PERSUADE) at = i;
        CHECK(at != 99 && w->choice_check[at].kind == OSK_QSPEECH_PERSUADE && w->choice_check[at].passes == !fails);
        CHECK(osk_dialogue_choose(at));
        w = osk_dialogue_view();
        CHECK(w->info == (fails ? (u32)I_NO : (u32)I_YES) && w->emotion == emo[fails][0] && w->emotion_value == emo[fails][1]);
        CHECK(G.checks == 1 && G.check_kind == OSK_QSPEECH_PERSUADE && G.check_passed == !fails);
        osk_dialogue_end();
        CHECK(!osk_dialogue_emotion(ANNA, &t, &v));
    }
    OskDialogueStats ds;
    osk_dialogue_stats(&ds);
    CHECK(ds.checks == 2 && ds.checks_passed == 1);
    osk_dialogue_shutdown();
    world_close(&W);
}

/* ---------------------------------------------------------------- 6: a small town, for the natives and the conditions
 * A second set of records: people who differ (a guard, a child, a wolf, a horse), doors, a chair, locations inside one
 * another, factions, a quest with stages, objectives, aliases and a scene. Expectations are written down as the game
 * answers them; a miss is printed and counted, so that one run shows all of them. */
enum {
    GUARD = 0x202, CHILD = 0x203, HORSE_R = 0x204, WOLF = 0x205, DOOR_R = 0x211, CHAIR = 0x212, GEM = 0x213, DOOR_O = 0x214, EXT = 0x215, SWORD_R = 0x216, CHEST = 0x217, DRAGON = 0x218, PK_A = 0x1500,
    NPC_GUARD = 0x302, NPC_CHILD = 0x303, NPC_HORSE = 0x304, NPC_WOLF = 0x305, NPC_DRAGON = 0x306, B_DOOR = 0x311, B_CHAIR = 0x312, B_GEM = 0x313, B_STAT = 0x314, B_CHEST = 0x315,
    HOLD = 0x401, DEEP = 0x402, FAR = 0x403, FAC_FOE = 0x411, FAC_PAL = 0x412, FAC_KIDS = 0x413, CELL2 = 0x441, WORLD = 0x3C, LISTF = 0x423, LIST_LOC = 0x424, LIST_W = 0x425,
    KW_TOWN = 0x510, KW_LINK = 0x511, KW_NPC = 0x512, RT_BOSS = 0x513, RT_CHEST = 0x514, KW_METAL = 0x515, KW_FIRE = 0x516,
    HELM = 0x520, POISON = 0x521, SPELL_B = 0x523, PERKF = 0x524, SHOUT = 0x525, WORD = 0x526, PLAGUE = 0x527, IDLE_A = 0x528, MGEF_H = 0x529, SHIELD = 0x52A, GREATSWORD = 0x52B,
    RACE_MAN = 0x13746, RACE_WOLF = 0x1320A, RACE_CHILD = 0x2C659, CLASS_B = 0x431, GLOB_A = 0x540, GLOB_C = 0x541, EQ_RIGHT = 0x13F42,
    PC_FACTION = 0xDB1, Q_LIFE = 0x1300, Q_OTHER = 0x1301, SCENE_A = 0x1400, FAC_GUARD = 0x86EEE
};
typedef struct Lists { u32 w[1024], n; } Lists;
static OskRecList put_list(Lists *l, u32 width, const void *data, u32 count) { /* `first` counts entries of this width */
    l->n = (l->n + width - 1) / width * width;
    CHECK(l->n + width * count <= 1024);
    const OskRecList r = {l->n / width, count};
    memcpy(l->w + l->n, data, width * count * 4u);
    l->n += width * count;
    return r;
}
static u32 s_miss, s_var[4];
#define EXPECT(c) do { if (!(c)) { printf("  miss %s:%d %s\n", __FILE__, __LINE__, #c); s_miss++; } } while (0)
static OskQuestTables s_first; /* the tables of the tests above */
static OskRecCond *s_first_cond;
static Lists s_fl; /* what form_list reads */
static OskRecWeap s_weap[2];
static OskRecArmo s_armo[2];
static OskRecSpel s_spel[3];
static OskRecMgef s_mgef[2];
static OskRecAlch s_alch;
static struct { OskQuestSpellFx h; OskQuestSpellRow r[3]; u32 fx[3]; } s_sfx;
static struct { OskQuestFormKw h; u32 r[3 * 2], kw[2]; } s_fkw;
static int t_form_row(void *u, u32 fourcc, u32 form, void *row, u32 cap) {
    (void)u;
    const void *r = NULL;
    u32 n = 0;
    if (fourcc == FCC("WEAP") && (form == SWORD || form == GREATSWORD)) r = &s_weap[form == GREATSWORD], n = sizeof s_weap[0];
    if (fourcc == FCC("ARMO") && (form == HELM || form == SHIELD)) r = &s_armo[form == SHIELD], n = sizeof s_armo[0];
    if (fourcc == FCC("SPEL") && (form == SPELL || form == SPELL_B || form == PLAGUE)) r = &s_spel[form == SPELL ? 0 : form == SPELL_B ? 1 : 2], n = sizeof s_spel[0];
    if (fourcc == FCC("MGEF") && (form == EFFECT || form == MGEF_H)) r = &s_mgef[form == MGEF_H], n = sizeof s_mgef[0];
    if (fourcc == FCC("ALCH") && form == POISON) r = &s_alch, n = sizeof s_alch;
    if (!r) return 0;
    memcpy(row, r, n < cap ? n : cap);
    return 1;
}
static u32 t_form_list(void *u, u32 fourcc, OskRecList l, u32 width, u32 *out, u32 cap) {
    (void)u, (void)fourcc;
    const u32 n = l.count < cap / 1u ? l.count : cap;
    memcpy(out, s_fl.w + l.first * width, n * width * 4u);
    return n;
}
static u32 s_worn[2]; /* Anna's helmet, the guard's shield */
static u32 s_weather;
static f32 s_real_hours;
static f32 as_form(u32 v) { f32 f; memcpy(&f, &v, 4); return f; }
static struct { int what; u32 ref, a; f32 v; } s_tell; /* one more question with an answer */
static int t_query(void *u, int what, u32 ref, u32 a, u32 b, const char *s, f32 *v) { /* nothing about encounter levels: the engine's own formula answers */
    (void)u, (void)b, (void)s;
    if (what == s_tell.what && what && ref == s_tell.ref && a == s_tell.a) { *v = s_tell.v; return 1; }
    if (what == OSK_QASK_WORN_IN_SLOT) { *v = as_form(ref == ANNA && a == 30 ? s_worn[0] : ref == GUARD && a == 39 ? s_worn[1] : 0); return 1; }
    if (what == OSK_QASK_WEATHER) { *v = as_form(s_weather); return 1; }
    if (what == OSK_QASK_WEATHER_TRANSITION) { *v = 0.25f; return 1; }
    if (what == OSK_QASK_REAL_HOURS) { *v = s_real_hours; return 1; }
    if (what == OSK_QASK_GRABBED_REF) { *v = as_form(GEM); return 1; }
    if (what == OSK_QASK_ITEM_HEALTH && ref == SWORD_R) { *v = 1.2f; return 1; }
    if (what == OSK_QASK_IN_KILL_MOVE) { *v = ref == WOLF; return 1; }
    return 0;
}
static s32 t_weather_class(void *u, u32 w) { (void)u; return w == WEATHER ? 1 : w == WEATHER + 0x1000 ? 2 : -1; }
static u32 t_find_weather(void *u, s32 k) { (void)u; return k == 1 ? (u32)WEATHER : 0; }
static void add_ref(OskRecRefLoc *r, u32 base, f32 x, f32 y, f32 z, u32 cell, u32 world, u32 loc, u32 flags) {
    memset(r, 0, sizeof *r);
    r->base = base, r->pos[0] = x, r->pos[1] = y, r->pos[2] = z, r->cell = cell, r->world = world, r->location = loc, r->scale = 1.f, r->flags = OSK_REFL_PERSISTENT | flags;
}
static void make_town(void) {
    s_first = s_t, s_first_cond = s_cond;
    memset(&s_t, 0, sizeof s_t);
    Lists l;
    memset(&l, 0, sizeof l), memset(&s_fl, 0, sizeof s_fl);
    enum { NR = 16 };
    static const u32 rk[NR] = {PLAYER, ANNA, BORIS, GUARD, CHILD, HORSE_R, WOLF, CRATE, DOOR_R, CHAIR, GEM, DOOR_O, EXT, SWORD_R, CHEST, DRAGON};
    OskRecRefLoc r[NR];
    add_ref(&r[0], NPC_PLAYER, 0, 0, 0, CELL, 0, TOWN, OSK_REFL_ACTOR);
    add_ref(&r[1], NPC_ANNA, 100, 0, 0, CELL, 0, TOWN, OSK_REFL_ACTOR);
    add_ref(&r[2], NPC_BORIS, 200, 0, 0, CELL, 0, TOWN, OSK_REFL_ACTOR);
    add_ref(&r[3], NPC_GUARD, 300, 0, 64, CELL, 0, TOWN, OSK_REFL_ACTOR);
    add_ref(&r[4], NPC_CHILD, 10, 0, 0, CELL2, 0, DEEP, OSK_REFL_ACTOR);
    add_ref(&r[5], NPC_HORSE, 400, 0, 0, CELL, 0, TOWN, OSK_REFL_ACTOR);
    add_ref(&r[6], NPC_WOLF, 500, 0, 0, CELL, 0, TOWN, OSK_REFL_ACTOR);
    add_ref(&r[7], BASE_CRATE, 300, 0, 0, CELL, 0, TOWN, 0);
    add_ref(&r[8], B_DOOR, 0, 100, 0, CELL, 0, TOWN, 0);
    add_ref(&r[9], B_CHAIR, 0, 200, 50, CELL, 0, TOWN, 0);
    add_ref(&r[10], B_GEM, 0, 300, 0, CELL, 0, TOWN, OSK_REFL_INITIALLY_DISABLED);
    add_ref(&r[11], B_DOOR, 0, 400, 0, CELL, 0, TOWN, 0);
    add_ref(&r[12], B_STAT, 5000, 5000, 100, 0, WORLD, FAR, 0);
    add_ref(&r[13], SWORD, 0, 500, 0, CELL, 0, TOWN, 0);
    add_ref(&r[14], B_CHEST, 0, 600, 0, CELL, 0, TOWN, 0);
    add_ref(&r[15], NPC_DRAGON, 3000, 3000, 0, CELL, 0, TOWN, OSK_REFL_ACTOR);
    r[1].rot[0] = 0.1f, r[1].rot[1] = 0.2f, r[1].rot[2] = 1.5707963f;
    const u32 link[] = {0, CRATE, KW_LINK, BORIS}, chain[] = {0, CHAIR};
    r[1].linked = put_list(&l, 2, link, 2), r[7].linked = put_list(&l, 2, chain, 1);
    s_t.refl = table("REFL", sizeof r[0], NR, rk, r, l.w, l.n);
    /* people */
    static const u32 nk[] = {NPC_PLAYER, NPC_ANNA, NPC_BORIS, NPC_GUARD, NPC_CHILD, NPC_HORSE, NPC_WOLF, NPC_DRAGON};
    static const char *const nn[] = {"Prisoner", "Anna", "Boris", "Guard", "Child", "Horse", "Wolf", "Dragon"};
    OskRecNpc np[8];
    memset(np, 0, sizeof np), memset(&l, 0, sizeof l);
    for (u32 i = 0; i < 8; i++) {
        np[i].name = pool_add(&s_strp, nn[i]), np[i].level = (s16)(i ? 5 * i : 1), np[i].klass = i == 2 ? CLASS_B : CLASS_A, np[i].race = RACE_MAN;
        np[i].ai[1] = 2, np[i].voice = VOICE_A, np[i].health = 100, np[i].magicka = 50, np[i].stamina = 80;
        np[i].health_offset = 50, np[i].stamina_offset = 30;
    }
    np[1].acbs_flags = 1 | 0x20 | 2, np[2].acbs_flags = 0x800, np[2].voice = VOICE_B, np[4].race = RACE_CHILD, np[5].race = np[6].race = RACE_WOLF;
    np[1].crime_faction = np[3].crime_faction = FACTION;
    const u32 f1[] = {FACTION, 2, FAC_KIDS, 1}, f2[] = {FACTION, 0}, f3[] = {FAC_GUARD, 0, FAC_PAL, 0}, f6[] = {FAC_FOE, 0}, f0[] = {PC_FACTION, 0};
    np[0].factions = put_list(&l, 2, f0, 1), np[1].factions = put_list(&l, 2, f1, 2), np[2].factions = put_list(&l, 2, f2, 1), np[3].factions = put_list(&l, 2, f3, 2), np[6].factions = put_list(&l, 2, f6, 1);
    const u32 kw[] = {KW_NPC}, undead[] = {0x13796}, dragon[] = {0x35D59}, sp[] = {SPELL};
    np[1].keywords = put_list(&l, 1, kw, 1), np[6].keywords = put_list(&l, 1, undead, 1), np[7].keywords = put_list(&l, 1, dragon, 1), np[1].spells = put_list(&l, 1, sp, 1);
    s_t.npc = table("NPC_", sizeof np[0], 8, nk, np, l.w, l.n);
    static const u32 ck[] = {RACE_WOLF, RACE_MAN, RACE_CHILD};
    OskRecRace rc[3];
    memset(rc, 0, sizeof rc);
    for (u32 i = 0; i < 3; i++) rc[i].start_health = 50.f, rc[i].start_magicka = 50.f, rc[i].start_stamina = 50.f;
    rc[1].flags = 1, rc[2].flags = 4; /* playable; child */
    s_t.race = table("RACE", sizeof rc[0], 3, ck, rc, NULL, 0);
    /* what every form is */
    static const struct { u32 k; const char *t; } fd[] = {{NPC_PLAYER, "NPC_"}, {0xF, "MISC"}, {NPC_ANNA, "NPC_"}, {NPC_BORIS, "NPC_"}, {NPC_GUARD, "NPC_"}, {NPC_CHILD, "NPC_"}, {NPC_HORSE, "NPC_"}, {NPC_WOLF, "NPC_"}, {NPC_DRAGON, "NPC_"},
        {BASE_CRATE, "ACTI"}, {B_DOOR, "DOOR"}, {B_CHAIR, "FURN"}, {B_GEM, "MISC"}, {B_STAT, "STAT"}, {B_CHEST, "CONT"}, {TOWN, "LCTN"}, {HOLD, "LCTN"}, {DEEP, "LCTN"}, {FAR, "LCTN"},
        {FACTION, "FACT"}, {FAC_FOE, "FACT"}, {FAC_PAL, "FACT"}, {FAC_KIDS, "FACT"}, {VOICE_A, "VTYP"}, {VOICE_B, "VTYP"}, {VOICES, "FLST"}, {LISTF, "FLST"}, {LIST_LOC, "FLST"}, {LIST_W, "FLST"},
        {EFFECT, "MGEF"}, {SWORD, "WEAP"}, {SPELL, "SPEL"}, {HELM, "ARMO"}, {POISON, "ALCH"}, {SPELL_B, "SPEL"}, {PERKF, "PERK"}, {SHOUT, "SHOU"}, {WORD, "WOOP"}, {PLAGUE, "SPEL"}, {MGEF_H, "MGEF"},
        {SHIELD, "ARMO"}, {GREATSWORD, "WEAP"}, {FAC_GUARD, "FACT"}, {0x02001234, "MISC"}};
    u32 fk[OSK_ARRAY_COUNT(fd)], ft[OSK_ARRAY_COUNT(fd)];
    for (u32 i = 0; i < OSK_ARRAY_COUNT(fd); i++) fk[i] = fd[i].k, ft[i] = FCC(fd[i].t);
    s_t.fdir = table("FDIR", 4, OSK_ARRAY_COUNT(fd), fk, ft, NULL, 0);
    memset(&l, 0, sizeof l);
    static const u32 flk[] = {VOICES, LISTF, LIST_LOC, LIST_W};
    OskRecFlst fl[4];
    const u32 v0[] = {VOICE_B}, v1[] = {NPC_ANNA, CRATE, BASE_CRATE}, v2[] = {DEEP, TOWN}, v3[] = {SWORD};
    fl[0].forms = put_list(&l, 1, v0, 1), fl[1].forms = put_list(&l, 1, v1, 3), fl[2].forms = put_list(&l, 1, v2, 2), fl[3].forms = put_list(&l, 1, v3, 1);
    s_t.flst = table("FLST", sizeof fl[0], 4, flk, fl, l.w, l.n);
    /* TOWN and DEEP lie in HOLD; FAR is by itself */
    memset(&l, 0, sizeof l);
    static const u32 lk[] = {TOWN, HOLD, DEEP, FAR};
    OskRecLctn lc[4];
    memset(lc, 0, sizeof lc);
    const u32 lw[] = {KW_TOWN}, hw[] = {KW_LINK}, tr[] = {RT_BOSS, BORIS, RT_BOSS, GUARD, RT_CHEST, CRATE};
    lc[0].parent = lc[2].parent = HOLD, lc[0].marker = CRATE, lc[3].marker = EXT;
    lc[0].keywords = put_list(&l, 1, lw, 1), lc[1].keywords = put_list(&l, 1, hw, 1), lc[0].refs = put_list(&l, 2, tr, 3);
    s_t.lctn = table("LCTN", sizeof lc[0], 4, lk, lc, l.w, l.n);
    /* FACTION hates FAC_FOE and is allied with FAC_PAL */
    memset(&l, 0, sizeof l);
    static const u32 fak[] = {FACTION, FAC_FOE, FAC_PAL, FAC_KIDS, FAC_GUARD};
    OskRecFact fa[5];
    memset(fa, 0, sizeof fa);
    const u32 rel[] = {FAC_FOE, 0, 1, FAC_PAL, 0, 2}, rel2[] = {FACTION, 0, 1, PC_FACTION, 0, 1};
    fa[0].relations = put_list(&l, 3, rel, 2), fa[1].relations = put_list(&l, 3, rel2, 2), fa[0].jail_marker = CHAIR;
    s_t.fact = table("FACT", sizeof fa[0], 5, fak, fa, l.w, l.n);
    static const u32 gk[] = {GLOB_A, GLOB_C};
    OskRecGlob g[2] = {{3.5f, 'f', 0, 0}, {7.f, 's', OSK_GLOB_F_CONSTANT, 0}};
    s_t.glob = table("GLOB", sizeof g[0], 2, gk, g, NULL, 0);
    static const u32 dk[] = {B_DOOR}, dok[] = {DOOR_O};
    OskRecDoorAnim da;
    memset(&da, 0, sizeof da), da.open_s = 1.f, da.close_s = 2.f;
    const u32 one = 1;
    s_t.dran = table("DRAN", sizeof da, 1, dk, &da, NULL, 0), s_t.drop = table("DROP", 4, 1, dok, &one, NULL, 0);
    static const u32 brk[] = {BASE_CRATE, B_CHEST}; /* 100 points; stage 1 at half, stage 2 broken; an ore vein's: half gone, by no blow */
    OskRecDest dst[2], ds;
    memset(&ds, 0, sizeof ds);
    dst[1] = ds, dst[1].health = 100, dst[1].n = 1, dst[1].stage[0].pct = 50, dst[1].stage[0].flags = OSK_DESTF_CAP | OSK_DESTF_NO_EXTERNAL;
    ds.health = 100, ds.n = 3, ds.stage[0].pct = 100, ds.stage[1].pct = 50, ds.stage[1].index = 1, ds.stage[2].pct = 0, ds.stage[2].index = 2, ds.stage[2].flags = OSK_DESTF_DESTROY;
    dst[0] = ds;
    s_t.dest = table("DEST", sizeof ds, 2, brk, dst, NULL, 0);
    /* the quest, its scene */
    memset(&l, 0, sizeof l);
    static const u32 qk[] = {Q_LIFE, Q_OTHER};
    OskRecQust q[2];
    OskRecQcnd qc[2];
    OskRecQuestAlias al[7];
    memset(q, 0, sizeof q), memset(qc, 0, sizeof qc), memset(al, 0, sizeof al);
    const OskRecQuestStage st[] = {{10, 0, 0, 0}, {20, 0, 0, 0}, {30, 0, 0, 1}};
    const OskRecQuestLog lg[] = {{30, OSK_QLOG_F_COMPLETE_QUEST, 0, 0}};
    OskRecQuestObjective ob[3];
    memset(ob, 0, sizeof ob);
    for (u32 i = 0; i < 3; i++) ob[i].index = 10 * (i + 1), ob[i].text = pool_add(&s_strp, "Do it");
    for (u32 i = 0; i < 7; i++) al[i].id = i, al[i].alias_ref = -1, al[i].fill = OSK_QFILL_FORCED_REF;
    al[0].forced = al[0].resolved = ANNA, al[1].kind = OSK_QALIAS_LOC, al[1].fill = OSK_QFILL_SPECIFIC_LOC, al[1].forced = al[1].resolved = TOWN;
    al[2].flags = OSK_QALIAS_F_OPTIONAL, al[3].forced = al[3].resolved = CHILD, al[4].forced = al[4].resolved = BORIS, al[5].forced = al[5].resolved = HORSE_R, al[6].forced = al[6].resolved = DRAGON;
    q[0].name = pool_add(&s_strp, "A Life"), q[0].type = 6, q[0].priority = 40;
    q[0].aliases = put_list(&l, 16, al, 7), q[0].stages = put_list(&l, 4, st, 3), q[0].logs = put_list(&l, 4, lg, 1), q[0].objectives = put_list(&l, 8, ob, 3);
    const u32 qg[] = {GLOB_A};
    q[0].globals = put_list(&l, 1, qg, 1);
    s_t.qust = table("QUST", sizeof q[0], 2, qk, q, l.w, l.n);
    s_t.qcnd = table("QCND", sizeof qc[0], 2, qk, qc, NULL, 0);
    memset(&l, 0, sizeof l);
    static const u32 sk[] = {SCENE_A};
    OskRecScen sc;
    memset(&sc, 0, sizeof sc);
    const u32 who2[] = {0, 0};
    OskRecScenePhase ph[2];
    OskRecSceneAction ac[2];
    memset(ph, 0, sizeof ph), memset(ac, 0, sizeof ac);
    for (u32 i = 0; i < 2; i++) ac[i].type = OSK_SCEN_ACT_TIMER, ac[i].timer = 2.f, ac[i].start_phase = ac[i].end_phase = i, ac[i].index = i + 1;
    sc.quest = Q_LIFE, sc.actors = put_list(&l, 2, who2, 1), sc.phases = put_list(&l, 6, ph, 2), sc.actions = put_list(&l, 8, ac, 2);
    s_t.scen = table("SCEN", sizeof sc, 1, sk, &sc, l.w, l.n);
    OskRecCond c[4];
    memset(c, 0, sizeof c);
    s_t.cndp = table("CNDP", sizeof c[0], 4, NULL, c, NULL, 0);
    s_cond = (OskRecCond *)(void *)((u8 *)(size_t)s_t.cndp + ((const OskRecTableHeader *)s_t.cndp)->rows_offset);
    s_t.strp = table("STRP", 1, s_strp.n, NULL, s_strp.b, NULL, 0);
    s_var[0] = pool_add(&s_strd, "Speed"), s_var[1] = pool_add(&s_strd, "iPose"), s_var[2] = pool_add(&s_strd, "bNothing"), s_var[3] = pool_add(&s_strd, "::isOpen_var"); /* CIS2 */
    s_t.strd = table("STRD", 1, s_strd.n, NULL, s_strd.b, NULL, 0);
    /* items and magic */
    memset(s_weap, 0, sizeof s_weap), memset(s_armo, 0, sizeof s_armo), memset(s_spel, 0, sizeof s_spel), memset(s_mgef, 0, sizeof s_mgef), memset(&s_alch, 0, sizeof s_alch);
    const u32 metal[] = {KW_METAL}, fire[] = {KW_FIRE}, e0[] = {EFFECT, 0, 0, 0}, e1[] = {MGEF_H, 0, 0, 0};
    s_weap[0].item.value = 45, s_weap[0].item.keywords = put_list(&s_fl, 1, metal, 1), s_weap[0].skill = 6, s_weap[0].anim_type = 1, s_weap[0].equip_type = EQ_RIGHT, s_weap[0].enchantment = 0x600;
    s_weap[1].item.value = 90, s_weap[1].skill = 7, s_weap[1].anim_type = 5;
    s_armo[0].item.value = 60, s_armo[0].item.keywords = s_weap[0].item.keywords, s_armo[0].biped_flags = 1, s_armo[1].item.value = 30, s_armo[1].biped_flags = 1u << 9;
    s_spel[0].effects = put_list(&s_fl, 4, e0, 1), s_spel[0].cast_type = 1, s_spel[0].half_cost_perk = PERKF, s_spel[0].delivery = 0;
    s_spel[1].effects = put_list(&s_fl, 4, e1, 1), s_spel[1].cast_type = 2, s_spel[1].delivery = 3, s_spel[2].type = OSK_SPEL_DISEASE;
    s_mgef[0].skill = 22, s_mgef[1].skill = 20, s_mgef[1].flags = OSK_MGEF_F_HOSTILE, s_mgef[1].keywords = put_list(&s_fl, 1, fire, 1);
    s_alch.flags = 0x20000, s_alch.effects = s_spel[1].effects, s_alch.item.value = 12;
    memset(&s_sfx, 0, sizeof s_sfx), memset(&s_fkw, 0, sizeof s_fkw);
    s_sfx.h.count = 3, s_sfx.h.fx_count = 3;
    const OskQuestSpellRow rows[3] = {{SPELL, 0, 1, 0, 0, 0, 0, 0}, {SPELL_B, 1, 1, 0, 3, OSK_QSPELL_HITS, 0, 0}, {PLAGUE, 2, 1, OSK_SPEL_DISEASE, 0, 0, 0, 0}};
    memcpy(s_sfx.r, rows, sizeof rows), s_sfx.fx[0] = EFFECT, s_sfx.fx[1] = MGEF_H, s_sfx.fx[2] = EFFECT;
    s_fkw.h.count = 2, s_fkw.h.kw_count = 2, s_fkw.r[0] = SPELL_B, s_fkw.r[1] = 0, s_fkw.r[2] = 1, s_fkw.r[3] = MGEF_H, s_fkw.r[4] = 1, s_fkw.r[5] = 1, s_fkw.kw[0] = s_fkw.kw[1] = KW_FIRE;
    s_t.sfx = &s_sfx, s_t.fkw = &s_fkw;
}
static struct { int weather[3], imod[6], music[2], visual, sound, shake, fade, marker, moved, box, note, stages, spell, driven, camera; u32 a, b; f32 f; } H; /* what the hooks heard */
static void h_weather(void *u, u32 w, int mode) { (void)u; H.weather[mode]++, H.a = w; }
static void h_imod(void *u, int op, u32 m, u32 o, f32 v) { (void)u; H.imod[op]++, H.a = m, H.b = o, H.f = v; }
static void h_music(void *u, u32 m, int add) { (void)u; H.music[add]++, H.a = m; }
static void h_visual(void *u, u32 e, u32 ref, f32 s) { (void)u; H.visual++, H.a = e, H.b = ref, H.f = s; }
static void h_shake(void *u, f32 k, f32 s) { (void)u, (void)s; H.shake++, H.f = k; }
static void h_fade(void *u, int out, f32 w, f32 s) { (void)u, (void)w; H.fade += out ? 1 : 10, H.f = s; }
static void h_marker(void *u, u32 ref, int travel) { (void)u; H.marker++, H.a = ref, H.b = (u32)travel; }
static void h_moved(void *u, const f32 p[3], f32 r, u32 w, u32 c) { (void)u, (void)r, (void)w; H.moved++, H.f = p[1], H.a = c; }
static void h_text(void *u, u32 form, const char *t, int kind) { (void)u, (void)form, (void)t; if (kind == 2) H.box++; else H.note++; }
static void h_stage(void *u, u32 q, u32 s) { (void)u; H.stages++, H.a = q, H.b = s; }
static void h_spell(void *u, u32 sp, int add) { (void)u; H.spell += add ? 1 : 10, H.a = sp; }
static void h_controls(void *u, u32 off, int driven, int camera) { (void)u, (void)off; H.driven = driven, H.camera = camera; }
static s32 t_sound(void *u, u32 form, u32 ref) { (void)u; H.sound++, H.a = form, H.b = ref; return 31; }
static void t_sound_stop(void *u, s32 i) { (void)u; H.sound += 10, H.a = (u32)i; }
static int t_skill(void *u, int av, int op, f32 n) { (void)u; H.a = (u32)av, H.b = (u32)op, H.f = n; return 1; }
static struct { int look[4], menu[4], races, help, show[8], lines, outfit, motion; u32 ref, form; f32 v; char s[32]; int n; } P; /* and more of them */
static const void *s_town_bind; /* the scripts of the town's forms */
static void p_look(void *u, u32 a, u32 t, int mode) { (void)u; P.look[mode]++, P.ref = a, P.form = t; }
static void p_menu(void *u, int menu, u32 a) { (void)u; P.menu[menu]++, P.ref = a; }
static void p_race(void *u) { (void)u; P.races++; }
static void p_help(void *u, u32 form, const char *ev, f32 d, f32 i, int most) { (void)u, (void)i; P.help++, P.form = form, P.v = d, P.n = most, snprintf(P.s, sizeof P.s, "%s", ev); }
static void p_shows(void *u, int what, f32 v, const char *n) { (void)u; P.show[what]++, P.v = v, snprintf(P.s, sizeof P.s, "%s", n); }
static f32 p_line(void *u, u32 who, u32 topic, u32 info) { (void)u, (void)info; P.lines++, P.ref = who, P.form = topic; return 3.f; }
static void p_outfit(void *u, u32 a, u32 o, int sleep) { (void)u; P.outfit++, P.ref = a, P.form = o, P.n = sleep; }
static void p_motion(void *u, u32 ref, s32 m) { (void)u; P.motion++, P.ref = ref, P.n = m; }
static void town_open(void) { /* the town and its game: what people wear, the weather, forms */
    memset(&G, 0, sizeof G), memset(&H, 0, sizeof H), memset(&P, 0, sizeof P), memset(&s_tell, 0, sizeof s_tell);
    s_worn[0] = HELM, s_worn[1] = SHIELD, s_weather = WEATHER, s_real_hours = 12.5f;
    G.level[0] = 20, G.level[1] = 5, G.level[2] = 10, G.speech[0] = 40, G.speech[1] = G.speech[2] = 15;
    W.vm = make_vm(0);
    OskQuestConfig cfg;
    osk_quest_default_config(&cfg);
    cfg.vm = W.vm, cfg.tables = s_t, cfg.assume_loaded = 0, cfg.instant_scenes = 0, cfg.bindings = s_town_bind;
    OskQuestHooks *h = &cfg.hooks;
    h->weather = h_weather, h->imagespace = h_imod, h->music = h_music, h->visual = h_visual, h->camera_shake = h_shake, h->fade = h_fade, h->map_marker = h_marker;
    h->player_moved = h_moved, h->message = h_text, h->stage = h_stage, h->player_spell = h_spell, h->player_controls = h_controls;
    h->actor_menu = p_menu, h->race_menu = p_race, h->help = p_help, h->show = p_shows, h->scene_line = p_line;
    cfg.mem_size = osk_quest_sys_mem_size(&cfg);
    cfg.mem = W.mem = malloc(cfg.mem_size);
    W.qs = osk_quest_sys_create(&cfg);
    CHECK(W.qs);
    OskQuestAvFns av;
    OskQuestWorldFns wf;
    OskQuestCallbacks cb;
    memset(&av, 0, sizeof av), memset(&wf, 0, sizeof wf), memset(&cb, 0, sizeof cb);
    av.get = av_get, av.level = av_level, av.skill = t_skill;
    wf.sound_play = t_sound, wf.sound_stop = t_sound_stop, wf.look_at = p_look, wf.set_outfit = p_outfit, wf.set_motion_type = p_motion;
    cb.action = cb_action, cb.query = t_query, cb.weather_class = t_weather_class, cb.find_weather = t_find_weather, cb.form_row = t_form_row, cb.form_list = t_form_list, cb.relationship = cb_rel;
    osk_quest_sys_set_av_fns(W.qs, &av), osk_quest_sys_set_world_fns(W.qs, &wf), osk_quest_sys_set_callbacks(W.qs, &cb);
    const f32 pos[3] = {0, 0, 0};
    osk_quest_sys_set_player(W.qs, pos, 0, CELL);
    osk_quest_sys_set_player_location(W.qs, TOWN);
}
#define N(cls, fn, self, ...) CALL(cls, fn, self, __VA_ARGS__)
#define Nb(cls, fn, self, ...) (CALL(cls, fn, self, __VA_ARGS__).v.i != 0)
#define N0b(cls, fn, self) (CALL0(cls, fn, self).v.i != 0)
#define N0i(cls, fn, self) CALL0(cls, fn, self).v.i
#define N0u(cls, fn, self) CALL0(cls, fn, self).v.u
#define N0f(cls, fn, self) CALL0(cls, fn, self).v.f
static void tick(f32 s) { for (f32 t = 0.f; t < s; t += 0.05f) osk_quest_sys_update(W.qs, 0.05f, 0); }
static void town_forms_quests(void) {
    town_open();
    EXPECT(N0i("form", "getformid", SWORD) == SWORD && N0i("form", "getgoldvalue", SWORD) == 45 && N0i("form", "getgoldvalue", HELM) == 60 && N0i("form", "getgoldvalue", NPC_ANNA) == 0);
    EXPECT(Nb("form", "haskeyword", SWORD, O(KW_METAL)) && !Nb("form", "haskeyword", SWORD, O(KW_FIRE)) && Nb("form", "haskeyword", ANNA, O(KW_NPC)) && !Nb("form", "haskeyword", BORIS, O(KW_NPC)));
    EXPECT(!N0b("form", "playerknows", WORD) && !Nb("game", "iswordunlocked", 0, O(WORD)));
    N("game", "teachword", 0, O(WORD));
    EXPECT(N0b("form", "playerknows", WORD) && !Nb("game", "iswordunlocked", 0, O(WORD)));
    N("game", "unlockword", 0, O(WORD));
    EXPECT(Nb("game", "iswordunlocked", 0, O(WORD)));
    /* stages */
    EXPECT(N0b("quest", "isstopped", Q_LIFE) && N0b("quest", "start", Q_LIFE) && !N0b("quest", "isstopped", Q_LIFE) && N0i("quest", "getcurrentstageid", Q_LIFE) == 0);
    EXPECT(Nb("quest", "setcurrentstageid", Q_LIFE, I(20)) && N0i("quest", "getcurrentstageid", Q_LIFE) == 20 && H.stages == 1 && H.b == 20);
    EXPECT(Nb("quest", "isstagedone", Q_LIFE, I(20)) && !Nb("quest", "isstagedone", Q_LIFE, I(10)) && !Nb("quest", "setcurrentstageid", Q_LIFE, I(15)));
    EXPECT(Nb("quest", "setcurrentstageid", Q_LIFE, I(10)) && N0i("quest", "getcurrentstageid", Q_LIFE) == 20); /* an earlier one is done, the quest does not go back */
    EXPECT(!N0b("quest", "isactive", Q_LIFE));
    N("quest", "setactive", Q_LIFE, B(1));
    EXPECT(N0b("quest", "isactive", Q_LIFE));
    N("quest", "setactive", Q_LIFE, B(0));
    EXPECT(!N0b("quest", "isactive", Q_LIFE));
    /* objectives */
    N("quest", "setobjectivedisplayed", Q_LIFE, I(10), B(1), B(0));
    EXPECT(Nb("quest", "isobjectivedisplayed", Q_LIFE, I(10)) && !Nb("quest", "isobjectivedisplayed", Q_LIFE, I(20)) && !Nb("quest", "isobjectivecompleted", Q_LIFE, I(10)));
    N("quest", "setobjectivecompleted", Q_LIFE, I(10), B(1));
    EXPECT(Nb("quest", "isobjectivecompleted", Q_LIFE, I(10)) && !Nb("quest", "isobjectivefailed", Q_LIFE, I(10)));
    N("quest", "setobjectivedisplayed", Q_LIFE, I(20), B(1), B(0)), N("quest", "setobjectivefailed", Q_LIFE, I(20), B(1));
    EXPECT(Nb("quest", "isobjectivefailed", Q_LIFE, I(20)) && !Nb("quest", "isobjectivecompleted", Q_LIFE, I(20)));
    N("quest", "setobjectivedisplayed", Q_LIFE, I(30), B(1), B(0)), CALL0("quest", "completeallobjectives", Q_LIFE);
    EXPECT(Nb("quest", "isobjectivecompleted", Q_LIFE, I(30)));
    CALL0("quest", "reset", Q_LIFE);
    EXPECT(N0i("quest", "getcurrentstageid", Q_LIFE) == 0 && !Nb("quest", "isstagedone", Q_LIFE, I(20)) && !Nb("quest", "isobjectivecompleted", Q_LIFE, I(10)));
    N0b("quest", "start", Q_LIFE);
    N("quest", "setobjectivedisplayed", Q_LIFE, I(10), B(1), B(0)), CALL0("quest", "failallobjectives", Q_LIFE);
    EXPECT(Nb("quest", "isobjectivefailed", Q_LIFE, I(10)));
    EXPECT(Nb("quest", "updatecurrentinstanceglobal", Q_LIFE, O(GLOB_A)) && !Nb("quest", "updatecurrentinstanceglobal", Q_LIFE, O(GLOB_C)));
    /* aliases: a script object of the quest with the alias' number */
    const OskScriptValue al = N("quest", "getalias", Q_LIFE, I(0));
    EXPECT(al.type == OSK_SCR_T_OBJECT && al.v.u == Q_LIFE && al.aux == 1);
    s_self_aux = 1;
    EXPECT(N0u("referencealias", "getreference", Q_LIFE) == ANNA && N0u("alias", "getowningquest", Q_LIFE) == Q_LIFE);
    N("referencealias", "forcerefto", Q_LIFE, O(BORIS));
    EXPECT(N0u("referencealias", "getreference", Q_LIFE) == BORIS && osk_quest_alias_ref(W.qs, Q_LIFE, 0) == BORIS);
    N("referencealias", "forcerefto", Q_LIFE, O(0)), CALL0("referencealias", "clear", Q_LIFE); /* neither empties one the quest cannot be without */
    EXPECT(N0u("referencealias", "getreference", Q_LIFE) == BORIS);
    s_self_aux = 2;
    EXPECT(N0u("locationalias", "getlocation", Q_LIFE) == TOWN);
    N("locationalias", "forcelocationto", Q_LIFE, O(DEEP));
    EXPECT(N0u("locationalias", "getlocation", Q_LIFE) == DEEP);
    CALL0("locationalias", "clear", Q_LIFE);
    EXPECT(N0u("locationalias", "getlocation", Q_LIFE) == DEEP);
    s_self_aux = 3; /* an optional one */
    EXPECT(N0u("referencealias", "getreference", Q_LIFE) == 0);
    N("referencealias", "forcerefto", Q_LIFE, O(ANNA));
    EXPECT(N0u("referencealias", "getreference", Q_LIFE) == ANNA);
    CALL0("referencealias", "clear", Q_LIFE);
    EXPECT(N0u("referencealias", "getreference", Q_LIFE) == 0);
    s_self_aux = 0;
    /* a scene of two phases, two seconds each */
    EXPECT(N0u("scene", "getowningquest", SCENE_A) == Q_LIFE && !N0b("scene", "isplaying", SCENE_A));
    CALL0("scene", "start", SCENE_A);
    EXPECT(N0b("scene", "isplaying", SCENE_A) && !Nb("scene", "isactioncomplete", SCENE_A, I(1)));
    tick(3.f);
    EXPECT(N0b("scene", "isplaying", SCENE_A) && Nb("scene", "isactioncomplete", SCENE_A, I(1)) && !Nb("scene", "isactioncomplete", SCENE_A, I(2)));
    tick(3.f);
    EXPECT(!N0b("scene", "isplaying", SCENE_A));
    CALL0("scene", "forcestart", SCENE_A);
    EXPECT(N0b("scene", "isplaying", SCENE_A));
    CALL0("scene", "stop", SCENE_A);
    EXPECT(!N0b("scene", "isplaying", SCENE_A));
    /* done: the log entry says so, or the script */
    EXPECT(!N0b("quest", "iscompleted", Q_LIFE) && Nb("quest", "setcurrentstageid", Q_LIFE, I(30)) && N0b("quest", "iscompleted", Q_LIFE));
    EXPECT(!N0b("quest", "iscompleted", Q_OTHER) && N0b("quest", "start", Q_OTHER));
    CALL0("quest", "completequest", Q_OTHER);
    EXPECT(N0b("quest", "iscompleted", Q_OTHER));
    /* globals: what is constant stays */
    EXPECT(N0f("globalvariable", "getvalue", GLOB_A) == 3.5f);
    N("globalvariable", "setvalue", GLOB_A, F(8.f)), N("globalvariable", "setvalue", GLOB_C, F(9.f));
    EXPECT(N0f("globalvariable", "getvalue", GLOB_A) == 8.f && osk_quest_global(W.qs, GLOB_A) == 8.f && N0f("globalvariable", "getvalue", GLOB_C) == 7.f);
    /* form lists: the record's entries first, then what scripts added */
    EXPECT(N0i("formlist", "getsize", LISTF) == 3 && N("formlist", "getat", LISTF, I(1)).v.u == CRATE && N("formlist", "getat", LISTF, I(9)).v.u == 0);
    EXPECT(N("formlist", "find", LISTF, O(BASE_CRATE)).v.i == 2 && N("formlist", "find", LISTF, O(SWORD)).v.i < 0 && !Nb("formlist", "hasform", LISTF, O(SWORD)));
    N("formlist", "addform", LISTF, O(SWORD)), N("formlist", "addform", LISTF, O(SWORD));
    EXPECT(N0i("formlist", "getsize", LISTF) == 4 && Nb("formlist", "hasform", LISTF, O(SWORD)) && N("formlist", "getat", LISTF, I(3)).v.u == SWORD);
    N("formlist", "removeaddedform", LISTF, O(SWORD)), N("formlist", "removeaddedform", LISTF, O(CRATE)); /* only what was added */
    EXPECT(N0i("formlist", "getsize", LISTF) == 3 && Nb("formlist", "hasform", LISTF, O(CRATE)));
    N("formlist", "addform", LISTF, O(HELM)), CALL0("formlist", "revert", LISTF);
    EXPECT(N0i("formlist", "getsize", LISTF) == 3 && !Nb("formlist", "hasform", LISTF, O(HELM)));
    /* sums */
    EXPECT(N("math", "abs", 0, F(-2.5f)).v.f == 2.5f && N("math", "abs", 0, F(3.f)).v.f == 3.f && N("math", "floor", 0, F(-1.5f)).v.i == -2 && N("math", "floor", 0, F(1.9f)).v.i == 1);
    EXPECT(N("math", "ceiling", 0, F(-1.5f)).v.i == -1 && N("math", "ceiling", 0, F(1.1f)).v.i == 2 && near(N("math", "pow", 0, F(2.f), F(10.f)).v.f, 1024.f) && near(N("math", "sqrt", 0, F(2.25f)).v.f, 1.5f));
    EXPECT(N("math", "leftshift", 0, I(3), I(4)).v.i == 48 && N("math", "rightshift", 0, I(48), I(4)).v.i == 3);
    u32 seen = 0;
    int in = 1;
    for (int i = 0; i < 200; i++) {
        const s32 k = N("utility", "randomint", 0, I(3), I(6)).v.i;
        const f32 f = N("utility", "randomfloat", 0, F(-2.f), F(-1.f)).v.f;
        in &= k >= 3 && k <= 6 && f >= -2.f && f <= -1.f;
        if (k >= 3 && k <= 6) seen |= 1u << (k - 3);
    }
    EXPECT(in && seen == 15 && N("utility", "randomint", 0, I(5), I(5)).v.i == 5); /* both ends are in it */
    /* clocks: the game's goes 20 times as fast; the real one is the real one, menus and waiting included */
    const f32 d0 = N0f("utility", "getcurrentgametime", 0), r0 = N0f("utility", "getcurrentrealtime", 0);
    tick(36.f);
    EXPECT(near(N0f("utility", "getcurrentgametime", 0) - d0, 36.f * 20.f / 86400.f) && fabsf(N0f("utility", "getcurrentrealtime", 0) - r0 - 36.f) < 0.2f);
    osk_quest_wait(W.qs, 12.f);
    EXPECT(fabsf(N0f("utility", "getcurrentgametime", 0) - d0 - 0.5f - 36.f * 20.f / 86400.f) < 1e-3f && fabsf(N0f("utility", "getcurrentrealtime", 0) - r0 - 36.f) < 0.2f);
    EXPECT(!N0b("utility", "isinmenumode", 0));
    osk_script_set_menu_mode(W.vm, 1);
    EXPECT(N0b("utility", "isinmenumode", 0));
    osk_script_set_menu_mode(W.vm, 0);
    EXPECT(!N0b("utility", "isinmenumode", 0));
    const OskScriptValue one = F(1.f); /* WaitMenuMode */
    const u32 waits = begin(W.vm, "utility", "waitmenumode", 0, &one, 1);
    osk_quest_sys_update(W.qs, 0.f, 0);
    osk_quest_sys_update(W.qs, 0.5f, 0);
    EXPECT(s_nlog == 0 && osk_script_stack_alive(W.vm, waits));
    osk_quest_sys_update(W.qs, 0.6f, 0), osk_quest_sys_update(W.qs, 0.f, 0);
    EXPECT(s_nlog == 2);
    /* statistics, forms, words */
    osk_stats_reset();
    N("game", "incrementstat", 0, S("Persuasions"), I(3));
    EXPECT(N("game", "querystat", 0, S("Persuasions")).v.i == 3 && N("game", "querystat", 0, S("Bribes")).v.i == 0);
    EXPECT(N0u("game", "getplayer", 0) == PLAYER && N("game", "getform", 0, I(SWORD)).v.u == SWORD && N("game", "getformfromfile", 0, I(0x1234), S("Dawnguard.esm")).v.u == 0x02001234);
    EXPECT(N("game", "getformfromfile", 0, I(SWORD), S("NotThere.esp")).v.u == 0);
    /* all of it at no Speech, half at 100: at 40, 0.8 */
    EXPECT(N("game", "calculatefavorcost", 0, I(1000)).v.i == 800);
    G.speech[0] = 100;
    EXPECT(N("game", "calculatefavorcost", 0, I(1000)).v.i == 500);
    /* magic: what harms is hostile */
    EXPECT(N0b("spell", "ishostile", SPELL_B) && !N0b("spell", "ishostile", SPELL) && N0b("potion", "ishostile", POISON));
    CALL0("magiceffect", "getassociatedskill", MGEF_H);
    EXPECT(!strcmp(s_said, "Destruction"));
    N("leveledactor", "addform", LIST, O(NPC_WOLF), I(3));
    u32 form = 0;
    s32 lv = 0, cnt = 0;
    EXPECT(osk_quest_leveled_added(W.qs, LIST, 0, &form, &lv, &cnt) == 1 && form == NPC_WOLF && lv == 3);
    CALL0("leveledactor", "revert", LIST);
    EXPECT(!osk_quest_leveled_added(W.qs, LIST, 0, &form, &lv, &cnt));
    N("leveledspell", "addform", LIST, O(SPELL_B), I(7));
    EXPECT(osk_quest_leveled_added(W.qs, LIST, 0, &form, &lv, &cnt) == 1 && form == SPELL_B && lv == 7);
    CALL0("leveledspell", "revert", LIST);
    EXPECT(!osk_quest_leveled_added(W.qs, LIST, 0, &form, &lv, &cnt));
    world_close(&W);
}
static void town_factions_places(void) {
    town_open();
    /* 0 neutral, 1 enemy, 2 ally, 3 friend */
    EXPECT(N("faction", "getreaction", FACTION, O(FAC_FOE)).v.i == 1 && N("faction", "getreaction", FACTION, O(FAC_PAL)).v.i == 2 && N("faction", "getreaction", FACTION, O(FAC_KIDS)).v.i == 0);
    N("faction", "setreaction", FACTION, O(FAC_KIDS), I(3));
    EXPECT(N("faction", "getreaction", FACTION, O(FAC_KIDS)).v.i == 3 && N("faction", "getreaction", FAC_KIDS, O(FACTION)).v.i == 0); /* one way */
    N("faction", "modreaction", FACTION, O(FAC_KIDS), I(-2));
    EXPECT(N("faction", "getreaction", FACTION, O(FAC_KIDS)).v.i == 1);
    N("faction", "setally", FACTION, O(FAC_FOE), B(0), B(1));
    EXPECT(N("faction", "getreaction", FACTION, O(FAC_FOE)).v.i == 2 && N("faction", "getreaction", FAC_FOE, O(FACTION)).v.i == 3); /* friends are what the flag asks for */
    N("faction", "setenemy", FACTION, O(FAC_FOE), B(0), B(1));
    EXPECT(N("faction", "getreaction", FACTION, O(FAC_FOE)).v.i == 1 && N("faction", "getreaction", FAC_FOE, O(FACTION)).v.i == 0);
    EXPECT(is(197, FAC_PAL, 0, PLAYER, 0.f));
    N("faction", "setplayerenemy", FAC_PAL, B(1));
    EXPECT(is(197 /* GetPCEnemyofFaction */, FAC_PAL, 0, PLAYER, 1.f));
    N("faction", "setplayerenemy", FAC_PAL, B(0));
    EXPECT(is(197, FAC_PAL, 0, PLAYER, 0.f));
    EXPECT(!N0b("faction", "isplayerexpelled", FACTION));
    N("faction", "setplayerexpelled", FACTION, B(1));
    EXPECT(N0b("faction", "isplayerexpelled", FACTION) && !N0b("faction", "isplayerexpelled", FAC_PAL) && is(193, FACTION, 0, PLAYER, 1.f));
    N("faction", "setplayerexpelled", FACTION, B(0));
    EXPECT(!N0b("faction", "isplayerexpelled", FACTION));
    /* a bounty in its two parts */
    N("faction", "setcrimegold", FACTION, I(40)), N("faction", "setcrimegoldviolent", FACTION, I(100)), N("faction", "modcrimegold", FACTION, I(5), B(0)), N("faction", "modcrimegold", FACTION, I(10), B(1));
    EXPECT(N0i("faction", "getcrimegold", FACTION) == 155 && N0i("faction", "getcrimegoldnonviolent", FACTION) == 45 && N0i("faction", "getcrimegoldviolent", FACTION) == 110);
    EXPECT(is(459, FACTION, 0, PLAYER, 155.f) && is(375, FACTION, 0, PLAYER, 110.f) && is(376, FACTION, 0, PLAYER, 45.f) && is(459, FAC_PAL, 0, PLAYER, 0.f));
    EXPECT(is(458 /* GetActorCrimePlayerEnemy */, 0, 0, ANNA, 1.f) && is(458, 0, 0, BORIS, 0.f));
    EXPECT(N0i("faction", "getinfamynonviolent", FACTION) == 5 && N0i("faction", "getinfamyviolent", FACTION) == 10 && N0i("faction", "getinfamy", FACTION) == 15); /* what was added: it is never paid off */
    N("objectreference", "additem", PLAYER, O(0xF), I(150), B(1));
    EXPECT(!N0b("faction", "canpaycrimegold", FACTION) && is(497, FACTION, 0, PLAYER, 0.f));
    N("objectreference", "additem", PLAYER, O(0xF), I(50), B(1));
    EXPECT(N0b("faction", "canpaycrimegold", FACTION) && is(497, FACTION, 0, PLAYER, 1.f));
    N("faction", "playerpaycrimegold", FACTION, B(0), B(0));
    EXPECT(N0i("faction", "getcrimegold", FACTION) == 0 && N("objectreference", "getitemcount", PLAYER, O(0xF)).v.i == 45 && N0i("faction", "getinfamy", FACTION) == 15 && !H.moved);
    N("faction", "setcrimegold", FACTION, I(40)), N("faction", "sendplayertojail", FACTION, B(1), B(1));
    EXPECT(N0i("faction", "getcrimegold", FACTION) == 0 && H.moved && H.f == 200.f); /* at the jail's marker */
    osk_quest_add_stolen_value(W.qs, FACTION, 30, 1), osk_quest_add_stolen_value(W.qs, FACTION, 12, 0);
    EXPECT(N0i("faction", "getstolenitemvaluecrime", FACTION) == 30 && N0i("faction", "getstolenitemvaluenocrime", FACTION) == 12 && N0i("faction", "getstolenitemvaluecrime", FAC_PAL) == 0);
    /* locations */
    EXPECT(N("location", "getkeyworddata", TOWN, O(KW_TOWN)).v.f == 0.f);
    N("location", "setkeyworddata", TOWN, O(KW_TOWN), F(6.5f));
    EXPECT(N("location", "getkeyworddata", TOWN, O(KW_TOWN)).v.f == 6.5f && N("location", "getkeyworddata", DEEP, O(KW_TOWN)).v.f == 0.f && is(651, KW_TOWN, 0, ANNA, 6.5f) && is(651, KW_TOWN, 0, CHILD, 0.f));
    EXPECT(!N0b("location", "iscleared", DEEP));
    N("location", "setcleared", DEEP, B(1));
    EXPECT(N0b("location", "iscleared", DEEP) && !N0b("location", "iscleared", TOWN));
    N("location", "setcleared", DEEP, B(0));
    EXPECT(!N0b("location", "iscleared", DEEP));
    EXPECT(Nb("location", "ischild", HOLD, O(TOWN)) && !Nb("location", "ischild", TOWN, O(HOLD)) && !Nb("location", "ischild", HOLD, O(FAR)));
    EXPECT(Nb("location", "hascommonparent", TOWN, O(DEEP), O(0)) && Nb("location", "hascommonparent", TOWN, O(DEEP), O(KW_LINK)) && !Nb("location", "hascommonparent", TOWN, O(DEEP), O(KW_TOWN)) && !Nb("location", "hascommonparent", TOWN, O(FAR), O(0)));
    EXPECT(Nb("location", "hasreftype", TOWN, O(RT_BOSS)) && !Nb("location", "hasreftype", DEEP, O(RT_BOSS)) && N0b("location", "isloaded", TOWN) && !N0b("location", "isloaded", FAR));
    EXPECT(N("location", "getreftypealivecount", TOWN, O(RT_BOSS)).v.i == 2 && N("location", "getreftypedeadcount", TOWN, O(RT_BOSS)).v.i == 0);
    N("actor", "kill", BORIS, O(0)); /* protected: only the player kills him (TESV.exe 0x6aadf0) */
    EXPECT(!N0b("actor", "isdead", BORIS) && N("location", "getreftypedeadcount", TOWN, O(RT_BOSS)).v.i == 0);
    N("actor", "kill", BORIS, O(PLAYER));
    EXPECT(N("location", "getreftypealivecount", TOWN, O(RT_BOSS)).v.i == 1 && N("location", "getreftypedeadcount", TOWN, O(RT_BOSS)).v.i == 1);
    /* cells */
    EXPECT(N0b("cell", "isinterior", CELL) && N0b("cell", "isattached", CELL) && !N0b("cell", "isattached", CELL2));
    N("cell", "setactorowner", CELL, O(NPC_ANNA));
    EXPECT(N0u("cell", "getactorowner", CELL) == NPC_ANNA && !N0u("cell", "getfactionowner", CELL));
    N("cell", "setfactionowner", CELL, O(FACTION));
    EXPECT(N0u("cell", "getfactionowner", CELL) == FACTION && !N0u("cell", "getactorowner", CELL) && is(146 /* IsInMyOwnedCell */, 0, 0, ANNA, 1.f) && is(146, 0, 0, WOLF, 0.f));
    N("cell", "setpublic", CELL, B(1));
    EXPECT(!N0u("cell", "getfactionowner", CELL) && is(146, 0, 0, ANNA, 0.f));
    /* what is near: the nearest of a kind, any of a kind */
    EXPECT(N("game", "findclosestreferenceoftype", 0, O(B_DOOR), F(0), F(350), F(0), F(1000)).v.u == DOOR_O && N("game", "findclosestreferenceoftype", 0, O(B_DOOR), F(0), F(120), F(0), F(1000)).v.u == DOOR_R);
    EXPECT(!N("game", "findclosestreferenceoftype", 0, O(B_DOOR), F(0), F(250), F(0), F(50)).v.u && !N("game", "findclosestreferenceoftype", 0, O(B_STAT), F(5000), F(5000), F(100), F(500)).v.u); /* another world */
    EXPECT(N("game", "findclosestreferenceofanytypeinlist", 0, O(LISTF), F(280), F(0), F(0), F(500)).v.u == CRATE && N("game", "findclosestreferenceofanytypeinlist", 0, O(LISTF), F(110), F(0), F(0), F(500)).v.u == ANNA);
    EXPECT(N("game", "findclosestactor", 0, F(480), F(0), F(0), F(300)).v.u == WOLF && !N("game", "findclosestactor", 0, F(0), F(5000), F(0), F(300)).v.u);
    u32 got = 0;
    for (int i = 0; i < 60; i++) {
        const u32 d = N("game", "findrandomreferenceoftype", 0, O(B_DOOR), F(0), F(250), F(0), F(400)).v.u, a = N("game", "findrandomactor", 0, F(450), F(0), F(0), F(60)).v.u;
        const u32 m = N("game", "findrandomreferenceofanytypeinlist", 0, O(LISTF), F(200), F(0), F(0), F(400)).v.u;
        got |= d == DOOR_R ? 1u : d == DOOR_O ? 2u : 64u, got |= a == WOLF ? 4u : a == HORSE_R ? 8u : 64u, got |= m == ANNA ? 16u : m == CRATE ? 32u : 64u;
    }
    EXPECT(got == 63);
    world_close(&W);
}
static void town_things(void) {
    town_open();
    EXPECT(N0f("objectreference", "getpositionx", GUARD) == 300.f && N0f("objectreference", "getpositiony", CHAIR) == 200.f && N0f("objectreference", "getpositionz", CHAIR) == 50.f);
    EXPECT(near(N0f("objectreference", "getanglex", ANNA), 5.7296f) && near(N0f("objectreference", "getangley", ANNA), 11.4592f) && near(N0f("objectreference", "getanglez", ANNA), 90.f));
    EXPECT(near(N("objectreference", "getdistance", ANNA, O(BORIS)).v.f, 100.f) && near(N("objectreference", "getheadingangle", ANNA, O(BORIS)).v.f, 0.f) && near(N("objectreference", "getheadingangle", BORIS, O(GUARD)).v.f, 90.f));
    EXPECT(near(N("objectreference", "getheadingangle", BORIS, O(ANNA)).v.f, -90.f));
    N("objectreference", "setposition", CRATE, F(10), F(20), F(30)), N("objectreference", "setangle", CRATE, F(0), F(0), F(45));
    EXPECT(N0f("objectreference", "getpositionx", CRATE) == 10.f && N0f("objectreference", "getpositiony", CRATE) == 20.f && N0f("objectreference", "getpositionz", CRATE) == 30.f && near(N0f("objectreference", "getanglez", CRATE), 45.f));
    EXPECT(is(6, 'Z', 0, CRATE, 30.f) && is(10, 'Z', 0, CRATE, 0.f) && is(11 /* GetStartingAngle */, 'Z', 0, ANNA, 90.f));
    CALL0("objectreference", "movetomyeditorlocation", CRATE);
    EXPECT(N0f("objectreference", "getpositionx", CRATE) == 300.f);
    N("objectreference", "moveto", CRATE, O(CHAIR), F(1), F(2), F(3), B(1));
    EXPECT(N0f("objectreference", "getpositionx", CRATE) == 1.f && N0f("objectreference", "getpositiony", CRATE) == 202.f && N0f("objectreference", "getpositionz", CRATE) == 53.f);
    { /* while he is still being taken to a place, nothing stands there yet (Azura's last scene) */
        const f32 back[3] = {0, 0, 0};
        f32 at[3];
        u32 w = 0, c = 0;
        EXPECT(is(555 /* HasLoaded3D */, 0, 0, CRATE, 1.f));
        N("objectreference", "moveto", PLAYER, O(CRATE), F(40), F(0), F(0), B(1));
        EXPECT(is(555, 0, 0, CRATE, 0.f) && osk_quest_ref_position(W.qs, CRATE, at, &w, &c));
        osk_quest_sys_set_player(W.qs, at, w, c);
        EXPECT(is(555, 0, 0, CRATE, 1.f));
        osk_quest_sys_set_player(W.qs, back, 0, CELL);
    }
    N("objectreference", "moveto", CRATE, O(CHILD), F(0), F(0), F(0), B(1));
    EXPECT(N0u("objectreference", "getparentcell", CRATE) == CELL2 && is(32 /* GetInSameCell */, CHILD, 0, CRATE, 1.f) && is(32, ANNA, 0, CRATE, 0.f));
    N("objectreference", "reset", CRATE, O(0));
    EXPECT(N0u("objectreference", "getparentcell", CRATE) == CELL);
    /* where, and what it is */
    EXPECT(N0u("objectreference", "getbaseobject", ANNA) == NPC_ANNA && !N0u("objectreference", "getworldspace", ANNA) && N0u("objectreference", "getworldspace", EXT) == WORLD);
    /* outdoors: an exterior cell (Skyrim returns the CELL; IsNearPlayer compares them), never an interior */
    EXPECT(N0u("objectreference", "getparentcell", EXT) != 0 && !N0b("cell", "isinterior", N0u("objectreference", "getparentcell", EXT)));
    EXPECT(N0u("objectreference", "getcurrentlocation", ANNA) == TOWN && N0u("objectreference", "geteditorlocation", CHILD) == DEEP && N0u("objectreference", "getvoicetype", BORIS) == VOICE_B);
    EXPECT(Nb("objectreference", "hasreftype", BORIS, O(RT_BOSS)) && !Nb("objectreference", "hasreftype", BORIS, O(RT_CHEST)) && !Nb("objectreference", "hasreftype", ANNA, O(RT_BOSS)));
    EXPECT(N("objectreference", "getlinkedref", ANNA, O(0)).v.u == CRATE && N("objectreference", "getlinkedref", ANNA, O(KW_LINK)).v.u == BORIS && !N("objectreference", "getlinkedref", BORIS, O(0)).v.u);
    EXPECT(N("objectreference", "getnthlinkedref", ANNA, I(1)).v.u == CRATE && N("objectreference", "getnthlinkedref", ANNA, I(2)).v.u == CHAIR && !N("objectreference", "getnthlinkedref", ANNA, I(3)).v.u);
    /* there or not */
    EXPECT(N0b("objectreference", "isdisabled", GEM) && !N0b("objectreference", "is3dloaded", GEM) && N0b("objectreference", "is3dloaded", CRATE));
    N("objectreference", "enable", GEM, B(0));
    EXPECT(!N0b("objectreference", "isdisabled", GEM) && is(35, 0, 0, GEM, 0.f));
    N("objectreference", "disable", GEM, B(0));
    EXPECT(N0b("objectreference", "isdisabled", GEM) && is(35 /* GetDisabled */, 0, 0, GEM, 1.f));
    N("objectreference", "enablenowait", GEM, B(0));
    EXPECT(!N0b("objectreference", "isdisabled", GEM));
    N("objectreference", "disablenowait", GEM, B(0));
    EXPECT(N0b("objectreference", "isdisabled", GEM));
    const u32 made = N("objectreference", "placeatme", CHAIR, O(B_GEM), I(1), B(0), B(0)).v.u, hidden = N("objectreference", "placeatme", CHAIR, O(B_GEM), I(1), B(0), B(1)).v.u;
    EXPECT(made && hidden && made != hidden && N0u("objectreference", "getbaseobject", made) == B_GEM && N0f("objectreference", "getpositiony", made) == 200.f && !N0b("objectreference", "isdisabled", made) && N0b("objectreference", "isdisabled", hidden));
    const u32 pup = N("objectreference", "placeactoratme", CHAIR, O(NPC_WOLF), I(4), O(0)).v.u;
    EXPECT(pup && N0u("objectreference", "getbaseobject", pup) == NPC_WOLF && !N0b("actor", "isdead", pup));
    EXPECT(!N0b("objectreference", "isdeleted", made));
    { /* what the game has to draw because no cell holds it: made and enabled, of this cell, no people */
        OskQuestThing th[8];
        const f32 at[3] = {0.f, 200.f, 50.f};
        const u32 n = osk_quest_dynamic_things(W.qs, at, 0, CELL, 4000.f, NULL, th, 8);
        int saw = 0;
        for (u32 i = 0; i < n; i++) saw |= th[i].ref == made ? 1 : th[i].ref == hidden ? 2 : th[i].ref == pup ? 4 : 0;
        u32 step = 0, m = 0;
        for (u32 i = 0; i < 16; i++) m += osk_quest_dynamic_things(W.qs, at, 0, CELL, 4000.f, &step, th, 8);
        EXPECT(m == n); /* bit by bit: the same */
        step = 1; /* the table grew between two steps, so they no longer end where it does: still never past its end (a power of two) */
        for (u32 i = 0; i < 16; i++) osk_quest_dynamic_things(W.qs, at, 0, CELL, 4000.f, &step, th, 8);
        EXPECT(step && !(step & (step - 1)));
        EXPECT(saw == 1 && osk_quest_dynamic_thing(W.qs, made, 0, CELL, th) && th[0].base == B_GEM && th[0].pos[1] == 200.f && th[0].scale == 1.f);
        EXPECT(!osk_quest_dynamic_thing(W.qs, made, 0, CELL + 1, th) && !osk_quest_dynamic_thing(W.qs, GEM, 0, CELL, th));
        EXPECT(!osk_quest_ref_elsewhere(W.qs, made) && !osk_quest_ref_elsewhere(W.qs, CHAIR));
        /* a thing from outside brought in here: gone from its place, shown in this one; and back */
        N("objectreference", "moveto", EXT, O(CHAIR), F(0.f), F(0.f), F(0.f), B(1));
        EXPECT(osk_quest_ref_elsewhere(W.qs, EXT) && osk_quest_dynamic_thing(W.qs, EXT, 0, CELL, th) && th[0].pos[1] == 200.f && th[0].base == N0u("objectreference", "getbaseobject", EXT));
        CALL0("objectreference", "movetomyeditorlocation", EXT);
        EXPECT(!osk_quest_ref_elsewhere(W.qs, EXT) && !osk_quest_dynamic_thing(W.qs, EXT, 0, CELL, th));
    }
    N("objectreference", "disable", made, B(0)), CALL0("objectreference", "delete", made);
    { OskQuestThing th; EXPECT(!osk_quest_dynamic_thing(W.qs, made, 0, CELL, &th)); }
    tick(0.2f);
    EXPECT(N0b("objectreference", "isdeleted", made) && N0b("objectreference", "isdisabled", made) && !N0b("objectreference", "isdeleted", hidden));
    /* locks */
    EXPECT(!N0b("objectreference", "islocked", DOOR_R) && !N0b("objectreference", "islockbroken", DOOR_R) && is(5, 0, 0, DOOR_R, 0.f) && is(718 /* IsUnlockedDoor */, 0, 0, DOOR_R, 1.f) && is(718, 0, 0, CHEST, 0.f));
    N("objectreference", "setlocklevel", DOOR_R, I(75)), N("objectreference", "lock", DOOR_R, B(1), B(0));
    EXPECT(N0b("objectreference", "islocked", DOOR_R) && N0i("objectreference", "getlocklevel", DOOR_R) == 75 && is(5, 0, 0, DOOR_R, 1.f) && is(65, 0, 0, DOOR_R, 75.f) && is(718, 0, 0, DOOR_R, 0.f));
    osk_quest_ref_set_lock_broken(W.qs, DOOR_R); /* bashed in: open, and no lock any more until somebody locks it */
    EXPECT(N0b("objectreference", "islockbroken", DOOR_R) && is(519, 0, 0, DOOR_R, 1.f) && is(519, 0, 0, DOOR_O, 0.f));
    N("objectreference", "lock", DOOR_R, B(1), B(0));
    EXPECT(N0b("objectreference", "islocked", DOOR_R) && !N0b("objectreference", "islockbroken", DOOR_R) && is(519, 0, 0, DOOR_R, 0.f));
    N("objectreference", "lock", DOOR_R, B(0), B(0));
    EXPECT(!N0b("objectreference", "islocked", DOOR_R));
    /* all five of GetOpenState: opens in one second, shuts in two */
    EXPECT(N0i("objectreference", "getopenstate", DOOR_R) == 3 && N0i("objectreference", "getopenstate", DOOR_O) == 1 && N0i("objectreference", "getopenstate", CRATE) == 0 && N0i("objectreference", "getopenstate", ANNA) == 0);
    EXPECT(is(157, 0, 0, DOOR_R, 3.f) && is(157 /* GetOpenState */, 0, 0, DOOR_O, 1.f) && is(157, 0, 0, CRATE, 0.f) && is(215 /* GetDefaultOpen */, 0, 0, DOOR_O, 1.f) && is(215, 0, 0, DOOR_R, 0.f));
    N("objectreference", "setopen", DOOR_R, B(1));
    tick(0.5f);
    EXPECT(N0i("objectreference", "getopenstate", DOOR_R) == 2 && is(157, 0, 0, DOOR_R, 2.f));
    tick(0.8f);
    EXPECT(N0i("objectreference", "getopenstate", DOOR_R) == 1 && is(157, 0, 0, DOOR_R, 1.f));
    N("objectreference", "setopen", DOOR_R, B(0));
    tick(1.5f);
    EXPECT(N0i("objectreference", "getopenstate", DOOR_R) == 4 && is(157, 0, 0, DOOR_R, 4.f));
    tick(0.8f);
    EXPECT(N0i("objectreference", "getopenstate", DOOR_R) == 3 && is(157, 0, 0, DOOR_R, 3.f));
    /* what is in it */
    N("objectreference", "additem", CHEST, O(SWORD), I(3), B(1));
    EXPECT(N("objectreference", "getitemcount", CHEST, O(SWORD)).v.i == 3 && is(47, SWORD, 0, CHEST, 3.f) && is(47 /* GetItemCount */, HELM, 0, CHEST, 0.f) && is(47, LIST_W, 0, CHEST, 3.f) && is(465 /* GetKeywordItemCount */, KW_METAL, 0, CHEST, 3.f) && is(465, KW_FIRE, 0, CHEST, 0.f));
    N("objectreference", "removeitem", CHEST, O(SWORD), I(1), B(1), O(ANNA));
    EXPECT(N("objectreference", "getitemcount", CHEST, O(SWORD)).v.i == 2 && N("objectreference", "getitemcount", ANNA, O(SWORD)).v.i == 1);
    const u32 fell = N("objectreference", "dropobject", ANNA, O(SWORD), I(1)).v.u;
    EXPECT(fell && N0u("objectreference", "getbaseobject", fell) == SWORD && N("objectreference", "getitemcount", ANNA, O(SWORD)).v.i == 0 && !N("objectreference", "dropobject", ANNA, O(SWORD), I(1)).v.u);
    N("objectreference", "removeallitems", CHEST, O(0), B(0), B(0));
    EXPECT(N("objectreference", "getitemcount", CHEST, O(SWORD)).v.i == 0);
    N("objectreference", "additem", CHEST, O(0xF), I(70), B(1)), N("objectreference", "additem", PLAYER, O(0xF), I(12), B(1));
    EXPECT(is(48 /* GetGold */, 0, 0, CHEST, 70.f) && is(48, 0, 0, PLAYER, 12.f) && is(48, 0, 0, ANNA, 0.f));
    /* a reference carried off */
    N("objectreference", "additem", CHEST, O(SWORD_R), I(1), B(1));
    EXPECT(is(624 /* GetInContainer */, CHEST, 0, SWORD_R, 1.f) && is(624, ANNA, 0, SWORD_R, 0.f) && N("objectreference", "getitemcount", CHEST, O(SWORD_R)).v.i == 1);
    /* whose, shut, variables, hits, health */
    N("objectreference", "setfactionowner", CRATE, O(FACTION));
    EXPECT(N0u("objectreference", "getfactionowner", CRATE) == FACTION && !N0u("objectreference", "getactorowner", CRATE) && is(278 /* IsOwner */, FACTION, 0, CRATE, 1.f) && is(278, FAC_PAL, 0, CRATE, 0.f));
    N("objectreference", "setactorowner", CHAIR, O(NPC_PLAYER));
    EXPECT(is(278, 0, 0, CHAIR, 1.f) && is(278, 0, 0, CRATE, 0.f));
    EXPECT(!N0b("objectreference", "isactivationblocked", CHAIR));
    N("objectreference", "blockactivation", CHAIR, B(1));
    EXPECT(N0b("objectreference", "isactivationblocked", CHAIR));
    N("objectreference", "blockactivation", CHAIR, B(0));
    EXPECT(!N0b("objectreference", "isactivationblocked", CHAIR));
    N("objectreference", "setanimationvariablebool", ANNA, S("bReady"), B(1)), N("objectreference", "setanimationvariableint", ANNA, S("iPose"), I(5)), N("objectreference", "setanimationvariablefloat", ANNA, S("Speed"), F(2.75f));
    EXPECT(Nb("objectreference", "getanimationvariablebool", ANNA, S("bReady")) && N("objectreference", "getanimationvariableint", ANNA, S("iPose")).v.i == 5 && N("objectreference", "getanimationvariablefloat", ANNA, S("speed")).v.f == 2.75f);
    EXPECT(!Nb("objectreference", "getanimationvariablebool", BORIS, S("bReady")) && N("objectreference", "getanimationvariableint", ANNA, S("iNone")).v.i == 0);
    EXPECT(!N0b("objectreference", "isignoringfriendlyhits", ANNA));
    N("objectreference", "ignorefriendlyhits", ANNA, B(1));
    EXPECT(N0b("objectreference", "isignoringfriendlyhits", ANNA) && is(338, 0, 0, ANNA, 1.f) && is(338, 0, 0, BORIS, 0.f));
    N("objectreference", "ignorefriendlyhits", ANNA, B(0));
    EXPECT(!N0b("objectreference", "isignoringfriendlyhits", ANNA));
    EXPECT(N0f("objectreference", "getitemhealthpercent", SWORD_R) == 1.2f && is(723, 0, 0, SWORD_R, 1.2f) && is(723, 0, 0, CRATE, 1.f));
    /* how many of its stages it has passed (TESV.exe 0x448260), -1 untouched; the first of these is at 100 % */
    EXPECT(N0i("objectreference", "getcurrentdestructionstage", CRATE) == -1);
    N("objectreference", "damageobject", CRATE, F(60.f));
    EXPECT(N0i("objectreference", "getcurrentdestructionstage", CRATE) == 2 && is(470 /* GetDestructionStage */, 0, 0, CRATE, 2.f) && is(203 /* GetDestroyed */, 0, 0, CRATE, 0.f));
    N("objectreference", "damageobject", CRATE, F(60.f));
    EXPECT(N0i("objectreference", "getcurrentdestructionstage", CRATE) == 3 && is(203, 0, 0, CRATE, 1.f));
    CALL0("objectreference", "cleardestruction", CRATE);
    EXPECT(N0i("objectreference", "getcurrentdestructionstage", CRATE) == -1 && is(203, 0, 0, CRATE, 0.f));
    for (int i = 0; i < 9; i++) osk_quest_damage_object(W.qs, CHEST, 40.f, 1); /* blows do nothing to a vein, its script's own damage does */
    EXPECT(N0i("objectreference", "getcurrentdestructionstage", CHEST) == 0);
    N("objectreference", "damageobject", CHEST, F(50.f));
    EXPECT(N0i("objectreference", "getcurrentdestructionstage", CHEST) == 1);
    CALL0("objectreference", "cleardestruction", CHEST);
    osk_quest_damage_object(W.qs, CRATE, 60.f, 1); /* (a crate gives way to them) */
    EXPECT(N0i("objectreference", "getcurrentdestructionstage", CRATE) == 2);
    CALL0("objectreference", "cleardestruction", CRATE);
    /* the map, a place to sit, a trap */
    N("objectreference", "addtomap", EXT, B(0));
    EXPECT(H.marker == 1 && H.a == EXT);
    EXPECT(!Nb("objectreference", "isfurnitureinuse", CHAIR, B(0)));
    N("objectreference", "processtraphit", ANNA, O(CRATE), F(25), F(0), F(0), F(0), F(0), F(0), F(0), I(0), I(0), F(0));
    EXPECT(near(N("actor", "getactorvalue", ANNA, S("Health")).v.f, 75.f));
    N("objectreference", "pushactoraway", CRATE, O(ANNA), F(10.f));
    EXPECT(is(107 /* GetKnockedState */, 0, 0, ANNA, 1.f) && is(107, 0, 0, BORIS, 0.f));
    tick(6.f);
    EXPECT(is(107, 0, 0, ANNA, 0.f));
    EXPECT(Nb("objectreference", "activate", DOOR_R, O(ANNA), B(0)));
    world_close(&W);
}
static void town_people(void) {
    town_open();
    EXPECT(N0i("actor", "getlevel", ANNA) == 5 && N0i("actor", "getlevel", GUARD) == 15 && N0i("actor", "getlevel", PLAYER) == 20 && N0u("actor", "getrace", WOLF) == RACE_WOLF && N0u("actor", "getleveledactorbase", ANNA) == NPC_ANNA);
    N("actor", "setrace", BORIS, O(RACE_WOLF));
    EXPECT(N0u("actor", "getrace", BORIS) == RACE_WOLF && is(69 /* GetIsRace */, RACE_WOLF, 0, BORIS, 1.f) && is(69, RACE_MAN, 0, BORIS, 0.f) && is(254 /* GetIsPlayableRace */, 0, 0, BORIS, 0.f));
    N("actor", "setrace", BORIS, O(0));
    EXPECT(N0u("actor", "getrace", BORIS) == RACE_MAN && is(254, 0, 0, BORIS, 1.f));
    EXPECT(N0i("actorbase", "getsex", NPC_ANNA) == 1 && N0i("actorbase", "getsex", NPC_BORIS) == 0 && N0u("actorbase", "getrace", NPC_WOLF) == RACE_WOLF && N0u("actorbase", "getclass", NPC_BORIS) == CLASS_B);
    EXPECT(N0b("actorbase", "isunique", NPC_ANNA) && !N0b("actorbase", "isunique", NPC_BORIS) && is(641, 0, 0, ANNA, 1.f) && is(641, 0, 0, BORIS, 0.f));
    EXPECT(N0b("actorbase", "isessential", NPC_ANNA) && !N0b("actorbase", "isessential", NPC_BORIS) && N0b("actor", "isessential", ANNA) && !N0b("actor", "isessential", BORIS) && is(354 /* IsEssential */, 0, 0, ANNA, 1.f) && is(354, 0, 0, BORIS, 0.f));
    EXPECT(N0b("actorbase", "isprotected", NPC_BORIS) && !N0b("actorbase", "isprotected", NPC_ANNA) && is(476 /* IsProtected */, 0, 0, BORIS, 1.f) && is(476, 0, 0, GUARD, 0.f));
    N("actorbase", "setessential", NPC_ANNA, B(0)), N("actorbase", "setprotected", NPC_BORIS, B(0));
    EXPECT(!N0b("actorbase", "isessential", NPC_ANNA) && !N0b("actor", "isessential", ANNA) && !N0b("actorbase", "isprotected", NPC_BORIS));
    EXPECT(!N0b("actorbase", "isinvulnerable", NPC_WOLF));
    N("actorbase", "setinvulnerable", NPC_WOLF, B(1));
    EXPECT(N0b("actorbase", "isinvulnerable", NPC_WOLF));
    /* factions: ranks from the record, then what scripts make of them; -2 no member */
    EXPECT(Nb("actor", "isinfaction", ANNA, O(FACTION)) && !Nb("actor", "isinfaction", WOLF, O(FACTION)) && N("actor", "getfactionrank", ANNA, O(FACTION)).v.i == 2 && N("actor", "getfactionrank", WOLF, O(FACTION)).v.i == -2);
    EXPECT(is(60 /* GetFactionRankDifference */, FACTION, BORIS, ANNA, 2.f) && is(60, FACTION, WOLF, ANNA, 0.f) && is(42 /* SameFaction */, BORIS, 0, ANNA, 1.f) && is(42, WOLF, 0, ANNA, 0.f) && is(133 /* SameFactionAsPC */, 0, 0, ANNA, 0.f));
    EXPECT(is(73 /* GetFactionRank */, FACTION, 0, ANNA, 2.f) && is(132 /* GetPCInFaction */, FACTION, 0, ANNA, 0.f) && is(132, PC_FACTION, 0, ANNA, 1.f));
    N("actor", "setfactionrank", WOLF, O(FACTION), I(4)), N("actor", "modfactionrank", WOLF, O(FACTION), I(-1));
    EXPECT(N("actor", "getfactionrank", WOLF, O(FACTION)).v.i == 3 && Nb("actor", "isinfaction", WOLF, O(FACTION)));
    N("actor", "removefromfaction", WOLF, O(FACTION));
    EXPECT(!Nb("actor", "isinfaction", WOLF, O(FACTION)));
    EXPECT(N("actor", "getfactionreaction", ANNA, O(WOLF)).v.i == 1 && N("actor", "getfactionreaction", ANNA, O(GUARD)).v.i == 2 && N("actor", "getfactionreaction", GUARD, O(CHILD)).v.i == 0);
    EXPECT(is(410 /* GetFactionCombatReaction */, FACTION, FAC_FOE, ANNA, 1.f) && is(410, FACTION, FAC_KIDS, ANNA, 0.f) && is(705 /* GetShouldHelp */, GUARD, 0, ANNA, 1.f) && is(705, WOLF, 0, ANNA, 0.f));
    EXPECT(Nb("actor", "ishostiletoactor", WOLF, O(ANNA)) && !Nb("actor", "ishostiletoactor", GUARD, O(ANNA)) && is(719, ANNA, 0, WOLF, 1.f) && is(719 /* IsHostileToActor */, ANNA, 0, GUARD, 0.f) && is(66 /* GetShouldAttack */, ANNA, 0, WOLF, 1.f) && is(66, ANNA, 0, GUARD, 0.f));
    CALL0("actor", "removefromallfactions", ANNA);
    EXPECT(!Nb("actor", "isinfaction", ANNA, O(FACTION)) && !Nb("actor", "isinfaction", ANNA, O(FAC_KIDS)));
    EXPECT(N0u("actor", "getcrimefaction", GUARD) == FACTION && !N0u("actor", "getcrimefaction", WOLF) && is(152 /* GetIsCrimeFaction */, FACTION, 0, GUARD, 1.f) && is(152, FACTION, 0, WOLF, 0.f) && is(652 /* GetInSharedCrimeFaction */, ANNA, 0, GUARD, 1.f) && is(652, WOLF, 0, GUARD, 0.f));
    N("actor", "setcrimefaction", WOLF, O(FAC_PAL));
    EXPECT(N0u("actor", "getcrimefaction", WOLF) == FAC_PAL);
    EXPECT(N0b("actor", "isguard", GUARD) && !N0b("actor", "isguard", ANNA) && is(125, 0, 0, GUARD, 1.f) && N0b("actor", "ischild", CHILD) && !N0b("actor", "ischild", ANNA) && is(365, 0, 0, CHILD, 1.f));
    /* a guard is who is in the Guard Faction default object ('DOBJ' GFAC): faction data, not what they are called */
    EXPECT(osk_quest_is_guard(W.qs, GUARD) && !osk_quest_is_guard(W.qs, ANNA) && !osk_quest_is_guard(W.qs, PLAYER) && !osk_quest_is_guard(W.qs, CRATE) && !osk_quest_is_guard(W.qs, 0) && !osk_quest_is_guard(NULL, GUARD));
    EXPECT(osk_rec_dobj(OSK_DOBJ_GUARD_FACTION) == FAC_GUARD && is(125, 0, 0, ANNA, 0.f) && is(125, 0, 0, PLAYER, 0.f) && is(125, 0, 0, 0, 0.f) && is(71 /* GetInFaction */, FAC_GUARD, 0, GUARD, 1.f) && is(71, FAC_GUARD, 0, ANNA, 0.f));
    /* switches */
    static const struct { const char *set, *get; u32 cf; } sw[] = {{"setghost", "isghost", 237}, {"setalert", "isalerted", 91}, {"setnobleedoutrecovery", "getnobleedoutrecovery", 694}};
    for (u32 i = 0; i < OSK_ARRAY_COUNT(sw); i++) {
        EXPECT(!N0b("actor", sw[i].get, GUARD) && is(sw[i].cf, 0, 0, GUARD, 0.f));
        N("actor", sw[i].set, GUARD, B(1));
        EXPECT(N0b("actor", sw[i].get, GUARD) && is(sw[i].cf, 0, 0, GUARD, 1.f) && !N0b("actor", sw[i].get, ANNA));
        N("actor", sw[i].set, GUARD, B(0));
        EXPECT(!N0b("actor", sw[i].get, GUARD) && is(sw[i].cf, 0, 0, GUARD, 0.f));
    }
    N("actor", "setrestrained", GUARD, B(1));
    EXPECT(is(244 /* GetRestrained */, 0, 0, GUARD, 1.f) && is(244, 0, 0, ANNA, 0.f));
    N("actor", "setrestrained", GUARD, B(0));
    EXPECT(is(244, 0, 0, GUARD, 0.f));
    EXPECT(!N0b("actor", "isplayerteammate", ANNA) && is(454 /* GetPlayerTeammateCount */, 0, 0, PLAYER, 0.f));
    N("actor", "setplayerteammate", ANNA, B(1), B(1));
    EXPECT(N0b("actor", "isplayerteammate", ANNA) && is(453 /* GetPlayerTeammate */, 0, 0, ANNA, 1.f) && is(453, 0, 0, BORIS, 0.f) && is(454, 0, 0, PLAYER, 1.f));
    N("actor", "setplayerteammate", ANNA, B(0), B(1));
    EXPECT(!N0b("actor", "isplayerteammate", ANNA) && is(454, 0, 0, PLAYER, 0.f));
    /* values */
    EXPECT(near(N("actor", "getbaseactorvalue", ANNA, S("Health")).v.f, 100.f) && is(494 /* GetPermanentActorValue */, OSK_AV_IDX_HEALTH, 0, ANNA, 100.f));
    N("actor", "modactorvalue", ANNA, S("Magicka"), F(25.f));
    EXPECT(near(N("actor", "getactorvalue", ANNA, S("Magicka")).v.f, 75.f));
    N("actor", "forceactorvalue", ANNA, S("Magicka"), F(33.f));
    EXPECT(near(N("actor", "getactorvalue", ANNA, S("Magicka")).v.f, 33.f));
    N("actor", "damageactorvalue", ANNA, S("Health"), F(50.f)), N("actor", "damageactorvalue", ANNA, S("Stamina"), F(20.f));
    EXPECT(is(430 /* GetHealthPercentage */, 0, 0, ANNA, 0.5f) && is(128 /* GetStaminaPercentage */, 0, 0, ANNA, 0.75f) && is(430, 0, 0, BORIS, 1.f));
    CALL0("actor", "resethealthandlimbs", ANNA);
    EXPECT(is(430, 0, 0, ANNA, 1.f));
    N("game", "advanceskill", 0, S("OneHanded"), F(12.f));
    EXPECT(H.a == 6 && H.f == 12.f);
    const u32 op = H.b;
    N("game", "incrementskillby", 0, S("Sneak"), I(3));
    EXPECT(H.a == 15 && H.f == 3.f && H.b != op);
    CALL("game", "incrementskill", 0, S("Alchemy"));
    EXPECT(H.a == 16 && H.f == 1.f);
    /* what it knows and holds */
    EXPECT(Nb("actor", "hasspell", ANNA, O(SPELL)) && !Nb("actor", "hasspell", ANNA, O(SPELL_B)));
    EXPECT(Nb("actor", "addspell", ANNA, O(SPELL_B), B(0)) && Nb("actor", "hasspell", ANNA, O(SPELL_B)) && is(264, SPELL_B, 0, ANNA, 1.f));
    EXPECT(Nb("actor", "removespell", ANNA, O(SPELL_B)) && !Nb("actor", "hasspell", ANNA, O(SPELL_B)) && is(264, SPELL_B, 0, ANNA, 0.f));
    Nb("actor", "addspell", PLAYER, O(SPELL_B), B(0));
    EXPECT(H.spell == 1 && H.a == SPELL_B);
    EXPECT(!is(378, SHOUT, 0, ANNA, 1.f) && Nb("actor", "addshout", ANNA, O(SHOUT)) && is(378 /* HasShout */, SHOUT, 0, ANNA, 1.f));
    EXPECT(!N0u("actor", "getequippedshout", ANNA) && is(579, SHOUT, 0, ANNA, 0.f));
    N("actor", "equipshout", ANNA, O(SHOUT));
    EXPECT(N0u("actor", "getequippedshout", ANNA) == SHOUT && is(579 /* GetEquippedShout */, SHOUT, 0, ANNA, 1.f));
    EXPECT(Nb("actor", "removeshout", ANNA, O(SHOUT)) && is(378, SHOUT, 0, ANNA, 0.f));
    EXPECT(!Nb("actor", "hasperk", ANNA, O(PERKF)));
    N("actor", "addperk", ANNA, O(PERKF));
    EXPECT(Nb("actor", "hasperk", ANNA, O(PERKF)) && is(448, PERKF, 0, ANNA, 1.f) && is(448 /* HasPerk */, PERKF, 0, BORIS, 0.f));
    N("actor", "removeperk", ANNA, O(PERKF));
    EXPECT(!Nb("actor", "hasperk", ANNA, O(PERKF)));
    N("actor", "equipspell", ANNA, O(SPELL_B), I(1));
    EXPECT(N("actor", "getequippedspell", ANNA, I(1)).v.u == SPELL_B && !N("actor", "getequippedspell", ANNA, I(0)).v.u && is(570 /* HasEquippedSpell */, 1, 0, ANNA, 1.f) && is(570, 0, 0, ANNA, 0.f));
    EXPECT(is(595 /* IsCurrentSpell */, SPELL_B, 1, ANNA, 1.f) && is(595, SPELL, 1, ANNA, 0.f) && is(572 /* GetCurrentDeliveryType */, 1, 0, ANNA, 3.f) && is(571 /* GetCurrentCastingType */, 1, 0, ANNA, 2.f) && is(596 /* SpellHasKeyword */, 1, KW_FIRE, ANNA, 1.f) && is(596, 1, KW_METAL, ANNA, 0.f));
    EXPECT(is(597 /* GetEquippedItemType */, 1, 0, ANNA, 9.f) && is(101 /* IsWeaponMagicOut */, 0, 0, BORIS, 0.f));
    N("actor", "unequipspell", ANNA, O(SPELL_B), I(1));
    EXPECT(!N("actor", "getequippedspell", ANNA, I(1)).v.u && is(570, 1, 0, ANNA, 0.f));
    N("objectreference", "additem", BORIS, O(GREATSWORD), I(1), B(1)), N("actor", "equipitem", BORIS, O(GREATSWORD), B(0), B(1));
    EXPECT(Nb("actor", "isequipped", BORIS, O(GREATSWORD)) && N("actor", "getequippedweapon", BORIS, B(0)).v.u == GREATSWORD && is(182 /* GetEquipped */, GREATSWORD, 0, BORIS, 1.f) && is(182, SWORD, 0, BORIS, 0.f));
    EXPECT(is(597, 1, 0, BORIS, 5.f) && is(108 /* GetWeaponAnimType */, 0, 0, BORIS, 5.f) && is(636 /* HasTwoHandedWeaponEquipped */, 0, 0, BORIS, 1.f) && is(398 /* IsWeaponInList */, LIST_W, 0, BORIS, 0.f));
    N("actor", "unequipitem", BORIS, O(GREATSWORD), B(0), B(1));
    EXPECT(!Nb("actor", "isequipped", BORIS, O(GREATSWORD)) && is(636, 0, 0, BORIS, 0.f));
    N("objectreference", "additem", BORIS, O(SWORD), I(1), B(1)), N("actor", "equipitem", BORIS, O(SWORD), B(0), B(1));
    EXPECT(is(108, 0, 0, BORIS, 1.f) && is(636, 0, 0, BORIS, 0.f) && is(398, LIST_W, 0, BORIS, 1.f));
    EXPECT(N0u("actor", "getequippedshield", GUARD) == SHIELD && !N0u("actor", "getequippedshield", ANNA) && is(103 /* IsShieldOut */, 0, 0, GUARD, 1.f) && is(103, 0, 0, BORIS, 0.f));
    EXPECT(Nb("actor", "wornhaskeyword", ANNA, O(KW_METAL)) && !Nb("actor", "wornhaskeyword", ANNA, O(KW_FIRE)) && is(682, KW_METAL, 0, ANNA, 1.f) && is(722 /* WornApparelHasKeywordCount */, KW_METAL, 0, ANNA, 1.f) && is(722, KW_METAL, 0, GUARD, 0.f) && is(41 /* GetClothingValue */, 0, 0, ANNA, 60.f) && is(41, 0, 0, GUARD, 30.f));
    /* a fight */
    EXPECT(!N0b("actor", "isincombat", WOLF) && N0i("actor", "getcombatstate", WOLF) == 0 && !N0u("actor", "getcombattarget", WOLF));
    N("actor", "startcombat", WOLF, O(ANNA));
    EXPECT(N0b("actor", "isincombat", WOLF) && N0i("actor", "getcombatstate", WOLF) == 1 && N0u("actor", "getcombattarget", WOLF) == ANNA);
    EXPECT(is(289 /* IsInCombat */, 0, 0, WOLF, 1.f) && is(323 /* GetCombatState */, 0, 0, WOLF, 1.f) && is(513 /* IsCombatTarget */, ANNA, 0, WOLF, 1.f) && is(513, BORIS, 0, WOLF, 0.f) && is(289, 0, 0, HORSE_R, 0.f));
    EXPECT(is(707 /* GetCombatTargetHasKeyword */, KW_NPC, 0, WOLF, 1.f) && is(707, KW_METAL, 0, WOLF, 0.f) && is(416 /* GetGroupTargetCount */, 0, 0, WOLF, 1.f) && is(416, 0, 0, HORSE_R, 0.f) && is(415 /* GetGroupMemberCount */, 0, 0, WOLF, 1.f));
    CALL0("actor", "stopcombat", WOLF);
    EXPECT(!N0b("actor", "isincombat", WOLF) && is(323, 0, 0, WOLF, 0.f));
    N("actor", "startcombat", GUARD, O(PLAYER)), CALL0("actor", "stopcombatalarm", GUARD);
    EXPECT(!N0b("actor", "isincombat", GUARD));
    /* sees, notices */
    EXPECT(Nb("actor", "haslos", ANNA, O(BORIS)) && !Nb("actor", "haslos", ANNA, O(CHILD)) && is(27 /* GetLineOfSight */, BORIS, 0, ANNA, 1.f) && is(27, CHILD, 0, ANNA, 0.f));
    EXPECT(Nb("actor", "isdetectedby", ANNA, O(BORIS)) && !Nb("actor", "isdetectedby", ANNA, O(CHILD)) && is(45 /* GetDetected */, ANNA, 0, BORIS, 1.f) && is(45, ANNA, 0, CHILD, 0.f));
    EXPECT(N0i("actor", "gethighestrelationshiprank", ANNA) == 1 && N0i("actor", "getlowestrelationshiprank", ANNA) == 1);
    N("actor", "setrelationshiprank", ANNA, O(PLAYER), I(-2));
    EXPECT(N0i("actor", "getlowestrelationshiprank", ANNA) == -2 && N0i("actor", "gethighestrelationshiprank", ANNA) == 1 && is(616, 0, 0, ANNA, -2.f));
    /* standing about, on foot */
    EXPECT(N0i("actor", "getsitstate", ANNA) == 0 && N0i("actor", "getsleepstate", ANNA) == 0 && !N0b("actor", "isrunning", ANNA) && !N0b("actor", "issprinting", ANNA) && !N0b("actor", "isflying", ANNA) && N0i("actor", "getflyingstate", ANNA) == 0 && !N0b("actor", "isonmount", ANNA));
    EXPECT(N0b("actor", "isinkillmove", WOLF) && !N0b("actor", "isinkillmove", ANNA) && !N0b("actor", "iscommandedactor", ANNA) && !N0b("actor", "isarrested", ANNA) && !N0b("actor", "isbleedingout", ANNA));
    osk_quest_actor_bleedout(W.qs, GUARD);
    EXPECT(N0b("actor", "isbleedingout", GUARD) && is(580, 0, 0, GUARD, 1.f));
    { /* SetNoBleedoutRecovery: down until the script lets him up (Reachwater Rock's brothers, the last of the civil war) */
        u32 who[4];
        N("actor", "setnobleedoutrecovery", GUARD, B(1));
        for (int i = 0; i < 8; i++) tick(4.f);
        EXPECT(N0b("actor", "isbleedingout", GUARD) && osk_quest_bleeding_list(W.qs, who, 4) == 1 && who[0] == GUARD);
        N("actor", "setnobleedoutrecovery", GUARD, B(0));
        EXPECT(!N0b("actor", "isbleedingout", GUARD) && !osk_quest_bleeding_list(W.qs, who, 4));
        N("actor", "setnobleedoutrecovery", GUARD, B(1));
        EXPECT(!N0b("actor", "isbleedingout", GUARD)); /* an old bleedout does not come back */
        N("actor", "setnobleedoutrecovery", GUARD, B(0));
    }
    N("actor", "setvoicerecoverytime", PLAYER, F(10.f));
    tick(4.f);
    EXPECT(fabsf(N0f("actor", "getvoicerecoverytime", PLAYER) - 6.f) < 0.2f && N0f("actor", "getvoicerecoverytime", ANNA) == 0.f);
    N("actor", "setplayercontrols", HORSE_R, B(1));
    EXPECT(N0b("actor", "getplayercontrols", HORSE_R) && !N0b("actor", "getplayercontrols", ANNA));
    N("actor", "setforcedlandingmarker", WOLF, O(CRATE));
    EXPECT(N0u("actor", "getforcedlandingmarker", WOLF) == CRATE && !N0u("actor", "getforcedlandingmarker", ANNA));
    osk_quest_set_last_horse(W.qs, HORSE_R);
    EXPECT(N0b("actor", "isplayerslastriddenhorse", HORSE_R) && !N0b("actor", "isplayerslastriddenhorse", WOLF) && is(339, 0, 0, HORSE_R, 1.f) && is(282 /* IsHorseStolen */, 0, 0, HORSE_R, 0.f));
    N("objectreference", "setactorowner", HORSE_R, O(NPC_BORIS));
    EXPECT(is(282, 0, 0, HORSE_R, 1.f) && is(282, 0, 0, WOLF, 0.f));
    osk_quest_set_talking(W.qs, ANNA);
    EXPECT(N0u("actor", "getdialoguetarget", ANNA) == PLAYER && !N0u("actor", "getdialoguetarget", BORIS) && N0b("objectreference", "isindialoguewithplayer", ANNA) && !N0b("objectreference", "isindialoguewithplayer", BORIS));
    osk_quest_set_talking(W.qs, 0);
    EXPECT(!N0u("actor", "getdialoguetarget", ANNA) && !N0u("actor", "getcurrentpackage", ANNA));
    /* dying */
    EXPECT(!N0b("actor", "isdead", BORIS) && N0i("actorbase", "getdeadcount", NPC_BORIS) == 0 && is(361 /* GetTimeDead */, 0, 0, BORIS, 0.f));
    N("actor", "kill", BORIS, O(PLAYER));
    EXPECT(N0b("actor", "isdead", BORIS) && N0u("actor", "getkiller", BORIS) == PLAYER && N0i("actorbase", "getdeadcount", NPC_BORIS) == 1 && is(84 /* GetDeadCount */, NPC_BORIS, 0, PLAYER, 1.f) && is(84, NPC_ANNA, 0, PLAYER, 0.f));
    osk_quest_wait(W.qs, 3.f);
    EXPECT(cond(361, 0, 0, BORIS, 0, OSK_COND_GE, 2.9f, NULL) && cond(361, 0, 0, BORIS, 0, OSK_COND_LE, 3.1f, NULL));
    CALL0("actor", "resurrect", BORIS);
    EXPECT(!N0b("actor", "isdead", BORIS) && is(46, 0, 0, BORIS, 0.f));
    N("actor", "killsilent", WOLF, O(0)); /* (invulnerable, see above) */
    EXPECT(!N0b("actor", "isdead", WOLF));
    N("actorbase", "setinvulnerable", NPC_WOLF, B(0));
    N("actor", "killsilent", WOLF, O(0));
    EXPECT(N0b("actor", "isdead", WOLF));
    N("actorbase", "setessential", NPC_ANNA, B(1));
    N("actor", "kill", ANNA, O(PLAYER));
    N("actor", "kill", CHILD, O(PLAYER));
    EXPECT(!N0b("actor", "isdead", ANNA) && !N0b("actor", "isdead", CHILD));
    /* the encounter's level when the game does not say: the player's 20 by fLeveledActorMult*: easy a third, ... */
    static const s32 enc[5] = {6, 13, 20, 25, 20};
    for (s32 i = 0; i < 5; i++) EXPECT(N("objectreference", "calculateencounterlevel", CRATE, I(i)).v.i == enc[i]);
    G.level[0] = 1;
    EXPECT(N("objectreference", "calculateencounterlevel", CRATE, I(0)).v.i == 1); /* never 0 */
    world_close(&W);
}
static void town_game(void) { /* what natives ask of the rest of the game */
    town_open();
    EXPECT(N0b("game", "isfasttravelenabled", 0));
    N("game", "enablefasttravel", 0, B(0));
    EXPECT(!N0b("game", "isfasttravelenabled", 0));
    N("game", "enablefasttravel", 0, B(1));
    EXPECT(N0b("game", "isfasttravelenabled", 0));
    N("game", "fasttravel", 0, O(CHAIR));
    EXPECT(H.moved == 1 && H.f == 200.f && H.a == CELL);
    N("game", "setbeastform", 0, B(1));
    EXPECT(G.action[OSK_QDO_BEAST_FORM] == 1);
    EXPECT(N0u("game", "getplayergrabbedref", 0) == GEM && is(463 /* IsPlayerGrabbedRef */, GEM, 0, PLAYER, 1.f) && is(463, CRATE, 0, PLAYER, 0.f));
    N("game", "setplayeraidriven", 0, B(1)), CALL0("game", "forcethirdperson", 0);
    EXPECT(H.driven == 1 && H.camera == 3);
    N("game", "setplayeraidriven", 0, B(0)), CALL0("game", "forcefirstperson", 0);
    EXPECT(H.driven == 0 && H.camera == 1);
    /* saved while a scene walks the player, loaded after: the scene has them again (Helgen's roll call) */
    N("game", "setplayeraidriven", 0, B(1));
    const u32 walked = osk_quest_save(W.qs, s_blob, sizeof s_blob);
    N("game", "setplayeraidriven", 0, B(0));
    EXPECT(walked && !osk_quest_load(W.qs, s_blob, walked) && H.driven == 1 && osk_quest_player_ai_driven(W.qs));
    N("game", "setplayeraidriven", 0, B(0));
    N("game", "fadeoutgame", 0, B(1), B(1), F(0), F(2.f), B(0));
    EXPECT(H.fade == 1 && H.f == 2.f);
    N("game", "shakecamera", 0, O(0), F(0.4f), F(1.f));
    EXPECT(H.shake == 1 && near(H.f, 0.4f));
    CALL("debug", "notification", 0, S("Hello")), CALL("debug", "messagebox", 0, S("Hello"));
    EXPECT(H.note == 1 && H.box == 1);
    /* the sky */
    EXPECT(N0u("weather", "getcurrentweather", 0) == WEATHER && near(N0f("weather", "getcurrentweathertransition", 0), 0.25f) && N("weather", "findweather", 0, I(1)).v.u == WEATHER && !N("weather", "findweather", 0, I(3)).v.u);
    EXPECT(is(267 /* IsCloudy */, 0, 0, PLAYER, 1.f) && is(148 /* GetCurrentWeatherPercent */, 0, 0, PLAYER, 0.25f));
    s_weather = WEATHER + 0x1000;
    EXPECT(is(267, 0, 0, PLAYER, 0.f));
    N("weather", "forceactive", WEATHER, B(0));
    EXPECT(H.weather[1] == 1 && H.a == WEATHER);
    N("weather", "setactive", WEATHER, B(0), B(0));
    EXPECT(H.weather[2] == 1);
    CALL0("weather", "releaseoverride", 0);
    EXPECT(H.weather[0] == 1);
    /* pictures and sounds */
    N("imagespacemodifier", "apply", SHADER, F(0.5f));
    EXPECT(H.imod[1] == 1 && H.a == SHADER && H.f == 0.5f);
    CALL0("imagespacemodifier", "remove", SHADER), N("imagespacemodifier", "popto", SHADER, O(EFFECT), F(1.f));
    EXPECT(H.imod[2] == 1 && H.imod[3] == 1 && H.b == EFFECT);
    N("imagespacemodifier", "applycrossfade", SHADER, F(3.f)), N("imagespacemodifier", "removecrossfade", 0, F(2.f));
    EXPECT(H.imod[4] == 1 && H.imod[5] == 1 && H.f == 2.f);
    CALL0("musictype", "add", MESG), CALL0("musictype", "remove", MESG);
    EXPECT(H.music[1] == 1 && H.music[0] == 1 && H.a == MESG);
    EXPECT(N("sound", "play", SOUND, O(ANNA)).v.i == 31 && H.sound == 1 && H.a == SOUND && H.b == ANNA);
    N("sound", "stopinstance", 0, I(31));
    EXPECT(H.sound == 11 && H.a == 31);
    N("visualeffect", "play", SHADER, O(ANNA), F(4.f), O(0));
    EXPECT(H.visual == 1 && H.b == ANNA && H.f == 4.f);
    {
        u32 on[4], what[4], to[4];
        f32 left[4];
        EXPECT(osk_quest_visuals(W.qs, on, what, to, left, 4) == 1 && on[0] == ANNA && what[0] == SHADER && to[0] == 0 && near(left[0], 4.f));
        N("visualeffect", "play", SHADER, O(ANNA), F(-1.f), O(0x14));
        EXPECT(osk_quest_visuals(W.qs, on, what, to, left, 4) == 1 && to[0] == 0x14 && left[0] < 0.f);
        N("visualeffect", "play", SHADER, O(ANNA), F(4.f), O(0x14));
        osk_quest_sys_update(W.qs, 5.f, 0);
        EXPECT(osk_quest_visuals(W.qs, on, what, to, left, 4) == 0);
        H.visual = 1;
    }
    N("visualeffect", "stop", SHADER, O(ANNA));
    EXPECT(H.visual == 2 && H.f == 0.f);
    OskScriptStats st;
    osk_script_stats(W.vm, &st);
    EXPECT(!st.unbound_native_calls && !st.errors);
    world_close(&W);
}

/* The same with the alias flag, a quest, a name (CIS2), an event's or a conversation's context. */
static f32 value_of(u32 func, u32 p1, u32 p2, u32 subj, u32 flags, u32 quest, u32 str) { /* by halving: what the comparison says */
    OskRecCond *c = &s_cond[0];
    memset(c, 0, sizeof *c);
    c->func = (u16)func, c->param1 = p1, c->param2 = p2, c->param3 = -1, c->flags = (u8)flags, c->str = str, c->op = OSK_COND_LE;
    const OskCondCtx ctx = {.quest = quest, .subject = subj, .target = PLAYER};
    const OskRecCondRef r = {0, 1};
    f32 lo = -65536.f, hi = 65536.f;
    for (int i = 0; i < 60; i++) {
        const f32 m = c->value.f = 0.5f * (lo + hi);
        if (osk_quest_cond_eval(W.qs, r, &ctx)) hi = m; else lo = m;
    }
    return hi;
}
static f32 val(u32 func, u32 p1, u32 p2, u32 subj) { return value_of(func, p1, p2, subj, 0, 0, 0); }
static int ia(u32 func, u32 p1, u32 p2, u32 subj, f32 v) { /* alias parameters of Q_LIFE */
    OskRecCond *c = &s_cond[0];
    memset(c, 0, sizeof *c);
    c->func = (u16)func, c->param1 = p1, c->param2 = p2, c->param3 = -1, c->flags = OSK_COND_F_USE_ALIASES, c->value.f = v;
    const OskCondCtx ctx = {.quest = Q_LIFE, .subject = subj, .target = PLAYER};
    const OskRecCondRef r = {0, 1};
    return osk_quest_cond_eval(W.qs, r, &ctx);
}
static struct { u32 func, ref, p1, p2; f32 v; } s_ask; /* the one question the game answers */
static int t_condition(void *u, u32 func, u32 ref, u32 p1, u32 p2, f32 *v) {
    (void)u;
    if (func != s_ask.func || ref != s_ask.ref || p1 != s_ask.p1 || p2 != s_ask.p2) return 0;
    *v = s_ask.v;
    return 1;
}
static u32 s_torch; /* who carries one */
static s32 t_eqtype(void *u, u32 actor, int hand) { (void)u; return actor == s_torch && !hand ? 11 : -1; }
static u32 s_fight; /* whose attack the game reports */
static int t_attack(void *u, u32 func, u32 ref, u32 p1, u32 p2, f32 *v) { (void)u, (void)p1, (void)p2; if (func != 574 || ref != s_fight) return 0; *v = 2.f; return 1; }
static void town_conditions(void) {
    town_open();
    OskQuestCallbacks cb;
    osk_quest_sys_get_callbacks(W.qs, &cb);
    cb.equipped_type = t_eqtype, s_torch = 0;
    osk_quest_sys_set_callbacks(W.qs, &cb);
    /* clocks */
    const f32 h0 = val(18 /* GetCurrentTime */, 0, 0, 0), d0 = val(170 /* GetDayOfWeek */, 0, 0, 0);
    EXPECT(h0 >= 0.f && h0 < 24.f && near(h0, (f32)((osk_quest_game_days(W.qs) - floor(osk_quest_game_days(W.qs))) * 24.0)));
    osk_quest_wait(W.qs, 2.f);
    EXPECT(fabsf(val(18, 0, 0, 0) - fmodf(h0 + 2.f, 24.f)) < 0.01f);
    osk_quest_wait(W.qs, 22.f);
    EXPECT(fabsf(val(18, 0, 0, 0) - h0) < 0.01f && val(170, 0, 0, 0) == fmodf(d0 + 1.f, 7.f));
    osk_quest_wait(W.qs, 24.f * 6.f);
    EXPECT(val(170, 0, 0, 0) == d0);
    EXPECT(near(val(716 /* GetRealHoursPassed */, 0, 0, PLAYER), 12.5f));
    osk_quest_sys_update(W.qs, 0.03f, 0);
    EXPECT(fabsf(val(12 /* GetSecondsPassed */, 0, 0, 0) - 0.03f) < 1e-4f);
    osk_quest_sys_update(W.qs, 0.05f, 0);
    EXPECT(fabsf(val(12, 0, 0, 0) - 0.05f) < 1e-4f);
    EXPECT(is(36 /* MenuMode */, 0, 0, 0, 0.f));
    osk_script_set_menu_mode(W.vm, 1);
    EXPECT(is(36, 0, 0, 0, 1.f));
    osk_script_set_menu_mode(W.vm, 0);
    int below = 0, out = 0;
    for (int i = 0; i < 400; i++) below += cond(77 /* GetRandomPercent */, 0, 0, 0, 0, OSK_COND_LT, 25.f, NULL), out += !cond(77, 0, 0, 0, 0, OSK_COND_LE, 99.f, NULL) || !cond(77, 0, 0, 0, 0, OSK_COND_GE, 0.f, NULL);
    EXPECT(!out && below > 60 && below < 140); /* a quarter of the time */
    /* sleep */
    EXPECT(is(175 /* IsPCSleeping */, 0, 0, PLAYER, 0.f) && is(265 /* IsTimePassing */, 0, 0, PLAYER, 0.f));
    osk_quest_sleep(W.qs, 24.f);
    EXPECT(is(175, 0, 0, PLAYER, 1.f) && is(265, 0, 0, PLAYER, 1.f));
    tick(0.2f);
    EXPECT(is(175, 0, 0, PLAYER, 0.f) && is(265, 0, 0, PLAYER, 0.f));
    /* quests: running, done */
    EXPECT(is(56 /* GetQuestRunning */, Q_LIFE, 0, 0, 0.f) && is(543 /* GetQuestCompleted */, Q_LIFE, 0, 0, 0.f) && osk_quest_start(W.qs, Q_LIFE));
    EXPECT(is(56, Q_LIFE, 0, 0, 1.f) && is(56, Q_OTHER, 0, 0, 0.f) && is(58 /* GetStage */, Q_LIFE, 0, 0, 0.f) && osk_quest_set_stage(W.qs, Q_LIFE, 20) && is(58, Q_LIFE, 0, 0, 20.f) && is(59 /* GetStageDone */, Q_LIFE, 20, 0, 1.f) && is(59, Q_LIFE, 10, 0, 0.f));
    /* who: the subject, its alias, its kind */
    EXPECT(ia(566 /* GetIsAliasRef */, 0, 0, ANNA, 1.f) && ia(566, 0, 0, BORIS, 0.f) && ia(566, 2, 0, ANNA, 0.f) && is(72 /* GetIsID */, NPC_ANNA, 0, ANNA, 1.f) && is(72, NPC_ANNA, 0, BORIS, 0.f) && is(136 /* GetIsReference */, ANNA, 0, ANNA, 1.f) && is(136, ANNA, 0, BORIS, 0.f));
    EXPECT(is(414 /* Exists */, ANNA, 0, BORIS, 1.f) && is(414, ANNA, 0, 0, 0.f) && is(414, ANNA, 0, ANNA, 0.f) && is(726 /* DoesNotExist */, 0, 0, 0, 1.f) && is(726, 0, 0, ANNA, 0.f));
    EXPECT(is(372 /* IsInList */, LISTF, 0, ANNA, 1.f) && is(372, LISTF, 0, CRATE, 1.f) && is(372, LISTF, 0, BORIS, 0.f));
    /* the Creation Kit's numbers: 4 door, 12 weapon, 13 NPC, 15 spell, 22 furniture */
    EXPECT(is(432 /* GetIsObjectType */, 4, 0, DOOR_R, 1.f) && is(432, 22, 0, CHAIR, 1.f) && is(432, 13, 0, ANNA, 1.f) && is(432, 12, 0, SWORD_R, 1.f) && is(432, 4, 0, CHAIR, 0.f));
    EXPECT(is(247 /* GetIsUsedItemType */, 12, 0, SWORD, 1.f) && is(247, 15, 0, SPELL, 1.f) && is(247, 12, 0, SPELL, 0.f) && is(246 /* GetIsUsedItem */, SWORD, 0, SWORD, 1.f) && is(246, LIST_W, 0, SWORD_R, 1.f) && is(246, HELM, 0, SWORD, 0.f));
    EXPECT(is(479 /* GetIsUsedItemEquipType */, EQ_RIGHT, 0, SWORD, 1.f) && is(479, EQ_RIGHT, 0, GREATSWORD, 0.f) && is(479, EQ_RIGHT, 0, HELM, 0.f) && is(109 /* IsWeaponSkillType */, 6, 0, SWORD_R, 1.f) && is(109, 7, 0, SWORD_R, 0.f) && is(109, 6, 0, CRATE, 0.f));
    EXPECT(is(487 /* IsCarryable */, 0, 0, SWORD_R, 1.f) && is(487, 0, 0, CHAIR, 0.f) && is(721 /* IsPoison */, 0, 0, POISON, 1.f) && is(721, 0, 0, SWORD, 0.f));
    EXPECT(is(659 /* EPTemperingItemIsEnchanted */, 0, 0, SWORD, 1.f) && is(659, 0, 0, GREATSWORD, 0.f) && is(659, 0, 0, HELM, 0.f) && is(660 /* EPTemperingItemHasKeyword */, KW_METAL, 0, HELM, 1.f) && is(660, KW_FIRE, 0, HELM, 0.f) && is(660, KW_METAL, 0, SHIELD, 0.f));
    EXPECT(is(693 /* EPMagic_SpellHasKeyword */, KW_FIRE, 0, SPELL_B, 1.f) && is(693, KW_METAL, 0, SPELL_B, 0.f) && is(693, KW_FIRE, 0, SPELL, 0.f) && is(696 /* EPMagic_SpellHasSkill */, 20, 0, SPELL_B, 1.f) && is(696, 22, 0, SPELL_B, 0.f) && is(696, 22, 0, SPELL, 1.f));
    EXPECT(is(713 /* SpellHasCastingPerk */, PERKF, 0, SPELL, 1.f) && is(713, PERKF, 0, SPELL_B, 0.f) && is(713, KW_FIRE, 0, SPELL, 0.f));
    /* the player's race and sex, and who shares them */
    EXPECT(is(130 /* GetPCIsRace */, RACE_MAN, 0, 0, 1.f) && is(131 /* GetPCIsSex */, 0, 0, 0, 1.f) && is(134 /* SameRaceAsPC */, 0, 0, ANNA, 1.f) && is(134, 0, 0, WOLF, 0.f) && is(135 /* SameSexAsPC */, 0, 0, BORIS, 1.f) && is(135, 0, 0, ANNA, 0.f));
    osk_quest_set_player_race(W.qs, RACE_WOLF, 1);
    EXPECT(is(130, RACE_MAN, 0, 0, 0.f) && is(130, RACE_WOLF, 0, 0, 1.f) && is(131, 1, 0, 0, 1.f) && is(134, 0, 0, ANNA, 0.f) && is(134, 0, 0, WOLF, 1.f) && is(135, 0, 0, ANNA, 1.f) && is(135, 0, 0, BORIS, 0.f));
    osk_quest_set_player_race(W.qs, 0, 0);
    EXPECT(is(228 /* GetIsClassDefault */, CLASS_A, 0, PLAYER, 1.f) && is(228, CLASS_B, 0, PLAYER, 0.f) && is(715 /* IsUndead */, 0, 0, WOLF, 1.f) && is(715, 0, 0, ANNA, 0.f));
    EXPECT(is(618 /* HasFamilyRelationshipAny */, 0, 0, ANNA, 1.f) && is(618, 0, 0, GUARD, 0.f) && is(261 /* HasParentRelationship */, BORIS, 0, ANNA, 1.f) && is(261, ANNA, 0, BORIS, 0.f));
    /* conversation */
    EXPECT(is(50 /* GetTalkedToPC */, 0, 0, ANNA, 0.f) && is(172 /* GetTalkedToPCParam */, ANNA, 0, 0, 0.f) && is(141 /* IsTalking */, 0, 0, ANNA, 0.f) && is(116 /* IsIntimidatedbyPlayer */, 0, 0, ANNA, 0.f));
    osk_quest_note_dialogue(W.qs, ANNA, 0x9000), osk_quest_set_talking(W.qs, ANNA);
    EXPECT(is(50, 0, 0, ANNA, 1.f) && is(50, 0, 0, BORIS, 0.f) && is(172, ANNA, 0, BORIS, 1.f) && is(172, BORIS, 0, ANNA, 0.f) && ia(172, 0, 0, 0, 1.f) && ia(172, 4, 0, 0, 0.f) && is(141, 0, 0, ANNA, 1.f) && is(141, 0, 0, BORIS, 0.f));
    osk_quest_set_talking(W.qs, 0);
    for (u32 i = 0; i < 2; i++) { /* IsInDialogueWithPlayer: the one the conversation is with */
        memset(&s_cond[0], 0, sizeof s_cond[0]);
        s_cond[0].func = 249, s_cond[0].value.f = 1.f, s_cond[0].param3 = -1;
        const OskCondCtx ctx = {.quest = Q_LIFE, .subject = i ? BORIS : ANNA, .target = PLAYER, .dialogue_actor = ANNA};
        const OskRecCondRef r = {0, 1};
        EXPECT(osk_quest_cond_eval(W.qs, r, &ctx) == !i);
    }
    N("actor", "setintimidated", ANNA, B(1));
    EXPECT(is(116, 0, 0, ANNA, 1.f) && is(116, 0, 0, BORIS, 0.f));
    /* where */
    EXPECT(is(67 /* GetInCell */, CELL, 0, ANNA, 1.f) && is(67, CELL2, 0, ANNA, 0.f) && is(67, CELL, 0, EXT, 0.f) && is(230 /* GetInCellParam */, CELL2, CHILD, 0, 1.f) && is(230, CELL2, ANNA, 0, 0.f));
    EXPECT(is(300 /* IsInInterior */, 0, 0, ANNA, 1.f) && is(300, 0, 0, EXT, 0.f) && is(310 /* GetInWorldspace */, WORLD, 0, EXT, 1.f) && is(310, WORLD, 0, ANNA, 0.f));
    EXPECT(is(359 /* GetInCurrentLoc */, TOWN, 0, ANNA, 1.f) && is(359, HOLD, 0, ANNA, 1.f) && is(359, TOWN, 0, CHILD, 0.f) && is(359, FAR, 0, ANNA, 0.f) && ia(360 /* GetInCurrentLocAlias */, 1, 0, ANNA, 1.f) && ia(360, 1, 0, CHILD, 0.f));
    EXPECT(is(444 /* GetInCurrentLocFormList */, LIST_LOC, 0, ANNA, 1.f) && is(444, LIST_LOC, 0, CHILD, 1.f) && is(444, LIST_LOC, 0, EXT, 0.f) && is(565 /* GetIsEditorLocation */, TOWN, 0, ANNA, 1.f) && is(565, HOLD, 0, ANNA, 1.f /* a place within it: the bounties' Jarl lives in the Hold's city */) && is(565, FAR, 0, ANNA, 0.f) && ia(567 /* GetIsEditorLocAlias */, 1, 0, ANNA, 1.f) && ia(567, 1, 0, CHILD, 0.f));
    EXPECT(is(180 /* HasSameEditorLocAsRef */, BORIS, 0, ANNA, 1.f) && is(180, CHILD, 0, ANNA, 0.f) && is(180, CHILD, KW_LINK, ANNA, 1.f) /* both in the hold */ && is(180, EXT, KW_LINK, ANNA, 0.f));
    EXPECT(ia(181 /* HasSameEditorLocAsRefAlias */, 4, 0, ANNA, 1.f) && ia(181, 3, 0, ANNA, 0.f) && ia(181, 3, KW_LINK, ANNA, 1.f));
    EXPECT(is(603 /* IsInSameCurrentLocAsRef */, BORIS, 0, ANNA, 1.f) && is(603, CHILD, 0, ANNA, 0.f) && is(603, CHILD, KW_LINK, ANNA, 1.f) && ia(604 /* IsInSameCurrentLocAsRefAlias */, 4, 0, ANNA, 1.f) && ia(604, 3, 0, ANNA, 0.f) && ia(604, 3, KW_LINK, ANNA, 1.f));
    N("objectreference", "moveto", CRATE, O(CHILD), F(0), F(0), F(0), B(1)); /* where it is now, not where it was put */
    EXPECT(is(180, CRATE, 0, ANNA, 1.f) && is(67, CELL2, 0, CRATE, 1.f));
    N("objectreference", "reset", CRATE, O(0));
    EXPECT(is(562 /* LocationHasKeyword */, KW_TOWN, 0, ANNA, 1.f) && is(562, KW_TOWN, 0, CHILD, 0.f) && is(562, KW_LINK, 0, HOLD, 1.f) && is(562, KW_LINK, 0, TOWN, 0.f) && ia(610 /* LocAliasHasKeyword */, 1, KW_TOWN, 0, 1.f) && ia(610, 1, KW_LINK, 0, 0.f));
    EXPECT(is(561 /* HasRefType */, RT_BOSS, 0, BORIS, 1.f) && is(561, RT_BOSS, 0, ANNA, 0.f) && is(561, RT_CHEST, 0, CRATE, 1.f) && is(563 /* LocationHasRefType */, RT_BOSS, 0, TOWN, 1.f) && is(563, RT_BOSS, 0, DEEP, 0.f) && ia(605 /* LocAliasIsLocation */, 1, TOWN, 0, 1.f) && ia(605, 1, DEEP, 0, 0.f));
    EXPECT(is(625 /* IsLocationLoaded */, TOWN, 0, 0, 1.f) && is(625, HOLD, 0, 0, 1.f) && is(625, FAR, 0, 0, 0.f) && ia(626 /* IsLocAliasLoaded */, 1, 0, 0, 1.f));
    osk_quest_sys_set_player_location(W.qs, FAR);
    EXPECT(ia(626, 1, 0, 0, 0.f) && is(625, FAR, 0, 0, 1.f));
    osk_quest_sys_set_player_location(W.qs, TOWN);
    EXPECT(is(250 /* GetLocationCleared */, TOWN, 0, 0, 0.f) && ia(598 /* GetLocationAliasCleared */, 1, 0, 0, 0.f));
    N("location", "setcleared", TOWN, B(1)), N("location", "setkeyworddata", TOWN, O(KW_LINK), F(3.5f));
    EXPECT(is(250, TOWN, 0, 0, 1.f) && is(250, DEEP, 0, 0, 0.f) && ia(598, 1, 0, 0, 1.f) && is(606 /* GetKeywordDataForLocation */, TOWN, KW_LINK, 0, 3.5f) && is(606, TOWN, KW_TOWN, 0, 0.f) && is(606, DEEP, KW_LINK, 0, 0.f) && ia(608 /* GetKeywordDataForAlias */, 1, KW_LINK, 0, 3.5f) && ia(608, 3, KW_LINK, 0, 0.f));
    EXPECT(is(592 /* GetRefTypeAliveCount */, TOWN, RT_BOSS, 0, 2.f) && is(591 /* GetRefTypeDeadCount */, TOWN, RT_BOSS, 0, 0.f) && ia(601 /* GetLocAliasRefTypeAliveCount */, 1, RT_BOSS, 0, 2.f) && ia(600 /* GetLocAliasRefTypeDeadCount */, 1, RT_BOSS, 0, 0.f));
    /* near, far, above; the links; the list of furniture */
    EXPECT(fabsf(val(99 /* GetHeadingAngle */, BORIS, 0, ANNA)) < 1e-2f && near(val(99, GUARD, 0, BORIS), 90.f) && near(val(99, ANNA, 0, BORIS), -90.f) && near(val(584 /* GetRelativeAngle */, BORIS, 'Z', ANNA), 90.f) && near(val(584, ANNA, 'Z', BORIS), -90.f) && is(584, GUARD, 'Z', BORIS, 0.f));
    EXPECT(is(577 /* IsCloserToAThanB */, ANNA, GUARD, PLAYER, 1.f) && is(577, GUARD, ANNA, PLAYER, 0.f) && is(639 /* GetWithinDistance */, BORIS, 100, ANNA, 1.f) && is(639, BORIS, 99, ANNA, 0.f) && is(639, CHILD, 9999, ANNA, 0.f) && is(720 /* GetTargetHeight */, GUARD, 0, ANNA, 64.f) && is(720, ANNA, 0, GUARD, -64.f));
    EXPECT(is(362 /* HasLinkedRef */, KW_LINK, 0, ANNA, 1.f) && is(362, KW_FIRE, 0, ANNA, 0.f) && is(362, KW_LINK, 0, BORIS, 0.f) && is(650 /* IsLinkedTo */, BORIS, KW_LINK, ANNA, 1.f) && is(650, BORIS, 0, ANNA, 0.f) && is(650, CRATE, 0, ANNA, 1.f) && ia(650, 4, KW_LINK, ANNA, 1.f) && ia(650, 3, KW_LINK, ANNA, 0.f));
    /* ownership of cells, things taken, notes, words, a wound that cannot be healed */
    EXPECT(is(280 /* IsCellOwner */, CELL, NPC_ANNA, 0, 0.f));
    N("cell", "setactorowner", CELL, O(NPC_ANNA));
    EXPECT(is(280, CELL, NPC_ANNA, 0, 1.f) && is(280, CELL, NPC_BORIS, 0, 0.f) && is(280, CELL2, NPC_ANNA, 0, 0.f));
    osk_quest_add_stolen_value(W.qs, FACTION, 30, 1), osk_quest_add_stolen_value(W.qs, FACTION, 12, 0);
    EXPECT(is(373 /* GetStolenItemValue */, FACTION, 0, 0, 30.f) && is(366 /* GetStolenItemValueNoCrime */, FACTION, 0, 0, 12.f) && is(373, FAC_PAL, 0, 0, 0.f) && is(366, FAC_PAL, 0, 0, 0.f));
    EXPECT(is(381 /* GetHasNote */, SWORD, 0, 0, 0.f) && is(493 /* PlayerKnows */, WORD, 0, 0, 0.f));
    N("objectreference", "additem", PLAYER, O(SWORD), I(1), B(1)), N("game", "teachword", 0, O(WORD));
    EXPECT(is(381, SWORD, 0, 0, 1.f) && is(381, HELM, 0, 0, 0.f) && is(493, WORD, 0, 0, 1.f));
    EXPECT(is(528 /* IsInCriticalStage */, 2, 0, BORIS, 0.f) && is(528, 0, 0, BORIS, 1.f));
    N("actor", "setcriticalstage", BORIS, I(2));
    EXPECT(is(528, 2, 0, BORIS, 1.f) && is(528, 3, 0, BORIS, 0.f) && is(528, 2, 0, ANNA, 0.f));
    /* the law */
    osk_stats_reset();
    EXPECT(is(176 /* IsPCAMurderer */, 0, 0, 0, 0.f) && is(199 /* GetPCFactionAttack */, FACTION, 0, 0, 0.f) && is(314 /* IsActorAVictim */, 0, 0, ANNA, 0.f));
    osk_quest_story_assault(W.qs, ANNA, PLAYER, 0);
    EXPECT(is(199, FACTION, 0, 0, 0.f) && is(314, 0, 0, ANNA, 0.f)); /* no crime */
    osk_quest_story_assault(W.qs, ANNA, PLAYER, 1);
    EXPECT(is(199, FACTION, 0, 0, 1.f) && is(199, FAC_PAL, 0, 0, 0.f) && is(314, 0, 0, ANNA, 1.f) && is(314, 0, 0, BORIS, 0.f));
    /* GetCrime (Actor, Crime Type 0 steal, 1 pickpocket, 2 trespass, 3 attack, 4 murder): by whom, and which */
    EXPECT(is(122 /* GetCrime */, PLAYER, 0, ANNA, 1.f) && is(122, PLAYER, 3, ANNA, 0.f) && is(122, BORIS, 0, ANNA, 0.f) && is(122, PLAYER, 0, BORIS, 0.f) && is(122, 0, 0, ANNA, 0.f));
    osk_quest_story_assault(W.qs, BORIS, PLAYER, 4);
    EXPECT(is(122, PLAYER, 3, BORIS, 1.f) && is(122, PLAYER, 0, BORIS, 0.f) && is(122, PLAYER, 0, ANNA, 1.f));
    EXPECT(is(195 /* GetPCFactionMurder */, FACTION, 0, 0, 0.f));
    osk_quest_crime_gold(W.qs, ANNA, PLAYER, FACTION, 40, 0, 0), osk_quest_crime_gold(W.qs, ANNA, PLAYER, FACTION, 100, 1, 0);
    EXPECT(is(533 /* GetInfamy */, FACTION, 0, 0, 140.f) && is(534 /* GetInfamyViolent */, FACTION, 0, 0, 100.f) && is(535 /* GetInfamyNonViolent */, FACTION, 0, 0, 40.f) && is(533, 0, 0, GUARD, 140.f) && is(533, FAC_PAL, 0, 0, 0.f) && is(534, FAC_PAL, 0, 0, 0.f) && is(535, FAC_PAL, 0, 0, 0.f));
    osk_stat_add("Murders", 1), osk_stat_add("Persuasions", 4);
    EXPECT(is(176, 0, 0, 0, 1.f) && is(315 /* GetTotalPersuasionNumber */, 0, 0, 0, 4.f));
    const char *nm = NULL;
    s32 have = 0;
    u32 st = 0;
    while (st < 200 && (osk_stat_at(st, &nm, &have) < 0 || strcmp(nm, "Persuasions"))) st++;
    EXPECT(st < 200 && is(312 /* GetPCMiscStat */, st, 0, 0, 4.f) && is(312, 9999, 0, 0, 0.f));
    osk_stats_reset();
    EXPECT(is(656 /* GetArrestedState */, 0, 0, GUARD, 0.f) && is(657 /* GetArrestingActor */, 0, 0, GUARD, 0.f));
    osk_quest_story_arrest(W.qs, GUARD, PLAYER, TOWN, 1);
    EXPECT(is(657, 0, 0, GUARD, 1.f) && is(657, 0, 0, ANNA, 0.f));
    osk_quest_set_actor_state(W.qs, BORIS, OSK_QAS_ARRESTED, 1), osk_quest_set_actor_state(W.qs, WOLF, OSK_QAS_EATEN, 1);
    EXPECT(is(656, 0, 0, BORIS, 1.f) && is(656, 0, 0, ANNA, 0.f) && is(127 /* HasBeenEaten */, 0, 0, WOLF, 1.f) && is(127, 0, 0, ANNA, 0.f));
    /* what scripts keep the player from doing */
    EXPECT(is(98 /* GetPlayerControlsDisabled */, 1, 0, 0, 0.f) && is(98, 0, 1, 0, 0.f));
    N("game", "disableplayercontrols", 0, B(1), B(0), B(0), B(0), B(0), B(0), B(0), B(0), I(0));
    EXPECT(is(98, 1, 0, 0, 1.f) && is(98, 0, 1, 0, 0.f) && is(98, 1, 1, 0, 1.f));
    N("game", "enableplayercontrols", 0, B(1), B(1), B(1), B(1), B(1), B(1), B(1), B(1), I(0));
    EXPECT(is(98, 1, 0, 0, 0.f));
    /* graph variables by name */
    N("objectreference", "setanimationvariablefloat", ANNA, S("Speed"), F(2.75f)), N("objectreference", "setanimationvariableint", ANNA, S("iPose"), I(5));
    EXPECT(near(value_of(447 /* GetGraphVariableFloat */, 0, 0, ANNA, 0, 0, s_var[0]), 2.75f) && value_of(447, 0, 0, ANNA, 0, 0, s_var[2]) < 1e-3f && value_of(447, 0, 0, BORIS, 0, 0, s_var[0]) < 1e-3f);
    EXPECT(near(value_of(675 /* GetGraphVariableInt */, 0, 0, ANNA, 0, 0, s_var[1]), 5.f) && value_of(675, 0, 0, BORIS, 0, 0, s_var[1]) < 1e-3f);
    /* in the hands */
    EXPECT(is(102 /* IsTorchOut */, 0, 0, GUARD, 0.f) && is(306 /* IsActorUsingATorch */, 0, 0, GUARD, 0.f));
    s_torch = GUARD;
    EXPECT(is(102, 0, 0, GUARD, 1.f) && is(306, 0, 0, GUARD, 1.f) && is(102, 0, 0, ANNA, 0.f) && is(306, 0, 0, ANNA, 0.f));
    /* magic on somebody */
    EXPECT(is(223 /* IsSpellTarget */, SPELL, 0, ANNA, 0.f) && is(602 /* IsWardState */, 0, 0, ANNA, 1.f) && is(602, 1, 0, ANNA, 0.f) && is(39 /* GetDisease */, 0, 0, ANNA, 0.f));
    osk_quest_magic_effect_applied_ex(W.qs, ANNA, BORIS, EFFECT, 60.f, 5.f);
    N("actor", "addspell", ANNA, O(PLAGUE), B(0));
    EXPECT(is(223, SPELL, 0, ANNA, 1.f) && is(223, SPELL_B, 0, ANNA, 0.f) && is(223, SPELL, 0, BORIS, 0.f) && is(39, 0, 0, ANNA, 1.f) && is(39, 0, 0, BORIS, 0.f));
    N("actor", "removespell", ANNA, O(PLAGUE));
    EXPECT(is(39, 0, 0, ANNA, 0.f));
    tick(61.f);
    EXPECT(is(223, SPELL, 0, ANNA, 0.f)); /* it wore off */
    /* somewhere it should not be, for as long as it stays in that cell; the last idle */
    EXPECT(is(145 /* IsTrespassing */, 0, 0, BORIS, 0.f) && is(450 /* IsLastIdlePlayed */, IDLE_A, 0, BORIS, 0.f));
    N("actor", "sendtrespassalarm", GUARD, O(BORIS)), N("actor", "playidle", BORIS, O(IDLE_A));
    EXPECT(is(145, 0, 0, BORIS, 1.f) && is(145, 0, 0, GUARD, 0.f) && is(450, IDLE_A, 0, BORIS, 1.f) && is(450, KW_FIRE, 0, BORIS, 0.f) && is(450, IDLE_A, 0, ANNA, 0.f));
    N("objectreference", "moveto", BORIS, O(CHILD), F(0), F(0), F(0), B(1));
    EXPECT(is(145, 0, 0, BORIS, 0.f));
    N("objectreference", "reset", BORIS, O(0));
    /* bumps, falls, blows, casts */
    EXPECT(is(274 /* IsSmallBump */, 0, 0, BORIS, 0.f));
    osk_quest_actor_bumped(W.qs, BORIS, PLAYER, 1, -45.f);
    EXPECT(is(274, 0, 0, BORIS, 1.f) && is(642 /* GetLastBumpDirection */, 0, 0, BORIS, -45.f) && is(274, 0, 0, ANNA, 0.f) && is(642, 0, 0, ANNA, 0.f));
    osk_quest_actor_bumped(W.qs, BORIS, PLAYER, 0, 120.f);
    EXPECT(is(274, 0, 0, BORIS, 0.f) && is(642, 0, 0, BORIS, 120.f)); /* a large one */
    tick(6.f);
    EXPECT(is(642, 0, 0, BORIS, 0.f));
    EXPECT(is(725 /* GetKnockStateEnum */, 0, 0, BORIS, 0.f) && is(107, 0, 0, BORIS, 0.f) && is(725, 0, 0, CRATE, -1.f));
    for (int k = OSK_QKNOCK_EXPLODE; k <= OSK_QKNOCK_WAIT; k++) {
        osk_quest_actor_knocked(W.qs, BORIS, k, 2.f);
        EXPECT(is(725, 0, 0, BORIS, (f32)k) && is(107, 0, 0, BORIS, 1.f) && is(725, 0, 0, ANNA, 0.f));
    }
    osk_quest_actor_knocked(W.qs, BORIS, OSK_QKNOCK_DOWN, 1.f);
    tick(1.2f);
    EXPECT(is(725, 0, 0, BORIS, (f32)OSK_QKNOCK_GET_UP)); /* then it gets up, then it stands */
    tick(1.2f);
    EXPECT(is(725, 0, 0, BORIS, 0.f) && is(107, 0, 0, BORIS, 0.f));
    static const struct { u32 bits, on[4]; } mo[] = {{OSK_QMOT_ATTACK, {672}}, {OSK_QMOT_POWER_ATTACK, {672, 673}}, {OSK_QMOT_STAGGERED, {701}}, {OSK_QMOT_RECOILING, {702}}, {OSK_QMOT_CASTING, {632}}, {OSK_QMOT_DUAL_CASTING, {632, 627}}, {0, {0}}};
    static const u32 mc[6] = {672 /* IsAttacking */, 673 /* IsPowerAttacking */, 701 /* IsStaggered */, 702 /* IsRecoiling */, 632 /* IsCasting */, 627 /* IsDualCasting */};
    for (u32 i = 0; i < OSK_ARRAY_COUNT(mo); i++) {
        osk_quest_actor_motion(W.qs, WOLF, mo[i].bits);
        for (u32 k = 0; k < 6; k++) EXPECT(is(mc[k], 0, 0, WOLF, (f32)(mo[i].on[0] == mc[k] || mo[i].on[1] == mc[k])) && is(mc[k], 0, 0, ANNA, 0.f));
    }
    EXPECT(is(63 /* GetAttacked */, 0, 0, ANNA, 0.f) && is(508 /* GetLastHitCritical */, 0, 0, ANNA, 0.f) && is(288 /* GetFriendHit */, 0, 0, ANNA, 0.f));
    osk_quest_actor_hit_ex(W.qs, ANNA, WOLF, SWORD, 0, OSK_QHIT_CRITICAL);
    EXPECT(is(63, 0, 0, ANNA, 1.f) && is(508, 0, 0, ANNA, 1.f) && is(288, 0, 0, ANNA, 0.f) && is(63, 0, 0, BORIS, 0.f));
    osk_quest_actor_hit_ex(W.qs, ANNA, WOLF, SWORD, 0, 0);
    EXPECT(is(508, 0, 0, ANNA, 0.f));
    s_tell.what = OSK_QASK_FRIEND_HITS, s_tell.ref = ANNA, s_tell.a = 0, s_tell.v = 2.f; /* the fight's own count (osk_combat_slips) */
    EXPECT(is(288, 0, 0, ANNA, 2.f) && is(288, 0, 0, GUARD, 0.f));
    s_tell.what = 0;
    /* the group: those who fight the same one; what killed them */
    N("actor", "startcombat", WOLF, O(BORIS));
    EXPECT(is(709 /* GetCombatGroupMemberCount */, 0, 0, WOLF, 1.f) && is(709, 0, 0, HORSE_R, 0.f));
    EXPECT(is(409 /* IsKillerObject */, SWORD, 0, WOLF, 0.f));
    osk_quest_actor_hit_ex(W.qs, WOLF, PLAYER, SWORD, 0, 0);
    N("actor", "kill", WOLF, O(PLAYER));
    EXPECT(is(409, SWORD, 0, WOLF, 1.f) && is(409, HELM, 0, WOLF, 0.f) && is(409, LIST_W, 0, WOLF, 1.f) && is(409, SWORD, 0, ANNA, 0.f));
    N("actor", "kill", GUARD, O(0));
    EXPECT(is(591, TOWN, RT_BOSS, 0, 1.f) && is(592, TOWN, RT_BOSS, 0, 1.f) && ia(600, 1, RT_BOSS, 0, 1.f) && ia(601, 1, RT_BOSS, 0, 1.f));
    osk_quest_actor_killed(W.qs, ANNA, PLAYER);
    EXPECT(is(195, FACTION, 0, 0, 1.f) && is(195, FAC_PAL, 0, 0, 0.f));
    /* what only the game sees is asked of it, with the subject and both parameters; its answer is the value */
    OskQuestWorldFns wf;
    memset(&wf, 0, sizeof wf);
    wf.condition = t_condition;
    osk_quest_sys_set_world_fns(W.qs, &wf);
    static const u16 game[] = {0 /* GetWantBlocking */, 49 /* GetSleeping */, 62 /* IsRaining */, 75 /* IsSnowing */, 149 /* GetIsCurrentWeather */, 185 /* IsSwimming */, 255 /* GetOffersServicesNow */, 266 /* IsPleasant */,
        287 /* IsRunning */, 491 /* GetMapMarkerVisible */, 568 /* IsSprinting */, 569 /* IsBlocking */, 574 /* GetAttackState */};
    for (u32 i = 0; i < OSK_ARRAY_COUNT(game); i++) {
        s_ask.func = game[i], s_ask.ref = BORIS, s_ask.p1 = 0x77, s_ask.p2 = 5, s_ask.v = 3.f + (f32)i;
        EXPECT(is(game[i], 0x77, 5, BORIS, 3.f + (f32)i) && is(game[i], 0x77, 5, HORSE_R, 0.f) && is(game[i], 0x78, 5, BORIS, 0.f) && is(game[i], 0x77, 6, BORIS, 0.f));
    }
    s_fight = HORSE_R, wf.condition = t_attack;
    osk_quest_sys_set_world_fns(W.qs, &wf);
    EXPECT(is(672, 0, 0, HORSE_R, 1.f) && is(672, 0, 0, BORIS, 0.f)); /* IsAttacking follows its GetAttackState */
    world_close(&W);
}

/* ---------------------------------------------------------------- 7: packages
 * One package with the steps a test wants, on one alias of a running quest. */
typedef struct Step { u8 proc, kind, sub; u32 a; s32 b; f32 secs; u32 topic; u8 no; f32 third; /* the third number, after 0 */ u32 form; /* an object id */ u8 yes; /* so many yeses */ } Step;
static void set_work(u32 quest, u32 alias, const Step *s, u32 n, u32 flags, u32 pkdt, int in_scene) {
    Lists l;
    memset(&l, 0, sizeof l);
    OskRecPkai p;
    OskRecPkaiLeaf lf[4];
    OskRecPkaiInput in[12];
    memset(&p, 0, sizeof p), memset(lf, 0, sizeof lf), memset(in, 0, sizeof in);
    u32 ni = 0;
    for (u32 i = 0; i < n; i++) {
        lf[i].proc = s[i].proc, lf[i].branch = n > 1 ? OSK_AIBR_SEQUENCE : OSK_AIBR_ROOT, lf[i].depth = 1, lf[i].input_first = ni;
        in[ni].kind = s[i].kind, in[ni].sub = s[i].sub, in[ni].a = s[i].a, in[ni].b = s[i].b, ni++;
        if (s[i].secs > 0.f) in[ni].kind = OSK_AIIN_FLOAT, memcpy(&in[ni].a, &s[i].secs, 4), ni++;
        if (s[i].third > 0.f) in[ni++].kind = OSK_AIIN_FLOAT, in[ni].kind = OSK_AIIN_FLOAT, memcpy(&in[ni].a, &s[i].third, 4), ni++;
        if (s[i].form) in[ni].kind = OSK_AIIN_SINGLE_REF, in[ni].sub = OSK_AITGT_OBJECT_ID, in[ni++].a = s[i].form;
        if (s[i].topic) in[ni].kind = OSK_AIIN_TOPIC, in[ni++].a = s[i].topic;
        if (s[i].no) in[ni].kind = OSK_AIIN_BOOL, in[ni++].a = 0;
        for (u8 k = 0; k < s[i].yes; k++) in[ni].kind = OSK_AIIN_BOOL, in[ni++].a = 1;
        lf[i].input_count = ni - lf[i].input_first;
    }
    for (u32 i = 0; i < ni; i++) in[i].index = (u8)i;
    p.proc = s[0].proc, p.flags = (u8)flags, p.pkdt_flags = pkdt, p.quest = quest, p.month = p.day_of_week = p.hour = -1;
    p.leaves = put_list(&l, 5, lf, n), p.inputs = put_list(&l, 4, in, ni);
    static const u32 pk[] = {PK_A};
    s_t.pkai = table("PKAI", sizeof p, 1, pk, &p, l.w, l.n);
    const u32 pair[2] = {in_scene ? 1 : alias, PK_A}, key = in_scene ? (u32)SCENE_A : quest;
    const OskRecList one = {0, 1};
    s_t.qapk = in_scene ? NULL : table("QAPK", sizeof one, 1, &key, &one, pair, 2);
    s_t.scap = in_scene ? table("SCAP", sizeof one, 1, &key, &one, pair, 2) : NULL;
}
static int h_greet(void *u, u32 actor, u32 topic) { (void)u; H.a = actor, H.b = topic, H.box++; return H.note; } /* H.note: the conversation begins */
static void at_work(u32 alias, const Step *s, u32 n, u32 flags, u32 pkdt) { /* Q_LIFE runs; the package has been picked */
    set_work(Q_LIFE, alias, s, n, flags, pkdt, 0);
    town_open();
    OskQuestHooks h;
    osk_quest_sys_get_hooks(W.qs, &h);
    h.force_greet = h_greet;
    osk_quest_sys_set_hooks(W.qs, &h);
    osk_quest_start(W.qs, Q_LIFE);
}
static OskQuestAiDirective dir(u32 ref) {
    OskQuestAiDirective d;
    memset(&d, 0, sizeof d);
    osk_quest_ai_directive(W.qs, ref, &d);
    return d;
}
static f32 far_from(u32 ref, u32 to) {
    f32 a[3], b[3];
    u32 w, c;
    osk_quest_ref_position(W.qs, ref, a, &w, &c), osk_quest_ref_position(W.qs, to, b, &w, &c);
    return hypotf(a[0] - b[0], a[1] - b[1]);
}
static u32 activations(void) { OskQuestAiStats s; osk_quest_ai_stats(W.qs, &s); return s.activations; }
#define WAIT_FOR(c, most) do { for (f32 w_ = 0.f; !(c) && w_ < (most); w_ += 0.05f) tick(0.05f); EXPECT(c); } while (0)
static void town_work(void) {
    const Step ref = {0, OSK_AIIN_SINGLE_REF, OSK_AITGT_REF, 0, 0, 0.f, 0, 0, 0.f, 0}, loc = {0, OSK_AIIN_LOCATION, OSK_PLOC_NEAR_REF, 0, 0, 0.f, 0, 0, 0.f, 0};
    Step s[3];
    /* FollowTo, Find: walk to it, and that was it */
    static const struct { u8 proc; u32 to; } go[] = {{OSK_AIPROC_FOLLOW_TO, DOOR_O}, {OSK_AIPROC_FIND, CHAIR}};
    for (u32 i = 0; i < 2; i++) {
        s[0] = ref, s[0].proc = go[i].proc, s[0].a = go[i].to;
        at_work(4, s, 1, 0, 0);
        const f32 far = far_from(BORIS, go[i].to);
        EXPECT(is(161 /* GetIsCurrentPackage */, PK_A, 0, BORIS, 0.f) && is(110 /* GetCurrentAIPackage */, 0, 0, BORIS, 0.f) && is(554 /* GetActorsInHigh */, 0, 0, 0, 0.f));
        tick(1.f);
        OskQuestAiDirective d = dir(BORIS);
        EXPECT(d.proc == go[i].proc && d.kind == OSK_QAI_DIR_GOTO && !d.done && far_from(BORIS, go[i].to) < far - 20.f && far_from(BORIS, go[i].to) > 50.f);
        EXPECT(is(161, PK_A, 0, BORIS, 1.f) && is(161, PK_A, 0, ANNA, 0.f) && is(110, 0, 0, BORIS, 18.f) && is(110, 0, 0, ANNA, 0.f) && is(554, 0, 0, 0, 1.f));
        EXPECT(is(25 /* IsMoving */, 0, 0, BORIS, 1.f) && is(25, 0, 0, ANNA, 0.f) && is(704 /* IsPathing */, 0, 0, BORIS, 1.f) && is(704, 0, 0, ANNA, 0.f));
        WAIT_FOR(dir(BORIS).done, 20.f);
        EXPECT(far_from(BORIS, go[i].to) <= 128.f && is(25, 0, 0, BORIS, 0.f) && is(704, 0, 0, BORIS, 0.f));
        world_close(&W);
    }
    /* Eat, Sit, UseIdleMarker: there first, then for a while; the thing is used once */
    static const u8 use[] = {OSK_AIPROC_EAT, OSK_AIPROC_SIT, OSK_AIPROC_USE_IDLE_MARKER};
    static const f32 stay[] = {1.5f, 1.5f, 4.f};
    OskRecAiRef ar;
    memset(&ar, 0, sizeof ar);
    ar.base = B_CHAIR, ar.cell = CELL, ar.pos[1] = 200.f, ar.pos[2] = 50.f, ar.param = 4.f, ar.flags = OSK_AREF_F_IDLE_MARKER;
    static const u32 ak[] = {CHAIR};
    s_t.aref = table("AREF", sizeof ar, 1, ak, &ar, NULL, 0);
    for (u32 i = 0; i < 3; i++) {
        s[0] = ref, s[0].proc = use[i], s[0].a = CHAIR;
        at_work(4, s, 1, 0, 0);
        tick(1.f);
        const u32 before = activations();
        EXPECT(dir(BORIS).kind == OSK_QAI_DIR_USE && dir(BORIS).target == CHAIR && dir(BORIS).proc == use[i] && !dir(BORIS).done && !before && is(159 /* GetSitting */, 0, 0, BORIS, 0.f));
        WAIT_FOR(activations() == 1, 20.f);
        EXPECT(far_from(BORIS, CHAIR) <= 64.f && !dir(BORIS).done);
        if (use[i] == OSK_AIPROC_SIT) {
            EXPECT(is(159, 0, 0, BORIS, 3.f) && is(159, 0, 0, ANNA, 0.f) && is(162 /* IsCurrentFurnitureRef */, CHAIR, 0, BORIS, 1.f) && is(162, CRATE, 0, BORIS, 0.f) && is(162, CHAIR, 0, ANNA, 0.f));
            EXPECT(is(163 /* IsCurrentFurnitureObj */, B_CHAIR, 0, BORIS, 1.f) && is(163, B_DOOR, 0, BORIS, 0.f) && N0i("actor", "getsitstate", BORIS) == 3);
        }
        tick(stay[i] - 0.4f);
        EXPECT(!dir(BORIS).done);
        tick(0.8f);
        EXPECT(dir(BORIS).done && activations() == 1);
        world_close(&W);
    }
    s_t.aref = NULL;
    /* Activate: what a door does when it is used */
    s[0] = ref, s[0].proc = OSK_AIPROC_ACTIVATE, s[0].a = DOOR_R;
    at_work(4, s, 1, 0, 0);
    tick(0.5f);
    EXPECT(dir(BORIS).target == DOOR_R && dir(BORIS).kind == OSK_QAI_DIR_GOTO && !osk_quest_door_open(W.qs, DOOR_R));
    WAIT_FOR(dir(BORIS).done, 10.f);
    EXPECT(osk_quest_door_open(W.qs, DOOR_R) && activations() == 1);
    world_close(&W);
    /* Acquire: on to what is done with it */
    s[0] = ref, s[0].proc = OSK_AIPROC_ACQUIRE, s[0].a = SWORD_R, s[1] = ref, s[1].proc = OSK_AIPROC_EAT, s[1].a = CHAIR;
    at_work(4, s, 2, 0, 0);
    tick(0.3f);
    EXPECT(dir(BORIS).proc == OSK_AIPROC_EAT && dir(BORIS).target == CHAIR && !dir(BORIS).done);
    WAIT_FOR(dir(BORIS).done, 20.f);
    world_close(&W);
    /* LockDoors, UnlockDoors: those that have a lock, unless the package says no */
    static const u32 dk[] = {DOOR_R, DOOR_O};
    OskRecDoor dr[2];
    memset(dr, 0, sizeof dr);
    dr[0].cell = dr[1].cell = CELL, dr[0].flags = 0x100, dr[0].pos[1] = 100.f, dr[1].pos[1] = 400.f;
    s_t.door = table("DOOR", sizeof dr[0], 2, dk, dr, NULL, 0);
    for (u32 i = 0; i < 4; i++) {
        const int lock = i & 1, no = i > 1;
        s[0] = loc, s[0].proc = lock ? OSK_AIPROC_LOCK_DOORS : OSK_AIPROC_UNLOCK_DOORS, s[0].a = CHAIR, s[0].b = 500, s[0].no = (u8)no;
        at_work(4, s, 1, 0, 0);
        N("objectreference", "lock", DOOR_R, B(!lock), B(0));
        EXPECT(N0b("objectreference", "islocked", DOOR_R) == !lock && !N0b("objectreference", "islocked", DOOR_O));
        tick(0.5f);
        EXPECT(dir(BORIS).done && N0b("objectreference", "islocked", DOOR_R) == (no ? !lock : lock) && !N0b("objectreference", "islocked", DOOR_O));
        world_close(&W);
    }
    s_t.door = NULL;
    /* KeepAnEyeOn: stands there and looks, for good */
    s[0] = ref, s[0].proc = OSK_AIPROC_KEEP_EYE_ON, s[0].a = ANNA;
    at_work(4, s, 1, 0, 0);
    tick(15.f);
    EXPECT(dir(BORIS).proc == OSK_AIPROC_KEEP_EYE_ON && dir(BORIS).target == ANNA && !dir(BORIS).done && far_from(BORIS, ANNA) == 100.f);
    world_close(&W);
    /* DialogueActivate: uses it, two seconds; the player is spoken to about the topic */
    for (u32 i = 0; i < 2; i++) {
        s[0] = ref, s[0].proc = OSK_AIPROC_DIALOGUE_ACTIVATE, s[0].a = i ? PLAYER : CRATE, s[0].topic = 0x3333;
        at_work(4, s, 1, 0, 0);
        tick(1.f);
        EXPECT(dir(BORIS).proc == OSK_AIPROC_DIALOGUE_ACTIVATE && !dir(BORIS).done && activations() == !i && H.box == (int)i);
        if (i) EXPECT(H.a == BORIS && H.b == 0x3333);
        tick(1.5f);
        EXPECT(dir(BORIS).done && activations() == !i && H.box == (int)i);
        world_close(&W);
    }
    /* Wait, Flee */
    s[0] = loc, s[0].proc = OSK_AIPROC_WAIT, s[0].kind = OSK_AIIN_NONE, s[0].secs = 2.f;
    at_work(4, s, 1, 0, 0x100000);
    tick(1.f);
    EXPECT(is(111 /* IsWaiting */, 0, 0, BORIS, 1.f) && is(111, 0, 0, ANNA, 0.f) && is(329 /* IsFleeing */, 0, 0, BORIS, 0.f) && is(710 /* IsIgnoringCombat */, 0, 0, BORIS, 1.f) && is(710, 0, 0, ANNA, 0.f));
    /* its data: nothing in the first input, two seconds in the second */
    EXPECT(is(611 /* IsNullPackageData */, 0, 0, BORIS, 1.f) && is(611, 1, 0, BORIS, 0.f) && is(612 /* GetNumericPackageData */, 1, 0, BORIS, 2.f));
    tick(1.5f);
    EXPECT(dir(BORIS).done && is(111, 0, 0, BORIS, 0.f));
    world_close(&W);
    s[0].proc = OSK_AIPROC_FLEE, s[0].secs = 0.f;
    at_work(4, s, 1, 0, 0x20000);
    tick(1.f);
    EXPECT(is(329, 0, 0, BORIS, 1.f) && is(329, 0, 0, ANNA, 0.f) && is(111, 0, 0, BORIS, 0.f) && is(710, 0, 0, BORIS, 0.f) && is(286 /* IsSneaking: the package always does */, 0, 0, BORIS, 1.f) && is(286, 0, 0, ANNA, 0.f));
    world_close(&W);
    /* inside the package's location or not */
    for (u32 i = 0; i < 2; i++) {
        s[0] = loc, s[0].proc = OSK_AIPROC_KEEP_EYE_ON, s[0].a = CHAIR, s[0].b = i ? 400 : 100;
        at_work(4, s, 1, 0, 0);
        tick(0.1f);
        EXPECT(is(325 /* GetWithinPackageLocation */, 0, 0, BORIS, (f32)i));
        world_close(&W);
    }
    /* ForceGreet: greets until there is an answer */
    s[0] = ref, s[0].proc = OSK_AIPROC_FORCE_GREET, s[0].a = PLAYER, s[0].topic = 0x3333;
    at_work(4, s, 1, 0, 0);
    tick(1.f);
    EXPECT(H.box > 0 && H.a == BORIS && H.b == 0x3333 && is(123 /* IsGreetingPlayer */, 0, 0, BORIS, 1.f) && is(123, 0, 0, ANNA, 0.f) && N0b("actor", "isalerted", BORIS) == 0);
    H.note = 1;
    tick(0.5f);
    EXPECT(dir(BORIS).done && is(123, 0, 0, BORIS, 0.f));
    world_close(&W);
    /* on a horse, when the package allows */
    const u32 hk = NPC_HORSE, race = RACE_WOLF;
    s_t.hrse = table("HRSE", 4, 1, &hk, &race, NULL, 0);
    for (u32 i = 0; i < 2; i++) {
        s[0] = ref, s[0].proc = OSK_AIPROC_TRAVEL, s[0].a = DOOR_O;
        at_work(4, s, 1, i ? OSK_PKAI_F_RIDE_HORSE : 0, 0);
        tick(1.f);
        EXPECT(is(327 /* IsRidingMount */, 0, 0, BORIS, (f32)i) && is(714 /* IsBeingRidden */, 0, 0, HORSE_R, (f32)i) && is(327, 0, 0, ANNA, 0.f) && is(714, 0, 0, WOLF, 0.f) && is(730 /* IsOnFlyingMount */, 0, 0, BORIS, 0.f));
        world_close(&W);
    }
    s_t.hrse = NULL;
    /* a dragon in the air */
    s[0] = ref, s[0].proc = OSK_AIPROC_HOVER, s[0].a = CHAIR;
    at_work(6, s, 1, 0, 0);
    EXPECT(is(594 /* GetIsFlying */, 0, 0, DRAGON, 0.f) && is(633 /* GetFlyingState */, 0, 0, DRAGON, 0.f));
    tick(1.f);
    EXPECT(is(594, 0, 0, DRAGON, 1.f) && is(633, 0, 0, DRAGON, 3.f) && is(594, 0, 0, BORIS, 0.f) && is(633, 0, 0, BORIS, 0.f) && N0b("actor", "isflying", DRAGON) && N0i("actor", "getflyingstate", DRAGON) == 3);
    world_close(&W);
    /* a scene's package (its second action is still a timer): the phase waits for who walks */
    s[0] = ref, s[0].proc = OSK_AIPROC_TRAVEL, s[0].a = DOOR_O;
    set_work(Q_LIFE, 0, s, 1, 0, 0, 1);
    OskRecSceneAction *ac = (OskRecSceneAction *)(size_t)osk_rec_list(s_t.scen, ((const OskRecScen *)osk_rec_find(s_t.scen, SCENE_A))->actions, 8);
    const u32 was = ac->type;
    for (u32 i = 0; i < 2; i++) {
        ac->type = i ? OSK_SCEN_ACT_PACKAGE : was;
        town_open();
        osk_quest_start(W.qs, Q_LIFE);
        EXPECT(is(248 /* IsScenePlaying */, SCENE_A, 0, 0, 0.f) && is(590 /* IsInScene */, 0, 0, ANNA, 0.f));
        CALL0("scene", "start", SCENE_A);
        tick(1.f);
        EXPECT(is(248, SCENE_A, 0, 0, 1.f) && is(590, 0, 0, ANNA, 1.f) && is(590, 0, 0, BORIS, 0.f));
        EXPECT(is(429 /* IsScenePackageRunning */, 0, 0, ANNA, (f32)i) && is(429, 0, 0, BORIS, 0.f));
        if (!i) {
            EXPECT(is(550 /* IsSceneActionComplete */, SCENE_A, 1, 0, 0.f));
            tick(1.5f);
            EXPECT(is(550, SCENE_A, 1, 0, 1.f) && is(550, SCENE_A, 2, 0, 0.f) && is(248, SCENE_A, 0, 0, 1.f));
        }
        tick(4.f);
        EXPECT(i || (is(248, SCENE_A, 0, 0, 0.f) && is(590, 0, 0, ANNA, 0.f)));
        world_close(&W);
    }
    ac->type = was;
    s_t.pkai = s_t.scap = NULL;
    /* a thing that talks; whom somebody conjured */
    const u32 tk = B_STAT, summ[3] = {1, SPELL_B, NPC_WOLF};
    OskRecActv av;
    memset(&av, 0, sizeof av);
    av.kind = FCC("TACT"), av.voice = VOICE_A;
    s_t.actv = table("ACTV", sizeof av, 1, &tk, &av, NULL, 0), s_t.summ = summ;
    town_open();
    EXPECT(is(370 /* IsTalkingActivatorActor */, 0, 0, EXT, 1.f) && is(370, 0, 0, CRATE, 0.f) && is(370, 0, 0, ANNA, 0.f));
    const u32 pet = osk_quest_actor_cast(W.qs, BORIS, SPELL_B, 0);
    EXPECT(pet && N0u("objectreference", "getbaseobject", pet) == NPC_WOLF && is(700 /* IsCommandedActor */, 0, 0, pet, 1.f) && is(700, 0, 0, WOLF, 0.f) && is(700, 0, 0, BORIS, 0.f) && N0b("actor", "iscommandedactor", pet));
    world_close(&W);
    s_t.actv = s_t.summ = NULL;
}

/* ---------------------------------------------------------------- 8: story events out of what happens, not out of the call that sends them */
static u32 event_index(const char *type) { for (u32 i = 0; i < NEV; i++) if (!strcmp(kEvents[i].type, type)) return i; CHECK(0); return 0; }
static int heard(const char *type) { for (int k = 0; k < 5; k++) osk_quest_sys_update(W.qs, 0.033f, 0); return osk_quest_is_running(W.qs, Q_STORY + event_index(type)); }
static void live_open(void) { memset(&G, 0, sizeof G); G.gold = 100; world_open(&W, 1, 0); }
static void test_live_events(void) {
    live_open(); /* 'QSTR': Q_PLAIN starts, by whatever way; another one does not count */
    CHECK(osk_quest_start(W.qs, Q_TALK) && !heard("QSTR"));
    CHECK(CALL0("quest", "start", Q_PLAIN).v.i == 1 && heard("QSTR"));
    world_close(&W);
    live_open(); /* 'AFAV': the player comes up to somebody; not somebody else, not a thing */
    osk_quest_activate(W.qs, CRATE, PLAYER), osk_quest_activate(W.qs, ANNA, BORIS);
    CHECK(!heard("AFAV"));
    osk_quest_activate(W.qs, ANNA, PLAYER);
    CHECK(heard("AFAV"));
    world_close(&W);
    live_open(); /* 'PRFV': asked for a favour; being sent away again is none */
    CALL("actor", "setdoingfavor", ANNA, B(0));
    CHECK(!heard("PRFV"));
    CALL("actor", "setdoingfavor", ANNA, B(1));
    CHECK(heard("PRFV"));
    world_close(&W);
    live_open(); /* 'FLAT': persuaded, in a conversation */
    CALL("game", "incrementstat", 0, S("Persuasions"), I(1));
    CHECK(!heard("FLAT"));
    osk_quest_set_talking(W.qs, ANNA);
    CALL("game", "incrementstat", 0, S("Bribes"), I(1));
    CHECK(!heard("FLAT"));
    CALL("game", "incrementstat", 0, S("Persuasions"), I(1));
    CHECK(heard("FLAT"));
    world_close(&W);
    for (int i = 0; i < 2; i++) { /* 'REMP': out of the player's bags, by a script or into a chest; not out of Anna's */
        live_open();
        CALL("objectreference", "additem", ANNA, O(SWORD), I(1), B(1)), CALL("objectreference", "removeitem", ANNA, O(SWORD), I(1), B(1), O(0));
        CHECK(!heard("REMP"));
        if (i) osk_quest_item_given(W.qs, SWORD, 1, CRATE);
        else CALL("objectreference", "additem", PLAYER, O(SWORD), I(1), B(1)), CALL("objectreference", "removeitem", PLAYER, O(SWORD), I(1), B(1), O(0));
        CHECK(heard("REMP"));
        world_close(&W);
    }
    live_open(); /* 'AHEL', 'AFAV' of a conversation */
    OskDialogueConfig dc;
    osk_dialogue_default_config(&dc);
    dc.use_audio = 0;
    const OskDialogueInput none = {0, 0, 0, 0, 0};
    CHECK(osk_quest_start(W.qs, Q_TALK) && !osk_dialogue_init(W.qs, &dc));
    CHECK(osk_dialogue_bark(ANNA, FCC("HELO"), 1));
    for (int i = 0; i < 40; i++) osk_dialogue_update(0.05f, &none);
    CHECK(heard("AHEL") && !heard("AFAV") && is(274 /* IsSmallBump */, 0, 0, ANNA, 0.f));
    osk_dialogue_bark(ANNA, FCC("BUMP"), 1); /* what they say when they are bumped into */
    CHECK(is(274, 0, 0, ANNA, 1.f) && is(274, 0, 0, BORIS, 0.f));
    for (int i = 0; i < 200; i++) osk_dialogue_update(0.05f, &none);
    CHECK(!osk_dialogue_view()->subtitle);
    for (int i = 0; i < 3; i++) { /* a remark has its subtitle too: the nearest speaker's, and none from too far away */
        f32 at[3], other[3];
        u32 w = 0, c = 0;
        CHECK(osk_quest_ref_position(W.qs, i == 1 ? BORIS : ANNA, at, &w, &c) && osk_quest_ref_position(W.qs, i == 1 ? ANNA : BORIS, other, &w, &c));
        at[0] += (at[0] > other[0] ? 1.f : -1.f) * (i == 2 ? 1300.f : 20.f);
        osk_dialogue_set_listener(at, w, c);
        CHECK(osk_dialogue_bark(ANNA, FCC("HELO"), 1) && osk_dialogue_bark(BORIS, FCC("HELO"), 1));
        for (int k = 0; k < 6; k++) osk_dialogue_update(0.05f, &none);
        const OskDialogueView *v = osk_dialogue_view();
        CHECK(osk_dialogue_speaking(ANNA) && osk_dialogue_speaking(BORIS));
        CHECK(i == 2 ? !v->subtitle : v->subtitle && !strcmp(v->subtitle_speaker, osk_quest_ref_name(W.qs, i ? BORIS : ANNA)));
        for (int k = 0; k < 200; k++) osk_dialogue_update(0.05f, &none);
        CHECK(!v->subtitle || (osk_dialogue_view(), !v->subtitle));
    }
    CHECK(osk_dialogue_begin(ANNA) && heard("AFAV"));
    osk_dialogue_end(), osk_dialogue_shutdown();
    world_close(&W);
    /* 'DEAD': somebody who is about finds the body, the killer does not count; nor does one whom nobody sees */
    const OskQuestTables keep = s_t;
    const Step stand = {OSK_AIPROC_KEEP_EYE_ON, OSK_AIIN_SINGLE_REF, OSK_AITGT_REF, CRATE, 0, 0.f, 0, 0, 0.f, 0};
    set_work(Q_PLAIN, 0, &stand, 1, 0, 0, 0);
    for (int i = 0; i < 3; i++) {
        live_open();
        if (i) osk_quest_start(W.qs, Q_PLAIN); /* Anna has a package: she is somebody the game runs */
        for (int k = 0; k < 8; k++) osk_quest_sys_update(W.qs, 0.25f, 0);
        CHECK(!heard("DEAD"));
        osk_quest_actor_killed(W.qs, BORIS, i == 2 ? ANNA : PLAYER);
        for (int k = 0; k < 12; k++) osk_quest_sys_update(W.qs, 0.25f, 0);
        if (heard("DEAD") != (i == 1)) { printf("DEAD %d\n", i); CHECK(0); }
        world_close(&W);
    }
    s_t = keep;
}

/* ---------------------------------------------------------------- 9: the perks' say in bribes and threats, out of their records */
static int perk_cond(void *u, const OskRecCond *c, u32 subject) { (void)u; const OskCondCtx ctx = {.quest = Q_TALK, .subject = subject}; return osk_quest_cond_eval_list(W.qs, c, 1, &ctx); }
static void perk_world(void) {
    live_open();
    G.level[0] = 20, G.level[1] = G.level[2] = 10, G.speech[0] = 40, G.speech[1] = G.speech[2] = 15;
}
static void test_perk_speech(void) {
    enum { P_THREAT = 0x700, P_BRIBE, P_WOMEN };
    static const u32 pk[] = {P_THREAT, P_BRIBE, P_WOMEN};
    Lists l;
    memset(&l, 0, sizeof l);
    OskRecPerkEntry e[4];
    OskRecPerkCond pc;
    OskRecPerkEntries p[3];
    memset(e, 0, sizeof e), memset(&pc, 0, sizeof pc), memset(p, 0, sizeof p);
    static const struct { u8 ep; f32 mult; } k[4] = {{43, 2.f}, {46, 0.5f}, {43, 1.5f}, {46, 0.25f}};
    for (u32 i = 0; i < 4; i++) e[i].type = OSK_PERK_ENTRY_POINT, e[i].entry_point = k[i].ep, e[i].function = OSK_EPF_MULTIPLY, e[i].param_type = OSK_PERK_PARAM_FLOAT, e[i].cond_tabs = 2, e[i].value[0] = k[i].mult;
    e[2].cond_count = e[3].cond_count = 1; /* of women only: the target's tab */
    pc.tab = 1, pc.cond.func = 70, pc.cond.param1 = 1, pc.cond.value.f = 1.f, pc.cond.param3 = -1;
    p[0].entries = put_list(&l, 8, &e[0], 1), p[1].entries = put_list(&l, 8, &e[1], 1), p[2].entries = put_list(&l, 8, &e[2], 2), p[2].conds = put_list(&l, 9, &pc, 1);
    const void *t = table("PRKE", sizeof p[0], 3, pk, p, l.w, l.n);
    static OskPerkActive active[8];
    static u32 had[8];
    OskPerkFns fns;
    memset(&fns, 0, sizeof fns);
    fns.cond = perk_cond;
    CHECK(!strcmp(osk_perk_ep_name(43), "Mod Player Intimidation") && !strcmp(osk_perk_ep_name(46), "Mod Bribe Amount"));
    osk_perks_init(&s_owner, PLAYER, t, &fns, active, 8, had, 8);
    perk_world();
    /* without a perk: 20 * 1.25 ^ 1.5 = 27.95. Average people (x1) give in up to level 27, foolhardy ones (x100) only to
     * somebody a hundred times as strong; cautious ones (x0.5) up to 55, brave ones (x1.5) up to 18, cowards (x0) always */
    const f32 full = 0.5f * powf(20.f + 1.f + 7.5f, 1.4f);
#define THREAT(who, lvl) (G.level[(who) == ANNA ? 1 : 2] = (f32)(lvl), CALL0("actor", "willintimidatesucceed", who).v.i)
    static const struct { f32 conf; int most; } c[5] = {{0.f, 1000}, {1.f, 55}, {2.f, 27}, {3.f, 18}, {4.f, 0}};
    for (u32 i = 0; i < 5; i++) {
        CALL("actor", "setactorvalue", ANNA, S("Confidence"), F(c[i].conf));
        if (c[i].most) CHECK(THREAT(ANNA, c[i].most) && is(655 /* GetIntimidateSuccess */, 0, 0, ANNA, 1.f));
        if (c[i].most < 1000) CHECK(!THREAT(ANNA, c[i].most + 1) && is(655, 0, 0, ANNA, 0.f));
    }
    CALL("actor", "setactorvalue", ANNA, S("Confidence"), F(2.f));
    G.level[0] = 80.f; /* 80 * 1.25 ^ 1.5 = 111.8: a foolhardy one of level 1 gives in, one of level 2 does not */
    CHECK(THREAT(BORIS, 1) && !THREAT(BORIS, 2) && THREAT(ANNA, 111) && !THREAT(ANNA, 112));
    G.level[0] = 71.f; /* 99.2 */
    CHECK(!THREAT(BORIS, 1) && THREAT(ANNA, 99) && !THREAT(ANNA, 100));
    G.level[0] = 20.f, G.level[1] = G.level[2] = 10.f;
    CHECK(osk_quest_bribe_cost(W.qs, ANNA) == (s32)full && osk_quest_bribe_cost(W.qs, BORIS) == (s32)(4.f * full));
    /* with them */
    CHECK(osk_perks_add(&s_owner, P_THREAT, 1));
    CHECK(THREAT(ANNA, 55) && !THREAT(ANNA, 56)); /* 55.9 */
    G.level[1] = 10.f;
    CHECK(osk_quest_bribe_cost(W.qs, ANNA) == (s32)full); /* not its business */
    CHECK(osk_perks_add(&s_owner, P_BRIBE, 1) && osk_quest_bribe_cost(W.qs, ANNA) == (s32)(0.5f * full) && CALL0("actor", "getbribeamount", BORIS).v.i == (s32)(2.f * full));
    G.gold = (s32)(0.5f * full);
    CHECK(is(654 /* GetBribeSuccess */, 0, 0, ANNA, 1.f) && is(654, 0, 0, BORIS, 0.f));
    CHECK(osk_perks_remove(&s_owner, P_THREAT) && osk_perks_remove(&s_owner, P_BRIBE) && !THREAT(ANNA, 28) && osk_perks_add(&s_owner, P_WOMEN, 1));
    G.level[1] = 10.f;
    CHECK(osk_quest_bribe_cost(W.qs, ANNA) == (s32)(0.25f * full) && osk_quest_bribe_cost(W.qs, BORIS) == (s32)(4.f * full)); /* Anna is one */
    CHECK(THREAT(ANNA, 41) && !THREAT(ANNA, 42)); /* 41.9 */
#undef THREAT
    osk_perks_clear(&s_owner);
    world_close(&W);
}

/* ---------------------------------------------------------------- 10: events that a registration, a filter or a glide brings */
static void hears(u32 form, u32 aux) { CHECK(osk_script_instance_create(W.vm, form, (u16)aux, osk_script_name(W.vm, "t_ev"))); }
static u32 times(int ev) { u32 n = 0; for (u32 i = 0; i < s_nlog; i++) n += s_log[i].type == OSK_SCR_T_INT && s_log[i].v.i == 9000 + ev; return n; }
static const OskScriptValue *arg_heard(int ev, u32 k) { /* argument k of the first one */
    static const OskScriptValue none;
    for (u32 i = 0; i + k + 1 < s_nlog; i++) if (s_log[i].type == OSK_SCR_T_INT && s_log[i].v.i == 9000 + ev) return &s_log[i + k + 1];
    return &none;
}
static const char *text_heard(int ev, u32 k) { const OskScriptValue *a = arg_heard(ev, k); return a >= s_log && a < s_log + 256 ? s_text[a - s_log] : ""; }
static void place_of(u32 ref, f32 p[3]) { u32 w, c; osk_quest_ref_position(W.qs, ref, p, &w, &c); }
static void hush(f32 s) { s_nlog = 0; tick(s); }
static void bind_ev(u32 form) { /* t_ev is a script of this form from now on (town_open) */
    static u32 blob[64];
    const u32 at = (u32)(sizeof(OskScrBindHeader) + sizeof(OskScrBindForm));
    const OskScrBindHeader bh = {OSK_SCR_MAGIC_BIND, OSK_SCR_VERSION, at + (u32)sizeof(OskScrBindAttach), 1, sizeof(OskScrBindHeader), 0, {0, 0}};
    const OskScrBindForm bf = {form, OSK_SCR_BK_OTHER, 1, at, 0, at};
    const OskScrBindAttach ba = {name_id("t_ev"), 0, 0, at};
    memcpy(blob, &bh, sizeof bh), memcpy((u8 *)blob + sizeof bh, &bf, sizeof bf), memcpy((u8 *)blob + at, &ba, sizeof ba);
    s_town_bind = blob;
}
static void town_events(void) {
    /* who sees what */
    town_open();
    hears(BORIS, 0);
    N("form", "registerforlos", BORIS, O(ANNA), O(DOOR_O));
    hush(1.f);
    EXPECT(times(EV_GAIN_LOS) == 1 && arg_heard(EV_GAIN_LOS, 0)->v.u == ANNA && arg_heard(EV_GAIN_LOS, 1)->v.u == DOOR_O && !times(EV_LOST_LOS));
    hush(2.f);
    EXPECT(!times(EV_GAIN_LOS)); /* only when it changes */
    N("objectreference", "disable", DOOR_O, B(0));
    hush(1.f);
    EXPECT(times(EV_LOST_LOS) == 1 && !times(EV_GAIN_LOS) && arg_heard(EV_LOST_LOS, 1)->v.u == DOOR_O);
    N("form", "unregisterforlos", BORIS, O(ANNA), O(DOOR_O)), N("objectreference", "enable", DOOR_O, B(0));
    hush(1.f);
    EXPECT(!times(EV_GAIN_LOS));
    N("form", "registerforsinglelosgain", BORIS, O(ANNA), O(DOOR_O)), N("form", "registerforsingleloslost", BORIS, O(ANNA), O(CRATE));
    hush(1.f);
    EXPECT(times(EV_GAIN_LOS) == 1 && !times(EV_LOST_LOS));
    N("objectreference", "disable", DOOR_O, B(0)), N("objectreference", "disable", CRATE, B(0));
    hush(1.f);
    EXPECT(times(EV_LOST_LOS) == 1 && arg_heard(EV_LOST_LOS, 1)->v.u == CRATE);
    N("objectreference", "enable", DOOR_O, B(0)), N("objectreference", "enable", CRATE, B(0)), N("objectreference", "disable", CRATE, B(0));
    hush(1.f);
    EXPECT(!times(EV_GAIN_LOS) && !times(EV_LOST_LOS)); /* once was all */
    /* sleep */
    CALL0("form", "registerforsleep", BORIS), s_nlog = 0;
    const f32 now = (f32)osk_quest_game_days(W.qs);
    osk_quest_sleep(W.qs, 8.f);
    tick(0.3f);
    EXPECT(times(EV_SLEEP) == 1 && times(EV_WAKE) == 1 && near(arg_heard(EV_SLEEP, 0)->v.f, now) && near(arg_heard(EV_SLEEP, 1)->v.f - now, 8.f / 24.f) && !arg_heard(EV_WAKE, 0)->v.i);
    CALL0("form", "unregisterforsleep", BORIS), s_nlog = 0;
    osk_quest_sleep(W.qs, 8.f);
    tick(0.3f);
    EXPECT(!times(EV_SLEEP) && !times(EV_WAKE));
    /* animation events: of that thing, of that name */
    EXPECT(Nb("form", "registerforanimationevent", BORIS, O(CRATE), S("Boo")) && !Nb("form", "registerforanimationevent", BORIS, O(0), S("Boo")));
    s_nlog = 0;
    EXPECT(osk_quest_anim_event(W.qs, CRATE, "Boo") == 1 && !osk_quest_anim_event(W.qs, CRATE, "Bah") && !osk_quest_anim_event(W.qs, CHAIR, "Boo"));
    tick(0.1f);
    EXPECT(times(EV_ANIM) == 1 && arg_heard(EV_ANIM, 0)->v.u == CRATE && !strcmp(text_heard(EV_ANIM, 1), "Boo"));
    N("debug", "sendanimationevent", 0, O(CRATE), S("Whatever")); /* nothing plays it: what it leads to comes a moment later */
    hush(6.f);
    EXPECT(times(EV_ANIM) <= 1);
    N("form", "unregisterforanimationevent", BORIS, O(CRATE), S("Boo")), s_nlog = 0;
    EXPECT(!osk_quest_anim_event(W.qs, CRATE, "Boo"));
    tick(0.1f);
    EXPECT(!times(EV_ANIM));
    /* statistics, whoever counts them */
    osk_stats_reset();
    tick(0.1f);
    CALL0("form", "registerfortrackedstatsevent", BORIS);
    hush(0.2f);
    EXPECT(!times(EV_STAT));
    osk_stat_add("Persuasions", 3);
    hush(0.2f);
    EXPECT(times(EV_STAT) == 1 && !strcmp(text_heard(EV_STAT, 0), "Persuasions") && arg_heard(EV_STAT, 1)->v.i == 3);
    N("game", "incrementstat", 0, S("Bribes"), I(2));
    hush(0.2f);
    EXPECT(times(EV_STAT) == 1 && !strcmp(text_heard(EV_STAT, 0), "Bribes") && arg_heard(EV_STAT, 1)->v.i == 2);
    CALL0("form", "unregisterfortrackedstatsevent", BORIS), osk_stat_add("Persuasions", 1);
    hush(0.2f);
    EXPECT(!times(EV_STAT));
    /* a trap's blow: ten arguments, through the queue as every event */
    world_close(&W);
    bind_ev(CRATE);
    town_open();
    const f32 vel[3] = {1.f, 2.f, 3.f}, at[3] = {4.f, 5.f, 6.f};
    s_nlog = 0;
    EXPECT(!osk_quest_trap_hit(W.qs, CHAIR, B_CHAIR, ANNA, OSK_QTRAP_START, vel, at, 7)); /* no script */
    osk_quest_trap_hit(W.qs, CRATE, BASE_CRATE, ANNA, OSK_QTRAP_START, vel, at, 7);
    EXPECT(!times(EV_TRAP_START));
    tick(0.1f);
    EXPECT(times(EV_TRAP_START) == 1 && times(EV_TRAP) == 1 && arg_heard(EV_TRAP_START, 0)->v.u == ANNA);
    EXPECT(arg_heard(EV_TRAP, 1)->v.f == 1.f && arg_heard(EV_TRAP, 3)->v.f == 3.f && arg_heard(EV_TRAP, 4)->v.f == 4.f && arg_heard(EV_TRAP, 6)->v.f == 6.f && arg_heard(EV_TRAP, 7)->v.i == 7);
    osk_quest_trap_hit(W.qs, CRATE, BASE_CRATE, ANNA, OSK_QTRAP_STOP, NULL, NULL, 0);
    hush(0.1f);
    EXPECT(times(EV_TRAP_STOP) == 1 && !times(EV_TRAP) && arg_heard(EV_TRAP_STOP, 0)->v.u == ANNA);
    s_town_bind = NULL;
    world_close(&W);
}
static void given(u32 who, u32 item, s32 n) { N("objectreference", "additem", who, O(item), I(n), B(1)); tick(0.1f); }
static void town_filters(void) {
    bind_ev(EFFECT);
    town_open();
    osk_quest_start(W.qs, Q_LIFE);
    /* a reference without a filter hears of everything, with some only of those */
    hears(GUARD, 0);
    given(GUARD, HELM, 2);
    EXPECT(times(EV_ADDED) == 1 && arg_heard(EV_ADDED, 0)->v.u == HELM && arg_heard(EV_ADDED, 1)->v.i == 2 && arg_heard(EV_ADDED, 3)->v.u == 0);
    N("objectreference", "addinventoryeventfilter", GUARD, O(LIST_W)), N("objectreference", "addinventoryeventfilter", GUARD, O(POISON));
    given(GUARD, HELM, 1);
    EXPECT(!times(EV_ADDED));
    given(GUARD, SWORD, 1); /* on the list */
    EXPECT(times(EV_ADDED) == 1);
    given(GUARD, POISON, 1);
    EXPECT(times(EV_ADDED) == 1);
    N("objectreference", "removeitem", GUARD, O(SWORD), I(1), B(1), O(CHEST)), tick(0.1f);
    EXPECT(times(EV_REMOVED) == 1 && arg_heard(EV_REMOVED, 0)->v.u == SWORD && arg_heard(EV_REMOVED, 3)->v.u == CHEST);
    N("objectreference", "removeinventoryeventfilter", GUARD, O(LIST_W));
    given(GUARD, SWORD, 1);
    EXPECT(!times(EV_ADDED));
    N("objectreference", "removeinventoryeventfilter", GUARD, O(POISON)); /* the last one */
    given(GUARD, HELM, 1);
    EXPECT(times(EV_ADDED) == 1);
    N("objectreference", "addinventoryeventfilter", GUARD, O(SWORD)), N("objectreference", "addinventoryeventfilter", GUARD, O(POISON));
    CALL0("objectreference", "removeallinventoryeventfilters", GUARD);
    given(GUARD, HELM, 1);
    EXPECT(times(EV_ADDED) == 1);
    /* aliases: each its own, also two of one quest, and the player's */
    hears(Q_LIFE, 1), hears(Q_LIFE, 5), hears(Q_LIFE, 3);
    s_self_aux = 3, N("referencealias", "forcerefto", Q_LIFE, O(PLAYER));
    s_self_aux = 1, N("referencealias", "addinventoryeventfilter", Q_LIFE, O(HELM));
    s_self_aux = 5, N("referencealias", "addinventoryeventfilter", Q_LIFE, O(SWORD));
    s_self_aux = 0;
    given(ANNA, SWORD, 1);
    EXPECT(!times(EV_ADDED));
    given(ANNA, HELM, 1);
    EXPECT(times(EV_ADDED) == 1);
    given(BORIS, HELM, 1);
    EXPECT(!times(EV_ADDED));
    given(BORIS, SWORD, 1);
    EXPECT(times(EV_ADDED) == 1);
    given(PLAYER, POISON, 3);
    EXPECT(times(EV_ADDED) == 1 && arg_heard(EV_ADDED, 1)->v.i == 3); /* no filter: all of it */
    s_self_aux = 3, N("referencealias", "addinventoryeventfilter", Q_LIFE, O(HELM)), s_self_aux = 0;
    given(PLAYER, POISON, 1);
    EXPECT(!times(EV_ADDED));
    s_self_aux = 3, CALL0("referencealias", "removeallinventoryeventfilters", Q_LIFE), s_self_aux = 0;
    given(PLAYER, POISON, 1);
    EXPECT(times(EV_ADDED) == 1);
    s_self_aux = 1, N("referencealias", "removeinventoryeventfilter", Q_LIFE, O(HELM)), s_self_aux = 0;
    given(ANNA, SWORD, 1);
    EXPECT(times(EV_ADDED) == 1);
    given(BORIS, HELM, 1);
    EXPECT(!times(EV_ADDED)); /* the others keep theirs */
    /* a magic effect on somebody: whose, on whom, what it hears of them */
    s_self_aux = 1, N("referencealias", "addinventoryeventfilter", Q_LIFE, O(PLAGUE)), s_self_aux = 0;
    s_nlog = 0;
    osk_quest_magic_effect_applied_ex(W.qs, ANNA, BORIS, EFFECT, 60.f, 5.f);
    tick(0.1f);
    EXPECT(times(EV_FX_START) == 1 && arg_heard(EV_FX_START, 0)->v.u == ANNA && arg_heard(EV_FX_START, 1)->v.u == BORIS);
    EXPECT(N0u("activemagiceffect", "gettargetactor", EFFECT) == ANNA && N0u("activemagiceffect", "getcasteractor", EFFECT) == BORIS);
    given(ANNA, SWORD, 1);
    EXPECT(times(EV_ADDED) == 1);
    N("activemagiceffect", "addinventoryeventfilter", EFFECT, O(HELM));
    given(ANNA, SWORD, 1);
    EXPECT(!times(EV_ADDED));
    N("activemagiceffect", "removeinventoryeventfilter", EFFECT, O(HELM));
    given(ANNA, SWORD, 1);
    EXPECT(times(EV_ADDED) == 1);
    N("activemagiceffect", "addinventoryeventfilter", EFFECT, O(HELM)), CALL0("activemagiceffect", "removeallinventoryeventfilters", EFFECT);
    given(ANNA, SWORD, 1);
    EXPECT(times(EV_ADDED) == 1);
    CALL0("activemagiceffect", "dispel", EFFECT), tick(0.1f);
    EXPECT(times(EV_FX_FINISH) == 1 && is(223 /* IsSpellTarget */, SPELL, 0, ANNA, 0.f));
    osk_quest_magic_effect_applied_ex(W.qs, WOLF, BORIS, EFFECT, 60.f, 5.f);
    N("actor", "kill", WOLF, O(BORIS)), tick(0.1f);
    EXPECT(times(EV_DYING) == 1 && arg_heard(EV_DYING, 0)->v.u == BORIS); /* (the ash pile is made there) */
    s_town_bind = NULL;
    world_close(&W);
}
static void town_glides(void) {
    f32 p[3], q[3];
    town_open();
    hears(CRATE, 0);
    const f32 turn = 90.f;
    N("objectreference", "translateto", CRATE, F(500.f), F(0.f), F(20.f), F(0.f), F(0.f), F(turn), F(100.f), F(0.f));
    EXPECT(G.action[OSK_QDO_TRANSLATE] == 1 && G.ref == CRATE && G.a == 1 && G.f[0] == 500.f && G.f[2] == 20.f && near(G.f[5], 1.5707963f) && G.f[6] == 100.f && G.f[7] == 0.f && G.f[8] == 0.f);
    hush(1.f);
    place_of(CRATE, p);
    EXPECT(fabsf(p[0] - 400.f) < 8.f && fabsf(p[2] - 10.f) < 1.f && fabsf(N0f("objectreference", "getanglez", CRATE) - 45.f) < 4.f);
    hush(0.9f);
    EXPECT(times(EV_SLIDE_NEAR) == 1 && !times(EV_SLIDE_DONE));
    hush(0.4f);
    place_of(CRATE, p);
    EXPECT(times(EV_SLIDE_DONE) == 1 && !times(EV_SLIDE_NEAR) && p[0] == 500.f && p[2] == 20.f && near(N0f("objectreference", "getanglez", CRATE), turn) && G.action[OSK_QDO_TRANSLATE] == 2 && G.a == 2);
    /* a turn speed of its own: there before it has turned */
    N("objectreference", "translateto", CRATE, F(500.f), F(100.f), F(20.f), F(0.f), F(0.f), F(0.f), F(100.f), F(30.f));
    hush(1.5f);
    place_of(CRATE, p);
    EXPECT(p[1] == 100.f && fabsf(N0f("objectreference", "getanglez", CRATE) - 45.f) < 4.f && !times(EV_SLIDE_DONE) && near(G.f[7], 30.f / 57.29578f));
    hush(1.7f);
    EXPECT(times(EV_SLIDE_DONE) == 1 && fabsf(N0f("objectreference", "getanglez", CRATE)) < 0.01f);
    /* stopped; sent somewhere else on the way */
    N("objectreference", "translateto", CRATE, F(0.f), F(100.f), F(20.f), F(0.f), F(0.f), F(0.f), F(100.f), F(0.f));
    tick(1.f);
    CALL0("objectreference", "stoptranslation", CRATE);
    place_of(CRATE, p);
    hush(0.f), tick(1.f);
    place_of(CRATE, q);
    EXPECT(p[0] < 420.f && p[0] > 380.f && p[0] == q[0] && G.a == 0 && G.action[OSK_QDO_TRANSLATE] == 6);
    CALL0("objectreference", "stoptranslation", CRATE);
    EXPECT(!times(EV_SLIDE_FAILED)); /* it was not on its way */
    N("objectreference", "translateto", CRATE, F(0.f), F(100.f), F(20.f), F(0.f), F(0.f), F(0.f), F(100.f), F(0.f));
    CALL0("objectreference", "stoptranslation", CRATE), tick(0.1f);
    EXPECT(times(EV_SLIDE_FAILED) == 1 && !times(EV_SLIDE_DONE));
    /* the curve: it sets out the way it faces and comes in the way it will face (+Y both) */
    place_of(CRATE, p);
    N("objectreference", "splinetranslateto", CRATE, F(p[0] + 400.f), F(p[1]), F(p[2]), F(0.f), F(0.f), F(0.f), F(600.f), F(200.f), F(0.f));
    EXPECT(G.f[8] == 600.f);
    f32 up = 0.f, down = 0.f;
    s_nlog = 0;
    for (int i = 0; i < 200 && !times(EV_SLIDE_DONE); i++) tick(0.05f), place_of(CRATE, q), up = fmaxf(up, q[1] - p[1]), down = fminf(down, q[1] - p[1]);
    EXPECT(times(EV_SLIDE_DONE) == 1 && times(EV_SLIDE_NEAR) == 1 && up > 30.f && down < -30.f && near(q[0], p[0] + 400.f) && q[1] == p[1]);
    N("objectreference", "splinetranslatetorefnode", CRATE, O(CHAIR), S("Seat"), F(0.f), F(1000.f), F(0.f));
    hush(2.f);
    place_of(CRATE, q);
    EXPECT(times(EV_SLIDE_DONE) == 1 && q[0] == 0.f && q[1] == 200.f && q[2] == 50.f);
    /* in the middle of it: saved and loaded */
    N("objectreference", "translateto", CRATE, F(1000.f), F(200.f), F(50.f), F(0.f), F(0.f), F(0.f), F(100.f), F(0.f));
    tick(1.f);
    const u32 n = osk_quest_save(W.qs, s_blob, sizeof s_blob);
    EXPECT(n && !osk_quest_load(W.qs, s_blob, n));
    place_of(CRATE, p);
    tick(1.f);
    place_of(CRATE, q);
    EXPECT(q[0] - p[0] > 80.f && q[0] - p[0] < 120.f);
    world_close(&W);
}

/* ---------------------------------------------------------------- 11: the rest of what packages have people do */
static void put(u32 ref, f32 x, f32 y, f32 z) { N("objectreference", "setposition", ref, F(x), F(y), F(z)); }
static void town_work2(void) {
    const Step ref = {0, OSK_AIIN_SINGLE_REF, OSK_AITGT_REF, 0, 0, 0.f, 0, 0, 0.f, 0}, loc = {0, OSK_AIIN_LOCATION, OSK_PLOC_NEAR_REF, 0, 0, 0.f, 0, 0, 0.f, 0};
    Step s[3];
    f32 p[3], q[3];
    /* Travel: there, and that was it */
    s[0] = loc, s[0].proc = OSK_AIPROC_TRAVEL, s[0].a = DOOR_O, s[0].b = 100;
    at_work(4, s, 1, 0, 0);
    tick(1.f);
    EXPECT(dir(BORIS).kind == OSK_QAI_DIR_GOTO && dir(BORIS).goal[1] == 400.f && !dir(BORIS).done && far_from(BORIS, DOOR_O) < 440.f);
    WAIT_FOR(dir(BORIS).done, 20.f);
    EXPECT(far_from(BORIS, DOOR_O) <= 100.f);
    world_close(&W);
    /* Escort: waits for the one who stays behind, goes on once they are near, ends at the place */
    s[0] = loc, s[0].proc = OSK_AIPROC_ESCORT, s[0].a = DOOR_O, s[0].b = 100;
    set_work(Q_LIFE, 4, s, 1, 0, 0, 0);
    { /* the escorted one in the same leaf */
        const OskRecPkai *pk = (const OskRecPkai *)osk_rec_find(s_t.pkai, PK_A);
        OskRecPkaiLeaf *lf = (OskRecPkaiLeaf *)(size_t)osk_rec_list(s_t.pkai, pk->leaves, 5);
        OskRecPkaiInput *in = (OskRecPkaiInput *)(size_t)osk_rec_list(s_t.pkai, pk->inputs, 4);
        memset(&in[1], 0, sizeof in[1]);
        in[1].kind = OSK_AIIN_SINGLE_REF, in[1].a = ANNA, in[1].index = 1, lf->input_count = 2;
    }
    town_open();
    osk_quest_start(W.qs, Q_LIFE);
    put(ANNA, 1500.f, -1500.f, 0.f);
    tick(3.f);
    place_of(BORIS, p);
    EXPECT(dir(BORIS).target == ANNA && !dir(BORIS).done && hypotf(p[0] - 200.f, p[1]) < 120.f);
    tick(3.f);
    place_of(BORIS, q);
    EXPECT(p[0] == q[0] && p[1] == q[1]);
    { /* she steps back and forth across the distance he waits at: he looks once a second, not at every step of hers */
        int turns = 0, was = 0;
        for (u32 i = 0; i < 40u; i++) {
            place_of(BORIS, p);
            put(ANNA, p[0], p[1] - (i & 1u ? 505.f : 519.f), 0.f);
            tick(0.1f);
            place_of(BORIS, q);
            const int goes = hypotf(q[0] - p[0], q[1] - p[1]) > 0.5f;
            if (i > 1u) turns += goes != was;
            was = goes;
        }
        EXPECT(turns <= 5);
    }
    place_of(BORIS, q);
    p[0] = q[0], p[1] = q[1];
    put(ANNA, p[0] + 50.f, p[1] - 100.f, 0.f);
    tick(1.2f);
    EXPECT(far_from(BORIS, DOOR_O) < hypotf(q[0], q[1] - 400.f) - 40.f);
    put(ANNA, 0.f, 350.f, 0.f);
    WAIT_FOR(dir(BORIS).done, 20.f);
    EXPECT(far_from(BORIS, DOOR_O) <= 100.f);
    world_close(&W);
    /* Follow: behind them for good, through doors too */
    s[0] = ref, s[0].proc = OSK_AIPROC_FOLLOW, s[0].a = ANNA;
    at_work(4, s, 1, 0, 0);
    tick(0.2f), put(ANNA, 1500.f, 0.f, 0.f);
    tick(0.5f);
    EXPECT(dir(BORIS).kind == OSK_QAI_DIR_FOLLOW && dir(BORIS).target == ANNA && dir(BORIS).speed == 2); /* runs */
    WAIT_FOR(far_from(BORIS, ANNA) <= 300.f, 20.f);
    tick(5.f);
    EXPECT(far_from(BORIS, ANNA) > 100.f && far_from(BORIS, ANNA) < 140.f && !dir(BORIS).done); /* up to Min Radius (128) */
    place_of(BORIS, p);
    put(ANNA, p[0] + 240.f, p[1], 0.f);
    tick(2.f);
    place_of(BORIS, q);
    EXPECT(hypotf(q[0] - p[0], q[1] - p[1]) < 1.f); /* and he stays while they are within Max Radius (256) */
    put(ANNA, p[0] + 270.f, p[1], 0.f);
    tick(4.f);
    EXPECT(far_from(BORIS, ANNA) < 140.f);
    N("objectreference", "moveto", ANNA, O(CHILD), F(0.f), F(0.f), F(0.f), B(1));
    tick(1.f);
    EXPECT(N0u("objectreference", "getparentcell", BORIS) == CELL);
    tick(2.f);
    EXPECT(N0u("objectreference", "getparentcell", BORIS) == CELL2 && far_from(BORIS, ANNA) < 300.f);
    world_close(&W);
    /* Patrol: from one marker to the one it is linked to */
    s[0] = ref, s[0].proc = OSK_AIPROC_PATROL, s[0].a = CRATE;
    at_work(4, s, 1, 0, 0);
    tick(0.1f);
    EXPECT(dir(BORIS).goal[0] == 300.f);
    WAIT_FOR(dir(BORIS).goal[1] == 200.f, 10.f);
    EXPECT(far_from(BORIS, CRATE) <= 80.f && !dir(BORIS).done);
    WAIT_FOR(dir(BORIS).done, 20.f);
    EXPECT(far_from(BORIS, CHAIR) <= 60.f);
    world_close(&W);
    /* "Repeatable?": from its end to the start again, and never done (Vald, who guards Mercer's yard) */
    s[0].yes = 1;
    at_work(4, s, 1, 0, 0);
    for (int k = 0; k < 2; k++) {
        WAIT_FOR(dir(BORIS).goal[1] == 200.f, 20.f);
        EXPECT(far_from(BORIS, CRATE) <= 80.f);
        WAIT_FOR(dir(BORIS).goal[0] == 300.f, 20.f);
        EXPECT(far_from(BORIS, CHAIR) <= 60.f && !dir(BORIS).done);
    }
    world_close(&W);
    /* "Start At Nearest?": it begins with the marker he is closest to */
    s[0].yes = 2;
    at_work(4, s, 1, 0, 0);
    tick(0.1f);
    EXPECT(far_from(BORIS, CRATE) < far_from(BORIS, CHAIR) && dir(BORIS).goal[0] == 300.f);
    CALL0("quest", "stop", Q_LIFE), tick(1.f);
    put(BORIS, 0.f, 260.f, 0.f), CALL0("quest", "start", Q_LIFE), tick(1.f);
    EXPECT(dir(BORIS).goal[1] == 200.f);
    world_close(&W);
    /* Guard, Hold Position: there, and stays; back when somebody moves him away */
    static const u8 stands[] = {OSK_AIPROC_GUARD, OSK_AIPROC_HOLD_POSITION};
    for (u32 i = 0; i < 2; i++) {
        s[0] = loc, s[0].proc = stands[i], s[0].a = DOOR_O, s[0].b = 100;
        at_work(4, s, 1, 0, 0);
        tick(1.f);
        WAIT_FOR(is(25 /* IsMoving */, 0, 0, BORIS, 0.f), 20.f);
        EXPECT(far_from(BORIS, DOOR_O) <= 100.f);
        place_of(BORIS, p), tick(30.f), place_of(BORIS, q);
        EXPECT(dir(BORIS).proc == stands[i] && !dir(BORIS).done && hypotf(p[0] - q[0], p[1] - q[1]) < 10.f && is(25 /* IsMoving */, 0, 0, BORIS, 0.f));
        world_close(&W);
    }
    /* Sandbox, Wander: about the place, never far from it, never done */
    static const u8 roams[] = {OSK_AIPROC_SANDBOX, OSK_AIPROC_WANDER};
    for (u32 i = 0; i < 2; i++) {
        s[0] = loc, s[0].proc = roams[i], s[0].a = DOOR_O, s[0].b = 300;
        at_work(4, s, 1, 0, 0);
        WAIT_FOR(far_from(BORIS, DOOR_O) <= 301.f, 20.f);
        u32 moved = 0, stood = 0;
        f32 most = 0.f;
        for (int k = 0; k < 600; k++) {
            place_of(BORIS, p), tick(0.2f), place_of(BORIS, q);
            if (hypotf(p[0] - q[0], p[1] - q[1]) > 1.f) moved++; else stood++;
            most = fmaxf(most, far_from(BORIS, DOOR_O));
        }
        EXPECT(moved > 30 && stood > 30 && most <= 301.f && !dir(BORIS).done && dir(BORIS).proc == roams[i]);
        world_close(&W);
    }
    /* Sleep: in the bed (one use of it), asleep for GetSleeping / GetSleepState */
    s[0] = ref, s[0].proc = OSK_AIPROC_SLEEP, s[0].a = CHAIR;
    at_work(4, s, 1, 0, 0);
    tick(0.5f);
    EXPECT(N0i("actor", "getsleepstate", BORIS) == 0 && is(644 /* IsInFurnitureState */, 2, 0, BORIS, 0.f));
    WAIT_FOR(activations() == 1, 20.f);
    EXPECT(N0i("actor", "getsleepstate", BORIS) == 3 && N0i("actor", "getsleepstate", ANNA) == 0 && N0i("actor", "getsitstate", BORIS) == 0);
    EXPECT(is(644, 2, 0, BORIS, 1.f) && is(644, 1, 0, BORIS, 0.f) && is(613 /* IsFurnitureAnimType */, 2, 0, BORIS, 1.f) && is(613, 4, 0, BORIS, 0.f) && is(644, 2, 0, ANNA, 0.f));
    world_close(&W);
    s[0].proc = OSK_AIPROC_SIT;
    at_work(4, s, 1, 0, 0);
    WAIT_FOR(activations() == 1, 20.f);
    EXPECT(is(644, 1, 0, BORIS, 1.f) && is(644, 2, 0, BORIS, 0.f) && is(613, 1, 0, BORIS, 1.f));
    world_close(&W);
    /* Say: the line at once, from where he stands; over when it has been said */
    s_t.dial = s_first.dial, s_t.info = s_first.info;
    for (u32 i = 0; i < 2; i++) {
        s[0] = ref, s[0].proc = OSK_AIPROC_SAY, s[0].a = i ? PLAYER : ANNA, s[0].topic = T_PLAIN;
        at_work(4, s, 1, 0, 0);
        place_of(BORIS, p);
        tick(1.f);
        place_of(BORIS, q);
        EXPECT(P.lines == 1 && P.ref == BORIS && P.form == T_PLAIN && H.box == 0 && !dir(BORIS).done && p[0] == q[0] && osk_quest_info_said(W.qs, I_PLAIN));
        tick(2.5f); /* (its voice: 3 s) */
        EXPECT(dir(BORIS).done && P.lines == 1);
        world_close(&W);
    }
    s[0].topic = 0; /* no topic of its own: a greeting, which is a conversation */
    at_work(4, s, 1, 0, 0);
    tick(1.f);
    EXPECT(!P.lines && H.box == 1 && H.a == BORIS);
    world_close(&W);
    /* ObjectReference.Say: what the thing says, or somebody in its place */
    town_open();
    N("objectreference", "say", CRATE, O(T_PLAIN), O(0), B(0));
    EXPECT(P.lines == 1 && P.ref == CRATE && P.form == T_PLAIN);
    N("objectreference", "say", CRATE, O(T_PLAIN), O(ANNA), B(0));
    EXPECT(P.lines == 2 && P.ref == ANNA);
    N("objectreference", "say", CRATE, O(0x3999), O(0), B(0));
    EXPECT(P.lines == 2);
    world_close(&W);
    s_t.dial = s_t.info = NULL;
    /* UseWeapon: at them until its blows are struck (one, where it does not say), or for a while where nobody is there to see. What
     * they do is the game's: nobody dies of the package itself (Kematu's paralysis killed Saadia) */
    for (u32 i = 0; i < 4; i++) {
        static const u32 at[] = {GUARD, ANNA /* essential */, PLAYER, GUARD};
        s[0] = ref, s[0].proc = OSK_AIPROC_USE_WEAPON, s[0].a = at[i];
        at_work(4, s, 1, 0, 0);
        tick(2.f);
        EXPECT(dir(BORIS).fires_at == at[i] && dir(BORIS).target == at[i] && !dir(BORIS).done);
        if (i == 3) osk_quest_ai_struck(W.qs, BORIS), tick(0.1f);
        else tick(2.5f);
        EXPECT(dir(BORIS).done && !dir(BORIS).fires_at && !osk_quest_ref_dead(W.qs, at[i]));
        world_close(&W);
    }
    /* UseMagic, Shout: the spell, once, after the wind-up; where it was aimed */
    static const u8 casts[] = {OSK_AIPROC_USE_MAGIC, OSK_AIPROC_SHOUT};
    for (u32 i = 0; i < 2; i++) {
        s[0] = ref, s[0].proc = casts[i], s[0].a = ANNA, s[0].form = SPELL_B;
        at_work(4, s, 1, 0, 0);
        tick(0.3f);
        EXPECT(!dir(BORIS).act_n && is(223 /* IsSpellTarget */, SPELL_B, 0, ANNA, 0.f));
        tick(0.5f);
        EXPECT(dir(BORIS).act_n == 1 && dir(BORIS).act == OSK_QAI_ACT_SHOUT && dir(BORIS).act_form == SPELL_B && dir(BORIS).act_at == ANNA);
        EXPECT(is(223, SPELL_B, 0, ANNA, 1.f) && is(223, SPELL_B, 0, BORIS, 0.f) && is(63 /* GetAttacked */, 0, 0, ANNA, 1.f) && !dir(BORIS).done);
        tick(i ? 1.5f : 3.6f);
        EXPECT(dir(BORIS).done && dir(BORIS).act_n == 1);
        world_close(&W);
    }
    /* Flee: away from them until it is far enough; or to a place */
    s[0] = ref, s[0].proc = OSK_AIPROC_FLEE, s[0].a = ANNA, s[0].secs = 64.f, s[0].third = 700.f;
    at_work(4, s, 1, 0, 0);
    tick(1.f);
    place_of(BORIS, p);
    EXPECT(is(329 /* IsFleeing */, 0, 0, BORIS, 1.f) && dir(BORIS).kind == OSK_QAI_DIR_GOTO && p[0] > 250.f && fabsf(p[1]) < 5.f);
    put(ANNA, p[0] + 100.f, 0.f, 0.f); /* she cuts him off: the other way */
    tick(4.f);
    place_of(BORIS, q);
    EXPECT(q[0] < p[0] - 50.f);
    WAIT_FOR(dir(BORIS).done, 20.f);
    EXPECT(far_from(BORIS, ANNA) >= 700.f && is(329, 0, 0, BORIS, 0.f));
    world_close(&W);
    s[0].a = 0, s[0].kind = OSK_AIIN_NONE; /* no name: whoever he fights */
    at_work(4, s, 1, 0, 0);
    N("actor", "startcombat", BORIS, O(GUARD));
    tick(1.f);
    place_of(BORIS, p);
    EXPECT(p[0] < 150.f);
    world_close(&W);
    s[0] = loc, s[0].proc = OSK_AIPROC_FLEE, s[0].a = DOOR_O, s[0].secs = 100.f, s[0].no = 1;
    at_work(4, s, 1, 0, 0);
    tick(0.5f);
    EXPECT(dir(BORIS).goal[1] == 400.f && !dir(BORIS).done);
    WAIT_FOR(dir(BORIS).done, 20.f);
    EXPECT(far_from(BORIS, DOOR_O) <= 100.f);
    world_close(&W);
    /* a dragon: Orbit, Flight Grab; one that may not fly any more lands, and takes off again when it may */
    s[0] = ref, s[0].proc = OSK_AIPROC_FLIGHT_GRAB, s[0].a = DOOR_O;
    at_work(6, s, 1, 0, 0);
    tick(0.5f);
    EXPECT(dir(DRAGON).target == DOOR_O && dir(DRAGON).proc == OSK_AIPROC_FLIGHT_GRAB && !dir(DRAGON).done);
    WAIT_FOR(dir(DRAGON).done, 12.f);
    world_close(&W);
    s[0] = ref, s[0].proc = OSK_AIPROC_ORBIT, s[0].a = CHAIR;
    at_work(6, s, 1, 0, 0);
    tick(12.f);
    f32 lo = 1e9f, hi = 0.f, low = 1e9f;
    for (int k = 0; k < 100; k++) { tick(0.2f); const f32 d = far_from(DRAGON, CHAIR); place_of(DRAGON, p); lo = fminf(lo, d), hi = fmaxf(hi, d), low = fminf(low, p[2]); }
    EXPECT(lo > 500.f && hi < 2500.f && low > 600.f && !dir(DRAGON).done && is(633 /* GetFlyingState */, 0, 0, DRAGON, 2.f)); /* cruises */
    for (u32 i = 0; i < 2; i++) { /* on its marker, or where it is sent */
        N("actor", "setforcedlandingmarker", DRAGON, O(i ? DOOR_O : 0));
        EXPECT(G.action[OSK_QDO_LANDING_MARKER] == (int)i + 1 && N0u("actor", "getforcedlandingmarker", DRAGON) == (i ? DOOR_O : 0u));
        N("actor", "setallowflying", DRAGON, B(0));
        EXPECT(G.a == 0 && G.ref == DRAGON);
        WAIT_FOR(is(633, 0, 0, DRAGON, 4.f), 20.f); /* landing */
        EXPECT(N0b("actor", "isflying", DRAGON));
        WAIT_FOR(is(633, 0, 0, DRAGON, 0.f), 10.f);
        place_of(DRAGON, p);
        EXPECT(p[2] == (i ? 0.f : 50.f) && far_from(DRAGON, i ? DOOR_O : CHAIR) < 1.f && !N0b("actor", "isflying", DRAGON) && is(594 /* GetIsFlying */, 0, 0, DRAGON, 0.f));
        tick(5.f);
        place_of(DRAGON, p);
        EXPECT(p[2] < 60.f && is(633, 0, 0, DRAGON, 0.f)); /* on its feet from now on */
        N("actor", "setallowflyingex", DRAGON, B(1), B(0), B(1));
        EXPECT(G.a == 1 && G.b == 2);
        tick(4.f);
        place_of(DRAGON, p);
        EXPECT(p[2] > 100.f && is(594, 0, 0, DRAGON, 1.f));
    }
    world_close(&W);
    /* Pursue: after them, at a run, until he has them; Done */
    s[0] = ref, s[0].proc = OSK_AIPROC_OTHER, s[0].a = ANNA;
    at_work(4, s, 1, 0, 0);
    put(ANNA, 1500.f, 0.f, 0.f);
    tick(1.f);
    EXPECT(dir(BORIS).speed == 2 && !dir(BORIS).done);
    put(ANNA, 1200.f, 300.f, 0.f);
    WAIT_FOR(dir(BORIS).done, 20.f);
    EXPECT(far_from(BORIS, ANNA) <= 161.f);
    world_close(&W);
    s[0].kind = OSK_AIIN_NONE, s[0].a = 0;
    at_work(4, s, 1, 0, 0);
    tick(0.2f);
    EXPECT(dir(BORIS).done);
    world_close(&W);
    s_t.pkai = s_t.qapk = NULL;
}

/* ---------------------------------------------------------------- 12: natives the rest of the game carries out: told once, the right thing; what the state keeps of it */
static int told(int what, u32 ref, u32 a, u32 b) { /* since the last time; the one thing the game was asked to do */
    int n = 0;
    for (int i = 0; i < OSK_QDO_COUNT; i++) n += G.action[i];
    const int ok = n == 1 && G.action[what] == 1 && G.ref == ref && G.a == a && G.b == b;
    if (!ok) printf("  told %d times, %d of it %d: %x %x %x\n", n, G.action[what], what, (unsigned)G.ref, (unsigned)G.a, (unsigned)G.b);
    memset(G.action, 0, sizeof G.action);
    return ok;
}
static int tells(int what, u32 ref, u32 a, f32 v) { s_tell.what = what, s_tell.ref = ref, s_tell.a = a, s_tell.v = v; return 1; }
static int floats(u32 n, ...) {
    va_list ap;
    va_start(ap, n);
    int ok = G.nf == n;
    for (u32 i = 0; i < n; i++) { const f32 f = (f32)va_arg(ap, double); ok &= near(G.f[i], f); }
    va_end(ap);
    return ok;
}
static void town_actors2(void) {
    town_open();
    f32 p[3];
    /* flags of an actor */
    static const struct { const char *fn; u32 bit; } fl[] = {{"allowbleedoutdialogue", OSK_QAS_BLEEDOUT_DIALOGUE}, {"setnotshowonstealthmeter", OSK_QAS_NOT_ON_STEALTH_METER}};
    for (u32 i = 0; i < OSK_ARRAY_COUNT(fl); i++) {
        N("actor", fl[i].fn, ANNA, B(1));
        EXPECT(osk_quest_actor_state(W.qs, ANNA) == fl[i].bit && !osk_quest_actor_state(W.qs, BORIS));
        N("actor", fl[i].fn, ANNA, B(0));
        EXPECT(!osk_quest_actor_state(W.qs, ANNA));
    }
    N("objectreference", "setnofavorallowed", CRATE, B(1));
    EXPECT(osk_quest_actor_state(W.qs, CRATE) == OSK_QAS_NO_FAVOR);
    N("actor", "allowpcdialogue", ANNA, B(1));
    EXPECT(osk_quest_actor_state(W.qs, ANNA) == OSK_QAS_PC_DIALOGUE_ON);
    N("actor", "allowpcdialogue", ANNA, B(0)); /* one or the other */
    EXPECT(osk_quest_actor_state(W.qs, ANNA) == OSK_QAS_PC_DIALOGUE_OFF);
    CALL0("actor", "setplayerresistingarrest", GUARD);
    EXPECT(osk_quest_actor_state(W.qs, GUARD) == OSK_QAS_RESISTING_ARREST);
    memset(G.action, 0, sizeof G.action);
    N("actor", "setalert", BORIS, B(1));
    EXPECT(told(OSK_QDO_ALERT, BORIS, 1, 0) && N0b("actor", "isalerted", BORIS));
    osk_quest_set_actor_state(W.qs, BORIS, OSK_QAS_ARRESTED, 1);
    EXPECT(N0b("actor", "isarrested", BORIS));
    CALL0("actor", "cleararrested", BORIS);
    EXPECT(told(OSK_QDO_ARREST, BORIS, 0, 0) && !N0b("actor", "isarrested", BORIS));
    EXPECT(!N0b("actor", "isarrestingtarget", GUARD));
    osk_quest_story_arrest(W.qs, GUARD, PLAYER, TOWN, 1);
    EXPECT(N0b("actor", "isarrestingtarget", GUARD) && !N0b("actor", "isarrestingtarget", ANNA));
    memset(G.action, 0, sizeof G.action);
    /* alarms */
    EXPECT(!N0b("actor", "isalarmed", ANNA) && is(61 /* GetAlarmed */, 0, 0, ANNA, 0.f));
    CALL0("actor", "sendassaultalarm", ANNA);
    EXPECT(told(OSK_QDO_ASSAULT_ALARM, ANNA, 0, 0) && N0b("actor", "isalarmed", ANNA) && !N0b("actor", "isalarmed", BORIS) && is(61, 0, 0, ANNA, 1.f));
    tick(11.f);
    EXPECT(!N0b("actor", "isalarmed", ANNA));
    CALL0("faction", "sendassaultalarm", FACTION);
    EXPECT(told(OSK_QDO_ASSAULT_ALARM, FACTION, 0, 0));
    N("objectreference", "sendstealalarm", CRATE, O(BORIS));
    EXPECT(told(OSK_QDO_STEAL_ALARM, CRATE, BORIS, 0));
    EXPECT(!N0b("actor", "istrespassing", BORIS));
    N("actor", "sendtrespassalarm", ANNA, O(BORIS));
    EXPECT(told(OSK_QDO_TRESPASS_ALARM, ANNA, BORIS, 0) && N0b("actor", "istrespassing", BORIS) && !N0b("actor", "istrespassing", ANNA) && N0b("actor", "isalarmed", ANNA));
    /* where they look */
    N("actor", "setlookat", ANNA, O(CRATE), B(0));
    EXPECT(P.look[1] == 1 && P.ref == ANNA && P.form == CRATE);
    CALL0("actor", "clearlookat", ANNA);
    EXPECT(P.look[0] == 1);
    N("actor", "setheadtracking", BORIS, B(0)), N("actor", "setheadtracking", BORIS, B(1));
    EXPECT(P.look[2] == 1 && P.look[3] == 1 && P.ref == BORIS);
    /* menus with somebody */
    N("actor", "openinventory", ANNA, B(1)), CALL0("actor", "showbartermenu", BORIS);
    EXPECT(P.menu[OSK_QMENU_CARRY] == 1 && P.menu[OSK_QMENU_BARTER] == 1 && P.ref == BORIS);
    N("game", "showtrainingmenu", 0, O(GUARD));
    EXPECT(P.menu[OSK_QMENU_TRAIN] == 1 && P.ref == GUARD);
    /* how they move */
    N("actor", "keepoffsetfromactor", ANNA, O(BORIS), F(1.f), F(2.f), F(3.f), F(4.f), F(5.f), F(6.f), F(30.f), F(7.f));
    EXPECT(told(OSK_QDO_KEEP_OFFSET, ANNA, BORIS, 0) && floats(8, 1., 2., 3., 4., 5., 6., 30., 7.));
    CALL0("actor", "clearkeepoffsetfromactor", ANNA);
    EXPECT(told(OSK_QDO_CLEAR_OFFSET, ANNA, 0, 0));
    static const struct { const char *fn; u32 kind, n; int ramp; } mv[] = {{"forcemovementdirection", OSK_QMOVE_DIRECTION, 3, 0}, {"forcemovementdirectionramp", OSK_QMOVE_DIRECTION, 3, 1}, {"forcemovementspeed", OSK_QMOVE_SPEED, 1, 0},
        {"forcemovementspeedramp", OSK_QMOVE_SPEED, 1, 1}, {"forcemovementrotationspeed", OSK_QMOVE_ROTATION_SPEED, 3, 0}, {"forcemovementrotationspeedramp", OSK_QMOVE_ROTATION_SPEED, 3, 1}, {"forcetargetangle", OSK_QMOVE_TARGET_ANGLE, 3, 0},
        {"forcetargetdirection", OSK_QMOVE_TARGET_DIRECTION, 3, 0}, {"forcetargetspeed", OSK_QMOVE_TARGET_SPEED, 1, 0}};
    for (u32 i = 0; i < OSK_ARRAY_COUNT(mv); i++) {
        const OskScriptValue v[4] = {F(10.f), F(20.f), F(30.f), F(0.5f)}, w[2] = {F(10.f), F(0.5f)};
        call("actor", mv[i].fn, BORIS, mv[i].n + (u32)mv[i].ramp, mv[i].n == 1 ? w : v);
        EXPECT(told(OSK_QDO_FORCE_MOVE, BORIS, mv[i].kind, 0) && G.nf == mv[i].n + 1 && G.f[0] == 10.f && (mv[i].n == 1 || (G.f[1] == 20.f && G.f[2] == 30.f)) && G.f[mv[i].n] == (mv[i].ramp ? 0.5f : 0.f));
    }
    CALL0("actor", "clearforcedmovement", BORIS);
    EXPECT(told(OSK_QDO_CLEAR_FORCED_MOVE, BORIS, 0, 0));
    EXPECT(N0b("actor", "dismount", BORIS) && told(OSK_QDO_DISMOUNT, BORIS, 0, 0));
    G.refuse = 1;
    EXPECT(!N0b("actor", "dismount", BORIS));
    G.refuse = 0, memset(G.action, 0, sizeof G.action);
    N("actor", "enableai", ANNA, B(0));
    EXPECT(osk_quest_actor_restrained(W.qs, ANNA) && !osk_quest_actor_restrained(W.qs, BORIS));
    N("actor", "enableai", ANNA, B(1));
    EXPECT(!osk_quest_actor_restrained(W.qs, ANNA));
    /* on a cart: where it goes they go, until they are off it */
    N("actor", "setvehicle", ANNA, O(CRATE));
    u32 on = 0;
    EXPECT(osk_quest_rider_vehicle(W.qs, ANNA, p, NULL, &on) && on == CRATE);
    N("objectreference", "setposition", CRATE, F(1300.f), F(50.f), F(0.f)), tick(0.2f);
    place_of(ANNA, p);
    EXPECT(fabsf(p[0] - 1100.f) < 2.f && fabsf(p[1] - 50.f) < 2.f);
    osk_quest_rider_down(W.qs, ANNA, (const f32[3]){900.f, 0.f, 0.f}, 1.f, WORLD, 0); /* (not while she sits on it) */
    place_of(ANNA, p);
    EXPECT(fabsf(p[0] - 1100.f) < 2.f);
    N("actor", "setvehicle", ANNA, O(0));
    EXPECT(!osk_quest_rider_vehicle(W.qs, ANNA, p, NULL, &on));
    osk_quest_rider_down(W.qs, ANNA, (const f32[3]){1250.f, -40.f, 0.f}, 1.f, WORLD, 0); /* she jumped down there, and there she stays */
    tick(1.f);
    place_of(ANNA, p);
    EXPECT(fabsf(p[0] - 1250.f) < 1.f && fabsf(p[1] + 40.f) < 1.f);
    N("objectreference", "setposition", CRATE, F(300.f), F(0.f), F(0.f)), N("objectreference", "setposition", ANNA, F(100.f), F(0.f), F(0.f));
    N("objectreference", "tethertohorse", CRATE, O(HORSE_R)); /* the horse is put before the cart, 200 ahead of it */
    place_of(HORSE_R, p);
    EXPECT(fabsf(p[0] - 300.f) < 1.f && fabsf(p[1] - 200.f) < 1.f);
    N("objectreference", "setmotiontype", CHAIR, I(1), B(1));
    EXPECT(P.motion == 1 && P.ref == CHAIR && P.n == 1);
    /* bodies, looks */
    N("actor", "setalpha", ANNA, F(0.25f), B(1));
    EXPECT(told(OSK_QDO_ALPHA, ANNA, 1, 0) && floats(1, .25));
    N("actor", "seteyetexture", ANNA, O(0x777));
    EXPECT(told(OSK_QDO_EYE_TEXTURE, ANNA, 0x777, 0));
    N("actor", "playsubgraphanimation", ANNA, S("Sub"));
    EXPECT(told(OSK_QDO_SUBGRAPH_ANIM, ANNA, 0, 0) && !strcmp(G.s, "Sub"));
    N("actor", "setsubgraphfloatvariable", ANNA, S("fSub"), F(1.5f));
    EXPECT(told(OSK_QDO_SUBGRAPH_VARIABLE, ANNA, 0, 0) && floats(1, 1.5) && !strcmp(G.s, "fSub"));
    EXPECT(Nb("actor", "playidlewithtarget", ANNA, O(IDLE_A), O(BORIS)) && told(OSK_QDO_PLAY_IDLE_TARGET, ANNA, IDLE_A, BORIS) && !Nb("actor", "playidlewithtarget", ANNA, O(0), O(BORIS)));
    CALL0("actor", "clearextraarrows", ANNA);
    EXPECT(told(OSK_QDO_CLEAR_ARROWS, ANNA, 0, 0));
    N("actor", "attachashpile", WOLF, O(BASE_CRATE));
    EXPECT(told(OSK_QDO_ASH_PILE, WOLF, BASE_CRATE, 0) && osk_quest_actor_state(W.qs, WOLF) & OSK_QAS_ASH_PILE);
    /* bites */
    EXPECT(is(226 /* GetVampireFeed */, 0, 0, ANNA, 0.f) && is(227 /* GetCannibal */, 0, 0, ANNA, 0.f) && is(313 /* GetPairedAnimation */, 0, 0, ANNA, 0.f));
    N("actor", "startvampirefeed", ANNA, O(BORIS));
    EXPECT(told(OSK_QDO_VAMPIRE_FEED, ANNA, BORIS, 0) && is(226, 0, 0, ANNA, 1.f) && is(227, 0, 0, ANNA, 0.f) && is(313, 0, 0, ANNA, 1.f) && is(226, 0, 0, BORIS, 0.f));
    tick(5.5f);
    EXPECT(is(226, 0, 0, ANNA, 0.f));
    N("actor", "startcannibal", ANNA, O(WOLF));
    EXPECT(told(OSK_QDO_CANNIBAL, ANNA, WOLF, 0) && is(227, 0, 0, ANNA, 1.f) && is(226, 0, 0, ANNA, 0.f) && is(127 /* HasBeenEaten */, 0, 0, WOLF, 1.f));
    tells(OSK_QASK_IN_KILL_MOVE, BORIS, 0, 1.f);
    EXPECT(is(313, 0, 0, BORIS, 1.f));
    s_tell.what = 0;
    EXPECT(Nb("actor", "trapsoul", BORIS, O(WOLF)) && told(OSK_QDO_TRAP_SOUL, BORIS, WOLF, 0));
    /* magic */
    N("actor", "docombatspellapply", BORIS, O(SPELL_B), O(ANNA));
    EXPECT(told(OSK_QDO_COMBAT_SPELL, BORIS, SPELL_B, ANNA) && is(223 /* IsSpellTarget */, SPELL_B, 0, ANNA, 0.f)); /* the game casts it */
    G.refuse = 1;
    N("actor", "docombatspellapply", BORIS, O(SPELL_B), O(ANNA));
    EXPECT(is(223, SPELL_B, 0, ANNA, 1.f)); /* or it lands at once */
    EXPECT(Nb("actor", "dispelspell", ANNA, O(SPELL_B)) && is(223, SPELL_B, 0, ANNA, 0.f) && !Nb("actor", "dispelspell", ANNA, O(SPELL_B)));
    osk_quest_magic_effect_applied_ex(W.qs, ANNA, BORIS, EFFECT, 60.f, 5.f), osk_quest_magic_effect_applied_ex(W.qs, ANNA, BORIS, MGEF_H, 60.f, 5.f);
    EXPECT(N0b("actor", "dispelallspells", ANNA) && is(223, SPELL, 0, ANNA, 0.f) && is(223, SPELL_B, 0, ANNA, 0.f) && !N0b("actor", "dispelallspells", ANNA));
    G.refuse = 0, memset(G.action, 0, sizeof G.action);
    osk_quest_magic_effect_applied_ex(W.qs, PLAYER, BORIS, EFFECT, 60.f, 5.f);
    CALL0("game", "cleartempeffects", 0);
    EXPECT(told(OSK_QDO_CLEAR_TEMP_EFFECTS, 0, 0, 0) && is(223, SPELL, 0, PLAYER, 0.f));
    CALL0("objectreference", "interruptcast", ANNA);
    EXPECT(told(OSK_QDO_INTERRUPT_CAST, ANNA, 0, 0));
    /* clothes: their own before their base's */
    EXPECT(!osk_quest_actor_outfit(W.qs, ANNA, 0));
    N("actorbase", "setoutfit", NPC_ANNA, O(0x880), B(0));
    EXPECT(osk_quest_actor_outfit(W.qs, ANNA, 0) == 0x880 && !osk_quest_actor_outfit(W.qs, ANNA, 1) && !osk_quest_actor_outfit(W.qs, BORIS, 0));
    P.outfit = 0;
    N("actor", "setoutfit", ANNA, O(0x881), B(0)), N("actor", "setoutfit", ANNA, O(0x882), B(1));
    EXPECT(osk_quest_actor_outfit(W.qs, ANNA, 0) == 0x881 && osk_quest_actor_outfit(W.qs, ANNA, 1) == 0x882 && P.outfit == 2 && P.ref == ANNA && P.form == 0x882 && P.n == 1);
    memset(G.action, 0, sizeof G.action);
    N("actor", "unequipitemslot", ANNA, I(30));
    EXPECT(told(OSK_QDO_UNEQUIP_SLOT, ANNA, 30, 0));
    N("actor", "addshout", ANNA, O(SHOUT)), N("actor", "equipshout", ANNA, O(SHOUT)), memset(G.action, 0, sizeof G.action);
    EXPECT(osk_quest_equipped_shout(W.qs, ANNA) == SHOUT);
    N("actor", "unequipshout", ANNA, O(WORD));
    EXPECT(osk_quest_equipped_shout(W.qs, ANNA) == SHOUT); /* another one */
    memset(G.action, 0, sizeof G.action);
    N("actor", "unequipshout", ANNA, O(SHOUT));
    EXPECT(told(OSK_QDO_UNEQUIP_SHOUT, ANNA, SHOUT, 0) && !osk_quest_equipped_shout(W.qs, ANNA));
    tells(OSK_QASK_GIFT_FILTER, NPC_ANNA, 0, as_form(LISTF));
    EXPECT(N0u("actorbase", "getgiftfilter", NPC_ANNA) == LISTF && !N0u("actorbase", "getgiftfilter", NPC_BORIS));
    world_close(&W);
    /* packages: where this one is, the next one now */
    const Step go = {OSK_AIPROC_TRAVEL, OSK_AIIN_LOCATION, OSK_PLOC_NEAR_REF, DOOR_O, 100, 0.f, 0, 0, 0.f, 0};
    at_work(4, &go, 1, 0, 0);
    tick(0.2f);
    CALL0("actor", "movetopackagelocation", BORIS);
    EXPECT(far_from(BORIS, DOOR_O) < 1.f && far_from(ANNA, DOOR_O) > 300.f);
    WAIT_FOR(dir(BORIS).done, 2.f);
    N("objectreference", "setposition", BORIS, F(200.f), F(0.f), F(0.f));
    tick(0.2f);
    CALL0("actor", "evaluatepackage", BORIS), tick(1.f);
    EXPECT(dir(BORIS).package == PK_A);
    N("objectreference", "setposition", CRATE, F(250.f), F(0.f), F(0.f)), N("objectreference", "setposition", BORIS, F(200.f), F(0.f), F(0.f));
    N("objectreference", "knockareaeffect", CRATE, F(1.f), F(20.f)); /* out of its reach */
    EXPECT(is(107 /* GetKnockState */, 0, 0, BORIS, 0.f));
    N("objectreference", "knockareaeffect", CRATE, F(1.f), F(90.f));
    EXPECT(is(107, 0, 0, BORIS, 1.f));
    EXPECT(!N0u("package", "gettemplate", PK_A));
    ((OskRecPkai *)(size_t)osk_rec_find(s_t.pkai, PK_A))->root_template = 0x6006;
    EXPECT(N0u("package", "gettemplate", PK_A) == 0x6006);
    world_close(&W);
    /* a horse that is ridden; doors of their own */
    const u32 hk = NPC_HORSE, race = RACE_WOLF;
    s_t.hrse = table("HRSE", 4, 1, &hk, &race, NULL, 0);
    at_work(4, &go, 1, OSK_PKAI_F_RIDE_HORSE, 0);
    EXPECT(!N0b("actor", "isbeingridden", HORSE_R));
    tick(1.f);
    EXPECT(N0b("actor", "isbeingridden", HORSE_R) && !N0b("actor", "isbeingridden", WOLF));
    world_close(&W);
    s_t.hrse = s_t.pkai = s_t.qapk = NULL;
    static const u32 dk[] = {DOOR_R, DOOR_O};
    OskRecDoor dr[2];
    memset(dr, 0, sizeof dr);
    dr[0].cell = dr[1].cell = CELL, dr[0].flags = dr[1].flags = 0x100;
    s_t.door = table("DOOR", sizeof dr[0], 2, dk, dr, NULL, 0);
    town_open();
    G.refuse = 1;
    N("objectreference", "lock", DOOR_R, B(1), B(0)), N("objectreference", "lock", DOOR_O, B(1), B(0));
    N("objectreference", "setfactionowner", DOOR_R, O(FACTION)), N("objectreference", "setfactionowner", DOOR_O, O(FAC_PAL));
    CALL0("actor", "unlockowneddoorsincell", ANNA);
    EXPECT(!N0b("objectreference", "islocked", DOOR_R) && N0b("objectreference", "islocked", DOOR_O));
    world_close(&W);
    s_t.door = NULL;
}
static void town_things2(void) {
    OskRecObnd ob = {{-10, -20, 0}, {30, 40, 50}};
    static const u32 ok[] = {BASE_CRATE};
    s_t.obnd = table("OBND", sizeof ob, 1, ok, &ob, NULL, 0);
    town_open();
    f32 p[3];
    /* as big as its bounds and its scale; what it weighs */
    EXPECT(N0f("objectreference", "getwidth", CRATE) == 40.f && N0f("objectreference", "getlength", CRATE) == 60.f && N0f("objectreference", "getheight", CRATE) == 50.f && N0f("objectreference", "getheight", CHAIR) == 0.f);
    memset(G.action, 0, sizeof G.action);
    N("objectreference", "setscale", CRATE, F(2.f));
    EXPECT(told(OSK_QDO_SCALE, CRATE, 0, 0) && floats(1, 2.) && N0f("objectreference", "getwidth", CRATE) == 80.f && osk_quest_ref_scale(W.qs, CRATE) == 2.f);
    s_weap[0].item.weight = 9.f;
    EXPECT(N0f("objectreference", "getmass", SWORD_R) == 9.f && N0f("objectreference", "getmass", CHAIR) == 0.f);
    tells(OSK_QASK_MASS, CHAIR, 0, 25.f);
    EXPECT(N0f("objectreference", "getmass", CHAIR) == 25.f);
    tells(OSK_QASK_KEY, DOOR_R, 0, as_form(GEM));
    EXPECT(N0u("objectreference", "getkey", DOOR_R) == GEM && !N0u("objectreference", "getkey", DOOR_O));
    tells(OSK_QASK_CAN_FAST_TRAVEL, EXT, 0, 1.f);
    EXPECT(N0b("objectreference", "canfasttraveltomarker", EXT) && !N0b("objectreference", "canfasttraveltomarker", CHAIR));
    N("objectreference", "addtomap", CHAIR, B(1));
    OskQuestWorldFns wf;
    memset(&wf, 0, sizeof wf), wf.condition = t_condition;
    s_ask.func = 491, s_ask.ref = CHAIR, s_ask.p1 = s_ask.p2 = 0, s_ask.v = 1.f; /* 0 unknown, 1 known, 2 one can travel to it */
    osk_quest_sys_set_world_fns(W.qs, &wf);
    EXPECT(N0b("objectreference", "ismapmarkervisible", CHAIR) && !N0b("objectreference", "ismapmarkervisible", EXT) && !N0b("objectreference", "canfasttraveltomarker", CHAIR));
    s_ask.v = 2.f;
    EXPECT(N0b("objectreference", "canfasttraveltomarker", CHAIR));
    s_ask.func = 0;
    tells(OSK_QASK_MARKER_IN_USE, CHAIR, 1, 1.f);
    EXPECT(Nb("objectreference", "isfurnituremarkerinuse", CHAIR, I(1), B(0)) && !Nb("objectreference", "isfurnituremarkerinuse", CHAIR, I(2), B(0)));
    /* physics */
    memset(G.action, 0, sizeof G.action);
    CALL0("objectreference", "forceaddragdolltoworld", WOLF);
    EXPECT(told(OSK_QDO_RAGDOLL, WOLF, 1, 0));
    CALL0("objectreference", "forceremoveragdollfromworld", WOLF);
    EXPECT(told(OSK_QDO_RAGDOLL, WOLF, 0, 0));
    N("objectreference", "knockareaeffect", CRATE, F(1.f), F(150.f)); /* whoever is within 150 of it falls */
    EXPECT(told(OSK_QDO_KNOCK_AREA, CRATE, 0, 0) && floats(2, 1., 150.));
    N("objectreference", "setactorcause", CRATE, O(ANNA));
    EXPECT(told(OSK_QDO_ACTOR_CAUSE, CRATE, ANNA, 0));
    N("objectreference", "setdestroyed", CRATE, B(1));
    EXPECT(told(OSK_QDO_DESTROYED, CRATE, 1, 0) && osk_quest_actor_state(W.qs, CRATE) == OSK_QAS_DESTROYED);
    N("objectreference", "setdestroyed", CRATE, B(0));
    EXPECT(told(OSK_QDO_DESTROYED, CRATE, 0, 0) && !osk_quest_actor_state(W.qs, CRATE));
    N("objectreference", "createdetectionevent", CRATE, O(ANNA), I(50));
    EXPECT(told(OSK_QDO_DETECTION, CRATE, ANNA, 50));
    EXPECT(Nb("objectreference", "playimpacteffect", CRATE, O(0x900), S("Node"), F(0.f), F(1.f), F(-1.f), F(64.f), B(1), B(0)) && told(OSK_QDO_IMPACT, CRATE, 0x900, 1) && floats(4, 0., 1., -1., 64.) && !strcmp(G.s, "Node"));
    N("objectreference", "playterraineffect", DRAGON, S("a.nif"), S("Bone"));
    EXPECT(told(OSK_QDO_TERRAIN_EFFECT, DRAGON, 0, 0) && !strcmp(G.s, "a.nif\nBone"));
    EXPECT(Nb("objectreference", "playsyncedanimationss", ANNA, S("A"), O(BORIS), S("B")) && told(OSK_QDO_SYNCED_ANIM, ANNA, BORIS, 0) && !strcmp(G.s, "A\nB"));
    EXPECT(Nb("objectreference", "adddependentanimatedobjectreference", CRATE, O(CHAIR)) && told(OSK_QDO_DEPENDENT_ANIM, CRATE, CHAIR, 1));
    EXPECT(Nb("objectreference", "removedependentanimatedobjectreference", CRATE, O(CHAIR)) && told(OSK_QDO_DEPENDENT_ANIM, CRATE, CHAIR, 0) && !Nb("objectreference", "removedependentanimatedobjectreference", CRATE, O(CHAIR)));
    /* to a node, to where somebody using it stands: the game, or else to the thing */
    memset(G.action, 0, sizeof G.action);
    N("objectreference", "movetonode", ANNA, O(CHAIR), S("Seat"));
    place_of(ANNA, p);
    EXPECT(told(OSK_QDO_MOVE_TO_NODE, ANNA, CHAIR, 0) && !strcmp(G.s, "Seat") && p[0] == 100.f);
    N("objectreference", "movetointeractionlocation", ANNA, O(CHAIR));
    EXPECT(told(OSK_QDO_INTERACTION_LOCATION, ANNA, CHAIR, 0));
    G.refuse = 1;
    N("objectreference", "movetonode", ANNA, O(CHAIR), S("Seat")), N("objectreference", "movetointeractionlocation", BORIS, O(DOOR_O));
    EXPECT(far_from(ANNA, CHAIR) == 0.f && far_from(BORIS, DOOR_O) == 0.f);
    G.refuse = 0, memset(G.action, 0, sizeof G.action);
    /* cells */
    N("cell", "setfogplanes", CELL, F(100.f), F(900.f));
    EXPECT(told(OSK_QDO_FOG, CELL, OSK_QFOG_PLANES, 0) && floats(2, 100., 900.));
    N("cell", "setfogpower", CELL, F(0.7f));
    EXPECT(told(OSK_QDO_FOG, CELL, OSK_QFOG_POWER, 0) && floats(1, .7));
    N("cell", "setfogcolor", CELL, I(255), I(0), I(51), I(102), I(153), I(204));
    EXPECT(told(OSK_QDO_FOG, CELL, OSK_QFOG_COLOR, 0) && floats(6, 1., 0., .2, .4, .6, .8));
    CALL0("cell", "reset", CELL2);
    EXPECT(told(OSK_QDO_CELL_RESET, CELL2, 0, 0));
    /* sounds, effects, spells, weapons, the sky */
    static const struct { const char *fn; u32 op; int arg; } sc[] = {{"mute", OSK_QSND_MUTE, 0}, {"unmute", OSK_QSND_UNMUTE, 0}, {"pause", OSK_QSND_PAUSE, 0}, {"unpause", OSK_QSND_UNPAUSE, 0}, {"setvolume", OSK_QSND_VOLUME, 1}, {"setfrequency", OSK_QSND_FREQUENCY, 1}};
    for (u32 i = 0; i < OSK_ARRAY_COUNT(sc); i++) {
        const OskScriptValue half = F(0.5f);
        call("soundcategory", sc[i].fn, 0x910, (u32)sc[i].arg, &half);
        EXPECT(told(OSK_QDO_SOUND_CATEGORY, 0x910, sc[i].op, 0) && floats(1, sc[i].arg ? .5 : 0.));
    }
    N("sound", "setinstancevolume", 0, I(31), F(0.3f));
    EXPECT(told(OSK_QDO_SOUND_VOLUME, 0, 31, 0) && floats(1, .3));
    N("effectshader", "play", SHADER, O(ANNA), F(2.f));
    EXPECT(told(OSK_QDO_SHADER, ANNA, SHADER, 1) && floats(1, 2.));
    N("effectshader", "stop", SHADER, O(ANNA));
    EXPECT(told(OSK_QDO_SHADER, ANNA, SHADER, 0));
    N("shaderparticlegeometry", "apply", 0x911, F(1.5f));
    EXPECT(told(OSK_QDO_SHADER_PARTICLES, 0, 0x911, 1) && floats(1, 1.5));
    N("shaderparticlegeometry", "remove", 0x911, F(0.5f));
    EXPECT(told(OSK_QDO_SHADER_PARTICLES, 0, 0x911, 0));
    CALL0("spell", "preload", SPELL);
    EXPECT(told(OSK_QDO_PRELOAD_SPELL, 0, SPELL, 1));
    CALL0("spell", "unload", SPELL);
    EXPECT(told(OSK_QDO_PRELOAD_SPELL, 0, SPELL, 0));
    N("weapon", "fire", SWORD, O(CRATE), O(0x912));
    EXPECT(told(OSK_QDO_FIRE_WEAPON, CRATE, SWORD, 0x912));
    EXPECT(N0i("weather", "getclassification", WEATHER) == 1 && N0i("weather", "getclassification", 0x999) == -1);
    tells(OSK_QASK_WEATHER_OUT, 0, 0, as_form(WEATHER));
    EXPECT(N0u("weather", "getoutgoingweather", 0) == WEATHER);
    EXPECT(N0i("weather", "getskymode", 0) == 1); /* indoors */
    tells(OSK_QASK_SKY_MODE, 0, 0, 2.f);
    EXPECT(N0i("weather", "getskymode", 0) == 2);
    tells(OSK_QASK_CRIME_GROUP, FACTION, FAC_PAL, 1.f);
    EXPECT(Nb("faction", "isfactionincrimegroup", FACTION, O(FAC_PAL)) && !Nb("faction", "isfactionincrimegroup", FACTION, O(FAC_FOE)));
    world_close(&W);
    s_t.obnd = NULL;
}
static void town_game2(void) {
    town_open();
    /* told without an argument, or with a switch */
    static const struct { const char *cls, *fn, *args; int what; u32 a; } g[] = {
        {"debug", "toggleai", "", OSK_QDO_TOGGLE_AI, 0}, {"debug", "togglecollisions", "", OSK_QDO_TOGGLE_COLLISIONS, 0}, {"debug", "togglemenus", "", OSK_QDO_TOGGLE_MENUS, 0}, {"debug", "quitgame", "", OSK_QDO_QUIT, 0},
        {"debug", "setfootik", "0", OSK_QDO_FOOT_IK, 0}, {"debug", "setfootik", "1", OSK_QDO_FOOT_IK, 1}, {"debug", "centeroncell", "s", OSK_QDO_CENTER_ON_CELL, 0}, {"debug", "centeroncellandwait", "s", OSK_QDO_CENTER_ON_CELL, 1},
        {"debug", "playermovetoandwait", "s", OSK_QDO_CENTER_ON_CELL, 1}, {"debug", "takescreenshot", "s", OSK_QDO_SCREENSHOT, 0}, {"game", "sendwerewolftransformation", "", OSK_QDO_WEREWOLF, 0}, {"game", "showlimitedracemenu", "", OSK_QDO_LIMITED_RACE_MENU, 0},
        {"game", "setsungazeimagespacemodifier", "o", OSK_QDO_SUN_GAZE, 0x920}, {"game", "setplayerreportcrime", "0", OSK_QDO_REPORT_CRIME, 0}, {"game", "setplayerreportcrime", "1", OSK_QDO_REPORT_CRIME, 1}, {"game", "precachechargen", "", OSK_QDO_CHARGEN_PRECACHE, 1},
        {"game", "precachechargenclear", "", OSK_QDO_CHARGEN_PRECACHE, 0}, {"game", "addachievement", "i", OSK_QDO_ACHIEVEMENT, 12}, {"game", "requestmodel", "s", OSK_QDO_REQUEST_MODEL, 0}, {"game", "setallowflyingmountlandingrequests", "1", OSK_QDO_FLYING_MOUNT_LANDING, 1},
        {"game", "setcameratarget", "o", OSK_QDO_CAMERA_TARGET, 0x920}, {"game", "triggerscreenblood", "i", OSK_QDO_SCREEN_BLOOD, 12}};
    for (u32 i = 0; i < OSK_ARRAY_COUNT(g); i++) {
        const char c = g[i].args[0];
        const OskScriptValue v = c == 's' ? S("A Name") : c == 'i' ? I(12) : c == 'o' ? O(0x920) : B(c == '1');
        call(g[i].cls, g[i].fn, 0, c != 0, &v);
        EXPECT(told(g[i].what, 0, g[i].a, 0) && !strcmp(G.s, c == 's' ? "A Name" : ""));
    }
    N("game", "playbink", 0, S("intro.bik"), B(1), B(0), B(1), B(0));
    EXPECT(told(OSK_QDO_BINK, 0, 1u | 4u, 0) && !strcmp(G.s, "intro.bik"));
    int save = 0, wait = 0, msg = 0;
    N("game", "setinchargen", 0, B(1), B(0), B(1));
    EXPECT(osk_quest_in_chargen(W.qs, &save, &wait, &msg) && save && !wait && msg && told(OSK_QDO_IN_CHARGEN, 0, 5, 0));
    N("game", "setinchargen", 0, B(0), B(0), B(0));
    EXPECT(!osk_quest_in_chargen(W.qs, &save, &wait, &msg));
    memset(G.action, 0, sizeof G.action);
    EXPECT(Nb("game", "addhavokballandsocketconstraint", 0, O(CRATE), S("a"), O(CHAIR), S("b"), F(1), F(2), F(3), F(4), F(5), F(6)) && told(OSK_QDO_HAVOK_JOINT, CRATE, CHAIR, 1) && floats(6, 1., 2., 3., 4., 5., 6.) && !strcmp(G.s, "a\nb"));
    EXPECT(Nb("game", "removehavokconstraints", 0, O(CRATE), S("a"), O(CHAIR), S("b")) && told(OSK_QDO_HAVOK_JOINT, CRATE, CHAIR, 0));
    /* on the screen */
    CALL0("game", "showtitlesequencemenu", 0);
    EXPECT(P.show[OSK_QSHOW_TITLES] == 1 && P.v == 1.f);
    CALL0("game", "hidetitlesequencemenu", 0);
    EXPECT(P.show[OSK_QSHOW_TITLES] == 2 && P.v == 0.f);
    N("game", "starttitlesequence", 0, S("Logo"));
    EXPECT(P.show[OSK_QSHOW_TITLE] == 1 && !strcmp(P.s, "Logo"));
    N("game", "sethudcartmode", 0, B(1));
    EXPECT(P.show[OSK_QSHOW_CART] == 1 && P.v == 1.f);
    N("game", "setsittingrotation", 0, F(35.f));
    EXPECT(P.show[OSK_QSHOW_SIT_TURN] == 1 && P.v == 35.f);
    N("game", "showfirstpersongeometry", 0, B(0));
    EXPECT(P.show[OSK_QSHOW_FP_GEOMETRY] == 1 && P.v == 0.f);
    CALL0("game", "showracemenu", 0);
    EXPECT(P.races == 1);
    N("game", "shakecontroller", 0, F(0.1f), F(0.8f), F(2.f));
    EXPECT(H.shake == 1 && H.f == 0.8f);
    N("message", "showashelpmessage", MESG, S("Jump"), F(5.f), F(30.f), I(3));
    EXPECT(P.help == 1 && P.form == MESG && !strcmp(P.s, "Jump") && P.v == 5.f && P.n == 3);
    N("message", "resethelpmessage", 0, S("Jump"));
    EXPECT(P.help == 2 && !P.form && !strcmp(P.s, "Jump") && P.n < 0);
    /* settings */
    N("utility", "setinibool", 0, S("bA:B"), B(1));
    EXPECT(told(OSK_QDO_INI, 0, OSK_QINI_BOOL, 1) && !strcmp(G.s, "bA:B"));
    N("utility", "setinifloat", 0, S("fA:B"), F(2.5f));
    EXPECT(G.a == OSK_QINI_FLOAT && G.f[0] == 2.5f && !strcmp(G.s, "fA:B"));
    N("utility", "setiniint", 0, S("iA:B"), I(-7));
    EXPECT(G.a == OSK_QINI_INT && (s32)G.b == -7 && G.f[0] == -7.f);
    N("utility", "setinistring", 0, S("sA:B"), S("text"));
    EXPECT(G.a == OSK_QINI_STRING && !strcmp(G.s, "sA:B\ntext") && G.action[OSK_QDO_INI] == 3);
    /* asked of the game */
    static const struct { const char *cls, *fn; int what; u32 a; } q[] = {{"game", "getrealhourspassed", OSK_QASK_REAL_HOURS, 0}, {"game", "getsunpositionx", OSK_QASK_SUN_X, 0}, {"game", "getsunpositiony", OSK_QASK_SUN_Y, 0},
        {"game", "getsunpositionz", OSK_QASK_SUN_Z, 0}, {"utility", "getaverageframerate", OSK_QASK_FRAME_RATE, 0}, {"utility", "getminframerate", OSK_QASK_FRAME_RATE, 1}, {"utility", "getmaxframerate", OSK_QASK_FRAME_RATE, 2}};
    for (u32 i = 0; i < OSK_ARRAY_COUNT(q); i++) {
        tells(q[i].what, 0, q[i].a, 3.25f + (f32)i);
        EXPECT(N0f(q[i].cls, q[i].fn, 0) == 3.25f + (f32)i);
    }
    s_tell.what = 0;
    EXPECT(!N0b("game", "isplayersungazing", 0));
    tells(OSK_QASK_SUN_GAZING, PLAYER, 0, 1.f);
    EXPECT(N0b("game", "isplayersungazing", 0));
    /* what it says it is */
    CALL0("debug", "getversionnumber", 0);
    EXPECT(!strcmp(s_said, "1.9.32.0"));
    CALL0("debug", "getplatformname", 0);
    EXPECT(!strcmp(s_said, "Win32"));
    CALL0("debug", "getconfigname", 0);
    EXPECT(!strcmp(s_said, "Release"));
    EXPECT(Nb("debug", "openuserlog", 0, S("mine")) && Nb("debug", "traceuser", 0, S("mine"), S("text"), I(0)) && N0b("game", "usinggamepad", 0));
    EXPECT(!N0i("utility", "getcurrentmemory", 0) && !N0i("utility", "getbudgetcount", 0) && !Nb("utility", "overbudget", 0, I(0)));
    N("debug", "trace", 0, S("text"), I(0)), CALL0("debug", "dbsendplayerposition", 0), N("debug", "showrefposition", 0, O(CRATE)); /* the log */
    OskScriptStats st;
    osk_script_stats(W.vm, &st);
    EXPECT(!st.unbound_native_calls && !st.errors);
    world_close(&W);
}

/* ---------------------------------------------------------------- 13: what else a condition asks */
static int entry_is(u32 func, u32 p1, const OskCondEntry *e, f32 v) { /* a perk's entry point: what is being worked out */
    OskRecCond *c = &s_cond[0];
    memset(c, 0, sizeof *c);
    c->func = (u16)func, c->value.f = v, c->param1 = p1, c->param3 = -1;
    const OskCondCtx ctx = {.subject = PLAYER, .target = PLAYER, .entry = e};
    const OskRecCondRef r = {0, 1};
    return osk_quest_cond_eval(W.qs, r, &ctx);
}
static void town_conditions2(void) {
    town_open();
    /* perks: none of it without an entry point, then each from its own field */
    const OskCondEntry brew = {.skill = -1, .effect = MGEF_H, .poison = 1}, smith = {.skill = 10, .has_action = 1, .skill_action = 2, .skill_object = SWORD_R, .attack_type = KW_FIRE}, plain_ = {.skill = -1};
    EXPECT(entry_is(500 /* EPAlchemyGetMakingPoison */, 0, &brew, 1.f) && entry_is(500, 0, &smith, 0.f) && entry_is(500, 0, NULL, 0.f));
    EXPECT(entry_is(501 /* EPAlchemyEffectHasKeyword */, KW_FIRE, &brew, 1.f) && entry_is(501, KW_METAL, &brew, 0.f) && entry_is(501, KW_FIRE, &smith, 0.f) && entry_is(501, KW_FIRE, NULL, 0.f));
    EXPECT(entry_is(681 /* EPModSkillUsage_IsAdvanceSkill */, 10, &smith, 1.f) && entry_is(681, 11, &smith, 0.f) && entry_is(681, (u32)-1, &plain_, 0.f) && entry_is(681, 10, NULL, 0.f));
    EXPECT(entry_is(691 /* EPModSkillUsage_AdvanceObjectHasKeyword */, KW_METAL, &smith, 1.f) && entry_is(691, KW_FIRE, &smith, 0.f) && entry_is(691, KW_METAL, &brew, 0.f) && entry_is(691, KW_METAL, NULL, 0.f));
    EXPECT(entry_is(692 /* EPModSkillUsage_IsAdvanceAction */, 2, &smith, 1.f) && entry_is(692, 1, &smith, 0.f) && entry_is(692, 0, &plain_, 0.f) && entry_is(692, 0, NULL, 0.f));
    EXPECT(entry_is(697 /* IsAttackType */, KW_FIRE, &smith, 1.f) && entry_is(697, KW_METAL, &smith, 0.f) && entry_is(697, 0, &plain_, 0.f) && entry_is(697, KW_FIRE, NULL, 0.f));
    /* warned: -1 nobody, then once, twice, the last time; somebody else starts over; calling the guards is the last */
    EXPECT(is(144 /* GetTrespassWarningLevel */, 0, 0, ANNA, -1.f) && is(144, 0, 0, CRATE, -1.f));
    for (int i = 0; i < 4; i++) {
        osk_quest_trespass_warned(W.qs, ANNA, PLAYER);
        EXPECT(is(144, 0, 0, ANNA, i < 2 ? (f32)i : 2.f) && osk_quest_trespass_level(W.qs, ANNA) == (i < 2 ? i : 2) && is(144, 0, 0, BORIS, -1.f));
    }
    osk_quest_trespass_warned(W.qs, ANNA, BORIS);
    EXPECT(is(144, 0, 0, ANNA, 0.f));
    /* IsWarningAbout (FormList): the one warned off, or what it is, is in the list */
    EXPECT(is(262 /* IsWarningAbout */, LISTF, 0, ANNA, 0.f) && is(262, LISTF, 0, CRATE, 0.f) && is(262, LISTF, 0, GUARD, 0.f));
    osk_quest_trespass_warned(W.qs, GUARD, ANNA);
    EXPECT(is(262, LISTF, 0, GUARD, 1.f) && is(262, VOICES, 0, GUARD, 0.f) && is(262, LISTF, 0, ANNA, 0.f));
    N("actor", "sendtrespassalarm", BORIS, O(PLAYER));
    EXPECT(is(144, 0, 0, BORIS, 2.f) && is(61 /* GetAlarmed */, 0, 0, BORIS, 1.f));
    /* friends: by rank, or for now */
    EXPECT(is(638 /* IsInFriendStateWithPlayer */, 0, 0, GUARD, 0.f));
    N("actor", "setrelationshiprank", GUARD, O(PLAYER), I(1));
    EXPECT(is(638, 0, 0, GUARD, 1.f));
    N("actor", "setrelationshiprank", GUARD, O(PLAYER), I(0));
    EXPECT(is(638, 0, 0, GUARD, 0.f));
    N("actor", "setrelationshiprank", GUARD, O(PLAYER), I(-2)), N("actor", "setintimidated", GUARD, B(1));
    EXPECT(is(638, 0, 0, GUARD, 1.f) && is(638, 0, 0, CRATE, 0.f));
    N("actor", "setintimidated", GUARD, B(0));
    EXPECT(is(638, 0, 0, GUARD, 0.f));
    /* the eyes or behind the back */
    EXPECT(is(391 /* IsPC1stPerson */, 0, 0, PLAYER, 0.f));
    tells(OSK_QASK_FIRST_PERSON, 0, 0, 1.f);
    EXPECT(is(391, 0, 0, PLAYER, 1.f));
    s_tell.what = 0;
    const f32 jail = val(499 /* GetDaysInJail */, 0, 0, PLAYER);
    osk_stat_add("Days Jailed", 3);
    EXPECT(val(499, 0, 0, PLAYER) == jail + 3.f);
    osk_stat_add("Days Jailed", -3);
    /* both hands on one spell */
    EXPECT(is(724 /* EffectWasDualCast */, 0, 0, ANNA, 0.f));
    osk_quest_actor_motion(W.qs, ANNA, OSK_QMOT_CASTING);
    EXPECT(is(724, 0, 0, ANNA, 0.f));
    osk_quest_actor_motion(W.qs, ANNA, OSK_QMOT_CASTING | OSK_QMOT_DUAL_CASTING);
    EXPECT(is(724, 0, 0, ANNA, 1.f) && is(724, 0, 0, BORIS, 0.f));
    /* the sword in the hand: a bound one while the effect that made it lasts */
    N("objectreference", "additem", BORIS, O(GREATSWORD), I(1), B(1)), N("actor", "equipitem", BORIS, O(GREATSWORD), B(0), B(1));
    const OskRecMgef was = s_mgef[0];
    s_mgef[0].archetype = OSK_MGEF_ARCH_BOUND_WEAPON, s_mgef[0].assoc_item = GREATSWORD;
    EXPECT(is(706 /* HasBoundWeaponEquipped */, 1, 0, BORIS, 0.f));
    osk_quest_magic_effect_applied_ex(W.qs, BORIS, BORIS, EFFECT, 1.f, 0.f);
    EXPECT(is(706, 1, 0, BORIS, 1.f) && is(706, 2, 0, BORIS, 0.f) && is(706, 1, 0, ANNA, 0.f));
    s_mgef[0].assoc_item = SWORD;
    EXPECT(is(706, 1, 0, BORIS, 0.f)); /* it made another one */
    s_mgef[0].assoc_item = GREATSWORD, tick(1.2f);
    EXPECT(is(706, 1, 0, BORIS, 0.f));
    s_mgef[0] = was;
    /* the player: how fast, which way; through a door */
    EXPECT(is(142 /* GetWalkSpeed */, 0, 0, ANNA, 95.f) && is(142, 0, 0, CRATE, 0.f));
    f32 pp[3] = {0.f, 0.f, 0.f};
    osk_quest_sys_set_player(W.qs, pp, 0, CELL), tick(0.1f);
    EXPECT(is(623 /* GetMovementSpeed */, 0, 0, PLAYER, 0.f) && is(589 /* GetMovementDirection */, 0, 0, PLAYER, 0.f) && is(358 /* IsPlayerMovingIntoNewSpace */, 0, 0, PLAYER, 0.f));
    pp[0] = 3.f, pp[1] = -4.f, pp[2] = 12.f;
    osk_quest_sys_set_player(W.qs, pp, 0, CELL), osk_quest_sys_update(W.qs, 0.05f, 0);
    EXPECT(near(val(446 /* GetVelocity */, 'X', 0, PLAYER), 60.f) && near(val(446, 'Y', 0, PLAYER), -80.f) && near(val(446, 'Z', 0, PLAYER), 240.f) && fabsf(val(623, 0, 0, PLAYER) - 260.f) < 0.01f && !is(589, 0, 0, PLAYER, 0.f));
    osk_quest_sys_set_player(W.qs, pp, 0, CELL2), osk_quest_sys_update(W.qs, 0.05f, 0);
    EXPECT(is(358, 0, 0, PLAYER, 1.f) && is(623, 0, 0, PLAYER, 0.f));
    osk_quest_sys_update(W.qs, 0.05f, 0);
    EXPECT(is(358, 0, 0, PLAYER, 0.f));
    world_close(&W);
    /* somebody on the way: at walking speed toward where they go, the side of them that is */
    const Step go = {OSK_AIPROC_TRAVEL, OSK_AIIN_LOCATION, OSK_PLOC_NEAR_REF, DOOR_O, 100, 0.f, 0, 0, 0.f, 0};
    at_work(4, &go, 1, 0, 0);
    WAIT_FOR(is(25 /* IsMoving */, 0, 0, BORIS, 1.f), 2.f);
    f32 a[3], b[3];
    place_of(BORIS, a), place_of(DOOR_O, b);
    const f32 dx = b[0] - a[0], dy = b[1] - a[1], d = sqrtf(dx * dx + dy * dy), sp = val(623, 0, 0, BORIS);
    EXPECT(sp > 50.f && near(val(683 /* GetPathingCurrentSpeed */, 0, 0, BORIS), sp) && near(val(621 /* GetPathingTargetSpeed */, 0, 0, BORIS), sp) && is(623, 0, 0, ANNA, 0.f));
    EXPECT(fabsf(val(446, 'X', 0, BORIS) - dx / d * sp) < 1.f && fabsf(val(446, 'Y', 0, BORIS) - dy / d * sp) < 1.f && is(446, 'Z', 0, BORIS, 0.f));
    const f32 way = atan2f(dx, dy) * 57.29578f;
    for (int k = 0; k < 4; k++) { /* faces so that it goes ahead, right, back, left */
        N("objectreference", "setangle", BORIS, F(0.f), F(0.f), F(way - 90.f * (f32)k));
        const f32 turn = val(620 /* GetPathingTargetAngleOffset */, 'Z', 0, BORIS);
        EXPECT(is(589, 0, 0, BORIS, (f32)k + 1.f) && (fabsf(turn - 90.f * (f32)k) < 1.f || fabsf(turn - 90.f * (f32)k - 360.f) < 1.f));
        EXPECT(val(622 /* GetPathingTargetSpeedAngle */, 'Z', 0, BORIS) == turn && val(684 /* GetPathingCurrentSpeedAngle */, 'Z', 0, BORIS) == turn);
    }
    /* who is left of those that fight the player */
    EXPECT(is(674 /* IsLastHostileActor */, 0, 0, BORIS, 0.f));
    N("actor", "startcombat", BORIS, O(PLAYER));
    EXPECT(is(674, 0, 0, BORIS, 1.f) && is(674, 0, 0, ANNA, 0.f));
    world_close(&W);
    s_t.pkai = s_t.qapk = NULL;
}

/* ---------------------------------------------------------------- 14: cells, boxes, who activates whom */
static void town_cells(void) {
    bind_ev(CRATE);
    town_open();
    EXPECT(near(value_of(630 /* GetVMScriptVariable */, CRATE, 0, ANNA, 0, 0, s_var[0]), 2.75f) && near(value_of(630, CRATE, 0, ANNA, 0, 0, s_var[3]), 7.f));
    EXPECT(value_of(630, CRATE, 0, ANNA, 0, 0, s_var[2]) < 1e-3f && value_of(630, CHAIR, 0, ANNA, 0, 0, s_var[3]) < 1e-3f);
    EXPECT(near(value_of(629 /* GetVMQuestVariable */, CRATE, 0, ANNA, 0, 0, s_var[3]), 7.f)); /* the same, of the form it names */
    N("objectreference", "moveto", CRATE, O(CHAIR), F(0.f), F(0.f), F(0.f), B(1));
    hush(0.1f);
    EXPECT(!times(EV_ATTACHED) && !times(EV_DETACHED)); /* across the room */
    N("objectreference", "moveto", CRATE, O(EXT), F(0.f), F(0.f), F(0.f), B(1));
    tick(0.1f);
    EXPECT(times(EV_DETACHED) == 1 && !times(EV_ATTACHED));
    hush(0.f);
    N("objectreference", "moveto", CRATE, O(CHAIR), F(0.f), F(0.f), F(0.f), B(1));
    tick(0.1f);
    EXPECT(times(EV_ATTACHED) == 1 && !times(EV_DETACHED));
    N("objectreference", "moveto", CRATE, O(EXT), F(0.f), F(0.f), F(0.f), B(1)), tick(0.1f), hush(0.f);
    CALL0("objectreference", "movetomyeditorlocation", CRATE), tick(0.1f);
    EXPECT(times(EV_ATTACHED) == 1);
    world_close(&W);
    bind_ev(EFFECT); /* the script of an enchantment on the bow */
    town_open();
    osk_quest_magic_effect_applied_ex(W.qs, PLAYER, PLAYER, EFFECT, 60.f, 1.f);
    hush(0.1f);
    s_nlog = 0;
    osk_quest_player_bow_shot(W.qs, SWORD, GEM, 0.75f, 1);
    tick(0.1f);
    EXPECT(times(EV_BOW_SHOT) == 1 && arg_heard(EV_BOW_SHOT, 0)->v.u == SWORD && arg_heard(EV_BOW_SHOT, 1)->v.u == GEM && arg_heard(EV_BOW_SHOT, 2)->v.f == 0.75f && arg_heard(EV_BOW_SHOT, 3)->v.i == 1);
    world_close(&W);
    s_town_bind = NULL;
    /* a box somebody stands in; a lever and what it works */
    static const u32 tk[] = {CHAIR}, lever[] = {DOOR_R}, worked[] = {CRATE, BASE_CRATE, 0};
    OskRecTrig box;
    memset(&box, 0, sizeof box);
    box.base = BASE_CRATE, box.cell = CELL, box.flags = OSK_TRIG_F_REF_SCRIPT | OSK_TRIG_BOX << 16, box.pos[0] = 1000.f;
    box.half[0] = box.half[1] = box.half[2] = 50.f, box.rot[0] = box.rot[4] = box.rot[8] = 1.f;
    const OskRecXapr x = {{0, 1}};
    s_t.trig = table("TRIG", sizeof box, 1, tk, &box, NULL, 0);
    s_t.xapr = table("XAPR", sizeof x, 1, lever, &x, worked, 3);
    town_open();
    EXPECT(Nb("objectreference", "isactivatechild", DOOR_R, O(CRATE)) && !Nb("objectreference", "isactivatechild", DOOR_R, O(CHAIR)) && !Nb("objectreference", "isactivatechild", CRATE, O(DOOR_R)));
    f32 p[3] = {0.f, 0.f, 0.f};
    osk_quest_sys_set_player(W.qs, p, 0, CELL), tick(0.5f);
    EXPECT(!N0i("objectreference", "gettriggerobjectcount", CHAIR));
    p[0] = 1010.f, osk_quest_sys_set_player(W.qs, p, 0, CELL), tick(0.5f);
    EXPECT(N0i("objectreference", "gettriggerobjectcount", CHAIR) == 1 && !N0i("objectreference", "gettriggerobjectcount", CRATE));
    p[0] = 0.f, osk_quest_sys_set_player(W.qs, p, 0, CELL), tick(0.5f);
    EXPECT(!N0i("objectreference", "gettriggerobjectcount", CHAIR));
    /* one animation; one of two, until its event comes */
    EXPECT(Nb("objectreference", "playgamebryoanimation", CRATE, S("Open"), B(1), F(0.f)));
    memset(G.action, 0, sizeof G.action), s_nlog = 0;
    const OskScriptValue five[5] = {S("A"), S("Done"), O(CHAIR), S("B"), S("Other")};
    begin(W.vm, "objectreference", "playsyncedanimationandwaitss", CRATE, five, 5);
    osk_quest_sys_update(W.qs, 0.1f, 0), osk_quest_sys_update(W.qs, 0.5f, 0);
    EXPECT(told(OSK_QDO_SYNCED_ANIM, CRATE, CHAIR, 0) && !strcmp(G.s, "A\nB") && !s_nlog);
    osk_quest_anim_event(W.qs, CRATE, "Other"), osk_quest_sys_update(W.qs, 0.01f, 0);
    EXPECT(!s_nlog); /* the other one's */
    osk_quest_anim_event(W.qs, CRATE, "Done"), osk_quest_sys_update(W.qs, 0.01f, 0);
    EXPECT(s_nlog == 2 && s_log[0].v.i == 1);
    EXPECT(is(521 /* IsWin32 */, 0, 0, PLAYER, 1.f) && is(309 /* IsXBox */, 0, 0, PLAYER, 0.f) && is(520 /* IsPS3 */, 0, 0, PLAYER, 0.f));
    world_close(&W);
    s_t.trig = s_t.xapr = NULL;
    /* a box that cuts people's ways, for as long as it is enabled */
    s_t.ncut = table("NCUT", sizeof box, 1, tk, &box, NULL, 0);
    town_open();
    OskQuestNavCut cut[2];
    EXPECT(osk_quest_nav_cuts(W.qs, 0, CELL, p, 100.f, cut, 2) == 1 && cut[0].ref == CHAIR && cut[0].pos[0] == 1000.f && cut[0].half[1] == 50.f && cut[0].axis[0] == 1.f);
    EXPECT(!osk_quest_nav_cuts(W.qs, 0, CELL + 1u, p, 100.f, cut, 2));
    CALL("objectreference", "disable", CHAIR, B(0)), tick(0.1f);
    EXPECT(!osk_quest_nav_cuts(W.qs, 0, CELL, p, 100.f, cut, 2));
    world_close(&W);
    s_t.ncut = NULL;
}

/* Issue #33 regression test: while an NPC is actively talking to the player (osk_quest_set_talking),
 * quest_ai must pause their travel/sandbox package so they never walk away or cross a load door mid-dialogue,
 * and resume cleanly as soon as dialogue ends. */
static void test_issue33_dialogue_pauses_ai(void) {
    town_open();
    f32 p0[3] = {0.f, 0.f, 0.f}, p1[3] = {0.f, 0.f, 0.f}, p2[3] = {0.f, 0.f, 0.f};
    u32 w0 = 0, c0 = 0;
    osk_quest_ref_position(W.qs, GUARD, p0, &w0, &c0);
    osk_quest_set_talking(W.qs, GUARD);
    OskQuestAiDirective d;
    memset(&d, 0, sizeof d);
    for (int i = 0; i < 30; i++) osk_quest_sys_update(W.qs, 0.25f, 0);
    osk_quest_ref_position(W.qs, GUARD, p1, &w0, &c0);
    EXPECT(fabsf(p1[0] - p0[0]) < 1.f && fabsf(p1[1] - p0[1]) < 1.f);
    EXPECT(!osk_quest_ai_directive(W.qs, GUARD, &d) || !d.walking);
    osk_quest_set_talking(W.qs, 0);
    for (int i = 0; i < 4; i++) osk_quest_sys_update(W.qs, 0.25f, 0);
    osk_quest_ref_position(W.qs, GUARD, p2, &w0, &c0);
    EXPECT(c0 == CELL);
    world_close(&W);
}

int main(void) {
    make_scripts();
    make_tables();
    test_vm_saves();
    test_vm_locks();
    test_vm_lru();
    test_latent_natives();
    test_natives();
    test_list_rewards();
    test_conditions();
    test_story(0);
    test_story(50);
    test_speech();
    test_live_events();
    test_perk_speech();
    make_town();
    town_forms_quests();
    town_factions_places();
    town_things();
    town_people();
    town_game();
    town_conditions();
    town_work();
    town_events();
    town_filters();
    town_glides();
    town_work2();
    town_actors2();
    town_things2();
    town_game2();
    town_conditions2();
    town_cells();
    test_issue33_dialogue_pauses_ai();
    CHECK(!s_miss);
    printf("papyrus/quest parity: ok\n");
    return 0;
}
