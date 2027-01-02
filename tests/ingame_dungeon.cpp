// Scenario 1: Bleak Falls Barrow (MS13 "The Golden Claw", MQ103). The pillar puzzle and its gate, traps, the claw's door, the
// word wall; fights with sword, bow, spell and shout; looting; a save in the middle of it.
//   BleakFallsBarrow01 "Bleak Falls Temple"  000371DE: the pillars
//   BleakFallsBarrow02 "Bleak Falls Sanctum" 000371DD: the blades, the claw's door, the word wall
#include "ingame_harness.h"

static const u32 TEMPLE = 0x371DE, SANCTUM = 0x371DD;
// The puzzle: three pillars linked to the lever that asks them (defaultPillarPuzzleLever); it opens the gate when all are
// right, else the dart traps go off. A second lever beyond the gate is its XAPR parent and lets one back out.
static const u32 PILLAR[3] = {0xAA8CB, 0xAA8CC, 0xAA8CD}, LEVER = 0xAA8C3, BACK_LEVER = 0x6A9E2, GATE = 0x3B9F1;
static const IgV3 GATE_AT = {4992.f, -1408.f, -768.f};

static void cell_content() {
    u32 doors = 0, acti = 0, cont = 0, refs = 0;
    const OskWorldCell *cells[8];
    const u32 n = osk_world_ready_cells(cells, 8);
    for (u32 c = 0; c < n; c++)
        for (u32 i = 0; i < cells[c]->ref_count; i++) {
            const u16 f = cells[c]->refs[i].flags;
            refs++, doors += (f & OSK_REFF_DOOR) != 0, acti += (f & OSK_REFF_ACTIVATOR) != 0, cont += (f & OSK_REFF_CONTAINER) != 0;
        }
    const std::vector<OskActorState> a = ig_actors();
    ig_note("%u references: %u doors, %u activators, %u containers; %zu actors", refs, doors, acti, cont, a.size());
    IG_CHECK(n == 1 && refs > 800 && doors >= 2 && acti > 30 && cont > 10, "the temple has its doors, activators (traps, levers) and chests");
    IG_CHECK(a.size() >= 15, "the temple's bandits, skeevers, spider and draugr are there (%zu)", a.size());
    for (u32 r : {0x2AD43u, 0x2AD44u, 0x567F2u, 0x37603u, 0x38DFBu}) IG_CHECK(ig_ref(r, nullptr), "dart trap / plate / door %08X is placed", r);
}

// Its bars are not where it is placed: 127 units to the south (OBND -146 .. -108, turned a quarter). The way goes north - south.
static const f32 BARS_Y = -1535.f;
static bool gate_shut() { // at the player's chest, through the bars
    for (f32 x : {-20.f, 0.f, 15.f, 40.f})
        if (!ig_ray_clear({GATE_AT.x + x, BARS_Y + 60.f, GATE_AT.z + 70.f}, {GATE_AT.x + x, BARS_Y - 60.f, GATE_AT.z + 70.f})) return true;
    return false;
}
static bool walk_through() { // from the lever's side with the stick alone
    ig_stand({GATE_AT.x, BARS_Y + 130.f, GATE_AT.z + 8.f}, (f32)M_PI);
    ig_walk_to({GATE_AT.x, BARS_Y - 150.f, GATE_AT.z}, 40.f, 90);
    return ig_player().y < BARS_Y - 40.f;
}
static bool use(u32 ref, const char *what) {
    const bool on = ig_approach(ref);
    IG_CHECK(on, "the crosshair offers the %s %08X (\"%s\")", what, ref, ig_prompt().c_str());
    if (on) ig_press(OSK_BTN_CROSS, 0);
    return on;
}

// Where one who pulls a lever stands: right before it, on the side it faces (+Y of its placement), not wherever else the
// crosshair would find it from (ig_approach may settle 180 units off, under the line of the darts that are aimed at the lever).
static bool use_at_front(u32 ref, const char *what) {
    IgV3 at;
    const OskWorldCell *cell = nullptr;
    u32 index = 0;
    if (ig_ref(ref, &at, &cell, &index)) {
        const OskCellRef &r = cell->refs[index];
        const f32 l = std::hypot(r.world[1], r.world[5]);
        for (f32 side : {1.f, -1.f})
            for (f32 d : {75.f, 95.f, 115.f}) {
                if (l < 1e-4f) break;
                const f32 fx = side * r.world[1] / l, fy = side * r.world[5] / l;
                ig_stand({at.x + fx * d, at.y + fy * d, at.z + 8.f}, std::atan2(-fx, -fy));
                const IgV3 p = ig_player();
                if (std::fabs(p.z - at.z) > 190.f || std::hypot(p.x - at.x - fx * d, p.y - at.y - fy * d) > 40.f) continue;
                for (const IgV3 &a : {IgV3{r.sphere[0], r.sphere[1], r.sphere[2]}, IgV3{at.x, at.y, at.z + 40.f}})
                    if (ig_aim(a, 25) == ref) {
                        IG_CHECK(true, "the crosshair offers the %s %08X from before it (\"%s\")", what, ref, ig_prompt().c_str());
                        ig_press(OSK_BTN_CROSS, 0);
                        return true;
                    }
            }
    }
    return use(ref, what);
}

