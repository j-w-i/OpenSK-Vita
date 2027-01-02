/* engine/hud (Agent G1): Skyrim-style HUD layout (compass strip with direction letters and markers, health/magicka/
 * stamina bars that fade out when full, crosshair, activation prompt, enemy health bar, objective line).
 * Platform-free: osk_hud_build() turns game state into a list of screen-space rects + text lines (960x544 pixels,
 * colours 0xAABBGGRR like osk_gfx_debug_text). The Vita app draws them with osk_gfx_rect() / osk_gfx_debug_text();
 * host tests inspect the list directly. No allocation; state (fade timers) lives in OskHud. */
#ifndef OSK_ENGINE_HUD_H
#define OSK_ENGINE_HUD_H

#include <osk/types.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OSK_HUD_W 960
#define OSK_HUD_H 544
#define OSK_HUD_MAX_RECTS 96
#define OSK_HUD_MAX_TEXTS 24
#define OSK_HUD_MAX_MARKERS 48 /* on the compass, as the original (0x861aef) */
#define OSK_HUD_MAX_QUESTS 16   /* of them quest targets */
#define OSK_HUD_TEXT_LEN 128 /* bytes: a Cyrillic letter takes two */
#define OSK_HUD_GLYPH_W 12  /* osk_gfx_debug_text: 6x8 cells at 2x */
#define OSK_HUD_GLYPH_H 16
#define OSK_HUD_MAX_QUADS 1024 /* T-HUD baked art: sprites + Skyrim-font glyphs (+ 2 shadow copies of subtitle glyphs) */

/* Compass markers ('Compass Marker' frames in hudmenu.gfx): quest target, quest target behind a load door, enemy dot,
 * map location (discovered art 4 + type, undiscovered 71 + type) and the player-set marker. Quest kinds pin to the
 * compass edge when outside it; the others are hidden there (HUDMenu.UpdateCompassMarkers). */
enum {
    OSK_HUD_MARK_QUEST = 0,
    OSK_HUD_MARK_ENEMY = 1,
    OSK_HUD_MARK_DOOR = 2,      /* quest target through a door (QuestDoor art) */
    OSK_HUD_MARK_LOCATION = 3,  /* map marker: `type` = location art 0..66, `undiscovered` */
    OSK_HUD_MARK_PLAYERSET = 4
};

typedef struct OskHudMarker {
    f32 bearing;   /* world direction from the player, radians (0 = +Y north, clockwise) */
    u8 kind;       /* OSK_HUD_MARK_* */
    u8 type;       /* OSK_HUD_MARK_LOCATION: map marker type (location art index) */
    u8 undiscovered;
    u8 alpha;      /* 0 = opaque (default); else 1..255 opacity (SetCompassMarkers alpha) */
    u8 size;       /* percent; 0 = 100 (SetCompassMarkers scale) */
} OskHudMarker;
/* How a marker's distance shows: smaller and fainter the farther it is (0x861ae0). d2: squared units, 3D. */
void osk_hud_marker_far(OskHudMarker *m, f32 d2);

