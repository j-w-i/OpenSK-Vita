// Scenario 24: what a blow and a spell carry, and on whom (the conditions of magic effects, EFCD).
//   - Soul Trap takes: the wolf that dies of it fills a gem
//   - an enchantment that paralyses one blow in four does so, a sword of soul trapping traps
//   - a hammer of frost freezes the player, a spider's bite poisons him, an ice wraith's freezes
//   - Aura Whisper lights up who is near
//   - a blow blurs the screen, and with little health it pulses
#include "ingame_harness.h"
#include "app/imod.h"
extern "C" {
#include "game/stats.h"
}

namespace {
constexpr u32 WOLF = 0x23ABEu, BANDIT = 0x1BCD8u, SPIDER = 0x23AABu, ICE_WRAITH = 0x23AB3u;
constexpr u32 BOW = 0x13985u;
constexpr u32 SOUL_TRAP = 0x4DBA4u, PETTY = 0x2E4E2u, PETTY_FULL = 0x2E4E3u, BLACK = 0x2E500u, BLACK_FULL = 0x2E504u, PARALYSIS = 0xACBBAu, TRAPS = 0x5B45Fu, AURA = 0x7097Bu, ALAIN = 0x1B074u;
constexpr u32 GET_HIT = 0x162u, LOW_HEALTH = 0x10C445u;
constexpr IgV3 AT = {4000.f, -20000.f, -5170.f};
u32 spawn(u32 npc, f32 away) {
    const IgV3 p = ig_player();
    const f32 pos[3] = {p.x, p.y + away, p.z + 10.f};
    const u32 ref = osk_quest_spawn(ig_qs(), npc, pos, 3.14f, 0);
    ig_until(600, [&] { OskActorState s; return osk_actors_get_loaded(ref, &s) && osk_combatant_get(ref); });
    return ref;
}
bool on_player(u32 spell) {
    const OskMagic *m = app_magic_state();
    for (const OskMagicActive &a : m->active)
        if (a.remaining > 0.f && !a.target && a.spell == spell) return true;
    return false;
}
}

// Storm Call: everybody hostile near the player is struck again and again (magicProjectileStormScript)
static void storm() {
    constexpr u32 STORM = 0x7097Du;
    ig_stand(AT, 0.f);
    const u32 foe[2] = {spawn(BANDIT, 500.f), spawn(BANDIT, 900.f)};
    for (u32 f : foe) { char t[48]; snprintf(t, sizeof t, "%08x.setav health 4000", f), ig_console(t); }
    for (u32 w : {0x6029Au, 0x6029Bu, 0x6029Cu}) osk_quest_set_word_state(ig_qs(), w, 3);
    osk_quest_add_spell(ig_qs(), IG_PLAYER, STORM, 1), ig_idle(40), app_magic_set_voice_recovery(0.f);
    const s32 shouted = osk_stat_get("Times Shouted");
    ig_arm(IG_SHOUT, STORM), ig_hold(OSK_BTN_SQUARE, 50);
    int struck[2] = {0, 0};
    f32 hp[2] = {ig_health(foe[0]), ig_health(foe[1])};
    ig_until(1800, [&] {
        for (int i = 0; i < 2; i++) {
            const f32 h = ig_health(foe[i]);
            if (h < hp[i] - 20.f) struck[i]++;
            hp[i] = h;
        }
        return false;
    });
    IG_CHECK(struck[0] >= 4 && struck[1] >= 4, "a storm of a minute strikes both bandits again and again (%d and %d times)", struck[0], struck[1]);
    IG_CHECK(osk_stat_get("Times Shouted") == shouted + 1, "the statistics count the shout");
    ig_console("killall"), app_magic_dispel(IG_PLAYER, 0), ig_idle(60);
}

// Perks that do something at a moment of their own: two plants instead of one, unseen the moment he crouches, time that slows
// as a power attack comes at a raised guard.
static void perks() {
    constexpr u32 FLOWERS[] = {0xE4395u, 0xE4394u}, FLOWER = 0x77E1Du, GREEN_THUMB = 0x105F2Eu;
    OskInventory *inv = osk_inv_player();
    ig_stand({5354.f, -15100.f, -5240.f}, 0.f), ig_until(600, ig_arrived), ig_idle(60);
    char t[64];
    for (int i = 0; i < 2; i++) {
        const s32 had = osk_inv_count(inv, FLOWER);
        if (i) snprintf(t, sizeof t, "player.addperk %x", GREEN_THUMB), ig_console(t);
        IG_CHECK(ig_approach(FLOWERS[i]), "a mountain flower to pick (%s)", ig_prompt().c_str());
        ig_press(OSK_BTN_CROSS, 20);
        IG_CHECK(osk_inv_count(inv, FLOWER) - had == 1 + i, "%s Green Thumb it gives %d", i ? "with" : "without", osk_inv_count(inv, FLOWER) - had);
    }

    ig_stand(AT, 0.f), ig_until(600, ig_arrived);
    const u32 foe = spawn(BANDIT, 300.f);
    snprintf(t, sizeof t, "%08x.setav health 4000", foe), ig_console(t);
    IG_CHECK(ig_until(600, [] { return osk_app_combat_info()->in_combat != 0; }), "a bandit fights him");
    const auto unseen = [] { return app_magic_has_status(0, OSK_MGEF_ARCH_INVISIBILITY) != 0; };
    const auto crouch = [&] { bool was = false; ig_press(OSK_BTN_DOWN, 0); for (int i = 0; i < 20; i++) ig_idle(1), was |= unseen(); ig_press(OSK_BTN_DOWN, 40); return was; };
    IG_CHECK(!crouch(), "he crouches and is seen");
    ig_console("player.addperk 58214");
    bool gone = crouch();
    for (int i = 0; i < 3 && !gone; i++) ig_idle(90), gone = crouch(); // (a blow that staggers him keeps him up)
    IG_CHECK(gone, "with Shadow Warrior he is not, for a moment");
    ig_idle(60);
    IG_CHECK(!unseen(), "only for a moment");

    ig_arm(IG_SWORD);
    ig_console("player.addperk d8c33"), ig_console("player.setav health 5000");
    f32 slowest = 1.f;
    OskInput guard{};
    guard.buttons = OSK_BTN_L;
    ig_until(30 * 240, [&] { slowest = std::fmin(slowest, app_magic_time_scale()); return slowest < 1.f; }, guard);
    IG_CHECK(slowest < 1.f, "with Quick Reflexes time slows as a power attack comes at his guard (%.2f)", (double)slowest);
    ig_idle(150);
    IG_CHECK(app_magic_time_scale() == 1.f, "and goes on");
    ig_console("killall"), ig_idle(30);
}

