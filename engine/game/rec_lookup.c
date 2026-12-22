/* See rec_lookup.h (Agent G1). */
#include "game/rec_lookup.h"

#include <osk/hash.h>
#include <osk/records_ext.h>
#include <osk/records_ui.h>

#include <stdlib.h>
#include <string.h>

#include "asset/pak.h"

/* T-P3: shared resident payload ranges */
#define REC_RES_SLOTS 96
static struct { const void *entry; u8 *mem; u32 off, size, refs; } s_res[REC_RES_SLOTS];
static u32 s_res_bytes;

u32 osk_rec_lookup_resident_bytes(void) { return s_res_bytes; }

static const u8 *res_acquire(const OskPak *pak, const OskPakEntry *e, u32 off, u32 size) {
    int free_i = -1;
    for (int i = 0; i < REC_RES_SLOTS; i++) {
        if (s_res[i].refs && s_res[i].entry == e && s_res[i].off == off && s_res[i].size == size) {
            s_res[i].refs++;
            return s_res[i].mem;
        }
        if (!s_res[i].refs && free_i < 0) free_i = i;
    }
    if (free_i < 0) return NULL;
    u8 *m = (u8 *)malloc(size ? size : 1);
    if (!m) return NULL;
    if (osk_pak_read_sync(pak, e, off, m, size) != (s64)size) { free(m); return NULL; }
    s_res[free_i].entry = e;
    s_res[free_i].mem = m;
    s_res[free_i].off = off;
    s_res[free_i].size = size;
    s_res[free_i].refs = 1;
    s_res_bytes += size;
    return m;
}

static void res_release(const u8 *mem) {
    for (int i = 0; i < REC_RES_SLOTS; i++)
        if (s_res[i].refs && s_res[i].mem == mem) {
            if (--s_res[i].refs == 0) {
                free(s_res[i].mem);
                s_res_bytes -= s_res[i].size;
                s_res[i].mem = NULL;
                s_res[i].entry = NULL;
            }
            return;
        }
}

/* bytes [off, off + n) of the payload: from the resident range when it covers them, else a pak read */
static int rec_read(const OskRecLookup *t, u32 off, void *out, u32 n) {
    if (t->res && off >= t->res_off && (u64)off + n <= (u64)t->res_off + t->res_size) {
        memcpy(out, t->res + (off - t->res_off), n);
        return 1;
    }
    return osk_pak_read_sync((const OskPak *)t->pak, (const OskPakEntry *)t->entry, off, out, n) == (s64)n;
}

int osk_rec_lookup_open(OskRecLookup *t, u32 fourcc) {
    memset(t, 0, sizeof *t);
    OskPak *pak = NULL;
    const OskPakEntry *e = osk_assets_find(osk_synth_key(OSK_ASSET_RECORDS, OSK_REC_KIND_TABLE, fourcc, 0), &pak);
    if (!e || e->size < sizeof t->hdr) return 0;
    if (osk_pak_read_sync(pak, e, 0, &t->hdr, sizeof t->hdr) != (s64)sizeof t->hdr || t->hdr.magic != OSK_RECORDS_MAGIC)
        return 0;
    t->pak = pak;
    t->entry = e;
    int is_pool = t->hdr.rec_type == OSK_FOURCC('S', 'T', 'R', 'P') || t->hdr.rec_type == OSK_FOURCC('A', 'S', 'T', 'R') ||
                  t->hdr.rec_type == OSK_FOURCC('S', 'T', 'R', 'L') || t->hdr.rec_type == OSK_FOURCC('P', 'C', 'L', 'S'); /* string pools have no key column */
    if (e->size <= OSK_REC_RESIDENT_FULL_KB * 1024u) {
        t->res = res_acquire(pak, e, 0, e->size);
        t->res_off = 0;
        t->res_size = t->res ? e->size : 0;
    } else if (!is_pool && t->hdr.key_kind != 0xFFFF && t->hdr.row_size &&
               (u64)t->hdr.count * t->hdr.row_size <= OSK_REC_RESIDENT_ROWS_KB * 1024u &&
               (u64)t->hdr.rows_offset + (u64)t->hdr.count * t->hdr.row_size <= e->size) {
        u32 n = t->hdr.count * t->hdr.row_size;
        t->res = res_acquire(pak, e, t->hdr.rows_offset, n);
        t->res_off = t->hdr.rows_offset;
        t->res_size = t->res ? n : 0;
    }
    if (t->res && t->res_off == 0 && !is_pool && t->hdr.key_kind != 0xFFFF && t->hdr.count &&
        t->hdr.keys_offset + t->hdr.count * 4u <= e->size && (t->hdr.keys_offset & 3u) == 0) {
        t->keys = (u32 *)(uintptr_t)(t->res + t->hdr.keys_offset); /* key column inside the resident copy */
        t->keys_shared = 1;
    } else if (t->hdr.key_kind != 0xFFFF && !is_pool && t->hdr.count) {
        u32 n = t->hdr.count * 4u;
        if (t->hdr.keys_offset + n > e->size || !(t->keys = (u32 *)malloc(n)) ||
            osk_pak_read_sync(pak, e, t->hdr.keys_offset, t->keys, n) != (s64)n) {
            free(t->keys);
            t->keys = NULL;
            if (t->res) res_release(t->res);
            t->res = NULL;
            return 0;
        }
    }
    t->ok = 1;
    return 1;
}

