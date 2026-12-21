/* Part of app.c (included once, there): the player as the original's records see them: every perk the player has, wherever it
 * comes from, and the total of an actor value. */

/* ---- actor values: what adds up in the original's GetActorValue, for the ones no other part of the game keeps whole */
static f32 app_char_blessing(const OskBlessingBonuses *b, int av) { /* what OskBlessings gives instead of an ability */
    switch (av) {
    case OSK_AV_CARRY_WEIGHT: return b->carry_weight_bonus;
    case OSK_AV_LOCKPICKING_MOD: return -b->lockpick_penalty_pct;
    case OSK_AV_PICKPOCKET_MOD: return -b->pickpocket_penalty_pct;
    case OSK_AV_SPEECHCRAFT_MOD: return b->barter_bonus_pct;
    default: return 0.f;
    }
}
f32 osk_app_player_av(int av) {
    if (av < 0 || av >= OSK_AV_TOTAL || !CB.ok) return 0.f;
    const OskPlayerSkills *sk = app_skills();
    if (osk_av_is_skill(av)) return app_skill_value(av);
    if (av >= OSK_AV_IDX_HEALTH && av <= OSK_AV_IDX_STAMINA) return CB.pc.av.cur[av - OSK_AV_IDX_HEALTH];
    switch (av) {
    case OSK_AV_DAMAGE_RESIST: return CB.pc.def.armor_rating;
    case OSK_AV_FIRE_RESIST: return CB.pc.def.fire_resist;
    case OSK_AV_ELECTRIC_RESIST: return CB.pc.def.shock_resist;
    case OSK_AV_FROST_RESIST: return CB.pc.def.frost_resist;
    case OSK_AV_MAGIC_RESIST: return CB.pc.def.magic_resist;
    default: break;
    }
    OskInvEnchBonuses eb;
    OskBlessingBonuses bb;
    osk_inv_total_bonuses(&eb);
    world_sys_ensure();
    osk_blessings_compute(&s_bless, 0, &bb);
    f32 v = eb.av_mod[av] + app_magic_av_bonus_own(av) + app_char_blessing(&bb, av), script = 0.f;
    if (osk_quest_app_sys() && osk_quest_actor_value(osk_quest_app_sys(), 0x14u, av, 0, &script)) v += script; /* ModActorValue */
    if (av == OSK_AV_CARRY_WEIGHT) { /* the race's, and five more with every level that went into stamina */
        static OskRecGmstCache c;
        v += 300.f + osk_rec_gmst_f32_cached(&c, "fLevelUpCarryWeightMod", 5.f) * (f32)(sk ? sk->attribute_ups[2] : 0u);
    }
    return v;
}
/* What the player can carry: the actor value through the perks. */
f32 osk_app_carry_max(void) { return osk_pperk_carry_weight(osk_app_player_perks(), osk_app_player_av(OSK_AV_CARRY_WEIGHT)); }

/* ---- the perks */
/* The <skill>Mod (enchantments) and <skill>PowerMod values (potions) act through the perks PerkSkillBoosts and
 * AlchemySkillBoosts. Those of the weapons, armour and schools are still added where the blow or the spell is worked out:
 * they are 0 here, or they would count twice. */
static int app_char_av_by_perk(int av) {
    int s = osk_av_mod_skill(av);
    if (s < 0) s = osk_av_power_mod_skill(av);
    return s < 0 || s == OSK_AV_SMITHING || s == OSK_AV_PICKPOCKET || s == OSK_AV_LOCKPICKING || s == OSK_AV_ALCHEMY || s == OSK_AV_SPEECHCRAFT;
}

static struct {
    u32 want[OSK_ARRAY_COUNT(s_player_perk_ids)];
    u32 bought[OSK_SKILLS_MAX_PERKS], bought_n; /* of the skill trees, as last seen */
    u32 effect[32], effect_n;
    u32 sk_rev, q_rev;
    f32 t;
    u8 known;
} s_char;

