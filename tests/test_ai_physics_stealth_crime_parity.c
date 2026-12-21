/* Comprehensive Skyrim LE 1:1 parity & performance test suite covering:
 *   1. 4-tier actor process levels, amortized off-cell scheduler (<10 us budget), cross-cell travel & respawns
 *   2. Missing AI package procedures (SANDBOX, WANDER, HOLD_POSITION, WAIT, GUARD, PURSUE, DIALOGUE, DONE,
 *      TreeConditionalItem)
 *   3. Full Combat AI (TESCombatStyle tactics, bash, power attacks, stagger, disarm, yield/flee, spells/scrolls/staves/torches)
 *      & Companions/Followers (SetDoingFavor, auto-equip scoring, carry weight, marriage 100g/day, dedicated slots)
 *   4. Navmesh parity (Havok-body navcut, multi-cell door-link Dijkstra, cover-edge tactical query, nav area)
 *   5. hkb Behavior Variables & WaitForAnimationEvent, 16-phoneme visemes/TRDT emotions/blink/head gestures,
 *      Powered Ragdoll (bEnableHavokHit flinch, hkbGetUpModifier face-up/down blend, ragdoll contacts, buoyancy)
 *   6. Crime, FACT CRVA, Playable Jail, Evidence & Belongings Chests, Thane immunity, Thieves Guild bribe, GMSTs
 *   7. Stateful Stealth (per-NPC DetectionState 0..100, decay, LKP, ally alert sharing, NPC-vs-NPC, dynamic light)
 *   8. Physics Constraints (6 PBD kinds), Traps (bhkTrapListener), Water Buoyancy & River Flow, MQ101 Cart Tether
 *   9. Off-center Grab Torque & Ragdoll Drag, Horse Swimming/Dismount/Trample/AI, Dragon Riding state machine
 *  10. Zero-Cost World Parity (9 fade sub-contexts, FOV LOD scale C, land LOD drop/fade, per-tree BTT hide table) */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <osk/actors.h>
#include <osk/packages.h>
#include <osk/records.h>
#include <osk/records_ai.h>
#include <osk/records_quest.h>
#include <osk/types.h>

#include "actor/actor.h"
#include "actor/nav.h"
#include "actor/ragdoll.h"
#include "actor/schedule.h"
#include "anim/anim.h"
#include "game/collision.h"
#include "game/crime.h"
#include "game/mount.h"
#include "game/physics.h"
#include "game/stealth.h"
#include "platform/platform.h"
#include "quest/quest.h"
#include "world/world.h"

static int g_checks = 0;
static int g_fails = 0;

#define CHECK(cond)                                                                         \
    do {                                                                                    \
        g_checks++;                                                                         \
        if (!(cond)) {                                                                      \
            g_fails++;                                                                      \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                          \
        }                                                                                   \
    } while (0)

#define CHECK_NEAR(a, b, eps) CHECK(fabsf((a) - (b)) <= (eps))

static u64 now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (u64)ts.tv_sec * 1000000ull + (u64)(ts.tv_nsec / 1000);
}

/* ============================================================================
 * 1. 4-TIER PROCESS LEVELS & AMORTIZED OFF-CELL SCHEDULER
 * ============================================================================ */
static u32 g_respawn_count = 0;
static u32 g_last_respawn_ref = 0;
static void on_sim_respawn(void *user, u32 ref) {
    (void)user;
    g_respawn_count++;
    g_last_respawn_ref = ref;
}

static void test_process_levels_and_batch_sched(void) {
    /* Synthetic PACK + ASCH tables: 2 packages per actor:
     *   0x9001: sleep 22:00..06:00 at interior cell 0x2001 (100, 100, 0)
     *   0x9002: sandbox 06:00..22:00 at exterior world 0x3C (4000, 4000, 0) */
    OskRecPackage packs[2];
    memset(packs, 0, sizeof(packs));
    packs[0].proc = OSK_PROC_SLEEP;
    packs[0].day_of_week = -1;
    packs[0].month = -1;
    packs[0].hour = 22;
    packs[0].duration = 8 * 60;
    packs[0].loc_type = OSK_PLOC_IN_CELL;
    packs[0].loc_form = 0x2001u;

    packs[1].proc = OSK_PROC_SANDBOX;
    packs[1].day_of_week = -1;
    packs[1].month = -1;
    packs[1].hour = 6;
    packs[1].duration = 16 * 60;
    packs[1].loc_type = OSK_PLOC_NEAR_REF;

    u32 pack_keys[2] = {0x9001u, 0x9002u};
    u8 pack_buf[sizeof(OskRecTableHeader) + sizeof(pack_keys) + sizeof(packs)];
    OskRecTableHeader *ph = (OskRecTableHeader *)pack_buf;
    memset(ph, 0, sizeof(*ph));
    ph->magic = OSK_RECORDS_MAGIC;
    ph->version = OSK_RECORDS_VERSION;
    ph->rec_type = OSK_FOURCC('P', 'A', 'C', 'K');
    ph->count = 2;
    ph->row_size = sizeof(OskRecPackage);
    ph->keys_offset = sizeof(OskRecTableHeader);
    ph->rows_offset = ph->keys_offset + sizeof(pack_keys);
    memcpy(pack_buf + ph->keys_offset, pack_keys, sizeof(pack_keys));
    memcpy(pack_buf + ph->rows_offset, packs, sizeof(packs));

    u32 asch_keys[1] = {0x5001u};
    OskRecActorSched asch_rows[1];
    memset(asch_rows, 0, sizeof(asch_rows));
    asch_rows[0].npc = 0x5001u;
    asch_rows[0].flags = OSK_ASCH_F_MOVES;
    asch_rows[0].entries.first = 0;
    asch_rows[0].entries.count = 2;
    OskRecSchedEntry asch_entries[2];
    memset(asch_entries, 0, sizeof(asch_entries));
    asch_entries[0].package = 0x9001u;
    asch_entries[0].cell = 0x2001u;
    asch_entries[0].pos[0] = 100.f; asch_entries[0].pos[1] = 100.f;
    asch_entries[1].package = 0x9002u;
    asch_entries[1].world = 0x3Cu;
    asch_entries[1].pos[0] = 4000.f; asch_entries[1].pos[1] = 4000.f;
    asch_entries[1].flags = OSK_SCHED_F_EXTERIOR;

    u8 asch_buf[sizeof(OskRecTableHeader) + sizeof(asch_keys) + sizeof(asch_rows) + sizeof(asch_entries)];
    OskRecTableHeader *ah = (OskRecTableHeader *)asch_buf;
    memset(ah, 0, sizeof(*ah));
    ah->magic = OSK_RECORDS_MAGIC;
    ah->version = OSK_RECORDS_VERSION;
    ah->rec_type = OSK_FOURCC('A', 'S', 'C', 'H');
    ah->count = 1;
    ah->row_size = sizeof(OskRecActorSched);
    ah->keys_offset = sizeof(OskRecTableHeader);
    ah->rows_offset = ah->keys_offset + sizeof(asch_keys);
    ah->lists_offset = ah->rows_offset + sizeof(asch_rows);
    ah->lists_count = (u32)(sizeof(asch_entries) / (sizeof(u32)));
    memcpy(asch_buf + ah->keys_offset, asch_keys, sizeof(asch_keys));
    memcpy(asch_buf + ah->rows_offset, asch_rows, sizeof(asch_rows));
    memcpy(asch_buf + ah->lists_offset, asch_entries, sizeof(asch_entries));
    const OskRecActorSched *asch_row0 = (const OskRecActorSched *)(asch_buf + ah->rows_offset);

    OskSchedTables tbl;
    memset(&tbl, 0, sizeof(tbl));
    tbl.pack = pack_buf;
    tbl.asch = asch_buf;

    /* Process level classification */
    OskSchedLoc cur = {0x3Cu, 0u};
    f32 player_pos[3] = {0.f, 0.f, 0.f};
    OskSimActor s_high, s_mh, s_ml, s_low;
    memset(&s_high, 0, sizeof(s_high));
    s_high.loc = cur; s_high.slot = 1; s_high.pos[0] = 500.f;
    CHECK(osk_sched_classify_process_level(&s_high, cur, player_pos, 4096.f) == OSK_PROC_LVL_HIGH);

    memset(&s_mh, 0, sizeof(s_mh));
    s_mh.loc = cur; s_mh.pos[0] = 2000.f; /* unloaded but within 1.5 * high_radius */
    CHECK(osk_sched_classify_process_level(&s_mh, cur, player_pos, 4096.f) == OSK_PROC_LVL_MIDDLE_HIGH);

    memset(&s_ml, 0, sizeof(s_ml));
    s_ml.loc = cur; s_ml.pos[0] = 10000.f; /* same world within 16384 u */
    CHECK(osk_sched_classify_process_level(&s_ml, cur, player_pos, 4096.f) == OSK_PROC_LVL_MIDDLE_LOW);

    memset(&s_low, 0, sizeof(s_low));
    s_low.loc.world = 0; s_low.loc.cell = 0x2001u; /* unloaded interior */
    CHECK(osk_sched_classify_process_level(&s_low, cur, player_pos, 4096.f) == OSK_PROC_LVL_LOW);

    /* Activity mapping */
    CHECK(osk_sched_activity_for_proc(OSK_PROC_SLEEP) == OSK_SIM_ACT_SLEEP);
    CHECK(osk_sched_activity_for_proc(OSK_PROC_EAT) == OSK_SIM_ACT_EAT);
    CHECK(osk_sched_activity_for_proc(OSK_PROC_SANDBOX) == OSK_SIM_ACT_SANDBOX);
    CHECK(osk_sched_activity_for_proc(OSK_PROC_WAIT) == OSK_SIM_ACT_WAIT);
    CHECK(osk_sched_activity_for_proc(OSK_PROC_TRAVEL) == OSK_SIM_ACT_TRAVEL);

    /* Respawn timers (240h normal, 720h cleared) */
    OskSimActor dead_npc;
    memset(&dead_npc, 0, sizeof(dead_npc));
    dead_npc.ref = 0x7777u;
    osk_sched_sim_set_respawn(&dead_npc, 240.0f);
    CHECK((dead_npc.flags & OSK_SIM_F_DEAD) != 0);
    CHECK(osk_sched_sim_step_respawn(&dead_npc, 100.0f) == 0);
    CHECK(osk_sched_sim_step_respawn(&dead_npc, 150.0f) == 1);
    CHECK((dead_npc.flags & OSK_SIM_F_DEAD) == 0);

    /* Amortized batch scheduler with 500 off-cell NPCs */
    enum { N_ACTORS = 500 };
    static OskSimActor sims[N_ACTORS];
    memset(sims, 0, sizeof(sims));
    for (u32 i = 0; i < N_ACTORS; i++) {
        sims[i].ref = 0x10000u + i;
        sims[i].row = asch_row0;
        sims[i].entry = -1;
        sims[i].last_hour = -1.0f;
        sims[i].loc.world = 0;
        sims[i].loc.cell = 0x2001u;
        sims[i].pos[0] = 100.f;
        sims[i].pos[1] = 100.f;
        if (i == 10) osk_sched_sim_set_respawn(&sims[i], 240.0f);
    }

    OskSchedBatchState batch;
    memset(&batch, 0, sizeof(batch));
    g_respawn_count = 0;
    /* First tick at 09:00 (sandbox exterior) */
    u32 moved = osk_sched_sim_tick_batch(&tbl, sims, N_ACTORS, &batch, 9.0f, 1, 100.0f,
                                         OSK_SCHED_TRAVEL_TIME, cur, player_pos, 4096.f, 8,
                                         NULL, NULL, on_sim_respawn, NULL);
    CHECK(moved > 0);
    CHECK(sims[0].activity == OSK_SIM_ACT_SANDBOX || sims[0].activity == OSK_SIM_ACT_TRAVEL);

    /* Off-cadence frame timing benchmark: 1000 frames at same game-minute must be < 10 us per call (typically < 0.05 us) */
    u64 t0 = now_us();
    u32 off_cadence_moves = 0;
    for (int f = 0; f < 1000; f++) {
        /* 14 off-cadence frames out of every 15 return immediately; every 15th updates max 8 actors */
        off_cadence_moves += osk_sched_sim_tick_batch(&tbl, sims, N_ACTORS, &batch, 9.0f, 1, 100.0f,
                                                      OSK_SCHED_TRAVEL_TIME, cur, player_pos, 4096.f, 8,
                                                      NULL, NULL, on_sim_respawn, NULL);
    }
    u64 dt_us = now_us() - t0;
    f32 avg_us = (f32)dt_us / 1000.0f;
    printf("[BENCH] 4-tier batch scheduler (500 actors, 1000 frames): %.3f us/frame (budget < 10.0 us)\n", avg_us);
    CHECK(avg_us < 10.0f);
    (void)off_cadence_moves;

    /* Advance 241 game hours -> dead actor #10 respawns and night schedule switches to SLEEP */
    osk_sched_sim_tick_batch(&tbl, sims, N_ACTORS, &batch, 23.0f, 2, 341.0f,
                             OSK_SCHED_TRAVEL_TIME, cur, player_pos, 4096.f, 8,
                             NULL, NULL, on_sim_respawn, NULL);
    CHECK(g_respawn_count == 1 && g_last_respawn_ref == 0x10000u + 10);
    CHECK((sims[10].flags & OSK_SIM_F_DEAD) == 0);
}

