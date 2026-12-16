// T-R2: osk-pakorder on a synthetic slice. A 4x4 world (cells, terrain), meshes with textures and collision; the
// order lists each cell's dependencies after it (first use only), `apply` keeps every payload byte-identical and
// the TOC lookup unchanged (engine mount + read), and a cell's meshes end up file-adjacent in first-use order.
//   test_asset_pakorder <path to osk-pakorder>
#include "asset_test_util.h"

#include <common/pak_writer.h>
#include <osk/collision.h>
#include <osk/world.h>

#include <map>

#include "asset/pak.h"

static std::vector<u8> pattern(u64 key, u32 size) {
    std::vector<u8> v(size);
    for (u32 i = 0; i < size; i++) v[i] = (u8)(key * 13 + i * 5);
    return v;
}

static u64 mesh_key(int i) { return osk_path_key(("meshes/t/m" + std::to_string(i) + ".nif").c_str()); }
static u64 tex_key(int i) { return osk_path_key(("textures/t/t" + std::to_string(i) + ".dds").c_str()); }

static std::vector<u8> make_mesh(int i) {
    std::vector<u8> v(sizeof(OskMeshHeader) + 2 * sizeof(OskMaterial) + 512 + i * 64, 0);
    OskMeshHeader *h = (OskMeshHeader *)v.data();
    h->magic = OSK_MESH_MAGIC;
    h->version = OSK_MESH_VERSION;
    h->material_count = 2;
    h->material_offset = sizeof(OskMeshHeader);
    OskMaterial *m = (OskMaterial *)(v.data() + h->material_offset);
    m[0].diffuse_key = tex_key(i);
    m[0].normal_key = tex_key(i + 100);
    m[1].diffuse_key = tex_key(0); /* shared by every mesh */
    return v;
}

