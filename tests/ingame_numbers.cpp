// tests/ingame_numbers.cpp: what blows take, what people have and how long things last, against what was measured in the original game.
// OSK_NUMBERS=file plays a list of one's own instead: the words below, one a line, and what comes of them on a line each.
#include "ingame_harness.h"
#include <cmath>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>
extern "C" {
#include "actor/actor.h"
#include "combat/combat.h"
#include "inventory/inventory.h"
}

static const IgV3 AT = {4000.f, -20000.f, -5215.f};
static std::map<std::string, u32> s_who;
static u32 who(const std::string &n) {
    if (n == "player") return IG_PLAYER;
    const auto i = s_who.find(n);
    return i == s_who.end() ? 0u : i->second;
}
static u32 spawn(u32 base, int i) {
    const f32 p[3] = {AT.x - 250.f - 60.f * (f32)(i / 8), AT.y - 250.f + 70.f * (f32)(i % 8), AT.z + 60.f};
    return osk_quest_spawn(ig_qs(), base, p, 1.57f, 0);
}
static f32 av(u32 ref, int id) {
    f32 v = 0.f;
    osk_quest_actor_value(ig_qs(), ref, id, 0, &v);
    return v;
}
static f32 s_clock, s_had = -1.f;
static int s_down, s_up, s_guard; /* the attack button: that many frames down, that many up, on and on */
static std::map<u32, f32> s_health;
struct Watched { std::string name; std::vector<int> ids; std::string last; };
static std::vector<Watched> s_watch;
static u32 s_track; /* how far off it is, four times a second */
static bool ig_ref_or_actor(u32 ref, IgV3 *at) {
    OskActorState s{};
    if (!osk_actors_get_loaded(ref, &s)) return false;
    *at = {s.pos[0], s.pos[1], s.pos[2]};
    return true;
}
/* Time passes; what the player and the others lose meanwhile is told of. */
static void pass(int frames) {
    static int n;
    for (int i = 0; i < frames; i++) {
        OskInput in{};
        if (s_down) {
            const int k = n++ % (s_down + s_up);
            if (k < s_down) in.buttons = OSK_BTN_R, in.pressed = k ? 0u : (u32)OSK_BTN_R;
        }
        if (s_guard) in.buttons |= OSK_BTN_L, in.pressed |= s_guard++ == 1 ? (u32)OSK_BTN_L : 0u;
        ig_step(in), s_clock += IG_DT;
        const f32 h = av(IG_PLAYER, 0x18);
        if (s_had - h > 0.3f) std::printf("TAKES %.2f %.3f\n", (double)s_clock, (double)(s_had - h));
        s_had = h;
        for (const auto &w : s_who) {
            const f32 now = ig_health(w.second);
            const auto had = s_health.find(w.second);
            if (had != s_health.end() && had->second - now > 0.3f) std::printf("LOSES %.2f %s %.3f\n", (double)s_clock, w.first.c_str(), (double)(had->second - now));
            s_health[w.second] = now;
        }
        static int beat;
        IgV3 at;
        if (s_track && ++beat % 8 == 0 && ig_ref_or_actor(s_track, &at)) {
            const IgV3 me = ig_player();
            std::printf("DIST %.0f off %.0f\n", (double)std::hypot(at.x - me.x, at.y - me.y), std::remainder(std::atan2(at.x - me.x, at.y - me.y) * 57.29578, 360.));
        }
        for (Watched &w : s_watch) {
            std::string now;
            char t[40];
            for (const int id : w.ids) std::snprintf(t, sizeof t, " %x=%.4f", (unsigned)id, (double)av(who(w.name), id)), now += t;
            if (now != w.last) std::printf("WATCH %.3f %s%s\n", (double)s_clock, w.name.c_str(), now.c_str());
            w.last = now;
        }
    }
}
static void play(const char *path) {
    std::ifstream f(path);
    std::string l, w, a, b, c;
    int spawned = 0;
    u32 placed = 0;
    while (std::getline(f, l)) {
        std::istringstream s(l);
        w = a = b = c = "";
        s >> w;
        if (w == "quit") break;
        if (w == "con" && l.find("equipitem") != std::string::npos && l.find(" left") != std::string::npos) s >> a >> b, osk_inv_equip_hand((u32)std::stoul(b, nullptr, 16), 1, 1), ig_step(OskInput{});
        else if (w == "con" && l.find("player.unequipall") != std::string::npos) {
            OskInventory *bag = osk_inv_player();
            for (int again = 0; again < 3; again++) /* (what a two-handed one had put away comes back) */
            for (u32 i = 0; i < bag->n; i++)
                if (osk_inv_is_equipped(bag->s[i].form)) osk_inv_equip(bag->s[i].form, 0);
            ig_step(OskInput{});
        } else if (w == "con" && l.find("placeatme") != std::string::npos) {
            s >> a >> b >> c >> c;
            const IgV3 me = ig_player();
            const f32 p[3] = {me.x, me.y + std::stof(c), me.z + 20.f}; /* (he looks north) */
            placed = osk_quest_spawn(ig_qs(), (u32)std::stoul(b, nullptr, 16), p, 3.14f, 0), ig_idle(2);
        } else if (w == "find") s >> a, s_who[a] = placed;
        else if (w == "press") s >> s_down >> s_up;
        else if (w == "sneak") { /* (1: down, 0: up) */
            int n = 0, down = 0, drawn = 0;
            s >> n, osk_app_test_stance(&down, &drawn);
            if (down != n) ig_press(OSK_BTN_DOWN, 1);
            pass(20);
        } else if (w == "guard") s >> s_guard, ig_press(OSK_BTN_R, 60); /* 1: drawn, and the block button is held from now on */
        else if (w == "con" && l.find("player.setangle z") != std::string::npos) {
            const IgV3 me = ig_player();
            const float z = std::stof(l.substr(l.find(" z ") + 3)) / 57.29578f;
            const f32 to[3] = {me.x + 1000.f * std::sin(z), me.y + 1000.f * std::cos(z), me.z + 120.f};
            osk_app_test_aim(to);
        } else if (w == "con") std::getline(s >> std::ws, a), ig_console(a.c_str(), &b), ig_step(OskInput{});
        else if (w == "ref") {
            s >> a, std::getline(s >> std::ws, b);
            char pre[32];
            std::snprintf(pre, sizeof pre, "%08x.", (unsigned)who(a));
            ig_console((pre + b).c_str()), ig_step(OskInput{});
        } else if (w == "spawn") s >> a >> b, s_who[a] = spawn((u32)std::stoul(b, nullptr, 16), spawned++), ig_idle(2);
        else if (w == "wait") s >> a, pass((int)(std::stof(a) * 30.f) + 1);
        else if (w == "log") std::printf("== %.2f %s\n", (double)s_clock, l.c_str());
        else if (w == "av") {
            s >> a;
            std::printf("AV %s", a.c_str());
            while (s >> b) std::printf(" %s=%.4f", b.c_str(), (double)av(who(a), (int)std::stoul(b, nullptr, 16)));
            std::printf("\n");
        } else if (w == "watch") {
            Watched x;
            s >> x.name;
            while (s >> b) x.ids.push_back((int)std::stoul(b, nullptr, 16));
            s_watch.push_back(x);
        } else if (w == "track") s >> a, s_track = who(a);
        else if (w == "unwatch") s_watch.clear();
        else if (w == "lev") {
            s >> a;
            OskQuestActorStats st{};
            const u32 r = who(a);
            const OskCombatant *k = osk_combatant_get(r);
            OskActorState as{};
            osk_actors_get_loaded(r, &as);
            osk_quest_actor_stats(ig_qs(), r, as.npc_id, &st);
            std::printf("LEV %s level %d base %08x right %08x shield %.0f ar %.4f hidden %.4f", a.c_str(), (int)st.level, (unsigned)st.npc, (unsigned)osk_app_test_weapon(r),
                        k ? (double)k->def.shield_base_ar : -1., k ? (double)k->def.armor_rating : (double)av(r, 0x27), k ? 0.03 * k->def.armor_pieces : -1.);
            if (k) std::printf(" held %d pace %.2f dmg %.4f skill %.0f reach %.1f health %.1f/%.1f mag %.1f sta %.1f", k->held, (double)k->atk_pace, (double)k->attack.weapon_damage, (double)k->attack.skill, (double)k->reach, (double)k->av.cur[0], (double)k->av.base[0], (double)k->av.base[1], (double)k->av.base[2]);
            std::printf("\n");
        } else if (w == "atks") {
            s >> a;
            if (const OskCombatant *k = osk_combatant_get(who(a)))
                for (u32 i = 0; i < k->atk.n; i++) std::printf("ATK %s %08x kind %d dmg %.2f stagger %.2f stamina %.2f chance %.2f spell %x\n", a.c_str(), (unsigned)k->atk.a[i].event, k->atk.a[i].kind, (double)k->atk.a[i].damage, (double)k->atk.a[i].stagger, (double)k->atk.a[i].stamina, (double)k->atk.a[i].chance, (unsigned)k->atk.a[i].spell);
        } else if (w == "hit" || w == "hitl") {
            int n = 1;
            std::string e, tag;
            s >> a >> b >> e >> n >> tag;
            for (int i = 0; i < n; i++) std::printf("HIT %s %s %s %s: %.4f\n", tag.c_str(), a.c_str(), b.c_str(), e.c_str(), (double)osk_app_test_blow(who(a), who(b), e.c_str(), w == "hitl"));
        }
    }
    std::fflush(stdout);
}

void ig_numbers(const std::string &data) { // 86
    if (!ig_boot(data, IG_TAMRIEL, AT, 0.f, 13.f)) { IG_CHECK(false, "the game starts in the hills"); return; }
    ig_until(900, ig_arrived), ig_idle(60);
    ig_console("killall"), ig_read_boxes(true);
    if (const char *list = std::getenv("OSK_NUMBERS")) { play(list), IG_CHECK(true, "played"); return; }
    IG_CHECK(false, "nothing measured yet");
}
