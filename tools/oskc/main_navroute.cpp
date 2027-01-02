// osk-navroute: the way between cells (osk/navmesh.h OskNavRoute*) from a built navmesh.osk.
//
//   osk-navroute <navmesh.osk> <navroute.osk>
//
// A node per connected piece of a cell's navmesh: the middle of its road (preferred triangles) or of the piece itself. Links go to
// the pieces it touches in the neighbouring cells, with the cost of walking there over the triangles.
#include "common/pak_writer.h"
#include "pak_read.h"

#include <osk/navmesh.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <queue>
#include <set>
#include <string>
#include <vector>

using namespace osk;

namespace {
struct Tri {
    f32 c[3];
    u16 flags;
    u32 piece;
    std::vector<u32> to;
};
struct Piece {
    u32 world, rep;
    std::vector<u32> tris;
    std::set<u32> next;
};
f32 dist(const f32 *a, const f32 *b) {
    return std::sqrt((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]));
}
// A way by road counts a third of one across country, as in the original's search from navmesh to navmesh (0xb35960: times 1 where they
// join by their roads, else 3), and water four times the land. In the engine's measure, in which a unit of road costs 0.8 (osk_nav_route).
f32 factor(u16 f) { return f & OSK_NAVT_WATER ? 9.6f : f & OSK_NAVT_PREFERRED ? 0.8f : 2.4f; }
}  // namespace

