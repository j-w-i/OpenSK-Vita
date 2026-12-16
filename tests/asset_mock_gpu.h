// Mock OskGpuApi for host tests (owner D). Payload memory is plain heap memory; handles are counters.
// Validates cookie lifetimes, double destroys, payload magics; records bindings for assertions.
#pragma once

#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <vector>

#include "asset/resource.h"
#include "common/draw.h"
#include "asset_test_util.h"

struct MockAlloc { u32 type; u32 size; u8 *mem; };
struct MockGpu {
    OskGpuApi api{};
    std::map<void *, MockAlloc> allocs;  // cookie -> alloc
    std::map<u32, MockAlloc> live[3];    // handle -> backing
    std::map<u32, std::vector<OskMaterialTextures>> mesh_tex;
    std::map<u32, std::vector<OskGpuTexture>> terrain_tex;
    std::map<u32, u32> tex_first_mip;
    u32 next_handle = 1;
    u64 limit_bytes = ~0ull, used_bytes = 0;
    u32 alloc_calls = 0, cancel_calls = 0, create_calls[3] = {}, destroy_calls[3] = {}, rebinds = 0, errors = 0;
    std::vector<u32> destroyed[3];
    std::vector<u32> created_textures_first_mip;

    static MockGpu *self(void *u) { return (MockGpu *)u; }
    static void mock_free(void *p) {
#ifdef _WIN32
        _aligned_free(p);
#else
        std::free(p);
#endif
    }
    void *alloc(u32 type, u32 size, void **cookie) {
        alloc_calls++;
        if (used_bytes + size > limit_bytes) return nullptr;
#ifdef _WIN32
        u8 *m = (u8 *)_aligned_malloc(OSK_ALIGN_UP(size, 16u), 16);
#else
        u8 *m = (u8 *)std::aligned_alloc(16, OSK_ALIGN_UP(size, 16u));
#endif
        std::memset(m, 0xCD, size);
        used_bytes += size;
        *cookie = m;
        allocs[m] = {type, size, m};
        return m;
    }
    void cancel(void *cookie) {
        cancel_calls++;
        auto it = allocs.find(cookie);
        if (it == allocs.end()) { errors++; return; }
        used_bytes -= it->second.size;
        mock_free(it->second.mem);
        allocs.erase(it);
    }
    bool take(u32 type, void *cookie, MockAlloc &out) {
        auto it = allocs.find(cookie);
        if (it == allocs.end() || it->second.type != type) { errors++; return false; }
        out = it->second;
        allocs.erase(it);
        return true;
    }
    void destroy(u32 type, u32 h) {
        destroy_calls[type]++;
        auto it = live[type].find(h);
        if (it == live[type].end()) { errors++; return; }
        used_bytes -= it->second.size;
        mock_free(it->second.mem);
        live[type].erase(it);
        destroyed[type].push_back(h);
        mesh_tex.erase(h);
        terrain_tex.erase(h);
    }
    bool tex_alive(OskGpuTexture t) const { return t == 0 || live[OSK_RES_TEXTURE].count(t) != 0; }

