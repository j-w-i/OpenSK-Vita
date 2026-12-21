// T-CHARGEN host test on the real converted data (built from the user's own Skyrim install by osk-chargen and
// `osk-hud bake-racemenu`; never committed). Skipped when absent: OSK_CHARGEN_DIR, default ~/OpenSK-Vita-data-chargen
// (chargen.osk, racemenu.osk). Checks the index (10 playable races), every race / sex default look builds its meshes
// through osk_res_mesh_from_memory, sliders really move vertices, presets apply, the look survives a save round trip,
// and the race menu (engine/ui/racemenu) navigates and lays out. With OSK_RM_PREVIEW=<dir>, writes the menu layout
// composited over grey as PPMs into that (scratch) directory.
#include "asset_mock_gpu.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <string>

#include "asset/pak.h"
#include "asset/stream.h"
#include "chargen/chargen.h"
extern "C" {
#include "platform/file.h"
#include "platform/thread.h"
}
#include "hud/hud.h"
#include "ui/racemenu.h"
#include <osk/hud.h>
#include <osk/mesh.h>

static std::vector<u8> read_file(const std::string &p) {
    std::vector<u8> d;
    FILE *f = std::fopen(p.c_str(), "rb");
    if (!f) return d;
    std::fseek(f, 0, SEEK_END);
    d.resize((size_t)std::ftell(f));
    std::fseek(f, 0, SEEK_SET);
    if (std::fread(d.data(), 1, d.size(), f) != d.size()) d.clear();
    std::fclose(f);
    return d;
}

