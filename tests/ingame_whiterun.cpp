// Scenario 3: Whiterun. Its shops by day and by night (issue #13: nobody may be locked in), Dragonsreach and the dragon
// (MQ103, MQ104), a word of power and a dragon soul, wards, armour spells, conjurations, and a save that brings it all back.
#include "ingame_harness.h"

static const u32 TOWN = 0x1A26F;
struct Shop { const char *name; u32 cell, outside, inside; IgV3 in_front, entry; f32 in_heading; };
static const Shop SHOPS[] = {
    {"Warmaiden's", 0x1DB4E, 0x1DB52, 0x1DB63, {20800.f, -8064.f, -3573.f}, {-61.5f, -459.5f, 63.f}, 0.f},
    {"Belethor's General Goods", 0x165B3, 0x1A6F5, 0x16607, {24190.f, -8183.f, -3391.f}, {0.f, -576.f, 64.f}, 0.f},
    {"Arcadia's Cauldron", 0x165B6, 0x1A6F3, 0x165C9, {24913.f, -8369.f, -3351.f}, {-53.6f, -591.2f, 65.2f}, 0.f},
};
static const Shop INN = {"The Bannered Mare", 0x1605E, 0x1A6F4, 0x16072, {25670.f, -7633.f, -3237.f}, {-125.1f, -1101.9f, 68.f}, 0.f};

static bool cross(u32 door) { // CROSS at it; 1: one is on the other side
    const u32 done = ig_frame()->transitions_done;
    ig_press(OSK_BTN_CROSS, 0);
    const bool went = ig_until(90, [&] { return ig_frame()->transition != OSK_APP_TRANSITION_NONE || ig_frame()->transitions_done > done; }) && ig_settle(done);
    ig_idle(20);
    (void)door;
    return went;
}
static void shop_day_and_night(const Shop &s) {
    // noon: in and out
    osk_app_set_time(12.f);
    if (ig_frame()->interior || ig_frame()->location_form != TOWN) ig_travel(TOWN, 0, s.in_front, 0.f);
    ig_stand(s.in_front, 0.f);
    ig_idle(60);
    s32 level = 0;
    IG_CHECK(osk_quest_door_hours(ig_qs(), s.outside) == 0 && !osk_quest_ref_lock(ig_qs(), s.outside, &level), "%s: open at noon (hours %d, lock %d)", s.name, osk_quest_door_hours(ig_qs(), s.outside), (int)level);
    bool on = ig_approach(s.outside);
    IG_CHECK(on, "%s: the crosshair offers the door %08X", s.name, s.outside);
    if (!on) return;
    IG_CHECK(cross(s.outside) && ig_frame()->interior && ig_frame()->location_form == s.cell, "%s: in by day (%08X)", s.name, (unsigned)ig_frame()->location_form);
    if (ig_frame()->location_form != s.cell) { ig_menus_close(); return; }
    // the night falls while one is inside
    osk_app_set_time(23.f);
    ig_idle(120);
    on = ig_approach(s.inside);
    IG_CHECK(on, "%s: from inside the crosshair offers the way out %08X at 23:00", s.name, s.inside);
    bool out = on && cross(s.inside);
    IG_CHECK(out && !ig_frame()->interior && ig_frame()->location_form == TOWN, "%s: nobody is locked in: out at night (%08X, menu %d)", s.name, (unsigned)ig_frame()->location_form, (int)osk_ui_screen());
    ig_menus_close();
    if (ig_frame()->interior) ig_travel(TOWN, 0, s.in_front, 0.f);
    else IG_CHECK(ig_dist(ig_player(), s.in_front) < 250.f, "%s: in front of it (%.0f units off)", s.name, (double)ig_dist(ig_player(), s.in_front));
    // and the door is locked now
    ig_idle(60);
    level = 0;
    const int lock = osk_quest_ref_lock(ig_qs(), s.outside, &level);
    IG_CHECK(osk_quest_door_hours(ig_qs(), s.outside) == 1 && lock == 1, "%s: shut at 23:00 (hours %d, lock %d level %d)", s.name, osk_quest_door_hours(ig_qs(), s.outside), lock, (int)level);
    on = ig_approach(s.outside);
    if (on) {
        const u32 done = ig_frame()->transitions_done;
        osk_inv_add(osk_inv_player(), 0xA, 3, 0);
        ig_press(OSK_BTN_CROSS, 3);
        const bool menu = ig_until(60, [] { return osk_ui_screen() == OSK_UI_LOCK; });
        IG_CHECK(menu && ig_frame()->transitions_done == done, "%s: at night CROSS brings up the lock, not the shop (menu %d)", s.name, (int)osk_ui_screen());
        ig_menus_close();
    } else IG_CHECK(false, "%s: the crosshair offers the shut door", s.name);
    // put inside at night, as after a save there or a door picked: the way out works
    IG_CHECK(ig_travel(0, s.cell, s.entry, s.in_heading), "%s: inside in the night", s.name);
    on = ig_approach(s.inside);
    out = on && cross(s.inside);
    IG_CHECK(out && !ig_frame()->interior, "%s: and out again (offered %d, %08X)", s.name, on, (unsigned)ig_frame()->location_form);
    ig_menus_close();
    // morning
    osk_app_set_time(9.f);
    ig_idle(30);
    IG_CHECK(osk_quest_ref_lock(ig_qs(), s.outside, &level) != 1, "%s: open again at 9:00", s.name);
}
static void inn_is_open() {
    osk_app_set_time(23.5f);
    if (ig_frame()->interior) ig_travel(TOWN, 0, INN.in_front, 0.f);
    ig_stand(INN.in_front, 0.f);
    ig_idle(60);
    IG_CHECK(osk_quest_door_hours(ig_qs(), INN.outside) != 1, "the inn keeps no hours (%d)", osk_quest_door_hours(ig_qs(), INN.outside));
    const bool on = ig_approach(INN.outside);
    IG_CHECK(on && cross(INN.outside) && ig_frame()->location_form == INN.cell, "into the Bannered Mare at 23:30 (%08X)", (unsigned)ig_frame()->location_form);
    ig_menus_close();
}