static bool opened_; // the puzzle gate really moved (see gate-load-race)
static void puzzle() {
    IG_CHECK(ig_travel(0, TEMPLE, {5500.f, -1300.f, -760.f}, 0.f), "Bleak Falls Temple (cell %08X) loads and the player is in it", TEMPLE);
    ig_idle(60);
    ig_console("player.setav health 4000"); // (the skeevers of the gate room now and then killed him at the levers)
    cell_content();
    // (the bandits who guard the gate come for the player and killed them there, at 100 health; the fights have their own part)
    for (const OskActorState &a : ig_actors())
        if (a.loaded && !a.dead && std::hypot(a.pos[0] - GATE_AT.x, a.pos[1] - GATE_AT.y) < 1500.f && std::fabs(a.pos[2] - GATE_AT.z) < 400.f) {
            char line[40];
            std::snprintf(line, sizeof line, "prid %08x", (unsigned)a.ref_id);
            ig_console(line), ig_console("kill");
            ig_note("%08X at the gate is out of the way", (unsigned)a.ref_id);
        }
    ig_console("prid");
    ig_idle(30);

    IG_CHECK(osk_quest_parent_only(ig_qs(), GATE) == 1, "the gate %08X is Parent Activate Only (XAPD)", GATE);
    IG_CHECK(!ig_approach(GATE), "the crosshair never offers the gate itself");
    ig_press(OSK_BTN_CROSS, 40);
    IG_CHECK(ig_var(GATE, "isOpen") <= 0, "CROSS at the gate does not open it");
    IG_CHECK(gate_shut(), "the shut gate is solid");
    IG_CHECK(!walk_through(), "the player cannot walk through the shut gate (y %.0f, the bars are at %.0f)", (double)ig_player().y, (double)BARS_Y);

    IG_CHECK(ig_var(LEVER, "pillarCount") == 3, "the lever asks for 3 pillars (%d)", ig_var(LEVER, "pillarCount"));
    const f32 hp = osk_app_combat_info()->av[0];
    if (use_at_front(LEVER, "lever")) { // none is right yet: the darts
        // Each launcher looses one burst of darts, every dart from a port of its own it picks at random (as the game's
        // script does); whoever is at the lever is in the line of a few ports only, so one burst may miss by chance (about
        // one pull in twelve here). The player pulls again from where they stand, until a dart has hit: three pulls at most.
        f32 low_hp = hp;
        for (int pull = 0; pull < 3 && !(low_hp < hp); pull++) {
            if (pull) {
                IgV3 at;
                const OskWorldCell *cl = nullptr;
                u32 ix = 0;
                if (!ig_ref(LEVER, &at, &cl, &ix) || ig_aim({cl->refs[ix].sphere[0], cl->refs[ix].sphere[1], cl->refs[ix].sphere[2]}, 25) != LEVER) break;
                ig_note("no dart hit: the lever is pulled again (%d)", pull + 1);
                ig_press(OSK_BTN_CROSS, 0);
            }
            for (int i = 0; i < 300; i++) { ig_idle(1); low_hp = std::min(low_hp, osk_app_combat_info()->av[0]); }
        }
        IG_CHECK(ig_var(GATE, "isOpen") <= 0 && gate_shut(), "the lever leaves the gate shut while the pillars are wrong");
        IG_GAP("weapon-fire", low_hp < hp, "a wrong pull sets off the dart traps 0002AD43 0002AD49 0003720F 00039FDD and their darts hurt and poison the player at the lever. Seen: health %.0f -> min %.0f", (double)hp, (double)low_hp);
    }
    for (u32 r : PILLAR) {
        const s32 from = ig_var(r, "initialState"), to = ig_var(r, "solveState");
        IG_CHECK(from >= 1 && from <= 3 && to >= 1 && to <= 3 && from != to, "pillar %08X starts on side %d, is right on side %d (VMAD of the reference)", r, from, to);
        const int turns = (to - from + 3) % 3;
        if (!ig_approach(r)) { IG_CHECK(false, "the crosshair offers the pillar %08X (\"%s\")", r, ig_prompt().c_str()); continue; }
        IG_CHECK(ig_prompt().find("Pillar") != std::string::npos, "the crosshair offers the pillar %08X (\"%s\")", r, ig_prompt().c_str());
        for (int t = 0; t < turns; t++) {
            const s32 solved = ig_var(LEVER, "numPillarsSolved");
            ig_press(OSK_BTN_CROSS, 3);
            OskAppPropAnim pa{};
            OskWorldPropState st{};
            char want[16];
            std::snprintf(want, sizeof want, "Trigger0%d", (from - 1 + t) % 3 + 1);
            const bool plays = osk_app_prop_anim(r, &pa) && pa.anim && !strcasecmp(pa.anim, want);
            IG_CHECK(plays, "CROSS runs the pillar's OnActivate: it plays %s (\"%s\", %.2f s)", want, pa.anim ? pa.anim : "", (double)pa.seconds);
            osk_world_prop_state(r, &st);
            if (!t) IG_GAP("nif-clips-unwired", st.source == OSK_PROP_PLAY_TRACK, "pillar %08X turns by its NIF's own keys (doors.osk PCLP/PCLS); engine: source %d, so it stands still and the event comes after a made-up second. osk_world_prop_set_clip_fn is never called (app.c app_prop_world_play)", r, st.source);
            if (t + 1 == turns) IG_CHECK(ig_var(LEVER, "numPillarsSolved") == solved + 1, "its right side counts at the lever (%d -> %d)", solved, ig_var(LEVER, "numPillarsSolved"));
            ig_until(150, [&] { return !osk_app_prop_anim(r, &pa); });
            ig_idle(6); // PlayAnimationAndWait comes back: the pillar is in its next state and can be used again
        }
    }
    IG_CHECK(ig_var(LEVER, "numPillarsSolved") == 3, "all three pillars are right (%d)", ig_var(LEVER, "numPillarsSolved"));
    // The gate's OnLoad plays "close". With the cell that was long ago; a script that is attached by the pull itself runs it in
    // the same frame as OnActivate's "open", in either order (the VM's round robin): when "close" comes last, the gate never
    // moves and is open for its script only, for good. Which of the two happens is chance, so the cause is what is looked at.
    const bool attached = ig_var(GATE, "isOpen", -1) != -1;
    if (use(LEVER, "lever")) {
        OskAppPropAnim pa{};
        opened_ = ig_until(240, [&] { return osk_app_prop_anim(GATE, &pa) && pa.anim && !strcasecmp(pa.anim, "open"); });
        IG_GAP("gate-load-race", attached && opened_, "the gate %08X gets its OnLoad with its cell and swings open at the pull. Seen: script attached before the pull: %s; played \"open\" this time: %s. quest_ai.c cell_pass_step skips references whose scripts are on their base only (default2StateActivator on ACTI 0003E726), so OnLoad's \"close\" and OnActivate's \"open\" race and the player can be shut in for good", GATE, attached ? "yes" : "no", opened_ ? "yes" : "no");
        IG_CHECK(opened_ || !attached, "the lever activates the gate and it plays \"open\"");
        IG_CHECK(ig_until(300, [] { return ig_var(GATE, "isOpen") == 1; }), "the gate's PlayAnimationAndWait comes back with its event: isOpen");
        IG_CHECK(ig_var(LEVER, "puzzleSolved") == 1, "the lever knows that the puzzle is solved");
        ig_idle(60);
        if (opened_) {
            IG_CHECK(!gate_shut(), "nothing solid is in the open gateway");
            IG_CHECK(walk_through(), "the player walks through the open gate (y %.0f)", (double)ig_player().y);
        }
    }
    IG_CHECK(ig_approach(BACK_LEVER), "the lever beyond the gate %08X is offered (\"%s\")", BACK_LEVER, ig_prompt().c_str());
}

static void trial(const char *what, u32 ref, IgArm with, f32 dist, int blows, bool until_hit) {
    OskActorState s;
    if (!osk_actors_get_loaded(ref, &s)) { IG_CHECK(false, "%s: %08X is not loaded", what, ref); return; }
    const IgFight f = ig_fight(ref, with, dist, blows, until_hit);
    IG_CHECK(f.hit, "%s hurts %s %08X (health %.0f -> %.0f in %d)", what, osk_quest_ref_name(ig_qs(), ref), ref, (double)f.before, (double)f.after, f.blows);
    if (f.dead) ig_note("  %08X is dead", ref);
}
static u32 living(const char *name, IgV3 near, u32 but = 0) { // the nearest one called so that is alive
    u32 best = 0;
    f32 d = 1e9f;
    for (const OskActorState &a : ig_actors()) {
        const f32 l = ig_dist({a.pos[0], a.pos[1], a.pos[2]}, near);
        if (!a.dead && a.ref_id != but && !osk_actors_is_dead(a.ref_id) && l < d && std::strstr(osk_quest_ref_name(ig_qs(), a.ref_id), name)) best = a.ref_id, d = l;
    }
    return best;
}
static u32 s_killed;
static void fights() {
    ig_console("player.setav health 4000");
    ig_console("player.setav magicka 3000");
    ig_console("player.setav stamina 1000");
    ig_arm(IG_SWORD);
    trial("the iron sword", 0x39FE4, IG_SWORD, 85.f, 24, false);
    IG_CHECK(osk_actors_is_dead(0x39FE4), "the bandit dies of it");
    ig_arm(IG_BOW);
    const s32 arrows = osk_inv_count(osk_inv_player(), 0x1397D);
    trial("an arrow", 0x39FE2, IG_BOW, 300.f, 9, true);
    IG_CHECK(osk_inv_count(osk_inv_player(), 0x1397D) < arrows, "arrows are used up (%d -> %d)", arrows, osk_inv_count(osk_inv_player(), 0x1397D));
    ig_arm(IG_SPELL, 0x12FCD);
    // Step into the spider chamber's ambush trigger (2340, -3000, -1770) so the Wounded Frostbite Spider (0003A1E1)
    // drops from its ceiling ambush onto the cavern floor before fighting it.
    {
        OskActorState sp{};
        if (osk_actors_get_loaded(0x3A1E1, &sp) && sp.pos[2] > -1700.f) {
            ig_stand({2340.f, -3000.f, -1770.f}, 0.f);
            ig_until(360, [] { OskActorState s{}; return osk_actors_get_loaded(0x3A1E1, &s) && s.pos[2] < -1700.f; });
        }
    }
    const f32 mp = osk_app_combat_info()->av[1];
    trial("Flames", 0x3A1E1, IG_SPELL, 190.f, 8, true);
    IG_CHECK(osk_app_combat_info()->av[1] < mp, "Flames costs magicka (%.0f -> %.0f)", (double)mp, (double)osk_app_combat_info()->av[1]);
    trial("Flames", 0x383EC, IG_SPELL, 170.f, 8, true);
    osk_quest_set_word_state(ig_qs(), 0x13E22, 3); // Fus, learned and unlocked
    ig_arm(IG_SHOUT, 0x13E07);
    const u32 shouts = app_magic_state()->shouts;
    OskActorState a{}, b{};
    const u32 foe = living("Draugr", {8657.f, -5215.f, -2054.f});
    osk_actors_get_loaded(foe, &a);
    trial("Unrelenting Force", foe, IG_SHOUT, 170.f, 4, true);
    IG_CHECK(app_magic_state()->shouts > shouts, "SQUARE held shouts (%u)", app_magic_state()->shouts - shouts);
    osk_actors_get_loaded(foe, &b);
    ig_note("%08X was pushed %.0f units", foe, (double)std::hypot(a.pos[0] - b.pos[0], a.pos[1] - b.pos[1]));
    s_killed = living("Draugr", {8657.f, -5215.f, -2054.f});
    if (ig_health(s_killed) > 100.f) { // (levelled: now and then it is a Deathlord)
        char line[40];
        std::snprintf(line, sizeof line, "prid %08x", s_killed);
        ig_console(line);
        ig_console("setav health 50");
        ig_console("prid");
    }
    ig_arm(IG_SWORD);
    trial("the sword", s_killed, IG_SWORD, 90.f, 60, false);
    IG_CHECK(osk_actors_is_dead(s_killed), "the draugr dies");
    IG_CHECK(ig_health(IG_PLAYER) < 0.f || osk_app_combat_info()->hits_taken > 0 || osk_app_combat_info()->av[0] < 4000.f, "they strike back (health %.0f)", (double)osk_app_combat_info()->av[0]);
    ig_lower();

    // the body is searched, once nobody stands over it (then he is the one the crosshair is on; the spider comes down here)
    for (const char *who : {"Draugr", "Spider"})
        for (u32 o; (o = living(who, {8822.f, -5240.f, -2048.f})) != 0;) {
            OskActorState at{};
            if (!osk_actors_get(o, &at) || ig_dist({at.pos[0], at.pos[1], at.pos[2]}, {8822.f, -5240.f, -2048.f}) > 1500.f) break;
            char line[48];
            std::snprintf(line, sizeof line, "prid %08x", o);
            ig_console(line), ig_console("kill"), ig_console("prid"), ig_idle(5);
            if (!osk_actors_is_dead(o)) break;
        }
    OskActorState d{};
    if (osk_actors_get(s_killed, &d) && d.loaded) {
        bool on = false;
        for (int k = 0; k < 16 && !on; k++) {
            const f32 h = (f32)k * (f32)M_PI / 4.f;
            osk_actors_get(s_killed, &d); // (it is still falling)
            const f32 off = k < 8 ? 90.f : 60.f;
            ig_stand({d.pos[0] - std::sin(h) * off, d.pos[1] - std::cos(h) * off, d.pos[2] + 10.f}, h);
            for (int up = 10; up <= 40 && !on; up += 15) on = ig_aim({d.pos[0], d.pos[1], d.pos[2] + (f32)up}, 30) == s_killed; // (its middle may lie a little under the floor)
        }
        if (!on) ig_note("it lies at (%.0f %.0f %.0f), the player at (%.0f %.0f %.0f)", (double)d.pos[0], (double)d.pos[1], (double)d.pos[2], (double)ig_player().x, (double)ig_player().y, (double)ig_player().z);
        IG_CHECK(on && osk_app_item_info()->target_type == OSK_WTARGET_CORPSE, "the dead draugr can be searched (\"%s\")", ig_prompt().c_str());
        if (on) {
            ig_press(OSK_BTN_CROSS, 30);
            IG_CHECK(osk_ui_screen() == OSK_UI_CONTAINER, "searching it opens the container menu (screen %d)", (int)osk_ui_screen());
            OskInventory *loot = osk_loot_open(s_killed, d.npc_id, OSK_CONT_KIND_CORPSE);
            s32 had = 0, has = 0;
            for (u32 i = 0; loot && i < loot->n; i++) had += loot->s[i].count;
            ig_press(OSK_BTN_TRIANGLE, 20); // take all
            if (osk_ui_screen() == OSK_UI_CONTAINER) ig_press(OSK_BTN_CROSS, 20);
            loot = osk_loot_open(s_killed, d.npc_id, OSK_CONT_KIND_CORPSE);
            for (u32 i = 0; loot && i < loot->n; i++) has += loot->s[i].count;
            IG_CHECK(!had || has < had, "its things can be taken (%d -> %d)", had, has);
        }
        ig_menus_close();
    }
}

