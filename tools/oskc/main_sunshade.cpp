// osk-sunshade: which placed objects the sun does not reach (osk/sunshade.h), from converted world + mesh paks.
//
//   osk-sunshade --world world_tamriel.osk [--world worlds.osk ...] --meshes meshes.osk [--meshes overlay.osk ...]
//                --out sunshade.osk [--land DIR] [--jobs N] [--ref FORM ...]
//
// Mesh paks: the later ones win, as at run time. Exterior cells only. What stands in the way: opaque, still geometry of
// references that are there (not disabled, no door that may open). Those with an enable parent (Helgen before and after
// the dragon) are there either as the game starts or with every parent switched over: a thing is judged with what stands
// when it does itself, and one that is always there by the brighter of the two. --ref prints one's numbers.
//
// --land: copies of the world paks in DIR whose land has the share of the day's sun each vertex gets in its colour's
// alpha (osk/mesh.h OSK_VF_TERRAIN); nothing else changes.
#include "pak_read.h"
#include "sun_bake.h"

#include <common/pak_writer.h>
#include <osk/hash.h>
#include <osk/mesh.h>
#include <osk/pak.h>
#include <osk/sunshade.h>
#include <osk/world.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <memory>
#include <string>
#include <thread>
#include <unordered_map>

using namespace osk;

