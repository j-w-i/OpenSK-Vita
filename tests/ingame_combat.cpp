// Scenario 6: combat as the player feels it. By Riverwood, against bandits:
//   - what a blow takes from them on every difficulty
//   - an armoured one's armour counts its armour skill
//   - health, magicka and stamina come back at the race's rate, slower in a fight, at full rate when it is over
//   - the bar of whom the player fights is there while they fight, and gone when he dies or is left behind
//   - somebody who has lost the player searches, then lets the player be
//   - the magic menu shows only the categories the player has something in
extern "C" {
#include "actor/nav.h"
#include "game/collision.h"
#include "game/player_body.h"
}
#include "ingame_harness.h"
#include <cstdlib>

static const u32 BANDIT = 0x0001BCD8u; // EncBandit01Melee1HNordM

static u32 spawn(u32 base, IgV3 at, f32 heading) {
    const f32 p[3] = {at.x, at.y, at.z};
    const u32 ref = osk_quest_spawn(ig_qs(), base, p, heading, 0);
    ig_until(600, [&] { OskActorState s; return osk_actors_get_loaded(ref, &s) && osk_combatant_get(ref); });
    return ref;
}
static bool fighting(u32 ref) { const OskCombatant *c = osk_combatant_get(ref); return c && (c->flags & OSK_CBT_F_IN_COMBAT); }
static const OskAppCombatInfo *me() { return osk_app_combat_info(); }
static bool near_to(f32 a, f32 b, f32 rel) { return std::fabs(a - b) <= rel * std::fmax(std::fabs(b), 0.05f); }

static void play(int frames) { // of the game's own time: not while a message box holds it
    for (int f = 0, all = 0; f < frames && all < frames * 4; all++) {
        ig_idle(1);
        f += !osk_app_is_paused();
    }
}
// what comes back in `seconds` of value `av` (0..2), from 30% of it
static f32 comes_back(int av, f32 seconds) {
    static const char *const name[3] = {"health", "magicka", "stamina"};
    char line[96];
    const f32 max = me()->av_max[av];
    std::snprintf(line, sizeof line, "player.restoreav %s 9999", name[av]);
    ig_console(line);
    std::snprintf(line, sizeof line, "player.damageav %s %d", name[av], (int)(max * 0.7f));
    ig_console(line);
    const f32 from = me()->av[av];
    ig_until(30 * 20, [&] { return me()->av[av] > from + 0.001f; }); // (the pause a loss starts is over, and whatever else held it)
    const f32 a = me()->av[av];
    play((int)(seconds * 30.f));
    return me()->av[av] - a;
}
static bool bar_of(u32 ref) { return me()->enemy_bar == ref; }

