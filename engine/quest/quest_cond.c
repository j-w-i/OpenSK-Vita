/* Condition (CTDA) evaluator and condition-based alias fill. Owner: Q2.
 * Data: 'CNDP' condition pool + 'QCND' quest blocks (osk/records_dialogue.h). Semantics follow Skyrim:
 *   - conditions are evaluated in order; a condition with the OR flag is OR-ed with the next one, the groups
 *     formed that way are AND-ed ("OR binds tighter than AND");
 *   - run on subject / target / reference / linked ref / quest alias / event data; SWAP exchanges subject and target;
 *   - USE_GLOBAL compares against a global's current value; USE_ALIASES turns reference parameters into alias ids.
 * Functions the evaluator does not know follow cfg.cond_unknown_pass (default: the condition passes). */
#include <stdlib.h>
#include "quest/quest_internal.h"

#include "core/log.h"
#include "core/profile.h"
#include "game/rec_lookup.h"
#include "game/stats.h"

#include <osk/actor_values.h>
#include <osk/packages.h>
#include <osk/records_dobj.h>
#include <osk/records_magic.h>

#include <math.h>
#include <stddef.h>
#include <string.h>

static int cmp_pair(const void *a, const void *b) { /* (ref type, ref) */
    const u32 *x = (const u32 *)a, *y = (const u32 *)b;
    if (x[0] != y[0]) return x[0] < y[0] ? -1 : 1;
    return x[1] < y[1] ? -1 : x[1] > y[1];
}
/* HasRefType index: (ref type, ref) pairs of every location's LCSR list, sorted. Built while the game loads
 * (osk_quest_sys_create): the sort of ~all location refs took one frame when the first HasRefType search ran. */
void osk_q2_lcrt_build(OskQuestSys *qs) {
    if (qs->lcrt_built || !qs->nlcrt || !qs->t.lctn) return;
    const OskRecTableHeader *h = (const OskRecTableHeader *)qs->t.lctn;
    const OskRecLctn *rows = (const OskRecLctn *)((const u8 *)qs->t.lctn + h->rows_offset);
    u32 n = 0;
    for (u32 i = 0; i < h->count; i++) {
        const u32 *e = osk_rec_list(qs->t.lctn, rows[i].refs, 2);
        for (u32 k = 0; k < rows[i].refs.count && n < qs->nlcrt; k++, n++) {
            qs->lcrt[2 * n] = e[2 * k];
            qs->lcrt[2 * n + 1] = e[2 * k + 1];
        }
    }
    const OskRecTableHeader *oh = (const OskRecTableHeader *)qs->t.xlrt; /* what only the reference itself says */
    const OskRecRefType *own = oh ? (const OskRecRefType *)((const u8 *)oh + oh->rows_offset) : NULL;
    for (u32 i = 0; own && i < oh->count; i++) {
        const u32 *e = osk_rec_list(oh, own[i].refs, 1);
        for (u32 k = 0; k < own[i].refs.count && n < qs->nlcrt; k++, n++) {
            qs->lcrt[2 * n] = ((const u32 *)((const u8 *)oh + oh->keys_offset))[i];
            qs->lcrt[2 * n + 1] = e[k];
        }
    }
    qsort(qs->lcrt, n, 8, cmp_pair);
    qs->nlcrt = n;
    qs->lcrt_built = 1;
}
/* First pair index with type >= `type` (and ref >= `ref`). */
static u32 lcrt_lower(const OskQuestSys *qs, u32 type, u32 ref) {
    u32 lo = 0, hi = qs->nlcrt;
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        const u32 *m = &qs->lcrt[2 * mid];
        if (m[0] < type || (m[0] == type && m[1] < ref)) lo = mid + 1; else hi = mid;
    }
    return lo;
}
int osk_quest_ref_is_boss(OskQuestSys *qs, u32 ref) {
    const u32 boss = osk_rec_dobj(OSK_DOBJ_LOCREFTYPE_BOSS);
    if (!qs || !qs->nlcrt || !boss) return 0;
    osk_q2_lcrt_build(qs);
    const u32 k = lcrt_lower(qs, boss, ref);
    return k < qs->nlcrt && qs->lcrt[2 * k] == boss && qs->lcrt[2 * k + 1] == ref;
}
static const OskRecTableHeader *hdr(const void *t) { return (const OskRecTableHeader *)t; }
static int tab_ok(const void *t, u32 fourcc, u32 row) {
    return t && hdr(t)->magic == OSK_RECORDS_MAGIC && hdr(t)->rec_type == fourcc && hdr(t)->row_size == row;
}

void osk_q2_init(OskQuestSys *qs) {
    OskQuestTables *t = &qs->t;
    if (t->cndp && !tab_ok(t->cndp, OSK_FOURCC('C', 'N', 'D', 'P'), sizeof(OskRecCond))) t->cndp = NULL;
    if (t->qcnd && !tab_ok(t->qcnd, OSK_FOURCC('Q', 'C', 'N', 'D'), sizeof(OskRecQcnd))) t->qcnd = NULL;
    if (t->dial && !tab_ok(t->dial, OSK_FOURCC('D', 'I', 'A', 'L'), sizeof(OskRecDial))) t->dial = NULL;
    if (t->info && !tab_ok(t->info, OSK_FOURCC('I', 'N', 'F', 'O'), sizeof(OskRecInfo))) t->info = NULL;
    if (t->scen && !tab_ok(t->scen, OSK_FOURCC('S', 'C', 'E', 'N'), sizeof(OskRecScen))) t->scen = NULL;
    if (t->smnd && !tab_ok(t->smnd, OSK_FOURCC('S', 'M', 'N', 'D'), sizeof(OskRecSmnd))) t->smnd = NULL;
    if (t->vtyp && !tab_ok(t->vtyp, OSK_FOURCC('V', 'T', 'Y', 'P'), sizeof(OskRecVtyp))) t->vtyp = NULL;
    if (t->strd && !tab_ok(t->strd, OSK_FOURCC('S', 'T', 'R', 'D'), 1)) t->strd = NULL;
    if (t->flst && !tab_ok(t->flst, OSK_FOURCC('F', 'L', 'S', 'T'), sizeof(OskRecFlst))) t->flst = NULL;
    if (t->cndp) {
        qs->ncond = hdr(t->cndp)->count;
        qs->conds = (const OskRecCond *)((const u8 *)t->cndp + hdr(t->cndp)->rows_offset);
    }
    qs->rng = 0x2545F491u;
#ifdef __vita__
    qs->rng ^= (u32)osk_time_us() * 2654435761u; /* another draw of random places each session; the computer's runs repeat */
#endif
    if (!qs->cfg.player_race) qs->cfg.player_race = 0x00013746u; /* NordRace */
}

const OskRecCond *osk_quest_cond_at(const OskQuestSys *qs, u32 i) { return i < qs->ncond ? &qs->conds[i] : NULL; }
void osk_quest_set_player_race(OskQuestSys *qs, u32 race, int female) {
    if (!qs) return;
    qs->cfg.player_race = race ? race : 0x00013746u;
    qs->cfg.player_female = female ? 1 : 0;
}
void osk_quest_sys_set_player_location(OskQuestSys *qs, u32 loc) { qs->player_location = loc; }
u32 osk_quest_player_location(const OskQuestSys *qs) { return qs->player_location; }
void osk_quest_q2_stats(const OskQuestSys *qs, OskQuestQ2Stats *out) { *out = qs->q2; }

const OskRecQcnd *osk_q2_qcnd(const OskQuestSys *qs, u32 quest) {
    return qs->t.qcnd ? (const OskRecQcnd *)osk_rec_find(qs->t.qcnd, quest) : NULL;
}

/* NPC_ row of a reference's base. Levelled actors (base = LVLN, not in the NPC_ table) fall back to the NPC_ the
 * game resolved for them (world fns actor_traits_npc, Q3) so name / keyword / essential checks see a real NPC_. */
static const OskRecNpc *npc_of(const OskQuestSys *qs, u32 ref) {
    u32 base = osk_q_ref_base(qs, ref);
    const OskRecNpc *n = base && qs->t.npc ? (const OskRecNpc *)osk_rec_find(qs->t.npc, base) : NULL;
    return n ? n : osk_q_traits_npc(qs, ref);
}

/* Q3: traits (race, sex, voice type) come from the traits NPC_: osk_actors_traits_npc through the world fns
 * (levelled actors such as guards, LVLN traits templates), else the base NPC_ with its TPLT "use traits" chain. */
u32 osk_quest_voice_type(const OskQuestSys *qs, u32 ref) {
    if (ref == OSK_PLAYER_REF && qs->t.race && hdr(qs->t.race)->row_size >= offsetof(OskRecRace, voice) + sizeof(u32) * 2) {
        /* issue #4: the player speaks (shouts) with the default voice of their race and sex, as in the original */
        const OskRecRace *r = (const OskRecRace *)osk_rec_find(qs->t.race, qs->cfg.player_race);
        if (r && r->voice[qs->cfg.player_female ? 1 : 0]) return r->voice[qs->cfg.player_female ? 1 : 0];
    }
    const OskRecNpc *n = osk_q_traits_npc(qs, ref);
    if (n) return n->voice;
    const OskRecActv *a = osk_q_actv(qs, ref); /* T-QUEST8: a talking activator's own voice */
    return a ? a->voice : 0;
}
const char *osk_q_aist(const OskQuestSys *qs, u32 off) {
    return off && qs->t.aist && off < hdr(qs->t.aist)->count ? (const char *)qs->t.aist + hdr(qs->t.aist)->rows_offset + off : "";
}

static u32 template_name(const OskQuestSys *qs, const OskRecNpc *n) {
    for (int d = 0; n && d < 8; d++) {
        if (n->name) return n->name;
        n = n->template_form && qs->t.npc ? (const OskRecNpc *)osk_rec_find(qs->t.npc, n->template_form) : NULL;
    }
    return 0;
}
const char *osk_quest_ref_name(const OskQuestSys *qs, u32 ref) {
    const char *shown = osk_quest_display_name(qs, ref);
    if (shown[0]) return shown;
    const OskRecNpc *n = npc_of(qs, ref), *own = qs->people && n ? osk_q_actor_npc_part(qs, ref, OSK_TPL_BASE_DATA) : NULL;
    u32 name = template_name(qs, own ? own : n);
    if (n && !name) name = template_name(qs, osk_q_traits_npc(qs, ref)); /* the template is a levelled list (soldiers) */
    if (name) return osk_q_str(qs, name);
    const OskRecActv *a = n ? NULL : osk_q_actv(qs, ref); /* T-QUEST8 */
    if (a && a->name) return osk_q_aist(qs, a->name);
    return "";
}

const char *osk_quest_ref_short_name(const OskQuestSys *qs, u32 ref) {
    const OskRecNpc *n = osk_quest_display_name(qs, ref)[0] ? NULL : npc_of(qs, ref);
    const char *s = n && n->short_name ? osk_q_str(qs, n->short_name) : "";
    return s[0] ? s : osk_quest_ref_name(qs, ref);
}

static int is_lctn(const OskQuestSys *qs, u32 f);
/* Where a reference is; a location (a location alias's) is where it is itself. */
static u32 ref_location(const OskQuestSys *qs, u32 ref) {
    const u32 l = osk_q_ref_location(qs, ref);
    return l ? l : is_lctn(qs, ref) ? ref : 0;
}
static u32 editor_location(const OskQuestSys *qs, u32 ref) {
    if (ref == OSK_PLAYER_REF) return qs->player_location;
    const u32 l = osk_q_editor_location(qs, ref);
    return l ? l : is_lctn(qs, ref) ? ref : 0; /* a location alias's own search asks the location (the ship quests' bandit camp of Eastmarch) */
}
static int loc_is_or_child(const OskQuestSys *qs, u32 loc, u32 anc) {
    for (int d = 0; loc && d < 16; d++) {
        if (loc == anc) return 1;
        const OskRecLctn *l = qs->t.lctn ? (const OskRecLctn *)osk_rec_find(qs->t.lctn, loc) : NULL;
        if (!l) break;
        loc = l->parent;
    }
    return 0;
}
int osk_quest_location_in(const OskQuestSys *qs, u32 location, u32 of) { return loc_is_or_child(qs, location, of); }
/* T-QUEST3: a location subject, and a location taken up to its first ancestor (itself included) with keyword kw */
static int is_lctn(const OskQuestSys *qs, u32 f) { return f && osk_q_fdir(qs, f) == OSK_FOURCC('L', 'C', 'T', 'N'); }
u32 osk_q_loc_up_kw(const OskQuestSys *qs, u32 loc, u32 kw) {
    if (!kw) return loc;
    for (int d = 0; loc && d < 16; d++) {
        const OskRecLctn *l = qs->t.lctn ? (const OskRecLctn *)osk_rec_find(qs->t.lctn, loc) : NULL;
        if (!l) return 0;
        const u32 *k = osk_rec_list(qs->t.lctn, l->keywords, 1);
        for (u32 i = 0; i < l->keywords.count; i++) if (k[i] == kw) return loc;
        loc = l->parent;
    }
    return 0;
}

/* ---- T-QUEST3: form lists ---- */
const u32 *osk_q_flst_entries(const OskQuestSys *qs, u32 list, u32 *count) {
    const OskRecFlst *fl = qs->t.flst && list ? (const OskRecFlst *)osk_rec_find(qs->t.flst, list) : NULL;
    *count = fl ? fl->forms.count : 0;
    return fl ? (const u32 *)osk_rec_list(qs->t.flst, fl->forms, 1) : NULL;
}
int osk_q_is_flst(const OskQuestSys *qs, u32 form) { return qs->t.flst && form && osk_rec_find(qs->t.flst, form) != NULL; }
/* idx-th form of the list, those a script added (AddForm) after its own; 0 past the end */
u32 osk_q_flst_at(OskQuestSys *qs, u32 list, s32 idx) {
    u32 n = 0;
    const u32 *e = osk_q_flst_entries(qs, list, &n), *cnt;
    if (idx < 0) return 0;
    if (e && (u32)idx < n) return e[idx];
    idx -= (s32)n;
    cnt = osk_q_kv(qs, KV_FLSTIDX, list, 0, 0);
    for (u32 i = 0, added = cnt ? *cnt : 0; i < added; i++) {
        const u32 *f = osk_q_kv(qs, KV_FLSTIDX, list, i + 1, 0);
        if (f && *f && idx-- == 0) return *f;
    }
    return 0;
}
/* how many of `item` `who` has; of a form list, all its items (Rare Gifts puts what is wanted into an empty one, Favor110) */
s32 osk_q_list_count(OskQuestSys *qs, u32 who, u32 item) {
    if (!osk_q_is_flst(qs, item)) return osk_q_item_count(qs, who, item);
    s32 sum = 0;
    for (u32 i = 0, f; (f = osk_q_flst_at(qs, item, (s32)i)) != 0; i++) sum += osk_q_item_count(qs, who, f);
    return sum;
}
static int in_list_d(OskQuestSys *qs, u32 list, u32 form, u32 base, int depth) {
    u32 n = 0;
    const u32 *e = osk_q_flst_entries(qs, list, &n);
    for (u32 i = 0; i < n; i++) {
        if (e[i] == form || (base && e[i] == base)) return 1;
        if (depth < 4 && osk_rec_find(qs->t.flst, e[i]) && in_list_d(qs, e[i], form, base, depth + 1)) return 1;
    }
    const u32 *cnt = osk_q_kv(qs, KV_FLSTIDX, list, 0, 0); /* FormList.AddForm */
    if (cnt && *cnt) {
        const u32 *h = osk_q_kv(qs, KV_FLSTHAS, list, form, 0);
        if (h && *h) return 1;
        if (base && (h = osk_q_kv(qs, KV_FLSTHAS, list, base, 0)) != NULL && *h) return 1;
    }
    return 0;
}
int osk_q_form_in_list(OskQuestSys *qs, u32 list, u32 form) {
    if (!list || !form) return 0;
    u32 base = osk_q_ref_base(qs, form);
    return in_list_d(qs, list, form, base != form ? base : 0, 0);
}
#define is_flst osk_q_is_flst

int osk_q_race_has_keyword(const OskQuestSys *qs, u32 race, u32 kw) {
    const OskRecList *l = qs->t.rakw && race ? (const OskRecList *)osk_rec_find(qs->t.rakw, race) : NULL;
    const u32 *k = l ? osk_rec_list(qs->t.rakw, *l, 1) : NULL;
    for (u32 i = 0; k && i < l->count; i++) if (k[i] == kw) return 1;
    return 0;
}
int osk_q_npc_has_keyword(const OskQuestSys *qs, const OskRecNpc *n, u32 kw) {
    /* T-QUEST8: the race's keywords (ActorTypeNPC / Animal / Undead ...) count as the actor's */
    for (int d = 0; n && d < 8; d++) {
        if (!(n->template_form && (n->template_flags & OSK_TPL_TRAITS)) && osk_q_race_has_keyword(qs, n->race, kw)) return 1;
        const u32 *k = osk_rec_list(qs->t.npc, n->keywords, 1);
        for (u32 i = 0; i < n->keywords.count; i++) if (k[i] == kw) return 1;
        if (!n->template_form) break;
        n = (const OskRecNpc *)osk_rec_find(qs->t.npc, n->template_form);
    }
    return 0;
}
static int ref_dead(OskQuestSys *qs, u32 ref) { return osk_q_ref_dead(qs, ref); }
static u32 event_member(const OskStoryEvent *ev, u32 code) {
    if (!ev) return 0;
    /* event data member ids are two ASCII characters ("R1", "L2", "K1", "V1") in the low bytes */
    char a = (char)(code & 0xFF), b = (char)((code >> 8) & 0xFF);
    if (a == 'R') return b == '2' ? ev->ref2 : ev->ref1;
    if (a == 'L') return b == '2' ? ev->loc2 : ev->loc1;
    if (a == 'K') return ev->keyword;
    if (a == 'V') return (u32)(b == '2' ? ev->value2 : ev->value1);
    if (a == 'F' || a == 'O' || a == 'Q') return ev->keyword; /* a form (F1), created object (O1), quest (Q1): the event's one form slot */
    return 0;
}
/* T-QUEST8: the location a story event gives a quest's location alias, whose fill may still be to come */
static u32 event_location_alias(const OskQuestSys *qs, u32 quest, u32 alias_id, const OskStoryEvent *ev) {
    const OskRecQcnd *qc = osk_q2_qcnd(qs, quest);
    const OskRecQuestAliasCond *ac = qc ? (const OskRecQuestAliasCond *)osk_rec_list(qs->t.qcnd, qc->aliases, 8) : NULL;
    for (u32 i = 0; ac && i < qc->aliases.count; i++)
        if (ac[i].alias_id == alias_id && ac[i].kind == OSK_QALIAS_LOC)
            return ac[i].event_data && !(ac[i].event_data & 0x80000000u) ? event_member(ev, ac[i].event_data & 0xFFFF) : 0;
    return 0;
}
static u32 alias_of(const OskQuestSys *qs, u32 quest, u32 alias_id) { return osk_quest_alias_ref(qs, quest, alias_id); }

static f32 dist3(const f32 a[3], const f32 b[3]) {
    f32 dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
    return sqrtf(dx * dx + dy * dy + dz * dz);
}

static int location_has_keyword(const OskQuestSys *qs, u32 loc, u32 kw) {
    const OskRecLctn *l = loc && qs->t.lctn ? (const OskRecLctn *)osk_rec_find(qs->t.lctn, loc) : NULL;
    const u32 *k = l ? osk_rec_list(qs->t.lctn, l->keywords, 1) : NULL;
    for (u32 i = 0; k && i < l->keywords.count; i++) if (k[i] == kw) return 1;
    return 0;
}
/* Package data (run on package data / "use package data" parameters): data input `index` (UNAM) of the package whose
 * conditions are asked, else of the one the subject runs now; a reference input names its ref, alias (owning quest) or the subject itself. */