/* ============================================================================
 * 2. MISSING AI PACKAGE PROCEDURES (quest_ai.c)
 * ============================================================================ */
static void make_table_hdr(u8 *buf, u32 rec_type, u32 count, u32 row_size,
                           u32 keys_off, u32 rows_off, u32 lists_off, u32 lists_count) {
    OskRecTableHeader *h = (OskRecTableHeader *)buf;
    memset(h, 0, sizeof(*h));
    h->magic = OSK_RECORDS_MAGIC;
    h->version = OSK_RECORDS_VERSION;
    h->rec_type = rec_type;
    h->count = count;
    h->row_size = row_size;
    h->keys_offset = keys_off;
    h->rows_offset = rows_off;
    h->lists_offset = lists_off;
    h->lists_count = lists_count;
}

static void test_quest_ai_procedures(void) {
    /* Build synthetic REFL (actors + marker), PKAI (8 packages testing SANDBOX, WANDER, HOLD_POSITION, WAIT,
     * GUARD, SAY, OTHER/PURSUE, OTHER/DONE, and TreeConditionalItem STACKED), and NPKG. */
    enum { N_PK = 8 };
    /* Refs: 8 NPC refs 0xA001..0xA008 + 1 target ref 0xA099 */
    u32 refl_keys[9] = {0xA001u, 0xA002u, 0xA003u, 0xA004u, 0xA005u, 0xA006u, 0xA007u, 0xA008u, 0xA099u};
    OskRecRefLoc refl_rows[9];
    memset(refl_rows, 0, sizeof(refl_rows));
    for (int i = 0; i < 8; i++) {
        refl_rows[i].world = 0x3Cu;
        refl_rows[i].base = 0xB001u + (u32)i;
        refl_rows[i].pos[0] = (f32)(i * 100);
        refl_rows[i].pos[1] = 0.f;
        refl_rows[i].scale = 1.f;
        refl_rows[i].flags = OSK_REFL_ACTOR | OSK_REFL_PERSISTENT;
    }
    refl_rows[8].world = 0x3Cu;
    refl_rows[8].base = 0xB099u;
    refl_rows[8].pos[0] = 1200.f;
    refl_rows[8].pos[1] = 400.f;
    refl_rows[8].scale = 1.f;
    refl_rows[8].flags = OSK_REFL_PERSISTENT;

    u8 refl_buf[sizeof(OskRecTableHeader) + sizeof(refl_keys) + sizeof(refl_rows)];
    make_table_hdr(refl_buf, OSK_FOURCC('R', 'E', 'F', 'L'), 9, sizeof(OskRecRefLoc),
                   sizeof(OskRecTableHeader), sizeof(OskRecTableHeader) + sizeof(refl_keys), 0, 0);
    memcpy(refl_buf + sizeof(OskRecTableHeader), refl_keys, sizeof(refl_keys));
    memcpy(refl_buf + sizeof(OskRecTableHeader) + sizeof(refl_keys), refl_rows, sizeof(refl_rows));

    /* AICN pool: cond 0 = ALWAYS FALSE (GetGlobalValue 0x999 == 1.0 when global is 0), cond 1 = ALWAYS TRUE */
    OskRecCond aicn_rows[2];
    memset(aicn_rows, 0, sizeof(aicn_rows));
    /* Use GetGlobalValue (74) == 1.0 -> false since global 0x999 is 0 */
    aicn_rows[0].func = 74; /* GetGlobalValue */
    aicn_rows[0].op = 0;    /* == */
    aicn_rows[0].value.f = 1.0f;
    aicn_rows[0].param1 = 0x999u;
    /* cond 1: GetGlobalValue(0x999) == 0.0 -> true */
    aicn_rows[1].func = 74;
    aicn_rows[1].op = 0;
    aicn_rows[1].value.f = 0.0f;
    aicn_rows[1].param1 = 0x999u;

    u8 aicn_buf[sizeof(OskRecTableHeader) + sizeof(aicn_rows)];
    make_table_hdr(aicn_buf, OSK_FOURCC('A', 'I', 'C', 'N'), 2, sizeof(OskRecCond),
                   0, sizeof(OskRecTableHeader), 0, 0);
    memcpy(aicn_buf + sizeof(OskRecTableHeader), aicn_rows, sizeof(aicn_rows));

    /* PKAI rows:
     * 0xC001: SANDBOX at 0xA099 radius 400
     * 0xC002: WANDER at 0xA099 radius 350
     * 0xC003: HOLD_POSITION at 0xA099 radius 120
     * 0xC004: WAIT with float duration 1.5s
     * 0xC005: GUARD at 0xA099 radius 250
     * 0xC006: SAY topic 0xD001
     * 0xC007: OTHER (PURSUE target 0xA099)
     * 0xC008: STACKED TreeConditionalItem: leaf 0 (cond 0 false -> WANDER), leaf 1 (cond 1 true -> OTHER/DONE) */
    u32 pkai_keys[N_PK] = {0xC001u, 0xC002u, 0xC003u, 0xC004u, 0xC005u, 0xC006u, 0xC007u, 0xC008u};
    OskRecPkai pkai_rows[N_PK];
    memset(pkai_rows, 0, sizeof(pkai_rows));

    OskRecPkaiLeaf leaves[9];
    memset(leaves, 0, sizeof(leaves));
    OskRecPkaiInput inputs[7];
    memset(inputs, 0, sizeof(inputs));

    /* inputs[0]: LOCATION near ref 0xA099 radius 400 */
    inputs[0].kind = OSK_AIIN_LOCATION; inputs[0].sub = OSK_PLOC_NEAR_REF; inputs[0].a = 0xA099u; inputs[0].b = 400;
    /* inputs[1]: LOCATION near ref 0xA099 radius 350 */
    inputs[1].kind = OSK_AIIN_LOCATION; inputs[1].sub = OSK_PLOC_NEAR_REF; inputs[1].a = 0xA099u; inputs[1].b = 350;
    /* inputs[2]: LOCATION near ref 0xA099 radius 120 */
    inputs[2].kind = OSK_AIIN_LOCATION; inputs[2].sub = OSK_PLOC_NEAR_REF; inputs[2].a = 0xA099u; inputs[2].b = 120;
    /* inputs[3]: FLOAT duration = 1.5f */
    { f32 dur = 1.5f; u32 bits = 0; memcpy(&bits, &dur, 4);
      inputs[3].kind = OSK_AIIN_FLOAT; inputs[3].a = bits; }
    /* inputs[4]: LOCATION near ref 0xA099 radius 250 */
    inputs[4].kind = OSK_AIIN_LOCATION; inputs[4].sub = OSK_PLOC_NEAR_REF; inputs[4].a = 0xA099u; inputs[4].b = 250;
    /* inputs[5]: TOPIC 0xD001 */
    inputs[5].kind = OSK_AIIN_TOPIC; inputs[5].sub = 0; inputs[5].a = 0xD001u;
    /* inputs[6]: SINGLE_REF target 0xA099 */
    inputs[6].kind = OSK_AIIN_SINGLE_REF; inputs[6].sub = OSK_AITGT_REF; inputs[6].a = 0xA099u;

    /* Pack lists layout in pkai_lists[]: leaves first (9 * 5 = 45 u32, padded to 48 u32 = 12 * 4), then inputs (7 * 4 = 28 u32) */
    enum { IN_BASE_U32 = 48, IN_BASE_IDX = 12 };
    u8 procs[7] = {OSK_AIPROC_SANDBOX, OSK_AIPROC_WANDER, OSK_AIPROC_HOLD_POSITION, OSK_AIPROC_WAIT,
                   OSK_AIPROC_GUARD, OSK_AIPROC_SAY, OSK_AIPROC_OTHER};
    for (int i = 0; i < 7; i++) {
        pkai_rows[i].proc = procs[i];
        pkai_rows[i].day_of_week = -1; pkai_rows[i].month = -1; pkai_rows[i].hour = -1;
        pkai_rows[i].leaves.first = (u32)i;
        pkai_rows[i].leaves.count = 1;
        pkai_rows[i].inputs.first = IN_BASE_IDX + (u32)i;
        pkai_rows[i].inputs.count = 1;
        leaves[i].proc = procs[i];
        leaves[i].branch = OSK_AIBR_ROOT;
        leaves[i].depth = 1;
        leaves[i].input_first = 0;
        leaves[i].input_count = 1;
    }
    /* Package 7 (0xC008): STACKED TreeConditionalItem: leaf 7 (cond 0 false) vs leaf 8 (cond 1 true -> OTHER/DONE) */
    pkai_rows[7].proc = OSK_AIPROC_WANDER;
    pkai_rows[7].day_of_week = -1; pkai_rows[7].month = -1; pkai_rows[7].hour = -1;
    pkai_rows[7].leaves.first = 7u;
    pkai_rows[7].leaves.count = 2;
    leaves[7].proc = OSK_AIPROC_WANDER; leaves[7].branch = OSK_AIBR_STACKED; leaves[7].depth = 1;
    leaves[7].cond.first = 0; leaves[7].cond.count = 1;
    leaves[8].proc = OSK_AIPROC_OTHER; leaves[8].branch = OSK_AIBR_STACKED; leaves[8].depth = 1;
    leaves[8].cond.first = 1; leaves[8].cond.count = 1;

    u32 pkai_lists[IN_BASE_U32 + 7 * 4];
    memset(pkai_lists, 0, sizeof(pkai_lists));
    memcpy(pkai_lists, leaves, sizeof(leaves));
    memcpy(pkai_lists + IN_BASE_U32, inputs, sizeof(inputs));

    u8 pkai_buf[sizeof(OskRecTableHeader) + sizeof(pkai_keys) + sizeof(pkai_rows) + sizeof(pkai_lists)];
    u32 pk_k = sizeof(OskRecTableHeader);
    u32 pk_r = pk_k + sizeof(pkai_keys);
    u32 pk_l = pk_r + sizeof(pkai_rows);
    make_table_hdr(pkai_buf, OSK_FOURCC('P', 'K', 'A', 'I'), N_PK, sizeof(OskRecPkai),
                   pk_k, pk_r, pk_l, (u32)(sizeof(pkai_lists) / sizeof(u32)));
    memcpy(pkai_buf + pk_k, pkai_keys, sizeof(pkai_keys));
    memcpy(pkai_buf + pk_r, pkai_rows, sizeof(pkai_rows));
    memcpy(pkai_buf + pk_l, pkai_lists, sizeof(pkai_lists));

    /* NPKG mapping NPC base 0xB001..0xB008 -> package 0xC001..0xC008 */
    u32 npkg_keys[N_PK];
    OskRecList npkg_rows[N_PK];
    u32 npkg_lists[N_PK];
    for (int i = 0; i < N_PK; i++) {
        npkg_keys[i] = 0xB001u + (u32)i;
        npkg_rows[i].first = (u32)i;
        npkg_rows[i].count = 1;
        npkg_lists[i] = 0xC001u + (u32)i;
    }
    u8 npkg_buf[sizeof(OskRecTableHeader) + sizeof(npkg_keys) + sizeof(npkg_rows) + sizeof(npkg_lists)];
    u32 np_k = sizeof(OskRecTableHeader);
    u32 np_r = np_k + sizeof(npkg_keys);
    u32 np_l = np_r + sizeof(npkg_rows);
    make_table_hdr(npkg_buf, OSK_FOURCC('N', 'P', 'K', 'G'), N_PK, sizeof(OskRecList),
                   np_k, np_r, np_l, N_PK);
    memcpy(npkg_buf + np_k, npkg_keys, sizeof(npkg_keys));
    memcpy(npkg_buf + np_r, npkg_rows, sizeof(npkg_rows));
    memcpy(npkg_buf + np_l, npkg_lists, sizeof(npkg_lists));

    /* QUST (1 start-game-enabled quest 0xE001 with 8 forced-ref aliases 0xA001..0xA008) + QAPK */
    u32 qust_keys[1] = {0xE001u};
    OskRecQust qust_rows[1];
    memset(qust_rows, 0, sizeof(qust_rows));
    qust_rows[0].flags = OSK_QUST_F_START_GAME_ENABLED;
    qust_rows[0].priority = 60;
    qust_rows[0].aliases.first = 0;
    qust_rows[0].aliases.count = N_PK;
    OskRecQuestAlias qaliases[N_PK];
    memset(qaliases, 0, sizeof(qaliases));
    for (int i = 0; i < N_PK; i++) {
        qaliases[i].id = (u32)i;
        qaliases[i].kind = OSK_QALIAS_REF;
        qaliases[i].fill = OSK_QFILL_FORCED_REF;
        qaliases[i].resolved = 0xA001u + (u32)i;
        qaliases[i].forced = 0xA001u + (u32)i;
        qaliases[i].alias_ref = -1;
    }
    u8 qust_buf[sizeof(OskRecTableHeader) + sizeof(qust_keys) + sizeof(qust_rows) + sizeof(qaliases)];
    u32 qk = sizeof(OskRecTableHeader), qr = qk + sizeof(qust_keys), ql = qr + sizeof(qust_rows);
    make_table_hdr(qust_buf, OSK_FOURCC('Q', 'U', 'S', 'T'), 1, sizeof(OskRecQust),
                   qk, qr, ql, (u32)(sizeof(qaliases) / (sizeof(u32))));
    memcpy(qust_buf + qk, qust_keys, sizeof(qust_keys));
    memcpy(qust_buf + qr, qust_rows, sizeof(qust_rows));
    memcpy(qust_buf + ql, qaliases, sizeof(qaliases));

    u32 qapk_keys[1] = {0xE001u};
    OskRecList qapk_rows[1] = {{0, N_PK}};
    u32 qapk_lists[N_PK * 2];
    for (int i = 0; i < N_PK; i++) {
        qapk_lists[i * 2 + 0] = (u32)i;
        qapk_lists[i * 2 + 1] = 0xC001u + (u32)i;
    }
    u8 qapk_buf[sizeof(OskRecTableHeader) + sizeof(qapk_keys) + sizeof(qapk_rows) + sizeof(qapk_lists)];
    u32 ak = sizeof(OskRecTableHeader), ar = ak + sizeof(qapk_keys), al = ar + sizeof(qapk_rows);
    make_table_hdr(qapk_buf, OSK_FOURCC('Q', 'A', 'P', 'K'), 1, sizeof(OskRecList),
                   ak, ar, al, N_PK * 2);
    memcpy(qapk_buf + ak, qapk_keys, sizeof(qapk_keys));
    memcpy(qapk_buf + ar, qapk_rows, sizeof(qapk_rows));
    memcpy(qapk_buf + al, qapk_lists, sizeof(qapk_lists));

    /* Create minimal OskScriptVM + OskQuestSys with synthetic tables */
    OskScrIndexHeader scrix;
    memset(&scrix, 0, sizeof(scrix));
    scrix.magic = OSK_SCR_MAGIC_INDEX;
    scrix.version = OSK_SCR_VERSION;
    size_t vmsz = 512 * 1024;
    void *vmmem = calloc(1, vmsz);
    OskScriptConfig scfg;
    memset(&scfg, 0, sizeof(scfg));
    scfg.mem = vmmem; scfg.mem_size = vmsz;
    scfg.max_classes = 32; scfg.max_instances = 64; scfg.max_stacks = 8;
    scfg.stack_values = 64; scfg.max_frames = 16; scfg.max_events = 32;
    scfg.max_timers = 32; scfg.max_strings = 256; scfg.max_arrays = 32; scfg.max_deferred = 16;
    OskScriptVM *vm = osk_script_vm_create(&scfg, &scrix, sizeof(scrix));
    CHECK(vm != NULL);

    OskQuestConfig qcfg;
    osk_quest_default_config(&qcfg);
    qcfg.vm = vm;
    qcfg.tables.qust = qust_buf;
    qcfg.tables.refl = refl_buf;
    qcfg.tables.pkai = pkai_buf;
    qcfg.tables.aicn = aicn_buf;
    qcfg.tables.qapk = qapk_buf;
    qcfg.tables.npkg = npkg_buf;
    qcfg.assume_loaded = 1;
    qcfg.max_refs = 256;
    qcfg.max_values = 256;
    size_t qsz = osk_quest_sys_mem_size(&qcfg);
    void *qmem = calloc(1, qsz);
    CHECK(qmem != NULL);
    qcfg.mem = qmem;
    qcfg.mem_size = qsz;

    OskQuestSys *qs = osk_quest_sys_create(&qcfg);
    CHECK(qs != NULL);
    if (!qs) { osk_script_vm_destroy(vm); free(vmmem); free(qmem); return; }

    /* Start the synthetic quest and step AI updates so scan() enrolls all 8 alias actors */
    osk_quest_start(qs, 0xE001u);
    for (int s = 0; s < 12; s++) osk_quest_ai_update(qs, 0.25f);

    OskQuestAiDirective d;
    /* SANDBOX (0xA001) should be active and hold/goto near 0xA099 */
    CHECK(osk_quest_ai_directive(qs, 0xA001u, &d) == 1);
    CHECK(d.proc == OSK_AIPROC_SANDBOX);
    CHECK(d.kind == OSK_QAI_DIR_GOTO || d.kind == OSK_QAI_DIR_HOLD);

    /* WANDER (0xA002) */
    CHECK(osk_quest_ai_directive(qs, 0xA002u, &d) == 1);
    CHECK(d.proc == OSK_AIPROC_WANDER);

    /* HOLD_POSITION (0xA003) */
    CHECK(osk_quest_ai_directive(qs, 0xA003u, &d) == 1);
    CHECK(d.proc == OSK_AIPROC_HOLD_POSITION);

    /* WAIT with 1.5s float duration (0xA004) should have completed after 2.5s! */
    CHECK(osk_quest_ai_directive(qs, 0xA004u, &d) == 1);
    CHECK(d.proc == OSK_AIPROC_WAIT);
    CHECK(d.done == 1);

    /* GUARD (0xA005) */
    CHECK(osk_quest_ai_directive(qs, 0xA005u, &d) == 1);
    CHECK(d.proc == OSK_AIPROC_GUARD);

    /* SAY (0xA006) completes after line duration */
    for (int s = 0; s < 16; s++) osk_quest_ai_update(qs, 0.25f);
    CHECK(osk_quest_ai_directive(qs, 0xA006u, &d) == 1);
    CHECK(d.proc == OSK_AIPROC_SAY);
    CHECK(d.done == 1);

    /* OTHER/PURSUE (0xA007) pursues target 0xA099 */
    CHECK(osk_quest_ai_directive(qs, 0xA007u, &d) == 1);
    CHECK(d.proc == OSK_AIPROC_OTHER);
    CHECK(d.target == 0xA099u);

    /* STACKED TreeConditionalItem (0xA008): skipped false leaf 0 (WANDER), selected true leaf 1 (OTHER/DONE -> done=1) */
    CHECK(osk_quest_ai_directive(qs, 0xA008u, &d) == 1);
    CHECK(d.proc == OSK_AIPROC_OTHER);
    CHECK(d.done == 1);

    osk_quest_sys_destroy(qs);
    osk_script_vm_destroy(vm);
    free(vmmem);
    free(qmem);
}

