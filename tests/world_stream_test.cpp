// Host tests: grid streaming across a synthetic world, hysteresis, prefetch, LOD hiding, interiors,
// build_draws correctness vs brute force, and zero allocations during steady-state frames.
#include <cmath>
#include <set>

#include <common/pak_writer.h>

#include "asset/asset_shim.h"
#include "asset/pak.h"
#include "asset/stream.h"
#include "asset_mock_gpu.h"
#include "world/world.h"
#include "world_view_util.h"
extern "C" {
#include "core/frame.h"
}

#include <osk/pvs.h>

static const u32 WORLD = 0x3C;
static const int GW = 24, GH = 24;  // cells 0..23
static const int REFS_PER_CELL = 24;
static const u32 INTERIOR_FORM = 0x000165A7;

static u64 mesh_key(int i) { return osk_path_key(("meshes/w/m" + std::to_string(i) + ".nif").c_str()); }
static const u64 MILL = osk_path_key("meshes/architecture/solitude/swindmill.nif");
static u64 lod_mesh_key(int lvl, int x, int y, int kind) {
    return osk_path_key(("meshes/lod/" + std::to_string(lvl) + "_" + std::to_string(x) + "_" + std::to_string(y) + "_" +
                         std::to_string(kind) + ".nif").c_str());
}
static u64 tex_key(int i) { return osk_path_key(("textures/w/t" + std::to_string(i) + ".dds").c_str()); }
static bool cell_exists(int x, int y) { // a hole (ocean); a whole L4 block (a walled city's world)
    return !(x >= 10 && x <= 11 && y >= 18 && y <= 19) && !(x >= 20 && y >= 20);
}

static const int PVS_CX = 14, PVS_CY = 8;
static const float PVS_POS[3] = {14.5f * OSK_CELL_SIZE + 20.f, 8.5f * OSK_CELL_SIZE + 20.f, 256.f + 10.f};
static std::vector<u8> g_pvs_cells[2];

struct RefInfo { float x, y, z, r; int cx, cy; bool renderable; };
static std::vector<RefInfo> g_refs;
static const int MILL_CX = 20, MILL_CY = 3; // a windmill stands in this cell: the mill (submesh 0) and its sails (1)
static float g_mill[3];

static float frand(u32 &s) { s = s * 1664525u + 1013904223u; return (float)(s >> 8) / 16777216.0f; }

