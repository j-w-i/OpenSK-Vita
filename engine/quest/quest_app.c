/* App singleton for the quest runtime: mounts records.osk + scripts.osk, creates the VM and the quest system,
 * runs scripts each frame under a budget. See quest.h. Owner: Q1. */
#include "quest/quest_internal.h"
#include "quest/combat_fields.h"

#include <osk/hash.h>
#include <osk/pak.h>
#include <osk/records_subrec.h>
#include <osk/records_magic.h>
#include <osk/script.h>

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "asset/pak.h"
#include "asset/stream.h"
#include "core/log.h"
#include "core/mem.h"
#include "core/profile.h"
#include "game/rec_check.h"
#include "game/rec_lookup.h"
#include "script/script_check.h"

#define MAX_HELD 64
/* (Q2) held tables: records 16 + scripts 2 (+ T-QUEST quest_ai 8) */

static struct {
    int ok;
    OskQuestAppConfig cfg;
    OskPak *rec, *scr, *ai; /* T-QUEST: quest_ai.osk (optional) */
    size_t held_bytes;
    void *vm_mem, *qs_mem;
    size_t vm_mem_size, qs_mem_size;
    OskScriptVM *vm;
    OskQuestSys *qs;
    OskQuestVmUser vmu;
    char hud[192];
    u32 hud_frame;
    u64 instr_total;
    u32 last_us, peak_us;
    u64 sum_us, updates;     /* T-QSPIKE: osk_quest_update average; frames over 1 ms / 2 ms */
    u32 over1ms, over2ms;
    int have_space;      /* Q3: osk_quest_set_player_space called */
    u32 world, cell;
} G;

void osk_quest_set_player_space(u32 world, u32 interior_cell) {
    G.have_space = 1;
    G.world = world;
    G.cell = interior_cell;
}

/* The tables and the script classes never change, so a new game finds those of the last one still in memory: reading the
 * lot again (26 MB, a thousand classes) froze the picture for four seconds on New (HARDWARE e7786c09). */
static struct { const OskPakEntry *e; void *p; } g_keep[MAX_HELD];
static u32 g_nkeep;
static void *g_magic[3]; /* build_magic_index */

static const u8 *kept_entry(const void *entry) { /* (the items' names, what people carry: rec_lookup.c) */
    for (u32 i = 0; i < g_nkeep; i++) if (g_keep[i].e == entry) return (const u8 *)g_keep[i].p;
    return NULL;
}
/* `is_table`: a record table; NULL (as if the pak did not have it) when the file is damaged. Looked at once, when it is read. */
static void *read_kept(OskPak *pak, u64 key, u32 *size, int is_table) {
    const OskPakEntry *e = pak ? osk_pak_find(pak, key) : NULL;
    if (!e) return NULL;
    for (u32 i = 0; i < g_nkeep; i++)
        if (g_keep[i].e == e) {
            if (size) *size = e->size;
            return g_keep[i].p;
        }
    void *p = osk_pak_read_new(pak, e);
    if (!p) return NULL;
    if (is_table && !osk_rec_table_check(p, e->size)) {
        OSK_LOGE("quest: a table of %s is damaged (%08x, %u bytes)", osk_pak_path(pak), (unsigned)(e->size >= 12u ? ((const u32 *)p)[2] : 0u), (unsigned)e->size);
        free(p);
        p = NULL; /* kept as missing: not read again and again */
    } else {
        osk_mem_track(OSK_MEM_SCRIPT, (ptrdiff_t)e->size);
        G.held_bytes += e->size;
    }
    if (size) *size = e->size;
    osk_rec_lookup_set_kept(kept_entry);
    if (g_nkeep < MAX_HELD) {
        g_keep[g_nkeep].e = e;
        g_keep[g_nkeep++].p = p;
    }
    return p;
}
static void *read_entry(OskPak *pak, u64 key, u32 *size) { return read_kept(pak, key, size, 0); }
static void *read_table(OskPak *pak, u32 fourcc) { return read_kept(pak, osk_synth_key(OSK_ASSET_RECORDS, OSK_REC_KIND_TABLE, fourcc, 0), NULL, 1); }
static void *table(u32 fourcc) { return read_table(G.rec, fourcc); }
const void *osk_quest_app_table(u32 fourcc) { return G.rec ? table(fourcc) : NULL; }
static void *ai_table(u32 fourcc) {
    return read_table(G.ai, fourcc);
}

/* T-QUEST6: magic data the quest system needs, without holding the MGEF / SPEL / SHOU tables (~1 MB):
 *  - keywords of magic effects and spells (HasKeyword on a MagicEffect: MQ106's dragonHitByShout checks MagicShout):
 *    only the forms that carry keywords, OskQuestFormKw (quest.h);
 *  - summons: spell / shout -> the NPC_ its first Summon Creature effect conjures (the Greybeards' "Shout" packages in
 *    MQ105 conjure the phantoms the player shouts at), sorted {form, npc} pairs after a u32 count.
 * The tables are read once at init and freed. */
