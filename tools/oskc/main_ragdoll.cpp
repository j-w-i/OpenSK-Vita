// osk-ragdoll: the ragdolls of the actor skeletons (osk/ragdoll.h) from their skeleton .nif files.
//
//   osk-ragdoll [--data SKYRIM_DATA_DIR] --out ragdoll.osk
#include "bsa.h"
#include "esm_reader.h"
#include "nif.h"
#include "placed_pose.h"
#include "plugin_list.h"
#include "texture_driver.h"
#include "util.h"

#include <common/pak_writer.h>
#include <osk/anim_sets.h>
#include <osk/hash.h>
#include <osk/pak.h>
#include <osk/ragdoll.h>

#include "anim_format_inc.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>

using namespace oska;

namespace {

constexpr f32 kUnit = 69.99125f; // havok metres -> game units

struct Body {
    std::string name;
    OskRagdollBody d;
    s32 block, parent_block = -1;
};

void vec(Reader &r, f32 *o, f32 k) {
    for (int i = 0; i < 3; i++) o[i] = r.f32_() * k;
    r.f32_();
}

// A body's shape as swept spheres (segment a-b, radius r) in body space, game units.
struct Prim { f32 a[3], b[3], r; };

// Row-major 3x4 rigid transform, translation in game units.
struct Xf34 { f32 m[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0}; };
Xf34 mul(const Xf34 &p, const Xf34 &c) {
    Xf34 o;
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 4; j++)
            o.m[i * 4 + j] = p.m[i * 4] * c.m[j] + p.m[i * 4 + 1] * c.m[4 + j] + p.m[i * 4 + 2] * c.m[8 + j];
        o.m[i * 4 + 3] += p.m[i * 4 + 3];
    }
    return o;
}
void apply(const Xf34 &x, const f32 in[3], f32 out[3]) {
    for (int i = 0; i < 3; i++) out[i] = x.m[i * 4] * in[0] + x.m[i * 4 + 1] * in[1] + x.m[i * 4 + 2] * in[2] + x.m[i * 4 + 3];
}

// The primitives of shape `sh` under transform `x`. bhkTransformShape / bhkConvexTransformShape apply their
// hkTransform (column-major 4x4: three rotation axes, then the translation), a bhkListShape contributes every child.
// Returns -1 for no shape, 1 when it is one capsule or sphere (kept exact), 0 otherwise.
int collect(const NifBlockTable &bt, const std::vector<u8> &d, s32 sh, const Xf34 &x, int depth, std::vector<Prim> &out,
            std::map<std::string, u32> &odd) {
    if (!bt.valid(sh) || depth > 16) return -1;
    const std::string &t = bt.type(sh);
    Reader s(d.data() + bt.offs[(size_t)sh], bt.sizes[(size_t)sh]);
    if (t == "bhkTransformShape" || t == "bhkConvexTransformShape") {
        odd[t]++;
        const s32 child = s.s32_();
        s.u32_(), s.f32_(), s.skip(8);
        f32 f[16];
        for (f32 &v : f) v = s.f32_();
        Xf34 c;
        for (int i = 0; i < 3; i++) {
            for (int j = 0; j < 3; j++) c.m[i * 4 + j] = f[j * 4 + i];
            c.m[i * 4 + 3] = f[12 + i] * kUnit;
        }
        return collect(bt, d, child, mul(x, c), depth + 1, out, odd);
    }
    if (t == "bhkListShape") {
        odd[t]++;
        const u32 n = s.u32_();
        if (n > 4096) return -1;
        std::vector<s32> ch(n);
        for (s32 &c : ch) c = s.s32_();
        int kind = -1;
        for (s32 c : ch) {
            const int k = collect(bt, d, c, x, depth + 1, out, odd);
            if (k >= 0) kind = kind < 0 ? k : 0;
        }
        return kind;
    }
    Prim p{};
    if (t == "bhkCapsuleShape") {
        s.u32_();
        p.r = s.f32_() * kUnit;
        s.skip(8);
        f32 a[3], b[3];
        vec(s, a, kUnit);
        vec(s, b, kUnit);
        apply(x, a, p.a), apply(x, b, p.b);
        out.push_back(p);
        return 1;
    }
    if (t == "bhkSphereShape") {
        s.u32_();
        p.r = s.f32_() * kUnit;
        const f32 z[3] = {0, 0, 0};
        apply(x, z, p.a), apply(x, z, p.b);
        out.push_back(p);
        return 1;
    }
    if (t == "bhkBoxShape") {
        s.u32_(), s.f32_(), s.skip(8);
        f32 h[3];
        vec(s, h, kUnit);
        for (int c = 0; c < 8; c++) {
            const f32 v[3] = {c & 1 ? h[0] : -h[0], c & 2 ? h[1] : -h[1], c & 4 ? h[2] : -h[2]};
            apply(x, v, p.a);
            std::memcpy(p.b, p.a, sizeof p.a);
            out.push_back(p);
        }
        return 0;
    }
    if (t == "bhkConvexVerticesShape") {
        s.u32_(), s.f32_(), s.skip(24);
        for (u32 n = s.u32_(); n; n--) {
            f32 v[3];
            vec(s, v, kUnit);
            apply(x, v, p.a);
            std::memcpy(p.b, p.a, sizeof p.a);
            out.push_back(p);
        }
        return 0;
    }
    odd[t]++;
    return -1;
}

