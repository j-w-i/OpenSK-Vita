// osk-sim --menus SCRIPT: plays Skyrim's own menus (engine/ui, engine/swf) over the simulated game and saves pictures.
// Script lines as in the Vita's menu_script.txt: "<seconds> <buttons joined by +, or -> [picture.png]"; "open <screen>";
// "give FORM [count]" puts an item in the player's pockets, or teaches a spell; "open help N" shows a first-time box; "open spend FORM TIMES" (hex) uses up an enchanted weapon's charge; "open use FORM" drinks, wears or casts it; "open cleared LOCATION" clears a dungeon.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "oskview/png_io.h"
#include "app/host/soft_draw.h"
#include "oskview/swf_raster.h"
extern "C" {
#include "app/app_magic.h"
#include "app/host/ui_shots.h"
#include "inventory/inventory.h"
#include "ui/ui_loading.h"
#include "ui/ui_model.h"
#include "ui/menu_art.h"
#include "ui/ui_data.h"
#include "app/app_skills.h"
#include "ui/ui_swf.h"
}

namespace {
std::vector<osk::SwfRgba> g_img(1);
std::vector<float> g_fb;
struct Step { float wait; u32 press; std::string shot, open; u32 ref = 0, base = 0; };
std::vector<Step> g_step;
std::vector<std::pair<u32, s32>> g_give;
size_t g_at;
float g_t;

int up(const SwfImage *im) {
    g_img.emplace_back();
    g_img.back().load(*im);
    return (int)g_img.size() - 1;
}
void drop(int i) { g_img[(size_t)i] = osk::SwfRgba(); }
void poly(int img, const SwfQuad *q) { osk::swf_raster(g_fb, *q, img > 0 ? &g_img[(size_t)img].im : nullptr); }

u32 buttons(const std::string &s) {
    static const struct { const char *n; u32 b; } k[] = {{"up", OSK_BTN_UP}, {"down", OSK_BTN_DOWN}, {"left", OSK_BTN_LEFT}, {"right", OSK_BTN_RIGHT},
        {"cross", OSK_BTN_CROSS}, {"circle", OSK_BTN_CIRCLE}, {"square", OSK_BTN_SQUARE}, {"triangle", OSK_BTN_TRIANGLE},
        {"start", OSK_BTN_START}, {"select", OSK_BTN_SELECT}, {"touchleft", OSK_BTN_FRONT_LEFT}, {"touchright", OSK_BTN_FRONT_RIGHT},
        {"rearleft", OSK_BTN_REAR_LEFT}, {"rearright", OSK_BTN_REAR_RIGHT}, {"l", OSK_BTN_L}, {"r", OSK_BTN_R}};
    u32 b = 0;
    std::istringstream ss(s);
    for (std::string w; std::getline(ss, w, '+');)
        for (auto &e : k)
            if (w == e.n) b |= e.b;
    return b;
}
// "open talk": a made-up conversation
OskUiTalk g_talk;
float g_line;
bool g_talking;
const char *const g_choices[] = {"What have you got for sale?", "How's business?", "What brings a Breton to Skyrim?", "I have heard rumours of a dragon in the mountains to the south, is there any truth in them?"};
const u8 g_fresh[] = {1, 1, 0, 1};
void talk_say(const char *s) { g_talk.speaking = 1, g_talk.line = s, g_talk.turn++, g_line = 3; }
void talk_list() { g_talk.speaking = 0, g_talk.line = "", g_talk.turn++; }
void talk_choose(u32 i) { printf("menus: chose %u\n", (unsigned)i); talk_say("Everything's for sale, my friend. Everything. If I had a sister, I'd sell her in a second."); }
bool g_loading;
void talk_start() {
    g_talking = true;
    g_talk = OskUiTalk{1, 0, "Belethor", "", 0, 4, g_choices, g_fresh, talk_choose, talk_list, [] { g_talk.active = 0; }};
    talk_say("Do come in, my friend. I am sure there is something here to your taste.");
}
}  // namespace