int main(int argc, char **argv) {
    if (argc < 2) { std::fprintf(stderr, "usage: test_asset_pakorder OSK_PAKORDER\n"); return 2; }
    std::string tool = argv[1];
    std::string dir = test_tmp_path("pakorder/");
    test_mkdirs(dir);
    const u32 world = 0x3c;
    const int G = 4;
    /* world pak: index + 16 cells + terrain, written in REVERSE row order (worst case for the runtime) */
    {
        osk::PakWriter w;
        CHECK(w.open(dir + "world_tamriel.osk", 11));
        std::vector<u8> idx(sizeof(OskWorldHeader) + G * G * sizeof(OskWorldCellEntry), 0);
        OskWorldHeader *wh = (OskWorldHeader *)idx.data();
        wh->magic = OSK_WORLD_MAGIC;
        wh->version = OSK_WORLD_VERSION;
        wh->world_form_id = world;
        wh->min_x = 0, wh->min_y = 0, wh->max_x = G - 1, wh->max_y = G - 1;
        wh->cell_count = G * G;
        wh->cell_offset = sizeof(OskWorldHeader);
        OskWorldCellEntry *ce = (OskWorldCellEntry *)(idx.data() + wh->cell_offset);
        for (int y = 0; y < G; y++)
            for (int x = 0; x < G; x++) ce[y * G + x].grid_x = (s16)x, ce[y * G + x].grid_y = (s16)y;
        CHECK(w.add(osk_synth_key(OSK_ASSET_WORLD, world, 0, 0), OSK_ASSET_WORLD, idx.data(), idx.size()));
        for (int c = G * G - 1; c >= 0; c--) {
            int x = c % G, y = c / G;
            /* cell c uses meshes 3c+1 .. 3c+3 (+ mesh 0 shared); refs: larger radius for the higher mesh index */
            const int nm = 4;
            std::vector<u8> p(sizeof(OskCellHeader) + nm * 8 + nm * sizeof(OskCellRef), 0);
            OskCellHeader *h = (OskCellHeader *)p.data();
            h->magic = OSK_CELL_MAGIC;
            h->world_form_id = world;
            h->grid_x = (s16)x, h->grid_y = (s16)y;
            h->mesh_count = nm;
            h->mesh_offset = sizeof(OskCellHeader);
            h->ref_count = nm;
            h->ref_offset = h->mesh_offset + nm * 8;
            h->terrain_key = osk_synth_key(OSK_ASSET_TERRAIN, world, (u32)x, (u32)y);
            u64 *keys = (u64 *)(p.data() + h->mesh_offset);
            OskCellRef *r = (OskCellRef *)(p.data() + h->ref_offset);
            keys[0] = mesh_key(0);
            for (int m = 1; m < nm; m++) keys[m] = mesh_key(3 * c + m);
            for (int m = 0; m < nm; m++) r[m].mesh_index = (u16)m, r[m].sphere[3] = (f32)(10 * m);
            CHECK(w.add(osk_synth_key(OSK_ASSET_CELL, world, (u32)x, (u32)y), OSK_ASSET_CELL, p.data(), p.size()));
            std::vector<u8> t(sizeof(OskTerrainHeader), 0);
            OskTerrainHeader *th = (OskTerrainHeader *)t.data();
            th->magic = OSK_TERRAIN_MAGIC;
            th->quad[0].layer_keys[0] = tex_key(500 + c);
            CHECK(w.add(h->terrain_key, OSK_ASSET_TERRAIN, t.data(), t.size()));
        }
        CHECK(w.finish());
    }
    /* meshes / textures / collision in key-hash order (the converter's arbitrary order), plus unrelated entries */
    std::map<u64, std::vector<u8>> meshes, texs, cols;
    for (int i = 0; i <= 3 * G * G + 3; i++) meshes[mesh_key(i)] = make_mesh(i);
    for (int i = 0; i < 700; i++) texs[tex_key(i)] = pattern(tex_key(i), 300 + i);
    for (auto &m : meshes) cols[osk_collision_key(m.first)] = pattern(m.first, 100);
    auto write = [&](const char *name, std::map<u64, std::vector<u8>> &ents, u16 type) {
        osk::PakWriter w;
        CHECK(w.open(dir + name, 5));
        for (auto &e : ents) CHECK(w.add(e.first, type, e.second.data(), e.second.size(), "n"));
        CHECK(w.finish());
    };
    write("meshes.osk", meshes, OSK_ASSET_MESH);
    write("textures.osk", texs, OSK_ASSET_TEXTURE);
    write("collision.osk", cols, OSK_ASSET_COLLISION);

    std::string order = dir + "order.txt";
    CHECK(test_run({tool, "order", "--data", dir, "--out", order}, true) == 0);
    std::vector<u64> keys;
    {
        FILE *f = std::fopen(order.c_str(), "r");
        CHECK(f != nullptr);
        char line[64];
        while (f && std::fgets(line, sizeof line, f))
            if (line[0] != '#') keys.push_back(std::strtoull(line, nullptr, 16));
        if (f) std::fclose(f);
    }
    std::map<u64, size_t> pos;
    for (size_t i = 0; i < keys.size(); i++) {
        CHECK(pos.count(keys[i]) == 0); /* first use only */
        pos[keys[i]] = i;
    }
    /* each cell precedes its terrain, terrain texture and its own meshes; meshes by largest ref radius first; a mesh
     * precedes its collision and textures; the shared mesh 0 and texture 0 appear once */
    for (int c = 0; c < G * G; c++) {
        int x = c % G, y = c / G;
        u64 ck = osk_synth_key(OSK_ASSET_CELL, world, (u32)x, (u32)y);
        CHECK(pos.count(ck));
        CHECK(pos[ck] < pos[osk_synth_key(OSK_ASSET_TERRAIN, world, (u32)x, (u32)y)]);
        CHECK(pos[osk_synth_key(OSK_ASSET_TERRAIN, world, (u32)x, (u32)y)] < pos[tex_key(500 + c)]);
        CHECK(pos[ck] < pos[mesh_key(3 * c + 3)]);
        CHECK(pos[mesh_key(3 * c + 3)] < pos[mesh_key(3 * c + 2)] && pos[mesh_key(3 * c + 2)] < pos[mesh_key(3 * c + 1)]);
        CHECK(pos[mesh_key(3 * c + 1)] < pos[osk_collision_key(mesh_key(3 * c + 1))]);
        CHECK(pos[mesh_key(3 * c + 1)] < pos[tex_key(3 * c + 1)] && pos[tex_key(3 * c + 1)] < pos[tex_key(3 * c + 101)]);
    }

    for (const char *n : {"world_tamriel.osk", "meshes.osk", "textures.osk", "collision.osk"}) {
        std::string in = dir + n, out = dir + std::string(n) + ".r2";
        CHECK(test_run({tool, "apply", in, order, out}, true) == 0);
        CHECK(test_run({tool, "verify", in, out}, true) == 0);
    }
    /* verify must catch a difference */
    CHECK(test_run({tool, "verify", dir + "meshes.osk", dir + "textures.osk.r2"}, true) != 0);

    /* engine view: mount the re-laid-out meshes, every key resolves to identical bytes; the first-use order is the
     * file order (a cell's meshes are file-adjacent) */
    OskPak *pk = osk_pak_mount((dir + "meshes.osk.r2").c_str());
    CHECK(pk != nullptr);
    if (pk) {
        CHECK_EQ(osk_pak_build_id(pk), 5);
        for (auto &m : meshes) {
            const OskPakEntry *e = osk_pak_find(pk, m.first);
            CHECK(e && e->size == m.second.size() && e->offset % OSK_PAK_DATA_ALIGN == 0);
            if (!e) continue;
            std::vector<u8> got(e->size);
            CHECK_EQ(osk_pak_read_sync(pk, e, 0, got.data(), e->size), (s64)e->size);
            CHECK(got == m.second);
        }
        int adjacent = 0, pairs = 0;
        for (int c = 0; c < G * G; c++)
            for (int m = 3; m > 1; m--) {
                const OskPakEntry *a = osk_pak_find(pk, mesh_key(3 * c + m)), *b = osk_pak_find(pk, mesh_key(3 * c + m - 1));
                pairs++;
                adjacent += a && b && b->offset == OSK_ALIGN_UP(a->offset + a->size, (u64)OSK_PAK_DATA_ALIGN);
            }
        CHECK_EQ(adjacent, pairs);
        osk_pak_unmount_all();
    }
    test_rmtree(dir);
    if (g_failures) { std::fprintf(stderr, "%d failures\n", g_failures); return 1; }
    std::printf("asset_pakorder_test OK\n");
    return 0;
}
