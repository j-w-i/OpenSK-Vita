// OSKS / OSKA builders, reference sampler, validation and the osk-anim convert driver.
#include "anim_build.h"
#include "anim_motion.h"

#include "../common/pak_writer.h"
#include "bsa.h"
#include "nif.h"
#include "pak_read.h"

#include <osk/anim_moves.h>
#include <osk/anim_sets.h>
#include "../../engine/world/world_prop_ambush.h" // the creatures' waits: their clips are converted with the sets

#include <osk/hash.h>
#include <osk/pak.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <sstream>

namespace oskanim {

static const double kPi = 3.14159265358979323846;

// ---- byte buffer -------------------------------------------------------------------------------
namespace {
struct Buf {
    std::vector<u8> b;
    u32 size() const { return (u32)b.size(); }
    void align(u32 a) { while (b.size() % a) b.push_back(0); }
    u32 put(const void *p, size_t n) {
        u32 o = size();
        b.insert(b.end(), (const u8 *)p, (const u8 *)p + n);
        return o;
    }
    template <class T> u32 put_vec(const std::vector<T> &v) { return put(v.data(), v.size() * sizeof(T)); }
    template <class T> T *at(u32 off) { return reinterpret_cast<T *>(b.data() + off); }
};

double qdot(const double *a, const double *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3]; }
double qangle_deg(const double *a, const double *b) {  // chord form: accurate for tiny angles
    double sg = qdot(a, b) < 0 ? -1.0 : 1.0, c2 = 0;
    for (int i = 0; i < 4; i++) c2 += (a[i] - sg * b[i]) * (a[i] - sg * b[i]);
    double h = std::min(1.0, std::sqrt(c2) / 2);
    return 4.0 * std::asin(h) * 180.0 / kPi;
}
void qnorm(double *q) {
    double l = std::sqrt(qdot(q, q));
    if (l < 1e-12) { q[0] = q[1] = q[2] = 0; q[3] = 1; return; }
    for (int k = 0; k < 4; k++) q[k] /= l;
}
s16 q16(double c) {
    double v = std::round(c * 32767.0);
    return (s16)std::max(-32767.0, std::min(32767.0, v));
}
u16 u16q(double v, double bias, double scale) {
    if (scale <= 0) return 0;
    double q = std::round((v - bias) / scale);
    return (u16)std::max(0.0, std::min(65535.0, q));
}
}  // namespace

bool anim_is_aux_bone(const std::string &name) {
    std::string n;
    for (char c : name) n.push_back((char)std::tolower((unsigned char)c));
    if (n.compare(0, 2, "x_") == 0) return true;
    for (const char *k : {"weapon", "animobject", "shield", "quiver", "camera", "magic", "bow", "arrow", "bolt",
                          "projectile"})
        if (n.find(k) != std::string::npos) return true;
    return false;
}

const HkxSkeleton *anim_pick_skeleton(const std::vector<HkxSkeleton> &sks) {
    const HkxSkeleton *best = nullptr;
    for (auto &s : sks) {
        if (s.name.compare(0, 8, "Ragdoll_") == 0) continue;
        if (!best || s.bones.size() > best->bones.size()) best = &s;
    }
    if (!best && !sks.empty()) best = &sks[0];
    return best;
}

// ---- OSKS --------------------------------------------------------------------------------------
std::vector<u8> anim_build_osks(const HkxSkeleton &sk, const AnimBuildOptions &opt) {
    const u32 n = (u32)sk.bones.size();
    const u32 stride = OSK_ALIGN_UP(n, 4u);
    Buf B;
    OskSkelHeader h{};
    B.put(&h, sizeof h);
    h.magic = OSK_SKEL_MAGIC;
    h.version = OSK_SKEL_VERSION;
    h.bone_count = (u16)n;
    h.bone_stride = (u16)stride;
    h.root_bone = 0;
    h.com_bone = OSK_ANIM_NO_BONE;
    if (opt.extends_clip_bones && opt.extends_clip_bones < n) {  // T-CHARS4
        h.flags |= OSK_SKEL_F_EXTENDS;
        h.clip_bones = (u16)opt.extends_clip_bones;
    }
    for (u32 i = 0; i < n; i++) {
        if (sk.bones[i] == "NPC Root [Root]") h.root_bone = (u16)i;
        if (sk.bones[i] == "NPC COM [COM ]") h.com_bone = (u16)i;
    }
    B.align(16);
    h.parent_offset = B.put_vec(sk.parents);
    B.align(16);
    std::vector<u32> hashes(n);
    std::vector<OskSkelNameLookup> lk(n);
    for (u32 i = 0; i < n; i++) {
        hashes[i] = osk_anim_name_hash(sk.bones[i].c_str());
        lk[i] = {hashes[i], (u16)i, 0};
    }
    std::stable_sort(lk.begin(), lk.end(), [](const OskSkelNameLookup &a, const OskSkelNameLookup &b) { return a.hash < b.hash; });
    h.name_hash_offset = B.put_vec(hashes);
    B.align(16);
    h.lookup_offset = B.put_vec(lk);
    B.align(16);
    std::vector<f32> bind(8 * stride, 0.0f);
    for (u32 i = 0; i < stride; i++) {
        bind[3 * stride + i] = 1.0f;  // padding lanes: identity
        bind[7 * stride + i] = 1.0f;
    }
    for (u32 i = 0; i < n; i++) {
        double q[4] = {sk.ref_pose[i].q[0], sk.ref_pose[i].q[1], sk.ref_pose[i].q[2], sk.ref_pose[i].q[3]};
        qnorm(q);
        for (int k = 0; k < 4; k++) bind[k * stride + i] = (f32)q[k];
        for (int k = 0; k < 3; k++) bind[(4 + k) * stride + i] = sk.ref_pose[i].t[k];
        bind[7 * stride + i] = sk.ref_pose[i].s[0];
    }
    h.bind_offset = B.put_vec(bind);
    if (opt.keep_names) {
        B.align(16);
        h.flags |= OSK_SKEL_F_HAS_NAMES;
        h.names_offset = B.size();
        std::vector<u32> offs(n);
        u32 pos = n * 4;
        for (u32 i = 0; i < n; i++) { offs[i] = pos; pos += (u32)sk.bones[i].size() + 1; }
        B.put_vec(offs);
        for (u32 i = 0; i < n; i++) B.put(sk.bones[i].c_str(), sk.bones[i].size() + 1);
        h.names_size = B.size() - h.names_offset;
    }
    B.align(16);
    h.total_size = B.size();
    std::memcpy(B.b.data(), &h, sizeof h);
    return B.b;
}

