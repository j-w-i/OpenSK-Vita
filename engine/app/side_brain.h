/* What the test player does next on a side quest (OSK_BOT=mq:C00,...). The app walks, talks, fights and takes; what
 * the quest wants comes from the scripts themselves (bench/script/setters.c) and is only there on the computer
 * (host/side_player.c): osk_side_brain stays NULL on the Vita. */
#ifndef OSK_APP_SIDE_BRAIN_H
#define OSK_APP_SIDE_BRAIN_H
#include "dialogue/dialogue.h"
#include "quest/quest.h"

/* TRIGGER..LEAVE: bench/script/replay.c's act_how */
enum { OSK_SIDE_NOTHING = 0, OSK_SIDE_TRIGGER = 1, OSK_SIDE_USE = 2, OSK_SIDE_TAKE = 3, OSK_SIDE_VISIT = 4, OSK_SIDE_KILL = 5, OSK_SIDE_LOOT = 6,
       OSK_SIDE_GIVE = 7, OSK_SIDE_BREAK = 8, OSK_SIDE_LEAVE = 9, OSK_SIDE_TALK = 10, OSK_SIDE_WAIT = 11, OSK_SIDE_DID = 12,
       OSK_SIDE_CAST = 13 /* item: a spell or a staff; ref 0: on himself */, OSK_SIDE_WEAR = 14 /* item: a base he has */,
       OSK_SIDE_CRAFT = 15 /* ref: the workbench; item: what is to be made or improved there, 0: any potion */,
       OSK_SIDE_ROB = 16 /* ref: a person, item: a base in their pocket */,
       OSK_SIDE_ORDER = 17 /* ref: what the follower he has just spoken to is to use, take or fight */,
       OSK_SIDE_ARREST = 18 /* ref: a guard; caught with a hand in their pocket he goes to jail */,
       OSK_SIDE_SHOUT = 19 /* item: a shout, where he stands; ref: towards that */,
       OSK_SIDE_BUY = 20 /* ref: a merchant; item: a keyword: the first of their goods that has it */,
       OSK_SIDE_DROP = 21 /* item: a base he has: laid down and picked up again */,
       OSK_SIDE_PRACTISE = 22 /* his skills, until his next level */,
       OSK_SIDE_SLABS = 23 /* ref: the first slab of a path of light, each lit after the one before; item: what lies behind the last */,
       OSK_SIDE_SHOOT = 24 /* ref: a thing an arrow is to hit */,
       OSK_SIDE_DRAG = 25 /* ref: a body, held by the hand and let go on item: another thing */ }; /* (TAKE with an item: crouched, it is somebody's) */
typedef struct OskSideGoal {
    u32 how, ref, item; /* item: what to loot (LOOT, a base) or to give (GIVE, a reference) */
    f32 hours;          /* WAIT; sleeping: in a bed */
    int sleeping;
    f32 secs;           /* WAIT: he stands about that long instead */
    f32 from;           /* CAST: from as far away as this (what it is meant for lies behind something it hits) */
    int pass;  /* one of many: passed over when no way is found to it */
    f32 pos[3];
    u32 world, cell;
    u8 place; /* USE: it stands at pos, not where its record says (Serana's braziers are parts that slide about) */
    u8 more; /* a spell of several in a row (the nightmares of Pelagius are on a clock): the next step at once */
    u8 tries; /* SHOUT: this often, at somebody who moves */
    u8 straight; /* no way round by a door: straight there, over what bends or folds out before him (Apocrypha's bridges) */
} OskSideGoal;
typedef struct OskSideBrain {
    /* the quest played for the line: the first that is not over, or the one it waits on */
    u32 (*quest)(OskQuestSys *qs, const u32 *line, u32 n);
    int (*over)(OskQuestSys *qs, u32 quest);
    u32 (*targets)(OskQuestSys *qs, u32 quest, OskQuestTarget *out, u32 cap); /* its own open objectives' */
    int (*avoid)(u32 door);                                                   /* he cannot get to this door: 1 = the way is looked for again */
    void (*around)(OskQuestSys *qs, OskQuestTarget *t);                       /* the way leads through a door only a key opens: another */
    int (*busy)(OskQuestSys *qs, u32 quest);                                  /* a scene of it plays, one of its people is on the way */
    void (*next)(OskQuestSys *qs, u32 quest, const f32 pos[3], u32 world, u32 cell, OskSideGoal *out);
    int (*choice)(OskQuestSys *qs, u32 quest, const OskDialogueView *v);      /* the topic to pick, -1 none */
    void (*said)(OskQuestSys *qs, const OskDialogueView *v, u32 pick);        /* it was picked */
    void (*result)(OskQuestSys *qs, const OskSideGoal *g, int ok);            /* how it went; TALK: 1 he had something to say */
    u32 (*progress)(OskQuestSys *qs, u32 quest);                              /* changes with every stage done and objective shown */
    int (*give_up)(OskQuestSys *qs);                                          /* no way on in this one: 1 = there is another in the line */
    int (*craft)(u32 furniture, u32 item);                                    /* through the menu of the bench he used */
    int (*known)(OskQuestSys *qs, u32 quest, u32 ref);                        /* a step of a puzzle he knows the answer of: in its turn only; ref 0: has he any left? */
    void (*barred)(u32 door);                                                 /* he stood before it: no key of his opens it */
    int (*wayside)(OskQuestSys *qs, u32 cell, OskSideGoal *out);              /* something here he takes along, whatever he is about */
    int (*spares)(u32 ref);                                                   /* he does not lift a hand against them */
    int (*first)(OskQuestSys *qs, u32 cell, OskSideGoal *out);                /* what he does on coming into this cell, before what he came for */
    int (*overseas)(OskQuestSys *qs, u32 quest);                              /* only a ship goes where its markers are */
    u32 (*slab)(OskQuestSys *qs, u32 ref);                                    /* SLABS: the slab after this one, 0: that was the last */
} OskSideBrain;
extern const OskSideBrain *osk_side_brain;
#endif
