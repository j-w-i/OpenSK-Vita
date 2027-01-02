// engine/actor/nav: synthetic navmesh (locate, A* around a wall, funnel, tickets under a budget) + real navmesh.osk
// (Sleeping Giant Inn, Riverwood exterior cells streamed across cell borders) with HOST timings. The real-data part
// skips when $OSK_DATA (default ~/OpenSK-Vita-data/) has no navmesh.osk.
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>
#include <array>
#include <algorithm>

extern "C" {
#include "actor/nav.h"
#include "asset/pak.h"
#include "asset/stream.h"
#include "core/profile.h"
#include "platform/platform.h"
}
#include <osk/actors.h>

static int g_fail = 0, g_checks = 0;
#define CHECK(c)                                                                          \
    do {                                                                                  \
        g_checks++;                                                                       \
        if (!(c)) { g_fail++; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } \
    } while (0)

// Grid of W x H quads (2 triangles each, 100 u), with optional wall predicate, per-vertex height callback, and per-quad flags.
static std::vector<u8> build_grid_ex(int W, int H, bool (*wall)(int, int), f32 (*height_fn)(int, int), u16 (*flag_fn)(int, int)) {
    std::vector<f32> verts;
    for (int y = 0; y <= H; y++)
        for (int x = 0; x <= W; x++) {
            verts.push_back(x * 100.f);
            verts.push_back(y * 100.f);
            verts.push_back(height_fn ? height_fn(x, y) : 0.f);
        }
    std::vector<OskNavTri> tris;
    std::vector<int> quad_tri((size_t)W * H * 2, -1);
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            if (wall && wall(x, y)) continue;
            u16 fl = flag_fn ? flag_fn(x, y) : 0;
            u16 a = (u16)(y * (W + 1) + x), b = (u16)(a + 1), c = (u16)(a + W + 2), d = (u16)(a + W + 1);
            quad_tri[(size_t)(y * W + x) * 2] = (int)tris.size();
            tris.push_back({{a, b, c}, fl, {-1, -1, -1}});
            quad_tri[(size_t)(y * W + x) * 2 + 1] = (int)tris.size();
            tris.push_back({{a, c, d}, fl, {-1, -1, -1}});
        }
    // neighbours by shared edge (brute force)
    for (size_t i = 0; i < tris.size(); i++)
        for (int k = 0; k < 3; k++) {
            u16 p = tris[i].v[k], q = tris[i].v[(k + 1) % 3];
            for (size_t j = 0; j < tris.size() && tris[i].n[k] < 0; j++) {
                if (j == i) continue;
                for (int m = 0; m < 3; m++)
                    if (tris[j].v[m] == q && tris[j].v[(m + 1) % 3] == p) { tris[i].n[k] = (s32)j; break; }
            }
        }
    OskNavHeader h{};
    h.magic = OSK_NAV_MAGIC;
    h.version = OSK_NAV_VERSION;
    h.world = 0;
    h.cell = 0x1234;
    h.vert_count = (u32)verts.size() / 3;
    h.tri_count = (u32)tris.size();
    h.grid_cell = 256.f;
    h.bmin[0] = h.bmin[1] = 0.f;
    h.bmax[0] = W * 100.f;
    h.bmax[1] = H * 100.f;
    h.grid_w = (u16)(std::ceil(h.bmax[0] / h.grid_cell) + 1);
    h.grid_h = (u16)(std::ceil(h.bmax[1] / h.grid_cell) + 1);
    std::vector<std::vector<u32>> b((size_t)h.grid_w * h.grid_h);
    for (u32 i = 0; i < tris.size(); i++) {
        f32 mn[2] = {1e9f, 1e9f}, mx[2] = {-1e9f, -1e9f};
        for (int k = 0; k < 3; k++)
            for (int j = 0; j < 2; j++) { f32 v = verts[tris[i].v[k] * 3 + j]; mn[j] = std::min(mn[j], v); mx[j] = std::max(mx[j], v); }
        for (u32 y = (u32)(mn[1] / h.grid_cell); y <= (u32)(mx[1] / h.grid_cell) && y < h.grid_h; y++)
            for (u32 x = (u32)(mn[0] / h.grid_cell); x <= (u32)(mx[0] / h.grid_cell) && x < h.grid_w; x++) b[y * h.grid_w + x].push_back(i);
    }
    std::vector<u32> gc{0}, gt;
    for (auto &v : b) { gt.insert(gt.end(), v.begin(), v.end()); gc.push_back((u32)gt.size()); }
    h.grid_tri_count = (u32)gt.size();
    size_t off = 128;
    auto place = [&](u32 &f, size_t n) { f = (u32)off; off = (off + n + 15) & ~(size_t)15; };
    place(h.meshes_offset, 0);
    place(h.verts_offset, verts.size() * 4);
    place(h.tris_offset, tris.size() * sizeof(OskNavTri));
    place(h.links_offset, 0);
    place(h.doors_offset, 0);
    place(h.furn_offset, 0);
    place(h.markers_offset, 0);
    place(h.grid_offset, gc.size() * 4);
    place(h.grid_tris_offset, gt.size() * 4);
    std::vector<u8> out(off, 0);
    std::memcpy(out.data(), &h, sizeof h);
    std::memcpy(out.data() + h.verts_offset, verts.data(), verts.size() * 4);
    std::memcpy(out.data() + h.tris_offset, tris.data(), tris.size() * sizeof(OskNavTri));
    std::memcpy(out.data() + h.grid_offset, gc.data(), gc.size() * 4);
    std::memcpy(out.data() + h.grid_tris_offset, gt.data(), gt.size() * 4);
    return out;
}

