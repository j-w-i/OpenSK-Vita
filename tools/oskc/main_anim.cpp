// osk-anim: Skyrim animation compiler (HKX -> OSKS skeletons + OSKA clips in an OSKP archive).
//   osk-anim list    <Animations.bsa> [prefix]
//   osk-anim dump    <Animations.bsa> <path.hkx>
//   osk-anim convert <Animations.bsa> <out.osk> <report.txt> [list.txt] [--meshes <Meshes.bsa>] [--skip-pak <base.osk>]
//        list.txt lines: "skeleton <path>", "project <skeleton> <Project.txt> <dir>", "anim <skeleton path> <anim path
//        or prefix*>", "extend <out.hkx>|<base.hkx>|<skeleton.nif>|<bone prefix>" (T-CHARS4, needs --meshes)
//        (without a list, the built-in humanoid + creature set is used: osk-anim builtin-list all).
//        --skip-pak: entries the base pak already holds are not written (overlay paks, T-CHARS4).
//   osk-anim fpcam   <Animations.bsa> <out.osk> [first-person anim...]   the first-person camera's way through them
//        (osk/fpcam.h; default: the ones at Helgen's chopping block)
//   osk-anim builtin-list [all|sets]   prints the built-in line list (sets = osk/anim_sets.h only)
#include "anim_build.h"
#include "anim_motion.h"
#include "hkx.h"
#include "hkx_bsa.h"

#include "common/pak_writer.h"

#include <osk/fpcam.h>
#include <osk/hash.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>

using namespace oskanim;