// Pressure plate, chains and their portcullis: what hangs on an activate parent (XAPR) with its delay
static void plate_and_chains() {
    static const u32 CHAINS[2] = {0xC3B27, 0xC3B29}, PORTCULLIS = 0x2AD21;
    IG_CHECK(osk_quest_parent_only(ig_qs(), PORTCULLIS) == 1, "the portcullis %08X is Parent Activate Only", PORTCULLIS);
    bool pulled = false;
    for (u32 c : CHAINS)
        if (!pulled && ig_approach(c)) {
            IG_CHECK(true, "the crosshair offers the pull chain %08X (\"%s\")", c, ig_prompt().c_str());
            ig_press(OSK_BTN_CROSS, 20);
            IG_CHECK(ig_var(PORTCULLIS, "isOpen") <= 0, "the portcullis waits for its parent's delay (1.5 s)");
            IG_CHECK(ig_until(240, [] { return ig_var(PORTCULLIS, "isOpen") == 1; }), "then the chain has opened it");
            pulled = true;
        }
    IG_CHECK(pulled, "a pull chain of the portcullis can be reached");
    ig_console("player.setav health 4000");
    ig_stand({8589.f - 120.f, -5338.f, -2046.f}, (f32)M_PI / 2.f);
    const u64 events = ig_script_stats().events_dispatched;
    ig_walk_to({8589.f + 100.f, -5338.f, -2046.f}, 30.f, 60);
    ig_idle(60);
    ig_note("over the pressure plate 000567F2: %llu script events, health %.0f", (unsigned long long)(ig_script_stats().events_dispatched - events), (double)osk_app_combat_info()->av[0]);
}

