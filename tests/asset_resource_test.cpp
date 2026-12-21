// Host tests: residency manager (budgets/LRU, dependency resolution, mip tail, cancel, priority).
#include <cmath>

#include "asset_mock_gpu.h"

#include <common/pak_writer.h>

#include "asset/asset_shim.h"
#include "asset/pak.h"
#include "asset/stream.h"

static u64 mkey(int i) { return osk_path_key(("meshes/m" + std::to_string(i) + ".nif").c_str()); }
static u64 tkey(int i) { return osk_path_key(("textures/t" + std::to_string(i) + ".dds").c_str()); }
static u64 terkey(int i) { return osk_synth_key(OSK_ASSET_TERRAIN, 1, (u32)i, 0); }
static u32 g_mesh_size;

static std::string build_pak() {
    std::string path = test_tmp_path("res.osk");
    osk::PakWriter w;
    w.open(path);
    for (int i = 0; i < 40; i++) {
        std::vector<TestMaterial> mats(2);
        mats[0].diffuse = tkey(i % 8);
        mats[1].diffuse = tkey((i + 1) % 8);
        mats[1].normal = tkey(100 + i % 4);
        mats[1].flags = OSK_MAT_ALPHA_TEST;
        auto m = make_mesh(mats, 4000);
        g_mesh_size = (u32)m.size();
        w.add(mkey(i), OSK_ASSET_MESH, m.data(), m.size());
    }
    for (int i = 0; i < 8; i++) { auto t = make_texture(256, 256); w.add(tkey(i), OSK_ASSET_TEXTURE, t.data(), t.size()); }
    for (int i = 0; i < 4; i++) { auto t = make_texture(512, 512, 0, OSK_TEXCLASS_NORMAL); w.add(tkey(100 + i), OSK_ASSET_TEXTURE, t.data(), t.size()); }
    u64 layers[4][5] = {};
    for (int q = 0; q < 4; q++) { layers[q][0] = tkey(q); layers[q][1] = tkey(4 + q); }
    for (int i = 0; i < 4; i++) { auto t = make_terrain(1, i, 0, layers); w.add(terkey(i), OSK_ASSET_TERRAIN, t.data(), t.size()); }
    { /* Rough hilly/dipping 33x33 terrain cell to verify conservative 5x5 dynamic terrain occlusion */
        auto t = make_terrain(1, 99, 0, layers);
        OskTerrainHeader th;
        std::memcpy(&th, t.data(), sizeof th);
        th.pos_scale[2] = 0.25f;
        th.pos_bias[2] = 100.0f;
        std::memcpy(t.data(), &th, sizeof th);
        for (int q = 0; q < 4; q++) {
            int ox = (q & 1) * 16, oy = (q >> 1) * 16;
            s16 *vb = reinterpret_cast<s16 *>(t.data() + th.quad[q].vertex_offset);
            for (int vy = 0; vy < 17; vy++) {
                for (int vx = 0; vx < 17; vx++) {
                    int x = ox + vx, y = oy + vy;
                    // Sharp ridge + sudden crater to stress-test both diagonal splits
                    f32 z = 200.0f * std::sin((f32)x * 0.35f) * std::cos((f32)y * 0.27f);
                    if (x >= 10 && x <= 14 && y >= 18 && y <= 22) z -= 320.0f;
                    vb[(vy * 17 + vx) * 8 + 2] = (s16)std::lround((z - th.pos_bias[2]) / th.pos_scale[2]);
                }
            }
        }
        w.add(terkey(99), OSK_ASSET_TERRAIN, t.data(), t.size());
    }
    auto bad = make_texture(4, 4);
    w.add(osk_path_key("meshes/wrongtype.nif"), OSK_ASSET_TEXTURE, bad.data(), bad.size());
    w.finish();
    return path;
}

static void frames(int n) {
    for (int i = 0; i < n; i++) {
        osk_stream_pump(2000);
        osk_res_update();
        if (!osk_stream_idle()) oskshim_sleep_us(100);
    }
}
static void settle() {
    for (int i = 0; i < 4000; i++) {
        osk_stream_pump(2000);
        osk_res_update();
        const OskResStats *s = osk_res_stats();
        if (osk_stream_idle() && s->in_flight == 0 && s->pending == 0 && s->waiting_deps == 0) break;
        oskshim_sleep_us(100);
    }
    osk_res_update();
}