// The first-person skeleton's camera bone through each clip, the clip's own motion added.
static int cmd_fpcam(const HkxBsa &bsa, const char *out, std::vector<std::string> list) {
    static const char dir[] = "meshes/actors/character/_1stperson/";
    if (list.empty())
        for (const char *n : {"enter", "idle", "chop", "idleonblockplayer", "alduinreaction"})
            list.push_back(std::string(dir) + "animations/aoexecutionee" + n + ".hkx");
    if (list.size() == 5) // and the cart on the way there
        for (const char *n : {"idle", "sway", "exit"}) list.push_back(std::string(dir) + "animations/cartprisonerc" + n + ".hkx");
    std::string err;
    std::vector<u8> d;
    auto load = [&](const std::string &path, HkxPack &pk) {
        const HkxBsaFile *f = bsa.find(path);
        return f && bsa.extract(*f, d, &err) && pk.parse(d, &err);
    };
    HkxPack sp;
    std::vector<HkxSkeleton> sks;
    if (!load(std::string(dir) + "characterassets/skeletonfirst.hkx", sp) || !hkx_read_skeletons(sp, sks, &err)) {
        std::fprintf(stderr, "first-person skeleton: %s\n", err.c_str());
        return 1;
    }
    const HkxSkeleton *sk = anim_pick_skeleton(sks);
    int cam = -1;
    for (size_t b = 0; b < sk->bones.size(); b++) if (sk->bones[b].find("Camera1st") != std::string::npos) cam = (int)b;
    if (cam < 0 || sk->parents[cam] != 0) { std::fprintf(stderr, "no camera bone under the root\n"); return 1; }
    std::map<std::string, AnimBehaviorData> motion;
    std::vector<AdProject> projects;
    std::string rep;
    const HkxBsaFile *mf = bsa.find("meshes/animationdatasinglefile.txt");
    if (mf && bsa.extract(*mf, d, &err) && ad_parse(std::string(d.begin(), d.end()), projects, &err))
        ad_resolve_project(bsa, projects, "FirstPerson.txt", "meshes/actors/character/_1stperson", motion, &rep, &err);
    std::map<u64, std::vector<f32>> tracks;
    const f32 hz = 30.f;
    for (auto &raw : list) {
        const std::string path = hkx_norm_path(raw);
        HkxPack ap;
        HkxSplineAnim an;
        HkxBinding bd;
        if (!load(path, ap) || !hkx_read_animation(ap, an, bd, &err)) { std::fprintf(stderr, "%s: %s\n", path.c_str(), err.c_str()); return 1; }
        AnimBuildOptions opt;
        std::vector<u8> pl = anim_build_oska(*sk, 0, an, bd, opt, nullptr, &err);
        if (pl.empty()) { std::fprintf(stderr, "%s: %s\n", path.c_str(), err.c_str()); return 1; }
        const AdMotion *mo = motion.count(path) ? motion[path].motion : nullptr;
        std::vector<f32> keys;
        const int n = (int)(an.duration * hz + 0.5f) + 1;
        RefPose rp;
        for (int i = 0; i < n; i++) {
            const double t = std::min((double)an.duration, (double)i / hz);
            rp.init(*sk);
            anim_ref_sample(pl.data(), pl.size(), t, rp);
            f32 k[7];
            for (int c = 0; c < 3; c++) k[c] = (f32)(rp.t[c] + rp.t[cam * 3 + c]); // the root never turns
            for (int c = 0; c < 4; c++) k[3 + c] = (f32)rp.q[cam * 4 + c];
            if (mo && mo->duration > 0.f && !mo->rot.empty()) { // the way it turns him (about the up axis)
                f32 t0 = 0.f, a = 0.f, turn = 0.f;
                for (auto &v : mo->rot) {
                    f32 b = 2.f * std::atan2(v[3], v[4]);
                    while (b - a > 3.14159265f) b -= 6.2831853f;
                    while (b - a < -3.14159265f) b += 6.2831853f;
                    const f32 w = v[0] > t0 ? std::min(1.f, ((f32)t - t0) / (v[0] - t0)) : 1.f;
                    turn = a + (b - a) * w;
                    if (t <= v[0]) break;
                    t0 = v[0], a = b;
                }
                const f32 c = std::cos(turn), s = std::sin(turn), hc = std::cos(turn * 0.5f), hs = std::sin(turn * 0.5f);
                const f32 x = k[0], y = k[1], qx = k[3], qy = k[4], qz = k[5], qw = k[6];
                k[0] = c * x - s * y, k[1] = s * x + c * y;
                k[3] = hc * qx - hs * qy, k[4] = hc * qy + hs * qx, k[5] = hc * qz + hs * qw, k[6] = hc * qw - hs * qz;
            }
            if (mo && mo->duration > 0.f && !mo->trans.empty()) { // keyed from nothing at the start
                f32 t0 = 0.f, a[3] = {0.f, 0.f, 0.f};
                for (auto &v : mo->trans) {
                    if (t <= v[0] || &v == &mo->trans.back()) {
                        const f32 w = v[0] > t0 ? std::min(1.f, ((f32)t - t0) / (v[0] - t0)) : 1.f;
                        for (int c = 0; c < 3; c++) k[c] += a[c] + (v[1 + c] - a[c]) * w;
                        break;
                    }
                    t0 = v[0];
                    for (int c = 0; c < 3; c++) a[c] = v[1 + c];
                }
            }
            keys.insert(keys.end(), k, k + 7);
        }
        std::string third = path;
        third.erase(third.find("_1stperson/"), std::strlen("_1stperson/"));
        std::printf("%s: %d keys%s\n", third.c_str(), n, mo ? ", moves" : "");
        tracks[osk_path_key(third.c_str())] = std::move(keys);
    }
    OskFpcamHeader h = {OSK_FPCAM_MAGIC, OSK_FPCAM_VERSION, (u32)tracks.size(), 0};
    std::vector<OskFpcamTrack> rows;
    std::vector<f32> all;
    for (auto &kv : tracks) {
        rows.push_back({kv.first, (u32)(all.size() / 7), (u32)(kv.second.size() / 7), hz, 0});
        all.insert(all.end(), kv.second.begin(), kv.second.end());
    }
    h.key_count = (u32)(all.size() / 7);
    std::vector<u8> b((const u8 *)&h, (const u8 *)(&h + 1));
    b.insert(b.end(), (const u8 *)rows.data(), (const u8 *)(rows.data() + rows.size()));
    b.insert(b.end(), (const u8 *)all.data(), (const u8 *)(all.data() + all.size()));
    osk::PakWriter pw;
    if (!pw.open(out) || !pw.add(osk_path_key(OSK_FPCAM_KEY_PATH), OSK_ASSET_RAW, b.data(), b.size(), OSK_FPCAM_KEY_PATH) || !pw.finish()) {
        std::fprintf(stderr, "error: cannot write %s\n", out);
        return 1;
    }
    return 0;
}

static int usage() {
    std::fprintf(stderr,
                 "usage: osk-anim list <bsa> [prefix]\n"
                 "       osk-anim dump <bsa> <path.hkx>\n"
                 "       osk-anim convert <bsa> <out.osk> <report.txt> [list.txt] [--meshes <Meshes.bsa>] [--skip-pak <base.osk>]\n"
                 "       osk-anim builtin-list [all|sets]\n");
    return 2;
}