// The spells perks put on whom one strikes: blow after blow with the weapon until it is seen on him (none named: until he is thrown down or his weapon falls).
static bool carried(u32 perk, u32 weapon, std::initializer_list<u32> spells, OskInput how, int *blows, int most = 70) {
    char t[64];
    ig_console("killall"), ig_idle(30);
    ig_stand(AT, 0.f);
    const u32 foe = spawn(BANDIT, 260.f);
    snprintf(t, sizeof t, "%08x.setav health 9000", foe), ig_console(t);
    if (perk) snprintf(t, sizeof t, "player.addperk %x", perk), ig_console(t);
    const bool bow = weapon == BOW;
    ig_arm(bow ? IG_BOW : IG_SWORD, weapon), ig_idle(60);
    const s32 fallen = osk_stat_get("Weapons Disarmed");
    bool seen = false;
    for (*blows = 0; !seen && *blows < most; ++*blows) {
        OskActorState s;
        if (!osk_actors_get_loaded(foe, &s) || s.dead) break;
        const IgV3 p = ig_player();
        if (*blows % 4 == 0 || std::hypot(s.pos[0] - p.x, s.pos[1] - p.y) > (bow ? 500.f : 160.f)) ig_stand({s.pos[0], s.pos[1] - (bow ? 300.f : 110.f), s.pos[2] + 10.f}, 0.f);
        ig_aim({s.pos[0], s.pos[1], s.pos[2] + 70.f}, 12);
        u32 held = 0;
        for (int i = 0; i < (bow ? 100 : 75) && !seen; i++) {
            OskInput in{};
            if (how.buttons & OSK_BTN_L) in.buttons = OSK_BTN_L;
            if (i >= 6 && i < (how.ly != 0.f || how.buttons & OSK_BTN_L ? 40 : bow ? 60 : 7)) in.buttons |= OSK_BTN_R, in.ly = how.ly;
            in.pressed = in.buttons & ~held, held = in.buttons;
            ig_step(in);
            for (const OskMagicActive &a : app_magic_state()->active)
                for (u32 sp : spells) seen |= a.target == foe && a.spell == sp && a.remaining > 0.f;
            if (!spells.size()) seen = osk_actors_is_getting_up(foe) || osk_stat_get("Weapons Disarmed") > fallen;
        }
    }
    ig_note("%x: %d blows, health %.0f", perk, *blows, (double)ig_health(foe));
    if (perk) snprintf(t, sizeof t, "player.removeperk %x", perk), ig_console(t);
    return seen;
}
static void perk_spells() {
    OskInput bash{};
    bash.buttons = OSK_BTN_L;
    constexpr u32 AXE = 0x13980u, SWORD = 0x12EB7u, HAMMER = 0x13981u;
    OskInput blow{}, back{};
    back.ly = -1.f;
    int n = 0;
    IG_CHECK(!carried(0, AXE, {0xC367Bu, 0xC5BE4u}, blow, &n), "without a perk a battleaxe leaves no bleeding wound (%d blows)", n);
    IG_CHECK(carried(0xC5C05u, AXE, {0xC367Bu, 0xC5BE4u}, blow, &n), "with Limbsplitter it does (blow %d)", n);
    IG_CHECK(carried(0x3FFFAu, 0x13790u, {0xC367Bu, 0xC5BE4u}, blow, &n), "with Hack and Slash a war axe does (blow %d)", n);
    IG_CHECK(carried(0x3AFA6u, SWORD, {0xC1E99u}, back, &n), "Paralyzing Strike paralyses with a power attack backwards (blow %d)", n);
    IG_CHECK(carried(0x3AFA7u, HAMMER, {}, back, &n), "Warmaster throws him down (blow %d)", n);
    ig_console("player.addperk 58f67"); // Power Bash
    IG_CHECK(!carried(0, SWORD, {}, bash, &n), "a power bash alone leaves him his weapon (%d)", n);
    IG_CHECK(carried(0x58F66u, SWORD, {}, bash, &n, 250), "Disarming Bash does not (bash %d)", n);
    ig_console("player.removeperk 58f67");
    IG_CHECK(carried(0x58F64u, BOW, {0xCD086u}, blow, &n), "Bullseye paralyses with an arrow (shot %d)", n);
    IG_CHECK(carried(0x105F1Au, BOW, {}, blow, &n), "Trick Shot shoots the weapon out of his hand (shot %d)", n);

    // Dark Souls: who is raised has more health
    f32 health[2] = {0.f, 0.f};
    for (int i = 0; i < 2; i++) {
        ig_console("killall"), ig_idle(60), ig_stand({AT.x + 700.f + 500.f * (f32)i, AT.y, AT.z + 60.f}, 0.f), ig_lower(), ig_idle(60); // (away from the bodies)
        const u32 body = spawn(BANDIT, 260.f);
        char t[48];
        snprintf(t, sizeof t, "%08x.kill", body), ig_console(t), ig_idle(120);
        if (i) ig_console("player.addperk 581de");
        OskActorState b{};
        bool up = false;
        for (int k = 0; k < 5 && !up; k++) { // (he may still be sliding, and on a slope only a shot from above gets to him)
            if (!osk_actors_get_loaded(body, &b)) break;
            const f32 from[3] = {b.pos[0], b.pos[1] - 60.f, b.pos[2] + 200.f}, dir[3] = {0.f, 0.287f, -0.958f};
            app_magic_thing_cast(0x14u, 0x14u, 0x7E8E1u, from, dir, 1); // Raise Zombie
            up = ig_until(200, [&] { return osk_actors_get_loaded(body, &b) && !b.dead; });
        }
        IG_CHECK(up, "a bandit rises from the dead");
        ig_idle(60), health[i] = ig_health(body);
    }
    ig_console("player.removeperk 581de");
    IG_CHECK(health[1] > health[0] + 90.f, "with Dark Souls he has 100 more health (%.0f, %.0f)", (double)health[0], (double)health[1]);

    ig_console("killall"), ig_idle(30), ig_stand(AT, 0.f);
    ig_console("player.setav health 5000");
    spawn(0x23A99u, 300.f); // a Falmer with a sword
    const auto poisoned = [] {
        for (const OskMagicActive &a : app_magic_state()->active) if (!a.target && a.spell == 0x109D7Bu && a.remaining > 0.f) return true;
        return false;
    };
    IG_CHECK(ig_until(30 * 60, poisoned), "a Falmer's blade is poisoned");
    ig_console("killall"), ig_idle(30);
}

