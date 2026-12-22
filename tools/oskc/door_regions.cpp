// See door_regions.h. The plugins' navmeshes are joined over their edge links into connected regions; a ledge link leads
// down only. Regions that no door touches are left out: what stands on one counts as being on the nearest one that has
// a door.
#include "door_regions.h"

#include "navmesh_convert.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace osk {
namespace nav {

using esm::Record;
using esm::RecordData;
using esm::tag;

namespace {

constexpr u32 NONE = 0xFFFFFFFFu;
constexpr f32 SPOT = 128.f, SPOT_EXT = 256.f; // one point per region in a box of this size
constexpr f32 ARRIVE_MAX = 1024.f;   // a door's way out this far from any navmesh stands on none

struct Mesh {
    SrcNavm m;
    u32 space = 0;   // WRLD or CELL form
    bool exterior = false;
    u32 base = 0;    // first triangle in the global numbering
};

struct Sets {
    std::vector<u32> p;
    u32 find(u32 x) {
        while (p[x] != x) x = p[x] = p[p[x]];
        return x;
    }
    void join(u32 a, u32 b) { p[find(a)] = find(b); }
};

void centre(const SrcNavm &m, const SrcTri &t, f32 c[3]) {
    for (int a = 0; a < 3; a++) c[a] = (m.verts[t.v[0] * 3 + a] + m.verts[t.v[1] * 3 + a] + m.verts[t.v[2] * 3 + a]) / 3.f;
}
u64 box(const f32 p[3], f32 size) {
    u64 k = 0;
    for (int a = 0; a < 3; a++) k = k << 21 | ((u64)(s64)std::floor(p[a] / size) & 0x1FFFFFu);
    return k;
}

}  // namespace

void door_regions(const esm::LoadOrder &lo, const std::vector<TeleportDoor> &doors, DoorRegions &out,
                  const std::vector<InnerDoor> &locked) {
    std::vector<Mesh> meshes;
    std::unordered_map<u32, u32> mesh_of;  // NAVM -> index
    u32 ntri = 0;
    int bad = 0;
    for (const Record &r : lo.records()) {
        if (r.type != tag("NAVM") || lo.winner(r.form_id) != &r || r.deleted()) continue;
        RecordData d;
        if (!lo.read(r, d)) continue;
        const auto *s = d.find(tag("NVNM"));
        if (!s) continue;
        Mesh me;
        u32 world = 0, cell = 0;
        s16 gx = 0, gy = 0;
        if (!parse_nvnm(lo, r, s->data, s->size, me.m, world, cell, gx, gy, true)) { bad++; continue; }
        me.m.form = r.form_id;
        me.space = world ? world : cell;
        me.exterior = world != 0;
        me.base = ntri;
        ntri += (u32)me.m.tris.size();
        mesh_of[r.form_id] = (u32)meshes.size();
        meshes.push_back(std::move(me));
    }
    auto tri_at = [&](u32 navm, u32 tri) -> u32 {
        auto it = mesh_of.find(navm);
        return it == mesh_of.end() || tri >= meshes[it->second].m.tris.size() ? NONE : meshes[it->second].base + tri;
    };

    // ---- a locked door that leads nowhere else (a jail cell's gate) parts the navmesh: what is behind it is not on the
    // way (the marker to the Jarl went into Whiterun's jail, to the trapdoor inside a locked cell)
    std::vector<u8> gate(ntri, 0);
    int gates = 0, gated_doors = 0;
    {
        std::unordered_map<u32, std::vector<u32>> by_space;  // cell -> its meshes
        for (u32 i = 0; i < meshes.size(); i++)
            if (!meshes[i].exterior) by_space[meshes[i].space].push_back(i);
        for (const InnerDoor &g : locked) {
            auto it = by_space.find(g.cell);
            if (it == by_space.end()) continue;
            int n = 0;
            for (u32 mi : it->second) {
                const Mesh &me = meshes[mi];
                for (u32 t = 0; t < me.m.tris.size(); t++) {
                    f32 c[3];
                    centre(me.m, me.m.tris[t], c);
                    const f32 dx = c[0] - g.pos[0], dy = c[1] - g.pos[1], dz = c[2] - g.pos[2];
                    if (dx * dx + dy * dy < 72.f * 72.f && dz > -160.f && dz < 64.f) gate[me.base + t] = 1, n++;
                }
            }
            gates += n;
            gated_doors += n > 0;
            if (n && std::getenv("OSK_DBG_GATES")) std::fprintf(stderr, "gate %08X cell %08X tris %d\n", g.form, g.cell, n);
        }
    }
    std::fprintf(stderr, "door regions: %d of %zu locked inner doors part their regions (%d navmesh triangles)\n", gated_doors,
                 locked.size(), gates);

    // ---- connected pieces, and the drops between them
    Sets sets;
    sets.p.resize(ntri);
    for (u32 i = 0; i < ntri; i++) sets.p[i] = i;
    std::vector<std::pair<u32, u32>> drops;
    for (const Mesh &me : meshes)
        for (u32 i = 0; i < me.m.tris.size(); i++) {
            const SrcTri &t = me.m.tris[i];
            if (gate[me.base + i]) continue;
            for (int e = 0; e < 3; e++) {
                if (!(t.flags >> e & 1)) {
                    if (t.e[e] < me.m.tris.size() && !gate[me.base + t.e[e]]) sets.join(me.base + i, me.base + t.e[e]);
                } else if (t.e[e] < me.m.links.size()) {
                    const SrcLink &l = me.m.links[t.e[e]];
                    const u32 to = tri_at(l.navm, l.tri);
                    if (to == NONE || gate[to]) continue;
                    if (l.type == LINK_LEDGE_DOWN) drops.emplace_back(me.base + i, to);
                    else if (l.type != LINK_LEDGE_UP) sets.join(me.base + i, to);
                }
            }
        }
    std::unordered_map<u32, std::set<u32>> down;
    for (auto &d : drops) {
        const u32 a = sets.find(d.first), b = sets.find(d.second);
        if (a != b) down[a].insert(b);
    }
    std::unordered_map<u32, u32> size;
    for (u32 i = 0; i < ntri; i++) size[sets.find(i)]++;
    std::unordered_map<u32, std::vector<u32>> space_meshes;
    for (u32 i = 0; i < meshes.size(); i++) space_meshes[meshes[i].space].push_back(i);

    // ---- the piece in front of each door and the one its travellers come out on
    std::unordered_map<u32, const TeleportDoor *> by_form;
    for (const auto &d : doors) by_form[d.form] = &d;
    auto nearest = [&](u32 space, const f32 p[3]) -> u32 {
        u32 best = NONE;
        f32 bd = ARRIVE_MAX * ARRIVE_MAX;
        auto it = space_meshes.find(space);
        if (it == space_meshes.end()) return NONE;
        for (u32 mi : it->second)
            for (u32 i = 0; i < meshes[mi].m.tris.size(); i++) {
                f32 c[3];
                centre(meshes[mi].m, meshes[mi].m.tris[i], c);
                const f32 dx = c[0] - p[0], dy = c[1] - p[1], dz = 2.f * (c[2] - p[2]), dd = dx * dx + dy * dy + dz * dz;
                if (dd < bd) { bd = dd; best = sets.find(meshes[mi].base + i); }
            }
        return best;
    };
    // A door without XNDP that still stands on walked floor: the navmesh runs up to its frame (the Tower of Mzark's door in
    // Blackreach, 0002872A: flagged "nobody walks up to it", the marker's way to the Elder Scroll went up the Mzinchaleft
    // lift and round by the surface). A hatch in a ceiling or a way out high in a wall has no floor at its foot.
    auto floor_at = [&](u32 space, const f32 p[3]) -> u32 {
        // the triangle under (or within 160 units of) its foot, by the floor's height there; triangles, not their centres:
        // Blackreach's floor is a few big ones (the nearest centre to the Tower of Mzark's door is 892 units off)
        u32 best = NONE;
        f32 bd = 1000.f;
        auto it = space_meshes.find(space);
        if (it == space_meshes.end()) return NONE;
        for (u32 mi : it->second)
            for (u32 i = 0; i < meshes[mi].m.tris.size(); i++) {
                if (gate[meshes[mi].base + i]) continue;
                const f32 *v[3];
                for (int k = 0; k < 3; k++) v[k] = &meshes[mi].m.verts[meshes[mi].m.tris[i].v[k] * 3];
                // the nearest point of the triangle in plan (barycentric, clamped to its edges), and its height there
                const f32 e0[2] = {v[1][0] - v[0][0], v[1][1] - v[0][1]}, e1[2] = {v[2][0] - v[0][0], v[2][1] - v[0][1]};
                const f32 q[2] = {p[0] - v[0][0], p[1] - v[0][1]};
                const f32 den = e0[0] * e1[1] - e0[1] * e1[0];
                if (std::fabs(den) < 1e-3f) continue;
                f32 u = (q[0] * e1[1] - q[1] * e1[0]) / den, w = (e0[0] * q[1] - e0[1] * q[0]) / den;
                f32 dist = 0.f;
                if (u < 0.f || w < 0.f || u + w > 1.f) { // outside: the nearest of its three edges
                    dist = 1e30f;
                    for (int k = 0; k < 3; k++) {
                        const f32 *a0 = v[k], *a1 = v[(k + 1) % 3];
                        const f32 ex = a1[0] - a0[0], ey = a1[1] - a0[1], l2 = ex * ex + ey * ey;
                        f32 tt = l2 > 0.f ? ((p[0] - a0[0]) * ex + (p[1] - a0[1]) * ey) / l2 : 0.f;
                        tt = tt < 0.f ? 0.f : tt > 1.f ? 1.f : tt;
                        const f32 cx = a0[0] + ex * tt - p[0], cy = a0[1] + ey * tt - p[1], dd = std::sqrt(cx * cx + cy * cy);
                        if (dd < dist) { dist = dd; u = 0.f; w = 0.f; }
                    }
                    if (dist >= bd) continue;
                    // its height: the triangle's lowest-to-highest span, near enough for a door's foot
                }
                const f32 z = u + w <= 1.f && u >= 0.f && w >= 0.f ? v[0][2] + u * (v[1][2] - v[0][2]) + w * (v[2][2] - v[0][2])
                                                                   : (v[0][2] + v[1][2] + v[2][2]) / 3.f;
                const f32 dz = z - p[2];
                if (dz > -96.f && dz < 48.f && dist < bd) { bd = dist; best = meshes[mi].base + i; }
            }
        return best;
    };
    int floor_doors = 0;
    struct Side { u32 stand = NONE, arrive = NONE; bool walked_up_to = false; };
    std::vector<Side> sides(doors.size());
    std::unordered_map<u32, std::set<u32>> pieces;  // space -> the pieces its doors are on
    auto space_of = [](const TeleportDoor &d) { return d.world ? d.world : d.cell; };
    for (size_t i = 0; i < doors.size(); i++) {
        const TeleportDoor &d = doors[i];
        u32 t = d.navm ? tri_at(d.navm, d.tri) : NONE;
        if (t == NONE && !d.automatic && (t = floor_at(space_of(d), d.pos)) != NONE) {
            floor_doors++;
            if (std::getenv("OSK_DBG_DOORS")) std::fprintf(stderr, "door %08X in %08X at (%.0f %.0f %.0f): floor near its foot, no XNDP\n", d.form, space_of(d), d.pos[0], d.pos[1], d.pos[2]);
        }
        sides[i].walked_up_to = t != NONE;
        sides[i].stand = t != NONE ? sets.find(t) : nearest(space_of(d), d.pos);
        if (sides[i].stand != NONE) pieces[space_of(d)].insert(sides[i].stand);
        auto it = by_form.find(d.dest);
        if (it == by_form.end()) continue;
        const TeleportDoor &o = *it->second;
        const u32 ot = o.navm ? tri_at(o.navm, o.tri) : NONE;
        sides[i].arrive = ot != NONE ? sets.find(ot) : nearest(space_of(o), d.dest_pos);
        if (sides[i].arrive != NONE) pieces[space_of(o)].insert(sides[i].arrive);
    }
    // what is near no navmesh counts as on the largest piece: on none, it would be next to every one of them
    std::unordered_map<u32, u32> largest;
    for (auto &kv : pieces)
        for (u32 p : kv.second) {
            auto it = largest.emplace(kv.first, p).first;
            if (size[p] > size[it->second]) it->second = p;
        }
    for (size_t i = 0; i < doors.size(); i++) {
        auto it = largest.find(space_of(doors[i]));
        if (sides[i].stand == NONE && it != largest.end()) sides[i].stand = it->second;
        auto o = by_form.find(doors[i].dest);
        if (o == by_form.end() || sides[i].arrive != NONE) continue;
        if (it = largest.find(space_of(*o->second)); it != largest.end()) sides[i].arrive = it->second;
    }

    if (const char *dbg = std::getenv("OSK_DBG_SPACE")) { // which piece each door of one space stands on
        const u32 want = (u32)std::strtoul(dbg, nullptr, 16);
        for (size_t i = 0; i < doors.size(); i++)
            if (space_of(doors[i]) == want)
                std::fprintf(stderr, "space %08X door %08X stands on piece %u (size %u)%s, arrives on piece %u\n", want, doors[i].form,
                             sides[i].stand, sides[i].stand != NONE ? size[sides[i].stand] : 0u, sides[i].walked_up_to ? "" : " (nearest)",
                             sides[i].arrive);
    }
    // ---- number them, in spaces that have more than one
    std::vector<u32> spaces;
    for (auto &kv : pieces)
        if (kv.second.size() > 1) spaces.push_back(kv.first);
    std::sort(spaces.begin(), spaces.end());
    std::unordered_map<u32, u32> id;
    for (u32 s : spaces)
        for (u32 p : pieces[s])
            if (id.size() < 0xFFFE) { const u32 n = (u32)id.size() + 1; id[p] = n; }
    for (size_t i = 0; i < doors.size(); i++) {
        OskRecDoorNav o{};
        auto region = [&](u32 piece) { auto it = id.find(piece); return (u16)(piece == NONE || it == id.end() ? 0 : it->second); };
        o.stand = region(sides[i].stand);
        o.arrive = region(sides[i].arrive);
        if (!sides[i].walked_up_to) o.flags |= OSK_DNAV_F_NO_NAVMESH;
        if (doors[i].minimal) o.flags |= OSK_DNAV_F_MINIMAL;
        out.doors.emplace_back(doors[i].form, o);
    }
    for (auto &kv : id) { // over pieces without a door too
        std::unordered_set<u32> seen{kv.first};
        std::vector<u32> q{kv.first}, to;
        while (!q.empty()) {
            const u32 x = q.back();
            q.pop_back();
            auto it = down.find(x);
            if (it == down.end()) continue;
            for (u32 y : it->second)
                if (seen.insert(y).second) {
                    q.push_back(y);
                    if (auto n = id.find(y); n != id.end()) to.push_back(n->second);
                }
        }
        std::sort(to.begin(), to.end());
        if (!to.empty()) out.reach[kv.second] = to;
    }

    // ---- where they are
    size_t npoints = 0;
    for (u32 s : spaces) {
        RegionMap &map = out.spaces[s];
        const u32 main = meshes[space_meshes[s][0]].exterior ? largest[s] : NONE;
        const f32 spot = main == NONE ? SPOT : SPOT_EXT;
        std::unordered_set<u64> near_small, taken;
        for (int pass = main == NONE ? 1 : 0; pass < 2; pass++) // the small ones of a world, then the main one round them
            for (u32 mi : space_meshes[s]) {
                const Mesh &me = meshes[mi];
                for (u32 i = 0; i < me.m.tris.size(); i++) {
                    const u32 piece = sets.find(me.base + i);
                    auto it = id.find(piece);
                    if (it == id.end() || (main != NONE && (pass == 1) != (piece == main))) continue;
                    const f32 *v[3];
                    f32 edge = 0.f;
                    for (int k = 0; k < 3; k++) v[k] = &me.m.verts[me.m.tris[i].v[k] * 3];
                    for (int k = 0; k < 3; k++) edge = std::max(edge, std::hypot(v[k][0] - v[(k + 1) % 3][0], v[k][1] - v[(k + 1) % 3][1]));
                    const int n = edge > 16384.f ? 1 : std::max((int)std::ceil(edge / spot), 1);
                    for (int a = 0; a < n; a++)
                        for (int b = 0; a + b < n; b++) {
                            const f32 wa = ((f32)a + 1.f / 3.f) / (f32)n, wb = ((f32)b + 1.f / 3.f) / (f32)n, wc = 1.f - wa - wb;
                            f32 p[3];
                            for (int k = 0; k < 3; k++) p[k] = v[0][k] * wa + v[1][k] * wb + v[2][k] * wc;
                            if (pass == 0)
                                for (int x = -1; x <= 1; x++)
                                    for (int y = -1; y <= 1; y++)
                                        for (int z = -1; z <= 1; z++) {
                                            const f32 q[3] = {p[0] + (f32)x * OSK_REGION_NEAR, p[1] + (f32)y * OSK_REGION_NEAR,
                                                              p[2] + (f32)z * OSK_REGION_NEAR};
                                            near_small.insert(box(q, OSK_REGION_NEAR));
                                        }
                            else if (main != NONE && !near_small.count(box(p, OSK_REGION_NEAR))) continue;
                            if (!taken.insert(box(p, spot) * 0x9E3779B97F4A7C15ull + it->second).second) continue;
                            OskRecRegionPoint pt{};
                            for (int k = 0; k < 3; k++)
                                pt.pos[k] = (s16)std::clamp(std::lround(p[k] / OSK_REGION_UNIT), -32767l, 32767l);
                            pt.region = (u16)it->second;
                            map.points.push_back(pt);
                        }
                }
            }
        std::sort(map.points.begin(), map.points.end(), [](const OskRecRegionPoint &a, const OskRecRegionPoint &b) {
            return std::lexicographical_compare(a.pos, a.pos + 3, b.pos, b.pos + 3) ||
                   (std::equal(a.pos, a.pos + 3, b.pos) && a.region < b.region);
        });
        map.main = main == NONE ? 0 : id[main];
        npoints += map.points.size();
    }
    int no_mesh = 0;
    for (auto &d : out.doors) no_mesh += (d.second.flags & OSK_DNAV_F_NO_NAVMESH) != 0;
    char b[320];
    std::snprintf(b, sizeof b, "  DNAV %zu doors (%d no navmesh leads up to, %d walked up to without XNDP) | %zu navmeshes (%d unreadable), %zu drops | %zu of %zu spaces "
                  "with several regions: %zu regions, %zu points\n", out.doors.size(), no_mesh, floor_doors, meshes.size(), bad, drops.size(),
                  spaces.size(), pieces.size(), id.size(), npoints);
    out.report += b;
}

}  // namespace nav
}  // namespace osk
