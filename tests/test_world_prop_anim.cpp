// Props (engine/world: prop_clip.c, world_prop_anim.c, world_pick.c, world_prop_col.h) in a real streamed cell against the
// real collision world: what is drawn where, what a capsule bumps into, the events, TranslateTo, picking. Synthetic data.
#include <cmath>
#include <string>

#include <common/pak_writer.h>

#include "asset/asset_shim.h"
#include "asset/pak.h"
#include "asset/stream.h"
#include "asset_mock_gpu.h"
#include "world/world.h"
#include "world_view_util.h"
extern "C" {
#include "app/prop_clips.h"
#include "app/prop_graph.h"
#include "world/world_prop_col.h"
#include "world/world_prop_havok.h"
}

static const u32 CROWD = OSK_WORLD_PROPS + 20u;
static const u32 ROOM = 0xA001, ROOM2 = 0xA002, LAND = 0x3C;
enum { GATE, DOOR, LEVER, PILLAR, WALL, TGATE, BUSH, OFF, FAR_GATE, CART, NREF }; // form = 0x2000 + i
static u32 form(int i) { return 0x2000u + (u32)i; }
static u64 mkey(const char *n) { return osk_path_key((std::string("meshes/t/") + n + ".nif").c_str()); }
static const u64 M_BOX = mkey("box"), M_PART = mkey("part"), M_FRAME = mkey("frame"), M_TRACK = mkey("track"), M_BUSH = mkey("bush"),
                 M_BATCH = mkey("batch"), M_BROKEN = mkey("broken"), M_GLOW1 = mkey("glow1"), M_GLOW2 = mkey("glow2"), M_CLAW = mkey("claw"); // M_BROKEN: what a destruction stage's DMDL leaves
static const f32 H = 50.f; // every mesh and shape: a cube of 100 about its origin

struct Ev { u32 ref; std::string anim, ev; };
static std::vector<Ev> g_ev;
static u32 g_chain; // play "close" on this one from inside the callback
static void on_event(u32 ref, const char *anim, const char *ev, void *user) {
    CHECK(user == &g_ev);
    g_ev.push_back({ref, anim, ev});
    if (ref == g_chain && !std::strcmp(ev, "end")) {
        g_chain = 0;
        CHECK(osk_world_prop_play(ref, "close", nullptr, 1.f, 0) != 0);
    }
}
static int count(int i, const char *anim, const char *ev) {
    int n = 0;
    for (const auto &e : g_ev) n += e.ref == form(i) && e.anim == anim && e.ev == ev;
    return n;
}

// ---- collision world, with static instances as the app puts them in ----
static std::vector<u8> g_shape_mem, g_col_mem;
static const OskColShape *g_shape;
static OskCollisionWorld *g_col;
static OskWorldPropCol g_pc;
static int g_pending;
static const OskColShape *shape_fn(void *, u64 mesh, int *pending) {
    if (mesh == M_BUSH) return nullptr;
    *pending = g_pending;
    return g_pending ? nullptr : g_shape;
}
static void build_shape() {
    const f32 v[24] = {-H, -H, -H, H, -H, -H, -H, H, -H, H, H, -H, -H, -H, H, H, -H, H, -H, H, H, H, H, H};
    const u16 t[36] = {0, 2, 1, 1, 2, 3, 4, 5, 6, 5, 7, 6, 0, 1, 4, 1, 5, 4, 2, 6, 3, 3, 6, 7, 0, 4, 2, 2, 4, 6, 1, 3, 5, 3, 7, 5};
    g_shape_mem.resize(osk_colshape_size(8, 12));
    std::vector<u8> scratch(osk_colshape_scratch_size(12));
    g_shape = osk_colshape_build(g_shape_mem.data(), g_shape_mem.size(), v, 8, t, 12, scratch.data(), scratch.size());
    const OskCollisionConfig cc = {4, 256, 2048};
    g_col_mem.resize(osk_collision_world_size(&cc));
    g_col = osk_collision_world_init(g_col_mem.data(), g_col_mem.size(), &cc);
    CHECK(g_shape && g_col);
}
static void statics_in(const OskWorldCell *c) {
    for (u32 i = 0; i < c->ref_count; i++)
        if (osk_world_ref_enabled(c->id, i) && !osk_world_prop_owns_collision(c->id, i) && c->mesh_keys[c->refs[i].mesh_index] != M_BUSH)
            osk_collision_add_instance(g_col, g_shape, c->refs[i].world, c->id, (c->id << 16) | i);
}
static void listener(void *, int ev, const OskWorldCell *c) {
    if (ev == OSK_WORLD_CELL_UNLOADING) osk_collision_remove_group(g_col, c->id);
}
static u32 instances() {
    static OskColTri tri[4096];
    const f32 mn[3] = {-1e5f, -1e5f, -1e5f}, mx[3] = {1e5f, 1e5f, 1e5f};
    return osk_collision_gather(g_col, mn, mx, tri, 4096) / 12;
}
// Does a person who walks 400 units along y through (x, 0) get stopped?
static bool blocked(f32 x, f32 z = -45.f) {
    const OskCapsule cap = {16.f, 90.f};
    const f32 feet[3] = {x, -200.f, z}, motion[3] = {0.f, 400.f, 0.f};
    return osk_collision_sweep_capsule(g_col, &cap, feet, motion, 0.5f, nullptr) != 0;
}

// ---- an OSPA payload ----
struct Seq { const char *name; f32 dur; u16 flags; std::vector<OskPropTrack> tr; std::vector<std::vector<OskPropKey>> keys; std::vector<std::pair<f32, const char *>> text; };
static std::vector<u8> make_clip(const std::vector<Seq> &seqs) {
    std::vector<OskPropSeq> s;
    std::vector<OskPropTrack> t;
    std::vector<OskPropKey> k;
    std::vector<OskPropTextKey> x;
    std::string names;
    auto name = [&](const char *n) { const u32 at = (u32)names.size(); names.append(n, std::strlen(n) + 1); return at; };
    for (const auto &q : seqs) {
        s.push_back({name(q.name), q.dur, q.flags, (u16)q.tr.size(), (u32)t.size(), (u32)x.size(), (u32)q.text.size()});
        for (size_t i = 0; i < q.tr.size(); i++) {
            t.push_back(q.tr[i]);
            t.back().key_first = (u32)k.size(), t.back().key_count = (u32)q.keys[i].size();
            k.insert(k.end(), q.keys[i].begin(), q.keys[i].end());
        }
        for (const auto &e : q.text) x.push_back({e.first, name(e.second)});
    }
    OskPropAnimHeader h{};
    h.magic = OSK_PROP_ANIM_MAGIC, h.version = OSK_PROP_ANIM_VERSION;
    std::vector<u8> b(sizeof h);
    auto put = [&](const void *p, size_t n) { const u32 at = (u32)b.size(); b.insert(b.end(), (const u8 *)p, (const u8 *)p + n); while (b.size() & 3) b.push_back(0); return at; };
    h.seq_count = (u32)s.size(), h.seq_offset = put(s.data(), s.size() * sizeof s[0]);
    h.track_count = (u32)t.size(), h.track_offset = put(t.data(), t.size() * sizeof t[0]);
    h.key_count = (u32)k.size(), h.key_offset = put(k.data(), k.size() * sizeof k[0]);
    h.text_count = (u32)x.size(), h.text_offset = put(x.data(), x.size() * sizeof(OskPropTextKey));
    h.names_size = (u32)names.size(), h.names_offset = put(names.data(), names.size());
    h.total_size = (u32)b.size();
    std::memcpy(b.data(), &h, sizeof h);
    return b;
}
static OskPropTrack track(u64 m, u32 flags = 0) { return {{(u32)m, (u32)(m >> 32)}, {0, 0, 0, 87.f}, 0, 0, flags}; }
static OskPropKey key(f32 t, f32 x, f32 z) { return {t, {x, 0, z}, {0, 0, 0, 1}, 1}; }
static std::vector<u8> g_clip, g_hole;
static u32 g_hole_ref; // the one that stands as a puzzle door's keyhole does
static const void *clip_fn(void *, u64 mesh, u32 base, u32 *size) {
    if (g_hole_ref && base == g_hole_ref) return *size = (u32)g_hole.size(), g_hole.data();
    if (mesh != M_TRACK) return nullptr;
    *size = (u32)g_clip.size();
    return g_clip.data();
}
static int motion_fn(void *, const OskCellRef *r, u64, OskPropMotion *m) {
    m->cls = r->form_id == form(LEVER) ? OSK_PROP_LEVER : OSK_PROP_AUTO;
    return m->cls != 0;
}

// ---- frames ----
static std::vector<OskDrawItem> g_items(4096), g_cast(4096);
static OskDrawList g_list;
static f32 g_cam[3] = {600.f, -1500.f, 100.f};
static const f32 DT = 1.f / 32.f;
static void frame(f32 dt = DT) {
    const f32 zero[3] = {0, 0, 0};
    osk_stream_pump(4000);
    osk_res_update();
    osk_world_set_frame_dt(dt);
    osk_world_update(g_cam, zero);
    OskFrameView v = make_view(g_cam[0], g_cam[1], g_cam[2], 1.5708f, 0.f, 1.6f);
    v.sun_dir[2] = 1.f;
    g_list.count = g_list.shadow_caster_count = 0;
    osk_world_build_draws(&v, &g_list);
    osk_world_build_shadow_casters(&v, 8000.f, &g_list);
    if (!osk_stream_idle()) oskshim_sleep_us(200);
}
static void settle() {
    for (int i = 0; i < 3000; i++) {
        frame(0.f);
        const OskWorldStats *s = osk_world_stats();
        if (i > 4 && osk_stream_idle() && !s->res->pending && !s->res->in_flight && !s->pending_cell_requests) break;
    }
    frame(0.f);
}
static void run(f32 s) { for (int i = 0, n = (int)std::lround(s / DT); i < n; i++) frame(); }
// Draws whose matrix has this x, and the last one's matrix; casters the same way.
static int drawn_x(f32 x, f32 m[12] = nullptr) {
    int n = 0;
    for (u32 i = 0; i < g_list.count; i++)
        if (g_list.items[i].world && std::fabs(g_list.items[i].world[3] - x) < 45.f) { n++; if (m) std::memcpy(m, g_list.items[i].world, 48); }
    return n;
}
static int cast_x(f32 x, f32 z) {
    int n = 0;
    for (u32 i = 0; i < g_list.shadow_caster_count; i++) {
        const f32 *w = g_list.shadow_casters[i].world;
        n += w && std::fabs(w[3] - x) < 45.f && std::fabs(w[11] - z) < 1.f;
    }
    return n;
}
// Draws of this GPU mesh whose matrix has this x, and the last one's matrix.
static int drawn_mesh_x(f32 x, OskGpuMesh g, f32 m[12] = nullptr) {
    int n = 0;
    for (u32 i = 0; i < g_list.count; i++)
        if (g_list.items[i].world && g_list.items[i].mesh == g && std::fabs(g_list.items[i].world[3] - x) < 45.f) { n++; if (m) std::memcpy(m, g_list.items[i].world, 48); }
    return n;
}
static bool near_(f32 a, f32 b, f32 tol = 0.1f) { return std::fabs(a - b) <= tol; }
static f32 X(int i) { return 300.f * (f32)i; }

