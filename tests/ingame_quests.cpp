// Scenario 4: the quest lines. The opening as a new game plays it (MQ101: the cart ride, the block and the dragon with
// nobody at the pad, then from one of its own trigger volumes to the next, through the keep and out of the cave), and
// then quests of every line, taken through the stages their scenes and dialogue would set: they run, their fragments show
// and complete the objectives Skyrim.esm's own scripts name, the names in them are filled in, and nothing runs out.
#include "ingame_harness.h"

#include <algorithm>

static const u32 MQ101 = 0x3372B, DRAGON_ATTACK = 0xD0593, MQ102 = 0x4E50D, KEEP = 0x5DE24;
static s32 stage(u32 q) { return osk_quest_get_stage(ig_qs(), q); }
static void boxes() {
    for (int i = 0; i < 4 && osk_ui_box_active(); i++) ig_box_answer(0), ig_idle(5);
}
static std::string objective() {
    char o[200] = "";
    osk_quest_active_objective(ig_qs(), o, sizeof o, nullptr);
    return o;
}
static void ready() { // whatever a stage has done to the player (moved, shown a box) is over
    boxes();
    ig_until(6000, [] { return ig_frame()->transition == OSK_APP_TRANSITION_NONE; });
    boxes();
}

// ---------------------------------------------------------------- MQ101
static void opening() {
    const u32 done = ig_frame()->transitions_done;
    osk_app_new_game(1);
    IG_CHECK(ig_settle(done), "a new game loads its first place");
    IG_CHECK(osk_quest_is_running(ig_qs(), MQ101), "MQ101 \"Unbound\" runs (stage %d)", (int)stage(MQ101));
    const IgV3 start = ig_player();
    IgV3 at = start;
    const int menus = ig_race_menus();
    f32 ridden = 0.f, jump = 0.f, closest = 1e9f;
    double slowest = 0;
    s32 last = -1;
    u32 pair[2] = {0, 0};
    size_t most = 0;
    int i = 0, close_frames = 0, seen = 0;
    f32 longest = 0.f, since = 0.f;
    for (; i < 20000 && stage(MQ101) < 160; i++) { // (about 500 s)
        const u64 t0 = osk_time_us();
        ig_step(OskInput{});
        if (ig_frame()->transition == OSK_APP_TRANSITION_NONE) slowest = std::fmax(slowest, (double)(osk_time_us() - t0) / 1000.);
        const IgV3 p = ig_player();
        if (stage(MQ101) < 70) ridden += ig_dist(p, at), jump = std::fmax(jump, ig_dist(p, at));
        at = p;
        boxes();
        since += IG_DT;
        longest = std::fmax(longest, since);
        if (stage(MQ101) != last) {
            last = stage(MQ101), since = 0.f;
            ig_note("%4.0f s: stage %d at %.0f %.0f, %zu people, \"%s\"", (double)i * IG_DT, (int)last, (double)p.x, (double)p.y, ig_actors().size(), objective().c_str());
        }
        if (i % 30) continue;
        std::vector<OskActorState> v = ig_actors(); // nobody stands in anybody
        most = std::max(most, v.size());
        // (who rides has the cart's own origin: the clips seat them)
        v.erase(std::remove_if(v.begin(), v.end(), [](const OskActorState &r) { f32 rp[3], rr[3]; u32 cart = 0; return osk_quest_rider_vehicle(ig_qs(), r.ref_id, rp, rr, &cart) != 0; }), v.end());
        seen++;
        bool close = false;
        for (size_t a = 0; a < v.size(); a++)
            for (size_t b = a + 1; b < v.size(); b++) {
                if (v[a].dead || v[b].dead) continue;
                const f32 d = std::hypot(v[a].pos[0] - v[b].pos[0], v[a].pos[1] - v[b].pos[1]);
                if (std::fabs(v[a].pos[2] - v[b].pos[2]) > 60.f) continue;
                close = close || d < 14.f;
                if (d < closest) closest = d, pair[0] = v[a].ref_id, pair[1] = v[b].ref_id;
            }
        close_frames += close;
    }
    IG_CHECK(ridden > 20000.f && ig_dist(start, {14700.f, -81500.f, 8300.f}) > 10000.f, "the cart carries the player into Helgen (%.0f units)", (double)ridden);
    IG_CHECK(jump < 400.f, "without a leap (the longest step %.0f units)", (double)jump);
    IG_CHECK(most >= 20, "Helgen is full of people (%zu)", most);
    IG_CHECK(close_frames * 10 <= seen, "they stand apart (in %d of %d looks two were within 14 units; closest %.0f: %08X, %08X)", close_frames, seen, (double)closest, pair[0], pair[1]);
    IG_CHECK(ig_race_menus() == menus + 1, "the race menu is asked for once (%d)", ig_race_menus() - menus);
    IG_CHECK(stage(MQ101) >= 160, "the scenes go on by themselves, through the block and the dragon's attack (stage %d after %.0f s, at most %.0f s in one stage)", (int)stage(MQ101), (double)i * IG_DT, (double)longest);
    ig_until(300, [] { return !objective().empty(); }); // (it comes a moment after the stage)
    IG_CHECK(objective() == "Make your way to the Keep", "the first objective (\"%s\")", objective().c_str());
    ig_note("the slowest frame of the opening: %.0f ms", slowest);
    ig_budget("the opening");

    // now the player would run. Put from trigger volume to trigger volume, after whom the quest sends him
    s32 was = -1;
    u32 done_places = ig_frame()->transitions_done;
    bool in_keep = false;
    int stood = 0;
    for (int k = 0; k < 60 && stage(MQ101) < 500; k++) {
        ready();
        if (ig_frame()->transitions_done != done_places) done_places = ig_frame()->transitions_done;
        in_keep = in_keep || ig_frame()->location_form == KEEP;
        OskQuestTarget t[8];
        const u32 n = osk_quest_active_targets(ig_qs(), t, 8);
        const u32 quests[2] = {MQ101, DRAGON_ATTACK};
        f32 to[3] = {0, 0, 0};
        const u32 here = ig_frame()->location_form, w = ig_frame()->interior ? 0 : here, c = ig_frame()->interior ? here : 0;
        u32 wq = 0, ws = 0;
        u32 trig = osk_quest_scene_waiting_stage(ig_qs(), 0, &wq, &ws) ? osk_quest_stage_trigger(ig_qs(), wq, ws, w, c, ig_frame()->player_pos, 5000.f, to) : 0;
        if (!trig) trig = osk_quest_pending_stage_trigger(ig_qs(), quests, 2, w, c, ig_frame()->player_pos, 6000.f, to);
        const bool still = stage(MQ101) == was;
        stood = still ? stood + 1 : 0;
        if (stood > 5 && was > 250) break; // (what is left waits for things only a player does: equipment, the fights)
        if (trig && (still || !n)) ig_stand({to[0], to[1], to[2]}, 0.f);
        else if (n && still) ig_stand({t[0].pos[0], t[0].pos[1], t[0].pos[2] + 10.f}, 0.f);
        if (!still) ig_note("stage %d at %.0f %.0f (%08X): \"%s\"", (int)stage(MQ101), (double)ig_player().x, (double)ig_player().y, (unsigned)here, objective().c_str());
        was = stage(MQ101);
        if (was == 250) { // in the keep Hadvar waits for the player to come within 100 units and have the bindings cut, as long as that takes
            const u32 hadvar = 0x2BFA2u;
            OskActorState l;
            for (int side = 0; side < 8 && stage(MQ101) == 250 && osk_actors_get_loaded(hadvar, &l); side++) {
                const f32 h = l.heading + (f32)side * (f32)M_PI / 4.f;
                ig_stand({l.pos[0] + 60.f * std::sin(h), l.pos[1] + 60.f * std::cos(h), l.pos[2] + 4.f}, h + (f32)M_PI);
                ig_until(30 * 12, [] { return stage(MQ101) > 250; });
                osk_actors_get_loaded(hadvar, &l);
                ig_note("by Hadvar, %.0f away: stage %d", (double)ig_dist(ig_player(), {l.pos[0], l.pos[1], l.pos[2]}), (int)stage(MQ101));
            }
        }
        ig_idle(300);
    }
    in_keep = in_keep || ig_frame()->location_form == KEEP;
    IG_CHECK(in_keep, "into Helgen Keep (%08X)", (unsigned)ig_frame()->location_form);
    IG_CHECK(osk_quest_player_controls(ig_qs()) == 0, "every control is the player's by then (disabled: %X)", (unsigned)osk_quest_player_controls(ig_qs()));
    ig_budget("Helgen");
    // the way out of the cave
    u32 way_out = 0, leads_to = 0, cell = 0;
    const u32 tdone = ig_frame()->transitions_done;
    bool out = false;
    if (ig_frame()->location_form == KEEP) {
        f32 at_door[3], to[3];
        const f32 cave[3] = {-6032.f, -9589.f, -1830.f}; // (where the quest's last marker in it stands)
        way_out = osk_quest_door_near(ig_qs(), 0, KEEP, cave, 20000.f, at_door);
        // a cave's mouth: one walks into it, from the side its own travellers come out on (behind it he would be let out past
        // the quest's last trigger)
        f32 front[3] = {at_door[0], at_door[1] + 600.f, at_door[2]};
        if (way_out) osk_quest_door_front(ig_qs(), way_out, front);
        const f32 in = std::atan2(at_door[0] - front[0], at_door[1] - front[1]);
        for (int k = 0; way_out && k < 8 && !out; k++) {
            const f32 h = in + (f32)k * (f32)M_PI / 4.f;
            const IgV3 from = {at_door[0] - std::sin(h) * 700.f, at_door[1] - std::cos(h) * 700.f, at_door[2] + 60.f};
            ig_stand(from, h);
            ig_idle(20);
            if (std::fabs(ig_player().z - at_door[2]) > 400.f) continue;
            osk_quest_door_dest(ig_qs(), way_out, to, &leads_to, &cell);
            const u32 before = tdone;
            for (int i = 0; i < 20 && !out; i++) {
                ig_walk_to({at_door[0], at_door[1], at_door[2]}, 40.f, 12);
                out = ig_frame()->transition != OSK_APP_TRANSITION_NONE || ig_frame()->transitions_done > before;
            }
            out = out && ig_settle(before);
        }
    }
    ready();
    ig_idle(600);
    ready();
    IG_CHECK(out && !ig_frame()->interior, "the cave's door %08X leads out (%08X, %.0f %.0f)", way_out, (unsigned)ig_frame()->location_form, (double)ig_player().x, (double)ig_player().y);
    IG_CHECK(osk_quest_stage_done(ig_qs(), MQ101, 500), "and through the keep, which that ends (stage %d)", (int)stage(MQ101));
    IG_CHECK(osk_quest_is_running(ig_qs(), MQ102), "MQ102 \"Before the Storm\" takes over (stage %d)", (int)stage(MQ102));
    ig_note("MQ101 at %d (completed %d), MQ102 at %d (running %d): \"%s\"", (int)stage(MQ101), osk_quest_is_completed(ig_qs(), MQ101), (int)stage(MQ102), osk_quest_is_running(ig_qs(), MQ102), objective().c_str());
}

