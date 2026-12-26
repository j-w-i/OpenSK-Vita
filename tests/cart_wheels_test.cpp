// The wheels of the prisoners' cart (asset/cart_wheels.h): taken apart in place, nothing lost, and turned by the way gone.
#include <cstdio>
#include <cstring>
#include <vector>

#include "asset/cart_wheels.h"

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("%s:%d: %s\n", __FILE__, __LINE__, #c); g_fail = 1; } } while (0)

// One wood submesh: triangles of the body, the front and the rear wheels taking turns, two reduced levels behind them.
static std::vector<u8> cart(u32 tris) {
    const u32 nv = tris * 3u, stride = 16u, lod1 = tris / 2u, lod2 = 90u, ni = (tris + lod1 + lod2) * 3u;
    OskMeshHeader h;
    std::memset(&h, 0, sizeof h);
    h.magic = OSK_MESH_MAGIC, h.version = OSK_MESH_VERSION, h.vertex_format = OSK_VF_STATIC, h.vertex_stride = (u16)stride;
    h.vertex_count = nv, h.index_count = tris * 3u, h.submesh_count = 1, h.material_count = 1, h.flags = OSK_MESH_F_LODS;
    for (f32 &s : h.pos_scale) s = 0.01f;
    h.submesh_offset = 112, h.material_offset = 160, h.vertex_offset = 272, h.index_offset = h.vertex_offset + nv * stride;
    h.reserved[0] = (h.index_offset + ni * 2u + 15u) & ~15u;
    std::vector<u8> out(h.reserved[0] + sizeof(OskMeshLodTable) + 2 * sizeof(OskMeshLodRange));
    std::memcpy(out.data(), &h, sizeof h);
    OskSubmesh sm;
    std::memset(&sm, 0, sizeof sm);
    sm.vertex_count = nv, sm.index_count = tris * 3u;
    std::memcpy(&out[h.submesh_offset], &sm, sizeof sm);
    for (u32 t = 0; t < tris; t++) {
        const u32 w = t % 3u;
        for (u32 k = 0; k < 3; k++) {
            const f32 side = t & 1u ? 70.f : -70.f;
            const f32 p[3] = {w ? side : side * .5f, (w == 2 ? osk_cart_axles[1].y : 0.f) + (f32)k * 5.f, (w == 2 ? 58.f : 48.f) - (f32)(t % 7u)};
            s16 q[3];
            for (int a = 0; a < 3; a++) q[a] = (s16)(p[a] * 100.f);
            std::memcpy(&out[h.vertex_offset + (t * 3u + k) * stride], q, sizeof q);
        }
    }
    u16 *ib = (u16 *)(void *)&out[h.index_offset];
    for (u32 i = 0; i < ni; i++) ib[i] = (u16)(i % nv);
    OskMeshLodTable lt;
    std::memset(&lt, 0, sizeof lt);
    lt.magic = OSK_MESH_LOD_MAGIC, lt.level_count = 2, lt.submesh_count = 1, lt.error[0] = 1.f, lt.error[1] = 9.f;
    const OskMeshLodRange lr[2] = {{tris * 3u, lod1 * 3u}, {(tris + lod1) * 3u, lod2 * 3u}};
    std::memcpy(&out[h.reserved[0]], &lt, sizeof lt);
    std::memcpy(&out[h.reserved[0] + sizeof lt], lr, sizeof lr);
    return out;
}

int main() {
    const u64 key = osk_path_key(OSK_CART_MODEL);
    const u32 tris = 300;
    std::vector<u8> m = cart(tris), other = m, cut = m;
    CHECK(!osk_cart_wheels_split(osk_path_key("meshes/furniture/cart/cartfurnstatic01.nif"), other.data(), (u32)other.size()) && other == m);
    ((OskMeshHeader *)(void *)cut.data())->flags = 0; // no reduced levels: no place for the tables
    const std::vector<u8> cut0 = cut;
    CHECK(!osk_cart_wheels_split(key, cut.data(), (u32)cut.size()) && cut == cut0);

    CHECK(osk_cart_wheels_split(key, m.data(), (u32)m.size()));
    const OskMeshHeader *h = (const OskMeshHeader *)(const void *)m.data();
    const OskMeshLodTable *lt = osk_meshlod_table(h, (u32)m.size());
    CHECK(h->submesh_count == 3 && lt && lt->level_count == 1);
    if (g_fail) return 1;
    const OskSubmesh *sm = (const OskSubmesh *)(const void *)&m[h->submesh_offset];
    const OskMeshLodRange *lr = osk_meshlod_ranges(lt);
    const u16 *ib = (const u16 *)(const void *)&m[h->index_offset];
    std::vector<int> seen(tris, 0);
    u32 reduced = 0;
    for (u32 s = 0; s < 3; s++) {
        CHECK(sm[s].index_count == tris);
        CHECK(osk_idle_class(key, &sm[s]) == (s ? OSK_IDLE_CART_FRONT + (int)s - 1 : 0));
        for (u32 i = 0; i < sm[s].index_count; i += 3) {
            const u32 t = ib[sm[s].index_first + i] / 3u;
            CHECK(t % 3u == s);
            seen[t]++;
        }
        for (u32 i = 0; i < lr[s].index_count; i += 3) CHECK(ib[lr[s].index_first + i] / 3u % 3u == s);
        reduced += lr[s].index_count;
    }
    for (int n : seen) CHECK(n == 1);
    CHECK(reduced == tris / 2u * 3u);
    CHECK(!osk_cart_wheels_split(key, m.data(), (u32)m.size())); // once is enough

    // ten units forward (+y): the top of the wheel goes forward, the axle stays, a whole turn is the way round the wheel
    const f32 at[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    for (int w = 0; w < 2; w++) {
        const f32 y = osk_cart_axles[w].y, z = osk_cart_axles[w].z, r = osk_cart_axles[w].radius;
        f32 o[12];
        osk_idle_world(o, at, (u8)(OSK_IDLE_CART_FRONT + w), 10.0);
        const f32 ty = o[5] * y + o[6] * (z + r) + o[7], ay = o[5] * y + o[6] * z + o[7], az = o[9] * y + o[10] * z + o[11];
        CHECK(ty - y > 9.f && ty - y < 10.f);
        CHECK(std::fabs(ay - y) < 1e-3f && std::fabs(az - z) < 1e-3f);
        osk_idle_world(o, at, (u8)(OSK_IDLE_CART_FRONT + w), 6.283185307179586 * r);
        CHECK(std::fabs(o[6]) < 1e-3f && std::fabs(o[5] - 1.f) < 1e-3f);
    }
    std::printf(g_fail ? "test_asset_cart_wheels: FAILED\n" : "test_asset_cart_wheels: ok\n");
    return g_fail;
}