static const OskRecPkaiInput *pkg_input(const OskQuestSys *qs, u32 actor, u32 index, u32 *quest) {
    const u32 pkg = !actor ? 0 : actor == qs->cond_ref ? qs->cond_pkg : osk_quest_ai_current_package(qs, actor);
    const OskRecPkai *p = pkg && qs->t.pkai ? (const OskRecPkai *)osk_rec_find(qs->t.pkai, pkg) : NULL;
    if (!p) return NULL;
    const OskRecPkaiInput *in = (const OskRecPkaiInput *)osk_rec_list(qs->t.pkai, p->inputs, 4);
    if (quest) *quest = p->quest;
    for (u32 i = 0; in && i < p->inputs.count; i++) if (in[i].index == index) return &in[i];
    return NULL;
}
static u32 pkg_ref(const OskQuestSys *qs, u32 actor, u32 index) {
    u32 quest = 0;
    const OskRecPkaiInput *in = pkg_input(qs, actor, index, &quest);
    if (!in) return 0;
    switch (in->kind) {
    case OSK_AIIN_SINGLE_REF: case OSK_AIIN_TARGET_SELECTOR:
        if (in->sub == OSK_AITGT_SELF) return actor;
        if (in->sub == OSK_AITGT_ALIAS) return quest ? osk_quest_alias_ref(qs, quest, in->a) : 0;
        if (in->sub == OSK_AITGT_LINKED_REF) {
            const OskRecRefLoc *l = osk_q_refl(qs, actor);
            const u32 *e = l ? osk_rec_list(qs->t.refl, l->linked, 2) : NULL;
            for (u32 i = 0; e && i < l->linked.count; i++) if (e[2 * i] == in->a) return e[2 * i + 1];
            return 0;
        }
        return in->a;
    case OSK_AIIN_LOCATION: return in->a;
    default: return in->a;
    }
}
int osk_q_is_child(OskQuestSys *qs, u32 ref) { /* the race says so (DATA 0x4); without race records, the voice */
    const OskRecRace *r = qs->t.race ? (const OskRecRace *)osk_rec_find(qs->t.race, osk_q_race_of(qs, ref)) : NULL;
    if (r) return (r->flags & 4u) != 0;
    switch (osk_quest_voice_type(qs, ref)) { case 0x13ae8u: case 0x13ae9u: return 1; default: return 0; } /* MaleChild, FemaleChild */
}
/* ---- every other condition function of TESV.exe (its script function table, opcode 0x1000 + index) ----
 * OSK_CF_* (osk/records_dialogue.h) names the ones the runtime knew first; these are the rest. */
enum {
    CF_GET_POS = 6, CF_GET_ANGLE = 8, CF_GET_STARTING_POS = 10, CF_GET_STARTING_ANGLE = 11, CF_GET_SECONDS_PASSED = 12,
    CF_GET_SCALE = 24, CF_IS_TURNING = 26, CF_GET_LINE_OF_SIGHT = 27, CF_GET_CLOTHING_VALUE = 41, CF_SAME_FACTION = 42, CF_SAME_RACE = 43,
    CF_SAME_SEX = 44, CF_FACTION_RANK_DIFFERENCE = 60, CF_GET_ATTACKED = 63, CF_GET_LOCK_LEVEL = 65, CF_GET_QUEST_VARIABLE = 79, CF_GET_IS_ALERTED = 91,
    CF_PLAYER_CONTROLS_DISABLED = 98, CF_GET_HEADING_ANGLE = 99, CF_IS_TORCH_OUT = 102, CF_IS_SHIELD_OUT = 103,
    CF_GET_WEAPON_ANIM_TYPE = 108, CF_IS_WEAPON_SKILL_TYPE = 109, CF_GET_CURRENT_AI_PACKAGE = 110, CF_IS_INTIMIDATED = 116,
    CF_IS_GREETING_PLAYER = 123, CF_HAS_BEEN_EATEN = 127, CF_GET_STAMINA_PERCENT = 128, CF_SAME_FACTION_PC = 133, CF_SAME_RACE_PC = 134,
    CF_SAME_SEX_PC = 135, CF_IS_IN_MY_OWNED_CELL = 146, CF_GET_WEATHER_PERCENT = 148, CF_GET_IS_CRIME_FACTION = 152,
    CF_IS_CURRENT_FURNITURE_REF = 162, CF_IS_CURRENT_FURNITURE_OBJ = 163, CF_IS_PC_A_MURDERER = 176, CF_HAS_SAME_EDITOR_LOC_AS_REF = 180,
    CF_GET_PC_EXPELLED = 193, CF_GET_PC_FACTION_MURDER = 195, CF_GET_PC_ENEMY_OF_FACTION = 197, CF_GET_PC_FACTION_ATTACK = 199,
    CF_GET_DEFAULT_OPEN = 215, CF_GET_IS_CLASS_DEFAULT = 228, CF_GET_IN_CELL_PARAM = 230, CF_GET_UNCONSCIOUS = 242, CF_GET_RESTRAINED = 244,
    CF_GET_IS_USED_ITEM = 246, CF_GET_IS_USED_ITEM_TYPE = 247, CF_GET_IS_PLAYABLE_RACE = 254, CF_HAS_ASSOCIATION = 258,
    CF_HAS_FAMILY_RELATIONSHIP = 259, CF_HAS_PARENT_RELATIONSHIP = 261, CF_IS_CLOUDY = 267, CF_IS_OWNER = 278, CF_IS_CELL_OWNER = 280,
    CF_IS_RUNNING = 287, CF_GET_PC_MISC_STAT = 312, CF_GET_COMBAT_STATE = 323, CF_GET_WITHIN_PACKAGE_LOCATION = 325,
    CF_GET_IGNORE_FRIENDLY_HITS = 338, CF_GET_TIME_DEAD = 361, CF_GET_STOLEN_VALUE_NO_CRIME = 366, CF_GET_STOLEN_VALUE = 373,
    CF_HAS_SHOUT = 378, CF_GET_HAS_NOTE = 381, CF_IS_WEAPON_IN_LIST = 398, CF_GET_FACTION_COMBAT_REACTION = 410,
    CF_IS_SCENE_PACKAGE_RUNNING = 429, CF_GET_IS_OBJECT_TYPE = 432, CF_GET_DIALOGUE_EMOTION = 434, CF_GET_DIALOGUE_EMOTION_VALUE = 435,
    CF_GET_GRAPH_VARIABLE_FLOAT = 447, CF_GET_PLAYER_TEAMMATE_COUNT = 454, CF_GET_ACTOR_CRIME_PLAYER_ENEMY = 458, CF_IS_PLAYER_GRABBED_REF = 463,
    CF_GET_KEYWORD_ITEM_COUNT = 465, CF_GET_IS_USED_ITEM_EQUIP_TYPE = 479, CF_IS_CARRYABLE = 487, CF_PLAYER_KNOWS = 493,
    CF_GET_PERMANENT_ACTOR_VALUE = 494, CF_GET_IS_LOCK_BROKEN = 519, CF_IS_IN_CRITICAL_STAGE = 528, CF_GET_INFAMY = 533,
    CF_GET_INFAMY_VIOLENT = 534, CF_GET_INFAMY_NON_VIOLENT = 535, CF_HAS_EQUIPPED_SPELL = 570, CF_GET_CURRENT_DELIVERY_TYPE = 572,
    CF_IS_CLOSER_TO_A_THAN_B = 577, CF_GET_RELATIVE_ANGLE = 584, CF_IS_CURRENT_SPELL = 595, CF_GET_EQUIPPED_ITEM_TYPE = 597,
    CF_IS_WARD_STATE = 602, CF_GET_KEYWORD_DATA_FOR_ALIAS = 608, CF_IS_NULL_PACKAGE_DATA = 611, CF_GET_NUMERIC_PACKAGE_DATA = 612,
    CF_GET_HIGHEST_RELATIONSHIP_RANK = 615, CF_GET_LOWEST_RELATIONSHIP_RANK = 616, CF_HAS_ASSOCIATION_ANY = 617, CF_HAS_FAMILY_ANY = 618,
    CF_IS_LOCATION_LOADED = 625, CF_IS_LOC_ALIAS_LOADED = 626, CF_HAS_TWO_HANDED = 636, CF_GET_WITHIN_DISTANCE = 639,
    CF_GET_GRAPH_VARIABLE_INT = 675, CF_WORN_HAS_KEYWORD = 682, CF_GET_NO_BLEEDOUT_RECOVERY = 694, CF_GET_SHOULD_HELP = 705,
    CF_IS_IGNORING_COMBAT = 710, CF_IS_UNDEAD = 715, CF_GET_REAL_HOURS_PASSED = 716, CF_IS_UNLOCKED_DOOR = 718, CF_IS_HOSTILE_TO_ACTOR = 719,
    CF_GET_TARGET_HEIGHT = 720, CF_IS_POISON = 721, CF_WORN_APPAREL_HAS_KEYWORD_COUNT = 722, CF_GET_ITEM_HEALTH_PERCENT = 723,
    CF_DOES_NOT_EXIST = 726, CF_GET_CRIME = 122, CF_IS_WARNING_ABOUT = 262,
    /* live state (quest_live.c), packages, spells */
    CF_MENU_MODE = 36, CF_GET_KNOCKED_STATE = 107, CF_IS_WAITING = 111, CF_IS_PC_SLEEPING = 175, CF_IS_TIME_PASSING = 265, CF_IS_HORSE_STOLEN = 282,
    CF_IS_ACTOR_USING_A_TORCH = 306, CF_GET_TOTAL_PERSUASION_NUMBER = 315, CF_IS_FLEEING = 329, CF_IS_TALKING_ACTIVATOR_ACTOR = 370,
    CF_IS_KILLER_OBJECT = 409, CF_GET_GROUP_TARGET_COUNT = 416, CF_IS_LAST_IDLE_PLAYED = 450, CF_GET_LAST_HIT_CRITICAL = 508,
    CF_GET_ACTORS_IN_HIGH = 554, CF_GET_CURRENT_CASTING_TYPE = 571, CF_IS_DUAL_CASTING = 627, CF_GET_LAST_BUMP_DIRECTION = 642,
    CF_EP_TEMPERING_ITEM_IS_ENCHANTED = 659, CF_EP_TEMPERING_ITEM_HAS_KEYWORD = 660, CF_IS_ATTACKING = 672, CF_IS_POWER_ATTACKING = 673,
    CF_EP_MAGIC_SPELL_HAS_KEYWORD = 693, CF_EP_MAGIC_SPELL_HAS_SKILL = 696, CF_IS_STAGGERED = 701, CF_IS_RECOILING = 702, CF_IS_PATHING = 704,
    CF_GET_COMBAT_GROUP_MEMBER_COUNT = 709, CF_SPELL_HAS_CASTING_PERK = 713, CF_IS_BEING_RIDDEN = 714,
    CF_GET_KNOCK_STATE_ENUM = 725, CF_IS_ON_FLYING_MOUNT = 730, CF_CAN_FLY_HERE = 731, CF_IS_FLYING_MOUNT_PATROL_QUEUED = 732, CF_IS_FLYING_MOUNT_FAST_TRAVELLING = 733,
    CF_GET_ALARMED = 61, CF_GET_WALK_SPEED = 142, CF_GET_TRESPASS_WARNING_LEVEL = 144, CF_GET_VAMPIRE_FEED = 226, CF_GET_CANNIBAL = 227,
    CF_GET_PAIRED_ANIMATION = 313, CF_IS_PLAYER_MOVING_INTO_NEW_SPACE = 358, CF_IS_PC_1ST_PERSON = 391, CF_GET_VELOCITY = 446,
    CF_GET_DAYS_IN_JAIL = 499, CF_EP_MAKING_POISON = 500, CF_EP_EFFECT_HAS_KEYWORD = 501, CF_GET_MOVEMENT_DIRECTION = 589,
    CF_IS_FURNITURE_ANIM_TYPE = 613, CF_GET_PATHING_TARGET_ANGLE = 620, CF_GET_PATHING_TARGET_SPEED = 621,
    CF_GET_PATHING_TARGET_SPEED_ANGLE = 622, CF_GET_MOVEMENT_SPEED = 623, CF_IS_IN_FRIEND_STATE_WITH_PLAYER = 638,
    CF_IS_IN_FURNITURE_STATE = 644, CF_IS_LAST_HOSTILE_ACTOR = 674, CF_EP_IS_ADVANCE_SKILL = 681, CF_GET_PATHING_CURRENT_SPEED = 683,
    CF_GET_PATHING_CURRENT_SPEED_ANGLE = 684, CF_EP_ADVANCE_OBJECT_HAS_KEYWORD = 691, CF_EP_IS_ADVANCE_ACTION = 692,
    CF_EP_IS_ATTACK_TYPE = 697, CF_HAS_BOUND_WEAPON_EQUIPPED = 706, CF_EFFECT_WAS_DUAL_CAST = 724, CF_IS_WIN32 = 521
};
/* What TESV.exe's function leaves as its result when its subject is missing or nothing of the kind has happened, by
 * index ('.' = not a condition function). Live state none of the module's data tells (animation, combat moves, VATS, the
 * perk entry point being worked out ...) is this unless OskQuestWorldFns.condition answers. */
static const char kCondDefault[] =
    "00...00.0.000.0...0.....0000....0..00..0.0000000000..0..0.000000000000000000.0.000..0......0......00"
    ".000..0000000...000...00.0.0000000000....0000000000.000..0.0.000......0.0..00...000..0....0.00.0.0.0"
    "...0..........00...-...00000000....0.0....0.0.00000...00..00.0000000......0..00.0.0..00000.........."
    "0...000..00.0000..0.0..0.0.0.0..0.....00.............00...00000..0000.0.00.00.0..0........-0....-00."
    "..00...0000...000.........00.00.0.-0.0......0000000..00...00...0.0....0..0..00.0.......00..0.00-.0.0"
    "00.1....0....0.00000010000..0.0..000.......0...0..0.0.00....0000.00000000.0.00.00...0....0000.00000."
    "0000000.0.000000000000000000.00000.00000000.0000..000.0000.00...0.......0000-.0.00000......0000.0000"
    "00000000.000.0000.000000000...00000"; /* (the last: 734 IsOverEncumbered, the Special Edition's) */
int osk_q_cond_known(u32 func) { return func < sizeof kCondDefault - 1 && kCondDefault[func] != '.'; }

