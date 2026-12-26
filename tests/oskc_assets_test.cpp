// B1 asset compiler host tests. All inputs are synthesised in-memory (tiny BSA/NIF/DDS byte buffers);
// no Bethesda data is read.
#include "bsa.h"
#include "dds.h"
#include "mesh.h"
#include "nif.h"
#include "nif_builder.h"
#include "subspec.h"
#include "texture.h"
#include "util.h"

#include <osk/hash.h>
#include <osk/mesh.h>
#include <osk/mesh_cells.h>
#include <osk/texture.h>

#include <zlib.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <unistd.h>

using namespace oska;

static int g_fail = 0;
#define CHECK(c)                                                                  \
    do {                                                                          \
        if (!(c)) {                                                               \
            std::fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #c);      \
            g_fail++;                                                             \
        }                                                                         \
    } while (0)

// ---------------------------------------------------------------- util
static void test_util() {
    for (float f : {0.f, 1.f, -2.5f, 0.333f, 65504.f, 1e-5f, 1024.25f}) {
        float r = f16_to_f32(f32_to_f16(f));
        CHECK(std::fabs(r - f) <= std::fabs(f) * 1e-3f + 1e-7f);
    }
    CHECK(f32_to_f16(1.f) == 0x3C00);
    CHECK(f32_to_f16(-2.f) == 0xC000);
    CHECK(norm_texture_path("Architecture\\Whiterun\\Foo.DDS") == "textures/architecture/whiterun/foo.dds");
    CHECK(norm_texture_path("Data\\Textures\\A.dds") == "textures/a.dds");
    CHECK(norm_texture_path("") == "");
    CHECK(norm_path("\\Meshes\\X.nif") == "meshes/x.nif");
}

// ---------------------------------------------------------------- BSA
struct SynthFile { std::string folder, name; std::vector<u8> data; bool toggle_compress; };

static std::vector<u8> make_bsa(const std::vector<SynthFile> &files, bool default_compressed, bool embed_names) {
    // group by folder (input already grouped)
    std::vector<std::string> folders;
    for (auto &f : files)
        if (folders.empty() || folders.back() != f.folder) folders.push_back(f.folder);
    u32 flags = 0x1 | 0x2 | (default_compressed ? 0x4 : 0) | (embed_names ? 0x100 : 0);
    u32 total_folder_names = 0, total_file_names = 0;
    for (auto &f : folders) total_folder_names += (u32)f.size() + 1;
    for (auto &f : files) total_file_names += (u32)f.name.size() + 1;
    W w;
    w.u32_(OSK_FOURCC('B', 'S', 'A', 0));
    w.u32_(104);
    w.u32_(36);
    w.u32_(flags);
    w.u32_((u32)folders.size());
    w.u32_((u32)files.size());
    w.u32_(total_folder_names);
    w.u32_(total_file_names);
    w.u16_(0);
    w.u16_(0);
    size_t folder_rec = w.size();
    for (size_t i = 0; i < folders.size(); i++) { w.u64_(i); w.u32_(0); w.u32_(0); }
    std::vector<size_t> file_rec_pos(files.size());
    size_t fi = 0;
    for (size_t i = 0; i < folders.size(); i++) {
        u32 count = 0;
        size_t at = w.size();
        w.u8_((u8)(folders[i].size() + 1));
        w.str(folders[i]);
        w.u8_(0);
        while (fi < files.size() && files[fi].folder == folders[i]) {
            file_rec_pos[fi] = w.size();
            w.u64_(fi);
            w.u32_(0);
            w.u32_(0);
            fi++;
            count++;
        }
        u32 cnt = count, off = (u32)(at + total_file_names);
        std::memcpy(&w.b[folder_rec + i * 16 + 8], &cnt, 4);
        std::memcpy(&w.b[folder_rec + i * 16 + 12], &off, 4);
    }
    for (auto &f : files) { w.str(f.name); w.u8_(0); }
    for (size_t i = 0; i < files.size(); i++) {
        const SynthFile &f = files[i];
        u32 off = (u32)w.size();
        size_t start = w.size();
        if (embed_names) {
            std::string full = f.folder + "\\" + f.name;
            w.u8_((u8)full.size());
            w.str(full);
        }
        bool comp = default_compressed != f.toggle_compress;
        if (comp) {
            uLongf cl = compressBound((uLong)f.data.size());
            std::vector<u8> c(cl);
            compress(c.data(), &cl, f.data.data(), (uLong)f.data.size());
            w.u32_((u32)f.data.size());
            w.raw(c.data(), cl);
        } else {
            w.raw(f.data.data(), f.data.size());
        }
        u32 sz = (u32)(w.size() - start) | (f.toggle_compress ? 0x40000000u : 0);
        std::memcpy(&w.b[file_rec_pos[i] + 8], &sz, 4);
        std::memcpy(&w.b[file_rec_pos[i] + 12], &off, 4);
    }
    return w.b;
}

static void test_optional_archives() {
    char dir[] = "/tmp/osk-bsa-test-XXXXXX";
    CHECK(mkdtemp(dir) != nullptr);
    const std::string root(dir);
    const auto write = [&](const char *name, const std::vector<u8> &bytes) {
        FILE *f = std::fopen((root + "/" + name).c_str(), "wb");
        CHECK(f != nullptr);
        if (f) { CHECK(std::fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size()); std::fclose(f); }
    };
    auto archive = [&](char value) {
        return make_bsa({{"sound", "test.wav", {(u8)value}, false}}, false, false);
    };
    write("Skyrim - Voices.bsa", archive('v'));
    std::string err;
    { BsaSet set; CHECK(set.open_data_dir(root, {"Voices"}, &err, {"VoicesExtra"}));
      std::vector<u8> out; CHECK(set.extract("sound/test.wav", out) && out == std::vector<u8>{'v'}); }
    write("Skyrim - VoicesExtra.bsa", archive('e'));
    write("Update.bsa", archive('u'));
    { BsaSet set; CHECK(set.open_data_dir(root, {"Voices"}, &err, {"VoicesExtra"}));
      std::vector<u8> out; CHECK(set.extract("sound/test.wav", out) && out == std::vector<u8>{'u'}); }
    write("Skyrim - VoicesExtra.bsa", {'x'});
    { BsaSet set; CHECK(!set.open_data_dir(root, {"Voices"}, &err, {"VoicesExtra"})); }
    std::remove((root + "/Skyrim - Voices.bsa").c_str());
    std::remove((root + "/Skyrim - VoicesExtra.bsa").c_str());
    std::remove((root + "/Update.bsa").c_str());
    rmdir(root.c_str());
}

static void test_bsa() {
    std::vector<u8> a(300), b(5000);
    for (size_t i = 0; i < a.size(); i++) a[i] = (u8)i;
    for (size_t i = 0; i < b.size(); i++) b[i] = (u8)(i * 7 % 13);
    for (int variant = 0; variant < 4; variant++) {
        bool defc = variant & 1, embed = (variant & 2) != 0;
        std::vector<SynthFile> fs = {{"meshes\\clutter", "Cup01.nif", a, false},
                                     {"meshes\\clutter", "plate.nif", b, true},
                                     {"textures\\x", "y.dds", a, false}};
        BsaArchive arc;
        CHECK(arc.open_memory(make_bsa(fs, defc, embed)));
        CHECK(arc.files().size() == 3);
        std::vector<u8> out;
        const BsaFile *f = arc.find("Meshes\\Clutter\\CUP01.NIF");
        CHECK(f && arc.extract(*f, out) && out == a);
        CHECK(f && f->compressed == defc);
        f = arc.find("meshes/clutter/plate.nif");
        CHECK(f && arc.extract(*f, out) && out == b);
        CHECK(f && f->compressed == !defc);
        f = arc.find("textures/x/y.dds");
        CHECK(f && arc.extract(*f, out) && out == a);
        CHECK(!arc.find("textures/x/z.dds"));
    }
    // override: later archive wins
    BsaSet set;
    auto a1 = std::make_unique<BsaArchive>();
    auto a2 = std::make_unique<BsaArchive>();
    CHECK(a1->open_memory(make_bsa({{"meshes", "a.nif", a, false}, {"meshes", "b.nif", a, false}}, true, false), "base"));
    CHECK(a2->open_memory(make_bsa({{"meshes", "a.nif", b, false}}, false, false), "update"));
    set.add_archive(std::move(a1));
    set.add_archive(std::move(a2));
    std::vector<u8> out;
    CHECK(set.extract("meshes/a.nif", out) && out == b);
    CHECK(set.extract("meshes/b.nif", out) && out == a);
    CHECK(set.list("meshes/").size() == 2);
    CHECK(set.overridden_count() == 1);
}

// ---------------------------------------------------------------- textures
static std::vector<u8> make_dds_bc(u32 fourcc, u32 w, u32 h, u32 mips, u32 block_bytes, bool cube = false) {
    W d;
    d.u32_(OSK_FOURCC('D', 'D', 'S', ' '));
    d.u32_(124);
    d.u32_(0x1007 | 0x20000);
    d.u32_(h);
    d.u32_(w);
    d.u32_(0);
    d.u32_(0);
    d.u32_(mips);
    for (int i = 0; i < 11; i++) d.u32_(0);
    d.u32_(32);
    d.u32_(0x4);
    d.u32_(fourcc);
    for (int i = 0; i < 5; i++) d.u32_(0);
    d.u32_(0x1000);
    d.u32_(cube ? 0xFE00 : 0);
    d.u32_(0); d.u32_(0); d.u32_(0);
    u32 faces = cube ? 6 : 1;
    for (u32 f = 0; f < faces; f++)
        for (u32 l = 0; l < mips; l++) {
            u32 lw = std::max(1u, w >> l), lh = std::max(1u, h >> l);
            u32 bw = std::max(1u, (lw + 3) / 4), bh = std::max(1u, (lh + 3) / 4);
            for (u32 by = 0; by < bh; by++)
                for (u32 bx = 0; bx < bw; bx++) {
                    // block payload encodes (face, level, bx, by) so placement can be checked
                    std::vector<u8> blk(block_bytes, 0);
                    blk[0] = (u8)f; blk[1] = (u8)l; blk[2] = (u8)bx; blk[3] = (u8)by;
                    blk[4] = (u8)(bx >> 8); blk[5] = (u8)(by >> 8);
                    blk[6] = 0xFF; blk[7] = 0xFF;  // BC1: c0 > c1 pattern irrelevant; indices
                    d.raw(blk.data(), blk.size());
                }
        }
    return d.b;
}