typedef struct OskHudInput {
    f32 dt;
    f32 view_yaw;                 /* camera heading, radians (0 = north, clockwise) */
    f32 av[3];                    /* health, magicka, stamina fractions 0..1 */
    u8 crosshair;                 /* 1: draw the crosshair (first person or aiming) */
    u8 in_combat;                 /* bars stay visible in combat */
    u8 hidden;                    /* nothing at all (menus, loading) */
    u8 dead;
    const char *back;             /* "Back" with its button at the bottom right: a follower is given orders. NULL: no */
    const char *prompt;           /* activation prompt ("~ Open door"), NULL none */
    const char *leads_to;         /* "To Bleak Falls Barrow": an automatic door is near (SetLoadDoorInfo); shows while there is no prompt */
    const char *objective;        /* active quest objective line, NULL none */
    const char *enemy_name;       /* enemy health bar (last target hit), NULL none */
    f32 enemy_health;             /* 0..1 */
    u32 enemy_ref;                /* who that is: two of the same name are two targets; 0 = unknown (the name decides) */
    const OskHudMarker *markers;
    u32 marker_count;
    f32 shout;                    /* shout recharge 0..1 (T-HUD art only); has_shout = 0: drawn full */
    u8 has_shout;
    const char *location;         /* location name banner when entering (T-HUD art only), NULL none */
    const char *subtitle;         /* dialogue subtitle line, NULL none */
    const char *help;             /* Message.ShowAsHelpMessage text (centre left, mid screen), NULL none */
    f32 help_alpha;               /* its opacity 0..1 (the app fades it) */
    int sneaking;                 /* sneak eye shown (T-HUD art only) */
    f32 detection;                /* 0 hidden .. 1 detected (engine/game/stealth.h) */
    const char *sneak_label;      /* "[HIDDEN]" / "[CAUTION]" / "[DETECTED]", NULL none */
    /* T-HUD2 (baked HUD only; zero = off) */
    u8 flash_magicka;             /* event: not enough magicka (HUDMenu StartMagickaBlinking) */
    u8 flash_stamina;             /* event: not enough stamina (StartStaminaBlinking) */
    u8 shout_flash;               /* event: shout pressed while it recharges (FlashShoutMeter) */
    u8 item_info;                 /* the prompt's target is an item: WEIGHT / VALUE line under it */
    u8 charge_shown[2];           /* enchanted weapon in the left / right hand (SetChargeMeterPercent abShow) */
    u8 ammo_shown;                /* bow / crossbow drawn with ammo equipped (ShowArrowCount) */
    u8 pad2;
    f32 charge[2];                /* its charge 0..1 */
    const char *ammo_name;        /* "Iron Arrow" */
    s32 ammo_count;
    f32 item_weight;
    s32 item_value;
    const struct OskHudFloat *floats; /* quest markers over their targets (FloatingQuestMarkerInstance) */
    u32 float_count;
    u8 survival;                  /* Survival Mode is on: the two below count (ShowSurvivalElements) */
    u8 temperature;               /* 0 neutral, 1 by a fire, 2 warm, 3 cold, 4 freezing */
    f32 penalty[3];               /* share of health, magicka, stamina that cold, exhaustion, hunger took: the red part of the bar */
    u8 prompt_steal;              /* 1 = render activation prompt in steal red */
} OskHudInput;

typedef struct OskHudFloat { f32 x, y, alpha; } OskHudFloat; /* screen px of the marker's tip */

typedef struct OskHudRect { s16 x, y, w, h; u32 rgba; } OskHudRect;
typedef struct OskHudText { s16 x, y; u32 rgba; char text[OSK_HUD_TEXT_LEN]; } OskHudText;

/* OskHudQuad.image of a letter from osk/letters.h: its GPU image is the rest (core/letters.h). */
#define OSK_HUD_LETTERS 0x10000u
/* T-HUD: textured quad from the baked hud.osk (image = index into the file's images: 0 art atlas, 1 glyph atlas). */
typedef struct OskHudQuad {
    f32 x, y, w, h;     /* screen pixels */
    f32 u0, v0, u1, v1; /* 0..1 of the image */
    u32 rgba;           /* modulation, 0xAABBGGRR */
    u32 image;
} OskHudQuad;

typedef struct OskHudList {
    OskHudRect rects[OSK_HUD_MAX_RECTS];
    OskHudText texts[OSK_HUD_MAX_TEXTS];
    u32 rect_count, text_count;
    OskHudQuad quads[OSK_HUD_MAX_QUADS]; /* drawn before rects and texts */
    u32 quad_count;
} OskHudList;

/* Quest update notification (HUDMenu QuestNotification): an animated title ("STARTED: UNBOUND"), then up to three
 * objective lines that slide in under it. */
#define OSK_HUD_NOTES 4
#define OSK_HUD_NOTE_OBJ 3
typedef struct OskHudNote {
    char title[OSK_HUD_TEXT_LEN * 2];                 /* "" = objectives only (ShowNotification with no text) */
    char obj[OSK_HUD_NOTE_OBJ][OSK_HUD_TEXT_LEN * 2];
    u8 obj_count;
    u8 kind;          /* 0 quest update, 1 skill increase (level meter), 2 level up text */
    u16 level;        /* skill note: player level shown next to the meter */
    char dragon[16];  /* a word of power under the title, as it is written for the dragons' letters ("F4" is "Fah") */
    f32 start, end;   /* skill note: level progress before / after (0..1; end >= 1 = the player levelled) */
} OskHudNote;

