// What the menus need from the plugins: the tables of ui_records.osk. See ui_records.h and osk/records_ui.h.
#include "ui_records.h"

#include "mesh.h"

#include <osk/hash.h>
#include <osk/records_ui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <strings.h>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace osk {
namespace uirec {

using esm::Record;
using esm::RecordData;
using esm::Subrecord;
using esm::tag;

namespace {

u32 rd32(const u8 *p) { u32 v; std::memcpy(&v, p, 4); return v; }
f32 rdf(const u8 *p) { f32 v; std::memcpy(&v, p, 4); return v; }
s16 rd16(const u8 *p) { s16 v; std::memcpy(&v, p, 2); return v; }
size_t up16(size_t v) { return (v + 15) & ~(size_t)15; }

thread_local std::vector<char> g_pool(1, 0);  // of the build in progress
thread_local std::unordered_map<std::string, u32> g_at;
u32 str(const std::string &s) {
    if (s.empty()) return 0;
    auto it = g_at.find(s);
    if (it != g_at.end()) return it->second;
    u32 off = (u32)g_pool.size();
    g_pool.insert(g_pool.end(), s.begin(), s.end());
    g_pool.push_back(0);
    return g_at[s] = off;
}

struct Table {
    u32 type;
    u32 row_size = 0;
    std::map<u32, std::vector<u8>> rows;
    std::vector<u32> lists;
    explicit Table(u32 t) : type(t) {}
    OskRecList list(const std::vector<u32> &v, u32 width) {
        OskRecList l{};
        if (v.empty()) return l;
        while (lists.size() % width) lists.push_back(0);
        l.first = (u32)(lists.size() / width);
        l.count = (u32)(v.size() / width);
        lists.insert(lists.end(), v.begin(), v.end());
        return l;
    }
    template <typename R> void add(u32 key, const R &r) {
        row_size = sizeof r;
        rows[key].assign((const u8 *)&r, (const u8 *)&r + sizeof r);
    }
    std::vector<u8> bytes() const {
        OskRecTableHeader h{};
        h.magic = OSK_RECORDS_MAGIC;
        h.version = OSK_RECORDS_VERSION;
        h.rec_type = type;
        h.count = (u32)rows.size();
        h.row_size = row_size;
        size_t off = sizeof h;
        h.keys_offset = (u32)off;
        h.rows_offset = (u32)(off = up16(off + rows.size() * 4));
        h.lists_offset = (u32)(off = up16(off + rows.size() * row_size));
        h.lists_count = (u32)lists.size();
        std::vector<u8> b(up16(off + lists.size() * 4), 0);
        std::memcpy(b.data(), &h, sizeof h);
        size_t i = 0;
        for (auto &r : rows) {
            std::memcpy(b.data() + h.keys_offset + i * 4, &r.first, 4);
            std::memcpy(b.data() + h.rows_offset + i * row_size, r.second.data(), row_size);
            i++;
        }
        if (!lists.empty()) std::memcpy(b.data() + h.lists_offset, lists.data(), lists.size() * 4);
        return b;
    }
};

/* A model's file as it was read, "" = no such file. */
struct Model {
    std::vector<u8> d;
    oska::NifFile nif;
    bool load(const oska::BsaSet &bsa, const std::string &path) {
        std::string err;
        oska::NifParseOptions po;
        po.skinned = true;
        return bsa.extract(path, d, &err) && oska::nif_parse(d.data(), d.size(), po, nif, err);
    }
};

/* Nothing of a FLOR is left once it is harvested. Its NiSwitchNode shows child 1 then (a nest without eggs, the stems of
   mushrooms; a coin purse has only an editor marker there), and without one the whole thing goes (hanging rabbits). */
bool harvested_gone(Model &m) {
    bool sw = false;
    for (size_t b = 0; b < m.nif.blocks.type_of.size(); b++) {
        if (m.nif.blocks.type((s32)b) != "NiSwitchNode" || m.nif.blocks.sizes[b] < 4) continue;
        const u32 one = 1; /* the index ends the block */
        std::memcpy(m.d.data() + m.nif.blocks.offs[b] + m.nif.blocks.sizes[b] - 4, &one, 4);
        sw = true;
    }
    if (!sw) return true;
    oska::NifFile after;
    std::string err;
    if (!oska::nif_parse(m.d.data(), m.d.size(), oska::NifParseOptions{}, after, err)) return false;
    return std::all_of(after.geoms.begin(), after.geoms.end(), [](const oska::NifGeom &g) { return g.editor_marker; });
}

/* Where a loading screen's camera (a NIF with one moving node) is at time t. */
bool camera_at(const Model &m, f32 t, f32 out[3]) {
    const oska::NifFile &nif = m.nif;
    for (size_t b = 0; b < nif.blocks.type_of.size(); b++) {
        if (nif.blocks.type((s32)b) != "NiTransformData") continue;
        const u8 *p = m.d.data() + nif.blocks.offs[b], *end = p + nif.blocks.sizes[b];
        if (end - p < 8) return false;
        const u32 rotations = rd32(p);
        p += 4;
        if (rotations) { /* about x, y, z; they hardly turn */
            if (rotations != 1 || rd32(p) != 4) return false;
            p += 4;
            for (int a = 0; a < 3 && end - p >= 8; a++) {
                const u32 n = rd32(p), kind = n ? rd32(p + 4) : 0;
                p += n ? 8 + n * (kind == 2 ? 16 : 8) : 4;
            }
        }
        if (end - p < 8 || rd32(p + 4) != 1) return false; /* linear keys: time, x, y, z */
        const u32 n = rd32(p);
        p += 8;
        if (!n || (size_t)(end - p) < (size_t)n * 16) return false;
        u32 k = 0;
        while (k + 1 < n && rdf(p + (k + 1) * 16) <= t) k++;
        for (int c = 0; c < 3; c++) out[c] = rdf(p + k * 16 + 4 + c * 4);
        return true;
    }
    return false;
}

/* How a model stands in the menus: its BSInvMarker, and its bound (the shapes' spheres, merged). */
void inv_marker(const Model &m, OskRecInvm &x) {
    const oska::NifFile &nif = m.nif;
    x.zoom = 1.f;
    for (size_t b = 0; b < nif.blocks.type_of.size(); b++) {
        if (nif.blocks.type((s32)b) != "BSInvMarker" || nif.blocks.sizes[b] < 14) continue;
        const u8 *p = m.d.data() + nif.blocks.offs[b] + 4; /* after the name */
        for (int k = 0; k < 3; k++) x.rot[k] = (u16)rd16(p + k * 2);
        x.zoom = rdf(p + 6);
        x.marker = 1;
        break;
    }
    for (const oska::NifGeom &g : nif.geoms) {
        if (g.editor_marker || g.emitter_mesh || g.bound[3] <= 0) continue;
        const f32 *s = g.bound;
        f32 *o = x.sphere;
        const f32 e[3] = {s[0] - o[0], s[1] - o[1], s[2] - o[2]}, dist = std::sqrt(e[0] * e[0] + e[1] * e[1] + e[2] * e[2]);
        if (o[3] <= 0 || dist + o[3] <= s[3]) std::copy(s, s + 4, o);
        else if (dist + s[3] > o[3]) {
            const f32 r = 0.5f * (dist + o[3] + s[3]), t = (r - o[3]) / dist;
            for (int k = 0; k < 3; k++) o[k] += e[k] * t;
            o[3] = r;
        }
    }
}

/* A weapon's scabbard: the submeshes made of the shapes in its "Scb" node subtree (the mesh builder keeps them apart
   from the blade, whose material they mostly share). */
u32 scabbard(const oska::NifFile &nif, const std::string &path) {
    if (std::none_of(nif.geoms.begin(), nif.geoms.end(),
                     [](const oska::NifGeom &g) { return g.scabbard; }))
        return 0;
    oska::MeshOptions mo;
    mo.lod_levels = 0;
    oska::MeshResult all;
    std::string err;
    if (!oska::build_mesh(nif, path, mo, all, err)) return 0;
    u32 hide = 0;
    for (size_t k = 0; k < all.sub_scabbard.size() && k < 32; k++)
        if (all.sub_scabbard[k]) hide |= 1u << k;
    return hide;
}

/* The submeshes that face the viewer: OskRecInvmFace words. */
std::vector<u32> facing(const oska::NifFile &nif, const std::string &path) {
    std::vector<u32> out;
    for (const oska::NifGeom &one : nif.geoms) {
        if (!one.billboard) continue;
        /* a shape alone tells which material it has */
        oska::MeshOptions mo;
        mo.lod_levels = 0;
        oska::MeshResult all, alone;
        oska::NifFile cut = nif;
        std::string err;
        cut.geoms.assign(1, one);
        if (!oska::build_mesh(nif, path, mo, all, err) || !oska::build_mesh(cut, path, mo, alone, err)) continue;
        const OskMeshHeader *h = (const OskMeshHeader *)all.payload.data(), *c = (const OskMeshHeader *)alone.payload.data();
        const OskSubmesh *sm = (const OskSubmesh *)(all.payload.data() + h->submesh_offset);
        const OskMaterial *ma = (const OskMaterial *)(all.payload.data() + h->material_offset);
        const OskMaterial *mb = (const OskMaterial *)(alone.payload.data() + c->material_offset);
        OskRecInvmFace f{};
        const f32 *m = one.billboard_xf; /* a turn and a place: its inverse */
        for (int i = 0; i < 3; i++)
            for (int k = 0; k < 3; k++) f.inv[i * 4 + k] = m[k * 4 + i], f.inv[i * 4 + 3] -= m[k * 4 + i] * m[k * 4 + 3];
        for (u32 k = 0; k < h->submesh_count; k++) {
            if (!(sm[k].flags & OSK_SUBMESH_BILLBOARD) || std::memcmp(mb, &ma[sm[k].material], sizeof *mb)) continue;
            bool had = false;
            for (size_t w = 0; w < out.size(); w += sizeof f / 4) had |= out[w] == k;
            if (had) continue;
            f.submesh = k;
            const u32 *u = (const u32 *)&f;
            out.insert(out.end(), u, u + sizeof f / 4);
        }
    }
    return out;
}

}  // namespace
void build(const esm::LoadOrder &lo, const esm::StringTables *st, oska::BsaSet &bsa, Result &out) {
    out = Result();
    g_pool.assign(1, 0);
    g_at.clear();
    auto text = [&](const Record &r, const Subrecord *s) -> u32 {
        if (!s) return 0;
        const esm::Plugin &p = *lo.plugins()[r.plugin];
        std::string t;
        if (!p.localized()) t = st ? st->inline_text(s->data, s->size) : std::string((const char *)s->data, strnlen((const char *)s->data, s->size));
        else if (st && s->size >= 4 && rd32(s->data)) st->find(p.name, rd32(s->data), t);
        return str(t);
    };
    auto form = [&](const Record &r, u32 local) { return local ? lo.resolve(r.plugin, local) : 0; };
    auto conds = [&](Table &t, const Record &r, const RecordData &d) {
        std::vector<u32> v;
        for (const Subrecord &s : d.subs()) {
            if (s.type != tag("CTDA") || s.size < 32) continue;
            u32 w[8];
            std::memcpy(w, s.data, 32);
            for (int k : {3, 4, 6}) /* parameters and the reference: the low 24 bits are forms of this load order's masters */
                if (w[k] >> 24 && w[k] != 0xFFFFFFFFu && lo.winner(form(r, w[k]))) w[k] = form(r, w[k]);
            v.insert(v.end(), w, w + 8);
        }
        return t.list(v, OSK_REC_COND_U32);
    };

    Table invm(tag("INVM"));
    std::map<std::string, OskRecInvm> models;
    u32 no_model = 0, bad_cameras = 0;
    /* place: the model whose marker and bound count, when it is another one */
    auto add_model = [&](u32 key, std::string path, std::string place = "") {
        if (path.empty() || invm.rows.count(key)) return;
        path = esm::normalize_asset_path(path, "meshes/");
        if (!place.empty()) place = esm::normalize_asset_path(place, "meshes/");
        auto it = models.find(path + "|" + place);
        if (it == models.end()) {
            OskRecInvm x{};
            Model m, at;
            if (!m.load(bsa, path)) no_model++;
            else {
                inv_marker(!place.empty() && at.load(bsa, place) ? at : m, x);
                x.hide = scabbard(m.nif, path);
                if (!strncasecmp(path.c_str(), "meshes/magic/", 13)) x.face = invm.list(facing(m.nif, path), sizeof(OskRecInvmFace) / 4);
                x.model_key = osk_path_key(path.c_str()), x.model = str(path);
            }
            it = models.emplace(path + "|" + place, x).first;
        }
        if (it->second.model_key) invm.add(key, it->second);
    };
    auto stat_model = [&](const Record &r, const Subrecord *s) -> std::string { /* of the STAT a subrecord names */
        RecordData m;
        const Record *b = s && s->size >= 4 ? lo.winner(form(r, rd32(s->data))) : nullptr;
        return b && lo.read(*b, m) ? std::string(m.zstring(tag("MODL"))) : std::string();
    };
    std::set<std::string> &books = out.books;   /* ...and the open books */
    std::set<std::string> &screens = out.screens; /* the loading screens' models */
    const u32 k_items[] = {tag("WEAP"), tag("ARMO"), tag("AMMO"), tag("ALCH"), tag("INGR"), tag("BOOK"),
                           tag("MISC"), tag("KEYM"), tag("SLGM"), tag("SCRL"), tag("LIGH")};

    Table mgtx(tag("MGTX")), perk(tag("PERK")), tree(tag("PTRE")), cobj(tag("COBJ")), lscr(tag("LSCR")), mesg(tag("MESG")), unam(tag("UNAM")), furn(tag("UFRN")), vend(tag("VEND")), lock(tag("ULCK")), own(tag("UOWN")), harvest(tag("UHRV")), ubok(tag("UBOK")), usnd(tag("USND")), given(tag("UALI"));
    RecordData d;
    std::map<u32, int> benches; // the keywords recipes are made at
    for (const Record &r : lo.records())
        if (r.type == tag("COBJ") && lo.winner(r.form_id) == &r && !r.deleted() && lo.read(r, d))
            if (const Subrecord *s = d.find(tag("BNAM")); s && s->size >= 4) benches[form(r, rd32(s->data))]++;
    for (const Record &r : lo.records()) {
        if (lo.winner(r.form_id) != &r || r.deleted()) continue;
        const u32 t = r.type;
        const bool item = std::find(std::begin(k_items), std::end(k_items), t) != std::end(k_items);
        if ((item || t == tag("SPEL") || t == tag("SHOU") || t == tag("MGEF")) && lo.read(r, d)) {
            /* a weapon stands in the menus as its first person model says */
            if (item) add_model(r.form_id, d.zstring(t == tag("ARMO") ? tag("MOD2") : tag("MODL")), t == tag("WEAP") ? stat_model(r, d.find(tag("WNAM"))) : "");
            if (const Subrecord *s = d.find(tag("MDOB")); s && s->size >= 4) /* the STAT a spell is shown by */
                add_model(form(r, rd32(s->data)), stat_model(r, s));
            if (item) {
                const Subrecord *up = d.find(tag("YNAM")), *down = d.find(tag("ZNAM"));
                OskRecUsnd x{up && up->size >= 4 ? form(r, rd32(up->data)) : 0, down && down->size >= 4 ? form(r, rd32(down->data)) : 0};
                if (x.up || x.down) usnd.add(r.form_id, x);
            }
            if (t == tag("BOOK"))
                if (const std::string m = stat_model(r, d.find(tag("INAM"))); !m.empty()) {
                    const std::string path = esm::normalize_asset_path(m, "meshes/");
                    OskRecUbok x{};
                    x.model_key = osk_path_key(path.c_str());
                    x.note = path.find("/note") != std::string::npos;
                    x.journal = path.find("/book01/") != std::string::npos;
                    ubok.add(r.form_id, x);
                    books.insert(path);
                }
        }
        if (t == tag("QUST") && lo.read(r, d)) {
            s64 alias = -1;
            for (const Subrecord &s : d.subs()) {
                if (s.type == tag("ALED")) alias = -1;
                else if ((s.type == tag("ALST") || s.type == tag("ALLS")) && s.size >= 4) alias = rd32(s.data);
                else if (s.type == tag("CNTO") && s.size >= 8 && alias >= 0)
                    given.add((u32)given.rows.size() + 1, OskRecAliasItem{r.form_id, (u32)alias, form(r, rd32(s.data)), rd32(s.data + 4)});
            }
            continue;
        }
        if (t != tag("MGEF") && t != tag("PERK") && t != tag("AVIF") && t != tag("COBJ") && t != tag("LSCR") && t != tag("MESG") && t != tag("CELL") && t != tag("WRLD") &&
            t != tag("DOOR") && t != tag("FURN") && t != tag("FACT") && t != tag("REFR") && t != tag("FLOR") && t != tag("TREE")) continue;
        if (!lo.read(r, d)) continue;
        if (t == tag("REFR") || t == tag("CELL")) {
            if (const Subrecord *s = d.find(tag("XOWN")); s && s->size >= 4) own.add(r.form_id, OskRecOwn{form(r, rd32(s->data))});
            if (const Subrecord *s = t == tag("REFR") ? d.find(tag("XLOC")) : nullptr; s && s->size >= 8)
                lock.add(r.form_id, OskRecLock{s->data[0], form(r, rd32(s->data + 4))});
            if (t == tag("REFR")) continue;
        }
        if (t == tag("MGEF")) {
            OskRecMgtx x{};
            x.desc = text(r, d.find(tag("DNAM")));
            if (x.desc) mgtx.add(r.form_id, x);
        } else if (t == tag("PERK")) {
            OskRecPerk x{};
            x.name = text(r, d.find(tag("FULL")));
            x.desc = text(r, d.find(tag("DESC")));
            if (const Subrecord *s = d.find(tag("DATA")); s && s->size >= 5) x.level = s->data[1], x.ranks = s->data[2], x.hidden = s->data[4];
            if (const Subrecord *s = d.find(tag("NNAM")); s && s->size >= 4) x.next = form(r, rd32(s->data));
            /* only the perk's own conditions: those before its first effect */
            std::vector<u32> v;
            for (const Subrecord &s : d.subs()) {
                if (s.type == tag("PRKE")) break;
                if (s.type != tag("CTDA") || s.size < 32) continue;
                u32 w[8];
                std::memcpy(w, s.data, 32);
                for (int k : {3, 4, 6})
                    if (w[k] >> 24 && w[k] != 0xFFFFFFFFu && lo.winner(form(r, w[k]))) w[k] = form(r, w[k]);
                v.insert(v.end(), w, w + 8);
            }
            x.conds = perk.list(v, OSK_REC_COND_U32);
            perk.add(r.form_id, x);
        } else if (t == tag("AVIF")) {
            OskRecTree x{};
            x.name = text(r, d.find(tag("FULL")));
            x.desc = text(r, d.find(tag("DESC")));
            std::vector<u32> nodes, links;
            u32 n[6] = {}, *cur = nullptr;
            std::vector<u32> to;
            auto flush = [&]() {
                if (!cur) return;
                nodes.insert(nodes.end(), n, n + 6);
                for (u32 k : to) links.push_back(n[0]), links.push_back(k);
                to.clear();
                cur = nullptr;
            };
            for (const Subrecord &s : d.subs()) {
                if (s.size < 4) continue;
                if (s.type == tag("PNAM")) {
                    flush();
                    std::memset(n, 0, sizeof n);
                    cur = n;
                    n[1] = form(r, rd32(s.data));
                } else if (!cur) continue;
                else if (s.type == tag("XNAM")) n[2] = rd32(s.data);
                else if (s.type == tag("YNAM")) n[3] = rd32(s.data);
                else if (s.type == tag("HNAM")) n[4] = rd32(s.data);
                else if (s.type == tag("VNAM")) n[5] = rd32(s.data);
                else if (s.type == tag("CNAM")) to.push_back(rd32(s.data));
                else if (s.type == tag("INAM")) n[0] = rd32(s.data);
            }
            flush();
            x.nodes = tree.list(nodes, 6);
            x.links = tree.list(links, 2);
            if (!nodes.empty()) tree.add(r.form_id, x);
        } else if (t == tag("COBJ")) {
            OskRecCobj x{};
            if (const Subrecord *s = d.find(tag("CNAM")); s && s->size >= 4) x.created = form(r, rd32(s->data));
            if (const Subrecord *s = d.find(tag("BNAM")); s && s->size >= 4) x.bench = form(r, rd32(s->data));
            if (const Subrecord *s = d.find(tag("NAM1")); s && s->size >= 2) x.count = (u32)rd16(s->data);
            std::vector<u32> v;
            for (const Subrecord &s : d.subs())
                if (s.type == tag("CNTO") && s.size >= 8) v.push_back(form(r, rd32(s.data))), v.push_back(rd32(s.data + 4));
            x.items = cobj.list(v, 2);
            x.conds = conds(cobj, r, d);
            if (x.created) cobj.add(r.form_id, x);
        } else if (t == tag("LSCR")) {
            OskRecLscr x{};
            x.text = text(r, d.find(tag("DESC")));
            x.scale = 1.f;
            if (const Subrecord *s = d.find(tag("SNAM")); s && s->size >= 4) x.scale = rdf(s->data);
            if (const Subrecord *s = d.find(tag("RNAM")); s && s->size >= 6) for (int k = 0; k < 3; k++) x.rot[k] = rd16(s->data + k * 2);
            if (const Subrecord *s = d.find(tag("ONAM")); s && s->size >= 4) for (int k = 0; k < 2; k++) x.yaw_range[k] = rd16(s->data + k * 2);
            if (const Subrecord *s = d.find(tag("XNAM")); s && s->size >= 12) for (int k = 0; k < 3; k++) x.offset[k] = rdf(s->data + k * 4);
            if (const Subrecord *s = d.find(tag("NNAM")); s && s->size >= 4) {
                RecordData m;
                const Record *b = lo.winner(form(r, rd32(s->data)));
                if (b && lo.read(*b, m)) {
                    std::string path = m.zstring(tag("MODL"));
                    if (!path.empty()) {
                        path = esm::normalize_asset_path(path, "meshes/");
                        x.model = str(path);
                        x.model_key = osk_path_key(path.c_str());
                        screens.insert(path);
                    }
                }
            }
            if (const std::string path = d.zstring(tag("MOD2")); !path.empty()) {
                Model cam;
                if (!cam.load(bsa, esm::normalize_asset_path(path, "meshes/")) || !camera_at(cam, 0, x.from) || !camera_at(cam, 30, x.to)) bad_cameras++;
            }
            x.conds = conds(lscr, r, d);
            lscr.add(r.form_id, x);
        } else if (t == tag("CELL") || t == tag("WRLD") || t == tag("DOOR") || t == tag("FURN")) {
            OskRecUnam x{text(r, d.find(tag("FULL")))};
            if (x.name) unam.add(r.form_id, x);
            if (t != tag("FURN")) continue;
            OskRecFurn f{};
            if (const Subrecord *s = d.find(tag("WBDT")); s && s->size >= 2) f.bench = s->data[0], f.skill = s->data[1];
            for (const Subrecord &s : d.subs())
                if (s.type == tag("FNPR") && s.size >= 2 && s.data[0] == 2) f.sleep = 1; // people lie in it
            if (const Subrecord *s = d.find(tag("KWDA")))
                for (u32 k = 0; k + 4 <= s->size; k += 4) {
                    u32 kw = form(r, rd32(s->data + k));
                    if (benches.count(kw)) f.keyword = kw;
                }
            if (f.bench || f.sleep || f.keyword) furn.add(r.form_id, f);
        } else if (t == tag("FLOR") || t == tag("TREE")) {
            const Subrecord *s = d.find(tag("PFIG"));
            if (!s || s->size < 4 || !rd32(s->data)) continue;
            OskRecHarvest h{form(r, rd32(s->data)), text(r, d.find(tag("RNAM"))), 0};
            Model m; /* a TREE (bushes, flowers) has no model for it and always keeps its leaves */
            if (t == tag("FLOR") && m.load(bsa, esm::normalize_asset_path(d.zstring(tag("MODL")), "meshes/")) && harvested_gone(m))
                h.flags |= OSK_HARVESTF_GONE;
            harvest.add(r.form_id, h);
            if (OskRecUnam x{text(r, d.find(tag("FULL")))}; x.name) unam.add(r.form_id, x);
        } else if (t == tag("FACT")) {
            OskRecVend x{};
            if (const Subrecord *s = d.find(tag("VENC")); s && s->size >= 4) {
                x.chest = form(r, rd32(s->data));
                RecordData m;
                const Record *b = lo.winner(x.chest);
                if (b && lo.read(*b, m))
                    if (const Subrecord *n = m.find(tag("NAME")); n && n->size >= 4) x.base = form(*b, rd32(n->data));
            }
            if (const Subrecord *s = d.find(tag("VEND")); s && s->size >= 4) x.list = form(r, rd32(s->data));
            if (const Subrecord *s = d.find(tag("VENV")); s && s->size >= 12) {
                x.from = (u16)(s->data[0] | s->data[1] << 8), x.to = (u16)(s->data[2] | s->data[3] << 8);
                x.only_stolen = s->data[8], x.not_list = s->data[9];
            }
            const Subrecord *s = d.find(tag("DATA"));
            if (s && s->size >= 4 && (rd32(s->data) & 0x4000)) vend.add(r.form_id, x);
        } else {
            OskRecMesg x{};
            x.title = text(r, d.find(tag("FULL")));
            x.text = text(r, d.find(tag("DESC")));
            if (const Subrecord *s = d.find(tag("DNAM")); s && s->size >= 4) x.flags = rd32(s->data);
            std::vector<u32> b;
            for (const Subrecord &s : d.subs())
                if (s.type == tag("ITXT")) b.push_back(text(r, &s));
            x.buttons = mesg.list(b, 1);
            mesg.add(r.form_id, x);
        }
    }

    for (Table *t : {&mgtx, &perk, &tree, &cobj, &lscr, &mesg, &unam, &furn, &vend, &lock, &own, &harvest, &ubok, &usnd, &given, &invm}) {
        out.tables.push_back({t->type, t->rows.size(), t->bytes()});
    }
    OskRecTableHeader h{};
    h.magic = OSK_RECORDS_MAGIC;
    h.version = OSK_RECORDS_VERSION;
    h.key_kind = 0xFFFF; /* a pool: no key column */
    h.rec_type = tag("STRU");
    h.count = (u32)g_pool.size();
    h.row_size = 1;
    h.rows_offset = sizeof h;
    std::vector<u8> b(sizeof h + g_pool.size());
    std::memcpy(b.data(), &h, sizeof h);
    std::memcpy(b.data() + sizeof h, g_pool.data(), g_pool.size());
    out.tables.push_back({h.rec_type, g_pool.size(), std::move(b)});
    for (auto &m : models) {
        out.scabbards += m.second.hide != 0;
        if (m.second.model_key) out.models.insert(m.first.substr(0, m.first.find('|')));
    }
    out.model_count = models.size();
    out.no_model = no_model;
    out.bad_cameras = bad_cameras;
}

}  // namespace uirec
}  // namespace osk