static int cmd_dump(const HkxBsa &bsa, const std::string &path) {
    const HkxBsaFile *f = bsa.find(path);
    if (!f) { std::fprintf(stderr, "not found: %s\n", path.c_str()); return 1; }
    std::vector<u8> d;
    std::string err;
    if (!bsa.extract(*f, d, &err)) { std::fprintf(stderr, "%s\n", err.c_str()); return 1; }
    HkxPack pk;
    if (!pk.parse(std::move(d), &err)) { std::fprintf(stderr, "%s\n", err.c_str()); return 1; }
    std::printf("%s: %zu bytes, pointer %u, version '%s'\n", path.c_str(), pk.data().size(), pk.ptr_size(),
                pk.contents_version().c_str());
    for (auto &s : pk.sections())
        std::printf("  section %-16s start %u local %u global %u virt %u exports %u imports %u end %u\n", s.tag.c_str(),
                    s.start, s.local, s.global, s.virt, s.exports, s.imports, s.end);
    std::printf("  root @%u (%s)\n", pk.root(), pk.class_of(pk.root()) ? pk.class_of(pk.root()) : "?");
    for (auto &o : pk.objects()) std::printf("  obj @%u %s\n", o.first, o.second.c_str());
    std::vector<HkxSkeleton> sks;
    if (!hkx_read_skeletons(pk, sks, &err)) std::printf("  skeleton error: %s\n", err.c_str());
    for (auto &s : sks) {
        std::printf("  skeleton '%s' %zu bones\n", s.name.c_str(), s.bones.size());
        for (size_t i = 0; i < s.bones.size(); i++)
            std::printf("    %3zu %-32s parent %3d t(%.3f %.3f %.3f) q(%.4f %.4f %.4f %.4f) s %.3f\n", i,
                        s.bones[i].c_str(), s.parents[i], s.ref_pose[i].t[0], s.ref_pose[i].t[1], s.ref_pose[i].t[2],
                        s.ref_pose[i].q[0], s.ref_pose[i].q[1], s.ref_pose[i].q[2], s.ref_pose[i].q[3],
                        s.ref_pose[i].s[0]);
    }
    if (!pk.of_class("hkaSplineCompressedAnimation").empty()) {
        HkxSplineAnim a;
        HkxBinding b;
        if (!hkx_read_animation(pk, a, b, &err)) { std::printf("  anim error: %s\n", err.c_str()); return 1; }
        std::printf("  anim: duration %.4f tracks %u float %u frames %u blocks %u fpb %u frame_dt %.5f\n", a.duration,
                    a.num_tracks, a.num_float_tracks, a.num_frames, a.num_blocks, a.max_frames_per_block,
                    a.frame_duration);
        std::printf("  rot quant hist: polar32 %u tc40 %u tc48 %u tc24 %u s16 %u raw %u; pos quant 8b %u 16b %u\n",
                    a.rot_quant_hist[0], a.rot_quant_hist[1], a.rot_quant_hist[2], a.rot_quant_hist[3],
                    a.rot_quant_hist[4], a.rot_quant_hist[5], a.pos_quant_hist[0], a.pos_quant_hist[1]);
        std::printf("  rotation control point hemisphere flips fixed: %u\n", a.rot_cp_flips);
        std::printf("  binding skeleton '%s' tracks %zu blend %d\n", b.skeleton_name.c_str(), b.track_to_bone.size(),
                    b.blend_hint);
        for (size_t i = 0; i < a.annotation_tracks.size(); i++)
            for (auto &an : a.annotation_tracks[i])
                std::printf("  event track %zu '%s' t=%.4f '%s'\n", i, a.annotation_track_names[i].c_str(), an.time,
                            an.text.c_str());
        for (u32 t = 0; t < a.num_tracks && t < 4; t++) {
            double tt[3], q[4], s[3];
            for (double time : {0.0, (double)a.duration * 0.5, (double)a.duration}) {
                a.eval(t, time, tt, q, s);
                std::printf("    track %u bone %d t=%.3f: T(%.3f %.3f %.3f) Q(%.4f %.4f %.4f %.4f) S %.3f\n", t,
                            b.track_to_bone.empty() ? (int)t : b.track_to_bone[t], time, tt[0], tt[1], tt[2], q[0], q[1],
                            q[2], q[3], s[0]);
            }
        }
    }
    return 0;
}