static void test_clip() {
    // parametric targets and poses
    OskPropMotion m{};
    const f32 mn[3] = {-5, -40, 0}, mx[3] = {5, 40, 200};
    f32 to, o[12];
    m.cls = OSK_PROP_SLIDE;
    osk_prop_motion_fit(&m, mn, mx);
    CHECK(near_(m.amount, 200.f));
    CHECK(osk_prop_motion_target(&m, "Raise", 0, &to) && to == 1.f && osk_prop_motion_target(&m, "lower", 1, &to) && to == 0.f);
    CHECK(!osk_prop_motion_target(&m, "xyzzy", 0.25f, &to) && to == 0.25f);
    CHECK(osk_prop_motion_at(&m, 1.f, o) && near_(o[11], 200.f) && !osk_prop_motion_at(&m, 0.f, o));
    m = {}, m.cls = OSK_PROP_LEVER, osk_prop_motion_fit(&m, mn, mx);
    CHECK(osk_prop_motion_target(&m, "PullDown", 0, &to) && to == 1.f && osk_prop_motion_target(&m, "push", 1, &to) && to == 0.f);
    CHECK(osk_prop_motion_target(&m, "push", 0, &to) && to == -1.f && osk_prop_motion_target(&m, "up", 1, &to) && to == 0.f);
    m = {}, m.cls = OSK_PROP_PILLAR, osk_prop_motion_fit(&m, mn, mx);
    CHECK(osk_prop_motion_target(&m, "stage2", 0, &to) && to == 2.f && osk_prop_motion_target(&m, "rotate", 2, &to) && to == 3.f);
    CHECK(osk_prop_motion_target(&m, "reset", 2, &to) && to == 0.f);
    CHECK(osk_prop_motion_at(&m, 1.f, o) && near_(o[0], -0.5f, 1e-4f) && !osk_prop_motion_at(&m, 3.f, o)); // once round = as it was
    m = {}, m.cls = OSK_PROP_HINGE;
    const f32 dn[3] = {-40, -3, 0}, dx[3] = {40, 3, 200}; // origin in its middle: turns on an edge that stays put
    osk_prop_motion_fit(&m, dn, dx);
    CHECK(osk_prop_motion_at(&m, 1.f, o));
    const f32 edge[3] = {-40, 0, 10};
    f32 e2[3];
    osk_m34_point(o, edge, e2);
    CHECK(near_(e2[0], -40.f) && near_(e2[1], 0.f) && near_(e2[2], 10.f));
    // a bridge: one that stands comes down to open; one that lies goes up to close, its far end above its hinge
    m = {}, m.cls = OSK_PROP_BRIDGE;
    const f32 up0[3] = {-50, -5, 0}, up1[3] = {50, 5, 300}, ly0[3] = {-50, -300, -5}, ly1[3] = {50, 0, 5};
    osk_prop_motion_fit(&m, up0, up1);
    CHECK(osk_prop_motion_target(&m, "open", 0, &to) && to == 1.f && osk_prop_motion_at(&m, 1.f, o));
    const f32 top[3] = {0, 0, 300};
    osk_m34_point(o, top, e2);
    CHECK(near_(e2[2], 0.f, 6.f) && near_(std::fabs(e2[1]), 300.f, 6.f));
    m = {}, m.cls = OSK_PROP_BRIDGE;
    osk_prop_motion_fit(&m, ly0, ly1);
    CHECK(osk_prop_motion_target(&m, "lower", 0, &to) && to == 0.f && osk_prop_motion_target(&m, "close", 0, &to) && to == 1.f);
    const f32 end[3] = {0, -300, -5};
    CHECK(osk_prop_motion_at(&m, 1.f, o));
    osk_m34_point(o, end, e2);
    CHECK(near_(e2[2], 295.f));
    CHECK(osk_prop_class_of("Architecture\\NordicPuzzlePillar01.nif") == OSK_PROP_PILLAR && osk_prop_class_of("GateLever02") == OSK_PROP_LEVER &&
          osk_prop_class_of("ImpPortcullis") == OSK_PROP_SLIDE && osk_prop_class_of("Rock") == OSK_PROP_AUTO);

    // payloads: names, text, sampling; every truncation and every corrupted word is refused or harmless
    const OskPropAnimHeader *h = osk_prop_anim_bind(g_clip.data(), (u32)g_clip.size());
    CHECK(h != nullptr);
    if (!h) return;
    const OskPropSeq *s = osk_prop_anim_find(h, "OPEN");
    CHECK(s && s == osk_prop_anim_find(h, "pull") && osk_prop_anim_find(h, "reset") == osk_prop_anim_find(h, "close"));
    CHECK(!osk_prop_anim_find(h, "stage1") && !osk_prop_anim_find(h, "xyzzy") && osk_prop_anim_find(h, "deactivate") == osk_prop_anim_find(h, "close"));
    CHECK(osk_prop_anim_sample(h, osk_prop_anim_tracks(h, s), 0.5f, o) && near_(o[11], 60.f));
    CHECK(osk_prop_anim_sample(h, osk_prop_anim_tracks(h, s), 9.f, o) && near_(o[11], 120.f));
    for (u32 n = 0; n < g_clip.size(); n++) {
        std::vector<u8> cut(g_clip.begin(), g_clip.begin() + n);
        CHECK(!osk_prop_anim_bind(cut.data(), n));
    }
    for (size_t w = 0; w + 4 <= g_clip.size(); w += 4)
        for (u32 bad : {0xFFFFFFFFu, 0x7FC00000u, 0x40000001u}) {
            std::vector<u8> c = g_clip;
            std::memcpy(c.data() + w, &bad, 4);
            const OskPropAnimHeader *q = osk_prop_anim_bind(c.data(), (u32)c.size());
            const OskPropSeq *a = q ? osk_prop_anim_find(q, "open") : nullptr;
            for (u32 i = 0; a && i < a->track_count; i++) osk_prop_anim_sample(q, osk_prop_anim_tracks(q, a) + i, 0.4f, o);
            for (u32 i = 0; a && i < a->text_count; i++) CHECK(std::strlen(osk_prop_anim_name(q, osk_prop_anim_text(q, a)[i].name)) < 64);
        }

    // a doors.osk row as a payload: "open" runs its keys, for a model that lies open the other way round
    static OskRecDoorAnim a;
    static f32 k[1][OSK_DOOR_KEYS][7];
    a.parts = 1, a.open_s = 2.f, a.close_s = 1.f, a.flags = OSK_DOORF_SCRIPTED;
    a.part[0].mesh[0] = 5, a.frame[0] = 6, a.frame_sphere[3] = 10.f;
    for (int i = 0; i < OSK_DOOR_KEYS; i++) k[0][i][2] = 10.f * (f32)i, k[0][i][6] = 1.f;
    for (int rev = 0; rev < 2; rev++) {
        a.flags = rev ? OSK_DOORF_SCRIPTED | OSK_DOORF_REVERSED : 0;
        std::vector<u8> b(osk_prop_anim_from_door(nullptr, 0, &a, k));
        CHECK(!osk_prop_anim_from_door(b.data(), (u32)b.size() - 1, &a, k) && osk_prop_anim_from_door(b.data(), (u32)b.size(), &a, k) == b.size());
        h = osk_prop_anim_bind(b.data(), (u32)b.size());
        s = h ? osk_prop_anim_find(h, "open") : nullptr;
        CHECK(s && s->track_count == 2 && s->duration == 2.f);
        if (!s) continue;
        const OskPropTrack *t = osk_prop_anim_tracks(h, s);
        CHECK((t[0].flags & OSK_PROP_TRACK_PASSABLE) == (rev ? 0u : 1u) && t[1].key_count == 0);
        CHECK(osk_prop_anim_sample(h, t, 2.f, o) == !rev && near_(o[11], rev ? 0.f : 80.f));
        s = osk_prop_anim_find(h, "close");
        CHECK(osk_prop_anim_sample(h, osk_prop_anim_tracks(h, s), 1.f, o) == rev && near_(o[11], rev ? 80.f : 0.f));
    }
}

static const OskWorldCell *cell() {
    const OskWorldCell *c = nullptr;
    return osk_world_ready_cells(&c, 1) ? c : nullptr;
}
static bool pick(f32 x, f32 z, u32 mask, OskWorldPickHit *h, f32 y = -1000.f, f32 reach = 2000.f) {
    const f32 o[3] = {x, y, z}, d[3] = {0, 3.f, 0}; // not a unit vector
    return osk_world_pick_ref(o, d, reach, mask, h) != 0;
}

