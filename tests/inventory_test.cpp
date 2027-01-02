// engine/inventory host tests (Agent I1): item db over synthetic OSKR tables, inventories, levelled-list loot,
// player equipment rules, consumables, world-item index/pick/take/drop, the INVT/WITM/LOOT save blobs (incl. corrupt
// input) and HOST timings. An optional real-data section runs against records.osk/actor_records.osk when present.
#include "asset_test_util.h"

#include <common/pak_writer.h>

#include <chrono>
#include <cmath>
#include <array>
#include <map>

#include <osk/anim.h>
#include <osk/actors.h>
#include <osk/records.h>
#include <osk/records_ui.h>

#include "asset/pak.h"
#include "game/rec_lookup.h"
#include "game/scabbard.h"
#include "inventory/inventory.h"
#include "ui/ui.h"
#include "world/world.h"

// ------------------------------------------------------------------ synthetic OSKR tables
struct Pool {
    std::vector<u8> b{0};
    u32 add(const char *s) {
        if (!s || !*s) return 0;
        u32 off = (u32)b.size();
        b.insert(b.end(), s, s + std::strlen(s) + 1);
        return off;
    }
    std::vector<u8> payload(u32 fourcc) const {
        OskRecTableHeader h{};
        h.magic = OSK_RECORDS_MAGIC;
        h.version = OSK_RECORDS_VERSION;
        h.rec_type = fourcc;
        h.count = (u32)b.size();
        h.row_size = 1;
        h.rows_offset = 64;
        std::vector<u8> out(64);
        std::memcpy(out.data(), &h, sizeof h);
        out.insert(out.end(), b.begin(), b.end());
        pad16(out);
        return out;
    }
};

struct Table {
    u32 fourcc, row_size;
    std::map<u32, std::vector<u8>> rows;
    std::vector<u32> lists;
    Table(u32 f, u32 rs) : fourcc(f), row_size(rs) {}
    template <class T> void put(u32 key, const T &row) {
        std::vector<u8> r(row_size, 0);
        std::memcpy(r.data(), &row, std::min<size_t>(sizeof row, row_size));
        rows[key] = r;
    }
    OskRecList list(const std::vector<u32> &e, u32 width) {
        while (lists.size() % width) lists.push_back(0);
        OskRecList l{(u32)(lists.size() / width), (u32)(e.size() / width)};
        lists.insert(lists.end(), e.begin(), e.end());
        return l;
    }
    std::vector<u8> payload() const {
        OskRecTableHeader h{};
        h.magic = OSK_RECORDS_MAGIC;
        h.version = OSK_RECORDS_VERSION;
        h.rec_type = fourcc;
        h.count = (u32)rows.size();
        h.row_size = row_size;
        h.keys_offset = 64;
        u32 off = 64 + h.count * 4;
        off = (off + 15) & ~15u;
        h.rows_offset = off;
        off += h.count * row_size;
        off = (off + 15) & ~15u;
        h.lists_offset = off;
        h.lists_count = (u32)lists.size();
        std::vector<u8> out(off + lists.size() * 4, 0);
        std::memcpy(out.data(), &h, sizeof h);
        u32 i = 0;
        for (auto &kv : rows) {
            std::memcpy(out.data() + 64 + i * 4, &kv.first, 4);
            std::memcpy(out.data() + h.rows_offset + i * row_size, kv.second.data(), row_size);
            i++;
        }
        if (!lists.empty()) std::memcpy(out.data() + h.lists_offset, lists.data(), lists.size() * 4);
        pad16(out);
        return out;
    }
};

static u32 F(const char *s) { return OSK_FOURCC(s[0], s[1], s[2], s[3]); }
static u32 fbits(f32 f) { u32 u; std::memcpy(&u, &f, 4); return u; }

enum : u32 {
    DAGGER = 0x100, GREATSWORD = 0x101, BOW = 0x102, STAFF = 0x103, BLANK_STAFF = 0x104, SEER = 0x734, IRON_SWORD = 0x12EB7,
    HELMET = 0x200, CUIRASS = 0x201, IRON_SHIELD = 0x12EB6, IRON_HELMET = 0x12E4D,
    POTION = 0x300, FOOD = 0x301, STAMINA_FX = 0x302, POISON = 0x303,
    GEM = 0x400, INGR = 0x410, BOOK = 0x420, KEY = 0x430, SOULGEM = 0x440, ARROW = 0x450, UNNAMED = 0x460, HOUSE_PART = 0x461,
    LVL_PICK = 0x500, LVL_ALL = 0x501, LVL_NONE = 0x502, LVL_EACH = 0x503,
    CHEST = 0x600, HOME_CHEST = 0x601, URN = 0x602, BANDIT = 0x700, BANDIT_T = 0x701, OUTFIT = 0x800, ARMA_HELM = 0x900, MISSING = 0x999,
    SOLDIER_T = 0x710, SOLDIER_M = 0x711, SOLDIER = 0x712, SOLDIER_LVL = 0x713, SOLDIER_TRAITS = 0x714, NAMELESS = 0x715,
    LOOP_A = 0x716, LOOP_B = 0x717, LVLN_SOLDIER = 0x71F,
    LVL_BANDIT = 0x720, BANDIT_PICK = 0x721, LVLN_BANDIT = 0x722, LVL_SWORDS = 0x504,
    RAIDER = 0x730, LATE = 0x731, HOOD = 0x202, WOOD_SHIELD = 0x203, ARMA_HOOD = 0x901, ARMA_SHIELD = 0x902, RAIDER_OUTFIT = 0x801,
    LVL_ARROWS = 0x510, LVL_GEAR = 0x511, LVL_SHIELD = 0x512, LVL_HOOD = 0x513, LVL_LATE = 0x514, MAN = 0x13746, ELDER = 0x67CD8,
    CLUB = 0x461DA, DRAUGR_HELM = 0x1019CA, DART = 0x452, CUFFS = 0x103941, NEW_SKIN = 0x204, PURSE = 0xA00, NEST = 0xA01, BENCH = 0xA02, CUPBOARD = 0xA03,
};

static void test_carries(u32 npc, u32 *inventory, u32 *weapon, u32 *shield) {
    *inventory = npc == LVL_BANDIT ? BANDIT_PICK : 0, *weapon = npc == LVL_BANDIT ? DAGGER : 0, *shield = npc == LVL_BANDIT ? IRON_SHIELD : 0;
}
static OskRecNpcLook g_look_lvl, g_look_traits;
static const OskRecNpcLook *test_look(u32 npc) {
    return npc == SOLDIER_LVL ? &g_look_lvl : npc == SOLDIER_TRAITS ? &g_look_traits : nullptr;
}

static std::string build_pak() {
    Pool strp, astr;
    Table weap(F("WEAP"), sizeof(OskRecWeap)), armo(F("ARMO"), sizeof(OskRecArmo)), ammo(F("AMMO"), sizeof(OskRecAmmo)),
        misc(F("MISC"), sizeof(OskRecMisc)), keym(F("KEYM"), sizeof(OskRecItem)), book(F("BOOK"), sizeof(OskRecBook)),
        alch(F("ALCH"), sizeof(OskRecAlch)), ingr(F("INGR"), sizeof(OskRecIngr)), slgm(F("SLGM"), sizeof(OskRecSlgm)),
        cont(F("CONT"), sizeof(OskRecCont)), lvli(F("LVLI"), sizeof(OskRecLvl)), otft(F("OTFT"), sizeof(OskRecOtft)),
        npc(F("NPC_"), sizeof(OskRecNpc)), arma(F("ARMA"), sizeof(OskRecArma)), invm(F("INVM"), sizeof(OskRecInvm));
    auto item = [&](const char *name, s32 value, f32 weight, const char *model = nullptr) {
        OskRecItem i{};
        i.name = strp.add(name);
        i.value = value;
        i.weight = weight;
        if (model) i.model = strp.add(model), i.model_key = osk_path_key(model);
        return i;
    };
    auto w = [&](u32 f, const char *n, u16 dmg, u8 anim, f32 wt, f32 reach) {
        OskRecWeap r{};
        r.item = item(n, 10, wt, "meshes/weapons/test.nif");
        r.damage = dmg, r.anim_type = anim, r.reach = reach, r.speed = 1.f;
        weap.put(f, r);
    };
    w(DAGGER, "Dagger", 4, 2, 2.f, 0.7f);
    w(GREATSWORD, "Greatsword", 15, 5, 17.f, 1.3f);
    w(BOW, "Bow", 7, 7, 5.f, 1.f);
    w(IRON_SWORD, "Iron Sword", 7, 1, 9.f, 1.f);
    {
        OskRecWeap r{};
        r.item = item("Giant Club", 10, 0.f, "meshes/weapons/test.nif");
        r.damage = 20, r.anim_type = 5, r.reach = 2.f, r.speed = 1.f, r.flags = 0xC8;
        weap.put(CLUB, r);
    }
    for (u32 f : {(u32)BLANK_STAFF, (u32)STAFF}) {
        OskRecWeap r{};
        r.item = item("Staff", 10, 8.f, "meshes/weapons/teststaff.nif");
        r.anim_type = 8, r.reach = 1.3f, r.speed = 1.f, r.enchantment = f == STAFF ? 0x333u : 0u;
        weap.put(f, r);
    }
    auto a = [&](u32 f, const char *n, f32 ar, u32 biped, f32 wt, u32 addon) {
        OskRecArmo r{};
        r.item = item(n, 20, wt);
        r.armor_rating = ar, r.biped_flags = biped, r.armor_type = 1;
        if (addon) r.addons = armo.list({addon}, 1);
        armo.put(f, r);
    };
    a(HELMET, "Helmet", 15.f, 0x1, 5.f, ARMA_HELM);
    a(CUIRASS, "Cuirass", 30.f, 0x4, 30.f, 0);
    a(IRON_SHIELD, "Iron Shield", 20.f, 0x200, 12.f, 0);
    {
        OskRecArma r{};
        r.model[0] = astr.add("Armor\\Iron\\HelmetM_0.nif");
        r.weight_slider[0] = 2;
        arma.put(ARMA_HELM, r);
        OskRecArma h{}, d{}; /* what men wear: elders wear it too, and nobody else */
        h.race = MAN, h.biped_flags = 0x2, h.priority[0] = 5;
        h.model[0] = astr.add("Armor\\Hood_1.nif"), h.model_key[0] = osk_path_key("meshes/armor/hood_1.nif");
        arma.put(ARMA_HOOD, h);
        d.race = MAN, d.biped_flags = 0x200, d.model[0] = astr.add("Armor\\Shield.nif"), d.model_key[0] = osk_path_key("meshes/armor/shield.nif");
        arma.put(ARMA_SHIELD, d);
    }
    a(DRAUGR_HELM, "Ancient Nord Helmet", 15.f, 0x1, 5.f, ARMA_HELM); // known by its id, as in records made before 1.1.2
    a(CUFFS, "Prisoner Cuffs", 0.f, 0x8, 1.f, 0);
    {
        OskRecArmo r{};
        r.item = item("Skin", 0, 0.f), r.biped_flags = 0x4, r.flags = OSK_RARMO_NOT_PLAYABLE;
        armo.put(NEW_SKIN, r);
    }
    a(HOOD, "Hood", 5.f, 0x2, 1.f, ARMA_HOOD);
    a(WOOD_SHIELD, "Wooden Shield", 10.f, 0x200, 8.f, ARMA_SHIELD);
    auto al = [&](u32 f, const char *n, u32 flags, std::vector<u32> fx) {
        OskRecAlch r{};
        r.item = item(n, 5, 0.5f);
        r.flags = flags;
        r.effects = alch.list(fx, 4);
        alch.put(f, r);
    };
    al(POTION, "Potion of Health", 0, {0x3EB15, fbits(25.f), 0, 0});
    al(FOOD, "Sweet Roll", 2, {0xF33CB, fbits(5.f), 0, 0});
    al(STAMINA_FX, "Stamina Draught", 0, {0x3EB16, fbits(2.f), 0, 10, 0x12345, fbits(9.f), 0, 0});
    al(POISON, "Poison", 0x20000, {0x3EB15, fbits(10.f), 0, 0});
    auto ms = [&](u32 f, const OskRecItem &i, u32 flags = 0) { OskRecMisc r{}; r.item = i, r.flags = flags; misc.put(f, r); };
    ms(GEM, item("Gem", 100, 0.1f, "meshes/clutter/gem.nif"));
    ms(0xF, item("Gold", 1, 0.f));
    ms(UNNAMED, item(nullptr, 0, 0.f));
    ms(HOUSE_PART, item("Main Hall", 0, 0.f), OSK_RMISC_NOT_PLAYABLE);
    keym.put(KEY, item("Key", 0, 0.f));
    { OskRecIngr r{}; r.item = item("Wheat", 2, 0.1f); r.effects = ingr.list({0x3EB15, fbits(3.f), 0, 0}, 4); ingr.put(INGR, r); }
    { OskRecBook r{}; r.item = item("Book", 25, 1.f); book.put(BOOK, r); }
    { OskRecSlgm r{}; r.item = item("Soul Gem", 50, 0.5f); slgm.put(SOULGEM, r); }
    { OskRecAmmo r{}; r.item = item("Arrow", 1, 0.f); r.damage = 8.f; ammo.put(ARROW, r); r.item = item("Dart", 1, 0.f), r.flags = 2u, ammo.put(DART, r); }
    auto lv = [&](u32 f, u8 chance, u8 flags, std::vector<u32> e) {
        OskRecLvl r{};
        r.chance_none = chance, r.flags = flags;
        r.entries = lvli.list(e, 3);
        lvli.put(f, r);
    };
    lv(LVL_PICK, 0, 0, {1, GEM, 1, 1, POTION, 1, 5, GREATSWORD, 1});
    lv(LVL_ALL, 0, 4, {1, 0xF, 10, 1, LVL_PICK, 1, 10, GREATSWORD, 1});
    lv(LVL_NONE, 100, 0, {1, GEM, 1});
    lv(LVL_EACH, 0, 3, {1, GEM, 1, 1, POTION, 1});
    lv(LVL_SWORDS, 0, 0, {1, GREATSWORD, 1});
    lv(LVL_ARROWS, 0, 3, {1, ARROW, 1});
    lv(LVL_GEAR, 0, 0, {1, DAGGER, 1, 10, GREATSWORD, 1});
    lv(LVL_SHIELD, 0, 0, {1, WOOD_SHIELD, 1});
    lv(LVL_HOOD, 0, 0, {1, HOOD, 1});
    lv(LVL_LATE, 0, 0, {8, GREATSWORD, 1});
    {
        OskRecCont r{};
        r.name = strp.add("Chest");
        r.items = cont.list({LVL_ALL, 1, DAGGER, 1, LVL_NONE, 3, UNNAMED, 1, MISSING, 1}, 2);
        cont.put(CHEST, r);
        cont.put(HOME_CHEST, r);
        r.flags = 2u; /* fills up again by itself: nobody's own */
        cont.put(URN, r);
    }
    { OskRecOtft r{}; r.items = otft.list({HELMET, CUIRASS}, 1); otft.put(OUTFIT, r); }
    { OskRecOtft r{}; r.items = otft.list({LVL_HOOD, CUIRASS}, 1); otft.put(RAIDER_OUTFIT, r); }
    {
        OskRecNpc r{};
        r.name = strp.add("Bandit");
        r.inventory = npc.list({0xF, 5}, 2);
        r.outfit = OUTFIT, r.death_item = LVL_PICK;
        npc.put(BANDIT, r);
        OskRecNpc t{};
        t.name = strp.add("Bandit Templated");
        t.template_form = BANDIT, t.template_flags = 0x100;
        t.inventory = npc.list({KEY, 1}, 2);
        npc.put(BANDIT_T, t);
        /* a bandit whose inventory a levelled list of NPC_s picks */
        OskRecNpc q{}, p{};
        q.inventory = npc.list({0xF, 5, IRON_SWORD, 1, LVL_SWORDS, 1, BOW, 1}, 2), q.outfit = OUTFIT;
        npc.put(BANDIT_PICK, q);
        p.template_form = LVLN_BANDIT, p.template_flags = 0x100;
        npc.put(LVL_BANDIT, p);
        /* people of the levelled lists, dressed at the level they are met at; more arrows than there is room to list */
        OskRecNpc rd{}, lt{};
        rd.inventory = npc.list({LVL_ARROWS, 12, LVL_ARROWS, 100, LVL_ARROWS, 100, LVL_ARROWS, 100, LVL_ARROWS, 100, LVL_GEAR, 1, LVL_SHIELD, 1, BOW, 1}, 2);
        rd.outfit = RAIDER_OUTFIT;
        npc.put(RAIDER, rd);
        lt.inventory = npc.list({LVL_LATE, 1}, 2);
        npc.put(LATE, lt);
        OskRecNpc sr{};
        sr.inventory = npc.list({BLANK_STAFF, 1, STAFF, 1, DAGGER, 1}, 2);
        npc.put(SEER, sr);
        /* issue #16: SOLDIER -> SOLDIER_M -> SOLDIER_T "Stormcloak Soldier"; the others through a levelled list */
        auto tpl = [&](u32 f, const char *n, u32 of) {
            OskRecNpc x{};
            x.name = strp.add(n), x.template_form = of, x.template_flags = 0x1FFF;
            npc.put(f, x);
        };
        tpl(SOLDIER_T, "Stormcloak Soldier", 0), tpl(SOLDIER_M, nullptr, SOLDIER_T), tpl(SOLDIER, nullptr, SOLDIER_M);
        tpl(SOLDIER_LVL, nullptr, LVLN_SOLDIER), tpl(SOLDIER_TRAITS, nullptr, LVLN_SOLDIER), tpl(NAMELESS, nullptr, 0);
        tpl(LOOP_A, nullptr, LOOP_B), tpl(LOOP_B, nullptr, LOOP_A);
        g_look_lvl.name = astr.add("Imperial Soldier"), g_look_lvl.traits_npc = SOLDIER_T;
        g_look_traits.traits_npc = SOLDIER_M;
    }
    { /* issue 4: the inventory's scabbard bits, read by mesh key for the drawn weapons */
        OskRecInvm r{};
        r.model_key = osk_path_key("meshes/weapons/iron/longsword.nif"), r.hide = 1;
        invm.put(IRON_SWORD, r);
        r.model_key = osk_path_key("meshes/weapons/test.nif"), r.hide = 0;
        invm.put(GREATSWORD, r);
        r.model_key = osk_path_key("meshes/weapons/dagger.nif"), r.hide = 6;
        invm.put(DAGGER, r);
    }
    std::string path = test_tmp_path("inventory_records.osk");
    osk::PakWriter pw;
    CHECK(pw.open(path, 1));
    for (Table *t : {&weap, &armo, &ammo, &misc, &keym, &book, &alch, &ingr, &slgm, &cont, &lvli, &otft, &npc, &arma, &invm}) {
        auto p = t->payload();
        CHECK(pw.add(osk_synth_key(OSK_ASSET_RECORDS, OSK_REC_KIND_TABLE, t->fourcc, 0), OSK_ASSET_RECORDS, p.data(), p.size()));
    }
    auto ps = strp.payload(F("STRP")), pa = astr.payload(F("ASTR"));
    CHECK(pw.add(osk_synth_key(OSK_ASSET_RECORDS, OSK_REC_KIND_TABLE, F("STRP"), 0), OSK_ASSET_RECORDS, ps.data(), ps.size()));
    CHECK(pw.add(osk_synth_key(OSK_ASSET_RECORDS, OSK_REC_KIND_TABLE, F("ASTR"), 0), OSK_ASSET_RECORDS, pa.data(), pa.size()));
    CHECK(pw.finish());
    return path;
}