/* CTDA "Form Type" parameter (GetIsObjectType, GetIsUsedItemType): the Creation Kit's list, not the engine's form types. */
static int ck_form_type(u32 fourcc) {
    static const char k[][5] = {"ACTI", "ARMO", "BOOK", "CONT", "DOOR", "INGR", "LIGH", "MISC", "STAT", "GRAS", "TREE", "----", "WEAP",
                                "NPC_", "LVLN", "SPEL", "ENCH", "ALCH", "LVLI", "KEYM", "AMMO", "FLOR", "FURN", "SOUN", "LTEX", "CSTY",
                                "LSCR", "LVSP", "ANIO", "WATR", "IDLM", "EFSH", "PROJ", "TACT", "EXPL", "TXST", "DEBR"};
    for (u32 i = 0; i < OSK_ARRAY_COUNT(k); i++) if (!memcmp(k[i], &fourcc, 4)) return (int)i;
    return -1;
}
static u32 base_type(const OskQuestSys *qs, u32 subj) {
    if (!subj) return 0;
    if (subj == OSK_PLAYER_REF) return OSK_FOURCC('N', 'P', 'C', '_');
    const u32 base = osk_q_ref_base(qs, subj), t = osk_q_base_type(qs, base ? base : subj);
    if (t) return t;
    if (qs->t.door && osk_rec_find(qs->t.door, subj)) return OSK_FOURCC('D', 'O', 'O', 'R'); /* (data without 'BTYP') */
    return osk_q_traits_npc(qs, subj) ? OSK_FOURCC('N', 'P', 'C', '_') : 0;
}
static int is_actor(const OskQuestSys *qs, u32 ref) {
    if (ref == OSK_PLAYER_REF) return 1;
    if (!ref) return 0;
    const OskRecRefLoc *l = osk_q_refl(qs, ref);
    return l ? (l->flags & OSK_REFL_ACTOR) != 0 : npc_of(qs, ref) != NULL;
}
/* Race and sex as scripts changed them. */
u32 osk_q_race_of(OskQuestSys *qs, u32 ref) {
    const u32 *k = ref ? osk_q_kv(qs, KV_RACE, ref, 0, 0) : NULL;
    if (k && *k) return *k;
    if (ref == OSK_PLAYER_REF) return qs->cfg.player_race;
    const OskRecNpc *n = osk_q_traits_npc(qs, ref);
    return n ? n->race : 0;
}
static int sex_of(OskQuestSys *qs, u32 ref) {
    if (ref == OSK_PLAYER_REF) return qs->cfg.player_female != 0;
    const OskRecNpc *n = osk_q_traits_npc(qs, ref);
    return n ? (int)(n->acbs_flags & 1) : -1;
}
static u32 class_of(OskQuestSys *qs, u32 ref) {
    if (ref == OSK_PLAYER_REF) {
        const OskRecNpc *n = qs->t.npc ? (const OskRecNpc *)osk_rec_find(qs->t.npc, 7u) : NULL;
        return n ? n->klass : 0;
    }
    const OskRecNpc *n = osk_q_actor_npc_part(qs, ref, OSK_TPL_TRAITS);
    return n ? n->klass : 0;
}
/* Any faction of `a`'s base that `b` is in too. */
static int same_faction(OskQuestSys *qs, u32 a, u32 b) {
    const OskRecNpc *n = a == OSK_PLAYER_REF ? (qs->t.npc ? (const OskRecNpc *)osk_rec_find(qs->t.npc, 7u) : NULL)
                                             : osk_q_actor_npc_part(qs, a, OSK_TPL_FACTIONS);
    const u32 *e = n ? osk_q_list(qs->t.npc, n->factions, 2) : NULL;
    for (u32 i = 0; e && i < n->factions.count; i++)
        if (osk_q_faction_rank(qs, a, e[2 * i]) >= 0 && osk_q_faction_rank(qs, b, e[2 * i]) >= 0) return 1;
    return 0;
}
static int same_space(const OskQuestSys *qs, u32 a, u32 b, f32 pa[3], f32 ra[3], f32 pb[3]) {
    u32 wa = 0, wb = 0, ca = 0, cb = 0;
    if (!a || !b || !osk_q_ref_loc(qs, a, pa, ra, &wa, &ca) || !osk_q_ref_loc(qs, b, pb, NULL, &wb, &cb)) return 0;
    return (ca || cb) ? ca == cb : !(wa && wb && wa != wb);
}
f32 osk_q_heading(const OskQuestSys *qs, u32 a, u32 b) { /* degrees `a` has to turn to face `b`: -180 .. 180 */
    f32 pa[3], pb[3], ra[3] = {0.f, 0.f, 0.f};
    if (!a || !b || !osk_q_ref_loc(qs, a, pa, ra, NULL, NULL) || !osk_q_ref_loc(qs, b, pb, NULL, NULL, NULL)) return 0.f;
    f32 d = (atan2f(pb[0] - pa[0], pb[1] - pa[1]) - ra[2]) * 57.29578f;
    d = fmodf(d, 360.f);
    return d > 180.f ? d - 360.f : d < -180.f ? d + 360.f : d;
}
int osk_q_los(OskQuestSys *qs, u32 from, u32 to) { /* `from` sees `to`: the game's ray, else near in the same space */
    if (!from || !to || osk_quest_ref_disabled(qs, to)) return 0;
    const int r = qs->wf.has_los ? qs->wf.has_los(qs->wf.user, from, to) : -1;
    if (r >= 0) return r;
    f32 a[3], b[3];
    return same_space(qs, from, to, a, NULL, b) && dist3(a, b) < 3000.f;
}
static const AiActor *ai_of(const OskQuestSys *qs, u32 ref) {
    for (u32 i = 0; ref && i < OSK_Q_AI_MAX; i++) if (qs->ai_ref[i] == ref) return &qs->ai[i];
    return NULL;
}
static int ask(OskQuestSys *qs, int what, u32 ref, u32 a, u32 b, const char *s, f32 *v) {
    return qs->cb.query && qs->cb.query(qs->cb.user, what, ref, a, b, s, v);
}
static u32 ask_form(OskQuestSys *qs, int what, u32 ref, u32 a) { /* a form: its bits in the answer */
    f32 v = 0.f;
    u32 f = 0;
    if (ask(qs, what, ref, a, 0, NULL, &v)) memcpy(&f, &v, 4);
    return f;
}
/* The furniture an actor uses: the game's answer, else its package's. */
u32 osk_q_furniture_of(OskQuestSys *qs, u32 ref) {
    const u32 f = ask_form(qs, OSK_QASK_FURNITURE, ref, 0);
    if (f) return f;
    if (ref == OSK_PLAYER_REF) return qs->player_seat;
    const AiActor *a = ai_of(qs, ref);
    return a && a->used && (a->proc == OSK_AIPROC_SIT || a->proc == OSK_AIPROC_SLEEP || a->proc == OSK_AIPROC_USE_IDLE_MARKER) ? a->target : 0;
}
static f32 numeric_input(const OskRecPkaiInput *in) {
    f32 f = 0.f;
    if (!in) return 0.f;
    if (in->kind == OSK_AIIN_BOOL) return (f32)(in->a != 0);
    if (in->kind == OSK_AIIN_INT) return (f32)(s32)in->a;
    if (in->kind == OSK_AIIN_FLOAT || in->kind == OSK_AIIN_OBJECT_LIST) memcpy(&f, &in->a, 4);
    return f;
}
/* The subject is inside a package's location input (its radius; "in cell", "at package location" ...). */
static int in_package_location(OskQuestSys *qs, u32 subj, u32 actor, u32 index) {
    u32 quest = 0;
    const OskRecPkaiInput *in = pkg_input(qs, actor, index, &quest);
    if (!in || in->kind != OSK_AIIN_LOCATION || !subj) return 0;
    u32 at = 0;
    switch (in->sub) {
    case OSK_PLOC_NEAR_REF: at = in->a; break;
    case OSK_PLOC_IN_CELL: { u32 cell = 0; osk_q_ref_loc(qs, subj, NULL, NULL, NULL, &cell); return cell && cell == in->a; }
    case OSK_PLOC_NEAR_SELF: at = actor; break;
    case OSK_PLOC_NEAR_LINKED_REF: {
        const OskRecRefLoc *l = osk_q_refl(qs, actor);
        const u32 *e = l ? osk_rec_list(qs->t.refl, l->linked, 2) : NULL;
        for (u32 i = 0; e && i < l->linked.count && !at; i++) if (e[2 * i] == in->a) at = e[2 * i + 1];
        break;
    }
    case OSK_PLOC_ALIAS_REF: case OSK_PLOC_ALIAS_LOC: at = quest ? osk_quest_alias_ref(qs, quest, in->a) : 0; break;
    default: { /* the package's, the editor's: where the actor was placed */
        const OskRecRefLoc *l = osk_q_refl(qs, actor);
        f32 p[3];
        u32 w = 0, c = 0;
        if (!l || !osk_q_ref_loc(qs, subj, p, NULL, &w, &c) || (l->cell ? l->cell != c : c || (w && l->world && w != l->world))) return 0;
        return in->b <= 0 || dist3(p, l->pos) <= (f32)in->b;
    }
    }
    if (is_lctn(qs, at)) return loc_is_or_child(qs, ref_location(qs, subj), at);
    f32 a[3], b[3];
    return same_space(qs, subj, at, a, NULL, b) && dist3(a, b) <= (f32)in->b;
}
static f32 axis_of(const f32 p[3], u32 axis) { return axis >= 'X' && axis <= 'Z' ? p[axis - 'X'] : 0.f; }
static const char *cond_str(const OskQuestSys *qs, const OskRecCond *c) {
    if (c->str & OSK_AI_STR) return osk_q_aist(qs, c->str & ~OSK_AI_STR);
    return c->str ? osk_quest_strd(qs, c->str) : "";
}
u32 osk_q_hand_spell(OskQuestSys *qs, u32 actor, u32 source) { /* casting source 0 left, 1 right, 2 voice, 3 instant */
    f32 v = 0.f;
    if (actor == OSK_PLAYER_REF && source <= 2u && qs->cb.query && qs->cb.query(qs->cb.user, OSK_QASK_HAND_SPELL, actor, source, 0, NULL, &v)) { /* (what he has there himself) */
        u32 f;
        memcpy(&f, &v, sizeof f);
        return f;
    }
    if (source == 2) {
        const u32 sh = osk_quest_equipped_shout(qs, actor);
        if (sh) return sh;
    }
    const u32 *k = osk_q_kv(qs, KV_EQSPELL, actor, source + 1u, 0);
    return k ? *k : 0;
}
static const OskQuestSpellRow *spell_info(const OskQuestSys *qs, u32 form) {
    const OskQuestSpellFx *x = (const OskQuestSpellFx *)qs->t.sfx;
    const OskQuestSpellRow *r = x ? (const OskQuestSpellRow *)(x + 1) : NULL;
    u32 lo = 0, hi = x && form ? x->count : 0;
    while (lo < hi) {
        const u32 m = (lo + hi) / 2;
        if (r[m].form < form) lo = m + 1; else hi = m;
    }
    return x && form && lo < x->count && r[lo].form == form ? &r[lo] : NULL;
}
/* GetHighestRelationshipRank / GetLowestRelationshipRank: the records', and what scripts made of the player's */
static f32 extreme_rank(OskQuestSys *qs, u32 subj, int highest) {
    s32 best = 0;
    int any = 0;
    OskQuestRelation r;
    for (u32 i = 0; subj && i < 256 && osk_q_relation(qs, subj, 0, i, &r); i++, any = 1)
        if (!any || (highest ? r.rank > best : r.rank < best)) best = r.rank;
    const u32 *k = subj ? osk_q_kv(qs, KV_REL, subj, OSK_PLAYER_REF, 0) : NULL;
    if (k) {
        const s32 v = (s32)*k - 1000;
        if (!any || (highest ? v > best : v < best)) best = v;
    }
    return (f32)best;
}
static int spell_row(const OskQuestSys *qs, u32 form, OskRecSpel *out) {
    return form && qs->cb.form_row && qs->cb.form_row(qs->cb.user, OSK_FOURCC('S', 'P', 'E', 'L'), form, out, sizeof *out);
}
static u32 motion_of(OskQuestSys *qs, u32 ref) { const QLive *l = osk_q_live(qs, ref, OSK_QLIVE_MOTION); return l ? l->b : 0; }
#define fights osk_q_fights
/* Those who fight `subj`'s enemy with it, itself included. */
static u32 combat_group(OskQuestSys *qs, u32 subj) {
    const u32 enemy = fights(qs, subj);
    u32 n = enemy != 0;
    for (u32 i = 0; enemy && i < OSK_Q_AI_MAX; i++) n += qs->ai_ref[i] && qs->ai_ref[i] != subj && fights(qs, qs->ai_ref[i]) == enemy;
    return n;
}
static int magic_has_keyword(OskQuestSys *qs, u32 form, u32 kw) {
    const u32 *k = NULL;
    u32 n = 0;
    if (form && kw && osk_q_form_keywords_magic(qs, form, &k, &n)) for (u32 i = 0; i < n; i++) if (k[i] == kw) return 1;
    return 0;
}
static f32 turn360(f32 rad) { const f32 d = fmodf(rad * 57.29578f, 360.f); return d < 0.f ? d + 360.f : d; }
/* The way it goes from the way it faces, about `axis`: Z clockwise 0 .. 360 (90 = to its right), X up and down. */
static f32 move_angle(OskQuestSys *qs, u32 ref, const f32 v[3], u32 axis) {
    f32 r[3] = {0.f, 0.f, 0.f};
    const f32 h = sqrtf(v[0] * v[0] + v[1] * v[1]);
    if (h < 1.f && fabsf(v[2]) < 1.f) return 0.f;
    if (!osk_q_ref_loc(qs, ref, NULL, r, NULL, NULL)) return 0.f;
    if (axis == 'X') return turn360(atan2f(-v[2], h) - r[0]);
    return axis == 'Z' && h >= 1.f ? turn360(atan2f(v[0], v[1]) - r[2]) : 0.f;
}
/* How somebody uses furniture: 0 not at all, 1 sits, 2 lies, 4 leans (and what else an idle marker has one do). */
static u32 furniture_use(OskQuestSys *qs, u32 ref) {
    if (!osk_q_furniture_of(qs, ref)) return 0;
    const AiActor *a = ai_of(qs, ref);
    return !a || a->proc == OSK_AIPROC_SIT || a->proc == OSK_AIPROC_EAT ? 1 : a->proc == OSK_AIPROC_SLEEP ? 2 : a->proc == OSK_AIPROC_USE_IDLE_MARKER ? 4 : 1;
}
/* ---- the conditions with no case above. Always known for a condition function of the game. ---- */
static int parity_value(OskQuestSys *qs, const OskRecCond *c, u32 subj, const OskCondCtx *ctx, f32 *v) {
    const u32 func = c->func, quest = ctx ? ctx->quest : 0, p1 = c->param1, p2 = c->param2;
    const int use_alias = (c->flags & OSK_COND_F_USE_ALIASES) != 0, use_pack = (c->flags & OSK_COND_F_USE_PACKDATA) != 0;
    const u32 actor = ctx && ctx->subject ? ctx->subject : subj;
    if (!osk_q_cond_known(func)) return 0;
    /* run on a package data input the converter did not keep (it stores what procedures use): nothing to ask about */
    if (c->run_on == OSK_COND_RUN_PACKAGE_DATA && !subj && c->param3 >= 0 && !pkg_input(qs, ctx ? ctx->subject : 0, (u32)c->param3, NULL)) return 0;
#define RP(p) (use_alias ? alias_of(qs, quest, (p)) : use_pack ? pkg_ref(qs, actor, (p)) : (p))
#define RET(x) do { *v = (f32)(x); return 1; } while (0)
    switch (func) {
    /* what OskQuestWorldFns.condition did not know (things, people elsewhere, no world at all) */
    case OSK_CF_HAS_LOADED_3D: RET(subj && osk_q_ref_has_3d(qs, subj));
    case OSK_CF_GET_ACTOR_VALUE_PERCENT: case OSK_CF_GET_HEALTH_PERCENTAGE: {
        f32 cur = 0.f, base = 0.f;
        const int av = func == OSK_CF_GET_HEALTH_PERCENTAGE ? OSK_AV_IDX_HEALTH : (int)p1;
        if (!osk_quest_actor_value(qs, subj, av, 0, &cur) || !osk_quest_actor_value(qs, subj, av, 1, &base) || base <= 0.f) RET(1.f);
        RET(cur / base);
    }
    case OSK_CF_IS_WEAPON_OUT: RET((osk_quest_actor_state(qs, subj) & (OSK_QAS_WEAPON_DRAWN | OSK_QAS_WEAPON_SHEATHED)) == OSK_QAS_WEAPON_DRAWN);
    case OSK_CF_IS_SNEAKING: RET(osk_q_ai_sneaks(qs, subj));
    case OSK_CF_GET_DETECTED: RET(osk_q_detects(qs, subj, RP(p1)));
    case CF_GET_POS: case CF_GET_ANGLE: {
        f32 p[3] = {0.f, 0.f, 0.f}, r[3] = {0.f, 0.f, 0.f};
        osk_q_ref_loc(qs, subj, p, r, NULL, NULL);
        RET(func == CF_GET_POS ? axis_of(p, p1) : axis_of(r, p1) * 57.29578f);
    }
    case CF_GET_STARTING_POS: case CF_GET_STARTING_ANGLE: {
        const OskRecRefLoc *l = osk_q_refl(qs, subj);
        RET(!l ? 0.f : func == CF_GET_STARTING_POS ? axis_of(l->pos, p1) : axis_of(l->rot, p1) * 57.29578f);
    }
    case CF_GET_SCALE: RET(subj ? osk_quest_ref_scale(qs, subj) : 0.f);
    case CF_GET_LINE_OF_SIGHT: RET(osk_q_los(qs, subj, RP(p1)));
    case CF_GET_CLOTHING_VALUE: { /* the worth of what it wears, 100 at most */
        if (subj == OSK_PLAYER_REF && !qs->cb.query) return 0;
        f32 sum = 0.f;
        OskRecItem it;
        for (u32 s = 30; subj && s < 62; s++) {
            const u32 a = ask_form(qs, OSK_QASK_WORN_IN_SLOT, subj, s);
            if (a && osk_q_item_row(qs, a, &it, NULL)) sum += (f32)it.value;
        }
        RET(sum > 100.f ? 100.f : sum);
    }
    case CF_SAME_FACTION: case CF_SAME_FACTION_PC: {
        const u32 o = func == CF_SAME_FACTION ? RP(p1) : OSK_PLAYER_REF;
        RET(is_actor(qs, subj) && o && same_faction(qs, subj, o));
    }
    case CF_SAME_RACE: case CF_SAME_RACE_PC: {
        const u32 o = func == CF_SAME_RACE ? RP(p1) : OSK_PLAYER_REF, r = is_actor(qs, subj) ? osk_q_race_of(qs, subj) : 0;
        RET(r && o && osk_q_race_of(qs, o) == r);
    }
    case CF_SAME_SEX: case CF_SAME_SEX_PC: {
        const u32 o = func == CF_SAME_SEX ? RP(p1) : OSK_PLAYER_REF;
        const int s = is_actor(qs, subj) ? sex_of(qs, subj) : -1;
        RET(s >= 0 && o && sex_of(qs, o) == s);
    }
    case CF_FACTION_RANK_DIFFERENCE: { /* (Faction, Actor): 0 when either is no member */
        const u32 o = RP(p2);
        const int a = subj ? osk_q_faction_rank(qs, subj, p1) : -2, b = o ? osk_q_faction_rank(qs, o, p1) : -2;
        RET(a < 0 || b < 0 ? 0 : a - b);
    }
    case CF_GET_LOCK_LEVEL: {
        s32 l = 0;
        osk_quest_ref_lock(qs, subj, &l);
        RET(l);
    }
    case CF_GET_IS_ALERTED: RET((osk_quest_actor_state(qs, subj) & OSK_QAS_ALERT) != 0);
    case CF_PLAYER_CONTROLS_DISABLED: { /* (movement, fighting, POV, looking, sneaking, menu, activate, journal): any of those asked for;
                                         * the record keeps the first two parameters */
        const u32 k = (p1 ? 1u << 0 : 0u) | (p2 ? 1u << 1 : 0u);
        RET(k ? (qs->player_controls & k) != 0 : qs->player_controls != 0);
    }
    case CF_GET_HEADING_ANGLE: RET(is_actor(qs, subj) ? osk_q_heading(qs, subj, RP(p1)) : 0.f);
    case CF_IS_TORCH_OUT: RET(osk_q_equipped_type(qs, subj, 0) == 11);
    case CF_IS_SHIELD_OUT: RET(osk_q_equipped_type(qs, subj, 0) == 10);
    case CF_GET_WEAPON_ANIM_TYPE: {
        const s32 t = is_actor(qs, subj) ? osk_q_equipped_type(qs, subj, 1) : 0;
        RET(t > 0 && t != 9 && t != 10 && t != 11 ? t : 0);
    }
    case CF_IS_WEAPON_SKILL_TYPE: {
        OskRecWeap w;
        const u32 r = osk_q_ref_base(qs, subj), b = r ? r : subj; /* (Backstab asks the weapon's form itself) */
        RET(qs->cb.form_row && b && osk_q_fdir(qs, b) == OSK_FOURCC('W', 'E', 'A', 'P') &&
            qs->cb.form_row(qs->cb.user, OSK_FOURCC('W', 'E', 'A', 'P'), b, &w, sizeof w) && w.skill == (s32)p1);
    }
    case CF_GET_CURRENT_AI_PACKAGE: { /* the type of package it runs (PKDT; 18 = a package of the template system) */
        const u32 pkg = subj ? osk_quest_ai_current_package(qs, subj) : 0;
        RET(pkg ? 18 : 0);
    }
    case CF_IS_INTIMIDATED: RET(osk_q_speech_state(qs, subj, 2));
    case CF_IS_GREETING_PLAYER: RET(osk_q_ai_greeting(qs, subj));
    case CF_HAS_BEEN_EATEN: RET((osk_quest_actor_state(qs, subj) & OSK_QAS_EATEN) != 0);
    case CF_GET_STAMINA_PERCENT: {
        f32 a = 0.f, b = 0.f;
        RET(is_actor(qs, subj) && osk_quest_actor_value(qs, subj, OSK_AV_IDX_STAMINA, 0, &a) &&
            osk_quest_actor_value(qs, subj, OSK_AV_IDX_STAMINA, 1, &b) && b > 0.f ? a / b : 0.f);
    }
    case CF_IS_IN_MY_OWNED_CELL: {
        u32 cell = 0, o = 0;
        osk_q_ref_loc(qs, subj, NULL, NULL, NULL, &cell);
        RET(cell && osk_quest_owner(qs, cell, &o) && o && (o == osk_q_ref_base(qs, subj) || osk_q_faction_rank(qs, subj, o) >= 0));
    }
    case CF_GET_WEATHER_PERCENT: { f32 f = 1.f; ask(qs, OSK_QASK_WEATHER_TRANSITION, 0, 0, 0, NULL, &f); RET(f); }
    case CF_IS_CLOUDY: { const u32 w = ask_form(qs, OSK_QASK_WEATHER, 0, 0); RET(w && qs->cb.weather_class && qs->cb.weather_class(qs->cb.user, w) == 1); }
    case CF_GET_IS_CRIME_FACTION: RET(p1 && is_actor(qs, subj) && osk_q_crime_faction(qs, subj) == p1);
    case CF_IS_CURRENT_FURNITURE_REF: { const u32 o = RP(p1); RET(o && osk_q_furniture_of(qs, subj) == o); }
    case CF_IS_CURRENT_FURNITURE_OBJ: { const u32 o = osk_q_furniture_of(qs, subj); RET(o && p1 && osk_q_ref_base(qs, o) == p1); }
    case CF_IS_PC_A_MURDERER: RET(osk_stat_get("Murders") > 0);
    case CF_HAS_SAME_EDITOR_LOC_AS_REF: {
        const u32 o = RP(p1), a = osk_q_loc_up_kw(qs, is_lctn(qs, subj) ? subj : editor_location(qs, subj), p2);
        RET(o && a && a == osk_q_loc_up_kw(qs, is_lctn(qs, o) ? o : editor_location(qs, o), p2));
    }
    case CF_GET_PC_EXPELLED: RET(osk_q_faction_stat(qs, p1, OSK_QC_EXPELLED) != 0);
    case CF_GET_PC_FACTION_MURDER: RET(osk_q_faction_stat(qs, p1, OSK_QC_MURDER) != 0);
    case CF_GET_PC_ENEMY_OF_FACTION: RET(p1 && (osk_q_is_player_enemy(qs, p1) || osk_q_faction_reaction(qs, p1, OSK_PLAYER_FACTION) == 1));
    case CF_GET_PC_FACTION_ATTACK: RET(osk_q_faction_stat(qs, p1, OSK_QC_ATTACK) != 0);
    case CF_GET_DEFAULT_OPEN: RET(subj && qs->t.drop && osk_rec_find(qs->t.drop, subj) != NULL);
    case CF_GET_IS_CLASS_DEFAULT: RET(p1 && class_of(qs, OSK_PLAYER_REF) == p1);
    case CF_GET_IN_CELL_PARAM: { u32 cell = 0; const u32 o = RP(p2); osk_q_ref_loc(qs, o, NULL, NULL, NULL, &cell); RET(o && p1 && cell == p1); }
    case CF_GET_UNCONSCIOUS: RET((osk_quest_actor_state(qs, subj) & OSK_QAS_UNCONSCIOUS) != 0);
    case CF_GET_RESTRAINED: RET(subj && osk_quest_actor_restrained(qs, subj));
    case CF_GET_IS_USED_ITEM: {
        const u32 b = osk_q_ref_base(qs, subj), f = b ? b : subj;
        RET(f && p1 && (f == p1 || (is_flst(qs, p1) && osk_q_form_in_list(qs, p1, f))));
    }
    case CF_GET_IS_USED_ITEM_TYPE: case CF_GET_IS_OBJECT_TYPE: { const u32 t = base_type(qs, subj); RET(t && ck_form_type(t) == (int)p1); }
    case CF_GET_IS_PLAYABLE_RACE: {
        const OskRecRace *r = qs->t.race && is_actor(qs, subj) ? (const OskRecRace *)osk_rec_find(qs->t.race, osk_q_race_of(qs, subj)) : NULL;
        RET(r && (r->flags & 1u));
    }
    case CF_HAS_ASSOCIATION: case CF_HAS_FAMILY_RELATIONSHIP: case CF_HAS_PARENT_RELATIONSHIP: {
        if (!qs->cb.relationship) return 0; /* no relationship records here: not known, rather than "no" */
        OskQuestRelation r;
        const u32 o = RP(p1);
        if (!subj || !o || !osk_q_relation(qs, subj, o, 0, &r)) RET(0);
        RET(func == CF_HAS_ASSOCIATION ? r.assoc && r.assoc == p2 : func == CF_HAS_FAMILY_RELATIONSHIP ? r.family != 0 : r.family && r.parent);
    }
    case CF_HAS_ASSOCIATION_ANY: case CF_HAS_FAMILY_ANY: {
        if (!qs->cb.relationship) return 0;
        OskQuestRelation r;
        for (u32 i = 0; subj && i < 256 && osk_q_relation(qs, subj, 0, i, &r); i++)
            if (func == CF_HAS_ASSOCIATION_ANY ? r.assoc && r.assoc == p1 : r.family != 0) RET(1);
        RET(0);
    }
    case CF_GET_HIGHEST_RELATIONSHIP_RANK: case CF_GET_LOWEST_RELATIONSHIP_RANK:
        if (!qs->cb.relationship) return 0;
        RET(is_actor(qs, subj) ? extreme_rank(qs, subj, func == CF_GET_HIGHEST_RELATIONSHIP_RANK) : 0.f);
    case CF_IS_OWNER: case CF_IS_CELL_OWNER: {
        u32 o = 0;
        const u32 of = func == CF_IS_OWNER ? subj : p1, who = func == CF_IS_OWNER ? p1 : p2;
        if (!of || !osk_quest_owner(qs, of, &o)) {
            u32 cell = 0; /* a thing nobody owns itself is its cell's owner's */
            if (func == CF_IS_CELL_OWNER || !osk_q_ref_loc(qs, of, NULL, NULL, NULL, &cell) || !cell || !osk_quest_owner(qs, cell, &o)) RET(0);
        }
        RET(o && o == (who ? who : 7u));
    }
    case CF_IS_RUNNING: { const AiActor *a = ai_of(qs, subj); RET(a && a->moving && a->speed >= 2); }
    case CF_GET_PC_MISC_STAT: { const char *n; s32 s = 0; osk_stat_at(p1, &n, &s); RET(s); }
    case CF_GET_COMBAT_STATE: RET(fights(qs, subj) != 0); /* 0 no combat, 1 fighting, 2 searching */
    /* quest_ai.osk has the inputs the package's procedures use; one that only conditions use is not in it: not known */
    case CF_GET_WITHIN_PACKAGE_LOCATION: {
        const OskRecPkaiInput *in = pkg_input(qs, actor, p1, NULL);
        if (!in) return 0;
        if (in_package_location(qs, subj, actor, p1)) RET(1);
        /* The AI's Travel walks to where a moving target stood when it set out, and a sequence that fails its next
         * step is not tried again: the greeting of a courier whose player walked on would never come. So "am I near
         * them" is only answered yes; otherwise it is not known and passes. */
        if (subj == actor && in->kind == OSK_AIIN_LOCATION && in->sub == OSK_PLOC_NEAR_REF && is_actor(qs, in->a)) return 0;
        RET(0);
    }
    case CF_IS_NULL_PACKAGE_DATA: {
        const OskRecPkaiInput *in = pkg_input(qs, actor, p1, NULL);
        if (!in) return 0;
        const int form = (in->kind == OSK_AIIN_SINGLE_REF || in->kind == OSK_AIIN_TARGET_SELECTOR);
        RET(in->kind == OSK_AIIN_NONE || (form && in->sub != OSK_AITGT_OBJECT_TYPE && in->sub != OSK_AITGT_OBJECT_ID && !pkg_ref(qs, actor, p1)) ||
            (in->kind == OSK_AIIN_TOPIC && !in->a));
    }
    case CF_GET_NUMERIC_PACKAGE_DATA: {
        const OskRecPkaiInput *in = pkg_input(qs, actor, p1, NULL);
        if (!in || in->kind == OSK_AIIN_NONE) return 0;
        RET(numeric_input(in));
    }
    case CF_GET_IGNORE_FRIENDLY_HITS: { const RefState *r = subj ? osk_q_ref(qs, subj, 0) : NULL; RET(r && (r->flags & RS_IGNORE_FRIEND)); }
    case CF_GET_TIME_DEAD: { /* hours */
        const u32 m = is_actor(qs, subj) && ref_dead(qs, subj) ? osk_q_x(qs, subj, OSK_QX_DEATH_MINUTE) : 0;
        const f32 h = m ? (f32)(qs->game_days * 24.0 - (double)(m - 1) / 60.0) : 0.f;
        RET(h > 0.f ? h : 0.f);
    }
    case CF_GET_STOLEN_VALUE_NO_CRIME: RET(osk_q_faction_stat(qs, p1, OSK_QC_STOLEN_NOCRIME));
    case CF_GET_STOLEN_VALUE: RET(osk_q_faction_stat(qs, p1, OSK_QC_STOLEN));
    case CF_HAS_SHOUT: RET(subj && p1 && osk_quest_has_spell(qs, subj, p1));
    case CF_GET_HAS_NOTE: RET(p1 && osk_q_item_count(qs, OSK_PLAYER_REF, p1) > 0);
    case CF_IS_WEAPON_IN_LIST: { const u32 w = is_actor(qs, subj) ? osk_q_worn_item(qs, subj, 0, OSK_FOURCC('W', 'E', 'A', 'P')) : 0; RET(w && osk_q_form_in_list(qs, p1, w)); }
    case CF_GET_FACTION_COMBAT_REACTION: RET(p1 && p2 ? osk_q_faction_reaction(qs, p1, p2) : 0);
    case CF_IS_SCENE_PACKAGE_RUNNING: { const AiActor *a = ai_of(qs, subj); RET(a && a->pkg && a->src == AI_SRC_SCENE && !a->done); }
    case CF_GET_DIALOGUE_EMOTION: case CF_GET_DIALOGUE_EMOTION_VALUE: {
        int type = -1, value = 0;
        osk_quest_line_emotion(qs, subj, &type, &value);
        RET(func == CF_GET_DIALOGUE_EMOTION ? type : type < 0 ? 0 : value);
    }
    case CF_GET_GRAPH_VARIABLE_FLOAT: case CF_GET_GRAPH_VARIABLE_INT: {
        const f32 f = osk_q_graph_variable(qs, subj, cond_str(qs, c), func == CF_GET_GRAPH_VARIABLE_INT);
        RET(func == CF_GET_GRAPH_VARIABLE_INT ? (f32)(s32)f : f);
    }
    case CF_GET_PLAYER_TEAMMATE_COUNT: {
        u32 n = 0, a;
        for (u32 i = osk_q_kv_next(qs, 0, KV_TEAMMATE); i < qs->kv_cap; i = osk_q_kv_next(qs, i + 1, KV_TEAMMATE)) n += qs->kv[i].kind && osk_q_kv_slot_a0(&qs->kv[i], KV_TEAMMATE, &a) && qs->kv[i].val;
        RET(n);
    }
    case CF_GET_ACTOR_CRIME_PLAYER_ENEMY: {
        const u32 f = is_actor(qs, subj) ? osk_q_crime_faction(qs, subj) : 0;
        RET(f && (osk_q_is_player_enemy(qs, f) || osk_q_bounty(qs, f, 0) + osk_q_bounty(qs, f, 1) > 0));
    }
    case CF_IS_PLAYER_GRABBED_REF: { const u32 o = RP(p1); RET(o && ask_form(qs, OSK_QASK_GRABBED_REF, 0, 0) == o); }
    case CF_GET_KEYWORD_ITEM_COUNT: {
        s32 n = 0;
        for (u32 i = osk_q_kv_next(qs, 0, KV_ITEM); subj && i < qs->kv_cap; i = osk_q_kv_next(qs, i + 1, KV_ITEM)) {
            u32 item = 0;
            if (qs->kv[i].kind && osk_q_kv_slot_ab(&qs->kv[i], KV_ITEM, subj, &item) && (s32)qs->kv[i].val > 0 && osk_q_item_has_keyword(qs, item, p1) > 0)
                n += (s32)qs->kv[i].val;
        }
        RET(n);
    }
    case CF_GET_IS_USED_ITEM_EQUIP_TYPE: {
        OskRecWeap w;
        const u32 b = osk_q_ref_base(qs, subj), f = b ? b : subj;
        RET(p1 && qs->cb.form_row && osk_q_fdir(qs, f) == OSK_FOURCC('W', 'E', 'A', 'P') &&
            qs->cb.form_row(qs->cb.user, OSK_FOURCC('W', 'E', 'A', 'P'), f, &w, sizeof w) && w.equip_type == p1);
    }
    case CF_IS_CARRYABLE: RET(subj && osk_q_item_row(qs, osk_q_ref_base(qs, subj), NULL, NULL));
    case CF_PLAYER_KNOWS: { const u32 *k = p1 ? osk_q_kv(qs, KV_WORD, p1, 0, 0) : NULL; RET(k && *k); }
    case CF_GET_PERMANENT_ACTOR_VALUE: { f32 f = 0.f; if (is_actor(qs, subj)) osk_quest_actor_value(qs, subj, (int)p1, 1, &f); RET(f); }
    case CF_GET_IS_LOCK_BROKEN: { const RefState *r = subj ? osk_q_ref(qs, subj, 0) : NULL; RET(r && (r->flags & RS_LOCK_BROKEN)); }
    case CF_IS_WIN32: RET(1); /* as Debug.GetPlatformName says: the data is the PC game's */
    case CF_IS_IN_CRITICAL_STAGE: RET(subj && osk_q_x(qs, subj, OSK_QX_CRITICAL) == p1);
    case CF_GET_INFAMY: case CF_GET_INFAMY_VIOLENT: case CF_GET_INFAMY_NON_VIOLENT: {
        const u32 f = p1 ? p1 : is_actor(qs, subj) ? osk_q_crime_faction(qs, subj) : 0;
        const s32 all = osk_q_faction_stat(qs, f, OSK_QC_INFAMY), vi = osk_q_faction_stat(qs, f, OSK_QC_INFAMY_VIOLENT);
        RET(func == CF_GET_INFAMY ? all + vi : func == CF_GET_INFAMY_VIOLENT ? vi : all);
    }
    case CF_HAS_EQUIPPED_SPELL: RET(subj && osk_q_hand_spell(qs, subj, p1) != 0);
    case CF_GET_CURRENT_DELIVERY_TYPE: { const OskQuestSpellRow *r = spell_info(qs, subj ? osk_q_hand_spell(qs, subj, p1) : 0); RET(r ? r->delivery : 0); }
    case CF_IS_CURRENT_SPELL: RET(subj && p1 && osk_q_hand_spell(qs, subj, p2) == p1);
    case CF_IS_CLOSER_TO_A_THAN_B: {
        f32 p[3], a[3], b[3];
        const u32 ra = RP(p1), rb = RP(p2);
        RET(subj && ra && rb && osk_q_ref_loc(qs, subj, p, NULL, NULL, NULL) && osk_q_ref_loc(qs, ra, a, NULL, NULL, NULL) &&
            osk_q_ref_loc(qs, rb, b, NULL, NULL, NULL) && dist3(p, a) < dist3(p, b));
    }
    case CF_GET_RELATIVE_ANGLE: {
        f32 a[3] = {0.f, 0.f, 0.f}, b[3] = {0.f, 0.f, 0.f};
        const u32 o = RP(p1);
        if (!subj || !o || !osk_q_ref_loc(qs, subj, NULL, a, NULL, NULL) || !osk_q_ref_loc(qs, o, NULL, b, NULL, NULL)) RET(0);
        RET((axis_of(a, p2) - axis_of(b, p2)) * 57.29578f);
    }
    case CF_GET_EQUIPPED_ITEM_TYPE: RET(is_actor(qs, subj) ? osk_q_equipped_type(qs, subj, (int)p1) : 0);
    case CF_IS_WARD_STATE: RET((subj && osk_quest_ward_up(qs, subj) ? 1u : 0u) == p1); /* 0 none, 1 absorbing, 2 broken */
    case CF_GET_QUEST_VARIABLE: RET(0); /* TESV.exe 0x504620: 0 whatever it is asked (Winterhold's children at play, two lines of Jorleif's) */
    case CF_GET_KEYWORD_DATA_FOR_ALIAS: {
        const u32 l = alias_of(qs, quest, p1), *k = l ? osk_q_kv(qs, KV_LOCKW, is_lctn(qs, l) ? l : ref_location(qs, l), p2, 0) : NULL;
        RET(k ? *(const f32 *)k : 0.f);
    }
    case CF_IS_LOCATION_LOADED: case CF_IS_LOC_ALIAS_LOADED: {
        const u32 l = func == CF_IS_LOCATION_LOADED ? p1 : alias_of(qs, quest, p1);
        RET(l && loc_is_or_child(qs, qs->player_location, l));
    }
    case CF_HAS_TWO_HANDED: { const s32 t = is_actor(qs, subj) ? osk_q_equipped_type(qs, subj, 1) : 0; RET(t == 5 || t == 6 || t == 7 || t == 12); }
    case CF_GET_WITHIN_DISTANCE: { /* (ref, distance): the distance is a package data index in a package's own conditions */
        f32 a[3], b[3];
        if (use_pack && (!pkg_input(qs, actor, p1, NULL) || !pkg_input(qs, actor, p2, NULL))) return 0;
        const f32 r = use_pack ? numeric_input(pkg_input(qs, actor, p2, NULL)) : (f32)p2;
        RET(same_space(qs, subj, RP(p1), a, NULL, b) && dist3(a, b) <= r);
    }
    case CF_WORN_HAS_KEYWORD:
        if (subj == OSK_PLAYER_REF && !qs->cb.query) return 0; /* only the app knows what the player wears */
        RET(is_actor(qs, subj) && osk_q_worn_keyword(qs, subj, p1, 0) > 0);
    case CF_WORN_APPAREL_HAS_KEYWORD_COUNT:
        if (subj == OSK_PLAYER_REF && !qs->cb.query) return 0;
        RET(is_actor(qs, subj) ? osk_q_worn_keyword(qs, subj, p1, 1) : 0);
    case CF_GET_NO_BLEEDOUT_RECOVERY: RET((osk_quest_actor_state(qs, subj) & OSK_QAS_NO_BLEEDOUT_RECOVERY) != 0);
    case CF_GET_SHOULD_HELP: { const u32 o = RP(p1); RET(is_actor(qs, subj) && o && osk_q_actor_relation(qs, subj, o) >= 2); }
    case CF_IS_IGNORING_COMBAT: RET(is_actor(qs, subj) && osk_quest_ignores_combat(qs, subj));
    case CF_IS_UNDEAD: RET(is_actor(qs, subj) && osk_q_form_has_keyword(qs, subj, 0x00013796u)); /* ActorTypeUndead */
    case CF_GET_REAL_HOURS_PASSED: { f32 f = 0.f; ask(qs, OSK_QASK_REAL_HOURS, 0, 0, 0, NULL, &f); RET(f); }
    case CF_IS_UNLOCKED_DOOR: RET(subj && base_type(qs, subj) == OSK_FOURCC('D', 'O', 'O', 'R') && !osk_q_ref_is_locked(qs, subj));
    case CF_IS_HOSTILE_TO_ACTOR: RET(osk_q_hostile_to(qs, subj, RP(p1)));
    case CF_GET_TARGET_HEIGHT: { /* how much higher the other stands */
        f32 a[3], b[3];
        const u32 o = RP(p1);
        RET(subj && o && osk_q_ref_loc(qs, subj, a, NULL, NULL, NULL) && osk_q_ref_loc(qs, o, b, NULL, NULL, NULL) ? b[2] - a[2] : 0.f);
    }
    case CF_IS_POISON: {
        OskRecAlch al;
        const u32 b = osk_q_ref_base(qs, subj), f = b ? b : subj;
        RET(f && qs->cb.form_row && osk_q_fdir(qs, f) == OSK_FOURCC('A', 'L', 'C', 'H') &&
            qs->cb.form_row(qs->cb.user, OSK_FOURCC('A', 'L', 'C', 'H'), f, &al, sizeof al) && (al.flags & 0x20000u));
    }
    case CF_GET_ITEM_HEALTH_PERCENT: { f32 f = subj ? 1.f : 0.f; if (subj) ask(qs, OSK_QASK_ITEM_HEALTH, subj, 0, 0, NULL, &f); RET(f); }
    case CF_DOES_NOT_EXIST: RET(subj == 0);
    case CF_GET_KNOCK_STATE_ENUM: RET(is_actor(qs, subj) ? osk_q_knock_state(qs, subj) : -1); /* OSK_QKNOCK_*: 0 = on its feet */
    case CF_GET_KNOCKED_STATE: RET(is_actor(qs, subj) && osk_q_knock_state(qs, subj) != OSK_QKNOCK_NORMAL);
    case CF_GET_SECONDS_PASSED: RET(qs->last_dt);
    case CF_MENU_MODE: RET(qs->vm && osk_script_menu_mode(qs->vm)); /* (which menu, p1, is not told) */
    case CF_GET_ATTACKED: RET(osk_q_live(qs, subj, OSK_QLIVE_HIT) != NULL);
    case CF_GET_LAST_HIT_CRITICAL: { const QLive *l = osk_q_live(qs, subj, OSK_QLIVE_HIT); RET(l && (l->b & OSK_QHIT_CRITICAL)); }
    case OSK_CF_GET_FRIEND_HIT: { f32 f = 0.f; if (subj) ask(qs, OSK_QASK_FRIEND_HITS, subj, 0, 0, NULL, &f); RET(f); }
    case OSK_CF_IS_ACTOR_A_VICTIM: RET(osk_q_live(qs, subj, OSK_QLIVE_VICTIM) != NULL);
    case CF_GET_CRIME: { /* (Actor, Crime Type 0 steal .. 4 murder): the subject is the victim of that crime by that actor */
        const QLive *l = osk_q_live(qs, subj, OSK_QLIVE_VICTIM);
        RET(l && p1 && l->a == RP(p1) && l->b == p2 + 1u); /* the live slot keeps quest.h's crime (1 steal .. 5 murder) */
    }
    case CF_IS_WARNING_ABOUT: { /* (FormList): the one the subject warns off is in it */
        const QLive *l = osk_q_live(qs, subj, OSK_QLIVE_WARNS);
        RET(l && l->a && p1 && (l->a == p1 || osk_q_form_in_list(qs, p1, l->a) || osk_q_form_in_list(qs, p1, osk_q_ref_base(qs, l->a))));
    }
    case CF_IS_WAITING: case CF_IS_FLEEING: {
        const AiActor *a = ai_of(qs, subj);
        RET(a && a->pkg && !a->done && a->proc == (func == CF_IS_WAITING ? OSK_AIPROC_WAIT : OSK_AIPROC_FLEE));
    }
    case OSK_CF_IS_TRESPASSING: {
        u32 cell = 0;
        const QLive *l = osk_q_live(qs, subj, OSK_QLIVE_TRESPASS);
        if (l) osk_q_ref_loc(qs, subj, NULL, NULL, NULL, &cell);
        RET(l && cell == l->a);
    }
    case CF_IS_PC_SLEEPING: case CF_IS_TIME_PASSING: RET(qs->sleep_stop != 0);
    case CF_IS_HORSE_STOLEN: { /* the horse the player rode last is somebody else's */
        u32 o = 0;
        RET(subj && osk_q_x(qs, 0, OSK_QX_LAST_HORSE) == subj && osk_quest_owner(qs, subj, &o) && o && o != 7u && o != OSK_PLAYER_REF);
    }
    case CF_IS_ACTOR_USING_A_TORCH: RET(is_actor(qs, subj) && osk_q_equipped_type(qs, subj, 0) == 11);
    case CF_GET_TOTAL_PERSUASION_NUMBER: RET(osk_stat_get("Persuasions"));
    case CF_IS_TALKING_ACTIVATOR_ACTOR: RET(subj && osk_quest_is_talking_activator(qs, subj));
    case CF_IS_KILLER_OBJECT: { const u32 w = subj && ref_dead(qs, subj) ? osk_q_kill_source(subj) : 0; RET(w && p1 && (w == p1 || osk_q_form_in_list(qs, p1, w))); }
    case OSK_CF_GET_GROUP_MEMBER_COUNT: case CF_GET_COMBAT_GROUP_MEMBER_COUNT: RET(combat_group(qs, subj));
    case CF_IS_LAST_HOSTILE_ACTOR: { /* nobody else still fights the player */
        u32 n = 0;
        if (fights(qs, subj) != OSK_PLAYER_REF) RET(0);
        for (u32 i = 0; i < OSK_Q_AI_MAX; i++) n += qs->ai_ref[i] && qs->ai_ref[i] != subj && fights(qs, qs->ai_ref[i]) == OSK_PLAYER_REF;
        RET(n == 0);
    }
    case CF_GET_ALARMED: RET(is_actor(qs, subj) && osk_q_live(qs, subj, OSK_QLIVE_ALARMED) != NULL);
    case CF_GET_TRESPASS_WARNING_LEVEL: RET(is_actor(qs, subj) ? osk_quest_trespass_level(qs, subj) : -1);
    case CF_GET_VAMPIRE_FEED: case CF_GET_CANNIBAL: { const QLive *l = osk_q_live(qs, subj, OSK_QLIVE_FEEDS); RET(l && l->b == (func == CF_GET_VAMPIRE_FEED ? 1u : 2u)); }
    case CF_GET_PAIRED_ANIMATION: {
        f32 f = 0.f;
        if (subj) ask(qs, OSK_QASK_IN_KILL_MOVE, subj, 0, 0, NULL, &f);
        RET(f != 0.f || (subj && osk_q_live(qs, subj, OSK_QLIVE_FEEDS)));
    }
    case CF_IS_PLAYER_MOVING_INTO_NEW_SPACE: RET(qs->player_new_space || qs->player_move_pending);
    case CF_IS_PC_1ST_PERSON: { f32 f = qs->camera == 1; ask(qs, OSK_QASK_FIRST_PERSON, 0, 0, 0, NULL, &f); RET(f != 0.f); }
    case CF_GET_DAYS_IN_JAIL: RET(osk_stat_get("Days Jailed"));
    case CF_IS_IN_FRIEND_STATE_WITH_PLAYER: { /* a friend, or made to be one for now (bribed, intimidated) */
        OskQuestRelation r;
        const u32 *k = subj ? osk_q_kv(qs, KV_REL, subj, OSK_PLAYER_REF, 0) : NULL;
        const s32 rank = k ? (s32)*k - 1000 : subj && osk_q_relation(qs, subj, OSK_PLAYER_REF, 0, &r) ? r.rank : 0;
        RET(is_actor(qs, subj) && (rank >= 1 || osk_q_speech_state(qs, subj, 1) || osk_q_speech_state(qs, subj, 2)));
    }
    case OSK_CF_GET_SLEEPING: RET(furniture_use(qs, subj) == 2 ? 3 : 0); /* 3 = asleep (2, 4: lies down, gets up) */
    case CF_IS_FURNITURE_ANIM_TYPE: case CF_IS_IN_FURNITURE_STATE: RET(p1 && subj && furniture_use(qs, subj) == p1);
    case CF_GET_WALK_SPEED: RET(is_actor(qs, subj) ? 95.f * osk_quest_ref_scale(qs, subj) : 0.f); /* kSpeed[0] (quest_ai.c) */
    case CF_GET_VELOCITY: { f32 m[3]; osk_q_velocity(qs, subj, m); RET(axis_of(m, p1)); }
    case CF_GET_MOVEMENT_SPEED: case CF_GET_PATHING_CURRENT_SPEED: case CF_GET_PATHING_TARGET_SPEED: {
        f32 m[3];
        osk_q_velocity(qs, subj, m);
        RET(sqrtf(m[0] * m[0] + m[1] * m[1] + m[2] * m[2]));
    }
    case CF_GET_MOVEMENT_DIRECTION: { /* 0 stands, 1 ahead, 2 right, 3 back, 4 left (TESV.exe: floor(frac(turn + 1/8) * 4) + 1) */
        f32 m[3];
        osk_q_velocity(qs, subj, m);
        if (m[0] * m[0] + m[1] * m[1] < 1.f) RET(0);
        RET(floorf(fmodf(move_angle(qs, subj, m, 'Z') / 360.f + 0.125f, 1.f) * 4.f) + 1.f);
    }
    case CF_GET_PATHING_TARGET_ANGLE: case CF_GET_PATHING_TARGET_SPEED_ANGLE: case CF_GET_PATHING_CURRENT_SPEED_ANGLE: {
        f32 m[3];
        osk_q_velocity(qs, subj, m);
        RET(subj ? move_angle(qs, subj, m, p1) : 0.f);
    }
    case CF_HAS_BOUND_WEAPON_EQUIPPED: { /* (source 0 left, 1 right): the weapon in that hand is one a bound weapon effect on it made */
        const u32 w = is_actor(qs, subj) && p1 < 2 ? osk_q_worn_item(qs, subj, p1 == 0, OSK_FOURCC('W', 'E', 'A', 'P')) : 0;
        OskRecMgef m;
        for (u32 i = 0; w && qs->cb.form_row && i < OSK_Q_FX_RECENT; i++)
            if (qs->fx_recent[i].target == subj && qs->fx_recent[i].until > qs->fx_clock &&
                qs->cb.form_row(qs->cb.user, OSK_FOURCC('M', 'G', 'E', 'F'), qs->fx_recent[i].mgef, &m, sizeof m) &&
                m.archetype == OSK_MGEF_ARCH_BOUND_WEAPON && m.assoc_item == w) RET(1);
        RET(0);
    }
    /* a perk's entry point: what it is worked out for (OskCondCtx.entry) */
    case CF_EP_MAKING_POISON: RET(ctx && ctx->entry && ctx->entry->poison);
    case CF_EP_EFFECT_HAS_KEYWORD: RET(ctx && ctx->entry && magic_has_keyword(qs, ctx->entry->effect, p1));
    case CF_EP_IS_ADVANCE_SKILL: RET(ctx && ctx->entry && ctx->entry->skill >= 0 && ctx->entry->skill == (s32)p1);
    case CF_EP_ADVANCE_OBJECT_HAS_KEYWORD: {
        const u32 o = ctx && ctx->entry ? ctx->entry->skill_object : 0, b = o ? osk_q_ref_base(qs, o) : 0;
        RET(o && (osk_q_item_has_keyword(qs, b ? b : o, p1) > 0 || magic_has_keyword(qs, o, p1)));
    }
    case CF_EP_IS_ADVANCE_ACTION: RET(ctx && ctx->entry && ctx->entry->has_action && ctx->entry->skill_action == p1);
    case CF_EP_IS_ATTACK_TYPE: RET(ctx && ctx->entry && p1 && ctx->entry->attack_type == p1);
    case CF_EFFECT_WAS_DUAL_CAST: RET((motion_of(qs, subj) & OSK_QMOT_DUAL_CASTING) != 0); /* (the subject of an effect's condition is its caster or target) */
    case CF_GET_GROUP_TARGET_COUNT: RET(fights(qs, subj) != 0); /* one enemy each is all that is kept */
    case CF_IS_LAST_IDLE_PLAYED: { const QLive *l = osk_q_live(qs, subj, OSK_QLIVE_IDLE); RET(l && p1 && l->a == p1); }
    case CF_GET_ACTORS_IN_HIGH: {
        u32 n = 0;
        for (u32 i = 0; i < OSK_Q_AI_MAX; i++) n += qs->ai_ref[i] && !ref_dead(qs, qs->ai_ref[i]) && osk_q_ref_loaded(qs, qs->ai_ref[i]) && !osk_quest_ref_disabled(qs, qs->ai_ref[i]);
        RET(n);
    }
    case CF_GET_CURRENT_CASTING_TYPE: { OskRecSpel s; RET(subj && spell_row(qs, osk_q_hand_spell(qs, subj, p1), &s) ? s.cast_type : 0); } /* 1 fire and forget, 2 concentration */
    case CF_SPELL_HAS_CASTING_PERK: { /* the perk that halves the cost of the spell: the subject, or what it has in hand */
        OskRecSpel s;
        RET(p1 && (spell_row(qs, subj, &s) || spell_row(qs, osk_q_hand_spell(qs, subj, 1), &s)) && s.half_cost_perk == p1);
    }
    case CF_EP_MAGIC_SPELL_HAS_KEYWORD: { /* the entry point's spell: of itself or of its effects */
        const u32 *k = NULL;
        u32 n = 0, has = 0, fx[16];
        if (subj && osk_q_form_keywords_magic(qs, subj, &k, &n)) for (u32 i = 0; i < n; i++) has |= k[i] == p1;
        const u32 nfx = subj && !has ? osk_q_magic_effects(qs, subj, fx, 16) : 0;
        for (u32 e = 0; e < nfx && !has; e++)
            if (osk_q_form_keywords_magic(qs, fx[e], &k, &n)) for (u32 i = 0; i < n; i++) has |= k[i] == p1;
        RET(has);
    }
    case CF_EP_MAGIC_SPELL_HAS_SKILL: /* actor value p1 (Destruction ...): its costliest effect's (TESV.exe 0x5057f0) */
        RET((ctx->entry && ctx->entry->has_school ? ctx->entry->school : osk_q_magic_school(qs, subj)) == p1);
    case CF_EP_TEMPERING_ITEM_IS_ENCHANTED: { /* the item on the bench: what its record says */
        const u32 b = osk_q_ref_base(qs, subj), f = b ? b : subj, t = osk_q_fdir(qs, f);
        OskRecWeap w;
        OskRecArmo a;
        if (!f || !qs->cb.form_row) RET(0);
        if (t == OSK_FOURCC('W', 'E', 'A', 'P')) RET(qs->cb.form_row(qs->cb.user, t, f, &w, sizeof w) && w.enchantment);
        RET(t == OSK_FOURCC('A', 'R', 'M', 'O') && qs->cb.form_row(qs->cb.user, t, f, &a, sizeof a) && a.enchantment);
    }
    case CF_EP_TEMPERING_ITEM_HAS_KEYWORD: { const u32 b = subj ? osk_q_ref_base(qs, subj) : 0; RET(subj && osk_q_item_has_keyword(qs, b ? b : subj, p1) > 0); }
    case OSK_CF_IS_CASTING: RET((motion_of(qs, subj) & (OSK_QMOT_CASTING | OSK_QMOT_DUAL_CASTING)) != 0);
    case CF_IS_DUAL_CASTING: RET((motion_of(qs, subj) & OSK_QMOT_DUAL_CASTING) != 0);
    case CF_IS_ATTACKING: { /* the game's GetAttackState, or what it told */
        f32 f = 0.f;
        if (qs->wf.condition && subj && qs->wf.condition(qs->wf.user, 574, subj, 0, 0, &f) && f > 0.f) RET(1);
        RET((motion_of(qs, subj) & (OSK_QMOT_ATTACK | OSK_QMOT_POWER_ATTACK)) != 0);
    }
    case CF_IS_POWER_ATTACKING: RET((motion_of(qs, subj) & OSK_QMOT_POWER_ATTACK) != 0);
    case CF_IS_STAGGERED: RET((motion_of(qs, subj) & OSK_QMOT_STAGGERED) != 0);
    case CF_IS_RECOILING: RET((motion_of(qs, subj) & OSK_QMOT_RECOILING) != 0);
    case CF_GET_LAST_BUMP_DIRECTION: { const QLive *l = osk_q_live(qs, subj, OSK_QLIVE_BUMP); RET(l ? l->v : 0); }
    case OSK_CF_GET_ARRESTING_ACTOR: RET(osk_q_live(qs, subj, OSK_QLIVE_ARRESTING) != NULL);
    case CF_IS_PATHING: { const AiActor *a = ai_of(qs, subj); RET(a && (a->moving || a->walking)); }
    case CF_IS_BEING_RIDDEN: {
        u32 n = subj && subj == qs->pmount.ref;
        for (u32 i = 0; subj && i < OSK_Q_AI_MAX; i++) n += qs->ai_ref[i] && qs->ai[i].mount == subj;
        RET(n != 0);
    }
    case CF_CAN_FLY_HERE: {
        u32 w = 0, cl = 0;
        RET(subj && osk_q_ref_loc(qs, subj, NULL, NULL, &w, &cl) && !cl && osk_quest_can_fly_here(qs, w));
    }
    case CF_IS_FLYING_MOUNT_PATROL_QUEUED: case CF_IS_FLYING_MOUNT_FAST_TRAVELLING: RET(0);
    case CF_IS_ON_FLYING_MOUNT: {
        if (subj == OSK_PLAYER_REF) RET(qs->pmount.flies);
        const AiActor *a = ai_of(qs, subj), *m = a && a->mount ? ai_of(qs, a->mount) : NULL;
        RET(m && m->fly != 0);
    }
    case OSK_CF_GET_DISEASE: {
        u32 sp = 0, n = 0;
        for (u32 i = osk_q_kv_next(qs, 0, KV_SPELL); subj && i < qs->kv_cap && !n; i = osk_q_kv_next(qs, i + 1, KV_SPELL)) {
            const OskQuestSpellRow *r = qs->kv[i].kind && qs->kv[i].val && osk_q_kv_slot_ab(&qs->kv[i], KV_SPELL, subj, &sp) ? spell_info(qs, sp) : NULL;
            n = r && r->type == OSK_SPEL_DISEASE;
        }
        RET(n);
    }
    default: break;
    }
#undef RET
#undef RP
    *v = kCondDefault[func] == '1' ? 1.f : kCondDefault[func] == '-' ? -1.f : 0.f;
    return 1;
}

