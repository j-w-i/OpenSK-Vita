/* What was in the hands before something took both of them (TESV.exe: two places of the player, 0x640; 0x6efc20, 0x6ef0a0 what
 * is put on, 0x6efeb0, 0x6ee3a0 what is put away). Only the player has this. The rule:
 *  - something for both hands (bow, greatsword, a master spell, a brawl's bare fists) is taken: what each hand had is kept, unless
 *    that was for both hands too, then what is kept already stays;
 *  - something for one hand is taken: the other hand gets back what is kept for it, and nothing is kept any more;
 *  - what is for both hands is put away, sold or over: both hands get back what they had.
 * An item comes back only when he still has it, and not out of the other hand. */
#include "inventory/inventory.h"

#include <string.h>

static u32 s_kept[2]; /* left, right */
static int s_hush;
static OskInvSpellHands s_spell;

void osk_inv_set_spell_hands(const OskInvSpellHands *f) { s_spell = f ? *f : (OskInvSpellHands){0}; }
void osk_inv_hands_hush(int on) { s_hush = on; }
void osk_inv_hands_forget(void) { s_kept[0] = s_kept[1] = 0; }
void osk_inv_hands_kept(u32 kept[2]) { memcpy(kept, s_kept, sizeof s_kept); }
void osk_inv_hands_keep(const u32 kept[2]) { memcpy(s_kept, kept, sizeof s_kept); }

u32 osk_inv_hands_take(int hands) {
    if (s_hush || !hands) return 0;
    if (hands != 3) {
        const u32 other = s_kept[hands == 1];
        osk_inv_hands_forget();
        return other;
    }
    OskInvEquipStats es;
    osk_inv_equip_stats(&es);
    if (osk_inv_two_handed(es.weapon) || (es.scroll && es.scroll == es.offhand_scroll && osk_inv_hands_of(es.scroll) == 3)) return 0;
    u32 now[2] = {es.offhand_weapon ? es.offhand_weapon : es.shield ? es.shield : es.torch ? es.torch : es.offhand_scroll, es.weapon ? es.weapon : es.scroll};
    for (int h = 0; h < 2; h++) { /* (a spell there is only looked at where no item is: the magic notices a frame late) */
        int both = 0;
        if (now[h] || !s_spell.held) continue;
        now[h] = s_spell.held(h, &both);
        if (both) return 0;
    }
    memcpy(s_kept, now, sizeof s_kept);
    return 0;
}

void osk_inv_hands_give(u32 form, int left) {
    if (!form || s_hush) return;
    if (osk_items_kind(form) == OSK_ITEM_NONE) {
        if (s_spell.hold) s_spell.hold(form, left);
        return;
    }
    const s32 n = osk_inv_count(osk_inv_player(), form);
    if (n > 1 || (n == 1 && !osk_inv_is_equipped(form))) osk_inv_equip_hand(form, left, 1);
}

void osk_inv_hands_back(void) {
    if (s_hush) return;
    const u32 left = s_kept[0], right = s_kept[1];
    osk_inv_hands_forget();
    osk_inv_hands_give(right, 0);
    osk_inv_hands_give(left, 1);
}
