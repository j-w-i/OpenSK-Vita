// Shared host-test helpers for engine/asset and engine/world tests (owner D).
#pragma once

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>
#include <unistd.h>

#include <osk/hash.h>
#include <osk/mesh.h>
#include <osk/pak.h>
#include <osk/texture.h>
#include <osk/world.h>

static int g_failures = 0;
#define CHECK(c)                                                                  \
    do {                                                                          \
        if (!(c)) {                                                               \
            std::fprintf(stderr, "CHECK failed %s:%d: %s\n", __FILE__, __LINE__, #c); \
            g_failures++;                                                         \
        }                                                                         \
    } while (0)
#define CHECK_EQ(a, b)                                                                              \
    do {                                                                                            \
        long long _a = (long long)(a), _b = (long long)(b);                                         \
        if (_a != _b) {                                                                             \
            std::fprintf(stderr, "CHECK_EQ failed %s:%d: %s=%lld %s=%lld\n", __FILE__, __LINE__, #a, _a, #b, _b); \
            g_failures++;                                                                           \
        }                                                                                           \
    } while (0)

// Runs a program (args[0]) and returns the shell's result: 0 when it exited with 0. Each argument is quoted for the
// system's shell (POSIX sh or cmd.exe); quiet sends its output to the null device.
static inline int test_run(const std::vector<std::string> &args, bool quiet = false) {
    std::string cmd;
#ifdef _WIN32
    for (const auto &a : args) cmd += (cmd.empty() ? "\"" : " \"") + a + "\"";
    if (quiet) cmd += " >NUL 2>&1";
    cmd = "\"" + cmd + "\"";  // cmd /c removes the outer pair
#else
    for (const auto &a : args) cmd += (cmd.empty() ? "'" : " '") + a + "'";
    if (quiet) cmd += " >/dev/null 2>&1";
#endif
    return std::system(cmd.c_str());
}

static inline void test_mkdirs(const std::string &dir) {
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
}

static inline void test_rmtree(const std::string &dir) {
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

static inline std::string test_tmp_path(const char *name) {
    const char *t = std::getenv("TMPDIR");
    std::string p = t ? t : "/tmp";
    if (!p.empty() && p.back() != '/') p += '/';
    return p + "osk_" + std::to_string((long)getpid()) + "_" + name;
}

// ---- synthetic payload builders ----
static inline void pad16(std::vector<u8> &b) { while (b.size() & 15) b.push_back(0); }

struct TestMaterial { u64 diffuse = 0, normal = 0; u32 flags = 0; u8 shader = OSK_SHADER_LIT; };

// Mesh with one submesh per material; `extra_bytes` pads vertex data to control payload size.
static inline std::vector<u8> make_mesh(const std::vector<TestMaterial> &mats, u32 extra_bytes = 0, f32 radius = 50.f) {
    OskMeshHeader h{};
    h.magic = OSK_MESH_MAGIC;
    h.version = OSK_MESH_VERSION;
    h.vertex_format = OSK_VF_STATIC;
    h.vertex_stride = 20;
    u32 nsub = mats.empty() ? 1 : (u32)mats.size();
    h.submesh_count = (u16)nsub;
    h.material_count = (u16)(mats.empty() ? 1 : mats.size());
    h.vertex_count = 3 * nsub + extra_bytes / 20;
    h.index_count = 3 * nsub;
    for (int i = 0; i < 3; i++) { h.bounds_min[i] = -radius; h.bounds_max[i] = radius; h.pos_scale[i] = radius / 32767.f; }
    h.sphere[3] = radius;
    std::vector<u8> b(sizeof h);
    pad16(b);
    h.submesh_offset = (u32)b.size();
    for (u32 s = 0; s < nsub; s++) {
        OskSubmesh sm{};
        sm.vertex_first = 3 * s; sm.vertex_count = 3; sm.index_first = 3 * s; sm.index_count = 3;
        sm.material = (u16)s; sm.sphere[3] = radius;
        const u8 *p = (const u8 *)&sm; b.insert(b.end(), p, p + sizeof sm);
    }
    pad16(b);
    h.material_offset = (u32)b.size();
    for (u32 m = 0; m < h.material_count; m++) {
        OskMaterial mt{};
        if (m < mats.size()) { mt.diffuse_key = mats[m].diffuse; mt.normal_key = mats[m].normal; mt.flags = mats[m].flags; mt.shader_class = mats[m].shader; }
        if (mt.normal_key) mt.flags |= OSK_MAT_NORMAL_MAP;
        mt.alpha_ref = 128; mt.alpha = 1.f; mt.uv_scale[0] = mt.uv_scale[1] = 1.f;
        const u8 *p = (const u8 *)&mt; b.insert(b.end(), p, p + sizeof mt);
    }
    pad16(b);
    h.vertex_offset = (u32)b.size();
    b.resize(b.size() + h.vertex_count * 20, 0x11);
    pad16(b);
    h.index_offset = (u32)b.size();
    for (u32 i = 0; i < h.index_count; i++) { u16 v = (u16)(i % 3); b.push_back((u8)v); b.push_back((u8)(v >> 8)); }
    pad16(b);
    std::memcpy(b.data(), &h, sizeof h);
    return b;
}

// UBC1-like texture: level i is max(1,(w>>i)/4)*max(1,(h>>i)/4)*8 bytes; byte value = mip index.
static inline std::vector<u8> make_texture(u32 w, u32 hgt, u32 mips = 0, u8 tex_class = OSK_TEXCLASS_DEFAULT) {
    OskTextureHeader h{};
    h.magic = OSK_TEXTURE_MAGIC; h.version = OSK_TEXTURE_VERSION;
    h.width = (u16)w; h.height = (u16)hgt; h.format = OSK_TEX_UBC1; h.layout = OSK_TEX_LAYOUT_SWIZZLED; h.tex_class = tex_class;
    if (!mips) { mips = 1; while ((w >> (mips - 1)) > 1 || (hgt >> (mips - 1)) > 1) mips++; }
    h.mip_count = (u8)mips;
    h.data_offset = 128;
    std::vector<u8> b(128);
    u32 off = 0;
    for (u32 i = 0; i < mips; i++) {
        u32 lw = std::max(1u, w >> i), lh = std::max(1u, hgt >> i);
        u32 bytes = std::max(1u, (lw + 3) / 4) * std::max(1u, (lh + 3) / 4) * 8;
        h.mip_offset[i] = off;
        b.resize(b.size() + bytes, (u8)i);
        off += bytes;
    }
    h.data_size = off; h.face_size = off;
    std::memcpy(b.data(), &h, sizeof h);
    return b;
}

static inline std::vector<u8> make_terrain(u32 world, s32 gx, s32 gy, const u64 layers[4][5]) {
    OskTerrainHeader h{};
    h.magic = OSK_TERRAIN_MAGIC; h.version = OSK_WORLD_VERSION; h.vertex_format = OSK_VF_TERRAIN;
    h.world_form_id = world; h.grid_x = (s16)gx; h.grid_y = (s16)gy; h.z_min = -100; h.z_max = 400;
    std::vector<u8> b(sizeof h);
    pad16(b);
    for (int q = 0; q < 4; q++) {
        for (int l = 0; l < 5; l++) h.quad[q].layer_keys[l] = layers ? layers[q][l] : 0;
        h.quad[q].layer_count = 1;
        h.quad[q].vertex_offset = (u32)b.size();
        b.resize(b.size() + 289 * 16, 0);
        pad16(b);
        h.quad[q].weight_offset = (u32)b.size();
        b.resize(b.size() + 289 * 4, 0);
        pad16(b);
    }
    h.index_offset = (u32)b.size(); h.index_count = 1536 * 3;
    b.resize(b.size() + h.index_count * 2, 0);
    pad16(b);
    std::memcpy(b.data(), &h, sizeof h);
    return b;
}

struct TestRef { u64 mesh_key; f32 x, y, z, r; u16 flags = 0; };

static inline std::vector<u8> make_cell(u32 world, s32 gx, s32 gy, const std::vector<TestRef> &refs, u64 terrain_key,
                                        u32 cell_flags = OSK_CELLF_EXTERIOR | OSK_CELLF_HAS_TERRAIN, u32 form_id = 0) {
    std::vector<u64> meshes;
    std::vector<OskCellRef> out;
    OskCellHeader h{};
    h.magic = OSK_CELL_MAGIC; h.version = OSK_WORLD_VERSION; h.flags = (u16)cell_flags;
    h.form_id = form_id ? form_id : 0x1000 + (u32)(gx * 100 + gy); h.world_form_id = world;
    h.grid_x = (s16)gx; h.grid_y = (s16)gy;
    h.bounds_min[0] = gx * OSK_CELL_SIZE; h.bounds_min[1] = gy * OSK_CELL_SIZE; h.bounds_min[2] = -100;
    h.bounds_max[0] = (gx + 1) * OSK_CELL_SIZE; h.bounds_max[1] = (gy + 1) * OSK_CELL_SIZE; h.bounds_max[2] = 400;
    for (const TestRef &tr : refs) {
        OskCellRef r{};
        r.form_id = 0x2000 + (u32)out.size(); r.base_form_id = 0x3000; r.flags = tr.flags;
        r.mesh_index = 0xFFFF;
        if (tr.mesh_key) {
            size_t mi = 0;
            for (; mi < meshes.size() && meshes[mi] != tr.mesh_key; mi++) {}
            if (mi == meshes.size()) meshes.push_back(tr.mesh_key);
            r.mesh_index = (u16)mi;
        }
        r.pos[0] = tr.x; r.pos[1] = tr.y; r.pos[2] = tr.z; r.scale = 1;
        r.world[0] = 1; r.world[5] = 1; r.world[10] = 1; r.world[3] = tr.x; r.world[7] = tr.y; r.world[11] = tr.z;
        r.sphere[0] = tr.x; r.sphere[1] = tr.y; r.sphere[2] = tr.z; r.sphere[3] = tr.r;
        for (int i = 0; i < 3; i++) {
            h.bounds_min[i] = std::min(h.bounds_min[i], r.sphere[i] - tr.r);
            h.bounds_max[i] = std::max(h.bounds_max[i], r.sphere[i] + tr.r);
        }
        out.push_back(r);
    }
    h.terrain_key = terrain_key;
    std::vector<u8> b(sizeof h);
    pad16(b);
    h.ref_count = (u32)out.size(); h.ref_offset = (u32)b.size();
    b.insert(b.end(), (const u8 *)out.data(), (const u8 *)(out.data() + out.size()));
    pad16(b);
    h.mesh_count = (u32)meshes.size(); h.mesh_offset = (u32)b.size();
    b.insert(b.end(), (const u8 *)meshes.data(), (const u8 *)(meshes.data() + meshes.size()));
    pad16(b);
    std::memcpy(b.data(), &h, sizeof h);
    return b;
}
