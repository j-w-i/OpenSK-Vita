/* See ui_data.h. */
#include "ui/ui_data.h"

#include "game/skills.h"
#include "inventory/inventory.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static struct { char type[5]; u8 open; OskRecLookup t; } s_tab[64];
static struct { u32 fcc; u8 idx; } s_tab_cache[64];

const OskRecLookup *ui_tab(const char type[5]) {
    const u32 fc = OSK_FOURCC(type[0], type[1], type[2], type[3]);
    const u32 cs = (fc * 2654435761u) >> 26;
    if (s_tab_cache[cs].idx && s_tab_cache[cs].fcc == fc) {
        const u32 idx = s_tab_cache[cs].idx - 1u;
        return s_tab[idx].t.ok ? &s_tab[idx].t : NULL;
    }
    for (u32 i = 0; i < OSK_ARRAY_COUNT(s_tab); i++) {
        if (!s_tab[i].open) {
            memcpy(s_tab[i].type, type, 5);
            s_tab[i].open = 1;
            osk_rec_lookup_open(&s_tab[i].t, fc);
        }
        if (!memcmp(s_tab[i].type, type, 4)) {
            s_tab_cache[cs].fcc = fc;
            s_tab_cache[cs].idx = (u8)(i + 1u);
            return s_tab[i].t.ok ? &s_tab[i].t : NULL;
        }
    }
    return NULL;
}
static struct { const char *name; char text[164]; } s_text[96];
void ui_data_reset(void) {
    for (u32 i = 0; i < OSK_ARRAY_COUNT(s_tab); i++) {
        if (s_tab[i].open) osk_rec_lookup_close(&s_tab[i].t);
    }
    memset(s_text, 0, sizeof s_text);
    memset(s_tab, 0, sizeof s_tab);
    memset(s_tab_cache, 0, sizeof s_tab_cache);
}
int ui_row(const char type[5], u32 form, void *out, u32 size) {
    const OskRecLookup *t = ui_tab(type);
    memset(out, 0, size);
    return t && form && osk_rec_lookup_row(t, form, out, size);
}
f32 ui_gmst_f(const char *name, f32 fallback) {
    OskRecGmst g;
    if (!ui_row("GMST", osk_rec_edid_hash(name), &g, sizeof g)) return fallback;
    if (g.type == 'i') return (f32)g.v.i;
    return g.type == 'f' && isfinite(g.v.f) ? g.v.f : fallback;
}
const char *ui_text(const char *name, const char *fallback) {
    u32 i = 0;
    for (; i < OSK_ARRAY_COUNT(s_text) && s_text[i].name; i++)
        if (s_text[i].name == name || !strcmp(s_text[i].name, name)) return s_text[i].text[0] ? s_text[i].text : fallback;
    if (i == OSK_ARRAY_COUNT(s_text) || !ui_tab("GMST")) return fallback;
    OskRecGmst g;
    char *t = s_text[i].text;
    if (ui_row("GMST", osk_rec_edid_hash(name), &g, sizeof g) && g.type == 's') ui_strp(g.v.s, t, sizeof s_text[i].text);
    s_text[i].name = name;
    return t[0] ? t : fallback;
}
static void str_in(const char *pool, OskRecStr s, char *out, u32 cap) {
    const OskRecLookup *t = ui_tab(pool);
    out[0] = 0;
    if (t && s) osk_rec_lookup_str(t, s, out, cap);
}
void ui_strp(OskRecStr s, char *out, u32 cap) { str_in("STRP", s, out, cap); }
void ui_stru(OskRecStr s, char *out, u32 cap) { str_in("STRU", s, out, cap); }

static u32 forms_in(const OskRecLookup *t, OskRecList l, u32 *out, u32 cap) { return t ? osk_rec_lookup_list(t, l, 1, out, cap) : 0; }
int ui_item_in_list(u32 item, const char type[5], u32 flst) {
    OskRecItem it;
    OskRecList l;
    u32 kw[16], of[64];
    if (!ui_row("FLST", flst, &l, sizeof l)) return 0;
    const u32 n = forms_in(ui_tab("FLST"), l, of, 64);
    u8 row[96];
    if (!ui_row(type, item, row, sizeof row)) return 0;
    memcpy(&it, row, sizeof it);
    const u32 k = forms_in(ui_tab(type), it.keywords, kw, 16);
    for (u32 i = 0; i < n; i++) {
        if (of[i] == item) return 1;
        for (u32 j = 0; j < k; j++)
            if (kw[j] == of[i]) return 1;
    }
    return 0;
}

u32 ui_item_keywords(u32 item, u32 *out, u32 cap) {
    static const char k[][5] = {"WEAP", "ARMO", "AMMO", "MISC", "ALCH", "INGR", "BOOK", "SLGM"};
    for (u32 i = 0; i < OSK_ARRAY_COUNT(k); i++) {
        u8 row[96];
        OskRecItem it;
        if (!ui_row(k[i], item, row, sizeof row)) continue;
        memcpy(&it, row, sizeof it);
        return forms_in(ui_tab(k[i]), it.keywords, out, cap);
    }
    return 0;
}