// ---------------------------------------------------------------- the sanctum
static u32 look_over(u32 want, IgV3 mid, f32 back, f32 heading) { // the rings of a puzzle door lie in each other
    ig_stand({mid.x - std::sin(heading) * back, mid.y - std::cos(heading) * back, mid.z + 8.f}, heading);
    for (f32 up = 20.f; up < 330.f; up += 9.f)
        if (ig_aim({mid.x, mid.y, mid.z + up}, 12) == want) return want;
    return 0;
}
static void sanctum() {
    IG_CHECK(ig_travel(0, SANCTUM, {7173.f, 1250.f, -620.f}, -1.57f), "Bleak Falls Sanctum (cell %08X) loads", SANCTUM);
    ig_idle(60);
    ig_console("player.setav health 4000");
    { // who lies in ambush lies still until then
        OskActorState b0{}, b1{};
        const int l0 = osk_actors_get_loaded(0x9BCD6, &b0);
        ig_idle(600);
        const int l1 = osk_actors_get_loaded(0x9BCD6, &b1);
        const f32 off = (f32)std::hypot(b1.pos[0] + 7227.82f, b1.pos[1] + 615.23f); // coffin furniture 000480B7 pos
        IG_CHECK(l0 && l1, "the boss draugr 0009BCD6 is in the cell");
        IG_GAP("ambush-wanders", off < 60.f && !b1.moving, "the boss draugr 0009BCD6 lies in its coffin (furniture 000480B7) until the player is in the box 000493B7 (masterAmbushScript sets Variable01; its first package waits for that). Seen: %.0f units away from it, %s, rests %d, package %08X, 20 s after the cell loaded and nobody near", (double)off, b1.moving ? "walking about" : "standing", b1.rests, osk_quest_ai_current_package(ig_qs(), 0x9BCD6));
    }
    // the blades swing when the box before them is walked into, and hurt
    static const u32 BLADES[3] = {0x236E3, 0x236E7, 0x236EA};
    ig_stand({5900.f, 2613.f, -680.f}, -1.57f);
    ig_walk_to({5560.f, 2613.f, -680.f}, 30.f, 90);
    OskAppPropAnim pa{};
    int swinging = 0;
    ig_until(120, [&] { swinging = 0; for (u32 b : BLADES) swinging += osk_app_prop_anim(b, &pa); return swinging == 3; });
    IG_CHECK(swinging == 3, "walking into the trigger box 0004E42B starts the three blades (%d)", swinging);
    const f32 hp = osk_app_combat_info()->av[0];
    f32 low_hp = hp;
    // Into the path of the middle one and there for a whole swing (2.3 s): the blades swing in step, out of a slot in the
    // floor to one side and back, so who walks through between two swings (most of the time they are up) is not touched,
    // and the walk used to end at y 1600, 64 units past the last blade, out of reach of them all.
    ig_stand({4608.f, 1880.f, -632.f}, (f32)M_PI);
    for (int i = 0; i < 120; i++) {
        ig_walk_to({4608.f, 1792.f, -632.f}, 6.f, 1);
        low_hp = std::min(low_hp, osk_app_combat_info()->av[0]);
    }
    for (int i = 0; i < 180; i++) { ig_idle(1); low_hp = std::min(low_hp, osk_app_combat_info()->av[0]); }
    IG_GAP("blade-traps", low_hp < hp - 5.f, "the swinging blades 000236E3 .. EA cut who walks through them (OnTrapHitStart); seen: health %.0f -> min %.0f", (double)hp, (double)low_hp);

    // the claw's door: three rings, and the claw in the keyhole
    static const auto past_door = [](f32 h) { // how far the stick alone brings the player beyond the puzzle door
        const IgV3 d = {128.f, -320.f, -256.f};
        ig_stand({d.x - std::sin(h) * 150.f, d.y - std::cos(h) * 150.f, d.z + 8.f}, h);
        ig_walk_to({d.x + std::sin(h) * 220.f, d.y + std::cos(h) * 220.f, d.z}, 50.f, 120);
        return (ig_player().x - d.x) * std::sin(h) + (ig_player().y - d.y) * std::cos(h);
    };
    static const u32 RING[3] = {0x4E2BA, 0x4E2BB, 0x4E2BC}, HOLE = 0x4E2B9, DOOR = 0x4E2B8, CLAW = 0x39647;
    const IgV3 door = {128.f, -320.f, -256.f};
    f32 side = 0.f;
    u32 seen = 0;
    for (f32 h : {-(f32)M_PI / 2.f, (f32)M_PI / 2.f, 0.f, (f32)M_PI})
        if (!seen) seen = look_over(HOLE, door, 150.f, h), side = h;
    IG_CHECK(seen == HOLE, "the keyhole %08X of the puzzle door is offered (\"%s\")", HOLE, ig_prompt().c_str());
    for (u32 r : RING) {
        const int turns = (ig_var(r, "solveState") - ig_var(r, "initialState") + 3) % 3;
        for (int t = 0; t < turns; t++) {
            const bool on = look_over(r, door, 150.f, side) == r;
            IG_CHECK(on, "ring %08X is offered (\"%s\")", r, ig_prompt().c_str());
            if (!on) break;
            ig_press(OSK_BTN_CROSS, 3);
            ig_until(150, [&] { return !osk_app_prop_anim(r, &pa); });
            ig_idle(6);
        }
    }
    IG_CHECK(ig_var(HOLE, "numRingsSolved") == 3, "the three rings are right (%d)", ig_var(HOLE, "numRingsSolved"));
    IG_CHECK(past_door(side) < 0.f, "the shut puzzle door holds the player");
    if (look_over(HOLE, door, 150.f, side)) ig_press(OSK_BTN_CROSS, 30);
    IG_CHECK(ig_var(HOLE, "doorOpened") <= 0, "without the claw the keyhole does nothing");
    for (int i = 0; i < 3 && osk_ui_box_active(); i++) ig_box_answer(0);
    ig_menus_close();
    osk_inv_add(osk_inv_player(), CLAW, 1, 0);
    const int stage = osk_quest_get_stage(ig_qs(), 0x39645);
    if (look_over(HOLE, door, 150.f, side)) ig_press(OSK_BTN_CROSS, 30);
    IG_CHECK(ig_until(900, [] { return ig_var(HOLE, "puzzleSolved") == 1; }), "with the Golden Claw the door knows it");
    ig_idle(600);
    ig_note("puzzle door %08X: opened %d, MS13 stage %d -> %d", DOOR, ig_var(HOLE, "doorOpened"), stage, osk_quest_get_stage(ig_qs(), 0x39645));
    const f32 past = past_door(side);
    IG_CHECK(past > 60.f, "the player walks through the open puzzle door (%.0f beyond it)", (double)past);

    // the word wall
    IG_CHECK(!(osk_quest_word_state(ig_qs(), 0x13E23) & 1u), "Ro, the second word, is not known");
    ig_stand({-7300.f, -420.f, 610.f}, -0.9f);
    ig_walk_to({-7700.f, 10.f, 600.f}, 10.f, 200); // (the wall's script wants him within 300 units of it)
    // (he may know Fus from before, so the quest tells: the wall's script sets stage 60 right after teaching the word)
    const bool learned = ig_until(1200, [] { return osk_quest_get_stage(ig_qs(), 0x39645) >= 60; });
    IG_CHECK(learned && (osk_quest_word_state(ig_qs(), 0x13E22) & 1u), "at the word wall 000709D1 the player learns Fus (%u, MS13 stage %d; at %.0f %.0f %.0f)",
             osk_quest_word_state(ig_qs(), 0x13E22), osk_quest_get_stage(ig_qs(), 0x39645), (double)ig_player().x, (double)ig_player().y, (double)ig_player().z);
    static const u32 BOSS = 0x9BCD6, BOX = 0x493B7;
    OskActorState bs{};
    const int there = osk_actors_get_loaded(BOSS, &bs);
    ig_note("boss %08X loaded %d dead %d rests %d at %.0f %.0f %.0f; enable %d; box %08X placed %d; parent-only %d", BOSS, there, bs.dead, bs.rests, (double)bs.pos[0], (double)bs.pos[1],
            (double)bs.pos[2], osk_quest_ref_enable_state(ig_qs(), BOSS), BOX, ig_ref(BOX, nullptr), osk_quest_parent_only(ig_qs(), BOSS));
    const IgV3 bed = {bs.pos[0], bs.pos[1], bs.pos[2]};
    ig_walk_to({-7488.f, -107.f, 560.f}, 15.f, 300); // walk away from the Word Wall into trigger box 000493B7
    ig_note("in the box: %.0f %.0f %.0f", (double)ig_player().x, (double)ig_player().y, (double)ig_player().z);
    const bool fights_ = ig_until(900, [&] { return osk_actors_get_loaded(BOSS, &bs) && bs.combat; });
    const bool up = fights_ || ig_dist(bed, {bs.pos[0], bs.pos[1], bs.pos[2]}) > 80.f;
    f32 aggr = -1.f;
    osk_quest_actor_value(ig_qs(), BOSS, 0, 0, &aggr);
    ig_note("boss after 30 s more: combat %d at %.0f %.0f %.0f, aggression %.0f, hostile %d, player %.0f away", bs.combat, (double)bs.pos[0], (double)bs.pos[1], (double)bs.pos[2], (double)aggr,
            osk_quest_actor_hostile(ig_qs(), BOSS), (double)ig_dist(ig_player(), {bs.pos[0], bs.pos[1], bs.pos[2]}));
    IG_CHECK(fights_, "the boss goes for the player");
    IG_CHECK(up, "the boss draugr %08X comes out of its sarcophagus and fights (its XAPR parent is the box %08X; masterAmbushScript)", BOSS, BOX);
}

static void save_and_load() {
    const IgV3 at = ig_player();
    const s32 gold = osk_inv_count(osk_inv_player(), OSK_FORM_GOLD);
    const u32 items = osk_inv_player()->n;
    const std::vector<u8> img = ig_save();
    IG_CHECK(img.size() > 1000, "saving in the dungeon (%zu bytes)", img.size());
    IG_CHECK(ig_travel(IG_TAMRIEL, 0, {23260.f, -44476.f, -8.f}, 2.3f), "away to Riverwood");
    osk_inv_add(osk_inv_player(), OSK_FORM_GOLD, 777, 0);
    const u32 done = ig_frame()->transitions_done;
    IG_CHECK(osk_app_load_state(img.data(), (u32)img.size()) == OSK_OK, "the save loads");
    IG_CHECK(ig_settle(done), "and the place it was made in comes back");
    ig_idle(60);
    IG_CHECK(ig_frame()->interior && ig_frame()->location_form == TEMPLE, "in the temple (%08X)", ig_frame()->location_form);
    IG_CHECK(ig_dist(at, ig_player()) < 120.f, "where the player stood (%.0f off)", (double)ig_dist(at, ig_player()));
    IG_CHECK(osk_inv_count(osk_inv_player(), OSK_FORM_GOLD) == gold && osk_inv_player()->n == items, "with what the player had");
    IG_CHECK(osk_actors_is_dead(0x39FE4) && osk_actors_is_dead(s_killed), "the dead are dead");
    IG_CHECK(ig_var(GATE, "isOpen") == 1 && ig_var(LEVER, "puzzleSolved") == 1, "the scripts remember the solved puzzle (isOpen %d, solved %d)", ig_var(GATE, "isOpen"), ig_var(LEVER, "puzzleSolved"));
    if (opened_) IG_CHECK(!gate_shut(), "the gate is still open to walk through");
}