static std::string build_world_pak() {
    std::string path = test_tmp_path("world.osk");
    osk::PakWriter w;
    w.open(path);
    for (int i = 0; i < 8; i++) { auto t = make_texture(128, 128); w.add(tex_key(i), OSK_ASSET_TEXTURE, t.data(), t.size()); }
    for (int i = 0; i < 30; i++) {
        std::vector<TestMaterial> mats(1 + i % 2);
        mats[0].diffuse = tex_key(i % 8);
        if (mats.size() > 1) { mats[1].diffuse = tex_key((i + 3) % 8); mats[1].flags = (i % 4 == 1) ? OSK_MAT_ALPHA_BLEND : OSK_MAT_ALPHA_TEST; }
        auto m = make_mesh(mats, 2000);
        w.add(mesh_key(i), OSK_ASSET_MESH, m.data(), m.size());
    }
    {
        std::vector<TestMaterial> mats(2);
        mats[0].diffuse = mats[1].diffuse = tex_key(0);
        auto m = make_mesh(mats, 0, 1000.f);
        ((OskSubmesh *)(m.data() + ((const OskMeshHeader *)m.data())->submesh_offset))[1].flags |= OSK_SUBMESH_ANIMATED;
        w.add(MILL, OSK_ASSET_MESH, m.data(), m.size());
    }
    // world index
    std::vector<OskWorldCellEntry> cells;
    for (int y = 0; y < GH; y++)
        for (int x = 0; x < GW; x++) {
            if (!cell_exists(x, y)) continue;
            OskWorldCellEntry e{};
            e.grid_x = (s16)x; e.grid_y = (s16)y; e.flags = OSK_CELLF_EXTERIOR | OSK_CELLF_HAS_TERRAIN;
            e.ref_count = REFS_PER_CELL; e.z_min = -200; e.z_max = 600;
            cells.push_back(e);
        }
    std::vector<OskWorldLodEntry> lods;
    for (int lvl : {4, 8, 16, 32})
        for (int y = 0; y < GH; y += lvl)
            for (int x = 0; x < GW; x += lvl)
                for (int kind = 0; kind < 2; kind++) {
                    OskWorldLodEntry l{};
                    l.grid_x = (s16)x; l.grid_y = (s16)y; l.level = (u8)lvl; l.kind = (u8)kind;
                    l.mesh_key = lod_mesh_key(lvl, x, y, kind);
                    lods.push_back(l);
                    std::vector<TestMaterial> mats(1);
                    mats[0].diffuse = tex_key(0);
                    mats[0].shader = OSK_SHADER_LOD;
                    auto m = make_mesh(mats, 0, lvl * 2900.f);
                    w.add(l.mesh_key, OSK_ASSET_MESH, m.data(), m.size());
                }
    OskWorldHeader h{};
    h.magic = OSK_WORLD_MAGIC; h.version = OSK_WORLD_VERSION; h.world_form_id = WORLD;
    std::strcpy(h.editor_id, "TestWorld");
    h.min_x = 0; h.min_y = 0; h.max_x = GW - 1; h.max_y = GH - 1;
    std::vector<u8> b(sizeof h);
    pad16(b);
    h.cell_count = (u32)cells.size(); h.cell_offset = (u32)b.size();
    b.insert(b.end(), (u8 *)cells.data(), (u8 *)(cells.data() + cells.size()));
    pad16(b);
    h.lod_count = (u32)lods.size(); h.lod_offset = (u32)b.size();
    b.insert(b.end(), (u8 *)lods.data(), (u8 *)(lods.data() + lods.size()));
    std::memcpy(b.data(), &h, sizeof h);
    w.add(osk_synth_key(OSK_ASSET_WORLD, WORLD, 0, 0), OSK_ASSET_WORLD, b.data(), b.size(), "world");
    // cells + terrain
    u32 seed = 7;
    u64 layers[4][5] = {};
    for (int q = 0; q < 4; q++) layers[q][0] = tex_key(q);
    for (int y = 0; y < GH; y++)
        for (int x = 0; x < GW; x++) {
            if (!cell_exists(x, y)) continue;
            std::vector<TestRef> refs;
            for (int i = 0; i < REFS_PER_CELL; i++) {
                TestRef r;
                r.mesh_key = mesh_key((x * 7 + y * 13 + i) % 30);
                r.x = (x + frand(seed)) * OSK_CELL_SIZE; r.y = (y + frand(seed)) * OSK_CELL_SIZE; r.z = frand(seed) * 300.f;
                r.r = (i % 6 == 0) ? 2.0f : 30.f + frand(seed) * 300.f;  // some tiny refs exercise size culling
                if (i == 5) r.flags = OSK_REFF_MARKER;
                if (i == 6) r.mesh_key = 0;
                if (i == 7 && x == MILL_CX && y == MILL_CY) {
                    r.mesh_key = MILL, r.r = 1000.f;
                    g_mill[0] = r.x, g_mill[1] = r.y, g_mill[2] = r.z;
                }
                refs.push_back(r);
                g_refs.push_back({r.x, r.y, r.z, r.r, x, y, r.mesh_key != 0 && !(r.flags & OSK_REFF_MARKER)});
            }
            u64 tk = osk_synth_key(OSK_ASSET_TERRAIN, WORLD, (u32)x, (u32)y);
            auto c = make_cell(WORLD, x, y, refs, tk);
            if (x == PVS_CX && (y == PVS_CY || y == PVS_CY + 1)) g_pvs_cells[y - PVS_CY] = c;
            w.add(osk_synth_key(OSK_ASSET_CELL, WORLD, (u32)x, (u32)y), OSK_ASSET_CELL, c.data(), c.size());
            auto t = make_terrain(WORLD, x, y, layers);
            w.add(tk, OSK_ASSET_TERRAIN, t.data(), t.size());
        }
    { // T-PVS: around PVS_POS the even refs of one cell are hidden; the bits of its neighbour are stale (wrong hash)
        OskPvsCell pc[2]{};
        u32 bits = 0;
        for (int k = 0; k < 2; k++) {
            const OskCellHeader *ch = (const OskCellHeader *)g_pvs_cells[k].data();
            pc[k].grid_x = (s16)PVS_CX; pc[k].grid_y = (s16)(PVS_CY + k);
            pc[k].ref_count = ch->ref_count; pc[k].first_bit = bits;
            pc[k].hash = osk_pvs_refs_hash((const OskCellRef *)(g_pvs_cells[k].data() + ch->ref_offset), ch->ref_count) + (u32)k;
            bits += ch->ref_count;
        }
        OskPvsHeader ph{};
        ph.magic = OSK_PVS_MAGIC; ph.version = OSK_PVS_VERSION; ph.header_size = sizeof ph; ph.world_form_id = WORLD;
        ph.view_xy = 512.f; ph.view_z = 256.f;
        ph.cell_count = 2; ph.cell_offset = sizeof ph;
        ph.view_count = 3; ph.view_offset = ph.cell_offset + 2 * (u32)sizeof(OskPvsCell);
        ph.bit_count = bits; ph.set_bytes = (bits + 7) / 8; ph.set_count = 1;
        ph.remap_offset = ph.view_offset + 3 * (u32)sizeof(OskPvsView); ph.var_count = bits;
        ph.set_offset = ph.remap_offset + bits * 2;
        OskPvsView vw[3]{};
        for (int k = 0; k < 3; k++) {
            vw[k].x = (s16)std::floor(PVS_POS[0] / 512.f); vw[k].y = (s16)std::floor(PVS_POS[1] / 512.f);
            vw[k].z = (s16)(std::floor(PVS_POS[2] / 256.f) + k - 1);
        }
        vw[1].covered = 1; // the camera's sub-voxel (0, 0, 0) only
        std::vector<u8> pb(sizeof ph), set(ph.set_bytes, 0xFF);
        for (u32 i = 0; i < bits; i += 2) set[i >> 3] &= (u8)~(1u << (i & 7));
        std::memcpy(pb.data(), &ph, sizeof ph);
        pb.insert(pb.end(), (u8 *)pc, (u8 *)(pc + 2));
        pb.insert(pb.end(), (u8 *)vw, (u8 *)(vw + 3));
        for (u32 i = 0; i < bits; i++) { pb.push_back((u8)i); pb.push_back((u8)(i >> 8)); }
        pb.insert(pb.end(), set.begin(), set.end());
        w.add(osk_synth_key(OSK_ASSET_PVS, WORLD, 0, 0), OSK_ASSET_PVS, pb.data(), pb.size());
    }
    // interior
    std::vector<TestRef> irefs;
    for (int i = 0; i < 40; i++) irefs.push_back({mesh_key(i % 30), 100.f * i, 50.f, 0.f, 40.f});
    auto ic = make_cell(0, 0, 0, irefs, 0, OSK_CELLF_INTERIOR, INTERIOR_FORM);
    w.add(osk_synth_key(OSK_ASSET_CELL, 0, INTERIOR_FORM, 0), OSK_ASSET_CELL, ic.data(), ic.size());
    w.finish();
    return path;
}