// ---------------------------------------------------------------- Dragonsreach: MQ103 to MQ105
static const u32 MQ102 = 0x4E50D, MQ103 = 0xD0800, MQ104 = 0x2610C;
static const u32 FUS = 0x13E22, RO = 0x13E23, UNRELENTING = 0x13E07;
static s32 stage(u32 q) { return osk_quest_get_stage(ig_qs(), q); }
static std::string objective() {
    char t[200] = "";
    osk_quest_active_objective(ig_qs(), t, sizeof t, nullptr);
    return t;
}
static void set(u32 quest, int s, int frames = 60) {
    osk_quest_set_stage(ig_qs(), quest, (u32)s);
    ig_idle(frames);
    for (int i = 0; i < 4 && osk_ui_box_active(); i++) ig_box_answer(0);
}
static void dragonsreach() {
    osk_app_set_time(12.f);
    // Helgen is behind the player. (Its first stage takes the controls away: it has to be over before MQ102 gives them back.)
    set(0x3372B, 1000, 120);
    set(MQ102, 10);
    IG_CHECK(osk_quest_is_completed(ig_qs(), 0x3372B), "MQ101 is completed");
    set(MQ102, 60);
    ig_note("MQ102 at %d: \"%s\"", (int)stage(MQ102), objective().c_str());
    IG_CHECK(ig_travel(0, 0x165A3, {-380.f, -330.f, -318.f}, 0.f), "Dragonsreach loads");
    ig_idle(120);
    int court = 0;
    for (const OskActorState &a : ig_actors()) {
        const char *n = osk_quest_ref_name(ig_qs(), a.ref_id);
        court += n && (std::strstr(n, "Balgruuf") || std::strstr(n, "Irileth") || std::strstr(n, "Proventus") || std::strstr(n, "Farengar"));
    }
    IG_CHECK(court >= 3, "the Jarl's court is there (%d of 4)", court);
    set(MQ103, 10);
    IG_CHECK(osk_quest_is_running(ig_qs(), MQ103) && stage(MQ103) >= 10, "MQ103 \"Bleak Falls Barrow\" runs (%d): \"%s\"", (int)stage(MQ103), objective().c_str());
    // the dragonstone for Farengar; then the watchtower
    osk_quest_set_stage(ig_qs(), MQ103, 100);
    ig_idle(60);
    set(MQ104, 10, 120);
    IG_CHECK(osk_quest_is_running(ig_qs(), MQ104) && stage(MQ104) >= 10, "MQ104 \"Dragon Rising\" runs (%d): \"%s\"", (int)stage(MQ104), objective().c_str());
    s32 last = stage(MQ104);
    for (int s : {20, 30, 40}) set(MQ104, s, 90);
    IG_CHECK(stage(MQ104) >= 40 && stage(MQ104) > last, "it goes on as its stages are set (%d -> %d): \"%s\"", (int)last, (int)stage(MQ104), objective().c_str());
    IG_CHECK(objective().find('<') == std::string::npos && !objective().empty(), "the objective has no unfilled names (\"%s\")", objective().c_str());
}

