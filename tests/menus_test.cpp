// Offline menu bake + presentation integration; all fixtures here are original test geometry.
// The menus' behaviour (test_menu_behaviour) runs in a process of its own: they open each record table once.
#define SwfImage EngineSwfImage // the converter has one too
extern "C" {
#include "combat/combat.h"
#include "game/crime.h"
#include "game/favorites.h"
#include "game/perks.h"
#include "game/settings.h"
#include "game/skills.h"
#include "hud/fps.h"
#include "inventory/inventory.h"
#include "ui/ui_console.h"
#include "ui/ui_loading.h"
#include "ui/ui_model.h"
#include "ui/ui_swf.h"
#include "ui/ui_swf_craft.h"
#include "ui/ui_swf_int.h"
f32 osk_ui_wait_fade(void); // ui_swf_wait.c
void osk_ui_set_blessing_mods(f32 barter_bonus_pct, f32 pp_penalty_pct, f32 carry_weight_bonus, int weightless_armor); // ui_swf_menus.c
void osk_ui_set_pickpocket_cb(void (*fn)(u32 target_ref, int success, u32 item_form, s32 count, s32 item_value));
}
#undef SwfImage
#define main osk_hud_tool_main
#include "../tools/oskc/main_hud.cpp"
#undef main
#include "../tools/oskc/oswz.h"
#include "ui/menu_art.h"
#include "ui/menu_input.h"
extern "C" {
#include "asset/pak.h"
#include "game/perk_engine.h"
#include "ui/ui_data.h"
#include "ui/ui_internal.h"
}
#include <common/pak_writer.h>
#include <osk/oswz.h>
#include <osk/texture.h>
#include <osk/hash.h>
#include <osk/records_magic.h>
#include <osk/records_ui.h>
#include <chrono>
#include <cstdarg>
#include <fstream>
#include <functional>
#include <iterator>
#include <thread>
#include <unistd.h>
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "menus: %s:%d: %s\n", __FILE__, __LINE__, #x); return 1; } } while (0)