static std::vector<u8> build_grid(int W, int H, bool (*wall)(int, int)) {
    return build_grid_ex(W, H, wall, nullptr, nullptr);
}

// Water pond in the centre (x in 3..6, y in 2..6): A* detours around it (3x cost); shortcutting must NOT cut back across water!
static u16 water_pond(int x, int y) { return (x >= 3 && x <= 6 && y >= 2 && y <= 6) ? OSK_NAVT_WATER : 0; }
// Steep 500 u ridge along x = 5 for y <= 7 (dz = 500 over dx = 100 -> slope 5.0 > 1.0 and > 25 u):
// A* detours around y = 8..9 (flat z = 0); shortcutting must NOT collapse straight across the 500 u ridge!
static f32 cliff_height(int x, int y) { return (x == 5 && y <= 7) ? 500.f : 0.f; }
// Snake/zigzag maze on a 20x16 grid (> 256 corridor triangles) to verify removal of the CORRIDOR_MAX = 256 cap.
static bool zigzag_wall(int x, int y) {
    if ((y % 2) == 1) {
        int band = (y / 2) % 2;
        return band == 0 ? (x < 19) : (x > 0);
    }
    return false;
}

// A wall across x = 5 for y in 0..7 of a 10 x 10 grid: the path from the left to the right must go around its top end.
static bool wall_x5(int x, int y) { return x == 5 && y < 8; }
static bool no_wall(int, int) { return false; }

static f32 path_len(const f32 from[3], f32 (*p)[3], u32 n) {
    f32 L = 0, prev[3] = {from[0], from[1], from[2]};
    for (u32 i = 0; i < n; i++) {
        L += std::sqrt((p[i][0] - prev[0]) * (p[i][0] - prev[0]) + (p[i][1] - prev[1]) * (p[i][1] - prev[1]));
        std::memcpy(prev, p[i], 12);
    }
    return L;
}

// A road along x = 1 and then y = 18; the same with a wall across its inner corner.
static u16 bent_road(int x, int y) { return x == 1 || y == 18 ? OSK_NAVT_PREFERRED : 0; }
static u16 road_or_pond(int x, int y) { return x >= 8 && x <= 11 && y < 13 ? OSK_NAVT_WATER : 0; }
static bool hut(int x, int y) { return x >= 8 && x <= 11 && y >= 8 && y <= 11; }
static bool wall_whole_x5(int x, int) { return x == 5; }
static int all_clear(void *, const f32 *, const f32 *) { return 1; }
static int nothing_clear(void *, const f32 *, const f32 *) { return 0; }
static void gap() { /* two pieces of a mesh, one cell of 100 units between them: a step over it, unless something stands there */
    OskNavConfig cfg;
    osk_nav_default_config(&cfg);
    CHECK(osk_nav_init(&cfg) == OSK_OK);
    std::vector<u8> pl = build_grid(10, 10, wall_whole_x5);
    CHECK(osk_nav_load_memory(pl.data(), (u32)pl.size()) == OSK_OK);
    static f32 pts[OSK_NAV_MAX_PATH][3];
    const f32 a[3] = {150, 450, 0}, b[3] = {850, 450, 0}, c[3] = {350, 850, 0};
    f32 rim[3], over[3];
    CHECK(osk_nav_find_path(a, b, pts, OSK_NAV_MAX_PATH) == 0);
    CHECK(osk_nav_gap(a, b, 0.f, all_clear, nullptr, rim, over) == 1);
    CHECK(rim[0] == 500.f && over[0] == 600.f && rim[1] == over[1]);
    CHECK(osk_nav_gap(a, b, 0.f, nothing_clear, nullptr, rim, over) == 0);
    CHECK(osk_nav_gap(a, c, 0.f, all_clear, nullptr, rim, over) == 0); /* there is a way */
    osk_nav_shutdown();
}

/* a wall with a gap at its end and a locked door in the gap: only who may pass gets a way, and no way kept from him is given
 * to somebody else */
static int may_pass(void *, u32 who, u32 door) { return who == 7 && door == 0xD00; }
static void locked_doors() {
    OskNavConfig cfg;
    osk_nav_default_config(&cfg);
    CHECK(osk_nav_init(&cfg) == OSK_OK);
    std::vector<u8> pl = build_grid(10, 10, wall_x5);
    CHECK(osk_nav_load_memory(pl.data(), (u32)pl.size()) == OSK_OK);
    static f32 pts[OSK_NAV_MAX_PATH][3];
    const f32 a[3] = {150, 450, 0}, b[3] = {850, 450, 0};
    const auto way = [&](u32 who, int firm) {
        const u32 tk = osk_nav_request(a, b);
        u32 n = 0;
        int r = 0;
        osk_nav_ticket_who(tk, who, firm);
        for (int f = 0; f < 1000 && (r = osk_nav_poll(tk, pts, OSK_NAV_MAX_PATH, &n)) == 0; f++) osk_nav_update(nullptr);
        return r;
    };
    OskNavBar bar = {{550, 780}, {550, 1020}, 0, 0xD00};
    osk_nav_set_bars(&bar, 1, may_pass, nullptr);
    CHECK(way(7, 1) == 1);
    CHECK(way(8, 1) == -2);
    CHECK(way(8, 0) == 1); /* (somebody a quest sends gets there all the same) */
    bar.z = 600.f; /* a door two storeys up */
    osk_nav_set_bars(&bar, 1, may_pass, nullptr);
    CHECK(way(8, 1) == 1);
    osk_nav_set_bars(nullptr, 0, nullptr, nullptr);
    CHECK(way(8, 1) == 1);
    osk_nav_shutdown();
}

