/* engine/ui internals: the movie-driven menus (ui_swf.c plays them, ui_swf_menus.c knows what each one wants). */
#ifndef OSK_UI_SWF_INT_H
#define OSK_UI_SWF_INT_H

#include "inventory/inventory.h"
#include "quest/quest.h"
#include "swf/swf.h"
#include "ui/ui.h"

typedef struct SwfResult {
    int done;          /* leave the screen... */
    OskUiScreen to;    /* ...for this one (NONE = back to the game) */
    OskUiEvent ev;     /* and/or tell the app something */
} SwfResult;

typedef struct SwfMenu {
    void (*open)(void);                                                       /* the movie has run its first frame */
    void (*request)(const char *name, SwfVal id, int argc, const SwfVal *argv); /* the movie asks or tells something */
    int (*buttons)(u32 pressed); /* optional: 1 = handled, the movie gets no keys this frame */
    void (*tick)(f32 dt);        /* optional */
    void (*close)(void);         /* optional */
    void (*draw)(void);          /* optional: what is behind the movie */
    void (*over)(void);          /* optional: what is before it */
} SwfMenu;

typedef struct SwfUi {
    SwfPlayer *p;
    const SwfMenu *menu;
    const OskUiContext *ctx;
    const OskInput *in;
    SwfResult *out; /* valid inside ui_swf_update */
    u32 item;       /* shown in 3D */
} SwfUi;
extern SwfUi ui_swf;

/* 1 = the screen is a movie and took the frame's input. */
int ui_swf_update(OskUiScreen s, const OskInput *in, u32 pressed, const OskUiContext *c, f32 dt, SwfResult *out);

/* A box's movie over everything else; NONE = put it away. 1 = it has the pad. */
int ui_swf_box(OskUiScreen wanted, const OskInput *in, u32 pressed, const OskUiContext *c, f32 dt);
int ui_box_update(const OskInput *in, u32 pressed, const OskUiContext *c, f32 dt); /* ui_box.c */
OskUiScreen ui_box_wanted(const OskUiContext *c); /* the box to show: OSK_UI_BOX, OSK_UI_LEVELUP, NONE */
int ui_levelup_wanted(const OskUiContext *c);     /* ui_swf_skills.c */

/* pictures of a menu's own */
const char *ui_swf_root(void);
void ui_swf_sound(const char *editor_id);
void ui_swf_sound_loop(const char *name, int on);
void ui_swf_item_sound(u32 form, int up);
int ui_swf_image(const SwfImage *im);
void ui_swf_image_free(int id);
void ui_swf_room(void); /* memory is short: lets go of what nobody looks at */
void ui_swf_quad(int img, const SwfQuad *q);
/* The GPU's image for a quad of a movie whose own are `img`[n]; 0 = plain colour. */
static inline int ui_swf_quad_image(const SwfQuad *q, const int *img, u32 n) {
    return q->img <= SWF_LETTERS ? SWF_LETTERS - q->img : q->img >= 0 && (u32)q->img < n ? img[q->img] : 0;
}
/* a movie of the menu's own, beside the one that is playing: it runs and draws it itself */
typedef struct SwfSide { u8 *pak; SwfPlayer *p; int img[12]; u32 nimg; } SwfSide;
int ui_swf_side_open(SwfSide *s, const char *name, SwfExt ext);
void ui_swf_side_close(SwfSide *s);

extern const SwfMenu swf_menu_inventory, swf_menu_tween, swf_menu_journal, swf_menu_title, swf_menu_container, swf_menu_magic, swf_menu_talk, swf_menu_box, swf_menu_help, swf_menu_wait, swf_menu_barter, swf_menu_gift, swf_menu_favs, swf_menu_skills, swf_menu_levelup, swf_menu_train, swf_menu_craft, swf_menu_lock, swf_menu_book, swf_menu_loading, swf_menu_map;

