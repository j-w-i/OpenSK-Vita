/* Player skills (T-SKILLS). See skills.h. */
#include "game/skills.h"
#include "core/log.h"

#include "game/num.h"
#include "game/play_perks.h"

#include <math.h>
#include <string.h>

/* what osk_skills_save_apply takes back: nothing in play goes past it */
#define MAX_XP 1e9f
#define MAX_LEVEL_XP 1e7f
#define MAX_MOD 1e6f

OSK_STATIC_ASSERT(sizeof(OskSkillsSave) == 360, "OskSkillsSave size");

static int bad(int k) { return k < 0 || k >= OSK_SKILL_COUNT; }
static f32 clampf(f32 v, f32 lo, f32 hi) { return v < lo ? lo : v > hi ? hi : v; }

void osk_skills_defaults(OskSkillCurve curve[OSK_SKILL_COUNT], OskSkillGmst *g) {
    /* AVSK of Skyrim.esm + Update.esm (osk-records 'AVIF' report; matches UESP Skyrim:Adept; Update.esm sets the
     * Smithing use mult to 1, Skyrim.esm has 160): use mult, use offset, improve mult, improve offset, skill order
     * One-Handed .. Enchanting */
    static const f32 k[OSK_SKILL_COUNT][4] = {
        {6.3f, 0, 2, 0},     {5.95f, 0, 2, 0},     {9.3f, 0, 2, 0},     {8.1f, 0, 2, 0},     {1, 0, .25f, 300},
        {3.8f, 0, 2, 0},     {4, 0, 2, 0},         {8.1f, 0, .25f, 250}, {45, 10, .25f, 300}, {11.25f, 0, .5f, 120},
        {.75f, 0, 1.6f, 65}, {.36f, 0, 2, 0},      {3, 0, 2, 0},        {2.1f, 0, 2, 0},     {1.35f, 0, 2, 0},
        {4.6f, 0, 2, 0},     {2, 0, 2, 0},         {900, 0, 1, 170},
    };
    if (curve)
        for (int i = 0; i < OSK_SKILL_COUNT; i++) {
            curve[i].use_mult = k[i][0];
            curve[i].use_offset = k[i][1];
            curve[i].improve_mult = k[i][2];
            curve[i].improve_offset = k[i][3];
        }
    if (g) {
        g->use_curve = 1.95f;
        g->level_up_base = 75.f;
        g->level_up_mult = 25.f;
        g->xp_per_rank = 1.f;
    }
}

void osk_skills_init(OskPlayerSkills *s) {
    memset(s, 0, sizeof *s);
    osk_skills_defaults(s->curve, &s->g);
    osk_skills_new_character(s, 0, NULL);
}

void osk_skills_race_boosts(const u8 race_skill_boosts[14], u8 out[OSK_SKILL_COUNT]) {
    memset(out, 0, OSK_SKILL_COUNT);
    if (!race_skill_boosts) return;
    for (int i = 0; i < 7; i++) {
        int av = race_skill_boosts[i * 2];
        if (osk_av_is_skill(av)) out[av - OSK_AV_FIRST_SKILL] = (u8)(out[av - OSK_AV_FIRST_SKILL] + race_skill_boosts[i * 2 + 1]);
    }
}

void osk_skills_new_character(OskPlayerSkills *s, u32 race, const u8 boost[OSK_SKILL_COUNT]) {
    for (int i = 0; i < OSK_SKILL_COUNT; i++) {
        s->boost[i] = boost ? boost[i] : 0;
        s->base[i] = clampf(OSK_SKILL_START + (f32)s->boost[i], 0.f, OSK_SKILL_MAX);
        s->mod[i] = 0.f;
        s->xp[i] = 0.f;
        s->xp_mult[i] = 1.f;
    }
    s->xp_stone_mask = 0;
    s->xp_rested = OSK_SKILL_RESTED_NONE;
    s->xp_werewolf = 0;
    s->race = race;
    s->level = 1;
    s->level_xp = 0.f;
    s->uses = s->skill_ups = s->level_ups = s->perk_points = 0;
    memset(s->attribute_ups, 0, sizeof s->attribute_ups);
    memset(s->legendary, 0, sizeof s->legendary);
    s->perk_count = 0;
    s->trained = 0;
    s->dragon_souls = 0;
    s->rev++;
}