void osk_rec_lookup_close(OskRecLookup *t) {
    if (!t->keys_shared) free(t->keys);
    if (t->res) res_release(t->res);
    memset(t, 0, sizeof *t);
}

int osk_rec_lookup_row_at(const OskRecLookup *t, u32 i, void *out, u32 cap) {
    memset(out, 0, cap); /* no row, or a shorter one (an older pak): zeros, never what was on the caller's stack */
    if (!t->ok || i >= t->hdr.count) return 0;
    u32 n = t->hdr.row_size < cap ? t->hdr.row_size : cap;
    const OskPakEntry *e = (const OskPakEntry *)t->entry;
    u32 off = t->hdr.rows_offset + i * t->hdr.row_size;
    if (off + n > e->size) return 0;
    if (rec_read(t, off, out, n)) return 1;
    memset(out, 0, cap);
    return 0;
}

int osk_rec_lookup_row(const OskRecLookup *t, u32 key, void *out, u32 cap) {
    memset(out, 0, cap);
    if (!t->ok || !t->keys) return 0;
    u32 lo = 0, hi = t->hdr.count;
    while (lo < hi) {
        u32 mid = lo + ((hi - lo) >> 1);
        if (t->keys[mid] < key) lo = mid + 1;
        else hi = mid;
    }
    if (lo >= t->hdr.count || t->keys[lo] != key) return 0;
    return osk_rec_lookup_row_at(t, lo, out, cap);
}

u32 osk_rec_lookup_list(const OskRecLookup *t, OskRecList l, u32 eu, u32 *out, u32 cap) {
    if (!t->ok || !l.count || !eu) return 0;
    u32 n = l.count < cap ? l.count : cap;
    const OskPakEntry *e = (const OskPakEntry *)t->entry;
    u32 off = t->hdr.lists_offset + l.first * eu * 4u, bytes = n * eu * 4u;
    if (off + bytes > e->size) return 0;
    return rec_read(t, off, out, bytes) ? n : 0;
}

int osk_rec_lookup_list_range(const OskRecLookup *t, OskRecList l, u32 eu, u32 cap, u32 *off, u32 *bytes) {
    if (!t->ok || !l.count || !eu || !cap) return -1;
    u32 n = l.count < cap ? l.count : cap;
    const OskPakEntry *e = (const OskPakEntry *)t->entry;
    *off = t->hdr.lists_offset + l.first * eu * 4u;
    *bytes = n * eu * 4u;
    if ((u64)*off + *bytes > e->size) return -1;
    return t->res && *off >= t->res_off && (u64)*off + *bytes <= (u64)t->res_off + t->res_size;
}

int osk_rec_lookup_str(const OskRecLookup *pool, u32 off, char *out, u32 cap) {
    if (!cap) return 0;
    out[0] = 0;
    if (!pool->ok) return 0;
    const OskPakEntry *e = (const OskPakEntry *)pool->entry;
    u32 at = pool->hdr.rows_offset + off;
    if (at >= e->size) return 0;
    u32 n = e->size - at < cap - 1 ? e->size - at : cap - 1;
    const int ok = rec_read(pool, at, out, n);
    out[ok ? n : 0] = 0;
    return ok;
}

/* ------------------------------------------------------------------ in place */
static const void *res_ptr(const OskRecLookup *t, u64 off, u64 n) {
    if (!t->res || off < t->res_off || off + n > (u64)t->res_off + t->res_size) return NULL;
    return t->res + (off - t->res_off);
}

const void *osk_rec_lookup_row_ptr(const OskRecLookup *t, u32 key) {
    if (!t->ok || !t->keys) return NULL;
    u32 lo = 0, hi = t->hdr.count;
    while (lo < hi) {
        u32 mid = lo + ((hi - lo) >> 1);
        if (t->keys[mid] < key) lo = mid + 1;
        else hi = mid;
    }
    if (lo >= t->hdr.count || t->keys[lo] != key) return NULL;
    return res_ptr(t, t->hdr.rows_offset + (u64)lo * t->hdr.row_size, t->hdr.row_size);
}

