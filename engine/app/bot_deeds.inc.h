/* The test player's deeds beside walking, talking and fighting (part of app.c, bot_frame): what a player does when the
 * journal says so. He strikes down the one a contract names, plants a thing on somebody, sleeps where a quest waits for a
 * sleeper, and goes round a counter to a chest he can't reach from the front. Each call: once a second, from the plan. */
static u32 s_deed_victim; /* the one the journal wants dead, though peaceful (bot_enemy) */

/* "Kill Narfi", "Kill one of the captives", "Assassinate Nazeem": the first of them that lives. */
static int deeds_kills(const char *say) {
    static const char *const k[] = {"Kill ", "Assassinate ", "Murder ", "Slay ", "Eliminate "};
    for (u32 i = 0; i < OSK_ARRAY_COUNT(k); i++)
        if (!strncmp(say, k[i], strlen(k[i]))) return 1;
    return 0;
}
static void deeds_victim(OskQuestSys *qs, const OskQuestTarget *t, u32 n) {
    const u32 was = s_deed_victim;
    s_deed_victim = 0;
    for (u32 i = 0; i < n && !s_deed_victim; i++) {
        char say[96] = "";
        if (!t[i].alias_ref || !osk_quest_ref_is_actor(qs, t[i].alias_ref) || osk_quest_ref_dead(qs, t[i].alias_ref)) continue;
        osk_quest_objective_text(qs, t[i].quest, t[i].objective, say, sizeof say);
        if (deeds_kills(say)) s_deed_victim = t[i].alias_ref;
    }
    for (u32 k = 0; k < 8; k++) /* (4 s without getting at him and the fight gives up on him: not on this one) */
        if (s_deed_victim && CB.auto_skip[k] == s_deed_victim) CB.auto_skip[k] = 0;
    if (s_deed_victim && s_deed_victim != was) OSK_LOGI("mq: deed: %08x is to die", (unsigned)s_deed_victim);
}

/* the victim once he stands before them: till then his way leads there, round the tables */
static u32 deeds_victim_near(void) {
    f32 p[3];
    if (!s_deed_victim || !osk_actors_position(s_deed_victim, p, NULL)) return 0;
    return hypotf(p[0] - A.player.pos[0], p[1] - A.player.pos[1]) < 350.f && fabsf(p[2] - A.player.pos[2]) < 150.f && cb_sees(A.player.pos, p) ? s_deed_victim : 0;
}

/* How well an objective names a thing: the share of its name's words in it ("Plant Madesi's Ring": Madesi's Silver Ring). */
static f32 deeds_named(const char *say, const char *name) {
    u32 words = 0, in = 0;
    for (const char *w = name; *w;) {
        char one[48];
        const size_t l = strcspn(w, " ");
        if (l && l < sizeof one) snprintf(one, sizeof one, "%.*s", (int)l, w), words++, in += strstr(say, one) != NULL;
        w += l, w += strspn(w, " ");
    }
    return words ? (f32)in / (f32)words : 0.f;
}
/* "Plant Madesi's Ring", "Plant the Balmora Blue": the thing he carries that the objective names goes into the pocket or the
 * chest it points at, as the container menu puts it there (test_ingame_6_guild does it with the menu). */
static void deeds_plant(OskQuestSys *qs, const OskQuestTarget *t) {
    char say[96] = "";
    f32 at[3];
    u32 w = 0, c = 0;
    osk_quest_objective_text(qs, t->quest, t->objective, say, sizeof say);
    if (strncmp(say, "Plant ", 6) || t->door || !script_ref_place(t->alias_ref, at, &w, &c)) return;
    if (hypotf(at[0] - A.player.pos[0], at[1] - A.player.pos[1]) > 150.f || fabsf(at[2] - A.player.pos[2]) > 120.f) return;
    const int who = osk_quest_ref_is_actor(qs, t->alias_ref);
    OskInventory *inv = osk_inv_player();
    u32 best = inv->n;
    f32 top = 0.5f;
    OskItemInfo it;
    for (u32 i = 0; i < inv->n; i++)
        if (osk_items_get(inv->s[i].form, &it) && deeds_named(say, it.name) > top) best = i, top = deeds_named(say, it.name);
    if (best >= inv->n) return;
    const OskInvStack s = inv->s[best];
    if (osk_inv_quest_item(&s)) OSK_LOGW("mq: deed: %08x is a quest item: the menu would not let him", (unsigned)s.form);
    OskInventory *to = osk_loot_open(t->alias_ref, osk_quest_ref_base(qs, t->alias_ref), who ? OSK_CONT_KIND_CORPSE : OSK_CONT_KIND_CONTAINER);
    if (!to || osk_inv_transfer(inv, best, 1, to, 0) <= 0) return;
    osk_loot_touch(t->alias_ref);
    osk_app_item_left(s.form, 1, t->alias_ref);
    OSK_LOGI("mq: deed: plants %08x on %08x", (unsigned)s.form, (unsigned)t->alias_ref);
}