void ui_spell_name(const OskUiSpell *s, char *out, u32 cap) {
    OskRecSpel sp;
    OskRecShou sh;
    out[0] = 0;
    if (s->kind == OSK_UI_SHOUT) {
        if (ui_row("SHOU", s->form, &sh, sizeof sh)) ui_strp(sh.name, out, cap);
    } else if (ui_row("SPEL", s->form, &sp, sizeof sp))
        ui_strp(sp.name, out, cap);
}
void ui_mgef_name(u32 mgef, char *out, u32 cap) {
    OskRecMgef m;
    out[0] = 0;
    if (ui_row("MGEF", mgef, &m, sizeof m)) ui_strp(m.name, out, cap);
}

typedef struct Out { char *s; u32 n, cap; } Out;
static void put(Out *o, const char *s, u32 len) {
    if (o->n + len + 1 > o->cap) return; /* whole pieces, so no tag is cut in half */
    memcpy(o->s + o->n, s, len);
    o->s[o->n += len] = 0;
}
static void number(Out *o, const char *s, u32 len) {
    char b[160];
    const int n = snprintf(b, sizeof b, UI_NUM_OPEN "%.*s" UI_NUM_CLOSE, (int)len, s);
    put(o, b, (u32)n);
}
static void numberf(Out *o, f32 v) {
    char b[24];
    number(o, b, (u32)snprintf(b, sizeof b, "%d", (int)(v + 0.5f)));
}

u32 ui_effects_text(const UiEffect *e, u32 n, char *out, u32 cap) {
    Out o = {out, 0, cap};
    u32 shown = 0;
    out[0] = 0;
    for (u32 i = 0; i < n; i++) {
        OskRecMgef m;
        OskRecMgtx x;
        char t[512];
        if (!ui_row("MGEF", e[i].mgef, &m, sizeof m) || (m.flags & OSK_MGEF_F_HIDE_IN_UI)) continue;
        t[0] = 0;
        if (ui_row("MGTX", e[i].mgef, &x, sizeof x)) ui_stru(x.desc, t, sizeof t);
        if (shown++) put(&o, " ", 1);
        if (!t[0]) { /* no sentence: "+3 Fire hazard 12 secs" */
            if (!(m.flags & OSK_MGEF_F_NO_MAGNITUDE) && e[i].mag > 0) {
                put(&o, m.flags & OSK_MGEF_F_DETRIMENTAL ? "-" : "+", 1);
                numberf(&o, e[i].mag);
                put(&o, " ", 1);
            }
            ui_strp(m.name, t, sizeof t);
            put(&o, t, (u32)strlen(t));
            if (!(m.flags & OSK_MGEF_F_NO_DURATION) && e[i].dur) {
                put(&o, " ", 1);
                numberf(&o, (f32)e[i].dur);
                put(&o, " secs", 5);
            }
            continue;
        }
        for (const char *p = t; *p;) {
            const char *a = strchr(p, '<'), *b = a ? strchr(a, '>') : NULL;
            if (!b) {
                put(&o, p, (u32)strlen(p));
                break;
            }
            put(&o, p, (u32)(a - p));
            if (!strncmp(a, "<mag>", 5) || !strncmp(a, "<Mag>", 5)) numberf(&o, e[i].mag);
            else if (!strncmp(a, "<dur>", 5) || !strncmp(a, "<Dur>", 5)) numberf(&o, (f32)e[i].dur);
            else if (!strncmp(a, "<area>", 6)) numberf(&o, (f32)e[i].area);
            else number(&o, a + 1, (u32)(b - a - 1));
            p = b + 1;
        }
    }
    return shown;
}

u32 ui_spell_effects(u32 spel, UiEffect *out, u32 cap) {
    OskRecSpel s;
    u32 raw[8 * 4];
    if (!ui_row("SPEL", spel, &s, sizeof s)) return 0;
    u32 n = osk_rec_lookup_list(ui_tab("SPEL"), s.effects, 4, raw, cap < 8 ? cap : 8), k = 0;
    for (u32 i = 0; i < n; i++) {
        if (s.cond_mask >> i & 1) continue; /* needs a perk */
        out[k].mgef = raw[i * 4];
        memcpy(&out[k].mag, &raw[i * 4 + 1], 4);
        out[k].area = raw[i * 4 + 2];
        out[k++].dur = raw[i * 4 + 3];
    }
    return k;
}