// One capsule for the body: a lone capsule / sphere as it is; anything else the capsule along the longest axis of
// the bounds, its radius the smaller half extent of the other two.
void fit_capsule(const std::vector<Prim> &prims, bool exact, OskRagdollBody &o) {
    if (exact && prims.size() == 1) {
        std::memcpy(o.a, prims[0].a, 12), std::memcpy(o.b, prims[0].b, 12);
        o.radius = prims[0].r;
        return;
    }
    f32 lo[3] = {1e9f, 1e9f, 1e9f}, hi[3] = {-1e9f, -1e9f, -1e9f};
    for (const Prim &p : prims)
        for (int k = 0; k < 3; k++) {
            lo[k] = std::min(lo[k], std::min(p.a[k], p.b[k]) - p.r);
            hi[k] = std::max(hi[k], std::max(p.a[k], p.b[k]) + p.r);
        }
    int l = 0;
    for (int k = 1; k < 3; k++) if (hi[k] - lo[k] > hi[l] - lo[l]) l = k;
    f32 rad = 1e9f;
    for (int k = 0; k < 3; k++) if (k != l) rad = std::min(rad, (hi[k] - lo[k]) * 0.5f);
    for (int k = 0; k < 3; k++) o.a[k] = o.b[k] = (lo[k] + hi[k]) * 0.5f;
    const f32 half = std::max(0.f, (hi[l] - lo[l]) * 0.5f - rad);
    o.a[l] -= half, o.b[l] += half;
    o.radius = rad;
}

