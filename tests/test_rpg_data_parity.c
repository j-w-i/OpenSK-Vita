/* Skyrim LE data parity: the v1.7 record tables (converter + getters), default objects, game setting caches, the 164
 * actor values and their modifier layers, perk entry points, per-item extra data, merchants and staffs.
 *
 * Everything is synthetic: record tables are written by the small pak writer below, and the converter is given a plugin
 * made here (osk-records, when it is part of the build). When Skyrim.esm is found ($OSK_SKYRIM_DATA or the Steam
 * folder) it is converted to a temporary pak as well and known records of it are checked. */
#include <osk/actor_values.h>
#include <osk/hash.h>
#include <osk/pak.h>
#include <osk/records.h>
#include <osk/records_dialogue.h>
#include <osk/records_dobj.h>
#include <osk/records_ext.h>
#include <osk/records_magic.h>
#include <osk/records_parity.h>
#include <osk/records_quest.h>
#include <osk/records_ui.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "asset/pak.h"
#include "game/av_stack.h"
#include "game/combat_perks.h"
#include "game/crime.h"
#include "game/perk_engine.h"
#include "game/play_perks.h"
#include "game/player_combat.h"
#include "game/rec_lookup.h"
#include "game/stealth.h"
#include "inventory/inventory.h"

static int g_fail, g_checks;
#define CHECK(c)                                                                                      \
    do {                                                                                              \
        g_checks++;                                                                                   \
        if (!(c)) { g_fail++; fprintf(stderr, "CHECK failed %s:%d: %s\n", __FILE__, __LINE__, #c); }  \
    } while (0)
#define CHECK_EQ(a, b)                                                                                \
    do {                                                                                              \
        const long long a_ = (long long)(a), b_ = (long long)(b);                                     \
        g_checks++;                                                                                   \
        if (a_ != b_) { g_fail++; fprintf(stderr, "CHECK failed %s:%d: %s = %lld, want %s = %lld\n", __FILE__, __LINE__, #a, a_, #b, b_); } \
    } while (0)
#define CHECK_F(a, b)                                                                                 \
    do {                                                                                              \
        const double a_ = (double)(a), b_ = (double)(b);                                              \
        g_checks++;                                                                                   \
        if (!(fabs(a_ - b_) <= 1e-3)) { g_fail++; fprintf(stderr, "CHECK failed %s:%d: %s = %g, want %s = %g\n", __FILE__, __LINE__, #a, a_, #b, b_); } \
    } while (0)
#define CHECK_S(a, b) CHECK(!strcmp((a), (b)))
#define FCC(s) OSK_FOURCC((s)[0], (s)[1], (s)[2], (s)[3])
#define N_OF(a) ((u32)(sizeof(a) / sizeof((a)[0])))

static u32 fbits(f32 f) { u32 u; memcpy(&u, &f, 4); return u; }
static double now_s(void) { struct timespec t; timespec_get(&t, TIME_UTC); return (double)t.tv_sec + (double)t.tv_nsec * 1e-9; }

/* Heap use of a stretch of code: every malloc / free is reported by macOS's allocator; elsewhere it is not counted. */
#if defined(__APPLE__)
extern void (*malloc_logger)(uint32_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uint32_t);
static u32 g_heap_calls;
static void on_heap(uint32_t a, uintptr_t b, uintptr_t c, uintptr_t d, uintptr_t e, uint32_t f) {
    (void)a, (void)b, (void)c, (void)d, (void)e, (void)f;
    g_heap_calls++;
}
static void heap_watch(void) { g_heap_calls = 0; malloc_logger = on_heap; }
static u32 heap_done(void) { malloc_logger = NULL; return g_heap_calls; }
#else
static void heap_watch(void) {}
static u32 heap_done(void) { return 0; }
#endif

/* ------------------------------------------------------------------ bytes, tables, paks */
typedef struct Buf { u8 *p; u32 n, cap; } Buf;
static void b_put(Buf *b, const void *d, u32 n) {
    if (b->n + n > b->cap) {
        b->cap = (b->n + n) * 2 + 256;
        b->p = (u8 *)realloc(b->p, b->cap);
        if (!b->p) abort();
    }
    if (d) memcpy(b->p + b->n, d, n);
    else memset(b->p + b->n, 0, n);
    b->n += n;
}
static void b_u8(Buf *b, u32 v) { const u8 x = (u8)v; b_put(b, &x, 1); }
static void b_u16(Buf *b, u32 v) { const u16 x = (u16)v; b_put(b, &x, 2); }
static void b_u32(Buf *b, u32 v) { b_put(b, &v, 4); }
static void b_f32(Buf *b, f32 v) { b_put(b, &v, 4); }
static void b_align(Buf *b, u32 a) { if (b->n % a) b_put(b, NULL, a - b->n % a); }
static void b_free(Buf *b) { free(b->p); memset(b, 0, sizeof *b); }

#define PAK_MAX 48
typedef struct PakMaker { u64 key[PAK_MAX]; Buf data[PAK_MAX]; u32 n; Buf strp; } PakMaker;
static void pk_init(PakMaker *m) { memset(m, 0, sizeof *m); b_u8(&m->strp, 0); }
static u32 pk_str(PakMaker *m, const char *s) {
    const u32 at = m->strp.n;
    if (!s || !*s) return 0;
    b_put(&m->strp, s, (u32)strlen(s) + 1);
    return at;
}
static Buf *pk_entry(PakMaker *m, u32 table) {
    if (m->n == PAK_MAX) abort();
    m->key[m->n] = osk_synth_key(OSK_ASSET_RECORDS, OSK_REC_KIND_TABLE, table, 0);
    return &m->data[m->n++];
}

typedef struct Tab { u32 table, row, key_kind, n; Buf keys, rows, lists; } Tab;
static Tab tab(u32 table, u32 row) { Tab t; memset(&t, 0, sizeof t); t.table = table, t.row = row; return t; }
static void t_row(Tab *t, u32 key, const void *row) { b_u32(&t->keys, key); b_put(&t->rows, row, t->row); t->n++; }
static OskRecList t_list(Tab *t, const void *e, u32 count, u32 words) {
    while ((t->lists.n / 4) % words) b_u32(&t->lists, 0);
    OskRecList l = {t->lists.n / 4 / words, count};
    b_put(&t->lists, e, count * words * 4);
    return l;
}
static void t_done(PakMaker *m, Tab *t) {
    OskRecTableHeader h;
    Buf *o = pk_entry(m, t->table);
    u32 *order = (u32 *)malloc((t->n + 1) * sizeof(u32));
    const u32 *k = (const u32 *)(const void *)t->keys.p;
    for (u32 i = 0; i < t->n; i++) { /* insertion sort by key */
        u32 j = i;
        for (; j && k[order[j - 1]] > k[i]; j--) order[j] = order[j - 1];
        order[j] = i;
    }
    b_put(o, NULL, sizeof h);
    memset(&h, 0, sizeof h);
    h.magic = OSK_RECORDS_MAGIC, h.version = OSK_RECORDS_VERSION, h.key_kind = (u16)t->key_kind, h.rec_type = t->table;
    h.count = t->n, h.row_size = t->row, h.keys_offset = o->n;
    for (u32 i = 0; i < t->n; i++) b_u32(o, k[order[i]]);
    b_align(o, 16);
    h.rows_offset = o->n;
    for (u32 i = 0; i < t->n; i++) b_put(o, t->rows.p + order[i] * t->row, t->row);
    b_align(o, 16);
    h.lists_offset = o->n, h.lists_count = t->lists.n / 4;
    if (t->lists.n) b_put(o, t->lists.p, t->lists.n);
    b_align(o, 16);
    memcpy(o->p, &h, sizeof h);
    free(order);
    b_free(&t->keys), b_free(&t->rows), b_free(&t->lists);
}
static void pk_write(PakMaker *m, const char *path) {
    OskRecTableHeader sh;
    Buf *s = pk_entry(m, FCC("STRP")), f = {0}, toc = {0};
    memset(&sh, 0, sizeof sh);
    sh.magic = OSK_RECORDS_MAGIC, sh.version = OSK_RECORDS_VERSION, sh.rec_type = FCC("STRP");
    sh.count = m->strp.n, sh.row_size = 1, sh.rows_offset = 64;
    b_put(s, &sh, sizeof sh);
    b_put(s, m->strp.p, m->strp.n);
    b_align(s, 16);
    b_put(&f, NULL, sizeof(OskPakHeader));
    u8 used[PAK_MAX] = {0};
    for (u32 k = 0; k < m->n; k++) { /* by key */
        u32 at = PAK_MAX;
        for (u32 i = 0; i < m->n; i++) if (!used[i] && (at == PAK_MAX || m->key[i] < m->key[at])) at = i;
        used[at] = 1;
        b_align(&f, 64);
        OskPakEntry e;
        memset(&e, 0, sizeof e);
        e.key = m->key[at], e.offset = f.n, e.size = e.raw_size = m->data[at].n, e.type = OSK_ASSET_RECORDS, e.name_offset = 0xFFFFFFFFu;
        b_put(&toc, &e, sizeof e);
        b_put(&f, m->data[at].p, m->data[at].n);
    }
    b_align(&f, 64);
    OskPakHeader h;
    memset(&h, 0, sizeof h);
    h.magic = OSK_PAK_MAGIC, h.version = OSK_PAK_VERSION, h.header_size = sizeof h, h.entry_count = m->n, h.toc_offset = f.n;
    memcpy(f.p, &h, sizeof h);
    b_put(&f, toc.p, toc.n);
    FILE *o = fopen(path, "wb");
    CHECK(o && fwrite(f.p, 1, f.n, o) == f.n);
    if (o) fclose(o);
    for (u32 i = 0; i < m->n; i++) b_free(&m->data[i]);
    b_free(&f), b_free(&toc), b_free(&m->strp);
}

static char g_dir[512];
static const char *tmp_path(const char *name) {
    static char p[4][700];
    static u32 i;
    char *o = p[i++ & 3];
    snprintf(o, sizeof p[0], "%s/osk_rpg_parity_%s", g_dir, name);
    return o;
}
static const char *str(OskRecStr s) {
    static char b[4][128];
    static u32 i;
    char *o = b[i++ & 3];
    osk_rec_shared_str(s, o, sizeof b[0]);
    return o;
}
static void unmount(void) {
    osk_items_shutdown();
    osk_rec_shared_reset();
    osk_pak_unmount_all();
}

/* ------------------------------------------------------------------ 1. default objects, game settings, without data */
static u32 dobj_fallback(u32 slot) {
    switch (slot) {
#define F_(slot, id, name, a, b, c, d, type, form) case slot: return form;
    OSK_DOBJ_LIST(F_)
#undef F_
    }
    return 0;
}

static void test_no_tables(void) {
    static const u32 tags[] = {
#define T_(slot, id, name, a, b, c, d, type, form) OSK_FOURCC(a, b, c, d),
        OSK_DOBJ_LIST(T_)
#undef T_
    };
    static const u32 slots[] = {
#define S_(slot, id, name, a, b, c, d, type, form) slot,
        OSK_DOBJ_LIST(S_)
#undef S_
    };
    unmount();
    CHECK_EQ(N_OF(tags), 346);
    u32 filled = 0;
    for (u32 i = 0; i < N_OF(tags); i++) {
        CHECK_EQ(slots[i], i);
        for (u32 j = 0; j < i; j++) CHECK(tags[i] != tags[j]);
        CHECK_EQ(osk_rec_dobj(i), dobj_fallback(i)); /* a records.osk from before the table */
        CHECK(osk_rec_dobj_form_type(i) > 0);
        filled += osk_rec_dobj(i) != 0;
    }
    CHECK(filled > 250);
    /* Skyrim.esm / Update.esm */
    CHECK_EQ(osk_rec_dobj(OSK_DOBJ_GOLD), 0xF);
    CHECK_EQ(OSK_DOBJ_GOLD, 3);
    CHECK_EQ(osk_rec_dobj(OSK_DOBJ_LOCKPICK), 0xA);
    CHECK_EQ(OSK_DOBJ_LOCKPICK, 4);
    CHECK_EQ(osk_rec_dobj(0), 0x92C48);  /* werewolf spell */
    CHECK_EQ(osk_rec_dobj(27), 0x12F16); /* footstep set */
    CHECK_EQ(osk_rec_dobj(OSK_DOBJ_SKYRIM_WORLDSPACE), 0x3C);
    CHECK_EQ(osk_rec_dobj(346), 0);
    CHECK_EQ(osk_rec_dobj(0xFFFFFFFFu), 0);
    CHECK_EQ(osk_rec_dobj_form_type(346), -1);
    CHECK_EQ(osk_rec_dobj_by_tag(FCC("GOLD")), 0xF);
    CHECK_EQ(osk_rec_dobj_by_tag(FCC("ZZZZ")), 0);

    /* nothing of the new tables: no data, no crash */
    u32 n = 7;
    CHECK(!osk_rec_rela(1) && !osk_rec_astp(1) && !osk_rec_lcrt(1) && !osk_rec_aact(1) && !osk_rec_bptd(1) && !osk_rec_dual(1));
    CHECK(!osk_rec_efsh(1) && !osk_rec_rfct(1) && !osk_rec_anio(1) && !osk_rec_cams(1) && !osk_rec_cpth(1) && !osk_rec_fstp(1));
    CHECK(!osk_rec_eyes(1) && !osk_rec_facx(1) && !osk_rec_dise(1));
    CHECK(!osk_rec_bptd_parts(1, &n));
    CHECK_EQ(n, 0);
    n = 7;
    CHECK(!osk_rec_fsts(1, OSK_FSTS_RUN, &n) && !n);
    CHECK_EQ(osk_rec_relationship_rank(1, 2), 0);
    CHECK_F(osk_rec_gmst_f32("fJumpHeightMin", 76.f), 76.f);
    OskRecGmstCache c = {0};
    CHECK_F(osk_rec_gmst_f32_cached(&c, "fJumpHeightMin", 76.f), 76.f);
    CHECK(osk_perk_table() == NULL);
}

static void test_gmst_and_dobj_table(void) {
    PakMaker m;
    pk_init(&m);
    Tab g = tab(FCC("GMST"), sizeof(OskRecGmst)), d = tab(FCC("DOBJ"), sizeof(OskRecDobj));
    g.key_kind = OSK_REC_KEY_EDID_HASH;
    static const struct { const char *n; char t; f32 f; s32 i; } gs[] = {
        {"fDiffMultHPToPCN", 'f', 1.5f, 0}, {"iDaysToRespawnVendor", 'i', 0.f, 3}, {"sYes", 's', 0.f, 1}, {"bOn", 'b', 0.f, 1}};
    for (u32 i = 0; i < N_OF(gs); i++) {
        OskRecGmst r;
        memset(&r, 0, sizeof r);
        r.form_id = 0x100 + i, r.name = pk_str(&m, gs[i].n), r.type = (u8)gs[i].t;
        if (gs[i].t == 'f') r.v.f = gs[i].f;
        else r.v.i = gs[i].i;
        t_row(&g, osk_rec_edid_hash(gs[i].n), &r);
    }
    t_done(&m, &g);
    d.key_kind = OSK_REC_KEY_DOBJ_SLOT;
    for (u32 i = 0; i < OSK_DOBJ_COUNT; i++) {
        const OskRecDobj r = {i == OSK_DOBJ_GOLD ? 0x01000ABCu : i == OSK_DOBJ_LOCKPICK ? 0u : 0x5000u + i, 0};
        t_row(&d, i, &r);
    }
    t_done(&m, &d);
    const char *path = tmp_path("gmst.osk");
    pk_write(&m, path);

    static OskRecGmstCache cf, ci, cmiss;
    CHECK_F(osk_rec_gmst_f32_cached(&cf, "fDiffMultHPToPCN", 9.f), 9.f); /* before the pak is there */
    CHECK(osk_pak_mount(path) != NULL);
    osk_rec_shared_reset();
    for (int k = 0; k < 2; k++) {
        CHECK_F(osk_rec_gmst_f32_cached(&cf, "fDiffMultHPToPCN", 9.f), 1.5f);
        CHECK_EQ(osk_rec_gmst_i32_cached(&ci, "iDaysToRespawnVendor", 2), 3);
        CHECK_F(osk_rec_gmst_f32_cached(&cmiss, "fNoSuchSetting", 4.f), 4.f);
    }
    CHECK_EQ(osk_rec_gmst_i32("fDiffMultHPToPCN", 0), 1);
    CHECK_F(osk_rec_gmst_f32("iDaysToRespawnVendor", 0.f), 3.f);
    CHECK_F(osk_rec_gmst_f32("FDIFFMULTHPTOPCN", 0.f), 1.5f); /* names are case-insensitive */
    CHECK_F(osk_rec_gmst_f32("sYes", 8.f), 8.f);

    heap_watch();
    const double t0 = now_s();
    f32 sum = 0.f;
    for (u32 i = 0; i < 10000000u; i++) sum += osk_rec_gmst_f32_cached(&cf, "fDiffMultHPToPCN", 1.f);
    const double dt = now_s() - t0;
    CHECK_EQ(heap_done(), 0);
    CHECK(sum > 0.f);
    printf("cached game setting: %.2f ns\n", dt * 100.0);

    CHECK_EQ(osk_rec_dobj(OSK_DOBJ_GOLD), 0x01000ABC);
    CHECK_EQ(osk_rec_dobj(OSK_DOBJ_LOCKPICK), 0); /* the table counts, also where it is empty */
    CHECK_EQ(osk_rec_dobj(345), 0x5000 + 345);
    CHECK_EQ(osk_rec_dobj_by_tag(FCC("GOLD")), 0x01000ABC);
    unmount();
    CHECK_EQ(osk_rec_dobj(OSK_DOBJ_GOLD), 0xF);
    CHECK_F(osk_rec_gmst_f32_cached(&cf, "fDiffMultHPToPCN", 9.f), 9.f);
    remove(path);
}

/* ------------------------------------------------------------------ 2. the converter: a plugin of every new record */
#ifdef OSK_RECORDS_EXE
static u32 sub_begin(Buf *b, const char *tag) { b_put(b, tag, 4); b_u16(b, 0); return b->n; }
static void sub_end(Buf *b, u32 at) { const u16 n = (u16)(b->n - at); memcpy(b->p + at - 2, &n, 2); }
static void sub_raw(Buf *b, const char *tag, const void *d, u32 n) { const u32 at = sub_begin(b, tag); b_put(b, d, n); sub_end(b, at); }
static void sub_z(Buf *b, const char *tag, const char *s) { sub_raw(b, tag, s, (u32)strlen(s) + 1); }
static void sub_u32(Buf *b, const char *tag, u32 v) { sub_raw(b, tag, &v, 4); }
static void sub_u8(Buf *b, const char *tag, u32 v) { const u8 x = (u8)v; sub_raw(b, tag, &x, 1); }
static void sub_ctda(Buf *b, u32 type, f32 value, u32 func, u32 p1, u32 run_on, u32 ref) {
    const u32 at = sub_begin(b, "CTDA");
    b_u32(b, type), b_f32(b, value), b_u32(b, func), b_u32(b, p1), b_u32(b, 0), b_u32(b, run_on), b_u32(b, ref), b_u32(b, 0xFFFFFFFFu);
    sub_end(b, at);
}
static u32 rec_begin(Buf *b, const char *type, u32 form, u32 flags) {
    b_put(b, type, 4), b_u32(b, 0), b_u32(b, flags), b_u32(b, form), b_u32(b, 0), b_u16(b, 40), b_u16(b, 0);
    return b->n;
}
static void rec_end(Buf *b, u32 at) { const u32 n = b->n - at; memcpy(b->p + at - 20, &n, 4); }
static u32 grp_begin(Buf *b, const char *type) {
    const u32 at = b->n;
    b_put(b, "GRUP", 4), b_u32(b, 0), b_put(b, type, 4), b_u32(b, 0), b_u32(b, 0), b_u32(b, 0);
    return at;
}
static void grp_end(Buf *b, u32 at) { const u32 n = b->n - at; memcpy(b->p + at + 4, &n, 4); }
#define GROUP(b, type, ...) do { const u32 g_ = grp_begin(b, type); __VA_ARGS__; grp_end(b, g_); } while (0)
#define RECORD(b, type, form, ...) do { const u32 r_ = rec_begin(b, type, form, 0); __VA_ARGS__; rec_end(b, r_); } while (0)

static void plugin_head(Buf *b, const char *master) {
    const u32 r = rec_begin(b, "TES4", 0, master ? 0u : 1u), s = sub_begin(b, "HEDR");
    b_f32(b, 1.7f), b_u32(b, 64), b_u32(b, 0x800);
    sub_end(b, s);
    if (master) { const u64 z = 0; sub_z(b, "MAST", master); sub_raw(b, "DATA", &z, 8); }
    rec_end(b, r);
}
static void write_file(const char *path, Buf *b) {
    FILE *f = fopen(path, "wb");
    CHECK(f && fwrite(b->p, 1, b->n, f) == b->n);
    if (f) fclose(f);
    b_free(b);
}
static int run_converter(const char *data, const char *plugins, const char *out) {
    char cmd[4096];
#ifdef _WIN32
    snprintf(cmd, sizeof cmd, "\"\"%s\" --data \"%s\" --plugins %s --out \"%s\" >NUL\"", OSK_RECORDS_EXE, data, plugins, out);
#else
    snprintf(cmd, sizeof cmd, "'%s' --data '%s' --plugins %s --out '%s' >/dev/null", OSK_RECORDS_EXE, data, plugins, out);
#endif
    return system(cmd);
}
static void remove_outputs(void) {
    static const char *const n[] = {"records.osk", "actor_records.osk", "records_report.txt", "actors_meshes_needed.txt",
                                    "actors_placements.csv", "actors_static_needed.txt"};
    char p[700];
    for (u32 i = 0; i < N_OF(n); i++) snprintf(p, sizeof p, "%s/%s", g_dir, n[i]), remove(p);
}

static u8 g_efsh[400];
static void make_plugins(void) {
    Buf b = {0};
    u32 s;
    plugin_head(&b, NULL);
    GROUP(&b, "ASTP", RECORD(&b, "ASTP", 0x801, {
        sub_z(&b, "EDID", "Parent"); sub_z(&b, "MPRT", "Father"); sub_z(&b, "FPRT", "Mother"); sub_z(&b, "MCHT", "Son");
        sub_z(&b, "FCHT", "Daughter"); sub_u32(&b, "DATA", 1);
    }));
    GROUP(&b, "RELA", {
        RECORD(&b, "RELA", 0x810, {
            sub_z(&b, "EDID", "RelA"); s = sub_begin(&b, "DATA");
            b_u32(&b, 0x901), b_u32(&b, 0x902), b_u16(&b, OSK_RELA_LOVER), b_u8(&b, 0), b_u8(&b, OSK_RELA_F_SECRET), b_u32(&b, 0x801);
            sub_end(&b, s);
        });
        RECORD(&b, "RELA", 0x811, {
            s = sub_begin(&b, "DATA");
            b_u32(&b, 0x903), b_u32(&b, 0x901), b_u16(&b, OSK_RELA_ARCHNEMESIS), b_u16(&b, 0), b_u32(&b, 0);
            sub_end(&b, s);
        });
    });
    GROUP(&b, "LCRT", RECORD(&b, "LCRT", 0x820, { sub_z(&b, "EDID", "Boss"); sub_u32(&b, "CNAM", 0x000000FFu); }));
    GROUP(&b, "AACT", RECORD(&b, "AACT", 0x821, { sub_z(&b, "EDID", "ActionJump"); sub_u32(&b, "CNAM", 0x00FF8000u); }));
    GROUP(&b, "BPTD", RECORD(&b, "BPTD", 0x830, {
        sub_z(&b, "EDID", "Body"); sub_z(&b, "MODL", "Actors\\Character\\skeleton.nif");
        sub_z(&b, "BPTN", "Torso"); sub_z(&b, "BPNN", "NPC Spine [Spn0]"); sub_z(&b, "BPNT", "NPC Spine2 [Spn2]");
        s = sub_begin(&b, "BPND");
        b_f32(&b, 1.f), b_u8(&b, 0), b_u8(&b, OSK_BPART_TORSO), b_u8(&b, 100), b_u8(&b, 0xFF), b_put(&b, NULL, 76);
        sub_end(&b, s);
        sub_z(&b, "NAM1", ""); sub_z(&b, "NAM4", "");
        sub_z(&b, "BPTN", "Head"); sub_z(&b, "BPNN", "NPC Head [Head]"); sub_z(&b, "BPNI", "NPC Neck [Neck]");
        s = sub_begin(&b, "BPND");
        b_f32(&b, 1.5f), b_u8(&b, OSK_BPND_F_SEVERABLE | OSK_BPND_F_EXPLODABLE | OSK_BPND_F_IS_HEAD), b_u8(&b, OSK_BPART_HEAD);
        b_u8(&b, 20), b_u8(&b, 46), b_u8(&b, 9), b_u8(&b, 35), b_u16(&b, 3);
        b_u32(&b, 0xA01), b_u32(&b, 0xA02), b_f32(&b, 90.f), b_f32(&b, 0.5f), b_u32(&b, 4), b_u32(&b, 0xA03), b_u32(&b, 0xA04);
        b_f32(&b, 2.f);
        for (int i = 1; i <= 6; i++) b_f32(&b, (f32)i);
        b_u32(&b, 0xA05), b_u32(&b, 0xA06), b_u8(&b, 7), b_u8(&b, 8), b_u16(&b, 0), b_f32(&b, 1.25f);
        sub_end(&b, s);
        sub_z(&b, "NAM1", "Gore\\HeadGore.nif"); sub_z(&b, "NAM4", "GoreBone");
    }));
    GROUP(&b, "DUAL", RECORD(&b, "DUAL", 0x840, {
        s = sub_begin(&b, "DATA");
        for (u32 i = 0; i < 5; i++) b_u32(&b, 0xB01 + i);
        b_u32(&b, 5);
        sub_end(&b, s);
    }));
    for (u32 i = 0; i < sizeof g_efsh; i++) g_efsh[i] = (u8)(i * 7 + 1);
    memcpy(g_efsh + 244, &(u32){0xC01}, 4);
    memcpy(g_efsh + 308, &(u32){0xC02}, 4);
    GROUP(&b, "EFSH", {
        RECORD(&b, "EFSH", 0x850, {
            sub_z(&b, "ICON", "Effects\\Fill.dds"); sub_z(&b, "ICO2", "Effects\\Particle.dds"); sub_z(&b, "NAM7", "Effects\\Holes.dds");
            sub_z(&b, "NAM8", "Effects\\PalA.dds"); sub_z(&b, "NAM9", "Effects\\PalB.dds"); sub_raw(&b, "DATA", g_efsh, 400);
        });
        RECORD(&b, "EFSH", 0x851, sub_raw(&b, "DATA", g_efsh, 308)); /* an older, shorter record */
    });
    GROUP(&b, "RFCT", RECORD(&b, "RFCT", 0x860, { const u32 d[3] = {0xB04, 0x850, 6}; sub_raw(&b, "DATA", d, 12); }));
    GROUP(&b, "ANIO", RECORD(&b, "ANIO", 0x861, { sub_z(&b, "MODL", "AnimObjects\\Broom.nif"); sub_z(&b, "BNAM", "AnimObjectUnequip"); }));
    GROUP(&b, "CAMS", {
        RECORD(&b, "CAMS", 0x870, {
            sub_z(&b, "MODL", "Cameras\\Shot.nif"); s = sub_begin(&b, "DATA");
            b_u32(&b, OSK_CAMS_ACT_HIT), b_u32(&b, OSK_CAMS_AT_TARGET), b_u32(&b, OSK_CAMS_AT_PROJECTILE), b_u32(&b, 0x21);
            for (u32 i = 0; i < 7; i++) b_f32(&b, 0.5f + (f32)i);
            sub_end(&b, s);
            sub_u32(&b, "MNAM", 0xD01);
        });
        RECORD(&b, "CAMS", 0x871, { s = sub_begin(&b, "DATA"); b_put(&b, NULL, 36), b_f32(&b, 0.25f); sub_end(&b, s); });
    });
    GROUP(&b, "CPTH", RECORD(&b, "CPTH", 0x880, {
        const u32 a[2] = {0x881, 0x882};
        sub_ctda(&b, (OSK_COND_GE << 5) | OSK_COND_F_OR, 0.5f, 77, 0, OSK_COND_RUN_TARGET, 0);
        sub_raw(&b, "ANAM", a, 8); sub_u8(&b, "DATA", 0x82); sub_u32(&b, "SNAM", 0x870); sub_u32(&b, "SNAM", 0x871);
    }));
    GROUP(&b, "FSTP", {
        RECORD(&b, "FSTP", 0x890, { sub_u32(&b, "DATA", 0xE01); sub_z(&b, "ANAM", "FootLeft"); });
        RECORD(&b, "FSTP", 0x891, { sub_u32(&b, "DATA", 0xE02); sub_z(&b, "ANAM", "FootRight"); });
    });
    GROUP(&b, "FSTS", RECORD(&b, "FSTS", 0x892, {
        const u32 n[5] = {2, 1, 0, 0, 1}, f[4] = {0x890, 0x891, 0x891, 0x890};
        sub_raw(&b, "XCNT", n, 20); sub_raw(&b, "DATA", f, 16);
    }));
    GROUP(&b, "EYES", RECORD(&b, "EYES", 0x8A0, {
        sub_z(&b, "FULL", "Ice Blue"); sub_z(&b, "ICON", "Actors\\Character\\Eyes\\EyeIce.dds"); sub_u8(&b, "DATA", 3);
    }));
    GROUP(&b, "FACT", {
        RECORD(&b, "FACT", 0x8B0, {
            sub_z(&b, "EDID", "ServicesShop"); sub_z(&b, "FULL", "Shop"); sub_u32(&b, "DATA", OSK_FACT_F_VENDOR | OSK_FACT_F_TRACK_CRIME);
            sub_u32(&b, "JAIL", 0xF01); sub_u32(&b, "WAIT", 0xF02); sub_u32(&b, "STOL", 0xF03); sub_u32(&b, "PLCN", 0xF04);
            sub_u32(&b, "CRGR", 0xF05); sub_u32(&b, "JOUT", 0xF06);
            s = sub_begin(&b, "CRVA");
            b_u8(&b, 1), b_u8(&b, 1), b_u16(&b, 1000), b_u16(&b, 40), b_u16(&b, 5), b_u16(&b, 25), b_u16(&b, 0), b_f32(&b, 0.5f);
            b_u16(&b, 100), b_u16(&b, 1001);
            sub_end(&b, s);
            sub_u32(&b, "RNAM", 0); sub_z(&b, "MNAM", "Brother"); sub_z(&b, "FNAM", "Sister"); sub_u32(&b, "RNAM", 1); sub_z(&b, "MNAM", "Elder");
            sub_u32(&b, "VEND", 0xF07); sub_u32(&b, "VENC", 0xF08);
            s = sub_begin(&b, "VENV");
            b_u16(&b, 8), b_u16(&b, 20), b_u16(&b, 512), b_u16(&b, 0), b_u8(&b, 1), b_u8(&b, 1), b_u16(&b, 0);
            sub_end(&b, s);
            const u32 l[3] = {OSK_PLVD_IN_CELL, 0xF09, 256};
            sub_raw(&b, "PLVD", l, 12);
            sub_ctda(&b, OSK_COND_EQ << 5, 1.f, 58, 0, 0, 0);
        });
        RECORD(&b, "FACT", 0x8B1, { /* the 12-byte crime values of old plugins */
            sub_u32(&b, "DATA", 0); s = sub_begin(&b, "CRVA");
            b_u8(&b, 1), b_u8(&b, 0), b_u16(&b, 7), b_put(&b, NULL, 8);
            sub_end(&b, s);
        });
    });
    GROUP(&b, "MGEF", RECORD(&b, "MGEF", 0x8C0, {
        u8 d[152] = {0};
        memcpy(d, &(u32){0x4}, 4);
        memcpy(d + 60, &(f32){0.5f}, 4);
        memcpy(d + 64, &(u32){35}, 4);
        memcpy(d + 68, &(u32){OSK_AV_IDX_STAMINA}, 4);
        memcpy(d + 88, &(u32){OSK_AV_IDX_MAGICKA}, 4);
        sub_z(&b, "EDID", "DiseaseFx"); sub_raw(&b, "DATA", d, sizeof d);
    }));
    GROUP(&b, "SPEL", {
        for (u32 k = 0; k < 2; k++) RECORD(&b, "SPEL", 0x8D0 + k, {
            sub_z(&b, "EDID", k ? "Ability" : "DiseaseRockjoint"); sub_z(&b, "FULL", "Rockjoint"); sub_z(&b, "DESC", "Melee 25% worse.");
            s = sub_begin(&b, "SPIT");
            b_u32(&b, 11), b_u32(&b, 1), b_u32(&b, k ? 4 : OSK_SPEL_DISEASE), b_f32(&b, 0.f), b_put(&b, NULL, 20);
            sub_end(&b, s);
            for (u32 e = 0; e < 2; e++) {
                const u32 fx[3] = {fbits(25.f + (f32)e), 1 + e, 60 * e};
                sub_u32(&b, "EFID", 0x8C0); sub_raw(&b, "EFIT", fx, 12);
                if (e) sub_ctda(&b, OSK_COND_EQ << 5, 1.f, 72, 0x14, 0, 0);
            }
        });
    });
    GROUP(&b, "DOBJ", RECORD(&b, "DOBJ", 0x31, {
        s = sub_begin(&b, "DNAM");
        b_put(&b, "GOLD", 4), b_u32(&b, 0x700), b_put(&b, "LKPK", 4), b_u32(&b, 0x701), b_put(&b, "KWSP", 4), b_u32(&b, 0x3C), b_put(&b, NULL, 8);
        sub_end(&b, s);
    }));
    GROUP(&b, "PERK", RECORD(&b, "PERK", 0x8E0, {
        const u8 d[5] = {0, 0, 1, 1, 0};
        sub_z(&b, "EDID", "TestPerk"); sub_z(&b, "FULL", "Test"); sub_ctda(&b, OSK_COND_GE << 5, 20.f, 277, 6, 0, 0); sub_raw(&b, "DATA", d, 5);
        sub_u32(&b, "NNAM", 0x8E1);
        { const u8 e[3] = {OSK_PERK_ENTRY_QUEST, 0, 0}; u8 q[8] = {0x21, 0, 0, 0, 60, 0, 0, 0}; sub_raw(&b, "PRKE", e, 3); sub_raw(&b, "DATA", q, 8); sub_raw(&b, "PRKF", NULL, 0); }
        { const u8 e[3] = {OSK_PERK_ENTRY_ABILITY, 0, 0}; sub_raw(&b, "PRKE", e, 3); sub_u32(&b, "DATA", 0x8D1); sub_raw(&b, "PRKF", NULL, 0); }
        {
            const u8 e[3] = {OSK_PERK_ENTRY_POINT, 0, 9}, p[3] = {OSK_EP_MOD_ATTACK_DAMAGE, OSK_EPF_MULTIPLY, 3};
            sub_raw(&b, "PRKE", e, 3); sub_raw(&b, "DATA", p, 3); sub_u8(&b, "PRKC", 1);
            sub_ctda(&b, (OSK_COND_EQ << 5) | OSK_COND_F_OR, 1.f, 182, 0x1E711, 0, 0);
            sub_ctda(&b, OSK_COND_EQ << 5, 1.f, 182, 0x1E714, 0, 0);
            sub_u8(&b, "EPFT", OSK_PERK_PARAM_FLOAT); sub_u32(&b, "EPFD", fbits(1.4f)); sub_raw(&b, "PRKF", NULL, 0);
        }
        {
            const u8 e[3] = {OSK_PERK_ENTRY_POINT, 1, 0}, p[3] = {OSK_EP_MODIFY_BUY_PRICES, OSK_EPF_MULTIPLY_1_PLUS_AV_MULT, 2};
            const u32 v[2] = {fbits((f32)OSK_AV_SPEECHCRAFT), fbits(-0.005f)};
            sub_raw(&b, "PRKE", e, 3); sub_raw(&b, "DATA", p, 3); sub_u8(&b, "EPFT", OSK_PERK_PARAM_FLOAT2); sub_raw(&b, "EPFD", v, 8);
            sub_raw(&b, "PRKF", NULL, 0);
        }
        { /* Paralyzing Strike's, byte for byte but for the spell: kind 5 is a spell */
            const u8 e[3] = {2, 0, 0}, p[3] = {0x33, 0x0A, 3};
            sub_raw(&b, "PRKE", e, 3); sub_raw(&b, "DATA", p, 3); sub_u8(&b, "EPFT", 5); sub_u32(&b, "EPFD", 0x8D1); sub_raw(&b, "PRKF", NULL, 0);
        }
    }));
    write_file(tmp_path("Test.esm"), &b);

    plugin_head(&b, "osk_rpg_parity_Test.esm");
    GROUP(&b, "DOBJ", RECORD(&b, "DOBJ", 0x31, { /* overrides one tag, keeps the others */
        s = sub_begin(&b, "DNAM"); b_put(&b, "GOLD", 4), b_u32(&b, 0x01000888), sub_end(&b, s);
    }));
    write_file(tmp_path("Patch.esp"), &b);
}

static void test_converter(void) {
    char out[700];
    u32 n;
    make_plugins();
    remove_outputs();
    snprintf(out, sizeof out, "%s/records.osk", g_dir);
    /* what another converter put into the pak, and a table nobody knows, must survive */
    PakMaker m;
    pk_init(&m);
    Tab z = tab(FCC("ZZZZ"), 4);
    t_row(&z, 5, &(u32){55});
    t_done(&m, &z);
    pk_write(&m, out);
    CHECK_EQ(run_converter(g_dir, "osk_rpg_parity_Test.esm,osk_rpg_parity_Patch.esp", out), 0);
    if (!osk_pak_mount(out)) { CHECK(!"no records.osk"); return; }
    osk_rec_shared_reset();
    osk_rec_shared_preload();
    OskRecLookup zz;
    u32 zv = 0;
    CHECK(osk_rec_lookup_open(&zz, FCC("ZZZZ")) && osk_rec_lookup_row(&zz, 5, &zv, 4) && zv == 55);
    osk_rec_lookup_close(&zz);
    static const char *const old[] = {"GMST", "KYWD", "RACE", "NPC_", "WEAP", "ARMO", "FACT", "SPEL", "MGEF", "PRKE", "EDID", "EDHX", "STRP"};
    for (u32 i = 0; i < N_OF(old); i++) {
        u32 tag;
        memcpy(&tag, old[i], 4);
        OskPak *p;
        if (!osk_assets_find(osk_synth_key(OSK_ASSET_RECORDS, OSK_REC_KIND_TABLE, tag, 0), &p)) { CHECK(0); fprintf(stderr, "  no table %s\n", old[i]); }
    }

    const OskRecAstp *a = osk_rec_astp(0x801);
    CHECK(a && a->flags == OSK_ASTP_F_FAMILY);
    if (a) { CHECK_S(str(a->male_parent), "Father"); CHECK_S(str(a->female_parent), "Mother"); CHECK_S(str(a->male_child), "Son"); CHECK_S(str(a->female_child), "Daughter"); }
    const OskRecRela *r = osk_rec_rela(0x810);
    CHECK(r && r->parent == 0x901 && r->child == 0x902 && r->rank == OSK_RELA_LOVER && r->flags == OSK_RELA_F_SECRET && r->association == 0x801);
    CHECK(osk_rec_rela(0x812) == NULL);
    const OskRecRelxEntry *x = osk_rec_relationships(0x901, &n);
    CHECK(x && n == 2 && x[0].other == 0x902 && x[0].is_parent && x[1].other == 0x903 && !x[1].is_parent && x[1].rela == 0x811);
    CHECK_EQ(osk_rec_relationship_rank(0x901, 0x902), 4);
    CHECK_EQ(osk_rec_relationship_rank(0x902, 0x901), 4);
    CHECK_EQ(osk_rec_relationship_rank(0x901, 0x903), -4);
    CHECK_EQ(osk_rec_relationship_rank(0x902, 0x903), 0);
    x = osk_rec_relationship(0x902, 0x901);
    CHECK(x && x->association == 0x801 && !x->is_parent);

    const OskRecLcrt *l = osk_rec_lcrt(0x820);
    CHECK(l && l->color == 0xFF);
    if (l) CHECK_S(str(l->edid), "Boss");
    const OskRecAact *ac = osk_rec_aact(0x821);
    CHECK(ac && ac->color == 0x00FF8000u);
    if (ac) CHECK_S(str(ac->edid), "ActionJump");

    const OskRecBptd *bp = osk_rec_bptd(0x830);
    CHECK(bp && bp->model_key == osk_path_key("meshes/actors/character/skeleton.nif"));
    const OskRecBodyPart *part = osk_rec_bptd_parts(0x830, &n);
    CHECK_EQ(n, 2);
    if (part && n == 2) {
        CHECK_S(str(part[0].name), "Torso"); CHECK_S(str(part[0].node), "NPC Spine [Spn0]"); CHECK_S(str(part[0].target_node), "NPC Spine2 [Spn2]");
        CHECK(part[0].actor_value == -1 && part[0].health_percent == 100 && part[0].limb_model == 0);
        const OskRecBodyPart *h = &part[1];
        CHECK_S(str(h->name), "Head"); CHECK_S(str(h->ik_start_node), "NPC Neck [Neck]"); CHECK_S(str(h->limb_model), "meshes/gore/headgore.nif");
        CHECK_S(str(h->gore_bone), "GoreBone");
        CHECK_F(h->damage_mult, 1.5f);
        CHECK(h->flags == (OSK_BPND_F_SEVERABLE | OSK_BPND_F_EXPLODABLE | OSK_BPND_F_IS_HEAD) && h->part_type == OSK_BPART_HEAD);
        CHECK(h->health_percent == 20 && h->actor_value == 46 && h->hit_chance == 9 && h->explodable_chance == 35 && h->explodable_debris_count == 3);
        CHECK(h->explodable_debris == 0xA01 && h->explodable_explosion == 0xA02 && h->severable_debris == 0xA03 && h->severable_explosion == 0xA04);
        CHECK(h->severable_debris_count == 4 && h->severable_impact == 0xA05 && h->explodable_impact == 0xA06);
        CHECK(h->severable_decals == 7 && h->explodable_decals == 8);
        CHECK_F(h->tracking_max_angle, 90.f); CHECK_F(h->explodable_debris_scale, .5f); CHECK_F(h->severable_debris_scale, 2.f);
        CHECK_F(h->gore_pos[0], 1.f); CHECK_F(h->gore_pos[2], 3.f); CHECK_F(h->gore_rot[0], 4.f); CHECK_F(h->gore_rot[2], 6.f); CHECK_F(h->limb_scale, 1.25f);
        CHECK(osk_rec_bptd_part_of_node(0x830, "npc head [head]") == h);
        CHECK(osk_rec_bptd_part_of_node(0x830, "NPC Tail") == NULL);
    }
    const OskRecDual *du = osk_rec_dual(0x840);
    CHECK(du && du->projectile == 0xB01 && du->explosion == 0xB02 && du->effect_shader == 0xB03 && du->hit_effect_art == 0xB04 &&
          du->impact_set == 0xB05 && du->inherit_scale == (OSK_DUAL_INHERIT_HIT_ART_SCALE | OSK_DUAL_INHERIT_EXPLOSION_SCALE));
    const OskRecEfsh *ef = osk_rec_efsh(0x850);
    CHECK(ef && ef->data_size == 400 && !memcmp(&ef->d, g_efsh, 400));
    if (ef) {
        CHECK_S(str(ef->texture[OSK_EFSH_TEX_FILL]), "textures/effects/fill.dds"); CHECK_S(str(ef->texture[OSK_EFSH_TEX_PARTICLE]), "textures/effects/particle.dds");
        CHECK_S(str(ef->texture[OSK_EFSH_TEX_HOLES]), "textures/effects/holes.dds"); CHECK_S(str(ef->texture[OSK_EFSH_TEX_MEMBRANE_PALETTE]), "textures/effects/pala.dds");
        CHECK(ef->texture_key[OSK_EFSH_TEX_PARTICLE_PALETTE] == osk_path_key("textures/effects/palb.dds"));
        CHECK(ef->d.addon_models == 0xC01 && ef->d.ambient_sound == 0xC02);
    }
    ef = osk_rec_efsh(0x851);
    CHECK(ef && ef->data_size == 308 && !memcmp(&ef->d, g_efsh, 308) && ef->d.ambient_sound == 0 && ef->d.flags == 0);
    const OskRecRfct *rf = osk_rec_rfct(0x860);
    CHECK(rf && rf->art == 0xB04 && rf->shader == 0x850 && rf->flags == (OSK_RFCT_F_ATTACH_TO_CAMERA | OSK_RFCT_F_INHERIT_ROTATION));
    const OskRecAnio *an = osk_rec_anio(0x861);
    CHECK(an && an->model_key == osk_path_key("meshes/animobjects/broom.nif"));
    if (an) CHECK_S(str(an->unload_event), "AnimObjectUnequip");
    const OskRecCams *cs = osk_rec_cams(0x870);
    CHECK(cs && cs->action == OSK_CAMS_ACT_HIT && cs->location == OSK_CAMS_AT_TARGET && cs->target == OSK_CAMS_AT_PROJECTILE && cs->flags == 0x21 &&
          cs->image_space == 0xD01 && cs->data_size == 44);
    if (cs) { CHECK_F(cs->player_time_mult, .5f); CHECK_F(cs->global_time_mult, 2.5f); CHECK_F(cs->max_time, 3.5f); CHECK_F(cs->min_time, 4.5f); CHECK_F(cs->target_percent, 5.5f); CHECK_F(cs->near_distance, 6.5f); }
    cs = osk_rec_cams(0x871);
    CHECK(cs && cs->data_size == 40 && cs->target_percent == .25f && cs->near_distance == 0.f);
    const OskRecCpth *cp = osk_rec_cpth(0x880);
    CHECK(cp && cp->parent == 0x881 && cp->previous == 0x882 && cp->zoom == (OSK_CPTH_F_MUST_HAVE_SHOTS | OSK_CPTH_ZOOM_SHOT_LIST));
    const u32 *u = osk_rec_cpth_shots(0x880, &n);
    CHECK(u && n == 2 && u[0] == 0x870 && u[1] == 0x871);
    const OskRecCond *cd = osk_rec_cpth_conds(0x880, &n);
    CHECK(cd && n == 1 && cd->op == OSK_COND_GE && cd->flags == OSK_COND_F_OR && cd->func == 77 && cd->run_on == OSK_COND_RUN_TARGET && cd->value.f == .5f);
    const OskRecFstp *fp = osk_rec_fstp(0x891);
    CHECK(fp && fp->impact_set == 0xE02);
    if (fp) CHECK_S(str(fp->tag), "FootRight");
    u = osk_rec_fsts(0x892, OSK_FSTS_WALK, &n);
    CHECK(u && n == 2 && u[0] == 0x890 && u[1] == 0x891);
    u = osk_rec_fsts(0x892, OSK_FSTS_RUN, &n);
    CHECK(u && n == 1 && u[0] == 0x891);
    u = osk_rec_fsts(0x892, OSK_FSTS_SNEAK, &n);
    CHECK_EQ(n, 0);
    u = osk_rec_fsts(0x892, OSK_FSTS_SWIM, &n);
    CHECK(u && n == 1 && u[0] == 0x890);
    u = osk_rec_fsts(0x892, OSK_FSTS_COUNT, &n);
    CHECK(!u && !n);
    const OskRecEyes *ey = osk_rec_eyes(0x8A0);
    CHECK(ey && ey->flags == (OSK_EYES_F_PLAYABLE | OSK_EYES_F_NOT_MALE) && ey->texture_key == osk_path_key("textures/actors/character/eyes/eyeice.dds"));
    if (ey) CHECK_S(str(ey->name), "Ice Blue");

    const OskRecFacx *f = osk_rec_facx(0x8B0);
    CHECK(f != NULL);
    if (f) {
        CHECK(f->flags == (OSK_FACT_F_VENDOR | OSK_FACT_F_TRACK_CRIME) && f->merchant_chest == 0xF08 && f->vendor_list == 0xF07);
        CHECK(f->start_hour == 8 && f->end_hour == 20 && f->radius == 512 && f->buys_stolen == 1 && f->not_sell_buy == 1 && f->has_venv);
        CHECK(f->loc_type == OSK_PLVD_IN_CELL && f->loc_form == 0xF09 && f->loc_radius == 256);
        CHECK(f->jail_marker == 0xF01 && f->wait_marker == 0xF02 && f->stolen_chest == 0xF03 && f->player_chest == 0xF04 && f->crime_group == 0xF05 && f->jail_outfit == 0xF06);
        CHECK(f->arrest == 1 && f->attack_on_sight == 1 && f->murder == 1000 && f->assault == 40 && f->trespass == 5 && f->pickpocket == 25);
        CHECK(f->steal_mult == .5f && f->escape == 100 && f->werewolf == 1001 && f->crva_size == 20);
    }
    const OskRecFacxRank *rk = osk_rec_facx_ranks(0x8B0, &n);
    CHECK_EQ(n, 2);
    if (rk && n == 2) { CHECK_S(str(rk[0].male_title), "Brother"); CHECK_S(str(rk[0].female_title), "Sister"); CHECK_S(str(rk[1].male_title), "Elder"); CHECK(rk[1].rank == 1 && !rk[1].female_title); }
    cd = osk_rec_facx_conds(0x8B0, &n);
    CHECK(cd && n == 1 && cd->func == 58);
    f = osk_rec_facx(0x8B1);
    CHECK(f && f->crva_size == 12 && f->murder == 7 && f->steal_mult == 0.f && f->escape == 0 && !f->has_venv);

    const OskRecDise *ds = osk_rec_dise(0x8D0);
    CHECK(ds && ds->base_cost == 11 && ds->flags == 1);
    if (ds) { CHECK_S(str(ds->name), "Rockjoint"); CHECK_S(str(ds->desc), "Melee 25% worse."); }
    CHECK(osk_rec_dise(0x8D1) == NULL); /* an ability */
    const OskRecDiseEffect *de = osk_rec_dise_effects(0x8D0, &n);
    CHECK_EQ(n, 2);
    if (de && n == 2) {
        CHECK(de[0].mgef == 0x8C0 && de[0].magnitude == 25.f && de[0].area == 1 && de[0].duration == 0 && de[0].cond_count == 0);
        CHECK(de[1].magnitude == 26.f && de[1].duration == 60 && de[1].cond_first == 0 && de[1].cond_count == 1);
        CHECK(de[0].archetype == 35 && de[0].actor_value == OSK_AV_IDX_STAMINA && de[0].second_av == OSK_AV_IDX_MAGICKA && de[0].second_av_weight == .5f && de[0].mgef_flags == 4);
    }
    cd = osk_rec_dise_conds(0x8D0, &n);
    CHECK(cd && n == 1 && cd->func == 72 && cd->param1 == 0x14);

    CHECK_EQ(osk_rec_dobj(OSK_DOBJ_GOLD), 0x01000888); /* the later plugin */
    CHECK_EQ(osk_rec_dobj(OSK_DOBJ_LOCKPICK), 0x701);  /* the first one's, which the later one does not name */
    CHECK_EQ(osk_rec_dobj(OSK_DOBJ_SKYRIM_WORLDSPACE), 0x3C);
    CHECK_EQ(osk_rec_dobj(0), 0);

    OskPerkDef pd;
    CHECK(osk_perk_def(osk_perk_table(), 0x8E0, &pd) && pd.entry_count == 5 && pd.cond_count == 2 && pd.perk_cond_count == 1 && pd.next_perk == 0x8E1);
    if (osk_perk_def(osk_perk_table(), 0x8E0, &pd) && pd.entry_count == 5) {
        const OskRecPerkEntry *e = pd.entries;
        CHECK(e[0].type == OSK_PERK_ENTRY_QUEST && e[0].form == 0x21 && e[0].stage_or_flags == 60);
        CHECK(e[1].type == OSK_PERK_ENTRY_ABILITY && e[1].form == 0x8D1);
        CHECK(e[2].entry_point == OSK_EP_MOD_ATTACK_DAMAGE && e[2].function == OSK_EPF_MULTIPLY && e[2].cond_tabs == 3 && e[2].priority == 9 && e[2].value[0] == 1.4f && e[2].cond_count == 2);
        CHECK(pd.conds[0].tab == 1 && pd.conds[0].cond.flags == OSK_COND_F_OR && pd.conds[0].cond.param1 == 0x1E711);
        CHECK(e[3].rank == 1 && e[3].function == OSK_EPF_MULTIPLY_1_PLUS_AV_MULT && e[3].value[0] == 17.f && e[3].value[1] == -0.005f);
        CHECK(e[4].function == OSK_EPF_SELECT_SPELL && e[4].form == 0x8D1 && !e[4].label);
    }
    unmount();

    /* again over its own output: the same pak, nothing lost */
    CHECK_EQ(run_converter(g_dir, "osk_rpg_parity_Test.esm,osk_rpg_parity_Patch.esp", out), 0);
    CHECK(osk_pak_mount(out) != NULL);
    CHECK(osk_rec_lookup_open(&zz, FCC("ZZZZ")));
    osk_rec_lookup_close(&zz);
    CHECK(osk_rec_rela(0x811) != NULL);
    unmount();
    remove_outputs();
    remove(tmp_path("Test.esm"));
    remove(tmp_path("Patch.esp"));
}
#endif

/* ------------------------------------------------------------------ 3. actor values */
static const char kAvNames[] = /* TESV.exe's ActorValueList, by index */
    "Aggression Confidence Energy Morality Mood Assistance OneHanded TwoHanded Marksman Block Smithing HeavyArmor LightArmor "
    "Pickpocket Lockpicking Sneak Alchemy Speechcraft Alteration Conjuration Destruction Illusion Restoration Enchanting Health "
    "Magicka Stamina HealRate MagickaRate StaminaRate SpeedMult InventoryWeight CarryWeight CritChance MeleeDamage UnarmedDamage "
    "Mass VoicePoints VoiceRate DamageResist PoisonResist FireResist ElectricResist FrostResist MagicResist DiseaseResist "
    "PerceptionCondition EnduranceCondition LeftAttackCondition RightAttackCondition LeftMobilityCondition RightMobilityCondition "
    "BrainCondition Paralysis Invisibility NightEye DetectLifeRange WaterBreathing WaterWalking IgnoreCrippledLimbs Fame Infamy "
    "JumpingBonus WardPower RightItemCharge ArmorPerks ShieldPerks WardDeflection Variable01 Variable02 Variable03 Variable04 "
    "Variable05 Variable06 Variable07 Variable08 Variable09 Variable10 BowSpeedBonus FavorActive FavorsPerDay FavorsPerDayTimer "
    "LeftItemCharge AbsorbChance Blindness WeaponSpeedMult ShoutRecoveryMult BowStaggerBonus Telekinesis FavorPointsBonus "
    "LastBribedIntimidated LastFlattered MovementNoiseMult BypassVendorStolenCheck BypassVendorKeywordCheck WaitingForPlayer "
    "OneHandedMod TwoHandedMod MarksmanMod BlockMod SmithingMod HeavyArmorMod LightArmorMod PickPocketMod LockpickingMod SneakMod "
    "AlchemyMod SpeechcraftMod AlterationMod ConjurationMod DestructionMod IllusionMod RestorationMod EnchantingMod "
    "OneHandedSkillAdvance TwoHandedSkillAdvance MarksmanSkillAdvance BlockSkillAdvance SmithingSkillAdvance "
    "HeavyArmorSkillAdvance LightArmorSkillAdvance PickPocketSkillAdvance LockpickingSkillAdvance SneakSkillAdvance "
    "AlchemySkillAdvance SpeechcraftSkillAdvance AlterationSkillAdvance ConjurationSkillAdvance DestructionSkillAdvance "
    "IllusionSkillAdvance RestorationSkillAdvance EnchantingSkillAdvance LeftWeaponSpeedMult DragonSouls CombatHealthRegenMult "
    "OneHandedPowerMod TwoHandedPowerMod MarksmanPowerMod BlockPowerMod SmithingPowerMod HeavyArmorPowerMod LightArmorPowerMod "
    "PickPocketPowerMod LockpickingPowerMod SneakPowerMod AlchemyPowerMod SpeechcraftPowerMod AlterationPowerMod "
    "ConjurationPowerMod DestructionPowerMod IllusionPowerMod RestorationPowerMod EnchantingPowerMod DragonRend AttackDamageMult "
    "HealRateMult MagickaRateMult StaminaRateMult WerewolfPerks VampirePerks GrabActorOffset Grabbed DEPRECATED05 ReflectDamage";

static int av_record(void *u, u32 actor, int av, f32 *out) {
    (void)u;
    if (actor != 7) return 0;
    switch (av) {
    case OSK_AV_IDX_HEALTH: *out = 100.f; return 1;
    case OSK_AV_IDX_MAGICKA: *out = 80.f; return 1;
    case OSK_AV_ONE_HANDED: *out = 25.f; return 1;
    default: return 0;
    }
}
static int av_derived(void *u, u32 actor, int av, f32 *out) {
    (void)u, (void)actor;
    if (av != OSK_AV_HEAL_RATE) return 0;
    *out = 0.7f;
    return 1;
}

static void test_actor_values(void) {
    CHECK_EQ(OSK_AV_TOTAL, 164);
    const char *p = kAvNames;
    int i = 0;
    for (; *p; i++) {
        char n[64];
        u32 k = 0;
        while (*p && *p != ' ') n[k++] = *p++;
        n[k] = 0;
        p += *p == ' ';
        if (i < 164) CHECK_S(osk_av_names[i], n);
        CHECK_EQ(osk_av_index(n), i);
        CHECK(osk_av_type(i) >= 0);
    }
    CHECK_EQ(i, 164);
    CHECK_EQ(osk_av_index("archery"), OSK_AV_MARKSMAN);
    CHECK_EQ(osk_av_index("nope"), -1);
    CHECK(osk_av_type(164) == -1 && osk_av_type(-1) == -1 && osk_av_flags(164) == 0);

    OskAvNode st[8];
    OskAvPool pool;
    OskAvStack a, b;
    const OskAvSource src = {av_record, av_derived, NULL};
    CHECK_EQ(sizeof(OskAvStack), 80);
    CHECK_EQ(sizeof(OskAvNode), 20);
    osk_avpool_init(&pool, st, N_OF(st));
    osk_avs_init(&a, 7);
    osk_avs_init(&b, 8);

    /* bases: record, derived, built in */
    CHECK_F(osk_avs_get(&a, &pool, &src, OSK_AV_IDX_HEALTH), 100);
    CHECK_F(osk_avs_get(&b, &pool, &src, OSK_AV_IDX_HEALTH), 0);
    CHECK_F(osk_avs_get(&a, &pool, &src, OSK_AV_HEAL_RATE), 0.7f);
    CHECK_F(osk_avs_get(&a, &pool, NULL, osk_av_index("HealRateMult")), 100);
    CHECK_F(osk_avs_get(&a, &pool, NULL, osk_av_index("ShoutRecoveryMult")), 1);
    CHECK_F(osk_avs_get(&a, &pool, NULL, osk_av_index("MovementNoiseMult")), 1);
    CHECK_F(osk_avs_get(&a, &pool, NULL, osk_av_index("AttackDamageMult")), 1);
    CHECK_F(osk_avs_get(&a, &pool, NULL, osk_av_index("BrainCondition")), 100);
    CHECK_F(osk_avs_get(&a, &pool, &src, 164), 0);
    CHECK_F(osk_avs_get(&a, &pool, &src, -1), 0);

    /* Health: base 100, +20 permanent, +30 temporary, -70 damage */
    CHECK(osk_avs_mod(&a, &pool, OSK_AV_IDX_HEALTH, 20));
    CHECK(osk_avs_mod_layer(&a, &pool, &src, OSK_AV_IDX_HEALTH, OSK_AVL_TEMPORARY, 30));
    CHECK(osk_avs_damage(&a, &pool, &src, OSK_AV_IDX_HEALTH, 70));
    CHECK_F(osk_avs_get_base(&a, &pool, &src, OSK_AV_IDX_HEALTH), 100);
    CHECK_F(osk_avs_get_permanent(&a, &pool, &src, OSK_AV_IDX_HEALTH), 120);
    CHECK_F(osk_avs_get(&a, &pool, &src, OSK_AV_IDX_HEALTH), 80);
    CHECK_F(osk_avs_percent(&a, &pool, &src, OSK_AV_IDX_HEALTH), 80.f / 120.f);
    CHECK_F(osk_avs_modifier(&a, &pool, OSK_AV_IDX_HEALTH, OSK_AVL_DAMAGE), -70);
    /* the effect ends: its points go, the wound stays */
    osk_avs_mod_layer(&a, &pool, &src, OSK_AV_IDX_HEALTH, OSK_AVL_TEMPORARY, -30);
    CHECK_F(osk_avs_get(&a, &pool, &src, OSK_AV_IDX_HEALTH), 50);
    /* restoring never goes above what was lost, amounts count without their sign */
    osk_avs_restore(&a, &pool, OSK_AV_IDX_HEALTH, -10);
    CHECK_F(osk_avs_get(&a, &pool, &src, OSK_AV_IDX_HEALTH), 60);
    osk_avs_restore(&a, &pool, OSK_AV_IDX_HEALTH, 1000);
    CHECK_F(osk_avs_get(&a, &pool, &src, OSK_AV_IDX_HEALTH), 120);
    /* Health goes below 0, Magicka does not */
    osk_avs_damage(&a, &pool, &src, OSK_AV_IDX_HEALTH, -150);
    CHECK_F(osk_avs_get(&a, &pool, &src, OSK_AV_IDX_HEALTH), -30);
    osk_avs_damage(&a, &pool, &src, OSK_AV_IDX_MAGICKA, 500);
    CHECK_F(osk_avs_get(&a, &pool, &src, OSK_AV_IDX_MAGICKA), 0);
    CHECK_F(osk_avs_modifier(&a, &pool, OSK_AV_IDX_MAGICKA, OSK_AVL_DAMAGE), -80);
    /* Set: the base; modifiers stay. Force: the current value, through the permanent layer */
    osk_avs_set(&a, &pool, OSK_AV_IDX_HEALTH, 200);
    CHECK_F(osk_avs_get_base(&a, &pool, &src, OSK_AV_IDX_HEALTH), 200);
    CHECK_F(osk_avs_get(&a, &pool, &src, OSK_AV_IDX_HEALTH), 70);
    osk_avs_force(&a, &pool, &src, OSK_AV_IDX_HEALTH, 55);
    CHECK_F(osk_avs_get(&a, &pool, &src, OSK_AV_IDX_HEALTH), 55);
    CHECK_F(osk_avs_get_base(&a, &pool, &src, OSK_AV_IDX_HEALTH), 200);
    CHECK_F(osk_avs_modifier(&a, &pool, OSK_AV_IDX_HEALTH, OSK_AVL_PERMANENT), 5);
    CHECK_F(osk_avs_modifier(&a, &pool, OSK_AV_IDX_HEALTH, OSK_AVL_DAMAGE), -150);
    CHECK_F(osk_avs_percent(&b, &pool, &src, OSK_AV_IDX_HEALTH), 1);

    /* inverted values: damage raises the noise, restoring lowers it */
    const int noise = osk_av_index("MovementNoiseMult");
    CHECK(osk_av_flags(noise) & OSK_AVF_INVERTED);
    osk_avs_damage(&a, &pool, &src, noise, 0.5f);
    CHECK_F(osk_avs_get(&a, &pool, &src, noise), 1.5f);
    osk_avs_restore(&a, &pool, noise, 2.f);
    CHECK_F(osk_avs_get(&a, &pool, &src, noise), 1.f);

    /* choices */
    CHECK_EQ(osk_av_enum_count(OSK_AV_AGGRESSION), 4);
    CHECK_EQ(osk_av_enum_count(OSK_AV_CONFIDENCE), 5);
    CHECK_EQ(osk_av_enum_count(OSK_AV_IDX_HEALTH), 0);
    CHECK(osk_av_set_valid(OSK_AV_AGGRESSION, 3.f) && !osk_av_set_valid(OSK_AV_AGGRESSION, 4.f) && !osk_av_set_valid(OSK_AV_AGGRESSION, 1.5f));

    /* nodes: only while something is stored; a full pool refuses and changes nothing */
    osk_avs_clear(&a, &pool);
    CHECK_EQ(pool.used, 0);
    osk_avs_mod(&a, &pool, OSK_AV_SNEAK, 5);
    CHECK_EQ(pool.used, 1);
    osk_avs_mod(&a, &pool, OSK_AV_SNEAK, -5);
    CHECK_EQ(pool.used, 0);
    for (int k = 0; k < 8; k++) CHECK(osk_avs_mod(&b, &pool, OSK_AV_ONE_HANDED + 7 - k, (f32)(k + 1)));
    CHECK_EQ(osk_avs_mod(&a, &pool, OSK_AV_SNEAK, 5), 0);
    CHECK_EQ(pool.refused, 1);
    CHECK_F(osk_avs_get(&a, &pool, &src, OSK_AV_SNEAK), 0);
    for (int k = 0; k < 8; k++) CHECK_F(osk_avs_get(&b, &pool, &src, OSK_AV_ONE_HANDED + 7 - k), k + 1);
    CHECK(!osk_avs_mod(&a, &pool, 164, 1) && !osk_avs_set(&a, &pool, -1, 1));
    osk_avs_clear(&b, &pool);
    CHECK_EQ(pool.used, 0);

    /* save */
    osk_avs_set(&a, &pool, OSK_AV_ONE_HANDED, 40);
    osk_avs_mod(&a, &pool, OSK_AV_ONE_HANDED, 3);
    osk_avs_mod(&a, &pool, OSK_AV_REFLECT_DAMAGE, 9);
    osk_avs_damage(&a, &pool, &src, OSK_AV_IDX_HEALTH, 12);
    u8 blob[512];
    const u32 n = osk_avs_save(&a, &pool, blob, sizeof blob);
    CHECK(n > 0 && osk_avs_save(&a, &pool, blob, n - 1) == 0);
    CHECK_EQ(osk_avs_save(&a, &pool, blob, sizeof blob), n);
    osk_avs_clear(&a, &pool);
    CHECK_EQ(osk_avs_load(&a, &pool, blob, n), n);
    CHECK_F(osk_avs_get(&a, &pool, &src, OSK_AV_ONE_HANDED), 43);
    CHECK_F(osk_avs_get(&a, &pool, &src, 163), 9);
    CHECK_F(osk_avs_get(&a, &pool, &src, OSK_AV_IDX_HEALTH), 88);
    for (u32 k = 0; k < n; k++) CHECK_EQ(osk_avs_load(&b, &pool, blob, k), 0);
    osk_avs_clear(&a, &pool), osk_avs_clear(&b, &pool);
    CHECK_EQ(pool.used, 0);

    osk_avs_mod(&a, &pool, OSK_AV_SNEAK, 5);
    heap_watch();
    const double t0 = now_s();
    f32 sum = 0;
    for (u32 k = 0; k < 4000000u; k++) sum += osk_avs_get(&a, &pool, &src, k & 1 ? OSK_AV_SNEAK : OSK_AV_IDX_HEALTH);
    const double dt = now_s() - t0;
    CHECK_EQ(heap_done(), 0);
    CHECK(sum > 0);
    printf("actor value: %.1f ns\n", dt * 250.0);
}

/* ------------------------------------------------------------------ 4. perk entry points */
enum { FN_IS = 1, FN_AV = 2 }; /* condition functions of this test: subject == param1; actor value param1 of the subject */
typedef struct PerkWorld { u32 spells[8], nspells, quest, stage, conds; } PerkWorld;
static f32 world_av(void *u, u32 who, int av) { (void)u; return who == 0x14 && av == OSK_AV_ONE_HANDED ? 50.f : 0.f; }
static int world_cond(void *u, const OskRecCond *c, u32 subject) {
    ((PerkWorld *)u)->conds++;
    return osk_perk_cond_compare(c, c->func == FN_IS ? subject == c->param1 : world_av(u, subject, (int)c->param1), c->value.f);
}
static f32 world_random(void *u, f32 lo, f32 hi) { (void)u; return (lo + hi) * .5f; }
static void world_add(void *u, u32 who, u32 s) { PerkWorld *w = (PerkWorld *)u; (void)who; w->spells[w->nspells++ & 7] = s; }
static void world_remove(void *u, u32 who, u32 s) {
    PerkWorld *w = (PerkWorld *)u;
    (void)who;
    for (u32 i = 0; i < w->nspells; i++) if (w->spells[i] == s) { w->spells[i] = w->spells[--w->nspells]; return; }
}
static void world_stage(void *u, u32 q, u32 s) { PerkWorld *w = (PerkWorld *)u; w->quest = q, w->stage = s; }

typedef struct PerkMaker { Tab t; OskRecPerkEntry e[8]; OskRecPerkCond c[16]; OskRecCond pc[4]; u32 ne, nc, npc, next; } PerkMaker;
static OskRecPerkEntry *pe(PerkMaker *m, int ep, int fn, int prio, f32 v) {
    OskRecPerkEntry *e = &m->e[m->ne++];
    memset(e, 0, sizeof *e);
    e->type = OSK_PERK_ENTRY_POINT, e->entry_point = (u8)ep, e->function = (u8)fn, e->priority = (u8)prio;
    e->cond_tabs = (u8)osk_perk_ep_tabs(ep), e->value[0] = v, e->cond_first = (u16)m->nc;
    return e;
}
static void pc(PerkMaker *m, u32 tab_i, int op, int or_, u32 func, u32 p1, f32 v) {
    OskRecPerkCond *c = &m->c[m->nc++];
    memset(c, 0, sizeof *c);
    c->tab = tab_i, c->cond.op = (u8)op, c->cond.flags = or_ ? OSK_COND_F_OR : 0, c->cond.func = (u16)func, c->cond.param1 = p1, c->cond.value.f = v;
    m->e[m->ne - 1].cond_count++;
}
static void perk_done(PerkMaker *m, u32 form) {
    OskRecPerkEntries r;
    memset(&r, 0, sizeof r);
    r.entries = t_list(&m->t, m->e, m->ne, 8);
    r.conds = t_list(&m->t, m->c, m->nc, 9);
    r.perk_conds = t_list(&m->t, m->pc, m->npc, 8);
    r.next_perk = m->next;
    t_row(&m->t, form, &r);
    m->ne = m->nc = m->npc = m->next = 0;
}
static int ep_of_result(int res) {
    for (int i = 0; i < OSK_EP_COUNT; i++) if (osk_perk_ep_result(i) == res) return i;
    return -1;
}

static u32 g_has;
static int has_one(void *u, u32 perk) { (void)u; return perk == g_has; }

/* ------------------------------------------------------------------ the modules that ask: real PRKE rows through osk_perk_value */
typedef struct EpWorld { PerkWorld w; OskPerkActive act[64]; u32 perks[64]; OskPerkOwner me, foe; } EpWorld;
enum { WEAPON = 0x500, OTHER_WEAPON = 0x502, VICTIM = 0x900, ITEM = 0x600 };
#define ONLY(tab_i, form) pc(&m, tab_i, OSK_COND_EQ, 0, FN_IS, form, 1.f)
static void test_perk_consumers(void) {
    static PerkMaker m;
    memset(&m, 0, sizeof m);
    m.t = tab(FCC("PRKE"), sizeof(OskRecPerkEntries));
    /* perk 0x1000 + entry point: one entry, with a condition on its last tab */
    static const struct { int ep, fn; f32 v; u32 tab, only; } k[] = {
        {OSK_EP_CALCULATE_WEAPON_DAMAGE, OSK_EPF_ADD, 3.f, 1, WEAPON}, {OSK_EP_CALCULATE_MY_CRITICAL_HIT_CHANCE, OSK_EPF_ADD, 20.f, 1, WEAPON},
        {OSK_EP_CALCULATE_MY_CRITICAL_HIT_DAMAGE, OSK_EPF_MULTIPLY, 1.5f, 2, VICTIM}, {OSK_EP_MODIFY_BUY_PRICES, OSK_EPF_MULTIPLY, 0.8f, 1, VICTIM},
        {OSK_EP_MODIFY_ENEMY_CRITICAL_HIT_CHANCE, OSK_EPF_MULTIPLY, 0.5f, 1, WEAPON}, {OSK_EP_MODIFY_SNEAK_ATTACK_MULT, OSK_EPF_MULTIPLY, 2.f, 1, WEAPON},
        {OSK_EP_MOD_BASHING_DAMAGE, OSK_EPF_MULTIPLY, 5.f, 1, VICTIM}, {OSK_EP_MOD_POWER_ATTACK_STAMINA, OSK_EPF_MULTIPLY, 0.75f, 1, WEAPON},
        {OSK_EP_MOD_POWER_ATTACK_DAMAGE, OSK_EPF_MULTIPLY, 1.25f, 1, WEAPON}, {OSK_EP_MOD_INCOMING_STAGGER, OSK_EPF_MULTIPLY, 0.5f, 1, 0x14},
        {OSK_EP_MOD_TARGET_STAGGER, OSK_EPF_ADD, 0.25f, 1, VICTIM}, {OSK_EP_MOD_ATTACK_DAMAGE, OSK_EPF_MULTIPLY, 1.2f, 1, WEAPON},
        {OSK_EP_MOD_INCOMING_DAMAGE, OSK_EPF_MULTIPLY, 0.5f, 2, WEAPON}, {OSK_EP_MOD_TARGET_DAMAGE_RESISTANCE, OSK_EPF_MULTIPLY, 0.75f, 1, WEAPON},
        {OSK_EP_MOD_PERCENT_BLOCKED, OSK_EPF_MULTIPLY, 1.2f, 0, 0x900}, {OSK_EP_MOD_DETECTION_MOVEMENT, OSK_EPF_MULTIPLY, 0.5f, 1, VICTIM},
        {OSK_EP_MODIFY_PICKPOCKET_CHANCE, OSK_EPF_ADD, 25.f, 2, ITEM}, {OSK_EP_MODIFY_DETECTION_SNEAK_SKILL, OSK_EPF_MULTIPLY, 1.4f, 1, VICTIM},
        {OSK_EP_MODIFY_FALLING_DAMAGE, OSK_EPF_MULTIPLY, 0.5f, 0, 0x14}, {OSK_EP_MODIFY_SELL_PRICES, OSK_EPF_MULTIPLY, 1.25f, 1, VICTIM},
        {OSK_EP_MODIFY_ARMOR_RATING, OSK_EPF_MULTIPLY, 1.25f, 1, ITEM}};
    for (u32 i = 0; i < N_OF(k); i++) {
        pe(&m, k[i].ep, k[i].fn, 0, k[i].v);
        ONLY(k[i].tab, k[i].only);
        perk_done(&m, 0x1000u + (u32)k[i].ep);
    }
    /* two zones, and no settings: the defaults count */
    Tab z = tab(FCC("ECZN"), sizeof(OskRecEczn));
    const OskRecEczn fort = {.min_level = 12, .max_level = 24}, cave = {.min_level = 12, .flags = OSK_ECZN_F_MATCH_PC_BELOW_MIN};
    t_row(&z, 0xE1, &fort), t_row(&z, 0xE2, &cave);
    PakMaker pk;
    pk_init(&pk);
    t_done(&pk, &m.t), t_done(&pk, &z);
    const char *path = tmp_path("consumers.osk");
    pk_write(&pk, path);
    CHECK(osk_pak_mount(path) != NULL);
    osk_rec_shared_reset();

    static EpWorld e;
    static OskPerkActive act2[16];
    static u32 perks2[16];
    memset(&e, 0, sizeof e);
    const OskPerkFns fns = {world_cond, world_av, world_random, world_add, world_remove, world_stage, &e.w};
    osk_perks_init(&e.me, 0x14, osk_perk_table(), &fns, e.act, N_OF(e.act), e.perks, N_OF(e.perks));
    osk_perks_init(&e.foe, VICTIM, osk_perk_table(), &fns, act2, N_OF(act2), perks2, N_OF(perks2));
    OskPerkOwner *me = &e.me, *foe = &e.foe;
#define WITH(o, ep_) CHECK(osk_perks_add(o, 0x1000u + (u32)(ep_), 0) && osk_perks_entry_count(o, ep_) == 1)
    OskCombatGmst g;
    osk_combat_gmst_defaults(&g);
    OskBlow b;
    memset(&b, 0, sizeof b);
    b.attacker_ref = 0x14, b.target_ref = VICTIM, b.weapon = WEAPON, b.anim_type = 1, b.crit_chance_mult = 1.f;

    /* nobody's perks: every value as it came */
    CHECK_F(osk_cperk_weapon_damage(NULL, WEAPON, VICTIM, 1, 10.f), 10.f);
    CHECK_F(osk_cperk_attack_damage(&b, 10.f), 10.f);
    CHECK_F(osk_cperk_crit_chance(&b, 0.f), 0.f);
    CHECK_F(osk_cperk_crit_damage(&b, 4.f), 4.f);
    CHECK_F(osk_cperk_bash_damage(NULL, VICTIM, 4.f), 4.f);
    CHECK_F(osk_cperk_power_attack_cost(NULL, WEAPON, 10.f, 0.f, &g), 60.f);
    CHECK_F(osk_cperk_stagger(&b, .5f), .5f);
    CHECK_F(osk_cperk_armor_fraction(&b), 1.f);
    CHECK_F(osk_cperk_block_fraction(NULL, .5f, &g), .5f);
    CHECK_F(osk_cperk_fall_damage(NULL, 30.f), 30.f);
    CHECK_F(osk_cperk_armor_rating(NULL, ITEM, 40.f), 40.f);

    /* 0, 28: a power attack's entry first, and only for it */
    WITH(me, OSK_EP_CALCULATE_WEAPON_DAMAGE);
    CHECK_F(osk_cperk_weapon_damage(me, WEAPON, VICTIM, 1, 10.f), 13.f);
    CHECK_F(osk_cperk_weapon_damage(me, OTHER_WEAPON, VICTIM, 1, 10.f), 10.f);
    WITH(me, OSK_EP_MOD_POWER_ATTACK_DAMAGE);
    CHECK_F(osk_cperk_weapon_damage(me, WEAPON, VICTIM, 1, 10.f), 15.5f);
    CHECK_F(osk_cperk_weapon_damage(me, WEAPON, VICTIM, 0, 10.f), 13.f);
    /* 35 the attacker's, 36 the target's */
    b.attacker = me, b.target = foe;
    WITH(me, OSK_EP_MOD_ATTACK_DAMAGE);
    CHECK_F(osk_cperk_attack_damage(&b, 10.f), 12.f);
    WITH(foe, OSK_EP_MOD_INCOMING_DAMAGE);
    CHECK_F(osk_cperk_attack_damage(&b, 10.f), 6.f);
    b.weapon = OTHER_WEAPON;
    CHECK_F(osk_cperk_attack_damage(&b, 10.f), 10.f);
    b.weapon = WEAPON;
    /* 1, 17; 2. CRDT's multiplier (0 for an iron sword) is for his own chance, not the perk's: Bladesman with an iron sword, 35 of 180 */
    CHECK_F(osk_cperk_crit_chance(&b, 0.f), 0.f);
    WITH(me, OSK_EP_CALCULATE_MY_CRITICAL_HIT_CHANCE);
    CHECK_F(osk_cperk_crit_chance(&b, 0.f), .2f);
    b.crit_chance_mult = 0.f;
    CHECK_F(osk_cperk_crit_chance(&b, 0.f), .2f);
    WITH(foe, OSK_EP_MODIFY_ENEMY_CRITICAL_HIT_CHANCE);
    CHECK_F(osk_cperk_crit_chance(&b, 0.f), .1f);
    b.crit_chance_mult = 1.f;
    CHECK_F(osk_cperk_crit_chance(&b, 500.f), 1.f);
    WITH(me, OSK_EP_CALCULATE_MY_CRITICAL_HIT_DAMAGE);
    CHECK_F(osk_cperk_crit_damage(&b, 4.f), 6.f);
    b.target_ref = 0x901;
    CHECK_F(osk_cperk_crit_damage(&b, 4.f), 4.f);
    b.target_ref = VICTIM;
    /* 26, 27, 34 / 33, 37, 39, 58, 85 */
    WITH(me, OSK_EP_MOD_BASHING_DAMAGE); WITH(me, OSK_EP_MOD_POWER_ATTACK_STAMINA); WITH(me, OSK_EP_MOD_TARGET_STAGGER);
    WITH(me, OSK_EP_MOD_TARGET_DAMAGE_RESISTANCE); WITH(me, OSK_EP_MODIFY_FALLING_DAMAGE); WITH(me, OSK_EP_MODIFY_ARMOR_RATING);
    CHECK_F(osk_cperk_bash_damage(me, VICTIM, 4.f), 20.f);
    CHECK_F(osk_cperk_bash_damage(me, 0x901, 4.f), 4.f);
    CHECK_F(osk_cperk_power_attack_cost(me, WEAPON, 10.f, 0.f, &g), 45.f);
    CHECK_F(osk_cperk_power_attack_cost(me, WEAPON, 10.f, .5f, &g), 22.5f);
    CHECK_F(osk_cperk_power_attack_cost(me, OTHER_WEAPON, 10.f, 0.f, &g), 60.f);
    CHECK_F(osk_cperk_stagger(&b, .5f), .75f);
    WITH(foe, OSK_EP_MOD_INCOMING_STAGGER);
    CHECK_F(osk_cperk_stagger(&b, .5f), .375f);
    CHECK_F(osk_cperk_armor_fraction(&b), .75f);
    CHECK_F(osk_cperk_fall_damage(me, 30.f), 15.f);
    CHECK_F(osk_cperk_armor_rating(me, ITEM, 40.f), 50.f);
    CHECK_F(osk_cperk_armor_rating(me, ITEM + 1, 40.f), 40.f);
    WITH(foe, OSK_EP_MOD_PERCENT_BLOCKED);
    CHECK_F(osk_cperk_block_fraction(foe, .5f, &g), .6f);
    CHECK_F(osk_cperk_block_fraction(foe, .8f, &g), .85f); /* fPlayerMaxResistance */

    /* 18: one-handed weapons do x3 unseen */
    CHECK_F(osk_stealth_sneak_attack_mult_perks(NULL, WEAPON, VICTIM, 1, 0), osk_stealth_sneak_attack_mult(1, 0));
    CHECK_F(osk_stealth_sneak_attack_mult_perks(me, WEAPON, VICTIM, 1, 0), 3.f);
    WITH(me, OSK_EP_MODIFY_SNEAK_ATTACK_MULT);
    CHECK_F(osk_stealth_sneak_attack_mult_perks(me, WEAPON, VICTIM, 1, 0), 6.f);
    CHECK_F(osk_stealth_sneak_attack_mult_perks(me, OTHER_WEAPON, VICTIM, 1, 0), 3.f);
    CHECK_F(osk_stealth_sneak_attack_mult_perks(me, WEAPON, VICTIM, 7, 1), 4.f);

    /* a whole power attack: ((10 x 1.5 skill x 2) x 1.25 + 3) x 6 unseen x 1.2 x 0.5 x AttackDamageMult 2, a critical hit's 6
     * on top, against 100% x 0.75 of 30% armour */
    OskHit h;
    OskDefense d;
    memset(&h, 0, sizeof h), memset(&d, 0, sizeof d);
    h.weapon_damage = 10.f, h.skill = 100.f, h.power = 1, h.crit_damage = 4.f, h.crit_chance = 5.f, h.stagger = .5f, h.crit_spell = 0x77;
    d.armor_rating = 250.f;
    b.sneak_attack = 1, b.attack_damage_mult = 2.f;
    OskActorValues v;
    { /* an NPC's: the entries see 10 x 3 (fDamageSkillMax) instead of 10 x 1.5, so what one adds weighs otherwise */
        OskBlow nb = b;
        OskHit pc = {.weapon_damage = 10.f, .skill = 100.f}, npc = pc;
        nb.sneak_attack = 0, nb.attack_damage_mult = 0.f;
        npc.npc_attacker = 1;
        osk_cperk_prepare_hit(&nb, &pc, NULL, &g), osk_cperk_prepare_hit(&nb, &npc, NULL, &g);
        CHECK(pc.weapon_damage != npc.weapon_damage);
        const f32 seen_pc = osk_cperk_attack_damage(&nb, osk_cperk_weapon_damage(me, WEAPON, VICTIM, 0, 15.f));
        const f32 seen_npc = osk_cperk_attack_damage(&nb, osk_cperk_weapon_damage(me, WEAPON, VICTIM, 0, 30.f));
        CHECK_F(pc.weapon_damage * 1.5f, seen_pc);
        CHECK_F(npc.weapon_damage * 3.f, seen_npc);
    }
    osk_av_init(&v, 10000.f, 0.f, 0.f);
    osk_cperk_prepare_hit(&b, &h, &d, &g);
    CHECK_F(h.crit_chance, 1.f);
    CHECK_F(h.stagger, .375f);
    OskHitResult r = osk_combat_resolve(&h, &d, &v, &g);
    CHECK(r.critical && r.crit_spell == 0x77);
    CHECK(fabsf(r.raw - ((30.f * 1.25f + 3.f) * 6.f * 1.2f * .5f * 2.f + 6.f)) < 1e-2f);
    CHECK(fabsf(r.damage - r.raw * (1.f - .3f * .75f)) < 1e-2f);
    /* no chance from perks, none from the weapon: no critical hit, whatever its CRDT damage */
    memset(&h, 0, sizeof h);
    h.weapon_damage = 10.f, h.crit_damage = 4.f;
    b.crit_chance_mult = 0.f, b.sneak_attack = 0, b.attack_damage_mult = 0.f, b.weapon = OTHER_WEAPON;
    osk_cperk_prepare_hit(&b, &h, NULL, &g);
    r = osk_combat_resolve(&h, NULL, &v, &g);
    CHECK(!r.critical);
    CHECK(fabsf(r.damage - 10.f) < 1e-4f);
    /* a block: 45% + shield and skill, x 1.2 */
    memset(&h, 0, sizeof h), memset(&d, 0, sizeof d);
    h.weapon_damage = 100.f, d.blocking = d.shield = 1, d.shield_base_ar = 20.f;
    const f32 plain = osk_combat_block_fraction_ex(0.f, 1, 20.f, 0.f, 1.f, 0, &g);
    osk_av_init(&v, 10000.f, 0.f, 10000.f);
    osk_cperk_prepare_hit(&b, &h, &d, &g);
    CHECK(fabsf(osk_combat_resolve(&h, &d, &v, &g).blocked - 100.f * plain * 1.2f) < 1e-2f);

    /* 48, 57: what this observer hears and how good the sneaking is against them */
    OskStealthGmst sg;
    OskStealthHider hide;
    OskStealthWatcher w;
    f32 p0[3], p[3];
    osk_stealth_gmst_defaults(&sg);
    memset(&hide, 0, sizeof hide), memset(&w, 0, sizeof w);
    hide.skill = 50.f, hide.light = 100.f, hide.noise = 1.f, hide.size = 1, hide.sneaking = hide.moving = hide.exterior = 1, w.ref = VICTIM;
    osk_stealth_score(&sg, &hide, &w, 100.f, 1, 1, p0);
    hide.perks = me;
    osk_stealth_score(&sg, &hide, &w, 100.f, 1, 1, p);
    CHECK_F(p[1], p0[1]); CHECK_F(p[2], p0[2]);
    WITH(me, OSK_EP_MOD_DETECTION_MOVEMENT); WITH(me, OSK_EP_MODIFY_DETECTION_SNEAK_SKILL);
    osk_stealth_score(&sg, &hide, &w, 100.f, 1, 1, p);
    CHECK_F(p[1], p0[1] * .5f); /* how much moving shows */
    CHECK_F(p[2], p0[2] - 20.f * sg.skill_mult);
    w.ref = 0x901;
    osk_stealth_score(&sg, &hide, &w, 100.f, 1, 1, p);
    CHECK_F(p[1], p0[1]); CHECK_F(p[2], p0[2]);

    /* 56: before the clamp to 0..90 */
    OskCrimeGmst cg;
    osk_crime_gmst_defaults(&cg);
    OskPickpocketParams pp;
    memset(&pp, 0, sizeof pp);
    pp.player_skill = 10.f, pp.target_skill = 15.f;
    const f32 chance = osk_crime_pickpocket_chance_ex(&pp, &cg, me, VICTIM, ITEM);
    CHECK_F(chance, 46.25f);
    CHECK_F(chance, osk_crime_pickpocket_chance_ex(&pp, &cg, NULL, VICTIM, ITEM));
    WITH(me, OSK_EP_MODIFY_PICKPOCKET_CHANCE);
    CHECK_F(osk_crime_pickpocket_chance_ex(&pp, &cg, me, VICTIM, ITEM), chance + 25.f);
    CHECK_F(osk_crime_pickpocket_chance_ex(&pp, &cg, me, VICTIM, ITEM + 1), chance);
    pp.player_skill = 100.f;
    CHECK_F(osk_crime_pickpocket_chance_ex(&pp, &cg, me, VICTIM, ITEM), 90.f);

    /* 8, 60 and fBarterMax 3.3, fBarterMin 2, fBarterBuyMin 1.05, fBarterSellMax .95, fMinBuyMult 1.05, fMaxSellMult 1 */
    f32 buy = 0.f, sell = 0.f;
    osk_merchant_prices(0.f, NULL, VICTIM, &buy, &sell);
    CHECK(fabsf(buy - 3.3f) < 1e-5f && fabsf(sell - 1.f / 3.3f) < 1e-5f);
    osk_merchant_prices(100.f, me, VICTIM, &buy, &sell);
    CHECK(fabsf(buy - 2.f) < 1e-5f && fabsf(sell - .5f) < 1e-5f);
    osk_merchant_prices(300.f, NULL, VICTIM, &buy, &sell);
    CHECK(fabsf(buy - 1.05f) < 1e-5f && fabsf(sell - .95f) < 1e-5f);
    WITH(me, OSK_EP_MODIFY_BUY_PRICES); WITH(me, OSK_EP_MODIFY_SELL_PRICES);
    osk_merchant_prices(100.f, me, VICTIM, &buy, &sell);
    CHECK(fabsf(buy - 1.6f) < 1e-5f && fabsf(sell - .625f) < 1e-5f);
    osk_merchant_prices(100.f, me, 0x901, &buy, &sell);
    CHECK(fabsf(buy - 2.f) < 1e-5f && fabsf(sell - .5f) < 1e-5f);
    osk_merchant_prices(300.f, me, VICTIM, &buy, &sell);
    CHECK(fabsf(buy - 1.05f) < 1e-5f && fabsf(sell - 1.f) < 1e-5f);

    /* encounter zones: 12..24; 12 and up, but the player's level below it */
    static const struct { u32 zone, pc, want; } zw[] = {{0xE1, 1, 12}, {0xE1, 12, 12}, {0xE1, 18, 18}, {0xE1, 24, 24}, {0xE1, 60, 24},
                                                        {0xE2, 5, 5}, {0xE2, 60, 60}, {0xE3, 5, 5}, {0, 5, 5}};
    for (u32 i = 0; i < N_OF(zw); i++) CHECK_EQ(osk_zone_level_form(zw[i].zone, zw[i].pc), zw[i].want);
    u32 lv = 0, zn = 0;
    osk_loot_open_zone(0xF00D, 0, OSK_CONT_KIND_PILE, 60, 0xE1);
    CHECK(osk_loot_origin(0xF00D, &lv, &zn) && lv == 24 && zn == 0xE1);
    osk_loot_forget(0xF00D);
    /* levelled actors: x 0.33, 0.67, 1, 1.25, rounded, never 0 */
    static const struct { int d; u32 lv, want; } lw[] = {{OSK_LVL_EASY, 20, 7}, {OSK_LVL_MEDIUM, 20, 13}, {OSK_LVL_HARD, 20, 20}, {OSK_LVL_VERY_HARD, 20, 25},
                                                         {OSK_LVL_EASY, 100, 33}, {OSK_LVL_MEDIUM, 100, 67}, {OSK_LVL_NONE, 20, 20}, {OSK_LVL_EASY, 1, 1}, {-1, 20, 20}};
    for (u32 i = 0; i < N_OF(lw); i++) CHECK_EQ(osk_leveled_actor_level(lw[i].lv, lw[i].d), lw[i].want);

    /* what an enchantment uses and is worth */
    CHECK(fabsf(osk_ench_charge_drain(20.f, 0.f, 0.f) - 20.f) < 1e-5f);
    CHECK(fabsf(osk_ench_charge_drain(20.f, 100.f, 0.f) - 11.8774f) < 1e-3f); /* 1 - 0.25 ^ 0.65 */
    CHECK(fabsf(osk_ench_charge_drain(20.f, 100.f, .25f) - 8.9080f) < 1e-3f);
    CHECK(osk_ench_charge_drain(20.f, 400.f, 0.f) == 0.f && osk_ench_charge_drain(20.f, 0.f, 2.f) == 0.f);
    CHECK(fabsf(osk_ench_crafted_cost(10.f, 0.f) - 37.7678f) < 1e-3f);        /* 3 x 10 ^ 1.1 */
    CHECK(fabsf(osk_ench_crafted_cost(10.f, 50.f) - 18.8839f) < 1e-3f);       /* 1 - 0.25 ^ 0.5 */
    CHECK(fabsf(osk_ench_item_value(100.f, 500.f, 25.f) - 360.f) < 1e-3f);    /* 100 + 0.12 x 500 + 8 x 25 */
    CHECK(osk_ench_item_value(0.f, 500.f, 25.f) == 0.f);
#undef WITH
    /* iDaysToRespawnVendor: 2 whole days */
    CHECK(osk_merchant_visit(0xCE57, 10.5f) && !osk_merchant_visit(0xCE57, 11.99f) && osk_merchant_visit(0xCE57, 12.f));
    osk_perks_clear(me), osk_perks_clear(foe);
    unmount();
}

/* The rest of the entry points (play_perks, combat_perks, stealth, pickpocketing, skill use): one real PRKE row each, asked
 * without the perk, with it, and with it about something its condition excludes. */
#define OTHER 0x7777u
static void gmst_tab(PakMaker *m, const char *const *names, const f32 *v, u32 n) {
    Tab g = tab(FCC("GMST"), sizeof(OskRecGmst));
    g.key_kind = OSK_REC_KEY_EDID_HASH;
    for (u32 i = 0; i < n; i++) {
        OskRecGmst r;
        memset(&r, 0, sizeof r);
        r.form_id = 0x100 + i, r.name = pk_str(m, names[i]), r.type = (u8)(names[i][0] == 'i' ? 'i' : 'f');
        if (r.type == 'i') r.v.i = (s32)v[i];
        else r.v.f = v[i];
        t_row(&g, osk_rec_edid_hash(names[i]), &r);
    }
    t_done(m, &g);
}
static void test_play_perks(void) {
    static PerkMaker m;
    memset(&m, 0, sizeof m);
    m.t = tab(FCC("PRKE"), sizeof(OskRecPerkEntries));
    PakMaker pk;
    pk_init(&pk);
    enum { SPELL = 0x800, LIST = 0x801, SOUL_LIST = 0x802 };
    const u32 verb = pk_str(&pk, "Feed"), graph = pk_str(&pk, "bPerkQuickDraw"), other_graph = pk_str(&pk, "bPerkShieldCharge");
    /* perk 0x2000 + entry point; only = the form its condition wants on tab `tab`, 0 = none */
    static const struct { int ep, fn; f32 v; u32 tab, only; } k[] = {
        {OSK_EP_CALCULATE_MINE_EXPLODE_CHANCE, OSK_EPF_MULTIPLY, .25f, 1, ITEM}, {OSK_EP_ADJUST_LIMB_DAMAGE, OSK_EPF_MULTIPLY, .5f, 2, WEAPON},
        {OSK_EP_ADJUST_BOOK_SKILL_POINTS, OSK_EPF_ADD, 1.f, 0, 0}, {OSK_EP_MODIFY_RECOVERED_HEALTH, OSK_EPF_MULTIPLY, 1.5f, 0, 0},
        {OSK_EP_GET_SHOULD_ATTACK, OSK_EPF_SET, 0.f, 1, VICTIM}, {OSK_EP_GET_MAX_CARRY_WEIGHT, OSK_EPF_ADD, 100.f, 0, 0},
        {OSK_EP_IGNORE_RUNNING_DURING_DETECTION, OSK_EPF_SET, 1.f, 0, 0}, {OSK_EP_IGNORE_BROKEN_LOCK, OSK_EPF_SET, 1.f, 0, 0},
        {OSK_EP_MODIFY_MAX_PLACEABLE_MINES, OSK_EPF_ADD, 2.f, 0, 0}, {OSK_EP_MODIFY_BOW_ZOOM, OSK_EPF_SET, .6f, 1, WEAPON},
        {OSK_EP_MODIFY_RECOVER_ARROW_CHANCE, OSK_EPF_MULTIPLY, 2.f, 0, 0}, {OSK_EP_MODIFY_SKILL_USE, OSK_EPF_MULTIPLY, 1.2f, 0, 0},
        {OSK_EP_MOD_ARMOR_WEIGHT, OSK_EPF_MULTIPLY, 0.f, 1, ITEM}, {OSK_EP_MOD_SHIELD_DEFLECT_ARROW_CHANCE, OSK_EPF_ADD, 100.f, 0, 0},
        {OSK_EP_MOD_DETECTION_LIGHT, OSK_EPF_MULTIPLY, .5f, 1, VICTIM}, {OSK_EP_MOD_SOUL_GEM_RECHARGE, OSK_EPF_ADD, 250.f, 1, WEAPON},
        {OSK_EP_SET_SWEEP_ATTACK, OSK_EPF_SET, 1.f, 1, WEAPON}, {OSK_EP_MODIFY_LOCKPICK_SWEET_SPOT, OSK_EPF_MULTIPLY, 1.5f, 1, VICTIM},
        {OSK_EP_CAN_PICKPOCKET_EQUIPPED_ITEM, OSK_EPF_SET, 1.f, 2, ITEM}, {OSK_EP_SET_LOCKPICK_STARTING_ARC, OSK_EPF_SET, 45.f, 0, 0},
        {OSK_EP_MAKE_LOCKPICKS_UNBREAKABLE, OSK_EPF_SET, 1.f, 0, 0}, {OSK_EP_MODIFY_ALCHEMY_EFFECTIVENESS, OSK_EPF_MULTIPLY, 1.2f, 0, 0},
        {OSK_EP_MODIFY_INITIAL_INGREDIENT_EFFECTS_LEARNED, OSK_EPF_SET, 2.f, 1, ITEM}, {OSK_EP_PURIFY_ALCHEMY_INGREDIENTS, OSK_EPF_SET, 1.f, 0, 0},
        {OSK_EP_FILTER_ACTIVATION, OSK_EPF_SET, 1.f, 1, VICTIM}, {OSK_EP_MODIFY_TEMPERING_HEALTH, OSK_EPF_MULTIPLY, 2.f, 1, ITEM},
        {OSK_EP_MODIFY_ENCHANTMENT_POWER, OSK_EPF_MULTIPLY, 1.25f, 1, SPELL}, {OSK_EP_MODIFY_SOUL_PCT_CAPTURED_TO_WEAPON, OSK_EPF_SET, .05f, 1, VICTIM},
        {OSK_EP_MOD_SOUL_GEM_ENCHANTING, OSK_EPF_MULTIPLY, 2.f, 2, WEAPON}, {OSK_EP_MOD_NUM_APPLIED_ENCHANTMENTS_ALLOWED, OSK_EPF_SET, 2.f, 0, 0},
        {OSK_EP_MOD_POISON_DOSE_COUNT, OSK_EPF_MULTIPLY, 2.f, 1, WEAPON}, {OSK_EP_SHOULD_APPLY_PLACED_ITEM, OSK_EPF_SET, 1.f, 2, ITEM},
        {OSK_EP_MODIFY_LOCKPICKING_CRIME_CHANCE, OSK_EPF_SET, 0.f, 1, VICTIM}, {OSK_EP_MODIFY_INGREDIENTS_HARVESTED, OSK_EPF_SET, 2.f, 1, ITEM},
        {OSK_EP_MODIFY_POTIONS_CREATED, OSK_EPF_SET, 2.f, 1, ITEM}, {OSK_EP_MODIFY_LOCKPICKING_KEY_REWARD_CHANCE, OSK_EPF_SET, 100.f, 1, VICTIM},
        {OSK_EP_ALLOW_MOUNT_ACTOR, OSK_EPF_SET, 1.f, 1, VICTIM},
        /* the ones that yield a spell, a list or a text */
        {OSK_EP_ADD_LEVELED_LIST_ON_DEATH, OSK_EPF_ADD_LEVELED_LIST, 0.f, 1, VICTIM}, {OSK_EP_ACTIVATE, OSK_EPF_ADD_ACTIVATE_CHOICE, 0.f, 1, VICTIM},
        {OSK_EP_APPLY_COMBAT_HIT_SPELL, OSK_EPF_SELECT_SPELL, 0.f, 1, WEAPON}, {OSK_EP_APPLY_BASHING_SPELL, OSK_EPF_SELECT_SPELL, 0.f, 1, VICTIM},
        {OSK_EP_APPLY_REANIMATE_SPELL, OSK_EPF_SELECT_SPELL, 0.f, 1, ITEM}, {OSK_EP_SET_BOOLEAN_GRAPH_VARIABLE, OSK_EPF_SELECT_TEXT, 0.f, 0, 0},
        {OSK_EP_APPLY_WEAPON_SWING_SPELL, OSK_EPF_SELECT_SPELL, 0.f, 2, WEAPON}, {OSK_EP_APPLY_SNEAKING_SPELL, OSK_EPF_SELECT_SPELL, 0.f, 0, 0},
        {OSK_EP_SET_ACTIVATE_LABEL, OSK_EPF_SET_TEXT, 0.f, 1, VICTIM}};
    for (u32 i = 0; i < N_OF(k); i++) {
        OskRecPerkEntry *en = pe(&m, k[i].ep, k[i].fn, 0, k[i].v);
        en->form = k[i].fn == OSK_EPF_ADD_LEVELED_LIST ? LIST : k[i].fn == OSK_EPF_SELECT_SPELL || k[i].fn == OSK_EPF_ADD_ACTIVATE_CHOICE ? SPELL + 0x100u + (u32)k[i].ep : 0u;
        en->label = k[i].fn == OSK_EPF_SELECT_TEXT ? graph : verb;
        if (k[i].only) ONLY(k[i].tab, k[i].only);
        perk_done(&m, 0x2000u + (u32)k[i].ep);
    }
    { OskRecPerkEntry *en = pe(&m, OSK_EP_SET_BOOLEAN_GRAPH_VARIABLE, OSK_EPF_SELECT_TEXT, 0, 0.f); en->label = other_graph; perk_done(&m, 0x3000u); }
    { OskRecPerkEntry *en = pe(&m, OSK_EP_ADD_LEVELED_LIST_ON_DEATH, OSK_EPF_ADD_LEVELED_LIST, 0, 0.f); en->form = SOUL_LIST; perk_done(&m, 0x3001u); }
    t_done(&pk, &m.t);
    const char *path = tmp_path("play.osk");
    pk_write(&pk, path);
    CHECK(osk_pak_mount(path) != NULL);
    osk_rec_shared_reset();
    static EpWorld e;
    static OskPerkActive act2[8];
    static u32 perks2[8];
    memset(&e, 0, sizeof e);
    const OskPerkFns fns = {world_cond, world_av, world_random, world_add, world_remove, world_stage, &e.w};
    osk_perks_init(&e.me, 0x14, osk_perk_table(), &fns, e.act, N_OF(e.act), e.perks, N_OF(e.perks));
    osk_perks_init(&e.foe, VICTIM, osk_perk_table(), &fns, act2, N_OF(act2), perks2, N_OF(perks2));
    OskPerkOwner *me = &e.me, *foe = &e.foe;
#define WITH(o, ep_) CHECK(osk_perks_add(o, 0x2000u + (u32)(ep_), 0) && osk_perks_entry_count(o, ep_) == 1)
/* expr with and without the perk: what it is for nobody, for somebody without it, and for the owner */
#define EP(ep_, expr, plain, with) do { const OskPerkOwner *o = NULL; CHECK_F(expr, plain); o = me; CHECK_F(expr, plain); \
                                        WITH(me, ep_); CHECK_F(expr, with); } while (0)

    /* the body */
    EP(OSK_EP_GET_MAX_CARRY_WEIGHT, osk_pperk_carry_weight(o, 300.f), 300.f, 400.f);
    EP(OSK_EP_MOD_ARMOR_WEIGHT, osk_pperk_armor_weight(o, ITEM, 30.f), 30.f, 0.f);
    CHECK_F(osk_pperk_armor_weight(me, OTHER, 30.f), 30.f);
    EP(OSK_EP_MODIFY_RECOVERED_HEALTH, osk_pperk_regen_health(o, 2.f), 2.f, 3.f);
    EP(OSK_EP_ADJUST_BOOK_SKILL_POINTS, osk_pperk_book_points(o), 1, 2);
    EP(OSK_EP_ALLOW_MOUNT_ACTOR, osk_pperk_can_mount(o, VICTIM), 0, 1);
    CHECK(!osk_pperk_can_mount(me, OTHER));
    EP(OSK_EP_SET_BOOLEAN_GRAPH_VARIABLE, osk_pperk_graph_variable(o, "bperkquickdraw"), 0, 1);
    CHECK(!osk_pperk_graph_variable(me, "bPerkQuickDraw2") && !osk_pperk_graph_variable(me, "bPerkQuick") && !osk_pperk_graph_variable(me, "bPerkShieldCharge"));
    CHECK(osk_perks_add(me, 0x3000, 0));
    CHECK(osk_pperk_graph_variable(me, "bPerkShieldCharge") && osk_pperk_graph_variable(me, "bPerkQuickDraw")); /* every one, not the last */

    /* activation */
    const OskPerkActive *ch[2];
    u32 ls[2] = {0, 0};
    char text[32];
    EP(OSK_EP_FILTER_ACTIVATION, osk_pperk_activation_blocked(o, VICTIM), 0, 1);
    CHECK(!osk_pperk_activation_blocked(me, OTHER));
    EP(OSK_EP_ACTIVATE, osk_pperk_activate_choices(o, VICTIM, ch, 2), 0, 1);
    CHECK(osk_rec_shared_str(ch[0]->entry->label, text, sizeof text) && !strcmp(text, "Feed") && ch[0]->entry->form == SPELL + 0x100u + OSK_EP_ACTIVATE);
    CHECK_EQ(osk_pperk_activate_choices(me, OTHER, ch, 2), 0);
    EP(OSK_EP_SET_ACTIVATE_LABEL, osk_pperk_activate_label(o, VICTIM), 0, verb);
    CHECK_EQ(osk_pperk_activate_label(me, OTHER), 0);
    EP(OSK_EP_ADD_LEVELED_LIST_ON_DEATH, osk_pperk_death_lists(o, VICTIM, ls, 2), 0, 1);
    CHECK(osk_perks_add(me, 0x3001, 0) && osk_pperk_death_lists(me, VICTIM, ls, 2) == 2 && ls[0] + ls[1] == LIST + SOUL_LIST);
    CHECK(osk_pperk_death_lists(me, OTHER, ls, 2) == 1 && ls[0] == SOUL_LIST);
    EP(OSK_EP_MODIFY_INGREDIENTS_HARVESTED, osk_pperk_harvest(o, ITEM, 3), 3, 6);
    CHECK_EQ(osk_pperk_harvest(me, OTHER, 3), 3);
    EP(OSK_EP_CAN_PICKPOCKET_EQUIPPED_ITEM, osk_pperk_can_steal_worn(o, VICTIM, ITEM), 0, 1);
    CHECK(!osk_pperk_can_steal_worn(me, VICTIM, OTHER));
    EP(OSK_EP_SHOULD_APPLY_PLACED_ITEM, osk_pperk_applies_placed(o, VICTIM, ITEM), 0, 1);
    CHECK(!osk_pperk_applies_placed(me, VICTIM, OTHER));
    {   /* the two gates in the pickpocketing itself: the perks by name do not open them for an owner of entries */
        OskCrimeGmst cg;
        osk_crime_gmst_defaults(&cg);
        OskPickpocketParams pp;
        memset(&pp, 0, sizeof pp);
        pp.player_skill = 30.f, pp.perk_misdirection = pp.perk_perfect_touch = pp.perk_poisoned = 1;
        pp.is_equipped_weapon = 1;
        CHECK_F(osk_crime_pickpocket_chance_ex(&pp, &cg, me, VICTIM, ITEM), 70.f);
        CHECK_F(osk_crime_pickpocket_chance_ex(&pp, &cg, me, VICTIM, OTHER), 0.f);
        pp.is_equipped_weapon = 0, pp.is_equipped_armor = 1;
        CHECK_F(osk_crime_pickpocket_chance_ex(&pp, &cg, me, VICTIM, ITEM), 70.f);
        CHECK_F(osk_crime_pickpocket_chance_ex(&pp, &cg, me, VICTIM, OTHER), 0.f);
        pp.is_equipped_armor = 0, pp.is_poison_plant = 1;
        CHECK_F(osk_crime_pickpocket_chance_ex(&pp, &cg, me, VICTIM, ITEM), 70.f);
        CHECK_F(osk_crime_pickpocket_chance_ex(&pp, &cg, me, VICTIM, OTHER), 0.f);
    }

    /* locks and traps */
    OskLockPerks lk;
#define LOCK(field) (osk_pperk_lock(o, VICTIM, &lk), lk.field)
    EP(OSK_EP_MODIFY_LOCKPICK_SWEET_SPOT, LOCK(sweet_spot_mult), 1.f, 1.5f);
    EP(OSK_EP_SET_LOCKPICK_STARTING_ARC, LOCK(start_arc_deg), 0.f, 45.f);
    EP(OSK_EP_MODIFY_LOCKPICKING_CRIME_CHANCE, LOCK(crime_chance), 1.f, 0.f);
    EP(OSK_EP_MODIFY_LOCKPICKING_KEY_REWARD_CHANCE, LOCK(key_chance), 0.f, 1.f);
    EP(OSK_EP_MAKE_LOCKPICKS_UNBREAKABLE, LOCK(unbreakable), 0, 1);
    EP(OSK_EP_IGNORE_BROKEN_LOCK, LOCK(broken_lock_level), 1, 2);
#undef LOCK
    /* a novice lock, 50 skill: 0.5 x 48 x (0.006 x 50 + 0.82) */
    CHECK_F(osk_lock_sweet_spot(48.f, 50.f, 3, NULL), 26.88f);
    CHECK_F(osk_lock_sweet_spot(48.f, 50.f, 3, &lk), 40.32f);
    osk_pperk_lock(me, OTHER, &lk);
    CHECK(lk.sweet_spot_mult == 1.f && lk.crime_chance == 1.f && lk.key_chance == 0.f && lk.unbreakable);
    EP(OSK_EP_CALCULATE_MINE_EXPLODE_CHANCE, osk_pperk_mine_explodes(o, ITEM), 1.f, .25f);
    CHECK_F(osk_pperk_mine_explodes(me, OTHER), 1.f);
    EP(OSK_EP_MODIFY_MAX_PLACEABLE_MINES, osk_pperk_max_mines(o), 1, 3);

    /* crafting: 4 x (1 + 0.5 x 0.5) */
    EP(OSK_EP_MODIFY_ALCHEMY_EFFECTIVENESS, osk_pperk_alchemy_power(o, 50.f), 5.f, 6.f);
    EP(OSK_EP_PURIFY_ALCHEMY_INGREDIENTS, osk_pperk_purifies(o), 0, 1);
    EP(OSK_EP_MODIFY_POTIONS_CREATED, osk_pperk_potions_made(o, ITEM), 1, 2);
    CHECK_EQ(osk_pperk_potions_made(me, OTHER), 1);
    EP(OSK_EP_MODIFY_INITIAL_INGREDIENT_EFFECTS_LEARNED, osk_pperk_ingredient_effects(o, ITEM, 4), 1, 2);
    CHECK(osk_pperk_ingredient_effects(me, OTHER, 4) == 1 && osk_pperk_ingredient_effects(me, ITEM, 1) == 1);
    EP(OSK_EP_MODIFY_ENCHANTMENT_POWER, osk_pperk_enchant_power(o, SPELL, WEAPON, 99.f, 10.f), 12.475f, 15.59375f);
    CHECK_F(osk_pperk_enchant_power(me, OTHER, WEAPON, 99.f, 10.f), 12.475f);
    EP(OSK_EP_MOD_SOUL_GEM_ENCHANTING, osk_pperk_enchant_charge(o, SPELL, WEAPON, 500.f), 500.f, 1000.f);
    CHECK_F(osk_pperk_enchant_charge(me, SPELL, OTHER, 500.f), 500.f);
    EP(OSK_EP_MOD_NUM_APPLIED_ENCHANTMENTS_ALLOWED, osk_pperk_enchantments_allowed(o), 1, 2);
    /* Legendary (6) at 100 with the perk, Exquisite or so (3) without: (85 x 0.5825 + 1) x 0.05 = 2.53 */
    EP(OSK_EP_MODIFY_TEMPERING_HEALTH, osk_pperk_temper(o, ITEM, 100.f, 0), 4, 6);
    CHECK_EQ(osk_pperk_temper(me, OTHER, 100.f, 0), 4);
    CHECK_EQ(osk_pperk_temper(me, ITEM, 100.f, 6), 6);
    CHECK_EQ(osk_pperk_temper(me, ITEM, 13.f, 0), 0);

    /* souls and poisons */
    CHECK_F(osk_soul_charge(3), 1000.f);
    static const struct { u32 lv, soul; } sl[] = {{1, 1}, {3, 1}, {4, 2}, {15, 2}, {16, 3}, {27, 3}, {28, 4}, {37, 4}, {38, 5}, {80, 5}};
    for (u32 i = 0; i < N_OF(sl); i++) CHECK_EQ(osk_soul_of_level(sl[i].lv), sl[i].soul);
    EP(OSK_EP_MOD_SOUL_GEM_RECHARGE, osk_pperk_recharge(o, WEAPON, 1), 250.f, 500.f);
    CHECK(osk_pperk_recharge(me, OTHER, 1) == 250.f && osk_pperk_recharge(me, WEAPON, 0) == 0.f);
    EP(OSK_EP_MODIFY_SOUL_PCT_CAPTURED_TO_WEAPON, osk_pperk_soul_siphon(o, VICTIM, WEAPON, 40), 0.f, 150.f);
    CHECK_F(osk_pperk_soul_siphon(me, OTHER, WEAPON, 40), 0.f);
    EP(OSK_EP_MOD_POISON_DOSE_COUNT, osk_pperk_poison_doses(o, WEAPON, ITEM), 1, 2);
    CHECK_EQ(osk_pperk_poison_doses(me, OTHER, ITEM), 1);

    /* a blow: whose perks are asked matters */
    OskBlow b;
    memset(&b, 0, sizeof b);
    b.attacker_ref = 0x14, b.target_ref = VICTIM, b.weapon = WEAPON, b.attacker = me, b.target = foe;
    CHECK_F(osk_cperk_limb_damage(&b, 10.f), 10.f);
    WITH(me, OSK_EP_ADJUST_LIMB_DAMAGE);
    CHECK_F(osk_cperk_limb_damage(&b, 10.f), 10.f);
    WITH(foe, OSK_EP_ADJUST_LIMB_DAMAGE);
    CHECK_F(osk_cperk_limb_damage(&b, 10.f), 5.f);
    CHECK(osk_cperk_should_attack(NULL, VICTIM, 1) && !osk_cperk_should_attack(NULL, VICTIM, 0) && osk_cperk_should_attack(me, VICTIM, 1));
    WITH(me, OSK_EP_GET_SHOULD_ATTACK);
    CHECK(!osk_cperk_should_attack(me, VICTIM, 1) && osk_cperk_should_attack(me, OTHER, 1));
    EP(OSK_EP_SET_SWEEP_ATTACK, osk_cperk_sweeps(o, WEAPON), 0, 1);
    CHECK(!osk_cperk_sweeps(me, OTHER));
    EP(OSK_EP_MODIFY_BOW_ZOOM, osk_cperk_bow_zoom(o, WEAPON), 0.f, .6f);
    CHECK_F(osk_cperk_bow_zoom(me, OTHER), 0.f);
    CHECK_F(osk_cperk_bow_zoom_drain(NULL, WEAPON), 0.f); /* fBowZoomStaminaDrainMult: the perk alone makes it cost */
    EP(OSK_EP_MODIFY_RECOVER_ARROW_CHANCE, osk_cperk_arrow_recovery(o), .33f, .66f);
    b.target_ref = VICTIM;
    CHECK_EQ(osk_cperk_hit_spell(&b), 0);
    WITH(me, OSK_EP_APPLY_COMBAT_HIT_SPELL);
    CHECK_EQ(osk_cperk_hit_spell(&b), SPELL + 0x100 + OSK_EP_APPLY_COMBAT_HIT_SPELL);
    EP(OSK_EP_APPLY_BASHING_SPELL, osk_cperk_bash_spell(o, VICTIM), 0, SPELL + 0x100 + OSK_EP_APPLY_BASHING_SPELL);
    CHECK_EQ(osk_cperk_bash_spell(me, OTHER), 0);
    EP(OSK_EP_APPLY_REANIMATE_SPELL, osk_cperk_reanimate_spell(o, ITEM, VICTIM), 0, SPELL + 0x100 + OSK_EP_APPLY_REANIMATE_SPELL);
    CHECK_EQ(osk_cperk_reanimate_spell(me, OTHER, VICTIM), 0);
    EP(OSK_EP_APPLY_SNEAKING_SPELL, osk_cperk_sneak_spell(o), 0, SPELL + 0x100 + OSK_EP_APPLY_SNEAKING_SPELL);
    WITH(me, OSK_EP_APPLY_WEAPON_SWING_SPELL);
    CHECK_EQ(osk_cperk_swing_spell(&b), 0); /* the one who is swung at answers */
    WITH(foe, OSK_EP_APPLY_WEAPON_SWING_SPELL);
    CHECK_EQ(osk_cperk_swing_spell(&b), SPELL + 0x100 + OSK_EP_APPLY_WEAPON_SWING_SPELL);
    b.weapon = OTHER;
    CHECK(osk_cperk_hit_spell(&b) == 0 && osk_cperk_swing_spell(&b) == 0);
    b.weapon = WEAPON;
    {   /* an arrow on a raised shield: gone with the perk, only blocked without it, and only arrows */
        OskCombatGmst g;
        osk_combat_gmst_defaults(&g);
        OskActorValues v;
        CHECK_F(osk_cperk_deflect_chance(foe), 0.f);
        for (int with = 0; with < 2; with++)
            for (int arrow = 0; arrow < 2; arrow++) {
                OskHit h;
                OskDefense d;
                memset(&h, 0, sizeof h), memset(&d, 0, sizeof d);
                h.kind = arrow ? OSK_HIT_ARROW : OSK_HIT_MELEE, h.weapon_damage = 50.f, h.rng_roll = 1.f;
                d.blocking = d.shield = 1, d.shield_base_ar = 20.f;
                osk_av_init(&v, 1000.f, 0.f, 1000.f);
                osk_cperk_prepare_hit(&b, &h, &d, &g);
                const f32 took = osk_combat_resolve(&h, &d, &v, &g).damage;
                CHECK(with && arrow ? took == 0.f : took > 1.f);
                if (with == 0 && arrow) { WITH(foe, OSK_EP_MOD_SHIELD_DEFLECT_ARROW_CHANCE); CHECK_F(osk_cperk_deflect_chance(foe), 1.f); }
            }
    }

    /* 15, 47: how the sneaker runs and what light is on them */
    OskStealthGmst sg;
    OskStealthHider hide;
    OskStealthWatcher w;
    f32 p0[3], p[3];
    osk_stealth_gmst_defaults(&sg);
    memset(&hide, 0, sizeof hide), memset(&w, 0, sizeof w);
    hide.light = 100.f, hide.noise = 1.f, hide.size = 1, hide.sneaking = hide.moving = hide.running = hide.exterior = 1, w.ref = VICTIM;
    osk_stealth_score(&sg, &hide, &w, 100.f, 1, 1, p0);
    hide.perks = me;
    WITH(me, OSK_EP_IGNORE_RUNNING_DURING_DETECTION);
    osk_stealth_score(&sg, &hide, &w, 100.f, 1, 1, p);
    CHECK_F(p[0], 0.f);
    CHECK_F(p[1] * 1.21f, p0[1]);
    hide.sneaking = 0; /* upright it still walks */
    osk_stealth_score(&sg, &hide, &w, 100.f, 1, 1, p);
    CHECK_F(p[0] * 2.f, p0[0]);
    hide.sneaking = 1;
    WITH(me, OSK_EP_MOD_DETECTION_LIGHT);
    osk_stealth_score(&sg, &hide, &w, 100.f, 1, 1, p);
    CHECK_F(p[1] * 1.21f * 65.f, p0[1] * 40.f); /* half of the light: 50 x 0.5 + 15 of 100 x 0.5 + 15 */

    /* 22: in place of the stones and the rested bonus, not on top of them */
    static OskPlayerSkills sk, sk0;
    osk_skills_init(&sk), osk_skills_init(&sk0);
    osk_skills_set_xp_flags(&sk, OSK_SKILL_STONE_WARRIOR, 0, 0), osk_skills_set_xp_flags(&sk0, OSK_SKILL_STONE_WARRIOR, 0, 0);
    const f32 stone = osk_skills_use(&sk0, 0, 2.f);
    osk_skills_set_perks(&sk, me);
    CHECK_F(osk_skills_use(&sk, 0, 2.f), stone); /* no such entry: the stone as before */
    osk_skills_set_xp_flags(&sk, 0, 0, 0);
    const f32 plain = osk_skills_use(&sk, 0, 2.f);
    CHECK_F(stone, plain * 1.2f);
    WITH(me, OSK_EP_MODIFY_SKILL_USE);
    CHECK_F(osk_pperk_skill_use(NULL, 10.f), 10.f);
    CHECK_F(osk_skills_use(&sk, 0, 2.f), plain * 1.2f);
    osk_skills_set_xp_flags(&sk, OSK_SKILL_STONE_WARRIOR, 0, 0);
    CHECK_F(osk_skills_use(&sk, 0, 2.f), plain * 1.2f);
#undef EP
#undef WITH
    osk_perks_clear(me), osk_perks_clear(foe);
    unmount();

    /* the settings behind them: other numbers in the records, other answers */
    static const char *const names[] = {"fLockpickSkillSweetSpotMult", "fLockpickSkillSweetSpotBase", "fLockpickBrokenPicksMult", "iMaxPlayerRunes",
        "fAlchemySkillFactor", "fAlchemyIngredientInitMult", "fEnchantingSkillFactor", "fSmithingConditionFactor", "iSoulLevelValuePetty",
        "iSoulLevelValueLesser", "iSoulLevelValueCommon", "iSoulLevelValueGreater", "iSoulLevelValueGrand", "iGrandSoulActorLevel",
        "iGreaterSoulActorLevel", "iCommonSoulActorLevel", "iLesserSoulActorLevel", "iArrowInventoryChance"};
    static const f32 vals[] = {.01f, 1.f, 2.f, 4.f, 2.f, 3.f, 2.f, 1.f, 1.f, 2.f, 3.f, 4.f, 5.f, 50.f, 40.f, 30.f, 20.f, 50.f};
    pk_init(&pk);
    gmst_tab(&pk, names, vals, N_OF(names));
    path = tmp_path("play_gmst.osk");
    pk_write(&pk, path);
    CHECK(osk_pak_mount(path) != NULL);
    osk_rec_shared_reset();
    CHECK_F(osk_lock_sweet_spot(10.f, 50.f, 3, NULL), 0.5f * (10.f * 1.5f + 3.f * 2.f));
    CHECK_EQ(osk_pperk_max_mines(NULL), 4);
    CHECK_F(osk_pperk_alchemy_power(NULL, 50.f), 4.5f);
    CHECK_F(osk_pperk_enchant_power(NULL, 1, 2, 99.f, 10.f), 19.9f);
    CHECK_EQ(osk_pperk_temper(NULL, 1, 100.f, 0), 5);
    for (u32 i = 1; i <= 5; i++) CHECK_F(osk_soul_charge(i), i);
    static const struct { u32 lv, soul; } s2[] = {{19, 1}, {20, 2}, {29, 2}, {30, 3}, {39, 3}, {40, 4}, {49, 4}, {50, 5}};
    for (u32 i = 0; i < N_OF(s2); i++) CHECK_EQ(osk_soul_of_level(s2[i].lv), s2[i].soul);
    CHECK_F(osk_cperk_arrow_recovery(NULL), .5f);
    unmount();
}

/* Drawing a bow: the least power, when it starts to grow and when it is full. */
static void test_bow_settings(void) {
    static const char *const n[] = {"fArrowMinPower", "fArrowBowMinTime", "fBowDrawTime"};
    static const f32 v[] = {.2f, 1.f, 3.f};
    PakMaker pk;
    pk_init(&pk);
    gmst_tab(&pk, n, v, N_OF(n));
    const char *path = tmp_path("bow.osk");
    pk_write(&pk, path);
    osk_rec_shared_reset();
    CHECK_F(osk_pcombat_bow_power(.5f, 1.f), .35f);
    CHECK_F(osk_pcombat_bow_power(1.6667f, 1.f), 1.f);
    CHECK(osk_pak_mount(path) != NULL);
    osk_rec_shared_reset();
    CHECK_F(osk_pcombat_bow_power(1.f, 1.f), .2f);
    CHECK_F(osk_pcombat_bow_power(2.f, 1.f), .6f);
    CHECK_F(osk_pcombat_bow_power(1.5f, 2.f), .6f);
    CHECK_F(osk_pcombat_bow_power(2.9f, 1.f), .96f);
    CHECK_F(osk_pcombat_bow_power(3.f, 1.f), 1.f);
    unmount();
    osk_rec_shared_reset();
}

/* Pickpocketing: every term of the sum has its setting. */
static void test_pickpocket_settings(void) {
    static const char *const n[] = {"fPickPocketActorSkillBase", "fPickPocketActorSkillMult", "fPickPocketTargetSkillBase", "fPickPocketTargetSkillMult",
        "fPickPocketAmountBase", "fPickPocketAmountMult", "fPickPocketWeightBase", "fPickPocketWeightMult", "fPickPocketDetected", "fPickPocketMinChance", "fPickPocketMaxChance"};
    static const f32 v[] = {1.f, .5f, 2.f, -.1f, 3.f, -.02f, 4.f, -1.f, 6.f, 7.f, 80.f};
    PakMaker pk;
    pk_init(&pk);
    gmst_tab(&pk, n, v, N_OF(n));
    const char *path = tmp_path("pick.osk");
    pk_write(&pk, path);
    CHECK(osk_pak_mount(path) != NULL);
    osk_rec_shared_reset();
    OskPickpocketParams p;
    memset(&p, 0, sizeof p);
    p.player_skill = 60.f, p.target_skill = 20.f, p.item_value = 50.f, p.item_weight = 2.f;
    CHECK_F(osk_crime_pickpocket_chance(&p), 1.f + 30.f + 2.f - 2.f + 3.f - 1.f + 4.f - 2.f);
    p.target_detected = 1;
    CHECK_F(osk_crime_pickpocket_chance(&p), 29.f);
    p.item_weight = 99.f;
    CHECK_F(osk_crime_pickpocket_chance(&p), 7.f);
    p.item_weight = 0.f, p.light_fingers_rank = 5;
    CHECK_F(osk_crime_pickpocket_chance(&p), 80.f);
    OskCrimeSys *c = (OskCrimeSys *)calloc(1, sizeof *c);
    for (u32 i = 0; i < N_OF(n); i++) CHECK(osk_crime_gmst_set(c, n[i], v[i]));
    CHECK_F(osk_crime_pickpocket_chance_ex(&p, &c->gmst, NULL, 0, 0), 80.f);
    p.light_fingers_rank = 0, p.item_weight = 2.f;
    CHECK_F(osk_crime_pickpocket_chance_ex(&p, &c->gmst, NULL, 0, 0), 29.f);
    free(c);
    unmount();
}

static void test_perks(void) {
    /* the tables of TESV.exe */
    static const struct { int ep; const char *n; int tabs, res; } k[] = {
        {0, "Calculate Weapon Damage", 3, 0}, {8, "Modify Buy Prices", 2, 0}, {35, "Mod Attack Damage", 3, 0}, {91, "Allow Mount Actor", 2, 0}};
    for (u32 i = 0; i < N_OF(k); i++) {
        CHECK_S(osk_perk_ep_name(k[i].ep), k[i].n);
        CHECK_EQ(osk_perk_ep_tabs(k[i].ep), k[i].tabs);
        CHECK_EQ(osk_perk_ep_result(k[i].ep), k[i].res);
    }
    for (int i = 0; i < 92; i++) {
        CHECK(osk_perk_ep_name(i) && osk_perk_ep_tabs(i) >= 1 && osk_perk_ep_tabs(i) <= 3 && osk_perk_ep_result(i) >= 0);
        for (int j = 0; j < i; j++) CHECK(strcmp(osk_perk_ep_name(i), osk_perk_ep_name(j)) != 0);
    }
    CHECK(!osk_perk_ep_name(92) && !osk_perk_ep_tabs(92) && osk_perk_ep_result(92) == -1);

    static PerkMaker m;
    memset(&m, 0, sizeof m);
    m.t = tab(FCC("PRKE"), sizeof(OskRecPerkEntries));
    const int BOOK = OSK_EP_ADJUST_BOOK_SKILL_POINTS, ATK = OSK_EP_MOD_ATTACK_DAMAGE, BUY = OSK_EP_MODIFY_BUY_PRICES;
    /* order */
    pe(&m, BOOK, OSK_EPF_MULTIPLY, 10, 2.f); perk_done(&m, 0x100);
    pe(&m, BOOK, OSK_EPF_ADD, 20, 5.f); perk_done(&m, 0x101);
    pe(&m, BOOK, OSK_EPF_SET, 30, 100.f); perk_done(&m, 0x102);
    pe(&m, BOOK, OSK_EPF_ADD, 10, 1.f)->rank = 2; pe(&m, BOOK, OSK_EPF_MULTIPLY, 10, 3.f)->rank = 1; perk_done(&m, 0x103);
    /* one perk for each function of a value */
    for (int f = 1; f < OSK_EPF_COUNT; f++) {
        if (osk_perk_function_result(f) != OSK_EPR_VALUE) continue;
        OskRecPerkEntry *e = pe(&m, BOOK, f, 0, f == OSK_EPF_ADD_RANGE ? 2.f : f >= OSK_EPF_ADD_AV_MULT && f != OSK_EPF_ABS && f != OSK_EPF_NEG_ABS ? .1f : 3.f);
        if (f == OSK_EPF_ADD_RANGE) e->value[1] = 6.f;
        e->form = fbits((f32)OSK_AV_ONE_HANDED);
        perk_done(&m, 0x200 + (u32)f);
    }
    /* Armsman: the weapon is one of two kinds, the owner does not have the next rank (here: is not 0x15) */
    pe(&m, ATK, OSK_EPF_MULTIPLY, 0, 1.2f);
    pc(&m, 0, OSK_COND_EQ, 0, FN_IS, 0x15, 0.f);
    pc(&m, 1, OSK_COND_EQ, 1, FN_IS, 0x500, 1.f);
    pc(&m, 1, OSK_COND_EQ, 1, FN_IS, 0x501, 1.f);
    m.pc[0].func = FN_AV, m.pc[0].op = OSK_COND_GE, m.pc[0].param1 = OSK_AV_ONE_HANDED, m.pc[0].value.f = 20.f, m.npc = 1, m.next = 0x301;
    perk_done(&m, 0x300);
    /* (A or B) and C in one tab */
    pe(&m, BUY, OSK_EPF_MULTIPLY, 0, .9f);
    pc(&m, 1, OSK_COND_EQ, 1, FN_IS, 0x600, 1.f);
    pc(&m, 1, OSK_COND_EQ, 0, FN_IS, 0x601, 1.f);
    pc(&m, 1, OSK_COND_EQ, 0, FN_IS, 0x601, 0.f);
    m.pc[0].func = FN_AV, m.pc[0].op = OSK_COND_GT, m.pc[0].param1 = OSK_AV_ONE_HANDED, m.pc[0].value.f = 50.f, m.npc = 1;
    perk_done(&m, 0x301);
    /* spells, lists, activate choices, texts; an ability and a quest */
    const int SP = ep_of_result(OSK_EPR_SPELL), LL = ep_of_result(OSK_EPR_LEVELED_LIST), AC = ep_of_result(OSK_EPR_ACTIVATE), TX = ep_of_result(OSK_EPR_TEXT), GV = ep_of_result(OSK_EPR_GRAPH_VARIABLE);
    CHECK(SP >= 0 && LL >= 0 && AC >= 0 && TX >= 0 && GV >= 0);
    pe(&m, SP, OSK_EPF_SELECT_SPELL, 9, 0)->form = 0x701; pe(&m, SP, OSK_EPF_SELECT_SPELL, 1, 0)->form = 0x702;
    pe(&m, LL, OSK_EPF_ADD_LEVELED_LIST, 0, 0)->form = 0x703;
    { OskRecPerkEntry *e = pe(&m, AC, OSK_EPF_ADD_ACTIVATE_CHOICE, 0, 0); e->label = 33, e->stage_or_flags = 1, e->form = 0x704; }
    pe(&m, TX, OSK_EPF_SET_TEXT, 0, 0)->label = 44; pe(&m, GV, OSK_EPF_SELECT_TEXT, 0, 0)->label = 45;
    { OskRecPerkEntry *e = &m.e[m.ne++]; memset(e, 0, sizeof *e); e->type = OSK_PERK_ENTRY_ABILITY, e->form = 0x705; }
    { OskRecPerkEntry *e = &m.e[m.ne++]; memset(e, 0, sizeof *e); e->type = OSK_PERK_ENTRY_QUEST, e->form = 0x5F596, e->stage_or_flags = 60; }
    perk_done(&m, 0x400);
    pe(&m, BOOK, OSK_EPF_SELECT_SPELL, 0, 9.f); /* a function that does not fit its entry point does nothing */
    pe(&m, BOOK, OSK_EPF_ADD, 0, 9.f)->cond_tabs = 3; /* nor does an entry with other tabs than the query's */
    perk_done(&m, 0x401);
    for (u32 i = 0; i < 100; i++) { /* crowd: other entry points, and 10 for attacks that never apply */
        pe(&m, (int)(i % 92), OSK_EPF_MULTIPLY, (int)i, 1.f);
        if (i % 92 == (u32)ATK || i < 10) { m.ne = m.nc = 0; pe(&m, ATK, OSK_EPF_MULTIPLY, 5, 2.f); pc(&m, 2, OSK_COND_EQ, 0, FN_IS, 0x999, 1.f); }
        perk_done(&m, 0x1000 + i);
    }

    PakMaker pk;
    pk_init(&pk);
    t_done(&pk, &m.t);
    const char *path = tmp_path("perks.osk");
    pk_write(&pk, path);
    CHECK(osk_pak_mount(path) != NULL);
    osk_rec_shared_reset();
    const void *table = osk_perk_table();
    CHECK(table != NULL);

    PerkWorld w;
    memset(&w, 0, sizeof w);
    const OskPerkFns fns = {world_cond, world_av, world_random, world_add, world_remove, world_stage, &w};
    OskPerkActive act[160];
    u32 perks[160];
    OskPerkOwner o;
    osk_perks_init(&o, 0x14, table, &fns, act, N_OF(act), perks, N_OF(perks));
    CHECK_F(osk_perk_value1(&o, BOOK, 4.f), 4.f);
    CHECK(osk_perks_add(&o, 0x100, 0) && !osk_perks_add(&o, 0x100, 0) && osk_perks_has(&o, 0x100));
    CHECK_F(osk_perk_value1(&o, BOOK, 4.f), 8.f);
    osk_perks_add(&o, 0x101, 0);
    CHECK_F(osk_perk_value1(&o, BOOK, 4.f), 18.f); /* priority 20 before 10: (4 + 5) * 2 */
    osk_perks_add(&o, 0x102, 0);
    CHECK_F(osk_perk_value1(&o, BOOK, 4.f), 210.f);
    osk_perks_remove(&o, 0x102);
    CHECK_F(osk_perk_value1(&o, BOOK, 4.f), 18.f);
    osk_perks_add(&o, 0x103, 0); /* the same priority: by rank. (4 + 5) * 2 * 3 + 1 */
    CHECK_F(osk_perk_value1(&o, BOOK, 4.f), 55.f);
    CHECK_EQ(osk_perks_entry_count(&o, BOOK), 4);
    osk_perks_clear(&o);
    osk_perks_add(&o, 0x103, 0), osk_perks_add(&o, 0x101, 0), osk_perks_add(&o, 0x100, 0); /* in whatever order they came */
    CHECK_F(osk_perk_value1(&o, BOOK, 4.f), 55.f);
    osk_perks_clear(&o);
    CHECK(o.perk_count == 0 && osk_perks_entry_count(&o, BOOK) == 0);

    /* functions, v = -4, One-Handed 50 */
    static const struct { int f; f32 want; } fw[] = {
        {OSK_EPF_SET, 3}, {OSK_EPF_ADD, -1}, {OSK_EPF_MULTIPLY, -12}, {OSK_EPF_ADD_RANGE, 0}, {OSK_EPF_ADD_AV_MULT, 1}, {OSK_EPF_ABS, 4},
        {OSK_EPF_NEG_ABS, -4}, {OSK_EPF_SET_TO_AV_MULT, 5}, {OSK_EPF_MULTIPLY_AV_MULT, -20}, {OSK_EPF_MULTIPLY_1_PLUS_AV_MULT, -24}};
    for (u32 i = 0; i < N_OF(fw); i++) {
        CHECK(osk_perks_add(&o, 0x200 + (u32)fw[i].f, 0));
        CHECK_F(osk_perk_value1(&o, BOOK, -4.f), fw[i].want);
        if (fw[i].f == OSK_EPF_NEG_ABS) CHECK_F(osk_perk_value1(&o, BOOK, 4.f), -4.f);
        osk_perks_clear(&o);
    }

    /* tabs */
    osk_perks_add(&o, 0x300, 0);
    CHECK_F(osk_perk_value3(&o, ATK, 0x500, 0x900, 10.f), 12.f);
    CHECK_F(osk_perk_value3(&o, ATK, 0x501, 0x900, 10.f), 12.f);
    CHECK_F(osk_perk_value3(&o, ATK, 0x502, 0x900, 10.f), 10.f);
    CHECK_F(osk_perk_value3(&o, ATK, 0x500, 0, 10.f), 12.f); /* nobody asks about the missing target */
    CHECK_F(osk_perk_value3(&o, ATK, 0, 0x900, 10.f), 10.f); /* but the weapon is */
    CHECK_F(osk_perk_value2(&o, ATK, 0x500, 10.f), 10.f);    /* not the arguments of this entry point */
    o.ref = 0x15;
    CHECK_F(osk_perk_value3(&o, ATK, 0x500, 0x900, 10.f), 10.f);
    o.ref = 0x14;
    osk_perks_add(&o, 0x301, 0);
    CHECK_F(osk_perk_value2(&o, BUY, 0x600, 10.f), 9.f);
    CHECK_F(osk_perk_value2(&o, BUY, 0x601, 10.f), 10.f);
    CHECK_F(osk_perk_value2(&o, BUY, 0x602, 10.f), 10.f);
    OskPerkDef d;
    CHECK(osk_perk_def(table, 0x300, &d) && d.next_perk == 0x301 && osk_perk_available(&d, &fns, 0x14) && !osk_perk_available(&d, &fns, 0x99));
    CHECK(osk_perk_def(table, 0x301, &d) && !osk_perk_available(&d, &fns, 0x14));
    CHECK(osk_perk_def(table, 0x100, &d) && osk_perk_available(&d, &fns, 0x99));
    CHECK(!osk_perk_def(table, 0x999, &d));
    osk_perks_clear(&o);

    /* the other results, abilities and quests */
    const u32 args[3] = {0x14, 0x500, 0x900};
    const OskPerkActive *got[4];
    osk_perks_add(&o, 0x400, 0);
    CHECK(w.nspells == 1 && w.spells[0] == 0x705 && w.quest == 0x5F596 && w.stage == 60);
    CHECK_EQ(osk_perk_spell(&o, SP, args, (u32)osk_perk_ep_tabs(SP)), 0x702); /* the last one wins */
    CHECK_EQ(osk_perk_collect(&o, LL, args, (u32)osk_perk_ep_tabs(LL), got, 4), 1);
    CHECK_EQ(got[0]->entry->form, 0x703);
    CHECK_EQ(osk_perk_collect(&o, AC, args, (u32)osk_perk_ep_tabs(AC), got, 4), 1);
    CHECK(got[0]->entry->label == 33 && got[0]->entry->form == 0x704 && got[0]->perk == 0x400);
    CHECK_EQ(osk_perk_collect(&o, AC, args, (u32)osk_perk_ep_tabs(AC), NULL, 0), 1);
    CHECK_EQ(osk_perk_text(&o, TX, args, (u32)osk_perk_ep_tabs(TX)), 44);
    CHECK_EQ(osk_perk_text(&o, GV, args, (u32)osk_perk_ep_tabs(GV)), 45);
    w.quest = 0;
    osk_perks_remove(&o, 0x400);
    CHECK_EQ(w.nspells, 0);
    CHECK_EQ(osk_perk_spell(&o, SP, args, (u32)osk_perk_ep_tabs(SP)), 0);
    osk_perks_add(&o, 0x400, 1); /* from a save: the spell again, the quest not */
    CHECK(w.nspells == 1 && w.quest == 0);
    osk_perks_clear(&o);
    CHECK_EQ(w.nspells, 0);
    osk_perks_add(&o, 0x401, 0);
    CHECK_F(osk_perk_value1(&o, BOOK, 4.f), 4.f);
    CHECK(osk_perks_add(&o, 0xDEAD, 0) && osk_perks_has(&o, 0xDEAD)); /* not in the table, still had */
    osk_perks_clear(&o);

    /* full storage: refused as a whole */
    OskPerkActive small[1];
    OskPerkOwner s;
    osk_perks_init(&s, 0x14, table, &fns, small, 1, perks, 2);
    CHECK(osk_perks_add(&s, 0x100, 0) && !osk_perks_add(&s, 0x103, 0) && !osk_perks_has(&s, 0x103) && s.refused);
    CHECK_F(osk_perk_value1(&s, BOOK, 4.f), 8.f);

    /* what a hit costs with a hundred perks: ten entries with a condition for this entry point */
    osk_perks_init(&o, 0x14, table, &fns, act, N_OF(act), perks, N_OF(perks));
    for (u32 i = 0; i < 100; i++) CHECK(osk_perks_add(&o, 0x1000 + i, 0));
    osk_perks_add(&o, 0x300, 0);
    w.conds = 0;
    CHECK_F(osk_perk_value3(&o, ATK, 0x500, 0x900, 10.f), 12.f);
    CHECK(w.conds <= osk_perks_entry_count(&o, ATK) + 3); /* no other entry point's conditions are looked at */
    heap_watch();
    const double t0 = now_s();
    f32 sum = 0;
    for (u32 i = 0; i < 1000000u; i++) sum += osk_perk_value3(&o, ATK, 0x500, 0x900, 10.f);
    const double dt = now_s() - t0;
    CHECK_EQ(heap_done(), 0);
    CHECK_F(sum / 1e6f, 12.f);
    printf("perk entry point, %u entries: %.0f ns, no allocation\n", (unsigned)osk_perks_entry_count(&o, ATK), dt * 1000.0);
    unmount();
    remove(path);

    /* the perks without a query of their own */
    g_has = 0;
    CHECK_F(osk_perk_intense_flames_seconds(has_one, NULL, .1f, 0), 0.f);
    g_has = OSK_PERK_INTENSE_FLAMES;
    CHECK_F(osk_perk_intense_flames_seconds(has_one, NULL, .1f, 0), 15.f);
    CHECK_F(osk_perk_intense_flames_seconds(has_one, NULL, .2f, 0), 0.f);
    CHECK_F(osk_perk_intense_flames_seconds(has_one, NULL, .1f, 1), 0.f);
    g_has = OSK_PERK_DEEP_FREEZE;
    CHECK_F(osk_perk_deep_freeze_seconds(has_one, NULL, .19f, 0), 3.f);
    g_has = OSK_PERK_DISINTEGRATE;
    CHECK_F(osk_perk_disintegrate_damage(has_one, NULL, .14f, 0), 200.f);
    CHECK_F(osk_perk_disintegrate_damage(has_one, NULL, .15f, 0), 0.f);
    g_has = OSK_PERK_NECROMAGE;
    CHECK_F(osk_perk_necromage_magnitude(has_one, NULL, 1), 1.25f);
    CHECK_F(osk_perk_necromage_duration(has_one, NULL, 1), 1.5f);
    CHECK_F(osk_perk_necromage_duration(has_one, NULL, 0), 1.f);
    g_has = OSK_PERK_AVOID_DEATH;
    CHECK_F(osk_perk_avoid_death_heal(has_one, NULL, .09f, -1.f), 250.f);
    CHECK_F(osk_perk_avoid_death_heal(has_one, NULL, .09f, 23.f), 0.f);
    CHECK_F(osk_perk_avoid_death_heal(has_one, NULL, .09f, 24.f), 250.f);
    CHECK_F(osk_perk_avoid_death_heal(has_one, NULL, .1f, -1.f), 0.f);
    g_has = OSK_PERK_SUMMONER_1;
    CHECK_F(osk_perk_summon_range_mult(has_one, NULL), 2.f);
    g_has = OSK_PERK_SUMMONER_2;
    CHECK_F(osk_perk_summon_range_mult(has_one, NULL), 3.f);
    g_has = OSK_PERK_SWEEP;
    CHECK(osk_perk_sweeps(has_one, NULL, 1, 1) && !osk_perk_sweeps(has_one, NULL, 0, 1) && !osk_perk_sweeps(has_one, NULL, 1, 0));
    g_has = OSK_PERK_CRIT_SHOT_2;
    CHECK_F(osk_perk_bow_crit_chance(has_one, NULL), 15.f);
    CHECK_F(osk_perk_bow_crit_damage_mult(has_one, NULL), 1.25f);
    g_has = OSK_PERK_PERSUASION;
    CHECK_F(osk_perk_persuasion_need_mult(has_one, NULL), .7f);
    g_has = OSK_PERK_INTIMIDATION;
    CHECK_F(osk_perk_intimidation_mult(has_one, NULL), 2.f);
    g_has = OSK_PERK_ADV_ARMORS;
    CHECK_F(osk_perk_advanced_armors_mult(has_one, NULL, 1), 2.f);
    CHECK_F(osk_perk_advanced_armors_mult(has_one, NULL, 0), 1.f);
    g_has = OSK_PERK_ALCHEMIST_1;
    CHECK_F(osk_perk_alchemist_mult(has_one, NULL), 1.2f);
    g_has = OSK_PERK_ALCHEMIST_5;
    CHECK_F(osk_perk_alchemist_mult(has_one, NULL), 2.f);
    g_has = OSK_PERK_ENCHANTER_3;
    CHECK_F(osk_perk_enchanter_mult(has_one, NULL), 1.6f);
    g_has = OSK_PERK_SNAKEBLOOD;
    CHECK_F(osk_perk_poison_resist_bonus(has_one, NULL), 50.f);
}

/* ------------------------------------------------------------------ 5. items, merchants, staffs */
enum {
    SWORD = 0x100, FLAME = 0x101, STAFF = 0x102, STAFF_FIRE = 0x103, HELMET = 0x200, ROBE = 0x201, POISON = 0x300, HARM = 0x301, STRONG = 0x302, WEAK = 0x303, SOUP = 0x304, STEW = 0x305, GEM = 0x400, GEM_FULL = 0x401, KEY = 0x410,
    STONE = 0x420, JUNK = 0x421, FIRE_FX = 0x500, POISON_FX = 0x501, PEAK_FX = 0x502, SOUP_FX = 0x503, FIRE_ENCH = 0x510, STAFF_ENCH = 0x511,
    CHEST = 0x600, CHEST2 = 0x601, REF = 0x6000, REF2 = 0x6001, FACTION = 0x610, FENCE = 0x611, OLD_FACTION = 0x612, NOT_VENDOR = 0x613,
    WEAPON_LIST = 0x620, KW_WEAPON = 0x630, KW_JUNK = 0x631, BENCH = 0x632, INVEST_LIST = 0x640, STOCK_LIST = 0x641, INVEST_GLOB = 0x650,
    GEAR = 0x700, HERB = 0x310, GEM_PETTY = 0x402, BIG_FLAME = 0x104, BIG_ENCH = 0x512, ROBE_ENCH = 0x513,
    AV_FX = 0x2000, AV_ENCH = 0x3000, AV_RING = 0x5000, AV_POTION = 0x8000
};

static void make_items(const char *path) {
    PakMaker m;
    pk_init(&m);
    Tab t = tab(FCC("WEAP"), sizeof(OskRecWeap));
    static const struct { u32 f; const char *n; u8 anim; u32 ench; } ws[] = {
        {SWORD, "Sword", 1, 0}, {FLAME, "Flame Sword", 1, FIRE_ENCH}, {STAFF, "Unenchanted Staff", 8, 0}, {STAFF_FIRE, "Staff of Fire", 8, STAFF_ENCH}, {BIG_FLAME, "Big Flame", 1, BIG_ENCH}};
    for (u32 i = 0; i < N_OF(ws) + 40; i++) {
        OskRecWeap r;
        memset(&r, 0, sizeof r);
        const int gear = i >= N_OF(ws);
        char n[16];
        snprintf(n, sizeof n, "Gear %u", (unsigned)i);
        r.item.name = pk_str(&m, gear ? n : ws[i].n), r.item.value = 25, r.item.weight = 9.f;
        r.damage = 7, r.anim_type = gear ? 1 : ws[i].anim, r.speed = r.reach = 1.f, r.enchantment = gear ? 0 : ws[i].ench;
        r.item.keywords = t_list(&t, &(u32){KW_WEAPON}, 1, 1);
        t_row(&t, gear ? GEAR + i : ws[i].f, &r);
    }
    t_done(&m, &t);
    t = tab(FCC("ARMO"), sizeof(OskRecArmo));
    { OskRecArmo r; memset(&r, 0, sizeof r); r.item.name = pk_str(&m, "Helmet"), r.item.value = 60, r.item.weight = 8.f, r.armor_rating = 15.f, r.biped_flags = 2, r.armor_type = 1; t_row(&t, HELMET, &r); }
    { OskRecArmo r; memset(&r, 0, sizeof r); r.item.name = pk_str(&m, "Robe"), r.biped_flags = 4, r.armor_type = 2, r.enchantment = ROBE_ENCH; t_row(&t, ROBE, &r); }
    for (u32 av = 0; av < OSK_AV_TOTAL; av++) { /* a ring of every actor value, and a potion below */
        OskRecArmo r; memset(&r, 0, sizeof r); r.item.name = pk_str(&m, "Ring"), r.biped_flags = 1u << 6, r.armor_type = 2, r.enchantment = AV_ENCH + av; t_row(&t, AV_RING + av, &r); }
    t_done(&m, &t);
    t = tab(FCC("MISC"), sizeof(OskRecItem));
    static const struct { u32 f; const char *n; u32 kw; } ms[] = {{OSK_FORM_GOLD, "Gold", 0}, {STONE, "Heart Stone", KW_JUNK}, {JUNK, "Plate", 0}};
    for (u32 i = 0; i < N_OF(ms); i++) {
        OskRecItem r;
        memset(&r, 0, sizeof r);
        r.name = pk_str(&m, ms[i].n), r.value = 1;
        if (ms[i].kw) r.keywords = t_list(&t, &ms[i].kw, 1, 1);
        t_row(&t, ms[i].f, &r);
    }
    t_done(&m, &t);
    t = tab(FCC("KEYM"), sizeof(OskRecItem));
    { OskRecItem r; memset(&r, 0, sizeof r); r.name = pk_str(&m, "Key"); t_row(&t, KEY, &r); }
    t_done(&m, &t);
    t = tab(FCC("ALCH"), sizeof(OskRecAlch));
    { OskRecAlch r; const u32 fx[4] = {POISON_FX, fbits(12.f), 0, 0}; memset(&r, 0, sizeof r); r.item.name = pk_str(&m, "Poison"), r.flags = 0x20000; r.effects = t_list(&t, fx, 1, 4); t_row(&t, POISON, &r); }
    { OskRecAlch r; const u32 fx[4] = {POISON_FX, fbits(12.f), 0, 0}; memset(&r, 0, sizeof r); r.item.name = pk_str(&m, "Bad Food"), r.effects = t_list(&t, fx, 1, 4); t_row(&t, HARM, &r); }
    for (u32 i = 0; i < 4; i++) {
        static const struct { u32 fx; f32 mag; u32 s; } k[4] = {{PEAK_FX, 50.f, 10}, {PEAK_FX, 20.f, 60}, {SOUP_FX, 1.f, 720}, {SOUP_FX, 2.f, 720}};
        OskRecAlch r; const u32 fx[4] = {k[i].fx, fbits(k[i].mag), 0, k[i].s};
        memset(&r, 0, sizeof r); r.item.name = pk_str(&m, "Drink"), r.effects = t_list(&t, fx, 1, 4); t_row(&t, STRONG + i, &r); }
    for (u32 av = 0; av < OSK_AV_TOTAL; av++) {
        OskRecAlch r; const u32 fx[4] = {AV_FX + av, fbits(30.f), 0, 60}; memset(&r, 0, sizeof r); r.item.name = pk_str(&m, "Potion"), r.effects = t_list(&t, fx, 1, 4); t_row(&t, AV_POTION + av, &r); }
    t_done(&m, &t);
    t = tab(FCC("INGR"), sizeof(OskRecIngr));
    { OskRecIngr r; u32 fx[16]; memset(&r, 0, sizeof r); for (u32 i = 0; i < 16; i++) fx[i] = i % 4 ? 0 : POISON_FX; r.item.name = pk_str(&m, "Herb"), r.effects = t_list(&t, fx, 4, 4); t_row(&t, HERB, &r); }
    t_done(&m, &t);
    {
        static PerkMaker p;
        static const struct { int ep, fn; f32 v; u32 tab, only; } k[] = {{OSK_EP_MOD_ARMOR_WEIGHT, OSK_EPF_MULTIPLY, 0.f, 1, HELMET},
            {OSK_EP_MOD_SOUL_GEM_RECHARGE, OSK_EPF_ADD, 250.f, 1, BIG_FLAME}, {OSK_EP_MODIFY_INITIAL_INGREDIENT_EFFECTS_LEARNED, OSK_EPF_SET, 3.f, 1, HERB},
            {OSK_EP_MODIFY_SOUL_PCT_CAPTURED_TO_WEAPON, OSK_EPF_SET, .05f, 1, VICTIM}, {OSK_EP_MOD_POISON_DOSE_COUNT, OSK_EPF_SET, 3.f, 2, POISON}};
        memset(&p, 0, sizeof p);
        p.t = tab(FCC("PRKE"), sizeof(OskRecPerkEntries));
        for (u32 i = 0; i < N_OF(k); i++) { pe(&p, k[i].ep, k[i].fn, 0, k[i].v); pc(&p, k[i].tab, OSK_COND_EQ, 0, FN_IS, k[i].only, 1.f); perk_done(&p, 0x4000u + (u32)k[i].ep); }
        t_done(&m, &p.t);
    }
    t = tab(FCC("SLGM"), sizeof(OskRecSlgm));
    for (u32 i = 0; i < 3; i++) { OskRecSlgm r; memset(&r, 0, sizeof r); r.item.name = pk_str(&m, "Grand Soul Gem"), r.capacity = 5, r.soul = i == 2 ? 1 : i ? 5 : 0; t_row(&t, GEM + i, &r); }
    t_done(&m, &t);
    t = tab(FCC("MGEF"), sizeof(OskRecMgef));
    for (u32 i = 0; i < 2; i++) {
        OskRecMgef r;
        memset(&r, 0, sizeof r);
        r.name = pk_str(&m, "Fx"), r.flags = OSK_MGEF_F_DETRIMENTAL | OSK_MGEF_F_HOSTILE, r.skill = i ? -1 : OSK_AV_DESTRUCTION, r.resist_av = i ? OSK_AV_POISON_RESIST : OSK_AV_FIRE_RESIST;
        r.actor_value = OSK_AV_IDX_HEALTH, r.second_av = -1;
        t_row(&t, FIRE_FX + i, &r);
    }
    { OskRecMgef r; memset(&r, 0, sizeof r); r.name = pk_str(&m, "Peak"), r.flags = OSK_MGEF_F_RECOVER, r.archetype = OSK_MGEF_ARCH_PEAK_VALUE_MOD, r.assoc_item = KW_JUNK;
      r.skill = r.resist_av = r.second_av = -1, r.actor_value = 135; t_row(&t, PEAK_FX, &r);
      r.flags = 0, r.archetype = 0, r.assoc_item = 0, r.actor_value = OSK_AV_IDX_HEALTH; t_row(&t, SOUP_FX, &r); }
    for (u32 av = 0; av < OSK_AV_TOTAL; av++) { OskRecMgef r; memset(&r, 0, sizeof r); r.name = pk_str(&m, "Fortify"), r.flags = OSK_MGEF_F_RECOVER, r.archetype = OSK_MGEF_ARCH_PEAK_VALUE_MOD, r.skill = r.resist_av = r.second_av = -1, r.actor_value = (s32)av; t_row(&t, AV_FX + av, &r); }
    t_done(&m, &t);
    t = tab(FCC("ENCH"), sizeof(OskRecEnch));
    for (u32 i = 0; i < 3; i++) {
        OskRecEnch r;
        const u32 fx[4] = {FIRE_FX, fbits(10.f), 0, 1};
        memset(&r, 0, sizeof r);
        r.name = pk_str(&m, "Fire"), r.cost = 10, r.flags = 1, r.charge = i == 2 ? 5000 : i ? 3000 : 500, r.type = i == 1 ? 12 : 6, r.effects = t_list(&t, fx, 1, 4);
        t_row(&t, FIRE_ENCH + i, &r);
    }
    { /* (the Archmage's robes have as many) */
        OskRecEnch r; u32 fx[6 * 4]; memset(fx, 0, sizeof fx), memset(&r, 0, sizeof r);
        for (u32 i = 0; i < 6; i++) fx[i * 4] = AV_FX + OSK_AV_HEAL_RATE + i, fx[i * 4 + 1] = fbits(5.f + (f32)i);
        r.name = pk_str(&m, "Robe"), r.type = 6, r.effects = t_list(&t, fx, 6, 4); t_row(&t, ROBE_ENCH, &r); }
    for (u32 av = 0; av < OSK_AV_TOTAL; av++) { OskRecEnch r; const u32 fx[4] = {AV_FX + av, fbits(20.f), 0, 0}; memset(&r, 0, sizeof r); r.name = pk_str(&m, "Worn"), r.type = 6, r.effects = t_list(&t, fx, 1, 4); t_row(&t, AV_ENCH + av, &r); }
    t_done(&m, &t);
    t = tab(FCC("GLOB"), sizeof(OskRecGlob));
    { const u32 f[3] = {0xF7CB2, 0x10C1CB, INVEST_GLOB}; const f32 v[3] = {500.f, 100.f, 100.f};
      for (u32 i = 0; i < 3; i++) { OskRecGlob r; memset(&r, 0, sizeof r); r.value = v[i], r.type = 'f'; t_row(&t, f[i], &r); } }
    t_done(&m, &t);
    t = tab(FCC("LVLI"), sizeof(OskRecLvl));
    {
        OskRecLvl r;
        u32 e[40 * 3];
        memset(&r, 0, sizeof r);
        r.entries = t_list(&t, (const u32[]){1, OSK_FORM_GOLD, 500}, 1, 3); t_row(&t, 0xABD99, &r);
        r.global = INVEST_GLOB, r.entries = t_list(&t, (const u32[]){1, 0xABD99, 1}, 1, 3); t_row(&t, INVEST_LIST, &r);
        r.global = 0x10C1CB, r.entries = t_list(&t, (const u32[]){1, OSK_FORM_GOLD, 1000}, 1, 3); t_row(&t, 0x10C1CC, &r);
        for (u32 i = 0; i < 40; i++) e[i * 3] = 1, e[i * 3 + 1] = GEAR + (u32)N_OF(ws) + i, e[i * 3 + 2] = 1;
        r.global = 0, r.flags = 2, r.entries = t_list(&t, e, 40, 3); t_row(&t, STOCK_LIST, &r);
    }
    t_done(&m, &t);
    t = tab(FCC("CONT"), sizeof(OskRecCont));
    {
        OskRecCont r;
        memset(&r, 0, sizeof r);
        r.name = pk_str(&m, "Merchant Chest");
        r.items = t_list(&t, (const u32[]){OSK_FORM_GOLD, 100, STOCK_LIST, 6, INVEST_LIST, 1, 0x10C1CC, 1}, 4, 2); t_row(&t, CHEST, &r);
        r.items = t_list(&t, (const u32[]){OSK_FORM_GOLD, 50}, 1, 2); t_row(&t, CHEST2, &r);
    }
    t_done(&m, &t);
    t = tab(FCC("FLST"), sizeof(OskRecFlst));
    { OskRecFlst r; r.forms = t_list(&t, (const u32[]){0x999, KW_WEAPON}, 2, 1); t_row(&t, WEAPON_LIST, &r); }
    t_done(&m, &t);
    t = tab(FCC("FACX"), sizeof(OskRecFacx));
    {
        OskRecFacx r;
        memset(&r, 0, sizeof r);
        r.flags = OSK_FACT_F_VENDOR, r.merchant_chest = REF, r.merchant_base = CHEST, r.vendor_list = WEAPON_LIST, r.start_hour = 8, r.end_hour = 20;
        t_row(&t, FACTION, &r);
        r.merchant_chest = REF2, r.merchant_base = CHEST2, r.vendor_list = 0, r.buys_stolen = 1, r.start_hour = 20, r.end_hour = 4;
        t_row(&t, FENCE, &r);
        memset(&r, 0, sizeof r);
        t_row(&t, NOT_VENDOR, &r);
    }
    t_done(&m, &t);
    t = tab(FCC("VEND"), sizeof(OskRecVend));
    { OskRecVend r; memset(&r, 0, sizeof r); r.chest = 0x7000, r.base = CHEST2, r.list = WEAPON_LIST, r.from = 9, r.to = 17, r.not_list = 1; t_row(&t, OLD_FACTION, &r); }
    t_done(&m, &t);
    t = tab(FCC("COBJ"), sizeof(OskRecCobj));
    {
        OskRecCobj r;
        memset(&r, 0, sizeof r);
        r.created = STAFF_FIRE, r.bench = BENCH, r.count = 1, r.items = t_list(&t, (const u32[]){STONE, 2, STAFF, 1}, 2, 2); t_row(&t, 0x800, &r);
        r.created = SWORD, r.items = t_list(&t, (const u32[]){STONE, 1}, 1, 2); t_row(&t, 0x801, &r); /* not a staff */
        r.created = STAFF_FIRE, r.bench = BENCH + 1; t_row(&t, 0x802, &r);                            /* another bench */
    }
    t_done(&m, &t);
    pk_write(&m, path);
}

static u32 g_perk[4];
static int player_has(u32 p) { for (u32 i = 0; i < 4; i++) if (g_perk[i] == p) return 1; return 0; }
static u32 extra_at(u32 idx, OskItemExtra *x) { return osk_inv_stack_extra(&osk_inv_player()->s[idx], x); }

static void test_extra_data(void) {
    OskInventory *inv = osk_inv_player();
    OskItemExtra x, y;
    static u8 blob[256 << 10];
    CHECK_EQ(sizeof(OskInvStack), 12);
    CHECK_EQ(sizeof(OskItemExtra), 80);
    osk_inv_clear(inv);
    osk_witems_reset();
    CHECK_EQ(osk_inv_extra_used(), 0);

    /* two swords of one form, each with its own charge */
    osk_inv_add(inv, FLAME, 2, 0);
    CHECK(inv->n == 1 && extra_at(0, NULL) == 0);
    CHECK_EQ(osk_inv_equip_stack(0, 0, 1), OSK_OK);
    f32 cur = 0, mx = 0, cost = 0;
    CHECK(osk_inv_weapon_charge(FLAME, &cur, &mx, &cost) && cur == 500.f && mx == 500.f && cost == 10.f);
    OskWeaponStrikeResult sr;
    CHECK(osk_inv_weapon_strike_hand(FLAME, 0, &sr) && sr.triggered_ench);
    CHECK_F(sr.fire_dmg, 10.f);
    CHECK_EQ(inv->n, 2);
    CHECK_EQ(osk_inv_count(inv, FLAME), 2);
    u32 worn = 9, spare = 9;
    for (u32 i = 0; i < inv->n; i++) *((inv->s[i].flags & OSK_INVF_EQUIPPED) ? &worn : &spare) = i;
    CHECK(worn < 2 && spare < 2);
    if (worn < 2 && spare < 2) {
        CHECK(extra_at(worn, &x) == OSK_XD_CHARGE && x.charge < 500.f && x.charge > 400.f);
        CHECK_EQ(extra_at(spare, NULL), 0);
        const f32 first = x.charge;
        /* the other one into the left hand: it has all of its charge */
        CHECK_EQ(osk_inv_equip_stack(spare, 1, 1), OSK_OK);
        for (int k = 0; k < 3; k++) osk_inv_weapon_strike_hand(FLAME, 1, &sr);
        u32 l = 9, r = 9;
        for (u32 i = 0; i < inv->n; i++) { if (inv->s[i].flags & OSK_INVF_EQUIP_L) l = i; else if (inv->s[i].flags & OSK_INVF_EQUIPPED) r = i; }
        CHECK(l < 2 && r < 2);
        if (l < 2 && r < 2) {
            extra_at(r, &x), extra_at(l, &y);
            CHECK_F(x.charge, first);
            CHECK_F(500.f - y.charge, 3.f * (500.f - first));
        }
    }
    /* a full recharge takes the data away and the two stack again when neither is held */
    osk_inv_add(inv, GEM_FULL, 2, 0);
    CHECK_EQ(osk_inv_weapon_recharge(FLAME, GEM_FULL), OSK_OK);
    CHECK_EQ(osk_inv_weapon_recharge(FLAME, GEM_FULL), OSK_OK);
    CHECK_EQ(osk_inv_count(inv, GEM_FULL), 0);
    CHECK_EQ(osk_inv_extra_used(), 0);
    osk_inv_clear(inv);

    /* looted: the charge it had on the body comes along, and the rest of it through a save */
    OskInvStack st[4];
    OskInventory box;
    osk_inv_init(&box, st, 4);
    memset(&x, 0, sizeof x);
    x.has = OSK_XD_CHARGE | OSK_XD_POISON | OSK_XD_OWNER | OSK_XD_NAME | OSK_XD_HEALTH | OSK_XD_LEVELED | OSK_XD_ZONE | OSK_XD_OUTFIT;
    x.charge = 33.f, x.poison = POISON, x.poison_doses = 2, x.owner = 0x1234, x.health = 1.3f, x.leveled = STOCK_LIST, x.level = 12, x.zone = 0x55;
    strcpy(x.name, "Widowmaker");
    CHECK_EQ(osk_inv_add_extra(&box, FLAME, 1, 0, &x), 1);
    CHECK_EQ(osk_inv_add(&box, FLAME, 1, 0), 1);
    CHECK_EQ(box.n, 2);
    CHECK_EQ(osk_inv_transfer(&box, 0, 1, inv, OSK_INVF_STOLEN), 1);
    CHECK(box.n == 1 && osk_inv_stack_extra(&box.s[0], NULL) == 0);
    CHECK(inv->n == 1 && (inv->s[0].flags & OSK_INVF_STOLEN));
    CHECK_EQ(osk_inv_extra_used(), 1);
    for (int pass = 0; pass < 2; pass++) {
        CHECK_EQ(extra_at(0, &y), x.has);
        CHECK(!memcmp(&x, &y, sizeof x));
        CHECK(osk_inv_weapon_charge(FLAME, &cur, NULL, NULL) && cur == 33.f);
        if (pass) break;
        const u32 n = osk_inv_save(blob, sizeof blob);
        CHECK(n > 0 && osk_inv_save(blob, n - 1) == 0);
        CHECK_EQ(osk_inv_save(blob, sizeof blob), n);
        osk_inv_clear(inv);
        CHECK_EQ(osk_inv_extra_used(), 0);
        const u32 tail = 4u + 16u * (4u + 4u * OSK_ITEM_EFFECTS); /* what worn enchantments came to: 1.4 wrote no such thing */
        const u32 was = n - 12u; /* what the hands held before: 1.5 wrote no such thing */
        for (u32 k = 0; k < n; k++) CHECK_EQ(osk_inv_load(blob, k), (k >= was - tail && k < was - tail + 4u) || k == was ? OSK_OK : OSK_ERR_FORMAT);
        CHECK_EQ(osk_inv_load(blob, n), OSK_OK);
    }
    OskItemInfo it, plain;
    CHECK(osk_inv_stack_info(&inv->s[0], &it) && osk_items_get(FLAME, &plain));
    CHECK_S(it.name, "Widowmaker (Exquisite)");
    CHECK(it.damage > plain.damage); /* tempered */
    CHECK_EQ(osk_item_health_quality(1.3f), 3);
    CHECK_F(osk_item_quality_health(6), 1.6f);

    /* poison: two doses, one a hit */
    osk_inv_equip_stack(0, 0, 1);
    OskItemEffect fx[4];
    u32 pf = 0, doses = 0;
    CHECK(osk_inv_weapon_poison_for(FLAME, &pf, &doses, fx, 4) == 1 && pf == POISON && doses == 2 && fx[0].mgef == POISON_FX);
    CHECK(osk_inv_weapon_strike(FLAME, &sr) && sr.triggered_poison);
    osk_inv_weapon_poison_for(FLAME, &pf, &doses, NULL, 0);
    CHECK_EQ(doses, 1);
    CHECK(osk_inv_weapon_strike(FLAME, &sr) && sr.triggered_poison);
    CHECK(osk_inv_weapon_strike(FLAME, &sr) && !sr.triggered_poison);
    CHECK(!(extra_at(0, NULL) & OSK_XD_POISON));
    osk_inv_add(inv, POISON, 2, 0);
    CHECK_EQ(osk_inv_use(POISON), OSK_OK);
    osk_inv_weapon_poison(&pf, &doses, NULL, 0);
    CHECK_EQ(doses, 1);
    g_perk[0] = 0x00105F2Fu; /* Concentrated Poison */
    CHECK_EQ(osk_inv_apply_poison(FLAME, POISON), OSK_OK);
    g_perk[0] = 0;
    osk_inv_weapon_poison(&pf, &doses, NULL, 0);
    CHECK(doses == 1 || doses == 2);
    osk_inv_clear(inv);
    CHECK_EQ(osk_inv_extra_used(), 0);

    /* souls: one gem of the three is full */
    osk_inv_add(inv, GEM, 3, 0);
    memset(&x, 0, sizeof x);
    x.has = OSK_XD_SOUL, x.soul = 4;
    const int g = osk_inv_set_extra(inv, 0, &x);
    CHECK(g >= 0 && inv->n == 2 && inv->s[g].count == 1 && osk_inv_count(inv, GEM) == 3);
    if (g >= 0) { CHECK_EQ(osk_inv_stack_soul(&inv->s[g]), 4); CHECK_EQ(osk_inv_stack_soul(&inv->s[!g]), 0); }
    CHECK_EQ(osk_inv_add_extra(inv, GEM, 2, 0, &x), 2); /* the same data: the same stack */
    CHECK(inv->n == 2 && osk_inv_extra_used() == 1);
    CHECK_EQ(osk_inv_soulgem_consume(GEM), 1);
    CHECK_EQ(osk_inv_count(inv, GEM), 4);
    osk_inv_clear(inv);

    /* cannot be worn */
    memset(&x, 0, sizeof x);
    x.has = OSK_XD_CANNOT_WEAR;
    osk_inv_add_extra(inv, HELMET, 1, 0, &x);
    CHECK(osk_inv_equip_stack(0, 0, 1) != OSK_OK && !osk_inv_is_equipped(HELMET));
    osk_inv_add(inv, HELMET, 1, 0);
    CHECK_EQ(osk_inv_equip(HELMET, 1), OSK_OK); /* the other one can */
    osk_inv_clear(inv);

    /* dropped and picked up */
    x.has = OSK_XD_CHARGE | OSK_XD_OWNER, x.charge = 70.f, x.owner = 0x77;
    osk_inv_add_extra(inv, FLAME, 1, 0, &x);
    osk_witems_set_player((const f32[3]){0, 0, 0}, 0.f, 0x3C, 0);
    CHECK_EQ(osk_witems_drop(0, 1), 1);
    CHECK(inv->n == 0 && osk_inv_extra_used() == 1);
    CHECK(osk_witems_dropped_extra(0, &y) == (OSK_XD_CHARGE | OSK_XD_OWNER | OSK_XD_DROPPER) && y.dropper == OSK_FORM_PLAYER && y.charge == 70.f);
    u32 n = osk_witems_save(blob, sizeof blob);
    CHECK(n > 0);
    osk_witems_reset();
    CHECK_EQ(osk_inv_extra_used(), 0);
    for (u32 k = 0; k < n; k++) CHECK_EQ(osk_witems_load(blob, k), OSK_ERR_FORMAT);
    CHECK_EQ(osk_witems_load(blob, n), OSK_OK);
    OskWorldItemTarget tg;
    memset(&tg, 0, sizeof tg);
    tg.type = OSK_WTARGET_DROPPED, tg.ref = 0xFF000000u, tg.base = FLAME, tg.kind = OSK_ITEM_WEAPON, tg.count = 1;
    CHECK_EQ(osk_witems_take(&tg), 1);
    CHECK(extra_at(0, &y) == (OSK_XD_CHARGE | OSK_XD_OWNER) && y.charge == 70.f && y.owner == 0x77);
    osk_inv_clear(inv);
    /* WITM v1: no count of extras at the end */
    {
        u32 h[5] = {OSK_FOURCC('O', 'S', 'W', 'I'), 1, 1, 0, 0x4242};
        CHECK_EQ(osk_witems_load(h, sizeof h), OSK_OK);
        CHECK(osk_witems_is_taken(0x4242));
        osk_witems_reset();
    }
    /* stolen: the owner is remembered */
    memset(&tg, 0, sizeof tg);
    tg.type = OSK_WTARGET_ITEM, tg.ref = 0x8888, tg.base = SWORD, tg.kind = OSK_ITEM_WEAPON, tg.count = 1, tg.owned = 1, tg.owner = 0x99;
    CHECK_EQ(osk_witems_take(&tg), 1);
    CHECK((inv->s[0].flags & OSK_INVF_STOLEN) && (extra_at(0, &y) & OSK_XD_OWNER) && y.owner == 0x99);
    osk_inv_clear(inv);
    osk_witems_reset();

    /* INVT v3, charge and poison by form: they go to the weapon in the hand */
    {
        struct { u32 h[7]; OskInvStack s[2]; u32 poison[4 + OSK_MADE_EFFECTS * 3]; u32 ch[4]; } v3;
        memset(&v3, 0, sizeof v3);
        v3.h[0] = OSK_FOURCC('O', 'S', 'I', 'N'), v3.h[1] = 3, v3.h[2] = 2, v3.h[4] = 1, v3.h[5] = 1, v3.h[6] = 0xFFFF;
        v3.s[0] = (OskInvStack){SWORD, 1, 0, OSK_ITEM_WEAPON, 0};
        v3.s[1] = (OskInvStack){FLAME, 1, OSK_INVF_EQUIPPED | OSK_INVF_EQUIP_R, OSK_ITEM_WEAPON, 0};
        v3.poison[0] = FLAME, v3.poison[1] = POISON, v3.poison[2] = 1, v3.poison[3] = 1;
        v3.ch[0] = FLAME, v3.ch[1] = fbits(120.f), v3.ch[2] = fbits(500.f), v3.ch[3] = fbits(10.f);
        CHECK_EQ(osk_inv_load(&v3, sizeof v3), OSK_OK);
        CHECK(inv->n == 2 && extra_at(0, NULL) == 0 && extra_at(1, &y) == (OSK_XD_CHARGE | OSK_XD_POISON));
        CHECK(y.charge == 120.f && y.poison == POISON && y.poison_doses == 1);
        CHECK_EQ(osk_inv_load(&v3, sizeof v3 - 1), OSK_ERR_FORMAT);
        osk_inv_clear(inv);
    }

    /* a full pool: the item comes without its data, nothing is lost or left behind */
    OskInvStack *big = (OskInvStack *)calloc(1100, sizeof *big);
    OskInventory many;
    osk_inv_init(&many, big, 1100);
    memset(&x, 0, sizeof x);
    x.has = OSK_XD_OWNER;
    s32 got = 0;
    for (u32 i = 0; i < 1050; i++) x.owner = i + 1, got += osk_inv_add_extra(&many, SWORD, 1, 0, &x);
    CHECK_EQ(got, 1050);
    CHECK_EQ(osk_inv_count(&many, SWORD), 1050);
    CHECK_EQ(osk_inv_extra_used(), OSK_XD_MAX);
    osk_inv_clear(&many);
    CHECK_EQ(osk_inv_extra_used(), 0);
    free(big);
}

static void test_made(void) {
    static u8 blob[512 << 10];
    osk_made_reset();
    for (u32 i = 0; i < 256; i++) osk_ench_learn(0x9000 + i), osk_ingr_learn(0xA000 + i, 1u << (i & 3));
    u32 list[300];
    CHECK_EQ(osk_ench_list(list, 300), 256);
    CHECK(osk_ench_known(0x9000) && osk_ench_known(0x90FF) && !osk_ench_known(0x9100));
    const u32 n = osk_made_save(blob, sizeof blob);
    CHECK(n > 0);
    osk_made_reset();
    CHECK(!osk_ench_known(0x90FF));
    CHECK_EQ(osk_made_load(blob, n), OSK_OK);
    CHECK(osk_ench_known(0x90FF) && osk_ingr_known(0xA0FF) == 8 && osk_ingr_known(0xA000) == 1);
    CHECK_EQ(osk_made_load(blob, n - 1), OSK_ERR_FORMAT);
    osk_made_reset();
}

static u32 stock_hash(const OskInventory *v) { u32 h = 0; for (u32 i = 0; i < v->n; i++) h = h * 31 + v->s[i].form * (u32)v->s[i].count; return h; }

static void test_merchants(void) {
    OskInventory *inv = osk_inv_player();
    static u8 blob[256 << 10];
    OskMerchantInfo shop, fence, old;
    osk_inv_clear(inv);
    osk_witems_reset();
    osk_loot_set_level(5);
    CHECK(osk_merchant_info(FACTION, &shop) && shop.chest == REF && shop.base == CHEST && shop.list == WEAPON_LIST && !shop.buys_stolen);
    CHECK(osk_merchant_info(FENCE, &fence) && fence.buys_stolen);
    CHECK(osk_merchant_info(OLD_FACTION, &old) && old.chest == 0x7000 && old.base == CHEST2 && old.not_list && old.start_hour == 9); /* 'VEND' */
    CHECK(!osk_merchant_info(NOT_VENDOR, &old) && !osk_merchant_info(0xDEAD, &old));
    CHECK(osk_merchant_open_now(&shop, 8.f) && osk_merchant_open_now(&shop, 19.9f) && !osk_merchant_open_now(&shop, 20.f) && !osk_merchant_open_now(&shop, 7.9f));
    CHECK(osk_merchant_open_now(&fence, 23.f) && osk_merchant_open_now(&fence, 3.f) && !osk_merchant_open_now(&fence, 12.f));

    /* stock and gold: rolled on the first visit, kept for 48 hours */
    CHECK_EQ(osk_merchant_last_restock(REF), -1);
    OskInventory *c = osk_merchant_open(&shop, 10.4f);
    CHECK(c && osk_merchant_gold(REF) == 100 && c->n > 1);
    CHECK_EQ(osk_merchant_last_restock(REF), 10);
    const u32 day10 = stock_hash(c);
    osk_inv_remove(c, OSK_FORM_GOLD, 60);
    osk_inv_add(c, STONE, 1, 0);
    c = osk_merchant_open(&shop, 11.9f);
    CHECK(osk_merchant_gold(REF) == 40 && osk_inv_count(c, STONE) == 1);
    CHECK_EQ(osk_merchant_visit(REF, 11.99f), 0);
    /* an investment counts from the next restock on */
    osk_inv_add(inv, OSK_FORM_GOLD, 499, 0);
    CHECK_EQ(osk_merchant_invest(REF), OSK_ERR_UNSUPPORTED);
    g_perk[0] = 0x58F7B;
    CHECK_EQ(osk_merchant_invest(REF), OSK_ERR_NOT_FOUND);
    osk_inv_add(inv, OSK_FORM_GOLD, 11, 0);
    CHECK_EQ(osk_merchant_invest(REF), OSK_OK);
    CHECK(osk_merchant_invested(REF) && osk_inv_count(inv, OSK_FORM_GOLD) == 10);
    CHECK_EQ(osk_merchant_invest(REF), OSK_ERR_UNSUPPORTED);
    g_perk[0] = 0;
    CHECK_EQ(osk_merchant_invest_global(CHEST), INVEST_GLOB);
    CHECK_EQ(osk_merchant_invest_global(CHEST2), 0);
    CHECK_EQ(osk_merchant_gold(REF), 40);
    c = osk_merchant_open(&shop, 12.f);
    CHECK_EQ(osk_merchant_last_restock(REF), 12);
    CHECK(osk_merchant_gold(REF) == 600 && osk_inv_count(c, STONE) == 0);
    osk_inv_remove(c, OSK_FORM_GOLD, 500);
    CHECK(stock_hash(c) != day10); /* other goods than two days ago */
    const u32 day12 = stock_hash(osk_merchant_open(&shop, 13.f));
    osk_loot_forget(REF);          /* (dropped from the store: rolled again the same) */
    c = osk_merchant_open(&shop, 13.f);
    osk_inv_remove(c, OSK_FORM_GOLD, 500);
    CHECK_EQ(stock_hash(c), day12);
    /* Master Trader */
    osk_merchant_set_master_trader(1);
    c = osk_merchant_open(&shop, 14.f);
    CHECK_EQ(osk_merchant_gold(REF), 1600);
    /* a store without a list for it still gets what was invested */
    osk_merchant_open(&fence, 14.f);
    CHECK_EQ(osk_merchant_gold(REF2), 50);
    g_perk[0] = 0x58F7B;
    osk_inv_add(inv, OSK_FORM_GOLD, 500, 0);
    CHECK_EQ(osk_merchant_invest(REF2), OSK_OK);
    g_perk[0] = 0;
    osk_merchant_open(&fence, 16.f);
    CHECK_EQ(osk_merchant_gold(REF2), 550);

    /* saved */
    u32 n = osk_loot_save(blob, sizeof blob);
    CHECK(n > 0);
    osk_witems_reset();
    CHECK(!osk_merchant_invested(REF) && !osk_merchant_master_trader() && osk_merchant_last_restock(REF) == -1);
    for (u32 k = 0; k < n; k += 3) CHECK_EQ(osk_loot_load(blob, k), OSK_ERR_FORMAT);
    CHECK_EQ(osk_loot_load(blob, n), OSK_OK);
    CHECK(osk_merchant_invested(REF) && osk_merchant_master_trader() && osk_merchant_last_restock(REF) == 14);
    osk_merchant_open(&shop, 15.9f);
    CHECK_EQ(osk_merchant_gold(REF), 1600);
    osk_merchant_open(&shop, 400.f);
    CHECK_EQ(osk_merchant_gold(REF), 1600);
    /* LOOT v1: containers only */
    {
        struct { u32 h[3], c[4]; OskInvStack s; } v1 = {{OSK_FOURCC('O', 'S', 'L', 'T'), 1, 1}, {REF, CHEST, 0, 1}, {OSK_FORM_GOLD, 3, 0, OSK_ITEM_GOLD, 0}};
        CHECK_EQ(osk_loot_load(&v1, sizeof v1), OSK_OK);
        CHECK(osk_merchant_gold(REF) == 3 && !osk_merchant_invested(REF));
    }

    /* what they buy */
    const OskInvStack sword = {SWORD, 1, 0, OSK_ITEM_WEAPON, 0}, hot = {SWORD, 1, OSK_INVF_STOLEN, OSK_ITEM_WEAPON, 0}, plate = {JUNK, 1, 0, OSK_ITEM_MISC, 0},
                      stone = {STONE, 1, 0, OSK_ITEM_MISC, 0}, key = {KEY, 1, 0, OSK_ITEM_KEY, 0}, quest = {SWORD, 1, OSK_INVF_QUEST, OSK_ITEM_WEAPON, 0};
    CHECK(osk_merchant_buys(&shop, &sword, 0, 0) && !osk_merchant_buys(&shop, &stone, 0, 0) && !osk_merchant_buys(&shop, &hot, 0, 0));
    CHECK(osk_merchant_buys(&shop, &hot, 0, 1) && osk_merchant_buys(&shop, &stone, 1, 0)); /* the Fence and Merchant perks */
    CHECK(!osk_merchant_buys(&shop, &plate, 0, 0) && !osk_merchant_buys(&shop, &key, 1, 1) && !osk_merchant_buys(&shop, &quest, 1, 1));
    CHECK(osk_merchant_buys(&fence, &hot, 0, 0) && osk_merchant_buys(&fence, &sword, 0, 0)); /* a fence takes both */
    CHECK(osk_merchant_info(OLD_FACTION, &old) && !osk_merchant_buys(&old, &sword, 0, 0) && osk_merchant_buys(&old, &stone, 0, 0));
    int goods, stolen;
    g_perk[0] = 0x58F7A;
    osk_merchant_player_perks(&goods, &stolen);
    CHECK(goods && !stolen);
    g_perk[0] = 0x58F79;
    osk_merchant_player_perks(&goods, &stolen);
    CHECK(!goods && stolen);
    g_perk[0] = 0;

    /* a chest takes more than it was opened with, and the others keep what they have */
    osk_witems_reset();
    OskInventory *house = osk_loot_open(0x5000, CHEST2, OSK_CONT_KIND_CONTAINER);
    osk_loot_touch(0x5000);
    for (u32 i = 0; i < 200; i++) {
        OskInventory *o = osk_loot_open(0x5100 + i, CHEST2, OSK_CONT_KIND_CONTAINER);
        osk_inv_add(o, GEAR + 4 + i % 40, 1, 0);
        osk_loot_touch(0x5100 + i);
        CHECK_EQ(osk_inv_add(house, 0x20000 + i, 2, 0), 2);
        for (u32 k = 0; k < i % 60; k++) osk_inv_add(o, 0x30000 + k, (s32)(i + 1), 0);
    }
    for (u32 i = 200; i < 511; i++) CHECK_EQ(osk_inv_add(house, 0x20000 + i, 2, 0), 2);
    CHECK_EQ(osk_inv_add(house, 0x2FFFF, 1, 0), 0);
    n = osk_loot_save(blob, sizeof blob);
    for (int pass = 0; pass < 2; pass++) {
        int bad = 0;
        CHECK(osk_loot_stored() == 201 && house->n == 512 && osk_inv_count(house, OSK_FORM_GOLD) == 50);
        for (u32 i = 0; i < 511; i++) bad += osk_inv_count(house, 0x20000 + i) != 2;
        for (u32 i = 0; i < 200; i++) {
            OskInventory *o = osk_loot_open(0x5100 + i, CHEST2, OSK_CONT_KIND_CONTAINER);
            bad += o->n != 2 + i % 60 || osk_inv_count(o, OSK_FORM_GOLD) != 50 || osk_inv_count(o, GEAR + 4 + i % 40) != 1;
            for (u32 k = 0; k < i % 60; k++) bad += osk_inv_count(o, 0x30000 + k) != (s32)(i + 1);
        }
        CHECK_EQ(bad, 0);
        if (pass) break;
        CHECK(n > 0 && osk_loot_load(blob, n) == OSK_OK);
        house = osk_loot_open(0x5000, CHEST2, OSK_CONT_KIND_CONTAINER);
    }
    /* more containers than there is room for: untouched ones go first */
    for (u32 i = 0; i < 400; i++) CHECK(osk_loot_open(0x8000 + i, CHEST, OSK_CONT_KIND_CONTAINER) != NULL);
    CHECK(osk_loot_stored() == 201 && osk_inv_count(osk_loot_open(0x5000, CHEST2, OSK_CONT_KIND_CONTAINER), 0x20000 + 510) == 2);
    osk_witems_reset();

    /* containers remember the level and zone they were rolled for */
    u32 lv, zn;
    osk_loot_open_zone(0x6666, CHEST2, OSK_CONT_KIND_CONTAINER, 17, 0x123);
    CHECK(osk_loot_origin(0x6666, &lv, &zn) && lv == 17 && zn == 0x123 && !osk_loot_origin(0x6667, &lv, &zn));
    osk_witems_reset();
    osk_inv_clear(inv);
}

static void test_staffs(void) {
    OskInventory *inv = osk_inv_player();
    OskStaffRecipe r[4];
    osk_inv_clear(inv);
    CHECK(osk_staff_is_blank(STAFF) && !osk_staff_is_blank(STAFF_FIRE) && !osk_staff_is_blank(SWORD));
    CHECK_EQ(osk_staff_recipes(BENCH, r, 4), 1);
    CHECK(r[0].created == STAFF_FIRE && r[0].blank == STAFF && r[0].stone == STONE && r[0].stone_count == 2 && r[0].cobj == 0x800);
    CHECK_EQ(osk_staff_recipes(0, r + 1, 3), 0);
    osk_inv_add(inv, STAFF, 2, 0);
    osk_inv_add(inv, STONE, 1, 0);
    CHECK_EQ(osk_staff_craft(&r[0]), OSK_ERR_NOT_FOUND);
    CHECK_EQ(osk_inv_count(inv, STAFF), 2);
    osk_inv_add(inv, STONE, 2, 0);
    CHECK_EQ(osk_staff_craft(&r[0]), OSK_OK);
    CHECK(osk_inv_count(inv, STAFF) == 1 && osk_inv_count(inv, STONE) == 1 && osk_inv_count(inv, STAFF_FIRE) == 1);
    const u32 f = osk_staff_enchant(STAFF, STAFF_ENCH, STONE, 1);
    CHECK(f >= OSK_FORM_MADE && osk_inv_count(inv, f) == 1 && osk_inv_find(inv, STAFF) < 0 && osk_inv_count(inv, STONE) == 0);
    f32 cur, mx, cost;
    CHECK(osk_inv_weapon_charge(f, &cur, &mx, &cost) && mx == 3000.f && cost == 10.f);
    osk_inv_add(inv, STONE, 1, 0);
    CHECK_EQ(osk_staff_enchant(STAFF, STAFF_ENCH, STONE, 1), 0); /* no blank one left: the enchanted one is not taken for it */
    CHECK(osk_inv_count(inv, f) == 1 && osk_inv_count(inv, STONE) == 1);
    osk_inv_clear(inv);
    osk_made_reset();
}

static u32 s_used_form, s_used_n;
static void note_used(u32 form, const OskItemEffect *fx, u32 n) { (void)fx, s_used_form = form, s_used_n = n; }

/* The perk entries the inventory asks: worn armour's weight, ingredients, poison doses, soul gems, Soul Siphon. */
static void test_inventory_perks(void) {
    static PerkWorld w;
    static OskPerkActive act[8];
    static u32 perks[8];
    const OskPerkFns fns = {world_cond, world_av, world_random, world_add, world_remove, world_stage, &w};
    OskPerkOwner o;
    osk_perks_init(&o, 0x14, osk_perk_table(), &fns, act, N_OF(act), perks, N_OF(perks));
    OskInventory *inv = osk_inv_player();
    OskInvEquipStats st;
    osk_inv_clear(inv);
    osk_inv_set_perks(&o);

    /* 32: the worn one weighs nothing, the spare one and somebody else's do */
    osk_inv_add(inv, HELMET, 2, 0);
    CHECK_EQ(osk_inv_equip(HELMET, 1), OSK_OK);
    CHECK_F(osk_inv_carry_weight(inv, 0, 0), 16.f);
    osk_inv_equip_stats(&st);
    CHECK_F(st.equip_weight, 8.f);
    CHECK(osk_perks_add(&o, 0x4000 + OSK_EP_MOD_ARMOR_WEIGHT, 0));
    CHECK_F(osk_inv_carry_weight(inv, 0, 0), 8.f);
    osk_inv_equip_stats(&st);
    CHECK_F(st.equip_weight, 0.f);
    OskInvStack bs[4];
    OskInventory box;
    osk_inv_init(&box, bs, 4);
    osk_inv_add(&box, HELMET, 1, 0);
    box.s[0].flags |= OSK_INVF_EQUIPPED;
    CHECK_F(osk_inv_carry_weight(&box, 0, 0), 8.f);
    osk_inv_clear(inv);

    /* 72 */
    CHECK_EQ(osk_ingr_known(HERB), 0);
    osk_inv_add(inv, HERB, 3, 0);
    osk_inv_set_used_fn(note_used); /* (the scripts of its effects start from this) */
    CHECK_EQ(osk_inv_use(HERB), OSK_OK);
    osk_inv_set_used_fn(NULL);
    CHECK(s_used_form == HERB && s_used_n == 1);
    CHECK_EQ(osk_ingr_known(HERB), 1);
    CHECK(osk_perks_add(&o, 0x4000 + OSK_EP_MODIFY_INITIAL_INGREDIENT_EFFECTS_LEARNED, 0));
    CHECK_EQ(osk_inv_use(HERB), OSK_OK);
    CHECK_EQ(osk_ingr_known(HERB), 7);
    osk_inv_clear(inv);

    /* 83 */
    u32 poison = 0, doses = 0;
    osk_inv_add(inv, FLAME, 1, 0), osk_inv_add(inv, POISON, 2, 0);
    CHECK_EQ(osk_inv_equip_stack(0, 0, 1), OSK_OK);
    CHECK_EQ(osk_inv_apply_poison(FLAME, POISON), OSK_OK);
    osk_inv_weapon_poison_for(FLAME, &poison, &doses, NULL, 0);
    CHECK(poison == POISON && doses == 1);
    osk_inv_clear(inv);
    CHECK(osk_perks_add(&o, 0x4000 + OSK_EP_MOD_POISON_DOSE_COUNT, 0));
    osk_inv_add(inv, FLAME, 1, 0), osk_inv_add(inv, POISON, 1, 0);
    CHECK_EQ(osk_inv_equip_stack(0, 0, 1), OSK_OK);
    CHECK_EQ(osk_inv_apply_poison(FLAME, POISON), OSK_OK);
    osk_inv_weapon_poison_for(FLAME, &poison, &doses, NULL, 0);
    CHECK_EQ(doses, 3);
    osk_inv_clear(inv);

    /* 49, 78 on a weapon with 100 of 5000 charge */
    f32 cur = 0.f, mx = 0.f, cost = 0.f;
    OskItemExtra x;
    memset(&x, 0, sizeof x);
    x.has = OSK_XD_CHARGE, x.charge = 100.f;
    osk_inv_add_extra(inv, BIG_FLAME, 1, 0, &x);
    CHECK_EQ(osk_inv_equip_stack(0, 0, 1), OSK_OK);
    osk_inv_add(inv, GEM_PETTY, 2, 0);
    CHECK_EQ(osk_inv_weapon_recharge(BIG_FLAME, GEM_PETTY), OSK_OK);
    CHECK(osk_inv_weapon_charge(BIG_FLAME, &cur, &mx, &cost));
    CHECK_F(mx, 5000.f);
    CHECK_F(cur, 350.f);
    CHECK(osk_perks_add(&o, 0x4000 + OSK_EP_MOD_SOUL_GEM_RECHARGE, 0));
    CHECK_EQ(osk_inv_weapon_recharge(BIG_FLAME, GEM_PETTY), OSK_OK);
    osk_inv_weapon_charge(BIG_FLAME, &cur, &mx, &cost);
    CHECK_F(cur, 850.f); /* 250 + 250 */
    CHECK_F(osk_inv_weapon_soul_siphon(BIG_FLAME, 0, VICTIM, 40), 0.f);
    CHECK(osk_perks_add(&o, 0x4000 + OSK_EP_MODIFY_SOUL_PCT_CAPTURED_TO_WEAPON, 0));
    CHECK_F(osk_inv_weapon_soul_siphon(BIG_FLAME, 0, VICTIM, 40), 150.f);
    CHECK_F(osk_inv_weapon_soul_siphon(BIG_FLAME, 0, OTHER, 40), 0.f);
    osk_inv_weapon_charge(BIG_FLAME, &cur, &mx, &cost);
    CHECK_F(cur, 1000.f);
    osk_inv_set_perks(NULL);
    CHECK_F(osk_inv_weapon_soul_siphon(BIG_FLAME, 0, VICTIM, 40), 0.f);
    osk_inv_clear(inv);
    osk_perks_clear(&o);
}

/* Every <skill>Mod (96..112, enchantments) and <skill>PowerMod (135..151, potions) reaches the bonus it stands for; a skill
 * itself (Fortify Enchanting) is that value alone. */
static void test_skill_mods(void) {
#define B(f) (int)offsetof(OskInvEnchBonuses, f)
    static const int mod[17] = {B(weapon_dmg_pct[0]), B(weapon_dmg_pct[1]), B(weapon_dmg_pct[2]), B(fortify_block), B(fortify_smithing),
        B(armor_taken_pct[0]), B(armor_taken_pct[1]), B(fortify_pickpocket), B(fortify_lockpicking), B(fortify_sneak), B(fortify_alchemy),
        B(fortify_barter), B(school_cost_pct[0]), B(school_cost_pct[1]), B(school_cost_pct[2]), B(school_cost_pct[3]), B(school_cost_pct[4])};
    static const int power[17] = {B(weapon_dmg_pct[0]), B(weapon_dmg_pct[1]), B(weapon_dmg_pct[2]), B(fortify_block), B(fortify_smithing),
        B(armor_taken_pct[0]), B(armor_taken_pct[1]), B(fortify_pickpocket), B(fortify_lockpicking), B(fortify_sneak), B(fortify_alchemy),
        B(fortify_barter), B(school_power_pct[0]), B(school_power_pct[1]), B(school_power_pct[2]), B(school_power_pct[3]), B(school_power_pct[4])};
#undef B
    OskInventory *inv = osk_inv_player();
    OskInvEnchBonuses b;
    const f32 *v = (const f32 *)&b;
    for (u32 pass = 0; pass < 2; pass++)
        for (u32 i = 0; i < 17; i++) {
            const u32 av = (pass ? 135u : 96u) + i, item = (pass ? AV_POTION : AV_RING) + av;
            const u32 want = (u32)(pass ? power : mod)[i] / 4u;
            osk_inv_clear(inv);
            osk_inv_add(inv, item, 1, 0);
            CHECK_EQ(pass ? osk_inv_use(item) : osk_inv_equip(item, 1), OSK_OK);
            osk_inv_total_bonuses(&b);
            CHECK_F(v[want], pass ? 30.f : 20.f);
            u32 others = 0; /* nothing else changes but the value itself */
            for (u32 k = 0; k < offsetof(OskInvEnchBonuses, waterbreathing) / 4u; k++) others += k != want && k != av && v[k] != 0.f;
            CHECK_EQ(others, 0);
            f32 d[3];
            osk_inv_effects_tick(1000.f, d); /* the potion wears off */
        }
    /* BypassVendorStolenCheck, BypassVendorKeywordCheck: what the perks Fence and Merchant say, without them */
    int goods = 9, stolen = 9;
    memset(g_perk, 0, sizeof g_perk);
    osk_inv_clear(inv);
    osk_merchant_player_perks(&goods, &stolen);
    CHECK(!goods && !stolen);
    osk_inv_add(inv, AV_RING + 93u, 1, 0), osk_inv_add(inv, AV_RING + 94u, 1, 0);
    CHECK_EQ(osk_inv_equip(AV_RING + 93u, 1), OSK_OK);
    osk_merchant_player_perks(&goods, &stolen);
    CHECK(!goods && stolen);
    CHECK_EQ(osk_inv_equip(AV_RING + 94u, 1), OSK_OK);
    osk_merchant_player_perks(&goods, &stolen);
    CHECK(goods && !stolen);
    osk_inv_clear(inv);
}

static f32 half_resisted(s32 av) { return av == OSK_AV_POISON_RESIST ? .5f : 1.f; }
static f32 immune(s32 av) { (void)av; return 0.f; }
static void test_worn_and_eaten(void) {
    OskInventory *inv = osk_inv_player();
    OskInvEnchBonuses b;
    f32 d[3];
    osk_inv_clear(inv);
    osk_inv_effects_tick(1000.f, d);
    osk_inv_add(inv, ROBE, 1, 0);
    CHECK_EQ(osk_inv_equip(ROBE, 1), OSK_OK);
    osk_inv_total_bonuses(&b);
    for (u32 i = 0; i < 6; i++) CHECK_F(b.av_mod[OSK_AV_HEAL_RATE + i], 5.f + (f32)i); /* all of them, not the first four */
    osk_inv_clear(inv);
    /* what is bad for him hurts, less the more he resists it */
    static f32 (*const fn[3])(s32) = {NULL, half_resisted, immune};
    static const f32 hurt[3] = {-12.f, -6.f, 0.f};
    for (u32 i = 0; i < 3; i++) {
        osk_inv_set_resist_fn(fn[i]);
        osk_inv_add(inv, HARM, 1, 0);
        CHECK_EQ(osk_inv_use(HARM), OSK_OK);
        d[0] = d[1] = d[2] = 0.f;
        osk_inv_effects_tick(1.f, d);
        CHECK_F(d[0], hurt[i]);
        CHECK_F(d[1], 0.f);
    }
    osk_inv_set_resist_fn(NULL);
    /* two of a kind: the stronger counts while it lasts, whichever came last; the same again starts anew */
    osk_inv_add(inv, STRONG, 2, 0), osk_inv_add(inv, WEAK, 2, 0), osk_inv_add(inv, SOUP, 2, 0), osk_inv_add(inv, STEW, 1, 0);
    OskInvEffect l[8];
    CHECK_EQ(osk_inv_use(STRONG), OSK_OK);
    CHECK_EQ(osk_inv_use(WEAK), OSK_OK);
    osk_inv_total_bonuses(&b);
    CHECK_F(b.weapon_dmg_pct[0], 50.f);
    CHECK_EQ(osk_inv_effect_list(l, 8), 1);
    osk_inv_effects_tick(8.f, d);
    CHECK_EQ(osk_inv_use(STRONG), OSK_OK);
    osk_inv_effects_tick(8.f, d);
    osk_inv_total_bonuses(&b);
    CHECK_F(b.weapon_dmg_pct[0], 50.f);
    osk_inv_effects_tick(3.f, d);
    osk_inv_total_bonuses(&b);
    CHECK_F(b.weapon_dmg_pct[0], 20.f);
    osk_inv_effects_tick(60.f, d);
    osk_inv_total_bonuses(&b);
    CHECK_F(b.weapon_dmg_pct[0], 0.f);
    /* different soups add up, the same one twice does not */
    CHECK_EQ(osk_inv_use(SOUP), OSK_OK);
    CHECK_EQ(osk_inv_use(STEW), OSK_OK);
    CHECK_EQ(osk_inv_use(SOUP), OSK_OK);
    d[0] = 0.f;
    osk_inv_effects_tick(10.f, d);
    CHECK_F(d[0], 30.f);
    osk_inv_effects_tick(1000.f, d);
    osk_inv_clear(inv);
}

static void test_items(void) {
    const char *path = tmp_path("items.osk");
    make_items(path);
    CHECK(osk_pak_mount(path) != NULL);
    osk_rec_shared_reset();
    CHECK_EQ(osk_items_init(), OSK_OK);
    osk_inv_set_perk_fn(player_has);
    test_extra_data();
    test_inventory_perks();
    test_skill_mods();
    test_worn_and_eaten();
    test_made();
    test_merchants();
    test_staffs();
    osk_inv_set_perk_fn(NULL);
    unmount();
    remove(path);
}

/* ------------------------------------------------------------------ 6. the real thing */
#ifdef OSK_RECORDS_EXE
static u32 g_real_has;
static int real_cond(void *u, const OskRecCond *c, u32 subject) { /* HasPerk 448, HasKeyword 182 (560 = WornHasKeyword ...) */
    (void)u;
    if (c->func == 448) return osk_perk_cond_compare(c, c->param1 == g_real_has, c->value.f);
    u32 kw[32];
    const u32 n = osk_items_keywords(subject, kw, 32);
    int has = 0;
    for (u32 i = 0; i < n; i++) has |= kw[i] == c->param1;
    return osk_perk_cond_compare(c, (f32)has, c->value.f);
}

static void test_skyrim(void) {
    const char *env = getenv("OSK_SKYRIM_DATA"), *home = getenv("HOME");
    char data[1024], p[1200], out[700];
    if (env) snprintf(data, sizeof data, "%s", env);
    else snprintf(data, sizeof data, "%s/Library/Application Support/Steam/steamapps/common/Skyrim/Data", home ? home : ".");
    snprintf(p, sizeof p, "%s/Skyrim.esm", data);
    FILE *f = fopen(p, "rb");
    if (!f) { printf("Skyrim.esm: skipped (not found)\n"); return; }
    fclose(f);
    remove_outputs();
    snprintf(out, sizeof out, "%s/records.osk", g_dir);
    CHECK_EQ(run_converter(data, "Skyrim.esm,Update.esm", out), 0);
    if (!osk_pak_mount(out)) { CHECK(!"no records.osk"); return; }
    osk_rec_shared_reset();
    CHECK_EQ(osk_items_init(), OSK_OK);

    /* default objects: the file says what the fallback says */
    u32 filled = 0;
    for (u32 i = 0; i < OSK_DOBJ_COUNT; i++) { CHECK_EQ(osk_rec_dobj(i), dobj_fallback(i)); filled += osk_rec_dobj(i) != 0; }
    CHECK_EQ(filled, 272);
    static const struct { const char *t; u32 n; } counts[] = {{"RELA", 642}, {"ASTP", 20}, {"LCRT", 406}, {"AACT", 69}, {"BPTD", 35}, {"DUAL", 2},
        {"EFSH", 169}, {"RFCT", 103}, {"ANIO", 63}, {"CAMS", 192}, {"CPTH", 193}, {"FSTP", 116}, {"FSTS", 35}, {"EYES", 8}, {"FACX", 1085}, {"DISE", 13}};
    for (u32 i = 0; i < N_OF(counts); i++) {
        const OskRecLookup *t = osk_rec_shared(FCC(counts[i].t));
        CHECK_EQ(t ? t->hdr.count : 0, counts[i].n);
    }
    CHECK_F(osk_rec_gmst_f32("fMagicCasterPCSkillCostBase", 0.f), 0.0025f);
    CHECK_EQ(osk_rec_gmst_i32("iDaysToRespawnVendor", 0), 2);

    /* Armsman, Haggling, Intimidation as the game has them */
    const OskPerkFns fns = {real_cond, NULL, NULL, NULL, NULL, NULL, NULL};
    static OskPerkActive act[512];
    static u32 perks[400];
    OskPerkOwner o;
    osk_perks_init(&o, 0x14, osk_perk_table(), &fns, act, 512, perks, 400);
    const u32 IRON_SWORD = 0x12EB7, IRON_GREATSWORD = 0x1359D;
    g_real_has = 0;
    CHECK(osk_perks_add(&o, 0xBABE4, 1));
    CHECK_F(osk_perk_value3(&o, OSK_EP_MOD_ATTACK_DAMAGE, IRON_SWORD, 0x7, 10.f), 12.f);
    CHECK_F(osk_perk_value3(&o, OSK_EP_MOD_ATTACK_DAMAGE, IRON_GREATSWORD, 0x7, 10.f), 10.f);
    g_real_has = 0x79343; /* the next rank: it alone counts */
    CHECK(osk_perks_add(&o, 0x79343, 1));
    CHECK_F(osk_perk_value3(&o, OSK_EP_MOD_ATTACK_DAMAGE, IRON_SWORD, 0x7, 10.f), 14.f);
    osk_perks_add(&o, 0x105F29, 1);
    CHECK_F(osk_perk_value2(&o, 43, 0x7, 1.f), 2.f);
    osk_perks_clear(&o);
    const OskRecLookup *pt = osk_rec_shared(FCC("PRKE"));
    for (u32 i = 0; pt && i < pt->hdr.count; i++) CHECK(osk_perks_add(&o, pt->keys[i], 1)); /* every perk there is */
    CHECK_EQ(o.refused, 0);
    CHECK_EQ(o.first[OSK_EP_COUNT], 450);

    /* every merchant: the chest is known, holds its gold and fits */
    const OskRecLookup *fx = osk_rec_shared(FCC("FACX"));
    u32 shops = 0, most = 0, poor = 0, full = 0;
    osk_merchant_set_master_trader(1);
    for (u32 lv = 1; lv <= 81; lv += 40) {
        osk_loot_set_level(lv);
        for (u32 i = 0; fx && i < fx->hdr.count; i++) {
            OskMerchantInfo mi;
            if (!osk_merchant_info(fx->keys[i], &mi) || !mi.chest || !osk_items_is_container(mi.base)) continue;
            const OskInventory *c = osk_merchant_open(&mi, (f32)(lv * 10));
            shops += lv == 1;
            if (!c) { CHECK(0); continue; }
            if (c->n > most) most = c->n;
            full += c->n >= OSK_CONT_STACKS;
            poor += osk_inv_count(c, OSK_FORM_GOLD) < 50 && mi.base != 0xBBCD0; /* (that chest has none in Skyrim.esm) */
        }
    }
    CHECK(shops > 80);
    CHECK_EQ(full, 0);
    CHECK_EQ(poor, 0);
    printf("Skyrim.esm: %u merchants, at most %u stacks in a chest\n", shops, most);
    osk_witems_reset();
    osk_loot_set_level(1);
    unmount();
    remove_outputs();
}
#endif

int main(void) {
    const char *t = getenv("TMPDIR");
#ifdef _WIN32
    if (!t) t = getenv("TEMP");
#endif
    snprintf(g_dir, sizeof g_dir, "%s", OSK_PARITY_DIR[0] ? OSK_PARITY_DIR : t ? t : "/tmp");
    test_no_tables();
    test_gmst_and_dobj_table();
#ifdef OSK_RECORDS_EXE
    test_converter();
#endif
    test_actor_values();
    test_perks();
    test_perk_consumers();
    test_play_perks();
    test_pickpocket_settings();
    test_bow_settings();
    test_items();
#ifdef OSK_RECORDS_EXE
    test_skyrim();
#endif
    if (g_fail) { fprintf(stderr, "test_rpg_data_parity: %d of %d checks FAILED\n", g_fail, g_checks); return 1; }
    printf("test_rpg_data_parity: OK (%d checks)\n", g_checks);
    return 0;
}
