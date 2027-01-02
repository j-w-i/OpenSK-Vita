// Host tests for the environment converter and runtime. Every ESM byte is built here.
#include "env/env.h"
#include "env/roof_map.h"
#include "env_convert.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace osk;
using Bytes = std::vector<u8>;

static int g_fail = 0, g_checks = 0;
#define CHECK(c)                                                                         \
    do {                                                                                 \
        g_checks++;                                                                      \
        if (!(c)) { g_fail++; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } \
    } while (0)
#define CHECK_NEAR(a, b, eps) CHECK(std::fabs((double)(a) - (double)(b)) <= (eps))

// ---------------- ESM builders ----------------
template <typename T> static void put(Bytes &b, const T &v) {
    const u8 *p = (const u8 *)&v;
    b.insert(b.end(), p, p + sizeof(T));
}
static Bytes cat(const std::vector<Bytes> &parts) {
    Bytes o;
    for (const auto &p : parts) o.insert(o.end(), p.begin(), p.end());
    return o;
}
static Bytes sub(const std::string &t, const Bytes &data) {
    Bytes b(t.begin(), t.end());
    put(b, (u16)data.size());
    b.insert(b.end(), data.begin(), data.end());
    return b;
}
static Bytes zs(const std::string &s) { Bytes b(s.begin(), s.end()); b.push_back(0); return b; }
static Bytes u32s(std::initializer_list<u32> v) { Bytes b; for (u32 x : v) put(b, x); return b; }
static Bytes floats(std::initializer_list<f32> v) { Bytes b; for (f32 x : v) put(b, x); return b; }
static Bytes rgbx(u8 r, u8 g, u8 b) { return Bytes{r, g, b, 0}; }
static Bytes record(const char *t, u32 fid, const Bytes &body) {
    Bytes b(t, t + 4);
    put(b, (u32)body.size());
    put(b, (u32)0);
    put(b, fid);
    put(b, (u32)0);
    put(b, (u16)43);
    put(b, (u16)0);
    b.insert(b.end(), body.begin(), body.end());
    return b;
}
static Bytes group(const char *label, const Bytes &body) {
    Bytes b{'G', 'R', 'U', 'P'};
    put(b, (u32)(body.size() + 24));
    b.insert(b.end(), label, label + 4);
    put(b, (s32)0);
    put(b, (u32)0);
    put(b, (u32)0);
    b.insert(b.end(), body.begin(), body.end());
    return b;
}

// ---------------- synthetic content ----------------
// Colour of row r at time column t for a weather with offset k: distinct in every cell.
static u8 colour(int r, int t, int c, int k) { return (u8)((r * 7 + t * 40 + c * 11 + k) % 256); }

static Bytes weather(const char *name, u32 fid, int k, u8 flags, u8 trans_delta, u32 imgs, f32 fog_day_far,
                     const char *cloud_tex) {
    Bytes nam0, pnam(512, 0), jnam;
    for (int r = 0; r < 17; r++)
        for (int t = 0; t < 4; t++) {
            Bytes c = rgbx(colour(r, t, 0, k), colour(r, t, 1, k), colour(r, t, 2, k));
            nam0.insert(nam0.end(), c.begin(), c.end());
        }
    for (int i = 0; i < 128; i++) put(jnam, 0.5f);
    for (size_t i = 0; i < pnam.size(); i++) pnam[i] = (u8)(i % 4 == 3 ? 0 : 200);
    Bytes data(19, 0);
    data[0] = 51;           // wind
    data[3] = trans_delta;
    data[4] = 128;          // glare
    data[6] = 128;          // precip begin
    data[7] = 128;          // precip end
    data[11] = flags;
    data[10] = 255;         // thunder frequency: never
    if (flags & 4) {        // rain: lightning
        data[10] = 51;
        data[12] = data[13] = data[14] = 255;
    }
    data[17] = 64;          // wind dir: 90 degrees
    std::vector<Bytes> dalc;
    for (int t = 0; t < 4; t++) {
        Bytes d;
        for (int a = 0; a < 6; a++) {
            // Z- (the sky-facing colour) brighter than Z+
            u8 v = (u8)(a == OSK_AX_ZM ? 200 : a == OSK_AX_ZP ? 50 : 100);
            Bytes c = rgbx(v, v, v);
            d.insert(d.end(), c.begin(), c.end());
        }
        Bytes spec = rgbx(1, 2, 3);
        d.insert(d.end(), spec.begin(), spec.end());
        put(d, 2.0f);
        dalc.push_back(sub("DALC", d));
    }
    Bytes speeds_x(32, 127), speeds_y(32, 127);
    speeds_x[0] = 254;
    std::vector<Bytes> parts = {
        sub("EDID", zs(name)),
        sub("00TX", zs(cloud_tex)),
        sub("10TX", zs("Sky\\Disabled.dds")), // disabled by NAM1 below
        sub("L0TX", zs("Sky\\Fill.dds")),     // layer 28
        sub("MNAM", u32s({(flags & 4) ? 0x00000777u : 0u})),
        sub("NNAM", u32s({0})),
        sub("RNAM", speeds_y), sub("QNAM", speeds_x), sub("PNAM", pnam), sub("JNAM", jnam),
        sub("NAM0", nam0),
        sub("FNAM", floats({100, fog_day_far, 200, fog_day_far / 2, 0.5f, 0.25f, 0.9f, 0.8f})),
        sub("DATA", data),
        sub("NAM1", u32s({2})),
        sub("IMSP", u32s({imgs, imgs, imgs, imgs})),
    };
    for (auto &d : dalc) parts.push_back(d);
    return record("WTHR", fid, cat(parts));
}

static Bytes lighting_block(u8 amb, f32 near_d, f32 far_d, u32 inherit) {
    Bytes b = cat({rgbx(amb, amb, amb), rgbx(90, 80, 70), rgbx(10, 20, 30)});
    put(b, near_d);
    put(b, far_d);
    put(b, (s32)0);
    put(b, (s32)90);
    put(b, 1.0f);
    put(b, 5000.0f);
    put(b, 1.5f);
    for (int a = 0; a < 6; a++) { Bytes c = rgbx(amb, amb, amb); b.insert(b.end(), c.begin(), c.end()); }
    Bytes spec = rgbx(0, 0, 0);
    b.insert(b.end(), spec.begin(), spec.end());
    put(b, 1.0f);
    Bytes far_c = rgbx(40, 50, 60);
    b.insert(b.end(), far_c.begin(), far_c.end());
    put(b, 0.75f);
    put(b, 0.0f);
    put(b, 0.0f);
    put(b, inherit);
    return b;
}

