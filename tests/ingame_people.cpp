// Scenario 6: people living their lives, in every town and behind its doors. The player stands and watches; whoever is
// about is followed from frame to frame. Nobody may jump, vanish or appear within view, slide along without a step, stand
// in somebody else or below the floor.
//   OSK_PEOPLE_TOWNS=Riverwood,Solitude   only these     OSK_PEOPLE_HOURS=12,23   only then     OSK_PEOPLE_ROOMS=4 rooms a town
#include "ingame_harness.h"
#include "app/trespass.h"
#include <functional>

extern "C" {
#include <osk/records.h>
#include <osk/records_ai.h>
}

struct Town { const char *name; u32 world; IgV3 at; f32 reach; };
static const Town TOWNS[] = { // (the map markers of their locations)
    {"Riverwood", IG_TAMRIEL, {22243.f, -44616.f, -136.f}, 4500.f},
    {"Whiterun", 0x1A26F, {21039.f, -7459.f, -3592.f}, 1e9f},
    {"Solitude", 0x37EDF, {-64765.f, 104731.f, -8426.f}, 1e9f},
    {"Windhelm", 0x1691D, {135075.f, 38414.f, -12260.f}, 1e9f},
    {"Riften", 0x16BB4, {173455.f, -97292.f, 11104.f}, 1e9f},
    {"Markarth", 0x16D71, {-174410.f, 3768.f, -3529.f}, 1e9f},
    {"Falkreath", IG_TAMRIEL, {-30566.f, -86850.f, -3124.f}, 5000.f},
    {"Dawnstar", IG_TAMRIEL, {33278.f, 105558.f, -13633.f}, 6000.f},
    {"Morthal", IG_TAMRIEL, {-38384.f, 63751.f, -13910.f}, 5000.f},
    {"Winterhold", IG_TAMRIEL, {109299.f, 102777.f, -8867.f}, 5000.f},
    {"Rorikstead", IG_TAMRIEL, {-83782.f, 7902.f, -4118.f}, 5000.f},
    {"Ivarstead", IG_TAMRIEL, {77183.f, -65456.f, 10869.f}, 6000.f},
    {"Dragon Bridge", IG_TAMRIEL, {-101407.f, 84423.f, -12003.f}, 5000.f},
    {"Karthwasten", IG_TAMRIEL, {-132797.f, 38451.f, -6200.f}, 4000.f},
};

static bool listed(const char *env, const std::string &what) { // in the comma list, or there is none
    const char *e = std::getenv(env);
    return !e || !*e || ("," + std::string(e) + ",").find("," + what + ",") != std::string::npos;
}