typedef struct { u32 form, first, count; } FkwRow;
static int u32_cmp(const void *a, const void *b) {
    u32 x = *(const u32 *)a, y = *(const u32 *)b;
    return x < y ? -1 : x > y;
}
static u8 *read_temp(u32 fourcc) {
    const OskPakEntry *e = G.rec ? osk_pak_find(G.rec, osk_synth_key(OSK_ASSET_RECORDS, OSK_REC_KIND_TABLE, fourcc, 0)) : NULL;
    if (!e || e->size < sizeof(OskRecTableHeader)) return NULL;
    u8 *p = (u8 *)osk_pak_read_new(G.rec, e);
    if (p && !osk_rec_table_check(p, e->size)) { free(p); p = NULL; }
    return p;
}
/* The keywords and spells of quest aliases (QALX has their items and factions too). */
static void alias_gifts(OskQuestSys *qs) {
    u8 *t = read_temp(OSK_FOURCC('Q', 'A', 'L', 'X'));
    const OskRecTableHeader *h = (const OskRecTableHeader *)t;
    u32 *out = t && h->row_size == sizeof(OskRecQuestAliasExtras) ? (u32 *)malloc((size_t)OSK_Q_QGIFT * 16u) : NULL, n = 0;
    for (u32 i = 0; out && i < h->count; i++) {
        const OskRecQuestAliasExtras *r = (const OskRecQuestAliasExtras *)(t + h->rows_offset) + i;
        const OskRecQuestAliasExtra *e = (const OskRecQuestAliasExtra *)osk_rec_list(t, r->extras, 4);
        for (u32 k = 0; e && k < r->extras.count && n < OSK_Q_QGIFT; k++) {
            if (e[k].kind != OSK_QALX_SPELL && e[k].kind != OSK_QALX_KEYWORD) continue;
            const u32 g[4] = {((const u32 *)(t + h->keys_offset))[i], e[k].alias, e[k].kind, e[k].form};
            memcpy(out + 4 * n++, g, sizeof g);
        }
    }
    if (out) osk_quest_alias_gifts(qs, out, n);
    free(out);
    free(t);
}
static const void *trow(const u8 *t, u32 key) { return t ? osk_rec_find(t, key) : NULL; }
static u32 spell_summon(const u8 *spel, const u8 *mgef, u32 spell) {
    const OskRecSpel *s = (const OskRecSpel *)trow(spel, spell);
    if (!s) return 0;
    const u32 *ef = osk_rec_list(spel, s->effects, 4);
    for (u32 i = 0; i < s->effects.count; i++) {
        const OskRecMgef *m = (const OskRecMgef *)trow(mgef, ef[4 * i]);
        if (m && m->archetype == OSK_MGEF_ARCH_SUMMON && m->assoc_item) return m->assoc_item;
    }
    return 0;
}
/* T-QUEST8: OskQuestSpellFx (quest.h): what the spells that packages and scripts cast do to their targets */
static void *build_spell_index(const u8 *mgef, const u8 *spel, const u8 *shou, const u8 *ench) {
    if (!mgef || !spel) return NULL;
    const OskRecTableHeader *hs = (const OskRecTableHeader *)spel, *hh = (const OskRecTableHeader *)shou, *hm = (const OskRecTableHeader *)mgef;
    const u32 *ks = (const u32 *)(spel + hs->keys_offset), *km = (const u32 *)(mgef + hm->keys_offset);
    const u32 nsh = hh ? hh->count : 0;
    const OskRecTableHeader *he = (const OskRecTableHeader *)ench; /* staffs: what their enchantment does */
    const u32 nen = he ? he->count : 0;
    OskQuestSpellRow *rows = NULL;
    u32 *fx = NULL, *wards = NULL, nr = 0, nf = 0, nw = 0;
    for (int pass = 0; pass < 2; pass++) { /* count, then fill */
        if (pass) {
            rows = (OskQuestSpellRow *)calloc(nr + 1u, sizeof *rows);
            fx = (u32 *)malloc((nf + 1u) * 4u);
            wards = (u32 *)malloc((nw + 1u) * 4u);
            if (!rows || !fx || !wards) { free(rows); free(fx); free(wards); return NULL; }
        }
        nr = nf = nw = 0;
        for (u32 i = 0; i < hm->count; i++) {
            const OskRecMgef *m = (const OskRecMgef *)(mgef + hm->rows_offset + (size_t)i * hm->row_size);
            if (m->archetype != OSK_MGEF_ARCH_ACCUMULATE_MAGNITUDE) continue;
            if (pass) wards[nw] = km[i];
            nw++;
        }
        for (u32 i = 0; i < hs->count + nsh + nen; i++) {
            u32 form, sp;
            const void *tab = spel;
            OskRecList efl = {0, 0};
            u8 stype = 0, sdel = 0;
            if (i < hs->count) form = sp = ks[i];
            else if (i >= hs->count + nsh) {
                const u32 k = i - hs->count - nsh;
                const OskRecEnch *en = (const OskRecEnch *)(ench + he->rows_offset + (size_t)k * he->row_size);
                if (en->type != 12 || !en->effects.count) continue;
                form = ((const u32 *)(ench + he->keys_offset))[k];
                tab = ench, efl = en->effects, stype = OSK_SPEL_SPELL, sdel = en->delivery;
                sp = 0;
            } else {
                form = ((const u32 *)(shou + hh->keys_offset))[i - hs->count];
                sp = ((const OskRecShou *)(shou + hh->rows_offset + (size_t)(i - hs->count) * hh->row_size))->spells[0];
            }
            if (tab == spel) {
                const OskRecSpel *s = (const OskRecSpel *)trow(spel, sp);
                if (!s || s->type == OSK_SPEL_ABILITY || s->type == OSK_SPEL_DISEASE || s->type == OSK_SPEL_ADDICTION || !s->effects.count) continue;
                efl = s->effects, stype = s->type, sdel = s->delivery;
            }
            const u32 *ef = osk_rec_list(tab, efl, 4);
            u32 flags = stype == OSK_SPEL_VOICE ? OSK_QSPELL_SHOUT : 0u;
            if (pass) rows[nr].form = form, rows[nr].first = (u16)nf, rows[nr].type = stype, rows[nr].delivery = sdel;
            for (u32 e = 0; e < efl.count; e++) {
                const OskRecMgef *m = (const OskRecMgef *)trow(mgef, ef[4 * e]);
                if (m && !(m->flags & OSK_MGEF_F_NO_HIT_EVENT)) flags |= OSK_QSPELL_HITS;
                if (pass && m && m->projectile && !rows[nr].projectile) rows[nr].projectile = m->projectile;
                if (pass) fx[nf] = ef[4 * e];
                nf++;
            }
            if (pass) rows[nr].n = (u16)efl.count, rows[nr].flags = (u8)flags;
            nr++;
        }
    }
    if (!nr || nf > 0xFFFFu) { free(rows); free(fx); free(wards); return NULL; }
    qsort(rows, nr, sizeof *rows, u32_cmp);
    const size_t bytes = sizeof(OskQuestSpellFx) + nr * sizeof *rows + (nf + nw) * 4u;
    OskQuestSpellFx *o = (OskQuestSpellFx *)malloc(bytes);
    if (o) {
        o->count = nr, o->fx_count = nf, o->ward_count = nw, o->pad = 0;
        u8 *p = (u8 *)(o + 1);
        memcpy(p, rows, nr * sizeof *rows), p += nr * sizeof *rows;
        memcpy(p, fx, nf * 4u), p += nf * 4u;
        memcpy(p, wards, nw * 4u);
        osk_mem_track(OSK_MEM_SCRIPT, (ptrdiff_t)bytes);
        G.held_bytes += bytes;
        OSK_LOGI("quest: spell index: %u spells, %u effects, %u wards, %zu bytes", (unsigned)nr, (unsigned)nf, (unsigned)nw, bytes);
    }
    free(rows);
    free(fx);
    free(wards);
    return o;
}
static void build_magic_index(void **kw_out, void **summ_out, void **sfx_out) {
    u8 *mgef = read_temp(OSK_FOURCC('M', 'G', 'E', 'F')), *spel = read_temp(OSK_FOURCC('S', 'P', 'E', 'L'));
    u8 *shou = read_temp(OSK_FOURCC('S', 'H', 'O', 'U'));
    FkwRow *rows = NULL;
    u32 *kws = NULL, *pairs = NULL, nrows = 0, nkw = 0, npairs = 0, caprows = 0, capkw = 0, cappairs = 0;
    const u8 *tabs[2] = {mgef, spel};
    for (int t = 0; t < 2; t++) {
        const u8 *p = tabs[t];
        if (!p) continue;
        const OskRecTableHeader *h = (const OskRecTableHeader *)p;
        const u32 *keys = (const u32 *)(p + h->keys_offset);
        u32 kw_off = t == 0 ? (u32)offsetof(OskRecMgef, keywords) : (u32)offsetof(OskRecSpel, keywords);
        for (u32 i = 0; i < h->count; i++) {
            OskRecList l;
            memcpy(&l, p + h->rows_offset + (size_t)i * h->row_size + kw_off, sizeof l);
            if (t == 1) { /* spells that conjure */
                u32 npc = spell_summon(spel, mgef, keys[i]);
                if (npc) {
                    if (npairs == cappairs) { cappairs = cappairs ? cappairs * 2 : 64; pairs = (u32 *)realloc(pairs, cappairs * 8u); }
                    if (pairs) { pairs[2 * npairs] = keys[i]; pairs[2 * npairs + 1] = npc; npairs++; }
                }
            }
            if (!l.count || (u64)l.first + l.count > h->lists_count) continue;
            if (nrows == caprows) { caprows = caprows ? caprows * 2 : 256; rows = (FkwRow *)realloc(rows, caprows * sizeof *rows); }
            while (nkw + l.count > capkw) { capkw = capkw ? capkw * 2 : 1024; kws = (u32 *)realloc(kws, capkw * 4u); }
            if (!rows || !kws) break;
            rows[nrows].form = keys[i];
            rows[nrows].first = nkw;
            rows[nrows].count = l.count;
            nrows++;
            memcpy(kws + nkw, (const u32 *)(p + h->lists_offset) + l.first, l.count * 4u);
            nkw += l.count;
        }
    }
    if (shou && spel && mgef) { /* shouts whose first word conjures */
        const OskRecTableHeader *h = (const OskRecTableHeader *)shou;
        const u32 *keys = (const u32 *)(shou + h->keys_offset);
        for (u32 i = 0; i < h->count; i++) {
            const OskRecShou *sh = (const OskRecShou *)(shou + h->rows_offset + (size_t)i * h->row_size);
            u32 npc = spell_summon(spel, mgef, sh->spells[0]);
            if (!npc) continue;
            if (npairs == cappairs) { cappairs = cappairs ? cappairs * 2 : 64; pairs = (u32 *)realloc(pairs, cappairs * 8u); }
            if (pairs) { pairs[2 * npairs] = keys[i]; pairs[2 * npairs + 1] = npc; npairs++; }
        }
    }
    *kw_out = *summ_out = NULL;
    u8 *ench = read_temp(OSK_FOURCC('E', 'N', 'C', 'H')); /* T-QUEST8 */
    *sfx_out = build_spell_index(mgef, spel, shou, ench);
    free(ench);
    if (rows && kws && nrows) {
        qsort(rows, nrows, sizeof *rows, u32_cmp); /* by form (first member) */
        size_t bytes = sizeof(OskQuestFormKw) + nrows * sizeof(FkwRow) + nkw * 4u;
        OskQuestFormKw *k = (OskQuestFormKw *)malloc(bytes);
        if (k) {
            k->count = nrows;
            k->kw_count = nkw;
            memcpy(k + 1, rows, nrows * sizeof(FkwRow));
            memcpy((u8 *)(k + 1) + nrows * sizeof(FkwRow), kws, nkw * 4u);
            osk_mem_track(OSK_MEM_SCRIPT, (ptrdiff_t)bytes);
            G.held_bytes += bytes;
            *kw_out = k;
        }
    }
    if (pairs && npairs) {
        qsort(pairs, npairs, 8u, u32_cmp);
        u32 *o = (u32 *)malloc(4u + npairs * 8u);
        if (o) {
            o[0] = npairs;
            memcpy(o + 1, pairs, npairs * 8u);
            osk_mem_track(OSK_MEM_SCRIPT, (ptrdiff_t)(4u + npairs * 8u));
            G.held_bytes += 4u + npairs * 8u;
            *summ_out = o;
        }
    }
    OSK_LOGI("quest: magic index: %u effects / spells with %u keywords, %u summoning spells / shouts", nrows, nkw, npairs);
    free(rows);
    free(kws);
    free(pairs);
    free(mgef);
    free(spel);
    free(shou);
}

