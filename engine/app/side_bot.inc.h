/* Part of app.c: the test player on side quests (OSK_BOT=mq:C00,DA05). The quest's own markers lead him; when they do not
 * lead on, osk_side_brain (side_brain.h, on the computer only) names the next thing to do and it is done here with the
 * player's own means. Nothing is ever forced or started for him: without a way on the run ends with "side: END".
 * What he could only do by hand (a thing the crosshair never found, a person who would not talk) is logged as "side: BY HAND". */
#include "ui/ui_internal.h" /* the gift menu */
#define SIDE_OBJ 60000u /* the "objective" of a goal the brain gave */
static struct {
    u32 quest;
    int have, hit, talked, said, used, ok, busy, over, barred, casts, more; /* over: 1 nothing left to try */
    OskSideGoal g;
    int hurry; /* the step before was one of two in a row: he runs */
    f32 t, at_t, hold_t, idle_t, busy_t, look_t, wait_t;
    int turns;
    u32 seen[24], nseen; /* the places he came to since the last step */
    u32 space, waited, kill; /* kill: whom he is after; s_side_kill once he is close: from there it is a fight */
    s32 sig;
    int place; /* SIDE.g.pos counts, once he is in that space, and not where they are now */
} SIDE;
static int side_on(void) { return osk_side_brain && s_mq_line; }
static u32 side_quest(void) { return SIDE.quest; }
/* what he presses, or whom he speaks to, where he stands: the marker's, or a goal that is done that way */
static int side_presses(void) {
    if (!side_on()) return 1;
    if (ORD.ref) return 0; /* (CROSS is an order now) */
    if (!SIDE.have) return !s_side_kill;
    if (SIDE.used) return 0;
    return SIDE.g.how == OSK_SIDE_TALK || SIDE.g.how == OSK_SIDE_USE || SIDE.g.how == OSK_SIDE_CRAFT || SIDE.g.how == OSK_SIDE_LEAVE || (SIDE.g.how == OSK_SIDE_TAKE && !SIDE.kill) || BOT.t.door;
}
static int side_unseen(u32 ref) { /* here, and without a model: no crosshair finds it */
    const OskWorldCell *cells[64];
    const u32 nc = osk_world_ready_cells(cells, 64);
    for (u32 c = 0; c < nc; c++)
        for (u32 i = 0; i < cells[c]->ref_count; i++) {
            const OskCellRef *r = &cells[c]->refs[i];
            if (r->form_id == ref) return !(r->mesh_index < cells[c]->mesh_count && !(r->flags & OSK_REFF_MARKER) && cells[c]->mesh_keys[r->mesh_index]);
        }
    return 0;
}
/* the crosshair is still on another lever than the one he came for: not that one (Folgunthur's four) */
static int side_beside(u32 ref) {
    static f32 t;
    if (!SIDE.have || SIDE.g.how != OSK_SIDE_USE || !ref || ref == SIDE.g.ref || SIDE.t < t) { t = SIDE.have ? SIDE.t : 0.f; return 0; }
    if (SIDE.t - t < 20.f && !BOT.t.door && osk_quest_ref_kind(osk_quest_app_sys(), ref) == OSK_FOURCC('D', 'O', 'O', 'R')) return 1; /* (nor through a portal beside a basin) */
    return SIDE.t - t < 20.f && osk_quest_ref_kind(osk_quest_app_sys(), ref) == OSK_FOURCC('A', 'C', 'T', 'I') && !strcmp(osk_quest_ref_name(osk_quest_app_sys(), ref), osk_quest_ref_name(osk_quest_app_sys(), SIDE.g.ref));
}
static int side_yields(void) { return side_on() && SIDE.have && SIDE.g.how == OSK_SIDE_ARREST; } /* no hand against the law */
static u32 s_side_used; /* what he used last, and how long ago: a lever is not pulled again at once for the gate it opens */
static f32 s_side_used_t;
static void side_used(u32 ref) { /* a lever pulled four times in a second counts four times (MG02's grate): once */
    s_side_used = ref, s_side_used_t = 0.f;
    if (SIDE.have && SIDE.g.how == OSK_SIDE_USE && ref == SIDE.g.ref) SIDE.used = 1;
}
static void side_barred(u32 door) {
    OSK_LOGI("side: NOTE: door %08x wants a key he does not have", (unsigned)door);
    SIDE.barred = 1;
    osk_side_brain->barred(door);
}
static int side_choice(OskQuestSys *qs, const OskDialogueView *v) {
    const int c = osk_side_brain->choice(qs, SIDE.quest, v);
    if (SIDE.have && SIDE.g.how == OSK_SIDE_TALK && v->speaker == SIDE.g.ref) SIDE.talked = 1, SIDE.said |= c >= 0;
    if (SIDE.have && SIDE.g.how == OSK_SIDE_USE && v->speaker == SIDE.g.ref) SIDE.used = 1; /* (a person used is a person spoken to) */
    return c;
}
/* 1: the run is over: every quest of the line is, or there is no way on in one of them */
static void side_done(const char *how);
static void side_counts(OskQuestSys *qs) { /* a stone more of the 24 is a step forward too (100 times at most) */
    static u32 quest, seen, n;
    static f32 next;
    if (quest != SIDE.quest) quest = SIDE.quest, seen = n = 0, next = 0.f;
    if (MQ.t < next && next < MQ.t + 11.f) return;
    next = MQ.t + 10.f;
    u32 h = 2166136261u;
    for (u32 o = 0; o < 400u; o++) {
        char say[96] = "";
        const int st = osk_quest_objective_state(qs, SIDE.quest, o);
        if (st <= 0 || !(st & OSK_QOBJ_DISPLAYED) || (st & (OSK_QOBJ_COMPLETED | OSK_QOBJ_FAILED))) continue;
        osk_quest_objective_text(qs, SIDE.quest, o, say, sizeof say);
        for (const char *c = say; *c; c++) h = (h ^ (u8)*c) * 16777619u;
    }
    if (h != seen && seen && n++ < 100u) MQ.since = 0.f;
    seen = h;
}
static int side_end(OskQuestSys *qs, int over) {
    if (over) return 0;
    side_counts(qs);
    if (!SIDE.over && MQ.since < 2400.f) return 0;
    OSK_LOGW("side: END %s stage %d running %d: %s, at (%.0f %.0f %.0f) cell %08x world %08x", osk_quest_edid(qs, SIDE.quest), osk_quest_get_stage(qs, SIDE.quest),
             osk_quest_is_running(qs, SIDE.quest), SIDE.over ? "no way on" : "2400 s without a new stage", (double)A.player.pos[0], (double)A.player.pos[1],
             (double)A.player.pos[2], (unsigned)(DR.interior ? DR.interior_cell : 0), (unsigned)DR.cur_world);
    for (u32 o = 0; o < 400u; o++) {
        char say[96] = "";
        const int st = osk_quest_objective_state(qs, SIDE.quest, o);
        if (st <= 0 || !(st & OSK_QOBJ_DISPLAYED) || (st & (OSK_QOBJ_COMPLETED | OSK_QOBJ_FAILED))) continue;
        osk_quest_objective_text(qs, SIDE.quest, o, say, sizeof say);
        OSK_LOGW("side:   open objective %u \"%s\"", (unsigned)o, say);
    }
    if (osk_side_brain->give_up(qs)) { SIDE.over = 0, MQ.since = 0.f; if (SIDE.have) side_done("given up"); return 0; }
    MQ.done = 1;
    return 1;
}
/* Some are to be spoken to from where they let one stand: Vald comes past the gate of the yard he guards, and attacks who
 * walks through it. */
static const struct { u32 who, world; f32 at[3]; } k_talk_from[] = {{0x72B09u, 0x16BB4u, {177222.f, -96142.f, 11145.f}}};
static const OskCellRef *bot_drawn_ref(u32 form);
static u32 side_targets(OskQuestSys *qs, OskQuestTarget *t, u32 cap) {
    if (!cap) return 0;
    if (!SIDE.have && SIDE.more) return 0; /* (the next step comes at once) */
    if (!SIDE.have && SIDE.busy && SIDE.busy_t < 75.f && osk_side_brain->overseas(qs, SIDE.quest)) return 0; /* (he hears them out, and does not go to a marker that is not first) */
    if (!SIDE.have) return osk_side_brain->targets(qs, SIDE.quest, t, cap);
    memset(t, 0, sizeof *t);
    if (SIDE.g.how == OSK_SIDE_WAIT || !SIDE.g.ref) return 0;
    if (SIDE.g.straight && space_is_here(SIDE.g.world, SIDE.g.cell)) SIDE.place = 1;
    if ((SIDE.place && space_is_here(SIDE.g.world, SIDE.g.cell)) || !osk_quest_ref_target(qs, SIDE.g.ref, t)) {
        t->alias_ref = SIDE.g.ref, memcpy(t->pos, SIDE.g.pos, 12), t->world = SIDE.g.world, t->cell = SIDE.g.cell;
        t->in_player_space = space_is_here(t->world, t->cell);
    } else osk_side_brain->around(qs, t);
    if (t->door && t->door != SIDE.g.ref && !SIDE.g.cell && !DR.interior && SIDE.g.world == DR.cur_world && hypotf(SIDE.g.pos[0] - A.player.pos[0], SIDE.g.pos[1] - A.player.pos[1]) < 200.f &&
        fabsf(SIDE.g.pos[2] - A.player.pos[2]) < 250.f) t->door = 0, t->in_player_space = 1, memcpy(t->pos, SIDE.g.pos, 12); /* (he is up there with it, whatever door the way there has) */
    if (SIDE.g.how == OSK_SIDE_TRIGGER && !SIDE.place && t->in_player_space && !t->door && !BOT.n && SIDE.t > 5.f) { /* no way to its middle (one high as a tower, over the Misty Grove): to a spot in it where he can stand */
        static u32 of;
        static f32 again;
        f32 sp[3];
        if (of != SIDE.g.ref || SIDE.t < again - 5.f) of = SIDE.g.ref, again = 0.f;
        if (SIDE.t >= again) {
            again = SIDE.t + 5.f;
            if (osk_quest_trigger_spot(qs, SIDE.g.ref, A.player.pos, mq_stands, NULL, sp))
                SIDE.place = 1, memcpy(SIDE.g.pos, sp, 12), memcpy(t->pos, sp, 12), SIDE.g.world = DR.interior ? 0 : DR.cur_world, SIDE.g.cell = DR.interior ? DR.interior_cell : 0;
        }
    }
    if (SIDE.g.how == OSK_SIDE_USE && !SIDE.place && t->in_player_space && !t->door) { /* drawn far from where it is placed (the lid of the meadery's vat, 312 above the vat's foot): there */
        const OskCellRef *drawn = bot_drawn_ref(SIDE.g.ref);
        if (drawn && drawn->sphere[3] > 0.f && drawn->sphere[3] < 150.f && (fabsf(drawn->sphere[2] - t->pos[2]) > 150.f || (drawn->sphere[3] < 60.f && hypotf(drawn->sphere[0] - t->pos[0], drawn->sphere[1] - t->pos[1]) > 120.f))) /* (or out on the moondial's ring, DLC1VQ04) */
            SIDE.place = 1, memcpy(SIDE.g.pos, drawn->sphere, 12), memcpy(t->pos, drawn->sphere, 12), SIDE.g.world = DR.interior ? 0 : DR.cur_world, SIDE.g.cell = DR.interior ? DR.interior_cell : 0;
    }
    if (SIDE.g.how == OSK_SIDE_LEAVE && t->in_player_space && !t->door) t->door = SIDE.g.ref;
    if (s_bot_bow.ref && SIDE.kill && bot_bow_spot(t->pos)) t->door = 0;
    t->quest = SIDE.quest, t->objective = SIDE_OBJ;
    return 1;
}
static int side_friend(u32 ref) {
    OskQuestSys *qs = osk_quest_app_sys();
    static u32 was, quest;
    static int is;
    int spoke = 0;
    OskActorState as;
    OskRecNpc n;
    if (!side_on() || !SIDE.quest || !ref || ref == s_side_kill || osk_combat_brawl_with(&s_brawl, ref)) return 0;
    char say[128] = "";
    if (SIDE.quest == 0xD1444u && osk_quest_get_stage(qs, SIDE.quest) >= 100) return 0; /* (the war's last fight: who is left standing beside the general on his knees fights on) */
    if (BOT.t.alias_ref == ref && BOT.t.quest == SIDE.quest && osk_quest_objective_text(qs, SIDE.quest, BOT.t.objective, say, sizeof say) && !strncmp(say, "Kill", 4)) return 0; /* (Alain Dufont, spoken to in the thick of it: DB03 20) */
    for (u32 i = 0; i < 8; i++) spoke |= s_side_spoke[i] == ref;
    if (was != ref || quest != SIDE.quest) {
        was = ref, quest = SIDE.quest;
        is = 0;
        for (u32 a = 0; a < 256u && !is; a++) is = osk_quest_alias_ref(qs, quest, a) == ref;
        is = is && osk_actors_get(ref, &as) && osk_rec_lookup_row(&CB.npc, as.npc_id, &n, sizeof n) && ((n.acbs_flags & 0x20u) || spoke) && !osk_quest_actor_hostile_by_nature(qs, ref, as.npc_id);
    }
    return is;
}
static int side_thief(const OskSideGoal *g) { return g->how == OSK_SIDE_ROB || (g->how == OSK_SIDE_TAKE && g->item); }
/* The way ended beside a thing and it is not to be seen from there (a pedestal behind a rock): he walks round it. The k-th
 * nearest place about it with a floor, room to stand and a clear look at it. */