// ------------------------------------------------------------------ tests
static __attribute__((noinline)) void dirty_stack() { // what an unread local would show
    volatile u8 b[16384];
    for (u32 i = 0; i < sizeof b; i++) b[i] = (u8)(i % 4 == 0 ? 4 : 0);
}
// issue #29: gold had the name and value of whatever was on the stack; levelled lists lay in the bag as "000C0404"
static void test_issue29() {
    OskItemInfo it;
    dirty_stack();
    CHECK(osk_items_get(0xF, &it) && std::strcmp(it.name, "Gold") == 0 && it.value == 1 && it.weight == 0.f && it.kind == OSK_ITEM_GOLD);
    OskRecLookup t;
    OskRecWeap row;
    std::memset(&row, 0x5A, sizeof row);
    CHECK(osk_rec_lookup_open(&t, F("MISC")));
    CHECK(osk_rec_lookup_row(&t, 0xF, &row, sizeof row)); // a shorter row than asked for, as from an older pak
    for (u32 i = (u32)sizeof(OskRecItem); i < sizeof row; i++) CHECK_EQ(((const u8 *)&row)[i], 0);
    std::memset(&row, 0x5A, sizeof row);
    CHECK(!osk_rec_lookup_row(&t, MISSING, &row, sizeof row));
    for (u32 i = 0; i < sizeof row; i++) CHECK_EQ(((const u8 *)&row)[i], 0);
    osk_rec_lookup_close(&t);

    OskInvStack st[16];
    OskInventory inv;
    osk_inv_init(&inv, st, 16);
    CHECK(osk_items_is_list(LVL_SWORDS) && !osk_items_is_list(GREATSWORD));
    CHECK_EQ(osk_inv_add(&inv, LVL_SWORDS, 1, 0), 1);
    CHECK(osk_inv_count(&inv, GREATSWORD) == 1 && osk_inv_count(&inv, LVL_SWORDS) == 0 && inv.n == 1);
    CHECK_EQ(osk_inv_add(&inv, LVL_NONE, 1, 0), 0);
    CHECK_EQ(inv.n, 1);
    // an old save's bag
    OskInventory *p = osk_inv_player();
    const s32 gold = osk_inv_count(p, 0xF);
    osk_inv_add(p, GEM, 1, 0);
    for (u32 i = 0; i < p->n; i++) if (p->s[i].form == GEM) p->s[i].form = LVL_ALL;
    CHECK_EQ(osk_loot_unlist(), 1u);
    CHECK(osk_inv_count(p, LVL_ALL) == 0 && osk_inv_count(p, 0xF) == gold + 10);
    CHECK_EQ(osk_loot_unlist(), 0u);
    // the same dropped: what it gives lies there
    const f32 at[3] = {10.f, 20.f, 30.f};
    osk_witems_set_player(at, 0.f, 0x3C, 0);
    osk_inv_add(p, GEM, 1, 0);
    u32 gi = 0;
    while (gi < p->n && p->s[gi].form != GEM) gi++;
    CHECK_EQ(osk_witems_drop(gi, 1), 1);
    u32 pile = 0;
    while (pile < OSK_WITEMS_DROPPED_MAX && !osk_witems_dropped(pile)) pile++;
    const_cast<OskDroppedItem *>(osk_witems_dropped(pile))->form = LVL_SWORDS;
    CHECK_EQ(osk_loot_unlist(), 1u);
    const OskDroppedItem *d = osk_witems_dropped(pile);
    CHECK(d && d->form == GREATSWORD && d->count == 1 && d->world == 0x3C);
    osk_witems_reset();
    osk_inv_player_reset();
}
// what enemies fight with and wear but nobody may have: a giant's club, a draugr's helmet
static void test_not_playable() {
    for (u32 f : {(u32)CLUB, (u32)DRAUGR_HELM, (u32)DART, (u32)CUFFS, (u32)NEW_SKIN, (u32)UNNAMED, (u32)HOUSE_PART}) CHECK(!osk_item_shown(f));
    for (u32 f : {(u32)GREATSWORD, (u32)HELMET, (u32)ARROW, (u32)GEM, 0xFu, (u32)MISSING}) CHECK(osk_item_shown(f));
    // no list gives one, no menu shows one
    OskInvStack st[16];
    OskInventory inv;
    u32 seed = 1;
    osk_inv_init(&inv, st, 16);
    CHECK(osk_loot_add_entry(CLUB, 1, &seed, 1, &inv) == 0 && osk_loot_add_entry(DRAUGR_HELM, 1, &seed, 1, &inv) == 0 && inv.n == 0);
    osk_inv_add(&inv, CLUB, 1, 0), osk_inv_add(&inv, GREATSWORD, 1, 0), osk_inv_add(&inv, HOUSE_PART, 1, 0);
    u16 idx[16];
    CHECK(osk_inv_list(&inv, OSK_ICAT_ALL, idx, 16) == 1 && inv.s[idx[0]].form == GREATSWORD);
    // nor can it be picked up where it fell
    const f32 at[3] = {10.f, 20.f, 30.f}, eye[3] = {10.f, 20.f, 90.f}, down[3] = {0.f, 0.f, -1.f};
    OskWorldItemTarget t;
    osk_witems_set_player(at, 0.f, 0x3C, 0);
    CHECK(osk_witems_fallen(0x123, BANDIT, GREATSWORD, at) && osk_witems_pick(eye, down, 200.f, 1e9f, &t) && t.base == GREATSWORD);
    CHECK(osk_witems_fallen(0x123, BANDIT, CLUB, at) && !osk_witems_pick(eye, down, 200.f, 1e9f, &t));
    osk_witems_reset();
    // an old save's: gone from the bag, worn or not; the cuffs of the cart are the script's
    OskInventory *p = osk_inv_player();
    osk_inv_add(p, CLUB, 1, 0), osk_inv_add(p, DRAUGR_HELM, 2, 0), osk_inv_add(p, CUFFS, 1, 0), osk_inv_add(p, GREATSWORD, 1, 0);
    osk_inv_equip(DRAUGR_HELM, 1), osk_inv_equip(CLUB, 1);
    CHECK(osk_inv_is_equipped(DRAUGR_HELM) && osk_inv_is_equipped(CLUB));
    OskInventory *c = osk_loot_open(0x777, CHEST, OSK_CONT_KIND_CONTAINER);
    osk_inv_add(c, CLUB, 1, 0);
    // a part of a Hearthfire house is no gear: it stays in the bag unseen, where its recipes count it
    {
        u32 seed = 1;
        CHECK_EQ(osk_loot_add_entry(HOUSE_PART, 1, &seed, 1, p), 1u); // (a planter's harvest: unseen, but it comes)
    }
    CHECK_EQ(osk_loot_drop_hidden(), 3u);
    CHECK_EQ(osk_inv_count(p, HOUSE_PART), 1);
    osk_inv_remove(p, HOUSE_PART, 1);
    CHECK(!osk_inv_count(p, CLUB) && !osk_inv_count(p, DRAUGR_HELM) && !osk_inv_count(osk_loot_open(0x777, CHEST, OSK_CONT_KIND_CONTAINER), CLUB));
    CHECK(osk_inv_count(p, CUFFS) == 1 && osk_inv_count(p, GREATSWORD) == 1 && !osk_inv_is_equipped(DRAUGR_HELM));
    CHECK_EQ(osk_loot_drop_hidden(), 0u);
    osk_witems_reset();
    osk_inv_player_reset();
}
static void test_item_db() {
    OskItemDbStats st;
    osk_items_stats(&st);
    CHECK_EQ(st.tables, 16);
    struct { u32 f; u8 k; } kinds[] = {
        {DAGGER, OSK_ITEM_WEAPON}, {HELMET, OSK_ITEM_ARMOR}, {POTION, OSK_ITEM_POTION}, {FOOD, OSK_ITEM_FOOD},
        {POISON, OSK_ITEM_POISON}, {GEM, OSK_ITEM_MISC}, {0xF, OSK_ITEM_GOLD}, {INGR, OSK_ITEM_INGREDIENT},
        {BOOK, OSK_ITEM_BOOK}, {KEY, OSK_ITEM_KEY}, {SOULGEM, OSK_ITEM_SOULGEM}, {ARROW, OSK_ITEM_AMMO},
        {MISSING, OSK_ITEM_NONE}, {CHEST, OSK_ITEM_NONE}, {LVL_PICK, OSK_ITEM_NONE}, {0, OSK_ITEM_NONE}};
    for (auto &k : kinds) CHECK_EQ(osk_items_kind(k.f), k.k);
    CHECK(osk_items_is_container(CHEST) && !osk_items_is_container(GEM));
    CHECK(osk_items_is_npc(BANDIT) && !osk_items_is_npc(CHEST));
    OskItemInfo it;
    CHECK(osk_items_get(GREATSWORD, &it));
    CHECK(std::strcmp(it.name, "Greatsword") == 0 && it.damage == 15.f && it.anim_type == 5 && it.weight == 17.f);
    CHECK(osk_items_get(HELMET, &it));
    CHECK(it.armor_rating == 15.f && it.biped == 1 && it.addon == ARMA_HELM);
    CHECK(osk_items_get(STAMINA_FX, &it));
    CHECK_EQ(it.effect_count, 2);
    CHECK(it.effects[0].mgef == 0x3EB16 && it.effects[0].magnitude == 2.f && it.effects[0].duration == 10);
    CHECK(osk_items_get(GEM, &it) && it.model_key == osk_path_key("meshes/clutter/gem.nif") && it.value == 100);
    CHECK(!osk_items_get(MISSING, &it));
    CHECK(std::strcmp(it.name, "00000999") == 0);
    char name[48];
    u32 flags = 0;
    CHECK(osk_items_container_info(CHEST, name, sizeof name, &flags) && std::strcmp(name, "Chest") == 0);
    CHECK(osk_items_npc_name(BANDIT, name, sizeof name) && std::strcmp(name, "Bandit") == 0);
    CHECK(osk_items_armor_model(HELMET, 0) == osk_path_key("meshes/armor/iron/helmetm_1.nif"));
    CHECK(osk_items_armor_model(HELMET, 1) == 0); // no helmet in front of the eyes
    CHECK(osk_items_armor_model(CUIRASS, 0) == 0);
    CHECK(osk_item_in_category(OSK_ITEM_AMMO, OSK_ICAT_WEAPONS) && osk_item_in_category(OSK_ITEM_POISON, OSK_ICAT_POTIONS));
    CHECK(!osk_item_in_category(OSK_ITEM_FOOD, OSK_ICAT_POTIONS) && osk_item_in_category(OSK_ITEM_GOLD, OSK_ICAT_MISC));
    CHECK(osk_item_effect_av(0x3EB15) == 0 && osk_item_effect_av(0x3EB17) == 1 && osk_item_effect_av(0x3EB16) == 2);
    CHECK(osk_item_effect_av(0x12345) == -1);
    // cache: repeated gets hit
    osk_items_stats(&st);
    u32 hits = st.cache_hits;
    for (int i = 0; i < 10; i++) osk_items_get(DAGGER, &it);
    osk_items_stats(&st);
    CHECK(st.cache_hits >= hits + 9); // first get is the miss
}