    MockGpu() {
        api.user = this;
        api.mesh_alloc = [](void *u, u32 s, void **c) { return self(u)->alloc(OSK_RES_MESH, s, c); };
        api.mesh_alloc_cancel = [](void *u, void *c) { self(u)->cancel(c); };
        api.mesh_create = [](void *u, void *c, const OskMaterialTextures *t) -> OskGpuMesh {
            MockGpu *g = self(u);
            MockAlloc a;
            if (!g->take(OSK_RES_MESH, c, a)) return 0;
            const OskMeshHeader *h = (const OskMeshHeader *)a.mem;
            if (h->magic != OSK_MESH_MAGIC) g->errors++;
            u32 id = g->next_handle++;
            g->live[OSK_RES_MESH][id] = a;
            g->mesh_tex[id].assign(t, t + h->material_count);
            for (auto &m : g->mesh_tex[id]) if (!g->tex_alive(m.diffuse) || !g->tex_alive(m.normal)) g->errors++;
            g->create_calls[OSK_RES_MESH]++;
            return id;
        };
        api.mesh_destroy = [](void *u, OskGpuMesh m) { self(u)->destroy(OSK_RES_MESH, m); };
        api.texture_alloc = [](void *u, u32 s, void **c) { return self(u)->alloc(OSK_RES_TEXTURE, s, c); };
        api.texture_alloc_cancel = [](void *u, void *c) { self(u)->cancel(c); };
        api.texture_create = [](void *u, void *c, u32 first_mip) -> OskGpuTexture {
            MockGpu *g = self(u);
            MockAlloc a;
            if (!g->take(OSK_RES_TEXTURE, c, a)) return 0;
            const OskTextureHeader *h = (const OskTextureHeader *)a.mem;
            if (h->magic != OSK_TEXTURE_MAGIC) g->errors++;
            // level first_mip must sit at data_offset (make_texture fills each level with its index)
            if (a.mem[h->data_offset] != (u8)first_mip) g->errors++;
            u32 id = g->next_handle++;
            g->live[OSK_RES_TEXTURE][id] = a;
            g->tex_first_mip[id] = first_mip;
            g->created_textures_first_mip.push_back(first_mip);
            g->create_calls[OSK_RES_TEXTURE]++;
            return id;
        };
        api.texture_destroy = [](void *u, OskGpuTexture t) { self(u)->destroy(OSK_RES_TEXTURE, t); };
        api.terrain_alloc = [](void *u, u32 s, void **c) { return self(u)->alloc(OSK_RES_TERRAIN, s, c); };
        api.terrain_alloc_cancel = [](void *u, void *c) { self(u)->cancel(c); };
        api.terrain_create = [](void *u, void *c, const OskGpuTexture lt[4][5]) -> OskGpuMesh {
            MockGpu *g = self(u);
            MockAlloc a;
            if (!g->take(OSK_RES_TERRAIN, c, a)) return 0;
            if (((const OskTerrainHeader *)a.mem)->magic != OSK_TERRAIN_MAGIC) g->errors++;
            u32 id = g->next_handle++;
            g->live[OSK_RES_TERRAIN][id] = a;
            g->terrain_tex[id].assign(&lt[0][0], &lt[0][0] + 20);
            g->create_calls[OSK_RES_TERRAIN]++;
            return id;
        };
        api.terrain_destroy = [](void *u, OskGpuMesh t) { self(u)->destroy(OSK_RES_TERRAIN, t); };
    }
    ~MockGpu() {
        for (auto &a : allocs) mock_free(a.second.mem);
        for (auto &l : live) for (auto &a : l) mock_free(a.second.mem);
    }
    OskResGpuExt ext() {
        OskResGpuExt e{};
        e.mesh_set_textures = [](void *u, OskGpuMesh m, const OskMaterialTextures *t) {
            MockGpu *g = self(u);
            auto it = g->mesh_tex.find(m);
            if (it == g->mesh_tex.end()) { g->errors++; return; }
            for (size_t i = 0; i < it->second.size(); i++) {
                it->second[i] = t[i];
                if (!g->tex_alive(t[i].diffuse) || !g->tex_alive(t[i].normal)) g->errors++;
            }
            g->rebinds++;
        };
        e.terrain_set_textures = [](void *u, OskGpuMesh m, const OskGpuTexture lt[4][5]) {
            MockGpu *g = self(u);
            auto it = g->terrain_tex.find(m);
            if (it == g->terrain_tex.end()) { g->errors++; return; }
            it->second.assign(&lt[0][0], &lt[0][0] + 20);
            g->rebinds++;
        };
        return e;
    }
    size_t live_count() const { return live[0].size() + live[1].size() + live[2].size() + allocs.size(); }
};