// ---- OSKA --------------------------------------------------------------------------------------
// Builds an OSKA with keys at `rate` Hz (0 = the source frame rate). The key count is chosen so the last key
// lands exactly on `duration` (fps is adjusted slightly when duration * rate is not an integer).
static std::vector<u8> build_at(const HkxSkeleton &sk, u64 skeleton_key, const HkxSplineAnim &a, const HkxBinding &bind,
                                const AnimBuildOptions &opt, double rate, const AnimExtras *extra, AnimStats *st,
                                std::string *err) {
    auto fail = [&](const std::string &m) { if (err) *err = m; return std::vector<u8>(); };
    const u32 nb = (u32)sk.bones.size();
    const u32 T = a.num_tracks;
    if (a.num_frames == 0) return fail("no frames");
    const double src_fps = 1.0 / a.frame_duration;
    if (std::fabs((a.num_frames - 1) / src_fps - a.duration) > 0.5 / src_fps)
        return fail("duration " + std::to_string(a.duration) + " != (frames-1)/fps");
    u32 F = a.num_frames;
    double fps = src_fps;
    if (rate > 0 && rate < src_fps) {
        F = (u32)std::lround(a.duration * rate) + 1;
        if (F < 2) F = 2;
        fps = a.duration > 0 ? (F - 1) / (double)a.duration : rate;
    }
    if (T > nb) return fail("clip has " + std::to_string(T) + " tracks for a " + std::to_string(nb) +
                            "-bone skeleton (paired two-actor clip?)");
    // Track -> bone
    std::vector<int> tb(T);
    for (u32 t = 0; t < T; t++) {
        tb[t] = bind.track_to_bone.empty() ? (int)t : bind.track_to_bone[t];
        if (tb[t] < 0 || tb[t] >= (int)nb) return fail("track " + std::to_string(t) + " maps to bone out of range");
    }
    // Sample spline at every frame: [t][f] -> t3 q4 s1
    std::vector<double> K((size_t)T * F * 8);
    double max_nonuni = 0;
    for (u32 t = 0; t < T; t++) {
        for (u32 f = 0; f < F; f++) {
            double tt[3], q[4], s[3];
            a.eval(t, f / fps, tt, q, s);
            double *k = &K[((size_t)t * F + f) * 8];
            for (int c = 0; c < 3; c++) k[c] = tt[c];
            for (int c = 0; c < 4; c++) k[3 + c] = q[c];
            k[7] = s[0];
            max_nonuni = std::max({max_nonuni, std::fabs(s[1] - s[0]), std::fabs(s[2] - s[0])});
            if (f > 0 && qdot(k + 3, k + 3 - 8) < 0)  // hemisphere continuity
                for (int c = 0; c < 4; c++) k[3 + c] = -k[3 + c];
        }
    }
    // Sanitize: a few Skyrim clips contain absurd translation control points on unused bones
    // (e.g. 2hm_runrightattackleft track 41: |t| ~ 1e17 for frames 0-2). Replace such keys with the nearest
    // sane key of the same track (or the bind pose when none is sane).
    u32 sanitized = 0;
    auto insane_t = [](const double *k) {
        for (int c = 0; c < 3; c++)
            if (!std::isfinite(k[c]) || std::fabs(k[c]) > 1e5) return true;
        return !std::isfinite(k[7]) || std::fabs(k[7]) > 1e3 || !std::isfinite(k[3] + k[4] + k[5] + k[6]);
    };
    for (u32 t = 0; t < T; t++) {
        double *k0 = &K[(size_t)t * F * 8];
        for (u32 f = 0; f < F; f++) {
            if (!insane_t(k0 + (size_t)f * 8)) continue;
            int best = -1;
            for (u32 d = 1; d < F && best < 0; d++) {
                if (f >= d && !insane_t(k0 + (size_t)(f - d) * 8)) best = (int)(f - d);
                else if (f + d < F && !insane_t(k0 + (size_t)(f + d) * 8)) best = (int)(f + d);
            }
            double *k = k0 + (size_t)f * 8;
            if (best >= 0) {
                std::memcpy(k, k0 + (size_t)best * 8, 8 * sizeof(double));
            } else {
                const HkxQs &bp = sk.ref_pose[tb[t]];
                for (int c = 0; c < 3; c++) k[c] = bp.t[c];
                for (int c = 0; c < 4; c++) k[3 + c] = bp.q[c];
                k[7] = bp.s[0];
            }
            sanitized++;
        }
    }
    // Classify channels
    struct Ch { u32 track; int bone; };
    std::vector<Ch> rs, rd, ts, td, ss, sd;
    u32 rot_bind = 0, trans_bind = 0, scale_bind = 0;
    for (u32 t = 0; t < T; t++) {
        const double *k0 = &K[(size_t)t * F * 8];
        const HkxQs &bp = sk.ref_pose[tb[t]];
        double bq[4] = {bp.q[0], bp.q[1], bp.q[2], bp.q[3]};
        qnorm(bq);
        double rmax = 0, tmax = 0, smax = 0;
        for (u32 f = 1; f < F; f++) {
            const double *k = k0 + (size_t)f * 8;
            rmax = std::max(rmax, qangle_deg(k + 3, k0 + 3));
            for (int c = 0; c < 3; c++) tmax = std::max(tmax, std::fabs(k[c] - k0[c]));
            smax = std::max(smax, std::fabs(k[7] - k0[7]));
        }
        Ch c{t, tb[t]};
        if (rmax > opt.rot_static_deg) rd.push_back(c);
        else if (qangle_deg(k0 + 3, bq) <= opt.rot_static_deg) rot_bind++;
        else rs.push_back(c);
        double tb_d = 0;
        for (int i = 0; i < 3; i++) tb_d = std::max(tb_d, std::fabs(k0[i] - bp.t[i]));
        if (tmax > opt.trans_static) td.push_back(c);
        else if (tb_d <= opt.trans_static) trans_bind++;
        else ts.push_back(c);
        if (smax > opt.scale_static) sd.push_back(c);
        else if (std::fabs(k0[7] - bp.s[0]) <= opt.scale_static) scale_bind++;
        else ss.push_back(c);
    }
    auto key = [&](u32 t, u32 f) { return &K[((size_t)t * F + f) * 8]; };
    const u32 rg = (u32)(rd.size() + 3) / 4, tg = (u32)(td.size() + 3) / 4, sg = (u32)(sd.size() + 3) / 4;
    const u32 stride = OSK_ALIGN_UP(32 * rg + 24 * tg + 8 * sg, 16u);

    Buf B;
    OskAnimHeader h{};
    B.put(&h, sizeof h);
    h.magic = OSK_ANIM_MAGIC;
    h.version = OSK_ANIM_VERSION;
    h.flags = bind.blend_hint == 1 ? OSK_ANIM_F_ADDITIVE : 0;
    h.duration = a.duration;
    h.fps = (f32)fps;
    h.frame_count = F;
    h.frame_stride = stride;
    h.skeleton_key = skeleton_key;
    h.skeleton_bones = (u16)nb;
    h.rot_static_count = (u16)rs.size();
    h.trans_static_count = (u16)ts.size();
    h.scale_static_count = (u16)ss.size();
    h.rot_groups = (u16)rg;
    h.trans_groups = (u16)tg;
    h.scale_groups = (u16)sg;
    auto put_bones = [&](const std::vector<Ch> &v, u32 pad_to) {
        B.align(16);
        std::vector<u16> bones(pad_to, (u16)OSK_ANIM_NO_BONE);
        for (size_t i = 0; i < v.size(); i++) bones[i] = (u16)v[i].bone;
        return B.put_vec(bones);
    };
    // statics
    h.rot_static_offset = put_bones(rs, (u32)rs.size());
    B.align(16);
    h.rot_static_data = B.size();
    for (auto &c : rs) {
        double q[4];
        std::memcpy(q, key(c.track, 0) + 3, sizeof q);
        qnorm(q);
        s16 v[4] = {q16(q[0]), q16(q[1]), q16(q[2]), q16(q[3])};
        B.put(v, sizeof v);
    }
    h.trans_static_offset = put_bones(ts, (u32)ts.size());
    B.align(16);
    h.trans_static_data = B.size();
    for (auto &c : ts) {
        f32 v[3] = {(f32)key(c.track, 0)[0], (f32)key(c.track, 0)[1], (f32)key(c.track, 0)[2]};
        B.put(v, sizeof v);
    }
    h.scale_static_offset = put_bones(ss, (u32)ss.size());
    B.align(16);
    h.scale_static_data = B.size();
    for (auto &c : ss) {
        f32 v = (f32)key(c.track, 0)[7];
        B.put(&v, sizeof v);
    }
    // dynamic channel tables
    h.rot_dyn_offset = put_bones(rd, rg * 4);
    h.trans_dyn_offset = put_bones(td, tg * 4);
    B.align(16);
    h.trans_dequant_offset = B.size();
    std::vector<OskAnimTransDequant> tdq(tg);
    std::memset(tdq.data(), 0, tdq.size() * sizeof(OskAnimTransDequant));
    for (size_t i = 0; i < td.size(); i++)
        for (int ax = 0; ax < 3; ax++) {
            double mn = 1e30, mx = -1e30;
            for (u32 f = 0; f < F; f++) { mn = std::min(mn, key(td[i].track, f)[ax]); mx = std::max(mx, key(td[i].track, f)[ax]); }
            tdq[i / 4].bias[ax][i % 4] = (f32)mn;
            tdq[i / 4].scale[ax][i % 4] = (f32)((mx - mn) / 65535.0);
        }
    B.put_vec(tdq);
    h.scale_dyn_offset = put_bones(sd, sg * 4);
    B.align(16);
    h.scale_dequant_offset = B.size();
    std::vector<OskAnimScaleDequant> sdq(sg);
    std::memset(sdq.data(), 0, sdq.size() * sizeof(OskAnimScaleDequant));
    for (size_t i = 0; i < sd.size(); i++) {
        double mn = 1e30, mx = -1e30;
        for (u32 f = 0; f < F; f++) { mn = std::min(mn, key(sd[i].track, f)[7]); mx = std::max(mx, key(sd[i].track, f)[7]); }
        sdq[i / 4].bias[i % 4] = (f32)mn;
        sdq[i / 4].scale[i % 4] = (f32)((mx - mn) / 65535.0);
    }
    B.put_vec(sdq);
    // frames
    B.align(16);
    h.frames_offset = B.size();
    B.b.resize(B.b.size() + (size_t)stride * F, 0);
    for (u32 f = 0; f < F; f++) {
        u8 *fb = B.b.data() + h.frames_offset + (size_t)f * stride;
        s16 *rot = (s16 *)fb;
        for (size_t i = 0; i < rd.size(); i++) {
            const double *k = key(rd[i].track, f);
            double q[4] = {k[3], k[4], k[5], k[6]};
            qnorm(q);
            for (int c = 0; c < 4; c++) rot[(i / 4) * 16 + c * 4 + i % 4] = q16(q[c]);
        }
        u16 *tr = (u16 *)(fb + 32 * rg);
        for (size_t i = 0; i < td.size(); i++)
            for (int ax = 0; ax < 3; ax++)
                tr[(i / 4) * 12 + ax * 4 + i % 4] = u16q(key(td[i].track, f)[ax], tdq[i / 4].bias[ax][i % 4], tdq[i / 4].scale[ax][i % 4]);
        u16 *sc = (u16 *)(fb + 32 * rg + 24 * tg);
        for (size_t i = 0; i < sd.size(); i++)
            sc[(i / 4) * 4 + i % 4] = u16q(key(sd[i].track, f)[7], sdq[i / 4].bias[i % 4], sdq[i / 4].scale[i % 4]);
    }
    // events (all annotation tracks merged, sorted by time)
    struct Ev { f32 time; std::string text; };
    std::vector<Ev> evs;
    for (auto &trk : a.annotation_tracks)
        for (auto &an : trk) evs.push_back({std::max(0.0f, std::min(an.time, a.duration)), an.text});
    u32 extra_events = 0;
    if (extra) {  // behaviour clip triggers (HitFrame, weaponSwing, SoundPlay.*); skip ones the .hkx already has
        for (auto &e : extra->events) {
            f32 t = std::max(0.0f, std::min(e.first, a.duration));
            bool dup = false;
            for (auto &x : evs) dup |= x.text == e.second && std::fabs(x.time - t) < 0.002f;
            if (!dup) { evs.push_back({t, e.second}); extra_events++; }
        }
    }
    std::stable_sort(evs.begin(), evs.end(), [](const Ev &x, const Ev &y) { return x.time < y.time; });
    if (evs.size() > 65535) return fail("too many events");
    h.event_count = (u16)evs.size();
    B.align(16);
    h.events_offset = B.size();
    u32 text_pos = 0;
    for (auto &e : evs) {
        std::string head = e.text.substr(0, e.text.find('.'));
        OskAnimEvent oe{e.time, osk_anim_name_hash(head.c_str()), text_pos};
        text_pos += (u32)e.text.size() + 1;
        B.put(&oe, sizeof oe);
    }
    h.events_text_offset = B.size();
    for (auto &e : evs) B.put(e.text.c_str(), e.text.size() + 1);
    B.align(16);
    h.root_key_offset = 0;
    h.root_key_count = 0;
    if (extra && !extra->root.empty()) {
        h.flags |= OSK_ANIM_F_ROOT_MOTION;
        h.root_key_offset = B.put_vec(extra->root);
        h.root_key_count = (u32)extra->root.size();
        B.align(16);
    }
    h.total_size = B.size();
    std::memcpy(B.b.data(), &h, sizeof h);

    if (st) {
        st->tracks = T;
        st->frames = F;
        st->src_frames = a.num_frames;
        st->duration = a.duration;
        st->fps = (f32)fps;
        st->rot_dyn = (u32)rd.size(); st->rot_static = (u32)rs.size(); st->rot_bind = rot_bind;
        st->trans_dyn = (u32)td.size(); st->trans_static = (u32)ts.size(); st->trans_bind = trans_bind;
        st->scale_dyn = (u32)sd.size(); st->scale_static = (u32)ss.size(); st->scale_bind = scale_bind;
        st->events = (u32)evs.size();
        st->behavior_events = extra_events;
        st->root_keys = h.root_key_count;
        st->max_nonuniform_scale = max_nonuni;
        st->sanitized_keys = sanitized;
        st->out_bytes = B.size();
        // Error: runtime-equivalent sampling of the payload vs spline evaluation (local + model space).
        RefPose ours, ref;
        ours.init(sk);
        ref.init(sk);
        std::vector<double> pa, pb;
        const int sub = std::max(1, opt.error_subsamples);
        std::vector<char> body(nb);
        for (u32 i = 0; i < nb; i++) body[i] = !anim_is_aux_bone(sk.bones[i]);
        // Evaluate on the SOURCE frame grid (sub points per source frame) whatever the output key rate.
        const u32 nsrc = a.num_frames;
        for (u32 f = 0; f < nsrc; f++)
            for (int s = 0; s < sub; s++) {
                if (f == nsrc - 1 && s > 0) break;
                double time = std::min((double)a.duration, (f + (double)s / sub) / src_fps);
                if (!anim_ref_sample(B.b.data(), B.b.size(), time, ours)) return fail("self-check: payload rejected");
                for (u32 t = 0; t < T; t++) {
                    double tt[3], q[4], sc[3];
                    a.eval(t, time, tt, q, sc);
                    int b = tb[t];
                    double kk[8] = {tt[0], tt[1], tt[2], q[0], q[1], q[2], q[3], sc[0]};
                    if (insane_t(kk)) {  // compare against what we kept, not against the source artefact
                        for (int c = 0; c < 3; c++) tt[c] = ours.t[b * 3 + c];
                        for (int c = 0; c < 4; c++) q[c] = ours.q[b * 4 + c];
                        sc[0] = ours.s[b];
                    }
                    for (int c = 0; c < 3; c++) ref.t[b * 3 + c] = tt[c];
                    for (int c = 0; c < 4; c++) ref.q[b * 4 + c] = q[c];
                    ref.s[b] = sc[0];
                    double re = qangle_deg(&ours.q[b * 4], q);
                    if (body[b]) st->body_rot_err_deg = std::max(st->body_rot_err_deg, re);
                    if (re > st->max_rot_err_deg) {
                        st->max_rot_err_deg = re;
                        st->worst_rot_track = t;
                        st->worst_rot_time = time;
                    }
                    for (int c = 0; c < 3; c++) st->max_trans_err = std::max(st->max_trans_err, std::fabs(ours.t[b * 3 + c] - tt[c]));
                }
                anim_ref_model_positions(sk, ours, pa);
                anim_ref_model_positions(sk, ref, pb);
                for (u32 i = 0; i < nb; i++) {
                    double dx = pa[i * 3] - pb[i * 3], dy = pa[i * 3 + 1] - pb[i * 3 + 1], dz = pa[i * 3 + 2] - pb[i * 3 + 2];
                    double me = std::sqrt(dx * dx + dy * dy + dz * dz);
                    st->max_model_err = std::max(st->max_model_err, me);
                    if (body[i]) st->body_model_err = std::max(st->body_model_err, me);
                }
            }
    }
    return B.b;
}

