/* The test player at puzzles (side_puzzle.h). What stands where is read from the puzzle's own scripts. */
#include "app/host/side_puzzle.h"
#include "app/host/side_craft.h"
#include "actor/actor.h"
#include <math.h>

#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "inventory/inventory.h"
#include "world/world.h"

#define FROSTBITE 0x2B96Bu
#define FLAMES 0x12FCDu
#define FIREBOLT 0x12FD0u

static s32 var_of(OskQuestSys *qs, u32 ref, const char *name) {
    OskScriptValue v = {0};
    return osk_script_form_get_var(qs->vm, ref, 0, osk_script_name(qs->vm, name), &v) == OSK_OK ? (s32)v.v.i : -1;
}
static int put(OskQuestSys *qs, OskSideGoal *g, u32 how, u32 ref, u32 item) {
    u32 w = 0, c = 0;
    if (!osk_quest_ref_position(qs, ref, g->pos, &w, &c)) { /* (a plant, a thing no table knows: where it stands here) */
        const OskWorldCell *cells[64];
        const u32 n = osk_world_ready_cells(cells, 64);
        const OskCellRef *r = NULL;
        for (u32 i = 0; i < n && !r; i++) for (u32 k = 0; k < cells[i]->ref_count && !r; k++) if (cells[i]->refs[k].form_id == ref) r = &cells[i]->refs[k];
        if (!r) return 0;
        memcpy(g->pos, r->pos, 12), w = qs->player_world, c = qs->player_cell;
    }
    g->how = how, g->ref = ref, g->item = item, g->world = c ? 0 : w, g->cell = c;
    return 1;
}
/* The Oculory (mg06 50): cold turns the armillary a place on, fire one back; in the fourth the beams meet the lenses. Then
 * each lens to its own place by its button. */
static int oculory(OskQuestSys *qs, OskSideGoal *g) {
    static const u32 lens[3] = {0x94ABCu, 0x94ABBu, 0x94ABAu}, button[3] = {0x9BC57u, 0x9BC58u, 0x9BC59u};
    const s32 at = var_of(qs, 0x94ABDu, "::Positionvar_var");
    OSK_LOGI("side: the Oculory: beams %d, lenses %d %d %d", (int)at, (int)var_of(qs, lens[0], "DomeReady"), (int)var_of(qs, lens[1], "DomeReady"), (int)var_of(qs, lens[2], "DomeReady"));
    if (at > 0 && at != 4) {
        const u32 spell = at < 4 ? FROSTBITE : FLAMES;
        if (!osk_quest_has_spell(qs, OSK_PLAYER_REF, spell)) OSK_LOGI("side: NOTE: learns %08x from its tome", (unsigned)spell), osk_quest_add_spell(qs, OSK_PLAYER_REF, spell, 1);
        return put(qs, g, OSK_SIDE_CAST, 0x94ABDu, spell);
    }
    for (int i = 0; i < 3; i++) if (var_of(qs, lens[i], "DomeReady") <= 0) return put(qs, g, OSK_SIDE_USE, button[i], 0);
    return 0;
}
/* Serana's tomb (DLC1VQ01 19): each brazier goes to one of two rings, away from the side he pushes on; the first one's line of
 * light reaches the second, and so on round. */
static int tomb(OskQuestSys *qs, OskSideGoal *g) {
    static const struct { u32 brazier, from; } k[5] = {{0x02003E88u, 0x02003E8Du}, {0x02003E8Fu, 0x02003E93u}, {0x02003E90u, 0x02003E95u}, {0x02003E91u, 0x02003E98u}, {0x02003E92u, 0x02003E9Au}};
    static u32 at[5], done; /* (when all five burn the ring sinks, and they are let go again) */
    for (u32 i = 0; i < 5 && !done; i++) {
        if (var_of(qs, k[i].brazier, "::solved_var") > 0) continue;
        const u32 step = at[i]++ % 2u; /* beside it first, then the push, and until it has slid there */
        if (!step) { const int r = put(qs, g, OSK_SIDE_VISIT, k[i].from, 90); g->more = 1; return r; }
        f32 b[3], p[3];
        u32 w, c;
        /* (his hand only from there: the brazier hides half of its ring, and a step round it pushes it the other way) */
        if (!osk_quest_ref_position(qs, k[i].from, b, &w, &c) || !osk_quest_ref_position(qs, OSK_PLAYER_REF, p, &w, &c)) return 0;
        if (hypotf(b[0] - p[0], b[1] - p[1]) < 200.f) osk_quest_activate(qs, k[i].brazier, OSK_PLAYER_REF), OSK_LOGI("side: pushes brazier %08x from %08x, solved %d", (unsigned)k[i].brazier, (unsigned)k[i].from, (int)var_of(qs, k[i].brazier, "::solved_var"));
        const int r = put(qs, g, OSK_SIDE_WAIT, k[i].from, 0);
        g->secs = 5.f, g->ref = 0;
        return r;
    }
    done = 1;
    return 0;
}
/* Vahlok's tomb: a handle lights a path of slabs over a pit, one after another, and each goes out again soon after. */
static const struct { u32 handle, slab, behind; u16 from, done; } k_light[4] = {{0x0401ADD0u, 0x0401ADD1u, 0x0401ADD2u, 402, 335},
    {0x04024BE3u, 0x04024BE4u, 0x04026608u, 600, 610}, {0x04024BF0u, 0x04024BEEu, 0x04026607u, 610, 620}, {0x04024BF6u, 0x04024BF4u, 0x04026604u, 620, 630}};
/* ... and before that: a body on a trap door; an arrow, a blade and a flame, each to its statue; nine plates, each stepped on once. */
#define PLATE(ref) {320, 325, OSK_SIDE_VISIT, ref, 25}
static const struct { u16 from, done; u8 how; u32 ref, item; } k_vahlok[] = {
    {300, 305, OSK_SIDE_DRAG, 0x0401AD31u, 0x0401AD2Bu}, {300, 305, OSK_SIDE_USE, 0x0401AD2Au, 0}, {300, 305, OSK_SIDE_WAIT, 0x0401AD2Au, 0},
    {310, 315, OSK_SIDE_SHOOT, 0x04017378u, 0}, {310, 315, OSK_SIDE_BREAK, 0x04017377u, 0}, {310, 315, OSK_SIDE_CAST, 0x04017379u, 0x12FCDu},
    {320, 325, OSK_SIDE_VISIT, 0x040347D2u, 90}, PLATE(0x04027111u), PLATE(0x04027110u), PLATE(0x0402710Fu), PLATE(0x04027114u), PLATE(0x04027113u), PLATE(0x04027112u), PLATE(0x04027115u), PLATE(0x04027116u), PLATE(0x04027117u),
    /* (between them: both halves of the claw, off those who keep them, to their keyholes; the door of rings and Vahlok's hall) */
    {305, 310, OSK_SIDE_USE, 0x0401AC2Du, 0}, {305, 310, OSK_SIDE_TRIGGER, 0x04025AA2u, 0}, {315, 40, OSK_SIDE_LOOT, 0x0401CABAu, 0x0401CAC0u}, {315, 320, OSK_SIDE_USE, 0x0401ACE5u, 0}, {315, 320, OSK_SIDE_TRIGGER, 0x04025AB6u, 0}, {325, 40, OSK_SIDE_LOOT, 0x0401CAC2u, 0x0401CAC1u},
    {40, 401, OSK_SIDE_USE, 0x04025037u, 0}, {40, 402, OSK_SIDE_USE, 0x04025033u, 0}, {630, 100, OSK_SIDE_USE, 0x0401CACBu, 0}, {100, 45, OSK_SIDE_TRIGGER, 0x0401CAD3u, 0}};
static int vahlok_at(const OskQuestSys *qs) { /* the path he is to cross, -1 none */
    for (int i = 0; i < 4; i++) if (osk_quest_stage_done(qs, 0x04019B4Au, k_light[i].from) && !osk_quest_stage_done(qs, 0x04019B4Au, k_light[i].done)) return i;
    return -1;
}
static int vahlok(OskQuestSys *qs, OskSideGoal *g) {
    static u32 turn, at;
    const int i = vahlok_at(qs);
    if (i < 0) for (u32 n = 0; n < OSK_ARRAY_COUNT(k_vahlok); n++, at = (at + 1u) % OSK_ARRAY_COUNT(k_vahlok)) {
        if (!osk_quest_stage_done(qs, 0x04019B4Au, k_vahlok[at].from) || osk_quest_stage_done(qs, 0x04019B4Au, k_vahlok[at].done)) continue;
        if (k_vahlok[at].how == OSK_SIDE_LOOT && osk_inv_count(osk_inv_player(), k_vahlok[at].item)) continue;
        const int k = (int)at++ % (int)OSK_ARRAY_COUNT(k_vahlok), r = put(qs, g, k_vahlok[k].how, k_vahlok[k].ref, k_vahlok[k].item);
        g->more = 1, at %= OSK_ARRAY_COUNT(k_vahlok);
        if (k_vahlok[k].how == OSK_SIDE_WAIT) g->secs = 6.f, g->ref = 0;
        if (k_vahlok[k].item == 25u) g->from = 210.f; /* (from one plate to the next straight: the mesh goes round the field) */
        return r;
    }
    if (i < 0) return osk_quest_stage_done(qs, 0x04019B4Au, 335) && !osk_quest_stage_done(qs, 0x04019B4Au, 600) && put(qs, g, OSK_SIDE_VISIT, 0x04026609u, 150); /* (from the first on to the others) */
    if (turn++ & 1u) return put(qs, g, OSK_SIDE_SLABS, k_light[i].slab, k_light[i].behind);
    const int r = put(qs, g, OSK_SIDE_USE, k_light[i].handle, 0);
    g->more = 1;
    return r;
}
u32 side_puzzle_slab(OskQuestSys *qs, u32 ref) { /* (its linked reference without a keyword) */
    const OskRecRefLoc *l = osk_q_refl(qs, ref);
    const u32 *e = l && l->linked.count ? osk_q_list(qs->t.refl, l->linked, 2) : NULL;
    for (u32 i = 0; e && i < l->linked.count; i++) if (!e[2 * i]) return e[2 * i + 1];
    return 0;
}
/* The wayshrines of the Forgotten Vale (DLC1VQ07, the ewer): each rises out of the ground for its prelate, and its basin sets
 * a stage of its own. Not into one that is done: the portals in them carry off who walks in. */
static int vale(OskQuestSys *qs, OskSideGoal *g) {
    static const struct { u32 prelate, basin; s32 done; } k[4] = {{0x0200A8AFu, 0x02015FBDu, 82}, {0x0200A8B8u, 0x02015FBEu, 87}, {0x0200A8BBu, 0x02015FBFu, 92}, {0x0200A8BFu, 0x02015FC0u, 97}};
    static u32 at[4];
    for (u32 round = 1; round <= 3u; round++) { /* the nearest first: from one to the next it is a long way */
        f32 best = 1e12f, b[3], p[3];
        u32 w, c, n = 4;
        if (!osk_quest_ref_position(qs, OSK_PLAYER_REF, p, &w, &c)) return 0;
        for (u32 i = 0; i < 4; i++) {
            if (osk_quest_stage_done(qs, 0x02002853u, k[i].done) || at[i] >= 2u * round || !osk_quest_ref_position(qs, k[i].prelate, b, &w, &c)) continue;
            const f32 d = hypotf(b[0] - p[0], b[1] - p[1]);
            if (d < best) best = d, n = i;
        }
        if (n < 4) return at[n]++ % 2u ? put(qs, g, OSK_SIDE_USE, k[n].basin, 0) : put(qs, g, OSK_SIDE_TALK, k[n].prelate, 0);
    }
    return 0;
}
static u32 citizen(OskQuestSys *qs) {
    OskActorState as[64];
    const u32 n = osk_actors_list(as, 64);
    f32 p[3], best = 5000.f;
    u32 w, c, who = 0;
    if (!osk_quest_ref_position(qs, OSK_PLAYER_REF, p, &w, &c)) return 0;
    for (u32 i = 0; i < n; i++) {
        const f32 d = hypotf(as[i].pos[0] - p[0], as[i].pos[1] - p[1]);
        if (as[i].dead || d >= best || osk_quest_actor_protection(qs, as[i].ref_id) || osk_q_cond_value(qs, 560, as[i].ref_id, 0x13794u, 0) == 0.f) continue; /* ActorTypeNPC */
        best = d, who = as[i].ref_id;
    }
    return who;
}
/* What a stage takes that no marker and no script of a setter tells: read up in the quest's own records and scripts, and done
 * by his own hands. The steps of one quest and stage are gone through in order, then once more, three times at most. */
#define AL(id) (0xA0000000u | (id))            /* whatever the quest's alias `id` holds */
#define WE100 0xA17AEu
#define WEJS14 0xBED92u
#define REFUGEE(id) (0xC0000000u | (id))       /* WEJS14's: the afflicted one on the road */
#define KID(id) (0xD0000000u | (id))           /* WIChangeLocation08's: a child who wants to play */
#define HUNTER(id) (0xB0000000u | (id))        /* whatever WE100's holds: the dead treasure hunter's encounter */
#define CITIZEN 0xE0000000u                    /* whoever is nearest and may die */
#define SPARKS 0x2DD2Au
#define LYDIA 0xA2C94u
#define HIRE 0xB0EE6u      /* "Follow me. I need your help." */
#define DO_THIS 0x26E0Eu   /* "I need you to do something." */
#define DELPHINE 0x13485u
#define ESBERN 0x19DFDu
#define FORCE 0x13E07u /* Unrelenting Force */
#define UNBOUND 0x99F39u
typedef struct { const char *quest; s16 from, to; u8 how; u32 ref, item; f32 amount; } Step; /* amount: hours or, below 0, seconds; WAIT's item: until that hour of the day; USE: 1 = the next one at once, 2 = only when he is in that cell, 16 = before he follows the quest's marker */
#define MZINCHALEFT(q, st) {q, st, st, OSK_SIDE_USE, 0xBE4C7u, 0, 3}, {q, st, st, OSK_SIDE_USE, 0xBE4C8u, 0, 3}, {q, st, st, OSK_SIDE_USE, 0xBE4CAu, 0, 3}, {q, st, st, OSK_SIDE_USE, 0xBE4C8u, 0, 2}, \
    {q, st, st, OSK_SIDE_USE, 0xBE4CFu, 0, 3}, {q, st, st, OSK_SIDE_USE, 0xBE4CBu, 0, 3}, {q, st, st, OSK_SIDE_USE, 0xBE4CFu, 0, 3}, \
    {q, st, st, OSK_SIDE_USE, 0xBE4C7u, 0, 3}, {q, st, st, OSK_SIDE_USE, 0xC061Cu, 0, 3}, {q, st, st, OSK_SIDE_USE, 0xBE4CAu, 0, 2}
#define BEND_WILL 0x040179D8u
/* Hearthfire: the plan at the drafting table, then the first house at the workbench, part by part in its own order. */
#define PART(q, bench, form) {q, 110, 1000, OSK_SIDE_CRAFT, bench, form, 0}
#define HOUSE(q, table, bench) PART(q, table, 0x03003060u), PART(q, bench, 0x03003014u), PART(q, bench, 0x0300307Cu), PART(q, bench, 0x0300307Du), \
    PART(q, bench, 0x0300309Fu), PART(q, bench, 0x0300307Eu), PART(q, bench, 0x0300307Fu), PART(q, bench, 0x03003080u)