/* What the rest of the game's conditions come to. First those the game itself answers; then what the quest system can
 * tell; then parity_value for every other condition function TESV.exe has. */
static int more_value(OskQuestSys *qs, const OskRecCond *c, u32 subj, const OskCondCtx *ctx, f32 *v) {
    const u32 quest = ctx ? ctx->quest : 0, p1 = c->param1, p2 = c->param2;
    const int use_alias = (c->flags & OSK_COND_F_USE_ALIASES) != 0;
    if (qs->wf.condition && qs->wf.condition(qs->wf.user, c->func, subj, p1, p2, v)) return 1;
    switch (c->func) {
    case OSK_CF_IS_LINKED_TO: {
        const OskRecRefLoc *l = osk_q_refl(qs, subj);
        const u32 to = use_alias ? alias_of(qs, quest, p1) : (c->flags & OSK_COND_F_USE_PACKDATA) ? pkg_ref(qs, ctx ? ctx->subject : subj, p1) : p1, *e = l ? osk_rec_list(qs->t.refl, l->linked, 2) : NULL;
        *v = 0.f;
        for (u32 i = 0; e && to && i < l->linked.count; i++) if (e[2 * i] == p2 && e[2 * i + 1] == to) *v = 1.f;
        return 1;
    }
    case OSK_CF_GET_KEYWORD_DATA_FOR_CURRENT_LOCATION: {
        const u32 *k = osk_q_kv(qs, KV_LOCKW, ref_location(qs, subj), p1, 0);
        *v = k ? *(const f32 *)k : 0.f;
        return 1;
    }
    case OSK_CF_LOC_ALIAS_HAS_KEYWORD: *v = (f32)location_has_keyword(qs, alias_of(qs, quest, p1), p2); return 1;
    case OSK_CF_GET_IN_CURRENT_LOC_FORM_LIST: {
        const u32 loc = ref_location(qs, subj);
        *v = 0.f;
        for (u32 i = 0, f; (f = osk_q_flst_at(qs, p1, (s32)i)) != 0; i++) if (loc_is_or_child(qs, loc, f)) *v = 1.f;
        return 1;
    }
    case OSK_CF_IS_GUARD: *v = (f32)osk_quest_is_guard(qs, subj); return 1;
    case OSK_CF_GET_IN_SHARED_CRIME_FACTION: {
        const u32 o = use_alias ? alias_of(qs, quest, p1) : p1, f = subj ? osk_q_crime_faction(qs, subj) : 0;
        *v = (f32)(f && o && osk_q_crime_faction(qs, o) == f);
        return 1;
    }
    case OSK_CF_GET_CRIME_GOLD: case OSK_CF_GET_CRIME_GOLD_VIOLENT: case OSK_CF_GET_CRIME_GOLD_NONVIOLENT:
    case OSK_CF_CAN_PAY_CRIME_GOLD: {
        const u32 f = p1 ? p1 : subj ? osk_q_crime_faction(qs, subj) : 0;
        const s32 quiet = osk_q_bounty(qs, f, 0), violent = osk_q_bounty(qs, f, 1);
        *v = c->func == OSK_CF_GET_CRIME_GOLD ? (f32)(quiet + violent) : c->func == OSK_CF_GET_CRIME_GOLD_VIOLENT ? (f32)violent
           : c->func == OSK_CF_GET_CRIME_GOLD_NONVIOLENT ? (f32)quiet
           : (f32)(osk_q_item_count(qs, OSK_PLAYER_REF, 0xF) >= quiet + violent);
        return 1;
    }
    case OSK_CF_IS_UNIQUE: { const OskRecNpc *n = npc_of(qs, subj); *v = (f32)(n && (n->acbs_flags & 0x20)); return 1; }
    case OSK_CF_IS_PROTECTED: *v = (f32)(subj && (osk_quest_actor_protection(qs, subj) & OSK_QACT_PROTECTED)); return 1;
    case OSK_CF_GET_IS_GHOST: *v = (f32)(subj && (osk_quest_actor_protection(qs, subj) & OSK_QACT_GHOST)); return 1;
    case OSK_CF_IS_ACTOR: *v = (f32)(subj == OSK_PLAYER_REF || npc_of(qs, subj) != NULL); return 1;
    case OSK_CF_GET_COMBAT_TARGET_HAS_KEYWORD: {
        const u32 *k = subj ? osk_q_kv(qs, KV_COMBAT, subj, 0, 0) : NULL;
        const OskRecNpc *n = k && *k ? npc_of(qs, *k) : NULL;
        *v = (f32)(n && osk_q_npc_has_keyword(qs, n, p1));
        return 1;
    }
    case OSK_CF_IS_COMBAT_TARGET: {
        const u32 *k = subj ? osk_q_kv(qs, KV_COMBAT, subj, 0, 0) : NULL;
        *v = (f32)(k && *k && *k == (use_alias ? alias_of(qs, quest, p1) : p1));
        return 1;
    }
    case OSK_CF_GET_FACTION_RELATION: { /* 0 neutral, 1 enemy, 2 ally, 3 friend */
        const u32 o = use_alias ? alias_of(qs, quest, p1) : p1;
        *v = subj ? (f32)osk_q_actor_relation(qs, subj, o ? o : OSK_PLAYER_REF) : 0.f;
        return 1;
    }
    case OSK_CF_GET_ALLOW_WORLD_INTERACTIONS: /* 0 only for an actor in a state that keeps it from them (unconscious) */
        *v = (f32)!(osk_quest_actor_state(qs, subj) & OSK_QAS_UNCONSCIOUS);
        return 1;
    case OSK_CF_IS_ALLOWED_TO_FLY: *v = (f32)(is_actor(qs, subj) && !(osk_quest_actor_state(qs, subj) & OSK_QAS_NO_FLY)); return 1;
    case OSK_CF_IS_SMALL_BUMP: { const QLive *l = osk_q_live(qs, subj, OSK_QLIVE_BUMP); *v = (f32)(l && l->b); return 1; }
    case OSK_CF_GET_EQUIPPED_SHOUT: { /* issue #4: the shout it has in its voice slot (VoicePowers lines pick by it) */
        const u32 eq = ctx && ctx->shout && (subj == ctx->subject) ? ctx->shout : osk_quest_equipped_shout(qs, subj);
        *v = (f32)(p1 && eq == p1);
        return 1;
    }
    case OSK_CF_GET_OPEN_STATE: *v = (f32)osk_quest_door_state(qs, subj); return 1; /* 1 open, 2 opening, 3 closed, 4 closing */
    case OSK_CF_IS_MOVING: {
        int mv = 0;
        osk_q_ai_cond_state(qs, subj, &mv, NULL, NULL);
        *v = (f32)mv;
        return 1;
    }
    case OSK_CF_GET_SITTING: {
        int sit = 0;
        osk_q_ai_cond_state(qs, subj, NULL, &sit, NULL);
        *v = (f32)sit;
        return 1;
    }
    case OSK_CF_GET_IS_FLYING: {
        int fly = 0;
        osk_q_ai_cond_state(qs, subj, NULL, NULL, &fly);
        *v = (f32)(fly != 0 && fly != 5);
        return 1;
    }
    case OSK_CF_GET_FLYING_STATE: {
        int fly = 0;
        osk_q_ai_cond_state(qs, subj, NULL, NULL, &fly);
        *v = (f32)fly;
        return 1;
    }
    case OSK_CF_IS_TALKING:
        *v = (f32)(subj && qs->talking == subj);
        return 1;
    case OSK_CF_IS_BRIBED_BY_PLAYER: *v = (f32)osk_q_speech_state(qs, subj, 1); return 1;
    case OSK_CF_IS_KILLER: { /* TESV.exe 0x50c0f0: the subject is dead and p1 killed it */
        const u32 o = use_alias ? alias_of(qs, quest, p1) : p1;
        *v = (f32)(subj && o && ref_dead(qs, subj) && osk_quest_ref_killer(subj) == o);
        return 1;
    }
    case OSK_CF_GET_DESTRUCTION_STAGE: *v = subj ? (f32)osk_q_destruction_stage(qs, subj) : 0.f; return 1;
    case OSK_CF_GET_DESTROYED: *v = (f32)(subj && osk_q_destroyed(qs, subj)); return 1;
    case OSK_CF_IS_BLEEDING_OUT: *v = (f32)(subj && osk_quest_actor_bleeding(qs, subj)); return 1;
    case OSK_CF_GET_TALKED_TO_PC_PARAM: { const u32 o = use_alias ? alias_of(qs, quest, p1) : p1; *v = (f32)(o && osk_q_kv(qs, KV_TALKED, o, 0, 0) != NULL); return 1; }
    case OSK_CF_IS_IN_FAVOR_STATE: *v = (f32)((osk_quest_actor_state(qs, subj) & OSK_QAS_DOING_FAVOR) != 0); return 1;
    case OSK_CF_GET_ARRESTED_STATE: *v = (f32)((osk_quest_actor_state(qs, subj) & OSK_QAS_ARRESTED) != 0); return 1;
    case OSK_CF_IS_PLAYERS_LAST_RIDDEN_MOUNT: *v = (f32)(subj && osk_q_x(qs, 0, OSK_QX_LAST_HORSE) == subj); return 1;
    case OSK_CF_IS_RIDING_MOUNT: {
        const AiActor *a = ai_of(qs, subj);
        *v = (f32)((a && a->mount != 0) || (subj == OSK_PLAYER_REF && qs->pmount.ref));
        return 1;
    }
    case OSK_CF_IS_COMMANDED_ACTOR: {
        *v = (f32)(osk_quest_commander(qs, subj) != 0);
        return 1;
    }
    case OSK_CF_GET_SHOULD_ATTACK: { const u32 o = use_alias ? alias_of(qs, quest, p1) : p1; *v = (f32)osk_q_hostile_to(qs, subj, o); return 1; }
    case OSK_CF_IS_SPELL_TARGET: { /* one of the spell's effects is on it */
        const OskQuestSpellFx *x = (const OskQuestSpellFx *)qs->t.sfx;
        const OskQuestSpellRow *r = subj ? spell_info(qs, p1) : NULL;
        const u32 *fx = r ? (const u32 *)((const OskQuestSpellRow *)(x + 1) + x->count) + r->first : NULL;
        *v = 0.f;
        for (u32 i = 0; fx && i < r->n; i++) if (osk_q_effect_on(qs, subj, fx[i], 0)) *v = 1.f;
        return 1;
    }
    case OSK_CF_SPELL_HAS_KEYWORD: { /* (casting source, keyword) */
        const u32 sp = subj ? osk_q_hand_spell(qs, subj, p1) : 0, *k = NULL;
        u32 n = 0;
        *v = 0.f;
        if (sp && osk_q_form_keywords_magic(qs, sp, &k, &n)) for (u32 i = 0; i < n; i++) if (k[i] == p2) *v = 1.f;
        return 1;
    }
    default: return parity_value(qs, c, subj, ctx, v);
    }
}