void osk_skills_set_race(OskPlayerSkills *s, u32 race, const u8 boost[OSK_SKILL_COUNT]) {
    for (int i = 0; i < OSK_SKILL_COUNT; i++) {
        u8 nb = boost ? boost[i] : 0;
        s->base[i] = clampf(s->base[i] + (f32)nb - (f32)s->boost[i], 0.f, OSK_SKILL_MAX);
        s->boost[i] = nb;
    }
    s->race = race;
    s->rev++;
}

f32 osk_skill_xp_for_level(const OskSkillCurve *c, f32 level, f32 use_curve) {
    if (level < 1.f) level = 1.f;
    return c->improve_mult * powf(level, use_curve) + c->improve_offset;
}

f32 osk_skills_char_xp_for_level(const OskSkillGmst *g, u32 level) {
    return g->level_up_base + (f32)(level ? level : 1) * g->level_up_mult;
}

f32 osk_skills_xp_needed(const OskPlayerSkills *s, int skill) {
    if (bad(skill)) return 0.f;
    return osk_skill_xp_for_level(&s->curve[skill], floorf(s->base[skill]), s->g.use_curve);
}

f32 osk_skills_level_xp_needed(const OskPlayerSkills *s) { return osk_skills_char_xp_for_level(&s->g, s->level); }

/* One skill level gained: base + 1, character XP, event. */
static void skill_up(OskPlayerSkills *s, int skill, int trained) {
    OskSkillEvent e;
    memset(&e, 0, sizeof e);
    e.skill = skill;
    e.char_level = s->level;
    f32 need = osk_skills_level_xp_needed(s);
    e.meter_start = need > 0.f ? clampf(s->level_xp / need, 0.f, 1.f) : 0.f;
    s->base[skill] = floorf(s->base[skill]) + 1.f;
    if (s->base[skill] > OSK_SKILL_MAX) s->base[skill] = OSK_SKILL_MAX;
    e.skill_level = (u32)s->base[skill];
    const int waited = osk_skills_level_waiting(s);
    s->level_xp = osk_f32_in(s->level_xp + s->base[skill] * s->g.xp_per_rank, 0.f, MAX_LEVEL_XP);
    e.leveled = (u8)(!waited && osk_skills_level_waiting(s));
    e.meter_end = need > 0.f ? clampf(s->level_xp / need, 0.f, 1.f) : 0.f;
    e.trained = (u8)trained;
    s->skill_ups++;
    s->rev++;
    if (s->on_event) s->on_event(s->user, &e);
}

void osk_skills_add_xp(OskPlayerSkills *s, int skill, f32 xp) {
    if (bad(skill) || !(xp > 0.f) || s->base[skill] >= OSK_SKILL_MAX) return;
    s->xp[skill] = osk_f32_in(s->xp[skill] + xp, 0.f, MAX_XP);
    for (int guard = 0; guard < 100 && s->base[skill] < OSK_SKILL_MAX; guard++) {
        f32 need = osk_skills_xp_needed(s, skill);
        if (!(need > 0.f) || s->xp[skill] < need) break;
        s->xp[skill] -= need;
        skill_up(s, skill, 0);
    }
    if (s->base[skill] >= OSK_SKILL_MAX) s->xp[skill] = 0.f;
    s->rev++;
}

u32 osk_skills_stone_group(int skill) {
    if (skill >= 0 && skill < 6) return OSK_SKILL_STONE_WARRIOR;
    if (skill >= 6 && skill < 12) return OSK_SKILL_STONE_THIEF;
    if (skill >= 12 && skill < OSK_SKILL_COUNT) return OSK_SKILL_STONE_MAGE;
    return 0u;
}

void osk_skills_set_xp_flags(OskPlayerSkills *s, u32 stone_mask, int rested_tier, int is_werewolf) {
    if (!s) return;
    s->xp_stone_mask = stone_mask & (OSK_SKILL_STONE_WARRIOR | OSK_SKILL_STONE_THIEF | OSK_SKILL_STONE_MAGE | OSK_SKILL_STONE_LOVER);
    if (rested_tier < OSK_SKILL_RESTED_NONE) rested_tier = OSK_SKILL_RESTED_NONE;
    if (rested_tier > OSK_SKILL_LOVERS_COMFORT) rested_tier = OSK_SKILL_LOVERS_COMFORT;
    s->xp_rested = (u8)rested_tier;
    s->xp_werewolf = (u8)(is_werewolf ? 1 : 0);
    s->rev++;
}

