// Every place in the game, looked at and walked through (scripts/world_sweep.py runs it, two processes side by side, and
// starts it again after a crash). It stands on the in-game harness: the whole game on the converted data, moved with the pad.
//
//   world_sweep --data DIR --places FILE [--only checks] [--save FILE: a game past the opening]
//
// FILE, one place after another:
//   I <cell> <x> <y> <z> <heading> <editor id>     an interior and where one comes in (N: no way in, x y z is its middle)
//   M <world> <x> <y> <z> <heading> <name>         a map marker's place in the open
//   T <ref> <kind>                                 of the place above: plate, web (it breaks), item (it is taken)
// It prints "@@ BEGIN <n>" / "@@ END <n> ms" around each place and one line a problem:
//   PROBLEM <tab> kind <tab> place <tab> ref <tab> x y z <tab> what was seen
// The checks: floor (a hole under the navmesh), spawn (who is placed in the air or in a wall), island (the ways in are not
// joined), wake (an enemy in plain view that does not mind), use (doors, levers, chains), take (containers, things),
// step (one can walk from where he arrives), auto (doors that open by themselves), trap (plates and what breaks), walk (from the entrance to everywhere, with the stick), door (through the load doors and back).
#include "ingame_harness.h"

#include <algorithm>
#include <array>
#include <fstream>
#include <queue>
#include <sstream>
#include <unistd.h>

extern "C" {
#include "asset/pak.h"
#include "game/collision.h"
#include "save/save.h"
#include "game/player.h"
#include <osk/actors.h>
#include <osk/mesh.h>
#include <osk/navmesh.h>
#include <osk/records.h>
}

struct Thing { u32 ref; std::string kind; };
struct Place { bool inside, sealed; u32 form; IgV3 at; f32 heading; std::string name; std::vector<Thing> things; };
static Place *P;
static std::string s_only;
static bool wants(const char *check) { return s_only.empty() || ("," + s_only + ",").find("," + std::string(check) + ",") != std::string::npos; }
static u32 s_found;
static void problem(const char *kind, u32 ref, IgV3 at, const char *fmt, ...) __attribute__((format(printf, 4, 5)));
static void problem(const char *kind, u32 ref, IgV3 at, const char *fmt, ...) {
    char t[600];
    va_list a;
    va_start(a, fmt);
    std::vsnprintf(t, sizeof t, fmt, a);
    va_end(a);
    s_found++;
    std::printf("PROBLEM\t%s\t%s\t%08X\t%.0f %.0f %.0f\t%s\n", kind, P->name.c_str(), ref, (double)at.x, (double)at.y, (double)at.z, t);
    std::fflush(stdout);
}

// ---------------------------------------------------------------- what is solid
static OskCapsule s_cap;
static f32 floor_under(IgV3 p, f32 up, f32 down, u32 *owner = nullptr) { // its height, -1e9 none
    const f32 o[3] = {p.x, p.y, p.z + up}, d[3] = {0.f, 0.f, -1.f};
    OskRayHit h;
    if (!osk_collision_raycast(osk_app_collision(), o, d, up + down, &h)) return -1e9f;
    if (owner) *owner = h.owner;
    return o[2] - h.distance;
}
static u32 owner_ref(u32 owner, u32 *base = nullptr) {
    if (owner == OSK_COL_OWNER_NONE) return 0;
    const OskWorldCell *c = osk_world_cell(owner >> 16);
    const u32 i = owner & 0xFFFFu;
    if (!c || i >= c->ref_count) return 0;
    if (base) *base = c->refs[i].base_form_id;
    return c->refs[i].form_id;
}
static u32 blocker(IgV3 from, IgV3 to, f32 *how_far) { // the first thing a person walking there runs into, at the chest and the shins
    u32 best = 0;
    *how_far = 1e9f;
    const f32 l = std::hypot(to.x - from.x, to.y - from.y);
    if (l < 1.f) return 0;
    for (f32 z : {34.f, 70.f, 110.f}) {
        const f32 feet[3] = {from.x, from.y, from.z + z - 30.f}, m[3] = {(to.x - from.x) / l * 110.f, (to.y - from.y) / l * 110.f, 0.f};
        const OskCapsule c = {s_cap.radius, 2.f * s_cap.radius};
        OskSweepHit h;
        if (osk_collision_sweep_capsule(osk_app_collision(), &c, feet, m, 0.5f, &h) && std::fabs(h.normal[2]) < 0.6f && h.t * 110.f < *how_far)
            *how_far = h.t * 110.f, best = h.terrain ? 1u : owner_ref(h.owner);
    }
    return best;
}