/* Returns 1 and sets *v when the function is known. */
static const char *s_vm_name; /* osk_quest_cond_ctda's */
static int func_value(OskQuestSys *qs, const OskRecCond *c, u32 subj, const OskCondCtx *ctx, f32 *v) {
    u32 quest = ctx ? ctx->quest : 0;
    u32 p1 = c->param1, p2 = c->param2;
    int use_alias = (c->flags & OSK_COND_F_USE_ALIASES) != 0;
    const int use_pack = (c->flags & OSK_COND_F_USE_PACKDATA) != 0;
    /* reference parameter: an alias id of the owning quest, a package data index of the subject's package, or a form */
#define RP(p) (use_alias ? alias_of(qs, quest, (p)) : use_pack ? pkg_ref(qs, ctx ? ctx->subject : subj, (p)) : (p))
    switch (c->func) {
    case OSK_CF_GET_IS_ID: *v = (f32)(subj && (osk_q_ref_base(qs, subj) == p1 || subj == p1)); return 1;
    case OSK_CF_GET_IS_REFERENCE: *v = (f32)(subj && subj == RP(p1)); return 1;
    case OSK_CF_GET_IS_ALIAS_REF: *v = (f32)(subj && subj == alias_of(qs, quest, p1)); return 1;
    case OSK_CF_EXISTS: *v = (f32)(subj && subj != RP(p1)); return 1; /* 0x504b20: the subject, and not the parameter itself */
    case OSK_CF_GET_STAGE: *v = (f32)osk_quest_get_stage(qs, p1); return 1;
    case OSK_CF_GET_STAGE_DONE: *v = (f32)osk_quest_stage_done(qs, p1, p2); return 1;
    case OSK_CF_GET_QUEST_RUNNING: *v = (f32)osk_quest_is_running(qs, p1); return 1;
    case OSK_CF_GET_QUEST_COMPLETED: *v = (f32)osk_quest_is_completed(qs, p1); return 1;
    case OSK_CF_GET_GLOBAL_VALUE: *v = osk_quest_global(qs, p1); return 1;
    case OSK_CF_GET_IN_FACTION: *v = (f32)(subj && osk_q_faction_rank(qs, subj, p1) >= 0); return 1;
    case OSK_CF_GET_FACTION_RANK: {
        int r = subj ? osk_q_faction_rank(qs, subj, p1) : -2;
        *v = (f32)(r < -1 ? -1 : r);
        return 1;
    }
    case OSK_CF_GET_PC_IN_FACTION: *v = (f32)(osk_q_faction_rank(qs, OSK_PLAYER_REF, p1) >= 0); return 1;
    case OSK_CF_GET_IS_VOICE_TYPE: {
        /* a voice type, or a form list of them; never unknown */
        if (p1 != qs->vt_memo_form) {
            qs->vt_memo_form = p1;
            qs->vt_memo_list = is_flst(qs, p1);
        }
        if (qs->vt_memo_list) {
            const u32 vt = subj ? osk_quest_voice_type(qs, subj) : 0;
            *v = (f32)(vt && osk_q_form_in_list(qs, p1, vt));
            return 1;
        }
        *v = (f32)(subj && osk_quest_voice_type(qs, subj) == p1);
        return 1;
    }
    case OSK_CF_GET_IS_RACE: {
        const u32 race = osk_q_race_of(qs, subj);
        *v = (f32)(race == p1);
        return 1;
    }
    case OSK_CF_GET_IS_CLASS: { const OskRecNpc *n = npc_of(qs, subj); *v = (f32)(n && n->klass == p1); return 1; }
    case OSK_CF_GET_IS_SEX: {
        const OskRecNpc *n = osk_q_traits_npc(qs, subj);
        int female = subj == OSK_PLAYER_REF ? qs->cfg.player_female : (n ? (int)(n->acbs_flags & 1) : 0);
        *v = (f32)(female == (int)p1);
        return 1;
    }
    case OSK_CF_GET_PC_IS_SEX: *v = (f32)(qs->cfg.player_female == (int)p1); return 1;
    case OSK_CF_GET_PC_IS_RACE: *v = (f32)(osk_quest_player_race(qs) == p1); return 1;
    case OSK_CF_GET_PC_IS_CLASS: *v = (f32)(p1 && class_of(qs, OSK_PLAYER_REF) == p1); return 1;
    case OSK_CF_IS_ESSENTIAL: {
        const OskRecNpc *n = npc_of(qs, subj);
        const u32 *k = osk_q_kv(qs, KV_BASEFLAG, osk_q_ref_base(qs, subj), 0, 0); /* T-QUEST7: ActorBase.SetEssential */
        *v = (f32)(k && (*k & OSK_QACT_ESSENTIAL * OSK_Q_BF_SET) ? (*k & OSK_QACT_ESSENTIAL) != 0 : n && (n->acbs_flags & 2));
        return 1;
    }
    case OSK_CF_GET_DEAD: *v = (f32)(subj && ref_dead(qs, subj)); return 1;
    case OSK_CF_GET_DISABLED: *v = (f32)(subj && osk_quest_ref_disabled(qs, subj)); return 1;
    case OSK_CF_GET_DEAD_COUNT: { u32 *k = osk_q_kv(qs, KV_ITEM, 0xDEADu, p1, 0); *v = k ? (f32)*k : 0.f; return 1; }
    case OSK_CF_GET_IN_CELL: { u32 cell = 0; osk_q_ref_loc(qs, subj, NULL, NULL, NULL, &cell); *v = (f32)(cell && cell == p1); return 1; }
    case OSK_CF_GET_IN_WORLDSPACE: { u32 w = 0; osk_q_ref_loc(qs, subj, NULL, NULL, &w, NULL); *v = (f32)(w && (w == p1 || (is_flst(qs, p1) && osk_q_form_in_list(qs, p1, w)))); return 1; } /* (or a list of them) */
    case OSK_CF_IS_IN_INTERIOR: { u32 cell = 0; osk_q_ref_loc(qs, subj, NULL, NULL, NULL, &cell); *v = (f32)(cell != 0); return 1; }
    case OSK_CF_GET_IN_CURRENT_LOC: *v = (f32)loc_is_or_child(qs, ref_location(qs, subj), p1); return 1;
    case OSK_CF_GET_IN_CURRENT_LOC_ALIAS: {
        u32 l = alias_of(qs, quest, p1);
        *v = (f32)(l && loc_is_or_child(qs, ref_location(qs, subj), l));
        return 1;
    }
    /* ... or a place within it, as GetInCurrentLoc: the bounty quests look for the Jarl whose home is in the alias's Hold */
    case OSK_CF_GET_IS_EDITOR_LOCATION: *v = (f32)(p1 && loc_is_or_child(qs, editor_location(qs, subj), p1)); return 1;
    case OSK_CF_GET_IS_EDITOR_LOC_ALIAS: { u32 l = alias_of(qs, quest, p1); *v = (f32)(l && loc_is_or_child(qs, editor_location(qs, subj), l)); return 1; }
    case OSK_CF_LOC_ALIAS_IS_LOCATION: *v = (f32)(alias_of(qs, quest, p1) == p2 && p2); return 1;
    case OSK_CF_HAS_SAME_EDITOR_LOC_AS_REF_ALIAS: case OSK_CF_IS_IN_SAME_CURRENT_LOC_AS_REF_ALIAS: {
        /* T-QUEST3: (RefAlias, Keyword): both locations, each taken up to its first ancestor with the keyword (the Favor
         * quests' Dungeon: a bandit camp in the quest giver's hold, LocTypeHold). A location subject (location alias
         * fill) is its own location. */
        u32 r = alias_of(qs, quest, p1);
        u32 (*lf)(const OskQuestSys *, u32) = c->func == OSK_CF_HAS_SAME_EDITOR_LOC_AS_REF_ALIAS ? editor_location : ref_location;
        u32 a = osk_q_loc_up_kw(qs, is_lctn(qs, subj) ? subj : lf(qs, subj), p2), b = r ? osk_q_loc_up_kw(qs, is_lctn(qs, r) ? r : lf(qs, r), p2) : 0;
        *v = (f32)(r && a && a == b);
        return 1;
    }
    case OSK_CF_IS_IN_SAME_CURRENT_LOC_AS_REF: {
        u32 o = RP(p1);
        u32 a = osk_q_loc_up_kw(qs, is_lctn(qs, subj) ? subj : ref_location(qs, subj), p2), b = o ? osk_q_loc_up_kw(qs, is_lctn(qs, o) ? o : ref_location(qs, o), p2) : 0;
        *v = (f32)(a && a == b);
        return 1;
    }
    case OSK_CF_LOCATION_HAS_KEYWORD: { /* a location (run on a location alias) is asked itself: TGRGF's "City" is no house
                                         * in one. A reference is in its location and in those around it: CR08's victim is
                                         * somebody of a Habitation who sits at home */
        const u32 loc = is_lctn(qs, subj) ? subj : ref_location(qs, subj), up = p1 ? osk_q_loc_up_kw(qs, loc, p1) : 0;
        *v = (f32)(up && (loc != subj || up == loc));
        return 1;
    }
    case OSK_CF_GET_LOCATION_CLEARED: *v = (f32)osk_quest_location_cleared(qs, p1, 0); return 1;
    case OSK_CF_GET_LOCATION_ALIAS_CLEARED: { u32 l = alias_of(qs, quest, p1); *v = (f32)osk_quest_location_cleared(qs, l, 0); return 1; }
    case OSK_CF_GET_KEYWORD_DATA_FOR_LOCATION: { u32 *k = osk_q_kv(qs, KV_LOCKW, p1, p2, 0); *v = k ? *(f32 *)k : 0.f; return 1; }
    case OSK_CF_HAS_MAGIC_EFFECT: *v = (f32)(subj && osk_q_effect_on(qs, subj, p1, 0)); return 1; /* T-QUEST6 */
    case OSK_CF_HAS_MAGIC_EFFECT_KEYWORD: *v = (f32)(subj && osk_q_effect_on(qs, subj, 0, p1)); return 1;
    case OSK_CF_HAS_KEYWORD: {
        const u32 *mk = NULL; /* T-QUEST6: run on a magic effect / spell (event data) */
        u32 mn = 0;
        if (subj && osk_q_form_keywords_magic(qs, subj, &mk, &mn)) {
            *v = 0.f;
            for (u32 i = 0; i < mn; i++) if (mk[i] == p1) *v = 1.f;
            return 1;
        }
        if (!subj) { *v = 0.f; return 1; }
        *v = (f32)osk_q_form_has_keyword(qs, subj, p1);
        return 1;
    }
    case OSK_CF_HAS_LINKED_REF: {
        const OskRecRefLoc *l = osk_q_refl(qs, subj);
        int has = 0;
        if (l) { const u32 *e = osk_rec_list(qs->t.refl, l->linked, 2); for (u32 i = 0; i < l->linked.count; i++) has |= e[2 * i] == p1; }
        *v = (f32)has;
        return 1;
    }
    case OSK_CF_GET_REF_TYPE_DEAD_COUNT: *v = (f32)osk_q_reftype_count(qs, p1, p2, 1); return 1;
    case OSK_CF_GET_REF_TYPE_ALIVE_COUNT: *v = (f32)osk_q_reftype_count(qs, p1, p2, 0); return 1;
    case OSK_CF_GET_LOC_ALIAS_REF_TYPE_DEAD_COUNT: case OSK_CF_GET_LOC_ALIAS_REF_TYPE_ALIVE_COUNT: {
        const u32 loc = ctx && ctx->event ? event_location_alias(qs, quest, p1, ctx->event) : 0;
        *v = (f32)osk_q_reftype_count(qs, loc ? loc : alias_of(qs, quest, p1), p2, c->func == OSK_CF_GET_LOC_ALIAS_REF_TYPE_DEAD_COUNT);
        return 1;
    }
    case OSK_CF_HAS_REF_TYPE: case OSK_CF_LOCATION_HAS_REF_TYPE: {
        int has = 0;
        if (c->func == OSK_CF_HAS_REF_TYPE && qs->nlcrt) { /* sorted (type, ref) index: binary search */
            osk_q2_lcrt_build(qs);
            u32 k = lcrt_lower(qs, p1, subj);
            has = k < qs->nlcrt && qs->lcrt[2 * k] == p1 && qs->lcrt[2 * k + 1] == subj;
            *v = (f32)has;
            return 1;
        }
        if (qs->t.lctn && c->func == OSK_CF_LOCATION_HAS_REF_TYPE) { /* a location, or the one a reference is in */
            const u32 loc = is_lctn(qs, subj) ? subj : ref_location(qs, subj);
            const OskRecLctn *l = loc ? (const OskRecLctn *)osk_rec_find(qs->t.lctn, loc) : NULL;
            const u32 *e = l ? osk_rec_list(qs->t.lctn, l->refs, 2) : NULL;
            for (u32 k = 0; l && k < l->refs.count && !has; k++) /* (one that is there, lives and is free) */
                has = e[2 * k] == p1 && !osk_q_reserved(qs, e[2 * k + 1]) && !osk_quest_ref_disabled(qs, e[2 * k + 1]) && !ref_dead(qs, e[2 * k + 1]);
        } else if (qs->t.lctn) {
            const OskRecTableHeader *h = hdr(qs->t.lctn);
            const OskRecLctn *rows = (const OskRecLctn *)((const u8 *)qs->t.lctn + h->rows_offset);
            for (u32 i = 0; i < h->count && !has; i++) {
                const u32 *e = osk_rec_list(qs->t.lctn, rows[i].refs, 2);
                for (u32 k = 0; k < rows[i].refs.count; k++)
                    if (e[2 * k] == p1 && e[2 * k + 1] == subj) { has = 1; break; }
            }
        }
        *v = (f32)has;
        return 1;
    }
    case OSK_CF_GET_DISTANCE: {
        f32 a[3], b[3];
        u32 other = RP(p1), w1 = 0, w2 = 0, c1 = 0, c2 = 0;
        if (!subj || !other || !osk_q_ref_loc(qs, subj, a, NULL, &w1, &c1) || !osk_q_ref_loc(qs, other, b, NULL, &w2, &c2)) {
            *v = 1e9f;
            return 1;
        }
        /* not in the same space (another interior, another worldspace, an interior and outside): out of reach */
        if ((c1 || c2) ? c1 != c2 : (w1 && w2 && w1 != w2)) { *v = 1e9f; return 1; }
        *v = dist3(a, b);
        return 1;
    }
    case OSK_CF_GET_IN_SAME_CELL: {
        u32 c1 = 0, c2 = 0, w1 = 0, w2 = 0;
        osk_q_ref_loc(qs, subj, NULL, NULL, &w1, &c1);
        osk_q_ref_loc(qs, RP(p1), NULL, NULL, &w2, &c2);
        *v = (f32)(c1 ? c1 == c2 : (w1 && w1 == w2));
        return 1;
    }
    case OSK_CF_GET_RANDOM_PERCENT:
        qs->rng = qs->rng * 1664525u + 1013904223u;
        *v = (f32)((qs->rng >> 8) % 100u);
        return 1;
    case OSK_CF_GET_CURRENT_TIME: {
        double h = (qs->game_days - floor(qs->game_days)) * 24.0;
        *v = (f32)h;
        return 1;
    }
    case OSK_CF_GET_DAY_OF_WEEK: *v = (f32)(((u32)qs->game_days + 1u) % 7u); return 1; /* new game: Morndas, 17 Last Seed */
    case OSK_CF_GET_ITEM_COUNT: *v = (f32)osk_q_list_count(qs, subj, p1); return 1; /* I1: real inventory for the player */
    case OSK_CF_IS_IN_LIST: /* T-QUEST3: the subject (or its base) is in the FLST */
        if (!qs->t.flst) return 0;
        *v = (f32)(subj && osk_q_form_in_list(qs, p1, subj));
        return 1;
    case OSK_CF_GET_IN_CONTAINER: /* T-QUEST4: the subject reference is in container p1 */
        *v = (f32)(subj && RP(p1) && osk_q_ref_container(qs, subj) == RP(p1));
        return 1;
    case OSK_CF_GET_GOLD: *v = (f32)osk_q_item_count(qs, subj, 0xF); return 1;
    case OSK_CF_GET_RELATIONSHIP_RANK: {
        /* a null target (raw 0 in many INFOs: MQ102A's friend greetings, Alvor's lines) is the player (T-QUEST2) */
        u32 tgt = RP(p1);
        u32 *k = osk_q_kv(qs, KV_REL, subj, tgt ? tgt : OSK_PLAYER_REF, 0);
        OskQuestRelation r;
        *v = k ? (f32)((s32)*k - 1000) : subj && osk_q_relation(qs, subj, tgt ? tgt : OSK_PLAYER_REF, 0, &r) ? (f32)r.rank : 0.f;
        return 1;
    }
    case OSK_CF_GET_TALKED_TO_PC: *v = (f32)(osk_q_kv(qs, KV_TALKED, subj, 0, 0) != NULL); return 1;
    case OSK_CF_GET_LEVEL: {
        *v = (f32)osk_q_actor_level(qs, subj);
        return 1;
    }
    case OSK_CF_HAS_PERK: *v = (f32)osk_q_has_perk(qs, subj, RP(p1)); return 1;
    case OSK_CF_GET_BRIBE_SUCCESS: *v = (f32)(subj && osk_quest_bribe_succeeds(qs, subj)); return 1;
    case OSK_CF_GET_INTIMIDATE_SUCCESS: *v = (f32)(subj && osk_quest_intimidate_succeeds(qs, subj)); return 1;
    case OSK_CF_HAS_SPELL: { /* T-QUEST8: the spells scripts gave, the player's starting spells, an NPC's own list */
        if (!subj) return 0;
        *v = (f32)osk_quest_has_spell(qs, subj, RP(p1));
        return 1;
    }
    case OSK_CF_GET_ACTOR_VALUE: case OSK_CF_GET_BASE_ACTOR_VALUE: {
        /* T-SKILLS: p1 = actor value index. Game-owned values (player skills) through the hook, then values scripts
         * set (SetActorValue store), then the NPC_ record default (levelled actors resolved as npc_of does). Was
         * unknown (cond_unknown_pass). */
        if (!subj) return 0;
        int av = (int)p1, base = c->func != OSK_CF_GET_BASE_ACTOR_VALUE ? 0 : av >= OSK_AV_IDX_HEALTH && av <= OSK_AV_IDX_STAMINA ? 2 : 1;
        if (av == OSK_Q_AV_WARD && !base && osk_quest_ward_up(qs, subj)) { *v = 40.f; return 1; } /* T-QUEST8 */
        return osk_quest_actor_value(qs, subj, av, base, v);
    }
    case OSK_CF_IS_IN_DIALOGUE_WITH_PLAYER: *v = (f32)(ctx && subj && subj == ctx->dialogue_actor); return 1;
    case OSK_CF_IS_SCENE_PLAYING: *v = (f32)osk_quest_scene_playing(qs, p1); return 1;
    case OSK_CF_IS_IN_SCENE: *v = (f32)osk_quest_actor_in_scene(qs, subj); return 1;
    case OSK_CF_IS_SCENE_ACTION_COMPLETE: *v = (f32)osk_quest_scene_action_done(qs, p1, p2); return 1;
    case OSK_CF_GET_EVENT_DATA: {
        /* T-QUEST3: CTDA p1 = event data member in the high u16 ("L2", "R1", "K1", "V1", same byte order as ALFD) and
         * the test in the low u16: 0 GetIsID (member == p2, or a ref's base == p2), 1 IsInList (FLST p2), 2 value (V1 /
         * V2 against the comparison value), 3 HasKeyword (location keywords, or the actor's keywords). The member used
         * to be read from the low bytes, so every story-manager node test with event data failed (Favor CLOC nodes,
         * keyword-filtered SCPT nodes). */
        if (!ctx || !ctx->event) return 0;
        u32 sub = p1 & 0xFFFFu, mem = p1 >> 16;
        u32 m = event_member(ctx->event, mem);
        switch (sub) {
        case 0: *v = (f32)(m == p2 || (m && p2 && osk_q_ref_base(qs, m) == p2)); return 1;
        case 1: *v = (f32)(m && p2 && osk_q_form_in_list(qs, p2, m)); return 1;
        case 2: *v = (char)(mem & 0xFF) == 'V' ? (f32)((char)(mem >> 8) == '2' ? ctx->event->value2 : ctx->event->value1) : (f32)m; return 1;
        case 3: {
            if (!m || !p2) { *v = 0; return 1; }
            if (osk_q_fdir(qs, m) == OSK_FOURCC('L', 'C', 'T', 'N')) {
                const OskRecLctn *l = qs->t.lctn ? (const OskRecLctn *)osk_rec_find(qs->t.lctn, m) : NULL;
                int has = 0;
                if (l) { const u32 *k = osk_rec_list(qs->t.lctn, l->keywords, 1); for (u32 i = 0; i < l->keywords.count; i++) has |= k[i] == p2; }
                *v = (f32)has;
                return 1;
            }
            *v = (f32)osk_q_form_has_keyword(qs, m, p2); /* an actor, an item, a magic effect */
            return 1;
        }
        default: return 0;
        }
    }
    case OSK_CF_GET_VM_SCRIPT_VARIABLE: /* T-QUEST7: a variable of a script on reference p1 (the Blackreach lock's isOpen_var) */
    case OSK_CF_GET_VM_QUEST_VARIABLE: {
        const u32 obj = c->func == OSK_CF_GET_VM_SCRIPT_VARIABLE ? RP(p1) : p1;
        const char *name = s_vm_name;
        if (name) {
        } else if (c->str & OSK_AI_STR) { /* a package condition (quest_ai.osk) */
            const u32 o = c->str & ~OSK_AI_STR;
            if (qs->t.aist && o < hdr(qs->t.aist)->count) name = (const char *)qs->t.aist + hdr(qs->t.aist)->rows_offset + o;
        } else if (c->str && qs->t.strd) name = (const char *)qs->t.strd + hdr(qs->t.strd)->rows_offset + c->str;
        if (!name || !qs->vm) return 0;
        if (obj && obj != OSK_PLAYER_REF) osk_quest_vm_attach_on_demand(&(OskQuestVmUser){qs}, qs->vm, obj, 0); /* nothing has touched it yet: what its variables start with */
        /* "::bFoo_var" names the auto property's backing variable; compiled classes keep the "::" prefix (try both) */
        static struct { const OskScriptVM *vm; const void *tab; u32 str, id1, id2; } s_vmvar[64];
        const void *tab = (c->str & OSK_AI_STR) ? qs->t.aist : qs->t.strd;
        const u32 slot = (c->str * 2654435761u) >> 26;
        u32 id1, id2;
        if (s_vm_name) {
            id1 = osk_script_name(qs->vm, name);
            id2 = name[0] == ':' && name[1] == ':' ? osk_script_name(qs->vm, name + 2) : OSK_SCR_NONE;
        } else if (s_vmvar[slot].vm == qs->vm && s_vmvar[slot].tab == tab && s_vmvar[slot].str == c->str) {
            id1 = s_vmvar[slot].id1;
            id2 = s_vmvar[slot].id2;
        } else {
            id1 = osk_script_name(qs->vm, name);
            id2 = (name[0] == ':' && name[1] == ':') ? osk_script_name(qs->vm, name + 2) : OSK_SCR_NONE;
            s_vmvar[slot].vm = qs->vm;
            s_vmvar[slot].tab = tab;
            s_vmvar[slot].str = c->str;
            s_vmvar[slot].id1 = id1;
            s_vmvar[slot].id2 = id2;
        }
        OskScriptValue val;
        int ok = id1 != OSK_SCR_NONE && osk_script_form_get_var(qs->vm, obj, 0, id1, &val) == OSK_OK;
        if (!ok && id2 != OSK_SCR_NONE)
            ok = osk_script_form_get_var(qs->vm, obj, 0, id2, &val) == OSK_OK;
        if (!ok) { *v = 0; return 1; }
        *v = val.type == OSK_SCR_T_FLOAT ? val.v.f : val.type == OSK_SCR_T_OBJECT ? (f32)(val.v.u != 0) : (f32)val.v.i;
        return 1;
    }
    case OSK_CF_GET_IS_CURRENT_PACKAGE: *v = (f32)(subj && p1 && osk_quest_ai_current_package(qs, subj) == p1); return 1;
    case OSK_CF_GET_PLAYER_TEAMMATE: { const u32 *k = osk_q_kv(qs, KV_TEAMMATE, subj, 0, 0); *v = (f32)(k && *k); return 1; }
    case OSK_CF_GET_EQUIPPED: { /* T-QUEST8: an item, or any of a form list */
        const int list = osk_q_is_flst(qs, p1);
        *v = subj && !list ? (f32)osk_q_is_equipped(qs, subj, p1) : 0.f;
        for (u32 i = 0, f; subj && list && (f = osk_q_flst_at(qs, p1, (s32)i)) != 0; i++) if (osk_q_is_equipped(qs, subj, f)) *v = 1.f;
        return 1;
    }
    case OSK_CF_IS_IN_COMBAT: *v = (f32)(fights(qs, subj) != 0); return 1; /* T-QUEST8 */
    case OSK_CF_GET_LOCKED: *v = (f32)(subj && osk_q_ref_is_locked(qs, subj)); return 1; /* T-QUEST8 */
    case OSK_CF_IS_CHILD: *v = (f32)(subj && osk_q_is_child(qs, subj)); return 1;
    default: return more_value(qs, c, subj, ctx, v);
    }
#undef RP
}