/* ============================================================================
 * 3. FULL COMBAT AI & COMPANIONS / FOLLOWERS
 * ============================================================================ */
static void test_combat_ai_and_companions(void) {
    /* Pure combat decision evaluator */
    OskCombatEvalIn in;
    OskCombatEvalOut out;

    /* 3a. Yield/Flee when low HP & low confidence */
    memset(&in, 0, sizeof(in));
    in.style.melee_mult = 1.0f;
    in.style.confidence = 1; /* cautious */
    in.health_frac = 0.12f;
    in.distance = 200.f;
    in.melee_reach = 150.f;
    in.has_melee = 1;
    osk_actors_eval_combat_decision(&in, &out);
    CHECK(out.tactic == OSK_TACTIC_YIELD);

    /* 3b. Disarm: pickup dropped weapon within 2048u -> backup weapon -> fists */
    memset(&in, 0, sizeof(in));
    in.style.melee_mult = 1.0f; in.style.confidence = 4; in.health_frac = 0.9f;
    in.disarmed = 1; in.has_dropped_weapon = 1; in.dropped_weapon_dist = 400.f;
    osk_actors_eval_combat_decision(&in, &out);
    CHECK(out.tactic == OSK_TACTIC_DISARM_PICKUP);

    in.has_dropped_weapon = 0; in.backup_weapon = 0x13983u;
    osk_actors_eval_combat_decision(&in, &out);
    CHECK(out.selected_form == 0x13983u && out.use_fists == 0);

    in.backup_weapon = 0;
    osk_actors_eval_combat_decision(&in, &out);
    CHECK(out.use_fists == 1);

    /* 3c. Shield bash vs blocking target */
    memset(&in, 0, sizeof(in));
    in.style.melee_mult = 1.0f; in.style.bash_mult = 1.5f; in.style.confidence = 3;
    in.health_frac = 0.8f; in.distance = 120.f; in.melee_reach = 150.f;
    in.has_melee = 1; in.has_shield = 1; in.target_blocking = 1;
    osk_actors_eval_combat_decision(&in, &out);
    CHECK(out.tactic == OSK_TACTIC_BASH);

    /* 3d. Stagger exploitation -> standing power attack */
    memset(&in, 0, sizeof(in));
    in.style.melee_mult = 1.0f; in.style.power_attack_staggered_mult = 1.2f; in.style.confidence = 3;
    in.health_frac = 0.8f; in.distance = 110.f; in.melee_reach = 150.f;
    in.has_melee = 1; in.target_staggered = 1;
    osk_actors_eval_combat_decision(&in, &out);
    CHECK(out.tactic == OSK_TACTIC_POWER_ATTACK && out.power_forward == 0);

    /* 3e. Forward power attack while closing gap */
    memset(&in, 0, sizeof(in));
    in.style.melee_mult = 1.0f; in.style.offensive = 0.9f; in.style.special_attack_mult = 1.5f;
    in.style.confidence = 3; in.health_frac = 0.9f; in.distance = 220.f; in.melee_reach = 150.f;
    in.has_melee = 1;
    osk_actors_eval_combat_decision(&in, &out);
    CHECK(out.tactic == OSK_TACTIC_POWER_ATTACK && out.power_forward == 1);

    /* 3f. Exit water when swimming & target on land */
    memset(&in, 0, sizeof(in));
    in.style.confidence = 3; in.health_frac = 0.9f; in.in_water = 1; in.target_in_water = 0; in.has_melee = 1;
    osk_actors_eval_combat_decision(&in, &out);
    CHECK(out.tactic == OSK_TACTIC_EXIT_WATER);

    /* 3g. Torch AI in dark area */
    memset(&in, 0, sizeof(in));
    in.style.confidence = 3; in.health_frac = 0.9f; in.is_dark = 1; in.has_torch = 1; in.has_melee = 1;
    in.distance = 500.f; in.melee_reach = 150.f;
    osk_actors_eval_combat_decision(&in, &out);
    CHECK(out.equip_torch == 1);

    /* 3h. Spells: Cloak, Summon, Reanimate, Bound Weapon, Invisibility, Light, Paralyze, Scroll, Staff */
    OskActorSpell spells[9];
    memset(spells, 0, sizeof(spells));
    spells[0].form = 0x501u; spells[0].kind = OSK_ASPELL_SUMMON; spells[0].base_cost = 60.f;
    spells[1].form = 0x502u; spells[1].kind = OSK_ASPELL_CLOAK; spells[1].base_cost = 50.f;
    spells[2].form = 0x503u; spells[2].kind = OSK_ASPELL_REANIMATE; spells[2].base_cost = 50.f;
    spells[3].form = 0x504u; spells[3].kind = OSK_ASPELL_BOUND_WEAPON; spells[3].base_cost = 40.f;
    spells[4].form = 0x505u; spells[4].kind = OSK_ASPELL_INVISIBILITY; spells[4].base_cost = 40.f;
    spells[5].form = 0x506u; spells[5].kind = OSK_ASPELL_LIGHT; spells[5].base_cost = 20.f;
    spells[6].form = 0x507u; spells[6].kind = OSK_ASPELL_PARALYZE; spells[6].base_cost = 70.f;
    spells[7].form = 0x508u; spells[7].kind = OSK_ASPELL_SCROLL; spells[7].charges = 1;
    spells[8].form = 0x509u; spells[8].kind = OSK_ASPELL_STAFF; spells[8].charges = 5;

    memset(&in, 0, sizeof(in));
    in.style.magic = 1.0f; in.style.staff_mult = 1.0f; in.style.confidence = 3;
    in.health_frac = 0.9f; in.magicka = 200.f; in.distance = 650.f; in.melee_reach = 150.f;
    in.spells = spells; in.spell_count = 9;
    /* Without summon (at 650 u outside cloak range) -> picks SUMMON */
    osk_actors_eval_combat_decision(&in, &out);
    CHECK(out.tactic == OSK_TACTIC_CAST && out.selected_kind == OSK_ASPELL_SUMMON);
    /* Within fCombatMagicCloakDistanceMax (384 u) with summon + no cloak -> picks CLOAK */
    in.has_summon = 1; in.distance = 300.f;
    osk_actors_eval_combat_decision(&in, &out);
    CHECK(out.tactic == OSK_TACTIC_CAST && out.selected_kind == OSK_ASPELL_CLOAK);
    /* With cloak + corpse near (and no summon spell, has_summon = 0) -> picks REANIMATE */
    in.has_cloak = 1; in.has_summon = 0; in.has_corpse_near = 1;
    in.spells = spells + 1; in.spell_count = 8; /* spellbook without SUMMON */
    osk_actors_eval_combat_decision(&in, &out);
    CHECK(out.tactic == OSK_TACTIC_CAST && out.selected_kind == OSK_ASPELL_REANIMATE);
    /* Restore full spellbook: no corpse + no melee -> picks BOUND_WEAPON */
    in.spells = spells; in.spell_count = 9;
    in.has_summon = 1; in.has_corpse_near = 0; in.has_melee = 0;
    osk_actors_eval_combat_decision(&in, &out);
    CHECK(out.tactic == OSK_TACTIC_CAST && out.selected_kind == OSK_ASPELL_BOUND_WEAPON);
    /* Has melee + dark + no torch -> picks LIGHT */
    in.has_melee = 1; in.is_dark = 1;
    osk_actors_eval_combat_decision(&in, &out);
    CHECK(out.tactic == OSK_TACTIC_CAST && out.selected_kind == OSK_ASPELL_LIGHT);
    /* Not dark + low HP + cautious confidence -> picks INVISIBILITY to escape */
    in.is_dark = 0; in.style.confidence = 1; in.health_frac = 0.25f;
    osk_actors_eval_combat_decision(&in, &out);
    CHECK(out.tactic == OSK_TACTIC_CAST && out.selected_kind == OSK_ASPELL_INVISIBILITY);
    /* Brave + full HP, within fCombatMagicParalyzeDistance (384 u) -> picks PARALYZE */
    in.style.confidence = 3; in.health_frac = 0.9f;
    osk_actors_eval_combat_decision(&in, &out);
    CHECK(out.tactic == OSK_TACTIC_CAST && out.selected_kind == OSK_ASPELL_PARALYZE);
    /* 0 magicka -> falls back to STAFF (0 magicka cost) or SCROLL */
    in.magicka = 0.f;
    osk_actors_eval_combat_decision(&in, &out);
    CHECK(out.tactic == OSK_TACTIC_CAST && (out.selected_kind == OSK_ASPELL_STAFF || out.selected_kind == OSK_ASPELL_SCROLL));

    /* 3i. Followers: Favor mode, auto-equip scoring, carry weight, marriage 100g/day, companion slots */
    const u32 lydia = 0xA2C94u;
    CHECK(osk_actors_follower_cmd(lydia, OSK_FOLLOW_CMD_FOLLOW) == 1);
    CHECK(osk_actors_follower_set_doing_favor(lydia, 1) == 1);
    CHECK(osk_actors_follower_is_doing_favor(lydia) == 1);
    f32 chest_pos[3] = {100.f, 200.f, 0.f};
    CHECK(osk_actors_follower_order(lydia, OSK_FAVOR_UNLOCK, 0x5555u, chest_pos) == 1);
    OskFavorState fs;
    CHECK(osk_actors_follower_favor_state(lydia, &fs) == 1);
    CHECK(fs.command == OSK_FAVOR_UNLOCK && fs.target_ref == 0x5555u);

    /* Auto-equip stronger gifted sword & armor, reject overweight item */
    osk_actors_follower_set_carry_max(lydia, 100.0f);
    OskFollowerItem iron_sword = {0x12EB7u, OSK_FITEM_WEAPON, 0, {0, 0}, 10.f, 9.f, 25};
    OskFollowerItem daedric_sword = {0x139B9u, OSK_FITEM_WEAPON, 0, {0, 0}, 35.f, 16.f, 1250};
    OskFollowerItem ebony_cuirass = {0x13961u, OSK_FITEM_ARMOR, 1, {0, 0}, 52.f, 38.f, 1500};
    OskFollowerItem boulder_junk = {0x99999u, OSK_FITEM_MISC, 0, {0, 0}, 0.f, 80.f, 1};
    CHECK(osk_actors_follower_give_item(lydia, &iron_sword) == 1);
    CHECK(osk_actors_follower_equipped_weapon(lydia) == iron_sword.form_id);
    CHECK(osk_actors_follower_give_item(lydia, &daedric_sword) == 1);
    CHECK(osk_actors_follower_equipped_weapon(lydia) == daedric_sword.form_id);
    CHECK(osk_actors_follower_give_item(lydia, &ebony_cuirass) == 1);
    CHECK(osk_actors_follower_equipped_armor(lydia, 1) == ebony_cuirass.form_id);
    CHECK(osk_actors_follower_give_item(lydia, &boulder_junk) == 0); /* 9+16+38+80=143 > 100 */
    f32 cap = 0.f;
    CHECK_NEAR(osk_actors_follower_carry_weight(lydia, &cap), 63.0f, 0.01f);
    CHECK_NEAR(cap, 100.0f, 0.01f);
    CHECK(osk_actors_follower_remove_item(lydia, 16.f, daedric_sword.form_id) == 1);
    CHECK(osk_actors_follower_equipped_weapon(lydia) == 0);

    /* Marriage daily store income (100 gold/day) & dedicated companion slots */
    osk_actors_marriage_set_spouse(lydia, 10.0f);
    CHECK(osk_actors_marriage_spouse() == lydia);
    CHECK(osk_actors_marriage_accrued_gold(13.5f) == 300u);
    CHECK(osk_actors_marriage_collect_gold(13.5f) == 300u);
    CHECK(osk_actors_marriage_accrued_gold(13.9f) == 0u);
    CHECK(osk_actors_marriage_collect_gold(15.2f) == 200u);

    osk_actors_companion_set_slot(OSK_COMP_HOUSECARL, lydia);
    osk_actors_companion_set_slot(OSK_COMP_ANIMAL, 0xBEEF1u);
    osk_actors_companion_set_slot(OSK_COMP_STEWARD, 0xBEEF2u);
    CHECK(osk_actors_companion_get_slot(OSK_COMP_HOUSECARL) == lydia);
    CHECK(osk_actors_companion_get_slot(OSK_COMP_ANIMAL) == 0xBEEF1u);
    CHECK(osk_actors_companion_get_slot(OSK_COMP_STEWARD) == 0xBEEF2u);
    osk_actors_follower_cmd(lydia, OSK_FOLLOW_CMD_DISMISS);
}