// ---------------------------------------------------------------- the navmesh of the loaded cells, joined
struct Tri { IgV3 v[3], mid; s32 n[3]; u16 flags; s32 island; u32 cell; };
struct NavCell { u32 world, cell; s32 first; std::vector<u8> data; };
static std::vector<Tri> s_tri;
static std::vector<NavCell> s_nav;
static std::map<u32, s32> s_door_tri; // load door -> the triangle before it
static void nav_load() {
    s_tri.clear(), s_nav.clear(), s_door_tri.clear();
    const OskWorldCell *cells[64];
    const u32 n = osk_world_ready_cells(cells, 64);
    std::map<std::pair<u32, u32>, size_t> at;
    for (u32 c = 0; c < n; c++) {
        const u32 world = cells[c]->interior ? 0 : osk_world_current_form();
        const u32 cell = cells[c]->interior ? cells[c]->form_id : osk_rec_grid_key(cells[c]->grid_x, cells[c]->grid_y);
        OskPak *pak = nullptr;
        const OskPakEntry *e = osk_assets_find(osk_nav_cell_key(world, cell), &pak);
        if (!e) continue;
        NavCell nc{world, cell, (s32)s_tri.size(), std::vector<u8>(e->size)};
        if (osk_pak_read_sync(pak, e, 0, nc.data.data(), e->size) != (s64)e->size) continue;
        const OskNavHeader *h = (const OskNavHeader *)nc.data.data();
        if (h->magic != OSK_NAV_MAGIC) continue;
        const f32(*v)[3] = (const f32(*)[3])(nc.data.data() + h->verts_offset);
        const OskNavTri *t = (const OskNavTri *)(nc.data.data() + h->tris_offset);
        for (u32 i = 0; i < h->tri_count; i++) {
            Tri k{};
            for (int j = 0; j < 3; j++) {
                k.v[j] = {v[t[i].v[j]][0], v[t[i].v[j]][1], v[t[i].v[j]][2]};
                k.mid.x += k.v[j].x / 3.f, k.mid.y += k.v[j].y / 3.f, k.mid.z += k.v[j].z / 3.f;
                k.n[j] = t[i].n[j] >= 0 ? t[i].n[j] + nc.first : t[i].n[j];
            }
            k.flags = t[i].flags, k.island = -1, k.cell = cells[c]->id;
            s_tri.push_back(k);
        }
        const OskNavDoor *d = (const OskNavDoor *)(nc.data.data() + h->doors_offset);
        for (u32 i = 0; i < h->door_count; i++)
            if (d[i].tri < h->tri_count) s_door_tri[d[i].door_ref] = (s32)d[i].tri + nc.first;
        at[{world, cell}] = s_nav.size();
        s_nav.push_back(std::move(nc));
    }
    for (size_t c = 0; c < s_nav.size(); c++) { // the edges into the next cell
        const OskNavHeader *h = (const OskNavHeader *)s_nav[c].data.data();
        const OskNavLink *l = (const OskNavLink *)(s_nav[c].data.data() + h->links_offset);
        for (u32 i = 0; i < h->tri_count; i++)
            for (s32 &e : s_tri[(size_t)s_nav[c].first + i].n) {
                if (e >= -1) continue;
                const u32 k = (u32)(-2 - e);
                e = -1;
                if (k >= h->link_count || l[k].target_tri == OSK_NAV_NONE) continue;
                const auto to = at.find({l[k].target_world, l[k].target_cell});
                if (to == at.end()) continue;
                const NavCell &nc = s_nav[to->second];
                if (l[k].target_tri < ((const OskNavHeader *)nc.data.data())->tri_count) e = nc.first + (s32)l[k].target_tri;
            }
    }
    s32 next = 0;
    std::vector<s32> todo;
    for (size_t i = 0; i < s_tri.size(); i++) {
        if (s_tri[i].island >= 0) continue;
        s_tri[i].island = next;
        todo.assign(1, (s32)i);
        while (!todo.empty()) {
            const s32 k = todo.back();
            todo.pop_back();
            for (s32 e : s_tri[(size_t)k].n)
                if (e >= 0 && s_tri[(size_t)e].island < 0) s_tri[(size_t)e].island = next, todo.push_back(e);
        }
        next++;
    }
}
static f32 cross2(IgV3 a, IgV3 b, IgV3 c) { return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x); }
static f32 area(const Tri &t) { return 0.5f * std::fabs(cross2(t.v[0], t.v[1], t.v[2])); }
static s32 tri_at(IgV3 p, f32 reach) { // the one under p, else the nearest within reach
    s32 best = -1;
    f32 bd = 1e18f;
    for (size_t i = 0; i < s_tri.size(); i++) {
        const Tri &t = s_tri[i];
        const f32 dz = std::fabs(t.mid.z - p.z);
        if (dz > 400.f) continue;
        const f32 a = cross2(t.v[0], t.v[1], p), b = cross2(t.v[1], t.v[2], p), c = cross2(t.v[2], t.v[0], p);
        const bool in = (a >= 0.f && b >= 0.f && c >= 0.f) || (a <= 0.f && b <= 0.f && c <= 0.f);
        f32 d = 0.f;
        if (!in) {
            f32 m = 1e18f;
            for (int k = 0; k < 3; k++) {
                const IgV3 u = t.v[k], w = t.v[(k + 1) % 3];
                const f32 ex = w.x - u.x, ey = w.y - u.y, l = ex * ex + ey * ey;
                const f32 s = l > 0.f ? std::fmax(0.f, std::fmin(1.f, ((p.x - u.x) * ex + (p.y - u.y) * ey) / l)) : 0.f;
                m = std::fmin(m, std::hypot(p.x - u.x - s * ex, p.y - u.y - s * ey));
            }
            d = m;
            if (d > reach) continue;
        }
        const f32 w = d + 2.f * std::fmax(0.f, dz - 40.f);
        if (w < bd) bd = w, best = (s32)i;
    }
    return best;
}
static std::vector<IgV3> way(s32 from, s32 to) { // through the middles of the edges; empty = none
    std::vector<IgV3> out;
    if (from < 0 || to < 0 || s_tri[(size_t)from].island != s_tri[(size_t)to].island) return out;
    std::vector<f32> cost(s_tri.size(), 1e18f);
    std::vector<s32> by(s_tri.size(), -1);
    std::vector<IgV3> in(s_tri.size());
    std::priority_queue<std::pair<f32, s32>, std::vector<std::pair<f32, s32>>, std::greater<>> q;
    cost[(size_t)from] = 0.f, in[(size_t)from] = s_tri[(size_t)from].mid;
    q.push({0.f, from});
    while (!q.empty()) {
        const auto [d, k] = q.top();
        q.pop();
        if (k == to) break;
        const Tri &t = s_tri[(size_t)k];
        for (int e = 0; e < 3; e++) {
            const s32 n = t.n[e];
            if (n < 0) continue;
            const IgV3 a = t.v[e], b = t.v[(e + 1) % 3], m = {(a.x + b.x) / 2, (a.y + b.y) / 2, (a.z + b.z) / 2};
            const f32 w = std::hypot(a.x - b.x, a.y - b.y); // a gap a person hardly fits through is the last resort
            const f32 step = ig_dist(in[(size_t)k], m) * (s_tri[(size_t)n].flags & OSK_NAVT_WATER ? 3.f : 1.f) + (w < 50.f ? 400.f : 0.f);
            // d may be out of date, the entry's own cost is not
            if (cost[(size_t)k] + step < cost[(size_t)n]) cost[(size_t)n] = cost[(size_t)k] + step, by[(size_t)n] = k, in[(size_t)n] = m, q.push({cost[(size_t)n], n});
        }
        (void)d;
    }
    if (from != to && by[(size_t)to] < 0) return out;
    out.push_back(s_tri[(size_t)to].mid);
    for (s32 k = to; k != from && k >= 0; k = by[(size_t)k]) out.push_back(in[(size_t)k]);
    std::reverse(out.begin(), out.end());
    std::vector<IgV3> thin; // steps of a stride at least
    for (const IgV3 &p : out)
        if (thin.empty() || ig_dist(thin.back(), p) > 24.f) thin.push_back(p);
    return thin;
}

// ---------------------------------------------------------------- helpers
static bool here() { return ig_frame()->location_form == P->form && ig_frame()->transition == OSK_APP_TRANSITION_NONE; }
static void quiet() { // whatever has come up
    if (osk_ui_box_active()) ig_box_answer(0);
    if (osk_ui_active() || osk_dialogue_active()) ig_menus_close();
}
static bool back_in() { // to where one comes in, if he is somewhere else
    quiet();
    if (here()) return true;
    return ig_travel(P->inside ? 0 : P->form, P->inside ? P->form : 0, P->at, P->heading, true); // (a cave's mouth beside it would take him out again)
}
template <class F> static void each_ref(F f) {
    const OskWorldCell *cells[64];
    const u32 n = osk_world_ready_cells(cells, 64);
    for (u32 c = 0; c < n; c++) {
        const f32 mx = ((f32)cells[c]->grid_x + 0.5f) * 4096.f - P->at.x, my = ((f32)cells[c]->grid_y + 0.5f) * 4096.f - P->at.y;
        if (!P->inside && (std::fabs(mx) > 4096.f || std::fabs(my) > 4096.f)) continue; // (its collision is only there round the player)
        for (u32 i = 0; i < cells[c]->ref_count; i++)
            if (osk_world_ref_enabled(cells[c]->id, i)) f(*cells[c], i, cells[c]->refs[i]);
    }
}
static void kill_foes() {
    char line[40];
    for (const OskActorState &a : ig_actors())
        if (!a.dead && osk_quest_actor_hostile_by_nature(ig_qs(), a.ref_id, a.npc_id)) {
            std::snprintf(line, sizeof line, "prid %08x", a.ref_id);
            ig_console(line);
            ig_console("kill");
        }
    ig_console("prid");
    ig_idle(10);
}

static std::vector<std::pair<u32, IgV3>> load_doors() { // the enabled ones and where one stands to use them
    std::vector<std::pair<u32, IgV3>> out;
    const OskWorldCell *cells[64];
    const u32 n = osk_world_ready_cells(cells, 64);
    for (u32 c = 0; c < n; c++)
        for (u32 i = 0; i < cells[c]->door_count; i++) {
            const OskDoorLink &d = cells[c]->doors[i];
            if (d.ref_index >= cells[c]->ref_count || !osk_world_ref_enabled(cells[c]->id, d.ref_index)) continue;
            const OskCellRef &r = cells[c]->refs[d.ref_index];
            IgV3 at = {r.pos[0], r.pos[1], r.pos[2]};
            f32 f[3];
            if (osk_quest_door_front(ig_qs(), d.ref_form_id, f)) at = {f[0], f[1], f[2]};
            if (!P->inside && (std::fabs(at.x - P->at.x) > 4000.f || std::fabs(at.y - P->at.y) > 4000.f)) continue;
            out.push_back({d.ref_form_id, at});
        }
    return out;
}