enum : u32 {
    ID_CLEAR = 0x101, ID_RAIN = 0x102, ID_SNOW = 0x103, ID_CLIMATE = 0x200, ID_REGION = 0x300, ID_IMGS = 0x400,
    ID_LGTM = 0x500, ID_CELL = 0x600, ID_ROOF = 0x601, ID_YARD = 0x602, ID_ICE = 0x15281, ID_WORLD = 0x3C, ID_CITY = 0x1000
};

static Bytes synthetic_esm() {
    Bytes tes4 = record("TES4", 0, sub("HEDR", Bytes(12, 0)));
    Bytes wthr = group("WTHR", cat({weather("Clear", ID_CLEAR, 0, 1, 255, ID_IMGS, 10000, "Sky\\CloudA.dds"),
                                    weather("Rain", ID_RAIN, 90, 4, 255, 0, 4000, "Sky\\CloudB.dds"),
                                    weather("Snow", ID_SNOW, 40, 8, 128, 0, 3000, "Sky\\CloudA.dds")}));
    Bytes clmt = group("CLMT", record("CLMT", ID_CLIMATE, cat({
        sub("EDID", zs("DefaultClimate")),
        sub("WLST", u32s({ID_CLEAR, 100, 0})),
        sub("FNAM", zs("Sky\\Sun.dds")), sub("GNAM", zs("Sky\\SunGlare.dds")),
        sub("TNAM", Bytes{36, 60, 96, 120, 50, 0xC3})})));
    // square region [0,1000]^2, weathers: rain 25, snow 75
    Bytes rdat;
    put(rdat, (u32)3);
    rdat.push_back(1);
    rdat.push_back(60);
    put(rdat, (u16)0);
    Bytes regn = group("REGN", record("REGN", ID_REGION, cat({
        sub("EDID", zs("TestRegion")), sub("WNAM", u32s({ID_WORLD})), sub("RPLI", u32s({0})),
        sub("RPLD", floats({0, 0, 1000, 0, 1000, 1000, 0, 1000})), sub("RDAT", rdat),
        sub("RDWT", u32s({ID_RAIN, 25, 0, ID_SNOW, 75, 0}))})));
    Bytes imgs = group("IMGS", record("IMGS", ID_IMGS, cat({
        sub("EDID", zs("TestIS")),
        sub("HNAM", floats({1, 2, 3, 4, 5, 0.9f, 2.5f, 0.2f, 6})),
        sub("CNAM", floats({1.1f, 1.2f, 1.3f})),
        sub("TNAM", floats({0.4f, 0.9f, 0.8f, 0.7f}))})));
    Bytes lgtm = group("LGTM", record("LGTM", ID_LGTM, cat({
        sub("EDID", zs("TestTemplate")), sub("DATA", lighting_block(120, 111, 2222, 0))})));
    Bytes cell_data{1, 0};
    Bytes cell = group("CELL", cat({record("CELL", ID_ICE, cat({sub("EDID", zs("IceCave")), sub("DATA", cell_data),
                                     sub("XCLL", lighting_block(30, 5, 6000, 0)), sub("LTMP", u32s({ID_LGTM}))})),
        record("CELL", ID_CELL, cat({
        sub("EDID", zs("TestInterior")), sub("DATA", cell_data),
        sub("XCLL", lighting_block(30, 5, 6000, 0x001 | 0x010)), // inherit ambient + fog far
        sub("LTMP", u32s({ID_LGTM}))})),
        record("CELL", ID_ROOF, cat({sub("EDID", zs("SkyShows")), sub("DATA", Bytes{0x81, 0}), // show sky
                                     sub("XCLL", lighting_block(30, 5, 6000, 0)), sub("LTMP", u32s({ID_LGTM}))})),
        record("CELL", ID_YARD, cat({sub("EDID", zs("SkyLights")), sub("DATA", Bytes{0x81, 1}), // show sky, use sky lighting
                                     sub("XCLL", lighting_block(30, 5, 6000, 0)), sub("LTMP", u32s({ID_LGTM}))}))}));
    Bytes wrld = group("WRLD", cat({
        record("WRLD", ID_WORLD, cat({sub("EDID", zs("Tamriel")), sub("CNAM", u32s({ID_CLIMATE}))})),
        record("WRLD", ID_CITY, cat({sub("EDID", zs("City")), sub("WNAM", u32s({ID_WORLD})),
                                     sub("PNAM", Bytes{0x7f, 0})}))}));
    Bytes glob = group("GLOB", record("GLOB", 0x3A, cat({sub("EDID", zs("TimeScale")), sub("FLTV", floats({30}))})));
    return cat({tes4, wthr, clmt, regn, imgs, lgtm, cell, wrld, glob});
}

// 8-byte aligned copy of the payload.
struct Payload {
    std::vector<u64> words;
    u32 size = 0;
    const void *data() const { return words.data(); }
};
static Payload align_payload(const std::vector<u8> &b) {
    Payload p;
    p.words.resize((b.size() + 7) / 8);
    std::memcpy(p.words.data(), b.data(), b.size());
    p.size = (u32)b.size();
    return p;
}

