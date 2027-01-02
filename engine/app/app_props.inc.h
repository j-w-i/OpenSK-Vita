/* Part of app.c (included once, there): the game's side of engine/world/world_prop.h. What scripts play on placed things
 * comes from the models' own clips (doors.osk, app/prop_clips.h), their collision follows them and carries or strikes who is
 * in the way, TranslateTo glides them, and a save remembers where all of it stood. */

#include "app/prop_clips.h"
#include "app/prop_graph.h"
#include "world/world_prop_claw.h"
#include "world/world_prop_havok.h"
#include "world/world_prop_break.h"
#include "world/world_prop_pad.h"
#include "world/world_prop_seen.h"
#include "world/world_prop_words.h"

/* ---- where a model's animation comes from */
#define PROP_CLIP_SLOTS 2048u /* bases with an answer (about 1300 have clips); a power of two */
static struct { struct { u32 base, size; void *mem; } e[PROP_CLIP_SLOTS]; u32 n; u8 *rows, *pool, *dmdl, *parts, *nodes, *graphs, *hangs; OskWorldPropAttach *hung; ptrdiff_t tracked; } s_clips;
static u32 prop_base_type(u32 base) { /* record type of a base, 0 = not known */
    const OskQuestSys *qs = osk_quest_app_sys();
    const OskQuestTables *q = qs && base ? osk_quest_tables(qs) : NULL;
    const u32 *v = q && q->fdir ? (const u32 *)osk_rec_find(q->fdir, base) : NULL;
    if (!v && q && q->btyp) v = (const u32 *)osk_rec_find(q->btyp, base); /* (doors, activators, furniture, movable statics) */
    return v ? *v : 0;
}
/* 'PCLP' and its names, whole (1.3 MB in all): game/rec_lookup.h takes 'PCLS' for a table with keys, and no file is to be
 * read when a lever is pulled. */
static u8 *prop_table(u32 type, u32 row_size) {
    OskPak *pak = NULL;
    const OskPakEntry *e = osk_assets_find(osk_synth_key(OSK_ASSET_RECORDS, OSK_REC_KIND_TABLE, type, 0), &pak);
    u8 *b = e && e->size >= sizeof(OskRecTableHeader) && e->size <= 8u << 20 ? (u8 *)malloc(e->size) : NULL;
    const OskRecTableHeader *h = (const OskRecTableHeader *)(const void *)b;
    if (!b) return NULL;
    if (osk_pak_read_sync(pak, e, 0, b, e->size) != (s64)e->size || h->magic != OSK_RECORDS_MAGIC || h->row_size != row_size ||
        (u64)h->rows_offset + (u64)h->count * row_size > e->size || (u64)h->lists_offset + (u64)h->lists_count * 4u > e->size ||
        (row_size > 1u && (u64)h->keys_offset + (u64)h->count * 4u > e->size)) {
        free(b);
        return NULL;
    }
    osk_mem_track(OSK_MEM_WORLD, (ptrdiff_t)e->size);
    s_clips.tracked += (ptrdiff_t)e->size;
    return b;
}
static void prop_hung_open(void) { /* 'XATR' of records.osk: what machines carry (some DLC dungeons) */
    u8 *t = prop_table(OSK_FOURCC('X', 'A', 'T', 'R'), 4u);
    const OskRecTableHeader *h = (const OskRecTableHeader *)(const void *)t;
    OskWorldPropAttach *a = t && h->count ? (OskWorldPropAttach *)malloc(h->count * sizeof *a) : NULL;
    for (u32 i = 0; a && i < h->count; i++)
        a[i].ref = ((const u32 *)(const void *)(t + h->keys_offset))[i], a[i].on = ((const u32 *)(const void *)(t + h->rows_offset))[i];
    if (a) OSK_LOGI("app: %u things hang on machines", (unsigned)h->count);
    osk_world_prop_set_attached(a, a ? h->count : 0);
    s_clips.hung = a;
    free(t); /* (what it counted for stays counted: the list is as large) */
}
static void prop_clips_open(void) { /* doors.osk is mounted */
    if (!s_clips.hung) prop_hung_open();
    if (!s_clips.dmdl) s_clips.dmdl = prop_table(OSK_FOURCC('D', 'M', 'D', 'L'), sizeof(OskRecList));
    if (!s_clips.nodes) s_clips.nodes = prop_table(OSK_FOURCC('P', 'N', 'O', 'D'), sizeof(OskRecList));
    if (!s_clips.graphs) s_clips.graphs = prop_table(OSK_FOURCC('P', 'G', 'R', 'F'), sizeof(OskRecList));
    if (!s_clips.parts) s_clips.parts = prop_table(OSK_FOURCC('P', 'H', 'V', 'C'), sizeof(OskRecList));
    if (!s_clips.hangs) s_clips.hangs = prop_table(OSK_FOURCC('N', 'O', 'D', 'E'), sizeof(OskRecList));
    if (s_clips.rows) return;
    s_clips.rows = prop_table(OSK_FOURCC('P', 'C', 'L', 'P'), sizeof(OskRecPropModel));
    s_clips.pool = s_clips.rows ? prop_table(OSK_FOURCC('P', 'C', 'L', 'S'), 1u) : NULL;
    if (!s_clips.pool) {
        free(s_clips.rows), s_clips.rows = NULL;
    } else OSK_LOGI("app: clips of %u placed things", (unsigned)((const OskRecTableHeader *)(const void *)s_clips.rows)->count);
}
/* The 'PCLP' row of a base, with what it points to. 0 = none (or doors.osk is from before it). */
static int prop_clip_src(u32 base, PropClipSrc *s) {
    memset(s, 0, sizeof *s);
    if (!s_clips.rows) return 0;
    const OskRecTableHeader *h = (const OskRecTableHeader *)(const void *)s_clips.rows, *ph = (const OskRecTableHeader *)(const void *)s_clips.pool;
    const u32 *key = (const u32 *)(const void *)(s_clips.rows + h->keys_offset);
    u32 lo = 0, hi = h->count;
    while (lo < hi) {
        const u32 mid = (lo + hi) / 2u;
        if (key[mid] < base) lo = mid + 1u;
        else hi = mid;
    }
    s->pool = (const char *)s_clips.pool + ph->rows_offset, s->pool_size = ph->count;
    s->lists = (const u32 *)(const void *)(s_clips.rows + h->lists_offset), s->list_count = h->lists_count;
    if (lo < h->count && key[lo] == base) s->model = (const OskRecPropModel *)(const void *)(s_clips.rows + h->rows_offset) + lo;
    return s->model != NULL;
}
/* Bases whose model changes when they break (world_prop_break.h): what is in the cells that have come in. */
static struct { struct { u32 base; s32 row; f32 radius; } base[32]; u32 nbase; } s_break_bases;
static void prop_break_base(u32 base, u64 mesh, f32 radius) {
    const int row = osk_prop_break_find(mesh);
    for (u32 i = 0; row >= 0 && i < s_break_bases.nbase; i++) if (s_break_bases.base[i].base == base) return;
    if (row < 0 || s_break_bases.nbase == OSK_ARRAY_COUNT(s_break_bases.base)) return;
    const u32 k = s_break_bases.nbase++;
    s_break_bases.base[k].base = base, s_break_bases.base[k].row = row, s_break_bases.base[k].radius = radius;
}
static int prop_break_row(u32 base, f32 *radius) {
    for (u32 i = 0; i < s_break_bases.nbase; i++) if (s_break_bases.base[i].base == base) { *radius = s_break_bases.base[i].radius; return s_break_bases.base[i].row; }
    return -1;
}
static void *prop_break_clips(void *own, u32 *n, u32 base) { /* its own sequences and the broken ones */
    f32 radius = 0.f;
    const int row = prop_break_row(base, &radius);
    u32 has = 0;
    for (u32 i = 0; row >= 0 && (u32)row + i < OSK_PROP_BREAKS; i++)
        if (kOskPropBreak[(u32)row + i].into && osk_assets_find(osk_prop_break_key(kOskPropBreak[(u32)row + i].into), NULL)) has |= 1u << i;
    const u32 size = osk_prop_break_build(own, row, has, radius, NULL, 0);
    void *mem = size ? malloc(size) : NULL;
    if (!mem) return own;
    osk_prop_break_build(own, row, has, radius, mem, size);
    free(own);
    *n = size;
    return mem;
}
/* The list of a base in one of the tables kept whole, `unit` u32 an entry. NULL = it has none. */
static const u32 *prop_list(const u8 *table, u32 base, u32 unit, u32 *count) {
    if (!table) return NULL;
    const OskRecTableHeader *h = (const OskRecTableHeader *)(const void *)table;
    const u32 *key = (const u32 *)(const void *)(table + h->keys_offset);
    u32 lo = 0, hi = h->count;
    while (lo < hi) {
        const u32 mid = (lo + hi) / 2u;
        if (key[mid] < base) lo = mid + 1u;
        else hi = mid;
    }
    if (lo == h->count || key[lo] != base) return NULL;
    const OskRecList l = ((const OskRecList *)(const void *)(table + h->rows_offset))[lo];
    if (!l.count || ((u64)l.first + l.count) * unit > h->lists_count) return NULL;
    *count = l.count;
    return (const u32 *)(const void *)(table + h->lists_offset) + (size_t)l.first * unit;
}
static int prop_graph_of(u32 base, PropGraph *g) {
    const OskRecTableHeader *ph = (const OskRecTableHeader *)(const void *)s_clips.pool;
    u32 n = 0;
    const u32 *l = ph ? prop_list(s_clips.graphs, base, 1u, &n) : NULL;
    return prop_graph_bind(g, l, n, ph ? (const char *)s_clips.pool + ph->rows_offset : NULL, ph ? ph->count : 0);
}
/* The payload of a model whose graph is all in the data (a DLC's): used as it is. NULL = not one of those. */
static const void *prop_own(u32 base, u32 *size) {
    u32 n = 0;
    const u32 *l = s_clips.parts ? prop_list(s_clips.parts, base, 1u, &n) : NULL;
    if (!l || n * 4u < sizeof(OskPropAnimHeader) || !(((const OskPropAnimHeader *)(const void *)l)->flags & OSK_PROP_ANIM_OWN)) return NULL;
    *size = n * 4u;
    return l;
}
/* ... where it is the clips of the NIF that are played: of a model in world_prop_havok.h they run beside the bones' ("Open" of
 * the lens in the Tower of Mzark is a clip of its bones, and brings its light with it). */
static int prop_graph_src(u32 base, PropGraph *g) {
    PropClipSrc s;
    u32 n;
    memset(g, 0, sizeof *g);
    return (prop_own(base, &n) || !(prop_clip_src(base, &s) && osk_prop_havok_find(prop_clip_str(&s, s.model->behavior)))) && prop_graph_of(base, g);
}
/* The clip a graph starts in, of a thing nobody sees yet: a word the Greybeards lay on the floor, Valthume's pool, Hermaeus
 * Mora's arms (engine/world fades these, world_prop_anim.c comes_and_goes). NULL = it is there from the start, as nearly
 * everything is. */
static const char *prop_graph_unseen(const PropGraph *g, u64 mesh) {
    const OskPropSeenModel *known = osk_prop_seen_model(mesh);
    if (known) return known->rest;
    const int at = prop_graph_at(g, NULL, NULL);
    int play = 0, away = 0;
    if (at < 0 || strcasecmp(g->pool + g->state[at].clip, "Wait")) return NULL;
    for (u32 i = 0; i < g->states; i++) play |= !strcasecmp(g->pool + g->state[i].clip, "Play"), away |= !strcasecmp(g->pool + g->state[i].clip, "Away");
    return play && away ? g->pool + g->state[at].clip : NULL;
}
/* What a graph moves only a piece of, or a clip bends: 'PHVC' has each part's way. */
static void *prop_havok_split(void *own, u32 *n, u32 base, const char *project) {
    u32 count = 0;
    const u32 *way = own ? prop_list(s_clips.parts, base, 1u, &count) : NULL, size = way ? osk_prop_havok_parts(own, way, count * 4u, NULL, 0) : 0;
    if (own && !size && project) osk_prop_havok_whole(own, project);
    void *mem = size ? malloc(size) : NULL;
    if (!mem) return own;
    osk_prop_havok_parts(own, way, count * 4u, mem, size);
    free(own);
    *n = size;
    return mem;
}
static const void *app_prop_clip(void *user, u64 mesh, u32 base, u32 *size) {
    (void)user;
    *size = 0;
    if (!base) return NULL;
    if (mesh) prop_break_base(base, mesh, 400.f);
    const void *own_graph = prop_own(base, size);
    if (own_graph) return own_graph;
    u32 h = (base * 2654435761u) >> 21;
    while (s_clips.e[h].base && s_clips.e[h].base != base) h = (h + 1u) & (PROP_CLIP_SLOTS - 1u);
    if (!s_clips.e[h].base) {
        static f32 key[OSK_DOOR_PARTS][OSK_DOOR_KEYS][7];
        OskRecDoorAnim door;
        PropClipSrc s;
        int has_door = ui_row("DRAN", base, &door, sizeof door) && door.parts && door.parts <= OSK_DOOR_PARTS && !(door.flags & OSK_DOORF_PIECES);
        for (u32 p = 0; has_door && p < door.parts; p++)
            has_door = osk_rec_lookup_list(ui_tab("DRAN"), (OskRecList){door.part[p].keys, OSK_DOOR_KEYS * 7}, 1, (u32 *)key[p], OSK_DOOR_KEYS * 7) == OSK_DOOR_KEYS * 7;
        const int row = prop_clip_src(base, &s);
        s.door = has_door ? &door : NULL, s.door_key = (const f32(*)[OSK_DOOR_KEYS][7])key;
        s.part = has_door || !row ? NULL : (const OskRecPropPart *)(const void *)prop_list(s_clips.nodes, base, OSK_PROP_PART_U32S, &s.parts);
        s.passable = has_door ? !(door.flags & OSK_DOORF_SCRIPTED) : prop_base_type(base) == OSK_FOURCC('D', 'O', 'O', 'R');
        s.cls = row ? prop_clip_class(&s) : OSK_PROP_AUTO;
        /* what only a Havok graph moves: its own motion (the NIF of one of them has clips too, of the dust it raises) */
        const char *project = row ? prop_clip_str(&s, s.model->behavior) : NULL;
        if (!row && !has_door) project = osk_prop_hang_project(mesh);
        if (project && strstr(project, "@hang/bones")) s.passable = 1;
        u32 n = !has_door || osk_prop_havok_over(project) ? osk_prop_havok_build(project, s.passable, NULL, 0) : 0;
        const int havok = n != 0;
        if (row && !n) n = prop_clip_build(&s, NULL, 0);
        const int own = n != 0;
        if (!n && has_door) n = osk_prop_anim_from_door(NULL, 0, &door, s.door_key);
        void *mem = n ? malloc(n) : NULL;
        if (n && !mem) return NULL; /* (asked again) */
        if (mem && (havok ? osk_prop_havok_build(project, s.passable, mem, n) : own ? prop_clip_build(&s, mem, n) : osk_prop_anim_from_door(mem, n, &door, s.door_key)) != n) free(mem), mem = NULL, n = 0;
        if (havok) mem = osk_prop_claw(mem, &n, project);
        if (havok || (own && row)) mem = prop_havok_split(mem, &n, base, havok ? project : NULL); /* (own: a skin its clips bend) */
        const u32 nw = !havok && mem ? osk_prop_words_build(mem, project, NULL, 0) : 0;
        void *words = nw ? malloc(nw) : NULL;
        if (words && osk_prop_words_build(mem, project, words, nw) == nw) free(mem), mem = words, n = nw;
        mem = prop_break_clips(mem, &n, base);
        if (s_clips.n >= PROP_CLIP_SLOTS * 7u / 8u) { free(mem); return NULL; }
        s_clips.e[h].base = base, s_clips.e[h].size = n, s_clips.e[h].mem = mem;
        s_clips.n++;
    }
    *size = s_clips.e[h].size;
    return s_clips.e[h].mem;
}
static void prop_clips_free(void) { /* after the world: what moves in a cell points into them */
    for (u32 i = 0; i < PROP_CLIP_SLOTS; i++) free(s_clips.e[i].mem);
    osk_world_prop_set_attached(NULL, 0), free(s_clips.hung);
    free(s_clips.rows), free(s_clips.pool), free(s_clips.dmdl), free(s_clips.parts), free(s_clips.nodes), free(s_clips.graphs), free(s_clips.hangs);
    osk_mem_track(OSK_MEM_WORLD, -s_clips.tracked);
    memset(&s_clips, 0, sizeof s_clips);
}
/* A model without clips that world_prop_havok.h does not know goes by what its behaviour file is called. */
static int app_prop_motion(void *user, const OskCellRef *ref, u64 mesh, OskPropMotion *m) {
    (void)user; (void)mesh;
    PropClipSrc s;
    if (!prop_clip_src(ref->base_form_id, &s)) return 0;
    const char *path = prop_clip_str(&s, s.model->behavior), *file = strrchr(path, '/');
    m->cls = (u8)osk_prop_class_of(file ? file + 1 : path);
    return m->cls != OSK_PROP_AUTO;
}
/* Things that break: which of the cells' can, and how each looks now. The stage is the quests' (hits, fire, DamageObject, a
 * save); a few are asked a frame. Two ways to look broken: the base's DEST stage models (DMDL, any base: dmdl = 1), or a
 * kOskPropBreak row of its model (world_prop_break.h: the few the records do not carry yet; row >= 0). */
