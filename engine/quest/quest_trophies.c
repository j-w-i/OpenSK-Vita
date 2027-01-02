/* The trophies of a loaded game. The game's own scripts award them: every quest, and AchievementsScript for what is counted,
 * calls Game.AddAchievement with the trophy's number in the PlayStation version's set (1..75; 0 is the platinum one, which the
 * system adds). Nothing here decides when one is earned from now on. But a save from before there were trophies has most of
 * those calls behind it, so what it still shows of them is told once more after loading. Not to be seen in a save, and told
 * when it happens again: War Hero, Auriel's Bow, A New You, Legend, Architect, Master Architect. */
#include "quest/quest_internal.h"

#include "game/stats.h"

#include <string.h>

#define ACHIEVEMENTS_QUEST 0x000FC85Du

/* The stage whose fragment awards it. */
static const struct { u32 quest; u16 stage; u8 id; } k_stages[] = {
    {0x0003372Bu, 900, 1},  {0x000D0800u, 190, 2},  {0x000242BAu, 160, 3},  {0x00035D5Fu, 250, 4},  {0x00035D5Fu, 255, 4},
    {0x00036192u, 280, 5},  {0x0002D516u, 100, 6},  {0x00044C56u, 220, 7},  {0x00046EF2u, 200, 8},  {0x0004B2D9u, 100, 9},
    {0x0001CEF4u, 25, 10},  {0x0001CEF4u, 30, 10},  {0x0001CEF6u, 200, 11}, {0x0001F251u, 30, 12},  {0x0001F256u, 200, 13},
    {0x0001F258u, 200, 14}, {0x0001F326u, 200, 15}, {0x00021555u, 200, 16}, {0x000D7D69u, 200, 17}, {0x0001EA51u, 200, 18},
    {0x0001EA54u, 200, 19}, {0x0001EA59u, 200, 20}, {0x000D517Au, 200, 21}, {0x000E2D29u, 200, 21}, {0x000D1444u, 330, 23},
    {0x0007404Eu, 100, 33}, /* (the wedding) */
    /* Dawnguard */
    {0x0200352Au, 200, 51}, {0x02002850u, 200, 52}, {0x02007C25u, 200, 53}, {0x0200C73Au, 60, 55},
    /* Hearthfire: a plot of land of the three */
    {0x0300305Eu, 100, 62}, {0x0300BE09u, 100, 62}, {0x03010BEEu, 100, 62},
    /* Dragonborn */
    {0x04016E02u, 100, 66}, {0x04017F8Fu, 200, 67}, {0x04016E1Fu, 550, 68}, {0x040179D7u, 550, 69}, {0x04018B14u, 200, 74},
};
/* What a script counts for itself: at so many it is earned. */
static const struct { u32 quest; const char *script, *var; u8 n, id; } k_counts[] = {
    {ACHIEVEMENTS_QUEST, "achievementsscript", "::hardworkerdone_var", 1, 26},
    {ACHIEVEMENTS_QUEST, "achievementsscript", "daedricartifactcount", 1, 41},
    {ACHIEVEMENTS_QUEST, "achievementsscript", "daedricartifactcount", 15, 42},
    {0x030042B4u, "byohrelationshipadoptionscript", "::numchildrenadopted_var", 1, 61},
    {0x04016E21u, "dlc2bookdungeoncontrollerscript", "iblackbookfinishedcount", 5, 71},
    {0x040179E2u, "dlc2tamedragonscript", "idragonsriddencount", 5, 73},
};
/* The journal's lines the scripts ask for where the thing happens. (Those AchievementsScript waits for it is told again.) */
static const struct { const char *stat[3]; u8 n, id; } k_stats[] = {
    {{"Side Quests Completed"}, 10, 24}, {{"Persuasions", "Bribes", "Intimidations"}, 1, 28}, {{"Standing Stones Found"}, 13, 30},
    {{"Houses Owned"}, 1, 31},           {{"Jail Escapes"}, 1, 32},
};