/* A quest waits for the player to sleep (RegisterForSleep: the Dark Brotherhood's kidnapping) and nothing is on the list: to
 * a bed that is nobody's, and a night's sleep. The nearest in the cells here, else the mill hands' house at Mixwater. */
static int deeds_sleep(OskQuestSys *qs) {
    static f32 next;
    if (s_mq_clock < next || bot_foe()) return 0;
    const OskWorldCell *cells[64];
    const u32 nc = osk_world_ready_cells(cells, 64);
    const OskCellRef *bed = NULL;
    f32 best = 4000.f * 4000.f;
    OskRecFurn fu;
    for (u32 c = 0; c < nc; c++)
        for (u32 r = 0; r < cells[c]->ref_count; r++) {
            const OskCellRef *ref = &cells[c]->refs[r];
            const f32 x = ref->pos[0] - A.player.pos[0], y = ref->pos[1] - A.player.pos[1], d = x * x + y * y;
            if (d >= best || !osk_world_ref_enabled(cells[c]->id, r) || !ui_row("UFRN", ref->base_form_id, &fu, sizeof fu) || !fu.sleep ||
                is_owned(ref->form_id, DR.interior ? DR.interior_cell : 0))
                continue;
            best = d, bed = ref;
        }
    if (!bed) {
        f32 p[3];
        u32 w = 0, c = 0;
        next = s_mq_clock + 30.f;
        MQ.travels++;
        if (!osk_quest_ref_position(qs, 0x000E5AF8u, p, &w, &c)) return 0;
        OSK_LOGW("mq: deed: a quest waits for a sleeper: to the beds at Mixwater Mill (travels %u)", (unsigned)MQ.travels);
        con_go(p, A.player.heading, w, c);
        BOT.n = 0;
        return 1;
    }
    if (best > 200.f * 200.f) {
        memset(&BOT.t, 0, sizeof BOT.t);
        BOT.t.quest = mq_current(qs), BOT.t.cell = DR.interior ? DR.interior_cell : 0, BOT.t.world = DR.interior ? 0 : DR.cur_world;
        BOT.t.in_player_space = 1, BOT.have = 1;
        memcpy(BOT.t.pos, bed->pos, 12);
        static f32 walk_t;
        if ((walk_t += 1.f) < 25.f) return 1; /* (no way to it: he lies down from here) */
        walk_t = 0.f;
    }
    OSK_LOGI("mq: deed: sleeps in %08x", (unsigned)bed->form_id);
    next = s_mq_clock + 60.f;
    for (int h = 0; h < 8; h++) osk_app_hour_passes(1, h == 0, h == 7);
    return 1;
}

/* The middle of what is drawn for a placed thing in the cells here. */
static int deeds_middle(u32 form, f32 at[3]) {
    const OskWorldCell *cells[64];
    const u32 n = osk_world_ready_cells(cells, 64);
    for (u32 c = 0; form && c < n; c++)
        for (u32 r = 0; r < cells[c]->ref_count; r++)
            if (cells[c]->refs[r].form_id == form) { memcpy(at, cells[c]->refs[r].sphere, 12); return cells[c]->refs[r].sphere[3] > 0.f; }
    return 0;
}

/* A thing he stands before and can't reach (Madesi's strongbox inside his stall): the doors in the way are opened, picked
 * when locked; else round it, to a place to stand with a clear line to it. */
