/* The perk entries (engine/game/perk_engine.h) of the player and of everybody else, part of app.c. The player's are those
 * taken, those a script gave, those of their NPC_ record (PerkSkillBoosts and AlchemySkillBoosts turn worn enchantments and
 * potions into results) and those active effects bring (MGEF DATA perk: Berserker Rage, Dragonhide). People have the
 * PRKR of the record their spells come from. */

static u32 s_blow_kind; /* KYWD of the attack being worked out (RACE ATKD): what IsAttackType is asked against */

/* Actor values blessings and diseases change (engine/game/blessings.h keeps them by name). */
static f32 app_perk_blessing_av(const OskBlessingBonuses *b, int av) {
    switch (av) {
    case 96: case 97: return b->melee_damage_pct;
    case 99: return b->block_pct;
    case 103: return -b->pickpocket_penalty_pct;
    case 104: return -b->lockpick_penalty_pct;
    case 105: return b->sneak_bonus_pct;
    case 107: return b->barter_bonus_pct;
    case 112: return b->restoration_mag_pct;
    default: return 0.f;
    }
}
static struct { f32 v[OSK_AV_NAMED_COUNT]; u32 frame, rev; u8 have; } s_perk_av;
static f32 app_player_av_bonus(int av) {
    if (av < 0 || av >= OSK_AV_NAMED_COUNT) return 0.f;
    const u32 rev = osk_inv_player()->revision;
    if (!s_perk_av.have || s_perk_av.frame != CB.frame || s_perk_av.rev != rev) {
        OskInvEnchBonuses eb;
        OskBlessingBonuses bb;
        osk_inv_total_bonuses(&eb);
        world_sys_ensure();
        osk_blessings_compute(&s_bless, 0, &bb);
        for (int i = 0; i < OSK_AV_NAMED_COUNT; i++) s_perk_av.v[i] = eb.av_mod[i] + app_perk_blessing_av(&bb, i);
        s_perk_av.frame = CB.frame, s_perk_av.rev = rev, s_perk_av.have = 1;
    }
    return s_perk_av.v[av] + app_magic_av_bonus_own(av);
}

static int app_perk_cond_cb(void *user, const OskRecCond *c, u32 subject) {
    (void)user;
    OskQuestSys *qs = osk_quest_app_sys();
    if (!qs || !c) return 1;
    const OskPlayerSkills *sk = app_skills();
    OskCondEntry entry;
    memset(&entry, 0, sizeof entry);
    entry.skill = (sk && sk->using_skill) ? (s32)sk->using_skill - 1 : -1;
    entry.attack_type = s_blow_kind;
    if (osk_inv_effect_school() >= 0) entry.has_school = 1, entry.school = (u8)osk_inv_effect_school();
    OskCondCtx ctx = {0, subject ? subject : 0x14u, 0, NULL, 0, 0, 0, &entry};
    return osk_quest_cond_eval_list(qs, c, 1, &ctx);
}
/* The conditions of a magic effect: asked of who it reaches, their target who casts it. */
static int app_effect_conds(const OskRecCond *c, u32 n, u32 subject, u32 target) {
    OskQuestSys *qs = osk_quest_app_sys();
    const OskCondCtx ctx = {0, subject ? subject : 0x14u, target, NULL, 0, 0, 0, NULL};
    return !qs || osk_quest_cond_eval_list(qs, c, n, &ctx);
}
static f32 app_perk_av_cb(void *user, u32 owner, int av) {
    (void)user;
    if (owner == 0 || owner == 0x14u) {
        if (av >= 6 && av < 24) return app_skill_value(av);
        if (av >= 24 && av <= 26 && CB.ok) return CB.pc.av.cur[av - 24];
        if (av == 32 && CB.ok) return player_carry_cap();
        if (av == 39 && CB.ok) return CB.pc.def.armor_rating;
        if (av == 41 && CB.ok) return CB.pc.def.fire_resist;
        if (av == 42 && CB.ok) return CB.pc.def.shock_resist;
        if (av == 43 && CB.ok) return CB.pc.def.frost_resist;
        if (av == 44 && CB.ok) return CB.pc.def.magic_resist;
    }
    f32 v = 0.f; /* (the player's others: what scripts set, as Survival Mode's penalties are, and what is on him) */
    OskQuestSys *qs = osk_quest_app_sys();
    if (!qs && (owner == 0 || owner == 0x14u)) return app_player_av_bonus(av);
    return qs && osk_quest_actor_value(qs, owner ? owner : 0x14u, av, 0, &v) ? v : 0.f;
}
static f32 app_perk_rand_cb(void *user, f32 lo, f32 hi) {
    (void)user;
    return lo + (hi - lo) * ((f32)(app_prng_next() & 0xFFFFu) / 65535.f);
}
static void app_perk_add_spell_cb(void *user, u32 owner, u32 spell) {
    (void)user;
    if ((owner == 0 || owner == 0x14u) && spell) app_magic_learn(spell);
}
static void app_perk_rem_spell_cb(void *user, u32 owner, u32 spell) {
    (void)user;
    if ((owner == 0 || owner == 0x14u) && spell) app_magic_unlearn(spell);
}
static void app_perk_qstage_cb(void *user, u32 quest, u32 stage) {
    (void)user;
    OskQuestSys *qs = osk_quest_app_sys();
    if (qs && quest) osk_quest_set_stage(qs, quest, stage);
}
static const OskPerkFns kAppPerkFns = {
    app_perk_cond_cb, app_perk_av_cb, app_perk_rand_cb,
    app_perk_add_spell_cb, app_perk_rem_spell_cb, app_perk_qstage_cb, NULL
};
/* (people have their abilities from their own spell list) */
static const OskPerkFns kPeoplePerkFns = {app_perk_cond_cb, app_perk_av_cb, app_perk_rand_cb, NULL, NULL, NULL, NULL};