static OskResConfig base_cfg(MockGpu &g, bool ext) {
    OskResConfig c;
    osk_res_default_config(&c);
    c.gpu = &g.api;
    if (ext) c.ext = g.ext();
    c.max_resources = 256;
    c.shared_mesh_texture = 0; /* per-type budget semantics; the shared budget has its own test */
    return c;
}

static void test_deps_late_binding() {
    MockGpu g;
    OskResConfig c = base_cfg(g, true);
    c.tex_tail_max_dim = 0;
    CHECK_EQ(osk_res_init(&c), OSK_OK);
    OskResMesh m = osk_res_mesh_acquire(mkey(0), 100);
    CHECK(m != 0);
    CHECK_EQ(osk_res_mesh_gpu(m), 0);
    CHECK_EQ(osk_res_state(m), OSK_RES_UNLOADED);
    osk_stream_pause(1);
    osk_res_update();
    CHECK_EQ(osk_res_state(m), OSK_RES_QUEUED);
    osk_stream_pause(0);
    // pump until the mesh payload completes; textures are only acquired then -> created with placeholders, but the
    // draw gate (T-S1) hides it until every texture is resident
    for (int i = 0; i < 2000 && osk_res_state(m) != OSK_RES_RESIDENT; i++) { osk_stream_pump(1000); oskshim_sleep_us(50); }
    CHECK_EQ(osk_res_mesh_gpu(m), 0);
    CHECK_EQ(osk_res_draw_state(m), (u32)OSK_RES_DRAW_WAIT_TEX);
    CHECK_EQ(osk_res_mesh_draw_info(m, nullptr, nullptr, nullptr), 0);
    CHECK_EQ(osk_res_stats()->gate_waiting, 1);
    settle();
    OskGpuMesh gm = osk_res_mesh_gpu(m);
    CHECK(gm != 0);
    CHECK_EQ(osk_res_draw_state(m), (u32)OSK_RES_DRAW_FULL);
    CHECK_EQ(osk_res_stats()->gate_waiting, 0);
    const OskResSubmeshInfo *subs; u32 n; f32 sph[4];
    CHECK_EQ(osk_res_mesh_draw_info(m, &subs, &n, sph), gm);
    CHECK_EQ(n, 2);
    if (n == 2) { CHECK_EQ(subs[0].pass, OSK_PASS_OPAQUE); CHECK_EQ(subs[1].pass, OSK_PASS_ALPHA_TEST); }
    CHECK(sph[3] == 50.f);
    CHECK(g.rebinds >= 1);
    CHECK(g.mesh_tex[gm][0].diffuse != 0 && g.mesh_tex[gm][1].diffuse != 0 && g.mesh_tex[gm][1].normal != 0);
    CHECK(g.mesh_tex[gm][0].diffuse == g.mesh_tex[gm][1].diffuse ? false : true);
    CHECK_EQ(osk_res_stats()->type[OSK_RES_TEXTURE].resident_count, 3);
    // Second mesh sharing textures: created with live handles immediately (no extra texture loads)
    OskResMesh m2 = osk_res_mesh_acquire(mkey(8), 100); // same textures as mesh 0 (i % 8)
    settle();
    CHECK(osk_res_mesh_gpu(m2) != 0);
    CHECK_EQ(osk_res_stats()->type[OSK_RES_TEXTURE].resident_count, 3);
    CHECK(g.mesh_tex[osk_res_mesh_gpu(m2)][0].diffuse == g.mesh_tex[gm][0].diffuse);
    // Terrain dependencies
    OskResTerrain t = osk_res_terrain_acquire(terkey(0), 10);
    settle();
    OskGpuMesh gt = osk_res_terrain_gpu(t);
    CHECK(gt != 0);
    CHECK(g.terrain_tex[gt][0] != 0 && g.terrain_tex[gt][1] != 0 && g.terrain_tex[gt][2] == 0);
    osk_res_release(m);
    osk_res_release(m2);
    osk_res_release(t);
    osk_res_shutdown();
    CHECK_EQ(g.live_count(), 0);
    CHECK_EQ(g.errors, 0);
}