#define APO(how, ref) {"DLC2MQ06", 200, 200, how, ref, 0, 16}
#define CHIME(ref, far) {"DLC1LD_Arkngthamz", 88, 89, OSK_SIDE_CAST, ref, FIREBOLT, far}
/* The Bloodskal Blade's door: the blade's waves, lying and upright, at its seven lines (a power attack with the blade sends them) */
#define WAVE(ref, spell) {"DLC2RR03", 30, 49, OSK_SIDE_CAST, ref, spell, 600}, {"DLC2RR03", 30, 49, OSK_SIDE_WAIT, 0, 0, -4}
#define WAVE_LYING 0x0401AEAEu
#define WAVE_UPRIGHT 0x04033A27u
/* Neloth's errands: one of them begins, by chance, whenever he steps into a house of Tel Mithryn from elsewhere */
#define TELVANNI(q) {q, 0, 0, OSK_SIDE_VISIT, 0x040177D1u, 500, 0}, {q, 0, 0, OSK_SIDE_VISIT, 0x040177DAu, 700, 0}, {q, 0, 0, OSK_SIDE_VISIT, 0x040177D4u, 300, 0}
/* The Skaal have wishes once the player has been with them and gone again (Miraak's hold on them broken) */
#define SKAAL(q) {q, 0, 0, OSK_SIDE_VISIT, 0x040248DAu, 300, 0}, {q, 0, 0, OSK_SIDE_VISIT, 0x04019AC9u, 1500, 0}
/* Wulf's brother is met on the island's roads, by chance (DLC2WESL01) */
#define TORKILD(trig) {"DLC2WB01", 10, 10, OSK_SIDE_TRIGGER, trig, 0, 0}, {"DLC2WB01", 10, 10, OSK_SIDE_WAIT, 0, 0, -5}, {"DLC2WB01", 10, 10, OSK_SIDE_TALK, AL(3), 0, 0}, {"DLC2WB01", 10, 10, OSK_SIDE_KILL, AL(3), 0, 0}
#define HEWS {"DLC2dunHaknirTreasureQST", 70, 70, OSK_SIDE_USE, 0x040377EBu, 0, 0}, {"DLC2dunHaknirTreasureQST", 70, 70, OSK_SIDE_WAIT, 0, 0, -4}
#define CULTISTS(trig) {"DLC2WE09", 0, 0, OSK_SIDE_TRIGGER, trig, 0, 0}, {"DLC2WE09", 0, 0, OSK_SIDE_WAIT, 0, 0, -10}, {"DLC2WE09", 0, 0, OSK_SIDE_KILL, AL(17), 0, 0}, {"DLC2WE09", 0, 0, OSK_SIDE_KILL, AL(25), 0, 0}, {"DLC2WE09", 0, 0, OSK_SIDE_KILL, AL(30), 0, 0}
#define READS(q, book, base) {q, 0, 0, OSK_SIDE_USE, book, 0, 0}, {q, 0, 0, OSK_SIDE_WEAR, 0, base, 0}, {q, 0, 0, OSK_SIDE_WAIT, 0, 0, -60} /* (he takes it, and reads it from his bag) */
/* An eye of Apocrypha opens the gate to the next one */
#define SCRYE(q, ref) {q, 10, 19, OSK_SIDE_USE, ref, 0, 16}
/* ... a bridge that bends into place as he comes: straight over it */
#define BENT(q, ref) {q, 10, 19, OSK_SIDE_VISIT, ref, 120, 80}
/* ... a tome that leads to another part of the book */
#define TOME(q, ref) {q, 10, 19, OSK_SIDE_LEAVE, ref, 0, 0}
#define ACUMEN(how, ref) {"DLC2MQ05", 10, 289, how, ref, 0, (how) == OSK_SIDE_USE ? 16 : 0}
#define GEM(ref) {"DLC2KagrumezQST", 0, 249, OSK_SIDE_USE, ref, 0, 0}
#define GEM_WAIT(s) {"DLC2KagrumezQST", 0, 249, OSK_SIDE_WAIT, 0, 0, -(s)}
#define GEM_FOE(ref) {"DLC2KagrumezQST", 0, 249, OSK_SIDE_KILL, ref, 0, 0}
static const Step k_steps[] = {
    SKAAL("DLC2SV02Misc"), SKAAL("DLC2SkaalVillageFreeform1"), SKAAL("DLC2SkaalVillageFreeform2"),
    TELVANNI("DLC2TTR2"), TELVANNI("DLC2TTR3a"), TELVANNI("DLC2TTR3b"), TELVANNI("DLC2TTR4a"), TELVANNI("DLC2TTR7"),
    /* (who leaves the tower again before he has spoken with him is no test subject) */
    {"DLC2TTR4b", 0, 0, OSK_SIDE_VISIT, 0x040177D1u, 500, 0}, {"DLC2TTR4b", 0, 0, OSK_SIDE_VISIT, 0x040177DAu, 700, 0}, {"DLC2TTR4b", 0, 0, OSK_SIDE_TALK, 0x040177DAu, 0, 0}, {"DLC2TTR4b", 300, 300, OSK_SIDE_VISIT, 0x040177D1u, 500, 0}, {"DLC2TTR4b", 300, 300, OSK_SIDE_VISIT, 0x040177DAu, 700, 0}, {"DLC2TTR4b", 300, 300, OSK_SIDE_TALK, 0x040177DAu, 0, 0}, /* (begun at the foot of the tower it fails as he goes in; the next step out of doors offers it again) */
    /* (Neloth's extractor: an ash spawn's pile, by its perk; one walks on the shore by Tel Mithryn, one in the ash land) */
    {"DLC2TTR3a", 100, 199, OSK_SIDE_KILL, 0x0403C46Fu, 0, 0}, {"DLC2TTR3a", 100, 199, OSK_SIDE_USE, 0x0403C46Fu, 1, 0},
    {"DLC2TTR3a", 100, 199, OSK_SIDE_KILL, 0x04020ED7u, 0, 0}, {"DLC2TTR3a", 100, 199, OSK_SIDE_USE, 0x04020ED7u, 1, 0},
    {"DLC2TTR4a", 100, 199, OSK_SIDE_VISIT, 0x040337BFu, 40, 0}, /* (his spell's fault shows in the water: the sea north of Tel Mithryn) */
    {"DLC2RRFavor05", 20, 29, OSK_SIDE_LOOT, 0x04033D16u, 0x04024FA4u, 0}, /* (one of thirty strongboxes, in Crescius' house) */
    {"DLC2RR03", 30, 49, OSK_SIDE_TAKE, 0x0401E201u, 0, 0},
    WAVE(0x04033CCBu, WAVE_LYING), WAVE(0x04033CD8u, WAVE_UPRIGHT), WAVE(0x04033CD9u, WAVE_LYING),
    WAVE(0x04033CDAu, WAVE_LYING), WAVE(0x04033CDBu, WAVE_UPRIGHT), WAVE(0x04033CDCu, WAVE_LYING), {"DLC2RR03", 30, 49, OSK_SIDE_VISIT, 0x04037513u, 200, 1}, /* (a few steps back: from right below it he shoots past) */
    WAVE(0x04033CDDu, WAVE_UPRIGHT),
    HOUSE("BYOHHouseFalkreath", 0x03003063u, 0x03003066u), HOUSE("BYOHHousePale", 0x0300C3B1u, 0x0300C3B0u), HOUSE("BYOHHouseHjaalmarch", 0x0300A535u, 0x0300A534u),
    /* Lost to the Ages: the book (Dragonsreach has one), and the five chimes of Arkngthamz' Tonal Lock in their order */
    {"DLC1LD_Misc", 0, 0, OSK_SIDE_VISIT, 0x1A67Eu, 500, 0}, {"DLC1LD_Misc", 0, 0, OSK_SIDE_TAKE, 0x02006755u, 0, 0}, {"DLC1LD_Misc", 0, 0, OSK_SIDE_WEAR, 0, 0x02004D5Bu, 0},
    {"DLC1LD", 135, 135, OSK_SIDE_USE, 0xF2329u, 0, 0}, {"DLC1LD", 135, 135, OSK_SIDE_USE, 0xF2327u, 0, 0}, {"DLC1LD", 135, 135, OSK_SIDE_USE, 0xF2325u, 0, 0}, {"DLC1LD", 135, 135, OSK_SIDE_USE, 0xF2317u, 0, 0}, {"DLC1LD", 135, 135, OSK_SIDE_USE, 0xF2304u, 0, 0}, /* (Raldbthar's bridge: he swims over without it, and is on the wrong side on the way back) */
    {"DLC1LD", 142, 142, OSK_SIDE_LEAVE, 0x00078304u, 0, 0}, {"DLC1LD", 141, 148, OSK_SIDE_VISIT, 0x0200B62Eu, 500, 0}, {"DLC1LD", 141, 148, OSK_SIDE_TAKE, 0x0200B62Eu, 0, 0}, /* (Deep Folk Crossing: Katria's journal tells of it) */
    {"DLC1LD", 190, 190, OSK_SIDE_CAST, 0x0201644Bu, FIREBOLT, 1300}, {"DLC1LD", 190, 190, OSK_SIDE_CAST, 0x020164ABu, FIREBOLT, 1300}, /* (the forge's hall: two of the same over its door) */
    {"DLC1LD", 220, 221, OSK_SIDE_LOOT, 0x02014F11u, 0, 0}, {"DLC1LD", 221, 225, OSK_SIDE_CRAFT, 0x02014120u, 0x02005759u, 0}, /* (the shield, of what the chest holds) */
    {"DLC1VQFVBooks", 0, 30, OSK_SIDE_USE, 0x0200C847u, 0, 0}, {"DLC1VQFVBooks", 0, 30, OSK_SIDE_USE, 0x0200C855u, 0, 0}, {"DLC1VQFVBooks", 0, 30, OSK_SIDE_USE, 0x0200C845u, 0, 0},
    {"DLC1VQFVBooks", 0, 30, OSK_SIDE_USE, 0x0200C84Du, 0, 0}, {"DLC1VQFVBooks", 30, 30, OSK_SIDE_TALK, 0x0001C1B4u, 0, 0}, /* (picked up in the vale, then to Urag) */
    {"DLC1LD", 195, 196, OSK_SIDE_USE, 0x02015368u, 0, 0}, {"DLC1LD", 195, 196, OSK_SIDE_USE, 0x02015369u, 0, 0}, /* (the steam) */
    CHIME(0x0200784Bu, 1200), CHIME(0x0200784Fu, 1200), CHIME(0x02007844u, 500), CHIME(0x02007847u, 500), CHIME(0x0200784Au, 1200),
    /* Harkon's lesson: into the Vampire Lord, down on the ground for a while (side_bot.inc.h), and back */
    {"DLC1VampireTutorial", 30, 40, OSK_SIDE_SHOUT, 0, 0x0200283Bu, 0}, {"DLC1VampireTutorial", 30, 40, OSK_SIDE_WAIT, 0, 0, -120}, {"DLC1VampireTutorial", 50, 50, OSK_SIDE_SHOUT, 0, 0x0200CD5Cu, 0},
    /* The Ancestor Glade: the knife, the bark of a tree, seven swarms of moths that follow it, and the scrolls in the light */
    {"@2004346", 0, 0, OSK_SIDE_USE, 0x0200C179u, 0, -1}, /* Darkfall Cave: a lever under its floor that moves nothing */
    {"DLC1VQ06", 10, 19, OSK_SIDE_USE, 0x02010A2Cu, 0, 0}, {"DLC1VQ06", 20, 29, OSK_SIDE_USE, 0x02019329u, 0, 0},
    {"DLC1VQ06", 30, 49, OSK_SIDE_TRIGGER, 0x0200C64Du, 0, 0}, {"DLC1VQ06", 30, 49, OSK_SIDE_TRIGGER, 0x0200C63Cu, 0, 0}, {"DLC1VQ06", 30, 49, OSK_SIDE_TRIGGER, 0x0200C63Bu, 0, 0}, {"DLC1VQ06", 30, 49, OSK_SIDE_TRIGGER, 0x0200C63Au, 0, 0}, {"DLC1VQ06", 30, 49, OSK_SIDE_TRIGGER, 0x0200C63Du, 0, 0}, {"DLC1VQ06", 30, 49, OSK_SIDE_TRIGGER, 0x0200C64Au, 0, 0}, {"DLC1VQ06", 30, 49, OSK_SIDE_TRIGGER, 0x0200C640u, 0, 0}, {"DLC1VQ06", 30, 49, OSK_SIDE_TRIGGER, 0x0200C641u, 0, 0},
    {"DLC1VQ06", 50, 69, OSK_SIDE_VISIT, 0x02009051u, 60, 0}, {"DLC1VQ06", 50, 69, OSK_SIDE_WEAR, 0, 0x020118F9u, 0}, {"DLC1VQ06", 50, 69, OSK_SIDE_WAIT, 0, 0, -60},
    /* the court's errands: a murder in the streets, and the gift of blood for the one who is to have it */
    {"DLC1RV03", 1, 10, OSK_SIDE_VISIT, AL(2), 500, 0}, {"DLC1RV03", 1, 10, OSK_SIDE_WAIT, 0, 14, 0}, {"DLC1RV03", 1, 10, OSK_SIDE_KILL, CITIZEN, 0, 0}, {"DLC1RV03", 1, 10, OSK_SIDE_WAIT, 0, 0, -10},
    {"DLC1RV07", 10, 50, OSK_SIDE_WAIT, 0, 0, 25}, {"DLC1RV07", 10, 50, OSK_SIDE_VISIT, AL(1), 200, 0}, {"DLC1RV07", 10, 50, OSK_SIDE_SHOUT, AL(1), 0xC4DE2u, 0}, {"DLC1RV07", 10, 50, OSK_SIDE_USE, AL(1), 0x101, 0}, {"DLC1RV07", 10, 50, OSK_SIDE_WAIT, 0, 0, -20},
    {"DLC1RV06", 10, 70, OSK_SIDE_WAIT, 0, 0, 25}, {"DLC1RV06", 10, 70, OSK_SIDE_VISIT, AL(2), 200, 0}, {"DLC1RV06", 10, 70, OSK_SIDE_SHOUT, AL(2), 0xC4DE2u, 0}, {"DLC1RV06", 10, 70, OSK_SIDE_USE, AL(2), 0x101, 0}, {"DLC1RV06", 10, 70, OSK_SIDE_WAIT, 0, 0, -20},
    /* the Moth Priest, beaten: the vampires' charm makes him the court's thrall */
    {"DLC1VQ03Vampire", 67, 67, OSK_SIDE_VISIT, 0x02007B88u, 200, 0}, {"DLC1VQ03Vampire", 67, 67, OSK_SIDE_SHOUT, 0x02007B88u, 0xC4DE2u, 0}, {"DLC1VQ03Vampire", 68, 69, OSK_SIDE_USE, 0x02007B88u, 0x101, 0}, {"DLC1VQ03Vampire", 68, 69, OSK_SIDE_WAIT, 0, 0, 25}, {"DLC1VQ03Vampire", 68, 69, OSK_SIDE_VISIT, 0x02007B88u, 200, 0}, {"DLC1VQ03Vampire", 68, 69, OSK_SIDE_SHOUT, 0x02007B88u, 0xC4DE2u, 0}, /* (it holds him for half a minute, once a day) */
    /* Durnehviir is called to the fields by the western watchtower, three times: each time he teaches a word */
#define CALLS(st) {"DLC1VQDragon", st, st, OSK_SIDE_VISIT, 0x00109826u, 500, 0}, {"DLC1VQDragon", st, st, OSK_SIDE_SHOUT, 0, 0x020030D2u, 0}, {"DLC1VQDragon", st, st, OSK_SIDE_WAIT, 0, 0, -60}, {"DLC1VQDragon", st, st, OSK_SIDE_WAIT, 0, 0, 2}
    CALLS(35), CALLS(40), CALLS(50),
    /* Castle Volkihar's moondial: the three crests lie about the courtyard */
    {"DLC1VQ04", 20, 24, OSK_SIDE_TRIGGER, 0x0200D7EDu, 0, 0}, /* (Serana says what she sees first: with the dial opened before her, nothing leads on) */
    {"DLC1VQ04", 25, 30, OSK_SIDE_TAKE, 0x02011722u, 0, 0}, {"DLC1VQ04", 25, 30, OSK_SIDE_TAKE, 0x02011721u, 0, 0}, {"DLC1VQ04", 25, 30, OSK_SIDE_TAKE, 0x02011720u, 0, 0},
    {"DLC1VQ04", 25, 30, OSK_SIDE_USE, 0x020116CAu, 0, 0}, {"DLC1VQ04", 25, 30, OSK_SIDE_USE, 0x020116C9u, 0, 0}, {"DLC1VQ04", 25, 30, OSK_SIDE_USE, 0x020116CBu, 0, 0},
    {"DLC2TTR5", 100, 199, OSK_SIDE_USE, 0x74429u, 1, 0}, {"DLC2TTR5", 100, 199, OSK_SIDE_USE, 0x2C9A0u, 1, 0}, /* (a Briarheart warrior in the Reach, once he is dead: "Examine") */
    /* (Nchardak's workshop: a cube lets the water down, the one switch puts out the bridge, the other the stairs) */
    {"DLC2MQ04", 300, 319, OSK_SIDE_USE, 0x0401D4C2u, 0, 16}, {"DLC2MQ04", 400, 409, OSK_SIDE_USE, 0x0401793Au, 0, 16}, /* (a cube into the pedestal by each sealed door) */
    {"DLC2MQ04", 330, 349, OSK_SIDE_USE, 0x0401C7D3u, 0, 16}, {"DLC2MQ04", 350, 354, OSK_SIDE_USE, 0x0401D4C7u, 0, 16},
    {"DLC2MQ04", 355, 359, OSK_SIDE_USE, 0x0401C83Eu, 0, 16},
    /* (the aqueduct: the first and the third switch put out all three bridges, a cube beyond them lets the water down, another opens the door below) */
    {"DLC2MQ04", 410, 429, OSK_SIDE_USE, 0x0401D486u, 0, 16}, {"DLC2MQ04", 410, 429, OSK_SIDE_USE, 0x0401D485u, 0, 16},
    {"DLC2MQ04", 430, 439, OSK_SIDE_USE, 0x04017905u, 0, 16}, {"DLC2MQ04", 430, 439, OSK_SIDE_USE, 0x0401790Au, 0, 16},
    {"DLC2MQ03", 50, 50, OSK_SIDE_VISIT, 0x0402866Bu, 500, 0}, {"DLC2MQ03", 50, 50, OSK_SIDE_SHOUT, 0x0402866Bu, BEND_WILL, 0}, /* (the Wind Stone) */
    {"DLC2MQ03B", 5, 5, OSK_SIDE_VISIT, 0x04033658u, 500, 0}, {"DLC2MQ03B", 5, 5, OSK_SIDE_SHOUT, 0x04033658u, BEND_WILL, 0}, /* (Water) */
    {"DLC2MQ03B", 15, 15, OSK_SIDE_VISIT, 0x04028663u, 500, 0}, {"DLC2MQ03B", 15, 15, OSK_SIDE_SHOUT, 0x04028663u, BEND_WILL, 0}, /* (Earth) */
    {"DLC2MQ03B", 25, 25, OSK_SIDE_VISIT, 0x04033652u, 500, 0}, {"DLC2MQ03B", 25, 25, OSK_SIDE_SHOUT, 0x04033652u, BEND_WILL, 0}, /* (Beast) */
    {"DLC2MQ03B", 35, 35, OSK_SIDE_VISIT, 0x04033655u, 500, 0}, {"DLC2MQ03B", 35, 35, OSK_SIDE_SHOUT, 0x04033655u, BEND_WILL, 0}, /* (Sun) */
    /* (the Kagrumez Gauntlet: resonance gems, two of them the bandits', and the three patterns that call its fights, one after another) */
    {"DLC2KagrumezQST", 0, 249, OSK_SIDE_VISIT, 0x040374D0u, 300, 0}, {"DLC2KagrumezQST", 0, 249, OSK_SIDE_LOOT, AL(15), 0x0402145Au, 0},
    GEM(0x0402145Eu), GEM(0x04021488u), GEM_WAIT(14), GEM_FOE(0x04027507u), GEM_FOE(0x04027503u), GEM_FOE(0x04027501u),
    GEM_FOE(0x04027504u), GEM_FOE(0x04027505u), GEM_FOE(0x04027506u), GEM_WAIT(12),
    GEM(0x0402145Fu), GEM(0x04021461u), GEM(0x04021488u), GEM_WAIT(14), GEM_FOE(0x04027517u), GEM_FOE(0x04027516u), GEM_FOE(0x0402751Eu),
    GEM_FOE(0x0402751Du), GEM_FOE(0x04027519u), GEM_FOE(0x0402751Bu), GEM_FOE(0x0402751Au), GEM_WAIT(12),
    GEM(0x04021485u), GEM(0x04021460u), GEM(0x04021486u), GEM(0x04021488u), GEM_WAIT(14), GEM_FOE(0x04027525u), GEM_FOE(0x04027529u), GEM_FOE(0x04027528u),
    GEM_FOE(0x04027524u), GEM_FOE(0x0402751Fu), GEM_WAIT(12),
    /* (the Black Books where they lie: read there) */
    {"DLC2TGQuest", 0, 5, OSK_SIDE_TALK, 0x0401828Fu, 0, 0}, /* (Glover Mallory, the guild's man in Raven Rock) */
    SCRYE("DLC2BlackBook03Quest", 0x0403CF40u), SCRYE("DLC2BlackBook03Quest", 0x0403CF41u), SCRYE("DLC2BlackBook03Quest", 0x0403CF42u), SCRYE("DLC2BlackBook03Quest", 0x0403CF43u),
    TOME("DLC2BlackBook03Quest", 0x0402A36Eu), SCRYE("DLC2BlackBook03Quest", 0x04037256u), SCRYE("DLC2BlackBook03Quest", 0x04034B00u), SCRYE("DLC2BlackBook03Quest", 0x04017F8Au),
    SCRYE("DLC2BlackBook07Quest", 0x0403253Cu), SCRYE("DLC2BlackBook07Quest", 0x04029D11u), {"DLC2BlackBook07Quest", 10, 19, OSK_SIDE_WAIT, 0, 0, -8}, BENT("DLC2BlackBook07Quest", 0x0403250Eu), TOME("DLC2BlackBook07Quest", 0x040203D4u), SCRYE("DLC2BlackBook07Quest", 0x04032533u), SCRYE("DLC2BlackBook07Quest", 0x0403273Bu), SCRYE("DLC2BlackBook07Quest", 0x04032746u),
    TOME("DLC2BlackBook07Quest", 0x0402043Eu), SCRYE("DLC2BlackBook07Quest", 0x0403373Eu), SCRYE("DLC2BlackBook07Quest", 0x04029C15u), TOME("DLC2BlackBook07Quest", 0x04020414u), TOME("DLC2BlackBook07Quest", 0x0401E6D1u), TOME("DLC2BlackBook07Quest", 0x0402046Fu),
    SCRYE("DLC2BlackBook07Quest", 0x04032778u), TOME("DLC2BlackBook07Quest", 0x04020487u), TOME("DLC2BlackBook07Quest", 0x04020471u), BENT("DLC2BlackBook07Quest", 0x0403277Cu), BENT("DLC2BlackBook07Quest", 0x04032790u), SCRYE("DLC2BlackBook07Quest", 0x0403300Au), SCRYE("DLC2BlackBook07Quest", 0x04017F7Bu),
    {"@040142EE", 0, 0, OSK_SIDE_USE, 0x04027A6Eu, 0, -1}, {"@040142EE", 0, 0, OSK_SIDE_USE, 0x04027A70u, 0, -1}, /* two of the four handles by his gates: one turns all of them, one is a trap */
    {"DLC2dunKolbjornQST", 241, 241, OSK_SIDE_USE, 0x040182B5u, 0, 16}, {"DLC2dunKolbjornQST", 241, 241, OSK_SIDE_USE, 0x040182B4u, 0, 16}, {"DLC2dunKolbjornQST", 241, 241, OSK_SIDE_USE, 0x04027A6Fu, 0, 16}, {"DLC2dunKolbjornQST", 241, 241, OSK_SIDE_WAIT, 0, 0, -5}, {"DLC2dunKolbjornQST", 241, 241, OSK_SIDE_USE, 0x040289AFu, 0, 16},
    {"DLC2dunKolbjornQST", 241, 241, OSK_SIDE_TRIGGER, 0x04020D50u, 0, 0}, /* (the turning walls: the chain by the first opens the way to the chain of the one that bars the stairs; of the four bars before the three gates the second opens the first and shuts the last, the fourth opens that again) */
    {"DLC2MQ05", 10, 10, OSK_SIDE_WAIT, 0, 0, -30}, {"DLC2MQ05", 10, 10, OSK_SIDE_USE, 0x04030C8Bu, 0, 0}, {"DLC2MQ05", 10, 10, OSK_SIDE_WEAR, 0, 0x04016E2Cu, 0}, {"DLC2MQ05", 10, 10, OSK_SIDE_WAIT, 0, 0, -60}, /* (he takes "Epistolary Acumen" from its machine and reads it: that takes him into the book) */
    ACUMEN(OSK_SIDE_USE, 0x04037C61u), ACUMEN(OSK_SIDE_LEAVE, 0x04037D15u), ACUMEN(OSK_SIDE_USE, 0x04037CFAu), ACUMEN(OSK_SIDE_USE, 0x04037CE6u), ACUMEN(OSK_SIDE_LEAVE, 0x04037D18u),
    ACUMEN(OSK_SIDE_USE, 0x04037C0Bu), {"DLC2MQ05", 10, 289, OSK_SIDE_WAIT, 0, 0, -8}, {"DLC2MQ05", 10, 289, OSK_SIDE_VISIT, 0x04037C03u, 120, 80}, ACUMEN(OSK_SIDE_USE, 0x04037D47u), ACUMEN(OSK_SIDE_LEAVE, 0x040388DEu), ACUMEN(OSK_SIDE_USE, 0x040388C1u), ACUMEN(OSK_SIDE_USE, 0x0401EE14u),
    SCRYE("DLC2BlackBook04Quest", 0x04038974u), SCRYE("DLC2BlackBook04Quest", 0x040389B2u), SCRYE("DLC2BlackBook04Quest", 0x040389BDu), SCRYE("DLC2BlackBook04Quest", 0x040376BCu), SCRYE("DLC2BlackBook04Quest", 0x040389C5u),
    READS("DLC2BlackBook03Quest", 0x04016FE9u, 0x04016E2Du), READS("DLC2BlackBook04Quest", 0x0401EE1Au, 0x0401E99Cu), 
    {"DLC2BlackBook05Quest", 0, 0, OSK_SIDE_VISIT, 0x0403C7FAu, 300, 0}, READS("DLC2BlackBook05Quest", 0x0401EE1Cu, 0x0401E99Du), /* (White Ridge Barrow: its hatch wants a key, so by the front) */
    READS("DLC2BlackBook06Quest", 0x04017FF1u, 0x0401E99Eu), READS("DLC2BlackBook07Quest", 0x0401EE1Eu, 0x0401E99Fu),
    TORKILD(0x0402A60Du), TORKILD(0x0402A5F5u), TORKILD(0x0402A5DDu), TORKILD(0x0402A5D5u), TORKILD(0x04027E94u), {"DLC2WB01", 15, 15, OSK_SIDE_LOOT, AL(3), 0, 0},
    {"DLC2RR02", 40, 40, OSK_SIDE_VISIT, 0x04018287u, 110, 0}, /* (he must be within 200 of her to know her) */
    HEWS, HEWS, /* (Stalhrim closes the barrow's first hall: three pieces, two strokes each) */
    CULTISTS(0x0402A60Du), CULTISTS(0x0402A5F5u), CULTISTS(0x0402A5DDu), CULTISTS(0x0402A5D5u), CULTISTS(0x04027E94u),
    {"DLC2MQ02", 40, 40, OSK_SIDE_WEAR, 0, 0x04016E22u, 16}, {"DLC2MQ02", 40, 40, OSK_SIDE_WAIT, 0, 0, -15}, /* (he reads "Waking Dreams", which Miraak's temple keeps) */
    {"DLC2MQ06", 10, 10, OSK_SIDE_SHOUT, 0, BEND_WILL, 0}, /* (its last word is his: unlocked with a soul) */
    {"DLC2MQ06", 100, 100, OSK_SIDE_WEAR, 0, 0x04016E22u, 16}, {"DLC2MQ06", 100, 100, OSK_SIDE_WAIT, 0, 0, -15}, /* (reads "Waking Dreams") */
    /* (the word wall wakes Miraak's dragon: tamed as it flies about him, ridden once it stands) */
    {"DLC2MQ06", 240, 249, OSK_SIDE_VISIT, 0x040339B9u, 110, 16}, {"DLC2MQ06", 240, 249, OSK_SIDE_WAIT, 0, 0, -8}, {"DLC2MQ06", 250, 299, OSK_SIDE_SHOUT, 0x04019ACCu, BEND_WILL, 16}, {"DLC2MQ06", 300, 329, OSK_SIDE_USE, 0x04019ACCu, 0, 16},
    /* "Waking Dreams": each chapter's puzzle book opens the way to the next tome, the scryes unfold halls and gates; in the last one each book on its own pedestal (side_bot.inc.h answers their boxes) */
    APO(OSK_SIDE_USE, 0x040313AEu), APO(OSK_SIDE_LEAVE, 0x04031363u), APO(OSK_SIDE_USE, 0x040313C8u), APO(OSK_SIDE_USE, 0x04031333u), APO(OSK_SIDE_USE, 0x0403B021u), APO(OSK_SIDE_USE, 0x04033641u), APO(OSK_SIDE_LEAVE, 0x0403143Cu),
    {"DLC2MQ06", 200, 200, OSK_SIDE_VISIT, 0x0403B207u, 150, 16}, {"DLC2MQ06", 200, 200, OSK_SIDE_VISIT, 0x0403B208u, 150, 16}, {"DLC2MQ06", 200, 200, OSK_SIDE_WAIT, 0, 0, -20}, /* (into both side halls: then the great one swings round to the book) */
    APO(OSK_SIDE_USE, 0x0403B0FCu), APO(OSK_SIDE_USE, 0x0403B32Au), APO(OSK_SIDE_USE, 0x0403B330u), APO(OSK_SIDE_USE, 0x0403B36Au), APO(OSK_SIDE_LEAVE, 0x040335FEu),
    APO(OSK_SIDE_USE, 0x0403A355u), APO(OSK_SIDE_USE, 0x0403A356u), APO(OSK_SIDE_USE, 0x0403A357u), APO(OSK_SIDE_USE, 0x0403A358u), APO(OSK_SIDE_LEAVE, 0x040313CEu),
    {"DLC2MQ01", 0, 0, OSK_SIDE_VISIT, 0x1BDF3u, 300, 0}, {"DLC2MQ01", 0, 0, OSK_SIDE_VISIT, 0x1C390u, 300, 0}, /* (they wait in any town: Riverwood) */
    {"@16EA1", 0, 0, OSK_SIDE_USE, 0x24D03u, 0, 0}, {"@16EA1", 0, 0, OSK_SIDE_USE, 0x5707Cu, 0, 0}, {"@16EA1", 0, 0, OSK_SIDE_USE, 0x5707Au, 0, 0}, /* Bloodlet Throne: into the arena, on, and out of it */
    {"@151F3", 0, 0, OSK_SIDE_USE, 0x5EBE3u, 0, 0}, {"@151F3", 0, 0, OSK_SIDE_USE, 0x5EBE4u, 0, 0}, /* Soljund's Sinkhole: a lever on either wall for the one gate */
    /* Folgunthur: the claw in the keyhole for the bridge, then the two levers of four that leave all four gates open */
    {"@2E521", 0, 0, OSK_SIDE_USE, 0x10C5F0u, 0, 2}, /* Nocturnal's portal, the way out of the Twilight Sepulcher when all is done */
    {"@15280", 0, 0, OSK_SIDE_USE, 0x10F60Eu, 0, 3}, {"@15280", 0, 0, OSK_SIDE_WAIT, 0xAB687u, 0, -3}, {"@15280", 0, 0, OSK_SIDE_USE, 0x10F60Eu, 0, 3}, {"@15280", 0, 0, OSK_SIDE_WAIT, 0xAB687u, 0, -3}, 
    {"@15280", 0, 0, OSK_SIDE_USE, 0x10F60Eu, 0, 3}, {"@15280", 0, 0, OSK_SIDE_WAIT, 0xAB687u, 0, -3}, {"@15280", 0, 0, OSK_SIDE_USE, 0x10F60Eu, 0, 3}, {"@15280", 0, 0, OSK_SIDE_WAIT, 0xAB687u, 0, -3}, /* (out of the flooded shaft: its trap door lifts him) */
    {"@15280", 0, 0, OSK_SIDE_USE, 0xE6CD3u, 0, 4}, {"@15280", 0, 0, OSK_SIDE_USE, 0x85657u, 0, 4}, {"@15280", 0, 0, OSK_SIDE_USE, 0x85659u, 0, 4},
    {"dunYngolBarrowQST", 0, 0, OSK_SIDE_LEAVE, 0x15E1Du, 0, 0}, {"dunYngolBarrowQST", 0, 0, OSK_SIDE_TAKE, 0xB634Du, 0, 0}, {"dunYngolBarrowQST", 50, 50, OSK_SIDE_TRIGGER, 0x43510u, 0, 0}, /* in by the front: the other door is behind the gate that opens when the helmet is taken; and the claw of the next */
    {"@15280", 0, 0, OSK_SIDE_USE, 0x85658u, 0, -1}, {"@15280", 0, 0, OSK_SIDE_USE, 0xADBA3u, 0, -1},
    {"@15226", 0, 0, OSK_SIDE_TAKE, 0xED444u, 0, 0}, /* Reachwater Rock: the claw of its doors lies before the first */
    {"@AB531", 0, 0, OSK_SIDE_USE, 0xAB7BDu, 0, 4}, /* Folgunthur: the ivory claw lowers the spears before the stair */
    /* Raldbthar: what jams its four cogs is taken out of each, then the button brings the bridge up */
    {"@78124", 0, 0, OSK_SIDE_USE, 0xF2329u, 0, 4}, {"@78124", 0, 0, OSK_SIDE_USE, 0xF2327u, 0, 4}, {"@78124", 0, 0, OSK_SIDE_USE, 0xF2325u, 0, 4}, {"@78124", 0, 0, OSK_SIDE_USE, 0xF2317u, 0, 4}, {"@78124", 0, 0, OSK_SIDE_USE, 0xF2304u, 0, 4},
    /* Geirmund's Hall: a lever for either bridge, and between them one that sends the spears */
    {"@A5A71", 0, 0, OSK_SIDE_USE, 0xA5DD9u, 0, 4}, {"@A5A71", 0, 0, OSK_SIDE_USE, 0xE7387u, 0, 4}, {"@A5A71", 0, 0, OSK_SIDE_USE, 0xA5DD8u, 0, -1},
    /* Lost Echo Cave: a glowing mushroom (they grow by the entrance) burnt in the urn opens the wall */
    {"@15253", 0, 0, OSK_SIDE_TAKE, 0x8F748u, 0, 4 | 32}, {"@15253", 0, 0, OSK_SIDE_USE, 0x8F722u, 0, 4 | 32},
    /* High Gate Ruins: eagle, whale, fox, snake, and the shaft down opens */
    {"@15262", 0, 0, OSK_SIDE_USE, 0x50F7Bu, 0, 4 | 32}, {"@15262", 0, 0, OSK_SIDE_USE, 0x41C97u, 0, 4 | 32}, {"@15262", 0, 0, OSK_SIDE_USE, 0x50F72u, 0, 4 | 32}, {"@15262", 0, 0, OSK_SIDE_USE, 0x41C95u, 0, 4 | 32},
    /* and below: each lever turns the wall before the next one, the last raises the gate */
    {"@2F83E", 0, 0, OSK_SIDE_USE, 0x72DB3u, 0, 4 | 32}, {"@2F83E", 0, 0, OSK_SIDE_USE, 0x72DB9u, 0, 4 | 32}, {"@2F83E", 0, 0, OSK_SIDE_USE, 0x72DBEu, 0, 4 | 32},
    {"@152C1", 0, 0, OSK_SIDE_USE, 0x18025u, 0, -1}, {"@152C1", 0, 0, OSK_SIDE_USE, 0x18026u, 0, -1}, /* Angarvunde: a second pull lets the gate down again (the one before the gate pulls them) */
    {"@336FB", 0, 0, OSK_SIDE_TAKE, 0xE390Au, 0, 0}, {"@336FB", 0, 0, OSK_SIDE_USE, 0x8CDF7u, 0, 0}, /* Valthume: the claw lies before its door */
    {"@22F52", 0, 0, OSK_SIDE_TAKE, 0x7C25Fu, 0, 0}, /* Forelhost: the gate opens when the claw is taken off its pedestal */
    {"@ABD31", 0, 0, OSK_SIDE_USE, 0xD01E3u, 0, 0}, /* Frostmere Crypt: the lever of the bridge and the gate below it */
    {"@15229", 0, 0, OSK_SIDE_USE, 0xAA6D4u, 0, 4 | 32}, {"@15229", 0, 0, OSK_SIDE_USE, 0xAA6D3u, 0, -1}, /* Rannveig's Fast: the lever of the portcullis, a floor up */
    {"@151FA", 0, 0, OSK_SIDE_TRIGGER, 0x26460u, 0, 0}, /* Serpent's Bluff: the plate before the little gate lifts it */
    {"@15258", 0, 0, OSK_SIDE_TRIGGER, 0xC7C8Fu, 0, 0}, /* Ilinalta's Deep: the rubble he goes back up on falls only once he has been at the far end */
    /* Powers of the Elements: on each pedestal it is lit by its element, and the last book is read */
    {"MGRitual01", 10, 10, OSK_SIDE_USE, AL(1), 0, 0}, {"MGRitual01", 10, 10, OSK_SIDE_CAST, AL(1), FLAMES, 0}, {"MGRitual01", 10, 10, OSK_SIDE_USE, AL(1), 0, 0},
    {"MGRitual01", 10, 10, OSK_SIDE_USE, AL(6), 0, 0}, {"MGRitual01", 10, 10, OSK_SIDE_CAST, AL(6), FROSTBITE, 0}, {"MGRitual01", 10, 10, OSK_SIDE_USE, AL(6), 0, 0},
    {"MGRitual01", 10, 10, OSK_SIDE_USE, AL(11), 0, 0}, {"MGRitual01", 10, 10, OSK_SIDE_CAST, AL(11), SPARKS, 0}, {"MGRitual01", 10, 10, OSK_SIDE_USE, AL(11), 0, 0},
    {"SolitudeFreeform02", 10, 10, OSK_SIDE_WEAR, 0, 0xE9EB5u, 0}, {"SolitudeFreeform02", 10, 10, OSK_SIDE_TALK, 0x198C1u, 0, 0}, /* (Taarie's dress before the Jarl) */
    {"MGRitual01", 10, 10, OSK_SIDE_WEAR, 0, 0xF37D0u, 0},
    /* the Master Illusion texts are there to be seen under the Vision of the Tenth Eye only */
    {"CWFinale", 10, 10, OSK_SIDE_BREAK, 0xC52D5u, 0, 0}, {"CWFinale", 10, 10, OSK_SIDE_BREAK, 0xC2B83u, 0, 0}, {"CWFinale", 10, 10, OSK_SIDE_BREAK, 0xC2B7Cu, 0, 0}, /* (Windhelm: the arch before the palace is full of rubble; the barricades of the way round, in the west) */
    {"CWSiegeObj", 1, 1, OSK_SIDE_TALK, 0x1B133u, 0x28E70u, 0}, {"CWSiegeObj", 1, 1, OSK_SIDE_TALK, 0x198BBu, 0x28E70u, 0}, /* (the last city: the general at the camp has the order, and nothing in the journal says so) */
    {"CWFortSiegeFort", 0, 0, OSK_SIDE_TALK, AL(184), 0, 0}, /* (he goes to the fort with an order, or nobody fights there) */
    {"MGRitual02", 10, 10, OSK_SIDE_VISIT, AL(1), 260, 0}, {"MGRitual02", 10, 10, OSK_SIDE_CAST, 0, 0xB323Eu, 0}, {"MGRitual02", 10, 10, OSK_SIDE_TAKE, AL(1), 0, 0},
    {"MGRitual02", 10, 10, OSK_SIDE_VISIT, AL(2), 260, 0}, {"MGRitual02", 10, 10, OSK_SIDE_CAST, 0, 0xB323Eu, 0}, {"MGRitual02", 10, 10, OSK_SIDE_TAKE, AL(2), 0, 0},
    {"MGRitual02", 10, 10, OSK_SIDE_VISIT, AL(3), 260, 0}, {"MGRitual02", 10, 10, OSK_SIDE_CAST, 0, 0xB323Eu, 0}, {"MGRitual02", 10, 10, OSK_SIDE_TAKE, AL(3), 0, 0},
    {"MGRitual02", 10, 10, OSK_SIDE_VISIT, AL(4), 260, 0}, {"MGRitual02", 10, 10, OSK_SIDE_CAST, 0, 0xB323Eu, 0}, {"MGRitual02", 10, 10, OSK_SIDE_TAKE, AL(4), 0, 0},
    /* Faralda's test: the spell she names, before the gate's stone or at her; an atronach is called up there */
    {"Favor254", 10, 14, OSK_SIDE_TALK, 0x1B134u, 0xA7B12u, 0}, /* (Hjerim, from Jorleif) */
    {"dunAngarvundeQST", 40, 49, OSK_SIDE_TALK, 0x3B5B8u, 1, 0}, /* (Medresi has the key to the doors) */
    {"dunAngarvundeQST", 50, 50, OSK_SIDE_USE, 0x2D631u, 0, 2}, {"dunAngarvundeQST", 50, 50, OSK_SIDE_USE, 0x2D52Au, 0, 2},
    {"dunAngarvundeQST", 65, 65, OSK_SIDE_USE, 0x2CC27u, 0, 2}, {"dunAngarvundeQST", 65, 65, OSK_SIDE_USE, 0x2D52Du, 0, 2}, /* (the other wing: in by its door, out above by the second lever) */
    {"CR13", 0, 1, OSK_SIDE_TALK, 0x1A693u, 1, 0}, {"CR13", 0, 1, OSK_SIDE_TALK, 0x1A695u, 1, 0}, /* (a word with the twins first, then to the flame: it is offered anew each time he comes to Whiterun) */
    {"dunAnsilvundQST", 95, 95, OSK_SIDE_LOOT, 0x2335Au, 0x3E4F2u, 0}, /* (her key, before he goes up again) */
    {"CR11", 0, 1, OSK_SIDE_TALK, 0x1A697u, 1, 0}, {"CR11", 0, 1, OSK_SIDE_WAIT, 0, 0, 12}, /* (Aela, once she has done mourning) */
    {"C04", 10, 19, OSK_SIDE_USE, 0xAA033u, 0, 0}, {"C04", 10, 19, OSK_SIDE_TALK, 0x1A68Fu, 0, 0}, /* ("have a seat") */
    {"C04", 20, 29, OSK_SIDE_KILL, 0x40470u, 0, 0}, {"C04", 20, 29, OSK_SIDE_LOOT, 0x40470u, 0x2996Fu, 0}, /* (her head comes into her pocket as she dies) */
    {"dunFrostflowAbyssQST", 95, 95, OSK_SIDE_LEAVE, 0x471A8u, 0, 0}, /* (up through the lighthouse) */
    {"MS05", 75, 99, OSK_SIDE_TAKE, 0x5D40Au, 0, 0}, {"MS05", 75, 99, OSK_SIDE_USE, 0x18312u, 0, 0}, {"MS05", 75, 99, OSK_SIDE_USE, 0x18318u, 0, 0}, {"MS05", 75, 99, OSK_SIDE_USE, 0x1978Cu, 0, 0},
    {"MS05", 75, 99, OSK_SIDE_TRIGGER, 0x16E90u, 0, 0}, {"MS05", 75, 99, OSK_SIDE_USE, 0x578A3u, 0, 0}, {"MS05", 75, 99, OSK_SIDE_TAKE, 0xAE325u, 0, 0}, /* (the ruby claw on its pedestal: the gates behind it open, and it is the key of the door further on) */
    /* the sleepers waking in the library (five of them count) and in the laboratory (seven) */
    {"DA16", 50, 50, OSK_SIDE_KILL, 0x9E139u, 0, 0},
    {"DA16", 50, 50, OSK_SIDE_KILL, 0x9E13Cu, 0, 0},
    {"DA16", 50, 50, OSK_SIDE_KILL, 0x9E14Cu, 0, 0},
    {"DA16", 50, 50, OSK_SIDE_KILL, 0x9E14Du, 0, 0},
    {"DA16", 50, 50, OSK_SIDE_KILL, 0x9E14Fu, 0, 0},
    {"DA16", 90, 90, OSK_SIDE_KILL, 0x9E153u, 0, 0},
    {"DA16", 90, 90, OSK_SIDE_KILL, 0x9E155u, 0, 0},
    {"DA16", 90, 90, OSK_SIDE_KILL, 0x9E151u, 0, 0},
    {"DA16", 90, 90, OSK_SIDE_KILL, 0x9E148u, 0, 0},
    {"DA16", 90, 90, OSK_SIDE_KILL, 0x9E145u, 0, 0},
    {"DA16", 90, 90, OSK_SIDE_KILL, 0x9E141u, 0, 0},
    {"DA16", 90, 90, OSK_SIDE_KILL, 0x9E143u, 0, 0},
    {"MS12", 10, 10, OSK_SIDE_USE, 0xC4F2Du, 0, 4}, {"MS12", 10, 10, OSK_SIDE_TAKE, 0x2C25Bu, 0, 0}, /* (Nurelion's mixture into the basin: the wall opens) */
    {"dunGauldursonQST", 33, 33, OSK_SIDE_KILL, 0xAB700u, 0, 0}, {"dunGauldursonQST", 33, 33, OSK_SIDE_LOOT, 0xAB700u, 0x2D74Fu, 0}, /* Mikrul */
    {"dunGauldursonQST", 33, 33, OSK_SIDE_KILL, 0xA5E68u, 0, 0}, {"dunGauldursonQST", 33, 33, OSK_SIDE_LOOT, 0xA5E68u, 0x2D753u, 0}, /* (with Saarthal's piece first, the last step on is Reachwater's door already) */
    /* (a fragment laid on its pedestal can be taken off again; the brothers fight one after the other) */
    {"dunGauldursonQST", 100, 104, OSK_SIDE_USE, 0xECEC0u, 0, -1}, {"dunGauldursonQST", 100, 104, OSK_SIDE_USE, 0xECEC1u, 0, -1},
    {"dunGauldursonQST", 100, 104, OSK_SIDE_USE, 0xECEBFu, 0, -1}, {"dunGauldursonQST", 100, 104, OSK_SIDE_USE, 0xECEC3u, 0, 4},
    {"dunGauldursonQST", 100, 104, OSK_SIDE_USE, 0xECEC4u, 0, 4}, {"dunGauldursonQST", 100, 104, OSK_SIDE_USE, 0xECEC5u, 0, 4},
    {"dunGauldursonQST", 111, 118, OSK_SIDE_KILL, 0xECECCu, 0, 0}, {"dunGauldursonQST", 121, 128, OSK_SIDE_KILL, 0xECECDu, 0, 0},
    {"dunGauldursonQST", 131, 138, OSK_SIDE_KILL, 0xECECEu, 0, 0},
    {"DA16", 140, 140, OSK_SIDE_WEAR, 0, 0x5F6DFu, 0}, /* (he drinks it, and dreams) */
    {"DA16", 148, 149, OSK_SIDE_TAKE, 0xC4DAEu, 0, 0}, /* (the barrier's gem, up on the gallery he stands on) */
    {"DB05", 10, 10, OSK_SIDE_KILL, 0x198B6u, 0, 0}, /* (she speaks from the balcony) */
    /* Mercer's back door: a shot at what holds the ramp up, and up the ramp */
    {"TG08B", 30, 33, OSK_SIDE_USE, 0xFDCD7u, 0, 3}, {"TG08B", 30, 33, OSK_SIDE_USE, 0xFDCDAu, 0, 2}, /* (one and the other within half a minute) */
    {"TG09", 30, 39, OSK_SIDE_VISIT, 0x3B978u, 100, 0}, /* the end of the Pilgrim's Path: straight on, down into the pool */
    {"DB02", 0, 0, OSK_SIDE_WAIT, 0, 0, 8}, {"DB02", 0, 0, OSK_SIDE_WAIT, 0, 0, 24}, /* (Astrid fetches him out of his bed) */
    {"VC01", 0, 0, OSK_SIDE_WAIT, 0, 0, 24}, {"VC01", 0, 0, OSK_SIDE_WAIT, 0, 0, 24}, {"VC01", 0, 0, OSK_SIDE_WAIT, 0, 0, 24}, {"VC01", 0, 0, OSK_SIDE_WAIT, 0, 0, 10},
    {"VC01", 0, 0, OSK_SIDE_TALK, 0x1AA62, 0x5C9FA} /* the innkeeper of Morthal has heard of Falion */, /* (the illness takes three days) */
    {"MG01", 0, 9, OSK_SIDE_TALK, 0x1C1A5u, 0, 0}, /* Faralda at the bridge: the others stand behind the gate she opens */
    {"MQ201", 110, 110, OSK_SIDE_TALK, 0x33F46u, 0x39CEAu, 0}, {"MQ201", 110, 110, OSK_SIDE_TALK, AL(111), 0x368D4u, 0}, {"MQ201", 110, 110, OSK_SIDE_TALK, AL(111), 1, 0}, {"MQ201", 111, 149, OSK_SIDE_TALK, 0x33F46u, 1, 0}, /* the Embassy's party: a drink from Malborn for the guest who will make a scene */
    {"TGCrown", 20, 20, OSK_SIDE_TALK, 0x198C2u, 0xA8519u, 0}, {"TGCrown", 20, 20, OSK_SIDE_TALK, 0x198C2u, 0xA8518u, 0}, /* Proudspire Manor, with a stone in its bedroom */
    /* what Delvin likes to have, seven places of the Guild's jobs: he takes them all, then to him */
    {"TGLarceny", 0, 199, OSK_SIDE_TAKE, 0x1995Au, 0, 0}, {"TGLarceny", 0, 199, OSK_SIDE_TAKE, 0x5CBE4u, 0, 0}, {"TGLarceny", 0, 199, OSK_SIDE_TAKE, 0x233E5u, 0, 0},
    {"TGLarceny", 0, 199, OSK_SIDE_TAKE, 0xD32E2u, 0, 0}, {"TGLarceny", 0, 199, OSK_SIDE_TAKE, 0x1E3D5u, 0, 0}, {"TGLarceny", 0, 199, OSK_SIDE_USE, 0x9E57Au, 0, 1}, {"TGLarceny", 0, 199, OSK_SIDE_LEAVE, 0x27EEDu, 0, 1}, {"TGLarceny", 0, 199, OSK_SIDE_TAKE, 0x19956u, 0, 0},
    {"TG07", 40, 45, OSK_SIDE_TALK, AL(10), 0, 0}, {"TG07", 40, 45, OSK_SIDE_CAST, 0x75924u, 0x12FD0u, 0}, {"TG07", 40, 45, OSK_SIDE_USE, 0x27EEDu, 0, 0},
    {"T03", 70, 70, OSK_SIDE_TALK, 0x1A69Fu, 0, 0},
    {"MS06", 150, 150, OSK_SIDE_LEAVE, 0x9AF54u, 0, 0}, /* (by the back door: the walls that turn have their levers on the other side) */
    {"FreeformMarkarthO", 10, 10, OSK_SIDE_TRIGGER, 0x8DB70u, 0, 0}, /* (Nimhe hangs over her nest until he walks into it) */
    {"MG07", 20, 40, OSK_SIDE_CAST, 0xF4973u, 0x12FCDu, -1}, {"MG07", 20, 40, OSK_SIDE_CAST, 0xF4986u, FROSTBITE, -1}, /* (Labyrinthian: a door under ice, a door in flames) */
    {"MG01", 20, 20, OSK_SIDE_CAST, AL(6), 0x43323u, 0}, {"MG01", 21, 21, OSK_SIDE_CAST, 0x37A60u, 0x204C3u, 0},
    {"MG01", 22, 22, OSK_SIDE_CAST, AL(6), 0x12FD0u, 0}, {"MG01", 23, 23, OSK_SIDE_CAST, AL(6), 0x4DEEAu, 0}, {"MG01", 24, 24, OSK_SIDE_CAST, AL(11), 0x4D3F2u, 0},
    /* Meridia's light: from pedestal to pedestal through Kilkreath's three halls, then the necromancer and the sword */
    {"DA09", 300, 300, OSK_SIDE_USE, 0xC4DE6u, 0, 0},
    {"DA09", 300, 300, OSK_SIDE_USE, 0xC5813u, 0, 0},
    {"DA09", 300, 300, OSK_SIDE_USE, 0xC5820u, 0, 0},
    {"DA09", 300, 300, OSK_SIDE_USE, 0xC5831u, 0, 0}, {"DA09", 300, 300, OSK_SIDE_USE, 0xC5831u, 0, 0}, /* (the first try may go by on the way there) */
    {"DA09", 300, 300, OSK_SIDE_USE, 0xC5834u, 0, 0},
    {"DA09", 300, 300, OSK_SIDE_USE, 0xC583Bu, 0, 0},
    {"DA09", 300, 300, OSK_SIDE_USE, 0xC583Du, 0, 0},
    {"DA09", 300, 400, OSK_SIDE_KILL, 0x29D87u, 0, 0}, {"DA09", 400, 450, OSK_SIDE_USE, 0x7F829u, 0, 0},
    /* the law: caught with a hand in a guard's pocket, off to jail, and out of it again without leave */
    {"JailQuest", 0, 0, OSK_SIDE_ARREST, 0x590E0u, 0, 0}, {"JailQuest", 0, 0, OSK_SIDE_LOOT, 0x267E8u, 0, 0},
    {"DialogueCidhnaMine", 0, 0, OSK_SIDE_ARREST, 0x4733Fu, 0, 0},
    {"TG00ArrestMonitor", 0, 0, OSK_SIDE_ARREST, 0x10DE21u, 0, 0},
    /* Farkas' job is with a prisoner of Cidhna Mine, whom nobody reaches but as a prisoner himself (steps()) */
    {"CR04", 10, 10, OSK_SIDE_ARREST, 0x4733Fu, 0, 0}, {"CR04", 10, 10, OSK_SIDE_TALK, AL(2), 0, 0},
    /* Arngeir hears the whisper of a Word */
    {"FreeformHighHrothgarA", 0, 0, OSK_SIDE_TALK, 0x886B3u, 0xE76D8u, 0}, {"FreeformHighHrothgarA", 0, 0, OSK_SIDE_TALK, 0x886B3u, 0xE76D7u, 0},
    /* the Blades: three recruits for Delphine, a dragon with Esbern, its scale and bone */
    {"FreeformSkyhavenTempleA", 0, 0, OSK_SIDE_TALK, DELPHINE, 0xE38BFu, 0}, {"FreeformSkyhavenTempleA", 0, 0, OSK_SIDE_TALK, DELPHINE, 0xE38BEu, 0},
    {"FreeformSkyhavenTempleA", 10, 10, OSK_SIDE_TALK, LYDIA, HIRE, 0}, {"FreeformSkyhavenTempleA", 10, 10, OSK_SIDE_TALK, DELPHINE, 0xE38BCu, 0}, {"FreeformSkyhavenTempleA", 10, 10, OSK_SIDE_WAIT, 0, 0, -40},
    {"FreeformSkyhavenTempleA", 20, 20, OSK_SIDE_TALK, 0xE1BA9u, 0xBCC84u, 0}, {"FreeformSkyhavenTempleA", 20, 20, OSK_SIDE_TALK, DELPHINE, 0xE38BCu, 0}, {"FreeformSkyhavenTempleA", 20, 20, OSK_SIDE_WAIT, 0, 0, -40},
    {"FreeformSkyhavenTempleA", 30, 30, OSK_SIDE_TALK, 0xB9986u, 0xBCC84u, 0}, {"FreeformSkyhavenTempleA", 30, 30, OSK_SIDE_TALK, DELPHINE, 0xE38BCu, 0}, {"FreeformSkyhavenTempleA", 30, 30, OSK_SIDE_WAIT, 0, 0, -40},
    {"FreeformSkyhavenTempleA", 40, 40, OSK_SIDE_TALK, ESBERN, 0xE67DEu, 0},
    {"FreeformSkyHavenTempleB", 0, 5, OSK_SIDE_TALK, ESBERN, 0xE67DDu, 0}, {"FreeformSkyHavenTempleB", 20, 25, OSK_SIDE_LOOT, AL(24), 0, 0}, {"FreeformSkyHavenTempleB", 20, 25, OSK_SIDE_TALK, ESBERN, 0, 0},
    {"FreeformSkyHavenTempleD", 0, 10, OSK_SIDE_TALK, ESBERN, 1, 0}, {"FreeformSkyHavenTempleD", 10, 10, OSK_SIDE_TALK, ESBERN, 0xE6DBDu, 0},
    /* what towns make of him: an atronach among people, a shout, a wizard's name, dwarven goods */
    {"WICastMagic02", 0, 0, OSK_SIDE_VISIT, 0x1A67Cu, 500, 0}, {"WICastMagic02", 0, 0, OSK_SIDE_CAST, 0, 0x204C3u, 0}, {"WICastMagic02", 0, 0, OSK_SIDE_CAST, 0, 0x204C3u, 0}, {"WICastMagic02", 0, 0, OSK_SIDE_CAST, 0, 0x204C3u, 0}, {"WICastMagic02", 0, 0, OSK_SIDE_CAST, 0, 0x204C3u, 0},
    {"WICastMagic03", 0, 0, OSK_SIDE_VISIT, 0x1A67Cu, 500, 0}, {"WICastMagic03", 0, 0, OSK_SIDE_SHOUT, 0, FORCE, 0}, {"WICastMagic03", 0, 0, OSK_SIDE_SHOUT, 0, FORCE, 0}, {"WICastMagic03", 0, 0, OSK_SIDE_SHOUT, 0, FORCE, 0},
    {"WICastMagic04", 0, 0, OSK_SIDE_VISIT, 0x1A67Cu, 500, 0}, {"WICastMagic04", 0, 0, OSK_SIDE_SHOUT, 0, FORCE, 0}, {"WICastMagic04", 0, 0, OSK_SIDE_WAIT, 0, 0, 24},
    {"WICastMagic04", 0, 0, OSK_SIDE_VISIT, 0x1B38Du, 1500, 0}, {"WICastMagic04", 0, 0, OSK_SIDE_WEAR, 0, 0x23EE5u, 0},
    /* a wizard's duel, a student's wards (Restoration), who hires a brawler, who thanks a killer; two games with children, in the daytime */
#define TOWNS(q) {q, 0, 0, OSK_SIDE_VISIT, 0x13482u, 900, 0}, {q, 0, 0, OSK_SIDE_VISIT, 0x1A67Cu, 900, 0}, {q, 0, 0, OSK_SIDE_WAIT, 0, 0, 24}, {q, 0, 0, OSK_SIDE_VISIT, 0x1B38Du, 1500, 0}, \
        {q, 0, 0, OSK_SIDE_VISIT, 0x198C0u, 900, 0}, {q, 0, 0, OSK_SIDE_WAIT, 0, 0, 24}
    TOWNS("DLC2EbonyWarriorQuest"),
    TOWNS("WIChangeLocation03"), {"WIChangeLocation03", 100, 199, OSK_SIDE_KILL, AL(4), 0, 0},
    TOWNS("WIChangeLocation04"), {"WIChangeLocation04", 100, 199, OSK_SIDE_CAST, 0, 0x211F0u, 0}, {"WIChangeLocation04", 100, 199, OSK_SIDE_CAST, 0, 0x211F0u, 0}, {"WIChangeLocation04", 100, 199, OSK_SIDE_CAST, 0, 0x211F0u, 0}, {"WIChangeLocation04", 100, 199, OSK_SIDE_CAST, 0, 0x211F0u, 0},
    {"WIAssault02", 0, 0, OSK_SIDE_VISIT, 0x19A2Fu, 700, 0}, {"WIAssault02", 0, 0, OSK_SIDE_KILL, 0x19A2Fu, 1, 0}, {"WIAssault02", 0, 0, OSK_SIDE_WAIT, 0, 0, 24},
    {"WIAssault02", 0, 0, OSK_SIDE_VISIT, 0x1A67Cu, 900, 0}, {"WIAssault02", 0, 0, OSK_SIDE_WAIT, 0, 0, 24}, {"WIAssault02", 0, 0, OSK_SIDE_VISIT, 0x1B38Du, 1500, 0},
    {"WIAssault02", 0, 0, OSK_SIDE_DROP, 0, 0x39FC3u, 0}, /* (the letter is heeded when it is picked up, not when it is read) */
    {"WIAssault02", 10, 10, OSK_SIDE_TALK, AL(4), 0, 0}, {"WIAssault02", 20, 25, OSK_SIDE_KILL, AL(5), 1, 0}, {"WIAssault02", 30, 30, OSK_SIDE_TALK, AL(4), 0, 0},
    {"WIKill04", 0, 0, OSK_SIDE_KILL, 0x19A1Eu, 0, 0}, {"WIKill04", 0, 0, OSK_SIDE_WAIT, 0, 0, 24}, {"WIKill04", 0, 0, OSK_SIDE_VISIT, 0x1A67Cu, 900, 0},
    {"WIKill04", 0, 0, OSK_SIDE_WAIT, 0, 0, 24}, {"WIKill04", 0, 0, OSK_SIDE_VISIT, 0x1B38Du, 1500, 0},
/* what comes over a Hearthfire house while he was days away: from Riverwood back to its drafting table, until it has come */
#define HOME(q, table) {q, 0, 0, OSK_SIDE_VISIT, 0x13482u, 900, 0}, {q, 0, 0, OSK_SIDE_WAIT, 0, 0, 560}, {q, 0, 0, OSK_SIDE_VISIT, 0x1A67Cu, 900, 0}, {q, 0, 0, OSK_SIDE_VISIT, table, 300, 0}
    /* (the wolves come for the chickens, the giant for the cow: bought by the steward) */
    {"BYOHHouseWolfAttack", 0, 0, OSK_SIDE_TALK, LYDIA, 0x03007A6Eu, 0}, {"BYOHHouseGiantAttack", 0, 0, OSK_SIDE_TALK, LYDIA, 0x03002FE6u, 0},
    HOME("BYOHHouseWolfAttack", 0x03003063u), HOME("BYOHHouseGiantAttack", 0x03003063u), HOME("BYOHHouseSkeeverInfestation", 0x03003063u),
    HOME("BYOHHouseBanditAttack", 0x03003063u), HOME("BYOHHouseBanditAttack2", 0x03003063u), {"BYOHHouseStewardOffer", 0, 0, OSK_SIDE_TALK, LYDIA, HIRE, 0}, HOME("BYOHHouseStewardOffer", 0x03003063u),
    {"BYOHHouseBanditAttack", 20, 199, OSK_SIDE_VISIT, 0x13482u, 900, 0}, {"BYOHHouseWolfAttack", 10, 199, OSK_SIDE_VISIT, 0x13482u, 900, 0}, {"BYOHHouseGiantAttack", 10, 199, OSK_SIDE_VISIT, 0x13482u, 900, 0}, /* (over once he has left) */
#define PLAY(q, topic) {q, 0, 0, OSK_SIDE_WAIT, 0, 9, 0}, {q, 0, 0, OSK_SIDE_VISIT, 0x13482u, 900, 0}, {q, 0, 0, OSK_SIDE_TALK, KID(0), topic, 0}, \
        {q, 0, 0, OSK_SIDE_VISIT, 0x1A67Cu, 900, 0}, {q, 0, 0, OSK_SIDE_TALK, KID(0), topic, 0}
    PLAY("WIGamesTag", 0x4BB57u), PLAY("WIGamesHideAndSeek", 0x4BB56u),
    {"WIAddItem07", 0, 0, OSK_SIDE_BUY, 0x1A67Cu, 0x1E71Au, 0}, {"WIAddItem07", 0, 0, OSK_SIDE_BUY, 0x1A67Cu, 0x6BBD7u, 0}, {"WIAddItem07", 0, 0, OSK_SIDE_WAIT, 0, 0, 24},
    {"WIAddItem07", 0, 0, OSK_SIDE_BUY, 0x1A67Cu, 0x1E71Au, 0}, {"WIAddItem07", 0, 0, OSK_SIDE_BUY, 0x1A67Cu, 0x6BBD7u, 0}, {"WIAddItem07", 0, 0, OSK_SIDE_VISIT, 0x1B38Du, 1500, 0},
    /* the Unbound Dremora: called three times in the circle on the roof, spoken to, struck down twice */
#define DREMORA(stage) {"MGRitual03", stage, stage, OSK_SIDE_TRIGGER, 0x99F7Au, 0, 0}, {"MGRitual03", stage, stage, OSK_SIDE_CAST, 0, UNBOUND, 0}, \
    {"MGRitual03", stage, stage, OSK_SIDE_WAIT, 0, 0, -4}, {"MGRitual03", stage, stage, OSK_SIDE_TALK, AL(7), 0, 0}
    DREMORA(10), {"MGRitual03", 20, 20, OSK_SIDE_KILL, AL(7), 0, 0}, DREMORA(30), {"MGRitual03", 40, 40, OSK_SIDE_KILL, AL(7), 0, 0}, DREMORA(50), DREMORA(60),
    /* heartscales: the dagger, a dragon (Mount Anthor's), cut from it dagger in hand */
    {"MGRitual05", 10, 10, OSK_SIDE_TAKE, AL(13), 0, 0}, {"MGRitual05", 10, 10, OSK_SIDE_KILL, 0x32AC2u, 0, 0}, {"MGRitual05", 10, 10, OSK_SIDE_WEAR, 0, 0xD0758u, 0},
    {"MGRitual05", 10, 10, OSK_SIDE_USE, 0x32AC2u, 0, 0},
    /* J'zargo's scrolls, read among the skeletons of Skytemple Ruins */
    {"MGRAppJzargo01", 20, 20, OSK_SIDE_VISIT, 0xC2713u, 2500, 0}, /* the cloak first, or the sword is quicker */
    {"MGRAppJzargo01", 20, 20, OSK_SIDE_CAST, 0, 0x967E3u, 0}, {"MGRAppJzargo01", 20, 20, OSK_SIDE_VISIT, 0xC2713u, 90, 0},
    {"MGRAppJzargo01", 20, 20, OSK_SIDE_CAST, 0, 0x967E3u, 0}, {"MGRAppJzargo01", 20, 20, OSK_SIDE_VISIT, 0xC2715u, 90, 0},
    {"MGRAppJzargo01", 20, 20, OSK_SIDE_CAST, 0, 0x967E3u, 0}, {"MGRAppJzargo01", 20, 20, OSK_SIDE_VISIT, 0xC2706u, 90, 0},
    {"MGRAppJzargo01", 20, 20, OSK_SIDE_CAST, 0, 0x967E3u, 0}, {"MGRAppJzargo01", 20, 20, OSK_SIDE_VISIT, 0xC2710u, 90, 0},
    {"MGRAppJzargo01", 20, 20, OSK_SIDE_CAST, 0, 0x967E3u, 0}, {"MGRAppJzargo01", 20, 20, OSK_SIDE_VISIT, 0xC2709u, 90, 0},
    {"MGRAppJzargo01", 20, 20, OSK_SIDE_CAST, 0, 0x967E3u, 0}, {"MGRAppJzargo01", 20, 20, OSK_SIDE_VISIT, 0xC270Du, 90, 0},
    {"MGRAppJzargo01", 20, 20, OSK_SIDE_CAST, 0, 0x967E3u, 0}, {"MGRAppJzargo01", 20, 20, OSK_SIDE_VISIT, 0xC2705u, 90, 0},
    /* the blood of five elven peoples: a Falmer of Shimmermist Cave, and bodies that lie about (High Elf, Orc, Wood Elf, Dark Elf) */
    {"@6CCBB", 0, 0, OSK_SIDE_USE, 0x6F596u, 0, 4}, {"@6CCBB", 0, 0, OSK_SIDE_USE, 0x6F597u, 0, 4}, /* (Shroud Hearth's three gates: the second lever and the third) */
    {"RelationshipMarriage", 15, 15, OSK_SIDE_WEAR, 0, 0xC891Bu, 0}, {"RelationshipMarriage", 15, 15, OSK_SIDE_TALK, 0x65AB3u, 0x74DDBu, 0}, {"RelationshipMarriage", 15, 15, OSK_SIDE_TALK, 0x65AB3u, 0x74DDAu, 0}, /* (he asks Temba, whose bear pelts he brought: she must be a friend) */
    {"RelationshipMarriage", 20, 20, OSK_SIDE_TALK, 0x19DD5u, 0x26AE7u, 0}, {"RelationshipMarriage", 30, 30, OSK_SIDE_WAIT, 0, 8, 1},
    {"DA04", 0, 40, OSK_SIDE_TAKE, 0x32795u, 0x2D512u, -1}, {"@56C1B", 0, 0, OSK_SIDE_USE, 0xAA001u, 0, -1}, /* (the book is still in its cube; a trap's plate) */
    /* (Mzark: the runed lexicon waits inside the console until the machine is through; the scroll comes down first, then the cube is taken out) */
    {"DA04", 20, 29, OSK_SIDE_TAKE, 0xC4DDBu, 0x2D512u, -1}, {"DA04", 20, 29, OSK_SIDE_USE, 0x88268u, 1, 0}, {"DA04", 20, 29, OSK_SIDE_USE, 0x88269u, 0, 0},
    {"DA04", 40, 40, OSK_SIDE_TALK, 0x3278Eu, 0, 0}, /* (the eye in the way out lets nobody by who has not heard him) */
    {"DA04", 40, 40, OSK_SIDE_KILL, 0x530C4u, 0, 0}, {"DA04", 40, 40, OSK_SIDE_USE, 0x530C4u, 1, 0},
    {"DA04", 40, 40, OSK_SIDE_USE, 0x5569Fu, 1, 0}, {"DA04", 40, 40, OSK_SIDE_USE, 0x16A19u, 1, 0},
    {"DA04", 40, 40, OSK_SIDE_USE, 0x44CC4u, 1, 0}, {"DA04", 40, 40, OSK_SIDE_USE, 0x99804u, 1, 0},
    /* somebody who trusts him, led to the pillar and told to touch it */
    {"DA02", 10, 10, OSK_SIDE_TALK, LYDIA, HIRE, 0}, {"DA02", 10, 10, OSK_SIDE_VISIT, 0x83041u, 1000, 0}, {"DA02", 10, 10, OSK_SIDE_TALK, LYDIA, DO_THIS, 0},
    {"DA02", 10, 10, OSK_SIDE_ORDER, 0x83041u, 0, 0}, {"DA02", 10, 10, OSK_SIDE_WAIT, 0, 0, -8}, {"DA02", 10, 10, OSK_SIDE_KILL, LYDIA, 0, 0},
    {"T01", 0, 0, OSK_SIDE_TALK, 0x1E766u, 0, 0}, /* (into the inner sanctum, to Hamal) */
    /* Arniel's soul gem: into a convector, heated with his own spell, out again as the next; three convectors */
    {"MG08", 10, 19, OSK_SIDE_CAST, 0x37A7Du, 0x35369u, 2600}, /* (the barrier before the bridge, on the way to the gate) */
    /* the staff shuts the Eye, and until it opens again Ancano can be hurt: at him at once */
    {"MG08", 30, 39, OSK_SIDE_CAST, 0x25224u, 0x35369u, 0}, {"MG08", 30, 39, OSK_SIDE_KILL, 0x1E7D8u, 0, 0},
    {"MG08", 30, 39, OSK_SIDE_CAST, 0x25224u, 0x35369u, 0}, {"MG08", 30, 39, OSK_SIDE_KILL, 0x1E7D8u, 0, 0},
    {"MG08", 30, 39, OSK_SIDE_CAST, 0x25224u, 0x35369u, 0}, {"MG08", 30, 39, OSK_SIDE_KILL, 0x1E7D8u, 0, 0},
    {"MG08", 30, 39, OSK_SIDE_CAST, 0x25224u, 0x35369u, 0}, {"MG08", 30, 39, OSK_SIDE_KILL, 0x1E7D8u, 0, 0},
    {"MGRArniel04", 0, 9, OSK_SIDE_TALK, AL(0), 0, 0}, {"MGRArniel04", 40, 199, OSK_SIDE_TALK, AL(0), 0, 0}, {"MGRArniel04", 40, 199, OSK_SIDE_WAIT, 0, 0, -120},
    {"MGRArniel03", 10, 39, OSK_SIDE_GIVE, 0x646BCu, 0x6A107u, 0}, {"MGRArniel03", 10, 39, OSK_SIDE_CAST, 0x646BCu, 0x6A104u, 25}, {"MGRArniel03", 10, 39, OSK_SIDE_LOOT, 0x646BCu, 0x6A109u, 0},
    {"MGRArniel03", 10, 39, OSK_SIDE_GIVE, 0xFB80Au, 0x6A109u, 0}, {"MGRArniel03", 10, 39, OSK_SIDE_CAST, 0xFB80Au, 0x6A104u, 25}, {"MGRArniel03", 10, 39, OSK_SIDE_LOOT, 0xFB80Au, 0x6A108u, 0},
    {"MGRArniel03", 10, 39, OSK_SIDE_GIVE, 0x109495u, 0x6A108u, 0}, {"MGRArniel03", 10, 39, OSK_SIDE_CAST, 0x109495u, 0x6A104u, 25}, {"MGRArniel03", 10, 39, OSK_SIDE_LOOT, 0x109495u, 0x6A10Au, 0},
    /* The Forsworn Conspiracy: Margret's journal from the table in her room, Weylin's note from his chest, both read; then Nepos' and Thonar's */
    {"MS01", 20, 94, OSK_SIDE_LOOT, 0xD3E6Cu, 0xD3E6Bu, 0}, {"MS01", 20, 94, OSK_SIDE_WEAR, 0, 0xD3E6Bu, 0},
    {"MS01", 20, 94, OSK_SIDE_LOOT, 0xD670Eu, 0xD670Fu, 0}, {"MS01", 20, 94, OSK_SIDE_WEAR, 0, 0xD670Fu, 0},
    {"MS01", 20, 94, OSK_SIDE_WEAR, 0, 0xD672Au, 0}, {"MS01", 20, 94, OSK_SIDE_WEAR, 0, 0xD672Bu, 0}, {"MS01", 20, 94, OSK_SIDE_WEAR, 0, 0xD674Au, 0},
    {"DA15", 50, 50, OSK_SIDE_TRIGGER, 0x85C55u, 0, 0}, /* (Sheogorath's tea: over to him) */
    /* the Whispering Door: Hulda's rumour, and the Jarl asked about his child */
    {"DA08", 0, 0, OSK_SIDE_TALK, 0x1A66Eu, 0, 0}, {"DA08", 0, 0, OSK_SIDE_TALK, 0x1A677u, 0, 0},
    {"DA08", 30, 30, OSK_SIDE_LOOT, 0x1A67Eu, 0x28D8Bu, 0}, /* ("Nobody would notice if Farengar went missing": he has the key) */
    /* the House of Horrors opens to who comes to Markarth again after the murder in the market */
    {"DA10", 0, 0, OSK_SIDE_VISIT, 0x1B38Du, 1500, 0}, {"DA10", 0, 0, OSK_SIDE_WAIT, 0, 0, -90}, {"DA10", 0, 0, OSK_SIDE_VISIT, 0x199B1u, 300, 0},
    {"DA10", 0, 0, OSK_SIDE_VISIT, 0x1B38Du, 1500, 0},
    {"DA10", 100, 110, OSK_SIDE_KILL, 0x198F3u, 0, 0}, /* (raised again, until he gives in) */
    /* Verulus for Namira's table */
    {"DA11", 50, 50, OSK_SIDE_KILL, AL(7), 0, 0}, {"DA11", 60, 60, OSK_SIDE_USE, AL(7), 1, 0}, {"DA11", 60, 60, OSK_SIDE_USE, AL(7), 0, 0},
    /* the Eldergleam: its roots give way to Nettlebane, from the bottom up to the tree */
#define ROOT(ref) {"T03", 40, 40, OSK_SIDE_WEAR, 0, 0x1C492u, 0}, {"T03", 40, 40, OSK_SIDE_BREAK, ref, 0, 0}
    {"T03", 40, 40, OSK_SIDE_USE, 0x79AF9u, 0, 0}, ROOT(0x5B611u), ROOT(0x41511u), {"T03", 40, 40, OSK_SIDE_USE, 0x79AF9u, 0, 0}, ROOT(0x15CB3u), ROOT(0x15CB2u), ROOT(0x7873Eu), ROOT(0x15CBBu), ROOT(0x15CB7u), {"T03", 40, 40, OSK_SIDE_USE, 0x79AF9u, 0, 0},
    /* Kematu at the stables instead of Saadia */
    {"MS08", 175, 175, OSK_SIDE_KILL, AL(6), 0, 0}, {"MS08", 199, 199, OSK_SIDE_TALK, AL(0), 0, 0},
    /* (or: the prisoner of the Alik'r, whose fine a guard takes) */
    {"MS08", 25, 25, OSK_SIDE_TALK, 0x215F6u, 1, 0}, {"MS08", 25, 25, OSK_SIDE_TALK, 0x590DFu, 1, 0}, {"MS08", 25, 25, OSK_SIDE_TALK, 0x590E0u, 1, 0},
    {"MS08", 25, 25, OSK_SIDE_TALK, 0x590E1u, 1, 0}, {"MS08", 25, 25, OSK_SIDE_TALK, 0x215F6u, 1, 0},
    /* what comes days after the Eye is gone */
    {"MGR30", 0, 0, OSK_SIDE_WAIT, 0, 0, 24}, {"MGR30", 0, 0, OSK_SIDE_WAIT, 0, 0, 24}, {"MGR30", 0, 0, OSK_SIDE_TALK, 0x1C1A1u, 0, 0},
    {"MGR30", 10, 10, OSK_SIDE_VISIT, AL(4), 260, 0}, {"MGR30", 10, 10, OSK_SIDE_WAIT, 0, 0, -40},
    /* crimson nirnroot, thirty of the 44 of Blackreach, the nearest next (what he finds no way to is passed over) */
#define HERB(ref) {"NN01", 20, 20, OSK_SIDE_TAKE, ref, 0, 8}
    HERB(0xF3B37u), HERB(0xF3B41u), HERB(0x10FFB5u), HERB(0xF3B42u), HERB(0xF3B30u), HERB(0xED9FFu), HERB(0xED8E1u), HERB(0x10FFB2u),
    HERB(0xF3B26u), HERB(0xF3B21u), HERB(0x10FFB4u), HERB(0xEDA02u), HERB(0x10FFB1u), HERB(0xEDA01u), HERB(0xF3B56u), HERB(0x10FFAFu),
    HERB(0x10FFB0u), HERB(0x10FFACu), HERB(0xF3B5Du), HERB(0x10FFA9u), HERB(0xF5181u), HERB(0xF3B4Fu), HERB(0xF3B4Bu), HERB(0xF3B4Du),
    HERB(0x10FFB8u), HERB(0x10FFB6u), HERB(0x10FFB7u), HERB(0xF517Fu), HERB(0xF3B49u), HERB(0x10FFB9u), HERB(0x10FFBAu), HERB(0xF3B55u),
    HERB(0xF3B50u), HERB(0xF3B45u), HERB(0xF3B51u), HERB(0xF3B5Fu), HERB(0xF3B54u), HERB(0xF3B0Au), HERB(0xEEC59u), HERB(0xEDA09u),
    HERB(0xF517Cu), HERB(0xF517Eu), HERB(0xF5406u), HERB(0xF3B5Au),
    /* ten bear pelts, from where bears are at home */
#define BEAR(ref) {"FreeformIvarstead03", 20, 20, OSK_SIDE_KILL, ref, 0, 8}, {"FreeformIvarstead03", 20, 20, OSK_SIDE_LOOT, ref, 0, 8}
    BEAR(0x19F40u), BEAR(0x46746u), BEAR(0xD18FEu), BEAR(0xD190Eu), BEAR(0x54DCDu), BEAR(0x411D1u), BEAR(0x8438Cu),
    BEAR(0x84558u), BEAR(0x84557u), BEAR(0xDD12Cu), BEAR(0x77559u), BEAR(0x7757Fu), BEAR(0x77341u), BEAR(0x44CBDu), BEAR(0x44CA6u), BEAR(0x19F3Eu),
    /* the Butcher strikes again some days after the wrong man was arrested, when Windhelm is entered; the White Phial can be mended after a time */
    {"MS11b", 10, 10, OSK_SIDE_TALK, AL(16), 0x2420Bu, 0}, /* (the guard by the next victim: MS11's alias, whose shadow this one is) */
    {"MS11b", 15, 15, OSK_SIDE_WAIT, 0, 21, 1}, {"MS11b", 15, 15, OSK_SIDE_VISIT, 0x2B0B7u, 150, 0}, {"MS11b", 15, 15, OSK_SIDE_WAIT, 0, 0, -10}, {"MS11b", 15, 15, OSK_SIDE_KILL, AL(19), 0, 0}, /* (the stakeout: in the alley he comes for his next victim) */
    {"MS11b", 0, 0, OSK_SIDE_WAIT, 0, 0, 120}, {"MS11b", 0, 0, OSK_SIDE_VISIT, 0x1635Eu, 700, 0}, {"MS11b", 0, 0, OSK_SIDE_VISIT, 0x2A975u, 400, 0}, {"MS11b", 0, 0, OSK_SIDE_WAIT, 0, 0, -20},
    {"MS12b", 0, 0, OSK_SIDE_WAIT, 0, 0, 100}, {"MS12b", 0, 0, OSK_SIDE_VISIT, 0x1635Eu, 700, 0}, {"MS12b", 0, 0, OSK_SIDE_VISIT, 0x2A975u, 400, 0}, {"MS12b", 0, 0, OSK_SIDE_WAIT, 0, 0, -20},
    /* the Pale Lady is woken by who takes the sword from her altar, and laid to rest with it */
    {"dunFrostmereCryptQST", 76, 89, OSK_SIDE_USE, 0x2A9D2u, 0, 0}, /* (the sword back on its altar) */
    {"dunFrostmereToggleQST", 0, 20, OSK_SIDE_USE, 0x2A926u, 0, 0}, {"dunFrostmereToggleQST", 0, 20, OSK_SIDE_USE, 0x2A9D2u, 0, 0},
    /* a debtor of the Guild's dies while they are to be made to pay */
    /* the Guild's small jobs: told that it is done (Vex, Delvin) */
    {"TGRSL", 50, 50, OSK_SIDE_TALK, 0x28938u, 0xDE403u, 0}, {"TGRNT", 50, 50, OSK_SIDE_TALK, 0x1DA41u, 0xDE404u, 0}, {"TGRHC", 50, 50, OSK_SIDE_TALK, 0x28938u, 0xDE405u, 0},
    {"TGRGF", 50, 50, OSK_SIDE_TALK, 0x1DA41u, 0xDE406u, 0}, {"TGRFO", 50, 50, OSK_SIDE_TALK, 0x1DA41u, 0xDE407u, 0}, {"TGRDU", 20, 20, OSK_SIDE_TALK, 0x28938u, 0xDE408u, 0},
    {"TGRBE", 50, 50, OSK_SIDE_TALK, 0x28938u, 0xDE409u, 0},
    {"MS10MiscObjPointer", 0, 0, OSK_SIDE_TALK, 0x10080Fu, 0x1007EAu, 0}, {"MS10MiscObjPointer", 0, 0, OSK_SIDE_TALK, 0x10080Fu, 0x1007E9u, 0}, /* (the guard at the Company's warehouse in Solitude) */
    {"TG01ActorKillMonitor", 0, 0, OSK_SIDE_KILL, 0x19DD0u, 0, 0}, {"TG04ActorKiIllMonitor", 0, 0, OSK_SIDE_KILL, 0x198B7u, 0, 0},
    /* thrown out for a blow or a murder, and taken back */
    {"MGRejoinQuest", 0, 0, OSK_SIDE_KILL, 0x1C1A9u, 0, 0}, {"MGRejoinQuest", 0, 0, OSK_SIDE_TALK, 0x1C1A7u, 0, 0},
    {"DBEviction", 0, 0, OSK_SIDE_KILL, 0x1D4BBu, 5, 0}, {"DBEviction", 0, 0, OSK_SIDE_TALK, 0x1C3ADu, 0, 0},
    {"TGBan", 0, 0, OSK_SIDE_KILL, 0x19DD1u, 1, 0},
    {"TG00MaulHandler", 0, 0, OSK_SIDE_TALK, 0x3BE26u, 0, 0}, {"TG00MaulHandler", 0, 0, OSK_SIDE_TALK, 0x3BE26u, 0, 0},
    /* the Dark Brotherhood: put an end to, or its reward for Gaius Maro; its prisoners talk when they are hit */
    /* The dead treasure hunters by the roads, the first of them south of Falkreath: each letter begins the first of ten hunts
     * that is not open, so all ten are fetched before the first is gone after (hunts()) */
#define HUNT_ROUND(how, at) {"WE100", 0, 0, how, at, 700, 0}, {"WE100", 0, 0, OSK_SIDE_WAIT, 0, 0, -5}, {"WE100", 0, 0, OSK_SIDE_LOOT, HUNTER(18), 0xA17B0u, 0}, \
    {"WE100", 0, 0, OSK_SIDE_WEAR, 0, 0xA17B0u, 0}, {"WE100", 0, 0, OSK_SIDE_VISIT, 0xE66F9u, 500, 0}, {"WE100", 0, 0, OSK_SIDE_WAIT, 0, 0, 30}
#define WAYSIDE(at) HUNT_ROUND(OSK_SIDE_TRIGGER, at)
    HUNT_ROUND(OSK_SIDE_VISIT, 0x99C93u), WAYSIDE(0x457D8u), WAYSIDE(0x45861u), WAYSIDE(0x458FDu), WAYSIDE(0x45989u), WAYSIDE(0x73CB5u), WAYSIDE(0x73D03u), WAYSIDE(0x73D13u),
    WAYSIDE(0x77545u), WAYSIDE(0x77567u), WAYSIDE(0x78BBDu), WAYSIDE(0x78C59u), WAYSIDE(0x8F4A2u),
    {"Da13Intro", 0, 0, OSK_SIDE_VISIT, 0x99C93u, 700, 0}, {"Da13Intro", 0, 0, OSK_SIDE_TALK, REFUGEE(39), 1, 0}, {"Da13Intro", 0, 0, OSK_SIDE_VISIT, 0xE66F9u, 500, 0}, {"Da13Intro", 0, 0, OSK_SIDE_WAIT, 0, 0, 30},
    {"MGR11", 10, 10, OSK_SIDE_TALK, 0x1C23Fu, 0, 0},
    {"dunYngolBarrowQST", 0, 0, OSK_SIDE_TRIGGER, 0x434B7u, 0, 0},
    /* Nazir hears of no contract while Astrid has one for him ("Come see me afterward", DB03 before 10) */
#define NAZIR(q) {q, 20, 20, OSK_SIDE_TALK, 0x1BDE8u, 0, 0}, {q, 20, 20, OSK_SIDE_TALK, 0x1C3ADu, 0, 0}
    NAZIR("DBSideContract01"), NAZIR("DBSideContract02"), NAZIR("DBSideContract03"),
#undef NAZIR
    {"DBDestroy", 0, 0, OSK_SIDE_VISIT, 0x29AAFu, 0, 0}, {"DBDestroy", 0, 0, OSK_SIDE_WAIT, 0, 0, 6}, {"DBDestroy", 0, 0, OSK_SIDE_KILL, 0x1BDE8u, 0, 0}, /* (she comes for him in his sleep, once he has left Windhelm) */
    {"DBDestroy", 10, 10, OSK_SIDE_TALK, 0xDD8FFu, 1, 0}, {"DBDestroy", 10, 10, OSK_SIDE_TALK, 0xDC2BEu, 1, 0}, {"DBDestroy", 10, 10, OSK_SIDE_TALK, 0x590E0u, 1, 0}, {"DBDestroy", 10, 10, OSK_SIDE_TALK, 0xE0D78u, 1, 0},
    {"DBDestroy", 20, 20, OSK_SIDE_TALK, 0x4BCC5u, 0, 0}, {"DBDestroy", 40, 40, OSK_SIDE_TALK, 0x4BCC5u, 0, 0},
    {"DBOlavaReadingMiscObjective", 0, 0, OSK_SIDE_TALK, 0x1BDEBu, 0, 0}, {"DBOlavaReadingMiscObjective", 10, 10, OSK_SIDE_TALK, 0x1A699u, 0, 0},
#define PRISONER(n, ref) {"DBTortureTreasureMiscObjective" n, 0, 0, OSK_SIDE_KILL, ref, 1, 0}, {"DBTortureTreasureMiscObjective" n, 10, 10, OSK_SIDE_LOOT, AL(1), 0, 0}
    PRISONER("1", 0x15D0Bu), PRISONER("2", 0x15D0Fu), PRISONER("3", 0x37D9Bu), PRISONER("4", 0x37DABu),
    /* Lars complains of Braith once she has had a go at him, which begins as somebody walks in on them by day */
    {"FreeformWhiterunQuest01", 0, 0, OSK_SIDE_WAIT, 0, 10, 0}, {"FreeformWhiterunQuest01", 0, 0, OSK_SIDE_TRIGGER, 0x92A6Bu, 0, 0}, {"FreeformWhiterunQuest01", 0, 0, OSK_SIDE_WAIT, 0, 0, -60},
    {"FreeformWhiterunQuest01", 0, 0, OSK_SIDE_TALK, 0x1A68Cu, 1, 0}, {"FreeformWhiterunQuest01", 0, 0, OSK_SIDE_TALK, 0x1A66Bu, 0, 0},
    /* Gorm speaks of his Jarl in the inn only, over his supper */
    {"FreeformMorthalB", 0, 0, OSK_SIDE_VISIT, 0x1AA69u, 3000, 0}, {"FreeformMorthalB", 0, 0, OSK_SIDE_WAIT, 0, 18, 0}, {"FreeformMorthalB", 0, 0, OSK_SIDE_TALK, 0x1AA69u, 1, 0},
    {"FreeformMorthalB", 10, 10, OSK_SIDE_TALK, 0x41FB9u, 1, 0},
    /* Mzinchaleft: five levers, each lets one row of poles down and another up; the valve opens the last one */
    MZINCHALEFT("FreeformRiften09", 20), MZINCHALEFT("WE100ObjC", 0),
    {"FreeformRiften02", 20, 20, OSK_SIDE_TALK, 0x19E03u, 1, 0},
    /* Vald's debt: he names it when he is offered money; Maven wants a quill for it, which lies in the lake */
    {"FreeformValdDebt", 0, 0, OSK_SIDE_TALK, 0x72B09u, 0x72AEEu, 0}, {"FreeformValdDebt", 10, 10, OSK_SIDE_TALK, 0x19DD1u, 1, 0},
    {"FreeformValdDebt", 20, 20, OSK_SIDE_LOOT, 0xC04C5u, 0xC04BBu, 0}, {"FreeformValdDebt", 30, 30, OSK_SIDE_TALK, 0x19DD1u, 1, 0},
    /* the end of the world is off: Paarthurnax, and Odahviing */
    {"MQ306", 5, 50, OSK_SIDE_TALK, 0x3C57Du, 1, 0}, {"MQ306", 50, 99, OSK_SIDE_TALK, 0x45921u, 1, 0}, {"MQ306", 50, 99, OSK_SIDE_WAIT, 0, 0, -30},
};
/* Pelagius' mind, with the Wabbajack: his bodyguard at the arena; his sleep and each nightmare that comes, all five of them within
 * two minutes and a half; the bully and Pelagius' fear, two of each */