/* The perks of effects at work on somebody that nothing else in the engine stands in for: what sleep and the stones do for
 * learning is game/skills.h's, the Steed Stone's weightless armour OskBlessings'. */
static u32 app_effect_perks(u32 ref, u32 *out, u32 cap) {
    static const u32 theirs[] = {0xE5F46u, 0xE5F49u, 0xE5F4Au, 0xE5F57u, 0x1BAC9u, 0xE7326u, 0xFB980u, 0x10D969u, 0x10D96Au};
    u32 all[24], n = 0;
    const u32 k = app_magic_effect_perks(ref, all, OSK_ARRAY_COUNT(all));
    for (u32 i = 0; i < k && n < cap; i++) {
        u32 j = 0;
        while (j < OSK_ARRAY_COUNT(theirs) && theirs[j] != all[i]) j++;
        if (j == OSK_ARRAY_COUNT(theirs)) out[n++] = all[i];
    }
    if (ref == 0x14u && s_bless.vampire_stage) { /* VampireSkillsPerk, VampireSkillsPerk02 */
        static const u32 vampire[2] = {0xF5B56u, 0x10F1ECu};
        for (u32 v = 0; v < 2 && n < cap; v++) {
            u32 j = 0;
            while (j < n && out[j] != vampire[v]) j++;
            if (j == n) out[n++] = vampire[v];
        }
    }
    return n;
}
static u32 perk_list_hash(const u32 *p, u32 n) {
    u32 h = n;
    for (u32 i = 0; i < n; i++) h = h * 31u + p[i];
    return h;
}
static u32 perk_list_add(u32 *out, u32 n, u32 cap, const u32 *more, u32 k) {
    for (u32 i = 0; i < k && n < cap; i++) {
        u32 j = 0;
        while (j < n && out[j] != more[i]) j++;
        if (j == n) out[n++] = more[i];
    }
    return n;
}
/* Makes the owner's perks these; the ones it keeps are left alone (their abilities stay). 1 = something changed. */
static int perk_owner_set(OskPerkOwner *o, const u32 *want, u32 n) {
    int changed = 0;
    for (u32 i = o->perk_count; i-- > 0;) {
        const u32 p = o->perks[i];
        u32 j = 0;
        while (j < n && want[j] != p) j++;
        if (j == n) changed |= osk_perks_remove(o, p);
    }
    for (u32 i = 0; i < n; i++)
        if (!osk_perks_has(o, want[i])) changed |= osk_perks_add(o, want[i], 1);
    return changed;
}

static struct { u32 skills_rev, quest_rev, effects, taken_n, taken[OSK_SKILLS_MAX_PERKS]; } s_perk_seen;
/* A loaded or a new game: another character's perks, whose abilities the magic module has from the save. */
static void app_perk_engine_restart(void) {
    s_perk_engine_ready = 0;
    memset(&s_perk_seen, 0, sizeof s_perk_seen);
    memset(&s_perk_av, 0, sizeof s_perk_av);
}
static const OskPerkOwner *app_people_perks(u32 ref);
static void app_perk_engine_sync(void) {
    if (!s_perk_engine_ready) {
        osk_perks_init(&s_player_perks, 0x14u, osk_perk_table(), &kAppPerkFns,
                       s_player_perk_act, OSK_ARRAY_COUNT(s_player_perk_act),
                       s_player_perk_ids, OSK_ARRAY_COUNT(s_player_perk_ids));
        app_magic_set_perks(&s_player_perks);
        app_magic_set_people(app_people_perks, app_effect_conds);
        osk_inv_set_perks(&s_player_perks);
        s_perk_engine_ready = 1;
        s_perk_seen.quest_rev = 0;
    }
    OskPlayerSkills *sk = app_skills();
    OskQuestSys *qs = osk_quest_app_sys();
    if (!sk) return;
    osk_skills_set_perks(sk, &s_player_perks);
    u32 fx[16];
    const u32 nfx = app_effect_perks(0x14u, fx, OSK_ARRAY_COUNT(fx)), h = perk_list_hash(fx, nfx);
    if (s_perk_seen.quest_rev == osk_quest_perk_revision() && s_perk_seen.skills_rev == sk->rev && s_perk_seen.effects == h) return;
    /* a skill made legendary: its perks are handed back, also in what the quests know */
    for (u32 i = 0; i < s_perk_seen.taken_n; i++)
        if (!osk_skills_has_perk(sk, s_perk_seen.taken[i])) osk_quest_player_perk_gone(qs, s_perk_seen.taken[i]);
    s_perk_seen.taken_n = sk->perk_count < OSK_ARRAY_COUNT(s_perk_seen.taken) ? sk->perk_count : OSK_ARRAY_COUNT(s_perk_seen.taken);
    memcpy(s_perk_seen.taken, sk->perks, s_perk_seen.taken_n * sizeof(u32));
    u32 want[OSK_ARRAY_COUNT(s_player_perk_ids)];
    u32 n = osk_quest_actor_perks(qs, 0x14u, want, OSK_ARRAY_COUNT(want));
    n = perk_list_add(want, n, OSK_ARRAY_COUNT(want), sk->perks, sk->perk_count);
    n = perk_list_add(want, n, OSK_ARRAY_COUNT(want), fx, nfx);
    s_perk_seen.effects = h, s_perk_seen.skills_rev = sk->rev, s_perk_seen.quest_rev = osk_quest_perk_revision();
    if (perk_owner_set(&s_player_perks, want, n)) CB.skills_rev = 0; /* (cb_apply_skills) */
}
static const OskPerkOwner *app_player_perks(void) { return s_perk_engine_ready && s_player_perks.table ? &s_player_perks : NULL; }