int main(int argc, char **argv) {
    if (argc != 3) { std::fprintf(stderr, "usage: osk-navroute <navmesh.osk> <navroute.osk>\n"); return 2; }
    oska::PakReader pak;
    std::string err;
    if (!pak.open(argv[1], &err)) { std::fprintf(stderr, "error: %s\n", err.c_str()); return 1; }
    std::vector<std::vector<u8>> cells;
    std::map<u64, u32> base; // cell payload key -> its first triangle
    std::vector<Tri> tris;
    for (auto &e : pak.entries()) {
        std::vector<u8> b;
        if (!pak.read(e.key, b) || b.size() < sizeof(OskNavHeader)) continue;
        const auto *h = (const OskNavHeader *)b.data();
        if (h->magic != OSK_NAV_MAGIC || !h->world) continue;
        base[osk_nav_cell_key(h->world, h->cell)] = (u32)tris.size();
        tris.resize(tris.size() + h->tri_count);
        cells.push_back(std::move(b));
    }
    for (auto &b : cells) {
        const auto *h = (const OskNavHeader *)b.data();
        const u32 first = base[osk_nav_cell_key(h->world, h->cell)];
        const auto *t = (const OskNavTri *)(b.data() + h->tris_offset);
        const f32 *v = (const f32 *)(b.data() + h->verts_offset);
        const auto *ln = (const OskNavLink *)(b.data() + h->links_offset);
        for (u32 i = 0; i < h->tri_count; i++) {
            Tri &o = tris[first + i];
            o.flags = t[i].flags;
            o.piece = OSK_NAV_NONE;
            for (int k = 0; k < 3; k++) o.c[k] = (v[t[i].v[0] * 3 + k] + v[t[i].v[1] * 3 + k] + v[t[i].v[2] * 3 + k]) / 3.f;
            for (int k = 0; k < 3; k++) {
                const s32 n = t[i].n[k];
                if (n >= 0) o.to.push_back(first + (u32)n);
                else if (n <= -2 && (u32)(-2 - n) < h->link_count) {
                    const OskNavLink &l = ln[-2 - n];
                    auto it = base.find(osk_nav_cell_key(l.target_world, l.target_cell));
                    if (l.target_world == h->world && l.target_tri != OSK_NAV_NONE && it != base.end()) o.to.push_back(it->second + l.target_tri);
                }
            }
        }
    }
    std::vector<Piece> pieces;
    for (auto &b : cells) {
        const auto *h = (const OskNavHeader *)b.data();
        const u32 first = base[osk_nav_cell_key(h->world, h->cell)], end = first + h->tri_count;
        for (u32 s = first; s < end; s++) {
            if (tris[s].piece != OSK_NAV_NONE) continue;
            Piece p;
            p.world = h->world;
            std::vector<u32> st{s};
            tris[s].piece = (u32)pieces.size();
            while (!st.empty()) {
                const u32 t = st.back();
                st.pop_back();
                p.tris.push_back(t);
                for (u32 n : tris[t].to)
                    if (n >= first && n < end && tris[n].piece == OSK_NAV_NONE) { tris[n].piece = (u32)pieces.size(); st.push_back(n); }
            }
            bool road = false;
            for (u32 t : p.tris) road |= (tris[t].flags & OSK_NAVT_PREFERRED) && !(tris[t].flags & OSK_NAVT_WATER);
            double m[2] = {0, 0};
            u32 n = 0;
            for (u32 t : p.tris)
                if (!road || (tris[t].flags & OSK_NAVT_PREFERRED)) m[0] += tris[t].c[0], m[1] += tris[t].c[1], n++;
            f32 best = 1e30f;
            for (u32 t : p.tris) {
                if (road && !(tris[t].flags & OSK_NAVT_PREFERRED)) continue;
                const f32 dx = tris[t].c[0] - (f32)(m[0] / n), dy = tris[t].c[1] - (f32)(m[1] / n), d = dx * dx + dy * dy;
                if (d < best) best = d, p.rep = t;
            }
            pieces.push_back(std::move(p));
        }
    }
    for (u32 i = 0; i < pieces.size(); i++)
        for (u32 t : pieces[i].tris)
            for (u32 n : tris[t].to)
                if (tris[n].piece != i) pieces[i].next.insert(tris[n].piece);
    // the cost from a piece's middle to the ones it touches
    std::vector<std::map<u32, f32>> cost(pieces.size());
    std::vector<f32> g(tris.size(), 1e30f);
    for (u32 i = 0; i < pieces.size(); i++) {
        if (pieces[i].next.empty()) continue;
        std::vector<u32> seen;
        std::priority_queue<std::pair<f32, u32>, std::vector<std::pair<f32, u32>>, std::greater<>> q;
        g[pieces[i].rep] = 0;
        seen.push_back(pieces[i].rep);
        q.push({0.f, pieces[i].rep});
        while (!q.empty()) {
            auto [d, t] = q.top();
            q.pop();
            if (d > g[t]) continue;
            if (tris[t].piece != i && pieces[tris[t].piece].rep == t) cost[i][tris[t].piece] = d;
            for (u32 n : tris[t].to) {
                if (tris[n].piece != i && !pieces[i].next.count(tris[n].piece)) continue;
                const f32 c = d + dist(tris[t].c, tris[n].c) * factor(tris[n].flags);
                if (c < g[n]) {
                    if (g[n] > 1e29f) seen.push_back(n);
                    g[n] = c;
                    q.push({c, n});
                }
            }
        }
        for (u32 t : seen) g[t] = 1e30f;
    }
    std::map<u32, std::vector<u32>> worlds;
    for (u32 i = 0; i < pieces.size(); i++)
        if (!cost[i].empty()) worlds[pieces[i].world].push_back(i);
    PakWriter w;
    if (!w.open(argv[2])) { std::fprintf(stderr, "cannot write %s\n", argv[2]); return 1; }
    for (auto &[world, list] : worlds) {
        if (list.size() > 0xFFFF) { std::fprintf(stderr, "world %08x: %zu nodes do not fit\n", world, list.size()); return 1; }
        std::map<u32, u32> index;
        for (u32 k = 0; k < list.size(); k++) index[list[k]] = k;
        std::vector<OskNavRouteNode> nodes;
        std::vector<OskNavRouteLink> links;
        for (u32 i : list) {
            OskNavRouteNode nd{};
            std::memcpy(nd.pos, tris[pieces[i].rep].c, sizeof nd.pos);
            nd.link_first = (u32)links.size();
            for (auto &[to, c] : cost[i])
                if (index.count(to)) links.push_back({(u16)index[to], (u16)std::min(65535.f, c / 8.f)});
            nd.link_count = (u16)(links.size() - nd.link_first);
            nodes.push_back(nd);
        }
        OskNavRouteHeader h{OSK_NAV_ROUTE_MAGIC, world, (u32)nodes.size(), (u32)links.size()};
        std::vector<u8> out(sizeof h + nodes.size() * sizeof nodes[0] + links.size() * sizeof links[0]);
        std::memcpy(out.data(), &h, sizeof h);
        std::memcpy(out.data() + sizeof h, nodes.data(), nodes.size() * sizeof nodes[0]);
        std::memcpy(out.data() + sizeof h + nodes.size() * sizeof nodes[0], links.data(), links.size() * sizeof links[0]);
        char name[40];
        std::snprintf(name, sizeof name, "nav:route:%08x", world);
        w.add(osk_nav_route_key(world), OSK_ASSET_RECORDS, out.data(), out.size(), name);
        std::printf("world %08x: %zu nodes, %zu links, %zu bytes\n", world, nodes.size(), links.size(), out.size());
    }
    if (!w.finish()) { std::fprintf(stderr, "write failed %s\n", argv[2]); return 1; }
    return 0;
}