static struct { struct { u32 ref, base, cell; s32 row, shown; u8 dmdl; } e[256]; u32 n, at; } s_breaks;
static struct { OskScriptNativeFn fn; void *user; } s_break_stage;
static const OskRecDest *prop_break_dest(u32 base) {
    OskQuestSys *qs = osk_quest_app_sys();
    return base && qs && osk_quest_tables(qs)->dest ? (const OskRecDest *)osk_rec_find(osk_quest_tables(qs)->dest, base) : NULL;
}
/* Looks up a base form's DMDL replacement model table (doors.osk 'DMDL') for stage `at` (or any stage if at < 0). */
static int prop_dmdl_find(u32 base, int at, OskRecDestModel *out) {
    if (!s_clips.dmdl || !base) return 0;
    const OskRecTableHeader *h = (const OskRecTableHeader *)(const void *)s_clips.dmdl;
    const u32 *key = (const u32 *)(const void *)(s_clips.dmdl + h->keys_offset);
    u32 lo = 0, hi = h->count;
    while (lo < hi) {
        const u32 mid = (lo + hi) / 2u;
        if (key[mid] < base) lo = mid + 1u;
        else hi = mid;
    }
    if (lo >= h->count || key[lo] != base) return 0;
    const OskRecList *lst = (const OskRecList *)(const void *)(s_clips.dmdl + h->rows_offset) + lo;
    const u32 *lists = (const u32 *)(const void *)(s_clips.dmdl + h->lists_offset);
    for (u32 k = 0; k < lst->count; k++) {
        const u64 off = ((u64)lst->first + (u64)k) * (u64)OSK_DEST_MODEL_U32S;
        if (off + (u64)OSK_DEST_MODEL_U32S > h->lists_count) break;
        OskRecDestModel m;
        memcpy(&m, lists + off, sizeof m);
        if (at < 0 || (int)m.stage == at) {
            if (out) *out = m;
            return 1;
        }
    }
    return 0;
}
static int prop_break_has_dmdl(u32 base) {
    return prop_dmdl_find(base, -1, NULL);
}
/* Shows the model of stage `at` on `ref` (-1: its own model again, ClearDestruction / Reset). 1 = the mesh was swapped; 0 = the
 * stage has no model of its own or the paks lack it (it keeps the one it has). */
static int prop_break_set_mesh(u32 ref, u32 base, int at) {
    if (at < 0) return osk_world_ref_restore_mesh(ref);
    OskRecDestModel m;
    if (!prop_dmdl_find(base, at, &m)) return 0;
    u64 key = ((u64)m.mesh[1] << 32) | (u64)m.mesh[0];
    /* An editor's marker is never seen: the Stalhrim that closes Gyldenhul Barrow is gone once it is hewn out. */
    if ((m.model_flags & OSK_DMDLF_MISSING) || m.sphere[3] <= 0.f || key == osk_path_key("meshes/markers/marker_linkmarker.nif")) key = 0;
    else if (key && !osk_assets_find(key, NULL)) return 0;
    const int solid = key && (m.model_flags & OSK_DMDLF_COLLISION) && !(m.flags & 0x06u); /* DSTD Disable/Destroy: passable */
    return osk_world_ref_set_mesh(ref, key, solid ? OSK_PROP_MESHF_SOLID : 0u);
}
static void prop_breaks_evict(u32 cell) {
    for (u32 i = s_breaks.n; i-- > 0;)
        if (s_breaks.e[i].cell == cell) s_breaks.e[i] = s_breaks.e[--s_breaks.n];
}
static void prop_breaks_scan_cell(u32 cell, const OskWorldCell *c) {
    u32 last_base = 0;
    int last_dmdl = 0;
    for (u32 i = 0; c && i < c->ref_count && s_breaks.n < OSK_ARRAY_COUNT(s_breaks.e); i++) {
        const OskCellRef *r = &c->refs[i];
        if (!r->base_form_id || !r->form_id) continue;
        int dmdl;
        if (r->base_form_id == last_base) dmdl = last_dmdl;
        else { last_base = r->base_form_id; last_dmdl = dmdl = prop_break_has_dmdl(r->base_form_id); }
        const int row = !dmdl && r->mesh_index < c->mesh_count ? osk_prop_break_find(c->mesh_keys[r->mesh_index]) : -1;
        if (row < 0 && !dmdl) continue;
        const u32 n = s_breaks.n++;
        if (row >= 0) prop_break_base(r->base_form_id, c->mesh_keys[r->mesh_index], 400.f);
        s_breaks.e[n].ref = r->form_id, s_breaks.e[n].base = r->base_form_id, s_breaks.e[n].cell = cell;
        s_breaks.e[n].row = row, s_breaks.e[n].shown = -1, s_breaks.e[n].dmdl = (u8)dmdl;
    }
}
static int prop_break_stage(u32 ref, u32 base) { /* its place among the base's stages, -1 = whole */
    OskQuestSys *qs = osk_quest_app_sys();
    const OskRecDest *d = prop_break_dest(base);
    OskScriptCall c;
    int at = -1;
    if (!d || !s_break_stage.fn) return -1;
    memset(&c, 0, sizeof c);
    c.vm = osk_quest_vm(qs), c.self = osk_script_obj(ref, 0), c.native_id = OSK_SCR_NONE;
    s_break_stage.fn(&c, s_break_stage.user);
    if (c.ret.type == OSK_SCR_T_INT && c.ret.v.i > 0 && c.ret.v.i <= d->n) at = c.ret.v.i - 1; /* (it says how many of them it has passed) */
    return at;
}
static int prop_broken(u32 ref) {
    for (u32 i = 0; i < s_breaks.n; i++) if (s_breaks.e[i].ref == ref) return s_breaks.e[i].shown >= 0;
    return 0;
}
/* An explosion strikes the things about it too (TESV.exe 0x7928d0: OnHit with the explosion as the weapon, and its damage by
 * how near they are): so a falling lamp lights the oil beneath it, a pool of oil the next, a ball of fire either. A frame later,
 * as what they do may be to go off themselves. */
static struct { struct { u32 expl, by; f32 at[3], radius, damage; } e[16]; u32 n; } s_blasts;
static f32 prop_blast_share(const f32 at[3], f32 radius, const f32 p[3]) {
    const f32 d[3] = {p[0] - at[0], p[1] - at[1], p[2] - at[2]};
    return 1.f - (d[0] * d[0] + d[1] * d[1] + d[2] * d[2]) / fmaxf(radius * radius, 1.f);
}
static void prop_blast(u32 expl, u32 by, const f32 at[3], f32 radius, f32 damage) {
    if (s_blasts.n >= OSK_ARRAY_COUNT(s_blasts.e) || radius <= 0.f) return;
    s_blasts.e[s_blasts.n].expl = expl, s_blasts.e[s_blasts.n].by = by, s_blasts.e[s_blasts.n].radius = radius, s_blasts.e[s_blasts.n].damage = damage;
    memcpy(s_blasts.e[s_blasts.n++].at, at, 12);
}
static void prop_blasts_strike(void) {
    OskQuestSys *qs = osk_quest_app_sys();
    const u32 n = s_blasts.n;
    for (u32 b = 0; qs && b < n; b++) {
        struct { u32 ref, base; f32 share; } hit[48];
        u32 hits = 0;
        for (u32 k = 0; k < SCOL_CELLS; k++) {
            const OskWorldCell *c = SC.cell[k].id ? SC.cell[k].c : NULL;
            for (u32 i = 0; c && i < c->ref_count && hits < OSK_ARRAY_COUNT(hit); i++) {
                const OskCellRef *r = &c->refs[i];
                f32 m[12], p[3] = {r->pos[0], r->pos[1], r->pos[2]};
                if (!r->form_id || !r->base_form_id || r->form_id == s_blasts.e[b].by || prop_blast_share(s_blasts.e[b].at, s_blasts.e[b].radius + 600.f, p) <= 0.f) continue;
                if (!osk_quest_hears_hit(qs, r->form_id, r->base_form_id) || app_thing_gone(r->form_id)) continue;
                if (app_phys_pose(r->form_id, m) || osk_world_ref_matrix(r->form_id, m)) p[0] = m[3], p[1] = m[7], p[2] = m[11];
                const f32 share = prop_blast_share(s_blasts.e[b].at, s_blasts.e[b].radius, p);
                if (share > 0.f) hit[hits].ref = r->form_id, hit[hits].base = r->base_form_id, hit[hits++].share = share;
            }
        }
        for (u32 i = 0; i < hits; i++) {
            osk_quest_hit_damage(qs, s_blasts.e[b].damage * hit[i].share);
            osk_quest_object_hit(qs, hit[i].ref, hit[i].base, s_blasts.e[b].by, s_blasts.e[b].expl, 0, 0);
        }
        osk_quest_hit_damage(qs, 0.f);
    }
    s_blasts.n -= n;
    memmove(s_blasts.e, s_blasts.e + n, s_blasts.n * sizeof s_blasts.e[0]);
}
/* An oil lamp that is struck comes down (its broken model is a Havok body) and bursts where it lies, as soon as its destruction
 * stage has run out. */
static void prop_lamp_falls(u32 ref, u32 base) {
    OskRecDestModel d;
    OskRayHit h;
    f32 m[12];
    if (!A.col || !prop_dmdl_find(base, 0, &d) || (((u64)d.mesh[1] << 32) | d.mesh[0]) != osk_path_key("meshes/traps/oiltrap/oiltrapdestroyed.nif") || !osk_world_ref_matrix(ref, m)) return;
    f32 from[3] = {m[3], m[7], m[11]};
    static const f32 down[3] = {0.f, 0.f, -1.f};
    for (int i = 0; i < 4; i++) { /* (its own shape, others that hang there) */
        if (!osk_collision_raycast(A.col, from, down, 4096.f, &h)) return;
        if (m[11] - h.point[2] > 40.f && hit_ref(&h, NULL) != ref) break;
        from[2] = h.point[2] - 2.f;
    }
    const f32 far = m[11] - h.point[2] - 14.f; /* (the pot's radius) */
    if (far <= 1.f) return;
    osk_world_ref_translate_to(ref, (f32[3]){m[3], m[7], m[11] - far}, NULL, sqrtf(far * 0.5f * 686.f), 0.f); /* (as long as the fall takes) */
}
static void prop_breaks_frame(void) {
    if (s_blasts.n) prop_blasts_strike();
    for (u32 k = 0; k < 4u && k < s_breaks.n; k++) {
        const u32 i = s_breaks.at++ % s_breaks.n;
        const int at = prop_break_stage(s_breaks.e[i].ref, s_breaks.e[i].base);
        if (s_breaks.e[i].dmdl) { /* the stage's own model (a stage without one keeps what is shown) */
            if (at != s_breaks.e[i].shown) prop_break_set_mesh(s_breaks.e[i].ref, s_breaks.e[i].base, at);
            if (at == 0 && s_breaks.e[i].shown < 0) prop_lamp_falls(s_breaks.e[i].ref, s_breaks.e[i].base);
            s_breaks.e[i].shown = at;
            continue;
        }
        const int now = osk_prop_break_at(s_breaks.e[i].row, at);
        if (now == s_breaks.e[i].shown) continue;
        s_breaks.e[i].shown = now;
        if (now < 0) { osk_world_prop_clear(s_breaks.e[i].ref); continue; } /* (ClearDestruction, Reset) */
        if (kOskPropBreak[now].stays && !osk_assets_find(osk_prop_break_key(kOskPropBreak[now].into), NULL)) continue;
        char seq[16];
        snprintf(seq, sizeof seq, OSK_PROP_BREAK_SEQ "%c", 'a' + now);
        osk_world_prop_play(s_breaks.e[i].ref, seq, NULL, 1.f, OSK_PROP_PLAYF_INSTANT);
    }
}
/* Things that a variable of their graph brings up (world_prop_seen.h, `blend`): what the scripts have set it to, a few a frame. */
static struct { struct { u32 ref, cell; } e[64]; u32 n, at; } s_blends;
static void prop_blend_see(u32 ref, int now) { osk_world_prop_show(ref, osk_quest_graph_variable(osk_quest_app_sys(), ref, "fToggleBlend"), now); }
static void prop_blends_evict(u32 cell) {
    for (u32 i = s_blends.n; i-- > 0;) if (s_blends.e[i].cell == cell) s_blends.e[i] = s_blends.e[--s_blends.n];
}
static void prop_blends_frame(void) {
    for (u32 k = 0; k < 4u && k < s_blends.n; k++) prop_blend_see(s_blends.e[s_blends.at++ % s_blends.n].ref, 0);
}
/* A thing goes from one destruction stage to the next: the explosion of each stage it passes (DSTD: the strips that fly off a torn
 * web and its sound, the blast of a gas or oil trap, the dust of a column). TESV.exe 0x449b40: at the model's blast nodes for that
 * stage (0x448b00), else somewhere in the lower half of its bounds. Its debris only one thing nobody placed has. */
static const struct { const char *model; u8 stage; f32 at[3]; } kBlastNode[] = { /* BSBlastNode of the vanilla models with explosions */
    {"meshes/furniture/fxspiderwebkitdoorspecial.nif", 1, {0.f, 13.6f, 99.9f}},
    {"meshes/furniture/fxspiderwebkitdoorspecial.nif", 1, {6.3f, 0.4f, 97.f}},
    {"meshes/furniture/fxspiderwebkitdoorspecial.nif", 2, {0.f, 20.3f, 99.9f}},
    {"meshes/effects/fxspiderwebhitstrip01.nif", 1, {-8.8f, 0.4f, 127.8f}},
    {"meshes/clutter/dwemer/tg01/tg01dwemerurn.nif", 1, {0.f, 0.f, 38.4f}},
    {"meshes/architecture/sovengarde/sovngardestatue01.nif", 1, {0.f, 0.f, 804.3f}},
    {"meshes/traps/oiltrappuddle01/oiltrappuddle01.nif", 2, {0.f, 0.f, 3.7f}},
    {"meshes/traps/oiltrappuddle01/oiltrappuddle01light.nif", 2, {0.f, 0.f, 3.7f}},
    {"meshes/effects/fxgastrap01.nif", 2, {0.f, 0.f, 0.f}},
};
static int script_explode(u32 expl, const f32 pos[3], u32 by);
static int prop_breaks_burst(u32 ref, u32 base, u32 from, u32 to) {
    const OskRecLookup *tab = ui_tab("DSTR");
    OskRecDstr d;
    OskRecDstrStage st[8];
    f32 m[12], mid[3] = {0.f, 0.f, 0.f}, r = 0.f;
    OskRecObnd b;
    u64 model = 0;
    int n = 0;
    if (!tab || !osk_rec_lookup_row(tab, base, &d, sizeof d) || !osk_world_ref_matrix(ref, m)) return 0;
    const u32 stages = osk_rec_lookup_list(tab, d.stages, sizeof st[0] / 4u, (u32 *)st, OSK_ARRAY_COUNT(st));
    if (ui_row("OBND", base, &b, sizeof b)) {
        for (int k = 0; k < 3; k++) mid[k] = 0.5f * (f32)(b.min[k] + b.max[k]), r += (f32)(b.max[k] - b.min[k]) * (f32)(b.max[k] - b.min[k]);
        r = 0.5f * sqrtf(r);
    }
    for (u32 k = 0; k < SCOL_CELLS && !model; k++) {
        const OskWorldCell *c = SC.cell[k].id ? SC.cell[k].c : NULL;
        for (u32 i = 0; c && i < c->ref_count && !model; i++)
            if (c->refs[i].form_id == ref && c->refs[i].mesh_index < c->mesh_count) model = c->mesh_keys[c->refs[i].mesh_index];
    }
    for (u32 i = from; i <= to && i < stages; i++) {
        if (!st[i].explosion) continue;
        int nodes = 0;
        for (u32 k = 0; k <= OSK_ARRAY_COUNT(kBlastNode); k++) {
            f32 o[3], at[3];
            if (k < OSK_ARRAY_COUNT(kBlastNode)) {
                if (st[i].model_damage_stage != kBlastNode[k].stage || model != osk_path_key(kBlastNode[k].model)) continue;
                memcpy(o, kBlastNode[k].at, 12), nodes++;
            } else if (nodes) break;
            else o[0] = mid[0] + r * mark_rand(-1.f, 1.f), o[1] = mid[1] + r * mark_rand(-1.f, 1.f), o[2] = mid[2] + r * mark_rand(-1.f, 0.f);
            for (int c = 0; c < 3; c++) at[c] = m[c * 4] * o[0] + m[c * 4 + 1] * o[1] + m[c * 4 + 2] * o[2] + m[c * 4 + 3];
            const int off = script_explode(st[i].explosion, at, ref);
#ifdef OSK_HOST
            if (getenv("OSK_QUEST_TRACE")) OSK_LOGI("TRACE %08X stage %u: explosion %08X at %.0f %.0f %.0f%s", (unsigned)ref, (unsigned)i, (unsigned)st[i].explosion, (double)at[0], (double)at[1], (double)at[2], off ? "" : " (none)");
#endif
            n += off;
        }
    }
    return n;
}
/* How a model stands before anything was played on it, when that is not how its NIF has it. */
static void prop_start_state(const OskWorldCell *c, u32 i);
static void prop_rests(const OskWorldCell *c) {
    const OskQuestSys *qs = osk_quest_app_sys();
    u32 size, last_base = 0;
    int last_has = 0, starts = 0;
    const char *unseen = NULL;
    const OskPropSeenModel *known = NULL;
    for (u32 i = 0; i < c->ref_count; i++) {
        const u32 base = c->refs[i].base_form_id;
        if (!base) continue;
        if (base != last_base) {
            PropClipSrc s;
            PropGraph g;
            last_base = base;
            last_has = prop_own(base, &size) ? 1 : prop_clip_src(base, &s) &&
                       osk_prop_havok_seq(osk_prop_havok_find(prop_clip_str(&s, s.model->behavior)), OSK_PROP_HAVOK_REST);
            const u64 mesh = c->refs[i].mesh_index < c->mesh_count ? c->mesh_keys[c->refs[i].mesh_index] : 0;
            unseen = prop_graph_src(base, &g) ? prop_graph_unseen(&g, mesh) : NULL;
            known = unseen ? osk_prop_seen_model(mesh) : NULL;
            starts = prop_clip_src(base, &s) && osk_prop_havok_seq(osk_prop_havok_find(prop_clip_str(&s, s.model->behavior)), "StartState02");
        }
        if (starts) prop_start_state(c, i);
        if (unseen) {
            OskWorldPropState st;
            if (!osk_world_prop_state(c->refs[i].form_id, &st)) osk_world_prop_play(c->refs[i].form_id, unseen, NULL, 1.f, OSK_PROP_PLAYF_INSTANT);
            if (known && known->blend && s_blends.n < OSK_ARRAY_COUNT(s_blends.e)) {
                s_blends.e[s_blends.n].ref = c->refs[i].form_id, s_blends.e[s_blends.n++].cell = c->id;
                prop_blend_see(c->refs[i].form_id, 1);
            }
            continue;
        }
        if (!last_has || (qs && osk_quest_door_open(qs, c->refs[i].form_id))) continue; /* (it stands open: swing_frame has it) */
        OskWorldPropState st;
        const void *mem = app_prop_clip(NULL, 0, base, &size);
        const OskPropAnimHeader *h = mem ? osk_prop_anim_bind(mem, size) : NULL;
        if (h && osk_prop_anim_find(h, OSK_PROP_HAVOK_REST) && !osk_world_prop_state(c->refs[i].form_id, &st))
            osk_world_prop_play(c->refs[i].form_id, OSK_PROP_HAVOK_REST, NULL, 1.f, OSK_PROP_PLAYF_INSTANT);
    }
}
/* Tripwires (asset/tripwire.h): whose script has gone off ("Active", then "DoNothing") is torn. It falls when that happens before
 * one's eyes, and lies there at once when the cell comes with it. The poses wait in memory while a wire is near. */