// A lever of a Havok graph: only its handle moves (osk_prop_havok_parts), in the graph's time and with the graph's events.
static void lever_parts() {
    alignas(4) static u8 graph[16384], parts[1024], out[65536];
    const u32 gn = osk_prop_havok_build("meshes/clutter/levers/ruinslever01.hkx", 0, graph, sizeof graph);
    CHECK(gn > 0);
    if (!gn) return;
    const auto *g = (const OskPropAnimHeader *)graph;
    const auto *gs = (const OskPropSeq *)(graph + g->seq_offset);
    u32 push = 0;
    while (push < g->seq_count && strcasecmp((const char *)graph + g->names_offset + gs[push].name, "FullPush")) push++;
    CHECK(push < g->seq_count);
    auto *p = (OskPropAnimHeader *)parts; // one clip, half as long as the graph has it: the handle turns, the block stands
    *p = OskPropAnimHeader{OSK_PROP_ANIM_MAGIC, OSK_PROP_ANIM_VERSION, 0, 0, 1, sizeof *p, 2, 0, 2, 0, 0, 0, 12, 0};
    p->track_offset = p->seq_offset + sizeof(OskPropSeq), p->key_offset = p->track_offset + 2 * sizeof(OskPropTrack);
    p->text_offset = p->names_offset = p->key_offset + 2 * sizeof(OskPropKey), p->total_size = p->names_offset + p->names_size;
    const f32 dur = gs[push].duration;
    *(OskPropSeq *)(parts + p->seq_offset) = OskPropSeq{1, dur * .5f, 0, 2, 0, 0, 0};
    auto *t = (OskPropTrack *)(parts + p->track_offset);
    t[0] = OskPropTrack{{7, 8}, {0, 0, 0, 9}, 0, 2, 0}, t[1] = OskPropTrack{{5, 6}, {0, 0, 0, 9}, 2, 0, 0};
    auto *k = (OskPropKey *)(parts + p->key_offset);
    k[0] = OskPropKey{0, {0, 0, 0}, {0, 0, 0, 1}, 1}, k[1] = OskPropKey{dur * .5f, {0, 0, 0}, {.6f, 0, 0, .8f}, 1};
    std::memcpy(parts + p->names_offset, "\0fullpush", 10);

    const u32 n = osk_prop_havok_parts(graph, parts, p->total_size, nullptr, 0);
    CHECK(n > 0 && n <= sizeof out && osk_prop_havok_parts(graph, parts, p->total_size, out, n) == n);
    const auto *o = (const OskPropAnimHeader *)out;
    const auto *os = (const OskPropSeq *)(out + o->seq_offset);
    const auto *ot = (const OskPropTrack *)(out + o->track_offset);
    const auto *ok = (const OskPropKey *)(out + o->key_offset);
    CHECK(o->total_size == n && o->seq_count == g->seq_count && o->text_count == g->text_count && o->track_count == 2 * g->seq_count);
    CHECK(!std::memcmp(out + o->text_offset, graph + g->text_offset, g->text_count * sizeof(OskPropTextKey)));
    for (u32 i = 0; i < o->seq_count; i++) {
        const OskPropTrack *a = ot + os[i].track_first;
        CHECK(os[i].track_count == 2 && os[i].duration == gs[i].duration && a[0].mesh[0] == 7 && a[1].mesh[0] == 5 && a[1].key_count == 0);
        CHECK_EQ(a[0].key_count, i == push ? 2u : 0u);
        if (i == push) CHECK(std::fabs(ok[a[0].key_first + 1].t - dur) < 1e-4f && ok[a[0].key_first + 1].rot[0] == .6f);
    }
    CHECK_EQ(osk_prop_havok_parts(graph, parts, p->total_size, out, n - 1), 0u); // no room
    t[0].key_count = 9;
    CHECK_EQ(osk_prop_havok_parts(graph, parts, p->total_size, nullptr, 0), 0u); // keys past the end
    // data without its parts: the lever stands, and still says what it did
    osk_prop_havok_whole(graph, "meshes/clutter/levers/ruinslever01.hkx");
    const OskPropAnimHeader *w = osk_prop_anim_bind(graph, gn);
    const OskPropSeq *ws = w ? osk_prop_anim_find(w, "PullDown") : nullptr;
    f32 still[12];
    CHECK(ws && ws->duration > 0.f && ws->text_count > 0u);
    CHECK_EQ(osk_prop_anim_sample(w, osk_prop_anim_tracks(w, ws), ws->duration, still), 0);
}

// The rising floors of Nordic ruins (Angarvunde's opens the way down): each step and the way back from it, in the scripts' time.
static void nordic_floor() {
    alignas(4) static u8 graph[16384];
    const char *project = "meshes/traps/norplatformtrap/trapnorplatformstairs01.hkx";
    const u32 n = osk_prop_havok_build(project, 0, graph, sizeof graph);
    CHECK(n > 0 && osk_prop_havok_over(project)); // (its NIF has an old curve too, which is not this)
    const OskPropAnimHeader *h = n ? osk_prop_anim_bind(graph, n) : nullptr;
    CHECK(h != nullptr);
    for (const char *name : {"128Up", "256Up", "768Up", "128Dn", "768Dn"}) {
        const OskPropSeq *q = h ? osk_prop_anim_find(h, name) : nullptr;
        CHECK(q && q->duration == 1.f);
        const OskPropSeq *b = h ? osk_prop_anim_find(h, (std::string("Mid@") + name).c_str()) : nullptr;
        CHECK(b && b->duration == 5.f);
    }
}

// doors.osk 'PCLP', 'PNOD' and 'PGRF' of a standing stone: a clip with parts of its own is lit by them, one without has those of
// all clips; what the script's word starts, what follows, and where a save finds it.
static void clip_graph() {
    static const char pool[] = "\0Idle\0Play\0PlayAnim01\0End\0SoundPlay.Hum\0Lamp\0Other\0lastFrame\0Reset";
    auto str = [](const char *n) { for (u32 i = 1; i < sizeof pool; i += (u32)std::strlen(pool + i) + 1) if (!std::strcmp(pool + i, n)) return i; return 0u; };
    std::vector<u32> lists;
    auto put = [&](const void *p, size_t n) { const u32 at = (u32)lists.size(); lists.resize(at + n / 4); std::memcpy(&lists[at], p, n); return at; };
    const OskRecPropClip clips[3] = {{str("Idle"), .5f, 1.f, OSK_PROPC_LOOP, 0, 0, 0, 0}, {str("Play"), 3.f, 1.f, OSK_PROPC_CLAMP, 0, 0, 0, 0}, {str("Other"), 1.f, 1.f, OSK_PROPC_CLAMP, 0, 0, 0, 0}};
    const OskRecPropModel model = {OSK_PROPM_BEHAVIOR, put(clips, sizeof clips), 3, 0};
    const OskRecPropPart part[3] = {{{1, 0}, {0, 0, 0, 5}, 0, str("Play")}, {{2, 0}, {0, 0, 0, 5}, str("Lamp"), str("Play")}, {{3, 0}, {0, 0, 0, 5}, 0, 0}};
    PropClipSrc src{};
    src.model = &model, src.lists = lists.data(), src.list_count = (u32)lists.size(), src.pool = pool, src.pool_size = sizeof pool, src.part = part, src.parts = 3;
    std::vector<u8> b(prop_clip_build(&src, nullptr, 0));
    CHECK(!b.empty() && prop_clip_build(&src, b.data(), (u32)b.size()) == b.size() && !prop_clip_build(&src, b.data(), (u32)b.size() - 1));
    const OskPropAnimHeader *h = osk_prop_anim_bind(b.data(), (u32)b.size());
    const OskPropSeq *play = h ? osk_prop_anim_find(h, "Play") : nullptr, *other = h ? osk_prop_anim_find(h, "Other") : nullptr;
    CHECK(h && h->seq_count == 3 && play && other);
    if (!play || !other) return;
    const OskPropTrack *t = osk_prop_anim_tracks(h, play);
    CHECK(play->track_count == 2 && t[0].mesh[0] == 1 && t[1].mesh[0] == 2 && t[0].flags & t[1].flags & OSK_PROP_TRACK_LIT);
    t = osk_prop_anim_tracks(h, other);
    CHECK(other->track_count == 1 && t[0].mesh[0] == 3 && !(t[0].flags & OSK_PROP_TRACK_LIT));

    // states: 0 Idle (start), 1 Play, 2 Idle again until its end, 3 Other (heard from nowhere, over at its last frame)
    enum : u32 { ST = sizeof(OskRecPropState) / 4 };
    const OskRecPropState st[4] = {{str("Idle"), 0, OSK_PROPS_START, 4 * ST, 1}, {str("Play"), str("SoundPlay.Hum"), 0, 4 * ST + 2, 1}, {str("Idle"), 0, 0, 4 * ST + 4, 1}, {str("Other"), 0, 0, 4 * ST + 6, 2}};
    const OskRecPropTo to[5] = {{str("PlayAnim01"), 1}, {str("End"), 2}, {str("End"), 0}, {str("lastFrame"), 1}, {str("Reset"), 0}};
    std::vector<u32> g(sizeof st / 4 + sizeof to / 4);
    std::memcpy(g.data(), st, sizeof st), std::memcpy(g.data() + 4 * ST, to, sizeof to);
    PropGraph q;
    CHECK(prop_graph_bind(&q, g.data(), (u32)g.size(), pool, sizeof pool) && q.states == 4);
    CHECK(prop_graph_next(&q, prop_graph_at(&q, nullptr, "playanim01"), "playanim01") == 1);
    CHECK(prop_graph_knows(&q, "PLAYANIM01") && !prop_graph_knows(&q, "PlayAnim02"));
    CHECK(prop_graph_at(&q, "Play", "PlayAnim01") == 0 && prop_graph_at(&q, "Play", nullptr) == 1); // busy; it is the caller's to see that
    CHECK(prop_graph_ended(&q, 1) == 2 && prop_graph_ended(&q, 3) == 1 && prop_graph_ended(&q, 0) == -1);
    CHECK(prop_graph_at(&q, "Idle", "end") == 2 && prop_graph_at(&q, "Idle", "PlayAnim01") == 0);
    CHECK(prop_graph_rest(&q, "Play") == 0 && prop_graph_rest(&q, "PlayAnim01") == 0 && prop_graph_rest(&q, "Other") == 0 && prop_graph_rest(&q, "Nothing") == -1);
    for (size_t i = 0; i < g.size(); i++) // broken data is refused or harmless
        for (u32 bad : {0xFFFFFFFFu, 0x7FFFFFF0u, 5u, 0u}) {
            std::vector<u32> c = g;
            c[i] = bad;
            if (!prop_graph_bind(&q, c.data(), (u32)c.size(), pool, sizeof pool)) continue;
            for (const char *e : {"PlayAnim01", "End", "Play"}) (void)prop_graph_rest(&q, e), (void)prop_graph_next(&q, prop_graph_at(&q, "Idle", e), e);
        }
    for (u32 n = 0; n < g.size(); n++) CHECK(!prop_graph_bind(&q, g.data(), n, pool, sizeof pool));
}

