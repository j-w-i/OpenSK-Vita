// engine/anim runtime tests: OSKA quantisation round-trip bounds, runtime sampling vs the converter's
// double-precision reference sampler, blending, model matrices, skinning, looping event dispatch, root motion.
#include "anim_build.h"
#include "anim/anim.h"
#include "anim_test.h"

#include <algorithm>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

using namespace oskanim;

namespace {

using Gen = std::function<void(u32 track, u32 frame, double t[3], double q[4], double &s)>;

// Synthetic source animation: degree-1 B-splines through per-frame keys (so key values are exact).
HkxSplineAnim make_anim(u32 tracks, u32 frames, double fps, const Gen &gen) {
    HkxSplineAnim a;
    a.num_tracks = tracks;
    a.num_frames = frames;
    a.num_blocks = 1;
    a.max_frames_per_block = frames + 1;
    a.frame_duration = (f32)(1.0 / fps);
    a.duration = (f32)((frames - 1) / fps);
    a.block_duration = a.duration;
    a.blocks.resize(1);
    a.blocks[0].resize(tracks);
    for (u32 t = 0; t < tracks; t++) {
        HkxTrackBlock &tb = a.blocks[0][t];
        HkxCurve *cv[3] = {&tb.pos, &tb.rot, &tb.scl};
        int dims[3] = {3, 4, 3};
        for (int c = 0; c < 3; c++) {
            cv[c]->degree = 1;
            cv[c]->dims = dims[c];
            cv[c]->knots.push_back(0);
            for (u32 f = 0; f < frames; f++) cv[c]->knots.push_back((f32)f);
            cv[c]->knots.push_back((f32)(frames - 1));
        }
        for (u32 f = 0; f < frames; f++) {
            double tt[3], q[4], s = 1;
            gen(t, f, tt, q, s);
            tb.pos.cps.insert(tb.pos.cps.end(), tt, tt + 3);
            tb.rot.cps.insert(tb.rot.cps.end(), q, q + 4);
            for (int k = 0; k < 3; k++) tb.scl.cps.push_back(s);
        }
    }
    return a;
}

HkxSkeleton make_chain(u32 n) {
    HkxSkeleton sk;
    sk.name = "chain";
    for (u32 i = 0; i < n; i++) {
        sk.bones.push_back(i == 0 ? "NPC Root [Root]" : "NPC Bone" + std::to_string(i));
        sk.parents.push_back((s16)(i == 0 ? -1 : (int)i - 1));
        HkxQs q;
        q.t[2] = i ? 10.0f : 0.0f;
        sk.ref_pose.push_back(q);
    }
    return sk;
}

struct Built {
    std::vector<u8> osks, oska;
    OskAnimSkeleton s;
    OskAnimClip c;
    AnimStats st;
};

bool build(const HkxSkeleton &sk, const HkxSplineAnim &a, Built &B, bool adaptive = false) {
    AnimBuildOptions opt;
    opt.adaptive_rate = adaptive;
    std::string err;
    HkxBinding bind;
    B.oska = anim_build_oska(sk, 1, a, bind, opt, &B.st, &err);
    B.osks = anim_build_osks(sk, opt);
    if (B.oska.empty()) { std::fprintf(stderr, "build: %s\n", err.c_str()); return false; }
    return osk_anim_skeleton_bind(&B.s, B.osks.data(), (u32)B.osks.size(), 1) == OSK_OK &&
           osk_anim_clip_bind(&B.c, B.oska.data(), (u32)B.oska.size()) == OSK_OK;
}

static OskAnimPose g_pa, g_pb, g_pc;

void test_roundtrip_and_reference() {
    const u32 T = 6, F = 40;
    ARng r;
    std::vector<double> keys(T * F * 8);
    for (u32 t = 0; t < T; t++)
        for (u32 f = 0; f < F; f++) {
            double *k = &keys[(t * F + f) * 8];
            r.quat(k + 3);
            for (int c = 0; c < 3; c++) k[c] = r.range(-120, 120);
            k[7] = 1;
        }
    HkxSplineAnim a = make_anim(T, F, 30, [&](u32 t, u32 f, double tt[3], double q[4], double &s) {
        const double *k = &keys[(t * F + f) * 8];
        std::memcpy(tt, k, 24);
        std::memcpy(q, k + 3, 32);
        s = 1;
    });
    HkxSkeleton sk = make_chain(T);
    Built B;
    ACHECK(build(sk, a, B));
    ACHECK(B.st.rot_dyn == T && B.st.trans_dyn == T);
    // at keys: quantisation error only
    double max_rot = 0, max_tr = 0;
    for (u32 f = 0; f < F; f++) {
        osk_anim_pose_bind(&B.s, &g_pa);
        osk_anim_sample(&B.c, (f32)(f / 30.0), &g_pa);
        for (u32 t = 0; t < T; t++) {
            const double *k = &keys[(t * F + f) * 8];
            double q[4] = {g_pa.qx[t], g_pa.qy[t], g_pa.qz[t], g_pa.qw[t]};
            max_rot = std::max(max_rot, quat_angle_deg(q, k + 3));
            max_tr = std::max({max_tr, std::fabs(g_pa.tx[t] - k[0]), std::fabs(g_pa.ty[t] - k[1]), std::fabs(g_pa.tz[t] - k[2])});
        }
    }
    std::printf("OSKA s16 rotation round trip max error %.5f deg, u16 translation max error %.5f units (range 240)\n", max_rot, max_tr);
    ACHECK(max_rot < 0.01);
    ACHECK(max_tr < 240.0 / 65535.0 + 1e-3);
    // runtime (float) vs converter reference sampler (double) at random times, incl. out of range
    RefPose ref;
    ref.init(sk);
    double max_q = 0, max_t = 0;
    for (int i = 0; i < 500; i++) {
        double time = r.range(-0.1, a.duration + 0.1);
        osk_anim_pose_bind(&B.s, &g_pa);
        osk_anim_sample(&B.c, (f32)time, &g_pa);
        ACHECK(anim_ref_sample(B.oska.data(), B.oska.size(), time, ref));
        for (u32 t = 0; t < T; t++) {
            double q[4] = {g_pa.qx[t], g_pa.qy[t], g_pa.qz[t], g_pa.qw[t]};
            max_q = std::max(max_q, quat_angle_deg(q, &ref.q[t * 4]));
            max_t = std::max({max_t, std::fabs(g_pa.tx[t] - ref.t[t * 3]), std::fabs(g_pa.ty[t] - ref.t[t * 3 + 1]),
                              std::fabs(g_pa.tz[t] - ref.t[t * 3 + 2])});
        }
    }
    ACHECK(max_q < 0.02);
    ACHECK(max_t < 1e-3);
    // model matrices vs reference positions
    osk_anim_pose_bind(&B.s, &g_pa);
    osk_anim_sample(&B.c, 0.37f, &g_pa);
    anim_ref_sample(B.oska.data(), B.oska.size(), 0.37, ref);
    std::vector<double> pos;
    anim_ref_model_positions(sk, ref, pos);
    OskAnimMat34 m[8];
    osk_anim_model_matrices(&B.s, &g_pa, m);
    for (u32 i = 0; i < T; i++) {
        ANEAR(m[i][3], pos[i * 3], 2e-3);
        ANEAR(m[i][7], pos[i * 3 + 1], 2e-3);
        ANEAR(m[i][11], pos[i * 3 + 2], 2e-3);
        // rotation part orthonormal (unit scale)
        for (int rr = 0; rr < 3; rr++) {
            double l = m[i][rr * 4] * m[i][rr * 4] + m[i][rr * 4 + 1] * m[i][rr * 4 + 1] + m[i][rr * 4 + 2] * m[i][rr * 4 + 2];
            ANEAR(l, 1.0, 1e-4);
        }
    }
}

void test_static_detection_and_rate() {
    // track 0: equal to bind (omitted), track 1: static non-bind, track 2: slow rotation (10 Hz is enough)
    HkxSkeleton sk = make_chain(3);
    HkxSplineAnim a = make_anim(3, 61, 30, [&](u32 t, u32 f, double tt[3], double q[4], double &s) {
        tt[0] = tt[1] = 0;
        tt[2] = t ? 10 : 0;
        q[0] = q[1] = q[2] = 0;
        q[3] = 1;
        s = 1;
        if (t == 1) quat_axis_angle(1, 0, 0, 30, q);
        if (t == 2) quat_axis_angle(0, 0, 1, 20.0 * f / 60.0, q);  // 20 deg over 2 s, linear
    });
    Built B;
    ACHECK(build(sk, a, B));
    ACHECK(B.st.rot_bind == 1 && B.st.rot_static == 1 && B.st.rot_dyn == 1);
    ACHECK(B.st.trans_bind == 3 && B.st.scale_bind == 3);
    Built R;
    ACHECK(build(sk, a, R, true));
    std::printf("adaptive rate: %.1f Hz -> %.1f Hz, %u -> %u bytes\n", B.st.fps, R.st.fps, B.st.out_bytes, R.st.out_bytes);
    ACHECK(R.st.fps < 11.0f && R.st.out_bytes < B.st.out_bytes);
    ACHECK(R.c.duration == B.c.duration);
}

void set_q(OskAnimPose &p, u32 i, const double *q) {
    p.qx[i] = (f32)q[0]; p.qy[i] = (f32)q[1]; p.qz[i] = (f32)q[2]; p.qw[i] = (f32)q[3];
}

void test_blend() {
    double qa[4], qb[4], qm[4];
    quat_axis_angle(0, 0, 1, 0, qa);
    quat_axis_angle(0, 0, 1, 90, qb);
    quat_axis_angle(0, 0, 1, 45, qm);
    set_q(g_pa, 0, qa);
    set_q(g_pb, 0, qb);
    // second bone: b stored in the opposite hemisphere -> must still take the short arc
    set_q(g_pa, 1, qa);
    double nb[4] = {-qb[0], -qb[1], -qb[2], -qb[3]};
    set_q(g_pb, 1, nb);
    for (u32 i = 0; i < 2; i++) {
        g_pa.tx[i] = 0; g_pa.ty[i] = 2; g_pa.tz[i] = 4; g_pa.s[i] = 1;
        g_pb.tx[i] = 10; g_pb.ty[i] = 2; g_pb.tz[i] = 0; g_pb.s[i] = 2;
    }
    osk_anim_blend(&g_pc, &g_pa, &g_pb, 0.5f, 2);
    for (u32 i = 0; i < 2; i++) {
        double q[4] = {g_pc.qx[i], g_pc.qy[i], g_pc.qz[i], g_pc.qw[i]};
        ACHECK(quat_angle_deg(q, qm) < 1e-3);
        ANEAR(g_pc.tx[i], 5, 1e-6); ANEAR(g_pc.ty[i], 2, 1e-6); ANEAR(g_pc.tz[i], 2, 1e-6); ANEAR(g_pc.s[i], 1.5, 1e-6);
    }
    osk_anim_blend(&g_pc, &g_pa, &g_pb, 0.0f, 2);
    ANEAR(g_pc.tx[0], 0, 1e-7);
    ANEAR(g_pc.qw[0], 1, 1e-6);
    // aliasing out == a
    g_pc = g_pa;
    osk_anim_blend(&g_pc, &g_pc, &g_pb, 1.0f, 2);
    ANEAR(g_pc.tx[0], 10, 1e-6);
    double q[4] = {g_pc.qx[0], g_pc.qy[0], g_pc.qz[0], g_pc.qw[0]};
    ACHECK(quat_angle_deg(q, qb) < 1e-3);
}

void test_skin() {
    OskAnimMat34 model[1] = {{0, -1, 0, 5, 1, 0, 0, 6, 0, 0, 1, 7}};  // 90 deg about z, translated
    OskAnimMat34 inv[1] = {{0, 1, 0, -6, -1, 0, 0, 5, 0, 0, 1, -7}};
    OskAnimMat34 out[1];
    u16 pal[1] = {0};
    osk_anim_skin_matrices(model, pal, inv, 1, out);
    const float id[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    for (int i = 0; i < 12; i++) ANEAR(out[0][i], id[i], 1e-6);
}

struct EvLog {
    int count[8] = {0};
    const OskAnimClip *c = nullptr;
};
void on_event(void *user, const OskAnimEvent *ev, const char *text) {
    EvLog *L = (EvLog *)user;
    const OskAnimEvent *base = (const OskAnimEvent *)(L->c->base + L->c->hdr->events_offset);
    L->count[ev - base]++;
    (void)text;
}

void test_events_and_root_motion() {
    // 1 s clip @32 Hz (exact binary fractions), root translates +10 in x linearly, events at 0, 0.125, 0.5, 1.0
    HkxSkeleton sk = make_chain(2);
    HkxSplineAnim a = make_anim(2, 33, 32, [&](u32 t, u32 f, double tt[3], double q[4], double &s) {
        tt[0] = t == 0 ? 10.0 * f / 32.0 : 0;
        tt[1] = 0;
        tt[2] = t ? 10 : 0;
        quat_axis_angle(0, 0, 1, t == 0 ? 90.0 * f / 32.0 : 0, q);
        s = 1;
    });
    a.annotation_tracks.resize(1);
    a.annotation_track_names.push_back("");
    for (float t : {0.5f, 0.0f, 1.0f, 0.125f}) a.annotation_tracks[0].push_back({t, "E" + std::to_string(t)});
    Built B;
    ACHECK(build(sk, a, B));
    ACHECK(B.c.hdr->event_count == 4);
    EvLog L;
    L.c = &B.c;
    // 3 loops in 1/8 s steps
    f32 t = 0;
    u32 total = 0;
    for (int i = 0; i < 24; i++) {
        total += osk_anim_events(&B.c, t, 0.125f, 1, on_event, &L);
        t = osk_anim_time(&B.c, t + 0.125f, 1);
    }
    ACHECK(total == 12);
    for (int i = 0; i < 4; i++) ACHECK(L.count[i] == 3);  // sorted: 0, 0.125, 0.5, 1.0
    // one call spanning > 1 loop
    EvLog L2;
    L2.c = &B.c;
    ACHECK(osk_anim_events(&B.c, 0.25f, 1.5f, 1, on_event, &L2) == 5);  // 0.5, 1.0 | 0, 0.125, 0.5 (stop < 0.75)
    // non-looping: end event fires once, then never again
    EvLog L3;
    L3.c = &B.c;
    ACHECK(osk_anim_events(&B.c, 0.9f, 0.5f, 0, on_event, &L3) == 1);
    ACHECK(osk_anim_events(&B.c, 1.0f, 0.5f, 0, on_event, &L3) == 0);
    ACHECK(osk_anim_events(&B.c, 0.0f, 0.0f, 1, on_event, &L3) == 0);

    float dp[3], dyaw;
    osk_anim_root_motion(&B.c, &B.s, 0.5f, 1.5f, 1, dp, &dyaw);
    ANEAR(dp[0], 15.0, 0.01);  // 5 to the end of the loop + one full 10
    ANEAR(dp[1], 0.0, 1e-4);
    ANEAR(dyaw, 1.5 * 3.14159265 / 2, 0.01);
    osk_anim_root_motion(&B.c, &B.s, 0.25f, 0.5f, 0, dp, &dyaw);
    ANEAR(dp[0], 5.0, 0.01);
    float q[4], tr[3];
    ACHECK(osk_anim_sample_bone(&B.c, 0, 0.5f, q, tr) == 1);
    ANEAR(tr[0], 5.0, 0.01);
}

void test_root_keys() {
    // behaviour root motion (OSK_ANIM_F_ROOT_MOTION): 100 units forward (+Y) and 0.5 rad yaw over 1 s
    HkxSkeleton sk = make_chain(2);
    HkxSplineAnim a = make_anim(2, 31, 30, [&](u32 t, u32 f, double tt[3], double q[4], double &s) {
        tt[0] = tt[1] = 0;
        tt[2] = t ? 10 : 0;
        quat_axis_angle(1, 0, 0, t ? 30.0 * f / 30.0 : 0, q);
        s = 1;
    });
    AnimExtras x;
    x.root.push_back({0.0f, {0, 0, 0}, 0.0f});
    x.root.push_back({1.0f, {0, 100, 0}, 0.5f});
    x.events.push_back({0.5f, "HitFrame"});
    AnimBuildOptions opt;
    opt.adaptive_rate = false;
    AnimStats st;
    std::string err;
    HkxBinding bind;
    std::vector<u8> pl = anim_build_oska(sk, 1, a, bind, opt, &st, &err, &x);
    std::vector<u8> sp = anim_build_osks(sk, opt);
    OskAnimClip c;
    OskAnimSkeleton s;
    ACHECK(osk_anim_clip_bind(&c, pl.data(), (u32)pl.size()) == OSK_OK);
    ACHECK(osk_anim_skeleton_bind(&s, sp.data(), (u32)sp.size(), 1) == OSK_OK);
    ACHECK((c.hdr->flags & OSK_ANIM_F_ROOT_MOTION) && c.hdr->root_key_count == 2);
    ACHECK(c.hdr->event_count == 1 && st.behavior_events == 1);
    float dp[3], dy;
    osk_anim_root_motion(&c, &s, 0.25f, 0.25f, 0, dp, &dy);
    ANEAR(dp[1], 25.0, 1e-3);
    ANEAR(dy, 0.125, 1e-5);
    osk_anim_root_motion(&c, &s, 0.75f, 0.5f, 1, dp, &dy);  // wraps: 25 + 25
    ANEAR(dp[1], 50.0, 1e-3);
}

void test_permuted_clip_binding() {
    HkxSkeleton source = make_chain(5);
    source.parents[3] = -1; // a second root lets the named motion root move to a different index
    const u32 target_index[] = {2, 3, 4, 0, 1};
    HkxSkeleton target = source;
    for (u32 b = 0; b < 5; b++) {
        u32 i = target_index[b];
        target.bones[i] = source.bones[b];
        target.ref_pose[i] = source.ref_pose[b];
        target.parents[i] = source.parents[b] < 0 ? -1 : (s16)target_index[source.parents[b]];
    }
    auto a = make_anim(5, 5, 10, [&](u32 b, u32 f, double tr[3], double q[4], double &scale) {
        for (int i = 0; i < 3; i++) tr[i] = source.ref_pose[b].t[i];
        if (b == 0) {
            tr[0] += f * 2;
            quat_axis_angle(0, 0, 1, f * 10, q);
            scale = 1.0 + f * 0.05;
        } else if (b == 1) {
            tr[1] += 7;
            quat_axis_angle(1, 0, 0, 30, q);
            scale = 1.2;
        } else {
            quat_axis_angle(0, 0, 1, 0, q);
        }
    });
    Built src;
    ACHECK(build(source, a, src));
    const OskAnimHeader *h = src.c.hdr;
    ACHECK(h->rot_groups == 1 && h->trans_groups == 1 && h->scale_groups == 1);
    ACHECK(h->rot_static_count == 1 && h->trans_static_count == 1 && h->scale_static_count == 1);
    auto osks = anim_build_osks(target, AnimBuildOptions{});
    OskAnimSkeleton dst;
    ACHECK(osk_anim_skeleton_bind(&dst, osks.data(), (u32)osks.size(), 2) == OSK_OK);
    ACHECK(dst.hdr->root_bone == target_index[0]);
    ACHECK(!osk_anim_clip_matches(&src.c, &src.s, &dst));
    ACHECK(!osk_anim_clip_matches(&src.c, &dst, &dst)); // the key identifies the source rig
    OskAnimClip remapped{};
    ACHECK(!osk_anim_clip_remap(&remapped, &src.c, &src.s, &dst, nullptr));
    std::vector<u16> tables(osk_anim_clip_remap_bytes(&src.c) / sizeof(u16));
    ACHECK(osk_anim_clip_remap(&remapped, &src.c, &src.s, &dst, tables.data()));
    ACHECK(remapped.remap == tables.data() && osk_anim_clip_matches(&remapped, nullptr, &dst));
    ACHECK(!osk_anim_clip_matches(&remapped, &src.s, &src.s));

    constexpr float time = 0.15f;
    osk_anim_pose_bind(&src.s, &g_pa);
    osk_anim_pose_bind(&dst, &g_pb);
    osk_anim_sample(&src.c, time, &g_pa);
    osk_anim_sample(&remapped, time, &g_pb);
    OskAnimMat34 src_model[5], dst_model[5];
    osk_anim_model_matrices(&src.s, &g_pa, src_model);
    osk_anim_model_matrices(&dst, &g_pb, dst_model);
    for (u32 b = 0; b < 5; b++)
        for (int j = 0; j < 12; j++) ANEAR(dst_model[target_index[b]][j], src_model[b][j], 1e-5);
    float tr[3], yaw;
    osk_anim_root_motion(&remapped, &dst, 0, time, 0, tr, &yaw);
    ANEAR(tr[0], 3, 1e-3);
    ANEAR(yaw, 0.261799, 1e-4);

    // A set may borrow the payload from a different set that already remapped its view.
    OskAnimClip direct;
    ACHECK(osk_anim_clip_remap(&direct, &remapped, &src.s, &src.s, nullptr));
    ACHECK(!direct.remap && osk_anim_clip_matches(&direct, &src.s, &src.s));

    target.parents[4] = 0;
    auto incompatible = anim_build_osks(target, AnimBuildOptions{});
    OskAnimSkeleton different_parent;
    ACHECK(osk_anim_skeleton_bind(&different_parent, incompatible.data(), (u32)incompatible.size(), 3) == OSK_OK);
    ACHECK(!osk_anim_clip_remap(&direct, &src.c, &src.s, &different_parent, tables.data()));
}

void test_bind_rejects_garbage() {
    std::vector<u8> junk(4096, 0xAB);
    OskAnimClip c;
    OskAnimSkeleton s;
    ACHECK(osk_anim_clip_bind(&c, junk.data(), (u32)junk.size()) != OSK_OK);
    ACHECK(osk_anim_skeleton_bind(&s, junk.data(), (u32)junk.size(), 1) != OSK_OK);
    // valid payload with a corrupted bone index must be rejected
    HkxSkeleton sk = make_chain(2);
    HkxSplineAnim a = make_anim(2, 4, 30, [&](u32 t, u32 f, double tt[3], double q[4], double &sc) {
        tt[0] = f; tt[1] = 0; tt[2] = 0;
        quat_axis_angle(1, 0, 0, 10.0 * f, q);
        sc = 1;
    });
    Built B;
    ACHECK(build(sk, a, B));
    std::vector<u8> bad = B.oska;
    OskAnimHeader h;
    std::memcpy(&h, bad.data(), sizeof h);
    u16 big = 300;
    std::memcpy(&bad[h.rot_dyn_offset], &big, 2);
    ACHECK(osk_anim_clip_bind(&c, bad.data(), (u32)bad.size()) != OSK_OK);
}

}  // namespace

int main() {
    std::printf("sampling path: %s\n", osk_anim_simd() ? "NEON" : "scalar");
    test_roundtrip_and_reference();
    test_static_detection_and_rate();
    test_blend();
    test_skin();
    test_events_and_root_motion();
    test_root_keys();
    test_permuted_clip_binding();
    test_bind_rejects_garbage();
    if (g_anim_fail) std::fprintf(stderr, "%d failures\n", g_anim_fail);
    else std::printf("test_anim_runtime: OK\n");
    return g_anim_fail ? 1 : 0;
}