// Two things players could not do: break the pawnbroker's urn (its script counts the stages it has passed, 0x448260), and leave
// Klimmek's supplies in the chest on High Hrothgar (a quest's item may go into a container of the same quest, 0x47d070).
// Letters and notes: the pictures in them, and the names of their quest, also when that has ended.
/* Whom a script has on the alert (Actor.SetAlert) keeps his weapon in hand, and puts it away after. */
// Silent Roll: the sprint button while he sneaks (without the perk nothing happens then)
static void roll() {
    constexpr u32 ROLL = 0x00105F23;
    const auto goes = [](f32 ly, int held) { // how far, and for how much stamina
        ig_stand(AT, 0.f), ig_aim({AT.x, AT.y + 400.f, AT.z + 90.f}, 30);
        int sneaks = 0, drawn = 0;
        osk_app_test_stance(&sneaks, &drawn);
        if (!sneaks) ig_press(OSK_BTN_DOWN, 1);
        ig_idle(40);
        const IgV3 a = ig_player();
        ig_hold(OSK_BTN_CIRCLE, held, 0.f, ly), ig_idle(80 - held);
        const IgV3 b = ig_player();
        return std::hypot(b.x - a.x, b.y - a.y);
    };
    if (osk_app_has_perk(ROLL)) ig_console("player.removeperk 105f23"), ig_idle(5);
    const f32 none = goes(1.f, 3);
    ig_console("player.addperk 105f23"), ig_idle(5);
    const f32 far = goes(1.f, 3), still = goes(0.f, 3);
    IG_CHECK(none < 60.f && still < 5.f, "without Silent Roll he only creeps on (%.0f), and there is none from standing still (%.0f)", (double)none, (double)still);
    ig_console("tgm"), ig_idle(2); // (on until now)
    const auto stamina = [] { return osk_app_combat_info()->av[OSK_AV_STAMINA]; };
    const f32 full = stamina();
    f32 low = full;
    goes(0.f, 1); // (to the same place)
    ig_step([] { OskInput in{}; in.buttons = in.pressed = OSK_BTN_CIRCLE, in.ly = 1.f; return in; }());
    for (int i = 0; i < 90; i++) ig_step([] { OskInput in{}; in.buttons = OSK_BTN_CIRCLE, in.ly = 1.f; return in; }()), low = std::min(low, stamina());
    ig_console("tgm");
    // the clip is 0.87 s, as sprinting for as long (7 a second and more with what he wears): once for a press, however long it is held
    IG_CHECK(full - low > 5.f && full - low < 20.f, "one press held for 3 s costs %.1f of %.0f stamina", (double)(full - low), (double)full);
    IG_CHECK(far > none + 150.f, "with it he rolls %.0f forward", (double)far);
}
static void alerted(u32 ref) {
    const auto out = [&] { OskActorHeard h{}; return osk_actors_heard(ref, &h) && h.ready; };
    IG_CHECK(!out(), "%08X has nothing in hand", ref);
    osk_quest_set_actor_state(ig_qs(), ref, OSK_QAS_ALERT, 1);
    IG_CHECK(ig_until(600, out), "on the alert it is drawn");
    osk_quest_set_actor_state(ig_qs(), ref, OSK_QAS_ALERT, 0);
    IG_CHECK(ig_until(900, [&] { return !out(); }), "and put away when that is over");
}