// ---------------- tests ----------------
static void test_parse(env::Database &db) {
    CHECK(db.weathers.size() == 3 && db.climates.size() == 1 && db.regions.size() == 1);
    const env::Weather &w = db.weathers[ID_CLEAR];
    CHECK(std::strcmp(w.w.editor_id, "Clear") == 0);
    CHECK(w.w.color[OSK_WC_FOG_FAR][OSK_TOD_SUNSET][1] == colour(OSK_WC_FOG_FAR, OSK_TOD_SUNSET, 1, 0));
    CHECK(w.w.fog_day_near == 100 && w.w.fog_night_far == 5000 && w.w.fog_night_max == 0.8f);
    CHECK(w.w.flags == OSK_WEATHERF_PLEASANT && w.w.trans_delta == 255 && w.w.wind_speed == 51 && w.w.wind_dir == 64);
    CHECK(w.w.dalc[1][OSK_AX_ZM][0] == 200 && w.w.dalc_specular[2][2] == 3 && w.w.dalc_fresnel[3] == 2.0f);
    CHECK(w.w.imagespace[OSK_TOD_NIGHT] == ID_IMGS);
    CHECK(w.clouds.size() == 2); // layer 1 is disabled
    CHECK(w.clouds.size() == 2 && w.clouds[0].layer == 0 && w.clouds[1].layer == 28);
    CHECK(!w.clouds.empty() && w.clouds[0].speed_x == 127 && w.clouds[0].speed_y == 0 && w.clouds[0].alpha[2] == 0.5f);
    CHECK(db.texture_paths.count("textures/sky/clouda.dds") == 1);
    const env::Climate &c = db.climates[ID_CLIMATE];
    CHECK(c.c.sunrise_begin == 6.0f && c.c.sunrise_end == 10.0f && c.c.sunset_begin == 16.0f && c.c.sunset_end == 20.0f);
    CHECK(c.c.moon_phase_days == 3 && c.c.moons == 3 && c.c.volatility == 50);
    CHECK(c.list.size() == 1 && c.list[0].weather == ID_CLEAR && c.list[0].chance == 100);
    const env::Region &r = db.regions[ID_REGION];
    CHECK(r.r.priority == 60 && r.r.override_flag == 1 && r.polys.size() == 1 && r.list.size() == 2);
    CHECK(db.imagespaces[ID_IMGS].sunlight_scale == 2.5f && db.imagespaces[ID_IMGS].contrast == 1.3f);
    CHECK(db.timescale == 30.0f && db.default_climate == ID_CLIMATE);
    CHECK(db.worlds[ID_CITY].climate == ID_CLIMATE && db.worlds[ID_CITY].parent == ID_WORLD);
    const env::Interior &in = db.interiors[ID_CELL];
    CHECK(in.i.light.ambient[0] == 120);   // inherited
    CHECK(in.i.light.fog_far == 2222.0f);  // inherited
    CHECK(in.i.light.fog_near == 5.0f);    // own
    CHECK(in.i.light.fog_max == 0.75f && in.i.light.fog_far_color[2] == 60);
}

static void test_init_rejects(const Payload &p) {
    OskEnv e;
    CHECK(osk_env_init(&e, p.data(), p.size) == OSK_OK);
    CHECK(osk_env_init(&e, p.data(), 20) != OSK_OK);
    CHECK(osk_env_init(&e, p.data(), p.size - 8) != OSK_OK);
    Payload bad = p;
    ((OskEnvHeader *)bad.words.data())->weathers.count = 0x10000000u;
    CHECK(osk_env_init(&e, bad.data(), bad.size) != OSK_OK);
    bad = p;
    ((OskEnvHeader *)bad.words.data())->magic = 0;
    CHECK(osk_env_init(&e, bad.data(), bad.size) != OSK_OK);
}

static void test_tod(OskEnv &e) {
    const OskEnvClimate *c = osk_env_current_climate(&e);
    f32 prev[4], w[4];
    osk_env_tod_weights(c, 0.0f, prev);
    CHECK(prev[OSK_TOD_NIGHT] == 1.0f);
    for (int i = 1; i <= 24000; i++) {
        osk_env_tod_weights(c, i * 0.001f, w);
        f32 sum = 0, jump = 0;
        for (int k = 0; k < 4; k++) { sum += w[k]; jump = std::fmax(jump, std::fabs(w[k] - prev[k])); }
        if (std::fabs(sum - 1.0f) > 1e-5f || jump > 0.002f) { CHECK(false); break; }
        std::memcpy(prev, w, sizeof w);
    }
    osk_env_tod_weights(c, 8.0f, w);   CHECK_NEAR(w[OSK_TOD_SUNRISE], 1.0, 1e-5);
    osk_env_tod_weights(c, 12.0f, w);  CHECK_NEAR(w[OSK_TOD_DAY], 1.0, 1e-5);
    osk_env_tod_weights(c, 18.0f, w);  CHECK_NEAR(w[OSK_TOD_SUNSET], 1.0, 1e-5);
    osk_env_tod_weights(c, 7.0f, w);   CHECK_NEAR(w[OSK_TOD_NIGHT], 0.5, 1e-5);
    CHECK_NEAR(osk_env_day_factor(c, 8.0f), 0.5, 1e-5);
    CHECK_NEAR(osk_env_day_factor(c, 12.0f), 1.0, 1e-5);
    CHECK_NEAR(osk_env_day_factor(c, 0.0f), 0.0, 1e-5);
}

static OskEnvState at(OskEnv &e, f32 hour) {
    OskEnvState s;
    osk_env_set_time(&e, hour, 1);
    osk_env_evaluate(&e, &s);
    return s;
}

static void test_continuity(OskEnv &e) {
    CHECK(osk_env_force_weather(&e, ID_CLEAR, 1) == OSK_OK);
    OskEnvState p = at(e, 23.999f);
    f32 worst_col = 0, worst_dir = 0, worst_fog = 0, worst_grade = 0, min_light_z = 1;
    for (int i = 0; i <= 24000; i++) {
        OskEnvState s = at(e, i * 0.001f);
        for (int r = 0; r < OSK_WC_COUNT; r++)
            for (int c = 0; c < 3; c++) worst_col = std::fmax(worst_col, std::fabs(s.colors[r][c] - p.colors[r][c]));
        for (int c = 0; c < 3; c++) {
            worst_dir = std::fmax(worst_dir, std::fabs(s.light_dir[c] - p.light_dir[c]));
            worst_col = std::fmax(worst_col, std::fabs(s.ambient[c] - p.ambient[c]));
            for (int k = 0; k < 4; k++) worst_grade = std::fmax(worst_grade, std::fabs(s.grade[c][k] - p.grade[c][k]));
        }
        worst_fog = std::fmax(worst_fog, std::fabs(s.fog_far - p.fog_far) / s.fog_far);
        min_light_z = std::fmin(min_light_z, s.light_dir[2]);
        p = s;
    }
    CHECK(worst_col < 0.003f);
    CHECK(worst_dir < 0.002f);
    CHECK(worst_fog < 0.001f);
    CHECK(worst_grade < 0.01f);
    CHECK(min_light_z >= 0.0f);
}

