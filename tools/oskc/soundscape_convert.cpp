// Soundscape table builder, see soundscape_convert.h. Owner: H2.
#include "soundscape_convert.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <map>
#include <tuple>
#include <set>
#include <unordered_map>

#include <osk/audio.h>

using namespace osk::esm;

namespace ossc {

namespace {

std::string lower(std::string s) {
    for (auto &c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}

template <size_t N> void copy_name(char (&dst)[N], const std::string &s) {
    std::memset(dst, 0, N);
    std::memcpy(dst, s.data(), std::min(s.size(), N - 1));
}

std::vector<const Subrecord *> all_of(const RecordData &d, u32 type) {
    std::vector<const Subrecord *> v;
    for (const auto &s : d.subs())
        if (s.type == type) v.push_back(&s);
    return v;
}

u32 rd32(const u8 *p) {
    u32 v;
    std::memcpy(&v, p, 4);
    return v;
}
f32 rdf(const u8 *p) {
    f32 v;
    std::memcpy(&v, p, 4);
    return v;
}

// "Data\\Music\\Explore\\MUS_Explore_Day_01.wav" -> "music/explore/mus_explore_day_01.xwm"
std::string music_path(const std::string &anam) {
    std::string s;
    for (char c : anam) s += c == '\\' ? '/' : (char)std::tolower((unsigned char)c);
    while (!s.empty() && s[0] == '/') s.erase(0, 1);
    if (s.rfind("data/", 0) == 0) s.erase(0, 5);
    if (s.size() > 4 && s.compare(s.size() - 4, 4, ".wav") == 0) s.replace(s.size() - 4, 4, ".xwm");
    return s;
}

u8 music_kind(const std::string &edid_in, u32 flags) {
    std::string e = lower(edid_in);
    if (e == "_none") return OSK_SSC_MUS_SILENT;
    if (e.find("combat") != std::string::npos) return OSK_SSC_MUS_COMBAT;
    if (e.find("tavern") != std::string::npos) return OSK_SSC_MUS_TAVERN;
    if (e.find("town") != std::string::npos) return OSK_SSC_MUS_TOWN;
    if (e.find("dungeon") != std::string::npos || e.find("castle") != std::string::npos)
        return OSK_SSC_MUS_DUNGEON;
    if (e.find("explore") != std::string::npos) return OSK_SSC_MUS_EXPLORE;
    if (flags & OSK_SSC_MUSF_PLAYS_ONE) return OSK_SSC_MUS_SPECIAL;
    return OSK_SSC_MUS_OTHER;
}

struct Crc {
    u32 crc;
    const char *name;
};
// SkyrimHavokMaterial CRCs (NifSkope nif.xml enum) -> MATT editor ids. The CRCs present in the converted
// collision.osk (collision_report.txt) are all covered.
const Crc kCrcs[] = {
    {131151687u, "MaterialBrokenStone"},   {365420259u, "MaterialWoodLight"},      {398949039u, "MaterialSnow"},
    {428587608u, "MaterialGravel"},        {438912228u, "MaterialChainMetal"},     {493553910u, "MaterialBottle"},
    {500811281u, "MaterialWoodMedium"},          {591247106u, "MaterialSkin"},           {732141076u, "MaterialBarrel"},
    {781661019u, "MaterialCeramicMedium"}, {790784366u, "MaterialBasket"},         {873356572u, "MaterialIce"},
    {899511101u, "MaterialStairsStone"},   {1024582599u, "MaterialWater"},         {1264672850u, "MaterialBook"},
    {1286705471u, "MaterialCarpet"},       {1288358971u, "MaterialSolidMetal"},    {1440721808u, "MaterialSkinMetalLarge"},
    {1461712277u, "MaterialStairsWood"},   {1486385281u, "MaterialMud"},           {1550912982u, "MaterialBoulderSmall"},
    {1560365355u, "MaterialStairsSnow"},   {1570821952u, "MaterialHeavyStone"},    {1591009235u, "MaterialTrap"},
    {1803571212u, "MaterialWoodAsStairs"}, {1848600814u, "MaterialGrass"},         {1885326971u, "MaterialBoulderLarge"},
    {1886078335u, "MaterialStoneAsStairs"}, {2168343821u, "MaterialSand"},         {2229413539u, "MaterialHeavyMetal"},
    {2892392795u, "MaterialStairsBrokenStone"}, {2974920155u, "MaterialOrganic"},  {3070783559u, "MaterialWoodHeavy"},
    {3106094762u, "MaterialDirt"},         {3739830338u, "MaterialGlass"},         {3741512247u, "MaterialStone"},
    {3839073443u, "MaterialCloth"},        {4283869410u, "MaterialBoulderMedium"},
};

}  // namespace

const char *havok_material_name(u32 crc) {
    for (const Crc &c : kCrcs)
        if (c.crc == crc) return c.name;
    return nullptr;
}

std::vector<std::pair<u32, std::string>> havok_materials() {
    std::vector<std::pair<u32, std::string>> v;
    for (const Crc &c : kCrcs) v.push_back({c.crc, c.name});
    return v;
}

u64 hour_mask_from_ctda(const std::vector<const Subrecord *> &ctda, bool *unknown) {
    if (unknown) *unknown = false;
    if (ctda.empty()) return OSK_SSC_ALL_HOURS;
    u64 mask = 0;
    for (int h = 0; h < 48; h++) {
        const f32 t = (f32)h * 0.5f + 0.25f;
        bool result = true, group = false, open = false;
        for (const Subrecord *s : ctda) {
            if (s->size < 24) continue;
            const u8 op = s->data[0];
            const u16 fn = (u16)(s->data[8] | (s->data[9] << 8));
            bool v = true;
            if (fn == 18 && !(op & 0x04)) { // GetCurrentTime, literal comparison value
                const f32 cv = rdf(s->data + 4);
                switch (op >> 5) {
                case 0: v = t == cv; break;
                case 1: v = t != cv; break;
                case 2: v = t > cv; break;
                case 3: v = t >= cv; break;
                case 4: v = t < cv; break;
                case 5: v = t <= cv; break;
                default: v = true; break;
                }
            } else if (unknown) {
                *unknown = true;
            }
            group = group || v;
            open = true;
            if (!(op & 0x01)) { // not OR: close the group
                result = result && group;
                group = false;
                open = false;
            }
        }
        if (open) result = result && group;
        if (result) mask |= 1ull << h;
    }
    return mask;
}

std::vector<u8> build(const LoadOrder &lo, const Options &opt, Report *rep) {
    Report local;
    Report &R = rep ? *rep : local;
    char line[512];
    auto log = [&](const char *fmt, auto... a) {
        std::snprintf(line, sizeof line, fmt, a...);
        R.text += line;
    };

    std::map<u32, const Record *> musc, must, regn, wthr, sndr_soun;
    std::map<u32, const Record *> revb_rec, aspc_rec, watr_rec, snct_rec, sopm_rec;
    std::unordered_map<u32, const Record *> cells;      // CELL form id -> record
    std::unordered_map<u32, bool> loc_town;             // LCTN form id -> LocTypeTown/LocTypeCity keyword
    std::unordered_map<u32, std::pair<u32, u32>> loc_music; // LCTN form id -> own music type (NAM1), parent location
    std::map<u32, u32> world_music;                     // WRLD form id -> music type (ZNAM), 0 = none
    std::vector<const Record *> refrs;
    std::unordered_map<u32, u32> base_sound;            // base form id -> sound form id
    std::unordered_map<u32, u16> base_kind;
    for (const Record &r : lo.records()) {
        if (lo.winner(r.form_id) != &r || r.deleted()) continue;
        const u32 t = r.type;
        if (t == tag("MUSC")) musc[r.form_id] = &r;
        else if (t == tag("MUST")) must[r.form_id] = &r;
        else if (t == tag("REGN")) regn[r.form_id] = &r;
        else if (t == tag("WTHR")) wthr[r.form_id] = &r;
        else if (t == tag("SNDR")) sndr_soun[r.form_id] = &r;
        else if (t == tag("REVB")) revb_rec[r.form_id] = &r;
        else if (t == tag("ASPC")) aspc_rec[r.form_id] = &r;
        else if (t == tag("WATR")) watr_rec[r.form_id] = &r;
        else if (t == tag("SNCT")) snct_rec[r.form_id] = &r;
        else if (t == tag("SOPM")) sopm_rec[r.form_id] = &r;
        else if (t == tag("CELL")) cells[r.form_id] = &r;
        else if (t == tag("LCTN")) {
            RecordData d;
            bool town = false;
            if (lo.read(r, d)) {
                u32 mus = 0, up = 0;
                if (d.get(tag("NAM1"), mus) && mus) mus = lo.resolve(r.plugin, mus);
                if (d.get(tag("PNAM"), up) && up) up = lo.resolve(r.plugin, up);
                loc_music[r.form_id] = {mus, up};
                if (const Subrecord *k = d.find(tag("KWDA")))
                    for (u32 o = 0; o + 4 <= k->size; o += 4) {
                        const Record *kw = lo.winner(lo.resolve(r.plugin, rd32(k->data + o)));
                        RecordData kd;
                        if (!kw || !lo.read(*kw, kd)) continue;
                        std::string e = lower(kd.zstring(tag("EDID")));
                        town = town || e == "loctypetown" || e == "loctypecity";
                    }
            }
            loc_town[r.form_id] = town;
        }
        else if (t == tag("WRLD")) {
            RecordData d;
            u32 z = 0;
            if (lo.read(r, d) && d.get(tag("ZNAM"), z) && z) z = lo.resolve(r.plugin, z);
            world_music[r.form_id] = z;
        }
        else if (t == tag("REFR")) refrs.push_back(&r);
        else if (t == tag("SOUN")) { base_sound[r.form_id] = r.form_id; base_kind[r.form_id] = OSK_SSC_EMIT_SOUN; }
        else if (t == tag("ACTI") || t == tag("MSTT") || t == tag("LIGH")) {
            RecordData d;
            u32 s = 0;
            if (!lo.read(r, d) || !d.get(tag("SNAM"), s) || !s) continue;
            // ACTI SNAM = looping sound (VNAM = activation sound); MSTT SNAM = looping sound; LIGH SNAM = sound.
            base_sound[r.form_id] = lo.resolve(r.plugin, s);
            base_kind[r.form_id] = t == tag("ACTI") ? OSK_SSC_EMIT_ACTI : t == tag("MSTT") ? OSK_SSC_EMIT_MSTT
                                                                                           : OSK_SSC_EMIT_LIGH;
        }
    }

    std::vector<u32> refs; // shared REFS section

    // ---------------- music tracks ----------------
    std::vector<OskSscTrack> tracks;
    std::vector<OskSscTrackLoop> track_loops;
    std::vector<OskSscMusicCues> cues;
    std::vector<f32> cue_times;
    std::unordered_map<u32, u32> track_index;
    for (auto &kv : must) track_index[kv.first] = (u32)tracks.size(), tracks.push_back(OskSscTrack{});
    std::vector<std::vector<u32>> palette_children(tracks.size());
    {
        u32 i = 0;
        for (auto &kv : must) {
            const Record &r = *kv.second;
            OskSscTrack &t = tracks[i];
            RecordData d;
            t.form_id = r.form_id;
            t.hour_mask = OSK_SSC_ALL_HOURS;
            if (lo.read(r, d)) {
                copy_name(t.name, d.zstring(tag("EDID")));
                u32 cnam = 0;
                d.get(tag("CNAM"), cnam);
                t.type = cnam == 0x23F678C3u ? OSK_SSC_TRK_PALETTE : cnam == 0xA1A9C4D5u ? OSK_SSC_TRK_SILENT
                                                                                          : OSK_SSC_TRK_SINGLE;
                d.get(tag("FLTV"), t.duration);
                d.get(tag("DNAM"), t.fade_out);
                if (const Subrecord *ln = d.find(tag("LNAM")); ln && ln->size >= 12) {
                    OskSscTrackLoop lp{};
                    lp.track_index = i;
                    lp.loop_begin_sec = rdf(ln->data);
                    lp.loop_end_sec = rdf(ln->data + 4);
                    lp.loop_count = rd32(ln->data + 8);
                    if (lp.loop_end_sec > lp.loop_begin_sec) track_loops.push_back(lp);
                }
                std::string anam = d.zstring(tag("ANAM"));
                if (t.type == OSK_SSC_TRK_SINGLE) {
                    std::string p = music_path(anam);
                    t.key = p.empty() ? 0 : osk_path_key(p.c_str());
                    if (!t.key || (opt.music_exists && !opt.music_exists(t.key))) {
                        t.flags |= OSK_SSC_TRK_MISSING;
                        R.tracks_missing++;
                        log("  track %08X %s missing: %s\n", (unsigned)t.form_id, t.name, p.c_str());
                    }
                }
                if (const Subrecord *fn = d.find(tag("FNAM")); fn && fn->size >= 4) {
                    OskSscMusicCues c{};
                    c.track_index = i;
                    c.first_cue = (u32)cue_times.size();
                    for (u32 o = 0; o + 4 <= fn->size; o += 4) cue_times.push_back(rdf(fn->data + o));
                    c.cue_count = (u32)cue_times.size() - c.first_cue;
                    std::sort(cue_times.begin() + c.first_cue, cue_times.end());
                    const std::string fin = music_path(d.zstring(tag("BNAM")));
                    c.finale_key = fin.empty() ? 0 : osk_path_key(fin.c_str());
                    if (c.finale_key && opt.music_exists && !opt.music_exists(c.finale_key)) {
                        log("  track %08X %s: finale missing: %s\n", (unsigned)t.form_id, t.name, fin.c_str());
                        c.finale_key = 0;
                    }
                    cues.push_back(c);
                }
                // "The player's combat target has the keyword ActorTypeDragon" chooses between combat tracks.
                std::vector<const Subrecord *> ctda;
                for (const Subrecord *s : all_of(d, tag("CTDA"))) {
                    const Record *kw = s->size >= 24 && (u16)(s->data[8] | (s->data[9] << 8)) == 707
                                           ? lo.winner(lo.resolve(r.plugin, rd32(s->data + 12))) : nullptr;
                    RecordData kd;
                    if (kw && !(s->data[0] >> 5) && lo.read(*kw, kd) && lower(kd.zstring(tag("EDID"))) == "actortypedragon")
                        t.flags |= rdf(s->data + 4) != 0.f ? OSK_SSC_TRK_DRAGON : OSK_SSC_TRK_NO_DRAGON;
                    else ctda.push_back(s);
                }
                bool unknown = false;
                t.hour_mask = hour_mask_from_ctda(ctda, &unknown);
                if (unknown) t.flags |= OSK_SSC_TRK_UNKNOWN_COND, R.tracks_unknown_cond++;
                if (const Subrecord *s = d.find(tag("SNAM")))
                    for (u32 o = 0; o + 4 <= s->size; o += 4) {
                        auto it = track_index.find(lo.resolve(r.plugin, rd32(s->data + o)));
                        if (!rd32(s->data + o)) palette_children[i].push_back(OSK_SSC_NONE); // next layer
                        else if (it != track_index.end()) palette_children[i].push_back(it->second);
                    }
            }
            i++;
        }
    }
    for (size_t i = 0; i < tracks.size(); i++) {
        tracks[i].first_child = (u32)refs.size();
        tracks[i].child_count = (u32)palette_children[i].size();
        refs.insert(refs.end(), palette_children[i].begin(), palette_children[i].end());
    }

    // ---------------- music types ----------------
    std::vector<OskSscMusicType> types;
    std::unordered_map<u32, u32> type_index;
    for (auto &kv : musc) {
        const Record &r = *kv.second;
        RecordData d;
        if (!lo.read(r, d)) continue;
        OskSscMusicType m{};
        m.form_id = r.form_id;
        std::string edid = d.zstring(tag("EDID"));
        copy_name(m.name, edid);
        d.get(tag("FNAM"), m.flags);
        if (const Subrecord *s = d.find(tag("PNAM")); s && s->size >= 4) {
            m.priority = (u16)(s->data[0] | (s->data[1] << 8));
            m.ducking_cdb = (u16)(s->data[2] | (s->data[3] << 8));
        }
        d.get(tag("WNAM"), m.fade);
        m.first_track = (u32)refs.size();
        if (const Subrecord *s = d.find(tag("TNAM")))
            for (u32 o = 0; o + 4 <= s->size; o += 4) {
                auto it = track_index.find(lo.resolve(r.plugin, rd32(s->data + o)));
                if (it != track_index.end()) refs.push_back(it->second);
            }
        m.track_count = (u32)refs.size() - m.first_track;
        m.kind = music_kind(edid, m.flags);
        type_index[m.form_id] = (u32)types.size();
        types.push_back(m);
    }
    auto type_of = [&](u32 form) { auto it = type_index.find(form); return it == type_index.end() ? OSK_SSC_NONE : it->second; };

    // ---------------- SNDR hour masks (region sounds) ----------------
    auto sound_mask = [&](u32 id, bool *unknown) -> u64 {
        *unknown = false;
        const Record *r = lo.winner(id);
        if (!r) return OSK_SSC_ALL_HOURS;
        RecordData d;
        if (!lo.read(*r, d)) return OSK_SSC_ALL_HOURS;
        if (r->type == tag("SOUN")) {
            u32 s = 0;
            if (!d.get(tag("SDSC"), s)) return OSK_SSC_ALL_HOURS;
            const Record *sr = lo.winner(lo.resolve(r->plugin, s));
            if (!sr || !lo.read(*sr, d)) return OSK_SSC_ALL_HOURS;
        }
        return hour_mask_from_ctda(all_of(d, tag("CTDA")), unknown);
    };

    // ---------------- regions ----------------
    std::vector<OskSscRegion> regions;
    std::vector<OskSscRegionSound> rsounds;
    std::unordered_map<u32, u32> region_index;
    std::set<u32> asked;  // regions a condition asks for (IsPlayerInRegion: how cold it is there in Survival Mode): kept without sounds too
    for (const Record &r : lo.records()) {
        if (lo.winner(r.form_id) != &r || r.deleted()) continue;
        if (r.type != tag("SPEL") && r.type != tag("MGEF") && r.type != tag("QUST") && r.type != tag("PERK") && r.type != tag("PACK") && r.type != tag("INFO")) continue;
        RecordData d;
        if (!lo.read(r, d)) continue;
        for (const Subrecord &c : d.subs())
            if (c.type == tag("CTDA") && c.size >= 16 && (rd32(c.data + 8) & 0xFFFFu) == 117) asked.insert(lo.resolve(r.plugin, rd32(c.data + 12)));
    }
    for (auto &kv : regn) {
        const Record &r = *kv.second;
        RecordData d;
        if (!lo.read(r, d)) continue;
        OskSscRegion g{};
        g.form_id = r.form_id;
        g.music_type = OSK_SSC_NONE;
        u32 w = 0;
        if (d.get(tag("WNAM"), w)) g.world = lo.resolve(r.plugin, w);
        g.first_sound = (u32)rsounds.size();
        bool in_sound = false, any = false;
        for (const Subrecord &s : d.subs()) {
            if (s.type == tag("RDAT") && s.size >= 6) {
                in_sound = rd32(s.data) == 7;
                if (in_sound) g.priority = s.data[5], any = true;
            } else if (in_sound && s.type == tag("RDMO") && s.size >= 4) {
                g.music_type = type_of(lo.resolve(r.plugin, rd32(s.data)));
            } else if (in_sound && s.type == tag("RDSA")) {
                for (u32 o = 0; o + 12 <= s.size; o += 12) {
                    OskSscRegionSound rs{};
                    rs.sound = lo.resolve(r.plugin, rd32(s.data + o));
                    rs.flags = rd32(s.data + o + 4) & 0xFFFFu;
                    rs.chance = rdf(s.data + o + 8);
                    bool unknown = false;
                    rs.hour_mask = sound_mask(rs.sound, &unknown);
                    if (unknown) rs.flags |= OSK_SSC_RS_UNKNOWN_COND;
                    rsounds.push_back(rs);
                }
            }
        }
        if (!any && !asked.count(g.form_id)) continue;
        g.sound_count = (u32)rsounds.size() - g.first_sound;
        region_index[g.form_id] = (u32)regions.size();
        regions.push_back(g);
    }

    // ---------------- weather sounds ----------------
    std::vector<OskSscWeatherSound> wsounds;
    for (auto &kv : wthr) {
        RecordData d;
        if (!lo.read(*kv.second, d)) continue;
        for (const Subrecord *s : all_of(d, tag("SNAM")))
            if (s->size >= 8)
                wsounds.push_back({kv.first, lo.resolve(kv.second->plugin, rd32(s->data)), rd32(s->data + 4)});
    }

    // ---------------- cells + emitters ----------------
    struct CellBuild {
        OskSscCell c{};
        std::vector<u32> regions;
        std::vector<OskSscEmitter> emitters;
        bool acoustics = false; // XCAS or XCWT: found through the cell's form id
    };
    std::map<std::tuple<u32, s32, s32, u32>, CellBuild> cb; // (world, gy, gx, form id for interiors)
    std::unordered_map<u32, std::tuple<u32, s32, s32, u32>> cell_key;
    for (auto &kv : cells) {
        const Record &r = *kv.second;
        RecordData d;
        if (!lo.read(r, d)) continue;
        u8 flags = 0;
        if (const Subrecord *s = d.find(tag("DATA")); s && s->size >= 1) flags = s->data[0];
        const bool interior = (flags & 1) != 0;
        CellBuild c;
        c.c.form_id = r.form_id;
        c.c.music_type = OSK_SSC_NONE;
        if (interior) {
            if (!opt.interiors) continue;
        } else {
            const Subrecord *x = d.find(tag("XCLC"));
            if (!x || x->size < 8 || !r.parent_world) continue;
            c.c.world = r.parent_world;
            c.c.grid_x = (s16)(s32)rd32(x->data);
            c.c.grid_y = (s16)(s32)rd32(x->data + 4);
        }
        u32 mo = 0;
        if (d.get(tag("XCMO"), mo)) c.c.music_type = type_of(lo.resolve(r.plugin, mo));
        u32 loc = 0;
        if (d.get(tag("XLCN"), loc)) {
            c.c.location = lo.resolve(r.plugin, loc);
            auto lt = loc_town.find(c.c.location);
            if (lt != loc_town.end() && lt->second) c.c.flags |= OSK_SSC_CELL_TOWN;
        }
        // The original asks the cell, then its location and that one's parents; only then region and world (outdoors).
        if (c.c.music_type == OSK_SSC_NONE)
            for (u32 l = c.c.location, depth = 0; l && depth < 16; depth++) {
                auto lm = loc_music.find(l);
                if (lm == loc_music.end()) break;
                if (lm->second.first) {
                    c.c.music_type = type_of(lm->second.first);
                    if (c.c.music_type != OSK_SSC_NONE) c.c.flags |= OSK_SSC_CELL_MUSIC_INFERRED, R.cells_music_location++;
                    break;
                }
                l = lm->second.second;
            }
        if (const Subrecord *s = d.find(tag("XCLR")))
            for (u32 o = 0; o + 4 <= s->size; o += 4) {
                u32 g = lo.resolve(r.plugin, rd32(s->data + o));
                auto it = region_index.find(g);
                if (it != region_index.end()) c.regions.push_back(it->second);
            }
        c.acoustics = d.find(tag("XCAS")) || d.find(tag("XCWT"));
        auto key = std::make_tuple(c.c.world, (s32)c.c.grid_y, (s32)c.c.grid_x, interior ? r.form_id : 0u);
        // The world's persistent cell claims 0,0 as well: the real cell there wins.
        if (cb.count(key) && (r.flags & 0x400u)) continue;
        cell_key[r.form_id] = key;
        cb[key] = std::move(c);
    }
    for (const Record *rp : refrs) {
        const Record &r = *rp;
        if (!r.parent_cell) continue;
        RecordData d;
        if (!lo.read(r, d)) continue;
        u32 base = 0;
        if (!d.get(tag("NAME"), base)) continue;
        base = lo.resolve(r.plugin, base);
        auto bs = base_sound.find(base);
        if (bs == base_sound.end()) continue;
        const Subrecord *pos = d.find(tag("DATA"));
        if (!pos || pos->size < 12) continue;
        OskSscEmitter e{};
        for (int k = 0; k < 3; k++) e.pos[k] = rdf(pos->data + 4 * k);
        e.sound = bs->second;
        e.ref_form_id = r.form_id;
        e.base_type = base_kind[base];
        e.flags = (r.flags & REC_INITIALLY_DISABLED) ? 1 : 0;
        // Exterior refs (persistent ones live in the world's persistent cell) go to the cell of their position.
        auto ck = cell_key.find(r.parent_cell);
        std::tuple<u32, s32, s32, u32> key;
        if (r.parent_world) {
            s32 gx = (s32)std::floor(e.pos[0] / 4096.f), gy = (s32)std::floor(e.pos[1] / 4096.f);
            key = std::make_tuple(r.parent_world, gy, gx, 0u);
            if (!cb.count(key)) continue;
        } else {
            if (ck == cell_key.end()) continue;
            key = ck->second;
        }
        cb[key].emitters.push_back(e);
        R.emitters_by_type[e.base_type]++;
    }

    // Outdoors, where neither cell, location nor region says anything, the world does (WRLD ZNAM). A reader without OSX2
    // knows one world only (world_music_type): that is the one with the most cells that would be kept just for this
    // (Sovngarde), the others have it written into their cells. "_NONE" (Tamriel) stays silence.
    std::vector<std::pair<CellBuild *, u32>> by_world;
    std::map<u32, u32> bare;
    for (auto &kv : cb) {
        CellBuild &c = kv.second;
        if (!c.c.world || c.c.music_type != OSK_SSC_NONE) continue;
        bool region = false;
        for (u32 g : c.regions) region = region || regions[g].music_type != OSK_SSC_NONE;
        auto w = world_music.find(c.c.world);
        const u32 m = region || w == world_music.end() || !w->second ? OSK_SSC_NONE : type_of(w->second);
        if (m == OSK_SSC_NONE || types[m].kind == OSK_SSC_MUS_SILENT) continue;
        by_world.push_back({&c, m});
        bare[c.c.world] += c.regions.empty() && !c.c.location && !c.acoustics;
    }
    u32 one_world = 0;
    for (auto &kv : bare)
        if (!one_world || kv.second > bare[one_world]) one_world = kv.first;
    for (auto &w : by_world) {
        if (w.first->c.world == one_world) continue;
        w.first->c.music_type = w.second;
        w.first->c.flags |= OSK_SSC_CELL_MUSIC_INFERRED;
        R.cells_music_world++;
    }

    std::map<std::vector<u32>, u32> region_sets;
    std::vector<OskSscCell> out_cells;
    std::vector<OskSscEmitter> emitters;
    for (auto &kv : cb) {
        CellBuild &c = kv.second;
        // interiors only matter when they carry something
        if (!c.c.world && c.c.music_type == OSK_SSC_NONE && c.emitters.empty() && c.regions.empty()) continue;
        if (c.c.world && c.c.music_type == OSK_SSC_NONE && c.emitters.empty() && c.regions.empty() && !c.c.location &&
            !c.acoustics) continue;
        auto rs = region_sets.find(c.regions); // thousands of cells share a few hundred lists
        if (rs == region_sets.end()) {
            rs = region_sets.emplace(c.regions, (u32)refs.size()).first;
            refs.insert(refs.end(), c.regions.begin(), c.regions.end());
        }
        c.c.first_region = rs->second;
        c.c.region_count = (u32)c.regions.size();
        c.c.first_emitter = (u32)emitters.size();
        c.c.emitter_count = (u32)c.emitters.size();
        emitters.insert(emitters.end(), c.emitters.begin(), c.emitters.end());
        if (c.c.music_type != OSK_SSC_NONE) R.cells_with_music++;
        out_cells.push_back(c.c);
    }

    // ---------------- footsteps ----------------
    std::vector<OskSscFootstep> steps;
    {
        // MATT editor id -> form id and parent
        std::unordered_map<std::string, u32> matt_by_name;
        std::unordered_map<u32, u32> matt_parent;
        for (const Record &r : lo.records()) {
            if (r.type != tag("MATT") || lo.winner(r.form_id) != &r) continue;
            RecordData d;
            if (!lo.read(r, d)) continue;
            matt_by_name[lower(d.zstring(tag("EDID")))] = r.form_id;
            u32 p = 0;
            if (d.get(tag("PNAM"), p)) matt_parent[r.form_id] = lo.resolve(r.plugin, p);
        }
        // FSTP chosen per gait: tag containing "left" from the footstep set's walk / run / sneak groups.
        std::unordered_map<u32, u32> gait_ipds[3]; // unused key; one IPDS per gait
        u32 ipds[3] = {0, 0, 0};
        const Record *fs = lo.winner(opt.footstep_set);
        RecordData d;
        if (fs && lo.read(*fs, d)) {
            const Subrecord *xc = d.find(tag("XCNT"));
            const Subrecord *da = d.find(tag("DATA"));
            if (xc && da && xc->size >= 20) {
                u32 cnt[5], first = 0;
                for (int k = 0; k < 5; k++) cnt[k] = rd32(xc->data + 4 * k);
                const int group_of_gait[3] = {0, 1, 3}; // walk, run, sneak
                u32 starts[5];
                for (int k = 0; k < 5; k++) starts[k] = first, first += cnt[k];
                for (int g = 0; g < 3; g++) {
                    const int k = group_of_gait[g];
                    for (u32 i = 0; i < cnt[k] && (starts[k] + i + 1) * 4 <= da->size; i++) {
                        const Record *fstp = lo.winner(lo.resolve(fs->plugin, rd32(da->data + (starts[k] + i) * 4)));
                        RecordData pd;
                        if (!fstp || !lo.read(*fstp, pd)) continue;
                        std::string t = lower(pd.zstring(tag("ANAM")));
                        u32 ip = 0;
                        if (!pd.get(tag("DATA"), ip)) continue;
                        bool foot = t.find("left") != std::string::npos || t.find("right") != std::string::npos;
                        if (foot && t.find("jump") == std::string::npos && !ipds[g]) {
                            ipds[g] = lo.resolve(fstp->plugin, ip);
                            log("  footstep gait %d: FSTP %08X tag '%s' -> IPDS %08X\n", g, (unsigned)fstp->form_id,
                                t.c_str(), (unsigned)ipds[g]);
                        }
                    }
                }
            }
        }
        (void)gait_ipds;
        // IPDS: MATT -> IPCT -> SNAM (sound)
        std::unordered_map<u32, u32> mat_sound[3];
        for (int g = 0; g < 3; g++) {
            const Record *r = ipds[g] ? lo.winner(ipds[g]) : nullptr;
            RecordData pd;
            if (!r || !lo.read(*r, pd)) continue;
            for (const Subrecord *s : all_of(pd, tag("PNAM"))) {
                if (s->size < 8) continue;
                const Record *ipct = lo.winner(lo.resolve(r->plugin, rd32(s->data + 4)));
                RecordData id;
                u32 snd = 0;
                if (ipct && lo.read(*ipct, id) && id.get(tag("SNAM"), snd) && snd)
                    mat_sound[g][lo.resolve(r->plugin, rd32(s->data))] = lo.resolve(ipct->plugin, snd);
            }
        }
        auto lookup = [&](int g, u32 matt) -> u32 {
            for (int depth = 0; matt && depth < 8; depth++) {
                auto it = mat_sound[g].find(matt);
                if (it != mat_sound[g].end()) return it->second;
                auto p = matt_parent.find(matt);
                matt = p == matt_parent.end() ? 0 : p->second;
            }
            return 0;
        };
        const u32 dirt = matt_by_name.count("materialdirt") ? matt_by_name["materialdirt"] : 0;
        OskSscFootstep def{0, lookup(0, dirt), lookup(1, dirt), lookup(2, dirt)};
        steps.push_back(def);
        for (const Crc &c : kCrcs) {
            auto it = matt_by_name.find(lower(c.name));
            u32 m = it == matt_by_name.end() ? 0 : it->second;
            OskSscFootstep f{c.crc, lookup(0, m), lookup(1, m), lookup(2, m)};
            if (!f.walk) { f.walk = def.walk; f.run = def.run; f.sneak = def.sneak; R.footstep_materials_default++;
                log("  footstep material %u (%s): no MATT/IPDS entry, default\n", c.crc, c.name); }
            if (!f.run) f.run = f.walk;
            if (!f.sneak) f.sneak = f.walk;
            steps.push_back(f);
        }
        std::sort(steps.begin(), steps.end(), [](auto &a, auto &b) { return a.material_crc < b.material_crc; });
    }

    // ---------------- extended parity sections (REVB, ASPC, CELL acoustics, WATR, SNCT, SOPM, SNDR links) ----------------
    std::vector<OskSscReverb> reverbs;
    std::unordered_map<u32, u32> revb_index;
    for (auto &kv : revb_rec) {
        RecordData d;
        if (!lo.read(*kv.second, d)) continue;
        OskSscReverb rv{};
        rv.form_id = kv.first;
        copy_name(rv.name, d.zstring(tag("EDID")));
        if (const Subrecord *da = d.find(tag("DATA")); da && da->size >= 14) {
            rv.decay_ms = (u16)(da->data[0] | (da->data[1] << 8));
            rv.hf_ref_hz = (u16)(da->data[2] | (da->data[3] << 8));
            rv.room_filter_db = (s8)da->data[4];
            rv.room_hf_filter_db = (s8)da->data[5];
            rv.reflections_db = (s8)da->data[6];
            rv.reverb_amp_db = (s8)da->data[7];
            rv.decay_hf_ratio_pct = da->data[8];
            rv.reflect_delay_ms = da->data[9];
            rv.reverb_delay_ms = da->data[10];
            rv.diffusion_pct = da->data[11];
            rv.density_pct = da->data[12];
            rv.flags = da->data[13];
        }
        revb_index[rv.form_id] = (u32)reverbs.size();
        reverbs.push_back(rv);
    }

    std::vector<OskSscAcousticSpace> aspc_list;
    std::unordered_map<u32, u32> aspc_index;
    for (auto &kv : aspc_rec) {
        const Record &r = *kv.second;
        RecordData d;
        if (!lo.read(r, d)) continue;
        OskSscAcousticSpace sp{};
        sp.form_id = r.form_id;
        sp.reverb_index = OSK_SSC_NONE;
        u32 ref = 0;
        if (d.get(tag("SNAM"), ref) && ref) sp.ambient_sound = lo.resolve(r.plugin, ref);
        if (d.get(tag("RDAT"), ref) && ref) sp.region_override = lo.resolve(r.plugin, ref);
        if (d.get(tag("BNAM"), ref) && ref) {
            auto it = revb_index.find(lo.resolve(r.plugin, ref));
            if (it != revb_index.end()) sp.reverb_index = it->second;
        }
        aspc_index[sp.form_id] = (u32)aspc_list.size();
        aspc_list.push_back(sp);
    }

    std::vector<OskSscCellAcoustic> cell_acoustics;
    for (auto &kv : cells) {
        const Record &r = *kv.second;
        RecordData d;
        if (!lo.read(r, d)) continue;
        u8 cflags = 0;
        if (const Subrecord *s = d.find(tag("DATA")); s && s->size >= 1) cflags = s->data[0];
        const bool interior = (cflags & 1) != 0;
        if (interior && !opt.interiors) continue;
        if (!interior) {
            const Subrecord *x = d.find(tag("XCLC"));
            if (!x || x->size < 8 || !r.parent_world) continue;
        }
        u32 xcas = 0, xcwt = 0;
        d.get(tag("XCAS"), xcas);
        d.get(tag("XCWT"), xcwt);
        u32 aspc_idx = OSK_SSC_NONE;
        if (xcas) {
            auto it = aspc_index.find(lo.resolve(r.plugin, xcas));
            if (it != aspc_index.end()) aspc_idx = it->second;
        }
        u32 water_id = xcwt ? lo.resolve(r.plugin, xcwt) : 0u;
        if (aspc_idx == OSK_SSC_NONE && !water_id) continue;
        OskSscCellAcoustic ca{};
        ca.cell_form_id = r.form_id;
        ca.acoustic_space_index = aspc_idx;
        ca.water_form_id = water_id;
        ca.flags = interior ? 1u : 0u;
        cell_acoustics.push_back(ca);
    }
    std::sort(cell_acoustics.begin(), cell_acoustics.end(),
              [](const OskSscCellAcoustic &a, const OskSscCellAcoustic &b) { return a.cell_form_id < b.cell_form_id; });

    std::vector<OskSscWaterSound> water_sounds;
    for (auto &kv : watr_rec) {
        const Record &r = *kv.second;
        RecordData d;
        u32 snam = 0;
        if (!lo.read(r, d) || !d.get(tag("SNAM"), snam) || !snam) continue;
        water_sounds.push_back({r.form_id, lo.resolve(r.plugin, snam)});
    }

    auto snct_cat_of = [](std::string name) -> u8 {
        name = lower(name);
        if (name.rfind("audiocategory", 0) == 0) name.erase(0, 13);
        if (name.rfind("amb", 0) == 0) return OSK_SCAT_AMBIENT;
        if (name.rfind("mus", 0) == 0) return OSK_SCAT_MUSIC;
        if (name.rfind("ui", 0) == 0 || name.rfind("pausedduringmenu_ui", 0) == 0) return OSK_SCAT_UI;
        if (name.rfind("voc", 0) == 0 || name.rfind("voice", 0) == 0 || name.rfind("dialogue", 0) == 0)
            return OSK_SCAT_VOICE;
        return OSK_SCAT_SFX;
    };
    std::vector<OskSscSoundCategory> snct_list;
    std::unordered_map<u32, u32> snct_index;
    for (auto &kv : snct_rec) {
        const Record &r = *kv.second;
        RecordData d;
        if (!lo.read(r, d)) continue;
        OskSscSoundCategory c{};
        c.form_id = r.form_id;
        std::string edid = d.zstring(tag("EDID"));
        copy_name(c.name, edid);
        u32 pnam = 0;
        if (d.get(tag("PNAM"), pnam) && pnam) c.parent_form_id = lo.resolve(r.plugin, pnam);
        d.get(tag("FNAM"), c.flags);
        c.static_vol_u16 = 65535u;
        c.default_menu_u16 = 65535u;
        if (const Subrecord *s = d.find(tag("VNAM")); s && s->size >= 2)
            c.static_vol_u16 = (u16)(s->data[0] | (s->data[1] << 8));
        if (const Subrecord *s = d.find(tag("UNAM")); s && s->size >= 2)
            c.default_menu_u16 = (u16)(s->data[0] | (s->data[1] << 8));
        c.category = snct_cat_of(edid);
        snct_index[c.form_id] = (u32)snct_list.size();
        snct_list.push_back(c);
    }

    std::vector<OskSscSoundOutput> sopm_list;
    std::unordered_map<u32, u32> sopm_index;
    for (auto &kv : sopm_rec) {
        const Record &r = *kv.second;
        RecordData d;
        if (!lo.read(r, d)) continue;
        OskSscSoundOutput o{};
        o.form_id = r.form_id;
        if (const Subrecord *s = d.find(tag("NAM1")); s && s->size >= 1) {
            o.nam1_flags = s->data[0];
            if (s->size >= 4) o.reverb_send_pct = s->data[3] > 100 ? 100 : s->data[3];
        }
        d.get(tag("MNAM"), o.mnam_type);
        if (const Subrecord *s = d.find(tag("ONAM")); s && s->size >= 24) {
            std::memcpy(o.onam_weights, s->data, 24);
            o.has_onam = 1;
        }
        sopm_index[o.form_id] = (u32)sopm_list.size();
        sopm_list.push_back(o);
    }

    std::vector<OskSscSndrLink> sndr_links;
    for (auto &kv : sndr_soun) {
        const Record &r = *kv.second;
        RecordData d;
        if (!lo.read(r, d)) continue;
        OskSscSndrLink lk{};
        lk.sndr_form_id = r.form_id;
        lk.snct_index = OSK_SSC_NONE;
        lk.sopm_index = OSK_SSC_NONE;
        u32 ref = 0;
        if (d.get(tag("GNAM"), ref) && ref) {
            auto it = snct_index.find(lo.resolve(r.plugin, ref));
            if (it != snct_index.end()) lk.snct_index = it->second;
        }
        if (d.get(tag("ONAM"), ref) && ref) {
            auto it = sopm_index.find(lo.resolve(r.plugin, ref));
            if (it != sopm_index.end()) lk.sopm_index = it->second;
        }
        if (lk.snct_index != OSK_SSC_NONE || lk.sopm_index != OSK_SSC_NONE) sndr_links.push_back(lk);
    }

    std::vector<OskSscWorld> worlds;
    for (auto &kv : world_music) {
        worlds.push_back({kv.first, kv.second ? type_of(kv.second) : OSK_SSC_NONE});
        R.worlds_with_music += worlds.back().music_type != OSK_SSC_NONE;
    }
    R.worlds = (u32)worlds.size();

    OskSscHeader h{};
    h.magic = OSK_SSC_MAGIC;
    h.version = OSK_SSC_VERSION;
    h.header_size = sizeof h;
    h.world_music_type[0] = one_world;
    h.world_music_type[1] = one_world ? type_of(world_music[one_world]) : OSK_SSC_NONE;

    std::vector<u8> out(sizeof h);
    auto put = [&](u32 sec, const void *data, size_t elem, size_t n) {
        while (out.size() % 8) out.push_back(0);
        h.sec[sec].offset = (u32)out.size();
        h.sec[sec].count = (u32)n;
        const u8 *p = (const u8 *)data;
        out.insert(out.end(), p, p + elem * n);
    };
    put(OSK_SSC_SEC_MUSIC_TYPES, types.data(), sizeof(OskSscMusicType), types.size());
    put(OSK_SSC_SEC_TRACKS, tracks.data(), sizeof(OskSscTrack), tracks.size());
    put(OSK_SSC_SEC_REFS, refs.data(), 4, refs.size());
    put(OSK_SSC_SEC_REGIONS, regions.data(), sizeof(OskSscRegion), regions.size());
    put(OSK_SSC_SEC_REGION_SOUNDS, rsounds.data(), sizeof(OskSscRegionSound), rsounds.size());
    std::sort(wsounds.begin(), wsounds.end(), [](auto &a, auto &b) { return a.weather_form_id < b.weather_form_id; });
    put(OSK_SSC_SEC_WEATHER_SOUNDS, wsounds.data(), sizeof(OskSscWeatherSound), wsounds.size());
    put(OSK_SSC_SEC_CELLS, out_cells.data(), sizeof(OskSscCell), out_cells.size());
    put(OSK_SSC_SEC_EMITTERS, emitters.data(), sizeof(OskSscEmitter), emitters.size());
    put(OSK_SSC_SEC_FOOTSTEPS, steps.data(), sizeof(OskSscFootstep), steps.size());

    // Append backwards-compatible OSX1 extension block if any extended data was parsed.
    const bool has_ext = !reverbs.empty() || !aspc_list.empty() || !cell_acoustics.empty() ||
                         !water_sounds.empty() || !track_loops.empty() || !snct_list.empty() ||
                         !sopm_list.empty() || !sndr_links.empty();
    if (has_ext) {
        while (out.size() % 8) out.push_back(0);
        const u32 ext_off = (u32)out.size();
        OskSscExtHeader eh{};
        eh.magic = OSK_SSC_EXT_MAGIC;
        eh.version = OSK_SSC_EXT_VERSION;
        eh.header_size = sizeof eh;
        out.insert(out.end(), sizeof eh, 0);
        auto put_ext = [&](u32 sec, const void *data, size_t elem, size_t n) {
            while (out.size() % 8) out.push_back(0);
            eh.sec[sec].offset = (u32)out.size();
            eh.sec[sec].count = (u32)n;
            const u8 *p = (const u8 *)data;
            out.insert(out.end(), p, p + elem * n);
        };
        put_ext(OSK_SSC_EXT_REVERBS, reverbs.data(), sizeof(OskSscReverb), reverbs.size());
        put_ext(OSK_SSC_EXT_ACOUSTIC_SPACES, aspc_list.data(), sizeof(OskSscAcousticSpace), aspc_list.size());
        put_ext(OSK_SSC_EXT_CELL_ACOUSTICS, cell_acoustics.data(), sizeof(OskSscCellAcoustic), cell_acoustics.size());
        put_ext(OSK_SSC_EXT_WATER_SOUNDS, water_sounds.data(), sizeof(OskSscWaterSound), water_sounds.size());
        put_ext(OSK_SSC_EXT_TRACK_LOOPS, track_loops.data(), sizeof(OskSscTrackLoop), track_loops.size());
        put_ext(OSK_SSC_EXT_SNCT, snct_list.data(), sizeof(OskSscSoundCategory), snct_list.size());
        put_ext(OSK_SSC_EXT_SOPM, sopm_list.data(), sizeof(OskSscSoundOutput), sopm_list.size());
        put_ext(OSK_SSC_EXT_SNDR_LINKS, sndr_links.data(), sizeof(OskSscSndrLink), sndr_links.size());
        while (out.size() % 8) out.push_back(0);
        std::memcpy(out.data() + ext_off, &eh, sizeof eh);
        h.reserved[0] = ext_off;
        h.reserved[1] = OSK_SSC_EXT_MAGIC;
        h.reserved[2] = (u32)(out.size() - ext_off);
        log("  ext OSX1: %u revb, %u aspc, %u cell_acoustics, %u water, %u track_loops, %u snct, %u sopm, %u sndr_links\n",
            (unsigned)reverbs.size(), (unsigned)aspc_list.size(), (unsigned)cell_acoustics.size(),
            (unsigned)water_sounds.size(), (unsigned)track_loops.size(), (unsigned)snct_list.size(),
            (unsigned)sopm_list.size(), (unsigned)sndr_links.size());
    }
    {
        while (out.size() % 8) out.push_back(0);
        const u32 off = (u32)out.size();
        OskSscExt2Header e2{};
        e2.magic = OSK_SSC_EXT2_MAGIC;
        e2.sec_count = OSK_SSC_EXT2_COUNT;
        out.insert(out.end(), sizeof e2, 0);
        auto put2 = [&](u32 sec, const void *data, size_t elem, size_t n) {
            while (out.size() % 8) out.push_back(0);
            e2.sec[sec] = {(u32)out.size(), (u32)n};
            const u8 *p = (const u8 *)data;
            out.insert(out.end(), p, p + elem * n);
        };
        put2(OSK_SSC_EXT2_MUSIC_CUES, cues.data(), sizeof(OskSscMusicCues), cues.size());
        put2(OSK_SSC_EXT2_CUE_TIMES, cue_times.data(), 4, cue_times.size());
        put2(OSK_SSC_EXT2_WORLDS, worlds.data(), sizeof(OskSscWorld), worlds.size());
        std::memcpy(out.data() + off, &e2, sizeof e2);
        h.reserved[3] = off;
    }
    while (out.size() % 8) out.push_back(0);
    std::memcpy(out.data(), &h, sizeof h);

    R.music_types = (u32)types.size();
    R.tracks = (u32)tracks.size();
    R.regions = (u32)regions.size();
    R.region_sounds = (u32)rsounds.size();
    R.weather_sounds = (u32)wsounds.size();
    R.cells = (u32)out_cells.size();
    R.emitters = (u32)emitters.size();
    R.footsteps = (u32)steps.size();
    return out;
}

}  // namespace ossc
