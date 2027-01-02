// engine/actor/schedule.c, issue #10 runtime parts over hand-built PACK / ASCH / ADOR tables:
//  - condition hook: conditional packages run only when the hook says true (quest stage set since game start)
//  - target hook: alias packages / location-less travel packages run where the hook says, skipped without it
//  - multi-hop door routing (exterior -> house -> cellar)
//  - off-screen travel time (OSK_SCHED_TRAVEL_TIME) instead of appearing at once; clock jumps arrive at once
// Default behaviour without hooks is covered by oskc_package_test.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

extern "C" {
#include "actor/schedule.h"
}
#include <osk/cell_ext.h>
#include <osk/packages.h>

static int g_fail = 0, g_checks = 0;
#define CHECK(c)                                                                          \
    do {                                                                                  \
        g_checks++;                                                                       \
        if (!(c)) { g_fail++; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } \
    } while (0)

// OSKR table: rows sorted by key, lists appended.
template <class Row>
static std::vector<u8> table(u32 fourcc, std::vector<std::pair<u32, Row>> rows, const std::vector<u32> &lists = {}) {
    std::sort(rows.begin(), rows.end(), [](auto &a, auto &b) { return a.first < b.first; });
    OskRecTableHeader h{};
    h.magic = OSK_RECORDS_MAGIC;
    h.version = OSK_RECORDS_VERSION;
    h.rec_type = fourcc;
    h.count = (u32)rows.size();
    h.row_size = sizeof(Row);
    h.keys_offset = 64;
    h.rows_offset = (u32)((64 + rows.size() * 4 + 15) & ~(size_t)15);
    h.lists_offset = (u32)((h.rows_offset + rows.size() * sizeof(Row) + 15) & ~(size_t)15);
    h.lists_count = (u32)lists.size();
    std::vector<u8> out(h.lists_offset + lists.size() * 4, 0);
    std::memcpy(out.data(), &h, sizeof h);
    for (size_t i = 0; i < rows.size(); i++) {
        std::memcpy(out.data() + 64 + i * 4, &rows[i].first, 4);
        std::memcpy(out.data() + h.rows_offset + i * sizeof(Row), &rows[i].second, sizeof(Row));
    }
    if (!lists.empty()) std::memcpy(out.data() + h.lists_offset, lists.data(), lists.size() * 4);
    return out;
}

enum : u32 {
    WRLD = 0x3C, EXTC = 0x9000, HOUSE = 0xA00, CELLAR = 0xB00,
    DOOR_EA = 0x501, DOOR_AE = 0x502, DOOR_AB = 0x503, DOOR_BA = 0x504,
    P_QUEST = 0x601, P_ALIAS = 0x602, P_TRAVEL = 0x603, P_HOME = 0x604, P_FIELD = 0x605,
    ACTOR = 0x700,
};

static OskRecPackage pack(u8 proc, u8 flags, u8 loc_type) {
    OskRecPackage p{};
    p.proc = proc;
    p.flags = flags;
    p.loc_type = loc_type;
    p.month = -1;
    p.day_of_week = -1;
    p.hour = -1;
    p.target_type = -1;
    return p;
}
static OskDoorLink door(u32 self, u32 partner, u32 dest_world, u32 dest_cell, f32 x, f32 y) {
    OskDoorLink l{};
    l.ref_form_id = self;
    l.ref_index = 0xFFFF;
    l.dest_door_form_id = partner;
    l.dest_world_form_id = dest_world;
    l.dest_cell_form_id = dest_cell;
    if (!dest_world) l.flags = OSK_DOORLINK_DEST_INTERIOR;
    l.dest_pos[0] = x;
    l.dest_pos[1] = y;
    return l;
}
static void entry(std::vector<u32> &l, u32 pk, u32 world, u32 cell, f32 x, f32 y, f32 radius, u32 flags) {
    OskRecSchedEntry e{};
    e.package = pk;
    e.world = world;
    e.cell = world ? EXTC : cell;
    e.pos[0] = x;
    e.pos[1] = y;
    e.radius = radius;
    e.flags = flags | (world ? OSK_SCHED_F_EXTERIOR : 0u);
    u32 w[8];
    std::memcpy(w, &e, 32);
    l.insert(l.end(), w, w + 8);
}