static void put_away(u32 ref) {
    char line[32];
    std::snprintf(line, sizeof line, "prid %08X", (unsigned)ref);
    ig_console(line), ig_console("disable");
}
// It is to look for the player and fight the player, not who walks past (and is struck by them: that keeps its bar up)
static void alone_with(u32 ref) {
    for (const OskActorState &a : ig_actors())
        if (a.ref_id != ref && !a.dead) put_away(a.ref_id);
}
// Not in a niche or a coffin (where draugr wait)
static bool in_the_open(const f32 p[3]) {
    const f32 o[3] = {p[0], p[1], p[2] + 70.f};
    OskRayHit hit;
    for (int k = 0; k < 8; k++) {
        const f32 d[3] = {std::sin(k * 0.785f), std::cos(k * 0.785f), 0.f};
        if (osk_collision_raycast(osk_app_collision(), o, d, 60.f, &hit)) return false;
    }
    return true;
}
// Whoever hunts the player gets there: in three dungeons, from where one of their people stands to where another does.
// Pairs the navmesh joins; reached: near enough to strike, on the same floor.
static void chases() {
    static const struct { u32 cell; const char *name; } D[] = {{0x371DEu, "Bleak Falls Temple"}, {0x371DDu, "Bleak Falls Sanctum"}, {0x152C3u, "Alftand"}};
    int tried = 0, got = 0, walls = 0, off = 0, locked = 0;
    ig_console("tim");
    for (const auto &d : D) {
        u32 from = 0;
        IgV3 at{0.f, 0.f, 0.f};
        if (!ig_travel(0, d.cell, at, 0.f)) { ig_note("%s: not entered", d.name); continue; }
        ig_idle(30);
        std::vector<IgV3> spot;
        for (const OskActorState &a : ig_actors()) 
            for (int k = 0; !a.dead && k < 17; k++) { // there, or a few steps out of its niche
                const f32 out = k ? 90.f + 60.f * (f32)((k - 1) / 8) : 0.f;
                f32 p[3] = {a.pos[0] + out * std::sin(k * 0.785f), a.pos[1] + out * std::cos(k * 0.785f), a.pos[2] + 8.f};
                if (!osk_nav_locate(p, &p[2]) || std::fabs(p[2] - a.pos[2]) > 80.f || !in_the_open(p)) continue;
                spot.push_back({p[0], p[1], p[2]});
                break;
            }
        ig_console("tcai"); // (the others stay out of it until the hunter is there)
        for (const OskActorState &a : ig_actors()) osk_actors_command(a.ref_id, OSK_ACTOR_CMD_DIE);
        ig_console("tcai");
        int here = 0;
        for (size_t i = 0; i < spot.size() && here < 6; i++)
            for (size_t k = 0; k < spot.size() && here < 6; k++) {
                const f32 dd = ig_dist(spot[i], spot[k]), dx = spot[k].x - spot[i].x, dy = spot[k].y - spot[i].y;
                if (i == k || dd < 500.f || dd > 1500.f) continue;
                f32 pts[64][3];
                const f32 a[3] = {spot[i].x, spot[i].y, spot[i].z}, b[3] = {spot[k].x, spot[k].y, spot[k].z};
                const u32 n = osk_nav_find_path(a, b, pts, 64);
                if (n < 3) continue; // (straight there: no test)
                (void)dx, (void)dy;
                ig_stand({b[0], b[1], b[2] + 4.f}, 0.f);
                const u32 h = spawn(BANDIT, {a[0], a[1], a[2] + 4.f}, 0.f);
                OskCombatant *c = osk_combatant_get(h);
                if (!c) continue;
                ig_console("player.restoreav health 9999");
                c->flags |= OSK_CBT_F_HOSTILE | OSK_CBT_F_IN_COMBAT;
                f32 near = 1e9f, up = 0.f;
                int f = 0;
                bool there = false;
                IgV3 was{a[0], a[1], a[2] + 4.f};
                int astray = 0, w0 = walls, o0 = off;
                for (; f < 30 * 25 && !there; f++) {
                    c->lost_t = c->far_t = 0.f; // (it knows where the player is)
                    ig_idle(1);
                    OskActorState s;
                    if (!osk_actors_get_loaded(h, &s)) continue;
                    const IgV3 p = ig_player();
                    // its own way: no wall between one frame and the next, and floor (the navmesh) under it but for a jump off a ledge
                    const IgV3 at{s.pos[0], s.pos[1], s.pos[2]};
                    const f32 o[3] = {was.x, was.y, was.z + 70.f}, l = ig_dist(at, was), way[3] = {(at.x - was.x) / l, (at.y - was.y) / l, (at.z - was.z) / l};
                    OskRayHit hit;
                    if (l > 0.5f && osk_collision_raycast(osk_app_collision(), o, way, l, &hit)) {
                        walls++;
                        ig_note("through %08x at %.0f %.0f %.0f (normal %.1f %.1f %.1f)", hit.owner, (double)at.x, (double)at.y, (double)at.z, (double)hit.normal[0],
                                (double)hit.normal[1], (double)hit.normal[2]);
                    }
                    was = at;
                    f32 z;
                    const f32 w[3] = {at.x, at.y, at.z + 8.f};
                    astray = osk_nav_locate(w, &z) && std::fabs(z - at.z) < 80.f ? 0 : astray + 1;
                    if (astray == 45) off++, ig_note("off the navmesh at %.0f %.0f %.0f", (double)at.x, (double)at.y, (double)at.z);
                    const f32 r = std::hypot(s.pos[0] - p.x, s.pos[1] - p.y);
                    if (r < near) near = r, up = s.pos[2] - p.z;
                    there = r < 190.f && std::fabs(s.pos[2] - p.z) < 120.f;
                }
                if (ig_player().z < b[2] - 300.f || ig_dist(ig_player(), {b[0], b[1], b[2]}) > 400.f) { // (fell, or was put back where he last stood)
                    ig_note("%s: no floor where the player was put (%.0f %.0f %.0f)", d.name, (double)b[0], (double)b[1], (double)b[2]); osk_actors_command(h, OSK_ACTOR_CMD_DIE), walls = w0, off = o0; continue; }
                if (!there) { // is there a way but through a door that is locked?
                    OskActorState at_door;
                    osk_actors_get_loaded(h, &at_door);
                    const u32 tk = osk_nav_request_hunt(at_door.pos, b, 1);
                    int found = 0;
                    ig_until(90, [&] { u32 k = 0; return (found = tk ? osk_nav_poll(tk, pts, 64, &k) : -1) != 0; });
                    if (found < 0) {
                        locked++, off = o0; // (it waits on the door's sill, a step off the navmesh)
                        ig_note("%s: a locked door between them, it stands at %.0f %.0f %.0f", d.name, (double)at_door.pos[0], (double)at_door.pos[1], (double)at_door.pos[2]);
                        osk_actors_command(h, OSK_ACTOR_CMD_DIE);
                        continue;
                    }
                }
                if (there) off = o0; // (down the side of a stair, and on)
                tried++, here++, got += there;
                ig_note("chase %s: %4.0f away, %u corners, %.0f up: %s after %.1f s (nearest %.0f, %.0f up)", d.name, (double)dd, n, (double)(a[2] - b[2]),
                        there ? "there" : "NOT there", (double)f / 30., (double)near, (double)up);
                osk_actors_command(h, OSK_ACTOR_CMD_DIE);
                c->flags |= OSK_CBT_F_DEAD, c->av.cur[0] = 0.f;
                from++;
            }
    }
    ig_console("tim");
    IG_CHECK(tried >= 8 && got * 10 >= tried * 9, "hunters reach the player: %d of %d", got, tried);
    ig_note("%d could not: a locked door", locked);
    // (one: a leaning wall of ice in Alftand that the navmesh's own way brushes)
    IG_CHECK(walls <= 1 && off == 0, "none goes through a wall or a locked door (%d) or stays off the floor (%d)", walls, off);
}