static int side_round(u32 ref, const f32 to[3], u32 k) {
    const OskCellRef *drawn = bot_drawn_ref(ref);
    const f32 *mid = drawn ? drawn->sphere : to, up = osk_player_eye_height(&A.player);
    struct { f32 yaw, d, score; } spot[48];
    u32 n = 0;
    for (int i = 0; i < 48; i++) {
        const f32 a = (f32)(i % 16) * 0.3926991f, r = 65.f + 35.f * (f32)(i / 16), down[3] = {0.f, 0.f, -1.f}, high[3] = {0.f, 0.f, 1.f};
        const f32 o[3] = {to[0] + sinf(a) * r, to[1] + cosf(a) * r, fmaxf(to[2], A.player.pos[2]) + 100.f};
        OskRayHit h;
        if (!osk_collision_raycast(A.col, o, down, 300.f, &h) || h.distance < 10.f || h.normal[2] < 0.6f || fabsf(h.point[2] - to[2]) > 200.f) continue;
        const f32 feet[3] = {h.point[0], h.point[1], h.point[2] + 20.f}, eye[3] = {feet[0], feet[1], h.point[2] + up};
        if (osk_collision_raycast(A.col, feet, high, 100.f, &h)) continue;
        const f32 see[3] = {mid[0] - eye[0], mid[1] - eye[1], mid[2] - eye[2]}, l = sqrtf(see[0] * see[0] + see[1] * see[1] + see[2] * see[2]);
        if (osk_collision_raycast(A.col, eye, see, l, &h) && hit_ref(&h, NULL) != ref && h.distance < l - 25.f) continue;
        const f32 g[3] = {feet[0] - A.player.pos[0], feet[1] - A.player.pos[1], 0.f}, d = hypotf(g[0], g[1]), from[3] = {A.player.pos[0], A.player.pos[1], A.player.pos[2] + 45.f};
        const int open = d < 1.f || !osk_collision_raycast(A.col, from, g, d, &h);
        spot[n].yaw = atan2f(g[0], g[1]), spot[n].d = d, spot[n].score = d + (open ? 0.f : 400.f), n++;
    }
    if (!n) return 0;
    for (u32 i = 0; i < n; i++) {
        u32 before = 0;
        for (u32 j = 0; j < n; j++) before += spot[j].score < spot[i].score || (spot[j].score == spot[i].score && j < i);
        if (before != (k * 3u) % n) continue;
        BOT.out_yaw = spot[i].yaw, BOT.out_t = fminf(spot[i].d / 250.f + 0.2f, 2.5f);
        return 1;
    }
    return 0;
}
static void side_begin(void) { /* SIDE.g, from now on */
    SIDE.have = 1, SIDE.t = SIDE.at_t = SIDE.wait_t = 0.f, SIDE.hit = SIDE.talked = SIDE.said = SIDE.used = SIDE.barred = SIDE.casts = 0, SIDE.ok = 1, SIDE.waited = 0, SIDE.place = SIDE.g.place, SIDE.kill = s_side_kill = 0;
    SIDE.space = DR.interior ? DR.interior_cell : DR.cur_world;
    for (u32 i = 0; i < OSK_ARRAY_COUNT(k_talk_from); i++)
        if (SIDE.g.how == OSK_SIDE_TALK && SIDE.g.ref == k_talk_from[i].who) SIDE.place = 1, SIDE.g.world = k_talk_from[i].world, SIDE.g.cell = 0, memcpy(SIDE.g.pos, k_talk_from[i].at, 12);
    BOT.stuck_t = BOT.out_t = 0.f, s_bot_jump = 0;
    s_mq_nearer_t = s_bot_lost_t = 0.f, s_bot_len_ref = ~0u, BOT.plan_t = 0.f, MQ.travel_t = 0.f, MQ.best = 1e30f, MQ.best_t = 0.f;
}
/* A place that a stage waits for him to walk into, and he has no other errand: he walks there (each twice). */
static int side_off_to(u32 how, u32 ref, u32 item, const f32 at[3], u32 world, u32 cell) {
    static struct { u32 ref, n; } been[32];
    u32 k = 0;
    while (k < 31 && been[k].ref && been[k].ref != ref) k++;
    if (SIDE.have) return 1;
    if (been[k].ref == ref && been[k].n >= 2) return 0;
    if (been[k].ref != ref) been[k].ref = ref, been[k].n = 0;
    been[k].n++;
    memset(&SIDE.g, 0, sizeof SIDE.g);
    SIDE.g.how = how, SIDE.g.ref = ref, SIDE.g.item = item, SIDE.g.world = world, SIDE.g.cell = cell, memcpy(SIDE.g.pos, at, 12);
    side_begin();
    SIDE.place = how == OSK_SIDE_VISIT;
    OSK_LOGI("side: %s at %08x, %.0f away: he walks there", how == OSK_SIDE_TRIGGER ? "a stage waits for him" : "somebody waits for him", (unsigned)ref, (double)hypotf(at[0] - A.player.pos[0], at[1] - A.player.pos[1]));
    return 1;
}
static void side_into(u32 trigger, const f32 at[3], u32 world, u32 cell) {
    if (!SIDE.have && osk_side_brain->known(osk_quest_app_sys(), SIDE.quest, 0)) { SIDE.more = 1; return; } /* (he knows what comes before that: DA16's library) */
    side_off_to(OSK_SIDE_TRIGGER, trigger, 0, at, world, cell);
}
/* to somebody who waits to greet him, or a scene that waits for him near them; 0 = he has been, and it did not help */
static int side_meet(u32 who, f32 within, const f32 at[3], u32 world, u32 cell) {
    return side_off_to(OSK_SIDE_VISIT, who, within > 1700.f ? 1200u : within < 150.f ? 100u : (u32)(within * 0.7f), at, world, cell);
}
/* who waits to greet him: in the quests he plays, else in the one he has turned to on the way (the North Gate's guard, DialogueRiftenGateGuards) */
static u32 greeter_waits(OskQuestSys *qs, f32 pos[3], u32 *world, u32 *cell, f32 *within) {
    const u32 who = osk_quest_greet_player_goal(qs, k_mq, k_mq_n, pos, world, cell, within), q = side_quest();
    return who || !side_on() || !q ? who : osk_quest_greet_player_goal(qs, &q, 1, pos, world, cell, within);
}
static void side_done(const char *how) {
    BOT.stuck_t = BOT.out_t = 0.f, s_bot_jump = 0;
    static const char *const k[] = {"nothing", "walk into", "use", "take", "visit", "kill", "loot", "give to", "break", "leave by", "talk to", "wait", "did", "cast at", "put on", "craft at", "rob", "order", "arrested by", "shout", "buy from"};
    if (SIDE.have) OSK_LOGI("side: %s %08x: %s (%.0f s)", k[SIDE.g.how % OSK_ARRAY_COUNT(k)], (unsigned)SIDE.g.ref, how, (double)SIDE.t);
    if (SIDE.have && side_thief(&SIDE.g) && !SIDE.g.more) A.player.sneaking = 0;
    if (SIDE.have && (SIDE.g.how == OSK_SIDE_USE || SIDE.g.how == OSK_SIDE_TAKE) && !strcmp(how, "used") && osk_quest_ref_disabled(osk_quest_app_sys(), SIDE.g.ref)) {
        static u32 got[64], ngot; /* a stone of Barenziah picked up is a step forward, though no stage and no text says so */
        u32 i = 0;
        while (i < OSK_ARRAY_COUNT(got) && got[i] != SIDE.g.ref) i++;
        if (i == OSK_ARRAY_COUNT(got)) got[ngot++ % OSK_ARRAY_COUNT(got)] = SIDE.g.ref, MQ.since = 0.f;
    }
    if (SIDE.have) osk_side_brain->result(osk_quest_app_sys(), &SIDE.g, SIDE.g.how == OSK_SIDE_TALK ? SIDE.said : SIDE.ok);
    SIDE.have = SIDE.hit = SIDE.talked = SIDE.said = SIDE.used = SIDE.barred = 0, SIDE.ok = 1, SIDE.kill = s_side_kill = 0;
    SIDE.more = SIDE.g.more, SIDE.hurry = SIDE.g.more && SIDE.g.how == OSK_SIDE_USE;
    SIDE.t = SIDE.at_t = SIDE.idle_t = 0.f;
    BOT.n = 0, BOT.plan_t = 0.f;
    memset(&s_bot_drag, 0, sizeof s_bot_drag);
    bot_bow_stop();
}
/* everything out of a container or off a body, as "take all" does; 1 = `item` (a base, 0 any) is his now */
static u32 s_side_gave; /* what he put something into: it stays there until a step wants something out of it */
/* a stream he aims at a thing is held on it for as long as the step gives him (Arniel's convectors) */
static void side_holds_on(u32 spell) {
    const f32 more = SIDE.g.secs - 7.f;
    if (more > 0.f && app_magic_concentration(spell) && !osk_quest_ref_is_actor(osk_quest_app_sys(), SIDE.g.ref)) s_bot_spell.t += more, s_bot_spell.full += more, s_bot_spell.hold = 1;
}
static f32 side_dive_over(void) { return SIDE.have && SIDE.g.how == OSK_SIDE_USE ? 10.f : 0.f; } /* (a handle: his hands to it, not his feet) */
static int side_dives(const f32 to[3]) {
    const f32 o[3] = {A.player.pos[0], A.player.pos[1], A.player.pos[2] + 60.f}, d[3] = {to[0] - o[0], to[1] - o[1], to[2] - o[2]}, l = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    const f32 n[3] = {d[0] / l, d[1] / l, d[2] / l};
    OskRayHit h;
    return l > 1.f && SIDE.have && (!osk_collision_raycast(A.col, o, n, l, &h) || l - h.distance < 60.f);
}
static int side_left_there(u32 ref) {
    if (ref && SIDE.have && SIDE.g.how == OSK_SIDE_USE && SIDE.g.item && ref == SIDE.g.ref && osk_quest_ref_is_actor(osk_quest_app_sys(), ref)) return 1; /* (what a perk does with a body may need what is on it) */
    return ref && ref == s_side_gave && !(SIDE.have && SIDE.g.how == OSK_SIDE_LOOT);
}
static int side_loot(u32 ref, u32 item) {
    OskQuestSys *qs = osk_quest_app_sys();
    if (side_left_there(ref) || !osk_quest_activate(qs, ref, 0x14u)) return 0; /* (opened as by hand: its scripts hear of it) */
    const u32 base = osk_quest_ref_base(qs, ref);
    const int actor = osk_quest_ref_is_actor(qs, ref);
    OskInventory *c = osk_loot_open(ref, base, actor ? OSK_CONT_KIND_CORPSE : OSK_CONT_KIND_CONTAINER);
    u32 got = 0, n = 0;
    while (c && c->n) {
        const OskInvStack st = c->s[c->n - 1];
        const s32 m = osk_inv_transfer(c, c->n - 1, st.count, osk_inv_player(), 0);
        if (m <= 0) break;
        osk_app_item_acquired(st.form, m, ref, 0), n++;
        got |= osk_item_base(st.form) == item;
        OSK_LOGI("side: takes %08x x%d from %08x", (unsigned)st.form, (int)m, (unsigned)ref);
    }
    if (n) osk_loot_touch(ref);
    return item ? (int)(got || osk_inv_count(osk_inv_player(), item) > 0) : n != 0;
}
/* the first of a merchant's goods with that keyword, for its price, as the barter menu does it; 1 bought, 0 none there */
static int side_buy(u32 ref, u32 keyword) {
    OskQuestSys *qs = osk_quest_app_sys();
    OskMerchantInfo mi;
    u32 i;
    if (!osk_app_merchant(ref, &mi)) return 0;
    OskInventory *c = osk_merchant_open(&mi, (f32)osk_quest_game_days(qs)), *own = osk_inv_player();
    f32 buy = 1.f, sell = 1.f;
    osk_merchant_prices(100.f, NULL, ref, &buy, &sell);
    for (i = 0; c && i < c->n; i++) {
        u32 kw[32], k = 0;
        const u32 form = c->s[i].form, n = osk_items_keywords(osk_item_base(form), kw, 32);
        OskItemInfo it;
        while (k < n && kw[k] != keyword) k++;
        if (k >= n || !osk_items_get(form, &it)) continue;
        const s32 price = (s32)ceilf((f32)it.value * buy);
        if (osk_inv_count(own, OSK_FORM_GOLD) < price || osk_inv_transfer(c, i, 1, own, 0) != 1) continue;
        osk_inv_remove(own, OSK_FORM_GOLD, price), osk_inv_add(c, OSK_FORM_GOLD, price, 0), osk_loot_touch(mi.chest);
        OSK_LOGI("side: buys %s from %08x for %d", it.name, (unsigned)ref, (int)price);
        s_item_bought = 1, osk_app_item_acquired(form, 1, mi.chest, 0), s_item_bought = 0;
        return 1;
    }
    return 0;
}
/* one try at a pocket, with the odds of the menu; 1 has it, -1 caught, 0 not in there */
static int side_pocket(u32 ref, u32 item) {
    OskQuestSys *qs = osk_quest_app_sys();
    OskInventory *c = osk_loot_open(ref, osk_quest_ref_base(qs, ref), OSK_CONT_KIND_CORPSE);
    const s32 i = c ? osk_inv_find(c, item) : -1;
    OskItemInfo it;
    OskQuestActorStats st;
    if (i < 0 || !osk_items_get(item, &it)) return 0;
    const int seen = app_detects_player(ref), skill = osk_quest_actor_stats(qs, ref, osk_quest_ref_base(qs, ref), &st) ? st.skill[OSK_AV_PICKPOCKET - 6] : 15;
    OskPickpocketParams pp; /* (as the menu works it out: ui_swf_menus.c pick_chance, which has his skills only while it is open) */
    memset(&pp, 0, sizeof pp);
    if (!osk_quest_actor_value(qs, 0x14u, OSK_AV_PICKPOCKET, 0, &pp.player_skill)) pp.player_skill = 15.f;
    pp.target_skill = (f32)(skill > 0 ? skill : 15), pp.item_value = (f32)(it.value > 0 ? it.value : 0), pp.item_weight = it.weight > 0.f ? it.weight : 0.f;
    pp.is_gold = it.kind == OSK_ITEM_GOLD, pp.is_key = it.kind == OSK_ITEM_KEY, pp.target_detected = (u8)(seen != 0);
    const int pct = (int)floorf(osk_crime_pickpocket_chance_ex(&pp, NULL, osk_app_player_perks(), ref, item) + 0.5f), ok = rand() % 100 < pct && !side_yields(); /* (to be caught he is clumsy: at best one try in ten goes wrong) */
    OSK_LOGI("side: picks the pocket of %08x for %08x: %d%%, %s, %s", (unsigned)ref, (unsigned)item, pct, seen ? "seen" : "unseen", ok ? "has it" : "caught");
    if (ok) osk_inv_transfer(c, (u32)i, 1, osk_inv_player(), OSK_INVF_STOLEN), osk_loot_touch(ref), osk_app_item_acquired(item, 1, ref, 0);
    app_on_pickpocket(ref, ok, item, 1, it.value);
    return ok ? 1 : -1;
}
/* The greatsword he was given for a player of his level (side_quests.py), as the inventory menu puts it on. */
static void side_arm(void) {
    static int done, seeded;
    if (!seeded && getenv("OSK_SEED")) osk_quest_people_seed(osk_quest_app_sys()); /* another try: other people from the lists, other places */
    seeded = 1;
    if (done || osk_inv_find(osk_inv_player(), 0x139B7u) < 0) return;
    done = 1;
    if (osk_inv_equip(0x139B7u, 1) == OSK_OK) quest_on_equip_item(0x139B7u), OSK_LOGI("side: takes the better sword");
}
/* Ill with what makes a vampire of him in three days: he drinks the cure, as people shut the door on who is not himself
 * (Isran, for one). */