// Reference for the block order the Vita expects, built another way than gxm_swizzle_index(): a square is its four
// quarters one after the other (the two on the left first, upper before lower), and blocks outside the texture take no number.
static void number_quarters(std::vector<u32> &idx, u32 bw, u32 bh, u32 x, u32 y, u32 side, u32 &next) {
    if (x >= bw || y >= bh) return;
    if (side == 1) {
        idx[(size_t)y * bw + x] = next++;
        return;
    }
    const u32 half = side / 2;
    for (u32 q = 0; q < 4; q++) number_quarters(idx, bw, bh, x + (q / 2) * half, y + (q % 2) * half, half, next);
}
static std::vector<u32> quarter_order(u32 bw, u32 bh) {
    std::vector<u32> idx((size_t)bw * bh, 0xFFFFFFFFu);
    u32 next = 0;
    number_quarters(idx, bw, bh, 0, 0, std::max(bw, bh), next);
    return idx;
}

static void test_swizzle() {
    CHECK(gxm_swizzle_index(0, 0, 4, 4) == 0);
    CHECK(gxm_swizzle_index(0, 1, 4, 4) == 1);  // y -> even bit
    CHECK(gxm_swizzle_index(1, 0, 4, 4) == 2);  // x -> odd bit
    CHECK(gxm_swizzle_index(1, 1, 4, 4) == 3);
    CHECK(gxm_swizzle_index(2, 0, 4, 4) == 8);
    CHECK(gxm_swizzle_index(2, 0, 8, 2) == 4);
    CHECK(gxm_swizzle_index(3, 1, 8, 2) == 7);
    CHECK(gxm_swizzle_index(0, 2, 2, 8) == 4);
    for (u32 bw = 1; bw <= 64; bw *= 2)
        for (u32 bh = 1; bh <= 64; bh *= 2) {
            auto ref = quarter_order(bw, bh);
            bool same = true;
            for (u32 y = 0; y < bh; y++)
                for (u32 x = 0; x < bw; x++)
                    if (ref[y * bw + x] != gxm_swizzle_index(x, y, bw, bh)) same = false;
            CHECK(same);
        }
}

static void test_texture() {
    TexOptions opt;
    // 1024x512 DXT5 architecture texture, full chain (11 levels) -> cap 512 drops 1 level
    auto dds = make_dds_bc(OSK_FOURCC('D', 'X', 'T', '5'), 1024, 512, 11, 16);
    TexResult r;
    std::string err;
    CHECK(convert_dds(dds.data(), dds.size(), "textures/architecture/whiterun/wall.dds", opt, r, err));
    const OskTextureHeader &h = r.hdr;
    CHECK(h.magic == OSK_TEXTURE_MAGIC && h.format == OSK_TEX_UBC3 && h.layout == OSK_TEX_LAYOUT_SWIZZLED);
    CHECK(h.width == 512 && h.height == 256 && h.mip_count == 10 && r.dropped_mips == 1);
    CHECK(h.tex_class == OSK_TEXCLASS_ARCH && h.src_width == 1024 && h.data_offset == 128);
    CHECK(h.mip_offset[0] == 0 && h.mip_offset[1] == 128 * 64 * 16);
    u32 expect = 0;
    for (u32 l = 0; l < h.mip_count; l++) {
        u32 lw = std::max(1u, 512u >> l), lh = std::max(1u, 256u >> l);
        CHECK(h.mip_offset[l] == expect);
        expect += std::max(1u, lw / 4) * std::max(1u, lh / 4) * 16;
    }
    CHECK(h.data_size == expect && r.payload.size() == 128 + expect);
    // block (bx=5, by=3) of stored level 0 (= source level 1) lands at the swizzled index
    const u8 *base = r.payload.data() + 128;
    u32 si = gxm_swizzle_index(5, 3, 128, 64);
    CHECK(base[si * 16 + 1] == 1 && base[si * 16 + 2] == 5 && base[si * 16 + 3] == 3);
    // smallest levels are one full block each
    CHECK(h.mip_offset[9] - h.mip_offset[8] == 16);
    // mip tail property: a 256-capped conversion equals the tail of the 512 one
    TexOptions o2;
    o2.cap[OSK_TEXCLASS_ARCH] = 256;
    TexResult r2;
    CHECK(convert_dds(dds.data(), dds.size(), "textures/architecture/whiterun/wall.dds", o2, r2, err));
    CHECK(r2.hdr.width == 256 && r2.hdr.mip_count == 9);
    CHECK(r2.hdr.data_size == h.data_size - h.mip_offset[1]);
    CHECK(!std::memcmp(r2.payload.data() + 128, base + h.mip_offset[1], r2.hdr.data_size));
    // normal maps -> class NORMAL, cap 256
    TexResult rn;
    CHECK(convert_dds(dds.data(), dds.size(), "textures/architecture/whiterun/wall_n.dds", opt, rn, err));
    CHECK(rn.hdr.tex_class == OSK_TEXCLASS_NORMAL && rn.hdr.width == 256 && (rn.hdr.flags & OSK_TEXF_NORMAL_MAP));
    // hero class keeps 1024
    TexResult rh;
    CHECK(convert_dds(dds.data(), dds.size(), "textures/actors/character/foo.dds", opt, rh, err));
    CHECK(rh.hdr.width == 1024 && rh.hdr.tex_class == OSK_TEXCLASS_HERO);
    // DXT1 without mips above cap: cannot drop -> over_cap flagged, size kept
    auto d1 = make_dds_bc(OSK_FOURCC('D', 'X', 'T', '1'), 1024, 1024, 1, 8);
    TexResult r1;
    CHECK(convert_dds(d1.data(), d1.size(), "textures/clutter/x.dds", opt, r1, err));
    CHECK(r1.over_cap && r1.hdr.width == 1024 && r1.hdr.format == OSK_TEX_UBC1 && r1.hdr.mip_count == 1);
    // NPOT -> linear, single level, rows padded to 8 texels
    auto dn = make_dds_bc(OSK_FOURCC('D', 'X', 'T', '1'), 12, 8, 1, 8);
    TexResult rl;
    CHECK(convert_dds(dn.data(), dn.size(), "textures/x/npot.dds", opt, rl, err));
    CHECK(rl.npot && rl.hdr.layout == OSK_TEX_LAYOUT_LINEAR && rl.hdr.data_size == 4 * 2 * 8);
    // cube map: 6 faces, face-major
    auto dc = make_dds_bc(OSK_FOURCC('D', 'X', 'T', '1'), 16, 16, 5, 8, true);
    TexResult rc;
    CHECK(convert_dds(dc.data(), dc.size(), "textures/cubemaps/c.dds", opt, rc, err));
    CHECK((rc.hdr.flags & OSK_TEXF_CUBE) && rc.hdr.data_size == rc.hdr.face_size * 6);
    CHECK(rc.payload[128 + 3 * rc.hdr.face_size] == 3);
    // uncompressed A8R8G8B8 2x2 -> RGBA8 with R in byte 0, mips generated
    W d;
    d.u32_(OSK_FOURCC('D', 'D', 'S', ' ')); d.u32_(124); d.u32_(0x100F); d.u32_(2); d.u32_(2); d.u32_(8); d.u32_(0); d.u32_(1);
    for (int i = 0; i < 11; i++) d.u32_(0);
    d.u32_(32); d.u32_(0x41); d.u32_(0); d.u32_(32);
    d.u32_(0x00FF0000); d.u32_(0x0000FF00); d.u32_(0x000000FF); d.u32_(0xFF000000);
    d.u32_(0x1000); d.u32_(0); d.u32_(0); d.u32_(0); d.u32_(0);
    for (u32 px : {0x80112233u, 0xFF445566u, 0xFF778899u, 0xFFAABBCCu}) d.u32_(px);
    TexResult ru;
    CHECK(convert_dds(d.b.data(), d.b.size(), "textures/interface/u.dds", opt, ru, err));
    CHECK(ru.hdr.format == OSK_TEX_RGBA8 && ru.hdr.mip_count == 2 && (ru.hdr.flags & OSK_TEXF_HAS_ALPHA));
    const u8 *p = ru.payload.data() + 128;
    CHECK(p[0] == 0x11 && p[1] == 0x22 && p[2] == 0x33 && p[3] == 0x80);  // (0,0) at index 0
    CHECK(p[2 * 4 + 0] == 0x44);  // (1,0) -> swizzled index 2
    CHECK(p[1 * 4 + 0] == 0x77);  // (0,1) -> swizzled index 1
}

// ---------------------------------------------------------------- NIF
static void geom_data_common(W &w, const std::vector<f32> &pos, bool tangents, bool colors) {
    u32 nv = (u32)pos.size() / 3;
    w.s32_(0);
    w.u16_((u16)nv);
    w.u8_(0); w.u8_(0);
    w.u8_(1);
    for (f32 v : pos) w.f(v);
    w.u16_((u16)(1 | (tangents ? 0x1000 : 0)));
    w.u32_(0);  // material CRC
    w.u8_(1);
    for (u32 i = 0; i < nv; i++) { w.f(0); w.f(0); w.f(1); }
    if (tangents) {
        for (u32 i = 0; i < nv; i++) { w.f(0); w.f(1); w.f(0); }  // nif "Tangents"  (= dP/dv)
        for (u32 i = 0; i < nv; i++) { w.f(1); w.f(0); w.f(0); }  // nif "Bitangents" (= dP/du)
    }
    for (int i = 0; i < 4; i++) w.f(0);
    w.u8_(colors ? 1 : 0);
    if (colors) for (u32 i = 0; i < nv; i++) { w.f(1); w.f(0.5f); w.f(0); w.f(1); }
    for (u32 i = 0; i < nv; i++) { w.f(pos[i * 3] / 10.f); w.f(pos[i * 3 + 1] / 10.f); }  // uv = xy/10
    w.u16_(0);
    w.s32_(-1);
}

