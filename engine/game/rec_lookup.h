/* OSKR table rows (Agent G1): header + sorted key column resident, rows / list entries / strings copied out on request.
 * Used by the combat glue (NPC_, RACE, WEAP, ARMO, GMST, ATTA, STRP) and the item db (I1).
 * T-P3 resident tables: on-demand reads were synchronous pak reads on the game thread (~3.3 ms per random request on
 * the HARDWARE memory card; HARDWARE run 2 hitches lined up with them), so osk_rec_lookup_open now keeps
 *   - the whole payload in RAM when it is <= OSK_REC_RESIDENT_FULL_KB (512 KB: every item/combat table but NPC_/STRP),
 *   - the row block only for keyed tables whose rows are <= OSK_REC_RESIDENT_ROWS_KB (1280 KB: NPC_ rows, 1.1 MB),
 * shared between lookups of the same pak entry (refcounted; open/close on the game thread only). Lists and strings
 * outside the resident range (NPC_ lists, STRP names) are still read from the pak. Total for the slice: ~2.4 MB,
 * read once at init (one sequential read per table). */
#ifndef OSK_GAME_REC_LOOKUP_H
#define OSK_GAME_REC_LOOKUP_H

#include <osk/records.h>
#include <osk/records_dobj.h>
#include <osk/records_ext.h>
#include <osk/records_parity.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct OskRecLookup {
    OskRecTableHeader hdr;
    u32 *keys;          /* malloc'd key column */
    const void *pak;    /* OskPak */
    const void *entry;  /* OskPakEntry */
    int ok;
    const u8 *res;      /* T-P3: resident bytes [res_off, res_off + res_size) of the payload (NULL = none) */
    u32 res_off, res_size;
    int keys_shared;    /* keys point into the resident payload (not malloc'd) */
} OskRecLookup;

#define OSK_REC_RESIDENT_FULL_KB 1536u
#define OSK_REC_RESIDENT_ROWS_KB 1536u
/* Bytes held by resident tables (all lookups, shared copies counted once). */
u32 osk_rec_lookup_resident_bytes(void);

/* fourcc of a table in the mounted paks (last mounted wins via osk_assets_find). Returns 1 when found. */
int osk_rec_lookup_open(OskRecLookup *t, u32 fourcc);
void osk_rec_lookup_close(OskRecLookup *t);
/* Copies the row for `key` into out (row_size bytes, at most cap). Returns 1 when found. */
/* `out` is zeroed first: without a row, and past the end of an older pak's shorter one, it holds zeros. */
int osk_rec_lookup_row(const OskRecLookup *t, u32 key, void *out, u32 cap);
/* Row by index (0..count-1). */
int osk_rec_lookup_row_at(const OskRecLookup *t, u32 index, void *out, u32 cap);
/* Copies list entries (entry_u32s words each) of `l` into out (at most cap_entries). Returns entries copied. */
u32 osk_rec_lookup_list(const OskRecLookup *t, OskRecList l, u32 entry_u32s, u32 *out, u32 cap_entries);
/* T-P4: payload byte range [*off, *off + *bytes) of list l (at most cap_entries). Returns 1 when it is resident
 * (osk_rec_lookup_list copies it without a pak read), 0 when osk_rec_lookup_list would read the pak (game-thread
 * callers stream the range instead: t->pak / t->entry, osk_stream_request_entry), -1 for an empty / bad list. */
int osk_rec_lookup_list_range(const OskRecLookup *t, OskRecList l, u32 entry_u32s, u32 cap_entries, u32 *off, u32 *bytes);
/* NUL-terminated string at `off` of a string pool table ('STRP'): copies up to cap-1 bytes. */
int osk_rec_lookup_str(const OskRecLookup *pool, u32 off, char *out, u32 cap);

/* In place, no copy: the row of `key` / the entries of list l inside the resident payload, or NULL when there is no
 * such row or the table is not resident (use the copying calls then). Valid while the lookup is open. */
const void *osk_rec_lookup_row_ptr(const OskRecLookup *t, u32 key);
const void *osk_rec_lookup_list_ptr(const OskRecLookup *t, OskRecList l, u32 entry_u32s, u32 *out_count);

/* ------------------------------------------------------------------ shared tables (records contract v1.7)
 * Opened on first use and kept (game thread only); nothing is read for a table nobody asks for. A records.osk without
 * a table answers NULL / 0 and is asked again only after another pak was mounted. Pointers stay valid until
 * osk_rec_shared_reset or until a later mounted pak replaces the table.
 *   osk_rec_shared_preload  opens every table now (a loading screen: the first use is a synchronous pak read)
 *   osk_rec_shared_reset    closes them (call it before paks are unmounted); GMST caches and default objects refresh */
void osk_rec_shared_preload(void);
void osk_rec_shared_reset(void);
/* The shared lookup of one of the tables below or 'GMST' / 'PRKE' / 'STRP' / 'FLST' / 'VEND' /
 * 'COBJ' / 'ECZN'; NULL = the paks have none. */