// the watchtower: a live dragon, its soul, the first shout
static void kill_the_dragon() { // Mirmulnir at the Western Watchtower
    const u32 LANDING = 0x5A6D1;
    f32 p[3];
    u32 w = 0, c = 0;
    if (!osk_quest_ref_position(ig_qs(), LANDING, p, &w, &c)) { IG_CHECK(false, "the dragon's landing place is known"); return; }
    ig_console("player.setav health 5000"); // (before the dragon is met: it killed the player, and all that follows was tried by a dead one)
    ig_console("player.modav health 5000");
    IG_CHECK(ig_travel(w ? w : IG_TAMRIEL, 0, {p[0] + 700.f, p[1], -2e9f}, 0.f), "to the Western Watchtower");
    IG_CHECK(!osk_app_player_dead(), "the player lives (health %.0f)", (double)osk_app_combat_info()->av[0]);
    ig_idle(300);
    const u32 dragon = osk_quest_alias_ref(ig_qs(), MQ104, 24);
    OskActorState d{};
    for (int s : {50, 60, 65, 70}) if (!osk_actors_get_loaded(dragon, &d)) set(MQ104, s, 240);
    const int there = osk_actors_get_loaded(dragon, &d);
    ig_note("dragon %08X (%s) loaded %d at %.0f %.0f %.0f state %d; MQ104 at %d: \"%s\"", dragon, osk_quest_ref_name(ig_qs(), dragon), there, (double)d.pos[0], (double)d.pos[1], (double)d.pos[2], d.dragon, (int)stage(MQ104), objective().c_str());
    IG_CHECK(there, "the dragon is there");
    if (!there) return;
    IG_CHECK(!osk_app_player_dead(), "the player has lived to see it (health %.0f)", (double)osk_app_combat_info()->av[0]);
    const u32 was = osk_app_dragon_souls();
    // it has to come down first
    ig_until(3000, [&] { return osk_actors_get_loaded(dragon, &d) && !(d.dragon >= 1 && d.dragon <= 6); });
    char line[40];
    std::snprintf(line, sizeof line, "prid %08x", dragon);
    ig_console(line);
    ig_console("setav health 5");
    const IgFight f = ig_fight(dragon, IG_BOW, 500.f, 12);
    if (!f.dead) ig_console("kill");
    ig_console("prid");
    ig_note("dragon: health %.0f -> %.0f, dead %d by the bow", (double)f.before, (double)f.after, f.dead);
    { // (killed in the air it falls first: put beside it up there, the player fell to his death)
        f32 z = 1e30f;
        ig_until(900, [&] {
            const bool lies = osk_actors_get_loaded(dragon, &d) && d.dead && std::fabs(d.pos[2] - z) < 0.5f;
            z = d.pos[2];
            return lies;
        });
        ig_idle(60);
        osk_actors_get_loaded(dragon, &d);
    }
    osk_actors_get_loaded(dragon, &d);
    ig_stand({d.pos[0] + 250.f, d.pos[1], d.pos[2] + 20.f}, 0.f);
    bool soul = false;
    for (int i = 0; i < 180 && !soul; i++) { // (a box about what one has learned stops the game)
        if (osk_ui_box_active()) ig_box_answer(0);
        soul = ig_until(10, [&] { return osk_app_dragon_souls() > was; });
    }
    ig_idle(120);
    ig_note("then: box %d, menu %d", osk_ui_box_active(), (int)osk_ui_screen());
    for (int i = 0; i < 4 && osk_ui_box_active(); i++) ig_box_answer(0), ig_idle(30); // (what one reads about shouts)
    IG_CHECK(soul, "its soul goes over to the player (%u)", (unsigned)osk_app_dragon_souls());
    IG_CHECK(osk_quest_stage_done(ig_qs(), MQ104, 90), "MQ104 knows (stage %d: \"%s\")", (int)stage(MQ104), objective().c_str());
}
// However a dragon is killed, it ends the same way: dead, on the ground (fallen, if it flew), and one soul for the player, once.
static void dragons_die() {
    static const u32 DRAGON = 0x1CA03u; // EncDragon01Fire
    f32 at[3];
    u32 w = 0, c = 0;
    if (!osk_quest_ref_position(ig_qs(), 0x5A6D1, at, &w, &c)) return;
    enum { BOW, SWORD, SPELL, KILL, FAR };
    static const struct { int way; bool air; const char *name; u32 base = DRAGON, souls = 1; } W[] = {{BOW, false, "an arrow, on the ground"}, {BOW, true, "an arrow, in the air"}, {SWORD, false, "the sword"},
        {SPELL, false, "a spell"}, {KILL, false, "the console, on the ground"}, {KILL, true, "the console, in the air"}, {FAR, true, "from 9500 units away, in the air"}, {KILL, false, "the skeletal dragon", 0x9192Cu, 0}};
    ig_console("tim"), ig_console("tgm");
    for (const auto &k : W) {
        ig_travel(w ? w : IG_TAMRIEL, 0, {at[0] + 700.f, at[1], -2e9f}, 0.f);
        ig_until(600, ig_arrived);
        const IgV3 p = ig_player();
        const f32 q[3] = {p.x + 900.f, p.y, p.z + 60.f};
        const u32 ref = osk_quest_spawn(ig_qs(), k.base, q, 0.f, 0);
        OskActorState d{};
        ig_until(900, [&] { return osk_actors_get_loaded(ref, &d) && osk_combatant_get(ref); });
        OskCombatant *cb = osk_combatant_get(ref);
        IG_CHECK(cb != nullptr, "a dragon %08X for %s", (unsigned)ref, k.name);
        if (!cb) continue;
        const auto flies = [&] { return osk_actors_get_loaded(ref, &d) && d.dragon >= 3 && d.dragon <= 5; };
        if (k.air) cb->flags |= OSK_CBT_F_HOSTILE | OSK_CBT_F_IN_COMBAT, IG_CHECK(ig_until(2400, flies), "it takes off (state %d)", d.dragon);
        const u32 souls = osk_app_dragon_souls();
        cb->av.cur[0] = 1.f;
        const f32 from = d.pos[2];
        if (k.way == SPELL) ig_console("player.setav magicka 5000"), ig_console("player.restoreav magicka 5000"), ig_arm(IG_SPELL, 0x2B96C); // (Ice Spike: it breathes fire)
        for (int t = 0; t < 4 && k.way <= SPELL && !osk_actors_is_dead(ref); t++) {
            cb->av.cur[0] = 1.f; // (it mends)
            ig_fight(ref, k.way == BOW ? IG_BOW : k.way == SWORD ? IG_SWORD : IG_SPELL, k.way == SWORD ? 260.f : 400.f, 9, true);
        }
        if (k.way == FAR) { const f32 off[3] = {d.pos[0] + 9500.f, d.pos[1], -2e9f}; osk_app_teleport(off, 0.f); }
        if (k.way >= KILL) {
            char line[40];
            std::snprintf(line, sizeof line, "prid %08x", ref);
            ig_console(line), ig_console("kill"), ig_console("prid");
        }
        IG_CHECK(osk_actors_is_dead(ref), "%s kills it", k.name);
        if (!osk_actors_is_dead(ref)) { osk_actors_command(ref, OSK_ACTOR_CMD_DIE); continue; }
        ig_idle(30);
        IG_CHECK(osk_actors_get_loaded(ref, &d), "%s: its body is there", k.name);
        f32 z = 1e30f;
        ig_until(900, [&] { const bool lies = osk_actors_get_loaded(ref, &d) && std::fabs(d.pos[2] - z) < 0.5f; z = d.pos[2]; return lies; });
        ig_stand({d.pos[0] + 250.f, d.pos[1], -2e9f}, 0.f);
        ig_until(600, [&] { return osk_app_dragon_souls() > souls; });
        osk_actors_get_loaded(ref, &d);
        IG_CHECK(std::fabs(d.pos[2] - ig_player().z) < 250.f, "%s: it lies on the ground (%.0f, the player %.0f, killed at %.0f)", k.name, (double)d.pos[2], (double)ig_player().z, (double)from);
        IG_CHECK(osk_app_dragon_souls() == souls + k.souls, "%s: %u soul(s) (%u -> %u)", k.name, (unsigned)k.souls, (unsigned)souls, (unsigned)osk_app_dragon_souls());
        // gone away and come back: the body is there again, but no second soul
        const u32 have = osk_app_dragon_souls();
        ig_stand({d.pos[0] + 24000.f, d.pos[1], -2e9f}, 0.f);
        ig_idle(150);
        const bool gone = !osk_actors_get_loaded(ref, &d);
        ig_stand({at[0] + 700.f, at[1], -2e9f}, 0.f);
        ig_idle(300);
        IG_CHECK(gone && osk_app_dragon_souls() == have, "%s: no second soul for coming back (%u -> %u, unloaded %d)", k.name, (unsigned)have, (unsigned)osk_app_dragon_souls(), gone);
        for (int i = 0; i < 4 && osk_ui_box_active(); i++) ig_box_answer(0), ig_idle(20);
    }
    ig_console("tim"), ig_console("tgm");
    ig_console("player.setav magicka 100");
}
static void dragon_soul() {
    const u32 souls = osk_app_dragon_souls();
    osk_quest_set_word_state(ig_qs(), FUS, OSK_QWORD_LEARNED);
    osk_quest_set_word_state(ig_qs(), RO, 0);
    ig_idle(10);
    bool listed = false, usable = false;
    auto look = [&] {
        OskUiSpell sp[128];
        const u32 n = osk_app_ui_magic()->list(sp, 128);
        listed = usable = false;
        for (u32 i = 0; i < n; i++)
            if (sp[i].form == UNRELENTING) listed = true, usable = sp[i].words > 0;
    };
    look();
    IG_CHECK(listed && !usable, "a learned word without a soul: the shout is listed, not usable");
    IG_CHECK(osk_app_dragon_souls() > 0 || !osk_app_ui_magic()->unlock_shout(UNRELENTING), "without a soul the word stays locked");
    const std::vector<u8> without = ig_save();
    std::string said;
    ig_console("player.modav dragonsouls 1", &said);
    IG_GAP("console-dragonsouls", osk_app_dragon_souls() == souls + 1, "\"player.modav dragonsouls 1\" gives a dragon soul. Seen: \"%s\": DragonSouls (83) is no value the console or Actor.ModActorValue of the player reaches (app.c keeps CB.dragon_souls to itself)", said.c_str());
    if (osk_app_dragon_souls() > souls) ig_console("player.modav dragonsouls -1");
    if (!osk_app_dragon_souls()) kill_the_dragon();
    // a soul in a save
    if (osk_app_dragon_souls()) {
        auto load = [](const std::vector<u8> &img) {
            const u32 done = ig_frame()->transitions_done;
            const bool ok = osk_app_load_state(img.data(), (u32)img.size()) == OSK_OK && ig_settle(done);
            IG_CHECK(ok, "a save of %zu bytes loads", img.size());
            ig_idle(20);
            return osk_app_dragon_souls();
        };
        const u32 n = osk_app_dragon_souls();
        const std::vector<u8> with = ig_save();
        const u32 before = load(without), after = load(with);
        IG_GAP("dragon-souls-saved", before == souls && after == n, "unspent dragon souls are in a save. Seen: the save from before the dragon's death loads with %u (it had %u), the one after it with %u (%u); a fresh start has 0 whatever the save: app.c counts them in CB.dragon_souls, which no chunk holds; SKIL has a field, OskPlayerSkills.dragon_souls, that nothing fills", (unsigned)before, (unsigned)souls, (unsigned)after, (unsigned)n);
    }
    // MQ104 has given Fus with the soul. The next word, learned from a wall, costs one
    IG_CHECK(osk_quest_word_state(ig_qs(), FUS) & OSK_QWORD_UNLOCKED, "the dragon's death gives Fus (word state %u)", (unsigned)osk_quest_word_state(ig_qs(), FUS));
    osk_quest_set_word_state(ig_qs(), RO, OSK_QWORD_LEARNED);
    ig_idle(5);
    const u32 have = osk_app_dragon_souls();
    const bool began = osk_quest_stage_done(ig_qs(), 0x2D388, 0) != 0;
    const bool un = osk_app_ui_magic()->unlock_shout(UNRELENTING) != 0;
    ig_idle(90);
    IG_CHECK(un && osk_app_dragon_souls() + 1 == have && (osk_quest_word_state(ig_qs(), RO) & OSK_QWORD_UNLOCKED), "a dragon soul unlocks Ro (souls %u -> %u)", (unsigned)have, (unsigned)osk_app_dragon_souls());
    look();
    IG_CHECK(listed && usable, "now the shout can be used");
    // the story event New Voice Power (NVPE) has one quest, WINewVoicePower01
    IG_CHECK(!began && osk_quest_stage_done(ig_qs(), 0x2D388, 0), "the New Voice Power event starts its quest (WINewVoicePower01 running %d)", osk_quest_is_running(ig_qs(), 0x2D388));
}