/* issue #16: soldiers are named by their templates, an NPC_ id is never a name. */
static void test_npc_names() {
    char n[48];
    auto is = [&](u32 f, const char *want) { return osk_items_npc_name(f, n, sizeof n) && !std::strcmp(n, want); };
    for (int pass = 0; pass < 2; pass++) { /* read, then kept */
        CHECK(is(SOLDIER_T, "Stormcloak Soldier") && is(SOLDIER_M, "Stormcloak Soldier") && is(SOLDIER, "Stormcloak Soldier"));
        CHECK(is(BANDIT_T, "Bandit Templated")); /* its own name first */
    }
    CHECK(!osk_items_npc_name(SOLDIER_LVL, n, sizeof n) && !n[0]); /* a levelled list: only the resolved look knows */
    osk_items_set_npc_look_fn(test_look);
    for (int pass = 0; pass < 2; pass++) {
        CHECK(is(SOLDIER_LVL, "Imperial Soldier"));
        CHECK(is(SOLDIER_TRAITS, "Stormcloak Soldier"));
        for (u32 f : {(u32)NAMELESS, (u32)LOOP_A, (u32)MISSING, (u32)CHEST, 0u}) {
            std::strcpy(n, "x");
            CHECK(!osk_items_npc_name(f, n, sizeof n) && !n[0]);
        }
    }
    char tiny[6];
    CHECK(osk_items_npc_name(SOLDIER, tiny, sizeof tiny) && !std::strcmp(tiny, "Storm") && is(SOLDIER, "Stormcloak Soldier"));
    osk_items_set_npc_look_fn(nullptr);
}

static void test_inventory() {
    OskInvStack st[4];
    OskInventory inv;
    osk_inv_init(&inv, st, 4);
    CHECK_EQ(osk_inv_add(&inv, GEM, 2, 0), 2);
    CHECK_EQ(osk_inv_add(&inv, GEM, 3, 0), 3);
    CHECK_EQ(inv.n, 1);
    { // coins are nobody's: stolen ones join the others
        OskInvStack ps[4];
        OskInventory purse;
        osk_inv_init(&purse, ps, 4);
        osk_inv_add(&purse, OSK_FORM_GOLD, 5, 0), osk_inv_add(&purse, OSK_FORM_GOLD, 7, OSK_INVF_STOLEN);
        CHECK(purse.n == 1 && purse.s[0].count == 12 && !(purse.s[0].flags & OSK_INVF_STOLEN));
    }
    CHECK_EQ(osk_inv_add(&inv, GEM, 1, OSK_INVF_STOLEN), 1); // separate stack
    CHECK_EQ(inv.n, 2);
    CHECK_EQ(osk_inv_count(&inv, GEM), 6);
    CHECK_EQ(osk_inv_add(&inv, 0xF, 100, 0), 100);
    CHECK_EQ(osk_inv_add(&inv, DAGGER, 1, 0), 1);
    CHECK_EQ(osk_inv_add(&inv, BOOK, 1, 0), 0); // full
    CHECK_EQ(osk_inv_add(&inv, GEM, 0, 0), 0);
    CHECK(std::fabs(osk_inv_weight(&inv) - (6 * 0.1f + 2.f)) < 1e-4f); // gold weighs 0
    CHECK_EQ(osk_inv_remove(&inv, GEM, 5), 5); // plain stack first
    CHECK_EQ(osk_inv_count(&inv, GEM), 1);
    int gi = osk_inv_find(&inv, GEM);
    CHECK(gi >= 0 && (inv.s[gi].flags & OSK_INVF_STOLEN));
    u16 idx[8];
    CHECK_EQ(osk_inv_list(&inv, OSK_ICAT_WEAPONS, idx, 8), 1);
    CHECK_EQ(osk_inv_list(&inv, OSK_ICAT_ALL, idx, 8), 3);
    CHECK(inv.s[idx[0]].form == DAGGER); // names: Dagger < Gem < Gold
    CHECK(inv.s[idx[2]].form == 0xF);
    OskInvStack st2[4];
    OskInventory dst;
    osk_inv_init(&dst, st2, 4);
    int g = osk_inv_find(&inv, 0xF);
    CHECK_EQ(osk_inv_transfer(&inv, (u32)g, 40, &dst, 0), 40);
    CHECK_EQ(osk_inv_count(&inv, 0xF), 60);
    CHECK_EQ(osk_inv_count(&dst, 0xF), 40);
    g = osk_inv_find(&inv, 0xF);
    CHECK_EQ(osk_inv_transfer(&inv, (u32)g, 1000, &dst, OSK_INVF_STOLEN), 60);
    CHECK_EQ(osk_inv_count(&inv, 0xF), 0);
    CHECK_EQ(osk_inv_count(&dst, 0xF), 100);
    CHECK_EQ(dst.n, 1); // coins are never marked
    CHECK_EQ(osk_inv_remove(&inv, MISSING, 1), 0);
}

static void inv_snapshot(const OskInventory *inv, std::map<u32, s32> &m) {
    m.clear();
    for (u32 i = 0; i < inv->n; i++) m[inv->s[i].form] += inv->s[i].count;
}

