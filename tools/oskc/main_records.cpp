// osk-records: gameplay records -> records.osk, and a dump tool for it. Owner: B3.
//
//   osk-records --data <Skyrim/Data> [--out records.osk] [--lang English] [--plugins Skyrim.esm,Update.esm] [--no-book-text]
//               [--no-keep-existing] [--allow-drop] [--pc-level N]
//       --pc-level: the player's level the levelled actors are picked at (default 1, a new game; osk/actors.h 'ALVL').
//       Writes records.osk + records_report.txt (counts, unresolved references, string lookup failures) next to --out.
//       Entries of an existing --out pak that this run does not produce are kept (--no-keep-existing: not kept).
//       The run refuses (exit 3, nothing written) to drop any table/entry the existing --out pak holds unless
//       --allow-drop is given (records_guard.h, T-P2).
//   osk-records dump [--pak records.osk] --form 0x00012EB7 | --edid IronSword | --table WEAP [--limit N | --key 0x..] | --gmst fJumpHeightMin
//                    | --stats
#include "bsa.h"
#include "plugin_list.h"
#include "esm_reader.h"
#include "records_convert.h"
#include "records_guard.h"
#include "subrec_records.h"
#include <osk/records_quest.h>
#include <osk/records_magic.h>
#include <osk/records_dobj.h>
#include <osk/records_ext.h>
#include <osk/records_parity.h>
#include "strings_table.h"
#include "world_bsa_list.h"
#include "util.h"

#include "common/pak_writer.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unistd.h>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

using namespace osk;

static const char *kDefaultOut = OSK_DEFAULT_DATA "/records.osk";

static bool write_text(const std::string &path, const std::string &s) {
    FILE *f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    std::fwrite(s.data(), 1, s.size(), f);
    return std::fclose(f) == 0;
}

static u32 fourcc_of(const std::string &s) {
    char b[4] = {' ', ' ', ' ', ' '};
    for (size_t i = 0; i < 4 && i < s.size(); i++) b[i] = s[i];
    if (s.size() == 3) b[3] = '_';  // "NPC" -> NPC_
    return OSK_FOURCC(b[0], b[1], b[2], b[3]);
}

// ------------------------------------------------------------------------------------------------
// dump
struct Pak {
    FILE *f = nullptr;
    std::vector<OskPakEntry> toc;
    std::map<u64, std::vector<u8>> cache;
    ~Pak() { if (f) std::fclose(f); }
    bool open(const std::string &p) {
        f = std::fopen(p.c_str(), "rb");
        if (!f) return false;
        OskPakHeader h{};
        if (std::fread(&h, sizeof h, 1, f) != 1 || h.magic != OSK_PAK_MAGIC) return false;
        toc.resize(h.entry_count);
        std::fseek(f, (long)h.toc_offset, SEEK_SET);
        return std::fread(toc.data(), sizeof(OskPakEntry), toc.size(), f) == toc.size();
    }
    const std::vector<u8> *get(u64 key) {
        auto it = cache.find(key);
        if (it != cache.end()) return &it->second;
        for (const auto &e : toc)
            if (e.key == key) {
                std::vector<u8> b(e.size);
                std::fseek(f, (long)e.offset, SEEK_SET);
                if (std::fread(b.data(), 1, b.size(), f) != b.size()) return nullptr;
                return &(cache[key] = std::move(b));
            }
        return nullptr;
    }
    const std::vector<u8> *table(u32 fourcc) { return get(rec::table_key(fourcc)); }
};

struct Field {
    const char *name;
    u32 off;
    char kind;   // x u32 form id, d s32, u u32, f f32, s STRP, L STRL, b u8, c s8, h u16, H s16, k u64, B u8[n], F f32[n], X u32[n] form ids, E list(n u32/entry)
    u32 n;
};
#define FX(T, m) {#m, (u32)offsetof(T, m), 'x', 0}
#define FD(T, m) {#m, (u32)offsetof(T, m), 'd', 0}
#define FU(T, m) {#m, (u32)offsetof(T, m), 'u', 0}
#define FF(T, m) {#m, (u32)offsetof(T, m), 'f', 0}
#define FS(T, m) {#m, (u32)offsetof(T, m), 's', 0}
#define FB(T, m) {#m, (u32)offsetof(T, m), 'b', 0}
#define FC(T, m) {#m, (u32)offsetof(T, m), 'c', 0}
#define FH(T, m) {#m, (u32)offsetof(T, m), 'h', 0}
#define FSH(T, m) {#m, (u32)offsetof(T, m), 'H', 0}
#define FK(T, m) {#m, (u32)offsetof(T, m), 'k', 0}
#define FE(T, m, w) {#m, (u32)offsetof(T, m), 'E', w}
#define FA(T, m, k, n) {#m, (u32)offsetof(T, m), k, n}
#define ITEM(T)                                                                                          \
    {"name", (u32)offsetof(T, item.name), 's', 0}, {"model", (u32)offsetof(T, item.model), 's', 0},      \
        {"model_key", (u32)offsetof(T, item.model_key), 'k', 0}, {"value", (u32)offsetof(T, item.value), 'd', 0}, \
        {"weight", (u32)offsetof(T, item.weight), 'f', 0}, {"keywords", (u32)offsetof(T, item.keywords), 'E', 1}