/* Two tables of records.osk of which the game needs a few rows all the time (the bounds of what can be used or broken,
 * the references only their activate parent may use) and the rest never: read once, kept as small tables of the same
 * layout. kept over a New Game, like the magic index. */
static OskMeleeIndex combat_melee;
const f32 *osk_quest_combat_melee(u32 form) { return osk_style_lookup(&combat_melee, form); }

static void *g_small[7]; /* OBND, RSUB (XAPD), FSUB (EAMT), FSUB (TWAT), FSUB (NAM0 of locations), RSUB (XOWN), FSUB (KWDA) */
static void *small_table(const u8 *t, const void *const *any, u32 nany, const void *bind, u32 tag) {
    if (!t) return NULL;
    const OskRecTableHeader *h = (const OskRecTableHeader *)t;
    const u32 *keys = (const u32 *)(t + h->keys_offset);
    const u32 row = h->row_size;
    OskRecTableHeader o = *h;
    u8 *out = NULL;
    u32 n = 0;
    for (int pass = 0; pass < 2; pass++) {
        if (pass) {
            o.count = n;
            o.keys_offset = (u32)sizeof o;
            o.rows_offset = (o.keys_offset + n * 4u + 15u) & ~15u;
            o.lists_offset = (o.rows_offset + n * row + 15u) & ~15u;
            o.lists_count = tag ? n * 3u : 0u;
            const size_t bytes = o.lists_offset + (size_t)o.lists_count * 4u;
            if (!n || !(out = (u8 *)calloc(1, bytes))) return NULL;
            memcpy(out, &o, sizeof o);
            osk_mem_track(OSK_MEM_SCRIPT, (ptrdiff_t)bytes);
            G.held_bytes += bytes;
            n = 0;
        }
        for (u32 i = 0; i < h->count; i++) {
            const u8 *r = t + h->rows_offset + (size_t)i * row;
            if (tag) { /* 'RSUB': the rows with that field set, and of them only it */
                const u32 *v = osk_rec_fsub(t, keys[i], tag, OSK_FSUB_NO_SCOPE, 0);
                if (!v || !(tag == OSK_FOURCC('X', 'A', 'P', 'D') ? *v & 1u : *v)) continue; /* (XAPD: its flag) */
                if (nany && !(any[0] && osk_rec_find(any[0], keys[i]))) continue; /* (another record's field of that name) */
                if (pass) {
                    const OskRecFsubEntry e = {tag, OSK_FSUB_NO_SCOPE, 0, *v};
                    const OskRecFsub f = {{n, 1}};
                    memcpy(out + o.lists_offset + (size_t)n * sizeof e, &e, sizeof e);
                    memcpy(out + o.rows_offset + (size_t)n * row, &f, sizeof f);
                }
            } else {
                int want = osk_script_bindings_find(bind, keys[i]) != NULL;
                for (u32 k = 0; k < nany && !want; k++) want = any[k] && osk_rec_find(any[k], keys[i]) != NULL;
                if (!want) continue;
                if (pass) memcpy(out + o.rows_offset + (size_t)n * row, r, row);
            }
            if (pass) memcpy(out + o.keys_offset + n * 4u, &keys[i], 4u);
            n++;
        }
    }
    return out;
}