// ---------------------------------------------------------------- magic
static int active(u32 spell, f32 *left = nullptr) { // the effects the magic menu lists of it
    OskUiSpell sp[128];
    const u32 n = osk_app_ui_magic()->list(sp, 128);
    int c = 0;
    for (u32 i = 0; i < n; i++)
        if (sp[i].kind == OSK_UI_ACTIVE && sp[i].form == spell) c++, left ? (void)(*left = sp[i].left) : (void)0;
    return c;
}
static void magic() {
    static const u32 WARD = 0x13018, OAKFLESH = 0x5AD5C, FAMILIAR = 0x640B6, HEAL = 0x12FCC;
    ig_console("player.setav magicka 2000");
    ig_console("player.modav magicka 2000");
    for (u32 sp : {WARD, OAKFLESH, FAMILIAR, HEAL}) app_magic_learn(sp);
    const OskAppCombatInfo *ci = osk_app_combat_info();
    // a ward holds back what comes while it is held
    ig_arm(IG_SPELL, WARD);
    f32 mp = ci->av[1];
    ig_hold(OSK_BTN_R, 45);
    OskInput in{};
    in.buttons = OSK_BTN_R;
    int broke = 0;
    f32 back = 0.f;
    const f32 through = app_magic_ward_absorb(20.f, &broke, &back);
    IG_CHECK(ci->av[1] < mp, "Lesser Ward costs magicka while it is held (%.0f -> %.0f)", (double)mp, (double)ci->av[1]);
    IG_CHECK(through < 0.5f && !broke, "and holds back 20 points of a spell (%.1f come through)", (double)through);
    ig_step(in);
    ig_idle(40);
    IG_CHECK(app_magic_ward_absorb(20.f, &broke, &back) > 19.5f, "let go, it holds back nothing");
    // an armour spell lasts 60 s
    ig_arm(IG_SPELL, OAKFLESH);
    const f32 armor = app_magic_av_bonus(0, 39); // DamageResist
    ig_hold(OSK_BTN_R, 60);
    ig_idle(30);
    f32 left = 0.f;
    IG_CHECK(active(OAKFLESH, &left) == 1 && left > 40.f && left <= 60.f, "Oakflesh is an active effect (%.0f s left)", (double)left);
    IG_CHECK(app_magic_av_bonus(0, 39) > armor + 30.f, "and armours by 40 (%.0f -> %.0f)", (double)armor, (double)app_magic_av_bonus(0, 39));
    // a familiar
    ig_arm(IG_SPELL, FAMILIAR);
    const size_t before = ig_actors().size();
    ig_hold(OSK_BTN_R, 75);
    ig_idle(90);
    u32 npc = 0, wolf = 0;
    f32 rem = 0.f;
    const int there = active(FAMILIAR, &rem);
    for (const OskActorState &a : ig_actors())
        if ((a.ref_id & 0xFFFF0000u) == 0xFF800000u) wolf = a.ref_id, npc = a.npc_id;
    IG_CHECK(there && rem > 30.f && rem <= 60.f, "Conjure Familiar: a wolf for a minute (%08X, %.0f s left)", npc, (double)rem);
    IG_CHECK(ig_actors().size() > before && wolf, "it stands there (%zu -> %zu actors, ref %08X)", before, ig_actors().size(), wolf);
    if (wolf) {
        OskActorState w{};
        osk_actors_get_loaded(wolf, &w);
        const IgV3 at = ig_player();
        ig_stand({at.x + 500.f, at.y, at.z + 10.f}, 0.f);
        ig_idle(240);
        osk_actors_get_loaded(wolf, &w);
        IG_CHECK(ig_dist(ig_player(), {w.pos[0], w.pos[1], w.pos[2]}) < 420.f, "and comes along (%.0f units from the player)", (double)ig_dist(ig_player(), {w.pos[0], w.pos[1], w.pos[2]}));
    }
    ig_lower();
}