static SwfPlace place(u16 id, const char *name, float x = 0, float y = 0) {
    SwfPlace p; p.id = id; p.name = name; p.m.tx = x * 20; p.m.ty = y * 20; return p;
}
static void sprite(SwfMovie &m, u16 id, std::initializer_list<SwfPlace> list) {
    SwfSprite s; s.id = id; s.frames.resize(1);
    u16 depth = 1;
    for (auto p : list) p.depth = depth, s.frames[0][depth++] = p;
    m.sprites[id] = s;
}
// ================================================================== what the menus do ==================================
// Records of our own in a pak, movies of our own (an empty stage, some with a few lines of script), the real menu code.
namespace beh {
using osk::PakWriter;
static int s_checks, s_fails;
#define EXPECT(x) do { s_checks++; if (!(x)) { s_fails++; fprintf(stderr, "menus: %s:%d: %s\n", __FILE__, __LINE__, #x); } } while (0)
#define EXPECT_NEAR(a, b, e) EXPECT(std::fabs((double)(a) - (double)(b)) <= (e))

enum : u32 {
    KW_FLOWER = 0x900, FLST_FLOWERS = 0x901, FLST_LONG = 0x902, ROSE = 0x910, LILY = 0x911, ROCK = 0x912, RELIC = 0x913, PICK = 0xA, GOLD = 0xF, SKELETON_KEY = 0x3A070,
    SWORD = 0x920, INGOT = 0x921, GEM_GRAND = 0x922, GEM_PETTY = 0x923, HERB_A = 0x924, HERB_B = 0x925, HERB_C = 0x926, HERB_D = 0x927,
    BOOK = 0x930, NOTE = 0x931, TOME = 0x932, BLANK = 0x933, SCROLL = 0x934,
    FX_HEAL = 0x940, FX_FIRE = 0x941, FX_WARD = 0x942, ENCH_FIRE = 0x943, FX_SUN = 0x944, FX_FEAR = 0x945, FX_HIDDEN = 0x946,
    SP_BOLT = 0x950, SP_WARD = 0x951, SHOUT = 0x952, POWER = 0x953,
    PERK_A1 = 0x960, PERK_A2 = 0x961, PERK_B = 0x962,
    LAB = 0x970, STONE = 0x971, TABLE = 0x972, KW_STONE = 0x88108, KW_LAB = 0x979,
    LOAD_QUEST = 0x980, LOAD_NEVER = 0x981, LOAD_PLAIN = 0x982,
    FIRE_SWORD = 0x990, FOUND_BLADE = 0x991,
};

// ---- record tables
struct Pool {
    std::vector<u8> b{0};
    u32 add(const char *t) { const u32 at = (u32)b.size(); b.insert(b.end(), t, t + strlen(t) + 1); return at; }
};
struct Rows {
    u32 size = 0;
    std::map<u32, std::vector<u8>> row;
    std::vector<u32> lists;
    template <class T> void put(u32 key, const T &r) { size = sizeof r; row[key].assign((const u8 *)&r, (const u8 *)&r + sizeof r); }
    OskRecList list(const std::vector<u32> &e, u32 width) {
        while (lists.size() % width) lists.push_back(0);
        const OskRecList l = {(u32)(lists.size() / width), (u32)(e.size() / width)};
        lists.insert(lists.end(), e.begin(), e.end());
        return l;
    }
};
static u32 tag(const std::string &t) { return OSK_FOURCC(t[0], t[1], t[2], t[3]); }
static u32 bits(f32 f) { u32 u; memcpy(&u, &f, 4); return u; }
static void add_payload(PakWriter &w, const std::string &type, OskRecTableHeader h, const std::vector<u8> &body) {
    std::vector<u8> out(64 + body.size());
    h.magic = OSK_RECORDS_MAGIC, h.version = OSK_RECORDS_VERSION, h.rec_type = tag(type);
    memcpy(out.data(), &h, sizeof h);
    memcpy(out.data() + 64, body.data(), body.size());
    while (out.size() % 16) out.push_back(0);
    w.add(osk_synth_key(OSK_ASSET_RECORDS, OSK_REC_KIND_TABLE, tag(type), 0), OSK_ASSET_RECORDS, out.data(), out.size());
}
static void add_table(PakWriter &w, const std::string &type, const Rows &t) {
    OskRecTableHeader h{};
    h.count = (u32)t.row.size(), h.row_size = t.size, h.keys_offset = 64;
    h.rows_offset = (64 + h.count * 4 + 15) & ~15u;
    h.lists_offset = (h.rows_offset + h.count * t.size + 15) & ~15u;
    h.lists_count = (u32)t.lists.size();
    std::vector<u8> body(h.lists_offset - 64 + t.lists.size() * 4, 0);
    u32 i = 0;
    for (auto &kv : t.row) {
        memcpy(&body[i * 4], &kv.first, 4);
        memcpy(&body[h.rows_offset - 64 + i++ * t.size], kv.second.data(), t.size);
    }
    if (!t.lists.empty()) memcpy(&body[h.lists_offset - 64], t.lists.data(), t.lists.size() * 4);
    add_payload(w, type, h, body);
}
static void add_pool(PakWriter &w, const std::string &type, const Pool &p) {
    OskRecTableHeader h{};
    h.count = (u32)p.b.size(), h.row_size = 1, h.rows_offset = 64, h.key_kind = 0xFFFF;
    add_payload(w, type, h, p.b);
}
static std::vector<u32> cond(u32 op, f32 want, u32 fn, u32 p1) { return {op << 5, bits(want), fn, p1, 0, 0, 0, 0}; }
static const u64 k_model = 0x1234567890ull;

static void write_records(const std::string &path) {
    std::map<std::string, Rows> t;
    Pool strp, stru, strl;
    auto item = [&](const char *type, const char *name, s32 value, f32 weight, std::vector<u32> kw = {}) {
        OskRecItem it{};
        it.name = strp.add(name), it.value = value, it.weight = weight;
        it.keywords = t[type].list(kw, 1);
        return it;
    };
    auto misc = [&](u32 form, const char *name, s32 value, std::vector<u32> kw = {}) { t["MISC"].put(form, item("MISC", name, value, 1, kw)); };
    misc(0xF, "Gold", 1);
    misc(PICK, "Lockpick", 2);
    misc(ROSE, "Rose", 30, {KW_FLOWER});
    misc(LILY, "Lily", 4, {KW_FLOWER});
    misc(ROCK, "Rock", 5);
    misc(RELIC, "Relic", 500, {KW_FLOWER});
    misc(INGOT, "Ingot", 7);
    t["FLST"].put(FLST_FLOWERS, t["FLST"].list({KW_FLOWER}, 1));
    std::vector<u32> many; // what a child likes is hundreds long
    for (u32 k = 0; k < 600; k++) many.push_back(0x5000 + k);
    many.push_back(ROCK);
    t["FLST"].put(FLST_LONG, t["FLST"].list(many, 1));
    OskRecWeap sword{};
    sword.item = item("WEAP", "Test Sword", 100, 9), sword.damage = 10, sword.anim_type = 1, sword.speed = sword.reach = 1, sword.skill = OSK_AV_ONE_HANDED;
    t["WEAP"].put(SWORD, sword);
    sword.item = item("WEAP", "Test Sword of Embers", 300, 9), sword.template_form = SWORD, sword.enchantment = ENCH_FIRE; // (found; no recipe of its own)
    t["WEAP"].put(FIRE_SWORD, sword);
    sword.item = item("WEAP", "Old Blade", 300, 9), sword.template_form = 0, sword.enchantment = 0; // nobody can improve it
    t["WEAP"].put(FOUND_BLADE, sword);
    OskRecSlgm gem{};
    gem.item = item("SLGM", "Grand Gem", 200, 1), gem.soul = gem.capacity = 5;
    t["SLGM"].put(GEM_GRAND, gem);
    gem.item = item("SLGM", "Petty Gem", 10, 1), gem.soul = gem.capacity = 1;
    t["SLGM"].put(GEM_PETTY, gem);
    for (u32 k = 0; k < 4; k++) {
        OskRecIngr g{};
        g.item = item("INGR", k == 3 ? "Herb D" : k == 2 ? "Herb C" : k ? "Herb B" : "Herb A", 3, .1f);
        g.effects = t["INGR"].list({k >= 2 ? (u32)FX_FIRE : (u32)FX_HEAL, bits(10.f), 0, 0}, 4); // (C and D make a poison)
        t["INGR"].put(HERB_A + k, g);
    }
    auto book = [&](u32 form, const char *name, const char *text, u8 flags) {
        OskRecBook b{};
        b.item = item("BOOK", name, 10, 1), b.flags = flags, b.teaches = flags & 4 ? SP_BOLT : 0, b.text = text ? strl.add(text) : 0;
        t["BOOK"].put(form, b);
    };
    book(BOOK, "A Test of Books", "Once there was a test.", 0);
    book(NOTE, "Note", "Read me.", 0);
    book(TOME, "Spell Tome: Bolt", "Words of power.", 4);
    book(BLANK, "Blank Book", nullptr, 0);
    OskRecUbok ub{};
    ub.model_key = 1, t["UBOK"].put(BOOK, ub);
    ub.note = 1, t["UBOK"].put(NOTE, ub);
    auto fx = [&](u32 form, const char *name, u32 flags, f32 cost, s32 skill, u32 min_skill, s32 av) {
        OskRecMgef m{};
        m.name = strp.add(name), m.flags = flags, m.base_cost = cost, m.skill = skill, m.min_skill = min_skill, m.actor_value = av, m.resist_av = m.second_av = -1;
        t["MGEF"].put(form, m);
    };
    fx(FX_HEAL, "Restore Health", OSK_MGEF_F_POWER_MAGNITUDE | OSK_MGEF_F_NO_DURATION, .5f, -1, 0, OSK_AV_HEALTH);
    fx(FX_FIRE, "Fire Damage", OSK_MGEF_F_HOSTILE | OSK_MGEF_F_DETRIMENTAL, 1.f, OSK_AV_DESTRUCTION, 25, OSK_AV_HEALTH);
    fx(FX_WARD, "Ward", 0, .5f, OSK_AV_RESTORATION, 0, -1);
    fx(FX_SUN, "Sun Damage", OSK_MGEF_F_HOSTILE | OSK_MGEF_F_DETRIMENTAL, 1.f, OSK_AV_DESTRUCTION, 25, OSK_AV_HEALTH);
    fx(FX_FEAR, "Turn Undead", OSK_MGEF_F_NO_MAGNITUDE, 1.f, OSK_AV_RESTORATION, 25, -1);
    fx(FX_HIDDEN, "Not Shown", OSK_MGEF_F_HIDE_IN_UI, 1.f, -1, 0, -1);
    t["MGTX"].put(FX_SUN, OskRecMgtx{stru.add("Does <MAG> points of sun damage in <area> feet.")});
    t["MGTX"].put(FX_FEAR, OskRecMgtx{stru.add("Undead flee<mag> for <dur> seconds.")});
    t["MGTX"].put(FX_HIDDEN, OskRecMgtx{stru.add("Nobody reads this.")});
    OskRecEnch en{};
    en.name = strp.add("Burning"), en.delivery = 1, en.type = 6, en.effects = t["ENCH"].list({FX_FIRE, bits(20.f), 0, 0}, 4);
    t["ENCH"].put(ENCH_FIRE, en);
    auto spell = [&](u32 form, const char *name, u8 type, u32 mgef) {
        OskRecSpel sp{};
        sp.name = strp.add(name), sp.type = type, sp.cast_type = 1, sp.effects = t["SPEL"].list({mgef, bits(25.f), 0, 0}, 4);
        t["SPEL"].put(form, sp);
    };
    spell(SP_BOLT, "Bolt", OSK_SPEL_SPELL, FX_FIRE);
    spell(SP_WARD, "Ward", OSK_SPEL_SPELL, FX_WARD);
    OskRecScrl sc{};
    sc.item = item("SCRL", "Scroll of Bolt", 100, .5f), sc.effects = t["SCRL"].list({FX_FIRE, bits(40.f), 0, 0}, 4);
    t["SCRL"].put(SCROLL, sc);
    spell(POWER, "Old Power", OSK_SPEL_POWER, FX_WARD);
    OskRecShou sh{};
    sh.name = strp.add("Test Shout"), sh.spells[0] = SP_BOLT, sh.recovery[0] = 15, sh.recovery[1] = 20, sh.recovery[2] = 45;
    for (u32 k = 0; k < 3; k++) {
        OskRecWoop wo{};
        wo.name = strp.add(k == 0 ? "FUS" : k == 1 ? "RO" : "DAH"), wo.translation = strp.add("word");
        sh.words[k] = 0x990 + k, t["WOOP"].put(0x990 + k, wo);
    }
    t["SHOU"].put(SHOUT, sh);
    // the first skill of the ring (Enchanting): a star with two ranks, one above it that needs the first and 40
    OskRecPerk pk{};
    pk.name = stru.add("Sparks"), pk.desc = stru.add("First"), pk.next = PERK_A2, pk.ranks = 2, pk.conds = t["PERK"].list({}, OSK_REC_COND_U32);
    t["PERK"].put(PERK_A1, pk);
    pk.desc = stru.add("Second"), pk.next = 0, pk.conds = t["PERK"].list(cond(3, 20.f, 277, OSK_AV_ENCHANTING), OSK_REC_COND_U32);
    t["PERK"].put(PERK_A2, pk);
    std::vector<u32> both = cond(3, 40.f, 277, OSK_AV_ENCHANTING), has = cond(0, 1.f, 448, PERK_A1);
    both.insert(both.end(), has.begin(), has.end());
    pk.name = stru.add("Blaze"), pk.desc = stru.add("Above"), pk.ranks = 1, pk.conds = t["PERK"].list(both, OSK_REC_COND_U32);
    t["PERK"].put(PERK_B, pk);
    OskRecPerkEntry pe[2] = {}; // a bargain of its own: pays a fifth less, gets a quarter more
    for (auto &e : pe) e.type = OSK_PERK_ENTRY_POINT, e.function = OSK_EPF_MULTIPLY, e.param_type = OSK_PERK_PARAM_FLOAT, e.cond_tabs = 2;
    pe[0].entry_point = OSK_EP_MODIFY_BUY_PRICES, pe[0].value[0] = .8f, pe[1].entry_point = OSK_EP_MODIFY_SELL_PRICES, pe[1].value[0] = 1.25f;
    OskRecPerkEntries pr{};
    pr.entries = t["PRKE"].list(std::vector<u32>((const u32 *)pe, (const u32 *)(pe + 2)), 8);
    t["PRKE"].put(PERK_B, pr);
    OskRecTree tr{};
    tr.name = stru.add("Enchanting"), tr.desc = stru.add("About it");
    tr.nodes = t["PTRE"].list({0, 0, 0, 0, 0, 0, 1, PERK_A1, 2, 0, 0, 0, 2, PERK_B, 2, 1, 0, 0}, 6);
    tr.links = t["PTRE"].list({0, 1, 1, 2}, 2);
    t["PTRE"].put(0x44C + OSK_AV_ENCHANTING - OSK_AV_FIRST_SKILL, tr);
    auto bench = [&](u32 form, u32 kw, u8 kind, int av) {
        OskRecFurn f{};
        f.keyword = kw, f.bench = kind, f.skill = (u8)av;
        t["UFRN"].put(form, f);
    };
    bench(LAB, KW_LAB, OSK_BENCH_ALCHEMY, OSK_AV_ALCHEMY);
    bench(STONE, KW_STONE, OSK_BENCH_NONE, OSK_AV_SMITHING);
    bench(TABLE, KW_LAB, OSK_BENCH_ENCHANT, OSK_AV_ENCHANTING);
    OskRecCobj c{};
    c.created = SWORD, c.bench = KW_STONE, c.count = 1, c.items = t["COBJ"].list({INGOT, 1}, 2), c.conds = t["COBJ"].list({}, OSK_REC_COND_U32);
    t["COBJ"].put(0x9A0, c);
    auto loading = [&](u32 form, const char *text, std::vector<u32> conds) {
        OskRecLscr l{};
        l.model_key = k_model, l.text = stru.add(text), l.scale = 1, l.conds = t["LSCR"].list(conds, OSK_REC_COND_U32);
        t["LSCR"].put(form, l);
    };
    loading(LOAD_QUEST, "Only at stage 10", cond(0, 10.f, 58, 0x123));
    loading(LOAD_NEVER, "Never", cond(4, 0.f, 77, 0));
    loading(LOAD_PLAIN, "Doors lead to other places.", {});
    OskRecGmst g{};
    g.form_id = 0x9B0, g.name = strp.add("fTestSettingForHelp"), g.type = 'f', g.v.f = 2.5f;
    t["GMST"].put(osk_rec_edid_hash("fTestSettingForHelp"), g);
    PakWriter w;
    w.open(path);
    for (auto &kv : t) add_table(w, kv.first, kv.second);
    add_pool(w, "STRP", strp), add_pool(w, "STRU", stru), strl.add(std::string(1600u << 10, ' ').c_str()), add_pool(w, "STRL", strl); // (as large as the game's: read from the card, not kept)
    const u8 mesh[16] = {};
    w.add(k_model, OSK_ASSET_MESH, mesh, sizeof mesh);
    w.finish();
}

// ---- movies: ActionScript 2 by hand
struct Script {
    std::vector<u8> b;
    Script &op(u8 o) { b.push_back(o); return *this; }
    Script &u16_(u32 v) { b.push_back((u8)v), b.push_back((u8)(v >> 8)); return *this; }
    Script &str(const char *t) { op(0x96).u16_((u32)strlen(t) + 2).op(0); b.insert(b.end(), t, t + strlen(t) + 1); return *this; }
    Script &num(s32 v) { op(0x96).u16_(5).op(7); for (int i = 0; i < 4; i++) b.push_back((u8)((u32)v >> (8 * i))); return *this; }
    Script &yes(int v) { return op(0x96).u16_(2).op(5).op((u8)v); }
    Script &var(const char *n) { return str(n).op(0x1c); }
    Script &get(const char *n) { return str(n).op(0x4e); }
    Script &object(const char *n) { return str(n).num(0).op(0x43).op(0x1d); }
    Script &set(const char *o, const char *n, s32 v) { return var(o).str(n).num(v).op(0x4f); }
    Script &call(int argc, const char *method) { (void)argc; return str(method).op(0x52).op(0x17); } // arguments, their number and the object are on the stack
    Script &method(const char *o, const char *n, const char *param, const Script &body) {
        var(o).str(n);
        op(0x9b).u16_(1 + 2 + (param ? (u32)strlen(param) + 1 : 0) + 2).op(0).u16_(param ? 1 : 0);
        if (param) b.insert(b.end(), param, param + strlen(param) + 1);
        u16_((u32)body.b.size());
        b.insert(b.end(), body.b.begin(), body.b.end());
        return op(0x4f);
    }
};
static void write_movie(const std::string &dir, const char *name, const Script &init = {}) {
    std::vector<u32> h(52 + (init.b.size() + 3) / 4, 0);
    const f32 wh[3] = {1280, 720, 30};
    h[0] = 0x4657534F, h[1] = 2;
    memcpy(&h[2], wh, 12);
    h[5] = 1, h[6] = 128;
    if (!init.b.empty()) {
        h[9] = 1, h[10] = 48 * 4;
        h[48] = 52 * 4, h[49] = (u32)init.b.size();
        memcpy(&h[52], init.b.data(), init.b.size());
    }
    h[19] = h[20] = (u32)h.size() * 4;
    h[32] = 2, h[33] = 144, h[36] = 1, h[37] = 168, h[39] = 168;
    std::ofstream((dir + name + ".oswf").c_str(), std::ios::binary).write((const char *)h.data(), (std::streamsize)h.size() * 4);
}
// A conversation menu: the original's clips by name and place, its texts in a font of squares. Its list is laid out by the
// test (talk_list), through the function the original has for it.
#define TALK "DialogueMenu_mc"
#define TALK_LIST TALK ".TopicListHolder.List_mc"
static void write_talk_movie(const std::string &dir) {
    Interface ui;
    auto m = std::make_unique<SwfMovie>(), lib = std::make_unique<SwfMovie>();
    SwfFont f; f.id = 1; f.name = "Menu test"; f.ascent = 800; f.descent = 200;
    for (int c = 32; c < 127; c++) {
        SwfGlyph g; g.code = (u16)c; g.advance = 400;
        if (c > 32) g.edges = {{0,0,150,0,300,0,false,-1,0,-1}, {300,0,300,-350,300,-700,false,-1,0,-1},
                               {300,-700,150,-700,0,-700,false,-1,0,-1}, {0,-700,0,-350,0,0,false,-1,0,-1}};
        f.glyphs.push_back(g);
    }
    lib->fonts[1] = f;
    ui.fontlibs.push_back("fixture.swf");
    for (const char *n : {"$EverywhereFont", "$EverywhereMediumFont", "$EverywhereBoldFont"}) ui.font_map[n] = {"Menu test", false};
    m->stage = {0, 1280 * 20, 0, 720 * 20}, m->fps = 30;
    auto text = [&](u16 id, float w, float px, u8 align) {
        SwfEditText t; t.id = id, t.bounds = {0, w * 20, 0, (px * 1.2f + 4) * 20}, t.height = px * 20, t.align = align, t.leading = 100;
        t.font_class = "$EverywhereMediumFont", t.multiline = t.word_wrap = true, t.text = "Text";
        m->edit_texts[id] = t;
    };
    text(1, 350, 24, 0), text(2, 800, 22, 2), text(3, 200, 22, 2);
    auto clip = [&](u16 id, std::initializer_list<SwfPlace> list) { sprite(*m, id, list); };
    clip(10, {place(1, "textField", 2, 5.8f)});
    clip(11, {place(1, "textField", 2, 8.2f)});
    clip(12, {place(10, "Entry0"), place(10, "Entry1"), place(10, "Entry2"), place(10, "Entry3"), place(11, "Entry4", 0, 160), place(10, "Entry5"),
              place(10, "Entry6"), place(10, "Entry7")});
    clip(13, {place(11, "TextCopy_mc", 50, 430), place(12, "List_mc", 50, 270)});
    SwfPlace holder = place(13, "TopicListHolder", 148.1f, -220);
    holder.m.a = holder.m.d = .8f;
    clip(14, {holder, place(2, "SubtitleText", -351, 267), place(3, "SpeakerName", -53, 126.15f)});
    m->root.frames.resize(1), m->root.frames[0][1] = place(14, TALK, 599.5f, 309.7f), m->root.frames[0][1].depth = 1;
    Script init, body;
    body.num(0).var("_root").call(0, "layout");
    for (std::string t : {TALK_LIST ".Entry0.textField", TALK_LIST ".Entry1.textField", TALK_LIST ".Entry2.textField", TALK_LIST ".Entry3.textField",
                          TALK_LIST ".Entry4.textField", TALK_LIST ".Entry5.textField", TALK_LIST ".Entry6.textField", TALK_LIST ".Entry7.textField",
                          TALK ".TopicListHolder.TextCopy_mc.textField", TALK ".SubtitleText", TALK ".SpeakerName"})
        init.var(t.c_str()).str("verticalAutoSize").str("top").op(0x4f);
    init.method(TALK_LIST, "UpdateList", nullptr, body).op(0);
    SwfActionBlock act; act.bytes = init.b;
    m->actions.push_back(act);
    ui.movies["interface/fixture.swf"] = std::move(lib), ui.movies["interface/dialoguemenu.swf"] = std::move(m);
    EXPECT(cmd_swf(ui, "dialoguemenu.swf", (dir + "dialoguemenu.oswf").c_str(), 0, nullptr) == 0);
}
// The journal's page of settings as far as the menu touches it: a list with three rows, the options' list and what a press does.
#define SYS "QuestJournalFader.Menu_mc.SystemFader.Page_mc"
#define OPTIONS SYS ".OptionsListsPanel.OptionsLists.List_mc"
static void write_journal_movie(const std::string &dir) {
    Script all, more, press;
    auto in = [&](const char *o, const char *n) { all.var(o).str(n).num(0).op(0x43).op(0x4f); };
    all.object("QuestJournalFader");
    in("QuestJournalFader", "Menu_mc"), in("QuestJournalFader.Menu_mc", "SystemFader"), in("QuestJournalFader.Menu_mc.SystemFader", "Page_mc");
    in(SYS, "SettingsList"), in(SYS ".SettingsList", "border"), in(SYS ".SettingsList", "Entry2");
    in(SYS, "OptionsListsPanel"), in(SYS ".OptionsListsPanel", "OptionsLists"), in(SYS ".OptionsListsPanel.OptionsLists", "List_mc");
    all.set(SYS ".SettingsList", "fListHeight", 111).set(SYS ".SettingsList.border", "_height", 111).set(SYS ".SettingsList", "iMaxItemsShown", 3);
    all.var(SYS ".SettingsList").str("entryList").num(0).num(0).num(0).num(3).op(0x42).op(0x4f);
    more.var(SYS ".SettingsList").var("name").num(0).op(0x43).op(0x4f);
    all.method(SYS ".SettingsList.Entry2", "duplicateMovieClip", "name", more);
    press.set(SYS, "opened", 1);
    all.method(SYS, "onSettingsCategoryPress", nullptr, press);
    write_movie(dir, "quest_journal", all);
}
static void write_movies(const std::string &dir) {
    for (const char *n : {"giftmenu", "magicmenu", "favoritesmenu", "sleepwaitmenu", "loadingmenu", "trainingmenu", "craftingmenu", "lockpickingmenu",
                          "bookmenu", "messagebox", "statsmenu", "bartermenu", "containermenu"})
        write_movie(dir, n);
    write_talk_movie(dir);
    { // pages 0..4; turning past either end does nothing and says so
        Script turn, no, go, all;
        turn.str("to").str("this").op(0x1c).get("iLeftPageNumber").var("by").op(0x47).op(0x3c);
        turn.var("to").num(0).op(0x48).num(4).var("to").op(0x48).op(0x11);
        go.var("this").str("iLeftPageNumber").var("to").op(0x4f).yes(1).op(0x3e);
        no.yes(0).op(0x3e);
        turn.op(0x9d).u16_(2).u16_((u32)go.b.size());
        turn.b.insert(turn.b.end(), go.b.begin(), go.b.end());
        turn.b.insert(turn.b.end(), no.b.begin(), no.b.end());
        all.object("BookMenu_mc").set("BookMenu_mc", "iLeftPageNumber", 0).set("BookMenu_mc", "iPageSetIndex", 0).method("BookMenu_mc", "TurnPage", "by", turn);
        write_movie(dir, "book", all);
    }
    { // the inventory: gives its place in the lists when asked, and notes what it is told while it opens
        Script all, hear, save, show;
        all.object("Menu_mc").var("Menu_mc").str("InventoryLists_mc").num(0).op(0x43).op(0x4f);
        save.num(5).num(7).num(2).op(0x42).num(0).str("SaveIndices").num(3).var("flash").get("external").get("ExternalInterface").call(3, "call");
        all.method("Menu_mc", "SaveIndices", nullptr, save);
        show.set("Menu_mc", "items", 1);
        all.method("Menu_mc.InventoryLists_mc", "ShowItemsList", nullptr, show);
        hear.var("Menu_mc").var("what").var("arguments").num(1).op(0x4e).op(0x4f);
        all.method("Menu_mc", "hear", "what", hear);
        all.var("Menu_mc").get("hear").var("Menu_mc").str("call").num(3).var("flash").get("external").get("ExternalInterface").call(3, "addCallback");
        write_movie(dir, "inventorymenu", all);
    }
    { // each button tells the game its name, as the original's
        Script all;
        all.object("LevelUpMenu_mc");
        for (const char *n : {"addHealth", "addMagicka", "addStamina"}) {
            Script body;
            body.num(0).str(n).num(2).var("flash").get("external").get("ExternalInterface").call(2, "call");
            all.method("LevelUpMenu_mc", n, nullptr, body);
        }
        write_movie(dir, "levelupmenu", all);
    }
    { // one title, which draws a triangle
        Script draw, all;
        auto line = [&](const char *fn, s32 x, s32 y) { draw.num(y).num(x).num(2).var("_root").call(2, fn); };
        line("beginFill", 0xff0000, 100), line("moveTo", 10, 10), line("lineTo", 200, 10), line("lineTo", 100, 200);
        draw.num(0).var("_root").call(0, "endFill");
        all.object("firsttitle").method("firsttitle", "gotoAndPlay", "frame", draw);
        write_movie(dir, "titles", all);
    }
}

// ---- the game around them
static std::vector<std::string> s_sounds, s_notices;
static int s_polys;
static std::vector<SwfQuad> s_quads;
static std::function<void(const std::string &, int, const SwfVal *)> s_on_told; // the movie's side of a call
static OskPlayerSkills s_sk;
static OskUiContext s_ctx;
static std::map<std::string, std::vector<std::string>> s_told; // what the movie was told last, by name
static std::map<std::string, std::string> s_card;              // fields of the last answer
static std::vector<std::pair<u32, int>> s_selected;
static u32 s_take_book, s_picked, s_broken, s_unlocked, s_made_form;
static f32 s_made_xp;
static int s_made_skill;
static OskUiSpell s_spell[4];

static int count(const std::vector<std::string> &v, const char *what) { return (int)std::count(v.begin(), v.end(), std::string(what)); }
static int said(const char *part) {
    for (auto &n : s_notices) if (n.find(part) != std::string::npos) return 1;
    return 0;
}
static OskUiEvent step(u32 pressed = 0, f32 dt = 1.f / 30.f, u32 held = 0, f32 lx = 0) {
    OskInput in{};
    in.pressed = pressed, in.buttons = held, in.lx = lx;
    const OskUiEvent e = osk_ui_update(&in, &s_ctx, dt);
    osk_ui_swf_tick();
    return e;
}
static SwfVal told(SwfPlayer *p, SwfVal, int argc, const SwfVal *argv) {
    std::vector<std::string> v;
    for (int i = 1; i < argc; i++) v.push_back(swf_tostr(p, argv[i]));
    if (argc) s_told[swf_tostr(p, argv[0])] = v;
    if (argc && s_on_told) s_on_told(swf_tostr(p, argv[0]), argc - 1, argv + 1);
    return swf_undef();
}
static SwfVal answered(SwfPlayer *p, SwfVal, int argc, const SwfVal *argv) {
    s_card.clear();
    for (const char *k : {"name", "type", "spellCost", "castLevel", "magicSchoolName", "word0", "unlocked0", "unlocked1", "value"})
        if (argc > 1 && argv[1].t == SWF_OBJ) s_card[k] = swf_tostr(p, swf_get(p, argv[1], k));
    if (argc > 1 && argv[1].t != SWF_OBJ) s_card["text"] = swf_tostr(p, argv[1]);
    return swf_undef();
}
// The menu's movie is up (it loads on a thread); time stands still meanwhile. It hears GameDelegate from here on.
static bool up(OskUiScreen s) {
    for (int i = 0; i < 2000 && (osk_ui_screen() != s || !ui_swf.p); i++) {
        step(0, 0.f);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (osk_ui_screen() != s || !ui_swf.p) return false;
    ui_swf.ctx = &s_ctx;
    const char *names[2] = {"call", "respond"};
    const SwfNative fn[2] = {told, answered};
    for (int i = 0; i < 2; i++) {
        SwfVal a[3] = {swf_string(ui_swf.p, names[i]), swf_object(ui_swf.p), swf_func(ui_swf.p, fn[i])};
        swf_call(ui_swf.p, "_global.flash.external.ExternalInterface.addCallback", 3, a);
    }
    return true;
}
static void put(const char *path, SwfVal v) { // makes the objects on the way there
    std::string left = path, at = "_root";
    for (size_t dot; (dot = left.find('.')) != std::string::npos; left = left.substr(dot + 1)) {
        const std::string name = left.substr(0, dot);
        if (swf_path(ui_swf.p, (at + "." + name).c_str()).t != SWF_OBJ) swf_set(ui_swf.p, swf_path(ui_swf.p, at.c_str()), name.c_str(), swf_object(ui_swf.p));
        at += "." + name;
    }
    swf_set(ui_swf.p, swf_path(ui_swf.p, at.c_str()), left.c_str(), v);
}
static std::string shown(const char *path) { return swf_tostr(ui_swf.p, swf_path(ui_swf.p, path)); }
static SwfResult ask(const char *what, std::vector<double> args = {}) { // the movie asks
    SwfResult r{};
    SwfVal a[4];
    for (size_t i = 0; i < args.size(); i++) a[i] = swf_num(args[i]);
    ui_swf.out = &r;
    ui_swf.menu->request(what, swf_num(1), (int)args.size(), a);
    ui_swf.out = nullptr;
    return r;
}
static bool answer_box(int button) { // 0 the first, 1 the last
    for (int i = 0; button && i < 300; i++) step(OSK_BTN_RIGHT, 0.f), std::this_thread::sleep_for(std::chrono::milliseconds(1));
    for (int i = 0; osk_ui_box_active() && i < 2000; i++) step(OSK_BTN_CROSS, 0.f), std::this_thread::sleep_for(std::chrono::milliseconds(1));
    return !osk_ui_box_active();
}
static void leave() { // back in the game, nothing open
    osk_ui_open(OSK_UI_NONE);
    osk_ui_swf_tick();
    s_notices.clear(), s_sounds.clear(), s_told.clear(), s_card.clear();
}

static void magic_menu() {
    const char *ITEMS = "Menu_mc.InventoryLists_mc.ItemsListHolder.List_mc";
    osk_ui_open(OSK_UI_MAGIC);
    EXPECT(up(OSK_UI_MAGIC));
    const std::string sel = std::string(ITEMS) + ".iSelectedIndex";
    auto on = [&](int i) { put(sel.c_str(), swf_num(i)); };
    // by name: Bolt, Old Power, Test Shout, Ward
    on(0), ask("RequestItemCardInfo");
    EXPECT(s_card["name"] == "Bolt" && s_card["spellCost"] == "41" && s_card["castLevel"] == "Apprentice" && s_card["magicSchoolName"] == "Destruction");
    on(1), ask("RequestItemCardInfo");
    EXPECT(s_card["name"] == "Old Power" && s_card["type"] == "13" && s_card["spellCost"] == "Once a day");
    on(2), ask("RequestItemCardInfo");
    EXPECT(s_card["name"] == "Test Shout" && s_card["type"] == "10" && s_card["spellCost"] == "15, 20, 45" && s_card["unlocked0"] == "true" && s_card["unlocked1"] == "false");
    on(3), ask("RequestItemCardInfo");
    EXPECT(s_card["name"] == "Ward" && s_card["castLevel"] == "Novice" && s_card["spellCost"] == "12");
    // a hand each, the voice, and none selected
    s_selected.clear();
    on(0), ask("ItemSelect", {0});
    on(3), ask("ItemSelect", {1});
    on(2), ask("ItemSelect", {0});
    on(-1), ask("ItemSelect", {0});
    EXPECT(s_selected.size() == 3 && s_selected[0] == std::make_pair((u32)SP_BOLT, 0) && s_selected[1] == std::make_pair((u32)SP_WARD, 1) &&
           s_selected[2] == std::make_pair((u32)SHOUT, 0));
    EXPECT(shown((std::string(ITEMS) + ".entryList.0.equipState").c_str()) == "3" && shown((std::string(ITEMS) + ".entryList.3.equipState").c_str()) == "2" &&
           shown((std::string(ITEMS) + ".entryList.2.equipState").c_str()) == "1");
    step(OSK_BTN_L);
    EXPECT(s_told["AttemptEquip"] == std::vector<std::string>{"1"});
    // favourites; a dragon soul for a word
    on(0), step(OSK_BTN_TRIANGLE);
    EXPECT(osk_favorite(SP_BOLT) && shown((std::string(ITEMS) + ".entryList.0.favorite").c_str()) == "true");
    s_ctx.dragon_souls = 0, s_unlocked = 0;
    on(2), step(OSK_BTN_SQUARE);
    EXPECT(!s_unlocked && said("Dragon Souls are required"));
    s_ctx.dragon_souls = 1;
    step(OSK_BTN_SQUARE);
    EXPECT(s_unlocked == SHOUT && count(s_sounds, "UIShoutUnlock") == 1);
    EXPECT(ask("CloseMenu").done && step(OSK_BTN_START).action == OSK_UI_ACT_RESUME && osk_ui_screen() == OSK_UI_NONE);
    leave();
}

static void favorites_menu() {
    OskInventory *inv = osk_inv_player();
    osk_inv_clear(inv);
    osk_inv_add(inv, SWORD, 1, 0);
    osk_favorites_load(nullptr, 0);
    for (u32 f : {(u32)SWORD, (u32)SP_WARD, (u32)SHOUT, (u32)ROCK}) osk_favorite_toggle(f); // no rock is carried
    for (auto &s : s_spell) s.equip = 0;
    s_selected.clear();
    osk_ui_open(OSK_UI_FAVORITES);
    EXPECT(up(OSK_UI_FAVORITES));
    auto on = [&](int i) { put("MenuHolder.Menu_mc.selectedIndex", swf_num(i)); };
    put("MenuHolder.Menu_mc.ItemList.x", swf_num(0));
    int sword = -1, ward = -1, shout = -1;
    on(99), ask("ItemSelect");
    EXPECT(s_selected.empty() && !osk_inv_is_equipped(SWORD));
    for (int i = 0; i < 3; i++) { // which is which: what choosing it does
        on(i), ask("ItemSelect");
        const std::string t = shown(("MenuHolder.Menu_mc.ItemList.entryList." + std::to_string(i) + ".text").c_str());
        (t == "Test Sword" ? sword : t == "Ward" ? ward : shout) = i;
    }
    EXPECT(sword >= 0 && ward >= 0 && shout >= 0 && shown("MenuHolder.Menu_mc.ItemList.entryList.length") == "3");
    EXPECT(osk_inv_is_equipped(SWORD) && s_selected.size() == 2);
    EXPECT(shown(("MenuHolder.Menu_mc.ItemList.entryList." + std::to_string(sword) + ".equipState").c_str()) == "3");
    s_selected.clear();
    on(ward), step(OSK_BTN_L), step(OSK_BTN_R);
    EXPECT(s_selected.size() == 2 && s_selected[0] == std::make_pair((u32)SP_WARD, 1) && s_selected[1] == std::make_pair((u32)SP_WARD, 0));
    on(sword), ask("ItemSelect");
    EXPECT(!osk_inv_is_equipped(SWORD));
    EXPECT(ask("FadeDone").done);
    leave();
}

struct Gifts { int n; u32 form; s32 count, value; };
static void gift_menu() {
    const char *SEL = "Menu_mc.InventoryLists_mc.ItemsListHolder.List_mc.iSelectedIndex";
    const std::string LIST = "Menu_mc.InventoryLists_mc.ItemsListHolder.List_mc.entryList";
    OskInventory *inv = osk_inv_player();
    osk_inv_clear(inv);
    osk_inv_add(inv, ROSE, 8, 0), osk_inv_add(inv, LILY, 1, 0), osk_inv_add(inv, ROCK, 1, 0);
    osk_inv_add(inv, RELIC, 1, OSK_INVF_QUEST), osk_inv_add(inv, LILY, 2, OSK_INVF_STOLEN);
    Gifts got{};
    OskUiGift g{};
    g.target_ref = 0xA0A0, g.name = "Friend", g.filter_list = FLST_FLOWERS, g.disposition = 50, g.user = &got;
    g.on_gift = [](void *u, u32, u32 form, s32 n, s32 value) { Gifts *r = (Gifts *)u; r->n++, r->form = form, r->count = n, r->value = value; };
    EXPECT(osk_ui_open_gift(&g) && up(OSK_UI_GIFT));
    put(SEL, swf_num(0));
    osk_inv_add(inv, ROCK, 1, 0), step(); // the list follows the inventory
    // flowers only: no rock, nothing a quest needs, nothing stolen
    EXPECT(shown((LIST + ".length").c_str()) == "2" && shown((LIST + ".0.text").c_str()) == "Lily" && shown((LIST + ".1.text").c_str()) == "Rose");
    ask("ItemSelect"); // one lily: gone at once
    EXPECT(got.n == 1 && got.form == LILY && got.count == 1 && got.value == 4 && ui_inv_gift()->disposition == 55);
    EXPECT(shown((LIST + ".length").c_str()) == "1");
    ask("ItemSelect"); // eight roses: how many?
    EXPECT(osk_ui_quantity_active() && got.n == 1);
    step(OSK_BTN_RIGHT), step(OSK_BTN_RIGHT), step(OSK_BTN_RIGHT), step(OSK_BTN_CROSS);
    EXPECT(got.n == 2 && got.form == ROSE && got.count == 4 && got.value == 120 && ui_inv_gift()->disposition == 70);
    EXPECT(osk_inv_count(inv, ROSE) == 4);
    const OskInventory *theirs = osk_loot_open(0xA0A0, 0, OSK_CONT_KIND_CONTAINER);
    EXPECT(theirs && osk_inv_count(theirs, ROSE) == 4 && osk_inv_count(theirs, LILY) == 1);
    // past the list: refused
    for (u32 i = 0; i < inv->n; i++)
        if (inv->s[i].form == ROCK || inv->s[i].flags) EXPECT(ui_inv_give_gift(i, 1) == 0);
    EXPECT(got.n == 2 && said("Quest Items cannot be given") && said("Cannot give that item"));
    EXPECT(ask("CloseMenu").done);
    leave();
    g.filter_list = 0, g.stolen = 1, g.disposition = 99; // anything but a quest's
    EXPECT(osk_ui_open_gift(&g) && up(OSK_UI_GIFT));
    put(SEL, swf_num(0));
    osk_inv_add(inv, ROCK, 1, 0), step();
    EXPECT(shown((LIST + ".length").c_str()) == "3");
    ask("GiveItem", {1});
    EXPECT(got.n == 3 && ui_inv_gift()->disposition == 100);
    leave();
}

// What a spell, an enchantment or a potion does (TESV.exe 0x86c3d0): the sentences of its effects; only when none has one, their names.
static std::string plain(std::vector<UiEffect> e) {
    char t[512], *w = t;
    ui_effects_text(0, e.data(), (u32)e.size(), t, sizeof t);
    int in = 0;
    for (const char *p = t; *p; p++) if (*p == '<') in = 1; else if (*p == '>') in = 0; else if (!in) *w++ = *p;
    return std::string(t, w);
}
static void effect_texts() {
    EXPECT(plain({{FX_SUN, 15.f, 12, 0}}) == "Does 15 points of sun damage in 12 feet.");
    EXPECT(plain({{FX_SUN, 15.f, 12, 0}, {FX_FIRE, 10.f, 0, 0}}) == "Does 15 points of sun damage in 12 feet."); // (no "Fire Damage 10" beside it)
    EXPECT(plain({{FX_SUN, 15.f, 12, 0}, {FX_FEAR, 9.f, 0, 30}}) == "Does 15 points of sun damage in 12 feet. Undead flee for 30 seconds."); // it has no magnitude
    EXPECT(plain({{FX_FIRE, 10.f, 0, 0}, {FX_WARD, 0.f, 0, 12}}) == "+10 Fire Damage. Ward 12 secs");
    EXPECT(plain({{FX_WARD, 0.f, 0, 60}}) == "Ward 1 min" && plain({{FX_WARD, 0.f, 0, 7200}}) == "Ward 2 hours");
    EXPECT(plain({{FX_HIDDEN, 5.f, 0, 0}}).empty());
}
// A form list is read whole: the thing at its end is in it too.
static void long_lists() {
    EXPECT(ui_item_in_list(ROCK, "MISC", FLST_LONG) && !ui_item_in_list(ROSE, "MISC", FLST_LONG) && ui_item_in_list(ROSE, "MISC", FLST_FLOWERS));
}
static std::string s_pak; // records.osk
// The card cannot be read as a book is opened: it opens, and its text is there as soon as the card is.
static void book_when_the_card_is_away() {
    std::ifstream in(s_pak, std::ios::binary);
    const std::string whole((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::ofstream(s_pak, std::ios::binary | std::ios::trunc).close();
    EXPECT(osk_ui_open_book(NOTE, 0, 0, 0) && up(OSK_UI_BOOK));
    for (int i = 0; i < 5; i++) step(0, .3f);
    EXPECT(!*osk_ui_book_text(nullptr));
    std::ofstream(s_pak, std::ios::binary | std::ios::trunc) << whole;
    for (int i = 0; i < 5; i++) step(0, .3f);
    EXPECT(*osk_ui_book_text(nullptr));
    leave();
}
static void book_menu() {
    EXPECT(osk_ui_open_book(BLANK, 0, 0, 0) && up(OSK_UI_BOOK) && !strcmp(osk_ui_book_text(nullptr), "")); // nothing written: empty pages (a map is one)
    leave();
    EXPECT(osk_ui_open_book(BOOK, 0xB00C, 1, 0) && up(OSK_UI_BOOK));
    EXPECT(count(s_sounds, "ITMBookOpenSD") == 1);
    OskUiBookPose pose{};
    osk_ui_book_pose(&pose);
    EXPECT(!pose.note && pose.model == 1);
    const char *next = "ITMBookPageTurnForwardSD", *prev = "ITMBookPageTurnBackwardSD";
    step(OSK_BTN_LEFT);
    EXPECT(count(s_sounds, prev) == 0); // the first page
    step(OSK_BTN_RIGHT), step(OSK_BTN_R);
    EXPECT(count(s_sounds, next) == 2);
    step(OSK_BTN_RIGHT); // two pages at a time: 4 was the last
    EXPECT(count(s_sounds, next) == 2);
    step(OSK_BTN_L), step(OSK_BTN_LEFT), step(OSK_BTN_LEFT);
    EXPECT(count(s_sounds, prev) == 2 && osk_ui_screen() == OSK_UI_BOOK);
    s_take_book = 0;
    EXPECT(step(OSK_BTN_CROSS).action == OSK_UI_ACT_RESUME && s_take_book == 0xB00C && osk_ui_screen() == OSK_UI_NONE);
    EXPECT(count(s_sounds, "ITMBookCloseSD") == 1);
    leave();
    s_take_book = 0;
    EXPECT(osk_ui_open_book(NOTE, 0, 0, 0) && up(OSK_UI_BOOK)); // one sheet at a time, and there is nothing to take
    for (int i = 0; i < 6; i++) step(OSK_BTN_RIGHT);
    EXPECT(count(s_sounds, "ITMNotePageTurn") == 4);
    step(OSK_BTN_CROSS);
    EXPECT(osk_ui_screen() == OSK_UI_BOOK && !s_take_book);
    step(OSK_BTN_CIRCLE);
    EXPECT(osk_ui_screen() == OSK_UI_NONE && count(s_sounds, "ITMNoteClose") == 1);
    leave();
    // from the inventory the game is asked first: a tome is learnt instead of read, a skill book is both
    static std::vector<u32> read;
    read.clear();
    osk_ui_set_book_hook([](u32 form) { read.push_back(form); return (int)(form != TOME); });
    OskInventory *inv = osk_inv_player();
    osk_inv_clear(inv);
    osk_inv_add(inv, TOME, 1, 0), osk_inv_add(inv, BOOK, 1, 0);
    osk_inv_add(inv, SCROLL, 1, 0);
    osk_ui_open_inventory();
    EXPECT(up(OSK_UI_INVENTORY));
    // issue #195: what a scroll and a spell tome do stands on their cards, those of a potion; a book has none of it
    auto field = [&](u32 form, const char *k) {
        OskInvStack st{};
        st.form = form, st.count = 1;
        return std::string(swf_tostr(ui_swf.p, swf_get(ui_swf.p, ui_swf_item_info(&st), k)));
    };
    EXPECT(field(SCROLL, "type") == "6" && field(SCROLL, "effects").find("Fire Damage") != std::string::npos && field(SCROLL, "effects").find("40") != std::string::npos);
    EXPECT(field(TOME, "type") == "6" && field(TOME, "effects").find("Fire Damage") != std::string::npos && field(TOME, "skillName") == "Destruction");
    EXPECT(field(BOOK, "type") == "4" && field(BOOK, "effects").empty());
    SwfResult r{};
    ui_swf.out = &r;
    ui_inv_activate_stack((u32)osk_inv_find(inv, TOME));
    EXPECT(read == std::vector<u32>{TOME} && !r.done);
    ui_inv_activate_stack((u32)osk_inv_find(inv, BOOK));
    EXPECT(read.size() == 2 && read[1] == BOOK && r.done && r.to == OSK_UI_BOOK);
    ui_swf.out = nullptr;
    osk_ui_set_book_hook(nullptr);
    leave();
    // once it is read, the inventory is where it was: in the same list, on the same row
    osk_ui_open_inventory();
    EXPECT(up(OSK_UI_INVENTORY) && shown("Menu_mc.items") != "1");
    s_on_told = [](const std::string &what, int, const SwfVal *) { if (what == "AttemptEquip") ui_inv_activate_stack((u32)osk_inv_find(osk_inv_player(), BOOK)); };
    step(OSK_BTN_L);
    s_on_told = nullptr;
    EXPECT(up(OSK_UI_BOOK));
    step(OSK_BTN_CIRCLE);
    EXPECT(up(OSK_UI_INVENTORY) && shown("Menu_mc.RestoreIndices") == "7" && shown("Menu_mc.items") == "1");
    EXPECT(count(s_sounds, "UIInventoryOpenSD") == 1);
    leave();
}

static void wait_menu() {
    for (int sleep = 0; sleep < 2; sleep++) {
        osk_ui_open_wait(sleep);
        EXPECT(up(OSK_UI_WAIT));
        static double moved;
        put("SleepWaitMenu_mc.HoursSlider.value", swf_num(1));
        put("SleepWaitMenu_mc.modifySliderValue", swf_func(ui_swf.p, [](SwfPlayer *p, SwfVal, int, const SwfVal *a) { moved = swf_tonum(p, a[0]); return swf_undef(); }));
        const std::pair<u32, int> k[] = {{OSK_BTN_RIGHT, 1}, {OSK_BTN_LEFT, -1}, {OSK_BTN_R, 4}, {OSK_BTN_L, -4}};
        for (auto &b : k) {
            step(b.first);
            EXPECT(moved == b.second);
        }
        EXPECT(osk_ui_wait_fade() == 0.f && step().action == OSK_UI_ACT_NONE); // nothing passes before the choice
        ask("OK", {sleep ? 24. : 3.});
        const int hours = sleep ? 24 : 3;
        std::vector<int> slots;
        f32 t = 0, first = 0, last = 0;
        for (; t < 30 && osk_ui_screen() == OSK_UI_WAIT; t += .05f) {
            const OskUiEvent e = step(0, .05f);
            if (e.action != OSK_UI_ACT_WAIT_HOUR) continue;
            if (slots.empty()) first = t;
            last = t;
            EXPECT(osk_ui_wait_fade() == 1.f);
            slots.push_back(e.slot);
            if ((int)slots.size() < hours) EXPECT(shown("SleepWaitMenu_mc.HoursSlider.value") == std::to_string(hours - (int)slots.size()));
        }
        EXPECT((int)slots.size() == hours && osk_ui_screen() == OSK_UI_NONE && osk_ui_wait_fade() == 0.f);
        for (int i = 0; i < (int)slots.size(); i++)
            EXPECT(slots[(size_t)i] == ((sleep ? OSK_UI_HOUR_ASLEEP : 0) | (i == 0 ? OSK_UI_HOUR_FIRST : 0) | (i == hours - 1 ? OSK_UI_HOUR_LAST : 0)));
        EXPECT_NEAR(first, 1.05, .11); // the screen goes black (0.7 s), then 0.4 s an hour
        EXPECT_NEAR(last - first, .4 * (hours - 1), .11);
        leave();
    }
    osk_ui_open_wait(0);
    EXPECT(up(OSK_UI_WAIT));
    ask("OK", {10});
    int n = 0;
    for (int i = 0; i < 40; i++) n += step(0, .05f).action == OSK_UI_ACT_WAIT_HOUR;
    EXPECT(n == 3);
    step(OSK_BTN_CIRCLE); // up early
    EXPECT(osk_ui_screen() == OSK_UI_NONE && osk_ui_wait_fade() == 0.f);
    leave();
}

static void training_menu() {
    const int k = OSK_AV_ONE_HANDED - OSK_AV_FIRST_SKILL;
    OskInventory *inv = osk_inv_player();
    osk_inv_clear(inv);
    osk_skills_init(&s_sk);
    osk_skills_set_base(&s_sk, k, 49);
    const struct { f32 level; s32 cost; } price[] = {{15, 200}, {49, 540}, {50, 550}, {51, 1580}, {75, 2300}, {76, 3850}, {89, 4500}};
    for (auto &p : price) EXPECT(ui_train_cost(p.level) == p.cost); // 10 / 30 / 50 a level, and 50
    osk_inv_add(inv, OSK_FORM_GOLD, 2000, 0);
    osk_ui_open_train(k, 75, "One-Handed");
    EXPECT(up(OSK_UI_TRAIN));
    for (const char *f : {"SkillName", "TimesTrained", "TrainCost", "CurrentGold"}) put((std::string("TrainingMenuObj.TrainingCard.") + f + ".text").c_str(), swf_undef());
    ask("Train");
    EXPECT(osk_skills_base(&s_sk, k) == 50 && osk_inv_count(inv, OSK_FORM_GOLD) == 1460 && s_sk.trained == 1);
    EXPECT(shown("TrainingMenuObj.TrainingCard.SkillName.text") == "One-Handed 50" && shown("TrainingMenuObj.TrainingCard.TimesTrained.text") == "1/5" &&
           shown("TrainingMenuObj.TrainingCard.TrainCost.text") == "550" && shown("TrainingMenuObj.TrainingCard.CurrentGold.text") == "1460");
    step(OSK_BTN_CROSS);
    EXPECT(osk_skills_base(&s_sk, k) == 51 && osk_inv_count(inv, OSK_FORM_GOLD) == 910);
    step(OSK_BTN_CROSS); // 1580 now
    EXPECT(osk_skills_base(&s_sk, k) == 51 && osk_inv_count(inv, OSK_FORM_GOLD) == 910 && said("insufficient gold"));
    osk_inv_add(inv, OSK_FORM_GOLD, 100000, 0);
    for (int i = 0; i < 3; i++) step(OSK_BTN_CROSS);
    EXPECT(osk_skills_base(&s_sk, k) == 54 && s_sk.trained == 5);
    const s32 gold = osk_inv_count(inv, OSK_FORM_GOLD);
    step(OSK_BTN_CROSS); // five a level
    EXPECT(osk_skills_base(&s_sk, k) == 54 && osk_inv_count(inv, OSK_FORM_GOLD) == gold && said("You must level up to train more"));
    s_sk.trained = 0, s_notices.clear();
    osk_skills_set_base(&s_sk, k, 75); // as good as the teacher
    step(OSK_BTN_CROSS);
    EXPECT(osk_skills_base(&s_sk, k) == 75 && osk_inv_count(inv, OSK_FORM_GOLD) == gold && said("cannot help you train any higher"));
    step(OSK_BTN_CIRCLE);
    EXPECT(osk_ui_screen() == OSK_UI_NONE);
    leave();
}

static void skills_menu() {
    const int k = OSK_AV_ENCHANTING - OSK_AV_FIRST_SKILL;
    osk_skills_init(&s_sk);
    s_sk.perk_points = 3;
    osk_ui_open(OSK_UI_SKILLS);
    EXPECT(up(OSK_UI_SKILLS));
    auto name = [] { return s_told["SetDescriptionCard"].size() > 4 ? s_told["SetDescriptionCard"][1] : std::string(); };
    auto needs = [] { return s_told["SetDescriptionCard"].size() > 4 ? s_told["SetDescriptionCard"][4] : std::string(); };
    // once around the ring, both ways
    step(OSK_BTN_RIGHT);
    const std::string second = name();
    std::set<std::string> seen{second};
    for (int i = 0; i < 17; i++) step(OSK_BTN_RIGHT), seen.insert(name());
    EXPECT(seen.size() == 18 && name() == "Enchanting");
    step(OSK_BTN_RIGHT);
    EXPECT(name() == second);
    step(OSK_BTN_LEFT), step(OSK_BTN_TRIANGLE);
    EXPECT(name() == "Enchanting" && !osk_ui_box_active()); // legendary only from 100
    // among its stars
    step(OSK_BTN_UP);
    EXPECT(name() == "Sparks (0/2)" && s_told["SetDescriptionCard"][0] == "true");
    step(OSK_BTN_UP);
    EXPECT(name() == "Blaze" && needs().find("40") != std::string::npos);
    step(OSK_BTN_CROSS);
    EXPECT(!osk_ui_box_active() && count(s_sounds, "UIMenuCancel") == 1); // locked
    step(OSK_BTN_DOWN), step(OSK_BTN_CROSS);
    EXPECT(osk_ui_box_active() && answer_box(1) && s_sk.perk_count == 0 && s_sk.perk_points == 3); // No
    step(OSK_BTN_CROSS);
    EXPECT(osk_ui_box_active() && answer_box(0));
    step();
    EXPECT(osk_skills_has_perk(&s_sk, PERK_A1) && s_sk.perk_points == 2 && name() == "Sparks (1/2)" && needs().find("20") != std::string::npos);
    step(OSK_BTN_CROSS); // the second rank needs 20
    EXPECT(!osk_ui_box_active());
    osk_skills_set_base(&s_sk, k, 40);
    step(), step(OSK_BTN_UP), step(OSK_BTN_CROSS);
    EXPECT(name() == "Blaze" && osk_ui_box_active() && answer_box(0) && osk_skills_has_perk(&s_sk, PERK_B) && s_sk.perk_points == 1);
    s_sk.perk_points = 0, step(), step(OSK_BTN_DOWN), step(OSK_BTN_CROSS); // open, but no point left
    EXPECT(!osk_ui_box_active() && !osk_skills_has_perk(&s_sk, PERK_A2));
    // legendary: back to 15, the points come back, once
    osk_skills_set_base(&s_sk, k, 100);
    step(), step(OSK_BTN_CIRCLE), step(OSK_BTN_TRIANGLE);
    EXPECT(osk_ui_box_active() && answer_box(1) && osk_skills_base(&s_sk, k) == 100);
    step(OSK_BTN_TRIANGLE);
    EXPECT(osk_ui_box_active() && answer_box(0));
    EXPECT(osk_skills_base(&s_sk, k) == 15 && s_sk.legendary[k] == 1 && s_sk.perk_points == 2 && s_sk.perk_count == 0);
    // a new level: one attribute, Health first
    const struct { u32 way; int n; int attr; } pick[] = {{0, 0, 0}, {OSK_BTN_LEFT, 1, 1}, {OSK_BTN_LEFT, 3, 1}, {OSK_BTN_RIGHT, 1, 2}};
    for (auto &p : pick) {
        const u32 level = s_sk.level, points = s_sk.perk_points, before = s_sk.attribute_ups[p.attr];
        s_sk.level_xp = osk_skills_level_xp_needed(&s_sk) + 1;
        EXPECT(osk_skills_level_waiting(&s_sk));
        for (int i = 0; i < 60; i++) step(0, 1.f / 30.f), std::this_thread::sleep_for(std::chrono::milliseconds(2));
        for (int i = 0; i < p.n; i++) step(p.way);
        EXPECT(s_sk.level == level);
        step(OSK_BTN_CROSS);
        EXPECT(s_sk.level == level + 1 && s_sk.perk_points == points + 1 && s_sk.attribute_ups[p.attr] == before + 1 && !osk_skills_level_waiting(&s_sk));
        step(), step();
    }
    EXPECT(s_sk.attribute_ups[0] == 1 && s_sk.attribute_ups[1] == 2 && s_sk.attribute_ups[2] == 1);
    step(OSK_BTN_CIRCLE);
    EXPECT(osk_ui_screen() == OSK_UI_TWEEN);
    leave();
}

static OskUiLockPose lock_at() { OskUiLockPose p{}; osk_ui_lock_pose(&p); return p; }
static void lock_menu() {
    OskInventory *inv = osk_inv_player();
    osk_skills_init(&s_sk);
    srand(7);
    int stuck = 0;
    for (int lock = 0; lock < 4; lock++) {
        osk_inv_clear(inv);
        osk_inv_add(inv, PICK, 60, 0);
        s_picked = s_broken = 0;
        osk_ui_open_lock(0x10C, 1);
        EXPECT(up(OSK_UI_LOCK));
        for (int i = 0; i < 40; i++) step();
        // from one end to the other, a try every 8 degrees
        f32 farthest = 0;
        for (f32 at = -88; at <= 88 && osk_ui_screen() == OSK_UI_LOCK; at += 8) {
            for (int i = 0; i < 400 && std::fabs(lock_at().pick - at) > 2; i++) {
                const f32 d = at - lock_at().pick;
                step(0, 1.f / 60.f, 0, std::fabs(d) > 12 ? (d > 0 ? 1.f : -1.f) : (d > 0 ? .4f : -.4f));
            }
            for (int i = 0; i < 70 && osk_ui_screen() == OSK_UI_LOCK; i++) step(0, 1.f / 60.f, OSK_BTN_CROSS), farthest = std::max(farthest, lock_at().turn);
            if (osk_ui_screen() != OSK_UI_LOCK) break;
            stuck += lock_at().turn < 1;
            for (int i = 0; i < 80; i++) step(0, 1.f / 60.f);
        }
        EXPECT(s_picked == 0x10C && osk_ui_screen() == OSK_UI_NONE && farthest == 1);
        EXPECT(count(s_sounds, "UILockpickingUnlock") == 1 && (u32)osk_inv_count(inv, PICK) == 60 - s_broken);
        leave();
    }
    EXPECT(stuck > 0); // the place matters
    // forced at the wrong place a pick breaks, sooner in a master's lock; the last one ends it
    f32 lasts[2];
    for (int m = 0; m < 2; m++) {
        osk_inv_clear(inv);
        osk_inv_add(inv, PICK, 1, 0);
        s_broken = 0, s_picked = 0;
        do { // not where it happens to open
            leave(), osk_ui_open_lock(0x10D, m ? 100 : 1);
            EXPECT(up(OSK_UI_LOCK));
            for (int i = 0; i < 40; i++) step();
            for (int i = 0; i < 45; i++) step(0, 1.f / 60.f, OSK_BTN_CROSS);
        } while (lock_at().turn > .5f && !s_broken && (osk_inv_count(inv, PICK) == 1));
        f32 t = 0.75f;
        for (; t < 6 && !s_broken; t += 1.f / 60.f) step(0, 1.f / 60.f, OSK_BTN_CROSS);
        lasts[m] = t;
        EXPECT(s_broken == 1 && osk_inv_count(inv, PICK) == 0 && !s_picked);
        for (int i = 0; i < 60; i++) step();
        EXPECT(osk_ui_screen() == OSK_UI_NONE && said("out of lockpicks"));
        leave();
    }
    EXPECT(lasts[0] > 1.9f && lasts[1] < 1.2f);
    osk_inv_clear(inv);
    osk_inv_add(inv, PICK, 1, 0), osk_inv_add(inv, SKELETON_KEY, 1, 0);
    s_broken = 0;
    osk_ui_open_lock(0x10E, 100);
    EXPECT(up(OSK_UI_LOCK));
    for (int i = 0; i < 400; i++) step(0, 1.f / 30.f, OSK_BTN_CROSS);
    EXPECT(!s_broken && osk_inv_count(inv, PICK) == 1);
    leave();
}

static int row_of(u32 form) {
    for (u32 i = 0; i < craft.n; i++) if (craft.row[i].form == form) return (int)i;
    return -1;
}
static u32 made_of(u32 base) { // the thing the player made
    const OskInventory *inv = osk_inv_player();
    for (u32 i = 0; i < inv->n; i++) if (osk_item_made(inv->s[i].form) && (!base || osk_item_base(inv->s[i].form) == base)) return inv->s[i].form;
    return 0;
}
static void crafting_menu() {
    OskInventory *inv = osk_inv_player();
    osk_skills_init(&s_sk);
    EXPECT(!osk_ui_open_craft(ROCK));
    // alchemy: 4 x (1 + 0.5 x skill / 100) at skill 15 = 4.3 times the ingredient's 10
    osk_inv_clear(inv);
    osk_inv_add(inv, HERB_A, 2, 0), osk_inv_add(inv, HERB_B, 1, 0);
    EXPECT(osk_ui_open_craft(LAB) && up(OSK_UI_CRAFT) && craft.n == 2);
    ask("ChooseItem", {(double)row_of(HERB_A)});
    s_made_form = 0;
    ask("CraftButtonPress"); // one is not enough
    EXPECT(!s_made_form && osk_inv_count(inv, HERB_A) == 2);
    ask("ChooseItem", {(double)row_of(HERB_B)});
    step(OSK_BTN_SQUARE);
    const OskMadeItem *m = osk_item_made(s_made_form);
    EXPECT(m && m->kind == OSK_ITEM_POTION && m->n == 1 && m->fx[0].mgef == FX_HEAL && m->fx[0].magnitude == 43 && !strcmp(m->name, "Potion of Restore Health"));
    EXPECT(osk_inv_count(inv, HERB_A) == 1 && osk_inv_count(inv, HERB_B) == 0 && osk_inv_count(inv, s_made_form) == 1);
    EXPECT(s_made_skill == OSK_AV_ALCHEMY && m && s_made_xp == (f32)m->value && (osk_ingr_known(HERB_A) & 1) && (osk_ingr_known(HERB_B) & 1));
    EXPECT(osk_ui_box_active() && answer_box(0)); // what was discovered
    leave();
    // what makes nothing is used up, and still teaches a little
    osk_inv_add(inv, HERB_C, 1, 0);
    EXPECT(osk_ui_open_craft(LAB) && up(OSK_UI_CRAFT) && craft.n == 2);
    for (u32 f : {(u32)HERB_A, (u32)HERB_C}) ask("ChooseItem", {(double)row_of(f)});
    s_made_skill = 0, s_made_xp = 0, s_made_form = ~0u, s_sounds.clear();
    step(OSK_BTN_SQUARE);
    EXPECT(!s_made_form && s_made_skill == OSK_AV_ALCHEMY && s_made_xp == 5 && osk_inv_count(inv, HERB_A) == 0 && osk_inv_count(inv, HERB_C) == 0);
    EXPECT(count(s_sounds, "UIAlchemyFail") == 1 && count(s_sounds, "UIAlchemyCreatePotion") == 0);
    leave();
    osk_inv_add(inv, HERB_C, 1, 0), osk_inv_add(inv, HERB_D, 1, 0);
    EXPECT(osk_ui_open_craft(LAB) && up(OSK_UI_CRAFT));
    for (u32 f : {(u32)HERB_C, (u32)HERB_D}) ask("ChooseItem", {(double)row_of(f)});
    s_sounds.clear(), step(OSK_BTN_SQUARE);
    EXPECT(osk_items_kind(s_made_form) == OSK_ITEM_POISON && count(s_sounds, "UIAlchemyCreatePoison") == 1 && count(s_sounds, "UIAlchemyCreatePotion") == 0);
    EXPECT(osk_ui_box_active() && answer_box(0));
    leave();
    // the grindstone: Smithing 50 without a perk makes it Superior (2), from its value of 100
    osk_inv_clear(inv);
    osk_inv_add(inv, SWORD, 1, 0);
    osk_skills_set_base(&s_sk, OSK_AV_SMITHING - OSK_AV_FIRST_SKILL, 50);
    EXPECT(osk_ui_open_craft(STONE) && up(OSK_UI_CRAFT) && craft.n == 1 && !craft.row[0].ok);
    ask("ChooseItem", {0});
    EXPECT(said("lack the required components"));
    osk_inv_add(inv, INGOT, 1, 0), step();
    ask("ChooseItem", {0}), step(OSK_BTN_SQUARE);
    EXPECT(osk_ui_box_active() && answer_box(0));
    m = osk_item_made(made_of(SWORD));
    EXPECT(m && m->quality == 2 && osk_inv_find(inv, SWORD) < 0 && osk_inv_count(inv, SWORD) == 1 && osk_inv_count(inv, INGOT) == 0 && s_made_skill == OSK_AV_SMITHING);
    EXPECT_NEAR(s_made_xp, .2 * (8 * std::pow(100., .6) + 25), .05);
    step();
    EXPECT(craft.n == 1 && !craft.row[0].ok); // no better at this skill, and it says so, parts or not
    osk_inv_add(inv, INGOT, 3, 0), step();
    ask("ChooseItem", {0});
    EXPECT(said("lack the required skill") && !osk_ui_box_active());
    leave();
    // a better smith improves it again, as often as he gets better (issue #297); what was found enchanted as what it was made after
    for (const auto &[skill, quality] : {std::pair{70, 3u}, std::pair{100, 4u}}) {
        osk_skills_set_base(&s_sk, OSK_AV_SMITHING - OSK_AV_FIRST_SKILL, skill);
        EXPECT(osk_ui_open_craft(STONE) && up(OSK_UI_CRAFT) && craft.n == 1 && craft.row[0].ok);
        ask("ChooseItem", {0}), step(OSK_BTN_SQUARE);
        EXPECT(osk_ui_box_active() && answer_box(0));
        m = osk_item_made(made_of(SWORD));
        EXPECT(m && m->quality == quality && osk_inv_count(inv, SWORD) == 1);
        leave();
    }
    osk_inv_add(inv, FOUND_BLADE, 1, 0), osk_inv_add(inv, FIRE_SWORD, 1, 0);
    EXPECT(osk_ui_open_craft(STONE) && up(OSK_UI_CRAFT) && craft.n == 2);
    ask("ChooseItem", {(double)row_of(FIRE_SWORD)}), step(OSK_BTN_SQUARE);
    EXPECT(osk_ui_box_active() && answer_box(0));
    m = osk_item_made(made_of(FIRE_SWORD));
    EXPECT(m && m->quality == 4 && ui_item_ench(made_of(FIRE_SWORD)) == ENCH_FIRE);
    leave();
    // the enchanter: the gem gives the charge, the skill the magnitude, at its most unless the slider is moved
    osk_ench_learn(ENCH_FIRE);
    for (u32 gem : {(u32)GEM_GRAND, (u32)GEM_PETTY}) {
        osk_inv_clear(inv);
        osk_inv_add(inv, SWORD, 1, 0), osk_inv_add(inv, gem, 1, 0);
        EXPECT(osk_ui_open_craft(TABLE) && up(OSK_UI_CRAFT) && craft.n == 3);
        for (u32 f : {(u32)SWORD, (u32)ENCH_FIRE, gem}) ask("ChooseItem", {(double)row_of(f)}), ask("SliderClose", {1});
        step(OSK_BTN_SQUARE);
        if (osk_ui_box_active()) EXPECT(answer_box(0));
        m = osk_item_made(made_of(SWORD));
        EXPECT(m && m->ench == ENCH_FIRE && m->max_charge == (gem == GEM_GRAND ? 3000.f : 250.f) && m->fx[0].magnitude == 20);
        EXPECT(m && m->charge_cost > 1 && osk_inv_count(inv, gem) == 0 && osk_inv_find(inv, SWORD) < 0 && osk_inv_count(inv, SWORD) == 1 && s_made_skill == OSK_AV_ENCHANTING);
        leave();
    }
}

// ---- trading: what the movie is told to multiply values by
static void barter_menu() {
    static f32 s_bonus; // no potions or enchantments here: a blessing
    auto set_speech = [](int v) { s_sk.base[OSK_AV_SPEECHCRAFT - OSK_AV_FIRST_SKILL] = (f32)v; };
    auto prices = [&](u32 ref, int opposite, f32 &buy, f32 &sell) {
        osk_ui_set_blessing_mods(s_bonus, 0, 0, 0);
        OskUiBarter b{};
        b.chest = 0x7001, b.name = "Trader", b.merchant_ref = ref, b.opposite_sex = (u8)opposite;
        s_told.clear();
        EXPECT(osk_ui_open_barter(&b));
        EXPECT(up(OSK_UI_BARTER));
        ui_swf.menu->open(); // once more: now it is heard
        const auto &v = s_told["SetBarterMultipliers"];
        EXPECT(v.size() == 2);
        buy = v.size() == 2 ? (f32)atof(v[0].c_str()) : 0, sell = v.size() == 2 ? (f32)atof(v[1].c_str()) : 0;
        leave();
    };
    const OskPlayerSkills keep = s_sk;
    f32 buy, sell, b, s;
    s_ctx.perks = nullptr;
    for (int sp : {15, 60, 100}) { // the engine's formula, not one of the menu's own
        set_speech(sp);
        osk_merchant_prices((f32)sp, nullptr, 0, &b, &s);
        prices(0x14, 0, buy, sell);
        EXPECT_NEAR(buy, b, 1e-4); EXPECT_NEAR(sell, s, 1e-4);
        EXPECT_NEAR(buy, 3.3 - 1.3 * sp / 100, 1e-4);
    }
    // the perks by name: Haggling's first two ranks, Allure with the other sex only (2 x 0.87 x 0.91, 0.5 x 1.15 x 1.1)
    osk_skills_add_perk(&s_sk, OSK_PERK_HAGGLING_1), osk_skills_add_perk(&s_sk, OSK_PERK_HAGGLING_2), osk_skills_add_perk(&s_sk, OSK_PERK_ALLURE);
    prices(0, 0, buy, sell);
    EXPECT_NEAR(buy, 1.74, 1e-4); EXPECT_NEAR(sell, .575, 1e-4);
    prices(0, 1, buy, sell);
    EXPECT_NEAR(buy, 1.5834, 1e-4); EXPECT_NEAR(sell, .6325, 1e-4);
    s_bonus = 10; // better by a tenth each way
    prices(0, 0, buy, sell);
    EXPECT_NEAR(buy, 1.566, 1e-4); EXPECT_NEAR(sell, .6325, 1e-4);
    s_bonus = 80; // never below what a thing is worth
    prices(0, 1, buy, sell);
    EXPECT_NEAR(buy, 1.05, 1e-4); EXPECT_NEAR(sell, 1, 1e-4);
    s_bonus = 0;
    // the same perks by their entries: whatever the records say, and only once
    static OskPerkActive act[8];
    static u32 ids[8];
    static OskPerkOwner own;
    static OskPerkFns fns{};
    osk_perks_init(&own, 0x14, osk_perk_table(), &fns, act, 8, ids, 8);
    s_ctx.perks = &own;
    prices(0x7002, 1, buy, sell);
    EXPECT_NEAR(buy, 2, 1e-4); EXPECT_NEAR(sell, .5, 1e-4); // an owner without entries: has_perk is not asked too
    EXPECT(osk_perks_add(&own, PERK_B, 1));
    osk_merchant_prices(100, &own, 0x7002, &b, &s);
    prices(0x7002, 1, buy, sell);
    EXPECT_NEAR(buy, 1.6, 1e-4); EXPECT_NEAR(sell, .625, 1e-4);
    EXPECT_NEAR(buy, b, 1e-4); EXPECT_NEAR(sell, s, 1e-4);
    prices(0, 1, buy, sell);
    EXPECT_NEAR(buy, 1.5834, 1e-4); // nobody to test the entries' conditions on
    s_ctx.perks = nullptr;
    s_sk = keep;
}

// ---- pickpocketing: what is shown is what is rolled
struct Picked { int n, ok; u32 ref, form; s32 count, value; };
static Picked s_pocket;
static const char *const SELECTED = "Menu_mc.InventoryLists_mc.ItemsListHolder.List_mc.iSelectedIndex";
static void pickpocket_menu() {
    const OskPlayerSkills keep = s_sk;
    OskInventory *inv = osk_inv_player();
    osk_ui_set_pickpocket_cb([](u32 ref, int ok, u32 form, s32 count, s32 value) { s_pocket = Picked{s_pocket.n + 1, ok, ref, form, count, value}; });
    auto &base = s_sk.base[OSK_AV_PICKPOCKET - OSK_AV_FIRST_SKILL];
    u32 ref = 0xB000;
    OskInventory *his = nullptr;
    auto open = [&](u32 form, s32 n, u16 flags, bool mine = false) { // his pocket with one thing in it, or a thing of the player's
        leave();
        osk_inv_clear(inv);
        his = osk_loot_open(++ref, 0, OSK_CONT_KIND_CONTAINER);
        osk_inv_clear(his);
        osk_inv_add(mine ? inv : his, form, n, flags);
        s_pocket = {};
        osk_ui_set_pickpocket(1, ref, 15, 0, 0);
        EXPECT(osk_ui_open_container(ref, 0, OSK_CONT_KIND_CONTAINER, 1, "Target", 0) && up(OSK_UI_CONTAINER));
        put(SELECTED, swf_num(0));
    };
    auto item = [](u32 f) { OskItemInfo it; osk_items_get(f, &it); return it; };
    OskItemInfo rose = item(ROSE), relic = item(RELIC);
    int took = 0, caught = 0;
    for (int skill : {15, 30, 100}) {
        base = (f32)skill;
        OskPickpocketParams p{};
        p.player_skill = (f32)skill, p.target_skill = 15, p.item_value = 30, p.item_weight = 1;
        for (unsigned seed = 1; seed <= 12; seed++) {
            open(ROSE, 1, 0);
            const int pct = osk_ui_pickpocket_chance(&rose, 1, 15, 0, 0);
            EXPECT(pct > 0 && std::fabs(pct - osk_crime_pickpocket_chance(&p)) <= .5f + 1e-3f);
            srand(seed);
            const bool ok = rand() % 100 < osk_crime_pickpocket_chance(&p);
            srand(seed);
            ask("ItemTransfer", {1});
            ok ? took++ : caught++;
            EXPECT(s_pocket.n == 1 && s_pocket.ok == ok && s_pocket.ref == ref && s_pocket.form == ROSE && s_pocket.count == 1 && s_pocket.value == 30);
            EXPECT(osk_inv_count(inv, ROSE) == ok && osk_inv_count(his, ROSE) == !ok); // who is caught has nothing
            EXPECT(said("caught pickpocketing") == !ok);
        }
    }
    EXPECT(took > 5 && caught > 5);
    // too precious: never; a number past the stack asks for the stack
    base = 15;
    open(RELIC, 1, 0);
    EXPECT(osk_ui_pickpocket_chance(&relic, 1, 15, 0, 0) == 0);
    ask("ItemTransfer", {1});
    EXPECT(s_pocket.n == 1 && !s_pocket.ok && osk_inv_count(his, RELIC) == 1);
    base = 100;
    srand(3);
    open(LILY, 2, 0);
    osk_inv_add(his, SWORD, 1, 0); // moves up into its place
    step();
    ask("ItemTransfer", {2147483647});
    EXPECT(s_pocket.n == 1 && s_pocket.form == LILY && s_pocket.count == 2 && s_pocket.value == 8);
    // what is in the hand is only shown to who has Misdirection
    for (int perk = 0; perk < 2; perk++) {
        if (perk) osk_skills_add_perk(&s_sk, OSK_PERK_MISDIRECTION);
        open(SWORD, 1, 0);
        his->s[0].flags |= OSK_INVF_EQUIPPED, his->revision++;
        step();
        const std::string LIST = "Menu_mc.InventoryLists_mc.ItemsListHolder.List_mc.entryList";
        EXPECT((shown((LIST + ".length").c_str()) == "0") == !perk);
        EXPECT(!perk || shown((LIST + ".0.pickpocketChance").c_str()) != "0");
        if (!perk) ask("ItemTransfer", {1});
        EXPECT(!s_pocket.ok && osk_inv_count(his, SWORD) == 1);
    }
    // nor what the game says is on them; a second one is
    s_sk = keep;
    osk_ui_set_worn_fn([](u32, u32 form) { return (int)(form == SWORD); });
    for (s32 n : {1, 2}) {
        open(SWORD, n, 0), his->revision++, step();
        EXPECT(shown("Menu_mc.InventoryLists_mc.ItemsListHolder.List_mc.entryList.length") == (n == 1 ? "0" : "1"));
        if (n == 2) EXPECT(shown("Menu_mc.InventoryLists_mc.ItemsListHolder.List_mc.entryList.0.count") == "1");
    }
    osk_ui_set_worn_fn(nullptr);
    // all at once is no way to do it
    open(ROSE, 1, 0);
    ask("TakeAllItems");
    EXPECT(s_pocket.n == 0 && osk_inv_count(his, ROSE) == 1);
    osk_ui_set_pickpocket(0, 0, 0, 0, 0);
    osk_ui_set_pickpocket_cb(nullptr);
    s_sk = keep;
}

static void fill_up(OskInventory *inv, u32 but) { // every place but these taken
    for (u32 f = 0x4000; inv->n + but < inv->cap; f++) osk_inv_add(inv, f, 1, 0);
    EXPECT(inv->n + but == inv->cap);
}
static void trade_menu() {
    OskInventory *inv = osk_inv_player();
    OskUiBarter b{};
    b.chest = 0x7100, b.name = "Trader";
    auto open = [&] {
        leave();
        osk_inv_clear(inv);
        EXPECT(osk_ui_open_barter(&b));
        OskInventory *shop = ui_inv_container(nullptr);
        osk_inv_clear(shop);
        return shop;
    };
    OskInventory *shop = open();
    osk_inv_add(shop, ROSE, 3, 0), osk_inv_add(inv, GOLD, 100, 0);
    EXPECT(ui_inv_trade(1, 0, 5, 50) == 3); // three of five: three fifths of the price
    EXPECT(osk_inv_count(inv, ROSE) == 3 && osk_inv_count(inv, GOLD) == 70 && osk_inv_count(shop, GOLD) == 30);
    EXPECT(ui_inv_trade(1, (u32)osk_inv_find(shop, GOLD), 1, 71) == 0 && said("enough gold"));
    // a shop with little gold pays what it has; one with a price below nothing pays nothing
    const int at = osk_inv_find(inv, ROSE);
    static struct { u32 form, to; s32 n; } sold;
    osk_inv_set_left_fn([](u32 form, s32 n, u32 to) { sold = {form, to, n}; });
    EXPECT(ui_inv_trade(0, (u32)at, 1, 500) == 1 && sold.form == ROSE && sold.n == 1 && sold.to == b.chest); // the quests hear of it
    osk_inv_set_left_fn(nullptr);
    EXPECT( osk_inv_count(inv, GOLD) == 100 && osk_inv_count(shop, GOLD) == 0);
    EXPECT(ui_inv_trade(0, (u32)osk_inv_find(inv, ROSE), 1, -50) == 1 && osk_inv_count(inv, GOLD) == 100);
    EXPECT(ui_inv_trade(0, 999, 1, 5) == 0);
    // no place left for it: the gold stays too
    shop = open();
    osk_inv_add(shop, ROSE, 1, 0), osk_inv_add(inv, GOLD, 100, 0);
    fill_up(inv, 0);
    EXPECT(ui_inv_trade(1, 0, 1, 50) == 0 && osk_inv_count(inv, GOLD) == 100 && osk_inv_count(shop, GOLD) == 0 && osk_inv_count(shop, ROSE) == 1);
    leave();
    // a gift worth more than a number holds
    osk_inv_clear(inv);
    osk_inv_add(inv, RELIC, 50000000, 0);
    static s32 worth;
    OskUiGift g{};
    g.target_ref = 0xA0A9, g.name = "Friend", g.on_gift = [](void *, u32, u32, s32, s32 v) { worth = v; };
    EXPECT(osk_ui_open_gift(&g) && up(OSK_UI_GIFT));
    EXPECT(ui_inv_give_gift(0, 50000000) == 50000000 && worth == 0x7FFFFFFF);
    leave();
    osk_inv_clear(inv);
}

// ---- tempering and enchanting change the thing, they do not swap it for another
static void making_keeps() {
    const OskPlayerSkills keep = s_sk;
    OskInventory *inv = osk_inv_player();
    osk_skills_init(&s_sk);
    osk_skills_set_base(&s_sk, OSK_AV_SMITHING - OSK_AV_FIRST_SKILL, 50);
    auto sword = [&] {
        osk_inv_clear(inv);
        osk_inv_add(inv, SWORD, 1, OSK_INVF_STOLEN);
        OskItemExtra x{};
        x.has = OSK_XD_NAME;
        snprintf(x.name, sizeof x.name, "Widowmaker");
        return x;
    };
    OskItemExtra x = sword(), y;
    EXPECT(osk_inv_set_extra(inv, 0, &x) == 0);
    inv->s[0].flags |= OSK_INVF_EQUIPPED | OSK_INVF_EQUIP_L;
    osk_inv_add(inv, INGOT, 1, 0);
    EXPECT(osk_ui_open_craft(STONE) && up(OSK_UI_CRAFT) && craft.n == 1 && !strcmp(craft.row[0].name, "Widowmaker"));
    ask("ChooseItem", {0}), step(OSK_BTN_SQUARE);
    EXPECT(osk_ui_box_active() && answer_box(0));
    int at = osk_inv_find(inv, made_of(SWORD));
    EXPECT(at >= 0 && osk_inv_stack_extra(&inv->s[at], &y) == OSK_XD_NAME && !strcmp(y.name, "Widowmaker"));
    EXPECT(at >= 0 && (inv->s[at].flags & (OSK_INVF_EQUIPPED | OSK_INVF_EQUIP_L | OSK_INVF_EQUIP_R | OSK_INVF_STOLEN)) == (OSK_INVF_EQUIPPED | OSK_INVF_EQUIP_L | OSK_INVF_STOLEN));
    leave();
    // found already better than this smith can make it: he cannot improve it; worse: he can
    for (u32 q : {1u, 2u, 5u}) {
        x = sword();
        x.has = OSK_XD_HEALTH, x.health = osk_item_quality_health(q);
        EXPECT(osk_inv_set_extra(inv, 0, &x) == 0);
        osk_inv_add(inv, INGOT, 1, 0);
        EXPECT(osk_ui_open_craft(STONE) && up(OSK_UI_CRAFT) && craft.n == 1 && craft.row[0].ok == (q < 2));
        if (q < 2) {
            ask("ChooseItem", {0}), step(OSK_BTN_SQUARE);
            EXPECT(osk_ui_box_active() && answer_box(0));
            at = osk_inv_find(inv, made_of(SWORD));
            EXPECT(at >= 0 && osk_inv_stack_extra(&inv->s[at], nullptr) == 0 && osk_item_made(inv->s[at].form)->quality == 2); // not twice better
        }
        leave();
    }
    // the enchanter: the name stays unless another is given
    osk_ench_learn(ENCH_FIRE);
    x = sword();
    osk_inv_set_extra(inv, 0, &x);
    inv->s[0].flags |= OSK_INVF_EQUIPPED | OSK_INVF_EQUIP_R;
    osk_inv_add(inv, GEM_GRAND, 1, 0);
    EXPECT(osk_ui_open_craft(TABLE) && up(OSK_UI_CRAFT));
    for (u32 f : {(u32)SWORD, (u32)ENCH_FIRE, (u32)GEM_GRAND}) ask("ChooseItem", {(double)row_of(f)}), ask("SliderClose", {1});
    step(OSK_BTN_SQUARE);
    if (osk_ui_box_active()) EXPECT(answer_box(0));
    at = osk_inv_find(inv, made_of(SWORD));
    EXPECT(at >= 0 && osk_inv_stack_extra(&inv->s[at], &y) == OSK_XD_NAME && !strcmp(y.name, "Widowmaker"));
    EXPECT(at >= 0 && (inv->s[at].flags & OSK_INVF_EQUIP_R) && (inv->s[at].flags & OSK_INVF_STOLEN) && osk_inv_count(inv, GEM_GRAND) == 0);
    leave();
    // nowhere to put a potion: the herbs stay
    for (u32 room : {0u, 1u}) {
        osk_inv_clear(inv);
        osk_inv_add(inv, HERB_A, 2, 0), osk_inv_add(inv, HERB_B, 2, 0);
        fill_up(inv, room);
        s_made_form = 0;
        EXPECT(osk_ui_open_craft(LAB) && up(OSK_UI_CRAFT));
        for (u32 f : {(u32)HERB_A, (u32)HERB_B}) ask("ChooseItem", {(double)row_of(f)});
        ask("CraftButtonPress");
        if (osk_ui_box_active()) EXPECT(answer_box(0));
        EXPECT(osk_inv_count(inv, HERB_A) == 2 - (s32)room && osk_inv_count(inv, HERB_B) == 2 - (s32)room && (s_made_form != 0) == (room != 0));
        EXPECT(said("Inventory is full") == !room);
        leave();
    }
    osk_inv_clear(inv);
    s_sk = keep;
}

// ---- conversations
static std::vector<std::string> s_topics;
static int s_topic;
static bool s_real; // the original's own movie, when its data is here
static SwfVal at(const std::string &path) { return swf_path(ui_swf.p, path.c_str()); }
static double val(const std::string &path) { return swf_tonum(ui_swf.p, at(path)); }
static SwfVal talk_list(SwfPlayer *p, SwfVal, int, const SwfVal *) { // rows from the middle out, each as high as its text
    auto row = [&](int i) { return std::string(TALK_LIST ".Entry") + std::to_string(i); };
    auto high = [&](int i) { return val(row(i) + ".textField._height") + 8; };
    double y;
    for (int k = 0; k < 8; k++) {
        const int t = s_topic + k - 4;
        const bool there = t >= 0 && t < (int)s_topics.size();
        swf_set(p, at(row(k) + ".textField"), "text", swf_string(p, there ? s_topics[(size_t)t].c_str() : " "));
        swf_set(p, at(row(k)), "_visible", swf_bool(there));
    }
    y = 182.7 - high(4) / 2; // the selected row's middle stays
    const double from = y;
    for (int k = 4; k < 8; k++) swf_set(p, at(row(k)), "_y", swf_num(y)), y += high(k);
    y = from;
    for (int k = 3; k >= 0; k--) y -= high(k), swf_set(p, at(row(k)), "_y", swf_num(y));
    return swf_undef();
}
struct TalkLook { double row, name, glyph; int rows; bool selected; };
static TalkLook look_at_talk() { // every row and glyph where it can be read
    TalkLook l{};
    struct Box { double y0, y1; };
    std::vector<Box> box;
    for (int i = 0; i < 8; i++) {
        const std::string e = std::string(TALK_LIST ".Entry") + std::to_string(i), t = e + ".textField.";
        if (!swf_tobool(ui_swf.p, at(e + "._visible")) || shown((t + "text").c_str()).size() < 2) continue;
        const double top = (309.7 - 220 + .8 * (270 + val(e + "._y") + val(t + "_y"))) * .75, left = (599.5 + 148.1 + .8 * (50 + val(t + "_x"))) * .75;
        box.push_back({top, top + val(t + "textHeight") * .6});
        EXPECT(top >= 0 && box.back().y1 <= 500); // above the exit button
        EXPECT(left >= 0 && left + val(t + "_width") * .6 <= 960);
        if (i == 4) l.row = val(t + "textHeight"), l.selected = true;
    }
    std::sort(box.begin(), box.end(), [](const Box &a, const Box &b) { return a.y0 < b.y0; });
    for (size_t i = 1; i < box.size(); i++) EXPECT(box[i].y0 >= box[i - 1].y1);
    l.rows = (int)box.size(), l.name = val(TALK ".SpeakerName.textHeight");
    s_quads.clear();
    osk_ui_swf_draw();
    for (auto &q : s_quads) {
        if (!(q.rgba >> 24)) continue;
        if (!s_real) l.glyph = std::max(l.glyph, (double)std::fabs(q.y[2] - q.y[0]));
        if (s_real) continue; // its panel's art may reach out of the picture
        for (int k = 0; k < 4; k++) EXPECT(q.x[k] >= 0 && q.x[k] <= 960 && q.y[k] >= 0 && q.y[k] <= 544);
    }
    return l;
}
static std::string s_line;
static OskUiTalk s_talk;
static std::vector<const char *> s_choice;
static void talk_with(const std::vector<std::string> &topics) {
    static const u8 fresh[64] = {};
    s_topics = topics, s_topic = 0, s_choice.clear();
    for (auto &t : s_topics) s_choice.push_back(t.c_str());
    s_talk.active = 1, s_talk.speaking = 0, s_talk.speaker = "Somebody", s_talk.line = "", s_talk.turn++;
    s_talk.n = (u32)s_topics.size(), s_talk.choices = s_choice.data(), s_talk.fresh = fresh;
    s_talk.choose = [](u32) {}, s_talk.skip = [] {}, s_talk.leave = [] {};
    s_ctx.talk = &s_talk;
}
static void talk_update(int frames = 1) { for (int i = 0; i < frames; i++) step(); }
static bool talk_up() {
    osk_ui_open(OSK_UI_TALK);
    if (!s_real) {
        if (!up(OSK_UI_TALK)) return false;
        swf_set(ui_swf.p, at("_root"), "layout", swf_func(ui_swf.p, talk_list));
        s_on_told = [](const std::string &n, int argc, const SwfVal *argv) {
            if (n == "PopulateDialogueList") swf_call(ui_swf.p, TALK_LIST ".UpdateList", 0, nullptr);
            if (n == "ShowDialogueText" && argc) swf_set(ui_swf.p, at(TALK ".SubtitleText"), "text", argv[0]);
        };
        s_talk.turn++; // said again, now that the list can be laid out
    } else {
        for (int i = 0; i < 3000 && !ui_swf.p; i++) step(0, 0.f), std::this_thread::sleep_for(std::chrono::milliseconds(1));
        if (!ui_swf.p) return false;
    }
    talk_update(s_real ? 90 : 2);
    return true;
}
static void talk_down() { // one topic on
    if (s_real) step(OSK_BTN_DOWN), talk_update(30);
    else s_topic++, swf_call(ui_swf.p, TALK_LIST ".UpdateList", 0, nullptr);
}
static void talk_sizes() {
    const std::string far = "I have been looking for somebody who could tell me the way to the College of Winterhold, could you help me with that please?";
    const std::string huge = far + " It is a long way from here, the roads are bad, and I would rather not meet another bear on them before winter.";
    const std::vector<std::string> some = {"What is this place?", far, "Tell me about dragons.", far, "Goodbye.", "One more.", far, "And another."};
    EXPECT_NEAR(osk_ui_dialogue_font_scale(), 1.2, 1e-6);
    osk_ui_set_dialogue_font_scale(9); EXPECT_NEAR(osk_ui_dialogue_font_scale(), 1.6, 1e-6);
    osk_ui_set_dialogue_font_scale(-1); EXPECT_NEAR(osk_ui_dialogue_font_scale(), .85, 1e-6);
    osk_ui_set_dialogue_font_scale(NAN); EXPECT_NEAR(osk_ui_dialogue_font_scale(), 1.2, 1e-6);
    TalkLook one{};
    for (f32 scale : {1.f, .85f, 1.2f, 1.6f}) {
        osk_ui_set_dialogue_font_scale(scale);
        talk_with(some);
        EXPECT(talk_up());
        TalkLook l = look_at_talk();
        EXPECT(l.selected && l.rows >= 2);
        if (scale == 1.f) one = l;
        EXPECT(one.row > 10);
        EXPECT_NEAR(l.row / one.row, scale, .05); // a short row is one line at every size
        EXPECT_NEAR(l.name / one.name, scale, .05);
        if (!s_real) EXPECT(scale < 1 ? l.glyph <= one.glyph : std::fabs(l.glyph / one.glyph - scale) < .08); // baked at whole pixels, a size near enough as it is
        for (size_t i = 1; i < some.size(); i++) {
            talk_down();
            EXPECT(look_at_talk().selected); // the original's list can lose it behind long rows
        }
        // a choice of five lines and more is still all there
        talk_with({huge, "Goodbye."}), talk_update(s_real ? 60 : 2);
        if (s_real) step(OSK_BTN_UP), talk_update(30); // it keeps its place in the list
        l = look_at_talk();
        EXPECT(l.selected && l.row > one.row);
        // the spoken line: on the screen, above the buttons and below the name, as long as it may be
        for (const std::string &said : {std::string("Short."), far, huge + " " + huge + " " + huge}) {
            s_line = said;
            s_talk.speaking = 1, s_talk.line = s_line.c_str(), s_talk.turn++;
            talk_update(s_real ? 30 : 2);
            const std::string t = TALK ".SubtitleText.";
            const double top = (309.7 + val(t + "_y")) * .75, bottom = top + val(t + "textHeight") * .75, left = (599.5 + val(t + "_x")) * .75;
            EXPECT(shown((t + "text").c_str()) == said);
            EXPECT(top > 355 && bottom <= 503 && left >= 0 && left + val(t + "_width") * .75 <= 960);
        }
        s_on_told = nullptr, s_talk.active = 0, s_ctx.talk = nullptr;
        leave();
    }
    osk_ui_set_dialogue_font_scale(OSK_DIALOGUE_FONT_SCALE_DEFAULT);
}
static void loading_menu() {
    OskInput in{};
    EXPECT(!osk_ui_loading_tick(OSK_UI_LOAD_NONE, &in, &s_ctx, .03f));
    s_sk.level = 7, s_sk.level_xp = osk_skills_level_xp_needed(&s_sk) * .25f;
    for (int again = 0; again < 8; again++) { // of three screens only one's conditions hold
        EXPECT(osk_ui_loading_tick(OSK_UI_LOAD_SOON, &in, &s_ctx, .03f));
        for (int i = 0; i < 2000 && !(i && ui_swf.p); i++) {
            osk_ui_loading_tick(OSK_UI_LOAD_ON, &in, &s_ctx, .03f), osk_ui_swf_tick();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        EXPECT(ui_swf.p && ui_swf.menu == &swf_menu_loading);
        if (!ui_swf.p) return;
        ui_swf.ctx = &s_ctx;
        SwfVal a[3] = {swf_string(ui_swf.p, "respond"), swf_object(ui_swf.p), swf_func(ui_swf.p, answered)};
        swf_call(ui_swf.p, "_global.flash.external.ExternalInterface.addCallback", 3, a);
        ask("RequestLoadingText");
        EXPECT(s_card["text"] == "Doors lead to other places.");
        ask("RequestPlayerInfo");
        EXPECT(s_card["text"] == "7");
        in.pressed = OSK_BTN_CROSS;
        osk_ui_loading_tick(OSK_UI_LOAD_ON, &in, &s_ctx, .03f);
        EXPECT(!(in.pressed & OSK_BTN_CROSS)); // the game does not get it
        in.pressed = 0;
        EXPECT(osk_ui_loading_tick(OSK_UI_LOAD_OVER, &in, &s_ctx, .03f));
        for (int i = 0; i < 4; i++) osk_ui_loading_tick(OSK_UI_LOAD_NONE, &in, &s_ctx, .03f), osk_ui_swf_tick();
        EXPECT(!ui_swf.p);
    }
    osk_ui_loading_next(LOAD_QUEST);
    osk_ui_loading_tick(OSK_UI_LOAD_SOON, &in, &s_ctx, .03f);
    for (int i = 0; i < 2000 && !(i && ui_swf.p); i++) osk_ui_loading_tick(OSK_UI_LOAD_ON, &in, &s_ctx, .03f), std::this_thread::sleep_for(std::chrono::milliseconds(1));
    if (ui_swf.p) {
        SwfVal a[3] = {swf_string(ui_swf.p, "respond"), swf_object(ui_swf.p), swf_func(ui_swf.p, answered)};
        swf_call(ui_swf.p, "_global.flash.external.ExternalInterface.addCallback", 3, a);
        ui_swf.ctx = &s_ctx, ask("RequestLoadingText");
    }
    EXPECT(s_card["text"] == "Only at stage 10"); // asked for by name
    osk_ui_loading_next(0);
    for (int i = 0; i < 4; i++) osk_ui_loading_tick(OSK_UI_LOAD_NONE, &in, &s_ctx, .03f), osk_ui_swf_tick();
    leave();
}

static void titles() {
    auto frame = [](f32 dt = .03f) { s_polys = 0; osk_ui_titles_draw(dt); return s_polys; };
    osk_ui_title("FirstTitle"); // no movie yet: nothing
    EXPECT(frame() == 0);
    osk_ui_titles(1);
    EXPECT(frame() == 0);
    osk_ui_title("NoSuchTitle");
    EXPECT(frame() == 0);
    osk_ui_title("FirstTitle"); // names as the scripts have them
    EXPECT(frame() > 0);
    for (int i = 0; i < 50; i++) frame(1.f);
    EXPECT(frame() > 0);
    osk_ui_title("FirstTitle"); // each one starts the clock again
    for (int i = 0; i < 50; i++) frame(1.f);
    EXPECT(frame() > 0);
    for (int i = 0; i < 12; i++) frame(1.f); // a minute without another: away
    osk_ui_title("FirstTitle");
    EXPECT(frame() == 0);
    osk_ui_titles(1), osk_ui_title("FirstTitle");
    EXPECT(frame() > 0);
    osk_ui_titles(0);
    EXPECT(frame() == 0);
}

static std::string s_dir;
static std::vector<std::string> s_rows;
static void rows_of(const char *list) { // the texts of a list of options
    s_rows.clear();
    const int n = (int)swf_tonum(ui_swf.p, swf_path(ui_swf.p, (std::string(list) + ".length").c_str()));
    for (int i = 0; i < n; i++) s_rows.push_back(shown((std::string(list) + "." + std::to_string(i) + ".text").c_str()));
}
static int row(const char *text) { return (int)(std::find(s_rows.begin(), s_rows.end(), std::string(text)) - s_rows.begin()); }
static void settings_page() {
    const char *LIST = SYS ".SettingsList";
    auto display = [&] { // the rows of the page Display
        put("Shown", swf_array(ui_swf.p));
        SwfVal a = swf_path(ui_swf.p, "Shown");
        ui_swf.menu->request("RequestDisplayOptions", swf_num(1), 1, &a);
        rows_of("Shown");
    };
    OskUiSettings *s = osk_ui_settings();
    const OskUiSettings before = *s;
    auto bright = [&](double v) { // the movie's own first row of the page: what it shows, and (v >= 0) the slider moved to v
        put("Shown", swf_array(ui_swf.p));
        SwfVal a = swf_path(ui_swf.p, "Shown"), e = swf_object(ui_swf.p);
        swf_set(ui_swf.p, e, "text", swf_string(ui_swf.p, "$Brightness"));
        swf_push(ui_swf.p, a, e);
        ui_swf.menu->request("RequestDisplayOptions", swf_num(1), 1, &a);
        if (v >= 0) ask("OptionChange", {swf_tonum(ui_swf.p, swf_path(ui_swf.p, "Shown.0.ID")), v});
        return swf_tonum(ui_swf.p, swf_path(ui_swf.p, "Shown.0.value"));
    };
    write_movie(s_dir, "quest_journal"); // one without such a page: all rows are with Display
    osk_ui_open(OSK_UI_PAUSE);
    EXPECT(up(OSK_UI_PAUSE));
    display();
    for (const char *t : {"FPS Counter", "Graphics Mode", "Shadows", "Distant Mountains", "Mountain Clouds", "Eye Adaptation", "Field of View"}) EXPECT(count(s_rows, t) == 1);
    EXPECT(bright(1) == 0.5 && s->brightness == 1.f && std::fabs(osk_ui_gamma() - 0.6f) < 1e-6f); // as it is; to the right end: brighter
    EXPECT(bright(0) == 1 && s->brightness == 0.f && std::fabs(osk_ui_gamma() - 1.4f) < 1e-6f);
    EXPECT(bright(0.5) == 0 && bright(-1) == 0.5 && osk_ui_gamma() == 1.f);
    leave();
    write_journal_movie(s_dir);
    osk_ui_open(OSK_UI_PAUSE);
    EXPECT(up(OSK_UI_PAUSE));
    rows_of(SYS ".SettingsList.entryList");
    EXPECT(s_rows.size() == 4 && s_rows[3] == "Performance");
    EXPECT(shown(SYS ".SettingsList.Entry3.clipIndex") == "3" && shown(SYS ".SettingsList.iMaxItemsShown") == "4");
    EXPECT(shown(SYS ".SettingsList.fListHeight") == "148" && shown(SYS ".SettingsList.border._height") == "148");
    display();
    EXPECT(count(s_rows, "Shadows") == 0 && count(s_rows, "Graphics Mode") == 0 && count(s_rows, "Field of View") == 1);
    auto press = [&](int row) {
        put(OPTIONS ".entryList", swf_array(ui_swf.p)), put(SYS ".opened", swf_num(0));
        put((std::string(LIST) + ".selectedIndex").c_str(), swf_num(row));
        swf_call(ui_swf.p, SYS ".onSettingsCategoryPress", 0, nullptr);
        rows_of(OPTIONS ".entryList");
        return shown(SYS ".opened") == "1"; // the movie's own handler ran
    };
    EXPECT(press(1) && s_rows.empty());
    EXPECT(press(3));
    EXPECT((s_rows == std::vector<std::string>{"FPS Counter", "Graphics Mode", "Shadows", "Distant Mountains", "Mountain Clouds"}));
    auto change = [&](const char *text, double v) {
        const std::string at = std::string(OPTIONS ".entryList.") + std::to_string(row(text));
        ask("OptionChange", {swf_tonum(ui_swf.p, swf_path(ui_swf.p, (at + ".ID").c_str())), v});
        EXPECT(press(3));
        EXPECT(shown((at + ".value").c_str()) == std::to_string((int)v));
    };
    change("FPS Counter", 1), change("Graphics Mode", 0), change("Shadows", 0), change("Distant Mountains", 0), change("Mountain Clouds", 1);
    EXPECT(s->fps_counter == 1 && s->mode == 1 && s->no_shadows == 1 && s->fine_mountains == 0 && s->mountain_clouds == 1);
    change("FPS Counter", 0), change("Graphics Mode", 1), change("Shadows", 1), change("Distant Mountains", 1), change("Mountain Clouds", 0);
    EXPECT(s->fps_counter == 0 && s->mode == 0 && s->no_shadows == 0 && s->fine_mountains == 1 && s->mountain_clouds == 0);
    leave();
    *s = before;
}
// The original's list of controls: a touch half is written out, an action without a button shows none, a swap shows at once.
static void controls_list() {
#define KEYS SYS ".InputMappingPanel.List_mc"
    auto press = [&](u32 b, int then = 24) { step(b); for (int i = 0; i < then; i++) step(); };
    osk_ui_controls_reset();
    osk_ui_open(OSK_UI_PAUSE);
    for (int i = 0; i < 2000 && !ui_swf.p; i++) step(0, 0.f), std::this_thread::sleep_for(std::chrono::milliseconds(1));
    EXPECT(ui_swf.p);
    if (!ui_swf.p) return;
    for (int i = 0; i < 90; i++) step();
    press(OSK_BTN_R, 40), press(OSK_BTN_R, 40);
    for (int i = 0; i < 8 && shown(SYS ".CategoryList.selectedEntry.text") != "$CONTROLS"; i++) press(OSK_BTN_DOWN); // (the Special Edition has two rows more)
    press(OSK_BTN_CROSS, 40);
    press(OSK_BTN_CROSS, 40); // the first row is walking: the stick that is pushed is the one for it
    EXPECT(ui_journal_remapping());
    OskInput right{};
    right.rx = 1.f;
    osk_ui_update(&right, &s_ctx, 1.f / 30.f), osk_ui_swf_tick();
    EXPECT(!ui_journal_remapping() && osk_ui_settings()->swap_sticks == 1);
    for (int i = 0; i < 40; i++) step();
    press(OSK_BTN_CROSS, 40), step(0, 1.f / 30.f, 0, -1.f);
    EXPECT(!ui_journal_remapping() && osk_ui_settings()->swap_sticks == 0);
    for (int i = 0; i < 40; i++) step();
    for (int i = 0; i < 6; i++) press(OSK_BTN_DOWN); // past the two sticks: the character menu
    const std::string row = KEYS ".Entry6";
    EXPECT(shown((row + ".ButtonArt._visible").c_str()) == "true");
    press(OSK_BTN_CROSS, 40);
    EXPECT(osk_ui_controls_touch(0) == OSK_BTN_TOUCH); // it waits: every half is listened to
    press(OSK_BTN_FRONT_LEFT, 40);
    EXPECT(osk_ui_controls_touch(0) == 0 && osk_ui_controls_button(OSK_ACT_TWEEN) == OSK_BTN_FRONT_LEFT);
    EXPECT(shown((row + ".touchHalf.text").c_str()) == "Screen: left" && shown((row + ".ButtonArt._visible").c_str()) == "false");
    press(OSK_BTN_CROSS, 40), press(OSK_BTN_SQUARE, 40); // the square's action gets the half
    EXPECT(shown((row + ".touchHalf.text").c_str()).empty() && shown((row + ".ButtonArt._visible").c_str()) == "true");
    EXPECT(shown(KEYS ".Entry5.touchHalf.text") == "Screen: left" && shown(KEYS ".Entry5.ButtonArt._visible") == "false");
    press(OSK_BTN_CROSS, 40), press(OSK_BTN_EXT_L2, 40); // a controller's L2 has a picture of its own
    EXPECT(osk_ui_controls_button(OSK_ACT_TWEEN) == OSK_BTN_EXT_L2 && shown((row + ".ButtonArt._visible").c_str()) == "true");
    for (int i = 0; i < 12; i++) press(OSK_BTN_DOWN);
    EXPECT(shown(KEYS ".Entry7.ButtonArt._visible") == "false"); // Quick Stats has none
    // SQUARE takes a button away and the bar at the bottom says so; TRIANGLE, after the movie's question, sets all of them back
    const bool three = shown(SYS ".BottomBar_mc.GamePadButton3_mc._visible") != "undefined"; // (the Special Edition)
    const std::string clear = three ? SYS ".BottomBar_mc.GamePadButton3_mc" : SYS ".BottomBar_mc.Button2_mc";
    EXPECT(shown((clear + "._visible").c_str()) == "true" && shown((clear + ".label").c_str()) == "Clear");
    EXPECT(shown((three ? SYS ".BottomBar_mc.GamePadButton1_mc._visible" : SYS ".BottomBar_mc.Button1_mc._visible")) == "true");
    osk_ui_controls_remap(OSK_ACT_INVENTORY, OSK_BTN_LEFT), osk_ui_controls_remap(OSK_ACT_MAGIC, OSK_BTN_RIGHT);
    for (int i = 0; i < 3; i++) press(OSK_BTN_UP); // Quick Magic .. Quick Stats: up to Quick Inventory
    EXPECT(shown(KEYS ".selectedEntry.text") == "Quick Inventory");
    press(OSK_BTN_SQUARE, 40);
    EXPECT(!osk_ui_controls_button(OSK_ACT_INVENTORY) && osk_ui_controls_button(OSK_ACT_MAGIC) == OSK_BTN_RIGHT && !ui_journal_remapping());
    EXPECT(shown(KEYS ".selectedEntry.buttonName") == "UnknownKey");
    press(OSK_BTN_DOWN), press(OSK_BTN_CROSS, 40), press(OSK_BTN_LEFT, 40); // Quick Magic gets the button that is free now
    EXPECT(osk_ui_controls_button(OSK_ACT_MAGIC) == OSK_BTN_LEFT && !osk_ui_controls_button(OSK_ACT_INVENTORY));
    for (int i = 0; i < 20 && shown(KEYS ".selectedEntry.text") != "Journal"; i++) press(OSK_BTN_UP);
    press(OSK_BTN_SQUARE, 60);
    EXPECT(osk_ui_controls_button(OSK_ACT_JOURNAL) == OSK_BTN_START); // the way to this list stays
    press(OSK_BTN_TRIANGLE, 40);
    EXPECT(shown(SYS ".iCurrentState") == "5" && shown((clear + "._visible").c_str()) != "true");
    press(OSK_BTN_CROSS, 40);
    u32 plain[OSK_ACT_ALL];
    osk_ui_controls_defaults(plain);
    for (int i = 0; i < OSK_ACT_ALL; i++) EXPECT(osk_ui_controls_button(i) == plain[i]);
    EXPECT(shown(SYS ".iCurrentState") == "6" && shown(KEYS ".entryList.length") == std::to_string(OSK_ACT_ALL + 2));
    EXPECT(shown((clear + "._visible").c_str()) == "true");
    press(OSK_BTN_CIRCLE, 40);
    EXPECT(shown((clear + "._visible").c_str()) == "false");
    osk_ui_controls_reset();
    osk_ui_open(OSK_UI_NONE);
    step();
}
// The rows' words come in the language of the data; that is told by the game's own words.
static void own_words() {
    const std::string path = s_dir + "words.osk";
    const struct { const char *known, *word, *performance, *shadows; } k[] = {
        {"sYesText", "Yes", "Performance", "Shadows"}, {"sYesText", "Ja", "Leistung", "Schatten"}, {"sOpen", "Ouvrir", "Performances", "Ombres"},
        {"sYesText", "Sì", "Prestazioni", "Ombre"}, {"sYesText", "Sí", "Rendimiento", "Sombras"}, {"sTake", "Weź", "Wydajność", "Cienie"},
        {"sYesText", "Да", "Производительность", "Тени"}, {"sYesText", "Ano", "Výkon", "Stíny"},
        {"sYesText", "はい", "Performance", "Shadows"}, // (their letters are in no file here)
        {"sYesText", "Igen", "Performance", "Shadows"}};
    for (const auto &e : k) {
        Pool strp;
        Rows t;
        OskRecGmst g{};
        g.form_id = 0x9B1, g.name = strp.add(e.known), g.type = 's', g.v.s = strp.add(e.word);
        t.put(osk_rec_edid_hash(e.known), g);
        PakWriter w;
        w.open(path);
        add_table(w, "GMST", t), add_pool(w, "STRP", strp);
        w.finish();
        OskPak *pak = osk_pak_mount(path.c_str());
        EXPECT(pak);
        ui_data_reset();
        EXPECT(ui_say("Performance") == std::string(e.performance));
        EXPECT(ui_say("Shadows") == std::string(e.shadows));
        EXPECT(ui_say("Test Sword") == std::string("Test Sword"));
        ui_data_reset();
        if (pak) osk_pak_unmount(pak);
    }
    unlink(path.c_str());
}
static void frame_counter() {
    OskFps f{};
    u64 t = 1000;
    EXPECT(osk_fps_frame(&f, t) == -1);
    auto run = [&](u32 us, u32 n) { int v = 0; while (n--) v = osk_fps_frame(&f, t += us); return v; };
    EXPECT(run(16683, 10) == -1); // not before half a second
    EXPECT(run(16683, 100) == 60);
    EXPECT(run(33367, 40) == 30);
    EXPECT(run(80000, 20) >= 12 && run(80000, 20) <= 13);
    EXPECT(run(3000000, 1) <= 2); // the game stood still
    EXPECT(osk_fps_colour(14) != osk_fps_colour(15) && osk_fps_colour(15) == osk_fps_colour(24) && osk_fps_colour(24) != osk_fps_colour(25) && osk_fps_colour(25) == osk_fps_colour(60));
}

static std::vector<std::pair<int, std::string>> s_lines;
static void draw() {
    s_lines.clear();
    const OskUiDraw d = {[](void *, int, int y, u32, const char *t) { if (strspn(t, " ") != strlen(t)) s_lines.push_back({y, t}); }, nullptr};
    osk_ui_draw(&d, &s_ctx);
}
static void credits_and_help() {
    for (OskUiScreen root : {OSK_UI_TITLE, OSK_UI_PAUSE}) {
        osk_ui_open(root);
        osk_ui_open_credits();
        draw();
        const auto start = s_lines;
        EXPECT(!start.empty());
        for (int i = 0; i < 10; i++) step(0, .1f);
        draw();
        EXPECT(!s_lines.empty() && s_lines[0].second == start[0].second && std::abs(start[0].first - s_lines[0].first - 28) <= 1); // 28 a second, upward
        for (int i = 0; i < 10; i++) step(0, .1f, OSK_BTN_DOWN);
        draw();
        EXPECT(start[0].first - s_lines[0].first > 100);
        for (int i = 0; i < 40; i++) step(0, .1f, OSK_BTN_UP); // back, no further than the beginning
        draw();
        EXPECT(s_lines[0].first == start[0].first);
        f32 t = 0;
        for (; t < 300 && osk_ui_screen() == OSK_UI_CREDITS; t += .1f) step(0, .1f);
        EXPECT(osk_ui_screen() == root && t > 10 && t < 300); // they end by themselves
        for (u32 b : {OSK_BTN_CIRCLE, OSK_BTN_START, OSK_BTN_CROSS}) {
            osk_ui_open_credits(), step(b);
            EXPECT(osk_ui_screen() == root);
        }
    }
    leave();
}

static bool logged(const char *part) {
    for (u32 i = 0; i < osk_console_log_count(); i++) if (strstr(osk_console_log_line(i), part)) return true;
    return false;
}
static void console_help() { // what is in the records, besides the commands
    osk_console_init();
    EXPECT(osk_console_exec("help \"test sword\"") == 1 && logged("WEAP") && logged("00000920"));
    osk_console_exec("cls");
    EXPECT(osk_console_exec("help ftestsetting") == 1 && logged("fTestSettingForHelp") && logged("2.5"));
    osk_console_exec("cls");
    EXPECT(osk_console_exec("help bolt 1") == 1 && !logged("SPEL")); // commands only
    EXPECT(osk_console_exec("help bolt 4") == 1 && logged("SPEL") && logged("00000950"));
    // its keyboard: SQUARE shows it, the D-pad goes about, CROSS types, SQUARE deletes, START runs
    osk_console_init(), osk_console_open(1);
    const auto key = [](u32 b) { OskInput in{}; in.buttons = in.pressed = b; osk_console_update(&in, 0.016f); in.buttons = in.pressed = 0; osk_console_update(&in, 0.016f); };
    const auto type = [&](const char *text) {
        static const char *const rows[] = {"1234567890-", "qwertyuiop\"", "asdfghjkl._", "zxcvbnm:=/+"};
        for (; *text; text++) {
            if (*text == ' ') { key(OSK_BTN_TRIANGLE); continue; }
            static int r = 0, c = 0; // where the key before has left it
            for (int to = 0; to < 4; to++)
                if (const char *at = strchr(rows[to], *text)) {
                    for (; r != to; r = (r + 1) % 5) key(OSK_BTN_DOWN);
                    for (const int col = (int)(at - rows[to]); c != col; c = (c + 1) % 11) key(OSK_BTN_RIGHT);
                }
            key(OSK_BTN_CROSS);
        }
    };
    key(OSK_BTN_SQUARE), type("help \"test swordx");
    EXPECT(!strcmp(osk_console_input(), "help \"test swordx"));
    key(OSK_BTN_SQUARE), type("\""), key(OSK_BTN_START);
    EXPECT(!osk_console_input()[0] && logged("WEAP") && logged("00000920"));
    key(OSK_BTN_CIRCLE);
    EXPECT(osk_console_is_open());
    key(OSK_BTN_CIRCLE);
    EXPECT(!osk_console_is_open());
    osk_console_init();
}

static int run() {
    char tmp[] = "/tmp/osk-menu-behaviour-XXXXXX";
    const int fd = mkstemp(tmp); // the folder is the name with a tail
    if (fd < 0) return 1;
    close(fd);
    const std::string dir = std::string(tmp) + "-", pak = dir + "records.osk";
    s_pak = pak;
    s_dir = dir;
    write_records(pak);
    write_movies(dir);
    OskPak *mounted = osk_pak_mount(pak.c_str());
    EXPECT(mounted);
    osk_items_init();
    osk_ui_init();
    osk_ui_box_enable(1);
    osk_ui_set_notice([](const char *t) { s_notices.push_back(t); });
    static const OskUiSwfHost host = {[](const EngineSwfImage *) { return 1; }, [](int) {}, [](int, const SwfQuad *q) { s_polys++, s_quads.push_back(*q); },
                                      [](const char *n) { s_sounds.push_back(n); }, nullptr};
    osk_ui_swf_init(dir.c_str(), &host);
    s_spell[0] = OskUiSpell{SP_BOLT, OSK_UI_SPELL, 0, 0, 40.6f, 0}, s_spell[1] = OskUiSpell{SP_WARD, OSK_UI_SPELL, 0, 0, 12.3f, 0};
    s_spell[2] = OskUiSpell{SHOUT, OSK_UI_SHOUT, 0, 1, 0, 0}, s_spell[3] = OskUiSpell{POWER, OSK_UI_POWER, 0, 0, 0, 0};
    static const OskUiMagic magic = {
        [](OskUiSpell *out, u32 cap) { u32 n = 0; for (; n < 4 && n < cap; n++) out[n] = s_spell[n]; return n; },
        [](u32 form, int left) {
            s_selected.push_back({form, left});
            for (auto &s : s_spell) if (s.form == form) s.equip = (u8)(s.kind != OSK_UI_SPELL ? 1 : left ? 2 : 3);
        },
        [](u32 shout) { s_unlocked = shout; return 1; }};
    osk_skills_init(&s_sk);
    s_ctx.magic = &magic, s_ctx.skills = &s_sk, s_ctx.player_name = "Tester", s_ctx.hour = 12;
    s_ctx.level_up = [](int a) { return osk_skills_level_up(&s_sk, a); };
    s_ctx.has_perk = [](u32 p) -> int { return osk_skills_has_perk(&s_sk, p); };
    s_ctx.take_perk = [](u32 p) -> int { if (!s_sk.perk_points || !osk_skills_add_perk(&s_sk, p)) return 0; s_sk.perk_points--, s_sk.rev++; return 1; };
    s_ctx.train = [](int k) { return osk_skills_train(&s_sk, k); };
    s_ctx.crafted = [](int skill, f32 xp, u32 form, s32) { s_made_skill = skill, s_made_xp = xp, s_made_form = form; };
    s_ctx.picked = [](u32 ref) { s_picked = ref; };
    s_ctx.pick_broke = [] { s_broken++; };
    s_ctx.take_book = [](u32 ref) { s_take_book = ref; };
    const std::pair<const char *, void (*)()> all[] = {
        {"magic", magic_menu}, {"favorites", favorites_menu}, {"gift", gift_menu}, {"book", book_menu}, {"a book when the card is away", book_when_the_card_is_away}, {"effect texts", effect_texts}, {"long lists", long_lists}, {"wait", wait_menu}, {"training", training_menu},
        {"skills and level up", skills_menu}, {"lockpicking", lock_menu}, {"crafting", crafting_menu}, {"loading", loading_menu}, {"titles", titles},
        {"credits and help", credits_and_help}, {"console help", console_help}, {"barter", barter_menu}, {"pickpocket", pickpocket_menu}, {"trade", trade_menu}, {"making keeps", making_keeps}, {"talk", talk_sizes},
        {"the page Performance", settings_page}, {"the frame counter", frame_counter}};
    for (auto &t : all) {
        const int before = s_fails;
        t.second();
        leave();
        if (s_fails != before) fprintf(stderr, "menus: %s: %d failed\n", t.first, s_fails - before);
    }
    const char *env = getenv("OSK_DATA"), *home = getenv("HOME"); // the same with the original's movie, from the user's own data
    const std::string data = std::string(env ? env : home ? std::string(home) + "/OpenSK-Vita-data" : ".") + "/";
    if (!access((data + "dialoguemenu.oswf").c_str(), R_OK) || !access((data + "dialoguemenu.oswz").c_str(), R_OK)) {
        s_real = true;
        osk_ui_swf_init(data.c_str(), &host);
        const int before = s_fails;
        talk_sizes();
        controls_list();
        printf("menus: the original's conversation and controls: %d failed\n", s_fails - before);
    }
    if (mounted) osk_pak_unmount(mounted);
    own_words();
    for (const char *n : {"giftmenu", "magicmenu", "favoritesmenu", "sleepwaitmenu", "loadingmenu", "trainingmenu", "craftingmenu", "lockpickingmenu", "bookmenu",
                          "messagebox", "statsmenu", "inventorymenu", "book", "levelupmenu", "titles", "bartermenu", "containermenu", "dialoguemenu", "quest_journal"})
        unlink((dir + n + ".oswf").c_str());
    unlink(pak.c_str()), unlink(tmp);
    printf("menus: behaviour: %d checks, %d failed\n", s_checks, s_fails);
    return s_fails != 0;
}
} // namespace beh

int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "behaviour")) return beh::run();
    CHECK(std::system(("\"" + std::string(argv[0]) + "\" behaviour").c_str()) == 0);
    fflush(stdout);
    Interface ui;
    auto m = std::make_unique<SwfMovie>();
    SwfShape shape; shape.id = 1; shape.bounds = {0, 200, 0, 200};
    SwfFill fill; fill.rgba = 0xffffffff; shape.fills.push_back(fill);
    shape.edges = {{0,0,100,0,200,0,false,-1,0,-1}, {200,0,200,100,200,200,false,-1,0,-1},
                   {200,200,100,200,0,200,false,-1,0,-1}, {0,200,0,100,0,0,false,-1,0,-1}};
    m->shapes[1] = shape;
    SwfEditText t; t.id = 2; t.bounds = {0,2000,0,400}; t.height = 400; t.align = 1;
    t.letter_spacing = .5f; t.kerning = true; m->edit_texts[2] = t;
    sprite(*m, 3, {place(2,"textField",2,2)});
    SwfSprite list; list.id = 4; list.frames.resize(1);
    for (int i = 0; i < 11; i++) list.frames[0][i + 1] = place(3,("Entry" + std::to_string(i)).c_str(), 0, i*24);
    m->sprites[4] = list;
    sprite(*m, 5, {place(1,"SelectionArrow",100,120),place(4,"List_mc")});
    sprite(*m, 6, {place(1,"Logo_mc",-1220,-90),place(5,"MainListHolder",-250,-288)});
    sprite(*m, 7, {place(6,"Menu_mc")});
    m->root.frames.resize(1); m->root.frames[0][1] = place(7,"MenuHolder",1280,720);
    auto lib = std::make_unique<SwfMovie>();
    SwfFont f; f.id = 1; f.name = "Menu test"; f.ascent = 800; f.descent = 200;
    for (int c = 32; c < 127; c++) {
        SwfGlyph g; g.code = c; g.advance = 500; g.edges = shape.edges; f.glyphs.push_back(g);
    }
    f.kerning[(u32)'A' << 16 | 'V'] = -100;
    lib->fonts[1] = f;
    ui.fontlibs.push_back("fixture.swf"); ui.font_map["$EverywhereFont"] = {"Menu test", false};
    ui.font_map["$EverywhereMediumFont"] = {"Menu test", false};
    ui.font_map["$EverywhereBoldFont"] = {"Menu test", false};
    ui.movies["interface/fixture.swf"] = std::move(lib);
    ui.movies["interface/startmenu.swf"] = std::move(m);
    MenuBake b{ui}; CHECK(b.title());
    char path[] = "/tmp/osk-menu-test-XXXXXX";
    int fd = mkstemp(path); CHECK(fd >= 0); close(fd);
    CHECK(b.write(path, nullptr) == 0);
    std::ifstream in(path, std::ios::binary); std::vector<u8> data((std::istreambuf_iterator<char>(in)), {});
    unlink(path);
    OskHudView view; CHECK(osk_hud_view_init(&view, data.data(), data.size(), 0) == 0);
    const auto *anchor = osk_hud_view_sprite(&view,"text_title_5"); CHECK(anchor);
    CHECK(std::fabs(anchor->x - 762.75f) < .01f); CHECK(std::fabs(anchor->y - 408.25f) < .01f);
    CHECK(anchor->flags & OSK_HUD_SPRITE_KERN);
    CHECK(osk_ui_set_art(data.data(), data.size()) == 0);
    osk_ui_init(); osk_ui_open(OSK_UI_TITLE);
    OskHudList out; OskUiContext ctx{};
    CHECK(osk_ui_build_art(&out, &ctx)); CHECK(out.rect_count == 1); CHECK(out.quad_count > 2);
    OskInput input{}; input.pressed = OSK_BTN_DOWN;
    osk_ui_update(&input,&ctx,1.f/30.f); // NEW -> LOAD, same controls after presentation change
    input.pressed = OSK_BTN_CROSS; osk_ui_update(&input,&ctx,1.f/30.f);
    CHECK(osk_ui_screen() == OSK_UI_LOAD);
    CHECK(!osk_ui_build_art(&out,&ctx)); // missing screen art retains the old UI
    // Add original fixture art/anchors for the system presentation. Exercise the existing state machine
    // through it: selecting a manual save, rejecting an empty load and changing settings still work.
    Placed art = b.sprites[0], text = b.sprites[7];
    for (const char *name : {"sys_chrome", "sys_divider", "sys_bottom", "sys_step0", "sys_step3",
                            "sys_check1_0", "sys_check1_1", "sys_check2_0", "sys_check2_1"}) {
        art.name = name; b.sprites.push_back(art);
    }
    auto anchor_copy = [&](std::string name) { text.name = name; b.sprites.push_back(text); };
    for (const char *name : {"QuestsTab", "StatsTab", "SystemTab", "date", "info", "playtime", "savedate", "hint"})
        anchor_copy(std::string("text_sys_") + name);
    for (int i = 0; i < 13; i++) anchor_copy("text_sys_cat" + std::to_string(i));
    for (int i = 0; i < 6; i++) {
        anchor_copy("text_sys_setting" + std::to_string(i));
        anchor_copy("text_sys_value" + std::to_string(i));
        if (i < 4) anchor_copy("text_sys_slot" + std::to_string(i));
    }
    b.font_sizes[{"$EverywhereMediumFont", 2000}] = 20;
    b.font_sizes[{"$EverywhereBoldFont", 2000}] = 20;
    char system_path[] = "/tmp/osk-menu-system-XXXXXX";
    fd = mkstemp(system_path); CHECK(fd >= 0); close(fd);
    CHECK(b.write(system_path, nullptr) == 0);
    std::ifstream sys(system_path, std::ios::binary);
    std::vector<u8> system_data((std::istreambuf_iterator<char>(sys)), {}); unlink(system_path);
    CHECK(osk_ui_set_art(system_data.data(), system_data.size()) == 0);
    auto press = [&](u32 button) { OskInput pad{}; pad.pressed = button; return osk_ui_update(&pad, &ctx, 1.f/30.f); };
    osk_ui_open(OSK_UI_PAUSE);
    CHECK(osk_ui_build_art(&out, &ctx)); CHECK(out.quad_count > 20);
    press(OSK_BTN_DOWN); press(OSK_BTN_DOWN); press(OSK_BTN_CROSS);
    CHECK(osk_ui_screen() == OSK_UI_SAVE); CHECK(osk_ui_build_art(&out, &ctx));
    OskUiEvent save = press(OSK_BTN_CROSS); CHECK(save.action == OSK_UI_ACT_SAVE && save.slot == 1);
    press(OSK_BTN_CIRCLE); press(OSK_BTN_DOWN); press(OSK_BTN_CROSS);
    CHECK(osk_ui_screen() == OSK_UI_LOAD); CHECK(osk_ui_build_art(&out, &ctx));
    CHECK(press(OSK_BTN_CROSS).action == OSK_UI_ACT_NONE); // no valid slot
    press(OSK_BTN_CIRCLE); osk_ui_open(OSK_UI_SETTINGS);
    CHECK(osk_ui_build_art(&out, &ctx));
    CHECK(press(OSK_BTN_RIGHT).action == OSK_UI_ACT_OPTIONS_CHANGED);
    CHECK(osk_ui_settings()->timescale == 40.f);
    press(OSK_BTN_DOWN); press(OSK_BTN_CROSS); CHECK(osk_ui_settings()->hud == 1);
    CHECK(press(OSK_BTN_START).action == OSK_UI_ACT_RESUME);
    osk_ui_open(OSK_UI_INVENTORY); CHECK(!osk_ui_build_art(&out, &ctx));
    // Four-way tween navigation and back destinations work with old art files too.
    osk_ui_open(OSK_UI_TWEEN); CHECK(!osk_ui_build_art(&out, &ctx));
    press(OSK_BTN_CROSS); CHECK(osk_ui_screen() == OSK_UI_TWEEN); // no direction selected
    press(OSK_BTN_RIGHT); press(OSK_BTN_CROSS); CHECK(osk_ui_screen() == OSK_UI_INVENTORY);
    press(OSK_BTN_CIRCLE); CHECK(osk_ui_screen() == OSK_UI_TWEEN);
    press(OSK_BTN_UP); press(OSK_BTN_CROSS); CHECK(osk_ui_screen() == OSK_UI_SKILLS);
    press(OSK_BTN_CIRCLE); CHECK(osk_ui_screen() == OSK_UI_TWEEN);
    press(OSK_BTN_DOWN); press(OSK_BTN_CROSS); CHECK(osk_ui_screen() == OSK_UI_MAP);
    press(OSK_BTN_CIRCLE); CHECK(osk_ui_screen() == OSK_UI_TWEEN);
    press(OSK_BTN_LEFT); press(OSK_BTN_CROSS); CHECK(osk_ui_screen() == OSK_UI_MAGIC);
    CHECK(press(0).action == OSK_UI_ACT_MAGIC); // no movie here: the app's own list
    CHECK(osk_ui_screen() == OSK_UI_NONE);
    osk_ui_open(OSK_UI_TWEEN); CHECK(press(OSK_BTN_SELECT).action == OSK_UI_ACT_RESUME);

    // The new movie bake uses the same walker/rasterizer, including per-direction selection artwork.
    auto tween = std::make_unique<SwfMovie>(); tween->shapes[1] = shape; tween->edit_texts[2] = t;
    sprite(*tween, 3, {place(2,"textField"), place(2,"MagicTextInstance"),
                       place(2,"ItemsTextInstance"), place(2,"MapTextInstance")});
    sprite(*tween, 4, {place(3,"SkillsText_mc",0,-100), place(3,"MagicText",-200,0),
                       place(3,"InventoryText",200,0), place(3,"MapText",0,100), place(1,"art")});
    tween->sprites[4].frames.resize(5, tween->sprites[4].frames[0]);
    sprite(*tween, 5, {place(1,""),place(2,"DateText",800,-50),place(1,"LevelProgressBar",600,-40)});
    sprite(*tween, 6, {place(5,"BottomBar_mc")});
    sprite(*tween, 7, {place(6,"BottomBarTweener_mc",-640,360),place(4,"Selections_mc"),place(1,"" )});
    tween->root.frames.resize(1); tween->root.frames[0][1] = place(7,"TweenMenu_mc",640,360);
    ui.movies["interface/tweenmenu.swf"] = std::move(tween);
    CHECK(b.tween());
    char tween_path[] = "/tmp/osk-menu-tween-XXXXXX";
    fd = mkstemp(tween_path); CHECK(fd >= 0); close(fd); CHECK(b.write(tween_path,nullptr) == 0);
    std::ifstream tw(tween_path, std::ios::binary);
    std::vector<u8> tween_data((std::istreambuf_iterator<char>(tw)), {}); unlink(tween_path);
    CHECK(osk_ui_set_art(tween_data.data(), tween_data.size()) == 0);
    osk_ui_open(OSK_UI_TWEEN); CHECK(osk_ui_build_art(&out, &ctx));
    u32 none_quads = out.quad_count;
    press(OSK_BTN_RIGHT); CHECK(osk_ui_build_art(&out, &ctx)); CHECK(out.quad_count == none_quads + 1);
    press(OSK_BTN_UP); press(OSK_BTN_CROSS); CHECK(osk_ui_build_art(&out, &ctx));
    CHECK(out.quad_count < OSK_HUD_MAX_QUADS);

    OskMenuInput shortcuts{};
    auto pad = [&](u32 buttons, f32 dt = .05f, int enabled = 1) {
        OskInput p{}; p.buttons = buttons; p.pressed = buttons & ~shortcuts.previous;
        return osk_menu_input(&shortcuts, &p, dt, enabled);
    };
    CHECK(pad(OSK_BTN_SELECT) == OSK_MENU_SHORTCUT_NONE);
    CHECK(pad(0) == OSK_MENU_SHORTCUT_TWEEN); CHECK(pad(0) == OSK_MENU_SHORTCUT_NONE);
    CHECK(pad(OSK_BTN_SELECT | OSK_BTN_L) == OSK_MENU_SHORTCUT_CAMERA);
    CHECK(pad(OSK_BTN_SELECT | OSK_BTN_L, .4f) == OSK_MENU_SHORTCUT_NONE);
    CHECK(pad(0) == OSK_MENU_SHORTCUT_NONE);
    CHECK(pad(OSK_BTN_SELECT | OSK_BTN_SQUARE) == OSK_MENU_SHORTCUT_MAGIC); pad(0);
    CHECK(pad(OSK_BTN_SELECT,.34f) == OSK_MENU_SHORTCUT_NONE);
    CHECK(pad(OSK_BTN_SELECT,.02f) == OSK_MENU_SHORTCUT_INVENTORY);
    CHECK(pad(0) == OSK_MENU_SHORTCUT_NONE);
    CHECK(pad(OSK_BTN_SELECT | OSK_BTN_START) == OSK_MENU_SHORTCUT_NONE);
    CHECK(pad(0) == OSK_MENU_SHORTCUT_NONE);
    CHECK(pad(OSK_BTN_DO_WAIT) == OSK_MENU_SHORTCUT_WAIT); CHECK(pad(OSK_BTN_DO_WAIT) == OSK_MENU_SHORTCUT_NONE); // a button of its own
    pad(0); CHECK(pad(OSK_BTN_DO_KEY1) == OSK_MENU_SHORTCUT_KEY1); CHECK(pad(OSK_BTN_DO_KEY1) == OSK_MENU_SHORTCUT_NONE); pad(0);
    pad(OSK_BTN_SELECT); CHECK(pad(OSK_BTN_SELECT | OSK_BTN_DO_KEY2) == OSK_MENU_SHORTCUT_KEY2); CHECK(pad(0) == OSK_MENU_SHORTCUT_NONE); // (no character menu after it)
    { // the button that closes a menu is the game's again once it was let go (issue #297)
        u32 held = 0;
        auto game = [&](u32 buttons, u32 pressed, int playing) { OskInput p{}; p.buttons = buttons, p.pressed = pressed; osk_menu_let_go(&held, &p, playing); return p; };
        CHECK(game(OSK_BTN_CIRCLE, OSK_BTN_CIRCLE, 0).buttons == OSK_BTN_CIRCLE); // the menu's
        CHECK(!game(OSK_BTN_CIRCLE, 0, 1).buttons && game(OSK_BTN_CIRCLE | OSK_BTN_R, OSK_BTN_R, 1).buttons == OSK_BTN_R);
        CHECK(!game(0, 0, 1).buttons && game(OSK_BTN_CIRCLE, OSK_BTN_CIRCLE, 1).buttons == OSK_BTN_CIRCLE);
    }
    CHECK(pad(OSK_BTN_DO_MAP) == OSK_MENU_SHORTCUT_MAP); CHECK(pad(OSK_BTN_DO_SKILLS) == OSK_MENU_SHORTCUT_SKILLS); pad(0);
    CHECK(pad(OSK_BTN_DO_INVENTORY) == OSK_MENU_SHORTCUT_INVENTORY); CHECK(pad(0, .05f) == OSK_MENU_SHORTCUT_NONE);
    CHECK(pad(OSK_BTN_DO_MAGIC, .05f, 0) == OSK_MENU_SHORTCUT_NONE); CHECK(pad(0) == OSK_MENU_SHORTCUT_NONE); // not in a menu
    pad(OSK_BTN_SELECT,.1f,0); CHECK(pad(0) == OSK_MENU_SHORTCUT_NONE); // menu close must consume release
    // map.osk: two places, one child world; a save names places by marker, older ones by location
    const u32 child = 0x1a26f;
    std::vector<u8> map(sizeof(OskMapHeader) + 2 * sizeof(OskMapMarker) + 4, 0);
    {
        const OskMapHeader mh = {OSK_MAP_MAGIC, OSK_MAP_VERSION, 0x3c, 2, 1};
        OskMapMarker mm[2] = {};
        mm[0].ref = 0x100; mm[0].location = 0x500; mm[0].world = 0x3c; mm[0].pos[0] = 50000.f;
        mm[1].ref = 0x200; mm[1].world = child;
        std::memcpy(map.data(), &mh, sizeof mh);
        std::memcpy(map.data() + sizeof mh, mm, sizeof mm);
        std::memcpy(map.data() + sizeof mh + sizeof mm, &child, 4);
        CHECK(osk_ui_set_map(map.data(), (u32)map.size() - 1) != 0); // truncated
        CHECK(osk_ui_set_map(map.data(), (u32)map.size()) == 0);
        CHECK(ui_map_covers(0x3c)); CHECK(ui_map_covers(child)); CHECK(!ui_map_covers(0x2ee41));
        const OskUiMarker *m;
        CHECK(osk_ui_map_markers(&m) == 2); CHECK(m[1].at.ref == 0x200);
        {   // the compass's places: this world's within reach, the nearest first, known or not, none that is off
            const f32 at[3] = {35000.f, 0.f, 0.f}, far[3] = {25000.f, 0.f, 0.f};
            const OskUiMarker *p[2];
            CHECK(osk_ui_map_near(at, 0x3c, 20000.f, p, 2) == 1 && p[0] == &m[0]);
            CHECK(osk_ui_map_near(far, 0x3c, 20000.f, p, 2) == 0);
            CHECK(osk_ui_map_near(at, child, 1e6f, p, 2) == 1 && p[0] == &m[1]);
            osk_ui_map_set_off_fn([](u32 ref) { return (int)(ref == 0x100); });
            CHECK(osk_ui_map_near(at, 0x3c, 20000.f, p, 2) == 0);
            osk_ui_map_set_off_fn(nullptr);
        }
        for (const u32 id : {0x100u, 0x500u, 0x999u}) {
            std::vector<u8> buf(4096);
            OskSaveWriter w;
            OskSaveMeta meta{};
            OskSaveImage img;
            const u32 ids[2] = {1, id};
            osk_save_writer_init(&w, buf.data(), (u32)buf.size());
            osk_save_put(&w, OSK_SAVE_CHUNK_MAP, 1, ids, sizeof ids);
            CHECK(osk_save_parse(buf.data(), osk_save_finish(&w, &meta), &img) == OSK_OK);
            osk_ui_map_read_chunk(&img);
            CHECK(m[0].discovered == (id != 0x999)); CHECK(!m[1].discovered);
            osk_save_writer_init(&w, buf.data(), (u32)buf.size()); // and back: an unknown place stays
            osk_ui_map_write_chunk(&w);
            CHECK(osk_save_parse(buf.data(), osk_save_finish(&w, &meta), &img) == OSK_OK);
            u32 size = 0;
            const u32 *got = (const u32 *)osk_save_find(&img, OSK_SAVE_CHUNK_MAP, &size, nullptr);
            CHECK(got && size == 8 && got[0] == 1 && got[1] == (id == 0x999 ? id : 0x100u));
        }
        // told of a place: on the map, no way to travel there; near enough (its own radius) it is discovered, unless it is off
        osk_ui_map_reset_discovered();
        CHECK(osk_ui_map_hear_of(0x100) == 1); CHECK(osk_ui_map_hear_of(0x100) == 0); CHECK(m[0].heard && !m[0].discovered);
        {
            std::vector<u8> buf(4096);
            OskSaveWriter w;
            OskSaveMeta meta{};
            OskSaveImage img;
            for (const bool mark : {false, true}) {
                const f32 my[3] = {1.f, 2.f, 3.f};
                osk_ui_map_set_mark(mark ? my : nullptr);
                osk_save_writer_init(&w, buf.data(), (u32)buf.size());
                osk_ui_map_write_chunk(&w);
                osk_ui_map_reset_discovered(); CHECK(!m[0].heard);
                CHECK(osk_save_parse(buf.data(), osk_save_finish(&w, &meta), &img) == OSK_OK);
                osk_ui_map_read_chunk(&img);
                CHECK(m[0].heard && !m[0].discovered && !m[1].heard); CHECK((osk_ui_map_mark() != nullptr) == mark);
            }
        }
        map.resize(map.size() + 8); // the places' radii
        const f32 reveal[2] = {500.f, 0.f};
        std::memcpy(map.data() + map.size() - 8, reveal, 8);
        CHECK(osk_ui_set_map(map.data(), (u32)map.size()) == 0); CHECK(m[0].reveal == 500.f && m[1].reveal == OSK_MAP_REVEAL);
        const f32 near_it[3] = {49300.f, 0.f, 0.f}, at_it[3] = {49600.f, 0.f, 0.f}, over_it[3] = {50000.f, 0.f, 900.f};
        osk_ui_map_update(near_it, 0x3c, 0); CHECK(!m[0].discovered);
        osk_ui_map_update(over_it, 0x3c, 0); CHECK(!m[0].discovered);
        osk_ui_map_set_off_fn([](u32) { return 1; });
        osk_ui_map_update(at_it, 0x3c, 0); CHECK(!m[0].discovered);
        osk_ui_map_set_off_fn(nullptr);
        CHECK(osk_ui_map_take_found() == nullptr);
        osk_ui_map_update(near_it, 0x3c, 0); osk_ui_map_update(at_it, 0x3c, 0); CHECK(m[0].discovered);
        CHECK(osk_ui_map_take_found() == &m[0]); CHECK(osk_ui_map_take_found() == nullptr); // told of once
        {   // a second map (Solstheim's), a world half its size on the first map, one on no map
            const u32 isle = 0x04000800, vale = 0x02000bb5, book = 0x0401c0b2;
            const OskMapTail tail = {OSK_MAP_TAIL_MAGIC, 2, 3, 1};
            const OskMapWorld maps[2] = {{0x3c, 2, {-100.f, -100.f, 100.f, 100.f}, {50000.f, 80000.f}, 50.f}, {isle, 1, {0.f, 0.f, 10.f, 10.f}, {31000.f, 48000.f}, 70.f}};
            const OskMapChild kids[3] = {{child, 1.f, {0.f, 0.f, 0.f}}, {vale, .5f, {-1000.f, 500.f, 0.f}}, {book, 0.f, {0.f, 0.f, 0.f}}};
            OskMapMarker there = {};
            there.ref = 0x04000300; there.world = isle;
            const f32 radius = 0.f;
            const auto add = [&](const void *d, size_t n) { map.insert(map.end(), (const u8 *)d, (const u8 *)d + n); };
            add(&tail, sizeof tail); add(maps, sizeof maps); add(kids, sizeof kids); add(&there, sizeof there); add(&radius, 4);
            CHECK(osk_ui_set_map(map.data(), (u32)map.size() - 1) == 0 && osk_ui_map_markers(&m) == 2); // cut short: the first map alone
            CHECK(osk_ui_set_map(map.data(), (u32)map.size()) == 0);
            CHECK(osk_ui_map_markers(&m) == 3 && m[2].at.ref == 0x04000300);
            const f32 p[3] = {200.f, 100.f, 8.f};
            f32 on[3] = {};
            ui_map_enter(0x3c);
            CHECK(ui_map_camera()->height[1] == 80000.f && ui_map_covers(child) && ui_map_covers(vale) && !ui_map_covers(isle));
            CHECK(ui_map_put(vale, p, on) && on[0] == -900.f && on[1] == 550.f && on[2] == 4.f);
            CHECK(ui_map_put(child, p, on) && on[0] == 200.f);
            ui_map_enter(isle);
            CHECK(ui_map_camera()->pitch == 70.f && ui_map_put(isle, p, on) && !ui_map_covers(0x3c) && !ui_map_covers(vale));
            ui_map_enter(book); // Solstheim's map, and he is not on it
            CHECK(ui_map_camera()->pitch == 70.f && !ui_map_put(book, p, on));
            ui_map_enter(vale);
            CHECK(ui_map_camera()->pitch == 50.f);
        }
        CHECK(osk_ui_set_map(nullptr, 0) == 0); CHECK(osk_ui_map_markers(&m) == 0);
        osk_ui_map_reset_discovered();
    }
    { // the player's own marker and the local map's fog, saved and loaded; with no room for the fog the save is still good
        const f32 at[3] = {1000.f, -2000.f, 30.f}, far_off[3] = {9000.f, 0.f, 0.f};
        for (const size_t room : {(size_t)4096, (size_t)200}) {
            std::vector<u8> buf(room);
            OskSaveWriter w;
            OskSaveMeta meta{};
            OskSaveImage img;
            osk_ui_map_set_mark(at);
            ui_fog_visit(0x3c, at, 0);
            osk_save_writer_init(&w, buf.data(), (u32)buf.size());
            osk_ui_map_write_chunk(&w);
            osk_ui_map_reset_discovered();
            CHECK(!osk_ui_map_mark()); CHECK(!ui_fog_seen(0x3c, at));
            const u32 size = osk_save_finish(&w, &meta);
            CHECK(size && osk_save_parse(buf.data(), size, &img) == OSK_OK);
            osk_ui_map_read_chunk(&img);
            CHECK(osk_ui_map_mark() && !std::memcmp(osk_ui_map_mark(), at, sizeof at));
            CHECK(ui_fog_seen(0x3c, at) == (room > 1000)); CHECK(!ui_fog_seen(0x3c, far_off)); CHECK(!ui_fog_seen(0x3d, at));
        }
    }
    CHECK(osk_ui_set_art(nullptr,0) != 0); osk_ui_open(OSK_UI_TITLE); CHECK(!osk_ui_build_art(&out,&ctx));
    OskHudFile *hdr = (OskHudFile *)data.data(); hdr->kern_count = 0xffffffffu;
    CHECK(osk_ui_set_art(data.data(),data.size()) != 0);
    { // packed movies: what goes in comes out; a damaged one is refused and never written past its end
        u32 seed = 7;
        auto rnd = [&]() { return seed = seed * 1664525u + 1013904223u, seed >> 16; };
        for (size_t n : {(size_t)1, (size_t)4, (size_t)12, (size_t)13, (size_t)17, (size_t)300, (size_t)70000, (size_t)300000})
            for (int kind = 0; kind < 4; kind++) { // flat, noise, a short pattern, runs of colour
                std::vector<u8> raw(n);
                u8 c = 0;
                for (size_t i = 0; i < n; i++) raw[i] = kind == 0 ? 9 : kind == 1 ? (u8)rnd() : kind == 2 ? (u8)(i % 7) : (c = rnd() % 50 ? c : (u8)rnd());
                const std::vector<u8> z = lz4_pack(raw.data(), n);
                std::vector<u8> got(n + 16, 0xA5);
                CHECK(osk_lz4_unpack(z.data(), (u32)z.size(), got.data(), (u32)n)); CHECK(!std::memcmp(got.data(), raw.data(), n));
                CHECK(!osk_lz4_unpack(z.data(), (u32)z.size(), got.data(), (u32)n + 1));
                if (z.size() > 1) CHECK(!osk_lz4_unpack(z.data(), (u32)z.size() - 1, got.data(), (u32)n));
                for (int t = 0; t < 200; t++) {
                    std::vector<u8> bad = z;
                    bad[rnd() % bad.size()] ^= (u8)(1 + rnd() % 255);
                    osk_lz4_unpack(bad.data(), (u32)bad.size(), got.data(), (u32)n);
                }
                for (int i = 1; i < 16; i++) CHECK(got[n + (size_t)i] == 0xA5);
            }
    }
    { // real Skyrim ui_records.osk perk gating (CTDA AND/OR, skill level, NNAM multi-rank order) when present
        static OskPlayerSkills s_sk;
        auto has_fn = +[](u32 p) -> int { return osk_skills_has_perk(&s_sk, p); };
        const char *home = getenv("HOME");
        std::string uirec = home ? std::string(home) + "/OpenSK-Vita-data/ui_records.osk" : "";
        OskPak *upak = !uirec.empty() && access(uirec.c_str(), R_OK) == 0 ? osk_pak_mount(uirec.c_str()) : nullptr;
        if (upak) {
            osk_skills_init(&s_sk);
            f32 need = 0.f;
            u32 need_p = 0u;
            // Novice Destruction: open at skill 15
            CHECK(ui_perk_check(OSK_PERK_DEST_NOVICE, &s_sk, has_fn, &need, &need_p) == 1);
            // Destruction Dual Casting: locked at Destruction 15, locked at 20 without Novice, OPEN at 20 with Novice
            CHECK(ui_perk_check(OSK_PERK_DEST_DUAL_CAST, &s_sk, has_fn, &need, &need_p) == 0 && need == 20.f);
            osk_skills_set_base(&s_sk, OSK_AV_DESTRUCTION - OSK_AV_FIRST_SKILL, 20.f);
            CHECK(ui_perk_check(OSK_PERK_DEST_DUAL_CAST, &s_sk, has_fn, &need, &need_p) == 0 && need_p == OSK_PERK_DEST_NOVICE);
            osk_skills_add_perk(&s_sk, OSK_PERK_DEST_NOVICE);
            CHECK(ui_perk_check(OSK_PERK_DEST_DUAL_CAST, &s_sk, has_fn, &need, &need_p) == 1);
            // Impact: needs Destruction 40 AND Destruction Dual Casting
            osk_skills_set_base(&s_sk, OSK_AV_DESTRUCTION - OSK_AV_FIRST_SKILL, 40.f);
            CHECK(ui_perk_check(OSK_PERK_IMPACT, &s_sk, has_fn, &need, &need_p) == 0 && need_p == OSK_PERK_DEST_DUAL_CAST);
            osk_skills_add_perk(&s_sk, OSK_PERK_DEST_DUAL_CAST);
            CHECK(ui_perk_check(OSK_PERK_IMPACT, &s_sk, has_fn, &need, &need_p) == 1);
            // Dragon Armor (OR branch): locked at Smithing 100 without Glass/Daedric, open with EITHER
            osk_skills_set_base(&s_sk, OSK_AV_SMITHING - OSK_AV_FIRST_SKILL, 100.f);
            CHECK(ui_perk_check(0x00052190u, &s_sk, has_fn, &need, &need_p) == 0);
            osk_skills_add_perk(&s_sk, 0x000CB411u); // Glass Smithing
            CHECK(ui_perk_check(0x00052190u, &s_sk, has_fn, &need, &need_p) == 1);
            osk_skills_remove_perk(&s_sk, 0x000CB411u);
            osk_skills_add_perk(&s_sk, 0x000CB413u); // Daedric Smithing
            CHECK(ui_perk_check(0x00052190u, &s_sk, has_fn, &need, &need_p) == 1);
            // Experimenter Rank 3 (0x105F2B): Skyrim.esm CTDA checks Rank 1 (0x58218), NNAM chain enforces Rank 2 (0x105F2A)!
            osk_skills_set_base(&s_sk, OSK_AV_ALCHEMY - OSK_AV_FIRST_SKILL, 90.f);
            osk_skills_add_perk(&s_sk, 0x00058218u); // Rank 1 only
            CHECK(ui_perk_check(0x00105F2Bu, &s_sk, has_fn, &need, &need_p) == 0 && need_p == 0x00105F2Au);
            osk_skills_add_perk(&s_sk, 0x00105F2Au); // Rank 2
            CHECK(ui_perk_check(0x00105F2Bu, &s_sk, has_fn, &need, &need_p) == 1);
            // Armsman multi-rank thresholds: Rank 1 at 15, Rank 2 at 20, Rank 3 at 40
            osk_skills_set_base(&s_sk, OSK_AV_ONE_HANDED - OSK_AV_FIRST_SKILL, 15.f);
            CHECK(ui_perk_check(OSK_PERK_ARMSMAN_1, &s_sk, has_fn, &need, &need_p) == 1);
            osk_skills_add_perk(&s_sk, OSK_PERK_ARMSMAN_1);
            CHECK(ui_perk_check(OSK_PERK_ARMSMAN_2, &s_sk, has_fn, &need, &need_p) == 0 && need == 20.f);
            osk_skills_set_base(&s_sk, OSK_AV_ONE_HANDED - OSK_AV_FIRST_SKILL, 20.f);
            CHECK(ui_perk_check(OSK_PERK_ARMSMAN_2, &s_sk, has_fn, &need, &need_p) == 1);
            osk_pak_unmount(upak);
            puts("menus: real Skyrim ui_records.osk perk gating (CTDA AND/OR + NNAM chains) passed");
        }
    }
    /* Verify HUD charge bars and red Steal prompt styling */
    {
        OskHud hud;
        osk_hud_init(&hud);
        OskHudInput hi{};
        hi.dt = 1.f / 30.f;
        hi.av[0] = hi.av[1] = hi.av[2] = 0.8f;
        hi.charge_shown[1] = 1;
        hi.charge[1] = 0.6f;
        hi.prompt = "~ Steal Iron Sword";
        hi.prompt_steal = 1;
        OskHudList hl{};
        osk_hud_set_art(nullptr, 0);
        osk_hud_build(&hud, &hi, &hl);
        bool saw_red_steal = false;
        for (u32 i = 0; i < hl.text_count; i++) {
            if (std::strstr(hl.texts[i].text, "Steal") && hl.texts[i].rgba == 0xFF3838FFu) saw_red_steal = true;
        }
        CHECK(saw_red_steal);
    }
    puts("menus: synthetic bake, anchors, navigation and fallback passed");
    return 0;
}