static void synthetic() {
    OskNavConfig cfg;
    osk_nav_default_config(&cfg);
    cfg.agent_radius = 10.f;
    CHECK(osk_nav_init(&cfg) == OSK_OK);
    {   // open floor: one straight segment
        std::vector<u8> pl = build_grid(10, 10, no_wall);
        CHECK(osk_nav_load_memory(pl.data(), (u32)pl.size()) == OSK_OK);
        f32 a[3] = {50, 50, 10}, b[3] = {950, 850, 0}, pts[OSK_NAV_MAX_PATH][3];
        f32 z = -1;
        CHECK(osk_nav_locate(a, &z) && std::fabs(z) < 0.01f);
        const f32 chain[3] = {950, 850, 280}, cloud[3] = {950, 850, 900};  // a pull chain hangs that high: from the floor under it
        CHECK(osk_nav_find_path(a, chain, pts, OSK_NAV_MAX_PATH) == 1 && std::fabs(pts[0][2]) < 1.f);
        CHECK(osk_nav_find_path(a, cloud, pts, OSK_NAV_MAX_PATH) == 0);
        {   // outdoors that is a storey the map does not have (Helgen's inn): no way there by the street below it
            std::vector<u8> out = pl;
            ((OskNavHeader *)out.data())->world = 0x3C, ((OskNavHeader *)out.data())->cell = 0;
            osk_nav_shutdown(), osk_nav_init(nullptr);
            CHECK(osk_nav_load_memory(out.data(), (u32)out.size()) == OSK_OK);
            CHECK(osk_nav_find_path(a, chain, pts, OSK_NAV_MAX_PATH) == 0);
            osk_nav_shutdown(), osk_nav_init(nullptr);
            CHECK(osk_nav_load_memory(pl.data(), (u32)pl.size()) == OSK_OK);
        }
        u32 n = osk_nav_find_path(a, b, pts, OSK_NAV_MAX_PATH);
        for (u32 i = 0; i < n; i++) std::printf("  open pt %u: %.1f %.1f\n", i, (double)pts[i][0], (double)pts[i][1]);
        CHECK(n == 1);
        CHECK(n && std::fabs(pts[n - 1][0] - 950) < 0.1f && std::fabs(pts[n - 1][1] - 850) < 0.1f);
        f32 off[3] = {5000, 5000, 0};
        CHECK(!osk_nav_locate(off, nullptr));
        // corrupt payloads are refused instead of read out of bounds
        {
            std::vector<u8> bad = pl;
            OskNavHeader *h = (OskNavHeader *)bad.data();
            h->tris_offset = (u32)bad.size() - 4;  // triangle table past the end
            CHECK(osk_nav_load_memory(bad.data(), (u32)bad.size()) != OSK_OK);
            bad = pl;
            h = (OskNavHeader *)bad.data();
            ((OskNavTri *)(bad.data() + h->tris_offset))[0].v[1] = 0xFFFF;  // vertex index out of range
            CHECK(osk_nav_load_memory(bad.data(), (u32)bad.size()) != OSK_OK);
            bad = pl;
            h = (OskNavHeader *)bad.data();
            ((OskNavTri *)(bad.data() + h->tris_offset))[0].n[0] = (s32)h->tri_count + 7;  // neighbour out of range
            CHECK(osk_nav_load_memory(bad.data(), (u32)bad.size()) != OSK_OK);
            CHECK(osk_nav_load_memory(pl.data(), (u32)pl.size()) == OSK_OK);  // the good one still loads
        }
    }
    {   // dynamic obstacle (closed door / barrier) in the middle of an open floor: the path goes around it, removal restores it
        std::vector<u8> pl = build_grid(10, 10, no_wall);
        CHECK(osk_nav_load_memory(pl.data(), (u32)pl.size()) == OSK_OK);
        f32 a[3] = {50, 450, 0}, b[3] = {950, 450, 0}, ob[3] = {500, 450, 0}, pts[OSK_NAV_MAX_PATH][3];
        CHECK(osk_nav_find_path(a, b, pts, OSK_NAV_MAX_PATH) == 1);
        u32 h = osk_nav_add_obstacle(ob, 160.f, 100.f);
        CHECK(h != 0 && osk_nav_obstacle_count() == 1);
        CHECK(osk_nav_blocked(ob));
        f32 far_p[3] = {500, 900, 0};
        CHECK(!osk_nav_blocked(far_p));
        u32 n = osk_nav_find_path(a, b, pts, OSK_NAV_MAX_PATH);
        CHECK(n >= 2);
        bool inside = false;
        for (u32 i = 0; i < n; i++) inside |= osk_nav_blocked(pts[i]) != 0;
        CHECK(!inside);
        std::printf("synthetic: obstacle path %u points, length %.0f\n", n, (double)path_len(a, pts, n));
        osk_nav_remove_obstacle(h);
        CHECK(osk_nav_obstacle_count() == 0 && !osk_nav_blocked(ob));
        osk_nav_remove_obstacle(h);  // stale handle: no-op
        CHECK(osk_nav_find_path(a, b, pts, OSK_NAV_MAX_PATH) == 1);
        osk_nav_add_obstacle(ob, 50.f, 50.f);
        osk_nav_clear_obstacles();
        CHECK(osk_nav_obstacle_count() == 0);
    }
    {   // rubble in the street (a box that cuts the mesh, turned by 30 degrees): the way goes round it, close by, and is the old one when it is gone
        std::vector<u8> pl = build_grid(10, 10, no_wall);
        CHECK(osk_nav_load_memory(pl.data(), (u32)pl.size()) == OSK_OK);
        const f32 a[3] = {50, 450, 0}, b[3] = {950, 450, 0}, mid[3] = {500, 450, 0};
        f32 pts[OSK_NAV_MAX_PATH][3];
        OskNavCut c = {{500, 450, 0}, {230, 70, 100}, {0.866f, 0.5f}};
        const auto clear = [&](const f32 from[3], u32 n) {
            f32 p[3] = {from[0], from[1], from[2]};
            for (u32 i = 0; i < n; i++) {
                for (int k = 0; k <= 50; k++) {
                    const f32 x = p[0] + (pts[i][0] - p[0]) * (f32)k / 50.f - c.c[0], y = p[1] + (pts[i][1] - p[1]) * (f32)k / 50.f - c.c[1];
                    if (std::fabs(x * c.axis[0] + y * c.axis[1]) < c.half[0] && std::fabs(y * c.axis[0] - x * c.axis[1]) < c.half[1]) return false;
                }
                std::memcpy(p, pts[i], 12);
            }
            return n > 0;
        };
        const auto way = [&](u32 tk, u32 *n) {
            int r = 0;
            for (int f = 0; f < 1000 && (r = osk_nav_poll(tk, pts, OSK_NAV_MAX_PATH, n)) == 0; f++) osk_nav_update(nullptr);
            return r;
        };
        osk_nav_set_cuts(&c, 1);
        u32 n = osk_nav_find_path(a, b, pts, OSK_NAV_MAX_PATH);
        CHECK(n >= 2 && clear(a, n) && path_len(a, pts, n) < 1100.f);
        CHECK(way(osk_nav_request(a, b), &n) == 1 && n >= 2 && clear(a, n));
        CHECK(osk_nav_find_path(a, mid, pts, OSK_NAV_MAX_PATH) == 1); /* to somebody who stands in it */
        c.c[2] = 400.f; /* on the floor above */
        osk_nav_set_cuts(&c, 1);
        CHECK(osk_nav_find_path(a, b, pts, OSK_NAV_MAX_PATH) == 1);
        c.c[2] = 0.f, c.half[0] = 2000.f; /* from wall to wall: as if it were not there */
        osk_nav_set_cuts(&c, 1);
        CHECK(osk_nav_find_path(a, b, pts, OSK_NAV_MAX_PATH) == 1);
        CHECK(way(osk_nav_request(a, b), &n) == 1 && n == 1);
        osk_nav_set_cuts(nullptr, 0);
        CHECK(osk_nav_find_path(a, b, pts, OSK_NAV_MAX_PATH) == 1);
    }
    {   // a door a hunt found shut: hunts go round it (it counts 200 to each side), everybody else through; after a while it is tried again
        std::vector<u8> pl = build_grid(10, 10, no_wall);
        CHECK(osk_nav_load_memory(pl.data(), (u32)pl.size()) == OSK_OK);
        const f32 a[3] = {50, 450, 0}, b[3] = {950, 450, 0}, door[3] = {500, 450, 0}, face[2] = {-1, 0};
        f32 pts[OSK_NAV_MAX_PATH][3];
        u32 n = 0;
        const auto way = [&](u32 tk) {
            int r = 0;
            for (int f = 0; f < 1000 && (r = osk_nav_poll(tk, pts, OSK_NAV_MAX_PATH, &n)) == 0; f++) osk_nav_update(nullptr);
            return r;
        };
        CHECK(way(osk_nav_request_hunt(a, b, 1)) == 1 && n == 1);
        osk_nav_shut_door(door, face, 0);  // only closed: shut to an animal, no matter to who can open it
        CHECK(way(osk_nav_request_hunt(a, b, 0)) == 1 && n >= 2);
        CHECK(way(osk_nav_request_hunt(a, b, 1)) == 1 && n == 1);
        osk_nav_shut_door(door, face, 1);
        osk_nav_shut_door(door, face, 0);  // (it stays locked when an animal comes to it)
        CHECK(way(osk_nav_request_hunt(a, b, 1)) == 1 && n >= 2);
        bool through = false;
        f32 p[3] = {a[0], a[1], a[2]};
        for (u32 i = 0; i < n; i++) {
            if ((p[0] < 500.f) != (pts[i][0] < 500.f)) {
                const f32 y = p[1] + (pts[i][1] - p[1]) * (500.f - p[0]) / (pts[i][0] - p[0]);
                through |= y > 320.f && y < 580.f; // (the widest door is 260; a corner may be cut beyond it)
            }
            std::memcpy(p, pts[i], sizeof p);
        }
        CHECK(!through);
        CHECK(way(osk_nav_request(a, b)) == 1 && n == 1);
        CHECK(osk_nav_find_path(a, b, pts, OSK_NAV_MAX_PATH) == 1);
        for (int f = 0; f < 901; f++) osk_nav_update(nullptr);
        CHECK(way(osk_nav_request_hunt(a, b, 1)) == 1 && n == 1);
    }
    {   // sent to a marker 300 over the floor behind a wall (Dragonsreach's upper hall): round the wall, not straight at it
        std::vector<u8> pl = build_grid(10, 10, wall_x5);
        CHECK(osk_nav_load_memory(pl.data(), (u32)pl.size()) == OSK_OK);
        const f32 a[3] = {250, 150, 0}, b[3] = {850, 150, 300};
        f32 out[OSK_NAV_MAX_PATH][3];
        CHECK(!osk_nav_request(a, b)); // (the player's way and a hunter's are asked for as before)
        const u32 tk = osk_nav_request_marker(a, b);
        CHECK(tk != 0);
        int r = 0;
        u32 m = 0;
        for (int f = 0; tk && f < 100 && !r; f++) osk_nav_update(nullptr), r = osk_nav_poll(tk, out, OSK_NAV_MAX_PATH, &m);
        CHECK(r == 1 && m >= 2);
        const f32 far_up[3] = {850, 150, 900};
        CHECK(!osk_nav_request_marker(a, far_up)); // (two storeys up is another place)
    }
    {   // people keep to the road (the original: next to nothing for it, fPreferredTriangleMultiplier): not across the bend, but straight
        // to where one can walk straight, and never straight to a place that is only on the way (osk_nav_ticket_leg)
        auto ask = [](const f32 *from, const f32 *to, int leg, f32 out[][3], u32 *m) {
            const u32 tk = osk_nav_request_marker(from, to);
            if (leg) osk_nav_ticket_leg(tk);
            int r = 0;
            for (int f = 0; tk && f < 100 && !r; f++) osk_nav_update(nullptr), r = osk_nav_poll(tk, out, OSK_NAV_MAX_PATH, m);
            return r;
        };
        auto on_road = [](const f32 *from, f32 out[][3], u32 m) { // the share of the way that is
            int on = 0, all = 0;
            f32 p[2] = {from[0], from[1]};
            for (u32 i = 0; i < m; i++) {
                for (int k = 0; k < 20; k++, all++) {
                    const f32 x = p[0] + (out[i][0] - p[0]) * (f32)k / 20.f, y = p[1] + (out[i][1] - p[1]) * (f32)k / 20.f;
                    on += bent_road((int)(x / 100.f), (int)(y / 100.f)) != 0;
                }
                p[0] = out[i][0], p[1] = out[i][1];
            }
            return (f32)on / (f32)(all ? all : 1);
        };
        const f32 a[3] = {150, 150, 0}, b[3] = {1850, 1830, 0};
        f32 out[OSK_NAV_MAX_PATH][3];
        u32 m = 0;
        std::vector<u8> open = build_grid_ex(20, 20, no_wall, nullptr, bent_road), built = build_grid_ex(20, 20, hut, nullptr, bent_road);
        CHECK(osk_nav_load_memory(open.data(), (u32)open.size()) == OSK_OK);
        CHECK(ask(a, b, 0, out, &m) == 1 && m == 1);
        CHECK(ask(a, b, 1, out, &m) == 1 && m >= 2 && on_road(a, out, m) > 0.95f);
        CHECK(osk_nav_load_memory(built.data(), (u32)built.size()) == OSK_OK); // (a house in the straight line)
        CHECK(ask(a, b, 0, out, &m) == 1 && m >= 2 && on_road(a, out, m) > 0.95f);
        CHECK(osk_nav_find_path(a, b, out, OSK_NAV_MAX_PATH) >= 2); // (the player's own way may cut the corner)
        // round a pond where that is no four times as far
        std::vector<u8> pond = build_grid_ex(20, 20, no_wall, nullptr, road_or_pond);
        CHECK(osk_nav_load_memory(pond.data(), (u32)pond.size()) == OSK_OK);
        const f32 c[3] = {550, 850, 0}, d[3] = {1450, 850, 0};
        CHECK(ask(c, d, 0, out, &m) == 1 && m >= 2 && path_len(c, out, m) > 1200.f);
    }
    {   // wall: path bends around (550, 800) corner, roughly the optimal length
        std::vector<u8> pl = build_grid(10, 10, wall_x5);
        CHECK(osk_nav_load_memory(pl.data(), (u32)pl.size()) == OSK_OK);
        f32 a[3] = {250, 150, 0}, b[3] = {850, 150, 0}, pts[OSK_NAV_MAX_PATH][3];
        u32 n = osk_nav_find_path(a, b, pts, OSK_NAV_MAX_PATH);
        CHECK(n >= 2);
        bool above = false;
        for (u32 i = 0; i < n; i++) above |= pts[i][1] >= 790.f;
        CHECK(above);
        f32 L = path_len(a, pts, n);
        f32 opt = std::sqrt(250.f * 250.f + 650.f * 650.f) * 2.f; // via the wall's top corner (500..600, 800)
        std::printf("synthetic: wall path %u points, length %.0f (corner bound %.0f)\n", n, (double)L, (double)opt);
        CHECK(L > opt * 0.95f && L < opt * 1.15f);
        // segments never cross the wall cells (x in 500..600, y < 800)
        f32 prev[3] = {a[0], a[1], a[2]};
        bool crosses = false;
        for (u32 i = 0; i < n; i++) {
            for (int s = 1; s < 32; s++) {
                f32 t = s / 32.f, x = prev[0] + (pts[i][0] - prev[0]) * t, y = prev[1] + (pts[i][1] - prev[1]) * t;
                if (x > 501 && x < 599 && y < 799) crosses = true;
            }
            std::memcpy(prev, pts[i], 12);
        }
        CHECK(!crosses);
        // tickets under a tiny budget: completes over several updates, then hits the corridor cache
        cfg.expansions_per_frame = 4;
        osk_nav_shutdown();
        CHECK(osk_nav_init(&cfg) == OSK_OK);
        CHECK(osk_nav_load_memory(pl.data(), (u32)pl.size()) == OSK_OK);
        u32 tk = osk_nav_request(a, b);
        CHECK(tk != 0);
        int r = 0, frames = 0;
        u32 m = 0;
        f32 out[OSK_NAV_MAX_PATH][3];
        while ((r = osk_nav_poll(tk, out, OSK_NAV_MAX_PATH, &m)) == 0 && frames < 1000) { osk_nav_update(nullptr); frames++; }
        CHECK(r == 1 && m == n && frames > 3);
        CHECK(osk_nav_stats()->expansions_last <= 4);
        u32 tk2 = osk_nav_request(a, b);
        osk_nav_update(nullptr);
        CHECK(osk_nav_poll(tk2, out, OSK_NAV_MAX_PATH, &m) == 1 && osk_nav_stats()->cache_hits == 1);
        std::printf("synthetic: ticket finished after %d updates of 4 expansions, cache hit on repeat\n", frames);
        // the same way under a time limit instead: some at a time, and the same way in the end
        cfg.expansions_per_frame = 1024, cfg.us_per_frame = 1;
        osk_nav_shutdown();
        CHECK(osk_nav_init(&cfg) == OSK_OK);
        CHECK(osk_nav_load_memory(pl.data(), (u32)pl.size()) == OSK_OK);
        tk2 = osk_nav_request(a, b);
        frames = 0;
        while ((r = osk_nav_poll(tk2, out, OSK_NAV_MAX_PATH, &m)) == 0 && frames < 1000) { osk_nav_update(nullptr); frames++; }
        CHECK(r == 1 && m == n);
        cfg.expansions_per_frame = 4, cfg.us_per_frame = 0;
        osk_nav_shutdown();
        CHECK(osk_nav_init(&cfg) == OSK_OK);
        CHECK(osk_nav_load_memory(pl.data(), (u32)pl.size()) == OSK_OK);
        // cancelling the ticket being searched frees the search: the next request still completes
        f32 c[3] = {50, 850, 0}, d[3] = {950, 50, 0};
        u32 tk3 = osk_nav_request(c, d);
        osk_nav_update(nullptr);
        osk_nav_cancel(tk3);
        u32 tk4 = osk_nav_request(d, c);
        CHECK(tk4 != 0);
        frames = 0;
        while ((r = osk_nav_poll(tk4, out, OSK_NAV_MAX_PATH, &m)) == 0 && frames < 1000) { osk_nav_update(nullptr); frames++; }
        CHECK(r == 1 && m > 0);
    }
    {   // water avoidance in shortcutting: A* avoids water pond (3x cost), shortcutting must NOT cut straight through water
        std::vector<u8> pl = build_grid_ex(10, 10, no_wall, nullptr, water_pond);
        CHECK(osk_nav_load_memory(pl.data(), (u32)pl.size()) == OSK_OK);
        f32 a[3] = {250, 450, 0}, b[3] = {750, 450, 0}, pts[OSK_NAV_MAX_PATH][3];
        u32 n = osk_nav_find_path(a, b, pts, OSK_NAV_MAX_PATH);
        CHECK(n >= 2); // must detour around the water pond, NOT 1 straight segment through water
        bool wet = false;
        f32 prev[3] = {a[0], a[1], a[2]};
        for (u32 i = 0; i < n; i++) {
            for (int s = 1; s < 16; s++) {
                f32 t = s / 16.f;
                f32 p[3] = {prev[0] + (pts[i][0] - prev[0]) * t, prev[1] + (pts[i][1] - prev[1]) * t, 0.f};
                if (p[0] > 320.f && p[0] < 680.f && p[1] > 220.f && p[1] < 680.f) wet = true;
            }
            std::memcpy(prev, pts[i], 12);
        }
        CHECK(!wet);
        // osk_nav_area_near ignores water triangles and measures walkable area accurately
        f32 dry_spot[3] = {150, 150, 0}, wet_spot[3] = {500, 450, 0};
        CHECK(osk_nav_area_near(dry_spot, 250.f) >= 250.f);
        CHECK(osk_nav_area_near(wet_spot, 100.f) < 1.f);
    }
    {   // fSmoothingStepHeight = 25.0 cliff rejection: A* detours around the 200 u steep ridge at x=5 (y<=7);
        // shortcutting must NOT collapse straight across the ridge even though endpoints share z = 0!
        std::vector<u8> pl = build_grid_ex(10, 10, no_wall, cliff_height, nullptr);
        CHECK(osk_nav_load_memory(pl.data(), (u32)pl.size()) == OSK_OK);
        f32 a[3] = {250, 650, 0}, b[3] = {750, 650, 0}, pts[OSK_NAV_MAX_PATH][3];
        u32 n = osk_nav_find_path(a, b, pts, OSK_NAV_MAX_PATH);
        CHECK(n >= 2);
        bool went_around = false;
        for (u32 i = 0; i < n; i++) went_around |= pts[i][1] >= 790.f;
        CHECK(went_around);
    }
    {   // long corridor > 256 triangles (20x16 zigzag maze): succeeds without failing CORRIDOR_MAX = 256
        std::vector<u8> pl = build_grid(20, 16, zigzag_wall);
        CHECK(osk_nav_load_memory(pl.data(), (u32)pl.size()) == OSK_OK);
        f32 a[3] = {50, 50, 0}, b[3] = {1950, 1450, 0}, pts[OSK_NAV_MAX_PATH][3];
        u32 n = osk_nav_find_path(a, b, pts, OSK_NAV_MAX_PATH);
        CHECK(n >= 4);
        std::printf("synthetic: zigzag long corridor (>256 tris) found %u waypoints\n", n);
    }
    osk_nav_shutdown();
}

