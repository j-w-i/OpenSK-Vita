/* The crafting stations' shared part (ui_swf_craft.c): one movie, a mode for what the station does. */
#ifndef OSK_UI_SWF_CRAFT_H
#define OSK_UI_SWF_CRAFT_H

#include "ui/ui_data.h"
#include "ui/ui_swf_int.h"

#define CRAFT_ROWS 300

typedef struct CraftRow {
    u32 form, count;
    u32 flag;      /* its category */
    u32 rec;       /* the mode's own */
    u32 stack;     /* improving: the item's place in the inventory */
    u8 ok;         /* can be used: drawn bright */
    u8 on;         /* picked */
    u8 what;       /* the mode's own */
    char name[OSK_NAME_LEN]; /* "" = the item's */
} CraftRow;

typedef struct CraftMode {
    const char *frame, *title; /* of the movie; "" title = the station's name alone */
    const char *select;        /* what CROSS does */
    int packed;                /* a row's flag is up to four category numbers, one in each byte */
    void (*open)(void);        /* optional */
    void (*categories)(void);
    void (*rows)(void);
    void (*show)(const CraftRow *r); /* the highlighted row, NULL = none: the panels around the list */
    void (*choose)(CraftRow *r);
    void (*craft)(void);       /* optional: the craft button */
    void (*clear)(void);       /* optional: nothing picked any more; at the enchanting table: a name for it */
} CraftMode;
extern const CraftMode craft_mode_make, craft_mode_improve, craft_mode_alchemy, craft_mode_enchant;

typedef struct Craft {
    u32 base;
    OskRecFurn f;
    u32 kw[64], nkw; /* what its recipes are filed under */
    char name[OSK_NAME_LEN];
    const CraftMode *mode;
    CraftRow *row;
    u32 n, rev;
    int sel;
    u32 item;      /* what is shown instead of the highlighted row's item, 0 = that */
} Craft;
extern Craft craft;

typedef struct CraftPart { const char *name; u32 need; s32 have; } CraftPart;

CraftRow *craft_add(u32 form, u32 count, u32 flag); /* NULL = full */
void craft_sort(void);                               /* by name */
void craft_refresh(void);                            /* the rows again */
void craft_redraw(void);                             /* the same rows, changed */
void craft_text(const char *path, const char *t);
void craft_list(const char *title, const CraftPart *p, u32 n, int counts); /* the line under the card */
void craft_card(SwfVal info);
void craft_can(int on);                              /* the craft button */
void craft_keys(const char *select, int clear);      /* what CROSS does, NULL = as the mode says; is there something to clear */
void craft_ask(const char *text, OskUiBoxFn yes);    /* Yes / No */
f32 craft_skill(void);
int craft_perk(u32 perk);
void craft_done(f32 xp, u32 form, s32 count);
int craft_enchant_request(const char *n, int argc, const SwfVal *argv); /* the power slider; 1 = it was that */
int craft_enchant_busy(void);                                            /* it is up */
int craft_enchant_typing(u32 pressed);                                   /* a name is being typed: these go to the keyboard */
void craft_enchant_type(f32 dt);
void craft_enchant_close(void);

#endif