static void notes() {
    const auto read = [](u32 form, u32 *lost) {
        IG_CHECK(osk_ui_open_book(form, 0, 0, 0), "%08X opens", form);
        std::string t = osk_ui_book_text(lost);
        ig_idle(30), ig_menus_close();
        return t;
    };
    u32 lost = 0;
    for (u32 form : {0xC2BE4u, 0xEF07Au}) { // the Dark Brotherhood's hand, a treasure map: nothing but a picture
        const std::string t = read(form, &lost);
        IG_CHECK(!lost && t.find("\xEE\xA0\x80") != std::string::npos, "%08X shows its picture", form);
    }
    IG_CHECK(read(0x42396, &lost).find("17th of Last Seed") != std::string::npos || read(0x42396, &lost).find("Last Seed") != std::string::npos, "the invitation has a date");
    IG_CHECK(ig_travel(0, 0x165A3u, {-448.f, -128.f, -320.f}, 0.f), "Dragonsreach loads");
    ig_idle(300), alerted(0x1A67Fu); // Irileth
    // (a hold with bounties, so that the quest finds its people)
    // It begins when one comes to a place (which of the radiant quests do is chance), and has the place from that event.
    for (int tries = 0; tries < 60 && !osk_quest_is_running(ig_qs(), 0x95125u); tries++) {
        osk_quest_player_changed_location(ig_qs(), 0x1F871u, 0x18A56u), ig_idle(60); // Whiterun
        osk_quest_player_changed_location(ig_qs(), 0x18A56u, 0x1F871u), ig_idle(60);
    }
    ig_idle(120);
    const std::string bounty = read(0x95129, &lost);
    IG_CHECK(bounty.find("<Alias") == std::string::npos && bounty.find("Balgruuf") != std::string::npos && bounty.find("Whiterun") != std::string::npos, "a bounty letter names the hold and the place: %.200s", bounty.c_str());
    { // the names in the names of things he carries ("Letter from <Alias=Enemy>") took 13 ms of every frame on the Vita
        for (const char *c : {"player.additem 71443 1", "player.additem 71442 1", "player.additem 95129 1"}) ig_console(c);
        ig_idle(60);
        const u32 was = osk_items_names_made();
        ig_idle(600);
        IG_CHECK(osk_items_names_made() - was <= 60, "whose names stand on his letters is not asked every frame (%u times in 600)", (unsigned)(osk_items_names_made() - was));
    }
    ig_console("stopquest BQ01"), ig_idle(900);
    IG_CHECK(read(0x95129, &lost) == bounty, "and still does when its quest is over");
}

/* Nobody who only wanted a word goes along when the player travels: a guard of Solitude's docks came to Dragonsreach. */
static void left_behind() {
    constexpr u32 GUARD = 0x10080Fu;
    IG_CHECK(ig_travel(IG_TAMRIEL, 0, {-66000.f, 104000.f, -7900.f}, 0.f), "over Solitude's docks");
    ig_idle(240);
    IgV3 at{};
    const bool there = ig_ref(GUARD, &at);
    std::printf("  the guard %d at %.0f %.0f %.0f\n", there, (double)at.x, (double)at.y, (double)at.z);
    IG_CHECK(ig_travel(0, 0x165A3u, {-448.f, -128.f, -320.f}, 0.f), "Dragonsreach loads");
    ig_idle(300);
    OskActorState as{};
    IG_CHECK(!osk_actors_get_loaded(GUARD, &as), "the guard of the docks stays there (%.0f %.0f %.0f)", (double)as.pos[0], (double)as.pos[1], (double)as.pos[2]);
    IG_CHECK(!osk_dialogue_active(), "and says nothing");
    ig_menus_close();
}

/* Fort Snowhawk's people are placed in rows before its gate; what they are at takes each to a post on the walls and inside. */
// A garrison is set down in rows before its gate; a link of each names his post (a tester found all of Fort Snowhawk outside, its
// necromancers peaceful: their ambush waits for them inside)
static void at_their_posts() {
    IG_CHECK(ig_travel(IG_TAMRIEL, 0, {-57500.f, 67000.f, -11500.f}, 0.f), "Fort Snowhawk loads");
    ig_idle(120);
    const auto near = [](u32 ref, u32 world, u32 cell, IgV3 post, float within) {
        OskActorSimInfo i{};
        if (!osk_actors_sim_info(ref, &i)) return false;
        const bool there = i.world == world && i.cell == cell && ig_dist({i.pos[0], i.pos[1], i.pos[2]}, post) < within && std::fabs(i.pos[2] - post.z) < 300.f;
        if (!there) ig_note("%08X at %.0f %.0f %.0f world %X cell %X", ref, (double)i.pos[0], (double)i.pos[1], (double)i.pos[2], i.world, i.cell);
        return there;
    };
    static const struct { u32 ref, world, cell; IgV3 post; const char *what; } k[] = {
        {0xD5C65, IG_TAMRIEL, 0, {-56190.f, 68755.f, -12327.f}, "a necromancer keeps his yard"},      // AmbushPatrolLinkedRef...: a target, no location
        {0xD5C4B, IG_TAMRIEL, 0, {-58050.f, 68521.f, -11908.f}, "another his tower"},                  // no list of his own: the game's default
        {0xD5C52, IG_TAMRIEL, 0, {-58699.f, 69904.f, -11876.f}, "a bowman his wall"},                  // DefaultMasterPackage: a link its tree goes to
        {0xD77A6, 0, 0x15276, {-333.f, -226.f, -512.f}, "one stands guard indoors"},
        {0xD77B7, 0, 0x563E2, {-781.f, -145.f, -513.f}, "one in the prison"},
    };
    for (const auto &w : k) { // (the bowman walks up and down the wall)
        const bool walks = w.ref == 0xD5C52;
        IG_CHECK(walks ? ig_until(900, [&] { OskActorSimInfo i{}; return osk_actors_sim_info(w.ref, &i) && ig_dist({i.pos[0], i.pos[1], i.pos[2]}, w.post) < 600.f; }) : near(w.ref, w.world, w.cell, w.post, 600.f), "%s", w.what);
    }
    constexpr u32 NECRO = 0xD5C66u;
    f32 cross = 0.f;
    osk_quest_actor_value(ig_qs(), NECRO, OSK_AV_AGGRESSION, 0, &cross);
    IG_CHECK(cross == 0.f, "a necromancer in ambush bides his time (aggression %.0f)", (double)cross);
    ig_stand({-58227.f, 70000.f, -12250.f}, 0.f), ig_idle(180);
    osk_quest_actor_value(ig_qs(), NECRO, OSK_AV_AGGRESSION, 0, &cross);
    IG_CHECK(cross >= 1.f && osk_quest_actor_hostile(ig_qs(), NECRO), "and is after him who steps up to it (aggression %.0f)", (double)cross);

    // A patrol goes from marker to marker (it stopped at the first and strolled about there)
    constexpr u32 GUARD = 0x37058u;
    ig_console("set gamehour to 11"), ig_console("set timescale to 1");
    IG_CHECK(ig_travel(0x1A26Fu, 0, {26700.f, 900.f, -1600.f}, 0.f), "Whiterun loads");
    f32 way = 0.f, off = 0.f;
    int stood = 0;
    OskActorState g{};
    ig_until(600, [&] { return osk_actors_get_loaded(GUARD, &g) != 0; });
    IgV3 from = {g.pos[0], g.pos[1], g.pos[2]}, last = from;
    for (int i = 0; i < 240 && osk_actors_get_loaded(GUARD, &g); i++) {
        ig_idle(30);
        const IgV3 now = {g.pos[0], g.pos[1], g.pos[2]};
        const f32 step = ig_dist(now, last);
        way += step, stood += step < 2.f, off = std::max(off, ig_dist(now, from)), last = now;
        if (i % 20 == 0) ig_note("guard at %.0f %.0f %.0f", (double)now.x, (double)now.y, (double)now.z);
    }
    IG_CHECK(way > 6000.f && off > 1200.f && stood < 120, "a guard of Whiterun walks his round (%.0f in two minutes, %.0f from where he was, still for %d s)", (double)way, (double)off, stood / 2);
}

