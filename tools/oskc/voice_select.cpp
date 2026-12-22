// Voice selection (H3). See voice_select.h.
#include "voice_select.h"

#include "pak_read.h"

#include <osk/actors.h>
#include <osk/hash.h>
#include <osk/records.h>
#include <osk/records_dialogue.h>
#include <osk/records_quest.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <set>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

namespace oskaud {
namespace {

void appendf(std::string &s, const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    s += buf;
}

u64 table_key(u32 fourcc) { return osk_synth_key(OSK_ASSET_RECORDS, OSK_REC_KIND_TABLE, fourcc, 0); }

// One record table payload held in memory.
struct Table {
    std::vector<u8> bytes;
    bool ok() const { return bytes.size() >= sizeof(OskRecTableHeader); }
    const OskRecTableHeader *hdr() const { return (const OskRecTableHeader *)bytes.data(); }
    u32 count() const { return ok() ? hdr()->count : 0; }
    const void *find(u32 key) const { return ok() ? osk_rec_find(bytes.data(), key) : nullptr; }
    u32 key_at(u32 i) const { return ((const u32 *)(bytes.data() + hdr()->keys_offset))[i]; }
    const void *row_at(u32 i) const { return bytes.data() + hdr()->rows_offset + (size_t)i * hdr()->row_size; }
    const u32 *list(OskRecList l, u32 width) const { return osk_rec_list(bytes.data(), l, width); }
    const char *str(u32 off) const { // pools only
        return ok() && off < hdr()->count ? (const char *)bytes.data() + hdr()->rows_offset + off : "";
    }
};

bool load(const std::vector<oska::PakReader *> &paks, u32 fourcc, Table &t, bool required, std::string *err) {
    for (auto *p : paks)
        if (p && p->find(table_key(fourcc)) && p->read(table_key(fourcc), t.bytes, err)) return true;
    if (required && err) {
        char cc[5] = {(char)(fourcc & 0xff), (char)((fourcc >> 8) & 0xff), (char)((fourcc >> 16) & 0xff), (char)(fourcc >> 24), 0};
        *err = std::string("table ") + cc + " not found";
    }
    return !required;
}

struct Actor {
    u32 ref, base, npc;  // ACHR, its NAME, resolved NPC_
    u32 voice, race;     // traits (after templates)
    int sex;             // 0 male, 1 female, -1 unknown
};

enum Tri { F = 0, T = 1, U = 2 };

struct Selector {
    Table refl, npc, lvln, lctn, edhx, achr, npca, dial, info, vtyp, strd, cndp, qcnd, qust, edid, edst, scen;
    // (quest, alias id) -> the reference the alias is always filled with (forced ref / unique actor / external alias
    // resolved offline); aliases filled at runtime are absent
    std::map<std::pair<u32, u32>, u32> fixed_alias;
    // topic -> (quest, actor alias id) of every scene dialogue action that says it
    std::unordered_map<u32, std::vector<std::pair<u32, u32>>> scene_speakers;
    const OskRecCond *conds = nullptr;
    u32 ncond = 0;
    std::set<u32> loc_closure;   // slice locations + their ancestors: a slice actor can only be in one of these
    std::set<u32> worlds;        // worldspaces of the slice exteriors
    size_t loc_rejects = 0;
    bool whole = false;          // no slice: an actor can be anywhere

    const OskRecNpc *npc_row(u32 f) const { return (const OskRecNpc *)npc.find(f); }