const void *osk_rec_lookup_list_ptr(const OskRecLookup *t, OskRecList l, u32 eu, u32 *out_count) {
    if (out_count) *out_count = 0;
    if (!t->ok || !l.count || !eu || (u64)(l.first + (u64)l.count) * eu > t->hdr.lists_count) return NULL;
    const void *p = res_ptr(t, t->hdr.lists_offset + (u64)l.first * eu * 4u, (u64)l.count * eu * 4u);
    if (p && out_count) *out_count = l.count;
    return p;
}

/* ------------------------------------------------------------------ shared tables */
enum {
    S_RELA, S_RELX, S_ASTP, S_LCRT, S_AACT, S_BPTD, S_DUAL, S_EFSH, S_RFCT, S_ANIO, S_CAMS, S_CPTH, S_FSTP, S_FSTS, S_EYES,
    S_FACX, S_DISE, S_DOBJ, S_PRKE, S_GMST, S_STRP, S_FLST, S_VEND, S_COBJ, S_ECZN, S_PLCM, S_COUNT
};
static const struct { char tag[5]; u16 row; } kShared[S_COUNT] = {
    {"RELA", sizeof(OskRecRela)}, {"RELX", sizeof(OskRecRelx)}, {"ASTP", sizeof(OskRecAstp)}, {"LCRT", sizeof(OskRecLcrt)},
    {"AACT", sizeof(OskRecAact)}, {"BPTD", sizeof(OskRecBptd)}, {"DUAL", sizeof(OskRecDual)}, {"EFSH", sizeof(OskRecEfsh)},
    {"RFCT", sizeof(OskRecRfct)}, {"ANIO", sizeof(OskRecAnio)}, {"CAMS", sizeof(OskRecCams)}, {"CPTH", sizeof(OskRecCpth)},
    {"FSTP", sizeof(OskRecFstp)}, {"FSTS", sizeof(OskRecFsts)}, {"EYES", sizeof(OskRecEyes)}, {"FACX", sizeof(OskRecFacx)},
    {"DISE", sizeof(OskRecDise)}, {"DOBJ", sizeof(OskRecDobj)}, {"PRKE", 0 /* records_ext.h checks it */},
    {"GMST", sizeof(OskRecGmst)}, {"STRP", 0}, {"FLST", sizeof(OskRecFlst)}, {"VEND", sizeof(OskRecVend)},
    {"COBJ", sizeof(OskRecCobj)}, {"ECZN", sizeof(OskRecEczn)}, {"PLCM", sizeof(OskRecPlcm)}};
static struct { OskRecLookup t; u32 mounts; } s_shared[S_COUNT]; /* mounts: osk_pak_mount_count + 1 when last resolved */
u32 osk_rec_gmst_generation = 1;
static u32 s_dobj[OSK_DOBJ_COUNT];
static u32 s_dobj_mounts;

static u32 fcc(const char *t) { return OSK_FOURCC(t[0], t[1], t[2], t[3]); }

static const OskRecLookup *shared(int s) {
    OskRecLookup *t = &s_shared[s].t;
    const u32 mounts = osk_pak_mount_count() + 1u;
    if (s_shared[s].mounts == mounts) return t->ok ? t : NULL;
    s_shared[s].mounts = mounts;
    const u32 tag = fcc(kShared[s].tag);
    if (t->ok) { /* other paks since: still the same table? */
        OskPak *pak = NULL;
        if (osk_assets_find(osk_synth_key(OSK_ASSET_RECORDS, OSK_REC_KIND_TABLE, tag, 0), &pak) == (const OskPakEntry *)t->entry && pak == t->pak)
            return t;
        osk_rec_lookup_close(t);
        if (s == S_GMST && !++osk_rec_gmst_generation) osk_rec_gmst_generation = 1;
    }
    if (osk_rec_lookup_open(t, tag) && kShared[s].row && t->hdr.row_size != kShared[s].row) osk_rec_lookup_close(t);
    return t->ok ? t : NULL;
}

const OskRecLookup *osk_rec_shared(u32 tag) {
    for (int s = 0; s < S_COUNT; s++)
        if (fcc(kShared[s].tag) == tag) return shared(s);
    return NULL;
}

void osk_rec_shared_preload(void) {
    for (int s = 0; s < S_COUNT; s++) shared(s);
    osk_rec_dobj(0);
}

