#ifndef OSK_COMBAT_FIELDS_H
#define OSK_COMBAT_FIELDS_H
#include <osk/records_ext.h>
#include <osk/records_subrec.h>
#include <string.h>

/* Existing SSE conversions put melee tuning in FSUB.CSME. Keep only those
 * values during the normal quest preload, never the backing table. Rows in
 * FSUB are ordered by form. Older styles can lack the special attack field. */
typedef struct { u32 form; f32 mult[OSK_CSTY_MELEE_COUNT]; } OskMeleeRow;
typedef struct { u32 count; OskMeleeRow row[256]; } OskMeleeIndex;

static inline int osk_style_read_melee(OskMeleeRow *out, u32 form, const OskRecFsubEntry *p, u32 n) {
    u32 mask = 0;
    for (u32 i = 0; i < n; ++i) {
        if (p[i].tag != OSK_FOURCC('C','S','M','E') || p[i].scope != OSK_FSUB_NO_SCOPE) continue;
        const unsigned k = p[i].field;
        if (k >= OSK_CSTY_MELEE_COUNT) continue;
        /* Reject NaN, infinity, negative or implausible factors even with fast math. */
        if ((mask & (1u << k)) || (p[i].value > 0x41800000u && p[i].value != 0x80000000u)) return 0;
        memcpy(&out->mult[k], &p[i].value, sizeof(f32));
        mask |= 1u << k;
    }
    if ((mask & 127u) != 127u) return 0;
    if (!(mask & 128u)) out->mult[OSK_CSTY_MELEE_SPECIAL_ATTACK] = 1.f;
    out->form = form;
    return 1;
}
static inline void osk_style_index(OskMeleeIndex *index, const void *data) {
    index->count = 0;
    const OskRecTableHeader *h = data;
    if (!h || h->row_size != sizeof(OskRecFsub) || h->rec_type != OSK_FOURCC('F','S','U','B')) return;
    const u32 *keys = (const u32 *)((const u8 *)data + h->keys_offset);
    const OskRecFsub *r = (const OskRecFsub *)((const u8 *)data + h->rows_offset);
    for (u32 i = 0; i < h->count && index->count < (sizeof index->row / sizeof index->row[0]); ++i) {
        if (r[i].entries.count < 7 || !osk_rec_list_sound(data, r[i].entries, 3)) continue;
        const OskRecFsubEntry *p = (const OskRecFsubEntry *)osk_rec_list(data, r[i].entries, 3);
        if (osk_style_read_melee(&index->row[index->count], keys[i], p, r[i].entries.count)) ++index->count;
    }
}
static inline const f32 *osk_style_lookup(const OskMeleeIndex *index, u32 form) {
    u32 lo = 0, hi = index->count;
    while (lo < hi) {
        const u32 i = lo + (hi - lo) / 2;
        if (index->row[i].form == form) return index->row[i].mult;
        if (index->row[i].form < form) lo = i + 1; else hi = i;
    }
    return NULL;
}
const f32 *osk_quest_combat_melee(u32 form);
#endif