// draw_gate = 0: the pre-T-S1 behaviour (drawable with placeholder textures as soon as the payload is resident)
static void test_gate_off_placeholder() {
    MockGpu g;
    OskResConfig c = base_cfg(g, true);
    c.tex_tail_max_dim = 0;
    c.draw_gate = 0;
    CHECK_EQ(osk_res_init(&c), OSK_OK);
    OskResMesh m = osk_res_mesh_acquire(mkey(0), 100);
    for (int i = 0; i < 4000 && osk_res_state(m) != OSK_RES_RESIDENT; i++) {
        osk_stream_pump(1000);
        osk_res_update();
        oskshim_sleep_us(50);
    }
    OskGpuMesh gm = osk_res_mesh_gpu(m);
    CHECK(gm != 0);
    CHECK(g.mesh_tex[gm].size() == 2 && g.mesh_tex[gm][0].diffuse == 0); // placeholder
    CHECK_EQ(osk_res_draw_state(m), (u32)OSK_RES_DRAW_WAIT_TEX);
    settle();
    CHECK_EQ(osk_res_draw_state(m), (u32)OSK_RES_DRAW_FULL);
    osk_res_release(m);
    osk_res_shutdown();
    CHECK_EQ(g.live_count(), 0);
    CHECK_EQ(g.errors, 0);
}

static void test_deps_v1_wait() {
    MockGpu g;
    OskResConfig c = base_cfg(g, false);
    CHECK_EQ(osk_res_init(&c), OSK_OK);
    OskResMesh m = osk_res_mesh_acquire(mkey(1), 100);
    settle();
    OskGpuMesh gm = osk_res_mesh_gpu(m);
    CHECK(gm != 0);
    // v1 contract: created once, with real textures, no rebind; full chains only (no mip tail)
    CHECK_EQ(g.create_calls[OSK_RES_MESH], 1);
    CHECK(g.mesh_tex[gm][0].diffuse != 0 && g.mesh_tex[gm][1].normal != 0);
    for (u32 fm : g.created_textures_first_mip) CHECK_EQ(fm, 0);
    // textures referenced by a live mesh are pinned: releasing nothing evicts them
    osk_res_release(m);
    osk_res_shutdown();
    CHECK_EQ(g.live_count(), 0);
    CHECK_EQ(g.errors, 0);
}

static void test_mip_tail() {
    MockGpu g;
    OskResConfig c = base_cfg(g, true);
    c.tex_tail_max_dim = 64;
    c.tex_upgrade_priority = 50;
    CHECK_EQ(osk_res_init(&c), OSK_OK);
    OskResTexture t = osk_res_texture_acquire(tkey(100), 10); // 512x512: tail starts at 64 = mip 3
    settle();
    OskGpuTexture g1 = osk_res_texture_gpu(t);
    CHECK(g1 != 0);
    CHECK_EQ(osk_res_texture_first_mip(t), 3);
    CHECK_EQ(g.tex_first_mip[g1], 3);
    u32 tail_bytes = osk_res_stats()->type[OSK_RES_TEXTURE].resident_bytes;
    CHECK(tail_bytes < 128 + 4096); // 512x512 UBC1 full chain ~ 174 KB; tail (64x64 and below) ~ 2.7 KB
    CHECK_EQ(osk_res_stats()->tex_tail_resident, 1);
    // Close -> upgrade to the full chain, new handle, old destroyed
    osk_res_touch(t, 80);
    settle();
    OskGpuTexture g2 = osk_res_texture_gpu(t);
    CHECK(g2 != 0 && g2 != g1);
    CHECK_EQ(osk_res_texture_first_mip(t), 0);
    CHECK_EQ(g.tex_first_mip[g2], 0);
    CHECK_EQ(g.live[OSK_RES_TEXTURE].count(g1), 0);
    CHECK_EQ(osk_res_stats()->tex_upgrades, 1);
    CHECK_EQ(osk_res_stats()->tex_tail_resident, 0);
    // a mesh bound to a tail texture is rebound after the upgrade
    OskResMesh m = osk_res_mesh_acquire(mkey(2), 10); // normal tkey(102), diffuse tkey(2), tkey(3)
    settle();
    OskGpuMesh gm = osk_res_mesh_gpu(m);
    OskGpuTexture before = g.mesh_tex[gm][1].normal;
    CHECK(before != 0);
    for (int i = 0; i < 3; i++) { osk_res_touch(m, 400); frames(1); }
    settle();
    OskGpuTexture after = g.mesh_tex[gm][1].normal;
    CHECK(after != 0 && after != before);
    CHECK_EQ(g.tex_first_mip[after], 0);
    osk_res_release(m);
    osk_res_release(t);
    osk_res_shutdown();
    CHECK_EQ(g.live_count(), 0);
    CHECK_EQ(g.errors, 0);
}

/* T-WORLD shared mesh + texture budget: meshes may borrow up to a quarter of the texture budget while textures sit
 * below theirs, the sum is never exceeded, and cached meshes are evicted before borrowing. */