// ---------------------------------------------------------------- everything into a save and back
static void round_trip() {
    const IgV3 at = ig_player();
    const u32 place = ig_frame()->location_form;
    struct S { s32 gold, q104, q103; u32 items, fus, ro; f32 hour, days, smith, oak; int oaks, souls; u32 bounty; std::string obj; };
    auto look = [] {
        S s{};
        s.gold = osk_inv_count(osk_inv_player(), 0xF), s.items = osk_inv_player()->n;
        s.q104 = stage(MQ104), s.q103 = stage(MQ103), s.fus = osk_quest_word_state(ig_qs(), FUS), s.ro = osk_quest_word_state(ig_qs(), RO);
        s.hour = ig_frame()->hour, s.days = osk_app_game_days(), s.smith = osk_skills_base(osk_app_player_skills(), OSK_AV_SMITHING - OSK_AV_FIRST_SKILL);
        s.oaks = active(0x5AD5C, &s.oak), s.souls = (int)osk_app_dragon_souls(), s.bounty = ig_crime().holds[OSK_HOLD_WHITERUN].bounty, s.obj = objective();
        return s;
    };
    osk_inv_add(osk_inv_player(), 0xF, 321, 0);
    osk_app_item_acquired(0x1397E, 10, 0, 1); // (a theft: something for the crime chunk)
    ig_console("player.setav smithing 47");
    ig_idle(5);
    const S a = look();
    const std::vector<u8> img = ig_save();
    IG_CHECK(img.size() > 1000, "the game is saved (%zu bytes)", img.size());
    // everything changes
    ig_travel(IG_TAMRIEL, 0, {23260.f, -44476.f, -8.f}, 2.3f);
    osk_app_set_time(3.f);
    osk_inv_remove(osk_inv_player(), 0xF, 300);
    osk_quest_set_word_state(ig_qs(), RO, 3);
    set(MQ104, 160);
    ig_console("player.setav smithing 90");
    app_magic_dispel(0, 0);
    const u32 done = ig_frame()->transitions_done;
    IG_CHECK(osk_app_load_state(img.data(), (u32)img.size()) == OSK_OK && ig_settle(done), "and loaded");
    const S b = look();
    ig_idle(30);
    IG_CHECK(ig_frame()->location_form == place && ig_dist(at, ig_player()) < 120.f, "the place (%08X, %.0f units off)", (unsigned)ig_frame()->location_form, (double)ig_dist(at, ig_player()));
    IG_CHECK(a.gold == b.gold && a.items == b.items, "gold and things (%d, %d; %u, %u kinds)", (int)a.gold, (int)b.gold, a.items, b.items);
    IG_CHECK(a.q104 == b.q104 && a.q103 == b.q103, "the quests (MQ104 %d, %d; MQ103 %d, %d)", (int)a.q104, (int)b.q104, (int)a.q103, (int)b.q103);
    IG_CHECK(a.obj == b.obj, "the objective (\"%s\", \"%s\")", a.obj.c_str(), b.obj.c_str());
    IG_CHECK(a.fus == b.fus && a.ro == b.ro && a.souls == b.souls, "words and souls (%u %u %d, %u %u %d)", a.fus, a.ro, a.souls, b.fus, b.ro, b.souls);
    IG_CHECK(std::fabs(a.hour - b.hour) < 0.25f && std::fabs(a.days - b.days) < 0.01f, "the time (%.2f, %.2f; day %.2f, %.2f)", (double)a.hour, (double)b.hour, (double)a.days, (double)b.days);
    IG_CHECK(a.smith == b.smith, "the skills (Smithing %.0f, %.0f)", (double)a.smith, (double)b.smith);
    IG_CHECK(a.bounty == b.bounty && a.bounty > 0, "the bounty (%u, %u)", a.bounty, b.bounty);
    IG_CHECK(a.oaks == b.oaks && std::fabs(a.oak - b.oak) < 3.f, "what is in effect (Oakflesh %d with %.0f s, %d with %.0f s)", a.oaks, (double)a.oak, b.oaks, (double)b.oak);
    const std::vector<u8> again = ig_save();
    ig_note("saved once more: %zu bytes (%zu before)", again.size(), img.size());
    IG_CHECK(again.size() > img.size() * 9 / 10 && again.size() < img.size() * 11 / 10, "a save of the loaded game is as large");
}