/* What somebody from a levelled list wears and holds at its level, and that its body has just that. */
static OskLootPerson g_person;
static int test_person(u32 ref, u32, OskLootPerson *out) { *out = g_person; return ref == 0x7200; }
static void test_dress() {
    CHECK(osk_items_levelled_gear(RAIDER) && osk_items_levelled_gear(LATE) && !osk_items_levelled_gear(BANDIT) && !osk_items_levelled_gear(0));
    OskDressWho w = {0x7200, RAIDER, 1, 1, MAN, 0, 60.f, 0, 0};
    OskDress d;
    CHECK(osk_loot_dress(&w, &d));
    CHECK(d.weapon == DAGGER && d.shield == WOOD_SHIELD && !d.ammo && d.held_n == 2);
    CHECK(d.held[0][3] == DAGGER && d.held[1][3] == WOOD_SHIELD && d.held[1][2] == osk_anim_name_hash("SHIELD"));
    CHECK(d.worn_n == 1 && d.worn[0][3] == ARMA_HOOD && d.worn[0][2] == 0x2 && d.covered == 0x2);
    const u64 hood = osk_path_key("meshes/armor/hood_1.nif");
    CHECK(d.worn[0][0] == (u32)hood && d.worn[0][1] == (u32)(hood >> 32));
    w.level = 10; /* both hands: no shield */
    CHECK(osk_loot_dress(&w, &d) && d.weapon == GREATSWORD && !d.shield && d.held_n == 1);
    w.bow = 1;
    CHECK(osk_loot_dress(&w, &d) && d.weapon == BOW && d.ammo == ARROW && !d.shield && d.held_n == 2);
    w.race = ELDER, w.armor_race = MAN;
    CHECK(osk_loot_dress(&w, &d) && d.worn_n == 1);
    w.armor_race = 0;
    CHECK(osk_loot_dress(&w, &d) && d.worn_n == 0 && d.covered == 0);
    OskDressWho late = {0x7201, LATE, 1, 1, MAN, 0, 60.f, 0, 0}; /* no list has a weapon for it yet: its own level's */
    CHECK(osk_loot_dress(&late, &d) && !d.weapon);
    late.own_level = 9;
    CHECK(osk_loot_dress(&late, &d) && d.weapon == GREATSWORD);

    OskDressWho seer = {0x7202, SEER, 1, 1, MAN, 0, 60.f, 0, 0}; /* the staff with a spell, besides the dagger, from no bone */
    CHECK(osk_loot_dress(&seer, &d) && d.weapon == DAGGER && d.staff == STAFF && d.held_n == 2 && d.held[1][3] == STAFF && !d.held[1][2]);
    CHECK(((u64)d.held[1][0] | (u64)d.held[1][1] << 32) == osk_path_key("meshes/weapons/teststaff.nif"));

    osk_loot_set_person_fn(test_person);
    g_person = OskLootPerson{BANDIT, RAIDER, RAIDER, 10, GREATSWORD, 0};
    const OskInventory *c = osk_loot_open(0x7200, BANDIT, OSK_CONT_KIND_CORPSE);
    CHECK(c != nullptr);
    if (c) {
        CHECK(osk_inv_count(c, GREATSWORD) >= 1 && osk_inv_count(c, DAGGER) == 0 && osk_inv_count(c, HOOD) == 1 && osk_inv_count(c, WOOD_SHIELD) == 1);
        CHECK(osk_inv_count(c, HELMET) == 0 && osk_inv_count(c, 0xF) == 0);                                  // not the placed record's own
        CHECK(osk_inv_count(c, GEM) + osk_inv_count(c, POTION) + osk_inv_count(c, GREATSWORD) == 2);          // and the death item of that
    }
    { // robbed of its hood: dressed without it from then on, after a load too; nobody else is
        OskDressWho left = {0x7200, RAIDER, 10, 1, MAN, 0, 60.f, 0, 0};
        left.left = 1;
        CHECK(osk_loot_dress(&left, &d) && d.worn_n == 1 && d.held_n == 1 && d.missing == 0 && osk_loot_robbed(0x7200) != 2);
        CHECK_EQ(osk_inv_remove(osk_loot_open(0x7200, BANDIT, OSK_CONT_KIND_CORPSE), HOOD, 1), 1);
        osk_loot_rob(0x7200);
        CHECK(!osk_loot_has(0x7200, HOOD) && osk_loot_has(0x7200, GREATSWORD) && osk_loot_has(0x7201, HOOD));
        CHECK(osk_loot_dress(&left, &d) && d.worn_n == 0 && d.covered == 0 && d.missing == 1 && d.weapon == GREATSWORD);
        std::vector<u8> kept(65536);
        const u32 n = osk_loot_save(kept.data(), (u32)kept.size());
        osk_loot_forget(0x7200);
        CHECK(osk_loot_robbed(0x7200) == 0 && osk_loot_dress(&left, &d) && d.worn_n == 1);
        CHECK_EQ(osk_loot_load(kept.data(), n), OSK_OK);
        CHECK(osk_loot_robbed(0x7200) == 2 && osk_loot_dress(&left, &d) && d.worn_n == 0 && d.missing == 1);
        { // the hood laid with the body lies there, handed to somebody alive it is worn; one laid by a body that has its own on changes nothing
            OskInventory *b = osk_loot_open(0x7200, BANDIT, OSK_CONT_KIND_CORPSE);
            CHECK(osk_inv_add(b, HOOD, 1, 0) == 1);
            osk_loot_give(0x7200, HOOD, 1, 1);
            CHECK(osk_loot_has(0x7200, HOOD) && osk_loot_laid(0x7200, HOOD) && osk_loot_dress(&left, &d) && d.worn_n == 0);
            osk_loot_give(0x7200, HOOD, 1, 0);
            CHECK(!osk_loot_laid(0x7200, HOOD) && osk_loot_dress(&left, &d) && d.worn_n == 1);
            CHECK_EQ(osk_inv_remove(b, HOOD, 1), 1);
            const s32 swords = osk_inv_count(b, GREATSWORD);
            CHECK(osk_inv_add(b, GREATSWORD, 1, 0) == 1 && osk_inv_count(b, GREATSWORD) == swords + 1);
            osk_loot_give(0x7200, GREATSWORD, 1, 1);
            CHECK(!osk_loot_laid(0x7200, GREATSWORD) && osk_loot_dress(&left, &d) && d.weapon == GREATSWORD);
            u32 gift[8] = {0};
            OskDressWho low = {0x7203, RAIDER, 1, 1, MAN, 0, 60.f, 0, 0}; // what it is given it wears and takes up where it is better
            gift[0] = GREATSWORD;
            low.given = gift, low.given_n = 1;
            CHECK(osk_loot_dress(&low, &d) && d.weapon == GREATSWORD && !d.shield && d.gained);
            low.given_n = 0;
            CHECK(osk_loot_dress(&low, &d) && d.weapon == DAGGER && !d.gained);
            const auto wears = [&](u32 armo) { u32 n = 0; for (u32 i = 0; i < d.wears_n; i++) n += d.wears[i] == armo; return n; };
            gift[0] = HELMET, low.given_n = 1; // clothes and armour only one who goes with the player
            CHECK(osk_loot_dress(&low, &d) && !wears(HELMET) && !d.gained);
            low.follows = 1;
            CHECK(osk_loot_dress(&low, &d) && wears(HELMET) == 1 && d.gained == 1);
        }
        CHECK(osk_inv_remove(osk_loot_open(0x7200, BANDIT, OSK_CONT_KIND_CORPSE), GREATSWORD, 9) >= 1 && osk_loot_dress(&left, &d) && d.weapon == BOW); // what it has left
    }
    c = osk_loot_open(0x7201, BANDIT, OSK_CONT_KIND_CORPSE); // somebody else: as the record has it
    CHECK(c && osk_inv_count(c, HELMET) == 1 && osk_inv_count(c, 0xF) == 5);
    osk_loot_set_person_fn(nullptr);
}
static u32 test_added(u32 list, u32 i, u32 *form, s32 *level, s32 *count) {
    if (list != LVL_EACH) return 0;
    if (i < 2) *form = i ? GREATSWORD : DAGGER, *level = i ? 5 : 1, *count = i ? 2 : 1;
    return 2;
}
static void test_loot() {
    OskInvStack a[48], b[48];
    OskInventory ia, ib;
    std::map<u32, s32> ma, mb;
    // determinism per seed; content rules
    int saw_gem = 0, saw_potion = 0;
    for (u32 ref = 1; ref <= 200; ref++) {
        osk_inv_init(&ia, a, 48);
        osk_inv_init(&ib, b, 48);
        u32 seed = osk_loot_seed(ref);
        osk_loot_resolve_container(CHEST, seed, 1, &ia);
        osk_loot_resolve_container(CHEST, seed, 1, &ib);
        inv_snapshot(&ia, ma);
        inv_snapshot(&ib, mb);
        CHECK(ma == mb);
        CHECK_EQ(osk_inv_count(&ia, 0xF), 10);
        CHECK_EQ(osk_inv_count(&ia, DAGGER), 1);
        CHECK_EQ(osk_inv_count(&ia, UNNAMED), 0);   // non-playable
        CHECK_EQ(osk_inv_count(&ia, MISSING), 0);   // unknown form
        CHECK_EQ(osk_inv_count(&ia, GREATSWORD), 0); // level 10 / 5 entries above level 1
        s32 gem = osk_inv_count(&ia, GEM), pot = osk_inv_count(&ia, POTION);
        CHECK_EQ(gem + pot, 1); // LVL_PICK once; LVL_NONE (chance none 100) never
        saw_gem += gem, saw_potion += pot;
    }
    CHECK(saw_gem > 50 && saw_potion > 50);
    // level 5: the pick is restricted to the highest level entry
    u32 seed = 7;
    osk_inv_init(&ia, a, 48);
    for (int i = 0; i < 20; i++) osk_loot_resolve_lvli(LVL_PICK, 1, &seed, 5, &ia);
    CHECK_EQ(osk_inv_count(&ia, GREATSWORD), 20);
    // each-item-in-count + all-levels: 6 rolls of one item each
    osk_inv_init(&ia, a, 48);
    CHECK_EQ(osk_loot_resolve_lvli(LVL_EACH, 6, &seed, 1, &ia), 6);
    CHECK_EQ(osk_inv_count(&ia, GEM) + osk_inv_count(&ia, POTION), 6);
    // plain pick with count multiplies
    osk_inv_init(&ia, a, 48);
    osk_loot_resolve_lvli(LVL_PICK, 4, &seed, 1, &ia);
    CHECK_EQ(osk_inv_count(&ia, GEM) + osk_inv_count(&ia, POTION), 4);
    CHECK_EQ(ia.n, 1);
    // what a script added to a list (LeveledItem.AddForm: Hearthfire's straw at the merchants) is rolled like its own entries
    osk_loot_set_added_fn(test_added);
    osk_inv_init(&ia, a, 48);
    for (int i = 0; i < 10; i++) osk_loot_resolve_lvli(LVL_EACH, 30, &seed, 1, &ia);
    CHECK(osk_inv_count(&ia, DAGGER) > 50 && osk_inv_count(&ia, GEM) > 50 && osk_inv_count(&ia, POTION) > 50);
    CHECK_EQ(osk_inv_count(&ia, GREATSWORD), 0); // added for level 5: not at level 1
    osk_inv_init(&ia, a, 48);
    for (int i = 0; i < 10; i++) osk_loot_resolve_lvli(LVL_EACH, 30, &seed, 5, &ia);
    CHECK(osk_inv_count(&ia, GREATSWORD) > 30 * 2); // two at a time
    osk_loot_set_added_fn(nullptr);
    osk_inv_init(&ia, a, 48);
    for (int i = 0; i < 10; i++) osk_loot_resolve_lvli(LVL_EACH, 30, &seed, 5, &ia);
    CHECK_EQ(osk_inv_count(&ia, DAGGER) + osk_inv_count(&ia, GREATSWORD), 0);
    // NPC: inventory + outfit + death item; template with "use inventory"
    osk_inv_init(&ia, a, 48);
    osk_loot_resolve_npc(BANDIT, 3, 1, &ia);
    CHECK_EQ(osk_inv_count(&ia, 0xF), 5);
    CHECK_EQ(osk_inv_count(&ia, HELMET), 1);
    CHECK_EQ(osk_inv_count(&ia, CUIRASS), 1);
    CHECK_EQ(osk_inv_count(&ia, GEM) + osk_inv_count(&ia, POTION), 1);
    osk_inv_init(&ib, b, 48);
    osk_loot_resolve_npc(BANDIT_T, 3, 1, &ib);
    CHECK_EQ(osk_inv_count(&ib, KEY), 0);
    CHECK_EQ(osk_inv_count(&ib, 0xF), 5);
    CHECK_EQ(osk_inv_count(&ib, CUIRASS), 1);
    CHECK_EQ(osk_loot_resolve_npc(MISSING, 3, 1, &ib), 0);
    // one whose inventory is behind a levelled list: nothing without the converter's pick; with it the pick's things, and
    // the weapon it was seen with in place of the one the lists rolled (its own sword and the bow stay)
    osk_inv_init(&ib, b, 48);
    CHECK_EQ(osk_loot_resolve_npc(LVL_BANDIT, 3, 1, &ib), 0);
    osk_items_set_npc_carries_fn(test_carries);
    osk_loot_resolve_npc(LVL_BANDIT, 3, 1, &ib);
    CHECK_EQ(osk_inv_count(&ib, 0xF), 5);
    CHECK_EQ(osk_inv_count(&ib, CUIRASS), 1);
    CHECK_EQ(osk_inv_count(&ib, DAGGER), 1);
    CHECK_EQ(osk_inv_count(&ib, IRON_SHIELD), 1);
    CHECK_EQ(osk_inv_count(&ib, GREATSWORD), 0);
    CHECK_EQ(osk_inv_count(&ib, IRON_SWORD), 1);
    CHECK_EQ(osk_inv_count(&ib, BOW), 1);
    osk_inv_init(&ib, b, 48);
    osk_loot_resolve_npc(BANDIT_T, 3, 1, &ib);
    CHECK_EQ(osk_inv_count(&ib, 0xF), 5);
    CHECK_EQ(osk_inv_count(&ib, DAGGER), 0);
    osk_items_set_npc_carries_fn(nullptr);
}

static void test_player() {
    osk_inv_player_reset();
    OskInventory *p = osk_inv_player();
    CHECK_EQ(p->n, 6);
    for (u32 i = 0; i < p->n; i++) CHECK(p->s[i].flags & OSK_INVF_EQUIPPED);
    OskInvEquipStats es;
    osk_inv_equip_stats(&es);
    CHECK_EQ(es.weapon, IRON_SWORD);
    CHECK(es.weapon_damage == 7.f && es.weapon_reach == 1.f);
    CHECK_EQ(es.shield, IRON_SHIELD);
    CHECK(std::fabs(es.armor_rating - 80.f) < 1e-3f); // shield row 20 + G1 fallbacks 25+10+10+15
    CHECK_EQ(es.armor_pieces, 5);
    CHECK_EQ(es.worn_count, 4);
    u32 rev = osk_inv_equip_revision();
    // two-handed weapon unequips the sword and the shield
    osk_inv_add(p, GREATSWORD, 1, 0);
    CHECK_EQ(osk_inv_equip(GREATSWORD, 1), OSK_OK);
    CHECK(osk_inv_equip_revision() != rev);
    CHECK(!osk_inv_is_equipped(IRON_SWORD) && !osk_inv_is_equipped(IRON_SHIELD) && osk_inv_is_equipped(GREATSWORD));
    osk_inv_equip_stats(&es);
    CHECK(es.weapon == GREATSWORD && es.weapon_damage == 15.f && es.shield == 0);
    // shield unequips the two-hander
    CHECK_EQ(osk_inv_equip(IRON_SHIELD, 1), OSK_OK);
    CHECK(!osk_inv_is_equipped(GREATSWORD) && osk_inv_is_equipped(IRON_SHIELD));
    osk_inv_equip_stats(&es);
    CHECK_EQ(es.weapon, IRON_SWORD); // and the sword that was in the other hand is back in it (issue #297, hands.c)
    // the same the other way round; over a save; put away, sold
    u32 kept[2];
    std::vector<u8> save(1 << 16);
    osk_inv_equip(GREATSWORD, 1);
    const u32 saved = osk_inv_save(save.data(), (u32)save.size());
    osk_inv_hands_forget();
    CHECK_EQ(osk_inv_load(save.data(), saved), OSK_OK);
    osk_inv_hands_kept(kept);
    CHECK(kept[0] == IRON_SHIELD && kept[1] == IRON_SWORD);
    CHECK_EQ(osk_inv_equip(IRON_SWORD, 1), OSK_OK);
    CHECK(osk_inv_is_equipped(IRON_SHIELD) && osk_inv_is_equipped(IRON_SWORD));
    osk_inv_equip(GREATSWORD, 1), osk_inv_equip(GREATSWORD, 0);
    CHECK(osk_inv_is_equipped(IRON_SHIELD) && osk_inv_is_equipped(IRON_SWORD) && !osk_inv_is_equipped(GREATSWORD));
    osk_inv_equip(GREATSWORD, 1), osk_inv_remove(p, GREATSWORD, 1);
    CHECK(osk_inv_is_equipped(IRON_SHIELD) && osk_inv_is_equipped(IRON_SWORD));
    osk_inv_add(p, GREATSWORD, 1, 0);
    // a hand that was empty stays so, and nothing is kept for later
    osk_inv_equip(IRON_SHIELD, 0), osk_inv_equip(GREATSWORD, 1), osk_inv_equip(IRON_SWORD, 1);
    CHECK(!osk_inv_is_equipped(IRON_SHIELD) && osk_inv_is_equipped(IRON_SWORD));
    osk_inv_equip(IRON_SHIELD, 1);
    // a bow takes both hands; non-equippables
    osk_inv_add(p, BOW, 1, 0);
    CHECK_EQ(osk_inv_equip(BOW, 1), OSK_OK);
    osk_inv_equip_stats(&es);
    CHECK(es.weapon == BOW && es.weapon_anim == 7 && es.shield == 0);
    CHECK_EQ(osk_inv_equip(IRON_SWORD, 1), OSK_OK);
    CHECK_EQ(osk_inv_equip(IRON_SHIELD, 1), OSK_OK);
    osk_inv_add(p, POTION, 2, 0);
    CHECK_EQ(osk_inv_equip(POTION, 1), OSK_ERR_UNSUPPORTED);
    CHECK_EQ(osk_inv_equip(DAGGER, 1), OSK_ERR_NOT_FOUND);
    // overlapping biped slot (helmet bit 0 vs iron helmet 0x1|0x2)
    osk_inv_add(p, HELMET, 1, 0);
    CHECK_EQ(osk_inv_equip(HELMET, 1), OSK_OK);
    CHECK(!osk_inv_is_equipped(IRON_HELMET) && osk_inv_is_equipped(HELMET));
    osk_inv_equip_stats(&es);
    CHECK(std::fabs(es.armor_rating - 80.f) < 1e-3f); // 15 for 15
    CHECK_EQ(osk_inv_equip(HELMET, 0), OSK_OK);
    CHECK(!osk_inv_is_equipped(HELMET));
    // removing an equipped stack bumps the revision
    rev = osk_inv_equip_revision();
    osk_inv_remove(p, IRON_SWORD, 1);
    CHECK(osk_inv_equip_revision() != rev);
    osk_inv_equip_stats(&es);
    CHECK_EQ(es.weapon, 0);
    // ammo: one stack equipped
    osk_inv_add(p, ARROW, 20, 0);
    CHECK_EQ(osk_inv_equip(ARROW, 1), OSK_OK);

    // consumables
    f32 d[3] = {0, 0, 0};
    osk_inv_effects_tick(0.f, d);
    CHECK_EQ(osk_inv_use(POTION), OSK_OK);
    CHECK_EQ(osk_inv_count(p, POTION), 1);
    osk_inv_add(p, FOOD, 1, 0);
    osk_inv_add(p, STAMINA_FX, 1, 0);
    osk_inv_add(p, POISON, 1, 0);
    CHECK_EQ(osk_inv_use(FOOD), OSK_OK);
    CHECK_EQ(osk_inv_use(STAMINA_FX), OSK_OK);
    /* Poisons require an equipped weapon; unarmed fails, armed applies poison to weapon. */
    CHECK_EQ(osk_inv_equip(BOW, 0), OSK_OK);
    CHECK_EQ(osk_inv_use(POISON), OSK_ERR_UNSUPPORTED);
    CHECK_EQ(osk_inv_count(p, POISON), 1);
    CHECK_EQ(osk_inv_equip(BOW, 1), OSK_OK);
    CHECK_EQ(osk_inv_use(POISON), OSK_OK);
    CHECK_EQ(osk_inv_count(p, POISON), 0);
    {
        u32 pf = 0, pch = 0;
        CHECK(osk_inv_weapon_poison(&pf, &pch, nullptr, 0) > 0 && pf == POISON && pch == 1);
        OskWeaponStrikeResult sr;
        CHECK(osk_inv_weapon_strike(BOW, &sr) && sr.triggered_poison);
        CHECK_EQ(osk_inv_weapon_poison(&pf, &pch, nullptr, 0), 0u);
    }
    CHECK_EQ(osk_inv_use(GEM), OSK_ERR_NOT_FOUND);
    std::memset(d, 0, sizeof d);
    CHECK_EQ(osk_inv_effects_tick(4.f, d), 1); // instant ones done, stamina keeps going
    CHECK(std::fabs(d[0] - 30.f) < 1e-3f && d[1] == 0.f && std::fabs(d[2] - 8.f) < 1e-3f);

    // INVT round trip (with the active effect), corrupt input leaves the state alone
    std::vector<u8> blob(16384);
    u32 n = osk_inv_save(blob.data(), (u32)blob.size());
    CHECK(n > 16);
    CHECK_EQ(osk_inv_save(blob.data(), 8), 0);
    std::map<u32, s32> before, after;
    inv_snapshot(p, before);
    u16 eq_before = 0;
    for (u32 i = 0; i < p->n; i++) eq_before += (p->s[i].flags & OSK_INVF_EQUIPPED) ? 1 : 0;
    osk_inv_player_reset();
    CHECK_EQ(osk_inv_load(blob.data(), n), OSK_OK);
    inv_snapshot(p, after);
    CHECK(before == after);
    u16 eq_after = 0;
    for (u32 i = 0; i < p->n; i++) eq_after += (p->s[i].flags & OSK_INVF_EQUIPPED) ? 1 : 0;
    CHECK_EQ(eq_before, eq_after);
    std::memset(d, 0, sizeof d);
    osk_inv_effects_tick(100.f, d);
    CHECK(std::fabs(d[2] - 12.f) < 1e-3f); // the remaining 6 s survived the save
    std::vector<u8> bad(blob.begin(), blob.begin() + n);
    bad[0] ^= 0xFF;
    CHECK_EQ(osk_inv_load(bad.data(), n), OSK_ERR_FORMAT);
    CHECK_EQ(osk_inv_load(blob.data(), n - 1), OSK_ERR_FORMAT);
    CHECK_EQ(osk_inv_load(blob.data(), 4), OSK_ERR_FORMAT);
    bad = std::vector<u8>(blob.begin(), blob.begin() + n);
    u32 huge = 100000;
    std::memcpy(bad.data() + 8, &huge, 4);
    CHECK_EQ(osk_inv_load(bad.data(), n), OSK_ERR_FORMAT);
    inv_snapshot(p, after);
    CHECK(before == after);
}