static void quest_things() {
    constexpr u32 TG01 = 0x1F326u, PRAWN = 0x16BD9u, URN = 0xA0306u, SUPPLIES = 0xDAB04u, CHEST = 0x9C614u, ANY_CHEST = 0x99D87u;
    IG_CHECK(ig_travel(0, PRAWN, {-80.f, -230.f, 70.f}, 3.14f), "the Pawned Prawn loads");
    ig_console("setstage TG01 10"), ig_console("a0306.enable"), ig_idle(90);
    ig_arm(IG_SWORD);
    IgV3 at{};
    IG_CHECK(ig_ref(URN, &at), "the urn stands there");
    int blows = 0;
    for (; blows < 60 && ig_var(TG01, "pTG01SmashUrn") != 3; blows++) {
        ig_approach(URN);
        ig_press(OSK_BTN_R, 45);
    }
    IG_CHECK(ig_var(TG01, "pTG01SmashUrn") == 3, "%d blows with a sword break it, and the quest knows (%d)", blows, ig_var(TG01, "pTG01SmashUrn"));
    ig_lower();

    ig_console("setstage FreeformIvarstead04 20"), ig_idle(60);
    IG_CHECK(osk_inv_count(osk_inv_player(), SUPPLIES) == 1, "Klimmek's supplies are carried");
    IG_CHECK(ig_travel(IG_TAMRIEL, 0, {51480.f, -36095.f, 22830.f}, 1.57f), "High Hrothgar loads");
    ig_idle(120);
    const auto put = [&](u32 ref) {
        osk_ui_open_container(ref, ANY_CHEST, OSK_CONT_KIND_CONTAINER, 0, "Chest", 0.f);
        IG_CHECK(ig_menu_up(OSK_UI_CONTAINER), "a chest is open");
        const bool found = ig_pick_all("Supplies");
        if (found) ig_press(OSK_BTN_SQUARE, 60); // (on one's own side CROSS equips, SQUARE stores)
        ig_menus_close(), ig_idle(60);
        return found && osk_inv_count(osk_inv_player(), SUPPLIES) == 0;
    };
    IG_CHECK(!put(0x99D88u), "no other chest takes them");
    IG_CHECK(put(CHEST), "the chest of the Greybeards does");
    IG_CHECK(osk_quest_objective_state(ig_qs(), 0xD9B66u, 10) & OSK_QOBJ_COMPLETED, "the quest goes on");
}