struct Wrap { OskRecItem item; };
static const std::map<u32, std::vector<Field>> &fields() {
    static std::map<u32, std::vector<Field>> m = {
        {fourcc_of("GMST"), {FX(OskRecGmst, form_id), FS(OskRecGmst, name), {"type", 8, 'b', 0}, {"v.f", 12, 'f', 0}, {"v.i", 12, 'd', 0}, {"v.s", 12, 's', 0}}},
        {fourcc_of("KYWD"), {FS(OskRecKywd, edid)}},
        {fourcc_of("MOVT"), {FS(OskRecMovt, name), FA(OskRecMovt, speed, 'F', 11), FA(OskRecMovt, anim_change, 'F', 3)}},
        {fourcc_of("RACE"), {FS(OskRecRace, name), FA(OskRecRace, skeleton, 'S', 2), FA(OskRecRace, skeleton_key, 'K', 2),
                             FX(OskRecRace, flags), FA(OskRecRace, height, 'F', 2), FA(OskRecRace, weight, 'F', 2),
                             FF(OskRecRace, start_health), FF(OskRecRace, start_magicka), FF(OskRecRace, start_stamina),
                             FF(OskRecRace, carry_weight), FF(OskRecRace, mass), FF(OskRecRace, accel), FF(OskRecRace, decel),
                             FU(OskRecRace, size), FF(OskRecRace, regen_health), FF(OskRecRace, regen_magicka),
                             FF(OskRecRace, regen_stamina), FF(OskRecRace, unarmed_damage), FF(OskRecRace, unarmed_reach),
                             FA(OskRecRace, movt, 'X', 6), FX(OskRecRace, skin), FX(OskRecRace, armor_race),
                             FA(OskRecRace, skill_boosts, 'B', 14), FE(OskRecRace, keywords, 1), FE(OskRecRace, spells, 1),
                             FA(OskRecRace, voice, 'X', 2)}},
        {fourcc_of("AGRO"), {FH(OskRecAggro, warn), FH(OskRecAggro, warn_attack), FH(OskRecAggro, attack)}},
        {fourcc_of("NPC_"), {FS(OskRecNpc, name), FS(OskRecNpc, short_name), FX(OskRecNpc, race), FX(OskRecNpc, klass),
                             FX(OskRecNpc, acbs_flags), FSH(OskRecNpc, level), FH(OskRecNpc, calc_min_level), FH(OskRecNpc, calc_max_level),
                             FH(OskRecNpc, speed_mult), FSH(OskRecNpc, magicka_offset), FSH(OskRecNpc, stamina_offset),
                             FSH(OskRecNpc, health_offset), FH(OskRecNpc, template_flags), FSH(OskRecNpc, disposition_base),
                             FX(OskRecNpc, template_form), FX(OskRecNpc, voice), FX(OskRecNpc, outfit), FX(OskRecNpc, sleep_outfit),
                             FX(OskRecNpc, combat_style), FX(OskRecNpc, skin), FX(OskRecNpc, death_item), FX(OskRecNpc, crime_faction),
                             FX(OskRecNpc, hair_color), FX(OskRecNpc, face_texture_set), FX(OskRecNpc, default_package_list),
                             FF(OskRecNpc, height), FF(OskRecNpc, weight), FA(OskRecNpc, skill_values, 'B', 18),
                             FA(OskRecNpc, skill_offsets, 'B', 18), FH(OskRecNpc, health), FH(OskRecNpc, magicka), FH(OskRecNpc, stamina),
                             FA(OskRecNpc, ai, 'B', 8), FS(OskRecNpc, face_geom), FS(OskRecNpc, face_tint),
                             FE(OskRecNpc, factions, 2), FE(OskRecNpc, packages, 1), FE(OskRecNpc, inventory, 2),
                             FE(OskRecNpc, spells, 1), FE(OskRecNpc, keywords, 1), FE(OskRecNpc, head_parts, 1), FE(OskRecNpc, perks, 2)}},
        {fourcc_of("WEAP"), {ITEM(OskRecWeap), FH(OskRecWeap, damage), FB(OskRecWeap, anim_type), FH(OskRecWeap, flags),
                             FH(OskRecWeap, crit_damage), FF(OskRecWeap, speed), FF(OskRecWeap, reach), FF(OskRecWeap, range_min),
                             FF(OskRecWeap, range_max), FF(OskRecWeap, crit_mult), FF(OskRecWeap, stagger), FD(OskRecWeap, skill),
                             FX(OskRecWeap, enchantment), FX(OskRecWeap, template_form), FX(OskRecWeap, equip_type)}},
        {fourcc_of("ARMO"), {ITEM(OskRecArmo), FS(OskRecArmo, female_model), FF(OskRecArmo, armor_rating), FX(OskRecArmo, biped_flags),
                             FU(OskRecArmo, armor_type), FX(OskRecArmo, race), FX(OskRecArmo, enchantment), FX(OskRecArmo, template_form),
                             FE(OskRecArmo, addons, 1)}},
        {fourcc_of("AMMO"), {ITEM(OskRecAmmo), FX(OskRecAmmo, projectile), FX(OskRecAmmo, flags), FF(OskRecAmmo, damage)}},
        {fourcc_of("MISC"), {ITEM(OskRecMisc), FX(OskRecMisc, flags)}},
        {fourcc_of("KEYM"), {ITEM(Wrap)}},
        {fourcc_of("BOOK"), {ITEM(OskRecBook), FB(OskRecBook, flags), FB(OskRecBook, type), FX(OskRecBook, teaches), {"text", (u32)offsetof(OskRecBook, text), 'L', 0}}},
        {fourcc_of("ALCH"), {ITEM(OskRecAlch), FX(OskRecAlch, flags), FX(OskRecAlch, addiction), FF(OskRecAlch, addiction_chance),
                             FX(OskRecAlch, sound_consume), FE(OskRecAlch, effects, 4)}},
        {fourcc_of("INGR"), {ITEM(OskRecIngr), FD(OskRecIngr, ingredient_value), FX(OskRecIngr, flags), FE(OskRecIngr, effects, 4)}},
        {fourcc_of("SLGM"), {ITEM(OskRecSlgm), FB(OskRecSlgm, soul), FB(OskRecSlgm, capacity), FX(OskRecSlgm, linked_filled)}},
        {fourcc_of("CONT"), {FS(OskRecCont, name), FS(OskRecCont, model), FX(OskRecCont, flags), FF(OskRecCont, weight), FE(OskRecCont, items, 2)}},
        {fourcc_of("OTFT"), {FE(OskRecOtft, items, 1)}},
        {fourcc_of("LVLI"), {FB(OskRecLvl, chance_none), FB(OskRecLvl, flags), FX(OskRecLvl, global), FE(OskRecLvl, entries, 3)}},
        {fourcc_of("LVLN"), {FB(OskRecLvl, chance_none), FB(OskRecLvl, flags), FX(OskRecLvl, global), FE(OskRecLvl, entries, 3)}},
        {fourcc_of("FACT"), {FS(OskRecFact, name), FX(OskRecFact, flags), FE(OskRecFact, relations, 3), FX(OskRecFact, jail_marker),
                             FX(OskRecFact, stolen_goods), FX(OskRecFact, vendor_list), FB(OskRecFact, crime_arrest),
                             FB(OskRecFact, crime_attack_on_sight), FH(OskRecFact, crime_murder), FH(OskRecFact, crime_assault),
                             FH(OskRecFact, crime_trespass), FH(OskRecFact, crime_pickpocket), FH(OskRecFact, crime_escape),
                             FH(OskRecFact, crime_werewolf), FF(OskRecFact, crime_steal_mult)}},
        {fourcc_of("CLAS"), {FS(OskRecClas, name), FC(OskRecClas, teaches), FB(OskRecClas, max_training), FA(OskRecClas, skill_weights, 'B', 18),
                             FB(OskRecClas, health_weight), FB(OskRecClas, magicka_weight), FB(OskRecClas, stamina_weight),
                             FB(OskRecClas, flags), FF(OskRecClas, bleedout), FU(OskRecClas, voice_points)}},
        // M1 magic tables (osk/records_magic.h)
        {fourcc_of("SPEL"), {FS(OskRecSpel, name), FU(OskRecSpel, base_cost), FX(OskRecSpel, flags), FB(OskRecSpel, type),
                             FB(OskRecSpel, cast_type), FB(OskRecSpel, delivery), FF(OskRecSpel, charge_time),
                             FF(OskRecSpel, cast_duration), FF(OskRecSpel, range), FX(OskRecSpel, half_cost_perk),
                             FX(OskRecSpel, equip_type), FX(OskRecSpel, menu_object), FS(OskRecSpel, desc), FE(OskRecSpel, effects, 4),
                             FE(OskRecSpel, keywords, 1), FX(OskRecSpel, cond_mask)}},
        {fourcc_of("MGEF"), {FS(OskRecMgef, name), FX(OskRecMgef, flags), FF(OskRecMgef, base_cost), FX(OskRecMgef, assoc_item),
                             FD(OskRecMgef, skill), FD(OskRecMgef, resist_av), FX(OskRecMgef, casting_light), FF(OskRecMgef, taper_weight),
                             FX(OskRecMgef, hit_shader), FX(OskRecMgef, enchant_shader), FU(OskRecMgef, min_skill), FU(OskRecMgef, area),
                             FF(OskRecMgef, cast_time), FF(OskRecMgef, taper_curve), FF(OskRecMgef, taper_duration),
                             FF(OskRecMgef, second_av_weight), FU(OskRecMgef, archetype), FD(OskRecMgef, actor_value),
                             FX(OskRecMgef, projectile), FX(OskRecMgef, explosion), FB(OskRecMgef, cast_type), FB(OskRecMgef, delivery),
                             FB(OskRecMgef, sound_level), FB(OskRecMgef, conditions), FD(OskRecMgef, second_av), FX(OskRecMgef, casting_art), FX(OskRecMgef, hit_art),
                             FX(OskRecMgef, impact_data), FF(OskRecMgef, skill_usage_mult), FX(OskRecMgef, dual_cast),
                             FX(OskRecMgef, enchant_art), FX(OskRecMgef, equip_ability), FX(OskRecMgef, perk),
                             FA(OskRecMgef, sounds, 'X', 6), FE(OskRecMgef, keywords, 1), FX(OskRecMgef, menu_object)}},
        {fourcc_of("ENCH"), {FS(OskRecEnch, name), FD(OskRecEnch, cost), FX(OskRecEnch, flags), FB(OskRecEnch, cast_type),
                             FB(OskRecEnch, delivery), FB(OskRecEnch, type), FD(OskRecEnch, charge), FF(OskRecEnch, charge_time),
                             FX(OskRecEnch, base_enchantment), FX(OskRecEnch, worn_restrictions), FE(OskRecEnch, effects, 4), FX(OskRecEnch, cond_mask)}},
        {fourcc_of("SHOU"), {FS(OskRecShou, name), FX(OskRecShou, menu_object), FS(OskRecShou, desc), FA(OskRecShou, words, 'X', 3),
                             FA(OskRecShou, spells, 'X', 3), FA(OskRecShou, recovery, 'F', 3)}},
        {fourcc_of("WOOP"), {FS(OskRecWoop, name), FS(OskRecWoop, translation)}},
        {fourcc_of("PROJ"), {FS(OskRecProj, name), FS(OskRecProj, model), FH(OskRecProj, flags), FH(OskRecProj, type),
                             FF(OskRecProj, gravity), FF(OskRecProj, speed), FF(OskRecProj, range), FX(OskRecProj, light),
                             FX(OskRecProj, muzzle_light), FX(OskRecProj, explosion), FX(OskRecProj, sound), FF(OskRecProj, fade_duration),
                             FF(OskRecProj, impact_force), FF(OskRecProj, cone_spread), FF(OskRecProj, collision_radius),
                             FF(OskRecProj, lifetime), FF(OskRecProj, relaunch_interval), FF(OskRecProj, proximity)}},
        {fourcc_of("LIGH"), {FS(OskRecLigh, name), FS(OskRecLigh, model), FD(OskRecLigh, time), FU(OskRecLigh, radius),
                             FA(OskRecLigh, color, 'B', 4), FX(OskRecLigh, flags), FF(OskRecLigh, falloff), FF(OskRecLigh, fov),
                             FF(OskRecLigh, flicker_period), FF(OskRecLigh, flicker_intensity), FF(OskRecLigh, flicker_movement),
                             FF(OskRecLigh, fade), FX(OskRecLigh, sound)}},
        {fourcc_of("ARTO"), {FS(OskRecArto, model), FU(OskRecArto, art_type)}},
        {fourcc_of("IPDS"), {FS(OskRecIpds, model), FU(OskRecIpds, materials), FS(OskRecIpds, mark), FA(OskRecIpds, mark_w, 'f', 2), FA(OskRecIpds, mark_h, 'f', 2),
                             FA(OskRecIpds, mark_color, 'B', 3), FB(OskRecIpds, mark_flags)}},
        {fourcc_of("EXPL"), {FS(OskRecExpl, name), FS(OskRecExpl, model), FX(OskRecExpl, enchantment), FX(OskRecExpl, light),
                             FX(OskRecExpl, sound1), FX(OskRecExpl, sound2), FX(OskRecExpl, spawn_projectile), FF(OskRecExpl, force),
                             FF(OskRecExpl, damage), FF(OskRecExpl, radius), FF(OskRecExpl, is_radius), FF(OskRecExpl, vertical), FX(OskRecExpl, flags), FX(OskRecExpl, imod)}},
        // Q1 quest tables (osk/records_quest.h)
        {fourcc_of("QUST"), {FS(OskRecQust, name), FS(OskRecQust, edid), FH(OskRecQust, flags), FB(OskRecQust, priority), FB(OskRecQust, type),
                             FX(OskRecQust, event), FE(OskRecQust, stages, 4), FE(OskRecQust, logs, 4), FE(OskRecQust, objectives, 8),
                             FE(OskRecQust, targets, 2), FE(OskRecQust, aliases, 16), FE(OskRecQust, globals, 1)}},
        {fourcc_of("GLOB"), {FF(OskRecGlob, value), FB(OskRecGlob, type), FB(OskRecGlob, flags)}},
        {fourcc_of("REFL"), {FX(OskRecRefLoc, base), FX(OskRecRefLoc, cell), FX(OskRecRefLoc, world), FA(OskRecRefLoc, pos, 'F', 3),
                             FA(OskRecRefLoc, rot, 'F', 3), FF(OskRecRefLoc, scale), FX(OskRecRefLoc, flags), FX(OskRecRefLoc, enable_parent),
                             FX(OskRecRefLoc, enable_flags), FX(OskRecRefLoc, location), FE(OskRecRefLoc, linked, 2)}},
        {fourcc_of("LCTN"), {FS(OskRecLctn, name), FX(OskRecLctn, parent), FX(OskRecLctn, marker), FE(OskRecLctn, keywords, 1),
                             FE(OskRecLctn, refs, 2), FE(OskRecLctn, uniques, 2)}},
        // v1.6 / v1.7 parity tables (osk/records_ext.h, osk/records_parity.h, osk/records_dobj.h)
        {fourcc_of("PRKE"), {FE(OskRecPerkEntries, entries, 8), FE(OskRecPerkEntries, conds, 9), FE(OskRecPerkEntries, perk_conds, 8),
                             FX(OskRecPerkEntries, next_perk), FX(OskRecPerkEntries, data)}},
        {fourcc_of("EFCD"), {FE(OskRecEfcd, conds, 9)}},
        {fourcc_of("RELA"), {FX(OskRecRela, parent), FX(OskRecRela, child), FH(OskRecRela, rank), FB(OskRecRela, flags), FX(OskRecRela, association)}},
        {fourcc_of("RELX"), {FE(OskRecRelx, entries, 4)}},
        {fourcc_of("ASTP"), {FS(OskRecAstp, male_parent), FS(OskRecAstp, female_parent), FS(OskRecAstp, male_child),
                             FS(OskRecAstp, female_child), FX(OskRecAstp, flags)}},
        {fourcc_of("LCRT"), {FS(OskRecLcrt, edid), FA(OskRecLcrt, color, 'B', 4)}},
        {fourcc_of("AACT"), {FS(OskRecAact, edid), FA(OskRecAact, color, 'B', 4)}},
        {fourcc_of("BPTD"), {FS(OskRecBptd, model), FK(OskRecBptd, model_key), FE(OskRecBptd, parts, sizeof(OskRecBodyPart) / 4)}},
        {fourcc_of("DUAL"), {FX(OskRecDual, projectile), FX(OskRecDual, explosion), FX(OskRecDual, effect_shader),
                             FX(OskRecDual, hit_effect_art), FX(OskRecDual, impact_set), FX(OskRecDual, inherit_scale)}},
        {fourcc_of("EFSH"), {FA(OskRecEfsh, texture, 'S', OSK_EFSH_TEX_COUNT), FU(OskRecEfsh, data_size), FX(OskRecEfsh, d.flags),
                             FA(OskRecEfsh, d.fill_color, 'B', 4), FA(OskRecEfsh, d.edge_color, 'B', 4),
                             FA(OskRecEfsh, d.fill_alpha_fade_in, 'F', 8), FF(OskRecEfsh, d.lifetime), FF(OskRecEfsh, d.lifetime_var),
                             FA(OskRecEfsh, d.scale_key1, 'F', 4), FA(OskRecEfsh, d.particle_color, 'B', 12),
                             FA(OskRecEfsh, d.particle_alpha, 'F', 6), FX(OskRecEfsh, d.addon_models), FX(OskRecEfsh, d.ambient_sound),
                             FU(OskRecEfsh, d.tex_count_u), FU(OskRecEfsh, d.tex_count_v)}},
        {fourcc_of("RFCT"), {FX(OskRecRfct, art), FX(OskRecRfct, shader), FX(OskRecRfct, flags)}},
        {fourcc_of("ANIO"), {FS(OskRecAnio, model), FK(OskRecAnio, model_key), FS(OskRecAnio, unload_event)}},
        {fourcc_of("CAMS"), {FS(OskRecCams, model), FX(OskRecCams, image_space), FU(OskRecCams, action), FU(OskRecCams, location),
                             FU(OskRecCams, target), FX(OskRecCams, flags), FA(OskRecCams, player_time_mult, 'F', 7)}},
        {fourcc_of("CPTH"), {FX(OskRecCpth, parent), FX(OskRecCpth, previous), FU(OskRecCpth, zoom), FE(OskRecCpth, shots, 1),
                             FE(OskRecCpth, conds, 8)}},
        {fourcc_of("FSTP"), {FX(OskRecFstp, impact_set), FS(OskRecFstp, tag)}},
        {fourcc_of("FSTS"), {FE(OskRecFsts, set[0], 1), FE(OskRecFsts, set[1], 1), FE(OskRecFsts, set[2], 1), FE(OskRecFsts, set[3], 1),
                             FE(OskRecFsts, set[4], 1)}},
        {fourcc_of("EYES"), {FS(OskRecEyes, name), FS(OskRecEyes, texture), FX(OskRecEyes, flags)}},
        {fourcc_of("FACX"), {FX(OskRecFacx, flags), FX(OskRecFacx, merchant_chest), FX(OskRecFacx, merchant_base), FX(OskRecFacx, vendor_list),
                             FH(OskRecFacx, start_hour), FH(OskRecFacx, end_hour), FH(OskRecFacx, radius), FB(OskRecFacx, buys_stolen),
                             FB(OskRecFacx, not_sell_buy), FU(OskRecFacx, loc_type), FX(OskRecFacx, loc_form), FU(OskRecFacx, loc_radius),
                             FX(OskRecFacx, jail_marker), FX(OskRecFacx, wait_marker), FX(OskRecFacx, stolen_chest), FX(OskRecFacx, player_chest),
                             FX(OskRecFacx, crime_group), FX(OskRecFacx, jail_outfit), FB(OskRecFacx, arrest), FB(OskRecFacx, attack_on_sight),
                             FH(OskRecFacx, murder), FH(OskRecFacx, assault), FH(OskRecFacx, trespass), FH(OskRecFacx, pickpocket),
                             FF(OskRecFacx, steal_mult), FH(OskRecFacx, escape), FH(OskRecFacx, werewolf), FE(OskRecFacx, ranks, 4),
                             FE(OskRecFacx, conds, 8)}},
        {fourcc_of("DISE"), {FS(OskRecDise, name), FS(OskRecDise, desc), FU(OskRecDise, base_cost), FX(OskRecDise, flags),
                             FB(OskRecDise, cast_type), FB(OskRecDise, delivery), FF(OskRecDise, charge_time),
                             FE(OskRecDise, effects, sizeof(OskRecDiseEffect) / 4), FE(OskRecDise, conds, 8)}},
        {fourcc_of("DOBJ"), {FX(OskRecDobj, form), FA(OskRecDobj, tag, 'B', 4)}},
    };
    return m;
}