// The skeleton's bodies, unordered; what could not be read goes to `odd`.
std::vector<Body> read_bodies(const NifFile &nif, const std::vector<u8> &d, std::map<std::string, u32> &odd) {
    const NifBlockTable &bt = nif.blocks;
    auto block = [&](s32 b) { return Reader(d.data() + bt.offs[(size_t)b], bt.sizes[(size_t)b]); };
    std::vector<Body> out;
    std::map<s32, size_t> of;
    for (const NifCollisionRef &c : nif.collisions) {
        if (!bt.valid(c.block) || bt.type(c.block) != "bhkBlendCollisionObject") continue;
        Reader r = block(c.block);
        r.s32_(), r.u16_();
        const s32 bb = r.s32_();
        if (!bt.valid(bb) || bt.type(bb).compare(0, 12, "bhkRigidBody") || of.count(bb)) continue;
        Reader b = block(bb);
        if (b.size() < 250) { odd["short body"]++; continue; }
        Body o;
        std::memset(&o.d, 0, sizeof o.d);
        o.name = c.owner_name;
        o.block = bb;
        o.d.bone = osk_anim_name_hash(c.owner_name.c_str());
        o.d.parent = -1;
        s32 sh = b.s32_();
        b.seek(164);
        vec(b, o.d.com, kUnit);
        o.d.mass = b.f32_();
        std::vector<Prim> prims;
        int kind = collect(bt, d, sh, Xf34(), 0, prims, odd);
        if (prims.empty()) { odd[kind < 0 ? "no shape" : "empty shape"]++; continue; }
        fit_capsule(prims, kind == 1, o.d);
        if (!(o.d.mass > 0.f)) o.d.mass = 1.f;
        of[bb] = out.size();
        out.push_back(o);
    }
    for (size_t i = 0; i < bt.type_of.size(); i++) {
        std::string t = bt.type((s32)i);
        if (t.compare(0, 3, "bhk") || t.find("Constraint") == std::string::npos) continue;
        Reader r = block((s32)i);
        r.u32_();
        const s32 ea = r.s32_(), eb = r.s32_();
        r.u32_();
        if (t == "bhkMalleableConstraint") {
            static const char *const kinds[] = {"bhkBallAndSocketConstraint", "bhkHingeConstraint", "bhkLimitedHingeConstraint", "", "", "", "", "bhkRagdollConstraint"};
            const u32 k = r.u32_();
            t = k < 8 ? kinds[k] : "";
            r.skip(16);
        }
        if (!of.count(ea) || !of.count(eb)) { odd["loose joint"]++; continue; }
        Body &c = out[of[ea]];
        if (c.parent_block >= 0) { odd["second joint"]++; continue; }
        f32 v[8][3];
        if (t == "bhkRagdollConstraint") {
            for (auto &x : v) vec(r, x, 1.f);
            std::memcpy(c.d.axis_child, v[0], 12), std::memcpy(c.d.perp_child, v[1], 12);
            std::memcpy(c.d.axis_parent, v[4], 12), std::memcpy(c.d.perp_parent, v[5], 12);
            for (int k = 0; k < 3; k++) c.d.joint_child[k] = v[3][k] * kUnit, c.d.joint_parent[k] = v[7][k] * kUnit;
            for (f32 &l : c.d.limit) l = r.f32_();
            c.d.joint = OSK_RAGJ_LIMITED;
        } else if (t == "bhkLimitedHingeConstraint") {
            for (auto &x : v) vec(r, x, 1.f);
            std::memcpy(c.d.axis_child, v[0], 12), std::memcpy(c.d.perp_child, v[1], 12);
            std::memcpy(c.d.axis_parent, v[4], 12), std::memcpy(c.d.perp_parent, v[5], 12);
            for (int k = 0; k < 3; k++) c.d.joint_child[k] = v[3][k] * kUnit, c.d.joint_parent[k] = v[7][k] * kUnit;
            c.d.limit[0] = r.f32_(), c.d.limit[1] = r.f32_();
            c.d.joint = OSK_RAGJ_HINGE;
        } else if (t == "bhkBallAndSocketConstraint") {
            vec(r, c.d.joint_child, kUnit);
            vec(r, c.d.joint_parent, kUnit);
            c.d.joint = OSK_RAGJ_BALL;
        } else {
            odd[t]++;
            continue;
        }
        c.parent_block = eb;
    }
    return out;
}

// Parents first, one root (the one with the most bodies under it); the rest is left out.
std::vector<Body> ordered(const std::vector<Body> &in) {
    std::vector<Body> best;
    for (const Body &root : in) {
        if (root.parent_block >= 0) continue;
        std::vector<Body> o{root};
        for (size_t i = 0; i < o.size() && o.size() <= in.size(); i++)
            for (const Body &b : in)
                if (b.parent_block == o[i].block) o.push_back(b), o.back().d.parent = (s16)i;
        if (o.size() > best.size()) best = o;
    }
    return best;
}

