// What the Special Edition's plugins hold beyond the 2011 game's: rooms and doors waiting for Creation Club, light shafts,
// and some 9,700 more plants, all under numbers the 2011 plugins don't use. The game on the Vita is the 2011 one,
// whichever edition it is converted from, so the reader passes over them. What stays is the part of Survival Mode that
// Update.esm has (Survival_ArmorCold .. its regions, and Survival_ModeEnabledShared): without its plugin nothing uses it.
#include "esm_reader.h"

#include <algorithm>
#include <cstring>

namespace osk {
namespace esm {
namespace {

struct Run { u32 first, count; };  // form ids (without the plugin's byte) that only the Special Edition has
const Run kSkyrim[] = {
    {0xf92, 1},
};
const Run kUpdate[] = {
    {0x9df, 9465}, {0x2eea, 608}, {0x314b, 318},
};
const Run kDawnguard[] = {
    {0x14cf8, 2}, {0x14cff, 1}, {0x14d01, 2}, {0x14d08, 1}, {0x14d0e, 1}, {0x14d10, 3}, {0x14d1a, 9}, {0x14d24, 5},
    {0x14d2a, 31}, {0x14d4b, 1}, {0x14d50, 1}, {0x14d55, 2}, {0x14d5e, 1}, {0x14d60, 3}, {0x14d64, 3}, {0x14d69, 2},
    {0x14d70, 1}, {0x14d79, 1}, {0x14d7b, 4}, {0x14d81, 1}, {0x14d83, 9}, {0x14d8d, 2}, {0x14d91, 3}, {0x14d98, 1},
    {0x14d9b, 4}, {0x14da1, 1}, {0x14da4, 3}, {0x14dab, 2}, {0x14dae, 1}, {0x14db7, 1}, {0x14dbb, 3}, {0x14dbf, 1},
    {0x14dc3, 1}, {0x14dc7, 1}, {0x14dc9, 4}, {0x14dce, 6}, {0x14dd5, 3}, {0x14dda, 4}, {0x14de8, 4}, {0x14ded, 4},
    {0x14df6, 8}, {0x14e04, 1}, {0x14e08, 2}, {0x14e0c, 2}, {0x14e0f, 9}, {0x14e19, 1}, {0x14e1c, 4}, {0x14e36, 1},
    {0x14e38, 2}, {0x14e6e, 1}, {0x14e73, 4}, {0x14e81, 1}, {0x14e8c, 1}, {0x14e8f, 5}, {0x14e95, 1}, {0x14ec6, 1},
    {0x14ed7, 3}, {0x14edc, 1}, {0x14edf, 1}, {0x14ee1, 1}, {0x14f1d, 1}, {0x14f54, 1}, {0x14f59, 1}, {0x14f5c, 1},
    {0x14f5f, 1}, {0x14fb2, 1}, {0x14ff2, 6}, {0x15002, 1}, {0x15021, 1}, {0x1502a, 2}, {0x1502f, 4}, {0x15036, 1},
    {0x1503d, 1}, {0x15050, 1}, {0x15056, 1}, {0x15061, 1}, {0x15065, 1}, {0x1506d, 1}, {0x15083, 7}, {0x150e3, 17},
    {0x150f7, 2}, {0x150fa, 13}, {0x15108, 1}, {0x1510a, 3}, {0x15154, 376}, {0x152e0, 3}, {0x152e8, 2}, {0x152eb, 1},
    {0x152ed, 20}, {0x15306, 9}, {0x1532f, 1}, {0x15331, 1}, {0x15342, 1}, {0x1534f, 2}, {0x15355, 1}, {0x15364, 1},
    {0x15378, 2}, {0x15381, 3}, {0x15393, 1}, {0x153a4, 1}, {0x153a6, 2}, {0x153b6, 2}, {0x153b9, 1}, {0x153bc, 12},
    {0x15400, 1}, {0x15406, 1}, {0x15419, 1}, {0x15429, 1}, {0x1542b, 3}, {0x15432, 2}, {0x15458, 1}, {0x1545a, 2},
    {0x15479, 3}, {0x15483, 6}, {0x154a4, 7}, {0x154b0, 2}, {0x154b3, 1}, {0x154b7, 2}, {0x154ba, 4}, {0x154ca, 1},
    {0x154cc, 1}, {0x154d0, 3}, {0x1553e, 4}, {0x15545, 1}, {0x1554b, 2}, {0x1554e, 4}, {0x15553, 2},
};
const Run kHearthFires[] = {
    {0x840, 2}, {0x848, 1}, {0x84a, 26}, {0x867, 1}, {0x86d, 3}, {0x878, 1}, {0x88f, 1}, {0x894, 1}, {0x8c1, 1},
    {0x8d4, 2}, {0x8e2, 2}, {0x8e5, 1}, {0x8ed, 2}, {0x8f0, 2}, {0x8f9, 1}, {0x91c, 5}, {0x96d, 2}, {0x99a, 1},
    {0x9a5, 5}, {0x9ad, 1}, {0x9b9, 1}, {0x9ee, 2}, {0x9f4, 1}, {0x9f9, 1}, {0xa07, 1}, {0xa0a, 1}, {0xa15, 2},
    {0xa1a, 1}, {0xb4b, 2}, {0xb4e, 1}, {0xb50, 1}, {0xb52, 2}, {0xb56, 1}, {0xb5f, 31}, {0xbc1, 1}, {0xbc4, 1},
    {0xbcb, 1}, {0xbd8, 2}, {0xc1d, 1}, {0xc42, 2}, {0xc56, 591},
};
const Run kDragonborn[] = {
    {0x1e2cd, 146},
};

struct Edition { const char *plugin; const Run *runs; size_t count; };
#define RUNS(a) a, sizeof a / sizeof *a
const Edition kPlugins[] = {{"skyrim.esm", RUNS(kSkyrim)}, {"update.esm", RUNS(kUpdate)}, {"dawnguard.esm", RUNS(kDawnguard)},
                            {"hearthfires.esm", RUNS(kHearthFires)}, {"dragonborn.esm", RUNS(kDragonborn)}};
#undef RUNS

// What the 2011 records of this edition name themselves: words and tastes for horses' manes and wolves' steps, the pictures
// of rock faces, ways to walk that replace old ones.
bool named_by_2011(u32 type) {
    static const u32 kTypes[] = {tag("KYWD"), tag("NAVM"), tag("FSTP"), tag("IPDS"), tag("IPCT"), tag("ARMA"),
                                 tag("IMGS"), tag("TXST"), tag("LVLI")};
    return std::find(std::begin(kTypes), std::end(kTypes), type) != std::end(kTypes);
}

const Edition *edition_of(const std::string &plugin) {
    for (const Edition &e : kPlugins)
        if (plugin.size() == std::strlen(e.plugin) &&
            std::equal(plugin.begin(), plugin.end(), e.plugin, [](char a, char b) { return (a >= 'A' && a <= 'Z' ? a + 32 : a) == b; }))
            return &e;
    return nullptr;
}

const struct { u32 se, le; } kOld[] = {
    {0x01232, 0x0e717c}, {0x01233, 0x0e717c}, {0x01235, 0x0e717c},  // rivers: the same colours, one record for all directions
    {0x01234, 0x000018},                                          // the common water
    {0x02ca0, 0x000891}, {0x02ca1, 0x06a1b0},                     // snow on the ground: a darker picture for the new shader
};

// Ground that grows something only in this edition: the Soul Cairn's dirt and rock.
const u32 kBare[] = {0x004bce, 0x004bd0, 0x00cde8};

#include "esm_se_weather.inc.h"

// Where a word of kWeather goes: the subrecord (the nth of its kind), the byte in it, and what the number is.
void put_2011(std::vector<Subrecord> &subs, u32 plugin, u32 place, u32 value) {
    enum Kind { COLOUR, WHOLE, PART, BYTE, FORM };
    static const struct { u32 first, type, nth, at; Kind kind; } kPlaces[] = {
        {0, tag("NAM0"), 0, 0, COLOUR},    {68, tag("DALC"), 0, 0, COLOUR},   {75, tag("DALC"), 1, 0, COLOUR},
        {82, tag("DALC"), 2, 0, COLOUR},   {89, tag("DALC"), 3, 0, COLOUR},   {96, tag("FNAM"), 0, 0, WHOLE},  // distances
        {100, tag("FNAM"), 0, 16, PART},   {104, tag("DATA"), 0, 0, BYTE},    {124, tag("IMSP"), 0, 0, FORM},
        {128, tag("HNAM"), 0, 0, PART},    {137, tag("CNAM"), 0, 0, PART},    {140, tag("TNAM"), 0, 0, PART},
        {144, tag("PNAM"), 0, 28 * 16, COLOUR},  // one layer of clouds
    };
    const auto *to = std::end(kPlaces) - 1;
    while (to->first > place) to--;
    const u32 at = to->at + (place - to->first) * (to->kind == BYTE ? 1 : 4);
    u32 nth = to->nth;
    for (Subrecord &s : subs) {
        if (s.type != to->type || nth--) continue;
        u8 *p = const_cast<u8 *>(s.data) + at;
        const f32 f = to->kind == WHOLE ? (f32)value : (f32)(value / 10000.0);
        if (to->kind == BYTE) {
            if (at < s.size) *p = (u8)value;
        } else if (at + 4 <= s.size) {
            if (to->kind == COLOUR) p[0] = (u8)(value >> 16), p[1] = (u8)(value >> 8), p[2] = (u8)value;
            else if (to->kind == FORM) p[0] = (u8)value, p[1] = (u8)(value >> 8), p[2] = (u8)(value >> 16), p[3] = plugin ? p[3] : 0;
            else std::memcpy(p, &f, 4);
        }
        return;
    }
}

}  // namespace

bool special_edition_changed(u32 type) {
    return type == tag("GRAS") || type == tag("LTEX") || type == tag("WTHR") || type == tag("IMGS");
}

void special_edition_values(const std::string &plugin, u32 id, u32 type, std::vector<Subrecord> &subs) {
    const Edition *e = edition_of(plugin);
    if (!e) return;
    const u32 index = (u32)(e - kPlugins);
    if (type == tag("GRAS")) {
        // Grass stands two to seven times as dense as in 2011, for faster computers. One factor makes it as much in all.
        for (Subrecord &s : subs)
            if (s.type == tag("DATA") && s.size && s.data[0]) *const_cast<u8 *>(s.data) = (u8)std::max(1, (s.data[0] * 45 + 50) / 100);
    } else if (type == tag("LTEX")) {
        if (index == 2 && std::find(std::begin(kBare), std::end(kBare), id) != std::end(kBare))
            subs.erase(std::remove_if(subs.begin(), subs.end(), [](const Subrecord &s) { return s.type == tag("GNAM"); }), subs.end());
    } else {
        const u32 *w = std::find(std::begin(kWeather), std::end(kWeather), 0xF0000000u | index << 24 | id);
        if (w != std::end(kWeather))
            for (w++; w != std::end(kWeather) && *w < 0xF0000000u; w++) put_2011(subs, index, *w >> 24, *w & 0xFFFFFFu);
    }
}

bool special_edition_plugin(const std::string &plugin, u16 form_version) { return form_version >= 44 && edition_of(plugin); }

bool special_edition_id(const std::string &plugin, u32 id) {
    const Edition *e = edition_of(plugin);
    if (!e) return false;
    const Run *r = std::upper_bound(e->runs, e->runs + e->count, id, [](u32 v, const Run &x) { return v < x.first; });
    return r != e->runs && id - r[-1].first < r[-1].count;
}

bool special_edition_extra(const std::string &plugin, u32 id, u32 type) {
    if (!special_edition_id(plugin, id)) return false;
    if ((id == 0x327e && type == tag("CONT")) || (id == 0x327f && type == tag("REFR"))) return false;  // the hunting pedlars' chest
    return !named_by_2011(type) || (type == tag("TXST") && special_edition_old(1u << 24 | id) >> 24 != 1);
}

u32 special_edition_old(u32 form_id) {
    if (form_id >> 24 != 1) return form_id;  // Update.esm's
    for (const auto &o : kOld)
        if (o.se == (form_id & 0xFFFFFFu)) return o.le;
    return form_id;
}

}  // namespace esm
}  // namespace osk