// ---------------------------------------------------------------- floor, spawn, island
struct Model { f32 lo[3], hi[3]; std::vector<std::array<f32, 9>> tri; };
static const Model &model_of(u64 mesh) { // a model's triangles, without leaves, glass and smoke
    static std::map<u64, Model> s_model;
    const auto had = s_model.find(mesh);
    if (had != s_model.end()) return had->second;
    if (s_model.size() > 400) s_model.clear();
    Model &b = s_model[mesh];
    OskPak *pak = nullptr;
    const OskPakEntry *e = osk_assets_find(mesh, &pak);
    std::vector<u8> d(e ? e->size : 0);
    if (!e || osk_pak_read_sync(pak, e, 0, d.data(), e->size) != (s64)e->size) return b;
    const OskMeshHeader *h = (const OskMeshHeader *)d.data();
    if (h->vertex_format != OSK_VF_STATIC && h->vertex_format != OSK_VF_STATIC_NM) return b;
    std::memcpy(b.lo, h->bounds_min, 12), std::memcpy(b.hi, h->bounds_max, 12);
    const OskMaterial *mt = (const OskMaterial *)(d.data() + h->material_offset);
    const OskSubmesh *sm = (const OskSubmesh *)(d.data() + h->submesh_offset);
    const u16 *ix = (const u16 *)(d.data() + h->index_offset);
    for (u32 i = 0; i < h->submesh_count; i++) {
        const OskMaterial &m = mt[sm[i].material];
        if ((m.shader_class != OSK_SHADER_LIT && m.shader_class != OSK_SHADER_LIT_NM) || m.flags & OSK_MAT_ALPHA_BLEND) continue;
        for (u32 k = 0; k + 2 < sm[i].index_count; k += 3) {
            std::array<f32, 9> t;
            for (u32 v = 0; v < 3; v++) {
                const s16 *q = (const s16 *)(d.data() + h->vertex_offset + (size_t)(sm[i].vertex_first + ix[sm[i].index_first + k + v]) * h->vertex_stride);
                for (u32 a = 0; a < 3; a++) t[v * 3 + a] = (f32)q[a] * h->pos_scale[a] + h->pos_bias[a];
            }
            b.tri.push_back(t);
        }
    }
    return b;
}
// Is there something to stand on in the picture, from 70 over p to 150 under it? What moves (a bridge drawn in) does not count.
static u32 looks_solid(IgV3 p) {
    u32 best = 0;
    each_ref([&](const OskWorldCell &c, u32, const OskCellRef &r) {
        if (best || r.flags & (OSK_REFF_ACTIVATOR | OSK_REFF_DOOR | OSK_REFF_MARKER) || r.mesh_index >= c.mesh_count) return;
        if (std::hypot(r.sphere[0] - p.x, r.sphere[1] - p.y) > r.sphere[3] || std::fabs(r.sphere[2] - p.z) > r.sphere[3] + 150.f) return;
        const f32 *m = r.world;
        const auto put = [m](const f32 *o) { return IgV3{m[0] * o[0] + m[1] * o[1] + m[2] * o[2] + m[3], m[4] * o[0] + m[5] * o[1] + m[6] * o[2] + m[7], m[8] * o[0] + m[9] * o[1] + m[10] * o[2] + m[11]}; };
        for (const auto &t : model_of(c.mesh_keys[r.mesh_index]).tri) {
            const IgV3 v[3] = {put(&t[0]), put(&t[3]), put(&t[6])};
            const f32 a = cross2(v[0], v[1], p), b = cross2(v[1], v[2], p), q = cross2(v[2], v[0], p), all = a + b + q;
            if (!((a > 0.f && b > 0.f && q > 0.f) || (a < 0.f && b < 0.f && q < 0.f))) continue;
            const f32 z = (b * v[0].z + q * v[1].z + a * v[2].z) / all;
            const f32 l = std::hypot(std::hypot((v[1].y - v[0].y) * (v[2].z - v[0].z) - (v[1].z - v[0].z) * (v[2].y - v[0].y), (v[1].z - v[0].z) * (v[2].x - v[0].x) - (v[1].x - v[0].x) * (v[2].z - v[0].z)), all);
            if (std::fabs(all) < 0.6f * l || z > p.z + 70.f || z < p.z - 150.f) continue; // (a wall, too steep)
            best = r.form_id;
            return;
        }
    });
    return best;
}
static void check_floor() {
    struct Hole { f32 area = 0.f; IgV3 at{}; f32 big = 0.f; s32 tri = -1; };
    std::vector<s32> bad(s_tri.size(), -1);
    u32 tested = 0;
    for (size_t i = 0; i < s_tri.size(); i++) {
        const Tri &t = s_tri[i];
        if (t.flags & OSK_NAVT_WATER || area(t) < 150.f) continue;
        if (!P->inside && (std::fabs(t.mid.x - P->at.x) > 4096.f || std::fabs(t.mid.y - P->at.y) > 4096.f)) continue;
        tested++;
        if (floor_under(t.mid, 70.f, 150.f) > -1e8f) continue;
        bad[i] = (s32)i;
    }
    std::set<s32> used; // the islands somebody can come to by a door
    if (const s32 t = tri_at(P->at, 200.f); t >= 0) used.insert(s_tri[(size_t)t].island);
    for (const auto &d : load_doors()) {
        const auto k = s_door_tri.find(d.first);
        if (const s32 t = k != s_door_tri.end() ? k->second : tri_at(d.second, 200.f); t >= 0) used.insert(s_tri[(size_t)t].island);
    }
    std::vector<IgV3> told;
    u32 bare = 0;
    std::vector<s32> todo;
    std::vector<bool> seen(s_tri.size());
    for (size_t i = 0; i < s_tri.size(); i++) {
        if (bad[i] < 0 || seen[i]) continue;
        Hole h;
        todo.assign(1, (s32)i), seen[i] = true;
        while (!todo.empty()) {
            const s32 k = todo.back();
            todo.pop_back();
            const f32 a = area(s_tri[(size_t)k]);
            h.area += a;
            if (a > h.big) h.big = a, h.at = s_tri[(size_t)k].mid, h.tri = k;
            for (s32 e : s_tri[(size_t)k].n)
                if (e >= 0 && bad[(size_t)e] >= 0 && !seen[(size_t)e]) seen[(size_t)e] = true, todo.push_back(e);
        }
        if (h.area < 900.f) continue; // (a crack nobody falls through)
        bool known = false; // (navmeshes lie on top of each other here and there)
        for (const IgV3 &t : told) known = known || ig_dist(t, h.at) < 8.f;
        if (known) continue;
        told.push_back(h.at);
        const f32 far_ = floor_under(h.at, 70.f, 6000.f);
        if (!P->inside && floor_under(h.at, 3000.f, -70.f) > -1e8f) continue; // (big triangles cut through the hills)
        u32 seen_as = looks_solid(h.at);
        for (int c = 0; c < 3 && seen_as; c++) { // (not just the rim of the next room's floor)
            const IgV3 v = s_tri[(size_t)h.tri].v[c], q = {h.at.x + (v.x - h.at.x) * 0.5f, h.at.y + (v.y - h.at.y) * 0.5f, h.at.z + (v.z - h.at.z) * 0.5f};
            if (floor_under(q, 70.f, 150.f) > -1e8f || !looks_solid(q)) seen_as = 0;
        }
        if (!seen_as) { bare++; continue; } // nothing is placed there: Skyrim's own navmesh hangs in the air
        problem(used.count(s_tri[i].island) ? "floor" : "floor-apart", seen_as, h.at, "one sees a floor and falls through it, %.0f square units of navmesh, %s", (double)h.area,
                far_ > -1e8f ? ("the next one " + std::to_string((int)(h.at.z - far_)) + " below").c_str() : "nothing below either");
    }
    std::printf("  floor: %u triangles, %u holes where nothing is placed\n", tested, bare);
}
static void check_spawns() {
    struct Up { u32 ref; IgV3 at; f32 over; };
    std::vector<Up> up;
    for (const OskActorState &a : ig_actors()) {
        if (a.rests || a.dragon || a.dead || osk_quest_ref_disabled(ig_qs(), a.ref_id)) continue;
        const IgV3 at = {a.pos[0], a.pos[1], a.pos[2]};
        if (!P->inside && (std::fabs(at.x - P->at.x) > 4096.f || std::fabs(at.y - P->at.y) > 4096.f)) continue;
        const f32 z = floor_under(at, 60.f, 5000.f);
        if (z < -1e8f || at.z - z > 90.f) up.push_back({a.ref_id, at, z < -1e8f ? 1e9f : at.z - z});
    }
    if (!up.empty()) ig_idle(150);
    for (const Up &u : up) { // still there after five seconds?
        OskActorState a;
        if (!osk_actors_get_loaded(u.ref, &a) || a.rests) continue;
        const IgV3 at = {a.pos[0], a.pos[1], a.pos[2]};
        const f32 z = floor_under(at, 60.f, 5000.f);
        if (z > -1e8f && at.z - z <= 90.f) continue;
        const s32 t = tri_at(at, 60.f);
        problem("spawn", u.ref, at, "%s: %s under it, %s, %s, package %08X%s", osk_quest_ref_name(ig_qs(), u.ref), z < -1e8f ? "nothing" : (std::to_string((int)(at.z - z)) + " units of air").c_str(),
                t < 0 ? "off the navmesh" : std::fabs(s_tri[(size_t)t].mid.z - at.z) < 120.f ? "on the navmesh" : "over the navmesh", ig_dist(at, u.at) > 1.f ? "moves" : "stays",
                osk_quest_ai_current_package(ig_qs(), u.ref), osk_quest_parent_only(ig_qs(), u.ref) ? ", waits for its activator" : "");
    }
    if (P->sealed) return;
    const IgV3 p = ig_player(); // and the player, where the door put him
    if (std::hypot(p.x - P->at.x, p.y - P->at.y) > 80.f || std::fabs(p.z - P->at.z) > 130.f)
        problem("arrival", 0, P->at, "who arrives here ends at %.0f %.0f %.0f", (double)p.x, (double)p.y, (double)p.z);
}
static void check_islands() {
    if (!P->inside || s_tri.empty()) return;
    std::map<s32, f32> size;
    std::map<s32, std::vector<std::pair<u32, IgV3>>> doors;
    for (const Tri &t : s_tri) size[t.island] += area(t);
    for (const auto &d : load_doors()) {
        const auto k = s_door_tri.find(d.first);
        const s32 t = k != s_door_tri.end() ? k->second : tri_at(d.second, 200.f);
        if (t < 0) problem("island", d.first, d.second, "no navmesh before this load door");
        else doors[s_tri[(size_t)t].island].push_back(d);
    }
    if (doors.size() < 2) return;
    s32 main_ = doors.begin()->first;
    for (const auto &d : doors)
        if (size[d.first] > size[main_]) main_ = d.first;
    for (const auto &d : doors)
        if (d.first != main_)
            problem("island", d.second[0].first, d.second[0].second, "this load door's navmesh (%.0f square units) is not joined to the rest (%.0f), which has %08X", (double)size[d.first],
                    (double)size[main_], doors[main_][0].first);
}