void osk_skills_set_xp_mult(OskPlayerSkills *s, int skill, f32 mult) {
    if (!s) return;
    mult = mult > 0.f ? osk_f32_in(mult, 0.f, MAX_MOD) : 1.f;
    if (skill < 0) {
        for (int i = 0; i < OSK_SKILL_COUNT; i++) s->xp_mult[i] = mult;
    } else if (!bad(skill)) {
        s->xp_mult[skill] = mult;
    } else {
        return;
    }
    s->rev++;
}

void osk_skills_set_perks(OskPlayerSkills *s, const OskPerkOwner *o) { if (s) s->perk_owner = o; }

static int use_by_perks(const OskPlayerSkills *s) { return s->perk_owner && osk_perks_entry_count(s->perk_owner, OSK_EP_MODIFY_SKILL_USE); }

f32 osk_skills_xp_mult(const OskPlayerSkills *s, int skill) {
    if (!s || bad(skill)) return 1.f;
    f32 mult = (s->xp_mult[skill] > 0.f && s->xp_mult[skill] == s->xp_mult[skill]) ? s->xp_mult[skill] : 1.f;
    if (use_by_perks(s)) return mult;
    const u32 grp = osk_skills_stone_group(skill);
    if (grp && (s->xp_stone_mask & grp)) mult *= 1.20f;
    const int has_lover = (s->xp_stone_mask & OSK_SKILL_STONE_LOVER) != 0;
    if (has_lover) mult *= 1.15f;
    if (!has_lover && !s->xp_werewolf) {
        static const f32 kRested[4] = {1.00f, 1.05f, 1.10f, 1.15f};
        const u8 tier = s->xp_rested <= OSK_SKILL_LOVERS_COMFORT ? s->xp_rested : 0;
        mult *= kRested[tier];
    }
    return mult;
}

f32 osk_skills_use(OskPlayerSkills *s, int skill, f32 base_xp) {
    if (bad(skill) || !(base_xp > 0.f) || s->base[skill] >= OSK_SKILL_MAX) return 0.f;
    base_xp = osk_f32_in(base_xp, 0.f, MAX_XP);
    f32 xp = (base_xp * s->curve[skill].use_mult + s->curve[skill].use_offset) * osk_skills_xp_mult(s, skill);
    if (use_by_perks(s)) {
        s->using_skill = (u8)(skill + 1);
        xp = osk_pperk_skill_use(s->perk_owner, xp);
        s->using_skill = 0;
    }
    xp = osk_f32_in(xp, 0.f, MAX_XP);
    s->uses++;
    osk_skills_add_xp(s, skill, xp);
    return xp;
}

void osk_skill_usage_defaults(OskSkillUsage *u) {
    static const f32 lp[5] = {2.f, 3.f, 5.f, 8.f, 13.f}; /* Skyrim.esm fSkillUsageLockPick* */
    memcpy(u->lockpick, lp, sizeof lp);
    u->lockpick_broken = 0.25f;
    u->sneak_attack = 30.f;
    u->sneak_attack_ranged = 2.5f;
    u->sneak_per_second = 0.625f;
    u->tempering_mult = 1.f; /* Update.esm (Skyrim.esm: 2) */
    u->disenchant = 0.0025f;
    u->recharge_mult = 0.0002f;
    u->speech_mult = 75.f;
}