static s32 add_shader(NifBuilder &nb, const std::string &diffuse, const std::string &normal, u32 f1, u32 f2) {
    W ts;
    ts.u32_(9);
    for (int i = 0; i < 9; i++) ts.sized(i == 0 ? diffuse : i == 1 ? normal : "");
    s32 tsb = nb.add("BSShaderTextureSet", ts);
    W sp;
    sp.u32_(0);
    nb.net(sp, "");
    sp.u32_(f1); sp.u32_(f2);
    sp.f(0.25f); sp.f(0.5f); sp.f(2.f); sp.f(3.f);
    sp.s32_(tsb);
    sp.f(0); sp.f(0); sp.f(0); sp.f(1);
    sp.u32_(3);
    sp.f(1); sp.f(1); sp.f(50); sp.f(1); sp.f(1); sp.f(1); sp.f(2); sp.f(0.3f); sp.f(2);
    return nb.add("BSLightingShaderProperty", sp);
}

static std::vector<u8> make_test_nif(u32 grid_n /* 0 = small */) {
    NifBuilder nb;
    const f32 zero[3] = {0, 0, 0}, t1[3] = {100, 0, 0};
    // blocks: 0 root BSFadeNode, children: trishape, tristrips, skinned shape (skipped), hidden node
    W root;
    s32 root_idx = 0;
    nb.blocks.push_back({nb.type_index("BSFadeNode"), {}});  // placeholder, filled at the end
    W bsx;
    bsx.u32_(nb.sidx("BSX"));
    bsx.u32_(0xC2);
    s32 bsxb = nb.add("BSXFlags", bsx);  // unknown/ignored block, skipped via size table
    // tri shape with tangents & colors
    std::vector<f32> pos;
    std::vector<u16> tris;
    if (!grid_n) {
        pos = {0, 0, 0, 10, 0, 0, 0, 10, 0, 10, 10, 0};
        tris = {0, 1, 2, 2, 1, 3, 1, 1, 2};  // last one degenerate
    } else {
        for (u32 y = 0; y < grid_n; y++)
            for (u32 x = 0; x < grid_n; x++) { pos.push_back((f32)x); pos.push_back((f32)y); pos.push_back(0); }
    }
    W d;
    geom_data_common(d, pos, true, true);
    if (!grid_n) {
        d.u16_((u16)(tris.size() / 3));
        d.u32_((u32)tris.size());
        d.u8_(1);
        for (u16 t : tris) d.u16_(t);
    } else {
        d.u16_(0); d.u32_(0); d.u8_(1);  // filled below via strips shape instead
    }
    d.u16_(0);
    s32 datab = nb.add("NiTriShapeData", d);
    s32 sh = add_shader(nb, "textures\\architecture\\test\\wall.dds", "textures\\architecture\\test\\wall_n.dds",
                        SLSF1_SPECULAR, SLSF2_ZBUFFER_WRITE | SLSF2_VERTEX_COLORS);
    W ap;
    nb.net(ap, "");
    ap.u16_((u16)(1 | (6 << 1) | (7 << 5) | (1 << 9)));
    ap.u8_(128);
    s32 alphab = nb.add("NiAlphaProperty", ap);
    W ts;
    nb.av(ts, "Shape1", t1, 2.f, 0x0E, {bsxb}, -1, true);
    ts.s32_(datab); ts.s32_(-1); ts.u32_(0); ts.s32_(-1); ts.u8_(0); ts.s32_(sh); ts.s32_(alphab);
    s32 shapeb = nb.add("NiTriShape", ts);
    std::vector<s32> children = {shapeb};
    // strips (for the grid case this carries the big mesh)
    {
        W sd;
        geom_data_common(sd, pos, false, false);
        u32 nv = (u32)pos.size() / 3;
        std::vector<std::vector<u16>> strips;
        if (!grid_n) strips.push_back({0, 1, 2, 3});
        else
            for (u32 y = 0; y + 1 < grid_n; y++) {
                std::vector<u16> s;
                (void)nv;
                for (u32 x = 0; x < grid_n; x++) { s.push_back((u16)(y * grid_n + x)); s.push_back((u16)((y + 1) * grid_n + x)); }
                strips.push_back(s);
            }
        u32 ntri = 0;
        for (auto &s : strips) ntri += (u32)s.size() - 2;
        sd.u16_((u16)ntri);
        sd.u16_((u16)strips.size());
        for (auto &s : strips) sd.u16_((u16)s.size());
        sd.u8_(1);
        for (auto &s : strips) for (u16 v : s) sd.u16_(v);
        s32 sdb = nb.add("NiTriStripsData", sd);
        s32 sh2 = add_shader(nb, "architecture\\test\\floor.dds", "", 0, SLSF2_ZBUFFER_WRITE);
        W st;
        nb.av(st, "Strips", zero, 1.f);
        st.s32_(sdb); st.s32_(-1); st.u32_(0); st.s32_(-1); st.u8_(0); st.s32_(sh2); st.s32_(-1);
        children.push_back(nb.add("NiTriStrips", st));
        if (grid_n) children.push_back(children.back());  // same shape twice -> merged batch > 65535 verts
    }
    // skinned shape (skipped)
    {
        W sk;
        nb.av(sk, "Skinned", zero, 1.f);
        sk.s32_(datab); sk.s32_(0 /* any valid ref */); sk.u32_(0); sk.s32_(-1); sk.u8_(0); sk.s32_(sh); sk.s32_(-1);
        children.push_back(nb.add("NiTriShape", sk));
    }
    // hidden node (skipped)
    {
        W hn;
        nb.av(hn, "Hidden", zero, 1.f, 0x0F);
        hn.u32_(1); hn.s32_(shapeb); hn.u32_(0);
        children.push_back(nb.add("NiNode", hn));
    }
    nb.av(root, "Root", zero, 1.f, 0x0E, {}, 99);
    root.u32_((u32)children.size());
    for (s32 c : children) root.s32_(c);
    root.u32_(0);
    nb.blocks[0].data = root.b;
    return nb.finish(root_idx);
}

// The farthest blocks of objects keep their cliffs: peaks of 1500 units over a block of 65536 are 30 pixels high where it
// first shows. (Simplified to 3 % of the block's size they were gone.)
static void test_far_block_cliffs() {
    auto bytes = make_test_nif(33);
    NifFile nf;
    std::string err;
    CHECK(nif_parse(bytes.data(), bytes.size(), nf, err));
    CHECK(nf.geoms.size() == 3);
    nf.geoms = {nf.geoms[1]}; // the grid, once
    int peaks = 0, kept = 0;
    for (auto &g : nf.geoms) {
        f32 mn[2] = {1e30f, 1e30f}, mx[2] = {-1e30f, -1e30f};
        for (size_t i = 0; i < g.pos.size(); i++)
            if (i % 3 < 2) mn[i % 3] = std::min(mn[i % 3], g.pos[i]), mx[i % 3] = std::max(mx[i % 3], g.pos[i]);
        for (size_t i = 0; i < g.pos.size(); i += 3) {
            int c[2];
            for (size_t k = 0; k < 2; k++) {
                c[k] = (int)std::lround((g.pos[i + k] - mn[k]) / (mx[k] - mn[k]) * 32.f);
                g.pos[i + k] = (f32)c[k] * 2048.f;
            }
            const bool peak = c[0] % 2 && c[1] % 2;
            g.pos[i + 2] = peak ? 1500.f : 0.f;
            peaks += peak;
        }
    }
    MeshOptions opt;
    opt.lod_blocks = true;
    MeshResult out;
    CHECK(build_mesh(nf, "meshes/terrain/tamriel/objects/tamriel.16.0.0.bto", opt, out, err));
    CHECK(validate_oskm(out.payload.data(), out.payload.size()).empty());
    auto h = (const OskMeshHeader *)out.payload.data();
    for (u32 v = 0; v < h->vertex_count; v++) {
        auto q = (const s16 *)(out.payload.data() + h->vertex_offset + v * h->vertex_stride);
        kept += q[2] * h->pos_scale[2] + h->pos_bias[2] > 1400.f;
    }
    CHECK(peaks == 256 && kept >= peaks);
    if (kept < peaks) std::fprintf(stderr, "%d of %d peaks kept\n", kept, peaks);
}