// ---------------------------------------------------------------- watching
struct Seen { IgV3 at; f32 heading; bool visible; int slides, steps, inside, frames; u32 other; };
struct Faults { int jump = 0, gone = 0, popped = 0, slid = 0, onspot = 0, inside = 0, watched = 0, viewed = 0, moved = 0; };
static std::map<u32, Seen> s_seen;
static const char *name_of(u32 ref) { const char *n = osk_quest_ref_name(ig_qs(), ref); return n && *n ? n : "?"; }
static bool in_view(IgV3 p) { // before the camera and nothing between
    const OskAppFrame *f = ig_frame();
    const IgV3 c = {f->view.cam_pos[0], f->view.cam_pos[1], f->view.cam_pos[2]};
    const f32 d = ig_dist(p, c), dx = p.x - c.x, dy = p.y - c.y, dz = p.z + 80.f - c.z;
    if (d < 1.f || d > 3000.f) return false;
    if ((-f->view.view[8] * dx - f->view.view[9] * dy - f->view.view[10] * dz) < 0.65f * d) return false;
    return ig_ray_clear(c, {p.x, p.y, p.z + 90.f});
}
static u32 s_prod; // self-check: whoever comes into view is moved aside / taken away at once; the watcher has to notice
static int s_prod_how;
static void watch(const char *where, int frames, Faults &f) {
    s_seen.clear();
    std::vector<OskActorInfo> info;
    for (int i = 0; i < frames; i++) {
        if (i % 45 == 0 && i) { // looks about
            OskInput in{};
            in.rx = 1.f;
            for (int k = 0; k < 12; k++) ig_step(in);
        } else ig_idle(1);
        if (osk_ui_box_active()) ig_box_answer(0);
        if (osk_dialogue_active()) osk_dialogue_end();
        std::map<u32, OskActorInfo> now;
        OskActorInfo a;
        for (u32 k = 0; k < 64; k++)
            if (osk_actors_debug_info(k, &a) && a.ref_id) now[a.ref_id] = a;
        if (i < 45) { // they come in; from then on nothing may happen to them
            for (auto &n : now) s_seen[n.first] = Seen{{n.second.pos[0], n.second.pos[1], n.second.pos[2]}, n.second.heading, false, 0, 0, 0, 0, 0};
            continue;
        }
        const bool looking = i % 45 != 0;
        for (auto &s : s_seen) // gone
            if (!now.count(s.first) && looking && s.second.visible && in_view(s.second.at)) {
                f.gone++;
                ig_note("%s: %08X %s is gone at %.0f %.0f %.0f, %.0f units off, in view", where, s.first, name_of(s.first), (double)s.second.at.x, (double)s.second.at.y, (double)s.second.at.z, (double)ig_dist(ig_player(), s.second.at));
            }
        std::map<u32, Seen> next;
        for (auto &n : now) {
            const OskActorInfo &x = n.second;
            const IgV3 at = {x.pos[0], x.pos[1], x.pos[2]};
            Seen s{at, x.heading, false, 0, 0, 0, 0, 0};
            const auto was = s_seen.find(n.first);
            OskActorState st{};
            osk_actors_get_loaded(n.first, &st);
            s.visible = st.visible;
            f.watched++;
            const bool seen_now = st.visible && in_view(at);
            f.viewed += seen_now, f.moved += seen_now && x.speed > 20.f;
            if (was == s_seen.end()) {
                if (looking && ig_dist(ig_player(), at) < 2000.f && in_view(at)) {
                    f.popped++;
                    ig_note("%s: %08X %s appears at %.0f %.0f %.0f, %.0f units off, in view (package %08X)", where, n.first, name_of(n.first), (double)at.x, (double)at.y, (double)at.z, (double)ig_dist(ig_player(), at), x.package);
                }
                next[n.first] = s;
                continue;
            }
            s = was->second, s.at = at, s.heading = x.heading, s.visible = st.visible, s.frames++;
            const f32 d = std::hypot(at.x - was->second.at.x, at.y - was->second.at.y), v = d / IG_DT;
            const bool body = !x.dead && x.combat != 2;
            if (looking && body && d > 45.f + 1.5f * x.speed * IG_DT && (was->second.visible || st.visible) && (in_view(at) || in_view(was->second.at))) {
                f.jump++;
                ig_note("%s: %08X %s jumps %.0f units (%.0f %.0f %.0f -> %.0f %.0f %.0f), mode %u furniture %u package %08X", where, n.first, name_of(n.first), (double)d, (double)was->second.at.x, (double)was->second.at.y, (double)was->second.at.z, (double)at.x, (double)at.y, (double)at.z, x.mode, x.furn_state, x.package);
            }
            const f32 legs = x.walk_w + x.run_w + x.turn_w;
            const bool afoot = body && !x.furn_state && x.model && x.skeleton && std::strstr(x.skeleton, "character");
            s.slides = afoot && looking && st.visible && v > 25.f && legs < 0.05f ? s.slides + 1 : 0;
            s.steps = afoot && looking && st.visible && v < 2.f && x.walk_w + x.run_w > 0.6f ? s.steps + 1 : 0;
            if (s.slides == 12) f.slid++, ig_note("%s: %08X %s slides at %.0f units/s without a step at %.0f %.0f %.0f (mode %u package %08X)", where, n.first, name_of(n.first), (double)v, (double)at.x, (double)at.y, (double)at.z, x.mode, x.package);
            if (s.steps == 45) f.onspot++, ig_note("%s: %08X %s walks on the spot at %.0f %.0f %.0f (mode %u package %08X, path %u)", where, n.first, name_of(n.first), (double)at.x, (double)at.y, (double)at.z, x.mode, x.package, x.path_points);
            u32 in = 0;
            for (auto &o : now) {
                if (o.first == n.first || o.second.dead || !body) continue;
                const IgV3 q = {o.second.pos[0], o.second.pos[1], o.second.pos[2]};
                if (std::hypot(at.x - q.x, at.y - q.y) < 17.f && std::fabs(at.z - q.z) < 60.f) in = o.first;
            }
            s.inside = in ? s.inside + 1 : 0;
            if (s.inside == 30 && n.first < in)
                f.inside++, ig_note("%s: %08X %s and %08X %s stand in one place at %.0f %.0f %.0f (furniture %u and %u, packages %08X %08X)", where, n.first, name_of(n.first), in, name_of(in), (double)at.x, (double)at.y, (double)at.z, x.furn_state, now[in].furn_state, x.package, now[in].package);
            next[n.first] = s;
        }
        s_seen.swap(next);
        if (s_prod_how && !s_prod && looking && i > 60)
            for (auto &n : s_seen)
                if (n.second.visible && in_view(n.second.at) && n.second.frames > 5 && (s_prod_how == 2 || ig_dist(n.second.at, ig_player()) > 500.f)) {
                    s_prod = n.first;
                    char line[32];
                    std::snprintf(line, sizeof line, "prid %08x", s_prod);
                    ig_console(line), ig_console(s_prod_how == 1 ? "moveto 14" : "disable"), ig_console("prid");
                    break;
                }
    }
}