/* Top-left messages (HUDMenu MessagesBlock / Messages.as): queued, up to 4 on screen. */
#define OSK_HUD_MSG_QUEUE 8
#define OSK_HUD_MSG_SHOWN 4
typedef struct OskHudMsg {
    char text[OSK_HUD_TEXT_LEN * 2];
    f32 frame;        /* MessageText timeline frame (24 fps): 0..13 fade in, stop; 14..79 FadeOut */
    f32 y;            /* stage px below the block origin (older messages slide down 30) */
    u8 fading;
} OskHudMsg;

/* T-HUD2 meter animation slots (HUDMenu meter clips: 39-frame fade in, hold, PlayReverse at frame 199). */
enum { OSK_HUD_M_HEALTH = 0, OSK_HUD_M_MAGICKA, OSK_HUD_M_STAMINA, OSK_HUD_M_CHARGE_L, OSK_HUD_M_CHARGE_R, OSK_HUD_M_COUNT };

typedef struct OskHud {
    f32 bar_alpha[3];    /* current opacity of each bar */
    f32 full_t[3];       /* seconds the bar has been full */
    f32 last[3];
    f32 enemy_t;         /* seconds since the enemy bar was last fed */
    f32 msg_t;           /* seconds since the objective notification changed */
    char msg[OSK_HUD_TEXT_LEN * 2];
    char last_objective[OSK_HUD_TEXT_LEN * 2];
    f32 loc_t;
    char last_location[OSK_HUD_TEXT_LEN];
    OskHudNote notes[OSK_HUD_NOTES]; /* FIFO, notes[0] showing */
    u32 note_count;
    f32 note_t;          /* seconds into notes[0] */
    f32 sneak_a;         /* sneak eye opacity (StealthMeterInstance FadeIn / FadeOut, 5 frames each) */
    /* T-HUD2 baked-HUD state: movie timelines in 24 fps frames */
    f32 anim_f[OSK_HUD_M_COUNT];   /* meter clip frame 0..199 */
    s8 anim_dir[OSK_HUD_M_COUNT];  /* +1 playing forward, -1 PlayReverse, 0 stopped */
    u8 meter_init;
    f32 loss[3];         /* Survival Mode: displayed percent of each bar that is lost */
    f32 temp_f;          /* ... and the frame the temperature icon stands on, 40 = nothing to see */
    f32 pct[OSK_HUD_M_COUNT];      /* displayed percent (Meter.Update: +2 / -3 per frame towards the target) */
    f32 last_v[OSK_HUD_M_COUNT];
    f32 flash_f[3];                /* magicka flash, stamina flash, shout warning: clip frame, < 0 idle */
    f32 enemy_pct;
    f32 arrow_f;                   /* ArrowInfoInstance frame 0..299 */
    s8 arrow_dir;
    s32 arrow_last_count;
    char arrow_last[48];
    char sneak_last[24];
    f32 sneak_text_f;              /* SneakTextHolder frame 0..44 (label fades out after each change) */
    OskHudMsg msg_q[OSK_HUD_MSG_QUEUE];
    u32 msg_qn;
    OskHudMsg msg_shown[OSK_HUD_MSG_SHOWN];
    u32 msg_shown_n;
    u8 msg_animating;
    f32 msg_spacing;               /* frames of the current slide-down (15) */
    f32 msg_acc;                   /* 24 fps frame accumulator of the message block */
    u8 arrow_shown;
    char enemy_last[48];           /* whose health enemy_pct is */
    u32 enemy_last_ref;
} OskHud;

void osk_hud_init(OskHud *h);
/* T-HUD: use the baked Skyrim HUD (hud.osk, shared/include/osk/hud.h; `file` stays owned by the caller and must
 * outlive its use). Returns 0, or -1 when the file is not a valid OSKU v1 (the rect HUD stays in use). NULL
 * restores the rect HUD. Process-wide (one HUD). */