static struct { struct { u32 ref, cell; u8 pose, seen, floor; f32 t; } e[16]; u32 n, had; OskResMesh mesh[OSK_WIRE_FLOORS][OSK_WIRE_POSES]; } s_wires;
static void prop_wires_evict(u32 cell) {
    for (u32 i = s_wires.n; i-- > 0;)
        if (s_wires.e[i].cell == cell) s_wires.e[i] = s_wires.e[--s_wires.n];
}
static void prop_wires_scan_cell(u32 cell, const OskWorldCell *c) {
    for (u32 i = 0; c && i < c->ref_count && s_wires.n < OSK_ARRAY_COUNT(s_wires.e); i++) {
        const OskCellRef *r = &c->refs[i];
        if (!r->form_id || r->mesh_index >= c->mesh_count || c->mesh_keys[r->mesh_index] != osk_wire_mesh()) continue;
        memset(&s_wires.e[s_wires.n], 0, sizeof s_wires.e[0]);
        s_wires.e[s_wires.n].ref = r->form_id, s_wires.e[s_wires.n++].cell = cell;
    }
}
static u8 prop_wire_floor(u32 ref) { /* 1 + which of the floors is next to the one under its two halves, 0 = there is none (yet) */
    f32 m[12], deep = 0.f;
    u32 n = 0;
    if (!A.col || !osk_world_ref_matrix(ref, m)) return 0;
    for (int i = -1; i <= 1; i += 2) {
        static const f32 down[3] = {0.f, 0.f, -1.f};
        f32 at[3];
        OskRayHit h;
        osk_m34_point(m, (f32[3]){(f32)i * 45.f, 0.f, 12.f}, at);
        if (osk_collision_raycast(A.col, at, down, 60.f, &h)) deep += h.point[2] - m[11], n++;
    }
    if (!n) return 0;
    const f32 f = (osk_wire_floor(0) - deep / (f32)n) / (osk_wire_floor(0) - osk_wire_floor(1)) + .5f;
    return (u8)(1.f + (f < 0.f ? 0.f : f >= (f32)OSK_WIRE_FLOORS ? (f32)(OSK_WIRE_FLOORS - 1u) : f));
}
static void prop_wires_frame(f32 dt) {
    u32 use = 0;
    if (!s_wires.n && !s_wires.had) return;
    for (u32 i = 0; i < s_wires.n; i++) {
        if (!s_wires.e[i].floor) s_wires.e[i].floor = s_wires.e[i].t > 1.f ? 1 : prop_wire_floor(s_wires.e[i].ref);
        if (s_wires.e[i].floor) use |= 1u << (s_wires.e[i].floor - 1u);
    }
    for (u32 k = 0; use != s_wires.had && k < OSK_WIRE_FLOORS * OSK_WIRE_POSES; k++) {
        const u32 f = k / OSK_WIRE_POSES, p = k % OSK_WIRE_POSES;
        if (use >> f & 1u && !s_wires.mesh[f][p]) s_wires.mesh[f][p] = osk_res_mesh_acquire(osk_wire_key(f, p + 1u), 0.5f);
        else if (!(use >> f & 1u) && s_wires.mesh[f][p]) osk_res_release(s_wires.mesh[f][p]), s_wires.mesh[f][p] = 0;
    }
    s_wires.had = use;
    OskScriptVM *vm = s_wires.n ? osk_quest_app_vm() : NULL;
    if (!vm) return;
    const u32 active = osk_script_name(vm, "active"), done = osk_script_name(vm, "donothing");
    for (u32 i = 0; i < s_wires.n; i++) {
        const u32 ref = s_wires.e[i].ref;
        const int torn = osk_script_form_in_state(vm, ref, 0, done) || osk_script_form_in_state(vm, ref, 0, active);
        if (!torn) {
            if (s_wires.e[i].pose) osk_world_ref_restore_mesh(ref);
            s_wires.e[i].pose = 0, s_wires.e[i].t = 0.f, s_wires.e[i].seen = 1;
            continue;
        }
        if (s_wires.e[i].pose == OSK_WIRE_POSES) continue;
        s_wires.e[i].t += dt;
        u32 pose = s_wires.e[i].seen ? 1u + (u32)(s_wires.e[i].t / OSK_WIRE_STEP) : OSK_WIRE_POSES;
        if (pose > OSK_WIRE_POSES) pose = OSK_WIRE_POSES;
        if (pose == s_wires.e[i].pose || !s_wires.e[i].floor || !osk_res_mesh_gpu(s_wires.mesh[s_wires.e[i].floor - 1u][pose - 1u])) continue; /* (what is shown stays until it is there) */
        if (osk_world_ref_set_mesh(ref, osk_wire_key(s_wires.e[i].floor - 1u, pose), 0)) s_wires.e[i].pose = (u8)pose;
    }
}
static struct { u32 id[SCOL_CELLS]; const OskWorldCell *c[SCOL_CELLS]; } s_prop_scan;
static void prop_pads_evict(u32 cell);
static void prop_pads_scan_cell(u32 cell, const OskWorldCell *c);
/* Incrementally sync breaks, pads, and rest poses with arrived/unloaded cells: evictions are O(n), and during live
 * gameplay at most one newly arrived cell is scanned per frame (eliminates 15+ ms cart/exterior streaming spikes). */
static void prop_rests_frame(void) {
    if (!s_prop_came) return;
    for (u32 k = 0; k < SCOL_CELLS; k++) {
        if (s_prop_scan.id[k] && (SC.cell[k].id != s_prop_scan.id[k] || SC.cell[k].c != s_prop_scan.c[k])) {
            prop_breaks_evict(s_prop_scan.id[k]);
            prop_wires_evict(s_prop_scan.id[k]);
            prop_pads_evict(s_prop_scan.id[k]);
            prop_blends_evict(s_prop_scan.id[k]);
            s_prop_scan.id[k] = 0;
            s_prop_scan.c[k] = NULL;
        }
    }
    const int bulk = DR.phase != OSK_APP_TRANSITION_NONE;
    int more = 0;
    for (u32 k = 0; k < SCOL_CELLS; k++) {
        const u32 id = SC.cell[k].id;
        const OskWorldCell *c = id ? SC.cell[k].c : NULL;
        if (!c || (s_prop_scan.id[k] == id && s_prop_scan.c[k] == c)) continue;
        if (!bulk && more) return;
        s_prop_scan.id[k] = id;
        s_prop_scan.c[k] = c;
        prop_breaks_scan_cell(id, c);
        prop_wires_scan_cell(id, c);
        prop_pads_scan_cell(id, c);
        prop_rests(c);
        more = 1;
    }
    s_prop_came = 0;
}
/* Who is on which plate, wire or bear trap (world_prop_pad.h), and what lies on which pedestal. */
typedef struct PropPad { u32 ref, base, cell; const OskPropPad *pad; f32 m[12], at[3], reach; } PropPad;
static struct { PropPad e[256]; u32 n; struct { u32 pad, who; u8 thing, seen, hurts; } in[128]; u32 nin, at; } s_pads;
static u32 app_pick_kind(void *user, u32 base);
static int app_thing_gone(u32 ref); /* taken, or put away by a script (app.c) */
static void prop_pad_event(u32 ref, const char *event, u32 who) {
    OskQuestSys *qs = osk_quest_app_sys();
    OskScriptVM *vm = qs ? osk_quest_vm(qs) : NULL;
    const u32 name = vm ? osk_script_name(vm, event) : OSK_SCR_NONE;
    const OskScriptValue a = osk_script_obj(who, 0);
    if (name == OSK_SCR_NONE) return;
    const int fresh = osk_quest_vm_attach_on_demand(&(OskQuestVmUser){qs}, vm, ref, 0);
    if (fresh) osk_script_send_event(vm, osk_script_obj(ref, 0), name, &a, 1); /* (after its OnLoad: the state it goes to hears it) */
    else osk_script_send_event_handled(vm, osk_script_obj(ref, 0), name, &a, 1);
}
static int prop_pad_in(u32 pad, u32 who) {
    for (u32 i = 0; i < s_pads.nin; i++) if (s_pads.in[i].pad == pad && s_pads.in[i].who == who) return (int)i;
    return -1;
}
static void prop_pad_enter(u32 pad, u32 who, int thing, int says) {
    if (s_pads.nin == OSK_ARRAY_COUNT(s_pads.in)) return;
    s_pads.in[s_pads.nin].pad = pad, s_pads.in[s_pads.nin].who = who, s_pads.in[s_pads.nin].thing = (u8)thing, s_pads.in[s_pads.nin].seen = 1;
    s_pads.in[s_pads.nin].hurts = 0;
    s_pads.nin++;
    if (says) prop_pad_event(pad, "ontriggerenter", who);
}
static void prop_pads_evict(u32 cell) {
    for (u32 i = s_pads.n; i-- > 0;)
        if (s_pads.e[i].cell == cell) s_pads.e[i] = s_pads.e[--s_pads.n];
}
/* A thing hangs on this rack; 0 = the rack is not here (yet). */
static int prop_pad_hung(u32 rack, u32 who) {
    for (u32 i = 0; i < s_pads.n; i++)
        if (s_pads.e[i].ref == rack) {
            if (prop_pad_in(rack, who) < 0 && !app_thing_gone(who)) prop_pad_enter(rack, who, 1, 1);
            return 1;
        }
    return 0;
}
static const PropPad *prop_pad_add(u32 ref, u32 base, u32 cell, const OskPropPad *pad, const f32 m[12]) {
    PropPad *p = &s_pads.e[s_pads.n++];
    p->ref = ref, p->base = base, p->cell = cell, p->pad = pad;
    memcpy(p->m, m, sizeof p->m);
    f32 half = 0.f;
    const f32 mid[3] = {0.5f * (pad->min[0] + pad->max[0]), 0.5f * (pad->min[1] + pad->max[1]), 0.5f * (pad->min[2] + pad->max[2])};
    for (int a = 0; a < 3; a++) half += (pad->max[a] - mid[a]) * (pad->max[a] - mid[a]);
    osk_m34_point(p->m, mid, p->at);
    p->reach = sqrtf(half * (p->m[0] * p->m[0] + p->m[4] * p->m[4] + p->m[8] * p->m[8]));
    return p;
}
/* What a script put there (app_script_placed.inc.h): its own reference stands for its cell. */
static void prop_pad_placed(u32 ref, u32 base, u64 model, const f32 m[12], int here) {
    const OskPropPad *pad = osk_prop_pad_find(model);
    if (!pad) return;
    prop_pads_evict(ref);
    if (here && s_pads.n < OSK_ARRAY_COUNT(s_pads.e)) prop_pad_add(ref, base, ref, pad, m);
}
static void prop_pads_scan_cell(u32 cell, const OskWorldCell *c) {
    int racks = 0;
    for (u32 i = 0; c && i < c->ref_count && s_pads.n < OSK_ARRAY_COUNT(s_pads.e); i++) {
        const OskCellRef *r = &c->refs[i];
        const OskPropPad *pad = r->base_form_id && r->form_id && r->mesh_index < c->mesh_count ? osk_prop_pad_find(c->mesh_keys[r->mesh_index]) : NULL;
        if (!pad) continue;
        const PropPad *p = prop_pad_add(r->form_id, r->base_form_id, cell, pad, r->world);
        for (u32 j = 0; pad->kind == OSK_PROP_PAD_THINGS && j < c->ref_count; j++) {
            const OskCellRef *t = &c->refs[j];
            if (!t->base_form_id || app_pick_kind(NULL, t->base_form_id) != OSK_PICK_ITEM) continue;
            const f32 o[3] = {t->pos[0], t->pos[1], t->pos[2] - 8.f};
            if (osk_prop_pad_holds(pad, p->m, o, 8.f, 16.f) && prop_pad_in(p->ref, t->form_id) < 0 && !app_thing_gone(t->form_id)) prop_pad_enter(p->ref, t->form_id, 1, 1);
        }
        racks |= pad->kind == OSK_PROP_PAD_RACK;
    }
    for (u32 j = 0; racks && j < c->ref_count; j++) { /* the weapons that lay there from the start, and which their racks have hung up */
        const OskCellRef *t = &c->refs[j];
        const u32 on = t->base_form_id && app_pick_kind(NULL, t->base_form_id) == OSK_PICK_ITEM ? osk_quest_ref_hung(osk_quest_app_sys(), t->form_id) : 0;
        if (on) prop_pad_hung(on, t->form_id);
    }
}
/* A trap's plate or wire on the next `far` units that way (the test player walks round it, as anybody does who has seen one). */
static int prop_trap_ahead(const f32 at[3], f32 yaw, f32 far) {
    for (u32 i = 0; i < s_pads.n; i++) {
        const PropPad *p = &s_pads.e[i];
        const f32 dx = p->at[0] - at[0], dy = p->at[1] - at[1], r = p->reach + far + 30.f;
        if (strncmp(p->pad->model, "traps/", 6) || p->pad->kind == OSK_PROP_PAD_THINGS || p->pad->kind == OSK_PROP_PAD_FLAMES || dx * dx + dy * dy > r * r || app_thing_gone(p->ref)) continue;
        for (f32 d = 16.f; d <= far; d += 16.f) {
            const f32 feet[3] = {at[0] + sinf(yaw) * d, at[1] + cosf(yaw) * d, at[2] - 24.f};
            if (osk_prop_pad_holds(p->pad, p->m, feet, 26.f, 48.f)) return 1;
        }
    }
    return 0;
}
/* The spikes and the flames: the first touch and what follows it, as a Havok contact says both. Of the spikes only who comes down on them
 * is told of (HazardBase looks at how fast), three times a fall: in the game a fall costs that, and standing among them nothing. */