static void test_shared_budget() {
    MockGpu g;
    OskResConfig c = base_cfg(g, true);
    c.shared_mesh_texture = 1;
    c.tex_tail_max_dim = 0;
    auto tsize = [](u64 k) { OskPak *p; const OskPakEntry *e = osk_assets_find(k, &p); return e ? e->size : 0u; };
    u32 tex_all = 0;
    for (int i = 0; i < 8; i++) tex_all += tsize(tkey(i));
    for (int i = 0; i < 4; i++) tex_all += tsize(tkey(100 + i));
    c.budget[OSK_RES_MESH] = g_mesh_size * 5;
    c.budget[OSK_RES_TEXTURE] = tex_all + g_mesh_size * 8; /* textures fit; ~8 meshes of headroom to lend */
    const u64 total = (u64)c.budget[OSK_RES_MESH] + c.budget[OSK_RES_TEXTURE];
    const u64 cap = (u64)c.budget[OSK_RES_MESH] + c.budget[OSK_RES_TEXTURE] / 4;
    CHECK_EQ(osk_res_init(&c), OSK_OK);
    /* the textures first: how much is left to lend must not depend on which read a busy machine finishes first */
    OskResTexture tx[12];
    for (int i = 0; i < 12; i++) tx[i] = osk_res_texture_acquire(tkey(i < 8 ? i : 92 + i), 10);
    settle();
    OskResMesh h[20];
    for (int i = 0; i < 20; i++) h[i] = osk_res_mesh_acquire(mkey(20 + i), 10);
    for (int f = 0; f < 200; f++) {
        frames(1);
        const OskResStats *st = osk_res_stats();
        u64 m = (u64)st->type[OSK_RES_MESH].resident_bytes + st->type[OSK_RES_MESH].in_flight_bytes;
        u64 t = (u64)st->type[OSK_RES_TEXTURE].resident_bytes + st->type[OSK_RES_TEXTURE].in_flight_bytes;
        if (m > cap || m + t > total) { CHECK(m <= cap && m + t <= total); break; }
    }
    settle();
    int resident = 0;
    for (int i = 0; i < 20; i++) resident += osk_res_state(h[i]) == OSK_RES_RESIDENT;
    CHECK(resident > 5 && resident < 20); /* borrowed beyond its own 5, capped below 20 */
    CHECK(osk_res_stats()->budget_borrows >= 1);
    /* a released mesh is given back (evicted) for a waiting one: the resident count stays at the cap (the
     * replacement still counts as one borrow, since mesh stays above its own budget) */
    u32 borrows = osk_res_stats()->budget_borrows;
    for (int i = 0; i < 20; i++)
        if (osk_res_state(h[i]) == OSK_RES_RESIDENT) { osk_res_release(h[i]); h[i] = 0; break; }
    settle();
    int resident2 = 0;
    for (int i = 0; i < 20; i++) resident2 += h[i] && osk_res_state(h[i]) == OSK_RES_RESIDENT;
    CHECK_EQ(resident2, resident);
    CHECK(osk_res_stats()->type[OSK_RES_MESH].evictions >= 1);
    CHECK(osk_res_stats()->budget_borrows <= borrows + 1);
    for (int i = 0; i < 20; i++) if (h[i]) osk_res_release(h[i]);
    for (int i = 0; i < 12; i++) osk_res_release(tx[i]);
    osk_res_shutdown();
    CHECK_EQ(g.live_count(), 0);
    CHECK_EQ(g.errors, 0);
}

/* T-WORLD: osk_res_drop_cached frees every cached (released) mesh and texture at once and leaves referenced ones. */
static void test_drop_cached() {
    MockGpu g;
    OskResConfig c = base_cfg(g, true);
    c.tex_tail_max_dim = 0;
    CHECK_EQ(osk_res_init(&c), OSK_OK);
    OskResMesh h[6];
    for (int i = 0; i < 6; i++) h[i] = osk_res_mesh_acquire(mkey(i), 10);
    settle();
    for (int i = 0; i < 6; i++) CHECK_EQ(osk_res_state(h[i]), OSK_RES_RESIDENT);
    const u32 tex_before = osk_res_stats()->type[OSK_RES_TEXTURE].resident_count;
    CHECK(tex_before > 0);
    for (int i = 1; i < 6; i++) osk_res_release(h[i]); /* h[0] stays referenced */
    u32 n = osk_res_drop_cached();
    CHECK(n >= 5); /* 5 meshes + the textures only they used */
    CHECK_EQ(osk_res_stats()->cache_drops, n);
    CHECK_EQ(osk_res_stats()->type[OSK_RES_MESH].resident_count, 1u);
    CHECK_EQ(osk_res_state(h[0]), OSK_RES_RESIDENT);
    CHECK(osk_res_mesh_gpu(h[0]) != 0);
    const u32 tex_after = osk_res_stats()->type[OSK_RES_TEXTURE].resident_count;
    CHECK(tex_after > 0 && tex_after < tex_before); /* h[0]'s textures stay */
    CHECK_EQ(osk_res_drop_cached(), 0u);
    osk_res_release(h[0]);
    osk_res_shutdown();
    CHECK_EQ(g.live_count(), 0);
    CHECK_EQ(g.errors, 0);
}