/* The keywords of furniture and activators ('FSUB' KWDA), as small_table keeps one field: all of theirs. */
static void *keyword_table(const u8 *t) {
    const OskRecTableHeader *h = (const OskRecTableHeader *)t;
    const u32 *keys = (const u32 *)(t + h->keys_offset);
    OskRecTableHeader o = *h;
    u8 *out = NULL;
    u32 n = 0, ne = 0;
    for (int pass = 0; pass < 2; pass++) {
        if (pass) {
            o.count = n;
            o.keys_offset = (u32)sizeof o;
            o.rows_offset = (o.keys_offset + n * 4u + 15u) & ~15u;
            o.lists_offset = (o.rows_offset + n * (u32)sizeof(OskRecFsub) + 15u) & ~15u;
            o.lists_count = ne * 3u;
            const size_t bytes = o.lists_offset + (size_t)o.lists_count * 4u;
            if (!n || !(out = (u8 *)calloc(1, bytes))) return NULL;
            memcpy(out, &o, sizeof o);
            osk_mem_track(OSK_MEM_SCRIPT, (ptrdiff_t)bytes);
            G.held_bytes += bytes;
            n = ne = 0;
        }
        for (u32 i = 0; i < h->count; i++) {
            const OskRecFsub *r = (const OskRecFsub *)(t + h->rows_offset) + i;
            const OskRecFsubEntry *e = (const OskRecFsubEntry *)osk_rec_list(t, r->entries, 3);
            const u32 first = ne;
            for (u32 k = 0; e && k < r->entries.count; k++) {
                if (e[k].tag != OSK_FOURCC('K', 'W', 'D', 'A') || e[k].scope != OSK_FSUB_NO_SCOPE) continue;
                if (pass) memcpy(out + o.lists_offset + (size_t)ne * sizeof *e, &e[k], sizeof *e);
                ne++;
            }
            if (ne == first) continue;
            const OskRecFsub f = {{first, ne - first}};
            if (pass) memcpy(out + o.rows_offset + (size_t)n * sizeof f, &f, sizeof f), memcpy(out + o.keys_offset + n * 4u, &keys[i], 4u);
            n++;
        }
    }
    return out;
}

/* Item, magic and setting rows for conditions and natives (OskQuestCallbacks.form_row / form_list / game_setting). The
 * lookups share their resident copies with the inventory and magic modules, and stay open over a New Game. The usual
 * tables are opened with the init, so that no condition reads the pak during play. */
static struct { u32 fourcc; OskRecLookup t; } g_rows[32];
static u32 g_nrows;
#define RARE_PRKE OSK_FOURCC('P', 'R', 'K', 'E') /* read when the player takes a perk only: not kept (94 KB) */
static const OskRecLookup *rows_of(u32 fourcc) {
    for (u32 i = 0; i < g_nrows; i++) if (g_rows[i].fourcc == fourcc) return osk_rec_lookup_need(&g_rows[i].t, fourcc) ? &g_rows[i].t : NULL;
    if (g_nrows >= sizeof g_rows / sizeof g_rows[0]) return NULL;
    g_rows[g_nrows].fourcc = fourcc;
    OskRecLookup *t = &g_rows[g_nrows++].t;
    return osk_rec_lookup_need(t, fourcc) ? t : NULL;
}
static int app_form_row(void *user, u32 fourcc, u32 form, void *row, u32 cap) {
    (void)user;
    if (fourcc == RARE_PRKE) {
        OskRecLookup r;
        const int ok = osk_rec_lookup_open(&r, fourcc) && osk_rec_lookup_row(&r, form, row, cap);
        osk_rec_lookup_close(&r);
        return ok;
    }
    const OskRecLookup *t = rows_of(fourcc);
    return t && osk_rec_lookup_row(t, form, row, cap);
}
static u32 app_form_list(void *user, u32 fourcc, OskRecList l, u32 width, u32 *out, u32 cap) {
    (void)user;
    if (fourcc == RARE_PRKE) {
        OskRecLookup r;
        const u32 n = osk_rec_lookup_open(&r, fourcc) ? osk_rec_lookup_list(&r, l, width, out, cap) : 0;
        osk_rec_lookup_close(&r);
        return n;
    }
    const OskRecLookup *t = rows_of(fourcc);
    return t ? osk_rec_lookup_list(t, l, width, out, cap) : 0;
}
static int app_game_setting(void *user, const char *name, f32 *f, s32 *i, const char **str) {
    (void)user;
    const OskRecLookup *t = name && *name ? rows_of(OSK_FOURCC('G', 'M', 'S', 'T')) : NULL;
    OskRecGmst g;
    if (!t || !osk_rec_lookup_row(t, osk_rec_edid_hash(name), &g, sizeof g)) return 0;
    if (g.type == 's') {
        const OskRecTableHeader *sp = (const OskRecTableHeader *)table(OSK_FOURCC('S', 'T', 'R', 'P'));
        if (str && sp && g.v.s < sp->count) *str = (const char *)sp + sp->rows_offset + g.v.s;
        return 1;
    }
    if (f) *f = g.type == 'f' ? g.v.f : (f32)g.v.i;
    if (i) *i = g.type == 'f' ? (s32)g.v.f : g.v.i;
    return 1;
}
static void install_row_callbacks(OskQuestSys *qs) {
    static const char kTabs[][5] = {"GMST", "WEAP", "ARMO", "AMMO", "MISC", "BOOK", "ALCH", "INGR", "SCRL", "SLGM", "KEYM",
                                    "ENCH", "SPEL", "MGEF", "OTFT", "ULCK", "UOWN", "LVLN", "LVLI"};
    for (u32 i = 0; i < sizeof kTabs / sizeof kTabs[0]; i++)
        rows_of(OSK_FOURCC(kTabs[i][0], kTabs[i][1], kTabs[i][2], kTabs[i][3]));
    OskQuestCallbacks cb;
    memset(&cb, 0, sizeof cb);
    cb.form_row = app_form_row;
    cb.form_list = app_form_list;
    cb.game_setting = app_game_setting;
    osk_quest_sys_set_callbacks(qs, &cb);
    osk_quest_game_fights(qs, 1);
}

/* Class payloads: loaded on demand, given back to the heap when the VM releases a class nobody uses (release_class;
 * class_budget below), kept over a New Game. The 16-byte header keeps the payload 16-byte aligned.
 * T-P4: after init the VM loads classes asynchronously: class_request streams the payload (osk_stream, IO thread) and
 * the VM suspends / queues whatever needed it (script_vm.h); load_class then returns the resident copy. Synchronous
 * reads remain for init (start-game quests), save flushes and loads. */
typedef struct ClassNode { struct ClassNode *next; u32 size; u32 pad[2]; } ClassNode;
static ClassNode *g_classes; /* payloads without a g_cls entry (table full): these stay */
#define CLS_CAP 8192u /* > VM max_classes (4096, below): open addressing stays sparse */
/* CE_GONE: not loaded (any more), but the entry stays: the probe chains run over it */
enum { CE_NONE = 0, CE_PENDING, CE_READY, CE_MISSING, CE_GONE };
typedef struct ClassEnt { u32 name; u8 state; OskStreamId sid; ClassNode *node, *pend; } ClassEnt;
static ClassEnt *g_cls; /* open addressing by name id */
static struct { u32 requests, sync_loads, sync_after_init, failed; int after_init; } g_cst;

static ClassEnt *cls_ent(u32 name, int create) {
    if (!g_cls) {
        if (!create) return NULL;
        g_cls = (ClassEnt *)calloc(CLS_CAP, sizeof(ClassEnt));
        if (!g_cls) return NULL;
        osk_mem_track(OSK_MEM_SCRIPT, (ptrdiff_t)(CLS_CAP * sizeof(ClassEnt)));
    }
    u32 m = CLS_CAP - 1;
    for (u32 i = (name * 2654435761u) & m, n = 0; n < CLS_CAP; i = (i + 1) & m, n++) {
        if (g_cls[i].name == name && g_cls[i].state) return &g_cls[i];
        if (!g_cls[i].state) {
            if (!create) return NULL;
            g_cls[i].name = name;
            return &g_cls[i];
        }
    }
    return NULL;
}