static std::string g_data;

// Hadvar's and Ralof's way down to Riverwood, by the Guardian Stones: the road goes round there by the lake, and they left it
// (recorded in the original: x is 3126 at the most westerly).
static void guardian_stones() {
    const f32 from[3] = {5429.f, -59585.f, 2278.f}, to[3] = {6749.f, -55490.f, 620.f};
    const OskNavStats *st = osk_nav_stats();
    osk_nav_set_location(0x3C, 0);
    for (int f = 0; f < 4000 && (f < 60 || st->cells_loaded < 9 || st->cells_pending); f++) { osk_stream_pump(20000); osk_nav_update(from); usleep(1000); }
    f32 pts[OSK_NAV_MAX_PATH][3], west = 1e9f;
    u32 n = 0, looked = 0;
    const u32 tk = osk_nav_request_marker(from, to);
    osk_nav_ticket_leg(tk);
    int r = 0;
    for (int f = 0; tk && f < 400 && !r; f++) osk_nav_update(from), looked += st->expansions_last, r = osk_nav_poll(tk, pts, OSK_NAV_MAX_PATH, &n);
    for (u32 i = 0; i < n; i++) west = std::min(west, pts[i][0]);
    std::printf("guardian stones: %u points, by x %.0f, %u places looked at\n", n, (double)west, looked);
    CHECK(r == 1 && west < 3800.f);
    CHECK(looked < 800); // (196; 783 before, when he went across)
}
// The long way from Riverwood to Whiterun's gate with the route file built anew: by the road past the meadery, not over the fields.
static void by_the_road() {
#ifdef OSK_NAVROUTE_EXE
    const std::string out = "nav_test_route.osk";
    CHECK(std::system(("\"" + std::string(OSK_NAVROUTE_EXE) + "\" \"" + g_data + "navmesh.osk\" " + out + " > /dev/null").c_str()) == 0);
    CHECK(osk_pak_mount(out.c_str()) != nullptr);
    osk_nav_set_location(0x1A26F, 0);
    osk_nav_set_location(0x3C, 0);
    const f32 from[3] = {19157.f, -46588.f, -144.f}, to[3] = {22345.f, -14143.f, -4300.f};
    static f32 pts[64][3];
    const u32 n = osk_nav_route(from, to, pts, 64);
    f32 east = -1e9f;
    for (u32 i = 0; i < n; i++) east = std::max(east, pts[i][0]);
    std::printf("riverwood to whiterun: %u places, by x %.0f\n", n, (double)east);
    CHECK(n > 10 && east > 32000.f);
    // in a house on the way: who walks on outside keeps to the same road, and not to the straight line over the mountains
    osk_nav_set_location(0, 0x133C6);
    static f32 in[64][3];
    CHECK(osk_nav_route_held(0x3C) && !osk_nav_route_held(0x1A26F));
    CHECK(osk_nav_route(from, to, in, 64) == n && !std::memcmp(in, pts, n * sizeof pts[0]));
    std::remove(out.c_str());
#endif
}