static OskCellRef mkref(u32 form, u32 base, f32 x, f32 y, f32 z, f32 r, u16 flags = 0) {
    OskCellRef c{};
    c.form_id = form, c.base_form_id = base, c.flags = flags, c.mesh_index = 0xFFFF;
    c.pos[0] = x, c.pos[1] = y, c.pos[2] = z;
    c.sphere[0] = x, c.sphere[1] = y, c.sphere[2] = z, c.sphere[3] = r;
    c.scale = 1.f;
    return c;
}

static void test_world_items() {
    osk_witems_reset();
    osk_inv_player_reset();
    OskCellRef refs[] = {
        mkref(0x7000, GEM, 100, 0, 0, 5),
        mkref(0x7001, CHEST, 0, 300, 0, 40, OSK_REFF_CONTAINER),
        mkref(0x7002, GEM, -100, 0, 0, 5, OSK_REFF_MARKER),
        mkref(0x7003, MISSING, 0, -100, 0, 5),
        mkref(0x7004, 0x123456, 0, 0, 100, 5),
    };
    OskWorldCell cell{};
    cell.id = 3;
    cell.refs = refs;
    cell.ref_count = 5;
    CHECK(osk_witems_ref_candidate(&refs[0]) && !osk_witems_ref_candidate(&refs[2]) && !osk_witems_ref_candidate(&refs[3]));
    osk_witems_cell_event(1, &cell);
    OskWitemsStats ws;
    osk_witems_stats(&ws);
    CHECK_EQ(ws.indexed, 2);
    CHECK_EQ(ws.indexed_items, 1);
    CHECK_EQ(ws.indexed_containers, 1);
    osk_witems_cell_event(1, &cell); // re-ready: no duplicates
    osk_witems_stats(&ws);
    CHECK_EQ(ws.indexed, 2);

    const f32 eye[3] = {0, 0, 0}, fx[3] = {1, 0, 0}, fy[3] = {0, 1, 0};
    OskWorldItemTarget t;
    CHECK(osk_witems_pick(eye, fx, 150.f, 1e9f, &t));
    CHECK(t.type == OSK_WTARGET_ITEM && t.ref == 0x7000 && t.base == GEM && t.kind == OSK_ITEM_MISC);
    CHECK(!osk_witems_pick(eye, fx, 50.f, 1e9f, &t));  // out of reach
    CHECK(!osk_witems_pick(eye, fx, 150.f, 40.f, &t)); // occluded
    const f32 off[3] = {0.f, 0.70710677f, 0.70710677f};
    CHECK(!osk_witems_pick(eye, off, 150.f, 1e9f, &t)); // looking away
    CHECK(osk_witems_pick(eye, fx, 150.f, 1e9f, &t));
    u32 rev = osk_witems_revision();
    CHECK_EQ(osk_witems_take(&t), 1);
    CHECK(osk_witems_revision() != rev);
    CHECK(osk_witems_is_taken(0x7000));
    CHECK_EQ(osk_inv_count(osk_inv_player(), GEM), 1);
    CHECK_EQ(osk_witems_take(&t), 0); // already taken
    CHECK(!osk_witems_pick(eye, fx, 150.f, 1e9f, &t));
    osk_witems_set_taken(0x7000, 0);
    CHECK(osk_witems_pick(eye, fx, 150.f, 1e9f, &t));
    t.owned = 1;
    CHECK_EQ(osk_witems_take(&t), 1);
    int si = osk_inv_find(osk_inv_player(), GEM);
    CHECK_EQ(osk_inv_count(osk_inv_player(), GEM), 2);
    CHECK_EQ(osk_inv_player()->n, 8); // the stolen gem is its own stack
    (void)si;
    CHECK(osk_witems_pick(eye, fy, 400.f, 1e9f, &t));
    CHECK(t.type == OSK_WTARGET_CONTAINER && t.ref == 0x7001 && t.base == CHEST);

    // container store: first open resolves from the per-ref seed
    OskInventory *c = osk_loot_open(0x7001, CHEST, OSK_CONT_KIND_CONTAINER);
    CHECK(c != nullptr);
    OskInvStack ref_st[48];
    OskInventory ref_inv;
    osk_inv_init(&ref_inv, ref_st, 48);
    osk_loot_resolve_container(CHEST, osk_loot_seed(0x7001), 1, &ref_inv);
    std::map<u32, s32> m1, m2;
    inv_snapshot(c, m1);
    inv_snapshot(&ref_inv, m2);
    CHECK(m1 == m2);
    CHECK(osk_loot_open(0x7001, CHEST, OSK_CONT_KIND_CONTAINER) == c);
    CHECK_EQ(osk_loot_stored(), 0);
    int g = osk_inv_find(c, 0xF);
    CHECK(g >= 0);
    CHECK_EQ(osk_inv_transfer(c, (u32)g, 4, osk_inv_player(), 0), 4);
    osk_loot_touch(0x7001);
    CHECK_EQ(osk_loot_stored(), 1);
    OskInventory *corpse = osk_loot_open(0x8000, BANDIT, OSK_CONT_KIND_CORPSE);
    CHECK(corpse && osk_inv_count(corpse, 0xF) == 5);
    // the store evicts untouched containers, never modified ones
    for (u32 i = 0; i < OSK_CONT_MAX + 10; i++) CHECK(osk_loot_open(0x9000 + i, CHEST, OSK_CONT_KIND_CONTAINER) != nullptr);
    c = osk_loot_open(0x7001, CHEST, OSK_CONT_KIND_CONTAINER);
    CHECK_EQ(osk_inv_count(c, 0xF), 6);

    // drop: a pile 48 units in front of the player, pickable, merges
    const f32 ppos[3] = {0, 0, 0};
    osk_witems_set_player(ppos, 0.f, 1, 0);
    OskInventory *p = osk_inv_player();
    int gem_plain = -1;
    for (u32 i = 0; i < p->n; i++)
        if (p->s[i].form == GEM && !(p->s[i].flags & OSK_INVF_STOLEN)) gem_plain = (int)i;
    CHECK(gem_plain >= 0);
    CHECK_EQ(osk_witems_drop((u32)gem_plain, 5), 1);
    const OskDroppedItem *d = osk_witems_dropped(0);
    CHECK(d && d->form == GEM && d->count == 1 && std::fabs(d->pos[1] - 48.f) < 1e-3f && d->world == 1);
    CHECK(osk_witems_pick(eye, fy, 400.f, 1e9f, &t));
    CHECK(t.type == OSK_WTARGET_DROPPED && t.base == GEM && t.count == 1);
    osk_witems_set_player(ppos, 0.f, 2, 0); // other worldspace: not pickable
    CHECK(osk_witems_pick(eye, fy, 400.f, 1e9f, &t) && t.type == OSK_WTARGET_CONTAINER);
    osk_witems_set_player(ppos, 0.f, 1, 0);
    // quest items are refused
    osk_inv_add(p, KEY, 1, OSK_INVF_QUEST);
    CHECK_EQ(osk_witems_drop((u32)osk_inv_find(p, KEY), 1), 0);

    // WITM + LOOT round trip
    std::vector<u8> w(65536), l(65536);
    u32 wn = osk_witems_save(w.data(), (u32)w.size()), ln = osk_loot_save(l.data(), (u32)l.size());
    CHECK(wn > 16 && ln > 12);
    CHECK_EQ(osk_witems_save(w.data(), 10), 0);
    osk_witems_set_taken(0x7000, 0);
    osk_witems_reset();
    CHECK_EQ(osk_witems_taken_count(), 0);
    CHECK(osk_witems_dropped(0) == nullptr);
    CHECK_EQ(osk_loot_stored(), 0);
    osk_witems_stats(&ws);
    CHECK_EQ(ws.indexed, 2); // the index describes loaded cells and survives the reset
    CHECK_EQ(osk_witems_load(w.data(), wn), OSK_OK);
    CHECK_EQ(osk_loot_load(l.data(), ln), OSK_OK);
    CHECK(osk_witems_is_taken(0x7000));
    CHECK(osk_witems_dropped(0) && osk_witems_dropped(0)->count == 1);
    CHECK_EQ(osk_loot_stored(), 1);
    c = osk_loot_open(0x7001, CHEST, OSK_CONT_KIND_CONTAINER);
    CHECK_EQ(osk_inv_count(c, 0xF), 6);
    // corrupt
    std::vector<u8> bad(w.begin(), w.begin() + wn);
    bad[4] = 9;
    CHECK_EQ(osk_witems_load(bad.data(), wn), OSK_ERR_FORMAT);
    CHECK_EQ(osk_witems_load(w.data(), wn - 1), OSK_ERR_FORMAT);
    {
        u32 hdr[6] = {OSK_FOURCC('O', 'S', 'W', 'I'), 1, 2, 0, 0x50, 0x40}; // not ascending
        CHECK_EQ(osk_witems_load(hdr, sizeof hdr), OSK_ERR_FORMAT);
    }
    bad.assign(l.begin(), l.begin() + ln);
    bad[0] ^= 1;
    CHECK_EQ(osk_loot_load(bad.data(), ln), OSK_ERR_FORMAT);
    CHECK_EQ(osk_loot_load(l.data(), ln - 1), OSK_ERR_FORMAT);
    bad.assign(l.begin(), l.begin() + ln);
    u32 many = 1000;
    std::memcpy(bad.data() + 12 + 12, &many, 4); // first container's stack count
    CHECK_EQ(osk_loot_load(bad.data(), ln), OSK_ERR_FORMAT);
    CHECK_EQ(osk_loot_stored(), 1); // unchanged after failed loads
    CHECK(osk_witems_is_taken(0x7000));

    // a script puts one of the player's down as a reference (a weapon on its rack): the very one comes back, also after a save
    {
        OskInventory *me = osk_inv_player();
        osk_witems_set_taken(0x7000, 0);
        CHECK(osk_inv_count(me, GEM) > 0);
        OskItemExtra x{}, y{};
        x.has = OSK_XD_NAME;
        std::snprintf(x.name, sizeof x.name, "My Gem");
        const s32 had = osk_inv_count(me, GEM);
        CHECK(osk_inv_set_extra(me, (u32)osk_inv_find(me, GEM), &x) >= 0);
        for (u32 i = 0; i < me->n; i++) me->s[i].flags &= (u16)~(OSK_INVF_EQUIP_R | OSK_INVF_EQUIP_L);
        for (u32 i = 0; i < me->n; i++) if (osk_inv_stack_extra(&me->s[i], &y) == OSK_XD_NAME) me->s[i].flags |= OSK_INVF_EQUIP_R; // the one in his hand
        CHECK(osk_witems_put_ref(0x7000, GEM) && osk_inv_count(me, GEM) == had - 1);
        CHECK(!osk_witems_put_ref(0x7002, 0xDEAD)); // he has none
        wn = osk_witems_save(w.data(), (u32)w.size());
        osk_witems_reset();
        CHECK_EQ(osk_witems_load(w.data(), wn), OSK_OK);
        CHECK(osk_witems_pick(eye, fx, 150.f, 1e9f, &t) && t.ref == 0x7000);
        CHECK(osk_witems_take(&t) >= 1 && osk_inv_count(me, GEM) == had);
        bool same = false;
        for (u32 i = 0; i < me->n; i++) same = same || (osk_inv_stack_extra(&me->s[i], &y) == OSK_XD_NAME && !std::strcmp(y.name, "My Gem"));
        CHECK(same);
        osk_witems_set_taken(0x7000, 1);
    }

    // taken set ordering / capacity semantics
    for (u32 r = 0x20000; r > 0x1FF00; r--) osk_witems_set_taken(r, 1);
    CHECK_EQ(osk_witems_taken_count(), 257);
    wn = osk_witems_save(w.data(), (u32)w.size());
    CHECK_EQ(osk_witems_load(w.data(), wn), OSK_OK); // ascending after descending inserts
    CHECK_EQ(osk_witems_taken_count(), 257);

    osk_witems_cell_event(0, &cell);
    osk_witems_stats(&ws);
    CHECK_EQ(ws.indexed, 0);
}