/* Everybody else's, made when a blow needs them. */
#define PEOPLE_PERKS 16u
static struct {
    OskPerkOwner o;
    OskPerkActive act[64];
    u32 ids[48], ref, rev, effects, used;
} s_people_perks[PEOPLE_PERKS];
static u32 s_people_perks_t;
static const OskPerkOwner *app_people_perks(u32 ref) {
    if (ref == 0x14u) return app_player_perks();
    OskQuestSys *qs = osk_quest_app_sys();
    const void *table = osk_perk_table();
    if (!qs || !ref || !table) return NULL;
    u32 fx[8], at = 0;
    const u32 nfx = app_effect_perks(ref, fx, OSK_ARRAY_COUNT(fx)), h = perk_list_hash(fx, nfx), rev = osk_quest_perk_revision();
    for (u32 i = 0; i < PEOPLE_PERKS; i++) {
        if (s_people_perks[i].ref == ref) { at = i; break; }
        if (s_people_perks[i].used < s_people_perks[at].used) at = i;
    }
    s_people_perks[at].used = ++s_people_perks_t;
    OskPerkOwner *o = &s_people_perks[at].o;
    if (s_people_perks[at].ref == ref && s_people_perks[at].rev == rev && s_people_perks[at].effects == h) return o;
    osk_perks_init(o, ref, table, &kPeoplePerkFns, s_people_perks[at].act, OSK_ARRAY_COUNT(s_people_perks[at].act), s_people_perks[at].ids,
                   OSK_ARRAY_COUNT(s_people_perks[at].ids));
    s_people_perks[at].ref = ref, s_people_perks[at].rev = rev, s_people_perks[at].effects = h;
    u32 want[OSK_ARRAY_COUNT(s_people_perks[at].ids)];
    u32 n = osk_quest_actor_perks(qs, ref, want, OSK_ARRAY_COUNT(want));
    n = perk_list_add(want, n, OSK_ARRAY_COUNT(want), fx, nfx);
    perk_owner_set(o, want, n);
    return o;
}

/* The keyword of the attack (RACE ATKD): what Savage Strike, Critical Charge and the others go by. */
enum { KW_ATTACK_STANDING = 0x914E5, KW_ATTACK_FORWARD = 0x914E6, KW_ATTACK_SIDE = 0x914E7, KW_ATTACK_BACK = 0x914E8, KW_BASH_POWER = 0xF54 };
static u32 app_attack_kind(OskPowerAttackDir d) {
    switch (d) {
    case OSK_PATK_STANDING: case OSK_PATK_DUAL: return KW_ATTACK_STANDING;
    case OSK_PATK_FORWARD: case OSK_PATK_SPRINT: return KW_ATTACK_FORWARD;
    case OSK_PATK_SIDEWAYS: return KW_ATTACK_SIDE;
    case OSK_PATK_BACKWARD: return KW_ATTACK_BACK;
    default: return 0;
    }
}
/* A blow of somebody at somebody, for the perk entries of both. weapon: its record; 0 = bare hands, for which the original has a
 * weapon of its own (0x1F4, Unarmed): a centurion's own perk, on all that is no crossbow or staff, is on its fists by it. */
static OskBlow app_blow(u32 attacker, u32 target, u32 weapon) {
    OskBlow b;
    OskRecWeap w;
    memset(&b, 0, sizeof b);
    b.attacker = app_people_perks(attacker), b.target = app_people_perks(target);
    b.attacker_ref = attacker, b.target_ref = target, b.weapon = weapon ? weapon : 0x1F4u;
    b.crit_chance_mult = 1.f;
    if (weapon && osk_rec_lookup_row(&CB.weap, weapon, &w, sizeof w)) b.anim_type = w.anim_type, b.crit_chance_mult = w.crit_mult;
    return b;
}
