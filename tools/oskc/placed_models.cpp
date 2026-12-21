// See placed_models.h. The layout of VMAD: script_vmad.h.
#include "placed_models.h"

#include <osk/hash.h>
#include <osk/pak.h>
#include <osk/records.h>
#include <osk/records_ext.h>

#include <cstring>
#include <map>

namespace osk {

using esm::tag;

namespace {

struct Reader {
    const u8 *p;
    size_t n, o = 0;
    bool ok = true;
    const u8 *take(size_t k) {
        if (!ok || k > n - o) { ok = false; return nullptr; }
        o += k;
        return p + o - k;
    }
    u8 b() { const u8 *q = take(1); return q ? *q : (u8)0; }
    u16 h() { u16 v = 0; if (const u8 *q = take(2)) std::memcpy(&v, q, 2); return v; }
    u32 w() { u32 v = 0; if (const u8 *q = take(4)) std::memcpy(&v, q, 4); return v; }
    void str() { take(h()); }
};

struct Forms {
    Reader r;
    int version = 0, format = 0;
    std::vector<u32> &out;
    u32 object() {
        const u32 a = r.w(), c = r.w();
        return format == 2 ? c : a;
    }
    void value(u8 type) {
        if (type == 1) out.push_back(object());
        else if (type == 2) r.str();
        else if (type == 3 || type == 4) r.w();
        else if (type == 5) r.b();
        else if (type >= 11 && type <= 15)
            for (u32 i = 0, k = r.w(); r.ok && i < k; i++) value((u8)(type - 10));
        else r.ok = false;
    }
    void scripts() {
        for (u32 i = 0, k = r.h(); r.ok && i < k; i++) {
            r.str();
            if (version >= 4) r.b();
            for (u32 j = 0, m = r.h(); r.ok && j < m; j++) {
                r.str();
                const u8 type = r.b();
                if (version >= 4) r.b();
                value(type);
            }
        }
    }
    bool record(bool quest) {
        version = (s16)r.h(), format = (s16)r.h();
        scripts();
        if (!quest || r.o >= r.n) return r.ok;
        r.b();
        const u32 fragments = r.h();
        r.str();
        for (u32 i = 0; r.ok && i < fragments; i++) r.h(), r.h(), r.w(), r.b(), r.str(), r.str();
        for (u32 i = 0, k = r.h(); r.ok && i < k; i++) {
            r.w(), r.w();
            version = (s16)r.h(), format = (s16)r.h();
            scripts();
        }
        return r.ok;
    }
};

}  // namespace

PlacedModels placed_models(const esm::LoadOrder &lo) {
    PlacedModels pm;
    std::map<u32, std::vector<u32>> lists;          // FLST -> its entries
    std::map<u32, std::pair<u32, std::string>> bases; // form -> type, model
    std::vector<u32> named = {0x1Bu}; // DefaultAshPile1: what AttachAshPile leaves when it is not told
    const std::set<u32> table_types = {tag("ACTI"), tag("STAT"), tag("MSTT"), tag("FURN"), tag("FLOR"), tag("TREE"), tag("LIGH"), tag("CONT")};
    const std::set<u32> model_types = {tag("EXPL"), tag("HAZD"), tag("PROJ")}; // (items are all in the menus' pak)
    for (const auto &r : lo.records()) {
        if (lo.winner(r.form_id) != &r || r.deleted()) continue;
        esm::RecordData d;
        if (!lo.read(r, d)) continue;
        const bool list = r.type == tag("FLST");
        if (list || d.find(tag("VMAD")) || r.type == tag("QUST")) {
            std::vector<u32> forms;
            for (const auto &s : d.subs()) {
                if ((s.type == tag("LNAM") ? list : (s.type == tag("ALCO") || s.type == tag("ALFR"))) && s.size >= 4) { u32 v; std::memcpy(&v, s.data, 4); forms.push_back(v); }
                if (s.type != tag("VMAD")) continue;
                Forms f{Reader{s.data, s.size}, 0, 0, forms};
                if (!f.record(r.type == tag("QUST"))) pm.bad_vmad++;
            }
            for (u32 &v : forms) v = v ? lo.resolve(r.plugin, v) : 0;
            if (list) lists[r.form_id] = forms;
            else named.insert(named.end(), forms.begin(), forms.end());
        }
        if (table_types.count(r.type) || model_types.count(r.type)) {
            const std::string m = d.zstring(tag("MODL"));
            if (!m.empty()) bases[r.form_id] = {r.type, esm::normalize_asset_path(m, "meshes/")};
        }
    }
    std::set<u32> seen;
    std::map<u32, OskRecPlcm> rows;
    while (!named.empty()) {
        const u32 f = named.back();
        named.pop_back();
        if (!f || !seen.insert(f).second) continue;
        if (auto l = lists.find(f); l != lists.end()) named.insert(named.end(), l->second.begin(), l->second.end());
        const auto b = bases.find(f);
        if (b == bases.end()) { // a placed one a script may move to where its cell is not loaded: of what it is
            const esm::Record *w = lo.winner(f);
            esm::RecordData d;
            if (!w || w->deleted() || w->type != tag("REFR") || !lo.read(*w, d)) continue;
            if (const auto *s = d.find(tag("NAME")); s && s->size >= 4) {
                u32 v;
                std::memcpy(&v, s->data, 4);
                named.push_back(lo.resolve(w->plugin, v));
            }
        }
        if (b == bases.end()) continue;
        pm.models.insert(b->second.second);
        pm.bases++;
        if (!table_types.count(b->second.first)) continue;
        OskRecPlcm row{};
        const u64 key = osk_path_key(b->second.second.c_str());
        row.model_key_lo = (u32)key, row.model_key_hi = (u32)(key >> 32);
        row.type = b->second.first;
        rows[f] = row;
    }
    auto up = [](size_t v) { return (v + 15) & ~(size_t)15; };
    OskRecTableHeader h{};
    h.magic = OSK_RECORDS_MAGIC;
    h.version = OSK_RECORDS_VERSION;
    h.key_kind = OSK_REC_KEY_FORM_ID;
    h.rec_type = tag("PLCM");
    h.count = (u32)rows.size();
    h.row_size = sizeof(OskRecPlcm);
    h.keys_offset = (u32)up(sizeof h);
    h.rows_offset = (u32)up(h.keys_offset + rows.size() * 4);
    h.lists_offset = (u32)up(h.rows_offset + rows.size() * sizeof(OskRecPlcm));
    pm.table.assign(h.lists_offset, 0);
    std::memcpy(pm.table.data(), &h, sizeof h);
    size_t i = 0;
    for (const auto &kv : rows) {
        std::memcpy(pm.table.data() + h.keys_offset + i * 4, &kv.first, 4);
        std::memcpy(pm.table.data() + h.rows_offset + i * sizeof(OskRecPlcm), &kv.second, sizeof(OskRecPlcm));
        i++;
    }
    pm.key = osk_synth_key(OSK_ASSET_RECORDS, OSK_REC_KIND_TABLE, tag("PLCM"), 0);
    return pm;
}

}  // namespace osk