// ---------------------------------------------------------------- the rooms behind a town's doors
struct Room { u32 cell, door; IgV3 at; f32 heading; };
static std::vector<Room> rooms_of(const Town &t) {
    std::vector<Room> out;
    const void *tab = osk_quest_tables(ig_qs())->door;
    if (!tab) return out;
    const OskRecTableHeader *h = (const OskRecTableHeader *)tab;
    const u32 *keys = (const u32 *)((const u8 *)tab + h->keys_offset);
    const OskRecDoor *d = (const OskRecDoor *)((const u8 *)tab + h->rows_offset);
    std::set<u32> had;
    for (u32 i = 0; i < h->count; i++)
        if (!d[i].cell && d[i].world == t.world && d[i].dest_cell && std::hypot(d[i].pos[0] - t.at.x, d[i].pos[1] - t.at.y) < t.reach && had.insert(d[i].dest_cell).second)
            out.push_back({d[i].dest_cell, keys[i], {d[i].dest_pos[0], d[i].dest_pos[1], d[i].dest_pos[2]}, d[i].dest_rot_z});
    return out;
}

// ---------------------------------------------------------------- hours (issue #13), without going there
static void door_hours(const Town &t) {
    int kept = 0;
    std::string line;
    for (const Room &r : rooms_of(t)) {
        char hours[25] = "";
        int any = 0;
        for (int h = 0; h < 24; h++) {
            osk_app_set_time((f32)h + 0.5f);
            ig_idle(1);
            const int k = osk_quest_door_hours(ig_qs(), r.door);
            hours[h] = k < 0 ? '.' : k ? '#' : '-';
            any |= k >= 0;
        }
        hours[24] = 0;
        if (!any) continue;
        kept++;
        ig_note("%-14s %08X -> %08X %s", t.name, r.door, r.cell, hours);
    }
    ig_note("%s: %d doors keep hours (from midnight; # shut, - open)", t.name, kept);
}