// ---------------------------------------------------------------- quest after quest
struct Step { s32 stage; s16 shown, closed; };  // after that stage: an objective that is up, one that is over (-1 none)
struct Quest { u32 form; const char *line, *name; std::vector<Step> steps; s32 end; }; // end: a stage that completes it, -1 not tried
static const std::vector<Quest> QUESTS = {
    {MQ102, "main", "Before the Storm", {{10, 10, -1}, {30, 30, 10}}, 160},
    {0xD0800, "main", "Bleak Falls Barrow", {{10, -1, -1}, {50, -1, -1}, {100, -1, -1}}, 190},
    {0x2610C, "main", "Dragon Rising", {{10, -1, -1}, {20, -1, -1}}, 160},
    {0x242BA, "main", "The Way of the Voice", {{10, -1, -1}, {20, -1, -1}, {30, -1, -1}}, 160},
    {0x39645, "side", "The Golden Claw", {{10, 10, -1}, {15, 15, -1}, {40, 30, 10}, {60, 40, 30}}, 110},
    {0x18B4B, "side", "The Forsworn Conspiracy", {{15, 10, -1}, {20, 20, 10}, {30, 30, -1}, {36, 22, 20}}, 100},
    {0x53511, "side", "Tending the Flames", {{10, -1, -1}}, 300},
    {0x1CF26, "side", "Missing in Action", {{10, 10, -1}, {20, 20, 10}, {30, 30, 20}, {50, 50, 30}, {60, 60, 50}}, 200},
    {0x28AD6, "daedric", "The Black Star", {{10, 10, -1}, {20, 20, 10}, {30, 30, 20}, {50, 40, 30}, {61, 60, -1}}, 100},
    {0x242AF, "daedric", "Waking Nightmare", {{20, 20, -1}, {25, 25, 20}, {28, 28, 25}, {30, 30, 28}, {50, 40, -1}, {60, 50, 40}}, 200},
    {0x2D512, "daedric", "Discerning the Transmundane", {{5, 5, -1}, {10, 10, 5}, {20, 20, 10}, {30, 30, 20}}, 100},
    {0x4A37B, "daedric", "The Whispering Door", {{10, 10, -1}, {20, 20, 10}, {25, 25, 20}, {30, 30, 25}, {40, 40, 30}, {50, 50, 40}}, 60},
    {0x4B2D9, "companions", "Take Up Arms", {{20, 20, -1}, {30, 30, 20}, {40, 40, 30}, {50, 50, 40}}, 100},
    {0x87E24, "favor", "FavorJarlsMakeFriends", {{10, 10, -1}, {20, 20, -1}, {30, 30, -1}, {40, 40, -1}}, -1},
    {0x74A83, "favor", "FreeformRiverwood01", {{10, 10, -1}, {20, 110, 20}}, -1},
    {0x266F1, "college", "MGR01", {{10, -1, -1}}, 200},
};
// (started by the story manager as the player comes into Falkreath)
static const std::vector<Quest> FAVORS = {
    {0x403B0, "favor", "Favor001", {{10, -1, -1}}, 20},
    {0x7172A, "favor", "Favor154", {{10, -1, -1}, {15, 15, 10}}, 20},
};
static const IgV3 HOME = {23260.f, -44476.f, -8.f};

