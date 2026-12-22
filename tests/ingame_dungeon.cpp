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

    // the body is searched
    OskActorState d{};
    if (osk_actors_get(s_killed, &d) && d.loaded) {
        bool on = false;
        for (int k = 0; k < 8 && !on; k++) {
            const f32 h = (f32)k * (f32)M_PI / 4.f;
            ig_stand({d.pos[0] - std::sin(h) * 90.f, d.pos[1] - std::cos(h) * 90.f, d.pos[2] + 10.f}, h);
            on = ig_aim({d.pos[0], d.pos[1], d.pos[2] + 10.f}, 30) == s_killed;
        }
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
    osk_quest_set_word_state(ig_qs(), 0x13E22, 0);
    ig_stand({-7300.f, -420.f, 610.f}, -0.9f);
    ig_walk_to({-7700.f, 10.f, 600.f}, 40.f, 200);
    const bool learned = ig_until(1200, [] { return (osk_quest_word_state(ig_qs(), 0x13E22) & 1u) != 0; });
    IG_CHECK(learned, "at the word wall 000709D1 the player learns Fus (%u; at %.0f %.0f %.0f)", osk_quest_word_state(ig_qs(), 0x13E22), (double)ig_player().x, (double)ig_player().y, (double)ig_player().z);
    static const u32 BOSS = 0x9BCD6, BOX = 0x493B7;
    OskActorState bs{};
    const int there = osk_actors_get_loaded(BOSS, &bs);
    ig_note("boss %08X loaded %d dead %d rests %d at %.0f %.0f %.0f; enable %d; box %08X placed %d; parent-only %d", BOSS, there, bs.dead, bs.rests, (double)bs.pos[0], (double)bs.pos[1],
            (double)bs.pos[2], osk_quest_ref_enable_state(ig_qs(), BOSS), BOX, ig_ref(BOX, nullptr), osk_quest_parent_only(ig_qs(), BOSS));
    const IgV3 bed = {bs.pos[0], bs.pos[1], bs.pos[2]};
    ig_walk_to({-7488.f, -107.f, 560.f}, 40.f, 300); // walk away from the Word Wall into trigger box 000493B7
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
void ig_dungeon(const std::string &data) {
    if (!ig_boot(data, IG_TAMRIEL, {23260.f, -44476.f, -8.f}, 2.3f, 12.f)) { IG_CHECK(false, "the engine starts"); return; }
    if (const char *only = std::getenv("OSK_INGAME_ONLY")) // one part by itself, while working on it
        if (!std::strcmp(only, "karthspire")) { karthspire(); ig_shutdown(); return; }
    ig_read_boxes(true);
    ig_idle(60);
    puzzle();
    ig_budget("puzzle");
    fights();
    save_and_load();
    plate_and_chains();
    sanctum();
    ig_budget("temple");
    karthspire();
}