// ---------------------------------------------------------------- closing time (issue #13)
static std::string heard(int frames, const std::function<bool()> &until) { // what is said meanwhile
    std::string all, last;
    for (int i = 0; i < frames && !until(); i++) {
        ig_idle(1);
        const OskDialogueView *v = osk_dialogue_view();
        const std::string now = v && v->subtitle && *v->subtitle ? std::string(v->subtitle_speaker ? v->subtitle_speaker : "?") + ": " + v->subtitle : "";
        if (!now.empty() && now != last) all += (all.empty() ? "" : " | ") + now;
        last = now;
    }
    return all;
}
static const u32 BELETHORS = 0x165B3, BELETHORS_DOOR = 0x1A6F5, BELETHORS_WAY_OUT = 0x16607, BELETHOR = 0x1A66C;
static void closing_time() {
    const IgV3 street = {24190.f, -8183.f, -3391.f}, entry = {0.f, -576.f, 64.f};
    for (int stays = 0; stays < 2; stays++) {
        osk_app_set_time(19.85f);
        IG_CHECK(ig_travel(0, BELETHORS, entry, 0.f), "Belethor's General Goods, before eight in the evening");
        ig_idle(90);
        const u32 gold = ig_crime().holds[OSK_HOLD_WHITERUN].bounty;
        IG_CHECK(!osk_trespassing() && !osk_app_wait_refused(0), "a customer is welcome while it is open");
        osk_app_set_time(20.01f);
        const std::string asked = heard(1200, [] { return osk_trespass_warner() && osk_quest_trespass_level(ig_qs(), osk_trespass_warner()) >= 0; });
        const u32 who = osk_trespass_warner();
        IG_CHECK(who && osk_trespassing(), "at eight somebody wants to shut up shop (%08X %s)", who, who ? name_of(who) : "-");
        IG_CHECK(!asked.empty(), "and asks the player to go: \"%s\"", asked.c_str());
        const char *no = osk_app_wait_refused(0);
        IG_CHECK(no && std::strstr(no, "trespassing"), "no waiting there now (%s)", no ? no : "it is allowed");
        IG_CHECK(ig_crime().holds[OSK_HOLD_WHITERUN].bounty == gold, "nobody has called the guards yet");
        if (stays) {
            const std::string said = heard(1800, [&] { return ig_crime().holds[OSK_HOLD_WHITERUN].bounty > gold; });
            IG_CHECK(ig_crime().holds[OSK_HOLD_WHITERUN].bounty > gold, "who stays is reported (bounty %u -> %u) after \"%s\"", gold, ig_crime().holds[OSK_HOLD_WHITERUN].bounty, said.c_str());
        }
        const bool on = ig_approach(BELETHORS_WAY_OUT);
        const u32 done = ig_frame()->transitions_done;
        ig_press(OSK_BTN_CROSS, 0);
        const bool out = on && ig_until(120, [&] { return ig_frame()->transitions_done > done; }) && ig_settle(done) && !ig_frame()->interior;
        IG_CHECK(out, "the way out is open (offered %d; menu %d, box %d, talking %d, door %08X, prompt \"%s\")", on, (int)osk_ui_screen(), (int)osk_ui_box_active(), osk_dialogue_active(), ig_frame()->door_target, ig_prompt().c_str());
        if (!out) { ig_menus_close(); ig_travel(0x1A26F, 0, street, 0.f); }
        ig_idle(60);
        s32 level = 0;
        IG_CHECK(osk_quest_ref_lock(ig_qs(), BELETHORS_DOOR, &level) == 1, "and the door is locked behind the player");
        IG_CHECK(!osk_trespassing() && !osk_trespass_warner(), "outside nobody minds");
    }
}

