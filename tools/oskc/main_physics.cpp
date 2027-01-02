// osk-physics: the rigid bodies of movable objects (osk/physics.h) from the meshes the world places.
//
//   osk-physics [--data SKYRIM_DATA_DIR] [--list meshes_needed.txt]... [--prefix p]... --out physics.osk [--threads N]
//
// One OskPhysBody per mesh whose havok collision is exactly ONE rigid body with a dynamic motion type (sphere / box
// inertia): its shape becomes a convex hull of at most OSK_PHYS_MAX_VERTS corners. Everything else stays fixed.
#include "plugin_list.h"
#include "bsa.h"
#include "collision.h"
#include "esm_reader.h"
#include "mesh_variants.h"
#include "texture_driver.h"
#include "util.h"

#include "common/pak_writer.h"

#include <osk/hash.h>
#include <osk/mesh.h>
#include <osk/pak.h>
#include <osk/physics.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <sys/stat.h>
#include <thread>
#include <strings.h>
#include <unordered_map>
#include <unordered_set>

using namespace oska;

namespace {

using V3 = std::array<f32, 3>;
V3 sub(const V3 &a, const V3 &b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
V3 cross(const V3 &a, const V3 &b) { return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]}; }
f32 dot(const V3 &a, const V3 &b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
f32 len(const V3 &a) { return std::sqrt(dot(a, a)); }

std::string norm_mesh_path(const std::string &s) {
    std::string p = norm_path(s);
    if (!starts_with(p, "meshes/")) p = "meshes/" + p;
    return p;
}

// At most `max` corners of the point set: the farthest points along many directions (a sphere of directions, the
// axes and the diagonals), so a box keeps its 8 corners and a round shape a fair spread.
std::vector<V3> corners(const std::vector<V3> &pts, size_t max) {
    std::vector<V3> dirs;
    for (int a = 0; a < 3; a++)
        for (int s = -1; s <= 1; s += 2) { V3 d{0, 0, 0}; d[a] = (f32)s; dirs.push_back(d); }
    for (int i = 0; i < 8; i++) dirs.push_back({i & 1 ? 1.f : -1.f, i & 2 ? 1.f : -1.f, i & 4 ? 1.f : -1.f});
    const int n = 96;
    for (int i = 0; i < n; i++) { // Fibonacci sphere
        const f32 z = 1.f - 2.f * (i + 0.5f) / n, r = std::sqrt(std::max(0.f, 1.f - z * z)), t = 2.39996323f * i;
        dirs.push_back({r * std::cos(t), r * std::sin(t), z});
    }
    std::vector<V3> out;
    for (const V3 &d : dirs) {
        if (out.size() >= max) break;
        size_t best = 0;
        f32 bv = -1e30f;
        for (size_t i = 0; i < pts.size(); i++) {
            const f32 v = dot(pts[i], d);
            if (v > bv) bv = v, best = i;
        }
        bool have = false;
        for (const V3 &o : out) have |= len(sub(o, pts[best])) < 0.25f;
        if (!have) out.push_back(pts[best]);
    }
    return out;
}

// The hull's face planes (n.p <= d inside): every plane through three corners that has all corners on its inner
// side, merged when they are the same face.
std::vector<std::array<f32, 4>> planes_of(const std::vector<V3> &p, f32 eps) {
    std::vector<std::array<f32, 4>> out;
    const size_t n = p.size();
    for (size_t i = 0; i < n; i++)
        for (size_t j = i + 1; j < n; j++)
            for (size_t k = j + 1; k < n; k++) {
                V3 nn = cross(sub(p[j], p[i]), sub(p[k], p[i]));
                const f32 l = len(nn);
                if (l < 1e-4f) continue;
                for (f32 &v : nn) v /= l;
                f32 d = dot(nn, p[i]);
                int above = 0, below = 0;
                for (size_t m = 0; m < n && !(above && below); m++) {
                    const f32 s = dot(nn, p[m]) - d;
                    above += s > eps, below += s < -eps;
                }
                if (above && below) continue;
                if (above) { for (f32 &v : nn) v = -v; d = -d; }
                bool dup = false;
                for (auto &o : out) dup |= o[0] * nn[0] + o[1] * nn[1] + o[2] * nn[2] > 0.9995f && std::fabs(o[3] - d) < eps * 2;
                if (!dup) out.push_back({nn[0], nn[1], nn[2], d});
            }
    return out;
}

struct Item {
    std::string path, err, skip;
    bool missing = false;
    f32 thick = 0;
    OskPhysBody body{};
    std::vector<V3> verts;
    std::vector<std::array<f32, 4>> planes;
    std::vector<std::array<f32, 4>> pieces; // compound: per piece a marker {0,0,0,count} and its planes (else empty)
    u32 npieces = 0, stack = 0; // stack: so many arrows of a quiver's model (OSK_STACK_KEY)
    bool quiver = false;
};

// Is the shape made of several convex pieces (an open crate: a floor and four walls) hollow enough that its hull would
// be wrong (things could not go into it)? Then the pieces' own planes, each led by a marker plane {0, 0, 0, count}.
static u32 compound_of(const std::vector<std::vector<V3>> &parts, const std::vector<std::array<f32, 4>> &hull, f32 size,
                       std::vector<std::array<f32, 4>> &out) {
    std::vector<std::vector<std::array<f32, 4>>> pp;
    V3 mn{1e30f, 1e30f, 1e30f}, mx{-1e30f, -1e30f, -1e30f};
    for (const auto &pts : parts) {
        if (pts.size() < 4) continue;
        const std::vector<V3> c = corners(pts, 24);
        auto pl = planes_of(c, std::max(0.05f, size * 0.002f));
        if (pl.size() < 4) continue;
        if (pl.size() > OSK_PHYS_MAX_PLANES) pl.resize(OSK_PHYS_MAX_PLANES);
        for (const V3 &p : c)
            for (int k = 0; k < 3; k++) mn[k] = std::min(mn[k], p[k]), mx[k] = std::max(mx[k], p[k]);
        pp.push_back(std::move(pl));
    }
    if (pp.size() < 2 || pp.size() > OSK_PHYS_MAX_PIECES) return 0;
    // how much of the hull the pieces fill (a grid of samples)
    u32 in_hull = 0, in_piece = 0;
    const int G = 12;
    for (int i = 0; i < G; i++)
        for (int j = 0; j < G; j++)
            for (int k = 0; k < G; k++) {
                const V3 q{mn[0] + (mx[0] - mn[0]) * (i + 0.5f) / G, mn[1] + (mx[1] - mn[1]) * (j + 0.5f) / G,
                           mn[2] + (mx[2] - mn[2]) * (k + 0.5f) / G};
                bool h = true;
                for (auto &p : hull) h &= p[0] * q[0] + p[1] * q[1] + p[2] * q[2] <= p[3];
                if (!h) continue;
                in_hull++;
                bool any = false;
                for (auto &pl : pp) {
                    bool in = true;
                    for (auto &p : pl) in &= p[0] * q[0] + p[1] * q[1] + p[2] * q[2] <= p[3] + size * 0.002f;
                    any |= in;
                }
                in_piece += any;
            }
    if (!in_hull || in_piece > in_hull * 0.7f) return 0; /* (nearly solid: the hull is right) */
    size_t total = 0;
    for (auto &pl : pp) total += pl.size() + 1;
    if (total > 400) return 0;
    out.clear();
    for (auto &pl : pp) {
        out.push_back({0.f, 0.f, 0.f, (f32)pl.size()});
        out.insert(out.end(), pl.begin(), pl.end());
    }
    return (u32)pp.size();
}

// Case-insensitive substring check in raw VMAD bytes for defaultDisableHavokOnLoad.
bool vmad_disables_havok(const u8 *buf, u32 sz) {
    static const char needle[] = "defaultdisablehavokonload";
    const size_t nlen = sizeof(needle) - 1;
    if (!buf || sz < nlen) return false;
    for (size_t i = 0; i + nlen <= sz; i++) {
        size_t j = 0;
        for (; j < nlen; j++)
            if (std::tolower((unsigned char)buf[i + j]) != (unsigned char)needle[j]) break;
        if (j == nlen) return true;
    }
    return false;
}

// defaultDisableHavokOnLoad on a record: attached, and its havokOn* properties (-1 = not set, 0 / 1 = bool value).
struct HavokScript {
    bool attached = false;
    int on_hit = -1, on_activate = -1, on_zkey = -1;
};

// Parses a VMAD for the defaultDisableHavokOnLoad script and its bool properties havokOnHit / havokOnActivate /
// havokOnZKey (layout: script_vmad.h). A property with status 3 (removed) is left unset. When the VMAD does not parse,
// falls back to the name appearing anywhere in it (attached, properties unknown).
HavokScript vmad_havok_script(const u8 *buf, u32 sz) {
    HavokScript out;
    size_t o = 0;
    bool bad = false;
    auto need = [&](size_t n) { if (o + n > sz) bad = true; return !bad; };
    auto rd16 = [&]() -> u16 { if (!need(2)) return 0; u16 v; std::memcpy(&v, buf + o, 2); o += 2; return v; };
    auto rd8 = [&]() -> u8 { if (!need(1)) return 0; return buf[o++]; };
    auto wstr = [&]() -> std::string {
        const u16 n = rd16();
        if (!need(n)) return {};
        std::string r((const char *)buf + o, n);
        o += n;
        return r;
    };
    auto skip_value = [&](u8 type) {
        auto skip = [&](size_t n) { if (need(n)) o += n; };
        auto count = [&]() -> u32 { if (!need(4)) return 0; u32 v; std::memcpy(&v, buf + o, 4); o += 4; return v; };
        switch (type) {
        case 1: skip(8); break;
        case 2: wstr(); break;
        case 3: case 4: skip(4); break;
        case 5: skip(1); break;
        case 11: { const u32 n = count(); skip((size_t)n * 8); break; }
        case 12: { const u32 n = count(); for (u32 i = 0; i < n && !bad; i++) wstr(); break; }
        case 13: case 14: { const u32 n = count(); skip((size_t)n * 4); break; }
        case 15: { const u32 n = count(); skip(n); break; }
        default: bad = true;
        }
    };
    const s16 version = (s16)rd16();
    rd16();  // object format
    const u16 nscripts = rd16();
    for (u16 i = 0; i < nscripts && !bad; i++) {
        const std::string name = wstr();
        if (version >= 4) rd8();
        const u16 nprops = rd16();
        const bool ours = !strcasecmp(name.c_str(), "defaultDisableHavokOnLoad");
        if (ours && !bad) out.attached = true;
        for (u16 k = 0; k < nprops && !bad; k++) {
            const std::string pn = wstr();
            const u8 type = rd8();
            const u8 status = version >= 4 ? rd8() : 1;
            if (ours && type == 5 && need(1)) {
                int *slot = !strcasecmp(pn.c_str(), "havokOnHit")        ? &out.on_hit
                            : !strcasecmp(pn.c_str(), "havokOnActivate") ? &out.on_activate
                            : !strcasecmp(pn.c_str(), "havokOnZKey")     ? &out.on_zkey
                                                                         : nullptr;
                if (slot && status != 3) *slot = buf[o] != 0;
            }
            skip_value(type);
        }
    }
    if (bad) {
        out = HavokScript();
        out.attached = vmad_disables_havok(buf, sz);
    }
    return out;
}

// A reference gets its base form's scripts; its own VMAD entry for the script overrides the properties it sets.
// Keyframed for good (fixed_refs) only when nothing would wake it: a havokOnHit / havokOnActivate / havokOnZKey
// prop turns dynamic in the game, so it is not baked as fixed.
bool havok_fixed_ref(const HavokScript &base, const HavokScript &ref) {
    if (!base.attached && !ref.attached) return false;
    auto pick = [&](int b, int r) { return ref.attached && r >= 0 ? r : base.attached ? b : -1; };
    return pick(base.on_hit, ref.on_hit) != 1 && pick(base.on_activate, ref.on_activate) != 1 &&
           pick(base.on_zkey, ref.on_zkey) != 1;
}

} // namespace