std::vector<u8> anim_build_oska(const HkxSkeleton &sk, u64 skeleton_key, const HkxSplineAnim &a, const HkxBinding &bind,
                                const AnimBuildOptions &opt, AnimStats *st, std::string *err, const AnimExtras *extra) {
    AnimStats base;
    std::vector<u8> best = build_at(sk, skeleton_key, a, bind, opt, 0, extra, &base, err);
    if (best.empty() || !opt.adaptive_rate) {
        if (st) *st = base;
        return best;
    }
    AnimStats best_st = base;
    // Lowest key rate whose error stays within tolerance (or within 10% of the source-rate error when the
    // source-rate error already exceeds the tolerance: fast clips keep full rate).
    const double rot_tol = std::max(opt.rate_rot_tol_deg, base.body_rot_err_deg * 1.1);
    const double pos_tol = std::max(opt.rate_model_tol, base.body_model_err * 1.1);
    for (double r : {10.0, 15.0, 20.0}) {
        if (r >= base.fps - 0.5) break;
        AnimStats s2;
        std::string e2;
        std::vector<u8> pl = build_at(sk, skeleton_key, a, bind, opt, r, extra, &s2, &e2);
        if (pl.empty()) continue;
        if (s2.body_rot_err_deg <= rot_tol && s2.body_model_err <= pos_tol) {
            best.swap(pl);
            best_st = s2;
            break;
        }
    }
    if (st) *st = best_st;
    return best;
}