static const char *pool_str(const std::vector<u8> *pool, u32 off) {
    if (!pool || !off) return "";
    const OskRecTableHeader *h = (const OskRecTableHeader *)pool->data();
    if (off >= h->count) return "<bad string offset>";
    return (const char *)pool->data() + h->rows_offset + off;
}

struct Dumper {
    Pak &pak;
    const std::vector<u8> *strp, *edst, *strl, *edid;
    explicit Dumper(Pak &p) : pak(p) {
        strp = pak.table(fourcc_of("STRP"));
        edst = pak.table(fourcc_of("EDST"));
        strl = pak.table(fourcc_of("STRL"));
        edid = pak.table(fourcc_of("EDID"));
    }
    std::string edid_of(u32 fid) {
        if (!edid) return {};
        const u32 *o = (const u32 *)osk_rec_find(edid->data(), fid);
        return o ? pool_str(edst, *o) : "";
    }
    std::string form_label(u32 fid) {
        if (!fid) return "0";
        char b[16];
        std::snprintf(b, sizeof b, "0x%08X", fid);
        std::string e = edid_of(fid);
        return e.empty() ? b : std::string(b) + " (" + e + ")";
    }
    void row(u32 type, const std::vector<u8> &tab, const u8 *r, bool brief) {
        auto it = fields().find(type);
        if (it == fields().end()) { std::printf("  (no field table for this type)\n"); return; }
        const u8 *lists = tab.data() + ((const OskRecTableHeader *)tab.data())->lists_offset;
        for (const Field &f : it->second) {
            const u8 *p = r + f.off;
            u32 v32;
            std::memcpy(&v32, p, 4);
            if (brief && f.kind != 's') continue;
            std::printf("  %-20s ", f.name);
            switch (f.kind) {
            case 'x': std::printf("%s", form_label(v32).c_str()); break;
            case 'd': std::printf("%d", (s32)v32); break;
            case 'u': std::printf("%u", v32); break;
            case 'f': { f32 x; std::memcpy(&x, p, 4); std::printf("%g", x); break; }
            case 's': std::printf("\"%s\"", pool_str(strp, v32)); break;
            case 'L': { std::string t = pool_str(strl, v32); if (t.size() > 160) t = t.substr(0, 160) + "..."; std::printf("\"%s\"", t.c_str()); break; }
            case 'b': std::printf("%u", p[0]); break;
            case 'c': std::printf("%d", (s8)p[0]); break;
            case 'h': { u16 x; std::memcpy(&x, p, 2); std::printf("%u", x); break; }
            case 'H': { s16 x; std::memcpy(&x, p, 2); std::printf("%d", x); break; }
            case 'k': { u64 x; std::memcpy(&x, p, 8); std::printf("0x%016llx", (unsigned long long)x); break; }
            case 'K': for (u32 i = 0; i < f.n; i++) { u64 x; std::memcpy(&x, p + i * 8, 8); std::printf("0x%016llx ", (unsigned long long)x); } break;
            case 'B': for (u32 i = 0; i < f.n; i++) std::printf("%u ", p[i]); break;
            case 'F': for (u32 i = 0; i < f.n; i++) { f32 x; std::memcpy(&x, p + i * 4, 4); std::printf("%g ", x); } break;
            case 'S': for (u32 i = 0; i < f.n; i++) { u32 o; std::memcpy(&o, p + i * 4, 4); std::printf("\"%s\" ", pool_str(strp, o)); } break;
            case 'X': for (u32 i = 0; i < f.n; i++) { u32 o; std::memcpy(&o, p + i * 4, 4); std::printf("%s ", form_label(o).c_str()); } break;
            case 'E': {
                OskRecList l;
                std::memcpy(&l, p, sizeof l);
                std::printf("[%u]", l.count);
                const u32 *e = (const u32 *)lists + (size_t)l.first * f.n;
                for (u32 i = 0; i < l.count && i < 24; i++) {
                    std::printf(i ? ", " : " ");
                    for (u32 k = 0; k < f.n; k++) {
                        u32 x = e[i * f.n + k];
                        bool is_form = (f.n == 1) || (f.n == 2 && k == 0) || (f.n == 3 && (std::strcmp(f.name, "entries") == 0 ? k == 1 : k == 0)) ||
                                       (f.n == 4 && k == 0);
                        if (f.n == 4 && k == 1) { f32 fx; std::memcpy(&fx, &x, 4); std::printf(" mag %g", fx); continue; }
                        std::printf(k ? " %s" : "%s", is_form ? form_label(x).c_str() : std::to_string((s32)x).c_str());
                    }
                }
                if (l.count > 24) std::printf(", ...");
                break;
            }
            }
            std::printf("\n");
        }
    }
    bool form(u32 fid) {
        const std::vector<u8> *fd = pak.table(fourcc_of("FDIR"));
        const u32 *t = fd ? (const u32 *)osk_rec_find(fd->data(), fid) : nullptr;
        if (!t) { std::printf("form 0x%08X not in records.osk\n", fid); return false; }
        const std::vector<u8> *tab = pak.table(*t);
        if (!tab) return false;
        std::printf("%s 0x%08X %s\n", esm::tag_str(*t).c_str(), fid, edid_of(fid).c_str());
        if (*t == fourcc_of("GMST")) {
            // GMST tables are keyed by name hash
            return gmst(edid_of(fid));
        }
        const u8 *r = (const u8 *)osk_rec_find(tab->data(), fid);
        if (!r) return false;
        row(*t, *tab, r, false);
        return true;
    }
    bool gmst(const std::string &name) {
        const std::vector<u8> *tab = pak.table(fourcc_of("GMST"));
        const OskRecGmst *g = tab ? (const OskRecGmst *)osk_rec_find(tab->data(), osk_rec_edid_hash(name.c_str())) : nullptr;
        if (!g) { std::printf("GMST %s not found\n", name.c_str()); return false; }
        std::printf("GMST %s (0x%08X) = ", pool_str(strp, g->name), g->form_id);
        if (g->type == 'f') std::printf("%g\n", g->v.f);
        else if (g->type == 's') std::printf("\"%s\"\n", pool_str(strp, g->v.s));
        else std::printf("%d (%c)\n", g->v.i, g->type);
        return true;
    }
};