static std::vector<OskDrawItem> g_items(16384);
static OskDrawList g_list;

/* T-GRIDHYST model: the world keeps its grid-centre cell until the camera is a full cell (detail radius 2) from the
 * centre cell's middle on X or Y; the expected regions follow this retained centre, not the camera cell. */
static int g_gc[2];
static bool g_gc_valid = false;
static void grid_track(const float pos[3]) {
    const float lim = OSK_CELL_SIZE;
    int cx = (int)std::floor(pos[0] / OSK_CELL_SIZE), cy = (int)std::floor(pos[1] / OSK_CELL_SIZE);
    if (!g_gc_valid || std::fabs(pos[0] - (g_gc[0] + 0.5f) * OSK_CELL_SIZE) >= lim ||
        std::fabs(pos[1] - (g_gc[1] + 0.5f) * OSK_CELL_SIZE) >= lim) {
        g_gc[0] = cx, g_gc[1] = cy;
        g_gc_valid = true;
    }
}

static void frame(const float pos[3], const float vel[3], float yaw, bool sleep = true) {
    grid_track(pos);
    osk_stream_pump(4000);
    osk_res_update();
    osk_world_update(pos, vel);
    OskFrameView v = make_view(pos[0], pos[1], pos[2], yaw, -0.05f);
    g_list.count = 0;
    osk_world_build_draws(&v, &g_list);
    if (sleep && !osk_stream_idle()) oskshim_sleep_us(200);
}

static void settle(const float pos[3], float yaw) {
    const float zero[3] = {0, 0, 0};
    for (int i = 0; i < 6000; i++) {
        frame(pos, zero, yaw);
        const OskWorldStats *s = osk_world_stats();
        if (i > 3 && osk_stream_idle() && s->res->pending == 0 && s->res->in_flight == 0 && s->pending_cell_requests == 0 &&
            s->res->waiting_deps == 0)
            break;
    }
    frame(pos, zero, yaw);
}

// An L8+ terrain LOD block (kind 0: translated to its SW corner) drawn over a cell that is detail-ready: it cannot be cut
// per cell, so it would Z-fight through the cell's terrain and buildings (parent held while its children stream in).
static u32 l8_over_detail() {
    u32 n = 0;
    for (u32 i = 0; i < g_list.count; i++) {
        const OskDrawItem &it = g_list.items[i];
        if (it.lod < 8 || !it.world || (it.world[3] == 0.f && it.world[7] == 0.f)) continue; // kind 1 sits at 0
        const int bx = (int)(it.world[3] / OSK_CELL_SIZE), by = (int)(it.world[7] / OSK_CELL_SIZE);
        if (bx + it.lod > GW || by + it.lod > GH) continue; // children past the world edge: kept whole (no hole), by design
        bool hit = false;
        for (int y = by; y < by + it.lod && !hit; y++)
            for (int x = bx; x < bx + it.lod && !hit; x++) hit = (osk_world_cell_state(x, y) & 2) != 0;
        n += hit;
    }
    return n;
}

// #200: cells with neither ground of their own nor a distant piece of land over them: one looks through the world there.
static u32 land_holes(const float pos[3]) {
    const float zero[3] = {0, 0, 0};
    std::vector<u8> seen(GW * GH);
    for (int k = 0; k < 16; k++) {
        frame(pos, zero, k * 0.3927f);
        for (u32 i = 0; i < g_list.count; i++) {
            const OskDrawItem &it = g_list.items[i];
            if (!it.lod || !it.world) continue;
            const int bx = (int)(it.world[3] / OSK_CELL_SIZE), by = (int)(it.world[7] / OSK_CELL_SIZE);
            if (!bx && !by) continue; // (objects sit at 0, and so does the block in that corner, of up to 8 cells)
            for (int y = by; y < by + it.lod && y < GH; y++)
                for (int x = bx; x < bx + it.lod && x < GW; x++) seen[(size_t)(y * GW + x)] = 1;
        }
    }
    u32 n = 0;
    for (int y = 0; y < GH; y++)
        for (int x = 0; x < GW; x++)
            if ((x >= 8 || y >= 8) && !seen[(size_t)(y * GW + x)] && !(osk_world_cell_state(x, y) & 1)) n++;
    return n;
}

// What the game hears of the cells.
static std::vector<std::pair<int, int>> g_heard;
static std::set<u32> g_in;
static int g_heard_bad;
static void heard_of(void *, int event, const OskWorldCell *c) {
    if (event == OSK_WORLD_CELL_READY) {
        g_heard.push_back({c->grid_x, c->grid_y});
        g_heard_bad += !g_in.insert(c->form_id).second;
    } else {
        g_heard_bad += !g_in.erase(c->form_id);
    }
}

static int cheb(int ax, int ay, int bx, int by) { return std::max(std::abs(ax - bx), std::abs(ay - by)); }
static int al4(int v) { return v & ~3; }