// The bones a placed body's pose (ACHR XRGD) is made of, in its order: every node with a body, as the skeleton's tree has them
// (TESV.exe 0x488bf0), and the body part each says it is.
struct PoseSkel { std::vector<u32> bones; std::vector<u8> parts; };
PoseSkel pose_skel(const NifFile &nif, const std::vector<u8> &d) {
    PoseSkel o;
    for (const NifCollisionRef &c : nif.collisions) {
        const NifBlockTable &bt = nif.blocks;
        if (!bt.valid(c.block) || bt.type(c.block) != "bhkBlendCollisionObject") continue;
        Reader r(d.data() + bt.offs[(size_t)c.block], bt.sizes[(size_t)c.block]);
        r.s32_(), r.u16_();
        const s32 bb = r.s32_();
        if (!bt.valid(bb) || bt.sizes[(size_t)bb] < 8) continue;
        Reader b(d.data() + bt.offs[(size_t)bb], bt.sizes[(size_t)bb]);
        b.u32_();
        o.bones.push_back(osk_anim_name_hash(c.owner_name.c_str()));
        o.parts.push_back((u8)(b.u32_() >> 8 & 0x1fu));
    }
    return o;
}
// Whether a pose of parts `r` is of skeleton `s`: a row more may follow (what the creature is moved about with has no bone here).
// Older files of the draugr's skeletons call the neck a part of the head.
bool pose_of(const std::vector<u8> &r, const std::vector<u8> &s) {
    if (r.size() < s.size()) return false;
    for (size_t i = 0; i < s.size(); i++) if (r[i] != s[i] && (r[i] > 1 || s[i] > 1)) return false;
    for (size_t i = s.size(); i < r.size(); i++) if (r[i]) return false;
    return true;
}
bool plain(const std::vector<u8> &v) { return std::all_of(v.begin(), v.end(), [](u8 b) { return !b; }); }
struct PoseRows : PlacedPose { u32 ref; f32 whole[3]; u32 skel; };
void quat_pack(const f32 q[4], s16 o[3]) {
    const f32 l = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]), k = (q[3] < 0.f ? -32767.f : 32767.f) / l;
    for (int i = 0; i < 3; i++) o[i] = (s16)std::lround(q[i] * k);
}