int main(int argc, char **argv) {
    std::string data = default_skyrim_data_dir(), out;
    std::vector<std::string> lists, prefixes;
    unsigned threads = oska::default_threads();
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        auto next = [&]() -> std::string {
            if (i + 1 >= argc) { std::fprintf(stderr, "missing value for %s\n", a.c_str()); std::exit(2); }
            return argv[++i];
        };
        if (a == "--data") data = next();
        else if (a == "--list") lists.push_back(next());
        else if (a == "--prefix") prefixes.push_back(norm_mesh_path(next()));
        else if (a == "--out") out = next();
        else if (a == "--threads") threads = std::max(1, std::atoi(next().c_str()));
        else { std::fprintf(stderr, "usage: osk-physics [--data DIR] [--list file]... [--prefix p]... --out physics.osk\n"); return 2; }
    }
    if (out.empty()) { std::fprintf(stderr, "usage: osk-physics [--data DIR] [--list file]... --out physics.osk\n"); return 2; }
    BsaSet set;
    std::string err;
    if (!set.open_data_dir(data, {"Meshes"}, &err)) { std::fprintf(stderr, "error: %s\n", err.c_str()); return 1; }
    std::vector<std::string> paths;
    for (auto &l : lists)
        for (auto &s : read_lines(l)) paths.push_back(norm_mesh_path(s));
    for (auto &p : prefixes)
        for (auto &s : set.list(p))
            if (ends_with(s, ".nif")) paths.push_back(s);
    std::sort(paths.begin(), paths.end());
    paths.erase(std::unique(paths.begin(), paths.end()), paths.end());
    if (paths.empty()) { std::fprintf(stderr, "nothing to convert\n"); return 2; }

    std::vector<Item> items(paths.size());
    ColOptions opt;
    opt.only_dynamic = true;
    opt.round_segments = 8;
    for (size_t i = 0; i < items.size(); i++) items[i].path = paths[i];
    const auto convert = [&](Item &it) {
        const std::string model = oskv::model_of(it.path);
        if (!set.find(model)) { it.missing = true; return; }
        std::vector<u8> d;
        if (!set.extract(model, d, &it.err)) return;
        NifFile nif;
        NifParseOptions po;
        po.collision = true;
        if (!nif_parse(d.data(), d.size(), po, nif, it.err)) return;
        // One arrow alone has the body of its own, a stack only the quiver's (osk/mesh.h OSK_STACK_KEY)
        for (const NifCollisionRef &c : nif.collisions) it.quiver |= c.owner_name == "ArrowQuiver";
        if (it.stack)
            nif.collisions.erase(std::remove_if(nif.collisions.begin(), nif.collisions.end(), [&](const NifCollisionRef &c) { return (c.owner_name == "ArrowQuiver") == (it.stack == 1); }), nif.collisions.end());
        ColSoup soup;
        ColStats st;
        if (!extract_collision(nif, d.data(), d.size(), opt, soup, st, it.err)) return;
        if (soup.bodies.empty()) { it.skip = "-"; return; }                    // nothing movable
        if (soup.bodies.size() != st.bodies) { it.skip = "fixed+movable"; return; } // hanging signs, lanterns
        // several movable bodies (a book's covers, a skull and its jaw): one rigid body of them all
        ColSoup::Body b = soup.bodies[0];
        if (b.layer == SKL_NONCOLLIDABLE) { it.skip = "noncollidable"; return; }
        const bool merged = soup.bodies.size() > 1;
        if (merged) {
            f32 m = 0, c[3] = {0, 0, 0};
            for (const ColSoup::Body &x : soup.bodies) {
                m += x.mass;
                for (int k = 0; k < 3; k++) c[k] += x.com[k] * x.mass;
            }
            b.mass = m;
            for (int k = 0; k < 3; k++) b.com[k] = m > 0 ? c[k] / m : 0.f;
            for (f32 &v : b.inertia) v = 0; // from the hull below
            const f32 I[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
            std::memcpy(b.rot, I, sizeof I);
        }
        std::vector<V3> pts;
        for (const ColSoup::Body &x : soup.bodies)
            for (u32 t = x.tri_first; t < x.tri_first + x.tri_count; t++)
                for (int c = 0; c < 3; c++) {
                    const f32 *v = &soup.verts[(t * 3 + c) * 3];
                    pts.push_back({v[0], v[1], v[2]});
                }
        if (pts.size() < 4) { it.skip = "flat"; return; }
        it.verts = corners(pts, OSK_PHYS_MAX_VERTS);
        V3 mn = it.verts[0], mx = it.verts[0];
        for (const V3 &p : it.verts)
            for (int k = 0; k < 3; k++) mn[k] = std::min(mn[k], p[k]), mx[k] = std::max(mx[k], p[k]);
        const f32 size = len(sub(mx, mn));
        if (size < 1.f) { it.skip = "tiny"; return; }
        it.planes = planes_of(it.verts, std::max(0.05f, size * 0.002f));
        if (it.planes.size() < 4) { // a flat outline (steel swords, ingots, coins of scrap): havok gives it the thickness of its skin
            const f32 r = std::max(b.skin, 0.5f);
            V3 n{0, 0, 0};
            for (size_t p = 0; p < it.verts.size(); p++)
                for (size_t q = p + 1; q < it.verts.size(); q++) {
                    const V3 x = cross(sub(it.verts[p], it.verts[0]), sub(it.verts[q], it.verts[0]));
                    if (dot(x, x) > dot(n, n)) n = x;
                }
            const f32 l = len(n);
            std::vector<V3> thick;
            for (const V3 &p : it.verts)
                for (int s = -1; s <= 1; s += 2)
                    if (l > 1e-3f) thick.push_back({p[0] + s * r * n[0] / l, p[1] + s * r * n[1] / l, p[2] + s * r * n[2] / l});
            if (!thick.empty()) {
                it.verts = corners(thick, OSK_PHYS_MAX_VERTS);
                it.planes = planes_of(it.verts, std::max(0.05f, size * 0.002f));
                it.thick = r;
            }
        }
        if (it.planes.size() < 4) { it.skip = "flat"; return; }
        if (it.planes.size() > OSK_PHYS_MAX_PLANES) it.planes.resize(OSK_PHYS_MAX_PLANES); // round: the first faces do
        { // hollow shapes made of pieces (crates, buckets, baskets): their pieces, not the hull, for what goes inside
            std::map<u32, std::vector<V3>> by_part;
            for (const ColSoup::Body &x : soup.bodies)
                for (u32 t = x.tri_first; t < x.tri_first + x.tri_count; t++)
                    for (int c = 0; c < 3; c++) {
                        const f32 *v = &soup.verts[(t * 3 + c) * 3];
                        by_part[t < soup.part.size() ? soup.part[t] : 0].push_back({v[0], v[1], v[2]});
                    }
            std::vector<std::vector<V3>> parts;
            for (auto &kv : by_part) parts.push_back(std::move(kv.second));
            it.npieces = compound_of(parts, it.planes, size, it.pieces);
        }
        OskPhysBody &o = it.body;
        o.mesh_key = osk_path_key(it.path.c_str()) ^ (it.stack ? OSK_STACK_KEY(it.stack) : 0);
        o.mass = b.mass > 0.01f ? b.mass : 1.f;
        o.friction = b.friction, o.restitution = b.restitution, o.lin_damp = b.lin_damp, o.ang_damp = b.ang_damp;
        // havok's centre is inside the shape; when it is not (or zero by default), the middle of the hull
        V3 c{b.com[0], b.com[1], b.com[2]};
        bool inside = true;
        for (auto &pl : it.planes) inside &= pl[0] * c[0] + pl[1] * c[1] + pl[2] * c[2] <= pl[3] + size * 0.05f;
        if (!inside) c = {(mn[0] + mx[0]) * 0.5f, (mn[1] + mx[1]) * 0.5f, (mn[2] + mx[2]) * 0.5f};
        std::memcpy(o.com, c.data(), sizeof o.com);
        std::memcpy(o.rot, b.rot, sizeof o.rot);
        // inertia: havok's, or a solid box of the hull's extent in the inertia frame
        bool have_i = b.inertia[0] > 0 && b.inertia[1] > 0 && b.inertia[2] > 0;
        if (have_i) std::memcpy(o.inertia, b.inertia, sizeof o.inertia);
        else {
            f32 e[3] = {0, 0, 0};
            for (const V3 &p : it.verts)
                for (int a = 0; a < 3; a++) {
                    const V3 ax{b.rot[a], b.rot[3 + a], b.rot[6 + a]}; // column a = axis a in object space
                    e[a] = std::max(e[a], std::fabs(dot(sub(p, c), ax)));
                }
            for (int a = 0; a < 3; a++) {
                const f32 y = e[(a + 1) % 3] * 2, z = e[(a + 2) % 3] * 2;
                o.inertia[a] = o.mass * (y * y + z * z) / 12.f;
            }
        }
        f32 r = 0;
        for (const V3 &p : it.verts) r = std::max(r, len(sub(p, c)));
        o.radius = r;
        o.material = b.material;
        o.layer = b.layer, o.motion = b.motion, o.quality = b.quality;
        o.pieces = (u8)it.npieces;
    };
    parallel_for(items.size(), threads, [&](size_t i) { convert(items[i]); });
    std::vector<Item> stacks;
    for (const Item &it : items)
        for (u32 n = 1; it.quiver && n <= OSK_STACK_MAX; n++) stacks.emplace_back(), stacks.back().path = it.path, stacks.back().stack = n;
    parallel_for(stacks.size(), threads, [&](size_t i) { convert(stacks[i]); });
    items.insert(items.end(), std::make_move_iterator(stacks.begin()), std::make_move_iterator(stacks.end()));

    std::vector<OskPhysBody> bodies;
    std::vector<f32> verts, planes;
    std::map<std::string, u32> skipped;
    u32 missing = 0, failed = 0;
    std::string skip_list;
    for (Item &it : items) {
        if (it.missing) { missing++; continue; }
        if (!it.err.empty()) { failed++; continue; }
        if (it.thick > 0) std::printf("flat, %.2f thick: %s\n", 2 * it.thick, it.path.c_str());
        if (!it.skip.empty()) {
            if (it.skip != "-") skipped[it.skip]++, skip_list += it.skip + " " + it.path + "\n";
            continue;
        }
        it.body.vert_first = (u32)(verts.size() / 3), it.body.vert_count = (u16)it.verts.size();
        const auto &pl = it.npieces ? it.pieces : it.planes;
        it.body.plane_first = (u32)(planes.size() / 4), it.body.plane_count = (u16)pl.size();
        for (auto &v : it.verts) verts.insert(verts.end(), v.begin(), v.end());
        for (auto &p : pl) planes.insert(planes.end(), p.begin(), p.end());
        bodies.push_back(it.body);
    }
    std::sort(bodies.begin(), bodies.end(), [](const OskPhysBody &a, const OskPhysBody &b) { return a.mesh_key < b.mesh_key; });

    // Native Skyrim LE immovable overrides from ESMs (TESV.exe 0x004e522c + Papyrus defaultDisableHavokOnLoad):
    //   - fixed_bases: STAT / SCOL base forms whose NIF has a dynamic body (TESV.exe forces these to MOTION_FIXED).
    //   - fixed_refs:  REFR formIDs with defaultDisableHavokOnLoad attached, on the reference or its base form, and none
    //                  of havokOnHit / havokOnActivate / havokOnZKey set (those wake up in the game).
    std::vector<u32> fixed_bases, fixed_refs;
    {
        std::unordered_set<u64> body_keys;
        body_keys.reserve(bodies.size() * 2 + 1);
        for (const auto &b : bodies) body_keys.insert(b.mesh_key);

        struct stat sb;
        const std::string skyrim_esm = data + "/Skyrim.esm";
        if (!stat(skyrim_esm.c_str(), &sb)) {
            osk::esm::LoadOrder lo;
            std::string eerr;
            bool added = true;
            for (const std::string &pl : osk::esm::default_plugins(data))  // OSKC_PLUGINS or Skyrim + Update
                added = added && lo.add_file(data + "/" + pl, &eerr);
            if (added) {
                if (lo.build(&eerr)) {
                    const u32 tSTAT = osk::esm::tag("STAT"), tSCOL = osk::esm::tag("SCOL");
                    const u32 tREFR = osk::esm::tag("REFR"), tMODL = osk::esm::tag("MODL");
                    const u32 tVMAD = osk::esm::tag("VMAD"), tNAME = osk::esm::tag("NAME");
                    std::unordered_map<u32, HavokScript> base_cache;  // base form -> its script
                    auto base_script = [&](u32 form) -> HavokScript {
                        auto it = base_cache.find(form);
                        if (it != base_cache.end()) return it->second;
                        HavokScript hs;
                        osk::esm::RecordData bd;
                        const osk::esm::Record *br = lo.winner(form);
                        if (br && !br->deleted() && lo.read(*br, bd))
                            if (const osk::esm::Subrecord *bv = bd.find(tVMAD)) hs = vmad_havok_script(bv->data, bv->size);
                        return base_cache[form] = hs;
                    };
                    for (const auto &rec : lo.records()) {
                        if (rec.deleted()) continue;
                        if (lo.winner(rec.form_id) != &rec) continue;
                        if (rec.type == tSTAT || rec.type == tSCOL) {
                            osk::esm::RecordData rd;
                            if (!lo.read(rec, rd)) continue;
                            std::string modl = rd.zstring(tMODL);
                            if (modl.empty()) continue;
                            const u64 k = osk_path_key(norm_mesh_path(modl).c_str());
                            if (body_keys.count(k)) fixed_bases.push_back(rec.form_id);
                        } else if (rec.type == tREFR) {
                            osk::esm::RecordData rd;
                            if (!lo.read(rec, rd)) continue;
                            const osk::esm::Subrecord *vm = rd.find(tVMAD);
                            const HavokScript ref = vm ? vmad_havok_script(vm->data, vm->size) : HavokScript();
                            u32 base_local = 0;
                            const HavokScript base = rd.get(tNAME, base_local) ? base_script(lo.resolve(rec.plugin, base_local))
                                                                               : HavokScript();
                            if (havok_fixed_ref(base, ref)) fixed_refs.push_back(rec.form_id);
                        }
                    }
                    std::sort(fixed_bases.begin(), fixed_bases.end());
                    fixed_bases.erase(std::unique(fixed_bases.begin(), fixed_bases.end()), fixed_bases.end());
                    std::sort(fixed_refs.begin(), fixed_refs.end());
                    fixed_refs.erase(std::unique(fixed_refs.begin(), fixed_refs.end()), fixed_refs.end());
                } else {
                    std::fprintf(stderr, "osk-physics: warning: ESM load failed (%s), skipping fixed tables\n", eerr.c_str());
                }
            }
        }
    }

    OskPhysHeader h{};
    h.magic = OSK_PHYSICS_MAGIC, h.version = OSK_PHYSICS_VERSION;
    h.body_count = (u32)bodies.size(), h.vert_count = (u32)(verts.size() / 3), h.plane_count = (u32)(planes.size() / 4);
    h.fixed_base_count = (u32)fixed_bases.size(), h.fixed_ref_count = (u32)fixed_refs.size();
    std::vector<u8> payload(sizeof h + bodies.size() * sizeof(OskPhysBody) + verts.size() * 4 + planes.size() * 4 +
                            fixed_bases.size() * 4 + fixed_refs.size() * 4);
    u8 *w = payload.data();
    std::memcpy(w, &h, sizeof h), w += sizeof h;
    if (!bodies.empty()) std::memcpy(w, bodies.data(), bodies.size() * sizeof(OskPhysBody)), w += bodies.size() * sizeof(OskPhysBody);
    if (!verts.empty()) std::memcpy(w, verts.data(), verts.size() * 4), w += verts.size() * 4;
    if (!planes.empty()) std::memcpy(w, planes.data(), planes.size() * 4), w += planes.size() * 4;
    if (!fixed_bases.empty()) std::memcpy(w, fixed_bases.data(), fixed_bases.size() * 4), w += fixed_bases.size() * 4;
    if (!fixed_refs.empty()) std::memcpy(w, fixed_refs.data(), fixed_refs.size() * 4);
    osk::PakWriter pak;
    if (!pak.open(out + ".tmp")) { std::fprintf(stderr, "error: cannot create %s\n", out.c_str()); return 1; }
    pak.add(osk_path_key(OSK_PHYSICS_KEY_PATH), OSK_ASSET_RAW, payload.data(), payload.size(), OSK_PHYSICS_KEY_PATH);
    if (!pak.finish()) { std::fprintf(stderr, "error: cannot write %s\n", out.c_str()); return 1; }
    std::rename((out + ".tmp").c_str(), out.c_str());
    std::string rep = fmt("osk-physics: %zu meshes, %zu movable bodies (%u corners, %u planes, %u fixed STAT/SCOL bases, %u DisableHavok refs, %zu bytes), missing %u, failed %u\n",
                          paths.size(), bodies.size(), h.vert_count, h.plane_count, h.fixed_base_count, h.fixed_ref_count, payload.size(), missing, failed);
    for (auto &kv : skipped) rep += fmt("  left fixed (%s): %u\n", kv.first.c_str(), kv.second);
    std::printf("%s", rep.c_str());
    const std::string rp = out.substr(0, out.rfind('.')) + "_report.txt";
    if (FILE *f = std::fopen(rp.c_str(), "w")) {
        std::fputs(rep.c_str(), f);
        for (auto &b : bodies) {
            const Item *it = nullptr;
            for (auto &x : items) if (x.skip.empty() && x.err.empty() && !x.missing && x.body.mesh_key == b.mesh_key) { it = &x; break; }
            if (it) std::fprintf(f, "%-70s m %6.1f fr %.2f re %.2f r %5.1f v %2u p %2u pieces %u layer %u\n", it->path.c_str(), b.mass,
                                 b.friction, b.restitution, b.radius, b.vert_count, b.plane_count, (unsigned)b.pieces, b.layer);
        }
        std::fputs(skip_list.c_str(), f);
        std::fclose(f);
    }
    return 0;
}