// Karthspire's cave (MQ203), a world of its own, on the way to Sky Haven Temple: three pillars let a bridge down, a chain
// behind the plates the next two. The pillars show their first symbols (1, 3, 2) when one comes near, and every turn counts.
static void karthspire() {
    static const u32 PILLAR[3] = {0x8E900, 0x8E901, 0x8E902}, BRIDGE = 0x4EFBA, CHAIN = 0x511A4, NEXT[2] = {0x4E862, 0x4E863};
    IG_CHECK(ig_travel(0x35699, 0, {133471.f, -1938.f, 2344.f}, 4.7f), "Karthspire's cave loads");
    ig_idle(240);
    const auto symbol = [](u32 ref) { // the state its script is in: "position02" is the one asked for
        OskScriptVM *vm = osk_quest_app_vm();
        const OskScriptInst in = vm ? osk_script_instance_find(vm, ref, 0, osk_script_name(vm, "dunKarthspirePillarPuzzle")) : 0;
        const std::string st = in ? osk_script_name_str(vm, osk_script_instance_state(vm, in)) : "";
        return st.size() == 10 && !st.compare(0, 9, "position0") ? st[9] - '0' : 0;
    };
    IG_CHECK(symbol(PILLAR[0]) == 1 && symbol(PILLAR[1]) == 3 && symbol(PILLAR[2]) == 2, "the pillars show 1, 3, 2 before anybody touches them (%d %d %d)", symbol(PILLAR[0]), symbol(PILLAR[1]), symbol(PILLAR[2]));
    IG_CHECK(osk_quest_door_open(ig_qs(), BRIDGE), "the bridge is up");
    static const int turn[3] = {0, 1, 1};
    for (int k : turn) {
        const int was = symbol(PILLAR[k]);
        IG_CHECK(ig_approach(PILLAR[k]), "pillar %d is offered (\"%s\")", k + 1, ig_prompt().c_str());
        ig_press(OSK_BTN_CROSS, 4);
        ig_until(300, [&] { const int now = symbol(PILLAR[k]); return now && now != was; });
        IG_CHECK(symbol(PILLAR[k]) == was % 3 + 1, "one press turns it from %d to %d", was, symbol(PILLAR[k]));
    }
    ig_until(300, [&] { return !osk_quest_door_open(ig_qs(), BRIDGE); });
    IG_CHECK(!osk_quest_door_open(ig_qs(), BRIDGE), "the right symbols let the bridge down");
    ig_idle(240);
    ig_stand({133139.f, -2350.f, 2380.f}, 3.14f);
    ig_idle(60);
    IG_CHECK(ig_player().z > 2300.f, "it carries the player (z %.0f; the ground is at 2030)", (double)ig_player().z);
    ig_stand({131960.f, -3440.f, 2580.f}, 4.7f);
    ig_idle(30);
    IG_CHECK(ig_approach(CHAIN), "the chain behind the plates is offered (\"%s\")", ig_prompt().c_str());
    ig_press(OSK_BTN_CROSS, 4);
    ig_until(300, [&] { return !osk_quest_door_open(ig_qs(), NEXT[0]) && !osk_quest_door_open(ig_qs(), NEXT[1]); });
    IG_CHECK(!osk_quest_door_open(ig_qs(), NEXT[0]) && !osk_quest_door_open(ig_qs(), NEXT[1]), "it lets the next two bridges down");
}
// The Golden Claw's door by itself: what a player may do around it as it sinks (18 s), and a save made at any time.
static void claw_door() {
    static const u32 RING[3] = {0x4E2BA, 0x4E2BB, 0x4E2BC}, HOLE = 0x4E2B9, DOOR = 0x4E2B8, CLAW = 0x39647;
    static const IgV3 door = {128.f, -320.f, -256.f};
    static const f32 side = -(f32)M_PI / 2.f;
    const auto down = [&](const char *when) { // every part of it as far down as the base, and the way free
        f32 m[12] = {0}, least = 1e9f;
        for (u32 r : {DOOR, HOLE, RING[0], RING[1], RING[2]}) {
            OskWorldPropState st{};
            const f32 z = osk_world_ref_matrix(r, m) ? m[11] : 1e9f;
            const bool open = osk_world_prop_state(r, &st) && st.anim && !strncasecmp(st.anim, "Open", 4) && st.time >= st.duration;
            if (!open) ig_note("%08X stands at z %.0f in \"%s\"", r, (double)z, st.anim ? st.anim : "");
            least = std::min(least, open ? 1.f : 0.f);
        }
        u32 offered = 0;
        for (f32 back : {150.f, -150.f}) { // from before it and from behind it
            const f32 h = back > 0.f ? side : side + (f32)M_PI;
            ig_stand({door.x - std::sin(side) * back, door.y - std::cos(side) * back, door.z + 8.f}, h);
            for (f32 up = 20.f; up < 330.f; up += 18.f) {
                const u32 at = ig_aim({door.x, door.y, door.z + up}, 12);
                for (u32 r : {DOOR, HOLE, RING[0], RING[1], RING[2]})
                    if (at == r) offered = r;
            }
        }
        IG_CHECK(!offered, "%s: nothing of it is offered any more (%08X)", when, offered);
        ig_stand({278.f, -320.f, -248.f}, side);
        ig_walk_to({-100.f, -320.f, -256.f}, 50.f, 160);
        IG_CHECK(least > 0.f && ig_player().x < 60.f, "%s: the whole door is down, and one walks through (to x %.0f)", when, (double)ig_player().x);
    };
    const auto enter = [&] { return ig_travel(0, SANCTUM, {278.f, -320.f, -240.f}, side); };
    IG_CHECK(enter(), "the sanctum loads with its door shut");
    ig_idle(120);
    osk_inv_add(osk_inv_player(), CLAW, 1, 0);
    const auto load = [&](const std::vector<u8> &img) {
        const u32 done = ig_frame()->transitions_done;
        IG_CHECK(osk_app_load_state(img.data(), (u32)img.size()) == OSK_OK && ig_settle(done), "the save loads");
        ig_idle(120);
    };
    const auto press = [&](u32 r) {
        const bool on = look_over(r, door, 150.f, side) == r;
        if (on) ig_press(OSK_BTN_CROSS, 3);
        return on;
    };
    const auto empty = [&](const char *when) { // the lock, and no claw in it
        u32 gone = 0;
        const u32 parts = osk_app_test_prop(HOLE, nullptr, &gone, nullptr);
        IG_CHECK(parts == 2 && gone == 1, "%s: no claw is in the keyhole (%u parts, %u not to be seen)", when, parts, gone);
    };
    const auto open = [&] {
        empty("before it is used");
        IG_CHECK(press(HOLE), "the keyhole is offered");
        static f32 m[OSK_PROP_TRACKS][12];
        f32 turn = 0.f, apart = 0.f;
        u32 seen = 0;
        IG_CHECK(ig_until(900, [&] {
            u32 gone = 0;
            if (osk_app_test_prop(HOLE, nullptr, &gone, m) == 2 && !gone) {
                seen++, turn = std::max(turn, std::fabs(m[0][6]));
                for (int i = 0; i < 12; i++) if (i % 4 != 3) apart = std::max(apart, std::fabs(m[0][i] - m[1][i]));
            }
            return ig_var(0x4E2B9, "puzzleSolved") == 1;
        }), "the claw turns");
        IG_CHECK(seen > 60 && turn > .2f && apart < .02f, "the claw is seen in the lock and both turn together (%u frames, sine %.2f, %.3f apart)", seen, (double)turn, (double)apart);
        ig_idle(30), empty("once it has turned");
    };
    OskAppPropAnim pa{};
    for (u32 r : RING)
        for (int t = (ig_var(r, "solveState") - ig_var(r, "initialState") + 3) % 3; t > 0; t--) {
            IG_CHECK(press(r), "ring %08X is offered", r);
            ig_until(300, [&] { return !osk_app_prop_anim(r, &pa); });
            ig_idle(30);
        }
    const std::vector<u8> solved = ig_save();
    open(), ig_idle(60);
    const std::vector<u8> sinking = ig_save();
    for (u32 r : RING) press(r); // its graph hears nothing after "Open"
    ig_idle(1000), down("rings pressed while it sank");
    const std::vector<u8> opened = ig_save();
    load(sinking), empty("saved while it sank"), down("saved while it sank");
    load(opened), down("saved once open");
    load(solved);
    open(), ig_idle(1000), down("saved with the rings right");
    for (u32 r : RING) { // 1.0 let them turn: they came back up for good
        osk_world_prop_clear(r);
        ig_idle(30);
        IG_CHECK(press(r), "ring %08X stands in the way", r);
        ig_idle(160);
    }
    const std::vector<u8> stuck = ig_save();
    ig_walk_to({-100.f, -320.f, -256.f}, 50.f, 160);
    IG_CHECK(ig_player().x > 128.f, "as a 1.0 save may have it, the rings hold the player");
    load(stuck), down("a save of 1.0 whose rings came back up");
}
// Placed things that stand in for one from a levelled list: they are something, look like it and stay it; the soul gem of a
// magic trap is one of them, and without it the trap does nothing.
static void stand_ins() {
    static const u32 TRAPS = 0x243DF, TRAP = 0x7E552, GEM = 0xE606E, POTIONS = 0x27D1C;
    IG_CHECK(ig_travel(0, TRAPS, {7712.f, -900.f, -120.f}, 0.f), "the cell of magic traps loads");
    ig_idle(120);
    IgV3 at{};
    const OskWorldCell *c = nullptr;
    u32 i = 0;
    const u32 gem = osk_stand_in_known(GEM);
    OskItemInfo it{};
    IG_CHECK(gem && osk_items_get(gem, &it), "the gem of the trap is one of its list (%08X %s)", gem, it.name ? it.name : "");
    IG_CHECK(ig_ref(GEM, &at, &c, &i) && c->refs[i].mesh_index != 0xFFFFu && !(c->refs[i].flags & OSK_REFF_SPHERE_ESTIMATED), "it is there with a model (sphere %.1f)", c ? (double)c->refs[i].sphere[3] : -1.);
    IG_CHECK(ig_var(TRAP, "gemTested_var") == 1 || ig_var(TRAP, "::gemTested_var") == 1, "the trap has looked at its gem");
    const f32 hp = osk_app_combat_info()->av[0];
    f32 low = hp;
    osk_quest_activate(ig_qs(), TRAP, OSK_FORM_PLAYER);
    for (int k = 0; k < 300; k++) ig_idle(1), low = std::min(low, osk_app_combat_info()->av[0]);
    IG_CHECK(low < hp - 1.f, "the trap casts at who stands before it (health %.0f -> %.0f)", (double)hp, (double)low);

    ig_console("player.resethealth");
    IG_CHECK(ig_approach(GEM), "the gem over the trap is offered (\"%s\")", ig_prompt().c_str());
    ig_press(OSK_BTN_CROSS, 60);
    IG_CHECK(osk_inv_count(osk_inv_player(), gem) == 1 && ig_var(TRAP, "::trapDisarmed_var") == 1, "taking it disarms the trap (%d carried, disarmed %d)", osk_inv_count(osk_inv_player(), gem), ig_var(TRAP, "::trapDisarmed_var"));
    // whatever any of them can turn out to be has a model in the data
    u32 lists = 0, things = 0, bare = 0;
    const OskRecTableHeader *h = (const OskRecTableHeader *)osk_quest_app_table(OSK_FOURCC('X', 'L', 'I', 'B'));
    for (u32 k = 0; h && k < h->count; k++) {
        const OskRecStandIn *row = (const OskRecStandIn *)((const u8 *)h + h->rows_offset) + k;
        if (!row->list) continue;
        lists++;
        for (u32 level : {1u, 8u, 20u, 50u})
            for (u32 t = 0; t < 12; t++) {
                OskInvStack st[16];
                OskInventory got;
                u32 seed = k * 7919u + t * 104729u + level;
                osk_inv_init(&got, st, 16);
                osk_loot_resolve_lvli(row->list, 1, &seed, level, &got);
                if (!got.n) continue;
                things++;
                if (osk_items_get(st[0].form, &it) && it.model_key && osk_assets_find(it.model_key, nullptr)) continue;
                if (bare++ < 8) ig_note("list %08X can give %08X %s, which has no model", row->list, st[0].form, it.name ? it.name : "?");
            }
    }
    IG_CHECK(lists > 2000 && !bare, "%u lists, %u rolls: %u without a model", lists, things, bare);

    IG_CHECK(ig_travel(0, POTIONS, {8560.f, 2300.f, 1360.f}, 0.f), "a cell with placed potions loads");
    ig_idle(120);
    u32 n = 0, seen = 0, empty = 0, ref = 0, form = 0;
    IgV3 there{};
    c = nullptr;
    if (ig_ref(0xF8B47, &there, &c, &i))
        for (u32 k = 0; k < c->ref_count; k++) {
            u32 item = 0;
            if (!osk_stand_in(c->refs[k].form_id, &item)) continue;
            n++;
            if (!item) { empty++; continue; }
            const bool ok = c->refs[k].mesh_index != 0xFFFFu && c->refs[k].base_form_id == item;
            seen += ok;
            ig_note("%08X is %08X %s, mesh %u", c->refs[k].form_id, item, osk_items_get(item, &it) && it.name ? it.name : "?", c->refs[k].mesh_index);
        }
    IG_CHECK(n && seen + empty == n, "%u stand-ins: %u are things with a model, %u gave nothing", n, seen, empty);
    for (u32 r : {0xF8B47u, 0xF8B45u})
        if (!ref && osk_stand_in_known(r)) ref = r, form = osk_stand_in_known(r);
    if (!ref) return;
    const std::vector<u8> img = ig_save();
    const s32 had = osk_inv_count(osk_inv_player(), form);
    IG_CHECK(ig_approach(ref), "%08X is offered (\"%s\")", ref, ig_prompt().c_str());
    ig_press(OSK_BTN_CROSS, 30);
    IG_CHECK(osk_inv_count(osk_inv_player(), form) == had + 1, "and taken (%d -> %d)", had, osk_inv_count(osk_inv_player(), form));
    const u32 done = ig_frame()->transitions_done;
    IG_CHECK(ig_travel(0, TRAPS, {7712.f, -900.f, -120.f}, 0.f), "away");
    IG_CHECK(osk_app_load_state(img.data(), (u32)img.size()) == OSK_OK && ig_settle(done + 1), "the save from before loads");
    ig_idle(60);
    IG_CHECK(osk_stand_in_known(ref) == form && ig_ref(ref, &there), "it is there again, and the same (%08X)", osk_stand_in_known(ref));
}
// A place that was cleared out: as it was left for ten days (thirty once its bosses are dead), then as new (quest_reset.c)
static void pass_days(int days) {
    for (int i = 0; i < days * 24; i++) {
        osk_app_hour_passes(0, i == 0, i == days * 24 - 1);
        ig_idle(2);
    }
}
// Every claw door of the game, opened and left alone in every way a player does: saved there and loaded, gone and come back, saved
// elsewhere and come back, and when the place is made new. Open it stays open; if it is up its lock takes the claw (#264: up, and
// the lock would hear no more).
static void claw_doors() {
    struct Door { const char *name; u32 cell; IgV3 at; u32 hole, base, ring[3], claw; };
    static const Door k[] = {
        {"Dead Men's Respite", 0x1529D, {-496, 208, -1136}, 0x4B03C, 0x4B03D, {0x4B03B, 0x4B03A, 0x4B039}, 0x4B56C},
        {"Bleak Falls Barrow", 0x371DD, {128, -320, -256}, 0x4E2B9, 0x4E2B8, {0x4E2BA, 0x4E2BB, 0x4E2BC}, 0x39647},
        {"Korvanjund", 0x2954D, {0, 3648, -672}, 0x5AF4E, 0x5AF4F, {0x5AF4D, 0x5AF4C, 0x5AF4B}, 0x5AF48},
        {"Shroud Hearth Barrow", 0x6CCBB, {-2784, 6384, -1696}, 0x6F028, 0x6F024, {0x6F025, 0x6F026, 0x6F027}, 0x663D7},
        {"Forelhost", 0x22F52, {1344, 2560, 1760}, 0x7C25C, 0x7C25D, {0x7C259, 0x7C25A, 0x7C25B}, 0x7C260},
        {"Valthume", 0x336FB, {-1216, -4736, 6784}, 0x8CDF7, 0x8CDF8, {0x8CDF4, 0x8CDF5, 0x8CDF6}, 0x8CDFA},
        {"Skuldafn", 0xA73F4, {4000, 14208, 1824}, 0xAB36C, 0xAB370, {0xAB36F, 0xAB36E, 0xAB36D}, 0xAB375},
        {"Yngol Barrow", 0x151F5, {6317, -2182, -634}, 0xB638A, 0xB6389, {0xB6386, 0xB6387, 0xB6388}, 0xB634C},
        {"Folgunthur", 0x15280, {-2928, 8160, -1072}, 0xAD5A9, 0xAD5A5, {0xAD5A6, 0xAD5A7, 0xAD5A8}, 0xAB7BB},
    };
    const char *one = std::getenv("OSK_CLAW"); // part of a name; empty: every one (a minute each)
    if (!one) one = "Korvanjund";
    OskAppPropAnim pa{};
    for (const Door &d : k) {
        if (!std::strstr(d.name, one)) continue;
        const auto up = [&](const char *when) { // which of its parts are not down
            u32 n = 0;
            for (u32 r : {d.base, d.hole, d.ring[0], d.ring[1], d.ring[2]}) {
                OskWorldPropState st{};
                const bool open = osk_world_prop_state(r, &st) && st.anim && !strncasecmp(st.anim, "Open", 4) && st.time >= st.duration;
                if (!open) n++, ig_note("%s, %s: %08X is in \"%s\" %.1f of %.1f", d.name, when, r, st.anim ? st.anim : "", (double)st.time, (double)st.duration);
            }
            return n;
        };
        const auto load = [&](const std::vector<u8> &img) {
            const u32 done = ig_frame()->transitions_done;
            IG_CHECK(osk_app_load_state(img.data(), (u32)img.size()) == OSK_OK && ig_settle(done), "the save loads");
            ig_idle(150);
        };
        const auto there = [&] { IG_CHECK(ig_travel(0, d.cell, {d.at.x, d.at.y, d.at.z + 340.f}, 0.f), "%s loads", d.name); ig_idle(150); };
        const auto away = [&] { IG_CHECK(ig_travel(IG_TAMRIEL, 0, {23260.f, -44476.f, -8.f}, 2.3f), "away from %s", d.name); ig_idle(60); };
        const auto turn = [&] {
            for (u32 r : d.ring)
                for (int t = 0; t < 3 && ig_var(r, "ringSolved") != 1; t++) {
                    osk_quest_activate(ig_qs(), r, OSK_FORM_PLAYER);
                    ig_idle(4), ig_until(400, [&] { return !osk_app_prop_anim(r, &pa); }), ig_idle(20);
                }
        };
        const auto open = [&](const char *when) {
            osk_quest_activate(ig_qs(), d.hole, OSK_FORM_PLAYER);
            IG_CHECK(ig_until(900, [&] { return ig_var(d.hole, "puzzleSolved") == 1; }), "%s, %s: the claw opens it (%d rings right)", d.name, when, ig_var(d.hole, "numRingsSolved"));
            ig_idle(1100);
        };
        osk_inv_add(osk_inv_player(), d.claw, 1, 0);
        there();
        for (u32 frames : {2u, 20u, 60u}) { // saved in the middle of a ring's turn: it is no more stuck than one that was let be
            for (u32 r : d.ring) osk_quest_activate(ig_qs(), r, OSK_FORM_PLAYER);
            ig_idle(frames);
            load(ig_save());
        }
        ig_idle(120);
        turn();
        IG_CHECK(ig_var(d.hole, "numRingsSolved") == 3, "%s: its rings are right (%d)", d.name, ig_var(d.hole, "numRingsSolved"));
        const std::vector<u8> solved = ig_save();
        for (u32 frames : {2u, 30u, 90u, 150u, 240u, 400u}) { // and in the middle of its opening
            load(solved);
            osk_quest_activate(ig_qs(), d.hole, OSK_FORM_PLAYER);
            ig_idle(frames);
            load(ig_save()), ig_idle(1300);
            const u32 n = up("saved while it opens");
            IG_CHECK(!n || ig_var(d.hole, "puzzleSolved") != 1, "%s: saved %u frames after the claw went in: down, or the lock still takes it (%u up)", d.name, frames, n);
            if (n) open("again");
            IG_CHECK(!up("then"), "%s: and it is down", d.name);
        }
        load(solved);
        open("at first");
        IG_CHECK(!up("opened"), "%s: it goes down", d.name);
        const std::vector<u8> opened = ig_save();
        { // as 1.4 left it: the claw has turned, the lock is used up, and nothing goes down
            load(solved);
            OskScriptVM *vm = osk_quest_app_vm();
            const OskScriptInst lock = osk_script_instance_find(vm, d.hole, 0, osk_script_name(vm, "HallofStoriesKeyholeScript"));
            const OskScriptValue turn = osk_script_string(vm, "Trigger01");
            osk_script_call(vm, lock, osk_script_name(vm, "PlayAnimation"), &turn, 1);
            const OskScriptValue done = osk_script_string(vm, "done");
            osk_script_call(vm, lock, osk_script_name(vm, "GotoState"), &done, 1);
            ig_idle(400);
            osk_script_instance_set_property(vm, lock, osk_script_name(vm, "puzzleSolved"), osk_script_bool(1));
            const std::vector<u8> stuck = ig_save();
            IG_CHECK(up("used up") == 5 && ig_var(d.hole, "puzzleSolved") == 1, "%s: up, with its lock used up", d.name);
            load(stuck), ig_idle(1300);
            IG_CHECK(!up("stuck in 1.4"), "%s: a save of 1.4 with the lock used up and the door up: it goes down", d.name);
        }
        load(opened);
        IG_CHECK(!up("saved there"), "%s: saved open and loaded it is down", d.name);
        away(), there();
        IG_CHECK(!up("come back"), "%s: come back to it is down", d.name);
        away();
        const std::vector<u8> off = ig_save();
        load(off), there();
        IG_CHECK(!up("saved elsewhere"), "%s: saved elsewhere and come back to it is down", d.name);
        load(solved), away();
        const std::vector<u8> right = ig_save();
        load(right), there();
        open("its rings turned, saved elsewhere");
        IG_CHECK(!up("rings, saved elsewhere"), "%s: the rings saved and the claw used later, it goes down", d.name);
        for (int days : {11, 31}) {
            load(off), pass_days(days), there();
            const u32 n = up("days later");
            ig_note("%s after %d days: %u parts up, rings right %d, solved %d", d.name, days, n, ig_var(d.hole, "numRingsSolved"), ig_var(d.hole, "puzzleSolved"));
            if (!n) continue;
            IG_CHECK(n == 5, "%s, %d days later: up as a whole (%u of 5)", d.name, days, n);
            turn(), open("made new");
            IG_CHECK(!up("made new and opened again"), "%s, %d days later: up again it can be opened again", d.name, days);
        }
        IG_CHECK(ig_travel(IG_TAMRIEL, 0, {23260.f, -44476.f, -8.f}, 2.3f), "away");
    }
}
static u32 full_of(u32 ref, u32 base) {
    const OskInventory *inv = osk_loot_open(ref, base, OSK_CONT_KIND_CONTAINER);
    u32 n = 0;
    for (u32 i = 0; inv && i < inv->n; i++) n += (u32)inv->s[i].count;
    return n;
}
static void as_new() {
    static const u32 BARROW = 0x371DE, POTION = 0x4FCE2, SKEEVERS[] = {0x3B9F7, 0x3B9F8, 0x3B9F9}, LOCATION = 0x18EE9, SANCTUM = 0x371DD, BOSS = 0x9BCD6;
    const IgV3 in{5549.f, -1409.f, -320.f}, out{23260.f, -44476.f, -8.f};
    ig_console("tgm");
    ig_read_boxes(true);
    IG_CHECK(ig_travel(0, BARROW, in, 0.f), "Bleak Falls Barrow loads");
    ig_idle(90);
    IgV3 at{};
    const OskWorldCell *c = nullptr;
    u32 k = 0;
    IG_CHECK(ig_ref(POTION, &at, &c, &k) && ig_approach(POTION), "a potion is there (\"%s\")", ig_prompt().c_str());
    ig_press(OSK_BTN_CROSS, 30);
    IG_CHECK(osk_witems_is_taken(POTION), "it is taken");
    u32 plain = 0; // and something that is no roll of a list
    for (u32 i = 0; c && i < c->ref_count && !plain; i++) {
        OskItemInfo it;
        const OskCellRef &r = c->refs[i];
        if (!osk_items_get(r.base_form_id, &it) || osk_stand_in_known(r.form_id) || osk_placed_stays(r.form_id) || r.flags & OSK_REFF_PERSISTENT || !ig_approach(r.form_id)) continue;
        ig_press(OSK_BTN_CROSS, 30);
        if (osk_witems_is_taken(r.form_id)) plain = r.form_id, ig_note("%08X %s is taken too", plain, it.name);
    }
    IG_CHECK(ig_travel(0, BARROW, in, 0.f) && ig_ref(POTION, &at, &c, &k), "back at the potion");
    struct Box { u32 ref, base, had; };
    std::vector<Box> boxes;
    for (u32 i = 0; c && i < c->ref_count; i++)
        if (c->refs[i].flags & OSK_REFF_CONTAINER && full_of(c->refs[i].form_id, c->refs[i].base_form_id)) {
            const Box b{c->refs[i].form_id, c->refs[i].base_form_id, full_of(c->refs[i].form_id, c->refs[i].base_form_id)};
            OskInventory *inv = osk_loot_open(b.ref, b.base, OSK_CONT_KIND_CONTAINER);
            inv->n = 0;
            osk_loot_touch(b.ref);
            boxes.push_back(b);
        }
    IG_CHECK(!boxes.empty(), "%zu chests and urns are emptied", boxes.size());
    for (u32 s : SKEEVERS) { char t[32]; std::snprintf(t, sizeof t, "%X.kill", s); ig_console(t); }
    ig_idle(90);
    auto dead = [&] { int n = 0; for (u32 s : SKEEVERS) n += osk_actors_is_dead(s) && osk_quest_ref_dead(ig_qs(), s); return n; };
    auto filled = [&] { u32 n = 0; for (const Box &b : boxes) n += full_of(b.ref, b.base) != 0; return n; };
    IG_CHECK(dead() == 3, "three skeevers are dead (%d)", dead());
    IG_CHECK(!osk_quest_location_cleared(ig_qs(), LOCATION, 0), "that does not clear the barrow");

    auto away_for = [&](int days) {
        IG_CHECK(ig_travel(IG_TAMRIEL, 0, out, 0.f), "out");
        pass_days(days);
        IG_CHECK(ig_travel(0, BARROW, in, 0.f), "back after %d days", days);
        ig_idle(90);
    };
    away_for(9);
    IG_CHECK(osk_witems_is_taken(POTION) && dead() == 3 && filled() == 0, "all is as it was left (potion %d, %d dead, %u full)", !osk_witems_is_taken(POTION), dead(), filled());
    const std::vector<u8> img = ig_save();
    IG_CHECK(ig_travel(IG_TAMRIEL, 0, out, 0.f), "out"); // loaded again, away for eleven days
    const u32 done = ig_frame()->transitions_done;
    IG_CHECK(osk_app_load_state(img.data(), (u32)img.size()) == OSK_OK && ig_settle(done), "saved and loaded there");
    ig_idle(60);
    IG_CHECK(osk_witems_is_taken(POTION) && dead() == 3 && filled() == 0, "the same after loading (%d dead, %u full)", dead(), filled());
    away_for(11);
    IG_CHECK(!osk_witems_is_taken(POTION), "the potion is not taken any more");
    IG_CHECK(filled() > 0, "%u of %zu chests and urns have something again", filled(), boxes.size());
    IG_CHECK(dead() == 0, "the skeevers live (%d dead)", dead());
    for (u32 s : SKEEVERS) {
        OskActorState a{};
        IG_CHECK(osk_actors_get_loaded(s, &a) && !a.dead && ig_health(s) != 0.f, "%08X stands there (health %.0f)", s, (double)ig_health(s));
    }
    // they can die again, and be robbed again
    ig_console("3B9F7.kill");
    ig_idle(60);
    IG_CHECK(dead() == 1, "one dies again");
    ig_console("3B9F8.kill"), ig_console("3B9F9.kill"); // (out of the way)
    ig_idle(90);
    if (osk_stand_in_known(POTION)) IG_CHECK(ig_ref(POTION, &at) && ig_approach(POTION), "a potion is there again (\"%s\")", ig_prompt().c_str());
    else ig_note("its list gave none this time");
    IG_CHECK(plain && !osk_witems_is_taken(plain) && ig_ref(plain, &at) && ig_approach(plain), "%08X too (\"%s\")", plain, ig_prompt().c_str());
    // its boss dead: cleared, and thirty days until it is as new
    IG_CHECK(ig_travel(0, SANCTUM, {128.f, -320.f, -250.f}, 0.f), "the sanctum loads");
    ig_idle(60);
    ig_console("9BCD6.kill");
    ig_idle(60);
    IG_CHECK(osk_quest_ref_dead(ig_qs(), BOSS) && osk_quest_location_cleared(ig_qs(), LOCATION, 0) && osk_quest_location_clearable(ig_qs(), LOCATION), "its boss is dead: Bleak Falls Barrow is cleared");
    away_for(11);
    IG_CHECK(dead() == 3, "after eleven days a cleared place is as it was (%d dead)", dead());
    away_for(31);
    IG_CHECK(dead() == 0, "after thirty-one it is not (%d dead)", dead());
    IG_CHECK(osk_quest_location_shows_cleared(ig_qs(), LOCATION), "it was cleared once, and the map says so for good");
}

