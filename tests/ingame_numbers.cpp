// tests/ingame_numbers.cpp: what blows take, what people have and how long things last, against what was measured in the original game.
// OSK_NUMBERS=file plays a list of one's own instead: the words below, one a line, and what comes of them on a line each.
#include "ingame_harness.h"
#include <cmath>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
extern "C" {
#include "actor/actor.h"
#include "combat/combat.h"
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
static void play(const char *path) {
    std::ifstream f(path);
    std::string l, w, a, b, c;
    int spawned = 0;
    while (std::getline(f, l)) {
        std::istringstream s(l);
        w = a = b = c = "";
        s >> w;
        if (w == "quit") break;
        if (w == "con" && l.find("equipitem") != std::string::npos && l.find(" left") != std::string::npos) s >> a >> b, osk_inv_equip_hand((u32)std::stoul(b, nullptr, 16), 1, 1), ig_step(OskInput{});
        else if (w == "con") std::getline(s >> std::ws, a), ig_console(a.c_str(), &b), ig_step(OskInput{});
        else if (w == "ref") {
            s >> a, std::getline(s >> std::ws, b);
            char pre[32];
            std::snprintf(pre, sizeof pre, "%08x.", (unsigned)who(a));
            ig_console((pre + b).c_str()), ig_step(OskInput{});
        } else if (w == "spawn") s >> a >> b, s_who[a] = spawn((u32)std::stoul(b, nullptr, 16), spawned++), ig_idle(2);
        else if (w == "wait") s >> a, ig_idle((int)(std::stof(a) * 30.f) + 1);
        else if (w == "log") std::printf("%s\n", l.c_str());
        else if (w == "av") {
            s >> a;
            std::printf("AV %s", a.c_str());
            while (s >> b) std::printf(" %s=%.4f", b.c_str(), (double)av(who(a), (int)std::stoul(b, nullptr, 16)));
            std::printf("\n");
        } else if (w == "lev") {
            s >> a;
            OskQuestActorStats st{};
            const u32 r = who(a);
            const OskCombatant *k = osk_combatant_get(r);
            OskActorState as{};
            osk_actors_get_loaded(r, &as);
            osk_quest_actor_stats(ig_qs(), r, as.npc_id, &st);
            std::printf("LEV %s level %d base %08x right %08x shield %.0f ar %.4f hidden %.4f", a.c_str(), (int)st.level, (unsigned)st.npc, (unsigned)osk_app_test_weapon(r),
                        k ? (double)k->def.shield_base_ar : -1., k ? (double)k->def.armor_rating : (double)av(r, 0x27), k ? 0.03 * k->def.armor_pieces : -1.);
            if (k) std::printf(" dmg %.4f skill %.0f reach %.1f health %.1f/%.1f mag %.1f sta %.1f", (double)k->attack.weapon_damage, (double)k->attack.skill, (double)k->reach, (double)k->av.cur[0], (double)k->av.base[0], (double)k->av.base[1], (double)k->av.base[2]);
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
    ig_console("killall"), ig_console("tai"), ig_read_boxes(true);
    if (const char *list = std::getenv("OSK_NUMBERS")) { play(list), IG_CHECK(true, "played"); return; }
    IG_CHECK(false, "nothing measured yet");
}