// hooks
static int g_stage;          // quest stage: P_QUEST's conditions need stage >= 10
static int g_alias_filled;   // P_ALIAS's alias has a reference
static int g_cond_calls;
static int cond(void *, u32 pk, u32 ref) {
    g_cond_calls++;
    if (ref != ACTOR) return -1;
    return pk == P_QUEST ? (g_stage >= 10) : -1;
}
static int target(void *, u32 pk, u32 ref, OskSchedLoc *loc, f32 pos[3]) {
    if (ref != ACTOR) return 0;
    if (pk == P_ALIAS && g_alias_filled) {
        if (loc) *loc = OskSchedLoc{0, CELLAR};
        if (pos) pos[0] = 30.f, pos[1] = 40.f, pos[2] = 0.f;
        return 1;
    }
    if (pk == P_TRAVEL) {  // travel destination from the procedure tree: the field outside
        if (loc) *loc = OskSchedLoc{WRLD, 0};
        if (pos) pos[0] = 3000.f, pos[1] = 0.f, pos[2] = 0.f;
        return 1;
    }
    return 0;
}

int main() {
    // ---- tables ----
    auto pk = table<OskRecPackage>(
        OSK_FOURCC('P', 'A', 'C', 'K'),
        {{P_QUEST, pack(OSK_PROC_SANDBOX, OSK_PACKF_CONDITIONS | OSK_PACKF_COND_STATIC_FALSE | OSK_PACKF_QUEST, OSK_PLOC_NEAR_REF)},
         {P_ALIAS, pack(OSK_PROC_TRAVEL, OSK_PACKF_ALIAS, OSK_PLOC_ALIAS_REF)},
         {P_TRAVEL, pack(OSK_PROC_TRAVEL, 0, OSK_PLOC_NONE)},
         {P_HOME, pack(OSK_PROC_SANDBOX, 0, OSK_PLOC_IN_CELL)},
         {P_FIELD, pack(OSK_PROC_SANDBOX, 0, OSK_PLOC_NEAR_REF)}});
    // doors: exterior <-> house <-> cellar (the cellar has no exterior door)
    auto ador = table<OskDoorLink>(OSK_FOURCC('A', 'D', 'O', 'R'),
                                   {{DOOR_EA, door(DOOR_EA, DOOR_AE, 0, HOUSE, 10, 0)},      // outside -> house marker
                                    {DOOR_AE, door(DOOR_AE, DOOR_EA, WRLD, EXTC, 400, 400)}, // house -> outside marker
                                    {DOOR_AB, door(DOOR_AB, DOOR_BA, 0, CELLAR, 5, 5)},      // house -> cellar marker
                                    {DOOR_BA, door(DOOR_BA, DOOR_AB, 0, HOUSE, 200, 0)}});   // cellar -> house marker
    std::vector<u32> lists;
    entry(lists, P_QUEST, 0, CELLAR, 50, 50, 300, 0);
    entry(lists, P_ALIAS, 0, 0, 0, 0, 300, OSK_SCHED_F_STAY);
    entry(lists, P_TRAVEL, 0, 0, 0, 0, 300, OSK_SCHED_F_STAY);
    entry(lists, P_HOME, 0, HOUSE, -50, 0, 300, 0);
    OskRecActorSched as{};
    as.npc = 0x800;
    as.entries = {0, 4};
    auto asch = table<OskRecActorSched>(OSK_FOURCC('A', 'S', 'C', 'H'), {{ACTOR, as}}, lists);
    OskSchedTables t = {pk.data(), asch.data(), ador.data()};
    const OskRecActorSched *row = (const OskRecActorSched *)osk_rec_find(asch.data(), ACTOR);
    CHECK(row && row->entries.count == 4);

    // ---- without hooks: v1 behaviour (static-false and alias / location-less travel skipped) ----
    osk_sched_set_hooks(nullptr);
    CHECK(osk_sched_hooks() == nullptr);
    CHECK(osk_sched_pick(&t, row, 12.f, 0, 0) == 3);
    CHECK(osk_sched_pick(&t, row, 12.f, 0, OSK_SCHED_ALLOW_CONDITIONAL) == 3);
    CHECK(osk_sched_pick_ref(&t, row, 12.f, 0, OSK_SCHED_ALLOW_CONDITIONAL, ACTOR) == 3);

    // ---- condition hook only ----
    osk_sched_set_cond_fn(cond, nullptr);
    CHECK(osk_sched_hooks() != nullptr);
    g_stage = 0;
    CHECK(osk_sched_pick_ref(&t, row, 12.f, 0, OSK_SCHED_ALLOW_CONDITIONAL, ACTOR) == 3);  // stage < 10: home
    g_stage = 10;
    g_cond_calls = 0;
    CHECK(osk_sched_pick_ref(&t, row, 12.f, 0, OSK_SCHED_ALLOW_CONDITIONAL, ACTOR) == 0);  // quest package now runs
    CHECK(g_cond_calls == 1);
    CHECK(osk_sched_pick_ref(&t, row, 12.f, 0, 0, ACTOR) == 3);            // not allowed: conditions not evaluated
    CHECK(osk_sched_pick(&t, row, 12.f, 0, OSK_SCHED_ALLOW_CONDITIONAL) == 3);  // no actor: nothing to ask about
    g_stage = 0;

    // ---- condition + target hooks ----
    OskSchedHooks hk{cond, target, nullptr};
    osk_sched_set_hooks(&hk);
    CHECK(osk_sched_pick_ref(&t, row, 12.f, 0, OSK_SCHED_ALLOW_CONDITIONAL, ACTOR) == 2);  // alias empty -> procedure travel
    g_alias_filled = 1;
    CHECK(osk_sched_pick_ref(&t, row, 12.f, 0, OSK_SCHED_ALLOW_CONDITIONAL, ACTOR) == 1);  // alias resolved
    OskSchedLoc dl{};
    f32 dp[3] = {};
    CHECK(osk_sched_entry_dest(&t, row, 1, ACTOR, &dl, dp) == 1 && dl.cell == CELLAR && dl.world == 0 && dp[0] == 30.f);
    CHECK(osk_sched_entry_dest(&t, row, 2, ACTOR, &dl, dp) == 1 && dl.world == WRLD && dp[0] == 3000.f);
    CHECK(osk_sched_entry_dest(&t, row, 3, ACTOR, &dl, dp) == 1 && dl.cell == HOUSE && dp[0] == -50.f);
    CHECK(osk_sched_entry_dest(&t, row, 2, 0x1234, &dl, dp) == 0);  // unknown actor: no destination
    g_alias_filled = 0;
    // "near a person": where they are by now, not where the files put them down
    const_cast<OskRecPackage *>(osk_sched_package(&t, P_QUEST))->loc_form = 0x700u;
    CHECK(osk_sched_entry_dest(&t, row, 0, ACTOR, &dl, dp) == 1 && dl.cell == CELLAR && dp[0] == 50.f);  // nobody to ask: the files' place
    hk.moved = [](void *, u32 ref, OskSchedLoc *loc, f32 pos[3]) {
        if (ref != 0x700u) return 0;
        *loc = OskSchedLoc{0, HOUSE}, pos[0] = 70.f, pos[1] = 0.f, pos[2] = 0.f;
        return 1;
    };
    osk_sched_set_hooks(&hk);
    CHECK(osk_sched_entry_dest(&t, row, 0, ACTOR, &dl, dp) == 1 && dl.cell == HOUSE && dl.world == 0 && dp[0] == 70.f);
    CHECK(osk_sched_entry_dest(&t, row, 3, ACTOR, &dl, dp) == 1 && dl.cell == HOUSE && dp[0] == -50.f);  // a place in a cell: as ever
    hk.moved = nullptr;
    osk_sched_set_hooks(&hk);

    // ---- multi-hop door routing ----
    OskSchedLoc ext = {WRLD, 0}, house = {0, HOUSE}, cellar = {0, CELLAR};
    f32 here[3] = {300, 300, 0}, ap[3], ex[3], h;
    OskSchedLoc nx{};
    CHECK(osk_sched_route(&t, ext, here, cellar, ap, &nx, ex, &h) == DOOR_EA);  // outside -> house first
    CHECK(osk_sched_loc_eq(nx, house) && ex[0] == 10.f);
    CHECK(osk_sched_route(&t, house, ex, cellar, ap, &nx, ex, &h) == DOOR_AB);  // then house -> cellar
    CHECK(osk_sched_loc_eq(nx, cellar) && ex[0] == 5.f && ap[0] == 200.f);
    f32 cp[3] = {5, 5, 0};
    CHECK(osk_sched_route(&t, cellar, cp, ext, ap, &nx, ex, &h) == DOOR_BA);  // cellar -> house (toward outside)
    CHECK(osk_sched_loc_eq(nx, house));

    // ---- two doors to the same place: the way to each and behind it counts, stairs too; a locked or little used one last ----
    {
        enum : u32 { FRONT = 0x511, FRONT_O = 0x512, BACK = 0x513, BACK_O = 0x514 };
        const auto shop = [&](f32 back_z, u32 back_flags) {
            OskDoorLink front_o = door(FRONT_O, FRONT, 0, HOUSE, 500, 0), back_o = door(BACK_O, BACK, 0, HOUSE, 300, 0);
            back_o.dest_pos[2] = back_z;
            OskDoorLink front = door(FRONT, FRONT_O, WRLD, EXTC, 1000, 0), back = door(BACK, BACK_O, WRLD, EXTC, 1000, 300);
            back.flags |= back_flags;
            return table<OskDoorLink>(OSK_FOURCC('A', 'D', 'O', 'R'), {{FRONT, front}, {FRONT_O, front_o}, {BACK, back}, {BACK_O, back_o}});
        };
        const f32 in[3] = {0, 0, 0}, by_front[3] = {1000, -400, 0};
        const auto way = [&](f32 z, u32 fl, const f32 *goal) {
            const auto rows = shop(z, fl);
            OskSchedTables s = {pk.data(), asch.data(), rows.data()};
            return osk_sched_route_to(&s, house, in, ext, goal, ap, &nx, ex, &h);
        };
        CHECK(way(0.f, 0u, nullptr) == BACK);                         // the nearer one
        CHECK(way(0.f, 0u, by_front) == FRONT);                       // the shorter way in all
        CHECK(way(240.f, 0u, nullptr) == FRONT);                      // upstairs
        CHECK(way(0.f, OSK_DOORLINK_LOCKED, nullptr) == FRONT);
        CHECK(way(0.f, OSK_DOORLINK_MINIMAL_USE, nullptr) == FRONT);
    }

    // ---- with the index of the doors every way is the same as without ----
    {
        u32 seed = 7;
        const auto rnd = [&](u32 n) { seed = seed * 1664525u + 1013904223u; return (seed >> 8) % n; };
        const auto place = [&](u32 k) { return k < 3u ? OskSchedLoc{WRLD + k, 0} : OskSchedLoc{0, 0x9000u + k}; }; // 3 lands, 37 rooms
        std::vector<std::pair<u32, OskDoorLink>> rows;
        for (u32 i = 0; i < 90; i++) {
            const u32 a = 0x20000u + 2u * i, b = a + 1u;
            const OskSchedLoc in_a = place(rnd(40)), in_b = place(rnd(40)); // where a and b stand: each leads to the other's
            OskDoorLink la = door(a, b, in_b.world, in_b.cell, (f32)rnd(4000), (f32)rnd(4000)), lb = door(b, rnd(12) ? a : 0x77777u, in_a.world, in_a.cell, (f32)rnd(4000), (f32)rnd(4000));
            if (!rnd(8)) la.flags |= OSK_DOORLINK_LOCKED;
            if (!rnd(15)) lb.flags |= OSK_DOORLINK_DEST_UNRESOLVED;
            rows.push_back({a, la}), rows.push_back({b, lb});
        }
        const auto many = table<OskDoorLink>(OSK_FOURCC('A', 'D', 'O', 'R'), rows);
        std::vector<u32> index(osk_sched_doors_index(many.data(), nullptr));
        CHECK(index.size() == 360u && osk_sched_doors_index(many.data(), index.data()) == 360u);
        const OskSchedTables slow = {pk.data(), asch.data(), many.data(), nullptr}, quick = {pk.data(), asch.data(), many.data(), index.data()};
        u32 found = 0, other = 0;
        for (u32 f = 0; f < 40; f++)
            for (u32 g = 0; g < 40; g++) {
                f32 from[3] = {(f32)rnd(4000), (f32)rnd(4000), 0}, goal[3] = {(f32)rnd(4000), (f32)rnd(4000), 0}, a1[3] = {}, a2[3] = {}, e1[3] = {}, e2[3] = {}, h1 = 0, h2 = 0;
                OskSchedLoc n1{}, n2{};
                const u32 w1 = osk_sched_route_to(&slow, place(f), from, place(g), goal, a1, &n1, e1, &h1);
                const u32 w2 = osk_sched_route_to(&quick, place(f), from, place(g), goal, a2, &n2, e2, &h2);
                found += w1 != 0;
                other += w1 != w2 || !osk_sched_loc_eq(n1, n2) || std::memcmp(a1, a2, 12) || std::memcmp(e1, e2, 12) || h1 != h2;
            }
        std::printf("ways through doors: %u of 1600 found, %u other with the index\n", found, other);
        CHECK(found > 400 && other == 0);
    }

    // ---- travel time ----
    CHECK(std::fabs(osk_sched_travel_hours(90.f * 180.f, 0) - 1.f) < 1e-4f);  // 180 s walking = 1 game hour
    CHECK(osk_sched_travel_hours(0.f, 1) > 0.f);
    g_stage = 10;  // quest package: the actor heads for the cellar from outside (2 doors)
    OskSimActor s{};
    s.ref = ACTOR;
    s.row = row;
    s.loc = ext;
    s.pos[0] = 300.f;
    s.pos[1] = 300.f;
    s.entry = -1;
    s.last_hour = -1.f;
    const u32 allow = OSK_SCHED_ALLOW_CONDITIONAL | OSK_SCHED_TRAVEL_TIME;
    CHECK(osk_sched_sim_step(&t, &s, 12.f, 0, allow, house, nullptr, nullptr) == 1);  // first step: placed at once
    CHECK(osk_sched_loc_eq(s.loc, cellar) && s.pos[0] == 50.f && s.entry == 0);
    // go back outside: P_TRAVEL (stage < 10, alias empty) -> the field, which takes walking time
    g_stage = 0;
    CHECK(osk_sched_sim_step(&t, &s, 12.f, 0, allow, house, nullptr, nullptr) == 0);
    CHECK((s.flags & OSK_SIM_F_TRAVEL) && osk_sched_loc_eq(s.loc, cellar) && s.travel_len > 0.f);
    const f32 len = s.travel_len;
    std::printf("cellar -> field: %.3f game hours on the road\n", (double)len);
    CHECK(len > osk_sched_travel_hours(2500.f, 2) && len < osk_sched_travel_hours(4500.f, 2));
    // #263: whoever goes through a door is behind it from then on, and walks on from there
    const auto after = [&](f32 seconds) {
        OskSimActor w = s;
        (void)osk_sched_sim_step(&t, &w, 12.f + seconds * OSK_SCHED_TIMESCALE / 3600.f, 0, allow, house, nullptr, nullptr);
        return w;
    };
    OskSimActor w = after(0.5f);  // 64 units to the cellar's door, 90 a second
    CHECK(osk_sched_loc_eq(w.loc, cellar) && !(w.flags & OSK_SIM_F_DOOR) && w.pos[0] < 50.f && w.pos[0] > 5.f);
    w = after(2.f);  // just through it: at its other side
    CHECK(osk_sched_loc_eq(w.loc, house) && (w.flags & OSK_SIM_F_DOOR) && w.pos[0] == 200.f && w.pos[1] == 0.f);
    w = after(7.7f);  // 6 s for the door, a second's walk towards the next one
    CHECK(osk_sched_loc_eq(w.loc, house) && w.pos[0] < 130.f && w.pos[0] > 90.f);
    w = after(24.f);  // through both, out in the field, and on his way across it
    CHECK(osk_sched_loc_eq(w.loc, ext) && (w.flags & OSK_SIM_F_TRAVEL) && w.pos[0] > 1000.f && w.pos[0] < 1600.f);
    f32 hr = 12.f;
    int moved = 0, steps = 0;
    while (!moved && steps < 200) { hr += 0.01f; moved = osk_sched_sim_step(&t, &s, hr, 0, allow, house, nullptr, nullptr); steps++; }
    CHECK(moved && osk_sched_loc_eq(s.loc, ext) && s.pos[0] == 3000.f && !(s.flags & OSK_SIM_F_TRAVEL));
    CHECK(!(s.flags & OSK_SIM_F_DOOR));
    CHECK(std::fabs((hr - 12.f) - len) < 0.02f);  // arrived after the walking time
    g_stage = 10;
    (void)osk_sched_sim_step(&t, &s, hr + 5.f, 0, allow, house, nullptr, nullptr);  // clock jump: arrives at once
    CHECK(osk_sched_loc_eq(s.loc, cellar) && s.pos[0] == 50.f);
    g_stage = 0;
    g_alias_filled = 1;  // alias target in the cellar at 30/40: already within the entry radius of 50/50, no trip
    CHECK(osk_sched_sim_step(&t, &s, hr + 5.01f, 0, allow, house, nullptr, nullptr) == 0 && !(s.flags & OSK_SIM_F_TRAVEL));
    // without TRAVEL_TIME the v1 instant move is kept
    g_alias_filled = 0;
    CHECK(osk_sched_sim_step(&t, &s, hr + 5.02f, 0, OSK_SCHED_ALLOW_CONDITIONAL, house, nullptr, nullptr) == 1);
    CHECK(osk_sched_loc_eq(s.loc, ext) && s.pos[0] == 3000.f);
    // a running quest has a package for him: he stays where he is (Dexion, the Moth Priest the vampires hold), however long
    g_stage = 10;
    static int busy;
    busy = 1;
    hk.busy = [](void *, u32) { return busy; };
    osk_sched_set_hooks(&hk);
    CHECK(osk_sched_sim_step(&t, &s, hr + 5.03f, 0, allow, house, nullptr, nullptr) == 0 && !(s.flags & OSK_SIM_F_TRAVEL));
    CHECK(osk_sched_sim_step(&t, &s, hr + 11.f, 0, allow, house, nullptr, nullptr) == 0 && osk_sched_loc_eq(s.loc, ext) && s.pos[0] == 3000.f);
    busy = 0;
    CHECK(osk_sched_sim_step(&t, &s, hr + 17.f, 0, allow, house, nullptr, nullptr) == 1 && osk_sched_loc_eq(s.loc, cellar));  // the quest is done with him
    hk.busy = nullptr;
    osk_sched_set_hooks(&hk);
    g_stage = 0;
    // a loaded actor only records the hour
    s.slot = 1;
    CHECK(osk_sched_sim_step(&t, &s, hr + 6.f, 0, allow, house, nullptr, nullptr) == 0 && s.last_hour == hr + 6.f);

    // ---- PSDT windows: duration 0 runs to the end of the day; month / date filters once the date is known ----
    {
        OskRecPackage w{};
        w.month = -1;
        w.day_of_week = -1;
        w.hour = 8;
        w.duration = 0;
        CHECK(osk_sched_window_active(&w, 8.5f, 0) && osk_sched_window_active(&w, 20.f, 0));  // not just one hour
        CHECK(!osk_sched_window_active(&w, 7.f, 0));
        w.duration = 120;
        CHECK(osk_sched_window_active(&w, 9.9f, 0) && !osk_sched_window_active(&w, 10.1f, 0));
        w.month = 3;
        w.date = 12;
        CHECK(osk_sched_window_active(&w, 9.f, 0));  // date unknown: filters off
        osk_sched_set_date(3, 12);
        CHECK(osk_sched_window_active(&w, 9.f, 0));
        osk_sched_set_date(4, 12);
        CHECK(!osk_sched_window_active(&w, 9.f, 0));
        osk_sched_set_date(3, 13);
        CHECK(!osk_sched_window_active(&w, 9.f, 0));
        osk_sched_set_date(-1, 0);
    }

    osk_sched_set_hooks(nullptr);
    std::printf("test_actor_sched: %d checks, %d failures\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