// ------------------------------------------------------------------ UI screens (engine/ui/ui_inventory.c)
struct Rec {
    std::vector<std::string> lines;
    u32 quads = 0; // gfx debug text cost: 1 backing quad per call + 1 per visible glyph
};
static void rec_text(void *user, int x, int y, u32, const char *s) {
    Rec *r = (Rec *)user;
    CHECK(x >= -12 && x < 960 && y >= -18 && y < 544);
    CHECK(std::strlen(s) <= 96);
    r->lines.push_back(s);
    r->quads += 1;
    for (const char *c = s; *c; c++) r->quads += *c != ' ';
}
static bool drew(const Rec &r, const char *needle) {
    for (auto &l : r.lines)
        if (l.find(needle) != std::string::npos) return true;
    return false;
}
static OskUiEvent press(u32 b) {
    OskUiContext c{};
    OskInput in{};
    in.pressed = b;
    in.buttons = b;
    OskUiEvent e = osk_ui_update(&in, &c, 1.f / 30.f);
    OskInput up{};
    osk_ui_update(&up, &c, 1.f / 30.f);
    return e;
}
struct Acq { u32 form = 0, ref = 0; s32 count = 0; int stolen = -1, calls = 0; };
static void on_acquired(void *user, u32 form, s32 count, u32 ref, int stolen) {
    Acq *a = (Acq *)user;
    a->form = form, a->count += count, a->ref = ref, a->stolen = stolen, a->calls++;
}

static void test_ui_screens() {
    osk_witems_reset();
    osk_inv_player_reset();
    osk_ui_init();
    Acq acq;
    OskUiItemListener lis{on_acquired, &acq};
    osk_ui_set_item_listener(&lis);
    OskInventory *p = osk_inv_player();
    const u32 forms[] = {DAGGER, GREATSWORD, BOW, HELMET, CUIRASS, POTION, FOOD, STAMINA_FX, POISON, GEM, INGR, BOOK,
                         KEY, SOULGEM, ARROW, 0xF};
    for (u32 f : forms) osk_inv_add(p, f, 2, 0);
    for (u32 f : forms) osk_inv_add(p, f, 1, OSK_INVF_STOLEN); // 38 stacks: the list scrolls
    Rec r;
    OskUiDraw d{rec_text, &r};
    OskUiContext c{};
    osk_ui_open_inventory();
    CHECK_EQ(osk_ui_screen(), OSK_UI_INVENTORY);
    osk_ui_draw(&d, &c);
    CHECK(drew(r, "INVENTORY") && drew(r, "GOLD 3"));
    std::printf("UI inventory: %u text quads (budget 1536)\n", r.quads);
    CHECK(r.quads < 1300);
    // scroll to the bottom and back (wraps)
    for (int i = 0; i < 40; i++) press(OSK_BTN_DOWN);
    r = Rec();
    osk_ui_draw(&d, &c);
    CHECK(r.quads < 1300);
    // POTIONS tab: ALL -> WEAPONS -> APPAREL -> POTIONS; potions sort by name: Poison, Potion of Health, Stamina
    for (int i = 0; i < 3; i++) press(OSK_BTN_RIGHT);
    r = Rec();
    osk_ui_draw(&d, &c);
    CHECK(drew(r, "Potion of Health") && !drew(r, "Dagger"));
    s32 before = osk_inv_count(p, POTION) + osk_inv_count(p, POISON) + osk_inv_count(p, STAMINA_FX);
    for (int i = 0; i < 6; i++) { press(OSK_BTN_CROSS); press(OSK_BTN_DOWN); } // CROSS on every potion row
    s32 after = osk_inv_count(p, POTION) + osk_inv_count(p, POISON) + osk_inv_count(p, STAMINA_FX);
    CHECK(after < before);                 // potions drunk & poison applied to equipped weapon
    CHECK_EQ(osk_inv_count(p, POISON), 3); // (the box that asks first is off here, see osk_ui_box_enable)
    // APPAREL: equip the helmet from the list
    press(OSK_BTN_LEFT);
    for (int i = 0; i < 12 && !osk_inv_is_equipped(HELMET); i++) { press(OSK_BTN_CROSS); if (!osk_inv_is_equipped(HELMET)) { press(OSK_BTN_CROSS); press(OSK_BTN_DOWN); } }
    CHECK(osk_inv_is_equipped(HELMET));
    // drop (SQUARE) one item of the selected stack
    s32 stacks_before = 0;
    for (u32 i = 0; i < p->n; i++) stacks_before += p->s[i].count;
    static struct { s32 n; u32 to; } left;
    left = {0, 1};
    osk_inv_set_left_fn([](u32, s32 n, u32 to) { left = {left.n + n, to}; });
    osk_inv_set_quest_item_fn([](u32) { return 1; }); // a quest's own item stays
    press(OSK_BTN_SQUARE);
    s32 stacks_quest = 0;
    for (u32 i = 0; i < p->n; i++) stacks_quest += p->s[i].count;
    CHECK(stacks_quest == stacks_before && left.n == 0);
    osk_inv_set_quest_item_fn(nullptr);
    press(OSK_BTN_SQUARE);
    CHECK(left.n == 1 && left.to == 0); // the quests hear of it
    osk_inv_set_left_fn(nullptr);
    s32 stacks_after = 0;
    for (u32 i = 0; i < p->n; i++) stacks_after += p->s[i].count;
    CHECK_EQ(stacks_after, stacks_before - 1);
    CHECK(osk_witems_dropped(0) != nullptr);
    OskUiEvent e = press(OSK_BTN_CIRCLE);
    CHECK_EQ(e.action, OSK_UI_ACT_RESUME);
    CHECK_EQ(osk_ui_screen(), OSK_UI_NONE);
    // from the pause menu: INVENTORY is the 5th entry, CIRCLE returns to the pause menu
    osk_ui_open(OSK_UI_PAUSE);
    for (int i = 0; i < 4; i++) press(OSK_BTN_DOWN);
    press(OSK_BTN_CROSS);
    CHECK_EQ(osk_ui_screen(), OSK_UI_INVENTORY);
    press(OSK_BTN_CIRCLE);
    CHECK_EQ(osk_ui_screen(), OSK_UI_PAUSE);
    osk_ui_open(OSK_UI_NONE);

    // container transfer (owned: stolen marker)
    CHECK(osk_ui_open_container(0x7777, CHEST, OSK_CONT_KIND_CONTAINER, 1, "Chest", 0.f));
    CHECK_EQ(osk_ui_screen(), OSK_UI_CONTAINER);
    OskInventory *cont = osk_loot_open(0x7777, CHEST, OSK_CONT_KIND_CONTAINER);
    for (u32 f : forms) osk_inv_add(cont, f, 1, 0); // fill both columns past the visible rows
    r = Rec();
    osk_ui_draw(&d, &c);
    CHECK(drew(r, "Chest") && drew(r, "STEAL") && drew(r, "PLAYER"));
    std::printf("UI container: %u text quads (budget 1536)\n", r.quads);
    CHECK(r.quads < 1300);
    u16 cn = cont->n;
    press(OSK_BTN_CROSS);
    CHECK_EQ(cont->n, cn - 1);
    CHECK_EQ(acq.calls, 1);
    CHECK(acq.ref == 0x7777 && acq.stolen == 1 && acq.count > 0);
    bool found_stolen = false;
    for (u32 i = 0; i < p->n; i++) found_stolen |= p->s[i].form == acq.form && (p->s[i].flags & OSK_INVF_STOLEN);
    CHECK(found_stolen);
    CHECK_EQ(osk_loot_stored(), 1);
    press(OSK_BTN_RIGHT);
    u16 pn = p->n;
    press(OSK_BTN_CROSS); // store the selected player stack
    CHECK(p->n < pn || cont->n == cn);
    press(OSK_BTN_TRIANGLE);
    CHECK_EQ(cont->n, 0);
    press(OSK_BTN_CIRCLE);
    CHECK_EQ(osk_ui_screen(), OSK_UI_NONE);
    // quest items are never stored
    osk_inv_add(p, KEY, 1, OSK_INVF_QUEST);
    CHECK(osk_ui_open_container(0x7778, CHEST, OSK_CONT_KIND_CONTAINER, 0, "Chest", 0.f));
    OskInventory *c2 = osk_loot_open(0x7778, CHEST, OSK_CONT_KIND_CONTAINER);
    press(OSK_BTN_RIGHT);
    for (int i = 0; i < 80; i++) press(OSK_BTN_CROSS);
    for (u32 i = 0; i < c2->n; i++) CHECK(!(c2->s[i].flags & OSK_INVF_QUEST));
    CHECK(c2->n > 3); // stacks before the (refused) quest key were stored
    bool quest_key = false;
    for (u32 i = 0; i < p->n; i++) quest_key |= p->s[i].form == KEY && (p->s[i].flags & OSK_INVF_QUEST);
    CHECK(quest_key);
    press(OSK_BTN_CIRCLE);
    // capture mode: take all + close by itself
    CHECK(osk_ui_open_container(0x8001, BANDIT, OSK_CONT_KIND_CORPSE, 0, "Bandit", 0.5f));
    OskInventory *corpse = osk_loot_open(0x8001, BANDIT, OSK_CONT_KIND_CORPSE);
    CHECK(corpse->n > 0);
    s32 gold0 = osk_inv_count(p, 0xF);
    for (int i = 0; i < 30 && osk_ui_screen() == OSK_UI_CONTAINER; i++) {
        OskInput none{};
        osk_ui_update(&none, &c, 1.f / 30.f);
    }
    CHECK_EQ(osk_ui_screen(), OSK_UI_NONE);
    CHECK_EQ(corpse->n, 0);
    CHECK_EQ(osk_inv_count(p, 0xF), gold0 + 5);
    OskUiInvStats us;
    osk_ui_inventory_stats(&us);
    CHECK(us.builds > 0 && us.transfers > 0);
    std::printf("HOST UI: %u list builds, max build %u us, last draw %u us (max %u us), %u transfers\n", us.builds,
                us.max_build_us, us.last_draw_us, us.max_draw_us, us.transfers);
    osk_ui_set_item_listener(nullptr);
}