f32 osk_q_cond_value(OskQuestSys *qs, u32 func, u32 ref, u32 p1, u32 p2) {
    OskRecCond c;
    memset(&c, 0, sizeof c);
    c.func = (u16)func;
    c.param1 = p1;
    c.param2 = p2;
    const OskCondCtx ctx = {0, ref, OSK_PLAYER_REF, NULL, 0, 0, 0, NULL};
    f32 v = 0.f;
    return func_value(qs, &c, ref, &ctx, &v) ? v : 0.f;
}

static int eval_one(OskQuestSys *qs, const OskRecCond *c, const OskCondCtx *ctx) {
    u32 subj = 0;
    u32 quest = ctx ? ctx->quest : 0;
    switch (c->run_on) {
    case OSK_COND_RUN_SUBJECT: subj = ctx ? ((c->flags & OSK_COND_F_SWAP) ? ctx->target : ctx->subject) : 0; break;
    case OSK_COND_RUN_TARGET: subj = ctx ? ((c->flags & OSK_COND_F_SWAP) ? ctx->subject : ctx->target) : 0; break;
    case OSK_COND_RUN_REFERENCE: subj = c->reference; break;
    case OSK_COND_RUN_ALIAS: subj = c->param3 >= 0 ? osk_quest_alias_ref(qs, quest, (u32)c->param3) : 0; break;
    case OSK_COND_RUN_LINKED_REF: {
        const OskRecRefLoc *l = ctx ? osk_q_refl(qs, ctx->subject) : NULL;
        if (l && l->linked.count) subj = osk_rec_list(qs->t.refl, l->linked, 2)[1];
        break;
    }
    case OSK_COND_RUN_EVENT_DATA: subj = ctx && ctx->event ? event_member(ctx->event, (u32)c->param3) : 0; break;
    case OSK_COND_RUN_COMBAT_TARGET: { /* the subject's combat target */
        const u32 *k = ctx && ctx->subject ? osk_q_kv(qs, KV_COMBAT, ctx->subject, 0, 0) : NULL;
        subj = k && *k && !osk_q_ref_dead(qs, *k) ? *k : 0;
        break;
    }
    case OSK_COND_RUN_PACKAGE_DATA: subj = ctx && c->param3 >= 0 ? pkg_ref(qs, ctx->subject, (u32)c->param3) : 0; break;
    default: break;
    }
    f32 v = 0;
    qs->q2.cond_evals++;
    if (!func_value(qs, c, subj, ctx, &v)) {
        qs->q2.cond_unknown++;
        for (u32 i = 0; i < 16; i++) {
            if (qs->unknown_funcs[i] == c->func) break;
            if (!qs->unknown_funcs[i]) { qs->unknown_funcs[i] = c->func; qs->q2.cond_unknown_funcs_seen++; break; }
        }
        return ctx && ctx->strict ? 0 : qs->cfg.cond_unknown_pass;
    }
    f32 cmp = (c->flags & OSK_COND_F_USE_GLOBAL) ? osk_quest_global(qs, c->value.glob) : c->value.f;
    switch (c->op) {
    case OSK_COND_EQ: return v == cmp;
    case OSK_COND_NE: return v != cmp;
    case OSK_COND_GT: return v > cmp;
    case OSK_COND_GE: return v >= cmp;
    case OSK_COND_LT: return v < cmp;
    case OSK_COND_LE: return v <= cmp;
    default: return 0;
    }
}