// Beasts longer than they are wide: they come near enough to bite, do not stand in the player and do not push them along.
static void beasts() {
    static const struct { u32 base; const char *name; } B[] = {{0x23ABEu, "wolf"}, {0x23ABEu, "second wolf"}, {0x23ABEu, "third wolf"}, {0x23ABEu, "fourth wolf"}, {0x23A8Au, "bear"}, {0x23AB4u, "mammoth"}, {0x23AB2u, "horse"}, {0x23AB5u, "sabre cat"}};
    const IgV3 field{23260.f, -44476.f, -8.f};
    ig_travel(IG_TAMRIEL, 0, field, 2.3f);
    ig_console("player.setav health 100000");
    ig_console("tim");
    for (const auto &b : B) {
        ig_stand(field, 2.3f);
        ig_idle(30);
        const IgV3 p0 = ig_player();
        f32 hd = 0.f;
        for (int k = 0; k < 16; k++) { // (a side with nothing in the way at the height of its knees)
            hd = (f32)k * 0.3927f;
            if (ig_ray_clear({p0.x, p0.y, p0.z + 35.f}, {p0.x + 600.f * std::sin(hd), p0.y + 600.f * std::cos(hd), p0.z + 35.f})) break;
        }
        const u32 h = spawn(b.base, {p0.x + 420.f * std::sin(hd), p0.y + 420.f * std::cos(hd), p0.z + 20.f}, hd + 3.14159f);
        OskCombatant *c = osk_combatant_get(h);
        IG_CHECK(c != nullptr, "a %s %08X", b.name, (unsigned)h);
        if (!c) continue;
        c->flags |= OSK_CBT_F_HOSTILE | OSK_CBT_F_IN_COMBAT;
        ig_console("player.restoreav health 9999");
        f32 gap = 1e9f, far = 0.f, half = 0.f, reach = 1e9f;
        for (int f = 0; f < 30 * 14; f++) {
            c->lost_t = c->far_t = 0.f;
            if (f % 30 == 0) alone_with(h);
            ig_idle(1);
            OskActorState s;
            if (!osk_actors_get_loaded(h, &s)) continue;
            const IgV3 p = ig_player();
            const f32 dx = p.x - s.pos[0], dy = p.y - s.pos[1], along = dx * std::sin(s.heading) + dy * std::cos(s.heading);
            const f32 on = std::fmax(-s.body_half_len, std::fmin(s.body_half_len, along));
            const f32 g = std::hypot(dx - on * std::sin(s.heading), dy - on * std::cos(s.heading)) - s.body_radius;
            half = s.body_half_len;
            if (g < gap) gap = g;
            reach = std::fmin(reach, std::hypot(dx, dy));
            far = std::fmax(far, std::hypot(p.x - p0.x, p.y - p0.y));
        }
        OskActorState end;
        if (reach >= 250.f + half && osk_actors_get_loaded(h, &end) && std::hypot(end.pos[0] - p0.x, end.pos[1] - p0.y) > 1500.f) { // (a horse now and then takes fright)
            ig_note("the %s runs away", b.name);
            osk_actors_command(h, OSK_ACTOR_CMD_DIE);
            continue;
        }
        IG_CHECK(reach < 250.f + half, "the %s comes to the player: %.0f", b.name, (double)reach);
        IG_CHECK(gap > 20.f, "the %s does not stand in the player: %.0f from its flesh to their middle", b.name, (double)gap);
        IG_CHECK(far < 40.f, "the %s does not push the player along: %.0f", b.name, (double)far);
        osk_actors_command(h, OSK_ACTOR_CMD_DIE);
        c->flags |= OSK_CBT_F_DEAD, c->av.cur[0] = 0.f;
        ig_idle(60);
    }
    ig_console("tim");
}
// Someone who runs from a fight gets away: what hunts him stops where its fight ends, and gives up (osk_combat_area).
static void gets_away() {
    static const struct { u32 base; const char *name; } B[] = {{0x23AB4u, "mammoth"}, {0x23ABEu, "wolf"}, {BANDIT, "bandit"}};
    ig_console("player.setav health 100000");
    ig_console("player.setav speedmult 150");
    f32 hd = 0.f, open = 0.f;
    IgV3 plain{};
    for (const IgV3 at : {IgV3{18500.f, -9000.f, -4200.f}, IgV3{13000.f, -9000.f, -3000.f}, IgV3{10000.f, -14000.f, -3000.f}, IgV3{26000.f, -16000.f, -3000.f}}) { // where he has room to run, and which way
        if (open >= 6500.f) break;
        if (!ig_travel(IG_TAMRIEL, 0, at, 0.f)) { IG_CHECK(false, "to the plains"); return; }
        ig_until(900, ig_arrived);
        ig_console("tcai");
        const IgV3 there = ig_player();
        for (int k = 0; k < 12 && open < 6500.f; k++) {
            const f32 h = (f32)k * 0.5236f;
            ig_stand(there, h);
            ig_idle(20);
            const IgV3 a = ig_player();
            ig_hold(0, 60, 0.f, 1.f);
            if (ig_dist(a, ig_player()) < 400.f) continue; // (against a wall)
            ig_hold(0, 30 * 16, 0.f, 1.f); // (farther than the 5000 he runs below: behind 4900 to the east is a nook between two rocks)
            const f32 d = ig_dist(a, ig_player());
            if (d > open) open = d, hd = h, plain = there;
        }
        ig_console("tcai");
    }
    ig_note("the plains are open to %.0f degrees at %.0f %.0f: %.0f", (double)hd * 57.3, (double)plain.x, (double)plain.y, (double)open);
    for (const auto &b : B) {
        if (!ig_travel(IG_TAMRIEL, 0, plain, hd)) { IG_CHECK(false, "to the plains"); return; }
        ig_until(900, ig_arrived);
        ig_idle(60);
        const IgV3 p0 = ig_player();
        const u32 h = spawn(b.base, {p0.x + 500.f * std::sin(hd + 0.5f), p0.y + 500.f * std::cos(hd + 0.5f), p0.z + 60.f}, hd + 3.14159f);
        OskCombatant *c = osk_combatant_get(h);
        IG_CHECK(c != nullptr, "a %s %08X", b.name, (unsigned)h);
        if (!c) continue;
        c->flags |= OSK_CBT_F_HOSTILE | OSK_CBT_F_IN_COMBAT;
        IgV3 from{};
        f32 far = 0.f, ran = 0.f, past = 0.f; // past: from where its fight is, which goes along while the player sees it (a wolf runs past them)
        int hunts = 0, over = -1, still = 0;
        IgV3 was{}, last{};
        bool held = false;
        for (int f = 0; f < 30 * 130 && over < 0; f++) {
            if (f % 30 == 0) alone_with(h);
            if (f % 30 == 0) held = ig_dist(ig_player(), last) < 60.f, last = ig_player();
            if (ran < 9000.f && f < 30 * 45) ig_hold(0, 1, held ? 1.f : 0.f, held ? 0.f : 1.f); // round it, when it stands in the way
            else ig_idle(1);
            OskActorState s;
            if (!osk_actors_get_loaded(h, &s)) { over = f; break; }
            if (!f) from = {s.pos[0], s.pos[1], s.pos[2]};
            const IgV3 p = ig_player();
            ran = ig_dist(p, p0);
            far = std::fmax(far, ig_dist(from, {s.pos[0], s.pos[1], s.pos[2]}));
            hunts += far > 600.f;
            if (c->area_on) past = std::fmax(past, ig_dist({c->area[0], c->area[1], c->area[2]}, {s.pos[0], s.pos[1], s.pos[2]}));
            still = ig_dist(was, {s.pos[0], s.pos[1], s.pos[2]}) < 60.f ? still + 1 : 0;
            if (!still) was = {s.pos[0], s.pos[1], s.pos[2]};
            if (far > 3000.f && still > 30 * 8) break; // it stands there
            if (!(c->flags & OSK_CBT_F_IN_COMBAT)) over = f;
        }
        IG_CHECK(ran > 5000.f && hunts > 0, "the player ran %.0f from the %s, and it came after them", (double)ran, b.name);
        IG_CHECK(past < OSK_AREA_RADIUS + 300.f, "the %s hunts them no farther than its fight reaches: %.0f", b.name, (double)past);
        if (b.base != 0x23ABEu) IG_CHECK(over >= 0 || still > 30 * 8, "and %s", over >= 0 ? "lets them be" : "stays there, looking after them");
        osk_actors_command(h, OSK_ACTOR_CMD_DIE);
        c->flags |= OSK_CBT_F_DEAD, c->av.cur[0] = 0.f;
    }
    ig_console("player.setav speedmult 100");
}
// The Sleeping Giant's guest rooms have one way in, a door that is only closed: a bandit opens it, a wolf (RACE: Can't Open Doors)
// stays outside, and neither goes through its leaf.
static void doors() {
    const u32 INN = 0x133C6u;
    static const struct { u32 door; f32 x, y, into; } D[] = {{0xE3A79u, -1024.f, 415.f, 1.f}, {0xE3A7Bu, -768.f, -418.f, -1.f}};
    ig_console("tim");
    for (int wolf = 1; wolf >= 0; wolf--)
        for (const auto &d : D) {
            const char *who = wolf ? "wolf" : "bandit";
            if (!ig_travel(0, INN, {d.x, d.y + d.into * 140.f, 10.f}, 0.f)) { IG_CHECK(false, "into the inn"); return; }
            ig_until(600, ig_arrived);
            const f32 room[3] = {d.x + (d.into > 0.f ? 50.f : -50.f), d.y + d.into * 140.f, 10.f}, hall[3] = {d.x + (d.into > 0.f ? 50.f : -50.f), d.y - d.into * 220.f, 10.f};
            f32 z = 0.f, zh = 0.f;
            IG_CHECK(osk_nav_locate(room, &z) && osk_nav_locate(hall, &zh), "floor on both sides of the door %06X", (unsigned)d.door);
            ig_stand({room[0], room[1], z + 4.f}, 0.f);
            for (const OskActorState &a : ig_actors()) if (!a.dead) put_away(a.ref_id);
            if (osk_quest_door_open(ig_qs(), d.door)) osk_quest_door_use(ig_qs(), d.door, 0, 0x14u), ig_idle(60);
            const bool shut = !osk_quest_door_open(ig_qs(), d.door);
            int slits = 0;
            for (int a = -20; a <= 120 && shut; a += 4) // (a line between the bodies slipped through beside the leaf, and the wolf's teeth with it)
                for (int b = 10; b <= 90; b += 8) {
                    const f32 from[3] = {d.x + d.into * a, d.y - d.into * 28.f, z}, to[3] = {d.x + d.into * b, d.y + d.into * 70.f, z};
                    slits += !osk_app_walled(from, 60.f, to, 128.f);
                }
            IG_CHECK(!slits, "no blow finds a way past the shut door (from %d of 396 places)", slits);
            const u32 h = spawn(wolf ? 0x23ABEu : BANDIT, {hall[0], hall[1], zh + 4.f}, d.into > 0.f ? 0.f : (f32)M_PI);
            OskCombatant *c = osk_combatant_get(h);
            IG_CHECK(shut && c, "the door is shut, a %s before it", who);
            if (!c) continue;
            c->flags |= OSK_CBT_F_HOSTILE | OSK_CBT_F_IN_COMBAT;
            bool opened = false, in = false;
            const u32 taken = me()->hits_taken;
            for (int f = 0; f < 30 * 12; f++) {
                c->lost_t = c->far_t = 0.f;
                if (f % 30 == 0) alone_with(h);
                ig_idle(1);
                opened |= osk_quest_door_open(ig_qs(), d.door) != 0;
                OskActorState s;
                if (osk_actors_get_loaded(h, &s)) in |= (s.pos[1] - d.y) * d.into > 30.f;
            }
            const bool struck = me()->hits_taken > taken; // (a bandit's reach is enough from the doorway)
            IG_CHECK(wolf ? !opened && !in && !struck : opened && struck, "the %s %s the door, %s, and %s the player", who, opened ? "opens" : "does not open",
                     in ? "comes in" : "stays before it", struck ? "strikes" : "does not reach");
            osk_actors_command(h, OSK_ACTOR_CMD_DIE);
            c->flags |= OSK_CBT_F_DEAD, c->av.cur[0] = 0.f;
        }
    ig_console("tim");
}
static void categories(const char *when, const std::set<std::string> &want) {
    osk_ui_open(OSK_UI_MAGIC);
    IG_CHECK(ig_menu_up(OSK_UI_MAGIC), "%s: the magic menu opens", when);
    ig_idle(10);
    static const char *const cat[] = {"FAVORITES", "ALL", "ALTERATION", "ILLUSION", "DESTRUCTION", "CONJURATION", "RESTORATION", "SHOUTS", "POWERS", "ACTIVE EFFECTS"};
    std::string shown, expect;
    for (int i = 0; i < 10; i++) {
        const double f = ig_movie("Menu_mc.InventoryLists_mc.CategoriesListHolder.List_mc.entryList." + std::to_string(i) + ".filterFlag");
        if (f > 0.) shown += std::string(cat[i]) + " ";
        if (want.count(cat[i])) expect += std::string(cat[i]) + " ";
    }
    IG_CHECK(shown == expect, "%s: categories %sshown (expected %s)", when, shown.c_str(), expect.c_str());
    ig_menus_close();
}

