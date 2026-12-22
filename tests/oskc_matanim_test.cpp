// T-FXANIM: shader-property controllers -> OSKM v1.6 material animation tracks -> runtime block evaluation.
// Synthetic NIF bytes only (never Bethesda data). Covers: controller chain + NiFloatData parsing (linear / quadratic /
// constant keys), NiBlendFloatInterpolator resolved through an NiControllerSequence ("Idle"), variable -> target
// mapping, degrees -> cosine falloff, resampling tolerance and key cap, the table written by build_mesh (validation,
// material dedupe keyed on the tracks), and gfx/gfx_matanim.h (cycle math, piecewise-linear value, block patch) plus a
// HOST timing of one material evaluation.
#include "matanim.h"
#include "mesh.h"
#include "nif.h"
#include "util.h"

#include "gfx/gfx_matanim.h"
#include "world/synth_mesh.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace oska;

static int g_fail = 0;
#define CHECK(c)                                                                  \
    do {                                                                          \
        if (!(c)) {                                                               \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c); \
            g_fail++;                                                             \
        }                                                                         \
    } while (0)
#define NEAR(a, b, e) CHECK(std::fabs((double)(a) - (double)(b)) <= (e))

struct W {
    std::vector<u8> b;
    template <class T> void put(T v) { const u8 *p = (const u8 *)&v; b.insert(b.end(), p, p + sizeof v); }
    void u8_(u8 v) { put(v); }
    void u16_(u16 v) { put(v); }
    void u32_(u32 v) { put(v); }
    void s32_(s32 v) { put(v); }
    void f(f32 v) { put(v); }
    void raw(const void *p, size_t n) { b.insert(b.end(), (const u8 *)p, (const u8 *)p + n); }
    void str(const std::string &s) { raw(s.data(), s.size()); }
    void sized(const std::string &s) { u32_((u32)s.size()); str(s); }
};

struct NifBuilder {
    std::vector<std::string> types, strings;
    struct Block { u16 type; std::vector<u8> data; };
    std::vector<Block> blocks;
    u16 type_index(const std::string &t) {
        for (size_t i = 0; i < types.size(); i++) if (types[i] == t) return (u16)i;
        types.push_back(t);
        return (u16)(types.size() - 1);
    }
    u32 sidx(const std::string &s) {
        for (size_t i = 0; i < strings.size(); i++) if (strings[i] == s) return (u32)i;
        strings.push_back(s);
        return (u32)(strings.size() - 1);
    }
    s32 add(const std::string &t, const W &w) { blocks.push_back({type_index(t), w.b}); return (s32)blocks.size() - 1; }
    s32 reserve(const std::string &t) { blocks.push_back({type_index(t), {}}); return (s32)blocks.size() - 1; }
    void set(s32 b, const W &w) { blocks[(size_t)b].data = w.b; }
    void net(W &w, const std::string &name, s32 ctlr = -1) {
        w.u32_(sidx(name));
        w.u32_(0);
        w.s32_(ctlr);
    }
    std::vector<u8> finish(s32 root) {
        W w;
        w.str("Gamebryo File Format, Version 20.2.0.7\n");
        w.u32_(0x14020007);
        w.u8_(1);
        w.u32_(12);
        w.u32_((u32)blocks.size());
        w.u32_(83);
        for (int i = 0; i < 3; i++) { w.u8_(1); w.u8_(0); }
        w.u16_((u16)types.size());
        for (auto &t : types) w.sized(t);
        for (auto &b : blocks) w.u16_(b.type);
        for (auto &b : blocks) w.u32_((u32)b.data.size());
        w.u32_((u32)strings.size());
        w.u32_(64);
        for (auto &s : strings) w.sized(s);
        w.u32_(0);
        for (auto &b : blocks) w.raw(b.data.data(), b.data.size());
        w.u32_(1);
        w.s32_(root);
        return w.b;
    }
};

