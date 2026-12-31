// Rooms of an interior that are one room cut in pieces (XLRM): a doorway names one of the pieces, and is looked through from all.
// Dragonsreach's upper floor: whoever stood before the left doorway saw the sky where the hall's roof is, because both doorways
// name the right half (reported as a blue square).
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
#include <osk/cell_ext.h>

static const u32 FORM = 0x165A3, HALL = 0x100, RIGHT = 0x200, LEFT = 0x300, FAR_L = 0x400, NEAR = 0x700, SIDE = 0x800, MID = 0x900;
static const u64 PILLAR = osk_path_key("meshes/pillar.nif"), TEX = osk_path_key("textures/pillar.dds");
static OskDrawItem g_items[256];
static OskDrawList g_list;

static OskCellPrim box(u32 ref, u8 kind, float x, float y, float z, float hx, float hy, float hz, u32 a, u32 b) {
    OskCellPrim p{};
    p.ref_form_id = ref, p.kind = kind, p.prim_type = 1, p.link_a = a, p.link_b = b;
    p.extents[0] = hx, p.extents[1] = hy, p.extents[2] = hz;
    p.world[0] = p.world[5] = p.world[10] = 1.f;
    p.world[3] = x, p.world[7] = y, p.world[11] = z;
    return p;
}

// The gallery (y > 0) in three pieces side by side, the hall before it (y < 0).
static std::string build() {
    std::string path = test_tmp_path("rooms.osk");
    osk::PakWriter w;
    w.open(path);
    auto t = make_texture(16, 16);
    w.add(TEX, OSK_ASSET_TEXTURE, t.data(), t.size());
    std::vector<TestMaterial> mats(1);
    mats[0].diffuse = TEX;
    auto m = make_mesh(mats, 0);
    w.add(PILLAR, OSK_ASSET_MESH, m.data(), m.size());
    std::vector<TestRef> refs = {{PILLAR, -900.f, -800.f, 0.f, 40.f}, {PILLAR, 700.f, -800.f, 0.f, 40.f}, // both in the hall
                                 {PILLAR, -900.f, 4000.f, 0.f, 40.f}}; // in the side of the cave
    auto c = make_cell(0, 0, 0, refs, 0, OSK_CELLF_INTERIOR, FORM);
    const u64 ck = osk_synth_key(OSK_ASSET_CELL, 0, FORM, 0);
    w.add(ck, OSK_ASSET_CELL, c.data(), c.size());
    const u32 links[] = {LEFT, RIGHT, FAR_L, LEFT, MID, MID, NEAR, SIDE};
    std::vector<OskCellPrim> p = {
        box(HALL, OSK_PRIM_ROOM, 0, -1000, 0, 2000, 1000, 600, 0, 0),
        box(RIGHT, OSK_PRIM_ROOM, 1000, 1000, 0, 500, 1000, 600, 0, 1),
        box(LEFT, OSK_PRIM_ROOM, 0, 1000, 0, 500, 1000, 600, 1, 2),
        box(FAR_L, OSK_PRIM_ROOM, -1000, 1000, 0, 500, 1000, 600, 3, 1),
        box(0x600, OSK_PRIM_PORTAL, -1000, 0, 0, 90, 1, 90, RIGHT, HALL), // stands in the far left piece
        // a cave in three pieces side by side, of which two are linked only with the third, behind them (Glenmoril Coven)
        box(NEAR, OSK_PRIM_ROOM, 0, 4000, 0, 480, 900, 600, 4, 1),
        box(SIDE, OSK_PRIM_ROOM, -1000, 4000, 0, 480, 900, 600, 5, 1),
        box(MID, OSK_PRIM_ROOM, 0, 6000, 0, 1500, 1000, 600, 6, 2),
    };
    OskCellExtHeader h{};
    h.magic = OSK_CELLX_MAGIC, h.version = OSK_CELLX_VERSION, h.cell_key = ck, h.cell_form_id = FORM;
    h.prim_count = (u32)p.size(), h.prim_offset = sizeof h;
    h.list_count = 8, h.list_offset = (u32)(sizeof h + p.size() * sizeof p[0]);
    std::vector<u8> x((u8 *)&h, (u8 *)(&h + 1));
    x.insert(x.end(), (u8 *)p.data(), (u8 *)(p.data() + p.size()));
    x.insert(x.end(), (const u8 *)links, (const u8 *)(links + 8));
    w.add(osk_synth_key(OSK_ASSET_RECORDS, OSK_CELLX_KIND, (u32)ck, (u32)(ck >> 32)), OSK_ASSET_RECORDS, x.data(), x.size());
    w.finish();
    return path;
}

struct Seen { u32 drawn, hidden; };
static Seen look(float x, float y, float yaw) {
    const float at[3] = {x, y, 0.f}, still[3] = {0, 0, 0};
    for (int i = 0; i < 400; i++) {
        osk_stream_pump(4000);
        osk_res_update();
        osk_world_update(at, still);
        OskFrameView v = make_view(x, y, 0.f, yaw, 0.f);
        g_list.count = 0;
        osk_world_build_draws(&v, &g_list);
        if (i > 20 && osk_stream_idle() && !osk_world_stats()->refs_pending) break;
        oskshim_sleep_us(200);
    }
    return {g_list.count, osk_world_stats()->refs_culled_room};
}

int main() {
    const std::string pak = build();
    CHECK(osk_pak_mount(pak.c_str()) != nullptr);
    g_list.items = g_items;
    g_list.capacity = 256;
    OskStreamConfig sc;
    osk_stream_default_config(&sc);
    CHECK_EQ(osk_stream_init(&sc), OSK_OK);
    MockGpu gpu;
    OskResConfig rc;
    osk_res_default_config(&rc);
    rc.gpu = &gpu.api;
    rc.ext = gpu.ext();
    CHECK_EQ(osk_res_init(&rc), OSK_OK);
    OskWorldConfig wc;
    osk_world_default_config(&wc);
    wc.cell_heap_bytes = 4u << 20;
    CHECK_EQ(osk_world_init(&wc), OSK_OK);
    CHECK_EQ(osk_world_open_interior(FORM), OSK_OK);

    const float south = -1.5707963f;
    Seen s = look(-1000.f, 300.f, south); // before the doorway, in a piece it does not name
    CHECK(s.drawn > 0 && s.hidden == 0);
    s = look(1000.f, 300.f, south); // in the piece it names, far off to the side: the hall is behind the wall
    CHECK(s.drawn == 0 && s.hidden > 0);
    s = look(-900.f, -300.f, south); // in the hall itself
    CHECK(s.drawn > 0 && s.hidden == 0);

    s = look(300.f, 4000.f, 3.1415927f); // in the cave, looking across to its other side
    CHECK(s.drawn > 0);

    osk_world_shutdown();
    osk_res_shutdown();
    osk_stream_shutdown();
    osk_pak_unmount_all();
    std::remove(pak.c_str());
    if (g_failures) { std::fprintf(stderr, "%d failures\n", g_failures); return 1; }
    std::printf("world_rooms_test OK\n");
    return 0;
}
