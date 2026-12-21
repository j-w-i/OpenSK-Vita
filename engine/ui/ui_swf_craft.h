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
    char name[56]; /* "" = the item's */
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
    void (*clear)(void);       /* optional: what TRIANGLE does */
    const char *clear_text;
} CraftMode;
extern const CraftMode craft_mode_make, craft_mode_improve, craft_mode_alchemy, craft_mode_enchant, craft_mode_staff;

typedef struct Craft {
    u32 base;
    OskRecFurn f;
    char name[48];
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
/* the enchanter: its slider's calls (1 = was one), whether that is up, the name being written */
int craft_enchant_request(const char *n, int argc, const SwfVal *argv);
int craft_enchant_busy(void);
void craft_enchant_name(void);
int craft_enchant_buttons(u32 pressed);
void craft_enchant_tick(f32 dt);

#endif