static void oculory() { // the crystal of Mzulft: placed, heated and cooled, the mirrors turned (Revealing the Unseen)
    constexpr u32 MG06 = 0x1F256u, MZULFT = 0x54B6Fu, ARM = 0x94ABDu, FLAMES = 0x12FCDu, FROSTBITE = 0x2B96Bu;
    const IgV3 stand = {-3325.f, 6819.f, 2330.f}, crystal = {-3389.f, 6718.f, 2560.f};
    const char *how = std::getenv("OCUL_HOW") ? std::getenv("OCUL_HOW") : "";
    const auto again = [&] { // what may come between two steps
        if (strchr(how, 's')) {
            const std::vector<u8> img = ig_save();
            const u32 done = ig_frame()->transitions_done;
            IG_CHECK(osk_app_load_state(img.data(), (u32)img.size()) == OSK_OK && ig_settle(done), "saved and loaded");
        }
        if (strchr(how, 'l')) IG_CHECK(ig_travel(IG_TAMRIEL, 0, AT, 0.f) && (ig_idle(90), ig_travel(0, MZULFT, stand, 3.14f)), "away and back");
        ig_idle(60);
    };
    const auto stage = [&] { return osk_quest_get_stage(ig_qs(), MG06); };
    IG_CHECK(ig_travel(0, MZULFT, stand, 3.14f), "the Oculory loads");
    ig_console("setstage MG06 40"), ig_idle(120);
    again();
    ig_stand(stand, 0.f), ig_idle(30);
    ig_aim(crystal);
    ig_note("offered %08x '%s'", ig_offered(), ig_prompt().c_str());
    ig_press(OSK_BTN_CROSS, strchr(how, 'q') ? 5 : 60);
    IG_CHECK(ig_until(60, [&] { return stage() == 50; }), "the crystal goes into the armillary: stage %d", stage());
    if (strchr(how, 'q')) again(); // in the middle of it
    IG_CHECK(ig_until(900, [&] { return ig_var(ARM, "::ReadyForSpells_var") == 1 && ig_var(ARM, "::Positionvar_var") == 1; }), "it takes it up (%d, %d)", ig_var(ARM, "::ReadyForSpells_var"), ig_var(ARM, "::Positionvar_var"));
    again();
    if (strchr(how, 'h')) { // the stream held on it
        for (u32 sp : {FROSTBITE, FLAMES, FROSTBITE, FLAMES}) {
            ig_stand(stand, 0.f), osk_quest_add_spell(ig_qs(), IG_PLAYER, sp, 1), ig_arm(IG_SPELL, sp);
            ig_aim(crystal);
            for (int i = 0; i < 10; i++) ig_hold(OSK_BTN_R, 60), ig_note("held %d s: position %d", i + 1, ig_var(ARM, "::Positionvar_var"));
            ig_idle(120);
        }
    }
    int at = ig_var(ARM, "::Positionvar_var");
    for (int i = 0; i < 12 && (at != 4 || i < 4); i++) {
        const u32 sp = at < 4 || (at == 4 && i < 4) ? FROSTBITE : FLAMES;
        ig_stand(stand, 0.f), ig_idle(20);
        osk_quest_add_spell(ig_qs(), IG_PLAYER, sp, 1), ig_idle(20);
        ig_arm(IG_SPELL, sp);
        ig_aim(crystal);
        ig_hold(OSK_BTN_R, 40);
        const int want = at + (sp == FROSTBITE ? 1 : -1);
        ig_until(600, [&] { return ig_var(ARM, "::Positionvar_var") == want; });
        at = ig_var(ARM, "::Positionvar_var");
        IG_CHECK(at == want, "spell %d: position %d, wanted %d", i, at, want);
        ig_idle(120), ig_lower();
        again();
    }
    for (u32 button : {0x9BC57u, 0x9BC58u, 0x9BC59u}) {
        int n = 0, still = 0;
        const char *const ready = button == 0x9BC57u ? "::Dome01Ready_var" : button == 0x9BC58u ? "::Dome02Ready_var" : "::Dome03Ready_var";
        for (; n < 16 && !ig_var(MG06, ready); n++) {
            if (!ig_approach(button)) { ig_note("%08x is not offered", button); break; }
            ig_press(OSK_BTN_CROSS, 90);
            OskWorldPropState st;
            const u32 dome = 0x94ABCu - (button - 0x9BC57u);
            char ice[8];
            snprintf(ice, sizeof ice, "Ice0%d", n + 1);
            if (!osk_world_prop_state(dome, &st) || !st.anim || strcasecmp(st.anim, ice) || !st.animating) ig_note("dome %08x stands (%s)", dome, st.anim ? st.anim : ""), still++;
            ig_idle(210);
        }
        IG_CHECK(!still, "the dome turns each time");
        IG_CHECK(ig_var(MG06, ready) == 1, "the button %08x: right after %d times, lenses %d %d %d, stage %d", button, n, ig_var(MG06, "::Dome01Ready_var"), ig_var(MG06, "::Dome02Ready_var"), ig_var(MG06, "::Dome03Ready_var"), stage());
        if (button != 0x9BC59u) again();
    }
    IG_CHECK(ig_until(300, [&] { return stage() == 55; }), "the light falls on the map: stage %d", stage());
}

static void burns_and_spikes() { // the traps that hurt where nothing solid touches one: spikes one falls on, the flames of the Dwemer pillar, gas
    constexpr u32 ROOM = 0x243DFu, PILLAR = 0x1FB62u;
    const auto health = [] { return osk_app_combat_info()->av[OSK_AV_HEALTH]; };
    const auto undress = [] { for (const char *it : {"12e49", "12e4b", "12e46", "12e4d", "12eb6", "13952", "1394b"}) ig_console((std::string("player.unequipitem ") + it).c_str()); };
    IG_CHECK(ig_travel(0, ROOM, {1440.f, -1164.f, 40.f}, 0.f), "the room of the traps loads");
    ig_console("tgm"), ig_console("player.setav health 2000"), ig_console("player.setav healrate 0"), undress(), ig_idle(60);
    const auto fall = [&] {
        const f32 before = health();
        ig_travel(0, ROOM, {1440.f, -1164.f, 20.f}, 0.f), ig_idle(180);
        return before - health();
    };
    const f32 a = fall(), stood = health();
    ig_idle(300);
    IG_CHECK(a > 60.f && a < 400.f, "the spikes hurt who falls on them (%.0f)", (double)a);
    IG_CHECK(health() > stood - 1.f, "and not who stands there (%.0f -> %.0f)", (double)stood, (double)health());
    ig_console("player.additem 13952 1"), ig_console("player.equipitem 13952"), ig_console("player.additem 1394b 1"), ig_console("player.equipitem 1394b"), ig_idle(60);
    const f32 armed = fall();
    IG_CHECK(armed > 70.f && armed < 0.95f * a, "armour helps against them (%.1f, %.1f without)", (double)armed, (double)a);
    undress(), ig_idle(30);
    ig_travel(0, ROOM, {6088.7f, 700.f, 490.f}, 0.f), ig_idle(120);
    const f32 b = health();
    ig_stand({6088.7f, 981.6f, 490.f}, 0.f), ig_idle(60); // its plate
    ig_stand({6272.f + 200.f, 1152.f, 490.f}, 0.f);
    f32 low = b;
    std::string anim;
    for (int i = 0; i < 40; i++) {
        ig_idle(15);
        OskWorldPropState st;
        if (osk_world_prop_state(PILLAR, &st) && st.anim) anim = st.anim;
        if (i < 6) low = health();
    }
    IG_CHECK(anim == "Trans01", "the pillar has come up and turns (%s)", anim.c_str());
    IG_CHECK(health() < b - 5.f, "its flames burn who stands by it (%.1f, %.1f -> %.1f)", (double)b, (double)low, (double)health());
    ig_travel(0, ROOM, {-1137.f, -2582.f, 400.f}, 0.f), ig_idle(300);
    const f32 c = health();
    ig_idle(300);
    IG_CHECK(c > 0.f && health() < c - 5.f, "gas harms who stays in it (%.0f -> %.0f, at %.0f)", (double)c, (double)health(), (double)ig_player().z);
    ig_console("tgm"), ig_console("player.setav health 100");
}