// ---- reference sampler ---------------------------------------------------------------------------
void RefPose::init(const HkxSkeleton &sk) {
    size_t n = sk.bones.size();
    q.resize(n * 4);
    t.resize(n * 3);
    s.resize(n);
    for (size_t i = 0; i < n; i++) {
        double qq[4] = {sk.ref_pose[i].q[0], sk.ref_pose[i].q[1], sk.ref_pose[i].q[2], sk.ref_pose[i].q[3]};
        qnorm(qq);
        for (int k = 0; k < 4; k++) q[i * 4 + k] = qq[k];
        for (int k = 0; k < 3; k++) t[i * 3 + k] = sk.ref_pose[i].t[k];
        s[i] = sk.ref_pose[i].s[0];
    }
}

bool anim_ref_sample(const u8 *p, size_t size, double time, RefPose &pose) {
    if (size < sizeof(OskAnimHeader)) return false;
    OskAnimHeader h;
    std::memcpy(&h, p, sizeof h);
    if (h.magic != OSK_ANIM_MAGIC || h.version != OSK_ANIM_VERSION || h.total_size > size || h.frame_count == 0) return false;
    const size_t nb = pose.s.size();
    auto bone_ok = [&](u16 b) { return b != OSK_ANIM_NO_BONE && b < nb; };
    const u16 *bn;
    bn = (const u16 *)(p + h.rot_static_offset);
    for (u32 i = 0; i < h.rot_static_count; i++) {
        const s16 *q = (const s16 *)(p + h.rot_static_data) + i * 4;
        double qq[4] = {q[0] / 32767.0, q[1] / 32767.0, q[2] / 32767.0, q[3] / 32767.0};
        qnorm(qq);
        if (bone_ok(bn[i])) for (int k = 0; k < 4; k++) pose.q[bn[i] * 4 + k] = qq[k];
    }
    bn = (const u16 *)(p + h.trans_static_offset);
    for (u32 i = 0; i < h.trans_static_count; i++) {
        const f32 *v = (const f32 *)(p + h.trans_static_data) + i * 3;
        if (bone_ok(bn[i])) for (int k = 0; k < 3; k++) pose.t[bn[i] * 3 + k] = v[k];
    }
    bn = (const u16 *)(p + h.scale_static_offset);
    for (u32 i = 0; i < h.scale_static_count; i++)
        if (bone_ok(bn[i])) pose.s[bn[i]] = ((const f32 *)(p + h.scale_static_data))[i];
    double fp = time * h.fps;
    fp = std::max(0.0, std::min(fp, (double)(h.frame_count - 1)));
    u32 f0 = (u32)fp;
    u32 f1 = std::min(f0 + 1, h.frame_count - 1);
    double al = fp - f0;
    const u8 *b0 = p + h.frames_offset + (size_t)f0 * h.frame_stride;
    const u8 *b1 = p + h.frames_offset + (size_t)f1 * h.frame_stride;
    bn = (const u16 *)(p + h.rot_dyn_offset);
    for (u32 i = 0; i < h.rot_groups * 4u; i++) {
        if (!bone_ok(bn[i])) continue;
        double q[4];
        for (int c = 0; c < 4; c++) {
            u32 idx = (i / 4) * 16 + c * 4 + i % 4;
            q[c] = (1 - al) * ((const s16 *)b0)[idx] + al * ((const s16 *)b1)[idx];
        }
        qnorm(q);
        for (int c = 0; c < 4; c++) pose.q[bn[i] * 4 + c] = q[c];
    }
    bn = (const u16 *)(p + h.trans_dyn_offset);
    const OskAnimTransDequant *tdq = (const OskAnimTransDequant *)(p + h.trans_dequant_offset);
    for (u32 i = 0; i < h.trans_groups * 4u; i++) {
        if (!bone_ok(bn[i])) continue;
        const u16 *t0 = (const u16 *)(b0 + 32 * h.rot_groups), *t1 = (const u16 *)(b1 + 32 * h.rot_groups);
        for (int ax = 0; ax < 3; ax++) {
            u32 idx = (i / 4) * 12 + ax * 4 + i % 4;
            double q = (1 - al) * t0[idx] + al * t1[idx];
            pose.t[bn[i] * 3 + ax] = tdq[i / 4].bias[ax][i % 4] + q * tdq[i / 4].scale[ax][i % 4];
        }
    }
    bn = (const u16 *)(p + h.scale_dyn_offset);
    const OskAnimScaleDequant *sdq = (const OskAnimScaleDequant *)(p + h.scale_dequant_offset);
    for (u32 i = 0; i < h.scale_groups * 4u; i++) {
        if (!bone_ok(bn[i])) continue;
        const u16 *s0 = (const u16 *)(b0 + 32 * h.rot_groups + 24 * h.trans_groups);
        const u16 *s1 = (const u16 *)(b1 + 32 * h.rot_groups + 24 * h.trans_groups);
        u32 idx = (i / 4) * 4 + i % 4;
        pose.s[bn[i]] = sdq[i / 4].bias[i % 4] + ((1 - al) * s0[idx] + al * s1[idx]) * sdq[i / 4].scale[i % 4];
    }
    return true;
}

static void qrot(const double *q, const double *v, double *out) {
    // v' = q v q^-1
    double x = q[0], y = q[1], z = q[2], w = q[3];
    double tx = 2 * (y * v[2] - z * v[1]), ty = 2 * (z * v[0] - x * v[2]), tz = 2 * (x * v[1] - y * v[0]);
    out[0] = v[0] + w * tx + (y * tz - z * ty);
    out[1] = v[1] + w * ty + (z * tx - x * tz);
    out[2] = v[2] + w * tz + (x * ty - y * tx);
}
static void qmul(const double *a, const double *b, double *o) {
    o[0] = a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1];
    o[1] = a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0];
    o[2] = a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3];
    o[3] = a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2];
}

void anim_ref_model_positions(const HkxSkeleton &sk, const RefPose &p, std::vector<double> &pos) {
    size_t n = sk.bones.size();
    pos.assign(n * 3, 0);
    std::vector<double> mq(n * 4), ms(n);
    for (size_t i = 0; i < n; i++) {
        int par = sk.parents[i];
        if (par < 0) {
            for (int k = 0; k < 4; k++) mq[i * 4 + k] = p.q[i * 4 + k];
            for (int k = 0; k < 3; k++) pos[i * 3 + k] = p.t[i * 3 + k];
            ms[i] = p.s[i];
            continue;
        }
        double v[3] = {p.t[i * 3] * ms[par], p.t[i * 3 + 1] * ms[par], p.t[i * 3 + 2] * ms[par]}, r[3];
        qrot(&mq[par * 4], v, r);
        for (int k = 0; k < 3; k++) pos[i * 3 + k] = pos[par * 3 + k] + r[k];
        qmul(&mq[par * 4], &p.q[i * 4], &mq[i * 4]);
        ms[i] = ms[par] * p.s[i];
    }
}