// ---------------------------------------------------------------- wake
static void check_wake() {
    int tried = 0;
    for (const OskActorState &a0 : ig_actors()) {
        OskActorState a;
        if (tried >= 40 || !here() || !osk_actors_get_loaded(a0.ref_id, &a) || a.dead || a.dragon || a.combat) continue;
        if (!osk_quest_actor_hostile_by_nature(ig_qs(), a.ref_id, a.npc_id)) continue;
        tried++;
        const IgV3 head = {a.pos[0], a.pos[1], a.pos[2] + 0.7f * (a.cap_height > 0.f ? a.cap_height : 100.f)};
        bool saw = false, woke = false;
        for (int k = 0; k < 12 && !woke && !saw; k++) { // before it first, then round it
            const f32 h = a.heading + (f32)M_PI + (f32)((k + 1) / 2) * (k & 1 ? 0.52f : -0.52f), d = k < 6 ? 260.f : 160.f;
            const IgV3 at = {a.pos[0] - std::sin(h) * d, a.pos[1] - std::cos(h) * d, a.pos[2]};
            const f32 z = floor_under(at, 80.f, 160.f);
            if (z < -1e8f || !ig_ray_clear({at.x, at.y, z + 110.f}, head)) continue;
            ig_stand({at.x, at.y, z + 6.f}, h);
            saw = true;
            woke = ig_until(330, [&] { OskActorState s; return !osk_actors_get_loaded(a.ref_id, &s) || s.dead || s.combat || osk_quest_combat_target(ig_qs(), a.ref_id) != 0; });
        }
        if (saw && !woke) {
            osk_actors_get_loaded(a0.ref_id, &a);
            problem("wake", a.ref_id, {a.pos[0], a.pos[1], a.pos[2]}, "%s is an enemy and does nothing with the player before it for 11 s (rests %u, package %08X, aggro range %.0f)",
                    osk_quest_ref_name(ig_qs(), a.ref_id), a.rests, osk_quest_ai_current_package(ig_qs(), a.ref_id), (double)osk_quest_actor_aggro_range(ig_qs(), a.ref_id, a.npc_id, 1024.f));
        }
        quiet();
    }
    std::printf("  wake: %d enemies\n", tried);
}

