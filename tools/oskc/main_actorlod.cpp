// osk-actorlod: index-only reduced-detail levels of the skinned meshes -> actorlod.osk (osk/actorlod.h). T-ACTORLOD.
//
//   osk-actorlod --out actorlod.osk [--report FILE.csv] [--threads N] [--error L1,L2] [--min-tris N] [--only HEXKEY]
//                pak.osk ...
//
// Paks in MOUNT ORDER (a later pak's entry replaces an earlier one with the same key, like osk_assets_find). Every skinned
// OSKM mesh gets up to two levels over its own vertices:
//   - error driven: level l removes what it can within --error[l] Skyrim units (a person is 128 units tall), so the levels
//     of different meshes switch at about the same distance;
//   - the metric is position + normal + texture coordinates + bone weights (the weights through a fixed random projection:
//     a collapse across a joint costs as much as moving the vertex by the joint's bending), so joints do not collapse;
//   - a dense mesh with a single such level gets one within 0.2 units before it, which cannot be told from it close up;
//   - border vertices are locked (neck, wrist, ankle and armour seams stay closed), except in hair, whose cards are all
//     border: a hair piece keeps at least kHairArea of its area at every level or keeps its full detail;
//   - translucent pieces (eyes, brows, lashes) and eyes keep their base indices (T-ACTLOD drops them when small);
//   - the inside of the mouth (hidden, its own alpha-tested draw) is not drawn from level 1 on;
//   - pieces with the same material and bone palette are drawn by one draw (the index list of the first one; the others
//     are empty).
// Every index is checked before it is written. Never commit the output (derived from game data).
#include "pak_read.h"

#include "common/pak_writer.h"

#include <meshoptimizer.h>
#include <osk/actorlod.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

using namespace oska;

namespace {

constexpr f32 kPersonHeight = 128.f;
constexpr f32 kNormalUnits = 1.0f;  // a normal turned by 90 degrees counts like moving the vertex by about this much
constexpr f32 kUvScale = 0.5f;      // a texture shift of one unit of surface counts like half a unit
constexpr f32 kSkinUnits = 4.0f;    // bone weight moved completely to another bone
constexpr f32 kHairArea = 0.80f;
constexpr f32 kHeadError = 1.5f;    // FaceGen heads: full detail up to 1.5x the distance of other meshes
constexpr f32 kFineError = 0.2f;    // less than a pixel where somebody sits across from the camera (130 units away)
constexpr u32 kDenseTris = 1500;
constexpr int kSkinAttr = 24, kAttr = 3 + 2 + kSkinAttr;  // meshopt: at most 32

struct Opt {
    f32 err[2] = {0.8f, 2.5f};
    u32 min_tris = 48;
};

struct V {
    f32 p[3], n[3], uv[2];
    u16 bone[4];
    f32 w[4];
};

f32 half(u16 h) {
    const u32 s = h >> 15, e = (h >> 10) & 31, m = h & 1023;
    const f32 v = e ? std::ldexp(1.f + (f32)m / 1024.f, (int)e - 15) : std::ldexp((f32)m, -24);
    return s ? -v : v;
}

f32 len3(const f32 *v) { return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); }

f32 tri_area(const f32 *a, const f32 *b, const f32 *c) {
    const f32 u[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]}, v[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
    const f32 x[3] = {u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]};
    return 0.5f * len3(x);
}

struct Result {
    u64 key = 0;
    std::vector<u8> blob;  // empty = no levels
    u32 submeshes = 0, tris = 0, level_tris[2] = {}, draws[3] = {}, levels = 0, size = 0, hair_tris = 0, hair1 = 0, hair2 = 0;
    f32 error[2] = {};
    std::string note;
};

// Human mouths only: an orc's tusks and a beast's open muzzle can be seen.
bool is_mouth(u64 key) { return key == osk_path_key("textures/actors/character/mouth/mouthhuman.dds"); }