// How the placed dead lie: the payload of OSK_RAGDOLL_POSES_KEY_PATH.
std::vector<u8> poses(const osk::esm::LoadOrder &lo, const std::map<u64, PoseSkel> &skels) {
    using osk::esm::tag;
    std::vector<OskRagdollPoseSkel> ss;
    std::vector<const PoseSkel *> of;
    std::vector<u32> bones;
    for (const auto &p : skels) {
        ss.push_back({p.first, plain(p.second.parts), (u16)bones.size(), (u16)p.second.bones.size()});
        of.push_back(&p.second);
        bones.insert(bones.end(), p.second.bones.begin(), p.second.bones.end());
    }
    std::vector<PoseRows> all;
    u32 wild = 0, odd = 0, pieces = 0;
    for (const osk::esm::Record &r : lo.records()) {
        if (r.type != tag("ACHR") || !(r.flags & osk::esm::REC_STARTS_DEAD) || lo.winner(r.form_id) != &r || r.deleted()) continue;
        osk::esm::RecordData d;
        const osk::esm::Subrecord *x = lo.read(r, d) ? d.find(tag("XRGD")) : nullptr;
        if (!x) continue;
        PoseRows o{{}, r.form_id, {0, 0, 0}, OSK_RAGDOLL_POSE_OWN};
        if (!pose_rows(x->data, x->size, o)) { wild++; continue; }
        const osk::esm::Subrecord *b = d.find(tag("XRGB")); // the whole skeleton, turned under the reference
        if (b && b->size >= 12) std::memcpy(o.whole, b->data, 12);
        if (!plain(o.parts)) {
            size_t most = 0;
            for (size_t i = 0; i < of.size(); i++)
                if (!ss[i].plain && of[i]->parts.size() > most && pose_of(o.parts, of[i]->parts)) most = of[i]->parts.size(), o.skel = (u32)i;
            if (!most) { odd++; continue; }
        }
        all.push_back(o);
    }
    // One in pieces (a Dwarven sphere's wreck) is none of ours: a part is where it is on most others of its skeleton, or the joints would not hold.
    std::map<std::pair<u32, size_t>, std::vector<f32>> at;
    for (const PoseRows &o : all)
        for (size_t i = 0; o.skel != OSK_RAGDOLL_POSE_OWN && i < ss[o.skel].bone_count * 3u; i++) at[{o.skel, i}].push_back(o.at[i]);
    for (auto &a : at) std::nth_element(a.second.begin(), a.second.begin() + (long)a.second.size() / 2, a.second.end());
    std::sort(all.begin(), all.end(), [](const PoseRows &a, const PoseRows &b) { return a.ref < b.ref; });
    std::vector<OskRagdollPose> pp;
    std::vector<s16> rot;
    for (const PoseRows &o : all) {
        const size_t n = o.skel == OSK_RAGDOLL_POSE_OWN ? o.parts.size() : ss[o.skel].bone_count;
        bool whole = true;
        for (size_t i = 0; o.skel != OSK_RAGDOLL_POSE_OWN && i < n * 3; i++) {
            const std::vector<f32> &m = at[{o.skel, i}];
            if (std::fabs(o.at[i] - m[m.size() / 2]) > 12.f) whole = false;
        }
        if (!whole) { pieces++; continue; }
        pp.push_back({o.ref, o.skel, (u32)(rot.size() / 3), (u32)n});
        for (size_t i = 0; i < n; i++) {
            f32 a[4], w[4], q[4];
            s16 s[3];
            turn_quat(&o.turn[i * 3], a);
            if (!i) turn_quat(o.whole, w), quat_mul(w, a, q), std::memcpy(a, q, sizeof a);
            quat_pack(a, s);
            rot.insert(rot.end(), s, s + 3);
        }
    }
    std::printf("%zu placed bodies lie as they were left (%u thrown about, %u in pieces, %u of a skeleton not known)\n", pp.size(), wild, pieces, odd);
    const OskRagdollPosesHeader h{OSK_RAGDOLL_POSES_MAGIC, OSK_RAGDOLL_POSES_VERSION, (u32)ss.size(), (u32)bones.size(), (u32)pp.size(), (u32)(rot.size() / 3), {0, 0}};
    std::vector<u8> pl((const u8 *)&h, (const u8 *)&h + sizeof h);
    auto add = [&](const void *v, size_t n) { pl.insert(pl.end(), (const u8 *)v, (const u8 *)v + n); };
    add(ss.data(), ss.size() * sizeof ss[0]);
    add(bones.data(), bones.size() * sizeof bones[0]);
    add(pp.data(), pp.size() * sizeof pp[0]);
    add(rot.data(), rot.size() * sizeof rot[0]);
    return pl;
}

} // namespace

