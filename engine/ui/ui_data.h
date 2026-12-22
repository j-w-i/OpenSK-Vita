/* What the menus read from the records (ui_data.c): names, effect sentences, spells, shouts. Game thread, menus only. */
#ifndef OSK_UI_DATA_H
#define OSK_UI_DATA_H

#include <osk/records.h>
#include <osk/records_magic.h>
#include <osk/records_ui.h>

#include "game/rec_lookup.h"
#include "game/skills.h"
#include "ui/ui.h"

typedef struct UiEffect { u32 mgef; f32 mag; u32 area, dur; } UiEffect;

#define UI_NUM_OPEN "<font face='$EverywhereBoldFont' size='20' color='#FFFFFF'>"
#define UI_NUM_CLOSE "</font>"

/* The tables by record type, opened when first asked for; NULL = not in the data. */
const OskRecLookup *ui_tab(const char type[5]);
void ui_data_reset(void);
int ui_row(const char type[5], u32 form, void *out, u32 size);
/* A number among the game settings the plugins changed, else `fallback` (so: what TESV.exe has). */
f32 ui_gmst_f(const char *name, f32 fallback);
/* The game's own words, in the data's language: a string among the game settings, else `fallback` (the English one).
 * `name` is a literal; what comes back stays valid until the tables are closed. */
const char *ui_text(const char *name, const char *fallback);
/* 1 = the item (of that record type) or one of its keywords is in a form list. */
int ui_item_in_list(u32 item, const char type[5], u32 flst);
u32 ui_item_keywords(u32 item, u32 *out, u32 cap);
void ui_strp(OskRecStr s, char *out, u32 cap); /* records.osk strings */
void ui_stru(OskRecStr s, char *out, u32 cap); /* ui_records.osk strings */

/* One sentence per effect as the item cards show them (html). Returns the number shown. */
u32 ui_effects_text(const UiEffect *e, u32 n, char *out, u32 cap);
u32 ui_spell_effects(u32 spel, UiEffect *out, u32 cap);
/* The enchantment on an item (ENCH, 0 = none) and what one does. */
u32 ui_item_ench(u32 item);
u32 ui_ench_effects(u32 ench, UiEffect *out, u32 cap);
void ui_spell_name(const OskUiSpell *s, char *out, u32 cap);
void ui_mgef_name(u32 mgef, char *out, u32 cap);

/* Authoritative Skyrim perk requirement check (used by both the Skills UI and osk_app_take_perk):
 * evaluates PERK CTDA conditions (GetBaseActorValue, GetActorValue, HasPerk, GetLevel; AND/OR chaining)
 * AND enforces multi-rank NNAM chain order via PTRE.
 * Returns: 1 = all requirements met, 0 = locked / invalid, -1 = PERK table not mounted.
 * Optional outputs: *need_skill = highest required skill level, *need_perk = first unmet prerequisite PERK FormID. */
int ui_perk_check(u32 perk, const OskPlayerSkills *skills, int (*has_perk)(u32), f32 *need_skill, u32 *need_perk);

#endif