namespace {

/* What lies closer over a surface than this is lying on it (a road's stones on its own dirt, one chunk of road on the
 * next): what is under it is not seen, and what is seen of the surface is in the sun. */
const f32 NEAR_BY = 64.f;
/* A thing no larger than this is in the sun or out of it as a whole at any one hour (OSK_SUNSHADE_BY_HOUR). */
const f32 SMALL = 220.f;

struct Mesh {
    sunb::Bvh blocks;                 // what keeps the sun off others
    std::vector<sunb::Tri3> lit;      // sample triangles (not the ones already out of the sun)
    std::vector<f32> cum;             // running area of lit[]
    struct Sub { u32 sub, first, n; };
    std::vector<Sub> subs;            // lit[] by submesh
    u32 nv = 0;                       // --verts: the model's vertices, and those of lit[] (3 per triangle)
    std::vector<sunb::Tri3> vtri;     // every triangle that is drawn lit, and its vertices
    std::vector<u32> vtri_v;
    std::vector<u32> same;            // vertex -> the first one at its place that faces its way
};

bool opaque(u32 f, const OskMaterial &m, const OskSubmesh &s) {
    if (f & (OSK_MAT_ALPHA_TEST | OSK_MAT_ALPHA_BLEND | OSK_MAT_NO_ZWRITE | OSK_MAT_DECAL | OSK_MAT_EFFECT | OSK_MAT_SKY |
             OSK_MAT_WATER | OSK_MAT_REFRACTION | OSK_MAT_TREE_ANIM))
        return false;
    return m.shader_class != OSK_SHADER_FOLIAGE && !(s.flags & (OSK_SUBMESH_ANIMATED | OSK_SUBMESH_BILLBOARD));
}

bool g_verts = false; // --verts
float g_spread = 0.25f; // --spread: how unevenly a thing must be lit to be worth it

std::unique_ptr<Mesh> load_mesh(const std::vector<u8> &b) {
    const u8 *p = b.data();
    const OskMeshHeader *h = (const OskMeshHeader *)p;
    if (b.size() < sizeof *h || h->magic != OSK_MESH_MAGIC || h->vertex_format == OSK_VF_SKINNED || h->vertex_format == OSK_VF_TERRAIN) return nullptr;
    if ((u64)h->submesh_offset + (u64)h->submesh_count * sizeof(OskSubmesh) > b.size() ||
        (u64)h->material_offset + (u64)h->material_count * sizeof(OskMaterial) > b.size() ||
        (u64)h->vertex_offset + (u64)h->vertex_count * h->vertex_stride > b.size() || (u64)h->index_offset + (u64)h->index_count * 2 > b.size())
        return nullptr;
    const OskSubmesh *subs = (const OskSubmesh *)(p + h->submesh_offset);
    const OskMaterial *mats = (const OskMaterial *)(p + h->material_offset);
    const u16 *ix = (const u16 *)(p + h->index_offset);
    auto m = std::make_unique<Mesh>();
    std::vector<sunb::Tri3> occ;
    f32 area = 0;
    for (u32 s = 0; s < h->submesh_count; s++) {
        const OskSubmesh &sm = subs[s];
        if (sm.material >= h->material_count || (u64)sm.index_first + sm.index_count > h->index_count) continue;
        const OskMaterial &mt = mats[sm.material];
        const bool blk = opaque(mt.flags, mt, sm);
        const bool smp = !(mt.flags & (OSK_MAT_EFFECT | OSK_MAT_SKY | OSK_MAT_WATER | OSK_MAT_REFRACTION)) && !(sm.flags & OSK_SUBMESH_NO_SUN);
        const u32 first = (u32)m->lit.size();
        for (u32 t = 0; t + 2 < sm.index_count; t += 3) {
            sunb::Tri3 tr;
            bool ok = true;
            u32 vi[3] = {0, 0, 0};
            for (int k = 0; k < 3; k++) {
                const u32 v = sm.vertex_first + ix[sm.index_first + t + k];
                if (v >= h->vertex_count) { ok = false; break; }
                vi[k] = v;
                const s16 *q = (const s16 *)(p + h->vertex_offset + (size_t)v * h->vertex_stride);
                for (int c = 0; c < 3; c++) tr.p[k].v[c] = q[c] * h->pos_scale[c] + h->pos_bias[c];
            }
            f32 n[3], a;
            if (!ok || (a = sunb::face(tr, n)) <= 0.f) continue;
            if (blk) occ.push_back(tr);
            if (smp || (g_verts && !(mt.flags & (OSK_MAT_EFFECT | OSK_MAT_SKY | OSK_MAT_WATER | OSK_MAT_REFRACTION)))) m->vtri.push_back(tr), m->vtri_v.insert(m->vtri_v.end(), vi, vi + 3);
            if (smp) m->lit.push_back(tr), m->cum.push_back(area += a);
        }
        if (m->lit.size() > first) m->subs.push_back({s, first, (u32)m->lit.size() - first});
    }
    m->blocks.build(std::move(occ));
    if (g_verts) {
        m->nv = h->vertex_count;
        m->same.resize(m->nv);
        std::map<std::tuple<s16, s16, s16>, std::vector<u32>> at;
        for (u32 v = 0; v < m->nv; v++) {
            const u8 *q = p + h->vertex_offset + (size_t)v * h->vertex_stride;
            const s16 *c = (const s16 *)q;
            const s8 *n = (const s8 *)(q + 8);
            m->same[v] = v;
            auto &l = at[{c[0], c[1], c[2]}];
            for (u32 o : l) {
                const s8 *on = (const s8 *)(p + h->vertex_offset + (size_t)o * h->vertex_stride + 8);
                if (n[0] * on[0] + n[1] * on[1] + n[2] * on[2] > 11000) { m->same[v] = o; break; } /* within 47 degrees */
            }
            if (m->same[v] == v) l.push_back(v);
        }
    }
    return m;
}

struct Inst { const Mesh *m; f32 w[12], inv[12], lo[3], hi[3]; u8 when; /* bit 0 as the game starts, bit 1 switched over */ };

struct Cell {
    std::vector<u8> payload;
    const OskCellHeader *h;
    u64 world;
    std::vector<Inst> in; // what blocks
    std::vector<u8> when; // per reference, as Inst.when
    std::vector<u8> land; // --land: the terrain payload, at land_at of pak land_pak
    u64 land_at = 0;
    size_t land_pak = 0;
    bool land_shaded = false;
};

bool inverse34(const f32 *m, f32 *o) {
    const f32 a = m[0], b = m[1], c = m[2], d = m[4], e = m[5], f = m[6], g = m[8], h = m[9], i = m[10];
    const f32 A = e * i - f * h, B = -(d * i - f * g), C = d * h - e * g, det = a * A + b * B + c * C;
    if (std::fabs(det) < 1e-12f) return false;
    const f32 id = 1.f / det;
    const f32 r[9] = {A * id, -(b * i - c * h) * id, (b * f - c * e) * id, B * id, (a * i - c * g) * id, -(a * f - c * d) * id,
                      C * id, -(a * h - b * g) * id, (a * e - b * d) * id};
    for (int k = 0; k < 3; k++) {
        o[k * 4] = r[k * 3], o[k * 4 + 1] = r[k * 3 + 1], o[k * 4 + 2] = r[k * 3 + 2];
        o[k * 4 + 3] = -(r[k * 3] * m[3] + r[k * 3 + 1] * m[7] + r[k * 3 + 2] * m[11]);
    }
    return true;
}
void point(const f32 *m, const f32 *p, f32 w, f32 *o) {
    for (int r = 0; r < 3; r++) o[r] = m[r * 4] * p[0] + m[r * 4 + 1] * p[1] + m[r * 4 + 2] * p[2] + w * m[r * 4 + 3];
}

/* What keeps the sun off a point: does anything that is there (`when`) stand between it and the light? */
bool shaded(const std::vector<const Inst *> &over, const f32 *o, const f32 *dir, u8 when, f32 near_by = NEAR_BY) {
    for (const Inst *in : over) {
        if (!(in->when & when)) continue;
        f32 lo = 0.f, hi = 8192.f; /* the box first */
        for (int k = 0; k < 3 && lo <= hi; k++) {
            const f32 iv = 1.f / (std::fabs(dir[k]) > 1e-6f ? dir[k] : 1e-6f);
            f32 p0 = (in->lo[k] - o[k]) * iv, p1 = (in->hi[k] - o[k]) * iv;
            if (p0 > p1) std::swap(p0, p1);
            lo = std::max(lo, p0), hi = std::min(hi, p1);
        }
        if (lo > hi) continue;
        f32 oo[3], od[3];
        point(in->inv, o, 1.f, oo);
        point(in->inv, dir, 0.f, od);
        if (in->m->blocks.hit(oo, od, 8192.f, near_by)) return true;
    }
    return false;
}

/* osk/sunshade.h OSK_SUNVERTS: what each vertex of a placed model gets of the sun at OSK_SUNVERT_KNOTS places of the light
 * along its way, so that what is interpolated between them comes nearest to rays from all over the triangles. `over` =
 * what may stand in the way. False = the sun reaches all of it, or there is nothing to tell. *mean = the share of all. */
const f32 NEAR_OBJ = 20.f;
bool vert_shade(const Mesh &m, const OskCellRef &ref, const std::vector<const Inst *> &over, u8 there, std::vector<u8> &out, f32 *mean, f32 *spread) {
    const u32 K = OSK_SUNVERT_KNOTS;
    static const f32 kx[OSK_SUNVERT_KNOTS] = OSK_SUNVERT_X;
    const u32 nt = (u32)m.vtri.size();
    const f32 *W = ref.world;
    const f32 det = W[0] * (W[5] * W[10] - W[6] * W[9]) - W[1] * (W[4] * W[10] - W[6] * W[8]) + W[2] * (W[4] * W[9] - W[5] * W[8]);
    struct Sample { u32 v[3]; f32 b[3], vis[OSK_SUNVERT_KNOTS], k[OSK_SUNVERT_KNOTS], w; };
    std::vector<Sample> sm;
    u32 rng = 0x9E3779B9u ^ ref.form_id;
    auto rnd = [&]() { rng ^= rng << 13, rng ^= rng >> 17, rng ^= rng << 5; return (f32)(rng >> 8) * (1.f / 16777216.f); };
    for (u32 t = 0; t < nt; t++) {
        sunb::Tri3 wt;
        for (int k = 0; k < 3; k++) point(W, m.vtri[t].p[k].v, 1.f, wt.p[k].v);
        f32 n[3];
        const f32 area = sunb::face(wt, n);
        if (area <= 0.f) continue;
        if (det < 0.f) for (f32 &k : n) k = -k;
        if (n[2] < -0.75f) continue; /* never towards the light */
        const u32 ns = std::max(3u, std::min(24u, (u32)(area / (40.f * 40.f))));
        for (u32 i = 0; i < ns; i++) {
            Sample s{};
            f32 a = ((f32)i + rnd()) / (f32)ns, b = rnd();
            const f32 r = std::sqrt(a);
            s.b[0] = 1.f - r, s.b[1] = r * (1.f - b), s.b[2] = r * b, s.w = area / (f32)ns;
            f32 o[3];
            for (int k = 0; k < 3; k++) o[k] = s.b[0] * wt.p[0].v[k] + s.b[1] * wt.p[1].v[k] + s.b[2] * wt.p[2].v[k] + n[k] * 4.f;
            for (int k = 0; k < 3; k++) s.v[k] = m.same[m.vtri_v[t * 3 + (u32)k]];
            bool any = false;
            for (u32 d = 0; d < K; d++) {
                f32 dir[3] = {kx[d] + (rnd() - 0.5f) * 66.f, 20.f, 150.f};
                const f32 l = std::sqrt(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
                for (f32 &c : dir) c /= l;
                const f32 nl = sunb::Bvh::dot(n, dir);
                if (nl < 0.05f) continue;
                s.k[d] = nl, any = true;
                bool lit = false;
                for (int st = 0; st < 2 && !lit; st++)
                    if (there & (1 << st)) lit = !shaded(over, o, dir, (u8)(1u << st), NEAR_OBJ);
                s.vis[d] = lit ? 1.f : 0.f;
            }
            if (any) sm.push_back(s);
        }
    }
    if (sm.empty()) return false;
    std::vector<f32> x(m.nv * K, 0.f), wsum(m.nv * K, 0.f), g(m.nv * K);
    double tot = 0, lit = 0;
    for (const Sample &s : sm)
        for (u32 d = 0; d < K; d++) {
            const f32 w = s.w * s.k[d];
            if (w <= 0.f) continue;
            tot += w, lit += w * s.vis[d];
            for (int k = 0; k < 3; k++) x[s.v[k] * K + d] += w * s.b[k] * s.vis[d], wsum[s.v[k] * K + d] += w * s.b[k];
        }
    if (tot <= 0.) return false;
    *mean = (f32)(lit / tot);
    if (*mean > 0.985f) return false;
    for (size_t i = 0; i < x.size(); i++) x[i] = wsum[i] > 0.f ? x[i] / wsum[i] : -1.f;
    for (u32 v = 0; v < m.nv; v++) { /* never towards the light at that hour: as at the nearest one it is */
        for (u32 d = 0; d < K; d++)
            if (x[v * K + d] < 0.f) {
                f32 best = -1.f;
                for (u32 e = 1; e < K && best < 0.f; e++) {
                    if (d >= e && wsum[v * K + d - e] > 0.f) best = x[v * K + d - e];
                    else if (d + e < K && wsum[v * K + d + e] > 0.f) best = x[v * K + d + e];
                }
                x[v * K + d] = best < 0.f ? *mean : best;
            }
    }
    for (int it = 0; it < 6; it++) { /* towards the least error (each vertex by its own share) */
        std::vector<f32> num(m.nv * K, 0.f), den(m.nv * K, 0.f);
        for (const Sample &s : sm)
            for (u32 d = 0; d < K; d++) {
                const f32 w = s.w * s.k[d];
                if (w <= 0.f) continue;
                const f32 r = s.vis[d] - (s.b[0] * x[s.v[0] * K + d] + s.b[1] * x[s.v[1] * K + d] + s.b[2] * x[s.v[2] * K + d]);
                for (int k = 0; k < 3; k++) num[s.v[k] * K + d] += w * s.b[k] * r, den[s.v[k] * K + d] += w * s.b[k];
            }
        for (size_t i = 0; i < x.size(); i++)
            if (den[i] > 0.f) x[i] = std::max(0.f, std::min(1.f, x[i] + 0.7f * num[i] / den[i]));
    }
    (void)g;
    double sp = 0;
    for (const Sample &s : sm)
        for (u32 d = 0; d < K; d++) {
            const f32 w = s.w * s.k[d];
            const f32 e = s.b[0] * x[s.v[0] * K + d] + s.b[1] * x[s.v[1] * K + d] + s.b[2] * x[s.v[2] * K + d] - *mean;
            sp += w * e * e;
        }
    *spread = (f32)std::sqrt(sp / tot);
    out.resize(m.nv * 4u);
    for (u32 v = 0; v < m.nv; v++)
        for (u32 d = 0; d < K; d++) out[v * 4u + d] = (u8)std::lround(x[m.same[v] * K + d] * 255.f);
    return true;
}

/* The share of the day's sun each vertex of a cell's land gets, into its colour's alpha. False = all of it everywhere. */
bool land_shade(Cell &c, const std::vector<const Inst *> &near, const f32 dirs[7][3]) {
    OskTerrainHeader *h = (OskTerrainHeader *)c.land.data();
    if (c.land.size() < sizeof *h || h->magic != OSK_TERRAIN_MAGIC || h->vertex_format != OSK_VF_TERRAIN) return false;
    u32 dark = 0;
    std::vector<const Inst *> over, at;
    for (int q = 0; q < 4; q++) {
        if ((u64)h->quad[q].vertex_offset + 289 * 16 > c.land.size()) return false;
        u8 *v = c.land.data() + h->quad[q].vertex_offset;
        f32 lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
        f32 pos[289][3];
        for (int i = 0; i < 289; i++) v[i * 16 + 15] = 255;
        for (int i = 0; i < 289; i++)
            for (int k = 0; k < 3; k++) {
                pos[i][k] = (f32)((const s16 *)(v + i * 16))[k] * h->pos_scale[k] + h->pos_bias[k];
                lo[k] = std::min(lo[k], pos[i][k]), hi[k] = std::max(hi[k], pos[i][k]);
            }
        over.clear();
        for (const Inst *n : near) {
            if (n->hi[2] < lo[2]) continue;
            const f32 rx = std::max(0.f, n->hi[2] - lo[2]) * 1.34f, ry = std::max(0.f, n->hi[2] - lo[2]) * 0.14f;
            if (n->lo[0] > hi[0] + rx || n->hi[0] < lo[0] - rx || n->lo[1] > hi[1] + ry || n->hi[1] < lo[1]) continue;
            over.push_back(n);
        }
        if (over.empty()) continue;
        for (int i = 0; i < 289; i++) {
            const s8 *ns = (const s8 *)(v + i * 16 + 8);
            f32 n[3] = {ns[0] / 127.f, ns[1] / 127.f, ns[2] / 127.f}, o[3];
            for (int k = 0; k < 3; k++) o[k] = pos[i][k] + n[k] * 8.f;
            at.clear();
            for (const Inst *in : over) {
                if (in->hi[2] < o[2] || in->lo[1] > o[1] + (in->hi[2] - o[2]) * 0.14f || in->hi[1] < o[1]) continue;
                const f32 r = (in->hi[2] - o[2]) * 1.34f;
                if (in->lo[0] > o[0] + r || in->hi[0] < o[0] - r) continue;
                at.push_back(in);
            }
            if (at.empty()) continue;
            f32 all = 0.f, got[2] = {0.f, 0.f};
            for (int d = 0; d < 7; d++) {
                const f32 k = sunb::Bvh::dot(n, dirs[d]);
                if (k < 0.02f) continue;
                all += k;
                for (int s = 0; s < 2; s++)
                    if (!shaded(at, o, dirs[d], (u8)(1u << s))) got[s] += k;
            }
            if (all <= 0.f) continue;
            const f32 vis = std::max(got[0], got[1]) / all;
            const u8 a = (u8)std::lround(vis * 255.f);
            v[i * 16 + 15] = a;
            dark += a < 255;
        }
    }
    return dark != 0;
}

} // namespace

int main(int argc, char **argv) {
    std::vector<std::string> worlds, mesh_paths;
    std::string out, land_out, verts_out;
    std::vector<u32> tell;
    u32 jobs = std::max(1u, std::thread::hardware_concurrency());
    for (int i = 1; i + 1 < argc; i += 2) {
        const std::string a = argv[i], v = argv[i + 1];
        if (a == "--world") worlds.push_back(v);
        else if (a == "--meshes") mesh_paths.push_back(v);
        else if (a == "--out") out = v;
        else if (a == "--land") land_out = v;
        else if (a == "--verts") verts_out = v, g_verts = true;
        else if (a == "--spread") g_spread = (float)std::atof(v.c_str());
        else if (a == "--jobs") jobs = (u32)std::max(1, std::atoi(v.c_str()));
        else if (a == "--ref") tell.push_back((u32)std::strtoul(v.c_str(), nullptr, 16));
        else { std::fprintf(stderr, "unknown arg %s\n", a.c_str()); return 2; }
    }
    if (worlds.empty() || mesh_paths.empty() || out.empty()) { std::fprintf(stderr, "usage: osk-sunshade --world PAK... --meshes PAK... --out PAK\n"); return 2; }
    std::string err;
    std::vector<oska::PakReader> mp(mesh_paths.size());
    for (size_t i = 0; i < mp.size(); i++)
        if (!mp[i].open(mesh_paths[i], &err)) { std::fprintf(stderr, "error: %s\n", err.c_str()); return 1; }
    std::unordered_map<u64, std::unique_ptr<Mesh>> meshes;
    auto mesh = [&](u64 key) -> const Mesh * {
        auto it = meshes.find(key);
        if (it == meshes.end()) {
            std::vector<u8> b;
            std::unique_ptr<Mesh> m;
            for (size_t i = mp.size(); i-- > 0;)
                if (mp[i].find(key)) { if (mp[i].read(key, b)) m = load_mesh(b); break; }
            it = meshes.emplace(key, std::move(m)).first;
        }
        return it->second.get();
    };
    std::vector<Cell> cells;
    std::map<std::tuple<u64, int, int>, u32> grid;
    std::unordered_map<u32, std::pair<u32, u32>> parent; // reference -> enable parent, opposite
    std::set<u64> land_seen;
    std::unordered_map<u32, u8> off;                     // references disabled as the game starts
    const u16 not_there = OSK_REFF_MARKER | OSK_REFF_FLORA | OSK_REFF_LIGHT | OSK_REFF_ACTIVATOR | OSK_REFF_DOOR;
    for (const auto &wp : worlds) {
        oska::PakReader w;
        if (!w.open(wp, &err)) { std::fprintf(stderr, "error: %s\n", err.c_str()); return 1; }
        for (const auto &e : w.entries()) {
            if (e.type != OSK_ASSET_CELL) continue;
            Cell c;
            if (!w.read(e.key, c.payload, &err) || c.payload.size() < sizeof(OskCellHeader)) continue;
            c.h = (const OskCellHeader *)c.payload.data();
            if (c.h->magic != OSK_CELL_MAGIC || !(c.h->flags & OSK_CELLF_EXTERIOR) ||
                (u64)c.h->ref_offset + (u64)c.h->ref_count * sizeof(OskCellRef) > c.payload.size() ||
                (u64)c.h->mesh_offset + (u64)c.h->mesh_count * 8 > c.payload.size()) continue;
            c.world = c.h->world_form_id;
            const OskPakEntry *le = land_out.empty() || !c.h->terrain_key ? nullptr : w.find(c.h->terrain_key);
            if (le && !(le->flags & OSK_PAK_F_LZ4) && land_seen.insert(c.h->terrain_key).second) {
                if (!w.read(c.h->terrain_key, c.land, &err)) c.land.clear();
                c.land_at = le->offset, c.land_pak = (size_t)(&wp - worlds.data());
            }
            const OskCellRef *refs = (const OskCellRef *)(c.payload.data() + c.h->ref_offset);
            for (u32 r = 0; r < c.h->ref_count; r++)
                if (refs[r].flags & OSK_REFF_DISABLED) off[refs[r].form_id] = 1;
            if (c.h->enable_parent_count && (u64)c.h->enable_parent_offset + (u64)c.h->enable_parent_count * sizeof(OskCellEnableParent) <= c.payload.size()) {
                const OskCellEnableParent *ep = (const OskCellEnableParent *)(c.payload.data() + c.h->enable_parent_offset);
                for (u32 i = 0; i < c.h->enable_parent_count; i++)
                    if (ep[i].ref_index < c.h->ref_count) parent[refs[ep[i].ref_index].form_id] = {ep[i].parent_form_id, ep[i].flags & OSK_ENABLE_PARENT_OPPOSITE};
            }
            grid[{c.world, c.h->grid_x, c.h->grid_y}] = (u32)cells.size();
            cells.push_back(std::move(c));
        }
    }
    /* whether a reference is there as the game starts */
    auto starts = [&](u32 f) {
        bool on = true;
        for (int depth = 0; depth < 8; depth++) {
            auto p = parent.find(f);
            if (p == parent.end()) return on == !off.count(f);
            if (p->second.second) on = !on;
            f = p->second.first;
        }
        return on;
    };
    {
        for (Cell &c : cells) {
            c.h = (const OskCellHeader *)c.payload.data();
            const OskCellRef *refs = (const OskCellRef *)(c.payload.data() + c.h->ref_offset);
            const u64 *keys = (const u64 *)(c.payload.data() + c.h->mesh_offset);
            c.when.resize(c.h->ref_count);
            for (u32 r = 0; r < c.h->ref_count; r++) {
                const bool par = parent.count(refs[r].form_id) != 0;
                c.when[r] = par ? (starts(refs[r].form_id) ? 1 : 2) : 3;
                if (refs[r].mesh_index >= c.h->mesh_count) continue;
                const Mesh *m = mesh(keys[refs[r].mesh_index]);
                if (!m || m->blocks.empty() || refs[r].flags & not_there || (!par && refs[r].flags & OSK_REFF_DISABLED)) continue;
                Inst n;
                n.m = m;
                n.when = c.when[r];
                std::memcpy(n.w, refs[r].world, sizeof n.w);
                if (!inverse34(n.w, n.inv)) continue;
                for (int k = 0; k < 3; k++) n.lo[k] = 1e30f, n.hi[k] = -1e30f;
                for (int q = 0; q < 8; q++) {
                    const f32 v[3] = {q & 1 ? m->blocks.hi()[0] : m->blocks.lo()[0], q & 2 ? m->blocks.hi()[1] : m->blocks.lo()[1], q & 4 ? m->blocks.hi()[2] : m->blocks.lo()[2]};
                    f32 o[3];
                    point(n.w, v, 1.f, o);
                    for (int k = 0; k < 3; k++) n.lo[k] = std::min(n.lo[k], o[k]), n.hi[k] = std::max(n.hi[k], o[k]);
                }
                c.in.push_back(n);
            }
        }
    }
    std::printf("%zu exterior cells, %zu models\n", cells.size(), meshes.size());
    /* Skyrim's own light (docs/env): (x, 20, 150) normalised, x from 200 in the morning to -200 in the evening */
    static const f32 xs[OSK_SUNSHADE_HOURS] = OSK_SUNSHADE_X;
    f32 dirs[7][3];
    for (int i = 0; i < 7; i++) {
        const f32 l = std::sqrt(xs[i] * xs[i] + 400.f + 22500.f);
        dirs[i][0] = xs[i] / l, dirs[i][1] = 20.f / l, dirs[i][2] = 150.f / l;
    }
    std::vector<std::vector<std::pair<u32, u32>>> found(cells.size());
    struct VRef { u32 form; u64 mesh; std::vector<u8> v; };
    std::vector<std::vector<VRef>> vfound(cells.size());
    std::atomic<u32> next{0};
    std::vector<std::thread> th;
    for (u32 t = 0; t < jobs; t++)
        th.emplace_back([&]() {
            std::vector<const Inst *> near, over;
            for (u32 ci; (ci = next.fetch_add(1)) < cells.size();) {
                Cell &c = cells[ci];
                near.clear();
                for (int y = -1; y <= 1; y++)
                    for (int x = -1; x <= 1; x++) {
                        auto g = grid.find({c.world, c.h->grid_x + x, c.h->grid_y + y});
                        if (g == grid.end()) continue;
                        for (const Inst &n : cells[g->second].in) near.push_back(&n);
                    }
                if (!c.land.empty()) c.land_shaded = land_shade(c, near, dirs);
                const OskCellRef *refs = (const OskCellRef *)(c.payload.data() + c.h->ref_offset);
                const u64 *keys = (const u64 *)(c.payload.data() + c.h->mesh_offset);
                for (u32 r = 0; r < c.h->ref_count; r++) {
                    if (refs[r].mesh_index >= c.h->mesh_count || refs[r].flags & OSK_REFF_MARKER) continue;
                    const auto mi = meshes.find(keys[refs[r].mesh_index]);
                    if (mi == meshes.end() || !mi->second || mi->second->lit.empty()) continue;
                    const Mesh &m = *mi->second;
                    /* what the light's fan over this object passes through */
                    const f32 *sp = refs[r].sphere;
                    over.clear();
                    for (const Inst *n : near) {
                        if (n->hi[2] < sp[2] - sp[3] || n->lo[1] > sp[1] + sp[3] + 600.f || n->hi[1] < sp[1] - sp[3]) continue;
                        const f32 reach = sp[3] + std::max(0.f, n->hi[2] - sp[2] + sp[3]) * 1.34f;
                        if (n->lo[0] > sp[0] + reach || n->hi[0] < sp[0] - reach) continue;
                        over.push_back(n);
                    }
                    if (over.empty()) continue;
                    const f32 det = refs[r].world[0] * (refs[r].world[5] * refs[r].world[10] - refs[r].world[6] * refs[r].world[9]) -
                                    refs[r].world[1] * (refs[r].world[4] * refs[r].world[10] - refs[r].world[6] * refs[r].world[8]) +
                                    refs[r].world[2] * (refs[r].world[4] * refs[r].world[9] - refs[r].world[5] * refs[r].world[8]);
                    u32 seen = 0, open = 0, seen_at[7], open_at[7];
                    u8 when = 3;
                    const u32 N = 64;
                    /* the share of lit[first..first + n) that is in the sun over the day, -1 = faces away from it */
                    auto sunny = [&](u32 first, u32 n_, bool others_only) -> f32 {
                    seen = open = 0;
                    std::memset(seen_at, 0, sizeof seen_at), std::memset(open_at, 0, sizeof open_at);
                    const f32 from = first ? m.cum[first - 1] : 0.f, to = m.cum[first + n_ - 1];
                    for (u32 s = 0; s < N; s++) {
                        const f32 want = from + ((f32)s + 0.5f) / (f32)N * (to - from);
                        const size_t ti = (size_t)(std::lower_bound(m.cum.begin() + first, m.cum.begin() + first + n_, want) - m.cum.begin());
                        const sunb::Tri3 &q = m.lit[std::min(ti, (size_t)first + n_ - 1)];
                        sunb::Tri3 wt;
                        for (int k = 0; k < 3; k++) point(refs[r].world, q.p[k].v, 1.f, wt.p[k].v);
                        f32 n[3], a = (f32)((s * 7) % 16 + 0.5f) / 16.f, b = (f32)((s * 5) % 16 + 0.5f) / 16.f, o[3];
                        if (a + b > 1.f) a = 1.f - a, b = 1.f - b;
                        if (sunb::face(wt, n) <= 0.f) continue;
                        if (det < 0.f) for (f32 &k : n) k = -k;
                        for (int k = 0; k < 3; k++) o[k] = wt.p[0].v[k] + a * (wt.p[1].v[k] - wt.p[0].v[k]) + b * (wt.p[2].v[k] - wt.p[0].v[k]) + n[k] * 4.f;
                        for (int d = 0; d < 7; d++) {
                            if (sunb::Bvh::dot(n, dirs[d]) < 0.08f) continue;
                            seen++, seen_at[d]++;
                            bool hit = false;
                            for (const Inst *in : over) {
                                if (!(in->when & when)) continue;
                                if (others_only && in->m == &m && !std::memcmp(in->w, refs[r].world, sizeof in->w)) continue;
                                f32 lo = 0.f, hi = 8192.f; /* the box first */
                                for (int k = 0; k < 3 && lo <= hi; k++) {
                                    const f32 iv = 1.f / (std::fabs(dirs[d][k]) > 1e-6f ? dirs[d][k] : 1e-6f);
                                    f32 p0 = (in->lo[k] - o[k]) * iv, p1 = (in->hi[k] - o[k]) * iv;
                                    if (p0 > p1) std::swap(p0, p1);
                                    lo = std::max(lo, p0), hi = std::min(hi, p1);
                                }
                                if (lo > hi) continue;
                                f32 oo[3], od[3];
                                point(in->inv, o, 1.f, oo);
                                point(in->inv, dirs[d], 0.f, od);
                                if ((hit = in->m->blocks.hit(oo, od, 8192.f, NEAR_BY))) break;
                            }
                            open += !hit, open_at[d] += !hit;
                        }
                    }
                    return seen ? (f32)open / (f32)seen : -1.f;
                    };
                    const u8 there = c.when[r];
                    when = there == 2 ? 2 : 1;
                    f32 vis = sunny(0, (u32)m.lit.size(), false);
                    if (vis < 0.f) continue;
                    if (there == 3) { /* always there: the brighter of the two */
                        u32 s1[7], o1[7];
                        std::memcpy(s1, seen_at, sizeof s1), std::memcpy(o1, open_at, sizeof o1);
                        when = 2;
                        const f32 v2 = sunny(0, (u32)m.lit.size(), false);
                        if (vis >= v2) vis = std::max(vis, v2), when = 1;
                        else vis = v2;
                        for (int d = 0; d < 7; d++)
                            if (o1[d] > open_at[d]) open_at[d] = o1[d], seen_at[d] = s1[d];
                    }
                    for (u32 f : tell)
                        if (f == refs[r].form_id) std::printf("ref %08X: %u of %u open, %zu things over it\n", f, open, seen, over.size());
                    /* under a third of it in the sun: so much less of it; hardly any: none */
                    const f32 k = (0.35f - vis) / 0.25f;
                    const int q = (int)std::lround(std::max(0.f, std::min(1.f, k)) * 3.f); /* few steps: each is a copy of the frame's constants */
                    u32 mask = 0;
                    if (sp[3] <= SMALL && !(refs[r].flags & OSK_REFF_FLORA)) { /* small: as the light moves */
                        int n_ = 0;
                        for (int d = 0; d < 7; d++) {
                            const f32 v = seen_at[d] ? (f32)open_at[d] / (f32)seen_at[d] : vis;
                            const int qd = (int)std::lround(std::max(0.f, std::min(1.f, (0.8f - v) / 0.6f)) * 3.f);
                            mask |= (u32)qd << (2 * d), n_ += qd;
                        }
                        if (n_ > 4) found[ci].push_back({refs[r].form_id, mask | OSK_SUNSHADE_BY_HOUR});
                        continue;
                    }
                    if (g_verts && q < 3 && sp[3] < 1500.f && !(refs[r].flags & OSK_REFF_FLORA) && m.nv) {
                        std::vector<u8> vs;
                        f32 mean = 1.f, spread = 0.f;
                        if (vert_shade(m, refs[r], over, there, vs, &mean, &spread)) {
                            for (u32 f : tell)
                                if (f == refs[r].form_id) std::printf("ref %08X: %u vertices, %.2f of the sun, differing by %.2f\n", f, m.nv, (double)mean, (double)spread);
                            if (spread > g_spread) vfound[ci].push_back({refs[r].form_id, keys[refs[r].mesh_index], std::move(vs)});
                        }
                    }
                    if (q < 3 && sp[3] > 200.f && m.subs.size() > 1)
                        for (const Mesh::Sub &su : m.subs)
                            if (su.sub < OSK_SUNSHADE_SUBS && sunny(su.first, su.n, true) >= 0.f && (f32)open < 0.15f * (f32)seen) mask |= 4u << su.sub;
                    if (q || mask) found[ci].push_back({refs[r].form_id, (u32)q | mask});
                }
            }
        });
    for (auto &t : th) t.join();
    if (g_verts) {
        PakWriter vw;
        if (!vw.open(verts_out)) { std::fprintf(stderr, "error: cannot write %s\n", verts_out.c_str()); return 1; }
        u64 vt = 0, most = 0, nr = 0;
        for (size_t ci = 0; ci < cells.size(); ci++) {
            auto &f = vfound[ci];
            if (f.empty()) continue;
            std::sort(f.begin(), f.end(), [](const VRef &a, const VRef &b) { return a.form < b.form; });
            OskSunVertsHeader h{OSK_SUNVERTS_MAGIC, OSK_SUNVERTS_VERSION, (u32)f.size(), 0};
            std::vector<u8> pl((const u8 *)&h, (const u8 *)&h + sizeof h);
            u32 at = 0;
            for (const VRef &v : f) {
                const OskSunVertsRef r{v.form, (u32)(v.v.size() / 4), at, 0, v.mesh};
                pl.insert(pl.end(), (const u8 *)&r, (const u8 *)&r + sizeof r);
                at += (u32)v.v.size();
            }
            for (const VRef &v : f) pl.insert(pl.end(), v.v.begin(), v.v.end());
            char path[64];
            std::snprintf(path, sizeof path, OSK_SUNVERTS_KEY_FMT, (u32)cells[ci].world, (int)cells[ci].h->grid_x, (int)cells[ci].h->grid_y);
            if (!vw.add(osk_path_key(path), OSK_ASSET_RAW, pl.data(), pl.size(), path)) { std::fprintf(stderr, "error: write\n"); return 1; }
            vt += at / 4, most = std::max<u64>(most, at / 4), nr += f.size();
        }
        if (!vw.finish()) { std::fprintf(stderr, "error: write\n"); return 1; }
        std::printf("wrote %s: %llu references, %llu vertices, at most %llu in a cell\n", verts_out.c_str(), (unsigned long long)nr, (unsigned long long)vt, (unsigned long long)most);
    }
    std::map<u32, u32> all;
    for (const auto &f : found)
        for (const auto &p : f) all[p.first] = p.second;
    if (!land_out.empty()) {
        std::vector<std::fstream> f(worlds.size());
        for (size_t i = 0; i < worlds.size(); i++) {
            const auto to = std::filesystem::path(land_out) / std::filesystem::path(worlds[i]).filename();
            std::error_code ec;
            if (std::filesystem::exists(to) || !std::filesystem::copy_file(worlds[i], to, ec)) { std::fprintf(stderr, "error: cannot write %s\n", to.string().c_str()); return 1; }
            f[i].open(to, std::ios::in | std::ios::out | std::ios::binary);
        }
        u32 n = 0;
        for (const Cell &c : cells)
            if (!c.land.empty()) {
                f[c.land_pak].seekp((std::streamoff)c.land_at);
                f[c.land_pak].write((const char *)c.land.data(), (std::streamsize)c.land.size());
                n += c.land_shaded;
            }
        for (auto &x : f)
            if (!x.flush()) { std::fprintf(stderr, "error: write\n"); return 1; }
        std::printf("the land of %u cells has shade\n", n);
    }
    OskSunShadeHeader h{OSK_SUNSHADE_MAGIC, OSK_SUNSHADE_VERSION, (u32)all.size(), 0};
    std::vector<u8> pl((const u8 *)&h, (const u8 *)&h + sizeof h);
    u32 full = 0, hourly = 0;
    for (const auto &p : all) pl.insert(pl.end(), (const u8 *)&p.first, (const u8 *)&p.first + 4);
    u32 parts = 0;
    for (const auto &p : all) pl.insert(pl.end(), (const u8 *)&p.second, (const u8 *)&p.second + 4), hourly += (p.second & OSK_SUNSHADE_BY_HOUR) != 0, full += !(p.second & OSK_SUNSHADE_BY_HOUR) && (p.second & 3u) == 3u, parts += !(p.second & OSK_SUNSHADE_BY_HOUR) && p.second > 3u;
    PakWriter pw;
    if (!pw.open(out) || !pw.add(osk_path_key(OSK_SUNSHADE_KEY_PATH), OSK_ASSET_RAW, pl.data(), pl.size(), OSK_SUNSHADE_KEY_PATH) || !pw.finish()) {
        std::fprintf(stderr, "error: cannot write %s\n", out.c_str());
        return 1;
    }
    std::printf("wrote %s: %zu references in the shade (%u all of it, %u parts of it, %u by the hour), %zu B\n", out.c_str(), all.size(), full, parts, hourly, pl.size());
    return 0;
}