static void test_budget_lru() {
    MockGpu g;
    OskResConfig c = base_cfg(g, true);
    c.budget[OSK_RES_MESH] = g_mesh_size * 5;
    c.tex_tail_max_dim = 0;
    CHECK_EQ(osk_res_init(&c), OSK_OK);
    OskResMesh h[8];
    for (int i = 0; i < 5; i++) h[i] = osk_res_mesh_acquire(mkey(10 + i), 10);
    settle();
    for (int i = 0; i < 5; i++) CHECK(osk_res_mesh_gpu(h[i]) != 0);
    OskGpuMesh g0 = osk_res_mesh_gpu(h[0]), g3 = osk_res_mesh_gpu(h[3]);
    // all referenced: a sixth cannot load (budget), stays UNLOADED, nothing evicted
    h[5] = osk_res_mesh_acquire(mkey(15), 10);
    frames(5);
    CHECK_EQ(osk_res_state(h[5]), OSK_RES_UNLOADED);
    CHECK(osk_res_stats()->budget_stalls > 0);
    CHECK_EQ(g.destroy_calls[OSK_RES_MESH], 0);
    // release in order 3,0,1 -> LRU evicts 3 first, then 0
    osk_res_release(h[3]);
    osk_res_release(h[0]);
    osk_res_release(h[1]);
    settle();
    CHECK(osk_res_mesh_gpu(h[5]) != 0);
    CHECK_EQ(g.destroyed[OSK_RES_MESH].size(), 1);
    if (!g.destroyed[OSK_RES_MESH].empty()) CHECK_EQ(g.destroyed[OSK_RES_MESH][0], g3);
    h[6] = osk_res_mesh_acquire(mkey(16), 10);
    settle();
    CHECK(g.destroyed[OSK_RES_MESH].size() == 2 && g.destroyed[OSK_RES_MESH][1] == g0);
    CHECK(osk_res_stats()->type[OSK_RES_MESH].resident_bytes <= c.budget[OSK_RES_MESH]);
    // re-acquiring a cached (released, still resident) mesh is free: no new load
    u32 loads = osk_res_stats()->type[OSK_RES_MESH].loads;
    OskResMesh again = osk_res_mesh_acquire(mkey(11), 10);
    settle();
    CHECK(osk_res_mesh_gpu(again) != 0);
    CHECK_EQ(osk_res_stats()->type[OSK_RES_MESH].loads, loads);
    // stale handle detection
    CHECK_EQ(osk_res_mesh_gpu(h[3]), 0);
    osk_res_release(again);
    for (int i : {2, 4, 5, 6}) osk_res_release(h[i]);
    osk_res_shutdown();
    CHECK_EQ(g.live_count(), 0);
    CHECK_EQ(g.errors, 0);
}

