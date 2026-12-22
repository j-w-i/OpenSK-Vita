// Issue #21: the way quest markers show. A synthetic plugin (doors, navmeshes with a drop, an unlinked door) goes through
// osk-questai's converter, and the quest module finds the ways over its tables. With --real it looks
// at Bleak Falls Barrow in the converted game ($OSK_DATA or ~/OpenSK-Vita-data) instead; 77 = not there.
#include "oskc_world_builders.h"

#include "ai_records.h"

#include <osk/hash.h>
#include <osk/pak.h>
#include <osk/records.h>
#include <osk/records_ai.h>

extern "C" {
#include "quest/quest_internal.h"
}

#include <cstdlib>
#include <cstring>

using namespace osk;
namespace esm = osk::esm;

enum : u32 {
    WORLD = 0x3C, CITY = 0x50, PCELL = 0xD74, CITY_CELL = 0xD75, DOOR_BASE = 0x310, DOOR_BASE_MIN = 0x311,
    FRONT = 0x800, INNER = 0x810, TUNNEL = 0x820, MINE = 0x830, PALACE = 0x840, CELLAR = 0x850, HUT = 0x900, // HUT + i: 20 of them
    // doors, named from -> to
    W_FRONT = 0x1000, FRONT_W, FRONT_INNER, INNER_FRONT, INNER_W, W_INNER, W_TUNNEL, TUNNEL_W, TUNNEL_W2, W2_TUNNEL,
    W_MINE, MINE_W, MINE_SUMMIT, SUMMIT_MINE, W_CITY, CITY_W, CITY_PALACE, PALACE_CITY, W_CELLAR, CELLAR_W, W_BACK, CELLAR_BACK, W_HUT = 0x1100, HUT_W = 0x1200,
    NAV = 0x2000
};

// ---------------------------------------------------------------- the plugin
struct Patch { f32 x, y, z, half; };                        // a square of navmesh, triangles 0 and 1
struct Link { u32 type, navm; };
static Bytes navm(u32 form, u32 world, u32 cell, Patch p, std::vector<Link> links = {}) {
    Bytes b;
    put(b, (u32)12);
    put(b, (u32)0);
    put(b, world);
    if (world) { put(b, (s16)0); put(b, (s16)0); } else put(b, cell);
    put(b, (u32)4);
    for (int i = 0; i < 4; i++) { put(b, p.x + (i == 1 || i == 2 ? p.half : -p.half)); put(b, p.y + (i >= 2 ? p.half : -p.half)); put(b, p.z); }
    put(b, (u32)2);
    const u16 v[2][3] = {{0, 1, 2}, {0, 2, 3}};
    for (u16 t = 0; t < 2; t++) {
        for (u16 k : v[t]) put(b, k);
        const u16 link = t == 0 && !links.empty() ? 0 : 0xFFFF;
        put(b, link);                                       // edge 0 of triangle 0: the link
        put(b, (u16)0xFFFF);
        put(b, (u16)0xFFFF);
        put(b, (u16)(link == 0 ? 1 : 0));
        put(b, (u16)0);
    }
    // the two triangles share the diagonal: edge 2 of the first, edge 0 of the second
    const size_t tris = 16 + 4 + 48 + 4;
    const u16 one = 1, zero = 0;
    std::memcpy(&b[tris + 10], &one, 2);
    std::memcpy(&b[tris + 16 + 6], &zero, 2);
    put(b, (u32)links.size());
    for (auto &l : links) { put(b, l.type); put(b, l.navm); put(b, (u16)0); }
    put(b, (u32)0);
    put(b, (u32)0);
    put(b, (u32)1);
    put(b, p.half * 2); put(b, p.half * 2);
    put(b, p.x - p.half); put(b, p.y - p.half); put(b, p.z);
    put(b, p.x + p.half); put(b, p.y + p.half); put(b, p.z);
    put(b, (u32)0);
    return record("NAVM", 0, form, sub("NVNM", b));
}
struct D { u32 form, to; f32 x, y, z; f32 tx, ty, tz; u32 nav; bool locked = false; bool minimal = false; };
static Bytes door(const D &d) {
    Bytes tel = pod(d.to);
    for (f32 v : {d.tx, d.ty, d.tz, 0.f, 0.f, 0.f}) put(tel, v);
    put(tel, (u32)0);
    Bytes b = cat({sub("NAME", pod((u32)(d.minimal ? DOOR_BASE_MIN : DOOR_BASE))), sub("XTEL", tel)});
    if (d.nav) { Bytes n = pod(d.nav); put(n, (u16)1); put(n, (u16)0); b = cat({b, sub("XNDP", n)}); }
    if (d.locked) b = cat({b, sub("XLOC", Bytes(20, 1))});
    return record("REFR", esm::REC_PERSISTENT, d.form, cat({b, sub("DATA", floats({d.x, d.y, d.z, 0, 0, 0}))}));
}
static Bytes interior(u32 cell, const std::vector<D> &doors, const std::vector<Bytes> &navs) {
    Bytes refs, nav;
    for (auto &d : doors) refs = cat({refs, door(d)});
    for (auto &n : navs) nav = cat({nav, n});
    return cat({record("CELL", 0, cell, cat({sub("EDID", zs("Cell" + std::to_string(cell))), sub("DATA", pod((u16)1))})),
                group(cell, esm::GRP_CELL_CHILDREN, cat({group(cell, esm::GRP_CELL_PERSISTENT, refs), group(cell, esm::GRP_CELL_TEMPORARY, nav)}))});
}
static Bytes worldspace(u32 form, u32 pcell, const char *edid, const std::vector<D> &doors, const std::vector<Bytes> &navs) {
    Bytes refs, nav;
    for (auto &d : doors) refs = cat({refs, door(d)});
    for (auto &n : navs) nav = cat({nav, n});
    return cat({record("WRLD", 0, form, sub("EDID", zs(edid))),
                group(form, esm::GRP_WORLD_CHILDREN,
                      cat({record("CELL", esm::REC_PERSISTENT, pcell, sub("DATA", pod((u16)0))),
                           group(pcell, esm::GRP_CELL_CHILDREN, cat({group(pcell, esm::GRP_CELL_PERSISTENT, refs), group(pcell, esm::GRP_CELL_TEMPORARY, nav)}))}))});
}