// ---------------------------------------------------------------- use
struct Look { u32 anims = 0, gen = 0, doors = 0; u64 script = 0, hash = 0; bool menu = false; std::string notices; };
static Look look() { // all that a lever could have changed
    Look l;
    const OskScriptStats s = ig_script_stats();
    l.script = s.instructions;
    l.gen = osk_quest_enable_gen(ig_qs()), l.doors = osk_quest_door_gen(ig_qs());
    l.menu = osk_ui_active() || osk_ui_box_active() || osk_dialogue_active() || ig_frame()->transition != OSK_APP_TRANSITION_NONE;
    l.notices = ig_notices();
    each_ref([&](const OskWorldCell &, u32, const OskCellRef &r) {
        if (!(r.flags & (OSK_REFF_ACTIVATOR | OSK_REFF_DOOR | OSK_REFF_PERSISTENT))) return;
        OskWorldPropState st;
        if (!osk_world_prop_state(r.form_id, &st)) return;
        l.anims += st.animating || st.translating;
        l.hash = l.hash * 31 + (u64)(st.anim ? st.anim[0] + st.anim[std::strlen(st.anim) / 2] * 7 : 0) + st.moved * 3u + (u64)(st.value * 50.f) + (st.animating ? 1000003u : 0u);
    });
    return l;
}
static bool changed(const Look &a, const Look &b) {
    return b.menu || a.gen != b.gen || a.doors != b.doors || a.anims != b.anims || a.hash != b.hash || a.notices != b.notices;
}
// Would the crosshair find it from there? The same ray the game asks with, before anybody is put anywhere (a try costs 30 frames).
static bool in_view(IgV3 feet, IgV3 at, u32 ref, f32 size) {
    const IgV3 eye = {feet.x, feet.y, feet.z + 112.f};
    const f32 l = ig_dist(eye, at);
    if (l < 1.f || l - size > 185.f) return false;
    const f32 o[3] = {eye.x, eye.y, eye.z}, d[3] = {(at.x - eye.x) / l, (at.y - eye.y) / l, (at.z - eye.z) / l};
    OskRayHit h;
    return !osk_collision_raycast(osk_app_collision(), o, d, l, &h) || owner_ref(h.owner) == ref || h.distance > l - std::fmin(size, 60.f) - 6.f;
}
static bool approach(u32 ref) { // from where one can stand: the navmesh round it, else any floor
    IgV3 at;
    const OskWorldCell *cell;
    u32 index;
    if (!ig_ref(ref, &at, &cell, &index)) return false;
    const OskCellRef &r = cell->refs[index];
    f32 m[12];
    IgV3 mid = {r.sphere[0], r.sphere[1], r.sphere[2]};
    if (osk_world_ref_matrix(ref, m)) mid.x += m[3] - at.x, mid.y += m[7] - at.y, mid.z += m[11] - at.z, at = {m[3], m[7], m[11]}; // (it was moved)
    const f32 size = r.sphere[3];
    int tries = 0;
    for (int mesh = 1; mesh >= 0; mesh--)
        for (f32 d : {90.f, 130.f, 60.f, 165.f})
            for (int k = 0; k < 12 && tries < 14; k++) {
                const f32 h = (f32)k * (f32)M_PI / 6.f;
                IgV3 from = {mid.x - std::sin(h) * d, mid.y - std::cos(h) * d, at.z};
                if (mesh) {
                    const s32 t = tri_at(from, 24.f);
                    if (t < 0 || std::fabs(s_tri[(size_t)t].mid.z - at.z) > 250.f) continue;
                    from.z = s_tri[(size_t)t].mid.z;
                }
                from.z = floor_under(from, 60.f, 200.f);
                if (from.z < -1e8f) continue;
                for (const IgV3 &a : {mid, IgV3{at.x, at.y, at.z + 40.f}, IgV3{at.x, at.y, at.z + 5.f}, IgV3{mid.x, mid.y, mid.z + 0.4f * size}}) {
                    if (!in_view(from, a, ref, size)) continue;
                    tries++;
                    ig_stand({from.x, from.y, from.z + 4.f}, h);
                    if (ig_aim(a, 20) == ref) return true;
                }
            }
    return false;
}
static void unlock(u32 ref) {
    char line[40];
    std::snprintf(line, sizeof line, "prid %08x", ref);
    ig_console(line);
    ig_console("unlock");
    ig_console("prid");
}
static void check_use() {
    struct Use { u32 ref; IgV3 at; u32 flags; };
    std::vector<Use> all;
    each_ref([&](const OskWorldCell &, u32, const OskCellRef &r) {
        if (r.flags & OSK_REFF_MARKER || !(r.flags & (OSK_REFF_ACTIVATOR | OSK_REFF_DOOR))) return;
        if (osk_quest_parent_only(ig_qs(), r.form_id)) return;
        all.push_back({r.form_id, {r.pos[0], r.pos[1], r.pos[2]}, r.flags});
    });
    std::set<u32> load;
    for (const auto &d : load_doors()) load.insert(d.first);
    int tried = 0;
    for (const Use &u : all) {
        if (load.count(u.ref) || tried >= 60) continue; // (check_doors goes through those)
        if (!here() && !back_in()) return;
        const bool door = (u.flags & OSK_REFF_DOOR) != 0;
        const char *name = osk_quest_ref_name(ig_qs(), u.ref);
        if (door && (!name || !name[0])) continue; // (the hinge of a tripwire: worked by its trap)
        if (!door && !osk_quest_usable(ig_qs(), u.ref)) continue; // no name, no script: scenery (and see `near-full` below)
        tried++;
        unlock(u.ref);
        ig_notices_clear();
        if (!approach(u.ref)) {
            IgV3 o;
            if (ig_offered() && ig_ref(ig_offered(), &o) && ig_dist(o, u.at) < 8.f) continue; // (a claw door's rings, one within the other)
            problem("use", u.ref, u.at, "the crosshair never offers it (\"%s\")", osk_quest_ref_name(ig_qs(), u.ref));
            continue;
        }
        const std::string prompt = ig_prompt();
        ig_notices_clear();
        const Look a = look();
        ig_press(OSK_BTN_CROSS, 0);
        bool any = false;
        u64 ran = 0;
        for (int i = 0; i < (ran > 40 ? 300 : 75) && !any; i++) { // (a script that is at it: an ore vein takes several blows)
            ig_idle(1);
            const Look b = look();
            any = changed(a, b), ran = b.script - a.script;
        }
        if (!any) problem("use", u.ref, u.at, "CROSS does nothing one could see in 2.5 s (\"%s\"; %llu script instructions)", prompt.c_str(), (unsigned long long)ran);
        ig_idle(20);
        quiet();
    }
    std::printf("  use: %d of %zu\n", tried, all.size());
}

// ---------------------------------------------------------------- take
static void check_take() {
    int boxes = 0, items = 0;
    std::vector<std::pair<u32, IgV3>> cont;
    each_ref([&](const OskWorldCell &, u32, const OskCellRef &r) {
        if (r.flags & OSK_REFF_CONTAINER && !(r.flags & OSK_REFF_MARKER) && !osk_quest_parent_only(ig_qs(), r.form_id)) cont.push_back({r.form_id, {r.pos[0], r.pos[1], r.pos[2]}});
    });
    for (const auto &c : cont) {
        if (boxes >= 40 || (!here() && !back_in())) break;
        boxes++;
        unlock(c.first);
        if (!approach(c.first)) {
            IgV3 o;
            if (!ig_ref(c.first, &o)) continue;
            const f32 z = floor_under(o, 60.f, 160.f);
            const s32 t = tri_at(o, 200.f);
            if (z < -1e8f || t < 0 || std::fabs(s_tri[(size_t)t].mid.z - o.z) > 160.f) continue; // (a merchant's chest, kept under the floor)
            problem("take", c.first, c.second, "the crosshair never offers this container");
            continue;
        }
        ig_press(OSK_BTN_CROSS, 0);
        if (!ig_until(40, [] { return osk_ui_screen() == OSK_UI_CONTAINER; })) problem("take", c.first, c.second, "CROSS does not open this container (\"%s\", %s)", ig_prompt().c_str(), ig_notices().c_str());
        quiet();
    }
    for (const Thing &t : P->things) {
        IgV3 at;
        const OskWorldCell *cell;
        u32 i;
        if (t.kind != "item" || !ig_ref(t.ref, &at, &cell, &i) || !osk_world_ref_enabled(cell->id, i)) continue;
        if (!here() && !back_in()) break;
        items++;
        if (!approach(t.ref)) { problem("take", t.ref, at, "the crosshair never offers this thing"); continue; }
        ig_press(OSK_BTN_CROSS, 0);
        if (!ig_until(40, [&] { return !osk_world_ref_enabled(cell->id, i) || osk_ui_active(); })) problem("take", t.ref, at, "CROSS does not take it (\"%s\", %s)", ig_prompt().c_str(), ig_notices().c_str());
        quiet();
    }
    std::printf("  take: %d containers of %zu, %d things\n", boxes, cont.size(), items);
}

// ---------------------------------------------------------------- trap
static void check_traps() {
    int plates = 0, webs = 0;
    for (const Thing &t : P->things) {
        IgV3 at;
        const OskWorldCell *cell;
        u32 i;
        if ((t.kind != "plate" && t.kind != "web") || !ig_ref(t.ref, &at, &cell, &i) || !osk_world_ref_enabled(cell->id, i)) continue;
        if (!here() && !back_in()) break;
        const f32 *s = cell->refs[i].sphere;
        if (t.kind == "plate") {
            plates++;
            const f32 z = floor_under({at.x, at.y, at.z}, 60.f, 200.f);
            ig_stand({at.x + 170.f, at.y, z + 8.f}, 0.f);
            ig_idle(15);
            const Look a = look();
            bool any = false;
            ig_stand({at.x, at.y, (z > -1e8f ? z : at.z) + 8.f}, 0.f);
            for (int k = 0; k < 60 && !any; k++) ig_idle(1), any = changed(a, look());
            if (!any) problem("trap", t.ref, at, "stepping on it sets nothing off");
        } else {
            webs++;
            ig_arm(IG_SWORD);
            const bool was = osk_world_ref_enabled(cell->id, i) != 0;
            const Look a = look();
            bool any = false;
            for (int k = 0; k < 8 && !any; k++) {
                const f32 h = (f32)k * (f32)M_PI / 4.f;
                const f32 z = floor_under({s[0] - std::sin(h) * 80.f, s[1] - std::cos(h) * 80.f, at.z}, 80.f, 250.f);
                if (z < -1e8f) continue;
                ig_stand({s[0] - std::sin(h) * 80.f, s[1] - std::cos(h) * 80.f, z + 6.f}, h);
                ig_aim({s[0], s[1], s[2]}, 15);
                for (int b = 0; b < 3 && !any; b++) ig_press(OSK_BTN_R, 24), any = changed(a, look()) || was != (osk_world_ref_enabled(cell->id, i) != 0) || osk_world_ref_mesh(t.ref, nullptr, nullptr);
            }
            if (!any) problem("trap", t.ref, at, "a sword does not break it");
            ig_lower();
        }
        quiet();
    }
    std::printf("  trap: %d plates, %d that break\n", plates, webs);
}