static void side_cured(void) {
    static u32 nth;
    if (nth++ % 900u || (!app_magic_knows(0xB8780u) && !app_magic_knows(0x020037E9u))) return;
    osk_inv_add(osk_inv_player(), 0xAE723u, 1, 0);
    OSK_LOGI("side: is ill, drinks the cure: %d", osk_inv_use(0xAE723u) == OSK_OK);
}
static void side_act(OskQuestSys *qs, f32 dt) {
    OskSideGoal *g = &SIDE.g;
    side_cured();
    OskQuestTarget t;
    SIDE.t += dt;
    static f32 used_t;
    used_t = SIDE.used && g->how == OSK_SIDE_USE ? used_t + dt : 0.f;
    /* (a portal that has taken him elsewhere: not back in after it) */
    if ((SIDE.used || SIDE.hit) && g->how == OSK_SIDE_USE && g->cell && !(DR.interior && DR.interior_cell == g->cell)) { side_done("used"); return; }
    if (used_t > (g->more ? 0.5f : 7.f)) { side_done("used"); return; } /* (from the press on, wherever he has got to since) */
    if (SIDE.barred) { SIDE.ok = 0; side_done("behind a door that wants a key"); return; }
    if (g->how == OSK_SIDE_WEAR) { /* (as the inventory menu does it) */
        const int book = osk_items_kind(g->item) == OSK_ITEM_BOOK && osk_inv_find(osk_inv_player(), g->item) >= 0; /* (it is read) */
        if (book) read_book(g->item);
        const int on = book || osk_inv_equip(g->item, 1) == OSK_OK, drunk = !on && osk_inv_use(g->item) == OSK_OK; /* (a potion) */
        if (on && !book) quest_on_equip_item(g->item);
        SIDE.ok = on || drunk;
        side_done(on ? "on" : drunk ? "drunk" : "not on");
        return;
    }
    if (g->how == OSK_SIDE_DROP) { /* (as the inventory menu does it, and then the crosshair) */
        const int i = SIDE.hit ? -1 : osk_inv_find(osk_inv_player(), g->item);
        if (!SIDE.hit && (i < 0 || osk_witems_drop((u32)i, 1) <= 0)) { side_done("has none to drop"); return; }
        if (!SIDE.hit) { osk_inv_left(g->item, 1, 0), SIDE.hit = 1, SIDE.wait_t = 2.f; return; }
        if ((SIDE.wait_t -= dt) > 0.f) return;
        for (u32 k = 0; k < OSK_WITEMS_DROPPED_MAX; k++) {
            const OskDroppedItem *d = osk_witems_dropped(k);
            if (!d || d->form != g->item) continue;
            memset(&IT.target, 0, sizeof IT.target);
            IT.target.type = OSK_WTARGET_DROPPED, IT.target.ref = 0xFF000000u | k, IT.target.base = d->form, IT.target.count = d->count;
            items_activate();
            break;
        }
        side_done("dropped and taken");
        return;
    }
    s_pc.wanted = g->how == OSK_SIDE_USE ? (int)(g->item & 0xFFu) : 0; /* (the choice a perk offers on a body; 0x100: on one who lives) */
    if (g->how == OSK_SIDE_CAST && !g->ref) {
        if (!SIDE.hit && bot_cast_start(g->item, NULL)) SIDE.hit = 1;
        else if (!SIDE.hit || !bot_casting()) side_done(SIDE.hit ? "on himself" : "cannot cast it");
        return;
    }
    if (g->how == OSK_SIDE_DRAG) { /* to the body, a hold of it, and with it to the place */
        f32 at[3], now[2];
        const f32 *p = A.player.pos;
        if (SIDE.t > 120.f || !osk_quest_ref_position(qs, g->item, at, NULL, NULL)) { SIDE.ok = 0, side_done("cannot drag it"); return; }
        if (!SIDE.hit) { /* (where it lies, not where it was placed) */
            OskActorState as;
            if (osk_actors_get_loaded(g->ref, &as)) memcpy(g->pos, as.pos, 12), SIDE.place = 1;
            if (hypotf(g->pos[0] - p[0], g->pos[1] - p[1]) > 110.f) { s_bot_drag.on = 0, SIDE.at_t = 0.f; return; }
            SIDE.at_t += dt, memcpy(s_bot_drag.at, g->pos, 12);
            BOT.stuck_t = 0.f;
            if (fmodf(SIDE.at_t, 1.5f) < dt) OSK_LOGI("side: a hand to %08x: the crosshair is on %08x (kind %d)", (unsigned)g->ref, (unsigned)IT.target.ref, (int)IT.target.type);
            if (CB.pc.weapon_drawn) { CB.pc.weapon_drawn = 0; return; }
            const f32 k = fmodf(SIDE.at_t, 1.5f); /* (pressed anew when the hand found nothing) */
            s_bot_drag.on = k > 0.3f, s_bot_drag.at[2] += 10.f * (f32)((int)(SIDE.at_t / 1.5f) % 4);
            if (!s_bot_drag.on) s_bot_drag.was = 0;
            if (s_grab.active && s_grab.ref_id == g->ref) SIDE.hit = 1, s_bot_drag.on = 2, memcpy(g->pos, at, 12), BOT.n = 0, BOT.plan_t = 0.f;
            return;
        }
        if (!s_grab.active) { SIDE.hit = 0, s_bot_drag.on = s_bot_drag.was = 0; return; } /* (it caught on something) */
        const f32 far = cosf(A.camera.pitch) * s_grab.hold_dist;
        now[0] = p[0] + sinf(A.camera.yaw) * far, now[1] = p[1] + cosf(A.camera.yaw) * far;
        if (hypotf(now[0] - at[0], now[1] - at[1]) < 40.f) side_done("dragged there");
        return;
    }
    if (g->how == OSK_SIDE_SLABS) {
        static u32 cur, n;
        static f32 floor_z, near_d, slow_t; /* (he comes no nearer to the first: something is in his way, round it) */
        f32 at[3], q[3];
        const f32 *p = A.player.pos;
        if (!SIDE.hit) cur = g->ref, n = 0, near_d = 1e9f, slow_t = 0.f, SIDE.hit = 1, SIDE.wait_t = 12.f, floor_z = g->pos[2], memcpy(g->pos, p, 12); /* (he waits where he is until the first is lit) */
        if ((SIDE.wait_t -= dt) <= 0.f || !osk_quest_ref_position(qs, cur, at, NULL, NULL)) { SIDE.ok = 0, feel_end(), side_done("no light"); return; }
        if (cur == g->item) at[2] = floor_z; /* (a trigger's middle is in the air) */
        if (p[2] < floor_z - 150.f) { SIDE.ok = 0, feel_end(), side_done("fell"); return; }
        const int lit = cur == g->item || !osk_quest_ref_disabled(qs, cur);
        if (hypotf(at[0] - p[0], at[1] - p[1]) < (cur == g->item ? 200.f : 100.f)) {
            if (cur == g->item) { feel_end(), side_done("across"); return; }
            const u32 next = osk_side_brain->slab(qs, cur), to = next ? next : g->item;
            if ((!next || !osk_quest_ref_disabled(qs, next)) && osk_quest_ref_position(qs, to, q, NULL, NULL)) {
                cur = to, SIDE.wait_t = 8.f, memcpy(at, q, 12), at[2] = floor_z, feel_straight(at);
                OSK_LOGI("side: slab %u, %08x", (unsigned)++n, (unsigned)cur);
            }
        } else if (lit && !feel_on()) feel_straight(at);
        else if (lit && !n) {
            const f32 far = hypotf(at[0] - p[0], at[1] - p[1]);
            if (far < near_d - 20.f) near_d = far, slow_t = 0.f;
            else if ((slow_t += dt) > 0.4f) { feel_end(), near_d = 1e9f, slow_t = -1.f; if (!feel_start(at)) feel_straight(at); }
        }
        if (n || lit) memcpy(g->pos, at, 12), memcpy(BOT.t.pos, at, 12); /* (and on a slab he waits in its middle) */
        BOT.stuck_t = 0.f;
        return;
    }
    if (g->how == OSK_SIDE_SHOUT) {
        OskRecShou row;
        for (int i = 0; !SIDE.hit && i < 3 && ui_row("SHOU", g->item, &row, sizeof row) && row.words[i]; i++)
            if (osk_quest_word_state(qs, row.words[i]) == OSK_QWORD_LEARNED) { /* a word he has read and not unlocked: a soul (of a dragon met on the way) */
                if (!osk_app_dragon_souls()) osk_console_exec("player.modav dragonsouls 1");
                app_magic_unlock_shout(g->item);
            }
        f32 at[3] = {0.f, 0.f, 0.f}, d[3] = {0.f, 0.f, 0.f};
        const int aims = g->ref && g->how == OSK_SIDE_SHOUT;
        if (aims) { /* (he may fly: from where he is now, until the shout is out, up or down too) */
            if (!osk_quest_ref_position(qs, g->ref, at, NULL, NULL)) memcpy(at, g->pos, 12);
            for (int k = 0; k < 3; k++) d[k] = at[k] - A.player.pos[k];
            d[2] -= osk_player_eye_height(&A.player) - 60.f;
            if (!SIDE.hit || MQ.shout_hold > 0.f) MQ.shout_yaw = atan2f(d[0], d[1]), MQ.shout_pitch = atan2f(d[2], sqrtf(d[0] * d[0] + d[1] * d[1]) + 1.f);
        }
        const u32 foe = bot_foe();
        const int many = g->tries > 1; /* (somebody who moves: more than one try, each from near enough) */
        if (!SIDE.hit && (!foe || foe == g->ref || many) && (!many || d[0] * d[0] + d[1] * d[1] + d[2] * d[2] < 2200.f * 2200.f) && app_magic_equip_shout(g->item)) {
            SIDE.hit = 1, SIDE.wait_t = many ? 20.f : 5.f, MQ.shout_hold = 1.8f, MQ.shout_t = 12.f;
            if (!aims) MQ.shout_yaw = A.camera.yaw, MQ.shout_pitch = -0.3f; /* (whom he calls comes where he looks: on the ground) */
            OSK_LOGI("side: shouts %08x at (%.0f %.0f %.0f) from (%.0f %.0f %.0f)", (unsigned)g->item, (double)at[0], (double)at[1], (double)at[2], (double)A.player.pos[0], (double)A.player.pos[1], (double)A.player.pos[2]);
        } else if (SIDE.hit && g->item == 0xC4DE2u && SIDE.wait_t < 3.f && g->ref && osk_quest_ref_is_actor(qs, g->ref)) { /* (charmed for half a minute: bitten at once) */
            SIDE.wait_t -= dt, s_pc.wanted = 1;
            if (perk_choice_offer(g->ref, PC_PERSON) || SIDE.wait_t <= 0.f) side_done(SIDE.wait_t > 0.f ? "charmed and bitten" : "not charmed");
        } else if (SIDE.hit ? (SIDE.wait_t -= dt) <= 0.f : SIDE.t > (many ? 90.f : 10.f)) {
            if (SIDE.hit && many && --g->tries) SIDE.hit = 0;
            else side_done(SIDE.hit ? "done" : "does not know it");
        }
        return;
    }
    if (g->how == OSK_SIDE_CAST && osk_quest_ref_disabled(qs, g->ref)) { if (SIDE.hit || SIDE.t > g->secs) side_done(SIDE.hit ? "done, and gone" : "not there"); return; }
    if (g->how == OSK_SIDE_PRACTISE) { /* (what takes a player an evening: a new level is what some quests wait for) */
        static const char *const k_skill[] = {"Block", "OneHanded", "LightArmor", "HeavyArmor", "Marksman", "Destruction", "Alteration", "Restoration"};
        const OskPlayerSkills *ps = app_skills();
        if (!SIDE.hit) SIDE.hit = 1, SIDE.waited = ps ? (u32)ps->level : 0, SIDE.casts = 0;
        if (!ps || (u32)ps->level > SIDE.waited || SIDE.casts >= 160) { side_done(ps && (u32)ps->level > SIDE.waited ? "a new level" : "no new level"); return; }
        char cmd[64];
        snprintf(cmd, sizeof cmd, "player.advskill %s 400", k_skill[SIDE.casts++ % 8]);
        osk_console_exec(cmd);
        return;
    }
    if (g->how == OSK_SIDE_WAIT && SIDE.quest == 0x0201909Fu && osk_app_vampire_lord()) { /* ("Do so now and we will continue") */
        static f32 aloft;
        aloft = SIDE.t <= dt || osk_quest_global(qs, VLORD_LEVITATES) < 2.f ? 0.f : aloft + dt;
        if (aloft > 40.f) aloft = 0.f, BF.toggles = 1;
    }
    if (g->how == OSK_SIDE_WAIT) {
        if (bot_foe() && !g->more) { SIDE.wait_t = 1.f; if (SIDE.t > 120.f) side_done("a fight"); return; }
        if (g->secs > 0.f && g->ref && A.player.swimming) { /* (over the trap door that is to lift him: Folgunthur's shaft) */
            const f32 x = g->pos[0] - A.player.pos[0], y = g->pos[1] - A.player.pos[1];
            const f32 l = hypotf(x, y), up = g->pos[2] - 60.f - A.player.pos[2];
            if (l > 20.f || up > 20.f) QG.walk = 2, QG.walk_yaw = A.camera.yaw = atan2f(x, y), A.camera.pitch = fminf(atan2f(up, l), 1.4f);
        }
        if (g->secs > 0.f) { if (SIDE.t > g->secs) side_done("stood about"); return; }
        const u32 n = (u32)ceilf(g->hours);
        if ((SIDE.wait_t -= dt) > 0.f) return;
        SIDE.wait_t = 0.4f;
        if (SIDE.waited < n) osk_app_hour_passes(g->sleeping, SIDE.waited == 0, SIDE.waited + 1 == n), SIDE.waited++;
        else side_done(g->sleeping ? "slept" : "waited");
        return;
    }
    const u32 space = DR.interior ? DR.interior_cell : DR.cur_world;
    if (SIDE.t <= dt) s_door_gone = 0;
    if (g->how == OSK_SIDE_LEAVE && s_door_gone == g->ref) { side_done("through"); return; }
    if (g->how == OSK_SIDE_LEAVE && SIDE.space != space) {
        if (space != (g->cell ? g->cell : g->world)) { side_done("through"); return; }
        SIDE.space = space; /* (come to where the door is) */
    }
    if (g->ref && osk_quest_ref_is_actor(qs, g->ref)) {
        if (g->how == OSK_SIDE_KILL && osk_quest_ref_dead(qs, g->ref)) { side_done("dead"); return; }
        if (SIDE.t <= dt) s_bot_struck = 0;
        if (g->how == OSK_SIDE_KILL && g->item && s_bot_struck == g->ref) { /* (item: so many blows; a friend bears with a few) */
            s_bot_struck = 0;
            if (++SIDE.casts >= g->item) { side_done("struck"); return; }
        }
        if (g->how == OSK_SIDE_TALK && osk_quest_ref_dead(qs, g->ref)) { side_done("is dead"); return; }
        if (g->how == OSK_SIDE_LOOT) SIDE.kill = osk_quest_ref_dead(qs, g->ref) ? 0 : g->ref;
    }
    const int choice = g->how == OSK_SIDE_USE && g->item && !(g->item & 0x100u) && osk_quest_ref_is_actor(qs, g->ref); /* (his blood, once he is dead) */
    if (SIDE.t <= dt) s_pc.did = 0;
    if (choice) SIDE.kill = osk_quest_ref_dead(qs, g->ref) ? 0 : g->ref;
    if (g->how == OSK_SIDE_KILL) SIDE.kill = g->ref;
    if (g->how == OSK_SIDE_KILL) { /* (a ghost again, Ancano once the Eye is open: what comes next in the list first) */
        static f32 ghost_t;
        ghost_t = SIDE.t > dt && (osk_quest_actor_protection(qs, g->ref) & OSK_QACT_GHOST) ? ghost_t + dt : 0.f;
        if (ghost_t > 6.f && g->ref == 0x1E7D8u) { side_done("a ghost now"); return; }
        if (ghost_t > 3.f && g->ref != 0x1E7D8u) { /* (he has withdrawn, Haknir behind his crew: those who fight on meanwhile) */
            u32 near = 0;
            f32 nd = 4000.f;
            for (u32 i = 0; i < CB.cap_n; i++) {
                const OskCombatant *c = CB.cap_ref[i] ? osk_combatant_get(CB.cap_ref[i]) : NULL;
                const f32 cd = hypotf(CB.caps[i].feet[0] - A.player.pos[0], CB.caps[i].feet[1] - A.player.pos[1]);
                if (c && c->flags & OSK_CBT_F_HOSTILE && !(c->flags & OSK_CBT_F_DEAD) && cd < nd && !(osk_quest_actor_protection(qs, c->ref_id) & OSK_QACT_GHOST)) nd = cd, near = c->ref_id;
            }
            if (near) OSK_LOGI("side: %08x is a ghost for now: %08x first", (unsigned)g->ref, (unsigned)near), g->ref = near, SIDE.kill = near, ghost_t = 0.f, SIDE.t = dt;
        }
    }
    if (g->how == OSK_SIDE_TAKE && osk_quest_ref_container(qs, g->ref) == 0x14u) { side_done("has it"); return; }
    if (SIDE.talked) { side_done("talked"); return; }
    if (g->how == OSK_SIDE_TALK) { /* a word in passing and nothing to choose (Tullius over his map, a hundred times): that is all he has to say */
        static u32 of, began;
        static int was;
        const OskDialogueView *v = osk_dialogue_view();
        const int is = osk_dialogue_active() && v && v->speaker == g->ref;
        if (of != g->ref || SIDE.t <= dt) of = g->ref, began = 0, was = 0;
        began += is && !was, was = is;
        if (began >= 4 && !is) { side_done("talked"); return; }
    }
    if (g->how == OSK_SIDE_ARREST) {
        if (app_in_jail()) { side_done("in jail"); return; }
        if (SIDE.hit) { /* caught: he stands there and waits for the law (side_player.c's sp_choice: "I submit. Take me to jail.") */
            CB.pc.weapon_drawn = 0; /* (as R3 does it: he yields) */
            if ((SIDE.wait_t += dt) > 90.f) SIDE.ok = 0, side_done("nobody arrests him");
            return;
        }
    }
    if (g->how == OSK_SIDE_TRIGGER) { /* (one that goes once it was set off: he has been in it) */
        u32 in[16];
        for (u32 k = 0, n = osk_quest_triggers_at(qs, 0x14u, in, 16); k < n; k++) if (in[k] == g->ref) SIDE.hit = 1;
    }
    if (!side_targets(qs, &t, 1)) return;
    const f32 dx = t.pos[0] - A.player.pos[0], dy = t.pos[1] - A.player.pos[1], dz = t.pos[2] - A.player.pos[2], d = hypotf(dx, dy);
    const int here = t.in_player_space && !(t.door && (g->how != OSK_SIDE_LEAVE || t.door != g->ref)), at = here && d < (g->how == OSK_SIDE_SHOOT ? 500.f : g->how != OSK_SIDE_CAST ? 200.f : osk_quest_ref_is_actor(qs, g->ref) ? 800.f / (f32)(1 + SIDE.casts) : g->from > 0.f ? g->from : SIDE.casts ? 170.f : 450.f) && fabsf(dz) < (g->how == OSK_SIDE_CAST && !osk_quest_ref_is_actor(qs, g->ref) ? fmaxf(700.f, g->from) : 220.f);
    static u32 felt; /* outside, close by, and yet the way leads back in by a door: first up there with his own feet (the brazier over the lighthouse's hatch) */
    if (SIDE.t <= dt) felt = 0;
    if (g->ref && g->how != OSK_SIDE_LEAVE && felt != g->ref && !g->cell && !DR.interior && g->world == DR.cur_world && t.door && t.door != g->ref && A.player.grounded &&
        hypotf(g->pos[0] - A.player.pos[0], g->pos[1] - A.player.pos[1]) < 600.f && fabsf(g->pos[2] - A.player.pos[2]) < 900.f) {
        felt = g->ref;
        if (feel_start(g->pos)) return;
    }
    if (g->how == OSK_SIDE_VISIT && here && g->from > 0.f && d < g->from) {
        if (d < (f32)g->item) { feel_end(), side_done("there"); return; }
        if (!feel_on()) feel_straight(t.pos);
    }
    if (g->how == OSK_SIDE_VISIT && here && (SIDE.t > 3.f || t.alias_ref == g->ref) && d < (g->item ? (f32)g->item : 1200.f) && !(SIDE.place && fabsf(dz) > 150.f)) { /* (item: how near) */ side_done("there"); return; }
    if (choice) SIDE.hit = SIDE.used = s_pc.did == g->ref;
    else if (g->how != OSK_SIDE_CAST && (IT.target.ref == g->ref || DR.target_ref == g->ref || s_use.ref == g->ref) && at) SIDE.hit = 1;
    if (g->how == OSK_SIDE_BREAK && here && d < 900.f && s_bot_break.t <= 0.f) { /* any place of it within reach (a root's middle is in the rock) */
        const f32 eye[3] = {A.player.pos[0], A.player.pos[1], A.player.pos[2] + osk_player_eye_height(&A.player)};
        f32 best = 125.f;
        for (int k = 0; k < 24 * 5; k++) {
            const f32 y = (f32)(k % 24) * 0.2618f, p = (f32)(k / 24) * 0.35f - 0.9f, dir[3] = {sinf(y) * cosf(p), cosf(y) * cosf(p), sinf(p)};
            OskRayHit h;
            u32 base = 0;
            if (!osk_collision_raycast(A.col, eye, dir, best, &h) || hit_ref(&h, &base) != g->ref) continue;
            best = h.distance, s_bot_break.t = 15.f, s_bot_break.ref = g->ref, memcpy(s_bot_break.at, h.point, 12);
        }
        if (s_bot_break.t > 0.f) s_mq_nearer_t = 0.f, SIDE.casts++;
        else if (SIDE.casts) { side_done("struck"); return; }
        if (SIDE.casts > 3) { s_bot_break.t = 0.f; side_done("struck, and it still stands"); return; }
    }
    if (g->how == OSK_SIDE_BREAK && s_bot_break.t > 0.f) return;
    if (g->how == OSK_SIDE_TALK && SIDE.t > 90.f && mq_talked_out(g->ref) && !osk_dialogue_active()) { side_done("talked out"); return; } /* (a word in passing, over and over: Medresi before her gates) */
    SIDE.at_t = at ? SIDE.at_t + dt : 0.f;
    static f32 about_t; /* (he steps back from it again and again and never has it in his hand: the stone of the College's gate, MG01 30) */
    about_t = SIDE.t <= dt * 2.f ? 0.f : about_t + (here && d < 1500.f && !bot_foe() ? dt : 0.f);
    if (g->how == OSK_SIDE_USE && about_t > 240.f && !SIDE.hit && !SIDE.used) { side_done("not for his hand"); return; }
    if (g->how == OSK_SIDE_TAKE && about_t > 300.f) { side_done("not for his hand"); return; } /* (it lies on the floor below, right under him: TGRNT's loot in Windhelm) */
    if (side_thief(g) && here && d < 1500.f && !A.player.sneaking) A.player.sneaking = 1;
    if (SIDE.kill && osk_quest_actor_bleeding(qs, SIDE.kill) && osk_side_brain->spares(SIDE.kill)) { side_done("beaten: he leaves it at that"); return; }
    if (SIDE.kill) {
        OskActorState mark; /* (with the bow out the way leads to a spot he sees him from: near that spot is not near him, Fort Hraggstad's last bandit) */
        const int bowed = s_bot_bow.ref && osk_actors_get_loaded(SIDE.kill, &mark);
        const f32 kd = bowed ? hypotf(mark.pos[0] - A.player.pos[0], mark.pos[1] - A.player.pos[1]) : d, kz = bowed ? mark.pos[2] - A.player.pos[2] : dz;
        s_side_kill = here && kd < (s_side_kill ? 600.f : 280.f) && fabsf(kz) < 150.f ? SIDE.kill : 0; /* (his blows: bot_foe has them as a foe) */
        for (u32 k = 0; k < 8 && s_side_kill; k++) if (CB.auto_skip[k] == s_side_kill) CB.auto_skip[k] = 0;
        if (s_side_kill) { if (s_bot_bow.ref) bot_bow_stop(); }
        else if (!s_bot_bow.ref && here && d < 4000.f && !bot_foe() && (s_bot_lost || s_mq_nearer_t > 12.f) && fabsf(dz) > 100.f) bot_bow_start(SIDE.kill);
        if (s_bot_bow.ref && s_bot_bow.draw > 0.f) s_mq_nearer_t = 0.f;
        OskActorState foe;
        if (SIDE.t > (osk_actors_get_loaded(SIDE.kill, &foe) && !foe.dragon ? 300.f : 1200.f)) side_done("could not be killed"); /* (a dragon is in the air most of the time, and the way may be long) */
        return;
    }
    if (g->how == OSK_SIDE_USE && here && d < 900.f && osk_quest_dragon_mount(qs, g->ref)) { /* a tamed dragon: the first of it that he has before him will do */
        OskActorState as;
        const f32 eye[3] = {A.player.pos[0], A.player.pos[1], A.player.pos[2] + osk_player_eye_height(&A.player)};
        if (osk_actors_get_loaded(g->ref, &as)) {
            const f32 w[3] = {as.pos[0] - eye[0], as.pos[1] - eye[1], as.pos[2] + 90.f - eye[2]}, l = sqrtf(w[0] * w[0] + w[1] * w[1] + w[2] * w[2]) + 0.1f;
            if (talk_pick(eye, (f32[3]){w[0] / l, w[1] / l, w[2] / l}, NULL) == g->ref && person_activate(g->ref)) { mount_begin(g->ref), side_done("gets on"); return; }
        }
    }
    if (!at) {
        if (g->how == OSK_SIDE_TRIGGER && SIDE.hit && (SIDE.wait_t += dt) > 20.f) { side_done("has been in it"); return; } /* (fell out of it, or was driven off) */
        static f32 after_t; /* somebody who walks on as fast as he does: a player would run (the refugees on the roads) */
        static f32 after_at[2];
        after_t = here && g->how == OSK_SIDE_TALK && d > 600.f && !bot_foe() ? after_t + dt : 0.f;
        if (after_t <= dt) after_at[0] = t.pos[0], after_at[1] = t.pos[1];
        if (after_t > 25.f && hypotf(t.pos[0] - after_at[0], t.pos[1] - after_at[1]) < 200.f) after_t = 0.f; /* (he stands there, behind a door: Paratus in Mzulft) */
        if (after_t > 25.f) {
            after_t = 0.f;
            const f32 near_[3] = {t.pos[0] - 150.f * dx / d, t.pos[1] - 150.f * dy / d, t.pos[2] + 20.f};
            OSK_LOGI("side: NOTE: catches up with %08x, %.0f away", (unsigned)g->ref, (double)d);
            con_go(near_, A.player.heading, t.world, t.cell);
            return;
        }
        if (g->how == OSK_SIDE_TRIGGER && g->more && !SIDE.hit && here && SIDE.t > 60.f && !bot_foe()) { /* a wayside spot he finds no way to: he is taken there */
            f32 sp[3];
            const int spot = osk_quest_trigger_spot(qs, g->ref, A.player.pos, mq_stands, NULL, sp);
            if (feel_on()) return;
            if (spot && !SIDE.casts++ && feel_start(sp)) return;
            SIDE.hit = 1;
            if (spot) OSK_LOGW("side: BY HAND: taken to the spot %08x, %.0f away: no way there on foot", (unsigned)g->ref, (double)d), con_go(sp, A.player.heading, t.world, t.cell);
            return;
        }
        if (!here && !t.door && d < 600.f && SIDE.t < 1200.f) return; /* (he comes in by the door next to it this very moment) */
        /* (his patience counts from the last door: a body deep in Alftand is three doors and a quarter of an hour away) */
        static u32 was_space;
        static f32 room_t;
        static u32 doors; /* in and out of one door: what he is after lies in a cave's mouth, under the door that takes him in */
        doors = SIDE.t <= dt ? 0 : doors + (was_space != space);
        if (doors > 40) { doors = 0, side_done("in and out of a door: not reached"); return; }
        room_t = was_space == space && SIDE.t > dt ? room_t + dt : 0.f, was_space = space;
        const int walks = BOT.n && s_bot_walk_t < 20.f; /* (on his way, wherever it leads: round three rooms to a pedestal over his head, DA09) */
        const f32 stuck = t.door && d < 300.f ? 60.f : 45.f; /* (from 20 on he looks for a puzzle in the way: Ansilvund) */
        static f32 solves_t, solved_t; /* (at the room's levers and pillars, and a minute after: five minutes at most, Ansilvund) */
        if (SIDE.t <= dt) solves_t = solved_t = 0.f;
        solved_t = s_mq_puzzling ? 60.f : solved_t - dt;
        if (solved_t > 0.f && (solves_t += dt) < 300.f) return;
        if (SIDE.t > 3000.f || room_t > 1200.f || (SIDE.t > (walks ? 900.f : 420.f) && room_t > 60.f && s_mq_nearer_t > stuck) || (SIDE.t > 180.f && room_t > 60.f && s_mq_nearer_t > 60.f && !walks)) {
            OSK_LOGW("side: NOTE: did not get to %08x, %.0f away, %.0f up, here %d", (unsigned)g->ref, (double)d, (double)dz, here);
            side_done("not reached");
        }
        return;
    }
    s_mq_nearer_t = 0.f;
    const u32 cont = t.container;
    switch (g->how) {
    case OSK_SIDE_TALK:
        if (SIDE.place && SIDE.at_t < 300.f) { /* (until the other is close enough to talk to) */
            OskActorState as;
            OskActorPick pk;
            if (!osk_actors_get_loaded(g->ref, &as)) break;
            const f32 eye[3] = {A.player.pos[0], A.player.pos[1], A.player.pos[2] + osk_player_eye_height(&A.player)}, w[3] = {as.pos[0] - eye[0], as.pos[1] - eye[1], as.pos[2] + 90.f - eye[2]};
            const f32 l = sqrtf(w[0] * w[0] + w[1] * w[1] + w[2] * w[2]) + 0.1f, fwd[3] = {w[0] / l, w[1] / l, w[2] / l};
            if (l < 200.f && talk_pick(eye, fwd, &pk) == g->ref) person_talk(g->ref);
        } else if (SIDE.at_t > 20.f) {
            OskQuestAiDirective qd;
            OskActorState as;
            const int l = osk_actors_get_loaded(g->ref, &as);
            OSK_LOGW("side: NOTE: %08x does not talk: loaded %d dead %d combat %d scene %d walks %d", (unsigned)g->ref, l, l && as.dead, l && as.combat,
                     osk_quest_actor_in_scene(qs, g->ref), osk_quest_ai_directive(qs, g->ref, &qd) && qd.walking);
            side_done("no talk");
        } else if (SIDE.at_t > 3.f && osk_quest_is_talking_activator(qs, g->ref)) osk_dialogue_begin(g->ref);
        break;
    case OSK_SIDE_TRIGGER: {
        f32 sp[3];
        if (SIDE.hit) BOT.there = 0.f, BOT.out_t = 0.f; /* he stays in it for what it sets off */
        if (SIDE.at_t > 1.f && !SIDE.hit && !SIDE.used && !feel_on() && osk_quest_trigger_spot(qs, g->ref, A.player.pos, mq_stands, NULL, sp)) { SIDE.used = 1, feel_straight(sp); break; } /* (a narrow one: right onto it) */
        if (SIDE.at_t > 9.f && !SIDE.hit) {
            SIDE.hit = 1;
            if (osk_quest_trigger_spot(qs, g->ref, A.player.pos, mq_stands, NULL, sp)) OSK_LOGW("side: BY HAND: taken to the spot %08x, %.0f away: no way there on foot", (unsigned)g->ref, (double)d), con_go(sp, A.player.heading, t.world, t.cell);
        } else if (SIDE.hit && SIDE.at_t > (g->more ? 2.f : 8.f)) side_done("in it");
        break;
    }
    case OSK_SIDE_ROB:
        if (SIDE.at_t > 2.f) {
            SIDE.at_t = 0.f;
            const int r = side_pocket(g->ref, g->item);
            if (r || ++SIDE.casts > 5) side_done(r > 0 ? "has it" : r < 0 ? "was caught" : "it is not in there");
        }
        break;
    case OSK_SIDE_BUY:
        if (SIDE.at_t > 1.5f) SIDE.ok = side_buy(g->ref, g->item), side_done(SIDE.ok ? "has it" : "they have none");
        break;
    case OSK_SIDE_ARREST:
        if (SIDE.at_t > 1.f) {
            OskInventory *c = osk_loot_open(g->ref, osk_quest_ref_base(qs, g->ref), OSK_CONT_KIND_CORPSE);
            SIDE.at_t = 0.f;
            if (c && c->n && side_pocket(g->ref, c->s[SIDE.casts % c->n].form) < 0) SIDE.hit = 1, SIDE.wait_t = 0.f;
            else if (++SIDE.casts > 60) SIDE.ok = 0, side_done("never caught");
        }
        break;
    case OSK_SIDE_LOOT: /* (a body, a chest) */
        if (SIDE.at_t > 1.5f) side_done(side_loot(g->ref, g->item) ? "has it" : "it is not there");
        break;
    case OSK_SIDE_GIVE: {
        const u32 at_ref = osk_quest_ref_base(qs, g->item), base = at_ref ? at_ref : g->item; /* (a thing of the world, or a kind) */
        if (SIDE.at_t < 1.5f) break;
        const int actor = osk_quest_ref_is_actor(qs, g->ref);
        OskInventory *c = actor && !osk_quest_ref_dead(qs, g->ref) ? NULL : osk_loot_open(g->ref, osk_quest_ref_base(qs, g->ref), actor ? OSK_CONT_KIND_CORPSE : OSK_CONT_KIND_CONTAINER);
        const s32 i = osk_inv_find(osk_inv_player(), base);
        if (i < 0) { side_done("does not have it"); break; }
        if (osk_inv_stays(&osk_inv_player()->s[i], g->ref)) { /* (what the menu asks) */
            OSK_LOGW("side: THE MENU KEEPS IT: %08x into %08x: a quest's item", (unsigned)base, (unsigned)g->ref);
            SIDE.ok = 0, side_done("the menu would not let it go");
            break;
        }
        if (c) osk_inv_transfer(osk_inv_player(), (u32)i, 1, c, 0), osk_loot_touch(g->ref), osk_app_item_stored(base, 1, g->ref);
        else osk_inv_remove(osk_inv_player(), base, 1), osk_quest_item_given(qs, base, 1, g->ref); /* (into their pocket) */
        s_side_gave = g->ref;
        side_done("given");
        break;
    }
    case OSK_SIDE_CAST:
        if (!SIDE.hit) {
            const f32 at_[3] = {t.pos[0], t.pos[1], t.pos[2] + (osk_quest_ref_is_actor(qs, g->ref) ? 45.f : 10.f)};
            if (SIDE.at_t > (g->secs > 0.f ? 0.1f : 1.f) && bot_cast_start(g->item, at_)) SIDE.hit = 1, s_bot_spell.ref = g->ref, side_holds_on(g->item);
            else if (SIDE.at_t > 3.f) side_done("cannot cast it");
        } else if (s_bot_spell_on == g->ref && osk_quest_ref_is_actor(qs, g->ref)) side_done("done");
        else if (!bot_casting()) {
            if (s_bot_spell_on == g->ref || ++SIDE.casts > 4) side_done(SIDE.casts <= 4 ? "done" : "done, on something else");
            else SIDE.hit = 0, SIDE.at_t = 0.f; /* something was in between: from closer by */
        }
        else if (osk_quest_ref_is_actor(qs, g->ref)) memcpy(s_bot_spell.at, t.pos, 12), s_bot_spell.at[2] += 45.f; /* (he moves) */
        break;
    case OSK_SIDE_SHOOT:
        if (!SIDE.hit && SIDE.at_t > 1.f) {
            const OskCellRef *r = bot_drawn_ref(g->ref);
            if (!bot_bow_thing(g->ref, r && r->sphere[3] > 0.f ? r->sphere : t.pos)) side_done("no bow");
            else SIDE.hit = 1;
        } else if (SIDE.hit && (!s_bot_bow.ref || s_bot_bow.shots >= 2u)) side_done("shot at");
        break;
    case OSK_SIDE_BREAK:
        if (SIDE.at_t > 1.f && s_bot_break.t <= 0.f) {
            s_bot_break.t = 15.f, s_bot_break.ref = g->ref, memcpy(s_bot_break.at, t.pos, 12);
            if (SIDE.at_t > 25.f) side_done("struck");
        }
        break;
    case OSK_SIDE_ORDER: { /* "I need you to do something": the thing under the crosshair, and CROSS */
        static f32 on_it;
        on_it = ORD.now.ref == g->ref ? on_it + dt : 0.f;
        if (ORD.given) {
            if (!ORD.doing) side_done("as he was told");
        } else if (!ORD.ref && !ORD.asked) side_done("nobody waits for an order");
        else if (!ORD.ref) break;
        else if (on_it > 0.3f) on_it = 0.f, orders_give(&ORD.now); /* (what CROSS does now) */
        else if (SIDE.at_t > 12.f) {
            OSK_LOGW("side: BY HAND: %08x never under the crosshair (order; it is on %08x)", (unsigned)g->ref, (unsigned)ORD.now.ref);
            OrderAim o = {osk_quest_is_furniture(qs, g->ref) ? ORDER_SIT : osk_quest_ref_is_actor(qs, g->ref) ? ORDER_ATTACK : ORDER_USE, 0, g->ref, osk_quest_ref_base(qs, g->ref)};
            memcpy(o.pos, t.pos, sizeof o.pos);
            orders_give(&o);
            if (!ORD.doing) side_done("he will not");
        }
        break;
    }
    case OSK_SIDE_CRAFT: {
        u32 base = 0;
        if (osk_app_take_use_request(&base) && s_bench_ref == g->ref) side_done(osk_side_brain->craft(base, g->item) ? "made" : "could not make it");
        else if (SIDE.at_t > 12.f) {
            OSK_LOGW("side: BY HAND: the workbench %08x (%.0f away, %.0f up) never under the crosshair", (unsigned)g->ref, (double)d, (double)dz);
            s_bench_ref = g->ref;
            side_done(osk_side_brain->craft(osk_quest_ref_base(qs, g->ref), g->item) ? "made, used by hand" : "could not make it");
        }
        break;
    }
    case OSK_SIDE_TAKE:
        if (cont) { /* in a chest, on a body */
            if (osk_quest_ref_is_actor(qs, cont) && !osk_quest_ref_dead(qs, cont)) { SIDE.kill = cont; break; }
            if (SIDE.at_t > 1.5f) side_done(side_loot(cont, osk_quest_ref_base(qs, g->ref)) ? "has it" : "it is not in there");
            break;
        } /* fall through */
    case OSK_SIDE_USE:
    default:;  /* C before C23 wants a statement after a label, not a declaration (the VitaSDK's GCC 10) */
        if (g->how == OSK_SIDE_USE && s_pc.wanted && osk_quest_ref_is_actor(qs, g->ref) && osk_quest_ref_dead(qs, g->ref)) { /* what a perk does with a body, as he loots one */
            if (SIDE.at_t > 1.5f) side_done(perk_choice_offer(g->ref, PC_BODY) ? "done" : "no such choice");
            break;
        }
        if (g->how == OSK_SIDE_USE && (g->item & 0x100u) && osk_quest_ref_is_actor(qs, g->ref)) { /* (or with who is charmed, or lies asleep: a vampire feeds) */
            if (SIDE.at_t > 0.5f) side_done(perk_choice_offer(g->ref, PC_PERSON) ? "done" : "no such choice");
            break;
        }
        const u32 kind = osk_quest_ref_kind(qs, g->ref); /* (0: no script knows it, a gate that a lever moves) */
        if (SIDE.at_t > (kind ? 1.f : 20.f) && !SIDE.hit && !SIDE.used && !osk_quest_ref_is_actor(qs, g->ref) && (!kind || kind == OSK_FOURCC('A', 'C', 'T', 'I')) && osk_items_kind(osk_quest_ref_base(qs, g->ref)) == OSK_ITEM_NONE && !osk_quest_usable(qs, g->ref)) {
            /* a plate, a wire, a place that hears him walk in: no hand can use it, his feet do */
            SIDE.g.how = OSK_SIDE_TRIGGER, SIDE.at_t = 0.f;
            OSK_LOGI("side: %08x is not for the hand: walks onto it", (unsigned)g->ref);
            break;
        }
        if (!SIDE.hit && g->how == OSK_SIDE_TAKE && osk_quest_ref_disabled(qs, g->ref)) { side_done("it is not there (now)"); break; }
        if (!SIDE.hit && !SIDE.used && SIDE.at_t > 6.f && fmodf(SIDE.at_t, 5.f) < dt) side_round(g->ref, t.pos, (u32)(SIDE.at_t / 5.f) - 1u);
        if (SIDE.hit && g->how == OSK_SIDE_TAKE && SIDE.at_t > 6.f && SIDE.at_t < 40.f && osk_items_kind(osk_quest_ref_base(qs, g->ref)) != OSK_ITEM_NONE) SIDE.hit = 0; /* (seen, and not in his bag yet) */
        if (SIDE.hit && !SIDE.used && g->how == OSK_SIDE_USE && SIDE.at_t > 6.f && SIDE.at_t < 30.f && (kind == OSK_FOURCC('A', 'C', 'T', 'I') || osk_quest_usable(qs, g->ref))) SIDE.hit = 0; /* (under the crosshair, but his hand missed it) */
        if ((SIDE.hit || SIDE.used) && SIDE.at_t > 6.f) side_done("used");
        else if (SIDE.at_t > 60.f) { /* he looks all over it and never has it under the crosshair (from farther off: he finds a way closer first) */
            const u32 base = osk_quest_ref_base(qs, g->ref);
            OSK_LOGW("side: BY HAND: %08x (base %08x, %.0f away, %.0f up) never under the crosshair", (unsigned)g->ref, (unsigned)base, (double)d, (double)dz);
            { /* what is in the way, and what the crosshair would be on */
                const OskCellRef *drawn = bot_drawn_ref(g->ref);
                const f32 *m = drawn ? drawn->sphere : t.pos, to[3] = {m[0] - s_aim_eye[0], m[1] - s_aim_eye[1], m[2] - s_aim_eye[2]};
                OskRayHit h;
                const int hit = osk_collision_raycast(A.col, s_aim_eye, to, 1000.f, &h);
                OSK_LOGI("side: kind %08x at %.1f hit %d used %d; from (%.0f %.0f %.0f) to its middle (%.0f %.0f %.0f), %.0f away: the ray meets %08x at %.0f; drawn %d usable %d disabled %d item %08x use %08x door %08x", (unsigned)osk_quest_ref_kind(qs, g->ref), (double)SIDE.at_t, SIDE.hit, SIDE.used, (double)s_aim_eye[0], (double)s_aim_eye[1], (double)s_aim_eye[2],
                         (double)m[0], (double)m[1], (double)m[2], (double)sqrtf(to[0] * to[0] + to[1] * to[1] + to[2] * to[2]), hit ? (unsigned)hit_ref(&h, NULL) : 0u, hit ? (double)h.distance : -1.0,
                         drawn != NULL, osk_quest_usable(qs, g->ref), osk_quest_ref_disabled(qs, g->ref), (unsigned)IT.target.ref, (unsigned)s_use.ref, (unsigned)DR.target_ref);
            }
            const int free_ = osk_quest_activate(qs, g->ref, 0x14u);
            if (free_ && g->how == OSK_SIDE_TAKE && osk_items_kind(base) != OSK_ITEM_NONE) {
                osk_inv_add(osk_inv_player(), base, 1, 0);
                osk_quest_item_taken(qs, g->ref, base, 1, 0, 4);
                osk_witems_set_taken(g->ref, 1);
            }
            side_done("used by hand");
        }
    }
}
/* A box with buttons (Verulus' body: "Leave." "Eat."): the first that is not a no, and the next one when it comes up again. */
static struct { u32 stack; int button; u8 due; } s_bot_box[4];
static int bot_answers(u32 form, u32 stack, const char *const *label, u32 n) {
    static struct { u32 form, times; } seen[32];
    static u32 nseen;
    static const char *const no[] = {"Leave", "No", "Cancel", "Exit", "Not now", "Do nothing", "Don't", "Never mind", "Nevermind", "Back", "Keep"};
    if (!s_bot || !side_on() || n < 2) return 0;
    u32 k = 0, way[10], m = 0;
    while (k < nseen && seen[k].form != form) k++;
    if (k == OSK_ARRAY_COUNT(seen)) return 0;
    if (k == nseen) seen[nseen++].form = form;
    for (int pass = 0; pass < 2; pass++)
        for (u32 i = 0; i < n && i < 10; i++) {
            int is = 0;
            for (u32 j = 0; j < OSK_ARRAY_COUNT(no); j++) {
                const size_t l = strlen(no[j]);
                is |= !strncasecmp(label[i], no[j], l) && !((label[i][l] | 32) >= 'a' && (label[i][l] | 32) <= 'z');
            }
            if (is == pass) way[m++] = i;
        }
    static const struct { u32 ref; const char *book; } shelf[] = {{0x0403A355u, "Prying"}, {0x0403A356u, "Boneless"}, {0x0403A357u, "Delving"}, {0x0403A358u, "Gnashing"}}; /* (Apocrypha's pedestals: the picture on each says which) */
    for (u32 j = 0; j < OSK_ARRAY_COUNT(shelf); j++)
        for (u32 i = 0; i < n && i < 10 && SIDE.have && SIDE.g.ref == shelf[j].ref; i++) if (strstr(label[i], shelf[j].book)) way[0] = i, m = 1;
    for (u32 i = 0; i < OSK_ARRAY_COUNT(s_bot_box); i++) {
        if (s_bot_box[i].due) continue;
        s_bot_box[i].stack = stack, s_bot_box[i].button = (int)way[seen[k].times++ % m], s_bot_box[i].due = 1;
        OSK_LOGI("side: box %08x: \"%s\"", (unsigned)form, label[s_bot_box[i].button]);
        return 1;
    }
    return 0;
}
/* The gift menu (a potion for Valdr): the first thing it lists, and closed again. The game stands still behind it. */
static void side_gift(OskQuestSys *qs) {
    if (!s_gift.stack || !osk_ui_active() || !side_on()) return;
    const OskInventory *p = osk_inv_player();
    u32 i = 0;
    while (i < p->n && !ui_gift_takes(&p->s[i])) i++;
    const u32 item = i < p->n ? osk_item_base(p->s[i].form) : 0;
    const s32 n = item ? ui_inv_give_gift(i, 1) : 0;
    OSK_LOGI("side: gives %08x x%d in the gift menu to %08x%s", (unsigned)item, (int)n, (unsigned)ui_inv_gift()->target_ref, n ? "" : " (nothing that is wanted)");
    osk_ui_open(OSK_UI_NONE);
    osk_app_pause(0);
    (void)qs;
}
/* every frame of the run, before the walking */
/* Put in jail by the way (a jug broken for Brynjolf, seen by a guard): he sleeps the sentence off in the cell's bed, unless
 * the quest is about getting out. */