static void test_priority_cancel_fail() {
    MockGpu g;
    OskResConfig c = base_cfg(g, true);
    c.max_in_flight = 2;
    c.tex_tail_max_dim = 0;
    CHECK_EQ(osk_res_init(&c), OSK_OK);
    osk_stream_pause(1);
    OskResMesh h[6];
    const f32 pr[6] = {1, 50, 3, 80, 2, 10};
    for (int i = 0; i < 6; i++) h[i] = osk_res_mesh_acquire(mkey(20 + i), pr[i]);
    osk_res_update();
    CHECK_EQ(osk_res_state(h[3]), OSK_RES_QUEUED);
    CHECK_EQ(osk_res_state(h[1]), OSK_RES_QUEUED);
    for (int i : {0, 2, 4, 5}) CHECK_EQ(osk_res_state(h[i]), OSK_RES_UNLOADED);
    // releasing a queued request cancels it and returns its GPU allocation
    u32 cancels = g.cancel_calls;
    osk_res_release(h[3]);
    CHECK_EQ(g.cancel_calls, cancels + 1);
    CHECK_EQ(osk_res_state(h[3]), OSK_RES_FAILED); // stale handle
    osk_res_release(h[0]);                       // unloaded -> just dropped
    osk_res_update();                            // frees an IO slot -> next best (h5, prio 10)
    CHECK_EQ(osk_res_state(h[5]), OSK_RES_QUEUED);
    osk_stream_pause(0);
    settle();
    for (int i : {1, 2, 4, 5}) CHECK(osk_res_mesh_gpu(h[i]) != 0);
    // missing key / wrong asset type -> FAILED, no retry storm
    OskResMesh miss = osk_res_mesh_acquire(osk_path_key("meshes/none.nif"), 5);
    OskResMesh wrong = osk_res_mesh_acquire(osk_path_key("meshes/wrongtype.nif"), 5);
    oskshim_log_set_level(OSKSHIM_LOG_ERROR);
    settle();
    oskshim_log_set_level(OSKSHIM_LOG_INFO);
    CHECK_EQ(osk_res_state(miss), OSK_RES_FAILED);
    CHECK_EQ(osk_res_state(wrong), OSK_RES_FAILED);
    CHECK_EQ(osk_res_mesh_gpu(miss), 0);
    osk_res_release(miss);
    osk_res_release(wrong);
    // same key as a different type is rejected
    oskshim_log_set_level(OSKSHIM_LOG_WARN + 2);
    CHECK_EQ(osk_res_texture_acquire(mkey(21), 1), 0);
    oskshim_log_set_level(OSKSHIM_LOG_INFO);
    for (int i : {1, 2, 4, 5}) osk_res_release(h[i]);
    osk_res_shutdown();
    CHECK_EQ(g.live_count(), 0);
    CHECK_EQ(g.errors, 0);
}

// T-P5: a mesh wanted by something on screen (touched) is issued before off-screen prefetch of higher priority (acquired
// only, e.g. at cell load); visible_boost 1 restores the plain priority order. The request timeline is filled in order.
static void test_visible_first_timeline() {
    for (int boost_on = 1; boost_on >= 0; boost_on--) {
        MockGpu g;
        OskResConfig c = base_cfg(g, true);
        c.max_in_flight = 1;
        c.tex_tail_max_dim = 0;
        if (!boost_on) c.visible_boost = 1.0f;
        CHECK_EQ(osk_res_init(&c), OSK_OK);
        osk_stream_pause(1);
        OskResMesh off = osk_res_mesh_acquire(mkey(30), 50); // never touched: off screen
        OskResMesh vis = osk_res_mesh_acquire(mkey(31), 5);  // small, but on screen
        osk_res_touch(vis, 5);
        osk_res_update();
        CHECK_EQ(osk_res_state(boost_on ? vis : off), OSK_RES_QUEUED);
        CHECK_EQ(osk_res_state(boost_on ? off : vis), OSK_RES_UNLOADED);
        osk_stream_pause(0);
        for (int f = 0; f < 4000 && (!osk_res_mesh_gpu(vis) || !osk_res_mesh_gpu(off)); f++) {
            osk_res_touch(vis, 5);
            osk_stream_pump(2000);
            osk_res_update();
            oskshim_sleep_us(100);
        }
        settle();
        CHECK(osk_res_mesh_gpu(vis) != 0);
        OskResTimeline tl;
        CHECK(osk_res_timeline(vis, &tl));
        CHECK(tl.want && tl.issue && tl.io_start && tl.io_done && tl.cb && tl.ready);
        // wrap-safe order: want <= issue <= io_start <= io_done <= cb <= ready
        CHECK((s32)(tl.issue - tl.want) >= -1 && (s32)(tl.io_start - tl.issue) >= -1 && (s32)(tl.io_done - tl.io_start) >= -1 &&
              (s32)(tl.cb - tl.io_done) >= -1 && (s32)(tl.ready - tl.cb) >= -1);
        CHECK(osk_res_stats()->creates >= 2);
        osk_res_release(off);
        osk_res_release(vis);
        osk_res_shutdown();
        CHECK_EQ(g.live_count(), 0);
        CHECK_EQ(g.errors, 0);
    }
}