void osk_rec_shared_reset(void) {
    for (int s = 0; s < S_COUNT; s++) {
        if (s_shared[s].t.ok) osk_rec_lookup_close(&s_shared[s].t);
        s_shared[s].mounts = 0;
    }
    s_dobj_mounts = 0;
    if (!++osk_rec_gmst_generation) osk_rec_gmst_generation = 1;
}

int osk_rec_shared_str(OskRecStr str, char *out, u32 cap) {
    if (!cap) return 0;
    out[0] = 0;
    const OskRecLookup *t = str ? shared(S_STRP) : NULL;
    if (!t || !osk_rec_lookup_str(t, str, out, cap)) { out[0] = 0; return 0; }
    return out[0] != 0;
}

static const void *row(int s, u32 form) {
    const OskRecLookup *t = form ? shared(s) : NULL;
    return t ? osk_rec_lookup_row_ptr(t, form) : NULL;
}
static const void *list(int s, const OskRecList *l, u32 eu, u32 *n) {
    const OskRecLookup *t = l ? shared(s) : NULL;
    if (n) *n = 0;
    return t ? osk_rec_lookup_list_ptr(t, *l, eu, n) : NULL;
}
#define ROW(T, name, S) \
    const T *name(u32 form) { return (const T *)row(S, form); }
ROW(OskRecRela, osk_rec_rela, S_RELA)
ROW(OskRecAstp, osk_rec_astp, S_ASTP)
ROW(OskRecLcrt, osk_rec_lcrt, S_LCRT)
ROW(OskRecAact, osk_rec_aact, S_AACT)
ROW(OskRecBptd, osk_rec_bptd, S_BPTD)
ROW(OskRecDual, osk_rec_dual, S_DUAL)
ROW(OskRecEfsh, osk_rec_efsh, S_EFSH)
ROW(OskRecRfct, osk_rec_rfct, S_RFCT)
ROW(OskRecPlcm, osk_rec_plcm, S_PLCM)
int osk_rec_plcm_ready(void) { return shared(S_PLCM) != NULL; }
ROW(OskRecAnio, osk_rec_anio, S_ANIO)
ROW(OskRecCams, osk_rec_cams, S_CAMS)
ROW(OskRecCpth, osk_rec_cpth, S_CPTH)
ROW(OskRecFstp, osk_rec_fstp, S_FSTP)
ROW(OskRecEyes, osk_rec_eyes, S_EYES)
ROW(OskRecFacx, osk_rec_facx, S_FACX)
ROW(OskRecDise, osk_rec_dise, S_DISE)
#undef ROW

#define LIST(T, name, S, R, field) \
    const T *name(u32 form, u32 *n) { \
        const R *r = (const R *)row(S, form); \
        return (const T *)list(S, r ? &r->field : NULL, sizeof(T) / 4u, n); \
    }
LIST(OskRecBodyPart, osk_rec_bptd_parts, S_BPTD, OskRecBptd, parts)
LIST(u32, osk_rec_cpth_shots, S_CPTH, OskRecCpth, shots)
LIST(OskRecCond, osk_rec_cpth_conds, S_CPTH, OskRecCpth, conds)
LIST(OskRecFacxRank, osk_rec_facx_ranks, S_FACX, OskRecFacx, ranks)
LIST(OskRecCond, osk_rec_facx_conds, S_FACX, OskRecFacx, conds)
LIST(OskRecDiseEffect, osk_rec_dise_effects, S_DISE, OskRecDise, effects)
LIST(OskRecCond, osk_rec_dise_conds, S_DISE, OskRecDise, conds)
LIST(OskRecRelxEntry, osk_rec_relationships, S_RELX, OskRecRelx, entries)
#undef LIST

const u32 *osk_rec_flst(u32 form, u32 *n) {
    const OskRecFlst *r = (const OskRecFlst *)row(S_FLST, form);
    return (const u32 *)list(S_FLST, r ? &r->forms : NULL, 1, n);
}
const u32 *osk_rec_fsts(u32 form, int gait, u32 *n) {
    const OskRecFsts *r = (u32)gait < OSK_FSTS_COUNT ? (const OskRecFsts *)row(S_FSTS, form) : NULL;
    return (const u32 *)list(S_FSTS, r ? &r->set[gait] : NULL, 1, n);
}