static int s_globals; // objectives whose <Global=...> stands there as written
static void raw_names(const Quest &q) { // the same of an <Alias=...>
    OskQuestSys *qs = ig_qs();
    for (u32 o = 0; o <= 255; o++) {
        const int st = osk_quest_objective_state(qs, q.form, o);
        if (st < 0 || !(st & OSK_QOBJ_DISPLAYED)) continue;
        char t[256] = "";
        osk_quest_objective_text(qs, q.form, o, t, sizeof t);
        const bool number = std::strstr(t, "<Global=") != nullptr;
        if (number && !s_globals++)
            IG_GAP("text-globals", false, "numbers in quest texts: %s, objective %u, should read \"... (0/5)\". Seen: \"%s\". osk_quest_subst_text asks OskQuestWorldFns.edid_form for the global, which app.c (osk_quest_set_world, ~8987) never sets, so every <Global=...> is shown as written: 40 and more objectives, what a carriage or a housecarl's furniture costs, the tolls", q.name, o, t);
        if (q.form == 0x403B0)
            IG_GAP("text-form-names", !std::strstr(t, "QuestItem"), "a thing's name in a quest text: Favor001 \"Deliver Berit's Ashes to Runil\". Seen: \"%s\": alias_display (quest.c) asks OskQuestWorldFns.form_name for anything that is no NPC_ or LCTN, and for alias display names (ALDN); app.c (~8987) never sets it, so the alias's own id is shown", t);
        IG_CHECK(t[0] && (number || !std::strchr(t, '<')), "%s: objective %u reads \"%s\"", q.name, o, t);
    }
}
static void audit(const Quest &q, int *updates) {
    const IgV3 at = ig_player();
    OskQuestSys *qs = ig_qs();
    if (!osk_quest_is_running(qs, q.form)) {
        osk_quest_start(qs, q.form);
        ig_until(120, [&] { return osk_quest_is_running(qs, q.form); });
        ready();
    }
    OskQuestStats a{}, b{};
    osk_quest_sys_stats(qs, &a);
    std::string bad;
    char t[120];
    for (const Step &s : q.steps) {
        const s32 before = stage(q.form);
        osk_quest_set_stage(qs, q.form, (u32)s.stage);
        ig_idle(90);
        ready();
        auto state = [&](s16 o) { return osk_quest_objective_state(qs, q.form, (u32)o); };
        // (a fragment that waits for a line or a scene takes a while)
        ig_until(300, [&] { return (s.shown < 0 || (state(s.shown) > 0 && (state(s.shown) & OSK_QOBJ_DISPLAYED))) && (s.closed < 0 || (state(s.closed) > 0 && (state(s.closed) & OSK_QOBJ_COMPLETED))); });
        if (!osk_quest_stage_done(qs, q.form, (u32)s.stage)) std::snprintf(t, sizeof t, " stage %d not done (%d -> %d);", (int)s.stage, (int)before, (int)stage(q.form)), bad += t;
        if (s.shown >= 0 && !(state(s.shown) > 0 && (state(s.shown) & OSK_QOBJ_DISPLAYED))) std::snprintf(t, sizeof t, " stage %d: objective %d not shown (%d);", (int)s.stage, s.shown, state(s.shown)), bad += t;
        if (s.closed >= 0 && !(state(s.closed) > 0 && (state(s.closed) & OSK_QOBJ_COMPLETED))) std::snprintf(t, sizeof t, " stage %d: objective %d not completed (%d);", (int)s.stage, s.closed, state(s.closed)), bad += t;
    }
    osk_quest_sys_stats(qs, &b);
    *updates += (int)(b.objectives_shown + b.objectives_done - a.objectives_shown - a.objectives_done);
    IG_CHECK(bad.empty(), "%s, %s (%08X) goes through its stages: at %d, \"%s\"%s", q.line, q.name, q.form, (int)stage(q.form), objective().c_str(), bad.c_str());
    raw_names(q);
    if (q.end >= 0) {
        osk_quest_set_stage(qs, q.form, (u32)q.end);
        ig_until(300, [&] { return osk_quest_is_completed(qs, q.form) != 0; });
        ready();
        IG_CHECK(osk_quest_is_completed(qs, q.form), "%s is completed by stage %d", q.name, (int)q.end);
    }
    if (ig_frame()->location_form == IG_TAMRIEL && ig_dist(ig_player(), at) < 3000.f) ig_stand(at, 0.f);
    else { // (some put the player elsewhere)
        ig_note("%s has put the player in %08X", q.name, (unsigned)ig_frame()->location_form);
        ig_travel(IG_TAMRIEL, 0, at, 0.f);
    }
}