void ig_people(const std::string &data) {
    if (!ig_boot(data, IG_TAMRIEL, {23260.f, -44476.f, -8.f}, 2.3f, 12.f)) { IG_CHECK(false, "the engine starts"); return; }
    ig_read_boxes(true);
    ig_idle(30);
    osk_quest_set_stage(ig_qs(), 0x3372B, 1000); // Helgen is behind the player
    ig_idle(60);
    const char *rooms_env = std::getenv("OSK_PEOPLE_ROOMS");
    const size_t most = rooms_env ? (size_t)std::atoi(rooms_env) : 3;
    const bool hours_only = std::getenv("OSK_PEOPLE_DOORS") != nullptr;
    if (!hours_only) for (s_prod_how = 1; s_prod_how <= 2; s_prod_how++) { // the watcher itself: it sees what is done on purpose
        Faults f;
        s_prod = 0;
        osk_app_set_time(12.f);
        ig_travel(IG_TAMRIEL, 0, {TOWNS[0].at.x, TOWNS[0].at.y, -2e9f}, 0.f);
        watch("self-check", 400, f);
        IG_CHECK(s_prod && (s_prod_how == 1 ? f.jump : f.gone), "the watcher notices somebody %s before its eyes (%08X)", s_prod_how == 1 ? "moved" : "taken away", s_prod);
        if (s_prod && s_prod_how == 2) {
            char line[32];
            std::snprintf(line, sizeof line, "prid %08x", s_prod);
            ig_console(line), ig_console("enable"), ig_console("prid");
        }
    }
    s_prod_how = 0;
    if (!hours_only) closing_time();
    for (const Town &t : TOWNS) {
        if (!listed("OSK_PEOPLE_TOWNS", t.name)) continue;
        if (hours_only) { door_hours(t); continue; }
        Faults all;
        size_t next = 0;
        const std::vector<Room> rooms = rooms_of(t);
        for (int hour : {8, 12, 19, 23}) {
            if (!listed("OSK_PEOPLE_HOURS", std::to_string(hour))) continue;
            osk_app_set_time((f32)hour);
            char where[64];
            std::snprintf(where, sizeof where, "%s at %d", t.name, hour);
            if (!ig_travel(t.world, 0, {t.at.x, t.at.y, -2e9f}, 0.f)) { IG_CHECK(false, "%s: loads", where); continue; }
            Faults f;
            watch(where, 330, f);
            for (size_t k = 0; k < most && next < rooms.size(); k++, next++) {
                const Room &r = rooms[next];
                std::snprintf(where, sizeof where, "%s at %d, %08X", t.name, hour, r.cell);
                if (!ig_travel(0, r.cell, r.at, r.heading)) { IG_CHECK(false, "%s: loads", where); continue; }
                watch(where, 200, f);
            }
            ig_note("%s at %d: watched %d, in view %d (walking %d); jumped %d, gone %d, popped %d, slid %d, on the spot %d, inside each other %d", t.name, hour, f.watched, f.viewed, f.moved, f.jump, f.gone, f.popped, f.slid, f.onspot, f.inside);
            all.watched += f.watched, all.viewed += f.viewed, all.moved += f.moved, all.jump += f.jump, all.gone += f.gone, all.popped += f.popped, all.slid += f.slid, all.onspot += f.onspot, all.inside += f.inside;
        }
        IG_CHECK(all.watched > 0 && all.viewed > 0, "%s: somebody lives there and was seen (%d, %d walking)", t.name, all.viewed, all.moved);
        IG_CHECK(!all.jump && !all.gone && !all.popped, "%s: nobody jumps (%d), vanishes (%d) or appears (%d) within view", t.name, all.jump, all.gone, all.popped);
        IG_CHECK(!all.slid && !all.onspot, "%s: feet and way agree (%d slid, %d walked on the spot)", t.name, all.slid, all.onspot);
        IG_CHECK(!all.inside, "%s: nobody stands in anybody (%d)", t.name, all.inside);
    }
    ig_shutdown();
}