static void cls_keep(ClassEnt *c, ClassNode *n, u32 size) {
    n->next = NULL;
    n->size = size;
    osk_mem_track(OSK_MEM_SCRIPT, (ptrdiff_t)size);
    c->node = n;
    c->state = CE_READY;
}

static void on_class(void *user, OskStreamId id, OskResult r, void *dst, u32 size) {
    ClassNode *n = (ClassNode *)dst - 1;
    ClassEnt *c = cls_ent((u32)(uintptr_t)user, 0);
    if (!c || c->state != CE_PENDING || c->sid != id) { free(n); return; } /* cancelled */
    c->sid = 0;
    c->pend = NULL;
    if (r != OSK_OK) {
        OSK_LOGW("quest: class stream for name %u failed (result %d, %u bytes)", (unsigned)c->name, (int)r, (unsigned)size);
        free(n); c->state = CE_MISSING; g_cst.failed++; return;
    }
    cls_keep(c, n, size);
}

static int class_request(void *user, u32 name_id, u64 key) {
    (void)user;
    ClassEnt *c = cls_ent(name_id, 1);
    if (!c) return 1; /* table full: synchronous load */
    if (c->state == CE_READY || c->state == CE_MISSING) return 1;
    if (c->state == CE_PENDING) return 0;
    const OskPakEntry *e = G.scr ? osk_pak_find(G.scr, key) : NULL;
    if (!e) { c->state = CE_MISSING; return 1; }
    ClassNode *n = (ClassNode *)malloc(sizeof(ClassNode) + e->size);
    if (!n) return 1;
    c->sid = osk_stream_request_entry(G.scr, e, 0, n + 1, e->size, 0x7ffffe80u, on_class, (void *)(uintptr_t)name_id);
    if (!c->sid) { free(n); return 0; } /* pool full: ask again next time */
    c->pend = n;
    c->state = CE_PENDING;
    g_cst.requests++;
    return 0;
}

static const void *load_class(void *user, u32 name_id, u64 key, u32 *size) {
    (void)user;
    ClassEnt *c = cls_ent(name_id, 1);
    if (c && c->state == CE_PENDING) { /* needed now (save flush): take it from the IO thread or read it here */
        /* a read already in flight is left to finish: osk_stream_cancel would flag it and the callback would then
         * report OSK_STREAM_CANCELLED, which marked the class missing for good (HARDWARE 2de9efe: mgr01itemscript,
         * qf_mgr02_000266f2; the Mac's IO always finished first) */
        if (osk_stream_cancel_queued(c->sid) == 1) { /* not started: no callback, the buffer is ours */
            free(c->pend);
            c->pend = NULL;
            c->sid = 0;
            c->state = CE_GONE;
        } else {
            for (int spin = 0; c->state == CE_PENDING && spin < 200000; spin++) osk_stream_pump(1000);
        }
    }
    if (c && c->state == CE_READY) { *size = c->node->size; return c->node + 1; }
    if (c && c->state == CE_MISSING) return NULL;
    const OskPakEntry *e = G.scr ? osk_pak_find(G.scr, key) : NULL;
    if (!e) { OSK_LOGW("quest: class %u key %016llx not in scripts pak", (unsigned)name_id, (unsigned long long)key); return NULL; }
    ClassNode *n = (ClassNode *)malloc(sizeof(ClassNode) + e->size);
    if (!n) { OSK_LOGW("quest: class %u: out of memory (%u bytes)", (unsigned)name_id, (unsigned)e->size); return NULL; }
    s64 got = osk_pak_read_sync(G.scr, e, 0, n + 1, e->size);
    if (got != (s64)e->size) {
        OSK_LOGW("quest: class %u: read %lld of %u bytes", (unsigned)name_id, (long long)got, (unsigned)e->size);
        free(n);
        return NULL;
    }
    g_cst.sync_loads++;
    if (g_cst.after_init) g_cst.sync_after_init++;
    if (c) cls_keep(c, n, e->size);
    else {
        n->next = g_classes;
        n->size = e->size;
        g_classes = n;
        osk_mem_track(OSK_MEM_SCRIPT, (ptrdiff_t)e->size);
    }
    *size = e->size;
    return n + 1;
}

static void release_class(void *user, u32 name_id, u64 key) {
    (void)user, (void)key;
    ClassEnt *c = cls_ent(name_id, 0);
    if (!c || c->state != CE_READY) return;
    osk_mem_track(OSK_MEM_SCRIPT, -(ptrdiff_t)c->node->size);
    free(c->node);
    c->node = NULL;
    c->state = CE_GONE;
}

void osk_quest_class_load_stats(u32 *requests, u32 *sync_loads, u32 *sync_after_init) {
    if (requests) *requests = g_cst.requests;
    if (sync_loads) *sync_loads = g_cst.sync_loads;
    if (sync_after_init) *sync_after_init = g_cst.sync_after_init;
}

void osk_quest_app_default_config(OskQuestAppConfig *cfg) {
    memset(cfg, 0, sizeof *cfg);
    cfg->data_root = "";
    cfg->world_form_id = 0x3C;
    cfg->detail_radius = 2;
    cfg->vm_mem_kb = 4096;
    cfg->class_budget_kb = 2048; /* a new game holds 1.2 MB, all in use; the pak has 12 MB */
    cfg->start_game_quests = 1;
    cfg->instant_scenes = 0;          /* Q2: timed scenes (falls back to instant without SCEN data) */
    cfg->scene_phase_timeout = 20.f;
    cfg->timescale = 20.f;
    cfg->start_slice_us = 1000; /* 400 until 2026-12-10: a queue of radiant starts took 36 s */
    { /* OSK_QUEST_START_SLICE=<us> (HOST A/B; 0 = synchronous) */
        const char *e = getenv("OSK_QUEST_START_SLICE");
        if (e && *e) cfg->start_slice_us = (u32)strtoul(e, NULL, 10);
    }
}

