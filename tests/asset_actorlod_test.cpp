// Host test (T-ACTORLOD): reduced-detail levels of skinned meshes (osk/actorlod.h).
//  1. the sidecar entry's checks: wrong key, stale mesh, truncated, malformed; a rejected entry changes nothing
//  2. what the renderers see after attaching: the LOD table, the synthetic-mesh tag, the level at a distance
//  3. the residency layer: levels arrive behind the mesh in one allocation; stale entry, missing entry, switch off and a
//     release during the read
//  4. osk-actorlod (argv[1]) on a synthetic figure: the skin sheet is simplified but keeps its border, hair keeps its
//     area, a translucent piece is untouched, a second piece of the same material is merged
#include "asset_mock_gpu.h"

#include <cmath>

#include <common/pak_writer.h>
#include <osk/actorlod.h>

#include "asset/asset_shim.h"
#include "asset/pak.h"
#include "asset/stream.h"
#include "gfx/gfx_meshlod.h"
#include "world/synth_mesh.h"

static u64 mkey(int i) { return osk_path_key(("meshes/al" + std::to_string(i) + ".nif").c_str()); }

struct Vert {
    f32 x, y, z;
    u8 bone;
};
struct Piece {
    std::vector<Vert> v;
    std::vector<u16> i;
    u8 shader = OSK_SHADER_LIT;
    u32 flags = 0;
    u64 diffuse = 0;
    int mat = -1;  // material index, -1 = its own
};

template <class T> static void put(std::vector<u8> &b, const T &x) {
    const u8 *p = (const u8 *)&x;
    b.insert(b.end(), p, p + sizeof x);
}