// What scripts did to a place is as new too: OnReset fills the vein, sets the trigger and lays the ambush again (Halldir's Cairn).
static void scripts_as_new() {
    static const u32 CAIRN = 0x15265, VEIN = 0x10EA98, TRIGGER = 0xF776F, DRAUGR = 0xB2821;
    const IgV3 in{3470.f, -1012.f, 175.f}, out{23260.f, -44476.f, -8.f};
    const auto call = [](u32 ref, const char *cls, const char *fn, const char *arg) {
        OskScriptVM *vm = osk_quest_app_vm();
        const OskScriptInst at = osk_script_instance_find(vm, ref, 0, osk_script_name(vm, cls));
        OskScriptValue v = osk_script_string(vm, arg ? arg : "");
        if (at) osk_script_call(vm, at, osk_script_name(vm, fn), &v, arg ? 1 : 0);
        ig_idle(30);
        return at != 0;
    };
    const auto lies_in_wait = [] { f32 v = -1.f; osk_quest_actor_value(ig_qs(), DRAUGR, 68, 0, &v); return (double)v; };
    ig_console("tgm");
    IG_CHECK(ig_travel(0, CAIRN, in, 0.f), "Halldir's Cairn loads");
    ig_idle(120);
    osk_quest_aimed_at(ig_qs(), VEIN), osk_quest_aimed_at(ig_qs(), TRIGGER);
    ig_idle(60);
    for (int i = 0; i < 40 && ig_var(VEIN, "ResourceCountCurrent") != 0; i++) IG_CHECK(call(VEIN, "mineorescript", "proccessStrikes", nullptr), "the pickaxe strikes");
    IG_CHECK(ig_var(VEIN, "ResourceCountCurrent") == 0, "the vein is mined out (%d left)", ig_var(VEIN, "ResourceCountCurrent"));
    const auto set = [] {
        OskScriptVM *vm = osk_quest_app_vm();
        const char *s = osk_script_name_str(vm, osk_script_instance_state(vm, osk_script_instance_find(vm, TRIGGER, 0, osk_script_name(vm, "defaultactivatetogglelinkedrefonce"))));
        return s && !strcasecmp(s, "PreActivation");
    };
    IG_CHECK(set() && call(TRIGGER, "defaultactivatetogglelinkedrefonce", "GotoState", "PostActivation") && !set(), "the trigger is used up");
    IG_CHECK(call(DRAUGR, "masterambushscript", "GotoState", "allDone") && lies_in_wait() == 1., "the draugr is up (%.0f)", lies_in_wait());
    const auto away_for = [&](int days) {
        IG_CHECK(ig_travel(IG_TAMRIEL, 0, out, 0.f), "out");
        pass_days(days);
        IG_CHECK(ig_travel(0, CAIRN, in, 0.f), "back after %d days", days);
        ig_idle(240);
    };
    away_for(8);
    IG_CHECK(ig_var(VEIN, "ResourceCountCurrent") == 0 && !set() && lies_in_wait() == 1., "all is as it was left (%d ore, trigger %d, draugr %.0f)", ig_var(VEIN, "ResourceCountCurrent"), set(), lies_in_wait());
    away_for(11);
    IG_CHECK(ig_var(VEIN, "ResourceCountCurrent") == -1, "the vein is full again (%d)", ig_var(VEIN, "ResourceCountCurrent"));
    IG_CHECK(set(), "the trigger is set");
    IG_CHECK(lies_in_wait() == 0., "the draugr waits again (%.0f)", lies_in_wait());
}