// What Skyrim hides at first (the claw of a puzzle door, the mask of a bust) waits so, and stays hidden or seen as its clip ends.
static void hidden_waits() {
    alignas(4) static u8 graph[65536];
    for (const char *p : {"nordic/doors/animated/puzzledoor/puzzledoorkeyhole01.hkx", "clutter/dragonpriestmaskaltar/bust/x.hkx", "clutter/blackpool/blackpoolchamber/x.hkx",
                          "clutter/daedric/daedricreliquary/x.hkx", "sarcophagusboltlock/sarcophagusskulllock/x.hkx", "exterior/animated/norlabyrinthiandoor/x.hkx",
                          "animated/astrolabe/lexiconstand/x.hkx", "animated/blackreachlock/x.hkx", "animated/observatory/armillary/x.hkx",
                          "dwemer/levers/ruinslever02/x.hkx"}) {
        const std::string project = std::string("meshes/") + p;
        const u32 n = osk_prop_havok_build(project.c_str(), 0, graph, sizeof graph);
        const OskPropAnimHeader *h = n ? osk_prop_anim_bind(graph, n) : nullptr;
        const OskPropSeq *q = h ? osk_prop_anim_find(h, OSK_PROP_REST) : nullptr;
        if (!q || strcasecmp(osk_prop_anim_name(h, q->name), OSK_PROP_REST)) std::fprintf(stderr, "%s has nothing for how it waits\n", p), g_failures++;
    }
    for (const char *p : {"exterior/animated/norlabyrinthiandoor/", "astrolabe/lexiconstand/", "animated/blackreachlock/", "animated/rmsmdoor02/"}) CHECK(osk_prop_havok_over(p));

    // a key that hides holds until the next one, and nothing shrinks towards it
    const auto at = [](f32 t, f32 x, f32 scale) { OskPropKey k = key(t, x, 0); k.scale = scale; return k; };
    const std::vector<u8> b = make_clip({{"Use", 4.f, 0, {track(M_PART)}, {{at(0, 0, 0), at(1.f, 0, 1.f), at(3.f, 40.f, 0), at(4.f, 80.f, 0)}}, {}}});
    const OskPropAnimHeader *h = osk_prop_anim_bind(b.data(), (u32)b.size());
    CHECK(h != nullptr);
    if (!h) return;
    const OskPropTrack *t = osk_prop_anim_tracks(h, osk_prop_anim_find(h, "Use"));
    f32 m[12];
    CHECK(osk_prop_anim_sample(h, t, 0.f, m) == -1 && osk_prop_anim_sample(h, t, .99f, m) == -1 && m[0] == 0.f && m[10] == 0.f);
    CHECK(osk_prop_anim_sample(h, t, 1.f, m) == 0 && osk_prop_anim_sample(h, t, 2.f, m) == 1 && near_(m[3], 20.f) && near_(m[0], 1.f, 1e-4f));
    CHECK(osk_prop_anim_sample(h, t, 3.f, m) == -1 && osk_prop_anim_sample(h, t, 9.f, m) == -1);

    // a clip of a NIF that takes something for good says when: there until then, though its node also moves or stands
    static const char pool[] = "\0Take\0Razor";
    std::vector<u32> lists;
    auto put = [&](const void *p, size_t n) { const u32 o = (u32)lists.size(); lists.resize(o + n / 4); std::memcpy(&lists[o], p, n); return o; };
    OskRecPropNode node{};
    node.name = 6, node.flags = OSK_PROPN_STILL | OSK_PROPN_VISIBILITY | OSK_PROPN_SHOWN_FIRST | 16384u << OSK_PROPN_WHEN;
    for (auto &k : node.key) k[6] = 1.f;
    OskRecPropClip clip{1, 4.f, 1.f, OSK_PROPC_CLAMP, 0, 1, 0, 0};
    clip.nodes = put(&node, sizeof node);
    const OskRecPropModel model = {OSK_PROPM_BEHAVIOR, put(&clip, sizeof clip), 1, 0};
    const OskRecPropPart part = {{1, 0}, {0, 0, 0, 5}, 6, 0};
    PropClipSrc src{};
    src.model = &model, src.lists = lists.data(), src.list_count = (u32)lists.size(), src.pool = pool, src.pool_size = sizeof pool, src.part = &part, src.parts = 1;
    std::vector<u8> c(prop_clip_build(&src, nullptr, 0));
    CHECK(!c.empty() && prop_clip_build(&src, c.data(), (u32)c.size()) == c.size());
    h = osk_prop_anim_bind(c.data(), (u32)c.size());
    const OskPropSeq *q = h ? osk_prop_anim_find(h, "Take") : nullptr;
    CHECK(q && q->track_count == 1);
    if (!q) return;
    CHECK(osk_prop_anim_sample(h, osk_prop_anim_tracks(h, q), .9f, m) >= 0 && osk_prop_anim_sample(h, osk_prop_anim_tracks(h, q), 1.1f, m) == -1 && osk_prop_anim_sample(h, osk_prop_anim_tracks(h, q), 4.f, m) == -1);
}