// The story manager: the player comes into a town from elsewhere, and what waits there for that begins
static int running(std::initializer_list<u32> quests, std::string *names) { // (or have run: a bounty ends itself where it has no business)
    int n = 0;
    for (u32 q : quests)
        if (osk_quest_is_running(ig_qs(), q) || osk_quest_stage_done(ig_qs(), q, 0)) n++, *names += std::string(n > 1 ? ", " : "") + osk_quest_edid(ig_qs(), q);
    return n;
}
static bool into(u32 location) { // where that location is in Tamriel
    for (s32 y = -60; y < 60; y++)
        for (s32 x = -60; x < 60; x++)
            if (osk_quest_exterior_location(ig_qs(), IG_TAMRIEL, x, y) == location) {
                const bool there = ig_travel(IG_TAMRIEL, 0, {(x + .5f) * 4096.f, (y + .5f) * 4096.f, -2e9f}, 0.f);
                ig_idle(300);
                ready();
                return there;
            }
    return false;
}
static void events(int *updates) {
    std::string on, bounties;
    osk_app_set_time(8.f);
    const bool falk = into(0x18A49);
    int n = running({0x403B0, 0x6FE37, 0xCA439, 0x7172A, 0xA34DE, 0x3F46A}, &on);
    IG_CHECK(falk && n >= 2, "coming into Falkreath starts its favors (%d of 6: %s)", n, on.c_str());
    int holds = running({0x95125, 0xBD77F, 0xBD78C, 0xCBA9A}, &bounties);
    int played = 0;
    for (const Quest &q : FAVORS)
        if (osk_quest_is_running(ig_qs(), q.form)) audit(q, updates), played++; // (one whose giver is not in town now waits)
    IG_CHECK(played >= 1, "favors that began can be played (%d)", played);
    IG_CHECK(ig_travel(0x1A26F, 0, {20800.f, -8064.f, -3573.f}, 0.f), "into Whiterun");
    ig_idle(300);
    ready();
    on.clear();
    n = running({0xA2C9E, 0xCA209, 0xCA210, 0xCA439, 0x7105B}, &on);
    IG_CHECK(n >= 2, "coming into Whiterun starts its favors (%d of 5: %s)", n, on.c_str());
    holds += running({0x95125, 0xBD77F, 0xBD78C, 0xCBA9A}, &bounties);
    IG_GAP("hold-bounties", holds >= 1, "coming into a town starts one of its hold's bounties (BQ01 to BQ04). Seen: none in Falkreath or Whiterun: BQ01's alias 4 (Hold) is the location of alias 3, the town's centre marker, taken up to its LocTypeHold (KNAM 00016771); fill_aliases_run (quest.c:834) asks the marker's own XLCN, which it does not have, throws the converter's answer away and never reads the keyword (since 3dbee71c). Then alias 8 (Jarl) wants GetIsEditorLocAlias(Hold), which quest_cond.c:1139 compares with ==: his own location (the keep) is one within the hold");
    // the Companions' work: a map marker in the place an alias names
    osk_quest_start(ig_qs(), 0x6E803);
    ig_idle(120);
    IG_GAP("editor-location", osk_quest_is_running(ig_qs(), 0x6E803), "C01 \"Proving Honor\" (0006E803) starts after C00. Seen: it never does: alias 4 (DungeonMarker, required) wants the map marker with GetIsEditorLocAlias(3) = Dustman's Cairn (00019173); its marker 000F5B8D is in exterior cell -5 4, whose XLCN says so (osk_quest_exterior_location gives %08X), but editor_location (quest_cond.c:142) and osk_q_ref_location (quest.c:596) know a reference's own XLCN only, which 362 of the 397 map markers do not have", (unsigned)osk_quest_exterior_location(ig_qs(), IG_TAMRIEL, -5, 4));
    on.clear();
    const u32 began = osk_quest_story_send(ig_qs(), OSK_FOURCC('S', 'C', 'P', 'T'), 0, 0, 0, 0, 0x1CF17, 0, 0);
    ig_idle(200);
    ready();
    n = running({0x1CEEE, 0x25185, 0xE3145}, &on);
    ig_note("Aela's radiant jobs: %u started by her event (%s)", (unsigned)began, on.c_str());
    ig_travel(IG_TAMRIEL, 0, HOME, 0.f);
}