// ---- convert driver ------------------------------------------------------------------------------
static const char *kDefaultList[] = {
    "skeleton meshes/actors/character/character assets/skeleton.hkx",
    "skeleton meshes/actors/character/character assets female/skeleton_female.hkx",
    "skeleton meshes/actors/canine/character assets wolf/skeleton.hkx",
    "skeleton meshes/actors/draugr/character assets/skeleton.hkx",
    "skeleton meshes/actors/dragon/character assets/skeleton.hkx",
    "project meshes/actors/character/character assets/skeleton.hkx DefaultMale.txt meshes/actors/character",
    "project meshes/actors/character/character assets female/skeleton_female.hkx DefaultFemale.txt meshes/actors/character",
    "project meshes/actors/canine/character assets wolf/skeleton.hkx WolfProject.txt meshes/actors/canine",
    "project meshes/actors/draugr/character assets/skeleton.hkx DraugrProject.txt meshes/actors/draugr",
    "project meshes/actors/dragon/character assets/skeleton.hkx DragonProject.txt meshes/actors/dragon",
    "anim meshes/actors/character/character assets/skeleton.hkx meshes/actors/character/animations/male/*",
    "anim meshes/actors/character/character assets/skeleton.hkx meshes/actors/character/animations/*",
    "anim meshes/actors/character/character assets female/skeleton_female.hkx meshes/actors/character/animations/female/*",
    "anim meshes/actors/canine/character assets wolf/skeleton.hkx meshes/actors/canine/animations/*",
    "anim meshes/actors/draugr/character assets/skeleton.hkx meshes/actors/draugr/animations/*",
    "anim meshes/actors/dragon/character assets/skeleton.hkx meshes/actors/dragon/animations/*",
    // F4 creature sets and everything else per skeleton: generated from osk/anim_sets.h (anim_builtin_lines)
};

// ---- T-CHARS4: extended skeletons + the set table's converter lines ------------------------------
static void mat_inv34(const f32 *m, double *o) {  // general 3x4 affine inverse (column vectors)
    double a = m[0], b = m[1], c = m[2], d = m[4], e = m[5], f = m[6], g = m[8], h = m[9], i = m[10];
    double A = e * i - f * h, B = -(d * i - f * g), C = d * h - e * g;
    double det = a * A + b * B + c * C;
    if (std::fabs(det) < 1e-20) det = 1e-20;
    double r[9] = {A / det, -(b * i - c * h) / det, (b * f - c * e) / det,
                   B / det, (a * i - c * g) / det, -(a * f - c * d) / det,
                   C / det, -(a * h - b * g) / det, (a * e - b * d) / det};
    for (int k = 0; k < 3; k++) {
        o[k * 4 + 0] = r[k * 3 + 0], o[k * 4 + 1] = r[k * 3 + 1], o[k * 4 + 2] = r[k * 3 + 2];
        o[k * 4 + 3] = -(r[k * 3 + 0] * m[3] + r[k * 3 + 1] * m[7] + r[k * 3 + 2] * m[11]);
    }
}

// local = inv(parent) * child; rotation part normalised to a quaternion (x y z w), uniform scale kept apart.
static void local_qs(const f32 *pw, const f32 *cw, HkxQs &out) {
    double ip[12], l[12];
    mat_inv34(pw, ip);
    for (int r = 0; r < 3; r++) {
        for (int c = 0; c < 3; c++) l[r * 4 + c] = ip[r * 4 + 0] * cw[0 * 4 + c] + ip[r * 4 + 1] * cw[1 * 4 + c] + ip[r * 4 + 2] * cw[2 * 4 + c];
        l[r * 4 + 3] = ip[r * 4 + 0] * cw[3] + ip[r * 4 + 1] * cw[7] + ip[r * 4 + 2] * cw[11] + ip[r * 4 + 3];
    }
    double sc = std::cbrt(std::max(1e-12, std::fabs(l[0] * (l[5] * l[10] - l[6] * l[9]) - l[1] * (l[4] * l[10] - l[6] * l[8]) +
                                                    l[2] * (l[4] * l[9] - l[5] * l[8]))));
    double m00 = l[0] / sc, m01 = l[1] / sc, m02 = l[2] / sc, m10 = l[4] / sc, m11 = l[5] / sc, m12 = l[6] / sc,
           m20 = l[8] / sc, m21 = l[9] / sc, m22 = l[10] / sc;
    double q[4], tr = m00 + m11 + m22;
    if (tr > 0) {
        double S = std::sqrt(tr + 1.0) * 2;
        q[3] = 0.25 * S, q[0] = (m21 - m12) / S, q[1] = (m02 - m20) / S, q[2] = (m10 - m01) / S;
    } else if (m00 > m11 && m00 > m22) {
        double S = std::sqrt(1.0 + m00 - m11 - m22) * 2;
        q[3] = (m21 - m12) / S, q[0] = 0.25 * S, q[1] = (m01 + m10) / S, q[2] = (m02 + m20) / S;
    } else if (m11 > m22) {
        double S = std::sqrt(1.0 + m11 - m00 - m22) * 2;
        q[3] = (m02 - m20) / S, q[0] = (m01 + m10) / S, q[1] = 0.25 * S, q[2] = (m12 + m21) / S;
    } else {
        double S = std::sqrt(1.0 + m22 - m00 - m11) * 2;
        q[3] = (m10 - m01) / S, q[0] = (m02 + m20) / S, q[1] = (m12 + m21) / S, q[2] = 0.25 * S;
    }
    qnorm(q);
    for (int k = 0; k < 4; k++) out.q[k] = (f32)q[k];
    for (int k = 0; k < 3; k++) out.t[k] = (f32)l[k * 4 + 3], out.s[k] = (f32)sc;
}

static bool iprefix(const std::string &s, const std::string &p) {
    if (s.size() < p.size()) return false;
    for (size_t i = 0; i < p.size(); i++)
        if (std::tolower((unsigned char)s[i]) != std::tolower((unsigned char)p[i])) return false;
    return true;
}

int anim_extend_skeleton(HkxSkeleton &sk, const std::map<std::string, std::array<f32, 12>> &world,
                         const std::map<std::string, std::string> &parent, const std::string &prefix,
                         double *shared_rot_deg, double *shared_trans, std::string *err) {
    std::map<std::string, int> idx;
    for (size_t i = 0; i < sk.bones.size(); i++) idx[sk.bones[i]] = (int)i;
    double mr = 0, mt = 0;
    for (size_t i = 0; i < sk.bones.size(); i++) {  // consistency: NIF local bind vs HKX bind of the shared bones
        if (sk.parents[i] < 0) continue;
        auto cw = world.find(sk.bones[i]), pw = world.find(sk.bones[(size_t)sk.parents[i]]);
        if (cw == world.end() || pw == world.end()) continue;
        HkxQs l;
        local_qs(pw->second.data(), cw->second.data(), l);
        double a[4] = {l.q[0], l.q[1], l.q[2], l.q[3]}, b[4] = {sk.ref_pose[i].q[0], sk.ref_pose[i].q[1], sk.ref_pose[i].q[2], sk.ref_pose[i].q[3]};
        qnorm(b);
        mr = std::max(mr, qangle_deg(a, b));
        double d = 0;
        for (int k = 0; k < 3; k++) d += (l.t[k] - sk.ref_pose[i].t[k]) * (double)(l.t[k] - sk.ref_pose[i].t[k]);
        mt = std::max(mt, std::sqrt(d));
    }
    if (shared_rot_deg) *shared_rot_deg = mr;
    if (shared_trans) *shared_trans = mt;
    std::vector<std::string> todo;
    for (auto &w : world)
        if (iprefix(w.first, prefix) && !idx.count(w.first)) todo.push_back(w.first);
    int added = 0;
    for (bool progress = true; progress && !todo.empty();) {
        progress = false;
        for (size_t k = 0; k < todo.size();) {
            auto pi = parent.find(todo[k]);
            auto pidx = pi == parent.end() ? idx.end() : idx.find(pi->second);
            if (pidx == idx.end()) { k++; continue; }
            HkxQs l;
            local_qs(world.at(pi->second).data(), world.at(todo[k]).data(), l);
            idx[todo[k]] = (int)sk.bones.size();
            sk.bones.push_back(todo[k]);
            sk.parents.push_back((s16)pidx->second);
            sk.ref_pose.push_back(l);
            todo.erase(todo.begin() + (long)k);
            added++;
            progress = true;
        }
    }
    if (!todo.empty()) {
        if (err) *err = "node " + todo[0] + ": parent chain does not reach the skeleton";
        return -1;
    }
    return added;
}