int main() {
    lever_parts();
    hidden_waits();
    nordic_floor();
    clip_graph();
    g_clip = make_clip({{"Open", 1.f, 0, {track(M_PART), track(M_FRAME)}, {{key(0, 0, 0), key(1.f, 0, 120.f)}, {}}, {{0.f, "start"}, {0.25f, "Sound: Creak"}, {0.5f, "Opened"}, {1.f, "end"}}},
                        {"Close", 0.5f, 0, {track(M_PART), track(M_FRAME)}, {{key(0, 0, 120.f), key(0.5f, 0, 0)}, {}}, {}},
                        {"Idle", 0.25f, OSK_PROP_SEQ_LOOP, {track(0)}, {{key(0, 0, 0), key(0.125f, 20.f, 0), key(0.25f, 0, 0)}}, {{0.125f, "tick"}}},
                        {"Glow", 1.f, 0, {track(M_GLOW1, OSK_PROP_TRACK_LIT)}, {{}}, {}}, {"Fade", 1.f, 0, {track(M_GLOW2, OSK_PROP_TRACK_LIT)}, {{}}, {}}});
    test_clip();

    // ---- pak: two rooms and a one-cell land with a static batch ----
    const std::string path = test_tmp_path("props.osk");
    {
        osk::PakWriter w;
        w.open(path);
        const std::vector<TestMaterial> mat(1);
        for (u64 k : {M_BOX, M_PART, M_FRAME, M_TRACK, M_BUSH, M_BATCH, M_BROKEN, M_GLOW1, M_GLOW2, M_CLAW}) { auto m = make_mesh(mat, 0, H); w.add(k, OSK_ASSET_MESH, m.data(), m.size()); }
        std::vector<TestRef> r(NREF);
        for (int i = 0; i < NREF; i++) r[i] = {M_BOX, X(i), 0.f, 0.f, 87.f, OSK_REFF_ACTIVATOR};
        r[DOOR].flags = OSK_REFF_DOOR, r[WALL].flags = 0, r[TGATE].mesh_key = M_TRACK, r[BUSH].mesh_key = M_BUSH, r[BUSH].flags = OSK_REFF_FLORA;
        r[OFF].flags = OSK_REFF_ACTIVATOR | OSK_REFF_DISABLED, r[CART].flags = OSK_REFF_PERSISTENT;
        r[FAR_GATE].flags = OSK_REFF_ACTIVATOR;
        auto c = make_cell(0, 0, 0, r, 0, OSK_CELLF_INTERIOR, ROOM);
        OskCellRef *refs = (OskCellRef *)(c.data() + ((OskCellHeader *)c.data())->ref_offset);
        { // FAR_GATE: turned a quarter and half as large again
            const f32 pos[3] = {X(FAR_GATE), 0, 0}, q[4] = {0, 0, std::sqrt(0.5f), std::sqrt(0.5f)};
            osk_m34_from_quat(q, pos, 1.5f, refs[FAR_GATE].world);
            refs[FAR_GATE].scale = 1.5f, refs[FAR_GATE].sphere[3] *= 1.5f;
        }
        w.add(osk_synth_key(OSK_ASSET_CELL, 0, ROOM, 0), OSK_ASSET_CELL, c.data(), c.size());
        auto c2 = make_cell(0, 0, 0, std::vector<TestRef>(CROWD, {M_BOX, 0, 0, 0, 87.f}), 0, OSK_CELLF_INTERIOR, ROOM2);
        OskCellRef *r2 = (OskCellRef *)(c2.data() + ((OskCellHeader *)c2.data())->ref_offset);
        for (u32 i = 0; i < CROWD; i++) r2[i].form_id = 0x9000 + i;
        w.add(osk_synth_key(OSK_ASSET_CELL, 0, ROOM2, 0), OSK_ASSET_CELL, c2.data(), c2.size());

        std::vector<TestRef> lr = {{M_BOX, 300, 900, 0, 87.f, OSK_REFF_BATCHED}, {M_BOX, 900, 900, 0, 87.f, OSK_REFF_BATCHED}};
        auto lc = make_cell(LAND, 0, 0, lr, 0, OSK_CELLF_EXTERIOR);
        pad16(lc);
        OskCellBatchTable bt{OSK_CELL_BATCH_MAGIC, 1, 0, 2};
        OskCellBatch cb{};
        cb.mesh_key = M_BATCH, cb.ref_count = 2, cb.world[0] = cb.world[5] = cb.world[10] = 1.f, cb.world[3] = 600, cb.world[7] = 900;
        cb.sphere[0] = 600, cb.sphere[1] = 900, cb.sphere[3] = 500;
        const u32 at = (u32)lc.size();
        bt.ref_offset = at + sizeof bt + sizeof cb;
        lc.insert(lc.end(), (u8 *)&bt, (u8 *)(&bt + 1)), lc.insert(lc.end(), (u8 *)&cb, (u8 *)(&cb + 1));
        for (u8 b : {0, 0, 1, 0}) lc.push_back(b);
        ((u32 *)(void *)lc.data())[OSK_CELL_BATCH_WORD] = at;
        w.add(osk_synth_key(OSK_ASSET_CELL, LAND, 0, 0), OSK_ASSET_CELL, lc.data(), lc.size());
        OskWorldHeader h{};
        OskWorldCellEntry ce{0, 0, OSK_CELLF_EXTERIOR, 2, -100, 400};
        h.magic = OSK_WORLD_MAGIC, h.version = OSK_WORLD_VERSION, h.world_form_id = LAND, h.cell_count = 1, h.cell_offset = 96;
        h.lod_offset = 112;
        std::vector<u8> b(112);
        std::memcpy(b.data(), &h, sizeof h), std::memcpy(b.data() + 96, &ce, sizeof ce);
        w.add(osk_synth_key(OSK_ASSET_WORLD, LAND, 0, 0), OSK_ASSET_WORLD, b.data(), b.size(), "world");
        w.finish();
    }
    MockGpu gpu;
    OskResConfig rc;
    OskWorldConfig wc;
    osk_res_default_config(&rc);
    rc.gpu = &gpu.api;
    CHECK_EQ(osk_stream_init(nullptr), OSK_OK);
    CHECK(osk_pak_mount(path.c_str()) != nullptr);
    CHECK_EQ(osk_res_init(&rc), OSK_OK);
    osk_world_default_config(&wc);
    CHECK_EQ(osk_world_init(&wc), OSK_OK);
    g_list.items = g_items.data(), g_list.capacity = (u32)g_items.size();
    g_list.shadow_casters = g_cast.data(), g_list.shadow_caster_capacity = (u32)g_cast.size();
    build_shape();
    g_pc.col = g_col, g_pc.shape = shape_fn;
    osk_world_set_cell_listener(listener, nullptr);
    osk_world_prop_set_event_fn(on_event, &g_ev);
    osk_world_prop_set_clip_fn(clip_fn, nullptr);
    osk_world_prop_set_motion_fn(motion_fn, nullptr);
    osk_world_prop_col_bind(&g_pc);

    CHECK_EQ(osk_world_prop_play(form(GATE), "open", nullptr, 1, 0), OSK_PROP_PLAY_NONE); // nothing is loaded
    CHECK_EQ(osk_world_open_interior(ROOM), OSK_OK);
    settle();
    CHECK(cell() != nullptr);
    if (!cell()) return 1;
    statics_in(cell());
    const u32 all = instances(), cid = cell()->id;
    CHECK_EQ(all, NREF - 2); // not the bush, not the disabled one

    f32 m[12];
    OskWorldPropState st;
    { // 1. a gate slides up: each frame a step higher, the hole opens, "end" and the awaited event once; and down again
        CHECK(blocked(X(GATE)) && drawn_x(X(GATE)) == 1);
        CHECK_EQ(osk_world_prop_play(form(GATE), "open", "done", 1.f, 0), OSK_PROP_PLAY_MOTION);
        f32 z = -1.f;
        int frames = 0;
        const void *last = nullptr;
        for (; frames < 200 && !count(GATE, "open", "end"); frames++) {
            frame();
            CHECK(drawn_x(X(GATE), m) == 1);
            CHECK(m[11] > z);
            z = m[11];
            const void *now = nullptr;
            for (u32 i = 0; i < g_list.count; i++) if (std::fabs(g_list.items[i].world[3] - X(GATE)) < 1) now = g_list.items[i].world;
            CHECK(now != last); // the render thread still has the last build's
            last = now;
            CHECK(osk_world_ref_matrix(form(GATE), m) && near_(m[11], z));
            OskRayHit rh; // its collision is where it is drawn, every frame
            const f32 above[3] = {X(GATE), 0, 500}, dn[3] = {0, 0, -1};
            CHECK(osk_collision_raycast(g_col, above, dn, 1000.f, &rh) && near_(rh.point[2], z + H));
        }
        CHECK_EQ(frames, 64); // 2 s
        CHECK(near_(z, 100.f) && count(GATE, "open", "done") == 1 && g_ev.size() == 2 && g_ev[0].ev == "done");
        CHECK(!blocked(X(GATE)) && blocked(X(GATE), 60.f)); // it is up there now
        CHECK(osk_world_prop_owns_collision(cid, GATE) && instances() == all);
        run(0.5f);
        CHECK(drawn_x(X(GATE), m) == 1 && near_(m[11], 100.f) && g_ev.size() == 2 && !blocked(X(GATE)));
        CHECK(osk_world_prop_state(form(GATE), &st) && st.moved && !st.animating && near_(st.value, 1.f));
        CHECK_EQ(osk_world_prop_play(form(GATE), "Close", nullptr, 2.f, 0), OSK_PROP_PLAY_MOTION); // twice as fast
        run(0.5f);
        CHECK(drawn_x(X(GATE), m) == 1 && near_(m[11], 50.f));
        run(0.5f);
        CHECK(count(GATE, "Close", "end") == 1 && blocked(X(GATE)) && !blocked(X(GATE), 60.f));
        CHECK(drawn_x(X(GATE), m) == 1 && m[11] == 0.f && !osk_world_prop_owns_collision(cid, GATE) && instances() == all);
        CHECK(osk_world_prop_state(form(GATE), &st) && !st.moved);
    }
    { // 1b. mutation: without its collider the same open gate does block, so the checks above can fail
        osk_world_prop_set_collider(nullptr);
        osk_world_prop_play(form(GATE), "open", nullptr, 1, OSK_PROP_PLAYF_INSTANT);
        frame();
        CHECK(drawn_x(X(GATE), m) == 1 && near_(m[11], 100.f) && blocked(X(GATE)));
        osk_world_prop_col_bind(&g_pc); // and with it again it goes
        frame();
        CHECK(!blocked(X(GATE)));
        osk_world_prop_clear(form(GATE));
        CHECK(blocked(X(GATE)) && instances() == all);
        frame();
        CHECK(drawn_x(X(GATE), m) == 1 && m[11] == 0.f);
    }
    { // 2. a shape that still loads: the old collision stays until it is there
        g_pending = 1;
        osk_world_prop_play(form(GATE), "open", nullptr, 1, OSK_PROP_PLAYF_INSTANT);
        run(0.25f);
        CHECK(blocked(X(GATE)) && !osk_world_prop_owns_collision(cid, GATE));
        g_pending = 0;
        frame();
        CHECK(!blocked(X(GATE)) && instances() == all);
        osk_world_prop_clear(form(GATE));
    }
    { // 3. a door swings about its edge, one walks through while it is open; it can still be picked to shut it
        OskWorldPickHit h;
        g_ev.clear();
        CHECK(blocked(X(DOOR)) && pick(X(DOOR), 0, OSK_PICK_DOOR, &h) && h.exact);
        osk_world_prop_play(form(DOOR), "open", nullptr, 1.f, 0);
        run(1.f);
        CHECK(count(DOOR, "open", "end") == 1 && !blocked(X(DOOR)) && !blocked(X(DOOR) - 100.f) && osk_world_prop_owns_collision(cid, DOOR));
        CHECK(drawn_x(X(DOOR) - 100.f + 50.f, m) == 1 && near_(m[0], 0.f, 1e-3f) && near_(std::fabs(m[4]), 1.f, 1e-3f));
        CHECK(pick(m[3], 0, OSK_PICK_DOOR, &h) && h.ref_id == form(DOOR) && !h.exact);
        osk_world_prop_play(form(DOOR), "close", nullptr, 1.f, 0);
        run(1.f);
        CHECK(blocked(X(DOOR)) && instances() == all);
    }
    { // 4. a lever, a pillar; an animation nobody knows takes its time; a new one interrupts; a chain from the callback
        g_ev.clear();
        CHECK(osk_world_prop_play(form(LEVER), "pull", nullptr, 1, 0) == OSK_PROP_PLAY_MOTION && osk_world_prop_play(form(PILLAR), "rotate", nullptr, 1, 0) == OSK_PROP_PLAY_MOTION);
        run(0.5f);
        CHECK(drawn_x(X(LEVER), m) == 1 && m[10] < 0.99f && m[10] > 0.65f && drawn_x(X(PILLAR), m) == 1 && m[0] < 0.99f && m[0] > -0.5f);
        run(1.5f);
        CHECK(drawn_x(X(LEVER), m) == 1 && near_(m[10], std::cos(0.872665f), 1e-3f) && drawn_x(X(PILLAR), m) == 1 && near_(m[0], -0.5f, 1e-3f));
        osk_world_prop_play(form(PILLAR), "stage3", nullptr, 1, OSK_PROP_PLAYF_INSTANT);
        osk_world_prop_play(form(LEVER), "reset", nullptr, 1, OSK_PROP_PLAYF_INSTANT);
        frame();
        CHECK(osk_world_prop_state(form(PILLAR), &st) && !st.moved && osk_world_prop_state(form(LEVER), &st) && !st.moved);
        CHECK_EQ(osk_world_prop_play(form(WALL), "xyzzy", "done", 1, 0), OSK_PROP_PLAY_TIMED);
        run(1.f);
        CHECK(count(WALL, "xyzzy", "done") == 1 && count(WALL, "xyzzy", "end") == 1 && drawn_x(X(WALL), m) == 1 && m[11] == 0.f && blocked(X(WALL)));
        g_ev.clear();
        osk_world_prop_play(form(GATE), "open", "done", 1, 0);
        run(0.5f);
        g_chain = form(GATE);
        osk_world_prop_play(form(GATE), "open", "done", 4, 0);
        CHECK(g_ev.empty()); // told at the next step, not from inside the call
        run(6.f);
        CHECK(count(GATE, "open", "interrupted") == 1 && count(GATE, "open", "done") == 1 && count(GATE, "close", "end") == 1 && blocked(X(GATE)));
    }
    { // 5. the model's own keys: its parts instead of the mesh, text keys in order, each part's collision
        g_ev.clear();
        CHECK_EQ(osk_world_prop_play(form(TGATE), "stage7", nullptr, 1, 0), OSK_PROP_PLAY_NONE);
        CHECK_EQ(osk_world_prop_play(form(TGATE), "open", "opened", 1, 0), OSK_PROP_PLAY_TRACK);
        for (int i = 0; i < 500; i++) { // its parts load
            frame(i < 3 ? DT : 0.f);
            CHECK(drawn_x(X(TGATE)) >= 1); // never nothing
            if (drawn_x(X(TGATE)) == 2) break;
        }
        CHECK_EQ(drawn_x(X(TGATE)), 2);
        run(1.f);
        CHECK_EQ(drawn_x(X(TGATE)), 2);
        f32 top = 0;
        for (u32 i = 0; i < g_list.count; i++) if (std::fabs(g_list.items[i].world[3] - X(TGATE)) < 1) top = std::max(top, g_list.items[i].world[11]);
        CHECK(near_(top, 120.f) && g_ev.size() == 3 && g_ev[0].ev == "Sound: Creak" && g_ev[1].ev == "Opened" && g_ev[2].ev == "end");
        CHECK(blocked(X(TGATE)) && blocked(X(TGATE), 80.f) && instances() == all + 1); // the frame, the leaf above
        osk_world_prop_play(form(TGATE), "close", nullptr, 1, 0);
        run(0.5f);
        CHECK(drawn_x(X(TGATE)) == 1 && blocked(X(TGATE)) && !blocked(X(TGATE), 80.f) && instances() == all);
        g_ev.clear();
        osk_world_prop_play(form(TGATE), "idle", "end", 1, 0);
        run(1.f);
        CHECK(count(TGATE, "idle", "tick") == 4 && count(TGATE, "idle", "end") == 0 && osk_world_prop_state(form(TGATE), &st) && st.animating);
        osk_world_prop_clear(form(TGATE));
    }
    { // 5b. a clip that only changes the light: drawn with its own mesh on the clip's clock; the last look stays until the next is in
        const OskResMesh h1 = osk_res_mesh_acquire(M_GLOW1, 1.f), hb = osk_res_mesh_acquire(M_TRACK, 1.f);
        settle();
        const OskGpuMesh g1 = osk_res_mesh_gpu(h1), gb = osk_res_mesh_gpu(hb);
        OskWorldPropClock ck[4];
        CHECK(g1 && gb && drawn_mesh_x(X(TGATE), gb) == 1 && osk_world_prop_clocks(ck, 4) == 0);
        CHECK_EQ(osk_world_prop_play(form(TGATE), "glow", nullptr, 1, 0), OSK_PROP_PLAY_TRACK);
        run(.5f);
        CHECK(drawn_x(X(TGATE), m) == 1 && drawn_mesh_x(X(TGATE), g1) == 1 && m[11] == 0.f);
        CHECK(osk_world_prop_clocks(ck, 4) == 1 && ck[0].mesh == g1 && near_(ck[0].seconds, .5f, 2 * DT));
        run(1.f);
        CHECK(drawn_mesh_x(X(TGATE), g1) == 1 && osk_world_prop_clocks(ck, 4) == 1 && near_(ck[0].seconds, 1.f, 1e-3f)); // over: it stands so
        osk_res_release(h1);
        osk_world_prop_play(form(TGATE), "fade", nullptr, 1, 0);
        int old = 0, now = 0;
        for (int i = 0; i < 500 && !now; i++) {
            frame(0.f);
            CHECK(drawn_x(X(TGATE)) == 1 && drawn_mesh_x(X(TGATE), gb) == 0); // never both, never as placed
            if (drawn_mesh_x(X(TGATE), g1)) { old++; CHECK(osk_world_prop_clocks(ck, 4) == 1 && near_(ck[0].seconds, 1.f, 1e-3f)); }
            else now = 1;
        }
        CHECK(old > 0 && now);
        osk_world_prop_clear(form(TGATE));
        frame();
        CHECK(drawn_mesh_x(X(TGATE), gb) == 1 && osk_world_prop_clocks(ck, 4) == 0);
        osk_res_release(hb);
    }
    { // 5c. a keyhole without its claw: never seen, bumped into or picked before the claw goes in, not even while its parts load
        const auto hid = [](f32 t, f32 z, f32 scale) { OskPropKey k = key(t, 0, z); k.scale = scale; return k; };
        g_hole = make_clip({{OSK_PROP_REST, 0.f, 0, {track(M_FRAME), track(M_CLAW)}, {{}, {hid(0, 120.f, 0)}}, {}},
                            {"Use", 1.f, 0, {track(M_FRAME), track(M_CLAW)}, {{}, {hid(0, 120.f, 0), hid(.25f, 120.f, 1.f), hid(.75f, 120.f, 0)}}, {}}});
        g_hole_ref = cell()->refs[WALL].base_form_id;
        for (u32 i = 0; i < cell()->ref_count; i++) if (i != (u32)WALL && cell()->refs[i].base_form_id == g_hole_ref) g_hole_ref = 0;
        if (!g_hole_ref) const_cast<OskCellRef *>(cell()->refs)[WALL].base_form_id = g_hole_ref = 0x7E57u;
        osk_world_prop_clear(form(WALL));
        const OskResMesh hb = osk_res_mesh_acquire(M_BOX, 1.f);
        settle();
        const OskGpuMesh whole = osk_res_mesh_gpu(hb);
        const u32 before = instances();
        CHECK(whole && drawn_mesh_x(X(WALL), whole) == 1);
        CHECK_EQ(osk_world_prop_play(form(WALL), OSK_PROP_REST, nullptr, 1, OSK_PROP_PLAYF_INSTANT), OSK_PROP_PLAY_TRACK);
        int late = 0;
        for (int i = 0; i < 500 && drawn_x(X(WALL)) != 1 + (i == 0) * 9; i++) { // its parts load
            frame(0.f);
            CHECK(drawn_mesh_x(X(WALL), whole) == 0 && drawn_x(X(WALL)) <= 1);
            late += !drawn_x(X(WALL));
        }
        CHECK(late > 0);
        run(.25f);
        CHECK(drawn_x(X(WALL)) == 1 && instances() == before && blocked(X(WALL)) && !blocked(X(WALL), 80.f));
        osk_world_prop_play(form(WALL), "use", nullptr, 1, 0);
        run(.5f);
        CHECK(drawn_x(X(WALL)) == 2 && blocked(X(WALL), 80.f) && instances() == before + 1); // it is in
        run(1.f);
        CHECK(drawn_x(X(WALL)) == 1 && !blocked(X(WALL), 80.f) && instances() == before); // and out again, for good
        osk_world_prop_clear(form(WALL));
        frame();
        CHECK(drawn_mesh_x(X(WALL), whole) == 1 && instances() == before);
        osk_res_release(hb);
        g_hole_ref = 0;
    }
    { // 6. TranslateTo: a straight line at its speed, turned on the way, collision with it, once there one event
        g_ev.clear();
        const f32 to[3] = {X(FAR_GATE), 0.f, 200.f}, rot[3] = {0, 0, 0};
        f32 w0[12];
        CHECK(osk_world_ref_matrix(form(FAR_GATE), w0) && blocked(X(FAR_GATE)));
        CHECK(osk_world_ref_translate_to(form(FAR_GATE), to, rot, 100.f, 0.f) && !osk_world_ref_translate_to(0x7777, to, rot, 100.f, 0.f));
        f32 z = 0;
        for (int i = 0; i < 32; i++) {
            frame();
            CHECK(drawn_x(X(FAR_GATE), m) == 1 && near_(m[11] - z, 100.f * DT, 0.01f));
            z = m[11];
        }
        CHECK(near_(z, 100.f) && near_(m[0], 1.5f * std::sqrt(0.5f), 1e-3f) && g_ev.empty() && blocked(X(FAR_GATE), 100.f));
        CHECK(osk_world_prop_state(form(FAR_GATE), &st) && st.translating);
        run(1.f);
        CHECK(count(FAR_GATE, "TranslateTo", "OnTranslationComplete") == 1 && g_ev.size() == 1);
        CHECK(drawn_x(X(FAR_GATE), m) == 1 && near_(m[11], 200.f) && near_(m[0], 1.5f, 1e-3f) && near_(m[1], 0.f, 1e-3f));
        CHECK(!blocked(X(FAR_GATE)) && blocked(X(FAR_GATE), 200.f) && instances() == all);
        // turning slower than it moves: as long as the turn takes; stopped half way it stays there
        const f32 back[3] = {X(FAR_GATE), 0.f, 0.f}, quarter[3] = {0, 0, 1.5707963f};
        g_ev.clear();
        osk_world_ref_translate_to(form(FAR_GATE), back, quarter, 1000.f, 0.78539816f);
        run(1.f);
        CHECK(osk_world_ref_stop_translation(form(FAR_GATE)) && !osk_world_ref_stop_translation(form(FAR_GATE)));
        run(1.f);
        CHECK(count(FAR_GATE, "TranslateTo", "OnTranslationFailed") == 1 && g_ev.size() == 1);
        CHECK(drawn_x(X(FAR_GATE), m) == 1 && near_(m[11], 100.f, 0.5f) && blocked(X(FAR_GATE), 100.f));
        // an animation on top of where it was taken; scale goes along (100 units of a mesh 1.5 times as large)
        osk_world_ref_translate_to(form(FAR_GATE), to, nullptr, 0.f, 0.f);
        osk_world_prop_play(form(FAR_GATE), "open", nullptr, 1, OSK_PROP_PLAYF_INSTANT);
        frame();
        CHECK(drawn_x(X(FAR_GATE), m) == 1 && near_(m[11], 350.f, 0.5f));
    }
    { // 7. the state outlives the cell; what moves when it goes is finished, its events come
        osk_world_prop_play(form(GATE), "open", nullptr, 1, OSK_PROP_PLAYF_INSTANT);
        frame();
        g_ev.clear();
        osk_world_prop_play(form(DOOR), "open", "done", 1, 0);
        frame();
        CHECK_EQ(osk_world_open_interior(ROOM2), OSK_OK);
        settle();
        CHECK(count(DOOR, "open", "done") == 1 && count(DOOR, "open", "end") == 1 && instances() == 0);
        CHECK_EQ(osk_world_prop_play(form(GATE), "close", nullptr, 1, 0), OSK_PROP_PLAY_NONE);
        CHECK_EQ(osk_world_open_interior(ROOM), OSK_OK);
        settle();
        statics_in(cell());
        frame();
        CHECK(drawn_x(X(GATE), m) == 1 && near_(m[11], 100.f) && !blocked(X(GATE)) && !blocked(X(DOOR)));
        CHECK(drawn_x(X(FAR_GATE), m) == 1 && near_(m[11], 350.f, 0.5f) && instances() == all - 1);
        osk_world_prop_clear_all();
        frame();
        CHECK(blocked(X(GATE)) && blocked(X(DOOR)) && instances() == all && drawn_x(X(FAR_GATE), m) == 1 && m[11] == 0.f);
    }
    { // 7b. what hangs on a machine goes with it, and what hangs on that; it comes back with its cell, and home when that does
        static const OskWorldPropAttach hung[] = {{form(WALL), form(GATE)}, {form(CART), form(WALL)}, {form(LEVER), form(PILLAR)}, {0x99999, form(GATE)}};
        osk_world_prop_set_attached(hung, 4);
        osk_world_prop_play(form(GATE), "open", nullptr, 1, 0);
        run(1.f);
        CHECK(drawn_x(X(GATE), m) == 1);
        const f32 z = m[11];
        CHECK(z > 10.f && z < 90.f && drawn_x(X(WALL), m) == 1 && near_(m[11], z) && osk_world_ref_matrix(form(CART), m) && near_(m[11], z));
        run(1.5f);
        CHECK(drawn_x(X(WALL), m) == 1 && near_(m[11], 100.f) && !blocked(X(WALL)) && blocked(X(WALL), 60.f));
        // it can move by itself too: on top of that
        CHECK(osk_world_prop_play(form(WALL), "open", nullptr, 1, OSK_PROP_PLAYF_INSTANT) != OSK_PROP_PLAY_NONE);
        CHECK_EQ(osk_world_open_interior(ROOM2), OSK_OK);
        settle();
        CHECK_EQ(osk_world_open_interior(ROOM), OSK_OK);
        settle();
        statics_in(cell());
        frame();
        CHECK(osk_world_ref_matrix(form(CART), m) && near_(m[11], 200.f) && osk_world_ref_matrix(form(WALL), m) && near_(m[11], 200.f) && !blocked(X(WALL)));
        osk_world_prop_play(form(WALL), "close", nullptr, 1, OSK_PROP_PLAYF_INSTANT);
        frame();
        CHECK(osk_world_ref_matrix(form(CART), m) && near_(m[11], 100.f));
        // a third of a turn about the pillar: the lever, 300 units from it, goes round
        osk_world_prop_play(form(PILLAR), "rotate", nullptr, 1, OSK_PROP_PLAYF_INSTANT);
        frame();
        CHECK(osk_world_ref_matrix(form(PILLAR), m) && near_(m[0], -0.5f, 1e-3f));
        const f32 way = X(LEVER) - X(PILLAR), c = m[0], s = m[4];
        CHECK(osk_world_ref_matrix(form(LEVER), m) && near_(m[3], X(PILLAR) + way * c) && near_(m[7], way * s) && near_(m[0], c, 1e-3f) && !blocked(X(LEVER)));
        osk_world_prop_play(form(PILLAR), "stage3", nullptr, 1, OSK_PROP_PLAYF_INSTANT);
        osk_world_prop_play(form(GATE), "close", nullptr, 1, 0);
        run(2.5f);
        CHECK(blocked(X(WALL)) && blocked(X(LEVER)) && instances() == all && !osk_world_prop_owns_collision(cid, WALL));
        osk_world_prop_set_attached(nullptr, 0);
        osk_world_prop_clear_all();
        frame();
    }
    { // 8. picking
        OskWorldPickHit h;
        CHECK(pick(X(LEVER) + 20, 10, OSK_PICK_ACTI, &h) && h.ref_id == form(LEVER) && h.ref_index == LEVER && h.cell_id == cid && h.exact);
        CHECK(near_(h.dist, 950.f) && near_(h.pos[1], -50.f) && near_(h.normal[1], -1.f) && h.kind == OSK_PICK_ACTI && h.ref == &cell()->refs[LEVER]);
        CHECK(!pick(X(LEVER), 0, OSK_PICK_DOOR, &h) && !pick(X(LEVER) + 60, 0, OSK_PICK_ANY, &h)); // not that kind; past its side
        CHECK(!pick(X(LEVER), 0, OSK_PICK_ANY, &h, -1000.f, 940.f) && pick(X(LEVER), 0, OSK_PICK_ANY, &h, -1000.f, 960.f));
        CHECK(!pick(X(LEVER), 0, OSK_PICK_ANY, &h, 100.f)); // behind one
        CHECK(!pick(X(OFF), 0, OSK_PICK_ANY, &h)); // disabled
        // no collision: its box, not its sphere
        CHECK(pick(X(BUSH), 0, OSK_PICK_FLOR, &h) && !h.exact && near_(h.dist, 950.f) && near_(h.normal[1], -1.f) && !pick(X(BUSH) + 60, 0, OSK_PICK_ANY, &h));
        // a wall between: from across the row, the first one only
        const f32 o[3] = {X(PILLAR) - 100.f, 0, 0}, d[3] = {1, 0, 0}, o2[3] = {X(PILLAR) + 100.f, 0, 0};
        CHECK(osk_world_pick_ref(o, d, 3000.f, OSK_PICK_ANY, &h) && h.ref_id == form(PILLAR));
        CHECK(osk_world_pick_ref(o2, d, 3000.f, OSK_PICK_OTHER, &h) && h.ref_id == form(WALL));
        CHECK(!osk_world_pick_ref(o2, d, 3000.f, OSK_PICK_ACTI | OSK_PICK_FLOR, &h)); // TGATE and the bush are behind it
        // the kinds a cell does not tell apart
        osk_world_pick_set_kind_fn([](void *, u32 base) -> u32 { return base == 0x3000 ? OSK_PICK_MSTT : 0; }, nullptr);
        CHECK(pick(X(WALL), 0, OSK_PICK_MSTT, &h) && h.kind == OSK_PICK_MSTT && !pick(X(WALL), 0, OSK_PICK_ACTI, &h));
        osk_world_pick_set_kind_fn([](void *, u32) -> u32 { return OSK_PICK_TACT; }, nullptr);
        CHECK(pick(X(WALL), 0, OSK_PICK_INTERACTIVE, &h) && h.kind == OSK_PICK_TACT);
        osk_world_pick_set_kind_fn(nullptr, nullptr);
        // where they are, not where they were
        const f32 to[3] = {X(LEVER), 0, 400};
        osk_world_ref_translate_to(form(LEVER), to, nullptr, 0, 0);
        osk_world_prop_play(form(TGATE), "open", nullptr, 1, OSK_PROP_PLAYF_INSTANT);
        const f32 up[3] = {X(BUSH), 0, 400};
        osk_world_ref_translate_to(form(BUSH), up, nullptr, 0, 0);
        frame();
        CHECK(!pick(X(LEVER), 0, OSK_PICK_ANY, &h) && pick(X(LEVER), 400, OSK_PICK_ANY, &h) && h.ref_id == form(LEVER) && h.exact);
        CHECK(!pick(X(BUSH), 0, OSK_PICK_ANY, &h) && pick(X(BUSH), 400, OSK_PICK_ANY, &h) && h.ref_id == form(BUSH) && !h.exact);
        CHECK(pick(X(TGATE), 120, OSK_PICK_ACTI, &h) && h.ref_id == form(TGATE) && h.exact);
        // moved by a script, thrown by the physics
        OskWorldMovedRef mr = {form(CART), {X(CART), 0, 300}, {0, 0, 0}};
        osk_world_set_moved_refs(&mr, 1);
        OskWorldPhysRef pr = {cid, WALL, {1, 0, 0, X(WALL), 0, 1, 0, 0, 0, 0, 1, 500}};
        osk_world_set_phys_refs(&pr, 1);
        osk_collision_remove_owner(g_col, cid, (cid << 16) | CART), osk_collision_remove_owner(g_col, cid, (cid << 16) | WALL);
        CHECK(pick(X(WALL), 500, OSK_PICK_OTHER, &h) && h.ref_id == form(WALL) && !pick(X(WALL), 0, OSK_PICK_ANY, &h));
        osk_world_prop_set_collider(nullptr); // by bounds alone
        CHECK(pick(X(CART), 300, OSK_PICK_OTHER, &h) && h.ref_id == form(CART) && !pick(X(CART), 0, OSK_PICK_ANY, &h) && pick(X(GATE), 0, OSK_PICK_ACTI, &h));
        osk_world_prop_col_bind(&g_pc);
        // an animation on one that a script moved goes on from there, and it is drawn once
        osk_world_prop_play(form(CART), "open", nullptr, 1, OSK_PROP_PLAYF_INSTANT);
        frame(), frame();
        CHECK(drawn_x(X(CART), m) == 1 && near_(m[11], 400.f));
        osk_world_set_moved_refs(nullptr, 0), osk_world_set_phys_refs(nullptr, 0);
        osk_world_prop_clear_all();
    }
    { // 9. a static that was merged into a batch moves on its own, the other stays
        const f32 cam[3] = {600.f, -600.f, 100.f};
        std::memcpy(g_cam, cam, sizeof cam);
        osk_world_prop_set_collider(nullptr);
        CHECK_EQ(osk_world_open(osk_synth_key(OSK_ASSET_WORLD, LAND, 0, 0)), OSK_OK);
        settle();
        CHECK(osk_world_stats()->batches_visible == 1 && drawn_x(600) == 1 && drawn_x(300) == 0);
        CHECK(osk_world_prop_play(form(0), "raise", nullptr, 1, OSK_PROP_PLAYF_INSTANT) == OSK_PROP_PLAY_MOTION);
        settle();
        CHECK(drawn_x(600) == 0 && drawn_x(300, m) == 1 && near_(m[11], 100.f) && drawn_x(900, m) == 1 && m[11] == 0.f);
        // and it throws its shadow from where it is (outdoors only)
        CHECK(cast_x(300, 100.f) == 1 && cast_x(300, 0.f) == 0 && cast_x(900, 0.f) == 1);
    }
    { // 10. more than there is room for: the rest is refused; one back at its place makes room
        osk_world_prop_clear_all();
        CHECK_EQ(osk_world_open_interior(ROOM2), OSK_OK);
        settle();
        u32 ok = 0;
        for (u32 i = 0; i < CROWD; i++) ok += osk_world_prop_play(0x9000 + i, "open", nullptr, 1, OSK_PROP_PLAYF_INSTANT) != 0;
        CHECK_EQ(ok, OSK_WORLD_PROPS);
        frame();
        osk_world_prop_play(0x9000, "close", nullptr, 1, OSK_PROP_PLAYF_INSTANT);
        frame(), frame();
        CHECK(osk_world_prop_play(0x9000 + CROWD - 1, "open", nullptr, 1, 0) != 0 && !osk_world_prop_state(0x9000, &st));
        CHECK(osk_world_prop_play(0x9000 + CROWD - 2, "open", nullptr, 1, 0) == 0);
        frame();
    }
    { // 11. another model (a destruction stage's DMDL, doors.osk 'DMDL'): set while its cell is away, drawn and solid as asked,
      //     where the reference is now; kept while the cell is away and back; listed for a save; given back by
      //     restore_mesh, clear and clear_all (a save that loads, Reset) and set again from the save's list
        osk_world_prop_clear_all();
        g_ev.clear();
        u64 mk = 1;
        u32 fl = 9;
        CHECK(osk_world_ref_set_mesh(form(GATE), M_BROKEN, 0) == 1); // ROOM2 is loaded, not ROOM
        CHECK(osk_world_ref_mesh(form(GATE), &mk, &fl) && mk == M_BROKEN && fl == 0);
        CHECK(!osk_world_ref_mesh(form(DOOR), &mk, &fl) && mk == 0 && fl == 0 && !osk_world_ref_set_mesh(0, M_BROKEN, 0));
        osk_world_prop_col_bind(&g_pc);
        CHECK_EQ(osk_world_open_interior(ROOM), OSK_OK);
        settle();
        CHECK(cell() != nullptr);
        if (!cell()) return 1;
        statics_in(cell());
        const u32 c2 = cell()->id, base = instances(); // (what earlier parts left in the collision world too) without the gate
        const OskResMesh hb = osk_res_mesh_acquire(M_BROKEN, 1.f), hx = osk_res_mesh_acquire(M_BOX, 1.f);
        settle();
        const OskGpuMesh gb = osk_res_mesh_gpu(hb), gx = osk_res_mesh_gpu(hx);
        CHECK(gb && gx && gb != gx);
        CHECK(drawn_mesh_x(X(GATE), gb, m) == 1 && drawn_mesh_x(X(GATE), gx) == 0 && m[11] == 0.f);
        CHECK(drawn_mesh_x(X(DOOR), gx) == 1 && drawn_mesh_x(X(DOOR), gb) == 0); // the others are as they were
        CHECK(!blocked(X(GATE)) && osk_world_prop_owns_collision(c2, GATE) && blocked(X(DOOR))); // a torn web: one walks through
        CHECK(osk_world_prop_state(form(GATE), &st) && st.moved && !st.animating && g_ev.empty());
        CHECK(osk_world_ref_set_mesh(form(GATE), M_BROKEN, OSK_PROP_MESHF_SOLID) == 1); // a barricade's stump: solid
        frame();
        CHECK(blocked(X(GATE)) && drawn_mesh_x(X(GATE), gb) == 1);
        CHECK(osk_world_ref_set_mesh(form(GATE), 0, 0) == 1); // nothing left
        frame();
        CHECK(drawn_x(X(GATE)) == 0 && !blocked(X(GATE)) && drawn_mesh_x(X(DOOR), gx) == 1);
        // drawn where it is: moved by TranslateTo
        CHECK(osk_world_ref_set_mesh(form(GATE), M_BROKEN, OSK_PROP_MESHF_SOLID) == 1);
        const f32 up[3] = {X(GATE), 0, 300};
        CHECK(osk_world_ref_translate_to(form(GATE), up, nullptr, 0.f, 0.f));
        frame(), frame();
        CHECK(drawn_mesh_x(X(GATE), gb, m) == 1 && near_(m[11], 300.f) && drawn_mesh_x(X(GATE), gx) == 0);
        CHECK(!blocked(X(GATE)) && blocked(X(GATE), 260.f));
        osk_world_prop_clear(form(GATE)); // a Reset: its own model, where it was placed
        frame();
        CHECK(drawn_mesh_x(X(GATE), gx, m) == 1 && m[11] == 0.f && drawn_mesh_x(X(GATE), gb) == 0 && blocked(X(GATE)));
        CHECK(!osk_world_ref_mesh(form(GATE), nullptr, nullptr) && osk_world_ref_mesh_swaps(nullptr, 0) == 0);
        // the cell goes and comes back: it stays broken
        CHECK(osk_world_ref_set_mesh(form(GATE), M_BROKEN, 0) && osk_world_ref_set_mesh(form(PILLAR), 0, 0));
        frame();
        CHECK_EQ(osk_world_open_interior(ROOM2), OSK_OK);
        settle();
        CHECK(osk_world_ref_mesh(form(GATE), &mk, nullptr) && mk == M_BROKEN);
        CHECK_EQ(osk_world_open_interior(ROOM), OSK_OK);
        settle();
        statics_in(cell());
        frame();
        CHECK(drawn_mesh_x(X(GATE), gb) == 1 && drawn_x(X(PILLAR)) == 0 && !blocked(X(GATE)) && !blocked(X(PILLAR)) && blocked(X(DOOR)));
        // a save: the list; a load: clear_all, then the list again
        OskWorldMeshSwap sv[4] = {};
        CHECK_EQ(osk_world_ref_mesh_swaps(sv, 4), 2u);
        CHECK_EQ(osk_world_ref_mesh_swaps(sv, 1), 2u); // (one written)
        osk_world_ref_mesh_swaps(sv, 4);
        int gate_row = sv[0].ref_id == form(GATE) ? 0 : 1;
        CHECK(sv[gate_row].ref_id == form(GATE) && sv[gate_row].mesh == M_BROKEN && sv[gate_row].flags == 0);
        CHECK(sv[1 - gate_row].ref_id == form(PILLAR) && sv[1 - gate_row].mesh == 0);
        osk_world_prop_clear_all();
        frame();
        CHECK(drawn_mesh_x(X(GATE), gx) == 1 && drawn_mesh_x(X(PILLAR), gx) == 1 && blocked(X(GATE)) && blocked(X(PILLAR)));
        CHECK_EQ(osk_world_ref_mesh_swaps(nullptr, 0), 0u);
        for (u32 i = 0; i < 2; i++) CHECK(osk_world_ref_set_mesh(sv[i].ref_id, sv[i].mesh, sv[i].flags));
        frame();
        CHECK(drawn_mesh_x(X(GATE), gb) == 1 && drawn_x(X(PILLAR)) == 0 && !blocked(X(GATE)) && !blocked(X(PILLAR)));
        // restore one: its own model and collision, the other stays gone
        CHECK(osk_world_ref_restore_mesh(form(GATE)) == 1 && osk_world_ref_restore_mesh(form(GATE)) == 0);
        frame();
        CHECK(drawn_mesh_x(X(GATE), gx) == 1 && drawn_mesh_x(X(GATE), gb) == 0 && blocked(X(GATE)) && drawn_x(X(PILLAR)) == 0);
        CHECK(!osk_world_prop_owns_collision(c2, GATE) && osk_world_ref_mesh_swaps(nullptr, 0) == 1u);
        // with a sequence that plays on it as a whole, it is the new model that moves
        CHECK(osk_world_ref_set_mesh(form(LEVER), M_BROKEN, 0) == 1);
        CHECK(osk_world_prop_play(form(LEVER), "pulldown", nullptr, 1.f, OSK_PROP_PLAYF_INSTANT) == OSK_PROP_PLAY_MOTION);
        frame(), frame();
        CHECK(drawn_mesh_x(X(LEVER), gb) == 1 && drawn_mesh_x(X(LEVER), gx) == 0);
        osk_world_prop_clear_all();
        frame();
        CHECK(drawn_mesh_x(X(LEVER), gx) == 1 && drawn_mesh_x(X(PILLAR), gx) == 1 && instances() == base + 1u); // the gate's is back
        osk_res_release(hb), osk_res_release(hx);
    }
    osk_world_shutdown();
    osk_res_shutdown();
    osk_stream_shutdown();
    osk_pak_unmount_all();
    CHECK_EQ(gpu.live_count(), 0);
    CHECK_EQ(gpu.errors, 0);
    std::remove(path.c_str());
    std::printf("props: %d failures\n", g_failures);
    return g_failures ? 1 : 0;
}