const OskRecLookup *osk_rec_shared(u32 fourcc);
/* Copies a 'STRP' string ("" when there is none). Returns 1 for a non-empty string. */
int osk_rec_shared_str(OskRecStr s, char *out, u32 cap);

const OskRecRela *osk_rec_rela(u32 form);
const OskRecAstp *osk_rec_astp(u32 form);
const OskRecLcrt *osk_rec_lcrt(u32 form);
const OskRecAact *osk_rec_aact(u32 form);
const OskRecBptd *osk_rec_bptd(u32 form);
const OskRecBodyPart *osk_rec_bptd_parts(u32 form, u32 *out_count);
/* The part whose bone is `node` (case-insensitive), NULL = none. */
const OskRecBodyPart *osk_rec_bptd_part_of_node(u32 form, const char *node);
const OskRecDual *osk_rec_dual(u32 form);
const OskRecEfsh *osk_rec_efsh(u32 form);
const OskRecRfct *osk_rec_rfct(u32 form);
const OskRecPlcm *osk_rec_plcm(u32 form);                           /* the model of a base that scripts place */
int osk_rec_plcm_ready(void);                                       /* 0 = the data has no such table */
const OskRecAnio *osk_rec_anio(u32 form);
const OskRecCams *osk_rec_cams(u32 form);
const OskRecCpth *osk_rec_cpth(u32 form);
const u32 *osk_rec_cpth_shots(u32 form, u32 *out_count);           /* CAMS forms */
const OskRecCond *osk_rec_cpth_conds(u32 form, u32 *out_count);
const OskRecFstp *osk_rec_fstp(u32 form);
const u32 *osk_rec_fsts(u32 form, int gait, u32 *out_count);       /* FSTP forms, gait = OSK_FSTS_* */
const u32 *osk_rec_flst(u32 form, u32 *out_count);                 /* entries of a form list */
const OskRecEyes *osk_rec_eyes(u32 form);
const OskRecFacx *osk_rec_facx(u32 form);
const OskRecFacxRank *osk_rec_facx_ranks(u32 form, u32 *out_count);
const OskRecCond *osk_rec_facx_conds(u32 form, u32 *out_count);
const OskRecDise *osk_rec_dise(u32 form);
const OskRecDiseEffect *osk_rec_dise_effects(u32 form, u32 *out_count);
const OskRecCond *osk_rec_dise_conds(u32 form, u32 *out_count);    /* of all effects, see cond_first / cond_count */

/* Relationships of an NPC_ (sorted by `other`), and the one between two NPCs (NULL = strangers). */
const OskRecRelxEntry *osk_rec_relationships(u32 npc, u32 *out_count);
const OskRecRelxEntry *osk_rec_relationship(u32 npc, u32 other);
/* GetRelationshipRank as authored: 4 lover .. 0 acquaintance (also strangers) .. -4 archnemesis. */
int osk_rec_relationship_rank(u32 npc, u32 other);

/* Default object of a slot (OSK_DOBJ_*, records_dobj.h): one array read. Vanilla's form when the paks have no 'DOBJ'
 * table; 0 = the slot is empty or does not exist. */
u32 osk_rec_dobj(u32 slot);
u32 osk_rec_dobj_by_tag(u32 tag);   /* OSK_FOURCC('G','O','L','D') -> 0xF; walks the slots */
int osk_rec_dobj_form_type(u32 slot); /* the form type the slot takes, -1 = no such slot */

/* Game settings by name ('GMST'); def when the paks do not have the setting or it is a string. Integers convert. */
f32 osk_rec_gmst_f32(const char *name, f32 def);
s32 osk_rec_gmst_i32(const char *name, s32 def);
/* The same with the value kept at the call site, for loops:
 *     static OskRecGmstCache c;
 *     x *= osk_rec_gmst_f32_cached(&c, "fDiffMultHPToPCN", 1.f);
 * costs a compare and a load after the first call. A cache belongs to one name and one type. */
typedef struct OskRecGmstCache {
    u32 generation; /* 0 = not looked up */
    union { f32 f; s32 i; } v;
} OskRecGmstCache;
extern u32 osk_rec_gmst_generation; /* never 0 */
f32 osk_rec_gmst_f32_fill(OskRecGmstCache *c, const char *name, f32 def);
s32 osk_rec_gmst_i32_fill(OskRecGmstCache *c, const char *name, s32 def);
static inline f32 osk_rec_gmst_f32_cached(OskRecGmstCache *c, const char *name, f32 def) {
    return c->generation == osk_rec_gmst_generation ? c->v.f : osk_rec_gmst_f32_fill(c, name, def);
}
static inline s32 osk_rec_gmst_i32_cached(OskRecGmstCache *c, const char *name, s32 def) {
    return c->generation == osk_rec_gmst_generation ? c->v.i : osk_rec_gmst_i32_fill(c, name, def);
}

#ifdef __cplusplus
}
#endif

#endif