static int dump_main(int argc, char **argv) {
    std::string pak_path = kDefaultOut, form, edid_name, table, gm, key;
    int limit = 20;
    bool stats = false;
    for (int i = 2; i < argc; i++) {
        std::string a = argv[i];
        auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : ""; };
        if (a == "--pak") pak_path = next();
        else if (a == "--form") form = next();
        else if (a == "--edid") edid_name = next();
        else if (a == "--table") table = next();
        else if (a == "--limit") limit = std::atoi(next().c_str());
        else if (a == "--gmst") gm = next();
        else if (a == "--key") key = next();
        else if (a == "--stats") stats = true;
        else { std::fprintf(stderr, "unknown dump arg %s\n", a.c_str()); return 2; }
    }
    Pak pak;
    if (!pak.open(pak_path)) { std::fprintf(stderr, "cannot open %s\n", pak_path.c_str()); return 1; }
    Dumper d(pak);
    if (stats) {
        for (const auto &e : pak.toc) {
            const std::vector<u8> *b = pak.get(e.key);
            const OskRecTableHeader *h = (const OskRecTableHeader *)b->data();
            std::printf("%s rows %u row_size %u lists %u bytes %u\n", esm::tag_str(h->rec_type).c_str(), h->count, h->row_size,
                        h->lists_count, e.size);
        }
    }
    if (!form.empty()) d.form((u32)std::strtoul(form.c_str(), nullptr, 16));
    if (!edid_name.empty()) {
        const std::vector<u8> *hx = pak.table(fourcc_of("EDHX"));
        const u32 *fid = hx ? (const u32 *)osk_rec_find(hx->data(), osk_rec_edid_hash(edid_name.c_str())) : nullptr;
        if (!fid) { std::printf("editor id %s not found\n", edid_name.c_str()); return 1; }
        d.form(*fid);
    }
    if (!gm.empty()) d.gmst(gm);
    if (!table.empty()) {
        u32 t = fourcc_of(table);
        const std::vector<u8> *tab = pak.table(t);
        if (!tab) { std::printf("table %s not found\n", table.c_str()); return 1; }
        const OskRecTableHeader *h = (const OskRecTableHeader *)tab->data();
        const u32 *keys = (const u32 *)(tab->data() + h->keys_offset);
        std::printf("%s: %u rows\n", table.c_str(), h->count);
        if (!key.empty()) { // one full row (tables keyed by something else than their own form: FACX, DISE, PRKE, RELX, DOBJ)
            const u32 k = (u32)std::strtoul(key.c_str(), nullptr, 0);
            const u8 *r = (const u8 *)osk_rec_find(tab->data(), k);
            if (!r) { std::printf("key 0x%08X not in %s\n", k, table.c_str()); return 1; }
            std::printf("0x%08X %s\n", k, h->key_kind == OSK_REC_KEY_FORM_ID ? d.edid_of(k).c_str() : "");
            d.row(t, *tab, r, false);
            return 0;
        }
        for (u32 i = 0; i < h->count && (int)i < limit; i++) {
            std::printf("0x%08X %s\n", keys[i], h->key_kind == OSK_REC_KEY_FORM_ID ? d.edid_of(keys[i]).c_str() : "");
            d.row(t, *tab, tab->data() + h->rows_offset + (size_t)i * h->row_size, true);
        }
    }
    return 0;
}