int main(int argc, char **argv) {
    if (argc >= 2 && std::string(argv[1]) == "builtin-list") {
        for (auto &l : anim_builtin_lines(argc > 2 ? argv[2] : "all")) std::printf("%s\n", l.c_str());
        return 0;
    }
    if (argc < 3) return usage();
    std::string cmd = argv[1];
    HkxBsa bsa;
    std::string err;
    if (!bsa.open(argv[2], &err)) { std::fprintf(stderr, "error: %s\n", err.c_str()); return 1; }
    if (cmd == "list") {
        std::string prefix = argc > 3 ? hkx_norm_path(argv[3]) : std::string();
        for (auto &f : bsa.files())
            if (f.path.compare(0, prefix.size(), prefix) == 0) std::printf("%9u %s\n", f.size, f.path.c_str());
        return 0;
    }
    if (cmd == "fpcam" && argc >= 4) return cmd_fpcam(bsa, argv[3], std::vector<std::string>(argv + 4, argv + argc));
    if (cmd == "dump" && argc >= 4) return cmd_dump(bsa, argv[3]);
    if (cmd == "motion" && argc >= 5) {  // osk-anim motion <bsa> <Project.txt> <project dir> [anim path]
        const HkxBsaFile *f = bsa.find("meshes/animationdatasinglefile.txt");
        std::vector<u8> d;
        std::vector<AdProject> projects;
        if (!f || !bsa.extract(*f, d, &err) || !ad_parse(std::string(d.begin(), d.end()), projects, &err)) {
            std::fprintf(stderr, "animationdata: %s\n", err.c_str());
            return 1;
        }
        std::map<std::string, AnimBehaviorData> m;
        std::string rep;
        if (!ad_resolve_project(bsa, projects, argv[3], argv[4], m, &rep, &err)) { std::fprintf(stderr, "%s\n", err.c_str()); return 1; }
        std::printf("%s", rep.c_str());
        for (auto &kv : m) {
            if (argc > 5 && kv.first != hkx_norm_path(argv[5])) continue;
            const AnimBehaviorData &b = kv.second;
            std::printf("%s <- %s (id %d, %u generators) motion %s", kv.first.c_str(), b.clip_name.c_str(), b.clip_id,
                        b.clip_generators, b.motion ? "yes" : "no");
            if (b.motion) {
                const auto &mo = *b.motion;
                std::printf(" dur %.3f T%zu R%zu", mo.duration, mo.trans.size(), mo.rot.size());
                if (!mo.trans.empty())
                    std::printf(" last T(%.3f: %.2f %.2f %.2f)", mo.trans.back()[0], mo.trans.back()[1], mo.trans.back()[2], mo.trans.back()[3]);
            }
            for (auto &t : b.triggers) std::printf(" [%s@%.3f]", t.name.c_str(), t.time);
            std::printf("\n");
        }
        return 0;
    }
    if (cmd == "check" && argc >= 5) {  // osk-anim check <bsa> <skeleton.hkx> <anim.hkx>
        HkxPack sp, ap;
        std::vector<u8> d;
        const HkxBsaFile *sf = bsa.find(argv[3]), *af = bsa.find(argv[4]);
        if (!sf || !af) { std::fprintf(stderr, "not found\n"); return 1; }
        std::vector<HkxSkeleton> sks;
        HkxSplineAnim an;
        HkxBinding bd;
        if (!bsa.extract(*sf, d, &err) || !sp.parse(d, &err) || !hkx_read_skeletons(sp, sks, &err) ||
            !bsa.extract(*af, d, &err) || !ap.parse(d, &err) || !hkx_read_animation(ap, an, bd, &err)) {
            std::fprintf(stderr, "%s\n", err.c_str());
            return 1;
        }
        AnimBuildOptions opt;
        AnimStats st;
        const HkxSkeleton *sk = anim_pick_skeleton(sks);
        std::vector<u8> pl = anim_build_oska(*sk, 0, an, bd, opt, &st, &err);
        if (pl.empty()) { std::fprintf(stderr, "%s\n", err.c_str()); return 1; }
        if (argc > 5) {  // print model-space joint positions (OSKA runtime-equivalent sampling) at N times
            int n = std::atoi(argv[5]);
            RefPose rp;
            std::vector<double> pos;
            for (int i = 0; i < n; i++) {
                double t = an.duration * i / std::max(1, n - 1);
                rp.init(*sk);
                anim_ref_sample(pl.data(), pl.size(), t, rp);
                anim_ref_model_positions(*sk, rp, pos);
                for (size_t b = 0; b < sk->bones.size(); b++)
                    std::printf("P %d %zu %d %.3f %.3f %.3f %s\n", i, b, sk->parents[b], pos[b * 3], pos[b * 3 + 1],
                                pos[b * 3 + 2], sk->bones[b].c_str());
            }
        }
        std::printf("bytes %u rot err %.4f deg (track %u '%s' t=%.4f) trans err %.5f model err %.4f sanitized %u\n",
                    st.out_bytes, st.max_rot_err_deg, st.worst_rot_track, sk->bones[st.worst_rot_track].c_str(),
                    st.worst_rot_time, st.max_trans_err, st.max_model_err, st.sanitized_keys);
        return 0;
    }
    if (cmd == "convert" && argc >= 5) {
        AnimConvertExtra ex;
        const char *list = nullptr;
        for (int i = 5; i < argc; i++) {
            std::string a = argv[i];
            if (a == "--meshes" && i + 1 < argc) ex.meshes_bsa = argv[++i];
            else if (a == "--skip-pak" && i + 1 < argc) ex.skip_pak = argv[++i];
            else if (!list && a.compare(0, 2, "--") != 0) list = argv[i];
            else return usage();
        }
        return anim_convert(bsa, argv[3], argv[4], list, &ex);
    }
    return usage();
}