static void deeds_take(OskQuestSys *qs, u32 want, f32 from) {
    const u32 lv = ref_lock(want), base = osk_quest_ref_base(qs, want);
    if (lv && !unlock(want, lv)) return;
    memset(&IT.target, 0, sizeof IT.target);
    IT.target.type = osk_items_is_container(base) ? OSK_WTARGET_CONTAINER : OSK_WTARGET_ITEM;
    IT.target.ref = want, IT.target.base = base, IT.target.count = 1;
    OSK_LOGI("mq: deed: takes hold of %08x from %.0f", (unsigned)want, (double)from);
    items_activate();
}
static u32 deeds_first_hit(const f32 eye[3], const f32 at[3], f32 *dist) {
    f32 d[3] = {at[0] - eye[0], at[1] - eye[1], at[2] - eye[2]};
    const f32 l = fmaxf(sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]), 1.f);
    OskRayHit h;
    for (int k = 0; k < 3; k++) d[k] /= l;
    *dist = l;
    return osk_collision_raycast(A.col, eye, d, l + 20.f, &h) ? (*dist = h.distance, hit_ref(&h, NULL)) : 0u;
}
static void deeds_reach(OskQuestSys *qs, const OskQuestTarget *t) {
    static u32 ref;
    static f32 near_t;
    const u32 want = t->alias_ref;
    const u32 kind = want ? osk_quest_ref_base(qs, want) : 0;
    f32 at[3], gap;
    if (!kind || t->door || !A.col || !(osk_items_is_container(kind) || osk_items_kind(kind) != OSK_ITEM_NONE) ||
        hypotf(t->pos[0] - A.player.pos[0], t->pos[1] - A.player.pos[1]) > 260.f || fabsf(t->pos[2] - A.player.pos[2]) > 200.f) { near_t = 0.f; return; }
    if (ref != want) ref = want, near_t = 0.f;
    if ((near_t += 1.f) < 8.f) return;
    memcpy(at, t->pos, 12), at[2] += 12.f;
    const f32 eye[3] = {A.player.pos[0], A.player.pos[1], A.player.pos[2] + osk_player_eye_height(&A.player)};
    const u32 by = deeds_first_hit(eye, at, &gap);
    if (by == want) { near_t = 0.f; deeds_take(qs, want, gap); return; } /* in sight: his crosshair missed it, his hand does not */
    if (by && osk_quest_ref_kind(qs, by) == OSK_FOURCC('D', 'O', 'O', 'R') && gap < 260.f) {
        const u32 lv = ref_lock(by);
        OSK_LOGI("mq: deed: door %08x before %08x (lock %u): opened", (unsigned)by, (unsigned)want, (unsigned)lv);
        if (!lv || unlock(by, lv)) osk_quest_door_use(qs, by, osk_quest_ref_base(qs, by), 0x14u);
        near_t = 2.f;
        return;
    }
    static u32 turn;
    for (u32 k = 0; k < 24; k++, turn++) {
        const f32 a = (f32)(turn % 8u) * 0.7853982f, r = 80.f + 45.f * (f32)(turn / 8u % 3u);
        f32 p[3] = {at[0] + sinf(a) * r, at[1] + cosf(a) * r, at[2]}, g;
        if (!mq_stands(NULL, p) && !mq_floor(p, at[2] - 60.f)) continue;
        if (fabsf(p[2] - at[2]) > 110.f) continue;
        const f32 e[3] = {p[0], p[1], p[2] + osk_player_eye_height(&A.player)};
        const u32 hit = deeds_first_hit(e, at, &g);
        const int door = hit && osk_quest_ref_kind(qs, hit) == OSK_FOURCC('D', 'O', 'O', 'R');
        if (hit != want && !door) continue;
        OSK_LOGI("mq: deed: %08x is behind %08x: round to (%.0f %.0f %.0f), %s in sight there", (unsigned)want, (unsigned)by, (double)p[0], (double)p[1], (double)p[2],
                 door ? "a door before it" : "it is");
        turn++, near_t = 4.f;
        osk_player_place(&A.player, p, atan2f(at[0] - p[0], at[1] - p[1]));
        BOT.n = 0;
        if (!door) near_t = 0.f, deeds_take(qs, want, g);
        return;
    }
    static f32 told;
    if (s_mq_clock > told) told = s_mq_clock + 60.f, OSK_LOGW("mq: deed: no place to reach %08x from (behind %08x at %.0f)", (unsigned)want, (unsigned)by, (double)gap);
}