static void real_data() {
    struct stat sb;
    if (stat((g_data + "navmesh.osk").c_str(), &sb) != 0) { std::printf("real data: SKIP (no navmesh.osk)\n"); return; }
    CHECK(osk_pak_mount((g_data + "navmesh.osk").c_str()) != nullptr);
    OskNavConfig cfg;
    osk_nav_default_config(&cfg);
    CHECK(osk_nav_init(&cfg) == OSK_OK);
    // --- Sleeping Giant Inn (0x133C6): every pair of furniture markers on the navmesh
    osk_nav_set_location(0, 0x133C6);
    const OskNavStats *st = osk_nav_stats();
    osk_nav_update(nullptr);
    for (int f = 0; f < 4000 && st->cells_pending; f++) { osk_stream_pump(20000); osk_nav_update(nullptr); usleep(1000); } // T-P4: streamed
    std::printf("inn: %u cells, %u triangles, %llu bytes\n", st->cells_loaded, st->tris_loaded, (unsigned long long)st->bytes);
    osk_nav_update(nullptr);
    CHECK(st->cells_loaded == 1 && st->tris_loaded > 100);
    OskNavFurnView fv[128];
    f32 c0[3] = {0, 0, 0};
    u32 nf = osk_nav_furniture(c0, 1e6f, 0, fv, 128);
    u32 kinds[OSK_FURN_KIND_COUNT] = {};
    for (u32 i = 0; i < nf; i++) kinds[fv[i].furn->kind]++;
    std::printf("inn furniture: %u refs (chairs %u benches %u beds %u lean %u)\n", nf, kinds[OSK_FURN_CHAIR], kinds[OSK_FURN_BENCH],
                kinds[OSK_FURN_BED], kinds[OSK_FURN_LEAN]);
    CHECK(kinds[OSK_FURN_CHAIR] + kinds[OSK_FURN_BENCH] >= 6 && kinds[OSK_FURN_BED] >= 2);
    std::vector<std::array<f32, 3>> spots;
    for (u32 i = 0; i < nf; i++)
        for (u32 m = 0; m < fv[i].furn->marker_count; m++) {
            const OskNavMarker &mk = fv[i].markers[m];
            f32 p[3] = {mk.pos[0] + std::sin(mk.heading) * 60.f, mk.pos[1] + std::cos(mk.heading) * 60.f, mk.pos[2]};
            if (osk_nav_locate(p, nullptr)) spots.push_back({p[0], p[1], p[2]});
        }
    u32 ok = 0, total = 0;
    double sum_us = 0, max_us = 0;
    for (size_t i = 0; i < spots.size(); i++)
        for (size_t j = 0; j < spots.size(); j += 3) {
            if (i == j) continue;
            f32 pts[OSK_NAV_MAX_PATH][3];
            auto t0 = std::chrono::steady_clock::now();
            u32 n = osk_nav_find_path(spots[i].data(), spots[j].data(), pts, OSK_NAV_MAX_PATH);
            double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
            sum_us += us;
            max_us = us > max_us ? us : max_us;
            total++;
            ok += n > 0;
        }
    std::printf("inn HOST: %u path queries between furniture entry points, %u found, %.1f us mean, %.1f us max\n", total, ok,
                total ? sum_us / total : 0.0, max_us);
    CHECK(total > 20 && ok * 10 >= total * 8);
    // --- Riverwood exterior: stream 5x5 cells around the town, paths across cell borders
    osk_nav_set_location(0x3C, 0);
    f32 focus[3] = {20000.f, -46000.f, 0.f};
    for (int f = 0; f < 4000 && (st->cells_loaded < 9 || st->cells_pending); f++) { osk_stream_pump(20000); osk_nav_update(focus); usleep(1000); }
    std::printf("riverwood: %u cells resident, %u triangles, %llu KB\n", st->cells_loaded, st->tris_loaded, (unsigned long long)(st->bytes >> 10));
    CHECK(st->cells_loaded >= 9);
    // forge area -> Sleeping Giant door area -> lumber mill: known-walkable town spots (x, y; z from the navmesh)
    f32 spots_xy[][2] = {{19400.f, -45800.f}, {21700.f, -45300.f}, {17700.f, -47200.f}, {23400.f, -44300.f}, {20500.f, -48200.f},
                         {16400.f, -45200.f}, {24600.f, -46900.f}};
    std::vector<std::array<f32, 3>> ext;
    for (auto &s : spots_xy) {
        f32 p[3] = {s[0], s[1], 0.f}, z;
        // probe heights: town is around z -200..400
        for (f32 zz = -400.f; zz <= 1200.f; zz += 150.f) {
            p[2] = zz;
            if (osk_nav_locate(p, &z)) { p[2] = z; ext.push_back({p[0], p[1], p[2]}); break; }
        }
    }
    std::printf("riverwood: %zu of %zu probe spots on the navmesh\n", ext.size(), sizeof spots_xy / sizeof spots_xy[0]);
    CHECK(ext.size() >= 4);
    ok = total = 0;
    sum_us = max_us = 0;
    u32 cross = 0;
    for (size_t i = 0; i < ext.size(); i++)
        for (size_t j = 0; j < ext.size(); j++) {
            if (i == j) continue;
            f32 pts[OSK_NAV_MAX_PATH][3];
            auto t0 = std::chrono::steady_clock::now();
            u32 n = osk_nav_find_path(ext[i].data(), ext[j].data(), pts, OSK_NAV_MAX_PATH);
            double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
            sum_us += us;
            max_us = us > max_us ? us : max_us;
            total++;
            ok += n > 0;
            if (n && (int)std::floor(ext[i][0] / 4096.f) != (int)std::floor(ext[j][0] / 4096.f)) cross++;
        }
    std::printf("riverwood HOST: %u path queries, %u found (%u across cell borders), %.1f us mean, %.1f us max\n", total, ok, cross,
                total ? sum_us / total : 0.0, max_us);
    CHECK(ok * 10 >= total * 7 && cross > 0);
    // budgeted tickets: everything at once, default budget, frames until all done
    std::vector<u32> tks;
    for (size_t i = 0; i < ext.size(); i++)
        for (size_t j = 0; j < ext.size(); j++)
            if (i != j && tks.size() < 32) tks.push_back(osk_nav_request(ext[i].data(), ext[j].data()));
    int frames = 0;
    u32 pending = (u32)tks.size();
    double upd_sum = 0, upd_max = 0;
    std::vector<int> done(tks.size(), 0);
    while (pending && frames < 600) {
        osk_nav_update(focus);
        upd_sum += st->update_us;
        upd_max = st->update_us > upd_max ? st->update_us : upd_max;
        frames++;
        for (size_t k = 0; k < tks.size(); k++) {
            if (done[k]) continue;
            f32 pts[OSK_NAV_MAX_PATH][3];
            u32 n;
            int r = osk_nav_poll(tks[k], pts, OSK_NAV_MAX_PATH, &n);
            if (r != 0) { done[k] = 1; pending--; }
        }
    }
    std::printf("riverwood HOST tickets: %zu requests drained in %d updates (budget %u expansions), update %.1f us mean, %.1f us max, "
                "cache hits %u\n", tks.size(), frames, cfg.expansions_per_frame, frames ? upd_sum / frames : 0.0, upd_max, st->cache_hits);
    CHECK(pending == 0);

    // Regression: off-navmesh recovery from the terrain ridge south of Riverwood's lumber mill log pile
    // (20352, -43584, -96), where Gerdur & Ralof previously had no navmesh within 128 u and stayed stuck.
    {
        f32 stuck[3] = {20352.f, -43584.f, -96.f};
        f32 house[3] = {21462.5f, -42048.1f, -122.f};
        CHECK(!osk_nav_locate(stuck, nullptr)); // strict locate still reports off-navmesh
        f32 pts[OSK_NAV_MAX_PATH][3];
        u32 n = osk_nav_find_path(stuck, house, pts, OSK_NAV_MAX_PATH);
        CHECK(n >= 2 && pts[0][2] < 0.f); // snaps to ground-level navmesh, not elevated mill deck (+90.6)
        u32 tk = osk_nav_request(stuck, house);
        CHECK(tk != 0);
        int r = 0;
        u32 tn = 0;
        for (int f = 0; f < 120 && r == 0; f++) {
            osk_nav_update(focus);
            r = osk_nav_poll(tk, pts, OSK_NAV_MAX_PATH, &tn);
        }
        CHECK(r == 1 && tn >= 2 && pts[0][2] < 0.f);
    }
    guardian_stones();
    by_the_road();
    osk_nav_shutdown();
}

int main() {
    locked_doors();
    synthetic();
    gap();
    const char *env = std::getenv("OSK_DATA");
    g_data = env ? env : (std::string(std::getenv("HOME") ? std::getenv("HOME") : ".") + "/OpenSK-Vita-data/");
    if (!g_data.empty() && g_data.back() != '/') g_data += '/';
    osk_platform_init();
    OskStreamConfig sc;
    osk_stream_default_config(&sc);
    if (osk_stream_init(&sc) == OSK_OK) {
        real_data();
        osk_stream_shutdown();
    }
    osk_pak_unmount_all();
    std::printf("test_actor_nav: %d checks, %d failures\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