std::vector<std::string> anim_builtin_lines(const std::string &which) {
    std::vector<std::string> out, sk, pr, an;
    std::set<std::string> seen;
    auto push = [&](std::vector<std::string> &v, const std::string &l) {
        if (seen.insert(l).second) v.push_back(l);
    };
    if (which == "all")
        for (const char *l : kDefaultList) push(out, l);
    for (unsigned i = 0; i < OSK_ANIM_SET_COUNT; i++) {
        const OskAnimSetDesc &d = kOskAnimSets[i];
        std::string cs = d.clip_skeleton ? d.clip_skeleton : d.skeleton;
        push(sk, "skeleton " + cs);
        if (d.ext_nif) push(sk, "extend " + std::string(d.skeleton) + "|" + cs + "|" + d.ext_nif + "|" + d.ext_prefix);
        else if (d.clip_skeleton) push(sk, std::string("skeleton ") + d.skeleton);
        if (d.project) push(pr, "project " + cs + " " + d.project + " " + d.project_dir);
        const char *const *lists[] = {d.idle, d.walk, d.run, d.attack, d.stagger, d.death};
        const int n[] = {3, 3, 2, 2, 2, 2};
        for (int l = 0; l < 6; l++)
            for (int k = 0; k < n[l] && lists[l][k]; k++) push(an, "anim " + cs + " " + lists[l][k]);
        if (d.turn_l) push(an, "anim " + cs + " " + d.turn_l);
        if (d.turn_r) push(an, "anim " + cs + " " + d.turn_r);
        if (const OskArmSetDesc *a = osk_arm_set(d.skeleton))
            for (const char *c : a->clip)
                if (c) push(an, "anim " + cs + " " + c);
    }
    const char *dragon[] = {OSK_DRAGON_CLIP_GROUND_IDLE, OSK_DRAGON_CLIP_GROUND_WALK, OSK_DRAGON_CLIP_LAND, OSK_DRAGON_CLIP_TAKEOFF,
                            OSK_DRAGON_CLIP_INHALE, OSK_DRAGON_CLIP_BREATH, OSK_DRAGON_CLIP_HOVER_INHALE,
                            OSK_DRAGON_CLIP_HOVER_BREATH, OSK_DRAGON_CLIP_TAILWHIP, OSK_DRAGON_CLIP_DEATH_AIR,
                            OSK_DRAGON_CLIP_BLEEDOUT};
    for (const char *c : dragon) push(an, std::string("anim meshes/actors/dragon/character assets/skeleton.hkx ") + c);
    // what lies in wait (engine/world/world_prop_ambush.h): the idle and the way out of each row, and the drops between,
    // on the set's skeleton of the creature's folder. A folder the default list converts whole (draugr, character) has
    // them already.
    auto wait = [&](const char *actor, const char *clip) {
        if (!clip) return;
        const std::string folder = std::string(OSK_AS_A) + actor + "/";
        for (unsigned i = 0; i < OSK_ANIM_SET_COUNT; i++) {
            const OskAnimSetDesc &d = kOskAnimSets[i];
            if (std::strncmp(d.skeleton, folder.c_str(), folder.size())) continue;
            const std::string cs = d.clip_skeleton ? d.clip_skeleton : d.skeleton;
            for (const char *l : kDefaultList)
                if ("anim " + cs + " " + folder + "animations/*" == l) return;
            push(an, "anim " + cs + " " + folder + "animations/" + clip + ".hkx");
            return;
        }
    };
    for (unsigned i = 0; i < OSK_PROP_AMBUSH_ROWS; i++) wait(kOskPropAmbush[i].actor, kOskPropAmbush[i].in), wait(kOskPropAmbush[i].actor, kOskPropAmbush[i].out);
    for (unsigned i = 0; i < OSK_PROP_AMBUSH_MORE; i++) wait(kOskPropAmbushMore[i].actor, kOskPropAmbushMore[i].clip);
    // every attack and the fighting stance of each creature (osk/anim_moves.h)
    for (const OskAnimMoveSet &m : kOskMoveSets)
        for (unsigned i = 0; i < m.n; i++) wait(m.dir, m.mv[i].clip);
    for (auto *v : {&sk, &pr, &an}) out.insert(out.end(), v->begin(), v->end());
    return out;
}

namespace {
struct SkelEntry {
    HkxSkeleton sk;
    u64 key;
    std::string path;
};
}  // namespace

// Root keys from animationdata motion (implicit identity at t = 0), yaw unwrapped about +Z.
static void make_extras(const AnimBehaviorData &bd, f32 duration, AnimExtras &x) {
    for (auto &t : bd.triggers) x.events.push_back({t.time, t.name});
    if (!bd.motion) return;
    const AdMotion &m = *bd.motion;
    std::vector<f32> times = {0.0f};
    for (auto &k : m.trans) times.push_back(std::min(k[0], duration));
    for (auto &k : m.rot) times.push_back(std::min(k[0], duration));
    std::sort(times.begin(), times.end());
    times.erase(std::unique(times.begin(), times.end(), [](f32 a, f32 b) { return std::fabs(a - b) < 1e-5f; }), times.end());
    auto interp = [](const std::vector<std::vector<f32>> &keys, f32 t, int dims, const f32 *ident, f32 *out) {
        // keys: [time, v...]; implicit key (0, ident)
        f32 t0 = 0, t1 = 0;
        std::vector<f32> v0(ident, ident + dims), v1(ident, ident + dims);
        size_t i = 0;
        while (i < keys.size() && keys[i][0] < t) { t0 = keys[i][0]; v0.assign(keys[i].begin() + 1, keys[i].end()); i++; }
        if (i < keys.size()) { t1 = keys[i][0]; v1.assign(keys[i].begin() + 1, keys[i].end()); }
        else { t1 = t0; v1 = v0; }
        f32 a = t1 > t0 ? (t - t0) / (t1 - t0) : 1.0f;
        for (int k = 0; k < dims; k++) out[k] = v0[k] + (v1[k] - v0[k]) * a;
    };
    const f32 zero3[3] = {0, 0, 0}, ident_q[4] = {0, 0, 0, 1};
    f32 prev_yaw = 0;
    bool moving = false;
    for (f32 t : times) {
        OskAnimRootKey k{};
        k.time = t;
        interp(m.trans, t, 3, zero3, k.pos);
        f32 q[4];
        interp(m.rot, t, 4, ident_q, q);
        f32 yaw = std::atan2(2.0f * (q[3] * q[2] + q[0] * q[1]), 1.0f - 2.0f * (q[1] * q[1] + q[2] * q[2]));
        while (yaw - prev_yaw > (f32)kPi) yaw -= 2.0f * (f32)kPi;
        while (yaw - prev_yaw < -(f32)kPi) yaw += 2.0f * (f32)kPi;
        prev_yaw = yaw;
        k.yaw = yaw;
        moving |= std::fabs(k.pos[0]) + std::fabs(k.pos[1]) + std::fabs(k.pos[2]) > 1e-3f || std::fabs(yaw) > 1e-4f;
        x.root.push_back(k);
    }
    if (!moving) x.root.clear();
}

static std::string root_desc(const AnimExtras &x) {
    if (x.root.empty()) return "-";
    char b[96];
    const OskAnimRootKey &k = x.root.back();
    std::snprintf(b, sizeof b, "%.1f %.1f %.1f, %.1f", k.pos[0], k.pos[1], k.pos[2], k.yaw * 180.0 / kPi);
    return b;
}

static bool load_pack(const HkxBsa &bsa, const std::string &path, HkxPack &pk, size_t *src_size, std::string *err) {
    const HkxBsaFile *f = bsa.find(path);
    if (!f) { *err = "not in archive"; return false; }
    std::vector<u8> d;
    if (!bsa.extract(*f, d, err)) return false;
    if (src_size) *src_size = d.size();
    return pk.parse(std::move(d), err);
}