static s32 count_of(OskQuestSys *qs, u32 quest, const char *script, const char *var) {
    OskScriptValue v;
    const OskScriptInst i = osk_script_instance_find(qs->vm, quest, 0, osk_script_name(qs->vm, script));
    return i && osk_script_instance_get_var(qs->vm, i, osk_script_name(qs->vm, var), &v) == OSK_OK && (v.type == OSK_SCR_T_INT || v.type == OSK_SCR_T_BOOL) ? v.v.i : 0;
}
static void earned(OskQuestSys *qs, u32 id) {
    if (qs->cb.action) qs->cb.action(qs->cb.user, OSK_QDO_ACHIEVEMENT, 0, id, 0, NULL, 0, NULL);
}
static void tell(OskQuestSys *qs, const char *stat, s32 value) { /* AchievementsScript alone: a count like any other to everybody else */
    const OskScriptValue a[2] = {osk_script_string(qs->vm, stat), osk_script_int(value)};
    osk_script_send_event(qs->vm, osk_script_obj(ACHIEVEMENTS_QUEST, 0), osk_script_name(qs->vm, "ontrackedstatsevent"), a, 2);
}

void osk_quest_trophies_earned(OskQuestSys *qs, s32 level, s32 skill) {
    if (!qs || !qs->vm) return;
    for (u32 i = 0; i < OSK_ARRAY_COUNT(k_stages); i++)
        if (osk_quest_stage_done(qs, k_stages[i].quest, k_stages[i].stage)) earned(qs, k_stages[i].id);
    for (u32 i = 0; i < OSK_ARRAY_COUNT(k_counts); i++)
        if (count_of(qs, k_counts[i].quest, k_counts[i].script, k_counts[i].var) >= k_counts[i].n) earned(qs, k_counts[i].id);
    for (u32 i = 0; i < OSK_ARRAY_COUNT(k_stats); i++) {
        u32 ok = 0;
        for (u32 k = 0; k < 3; k++) ok += !k_stats[i].stat[k] || osk_stat_get(k_stats[i].stat[k]) >= k_stats[i].n;
        if (ok == 3) earned(qs, k_stats[i].id);
    }
    /* those that hang on more than one thing */
    const u32 ld = 0x02005817u; /* Lost to the Ages: done with the forge, not given up */
    if (osk_quest_stage_done(qs, ld, 255) && (osk_quest_stage_done(qs, ld, 100) || osk_quest_stage_done(qs, ld, 110) || osk_quest_stage_done(qs, ld, 130))) earned(qs, 54);
    if (osk_quest_stage_done(qs, 0x0300305Eu, 100) && osk_quest_stage_done(qs, 0x0300BE09u, 100) && osk_quest_stage_done(qs, 0x03010BEEu, 100)) earned(qs, 64);
    if (osk_quest_global(qs, 0x04027434u) >= 3.f) earned(qs, 70); /* DLC2WWDragonAspect: the words of it he knows */
    /* (a perk less than all is never enough: where the add-on is not there, the global is 0) */
    const f32 wolf = osk_quest_global(qs, 0x02017E8Fu), lord = osk_quest_global(qs, 0x02017E8Eu); /* DLC1WerewolfMaxPerks, DLC1VampireMaxPerks */
    if (wolf > 0.f && (f32)osk_stat_get("NumWerewolfPerks") >= wolf) earned(qs, 57);
    if (lord > 0.f && (f32)osk_stat_get("NumVampirePerks") >= lord) earned(qs, 58);

    const char *name = NULL;
    s32 v = 0;
    for (u32 i = 0; osk_stat_line(i, &name, &v); i++)
        if (v > 0 && strcmp(name, "Skill Increases")) tell(qs, name, v);
    tell(qs, "Skill Increases", skill);
    tell(qs, "Level Increases", level);
}