// NiFloatData: keys = {time, value[, in, out]} (key type 1 linear / 2 quadratic / 5 constant)
static s32 add_float_interp(NifBuilder &nb, u32 key_type, const std::vector<std::vector<f32>> &keys) {
    W d;
    d.u32_((u32)keys.size());
    d.u32_(key_type);
    for (auto &k : keys)
        for (f32 v : k) d.f(v);
    s32 data = nb.add("NiFloatData", d);
    W i;
    i.f(-3.402823466e38f);  // pose value "unset"
    i.s32_(data);
    return nb.add("NiFloatInterpolator", i);
}

// BSEffectShaderPropertyFloatController (NiTimeController + interpolator + controlled variable)
static s32 add_float_ctlr(NifBuilder &nb, s32 next, u16 flags, f32 freq, f32 phase, f32 start, f32 stop, s32 target,
                          s32 interp, u32 var) {
    W c;
    c.s32_(next);
    c.u16_(flags);
    c.f(freq); c.f(phase); c.f(start); c.f(stop);
    c.s32_(target);
    c.s32_(interp);
    c.u32_(var);
    return nb.add("BSEffectShaderPropertyFloatController", c);
}

static void effect_body(NifBuilder &nb, W &e, s32 ctlr) {
    nb.net(e, "", ctlr);
    e.u32_(SLSF1_USE_FALLOFF); e.u32_(SLSF2_VERTEX_COLORS);
    e.f(0); e.f(0); e.f(1); e.f(1);       // uv offset, uv scale
    e.sized("textures\\effects\\fxwhitewater01.dds");
    e.u8_(3); e.u8_(0); e.u8_(0); e.u8_(0);
    e.f(0.906f); e.f(0.259f); e.f(1.f); e.f(0.f);  // falloff start/stop (cosines), start/stop opacity
    e.f(1); e.f(1); e.f(1); e.f(0.8f);    // base colour rgba
    e.f(1.f);                             // emissive multiple
    e.f(0.f);
    e.sized("");
}