#ifndef __vita__
/* OSK_COND_TRACE=3000c36: the first condition that fails, for everything asked on behalf of this quest, or about this person */
static void cond_trace(OskQuestSys *qs, const OskRecCond *c, u32 at, const OskCondCtx *ctx) {
    static u32 q = 1;
    if (q == 1) { const char *e = getenv("OSK_COND_TRACE"); q = e ? (u32)strtoul(e, NULL, 16) : 0; }
    if (!q || !ctx || (ctx->quest != q && ctx->subject != q)) return;
    f32 v = 0.f;
    const int known = func_value(qs, c, ctx->subject, ctx, &v);
    OSK_LOGI("COND %08x subject %08x: condition %u fails: function %u (%08x %08x) run on %u/%d gives %g for the subject%s, wanted %u %g", (unsigned)q, (unsigned)ctx->subject, (unsigned)at,
             (unsigned)c->func, (unsigned)c->param1, (unsigned)c->param2, (unsigned)c->run_on, (int)c->param3, (double)v, known ? "" : " (unknown)", (unsigned)c->op, (double)c->value.f);
}
#endif
int osk_quest_cond_ctda(OskQuestSys *qs, const u32 c[8], const char *name) {
    const OskCondCtx ctx = {.subject = OSK_PLAYER_REF, .strict = 1};
    OskRecCond r;
    memset(&r, 0, sizeof r);
    r.op = (u8)(c[0] >> 5 & 7u), r.flags = (u8)(c[0] & 0x1Fu), r.func = (u16)c[2];
    r.value.glob = c[1], r.param1 = c[3], r.param2 = c[4], r.run_on = (u8)c[5], r.reference = c[6], r.param3 = (s32)c[7];
    s_vm_name = name;
    const int ok = eval_one(qs, &r, &ctx);
    s_vm_name = NULL;
    return ok;
}
int osk_quest_cond_eval(OskQuestSys *qs, OskRecCondRef ref, const OskCondCtx *ctx) {
    if (!ref.count || !qs->conds) return 1;
    if (ref.first + ref.count > qs->ncond) return 1;
    return osk_quest_cond_eval_list(qs, qs->conds + ref.first, ref.count, ctx);
}

/* T-QUEST: same over any condition array (quest_ai.osk 'AICN' pool). */
int osk_quest_cond_eval_list(OskQuestSys *qs, const OskRecCond *c, u32 n, const OskCondCtx *ctx) {
    if (!n || !c) return 1;
    OskRecCondRef ref = {0, n};
    int all = 1, group = 0, in_group = 0;
    for (u32 i = 0; i < ref.count; i++) {
        int r = eval_one(qs, &c[i], ctx);
        group = in_group ? (group || r) : r;
        in_group = 1;
        if (!(c[i].flags & OSK_COND_F_OR)) {  /* closes the group */
            if (!group) {
                all = 0;
#ifndef __vita__
                cond_trace(qs, &c[i], i, ctx);
#endif
                break;
            }
            in_group = 0;
        }
    }
    if (in_group && !group) all = 0;  /* trailing OR run */
    return all;
}

/* T-QUEST8: a story event cannot start a quest whose required "from event" alias the event's own reference or location does
 * not fit (WIRentRoomWalkTo wants an innkeeper: the crowd event of a sparring match started it, and the crowd's quest
 * never ran; CWFortObserver wants a fort whose defenders are dead: it took Fort Hraggstad after the first three). Conditions on the quest's other aliases, not filled yet, are not asked. An event of a script (SCPT)
 * carries what the script gave it: no reference at all does not fit either. */
int osk_q2_event_fits(OskQuestSys *qs, int qi, const OskStoryEvent *ev) {
    const OskRecQust *q = &qs->qrows[qi];
    const u32 quest = qs->qkeys[qi];
    const OskRecQcnd *qc = osk_q2_qcnd(qs, quest);
    if (!qc) return 1;
    const OskRecQuestAliasCond *ac = (const OskRecQuestAliasCond *)osk_rec_list(qs->t.qcnd, qc->aliases, 8);
    const OskRecQuestAlias *a = (const OskRecQuestAlias *)osk_q_list(qs->t.qust, q->aliases, 16);
    for (u32 i = 0; i < qc->aliases.count; i++) {
        const u32 ed = ac[i].event_data;
        const int ref = ac[i].kind == OSK_QALIAS_REF;
        if (!ed || (ed & 0x80000000u) || (ed & 0xFF) != (ref ? 'R' : 'L')) continue;
        u32 k = 0;
        while (k < q->aliases.count && (a[k].id != ac[i].alias_id || a[k].kind != ac[i].kind)) k++;
        if (k == q->aliases.count || (a[k].flags & OSK_QALIAS_F_OPTIONAL)) continue;
        const u32 f = event_member(ev, ed & 0xFFFF);
        if (!f) {
            if (ref && ev->type == OSK_FOURCC('S', 'C', 'P', 'T')) return 0;
            continue;
        }
        const OskRecCondRef cr = ac[i].cond;
        int ask = cr.count && cr.first + cr.count <= qs->ncond;
        for (u32 n = 0; ask && n < cr.count; n++) {
            const OskRecCond *c = &qs->conds[cr.first + n];
            ask = !(c->flags & OSK_COND_F_USE_ALIASES) && c->run_on != OSK_COND_RUN_ALIAS;
        }
        OskCondCtx ctx = {quest, f, OSK_PLAYER_REF, ev, 0, 0, 0, NULL};
        if (ask && !osk_quest_cond_eval(qs, cr, &ctx)) return 0;
    }
    return 1;
}

/* ---------------------------------------------------------------- condition alias fill */
static int alias_already_used(const OskQuestSys *qs, int qi, u32 form) {
    const OskRecQust *q = &qs->qrows[qi];
    for (u32 i = 0; i < q->aliases.count; i++) if (qs->alias_fill[q->aliases.first + i] == form) return 1;
    return 0;
}

/* 1 when the conditions can only pass for an actor. Evaluates the list three-valued (pass / fail / unknown) for a
 * generic non-actor reference: functions that read actor data (factions, race, sex, voice type, relationship rank,
 * class, essential, level) have a fixed value for any non-actor in func_value; everything else is unknown. If the
 * AND of the OR groups fails, the fill skips the ~45k non-actor rows (T-QSPIKE; was AND-level checks only). */
static int conds_need_actor(OskQuestSys *qs, OskRecCondRef ref) {
    if (!ref.count || ref.first + ref.count > qs->ncond) return 0;
    const OskRecCond *c = qs->conds + ref.first;
    int group = 0, in_group = 0; /* group: 1 pass, 0 fail, -1 unknown */
    for (u32 i = 0; i < ref.count; i++) {
        int r = -1;
        if (c[i].run_on == OSK_COND_RUN_SUBJECT && !(c[i].flags & (OSK_COND_F_SWAP | OSK_COND_F_USE_PACKDATA))) {
            int known = 1;
            f32 v = 0.f;
            switch (c[i].func) {
            case OSK_CF_GET_IN_FACTION: case OSK_CF_GET_IS_RACE: case OSK_CF_GET_IS_VOICE_TYPE: case OSK_CF_GET_IS_CLASS:
            case OSK_CF_IS_ESSENTIAL: case OSK_CF_GET_RELATIONSHIP_RANK: v = 0.f; break;
            case OSK_CF_GET_FACTION_RANK: v = -1.f; break;
            case OSK_CF_GET_LEVEL: v = 1.f; break;
            case OSK_CF_GET_IS_SEX: v = (f32)(c[i].param1 == 0); break; /* no NPC_: "male" */
            default: known = 0; break;
            }
            if (known) {
                f32 k = (c[i].flags & OSK_COND_F_USE_GLOBAL) ? osk_quest_global(qs, c[i].value.glob) : c[i].value.f;
                switch (c[i].op) {
                case OSK_COND_EQ: r = v == k; break;
                case OSK_COND_NE: r = v != k; break;
                case OSK_COND_GT: r = v > k; break;
                case OSK_COND_GE: r = v >= k; break;
                case OSK_COND_LT: r = v < k; break;
                case OSK_COND_LE: r = v <= k; break;
                default: r = 0; break;
                }
            }
        }
        if (!in_group) group = r;
        else if (group == 1 || r == 1) group = 1;
        else if (group == 0 && r == 0) group = 0;
        else group = -1;
        in_group = 1;
        if (!(c[i].flags & OSK_COND_F_OR)) {
            if (group == 0) return 1;
            in_group = 0;
        }
    }
    return in_group && group == 0;
}

/* T-QSPIKE: an AND-level "HasRefType(T) == 1" on the subject limits the candidates to the refs listed with type T in
 * some location: a range of the (type, ref) index, in ref order = REFL table order. Returns T, or 0. */