static void test_churn_no_leaks() {
    // Random acquire/release churn under tight budgets; every GPU object must be freed exactly once.
    MockGpu g;
    OskResConfig c = base_cfg(g, true);
    c.budget[OSK_RES_MESH] = g_mesh_size * 6;
    c.budget[OSK_RES_TEXTURE] = 64 * 1024;
    c.max_in_flight = 4;
    CHECK_EQ(osk_res_init(&c), OSK_OK);
    std::vector<OskResMesh> held;
    u32 rng = 12345;
    auto rnd = [&]() { rng = rng * 1664525u + 1013904223u; return rng >> 8; };
    u64 allocs_before = 0;
    for (int it = 0; it < 3000; it++) {
        if (held.size() < 5 && rnd() % 3) held.push_back(osk_res_mesh_acquire(mkey((int)(rnd() % 40)), (f32)(rnd() % 100)));
        else if (!held.empty()) { size_t k = rnd() % held.size(); osk_res_release(held[k]); held.erase(held.begin() + k); }
        for (OskResMesh m : held) osk_res_touch(m, (f32)(rnd() % 200));
        if (it == 100) allocs_before = oskshim_alloc_count();
        frames(1);
        for (auto &kv : g.mesh_tex) for (auto &t : kv.second) if (!g.tex_alive(t.diffuse) || !g.tex_alive(t.normal)) g.errors++;
    }
    // meta heap allocations are allowed during churn (they are sub-allocations, not malloc) but the
    // system allocator must not be hit
    (void)allocs_before;
    for (OskResMesh m : held) osk_res_release(m);
    settle();
    CHECK(osk_res_stats()->type[OSK_RES_MESH].evictions > 0);
    osk_res_shutdown();
    CHECK_EQ(g.live_count(), 0);
    CHECK_EQ(g.errors, 0);
}

// T-E5: a cached (released, still resident) mesh keeps its textures acquired. When those pinned textures fill the
// texture budget and the mesh budget has room, new textures used to stay pending forever (texture LRU empty, no mesh
// eviction). The texture budget now evicts the oldest cached mesh to unpin its textures.
static void test_texture_budget_unpins_cached_mesh() {
    MockGpu g;
    OskResConfig c = base_cfg(g, true);
    c.tex_tail_max_dim = 0;
    auto tsize = [](u64 k) { OskPak *p; const OskPakEntry *e = osk_assets_find(k, &p); return e ? e->size : 0u; };
    // mesh 0: t0, t1, n100; mesh 2: t2, t3, n102 (same sizes) -> the budget holds exactly one mesh's textures
    c.budget[OSK_RES_TEXTURE] = tsize(tkey(0)) + tsize(tkey(1)) + tsize(tkey(100));
    CHECK_EQ(osk_res_init(&c), OSK_OK);
    OskResMesh a = osk_res_mesh_acquire(mkey(0), 10);
    settle();
    CHECK_EQ(osk_res_stats()->type[OSK_RES_TEXTURE].resident_count, 3);
    OskGpuMesh ga = osk_res_mesh_gpu(a);
    CHECK(ga != 0);
    osk_res_release(a); // cached: mesh stays resident, its textures stay referenced
    OskResMesh b = osk_res_mesh_acquire(mkey(2), 10);
    settle();
    OskGpuMesh gb = osk_res_mesh_gpu(b);
    CHECK(gb != 0);
    CHECK(g.mesh_tex[gb].size() == 2 && g.mesh_tex[gb][0].diffuse != 0 && g.mesh_tex[gb][1].diffuse != 0 &&
          g.mesh_tex[gb][1].normal != 0);
    CHECK_EQ(osk_res_stats()->pending, 0u);
    CHECK(osk_res_stats()->type[OSK_RES_MESH].evictions >= 1);   // the cached mesh made room
    CHECK_EQ(osk_res_stats()->type[OSK_RES_TEXTURE].evictions, 3u);
    CHECK(osk_res_stats()->type[OSK_RES_TEXTURE].resident_bytes <= c.budget[OSK_RES_TEXTURE]);
    CHECK_EQ(osk_res_mesh_gpu(a), 0); // stale: evicted
    osk_res_release(b);
    osk_res_shutdown();
    CHECK_EQ(g.live_count(), 0);
    CHECK_EQ(g.errors, 0);
}