void ig_quests(const std::string &data) {
    if (!ig_boot(data, IG_TAMRIEL, HOME, 2.3f, 12.f)) { IG_CHECK(false, "the engine starts"); return; }
    ig_read_boxes(true);
    ig_idle(30);
    opening();
    osk_quest_set_stage(ig_qs(), MQ101, 1000);
    ig_idle(60);
    ready();
    IG_CHECK(ig_travel(IG_TAMRIEL, 0, HOME, 2.3f), "to Riverwood");
    ig_console("tgm");
    OskQuestStats a{}, b{};
    osk_quest_sys_stats(ig_qs(), &a);
    int updates = 0;
    events(&updates);
    for (const Quest &q : QUESTS) audit(q, &updates);
    osk_quest_sys_stats(ig_qs(), &b);
    IG_CHECK(updates >= 60, "objectives were shown and completed (%d)", updates);
    ig_note("quests started %u, stages set %u, aliases filled %u", (unsigned)(b.quests_started - a.quests_started), (unsigned)(b.stages_set - a.stages_set), (unsigned)b.aliases_filled);
    // it all goes into a save and comes back
    std::vector<s32> was;
    for (const Quest &q : QUESTS) was.push_back(stage(q.form));
    const std::vector<u8> img = ig_save();
    const u32 done = ig_frame()->transitions_done;
    IG_CHECK(img.size() > 1000 && osk_app_load_state(img.data(), (u32)img.size()) == OSK_OK && ig_settle(done), "a save with all of it loads (%zu bytes)", img.size());
    int same = 0;
    for (size_t i = 0; i < QUESTS.size(); i++) same += stage(QUESTS[i].form) == was[i];
    IG_CHECK(same == (int)QUESTS.size(), "every quest stands where it stood (%d of %zu)", same, QUESTS.size());
    ig_idle(300);
    ig_budget("the quest lines");
    ig_shutdown();
}