// Dust falls from the barrow's roof as long as the player is there: each emitter's OnLoad is a loop that its OnUnload ends.
// Without that event every visit left them all behind, and no script of the game had a thread left after some hours.
static void visits() {
    const auto threads = [] {
        OskScriptStats s{};
        osk_script_stats(osk_quest_app_vm(), &s);
        return s.stacks_live;
    };
    const IgV3 out = {23260.f, -44476.f, -8.f}, in = {5460.f, -1320.f, -390.f};
    IG_CHECK(ig_travel(0, 0x371DE, in, 0.f), "the barrow loads");
    ig_idle(300);
    const u32 inside = threads();
    IG_CHECK(ig_travel(IG_TAMRIEL, 0, out, 0.f), "out");
    ig_idle(1200); // the longest wait of the dust is thirty seconds
    const u32 outside = threads();
    IG_CHECK(outside < inside, "its scripts end once the player is gone (%u threads there, %u outside)", inside, outside);
    for (int i = 0; i < 4; i++) {
        IG_CHECK(ig_travel(0, 0x371DE, in, 0.f), "in again");
        ig_idle(120);
        IG_CHECK(ig_travel(IG_TAMRIEL, 0, out, 0.f), "out again");
        ig_idle(30);
    }
    ig_idle(1200);
    IG_CHECK(threads() <= outside + 2, "four more visits leave nothing behind (%u threads, %u before)", threads(), outside);
    // a saved game made in there: the loops go on, they don't begin twice
    IG_CHECK(ig_travel(0, 0x371DE, in, 0.f), "in once more");
    ig_idle(300);
    const u32 there = threads();
    for (int i = 0; i < 4; i++) {
        const std::vector<u8> img = ig_save();
        const u32 done = ig_frame()->transitions_done;
        IG_CHECK(osk_app_load_state(img.data(), (u32)img.size()) == OSK_OK && ig_settle(done), "saved and loaded");
        ig_idle(300);
    }
    IG_CHECK(threads() <= there + 3, "saved and loaded four times: %u threads, %u before", threads(), there);
}