static void test_sun(OskEnv &e) {
    // windows 6-10 and 16-20: the sun's day is 7:45 to 18:15, noon of the arc 13:00
    OskEnvState s = at(e, 7.75f);
    CHECK(s.sun_dir[0] > 0.9f && std::fabs(s.sun_dir[2]) < 1e-3f); // rises in the east
    s = at(e, 13.0f);
    CHECK(s.sun_dir[2] > 0.9f && std::fabs(s.sun_dir[0]) < 1e-3f && s.sun_dir[1] > 0.05f); // high, a little to the north
    CHECK(s.sun_visibility == 1.0f);
    s = at(e, 18.2499f);
    CHECK(s.sun_dir[0] < -0.9f && std::fabs(s.sun_dir[2]) < 0.01f); // sets in the west
    s = at(e, 1.0f);
    CHECK(s.sun_dir[2] < -0.9f && s.light_dir[2] > 0.9f && s.sun_visibility == 0.0f);
    CHECK_NEAR(s.sun_dir[0] * s.sun_dir[0] + s.sun_dir[1] * s.sun_dir[1] + s.sun_dir[2] * s.sun_dir[2], 1.0, 1e-5);
    s = at(e, 9.0f);
    CHECK(s.sun_dir[0] > 0 && s.sun_dir[2] > 0);
    CHECK_NEAR(s.sun_dir[2] / s.sun_dir[0], (1.0 - 16.0 / 21.0) / (16.0 / 21.0), 1e-3); // Z = 400 - |X|
    // the directional light: +-200 at its ends, straight in between, back over the night
    s = at(e, 13.0f);
    CHECK(std::fabs(s.light_dir[0]) < 1e-3f && s.light_dir[1] > 0.1f && s.light_dir[2] > 0.98f);
    s = at(e, 7.75f);
    CHECK_NEAR(s.light_dir[0] / s.light_dir[2], 200.0 / 150.0, 1e-3);
    s = at(e, 18.2499f);
    CHECK_NEAR(s.light_dir[0] / s.light_dir[2], -200.0 / 150.0, 1e-3);
    s = at(e, 1.0f);
    CHECK_NEAR(s.light_dir[0] / s.light_dir[2], 0.0, 1e-3);
}

static void test_stars(OskEnv &e) {
    static const f32 k_measured[9] = {0.6987f, -0.6832f, 0.212f, 0.6663f, 0.7294f, 0.1547f, -0.2603f, 0.0332f, 0.9649f};
    OskEnvState s = at(e, 21.0f);
    for (int i = 0; i < 9; i++) CHECK_NEAR(s.stars_rot[i], k_measured[i], 2e-4); // the real game's matrix at 21:00
    // a star due south at 21:00 moves west; the sky is the same a day later and continuous at midnight
    f32 d[3], x = 0, a[9], b[9];
    for (int c = 0; c < 3; c++) d[c] = -s.stars_rot[3 + c]; // mesh direction of world (0, -1, 0)
    s = at(e, 22.0f);
    for (int c = 0; c < 3; c++) x += s.stars_rot[c] * d[c];
    CHECK(x < -0.2f && x > -0.3f);
    osk_env_star_rotation(23.9999f, a);
    osk_env_star_rotation(0.0f, b);
    for (int i = 0; i < 9; i++) CHECK_NEAR(a[i], b[i], 1e-4);
}

static void test_ambient_and_grade(OskEnv &e) {
    OskEnvState s = at(e, 12.0f);
    // a floor (normal +Z) is brighter than a ceiling
    CHECK(s.ambient_matrix[0][2] + s.ambient_matrix[0][3] > s.ambient_matrix[0][3] - s.ambient_matrix[0][2]);
    CHECK_NEAR(s.ambient_matrix[0][3], (4 * 100 + 200 + 50) / 6.0 / 255.0, 1e-4);
    CHECK_NEAR(s.image.contrast, 1.3, 1e-4);
    CHECK_NEAR(s.image.sunlight_scale, 2.5, 1e-4);
    CHECK_NEAR(s.fog_params[1], 1.0 / (10000 - 100), 1e-7);
    CHECK_NEAR(s.fog_params[2], 0.5, 1e-6);
    // no imagespace -> identity grade
    CHECK(osk_env_force_weather(&e, ID_RAIN, 1) == OSK_OK);
    s = at(e, 12.0f);
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 4; c++) CHECK_NEAR(s.grade[r][c], r == c ? 1.0 : 0.0, 1e-5);
    /* screen effects' tints: their mean, each by its amount, as strong as the strongest; the weather's counts among them */
    OskEnvImod m;
    std::memset(&m, 0, sizeof m);
    m.active = 1;
    for (f32 &v : m.mult) v = 1.0f;
    m.tint[0] = 0.5f, m.tint[1] = 0.4f, m.tint[2] = 0.2f, m.tint[3] = 0.5f, m.tint_sum = 0.5f; /* (1, 0.8, 0.4) by a half */
    const f32 was = s.image.tint_amount;
    osk_env_set_imod(&e, &m);
    s = at(e, 12.0f);
    osk_env_set_imod(&e, nullptr);
    CHECK_NEAR(was, 0.0, 1e-6);
    CHECK_NEAR(s.image.tint_amount, 0.5, 1e-5);
    CHECK_NEAR(s.image.tint[0], 1.0, 1e-5);
    CHECK_NEAR(s.image.tint[2], 0.4, 1e-5);
}

// T-LIGHT: sun * imagespace sunlight scale, tonemap white folded into the grade, calibrated exterior pivot; A/B legacy.
static void test_hdr_light(OskEnv &e) {
    auto lu = [](const f32 *c) { return 0.2125 * c[0] + 0.7154 * c[1] + 0.0721 * c[2]; };
    CHECK(osk_env_force_weather(&e, ID_CLEAR, 1) == OSK_OK);
    OskEnvState s = at(e, 12.0f);
    for (int c = 0; c < 3; c++) CHECK_NEAR(s.sun_color[c], s.sunlight[c] * 2.5, 1e-5);
    const double pivot = 0.26 * lu(s.ambient) + 0.33 * lu(s.fog_far_color) + 0.06 * lu(s.sun_color);
    CHECK_NEAR(s.grade_avg_luma, pivot, 1e-5);
    const double tone = (1.0 + pivot / (0.9 * 0.9)) / (1.0 + pivot); // Reinhard white point: white squared
    CHECK_NEAR(s.grade_tone, tone, 1e-5);
    // grey 0.5 through saturation (no effect on grey), tint 0.4 x (0.9, 0.8, 0.7), brightness 1.2, contrast 1.3
    const double tint[3] = {0.9, 0.8, 0.7};
    for (int c = 0; c < 3; c++) {
        const double g = 0.5 * (s.grade[c][0] + s.grade[c][1] + s.grade[c][2]) + s.grade[c][3];
        const double want = 1.3 * 1.2 * tone * (0.6 * 0.5 + 0.4 * tint[c] * 0.5) + (1.0 - 1.3) * pivot;
        CHECK_NEAR(g, want, 1e-4);
    }
    OskFrameView v;
    std::memset(&v, 0, sizeof v);
    osk_env_apply_frame_view(&s, &v);
    CHECK(v.sun_color[0] == s.sun_color[0] && v.sun_color[2] == s.sun_color[2]);
    // A/B: legacy = unscaled sun, old pivot, no tonemap gain
    osk_env_set_legacy_lighting(&e, 1);
    OskEnvState l = at(e, 12.0f);
    for (int c = 0; c < 3; c++) CHECK(l.sun_color[c] == l.sunlight[c]);
    CHECK(l.grade_tone == 1.0f);
    CHECK_NEAR(l.grade_avg_luma, 0.35 * (lu(l.ambient) + 0.35 * lu(l.sunlight)), 1e-5);
    osk_env_set_legacy_lighting(&e, 0);
}