/* ============================================================================
 * 4. NAVMESH PARITY (NAVCUT, DOOR-LINK GRAPH, COVER-EDGE QUERY, NAV AREA)
 * ============================================================================ */
static void test_navmesh_parity(void) {
    /* Build a synthetic 6x6 quad navmesh (600x600 u) with a central pillar wall at (2,2)-(3,3) */
    enum { W = 6, H = 6 };
    f32 verts[(7 * 7) * 3];
    for (int y = 0; y <= H; y++)
        for (int x = 0; x <= W; x++) {
            int idx = (y * (W + 1) + x) * 3;
            verts[idx + 0] = (f32)(x * 100);
            verts[idx + 1] = (f32)(y * 100);
            verts[idx + 2] = 0.f;
        }
    OskNavTri tris[W * H * 2];
    u32 ntris = 0;
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++) {
            if ((x == 2 || x == 3) && (y == 2 || y == 3)) continue; /* solid pillar wall */
            u16 a = (u16)(y * (W + 1) + x);
            u16 b = (u16)(a + 1);
            u16 c = (u16)(a + W + 2);
            u16 d = (u16)(a + W + 1);
            tris[ntris].v[0] = a; tris[ntris].v[1] = b; tris[ntris].v[2] = c;
            tris[ntris].flags = 0; tris[ntris].n[0] = tris[ntris].n[1] = tris[ntris].n[2] = -1;
            ntris++;
            tris[ntris].v[0] = a; tris[ntris].v[1] = c; tris[ntris].v[2] = d;
            tris[ntris].flags = 0; tris[ntris].n[0] = tris[ntris].n[1] = tris[ntris].n[2] = -1;
            ntris++;
        }
    }
    for (u32 i = 0; i < ntris; i++) {
        for (int k = 0; k < 3; k++) {
            u16 p = tris[i].v[k], q = tris[i].v[(k + 1) % 3];
            for (u32 j = 0; j < ntris && tris[i].n[k] < 0; j++) {
                if (j == i) continue;
                for (int m = 0; m < 3; m++) {
                    if (tris[j].v[m] == q && tris[j].v[(m + 1) % 3] == p) {
                        tris[i].n[k] = (s32)j;
                        break;
                    }
                }
            }
        }
    }

    OskNavHeader h;
    memset(&h, 0, sizeof(h));
    h.magic = OSK_NAV_MAGIC;
    h.version = OSK_NAV_VERSION;
    h.world = 0;
    h.cell = 0x2222u;
    h.vert_count = 7 * 7;
    h.tri_count = ntris;
    h.grid_cell = 600.f;
    h.bmin[0] = 0.f; h.bmin[1] = 0.f;
    h.bmax[0] = 600.f; h.bmax[1] = 600.f;
    h.grid_w = 1; h.grid_h = 1;
    h.grid_tri_count = ntris;

    u32 gc[2] = {0, ntris};
    u32 gt[W * H * 2];
    for (u32 i = 0; i < ntris; i++) gt[i] = i;

    u32 off = 128;
    h.meshes_offset = off;
    h.verts_offset = off; off = (off + (u32)sizeof(verts) + 15u) & ~15u;
    h.tris_offset = off; off = (off + ntris * (u32)sizeof(OskNavTri) + 15u) & ~15u;
    h.links_offset = off;
    h.doors_offset = off;
    h.furn_offset = off;
    h.markers_offset = off;
    h.grid_offset = off; off = (off + (u32)sizeof(gc) + 15u) & ~15u;
    h.grid_tris_offset = off; off = (off + ntris * (u32)sizeof(u32) + 15u) & ~15u;

    u8 *payload = (u8 *)calloc(1, off);
    CHECK(payload != NULL);
    memcpy(payload, &h, sizeof(h));
    memcpy(payload + h.verts_offset, verts, sizeof(verts));
    memcpy(payload + h.tris_offset, tris, ntris * sizeof(OskNavTri));
    memcpy(payload + h.grid_offset, gc, sizeof(gc));
    memcpy(payload + h.grid_tris_offset, gt, ntris * sizeof(u32));

    CHECK(osk_nav_init(NULL) == OSK_OK);
    CHECK(osk_nav_load_memory(payload, off) == OSK_OK);

    /* Walkable area near (100,100) should exceed 250 sq units for dragon landing */
    f32 p_open[3] = {100.f, 100.f, 0.f};
    CHECK(osk_nav_area_near(p_open, 200.f) >= 250.0f);

    /* Dynamic Havok-body navcut hook */
    f32 obs_pos[3] = {150.f, 150.f, 0.f};
    u32 oh = osk_nav_add_body_obstacle(42u, obs_pos, 40.f, 64.f);
    CHECK(oh != 0);
    CHECK(osk_nav_blocked(obs_pos) == 1);
    f32 obs_pos2[3] = {450.f, 450.f, 0.f};
    osk_nav_update_body_obstacle(42u, obs_pos2, 40.f, 64.f);
    CHECK(osk_nav_blocked(obs_pos) == 0);
    CHECK(osk_nav_blocked(obs_pos2) == 1);
    osk_nav_remove_body_obstacle(42u);
    CHECK(osk_nav_blocked(obs_pos2) == 0);

    /* Tactical cover-edge query against threat at (550, 300) */
    f32 actor_pos[3] = {120.f, 300.f, 0.f};
    f32 threat_pos[3] = {550.f, 300.f, 0.f};
    f32 cover_pos[3] = {0.f, 0.f, 0.f};
    CHECK(osk_nav_find_cover(actor_pos, threat_pos, 400.f, NULL, NULL, cover_pos) == 1);
    /* Cover should be on the actor's side (away from x=550) */
    CHECK(cover_pos[0] < 400.f);

    /* Multi-cell door-link Dijkstra routing (3 spaces: Cell 1 -> Cell 2 -> Cell 3, with a locked shortcut 1 -> 3) */
    osk_nav_clear_door_links();
    OskNavDoorEdge e12 = {0xD001u, 0, 1, {100, 0, 0}, 0, 2, {0, 0, 0}, 200.f, 0, {0, 0, 0}};
    OskNavDoorEdge e23 = {0xD002u, 0, 2, {100, 0, 0}, 0, 3, {0, 0, 0}, 200.f, 0, {0, 0, 0}};
    OskNavDoorEdge e13_locked = {0xD003u, 0, 1, {50, 0, 0}, 0, 3, {0, 0, 0}, 100.f, 1, {0, 0, 0}};
    CHECK(osk_nav_register_door_link(&e12) == 1);
    CHECK(osk_nav_register_door_link(&e23) == 1);
    CHECK(osk_nav_register_door_link(&e13_locked) == 1);
    CHECK(osk_nav_door_link_count() == 3u);

    OskNavDoorEdge hops[8];
    f32 zero3[3] = {0.f, 0.f, 0.f};
    /* Without allow_locked: takes 2-hop unlocked route 1 -> 2 -> 3 */
    u32 nh = osk_nav_find_door_route(0, 1, zero3, 0, 3, zero3, 0, hops, 8);
    CHECK(nh == 2 && hops[0].door_ref == 0xD001u && hops[1].door_ref == 0xD002u);
    /* With allow_locked: takes 1-hop locked shortcut 1 -> 3 */
    nh = osk_nav_find_door_route(0, 1, zero3, 0, 3, zero3, 1, hops, 8);
    CHECK(nh == 1 && hops[0].door_ref == 0xD003u);

    osk_nav_clear_door_links();
    osk_nav_shutdown();
    free(payload);
}