extern "C" int ui_shots_init(const char *script, const char *root) {
    std::ifstream f(script);
    if (!f) return -1;
    for (std::string line; std::getline(f, line);) {
        std::istringstream ls(line);
        Step st{0, 0, "", ""};
        std::string a, b;
        if (!(ls >> a) || a[0] == '#') continue;
        if (a == "give") {
            u32 form = 0, count = 1;
            ls >> std::hex >> form >> std::dec >> count;
            g_give.push_back({form, (s32)count});
            continue;
        }
        if (a == "open") {
            ls >> st.open;
            ls >> std::hex >> st.ref >> st.base; // open 10 REF BASE: a container
        }
        else {
            st.wait = (float)atof(a.c_str());
            ls >> b >> st.shot;
            st.press = buttons(b);
        }
        g_step.push_back(st);
    }
    static const OskUiSwfHost host = {up, drop, poly, nullptr, nullptr};
    osk_ui_init();
    osk_ui_letters_load(root, up);
    osk_ui_swf_init(root, &host);
    osk_ui_map_load(root);
    osk_ui_map_show_all(getenv("OSK_MAP_ALL") != nullptr);
    osk_ui_box_enable(1);
    if (getenv("OSK_SAVES")) osk_save_io_init(getenv("OSK_SAVES"), 4u << 20), osk_save_io_scan();
    return 0;
}