// The barrow: FRONT leads to INNER; INNER's end drops to a ledge whose door comes out far off, on the outside of which
// no navmesh leads up. TUNNEL joins two places far apart by a short way. MINE leads to a summit nobody can climb.
static Bytes make_plugin() {
    const u32 nw = NAV, nsummit = NAV + 1, nfront = NAV + 2, ntop = NAV + 3, nledge = NAV + 4, ntunnel = NAV + 5, nmine = NAV + 6,
              ncity = NAV + 7, npalace = NAV + 8, nhut = NAV + 0x20, ncellar = NAV + 9;
    std::vector<D> out = {
        {W_FRONT, FRONT_W, 0, 0, 0, 0, 0, 0, nw}, {W_INNER, INNER_W, 20000, 0, 500, 0, 3000, 0, 0},
        {W_TUNNEL, TUNNEL_W, 1000, 3000, 0, 0, 0, 0, nw}, {W2_TUNNEL, TUNNEL_W2, 29000, 3000, 0, 500, 0, 0, nw},
        {W_MINE, MINE_W, 5000, -5000, 0, 0, 0, 0, nw}, {SUMMIT_MINE, MINE_SUMMIT, 8000, 8000, 9000, 2000, 0, 0, nsummit},
        {W_CITY, CITY_W, -20000, 0, 0, -20000, 500, 0, nw},
        {W_CELLAR, CELLAR_W, -9000, -15000, 0, 0, 0, 0, nw}, {W_BACK, CELLAR_BACK, 25000, -15000, 0, 2000, 0, 0, nw, false, true}};
    std::vector<Bytes> cells;
    for (u32 i = 0; i < 20; i++) {
        out.push_back({W_HUT + i, HUT_W + i, -15000.f + 100.f * (f32)i, 9000, 0, 0, 0, 0, nw});
        cells.push_back(interior(HUT + i, {{HUT_W + i, W_HUT + i, 0, 0, 0, -15000.f + 100.f * (f32)i, 8900, 0, nhut + i}}, {navm(nhut + i, 0, HUT + i, {0, 0, 0, 200})}));
    }
    cells.push_back(interior(FRONT, {{FRONT_W, W_FRONT, 0, 0, 0, 0, 100, 0, nfront}, {FRONT_INNER, INNER_FRONT, 2000, 0, 0, 0, 0, 1000, nfront}},
                             {navm(nfront, 0, FRONT, {1000, 0, 0, 1200})}));
    cells.push_back(interior(INNER, {{INNER_FRONT, FRONT_INNER, 0, 0, 1000, 1900, 0, 0, ntop}, {INNER_W, W_INNER, 0, 3000, 0, 20000, 100, 500, nledge}},
                             {navm(ntop, 0, INNER, {0, 1000, 1000, 1200}, {{2, nledge}}), navm(nledge, 0, INNER, {0, 3000, 0, 400}, {{1, ntop}})}));
    cells.push_back(interior(TUNNEL, {{TUNNEL_W, W_TUNNEL, 0, 0, 0, 1000, 2900, 0, ntunnel}, {TUNNEL_W2, W2_TUNNEL, 500, 0, 0, 29000, 2900, 0, ntunnel}},
                             {navm(ntunnel, 0, TUNNEL, {250, 0, 0, 400})}));
    cells.push_back(interior(MINE, {{MINE_W, W_MINE, 0, 0, 0, 5000, -4900, 0, nmine}, {MINE_SUMMIT, SUMMIT_MINE, 2000, 0, 0, 8000, 8100, 9000, nmine}},
                             {navm(nmine, 0, MINE, {1000, 0, 0, 1200})}));
    cells.push_back(interior(CELLAR, {{CELLAR_W, W_CELLAR, 0, 0, 0, -9000, -14900, 0, ncellar}, {CELLAR_BACK, W_BACK, 2000, 0, 0, 25000, -14900, 0, ncellar}},
                             {navm(ncellar, 0, CELLAR, {1000, 0, 0, 1200})}));
    cells.push_back(interior(PALACE, {{PALACE_CITY, CITY_PALACE, 0, 0, 0, -20000, 2900, 0, npalace}}, {navm(npalace, 0, PALACE, {0, 0, 0, 400})}));
    Bytes all;
    for (auto &c : cells) all = cat({all, c});
    return cat({tes4(esm::REC_MASTER, {}), group(label_tag("DOOR"), 0, cat({record("DOOR", 0, DOOR_BASE, sub("EDID", zs("TestDoor"))),
                                                    record("DOOR", 0, DOOR_BASE_MIN, cat({sub("EDID", zs("TestDoorMinUse")), sub("FNAM", Bytes(1, 0x0C))}))})),
                group(label_tag("CELL"), 0, group(0, esm::GRP_INTERIOR_BLOCK, group(0, esm::GRP_INTERIOR_SUBBLOCK, all))),
                group(label_tag("WRLD"), 0,
                      cat({worldspace(WORLD, PCELL, "Tamriel", out, {navm(nw, WORLD, 0, {0, 0, 0, 40000}), navm(nsummit, WORLD, 0, {8000, 8000, 9000, 400})}),
                           worldspace(CITY, CITY_CELL, "City", {{CITY_W, W_CITY, -20000, 400, 0, -20000, -100, 0, ncity}, {CITY_PALACE, PALACE_CITY, -20000, 3000, 0, 0, 100, 0, ncity}},
                                 {navm(ncity, CITY, 0, {-20000, 1500, 0, 2000})})}))});
}