static void mzark() { // the machine of the elder scroll: its rings and its hub turn at the levers, and the scroll comes down
    constexpr u32 MZARK = 0x2D4E3u, STAND = 0x1BA5Fu, RINGS = 0xA0332u, HUB = 0xA0334u, LENS = 0xA0333u;
    const auto plays = [](u32 ref) { OskWorldPropState st; return osk_world_prop_state(ref, &st) && st.anim ? std::string(st.anim) : std::string(); };
    IG_CHECK(ig_travel(0, MZARK, {-7850.f, -290.f, 16984.f}, -1.57f), "the Tower of Mzark loads");
    ig_console("setstage DA04 20"), ig_idle(120);
    IG_CHECK(ig_approach(STAND), "the stand of the lexicon");
    ig_press(OSK_BTN_CROSS, 300);
    IG_CHECK(plays(STAND) == "SetDown", "the lexicon is in (%s)", plays(STAND).c_str());
    const auto push = [&](u32 button, u32 thing, const char *anim, f32 seconds, const char *what) {
        IG_CHECK(ig_approach(button), "%s: its lever", what);
        ig_press(OSK_BTN_CROSS, 1);
        const bool turns = ig_until(120, [&] { return plays(thing) == anim; });
        OskWorldPropState st;
        osk_world_prop_state(thing, &st);
        IG_CHECK(turns && std::fabs(st.duration - seconds) < 0.05f, "%s: %s, %.2f s", what, plays(thing).c_str(), st.duration);
        ig_idle((int)(seconds * 60.f) + 90);
    };
    push(0x1BA5Du, RINGS, "Pos02", 3.f, "the rings"), push(0x1BA5Du, RINGS, "Pos03", 3.f, "the rings"), push(0x1BA5Du, RINGS, "Pos04", 3.f, "the rings");
    push(0x1BA5Bu, RINGS, "Rev03", 3.f, "the rings back"), push(0x1BA5Du, RINGS, "Pos04", 3.f, "the rings"), push(0x1BA5Du, RINGS, "Pos05", 3.f, "the rings");
    push(0x1BA5Cu, HUB, "Trigger01", 4.f, "the hub");
    const std::vector<u8> img = ig_save(); // no OnLoad for what was there when the game was saved: all stays as it is
    const u32 done = ig_frame()->transitions_done;
    IG_CHECK(osk_app_load_state(img.data(), (u32)img.size()) == OSK_OK && ig_settle(done) && (ig_idle(60), plays(HUB) == "Trigger01") && plays(RINGS) == "Pos05",
             "after a load: the hub %s, the rings %s", plays(HUB).c_str(), plays(RINGS).c_str());
    push(0x1BA5Cu, HUB, "Trigger02", 7.23f, "the hub");
    push(0x1BA5Eu, HUB, "Complete", 3.3f, "the hub opens");
    IG_CHECK(ig_until(1200, [&] { return plays(LENS) == "Lower"; }), "the lens comes down (%s)", plays(LENS).c_str());
}