/* What osk_quest_init reads whole, in its order, from 200 KB on: 31 of 35 MB of records.osk are among it. */
u32 osk_quest_app_ahead(OskPakAhead *out, u32 cap) {
    static const u32 k_rec[] = {OSK_FOURCC('Q', 'U', 'S', 'T'), OSK_FOURCC('R', 'E', 'F', 'L'), OSK_FOURCC('F', 'D', 'I', 'R'), OSK_FOURCC('N', 'P', 'C', '_'),
                                OSK_FOURCC('S', 'T', 'R', 'P'), OSK_FOURCC('C', 'N', 'D', 'P'), OSK_FOURCC('D', 'I', 'A', 'L'), OSK_FOURCC('I', 'N', 'F', 'O'),
                                OSK_FOURCC('S', 'C', 'E', 'N'), OSK_FOURCC('S', 'T', 'R', 'D'), OSK_FOURCC('S', 'C', 'A', 'X'), OSK_FOURCC('F', 'S', 'U', 'B')};
    static const u32 k_ai[] = {OSK_FOURCC('P', 'K', 'A', 'I'), OSK_FOURCC('A', 'I', 'C', 'N'), OSK_FOURCC('T', 'R', 'I', 'G'), OSK_FOURCC('R', 'G', 'N', 'P'), OSK_FOURCC('A', 'R', 'E', 'F')};
    static const u32 k_rec2[] = {OSK_FOURCC('O', 'B', 'N', 'D'), OSK_FOURCC('R', 'S', 'U', 'B')};
    u32 n = 0;
#define AHEAD(pak_, key_) do { if (n < cap) out[n++] = (OskPakAhead){pak_, key_}; } while (0)
    AHEAD("records.osk", OSK_PAK_AHEAD_OPEN);
    AHEAD("scripts.osk", OSK_PAK_AHEAD_OPEN);
    AHEAD("quest_ai.osk", OSK_PAK_AHEAD_OPEN);
    AHEAD("scripts.osk", OSK_PAK_AHEAD_ALL); /* the index, the bindings and some 600 classes of a few KB each */
    for (u32 i = 0; i < OSK_ARRAY_COUNT(k_rec); i++) AHEAD("records.osk", osk_synth_key(OSK_ASSET_RECORDS, OSK_REC_KIND_TABLE, k_rec[i], 0));
    for (u32 i = 0; i < OSK_ARRAY_COUNT(k_ai); i++) AHEAD("quest_ai.osk", osk_synth_key(OSK_ASSET_RECORDS, OSK_REC_KIND_TABLE, k_ai[i], 0));
    for (u32 i = 0; i < OSK_ARRAY_COUNT(k_rec2); i++) AHEAD("records.osk", osk_synth_key(OSK_ASSET_RECORDS, OSK_REC_KIND_TABLE, k_rec2[i], 0));
#undef AHEAD
    return n;
}