static u8 test_use_fn(u32 base) {
    return base == PURSE ? OSK_WUSE_PICKUP : base == NEST ? OSK_WUSE_PLANT : base == BENCH ? OSK_WUSE_BENCH : 0;
}
/* issue #16: a coin purse is gone once taken, a nest stays; the potion on the shelf comes before its cupboard. */
static void test_purses_and_shelves() {
    osk_witems_reset();
    osk_witems_set_use_fn(test_use_fn);
    OskCellRef refs[] = {
        mkref(0x7100, PURSE, 100, 0, 0, 6),
        mkref(0x7101, NEST, 0, 100, 0, 12),
        mkref(0x7102, PURSE, 0, -100, 0, 6, OSK_REFF_MARKER),
    };
    OskWorldCell cell{};
    cell.id = 3, cell.refs = refs, cell.ref_count = 3;
    /* the world hides only candidates whose state says so (app_ref_state: osk_witems_is_gone) */
    CHECK_EQ(osk_witems_ref_candidate(&refs[0]), OSK_WORLD_CAND_REF);
    CHECK_EQ(osk_witems_ref_candidate(&refs[1]), 0);
    CHECK_EQ(osk_witems_ref_candidate(&refs[2]), 0);
    const OskCellRef gem = mkref(0x7103, GEM, 0, 0, 0, 5);
    CHECK_EQ(osk_witems_ref_candidate(&gem), OSK_WORLD_CAND_ITEM);
    osk_witems_cell_event(1, &cell);
    const f32 eye[3] = {0, 0, 0}, fx[3] = {1, 0, 0}, fy[3] = {0, 1, 0};
    OskWorldItemTarget t;
    CHECK(osk_witems_pick(eye, fx, 150.f, 1e9f, &t) && t.type == OSK_WTARGET_USE && t.kind == OSK_WUSE_PICKUP && t.ref == 0x7100);
    CHECK(osk_witems_pick(eye, fy, 150.f, 1e9f, &t) && t.kind == OSK_WUSE_PLANT);
    osk_witems_set_taken(0x7100, 1);
    osk_witems_set_taken(0x7101, 1); /* a plant is picked once too, and stays: also a persistent one, which the world asks about */
    osk_witems_set_taken(0x70FF, 1);
    auto state = [] { return osk_witems_is_gone(0x7100) && !osk_witems_is_gone(0x7101) && osk_witems_is_gone(0x70FF); };
    CHECK(state() && osk_witems_is_taken(0x7101) && !osk_witems_is_gone(0x7103));
    osk_witems_set_taken(0x70FF, 0);
    CHECK(osk_witems_is_gone(0x7100) && !osk_witems_is_gone(0x7101));
    osk_witems_set_taken(0x70FF, 1);
    CHECK(!osk_witems_pick(eye, fx, 150.f, 1e9f, &t) && !osk_witems_pick(eye, fy, 150.f, 1e9f, &t));
    std::vector<u8> w(4096);
    const u32 wn = osk_witems_save(w.data(), (u32)w.size());
    osk_witems_reset();
    CHECK(!osk_witems_is_taken(0x7100));
    CHECK(wn && osk_witems_load(w.data(), wn) == OSK_OK && osk_witems_is_taken(0x7100));
    CHECK(state()); /* loaded with the cell there */
    osk_witems_cell_event(0, &cell);
    osk_witems_reset();
    CHECK(osk_witems_load(w.data(), wn) == OSK_OK);
    const u32 rev = osk_witems_revision();
    osk_witems_cell_event(1, &cell); /* loaded before its cell: the world is told to look again */
    CHECK(state() && osk_witems_revision() != rev);
    CHECK(!osk_witems_pick(eye, fx, 150.f, 1e9f, &t) && !osk_witems_pick(eye, fy, 150.f, 1e9f, &t));
    osk_witems_cell_event(0, &cell);
    osk_witems_reset();

    /* an open cupboard 100 units ahead (x), its shelves around it */
    const u16 C = OSK_REFF_CONTAINER;
    auto pick = [&](std::vector<OskCellRef> r, f32 dx, f32 dy, f32 dz, f32 occluder = 1e9f) {
        OskWorldCell c{};
        c.id = 4, c.refs = r.data(), c.ref_count = (u32)r.size();
        osk_witems_cell_event(1, &c);
        const f32 l = std::sqrt(dx * dx + dy * dy + dz * dz), d[3] = {dx / l, dy / l, dz / l};
        const u32 ref = osk_witems_pick(eye, d, 180.f, occluder, &t) ? t.ref : 0;
        osk_witems_cell_event(0, &c);
        return ref;
    };
    const OskCellRef cup = mkref(0x7201, CHEST, 100, 0, 0, 80, C), potion = mkref(0x7202, POTION, 110, 20, 10, 5);
    for (int order = 0; order < 2; order++) {
        const std::vector<OskCellRef> r = order ? std::vector<OskCellRef>{potion, cup} : std::vector<OskCellRef>{cup, potion};
        CHECK_EQ(pick(r, 110, 20, 10), 0x7202u);        /* on the potion, behind the cupboard's middle */
        CHECK_EQ(pick(r, 110, 20, 10, 75.f), 0x7202u);  /* the ray meets the cupboard's own collision first */
        CHECK_EQ(pick(r, 110, 26, 10), 0x7202u);        /* a little beside it */
        CHECK_EQ(pick(r, 100, 0, 0), 0x7201u);          /* on the cupboard */
        CHECK_EQ(pick(r, 100, -30, -10), 0x7201u);
        CHECK_EQ(pick(r, 110, 33, 10), 0x7201u);        /* near the potion, not on it */
    }
    CHECK_EQ(pick({cup}, 110, 20, 10), 0x7201u);
    CHECK_EQ(pick({cup, mkref(0x7203, PURSE, 112, -15, 0, 6)}, 112, -15, 0), 0x7203u); /* a coin purse on the shelf */
    CHECK_EQ(pick({mkref(0x7204, BENCH, 100, 0, 0, 80), potion}, 110, 20, 10), 0x7202u); /* on a workbench */
    CHECK_EQ(pick({mkref(0x7205, CHEST, 110, 0, 0, 40, C), mkref(0x7206, GEM, 90, 30, 0, 5)}, 90, 30, 0), 0x7206u); /* in front */
    /* behind a small chest and out of it: the chest */
    CHECK_EQ(pick({mkref(0x7207, CHEST, 80, 0, 0, 20, C), mkref(0x7208, GEM, 120, 0, 0, 5)}, 1, 0, 0), 0x7207u);
    /* a bow across the top of a chest: its sphere covers the chest, its middle does not */
    CHECK_EQ(pick({mkref(0x7209, CHEST, 100, 0, 0, 40, C), mkref(0x720A, BOW, 100, 0, 30, 50)}, 100, 0, 0), 0x7209u);
    CHECK_EQ(pick({mkref(0x7209, CHEST, 100, 0, 0, 40, C), mkref(0x720A, BOW, 100, 0, 30, 50)}, 100, 0, 30), 0x720Au);
    /* what the ray goes into before what it passes near: a knife and a fork side by side under a tray's sphere; a cup on the tray;
     * a flat sack behind a standing one */
    static std::map<u32, std::array<f32, 6>> s_boxes;
    s_boxes = {{0x7301, {-12, -1, 0, 12, 1, 1}}, {0x7302, {-12, -1, 0, 12, 1, 1}}, {0x7303, {-20, -20, 0, 20, 20, 2}}, {0x7304, {-4, -4, 0, 4, 4, 8}},
               {0x7305, {-10, -10, 0, 10, 10, 40}}, {0x7306, {-20, -20, 0, 20, 20, 8}}};
    static f32 s_turn;
    s_turn = 0.f;
    osk_witems_set_box_fn([](u32, u32 index, u32 ref, f32 mn[3], f32 mx[3], f32 m[12]) -> int {
        (void)index;
        const auto b = s_boxes.find(ref);
        if (b == s_boxes.end()) return 0;
        static const std::map<u32, std::array<f32, 3>> at = {{0x7301, {90, 0, -100}}, {0x7302, {90, 5, -100}}, {0x7303, {80, 0, -102}}, {0x7304, {80, 12, -100}}, {0x7305, {60, 30, -102}}, {0x7306, {90, 30, -102}}};
        const auto &p = at.at(ref);
        for (int k = 0; k < 3; k++) mn[k] = b->second[(size_t)k], mx[k] = b->second[(size_t)k + 3];
        const f32 c = std::cos(s_turn), s = std::sin(s_turn);
        const f32 w[12] = {c, -s, 0, p[0], s, c, 0, p[1], 0, 0, 1, p[2]};
        std::memcpy(m, w, sizeof w);
        return 1;
    });
    const std::vector<OskCellRef> table = {mkref(0x7301, GEM, 90, 0, -100, 12), mkref(0x7302, GEM, 90, 5, -100, 12), mkref(0x7303, GEM, 80, 0, -101, 28), mkref(0x7304, GEM, 80, 12, -96, 7)};
    CHECK_EQ(pick(table, 90, 0, -99.5f), 0x7301u);
    CHECK_EQ(pick(table, 90, 5, -99.5f), 0x7302u);
    CHECK_EQ(pick(table, 80, 12, -95), 0x7304u);
    CHECK_EQ(pick(table, 70, -15, -100), 0x7303u);
    const std::vector<OskCellRef> sacks = {mkref(0x7305, CHEST, 60, 30, -82, 25, C), mkref(0x7306, CHEST, 90, 30, -98, 28, C)};
    CHECK_EQ(pick(sacks, 100, 24, -96), 0x7306u);
    CHECK_EQ(pick(sacks, 60, 30, -70), 0x7305u);
    s_turn = 1.5708f; /* turned: the knife lies along y */
    CHECK_EQ(pick({mkref(0x7301, GEM, 90, 0, -100, 12), mkref(0x7302, GEM, 102, 0, -100, 12)}, 90, 10, -99.5f), 0x7301u);
    osk_witems_set_box_fn(nullptr);
    /* dropped on the shelf (a pile is picked 8 units up) */
    osk_inv_player_reset();
    osk_inv_add(osk_inv_player(), GEM, 1, 0);
    const f32 at[3] = {100, -38, -8};
    osk_witems_set_player(at, 0.f, 1, 0); /* heading 0: it lands 48 units along y */
    CHECK_EQ(osk_witems_drop((u32)osk_inv_find(osk_inv_player(), GEM), 1), 1);
    CHECK_EQ(pick({cup}, 100, 10, 0), 0xFF000000u);
    CHECK_EQ(pick({cup}, 100, -30, 0), 0x7201u);
    osk_witems_reset();
    osk_inv_player_reset();
    osk_witems_set_use_fn(nullptr);
}