static void prop_pad_hurts(const PropPad *p, u32 who, const f32 feet[3], const f32 vel[3]) {
    const int spikes = p->pad->kind == OSK_PROP_PAD_SPIKES, falls = !spikes || fabsf(vel[2]) >= 1.f;
    int at = prop_pad_in(p->ref, who);
    if (at < 0) {
        prop_pad_enter(p->ref, who, 0, 0);
        if ((at = prop_pad_in(p->ref, who)) < 0) return;
    }
    s_pads.in[at].seen = 1;
    if (falls && !s_pads.in[at].hurts) {
        osk_quest_trap_hit(osk_quest_app_sys(), p->ref, p->base, who, OSK_QTRAP_START, vel, feet, 0);
        if (spikes) osk_quest_trap_hit(osk_quest_app_sys(), p->ref, p->base, who, OSK_QTRAP_STAY, vel, feet, 0);
    }
    s_pads.in[at].hurts = (u8)falls;
}
static void prop_pads_body(u32 who, const f32 feet[3], f32 radius, f32 height, const f32 vel[3]) {
    for (u32 i = 0; i < s_pads.n; i++) {
        const PropPad *p = &s_pads.e[i];
        const f32 dx = feet[0] - p->at[0], dy = feet[1] - p->at[1], r = p->reach + radius;
        if (p->pad->kind == OSK_PROP_PAD_RACK || dx * dx + dy * dy > r * r || p->at[2] > feet[2] + height + p->reach || p->at[2] < feet[2] - p->reach) continue;
        if (!osk_prop_pad_holds(p->pad, p->m, feet, radius, height)) continue;
        if (p->pad->kind == OSK_PROP_PAD_FLAMES) {
            OskWorldPropState st;
            int in = 0;
            if (!osk_world_prop_state(p->ref, &st) || strcasecmp(st.anim, "Trans01") || st.duration <= 0.f) continue;
            for (u32 a = 0; a < 4u && !in; a++) in = osk_prop_pad_flame(p->m, st.time / st.duration, a, feet, radius, height);
            if (!in) continue;
        }
        if (p->pad->kind >= OSK_PROP_PAD_SPIKES) {
            if (!app_thing_gone(p->ref)) prop_pad_hurts(p, who, feet, vel);
            continue;
        }
        const int at = prop_pad_in(p->ref, who);
        if (at >= 0) s_pads.in[at].seen = 1;
        else if (!app_thing_gone(p->ref)) prop_pad_enter(p->ref, who, 0, 1);
    }
}
static void prop_pads_frame(void) {
    if (DR.phase != OSK_APP_TRANSITION_NONE || app_paused() || (!s_pads.n && !s_pads.nin)) return;
    const u32 turn = s_pads.at++;
    for (u32 i = 0; i < s_pads.nin; i++) if (!s_pads.in[i].thing) s_pads.in[i].seen = 0;
    const OskGameSettings *gs = A.player.settings;
    if (A.camera.mode != OSK_CAMERA_FREE && !(CB.ok && CB.pc.dead))
        prop_pads_body(0x14u, A.player.pos, gs ? gs->radius : 22.f, (gs ? gs->height : 128.f) * (A.player.height_scale > 0.f ? A.player.height_scale : 1.f), (const f32[3]){A.player.vel[0], A.player.vel[1], A.player.grounded ? 0.f : A.player.vel[2]});
    for (u32 i = 0; i < CB.cap_n; i++) {
        const OskCombatant *cb = osk_combatant_get(CB.cap_ref[i]);
        if (!cb || !(cb->flags & OSK_CBT_F_DEAD)) prop_pads_body(CB.cap_ref[i], CB.caps[i].feet, CB.caps[i].radius, CB.caps[i].height, (const f32[3]){0.f, 0.f, 0.f});
    }
    for (u32 i = s_pads.nin; i-- > 0;) {
        u32 at = 0;
        while (at < s_pads.n && s_pads.e[at].ref != s_pads.in[i].pad) at++;
        const int here = at < s_pads.n; /* (its cell went: nobody steps off) */
        if (here && s_pads.in[i].thing && ((turn + i) % 8u || !app_thing_gone(s_pads.in[i].who))) continue;
        if (here && s_pads.in[i].seen && !s_pads.in[i].thing) {
            OskWorldPropState st; /* (half shut: the script has got as far as to let it bite) */
            if (s_pads.e[at].pad->kind == OSK_PROP_PAD_JAWS && osk_world_prop_state(s_pads.in[i].pad, &st) && st.animating && st.time >= 0.5f * st.duration && !strcasecmp(st.anim, "Trigger01"))
{
                /* each time the blow's beginning: a script that is late with it in a crowded cell has not heard the first one,
                 * and one that has been struck by it hears no second (TrapHitBase leaves CanHit first of all) */
                if (turn % 3u == 0) osk_quest_trap_hit(osk_quest_app_sys(), s_pads.in[i].pad, s_pads.e[at].base, s_pads.in[i].who, OSK_QTRAP_START, (const f32[3]){0.f, 0.f, 1.f}, s_pads.e[at].at, 0);
            }
            /* still in it: twice a second, as the quests' own volumes say it (gas harms by that) */
            if ((turn + 11u * i) % 30u == 0 && s_pads.e[at].pad->kind < OSK_PROP_PAD_SPIKES) prop_pad_event(s_pads.in[i].pad, "ontrigger", s_pads.in[i].who);
            continue;
        }
        const u32 pad = s_pads.in[i].pad, who = s_pads.in[i].who;
        s_pads.in[i] = s_pads.in[--s_pads.nin];
        if (here && s_pads.e[at].pad->kind >= OSK_PROP_PAD_SPIKES) osk_quest_trap_hit(osk_quest_app_sys(), pad, s_pads.e[at].base, who, OSK_QTRAP_STOP, NULL, NULL, 0);
        else if (here) prop_pad_event(pad, "ontriggerleave", who);
    }
}
static struct { OskScriptNativeFn fn; void *user; } s_trig_count;
static int trig_count_native(OskScriptCall *c, void *user);
/* The scripts of what can move are there from when it comes in, as in the game: one that the quests make only when the thing
 * is first touched still has its OnLoad to run (default2StateActivator puts the gate where it starts), which then shuts
 * again what the touch has just opened. So for gates and the like, for what is stepped on, and for what swings by itself from
 * the start; the rest has time for its scripts when it is first used, and each of these takes a row of the quests' for good. A few a frame; those that are there already cost a look in a table. */
#define PROP_WAKE_REFS 256u
#define PROP_WAKE_NEW 4u
static void prop_wake_frame(void) {
    static struct { u32 cell, ref; s32 gx, gy; int on; } w;
    OskQuestSys *qs = osk_quest_app_sys();
    const s32 gx = DR.interior ? 0 : (s32)floorf(A.player.pos[0] / 4096.f), gy = DR.interior ? 0 : (s32)floorf(A.player.pos[1] / 4096.f);
    if (s_wake_came || gx != w.gx || gy != w.gy) s_wake_came = 0, w.cell = w.ref = 0, w.gx = gx, w.gy = gy, w.on = 1;
    if (!qs || !w.on || DR.phase != OSK_APP_TRANSITION_NONE) return;
    const void *bind = osk_quest_bindings(qs);
    if (!bind) return;
    u32 made = 0;
    for (u32 left = PROP_WAKE_REFS; left && made < PROP_WAKE_NEW; left--) {
        const OskWorldCell *c = w.cell < SCOL_CELLS && SC.cell[w.cell].id ? SC.cell[w.cell].c : NULL;
        if (!c || w.ref >= c->ref_count) {
            w.ref = 0;
            if (++w.cell >= SCOL_CELLS) { w.on = 0; return; }
            continue;
        }
        const OskCellRef *r = &c->refs[w.ref++];
        OskRecDoorAnim a;
        PropClipSrc s;
        if (!r->base_form_id || !r->form_id) continue;
        if (DR.interior ? !c->interior || c->form_id != DR.interior_cell : c->interior || abs((s32)floorf(r->pos[0] / 4096.f) - gx) > 1 || abs((s32)floorf(r->pos[1] / 4096.f) - gy) > 1) continue;
        const u64 mesh = r->mesh_index < c->mesh_count ? c->mesh_keys[r->mesh_index] : 0;
        const int gate = ui_row("DRAN", r->base_form_id, &a, sizeof a) != 0;
        if (gate ? !(a.flags & OSK_DOORF_SCRIPTED) : !osk_prop_pad_find(mesh) &&
            !(prop_clip_src(r->base_form_id, &s) && osk_prop_havok_loops(osk_prop_havok_find(prop_clip_str(&s, s.model->behavior))))) continue;
        /* (asked for a thing without scripts, the quests keep a row for it for good, and their table of those is not large) */
        if (!osk_script_bindings_find(bind, r->base_form_id) && !osk_script_bindings_find(bind, r->form_id)) continue;
        made += osk_quest_vm_attach_on_demand(&(OskQuestVmUser){qs}, osk_quest_vm(qs), r->form_id, 0) != 0;
    }
}
/* The lid of a chest, the drawer of a dresser: "Open" as one searches it, "Close" when its screen is gone, each with its sound.
 * 1 = it moves. */
static int prop_lid(u32 ref, u32 base, int open) {
    u32 snd[2] = {0, 0};
    f32 m[12];
    const OskSoundDesc *sd = ui_row("CSND", base, snd, sizeof snd) && snd[!open] ? osk_audio_find_desc(snd[!open]) : NULL;
    if (sd && osk_world_ref_matrix(ref, m)) osk_audio_play_desc_once(sd, (f32[3]){m[3], m[7], m[11]}, 1.f);
    return osk_world_prop_play(ref, open ? "Open" : "Close", NULL, 1.f, 0) == OSK_PROP_PLAY_TRACK;
}
static int prop_anim_play(u32 ref, f32 known, const char *s);
/* An activator with "Open" and "Close" that is used: 1 = it goes. One that still moves does not hear of it (a "Close" that loops
 * holds the crystals of Kilkreath up for good). */
static int prop_opens(u32 ref, int open) {
    const u32 base = osk_quest_ref_base(osk_quest_app_sys(), ref);
    PropClipSrc s;
    PropGraph g;
    OskWorldPropState st;
    if (!prop_clip_src(base, &s) || !s.model || s.model->behavior || prop_graph_src(base, &g)) return 0;
    const OskRecPropClip *c = (const OskRecPropClip *)prop_clip_list(&s, s.model->clips, s.model->clip_count, sizeof *c);
    if (!c || !prop_clip_named(c, s.model->clip_count, &s, "Open") || !prop_clip_named(c, s.model->clip_count, &s, "Close")) return 0;
    if (osk_world_prop_state(ref, &st) && st.animating && (!strcasecmp(st.anim, "Open") || !strcasecmp(st.anim, "Close"))) return 0;
    return prop_anim_play(ref, 0.f, open ? "Open" : "Close") > 0;
}
/* A lever one leans on or a chain one pulls (furniture) goes as it is used; the graph of whoever uses it would say so. */
static void prop_used(u32 ref) {
    static const char *const push = "LeverPushStart";
    OskWorldPropState st;
    if (osk_world_prop_state(ref, &st) && st.animating) return;
    const OskWorldCell *cells[64];
    const u32 nc = osk_world_ready_cells(cells, 64);
    for (u32 c = 0; c < nc; c++)
        for (u32 k = 0; k < cells[c]->ref_count; k++) {
            if (cells[c]->refs[k].form_id != ref) continue;
            PropClipSrc s;
            if (!prop_clip_src(cells[c]->refs[k].base_form_id, &s)) return;
            const char *project = prop_clip_str(&s, s.model->behavior);
            if (osk_prop_havok_seq(osk_prop_havok_find(project), push)) osk_world_prop_play(ref, push, NULL, 1.f, 0);
            else if (osk_prop_word(project, "PlayerPull")) osk_world_prop_play(ref, "Pull", NULL, 1.f, 0); /* the chain of a furniture */
            return;
        }
}
static u32 app_pick_kind(void *user, u32 base) {
    (void)user;
    static const struct { char t[5]; u16 kind; } k[] = {
        {"ACTI", OSK_PICK_ACTI}, {"DOOR", OSK_PICK_DOOR}, {"CONT", OSK_PICK_CONT}, {"FURN", OSK_PICK_FURN}, {"TACT", OSK_PICK_TACT},
        {"MSTT", OSK_PICK_MSTT}, {"STAT", OSK_PICK_STAT}, {"FLOR", OSK_PICK_FLOR}, {"TREE", OSK_PICK_FLOR}, {"LIGH", OSK_PICK_LIGH},
        {"WEAP", OSK_PICK_ITEM}, {"ARMO", OSK_PICK_ITEM}, {"AMMO", OSK_PICK_ITEM}, {"MISC", OSK_PICK_ITEM}, {"ALCH", OSK_PICK_ITEM},
        {"INGR", OSK_PICK_ITEM}, {"BOOK", OSK_PICK_ITEM}, {"KEYM", OSK_PICK_ITEM}, {"SLGM", OSK_PICK_ITEM}, {"SCRL", OSK_PICK_ITEM}};
    const u32 t = prop_base_type(base);
    for (u32 i = 0; t && i < OSK_ARRAY_COUNT(k); i++)
        if (t == OSK_FOURCC(k[i].t[0], k[i].t[1], k[i].t[2], k[i].t[3])) return k[i].kind;
    return 0;
}

/* ---- what one bumps into: world_prop_col.h places it, the parts' shapes are loaded and kept here, and where each part was
 * a frame ago is what a blade's speed and a lift's passenger are reckoned from */
typedef struct PropSolid {
    u32 cell, idx, n, held, tick; /* tick: s_solid_tick it was last placed in, and so moves */
    u64 mesh[OSK_PROP_TRACKS], hold[OSK_PROP_TRACKS];
    f32 was[OSK_PROP_TRACKS][12], now[OSK_PROP_TRACKS][12];
} PropSolid;
static PropSolid *s_solid[OSK_WORLD_PROPS]; /* by slot; only for what is away from its place */
static u32 s_solid_tick, s_solid_moving;    /* s_solid_moving: how many were placed in this one */
static OskWorldPropCol s_prop_col;
static const OskColShape *app_prop_col_shape(void *user, u64 mesh, int *pending) {
    (void)user;
    const SColMesh *m = scol_find(mesh, 0);
    *pending = m && (m->state == SC_WAIT || m->state == SC_LOADING);
    return m && m->state == SC_READY ? (const OskColShape *)(const void *)m->buf : NULL;
}
static void prop_solid_drop(u32 slot) {
    PropSolid *s = s_solid[slot];
    for (u32 i = 0; s && i < s->held; i++) scol_release(s->hold[i]);
    free(s);
    s_solid[slot] = NULL;
}
static int app_prop_place(void *user, u32 slot, u32 cell, u32 ref, const OskWorldPropPart *p, u32 n) {
    PropSolid *s = s_solid[slot];
    OskWorldPropPart live[OSK_PROP_TRACKS];
    u32 nl = 0;
    if (s && (s->cell != cell || s->idx != ref)) prop_solid_drop(slot), s = NULL;
    if (!s) {
        s = s_solid[slot] = (PropSolid *)calloc(1, sizeof *s);
        if (!s) return 0;
        s->cell = cell, s->idx = ref;
    }
    for (u32 i = 0; i < n && i < OSK_PROP_TRACKS; i++) {
        u32 k = 0;
        while (k < s->held && s->hold[k] != p[i].mesh) k++;
        if (k == s->held && k < OSK_PROP_TRACKS && p[i].mesh) scol_acquire(p[i].mesh), s->hold[s->held++] = p[i].mesh;
        const f32 *w = p[i].world; /* (a part its clip hides is nothing) */
        if (w[0] * w[0] + w[4] * w[4] + w[8] * w[8] > 1e-4f) live[nl++] = p[i];
    }
    if (!osk_prop_col_place(user, slot, cell, ref, live, nl)) return 0;
    SColCell *cc = scol_cell_of(cell); /* its static collision is out */
    if (cc) cc->in[ref >> 3] &= (u8)~(1u << (ref & 7u));
    const OskWorldCell *c = osk_world_cell(cell);
    for (u32 i = 0; i < nl; i++) {
        const int same = i < s->n && s->mesh[i] == live[i].mesh;
        memcpy(s->was[i], same ? s->now[i] : c ? c->refs[ref].world : live[i].world, sizeof s->was[i]);
        memcpy(s->now[i], live[i].world, sizeof s->now[i]);
        s->mesh[i] = live[i].mesh;
    }
    s->n = nl;
    s->tick = s_solid_tick;
    s_solid_moving++;
    return 1;
}
static void app_prop_release(void *user, u32 slot, u32 cell, u32 ref, int at_rest, u64 mesh, const f32 world[12]) {
    osk_prop_col_release(user, slot, cell, ref, at_rest, mesh, world);
    prop_solid_drop(slot);
}
/* Where it was placed again: its static collision goes in now. (engine/world still calls it its own while it says so.) */
static void app_prop_col_restore(void *user, u32 cell_id, u32 ref_index) {
    (void)user;
    SColCell *cc = scol_cell_of(cell_id);
    if (!cc || ref_index >= cc->c->ref_count) return; /* scol_cell_try_add does it */
    scol_ref_set(cc, ref_index, 0);
    const Swing *sw = swing_at(cell_id, ref_index);
    scol_ref_set(cc, ref_index, scol_ref_solid(cc->c, ref_index) && !(sw && sw->col));
}