int osk_skill_action_base(const OskSkillUsage *u, OskSkillAction a, f32 amount, f32 *base_xp) {
    f32 b = 0.f;
    int k;
    if (amount != amount) amount = 0.f;
    switch (a) {
    case OSK_SKA_ARCHERY_HIT: k = OSK_AV_MARKSMAN; b = amount; break;
    case OSK_SKA_SNEAK_ATTACK: k = OSK_AV_SNEAK; b = u->sneak_attack; break;
    case OSK_SKA_SNEAK_ATTACK_RANGED: k = OSK_AV_SNEAK; b = u->sneak_attack_ranged > 0.f ? u->sneak_attack_ranged : 2.5f; break;
    case OSK_SKA_SNEAK_UNSEEN: k = OSK_AV_SNEAK; b = u->sneak_per_second * amount; break;
    case OSK_SKA_LOCK_PICKED: { /* Papyrus lock levels 1 / 25 / 50 / 75 / 100 = Novice .. Master; 255 = key only */
        int t = amount <= 1.f ? 0 : amount <= 25.f ? 1 : amount <= 50.f ? 2 : amount <= 75.f ? 3 : amount <= 100.f ? 4 : -1;
        k = OSK_AV_LOCKPICKING;
        b = t >= 0 ? u->lockpick[t] : 0.f;
        break;
    }
    case OSK_SKA_LOCKPICK_BROKEN: k = OSK_AV_LOCKPICKING; b = u->lockpick_broken; break;
    case OSK_SKA_SMITH_CREATE: k = OSK_AV_SMITHING; b = amount; break;
    case OSK_SKA_SMITH_TEMPER: k = OSK_AV_SMITHING; b = amount * u->tempering_mult; break;
    case OSK_SKA_ALCHEMY_CREATE: k = OSK_AV_ALCHEMY; b = amount; break;
    case OSK_SKA_ENCHANT: k = OSK_AV_ENCHANTING; b = amount; break;
    case OSK_SKA_DISENCHANT: k = OSK_AV_ENCHANTING; b = amount * u->disenchant; break;
    case OSK_SKA_RECHARGE: k = OSK_AV_ENCHANTING; b = amount * u->recharge_mult; break;
    case OSK_SKA_BARTER: k = OSK_AV_SPEECHCRAFT; b = amount; break;
    case OSK_SKA_PERSUADE:
    case OSK_SKA_INTIMIDATE:
    case OSK_SKA_BRIBE: k = OSK_AV_SPEECHCRAFT; b = u->speech_mult * amount; break;
    default: return -1;
    }
    if (base_xp) *base_xp = b > 0.f ? b : 0.f;
    return k - OSK_AV_FIRST_SKILL;
}

f32 osk_skills_action(OskPlayerSkills *s, const OskSkillUsage *u, OskSkillAction a, f32 amount) {
    f32 b = 0.f;
    int k = osk_skill_action_base(u, a, amount, &b);
    return k >= 0 ? osk_skills_use(s, k, b) : 0.f;
}

void osk_skills_increment(OskPlayerSkills *s, int skill, int levels) {
    if (bad(skill)) return;
    for (int i = 0; i < levels && s->base[skill] < OSK_SKILL_MAX; i++) {
        s->xp[skill] = 0.f;
        skill_up(s, skill, 1);
    }
}

void osk_skills_set_base(OskPlayerSkills *s, int skill, f32 v) {
    if (bad(skill) || v != v) return;
    s->base[skill] = clampf(v, 0.f, OSK_SKILL_MAX);
    s->xp[skill] = 0.f;
    s->rev++;
}

void osk_skills_mod(OskPlayerSkills *s, int skill, f32 delta) {
    if (bad(skill) || delta != delta) return;
    s->mod[skill] = osk_f32_in(s->mod[skill] + delta, -MAX_MOD, MAX_MOD);
    s->rev++;
}

f32 osk_skills_value(const OskPlayerSkills *s, int skill) {
    if (bad(skill)) return 0.f;
    f32 v = s->base[skill] + s->mod[skill] + s->bless_mod[skill];
    return v > 0.f ? v : 0.f;
}

f32 osk_skills_base(const OskPlayerSkills *s, int skill) { return bad(skill) ? 0.f : s->base[skill]; }

f32 osk_skills_progress(const OskPlayerSkills *s, int skill) {
    if (bad(skill) || s->base[skill] >= OSK_SKILL_MAX) return 0.f;
    f32 need = osk_skills_xp_needed(s, skill);
    return need > 0.f ? clampf(s->xp[skill] / need, 0.f, 1.f) : 0.f;
}

f32 osk_skills_level_progress(const OskPlayerSkills *s) {
    f32 need = osk_skills_level_xp_needed(s);
    return need > 0.f ? clampf(s->level_xp / need, 0.f, 1.f) : 0.f;
}

int osk_skills_level_waiting(const OskPlayerSkills *s) {
    const f32 need = osk_skills_level_xp_needed(s);
    return need > 0.f && s->level_xp >= need;
}

int osk_skills_level_up(OskPlayerSkills *s, int attribute) {
    if (attribute < 0 || attribute > 2 || !osk_skills_level_waiting(s)) return 0;
    s->level_xp -= osk_skills_level_xp_needed(s);
    s->level++;
    s->level_ups++;
    s->perk_points++;
    s->attribute_ups[attribute]++;
    s->trained = 0;
    s->rev++;
    return 1;
}

int osk_skills_train(OskPlayerSkills *s, int skill) {
    if (bad(skill) || s->base[skill] >= OSK_SKILL_MAX || s->trained >= OSK_SKILLS_TRAININGS) return 0;
    s->trained++;
    osk_skills_increment(s, skill, 1);
    return 1;
}