static double now_us() {
    return std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// HOST timings: pick over a full index, loot resolution, list build.
static void test_timings() {
    osk_witems_reset();
    std::vector<OskCellRef> refs;
    for (u32 i = 0; i < OSK_WITEMS_INDEX_MAX; i++)
        refs.push_back(mkref(0x100000 + i, (i & 1) ? GEM : CHEST, (f32)(i % 40) * 50.f, (f32)(i / 40) * 50.f, 0, 10,
                             (i & 1) ? 0 : OSK_REFF_CONTAINER));
    OskWorldCell cell{};
    cell.id = 9;
    cell.refs = refs.data();
    cell.ref_count = (u32)refs.size();
    double t0 = now_us();
    osk_witems_cell_event(1, &cell);
    double t_index = now_us() - t0;
    OskWitemsStats ws;
    osk_witems_stats(&ws);
    CHECK_EQ(ws.indexed, OSK_WITEMS_INDEX_MAX);
    const f32 eye[3] = {-10, 0, 0}, dir[3] = {1, 0, 0};
    OskWorldItemTarget t;
    const int N = 2000;
    t0 = now_us();
    int hits = 0;
    for (int i = 0; i < N; i++) hits += osk_witems_pick(eye, dir, 150.f, 1e9f, &t);
    double t_pick = (now_us() - t0) / N;
    CHECK_EQ(hits, N);
    OskInvStack st[48];
    OskInventory inv;
    t0 = now_us();
    for (u32 i = 0; i < 1000; i++) {
        osk_inv_init(&inv, st, 48);
        osk_loot_resolve_container(CHEST, osk_loot_seed(i + 1), 1, &inv);
    }
    double t_loot = (now_us() - t0) / 1000;
    osk_inv_player_reset();
    for (u32 f : {(u32)DAGGER, (u32)GREATSWORD, (u32)POTION, (u32)FOOD, (u32)GEM, (u32)INGR, (u32)BOOK, (u32)KEY,
                  (u32)SOULGEM, (u32)ARROW, (u32)HELMET, (u32)CUIRASS, 0xFu})
        osk_inv_add(osk_inv_player(), f, 3, 0);
    u16 idx[OSK_INV_PLAYER_CAP];
    t0 = now_us();
    u32 nl = 0;
    for (int i = 0; i < 1000; i++) nl += osk_inv_list(osk_inv_player(), OSK_ICAT_ALL, idx, OSK_INV_PLAYER_CAP);
    double t_list = (now_us() - t0) / 1000;
    CHECK_EQ(nl, 1000u * osk_inv_player()->n);
    std::printf("HOST timings: index %u refs %.1f us, pick (%u entries) %.2f us, container resolve %.2f us, "
                "list %u stacks %.2f us, static storage %u KB\n",
                (unsigned)refs.size(), t_index, (unsigned)ws.indexed, t_pick, t_loot, (unsigned)osk_inv_player()->n, t_list,
                (unsigned)(osk_inventory_static_bytes() >> 10));
    osk_witems_cell_event(0, &cell);
}

// Optional: real converted data (records.osk + actor_records.osk). Skips without it.
static void test_real_data() {
    const char *env = std::getenv("OSK_DATA");
    std::string dir = env ? env : (std::string(std::getenv("HOME") ? std::getenv("HOME") : ".") + "/OpenSK-Vita-data/");
    if (!dir.empty() && dir.back() != '/') dir += '/';
    std::string rec = dir + "records.osk", act = dir + "actor_records.osk";
    FILE *f = std::fopen(rec.c_str(), "rb");
    if (!f) { std::printf("real data: skipped (no %s)\n", rec.c_str()); return; }
    std::fclose(f);
    osk_items_shutdown();
    osk_pak_unmount_all();
    CHECK(osk_pak_mount(rec.c_str()) != nullptr);
    osk_pak_mount(act.c_str());
    CHECK_EQ(osk_items_init(), OSK_OK);
    OskItemDbStats st;
    osk_items_stats(&st);
    OskItemInfo it;
    CHECK(osk_items_get(0x12EB7, &it) && it.kind == OSK_ITEM_WEAPON && it.damage == 7.f);
    CHECK(osk_items_get(OSK_FORM_GOLD, &it) && !std::strcmp(it.name, "Gold") && it.value == 1 && it.weight == 0.f);
    CHECK(osk_items_get(0x12E49, &it) && it.kind == OSK_ITEM_ARMOR && it.armor_rating == 25.f && (it.biped & 4));
    CHECK(osk_items_get(0x12EB6, &it) && (it.biped & 0x200));
    u64 k = osk_items_armor_model(0x12E49, 0);
    CHECK(k != 0);
    CHECK(osk_items_is_container(0x78C0D) && osk_items_is_container(0x845));
    { /* issue #16: everybody placed has a name, whatever levelled lists their templates go through */
        static OskRecLookup npca;
        static OskRecNpcLook look;
        CHECK(osk_rec_lookup_open(&npca, F("NPCA")));
        osk_items_set_npc_look_fn([](u32 npc) -> const OskRecNpcLook * {
            return osk_rec_lookup_row(&npca, npc, &look, sizeof look) ? &look : nullptr;
        });
        char n[64];
        /* Helgen's Stormcloak prisoner, a fort's Stormcloak and Imperial soldiers (both through LVLN templates) */
        for (u32 f : {0xFE511u, 0xEA326u, 0xEA325u}) {
            CHECK(osk_items_npc_name(f, n, sizeof n));
            std::printf("real data: NPC_ %08x is \"%s\"\n", f, n);
        }
        u32 nameless = 0;
        for (u32 i = 0; i < npca.hdr.count; i++)
            if (!osk_items_npc_name(npca.keys[i], n, sizeof n)) {
                if (nameless++ < 12) std::printf("real data: NPC_ %08x has no name\n", npca.keys[i]);
            }
        std::printf("real data: %u of %u looks nameless\n", nameless, npca.hdr.count);
        osk_items_set_npc_look_fn(nullptr);
        osk_rec_lookup_close(&npca);
    }
    { /* issue #29: no levelled list of the game, given as an item, leaves a list, a form without a record or no name */
        static OskRecLookup lv;
        CHECK(osk_rec_lookup_open(&lv, F("LVLI")));
        static OskInvStack gs[512];
        OskInventory g;
        u32 rolls = 0, given = 0, bad = 0;
        for (u32 level : {1u, 10u, 25u, 50u}) {
            osk_loot_set_level(level);
            for (u32 i = 0; i < lv.hdr.count; i++, rolls++) {
                osk_inv_init(&g, gs, 512);
                osk_inv_add(&g, lv.keys[i], 1, 0);
                for (u32 j = 0; j < g.n; j++, given++) {
                    const int known = osk_items_get(gs[j].form, &it);
                    if (known && (it.playable || it.flags & OSK_RMISC_NOT_PLAYABLE) && !osk_items_is_list(gs[j].form) && it.value >= 0 && it.weight >= 0.f) continue;
                    if (bad++ < 12) std::printf("real data: list %08x gives %08x \"%s\" (value %d)\n", lv.keys[i], gs[j].form, it.name, (int)it.value);
                }
            }
        }
        std::printf("real data: %u rolls of %u lists gave %u stacks, %u bad\n", rolls, lv.hdr.count, given, bad);
        osk_loot_set_level(1);
        osk_rec_lookup_close(&lv);
    }
    OskInvStack s[48];
    OskInventory inv;
    double t0 = now_us();
    osk_inv_init(&inv, s, 48);
    osk_loot_resolve_container(0x78C0D, osk_loot_seed(0x78C10), 1, &inv);
    double t_chest = now_us() - t0;
    u32 chest_n = inv.n;
    t0 = now_us();
    osk_inv_init(&inv, s, 48);
    osk_loot_resolve_container(0x78C0D, osk_loot_seed(0x78C10), 1, &inv);
    double t_chest_warm = now_us() - t0;
    CHECK_EQ(inv.n, chest_n);
    CHECK(chest_n > 0);
    t0 = now_us();
    osk_inv_init(&inv, s, 48);
    osk_loot_resolve_container(0x845, osk_loot_seed(0x12DF8), 1, &inv);
    double t_barrel = now_us() - t0;
    u32 barrel_n = inv.n;
    // a placed wolf (EncWolf 0x23ABE): wolves carry a pelt/tooth death item
    osk_inv_init(&inv, s, 48);
    osk_loot_resolve_npc(0x23ABE, osk_loot_seed(0x9F361), 1, &inv);
    u32 wolf_n = inv.n;
    char names[256] = "";
    for (u32 i = 0; i < inv.n && std::strlen(names) < 200; i++) {
        osk_items_get(inv.s[i].form, &it);
        std::strncat(names, it.name, 40);
        std::strcat(names, "; ");
    }
    CHECK(wolf_n > 0);
    std::printf("real data: %u tables, %u KB keys; Alvor chest %u stacks (%.0f us cold, %.0f us warm), barrel %u stacks (%.0f us), "
                "wolf %u stacks: %s\n",
                st.tables, st.key_bytes >> 10, chest_n, t_chest, t_chest_warm, barrel_n, t_barrel, wolf_n, names);
}

static void test_scabbard() {
    osk_scabbard_reset();
    CHECK_EQ(osk_scabbard_mask(osk_path_key("meshes/weapons/iron/longsword.nif")), 1u);
    CHECK_EQ(osk_scabbard_mask(osk_path_key("meshes/weapons/dagger.nif")), 6u);
    CHECK_EQ(osk_scabbard_mask(osk_path_key("meshes/weapons/test.nif")), 0u); /* no scabbard: not kept */
    CHECK_EQ(osk_scabbard_mask(osk_path_key("meshes/weapons/missing.nif")), 0u);
    CHECK_EQ(osk_scabbard_mask(0), 0u);
    osk_scabbard_reset();
}

static u32 s_test_perks[8];
static u32 s_test_perk_n = 0;
static int test_has_perk(u32 p) {
    for (u32 i = 0; i < s_test_perk_n; i++)
        if (s_test_perks[i] == p) return 1;
    return 0;
}
static f32 s_lvlg_val = 0.f;
static f32 test_lvlg(u32 g) { (void)g; return s_lvlg_val; }

static void test_parity_fixes() {
    /* 1. Dual-wielding weapons (right hand + left hand) */
    osk_inv_player_reset();
    OskInventory *p = osk_inv_player();
    osk_inv_add(p, DAGGER, 1, 0);
    CHECK_EQ(osk_inv_equip_hand(DAGGER, 1, 1), OSK_OK);
    OskInvEquipStats es;
    osk_inv_equip_stats(&es);
    CHECK_EQ(es.weapon, IRON_SWORD);
    CHECK_EQ(es.offhand_weapon, DAGGER);
    CHECK_EQ(es.dual_wield, 1);
    CHECK_EQ(es.shield, 0u); /* offhand weapon unequips shield */
    CHECK_EQ(osk_inv_equip_hand(DAGGER, 1, 0), OSK_OK);
    osk_inv_equip_stats(&es);
    CHECK_EQ(es.dual_wield, 0);
    CHECK_EQ(es.weapon, IRON_SWORD);

    /* 2. Concentrated Poison (2 charges) & Experimenter perk ranks */
    s_test_perks[0] = 0x00105F2Fu; /* Concentrated Poison */
    s_test_perks[1] = 0x00058218u; /* Experimenter 1 */
    s_test_perks[2] = 0x00105F2Au; /* Experimenter 2 */
    s_test_perk_n = 3;
    osk_inv_set_perk_fn(test_has_perk);
    osk_inv_add(p, POISON, 1, 0);
    CHECK_EQ(osk_inv_use(POISON), OSK_OK);
    u32 pf = 0, pch = 0;
    CHECK(osk_inv_weapon_poison(&pf, &pch, nullptr, 0) > 0 && pch == 2);
    OskWeaponStrikeResult sr;
    CHECK(osk_inv_weapon_strike(IRON_SWORD, &sr) && sr.triggered_poison);
    CHECK(osk_inv_weapon_poison(&pf, &pch, nullptr, 0) > 0 && pch == 1);
    CHECK(osk_inv_weapon_strike(IRON_SWORD, &sr) && sr.triggered_poison);
    CHECK_EQ(osk_inv_weapon_poison(&pf, &pch, nullptr, 0), 0u);

    osk_made_reset();
    osk_inv_add(p, INGR, 1, 0);
    CHECK_EQ(osk_inv_use(INGR), OSK_OK);
    CHECK_EQ(osk_ingr_known(INGR), 0x7u & ((1u << 1) - 1u)); /* synthetic INGR has 1 effect -> mask 0x1 */
    osk_inv_set_perk_fn(nullptr);

    /* 3. Stolen-flag drop preservation (no laundering) */
    osk_witems_reset();
    osk_inv_player_reset();
    osk_inv_add(p, GEM, 2, 0);
    osk_inv_add(p, GEM, 2, OSK_INVF_STOLEN);
    int stolen_idx = -1, plain_idx = -1;
    for (u32 i = 0; i < p->n; i++) {
        if (p->s[i].form == GEM && (p->s[i].flags & OSK_INVF_STOLEN)) stolen_idx = (int)i;
        if (p->s[i].form == GEM && !(p->s[i].flags & OSK_INVF_STOLEN)) plain_idx = (int)i;
    }
    CHECK(stolen_idx >= 0 && plain_idx >= 0);
    CHECK_EQ(osk_witems_drop((u32)stolen_idx, 1), 1);
    /* Plain stack must remain untouched at 2, stolen stack drops to 1 */
    s32 plain_left = 0, stolen_left = 0;
    for (u32 i = 0; i < p->n; i++) {
        if (p->s[i].form == GEM && (p->s[i].flags & OSK_INVF_STOLEN)) stolen_left = p->s[i].count;
        if (p->s[i].form == GEM && !(p->s[i].flags & OSK_INVF_STOLEN)) plain_left = p->s[i].count;
    }
    CHECK_EQ(plain_left, 2);
    CHECK_EQ(stolen_left, 1);
    CHECK(osk_witems_dropped(0) && (osk_witems_dropped(0)->flags & OSK_INVF_STOLEN));
    /* Dropping a plain gem next to a stolen gem creates a SEPARATE pile (no stolen-flag merge!) */
    for (u32 i = 0; i < p->n; i++)
        if (p->s[i].form == GEM && !(p->s[i].flags & OSK_INVF_STOLEN)) plain_idx = (int)i;
    CHECK_EQ(osk_witems_drop((u32)plain_idx, 1), 1);
    CHECK(osk_witems_dropped(1) && !(osk_witems_dropped(1)->flags & OSK_INVF_STOLEN));

    /* 4. Loot level setter + container store eviction beyond OSK_CONT_MAX modified containers */
    osk_witems_reset();
    osk_loot_set_level(20);
    CHECK_EQ(osk_loot_level(), 20u);
    osk_loot_set_global_fn(test_lvlg);
    s_lvlg_val = 0.f;
    for (u32 i = 0; i < OSK_CONT_MAX + 12; i++) {
        OskInventory *ci = osk_loot_open(0x50000 + i, CHEST, OSK_CONT_KIND_CONTAINER);
        CHECK(ci != nullptr);
        osk_loot_touch(0x50000 + i);
    }
    osk_loot_set_level(1);
    osk_loot_set_global_fn(nullptr);

    /* 4b. The player's own chest stays, whatever is opened and changed after it; what is taken stays taken */
    osk_witems_reset();
    OskInventory *own = osk_loot_open(0x70000, HOME_CHEST, OSK_CONT_KIND_CONTAINER);
    CHECK(own && osk_inv_add(own, GEM, 3, 0) == 3);
    osk_loot_touch(0x70000);
    const s32 had = osk_inv_count(own, GEM);
    for (u32 i = 0; i < OSK_CONT_MAX * 2; i++) {
        OskInventory *ci = osk_loot_open(0x50000 + i, i & 1 ? URN : BANDIT, i & 1 ? OSK_CONT_KIND_CONTAINER : OSK_CONT_KIND_CORPSE);
        CHECK(ci != nullptr);
        if (i & 2) osk_inv_clear(ci);
        osk_loot_touch(0x50000 + i);
    }
    CHECK_EQ(osk_inv_count(osk_loot_open(0x70000, HOME_CHEST, OSK_CONT_KIND_CONTAINER), GEM), had);
    {
        std::vector<u8> blob(4 << 20);
        const u32 bn = osk_loot_save(blob.data(), (u32)blob.size());
        CHECK(bn > 0);
        std::printf("container store: %u changed containers, %u bytes in the save\n", (unsigned)osk_loot_stored(), (unsigned)bn);
        CHECK_EQ(osk_loot_load(blob.data(), bn), OSK_OK);
        CHECK_EQ(osk_inv_count(osk_loot_open(0x70000, HOME_CHEST, OSK_CONT_KIND_CONTAINER), GEM), had);
        CHECK_EQ(osk_loot_stored(), (u32)OSK_CONT_MAX);
    }
    for (u32 i = 0; i < 10000; i++) osk_witems_set_taken(0x100000 + i * 3, 1);
    CHECK(osk_witems_is_taken(0x100000) && osk_witems_is_taken(0x100000 + 9999 * 3));
    osk_witems_reset();

    /* 5. Weapon enchantment charge tracking, strike drain & OskMadeItem v2 save round-trip */
    osk_made_reset();
    OskMadeItem m{};
    m.base = IRON_SWORD;
    m.ench = 0x0004605Au;
    m.n = 1;
    m.fx[0] = {0x00046059u, 15.f, 0};
    m.max_charge = 500.f;
    m.charge_cost = 100.f;
    std::snprintf(m.name, sizeof m.name, "Flameblade");
    u32 made_sword = osk_items_make(&m);
    CHECK(made_sword >= OSK_FORM_MADE);
    f32 cur = 0.f, mx = 0.f, cst = 0.f;
    CHECK(osk_inv_weapon_charge(made_sword, &cur, &mx, &cst));
    CHECK(std::fabs(cur - 500.f) < 1e-2f && std::fabs(mx - 500.f) < 1e-2f && std::fabs(cst - 100.f) < 1e-2f);
    CHECK(osk_inv_weapon_strike(made_sword, &sr) && sr.triggered_ench && sr.health_dmg > 0.f);
    CHECK(osk_inv_weapon_charge(made_sword, &cur, &mx, &cst) && std::fabs(cur - 400.f) < 1e-2f);
    std::vector<u8> mblob(65536);
    u32 msz = osk_made_save(mblob.data(), (u32)mblob.size());
    CHECK(msz > 0);
    osk_made_reset();
    CHECK_EQ(osk_made_load(mblob.data(), msz), OSK_OK);
    const OskMadeItem *rm = osk_item_made(made_sword);
    CHECK(rm && std::fabs(rm->max_charge - 500.f) < 1e-2f && std::strcmp(rm->name, "Flameblade") == 0);
}

int main() {
    std::string pak = build_pak();
    CHECK(osk_pak_mount(pak.c_str()) != nullptr);
    CHECK_EQ(osk_items_init(), OSK_OK);
    test_issue29();
    test_item_db();
    test_not_playable();
    test_npc_names();
    test_inventory();
    test_loot();
    test_dress();
    test_player();
    test_world_items();
    test_purses_and_shelves();
    test_ui_screens();
    test_timings();
    test_scabbard();
    test_parity_fixes();
    osk_items_shutdown();
    osk_pak_unmount_all();
    std::remove(pak.c_str());
    test_real_data();
    osk_items_shutdown();
    osk_pak_unmount_all();
    if (g_failures) {
        std::fprintf(stderr, "test_inventory: %d failures\n", g_failures);
        return 1;
    }
    std::printf("test_inventory: OK\n");
    return 0;
}