static void test_cloud_speed(OskEnv &e) {
    osk_env_force_weather(&e, ID_CLEAR, 1);
    const OskEnvState a = at(e, 12.0f);
    OskEnvState s;
    osk_env_update(&e, 1.0f, &s);
    bool seen = false;
    for (u32 i = 0; i < s.cloud_count; i++) {
        if (s.clouds[i].layer != 0) continue;
        seen = true;
        double d = s.clouds[i].scroll[0] - a.clouds[i].scroll[0];
        if (d < 0) d += 1.0;
        CHECK_NEAR(d, 127.0 / 12700.0, 1e-5); // the fastest a layer goes: a hundredth of the texture a second
    }
    CHECK(seen);
}

static void test_transition(OskEnv &e) {
    osk_env_set_timescale(&e, 3600.0f); // 1 real second = 1 game hour
    osk_env_force_weather(&e, ID_CLEAR, 1);
    const OskEnvState a = at(e, 12.0f);
    osk_env_force_weather(&e, ID_RAIN, 1);
    const OskEnvState b = at(e, 12.0f);
    osk_env_force_weather(&e, ID_CLEAR, 1);
    osk_env_force_weather(&e, ID_RAIN, 0);
    OskEnvState s = at(e, 12.0f);
    CHECK(s.transition == 0.0f && s.rain == 0.0f);
    CHECK(s.weather_form_id == ID_RAIN && s.previous_weather_form_id == ID_CLEAR);
    CHECK_NEAR(s.colors[OSK_WC_SKY_UPPER][0], a.colors[OSK_WC_SKY_UPPER][0], 1e-5);
    // trans_delta 255 -> a quarter of a game hour
    osk_env_update(&e, 0.125f, &s);
    CHECK_NEAR(s.transition, 0.5, 1e-5);
    osk_env_set_time(&e, 12.0f, 1);
    osk_env_evaluate(&e, &s);
    e.since = 36.0 - 0.125;
    CHECK_NEAR(s.colors[OSK_WC_SKY_UPPER][0], 0.5 * (a.colors[OSK_WC_SKY_UPPER][0] + b.colors[OSK_WC_SKY_UPPER][0]), 1e-5);
    CHECK_NEAR(s.fog_far, 7000, 0.1);
    CHECK_NEAR(s.rain, 0.0, 0.01); // incoming precipitation starts at 128/255
    // both cloud textures present while blending
    bool has_a = false, has_b = false;
    for (u32 i = 0; i < s.cloud_count; i++) {
        has_a |= s.clouds[i].texture_key == a.clouds[0].texture_key;
        has_b |= s.clouds[i].texture_key == b.clouds[0].texture_key;
    }
    CHECK(s.cloud_count >= 3 && has_a && has_b);
    { // T-SKY draw order: layer ascending, the outgoing weather's entry before the incoming one within a layer
        u8 ord[OSK_ENV_MAX_CLOUDS];
        const u32 n = osk_env_cloud_draw_order(&s, ord);
        CHECK(n == s.cloud_count);
        u32 seen = 0, out = 0, in = 0;
        for (u32 i = 0; i < n; i++) {
            seen |= 1u << ord[i];
            (s.clouds[ord[i]].incoming ? in : out)++;
            if (i) {
                const OskEnvCloudState &p0 = s.clouds[ord[i - 1]], &p1 = s.clouds[ord[i]];
                CHECK(p0.layer < p1.layer || (p0.layer == p1.layer && p0.incoming <= p1.incoming));
            }
        }
        CHECK(seen == (n >= 32 ? 0xFFFFFFFFu : (1u << n) - 1u) && in > 0 && out > 0);
    }
    osk_env_update(&e, 0.0625f, &s);
    CHECK(s.rain > 0.3f && s.rain < 0.7f);
    osk_env_update(&e, 1.0f, &s);
    CHECK(s.transition == 1.0f && s.rain == 1.0f && s.snow == 0.0f);
    CHECK(s.precipitation_form_id == 0x777);
    CHECK(s.thunder == 1.0f && s.lightning_color[0] == 1.0f);
    CHECK_NEAR(s.thunder_frequency, 0.8, 1e-5);
    CHECK_NEAR(s.wind_dir[0], 1.0, 1e-4);
    // rain to rain keeps raining throughout
    osk_env_force_weather(&e, ID_SNOW, 1);
    osk_env_force_weather(&e, ID_SNOW, 0);
    osk_env_evaluate(&e, &s);
    CHECK(s.snow == 1.0f);
    osk_env_force_weather(&e, ID_RAIN, 1);
    // outgoing rain is gone by precip_end
    osk_env_force_weather(&e, ID_CLEAR, 0);
    osk_env_evaluate(&e, &s);
    CHECK_NEAR(s.rain, 1.0, 1e-5);
    osk_env_update(&e, 0.3f, &s);
    CHECK(s.rain == 0.0f);
    // cloud scroll advanced along x only, wrapped
    for (u32 i = 0; i < s.cloud_count; i++)
        if (s.clouds[i].layer == 0) CHECK(s.clouds[i].scroll[0] > 0 && s.clouds[i].scroll[0] < 1 && s.clouds[i].scroll[1] == 0);
    osk_env_release_weather(&e);
    osk_env_set_timescale(&e, 30.0f);
}