/* The nearest point of a part's shape (its boxes) to a point in the world, as it is at m. Returns how far, 1e9 = no shape. */
static f32 prop_part_near(u64 mesh, const f32 m[12], const f32 p[3], f32 local[3]) {
    int pending = 0;
    const u8 *part = (const u8 *)app_prop_col_shape(NULL, mesh, &pending);
    const f32 s2 = m[0] * m[0] + m[4] * m[4] + m[8] * m[8], d[3] = {p[0] - m[3], p[1] - m[7], p[2] - m[11]};
    f32 q[3], best = 1e9f;
    if (!part || s2 < 1e-6f) return best;
    for (int a = 0; a < 3; a++) q[a] = (m[a] * d[0] + m[4 + a] * d[1] + m[8 + a] * d[2]) / s2;
    for (u32 guard = 0; guard < 64; guard++) {
        const OskColShape *s = (const OskColShape *)(const void *)part;
        f32 at[3], l2 = 0.f;
        for (int a = 0; a < 3; a++) {
            at[a] = q[a] < s->min[a] ? s->min[a] : q[a] > s->max[a] ? s->max[a] : q[a];
            l2 += (q[a] - at[a]) * (q[a] - at[a]);
        }
        const f32 l = sqrtf(l2 * s2);
        if (l < best) best = l, memcpy(local, at, sizeof at);
        const OskColShapeExt *x = s->ext_offset ? (const OskColShapeExt *)(const void *)(part + s->ext_offset) : NULL;
        if (!x || x->magic != OSK_COLEXT_MAGIC || !x->next_part_offset) break;
        part += x->next_part_offset;
    }
    return best;
}
/* Does a moving part touch this body (feet, radius, height) on its way through the frame? Where, and how fast it goes there. */
static int prop_solid_hits(const PropSolid *s, const f32 feet[3], f32 radius, f32 height, f32 dt, f32 vel[3], f32 pos[3]) {
    for (u32 i = 0; i < s->n; i++) {
        f32 way = 0.f, l[3], m[12];
        for (int a = 0; a < 3; a++) /* how far its far ends come, about */
            way += fabsf(s->now[i][a * 4 + 3] - s->was[i][a * 4 + 3]) + 100.f * (fabsf(s->now[i][a * 4] - s->was[i][a * 4]) + fabsf(s->now[i][a * 4 + 1] - s->was[i][a * 4 + 1]) + fabsf(s->now[i][a * 4 + 2] - s->was[i][a * 4 + 2]));
        if (way < 1e-3f) continue;
        u32 steps = 1u + (u32)(way / (2.f * radius));
        if (steps > 6u) steps = 6u;
        for (u32 k = 1; k <= steps; k++) {
            const f32 u = (f32)k / (f32)steps;
            for (int a = 0; a < 12; a++) m[a] = s->was[i][a] + (s->now[i][a] - s->was[i][a]) * u;
            for (f32 z = radius < 0.5f * height ? radius : 0.5f * height; z < height; z += radius * 1.5f) {
                const f32 p[3] = {feet[0], feet[1], feet[2] + z};
                if (prop_part_near(s->mesh[i], m, p, l) > radius) continue;
                f32 from[3], to[3];
                osk_m34_point(s->was[i], l, from);
                osk_m34_point(s->now[i], l, to);
                osk_m34_point(m, l, pos);
                for (int a = 0; a < 3; a++) vel[a] = dt > 1e-4f ? (to[a] - from[a]) / dt : 0.f;
                return 1;
            }
        }
    }
    return 0;
}
/* A trap door that shuts under a swimmer takes him up out of the water with it (doors do the same: swing_scoops). How high its top is within him now, 0 = it is not under him or does not rise. */
static f32 prop_scoops(const PropSolid *s, const f32 feet[3], f32 height) {
    const f32 o[3] = {feet[0], feet[1], feet[2] + 0.9f * height}, down[3] = {0.f, 0.f, -1.f};
    OskRayHit h;
    if (!osk_collision_raycast(A.col, o, down, 0.9f * height, &h) || h.terrain || h.owner != ((s->cell << 16) | s->idx) || h.normal[2] < 0.5f) return 0.f;
    f32 best = 16.f, l[3], from[3], to[3], rise = 0.f;
    for (u32 i = 0; i < s->n; i++) {
        const f32 d = prop_part_near(s->mesh[i], s->now[i], h.point, l);
        if (d < best) best = d, osk_m34_point(s->was[i], l, from), osk_m34_point(s->now[i], l, to), rise = to[2] - from[2];
    }
    return rise > 1e-3f ? h.point[2] - feet[2] : 0.f;
}
/* Something that swings against the player takes him along ahead of it, as Havok does: were he only moved out of it afterwards, the shortest way out can be the far side,
 * and a spiked wall shuts him in its niche (Sunderstone Gorge). No further than the room there is; what comes from behind him only is not in his way. */
static void prop_shoves(const PropSolid *s, f32 radius, f32 height) {
    const u32 owner = (s->cell << 16) | s->idx;
    f32 *pos = A.player.pos, l[3], from[3], to[3];
    for (u32 i = 0; i < s->n; i++) {
        for (f32 z = radius < 0.5f * height ? radius : 0.5f * height; z < height; z += radius * 1.5f) {
            const f32 p[3] = {pos[0], pos[1], pos[2] + z};
            if (prop_part_near(s->mesh[i], s->was[i], p, l) > 200.f) break;
            osk_m34_point(s->was[i], l, from);
            osk_m34_point(s->now[i], l, to);
            f32 d[3] = {to[0] - from[0], to[1] - from[1], 0.f};
            const f32 go = sqrtf(d[0] * d[0] + d[1] * d[1]);
            if (go < 0.05f || go < 0.5f * fabsf(to[2] - from[2]) || (p[0] - from[0]) * d[0] + (p[1] - from[1]) * d[1] < 0.f) continue;
            /* no swing: another animation began with it somewhere else (a lever pulled again while Potema's doors turn). That
             * threw him 170 units, past the wall beside it */
            if (go > 4.f * radius) continue;
            d[0] /= go, d[1] /= go;
            /* touched on its way through the frame? then to where its face has gone, and off it */
            const u32 steps = go > 6.f * radius ? 12u : 1u + (u32)(go / (0.5f * radius));
            int met = 0;
            f32 n[2] = {0.f, 0.f};
            for (u32 k = 1; k <= steps && !met; k++) {
                f32 m[12];
                for (int a = 0; a < 12; a++) m[a] = s->was[i][a] + (s->now[i][a] - s->was[i][a]) * (f32)k / (f32)steps;
                met = prop_part_near(s->mesh[i], m, p, l) < radius;
                osk_m34_point(m, l, to);
                n[0] = p[0] - to[0], n[1] = p[1] - to[1];
            }
            const f32 nl = hypotf(n[0], n[1]);
            if (!met) continue;
            if (nl > 1.f) { /* off its face (a pillar's corner that turns past him does not take him round with it) */
                if (n[0] * d[0] + n[1] * d[1] < 0.3f * nl) continue;
                d[0] = n[0] / nl, d[1] = n[1] / nl;
            }
            f32 way = 0.f;
            const f32 most = go + 2.f * radius;
            for (; way < most; way += 2.f) {
                const f32 q[3] = {p[0] + d[0] * way, p[1] + d[1] * way, p[2]};
                const f32 near = prop_part_near(s->mesh[i], s->now[i], q, l);
                osk_m34_point(s->now[i], l, to);
                if (near >= radius && (q[0] - to[0]) * d[0] + (q[1] - to[1]) * d[1] >= 0.f) break;
            }
            /* never clear of it that way (between a leaf's end and the wall it turns against): along with it, no further. And
             * he gets out of it bit by bit, not a man's width in one frame: that threw him through the wall beside
             * Potema's turning doors, out of the world */
            way = way >= most ? go : fminf(way, go + 6.f);
            /* the room there is, past the thing itself */
            f32 o[3] = {p[0], p[1], p[2]}, room = way + radius, gone = 0.f;
            OskRayHit h;
            for (u32 guard = 0; guard < 16 && gone < room && osk_collision_raycast(A.col, o, d, room - gone, &h); guard++) {
                gone += h.distance;
                if (h.terrain || h.owner != owner) { room = gone; break; }
                gone += 0.05f; /* (the wall may stand right against its face) */
                for (int a = 0; a < 2; a++) o[a] = p[a] + d[a] * gone;
            }
            if (way > room - radius) way = room - radius;
            if (way > 0.f) pos[0] += d[0] * way, pos[1] += d[1] * way;
        }
    }
}
/* Once a frame, after the world moved its props: whom they strike (traps: the scripts decide what it does), and the player
 * who stands on one goes where it goes. Nothing moves in most frames. */
static void prop_solids_frame(f32 dt) {
    const u32 tick = s_solid_tick++;
    if (!s_solid_moving) return;
    s_solid_moving = 0;
    if (dt <= 0.f || app_paused() || DR.phase != OSK_APP_TRANSITION_NONE) return;
    const OskGameSettings *gs = A.player.settings;
    const f32 pr = gs ? gs->radius : 22.f, ph = (gs ? gs->height : 128.f) * (A.player.height_scale > 0.f ? A.player.height_scale : 1.f);
    const int here = A.camera.mode != OSK_CAMERA_FREE;
    OskRayHit under;
    const f32 o[3] = {A.player.pos[0], A.player.pos[1], A.player.pos[2] + 40.f}, down[3] = {0.f, 0.f, -1.f};
    const int stands = here && A.player.grounded && !s_mount.active && osk_collision_raycast(A.col, o, down, 64.f, &under) && !under.terrain && under.owner != OSK_COL_OWNER_NONE;
    for (u32 k = 0; k < OSK_WORLD_PROPS; k++) {
        const PropSolid *s = s_solid[k];
        if (!s || s->tick != tick || !s->n) continue;
        const OskWorldCell *c = osk_world_cell(s->cell);
        if (!c || s->idx >= c->ref_count) continue;
        const u32 ref = c->refs[s->idx].form_id, base = c->refs[s->idx].base_form_id;
        f32 vel[3], pos[3];
        const int carries = stands && under.owner == ((s->cell << 16) | s->idx);
        if (carries) {
            u32 at = 0;
            f32 best = 1e9f, l[3], lb[3] = {0, 0, 0}, to[3], from[3];
            for (u32 i = 0; i < s->n; i++) {
                const f32 d = prop_part_near(s->mesh[i], s->now[i], under.point, l);
                if (d < best) best = d, at = i, memcpy(lb, l, sizeof lb);
            }
            osk_m34_point(s->was[at], lb, from);
            osk_m34_point(s->now[at], lb, to);
            const f32 d[3] = {to[0] - from[0], to[1] - from[1], to[2] - from[2]};
            if (best < 64.f && d[0] * d[0] + d[1] * d[1] + d[2] * d[2] < 64.f * 64.f)
                osk_player_apply_platform_delta(&A.player, d);
        }
        if (here && A.player.swimming && !carries) {
            const f32 up = prop_scoops(s, A.player.pos, ph), head[3] = {A.player.pos[0], A.player.pos[1], A.player.pos[2] + ph - 10.f}, above[3] = {0.f, 0.f, 1.f};
            OskRayHit roof;
            if (up > 0.f && !osk_collision_raycast(A.col, head, above, up + 12.f, &roof)) {
                A.player.pos[2] += up + 1.f;
                if (A.player.vel[2] < 0.f) A.player.vel[2] = 0.f;
            }
        }
        if (here && !(CB.ok && CB.pc.dead) && !carries && prop_solid_hits(s, A.player.pos, pr, ph, dt, vel, pos)) {
            osk_app_prop_touches(ref, base, 0x14u, vel, pos);
            if (!s_mount.active && !s_no_clip) prop_shoves(s, pr, ph);
        }
        for (u32 i = 0; i < CB.cap_n; i++) {
            const OskCombatant *cb = osk_combatant_get(CB.cap_ref[i]);
            if (cb && cb->flags & OSK_CBT_F_DEAD) continue;
            if (prop_solid_hits(s, CB.caps[i].feet, CB.caps[i].radius, CB.caps[i].height, dt, vel, pos)) osk_app_prop_touches(ref, base, CB.cap_ref[i], vel, pos);
        }
    }
}

/* ---- what scripts did to placed things, as long as it shows: for the save, and for what comes after a glide */
enum { WPROP_ANIM = 1u << 0, WPROP_HELD = 1u << 1 /* a translation left it at (or takes it to) `to`, `turn` */, WPROP_TURNS = 1u << 2 /* it only turns: quests hear when it has */,
       WPROP_PENDING = 1u << 3 /* of a save: its cell has not come in yet */, WPROP_QUIET = 1u << 4 /* shown as it was: nothing new for the scripts */,
       WPROP_GLIDES = 1u << 5 /* saved on its way */, WPROP_SWUNG = 1u << 6 /* by a DRAN row: the quests know the side it is on */,
       WPROP_STEPPED = 1u << 7 /* a pillar: `value` is the step it stands at (or turns to) */, WPROP_HOME = 1u << 8 /* its animation took it back to its place */,
       WPROP_HUSH = 1u << 9 /* what a script's OnLoad sets makes no sound */, WPROP_FORGETS = 1u << 10 /* as it was placed, when it comes in again */,
       WPROP_LATE = 1u << 11 /* in a save only: not played yet (s_late) */ };
typedef struct WProp {
    u32 ref, flags;
    char anim[OSK_PROP_NAME];
    f32 value;                 /* parametric */
    f32 to[3], turn[3];        /* radians */
    f32 left, since;           /* on its way: seconds to go at `since` (s_play_t), and of a save from where */
    f32 seen[3];               /* where the quests had it when last looked at */
    f32 at[3], at_turn[3];
} WProp;
static struct { WProp e[OSK_WORLD_PROPS]; u32 n, pending; } s_wp;
static WProp *wprop_get(u32 ref, int add) {
    for (u32 i = 0; i < s_wp.n; i++) if (s_wp.e[i].ref == ref) return &s_wp.e[i];
    if (!add || !ref) return NULL;
    OskWorldPropState st;
    for (u32 i = 0; i < s_wp.n && s_wp.n == OSK_WORLD_PROPS; i++) /* full: one that is as it was placed */
        if (!(s_wp.e[i].flags & WPROP_PENDING) && (!osk_world_prop_state(s_wp.e[i].ref, &st) || !(st.moved | st.animating | st.translating))) s_wp.e[i] = s_wp.e[--s_wp.n];
    if (s_wp.n == OSK_WORLD_PROPS) return NULL;
    WProp *p = &s_wp.e[s_wp.n++];
    memset(p, 0, sizeof *p);
    p->ref = ref;
    return p;
}
static void prop_late_clear(void);
static void wprops_reset(void) {
    clip_sounds_end(), cb_dragon_streams_end(1);
    osk_world_prop_clear_all();
    memset(&s_prop_scan, 0, sizeof s_prop_scan);
    s_breaks.n = s_breaks.at = 0;
    s_wires.n = 0;
    s_pads.n = s_pads.nin = 0;
    s_prop_came = 1; /* (how the things rest, and what is broken, is looked at again) */
    memset(&s_wp, 0, sizeof s_wp);
    prop_late_clear();
}
static void prop_turn_of(const f32 m[12], f32 turn[3]) { /* REFR Euler angles of a matrix (world.c wm_matrix) */
    const f32 s = sqrtf(m[0] * m[0] + m[1] * m[1] + m[2] * m[2]), k = s > 1e-6f ? 1.f / s : 1.f, sy = -m[2] * k;
    turn[1] = asinf(sy < -1.f ? -1.f : sy > 1.f ? 1.f : sy);
    if (fabsf(sy) < 0.9999f) turn[0] = atan2f(m[6], m[10]), turn[2] = atan2f(m[1], m[0]);
    else turn[0] = atan2f(-m[9] * k, m[5] * k), turn[2] = 0.f;
}
static void prop_turn_quat(const f32 rot[3], f32 q[4]) {
    const f32 cx = cosf(rot[0]), sx = sinf(rot[0]), cy = cosf(rot[1]), sy = sinf(rot[1]), cz = cosf(rot[2]), sz = sinf(rot[2]);
    const f32 m[12] = {cy * cz, cy * sz, -sy, 0.f, sx * sy * cz - cx * sz, sx * sy * sz + cx * cz, sx * cy, 0.f, cx * sy * cz + sx * sz, cx * sy * sz - sx * cz, cx * cy, 0.f};
    osk_m34_to_quat(m, 1.f, q);
}

/* ---- PlayAnimation */
static void prop_sound(u32 ref, const char *name) {
    f32 m[12];
    if (DR.phase != OSK_APP_TRANSITION_NONE || !osk_world_ref_matrix(ref, m)) return;
    clip_sound(ref, name, (const f32[3]){m[3], m[7], m[11]}, 1);
}
static void glide_arrived(u32 ref);
static const OskWorldCell *prop_cell(u32 ref, u32 *idx) {
    const OskWorldCell *cells[64];
    const u32 nc = osk_world_ready_cells(cells, 64);
    for (u32 c = 0; c < nc; c++)
        for (u32 i = 0; i < cells[c]->ref_count; i++)
            if (cells[c]->refs[i].form_id == ref) return *idx = i, cells[c];
    return NULL;
}
/* Its graph comes to state s: the clip and the sound of it; one the model has no such clip for is over at once. Back at the
 * start it is as it was placed. 0 = nothing plays. */