/* ============================================================================
 * 5. BEHAVIOR VARS, VISEMES/EMOTIONS, IK & POWERED RAGDOLL
 * ============================================================================ */
static int g_anim_ev_fired = 0;
static void on_anim_ev(void *user, u32 ref_id, const char *event_name) {
    (void)user;
    if (ref_id == 0x12345u && strcmp(event_name, "WeaponSwing") == 0) g_anim_ev_fired++;
}

static int cmp_skel_lu(const void *a, const void *b) {
    u32 x = ((const OskSkelNameLookup *)a)->hash, y = ((const OskSkelNameLookup *)b)->hash;
    return x < y ? -1 : (x > y ? 1 : 0);
}

static s16 g_rag_parent[2] = {-1, 0};
static u32 g_rag_hash[2];
static OskSkelNameLookup g_rag_lookup[2];

static void make_ragdoll_pair(OskAnimSkeleton *skel, OskRagdollBody defs[2], OskAnimMat34 pose[2],
                              OskRagdoll *r, const f32 pos[3], int flip_upside_down) {
    memset(skel, 0, sizeof(*skel));
    g_rag_hash[0] = osk_anim_name_hash("Pelvis");
    g_rag_hash[1] = osk_anim_name_hash("Spine");
    g_rag_lookup[0].hash = g_rag_hash[0]; g_rag_lookup[0].bone = 0;
    g_rag_lookup[1].hash = g_rag_hash[1]; g_rag_lookup[1].bone = 1;
    qsort(g_rag_lookup, 2, sizeof(g_rag_lookup[0]), cmp_skel_lu);
    skel->bone_count = 2;
    skel->bone_stride = 16;
    skel->parent = g_rag_parent;
    skel->name_hash = g_rag_hash;
    skel->lookup = g_rag_lookup;

    for (int i = 0; i < 2; i++) {
        memset(pose[i], 0, sizeof(OskAnimMat34));
        /* Local +Y is belly/face forward: supine (-90 deg X -> +Y maps to +Z) vs prone (+90 deg X -> +Y maps to -Z) */
        pose[i][0] = 1.f;
        pose[i][6] = flip_upside_down ? 1.f : -1.f;
        pose[i][9] = flip_upside_down ? -1.f : 1.f;
        pose[i][11] = (i == 0) ? 70.f : 110.f;
    }
    memset(defs, 0, sizeof(OskRagdollBody) * 2);
    defs[0].bone = g_rag_hash[0]; defs[0].parent = -1; defs[0].mass = 25.f;
    defs[0].a[0] = -9.f; defs[0].b[0] = 9.f; defs[0].radius = 12.f;
    defs[1].bone = g_rag_hash[1]; defs[1].parent = 0; defs[1].joint = OSK_RAGJ_BALL; defs[1].mass = 20.f;
    defs[1].a[2] = -14.f; defs[1].b[2] = 14.f; defs[1].radius = 12.f;
    defs[1].joint_parent[2] = 40.f;

    f32 world[12] = {1, 0, 0, pos[0], 0, 1, 0, pos[1], 0, 0, 1, pos[2]};
    CHECK(osk_ragdoll_start(r, defs, 2, skel, pose, world, NULL) == 1);
}