void ig_whiterun(const std::string &data) {
    if (!ig_boot(data, IG_TAMRIEL, {23260.f, -44476.f, -8.f}, 2.3f, 12.f)) { IG_CHECK(false, "the engine starts"); return; }
    ig_idle(30);
    IG_CHECK(ig_travel(TOWN, 0, SHOPS[0].in_front, 0.f), "Whiterun (%08X) loads", TOWN);
    ig_idle(120);
    IG_CHECK(ig_actors().size() >= 4, "its people are about (%zu)", ig_actors().size());
    if (std::getenv("IG_DRAGONS")) { // (those alone)
        ig_read_boxes(true), ig_console("tgm"), ig_console("tim");
        dragonsreach(), kill_the_dragon(), dragons_die();
        ig_shutdown();
        return;
    }
    ig_slowest(true);
    for (const Shop &s : SHOPS) shop_day_and_night(s);
    inn_is_open();
#if defined(__has_feature)
#if __has_feature(address_sanitizer)
#define IG_SLOW_BUILD 1
#endif
#endif
#ifndef IG_SLOW_BUILD
    IG_GAP("door-hours-stall", ig_slowest() < 60., "nobody's locking up is felt: a frame of the day and night before the shops takes at most 60 ms on a desktop. Seen: %.0f ms. ai_doors (quest_ai.c:1385), run for every Lock Doors / Unlock Doors package step, asks osk_q_door_hours about every door of the game before it looks whether the door is in the cell or the radius; with that line after the filter it is gone (on a Vita it is many times as long)", ig_slowest());
#endif
    ig_budget("the shops");
    ig_read_boxes(true);
    dragonsreach();
    dragon_soul();
    dragons_die();
    ig_menus_close();
    IG_CHECK(ig_travel(0, 0x165A3, {-380.f, -330.f, -318.f}, 0.f), "back in Dragonsreach");
    ig_idle(60);
    if (ig_crime().holds[OSK_HOLD_WHITERUN].bounty) { // settle any accidental friendly-fire bounty from the watchtower fight
        osk_inv_add(osk_inv_player(), 0xF, 500, 0);
        // Step near a Dragonsreach guard so he approaches promptly instead of interrupting magic() later.
        for (const OskActorState &a : ig_actors()) {
            if (a.loaded && !a.dead && osk_quest_is_guard(ig_qs(), a.ref_id)) {
                ig_stand({a.pos[0], a.pos[1] - 120.f, a.pos[2] + 4.f}, 0.f);
                break;
            }
        }
        if (ig_until(480, [] { return osk_dialogue_active() || osk_ui_box_active(); })) {
            if (osk_ui_box_active()) {
                ig_box_answer(0);
            } else {
                for (int t = 0; t < 240 && osk_dialogue_active() && ig_crime().holds[OSK_HOLD_WHITERUN].bounty; t++) {
                    const OskDialogueView *v = osk_dialogue_view();
                    if (v->speaking || !v->nchoices) { osk_dialogue_skip(); ig_idle(2); continue; }
                    u32 pick = 0;
                    for (u32 k = 0; k < v->nchoices; k++)
                        if (std::strstr(v->choices[k], "gold") || std::strstr(v->choices[k], "pay")) { pick = k; break; }
                    osk_dialogue_choose(pick);
                    ig_idle(10);
                }
            }
            ig_until(600, [] {
                if (osk_dialogue_active() && osk_dialogue_view()->speaking) osk_dialogue_skip();
                return ig_crime().holds[OSK_HOLD_WHITERUN].bounty == 0;
            });
        }
        ig_menus_close();
        ig_idle(30);
        ig_stand({-380.f, -330.f, -318.f}, 0.f);
    }
    magic();
    round_trip();
    ig_budget("Whiterun");
    ig_shutdown();
}