static int pelagius(OskQuestSys *qs, OskSideGoal *g) {
    static const u32 mares[] = {0x9F835u, 0x9F832u, 0x9F834u, 0x9F833u, 0x9F83Cu}, anger[] = {0x9F850u, 0x9F855u, 0x9F843u, 0x9F853u};
    static int slept; /* he was hit last: a nightmare is on its way */
    u32 ref = 0;
    if (osk_quest_get_stage(qs, 0xB3B1Cu) < 40) ref = 0x9F85Fu;
    for (u32 i = 0; !ref && i < 4 && osk_quest_get_stage(qs, 0xB3B44u) < 40; i++) if (!osk_quest_ref_disabled(qs, anger[i])) ref = anger[i];
    if (!ref && osk_quest_get_stage(qs, 0xB3B1Du) < 40) {
        for (u32 i = 0; !ref && i < 5; i++) if (!osk_quest_ref_disabled(qs, mares[i])) ref = mares[i];
        if (!ref && slept) { slept = 0, g->how = OSK_SIDE_WAIT, g->secs = 2.f, g->more = 1; return 1; }
        slept = !ref;
        if (!ref) ref = 0x9F82Cu;
    }
    if (!ref || !put(qs, g, OSK_SIDE_CAST, ref, 0x9B2B2u)) return 0;
    g->secs = 1.f, g->more = 1;
    return 1;
}
static u32 alias_ref(OskQuestSys *qs, u32 quest, u32 id) {
    const int q = osk_q_index(qs, quest);
    const OskRecQuestAlias *a = q < 0 ? NULL : (const OskRecQuestAlias *)osk_q_list(qs->t.qust, qs->qrows[q].aliases, 16);
    for (u32 i = 0; a && i < qs->qrows[q].aliases.count; i++) if (a[i].id == (s32)id) return qs->alias_fill[qs->qrows[q].aliases.first + i];
    return 0;
}
static int step_for(const OskQuestSys *qs, const Step *s, const char *id, s32 stage) { /* "@CELL": whatever quest takes him into that cell */
    if (s->amount < 0.f && (s->how == OSK_SIDE_USE || s->how == OSK_SIDE_TAKE)) return 0; /* (what he leaves alone is no step) */
    if (s->quest[0] == '@') return (u32)strtoul(s->quest + 1, NULL, 16) == qs->player_cell;
    return !strcmp(s->quest, id) && stage >= s->from && stage <= s->to;
}
/* Levers of a puzzle that are right as they are now: pulled already (amount bit 4: once only), or better left alone (-1). */
static u32 s_pulled[32], s_npulled;
int side_puzzle_leave(u32 cell, u32 ref) {
    for (u32 i = 0; i < OSK_ARRAY_COUNT(k_steps); i++) {
        const Step *s = &k_steps[i];
        if (s->ref != ref || !(s->how == OSK_SIDE_USE || (s->how == OSK_SIDE_TAKE && s->amount > 0.f)) || s->quest[0] != '@' || (u32)strtoul(s->quest + 1, NULL, 16) != cell) continue;
        if (s->amount < 0.f) return 1;
        for (u32 k = 0; ((int)s->amount & 4) && k < s_npulled && k < 32; k++) if (s_pulled[k] == ref) return 1;
    }
    return 0;
}
/* A thing he sees, but that is still shut away: TAKE with amount -1, for those stages of the quest named as its item (the Oghma Infinium in its cube). */
int side_puzzle_shut_away(OskQuestSys *qs, u32 ref) {
    for (u32 i = 0; i < OSK_ARRAY_COUNT(k_steps); i++) {
        const Step *s = &k_steps[i];
        if (s->how != OSK_SIDE_TAKE || !(s->amount < 0.f) || (s->ref != ref && s->ref != osk_quest_ref_container(qs, ref))) continue;
        const s32 at = osk_quest_get_stage(qs, s->item);
        if (at >= s->from && at <= s->to) return 1;
    }
    return 0;
}
/* The lever of this cell that he pulls on coming in, whatever he came for (amount bit 32): behind a one-way drop it is out of his reach. */
int side_puzzle_first(OskQuestSys *qs, u32 cell, OskSideGoal *g) {
    for (u32 i = 0; cell && i < OSK_ARRAY_COUNT(k_steps); i++) {
        const Step *s = &k_steps[i];
        if (s->quest[0] != '@' || s->amount < 0.f || !((int)s->amount & 32) || (u32)strtoul(s->quest + 1, NULL, 16) != cell || side_puzzle_leave(cell, s->ref)) continue;
        if (put(qs, g, s->how, s->ref, s->item)) return 1;
    }
    return 0;
}
static u32 s_was, s_at; /* the quest and stage it is at, how many of its steps he has had */
static u32 s_far; /* the lever whose turn it is, while he is not there yet: the marker takes him to it, and then it is pulled */
void side_puzzle_used(u32 ref) {
    s_pulled[s_npulled++ % 32] = ref;
    if (ref && ref == s_far) s_at++, s_far = 0; /* (not once more: that shuts the way again, Mzinchaleft) */
}
static int steps(OskQuestSys *qs, u32 quest, const char *id, s32 stage, u32 at, OskSideGoal *g) {
    u32 n = 0;
    for (u32 i = 0; i < OSK_ARRAY_COUNT(k_steps); i++) n += (u32)step_for(qs, &k_steps[i], id, stage);
    static u32 was_n;
    static const Step *last; /* the one he has just had */
    if (n != was_n && at) { /* (a cell with steps of its own: counted anew; out of one: on from where he was, the lever by the door is not pulled back) */
        u32 to = 0, own = 0;
        for (u32 i = 0, k = 0; i < OSK_ARRAY_COUNT(k_steps); i++) {
            if (!step_for(qs, &k_steps[i], id, stage)) continue;
            own += k_steps[i].quest[0] == '@', k++;
            if (&k_steps[i] == last && last->quest[0] != '@') to = k;
        }
        was_n = n, s_at = own ? 0 : to;
        return -2;
    }
    was_n = n;
    if (!n || at >= n * 3u) return 0;
    u32 k = at % n;
    const Step *s = k_steps;
    for (;; s++) if (step_for(qs, s, id, stage) && !k--) break;
    last = s;
    const u32 of = s->ref & 0xF0000000u, ref = s->ref == CITIZEN ? citizen(qs) : of == 0xA0000000u ? alias_ref(qs, quest == 0x20556u ? 0x1F7A3u : quest, s->ref & 0xFFFFu) : of == 0xD0000000u ? (osk_quest_is_running(qs, 0x4BCF1u) ? alias_ref(qs, 0x4BCF1u, s->ref & 0xFFFFu) : 0) : of == 0xB0000000u ? (osk_quest_is_running(qs, WE100) ? alias_ref(qs, WE100, s->ref & 0xFFFFu) : 0) : of == 0xC0000000u ? (osk_quest_is_running(qs, WEJS14) ? alias_ref(qs, WEJS14, s->ref & 0xFFFFu) : 0) : s->ref;
    if (s->ref && !ref) return -1;
    if (quest == 0x25231u) { /* (only if he is in the mine) */
        f32 p[3];
        u32 w = 0, c = 0;
        if (!osk_quest_ref_position(qs, alias_ref(qs, quest, 2), p, &w, &c) || c != 0x16203u) return -1;
    }
    if ((s->how == OSK_SIDE_USE || s->how == OSK_SIDE_TAKE) && side_puzzle_leave(qs->player_cell, ref)) return -1;
    if (s->how == OSK_SIDE_TAKE && s->amount < 0.f) return -1;
    if (s->how == OSK_SIDE_TRIGGER && ref && osk_quest_ref_disabled(qs, ref)) return -1; /* (gone once somebody was in it: the moths) */
    if (s->how == OSK_SIDE_KILL && ref == LYDIA && quest == 0x4D8D6u) { /* (once the pillar holds her, not before) */
        OskScriptValue v = {0};
        if (osk_script_form_get_var(qs->vm, quest, 0, osk_script_name(qs->vm, "::PillarTrappedVictim_var"), &v) == OSK_OK && !v.v.i) return -1;
    }
    if (s->how == OSK_SIDE_KILL && ref == 0x1BDE8u) { /* (Astrid: where she has him, not at home) */
        f32 p[3];
        u32 w = 0, c = 0;
        if (!osk_quest_ref_position(qs, ref, p, &w, &c) || c != qs->player_cell) return -1;
    }
    if (s->item == 0x28E70u && (osk_quest_get_stage(qs, 0x954E1u) > 0 || ref != (var_of(qs, 0x19E53u, "::playerAllegiance_var") == 2 ? 0x1B133u : 0x198BBu))) return -1; /* (he has the order: the battle is on) */
    if (s->item == 0xDE408u && osk_quest_objective_state(qs, quest, 20) <= 0) return 0; /* (not planted yet: the same stage) */
    if (ref == 0x10F60Eu || ref == 0xAB687u) { /* (only in the shaft) */
        f32 p[3];
        u32 w = 0, c = 0;
        if (!osk_quest_ref_position(qs, OSK_PLAYER_REF, p, &w, &c) || p[2] > 410.f || hypotf(p[0] - 6008.f, p[1] - 11040.f) > 260.f) return -1;
    }
    if (s->how == OSK_SIDE_TAKE && osk_quest_ref_container(qs, ref) == OSK_PLAYER_REF) return -1; /* (has it) */
    if (s->how == OSK_SIDE_LEAVE) { /* (he stands where it leads: been through) */
        const u32 other = osk_quest_door_partner(qs, ref);
        f32 p[3], q[3];
        u32 w = 0, c = 0, w2 = 0, c2 = 0;
        if (other && osk_quest_ref_position(qs, other, p, &w, &c) && osk_quest_ref_position(qs, OSK_PLAYER_REF, q, &w2, &c2) &&
            c == qs->player_cell && (c || w == qs->player_world) && hypotf(p[0] - q[0], p[1] - q[1]) < 1500.f && fabsf(p[2] - q[2]) < 300.f) return -1;
    }
    if (ref && !(s->how == OSK_SIDE_CAST && s->amount > 0.f) && (s->how == OSK_SIDE_CAST || s->how == OSK_SIDE_KILL || s->how == OSK_SIDE_TALK) && (osk_quest_ref_disabled(qs, ref) || osk_quest_ref_dead(qs, ref))) return -1; /* (not there) */
    if (s->how == OSK_SIDE_USE && ref == 0x10C5F0u && osk_quest_ref_disabled(qs, ref)) return -1; /* (the portal out of the Sepulcher, before it opens) */
    const int thing = osk_items_kind(s->item) != OSK_ITEM_NONE; /* a scroll, a staff */
    if (s->how == OSK_SIDE_CAST && !thing && !osk_quest_has_spell(qs, OSK_PLAYER_REF, s->item)) {
        OSK_LOGI("side: NOTE: learns %08x from its tome", (unsigned)s->item);
        osk_quest_add_spell(qs, OSK_PLAYER_REF, s->item, 1);
    }
    if (ref && !put(qs, g, s->how, ref, s->item)) return -1;
    if (s->how == OSK_SIDE_CAST && ref && s->amount < 300.f && osk_quest_door_open(qs, ref)) return -1;
    const int there = qs->player_cell == g->cell && (g->cell || qs->player_world == g->world);
    if (!there && ((s->how == OSK_SIDE_USE && ((int)s->amount & 2)) || (s->how == OSK_SIDE_CAST && s->amount < 0.f))) { s_far = s->how == OSK_SIDE_USE ? ref : 0; return 0; } /* (a lever of a puzzle he has left, or not come to) */
    s_far = 0;
    g->how = s->how, g->ref = ref, g->item = s->item;
    g->pass = s->how >= OSK_SIDE_USE && s->how <= OSK_SIDE_LOOT && s->amount == 8.f;
    g->more = s->how == OSK_SIDE_CAST || ((s->how == OSK_SIDE_USE || s->how == OSK_SIDE_VISIT) && ((int)s->amount & 1)) || (s->how == OSK_SIDE_TALK && s->item == DO_THIS); /* (the next one while this one still counts) */
    g->straight = s->how == OSK_SIDE_VISIT && (int)s->amount & 64;
    if (s->how == OSK_SIDE_SHOUT) g->tries = (u8)s->amount;
    if (s->how == OSK_SIDE_CAST && s->amount >= 300.f) g->from = s->amount;
    else if (s->how == OSK_SIDE_CAST) g->secs = s->amount > 0.f ? s->amount : 0.f; /* (who may be a moment in coming) */
    if (s->how == OSK_SIDE_WAIT && s->item) {
        const double day = osk_quest_game_days(qs), h = (day - floor(day)) * 24.;
        g->hours = (f32)fmod((double)s->item - h + 24., 24.), g->item = 0;
        if (g->hours > 23.f - 0.4f) g->hours = 0.f, g->secs = 1.f; /* (it is that hour) */
    } else if (s->how == OSK_SIDE_WAIT) { g->sleeping = quest == 0x934FBu || quest == 0x1EA51u; if (s->amount < 0.f) g->secs = -s->amount; else g->hours = s->amount; }
    return 1;
}
int side_puzzle_step(OskQuestSys *qs, u32 quest, u32 ref) {
    const char *id = osk_q_index(qs, quest) < 0 ? "" : osk_quest_edid(qs, quest);
    const s32 st = osk_quest_get_stage(qs, quest);
    if (!ref) { /* any left that he has not tried once? */
        u32 n = 0;
        for (u32 i = 0; i < OSK_ARRAY_COUNT(k_steps); i++) n += k_steps[i].quest[0] != '@' && step_for(qs, &k_steps[i], id, st);
        return n && (s_was != quest * 1000u + (u32)st || s_at < n);
    }
    if (ref >= 0x04017601u && ref <= 0x04017604u && st >= 500 && !strcmp(id, "DLC2MQ04")) return 1; /* (Nchardak's boilers run: a cube out of one again, and the reading room has no steam) */
    for (u32 i = 0; i < OSK_ARRAY_COUNT(k_steps); i++)
        if (k_steps[i].ref == ref && k_steps[i].how == OSK_SIDE_USE && step_for(qs, &k_steps[i], id, st)) return 1;
    return 0;
}
/* He knows better than the quest's marker what comes first here (a step with 16), and has not tried it yet. */
int side_puzzle_at_once(OskQuestSys *qs, u32 quest) {
    const char *id = osk_q_index(qs, quest) < 0 ? "" : osk_quest_edid(qs, quest);
    const s32 st = osk_quest_get_stage(qs, quest);
    if (!strcmp(id, "DLC2SV01")) for (u32 i = 0; i < OSK_ARRAY_COUNT(k_vahlok); i++) if (osk_quest_stage_done(qs, 0x04019B4Au, k_vahlok[i].from) && !osk_quest_stage_done(qs, 0x04019B4Au, k_vahlok[i].done)) return 1;
    if (!strcmp(id, "DLC2SV01") && (vahlok_at(qs) >= 0 || (osk_quest_stage_done(qs, 0x04019B4Au, 335) && !osk_quest_stage_done(qs, 0x04019B4Au, 600)))) return 1;
    for (u32 i = 0; i < OSK_ARRAY_COUNT(k_steps); i++)
        if ((k_steps[i].how == OSK_SIDE_USE || k_steps[i].how == OSK_SIDE_VISIT || k_steps[i].how == OSK_SIDE_SHOUT || k_steps[i].how == OSK_SIDE_LEAVE) && k_steps[i].amount > 0.f && (int)k_steps[i].amount & 16 && step_for(qs, &k_steps[i], id, st)) return side_puzzle_step(qs, quest, 0);
    return 0;
}
static const u32 k_hunt[10] = {0xA17ADu, 0xA17B4u, 0xA17B5u, 0xA17B6u, 0xA17B7u, 0xA17B8u, 0xA17B9u, 0xA17BAu, 0xA17BBu, 0xA17BCu}; /* WE100ObjA..J */
u32 side_puzzle_begun(OskQuestSys *qs, u32 quest) {
    u32 one = 0, n = 0;
    for (u32 i = 0; i < 10; i++) one |= k_hunt[i] == quest, n += osk_quest_is_running(qs, k_hunt[i]) || osk_q_quest_ran(qs, k_hunt[i]);
    return one ? n : 0;
}
static int hunts(OskQuestSys *qs, u32 quest) { /* one of them, and not all are begun yet */
    int one = 0, left = 0;
    for (u32 i = 0; i < 10; i++) one |= k_hunt[i] == quest, left |= !osk_quest_is_running(qs, k_hunt[i]) && !osk_q_quest_ran(qs, k_hunt[i]);
    return one && left;
}
/* Hearthfire, once the first small house stands: every part each of its workbenches offers, in and outside, to the last
 * chair; what a new part makes possible is made the next time round. */