OskResult osk_quest_init(const OskQuestAppConfig *cfg) {
    memset(&G, 0, sizeof G);
    G.cfg = *cfg;
    char path[512];
    snprintf(path, sizeof path, "%srecords.osk", cfg->data_root);
    G.rec = osk_pak_mount(path);
    snprintf(path, sizeof path, "%sscripts.osk", cfg->data_root);
    G.scr = osk_pak_mount(path);
    if (!G.rec || !G.scr) {
        OSK_LOGW("quest: records.osk or scripts.osk missing, quests disabled");
        return OSK_ERR_NOT_FOUND;
    }
    u64 t0 = osk_time_us();
    u32 isz = 0, bsz = 0;
    void *index = read_entry(G.scr, osk_scr_index_key(), &isz);
    void *bind = read_entry(G.scr, osk_scr_bindings_key(), &bsz);
    if (!index || !bind) { OSK_LOGW("quest: scripts.osk has no index/bindings"); return OSK_ERR_FORMAT; }
    const char *bad = osk_scr_check_bindings(bind, bsz);
    if (bad) { OSK_LOGE("quest: scripts.osk is damaged (bindings: %s), quests disabled", bad); return OSK_ERR_FORMAT; }
    OskQuestConfig qc;
    osk_quest_default_config(&qc);
    qc.tables.qust = table(OSK_FOURCC('Q', 'U', 'S', 'T'));
    qc.tables.glob = table(OSK_FOURCC('G', 'L', 'O', 'B'));
    qc.tables.refl = table(OSK_FOURCC('R', 'E', 'F', 'L'));
    qc.tables.lctn = table(OSK_FOURCC('L', 'C', 'T', 'N'));
    qc.tables.fdir = table(OSK_FOURCC('F', 'D', 'I', 'R'));
    qc.tables.btyp = table(OSK_FOURCC('B', 'T', 'Y', 'P'));
    qc.tables.npc = table(OSK_FOURCC('N', 'P', 'C', '_'));
    qc.tables.lvln = table(OSK_FOURCC('L', 'V', 'L', 'N')); /* issue #22: 45 KB */
    qc.tables.agro = table(OSK_FOURCC('A', 'G', 'R', 'O')); /* 2 KB */
    qc.tables.clas = table(OSK_FOURCC('C', 'L', 'A', 'S')); /* 6 KB */
    qc.tables.alvl = table(OSK_FOURCC('A', 'L', 'V', 'L')); /* 80 KB */
    qc.tables.czon = table(OSK_FOURCC('C', 'Z', 'O', 'N')), qc.tables.eczn = table(OSK_FOURCC('E', 'C', 'Z', 'N'));
    qc.tables.fact = table(OSK_FOURCC('F', 'A', 'C', 'T'));
    qc.tables.strp = table(OSK_FOURCC('S', 'T', 'R', 'P'));
    /* Q2: conditions, dialogue, scenes, story manager (absent in older records.osk: features stay off) */
    qc.tables.cndp = table(OSK_FOURCC('C', 'N', 'D', 'P'));
    qc.tables.qcnd = table(OSK_FOURCC('Q', 'C', 'N', 'D'));
    qc.tables.dial = table(OSK_FOURCC('D', 'I', 'A', 'L'));
    qc.tables.info = table(OSK_FOURCC('I', 'N', 'F', 'O'));
    qc.tables.inso = table(OSK_FOURCC('I', 'N', 'S', 'O')); /* optional (records v13) */
    qc.tables.scen = table(OSK_FOURCC('S', 'C', 'E', 'N'));
    qc.tables.smnd = table(OSK_FOURCC('S', 'M', 'N', 'D'));
    qc.tables.vtyp = table(OSK_FOURCC('V', 'T', 'Y', 'P'));
    qc.tables.strd = table(OSK_FOURCC('S', 'T', 'R', 'D'));
    qc.tables.flst = table(OSK_FOURCC('F', 'L', 'S', 'T')); /* T-QUEST3 (newer records.osk) */
    qc.tables.xapr = table(OSK_FOURCC('X', 'A', 'P', 'R')); /* T-QUEST7 (newer records.osk; absent: levers move nothing) */
    qc.tables.xlrt = table(OSK_FOURCC('X', 'L', 'R', 'T')); /* optional (records v14) */
    qc.tables.scax = table(OSK_FOURCC('S', 'C', 'A', 'X')); /* optional (records.osk from 2026-12-13) */
    qc.tables.race = table(OSK_FOURCC('R', 'A', 'C', 'E')); /* issue #4: the player's voice type (optional) */
    qc.tables.xloc = table(OSK_FOURCC('X', 'L', 'O', 'C')); /* T-QUEST7 (newer records.osk; absent: slice cells only) */
    { /* T-QUEST6 (absent: HasKeyword on effects is false, packages conjure nothing) */
        if (!g_magic[0]) build_magic_index(&g_magic[0], &g_magic[1], &g_magic[2]);
        qc.tables.fkw = g_magic[0];
        qc.tables.summ = g_magic[1];
        qc.tables.sfx = g_magic[2]; /* T-QUEST8 */
    }
    if (!g_small[2]) { /* the charge enchanted weapons and staves hold (WEAP EAMT): the inventory's (osk_inv_set_charge_fn) */
        u8 *t = read_temp(OSK_FOURCC('F', 'S', 'U', 'B'));
        if (t && ((const OskRecTableHeader *)t)->row_size == sizeof(OskRecFsub)) {
            g_small[2] = small_table(t, NULL, 0, NULL, OSK_FOURCC('E', 'A', 'M', 'T'));
            g_small[3] = small_table(t, NULL, 0, NULL, OSK_FOURCC('T', 'W', 'A', 'T'));
            g_small[4] = small_table(t, &qc.tables.lctn, 1, NULL, OSK_FOURCC('N', 'A', 'M', '0'));
            g_small[6] = keyword_table(t);
            osk_style_index(&combat_melee, t);
        }
        free(t);
    }
    qc.tables.fsub = g_small[3];
    qc.tables.horse_marker = g_small[4];
    qc.tables.fkwd = g_small[6];
    if (!qc.tables.qust) { OSK_LOGW("quest: records.osk has no QUST table (re-run osk-records)"); return OSK_ERR_FORMAT; }
    /* T-QUEST: AI packages, triggers, doors (osk-questai). Absent: packages do not run (Q2 behaviour). */
    snprintf(path, sizeof path, "%squest_ai.osk", cfg->data_root);
    G.ai = osk_pak_mount(path);
    if (G.ai) {
        qc.tables.pkai = ai_table(OSK_FOURCC('P', 'K', 'A', 'I'));
        qc.tables.aicn = ai_table(OSK_FOURCC('A', 'I', 'C', 'N'));
        qc.tables.furn = ai_table(OSK_FOURCC('F', 'U', 'R', 'N')); /* T-QUEST8: optional */
        qc.tables.actv = ai_table(OSK_FOURCC('A', 'C', 'T', 'V')); /* T-QUEST8: optional */
        qc.tables.ncut = ai_table(OSK_FOURCC('N', 'C', 'U', 'T')); /* optional */
        qc.tables.trkw = ai_table(OSK_FOURCC('T', 'R', 'K', 'W')); /* optional */
        qc.tables.dest = ai_table(OSK_FOURCC('D', 'E', 'S', 'T')); /* T-QUEST8: optional */
        qc.tables.smhr = ai_table(OSK_FOURCC('S', 'M', 'H', 'R')); /* T-QUEST8: optional */
        qc.tables.rakw = ai_table(OSK_FOURCC('R', 'A', 'K', 'W')); /* T-QUEST8: optional */
        qc.tables.qafi = ai_table(OSK_FOURCC('Q', 'A', 'F', 'I')); /* T-QUEST8: optional */
        qc.tables.aist = ai_table(OSK_FOURCC('A', 'I', 'S', 'T')); /* T-QUEST8: optional */
        qc.tables.qapk = ai_table(OSK_FOURCC('Q', 'A', 'P', 'K'));
        qc.tables.scap = ai_table(OSK_FOURCC('S', 'C', 'A', 'P'));
        qc.tables.npkg = ai_table(OSK_FOURCC('N', 'P', 'K', 'G'));
        qc.tables.npec = ai_table(OSK_FOURCC('N', 'P', 'E', 'C')); /* optional */
        qc.tables.qaec = ai_table(OSK_FOURCC('Q', 'A', 'E', 'C')); /* optional */
        qc.tables.trig = ai_table(OSK_FOURCC('T', 'R', 'I', 'G'));
        qc.tables.door = ai_table(OSK_FOURCC('D', 'O', 'O', 'R'));
        qc.tables.dnav = ai_table(OSK_FOURCC('D', 'N', 'A', 'V')); /* issue #21: optional */
        qc.tables.rgnr = ai_table(OSK_FOURCC('R', 'G', 'N', 'R'));
        qc.tables.rgnp = ai_table(OSK_FOURCC('R', 'G', 'N', 'P'));
        qc.tables.aref = ai_table(OSK_FOURCC('A', 'R', 'E', 'F'));
        qc.tables.hrse = ai_table(OSK_FOURCC('H', 'R', 'S', 'E')); /* optional (quest_ai.osk before mounts: absent) */
        qc.tables.qafc = ai_table(OSK_FOURCC('Q', 'A', 'F', 'C')); /* optional (alias factions) */
        qc.tables.idlc = ai_table(OSK_FOURCC('I', 'D', 'L', 'C')); /* T-INTROVIS: optional (PlayIdle clips) */
        snprintf(path, sizeof path, "%sdoors.osk", cfg->data_root);
        OskPak *doors = osk_pak_mount(path); /* its meshes too */
        if (doors) {
            qc.tables.dran = read_table(doors, OSK_FOURCC('D', 'R', 'A', 'N'));
            qc.tables.drop = read_table(doors, OSK_FOURCC('D', 'R', 'O', 'P'));
            qc.tables.dxap = read_table(doors, OSK_FOURCC('D', 'X', 'A', 'P'));
        }
        if (!g_small[0]) {
            const void *const used[2] = {qc.tables.actv, qc.tables.dest};
            u8 *t = read_temp(OSK_FOURCC('O', 'B', 'N', 'D'));
            if (t && ((const OskRecTableHeader *)t)->row_size == sizeof(OskRecObnd)) g_small[0] = small_table(t, used, 2, bind, 0);
            free(t);
            t = read_temp(OSK_FOURCC('R', 'S', 'U', 'B'));
            if (t && ((const OskRecTableHeader *)t)->row_size == sizeof(OskRecFsub)) {
                g_small[1] = small_table(t, NULL, 0, NULL, OSK_FOURCC('X', 'A', 'P', 'D'));
                g_small[5] = small_table(t, NULL, 0, NULL, OSK_FOURCC('X', 'O', 'W', 'N'));
            }
            free(t);
        }
        qc.tables.obnd = g_small[0];
        qc.tables.rsub = g_small[1];
        qc.tables.actor_owner = g_small[5];
    } else OSK_LOGI("quest: no quest_ai.osk in the data root (AI packages, trigger volumes off)");

    G.vm_mem_size = (size_t)(cfg->vm_mem_kb ? cfg->vm_mem_kb : 4096) << 10;
    G.vm_mem = malloc(G.vm_mem_size);
    if (!G.vm_mem) return OSK_ERR_NOMEM;
    OskScriptConfig sc;
    memset(&sc, 0, sizeof sc);
    sc.mem = G.vm_mem;
    sc.mem_size = G.vm_mem_size;
    sc.max_events = 1024;
    /* T-QUEST6: a class keeps its slot when its payload goes, and the main quest alone loads more than 1024 (the VM default): the chain
     * filled the table during MQ301 and every later class (MQ304 / MQ305, Sovngarde) failed to load ("class table
     * full"). 4096 slots = 96 KB of the VM arena on the Vita (24-byte ClassRT). */
    sc.max_classes = 4096;
    sc.max_deferred = 512; /* a new game queues hundreds of start-up fragments while every thread is busy */
    sc.load_class = load_class;
    sc.release_class = release_class;
    sc.class_budget = cfg->class_budget_kb << 10;
    sc.class_request = class_request; /* T-P4: used once async classes are on (end of init) */
    sc.form_is_a = osk_quest_vm_form_is_a;
    sc.attach_on_demand = osk_quest_vm_attach_on_demand;
    sc.host_user = &G.vmu;
    G.vm = osk_script_vm_create(&sc, index, isz);
    if (!G.vm) return OSK_ERR_NOMEM;

    qc.vm = G.vm;
    qc.bindings = bind;
    qc.detail_radius = cfg->detail_radius;
    qc.timescale = cfg->timescale;
    qc.assume_loaded = cfg->assume_loaded;
    qc.instant_scenes = cfg->instant_scenes && !qc.tables.scen ? 1 : cfg->instant_scenes;
    qc.scene_phase_timeout = cfg->scene_phase_timeout;
    qc.start_slice_us = cfg->start_slice_us;
    G.qs_mem_size = osk_quest_sys_mem_size(&qc);
    G.qs_mem = malloc(G.qs_mem_size);
    if (!G.qs_mem) return OSK_ERR_NOMEM;
    osk_mem_track(OSK_MEM_SCRIPT, (ptrdiff_t)G.qs_mem_size);
    qc.mem = G.qs_mem;
    qc.mem_size = G.qs_mem_size;
    G.qs = osk_quest_sys_create(&qc);
    if (!G.qs) return OSK_ERR_GENERIC;
    G.vmu.sys = G.qs;
    install_row_callbacks(G.qs);
    alias_gifts(G.qs);
    if (cfg->start_game_quests) osk_quest_sys_start_game(G.qs, cfg->new_game_quest);
    else if (cfg->new_game_quest) osk_quest_start(G.qs, cfg->new_game_quest);
    G.ok = 1;
    /* T-P4: from here on class loads are streamed (the stream must be up; tools without it stay synchronous) */
    g_cst.after_init = 1;
    if (osk_stream_initialized()) osk_script_set_async_classes(G.vm, 1);
    OSK_LOGI("quest: init %.1f ms, data %u KB, VM %u KB, state %u KB", (double)(osk_time_us() - t0) / 1000.0,
             (unsigned)(G.held_bytes >> 10), (unsigned)(G.vm_mem_size >> 10), (unsigned)(G.qs_mem_size >> 10));
    return OSK_OK;
}