static void check_regions(int cx, int cy, const char *where) {
    int bad = 0;
    for (int y = -2; y < GH + 2; y++)
        for (int x = -2; x < GW + 2; x++) {
            u32 st = osk_world_cell_state(x, y);
            bool exists = x >= 0 && y >= 0 && x < GW && y < GH && cell_exists(x, y);
            int d = cheb(x, y, cx, cy);
            bool want_detail = exists && d <= 2;
            bool keep_detail = exists && d <= 3;
            bool in_terr = exists && x >= al4(cx - 4) && x <= al4(cx + 4) + 3 && y >= al4(cy - 4) && y <= al4(cy + 4) + 3;
            bool keep_terr = exists && x >= al4(cx - 5) && x <= al4(cx + 5) + 3 && y >= al4(cy - 5) && y <= al4(cy + 5) + 3;
            if (want_detail && !(st & 2)) bad++;
            if (!keep_detail && (st & 2)) bad++;
            if (in_terr && !(st & 1)) bad++;
            if (!keep_terr && (st & 1)) bad++;
            if (!exists && st) bad++;
        }
    if (bad) std::fprintf(stderr, "region mismatch at %s: %d cells (camera cell %d,%d)\n", where, bad, cx, cy);
    CHECK_EQ(bad, 0);
}