static int prop_graph_enter(u32 ref, const PropGraph *g, int s, int now) {
    WProp *p = wprop_get(ref, 1);
    for (u32 k = 0; s >= 0 && k < 8u; k++, s = prop_graph_ended(g, s)) {
        const char *clip = g->pool + g->state[s].clip, *snd = event_sound(g->pool + g->state[s].sound);
        if ((g->state[s].flags & (OSK_PROPS_START | OSK_PROPS_PLAYS)) == OSK_PROPS_START && !(p && p->flags & WPROP_HELD)) {
            osk_world_prop_clear(ref);
            if (p) p->flags &= ~(u32)(WPROP_ANIM | WPROP_QUIET | WPROP_PENDING), p->anim[0] = 0;
            if ((clip = prop_graph_unseen(g, osk_world_ref_model(ref)))) osk_world_prop_play(ref, clip, NULL, 1.f, OSK_PROP_PLAYF_INSTANT);
            return 0;
        }
        if (snd && !now) prop_sound(ref, snd);
        if (!osk_world_prop_play(ref, clip, NULL, 1.f, now ? OSK_PROP_PLAYF_INSTANT : 0)) continue;
        if (p) p->flags = (p->flags & ~(u32)(WPROP_QUIET | WPROP_PENDING | WPROP_HUSH)) | WPROP_ANIM | (now ? WPROP_HUSH : 0u), snprintf(p->anim, sizeof p->anim, "%s", clip);
        return 1;
    }
    return 0;
}
/* What a clip says on its way, and that it is over, lead its graph on. */
static void prop_graph_follow(u32 ref, const char *clip, const char *event) {
    OskWorldPropState st;
    PropGraph g;
    u32 i = 0;
    const OskWorldCell *c = osk_world_prop_state(ref, &st) && !strcasecmp(st.anim, clip) ? prop_cell(ref, &i) : NULL; /* (a script may have started another) */
    if (!c || !prop_graph_src(c->refs[i].base_form_id, &g)) return;
    const int over = !strcmp(event, OSK_PROP_EV_END), at = prop_graph_at(&g, clip, over ? "end" : event);
    if (at < 0 || strcasecmp(g.pool + g.state[at].clip, clip)) return;
    const int to = over ? prop_graph_ended(&g, at) : prop_graph_next(&g, at, event);
    if (to >= 0) prop_graph_enter(ref, &g, to, 0);
}
/* The lexicon that has opened goes round and round, until it is told to close. */
static void prop_goes_round(u32 ref, const char *anim, WProp *p) {
    OskWorldPropState st;
    PropClipSrc s;
    u32 i = 0;
    const OskWorldCell *c = osk_world_prop_state(ref, &st) && !strcasecmp(st.anim, anim) ? prop_cell(ref, &i) : NULL;
    const OskPropHavokSeq *q = c && prop_clip_src(c->refs[i].base_form_id, &s) ? osk_prop_havok_round(osk_prop_havok_find(prop_clip_str(&s, s.model->behavior))) : NULL;
    if (q && q->loop == 1 && osk_world_prop_play(ref, q->name, NULL, 1.f, 0) && p) snprintf(p->anim, sizeof p->anim, "%s", q->name), p->flags &= ~(u32)WPROP_QUIET;
}
static void app_prop_world_event(u32 ref, const char *anim, const char *event, void *user) {
    (void)user;
    if (!strcmp(anim, OSK_PROP_TRANSLATE)) { /* (stopped: whoever stopped it has said so) */
        if (!strcmp(event, OSK_PROP_EV_ARRIVED)) glide_arrived(ref);
        return;
    }
    if (anim[0] == '@') return; /* no script asked */
    if (!strcmp(event, OSK_PROP_EV_INTERRUPTED)) return; /* prop_anim_play has told those who wait */
    WProp *p = wprop_get(ref, 0);
    if (!strcasecmp(event, OSK_PROP_HAVOK_LOOP)) prop_goes_round(ref, anim, p);
    if (p && p->flags & WPROP_QUIET) {
        if (!strcmp(event, OSK_PROP_EV_END)) p->flags &= ~(u32)WPROP_QUIET;
        return;
    }
    const char *snd = event_sound(event);
    if (snd && !(p && p->flags & WPROP_HUSH)) prop_sound(ref, snd);
    clip_sound_stop(ref, event);
    osk_app_prop_anim_event(ref, event);
    prop_graph_follow(ref, anim, event);
}
static int prop_cell_fresh(u32 cell) { /* what a script's OnLoad sets is there at once */
    for (u32 k = 0; k < SCOL_CELLS; k++) if (SC.cell[k].id == cell) return s_play_t - SC.cell[k].born < 1.f;
    return 0;
}
/* The sequence of a gate, bridge or chain of doors.osk that a script's word for it stands for, NULL = leave it to swing_frame. */
static const char *prop_swing_anim(u32 ref, u32 base, const OskRecDoorAnim *a, const char *anim) {
    u32 size, sets, of;
    const void *mem = app_prop_clip(NULL, 0, base, &size);
    const OskPropAnimHeader *h = mem ? osk_prop_anim_bind(mem, size) : NULL;
    if (!h) return NULL;
    OskWorldPropState has;
    sets = osk_world_prop_part_sets(&of);
    if (sets + 24u >= of && !(osk_world_prop_state(ref, &has) && has.moved)) return NULL; /* the rest is for what has no other way to be drawn: chests, levers, traps */
    const OskPropSeq *q = osk_prop_anim_find(h, anim);
    PropClipSrc src;
    const OskPropWord *w = prop_clip_src(base, &src) ? osk_prop_word(prop_clip_str(&src, src.model->behavior), anim) : NULL;
    if (w && strncasecmp(anim, "Pull", 4) && strcasecmp(anim, "PlayerPull")) { /* (a chain comes back by itself) */
        OskWorldPropState st;
        const OskPropWord *last = osk_world_prop_state(ref, &st) && st.anim[0] ? osk_prop_word(prop_clip_str(&src, src.model->behavior), st.anim) : NULL;
        const Swing *sw = NULL;
        for (u32 i = 0; i < SW.n && !sw; i++) if (SW.d[i].form == ref) sw = &SW.d[i];
        const int reversed = (a->flags & OSK_DOORF_REVERSED) != 0, back = last ? last->back != 0 : (sw && sw->open) == reversed;
        if (back == w->back) return NULL; /* it is there: the graph does not hear it */
    }
    if (q && !strcasecmp(osk_prop_anim_name(h, q->name), anim)) return anim;
    const OskQuestSys *qs = osk_quest_app_sys();
    const Swing *s = NULL;
    for (u32 i = 0; i < SW.n && !s; i++) if (SW.d[i].form == ref) s = &SW.d[i];
    const int open = qs && osk_quest_door_open(qs, ref);
    if (!s || (int)s->open == open) return NULL; /* the word moved nothing */
    return open != ((a->flags & OSK_DOORF_REVERSED) != 0) ? "open" : "close";
}
static int prop_forgets(u32 base, const char *anim) {
    PropClipSrc s;
    return prop_clip_src(base, &s) && osk_prop_havok_forgets(prop_clip_str(&s, s.model->behavior), anim);
}
static f32 app_prop_world_play(void *user, u32 ref, u32 base, u32 cell_id, u32 ref_index, const char *anim) {
    (void)user;
    OskRecDoorAnim da;
    u32 swung = 0;
    if (base && ui_row("DRAN", base, &da, sizeof da)) {
        if (!(da.flags & OSK_DOORF_SCRIPTED) || da.flags & (OSK_DOORF_PIECES | OSK_DOORF_WALL)) return 0.f;
        PropGraph own; /* a gate with a graph of its own in 'PGRF' (the DLCs'): that knows the word, and what stands where */
        if (!(prop_graph_src(base, &own) && prop_graph_knows(&own, anim))) {
            if (!(anim = prop_swing_anim(ref, base, &da, anim))) return 0.f;
            swung = WPROP_SWUNG;
        }
    }
    if (prop_broken(ref)) return 0.f; /* what broke moves no more */
    const int now = prop_cell_fresh(cell_id);
    const OskWorldCell *c = osk_world_cell(cell_id);
    OskWorldPropState st;
    const int stood = osk_world_prop_state(ref, &st);
    const f32 was = stood ? st.value : 0.f;
    PropGraph g;
    if (!swung && prop_graph_src(base, &g) && prop_graph_knows(&g, anim)) {
        const int to = prop_graph_next(&g, prop_graph_at(&g, stood && st.anim[0] ? st.anim : NULL, anim), anim);
        if (to < 0 || !prop_graph_enter(ref, &g, to, now)) return 0.f; /* not heard, or nothing to be seen of it */
        return !now && osk_world_prop_state(ref, &st) && st.duration > 0.f ? st.duration : 0.001f;
    }
    char from[OSK_PROP_NAME];
    if (stood && st.anim[0]) { /* "Open" of a ring that was turned: "Open@Trigger02" */
        u32 size;
        const char *last = strchr(st.anim, '@');
        const void *mem = app_prop_clip(NULL, 0, base, &size);
        const OskPropAnimHeader *h = mem ? osk_prop_anim_bind(mem, size) : NULL;
        if (!last && snprintf(from, sizeof from, "%s@%s", anim, st.anim) < (int)sizeof from && h) {
            const OskPropSeq *q = osk_prop_anim_find(h, from);
            if (q && !strcasecmp(osk_prop_anim_name(h, q->name), from)) anim = from;
        }
    }
    if (!osk_world_prop_play(ref, anim, NULL, 1.f, now ? OSK_PROP_PLAYF_INSTANT : 0)) return 0.f;
    if (osk_world_prop_state(ref, &st) && strcasecmp(st.anim, anim)) return 0.001f; /* "Stop": it stands */
    WProp *p = wprop_get(ref, 1);
    if (p) p->flags = (p->flags & ~(u32)(WPROP_QUIET | WPROP_PENDING | WPROP_SWUNG | WPROP_STEPPED | WPROP_HOME | WPROP_HUSH)) | WPROP_ANIM | swung | (now ? WPROP_HUSH : 0u), snprintf(p->anim, sizeof p->anim, "%s", anim);
    if (p) p->flags = prop_forgets(base, anim) ? p->flags | WPROP_FORGETS : p->flags & ~(u32)WPROP_FORGETS;
    if (p && osk_world_prop_state(ref, &st) && st.source == OSK_PROP_PLAY_MOTION && c && ref_index < c->ref_count) { /* where that takes it */
        OskPropMotion m;
        memset(&m, 0, sizeof m);
        if (!app_prop_motion(NULL, &c->refs[ref_index], 0, &m)) m.cls = (u8)osk_prop_class_of_anim(anim, (c->refs[ref_index].flags & OSK_REFF_DOOR) != 0);
        if (osk_prop_motion_target(&m, anim, was, &p->value)) p->flags |= m.cls == OSK_PROP_PILLAR ? WPROP_STEPPED : m.cls != OSK_PROP_BRIDGE && p->value == 0.f ? WPROP_HOME : 0u;
    }
    if (!now && osk_world_prop_state(ref, &st) && st.duration > 0.f) return st.duration;
    return now ? 0.001f : PROP_ANIM_S;
}

/* What scripts play on things whose cell has not come in yet: an OnLoad runs as soon as he is near, before the cell has been
 * read (a gate that starts open stood shut for good). The last word to each; it is so when the cell is there. */
#define PROP_LATE 48u
static struct { struct { u32 ref; char anim[OSK_PROP_NAME]; } e[PROP_LATE]; u32 n; } s_late;
static void prop_late_add(u32 ref, const char *anim) {
    u32 i = 0;
    while (i < s_late.n && s_late.e[i].ref != ref) i++;
    if (i == PROP_LATE) i--, memmove(&s_late.e[0], &s_late.e[1], sizeof s_late.e[0] * i); /* full: the oldest has gone by */
    else if (i == s_late.n) s_late.n++;
    s_late.e[i].ref = ref;
    snprintf(s_late.e[i].anim, sizeof s_late.e[i].anim, "%s", anim);
}
static void prop_late_clear(void) { s_late.n = 0; }
static void prop_late_play(void) {
    for (u32 i = 0; i < s_late.n;) {
        u32 k = 0;
        const u32 ref = s_late.e[i].ref;
        const OskWorldCell *c = prop_cell(ref, &k);
        if (!c) { i++; continue; }
        char anim[OSK_PROP_NAME];
        memcpy(anim, s_late.e[i].anim, sizeof anim);
        s_late.n--;
        memmove(&s_late.e[i], &s_late.e[i + 1], sizeof s_late.e[0] * (s_late.n - i));
        OskRecDoorAnim da;
        const u32 base = c->refs[k].base_form_id;
        if (s_prop_fns.play == app_prop_world_play || !ui_row("DRAN", base, &da, sizeof da)) s_prop_fns.play(s_prop_fns.user, ref, base, c->id, k, anim);
    }
}
/* A pillar or ring whose script knows the side it is on (its state) and that stands as it was placed: it was turned there once,
 * and that was lost (a save of 1.4 and before, or one written before its cell was there). It jumped on its first use (#287). */
static void prop_start_state(const OskWorldCell *c, u32 i) {
    static const char *const kAt[2] = {"position02", "position03"}, *const kStart[2] = {"StartState02", "StartState03"};
    const u32 ref = c->refs[i].form_id;
    OskScriptVM *vm = osk_quest_app_vm();
    OskWorldPropState st;
    if (!vm || !ref || osk_world_prop_state(ref, &st) || wprop_get(ref, 0)) return;
    for (u32 k = 0; k < s_late.n; k++) if (s_late.e[k].ref == ref) return;
    for (u32 k = 0; k < 2u; k++)
        if (osk_script_form_in_state(vm, ref, 0, osk_script_name(vm, kAt[k]))) {
            app_prop_world_play(NULL, ref, c->refs[i].base_form_id, c->id, i, kStart[k]);
            return;
        }
}
/* ApplyHavokImpulse on what hangs held back: it falls, once. 0 = it is not such a thing. */
static int app_prop_fall(u32 ref) {
    OskWorldPropState st;
    const OskWorldCell *cells[64];
    const u32 nc = osk_world_ready_cells(cells, 64);
    const char *hangs = NULL;
    for (u32 c = 0; c < nc && !hangs; c++)
        for (u32 i = 0; i < cells[c]->ref_count; i++) {
            const OskCellRef *r = &cells[c]->refs[i];
            if (r->form_id != ref) continue;
            if (r->mesh_index < cells[c]->mesh_count) hangs = osk_prop_hang_project(cells[c]->mesh_keys[r->mesh_index]);
            if (!hangs) return 0;
            break;
        }
    if (!hangs) return 0;
    if (!osk_world_prop_state(ref, &st) || strcasecmp(st.anim, "Fall")) prop_anim_play(ref, 0.f, "Fall");
    return 1;
}

/* ---- TranslateTo, SplineTranslateTo, SplineTranslateToRefNode, StopTranslation
 * The quest system knows where the thing is and tells the scripts when it has arrived; what is seen and bumped into is
 * engine/world's. Both take the same time: the quest system goes by the way alone, so it is given the speed that makes it as
 * long as the turn, and where there is no way (a thing that only turns) it hears of it when the turn is done. */