// ---------------------------------------------------------------- walk
static f32 wrap(f32 a) { while (a > (f32)M_PI) a -= 2.f * (f32)M_PI; while (a < -(f32)M_PI) a += 2.f * (f32)M_PI; return a; }
static void steer(IgV3 to, f32 side, bool jump) { // one frame with the stick
    const IgV3 p = ig_player();
    const f32 *v = ig_frame()->view.view;
    const f32 ey = wrap(std::atan2(to.x - p.x, to.y - p.y) - std::atan2(-v[8], -v[9]));
    OskInput in{};
    in.rx = std::fmax(-1.f, std::fmin(1.f, ey * 6.f));
    in.ry = std::fmax(-1.f, std::fmin(1.f, -std::asin(std::fmax(-1.f, std::fmin(1.f, -v[10]))) * 6.f));
    in.ly = std::fabs(ey) < 0.7f ? 1.f : 0.f;
    in.lx = side;
    if (jump) in.buttons = in.pressed = OSK_BTN_TRIANGLE;
    ig_step(in);
}
static std::set<u32> s_tried; // openers and doors used in this place, once each
static bool open_way(IgV3 to) { // what stands before him: a door is opened, a gate by what works it. true = something was done
    f32 d;
    const IgV3 p = ig_player();
    const u32 ref = blocker(p, to, &d);
    if (ref > 1) {
        IgV3 at;
        const OskWorldCell *cell;
        u32 i;
        if (!ig_ref(ref, &at, &cell, &i)) return false;
        const OskCellRef &r = cell->refs[i];
        f32 op[3];
        const u32 by = osk_quest_opener_of(ig_qs(), ref, r.pos, 20000.f, op);
        if (by && s_tried.insert(by).second) {
            const IgV3 was = p;
            if (approach(by)) ig_press(OSK_BTN_CROSS, 0);
            else osk_quest_activate(ig_qs(), by, IG_PLAYER);
            ig_idle(240);
            quiet();
            if (here()) ig_stand(was, 0.f);
            return true;
        }
        if (r.flags & (OSK_REFF_DOOR | OSK_REFF_ACTIVATOR) && s_tried.insert(ref).second) {
            unlock(ref);
            ig_aim({r.sphere[0], r.sphere[1], p.z + 70.f}, 20);
            if (ig_offered() != ref) ig_aim({to.x, to.y, p.z + 80.f}, 15);
            ig_press(OSK_BTN_CROSS, 0);
            ig_idle(75);
            quiet();
            return true;
        }
    }
    return false;
}
static bool walk_way(const std::vector<IgV3> &w, u32 goal, std::vector<IgV3> &stuck_at, int *budget) {
    size_t next = 0;
    int still = 0, tries = 0;
    f32 best = 1e9f;
    while (next < w.size() && *budget > 0) {
        if (!here()) return false; // (a door of its own accord)
        const IgV3 p = ig_player(), to = w[next];
        const f32 d = std::hypot(to.x - p.x, to.y - p.y);
        if (d < 34.f && std::fabs(to.z - p.z) < 160.f) { next++, still = 0, best = 1e9f, tries = 0; continue; }
        if (d < best - 4.f) best = d, still = 0;
        else still++;
        const bool fell = p.z < to.z - 400.f;
        if (still > 40 || fell) {
            if (!fell && tries < 6) {
                tries++, still = 0, best = 1e9f;
                if (tries == 1 && open_way(to)) continue;
                if (tries == 2) for (int k = 0; k < 14; k++) steer(to, 1.f, false);
                if (tries == 3) for (int k = 0; k < 14; k++) steer(to, -1.f, false);
                if (tries == 4) for (int k = 0; k < 20; k++) steer(to, 0.f, k == 0);
                if (tries == 5 && open_way(to)) continue;
                continue;
            }
            bool known = false;
            for (const IgV3 &s : stuck_at) known = known || ig_dist(s, p) < 160.f;
            if (!known) {
                f32 far_;
                const u32 by = blocker(p, to, &far_);
                stuck_at.push_back(p);
                if (fell) problem("walk", 0, to, "on the way to %08X he falls from here to %.0f %.0f %.0f", goal, (double)p.x, (double)p.y, (double)p.z);
                else problem("walk", by > 1 ? by : 0, p, "stuck on the way to %08X, next %.0f %.0f %.0f; before him: %s", goal, (double)to.x, (double)to.y, (double)to.z,
                             by > 1 ? "the thing named here" : by ? "the ground" : "nothing solid");
            }
            size_t on = next; // a bit further, put down there
            while (on + 1 < w.size() && ig_dist(w[on], to) < 200.f) on++;
            const f32 z = floor_under(w[on], 60.f, 160.f);
            ig_stand({w[on].x, w[on].y, (z > -1e8f ? z : w[on].z) + 8.f}, 0.f);
            next = on + 1, still = 0, best = 1e9f, tries = 0;
            continue;
        }
        steer(to, 0.f, false);
        (*budget)--;
        if (osk_ui_active() || osk_ui_box_active() || osk_dialogue_active()) quiet();
    }
    return next >= w.size();
}
static void check_walk() {
    if (s_tri.empty()) return;
    s_tried.clear();
    if (!back_in()) return;
    std::vector<std::pair<u32, IgV3>> goals;
    for (const auto &d : load_doors()) goals.push_back(d);
    s32 at = tri_at(P->at, 200.f);
    if (at < 0) { problem("walk", 0, P->at, "no navmesh where one comes in"); return; }
    { // and the ends of it: the triangles farthest from all that was chosen before
        const s32 isle = s_tri[(size_t)at].island;
        std::vector<IgV3> have(1, s_tri[(size_t)at].mid);
        for (const auto &g : goals) have.push_back(g.second);
        for (int k = 0; k < (P->inside ? 10 : 6); k++) {
            f32 bd = 500.f;
            IgV3 b{};
            for (const Tri &t : s_tri) {
                if (t.island != isle || t.flags & OSK_NAVT_WATER || area(t) < 1500.f) continue;
                if (!P->inside && (std::fabs(t.mid.x - P->at.x) > 3000.f || std::fabs(t.mid.y - P->at.y) > 3000.f)) continue;
                f32 m = 1e9f;
                for (const IgV3 &h : have) m = std::fmin(m, ig_dist(h, t.mid));
                if (m > bd) bd = m, b = t.mid;
            }
            if (bd <= 500.f) break;
            have.push_back(b), goals.push_back({0, b});
        }
    }
    int budget = 15000, done = 0;
    const size_t total = goals.size();
    std::vector<IgV3> stuck;
    while (!goals.empty() && budget > 0) {
        const s32 from = tri_at(ig_player(), 200.f);
        size_t best = 0;
        f32 bd = 1e18f;
        for (size_t i = 0; i < goals.size(); i++) {
            const f32 d = ig_dist(ig_player(), goals[i].second);
            if (d < bd) bd = d, best = i;
        }
        const auto g = goals[best];
        goals.erase(goals.begin() + (long)best);
        const auto k = s_door_tri.find(g.first);
        const std::vector<IgV3> w = way(from, k != s_door_tri.end() ? k->second : tri_at(g.second, 200.f));
        if (w.empty()) continue; // (check_islands says so)
        done += walk_way(w, g.first, stuck, &budget);
        if (!here() && !back_in()) return;
    }
    std::printf("  walk: %d of %zu ways, %d frames left\n", done, total, budget);
}