int osk_skills_has_perk(const OskPlayerSkills *s, u32 perk) {
    if (!s || !perk) return 0;
    for (u32 i = 0; i < s->perk_count; i++)
        if (s->perks[i] == perk) return 1;
    return 0;
}

int osk_skills_add_perk(OskPlayerSkills *s, u32 perk) {
    if (!s || !perk || osk_skills_has_perk(s, perk)) return 0;
    if (s->perk_count >= OSK_SKILLS_MAX_PERKS) { OSK_LOGW("skills: no room for perk %08x (%u)", (unsigned)perk, OSK_SKILLS_MAX_PERKS); return 0; }
    s->perks[s->perk_count++] = perk;
    s->rev++;
    return 1;
}

int osk_skills_remove_perk(OskPlayerSkills *s, u32 perk) {
    if (!s || !perk) return 0;
    for (u32 i = 0; i < s->perk_count; i++) {
        if (s->perks[i] == perk) {
            s->perks[i] = s->perks[--s->perk_count];
            s->rev++;
            return 1;
        }
    }
    return 0;
}

int osk_skills_make_legendary(OskPlayerSkills *s, int skill, const u32 *tree_perks, u32 tree_perk_count) {
    if (!s || bad(skill) || s->base[skill] < OSK_SKILL_MAX) return 0;
    s->base[skill] = OSK_SKILL_START;
    s->xp[skill] = 0.f;
    s->legendary[skill]++;
    for (u32 i = 0; tree_perks && i < tree_perk_count; i++) {
        if (osk_skills_remove_perk(s, tree_perks[i])) s->perk_points++;
    }
    s->rev++;
    return 1;
}

/* ---- speech checks */
void osk_speech_defaults(OskSpeechGmst *g) {
    static const f32 conf[5] = {0.f, 0.5f, 1.f, 1.5f, 100.f};
    memcpy(g->intimidate_conf, conf, sizeof conf);
    g->intimidate_curve = 1.5f;
    g->bribe_scale = 0.5f;
    g->bribe_npc_level = 0.1f;
    g->bribe_speech = 0.1f;
    g->bribe_curve = 1.4f;
    g->bribe_morality = 1.f;
}
int osk_speech_intimidate(const OskSpeechGmst *g, f32 pc_speech, u32 pc_level, f32 npc_speech, u32 npc_level, int confidence,
                          f32 perk_mult) {
    f32 d = (pc_speech - npc_speech) * 0.01f;
    if (!(d > -1.f)) d = -1.f;
    confidence = confidence < 0 ? 0 : confidence > 4 ? 4 : confidence;
    return powf(1.f + d, g->intimidate_curve) * (f32)pc_level * perk_mult > (f32)npc_level * g->intimidate_conf[confidence];
}
s32 osk_speech_bribe_cost(const OskSpeechGmst *g, f32 pc_speech, u32 pc_level, f32 npc_speech, u32 npc_level, int morality,
                          f32 perk_mult) {
    f32 b = 1.f + g->bribe_morality * (f32)morality - (pc_speech - npc_speech - 100.f) * g->bribe_speech;
    if (!(b > 0.f)) b = 0.f;
    const f32 v = g->bribe_scale * ((f32)pc_level + (f32)npc_level * g->bribe_npc_level) * powf(b, g->bribe_curve) * perk_mult;
    return v > 0.f && v < 1e9f ? (s32)v : 0;
}

/* ---- save */
void osk_skills_save_fill(const OskPlayerSkills *s, OskSkillsSave *out) {
    memset(out, 0, sizeof *out);
    out->version = OSK_SKILLS_SAVE_VERSION;
    out->race = s->race;
    out->level = s->level;
    out->level_xp = s->level_xp;
    memcpy(out->base, s->base, sizeof out->base);
    memcpy(out->mod, s->mod, sizeof out->mod);
    memcpy(out->xp, s->xp, sizeof out->xp);
    memcpy(out->boost, s->boost, sizeof out->boost);
    out->uses = s->uses;
    out->skill_ups = s->skill_ups;
    out->level_ups = s->level_ups;
    out->perk_points = s->perk_points;
    memcpy(out->attribute_ups, s->attribute_ups, sizeof out->attribute_ups);
    out->trained = s->trained;
    out->dragon_souls = s->dragon_souls;
    memcpy(out->xp_mult, s->xp_mult, sizeof out->xp_mult);
}