    // Every NPC_ a base (NPC_ or LVLN, nested) can produce.
    void expand(u32 form, std::vector<u32> &out, int depth = 0) const {
        if (depth > 8 || !form) return;
        if (npc_row(form)) { out.push_back(form); return; }
        const OskRecLvl *l = (const OskRecLvl *)lvln.find(form);
        if (!l) return;
        const u32 *e = lvln.list(l->entries, 3);
        for (u32 i = 0; i < l->entries.count; i++) expand(e[i * 3 + 1], out, depth + 1);
    }
    // Traits NPC_s of an NPC_: follow TPLT while "use traits" (0x1) is set; LVLN templates fan out.
    void traits(u32 form, std::vector<u32> &out, int depth = 0) const {
        const OskRecNpc *n = npc_row(form);
        if (!n || depth > 8) return;
        if (!(n->template_flags & 0x1) || !n->template_form) { out.push_back(form); return; }
        std::vector<u32> t;
        expand(n->template_form, t);
        if (t.empty()) { out.push_back(form); return; }
        for (u32 f : t) traits(f, out, depth + 1);
    }

    Tri eval_one(const OskRecCond &c, const Actor &a, u32 quest) const {
        if (c.run_on != OSK_COND_RUN_SUBJECT || (c.flags & (OSK_COND_F_SWAP | OSK_COND_F_USE_GLOBAL))) return U;
        f32 v;
        switch (c.func) {
        case OSK_CF_GET_IS_ID:
            // not a person at all: a statue, a well, a door that speaks (talking activator), with whoever's voice
            if (whole && (!a.base || (!npc.find(c.param1) && !lvln.find(c.param1)))) return U;
            v = (f32)(a.base == c.param1 || a.npc == c.param1); break;
        case OSK_CF_GET_IS_REFERENCE:
            if (c.flags & OSK_COND_F_USE_ALIASES) return U;
            if (!a.ref || (whole && !achr.find(c.param1))) return U; // not placed (brought by a script or a list); a thing that speaks
            v = (f32)(a.ref == c.param1);
            break;
        case OSK_CF_GET_IS_SEX:
            if (a.sex < 0) return U;
            v = (f32)((u32)a.sex == c.param1);
            break;
        case OSK_CF_GET_IS_RACE:
            if (!a.race) return U;
            v = (f32)(a.race == c.param1);
            break;
        case OSK_CF_GET_IS_VOICE_TYPE:
            if (!vtyp.find(c.param1)) return U; // FLST of voice types: not converted, may pass
            v = (f32)(a.voice == c.param1);
            break;
        case OSK_CF_GET_IN_CURRENT_LOC:
        case OSK_CF_GET_IS_EDITOR_LOCATION:
            if (c.flags & OSK_COND_F_USE_ALIASES) return U;
            if (whole || loc_closure.count(c.param1) || !lctn.find(c.param1)) return U;
            v = 0; // a location outside the slice: a slice actor is not there
            break;
        case OSK_CF_GET_IS_ALIAS_REF: {
            auto it = fixed_alias.find({quest, c.param1});
            if (it == fixed_alias.end() || !a.ref) return U;
            v = (f32)(a.ref == it->second);
            break;
        }
        case OSK_CF_GET_IN_WORLDSPACE:
            if (whole || worlds.count(c.param1)) return U;
            v = 0;
            break;
        default: return U;
        }
        f32 w = c.value.f;
        bool r;
        switch (c.op) {
        case OSK_COND_EQ: r = v == w; break;
        case OSK_COND_NE: r = v != w; break;
        case OSK_COND_GT: r = v > w; break;
        case OSK_COND_GE: r = v >= w; break;
        case OSK_COND_LT: r = v < w; break;
        case OSK_COND_LE: r = v <= w; break;
        default: return U;
        }
        return r ? T : F;
    }
    // A scene line can only come from the scene actions' actor aliases: false when every one is a fixed other ref.
    bool scene_speaker_ok(const std::vector<std::pair<u32, u32>> &spk, const Actor &a) const {
        if (!a.ref) return true;
        for (const auto &qa : spk) {
            auto it = fixed_alias.find(qa);
            if (it == fixed_alias.end() || it->second == a.ref) return true;
        }
        return false;
    }
    // Skyrim's OR-before-AND grouping (same walk as osk_quest_cond_eval), three-valued.
    Tri eval(OskRecCondRef ref, const Actor &a, u32 quest) const {
        if (!ref.count) return T;
        if ((u64)ref.first + ref.count > ncond) return U;
        Tri all = T, group = F;
        bool in_group = false;
        for (u32 i = 0; i < ref.count; i++) {
            const OskRecCond &c = conds[ref.first + i];
            Tri r = eval_one(c, a, quest);
            group = in_group ? (group == T || r == T ? T : (group == U || r == U ? U : F)) : r;
            in_group = true;
            if (!(c.flags & OSK_COND_F_OR)) {
                if (group == F) return F;
                if (group == U) all = U;
                in_group = false;
            }
        }
        if (in_group) {
            if (group == F) return F;
            if (group == U) all = U;
        }
        return all;
    }
};

}  // namespace

bool select_slice_voices(const VoiceSelectConfig &cfg, VoiceSelectResult &out, std::string *err) {
    oska::PakReader rec, act;
    if (!rec.open(cfg.records, err)) return false;
    std::vector<oska::PakReader *> paks{&rec};
    if (!cfg.actor_records.empty()) {
        if (!act.open(cfg.actor_records, err)) return false;
        paks.insert(paks.begin(), &act); // actor tables: actor_records.osk is the source of truth
    }
    auto S = std::make_unique<Selector>();
    Selector &s = *S;
    s.whole = cfg.locations.empty();
    struct Need { u32 cc; Table *t; bool req; } need[] = {
        {OSK_FOURCC('R', 'E', 'F', 'L'), &s.refl, true},  {OSK_FOURCC('N', 'P', 'C', '_'), &s.npc, true},
        {OSK_FOURCC('L', 'V', 'L', 'N'), &s.lvln, false}, {OSK_FOURCC('L', 'C', 'T', 'N'), &s.lctn, true},
        {OSK_FOURCC('E', 'D', 'H', 'X'), &s.edhx, true},  {OSK_FOURCC('A', 'C', 'H', 'R'), &s.achr, true},
        {OSK_FOURCC('N', 'P', 'C', 'A'), &s.npca, false}, {OSK_FOURCC('D', 'I', 'A', 'L'), &s.dial, true},
        {OSK_FOURCC('I', 'N', 'F', 'O'), &s.info, true},  {OSK_FOURCC('V', 'T', 'Y', 'P'), &s.vtyp, true},
        {OSK_FOURCC('S', 'T', 'R', 'D'), &s.strd, true},  {OSK_FOURCC('C', 'N', 'D', 'P'), &s.cndp, true},
        {OSK_FOURCC('Q', 'C', 'N', 'D'), &s.qcnd, false},
        {OSK_FOURCC('E', 'D', 'I', 'D'), &s.edid, false}, {OSK_FOURCC('E', 'D', 'S', 'T'), &s.edst, false},
        {OSK_FOURCC('Q', 'U', 'S', 'T'), &s.qust, true},  {OSK_FOURCC('S', 'C', 'E', 'N'), &s.scen, false},
    };
    for (auto &n : need)
        if (!load(paks, n.cc, *n.t, n.req, err)) return false;
    s.conds = (const OskRecCond *)(s.cndp.bytes.data() + s.cndp.hdr()->rows_offset);
    size_t nfixed = 0, nscene = 0;
    for (u32 i = 0; i < s.qust.count(); i++) {
        const OskRecQust *q = (const OskRecQust *)s.qust.row_at(i);
        const OskRecQuestAlias *al = (const OskRecQuestAlias *)s.qust.list(q->aliases, 16);
        for (u32 k = 0; k < q->aliases.count; k++) {
            const OskRecQuestAlias &x = al[k];
            bool fixed = x.kind == OSK_QALIAS_REF && x.resolved &&
                         (x.fill == OSK_QFILL_FORCED_REF || x.fill == OSK_QFILL_UNIQUE_ACTOR || x.fill == OSK_QFILL_EXTERNAL);
            if (fixed) { s.fixed_alias[{s.qust.key_at(i), x.id}] = x.resolved; nfixed++; }
        }
    }
    for (u32 i = 0; i < s.scen.count(); i++) {
        const OskRecScen *sc = (const OskRecScen *)s.scen.row_at(i);
        const OskRecSceneAction *act = (const OskRecSceneAction *)s.scen.list(sc->actions, 8);
        for (u32 k = 0; k < sc->actions.count; k++)
            if (act[k].type == OSK_SCEN_ACT_DIALOGUE && act[k].topic && act[k].actor >= 0) {
                s.scene_speakers[act[k].topic].push_back({sc->quest, (u32)act[k].actor});
                nscene++;
            }
    }
    s.ncond = s.cndp.count();
    std::string &rep = out.report;

    // ---- slice locations: the roots and every LCTN whose parent chain reaches one ----
    std::set<u32> roots, locs;
    for (const auto &name : cfg.locations) {
        const u32 *f = (const u32 *)s.edhx.find(osk_rec_edid_hash(name.c_str()));
        if (f && s.lctn.find(*f)) roots.insert(*f);
        else appendf(rep, "warning: location %s not found\n", name.c_str());
    }
    for (u32 i = 0; i < s.lctn.count(); i++) {
        u32 f = s.lctn.key_at(i);
        for (int d = 0; f && d < 16; d++) {
            if (roots.count(f)) { locs.insert(s.lctn.key_at(i)); break; }
            const OskRecLctn *l = (const OskRecLctn *)s.lctn.find(f);
            f = l ? l->parent : 0;
        }
    }
    s.loc_closure = locs;
    for (u32 f : roots)
        for (int d = 0; f && d < 16; d++) {
            s.loc_closure.insert(f);
            const OskRecLctn *l = (const OskRecLctn *)s.lctn.find(f);
            f = l ? l->parent : 0;
        }
    for (const auto &g : cfg.regions) s.worlds.insert(g.world);
    // unique and location-ref actors of those locations, and the interior cells they are placed in
    std::set<u32> loc_actors, cells;
    for (u32 loc : locs) {
        const OskRecLctn *l = (const OskRecLctn *)s.lctn.find(loc);
        const u32 *u = s.lctn.list(l->uniques, 2);
        for (u32 i = 0; i < l->uniques.count; i++)
            if (u[i * 2 + 1]) loc_actors.insert(u[i * 2 + 1]);
        const u32 *r = s.lctn.list(l->refs, 2);
        for (u32 i = 0; i < l->refs.count; i++)
            if (s.achr.find(r[i * 2 + 1])) loc_actors.insert(r[i * 2 + 1]);
    }
    for (u32 a : loc_actors) {
        const OskRecActorRef *r = (const OskRecActorRef *)s.achr.find(a);
        if (r && !r->world && r->cell) cells.insert(r->cell);
    }

    // ---- slice actors ----
    std::vector<Actor> actors;
    size_t by_region = 0, by_cell = 0, by_loc = 0, no_voice = 0;
    for (u32 i = 0; i < s.achr.count(); i++) {
        u32 ref = s.achr.key_at(i);
        const OskRecActorRef *r = (const OskRecActorRef *)s.achr.row_at(i);
        bool in = s.whole;
        if (s.whole) {
        } else if (r->world) {
            for (const auto &g : cfg.regions)
                if (g.world == r->world && (g.x0 > g.x1 || (r->grid_x >= g.x0 && r->grid_x <= g.x1 && r->grid_y >= g.y0 && r->grid_y <= g.y1))) {
                    in = true;
                    by_region++;
                    break;
                }
        } else if (cells.count(r->cell)) {
            in = true;
            by_cell++;
        }
        if (!in && loc_actors.count(ref)) { in = true; by_loc++; }
        if (!in) continue;
        // the NPC_ the runtime uses: ACHR.npc (the actor module's LVLN pick) -> NPCA.traits_npc (osk_actors_traits_npc);
        // without an NPCA row, the NPC_ "use traits" walk (LVLN templates fan out: superset)
        std::vector<u32> tr;
        const OskRecNpcLook *look = r->npc ? (const OskRecNpcLook *)s.npca.find(r->npc) : nullptr;
        if (look && look->traits_npc) tr.push_back(look->traits_npc);
        else if (r->npc) s.traits(r->npc, tr);
        else { std::vector<u32> n; s.expand(r->base, n); for (u32 f : n) s.traits(f, tr); }
        if (s.whole && look && look->traits_npc && !s.npc_row(r->base)) // a levelled list: whoever it may give at another level
            { std::vector<u32> n; s.expand(r->base, n); for (u32 f : n) s.traits(f, tr); }
        std::set<u32> seen; // voice types of this ref
        bool any = false;
        for (u32 t : tr) {
            const OskRecNpc *tn = s.npc_row(t);
            if (!tn || !tn->voice || !seen.insert(tn->voice).second) continue;
            actors.push_back({ref, r->base, r->npc ? r->npc : t, tn->voice, tn->race, (int)(tn->acbs_flags & 1)});
            any = true;
        }
        if (!any) no_voice++;
    }
    if (s.whole) { // everybody, placed or not: those a script, an alias or a list puts into the world have no ACHR
        for (u32 i = 0; i < s.npc.count(); i++) {
            const u32 f = s.npc.key_at(i);
            std::vector<u32> tr;
            s.traits(f, tr);
            std::set<u32> seen;
            for (u32 t : tr) {
                const OskRecNpc *tn = s.npc_row(t);
                if (tn && tn->voice && seen.insert(tn->voice).second) actors.push_back({0, f, f, tn->voice, tn->race, (int)(tn->acbs_flags & 1)});
            }
        }
        // the voices no person has: Azura, the Augur of Dunlain, the Night Mother speak out of activators
        std::set<u32> owned;
        for (const auto &a : actors) owned.insert(a.voice);
        for (u32 i = 0; i < s.vtyp.count(); i++)
            if (!owned.count(s.vtyp.key_at(i))) actors.push_back({0, 0, 0, s.vtyp.key_at(i), 0, -1});
        // the same person many times over (guards, bandits) is one speaker; a placed one goes by its reference too
        std::set<std::tuple<u32, u32, u32, u32, u32, int>> had;
        std::vector<Actor> one;
        for (const auto &a : actors)
            if (had.insert({a.ref, a.base, a.npc, a.voice, a.race, a.sex}).second) one.push_back(a);
        actors.swap(one);
    }
    std::map<u32, size_t> per_voice;
    std::set<u32> actor_refs;
    for (const auto &a : actors) { per_voice[a.voice]++; if (a.ref) actor_refs.insert(a.ref); }
    appendf(rep, "aliases with a fixed fill: %zu; scene dialogue actions: %zu over %zu topics\n", nfixed, nscene,
            s.scene_speakers.size());
    if (s.whole) appendf(rep, "the whole game\n");
    else appendf(rep, "slice: %zu locations (%zu roots), %zu location actors, %zu interior cells\n", locs.size(), roots.size(),
            loc_actors.size(), cells.size());
    appendf(rep, "actors: %zu refs (%zu by exterior region, %zu by interior cell, %zu by location only), %zu without "
                 "a voice type; %zu (actor, voice type) variants\n",
            actor_refs.size(), by_region, by_cell, by_loc, no_voice, actors.size());
    appendf(rep, "voice types (%zu):", per_voice.size());
    for (const auto &kv : per_voice) {
        const OskRecVtyp *v = (const OskRecVtyp *)s.vtyp.find(kv.first);
        appendf(rep, " %s:%zu", v ? s.strd.str(v->edid) : "?", kv.second);
    }
    rep += "\n";

    // actors grouped by voice type (the expensive loop runs per voice type until one actor passes)
    std::map<u32, std::vector<const Actor *>> by_voice;
    for (const auto &a : actors) by_voice[a.voice].push_back(&a);
    size_t no_file = 0;

    // ---- lines ----
    std::map<std::string, std::string> paths; // path -> tag
    size_t infos_voiced = 0, infos_spoken = 0, pairs = 0, pairs_rejected = 0;
    for (u32 i = 0; i < s.info.count(); i++) {
        u32 form = s.info.key_at(i);
        const OskRecInfo *in = (const OskRecInfo *)s.info.row_at(i);
        if (!in->voice) continue;
        infos_voiced++;
        const char *stem = s.strd.str(in->voice);
        const char *colon = std::strchr(stem, ':');
        if (!colon) continue;
        const OskRecInfo *src = in;
        if (!in->responses.count && in->shared) {
            const OskRecInfo *sh = (const OskRecInfo *)s.info.find(in->shared);
            if (sh) src = sh;
        }
        if (!src->responses.count) continue;
        const OskRecDial *d = (const OskRecDial *)s.dial.find(in->topic);
        const u32 quest = d ? d->quest : 0;
        const OskRecQcnd *qc = quest && s.qcnd.ok() ? (const OskRecQcnd *)s.qcnd.find(quest) : nullptr;
        auto sit = s.scene_speakers.find(in->topic);
        const std::vector<std::pair<u32, u32>> *spk = sit == s.scene_speakers.end() ? nullptr : &sit->second;
        const OskRecInfoResponse *resp = (const OskRecInfoResponse *)s.info.list(src->responses, 4);
        std::string tag = "?";
        if (d) {
            const u32 *e = d->quest ? (const u32 *)s.edid.find(d->quest) : nullptr;
            char cc[5] = {(char)(d->subtype & 0xff), (char)((d->subtype >> 8) & 0xff), (char)((d->subtype >> 16) & 0xff),
                          (char)(d->subtype >> 24), 0};
            const OskRecQust *q = d->quest ? (const OskRecQust *)s.qust.find(d->quest) : nullptr;
            const char *start = !q ? "N" : (q->flags & OSK_QUST_F_START_GAME_ENABLED) ? "S" : q->event ? "E" : "O";
            tag = std::string(e ? s.edst.str(*e) : "-") + " " + cc + " " + start;
        }
        bool spoken = false;
        for (const auto &kv : by_voice) {
            pairs++;
            const OskRecVtyp *v = (const OskRecVtyp *)s.vtyp.find(kv.first);
            if (!v) continue;
            std::vector<std::string> files;
            for (u32 k = 0; k < src->responses.count; k++) {
                char path[512];
                std::snprintf(path, sizeof path, "sound/voice/%.*s/%s/%s_%u.fuz", (int)(colon - stem), stem, s.strd.str(v->edid),
                              colon + 1, (unsigned)resp[k].number);
                if (!cfg.exists || cfg.exists(path)) files.push_back(path);
                else no_file++;
            }
            if (files.empty()) continue; // never recorded in this voice
            bool ok = false;
            for (const Actor *a : kv.second) {
                if (in->speaker && a->base && a->base != in->speaker && a->npc != in->speaker) continue;
                if (spk && !s.scene_speaker_ok(*spk, *a)) continue;
                if (s.eval(in->cond, *a, quest) == F) continue;
                if (qc && s.eval(qc->dialogue, *a, quest) == F) continue;
                ok = true;
                break;
            }
            if (!ok) { pairs_rejected++; continue; }
            spoken = true;
            for (auto &f : files) paths.emplace(f, tag);
        }
        infos_spoken += spoken;
        (void)form;
    }
    appendf(rep, "lines: %zu voiced INFOs, %zu speakable by one of these voice types; (INFO, voice type) pairs %zu, rejected by "
                 "speaker-static conditions %zu; not in the archives %zu; files %zu\n",
            infos_voiced, infos_spoken, pairs, pairs_rejected, no_file, paths.size());
    for (const auto &kv : paths) {
        out.paths.push_back(kv.first);
        out.tags.push_back(kv.second);
    }
    return true;
}

}  // namespace oskaud