int main(int argc, char **argv) {
    std::string data = default_skyrim_data_dir(), out, err;
    for (int i = 1; i < argc; i++) {
        const std::string a = argv[i];
        if (a == "--data" && i + 1 < argc) data = argv[++i];
        else if (a == "--out" && i + 1 < argc) out = argv[++i];
        else { std::fprintf(stderr, "usage: osk-ragdoll [--data DIR] --out ragdoll.osk\n"); return 2; }
    }
    if (out.empty()) { std::fprintf(stderr, "usage: osk-ragdoll [--data DIR] --out ragdoll.osk\n"); return 2; }
    BsaSet set;
    if (!set.open_data_dir(data, {"Meshes"}, &err)) { std::fprintf(stderr, "error: %s\n", err.c_str()); return 1; }
    std::map<u64, std::vector<OskRagdollBody>> defs;
    std::map<u64, PoseSkel> skels;
    for (const OskAnimSetDesc &a : kOskAnimSets) {
        std::string hkx = a.skeleton, nif_path = a.ext_nif ? a.ext_nif : hkx.substr(0, hkx.size() - 4) + ".nif";
        std::vector<u8> d;
        NifFile nif;
        NifParseOptions po;
        po.collision = true;
        std::map<std::string, u32> odd;
        if (!set.extract(nif_path, d, &err) || !nif_parse(d.data(), d.size(), po, nif, err)) { std::printf("%s: %s\n", nif_path.c_str(), err.c_str()); continue; }
        std::vector<Body> b;
        try {
            b = ordered(read_bodies(nif, d, odd));
        } catch (const ParseError &e) {
            std::printf("%s: %s\n", nif_path.c_str(), e.what());
            continue;
        }
        std::printf("%-70s %zu bodies", nif_path.c_str(), b.size());
        for (const auto &o : odd) std::printf(", %s x%u", o.first.c_str(), o.second);
        std::printf("\n");
        if (b.size() < 2 || b.size() > OSK_RAGDOLL_MAX_BODIES) continue;
        std::vector<OskRagdollBody> &v = defs[osk_path_key(hkx.c_str())];
        for (const Body &x : b) v.push_back(x.d);
        const PoseSkel ps = pose_skel(nif, d);
        if (!ps.bones.empty() && ps.bones[0] == b[0].d.bone) skels[osk_path_key(hkx.c_str())] = ps;
    }
    OskRagdollHeader h{OSK_RAGDOLL_MAGIC, OSK_RAGDOLL_VERSION, (u32)defs.size(), 0};
    std::vector<OskRagdollDef> dd;
    std::vector<OskRagdollBody> bb;
    for (const auto &p : defs) {
        dd.push_back({p.first, (u32)bb.size(), (u32)p.second.size()});
        bb.insert(bb.end(), p.second.begin(), p.second.end());
    }
    h.body_count = (u32)bb.size();
    std::vector<u8> pl((const u8 *)&h, (const u8 *)&h + sizeof h);
    pl.insert(pl.end(), (const u8 *)dd.data(), (const u8 *)(dd.data() + dd.size()));
    pl.insert(pl.end(), (const u8 *)bb.data(), (const u8 *)(bb.data() + bb.size()));
    osk::esm::LoadOrder lo;
    for (const std::string &m : osk::esm::default_plugins(data))
        if (!lo.add_file(data + "/" + m, &err)) { std::fprintf(stderr, "error: %s\n", err.c_str()); return 1; }
    if (!lo.build(&err)) { std::fprintf(stderr, "error: %s\n", err.c_str()); return 1; }
    const std::vector<u8> lie = poses(lo, skels);
    osk::PakWriter pw;
    if (!pw.open(out) || !pw.add(osk_path_key(OSK_RAGDOLL_KEY_PATH), OSK_ASSET_RAW, pl.data(), pl.size(), OSK_RAGDOLL_KEY_PATH) ||
        !pw.add(osk_path_key(OSK_RAGDOLL_POSES_KEY_PATH), OSK_ASSET_RAW, lie.data(), lie.size(), OSK_RAGDOLL_POSES_KEY_PATH) || !pw.finish()) {
        std::fprintf(stderr, "error: cannot write %s\n", out.c_str());
        return 1;
    }
    std::printf("wrote %s: %zu skeletons, %zu bodies, %zu B\n", out.c_str(), dd.size(), bb.size(), pl.size());
    return 0;
}