struct Sub {
    u32 vfirst, vcount, ifirst, icount;
    const OskMaterial *mt;
    const OskSkinSubmesh *sk;
    bool keep, hair, mouth;
    std::vector<u32> bones;  // palette: distinct bone ids
};

Result build(u64 key, const std::vector<u8> &P, const Opt &opt) {
    Result R;
    R.key = key;
    const OskMeshHeader *h = (const OskMeshHeader *)P.data();
    if (P.size() < sizeof *h || !osk_actorlod_fingerprint(P.data(), (u32)P.size())) { R.note = "not a skinned mesh"; return R; }
    R.submeshes = h->submesh_count;
    R.size = (u32)P.size();
    R.tris = h->index_count / 3;
    R.draws[0] = h->submesh_count;
    if ((h->flags & (OSK_MESH_F_LODS | OSK_MESH_F_LODCELLS | OSK_MESH_F_MATANIM)) || h->reserved[1]) { R.note = "reserved[1] in use"; return R; }
    if (!h->reserved[0] || (u64)h->reserved[0] + sizeof(OskSkinHeader) > P.size()) { R.note = "no skin header"; return R; }
    const OskSkinHeader *sk = (const OskSkinHeader *)(P.data() + h->reserved[0]);
    if (sk->magic != OSK_SKIN_MAGIC || sk->submesh_count != h->submesh_count) { R.note = "bad skin header"; return R; }

    // bones: two mesh bones are the same when the node AND the bind matrix are (the renderer's matrices are then equal)
    std::map<std::pair<u64, std::string>, u32> bone_ids;
    std::vector<u32> bone_id(sk->bone_count);
    for (u32 b = 0; b < sk->bone_count; b++) {
        u64 hs;
        std::memcpy(&hs, P.data() + sk->bone_hash_offset + 8u * b, 8);
        std::string inv((const char *)P.data() + sk->inv_bind_offset + 48u * b, 48);
        bone_id[b] = bone_ids.emplace(std::make_pair(hs, inv), (u32)bone_ids.size()).first->second;
    }
    const u16 *pal_idx = (const u16 *)(P.data() + sk->palette_index_offset);
    std::vector<Sub> subs(h->submesh_count);
    bool head = false;
    std::vector<V> vs(h->vertex_count);
    for (u32 s = 0; s < h->submesh_count; s++) {
        const OskSubmesh *sm = (const OskSubmesh *)(P.data() + h->submesh_offset) + s;
        Sub &S = subs[s];
        S.vfirst = sm->vertex_first; S.vcount = sm->vertex_count; S.ifirst = sm->index_first; S.icount = sm->index_count;
        S.mt = (const OskMaterial *)(P.data() + h->material_offset) + sm->material;
        S.sk = (const OskSkinSubmesh *)(P.data() + sk->palette_offset) + s;
        S.mouth = is_mouth(S.mt->diffuse_key);
        S.hair = S.mt->shader_class == OSK_SHADER_HAIR;
        head = head || S.hair || S.mouth || S.sk->body_part == 230;
        S.keep = !S.mouth && ((S.mt->flags & (OSK_MAT_ALPHA_BLEND | OSK_MAT_EFFECT | OSK_MAT_WATER)) || S.mt->shader_class == OSK_SHADER_EYE);
        for (u32 j = 0; j < S.sk->palette_count; j++) S.bones.push_back(bone_id[pal_idx[S.sk->palette_first + j]]);
        for (u32 i = 0; i < S.vcount; i++) {
            const u8 *q = P.data() + h->vertex_offset + (size_t)(S.vfirst + i) * 32u;
            V &v = vs[S.vfirst + i];
            s16 pq[3];
            u16 uq[2];
            std::memcpy(pq, q, 6);
            std::memcpy(uq, q + 12, 4);
            for (int k = 0; k < 3; k++) {
                v.p[k] = (f32)pq[k] * h->pos_scale[k] + h->pos_bias[k];
                v.n[k] = (f32)(s8)q[8 + k] / 127.f;
            }
            for (int k = 0; k < 2; k++) v.uv[k] = half(uq[k]);
            for (int k = 0; k < 4; k++) {
                const u32 bi = q[24 + k];
                v.w[k] = (f32)q[28 + k] / 255.f;
                v.bone[k] = (u16)(bi < S.bones.size() ? S.bones[bi] : 0);
                if (bi >= S.bones.size() && v.w[k] > 0) { R.note = "bone index outside the palette"; return R; }
            }
        }
    }

    const u32 nv = h->vertex_count;
    const u16 *ib = (const u16 *)(P.data() + h->index_offset);
    // units per texture coordinate, per submesh
    std::vector<f32> att((size_t)nv * kAttr);
    u32 rng = 0x9E3779B9u;
    std::vector<f32> proj(bone_ids.size() * kSkinAttr);
    for (f32 &x : proj) {  // xorshift, +-1
        rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
        x = (rng & 0x10000u) ? 1.f : -1.f;
    }
    f32 mn[3] = {1e30f, 1e30f, 1e30f}, mx[3] = {-1e30f, -1e30f, -1e30f};
    for (const V &v : vs)
        for (int k = 0; k < 3; k++) { mn[k] = std::min(mn[k], v.p[k]); mx[k] = std::max(mx[k], v.p[k]); }
    const f32 ext = std::max(mx[0] - mn[0], std::max(mx[1] - mn[1], mx[2] - mn[2]));
    if (!(ext > 0)) { R.note = "empty"; return R; }
    std::vector<u32> all, owner(nv, 0);
    std::vector<std::vector<u32>> hair_idx(subs.size());
    for (u32 s = 0; s < subs.size(); s++) {
        const Sub &S = subs[s];
        double a3 = 0, auv = 0;
        for (u32 i = 0; i + 2 < S.icount; i += 3) {
            const V *t[3];
            for (int k = 0; k < 3; k++) {
                const u32 ix = ib[S.ifirst + i + k];
                if (ix >= S.vcount) { R.note = "base index out of range"; return R; }
                t[k] = &vs[S.vfirst + ix];
                if (!S.keep && !S.mouth) (S.hair ? hair_idx[s] : all).push_back(S.vfirst + ix);
            }
            a3 += tri_area(t[0]->p, t[1]->p, t[2]->p);
            auv += 0.5 * std::fabs((t[1]->uv[0] - t[0]->uv[0]) * (t[2]->uv[1] - t[0]->uv[1]) -
                                   (t[2]->uv[0] - t[0]->uv[0]) * (t[1]->uv[1] - t[0]->uv[1]));
        }
        const f32 dens = auv > 1e-9 ? (f32)std::sqrt(a3 / auv) : 0.f;
        for (u32 i = 0; i < S.vcount; i++) {
            const V &v = vs[S.vfirst + i];
            f32 *a = &att[(size_t)(S.vfirst + i) * kAttr];
            owner[S.vfirst + i] = s;
            for (int k = 0; k < 3; k++) a[k] = v.n[k] * kNormalUnits;
            for (int k = 0; k < 2; k++) a[3 + k] = v.uv[k] * dens * kUvScale;
            const f32 sw = kSkinUnits * std::max(1.f, ext / kPersonHeight) / std::sqrt((f32)kSkinAttr);
            for (int k = 0; k < kSkinAttr; k++) {
                f32 x = 0;
                for (int b = 0; b < 4; b++)
                    if (v.w[b] > 0) x += v.w[b] * proj[(size_t)v.bone[b] * kSkinAttr + k];
                a[5 + k] = x * sw;
            }
        }
    }
    size_t cand = all.size() / 3;
    for (const auto &v : hair_idx) cand += v.size() / 3;
    for (const auto &v : hair_idx) R.hair_tris += (u32)v.size() / 3;
    if (cand < opt.min_tris) { R.note = "too small"; return R; }

    // border vertices: position-welded edges used by one triangle only; locked (hair is not in `all`)
    std::vector<u8> lock(nv, 0);
    {
        std::vector<u32> weld(nv);
        std::unordered_map<std::string, u32> seen;
        for (u32 i = 0; i < nv; i++) weld[i] = seen.emplace(std::string((const char *)vs[i].p, 12), i).first->second;
        std::unordered_map<u64, int> edge;
        for (size_t i = 0; i + 2 < all.size(); i += 3)
            for (int k = 0; k < 3; k++) {
                const u32 a = weld[all[i + k]], b = weld[all[i + (k + 1) % 3]];
                edge[(u64)std::min(a, b) << 32 | std::max(a, b)]++;
            }
        std::vector<u8> wl(nv, 0);
        for (size_t i = 0; i + 2 < all.size(); i += 3)
            for (int k = 0; k < 3; k++) {
                const u32 a = all[i + k], b = all[i + (k + 1) % 3];
                const u32 wa = weld[a], wb = weld[b];
                if (edge[(u64)std::min(wa, wb) << 32 | std::max(wa, wb)] == 1) wl[wa] = wl[wb] = 1;
            }
        for (u32 i = 0; i < nv; i++) lock[i] = wl[weld[i]];
    }

    // index list -> simplified index list within `err` units (*out_err: what was used). Only the list's own vertices take
    // part (meshopt scales by the extent of what it is given).
    auto simplify = [&](const std::vector<u32> &idx, f32 err, bool locked, f32 *out_err) {
        std::vector<u32> map(nv, ~0u), used, in(idx.size()), out(idx.size());
        for (size_t i = 0; i < idx.size(); i++) {
            if (map[idx[i]] == ~0u) { map[idx[i]] = (u32)used.size(); used.push_back(idx[i]); }
            in[i] = map[idx[i]];
        }
        std::vector<f32> pos(used.size() * 3), at(used.size() * kAttr);
        std::vector<u8> lk(used.size());
        f32 lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
        for (size_t i = 0; i < used.size(); i++) {
            std::memcpy(&pos[i * 3], vs[used[i]].p, 12);
            std::memcpy(&at[i * kAttr], &att[(size_t)used[i] * kAttr], sizeof(f32) * kAttr);
            lk[i] = locked ? lock[used[i]] : 0;
            for (int k = 0; k < 3; k++) { lo[k] = std::min(lo[k], pos[i * 3 + k]); hi[k] = std::max(hi[k], pos[i * 3 + k]); }
        }
        const f32 x = std::max(hi[0] - lo[0], std::max(hi[1] - lo[1], hi[2] - lo[2]));
        *out_err = 0;
        if (!(x > 0)) return idx;
        // meshopt scales positions by 1 / extent but attributes only by their weights: all in units of the mesh
        const std::vector<f32> weights(kAttr, 1.f / x);
        const size_t n = meshopt_simplifyWithAttributes(out.data(), in.data(), in.size(), pos.data(), used.size(), 12, at.data(),
                                                        kAttr * sizeof(f32), weights.data(), kAttr, lk.data(), 0, err / x, 0, out_err);
        *out_err *= x;
        out.resize(n);
        for (u32 &v : out) v = used[v];
        return out;
    };
    auto area_of = [&](const std::vector<u32> &idx) {
        double a = 0;
        for (size_t i = 0; i + 2 < idx.size(); i += 3) a += tri_area(vs[idx[i]].p, vs[idx[i + 1]].p, vs[idx[i + 2]].p);
        return a;
    };
    // hair cards: connected pieces by identical vertices, so the two sides of a card (opposite normals) are apart; welded by
    // position they would be non-manifold and could not be simplified
    std::vector<std::vector<std::vector<u32>>> cards(subs.size());
    for (u32 s = 0; s < subs.size(); s++) {
        const std::vector<u32> &hi = hair_idx[s];
        if (hi.empty()) continue;
        std::vector<u32> root(subs[s].vcount);
        for (u32 i = 0; i < root.size(); i++) root[i] = i;
        auto find = [&](u32 x) { while (root[x] != x) x = root[x] = root[root[x]]; return x; };
        for (size_t i = 0; i + 2 < hi.size(); i += 3)
            for (int k = 1; k < 3; k++) root[find(hi[i + k] - subs[s].vfirst)] = find(hi[i] - subs[s].vfirst);
        std::map<u32, size_t> card;
        for (size_t i = 0; i + 2 < hi.size(); i += 3) {
            const u32 r = find(hi[i] - subs[s].vfirst);
            auto it = card.emplace(r, cards[s].size());
            if (it.second) cards[s].emplace_back();
            for (int k = 0; k < 3; k++) cards[s][it.first->second].push_back(hi[i + k]);
        }
    }

    struct Level { std::vector<std::vector<u16>> idx; std::vector<u8> base; f32 err; u32 tris; };
    std::vector<Level> levels;
    u32 prev_drawn = 0;
    for (const Sub &S : subs) prev_drawn += S.keep ? 0u : S.icount / 3;
    R.tris = prev_drawn;  // translucent pieces do not count
    // one level within `err` units; false = nothing to gain from it against `over` triangles, or something is wrong (note)
    auto make = [&](f32 err, u32 over, f32 most, Level &lv, u32 &hair) {
        f32 e = 0;
        const std::vector<u32> out = simplify(all, err, true, &e);
        std::vector<std::vector<u32>> per(subs.size());
        bool bad = false;
        for (size_t i = 0; i + 2 < out.size(); i += 3) {
            const u32 o = owner[out[i]];
            if (owner[out[i + 1]] != o || owner[out[i + 2]] != o) { bad = true; break; }
            for (int k = 0; k < 3; k++) per[o].push_back(out[i + k] - subs[o].vfirst);
        }
        if (bad) { R.note = "a triangle across submeshes"; return false; }
        for (u32 s = 0; s < subs.size(); s++) {
            if (cards[s].empty()) continue;
            const double want = kHairArea * area_of(hair_idx[s]);
            for (f32 he = err; he > 0.05f; he *= 0.7f) { // the largest error that does not thin the hair out
                std::vector<u32> o;
                f32 e1 = 0;
                for (const std::vector<u32> &c : cards[s]) {
                    f32 ec = 0;
                    const std::vector<u32> r = simplify(c, he, false, &ec);
                    e1 = std::max(e1, ec);
                    o.insert(o.end(), r.begin(), r.end());
                }
                if (area_of(o) < want) continue;
                e = std::max(e, e1);
                for (u32 x : o) per[s].push_back(x - subs[s].vfirst);
                break;
            }
        }
        lv.idx.assign(subs.size(), {});
        lv.base.assign(subs.size(), 0);
        lv.err = std::max(e, 0.5f * err) * (head ? kHeadError : 1.f);
        for (u32 s = 0; s < subs.size(); s++) {
            const Sub &S = subs[s];
            if (S.mouth) continue;
            if (S.keep || per[s].size() >= S.icount || (per[s].empty() && (S.hair || err <= opt.err[0]))) { lv.base[s] = 1; continue; }
            std::vector<u32> o(per[s].size());
            if (!o.empty()) meshopt_optimizeVertexCache(o.data(), per[s].data(), per[s].size(), S.vcount);
            lv.idx[s].assign(o.begin(), o.end());
        }
        u32 drawn = 0;
        for (u32 s = 0; s < subs.size(); s++) drawn += subs[s].keep ? 0u : (lv.base[s] ? subs[s].icount : (u32)lv.idx[s].size()) / 3;
        if ((f32)drawn > most * (f32)over) return false;  // not worth a level
        lv.tris = drawn;
        hair = 0;
        for (u32 s = 0; s < subs.size(); s++)
            if (subs[s].hair && !subs[s].keep) hair += (lv.base[s] ? subs[s].icount : (u32)lv.idx[s].size()) / 3;
        return true;
    };
    for (u32 L = 0; L < 2; L++) {
        Level lv;
        if (!make(opt.err[L], prev_drawn, 0.85f, lv, L ? R.hair2 : R.hair1)) break;
        if (!levels.empty()) lv.err = std::max(lv.err, levels.back().err);
        levels.push_back(lv);
        prev_drawn = lv.tris;
    }
    // A dense piece that has room for it gets one for close up as well: bound hands have as many triangles as four suits of
    // clothes, and the three prisoners across from the player on the cart wear them.
    if (levels.size() == 1 && !head && R.tris >= kDenseTris) {
        Level lv;
        u32 hair;
        if (make(kFineError, R.tris, 0.7f, lv, hair) && lv.err < levels[0].err && lv.tris > levels[0].tris) levels.insert(levels.begin(), lv);
    }
    if (levels.empty()) { if (R.note.empty()) R.note = "nothing to remove"; return R; }

    // one draw for pieces with the same material whose palettes agree: leader = first in vertex order, longest palette
    std::vector<int> into(subs.size(), -1);
    for (u32 a = 0; a < subs.size(); a++) {
        if (into[a] >= 0 || subs[a].keep || subs[a].mouth) continue;
        for (u32 b = 0; b < subs.size(); b++) {
            const Sub &A = subs[a], &B = subs[b];
            if (b == a || into[b] >= 0 || B.keep || B.mouth || A.mt != B.mt || B.vfirst < A.vfirst || B.bones.size() > A.bones.size()) continue;
            if (B.vfirst + B.vcount - A.vfirst > 65536u || !std::equal(B.bones.begin(), B.bones.end(), A.bones.begin())) continue;
            bool leads = false;  // b must not be a leader itself
            for (int x : into) leads = leads || x == (int)b;
            if (!leads) into[b] = (int)a;
        }
    }
    OskActorLodHeader H{};
    OskMeshLodTable T{};
    std::vector<OskMeshLodRange> ranges;
    std::vector<u16> ids;
    for (u32 L = 0; L < levels.size(); L++) {
        Level &lv = levels[L];
        std::vector<OskMeshLodRange> row(subs.size(), OskMeshLodRange{0, 0});
        u32 draws = 0;
        for (u32 s = 0; s < subs.size(); s++) {
            const Sub &S = subs[s];
            if (S.mouth || into[s] >= 0) continue;
            std::vector<u16> me = lv.idx[s];
            bool merged = false;
            for (u32 b = 0; b < subs.size(); b++) {
                if (into[b] != (int)s) continue;
                if (!merged && lv.base[s])
                    for (u32 i = 0; i < S.icount; i++) me.push_back(ib[S.ifirst + i]);
                merged = true;
                const u32 d = subs[b].vfirst - S.vfirst;
                if (lv.base[b])
                    for (u32 i = 0; i < subs[b].icount; i++) me.push_back((u16)(ib[subs[b].ifirst + i] + d));
                else
                    for (u16 x : lv.idx[b]) me.push_back((u16)(x + d));
            }
            draws++;
            if (lv.base[s] && !merged) {
                row[s] = OskMeshLodRange{S.ifirst | OSK_ACTORLOD_BASE, S.icount};
                continue;
            }
            // the same list as the level before: share it
            if (L && ranges[(L - 1) * subs.size() + s].index_count == me.size() && !me.empty()) {
                const OskMeshLodRange &p = ranges[(L - 1) * subs.size() + s];
                if (!(p.index_first & OSK_ACTORLOD_BASE) && !std::memcmp(&ids[p.index_first], me.data(), me.size() * 2)) { row[s] = p; continue; }
            }
            row[s] = OskMeshLodRange{(u32)ids.size(), (u32)me.size()};
            ids.insert(ids.end(), me.begin(), me.end());
        }
        ranges.insert(ranges.end(), row.begin(), row.end());
        T.error[L] = lv.err;
        R.level_tris[L] = lv.tris;
        R.draws[L + 1] = draws;
        R.error[L] = lv.err;
    }
    R.levels = (u32)levels.size();
    T.magic = OSK_MESH_LOD_MAGIC;
    T.level_count = (u16)levels.size();
    T.submesh_count = h->submesh_count;
    H.magic = OSK_ACTORLOD_MAGIC;
    H.version = OSK_ACTORLOD_VERSION;
    H.header_size = sizeof H;
    H.mesh_key = key;
    H.src_hash = osk_actorlod_fingerprint(P.data(), (u32)P.size());
    H.src_size = (u32)P.size();
    H.index_count = (u32)ids.size();
    H.index_offset = OSK_ALIGN_UP((u32)(sizeof H + sizeof T + ranges.size() * sizeof ranges[0]), 16u);
    R.blob.assign(H.index_offset + ids.size() * 2, 0);
    std::memcpy(R.blob.data(), &H, sizeof H);
    std::memcpy(R.blob.data() + sizeof H, &T, sizeof T);
    std::memcpy(R.blob.data() + sizeof H + sizeof T, ranges.data(), ranges.size() * sizeof ranges[0]);
    std::memcpy(R.blob.data() + H.index_offset, ids.data(), ids.size() * 2);

    // self check: attach it like the runtime, then every index of every level must be a vertex of the draw's pieces
    u32 off;
    std::vector<u8> M(osk_actorlod_alloc_size((u32)P.size(), (u32)R.blob.size(), &off));
    std::memcpy(M.data(), P.data(), P.size());
    std::memcpy(M.data() + off, R.blob.data(), R.blob.size());
    const char *why = osk_actorlod_attach(M.data(), (u32)P.size(), off, (u32)R.blob.size(), key);
    if (why) { R.note = std::string("self check: ") + why; R.blob.clear(); return R; }
    const OskMeshHeader *mh = (const OskMeshHeader *)M.data();
    const OskMeshLodRange *rg = (const OskMeshLodRange *)(M.data() + mh->reserved[1] + sizeof(OskMeshLodTable));
    for (u32 i = 0; i < ranges.size(); i++) {
        const u32 s = i % h->submesh_count;
        u32 lim = subs[s].vcount;
        for (u32 b = 0; b < subs.size(); b++)
            if (into[b] == (int)s) lim = std::max(lim, subs[b].vfirst + subs[b].vcount - subs[s].vfirst);
        for (u32 k = 0; k < rg[i].index_count; k++) {
            u16 x;
            std::memcpy(&x, M.data() + mh->index_offset + (size_t)(rg[i].index_first + k) * 2, 2);
            if (x >= lim) { R.note = "self check: index out of range"; R.blob.clear(); return R; }
        }
    }
    return R;
}

}  // namespace