// Weather.SetActive / ForceActive / ReleaseOverride (TESV.exe 0x5923b0, 0x591a80, 0x918080)
static void test_scripts(OskEnv &e) {
    osk_env_set_timescale(&e, 3600.0f);
    osk_env_set_position(&e, 500, 500);
    osk_env_set_time(&e, 0, 0);
    CHECK(osk_env_set_exterior(&e, ID_WORLD) == OSK_OK);
    OskEnvState s;
    for (int i = 0; i < 4; i++) osk_env_update(&e, 0.3f, &s);
    const u32 was = s.weather_form_id; // rain or snow
    CHECK(was == ID_RAIN || was == ID_SNOW);
    // the magic storm: two in one frame, the override wins, the other is never seen
    CHECK(osk_env_set_active(&e, was == ID_RAIN ? ID_SNOW : ID_RAIN, 0, 0, 1) == OSK_OK);
    CHECK(osk_env_set_active(&e, ID_CLEAR, 0, 1, 1) == OSK_OK);
    osk_env_update(&e, 0.0f, &s);
    CHECK(s.weather_form_id == ID_CLEAR && s.previous_weather_form_id == was && s.transition == 0.0f);
    osk_env_update(&e, 0.001f, &s);
    const f32 slow = s.transition;
    CHECK(slow > 0.0f && slow < 1.0f);
    // asked again while it runs: 17 times as fast from there
    CHECK(osk_env_set_active(&e, ID_CLEAR, 0, 1, 1) == OSK_OK);
    osk_env_update(&e, 0.001f, &s);
    CHECK_NEAR(s.transition, slow + 17.0 * slow, 1e-3);
    for (int i = 0; i < 10; i++) osk_env_update(&e, 0.5f, &s);
    CHECK(s.weather_form_id == ID_CLEAR && s.transition == 1.0f);
    osk_env_release_weather(&e);
    osk_env_update(&e, 0.0f, &s);
    CHECK(e.override_w == OSK_ENV_NONE && e.region == OSK_ENV_NONE); // the weather of the place has no say until the player goes on
    // an override lasts no longer than any weather
    CHECK(osk_env_set_active(&e, ID_CLEAR, 1, 1, 0) == OSK_OK);
    osk_env_update(&e, 1.0f, &s);
    CHECK(s.weather_form_id == ID_CLEAR && s.transition == 1.0f);
    for (int i = 0; i < 25; i++) osk_env_update(&e, 1.0f, &s);
    CHECK(e.override_w == OSK_ENV_NONE);
    osk_env_release_weather(&e);
    osk_env_set_timescale(&e, 30.0f);
}

static void test_selection(const Payload &p) {
    // weighted pick
    OskEnvChance list[3] = {{7, 25, 0}, {8, 75, 0}, {9, 50, 0x123}};
    int n7 = 0, n8 = 0;
    for (u64 r = 0; r < 100; r++) {
        u32 w = osk_env_pick(list, 3, r);
        n7 += w == 7;
        n8 += w == 8;
    }
    CHECK(n7 == 25 && n8 == 75); // the global-gated entry is never picked without a global source
    CHECK(osk_env_pick(list, 0, 1) == OSK_ENV_NONE);
    // with a global source the GLOB's value is the entry's chance (0 = off)
    struct G { static f32 fn(void *u, u32 form) { return form == 0x123 ? *(const f32 *)u : -1.0f; } };
    f32 gval = 100.0f;
    int n9 = 0;
    n7 = n8 = 0;
    for (u64 r = 0; r < 200; r++) {
        u32 w = osk_env_pick_ex(list, 3, r, G::fn, &gval);
        n7 += w == 7, n8 += w == 8, n9 += w == 9;
    }
    CHECK(n7 == 25 && n8 == 75 && n9 == 100);
    gval = 0.0f;
    n9 = 0;
    for (u64 r = 0; r < 100; r++) n9 += osk_env_pick_ex(list, 3, r, G::fn, &gval) == 9;
    CHECK(n9 == 0);

    OskEnv a, b, c;
    OskEnv *all[3] = {&a, &b, &c};
    for (OskEnv *e : all) {
        CHECK(osk_env_init(e, p.data(), p.size) == OSK_OK);
        osk_env_set_seed(e, e == &c ? 99 : 1234);
        osk_env_set_position(e, 500, 500);
        osk_env_set_time(e, 0, 0);
        CHECK(osk_env_set_exterior(e, ID_WORLD) == OSK_OK);
        osk_env_set_timescale(e, 3600);
    }
    int same_ab = 1, diff_ac = 0, rain = 0, snow = 0;
    for (int i = 0; i < 4000; i++) {
        OskEnvState sa, sb, sc;
        osk_env_update(&a, 6.0f, &sa); // one slot per step
        osk_env_update(&b, 6.0f, &sb);
        osk_env_update(&c, 6.0f, &sc);
        same_ab &= sa.weather_form_id == sb.weather_form_id && sa.transition == sb.transition;
        diff_ac |= sa.weather_form_id != sc.weather_form_id;
        rain += sa.weather_form_id == ID_RAIN;
        snow += sa.weather_form_id == ID_SNOW;
    }
    CHECK(same_ab && diff_ac);
    CHECK(rain + snow == 4000);
    CHECK(rain > 1200 && rain < 2000); // (25 of 100, but a roll goes on until it is another one)

    // leaving the region falls back to the climate list, with a transition
    OskEnvState s;
    osk_env_set_position(&a, 5000, 5000);
    osk_env_update(&a, 6.0f, &s);
    for (int i = 0; i < 4; i++) osk_env_update(&a, 6.0f, &s);
    CHECK(s.weather_form_id == ID_CLEAR);
    // a child worldspace has its climate's weathers, never those of its parent's region at the same coordinates (TESV.exe 0x7537e0)
    osk_env_update(&b, 0.3f, &s);
    osk_env_update(&b, 0.3f, &s);
    osk_env_set_position(&b, 500, 500);
    CHECK(osk_env_set_exterior(&b, ID_CITY) == OSK_OK);
    osk_env_evaluate(&b, &s);
    CHECK(s.weather_form_id == ID_CLEAR);
    CHECK(s.transition == 1.0f);
    CHECK(osk_env_set_exterior(&b, 0xDEAD) == OSK_ERR_NOT_FOUND);
}

// Masser and Secunda: own phases, full moon opposite the sun (up at midnight), new moon with it (up by day).
static void test_moons(OskEnv &e) {
    // climate of the fixture: 3 days per phase; day 0 = Masser full
    osk_env_set_time(&e, 0.0f, 0);
    OskEnvState s;
    osk_env_evaluate(&e, &s);
    CHECK(s.moon_phase == 0);
    CHECK(s.masser_dir[2] > 0.5f);  // full moon high at midnight
    osk_env_set_time(&e, 12.0f, 0);
    osk_env_evaluate(&e, &s);
    CHECK(s.masser_dir[2] < -0.3f); // and below the horizon at noon
    osk_env_set_time(&e, 12.0f, 12); // 12 days = 4 phases: new moon
    osk_env_evaluate(&e, &s);
    CHECK(s.moon_phase == 4);
    CHECK(s.masser_dir[2] > 0.3f);  // up by day
    CHECK(s.secunda_phase != s.moon_phase);
    for (u32 d = 0; d < 64; d++) { // directions stay unit and phases in range
        osk_env_set_time(&e, 6.0f, d);
        osk_env_evaluate(&e, &s);
        CHECK(s.moon_phase < 8 && s.secunda_phase < 8);
        CHECK_NEAR(s.masser_dir[0] * s.masser_dir[0] + s.masser_dir[1] * s.masser_dir[1] + s.masser_dir[2] * s.masser_dir[2], 1.0, 1e-4);
    }
}