void ig_dungeon(const std::string &data) {
    if (!ig_boot(data, IG_TAMRIEL, {23260.f, -44476.f, -8.f}, 2.3f, 12.f)) { IG_CHECK(false, "the engine starts"); return; }
    if (const char *only = std::getenv("OSK_INGAME_ONLY")) // one part by itself, while working on it
        if (!std::strcmp(only, "visits")) { visits(); ig_shutdown(); return; }
        else if (!std::strcmp(only, "claw")) { claw_door(); ig_shutdown(); return; }
        else if (!std::strcmp(only, "claws")) { claw_doors(); ig_shutdown(); return; }
        else if (!std::strcmp(only, "standins")) { stand_ins(); ig_shutdown(); return; }
        else if (!std::strcmp(only, "anew")) { as_new(); ig_shutdown(); return; }
        else if (!std::strcmp(only, "scripts")) { scripts_as_new(); ig_shutdown(); return; }
        else if (!std::strcmp(only, "karthspire")) { karthspire(); ig_shutdown(); return; }
    ig_read_boxes(true);
    ig_idle(60);
    const std::vector<u8> fresh = ig_save();
    const auto anew = [&] { // what the parts before did is not done
        const u32 done = ig_frame()->transitions_done;
        IG_CHECK(osk_app_load_state(fresh.data(), (u32)fresh.size()) == OSK_OK && ig_settle(done), "the first save loads");
        ig_idle(60);
    };
    puzzle();
    ig_budget("puzzle");
    fights();
    save_and_load();
    plate_and_chains();
    sanctum();
    ig_budget("temple");
    anew(), claw_door();
    anew(), claw_doors();
    karthspire();
    anew(), stand_ins();
    anew(), as_new();
    anew(), scripts_as_new();
    anew(), visits();
}