int anim_convert(const HkxBsa &bsa, const char *out_pak, const char *report_path, const char *list_path,
                 const AnimConvertExtra *extra) {
    std::vector<std::string> lines;
    if (list_path) {
        std::ifstream in(list_path);
        std::string l;
        while (std::getline(in, l))
            if (!l.empty() && l[0] != '#') lines.push_back(l);
    } else {
        lines = anim_builtin_lines("all");
    }
    // T-CHARS4: overlay paks skip what the base pak already holds; "extend" lines read NIF skeletons
    std::set<u64> skip;
    if (extra && !extra->skip_pak.empty()) {
        oska::PakReader base;
        std::string e;
        if (!base.open(extra->skip_pak, &e)) { std::fprintf(stderr, "cannot read %s: %s\n", extra->skip_pak.c_str(), e.c_str()); return 1; }
        for (auto &en : base.entries()) skip.insert(en.key);
    }
    std::unique_ptr<oska::BsaArchive> meshes;
    AnimBuildOptions opt;
    osk::PakWriter pak;
    if (!pak.open(out_pak)) { std::fprintf(stderr, "cannot write %s\n", out_pak); return 1; }
    std::ostringstream rep, fails;
    std::map<std::string, SkelEntry> skels;
    auto t_start = std::chrono::steady_clock::now();
    u32 n_ok = 0, n_fail = 0, n_skip = 0;
    double worst_rot = 0, worst_trans = 0, worst_model = 0, body_rot = 0, body_model = 0;
    std::string body_model_name;
    u64 sanitized = 0;
    u32 body_rot_hist[4] = {0, 0, 0, 0};
    std::string worst_model_name;
    u64 src_bytes = 0, out_bytes = 0, raw_bytes = 0;
    double total_dur = 0;
    std::map<std::string, std::vector<double>> per_set;  // set -> {clips, dur, src, out, maxrot, maxmodel, fails, maxtrans}
    std::map<std::string, std::string> rows;             // set -> markdown table rows
    std::vector<AdProject> projects;
    std::map<std::string, std::map<std::string, AnimBehaviorData>> behav;  // skeleton -> anim path -> data
    std::string behav_report;
    u32 n_root = 0, n_behav_events = 0, n_behav_clips = 0;
    rep << "# osk-anim conversion report\n\n## Skeletons\n";
    for (auto &l : lines) {
        std::istringstream ls(l);
        std::string kind;
        ls >> kind;
        std::string rest;
        std::getline(ls, rest);
        while (!rest.empty() && rest[0] == ' ') rest.erase(0, 1);
        if (kind == "extend") {  // T-CHARS4: "extend <out .hkx>|<base .hkx>|<skeleton .nif>|<bone name prefix>"
            std::vector<std::string> f;
            for (size_t a = 0, b; a <= rest.size(); a = b + 1) {
                b = rest.find('|', a);
                if (b == std::string::npos) b = rest.size();
                f.push_back(rest.substr(a, b - a));
            }
            if (f.size() != 4) { fails << "extend: bad line " << rest << "\n"; n_fail++; continue; }
            std::string outp = hkx_norm_path(f[0]), basep = hkx_norm_path(f[1]), nifp = hkx_norm_path(f[2]), err;
            auto bi = skels.find(basep);
            if (bi == skels.end()) { fails << "extend " << outp << ": base " << basep << " not loaded\n"; n_fail++; continue; }
            if (!meshes) {
                meshes.reset(new oska::BsaArchive);
                if (!extra || extra->meshes_bsa.empty() || !meshes->open(extra->meshes_bsa)) {
                    fails << "extend " << outp << ": no meshes archive (--meshes)\n";
                    n_fail++;
                    meshes.reset();
                    continue;
                }
            }
            const oska::BsaFile *nf = meshes->find(nifp);
            std::vector<u8> nd;
            oska::NifFile nfile;
            oska::NifParseOptions po;
            po.ref_root = false; // skeleton / body part space
            po.node_worlds = true;
            if (!nf || !meshes->extract(*nf, nd, &err) || !oska::nif_parse(nd.data(), nd.size(), po, nfile, err)) {
                fails << "extend " << outp << ": " << nifp << ": " << (err.empty() ? "not in archive" : err) << "\n";
                n_fail++;
                continue;
            }
            SkelEntry e{bi->second.sk, osk_path_key(outp.c_str()), outp};
            double dr = 0, dt = 0;
            int added = anim_extend_skeleton(e.sk, nfile.node_world_by_name, nfile.node_parent_by_name, f[3], &dr, &dt, &err);
            if (added <= 0) { fails << "extend " << outp << ": " << (added < 0 ? err : "no bones added") << "\n"; n_fail++; continue; }
            AnimBuildOptions eo = opt;
            eo.extends_clip_bones = (u32)bi->second.sk.bones.size();
            std::vector<u8> pl = anim_build_osks(e.sk, eo);
            if (!skip.count(e.key)) pak.add(e.key, OSK_ASSET_SKELETON, pl.data(), pl.size(), outp);
            char buf[512];
            std::snprintf(buf, sizeof buf, "- %s: %s + %d bones of %s (%zu bones, clips of the first %zu), NIF vs HKX bind of "
                          "shared bones: max %.3f deg, %.3f units, OSKS %zu bytes\n", outp.c_str(), basep.c_str(), added,
                          nifp.c_str(), e.sk.bones.size(), bi->second.sk.bones.size(), dr, dt, pl.size());
            rep << buf;
            skels[outp] = std::move(e);
            continue;
        }
        if (kind == "skeleton") {
            std::string path = hkx_norm_path(rest), err;
            HkxPack pk;
            std::vector<HkxSkeleton> sks;
            if (!load_pack(bsa, path, pk, nullptr, &err) || !hkx_read_skeletons(pk, sks, &err) || sks.empty()) {
                fails << "skeleton " << path << ": " << (err.empty() ? "no hkaSkeleton" : err) << "\n";
                n_fail++;
                continue;
            }
            const HkxSkeleton *s = anim_pick_skeleton(sks);
            SkelEntry e{*s, osk_path_key(path.c_str()), path};
            if (skels.count(path)) continue;  // listed twice
            std::vector<u8> pl = anim_build_osks(e.sk, opt);
            if (!skip.count(e.key)) pak.add(e.key, OSK_ASSET_SKELETON, pl.data(), pl.size(), path);
            char buf[512];
            std::snprintf(buf, sizeof buf, "- %s: skeleton '%s', %zu bones (file has %zu skeletons), OSKS %zu bytes\n",
                          path.c_str(), s->name.c_str(), s->bones.size(), sks.size(), pl.size());
            rep << buf;
            skels[path] = std::move(e);
            continue;
        }
        if (kind == "project") {
            size_t cut = rest.find(".hkx ");
            if (cut == std::string::npos) continue;
            std::string skp = hkx_norm_path(rest.substr(0, cut + 4));
            std::istringstream ps(rest.substr(cut + 5));
            std::string proj, dir, err;
            ps >> proj >> dir;
            if (projects.empty()) {
                const HkxBsaFile *f = bsa.find("meshes/animationdatasinglefile.txt");
                std::vector<u8> d;
                if (!f || !bsa.extract(*f, d, &err) || !ad_parse(std::string(d.begin(), d.end()), projects, &err)) {
                    fails << "animationdatasinglefile.txt: " << err << "\n";
                    n_fail++;
                    continue;
                }
            }
            if (!ad_resolve_project(bsa, projects, proj, dir, behav[skp], &behav_report, &err)) {
                fails << "project " << proj << ": " << err << "\n";
                n_fail++;
            }
            continue;
        }
        if (kind != "anim") continue;
        // "anim <skeleton path with spaces>.hkx <anim path or prefix*>": split at ".hkx "
        size_t cut = rest.find(".hkx ");
        if (cut == std::string::npos) continue;
        std::string skp = hkx_norm_path(rest.substr(0, cut + 4)), pat = hkx_norm_path(rest.substr(cut + 5));
        auto si = skels.find(skp);
        if (si == skels.end()) { fails << "anim set " << pat << ": skeleton " << skp << " not loaded\n"; n_fail++; continue; }
        std::vector<std::string> files;
        if (!pat.empty() && pat.back() == '*') {
            std::string pre = pat.substr(0, pat.size() - 1);
            for (auto &f : bsa.files())
                if (f.path.compare(0, pre.size(), pre) == 0 && f.path.find('/', pre.size()) == std::string::npos &&
                    f.path.size() > 4 && f.path.compare(f.path.size() - 4, 4, ".hkx") == 0)
                    files.push_back(f.path);
            std::sort(files.begin(), files.end());
        } else {
            files.push_back(pat);
        }
        std::vector<double> &ps = per_set[pat];
        if (ps.empty()) ps.assign(10, 0.0);
        for (auto &path : files) {
            if (pak.contains(osk_path_key(path.c_str())) || skip.count(osk_path_key(path.c_str()))) { n_skip++; continue; }
            std::string err;
            HkxPack pk;
            size_t src = 0;
            HkxSplineAnim an;
            HkxBinding bd;
            if (!load_pack(bsa, path, pk, &src, &err)) { fails << path << ": " << err << "\n"; n_fail++; ps[6]++; continue; }
            if (pk.of_class("hkaSplineCompressedAnimation").empty() && pk.of_class("hkaAnimation").empty()) {
                // Behaviour graphs, character files etc. living next to the clips.
                bool is_anim = false;
                for (auto &o : pk.objects()) is_anim |= o.second.find("Animation") != std::string::npos && o.second != "hkaAnimationContainer";
                if (!is_anim) { n_skip++; continue; }
            }
            if (!hkx_read_animation(pk, an, bd, &err)) { fails << path << ": " << err << "\n"; n_fail++; ps[6]++; continue; }
            AnimStats st;
            AnimExtras extras;
            const AnimBehaviorData *bdat = nullptr;
            auto bi = behav.find(skp);
            if (bi != behav.end()) {
                auto ai = bi->second.find(path);
                if (ai == bi->second.end() && path.find("/female/") != std::string::npos) {
                    // DefaultFemale's behaviours name the male files; the engine substitutes animations/female/<same
                    // name> when it exists, so the female clip inherits the male clip generator's data.
                    std::string male = path;
                    male.replace(male.find("/female/"), 8, "/male/");
                    ai = bi->second.find(male);
                }
                if (ai != bi->second.end()) { bdat = &ai->second; make_extras(*bdat, an.duration, extras); }
            }
            std::vector<u8> pl = anim_build_oska(si->second.sk, si->second.key, an, bd, opt, &st, &err, &extras);
            if (pl.empty()) { fails << path << ": " << err << "\n"; n_fail++; ps[6]++; continue; }
            pak.add(osk_path_key(path.c_str()), OSK_ASSET_ANIM, pl.data(), pl.size(), path);
            n_ok++;
            n_root += st.root_keys ? 1 : 0;
            n_behav_events += st.behavior_events;
            n_behav_clips += bdat ? 1 : 0;
            src_bytes += src;
            out_bytes += pl.size();
            raw_bytes += (u64)st.tracks * st.src_frames * 40;  // float qs (t3 q4 s3) at the source rate
            total_dur += st.duration;
            ps[0]++; ps[1] += st.duration; ps[2] += src; ps[3] += pl.size();
            ps[4] = std::max(ps[4], st.max_rot_err_deg); ps[5] = std::max(ps[5], st.max_model_err);
            ps[7] = std::max(ps[7], st.max_trans_err);
            ps[8] = std::max(ps[8], st.body_rot_err_deg); ps[9] = std::max(ps[9], st.body_model_err);
            body_rot = std::max(body_rot, st.body_rot_err_deg);
            if (st.body_model_err > body_model) { body_model = st.body_model_err; body_model_name = path; }
            sanitized += st.sanitized_keys;
            body_rot_hist[st.body_rot_err_deg < 0.25 ? 0 : st.body_rot_err_deg < 1 ? 1 : st.body_rot_err_deg < 3 ? 2 : 3]++;
            worst_rot = std::max(worst_rot, st.max_rot_err_deg);
            worst_trans = std::max(worst_trans, st.max_trans_err);
            if (st.max_model_err > worst_model) { worst_model = st.max_model_err; worst_model_name = path; }
            char buf[1024];
            std::snprintf(buf, sizeof buf,
                          "| %s | %u | %u | %.3f | %.1f | R %u/%u/%u | T %u/%u/%u | S %u/%u/%u | %u (+%u) | %s | %zu | %u | %.4f | %.4f | %.4f | %.4f | %.4f | %u |\n",
                          path.c_str() + path.rfind('/') + 1, st.tracks, st.frames, st.duration, st.fps, st.rot_dyn, st.rot_static,
                          st.rot_bind, st.trans_dyn, st.trans_static, st.trans_bind, st.scale_dyn, st.scale_static,
                          st.scale_bind, st.events - st.behavior_events, st.behavior_events, root_desc(extras).c_str(), src, st.out_bytes, st.max_rot_err_deg, st.max_trans_err,
                          st.max_model_err, st.body_rot_err_deg, st.body_model_err, st.sanitized_keys);
            rows[pat] += buf;
        }
    }
    if (!pak.finish()) { std::fprintf(stderr, "pak write failed\n"); return 1; }
    double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t_start).count();
    std::ostringstream head;
    char buf[2048];
    std::snprintf(buf, sizeof buf,
                  "\n## Summary\n- clips converted: %u, failed: %u, skipped (non-animation hkx / duplicates): %u\n"
                  "- total animation: %.1f s\n"
                  "- source HKX bytes: %llu (%.0f B/s of animation)\n"
                  "- raw float qsTransform keys (40 B/track/frame) would be: %llu (%.0f B/s)\n"
                  "- OSKA bytes: %llu (%.0f B/s); ratio vs HKX %.2fx, vs raw float %.2fx\n"
                  "- worst local rotation error %.4f deg, worst local translation error %.4f units, worst model-space "
                  "bone position error %.4f units (%s)\n- conversion time %.1f s\n",
                  n_ok, n_fail, n_skip, total_dur, (unsigned long long)src_bytes, src_bytes / std::max(total_dur, 1e-9),
                  (unsigned long long)raw_bytes, raw_bytes / std::max(total_dur, 1e-9), (unsigned long long)out_bytes,
                  out_bytes / std::max(total_dur, 1e-9), (double)out_bytes / std::max<u64>(src_bytes, 1),
                  (double)out_bytes / std::max<u64>(raw_bytes, 1), worst_rot, worst_trans, worst_model,
                  worst_model_name.c_str(), secs);
    head << buf;
    std::snprintf(buf, sizeof buf,
                  "- body bones (all but weapon/anim-object/camera/x_ helpers): worst rotation error %.4f deg, worst model-space error %.4f units (%s)\n"
                  "- clips by body rotation error: <0.25 deg %u, <1 deg %u, <3 deg %u, >=3 deg %u\n"
                  "- sanitized source keys (absurd values): %llu\n"
                  "- behaviour data (animationdatasinglefile.txt): %u clips matched a clip generator, %u with root "
                  "motion keys, %u trigger events added\n",
                  body_rot, body_model, body_model_name.c_str(), body_rot_hist[0], body_rot_hist[1], body_rot_hist[2],
                  body_rot_hist[3], (unsigned long long)sanitized, n_behav_clips, n_root, n_behav_events);
    head << buf << "\n## Per set\n| set | clips | seconds | HKX B | OSKA B | OSKA B/s | max rot err deg | max trans err | max model err | body rot err | body model err |\n|---|---|---|---|---|---|---|---|---|---|---|\n";
    for (auto &kv : per_set) {
        auto &v = kv.second;
        std::snprintf(buf, sizeof buf, "| %s | %.0f | %.1f | %.0f | %.0f | %.0f | %.4f | %.4f | %.4f | %.4f | %.4f |\n",
                      kv.first.c_str(), v[0], v[1], v[2], v[3], v[3] / std::max(v[1], 1e-9), v[4], v[7], v[5], v[8], v[9]);
        head << buf;
    }
    std::string fail_s = fails.str();
    std::ofstream out(report_path);
    out << rep.str() << "\n## Behaviour projects\n" << behav_report << head.str() << "\n## Failures\n" << (fail_s.empty() ? "none\n" : fail_s);
    out << "\n## Clips\nChannels: dynamic/static/equal-to-bind. Errors: runtime sampling (linear keys at fps, nlerp) vs "
           "Havok spline evaluation at " << opt.error_subsamples << " points per frame.\n";
    for (auto &kv : rows)
        out << "\n### " << kv.first << "\n| clip | tracks | keys | dur s | key Hz | rot | trans | scale | events (hkx + behaviour) | root motion end (x y z, yaw deg) | HKX B | OSKA B | "
               "rot err deg | trans err | model err | body rot err | body model err | sanitized keys |\n|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|\n" << kv.second;
    std::printf("%s", head.str().c_str());
    if (!fail_s.empty()) std::printf("failures:\n%s", fail_s.c_str());
    return n_ok ? 0 : 1;
}

}  // namespace oskanim