static void test_interior(OskEnv &e) {
    CHECK(osk_env_set_interior(&e, 0xDEAD) == OSK_ERR_NOT_FOUND);
    CHECK(osk_env_set_interior(&e, ID_CELL) == OSK_OK);
    OskEnvState s = at(e, 12.0f);
    CHECK(s.interior && !s.sky_visible && s.cloud_count == 0 && s.rain == 0);
    CHECK(s.colors[OSK_WC_WATER_MULT][0] == 1.0f);
    CHECK_NEAR(s.sunlight[0], 90 / 255.0, 1e-5);
    CHECK_NEAR(s.ambient[1], 120 / 255.0, 1e-5);
    CHECK(s.fog_near == 5.0f && s.fog_far == 2222.0f && s.fog_max == 0.75f && s.fog_power == 1.5f);
    CHECK_NEAR(s.light_dir[2], 1.0, 1e-5);
    OskFrameView v;
    std::memset(&v, 0, sizeof v);
    osk_env_apply_frame_view(&s, &v);
    CHECK(v.fog_far == 2222.0f && v.time_of_day == 12.0f && v.sun_color[0] == s.sun_color[0]);
    for (int c = 0; c < 3; c++) CHECK(v.effect_light[c] == s.sunlight[c]); // C6: indoor effects take the cell's directional colour
    CHECK(s.sun_color[0] == s.sunlight[0]); // the test cell has no imagespace: sunlight scale 1
    // where the sky shows it is still the cell's light on mist and smoke; the weather's only with "use sky lighting"
    CHECK(v.room_mirror[0] == 0 && v.room_mirror[1] == 0 && v.room_mirror[2] == 0);
    osk_env_set_interior(&e, ID_ICE); // its water mirrors the ice (Japhet's Folly, the real game's cell)
    s = at(e, 12.0f);
    osk_env_apply_frame_view(&s, &v);
    CHECK(v.room_mirror[2] > v.room_mirror[0] && v.room_mirror[1] > 0.4f);
    osk_env_set_interior(&e, ID_ROOF);
    s = at(e, 12.0f);
    CHECK(s.interior && s.sky_visible);
    CHECK(s.fog_near == 5.0f && s.fog_far == 6000.0f); // nor is the fog the weather's (the real game under three weathers)
    for (int c = 0; c < 3; c++) CHECK(s.colors[OSK_WC_EFFECT_LIGHTING][c] == s.sunlight[c]);
    osk_env_set_interior(&e, ID_YARD);
    s = at(e, 12.0f);
    CHECK(s.sky_visible && s.colors[OSK_WC_EFFECT_LIGHTING][0] != s.sunlight[0]);
    osk_env_set_interior(&e, ID_CELL);
}

/* Skyrim's eye adaptation (env.c adapt_from_raw): k = Avg.y / Avg.x, both chasing the measured luminance; steady k = 1
 * (no lasting normalisation), a step up flashes bright then settles, a step down starts dark then opens up. Timings as
 * MEASURED in the game (docs/env/LIGHTING.md section 1): ISSkyrimClearDAY (speed 45, strength 5) settles a look from the
 * ground up to the sky in about 1 s at 60 fps, a little slower at 30 fps; strength 50 takes longer. */
static f32 settle_s(OskEnv &e, const OskEnvState &s, f32 from, f32 to, f32 dt) {
    for (int i = 0; i < 600; i++) osk_env_measured(&e, &s, from, dt);
    f32 t = 0;
    for (int i = 0; i < 2000 && (i == 0 || e.adapt_luma != to || e.fast_luma != to); i++) {
        osk_env_measured(&e, &s, to, dt);
        t += dt;
    }
    return t;
}