u32 ui_item_ench(u32 item) {
    const OskMadeItem *m = osk_item_made(item);
    OskRecWeap w;
    OskRecArmo a;
    if (m && m->ench) return m->ench;
    item = osk_item_base(item);
    if (ui_row("WEAP", item, &w, sizeof w)) return w.enchantment;
    return ui_row("ARMO", item, &a, sizeof a) ? a.enchantment : 0;
}
u32 ui_ench_effects(u32 ench, UiEffect *out, u32 cap) {
    OskRecEnch e;
    u32 raw[8 * 4];
    if (!ench || !ui_row("ENCH", ench, &e, sizeof e)) return 0;
    const u32 n = osk_rec_lookup_list(ui_tab("ENCH"), e.effects, 4, raw, cap < 8 ? cap : 8);
    for (u32 i = 0; i < n; i++) {
        out[i].mgef = raw[i * 4];
        memcpy(&out[i].mag, &raw[i * 4 + 1], 4);
        out[i].area = raw[i * 4 + 2];
        out[i].dur = raw[i * 4 + 3];
    }
    return n;
}

static u32 perk_prev_rank(u32 perk) {
    const OskRecLookup *pt = ui_tab("PTRE");
    if (!pt || !perk) return 0;
    for (u32 k = 0; k < OSK_SKILL_COUNT; k++) {
        OskRecTree row;
        u32 raw[24][6];
        if (!ui_row("PTRE", 0x44Cu + k, &row, sizeof row)) continue;
        const u32 n = osk_rec_lookup_list(pt, row.nodes, 6, raw[0], 24);
        for (u32 i = 0; i < n; i++) {
            u32 cur = raw[i][1], prev = 0;
            for (int r = 0; cur && r < 8; r++) {
                if (cur == perk) return prev;
                OskRecPerk p;
                if (!ui_row("PERK", cur, &p, sizeof p)) break;
                prev = cur;
                cur = p.next;
            }
        }
    }
    return 0;
}

int ui_perk_check(u32 perk, const OskPlayerSkills *skills, int (*has_perk)(u32), f32 *need_skill, u32 *need_perk) {
    if (need_skill) *need_skill = 0.f;
    if (need_perk) *need_perk = 0u;
    const OskRecLookup *tab = ui_tab("PERK");
    if (!tab) return -1;
    OskRecPerk p;
    if (!perk || !ui_row("PERK", perk, &p, sizeof p)) return 0;
    /* Enforce multi-rank NNAM chain order (fixes Skyrim.esm quirks like Experimenter Rank 3 checking Rank 1). */
    const u32 prev = perk_prev_rank(perk);
    int ok = 1;
    if (prev && !(has_perk && has_perk(prev))) {
        ok = 0;
        if (need_perk) *need_perk = prev;
    }
    u32 c[16][OSK_REC_COND_U32];
    const u32 n = osk_rec_lookup_list(tab, p.conds, OSK_REC_COND_U32, c[0], 16);
    int any = 0;
    u32 group_unmet_perk = 0;
    for (u32 i = 0; i < n; i++) {
        f32 v = 0.f, want = 0.f;
        memcpy(&want, &c[i][1], 4);
        const u32 fn = c[i][2] & 0xffffu;
        int handled = 1;
        switch (fn) {
        case 277: { /* GetBaseActorValue */
            const int av = (int)c[i][3];
            v = (skills && osk_av_is_skill(av)) ? osk_skills_base(skills, av - OSK_AV_FIRST_SKILL) : 15.f;
            if (need_skill && want > *need_skill) *need_skill = want;
            break;
        }
        case 14: { /* GetActorValue */
            const int av = (int)c[i][3];
            v = (skills && osk_av_is_skill(av)) ? osk_skills_value(skills, av - OSK_AV_FIRST_SKILL) : 15.f;
            if (need_skill && want > *need_skill) *need_skill = want;
            break;
        }
        case 448: /* HasPerk */
            v = (f32)((has_perk && has_perk(c[i][3])) ? 1 : 0);
            break;
        case 80: /* GetLevel */
            v = skills ? (f32)skills->level : 1.f;
            break;
        default:
            handled = 0;
            break;
        }
        static const int lt[] = {0, 1, 0, 0, 1, 1}, eq[] = {1, 0, 0, 1, 0, 1}, gt[] = {0, 1, 1, 1, 0, 0};
        const u32 op = ((c[i][0] & 0xffu) >> 5) < 6 ? ((c[i][0] & 0xffu) >> 5) : 0;
        const int pass = handled ? (v < want ? lt[op] : v > want ? gt[op] : eq[op]) : 1;
        any |= pass;
        if (!pass && fn == 448 && !group_unmet_perk) group_unmet_perk = c[i][3];
        if (!(c[i][0] & 1u) || i + 1 == n) { /* end of an OR group */
            if (!any) {
                ok = 0;
                if (need_perk && !*need_perk && group_unmet_perk) *need_perk = group_unmet_perk;
            }
            any = 0;
            group_unmet_perk = 0;
        }
    }
    return ok;
}