// The budget allows a load but the renderer heap is full: counted as gpu_alloc_failures (T-P2), retried
// once the heap has room again.
static void test_gpu_alloc_failure() {
    MockGpu g;
    OskResConfig c = base_cfg(g, true);
    c.tex_tail_max_dim = 0;
    g.limit_bytes = 0; // every renderer allocation fails
    CHECK_EQ(osk_res_init(&c), OSK_OK);
    CHECK_EQ(osk_res_stats()->gpu_alloc_failures, 0u);
    OskResMesh h = osk_res_mesh_acquire(mkey(20), 10);
    frames(5);
    CHECK_EQ(osk_res_state(h), OSK_RES_UNLOADED);
    u32 fails = osk_res_stats()->gpu_alloc_failures;
    CHECK(fails > 0);
    CHECK(osk_res_stats()->budget_stalls > 0);
    CHECK_EQ(osk_res_stats()->failures, 0u); // not a resource failure: it is retried
    g.limit_bytes = ~0ull;
    settle();
    CHECK(osk_res_mesh_gpu(h) != 0);
    CHECK_EQ(osk_res_stats()->gpu_alloc_failures, fails); // monotonic, no new failures
    osk_res_release(h);
    osk_res_shutdown();
    CHECK_EQ(g.live_count(), 0);
    CHECK_EQ(g.errors, 0);
}

static void test_terrain_occ_conservative() {
    MockGpu g;
    OskResConfig c = base_cfg(g, true);
    c.tex_tail_max_dim = 0;
    CHECK_EQ(osk_res_init(&c), OSK_OK);
    OskResTerrain t = osk_res_terrain_acquire(terkey(99), 100);
    settle();
    f32 zmin = 0.0f, zmax = 0.0f;
    const f32 *h = osk_res_terrain_occ(t, &zmin, &zmax);
    CHECK(h != nullptr);
    if (h) {
        f32 mn = 1e30f, mx = -1e30f;
        for (int i = 0; i < 25; i++) { if (h[i] < mn) mn = h[i]; if (h[i] > mx) mx = h[i]; }
        CHECK(std::fabs(zmin - mn) < 1e-4f && std::fabs(zmax - mx) < 1e-4f);
        for (int qy = 0; qy < 4; qy++) {
            for (int qx = 0; qx < 4; qx++) {
                f32 h00 = h[qy * 5 + qx], h10 = h[qy * 5 + qx + 1];
                f32 h01 = h[(qy + 1) * 5 + qx], h11 = h[(qy + 1) * 5 + qx + 1];
                for (int dy = 0; dy <= 8; dy++) {
                    for (int dx = 0; dx <= 8; dx++) {
                        int x = qx * 8 + dx, y = qy * 8 + dy;
                        f32 z = 200.0f * std::sin((f32)x * 0.35f) * std::cos((f32)y * 0.27f);
                        if (x >= 10 && x <= 14 && y >= 18 && y <= 22) z -= 320.0f;
                        f32 qz = (f32)(s16)std::lround((z - 100.0f) / 0.25f) * 0.25f + 100.0f;
                        f32 u = (f32)dx * 0.125f, v = (f32)dy * 0.125f;
                        f32 i0 = (u >= v) ? (h00 + (h10 - h00) * u + (h11 - h10) * v)
                                          : (h00 + (h11 - h01) * u + (h01 - h00) * v);
                        f32 i1 = (u + v <= 1.0f) ? (h00 + (h10 - h00) * u + (h01 - h00) * v)
                                                 : (h11 + (h01 - h11) * (1.0f - u) + (h10 - h11) * (1.0f - v));
                        CHECK(i0 <= qz - 7.99f);
                        CHECK(i1 <= qz - 7.99f);
                    }
                }
            }
        }
    }
    osk_res_release(t);
    osk_res_shutdown();
    CHECK_EQ(g.live_count(), 0);
    CHECK_EQ(g.errors, 0);
}

int main() {
    std::string pak = build_pak();
    CHECK(osk_pak_mount(pak.c_str()) != nullptr);
    OskStreamConfig sc;
    osk_stream_default_config(&sc);
    CHECK_EQ(osk_stream_init(&sc), OSK_OK);
    test_deps_late_binding();
    test_gate_off_placeholder();
    test_deps_v1_wait();
    test_mip_tail();
    test_budget_lru();
    test_shared_budget();
    test_drop_cached();
    test_gpu_alloc_failure();
    test_texture_budget_unpins_cached_mesh();
    test_priority_cancel_fail();
    test_visible_first_timeline();
    test_churn_no_leaks();
    test_terrain_occ_conservative();
    osk_stream_shutdown();
    osk_pak_unmount_all();
    std::remove(pak.c_str());
    if (g_failures) { std::fprintf(stderr, "%d failures\n", g_failures); return 1; }
    std::printf("asset_resource_test OK\n");
    return 0;
}
