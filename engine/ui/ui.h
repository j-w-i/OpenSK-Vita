/* Menus (engine/ui): title screen, pause menu, save/load slot lists, journal, map, settings. Owner: U1.
 *
 * Portable C11; optional OSKU art via menu_art.h, with a text callback fallback (Vita: osk_gfx_debug_text, 12x16 px glyphs on an 18 px
 * line pitch, 960x544 screen; host tests: a recorder). Panels use the debug text's translucent backing box: a
 * line of N spaces draws one 50 % black quad N*12+4 px wide and no glyphs, so a panel costs one quad per row.
 * The debug font has no ',' or '\'' glyphs: strings are sanitised (',' -> '.', '\'' -> '`'). Button glyphs: '~'
 * cross, '}' circle, '@' '&' '$' ';' d-pad up/down/left/right.
 *
 * The UI never performs game actions itself: osk_ui_update returns an OskUiEvent and the caller (main glue) runs
 * it (save/load through engine/save + osk_app_*). Journal and map data come from records.osk tables streamed
 * asynchronously by ui_records.c (STRP/LCTN/REFL reduced to map markers, then freed); the journal reads the quest
 * module's QUST/STRP tables and objective text API (Q3).
 * Game thread only. */
#ifndef OSK_UI_H
#define OSK_UI_H

#include <osk/map.h>
#include <osk/types.h>

#include "platform/input.h"
#include "save/save.h"