static void test_eye_adaptation(OskEnv &e) {
    CHECK(osk_env_force_weather(&e, ID_CLEAR, 1) == OSK_OK);
    OskEnvState s = at(e, 12.0f);
    s.image.eye_adapt_speed = 45.0f;
    s.image.eye_adapt_strength = 5.0f;
    const f32 dt = 1.0f / 60.0f;
    for (int i = 0; i < 600; i++) osk_env_measured(&e, &s, 0.40f, dt); /* the ground */
    CHECK_NEAR(e.exposure_scale, 1.0, 1e-6);
    CHECK_NEAR(e.adapt_luma, 0.40, 1e-4); /* the contrast pivot is the adapted luminance */
    for (int i = 0; i < 10; i++) osk_env_measured(&e, &s, 0.72f, dt); /* up at the sky (eight frames' way: OSK_EYE_GLIDE) */
    CHECK(e.exposure_scale > 1.3f);
    for (int i = 0; i < 20; i++) osk_env_measured(&e, &s, 0.72f, dt);
    CHECK(e.exposure_scale > 1.02f); /* half a second on: still settling */
    for (int i = 0; i < 44; i++) osk_env_measured(&e, &s, 0.72f, dt);
    CHECK_NEAR(e.exposure_scale, 1.0, 1e-6); /* settled after 1.2 s; the sky is not normalised back to the ground */
    for (int i = 0; i < 10; i++) osk_env_measured(&e, &s, 0.40f, dt); /* back down */
    CHECK(e.exposure_scale < 0.8f);
    const f32 up60 = settle_s(e, s, 0.40f, 0.72f, dt);
    const f32 down60 = settle_s(e, s, 0.72f, 0.40f, dt);
    const f32 up30 = settle_s(e, s, 0.40f, 0.72f, 1.0f / 30.0f);
    std::printf("eye adaptation settles: up %.2f s, down %.2f s at 60 fps; up %.2f s at 30 fps\n", (double)up60,
                (double)down60, (double)up30);
    CHECK(up60 > 0.6f && up60 < 1.1f && down60 > 0.5f && down60 < 1.1f);
    CHECK(up30 > up60 && up30 < 1.5f * up60); /* the rates follow the frame time, the least step is a frame's */
    s.image.eye_adapt_strength = 50.0f;
    const f32 up_strong = settle_s(e, s, 0.40f, 0.72f, dt);
    CHECK(up_strong > 1.2f * up60);
    s.image.eye_adapt_strength = 5.0f;
    /* a load: the new place is taken as adapted at once */
    for (int i = 0; i < 600; i++) osk_env_measured(&e, &s, 0.10f, dt); /* a dark inn */
    osk_env_adapt_reset(&e);
    osk_env_measured(&e, &s, 0.72f, dt); /* out into the day */
    CHECK_NEAR(e.exposure_scale, 1.0, 1e-6);
    CHECK_NEAR(e.adapt_luma, 0.72, 1e-4);

    /* As on the Vita: the camera swings between ground and sky, and only one picture in eight is measured. The brightness must
     * glide (it went in stairs, a tenth and more in one frame), and with the game's own setting swing a little only. */
    for (f32 swing : {1.0f, 0.35f}) {
        osk_env_set_eye_swing(&e, swing);
        osk_env_adapt_reset(&e);
        for (int i = 0; i < 60; i++) osk_env_measured(&e, &s, 0.40f, dt);
        f32 held = 0.40f, was = e.exposure_scale, most = 0, lo = 1, hi = 1;
        for (int i = 0; i < 480; i++) {
            const f32 light = 0.56f - 0.16f * std::cos((f32)i * 0.0524f); /* there and back in 2 s */
            if (i % 8 == 0) held = light;
            osk_env_measured(&e, &s, held, dt);
            most = std::max(most, std::fabs(e.exposure_scale / was - 1.0f));
            was = e.exposure_scale, lo = std::min(lo, was), hi = std::max(hi, was);
        }
        std::printf("eye adaptation, swing %.2f: exposure %.2f..%.2f, at most %.1f %% in a frame\n", (double)swing, (double)lo, (double)hi, 100.0 * (double)most);
        CHECK(hi > 1.02f && lo < 0.98f);
        CHECK(most < (swing < 1 ? 0.012f : 0.035f));
        if (swing < 1) CHECK(hi < 1.13f && lo > 0.87f);
    }
    osk_env_set_eye_swing(&e, 0.0f);
    osk_env_measured(&e, &s, 0.40f, dt);
    CHECK(e.exposure_scale == 1.0f);
    osk_env_set_eye_swing(&e, 1.0f);
}

// ---------------- roofs over rain (issue #248) ----------------
static int g_rays = 0;
/* one roof: x 0..480, y 0..480, 300 high */
static int one_roof(void *, const f32 from[3], f32 down, f32 *z) {
    g_rays++;
    if (from[0] < 0.f || from[0] > 480.f || from[1] < 0.f || from[1] > 480.f || from[2] < 300.f || from[2] - down > 300.f) return 0;
    *z = 300.f;
    return 1;
}
static f32 roof_at(const OskRoofMap &m, f32 x, f32 y) { return osk_roof_top(&m, osk_roof_square(x), osk_roof_square(y)); }
static void test_roof_map() {
    static OskRoofMap m; /* zeroed, as calloc gives it */
    const f32 cam[3] = {100.f, 100.f, 60.f};
    CHECK(roof_at(m, 100.f, 100.f) == OSK_ROOF_OPEN); /* nothing known: it rains */
    CHECK(osk_roof_update(&m, cam, 1000.f, 1u, one_roof, nullptr) == 1u);
    CHECK_NEAR(roof_at(m, 100.f, 100.f), 300.0, 1e-3); /* the camera's own square comes first */
    CHECK(m.roofs == 1u);
    for (int i = 0; i < 400; i++) CHECK(osk_roof_update(&m, cam, 1000.f, 6u, one_roof, nullptr) <= 6u);
    /* under the roof nothing falls, beyond it it does, on every side */
    CHECK_NEAR(roof_at(m, 10.f, 470.f), 300.0, 1e-3);
    CHECK(roof_at(m, -30.f, 100.f) == OSK_ROOF_OPEN && roof_at(m, 100.f, -30.f) == OSK_ROOF_OPEN);
    CHECK(roof_at(m, 600.f, 100.f) == OSK_ROOF_OPEN && roof_at(m, 100.f, 600.f) == OSK_ROOF_OPEN);
    /* standing still costs next to nothing once all is known */
    g_rays = 0;
    for (int i = 0; i < 60; i++) osk_roof_update(&m, cam, 1000.f, 6u, one_roof, nullptr);
    CHECK(g_rays < 60);
    /* a map's width away the same places of the array are other squares of the world */
    const f32 far_x = 100.f + OSK_ROOF_CELL * (f32)OSK_ROOF_N;
    CHECK(roof_at(m, far_x, 100.f) == OSK_ROOF_OPEN);
    const f32 cam2[3] = {far_x, 100.f, 60.f};
    osk_roof_update(&m, cam2, 1000.f, 1u, one_roof, nullptr);
    CHECK(roof_at(m, far_x, 100.f) == OSK_ROOF_OPEN && roof_at(m, 100.f, 100.f) == OSK_ROOF_OPEN); /* its place is taken */
    osk_roof_update(&m, cam, 1000.f, 1u, one_roof, nullptr);
    CHECK_NEAR(roof_at(m, 100.f, 100.f), 300.0, 1e-3); /* and found again on the way back */
    osk_roof_reset(&m);
    CHECK(m.roofs == 0u && roof_at(m, 100.f, 100.f) == OSK_ROOF_OPEN);
}

int main() {
    esm::LoadOrder lo;
    std::string err;
    env::Database db;
    if (!lo.add_bytes("Test.esm", synthetic_esm(), &err) || !lo.build(&err) || !env::convert(lo, db, &err)) {
        std::printf("setup failed: %s\n", err.c_str());
        return 1;
    }
    test_parse(db);
    const Payload p = align_payload(env::serialize(db));
    test_init_rejects(p);
    OskEnv e;
    CHECK(osk_env_init(&e, p.data(), p.size) == OSK_OK);
    CHECK(osk_env_set_exterior(&e, ID_WORLD) == OSK_OK);
    CHECK(e.timescale == 30.0f);
    test_tod(e);
    test_continuity(e);
    test_sun(e);
    test_stars(e);
    test_ambient_and_grade(e);
    test_hdr_light(e);
    test_cloud_speed(e);
    test_transition(e);
    test_scripts(e);
    test_selection(p);
    test_moons(e);
    test_interior(e);
    test_eye_adaptation(e);
    test_roof_map();
    std::printf("%d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