static u32 conds_reftype(OskQuestSys *qs, OskRecCondRef ref) {
    if (!qs->nlcrt || !ref.count || ref.first + ref.count > qs->ncond) return 0;
    const OskRecCond *c = qs->conds + ref.first;
    for (u32 i = 0; i < ref.count; i++) {
        if ((c[i].flags & (OSK_COND_F_OR | OSK_COND_F_SWAP | OSK_COND_F_USE_GLOBAL | OSK_COND_F_USE_PACKDATA)) ||
            (i && (c[i - 1].flags & OSK_COND_F_OR)))
            continue;
        if (c[i].func != OSK_CF_HAS_REF_TYPE || c[i].run_on != OSK_COND_RUN_SUBJECT || !c[i].param1) continue;
        f32 k = c[i].value.f;
        int p0, p1;
        switch (c[i].op) {
        case OSK_COND_EQ: p0 = 0.f == k; p1 = 1.f == k; break;
        case OSK_COND_NE: p0 = 0.f != k; p1 = 1.f != k; break;
        case OSK_COND_GT: p0 = 0.f > k; p1 = 1.f > k; break;
        case OSK_COND_GE: p0 = 0.f >= k; p1 = 1.f >= k; break;
        case OSK_COND_LT: p0 = 0.f < k; p1 = 1.f < k; break;
        case OSK_COND_LE: p0 = 0.f <= k; p1 = 1.f <= k; break;
        default: p0 = 1; p1 = 1; break;
        }
        if (!p0 && p1) return c[i].param1;
    }
    return 0;
}
/* Cache key of an alias search (0 = not cacheable: a condition reads an alias that is still empty, so the result
 * can change while this quest's aliases fill). */
static u32 fill_key(const OskQuestSys *qs, u32 quest, const OskRecQuestAliasCond *m) {
    if (m->cond.first + m->cond.count > qs->ncond) return 0;
    const OskRecCond *c = qs->conds + m->cond.first;
    u32 h = 2166136261u;
    for (u32 i = 0; i < m->cond.count; i++) {
        if (c[i].run_on == OSK_COND_RUN_ALIAS && (c[i].param3 < 0 || !osk_quest_alias_ref((OskQuestSys *)qs, quest, (u32)c[i].param3))) return 0;
        if ((c[i].flags & OSK_COND_F_USE_ALIASES) &&
            (!osk_quest_alias_ref((OskQuestSys *)qs, quest, c[i].param1) || (c[i].param2 && !osk_quest_alias_ref((OskQuestSys *)qs, quest, c[i].param2))))
            return 0;
        const u8 *b = (const u8 *)&c[i];
        for (u32 k = 0; k < sizeof *c; k++) h = (h ^ b[k]) * 16777619u;
    }
    u32 extra[4] = {m->flags, m->hint, m->hint_form, quest};
    for (u32 k = 0; k < 4; k++) h = (h ^ extra[k]) * 16777619u;
    return h ? h : 1;
}

static void fill_trace(OskQuestSys *qs, u32 quest, const OskRecQuestAlias *a, const OskRecQuestAliasCond *mine, u32 us, u32 found) {
    static s32 trace_us = -2; /* OSK_FILL_TRACE=<us>: log fills slower than that (empty or 1: 3000) */
    if (trace_us == -2) {
        const char *e = getenv("OSK_FILL_TRACE");
        trace_us = e ? (*e ? atoi(e) : 3000) : -1;
        if (trace_us == 1) trace_us = 3000;
    }
    if (trace_us < 0 || us < (u32)trace_us) return;
    const OskRecCond *c0 = qs->conds + mine->cond.first;
    for (u32 k = 0; k < mine->cond.count; k++)
        OSK_LOGW("FILL %s #%u kind %u hint %u/%08x flags %x: cond %u func %u run %u fl %x p1 %x p2 %x op %u v %g", osk_quest_edid(qs, quest),
                 a->id, a->kind, mine->hint, mine->hint_form, mine->flags, k, c0[k].func, c0[k].run_on, c0[k].flags, c0[k].param1,
                 c0[k].param2, c0[k].op, (double)c0[k].value.f);
    OSK_LOGW("FILL %s #%u: %u us found %08x", osk_quest_edid(qs, quest), a->id, us, found);
}

static int fill_end(OskQuestSys *qs, u32 quest, const OskRecQuestAlias *a, QFillScan *sc, u64 t0, u32 found, u32 *out) {
    const OskRecQuestAliasCond *mine = (const OskRecQuestAliasCond *)sc->mine;
    sc->us += (u32)(osk_time_us() - t0);
    fill_trace(qs, quest, a, mine, sc->us, found);
    if (sc->us > qs->q2.alias_fill_us_max) qs->q2.alias_fill_us_max = sc->us;
    if (found) qs->q2.alias_cond_filled++;
    else qs->q2.alias_cond_failed++;
    sc->active = 0;
    *out = found;
    return 1;
}

u32 osk_q2_fill_alias(OskQuestSys *qs, int qi, const OskRecQuestAlias *a) {
    QFillScan sc;
    memset(&sc, 0, sizeof sc);
    u32 f = 0;
    osk_q2_fill_alias_step(qs, qi, a, &sc, 0, &f);
    return f;
}

int osk_q2_alias_free(OskQuestSys *qs, const OskRecQuestAlias *a, u32 form, int state) {
    if (state && !(a->flags & OSK_QALIAS_F_ALLOW_DEAD_RT) && ref_dead(qs, form)) return 0;
    if (state && !(a->flags & OSK_QALIAS_F_ALLOW_DISABLED) && osk_quest_ref_disabled(qs, form) && !osk_q_ref_container(qs, form)) return 0;
    return (a->flags & OSK_QALIAS_F_ALLOW_RESERVED_RT) || !osk_q_reserved(qs, form);
}

/* The conditions of an alias that is given its form (a named reference, a unique actor, the event's) hold for that form
 * too, or the alias stays empty: "the steward" of Compelling Tribute is the Rift's for an Imperial and the Reach's for a
 * Stormcloak, each a named reference forced into one alias if the player is on that side; the evidence chest of the jail
 * is that of the hold. */
int osk_q2_alias_fits(OskQuestSys *qs, int qi, const OskRecQuestAlias *a, u32 form) {
    const u32 quest = qs->qkeys[qi];
    const OskRecQcnd *qc = osk_q2_qcnd(qs, quest);
    const OskRecQuestAliasCond *ac = qc ? (const OskRecQuestAliasCond *)osk_rec_list(qs->t.qcnd, qc->aliases, 8) : NULL;
    for (u32 i = 0; ac && i < qc->aliases.count; i++) {
        if (ac[i].alias_id != a->id || ac[i].kind != a->kind) continue;
        if (!ac[i].cond.count) return 1;
        const OskCondCtx ctx = {quest, form, OSK_PLAYER_REF, qs->cur_event, 0, 0, 0, NULL};
        const int ok = osk_quest_cond_eval(qs, ac[i].cond, &ctx);
        static s8 trace = -1;
        if (trace < 0) trace = getenv("OSK_STORY_TRACE") != NULL;
        if (!ok && trace) OSK_LOGI("story: %s alias %u: not %08x, its conditions fail%s", osk_quest_edid(qs, quest), a->id, form,
                                   a->flags & OSK_QALIAS_F_OPTIONAL ? "" : " (required)");
        return ok;
    }
    return 1;
}

int osk_q2_fill_alias_step(OskQuestSys *qs, int qi, const OskRecQuestAlias *a, QFillScan *sc, u64 deadline, u32 *out) {
    u32 quest = qs->qkeys[qi];
    *out = 0;
    u64 t0 = osk_time_us();
    OskCondCtx ctx = {quest, 0, OSK_PLAYER_REF, qs->cur_event, 0, 0, 0, NULL};
    const OskRecQuestAliasCond *mine = (const OskRecQuestAliasCond *)sc->mine;
    if (!sc->active) {
        memset(sc, 0, sizeof *sc);
        mine = NULL;
        const OskRecQcnd *qc = osk_q2_qcnd(qs, quest);
        if (!qc) return 1;
        const OskRecQuestAliasCond *ac = (const OskRecQuestAliasCond *)osk_rec_list(qs->t.qcnd, qc->aliases, 8);
        for (u32 i = 0; i < qc->aliases.count; i++) if (ac[i].alias_id == a->id && ac[i].kind == a->kind) { mine = &ac[i]; break; }
        if (!mine) return 1;
        sc->mine = mine;
        /* from the story event that started the quest: what the event names or nobody (TESV.exe 0x570df0, 0x574020, case 3). It was
         * looked for in the whole game when the event named nobody: a thing taken that is no person's sent the hired thugs of anyone */
        if (mine->event_data && qs->cur_event) {
            const u32 f = event_member(qs->cur_event, mine->event_data & 0xFFFF);
            if (f && osk_q2_alias_free(qs, a, f, 0) && osk_q2_alias_fits(qs, qi, a, f)) qs->q2.alias_event_filled++, *out = f;
            return 1;
        }
        if (!mine->cond.count) return 1;
        if (mine->cond.first + mine->cond.count <= qs->ncond) { /* an AND-level condition that ignores the subject and
                                                                  * fails fails for every candidate: no scan */
            const OskRecCond *c = qs->conds + mine->cond.first;
            for (u32 i = 0; i < mine->cond.count; i++) {
                if ((c[i].flags & OSK_COND_F_OR) || (i && (c[i - 1].flags & OSK_COND_F_OR))) continue;
                switch (c[i].func) {
                case OSK_CF_GET_GLOBAL_VALUE: case OSK_CF_GET_QUEST_RUNNING: case OSK_CF_GET_STAGE: case OSK_CF_GET_STAGE_DONE:
                case OSK_CF_GET_QUEST_COMPLETED: break;
                default: continue;
                }
                if (c[i].run_on != OSK_COND_RUN_SUBJECT && c[i].run_on != OSK_COND_RUN_REFERENCE) continue;
                if (!eval_one(qs, &c[i], &ctx)) { qs->q2.alias_cond_failed++; return 1; }
            }
        }
        if (a->kind == OSK_QALIAS_LOC) { /* ~640 locations: resumable when deadline is set */
            if (!qs->t.lctn) return fill_end(qs, quest, a, sc, t0, 0, out);
            sc->best = 1e30f;
            sc->active = 2;
        }
        if (sc->active != 2) {
            if (!qs->t.refl) return fill_end(qs, quest, a, sc, t0, 0, out);
            sc->closest = (mine->flags & 0x2000) != 0;
            sc->actors_only = mine->hint == OSK_QAHINT_ACTOR || mine->hint == OSK_QAHINT_KEYWORD || conds_need_actor(qs, mine->cond);
            sc->key = fill_key(qs, quest, mine);
            __typeof__(&qs->fill_cache[0]) fc = NULL;
            for (u32 k = 0; sc->key && k < 4; k++)
                if (qs->fill_cache[k].gen == qs->fill_gen && qs->fill_cache[k].key == sc->key) fc = &qs->fill_cache[k];
            if (fc) { /* same search earlier in this start: first candidate no alias took yet */
                u32 found = 0;
                for (u32 k = 0; k < fc->n && !found; k++) if ((a->flags & OSK_QALIAS_F_ALLOW_REUSE) || !alias_already_used(qs, qi, fc->cand[k])) found = fc->cand[k];
                if (found || fc->full) return fill_end(qs, quest, a, sc, t0, found, out);
                /* every cached candidate used and the list was capped: full scan, no new cache entry */
            }
            sc->write_cache = sc->key && !fc;
            sc->best = 1e30f;
            sc->reftype = conds_reftype(qs, mine->cond);
            sc->active = 1;
        }
    }
    if (sc->active == 2) { /* resumable location scan */
        const OskRecTableHeader *lh = hdr(qs->t.lctn);
        const u32 *lkeys = (const u32 *)((const u8 *)qs->t.lctn + lh->keys_offset);
        const u32 lstart = sc->cursor;
        for (; sc->cursor < lh->count; sc->cursor++) {
            if (deadline && sc->cursor != lstart && !(sc->cursor & 3) && osk_time_us() >= deadline) {
                sc->us += (u32)(osk_time_us() - t0);
                return 0;
            }
            /* one another alias of the quest holds is taken (CR07: the place the fugitive runs to is not the one left) */
            if (!(a->flags & OSK_QALIAS_F_ALLOW_REUSE) && alias_already_used(qs, qi, lkeys[sc->cursor])) continue;
            if (!osk_q2_alias_free(qs, a, lkeys[sc->cursor], 0)) continue;
            const int cleared = osk_quest_location_cleared(qs, lkeys[sc->cursor], 0);
            if (cleared && !(a->flags & OSK_QALIAS_F_ALLOW_CLEARED)) continue;
            ctx.subject = lkeys[sc->cursor];
            if (osk_quest_cond_eval(qs, mine->cond, &ctx)) { /* one of all that fit, by chance; a cleared one only when there is no other */
                const f32 d = osk_q_rand01(qs) + (cleared ? 2.f : 0.f);
                if (d < sc->best) { sc->best = d; sc->found = lkeys[sc->cursor]; }
            }
            if (deadline && osk_time_us() >= deadline) {
                sc->cursor++;
                sc->us += (u32)(osk_time_us() - t0);
                return 0;
            }
        }
        return fill_end(qs, quest, a, sc, t0, sc->found, out);
    }
    /* ---- the reference scan (resumable) */
    const OskRecTableHeader *h = hdr(qs->t.refl);
    const u32 *keys = (const u32 *)((const u8 *)qs->t.refl + h->keys_offset);
    const OskRecRefLoc *rows = (const OskRecRefLoc *)((const u8 *)qs->t.refl + h->rows_offset);
    const int allow_dead = (mine->flags & 0x10) != 0, allow_disabled = (mine->flags & OSK_QALIAS_F_ALLOW_DISABLED) != 0;
    const int reuse = (a->flags & OSK_QALIAS_F_ALLOW_REUSE) != 0;
    const int in_loaded = (mine->flags & 0x20u) != 0; /* "In Loaded Area" */
    u32 rt_first = 0, rt_n = 0; /* reftype: index range of the type (static data: a suspended scan keeps only cursor) */
    if (sc->reftype) {
        osk_q2_lcrt_build(qs);
        rt_first = lcrt_lower(qs, sc->reftype, 0);
        rt_n = (sc->reftype == 0xFFFFFFFFu ? qs->nlcrt : lcrt_lower(qs, sc->reftype + 1, 0)) - rt_first;
    }
    const u32 n = sc->reftype ? rt_n : sc->actors_only ? qs->nactor_rows : h->count;
    /* forms the quest's aliases hold now (no reuse within a quest) */
    const OskRecQust *q = &qs->qrows[qi];
    u32 used[64], nused = 0;
    int used_all = q->aliases.count <= 64;
    for (u32 i = 0; used_all && i < q->aliases.count; i++) {
        u32 f = qs->alias_fill[q->aliases.first + i];
        if (f) used[nused++] = f;
    }
    const u32 start = sc->cursor;
    for (; sc->cursor < n; sc->cursor++) {
        if (deadline && sc->cursor != start && !(sc->cursor & 3) && osk_time_us() >= deadline) {
            sc->us += (u32)(osk_time_us() - t0);
            return 0;
        }
        u32 row;
        if (sc->reftype) {
            const u32 k = rt_first + sc->cursor, ref = qs->lcrt[2 * k + 1];
            if (sc->cursor && qs->lcrt[2 * k - 1] == ref) continue; /* listed by several locations */
            const OskRecRefLoc *rr = (const OskRecRefLoc *)osk_rec_find(qs->t.refl, ref);
            if (!rr) continue; /* not a script-relevant ref: the table scan would not see it either */
            row = (u32)(rr - rows);
        } else row = sc->actors_only ? qs->actor_rows[sc->cursor] : sc->cursor;
        const OskRecRefLoc *r = &rows[row];
        if (sc->actors_only && !(r->flags & OSK_REFL_ACTOR)) continue;
        if (mine->hint == OSK_QAHINT_BASE && r->base != mine->hint_form) continue;
        if ((mine->hint == OSK_QAHINT_ACTOR || mine->hint == OSK_QAHINT_KEYWORD) && !(r->flags & OSK_REFL_ACTOR)) continue;
        if (mine->hint == OSK_QAHINT_LOCATION && !loc_is_or_child(qs, r->location, mine->hint_form)) continue;
        u32 f = keys[row];
        osk_q_refl_prime(qs, f, r); /* the checks below look the subject up by form: no binary search */
        if (!allow_disabled && osk_quest_ref_disabled(qs, f)) continue;
        if (!allow_dead && (r->flags & OSK_REFL_ACTOR) && ref_dead(qs, f)) continue;
        if (!osk_q2_alias_free(qs, a, f, 0)) continue;
        if (in_loaded && !osk_q_ref_loaded(qs, f)) continue; /* (people about him, not a child of another town) */
        if (reuse) { /* (the Pale's steward is its Jarl: BYOHHousePale) */
        } else if (used_all) {
            u32 k = 0;
            while (k < nused && used[k] != f) k++;
            if (k < nused) continue;
        } else if (alias_already_used(qs, qi, f)) continue;
        ctx.subject = f;
        if (!osk_quest_cond_eval(qs, mine->cond, &ctx)) {
            if (deadline && osk_time_us() >= deadline) {
                sc->cursor++;
                sc->us += (u32)(osk_time_us() - t0);
                return 0;
            }
            continue;
        }
        /* the nearest, or one of all that fit by chance: a random "distance" (the list kept is then a random sample, too) */
        f32 d = osk_q_rand01(qs);
        if (sc->closest) { /* (where they are now, not where they were placed) */
            f32 p[3];
            u32 w = 0, c = 0;
            if (!osk_q_ref_loc(qs, f, p, NULL, &w, &c)) memcpy(p, r->pos, 12), w = r->world, c = r->cell;
            d = dist3(p, qs->player_pos) + (c != qs->player_cell || (!c && w != qs->player_world) ? 1e9f : 0.f);
        }
        if (sc->write_cache) { /* keep the 32 first matches for the next identical alias of this start */
            u32 at = sc->cn < 32 ? sc->cn++ : 32;
            if (at == 32) { if (d >= sc->cd[31]) goto pick; at = 31; }
            while (at > 0 && sc->cd[at - 1] > d) { sc->cd[at] = sc->cd[at - 1]; sc->cand[at] = sc->cand[at - 1]; at--; }
            sc->cd[at] = d;
            sc->cand[at] = f;
        }
    pick:
        if (d < sc->best) { sc->best = d; sc->found = f; }
    }
    if (sc->write_cache) {
        __typeof__(&qs->fill_cache[0]) e = &qs->fill_cache[qs->fill_cache_next];
        qs->fill_cache_next = (qs->fill_cache_next + 1) & 3;
        e->gen = qs->fill_gen;
        e->key = sc->key;
        e->n = sc->cn;
        e->full = sc->cn < 32; /* 1 = the list holds every match */
        memcpy(e->cand, sc->cand, sizeof e->cand);
    }
    return fill_end(qs, quest, a, sc, t0, sc->found, out);
}

void osk_quest_note_dialogue(OskQuestSys *qs, u32 actor, u32 info) {
    if (actor) osk_q_kv(qs, KV_TALKED, actor, 0, 1);
    if (info) osk_q_kv(qs, KV_SAID, info, 0, 1);
}
int osk_quest_info_said(const OskQuestSys *qs, u32 info) { return osk_q_kv((OskQuestSys *)qs, KV_SAID, info, 0, 0) != NULL; }

const OskQuestTables *osk_quest_tables(const OskQuestSys *qs) { return &qs->t; }
OskScriptVM *osk_quest_vm(const OskQuestSys *qs) { return qs->vm; }
const void *osk_quest_bindings(const OskQuestSys *qs) { return qs->bind; }
const char *osk_quest_strp(const OskQuestSys *qs, u32 off) { return osk_q_str(qs, off); }
const char *osk_quest_strd(const OskQuestSys *qs, u32 off) {
    const OskRecTableHeader *h = (const OskRecTableHeader *)qs->t.strd;
    return h && off < h->count ? (const char *)qs->t.strd + h->rows_offset + off : "";
}
u32 osk_quest_priority(const OskQuestSys *qs, u32 quest) {
    int i = osk_q_index(qs, quest);
    return i < 0 ? 0 : qs->qrows[i].priority;
}

/* issue #4: an actor's NPC_ spell list (SPLO, its template's where it uses that) holds `spell` (e.g. AbDragonFrost: a frost dragon's breath). */
int osk_quest_npc_has_spell(OskQuestSys *qs, u32 ref, u32 spell) {
    const OskRecNpc *n = qs && ref && ref != OSK_PLAYER_REF ? osk_q_actor_npc_part(qs, ref, OSK_TPL_SPELL_LIST) : NULL;
    if (!n && qs && ref && ref != OSK_PLAYER_REF) n = npc_of(qs, ref);
    if (!n) return 0;
    const u32 *sp = osk_rec_list(qs->t.npc, n->spells, 1);
    for (u32 i = 0; i < n->spells.count; i++)
        if (sp[i] == spell) return 1;
    return 0;
}