static int same_text(const char *a, const char *b) {
    for (;; a++, b++) {
        const char x = *a >= 'A' && *a <= 'Z' ? (char)(*a + 32) : *a, y = *b >= 'A' && *b <= 'Z' ? (char)(*b + 32) : *b;
        if (x != y) return 0;
        if (!x) return 1;
    }
}
const OskRecBodyPart *osk_rec_bptd_part_of_node(u32 form, const char *node) {
    u32 n;
    const OskRecBodyPart *p = osk_rec_bptd_parts(form, &n);
    char name[64];
    for (u32 i = 0; i < n; i++)
        if (osk_rec_shared_str(p[i].node, name, sizeof name) && same_text(name, node)) return &p[i];
    return NULL;
}

const OskRecRelxEntry *osk_rec_relationship(u32 npc, u32 other) {
    u32 hi, lo = 0;
    const OskRecRelxEntry *e = osk_rec_relationships(npc, &hi);
    const u32 n = hi;
    while (lo < hi) {
        const u32 mid = lo + ((hi - lo) >> 1);
        if (e[mid].other < other) lo = mid + 1;
        else hi = mid;
    }
    return lo < n && e[lo].other == other ? &e[lo] : NULL;
}
int osk_rec_relationship_rank(u32 npc, u32 other) {
    const OskRecRelxEntry *e = osk_rec_relationship(npc, other);
    return e ? 4 - (int)e->rank : 0;
}

/* ------------------------------------------------------------------ default objects */
static const u32 kDobj[OSK_DOBJ_COUNT] = {
#define X(slot, id, name, a, b, c, d, type, form) [slot] = form,
    OSK_DOBJ_LIST(X)
#undef X
};
static const u32 kDobjTag[OSK_DOBJ_COUNT] = {
#define X(slot, id, name, a, b, c, d, type, form) [slot] = OSK_FOURCC(a, b, c, d),
    OSK_DOBJ_LIST(X)
#undef X
};
static const u8 kDobjType[OSK_DOBJ_COUNT] = {
#define X(slot, id, name, a, b, c, d, type, form) [slot] = type,
    OSK_DOBJ_LIST(X)
#undef X
};

static void dobj_load(void) {
    s_dobj_mounts = osk_pak_mount_count() + 1u;
    memcpy(s_dobj, kDobj, sizeof s_dobj);
    const OskRecLookup *t = shared(S_DOBJ);
    if (!t || t->hdr.key_kind != OSK_REC_KEY_DOBJ_SLOT) return;
    for (u32 i = 0; i < OSK_DOBJ_COUNT; i++) {
        const OskRecDobj *r = (const OskRecDobj *)osk_rec_lookup_row_ptr(t, i);
        if (r) s_dobj[i] = r->form;
    }
}
u32 osk_rec_dobj(u32 slot) {
    if (slot >= OSK_DOBJ_COUNT) return 0;
    if (s_dobj_mounts != osk_pak_mount_count() + 1u) dobj_load();
    return s_dobj[slot];
}
u32 osk_rec_dobj_by_tag(u32 tag) {
    for (u32 i = 0; i < OSK_DOBJ_COUNT; i++)
        if (kDobjTag[i] == tag) return osk_rec_dobj(i);
    return 0;
}
int osk_rec_dobj_form_type(u32 slot) { return slot < OSK_DOBJ_COUNT ? kDobjType[slot] : -1; }

/* ------------------------------------------------------------------ game settings */
static const OskRecGmst *gmst(const char *name) {
    const OskRecLookup *t = shared(S_GMST);
    const OskRecGmst *g = t ? (const OskRecGmst *)osk_rec_lookup_row_ptr(t, osk_rec_edid_hash(name)) : NULL;
    return g && (g->type == 'f' || g->type == 'i' || g->type == 'b') ? g : NULL;
}
f32 osk_rec_gmst_f32(const char *name, f32 def) {
    const OskRecGmst *g = gmst(name);
    return !g ? def : g->type == 'f' ? g->v.f : (f32)g->v.i;
}
s32 osk_rec_gmst_i32(const char *name, s32 def) {
    const OskRecGmst *g = gmst(name);
    return !g ? def : g->type == 'f' ? (s32)g->v.f : g->v.i;
}
f32 osk_rec_gmst_f32_fill(OskRecGmstCache *c, const char *name, f32 def) {
    const f32 v = osk_rec_gmst_f32(name, def);
    if (s_shared[S_GMST].t.ok) c->v.f = v, c->generation = osk_rec_gmst_generation; /* no paks yet: ask again */
    return v;
}
s32 osk_rec_gmst_i32_fill(OskRecGmstCache *c, const char *name, s32 def) {
    const s32 v = osk_rec_gmst_i32(name, def);
    if (s_shared[S_GMST].t.ok) c->v.i = v, c->generation = osk_rec_gmst_generation;
    return v;
}