// ---------------------------------------------------------------- the module
static OskQuestSys *g_qs;
static void player(u32 w, u32 cell, f32 x, f32 y, f32 z) {
    g_qs->player_world = w, g_qs->player_cell = cell;
    g_qs->player_pos[0] = x, g_qs->player_pos[1] = y, g_qs->player_pos[2] = z;
}
static OskQuestTarget at(u32 w, u32 cell, f32 x, f32 y, f32 z, int ignore_locks = 0, u32 ref = 0x5000) {
    OskQuestTarget t{};
    t.alias_ref = ref;
    t.world = w, t.cell = cell, t.pos[0] = x, t.pos[1] = y, t.pos[2] = z;
    const int found = osk_q_route(g_qs, ignore_locks, &t);
    CHECK(found == (t.nway > 0 || cell != 0));
    return t;
}
static u32 last_way(const OskQuestTarget &t, u32 w) { // what the world map marks (the door; 0 = the target; ~0 = nothing)
    for (u32 i = t.nway; i-- > 0;) if (t.way[i].world == w) return t.way[i].door;
    return ~0u;
}

static void test_synthetic() {
    esm::LoadOrder lo;
    std::string err;
    CHECK(lo.add_bytes("Base.esm", make_plugin(), &err) && lo.build(&err));
    ai::Result res;
    CHECK(ai::convert_ai(lo, res, &err));
    auto table = [&](u32 fourcc) -> const void * {
        for (auto &p : res.payloads) if (p.key == osk_synth_key(OSK_ASSET_RECORDS, OSK_REC_KIND_TABLE, fourcc, 0)) return p.bytes.data();
        return nullptr;
    };
    OskQuestTables &t = g_qs->t;
    t.door = table(OSK_FOURCC('D', 'O', 'O', 'R'));
    t.dnav = table(OSK_FOURCC('D', 'N', 'A', 'V'));
    t.rgnr = table(OSK_FOURCC('R', 'G', 'N', 'R'));
    t.rgnp = table(OSK_FOURCC('R', 'G', 'N', 'P'));
    CHECK(t.door && t.dnav && t.rgnr && t.rgnp);
    if (g_fail) return;
    auto nav = [&](u32 d) { return *(const OskRecDoorNav *)osk_rec_find(t.dnav, d); };
    CHECK(nav(W_INNER).flags == OSK_DNAV_F_NO_NAVMESH && nav(W_FRONT).flags == 0 && nav(INNER_W).flags == 0);
    CHECK(nav(INNER_W).stand && nav(INNER_FRONT).stand && nav(INNER_W).stand != nav(INNER_FRONT).stand);
    CHECK(nav(W_INNER).arrive == nav(INNER_W).stand && nav(FRONT_INNER).arrive == nav(INNER_FRONT).stand);
    CHECK(nav(FRONT_W).stand == 0 && nav(INNER_FRONT).arrive == 0); // a space of one region
    const auto *down = (const OskRecList *)osk_rec_find(t.rgnr, nav(INNER_FRONT).stand);
    CHECK(down && down->count == 1 && *osk_rec_list(t.rgnr, *down, 1) == nav(INNER_W).stand && !osk_rec_find(t.rgnr, nav(INNER_W).stand));

    // the bug: the barrow's stone is marked at the entrance, also for someone standing at the way out
    player(WORLD, 0, 20000, -200, 0);
    OskQuestTarget m = at(0, INNER, 0, 1000, 1000);
    CHECK(m.door == W_FRONT && m.world == WORLD && !m.cell && m.pos[0] == 0.f && m.approx);
    CHECK(last_way(m, WORLD) == W_FRONT);
    player(0, FRONT, 0, 0, 0);
    m = at(0, INNER, 0, 1000, 1000);
    CHECK(m.door == FRONT_INNER && m.cell == FRONT && last_way(m, WORLD) == ~0u);
    // with the stone, on by the drop; fallen down without it, round again
    player(0, INNER, 0, 1900, 1000);
    CHECK(at(WORLD, 0, 25000, 0, 0).door == INNER_W);
    CHECK(at(0, INNER, 0, 0, 1000).door == 0 && at(0, INNER, 0, 3000, 0).door == 0);
    player(0, INNER, 0, 3000, 0);
    m = at(0, INNER, 0, 1000, 1000);
    CHECK(m.door == INNER_W && last_way(m, WORLD) == W_FRONT);
    player(WORLD, 0, 20000, -200, 0);
    CHECK(at(0, INNER, 0, 3000, 0).door == W_FRONT);

    // a tunnel is no way to what one can walk to, nor to another place's door
    player(WORLD, 0, 1000, 2000, 0);
    m = at(WORLD, 0, 29000, 2000, 0);
    CHECK(!m.door && m.pos[0] == 29000.f && last_way(m, WORLD) == 0);
    player(WORLD, 0, 29000, 2500, 0);
    CHECK(at(0, FRONT, 0, 0, 0).door == W_FRONT);
    CHECK(at(0, TUNNEL, 0, 0, 0).door == W2_TUNNEL); // the nearer mouth
    // ... but the mine is the way to the summit, in the same world
    m = at(WORLD, 0, 8000, 8000, 9000);
    CHECK(m.door == W_MINE && last_way(m, WORLD) == 0 && m.nway == 2); // (no interiors in the way)
    CHECK(at(WORLD, 0, 8000, 8000, 0).door == 0); // at its foot
    player(WORLD, 0, 8000, 8000, 9000);
    CHECK(at(0, FRONT, 0, 0, 0).door == SUMMIT_MINE);

    // the cellar's second door is a back way in: by the other, however far, unless that is locked; out by it as by any
    CHECK(nav(W_BACK).flags == OSK_DNAV_F_MINIMAL && nav(W_CELLAR).flags == 0);
    player(WORLD, 0, 9500, -15000, 0);
    CHECK(at(0, CELLAR, 1000, 0, 0).door == W_CELLAR);
    player(WORLD, 0, 22000, -15000, 0);
    CHECK(at(0, CELLAR, 1000, 0, 0).door == W_CELLAR);
    osk_quest_ref_set_locked(g_qs, W_CELLAR, 1);
    CHECK(at(0, CELLAR, 1000, 0, 0).door == W_BACK);
    osk_quest_ref_set_locked(g_qs, W_CELLAR, 0);
    player(0, CELLAR, 1900, 0, 0);
    CHECK(at(WORLD, 0, 24000, -15000, 0).door == CELLAR_BACK);
    // out of a palace in a city, past the twenty huts outside (the old search looked at 16 spaces)
    player(0, PALACE, 0, 0, 0);
    CHECK(at(WORLD, 0, 25000, 0, 0).door == PALACE_CITY);
    m = at(0, INNER, 0, 1000, 1000);
    CHECK(m.door == PALACE_CITY && last_way(m, CITY) == CITY_W && last_way(m, WORLD) == W_FRONT);
    player(CITY, 0, -20000, 2000, 0);
    CHECK(at(0, HUT + 19, 0, 0, 0).door == CITY_W);

    // a locked door is taken when there is no other, or when the target says so; one that gets unlocked is noticed
    player(WORLD, 0, 29000, 2500, 0);
    osk_quest_ref_set_locked(g_qs, W2_TUNNEL, 1);
    CHECK(at(0, TUNNEL, 0, 0, 0).door == W_TUNNEL && at(0, TUNNEL, 0, 0, 0, 1).door == W2_TUNNEL);
    osk_quest_ref_set_locked(g_qs, W_TUNNEL, 1);
    CHECK(at(0, TUNNEL, 0, 0, 0).door == W2_TUNNEL);
    osk_quest_ref_set_locked(g_qs, W2_TUNNEL, 0);
    osk_quest_ref_set_locked(g_qs, W_TUNNEL, 0);
    CHECK(at(0, TUNNEL, 0, 0, 0).door == W2_TUNNEL);
    // a HUD refresh looks again for one way at a time, but never shows one from another place
    player(WORLD, 0, 1000, 2000, 0);
    osk_q_route_budget(0);
    CHECK(at(0, TUNNEL, 0, 0, 0).door == W2_TUNNEL); // the player walked: the last one, for now
    osk_q_route_budget(1);
    CHECK(at(0, TUNNEL, 0, 0, 0).door == W_TUNNEL);
    player(0, FRONT, 0, 0, 0);
    CHECK(at(0, TUNNEL, 0, 0, 0).door == FRONT_W);
    osk_q_route_budget(~0u);

    // an older quest_ai.osk has no regions: the doors still lead there
    t.dnav = t.rgnr = t.rgnp = nullptr;
    player(WORLD, 0, 100, 0, 0);
    CHECK(at(0, FRONT, 0, 0, 0).door == W_FRONT && at(0, INNER, 0, 0, 1000).door != 0);
    t.door = nullptr;
    OskQuestTarget none{};
    none.cell = FRONT;
    CHECK(osk_q_route(g_qs, 0, &none) == 0 && !none.door && !none.nway);
}