void osk_quest_update(f32 dt, const f32 player_pos[3], u32 budget_us) {
    if (!G.ok) return;
    osk_quest_sys_set_player(G.qs, player_pos, G.have_space ? G.world : G.cfg.world_form_id, G.have_space ? G.cell : 0);
    u64 t0 = osk_time_us();
    G.instr_total += osk_quest_sys_update(G.qs, dt, budget_us);
    G.last_us = (u32)(osk_time_us() - t0);
    if (G.last_us > G.peak_us) G.peak_us = G.last_us;
    G.sum_us += G.last_us;
    G.updates++;
    G.over1ms += G.last_us > 1000;
    G.over2ms += G.last_us > 2000;
    if (G.last_us > 1000 && (G.over1ms <= 32 || G.last_us > 8000)) { /* T-QSPIKE: which part (the first 32, and the long ones) */
        u32 p[4];
        osk_quest_update_parts(G.qs, p);
        OSK_LOGI("quest: update %u us (scenes %u, starts %u, AI %u, scripts %u)", G.last_us, p[0], p[1], p[2], p[3]);
    }
}

const char *osk_quest_hud_text(void) {
    if (!G.ok) return "";
    char obj[160];
    u32 q = 0;
    if (osk_quest_active_objective(G.qs, obj, sizeof obj, &q))
        snprintf(G.hud, sizeof G.hud, "quest %s: %s  (script %u us)", osk_quest_name(G.qs, q), obj, G.last_us);
    else {
        OskQuestStats s;
        osk_quest_sys_stats(G.qs, &s);
        snprintf(G.hud, sizeof G.hud, "quests running %u  stages %u  script %u us (peak %u)", s.quests_running, s.stages_set,
                 G.last_us, G.peak_us);
    }
    return G.hud;
}

OskQuestSys *osk_quest_app_sys(void) { return G.ok ? G.qs : NULL; }
u32 osk_quest_app_enchant_amount(u32 form) {
    if (!g_small[2]) return ~0u;
    const u32 *v = form ? osk_rec_fsub(g_small[2], form, OSK_FOURCC('E', 'A', 'M', 'T'), OSK_FSUB_NO_SCOPE, 0) : NULL;
    return v ? *v : 0u;
}
OskScriptVM *osk_quest_app_vm(void) { return G.ok ? G.vm : NULL; }

void osk_quest_shutdown(void) {
    if (G.ok && G.updates) {
        OskQuestQ2Stats q2;
        osk_quest_q2_stats(G.qs, &q2);
        OskScriptStats ss;
        osk_script_stats(G.vm, &ss);
        OSK_LOGI("script: %u threads at the end (%u waiting), %u at most", ss.stacks_live, ss.stacks_waiting, ss.stacks_peak);
        OSK_LOGI("quest: updates %llu avg %.1f us peak %u us, over 1 ms %u, over 2 ms %u | starts deferred %u (most updates %u, "
                 "longest fills %u us, longest slice %u us)", (unsigned long long)G.updates, (double)G.sum_us / (double)G.updates,
                 G.peak_us, G.over1ms, G.over2ms, q2.starts_deferred, q2.start_updates_max, q2.start_us_max, q2.start_run_us_max);
    }
    if (G.vm) osk_script_vm_destroy(G.vm);
    osk_mem_track(OSK_MEM_SCRIPT, -(ptrdiff_t)G.qs_mem_size);
    free(G.vm_mem);
    free(G.qs_mem);
    /* the paks stay mounted: the items, skills, combat and menus look their rows up in them, and keep the entries (freed
     * under them at every New Game until 2026-12-10) */
    for (u32 i = 0; g_cls && i < CLS_CAP; i++) /* T-P4: reads in flight write into class nodes */
        if (g_cls[i].state == CE_PENDING) {
            if (osk_stream_cancel_queued(g_cls[i].sid) == 1) { /* not started: no callback */
                free(g_cls[i].pend);
                g_cls[i].pend = NULL;
                g_cls[i].sid = 0;
                g_cls[i].state = CE_GONE;
            } else for (int spin = 0; g_cls[i].state == CE_PENDING && spin < 200000; spin++) osk_stream_pump(1000);
        }
    memset(&g_cst, 0, sizeof g_cst); /* the tables and classes stay (g_keep, g_cls) */
    memset(&G, 0, sizeof G);
}

/* The app is ending and unmounts the paks: what was kept of them goes too. g_keep knows a table by where its entry stood:
 * started again in the same process (tests), another table's entry could stand there. */
void osk_quest_app_forget(void) {
    for (u32 i = 0; i < g_nkeep; i++) {
        if (g_keep[i].p) osk_mem_track(OSK_MEM_SCRIPT, -(ptrdiff_t)g_keep[i].e->size);
        free(g_keep[i].p);
    }
    memset(g_keep, 0, sizeof g_keep);
    g_nkeep = 0;
    for (u32 i = 0; g_cls && i < CLS_CAP; i++) {
        if (g_cls[i].state == CE_PENDING) return; /* a read that never ended still writes there */
    }
    for (u32 i = 0; g_cls && i < CLS_CAP; i++) {
        if (g_cls[i].node) osk_mem_track(OSK_MEM_SCRIPT, -(ptrdiff_t)g_cls[i].node->size);
        free(g_cls[i].node);
    }
    if (g_cls) osk_mem_track(OSK_MEM_SCRIPT, -(ptrdiff_t)(CLS_CAP * sizeof(ClassEnt)));
    free(g_cls);
    g_cls = NULL;
    while (g_classes) {
        ClassNode *n = g_classes->next;
        osk_mem_track(OSK_MEM_SCRIPT, -(ptrdiff_t)g_classes->size);
        free(g_classes);
        g_classes = n;
    }
}