#ifdef __cplusplus
extern "C" {
#endif

struct OskQuestSys;

typedef enum OskUiScreen {
    OSK_UI_NONE = 0,   /* in game */
    OSK_UI_TITLE,
    OSK_UI_PAUSE,
    OSK_UI_SAVE,
    OSK_UI_LOAD,
    OSK_UI_JOURNAL,
    OSK_UI_MAP,
    OSK_UI_SETTINGS,
    OSK_UI_CONFIRM_QUIT,
    OSK_UI_INVENTORY,  /* I1: player inventory (SELECT hold in game, or the pause menu) */
    OSK_UI_CONTAINER,  /* I1: container / corpse transfer (osk_ui_open_container) */
    OSK_UI_TWEEN,      /* SELECT tap: four-way Skills / Magic / Items / Map */
    OSK_UI_SKILLS,     /* T-SKILLS: skill levels + progress meters, character level + level progress */
    OSK_UI_TALK,       /* conversation: over the running game, osk_ui_swf_overlay */
    OSK_UI_MAGIC,      /* spells, shouts, powers, active effects (Skyrim's movie; without it OSK_UI_ACT_MAGIC) */
    OSK_UI_BARTER,     /* buying and selling (osk_ui_open_barter) */
    OSK_UI_FAVORITES,
    OSK_UI_WAIT,       /* sleep or wait some hours (osk_ui_open_wait) */
    OSK_UI_LOADING,    /* a loading screen (ui_loading.h); never osk_ui_screen() */
    OSK_UI_BOX,        /* message box: over the game or a menu (osk_ui_box); never osk_ui_screen() */
    OSK_UI_LEVELUP,    /* the skills menu's question when a level waits; never osk_ui_screen() */
    OSK_UI_CRAFT,      /* osk_ui_open_craft */
    OSK_UI_TRAIN,      /* osk_ui_open_train */
    OSK_UI_LOCK,       /* osk_ui_open_lock */
    OSK_UI_BOOK,       /* osk_ui_open_book */
    OSK_UI_GIFT,       /* osk_ui_open_gift: GiftMenu for followers/spouses/children */
    OSK_UI_CREDITS,    /* osk_ui_open_credits: scrollable CreditsMenu */
    OSK_UI_TUTORIAL,   /* osk_ui_open_tutorial: TutorialMenu / Journal Help viewer */
    OSK_UI_SCREEN_COUNT
} OskUiScreen;

typedef enum OskUiAction {
    OSK_UI_ACT_NONE = 0,
    OSK_UI_ACT_RESUME,          /* menu closed: unpause */
    OSK_UI_ACT_NEW_GAME,
    OSK_UI_ACT_CONTINUE,        /* load the latest save (slot = osk_save_io_latest()) */
    OSK_UI_ACT_SAVE,            /* slot */
    OSK_UI_ACT_LOAD,            /* slot */
    OSK_UI_ACT_QUIT_TITLE,
    OSK_UI_ACT_OPTIONS_CHANGED, /* osk_ui_settings() changed: apply */
    OSK_UI_ACT_RACE_MENU,       /* T-CHARGEN: Settings > Character: open the race menu (the app closes this UI) */
    OSK_UI_ACT_MAGIC,          /* tween -> existing app magic menu */
    OSK_UI_ACT_FAST_TRAVEL,    /* slot = index into osk_ui_map_markers */
    OSK_UI_ACT_WAIT_BEGIN,     /* waiting or sleeping starts, no hour has gone by yet; slot = OSK_UI_HOUR_ASLEEP or 0 */
    OSK_UI_ACT_WAIT_HOUR,      /* an hour goes by; slot = OSK_UI_HOUR_* */
    OSK_UI_ACT_EXIT            /* leave the application */
} OskUiAction;

typedef struct OskUiEvent {
    OskUiAction action;
    int slot;
} OskUiEvent;

/* Remappable gameplay control actions (persisted in OskUiSettings.keybinds). */
typedef enum OskControlAction {
    OSK_ACT_LEFT_HAND = 0,
    OSK_ACT_RIGHT_HAND,
    OSK_ACT_ACTIVATE,
    OSK_ACT_READY,
    OSK_ACT_TWEEN,
    OSK_ACT_POV,
    OSK_ACT_JUMP,
    OSK_ACT_SPRINT,
    OSK_ACT_SHOUT,
    OSK_ACT_SNEAK,
    OSK_ACT_JOURNAL,
    OSK_ACT_COUNT
} OskControlAction;

typedef struct OskUiSettings {
    f32 timescale;     /* game seconds per real second */
    int hud;           /* debug HUD visible */
    int invert_y;
    f32 music_volume;  /* 0..1 */
    /* the original's settings menu */
    f32 look;          /* look sensitivity 0..1, 0.5 = normal */
    int difficulty;    /* 0 novice .. 5 legendary, 2 = adept */
    int floating_markers, crosshair, subtitles_dialogue, subtitles_general;
    f32 hud_opacity, master_volume, effects_volume, voice_volume; /* 0..1 */
    f32 hud_scale, subtitle_scale; /* issue #4: 1 = the original's size .. OSK_HUD_SCALE_MAX / OSK_HUD_SUBTITLE_SCALE_MAX */
    /* Autosave toggles and fade sliders (0..1) */
    int autosave_rest, autosave_wait, autosave_travel, autosave_character;
    f32 fade_actor, fade_item, fade_object;
    /* Appended backwards-compatibly (older settings.oss keeps defaults): */
    u32 keybinds[OSK_ACT_COUNT]; /* Vita OSK_BTN_* bit per OskControlAction */
    s32 quantity_threshold;      /* Skyrim.esm iInventoryAskQuantityAt (default 5) */
    f32 dialogue_font_scale;     /* osk_ui_set_dialogue_font_scale */
    s32 autosave_minutes;        /* "Save on Pause": minutes since the last save (default 15); off = autosave_character 0 */
} OskUiSettings;

enum { OSK_UI_SPELL = 0, OSK_UI_POWER, OSK_UI_SHOUT, OSK_UI_ACTIVE };
typedef struct OskUiSpell {
    u32 form;          /* SPEL or SHOU; an active effect: the SPEL it comes from */
    u8 kind;           /* OSK_UI_SPELL.. */
    u8 equip;          /* 0 no, 1 equipped (shout, power), 2 left hand, 3 right hand, 4 both */
    u8 words;          /* a shout's words the player can use */
    f32 cost;          /* at the player's skill */
    f32 left;          /* active effect: seconds left, 0 = lasting */
} OskUiSpell;
typedef struct OskUiMagic { /* the app's magic (app_magic.c) */
    u32 (*list)(OskUiSpell *out, u32 cap);
    void (*select)(u32 form, int left); /* into that hand or the voice slot; again = out of it */
    int (*unlock_shout)(u32 shout_form); /* spend 1 Dragon Soul to unlock next learned word; 1 on success */
} OskUiMagic;

/* Dialogue speech check tags (Persuade / Intimidate / Bribe). */
enum { OSK_SPEECH_NONE = 0, OSK_SPEECH_PERSUADE = 1, OSK_SPEECH_INTIMIDATE = 2, OSK_SPEECH_BRIBE = 3 };

typedef struct OskUiTalk { /* a conversation (engine/dialogue) */
    int active, speaking;        /* speaking: `line` is being said; else the choices are up */
    const char *speaker, *line;
    u32 turn;                    /* changes with every line and every list */
    u32 n;
    const char *const *choices;
    const u8 *fresh;             /* 1 = not chosen before */
    void (*choose)(u32 index);
    void (*skip)(void);
    void (*leave)(void);
    /* Optional trailing fields (zero-init safe): per-choice speech check tag & bribe gold cost. */
    const u8 *speech_tag;        /* OSK_SPEECH_* per choice (NULL = auto-detect from text) */
    const s32 *bribe_cost;       /* gold amount when OSK_SPEECH_BRIBE (NULL = omit amount) */
} OskUiTalk;

/* Format dialogue choice with (Persuade) / (Intimidate) / (Bribe: X Gold) suffix if not already present. */
void osk_ui_talk_format_choice(const char *text, u8 tag, s32 bribe_cost, char *out, u32 cap);
/* Skyrim.esm GLOB speech check (tier: 0 VeryEasy=10, 1 Easy=25, 2 Average=50, 3 Hard=75, 4 VeryHard=100). */
int osk_ui_talk_speech_check(f32 speech_skill, int difficulty_tier, int has_amulet_bonus);
/* Skyrim.esm GMST bribe cost (fBribeCostCurve=1.4, fBribeScale=0.5, fBribeSpeechcraftMult=0.1). */
s32 osk_ui_talk_bribe_cost(s32 player_level, f32 speech_skill);

/* What the local map can show. */
typedef struct OskUiLocalMap {
    f32 area[4]; /* x0 y0 x1 y1: what is loaded */
    char name[64];
    u32 door_count;
    struct {
        f32 pos[3];
        char name[48];
    } doors[32];
} OskUiLocalMap;

typedef struct OskUiContext {
    f32 player_pos[3];
    f32 player_heading;        /* radians, 0 = north (+Y), clockwise */
    u32 world_form;            /* current/last exterior world */
    u32 interior_cell;         /* 0 = exterior */
    f32 map_pos[3], map_heading; /* where the player is on the world map: indoors the way out */
    u32 map_world;
    int map_shown;             /* the 3D map (osk_ui_map_view) is on screen */
    const OskUiLocalMap *local; /* NULL = no local map now */
    const char *no_travel;     /* why the player cannot fast travel now, NULL = they can */
    f32 hour;
    u32 day;
    u64 playtime_ms;
    struct OskQuestSys *quests; /* NULL = quests disabled */
    int io_busy;               /* a save/load is in flight */
    f32 av[3], av_max[3];      /* player health, magicka, stamina */
    const char *(*race_name)(u32 race_form);
    const OskUiMagic *magic;    /* NULL = none */
    const OskUiTalk *talk;      /* NULL = none */
    const char *player_name;
    const struct OskPlayerSkills *skills; /* T-SKILLS: engine/game/skills.h (NULL = starting values, empty meters) */
    int (*level_up)(int attribute);   /* takes the waiting level (0 health, 1 magicka, 2 stamina); these may be NULL */
    int (*take_perk)(u32 perk);       /* for one of the player's points */
    int (*has_perk)(u32 perk);
    int (*train)(int skill);          /* one paid lesson */
    void (*crafted)(int skill, f32 xp, u32 form, s32 count); /* a thing made at a workbench */
    void (*picked)(u32 ref);          /* its lock is open */
    void (*pick_broke)(void);
    void (*take_book)(u32 ref);       /* the one being read */
    /* Optional extended hooks/state (zero-initialized by older callers) */
    u32 dragon_souls;                 /* unspent Dragon Souls */
    u32 player_race;                  /* player RACE form (COBJ GetPCIsRace) */
    int (*in_faction)(u32 faction);   /* COBJ GetInFaction */
    f32 (*get_av)(int av);            /* COBJ GetActorValue */
    int (*barter_opposite_sex)(void); /* Allure: 1 if current merchant is opposite sex */
    int (*barter_invested)(u32 chest);/* Fence: 1 if player invested in merchant */
    void (*barter_refresh)(u32 chest, u32 base, f32 game_hours); /* 48h merchant gold/stock refresh */
    int (*lock_has_key)(u32 ref, u32 *key_form); /* Wax Key: 1 + key form if lock has a key */
    void (*lock_quick_hands)(u32 ref, int has_perk); /* Quick Hands lockpicking hook */
    int (*rename_item)(char *buf, u32 cap); /* Enchanting custom item rename hook (1 = renamed) */
    const struct OskPerkOwner *perks; /* the player's perk entries (game/perk_engine.h): prices; NULL = by has_perk */
} OskUiContext;

typedef struct OskUiDraw {
    void (*text)(void *user, int x, int y, u32 rgba, const char *s); /* one line, <= 80 chars */
    void *user;
} OskUiDraw;

void osk_ui_init(void);
/* Opens a screen (TITLE at boot, PAUSE on START). OSK_UI_NONE closes every menu. */
void osk_ui_open(OskUiScreen s);
OskUiScreen osk_ui_screen(void);
int osk_ui_over_world(void);            /* a menu over the paused game (not the title screen or its sub-screens) */
int osk_ui_active(void);                /* any menu open (the game should be paused) */
OskUiEvent osk_ui_update(const OskInput *in, const OskUiContext *ctx, f32 dt);
void osk_ui_draw(const OskUiDraw *d, const OskUiContext *ctx);
OskUiSettings *osk_ui_settings(void);
/* Size of the conversation menu's text (the choices, the spoken line, the name): 1 = the original's. Kept with the settings;
 * used from the next line or list on. The text wraps in wider rows and never leaves the screen, so a very long choice or
 * line is shown smaller than asked. */
#define OSK_DIALOGUE_FONT_SCALE_MIN 0.85f
#define OSK_DIALOGUE_FONT_SCALE_MAX 1.60f
#define OSK_DIALOGUE_FONT_SCALE_DEFAULT 1.20f
void osk_ui_set_dialogue_font_scale(f32 scale); /* limited to MIN..MAX; not a number = the default */
f32 osk_ui_dialogue_font_scale(void);
/* A question in a message box, over the game (which must pause while osk_ui_active) or over the open menu; several wait
 * their turn. fn gets the button's index. Returns 0 when boxes are off (unattended runs) or too many wait. */
typedef void (*OskUiBoxFn)(void *user, int button);
int osk_ui_box(const char *text, const char *const *buttons, u32 n, OskUiBoxFn fn, void *user);
int osk_ui_box_active(void);
void osk_ui_box_enable(int on);
/* A line at the HUD's top left, as the game's own notices. */
void osk_ui_notice(const char *text);
void osk_ui_set_notice(void (*fn)(const char *));
void osk_ui_message(const char *msg, f32 seconds); /* transient status line (also drawn in game) */
/* The status line's clock, once every frame: in a menu and in game (osk_ui_update only runs in menus). */
void osk_ui_tick_status(f32 dt);
/* Draws only the status line (in game, when no menu is open). */
void osk_ui_draw_status(const OskUiDraw *d);

/* Settings persistence (a SETT chunk in its own small file, same container format). */
struct OskIniOverrides;
void osk_ui_settings_from_ini(const struct OskIniOverrides *ini); /* Skyrim.ini's, before the player's own are read */
u32 osk_ui_settings_image(void *buf, u32 cap);
int osk_ui_settings_from_image(const void *data, u32 size);

/* Controls remapping with conflict swap & persistence in settings.oss. */
void osk_ui_controls_defaults(u32 out_binds[OSK_ACT_COUNT]);
int osk_ui_controls_remap(int action, u32 vita_btn);
void osk_ui_controls_reset(void);
const char *osk_ui_controls_button_name(u32 vita_btn);
const char *osk_ui_controls_action_name(int action);

/* QuantityMenu / stack-split slider popup (Skyrim.esm iInventoryAskQuantityAt, default 5). */
typedef void (*OskUiQuantityFn)(void *user, s32 amount); /* amount <= 0 means cancelled */
void osk_ui_set_quantity_threshold(s32 threshold);
s32 osk_ui_quantity_threshold(void);
int osk_ui_open_quantity(const char *prompt, s32 min_val, s32 max_val, s32 initial, OskUiQuantityFn fn, void *user);
int osk_ui_quantity_active(void);
s32 osk_ui_quantity_value(void);

/* GiftMenu (followers, spouses, children). */
typedef struct OskUiGift {
    u32 target_ref;
    u32 target_base;
    u32 filter_list;   /* optional FLST of accepted items or their keywords, 0 = all non-quest items */
    const char *name;
    s32 disposition;   /* current disposition (0..100), updated on gift */
    void (*on_gift)(void *user, u32 target_ref, u32 item_form, s32 count, s32 value);
    void *user;
    int stolen;        /* 1 = stolen things can be given too */
} OskUiGift;
int osk_ui_open_gift(const OskUiGift *g);

/* CreditsMenu and TutorialMenu / Journal Help viewer. */
void osk_ui_open_credits(void);
void osk_ui_open_tutorial(u32 topic_index);
u32 osk_ui_tutorial_count(void);
const char *osk_ui_tutorial_title(u32 index);
const char *osk_ui_tutorial_body(u32 index);

/* Staff Enchanter workbench mode (Dragonborn / Skyrim parity). */
int osk_ui_open_staff_enchanter(u32 furniture);

/* ---- the map's places (ui_map.c), the journal (ui_records.c) ---- */
typedef struct OskUiMarker {
    OskMapMarker at;
    u8 discovered;
} OskUiMarker;
/* place: the interior cell or the world. Lifts the fog of war around the player.
 * Discovers markers within the radius (Skyrim-like: walking near a location reveals it). Cheap (call per frame). */
void osk_ui_map_update(const f32 player_pos[3], u32 place, int interior);
u32 osk_ui_map_markers(const OskUiMarker **out);
const OskUiMarker *osk_ui_map_nearest(const f32 pos[3], u32 world, int discovered_only, f32 *dist);
void osk_ui_map_discover(u32 ref);
void osk_ui_map_reset_discovered(void);
void osk_ui_map_show_all(int on); /* map screen: undiscovered markers too */
typedef struct OskUiMapView {
    u32 world;
    f32 eye[3], yaw, pitch;    /* as osk_app_set_camera */
    int local;                 /* 1 = the local map lies over it */
    f32 centre[2], width;      /* what it shows */
    const u8 *fog;             /* OSK_LOCAL_MAP_FOG_W x H: 255 where the player has been */
} OskUiMapView;
int osk_ui_map_view(OskUiMapView *out); /* 1 = the map screen is up: the 3D map goes under it, seen from here */
void osk_ui_swf_picture(int image); /* the UI image inside the local map's frame, 0 = none */
const f32 *osk_ui_map_mark(void);         /* the player's own marker on the map's world, NULL = none */
void osk_ui_map_set_mark(const f32 *pos); /* NULL = remove */
/* Map discoveries <-> save chunk (OSK_SAVE_CHUNK_MAP) */
void osk_ui_map_write_chunk(OskSaveWriter *w);
void osk_ui_map_read_chunk(const OskSaveImage *img);

/* Journal: quests with displayed objectives (running first, then completed). */
typedef struct OskUiJournalQuest {
    u32 form;
    u8 completed;
    u8 objective_count;
    char name[48];
} OskUiJournalQuest;
typedef struct OskUiJournalObjective {
    u32 index;
    u8 state;          /* OSK_QOBJ_* bits */
    char text[96];
} OskUiJournalObjective;
u32 osk_ui_journal_build(struct OskQuestSys *qs, OskUiJournalQuest *out, u32 cap);
u32 osk_ui_journal_objectives(struct OskQuestSys *qs, u32 quest, OskUiJournalObjective *out, u32 cap);

/* "Riverwood" (nearest map marker within 12000 units), "INTERIOR xxxxxxxx" or "CELL x y". */
void osk_ui_location_label(char *out, size_t cap, const OskUiContext *c);

/* ---- inventory + container screens (ui_inventory.c, Agent I1) ----
 * They operate on engine/inventory directly (equip/use/drop/transfer); the app observes the inventory and equipment
 * revisions (combat stats, body visuals) and saves the result. CIRCLE/START close: back to the pause menu when the
 * inventory was opened from it (or to the tween when opened there), otherwise back to the game (OSK_UI_ACT_RESUME). */
typedef struct OskUiItemListener {
    /* item moved from a container/corpse into the player inventory (quest 'AIPL' story event, ...) */
    void (*acquired)(void *user, u32 form, s32 count, u32 container_ref, int stolen);
    void *user;
    void (*stored)(void *user, u32 form, s32 count, u32 container_ref); /* ... and the other way (NULL: nobody asks) */
} OskUiItemListener;
void osk_ui_set_item_listener(const OskUiItemListener *l);
enum { OSK_UI_HOUR_ASLEEP = 1, OSK_UI_HOUR_FIRST = 2, OSK_UI_HOUR_LAST = 4 };
void osk_ui_open_wait(int sleep);
void osk_ui_open_lock(u32 ref, u32 level); /* pick a lock of that level (1..100) */
void osk_ui_open_lock_ex(u32 ref, u32 level, u32 key_form); /* with optional key form for Wax Key */
void osk_ui_open_train(int skill, int max, const char *name); /* a trainer teaches the skill up to level max */
void osk_ui_open_train_npc(int skill, int max, const char *name, u32 trainer_ref, u32 trainer_base);
int osk_ui_open_craft(u32 furniture); /* a workbench; 0 = it is none */
/* Recharges `weapon_form` using the smallest available filled soul gem in player inventory. Returns 1 on success. */
int osk_ui_recharge_weapon(u32 weapon_form);
void osk_ui_open_inventory(void); /* from the game (CIRCLE returns to the game) */
/* T-QUEST6: reading a book from the inventory (the app passes it to the quest scripts: OnRead / OnEquipped -- MQ206's
 * Elder Scroll at the Time-Wound). 0 = there is nothing to read (a spell tome is used up). NULL = no hook. */
void osk_ui_set_book_hook(int (*fn)(u32 form));
/* Reads a book: ref = it lies in the world (take: the player may take it). 0 = it has no text. */
int osk_ui_open_book(u32 form, u32 ref, int take, int steal);
void osk_ui_set_equip_hook(void (*fn)(u32 form)); /* T-QUEST8: the player equipped an item */
/* Opens the transfer screen for a container/corpse ref (osk_loot_open). owned: taking marks items stolen (marker
 * only, no crime system). auto_close_s > 0 (captures): take everything and close after that many seconds.
 * Returns 0 when the container store is full. */
typedef struct OskUiBarter {
    u32 chest, base;      /* the merchant's container */
    u32 list, not_list;   /* FLST of what they buy, 0 = anything (not_list: anything else) */
    u32 only_stolen;
    const char *name;
    u8 opposite_sex;      /* 1 = merchant is opposite sex of player (Allure) */
    u8 invested;          /* 1 = player invested in this merchant (Fence) */
    u8 pad_b[2];
    u32 merchant_ref;     /* the merchant, for the conditions of the player's perks (0 = unknown) */
} OskUiBarter;
int osk_ui_open_barter(const OskUiBarter *b);
int osk_ui_open_container(u32 ref, u32 base, u32 kind, int owned, const char *name, f32 auto_close_s);
struct OskItemInfo;
int osk_ui_pickpocket_chance(const struct OskItemInfo *item, s32 count, int target_skill, int target_sleeping, int player_detected);
void osk_ui_set_pickpocket(int active, u32 target_ref, int target_skill, int target_sleeping, int player_detected);
int osk_ui_is_pickpocket(void);
typedef struct OskUiInvStats {
    u32 builds;        /* list rebuilds (on inventory revision / category change) */
    u32 last_build_us, max_build_us;
    u32 last_draw_us, max_draw_us;
    u32 transfers;
} OskUiInvStats;
void osk_ui_inventory_stats(OskUiInvStats *out);

/* Shared string helper: copies with the debug-font sanitising rules. */
void osk_ui_sanitize(char *dst, u32 cap, const char *src);

#ifdef __cplusplus
}
#endif

#endif