void ig_effects(const std::string &data) { // 24
    if (!ig_boot(data, IG_TAMRIEL, AT, 0.f, 13.f)) { IG_CHECK(false, "the game starts in the hills"); return; }
    ig_until(900, ig_arrived), ig_idle(60);
    ig_console("tgm"), ig_console("killall"), ig_read_boxes(true);
    const char *only = std::getenv("OSK_INGAME_ONLY");
    if (only && !strcmp(only, "storm")) { storm(); return; }
    if (only && !strcmp(only, "things")) { quest_things(), notes(); return; }
    if (only && !strcmp(only, "ocul")) { oculory(); return; }
    if (only && !strcmp(only, "mzark")) { mzark(); return; }
    if (only && !strcmp(only, "traps")) { burns_and_spikes(); return; }
    if (only && !strcmp(only, "posts")) { at_their_posts(); return; }
    if (only && !strcmp(only, "left")) { left_behind(); return; }
    if (only && !strcmp(only, "perks")) { perks(), perk_spells(), roll(); return; }
    if (only && !strcmp(only, "roll")) { roll(); return; }
    OskInventory *inv = osk_inv_player();

    oculory(), mzark(), burns_and_spikes(), left_behind(), quest_things(), notes(), ig_travel(IG_TAMRIEL, 0, AT, 0.f), ig_idle(60);

    // ---- a soul
    ig_console("player.additem 2e4e2 1");
    const s32 full = osk_inv_count(inv, PETTY_FULL);
    u32 foe = spawn(WOLF, 300.f);
    IG_CHECK(app_magic_spell_reaches(IG_PLAYER, SOUL_TRAP, foe, nullptr) > 0, "Soul Trap is on the wolf");
    ig_idle(5);
    IG_CHECK(app_magic_is_soul_trapped(foe), "and holds its soul");
    IG_CHECK(ig_fight(foe, IG_SWORD, 90.f, 12).dead || ig_health(foe) <= 0.f, "it dies of the sword");
    ig_until(120, [&] { return osk_inv_count(inv, PETTY_FULL) > full; });
    IG_CHECK(osk_inv_count(inv, PETTY_FULL) == full + 1 && !osk_inv_count(inv, PETTY), "a petty gem is full");
    ig_console("killall");

    // ---- chances
    foe = spawn(BANDIT, 600.f);
    int n = 0;
    for (int i = 0; i < 400; i++) {
        app_magic_enchant_strike(IG_PLAYER, PARALYSIS, foe, nullptr);
        n += app_magic_has_status(foe, OSK_MGEF_ARCH_PARALYSIS) != 0;
        app_magic_dispel(foe, 0), ig_idle(i % 8 == 7);
    }
    IG_CHECK(n > 0 && n < 400, "a paralysing sword does so now and then: %d of 400", n);
    app_magic_enchant_strike(IG_PLAYER, TRAPS, foe, nullptr), ig_idle(3);
    IG_CHECK(app_magic_is_soul_trapped(foe), "a sword of soul trapping traps");
    ig_console("player.additem 2e500 1"); // a black soul gem
    ig_until(400, [&] { return !app_magic_is_soul_trapped(foe); }), ig_idle(60);
    IG_CHECK(osk_inv_count(inv, BLACK) == 1 && !osk_actors_is_dead(foe), "it lets go of who lives, and the gem stays empty");
    app_magic_spell_reaches(IG_PLAYER, SOUL_TRAP, foe, nullptr), ig_idle(5);
    char kill[32];
    snprintf(kill, sizeof kill, "%08x.kill", foe), ig_console(kill);
    IG_CHECK(ig_until(120, [&] { return osk_inv_count(inv, BLACK_FULL) == 1 && !osk_inv_count(inv, BLACK); }), "however it dies, its soul is caught");
    foe = spawn(BANDIT, 600.f), ig_idle(5);

    // ---- who shows how
    app_magic_dispel(foe, 0);
    for (u32 w : {0x60294u, 0x60295u, 0x60296u}) osk_quest_set_word_state(ig_qs(), w, 3);
    osk_quest_add_spell(ig_qs(), IG_PLAYER, AURA, 1), ig_idle(40), app_magic_set_voice_recovery(0.f);
    ig_arm(IG_SHOUT, AURA), ig_hold(OSK_BTN_SQUARE, 50);
    IG_CHECK(ig_until(200, [&] { return app_magic_actor_shader(foe, nullptr) == 0xDC209u; }), "Aura Whisper lights up the bandit: %x", app_magic_actor_shader(foe, nullptr));
    ig_console("killall"), ig_idle(30);

    // ---- what theirs do
    static const struct { u32 npc, spell; const char *what; } k[] = {{SPIDER, 0x53476u, "a giant spider's bite"}, {ICE_WRAITH, 0xA26F4u, "an ice wraith's bite"}, {ALAIN, 0x435A3u, "Alain Dufont's freezing hammer"}};
    for (const auto &c : k) {
        app_magic_dispel(IG_PLAYER, 0);
        ig_stand(AT, 0.f);
        const u32 it = spawn(c.npc, 250.f);
        if (c.npc == ALAIN) ig_fight(it, IG_SWORD, 90.f, 4, true); // (he has nothing against anybody yet)
        IG_CHECK(ig_until(2400, [&] { return c.npc == ALAIN ? app_magic_actor_shader(IG_PLAYER, nullptr) == c.spell : on_player(c.spell); }), "%s leaves more than a wound", c.what);
        ig_console("killall"), ig_idle(60);
    }

    // ---- what the screen does by itself (app_flash.inc.h)
    app_magic_dispel(IG_PLAYER, 0);
    ig_console("player.restoreav health 1000"), ig_idle(120);
    IG_CHECK(!osk_imod_live(GET_HIT) && !osk_imod_live(LOW_HEALTH), "nothing on the screen");
    ig_stand(AT, 0.f);
    spawn(BANDIT, 200.f);
    IG_CHECK(ig_until(2400, [] { return osk_imod_live(GET_HIT) > 0; }), "a blow blurs it");
    ig_console("killall"), ig_idle(60);
    IG_CHECK(!osk_imod_live(GET_HIT), "for a moment");
    ig_console("tgm"), ig_console("player.damageav health 85");
    IG_CHECK(ig_until(10, [] { return osk_imod_live(LOW_HEALTH) == 1; }), "with little health it pulses");
    ig_idle(40);
    IG_CHECK(!osk_imod_live(LOW_HEALTH), "a second");
    IG_CHECK(ig_until(65, [] { return osk_imod_live(LOW_HEALTH) == 1; }), "every two");
    ig_console("player.restoreav health 1000"), ig_idle(75);
    IG_CHECK(!ig_until(150, [] { return osk_imod_live(LOW_HEALTH) > 0; }), "healed: no more");
    ig_console("tgm"); // (the bandits in the storm have killed him)
    storm();
    perks(), perk_spells(), roll();
    at_their_posts();
}