// v1.9: synthetic L4 BTO spanning negative cells, base and simplified levels, centroid ownership and bad tables.
static void test_lod_cells() {
    auto bytes = make_test_nif(33);
    NifFile nf;
    std::string err;
    CHECK(nif_parse(bytes.data(), bytes.size(), nf, err));
    for (auto &g : nf.geoms)
        for (size_t i = 0; i < g.pos.size(); i += 3) {
            g.pos[i] = -16384.f + g.pos[i] * 512.f;
            g.pos[i + 1] = -32768.f + g.pos[i + 1] * 512.f;
        }
    for (u32 levels : {0u, 2u}) {
        MeshOptions opt;
        opt.lod_blocks = true;
        opt.lod_levels = levels;
        MeshResult out;
        CHECK(build_mesh(nf, "meshes/terrain/tamriel/objects/tamriel.4.-4.-8.bto", opt, out, err));
        CHECK(validate_oskm(out.payload.data(), out.payload.size()).empty());
        auto h = (const OskMeshHeader *)out.payload.data();
        auto ct = osk_mesh_cell_table(h, (u32)out.payload.size());
        CHECK(ct != nullptr);
        if (!ct) continue;
        auto lt = (const OskMeshLodTable *)(out.payload.data() + h->reserved[0]);
        CHECK(levels ? lt->level_count > 0 : lt->level_count == 0);
        auto sm = (const OskSubmesh *)(out.payload.data() + h->submesh_offset);
        auto ib = (const u16 *)(out.payload.data() + h->index_offset);
        for (u32 l = 0; l <= lt->level_count; l++) for (u32 si = 0; si < h->submesh_count; si++) {
            auto a = ct[l * h->submesh_count + si].offsets;
            for (u32 c = 0; c < 16; c++) for (u32 t = a[c]; t < a[c + 1]; t += 3) {
                int xy[2];
                for (u32 k = 0; k < 2; k++) {
                    double sum = 0;
                    for (u32 v = 0; v < 3; v++) {
                        auto q = (const s16 *)(out.payload.data() + h->vertex_offset +
                                   (sm[si].vertex_first + ib[t + v]) * h->vertex_stride);
                        sum += q[k] * h->pos_scale[k] + h->pos_bias[k];
                    }
                    xy[k] = std::max(0, std::min(3, (int)std::floor(sum / (3. * 4096.) + (k ? 8. : 4.))));
                }
                CHECK(c == (u32)(xy[1] * 4 + xy[0]));
            }
        }
        // Alignment, monotonicity, parent boundaries and out-of-payload pointers are all rejected.
        auto bad = out.payload;
        auto bh = (OskMeshHeader *)bad.data();
        auto bt = (OskMeshLodTable *)(bad.data() + bh->reserved[0]);
        auto bc = (OskMeshCellRange *)(bad.data() + bt->reserved[0]);
        bc[0].offsets[1] = 1;
        CHECK(!osk_mesh_cell_table(bh, (u32)bad.size()));
        CHECK(!validate_oskm(bad.data(), bad.size()).empty());
        bt->reserved[0] = (u32)bad.size();
        CHECK(!osk_mesh_cell_table(bh, (u32)bad.size()));
        opt.lod_cell_ranges = false;
        MeshResult legacy;
        CHECK(build_mesh(nf, "meshes/terrain/tamriel/objects/tamriel.4.-4.-8.bto", opt, legacy, err));
        CHECK(!osk_mesh_cell_table((const OskMeshHeader *)legacy.payload.data(), (u32)legacy.payload.size()));
        CHECK(validate_oskm(legacy.payload.data(), legacy.payload.size()).empty());
        auto oldh = (const OskMeshHeader *)legacy.payload.data();
        CHECK(oldh->index_count == h->index_count && oldh->vertex_count == h->vertex_count);
        // Each cell-sorted level is an exact triangle permutation of the old level (including winding).
        auto oldlt = (oldh->flags & OSK_MESH_F_LODS) ? (const OskMeshLodTable *)(legacy.payload.data() + oldh->reserved[0]) : nullptr;
        CHECK((oldlt ? oldlt->level_count : 0u) == lt->level_count);
        auto oldib = (const u16 *)(legacy.payload.data() + oldh->index_offset);
        auto oldsm = (const OskSubmesh *)(legacy.payload.data() + oldh->submesh_offset);
        for (u32 l = 0; l <= lt->level_count; l++) for (u32 si = 0; si < h->submesh_count; si++) {
            auto a = ct[l * h->submesh_count + si].offsets;
            OskMeshLodRange oldrg = l ? ((const OskMeshLodRange *)(oldlt + 1))[(l - 1) * h->submesh_count + si] :
                                      OskMeshLodRange{oldsm[si].index_first, oldsm[si].index_count};
            std::vector<std::vector<u16>> before, after;
            for (u32 t = a[0]; t < a[16]; t += 3) after.push_back({ib[t], ib[t+1], ib[t+2]});
            for (u32 t = oldrg.index_first; t < oldrg.index_first + oldrg.index_count; t += 3)
                before.push_back({oldib[t], oldib[t+1], oldib[t+2]});
            std::sort(before.begin(), before.end()); std::sort(after.begin(), after.end());
            CHECK(before == after);
        }
    }
}

static void test_nif_and_mesh() {
    auto bytes = make_test_nif(0);
    NifFile nf;
    std::string err;
    CHECK(nif_parse(bytes.data(), bytes.size(), nf, err));
    if (!err.empty()) std::fprintf(stderr, "nif err: %s\n", err.c_str());
    CHECK(nf.version == 0x14020007 && nf.user_version == 12 && nf.bs_version == 83);
    CHECK(nf.geoms.size() == 2);
    CHECK(nf.stats.skinned_skipped == 1 && nf.stats.hidden_skipped == 1 && nf.stats.size_mismatch == 0);
    CHECK(nf.stats.block_types["BSXFlags"] == 1);
    if (nf.geoms.size() == 2) {
        const NifGeom &g = nf.geoms[0];
        CHECK(g.tris.size() == 6 && g.degenerate_dropped == 1);
        // vertex (10,0,0): scale 2, rot 90 about Z -> (0,20,0), + (100,0,0) -> (100,20,0)
        CHECK(std::fabs(g.pos[3] - 100) < 1e-4f && std::fabs(g.pos[4] - 20) < 1e-4f && std::fabs(g.pos[5]) < 1e-4f);
        // tangent (nif Bitangents = +X) rotated -> +Y
        CHECK(std::fabs(g.bitan[1] - 1) < 1e-4f);
        CHECK(g.mat.kind == NifMaterial::LIGHTING && g.mat.textures[1] == "textures\\architecture\\test\\wall_n.dds");
        CHECK(g.mat.uv_offset[0] == 0.25f && g.mat.uv_scale[1] == 3.f && g.mat.glossiness == 50.f);
        CHECK(g.mat.has_alpha_prop && g.mat.alpha_threshold == 128);
        const NifGeom &s = nf.geoms[1];
        CHECK(s.from_strips && s.tris.size() == 6);
        // strip winding: (0,1,2), (1,3,2)
        CHECK(s.tris[0] == 0 && s.tris[1] == 1 && s.tris[2] == 2 && s.tris[3] == 1 && s.tris[4] == 3 && s.tris[5] == 2);
    }
    MeshOptions opt;
    MeshResult mr;
    if (!build_mesh(nf, "meshes/architecture/test/wall.nif", opt, mr, err)) { CHECK(!"mesh build"); return; }
    CHECK(validate_oskm(mr.payload.data(), mr.payload.size()).empty());
    OskMeshHeader h;
    std::memcpy(&h, mr.payload.data(), sizeof h);
    CHECK(h.vertex_format == OSK_VF_STATIC_NM && h.vertex_stride == 24);
    CHECK(h.material_count == 2 && h.submesh_count == 2 && h.index_count == 12 && h.vertex_count == 8);
    CHECK(mr.textures.count("textures/architecture/test/wall.dds") && mr.textures.count("textures/architecture/test/floor.dds"));
    OskMaterial m0;
    std::memcpy(&m0, mr.payload.data() + h.material_offset, sizeof m0);
    CHECK(m0.diffuse_key == osk_path_key("textures/architecture/test/wall.dds"));
    CHECK(m0.normal_key == osk_path_key("textures/architecture/test/wall_n.dds"));
    CHECK((m0.flags & OSK_MAT_ALPHA_TEST) && (m0.flags & OSK_MAT_ALPHA_BLEND) && m0.alpha_ref == 128);
    CHECK(m0.blend_src == 6 && m0.blend_dst == 7);
    CHECK((m0.flags & OSK_MAT_VERTEX_COLOR) && (m0.flags & OSK_MAT_SPECULAR) && (m0.flags & OSK_MAT_NORMAL_MAP));
    CHECK(!(m0.flags & OSK_MAT_NO_ZWRITE) && m0.shader_class == OSK_SHADER_LIT_NM);
    CHECK(m0.uv_offset[1] == 0.5f && m0.specular[3] == 50.f);
    // dequantised positions within half a step of the source bounds; bounds contain all vertices
    for (u32 i = 0; i < h.vertex_count; i++) {
        s16 q[4];
        std::memcpy(q, mr.payload.data() + h.vertex_offset + i * 24, 8);
        for (int k = 0; k < 3; k++) {
            f32 p = q[k] * h.pos_scale[k] + h.pos_bias[k];
            CHECK(p >= h.bounds_min[k] - 1e-3f && p <= h.bounds_max[k] + 1e-3f);
        }
        u16 uv[2];
        std::memcpy(uv, mr.payload.data() + h.vertex_offset + i * 24 + 12, 4);
        CHECK(std::isfinite(f16_to_f32(uv[0])));
        s8 t[4];
        std::memcpy(t, mr.payload.data() + h.vertex_offset + i * 24 + 20, 4);
        CHECK(t[3] == 127 || t[3] == -127);
    }
    CHECK(mr.stats.quant_max_err <= std::max(h.pos_scale[0], std::max(h.pos_scale[1], h.pos_scale[2])) * 0.5f + 1e-5f);
    CHECK(std::fabs(h.bounds_min[0] - 0) < 1e-3f && std::fabs(h.bounds_max[0] - 100) < 1e-2f);
    // tangent of the transformed shape: source dP/du is +X, rotated 90 deg -> +Y; the strips geometry
    // (identity transform, uv = xy/10) has computed dP/du = +X.
    // big mesh: 300x300 grid strips -> 90000 vertices -> split into >= 2 submeshes, each <= 65535
    auto big = make_test_nif(200);
    NifFile nb;
    CHECK(nif_parse(big.data(), big.size(), nb, err));
    MeshResult mb;
    MeshOptions opt_noweld = opt;
    opt_noweld.weld = false;  // T-E6: the exact weld would merge the two shapes' identical grids below 65535 vertices
    if (!build_mesh(nb, "meshes/test/big.nif", opt_noweld, mb, err)) { CHECK(!"big mesh build"); return; }
    CHECK(validate_oskm(mb.payload.data(), mb.payload.size()).empty());
    OskMeshHeader hb;
    std::memcpy(&hb, mb.payload.data(), sizeof hb);
    CHECK(hb.submesh_count >= 2);
    CHECK(hb.index_count == 2u * 199u * 199u * 6u && hb.vertex_count >= 80000u);
    {  // T-E6: exact weld keeps every triangle, drops duplicate vertices; v1.5 LOD table on a large static mesh
        MeshResult mw;
        CHECK(build_mesh(nb, "meshes/test/big.nif", opt, mw, err));
        CHECK(validate_oskm(mw.payload.data(), mw.payload.size()).empty());
        OskMeshHeader hw;
        std::memcpy(&hw, mw.payload.data(), sizeof hw);
        CHECK(hw.index_count == hb.index_count && hw.vertex_count < hb.vertex_count && mw.stats.weld_removed > 0);
        CHECK((hw.flags & OSK_MESH_F_LODS) && hw.reserved[0] && mw.stats.lod_levels >= 1);
        if (hw.flags & OSK_MESH_F_LODS) {
            OskMeshLodTable lt;
            std::memcpy(&lt, mw.payload.data() + hw.reserved[0], sizeof lt);
            CHECK(lt.magic == OSK_MESH_LOD_MAGIC && lt.submesh_count == hw.submesh_count && lt.level_count >= 1);
            u64 l1 = 0;
            for (u32 si = 0; si < lt.submesh_count; si++) {
                OskMeshLodRange rg;
                std::memcpy(&rg, mw.payload.data() + hw.reserved[0] + sizeof lt + si * sizeof rg, sizeof rg);
                CHECK(rg.index_first >= hw.index_count);  // LOD indices follow the base indices
                l1 += rg.index_count;
            }
            CHECK(l1 > 0 && l1 < hw.index_count);
        }
        MeshOptions opt_nolod = opt;
        opt_nolod.lod_levels = 0;
        MeshResult mn;
        CHECK(build_mesh(nb, "meshes/test/big.nif", opt_nolod, mn, err));
        OskMeshHeader hn;
        std::memcpy(&hn, mn.payload.data(), sizeof hn);
        CHECK(!(hn.flags & OSK_MESH_F_LODS) && hn.reserved[0] == 0);
    }
    // LOD path -> OSK_SHADER_LOD; v1.3: normal map kept as model-space, mesh stays STATIC (no tangents)
    MeshResult ml;
    CHECK(build_mesh(nf, "meshes/terrain/tamriel/tamriel.4.0.0.btr", opt, ml, err));
    OskMeshHeader hl;
    std::memcpy(&hl, ml.payload.data(), sizeof hl);
    OskMaterial lm;
    std::memcpy(&lm, ml.payload.data() + hl.material_offset, sizeof lm);
    CHECK(hl.vertex_format == OSK_VF_STATIC && lm.shader_class == OSK_SHADER_LOD);
    CHECK(lm.normal_key == osk_path_key("textures/architecture/test/wall_n.dds"));
    CHECK((lm.flags & OSK_MAT_NORMAL_MAP) && (lm.flags & OSK_MAT_MODEL_SPACE_NORMALS));
    CHECK(ml.stats.lod_normal_maps_kept == 1 && ml.stats.lod_normal_maps_dropped == 0);
    // legacy option still drops them
    MeshOptions od = opt;
    od.lod_drop_normal_maps = true;
    MeshResult mld;
    CHECK(build_mesh(nf, "meshes/terrain/tamriel/tamriel.4.0.0.btr", od, mld, err));
    std::memcpy(&lm, mld.payload.data() + hl.material_offset, sizeof lm);
    CHECK(lm.normal_key == 0 && mld.stats.lod_normal_maps_dropped == 1);
    // T-LODSNOW: distant objects keep the key too (lodsnowpx_f needs it), but not the flags: no tangents
    MeshResult mlo;
    CHECK(build_mesh(nf, "meshes/terrain/tamriel/objects/tamriel.4.0.0.bto", opt, mlo, err));
    OskMeshHeader ho;
    std::memcpy(&ho, mlo.payload.data(), sizeof ho);
    std::memcpy(&lm, mlo.payload.data() + ho.material_offset, sizeof lm);
    CHECK(lm.normal_key == osk_path_key("textures/architecture/test/wall_n.dds"));
    CHECK(ho.vertex_format == OSK_VF_STATIC && !(lm.flags & (OSK_MAT_NORMAL_MAP | OSK_MAT_MODEL_SPACE_NORMALS)));
    // corrupt input: truncated NIF must fail cleanly
    NifFile bad;
    CHECK(!nif_parse(bytes.data(), bytes.size() / 2, bad, err));
}