enum { GLIDE_TO = 0, GLIDE_SPLINE, GLIDE_NODE, GLIDE_STOP, GLIDE_FNS };
static struct { OskScriptNativeFn fn; void *user; } s_glide[GLIDE_FNS];
static int s_resurrect_bound;
static struct { OskScriptNativeFn fn; void *user; } s_resurrect_fn;
static u32 script_ref(const OskScriptCall *c, OskScriptValue v) {
    (void)c;
    if (v.type != OSK_SCR_T_OBJECT) return 0;
    return v.aux ? osk_quest_alias_ref(osk_quest_app_sys(), v.v.u, (u32)v.aux - 1u) : v.v.u;
}
static f32 script_f(const OskScriptCall *c, u32 i, f32 none) {
    if (i >= c->argc) return none;
    return c->args[i].type == OSK_SCR_T_FLOAT ? c->args[i].v.f : (f32)c->args[i].v.i;
}
static void glide_quest_put(u32 ref, const f32 to[3], const f32 turn[3]) { /* there, with OnTranslationComplete */
    OskQuestSys *qs = osk_quest_app_sys();
    OskScriptValue v[8];
    OskScriptCall c;
    if (!qs || !s_glide[GLIDE_TO].fn) return;
    memset(&c, 0, sizeof c);
    for (int a = 0; a < 3; a++) v[a] = osk_script_float(to[a]), v[3 + a] = osk_script_float(turn[a] * 57.2957795f);
    v[6] = osk_script_float(1e9f), v[7] = osk_script_float(0.f);
    c.vm = osk_quest_vm(qs), c.self = osk_script_obj(ref, 0), c.args = v, c.argc = 8, c.native_id = OSK_SCR_NONE;
    s_glide[GLIDE_TO].fn(&c, s_glide[GLIDE_TO].user);
}
static void glide_arrived(u32 ref) {
    WProp *p = wprop_get(ref, 0);
    if (!p || !(p->flags & WPROP_TURNS)) return;
    p->flags &= ~(u32)WPROP_TURNS;
    glide_quest_put(ref, p->to, p->turn);
}
static int glide_native(OskScriptCall *c, void *user) {
    const int what = (int)(uintptr_t)user;
    OskQuestSys *qs = osk_quest_app_sys();
    const u32 ref = qs ? script_ref(c, c->self) : 0;
    f32 m[12];
    if (!ref || ref == 0x14u || !osk_world_ref_matrix(ref, m)) return s_glide[what].fn(c, s_glide[what].user); /* not here: only where it is counts */
    if (what == GLIDE_STOP) {
        const int r = s_glide[what].fn(c, s_glide[what].user);
        if (osk_world_ref_stop_translation(ref)) {
            WProp *p = wprop_get(ref, 0);
            osk_world_ref_matrix(ref, m);
            if (p) p->flags &= ~(u32)WPROP_TURNS, memcpy(p->to, (const f32[3]){m[3], m[7], m[11]}, 12), prop_turn_of(m, p->turn);
            const u32 name = osk_script_name(c->vm, "ontranslationfailed");
            if (name != OSK_SCR_NONE) osk_script_send_event(c->vm, osk_script_obj(ref, 0), name, NULL, 0);
        }
        return r;
    }
    f32 to[3], turn[3], speed, turns;
    u32 speed_arg;
    if (what == GLIDE_NODE) { /* (target, node, bend, speed, turn speed) */
        const u32 t = c->argc ? script_ref(c, c->args[0]) : 0;
        f32 tm[12];
        u32 w = 0, cl = 0;
        speed_arg = 3;
        if (t && osk_world_ref_matrix(t, tm)) to[0] = tm[3], to[1] = tm[7], to[2] = tm[11], prop_turn_of(tm, turn);
        else if (!t || !osk_quest_ref_position(qs, t, to, &w, &cl)) return s_glide[what].fn(c, s_glide[what].user);
        else prop_turn_of(m, turn);
    } else {
        f32 has[3];
        prop_turn_of(m, has);
        speed_arg = what == GLIDE_SPLINE ? 7 : 6;
        for (u32 a = 0; a < 3; a++) to[a] = script_f(c, a, m[a * 4 + 3]), turn[a] = script_f(c, 3u + a, has[a] * 57.2957795f) / 57.2957795f;
    }
    speed = script_f(c, speed_arg, 100.f);
    turns = script_f(c, speed_arg + 1u, 0.f) / 57.2957795f;
    if (getenv("OSK_GLIDE_TRACE")) OSK_LOGI("glide: %08x from (%.0f %.0f %.0f) to (%.0f %.0f %.0f) speed %.1f", (unsigned)ref, m[3], m[7], m[11], to[0], to[1], to[2], speed);
    if (!osk_world_ref_translate_to(ref, to, turn, speed, turns)) return s_glide[what].fn(c, s_glide[what].user);
    const f32 d[3] = {to[0] - m[3], to[1] - m[7], to[2] - m[11]}, way = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    const f32 scale = sqrtf(m[0] * m[0] + m[4] * m[4] + m[8] * m[8]);
    f32 q0[4], q1[4], s = speed > 0.f ? way / speed : 0.f;
    osk_m34_to_quat(m, scale, q0);
    prop_turn_quat(turn, q1);
    const f32 angle = osk_quat_angle(q0, q1);
    if (speed > 0.f && turns > 0.f && angle / turns > s) s = angle / turns;
    WProp *p = wprop_get(ref, 1);
    if (p) p->flags = (p->flags & ~(u32)(WPROP_TURNS | WPROP_PENDING)) | WPROP_HELD, memcpy(p->to, to, sizeof to), memcpy(p->turn, turn, sizeof turn), p->left = s, p->since = s_play_t;
    if (p && s > 0.f && way < 1.f) {
        p->flags |= WPROP_TURNS;
        if (s_glide[GLIDE_STOP].fn) s_glide[GLIDE_STOP].fn(c, s_glide[GLIDE_STOP].user);
        return OSK_SCRIPT_DONE;
    }
    OskScriptValue v[10];
    const u32 n = c->argc < OSK_ARRAY_COUNT(v) ? c->argc : (u32)OSK_ARRAY_COUNT(v);
    const OskScriptValue *args = c->args;
    memcpy(v, args, n * sizeof *v);
    if (speed_arg < n) v[speed_arg] = osk_script_float(s > 1e-4f ? way / s : 1e9f);
    c->args = v, c->argc = n;
    const int r = s_glide[what].fn(c, s_glide[what].user);
    c->args = args;
    return r;
}
/* ObjectReference.MoveToNode: a weapon hangs on its rack as the rack's model has it. 0 = that model has no such node (or is not here). */
static int prop_hang(u32 ref, u32 on, const char *node) {
    OskQuestSys *qs = osk_quest_app_sys();
    f32 m[12], w[12], at[3], turn[3];
    u32 n = 0, world = 0, cell = 0;
    const OskRecNodeAt *p = qs && node && on ? (const OskRecNodeAt *)(const void *)prop_list(s_clips.hangs, osk_quest_ref_base(qs, on), sizeof *p / 4u, &n) : NULL;
    const u32 name = p ? osk_anim_name_hash(node) : 0;
    while (p && n && p->name != name) p++, n--;
    if (!p || !n || !osk_world_ref_matrix(on, m) || !osk_quest_ref_position(qs, on, at, &world, &cell)) return 0;
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 4; c++) w[r * 4 + c] = m[r * 4] * p->m[c] + m[r * 4 + 1] * p->m[4 + c] + m[r * 4 + 2] * p->m[8 + c] + (c == 3 ? m[r * 4 + 3] : 0.f);
    prop_turn_of(w, turn);
    osk_quest_ref_put(qs, ref, (const f32[3]){w[3], w[7], w[11]}, turn, world, cell);
    osk_quest_ref_hang(qs, ref, on);
    prop_pad_hung(on, ref);
    return 1;
}
static int app_stand_up(u32 ref, int gets_up); /* ... a dead actor gets up (con_resurrect, below) */
static int resurrect_native(OskScriptCall *c, void *user) {
    (void)user;
    const u32 ref = osk_quest_app_sys() ? script_ref(c, c->self) : 0;
    const int r = s_resurrect_fn.fn(c, s_resurrect_fn.user);
    if (ref) app_stand_up(ref, 0);
    return r;
}
static int trig_count_native(OskScriptCall *c, void *user) { /* a volume of the quests' or a pad */
    (void)user;
    const u32 ref = osk_quest_app_sys() ? script_ref(c, c->self) : 0;
    const int r = s_trig_count.fn(c, s_trig_count.user);
    if (r == OSK_SCRIPT_DONE && c->ret.type == OSK_SCR_T_INT)
        for (u32 i = 0; ref && i < s_pads.nin; i++) c->ret.v.i += s_pads.in[i].pad == ref;
    return r;
}
/* PlaceAtMe of what is no thing but happens: a hazard, an explosion. It is nobody's (TESV.exe 0x90d1d0 names no owner), so it spares not
 * even whom it is placed at: the flames of a pillar, gas and burning halls do their harm that way. */
static struct { OskScriptNativeFn fn; void *user; } s_place_fn;
static int place_native(OskScriptCall *c, void *user) {
    (void)user;
    OskQuestSys *qs = osk_quest_app_sys();
    const u32 by = qs ? script_ref(c, c->self) : 0, base = qs && c->argc ? script_ref(c, c->args[0]) : 0;
    const int r = s_place_fn.fn(c, s_place_fn.user);
    const u32 made = r == OSK_SCRIPT_DONE && c->ret.type == OSK_SCR_T_OBJECT ? c->ret.v.u : 0;
    f32 at[3];
    u32 world = 0, cell = 0;
    if (!made || !base || osk_quest_ref_disabled(qs, made) || !script_ref_place(by, at, &world, &cell) || !space_is_here(world, cell)) return r;
    f32 m[12];
    if (app_phys_pose(by, m) || osk_world_ref_matrix(by, m)) at[0] = m[3], at[1] = m[7], at[2] = m[11]; /* (it has fallen or rolled) */
    if (!script_explode(base, at, 0)) hazard_made(made, base, at);
    return r;
}
static void prop_scripts_bind(OskQuestSys *qs) { /* on a new quest system: what its own functions do, and what is seen of it */
    static const char *const name[GLIDE_FNS] = {"TranslateTo", "SplineTranslateTo", "SplineTranslateToRefNode", "StopTranslation"};
    OskScriptVM *vm = qs ? osk_quest_vm(qs) : NULL;
    memset(s_glide, 0, sizeof s_glide);
    s_resurrect_bound = 0;
    for (u32 i = 0; vm && i < GLIDE_FNS; i++) {
        s_glide[i].fn = osk_script_native_fn(vm, "ObjectReference", name[i], &s_glide[i].user);
        if (s_glide[i].fn) osk_script_bind_native(vm, "ObjectReference", name[i], glide_native, (void *)(uintptr_t)i);
    }
    s_break_stage.fn = vm ? osk_script_native_fn(vm, "ObjectReference", "GetCurrentDestructionStage", &s_break_stage.user) : NULL;
    s_trig_count.fn = vm ? osk_script_native_fn(vm, "ObjectReference", "GetTriggerObjectCount", &s_trig_count.user) : NULL;
    if (s_trig_count.fn) osk_script_bind_native(vm, "ObjectReference", "GetTriggerObjectCount", trig_count_native, NULL);
    s_place_fn.fn = vm ? osk_script_native_fn(vm, "ObjectReference", "PlaceAtMe", &s_place_fn.user) : NULL;
    if (s_place_fn.fn) osk_script_bind_native(vm, "ObjectReference", "PlaceAtMe", place_native, NULL);
    s_pads.nin = 0;
    s_resurrect_fn.fn = vm ? osk_script_native_fn(vm, "Actor", "Resurrect", &s_resurrect_fn.user) : NULL;
    if (s_resurrect_fn.fn) s_resurrect_bound = osk_script_bind_native(vm, "Actor", "Resurrect", resurrect_native, NULL) == OSK_OK;
}