// A skinned OSKM payload, two bones in one palette per piece.
static std::vector<u8> make_skinned(const std::vector<Piece> &ps) {
    OskMeshHeader h{};
    h.magic = OSK_MESH_MAGIC;
    h.version = OSK_MESH_VERSION;
    h.vertex_format = OSK_VF_SKINNED;
    h.flags = OSK_MESH_F_SKINNED;
    h.vertex_stride = 32;
    h.submesh_count = h.material_count = (u16)ps.size();
    const f32 r = 100.f;
    for (int i = 0; i < 3; i++) { h.bounds_min[i] = -r; h.bounds_max[i] = r; h.pos_scale[i] = r / 32767.f; }
    h.sphere[3] = r;
    std::vector<u8> b(sizeof h);
    pad16(b);
    h.submesh_offset = (u32)b.size();
    for (const Piece &p : ps) {
        OskSubmesh sm{};
        sm.vertex_first = h.vertex_count; sm.vertex_count = (u32)p.v.size();
        sm.index_first = h.index_count; sm.index_count = (u32)p.i.size();
        sm.material = (u16)(p.mat >= 0 ? p.mat : &p - &ps[0]); sm.sphere[3] = r;
        h.vertex_count += sm.vertex_count; h.index_count += sm.index_count;
        put(b, sm);
    }
    pad16(b);
    h.material_offset = (u32)b.size();
    for (const Piece &p : ps) {
        OskMaterial m{};
        m.shader_class = p.shader; m.flags = p.flags; m.diffuse_key = p.diffuse;
        m.alpha_ref = 128; m.alpha = 1.f; m.uv_scale[0] = m.uv_scale[1] = 1.f;
        put(b, m);
    }
    pad16(b);
    h.reserved[0] = (u32)b.size();
    OskSkinHeader k{};
    b.resize(b.size() + sizeof k);
    pad16(b);
    k.magic = OSK_SKIN_MAGIC; k.version = OSK_SKIN_VERSION; k.bone_count = 2; k.submesh_count = h.submesh_count; k.max_palette = 2;
    k.bone_hash_offset = (u32)b.size();
    for (u64 x : {u64(11), u64(22)}) put(b, x);
    pad16(b);
    k.inv_bind_offset = (u32)b.size();
    for (int j = 0; j < 2; j++) {
        const f32 m[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
        put(b, m);
    }
    k.palette_offset = (u32)b.size();
    for (size_t j = 0; j < ps.size(); j++) {
        OskSkinSubmesh s{};
        s.palette_count = 2; s.body_part = 0xFFFF;
        put(b, s);
    }
    k.palette_index_offset = (u32)b.size();
    k.palette_index_count = 2;
    for (u16 x : {u16(0), u16(1)}) put(b, x);
    std::memcpy(b.data() + h.reserved[0], &k, sizeof k);
    pad16(b);
    h.vertex_offset = (u32)b.size();
    for (const Piece &p : ps)
        for (const Vert &v : p.v) {
            const s16 q[4] = {(s16)lrintf(v.x / r * 32767.f), (s16)lrintf(v.y / r * 32767.f), (s16)lrintf(v.z / r * 32767.f), 32767};
            const s8 n[4] = {0, 0, 127, 0}, t[4] = {127, 0, 0, 127};
            const u16 uv[2] = {0, 0};
            const u8 c[4] = {255, 255, 255, 255}, bi[4] = {v.bone, 0, 0, 0}, bw[4] = {255, 0, 0, 0};
            put(b, q); put(b, n); put(b, uv); put(b, c); put(b, t); put(b, bi); put(b, bw);
        }
    pad16(b);
    h.index_offset = (u32)b.size();
    for (const Piece &p : ps)
        for (u16 x : p.i) put(b, x);
    pad16(b);
    std::memcpy(b.data(), &h, sizeof h);
    return b;
}

static Piece tri_piece(u32 tris) {
    Piece p;
    for (u32 t = 0; t < tris; t++)
        for (u32 k = 0; k < 3; k++) {
            p.v.push_back({(f32)(t % 10) + (k == 1), (f32)(t / 10) + (k == 2), 0, 0});
            p.i.push_back((u16)(t * 3 + k));
        }
    return p;
}

static std::vector<u8> small_mesh(int seed) {
    Piece a = tri_piece(8), c = tri_piece(4);
    a.v[0].z = (f32)seed;
    return make_skinned({a, c});
}

// Sidecar entry of small_mesh: level 1 = 2 tris + the mesh's own 4, level 2 = 1 tri + nothing.
static std::vector<u8> small_entry(u64 key, const std::vector<u8> &mesh) {
    OskActorLodHeader a{};
    a.magic = OSK_ACTORLOD_MAGIC; a.version = OSK_ACTORLOD_VERSION; a.header_size = sizeof a;
    a.mesh_key = key; a.src_hash = osk_actorlod_fingerprint(mesh.data(), (u32)mesh.size()); a.src_size = (u32)mesh.size();
    a.index_count = 9;
    a.index_offset = OSK_ALIGN_UP(sizeof a + sizeof(OskMeshLodTable) + 4 * sizeof(OskMeshLodRange), 16u);
    OskMeshLodTable t{};
    t.magic = OSK_MESH_LOD_MAGIC; t.level_count = 2; t.submesh_count = 2; t.error[0] = 1.f; t.error[1] = 3.f;
    const OskMeshLodRange r[4] = {{0, 6}, {OSK_ACTORLOD_BASE | 24u, 12}, {6, 3}, {0, 0}};
    std::vector<u8> b;
    put(b, a); put(b, t); put(b, r);
    b.resize(a.index_offset);
    for (u16 x : {0, 1, 2, 3, 4, 5, 6, 7, 8}) put(b, x);
    return b;
}

static void test_checks() {
    const std::vector<u8> mesh = small_mesh(1), entry = small_entry(mkey(1), mesh);
    auto why = [&](const std::vector<u8> &e, u64 key, const std::vector<u8> &m) -> std::string {
        std::vector<u8> x = m;
        u32 off;
        x.resize(osk_actorlod_alloc_size((u32)m.size(), (u32)e.size(), &off));
        std::memcpy(x.data() + off, e.data(), e.size());
        const std::vector<u8> before = x;
        const char *w = osk_actorlod_attach(x.data(), (u32)m.size(), off, (u32)e.size(), key);
        if (w) CHECK(x == before); // a rejected entry changes nothing
        return w ? w : "";
    };
    CHECK(osk_actorlod_fingerprint(mesh.data(), (u32)mesh.size()) != 0);
    CHECK(osk_actorlod_fingerprint(mesh.data(), 64) == 0);
    CHECK(osk_actorlod_fingerprint(make_mesh({}).data(), (u32)make_mesh({}).size()) == 0); // static mesh
    CHECK(why(entry, mkey(1), mesh) == "");
    CHECK(why(entry, mkey(2), mesh) == "another mesh's entry");
    CHECK(why(entry, mkey(1), small_mesh(2)) == "stale (the mesh changed)"); // one vertex moved, same size
    {
        Piece a = tri_piece(8), c = tri_piece(5);
        CHECK(why(entry, mkey(1), make_skinned({a, c})) == "stale (the mesh changed)");
    }
    for (u32 n : {0u, 8u, 40u, 71u}) CHECK(why({entry.begin(), entry.begin() + n}, mkey(1), mesh) == "truncated");
    CHECK(why({entry.begin(), entry.end() - 2}, mkey(1), mesh) == "truncated"); // one index short
    auto edit = [&](auto f) {
        std::vector<u8> e = entry;
        OskActorLodHeader *a = (OskActorLodHeader *)e.data();
        OskMeshLodTable *t = (OskMeshLodTable *)(a + 1);
        f(a, t, (OskMeshLodRange *)(t + 1));
        return why(e, mkey(1), mesh);
    };
    CHECK(edit([](auto *a, auto *, auto *) { a->magic ^= 1; }) == "bad header");
    CHECK(edit([](auto *a, auto *, auto *) { a->version++; }) == "bad header");
    CHECK(edit([](auto *, auto *t, auto *) { t->magic = 0; }) == "bad header");
    CHECK(edit([](auto *a, auto *, auto *) { a->src_hash ^= 1; }) == "stale (the mesh changed)");
    CHECK(edit([](auto *, auto *t, auto *) { t->submesh_count = 3; }) == "bad table");
    CHECK(edit([](auto *, auto *t, auto *) { t->level_count = 0; }) == "bad table");
    CHECK(edit([](auto *, auto *, auto *r) { r[0].index_count = 12; }) == "bad index range");
    CHECK(edit([](auto *, auto *, auto *r) { r[0].index_count = 4; }) == "bad index range");
    CHECK(edit([](auto *, auto *, auto *r) { r[1].index_first += 3; }) == "bad index range"); // past the mesh's own indices
    CHECK(edit([](auto *, auto *t, auto *) { t->error[1] = 0.5f; }) == "bad errors");
    CHECK(edit([](auto *a, auto *, auto *) { a->index_offset = 0x7FFFFFF0u; }) == "truncated");
}

static void test_selection() {
    const std::vector<u8> mesh = small_mesh(1), entry = small_entry(mkey(1), mesh);
    std::vector<u8> x = mesh;
    u32 off;
    const u32 total = osk_actorlod_alloc_size((u32)mesh.size(), (u32)entry.size(), &off);
    x.resize(total);
    std::memcpy(x.data() + off, entry.data(), entry.size());
    OskMeshHeader *h = (OskMeshHeader *)x.data();
    CHECK(osk_meshlod_table(h, total) == nullptr); // not attached: no levels, whatever lies behind the mesh
    CHECK(osk_actorlod_attach(x.data(), (u32)mesh.size(), off, (u32)entry.size(), mkey(1)) == nullptr);
    CHECK_EQ(osk_synth_kind(h), 0u); // reserved[1] must not be taken for a synthetic mesh's tag
    const OskMeshLodTable *t = osk_meshlod_table(h, total);
    CHECK(t != nullptr);
    if (!t) return;
    CHECK(osk_meshlod_table(h, (u32)mesh.size()) == nullptr); // the table must be inside the payload
    const OskMeshLodRange *r = osk_meshlod_ranges(t);
    const u16 *ib = (const u16 *)(x.data() + h->index_offset);
    for (u32 i = 0; i < 4; i++) CHECK((u64)h->index_offset + ((u64)r[i].index_first + r[i].index_count) * 2 <= total);
    for (u32 i = 0; i < 6; i++) CHECK_EQ(ib[r[0].index_first + i], i);      // the entry's own indices
    CHECK_EQ(r[1].index_first, 24u);                                        // the mesh's
    CHECK_EQ(ib[r[2].index_first], 6u);
    CHECK_EQ(r[3].index_count, 0u);                                         // hidden piece
    // the level: error * k < px * (1 - hysteresis), k = proj / (distance to the bounding sphere, r = 100)
    const f32 proj = 600.f, W[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    auto level = [&](f32 dist, f32 px) {
        const f32 cam[3] = {0, -dist, 0};
        return osk_meshlod_select(t->error, t->level_count, osk_meshlod_k(W, h->sphere, cam, proj), px, ~0u);
    };
    CHECK_EQ(level(50.f, 1.f), 0u);    // inside the sphere
    CHECK_EQ(level(890.f, 1.f), 0u);   // 1 unit at 790 = 0.76 px
    CHECK_EQ(level(910.f, 1.f), 1u);   // 0.74 px
    CHECK_EQ(level(2490.f, 1.f), 1u);
    CHECK_EQ(level(2510.f, 1.f), 2u);  // 3 units below 0.75 px
    CHECK_EQ(level(510.f, 2.f), 1u);   // twice the threshold, half the distance
    CHECK_EQ(level(1e6f, 0.f), 0u);    // off
}

// People: nothing that could be told from full detail close up, nothing that shows in the folds at 110 px and more.
static void test_person() {
    const f32 suit[2] = {0.8f, 2.5f}, hands[2] = {0.2f, 0.8f};
    auto level = [](const f32 *e, f32 k, int face) { return osk_meshlod_person(e, 2, k, 2.f, face); };
    CHECK_EQ(level(suit, 4.2f, 0), 0u);   // 130 units from the camera: across the cart
    CHECK_EQ(level(hands, 4.2f, 0), 1u);  // 0.84 px off
    CHECK_EQ(level(hands, 5.1f, 0), 0u);  // 1.02 px
    CHECK_EQ(level(suit, 1.5f, 0), 1u);   // 192 px tall
    CHECK_EQ(level(hands, 1.5f, 0), 2u);  // as coarse as the suit, not finer
    CHECK_EQ(level(suit, 0.9f, 0), 1u);
    CHECK_EQ(level(suit, 0.5f, 0), 2u);   // 64 px
    CHECK_EQ(level(suit, 0.5f, 1), 0u);   // a face
    CHECK_EQ(level(suit, 0.3f, 1), 2u);
    CHECK_EQ(osk_meshlod_person(suit, 0, 0.1f, 2.f, 0), 0u);
}

static int wait_resident(std::initializer_list<OskResMesh> ms) {
    for (int i = 0; i < 4000; i++) {
        osk_stream_pump(1000);
        osk_res_update();
        int all = 1;
        for (OskResMesh m : ms) all &= osk_res_state(m) == OSK_RES_RESIDENT;
        if (all) return 1;
        oskshim_sleep_us(50);
    }
    return 0;
}

static void test_residency() {
    const std::string mesh_path = test_tmp_path("al_mesh.osk"), side_path = test_tmp_path("al_side.osk");
    enum { GOOD, STALE, NONE_, CUT, LATE, N };
    std::vector<u8> m[N];
    {
        osk::PakWriter w;
        w.open(mesh_path);
        for (int i = 0; i < N; i++) {
            m[i] = small_mesh(i);
            w.add(mkey(i), OSK_ASSET_MESH, m[i].data(), m[i].size());
        }
        CHECK(w.finish());
        osk::PakWriter s;
        s.open(side_path);
        for (int i : {(int)GOOD, (int)STALE, (int)CUT, (int)LATE}) {
            std::vector<u8> e = small_entry(mkey(i), i == STALE ? small_mesh(9) : m[i]);
            if (i == CUT) e.resize(e.size() - 8);
            s.add(osk_actorlod_key(mkey(i)), OSK_ASSET_ACTORLOD, e.data(), e.size());
        }
        CHECK(s.finish());
    }
    CHECK(osk_pak_mount(mesh_path.c_str()) != nullptr);
    OskPak *side = osk_pak_mount(side_path.c_str());
    CHECK(side != nullptr);
    OskStreamConfig sc;
    osk_stream_default_config(&sc);
    CHECK_EQ(osk_stream_init(&sc), OSK_OK);
    {
        MockGpu g;
        OskResConfig c;
        osk_res_default_config(&c);
        c.gpu = &g.api;
        c.ext = g.ext();
        c.max_resources = 64;
        CHECK_EQ(osk_res_init(&c), OSK_OK);
        auto table = [&](OskResMesh h) -> const OskMeshLodTable * {
            const MockAlloc &a = g.live[OSK_RES_MESH][osk_res_mesh_gpu(h)];
            return osk_meshlod_table((const OskMeshHeader *)a.mem, a.size);
        };
        // off (the default): the meshes' own sizes, no levels
        OskResMesh off = osk_res_mesh_acquire(mkey(GOOD), 10);
        CHECK(wait_resident({off}));
        CHECK_EQ(g.live[OSK_RES_MESH][osk_res_mesh_gpu(off)].size, (u32)m[GOOD].size());
        CHECK(table(off) == nullptr);
        osk_res_release(off);
        CHECK_EQ(osk_res_drop_cached(), 1u);

        osk_res_set_actor_lod_pak(side);
        OskResMesh h[4];
        for (int i = 0; i < 4; i++) h[i] = osk_res_mesh_acquire(mkey(i), 10);
        CHECK(wait_resident({h[0], h[1], h[2], h[3]}));
        const OskMeshLodTable *t = table(h[GOOD]);
        CHECK(t != nullptr && t->level_count == 2);
        for (int i : {(int)STALE, (int)NONE_, (int)CUT}) CHECK(table(h[i]) == nullptr); // full detail
        for (int i = 0; i < 4; i++) { // the mesh itself is intact
            const u8 *p = g.live[OSK_RES_MESH][osk_res_mesh_gpu(h[i])].mem;
            CHECK(std::memcmp(p + sizeof(OskMeshHeader), m[i].data() + sizeof(OskMeshHeader), m[i].size() - sizeof(OskMeshHeader)) == 0);
        }
        CHECK_EQ(g.live[OSK_RES_MESH][osk_res_mesh_gpu(h[NONE_])].size, (u32)m[NONE_].size());
        CHECK_EQ(osk_res_stats()->actor_lod_meshes, 1u);
        CHECK_EQ(osk_res_stats()->actor_lod_rejected, 2u);
        CHECK_EQ(osk_res_stats()->type[OSK_RES_MESH].in_flight_bytes, 0u);
        // released at every point of the two reads
        for (int tries = 0; tries < 200; tries++) {
            OskResMesh l = osk_res_mesh_acquire(mkey(LATE), 10);
            osk_res_update();
            for (int k = 0; k < tries % 10; k++) {
                osk_stream_pump(1000);
                oskshim_sleep_us(10);
            }
            osk_res_release(l);
            osk_res_drop_cached();
        }
        OskResMesh l = osk_res_mesh_acquire(mkey(LATE), 10);
        CHECK(wait_resident({l}));
        CHECK(table(l) != nullptr);
        osk_res_release(l);
        for (int i = 0; i < 4; i++) osk_res_release(h[i]);
        osk_res_drop_cached();
        CHECK_EQ(osk_res_stats()->type[OSK_RES_MESH].resident_bytes, 0u);
        CHECK_EQ(osk_res_stats()->type[OSK_RES_MESH].in_flight_bytes, 0u);
        osk_res_mesh_acquire(mkey(LATE), 10); // shutdown with a read in flight
        osk_res_update();
        osk_res_shutdown();
        CHECK_EQ(g.live_count(), (size_t)0);
        CHECK_EQ(g.errors, 0u);
    }
    osk_stream_shutdown();
    osk_pak_unmount_all();
    for (auto &p : {mesh_path, side_path}) std::remove(p.c_str());
}

// n x n quads, z = a gentle bump; bone 1 in the right half.
static Piece sheet(int n, f32 x0, f32 size) {
    Piece p;
    for (int y = 0; y <= n; y++)
        for (int x = 0; x <= n; x++) {
            const f32 u = (f32)x / n, v = (f32)y / n;
            p.v.push_back({x0 + u * size, v * size, 2.f * sinf(u * 3.14159f) * sinf(v * 3.14159f), (u8)(x > n / 2)});
        }
    for (int y = 0; y < n; y++)
        for (int x = 0; x < n; x++) {
            const u16 a = (u16)(y * (n + 1) + x), b = (u16)(a + 1), c = (u16)(a + n + 1), d = (u16)(c + 1);
            for (u16 i : {a, b, c, b, d, c}) p.i.push_back(i);
        }
    return p;
}

// Wavy cards of 2 x 12 vertices (each side of a card is its own piece of mesh, as in Skyrim's hair).
static Piece hair(int cards) {
    Piece p;
    for (int c = 0; c < cards; c++) {
        const u16 base = (u16)p.v.size();
        for (int y = 0; y < 12; y++)
            for (int x = 0; x < 2; x++)
                p.v.push_back({-60.f + (f32)c * 1.5f + (f32)x * 1.2f, (f32)y * 1.5f, 40.f + 0.8f * sinf((f32)(y + c)), 0});
        for (int y = 0; y < 11; y++) {
            const u16 a = (u16)(base + y * 2);
            for (int i : {0, 1, 2, 1, 3, 2}) p.i.push_back((u16)(a + i));
        }
    }
    return p;
}

static f32 area(const Piece &p, const std::vector<u16> &idx) {
    f32 s = 0;
    for (size_t i = 0; i + 2 < idx.size(); i += 3) {
        const Vert &a = p.v[idx[i]], &b = p.v[idx[i + 1]], &c = p.v[idx[i + 2]];
        const f32 u[3] = {b.x - a.x, b.y - a.y, b.z - a.z}, v[3] = {c.x - a.x, c.y - a.y, c.z - a.z};
        const f32 x = u[1] * v[2] - u[2] * v[1], y = u[2] * v[0] - u[0] * v[2], z = u[0] * v[1] - u[1] * v[0];
        s += 0.5f * sqrtf(x * x + y * y + z * z);
    }
    return s;
}

static void test_tool(const char *tool) {
    const std::string in = test_tmp_path("al_tool_in.osk"), out = test_tmp_path("al_tool_out.osk");
    Piece skin = sheet(16, -20.f, 40.f), hr = hair(40), brow = sheet(4, 60.f, 4.f), skin2 = sheet(8, 30.f, 20.f);
    hr.shader = OSK_SHADER_HAIR;
    hr.flags = OSK_MAT_ALPHA_TEST | OSK_MAT_TWO_SIDED;
    hr.diffuse = 2;
    brow.flags = OSK_MAT_ALPHA_BLEND;
    brow.diffuse = 3;
    skin.diffuse = 1;
    skin2.mat = 0; // the same material, separate draws
    const std::vector<u8> mesh = make_skinned({skin, hr, brow, skin2});
    {
        osk::PakWriter w;
        w.open(in);
        w.add(mkey(0), OSK_ASSET_MESH, mesh.data(), mesh.size());
        CHECK(w.finish());
    }
    CHECK_EQ(test_run({tool, "--out", out, in}, true), 0);
    OskPak *pak = osk_pak_mount(out.c_str());
    const OskPakEntry *e = pak ? osk_pak_find(pak, osk_actorlod_key(mkey(0))) : nullptr;
    CHECK(e != nullptr);
    if (!e) return;
    CHECK_EQ(e->type, (u16)OSK_ASSET_ACTORLOD);
    std::vector<u8> x = mesh;
    u32 off;
    const u32 total = osk_actorlod_alloc_size((u32)mesh.size(), e->size, &off);
    x.resize(total);
    CHECK_EQ(osk_pak_read_sync(pak, e, 0, x.data() + off, e->size), (s64)e->size);
    const char *why = osk_actorlod_attach(x.data(), (u32)mesh.size(), off, e->size, mkey(0));
    CHECK(why == nullptr);
    if (why) return;
    const OskMeshHeader *h = (const OskMeshHeader *)x.data();
    const OskMeshLodTable *t = osk_meshlod_table(h, total);
    CHECK(t != nullptr);
    if (!t) return;
    const u16 *ib = (const u16 *)(x.data() + h->index_offset);
    const u32 n_skin = (u32)skin.v.size(), n_before_skin2 = n_skin + (u32)hr.v.size() + (u32)brow.v.size();
    for (u32 l = 0; l < t->level_count; l++) {
        const OskMeshLodRange *r = osk_meshlod_ranges(t) + l * 4;
        auto idx = [&](u32 s) { return std::vector<u16>(ib + r[s].index_first, ib + r[s].index_first + r[s].index_count); };
        const std::vector<u16> body = idx(0), hi = idx(1), br = idx(2);
        CHECK(body.size() < skin.i.size() / 2);                 // simplified
        CHECK_EQ(r[3].index_count, 0u);                         // drawn with piece 0 ...
        std::set<u16> used(body.begin(), body.end());
        CHECK(*used.rbegin() >= n_before_skin2 && *used.rbegin() < h->vertex_count); // ... whose range reaches its vertices
        for (int i = 0; i <= 16; i++) // the border of the sheet: all still there (no crack to a neighbouring mesh)
            for (u16 v : {(u16)i, (u16)(16 * 17 + i), (u16)(i * 17), (u16)(i * 17 + 16)}) CHECK(used.count(v));
        CHECK(br == brow.i);                                    // translucent: untouched
        for (u16 v : hi) CHECK(v < hr.v.size());
        CHECK(area(hr, hi) >= 0.79f * area(hr, hr.i));          // never bald
        std::set<u16> cards;
        for (u16 v : hi) cards.insert((u16)(v / 24));
        CHECK(cards.size() >= 36);
        CHECK(t->error[l] > 0.f);
    }
    osk_pak_unmount_all();
    std::remove(in.c_str());
    std::remove(out.c_str());
}

// A dense piece that gets coarse at once has a level for close up before that one; an ordinary one does not.
static void test_dense(const char *tool) {
    const std::string in = test_tmp_path("al_dense_in.osk"), out = test_tmp_path("al_dense_out.osk");
    const std::vector<u8> dense = make_skinned({sheet(32, -20.f, 40.f)}), plain = make_skinned({sheet(12, -20.f, 40.f)});
    {
        osk::PakWriter w;
        w.open(in);
        w.add(mkey(0), OSK_ASSET_MESH, dense.data(), dense.size());
        w.add(mkey(1), OSK_ASSET_MESH, plain.data(), plain.size());
        CHECK(w.finish());
    }
    CHECK_EQ(test_run({tool, "--out", out, in}, true), 0);
    OskPak *pak = osk_pak_mount(out.c_str());
    for (u32 m = 0; m < 2; m++) {
        const OskPakEntry *e = pak ? osk_pak_find(pak, osk_actorlod_key(mkey(m))) : nullptr;
        CHECK(e != nullptr);
        if (!e) continue;
        std::vector<u8> x(e->size);
        CHECK_EQ(osk_pak_read_sync(pak, e, 0, x.data(), e->size), (s64)e->size);
        const OskMeshLodTable *t = (const OskMeshLodTable *)(x.data() + sizeof(OskActorLodHeader));
        const OskMeshLodRange *r = (const OskMeshLodRange *)(t + 1);
        CHECK_EQ(t->level_count, (u16)(m ? 1 : 2));
        if (m || t->level_count != 2) continue;
        CHECK(t->error[0] > 0.f && t->error[0] <= 0.201f && t->error[1] > 0.3f);
        CHECK(r[0].index_count > r[1].index_count && r[0].index_count <= 32u * 32u * 6u * 7u / 10u);
    }
    osk_pak_unmount_all();
    std::remove(in.c_str());
    std::remove(out.c_str());
}

int main(int argc, char **argv) {
    test_checks();
    test_selection();
    test_residency();
    test_person();
    if (argc > 1) test_tool(argv[1]), test_dense(argv[1]);
    if (g_failures) { std::fprintf(stderr, "%d failures\n", g_failures); return 1; }
    std::printf("asset_actorlod_test OK\n");
    return 0;
}