void swfm_call(const char *path, int argc, const SwfVal *argv);
SwfVal swfm_str(const char *s);
void swfm_setn(SwfVal o, const char *k, double n);
void swfm_sets(SwfVal o, const char *k, const char *s);
void swfm_setb(SwfVal o, const char *k, int b);
double swfm_getn(const char *path);
void swfm_go(OskUiScreen to);
void swfm_skill_name(int k, char *out, size_t cap); /* skill 0..17 as the data names it */
void swfm_date(char *out, size_t n, f32 hour, u32 day);

/* ui_swf_menus.c, for every menu with item lists */
void ui_swf_player_info(void);   /* the bottom bar */
void ui_swf_inv_back(void);      /* the inventory opens next, from a book read in it */
void ui_swf_hands(u32 pressed);  /* L / R = into the left or right hand */
SwfVal ui_swf_item_info(const OskInvStack *s); /* an item card */
SwfVal ui_swf_item_card(const OskItemInfo *it, s32 count, u16 flags);
int ui_swf_numbers(SwfVal array, double *out, int cap);

/* ui_swf_journal.c: save lists (the title screen has one too) */
u32 ui_swf_save_list(SwfVal list, int *slots);
void ui_swf_save_info(SwfVal entry, int slot);
void ui_swf_save_picture(int slot); /* its picture goes into the frame beside the list; none: the frame stays empty */
int ui_swf_save_shown(void);        /* the image of that, 0 = none */
void ui_swf_save_picture_away(void); /* the menu closes */
/* ui_swf_map.c */
const f32 *ui_map_quest_at(const OskQuestTarget *t, u32 *door); /* on the world map, NULL = it is not */
void ui_map_look_at(const f32 pos[3]); /* where the map opens next time */
/* ui_inventory.c */
void ui_inv_activate_stack(u32 idx);          /* equip / use / read */
void ui_inv_activate_stack_hand(u32 idx, int hand); /* hand 0 right, 1 left */
void ui_inv_drop_stack(u32 idx, s32 count);
OskInventory *ui_inv_container(const char **name); /* the open container */
int ui_inv_container_owned(void);             /* 1 = taking from open container is stealing */
u32 ui_inv_container_ref(void);               /* the container (a person pickpocketed or given to) that is open */
int ui_inv_trades(void);                      /* 1 = with a companion (osk_ui_open_trade) */
s32 ui_inv_kept(const OskInvStack *s, int worn); /* so many of the container's stack are not offered */
const OskUiBarter *ui_inv_barter(void);
s32 ui_inv_trade(int buy, u32 idx, s32 count, s32 price); /* pays too; price for all of it */
s32 ui_inv_move(int take, u32 idx, s32 count); /* take from / put into it; count 0 = the whole stack */
void ui_inv_take_all(void);

/* ---- the formulas of the skill menus, apart from their movies (game settings first, TESV.exe's values without them) ---- */
/* ui_swf_lock.c. tier 0 Novice .. 4 Master */
typedef struct UiLockTuning { f32 sweet, partial, breaks; } UiLockTuning; /* degrees, degrees, seconds a pick lasts */
int ui_lock_tier(u32 lock_level);
UiLockTuning ui_lock_tuning(int tier, f32 skill, f32 easier, u32 broken_picks);
/* ui_swf_train.c: gold for the next level of a skill that is at `level` */
s32 ui_train_cost(f32 level);
/* ui_craft_smith.c: XP of making count things worth value each; of improving one from health h0 to h1 (1 + tier / 10) */
f32 ui_smith_make_xp(s32 value, u32 count);
f32 ui_smith_improve_xp(s32 value, f32 h0, f32 h1);
/* ui_craft_magic.c */
f32 ui_alchemy_power(f32 skill, f32 perks, f32 fortify_pct);  /* what an ingredient's magnitude or duration is multiplied by */
f32 ui_enchant_strength(f32 skill, f32 fortify_pct, f32 perks);
f32 ui_enchant_strike_cost(f32 cost_sum, f32 skill);          /* charge one hit takes; cost_sum of all its effects */
f32 ui_enchant_max_charge(u32 soul);                          /* 1 petty .. 5 grand */
extern const char *const ui_soul_name[6];                     /* the same, 0 none */

#endif