static s32 add_quad(NifBuilder &nb, const std::string &name, s32 shader, s32 alpha, f32 x) {
    std::vector<f32> pos = {x, 0, 0, x + 10, 0, 0, x, 10, 0, x + 10, 10, 0};
    W d;
    u32 nv = 4;
    d.s32_(0);
    d.u16_((u16)nv);
    d.u8_(0); d.u8_(0);
    d.u8_(1);
    for (f32 v : pos) d.f(v);
    d.u16_(1);
    d.u32_(0);
    d.u8_(1);
    for (u32 i = 0; i < nv; i++) { d.f(0); d.f(0); d.f(1); }
    for (int i = 0; i < 4; i++) d.f(0);
    d.u8_(0);
    for (u32 i = 0; i < nv; i++) { d.f(pos[i * 3] / 10.f); d.f(pos[i * 3 + 1] / 10.f); }
    d.u16_(0);
    d.s32_(-1);
    d.u16_(2); d.u32_(6); d.u8_(1);
    for (u16 t : {0, 1, 2, 2, 1, 3}) d.u16_(t);
    d.u16_(0);
    s32 db = nb.add("NiTriShapeData", d);
    W ts;
    nb.net(ts, name);
    ts.u32_(0x0E);
    for (int i = 0; i < 3; i++) ts.f(0);
    const f32 I[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    for (f32 v : I) ts.f(v);
    ts.f(1); ts.s32_(-1);
    ts.s32_(db); ts.s32_(-1); ts.u32_(0); ts.s32_(-1); ts.u8_(0); ts.s32_(shader); ts.s32_(alpha);
    return nb.add("NiTriShape", ts);
}

struct TestNif {
    std::vector<u8> bytes;
};

// Shape A and B share one effect property with 4 controllers (V scroll linear, U ease quadratic, falloff stop angle in
// degrees, alpha via a sequence with constant keys); shape C has an identical property whose V scroll runs at a
// different frequency (same OskMaterial bytes, different tracks -> must stay a separate material).
// forge: that sequence is a forge's "Bellows", and a second one, "Wait", keeps the alpha at 0 for as long as it goes on.
static TestNif make_nif(bool forge = false) {
    NifBuilder nb;
    s32 root = nb.reserve("BSFadeNode");
    s32 mgr = nb.reserve("NiControllerManager");
    s32 fx = nb.reserve("BSEffectShaderProperty");
    // controllers (chain order: V, U, falloff stop, alpha)
    s32 iv = add_float_interp(nb, 1, {{0.f, 0.f}, {2.f, 1.f}});
    s32 iu = add_float_interp(nb, 2, {{0.f, 0.f, 0.f, 0.f}, {4.f, 1.f, 0.f, 0.f}});  // ease in/out
    s32 ifo = add_float_interp(nb, 1, {{0.f, 60.f}, {1.f, 90.f}});
    W bl;
    bl.u16_(0); bl.f(0); bl.u32_(0);  // NiBlendFloatInterpolator (10 B; content ignored)
    s32 iblend = nb.add("NiBlendFloatInterpolator", bl);
    s32 c_alpha = add_float_ctlr(nb, -1, 0x0068, 1, 0, 0, 3, fx, iblend, 5);
    s32 c_fo = add_float_ctlr(nb, c_alpha, 0x0048, 1, 0, 0, 1, fx, ifo, 2);
    s32 c_u = add_float_ctlr(nb, c_fo, 0x004A /* reverse */, 1, 0, 0, 4, fx, iu, 6);
    s32 c_v = add_float_ctlr(nb, c_u, 0x0048, 1, 0, 0, 2, fx, iv, 8);
    W e;
    effect_body(nb, e, c_v);
    nb.set(fx, e);
    // sequence "Idle" drives the alpha controller (cycle CLAMP, 0..3 s): constant keys 1 -> 0.25 at t = 1
    s32 ialpha = add_float_interp(nb, 5, {{0.f, 1.f}, {1.f, 0.25f}});
    W sq;
    sq.u32_(nb.sidx(forge ? "Bellows" : "Idle"));
    sq.u32_(1);
    sq.u32_(1);
    sq.s32_(ialpha); sq.s32_(c_alpha); sq.u8_(0);
    for (int i = 0; i < 5; i++) sq.u32_(nb.sidx(""));
    sq.f(1); sq.s32_(-1); sq.u32_(2 /* clamp */); sq.f(1); sq.f(0); sq.f(3); sq.s32_(mgr); sq.u32_(nb.sidx(""));
    sq.u16_(0);
    s32 seq = nb.add("NiControllerSequence", sq);
    s32 wait = -1;
    if (forge) {
        s32 izero = add_float_interp(nb, 1, {{0.f, 0.f}, {2.f, 0.f}});
        W wq;
        wq.u32_(nb.sidx("Wait"));
        wq.u32_(1); wq.u32_(1);
        wq.s32_(izero); wq.s32_(c_alpha); wq.u8_(0);
        for (int i = 0; i < 5; i++) wq.u32_(nb.sidx(""));
        wq.f(1); wq.s32_(-1); wq.u32_(0 /* loop */); wq.f(1); wq.f(0); wq.f(2); wq.s32_(mgr); wq.u32_(nb.sidx(""));
        wq.u16_(0);
        wait = nb.add("NiControllerSequence", wq);
    }
    W mg;
    mg.s32_(-1); mg.u16_(0x48); mg.f(1); mg.f(0); mg.f(0); mg.f(3); mg.s32_(root);
    mg.u8_(1); mg.u32_(forge ? 2 : 1); mg.s32_(seq);
    if (forge) mg.s32_(wait);
    mg.s32_(-1);
    nb.set(mgr, mg);
    // property C: same values, V scroll at frequency 2
    s32 iv2 = add_float_interp(nb, 1, {{0.f, 0.f}, {2.f, 1.f}});
    s32 fx2 = nb.reserve("BSEffectShaderProperty");
    s32 c_v2 = add_float_ctlr(nb, -1, 0x0048, 2, 0, 0, 2, fx2, iv2, 8);
    W e2;
    effect_body(nb, e2, c_v2);
    nb.set(fx2, e2);
    W ap;
    nb.net(ap, "");
    ap.u16_(0x00ED);  // blend src alpha / inv src alpha
    ap.u8_(0);
    s32 alpha = nb.add("NiAlphaProperty", ap);
    s32 sa = add_quad(nb, "A", fx, alpha, 0), sb = add_quad(nb, "B", fx, alpha, 20), sc = add_quad(nb, "C", fx2, alpha, 40);
    W r;
    nb.net(r, "Root", mgr);
    r.u32_(0x0E);
    for (int i = 0; i < 3; i++) r.f(0);
    const f32 I[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    for (f32 v : I) r.f(v);
    r.f(1); r.s32_(-1);
    r.u32_(3); r.s32_(sa); r.s32_(sb); r.s32_(sc);
    r.u32_(0);
    nb.set(root, r);
    return TestNif{nb.finish(root)};
}

static void test_parse() {
    TestNif t = make_nif();
    NifFile nf;
    std::string err;
    CHECK(nif_parse(t.bytes.data(), t.bytes.size(), nf, err));
    if (!err.empty()) std::fprintf(stderr, "  nif err: %s\n", err.c_str());
    CHECK(nf.stats.size_mismatch == 0);
    for (auto &m : nf.stats.size_mismatch_types) std::fprintf(stderr, "  size mismatch %s\n", m.c_str());
    CHECK(nf.geoms.size() == 3);
    if (nf.geoms.size() != 3) return;
    const NifMaterial &m = nf.geoms[0].mat;
    CHECK(m.has_controller && m.anims.size() == 4 && m.anim_unparsed == 0);
    if (m.anims.size() != 4) return;
    CHECK(m.anims[0].variable == 8 && m.anims[0].key_type == 1 && m.anims[0].key_count == 2 && m.anims[0].cycle() == 0);
    CHECK(m.anims[1].variable == 6 && m.anims[1].key_type == 2 && m.anims[1].cycle() == 1);
    CHECK(m.anims[2].variable == 2 && m.anims[2].stop == 1.f);
    // manager-controlled alpha: interpolator + timing from the "Idle" sequence
    const NifShaderAnim &al = m.anims[3];
    CHECK(al.variable == 5 && al.sequence == "Idle" && al.interp_type == "NiFloatInterpolator");
    CHECK(al.key_type == 5 && al.key_count == 2 && al.cycle() == 2 && al.stop == 3.f);
    // curve values: quadratic ease (zero tangents) = smoothstep; constant = step
    f32 v[3];
    nif_anim_value(m.anims[1], 2.f, v);
    NEAR(v[0], 0.5f, 1e-6);
    nif_anim_value(m.anims[1], 1.f, v);
    NEAR(v[0], 3 * 0.0625f - 2 * 0.015625f, 1e-6);
    nif_anim_value(al, 0.99f, v);
    NEAR(v[0], 1.f, 0);
    nif_anim_value(al, 1.0f, v);
    NEAR(v[0], 0.25f, 0);
    CHECK(nf.geoms[2].mat.anims.size() == 1 && nf.geoms[2].mat.anims[0].frequency == 2.f);
}

// A forge nobody works at shows its "Wait" sequence, also where that keeps a channel at 0; not "Bellows", the first.
static void test_forge_rest() {
    TestNif t = make_nif(true);
    NifFile nf;
    std::string err;
    CHECK(nif_parse(t.bytes.data(), t.bytes.size(), nf, err) && nf.geoms.size() == 3);
    if (nf.geoms.size() != 3 || nf.geoms[0].mat.anims.size() != 4) { CHECK(false); return; }
    const NifShaderAnim &al = nf.geoms[0].mat.anims[3];
    CHECK(al.sequence == "Wait" && al.cycle() == 0 && al.stop == 2.f);
    f32 v[3];
    nif_anim_value(al, 0.5f, v);
    NEAR(v[0], 0.f, 0);
}

static void test_sampling() {
    // quadratic keys whose tangents equal the segment delta (a linear scroll authored as Bezier) stay 2 keys
    NifShaderAnim a;
    a.ncomp = 1;
    a.flags = 8;
    a.key_type = 2;
    a.key_count = 2;
    a.keys = {0.f, 0.f, -1.f, -1.f, 5.333f, -1.f, -1.f, -1.f};
    std::vector<OskMatAnimKey> k;
    bool rs = false;
    CHECK(sample_shader_anim(a, false, 1e-3f, OSK_MATANIM_MAX_KEYS, k, &rs));
    CHECK(k.size() == 2);
    // the ease curve needs more keys, all within tolerance, capped
    a.keys = {0.f, 0.f, 0.f, 0.f, 4.f, 1.f, 0.f, 0.f};
    CHECK(sample_shader_anim(a, false, 0.005f, OSK_MATANIM_MAX_KEYS, k, &rs));
    CHECK(k.size() > 2 && k.size() <= OSK_MATANIM_MAX_KEYS && rs);
    f32 maxe = 0;
    for (int i = 0; i <= 400; i++) {
        f32 t = 4.f * i / 400.f, ref[3], got = 0;
        nif_anim_value(a, t, ref);
        for (size_t j = 0; j + 1 < k.size(); j++)
            if (t >= k[j].time && t <= k[j + 1].time) {
                f32 u = (t - k[j].time) / (k[j + 1].time - k[j].time);
                got = k[j].value[0] + (k[j + 1].value[0] - k[j].value[0]) * u;
                break;
            }
        maxe = std::max(maxe, std::fabs(got - ref[0]));
    }
    CHECK(maxe <= 0.0055f);
    std::printf("  ease 0..1 over 4 s: %zu keys, max error %.4f (tol 0.005)\n", k.size(), maxe);
    // a tight tolerance is relaxed until it fits the key cap
    bool raised = false;
    CHECK(sample_shader_anim(a, false, 1e-7f, 8, k, &rs, &raised));
    CHECK(k.size() <= 8 && raised);
    // degrees -> cosine, constant keys -> step pairs
    NifShaderAnim d;
    d.ncomp = 1;
    d.flags = 8;
    d.key_type = 5;
    d.key_count = 3;
    d.keys = {0.f, 0.f, 1.f, 60.f, 2.f, 90.f};
    CHECK(sample_shader_anim(d, true, 1e-4f, OSK_MATANIM_MAX_KEYS, k));
    CHECK(k.size() == 5);
    NEAR(k[0].value[0], 1.f, 1e-6);
    CHECK(k[1].time == 1.f && k[1].value[0] == k[0].value[0]);
    NEAR(k[2].value[0], 0.5f, 1e-6);
    NEAR(k[4].value[0], 0.f, 1e-6);
    // unset pose value without keys -> no track
    NifShaderAnim u;
    u.value[0] = -3.402823466e38f;
    CHECK(!sample_shader_anim(u, false, 1e-3f, 32, k));
}

static void test_runtime_math() {
    OskMatAnimTrack t{};
    t.frequency = 1;
    t.start = 1;
    t.stop = 3;
    t.cycle = OSK_MATANIM_LOOP;
    NEAR(osk_matanim_time(&t, 0.5f), 2.5f, 1e-6);  // wraps below start
    NEAR(osk_matanim_time(&t, 3.5f), 1.5f, 1e-6);
    t.cycle = OSK_MATANIM_REVERSE;
    NEAR(osk_matanim_time(&t, 3.5f), 2.5f, 1e-6);  // ping-pong
    NEAR(osk_matanim_time(&t, 5.5f), 1.5f, 1e-6);
    t.cycle = OSK_MATANIM_CLAMP;
    NEAR(osk_matanim_time(&t, 10.f), 3.f, 0);
    NEAR(osk_matanim_time(&t, -10.f), 1.f, 0);
    t.cycle = OSK_MATANIM_LOOP;
    t.frequency = 2;
    t.phase = 0.5f;
    NEAR(osk_matanim_time(&t, 1.f), 2.5f, 1e-6);   // 1 * 2 + 0.5
    t.stop = t.start;
    NEAR(osk_matanim_time(&t, 7.f), 1.f, 0);       // empty span
    OskMatAnimKey k[3] = {{0, {0, 0, 0}}, {1, {2, 4, 6}}, {1, {10, 10, 10}}};
    OskMatAnimTrack s{};
    s.key_count = 3;
    f32 v[3];
    osk_matanim_value(&s, k, 0.5f, v);
    NEAR(v[0], 1.f, 1e-6);
    NEAR(v[2], 3.f, 1e-6);
    osk_matanim_value(&s, k, 1.f, v);
    NEAR(v[0], 10.f, 0);                           // step at equal times
    osk_matanim_value(&s, k, -1.f, v);
    NEAR(v[0], 0.f, 0);
}

static void test_mesh_and_eval() {
    TestNif t = make_nif();
    NifFile nf;
    std::string err;
    CHECK(nif_parse(t.bytes.data(), t.bytes.size(), nf, err));
    MeshOptions opt;
    MeshResult mr;
    CHECK(build_mesh(nf, "meshes/effects/test_fx.nif", opt, mr, err));
    CHECK(validate_oskm(mr.payload.data(), mr.payload.size()).empty());
    OskMeshHeader h;
    std::memcpy(&h, mr.payload.data(), sizeof h);
    CHECK(h.flags & OSK_MESH_F_MATANIM);
    CHECK(osk_synth_kind(&h) == 0);  // reserved[1] is the table offset, not a synthetic kind
    CHECK(h.material_count == 2);    // A+B share one material; C differs only by its tracks
    CHECK(mr.stats.matanim_materials == 2 && mr.stats.matanim.tracks == 5 && mr.stats.matanim.dropped == 0);
    const OskMatAnimTable *at = osk_matanim_table((const OskMeshHeader *)mr.payload.data(), (u32)mr.payload.size());
    CHECK(at != nullptr);
    if (!at) return;
    CHECK(at->material_count == 2 && at->track_count == 5);
    const OskMaterial *mats = (const OskMaterial *)(mr.payload.data() + h.material_offset);
    const OskMatAnimMaterial *am = osk_matanim_find(at, 0);
    CHECK(am && am->track_count == 4);
    if (!am) return;
    const OskMatAnimTrack *tr = osk_matanim_tracks(at) + am->track_first;
    CHECK(tr[0].target == OSK_MATANIM_UV_OFFSET_V && tr[1].target == OSK_MATANIM_UV_OFFSET_U &&
          tr[2].target == OSK_MATANIM_FALLOFF_STOP && tr[3].target == OSK_MATANIM_ALPHA);
    CHECK(tr[0].key_count == 2 && tr[1].cycle == OSK_MATANIM_REVERSE && tr[3].cycle == OSK_MATANIM_CLAMP);
    // evaluate like the renderer: rest block slots we check start from a sentinel
    const OskMaterial &m = mats[am->material];
    auto eval = [&](f32 clock, f32 out[OSK_M_COUNT][4]) {
        for (int i = 0; i < OSK_M_COUNT; i++)
            for (int c = 0; c < 4; c++) out[i][c] = -99.f;
        osk_matanim_eval(out, &m, tr, am->track_count, osk_matanim_keys(at), clock);
    };
    f32 b[OSK_M_COUNT][4];
    eval(0.5f, b);
    NEAR(b[OSK_M_UV][3], 0.25f, 1e-6);   // V offset: 0 -> 1 over 2 s
    NEAR(b[OSK_M_UV][0], 1.f, 0);        // scale passes through from the rest values
    NEAR(b[OSK_M_EMIT][3], 1.f, 0);      // alpha 1 until t = 1 (constant keys)
    NEAR(b[OSK_M_EXTRA0][2], 1.f, 1e-6); // falloff opacities from rest
    f32 cs = 0.906f, ce = std::cos(75.f * 3.14159265f / 180.f);  // stop angle 60 -> 90 deg: 75 at t = 0.5
    NEAR(b[OSK_M_EXTRA0][0], 1.f / (cs - ce), 0.02);
    CHECK(b[OSK_M_EMIT][0] == -99.f);    // emissive untouched (no colour / multiple track)
    eval(2.5f, b);
    NEAR(b[OSK_M_UV][3], 0.25f, 1e-6);   // looped
    NEAR(b[OSK_M_UV][2], 0.68359375f, 0.006);  // U ease at 2.5 s = smoothstep(0.625)
    NEAR(b[OSK_M_EMIT][3], 0.25f, 0);    // after the step
    eval(1000.f, b);
    NEAR(b[OSK_M_EMIT][3], 0.25f, 0);    // clamp holds the end value
    eval(5.f, b);                        // U reverse: 5 s -> 3 s on the way back
    NEAR(b[OSK_M_UV][2], 0.84375f, 0.006);
    // material C: V at frequency 2
    const OskMatAnimMaterial *am2 = osk_matanim_find(at, 1);
    CHECK(am2 && am2->track_count == 1);
    if (am2) {
        for (int i = 0; i < OSK_M_COUNT; i++)
            for (int c = 0; c < 4; c++) b[i][c] = 0;
        osk_matanim_eval(b, &mats[1], osk_matanim_tracks(at) + am2->track_first, 1, osk_matanim_keys(at), 0.5f);
        NEAR(b[OSK_M_UV][3], 0.5f, 1e-6);
    }
    // a corrupt table is rejected by both validators
    std::vector<u8> bad = mr.payload;
    OskMatAnimTrack *bt = (OskMatAnimTrack *)(bad.data() + h.reserved[1] + sizeof(OskMatAnimTable) +
                                              at->material_count * sizeof(OskMatAnimMaterial));
    bt->key_count = 200;
    CHECK(!validate_oskm(bad.data(), bad.size()).empty());
    CHECK(osk_matanim_table((const OskMeshHeader *)bad.data(), (u32)bad.size()) == nullptr);
    // pre-v1.6 payload: no flag -> no table, reserved[1] untouched
    OskMeshHeader old = h;
    old.flags &= (u16)~OSK_MESH_F_MATANIM;
    old.reserved[1] = 0;
    CHECK(osk_matanim_table(&old, (u32)mr.payload.size()) == nullptr);

    // HOST timing: one material per frame (4 tracks) and a worst case (8 tracks x 32 keys)
    const int N = 200000;
    f32 sink = 0;
    auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < N; i++) {
        osk_matanim_eval(b, &m, tr, am->track_count, osk_matanim_keys(at), (f32)i * 0.0333f);
        sink += b[OSK_M_UV][3];
    }
    double ns4 = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count() / N;
    std::vector<OskMatAnimTrack> wt(8);
    std::vector<OskMatAnimKey> wk(8 * OSK_MATANIM_MAX_KEYS);
    for (u32 i = 0; i < 8; i++) {
        wt[i] = OskMatAnimTrack{};
        wt[i].target = (u8)(i % 6);
        wt[i].frequency = 1;
        wt[i].stop = 10;
        wt[i].components = 1;
        wt[i].key_first = (u16)(i * OSK_MATANIM_MAX_KEYS);
        wt[i].key_count = OSK_MATANIM_MAX_KEYS;
        for (u32 j = 0; j < OSK_MATANIM_MAX_KEYS; j++) wk[i * OSK_MATANIM_MAX_KEYS + j] = {10.f * j / 31.f, {(f32)(j % 3), 0, 0}};
    }
    t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < N; i++) {
        osk_matanim_eval(b, &m, wt.data(), 8, wk.data(), (f32)i * 0.0333f);
        sink += b[OSK_M_UV][3];
    }
    double ns8 = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count() / N;
    std::printf("  HOST eval: %.0f ns per material (4 tracks), %.0f ns worst case (8 tracks x 32 keys) [checksum %.1f]\n",
                ns4, ns8, (double)sink);
}

int main() {
    test_parse();
    test_forge_rest();
    test_sampling();
    test_runtime_math();
    test_mesh_and_eval();
    if (g_fail) {
        std::fprintf(stderr, "test_oskc_matanim: %d failures\n", g_fail);
        return 1;
    }
    std::printf("test_oskc_matanim: OK\n");
    return 0;
}