static u32 s_built; /* the house nothing more can be made for */
int side_house_built(u32 quest) { return quest != 0x0300305Eu && quest != 0x0300BE09u && quest != 0x03010BEEu ? -1 : s_built == quest; }
static int house(OskQuestSys *qs, u32 quest, OskSideGoal *g) {
    static const u32 k_bench[3][17] = {
        {0x03003063, 0x03003066, 0x030030e0, 0x0300312a, 0x030030f3, 0x03005aa0, 0x03005aa1, 0x03003b02, 0x03003b04, 0x03003b06, 0x03003b08, 0x03003b0a, 0x03003b0c, 0x03003b0e, 0x03003b10, 0x03003b12, 0x03003b14},
        {0x0300A535, 0x0300A534, 0x03012058, 0x03012057, 0x0301201a, 0x03011cca, 0x03011cc9, 0x03011fcf, 0x03012025, 0x03012024, 0x03012023, 0x03012022, 0x03012021, 0x03012020, 0x0301201f, 0x0301201e, 0x030151b2},
        {0x0300C3B1, 0x0300C3B0, 0x03016e00, 0x03016dff, 0x03016dc1, 0x03016a65, 0x03016a64, 0x03016d76, 0x03016dcc, 0x03016dcb, 0x03016dca, 0x03016dc9, 0x03016dc8, 0x03016dc7, 0x03016dc6, 0x03016dc5, 0x030174b2}};
    static u32 at, any, n, of;
    const u32 h = quest == 0x0300305Eu ? 0 : quest == 0x0300BE09u ? 1 : 2;
    if (of != quest) of = quest, at = any = n = 0;
    else if (side_craft_last()) any = 1, at += side_craft_last() == 2;
    else at++;
    for (; n < 600; at++) {
        if (at >= 17) { if (!any) return s_built = quest, 0; at = any = 0; }
        if (osk_quest_ref_disabled(qs, k_bench[h][at]) || !put(qs, g, OSK_SIDE_CRAFT, k_bench[h][at], SIDE_CRAFT_NEXT)) continue;
        n++;
        return 1;
    }
    s_built = quest;
    return 0;
}
static u32 s_round;
void side_puzzle_anew(void) { s_round++; } /* (a job that comes again, from its start) */
int side_puzzle(OskQuestSys *qs, u32 quest, s32 stage, OskSideGoal *g) {
    static u32 tries, round;
    if (round != s_round) round = s_round, s_was = 0;
    if (s_was != quest * 1000u + (u32)stage) s_was = quest * 1000u + (u32)stage, tries = s_at = 0;
    const int hunt = hunts(qs, quest);
    if (!strncmp(osk_quest_edid(qs, quest), "BYOHHouse", 9) && stage >= 1010 && house(qs, quest, g)) return 1;
    if (++tries > (hunt ? 400u : stage == 100 ? 200u : 60u)) return 0;
    const char *id = hunt ? "WE100" : osk_quest_edid(qs, quest);
    if (hunt) stage = 0;
    if (!strcmp(id, "mg06") && stage == 50) return oculory(qs, g);
    if (!strcmp(id, "DLC1VQ01") && stage == 19) return tomb(qs, g);
    if (!strcmp(id, "DLC2SV01") && vahlok(qs, g)) return 1;
    if (!strcmp(id, "DLC1VQ07") && stage >= 70 && stage < 100) return vale(qs, g);
    if (!strcmp(id, "DA15") && stage == 100) return pelagius(qs, g);
    for (u32 i = 0; i < 40; i++) {
        const int r = steps(qs, quest, id, stage, s_at, g);
        if (r && r != -2) s_at++;
        if (r > 0 && hunt) g->more = 1; /* (the open one's own marker can wait) */
        if (r >= 0) return r;
    }
    return 0;
}
void side_puzzle_luck(OskQuestSys *qs, u32 quest) {
    static const struct { u32 quest, by; } k_by[] = { /* begun by an encounter that is itself picked at random */
        {0xBEDECu /* Da13Intro */, WEJS14}, {0xAE004u /* WIGamesTag */, 0x4BCF1u}, {0x4B869u /* WIGamesHideAndSeek */, 0x4BCF1u}, {0x040209AEu /* DLC2WB01 */, 0x04034025u},
    };
    qs->story_luck[0] = quest, qs->story_luck[1] = 0;
    for (u32 i = 0; i < OSK_ARRAY_COUNT(k_hunt); i++) if (k_hunt[i] == quest) qs->story_luck[1] = WE100;
    for (u32 i = 0; i < OSK_ARRAY_COUNT(k_by); i++) if (k_by[i].quest == quest) qs->story_luck[1] = k_by[i].by;
    static const u32 k_raid[] = { 0x03000C39u, 0x03000C3Eu, 0x030008A8u, 0x03005207u, 0x03010A44u }; /* one visit in ten or twenty finds a house raided */
    for (u32 i = 0; i < OSK_ARRAY_COUNT(k_raid); i++) {
        if (k_raid[i] != quest) continue;
        const int skeevers = quest == 0x03010A44u;
        osk_script_form_set_number(qs->vm, 0x0300305Du, "iBanditAttackPercent", skeevers ? 0.f : 101.f);
        osk_script_form_set_number(qs->vm, 0x0300305Du, "iSkeeverInfestPercent", skeevers ? 101.f : 0.f);
    }
}