int main() {
    std::string pak = build_world_pak();
    CHECK(osk_pak_mount(pak.c_str()) != nullptr);
    g_list.items = g_items.data();
    g_list.capacity = (u32)g_items.size();
    OskStreamConfig sc;
    osk_stream_default_config(&sc);
    CHECK_EQ(osk_stream_init(&sc), OSK_OK);
    MockGpu gpu;
    OskResConfig rc;
    osk_res_default_config(&rc);
    rc.gpu = &gpu.api;
    rc.ext = gpu.ext();
    rc.max_resources = 4096;
    CHECK_EQ(osk_res_init(&rc), OSK_OK);
    OskWorldConfig wc;
    osk_world_default_config(&wc);
    wc.cell_heap_bytes = 4u << 20;
    CHECK_EQ(osk_world_init(&wc), OSK_OK);
    CHECK_EQ(osk_world_open(osk_synth_key(OSK_ASSET_WORLD, WORLD, 0, 0)), OSK_OK);

    // 1. initial load at cell (5,5)
    float pos[3] = {5.5f * OSK_CELL_SIZE, 5.5f * OSK_CELL_SIZE, 300.f};
    settle(pos, 0.3f);
    check_regions(5, 5, "start");
    const OskWorldStats *st = osk_world_stats();
    CHECK(st->draws > 0 && st->draws_terrain > 0);
    CHECK_EQ(st->refs_pending, 0);
    CHECK(st->refs_culled_size > 0);
    CHECK(st->lod_hidden > 0);   // level-4 blocks fully replaced by terrain are hidden
    CHECK(st->draws_lod > 0);    // distant blocks drawn
    std::printf("start: cells=%u detail=%u terrain=%u draws=%u (terrain %u, lod %u) refs vis=%u frustum=%u size=%u lod sel=%u hidden=%u\n",
                st->cells_active, st->cells_detail_ready, st->cells_terrain, st->draws, st->draws_terrain, st->draws_lod,
                st->refs_visible, st->refs_culled_frustum, st->refs_culled_size, st->lod_selected, st->lod_hidden);

    CHECK_EQ(land_holes(pos), 0u);
    {
        float by_the_sea[3] = {14.5f * OSK_CELL_SIZE, 17.5f * OSK_CELL_SIZE, 300.f};
        settle(by_the_sea, 0.f);
        CHECK_EQ(land_holes(by_the_sea), 0u);
        float by_the_city[3] = {18.5f * OSK_CELL_SIZE, 18.5f * OSK_CELL_SIZE, 300.f};
        settle(by_the_city, 0.f);
        CHECK_EQ(land_holes(by_the_city), 0u);
        settle(pos, 0.3f);
    }

    // 2. sort keys: passes, translucent back-to-front, opaque grouped by material
    {
        int translucent = 0, alpha = 0, opaque = 0, terrain = 0;
        for (u32 i = 0; i < g_list.count; i++) {
            const OskDrawItem &it = g_list.items[i];
            CHECK_EQ((u32)(it.sort_key >> OSK_SORT_PASS_SHIFT), it.pass);
            translucent += it.pass == OSK_PASS_TRANSLUCENT;
            alpha += it.pass == OSK_PASS_ALPHA_TEST;
            opaque += it.pass == OSK_PASS_OPAQUE;
            terrain += it.pass == OSK_PASS_TERRAIN;
            if (it.pass == OSK_PASS_TRANSLUCENT) CHECK((it.sort_key & ((1ull << 54) - 1) & ~0xFFFFFFull) == 0);
            if (it.pass == OSK_PASS_TERRAIN) CHECK(it.world == nullptr && it.submesh < 4);
        }
        // T-L1: LOD blocks carry a world matrix: identity rotation, translation = the .btr block's SW corner (kind 0,
        // block-local vertices) or 0 (kind 1, world-space .bto). Without it every terrain block drew at the origin.
        int lod_items = 0, lod_translated = 0;
        for (u32 i = 0; i < g_list.count; i++) {
            const OskDrawItem &it = g_list.items[i];
            if (!it.lod) continue;
            lod_items++;
            CHECK(it.world != nullptr);
            CHECK(it.world[0] == 1.f && it.world[5] == 1.f && it.world[10] == 1.f && it.world[11] == 0.f);
            const float tx = it.world[3] / OSK_CELL_SIZE, ty = it.world[7] / OSK_CELL_SIZE;
            CHECK(tx == std::floor(tx) && ty == std::floor(ty));
            CHECK(((int)tx % it.lod) == 0 && ((int)ty % it.lod) == 0);  // aligned to the block's level
            lod_translated += tx != 0.f || ty != 0.f;
        }
        CHECK(lod_items > 0 && lod_translated > 0);
        CHECK(translucent > 0 && alpha > 0 && opaque > 0 && terrain > 0);
    }

    // 3. build_draws vs brute force: every renderable ref in a detail-loaded cell whose sphere meets the
    //    frustum and passes the size threshold is drawn, and nothing else.
    {
        OskFrameView v = make_view(pos[0], pos[1], pos[2], 0.3f, -0.05f);
        g_list.count = 0;
        osk_world_build_draws(&v, &g_list);
        std::set<std::pair<int, int>> drawn;  // by translation (x,y) of the world matrix
        for (u32 i = 0; i < g_list.count; i++)
            if (g_list.items[i].world && g_list.items[i].lod == 0)
                drawn.insert({(int)std::lround(g_list.items[i].world[3] * 8), (int)std::lround(g_list.items[i].world[7] * 8)});
        float ps = 544.f / (2.f * std::tan(1.134f * 0.5f));
        int expect = 0, missing = 0, extra = 0, boundary = 0;
        std::set<std::pair<int, int>> want;
        for (const RefInfo &r : g_refs) {
            if (!r.renderable || !(osk_world_cell_state(r.cx, r.cy) & 2)) continue;
            float c[3] = {r.x, r.y, r.z};
            double m = sphere_margin(v.view_proj, c, r.r);
            double dx = r.x - pos[0], dy = r.y - pos[1], dz = r.z - pos[2];
            double dist = std::sqrt(dx * dx + dy * dy + dz * dz);
            double size_margin = r.r * ps - 1.0 * dist;
            // T-FADERANGE: Skyrim's per-object fade range (exterior, 00472d50 / 00c6b620 / 00c6ba40): far =
            // min(2048 (N - 1) - r, 10 r), near = max(500, 0.6 far) (far >= 1000 when floored); a ref first judged in
            // range is drawn up to the score-0.3 point near + 0.7 (far - near), scaled by fade_range * mult.
            double far = std::min(2048.0 * 2.0 * wc.detail_radius - r.r, 10.0 * r.r);
            double near = 0.6 * far;
            if (near < 500.0) { near = 500.0; if (far < 1000.0) far = 1000.0; }
            double inv_fov_c = 1.0 / (double)osk_world_compute_fov_lod_scale(v.proj[5]);
            double range_margin = wc.fade_range > 0.f ? wc.fade_range * wc.fade_range_mult * inv_fov_c * (near + 0.7 * (far - near)) - dist : 1e9;
            if (std::fabs(m) < 0.05 || std::fabs(size_margin) < 0.01 || std::fabs(range_margin) < 0.5) { boundary++; continue; }
            auto key = std::make_pair((int)std::lround(r.x * 8), (int)std::lround(r.y * 8));
            bool vis = m >= 0 && size_margin >= 0 && range_margin >= 0;
            if (vis) { want.insert(key); expect++; if (!drawn.count(key)) missing++; }
        }
        for (auto &k : drawn) if (!want.count(k)) extra++;
        std::printf("brute force: expected %d visible refs, missing %d, extra %d, boundary-skipped %d\n", expect, missing, extra, boundary);
        CHECK(expect > 0);
        CHECK_EQ(missing, 0);
        CHECK(extra <= boundary);
    }

    // 4. steady state: no allocations (system, cell heap, residency meta heap, GPU) while static,
    //    including camera rotation (visibility changes, residency does not)
    {
        u64 a0 = oskshim_alloc_count();
        u32 g0 = gpu.alloc_calls;
        const float zero[3] = {0, 0, 0};
        for (int i = 0; i < 240; i++) frame(pos, zero, 0.3f + i * 0.02f, false);
        CHECK_EQ(oskshim_alloc_count(), a0);
        CHECK_EQ(gpu.alloc_calls, g0);
        std::printf("steady state: 240 frames, %llu shim allocations, %u GPU allocations\n",
                    (unsigned long long)(oskshim_alloc_count() - a0), gpu.alloc_calls - g0);
    }

    // 4b. T-PVS: hidden refs are skipped in the covered sub-voxel, and only there
    {
        auto drawn = [](const float q[3]) { // refs of the two table cells drawn over a full turn, by index
            std::set<std::pair<int, int>> tr, out;
            for (int k = 0; k < 6; k++) {
                OskFrameView v = make_view(q[0], q[1], q[2], k * 1.0472f, -0.05f);
                g_list.count = 0;
                osk_world_build_draws(&v, &g_list);
                for (u32 i = 0; i < g_list.count; i++)
                    if (g_list.items[i].world && !g_list.items[i].lod)
                        tr.insert({(int)std::lround(g_list.items[i].world[3] * 8), (int)std::lround(g_list.items[i].world[7] * 8)});
            }
            for (int k = 0; k < 2; k++) {
                const OskCellHeader *ch = (const OskCellHeader *)g_pvs_cells[k].data();
                const OskCellRef *r = (const OskCellRef *)(g_pvs_cells[k].data() + ch->ref_offset);
                for (u32 i = 0; i < ch->ref_count; i++)
                    if (tr.count({(int)std::lround(r[i].world[3] * 8), (int)std::lround(r[i].world[7] * 8)})) out.insert({k, (int)i});
            }
            return out;
        };
        float q[3] = {PVS_POS[0], PVS_POS[1], PVS_POS[2]}, q2[3] = {PVS_POS[0] + 128.f, PVS_POS[1], PVS_POS[2]};
        settle(q, 0.f);
        osk_world_set_pvs(0);
        const auto all = drawn(q), all2 = drawn(q2);
        osk_world_set_pvs(1);
        const auto cut = drawn(q), cut2 = drawn(q2);
        u32 even = 0;
        for (auto &k : all) {
            const bool hid = k.first == 0 && !(k.second & 1);
            even += hid;
            CHECK_EQ(cut.count(k), hid ? 0u : 1u);
        }
        CHECK(even > 4 && cut.size() == all.size() - even);
        CHECK(cut2 == all2); // another sub-voxel: not covered
        std::printf("pvs: %zu refs drawn, %zu with the table (%u hidden)\n", all.size(), cut.size(), even);
    }

    // 5. hysteresis: jitter across the cell boundary x = 6*4096 -> no unloads
    {
        u32 unloads = osk_world_stats()->cell_unloads, loads = osk_world_stats()->cell_loads;
        float p2[3] = {6.0f * OSK_CELL_SIZE - 50.f, 5.5f * OSK_CELL_SIZE, 300.f};
        const float zero[3] = {0, 0, 0};
        settle(p2, 0.f);
        for (int i = 0; i < 64; i++) frame(p2, zero, 0.f); // ready cells unload one per update
        u32 unl_after_first = osk_world_stats()->cell_unloads, loads_first = osk_world_stats()->cell_loads;
        for (int i = 0; i < 120; i++) {
            p2[0] = 6.0f * OSK_CELL_SIZE + ((i & 1) ? 60.f : -60.f);
            frame(p2, zero, 0.f);
        }
        settle(p2, 0.f);
        CHECK_EQ(osk_world_stats()->cell_unloads, unl_after_first);
        // crossing one boundary loads a new column (5 cells) at most once
        CHECK(osk_world_stats()->cell_loads - loads_first <= 5);
        (void)unloads; (void)loads;
    }

    // 5b. terrain hysteresis: after a 3-cell step east the column the terrain square left (x 0..3) is still inside the
    //     terrain keep square (terrain_radius + hysteresis) and keeps its terrain instead of being released at once.
    {
        float a[3] = {5.5f * OSK_CELL_SIZE, 5.5f * OSK_CELL_SIZE, 300.f}, b[3] = {8.5f * OSK_CELL_SIZE, 5.5f * OSK_CELL_SIZE, 300.f};
        settle(a, 0.f);
        int had = 0, kept = 0;
        for (int y = 0; y <= 11; y++)
            for (int x = 0; x <= 3; x++) had += cell_exists(x, y) && (osk_world_cell_state(x, y) & 1);
        settle(b, 0.f);
        const float still[3] = {0, 0, 0};
        for (int i = 0; i < 64; i++) frame(b, still, 0.f); // ready cells unload one per update
        for (int y = 0; y <= 11; y++)
            for (int x = 0; x <= 3; x++) kept += cell_exists(x, y) && (osk_world_cell_state(x, y) & 1);
        check_regions(8, 5, "terrain hysteresis");
        CHECK(had > 0);
        CHECK_EQ(kept, had);
        std::printf("terrain hysteresis: %d of %d terrain cells kept behind the step\n", kept, had);
    }

    // 5c. in play (a render thread runs) what was read is taken in step by step: the game hears of one cell a frame at most,
    //     the closest first; behind a loading screen of all at once. Every cell the game heard of, and no other, goes again.
    {
        const OskWorldCell *in[64];
        for (u32 i = 0, n = osk_world_ready_cells(in, 64); i < n; i++) g_in.insert(in[i]->form_id);
        osk_world_set_cell_listener(heard_of, nullptr);
    }
    for (int hurry = 0; hurry < 2; hurry++) {
        const float still[3] = {0, 0, 0};
        float a[3] = {5.5f * OSK_CELL_SIZE, 5.5f * OSK_CELL_SIZE, 300.f}, b[3] = {14.5f * OSK_CELL_SIZE, 6.5f * OSK_CELL_SIZE, 300.f};
        settle(a, 0.f);
        for (int i = 0; i < 64; i++) frame(a, still, 0.f); // ready cells unload one per update
        g_osk_render_sync = [] {};
        osk_world_cells_hurry(hurry);
        g_heard.clear();
        int most = 0, unpacked = 0;
        for (int i = 0; i < 400; i++) {
            const size_t n0 = g_heard.size();
            osk_world_update(b, still);
            most = std::max(most, (int)(g_heard.size() - n0));
            unpacked += g_heard.size() != n0;
            for (int k = 0; k < 2000 && !osk_stream_idle(); k++) osk_stream_pump(4000), osk_res_update(), oskshim_sleep_us(100);
        }
        int order = 0;
        for (size_t i = 1; i < g_heard.size(); i++) order += cheb(g_heard[i].first, g_heard[i].second, 14, 6) < cheb(g_heard[i - 1].first, g_heard[i - 1].second, 14, 6);
        std::printf("cells taken in (%s): %zu in %d frames, at most %d a frame, %d out of order\n", hurry ? "loading" : "in play",
                    g_heard.size(), unpacked, most, order);
        CHECK_EQ(g_heard.size(), 25u);
        CHECK(hurry ? most > 1 : most == 1);
        g_osk_render_sync = nullptr;
        settle(b, 0.f);
        check_regions(14, 6, "taken in");
        // gone again before the game heard of all of them
        g_osk_render_sync = [] {};
        for (int i = 0; i < 4; i++) osk_world_update(a, still), oskshim_sleep_us(3000), osk_stream_pump(4000);
        g_osk_render_sync = nullptr;
        settle(b, 0.f);
        for (int i = 0; i < 64; i++) frame(b, still, 0.f);
        CHECK_EQ(g_heard_bad, 0);
        osk_world_cells_hurry(0);
    }
    osk_world_set_cell_listener(nullptr, nullptr);

    // 6. fly across the world (diagonal + turn), checking regions at waypoints, with prefetch
    {
        float p[3] = {6.f * OSK_CELL_SIZE, 5.5f * OSK_CELL_SIZE, 300.f};
        const float speed = 1500.f, dt = 1.f / 30.f;  // ~ fast horse
        float waypoints[][2] = {{18.5f, 16.5f}, {18.5f, 3.5f}, {3.5f, 20.5f}};
        u32 frames_total = 0, popin = 0, lod_overlap = 0;
        for (auto &wp : waypoints) {
            float tx = wp[0] * OSK_CELL_SIZE, ty = wp[1] * OSK_CELL_SIZE;
            for (;;) {
                float dx = tx - p[0], dy = ty - p[1], d = std::sqrt(dx * dx + dy * dy);
                if (d < speed * dt) break;
                float vel[3] = {dx / d * speed, dy / d * speed, 0};
                p[0] += vel[0] * dt; p[1] += vel[1] * dt;
                frame(p, vel, std::atan2(dy, dx));
                frames_total++;
                lod_overlap += l8_over_detail();
                // pop-in metric: the camera cell itself must be detail-loaded
                int cx = (int)std::floor(p[0] / OSK_CELL_SIZE), cy = (int)std::floor(p[1] / OSK_CELL_SIZE);
                if (cell_exists(cx, cy) && !(osk_world_cell_state(cx, cy) & 2)) popin++;
            }
            settle(p, 0.f);
            check_regions(g_gc[0], g_gc[1], "waypoint"); /* T-GRIDHYST: the retained centre */
        }
        const OskWorldStats *s = osk_world_stats();
        std::printf("flight: %u frames, camera-cell-not-ready frames %u, cell loads %u unloads %u, heap stalls %u, "
                    "mesh evictions %u, max stream queue %u\n",
                    frames_total, popin, s->cell_loads, s->cell_unloads, s->cell_heap_stalls,
                    s->res->type[OSK_RES_MESH].evictions, s->stream->max_queue_depth);
        CHECK(s->cell_unloads > 0);
        CHECK_EQ(gpu.errors, 0);
        std::printf("flight: %u frame-blocks of L8+ terrain LOD drawn over detail-ready cells\n", lod_overlap);
        CHECK_EQ(lod_overlap, 0u);
    }

    // 6b. teleport into distant land drawn as whole L8+ blocks: while the children stream in, a parent block must not stay
    //     drawn over cells that already show their real terrain / buildings.
    {
        const float zero[3] = {0, 0, 0};
        float a[3] = {2.5f * OSK_CELL_SIZE, 2.5f * OSK_CELL_SIZE, 300.f}, b[3] = {14.5f * OSK_CELL_SIZE, 10.5f * OSK_CELL_SIZE, 300.f};
        settle(a, 0.8f);
        u32 over = 0;
        for (int i = 0; i < 400; i++) {
            frame(b, zero, 0.8f, false);
            over += l8_over_detail();
        }
        std::printf("teleport: %u frame-blocks of L8+ terrain LOD drawn over detail-ready cells\n", over);
        CHECK_EQ(over, 0u);
    }

    // 7. interior
    {
        CHECK_EQ(osk_world_open_interior(INTERIOR_FORM), OSK_OK);
        const float zero[3] = {0, 0, 0};
        float ip[3] = {-200.f, 50.f, 50.f};
        for (int i = 0; i < 2000; i++) {
            osk_stream_pump(4000);
            osk_res_update();
            osk_world_update(ip, zero);
            OskFrameView v = make_view(ip[0], ip[1], ip[2], 0.f, 0.f);
            g_list.count = 0;
            osk_world_build_draws(&v, &g_list);
            if (osk_world_stats()->draws >= 40 && osk_stream_idle()) break;
            oskshim_sleep_us(200);
        }
        const OskWorldStats *s = osk_world_stats();
        CHECK(s->draws >= 40);
        CHECK_EQ(s->draws_terrain, 0);
        CHECK_EQ(s->draws_lod, 0);
        oskshim_log_set_level(OSKSHIM_LOG_ERROR + 1);
        CHECK_EQ(osk_world_open_interior(0xDEAD), OSK_ERR_NOT_FOUND);
        oskshim_log_set_level(OSKSHIM_LOG_INFO);
        CHECK_EQ(osk_world_open(osk_synth_key(OSK_ASSET_WORLD, WORLD, 0, 0)), OSK_OK);
        g_gc_valid = false; /* world open resets the retained centre */
        float p[3] = {12.5f * OSK_CELL_SIZE, 12.5f * OSK_CELL_SIZE, 300.f};
        settle(p, 1.f);
        check_regions(12, 12, "reopen");
    }

    // T-LODRANGE: paused simulation never expires the object gate, 1.2 simulation seconds does, immediate A/B does.
    // These old-format synthetic LOD meshes also exercise the legacy cut fallback.
    osk_world_shutdown();
    wc.lod_cell_hide = 1;
    wc.lod_object_delay = 1.2f;
    CHECK_EQ(osk_world_init(&wc), OSK_OK);
    CHECK_EQ(osk_world_open(osk_synth_key(OSK_ASSET_WORLD, WORLD, 0, 0)), OSK_OK);
    osk_world_set_frame_dt(0.f);
    settle(pos, 0.3f);
    CHECK(osk_world_stats()->lod_cells_covered > 0);
    CHECK_EQ(osk_world_stats()->lod_cut_draws, 0);
    const float stop[3] = {0, 0, 0};
    osk_world_set_frame_dt(0.1f);
    for (int i = 0; i < 11; i++) frame(pos, stop, 0.3f);
    CHECK_EQ(osk_world_stats()->lod_cut_draws, 0);
    frame(pos, stop, 0.3f);
    CHECK(osk_world_stats()->lod_cut_draws > 0);
    CHECK_EQ(osk_world_stats()->lod_hole_cells, 0);
    osk_world_shutdown();
    wc.lod_object_delay = 0.f;
    CHECK_EQ(osk_world_init(&wc), OSK_OK);
    CHECK_EQ(osk_world_open(osk_synth_key(OSK_ASSET_WORLD, WORLD, 0, 0)), OSK_OK);
    osk_world_set_frame_dt(0.f);
    settle(pos, 0.3f);
    CHECK(osk_world_stats()->lod_cut_draws > 0);

    // Stale outer-ring cells retire after 3 simulation seconds whatever cfg.update_every is (90 ticks were 6 s at 2).
    osk_world_shutdown();
    wc.update_every = 2;
    CHECK_EQ(osk_world_init(&wc), OSK_OK);
    CHECK_EQ(osk_world_open(osk_synth_key(OSK_ASSET_WORLD, WORLD, 0, 0)), OSK_OK);
    g_gc_valid = false;
    osk_world_set_frame_dt(1.f / 30.f);
    settle(pos, 0.3f);
    for (int i = 0; i < 120; i++) frame(pos, stop, 0.3f); // every drawn cell covers its LOD
    {
        const u32 cov_start = osk_world_stats()->lod_cells_covered;
        float east[3] = {6.5f * OSK_CELL_SIZE, 5.5f * OSK_CELL_SIZE, 300.f}; // the grid recentres on cell 6
        u32 cov_max = 0;
        int dropped_at = -1;
        for (int i = 1; i <= 300 && dropped_at < 0; i++) {
            frame(east, stop, 0.3f);
            const u32 c = osk_world_stats()->lod_cells_covered;
            if (c > cov_max) cov_max = c;
            else if (c < cov_max) dropped_at = i; // the column x = 3 left the drawn set
        }
        std::printf("drawn retire: covered %u, max %u after the step, the stale column retired after %d frames at "
                    "update_every 2\n", cov_start, cov_max, dropped_at);
        CHECK(cov_max > cov_start);
        CHECK(dropped_at >= 86 && dropped_at <= 100); // 3 s at 30 fps, not 6 s
    }
    osk_world_set_frame_dt(1.f / 30.f);
    wc.update_every = 1;

    // A windmill's sails cast their shadow as they turn: with what moves, by the matrix they are drawn with. The mill stays
    // with what stands still, and that list does not change while they turn (the renderer keeps its shadow map).
    {
        static u8 fmem[1 << 20];
        osk_frame_init(fmem, sizeof fmem);
        const float q[3] = {g_mill[0] - 3000.f, g_mill[1], g_mill[2] + 200.f};
        settle(q, 0.f);
        static std::vector<OskDrawItem> cast(4096);
        g_list.shadow_casters = cast.data();
        g_list.shadow_caster_capacity = (u32)cast.size();
        auto at_mill = [](const OskDrawItem &it) { return it.world && it.world[3] == g_mill[0] && it.world[7] == g_mill[1]; };
        auto casters = [&](u32 flags) {
            OskFrameView v = make_view(q[0], q[1], q[2], 0.f, -0.05f);
            v.sun_dir[0] = 0.6f, v.sun_dir[2] = 0.8f;
            g_list.shadow_caster_count = g_list.shadow_static_count = 0;
            osk_world_build_shadow_casters_ex(&v, 4000.f, &g_list, flags);
        };
        std::vector<std::pair<OskGpuMesh, u32>> still[2];
        float turned[2][12] = {};
        for (int k = 0; k < 2; k++) {
            for (int i = 0; i < 30; i++) osk_frame_next(), frame(q, stop, 0.f);
            casters(OSK_WORLD_SH_STATIC | OSK_WORLD_SH_MOVERS);
            OskGpuMesh mill = 0;
            for (u32 i = 0; i < g_list.shadow_static_count; i++) {
                still[k].push_back({cast[i].mesh, cast[i].submesh});
                if (!at_mill(cast[i])) continue;
                CHECK(!mill && cast[i].submesh == 0);
                mill = cast[i].mesh;
            }
            CHECK(mill != 0);
            CHECK_EQ(g_list.shadow_caster_count, g_list.shadow_static_count + 1);
            const OskDrawItem &sails = cast[g_list.shadow_static_count];
            CHECK(sails.mesh == mill && sails.submesh == 1 && sails.world);
            int same = 0;
            for (u32 i = 0; i < g_list.count; i++)
                same += g_list.items[i].mesh == mill && g_list.items[i].submesh == 1 &&
                        !std::memcmp(g_list.items[i].world, sails.world, sizeof turned[k]);
            CHECK_EQ(same, 1);
            std::memcpy(turned[k], sails.world, sizeof turned[k]);
        }
        CHECK(still[0] == still[1]);
        CHECK(std::memcmp(turned[0], turned[1], sizeof turned[0]) != 0);
        casters(OSK_WORLD_SH_MOVERS);
        CHECK(g_list.shadow_static_count == 0 && g_list.shadow_caster_count == 1 && cast[0].submesh == 1);
        g_list.shadow_casters = nullptr, g_list.shadow_caster_capacity = 0;
        osk_frame_shutdown();
    }

    osk_world_shutdown();
    osk_res_shutdown();
    osk_stream_shutdown();
    osk_pak_unmount_all();
    CHECK_EQ(gpu.live_count(), 0);
    CHECK_EQ(gpu.errors, 0);
    std::remove(pak.c_str());
    if (g_failures) { std::fprintf(stderr, "%d failures\n", g_failures); return 1; }
    std::printf("world_stream_test OK\n");
    return 0;
}