// ---------------------------------------------------------------- door
static void check_doors() {
    for (const auto &d : load_doors()) {
        if (!back_in()) return;
        IgV3 pos;
        const OskWorldCell *cell;
        u32 i;
        if (!ig_ref(d.first, &pos, &cell, &i)) continue;
        const OskDoorLink *l = osk_world_door_for_ref(cell->id, i);
        if (!l || osk_quest_parent_only(ig_qs(), d.first) || !osk_world_ref_enabled(cell->id, i)) continue; // (Solitude's gate has a twin, one of them is off)
        if (l->flags & OSK_DOORLINK_DEST_UNRESOLVED) { problem("door", d.first, pos, "it leads nowhere (its other side %08X is not in the data)", l->dest_door_form_id); continue; }
        const OskDoorLink want = *l;
        unlock(d.first);
        ig_notices_clear();
        const u32 done = ig_frame()->transitions_done;
        for (int k = 0; k < 2; k++) { // before it first: some open by themselves
            const f32 h = std::atan2(pos.x - d.second.x, pos.y - d.second.y);
            ig_stand({d.second.x, d.second.y, d.second.z + 6.f}, h);
            if (ig_frame()->transition != OSK_APP_TRANSITION_NONE || ig_aim({cell->refs[i].sphere[0], cell->refs[i].sphere[1], cell->refs[i].sphere[2]}, 25) == d.first) break;
            if (ig_aim({pos.x, pos.y, pos.z + 60.f}, 25) == d.first) break;
        }
        if (ig_frame()->transition == OSK_APP_TRANSITION_NONE && ig_frame()->transitions_done == done) {
            const auto goes = [&] { return ig_frame()->transition != OSK_APP_TRANSITION_NONE || ig_frame()->transitions_done != done; };
            bool open = false, offered = false;
            for (int k = 0; k < 9 && !open && ig_offered() != d.first; k++) { // one that opens by itself: walks into it, from all sides
                if ((open = goes())) break;
                const f32 h = (f32)k * (f32)M_PI / 4.f, r = k < 8 ? 140.f : 0.f;
                IgV3 at = {pos.x + std::sin(h) * r, pos.y + std::cos(h) * r, pos.z};
                at.z = floor_under(at, 120.f, 400.f);
                if (at.z < -1e8f) continue;
                ig_stand({at.x, at.y, at.z + 6.f}, h + (f32)M_PI);
                for (int f = 0; f < 12 && !(open = goes()); f++) ig_walk_to(pos, 20.f, 5);
            }
            for (int k = 0; k < 3 && !open; k++) { // (a scene's word or a message in between is no fault of the door)
                quiet();
                if (k) ig_idle(60);
                if ((open = goes())) break;
                if (ig_offered() != d.first && !approach(d.first)) { open = goes(); continue; }
                offered = true;
                if (getenv("OSK_SWEEP_TRACE")) std::printf("  door %08X try %d from %.0f %.0f %.0f: \"%s\", offered %08X door %08X\n", d.first, k, (double)ig_player().x, (double)ig_player().y, (double)ig_player().z, ig_prompt().c_str(), ig_offered(), ig_frame()->door_target);
                ig_press(OSK_BTN_CROSS, 0);
                open = ig_until(60, goes);
            }
            if (!open) {
                if (offered) problem("door", d.first, pos, "CROSS does not open it (\"%s\", %s, menu %d, talk %d)", ig_prompt().c_str(), ig_notices().c_str(), (int)osk_ui_active(), (int)osk_dialogue_active());
                else problem("door", d.first, pos, "the crosshair never offers this load door and walking into it does nothing");
                quiet();
                continue;
            }
        }
        if (!ig_settle(done)) { problem("door", d.first, pos, "the way through never ends"); return; }
        ig_idle(12);
        const u32 there = want.dest_world_form_id ? want.dest_world_form_id : want.dest_cell_form_id;
        if (ig_frame()->location_form != there) { problem("door", d.first, pos, "it leads to %08X, should be %08X", ig_frame()->location_form, there); continue; }
        ig_idle(30);
        const IgV3 p = ig_player(), to = {want.dest_pos[0], want.dest_pos[1], want.dest_pos[2]};
        if (std::hypot(p.x - to.x, p.y - to.y) > 60.f || std::fabs(p.z - to.z) > 100.f)
            problem("door", d.first, pos, "he should come out at %.0f %.0f %.0f of %08X, is at %.0f %.0f %.0f", (double)to.x, (double)to.y, (double)to.z, there, (double)p.x, (double)p.y, (double)p.z);
        else { // and can he walk off?
            f32 most = 0.f;
            for (int k = 0; k < 24 && most < 60.f; k++) {
                if (!(k % 8)) quiet(), ig_idle(k ? 90 : 1);
                ig_stand(p, 0.f);
                const f32 h = (f32)k * (f32)M_PI / 4.f;
                ig_walk_to({p.x + std::sin(h) * 200.f, p.y + std::cos(h) * 200.f, p.z}, 40.f, 25);
                if (ig_frame()->transition != OSK_APP_TRANSITION_NONE) break;
                most = std::fmax(most, std::hypot(ig_player().x - p.x, ig_player().y - p.y));
            }
            if (most < 60.f && ig_frame()->transition == OSK_APP_TRANSITION_NONE) problem("door", d.first, pos, "behind it, at %.0f %.0f %.0f of %08X, he cannot walk away (%.0f units at most, menu %d, talk %d)", (double)p.x, (double)p.y, (double)p.z, there, (double)most, (int)osk_ui_active(), (int)osk_dialogue_active());
        }
        if (ig_frame()->transition != OSK_APP_TRANSITION_NONE) ig_settle(ig_frame()->transitions_done);
    }
}

// An automatic door (a cave's mouth): who has come out of it stands there in peace, and it takes him when he walks at it.
static void check_auto() {
    for (const auto &d : load_doors()) {
        if (!back_in()) return;
        IgV3 pos;
        const OskWorldCell *cell;
        u32 i;
        if (!ig_ref(d.first, &pos, &cell, &i)) continue;
        const u32 base = cell->refs[i].base_form_id;
        if ((base != 0x31897 && base != 0x180D8 && base != 0x351EB) || osk_quest_parent_only(ig_qs(), d.first)) continue; // AutoLoadDoor01, ..MinUse01, ..HiddenMinUse01
        const u32 done = ig_frame()->transitions_done;
        const auto goes = [&] { return ig_frame()->transition != OSK_APP_TRANSITION_NONE || ig_frame()->transitions_done != done; };
        const f32 at[3] = {d.second.x, d.second.y, d.second.z};
        quiet();
        osk_app_arrival_hold(at);
        ig_stand({at[0], at[1], at[2] + 6.f}, std::atan2(pos.x - at[0], pos.y - at[1]));
        ig_until(60, goes);
        bool open = goes();
        std::printf("AUTO %08X tried\n", d.first);
        if (open) problem("auto", d.first, pos, "it takes one back who has just come out of it at %.0f %.0f %.0f", (double)at[0], (double)at[1], (double)at[2]);
        f32 near = 1e9f;
        for (int f = 0; f < 60 && !open; f++) {
            ig_walk_to(pos, 20.f, 5);
            if ((open = goes())) break;
            near = std::fmin(near, std::hypot(ig_player().x - pos.x, ig_player().y - pos.y));
            if (near < 20.f && ig_until(30, goes)) { open = true; break; }
        }
        if (!open && getenv("OSK_SWEEP_TRACE")) // what is right round him
            for (f32 up : {6.f, 30.f, 60.f, 100.f, 125.f})
                for (int k = 0; k < 8; k++) {
                    const IgV3 p = ig_player();
                    const f32 h = (f32)k * (f32)M_PI / 4.f, o[3] = {p.x, p.y, p.z + up}, dir[3] = {std::sin(h), std::cos(h), 0.f};
                    OskRayHit hit;
                    if (osk_collision_raycast(osk_app_collision(), o, dir, 60.f, &hit)) std::printf("  at %.0f %.0f %.0f: +%.0f to %d degrees: %.0f to %08X terrain %d normal %.2f %.2f %.2f\n", (double)p.x, (double)p.y, (double)p.z, (double)up, k * 45, (double)hit.distance, owner_ref(hit.owner), hit.terrain, (double)hit.normal[0], (double)hit.normal[1], (double)hit.normal[2]);
                }
        if (!open) problem("auto", d.first, pos, "walking straight at it does nothing, he came as near as %.0f (moved %.0f, dead %d, menu %d, talk %d, health %.0f)", (double)near, (double)std::hypot(ig_player().x - at[0], ig_player().y - at[1]), osk_app_player_dead(), (int)osk_ui_active(), (int)osk_dialogue_active(), (double)ig_health(0x14));
        if (!goes()) continue;
        ig_settle(done);
        const u32 there = ig_frame()->location_form, n = ig_frame()->transitions_done;
        ig_idle(90); // (nor does the one on the other side send him back)
        if (ig_frame()->transition != OSK_APP_TRANSITION_NONE || ig_frame()->transitions_done != n) {
            ig_settle(n);
            problem("auto", d.first, pos, "through it he came to %08X and was sent on to %08X at once", there, ig_frame()->location_form);
        }
        std::printf("AUTO %08X THROUGH to %08X\n", d.first, there);
    }
}