static int finite_in(f32 v, f32 lo, f32 hi) { return v == v && v >= lo && v <= hi; }

int osk_skills_save_apply(OskPlayerSkills *s, const void *chunk, u32 size) {
    OskSkillsSave v;
    if (!chunk || size < OSK_SKILLS_SAVE_V1) return 0;
    memset(&v, 0, sizeof v);
    memcpy(&v, chunk, size < sizeof v ? size : sizeof v); /* payloads are only 4-byte aligned; a newer version's tail is ignored */
    if (v.version < 1 || v.level < 1 || v.level > 10000 || !finite_in(v.level_xp, 0.f, MAX_LEVEL_XP)) return 0;
    for (int i = 0; i < OSK_SKILL_COUNT; i++)
        if (!finite_in(v.base[i], 0.f, OSK_SKILL_MAX) || !finite_in(v.mod[i], -MAX_MOD, MAX_MOD) || !finite_in(v.xp[i], 0.f, MAX_XP))
            return 0;
    if (v.version < 4) { /* what follows v3 in a file of that time is not ours */
        v.dragon_souls = 0;
        for (int i = 0; i < OSK_SKILL_COUNT; i++) v.xp_mult[i] = 1.f;
    }
    for (int i = 0; i < OSK_SKILL_COUNT; i++)
        if (!finite_in(v.xp_mult[i], -MAX_MOD, MAX_MOD)) return 0;
    s->race = v.race;
    s->level = v.level;
    s->level_xp = v.level_xp;
    memcpy(s->base, v.base, sizeof s->base);
    memcpy(s->mod, v.mod, sizeof s->mod);
    memcpy(s->xp, v.xp, sizeof s->xp);
    memcpy(s->boost, v.boost, sizeof s->boost);
    s->uses = v.uses;
    s->skill_ups = v.skill_ups;
    s->level_ups = v.level_ups;
    s->perk_points = v.version >= 2 ? v.perk_points : v.level - 1; /* nobody could spend one before version 2 */
    memcpy(s->attribute_ups, v.attribute_ups, sizeof s->attribute_ups);
    s->trained = v.trained;
    s->dragon_souls = v.dragon_souls;
    memcpy(s->xp_mult, v.xp_mult, sizeof s->xp_mult);
    s->rev++;
    return 1;
}

u32 osk_skills_perks_save_fill(const OskPlayerSkills *s, u32 *out, u32 cap_u32) {
    if (!s || !out || cap_u32 < 1u + OSK_SKILL_COUNT) return 0;
    u32 n = s->perk_count;
    if (n > OSK_SKILLS_MAX_PERKS) n = OSK_SKILLS_MAX_PERKS;
    if (1u + n + OSK_SKILL_COUNT > cap_u32) n = cap_u32 - 1u - OSK_SKILL_COUNT;
    out[0] = n;
    for (u32 i = 0; i < n; i++) out[1u + i] = s->perks[i];
    for (u32 i = 0; i < OSK_SKILL_COUNT; i++) out[1u + n + i] = s->legendary[i];
    return (1u + n + OSK_SKILL_COUNT) * (u32)sizeof(u32);
}

int osk_skills_perks_save_apply(OskPlayerSkills *s, const void *chunk, u32 size) {
    if (!s || !chunk || size < sizeof(u32)) return 0;
    u32 n = 0;
    memcpy(&n, chunk, sizeof n);
    const u32 all = (1u + OSK_SKILL_COUNT) * (u32)sizeof(u32);
    if (n > OSK_SKILLS_MAX_PERKS) return 0;
    if (size < all + n * (u32)sizeof(u32) && size != (1u + n) * (u32)sizeof(u32)) return 0; /* cut short, or from before Legendary */
    const u8 *b = (const u8 *)chunk;
    s->perk_count = 0;
    for (u32 i = 0; i < n; i++) {
        u32 fid = 0;
        memcpy(&fid, b + (1u + i) * sizeof(u32), sizeof fid);
        if (fid) osk_skills_add_perk(s, fid);
    }
    memset(s->legendary, 0, sizeof s->legendary);
    if (size >= (1u + n + OSK_SKILL_COUNT) * sizeof(u32)) {
        for (u32 i = 0; i < OSK_SKILL_COUNT; i++)
            memcpy(&s->legendary[i], b + (1u + n + i) * sizeof(u32), sizeof(u32));
    }
    s->rev++;
    return 1;
}
