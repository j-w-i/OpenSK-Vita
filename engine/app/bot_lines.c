#include "app/bot_lines.h"
#include "core/log.h"
#include <math.h>
#include <string.h>

/* Where a quest begins that shows no marker for it: the person, the thing or the place that starts it when the player comes
 * there (Skyrim.esm: the quests' own dialogue, triggers and location events). */
static const struct { const char *quest; u32 ref; } k_begin[] = {
    {"DA01", 0x00028AD1u},      /* Aranea Ienith at Azura's shrine */
    {"DA02", 0x00033DCDu},      /* the shrine of Boethiah */
    {"DA03Start", 0x0003A19Fu}, /* Lod, in Falkreath */
    {"DA04", 0x0002D511u},      /* Septimus Signus's outpost */
    {"DA05", 0x0002ABBDu},      /* Sinding, in Falkreath's jail */
    {"DA06", 0x00019E19u},      /* Atub, at Largashbur */
    {"DA07intro", 0x000240CEu}, /* Silus Vesuius, in Dawnstar */
    {"DA08", 0x0001A66Eu},      /* Hulda, in the Bannered Mare */
    {"DA09", 0x0004E4D6u},      /* Meridia's statue on Mount Kilkreath */
    {"DA10", 0x000A733Cu},      /* Vigilant Tyranus, in Markarth */
    {"DA11Intro", 0x0001BB8Fu}, /* Brother Verulus, in Understone Keep */
    {"DA13", 0x0008998Cu},      /* Kesh the Clean */
    {"DA14Start", 0x000A96A0u}, /* Sam Guevenne, in the inn */
    {"DA15", 0x000198DCu},      /* Dervenin, in Solitude */
    {"DA16", 0x00024280u},      /* Erandur, in the Windpeak Inn */
};

u32 osk_bot_line_begins(const OskQuestSys *qs, u32 quest) {
    const char *e = osk_quest_edid(qs, quest);
    for (u32 i = 0; e && i < OSK_ARRAY_COUNT(k_begin); i++)
        if (!strcmp(e, k_begin[i].quest)) return k_begin[i].ref;
    return 0;
}

/* What stands far off or out of reach and is used through something else (a script's Activate on it). */
static const struct { u32 ref, by; } k_through[] = {
    {0x00092493u, 0x0004C445u}, /* DA01: Azura's voice, on her statue's hand: the altar at its feet */
};
static void through(const OskQuestSys *qs, OskQuestTarget *t) {
    OskQuestTarget by;
    for (u32 i = 0; i < OSK_ARRAY_COUNT(k_through); i++)
        if (t->alias_ref == k_through[i].ref && osk_quest_ref_target(qs, t->quest, k_through[i].by, &by)) {
            by.objective = t->objective;
            *t = by;
            return;
        }
}

static int is_foe(void *user, u32 ref) {
    OskQuestSys *qs = (OskQuestSys *)user;
    return osk_quest_ref_is_actor(qs, ref) && !osk_quest_ref_dead(qs, ref) && osk_quest_ref_disabled(qs, ref) <= 0 && osk_quest_actor_hostile(qs, ref);
}
/* the nearest to him first, those in this space before the others */
static void nearest_first(OskQuestTarget *t, u32 n, const f32 me[3]) {
    u32 k = 0;
    f32 best = 1e30f;
    for (u32 i = 0; i < n; i++) {
        const f32 d = hypotf(t[i].pos[0] - me[0], t[i].pos[1] - me[1]) + (t[i].in_player_space ? 0.f : 1e9f) + (t[i].door ? 1e5f : 0.f);
        if (d < best) best = d, k = i;
    }
    if (k) { const OskQuestTarget x = t[0]; t[0] = t[k], t[k] = x; }
}

u32 osk_bot_line_targets(OskQuestSys *qs, u32 quest, int (*mine)(const OskQuestSys *, u32), int (*says)(void *, u32),
                         const f32 me[3], f32 now, OskQuestTarget *t, u32 n, u32 cap) {
    static struct { u32 ref; s32 stage; } been[16]; /* places he stood at, on that stage */
    static u32 nbeen, last_quest, told;
    static s32 last_stage;
    static f32 since, next;
    static OskQuestTarget kept[8];
    static u32 nkept;
    const s32 stage = quest ? osk_quest_get_stage(qs, quest) : 0;
    if (quest != last_quest || stage != last_stage) last_quest = quest, last_stage = stage, since = now, next = 0.f, nkept = 0;
    u32 m = 0;
    for (u32 i = 0; i < n; i++) {
        if (!mine(qs, t[i].quest)) continue;
        const u32 kind = t[i].alias_ref ? osk_quest_ref_kind(qs, t[i].alias_ref) : 0;
        if (kind == OSK_FOURCC('S', 'T', 'A', 'T') || t[i].approx) { /* a place, a town: seen once he stands there */
            u32 k = 0;
            while (k < OSK_ARRAY_COUNT(been) && !(been[k].ref == t[i].alias_ref && been[k].stage == stage)) k++;
            if (k < OSK_ARRAY_COUNT(been)) continue;
            if (!t[i].door && t[i].in_player_space && now - since > 20.f && hypotf(t[i].pos[0] - me[0], t[i].pos[1] - me[1]) < 1800.f) {
                been[nbeen % OSK_ARRAY_COUNT(been)].ref = t[i].alias_ref, been[nbeen++ % OSK_ARRAY_COUNT(been)].stage = stage;
                OSK_LOGI("mq: stood at %08x (%s %d): whom does it want here?", (unsigned)t[i].alias_ref, osk_quest_edid(qs, quest), (int)stage);
                continue;
            }
        }
        if (m != i) t[m] = t[i];
        through(qs, &t[m++]);
    }
    if (m || !quest || !cap || now - since < 5.f) return m; /* (a new stage first sets its scene up) */
    if (now >= next) {
        next = now + 1.f;
        u32 q = quest;
        const char *what = "it begins here";
        /* (only before it has begun: afterwards the way on is not back at its beginning) */
        const int runs = osk_quest_is_running(qs, quest);
        const u32 at = !runs || stage < 10 ? osk_bot_line_begins(qs, quest) : 0;
        nkept = at ? (u32)osk_quest_ref_target(qs, quest, at, &kept[0]) : 0;
        if (!nkept && runs) what = "foe", nkept = osk_quest_alias_targets(qs, quest, is_foe, qs, kept, OSK_ARRAY_COUNT(kept));
        if (!nkept && runs) what = "has a new line", nkept = osk_quest_alias_targets(qs, quest, says, &q, kept, OSK_ARRAY_COUNT(kept));
        nearest_first(kept, nkept, me);
        if (nkept && kept[0].alias_ref != told)
            told = kept[0].alias_ref, OSK_LOGI("mq: %s %d without a marker: to %08x (%s)", osk_quest_edid(qs, quest), (int)stage, (unsigned)told, what);
    }
    const u32 k = nkept < cap ? nkept : cap;
    memcpy(t, kept, k * sizeof *t);
    return k;
}
