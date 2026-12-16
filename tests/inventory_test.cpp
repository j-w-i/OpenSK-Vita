// engine/inventory host tests (Agent I1): item db over synthetic OSKR tables, inventories, levelled-list loot,
// player equipment rules, consumables, world-item index/pick/take/drop, the INVT/WITM/LOOT save blobs (incl. corrupt
// input) and HOST timings. An optional real-data section runs against records.osk/actor_records.osk when present.
#include "asset_test_util.h"

#include <common/pak_writer.h>

#include <chrono>
#include <cmath>
#include <map>

#include <osk/actors.h>
#include <osk/records.h>

#include "asset/pak.h"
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
    DAGGER = 0x100, GREATSWORD = 0x101, BOW = 0x102, IRON_SWORD = 0x12EB7,
    HELMET = 0x200, CUIRASS = 0x201, IRON_SHIELD = 0x12EB6, IRON_HELMET = 0x12E4D,
    POTION = 0x300, FOOD = 0x301, STAMINA_FX = 0x302, POISON = 0x303,
    GEM = 0x400, INGR = 0x410, BOOK = 0x420, KEY = 0x430, SOULGEM = 0x440, ARROW = 0x450, UNNAMED = 0x460,
    LVL_PICK = 0x500, LVL_ALL = 0x501, LVL_NONE = 0x502, LVL_EACH = 0x503,
    CHEST = 0x600, BANDIT = 0x700, BANDIT_T = 0x701, OUTFIT = 0x800, ARMA_HELM = 0x900, MISSING = 0x999,
};

static std::string build_pak() {
    Pool strp, astr;
    Table weap(F("WEAP"), sizeof(OskRecWeap)), armo(F("ARMO"), sizeof(OskRecArmo)), ammo(F("AMMO"), sizeof(OskRecAmmo)),
        misc(F("MISC"), sizeof(OskRecItem)), keym(F("KEYM"), sizeof(OskRecItem)), book(F("BOOK"), sizeof(OskRecBook)),
        alch(F("ALCH"), sizeof(OskRecAlch)), ingr(F("INGR"), sizeof(OskRecIngr)), slgm(F("SLGM"), sizeof(OskRecSlgm)),
        cont(F("CONT"), sizeof(OskRecCont)), lvli(F("LVLI"), sizeof(OskRecLvl)), otft(F("OTFT"), sizeof(OskRecOtft)),
        npc(F("NPC_"), sizeof(OskRecNpc)), arma(F("ARMA"), sizeof(OskRecArma));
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
    }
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
    misc.put(GEM, item("Gem", 100, 0.1f, "meshes/clutter/gem.nif"));
    misc.put(0xF, item("Gold", 1, 0.f));
    misc.put(UNNAMED, item(nullptr, 0, 0.f));
    keym.put(KEY, item("Key", 0, 0.f));
    { OskRecIngr r{}; r.item = item("Wheat", 2, 0.1f); r.effects = ingr.list({0x3EB15, fbits(3.f), 0, 0}, 4); ingr.put(INGR, r); }
    { OskRecBook r{}; r.item = item("Book", 25, 1.f); book.put(BOOK, r); }
    { OskRecSlgm r{}; r.item = item("Soul Gem", 50, 0.5f); slgm.put(SOULGEM, r); }
    { OskRecAmmo r{}; r.item = item("Arrow", 1, 0.f); r.damage = 8.f; ammo.put(ARROW, r); }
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
    {
        OskRecCont r{};
        r.name = strp.add("Chest");
        r.items = cont.list({LVL_ALL, 1, DAGGER, 1, LVL_NONE, 3, UNNAMED, 1, MISSING, 1}, 2);
        cont.put(CHEST, r);
    }
    { OskRecOtft r{}; r.items = otft.list({HELMET, CUIRASS}, 1); otft.put(OUTFIT, r); }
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
    }
    std::string path = test_tmp_path("inventory_records.osk");
    osk::PakWriter pw;
    CHECK(pw.open(path, 1));
    for (Table *t : {&weap, &armo, &ammo, &misc, &keym, &book, &alch, &ingr, &slgm, &cont, &lvli, &otft, &npc, &arma}) {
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
    CHECK(osk_items_armor_model(HELMET, 1) == osk_path_key("meshes/armor/iron/1stpersonhelmetm_1.nif"));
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

static void test_inventory() {
    OskInvStack st[4];
    OskInventory inv;
    osk_inv_init(&inv, st, 4);
    CHECK_EQ(osk_inv_add(&inv, GEM, 2, 0), 2);
    CHECK_EQ(osk_inv_add(&inv, GEM, 3, 0), 3);
    CHECK_EQ(inv.n, 1);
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
    CHECK_EQ(dst.n, 2); // stolen gold kept apart
    CHECK_EQ(osk_inv_remove(&inv, MISSING, 1), 0);
}

static void inv_snapshot(const OskInventory *inv, std::map<u32, s32> &m) {
    m.clear();
    for (u32 i = 0; i < inv->n; i++) m[inv->s[i].form] += inv->s[i].count;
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
    CHECK_EQ(es.weapon, 0);
    CHECK_EQ(osk_inv_equip(IRON_SWORD, 1), OSK_OK);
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
    CHECK_EQ(osk_inv_use(POISON), OSK_ERR_UNSUPPORTED);
    CHECK_EQ(osk_inv_use(GEM), OSK_ERR_NOT_FOUND);
    CHECK_EQ(osk_inv_count(p, POISON), 1);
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
    CHECK(after < before);                 // potions were drunk
    CHECK_EQ(osk_inv_count(p, POISON), 3); // poisons are not usable
    // APPAREL: equip the helmet from the list
    press(OSK_BTN_LEFT);
    for (int i = 0; i < 12 && !osk_inv_is_equipped(HELMET); i++) { press(OSK_BTN_CROSS); if (!osk_inv_is_equipped(HELMET)) { press(OSK_BTN_CROSS); press(OSK_BTN_DOWN); } }
    CHECK(osk_inv_is_equipped(HELMET));
    // drop (SQUARE) one item of the selected stack
    s32 stacks_before = 0;
    for (u32 i = 0; i < p->n; i++) stacks_before += p->s[i].count;
    press(OSK_BTN_SQUARE);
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
    CHECK(osk_items_get(0x12E49, &it) && it.kind == OSK_ITEM_ARMOR && it.armor_rating == 25.f && (it.biped & 4));
    CHECK(osk_items_get(0x12EB6, &it) && (it.biped & 0x200));
    u64 k = osk_items_armor_model(0x12E49, 0);
    CHECK(k != 0);
    CHECK(osk_items_is_container(0x78C0D) && osk_items_is_container(0x845));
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

int main() {
    std::string pak = build_pak();
    CHECK(osk_pak_mount(pak.c_str()) != nullptr);
    CHECK_EQ(osk_items_init(), OSK_OK);
    test_item_db();
    test_inventory();
    test_loot();
    test_player();
    test_world_items();
    test_ui_screens();
    test_timings();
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