/* A perk that left the skill trees (Legendary, the console) is taken from the quests' list as well: it is what HasPerk reads. */
static void app_char_bought(const OskPlayerSkills *sk, OskQuestSys *qs) {
    for (u32 i = 0; qs && i < s_char.bought_n; i++)
        if (!osk_skills_has_perk(sk, s_char.bought[i])) osk_quest_player_perk(qs, s_char.bought[i], -1);
    s_char.bought_n = sk->perk_count < OSK_SKILLS_MAX_PERKS ? sk->perk_count : OSK_SKILLS_MAX_PERKS;
    memcpy(s_char.bought, sk->perks, s_char.bought_n * sizeof(u32));
}
static u32 app_char_add(u32 n, const u32 *p, u32 k) {
    for (u32 i = 0; i < k; i++) {
        u32 j = 0;
        while (j < n && s_char.want[j] != p[i]) j++;
        if (j == n && p[i] && n < OSK_ARRAY_COUNT(s_char.want)) s_char.want[n++] = p[i];
    }
    return n;
}
/* The perk engine gets what the player has now: NPC_ Player's own, bought, given by scripts, lent by magic effects. */
static void app_char_sync_perks(void) {
    OskPlayerSkills *sk = app_skills();
    OskQuestSys *qs = osk_quest_app_sys();
    if (!sk) return;
    app_char_bought(sk, qs);
    u32 n = osk_quest_player_perks(qs, s_char.want, OSK_ARRAY_COUNT(s_char.want)), had = s_player_perks.perk_count;
    n = app_char_add(n, sk->perks, sk->perk_count);
    n = app_char_add(n, s_char.effect, s_char.effect_n);
    int changed = 0;
    for (u32 i = had; i-- > 0;) {
        const u32 p = s_player_perks.perks[i];
        u32 j = 0;
        while (j < n && s_char.want[j] != p) j++;
        if (j == n) changed |= osk_perks_remove(&s_player_perks, p);
    }
    for (u32 i = 0; i < n; i++) /* (their quest stages are set by osk_quest_player_perk) */
        if (!osk_perks_has(&s_player_perks, s_char.want[i])) changed |= osk_perks_add(&s_player_perks, s_char.want[i], 1);
    if (changed) sk->rev++;
    s_char.sk_rev = sk->rev, s_char.q_rev = osk_quest_perk_rev(qs), s_char.known = 1;
}
/* A loaded or new game: nothing of the one before is left. Its abilities are given again. */
static void app_char_reset_perks(void) {
    s_char.bought_n = s_char.effect_n = 0;
    s_char.known = 0;
    if (s_perk_engine_ready) osk_perks_clear(&s_player_perks);
}
static u32 app_char_effect_perks(u32 *out, u32 cap) {
    const u32 n = app_magic_effect_perks(out, cap);
    return n + osk_inv_effect_perks(out + n, cap - n);
}
/* Enchantments, potions and abilities on a skill itself (Fortify Heavy Armor, Light Armor, Enchanting, Persuasion, Call to
 * Arms); 1 = something changed. */
static int app_char_skill_fx(OskPlayerSkills *sk) {
    OskInvEnchBonuses eb;
    osk_inv_total_bonuses(&eb);
    int changed = 0;
    for (int i = 0; i < OSK_SKILL_COUNT; i++) {
        const int av = OSK_AV_FIRST_SKILL + i;
        const f32 v = eb.av_mod[av] + app_magic_av_bonus_own(av);
        changed |= v != sk->fx_mod[i];
        sk->fx_mod[i] = v;
    }
    return changed;
}
static void app_char_tick(f32 dt) {
    app_magic_ability_tick(dt);
    if (app_magic_ability_rev() != CB.ability_rev) {
        CB.ability_rev = app_magic_ability_rev();
        s_char.t = 0.f;
        if (CB.ok) cb_apply_skills();
    }
    if (!s_perk_engine_ready || !app_skills()) return;
    if ((s_char.t -= dt) <= 0.f) {
        s_char.t = 0.25f;
        if (app_char_skill_fx(app_skills()) && CB.ok) cb_apply_skills();
        u32 now[OSK_ARRAY_COUNT(s_char.effect)];
        const u32 n = app_char_effect_perks(now, OSK_ARRAY_COUNT(now));
        if (n != s_char.effect_n || memcmp(now, s_char.effect, n * sizeof(u32))) {
            memcpy(s_char.effect, now, n * sizeof(u32));
            s_char.effect_n = n;
            s_char.known = 0;
        }
    }
    app_perk_engine_sync();
}