/* ---- in a save ('WSTA'): little-endian, every entry as long as its header says, so that later ones may add to it */
#define WSTA_VERSION 1u
typedef struct SaveWsta { u32 version, prop_count, prop_size, summon_size, sit_size, help, key[2]; } SaveWsta; /* 32 B (help: the first-time boxes seen; key: the quick keys' forms), then the entries, the summon, the seat */
typedef struct SaveWProp {
    u32 ref, flags;
    char anim[48];
    f32 value, left, pad;
    f32 to[3], turn[3], at[3], at_turn[3];
} SaveWProp;
typedef struct SaveSummon { u32 npc, world, cell, gen; f32 pos[3], heading, fade_out_t, health[3]; u32 fading, pad; } SaveSummon;
typedef struct SaveSit { u32 furn, kind, settled, has_entry; f32 seat[3], entry[3], yaw, look_yaw, look_pitch; } SaveSit;
OSK_STATIC_ASSERT(sizeof(SaveWsta) == 32 && sizeof(SaveWProp) == 116 && sizeof(SaveSummon) == 56 && sizeof(SaveSit) == 52, "WSTA layout");
static u32 wprop_fill(SaveWProp *o, const WProp *p) { /* 0 = it is as it was placed */
    memset(o, 0, sizeof *o);
    if (p->flags & WPROP_PENDING) { /* as the last save had it */
        o->flags = p->flags & (u32)~(WPROP_PENDING | WPROP_QUIET);
        o->value = p->value, o->left = p->left;
        memcpy(o->at, p->at, sizeof o->at), memcpy(o->at_turn, p->at_turn, sizeof o->at_turn);
    } else {
        OskWorldPropState st;
        if (!osk_world_prop_state(p->ref, &st)) return 0;
        if (p->flags & WPROP_ANIM && (st.source == OSK_PROP_PLAY_TRACK || (st.source == OSK_PROP_PLAY_MOTION && !(p->flags & WPROP_HOME) && !(p->flags & WPROP_STEPPED && p->value < 0.5f)))) {
            o->flags |= WPROP_ANIM | (p->flags & (WPROP_SWUNG | WPROP_STEPPED));
            o->value = p->flags & WPROP_STEPPED ? p->value : 0.f;
        }
        if (p->flags & WPROP_HELD) o->flags |= WPROP_HELD | (p->flags & WPROP_TURNS);
        f32 m[12];
        if (p->flags & WPROP_HELD && st.translating && osk_world_ref_matrix(p->ref, m)) {
            o->flags |= WPROP_GLIDES;
            o->at[0] = m[3], o->at[1] = m[7], o->at[2] = m[11];
            prop_turn_of(m, o->at_turn);
            o->left = fmaxf(p->left - (s_play_t - p->since), 0.f);
        }
        if (!o->flags) return 0;
    }
    o->ref = p->ref;
    memcpy(o->anim, p->anim, sizeof o->anim);
    memcpy(o->to, p->to, sizeof o->to), memcpy(o->turn, p->turn, sizeof o->turn);
    return 1;
}
static void wsta_save(OskSaveWriter *w) {
    u32 room = 0, off = (u32)sizeof(SaveWsta);
    u8 *dst = osk_save_begin(w, OSK_SAVE_CHUNK_WSTA, WSTA_VERSION + 1u, &room); /* (1 was osk_save_put_wsta's) */
    if (!dst || room < sizeof(SaveWsta) + (s_wp.n + s_late.n) * sizeof(SaveWProp) + sizeof(SaveSummon) + sizeof(SaveSit)) {
        if (dst) osk_save_end(w, 0);
        w->overflow = 1;
        return;
    }
    SaveWsta h;
    memset(&h, 0, sizeof h);
    h.version = WSTA_VERSION, h.prop_size = sizeof(SaveWProp);
    h.help = osk_ui_help_seen(), h.key[0] = osk_favorite_key(0), h.key[1] = osk_favorite_key(1);
    for (u32 i = 0; i < s_wp.n; i++) {
        SaveWProp o;
        if (!wprop_fill(&o, &s_wp.e[i])) continue;
        memcpy(dst + off, &o, sizeof o);
        off += (u32)sizeof o, h.prop_count++;
    }
    for (u32 i = 0; i < s_late.n && h.prop_count < OSK_WORLD_PROPS; i++) { /* its script has done with it: nobody would say it again */
        SaveWProp o;
        if (wprop_get(s_late.e[i].ref, 0)) continue;
        memset(&o, 0, sizeof o);
        o.ref = s_late.e[i].ref, o.flags = WPROP_ANIM | WPROP_LATE;
        snprintf(o.anim, sizeof o.anim, "%s", s_late.e[i].anim);
        memcpy(dst + off, &o, sizeof o);
        off += (u32)sizeof o, h.prop_count++;
    }
    const AppSummon *sm = NULL;
    for (u32 i = 0; i < SUMMON_MAX; i++)
        if (s_summon.e[i].ref && !s_summon.e[i].gone && s_summon.e[i].owner == 0x14u && (!sm || (sm->fading && !s_summon.e[i].fading)))
            sm = &s_summon.e[i]; /* (the player's: an NPC's goes with the fight) */
    if (sm) {
        SaveSummon s;
        OskActorState as;
        const OskCombatant *c = osk_combatant_get(sm->ref);
        memset(&s, 0, sizeof s);
        s.npc = sm->npc, s.gen = sm->ref & 0xFFFFu, s.fading = sm->fading, s.fade_out_t = sm->fade_out_t;
        s.world = sm->world, s.cell = sm->cell, s.heading = sm->heading;
        memcpy(s.pos, sm->pos, sizeof s.pos);
        if (osk_actors_get(sm->ref, &as)) { /* it has followed */
            memcpy(s.pos, as.pos, sizeof s.pos), s.heading = as.heading;
            s.world = DR.interior ? 0 : DR.cur_world, s.cell = DR.interior ? DR.interior_cell : 0;
        }
        if (c) memcpy(s.health, c->av.cur, sizeof s.health);
        if (!c || !(c->flags & OSK_CBT_F_DEAD)) memcpy(dst + off, &s, sizeof s), off += h.summon_size = sizeof s;
    }
    if (s_sit.active) {
        SaveSit s;
        memset(&s, 0, sizeof s);
        s.furn = s_sit.furn_ref, s.kind = s_sit.kind, s.settled = s_sit.settled, s.has_entry = s_sit.has_entry_pos;
        memcpy(s.seat, s_sit.seat_pos, sizeof s.seat), memcpy(s.entry, s_sit.entry_pos, sizeof s.entry);
        s.yaw = s_sit.seat_yaw, s.look_yaw = s_sit.look_yaw_offset, s.look_pitch = s_sit.look_pitch;
        memcpy(dst + off, &s, sizeof s), off += h.sit_size = sizeof s;
    }
    memcpy(dst, &h, sizeof h);
    osk_save_end(w, off);
}
static int finite_n(const f32 *f, u32 n) {
    for (u32 i = 0; i < n; i++) if (!isfinite(f[i])) return 0;
    return 1;
}
/* After combat_load and the resets: what comes in with its cell is put there by wprops_restore. */
static void wsta_load(const OskSaveImage *img) {
    u32 sz = 0, ver = 0;
    const u8 *p = (const u8 *)osk_save_find(img, OSK_SAVE_CHUNK_WSTA, &sz, &ver);
    SaveWsta h;
    wprops_reset();
    osk_ui_help_set_seen(0);
    if (!p || ver != WSTA_VERSION + 1u || sz < sizeof h) return;
    memcpy(&h, p, sizeof h);
    osk_ui_help_set_seen(h.help);
    for (int k = 0; k < 2; k++)
        if (h.key[k] && osk_favorite_key(k) != h.key[k]) osk_favorite_key_set(k, h.key[k]);
    if ((u64)sizeof h + (u64)h.prop_count * h.prop_size + h.summon_size + h.sit_size > sz) return;
    p += sizeof h;
    for (u32 i = 0; i < h.prop_count; i++, p += h.prop_size) {
        SaveWProp o;
        memset(&o, 0, sizeof o);
        memcpy(&o, p, h.prop_size < sizeof o ? h.prop_size : sizeof o);
        o.anim[sizeof o.anim - 1] = 0;
        if (o.ref && o.flags & WPROP_LATE) { prop_late_add(o.ref, o.anim); continue; }
        if (!o.ref || s_wp.n == OSK_WORLD_PROPS || !finite_n(&o.value, 15)) continue;
        WProp *d = &s_wp.e[s_wp.n++];
        memset(d, 0, sizeof *d);
        d->ref = o.ref, d->flags = (o.flags & (WPROP_ANIM | WPROP_HELD | WPROP_TURNS | WPROP_GLIDES | WPROP_SWUNG | WPROP_STEPPED)) | WPROP_PENDING;
        memcpy(d->anim, o.anim, sizeof d->anim), d->anim[sizeof d->anim - 1] = 0;
        d->value = o.value, d->left = o.left;
        memcpy(d->to, o.to, 12), memcpy(d->turn, o.turn, 12), memcpy(d->at, o.at, 12), memcpy(d->at_turn, o.at_turn, 12);
    }
    s_wp.pending = s_wp.n;
    s_scol_came = 1;
    if (h.summon_size) {
        SaveSummon s;
        memset(&s, 0, sizeof s);
        memcpy(&s, p, h.summon_size < sizeof s ? h.summon_size : sizeof s);
        if (s.npc && finite_n(s.pos, 8)) {
            summon_reset();
            AppSummon *m = &s_summon.e[0];
            s_summon.gen = s.gen;
            m->ref = SUMMON_REF_BASE | (s.gen & 0xFFFFu), m->npc = s.npc, m->owner = 0x14u;
            m->world = s.world, m->cell = s.cell, m->heading = s.heading;
            memcpy(m->pos, s.pos, sizeof s.pos);
            m->left = 60.f, m->serial = ++s_summon.serial;
            m->fading = s.fading != 0, m->fade_out_t = s.fade_out_t;
            s_summon.dirty = 1;
            app_add_dynamic(m->ref, m->npc);
            osk_actors_follower_cmd(m->ref, OSK_FOLLOW_CMD_FOLLOW);
        }
    }
    p += h.summon_size;
    if (h.sit_size) {
        SaveSit s;
        memset(&s, 0, sizeof s);
        memcpy(&s, p, h.sit_size < sizeof s ? h.sit_size : sizeof s);
        if (finite_n(s.seat, 9) && osk_sit_enter(&s_sit, s.furn, s.seat, s.yaw, (OskFurnKind)s.kind)) {
            if (s.has_entry) osk_sit_set_entry_pos(&s_sit, s.entry);
            s_sit.settled = s.settled != 0, s_sit.enter_t = s.settled ? 1.f : 0.f;
            s_sit.look_yaw_offset = s.look_yaw, s_sit.look_pitch = s.look_pitch;
        }
    }
}
static void wprops_rings_down(void);
static void wprops_lock_opens(void);
/* What a save says of the things in the cells that have come in since. */
static void wprops_restore(void) {
    if (!(s_wp.pending || s_late.n) || !s_scol_came) return;
    s_scol_came = 0;
    for (u32 i = 0; i < s_wp.n; i++) {
        WProp *p = &s_wp.e[i];
        f32 m[12];
        if (!(p->flags & WPROP_PENDING) || !osk_world_ref_matrix(p->ref, m)) continue;
        p->flags &= ~(u32)WPROP_PENDING, s_wp.pending--;
        if (p->flags & WPROP_HELD) {
            if (p->flags & WPROP_GLIDES) {
                osk_world_ref_translate_to(p->ref, p->at, p->at_turn, 0.f, 0.f);
                osk_world_ref_stop_translation(p->ref); /* it is there now; nobody hears of it */
                f32 q0[4], q1[4]; /* (the quests' side of it goes on by itself) */
                prop_turn_quat(p->at_turn, q0), prop_turn_quat(p->turn, q1);
                const f32 d[3] = {p->to[0] - p->at[0], p->to[1] - p->at[1], p->to[2] - p->at[2]}, way = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
                const f32 left = fmaxf(p->left, 0.01f);
                osk_world_ref_translate_to(p->ref, p->to, p->turn, way > 1e-3f ? way / left : 1.f, osk_quat_angle(q0, q1) / left);
                p->left = left, p->since = s_play_t;
            } else osk_world_ref_translate_to(p->ref, p->to, p->turn, 0.f, 0.f);
            p->flags &= ~(u32)WPROP_GLIDES;
        }
        if (p->flags & WPROP_ANIM && p->anim[0]) {
            char step[24];
            const char *anim = p->anim;
            if (p->flags & WPROP_STEPPED) snprintf(step, sizeof step, "stage%d", (int)(p->value + 0.5f)), anim = step;
            const OskPropSeq *q = NULL;
            u32 k = 0, size;
            const OskWorldCell *c = prop_cell(p->ref, &k);
            if (c) {
                const u32 mi = c->refs[k].mesh_index, base = c->refs[k].base_form_id;
                PropGraph g;
                if (prop_forgets(base, anim)) p->flags |= WPROP_FORGETS; /* (not now: no OnLoad sets its script back as a save is read; once he has left) */
                const int rest = prop_graph_src(base, &g) ? prop_graph_rest(&g, anim) : -1;
                if (rest >= 0) anim = g.pool + g.state[rest].clip, snprintf(p->anim, sizeof p->anim, "%s", anim);
                if (rest >= 0 && (g.state[rest].flags & (OSK_PROPS_START | OSK_PROPS_PLAYS)) == OSK_PROPS_START && !(p->flags & WPROP_HELD)) { p->flags &= ~(u32)WPROP_ANIM; continue; }
                const void *mem = app_prop_clip(NULL, mi < c->mesh_count ? c->mesh_keys[mi] : 0, base, &size);
                const OskPropAnimHeader *h = mem ? osk_prop_anim_bind(mem, size) : NULL;
                q = h ? osk_prop_anim_find(h, anim) : NULL;
            }
            const int loops = q && q->flags & OSK_PROP_SEQ_LOOP; /* a fan turns on: it has no end to be at */
            if (!loops) p->flags |= WPROP_QUIET;
            if (!osk_world_prop_play(p->ref, anim, NULL, 1.f, loops ? 0u : (u32)OSK_PROP_PLAYF_INSTANT)) p->flags &= ~(u32)(WPROP_QUIET | WPROP_ANIM);
        }
    }
    if (s_late.n && s_prop_fns.play) prop_late_play();
    wprops_rings_down();
    wprops_lock_opens();
}
/* Saved in 1.4 and before as the claw turned in the keyhole, a puzzle door came back up and its lock was used up for good (#264):
 * the lock knows that it is solved and nothing of the door is down. Its script is asked to open once more. */
static void wprops_lock_opens(void) {
    OskScriptVM *vm = osk_quest_app_vm();
    const u32 cls = vm ? osk_script_name(vm, "HallofStoriesKeyholeScript") : OSK_SCR_NONE, ring = vm ? osk_script_name(vm, "HallofStoriesDiskScript") : OSK_SCR_NONE;
    u32 done[4], n = 0;
    for (u32 i = 0; cls != OSK_SCR_NONE && i < s_wp.n; i++) {
        const WProp *p = &s_wp.e[i];
        f32 m[12];
        if (p->flags & WPROP_PENDING || strncasecmp(p->anim, "Trigger0", 8) || !osk_world_ref_matrix(p->ref, m)) continue;
        /* the lock itself, or the lock of a ring that has been turned */
        OskScriptValue v = osk_script_none();
        u32 ref = p->ref;
        const OskScriptInst disk = ring != OSK_SCR_NONE ? osk_script_instance_find(vm, ref, 0, ring) : 0;
        if (disk && osk_script_instance_get_var(vm, disk, osk_script_name(vm, "myLinkedRef"), &v) == OSK_OK && v.type == OSK_SCR_T_OBJECT) ref = v.v.u;
        const OskScriptInst lock = osk_script_instance_find(vm, ref, 0, cls);
        OskWorldPropState st;
        int known = !lock || (osk_world_prop_state(ref, &st) && st.anim && !strncasecmp(st.anim, "Open", 4));
        for (u32 k = 0; k < n; k++) known |= done[k] == ref;
        if (known || n == OSK_ARRAY_COUNT(done) || osk_script_instance_get_var(vm, lock, osk_script_name(vm, "::puzzleSolved_var"), &v) != OSK_OK || !v.v.i) continue;
        OSK_LOGI("props: the puzzle door of %08X is solved and shut: it opens", ref);
        osk_script_call(vm, lock, osk_script_name(vm, "openDoor"), NULL, 0);
        done[n++] = ref;
    }
}
/* 1.0 let a ring of a puzzle door turn while the door went down: it came back up and stood in the way for good. In such a
 * save the keyhole (or the base) is down and the ring about it is not: it goes where they are. */
static void wprops_rings_down(void) {
    for (u32 i = 0; i < s_wp.n; i++) {
        WProp *p = &s_wp.e[i];
        f32 m[12], n[12];
        u32 k = 0, size;
        if (!(p->flags & WPROP_ANIM) || p->flags & WPROP_PENDING || strncasecmp(p->anim, "Trigger0", 8) || !osk_world_ref_matrix(p->ref, m)) continue;
        for (u32 j = 0; j < s_wp.n; j++) {
            if (strcasecmp(s_wp.e[j].anim, "Open") || s_wp.e[j].flags & WPROP_PENDING || !osk_world_ref_matrix(s_wp.e[j].ref, n) ||
                fabsf(m[3] - n[3]) + fabsf(m[7] - n[7]) > 8.f || fabsf(m[11] - n[11]) > 400.f) continue;
            const OskWorldCell *c = prop_cell(p->ref, &k);
            const void *mem = c ? app_prop_clip(NULL, 0, c->refs[k].base_form_id, &size) : NULL;
            const OskPropAnimHeader *h = mem ? osk_prop_anim_bind(mem, size) : NULL;
            const OskPropSeq *q = h ? osk_prop_anim_find(h, "Open") : NULL;
            if (!q || !(q->flags & OSK_PROP_SEQ_LAST)) break;
            char down[OSK_PROP_NAME];
            snprintf(down, sizeof down, "Open@%.40s", p->anim);
            q = osk_prop_anim_find(h, down);
            if (!q || strcasecmp(osk_prop_anim_name(h, q->name), down)) snprintf(down, sizeof down, "Open");
            if (osk_world_prop_play(p->ref, down, NULL, 1.f, OSK_PROP_PLAYF_INSTANT)) snprintf(p->anim, sizeof p->anim, "%s", down), p->flags |= WPROP_QUIET;
            OSK_LOGI("props: ring %08X of an open puzzle door goes down with it", p->ref);
            break;
        }
    }
}
/* The clip a placed thing is in, for the particles that hang on it (fx/particles.h). */
static int prop_clip_now(u32 ref, u32 base, u32 *name, f32 *seconds) {
    OskWorldPropState st;
    PropGraph g;
    PropClipSrc src;
    *name = OSK_PSYS_CLIP_REST, *seconds = 0.f;
    const int played = osk_world_prop_state(ref, &st) && st.anim && st.anim[0];
    if (played && !prop_graph_src(base, &g) && prop_graph_of(base, &g)) { /* the clip of the NIF that goes with it */
        const int to = prop_graph_led(&g, st.anim);
        if (to >= 0) return *name = (u32)osk_path_key(g.pool + g.state[to].clip), *seconds = st.time, 1;
    } else if (played) return *name = (u32)osk_path_key(st.anim), *seconds = st.time, 1;
    if (prop_graph_of(base, &g)) return *name = (u32)osk_path_key(g.pool + g.state[prop_graph_at(&g, NULL, NULL)].clip), 1;
    return prop_clip_src(base, &src);
}
/* ... and those that start over each time are forgotten when their cell goes. */
static void wprops_forget(void) {
    f32 m[12];
    if (A.frame_index % 15u) return;
    for (u32 i = s_wp.n; i-- > 0;)
        if (s_wp.e[i].flags & WPROP_FORGETS && !osk_world_ref_matrix(s_wp.e[i].ref, m)) osk_world_prop_clear(s_wp.e[i].ref), s_wp.e[i] = s_wp.e[--s_wp.n];
}
/* A room's things that a script put elsewhere (MoveTo): outside moved_props_frame has them drawn, inside they stand here. */
static void wprops_follow(void) {
    const OskQuestSys *qs = osk_quest_app_sys();
    static u32 moved[OSK_WORLD_PROPS];
    if (!qs || !DR.interior || DR.phase == OSK_APP_TRANSITION_LOADING || A.frame_index % 15u) return;
    const u32 n = osk_quest_moved_props(qs, moved, OSK_ARRAY_COUNT(moved));
    for (u32 i = 0; i < n; i++) {
        f32 pos[3], rot[3], m[12];
        u32 w = 0, c = 0;
        OskWorldPropState st;
        if (!osk_quest_ref_moved(qs, moved[i], pos, rot, &w, &c) || c != DR.interior_cell || !osk_world_ref_matrix(moved[i], m)) continue;
        WProp *p = wprop_get(moved[i], 0);
        const int held = p && p->flags & WPROP_HELD;
        if (p && p->flags & (WPROP_PENDING | WPROP_TURNS)) continue;
        if (osk_world_prop_state(moved[i], &st) && st.translating) continue;
        const f32 *at = held ? p->to : (const f32[3]){m[3], m[7], m[11]};
        if (fabsf(at[0] - pos[0]) + fabsf(at[1] - pos[1]) + fabsf(at[2] - pos[2]) < 1.f) continue;
        if (!p && !(p = wprop_get(moved[i], 1))) continue;
        const int still = !memcmp(p->seen, pos, sizeof pos); /* (the quests' own slide may come in a moment later) */
        memcpy(p->seen, pos, sizeof pos);
        if (!still || !osk_world_ref_translate_to(moved[i], pos, rot, 0.f, 0.f)) continue;
        p->flags |= WPROP_HELD;
        memcpy(p->to, pos, sizeof pos), memcpy(p->turn, rot, sizeof rot);
    }
}
static void app_props_init(void) {
    osk_world_prop_set_clip_fn(app_prop_clip, NULL);
    osk_world_prop_set_motion_fn(app_prop_motion, NULL);
    osk_world_pick_set_kind_fn(app_pick_kind, NULL);
    osk_world_prop_set_event_fn(app_prop_world_event, NULL);
    memset(&s_prop_col, 0, sizeof s_prop_col);
    s_prop_col.col = A.col;
    s_prop_col.shape = app_prop_col_shape;
    s_prop_col.restore = app_prop_col_restore;
    osk_world_prop_col_bind(&s_prop_col);
    const OskWorldPropCollider c = {&s_prop_col, app_prop_place, app_prop_release, osk_prop_col_ray, osk_prop_col_solid};
    osk_world_prop_set_collider(&c);
    wprops_reset();
}
static void app_props_frame(f32 dt) { /* after osk_world_update */
    s_play_t += dt;
    prop_rests_frame();
    wprops_restore();
    clip_sounds_frame(), cb_dragon_streams_end(0);
    prop_breaks_frame();
    prop_wires_frame(dt);
    prop_pads_frame();
    prop_blends_frame();
    prop_wake_frame();
    wprops_forget();
    wprops_follow();
    prop_solids_frame(dt);
}
static void app_props_shutdown(void) { /* after the world's */
    osk_world_prop_set_collider(NULL);
    for (u32 i = 0; i < OSK_WORLD_PROPS; i++) if (s_solid[i]) prop_solid_drop(i);
    for (u32 k = 0; k < OSK_WIRE_FLOORS * OSK_WIRE_POSES; k++)
        if (s_wires.mesh[k / OSK_WIRE_POSES][k % OSK_WIRE_POSES]) osk_res_release(s_wires.mesh[k / OSK_WIRE_POSES][k % OSK_WIRE_POSES]);
    memset(&s_wires, 0, sizeof s_wires);
    memset(&s_wp, 0, sizeof s_wp);
    prop_clips_free();
}