int osk_hud_set_art(const void *file, u32 size);
void osk_hud_mend_art(void *file, u32 size); /* before osk_hud_set_art and the upload of its pictures: what 1.5.0 converted wrongly from the Special Edition */
/* The validated art file (NULL when none): the app uploads its images (OskHudFile images_off) once. */
const void *osk_hud_art(void);
u32 osk_hud_art_size(void); /* T-GLITCH3: bytes of the active hud.osk (0 = none), for read-only views */
/* Width in pixels of `s` in the baked font closest to `px` (0 without art). */
f32 osk_hud_text_width(const char *font, f32 px, const char *s);
/* Appends the glyph quads of `s` in the baked font closest to `px` to `o` (box x, y = top-left, width w; align 0 left,
 * 1 right, 2 centre), for menus / subtitles in the original font. Returns 0, or -1 without art. */
int osk_hud_text(OskHudList *o, const char *font, f32 px, f32 x, f32 y, f32 w, int align, u32 rgba, const char *s);
/* Same, in a baked text box of the original layout ("text_subtitle", "text_rollover", ...; colour 0 = the box's). */
int osk_hud_anchor_text(OskHudList *o, const char *anchor, u32 rgba, const char *s);
/* Queues a quest update: `status` ("Started", "Completed", "Failed"; GMST sHUDStarted/sHUDCompleted/sHUDFailed) and
 * the quest name make the title "STATUS: NAME" (NULL/"" status = the name alone; NULL/"" name = objectives only), then
 * up to OSK_HUD_NOTE_OBJ new objective texts. Objectives-only updates join a queued note that has room. Shown one at a
 * time with the original timing (baked HUD only; the rect HUD shows the objective line). Returns 0, -1 when full. */
int osk_hud_quest_update(OskHud *h, const char *quest_name, const char *status, const char *const *objectives,
                         u32 objective_count);
/* T-HUD2: skill increase (QuestNotification SKILL_LEVEL_UPDATE): animated title (e.g. "One-Handed increased to 16"), the
 * level progress meter filling from `start` to `end` (0..1) next to "Level Progress <level>"; end >= 1 shows the
 * "LEVEL UP" title afterwards and bumps the level number. Returns 0, -1 when the queue is full. */
int osk_hud_skill_update(OskHud *h, const char *title, u32 level, f32 start, f32 end);
/* A word of power learned (QuestNotification SHOUT_UPDATE): the shout's name and under it the word in dragon letters (its
 * text as the WOOP record has it). Returns 0, -1 when the queue is full. */
int osk_hud_shout_update(OskHud *h, const char *shout, const char *word);
/* T-HUD2: top-left message (HUDMenu ShowMessage: "Iron Sword added", "You don't have enough magicka"). Returns 0, -1
 * when the queue is full (the rect HUD ignores messages). */
int osk_hud_message(OskHud *h, const char *text);
void osk_hud_on_message(void (*said)(const char *text)); /* (tests) hears each one */
/* Only those messages (they stay up over the menus), added to the list. */
void osk_hud_messages(OskHud *h, f32 dt, OskHudList *o);
/* T-HUD2: subtitle in the original box (text_subtitle), the speaker's name in grey before it (who, NULL = none): words wrapped to the box, the block bottom-aligned
 * (SubtitleText.verticalAutoSize "bottom"). Returns the lines drawn, -1 without art. */
int osk_hud_subtitle(OskHudList *o, const char *who, const char *s);
/* Issue #4: the HUD's size (compass, enemy bar, prompt, notes, messages; the meters stop at 1.3, where they would meet)
 * and the subtitles' (a larger baked font, wrapped to a box as much wider, up to 760 px), 1 = the original's. Process-wide. */
#define OSK_HUD_SCALE_MAX 1.6f
#define OSK_HUD_SUBTITLE_SCALE_MAX 1.75f
void osk_hud_set_scale(f32 hud, f32 subtitles);
/* T-HUD2 cost: GPU draws the list needs (one per run of quads on the same image, one per rect, one per text) and the
 * blended pixels (sum of quad / rect areas, clipped to the screen). */
void osk_hud_list_cost(const OskHudList *l, u32 *draws, u32 *quads, f32 *fill_px);
/* Builds this frame's primitives (draw order = list order: rects, then texts). */
void osk_hud_build(OskHud *h, const OskHudInput *in, OskHudList *out);
/* Compass helper (exposed for tests): screen x of a bearing, or -1 when outside the strip. */
int osk_hud_compass_x(f32 view_yaw, f32 bearing);

#ifdef __cplusplus
}
#endif

#endif