static double now_ms() {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

static void composite(const u8 *file, const OskHudList *l, std::vector<float> &img) {
    const OskHudFile *h = (const OskHudFile *)file;
    const OskHudImage *ims = (const OskHudImage *)(file + h->images_off);
    /* app order: rects first, then quads */
    for (u32 i = 0; i < l->rect_count; i++) {
        const OskHudRect *r = &l->rects[i];
        float a = (r->rgba >> 24) / 255.f;
        for (int y = r->y; y < r->y + r->h; y++)
            for (int x = r->x; x < r->x + r->w; x++) {
                if (x < 0 || y < 0 || x >= 960 || y >= 544) continue;
                float *d = &img[((size_t)y * 960 + x) * 3];
                for (int k = 0; k < 3; k++) d[k] = ((r->rgba >> (8 * k)) & 255) / 255.f * a + d[k] * (1.f - a);
            }
    }
    for (u32 i = 0; i < l->quad_count; i++) {
        const OskHudQuad *q = &l->quads[i];
        if (q->image >= h->image_count) continue;
        const OskHudImage *im = &ims[q->image];
        const u8 *px = file + im->data_off;
        float mod[4] = {(q->rgba & 255) / 255.f, ((q->rgba >> 8) & 255) / 255.f, ((q->rgba >> 16) & 255) / 255.f,
                        (q->rgba >> 24) / 255.f};
        for (int y = (int)std::floor(q->y); y < (int)std::ceil(q->y + q->h); y++)
            for (int x = (int)std::floor(q->x); x < (int)std::ceil(q->x + q->w); x++) {
                if (x < 0 || y < 0 || x >= 960 || y >= 544) continue;
                float u = q->u0 + (x + 0.5f - q->x) / q->w * (q->u1 - q->u0);
                float v = q->v0 + (y + 0.5f - q->y) / q->h * (q->v1 - q->v0);
                int tx = (int)(u * im->width), ty = (int)(v * im->height);
                if (tx < 0 || ty < 0 || tx >= im->width || ty >= im->height) continue;
                float c[4];
                if (im->format == OSK_HUD_IMG_A8) {
                    c[0] = c[1] = c[2] = 1.f;
                    c[3] = px[(size_t)ty * im->width + tx] / 255.f;
                } else {
                    for (int k = 0; k < 4; k++) c[k] = px[((size_t)ty * im->width + tx) * 4 + k] / 255.f;
                }
                float a = c[3] * mod[3];
                float *d = &img[((size_t)y * 960 + x) * 3];
                for (int k = 0; k < 3; k++) d[k] = c[k] * mod[k] * a + d[k] * (1.f - a);
            }
    }
}

static void write_ppm(const std::string &path, const std::vector<float> &img) {
    FILE *f = std::fopen(path.c_str(), "wb");
    if (!f) return;
    std::fprintf(f, "P6\n960 544\n255\n");
    for (float v : img) std::fputc((int)std::lround(std::min(1.f, std::max(0.f, v)) * 255.f), f);
    std::fclose(f);
    std::printf("chargen_test: preview %s\n", path.c_str());
}

static void test_index() {
    CHECK_EQ(osk_cg_race_count(), 10u);
    for (u32 i = 0; i < osk_cg_race_count(); i++) {
        const OskCgRace *r = osk_cg_race(i);
        CHECK(r && *osk_cg_str(r->name) && *osk_cg_str(r->edid));
        CHECK(r->sex[0].face_part && r->sex[1].face_part);
    }
    CHECK(std::string(osk_cg_label(OSK_CG_LABEL_CAT + OSK_CG_CAT_RACE)).size() > 0);
    CHECK(std::string(osk_cg_label(OSK_CG_LABEL_SLIDER + OSK_CG_S_NOSE_LENGTH)).size() > 0);
}

static void test_builds() {
    double worst = 0, total = 0;
    u32 builds = 0, worst_bytes = 0;
    for (u32 r = 0; r < osk_cg_race_count(); r++)
        for (int f = 0; f < 2; f++) {
            OskCgLook l{};
            osk_cg_look_default(&l, r, f);
            CHECK(osk_cg_look_valid(&l));
            OskCgBuilt b{};
            double t0 = now_ms();
            u32 n = osk_cg_build(&l, &b);
            double ms = now_ms() - t0;
            total += ms;
            builds++;
            if (ms > worst) worst = ms;
            if (b.bytes > worst_bytes) worst_bytes = b.bytes;
            CHECK(n >= 5); /* face, eyes, mouth, brows/hair + body, hands, feet */
            u32 skins = 0;
            for (u32 i = 0; i < n; i++) {
                skins += b.body_part[i];
                CHECK_EQ(osk_res_state(b.res[i]), OSK_RES_RESIDENT); /* drawable once chargen_tex.osk textures load (draw gate) */
                CHECK(osk_assets_find(b.src_key[i], nullptr) != nullptr);
            }
            CHECK(skins >= 3);
            const char *edid = osk_cg_str(osk_cg_race(r)->edid); /* beast heads have no race morph (one race each) */
            if (!std::strstr(edid, "Argonian") && !std::strstr(edid, "Khajiit")) CHECK(b.morphs_applied >= 1);
            std::printf("chargen_test: %-10s %s: %2u meshes (%u skin) %5u verts %4u KB morphs %2u  %.1f ms\n",
                        osk_cg_str(osk_cg_race(r)->name), f ? "F" : "M", n, skins, b.vertices, b.bytes >> 10,
                        b.morphs_applied, ms);
            osk_cg_built_release(&b);
        }
    std::printf("chargen_test: HOST build per look avg %.1f ms worst %.1f ms, largest %u KB\n", total / builds, worst,
                worst_bytes >> 10);
    CHECK_EQ(osk_res_stats()->type[OSK_RES_MESH].resident_count, 0u); /* every from-memory mesh freed */
}

static void test_sliders_move_vertices() {
    int nord = -1;
    for (u32 i = 0; i < osk_cg_race_count(); i++)
        if (!std::strcmp(osk_cg_str(osk_cg_race(i)->edid), "NordRace")) nord = (int)i;
    CHECK(nord >= 0);
    if (nord < 0) return;
    OskCgLook l{};
    osk_cg_look_default(&l, (u32)nord, 0);
    const OskCgPart *face = osk_cg_part_find(osk_cg_race((u32)nord)->sex[0].face_part);
    CHECK(face != nullptr);
    if (!face) return;
    u32 n0 = 0, n1 = 0, ap = 0;
    l.v[OSK_CG_S_NOSE_LENGTH] = 0;
    u8 *a = (u8 *)osk_cg_build_part(&l, face, &n0, &ap);
    l.v[OSK_CG_S_NOSE_LENGTH] = 100;
    l.v[OSK_CG_S_JAW_WIDTH] = -100;
    u8 *b = (u8 *)osk_cg_build_part(&l, face, &n1, &ap);
    CHECK(a && b && n0 == n1);
    if (a && b) {
        const OskMeshHeader *ha = (const OskMeshHeader *)a, *hb = (const OskMeshHeader *)b;
        u32 moved = 0;
        float maxd = 0;
        for (u32 i = 0; i < ha->vertex_count; i++) {
            const s16 *qa = (const s16 *)(a + ha->vertex_offset + i * 32), *qb = (const s16 *)(b + hb->vertex_offset + i * 32);
            float d2 = 0;
            for (int k = 0; k < 3; k++) {
                float pa = qa[k] * ha->pos_scale[k] + ha->pos_bias[k], pb = qb[k] * hb->pos_scale[k] + hb->pos_bias[k];
                d2 += (pa - pb) * (pa - pb);
            }
            if (d2 > 0.01f * 0.01f) moved++;
            maxd = std::max(maxd, std::sqrt(d2));
        }
        std::printf("chargen_test: nose length +1, jaw width -1: %u / %u vertices moved, max %.2f units\n", moved,
                    ha->vertex_count, maxd);
        CHECK(moved > 20 && moved < ha->vertex_count);
        CHECK(maxd > 0.1f && maxd < 10.f);
    }
    std::free(a);
    std::free(b);
    /* a skin tone recolours the skin */
    OskCgSlider si;
    osk_cg_slider_info(&l, OSK_CG_S_SKIN_TONE, &si);
    CHECK_EQ(si.kind, OSK_CG_SK_LIST);
    u8 t0[3], t1[3];
    l.v[OSK_CG_S_SKIN_TONE] = si.min;
    CHECK(osk_cg_skin_color(&l, t0));
    l.v[OSK_CG_S_SKIN_TONE] = si.max;
    CHECK(osk_cg_skin_color(&l, t1));
    CHECK(std::memcmp(t0, t1, 3) != 0);
    /* every preset of every race applies */
    for (u32 r = 0; r < osk_cg_race_count(); r++)
        for (int f = 0; f < 2; f++) {
            OskCgLook p{};
            osk_cg_look_default(&p, r, f);
            OskCgSlider ps;
            osk_cg_slider_info(&p, OSK_CG_S_PRESETS, &ps);
            for (int k = ps.min; ps.kind && k <= ps.max; k++) {
                osk_cg_look_set(&p, OSK_CG_S_PRESETS, k);
                for (u32 s = 0; s < OSK_CG_S_COUNT; s++) {
                    OskCgSlider q;
                    osk_cg_slider_info(&p, s, &q);
                    if (q.kind) CHECK(p.v[s] >= q.min && p.v[s] <= q.max);
                }
            }
        }
}

static void test_racemenu(const std::string &dir, const char *preview) {
    std::vector<u8> art = read_file(dir + "/racemenu.osk");
    if (art.empty()) {
        std::printf("chargen_test: racemenu.osk absent, menu layout skipped\n");
        return;
    }
    OskRaceMenu *rm = osk_racemenu_create();
    CHECK(rm != nullptr);
    CHECK_EQ(osk_racemenu_set_art(rm, art.data(), (u32)art.size(), 0), 0);
    OskCgLook look{};
    osk_racemenu_open(rm, &look, 1);
    static OskHudList list;
    std::vector<float> img(960 * 544 * 3, 0.25f);
    double t0 = now_ms();
    osk_racemenu_build(rm, &list);
    double ms = now_ms() - t0;
    std::printf("chargen_test: menu layout %u quads %u rects %.3f ms (HOST)\n", list.quad_count, list.rect_count, ms);
    CHECK(list.quad_count > 30);
    if (preview) {
        composite(art.data(), &list, img);
        write_ppm(std::string(preview) + "/racemenu_race.ppm", img);
    }
    /* RT -> Body category; down twice; right changes a slider; the look is rebuilt by the app (dirty flag) */
    OskRaceMenuInput in{};
    in.pressed = OSK_RM_BTN_RT;
    osk_racemenu_update(rm, &in, 0.016f);
    CHECK_EQ(osk_racemenu_category(rm), (u32)OSK_CG_CAT_BODY);
    in.pressed = OSK_RM_BTN_DOWN;
    osk_racemenu_update(rm, &in, 0.016f);
    osk_racemenu_update(rm, &in, 0.016f);
    OskCgLook before = *osk_racemenu_look(rm);
    in.pressed = OSK_RM_BTN_RIGHT;
    osk_racemenu_update(rm, &in, 0.016f);
    CHECK(std::memcmp(&before, osk_racemenu_look(rm), sizeof before) != 0);
    CHECK(osk_racemenu_take_dirty(rm));
    in.pressed = OSK_RM_BTN_RT;
    osk_racemenu_update(rm, &in, 0.016f);
    osk_racemenu_update(rm, &in, 0.016f);
    osk_racemenu_build(rm, &list);
    CHECK(list.quad_count > 30);
    if (preview) {
        std::fill(img.begin(), img.end(), 0.25f);
        composite(art.data(), &list, img);
        write_ppm(std::string(preview) + "/racemenu_face.ppm", img);
    }
    /* Done -> confirm -> name entry -> type a name -> finished */
    in.pressed = OSK_RM_BTN_START;
    osk_racemenu_update(rm, &in, 0.016f);
    CHECK_EQ(osk_racemenu_state(rm), (u32)OSK_RM_CONFIRM);
    in.pressed = OSK_RM_BTN_CROSS;
    osk_racemenu_update(rm, &in, 0.016f);
    CHECK_EQ(osk_racemenu_state(rm), (u32)OSK_RM_NAME);
    osk_racemenu_build(rm, &list);
    if (preview) {
        std::fill(img.begin(), img.end(), 0.25f);
        composite(art.data(), &list, img);
        write_ppm(std::string(preview) + "/racemenu_name.ppm", img);
    }
    CHECK_EQ(osk_racemenu_name_result(rm, "Lydia Test"), 0);
    CHECK_EQ(osk_racemenu_state(rm), (u32)OSK_RM_DONE);
    CHECK(!std::strcmp(osk_racemenu_look(rm)->name, "Lydia Test"));
    /* save round trip of the look (fixed-size chunk payload) */
    OskCgLook saved = *osk_racemenu_look(rm), loaded{};
    std::vector<u8> chunk(sizeof saved);
    std::memcpy(chunk.data(), &saved, sizeof saved);
    std::memcpy(&loaded, chunk.data(), sizeof loaded);
    CHECK(osk_cg_look_valid(&loaded));
    CHECK(std::memcmp(&saved, &loaded, sizeof saved) == 0);
    osk_racemenu_destroy(rm);
}

/* The race menu streams a look's files in ahead: building it then reads nothing from the card, and makes the same meshes. */
static void test_prefetch() {
    osk_file_mark_game_thread();
    const u32 none = osk_file_game_thread_stats()->reads;
    for (u32 k = 0; k < osk_cg_race_count(); k++) {
        OskCgLook l;
        osk_cg_look_default(&l, k, (int)(k & 1u));
        OskCgBuilt read{}, ahead{};
        CHECK(osk_cg_build(&l, &read) > 0);
        CHECK(osk_file_game_thread_stats()->reads > none);
        int ready = osk_cg_prefetch(&l);
        for (int i = 0; i < 5000 && !ready; i++) {
            osk_stream_pump(1000);
            osk_thread_sleep_us(200);
            ready = osk_cg_prefetch(&l);
        }
        CHECK(ready);
        const u32 reads = osk_file_game_thread_stats()->reads;
        CHECK_EQ(osk_cg_build(&l, &ahead), read.count);
        CHECK_EQ(osk_file_game_thread_stats()->reads, reads);
        CHECK_EQ(ahead.vertices, read.vertices);
        CHECK_EQ(ahead.bytes, read.bytes);
        CHECK_EQ(ahead.morphs_applied, read.morphs_applied);
        osk_cg_built_release(&read);
        osk_cg_built_release(&ahead);
        if (k & 1u) osk_cg_prefetch_end();
    }
    OskCgLook l; /* given up while its files are still being read */
    osk_cg_look_default(&l, 0, 0);
    osk_cg_prefetch_end();
    osk_cg_prefetch(&l);
    osk_cg_prefetch_end();
    while (!osk_stream_idle()) osk_stream_pump(1000);
}

int main() {
    const char *env = std::getenv("OSK_CHARGEN_DIR");
    std::string dir = env ? env : std::string(std::getenv("HOME") ? std::getenv("HOME") : ".") + "/OpenSK-Vita-data-chargen";
    if (!osk_pak_mount((dir + "/chargen.osk").c_str())) {
        std::printf("chargen_test: %s/chargen.osk not present, skipped\n", dir.c_str());
        return 0;
    }
    OskStreamConfig sc;
    osk_stream_default_config(&sc);
    CHECK_EQ(osk_stream_init(&sc), OSK_OK);
    MockGpu g;
    OskResConfig c;
    osk_res_default_config(&c);
    c.gpu = &g.api;
    c.ext = g.ext();
    c.max_resources = 1024;
    CHECK_EQ(osk_res_init(&c), OSK_OK);
    CHECK_EQ(osk_cg_init(), 0);
    if (osk_cg_ready()) {
        test_index();
        test_builds();
        test_sliders_move_vertices();
        test_prefetch();
        test_racemenu(dir, std::getenv("OSK_RM_PREVIEW"));
    }
    osk_cg_shutdown();
    osk_res_shutdown();
    osk_stream_shutdown();
    osk_pak_unmount_all();
    if (g_failures) {
        std::fprintf(stderr, "%d failures\n", g_failures);
        return 1;
    }
    std::printf("chargen_test OK\n");
    return 0;
}