void ig_combat(const std::string &data) {
    if (std::getenv("IG_CHASE") || std::getenv("IG_BEASTS") || std::getenv("IG_DOORS") || std::getenv("IG_AWAY")) { // (that part alone)
        if (ig_boot(data, IG_TAMRIEL, {23260.f, -44476.f, -8.f}, 2.3f, 12.f)) std::getenv("IG_CHASE") ? chases() : std::getenv("IG_AWAY") ? gets_away() : std::getenv("IG_DOORS") ? doors() : beasts();
        ig_shutdown();
        return;
    }
    if (!ig_boot(data, IG_TAMRIEL, {23260.f, -44476.f, -8.f}, 2.3f, 12.f)) { IG_CHECK(false, "the game starts by Riverwood"); return; }
    ig_read_boxes(true);
    ig_until(6000, ig_arrived); // (nothing comes back behind the loading screen)
    ig_idle(90);
    const IgV3 at = ig_player();
    OskCombatGmst g;
    osk_combat_gmst_defaults(&g);

    // 1. the magic menu before there is anything of a kind in it, and with it
    OskUiSpell sp[128];
    const u32 n = osk_app_ui_magic()->list(sp, 128);
    for (u32 i = 0; i < n; i++) ig_note("has %08X kind %d", (unsigned)sp[i].form, sp[i].kind);
    // (Flames, Healing, Battle Cry; what the race resists is an effect that shows)
    categories("a new player", {"ALL", "DESTRUCTION", "RESTORATION", "POWERS", "ACTIVE EFFECTS"});

    // 2. what comes back, out of a fight
    f32 calm[3];
    for (int k = 0; k < 3; k++) calm[k] = comes_back(k, 2.f);
    const f32 want[3] = {0.007f, 0.03f, 0.05f}; // RACE NordRace: health, magicka, stamina a second, of the maximum
    for (int k = 0; k < 3; k++)
        IG_CHECK(near_to(calm[k], want[k] * 2.f * me()->av_max[k], 0.05f), "out of a fight %.2f of value %d come back in 2 s (%.2f)", (double)calm[k], k,
                 (double)(want[k] * 2.f * me()->av_max[k]));

    // 3. a bandit: the fight, the bar
    f32 hd = 2.3f;
    for (int k = 0; k < 16; k++) {
        const f32 h = 2.3f + (f32)k * 0.3927f;
        if (ig_ray_clear({at.x, at.y, at.z + 100.f}, {at.x + 700.f * std::sin(h), at.y + 700.f * std::cos(h), at.z + 100.f})) { hd = h; break; }
    }
    const u32 b = spawn(BANDIT, {at.x + 500.f * std::sin(hd), at.y + 500.f * std::cos(hd), at.z + 20.f}, hd + 3.14159f);
    OskCombatant *c = osk_combatant_get(b);
    IG_CHECK(c != nullptr, "a bandit %08X is there", (unsigned)b);
    if (!c) return;
    f32 raw = 0.f;
    osk_actors_armor(b, &raw, nullptr, nullptr);
    if (raw > 0.f) IG_CHECK(c->def.armor_rating > raw * 1.05f, "its armour counts its skill: %.1f of rating %.1f", (double)c->def.armor_rating, (double)raw);
    alone_with(b); // (whoever walks by is nearer to it than the player)
    IG_CHECK(ig_until(30 * 10, [&] { return fighting(b); }), "it attacks the player");
    c->av.base[0] = c->av.cur[0] = 5000.f;

    ig_console("player.setav health 5000");
    for (int k = 0; k < 3; k++) { // in a fight: health x 0.7, magicka x 0.33, stamina x 0.35 (blows cost health: only what comes between)
        if (!k) continue;
        const f32 got = comes_back(k, 2.f), w = calm[k] * (k == 1 ? 0.33f : 0.35f);
        IG_CHECK(me()->in_combat && near_to(got, w, 0.08f), "in a fight %.2f of value %d come back in 2 s (%.2f)", (double)got, k, (double)w);
    }

    // 4. the same blow on every difficulty: the setting's share (blocked ones aside), Skyrim.esm / Update.esm
    static const f32 by_pc[OSK_DIFF_COUNT] = {2.f, 1.5f, 1.f, 0.75f, 0.5f, 0.25f};
    f32 blow[OSK_DIFF_COUNT] = {};
    for (int t = 0; t < OSK_DIFF_COUNT; t++) {
        osk_combat_set_difficulty(t, &g);
        for (int k = 0; k < 9; k++) {
            alone_with(b);
            c->av.cur[0] = 5000.f;
            const u32 hits = me()->npc_hits;
            ig_fight(b, IG_SWORD, 90.f, 3, true);
            if (me()->npc_hits > hits) blow[t] = std::fmax(blow[t], me()->last_blow); // (the most: not blocked)
        }
    }
    for (int t = 0; t < OSK_DIFF_COUNT; t++)
        IG_CHECK(blow[t] > 0.f && near_to(blow[t], blow[OSK_DIFF_ADEPT] * by_pc[t], 0.03f), "difficulty %d: a blow takes %.2f (%.2f)", t, (double)blow[t],
                 (double)(blow[OSK_DIFF_ADEPT] * by_pc[t]));
    osk_combat_set_difficulty(OSK_DIFF_ADEPT, &g);

    // 4a. a perk of whoever strikes and one of whoever is struck: PowerOrcBerserk deals x2 and takes x0.5
    const f32 plain = blow[OSK_DIFF_ADEPT];
    const auto best_blow = [&] {
        f32 most = 0.f;
        for (int k = 0; k < 9; k++) {
            alone_with(b);
            c->av.cur[0] = 5000.f;
            const u32 hits = me()->npc_hits;
            ig_fight(b, IG_SWORD, 90.f, 3, true);
            if (me()->npc_hits > hits) most = std::fmax(most, me()->last_blow);
        }
        return most;
    };
    char line[64];
    std::snprintf(line, sizeof line, "%08X.addperk 000E40C0", (unsigned)b);
    ig_console(line);
    const f32 taken = best_blow();
    IG_CHECK(near_to(taken, plain * 0.5f, 0.03f), "the bandit's own perk halves the blow: %.2f of %.2f", (double)taken, (double)plain);
    ig_console("player.addperk 000E40C0");
    const f32 both = best_blow();
    IG_CHECK(near_to(both, plain, 0.03f), "the player's doubles it: %.2f (%.2f)", (double)both, (double)plain);
    ig_console("player.removeperk 000E40C0");

    IG_CHECK(ig_until(60, [&] { return bar_of(b); }), "its health bar is on the screen");

    // 4b. immortal (console: tim): a deadly blow leaves one point, and the player on its feet
    ig_console("tim");
    ig_console("player.damageav health 99999");
    ig_idle(5);
    IG_CHECK(!me()->dead && me()->action != OSK_BODY_ACT_DEATH && me()->av[0] >= 1.f, "tim: up again (action %u, health %.1f)", (unsigned)me()->action,
             (double)me()->av[0]);
    ig_console("player.restoreav health 99999");
    ig_console("tim");

    // 5. it loses the player: it searches, then gives up, and the player mends at full rate again
    c->last_hit_t = 100.f;
    ig_lower();
    ig_stand({at.x - 3500.f * std::sin(hd), at.y - 3500.f * std::cos(hd), at.z}, hd);
    ig_console("tdetect"); // (nobody sees or hears the player from now on)
    c->lost_t = 0.f; // (it may have lost sight of the player while the sword was put away)
    int searching = -1, over = -1;
    for (int f = 0; f < 30 * 50 && over < 0; f++) {
        if (f % 60 == 0) alone_with(b);
        ig_idle(1);
        if (searching < 0 && c->searches) searching = f;
        if (!fighting(b)) over = f;
    }
    IG_CHECK(searching > 30 * 9 && searching < 30 * 12, "it searches 10 s after it lost the player (%.1f s)", (double)searching / 30.);
    IG_CHECK(over > 30 * 38 && over < 30 * 43, "and gives up 30 s later (%.1f s)", (double)over / 30.);
    ig_idle(30 * 3);
    IG_CHECK(!me()->in_combat, "the player is out of the fight");
    IG_CHECK(!bar_of(b), "its bar is gone");
    ig_console("tdetect");

    // 6. a new fight, left behind: no bar, no fight
    alone_with(b);
    ig_console("set gamehour to 12"); // (in a dark corner it does not, 250 units off: the light counts)
    bool seen = false;
    for (int k = 0; k < 16 && !seen; k++) { // (it walks about: from where it is now, a side without a wall or a rise between them)
        OskActorState bs{};
        osk_actors_get_loaded(b, &bs);
        const f32 to = bs.heading + (f32)k * 0.3927f;
        ig_stand({bs.pos[0] + 250.f * std::sin(to), bs.pos[1] + 250.f * std::cos(to), bs.pos[2] + 10.f}, to + 3.14159f);
        osk_actors_get_loaded(b, &bs);
        const IgV3 me_at = ig_player();
        const f32 o[3] = {bs.pos[0], bs.pos[1], bs.pos[2] + 100.f}, w[3] = {me_at.x - o[0], me_at.y - o[1], me_at.z + 90.f - o[2]};
        const f32 l = std::sqrt(w[0] * w[0] + w[1] * w[1] + w[2] * w[2]), u[3] = {w[0] / l, w[1] / l, w[2] / l};
        OskRayHit hit;
        seen = !osk_collision_raycast(osk_app_collision(), o, u, l, &hit);
    }
    IG_CHECK(seen, "a place in its sight");
    for (int i = 0; i < 20 && !fighting(b); i++) ig_hold(0, 30, i & 1 ? -0.6f : 0.6f, 0.f); // to and fro: who moves is heard, too
    IG_CHECK(fighting(b), "it sees the player again");
    ig_fight(b, IG_SWORD, 90.f, 4, true);
    IG_CHECK(ig_until(60, [&] { return bar_of(b); }), "the bar is there again");
    IG_CHECK(ig_travel(IG_TAMRIEL, 0, {13000.f, -9000.f, -3000.f}, 0.f), "the player goes far away");
    ig_idle(60);
    IG_CHECK(!bar_of(b) && !me()->in_combat, "left behind: no bar, no fight");

    // 7. killed: the bar goes with it
    const IgV3 p = ig_player();
    const u32 d = spawn(BANDIT, {p.x + 200.f, p.y, p.z + 20.f}, 0.f);
    OskCombatant *dc = osk_combatant_get(d);
    IG_CHECK(dc != nullptr, "another bandit %08X", (unsigned)d);
    if (dc) {
        ig_fight(d, IG_SWORD, 90.f, 6, true);
        IG_CHECK(bar_of(d), "his bar");
        dc->av.cur[0] = 1.f;
        const IgFight f = ig_fight(d, IG_SWORD, 90.f, 8);
        ig_until(600, [] { return !osk_app_finishing(); }); // (it may be a finishing move)
        IG_CHECK(f.dead || ig_health(d) <= 0.f, "he dies of the next blow");
        ig_idle(2);
        IG_CHECK(!bar_of(d), "and his bar is gone at once");
    }
    if (!std::getenv("IG_NO_CHASE")) beasts(), doors(), gets_away(), chases();
    ig_budget("the fights");
    ig_shutdown();
}