/* "Burn three bee hives": Flames at what breaks around the marker, a hive at a time. "Smash Bersi's prized Dwarven Urn": the
 * sword at the thing itself, when the people have nothing more to say to him. */
static int deeds_strike(OskQuestSys *qs, u32 ref, u32 base, int burn) {
    static struct { u32 ref, n; } hit[16];
    static f32 next;
    u32 k = 0;
    if (!prop_break_dest(base) || osk_quest_ref_disabled(qs, ref) || prop_break_stage(ref, base) >= (burn ? 2 : 3)) return 0;
    while (k < 15 && hit[k].ref && hit[k].ref != ref) k++;
    if (hit[k].ref != ref) hit[k].ref = ref, hit[k].n = 0;
    if (hit[k].n >= 12) return 0;
    if (s_mq_clock < next) return 1;
    next = s_mq_clock + 1.f, hit[k].n++;
    if (burn) osk_quest_spell_object(qs, 0x14u, 0x00012FCDu, ref, base);
    else osk_quest_object_hit(qs, ref, base, 0x14u, osk_item_base(CB.weapon_form), 0, OSK_QHIT_POWER);
    OSK_LOGI("mq: deed: %s %08x (%u), its stage %d", burn ? "burns" : "strikes", (unsigned)ref, (unsigned)hit[k].n, prop_break_stage(ref, base));
    return 1;
}
static void deeds_break(OskQuestSys *qs, const OskQuestTarget *t, u32 n) {
    const OskWorldCell *cells[64];
    char say[96];
    for (u32 i = 0; i < n; i++) {
        say[0] = 0;
        osk_quest_objective_text(qs, t[i].quest, t[i].objective, say, sizeof say);
        const int burn = !strncmp(say, "Burn ", 5), smash = strstr(say, "Smash ") != NULL;
        const f32 d = hypotf(t[i].pos[0] - A.player.pos[0], t[i].pos[1] - A.player.pos[1]);
        if (!burn && !smash) continue;
        if (smash && !t[i].door && d < 200.f && fabsf(t[i].pos[2] - A.player.pos[2]) < 200.f)
            deeds_strike(qs, t[i].alias_ref, osk_quest_ref_base(qs, t[i].alias_ref), 0);
        if (smash && (!BOT.have || (BOT.t.alias_ref != t[i].alias_ref && mq_talked_out(BOT.t.alias_ref))) &&
            prop_break_stage(t[i].alias_ref, osk_quest_ref_base(qs, t[i].alias_ref)) < 3)
            BOT.t = t[i], BOT.have = 1;
        if (!burn || t[i].door || d > 900.f) continue;
        const u32 nc = osk_world_ready_cells(cells, 64);
        for (u32 c = 0; c < nc; c++)
            for (u32 r = 0; r < cells[c]->ref_count; r++) {
                const OskCellRef *f = &cells[c]->refs[r];
                if (hypotf(f->pos[0] - t[i].pos[0], f->pos[1] - t[i].pos[1]) < 900.f && osk_world_ref_enabled(cells[c]->id, r) &&
                    osk_quest_hears_hit(qs, f->form_id, f->base_form_id) && deeds_strike(qs, f->form_id, f->base_form_id, 1)) return;
            }
    }
}

static void bot_deeds(OskQuestSys *qs, const OskQuestTarget *t, u32 n) {
    deeds_victim(qs, t, n);
    deeds_break(qs, t, n);
    if (BOT.have && BOT.t.alias_ref) {
        deeds_plant(qs, &BOT.t);
        deeds_reach(qs, &BOT.t);
    }
    if (!BOT.have && s_mq_line && MQ.since > 20.f && osk_quest_waits_for_sleep(qs, k_mq, k_mq_n)) deeds_sleep(qs);
}