static void test_behavior_vars_visemes_and_ragdoll(void) {
    /* 5a. hkb Behavior Variables & WaitForAnimationEvent */
    const u32 ref = 0x12345u;
    osk_actors_set_anim_var_bool(ref, "bIsBlocking", 1);
    osk_actors_set_anim_var_int(ref, "iRightHandType", 4);
    osk_actors_set_anim_var_float(ref, "Speed", 145.5f);
    CHECK(osk_actors_get_anim_var_bool(ref, "bIsBlocking") == 1);
    CHECK(osk_actors_get_anim_var_int(ref, "iRightHandType") == 4);
    CHECK_NEAR(osk_actors_get_anim_var_float(ref, "Speed"), 145.5f, 0.01f);

    g_anim_ev_fired = 0;
    u32 wh = osk_actors_register_anim_event_wait(ref, "WeaponSwing", on_anim_ev, NULL);
    CHECK(wh != 0);
    osk_actors_dispatch_anim_event(ref, "OtherEvent");
    CHECK(g_anim_ev_fired == 0);
    osk_actors_dispatch_anim_event(ref, "WeaponSwing");
    CHECK(g_anim_ev_fired == 1);
    osk_actors_unregister_anim_event_wait(wh);
    osk_actors_dispatch_anim_event(ref, "WeaponSwing");
    CHECK(g_anim_ev_fired == 1);

    /* 5b. 16-phoneme visemes + TRDT emotion + procedural eye-blink + speech head gesture */
    OskFacialPose fp;
    memset(&fp, 0, sizeof(fp));
    f32 vis[16] = {0};
    vis[0] = 0.9f;  /* Aah (open jaw) */
    vis[12] = 0.8f; /* Oh (lip round) */
    vis[6] = 0.7f;  /* Eee (lip wide) */
    f32 blink_t = 0.05f, gest_phase = 0.f;
    for (int i = 0; i < 12; i++) {
        osk_actors_facial_step(&fp, vis, 16, OSK_EMO_HAPPY, 0.9f, &blink_t, &gest_phase, 0, 0.033f);
    }
    CHECK(fp.jaw_open > 0.3f);
    CHECK(fp.lip_round > 0.3f);
    CHECK(fp.lip_wide > 0.25f);
    CHECK(fp.smile > 0.5f && fp.frown < 0.05f);
    CHECK(fabsf(fp.head_nod) > 0.001f || fabsf(fp.head_tilt) > 0.001f);

    /* Emotion: ANGER should furrow brow and frown */
    for (int i = 0; i < 20; i++) {
        osk_actors_facial_step(&fp, NULL, 0, OSK_EMO_ANGER, 1.0f, &blink_t, &gest_phase, 0, 0.05f);
    }
    CHECK(fp.brow_furrow > 0.6f && fp.frown > 0.4f);

    /* Dead/asleep -> eyes closed (blink = 1) */
    osk_actors_facial_step(&fp, NULL, 0, OSK_EMO_NEUTRAL, 0.f, &blink_t, &gest_phase, 1, 0.05f);
    CHECK_NEAR(fp.blink, 1.0f, 0.01f);

    /* 5c. Powered Ragdoll: Hit Flinch, Face-up/Face-down Get-Up Blend, Ragdoll Contacts, Buoyancy */
    OskAnimSkeleton skel;
    OskRagdollBody defs[2];
    OskAnimMat34 pose[2], anim_pose[2];
    OskRagdoll r1, r2;
    f32 p1[3] = {0.f, 0.f, 0.f}, p2[3] = {10.f, 0.f, 0.f};
    make_ragdoll_pair(&skel, defs, pose, &r1, p1, 0);
    make_ragdoll_pair(&skel, defs, anim_pose, &r2, p2, 1);

    /* Face-up vs face-down check */
    CHECK(osk_ragdoll_is_face_up(&r1) == 1);
    CHECK(osk_ragdoll_is_face_up(&r2) == 0);

    /* Hit flinch impulse */
    OskRagFlinch fl;
    memset(&fl, 0, sizeof(fl));
    f32 imp[3] = {120.f, 0.f, 20.f};
    osk_ragdoll_flinch_trigger(&fl, 1, imp, 0.25f);
    CHECK(fl.active == 1);
    CHECK(osk_ragdoll_flinch_step(&fl, 0.05f) == 1);
    f32 before_x = pose[1][3];
    osk_ragdoll_flinch_apply(&fl, &skel, pose);
    CHECK(fabsf(pose[1][3] - before_x) > 0.1f);

    /* Get-up blend */
    f32 world_id[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    OskRagGetUp gu;
    osk_ragdoll_begin_getup(&r1, &skel, world_id, 0.4f, &gu);
    CHECK(gu.active == 1 && gu.face_up == 1);
    CHECK(osk_ragdoll_blend_getup(&gu, anim_pose, 2, 0.2f) == 1);
    CHECK(osk_ragdoll_blend_getup(&gu, anim_pose, 2, 0.25f) == 0);

    /* Ragdoll-vs-ragdoll capsule separation */
    u32 contacts = osk_ragdoll_collide_ragdoll(&r1, &r2);
    CHECK(contacts > 0);

    /* Ragdoll-vs-clutter sphere contact */
    f32 sphere_c[3] = {r1.b[0].x[0] + 5.f, r1.b[0].x[1], r1.b[0].x[2]};
    f32 push[3] = {0.f, 0.f, 0.f};
    CHECK(osk_ragdoll_collide_sphere(&r1, sphere_c, 20.f, 0.5f, push) == 1);
    CHECK(fabsf(push[0]) + fabsf(push[1]) + fabsf(push[2]) > 0.01f);

    /* Ragdoll water buoyancy & river flow (add flat terrain floor so cell counts as loaded) */
    OskCollisionConfig ccfg = {4, 16, 64};
    size_t csz = osk_collision_world_size(&ccfg);
    void *cmem = calloc(1, csz);
    OskCollisionWorld *col = osk_collision_world_init(cmem, csz, &ccfg);
    CHECK(col != NULL);
    static f32 flat_heights[OSK_TERRAIN_CELL_VERTS * OSK_TERRAIN_CELL_VERTS];
    memset(flat_heights, 0, sizeof(flat_heights));
    osk_collision_add_terrain_heights(col, 0, 0, flat_heights, NULL);
    osk_collision_add_terrain_heights(col, -1, 0, flat_heights, NULL);
    osk_collision_set_default_water(col, 1, 200.f); /* deeply submerged */
    f32 flow[3] = {80.f, 0.f, 0.f};
    osk_ragdoll_set_water_flow(flow);
    f32 x0 = r1.b[0].x[0];
    for (int s = 0; s < 30; s++) osk_ragdoll_step(&r1, col, 1.f / 60.f);
    CHECK(r1.b[0].x[0] > x0 + 5.0f); /* carried downstream by river current */
    f32 zero_flow[3] = {0.f, 0.f, 0.f};
    osk_ragdoll_set_water_flow(zero_flow);
    free(cmem);
}

/* ============================================================================
 * 6. CRIME, FACT CRVA, PLAYABLE JAIL, EVIDENCE CHESTS, THANE & THIEVES GUILD
 * ============================================================================ */
static void test_crime_playable_jail_and_chests(void) {
    OskCrimeSys c;
    osk_crime_init(&c);

    /* GMST loading overrides */
    CHECK(osk_crime_gmst_set(&c, "iCrimeGoldEscape", 150.0f) == 1);
    CHECK(c.gmst.gold_escape == 150u);
    CHECK(osk_crime_gmst_set(&c, "iCrimeGoldMurder", 1200.0f) == 1);

    /* FACT CRVA override for Whiterun */
    OskCrimeFactCrva wr = *osk_crime_hold_crva(&c, OSK_HOLD_WHITERUN);
    wr.escape = 175u;
    CHECK(osk_crime_register_faction_crva(&c, OSK_HOLD_WHITERUN, &wr) == 1);
    CHECK(osk_crime_bounty_for_hold(&c, OSK_HOLD_WHITERUN, OSK_CRIME_TRESPASS, 0) == wr.trespass);

    /* Report assault (40) + theft (200 value -> 100 bounty) in Whiterun */
    CHECK(osk_crime_report(&c, OSK_HOLD_WHITERUN, OSK_CRIME_ASSAULT, 0, 0x7001u) >= 0);
    CHECK(osk_crime_report(&c, OSK_HOLD_WHITERUN, OSK_CRIME_THEFT, 200, 0x7001u) >= 0);
    CHECK(c.holds[OSK_HOLD_WHITERUN].bounty == 140u);

    /* Thane immunity (once per hold, clears bounty <= 3000) */
    osk_crime_set_thane(&c, OSK_HOLD_WHITERUN, 1);
    CHECK(osk_crime_can_use_thane(&c, OSK_HOLD_WHITERUN) == 1);
    CHECK(osk_crime_use_thane_immunity(&c, OSK_HOLD_WHITERUN) == 1);
    CHECK(c.holds[OSK_HOLD_WHITERUN].bounty == 0u);
    /* Second offense: Thane already used! */
    osk_crime_report(&c, OSK_HOLD_WHITERUN, OSK_CRIME_ASSAULT, 0, 0x7002u);
    CHECK(osk_crime_can_use_thane(&c, OSK_HOLD_WHITERUN) == 0);

    /* Thieves Guild bribe vs Guildmaster + Hold Influence discount */
    osk_crime_report(&c, OSK_HOLD_RIFT, OSK_CRIME_MURDER, 0, 0x7003u);
    u32 b_rift = c.holds[OSK_HOLD_RIFT].bounty;
    osk_crime_set_thieves_guild(&c, 1, 0, 0u);
    u32 cost_member = osk_crime_bribe_cost(&c, OSK_HOLD_RIFT, 30.f, 1);
    CHECK(cost_member == b_rift / 2u);
    osk_crime_set_thieves_guild(&c, 1, 1, 1u << OSK_HOLD_RIFT);
    u32 cost_gm = osk_crime_bribe_cost(&c, OSK_HOLD_RIFT, 30.f, 1);
    CHECK(cost_gm == b_rift / 4u); /* Guildmaster in influenced hold = 25% of large bounty (half of standard TG bribe) */
    u32 paid = 999u;
    CHECK(osk_crime_pay_bribe(&c, OSK_HOLD_RIFT, 1000u, 30.f, 1, &paid) == 1);
    CHECK(paid == cost_gm && c.holds[OSK_HOLD_RIFT].bounty == 0u);
    /* Petty bounty <= 100 for Guildmaster in influenced hold = free (0 gold) */
    osk_crime_report(&c, OSK_HOLD_RIFT, OSK_CRIME_ASSAULT, 0, 0x7009u);
    CHECK(osk_crime_bribe_cost(&c, OSK_HOLD_RIFT, 30.f, 1) == 0u);
    CHECK(osk_crime_pay_bribe(&c, OSK_HOLD_RIFT, 0u, 30.f, 1, &paid) == 1 && paid == 0u);

    /* Playable Jail + Physical Evidence Chest & Prisoner's Belongings Chest */
    osk_crime_report(&c, OSK_HOLD_WHITERUN, OSK_CRIME_THEFT, 400, 0x7004u);
    OskConfiscatedItem inv[3] = {
        {0x13983u, 1, 120, 0, {0, 0, 0}},              /* legitimate Steel Sword -> Belongings Chest */
        {0x64B33u, 2, 500, 1, {0, 0, 0}},              /* stolen Diamond -> Evidence Chest */
        {OSK_LOCKPICK_FORM_ID, 5, 2, 0, {0, 0, 0}}     /* 5 lockpicks -> 4 to Belongings, 1 kept by prisoner! */
    };
    OskJailInfo jinfo;
    CHECK(osk_crime_enter_jail(&c, OSK_HOLD_WHITERUN, inv, 3, &jinfo) == 1);
    CHECK(jinfo.phase == OSK_JAIL_IN_CELL);
    CHECK(jinfo.jail_cell_form != 0 && jinfo.evidence_chest_ref != 0 && jinfo.belongings_chest_ref != 0);
    CHECK(jinfo.evidence_moved == 1u && jinfo.belongings_moved == 2u);
    CHECK(osk_crime_chest_count(&c, OSK_HOLD_WHITERUN, 1) == 1u);
    CHECK(osk_crime_chest_count(&c, OSK_HOLD_WHITERUN, 0) == 2u);
    CHECK(c.belongings_chest[OSK_HOLD_WHITERUN][1].count == 4u); /* 1 lockpick kept on player */

    /* Escape jail: adds CRVA escape bounty (175), gear remains in chests to loot back */
    u32 pre_bounty = c.holds[OSK_HOLD_WHITERUN].bounty;
    CHECK(osk_crime_escape_jail(&c, 1, 0x7005u) == 1);
    CHECK(osk_crime_jail_phase(&c, NULL) == OSK_JAIL_ESCAPED);
    CHECK(c.holds[OSK_HOLD_WHITERUN].bounty == pre_bounty + 175u);
    OskConfiscatedItem looted[8];
    u32 n_loot = osk_crime_loot_chest(&c, OSK_HOLD_WHITERUN, 1, looted, 8);
    CHECK(n_loot == 1u && looted[0].form_id == 0x64B33u);

    /* Re-arrest & sleep in jail bed to serve time: returns belongings, clears bounty */
    CHECK(osk_crime_enter_jail(&c, OSK_HOLD_WHITERUN, inv, 3, &jinfo) == 1);
    u32 days = 0, ret_n = 0;
    f32 xp_lost = 0.f;
    CHECK(osk_crime_sleep_in_jail_bed(&c, &days, &xp_lost, looted, 8, &ret_n) == 1);
    CHECK(days >= 1u && days <= 7u && xp_lost > 0.f);
    CHECK(ret_n >= 2u); /* belongings returned */
    CHECK(c.holds[OSK_HOLD_WHITERUN].bounty == 0u);
    CHECK(osk_crime_chest_count(&c, OSK_HOLD_WHITERUN, 1) == 1u); /* stolen diamond stays in Evidence Chest */
}

/* ============================================================================
 * 7. STATEFUL STEALTH & DYNAMIC LIGHT SAMPLER
 * ============================================================================ */
static void test_stateful_stealth_and_light(void) {
    OskDetectionTable tbl;
    osk_stealth_state_init(&tbl);
    CHECK(osk_stealth_gmst_set(&tbl.gmst, "fSneakMaxDistance", 2500.0f) == 1);
    CHECK_NEAR(tbl.gmst.max_distance, 2500.0f, 0.01f);

    /* Observer 1 faces player directly (300u away, sunlit); Observer 2 is an ally 500u away facing away */
    OskStealthObserverEx obs[2];
    memset(obs, 0, sizeof(obs));
    obs[0].ref_id = 0x8001u; obs[0].faction_group = 0xFA01u;
    obs[0].pos[0] = 0.f; obs[0].pos[1] = 300.f; obs[0].heading = 3.14159f; /* looking toward -Y (player at 0,0) */
    obs[0].perception_skill = 30.f;
    obs[1].ref_id = 0x8002u; obs[1].faction_group = 0xFA01u;
    obs[1].pos[0] = 500.f; obs[1].pos[1] = 300.f; obs[1].heading = 0.f; /* facing away (+Y) */
    obs[1].perception_skill = 15.f;

    OskStealthIn in;
    memset(&in, 0, sizeof(in));
    in.has_light_level = 1;
    in.light_level = 0.9f;
    in.sneak_skill = 15.f;
    in.speed = 180.f;
    in.armor_weight = 40.f;
    in.exterior = 1;

    f32 peak = 0.f;
    for (int s = 0; s < 30; s++) peak = osk_stealth_state_update(&tbl, &in, obs, 2, 0.1f);
    CHECK(peak >= 0.99f);
    const OskDetectionEntry *e0 = osk_stealth_state_get(&tbl, 0x8001u, 0x14u);
    const OskDetectionEntry *e1 = osk_stealth_state_get(&tbl, 0x8002u, 0x14u);
    CHECK(e0 != NULL && e0->state == OSK_DETECT_DETECTED && e0->has_last_seen == 1);
    /* Ally 0x8002 must have received shared alert (>= 50 -> CAUTION/SEARCHING) */
    CHECK(e1 != NULL && e1->level >= 50.0f && e1->has_last_seen == 1);

    /* Move player far out of range -> meter decays after decay_timer */
    in.player[0] = 9000.f; in.speed = 0.f; in.light_level = 0.05f;
    for (int s = 0; s < 100; s++) osk_stealth_state_update(&tbl, &in, obs, 2, 0.25f);
    e0 = osk_stealth_state_get(&tbl, 0x8001u, 0x14u);
    CHECK(e0 != NULL && e0->level < 25.0f && e0->state == OSK_DETECT_HIDDEN);

    /* NPC-vs-NPC detection */
    OskStealthTarget tgt;
    memset(&tgt, 0, sizeof(tgt));
    tgt.ref_id = 0x8099u;
    tgt.pos[0] = 0.f; tgt.pos[1] = 100.f;
    tgt.light_level = 0.9f; tgt.speed = 200.f; tgt.sneak_skill = 15.f; tgt.armor_weight = 30.f;
    f32 npc_det = 0.f;
    for (int s = 0; s < 20; s++) npc_det = osk_stealth_npc_detect(&tbl, &obs[0], &tgt, NULL, NULL, 0.1f);
    CHECK(npc_det >= 65.0f);

    /* Dynamic light sampler: shadow vs sunlit, torch boost, campfire boost + timing benchmark */
    f32 p0[3] = {0.f, 0.f, 0.f};
    f32 dark_ext = osk_stealth_sample_light(p0, 1, 0.0f, 0.0f, 0.1f, NULL, 0);
    f32 sunlit_ext = osk_stealth_sample_light(p0, 1, 1.0f, 1.0f, 0.0f, NULL, 0);
    f32 shadow_ext = osk_stealth_sample_light(p0, 1, 1.0f, 0.0f, 0.0f, NULL, 0);
    CHECK(dark_ext < shadow_ext && shadow_ext < sunlit_ext);

    OskStealthLight lights[16];
    memset(lights, 0, sizeof(lights));
    lights[0].pos[0] = 60.f; lights[0].radius = 512.f; lights[0].intensity = 0.8f; lights[0].kind = OSK_SLIGHT_TORCH;
    for (int i = 1; i < 16; i++) {
        lights[i].pos[0] = (f32)(2000 + i * 200); lights[i].radius = 300.f; lights[i].intensity = 0.7f;
    }
    f32 torch_lit = osk_stealth_sample_light(p0, 0, 0.f, 0.f, 0.f, lights, 16);
    f32 dark_int = osk_stealth_sample_light(p0, 0, 0.f, 0.f, 0.f, NULL, 0);
    CHECK(torch_lit > dark_int + 0.3f);

    u64 t0 = now_us();
    volatile f32 sink = 0.f;
    for (int i = 0; i < 10000; i++) sink += osk_stealth_sample_light(p0, 1, 0.5f, 0.5f, 0.2f, lights, 16);
    u64 dt_us = now_us() - t0;
    printf("[BENCH] osk_stealth_sample_light (16 lights, 10k calls): %.3f us/call\n", (f32)dt_us / 10000.0f);
    CHECK((f32)dt_us / 10000.0f < 5.0f);
    (void)sink;
}

/* ============================================================================
 * 8. PHYSICS CONSTRAINTS, TRAPS, WATER BUOYANCY & MQ101 CART TETHER
 * ============================================================================ */
static int g_break_events = 0;
static void on_con_break(void *user, u32 ch, u32 ba, u32 bb) {
    (void)user; (void)ch; (void)ba; (void)bb;
    g_break_events++;
}

static int g_trap_hits = 0;
static u32 g_last_trap_ref = 0;
static f32 g_last_trap_dmg = 0.f;
static void on_trap_hit(void *user, u32 trap_ref, u8 kind, u32 victim_idx,
                        const f32 hit_pos[3], f32 impact_speed, f32 damage, f32 stagger) {
    (void)user; (void)kind; (void)victim_idx; (void)hit_pos; (void)impact_speed; (void)stagger;
    g_trap_hits++;
    g_last_trap_ref = trap_ref;
    g_last_trap_dmg = damage;
}

static u32 spawn_test_body(const f32 pos[3], f32 mass, u64 user) {
    f32 w[12] = {1, 0, 0, pos[0], 0, 1, 0, pos[1], 0, 0, 1, pos[2]};
    return osk_phys_add_sphere(15.f, mass, w, user);
}

static void test_physics_constraints_traps_buoyancy_cart(void) {
    osk_phys_clear();

    OskCollisionConfig ccfg = {4, 16, 64};
    size_t csz = osk_collision_world_size(&ccfg);
    void *cmem = calloc(1, csz);
    OskCollisionWorld *col = osk_collision_world_init(cmem, csz, &ccfg);
    CHECK(col != NULL);

    /* 8a. All 6 PBD constraint types */
    f32 p_sign[3] = {0.f, 0.f, 200.f};
    u32 b_sign = spawn_test_body(p_sign, 5.f, 1);
    CHECK(b_sign != OSK_PHYS_NONE);

    OskPhysConstraintDef cdef;
    memset(&cdef, 0, sizeof(cdef));
    cdef.kind = OSK_PCON_HINGE;
    cdef.body_a = b_sign;
    cdef.body_b = OSK_PHYS_NONE;
    cdef.pivot_a[2] = 20.f;
    cdef.pivot_b[0] = 0.f; cdef.pivot_b[1] = 0.f; cdef.pivot_b[2] = 220.f;
    cdef.axis_a[0] = 1.f; cdef.axis_b[0] = 1.f;
    cdef.stiffness = 0.9f;
    u32 ch_hinge = osk_phys_add_constraint(&cdef);
    CHECK(ch_hinge != 0);

    /* Add BALL_SOCKET, LIMITED_HINGE, PRISMATIC, STIFF_SPRING */
    f32 p_other[3] = {200.f, 0.f, 200.f};
    u32 b_other = spawn_test_body(p_other, 5.f, 2);
    cdef.body_a = b_other;
    cdef.pivot_b[0] = 200.f; cdef.pivot_b[2] = 220.f;
    cdef.kind = OSK_PCON_LIMITED_HINGE; cdef.min_limit = -0.5f; cdef.max_limit = 0.5f;
    CHECK(osk_phys_add_constraint(&cdef) != 0);

    f32 p_slide[3] = {400.f, 0.f, 200.f};
    u32 b_slide = spawn_test_body(p_slide, 5.f, 3);
    memset(&cdef, 0, sizeof(cdef));
    cdef.kind = OSK_PCON_PRISMATIC; cdef.body_a = b_slide;
    cdef.pivot_b[0] = 400.f; cdef.pivot_b[2] = 200.f;
    cdef.axis_b[2] = 1.f; cdef.min_limit = -30.f; cdef.max_limit = 30.f; cdef.stiffness = 0.9f;
    CHECK(osk_phys_add_constraint(&cdef) != 0);

    f32 p_spr[3] = {600.f, 0.f, 200.f};
    u32 b_spr = spawn_test_body(p_spr, 5.f, 4);
    memset(&cdef, 0, sizeof(cdef));
    cdef.kind = OSK_PCON_STIFF_SPRING; cdef.body_a = b_spr;
    cdef.pivot_b[0] = 600.f; cdef.pivot_b[2] = 260.f; cdef.rest_length = 60.f; cdef.stiffness = 0.85f;
    CHECK(osk_phys_add_constraint(&cdef) != 0);

    /* BREAKABLE constraint that snaps under a strong shove */
    f32 p_brk[3] = {800.f, 0.f, 200.f};
    u32 b_brk = spawn_test_body(p_brk, 5.f, 5);
    g_break_events = 0;
    osk_phys_set_break_fn(on_con_break, NULL);
    memset(&cdef, 0, sizeof(cdef));
    cdef.kind = OSK_PCON_BREAKABLE; cdef.body_a = b_brk;
    cdef.pivot_b[0] = 800.f; cdef.pivot_b[2] = 200.f;
    cdef.stiffness = 0.95f; cdef.break_impulse = 10.f;
    u32 ch_brk = osk_phys_add_constraint(&cdef);
    CHECK(ch_brk != 0);
    f32 big_kick[3] = {1200.f, 0.f, 0.f};
    osk_phys_push(b_brk, NULL, big_kick);

    for (int s = 0; s < 30; s++) osk_phys_step(col, 1.f / 60.f, NULL, 0);

    /* Hinged sign must stay suspended near pivot z=200 (did not fall to ground) */
    f32 out_m[12];
    CHECK(osk_phys_matrix(b_sign, out_m) == 1);
    CHECK(out_m[11] > 160.f);
    /* Prismatic slider stayed within [-30, +30] of z=200 */
    CHECK(osk_phys_matrix(b_slide, out_m) == 1);
    CHECK(out_m[11] >= 160.f && out_m[11] <= 240.f);
    /* Breakable snapped */
    CHECK(osk_phys_constraint_broken(ch_brk) == 1 && g_break_events >= 1);

    /* 8b. Physics Traps (bhkTrapListener): tripwire one-shot & pendulum blade velocity threshold */
    osk_phys_clear();
    g_trap_hits = 0;
    osk_phys_set_trap_fn(on_trap_hit, NULL);
    OskTrapDef tdef;
    memset(&tdef, 0, sizeof(tdef));
    tdef.ref_id = 0x7A01u;
    tdef.kind = OSK_TRAP_TRIPWIRE;
    tdef.armed = 1;
    tdef.one_shot = 1;
    tdef.pos[0] = 100.f; tdef.pos[1] = 0.f; tdef.pos[2] = 20.f;
    tdef.half_extents[0] = 40.f; tdef.half_extents[1] = 40.f; tdef.half_extents[2] = 40.f;
    tdef.damage = 25.f; tdef.stagger = 0.5f;
    u32 th = osk_phys_add_trap(&tdef);
    CHECK(th != 0 && osk_phys_trap_count() == 1u);

    OskPhysChar vict;
    memset(&vict, 0, sizeof(vict));
    vict.feet[0] = 100.f; vict.feet[1] = 0.f; vict.feet[2] = 0.f;
    vict.vel[0] = 150.f; vict.radius = 24.f; vict.height = 128.f;
    osk_phys_step(col, 1.f / 60.f, &vict, 1);
    CHECK(g_trap_hits == 1 && g_last_trap_ref == 0x7A01u && fabsf(g_last_trap_dmg - 25.f) < 0.01f);
    /* One-shot tripwire should NOT fire again on next step */
    osk_phys_step(col, 1.f / 60.f, &vict, 1);
    CHECK(g_trap_hits == 1);

    /* Pendulum blade linked to moving body: fires when fast, does not fire when stationary */
    f32 p_blade[3] = {300.f, 0.f, 60.f};
    u32 b_blade = spawn_test_body(p_blade, 20.f, 10);
    memset(&tdef, 0, sizeof(tdef));
    tdef.ref_id = 0x7A02u; tdef.kind = OSK_TRAP_PENDULUM_BLADE; tdef.armed = 1;
    tdef.body_handle = b_blade; tdef.half_extents[0] = 35.f; tdef.half_extents[1] = 35.f; tdef.half_extents[2] = 35.f;
    tdef.vel_threshold = 120.f; tdef.damage = 65.f; tdef.cooldown = 0.5f;
    CHECK(osk_phys_add_trap(&tdef) != 0);
    f32 blade_v[3] = {300.f, 0.f, 0.f};
    osk_phys_push(b_blade, NULL, blade_v);
    vict.feet[0] = 300.f; vict.feet[1] = 0.f; vict.feet[2] = 0.f; vict.vel[0] = 0.f;
    osk_phys_step(col, 1.f / 60.f, &vict, 1);
    CHECK(g_trap_hits == 2 && g_last_trap_ref == 0x7A02u);

    /* 8c. Water Buoyancy & River Flow (wood floats, iron sinks; 0 cost on dry land) */
    osk_phys_clear();
    osk_collision_set_default_water(col, 1, 100.f);
    f32 river_flow[3] = {120.f, 0.f, 0.f};
    osk_phys_set_water_flow(river_flow);
    f32 pw[3] = {0.f, 0.f, 40.f}, pi[3] = {100.f, 0.f, 80.f};
    u32 b_wood = spawn_test_body(pw, 5.f, 11);
    u32 b_iron = spawn_test_body(pi, 20.f, 12);
    osk_phys_set_buoyancy(b_wood, 1.8f); /* floats strongly */
    osk_phys_set_buoyancy(b_iron, 0.3f); /* sinks */
    for (int s = 0; s < 60; s++) osk_phys_step(col, 1.f / 60.f, NULL, 0);
    f32 wood_m[12], iron_m[12];
    osk_phys_matrix(b_wood, wood_m);
    osk_phys_matrix(b_iron, iron_m);
    CHECK(wood_m[11] > 60.f); /* floated upward toward surface z=100 */
    CHECK(wood_m[3] > 15.f);  /* pushed downstream by river flow */
    CHECK(iron_m[11] < wood_m[11]); /* iron sank lower than wood */
    f32 zflow[3] = {0.f, 0.f, 0.f};
    osk_phys_set_water_flow(zflow);

    /* Dry-land 0-cost benchmark (no constraints, no traps, no water) */
    osk_phys_clear();
    osk_collision_set_default_water(col, 0, 0.f);
    for (int i = 0; i < 16; i++) {
        f32 p[3] = {(f32)(i * 60), 0.f, 50.f};
        spawn_test_body(p, 5.f, (u64)(100 + i));
    }
    u64 t0 = now_us();
    for (int s = 0; s < 200; s++) osk_phys_step(col, 1.f / 60.f, NULL, 0);
    u64 dt_us = now_us() - t0;
    printf("[BENCH] osk_phys_step (16 bodies, dry land, 0 constraints/traps): %.2f us/frame\n", (f32)dt_us / 200.0f);
    CHECK((f32)dt_us / 200.0f < 100.0f);

    /* 8d. MQ101 / Wagon Cart Tether Physics (cart_physics_defaults.json 1:1) */
    OskCartPhysParams cp;
    osk_phys_cart_defaults(&cp);
    CHECK_NEAR(cp.grav_mult, 3.5f, 0.001f);
    CHECK_NEAR(cp.friction, 100.0f, 0.001f);
    CHECK_NEAR(cp.mass, 130.0f, 0.001f);
    CHECK_NEAR(cp.wheel_ang_damp, 0.01f, 0.001f);
    CHECK_NEAR(cp.tip_impulse, 500.0f, 0.001f);
    CHECK_NEAR(cp.cart_limit_min, -0.75f, 0.001f);
    CHECK_NEAR(cp.cart_limit_max, 0.75f, 0.001f);
    CHECK_NEAR(cp.tether_offset[0], 50.0f, 0.001f);
    CHECK_NEAR(cp.tether_offset[1], 163.0f, 0.001f);
    CHECK_NEAR(cp.tether_offset[2], 13.0f, 0.001f);

    OskCartTetherState cs;
    memset(&cs, 0, sizeof(cs));
    cs.pos[0] = 0.f; cs.pos[1] = -200.f; cs.pos[2] = 0.f;
    f32 hpos[3] = {0.f, 0.f, 0.f};
    for (int s = 0; s < 60; s++) {
        hpos[1] += 180.f * (1.f / 60.f); /* horse trots along +Y */
        osk_phys_cart_tether_step(&cs, &cp, hpos, 0.f, 0.f, 1.f / 60.f);
    }
    CHECK(cs.pos[1] > -50.f); /* cart pulled smoothly behind horse */
    CHECK(cs.wheel_spin > 1.0f); /* wheels rotated */
    CHECK(cs.hitch_angle >= cp.cart_limit_min && cs.hitch_angle <= cp.cart_limit_max);
    /* Harness left/right bones symmetrically offset around cart */
    CHECK(fabsf(cs.harness_left[0] + cs.harness_right[0]) < 1.0f);
    CHECK(fabsf(cs.harness_right[0] - cs.harness_left[0]) > 50.f);

    osk_phys_clear();
    free(cmem);
}

/* ============================================================================
 * 9. OFF-CENTER GRAB TORQUE, HORSE SWIM/DISMOUNT/TRAMPLE/AI & DRAGON RIDING
 * ============================================================================ */
static void test_grab_mounts_and_dragon_riding(void) {
    /* 9a. Off-center grab torque */
    OskGrabState g;
    osk_grab_init(&g);
    f32 com[3] = {0.f, 100.f, 50.f};
    f32 grab_pt[3] = {20.f, 100.f, 65.f}; /* off-center corner */
    CHECK(osk_grab_start_at(&g, 0x3333u, com, grab_pt, 5.f) == 1);
    f32 eye[3] = {0.f, 0.f, 120.f}, fwd[3] = {0.f, 1.f, 0.f};
    f32 lin_v[3] = {0}, ang_v[3] = {0};
    CHECK(osk_grab_update_ex(&g, eye, fwd, 1.f / 60.f, lin_v, ang_v) == 1);
    CHECK(fabsf(ang_v[0]) + fabsf(ang_v[1]) + fabsf(ang_v[2]) > 0.01f); /* realistic swing torque */
    CHECK(osk_grab_release(&g, 0.f, lin_v) == 0x3333u);

    /* Ragdoll-limb drag */
    f32 limb[3] = {0.f, 90.f, 40.f};
    CHECK(osk_grab_start_ragdoll(&g, 0x4444u, 2, limb, 15.f) == 1);
    CHECK(g.is_ragdoll == 1 && g.ragdoll_body_idx == 2);
    CHECK(osk_grab_update(&g, eye, fwd, 1.f / 60.f, lin_v) == 1);
    osk_grab_release(&g, 0.f, NULL);

    /* 9b. Horse swimming, dismount rules, trampling, flee vs brave AI */
    OskMountState m;
    osk_mount_init(&m);
    f32 hpos[3] = {0.f, 0.f, 0.f};
    CHECK(osk_mount_enter(&m, 0x68D73u, hpos, 0.f) == 1);

    /* In deep water: horse enters swimming, cannot jump or dismount */
    OskCollisionConfig ccfg = {4, 16, 64};
    size_t csz = osk_collision_world_size(&ccfg);
    void *cmem = calloc(1, csz);
    OskCollisionWorld *col = osk_collision_world_init(cmem, csz, &ccfg);
    CHECK(col != NULL);
    static f32 mount_flat[OSK_TERRAIN_CELL_VERTS * OSK_TERRAIN_CELL_VERTS];
    memset(mount_flat, 0, sizeof(mount_flat));
    osk_collision_add_terrain_heights(col, 0, 0, mount_flat, NULL);
    osk_collision_add_terrain_heights(col, -1, 0, mount_flat, NULL);
    osk_collision_set_default_water(col, 1, 90.f); /* depth 90 >= OSK_HORSE_SWIM_DEPTH (55) */
    OskMountInput minp;
    memset(&minp, 0, sizeof(minp));
    minp.throttle = 1.f; minp.sprint_held = 1; minp.jump_pressed = 1;
    osk_mount_update(&m, &minp, 0.05f, col);
    CHECK(m.swimming == 1 && m.jumped == 0);
    CHECK(osk_mount_can_dismount(&m) == 0);
    f32 dpos[3];
    CHECK(osk_mount_exit_safe(&m, col, dpos) == 0);

    /* Back on dry land: sprint gallop enables trampling & safe dismount works */
    osk_collision_set_default_water(col, 0, 0.f);
    minp.jump_pressed = 0;
    m.pos[2] = 0.f;
    for (int s = 0; s < 30; s++) osk_mount_update(&m, &minp, 1.f / 60.f, col);
    CHECK(m.swimming == 0);
    f32 victim_p[3] = {m.pos[0], m.pos[1] + 20.f, m.pos[2]};
    f32 tdmg = 0.f, tkb = 0.f;
    CHECK(osk_mount_trample_check(&m, victim_p, 24.f, &tdmg, &tkb) == 1);
    CHECK(tdmg >= 15.f && tkb > 100.f);
    CHECK(osk_mount_can_dismount(&m) == 1);
    CHECK(osk_mount_exit_safe(&m, col, dpos) == 1 && m.active == 0);
    free(cmem);

    /* Horse flee vs Shadowmere brave combat AI */
    OskHorseAiState timid, shadowmere;
    memset(&timid, 0, sizeof(timid));
    memset(&shadowmere, 0, sizeof(shadowmere));
    shadowmere.brave = 1;
    f32 threat[3] = {200.f, 0.f, 0.f};
    osk_mount_horse_ai_update(&timid, threat, 1, 0.1f);
    osk_mount_horse_ai_update(&shadowmere, threat, 1, 0.1f);
    CHECK(timid.mode == OSK_HORSE_AI_FLEE && timid.pos[0] < 0.f); /* fled away from +X */
    CHECK(shadowmere.mode == OSK_HORSE_AI_FIGHT && shadowmere.pos[0] > 0.f); /* charged threat */

    /* 9c. Dragon Riding state machine */
    OskDragonRideState dr;
    osk_dragon_ride_init(&dr);
    f32 dstart[3] = {0.f, 0.f, 0.f}, rider[3];
    CHECK(osk_dragon_ride_mount(&dr, 0xD4A60u, dstart, 0.f) == 1);
    CHECK(dr.phase == OSK_DRIDE_MOUNTING);
    for (int s = 0; s < 40; s++) osk_dragon_ride_update(&dr, 0.1f, rider);
    CHECK(dr.phase == OSK_DRIDE_ORBIT);
    CHECK(dr.pos[2] > 500.f);

    /* Lock target & command attack */
    f32 dtgt[3] = {800.f, 800.f, 0.f};
    osk_dragon_ride_lock_target(&dr, 0x9991u, dtgt);
    CHECK(osk_dragon_ride_command_attack(&dr) == 1 && dr.phase == OSK_DRIDE_ATTACK_TARGET);

    /* Landing rejected when nav_area < 250 or dist > 3000, accepted when valid */
    f32 bad_far[3] = {9000.f, 0.f, 0.f};
    f32 good_land[3] = {200.f, 200.f, 0.f};
    CHECK(osk_dragon_ride_request_land(&dr, good_land, 100.f) == 0);
    CHECK(osk_dragon_ride_request_land(&dr, bad_far, 500.f) == 0);
    CHECK(osk_dragon_ride_request_land(&dr, good_land, 400.f) == 1);
    CHECK(dr.phase == OSK_DRIDE_LANDING);

    /* Fast travel while riding */
    f32 ft_dest[3] = {5000.f, -3000.f, 100.f};
    CHECK(osk_dragon_ride_fast_travel(&dr, ft_dest, 1.5f) == 1);
    CHECK(dr.phase == OSK_DRIDE_ORBIT);
    CHECK_NEAR(dr.orbit_center[0], 5000.f, 0.1f);

    /* Land to completion -> dismount */
    CHECK(osk_dragon_ride_request_land(&dr, ft_dest, 500.f) == 1);
    for (int s = 0; s < 120; s++) osk_dragon_ride_update(&dr, 0.1f, rider);
    CHECK(osk_dragon_ride_dismount(&dr, dpos) == 1 && dr.active == 0);
}

/* ============================================================================
 * 10. ZERO-COST WORLD PARITY
 * ============================================================================ */
static void test_zero_cost_world_parity(void) {
    /* 10a. 9 fade-node sub-context multipliers (Complex / City / Interior / SkyCell) */
    OskWorldFadeCtxMults m;
    osk_world_fade_ctx_defaults(&m);
    m.obj_complex = 0.75f; m.item_complex = 0.6f; m.actor_complex = 0.85f;
    m.obj_city = 0.8f; m.item_city = 0.7f; m.actor_city = 0.9f;
    m.obj_interior = 0.5f; m.item_interior = 0.4f; m.actor_interior = 0.6f;
    m.sky_cell = 1.5f;
    osk_world_set_fade_ctx_mults(&m);

    f32 fo = 0.f, fi = 0.f, fa = 0.f;
    osk_world_set_fade_context(OSK_FADE_CTX_COMPLEX);
    CHECK(osk_world_fade_context() == OSK_FADE_CTX_COMPLEX);
    osk_world_active_fade_mults(&fo, &fi, &fa);
    CHECK_NEAR(fo, 0.75f, 0.001f); CHECK_NEAR(fi, 0.6f, 0.001f); CHECK_NEAR(fa, 0.85f, 0.001f);

    osk_world_set_fade_context(OSK_FADE_CTX_CITY);
    osk_world_active_fade_mults(&fo, &fi, &fa);
    CHECK_NEAR(fo, 0.8f, 0.001f); CHECK_NEAR(fi, 0.7f, 0.001f); CHECK_NEAR(fa, 0.9f, 0.001f);

    osk_world_set_fade_context(OSK_FADE_CTX_INTERIOR);
    osk_world_active_fade_mults(&fo, &fi, &fa);
    CHECK_NEAR(fo, 0.5f, 0.001f); CHECK_NEAR(fi, 0.4f, 0.001f); CHECK_NEAR(fa, 0.6f, 0.001f);

    osk_world_set_fade_context(OSK_FADE_CTX_SKYCELL);
    osk_world_active_fade_mults(&fo, &fi, &fa);
    CHECK_NEAR(fo, 1.5f, 0.001f);

    osk_world_set_fade_context(OSK_FADE_CTX_DEFAULT);

    /* 10b. Camera FOV LOD scale C (1.0 at default 65 deg Hor+ FOV = tan(32.5)*0.75, < 1.0 when zoomed in) */
    f32 proj_65 = 1.0f / (tanf(65.0f * 0.5f * 3.14159265f / 180.0f) * 0.75f);
    f32 proj_32 = 1.0f / (tanf(32.5f * 0.5f * 3.14159265f / 180.0f) * 0.75f);
    f32 c_65 = osk_world_compute_fov_lod_scale(proj_65);
    f32 c_32 = osk_world_compute_fov_lod_scale(proj_32);
    CHECK_NEAR(c_65, 1.0f, 0.01f);
    CHECK(c_32 < 0.6f && c_32 > 0.35f);

    /* 10c. fLODLandDropAmount (230) & fLandLOFadeSeconds (15) */
    f32 origin[2] = {0}, drop = 0.f, blend = 0.f;
    osk_world_lod_grid_origin(origin, &drop, &blend);
    CHECK_NEAR(drop, 230.0f, 0.01f);
    osk_world_set_land_lod_params(250.0f, 12.0f);
    osk_world_lod_grid_origin(origin, &drop, &blend);
    CHECK_NEAR(drop, 250.0f, 0.01f);
    osk_world_set_land_lod_params(230.0f, 15.0f);

    /* 10d. Event-driven per-tree-reference BTT hide tracking */
    osk_world_tree_ref_clear_hidden();
    CHECK(osk_world_tree_ref_hidden_count() == 0u);
    for (u32 i = 0; i < 64; i++) osk_world_tree_ref_set_hidden(0x000B0000u + i, 1);
    CHECK(osk_world_tree_ref_hidden_count() == 64u);
    CHECK(osk_world_tree_ref_is_hidden(0x000B0000u + 17) == 1);
    CHECK(osk_world_tree_ref_is_hidden(0x000C0000u) == 0);
    osk_world_tree_ref_set_hidden(0x000B0000u + 17, 0);
    CHECK(osk_world_tree_ref_is_hidden(0x000B0000u + 17) == 0);
    CHECK(osk_world_tree_ref_hidden_count() == 63u);

    /* Lookup speed benchmark (event-driven hash table) */
    u64 t0 = now_us();
    volatile int hsum = 0;
    for (u32 i = 0; i < 100000; i++) hsum += osk_world_tree_ref_is_hidden(0x000B0000u + (i & 127u));
    u64 dt_us = now_us() - t0;
    printf("[BENCH] osk_world_tree_ref_is_hidden (100k lookups): %.4f us/lookup\n", (f32)dt_us / 100000.0f);
    CHECK((f32)dt_us / 100000.0f < 1.0f);
    (void)hsum;
    osk_world_tree_ref_clear_hidden();
}

int main(void) {
    test_process_levels_and_batch_sched();
    test_quest_ai_procedures();
    test_combat_ai_and_companions();
    test_navmesh_parity();
    test_behavior_vars_visemes_and_ragdoll();
    test_crime_playable_jail_and_chests();
    test_stateful_stealth_and_light();
    test_physics_constraints_traps_buoyancy_cart();
    test_grab_mounts_and_dragon_riding();
    test_zero_cost_world_parity();

    printf("test_ai_physics_stealth_crime_parity: %d checks, %d failures\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