// ------------------------------------------------------------------------------------------------
int main(int argc, char **argv) {
    if (argc >= 2 && std::strcmp(argv[1], "dump") == 0) return dump_main(argc, argv);
    std::string data_dir, out = kDefaultOut, lang = "English", plugins_arg = "Skyrim.esm,Update.esm";
    rec::Options opt;
    bool keep_existing = true, allow_drop = false;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : ""; };
        if (a == "--data") data_dir = next();
        else if (a == "--out") out = next();
        else if (a == "--lang") lang = next();
        else if (a == "--plugins") plugins_arg = next();
        else if (a == "--no-book-text") opt.book_text = false;
        else if (a == "--no-keep-existing") keep_existing = false;
        else if (a == "--allow-drop") allow_drop = true;
        else if (a == "--pc-level") opt.pc_level = (u32)std::max(1L, std::strtol(next().c_str(), nullptr, 10));
        else {
            std::fprintf(stderr,
                         "usage: osk-records --data <Skyrim Data> [--out records.osk] [--lang English] [--plugins a.esm,b.esm] [--no-book-text]\n"
                         "                   [--no-keep-existing] [--allow-drop] [--pc-level N]\n"
                         "       osk-records dump [--pak records.osk] --form 0x.. | --edid Name | --table WEAP [--limit N | --key 0x..] | --gmst Name | --stats\n");
            return 2;
        }
    }
    if (data_dir.empty()) { std::fprintf(stderr, "--data required\n"); return 2; }
    auto t0 = std::chrono::steady_clock::now();
    auto secs = [&]() { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); };
    esm::LoadOrder lo;
    esm::StringTables st;
    std::string err;
    size_t p = 0;
    plugins_arg = osk::esm::resolve_plugins_or_die(data_dir, plugins_arg);  // auto / @plugins.txt / masters first
    while (p <= plugins_arg.size()) {
        size_t c = plugins_arg.find(',', p);
        if (c == std::string::npos) c = plugins_arg.size();
        std::string name = plugins_arg.substr(p, c - p);
        p = c + 1;
        if (name.empty()) continue;
        if (!lo.add_file(data_dir + "/" + name, &err)) { std::fprintf(stderr, "error: %s\n", err.c_str()); return 1; }
        st.load_for_plugin(data_dir, name, lang);
    }
    lo.set_strings(&st);
    if (!lo.build(&err)) { std::fprintf(stderr, "error: %s\n", err.c_str()); return 1; }
    for (const std::string &n : oska::all_archives(data_dir)) world::bsa_list_files(data_dir + "/" + n, opt.archive_files, &err);
    oska::BsaSet bsas;  // the behaviour graphs and AnimObjects
    if (!bsas.open_data_dir(data_dir, {"Animations", "Meshes"}, &err)) std::fprintf(stderr, "warning: %s (no AnimObjects)\n", err.c_str());
    else opt.read_file = [&](const std::string &p, std::vector<u8> &b) { return bsas.extract(p, b); };
    rec::Result res;
    if (!rec::convert_records(lo, &st, opt, res, &err)) { std::fprintf(stderr, "error: %s\n", err.c_str()); return 1; }
    // Atomic write (other agents/tools read records.osk concurrently): temp file + rename. Entries of the existing
    // records.osk that this converter does not produce (tables added by other converters) are carried over unless
    // --no-keep-existing is given.
    {   // T-P2 guard: never silently drop what the existing output holds (data hazard 11:44, HANDOFF.md)
        std::set<u64> produced;
        for (const auto &pl : res.payloads) produced.insert(pl.key);
        std::string out_dir = ".";
        if (size_t sl = out.find_last_of('/'); sl != std::string::npos) out_dir = out.substr(0, sl);
        // records.osk (existing entries kept unless --no-keep-existing) and actor_records.osk (always rewritten)
        const std::string paks[2] = {out, out_dir + "/actor_records.osk"};
        const std::function<bool(u64)> keeps[2] = {
            [&](u64 k) { return keep_existing || produced.count(k) != 0; },
            [&](u64 k) { return res.actors.payload_keys.count(k) != 0; }};
        bool refuse = false;
        for (int i = 0; i < 2; i++) {
            std::string gerr;
            auto dropped = rec::entries_dropped(paks[i], keeps[i], &gerr);
            if (!gerr.empty()) std::fprintf(stderr, "warning: %s (drop check skipped)\n", gerr.c_str());
            if (dropped.empty()) continue;
            std::fprintf(stderr, "%s: this run would drop %zu entries of the existing %s: %s\n",
                         allow_drop ? "warning" : "error", dropped.size(), paks[i].c_str(), rec::describe_dropped(dropped).c_str());
            refuse |= !allow_drop;
        }
        if (refuse) {
            std::fprintf(stderr, "refusing to write (pass --allow-drop to drop them, or rebase onto the converter that "
                                 "produces them); %s and actor_records.osk are unchanged\n", out.c_str());
            return 3;
        }
    }
    std::string tmp = out + ".tmp." + std::to_string((long)getpid());
    PakWriter w;
    if (!w.open(tmp, 0xB3000002u)) { std::fprintf(stderr, "cannot write %s\n", tmp.c_str()); return 1; }
    size_t bytes = 0;
    for (const auto &pl : res.payloads) {
        if (!w.add(pl.key, pl.type, pl.bytes.data(), pl.bytes.size(), pl.name)) std::fprintf(stderr, "warning: duplicate %s\n", pl.name.c_str());
        bytes += pl.bytes.size();
    }
    int kept = 0;
    if (keep_existing) {
        Pak old;
        if (old.open(out)) {
            for (const auto &e : old.toc) {
                if (w.contains(e.key)) continue;
                const std::vector<u8> *b = old.get(e.key);
                if (b && w.add(e.key, e.type, b->data(), b->size(), "", e.flags, e.raw_size)) kept++;
            }
        }
    }
    if (!w.finish()) { std::fprintf(stderr, "pak write failed\n"); std::remove(tmp.c_str()); return 1; }
    if (std::rename(tmp.c_str(), out.c_str()) != 0) { std::fprintf(stderr, "rename %s failed\n", tmp.c_str()); return 1; }
    if (kept) std::printf("kept %d entries of the previous %s that this converter does not produce\n", kept, out.c_str());
    std::string out_dir = ".";
    if (size_t s = out.find_last_of('/'); s != std::string::npos) out_dir = out.substr(0, s);
    char tail[160];
    std::snprintf(tail, sizeof tail, "\ntiming: %.2fs total; %zu payloads, %zu bytes\n", secs(), res.payloads.size(), bytes);
    res.report += tail;
    write_text(out_dir + "/records_report.txt", res.report);
    {   // F3: actor tables also as a standalone pak (actor_records.osk, written atomically) so the runtime keeps working
        // whichever records.osk build is current; then the mesh list (input of osk-skin --list) + placements CSV
        std::string ap = out_dir + "/actor_records.osk", tmp = ap + ".tmp";
        PakWriter aw;
        bool ok = aw.open(tmp, 0xF3000001u);
        for (const auto &pl : res.payloads)
            if (ok && res.actors.payload_keys.count(pl.key)) ok = aw.add(pl.key, pl.type, pl.bytes.data(), pl.bytes.size(), pl.name);
        if (ok && aw.finish() && std::rename(tmp.c_str(), ap.c_str()) == 0) std::printf("wrote %s\n", ap.c_str());
        else std::fprintf(stderr, "warning: cannot write %s\n", ap.c_str());
        std::string list;
        for (const auto &m : res.actors.meshes_needed) list += m + "\n";
        write_text(out_dir + "/actors_meshes_needed.txt", list);
        list.clear();
        for (const auto &m : res.actors.wardrobe) list += m + "\n";
        write_text(out_dir + "/wardrobe_needed.txt", list);
        std::string vlist;
        for (const auto &v : res.actors.variants) vlist += v.second;
        write_text(out_dir + "/actors_variants.txt", vlist);
        std::string sklist;
        for (const auto &t : res.actors.skin_textures) sklist += t + "\n";
        write_text(out_dir + "/actors_skin_textures.txt", sklist);
        write_text(out_dir + "/actors_placements.csv", res.actors.placements_csv);
        std::string slist;  // F4: static attachment meshes (weapons) -> osk-mesh --list
        for (const auto &m : res.actors.static_meshes_needed) slist += m + "\n";
        write_text(out_dir + "/actors_static_needed.txt", slist);
    }
    {   // what destroyed things turn into (DSTD .. DMDL): the meshes and collision stages convert these models too, so the
        // broken web, the oil pool, the barricade's last stage are in meshes.osk / collision.osk (with their textures)
        std::set<std::string> have(opt.archive_files.begin(), opt.archive_files.end()), models;
        u32 missing = 0;
        for (const rec::DestModel &m : rec::destruction_models(lo))
            if (have.empty() || have.count(m.model)) models.insert(m.model);
            else missing++;
        std::string list;
        for (const auto &m : models) list += m + "\n";
        write_text(out_dir + "/dmdl_meshes_needed.txt", list);
        std::printf("wrote %s/dmdl_meshes_needed.txt: %zu destruction stage models (%u not in the archives)\n", out_dir.c_str(),
                    models.size(), missing);
    }
    std::printf("wrote %s: %zu tables, %zu bytes; unresolved refs %d, string failures %d in %.2fs (report %s/records_report.txt)\n",
                out.c_str(), res.payloads.size(), bytes, res.unresolved_refs, res.string_failures, secs(), out_dir.c_str());
    return 0;
}