// Where one arrives he can walk away.
static void check_step() {
    if (!back_in()) return;
    f32 most = 0.f;
    const IgV3 p = ig_player();
    for (int k = 0; k < 16 && most < 60.f; k++) {
        if (k == 8) quiet(), ig_idle(90);
        ig_stand({p.x, p.y, p.z + 4.f}, 0.f);
        const f32 h = (f32)k * (f32)M_PI / 4.f;
        ig_walk_to({p.x + std::sin(h) * 200.f, p.y + std::cos(h) * 200.f, p.z}, 40.f, 25);
        if (ig_frame()->transition != OSK_APP_TRANSITION_NONE) { ig_settle(ig_frame()->transitions_done); return; }
        most = std::fmax(most, std::hypot(ig_player().x - p.x, ig_player().y - p.y));
    }
    std::printf("  step: %.0f units from %.0f %.0f %.0f\n", (double)most, (double)p.x, (double)p.y, (double)p.z);
    if (most < 60.f && getenv("OSK_SWEEP_TRACE")) {
        f32 tz = 0.f;
        const int land = osk_collision_terrain_height(osk_app_collision(), p.x, p.y, &tz, nullptr);
        std::printf("  land %d at %.0f, held for land %d, no land drawn %d, floor below %.0f, above %.0f\n", land, (double)tz, osk_collision_is_blocked_unloaded(osk_app_collision(), p.x, p.y), osk_collision_terrain_hole(osk_app_collision(), p.x, p.y), (double)floor_under(p, 0.f, 20000.f), (double)floor_under({p.x, p.y, p.z + 20000.f}, 0.f, 40000.f));
    }
    if (most < 60.f && getenv("OSK_SWEEP_TRACE")) // what is right round him
        for (f32 up : {6.f, 30.f, 60.f, 100.f, 125.f})
            for (int k = 0; k < 10; k++) {
                const f32 h = (f32)k * (f32)M_PI / 4.f, o[3] = {p.x, p.y, p.z + up}, dir[3] = {k < 8 ? std::sin(h) : 0.f, k < 8 ? std::cos(h) : 0.f, k < 8 ? 0.f : k == 8 ? 1.f : -1.f};
                OskRayHit hit;
                if (osk_collision_raycast(osk_app_collision(), o, dir, 90.f, &hit)) std::printf("  +%.0f %s %d: %.0f to %08X terrain %d normal %.2f %.2f %.2f\n", (double)up, k < 8 ? "side" : k == 8 ? "up" : "down", k * 45, (double)hit.distance, owner_ref(hit.owner), hit.terrain, (double)hit.normal[0], (double)hit.normal[1], (double)hit.normal[2]);
            }
    if (most < 60.f) problem("step", 0, p, "he cannot walk away from here (%.0f units at most, menu %d, talk %d)", (double)most, (int)osk_ui_active(), (int)osk_dialogue_active());
}

// ----------------------------------------------------------------
static void visit() {
    static bool s_first = true;
    const IgV3 p0 = ig_player();
    if (s_first || (here() && ig_dist(p0, P->at) > 200.f)) ig_travel(P->inside ? IG_TAMRIEL : P->form, 0, P->inside ? IgV3{21600.f, -45600.f, -1e30f} : P->at, P->heading, true);
    s_first = false;
    if (!back_in()) { problem("load", P->form, P->at, "it never comes, he is in %08X", ig_frame()->location_form); return; }
    ig_idle(30);
    quiet();
    nav_load();
    if (P->sealed && !s_tri.empty()) { // no door leads in: he begins on the floor nearest its middle
        const Tri *best = nullptr;
        for (const Tri &t : s_tri)
            if (area(t) > 2000.f && floor_under(t.mid, 60.f, 100.f) > -1e8f && (!best || ig_dist(t.mid, P->at) < ig_dist(best->mid, P->at))) best = &t;
        if (best) P->at = best->mid, ig_stand({P->at.x, P->at.y, P->at.z + 8.f}, 0.f);
    }
    std::printf("  %zu navmesh triangles\n", s_tri.size());
    if (wants("floor")) check_floor();
    if (wants("spawn")) check_spawns();
    if (wants("island")) check_islands();
    if (wants("wake")) check_wake();
    if (!back_in()) return;
    kill_foes();
    if (wants("use")) check_use();
    if (wants("take")) check_take();
    if (wants("trap")) check_traps();
    if (wants("walk")) check_walk();
    if (wants("door")) check_doors();
    if (wants("auto")) check_auto();
    if (wants("step")) check_step();
}

int main(int argc, char **argv) {
    std::string data, list, save;
    for (int i = 1; i + 1 < argc; i += 2) {
        const std::string a = argv[i];
        if (a == "--data") data = argv[i + 1];
        else if (a == "--places") list = argv[i + 1];
        else if (a == "--only") s_only = argv[i + 1];
        else if (a == "--save") save = argv[i + 1];
    }
    if (data.empty() || list.empty()) { std::fprintf(stderr, "world_sweep --data DIR --places FILE [--only floor,spawn,island,wake,use,take,trap,walk,door,auto,step] [--save FILE]\n"); return 2; }
    if (data.back() != '/') data += '/';
    std::vector<Place> places;
    std::ifstream f(list);
    for (std::string line; std::getline(f, line);) {
        std::istringstream in(line);
        std::string what, form;
        in >> what >> form;
        if (what == "T" && !places.empty()) {
            Thing t{(u32)std::strtoul(form.c_str(), nullptr, 16), ""};
            in >> t.kind;
            places.back().things.push_back(t);
        } else if (what == "I" || what == "N" || what == "M") {
            Place p{};
            p.inside = what != "M", p.sealed = what == "N", p.form = (u32)std::strtoul(form.c_str(), nullptr, 16);
            in >> p.at.x >> p.at.y >> p.at.z >> p.heading;
            std::getline(in >> std::ws, p.name);
            places.push_back(p);
        }
    }
    if (places.empty()) { std::fprintf(stderr, "no places in %s\n", list.c_str()); return 2; }
    if (!ig_boot(data, IG_TAMRIEL, {21600.f, -45600.f, -1e30f}, 0.f, 12.f)) { std::fprintf(stderr, "the game does not start\n"); return 3; }
    if (!save.empty()) { // a game past the opening: else its cart ride begins near Helgen and takes the pad away
        std::vector<u8> d(8u << 20);
        const s64 n = osk_save_read_file(save.c_str(), d.data(), (u32)d.size());
        const u32 done = ig_idle(1)->transitions_done;
        if (n <= 0 || osk_app_load_state(d.data(), (u32)n) != OSK_OK || !ig_settle(done)) { std::fprintf(stderr, "cannot load %s\n", save.c_str()); return 3; }
        ig_idle(60);
    }
    OskGameSettings gs;
    osk_game_settings_defaults(&gs);
    s_cap = {gs.radius, gs.height};
    ig_read_boxes(true);
    ig_hurry(true);
    ig_idle(120);
    ig_console("tgm");
    ig_console("player.setav carryweight 100000");
    for (size_t i = 0; i < places.size(); i++) {
        P = &places[i];
        std::printf("@@ BEGIN %zu %s\n", i, P->name.c_str());
        std::fflush(stdout);
        const u64 t0 = osk_time_us();
        visit();
        std::printf("@@ END %zu %.0f ms\n", i, (double)(osk_time_us() - t0) / 1000.);
        std::fflush(stdout);
    }
    std::printf("SWEEP %zu places, %u problems\n", places.size(), s_found);
    std::fflush(stdout);
    _exit(0); // (the game's own shutdown is tested elsewhere)
}