// ---------------------------------------------------------------- contract v1.3 (B5)
static s32 add_effect_shader(NifBuilder &nb, u32 f1, u32 f2, const std::string &src, const std::string &grey) {
    W e;
    nb.net(e, "");
    e.u32_(f1); e.u32_(f2);
    e.f(0); e.f(0); e.f(1); e.f(1);
    e.sized(src);
    e.u8_(3);                      // clamp
    e.u8_(200); e.u8_(0); e.u8_(0); // lighting influence, env min lod, unknown
    e.f(1.f); e.f(0.342f); e.f(1.f); e.f(0.f);  // falloff start/stop angle, start/stop opacity
    e.f(1); e.f(0.5f); e.f(0.25f); e.f(0.75f);  // emissive rgba
    e.f(1.5f);                     // emissive multiple
    e.f(2048.f);                   // soft falloff depth
    e.sized(grey);
    return nb.add("BSEffectShaderProperty", e);
}

static s32 add_quad(NifBuilder &nb, const std::string &name, s32 shader, s32 alpha, s32 ctlr = -1, f32 x = 0) {
    std::vector<f32> pos = {x, 0, 0, x + 10, 0, 0, x, 10, 0, x + 10, 10, 0};
    W d;
    geom_data_common(d, pos, false, true);
    d.u16_(2); d.u32_(6); d.u8_(1);
    for (u16 t : {0, 1, 2, 2, 1, 3}) d.u16_(t);
    d.u16_(0);
    s32 db = nb.add("NiTriShapeData", d);
    const f32 zero[3] = {0, 0, 0};
    W ts;
    nb.net(ts, name);
    ts.b.resize(ts.b.size() - 4);
    ts.s32_(ctlr);
    ts.u32_(0x0E);
    for (int i = 0; i < 3; i++) ts.f(zero[i]);
    const f32 I[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    for (f32 v : I) ts.f(v);
    ts.f(1); ts.s32_(-1);
    ts.s32_(db); ts.s32_(-1); ts.u32_(0); ts.s32_(-1); ts.u8_(0); ts.s32_(shader); ts.s32_(alpha);
    return nb.add("NiTriShape", ts);
}

static s32 add_node(NifBuilder &nb, const std::string &type, const std::string &name, std::vector<s32> ch, s32 ctlr = -1) {
    W n;
    nb.net(n, name);
    n.b.resize(n.b.size() - 4);
    n.s32_(ctlr);
    n.u32_(0x0E);
    for (int i = 0; i < 3; i++) n.f(0);
    const f32 I[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    for (f32 v : I) n.f(v);
    n.f(1); n.s32_(-1);
    n.u32_((u32)ch.size());
    for (s32 c : ch) n.s32_(c);
    n.u32_(0);
    if (type == "NiBillboardNode") { // Billboard Mode (u16, since 10.1.0.0): 1 ROTATE_ABOUT_UP
        n.b.push_back(1);
        n.b.push_back(0);
    }
    return nb.add(type, n);
}

static s32 add_ctlr(NifBuilder &nb, const std::string &type, s32 next) {
    W c;
    c.s32_(next);  // NiTimeController::next (rest of the block is skipped via the size table)
    c.u16_(0); c.f(1); c.f(0); c.f(0); c.f(1); c.s32_(-1);
    return nb.add(type, c);
}

// Skyrim's scabbard is the root child named exactly "Scb" (through "FadeNode *" children), its whole subtree
// (004739e0): shapes under it count whatever their names; a shape merely named "Scb*" elsewhere does not.
static void test_scabbard_subtree() {
    NifBuilder nb;
    nb.blocks.push_back({nb.type_index("BSFadeNode"), {}});
    s32 lit = add_shader(nb, "textures\\weapons\\iron\\sword.dds", "", 0, SLSF2_ZBUFFER_WRITE);
    s32 blade = add_quad(nb, "IronSword", lit, -1);
    s32 sheath = add_quad(nb, "IronSwordSheath", lit, -1, -1, 20);           // no "scb" prefix, under Scb
    s32 deep = add_quad(nb, "Strap", lit, -1, -1, 40);
    s32 n_deep = add_node(nb, "NiNode", "StrapNode", {deep});
    s32 n_scb = add_node(nb, "NiNode", "SCB", {sheath, n_deep});
    s32 stray = add_quad(nb, "ScbDecor", lit, -1, -1, 60);                    // name prefix only: not the scabbard
    s32 n_other = add_node(nb, "NiNode", "Hilt", {add_node(nb, "NiNode", "Scb", {add_quad(nb, "Gem", lit, -1, -1, 80)})});
    W root;
    {
        std::vector<s32> ch = {blade, n_scb, stray, n_other};
        nb.net(root, "IronSword");
        root.u32_(0x0E);
        for (int i = 0; i < 3; i++) root.f(0);
        const f32 I[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
        for (f32 v : I) root.f(v);
        root.f(1); root.s32_(-1);
        root.u32_((u32)ch.size());
        for (s32 c : ch) root.s32_(c);
        root.u32_(0);
    }
    nb.blocks[0].data = root.b;
    std::vector<u8> bytes = nb.finish(0);
    NifFile nf;
    std::string err;
    CHECK(nif_parse(bytes.data(), bytes.size(), nf, err));
    CHECK(nf.geoms.size() == 5);
    for (const NifGeom &g : nf.geoms) {
        const bool want = g.name == "IronSwordSheath" || g.name == "Strap";  // "Gem": an "Scb" deeper than the root's children
        if (g.scabbard != want) std::fprintf(stderr, "  scabbard flag wrong on %s\n", g.name.c_str());
        CHECK(g.scabbard == want);
    }
    MeshOptions opt;
    opt.lod_levels = 0;
    MeshResult mr;
    CHECK(build_mesh(nf, "meshes/weapons/iron/longsword.nif", opt, mr, err));
    int scb_subs = 0;
    for (u8 b : mr.sub_scabbard) scb_subs += b != 0;
    CHECK(scb_subs == 1);                // sheath + strap share the material: one scabbard batch
    CHECK(mr.sub_scabbard.size() >= 2);  // blade, stray and gem elsewhere (plus the weapon's blood shell)
}

static void test_v13_materials() {
    NifBuilder nb;
    nb.blocks.push_back({nb.type_index("BSFadeNode"), {}});
    // 1) refraction-only lighting shape (diffuse == normal, SLSF1 Refraction) with soft + rim lighting
    s32 refr = add_shader(nb, "textures\\effects\\vaportilenormal_n.dds", "textures\\effects\\vaportilenormal_n.dds",
                          SLSF1_REFRACTION, SLSF2_ZBUFFER_WRITE | SLSF2_SOFT_LIGHTING | SLSF2_RIM_LIGHTING);
    s32 s_refr = add_quad(nb, "Heat", refr, -1);
    // 2) EditorMarker node with an untextured effect shape (dropped)
    s32 em_sh = add_effect_shader(nb, 0x80000000u, 0x21, "", "");
    s32 s_em = add_quad(nb, "Preview", em_sh, -1);
    s32 n_em = add_node(nb, "NiNode", "EditorMarker", {s_em});
    // 3) cloud-like effect: falloff, soft effect, palette alpha, effect lighting; shader has a controller
    s32 fx = add_effect_shader(nb, SLSF1_USE_FALLOFF | SLSF1_SOFT_EFFECT | SLSF1_GREYSCALE_TO_PALETTE_ALPHA |
                                       SLSF1_VERTEX_ALPHA, SLSF2_EFFECT_LIGHTING | SLSF2_VERTEX_COLORS,
                               "textures\\sky\\skyrimcloudsheet01.dds", "textures\\sky\\skyrimcloudlut.dds");
    {  // give the effect shader a controller (NiObjectNET controller ref at +8 after name + 0 extra)
        s32 c = add_ctlr(nb, "BSEffectShaderPropertyFloatController", -1);
        std::memcpy(nb.blocks[(size_t)fx].data.data() + 8, &c, 4);
    }
    s32 s_fx = add_quad(nb, "Cloud", fx, -1, -1, 20);
    // 4) a node animated by its own NiTransformController -> ANIMATED; 5) a node under a sequence manager only
    s32 lit = add_shader(nb, "textures\\clutter\\test\\bird.dds", "", 0, SLSF2_ZBUFFER_WRITE);
    s32 s_anim = add_quad(nb, "Bird", lit, -1, -1, 40);
    s32 n_anim = add_node(nb, "NiNode", "BirdNode", {s_anim}, add_ctlr(nb, "NiTransformController", -1));
    s32 lit2 = add_shader(nb, "textures\\clutter\\test\\door.dds", "", 0, SLSF2_ZBUFFER_WRITE);
    s32 s_door = add_quad(nb, "Door", lit2, -1, -1, 60);
    s32 mgr = add_ctlr(nb, "NiControllerManager", add_ctlr(nb, "NiMultiTargetTransformController", -1));
    s32 n_door = add_node(nb, "NiNode", "DoorNode", {s_door}, mgr);
    s32 n_bb = add_node(nb, "NiBillboardNode", "BB", {add_quad(nb, "Card", lit2, -1, -1, 80)});
    W root;
    {
        std::vector<s32> ch = {s_refr, n_em, s_fx, n_anim, n_door, n_bb};
        W tmp;
        nb.net(tmp, "Root");
        tmp.u32_(0x0E);
        for (int i = 0; i < 3; i++) tmp.f(0);
        const f32 I[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
        for (f32 v : I) tmp.f(v);
        tmp.f(1); tmp.s32_(-1);
        tmp.u32_((u32)ch.size());
        for (s32 c : ch) tmp.s32_(c);
        tmp.u32_(0);
        root = tmp;
    }
    nb.blocks[0].data = root.b;
    std::vector<u8> bytes = nb.finish(0);
    NifFile nf;
    std::string err;
    CHECK(nif_parse(bytes.data(), bytes.size(), nf, err));
    if (!err.empty()) std::fprintf(stderr, "  nif err: %s\n", err.c_str());
    CHECK(nf.stats.size_mismatch == 0);
    CHECK(nf.geoms.size() == 6);
    CHECK(nf.stats.editor_markers == 1);
    MeshOptions opt;
    MeshResult mr;
    CHECK(build_mesh(nf, "meshes/test/v13.nif", opt, mr, err));
    CHECK(validate_oskm(mr.payload.data(), mr.payload.size()).empty());
    CHECK(mr.stats.skipped_editor_markers == 1);
    OskMeshHeader h;
    std::memcpy(&h, mr.payload.data(), sizeof h);
    std::vector<OskMaterial> mats(h.material_count);
    std::memcpy(mats.data(), mr.payload.data() + h.material_offset, sizeof(OskMaterial) * mats.size());
    std::vector<OskSubmesh> subs(h.submesh_count);
    std::memcpy(subs.data(), mr.payload.data() + h.submesh_offset, sizeof(OskSubmesh) * subs.size());
    CHECK(h.submesh_count == 5);  // refraction, cloud, bird, door, billboard card (editor marker dropped)
    int seen = 0;
    for (const OskSubmesh &sm : subs) {
        const OskMaterial &m = mats[sm.material];
        if (m.flags & OSK_MAT_REFRACTION) {
            seen |= 1;
            CHECK(!(sm.flags & (OSK_SUBMESH_ANIMATED | OSK_SUBMESH_BILLBOARD)));
            CHECK((m.flags & OSK_MAT_SOFT_LIGHT) && (m.flags & OSK_MAT_RIM_LIGHT));
            CHECK(std::fabs(f16_to_f32(m.param_h[0]) - 0.3f) < 1e-3f && std::fabs(f16_to_f32(m.param_h[1]) - 2.f) < 1e-3f);
            CHECK(std::fabs(m.env_scale - 1.f) < 1e-6f);  // refraction strength (add_shader writes 1)
        } else if (m.flags & OSK_MAT_EFFECT) {
            seen |= 2;
            CHECK(m.flags & OSK_MAT_EFFECT_FALLOFF);
            CHECK(std::fabs(m.specular[0] - 1.f) < 1e-6f && std::fabs(m.specular[1] - 0.342f) < 1e-6f);
            CHECK(std::fabs(m.specular[2] - 1.f) < 1e-6f && std::fabs(m.specular[3] - 0.f) < 1e-6f);
            CHECK((m.flags & OSK_MAT_SOFT_EFFECT) && std::fabs(f16_to_f32(m.param_h[0]) - 2048.f) < 1e-3f);
            CHECK((m.flags & OSK_MAT_EFFECT_LIT) && m.effect_lighting == 200);
            CHECK((m.flags & OSK_MAT_PALETTE_ALPHA) && !(m.flags & OSK_MAT_PALETTE_COLOR));
            CHECK(m.env_mask_key == osk_path_key("textures/sky/skyrimcloudlut.dds"));
            CHECK(m.diffuse_key == osk_path_key("textures/sky/skyrimcloudsheet01.dds"));
            CHECK(m.flags & OSK_MAT_SHADER_ANIM);
            CHECK(std::fabs(m.alpha - 0.75f) < 1e-6f);
        } else if (m.diffuse_key == osk_path_key("textures/clutter/test/bird.dds")) {
            seen |= 4;
            CHECK(sm.flags == OSK_SUBMESH_ANIMATED);
        } else if (sm.flags & OSK_SUBMESH_BILLBOARD) {
            seen |= 8;
            u32 nbb = 0; // issue #4: the billboard table names it, about-up (NIF mode 1), pivot at the node
            const OskMeshBillboard *bb = osk_mesh_billboards((const OskMeshHeader *)mr.payload.data(), (u32)mr.payload.size(), &nbb);
            CHECK(bb && nbb == 1 && bb[0].submesh == (u16)(&sm - subs.data()) && bb[0].mode == OSK_BILLBOARD_UP && bb[0].nif_mode == 1);
        } else if (m.diffuse_key == osk_path_key("textures/clutter/test/door.dds")) {
            seen |= 16;
            CHECK(sm.flags == 0);  // sequence manager only: not ANIMATED
        }
    }
    CHECK(seen == 31);
    CHECK(mr.textures.count("textures/sky/skyrimcloudlut.dds") == 1);
    // a NIF whose only shape is an EditorMarker -> "no renderable geometry" (osk-mesh lists it in meshes_nonrender.txt)
    NifFile only = nf;
    only.geoms.erase(std::remove_if(only.geoms.begin(), only.geoms.end(), [](const NifGeom &g) { return !g.editor_marker; }),
                     only.geoms.end());
    MeshResult mo;
    CHECK(!build_mesh(only, "meshes/test/marker.nif", opt, mo, err) && err == "no renderable geometry");

    // sky: BSSkyShaderProperty shapes "01_x" / "02_y" with the same shader -> two cloud-layer submeshes
    NifBuilder sb;
    sb.blocks.push_back({sb.type_index("NiNode"), {}});
    W sky;
    sb.net(sky, "");
    sky.u32_(0x80000000u); sky.u32_(SLSF2_ZBUFFER_WRITE | SLSF2_VERTEX_COLORS);
    sky.f(0); sky.f(0); sky.f(1); sky.f(1);
    sky.sized("textures\\sky\\skyrimclouds01.dds");
    sky.u32_(3);
    s32 skysh = sb.add("BSSkyShaderProperty", sky);
    s32 c1 = add_quad(sb, "01_CDUpper", skysh, -1), c2 = add_quad(sb, "02_CDUpper_E", skysh, -1, -1, 20);
    W sr;
    {
        sb.net(sr, "Clouds.nif");
        sr.u32_(0x0E);
        for (int i = 0; i < 3; i++) sr.f(0);
        const f32 I[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
        for (f32 v : I) sr.f(v);
        sr.f(1); sr.s32_(-1);
        sr.u32_(2); sr.s32_(c1); sr.s32_(c2); sr.u32_(0);
    }
    sb.blocks[0].data = sr.b;
    std::vector<u8> sbytes = sb.finish(0);
    NifFile snf;
    CHECK(nif_parse(sbytes.data(), sbytes.size(), snf, err));
    CHECK(snf.stats.size_mismatch == 0);
    MeshResult smr;
    CHECK(build_mesh(snf, "meshes/sky/clouds.nif", opt, smr, err));
    OskMeshHeader shh;
    std::memcpy(&shh, smr.payload.data(), sizeof shh);
    CHECK(shh.submesh_count == 2 && shh.material_count == 2);
    for (u32 i = 0; i < shh.material_count; i++) {
        OskMaterial m;
        std::memcpy(&m, smr.payload.data() + shh.material_offset + i * sizeof m, sizeof m);
        CHECK(m.shader_class == OSK_SHADER_SKY && (m.flags & OSK_MAT_SKY) && (m.flags & OSK_MAT_NO_ZWRITE));
        CHECK(m.sky_object == 3 && m.sky_layer == i);
        CHECK(m.diffuse_key == osk_path_key("textures/sky/skyrimclouds01.dds"));
        CHECK(m.flags & OSK_MAT_VERTEX_COLOR);
    }

    // LOD objects atlas cap
    TexOptions to;
    CHECK(is_lod_objects_atlas("textures/terrain/tamriel/objects/tamriel.objects.dds"));
    CHECK(is_lod_objects_atlas("textures/terrain/tamriel/objects/tamriel.objects_n.dds"));
    CHECK(!is_lod_objects_atlas("textures/terrain/tamriel/tamriel.4.0.0.dds"));
    CHECK(tex_cap_for("textures/terrain/tamriel/objects/tamriel.objects.dds", OSK_TEXCLASS_LOD, to) >= 1024);
    CHECK(tex_cap_for("textures/terrain/tamriel/objects/tamriel.objects_n.dds", OSK_TEXCLASS_NORMAL, to) >= 1024);
    CHECK(tex_cap_for("textures/terrain/tamriel/tamriel.4.0.0.dds", OSK_TEXCLASS_LOD, to) == to.cap[OSK_TEXCLASS_LOD]);
}

// Shapes without a BS*ShaderProperty are never drawn by Skyrim (waterfall "CurrentPlane" havok helpers rendered as
// white quads before); in .btr/.bto files they are the flat LOD water planes and must stay.
static void test_shape_classes() {
    NifGeom g;
    CHECK(classify_shape(g) == ShapeClass::SkipNoShader);
    CHECK(classify_shape(g, true) == ShapeClass::Render);
    g.mat.shader_block = "BSEffectShaderProperty";
    CHECK(classify_shape(g) == ShapeClass::Render);
    g.editor_marker = true;
    CHECK(classify_shape(g, true) == ShapeClass::SkipEditorMarker);
}

// T-CHARS [v1.6]: BSLightingShaderProperty type-specific trailing fields (nif.xml) + actor materials.
static s32 add_typed_shader(NifBuilder &nb, u32 type, const std::vector<std::string> &tex, u32 f1, u32 f2,
                            const std::vector<f32> &trailing) {
    W ts;
    ts.u32_(9);
    for (int i = 0; i < 9; i++) ts.sized(i < (int)tex.size() ? tex[(size_t)i] : "");
    s32 tsb = nb.add("BSShaderTextureSet", ts);
    W sp;
    sp.u32_(type);
    nb.net(sp, "");
    sp.u32_(f1); sp.u32_(f2);
    sp.f(0); sp.f(0); sp.f(1); sp.f(1);
    sp.s32_(tsb);
    sp.f(0); sp.f(0); sp.f(0); sp.f(1);
    sp.u32_(3);
    sp.f(1); sp.f(0); sp.f(30); sp.f(1); sp.f(1); sp.f(1); sp.f(3); sp.f(0.4f); sp.f(2);
    for (f32 v : trailing) sp.f(v);
    return nb.add("BSLightingShaderProperty", sp);
}

static void test_actor_materials() {
    NifBuilder nb;
    nb.blocks.push_back({nb.type_index("BSFadeNode"), {}});
    const u32 msn = 1u << 12, vc = SLSF2_VERTEX_COLORS | SLSF2_ZBUFFER_WRITE;
    s32 hair = add_typed_shader(nb, 6, {"textures\\actors\\character\\hair\\hairlong.dds", "textures\\actors\\character\\hair\\hairlong_n.dds"},
                                0, vc, {0.549f, 0.588f, 0.667f});
    s32 skin = add_typed_shader(nb, 5, {"textures\\actors\\character\\female\\femalebody_1.dds", "textures\\actors\\character\\female\\femalebody_1_msn.dds"},
                                msn, vc, {1.f, 1.f, 1.f});
    s32 face = add_typed_shader(nb, 4, {"Actors\\Character\\Female\\FemaleHead.dds", "Actors\\Character\\FemaleOld\\FemaleHead_msn.dds",
                                        "Actors\\Character\\Female\\FemaleHead_sk.dds", "Actors\\Character\\Male\\BlankDetailmap.dds", "", "",
                                        "data\\Textures\\Actors\\Character\\FaceGenData\\FaceTint\\Skyrim.esm\\00035533.dds"},
                                msn, vc, {});
    s32 face_plain = add_typed_shader(nb, 4, {"textures\\actors\\character\\male\\malehead.dds", "textures\\actors\\character\\male\\malehead_msn.dds"},
                                      msn, vc, {});
    s32 eye = add_typed_shader(nb, 16, {"textures\\actors\\character\\eyes\\eyebrown.dds", "textures\\actors\\character\\eyes\\eyebrown_n.dds"},
                               0, vc, {1.3f, 1, 2, 3, 4, 5, 6});
    s32 envs = add_typed_shader(nb, 1, {"textures\\x\\metal.dds"}, 0, vc, {0.75f});
    s32 plx = add_typed_shader(nb, 7, {"textures\\x\\wall.dds"}, 0, vc, {4.f, 0.05f});
    s32 mlp = add_typed_shader(nb, 11, {"textures\\x\\ice.dds"}, 0, vc, {0.1f, 0.2f, 3.f, 4.f, 0.5f});
    s32 snow = add_typed_shader(nb, 14, {"textures\\x\\snow.dds"}, 0, vc, {1, 2, 3, 4});
    std::vector<s32> shaders = {hair, skin, face, face_plain, eye, envs, plx, mlp, snow};
    std::vector<s32> ch;
    for (size_t i = 0; i < shaders.size(); i++) ch.push_back(add_quad(nb, "S" + std::to_string(i), shaders[i], -1, -1, 20.f * (f32)i));
    W root;
    nb.net(root, "Root");
    root.u32_(0x0E);
    for (int i = 0; i < 3; i++) root.f(0);
    const f32 I[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    for (f32 v : I) root.f(v);
    root.f(1); root.s32_(-1);
    root.u32_((u32)ch.size());
    for (s32 c : ch) root.s32_(c);
    root.u32_(0);
    nb.blocks[0].data = root.b;
    std::vector<u8> bytes = nb.finish(0);
    NifFile nf;
    std::string err;
    CHECK(nif_parse(bytes.data(), bytes.size(), nf, err));
    CHECK(nf.stats.size_mismatch == 0);  // every trailing field consumed
    CHECK(nf.geoms.size() == shaders.size());
    if (nf.geoms.size() != shaders.size()) return;
    const NifMaterial &mh = nf.geoms[0].mat, &ms = nf.geoms[1].mat, &me = nf.geoms[4].mat;
    CHECK(mh.has_tint && std::fabs(mh.tint_color[1] - 0.588f) < 1e-6f);
    CHECK(ms.has_tint && std::fabs(ms.tint_color[2] - 1.f) < 1e-6f);
    CHECK(!nf.geoms[2].mat.has_tint);
    CHECK(std::fabs(me.env_scale - 1.3f) < 1e-6f && me.eye_center[0] == 1.f && me.eye_center[5] == 6.f);
    CHECK(std::fabs(nf.geoms[5].mat.env_scale - 0.75f) < 1e-6f);
    CHECK(nf.geoms[6].mat.parallax[0] == 4.f && std::fabs(nf.geoms[6].mat.parallax[1] - 0.05f) < 1e-6f);
    CHECK(nf.geoms[7].mat.parallax[3] == 4.f && std::fabs(nf.geoms[7].mat.env_scale - 0.5f) < 1e-6f);
    CHECK(nf.geoms[8].mat.sparkle[3] == 4.f);
    // materials
    MeshOptions o;
    MeshStats st;
    std::vector<std::string> tex;
    OskMaterial h = build_material(mh, true, false, o, tex, st);
    CHECK(h.shader_class == OSK_SHADER_HAIR && h.effect_lighting == 70 && h.sky_object == 75 && h.sky_layer == 85);
    f32 rgb[3];
    osk_material_tint(&h, rgb);
    CHECK(std::fabs(rgb[0] - 70.f / 128.f) < 1e-6f);
    OskMaterial sk = build_material(ms, true, false, o, tex, st);
    CHECK(sk.shader_class == OSK_SHADER_SKIN && sk.effect_lighting == 128 && (sk.flags & OSK_MAT_MODEL_SPACE_NORMALS));
    tex.clear();
    OskMaterial f = build_material(nf.geoms[2].mat, true, false, o, tex, st);
    CHECK(f.shader_class == OSK_SHADER_FACEGEN && (f.flags & OSK_MAT_MODEL_SPACE_NORMALS) && !(f.flags & OSK_MAT_GLOW));
    CHECK(f.glow_key == osk_path_key("textures/actors/character/facegendata/facetint/skyrim.esm/00035533.dds"));
    CHECK(f.env_key == osk_path_key("textures/actors/character/male/blankdetailmap.dds"));
    CHECK(std::count(tex.begin(), tex.end(), "textures/actors/character/facegendata/facetint/skyrim.esm/00035533.dds") == 1);
    CHECK(st.facegen_materials == 1);
    osk_material_tint(&f, rgb);
    CHECK(rgb[0] == 1.f && rgb[2] == 1.f);  // FACEGEN: no tint bytes
    OskMaterial fp = build_material(nf.geoms[3].mat, true, false, o, tex, st);
    CHECK(fp.shader_class == OSK_SHADER_LIT_NM && fp.glow_key == 0);  // type 4 without a tint texture
    OskMaterial e = build_material(me, true, false, o, tex, st);
    CHECK(e.shader_class == OSK_SHADER_LIT_NM && e.effect_lighting == 0);
}

// T-CHARS2 [v1.8]: skin subsurface + specular texture key, eye env class, osk-tex derived texture.
static std::vector<u8> solid_dxt1(u32 w, u32 h, u16 c565) {
    std::vector<u8> d = make_dds_bc(OSK_FOURCC('D', 'X', 'T', '1'), w, h, 1, 8);
    for (size_t o = 128; o + 8 <= d.size(); o += 8) {  // c0 = colour, c1 = 0, every index 0
        d[o] = (u8)(c565 & 0xFF); d[o + 1] = (u8)(c565 >> 8);
        d[o + 2] = d[o + 3] = 0;
        d[o + 4] = d[o + 5] = d[o + 6] = d[o + 7] = 0;
    }
    return d;
}

static void test_skin_subsurface() {
    NifBuilder nb;
    nb.blocks.push_back({nb.type_index("BSFadeNode"), {}});
    const u32 msn = 1u << 12, spec = SLSF1_SPECULAR, vc = SLSF2_VERTEX_COLORS | SLSF2_ZBUFFER_WRITE;
    const u32 soft = SLSF2_SOFT_LIGHTING;
    std::vector<std::string> head = {"Actors\\Character\\Female\\FemaleHead.dds", "Actors\\Character\\FemaleOld\\FemaleHead_msn.dds",
                                     "Actors\\Character\\Female\\FemaleHead_sk.dds", "Actors\\Character\\Male\\BlankDetailmap.dds", "", "",
                                     "data\\Textures\\Actors\\Character\\FaceGenData\\FaceTint\\Skyrim.esm\\00035533.dds",
                                     "textures\\actors\\character\\female\\FemaleHead_S.dds"};
    s32 face = add_typed_shader(nb, 4, head, msn | spec, vc | soft, {});
    s32 body = add_typed_shader(nb, 5, {"textures\\actors\\character\\female\\femalebody_1.dds", "textures\\actors\\character\\female\\femalebody_1_msn.dds",
                                        "textures\\actors\\character\\female\\femalebody_1_sk.dds", "", "", "", "",
                                        "textures\\actors\\character\\female\\femalebody_1_s.dds"},
                                msn | spec, vc | soft, {1.f, 1.f, 1.f});
    s32 nosoft = add_typed_shader(nb, 5, {"textures\\x\\b.dds", "textures\\x\\b_n.dds", "textures\\x\\b_sk.dds"}, spec, vc, {1.f, 1.f, 1.f});
    s32 eye = add_typed_shader(nb, 16, {"Actors\\Character\\Eyes\\EyeHazelBrown.dds", "textures\\actors\\character\\eyes\\EyeBrown_n.dds",
                                        "textures\\actors\\character\\eyes\\EyeBrown_sk.dds", "", "textures\\cubemaps\\EyeCubeMap.dds",
                                        "textures\\actors\\character\\eyes\\EyeEnvironmentMask_M.dds"},
                               spec | SLSF1_EYE_ENVMAP, vc | soft, {1.3f, 1, 2, 3, 4, 5, 6});
    // vanilla hands: MSN + specular, slot 7 empty (the TXST supplies _S in game) -> the _sk sibling
    s32 hand = add_typed_shader(nb, 5, {"textures\\actors\\character\\female\\FemaleHands_1.dds",
                                        "textures\\actors\\character\\female\\FemaleHands_1_msn.dds",
                                        "textures\\actors\\character\\female\\FemaleHands_1_sk.dds"},
                                msn | spec, vc | soft, {1.f, 1.f, 1.f});
    std::vector<s32> shaders = {face, body, nosoft, eye, hand};
    std::vector<s32> ch;
    for (size_t i = 0; i < shaders.size(); i++) ch.push_back(add_quad(nb, "S" + std::to_string(i), shaders[i], -1, -1, 20.f * (f32)i));
    W root;
    nb.net(root, "Root");
    root.u32_(0x0E);
    for (int i = 0; i < 3; i++) root.f(0);
    const f32 I[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    for (f32 v : I) root.f(v);
    root.f(1); root.s32_(-1);
    root.u32_((u32)ch.size());
    for (s32 c : ch) root.s32_(c);
    root.u32_(0);
    nb.blocks[0].data = root.b;
    std::vector<u8> bytes = nb.finish(0);
    NifFile nf;
    std::string err;
    CHECK(nif_parse(bytes.data(), bytes.size(), nf, err));
    CHECK(nf.geoms.size() == shaders.size());
    if (nf.geoms.size() != shaders.size()) return;
    MeshOptions o;
    MeshStats st;
    std::vector<std::string> tex;
    OskMaterial f = build_material(nf.geoms[0].mat, true, false, o, tex, st);
    const std::string fv = "textures/actors/character/female/femalehead_sk.dds|textures/actors/character/female/femalehead_s.dds";
    CHECK(f.shader_class == OSK_SHADER_FACEGEN && (f.flags & OSK_MAT_SUBSURFACE) && (f.flags & OSK_MAT_SOFT_LIGHT));
    CHECK(f.env_mask_key == osk_path_key(fv.c_str()) && std::count(tex.begin(), tex.end(), fv) == 1);
    CHECK(f.glow_key == osk_path_key("textures/actors/character/facegendata/facetint/skyrim.esm/00035533.dds"));
    CHECK(is_subspec_path(fv) && !is_subspec_path("textures/actors/character/female/femalehead_sk.dds"));
    OskMaterial b = build_material(nf.geoms[1].mat, true, false, o, tex, st);
    CHECK(b.shader_class == OSK_SHADER_SKIN && (b.flags & OSK_MAT_SUBSURFACE) &&
          b.env_mask_key == osk_path_key("textures/actors/character/female/femalebody_1_sk.dds|"
                                         "textures/actors/character/female/femalebody_1_s.dds"));
    OskMaterial n = build_material(nf.geoms[2].mat, true, false, o, tex, st);  // no soft light, no MSN: nothing to add
    CHECK(n.shader_class == OSK_SHADER_SKIN && !(n.flags & OSK_MAT_SUBSURFACE) && n.env_mask_key == 0);
    OskMaterial e = build_material(nf.geoms[3].mat, true, false, o, tex, st);
    CHECK(e.shader_class == OSK_SHADER_EYE && (e.flags & OSK_MAT_ENV_MAP) && std::fabs(e.env_scale - 1.3f) < 1e-6f);
    CHECK(e.env_key == osk_path_key("textures/cubemaps/eyecubemap.dds") &&
          e.env_mask_key == osk_path_key("textures/actors/character/eyes/eyeenvironmentmask_m.dds"));
    OskMaterial hd = build_material(nf.geoms[4].mat, true, false, o, tex, st);
    CHECK(hd.shader_class == OSK_SHADER_SKIN && (hd.flags & OSK_MAT_SUBSURFACE) &&
          hd.env_mask_key == osk_path_key("textures/actors/character/female/femalehands_1_sk.dds|"
                                          "textures/actors/character/female/femalehands_1_s.dds"));
    CHECK(subspec_sibling_s("textures/a/b_sk.dds") == "textures/a/b_s.dds" && subspec_sibling_s("textures/a/b.dds").empty());
    CHECK(st.subsurface_materials == 3 && st.eye_materials == 1);
    // --no-subsurface: the pre-v1.8 materials
    o.skin_subsurface = false;
    OskMaterial f0 = build_material(nf.geoms[0].mat, true, false, o, tex, st);
    OskMaterial e0 = build_material(nf.geoms[3].mat, true, false, o, tex, st);
    CHECK(!(f0.flags & OSK_MAT_SUBSURFACE) && f0.env_mask_key == 0 && e0.shader_class == OSK_SHADER_LIT_NM);
    // derived texture: _sk 8x8 red-ish (565 0xF800 = 255,0,0), _s 16x16 grey (0x8410 = 131,129,131) -> 16x16 RGBA8,
    // rgb = sk (replicated up), a = s red
    std::vector<u8> sk = solid_dxt1(8, 8, 0xF800), sp = solid_dxt1(16, 16, 0x8410), dds;
    CHECK(build_subspec_dds(sk.data(), sk.size(), sp.data(), sp.size(), 256, dds, err));
    u32 w = 0, h = 0;
    std::vector<u8> px;
    CHECK(dds_decode_rgba(dds.data(), dds.size(), w, h, px, err) && w == 16 && h == 16);
    CHECK(px.size() == 16 * 16 * 4 && px[0] == 255 && px[1] == 0 && px[2] == 0 && px[3] == 131);
    CHECK(px[(15 * 16 + 15) * 4 + 0] == 255 && px[(15 * 16 + 15) * 4 + 3] == 131);
    // only _s: rgb black (no soft light), cap halves 16 -> 8
    CHECK(build_subspec_dds(nullptr, 0, sp.data(), sp.size(), 8, dds, err));
    CHECK(dds_decode_rgba(dds.data(), dds.size(), w, h, px, err) && w == 8 && px[0] == 0 && px[3] == 131);
    // only _sk: alpha 0 (no _s map, no specular)
    CHECK(build_subspec_dds(sk.data(), sk.size(), nullptr, 0, 256, dds, err));
    CHECK(dds_decode_rgba(dds.data(), dds.size(), w, h, px, err) && w == 8 && px[0] == 255 && px[3] == 0);
    // through convert_dds: RGBA8 swizzled with a full box-filtered chain, hero class
    TexOptions to;
    TexResult tr;
    CHECK(build_subspec_dds(sk.data(), sk.size(), sp.data(), sp.size(), 256, dds, err));
    CHECK(convert_dds(dds.data(), dds.size(), fv, to, tr, err));
    CHECK(tr.hdr.format == OSK_TEX_RGBA8 && tr.hdr.width == 16 && tr.hdr.mip_count == 5 &&
          tr.hdr.tex_class == OSK_TEXCLASS_HERO && (tr.hdr.flags & OSK_TEXF_HAS_ALPHA));
}

int main() {
    test_util();
    test_bsa();
    test_optional_archives();
    test_swizzle();
    test_texture();
    test_nif_and_mesh();
    test_lod_cells();
    test_far_block_cliffs();
    test_v13_materials();
    test_scabbard_subtree();
    test_shape_classes();
    test_actor_materials();
    test_skin_subsurface();
    if (g_fail) {
        std::fprintf(stderr, "%d check(s) failed\n", g_fail);
        return 1;
    }
    std::printf("oskc_assets: all tests passed\n");
    return 0;
}
