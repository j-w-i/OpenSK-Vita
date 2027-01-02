/* engine/inventory internals shared by its .c files. Agent I1. */
#ifndef OSK_INV_INTERNAL_H
#define OSK_INV_INTERNAL_H

#include <osk/actors.h>
#include <osk/hash.h>
#include <osk/records.h>
#include <osk/records_magic.h>
#include <osk/types.h>

#include "game/rec_lookup.h"
#include "inventory/inventory.h"

enum { INV_TAB_CONT = 1, INV_TAB_LVLI, INV_TAB_OTFT, INV_TAB_NPC, INV_TAB_ENCH, INV_TAB_MGEF, INV_TAB_SLGM, INV_TAB_GLOB, INV_TAB_WEAP, INV_TAB_ARMO, INV_TAB_ARMA };

const OskRecLookup *inv_tab(int which);
int inv_is_lvli(u32 form);
int inv_read_ench(u32 ench_form, OskRecEnch *out, OskItemEffect *fx, u32 max_fx, u32 *fx_count);
int inv_read_mgef(u32 mgef_form, OskRecMgef *out);
int inv_read_slgm(u32 form, OskRecSlgm *out);
int inv_read_glob(u32 form, f32 *out);
void inv_items_forget(void);           /* what osk_items_get remembers */
u32 inv_weapon_eamt(u32 weapon_base);  /* WEAP EAMT, 0 none or unknown */
static inline u64 inv_path_key(const char *p) { return osk_path_key(p); }

/* xorshift32 */
static inline u32 inv_rand(u32 *s) {
    u32 x = *s ? *s : 0x9E3779B9u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *s = x;
    return x;
}

/* save blob helpers */
#define INV_PUT(p, v) do { memcpy((p), &(v), sizeof(v)); (p) += sizeof(v); } while (0)
#define INV_GET(p, v) do { memcpy(&(v), (p), sizeof(v)); (p) += sizeof(v); } while (0)

/* extra data (extra_data.c): the id of a stack's entry is in its spare bits, 0 = none */
static inline u32 inv_xid(const OskInvStack *s) { return s->pad | ((u32)s->flags >> 12) << 8; }
static inline void inv_set_xid(OskInvStack *s, u32 id) {
    s->pad = (u8)id;
    s->flags = (u16)((s->flags & ~(u32)OSK_INVF_EXTRA_MASK) | (id >> 8) << 12);
}
u32 inv_xd_new(const OskItemExtra *x); /* 0 = nothing in it, or the pool is full */
void inv_xd_free(u32 id);
u32 inv_xd_get(u32 id, OskItemExtra *out);
u32 inv_xd_set(u32 id, const OskItemExtra *x);
u32 inv_xd_clone(u32 id);
int inv_xd_equal(u32 a, u32 b);
u32 inv_xd_bytes(void);
#define INV_XD_SAVED (4u + (u32)sizeof(OskItemExtra))
u32 inv_xd_save(const OskInvStack *s, u32 n, u8 *p); /* returns how many; p NULL = count */
void inv_stacks_put(u8 *p, const OskInvStack *s, u32 n);
void inv_xd_load(OskInvStack *s, u32 n, const u8 *p, u32 k);
/* Adds items that own extra data entry `id` (it goes to the stack, or is freed when the items join an equal stack).
 * Returns 0 when there is no room; the entry is still the caller's then. */
s32 inv_add_id(OskInventory *inv, u32 form, s32 count, u16 flags, u32 id);

/* merchants (economy.c) */
u32 inv_merchant_begin(u32 chest, u32 seed);          /* the contents of this container are being rolled: its seed */
u32 inv_unlist(OskInventory *inv);
u32 inv_drop_hidden(OskInventory *inv);
void inv_fallen_sync(u32 from, const OskInventory *inv); /* world_items.c: a fallen weapon its body has no more */
u32 inv_drops_unlist(void); /* world_items.c: the same for what lies dropped */
int inv_merchant_unlocks(u32 global, const u32 *entries, u32 n); /* LVLI entries (3 u32) a deal has made certain */
void inv_merchant_end(OskInventory *inv);
void inv_merchant_reset(void);
u32 inv_merchant_save(u8 *p);                         /* bytes; p NULL = count */
u32 inv_merchant_load(const u8 *p, u32 size);         /* bytes read, 0 = malformed */
int inv_perk(u32 perk);

void inv_made_info(const OskMadeItem *m, OskItemInfo *o); /* o: the base's */
/* Every item the lists give somebody (loot.c), into form[]; from *outfit_at on they are its outfit's. Returns how many. */
u32 inv_roll_person(u32 inventory, u32 ref, u32 level, u32 *form, u32 cap, u32 *outfit_at);
u64 inv_arma_key(const OskRecArma *a, int female, f32 weight); /* item_db.c: the model as one of that build wears it */
void inv_loot_reset(void);
int inv_loot_grow(OskInventory *inv); /* 1 = a full container got more stacks (its s moved) */
u32 inv_loot_bytes(void);
void inv_player_mark_dirty(void);

#endif