// ---------------------------------------------------------------- the game's own doors
static int test_real(const std::string &root) {
    OskQuestAppConfig c;
    osk_quest_app_default_config(&c);
    const std::string dir = root + "/";
    c.data_root = dir.c_str();
    c.start_game_quests = 0;
    if (osk_quest_init(&c) != OSK_OK || !osk_quest_app_sys() || !osk_quest_app_sys()->t.dnav) return 77;
    g_qs = osk_quest_app_sys();
    enum : u32 { BARROW1 = 0x371DE, BARROW2 = 0x371DD, BARROW_DOOR = 0x15DA5, INTO_2 = 0x38DFB, WAY_OUT = 0x31898, DRAGONSREACH = 0x165A3,
               USTENGRAV1 = 0x270AB, USTENGRAV2 = 0x152AA, USTENGRAV_ON = 0x2720C, USTENGRAV_OUT = 0x270AE };
    const f32 stone[3] = {-7168, -433, 604}; // the draugr who carries it (0009BCD6)
    const f32 from[][3] = {{19500, -44500, 600}, {-12906, -47801, 4180} /* at the way out */, {-67000, 100000, -9000}, {180000, -90000, 11500}};
    for (auto &p : from) {
        player(WORLD, 0, p[0], p[1], p[2]);
        const OskQuestTarget m = at(0, BARROW2, stone[0], stone[1], stone[2]);
        CHECK(m.door == BARROW_DOOR && last_way(m, WORLD) == BARROW_DOOR);
    }
    player(0, BARROW1, 0, 0, 0);
    CHECK(at(0, BARROW2, stone[0], stone[1], stone[2]).door == INTO_2);
    player(0, BARROW2, stone[0], stone[1], stone[2]);
    CHECK(at(0, BARROW2, stone[0] + 100.f, stone[1], stone[2]).door == 0);
    CHECK(at(WORLD, 0, 19500, -44500, 600).door == WAY_OUT);
    player(0, DRAGONSREACH, 0, 0, 0);
    CHECK(last_way(at(0, BARROW2, stone[0], stone[1], stone[2]), WORLD) == BARROW_DOOR);
    // Ustengrav: on by the door people use, not by the hidden one at the end of a passage that opens from its far side
    player(0, USTENGRAV1, -4358, 2151, 506);
    CHECK(at(0, USTENGRAV2, 10771, 2971, -826).door == USTENGRAV_ON);
    player(0, USTENGRAV2, 9356, 4794, -704); // (at the hidden door's inner side: out by it)
    CHECK(at(WORLD, 0, 19500, -44500, 600).door == USTENGRAV_OUT);
    osk_quest_shutdown();
    return 0;
}

int main(int argc, char **argv) {
    if (argc > 1 && !std::strcmp(argv[1], "--real")) {
        const char *data = std::getenv("OSK_DATA"), *home = std::getenv("HOME");
        const std::string root = data ? data : std::string(home ? home : ".") + "/OpenSK-Vita-data";
        const int rc = test_real(root);
        if (rc) { std::printf("no quest_ai.osk with door regions in %s\n", root.c_str()); return rc; }
    } else {
        std::vector<RefState> refs(4096);
        g_qs = (OskQuestSys *)std::calloc(1, sizeof *g_qs);
        g_qs->refs = refs.data();
        g_qs->ref_cap = (u32)refs.size();
        test_synthetic();
        std::free(g_qs);
    }
    std::printf("%d checks, %d failed\n", g_checks, g_fail);
    return g_fail != 0;
}