static int side_serves(OskQuestSys *qs, f32 dt) {
    static const char *const out[] = {"JailQuest", "DialogueCidhnaMine", "TG00ArrestMonitor", "FreeformCidhnaMineA", "MS01", "MS02"};
    static f32 t;
    if (!app_in_jail() || !s_jail.there || s_jail.escaping || DR.phase != OSK_APP_TRANSITION_NONE || osk_dialogue_active()) return t = 0.f, 0;
    const char *e = osk_quest_edid(qs, side_quest());
    if (side_quest() != 0x18B4Bu || osk_quest_stage_done(qs, 0x210CDu, 10)) /* (MS01 ends in jail, by the guards' trap; before that he is there by the way) */
        for (u32 i = 0; e && i < OSK_ARRAY_COUNT(out); i++) if (!strcmp(e, out[i])) return 0;
    if (SIDE.have && SIDE.g.how == OSK_SIDE_ARREST) return 0;
    if (side_quest() == 0x25231u && osk_quest_get_stage(qs, 0x25231u) < 20) return 0; /* (he came for a prisoner: Farkas' job in Cidhna Mine) */
    if ((t += dt) < 2.f) return 1;
    t = 0.f;
    OSK_LOGI("side: in jail: serves the sentence in the cell's bed");
    app_jail_serve();
    return 1;
}
static void side_frame(OskQuestSys *qs, f32 dt) {
    if (side_serves(qs, dt)) return;
    for (u32 i = 0; i < OSK_ARRAY_COUNT(s_bot_box); i++) if (s_bot_box[i].due) s_bot_box[i].due = 0, osk_quest_message_done(qs, s_bot_box[i].stack, s_bot_box[i].button);
    s_side_used_t += dt;
    side_arm();
    static f32 up_t; /* a level he has earned he takes, as in the skills menu: the Daedra call on that (the LEVL event) */
    if ((up_t += dt) > 2.f) up_t = 0.f, osk_app_level_up(OSK_AV_HEALTH);
    const u32 q = osk_side_brain->quest(qs, k_mq, k_mq_n);
    const s32 st = q ? osk_quest_get_stage(qs, q) + (osk_quest_is_running(qs, q) ? 100000 : 0) : -1;
    if (q != SIDE.quest || st != SIDE.sig) {
        if (q != SIDE.quest) OSK_LOGI("side: on %s (stage %d, running %d)", osk_quest_edid(qs, q), osk_quest_get_stage(qs, q), osk_quest_is_running(qs, q));
        if (SIDE.have && SIDE.g.how != OSK_SIDE_WAIT) side_done("the quest moved on"), SIDE.more = 0;
        SIDE.quest = q, SIDE.sig = st, SIDE.idle_t = SIDE.busy_t = 0.f;
        MQ.since = 0.f, SIDE.nseen = 0;
    }
    static u32 prog;
    static f32 prog_t;
    if ((prog_t += dt) > 1.f) { /* a stage behind the one it is at, another objective: a step on (Forbidden Legend, three barrows at one stage) */
        const u32 now = q ? osk_side_brain->progress(qs, q) : 0;
        if (now != prog) prog = now, MQ.since = 0.f, SIDE.nseen = 0;
        prog_t = 0.f;
    }
    { /* a room of the dungeon he had not come to yet is a step on too (Mzulft's three take him half an hour) */
        const u32 here = DR.interior ? DR.interior_cell : DR.cur_world;
        u32 i = 0;
        while (i < SIDE.nseen && SIDE.seen[i] != here) i++;
        if (i == SIDE.nseen && i < OSK_ARRAY_COUNT(SIDE.seen)) SIDE.seen[SIDE.nseen++] = here, MQ.since = 0.f;
    }
    { /* round and round somebody who stands and waits for something else (Tolfdir before the grate, MG02 60: a lever) */
        static f32 hold[3];
        if (BOT.have && !BOT.t.door && hypotf(BOT.t.pos[0] - A.player.pos[0], BOT.t.pos[1] - A.player.pos[1]) < 700.f && hypotf(BOT.t.pos[0] - hold[0], BOT.t.pos[1] - hold[1]) < 150.f) SIDE.hold_t += dt;
        else if (BOT.have) SIDE.hold_t = 0.f, memcpy(hold, BOT.t.pos, 12);
        /* to and fro between two things that stand still (the Oculory's crystal and its buttons, MG06 50) */
        static u32 turn_ref[2];
        if (BOT.have && !BOT.t.door && BOT.t.in_player_space && BOT.t.alias_ref != turn_ref[0]) {
            SIDE.turns = BOT.t.alias_ref == turn_ref[1] && !osk_quest_ref_is_actor(qs, BOT.t.alias_ref) ? SIDE.turns + 1 : 0;
            turn_ref[1] = turn_ref[0], turn_ref[0] = BOT.t.alias_ref;
        }
        if (SIDE.turns >= 4) SIDE.hold_t = 60.f;
    }
    if (!q || osk_dialogue_active() || DR.phase != OSK_APP_TRANSITION_NONE) return;
    if (QG.ai_driven || QG.riding || (QG.controls & OSK_QCTL_MOVEMENT)) return;
    if ((SIDE.look_t -= dt) <= 0.f) {
        { static int dbg = -1; if (dbg < 0) dbg = getenv("OSK_SIDE_DEBUG") != NULL; /* why he does not think yet (logs) */
          if (dbg) OSK_LOGI("side: busy %d %.0f idle %.1f hold %.0f foe %08x have %d nearer %.0f", SIDE.busy, (double)SIDE.busy_t, (double)SIDE.idle_t, (double)SIDE.hold_t, (unsigned)bot_foe(), BOT.have, (double)s_mq_nearer_t); }
        const int b = osk_side_brain->busy(qs, q);
        if (b != SIDE.busy && ((b | SIDE.busy) & 1)) { /* a scene goes on; walking off and standing does not count, nor one that plays over and over (the prayers of Dibella's priestesses, T01) */
            static s32 been[16], sig, quest;
            static u32 nbeen;
            if (sig != SIDE.sig || quest != (s32)q) sig = SIDE.sig, quest = (s32)q, nbeen = 0;
            u32 k = 0;
            while (k < nbeen && k < 16 && been[k] != b) k++;
            if (k == nbeen || k == 16) been[nbeen++ % 16] = b, SIDE.busy_t = 0.f;
        }
        SIDE.busy = b;
        SIDE.look_t = 0.5f;
    }
    SIDE.busy_t += dt;
    static u32 in_cell;
    static OskSideGoal first;
    const u32 now_in = DR.interior ? DR.interior_cell : 0;
    if (now_in != in_cell && (in_cell = now_in) && osk_side_brain->first(qs, now_in, &first)) {
        SIDE.g = first;
        OSK_LOGI("side: first the lever %08x here", (unsigned)SIDE.g.ref);
        side_begin();
    }
    if (SIDE.have) { side_act(qs, dt); return; }
    s_pc.wanted = 0;
    static f32 way_t; /* (in a fight as well: from the Embassy he flees, and does not come back) */
    if ((way_t += dt) > 1.f && (way_t = 0.f, osk_side_brain->wayside(qs, DR.interior ? DR.interior_cell : 0, &SIDE.g))) {
        OSK_LOGI("side: %08x is close by: he takes it along", (unsigned)SIDE.g.ref);
        side_begin();
        return;
    }
    if (!SIDE.more && (bot_foe() || (SIDE.busy && SIDE.busy_t < 75.f))) { SIDE.idle_t = 0.f; return; }
    if (SIDE.more || osk_side_brain->overseas(qs, q)) goto next;
    if (SIDE.barred) BOT.have = 0, SIDE.idle_t += 3.f; /* (its marker lies behind a door he cannot open) */
    const f32 d = BOT.have ? hypotf(BOT.t.pos[0] - A.player.pos[0], BOT.t.pos[1] - A.player.pos[1]) : 0.f;
    const int at = BOT.have && !BOT.t.door && d < 220.f && fabsf(BOT.t.pos[2] - A.player.pos[2]) < 200.f;
    if (at && BOT.t.container && SIDE.idle_t > 1.5f && SIDE.idle_t - dt <= 1.5f && (!osk_quest_ref_is_actor(qs, BOT.t.container) || osk_quest_ref_dead(qs, BOT.t.container)))
        side_loot(BOT.t.container, 0); /* the marker is on a chest or a body: what the quest wants is in it */
    OskQuestTarget any[2];
    const int none = !osk_side_brain->targets(qs, q, any, 2);
    static u32 round_c, round_q; /* round and round in one cell (Folgunthur: over the gap, down, and up again): something wants doing there */
    static f32 round_t, solve_t; /* (solve_t: at pillars and levers in this cell, five minutes at most) */
    const u32 cell = DR.interior ? DR.interior_cell : 0;
    if (cell != round_c || (u32)SIDE.sig != round_q || !cell) round_c = cell, round_q = (u32)SIDE.sig, round_t = solve_t = 0.f;
    if (s_mq_puzzling && BOT.have && !SIDE.barred && (solve_t += dt) < 300.f) { round_t = SIDE.idle_t = 0.f; return; } /* first the room's puzzle (MG02 60: he left it to chat) */
    static f32 spot[2], spot_t; /* (two minutes about one spot are no way on, whatever he felt out there: under Mercer's ramp, TG07 42) */
    if (hypotf(spot[0] - A.player.pos[0], spot[1] - A.player.pos[1]) > 800.f) spot[0] = A.player.pos[0], spot[1] = A.player.pos[1], spot_t = 0.f;
    spot_t += dt;
    if (BOT.have && !at && s_mq_nearer_t < 60.f && SIDE.hold_t < 45.f && spot_t < 120.f && !SIDE.barred && (round_t += dt) < 200.f) { SIDE.idle_t = 0.f; return; } /* on the way */
    if (!none && !BOT.have && MQ.since < 40.f && !SIDE.barred) return;                          /* elsewhere: mq_frame takes him there */
    if ((SIDE.idle_t += dt) < (at ? 9.f : 5.f)) return;
next:
    round_t = spot_t = 0.f;
    SIDE.idle_t = SIDE.hold_t = 0.f, SIDE.more = SIDE.turns = 0;
    osk_side_brain->next(qs, q, A.player.pos, DR.interior ? 0 : DR.cur_world, DR.interior ? DR.interior_cell : 0, &SIDE.g);
    if (SIDE.g.how == OSK_SIDE_DID) return;
    if (SIDE.g.how == OSK_SIDE_NOTHING) { SIDE.over = 1; return; }
    if (SIDE.g.how == OSK_SIDE_TALK) { /* before he asks round: to who waits for him */
        f32 at_him[3], within = 0.f;
        u32 gw = 0, gc = 0;
        const u32 who = greeter_waits(qs, at_him, &gw, &gc, &within);
        const OskSideGoal talk = SIDE.g;
        if (who && who != talk.ref && gw == (DR.interior ? 0 : DR.cur_world) && gc == cell && side_meet(who, within, at_him, gw, gc)) return;
        SIDE.g = talk;
    }
    side_begin();
    OSK_LOGI("side: %s %d: next: how %u %08x %s (item %08x, %.1f h) at (%.0f %.0f %.0f) world %08x cell %08x", osk_quest_edid(qs, q), osk_quest_get_stage(qs, q),
             (unsigned)SIDE.g.how, (unsigned)SIDE.g.ref, SIDE.g.ref ? osk_quest_ref_name(qs, SIDE.g.ref) : "", (unsigned)SIDE.g.item, (double)SIDE.g.hours,
             (double)SIDE.g.pos[0], (double)SIDE.g.pos[1], (double)SIDE.g.pos[2], (unsigned)SIDE.g.world, (unsigned)SIDE.g.cell);
}

/* A dragon on the wing comes to him: walking under it led him into the barrow's door and out again, for good. */
static int side_waits_dragon(void) {
    OskActorState as;
    return SIDE.kill && !DR.interior && osk_actors_get_loaded(SIDE.kill, &as) && as.dragon && !as.dead && as.pos[2] - A.player.pos[2] > 200.f &&
           hypotf(as.pos[0] - A.player.pos[0], as.pos[1] - A.player.pos[1]) < 4000.f && !bot_foe();
}
