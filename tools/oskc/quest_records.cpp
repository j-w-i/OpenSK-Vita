// Quest-side records. See quest_records.h and shared/include/osk/records_quest.h.
#include "quest_records.h"

#include <cctype>
#include <osk/hash.h>
#include <osk/pak.h>
#include <osk/records_ext.h>
#include <osk/records_quest.h>

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace osk {
namespace rec {

using esm::Record;
using esm::RecordData;
using esm::Subrecord;
using esm::tag;

namespace {

void appendf(std::string &s, const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n > 0) s.append(buf, std::min<size_t>((size_t)n, sizeof buf - 1));
}
inline u32 rd32(const u8 *p) { u32 v; std::memcpy(&v, p, 4); return v; }
inline u16 rd16(const u8 *p) { u16 v; std::memcpy(&v, p, 2); return v; }
inline f32 rdf(const u8 *p) { f32 v; std::memcpy(&v, p, 4); return v; }
size_t align_up(size_t v, size_t a) { return (v + a - 1) & ~(a - 1); }

// Minimal OSKR table builder (same layout as records_convert.cpp's).
struct TableB {
    u32 type;
    u32 row_size;
    std::vector<std::pair<u32, std::vector<u8>>> rows;
    std::vector<u32> lists;
    std::unordered_set<u32> keys;
    TableB(u32 t, u32 rs) : type(t), row_size(rs) {}
    OskRecList list(const std::vector<u32> &flat, u32 width) {
        OskRecList l{};
        if (flat.empty()) return l;
        l.count = (u32)(flat.size() / width);
        while (lists.size() % width) lists.push_back(0);
        l.first = (u32)(lists.size() / width);
        lists.insert(lists.end(), flat.begin(), flat.end());
        return l;
    }
    template <typename Row> bool add(u32 key, const Row &r) {
        if (!keys.insert(key).second) return false;
        std::vector<u8> b(sizeof(Row));
        std::memcpy(b.data(), &r, sizeof(Row));
        rows.emplace_back(key, std::move(b));
        return true;
    }
    world::Payload payload(const char *name) {
        std::stable_sort(rows.begin(), rows.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
        OskRecTableHeader h{};
        h.magic = OSK_RECORDS_MAGIC;
        h.version = OSK_RECORDS_VERSION;
        h.key_kind = OSK_REC_KEY_FORM_ID;
        h.rec_type = type;
        h.count = (u32)rows.size();
        h.row_size = row_size;
        size_t off = align_up(sizeof h, 16);
        h.keys_offset = (u32)off;
        off = align_up(off + rows.size() * 4, 16);
        h.rows_offset = (u32)off;
        off = align_up(off + rows.size() * row_size, 16);
        h.lists_offset = (u32)off;
        h.lists_count = (u32)lists.size();
        off = align_up(off + lists.size() * 4, 16);
        world::Payload p;
        p.bytes.assign(off, 0);
        std::memcpy(p.bytes.data(), &h, sizeof h);
        for (size_t i = 0; i < rows.size(); i++) {
            std::memcpy(p.bytes.data() + h.keys_offset + i * 4, &rows[i].first, 4);
            std::memcpy(p.bytes.data() + h.rows_offset + i * row_size, rows[i].second.data(), row_size);
        }
        if (!lists.empty()) std::memcpy(p.bytes.data() + h.lists_offset, lists.data(), lists.size() * 4);
        p.key = osk_synth_key(OSK_ASSET_RECORDS, OSK_REC_KIND_TABLE, type, 0);
        p.type = OSK_ASSET_RECORDS;
        p.name = name;
        return p;
    }
};

// Quick VMAD presence test on an uncompressed body (compressed bodies: assume maybe).
bool body_has(const Record &r, u32 want) {
    if (r.compressed()) return true;
    u32 pos = 0, big = 0;
    while (pos + 6 <= r.body_size) {
        u32 t;
        u16 sz;
        std::memcpy(&t, r.body + pos, 4);
        std::memcpy(&sz, r.body + pos + 4, 2);
        if (t == want) return true;
        u32 len = sz;
        if (t == tag("XXXX") && pos + 10 <= r.body_size) std::memcpy(&big, r.body + pos + 6, 4);
        else if (big) { len = big; big = 0; }
        pos += 6 + len;
    }
    return false;
}

// NAME (base form, plugin-local id) of an uncompressed reference; 0 if absent or compressed.
u32 body_base(const Record &r) {
    if (r.compressed()) return 0;
    for (u32 pos = 0; pos + 6 <= r.body_size;) {
        u32 t, v;
        u16 sz;
        std::memcpy(&t, r.body + pos, 4);
        std::memcpy(&sz, r.body + pos + 4, 2);
        if (t == tag("XXXX")) return 0;
        if (t == tag("NAME") && sz == 4 && pos + 10 <= r.body_size) { std::memcpy(&v, r.body + pos + 6, 4); return v; }
        pos += 6u + sz;
    }
    return 0;
}
// A script name in VMAD bytes, case-insensitively.
// First script name of a VMAD, lower case ("" when none).
std::string vmad_first_script(const Subrecord &s) {
    if (s.size < 8) return {};
    u16 n = 0;
    std::memcpy(&n, s.data + 4, 2);
    u16 len = 0;
    std::memcpy(&len, s.data + 6, 2);
    if (!n || 8u + len > s.size) return {};
    std::string out((const char *)s.data + 8, len);
    for (char &c : out) c = (char)std::tolower((unsigned char)c);
    return out;
}
bool vmad_names(const Subrecord &s, const char *lower) {
    size_t n = std::strlen(lower);
    for (size_t i = 0; i + n <= s.size; i++) {
        size_t k = 0;
        while (k < n && (char)std::tolower((unsigned char)s.data[i + k]) == lower[k]) k++;
        if (k == n) return true;
    }
    return false;
}

struct QuestW {
    u32 form = 0;
    OskRecQust q{};
    std::vector<u32> stages, logs, objs, targets, globals;
    std::vector<OskRecQuestAlias> aliases;
    std::vector<u32> extras;  // OskRecQuestAliasExtra (4 u32): ALSP / CNTO / ALFC / ALPC / KWDA of the aliases
};

}  // namespace

void convert_quest_tables(const esm::LoadOrder &lo, QuestSink &sink, std::vector<world::Payload> &out,
                          std::map<std::string, int> &counts, std::string &rep, QuestStats *stats_out) {
    QuestStats st;
    const u32 T_QUST = tag("QUST"), T_GLOB = tag("GLOB"), T_LCTN = tag("LCTN"), T_ACHR = tag("ACHR"),
              T_REFR = tag("REFR"), T_CELL = tag("CELL"), T_VMAD = tag("VMAD");
    std::vector<const Record *> qust, glob, lctn, achr, refr;
    std::unordered_map<u32, std::vector<const Record *>> lctn_stack; /* all plugin versions in load order */
    std::unordered_map<u32, u32> cell_loc;  // interior CELL -> XLCN
    std::vector<const Record *> cells, ext_cells;
    // T-QUEST7: activators that answer a shout (MQShoutTrigger and its children: the fog of MQ204 and Sovngarde): placed
    // non-persistent, the script on the base. Their refs go into REFL so that a shout finds them (osk_quest_shout_objects).
    std::unordered_set<u32> shout_bases;
    // Activators whose base carries an FX* presentation script (FXChargenFXScript: the opening's fog, needles, imod and
    // weather on its OnLoad). Placed non-persistent: their refs go into REFL flagged OSK_REFL_FX_ONLOAD, and the engine
    // sends OnLoad when the player comes near (scripts that only present: no quest state).
    std::unordered_set<u32> fx_bases;
    // Issue #9: every activator whose base carries a script (VMAD): Guardian / Standing Stones, shrines of the Divines,
    // levers, chests of puzzles... Placed non-persistent, nothing else put their refs in REFL, so the engine had no
    // placement to attach the base's script to and offered no activation. Their refs go into REFL flagged
    // OSK_REFL_BASE_SCRIPT.
    // The same for talking activators (TACT) and movable statics (MSTT) that carry a script (none in Skyrim.esm, some in
    // plugins).
    std::unordered_set<u32> scripted_acti, acti_bases;
    {
        RecordData bd;
        for (const Record &r : lo.records()) {
            const bool acti = r.type == tag("ACTI");
            if ((!acti && r.type != tag("TACT") && r.type != tag("MSTT")) || lo.winner(r.form_id) != &r || r.deleted() || !lo.read(r, bd)) continue;
            if (acti) acti_bases.insert(r.form_id);
            const Subrecord *v = bd.find(T_VMAD);
            if (acti && v && vmad_names(*v, "shouttrigger")) shout_bases.insert(r.form_id);
            if (acti && v && vmad_first_script(*v).rfind("fx", 0) == 0) fx_bases.insert(r.form_id);
            if (v && !vmad_first_script(*v).empty()) scripted_acti.insert(r.form_id);
        }
    }
    int base_script_refs = 0, parent_only = 0;
    RecordData rb;
    auto ref_base = [&](const Record &r) -> u32 {
        if (u32 b = body_base(r)) return lo.resolve(r.plugin, b);
        if (!lo.read(r, rb)) return 0;  // compressed or XXXX body
        const Subrecord *nm = rb.find(tag("NAME"));
        return nm && nm->size >= 4 ? lo.resolve(r.plugin, rd32(nm->data)) : 0;
    };
    for (const Record &r : lo.records()) {
        if (r.type != T_QUST && r.type != T_GLOB && r.type != T_LCTN && r.type != T_ACHR && r.type != T_REFR &&
            r.type != T_CELL)
            continue;
        if (r.type == T_LCTN && !r.deleted()) lctn_stack[r.form_id].push_back(&r);
        if (lo.winner(r.form_id) != &r || r.deleted()) continue;
        if (r.type == T_QUST) qust.push_back(&r);
        else if (r.type == T_GLOB) glob.push_back(&r);
        else if (r.type == T_LCTN) lctn.push_back(&r);
        else if (r.type == T_ACHR) achr.push_back(&r);
        else if (r.type == T_CELL) { if (!r.parent_world) cells.push_back(&r); else if (!(r.flags & 0x400)) ext_cells.push_back(&r); }
        else if ((r.flags & esm::REC_PERSISTENT) || body_has(r, T_VMAD) || body_has(r, tag("XESP")) || body_has(r, tag("XLRT")) ||
                 body_has(r, tag("XLKR")) || body_has(r, tag("XLOC")) || body_has(r, tag("XAPR")) ||
                 body_has(r, tag("XAPD"))) refr.push_back(&r); // XAPR / XAPD: what its activate parents do to it
        else if (body_has(r, tag("XPRM")) && acti_bases.count(ref_base(r))) refr.push_back(&r); // every trigger box
        else if (!shout_bases.empty() && shout_bases.count(lo.resolve(r.plugin, body_base(r)))) refr.push_back(&r);
        else if (r.parent_world && !fx_bases.empty() && fx_bases.count(lo.resolve(r.plugin, body_base(r)))) refr.push_back(&r);
        else if (!scripted_acti.empty() && scripted_acti.count(ref_base(r))) refr.push_back(&r);
    }
    RecordData d;
    for (const Record *r : cells) {
        if (!lo.read(*r, d)) continue;
        if (const Subrecord *s = d.find(tag("XLCN")); s && s->size >= 4) cell_loc[r->form_id] = lo.resolve(r->plugin, rd32(s->data));
    }

    // ---------------- XLOC (T-QUEST7) ----------------
    // Exterior CELL -> XLCN for the whole of every world (the world / soundscape paks only cover the slice): the
    // player walking to Kynesgrove (MQ106) must enter KynesgroveBurialMoundLocation. Sorted (world, grid y, grid x);
    // key = row index (the engine binary-searches the rows).
    std::vector<OskRecExtCellLoc> xloc;
    for (const Record *r : ext_cells) {
        if (!lo.read(*r, d)) continue;
        const Subrecord *l = d.find(tag("XLCN")), *g = d.find(tag("XCLC"));
        if (!l || l->size < 4 || !g || g->size < 8) continue;
        OskRecExtCellLoc x{};
        x.world = r->parent_world;
        x.grid_x = (s16)(s32)rd32(g->data);
        x.grid_y = (s16)(s32)rd32(g->data + 4);
        x.location = lo.resolve(r->plugin, rd32(l->data));
        if (x.location) xloc.push_back(x);
    }
    // WRLD XLCN: the world's own location, for its cells without one (WhiterunDragonsreachWorld, MQ301's porch)
    for (const Record &r : lo.records()) {
        if (r.type != tag("WRLD") || r.deleted() || lo.winner(r.form_id) != &r || !lo.read(r, d)) continue;
        const Subrecord *l = d.find(tag("XLCN"));
        if (!l || l->size < 4) continue;
        OskRecExtCellLoc x{};
        x.world = r.form_id;
        x.grid_x = x.grid_y = OSK_XLOC_WORLD;
        x.location = lo.resolve(r.plugin, rd32(l->data));
        if (x.location) xloc.push_back(x);
    }
    std::sort(xloc.begin(), xloc.end(), [](const OskRecExtCellLoc &a, const OskRecExtCellLoc &b) {
        return a.world != b.world ? a.world < b.world : a.grid_y != b.grid_y ? a.grid_y < b.grid_y : a.grid_x < b.grid_x;
    });
    xloc.erase(std::unique(xloc.begin(), xloc.end(), [](const OskRecExtCellLoc &a, const OskRecExtCellLoc &b) {
                   return a.world == b.world && a.grid_x == b.grid_x && a.grid_y == b.grid_y;
               }), xloc.end());
    TableB txloc(tag("XLOC"), sizeof(OskRecExtCellLoc));
    for (size_t i = 0; i < xloc.size(); i++) txloc.add((u32)i, xloc[i]);

    // ---------------- GLOB ----------------
    TableB tglob(T_GLOB, sizeof(OskRecGlob));
    for (const Record *r : glob) {
        if (!lo.read(*r, d)) continue;
        sink.set_cur(T_GLOB, r->form_id);
        OskRecGlob g{};
        if (const Subrecord *s = d.find(tag("FNAM")); s && s->size >= 1) g.type = s->data[0];
        if (const Subrecord *s = d.find(tag("FLTV")); s && s->size >= 4) g.value = rdf(s->data);
        if (r->flags & 0x40) g.flags |= OSK_GLOB_F_CONSTANT;
        tglob.add(r->form_id, g);
        sink.note(*r, d.zstring(tag("EDID")));
    }
    st.globals = (int)tglob.rows.size();

    // ---------------- references ----------------
    std::unordered_multimap<u32, u32> actors_of_base;  // NPC_ -> ACHR
    std::map<u32, std::set<u32>> own_types;            // LCRT -> refs that name it themselves (XLRT)
    TableB trefl(tag("REFL"), sizeof(OskRecRefLoc));
    auto add_ref = [&](const Record &r) {
        if (trefl.keys.count(r.form_id)) return;
        if (!lo.read(r, d)) return;
        sink.set_cur(r.type, r.form_id);
        OskRecRefLoc x{};
        x.base = sink.ref(r, d.find(tag("NAME")) && d.find(tag("NAME"))->size >= 4 ? rd32(d.find(tag("NAME"))->data) : 0, "NAME");
        if (r.parent_world) x.world = r.parent_world;
        else x.cell = r.parent_cell;
        if (const Subrecord *s = d.find(tag("DATA")); s && s->size >= 24)
            for (int i = 0; i < 3; i++) { x.pos[i] = rdf(s->data + 4 * i); x.rot[i] = rdf(s->data + 12 + 4 * i); }
        x.scale = 1.f;
        if (const Subrecord *s = d.find(tag("XSCL")); s && s->size >= 4) x.scale = rdf(s->data);
        x.flags = (r.flags & (OSK_REFL_PERSISTENT | OSK_REFL_INITIALLY_DISABLED)) | (r.type == T_ACHR ? OSK_REFL_ACTOR : 0u) |
                  (r.type == T_ACHR && (r.flags & OSK_REFL_STARTS_DEAD) ? OSK_REFL_STARTS_DEAD : 0u) |
                  (d.find(tag("XLOC")) != nullptr ? 0x00004000u : 0u); /* T-QUEST4 + XLOC locked flag */
        if (const Subrecord *s = d.find(tag("XAPD")); s && s->size >= 1 && s->data[0] & 1) {
            x.flags |= kReflParentActivateOnly;
            parent_only++;
        }
        if (r.type == T_REFR && x.base && scripted_acti.count(x.base)) {
            x.flags |= OSK_REFL_BASE_SCRIPT;
            base_script_refs++;
        }
        if (r.parent_world && r.type == T_REFR) {
            const Subrecord *v = d.find(T_VMAD);
            if ((v && vmad_first_script(*v).rfind("fx", 0) == 0) || (!v && fx_bases.count(x.base))) {
                x.flags |= OSK_REFL_FX_ONLOAD;
                st.fx_onload++;
            }
        }
        if (const Subrecord *s = d.find(tag("XESP")); s && s->size >= 5) {
            x.enable_parent = sink.ref(r, rd32(s->data), "XESP");
            x.enable_flags = s->data[4];
        }
        if (const Subrecord *s = d.find(tag("XLCN")); s && s->size >= 4) x.location = sink.ref(r, rd32(s->data), "XLCN");
        if (!x.location && x.cell) {
            auto it = cell_loc.find(x.cell);
            if (it != cell_loc.end()) x.location = it->second;
        }
        if (const Subrecord *s = d.find(tag("XLRT")))
            for (u32 i = 0; i + 4 <= s->size; i += 4) own_types[sink.ref(r, rd32(s->data + i), "XLRT")].insert(r.form_id);
        std::vector<u32> lk;
        for (const auto &s : d.subs()) {
            if (s.type != tag("XLKR")) continue;
            if (s.size >= 8) { lk.push_back(sink.ref(r, rd32(s.data), "XLKR.kw")); lk.push_back(sink.ref(r, rd32(s.data + 4), "XLKR")); }
            else if (s.size >= 4) { lk.push_back(0); lk.push_back(sink.ref(r, rd32(s.data), "XLKR")); }
        }
        x.linked = trefl.list(lk, 2);
        if (r.type == T_ACHR && x.base) actors_of_base.emplace(x.base, r.form_id);
        trefl.add(r.form_id, x);
    };
    for (const Record *r : achr) add_ref(*r);
    for (const Record *r : refr) add_ref(*r);

    // ---------------- XAPR (T-QUEST7) ----------------
    // Activate parents: a ref lists the refs whose activation activates it. Kept for children that carry a script (their
    // own or their base's): nothing else reacts to an activation at runtime.
    TableB txapr(tag("XAPR"), sizeof(OskRecXapr));
    std::set<u32> activate_parents;  // of every such ref, scripted or not (doors: osk-doors' DXAP)
    {
        std::map<u32, std::vector<u32>> kids;
        std::unordered_map<u32, bool> base_scripted;
        for (const Record &r : lo.records()) {
            if ((r.type != T_REFR && r.type != T_ACHR) || lo.winner(r.form_id) != &r || r.deleted() || !body_has(r, tag("XAPR"))) continue;
            if (!lo.read(r, d)) continue;
            const Subrecord *nm = d.find(tag("NAME"));
            if (!nm || nm->size < 4) continue;
            u32 base = lo.resolve(r.plugin, rd32(nm->data));
            for (const auto &s : d.subs())
                if (s.type == tag("XAPR") && s.size >= 4) activate_parents.insert(lo.resolve(r.plugin, rd32(s.data)));
            bool scripted = d.find(T_VMAD) != nullptr;
            if (!scripted) {
                auto it = base_scripted.find(base);
                if (it == base_scripted.end()) {
                    const Record *b = lo.winner(base);
                    it = base_scripted.emplace(base, b && !b->deleted() && body_has(*b, T_VMAD)).first;
                }
                scripted = it->second;
            }
            if (!scripted) continue;
            for (const auto &s : d.subs()) {
                if (s.type != tag("XAPR") || s.size < 4) continue;
                u32 parent = lo.resolve(r.plugin, rd32(s.data));
                if (!parent || parent == r.form_id) continue;
                std::vector<u32> &k = kids[parent];
                k.push_back(r.form_id);
                k.push_back(base);
                k.push_back(s.size >= 8 ? rd32(s.data + 4) : 0u);
            }
        }
        for (const auto &kv : kids) {
            OskRecXapr x{};
            x.children = txapr.list(kv.second, 3);
            txapr.add(kv.first, x);
        }
    }

    // ---------------- LCTN ----------------
    TableB tlctn(T_LCTN, sizeof(OskRecLctn));
    struct LocInfo { std::vector<std::pair<u32, u32>> refs, uniques; };
    std::unordered_map<u32, LocInfo> locs;
    std::set<u32> extra_refs;
    for (const Record *r : lctn) {
        if (!lo.read(*r, d)) continue;
        sink.set_cur(T_LCTN, r->form_id);
        OskRecLctn l{};
        if (const Subrecord *s = d.find(tag("FULL"))) l.name = sink.strp(sink.lstr(*r, *s));
        if (const Subrecord *s = d.find(tag("PNAM")); s && s->size >= 4) l.parent = sink.ref(*r, rd32(s->data), "PNAM");
        if (const Subrecord *s = d.find(tag("MNAM")); s && s->size >= 4) l.marker = sink.ref(*r, rd32(s->data), "MNAM");
        std::vector<u32> kw, refs, uniq;
        if (const Subrecord *s = d.find(tag("KWDA")))
            for (u32 i = 0; i + 4 <= s->size; i += 4) kw.push_back(sink.ref(*r, rd32(s->data + i), "KWDA"));
        LocInfo &li = locs[r->form_id];
        std::set<std::pair<u32, u32>> seen_refs, seen_uniques;
        const auto &stack = lctn_stack[r->form_id];
        for (const Record *lr : stack) {
            RecordData ld;
            if (!lo.read(*lr, ld)) continue;
            for (const auto &s : ld.subs()) {
                if (s.type == tag("LCSR") || s.type == tag("ACSR")) {  // {LCRT, ref, world/cell, s16 x, s16 y}
                    for (u32 i = 0; i + 16 <= s.size; i += 16) {
                        u32 t = sink.ref(*lr, rd32(s.data + i), "LCSR.type"), rf = sink.ref(*lr, rd32(s.data + i + 4), "LCSR");
                        if (seen_refs.insert({t, rf}).second) {
                            refs.push_back(t);
                            refs.push_back(rf);
                            li.refs.emplace_back(t, rf);
                            extra_refs.insert(rf);
                        }
                    }
                } else if (s.type == tag("LCUN") || s.type == tag("ACUN")) {  // {NPC_, ref, location}
                    for (u32 i = 0; i + 12 <= s.size; i += 12) {
                        u32 n = sink.ref(*lr, rd32(s.data + i), "LCUN.npc"), rf = sink.ref(*lr, rd32(s.data + i + 4), "LCUN");
                        if (seen_uniques.insert({n, rf}).second) {
                            uniq.push_back(n);
                            uniq.push_back(rf);
                            li.uniques.emplace_back(n, rf);
                            extra_refs.insert(rf);
                        }
                    }
                }
            }
        }
        for (const auto &p : seen_refs) if (auto t = own_types.find(p.first); t != own_types.end()) t->second.erase(p.second);
        l.keywords = tlctn.list(kw, 1);
        l.refs = tlctn.list(refs, 2);
        l.uniques = tlctn.list(uniq, 2);
        tlctn.add(r->form_id, l);
        sink.note(*r, d.zstring(tag("EDID")));
    }
    st.locations = (int)tlctn.rows.size();

    // ---------------- QUST ----------------
    std::vector<QuestW> quests;
    quests.reserve(qust.size());
    std::unordered_map<u32, size_t> quest_idx;
    for (const Record *r : qust) {
        if (!lo.read(*r, d)) continue;
        sink.set_cur(T_QUST, r->form_id);
        QuestW w;
        w.form = r->form_id;
        std::string edid = d.zstring(tag("EDID"));
        w.q.edid = sink.strp(edid);
        enum { TOP, STAGE, LOG, OBJ, ALIAS } state = TOP;
        OskRecQuestStage *cur_stage = nullptr;
        std::vector<OskRecQuestStage> stages;
        std::vector<OskRecQuestLog> logs;
        std::vector<OskRecQuestObjective> objs;
        std::vector<OskRecQuestTarget> targets;
        OskRecQuestAlias *al = nullptr;
        auto add_extra = [&](const OskRecQuestAlias &a, u32 kind, u32 form, s32 count) {
            if (!form) return;
            w.extras.insert(w.extras.end(), {a.id, kind, form, (u32)count});
        };
        for (const Subrecord &s : d.subs()) {
            const u32 t = s.type;
            if (t == tag("INDX") && s.size >= 2) {
                OskRecQuestStage sg{};
                sg.index = rd16(s.data);
                sg.flags = s.size >= 3 ? s.data[2] : 0;
                sg.log_first = (u32)logs.size();
                stages.push_back(sg);
                cur_stage = &stages.back();
                state = STAGE;
            } else if (t == tag("QSDT") && cur_stage && (state == STAGE || state == LOG)) {
                OskRecQuestLog lg{};
                lg.stage = cur_stage->index;
                lg.flags = s.size >= 1 ? s.data[0] : 0;
                logs.push_back(lg);
                cur_stage->log_count++;
                state = LOG;
            } else if (t == tag("CNAM") && state == LOG && !logs.empty()) {
                logs.back().text = sink.strl(sink.lstr(*r, s));
            } else if (t == tag("NAM0") && state == LOG && !logs.empty() && s.size >= 4) {
                logs.back().next_quest = sink.ref(*r, rd32(s.data), "NAM0");
            } else if (t == tag("QOBJ") && s.size >= 2) {
                OskRecQuestObjective o{};
                o.index = rd16(s.data);
                o.target_first = (u32)targets.size();
                objs.push_back(o);
                state = OBJ;
            } else if (t == tag("FNAM") && state == OBJ && s.size >= 4) {
                objs.back().flags = rd32(s.data);
            } else if (t == tag("NNAM") && state == OBJ) {
                objs.back().text = sink.strp(sink.lstr(*r, s));
            } else if (t == tag("QSTA") && state == OBJ && s.size >= 8) {
                OskRecQuestTarget tg{};
                tg.alias = (s32)rd32(s.data);
                tg.flags = rd32(s.data + 4);
                targets.push_back(tg);
                objs.back().target_count++;
            } else if ((t == tag("ALST") || t == tag("ALLS")) && s.size >= 4) {
                OskRecQuestAlias a{};
                a.id = rd32(s.data);
                a.kind = t == tag("ALLS") ? OSK_QALIAS_LOC : OSK_QALIAS_REF;
                a.alias_ref = -1;
                w.aliases.push_back(a);
                al = &w.aliases.back();
                state = ALIAS;
            } else if (state == ALIAS && al) {
                if (t == tag("ALID")) al->name = sink.strp(std::string((const char *)s.data, strnlen((const char *)s.data, s.size)));
                else if (t == tag("FNAM") && s.size >= 4) al->flags = rd32(s.data);
                else if (t == tag("ALFI") && s.size >= 4) al->force_into = rd32(s.data);
                else if (t == tag("ALFL") && s.size >= 4) al->forced = sink.ref(*r, rd32(s.data), "ALFL");
                else if (t == tag("ALFR") && s.size >= 4) al->forced = sink.ref(*r, rd32(s.data), "ALFR");
                else if (t == tag("ALUA") && s.size >= 4) al->unique_actor = sink.ref(*r, rd32(s.data), "ALUA");
                else if (t == tag("ALFA") && s.size >= 4) al->alias_ref = (s32)rd32(s.data);
                else if (t == tag("ALRT") && s.size >= 4) al->ref_type = sink.ref(*r, rd32(s.data), "ALRT");
                else if (t == tag("KNAM") && s.size >= 4) al->ref_type = sink.ref(*r, rd32(s.data), "KNAM");
                else if (t == tag("ALEQ") && s.size >= 4) al->ext_quest = sink.ref(*r, rd32(s.data), "ALEQ");
                else if (t == tag("ALEA") && s.size >= 4) al->alias_ref = (s32)rd32(s.data);
                else if (t == tag("ALCO") && s.size >= 4) al->create_obj = sink.ref(*r, rd32(s.data), "ALCO");
                else if (t == tag("ALCA") && s.size >= 4) al->create_at = rd32(s.data);
                else if (t == tag("ALDN") && s.size >= 4) al->display_name = sink.ref(*r, rd32(s.data), "ALDN");
                else if (t == tag("ALFE") || t == tag("ALFD")) al->fill = OSK_QFILL_FROM_EVENT;
                else if (t == tag("ALSP") && s.size >= 4) add_extra(*al, OSK_QALX_SPELL, sink.ref(*r, rd32(s.data), "ALSP"), 1);
                else if (t == tag("CNTO") && s.size >= 8)
                    add_extra(*al, OSK_QALX_ITEM, sink.ref(*r, rd32(s.data), "CNTO"), (s32)rd32(s.data + 4));
                else if (t == tag("ALFC") && s.size >= 4) add_extra(*al, OSK_QALX_FACTION, sink.ref(*r, rd32(s.data), "ALFC"), 1);
                else if (t == tag("ALPC") && s.size >= 4) add_extra(*al, OSK_QALX_PACKAGE, sink.ref(*r, rd32(s.data), "ALPC"), 1);
                else if (t == tag("KWDA"))
                    for (u32 i = 0; i + 4 <= s.size; i += 4) add_extra(*al, OSK_QALX_KEYWORD, sink.ref(*r, rd32(s.data + i), "KWDA"), 1);
                else if (t == tag("ALED")) { state = TOP; al = nullptr; }
            } else if (state == TOP || state == STAGE || state == LOG || state == OBJ) {
                if (t == tag("DNAM") && s.size >= 12) {
                    w.q.flags = rd16(s.data);
                    w.q.priority = s.data[2];
                    w.q.type = s.data[8];
                } else if (t == tag("ENAM") && s.size >= 4) {
                    w.q.event = rd32(s.data);
                } else if (t == tag("QTGL") && s.size >= 4) {
                    w.globals.push_back(sink.ref(*r, rd32(s.data), "QTGL"));
                } else if (t == tag("FULL") && state == TOP) {
                    w.q.name = sink.strp(sink.lstr(*r, s));
                }
            }
        }
        std::stable_sort(stages.begin(), stages.end(), [](const auto &a, const auto &b) { return a.index < b.index; });
        auto flat = [](std::vector<u32> &dst, const void *p, size_t bytes) {
            const u32 *u = (const u32 *)p;
            dst.insert(dst.end(), u, u + bytes / 4);
        };
        for (auto &x : stages) flat(w.stages, &x, sizeof x);
        for (auto &x : logs) flat(w.logs, &x, sizeof x);
        for (auto &x : objs) flat(w.objs, &x, sizeof x);
        for (auto &x : targets) flat(w.targets, &x, sizeof x);
        st.stages += (int)stages.size();
        st.logs += (int)logs.size();
        st.objectives += (int)objs.size();
        st.targets += (int)targets.size();
        if (w.q.flags & OSK_QUST_F_START_GAME_ENABLED) st.start_game_enabled++;
        sink.note(*r, edid);
        quest_idx[w.form] = quests.size();
        quests.push_back(std::move(w));
    }

    // Alias fill classification + static resolution (several passes for chains).
    auto find_alias = [&](u32 quest, s32 id) -> OskRecQuestAlias * {
        auto it = quest_idx.find(quest);
        if (it == quest_idx.end()) return nullptr;
        for (auto &a : quests[it->second].aliases) if ((s32)a.id == id) return &a;
        return nullptr;
    };
    std::unordered_map<u32, size_t> refl_row;
    for (size_t i = 0; i < trefl.rows.size(); i++) refl_row[trefl.rows[i].first] = i;
    auto loc_of_ref = [&](u32 ref) -> u32 {
        auto it = refl_row.find(ref);
        if (it == refl_row.end()) return 0;
        OskRecRefLoc x;
        std::memcpy(&x, trefl.rows[it->second].second.data(), sizeof x);
        return x.location;
    };
    for (auto &w : quests) {
        for (auto &a : w.aliases) {
            if (a.kind == OSK_QALIAS_REF) {
                if (a.forced) { a.fill = OSK_QFILL_FORCED_REF; a.resolved = a.forced; }
                else if (a.unique_actor) {
                    a.fill = OSK_QFILL_UNIQUE_ACTOR;
                    auto rng = actors_of_base.equal_range(a.unique_actor);
                    size_t n = (size_t)std::distance(rng.first, rng.second);
                    if (n == 1) a.resolved = rng.first->second;
                    else if (n > 1) st.unique_actor_ambiguous++;
                    if (!a.resolved)
                        for (auto &kv : locs) {
                            for (auto &u : kv.second.uniques) if (u.first == a.unique_actor) { a.resolved = u.second; break; }
                            if (a.resolved) break;
                        }
                    if (!a.resolved) st.unique_actor_missing++;
                } else if (a.ext_quest) a.fill = OSK_QFILL_EXTERNAL;
                else if (a.alias_ref >= 0 && a.ref_type) a.fill = OSK_QFILL_LOC_ALIAS_REF;
                else if (a.create_obj) a.fill = OSK_QFILL_CREATED;
                else if (a.fill == OSK_QFILL_FROM_EVENT) {}
                else a.fill = OSK_QFILL_CONDITIONS;
            } else {
                if (a.forced) { a.fill = OSK_QFILL_SPECIFIC_LOC; a.resolved = a.forced; }
                else if (a.ext_quest) a.fill = OSK_QFILL_EXTERNAL;
                else if (a.alias_ref >= 0) a.fill = OSK_QFILL_LOC_OF_ALIAS;
                else if (a.fill == OSK_QFILL_FROM_EVENT) {}
                else a.fill = OSK_QFILL_CONDITIONS;
            }
        }
    }
    for (int pass = 0; pass < 4; pass++) {
        for (auto &w : quests) {
            for (auto &a : w.aliases) {
                if (a.resolved) continue;
                if (a.fill == OSK_QFILL_EXTERNAL) {
                    if (OskRecQuestAlias *e = find_alias(a.ext_quest, a.alias_ref)) a.resolved = e->resolved;
                } else if (a.fill == OSK_QFILL_LOC_ALIAS_REF) {
                    OskRecQuestAlias *la = find_alias(w.form, a.alias_ref);
                    if (la && la->resolved) {
                        auto it = locs.find(la->resolved);
                        if (it != locs.end())
                            for (auto &p : it->second.refs) if (p.first == a.ref_type) { a.resolved = p.second; break; }
                    }
                } else if (a.fill == OSK_QFILL_LOC_OF_ALIAS) {
                    OskRecQuestAlias *ra = find_alias(w.form, a.alias_ref);
                    if (ra && ra->resolved) a.resolved = loc_of_ref(ra->resolved);
                }
            }
        }
    }
    // The refs whose activation activates others (levers, chains): the engine needs their placement.
    extra_refs.insert(activate_parents.begin(), activate_parents.end());
    // Refs named by aliases or locations that are not yet in REFL (non-persistent): add them.
    for (auto &w : quests)
        for (auto &a : w.aliases)
            if (a.kind == OSK_QALIAS_REF && a.resolved) extra_refs.insert(a.resolved);
    for (u32 f : extra_refs) {
        if (trefl.keys.count(f)) continue;
        const Record *r = lo.winner(f);
        if (r && !r->deleted() && (r->type == T_REFR || r->type == T_ACHR)) add_ref(*r);
    }

    TableB tq(T_QUST, sizeof(OskRecQust));
    for (auto &w : quests) {
        std::vector<u32> al;
        for (auto &a : w.aliases) {
            const u32 *u = (const u32 *)&a;
            al.insert(al.end(), u, u + sizeof a / 4);
            st.aliases++;
            st.fill_kind[a.fill]++;
            if (a.resolved) { st.aliases_resolved++; st.fill_resolved[a.fill]++; }
        }
        w.q.stages = tq.list(w.stages, 4);
        w.q.logs = tq.list(w.logs, 4);
        w.q.objectives = tq.list(w.objs, 8);
        w.q.targets = tq.list(w.targets, 2);
        w.q.aliases = tq.list(al, 16);
        w.q.globals = tq.list(w.globals, 1);
        tq.add(w.form, w.q);
    }
    st.quests = (int)tq.rows.size();
    st.refs = (int)trefl.rows.size();
    // QALX (records v1.6): alias spells / inventory / factions / packages / keywords, keyed by QUST
    TableB tqalx(tag("QALX"), sizeof(OskRecQuestAliasExtras));
    int qalx_kind[5] = {};
    for (auto &w : quests) {
        if (w.extras.empty()) continue;
        for (size_t i = 1; i < w.extras.size(); i += 4) if (w.extras[i] < 5) qalx_kind[w.extras[i]]++;
        OskRecQuestAliasExtras x{};
        x.extras = tqalx.list(w.extras, 4);
        tqalx.add(w.form, x);
    }

    counts["QUST"] = st.quests;
    counts["GLOB"] = st.globals;
    counts["REFL"] = st.refs;
    counts["LCTN"] = st.locations;
    out.push_back(tq.payload("records:QUST"));
    out.push_back(tglob.payload("records:GLOB"));
    out.push_back(trefl.payload("records:REFL"));
    out.push_back(tlctn.payload("records:LCTN"));
    out.push_back(txloc.payload("records:XLOC"));
    out.push_back(txapr.payload("records:XAPR"));
    TableB txlrt(tag("XLRT"), sizeof(OskRecRefType)); // types that no location's list has
    for (const auto &t : own_types) {
        if (t.second.empty()) continue;
        OskRecRefType x{};
        x.refs = txlrt.list(std::vector<u32>(t.second.begin(), t.second.end()), 1);
        txlrt.add(t.first, x);
        counts["XLRT"] += (int)t.second.size();
    }
    out.push_back(txlrt.payload("records:XLRT"));
    TableB txatr(tag("XATR"), 4); // what a machine carries (a DLC's: the base game has none)
    for (const Record &r : lo.records()) {
        if ((r.type != T_REFR && r.type != T_ACHR) || lo.winner(r.form_id) != &r || r.deleted() || !body_has(r, tag("XATR")) || !lo.read(r, d)) continue;
        const Subrecord *s = d.find(tag("XATR"));
        const u32 on = s && s->size >= 4 ? lo.resolve(r.plugin, rd32(s->data)) : 0;
        const Record *h = on ? lo.winner(on) : nullptr;
        if (h && !h->deleted() && on != r.form_id) txatr.add(r.form_id, on);
    }
    if (!txatr.rows.empty()) {
        counts["XATR"] = (int)txatr.rows.size();
        out.push_back(txatr.payload("records:XATR"));
    }
    counts["QALX"] = (int)tqalx.rows.size();
    out.push_back(tqalx.payload("records:QALX"));

    static const char *kFill[] = {"conditions/runtime", "forced ref", "unique actor", "location alias ref", "external alias",
                                  "created ref", "specific location", "from event", "location of alias"};
    appendf(rep, "\nquests (Q1): %d quests (%d start-game enabled), %d stages, %d log entries, %d objectives, %d targets\n",
            st.quests, st.start_game_enabled, st.stages, st.logs, st.objectives, st.targets);
    appendf(rep, "  aliases %d, statically resolved %d (unique actor: %d with several ACHRs, %d unresolved)\n", st.aliases,
            st.aliases_resolved, st.unique_actor_ambiguous, st.unique_actor_missing);
    for (int k = 0; k < OSK_QFILL_COUNT; k++)
        appendf(rep, "    %-20s %6d  resolved %6d\n", kFill[k], st.fill_kind[k], st.fill_resolved[k]);
    appendf(rep, "  FX presentation refs (OnLoad when near, exteriors): %d\n", st.fx_onload);
    appendf(rep, "  refs of scripted activator bases (issue #9, OSK_REFL_BASE_SCRIPT): %d (%zu scripted ACTI bases)\n",
            base_script_refs, scripted_acti.size());
    appendf(rep, "  refs only their activate parents activate (XAPD bit 0, REFL flag 0x%x): %d\n", kReflParentActivateOnly,
            parent_only);
    appendf(rep, "  alias extras (QALX): %zu quests; spells %d, items %d, factions %d, packages %d, keywords %d\n",
            tqalx.rows.size(), qalx_kind[0], qalx_kind[1], qalx_kind[2], qalx_kind[3], qalx_kind[4]);
    appendf(rep, "  globals %d, locations %d, script-relevant refs (REFL) %d (persistent REFR + ACHR + VMAD REFR + alias/location refs)\n",
            st.globals, st.locations, st.refs);
    if (stats_out) *stats_out = st;
}

}  // namespace rec
}  // namespace osk