extern "C" void osk_q_location_set_cleared(OskQuestSys *qs, u32 loc, int on);
extern "C" int ui_shots_frame(const OskUiContext *ctx, const OskFrameView *view, f32 dt) {
    if (g_at >= g_step.size()) return 0;
    OskSaveIoResult r;
    if (getenv("OSK_SAVES")) osk_save_io_poll(&r);
    OskInput in;
    memset(&in, 0, sizeof in);
    Step &st = g_step[g_at];
    OskItemInfo info;
    for (auto &g : g_give)
        if (osk_items_is_list(g.first) || osk_items_get(g.first, &info)) osk_inv_add(osk_inv_player(), g.first, g.second, 0);
        else app_magic_learn(g.first);
    g_give.clear();
    if (!st.open.empty()) {
        if (st.open == "talk") talk_start();
        else if (st.open == "barter") {
            const OskUiBarter b = {0x1, 0, 0, 0, 0, "Belethor"};
            OskUiBarter x = b;
            const OskRecLookup *t = ui_tab("VEND");
            OskRecVend v;
            for (u32 i = 0; t && i < t->hdr.count; i++)
                if (t->keys[i] == st.ref && osk_rec_lookup_row_at(t, i, &v, sizeof v)) x.chest = v.chest, x.base = v.base, x.list = v.list, x.not_list = v.not_list;
            osk_ui_open_barter(&x);
        } else if (st.open == "train") osk_ui_open_train((int)st.ref, (int)st.base, app_skills_name((int)st.ref)); // skill, highest level
        else if (st.open == "lock") osk_ui_open_lock(1, st.ref); // level
        else if (st.open == "book") printf("menus: book %d\n", osk_ui_open_book(st.ref, 0, (int)st.base, 0));
        else if (st.open == "craft") osk_ui_open_craft(st.ref);
        else if (st.open == "give") osk_inv_add(osk_inv_player(), st.ref, (s32)st.base, 0);
        else if (st.open == "use") { // FORM: drunk, put on, or cast on himself
            const f32 at[3] = {0, 0, 0};
            if (osk_inv_use(st.ref) != OSK_OK && osk_inv_equip(st.ref, 1) != OSK_OK) app_magic_cast_now(st.ref, at);
        } else if (st.open == "spend") { // FORM TIMES: an enchanted weapon strikes that often
            OskWeaponStrikeResult r;
            osk_inv_equip_hand(st.ref, 0, 1);
            for (u32 i = 0; i < st.base; i++) osk_inv_weapon_strike(st.ref, &r);
        } else if (st.open == "cleared") { // LOCATION: its bosses are dead
            if (ctx->quests) osk_q_location_set_cleared((OskQuestSys *)ctx->quests, st.ref, 1);
        } else if (st.open == "help") osk_ui_help_enable(1), osk_ui_help_first((OskUiHelp)st.ref); // the first-time boxes from here on
        else if (st.open == "wait") osk_ui_open_wait(0);
        else if (st.open == "loading") osk_ui_loading_next(st.ref), g_loading = !g_loading;
        else if (st.open == "box") {
            static const char *const b[] = {"Move It", "Leave It", "Remove It"};
            osk_ui_box("Do you want to move your marker or remove it?", b, 3, [](void *, int i) { printf("menus: button %d\n", i); }, nullptr);
            osk_ui_box("Waking up in a warm bed makes you feel good. All your skills will improve 10% faster for the next 8 hours of game time, and then you will be tired again.", nullptr, 0, nullptr, nullptr);
        }
        else if (st.open == "skill") osk_skills_increment(app_skills(), (int)st.ref, (int)st.base); // skill, levels
        else if (st.base) {
            char name[48] = "";
            osk_items_container_info(st.base, name, sizeof name, nullptr);
            osk_ui_open_container(st.ref, st.base, OSK_CONT_KIND_CONTAINER, 0, name, 0);
        }
        else osk_ui_open((OskUiScreen)atoi(st.open.c_str()));
        g_at++;
        return 1;
    }
    if ((g_t += dt) >= st.wait) {
        in.pressed = in.buttons = st.press;
    }
    if (st.shot == "hold") in.buttons = st.press; // all the while
    OskUiContext c = *ctx;
    if (g_talking) {
        if (g_talk.speaking && (g_line -= dt) <= 0) talk_list();
        c.talk = &g_talk;
        osk_ui_swf_overlay(OSK_UI_TALK, g_talk.active, &in, &c, dt);
    }
    osk_ui_loading_tick(g_loading ? OSK_UI_LOAD_ON : OSK_UI_LOAD_NONE, &in, &c, dt);
    OskUiEvent ev = osk_ui_update(&in, &c, dt);
    if (ev.action) printf("menus: event %d slot %d\n", (int)ev.action, ev.slot);
    osk_ui_swf_tick();
    osk_ui_model_tick(&in, view, dt);
    if (g_t >= st.wait) {
        if (!st.shot.empty() && st.shot != "hold") {
            g_fb.assign(960 * 544 * 3, 0);
            for (size_t i = 0; i < 960 * 544; i++) g_fb[i * 3] = 0.30f, g_fb[i * 3 + 1] = 0.33f, g_fb[i * 3 + 2] = 0.36f;
            if (!osk_ui_over_world() || g_loading) g_fb.assign(960 * 544 * 3, 0);
            const OskFrameView *mv;
            OskDrawList *ml;
            if (osk_ui_model_draws(&mv, &ml)) osk::soft_draw(g_fb, *mv, *ml);
            const int shown = osk_ui_swf_draw();
            osk_ui_swf_draw_box();
            std::vector<unsigned char> out(g_fb.size());
            for (size_t i = 0; i < out.size(); i++) out[i] = (unsigned char)std::min(255.f, g_fb[i] * 255.f + 0.5f);
            osk::png_write(st.shot.c_str(), 960, 544, out.data());
            printf("menus: %s (%s, screen %d)\n", st.shot.c_str(), shown ? "movie" : "built-in", (int)osk_ui_screen());
        }
        g_t = 0;
        g_at++;
    }
    return 1;
}

extern "C" int ui_shots_world(const OskFrameView *view, const OskDrawList *list, const char *png) {
    std::vector<float> fb((size_t)960 * 544 * 3);
    for (size_t i = 0; i < (size_t)960 * 544; i++) /* the sky's colour where nothing is drawn */
        for (int k = 0; k < 3; k++) fb[i * 3 + k] = view->env_valid ? std::min(1.f, view->fog_color[k]) : 0.45f;
    osk::soft_draw(fb, *view, *list);
    std::vector<unsigned char> out(fb.size());
    for (size_t i = 0; i < out.size(); i++) out[i] = (unsigned char)std::min(255.f, fb[i] * 255.f + 0.5f);
    return osk::png_write(png, 960, 544, out.data()) ? 0 : 1;
}