int main(int argc, char **argv) {
    std::string out, report;
    std::vector<std::string> paks;
    u32 threads = 4;
    u64 only = 0;
    Opt opt;
    for (int i = 1; i < argc; i++) {
        const std::string a = argv[i];
        if (a == "--out" && i + 1 < argc) out = argv[++i];
        else if (a == "--report" && i + 1 < argc) report = argv[++i];
        else if (a == "--threads" && i + 1 < argc) threads = (u32)std::max(1, std::atoi(argv[++i]));
        else if (a == "--min-tris" && i + 1 < argc) opt.min_tris = (u32)std::atoi(argv[++i]);
        else if (a == "--only" && i + 1 < argc) only = std::strtoull(argv[++i], nullptr, 16);
        else if (a == "--error" && i + 1 < argc && std::sscanf(argv[i + 1], "%f,%f", &opt.err[0], &opt.err[1]) == 2) i++;
        else if (a[0] != '-') paks.push_back(a);
        else { paks.clear(); break; }
    }
    if (paks.empty() || out.empty()) {
        std::fprintf(stderr, "usage: osk-actorlod --out actorlod.osk [--report FILE.csv] [--threads N] [--error L1,L2] [--min-tris N]\n"
                             "                    [--only HEXKEY] pak.osk ... (in mount order)\n");
        return 2;
    }
    std::map<u64, size_t> win;  // mesh key -> pak (last one wins)
    std::vector<std::unique_ptr<PakReader>> rd;
    for (const std::string &p : paks) {
        rd.emplace_back(new PakReader);
        std::string err;
        if (!rd.back()->open(p, &err)) { std::fprintf(stderr, "error: %s: %s\n", p.c_str(), err.c_str()); return 1; }
        for (const OskPakEntry &e : rd.back()->entries())
            if (e.type == OSK_ASSET_MESH && (!only || e.key == only)) win[e.key] = rd.size() - 1;
    }
    std::vector<std::pair<u64, size_t>> work(win.begin(), win.end());
    std::vector<Result> res(work.size());
    std::vector<std::vector<u8>> src(work.size());
    std::atomic<size_t> next{0};
    for (size_t i = 0; i < work.size(); i++) rd[work[i].second]->read(work[i].first, src[i]);
    std::vector<std::thread> pool;
    for (u32 t = 0; t < threads; t++)
        pool.emplace_back([&] {
            for (size_t i; (i = next++) < work.size();) {
                res[i] = build(work[i].first, src[i], opt);
                std::vector<u8>().swap(src[i]);
            }
        });
    for (std::thread &t : pool) t.join();

    osk::PakWriter w;
    if (!w.open(out)) { std::fprintf(stderr, "error: cannot write %s\n", out.c_str()); return 1; }
    FILE *rf = report.empty() ? nullptr : std::fopen(report.c_str(), "w");
    if (rf) std::fprintf(rf, "key,pak,size,submeshes,tris,levels,tris1,tris2,err1,err2,draws1,draws2,hair0,hair1,hair2,blob,note\n");
    u64 tris = 0, t1 = 0, t2 = 0, bytes = 0, n = 0, skinned = 0, src_bytes = 0, selfcheck = 0;
    for (size_t i = 0; i < res.size(); i++) {
        const Result &r = res[i];
        if (r.note == "not a skinned mesh") continue;
        skinned++;
        src_bytes += r.size;
        tris += r.tris;
        t1 += r.levels > 0 ? r.level_tris[0] : r.tris;
        t2 += r.levels > 1 ? r.level_tris[1] : r.levels ? r.level_tris[0] : r.tris;
        selfcheck += r.note.rfind("self check", 0) == 0;
        if (rf)
            std::fprintf(rf, "%016llx,%zu,%u,%u,%u,%u,%u,%u,%.3f,%.3f,%u,%u,%u,%u,%u,%zu,%s\n", (unsigned long long)r.key, work[i].second, r.size,
                         r.submeshes, r.tris, r.levels, r.level_tris[0], r.level_tris[1], (double)r.error[0], (double)r.error[1],
                         r.draws[1], r.draws[2], r.hair_tris, r.hair1, r.hair2, r.blob.size(), r.note.c_str());
        if (r.blob.empty()) continue;
        char nm[40];
        std::snprintf(nm, sizeof nm, "actorlod/%016llx", (unsigned long long)r.key);
        if (!w.add(osk_actorlod_key(r.key), OSK_ASSET_ACTORLOD, r.blob.data(), r.blob.size(), nm)) { std::fprintf(stderr, "error: write\n"); return 1; }
        bytes += r.blob.size();
        n++;
    }
    if (rf) std::fclose(rf);
    if (!w.finish()) { std::fprintf(stderr, "error: cannot finish %s\n", out.c_str()); return 1; }
    std::printf("HOST osk-actorlod: %llu skinned meshes (%.1f MB), %llu with levels, %.2f MB of levels (%.1f %%); triangles %llu -> "
                "%llu (level 1, %.1f %%) -> %llu (level 2, %.1f %%); self-check failures %llu\n",
                (unsigned long long)skinned, src_bytes / 1e6, (unsigned long long)n, bytes / 1e6, 100.0 * bytes / std::max<u64>(1, src_bytes),
                (unsigned long long)tris, (unsigned long long)t1, 100.0 * t1 / std::max<u64>(1, tris), (unsigned long long)t2,
                100.0 * t2 / std::max<u64>(1, tris), (unsigned long long)selfcheck);
    return selfcheck ? 1 : 0;
}
