/* engine/ui/racemenu (T-CHARGEN): see racemenu.h. The slot names ("rm_cat_t6", "text_rm_wide_s", ...) are the
 * CenteredList entries of the movie baked by `osk-hud bake-racemenu`: TopHalf.Entry0..N (t*), SelectedEntry (s),
 * BottomHalf.Entry0..N (b*); each carries the entry art, its text box and the movie's alpha for that slot. */
#include "ui/racemenu.h"

#include <osk/utf8.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/profile.h"
#include "hud/hud_view.h"

#ifdef __vita__
#if defined(__has_include) && __has_include(<psp2/ime_dialog.h>)
#include <psp2/ime_dialog.h>
#define OSK_HAS_VITA_IME_HDR 1
/* Weak declarations so builds never fail to link when SceIme_stub is omitted. */
extern SceInt32 sceImeDialogInit(const SceImeDialogParam *param) __attribute__((weak));
extern SceCommonDialogStatus sceImeDialogGetStatus(void) __attribute__((weak));
extern SceInt32 sceImeDialogGetResult(SceImeDialogResult *result) __attribute__((weak));
extern SceInt32 sceImeDialogTerm(void) __attribute__((weak));
#endif
#endif

static struct {
    int active;
    u32 max_len;
#if defined(__vita__) && defined(OSK_HAS_VITA_IME_HDR)
    SceWChar16 title_u16[64];
    SceWChar16 init_u16[64];
    SceWChar16 out_u16[64];
#endif
} IME;

int osk_ime_available(void) {
#if defined(__vita__) && defined(OSK_HAS_VITA_IME_HDR)
    return (sceImeDialogInit && sceImeDialogGetStatus && sceImeDialogGetResult && sceImeDialogTerm) ? 1 : 0;
#else
    return 0;
#endif
}

#if defined(__vita__) && defined(OSK_HAS_VITA_IME_HDR)
static void ime_text(SceWChar16 *out, u32 cap, const char *s) { /* UTF-8 -> the dialog's UTF-16; `out` is zeroed */
    u32 c, n = 0;
    if (s)
        for (const char *e = s + strlen(s); n < cap && (c = osk_utf8_next(&s, e));) out[n++] = (SceWChar16)(c < 0x10000 ? c : '?');
}
#endif

int osk_ime_open(const char *title, const char *initial, u32 max_len) {
    (void)title; (void)initial; (void)max_len;
#if defined(__vita__) && defined(OSK_HAS_VITA_IME_HDR)
    if (!osk_ime_available()) return 0;
    if (IME.active) osk_ime_close();
    if (max_len == 0 || max_len > 62u) max_len = 31u;
    IME.max_len = max_len;
    memset(IME.title_u16, 0, sizeof IME.title_u16);
    memset(IME.init_u16, 0, sizeof IME.init_u16);
    memset(IME.out_u16, 0, sizeof IME.out_u16);
    ime_text(IME.title_u16, 62, title);
    ime_text(IME.init_u16, max_len, initial);
    SceImeDialogParam p;
    sceImeDialogParamInit(&p);
    p.type = SCE_IME_TYPE_BASIC_LATIN;
    p.title = IME.title_u16;
    p.maxTextLength = max_len;
    p.initialText = IME.init_u16;
    p.inputTextBuffer = IME.out_u16;
    if (sceImeDialogInit(&p) < 0) return 0;
    IME.active = 1;
    return 1;
#else
    return 0;
#endif
}

int osk_ime_poll(char *out_buf, u32 cap) {
    (void)out_buf; (void)cap;
#if defined(__vita__) && defined(OSK_HAS_VITA_IME_HDR)
    if (!IME.active || !osk_ime_available()) return -1;
    SceCommonDialogStatus st = sceImeDialogGetStatus();
    if (st != SCE_COMMON_DIALOG_STATUS_FINISHED) return 0;
    SceImeDialogResult res;
    memset(&res, 0, sizeof res);
    sceImeDialogGetResult(&res);
    sceImeDialogTerm();
    IME.active = 0;
    if (res.button == SCE_IME_DIALOG_BUTTON_CLOSE || res.result != SCE_COMMON_DIALOG_RESULT_OK)
        return -1;
    if (out_buf && cap) {
        u32 n = 0;
        for (u32 i = 0; i < 63u && IME.out_u16[i] && n + 4u < cap; i++) {
            const u32 ch = IME.out_u16[i];
            n += osk_utf8_put(out_buf + n, ch < 32 || ch == 127 || (ch >= 0xD800 && ch < 0xE000) ? ' ' : ch);
        }
        out_buf[n] = '\0';
    }
    return 1;
#else
    return -1;
#endif
}

void osk_ime_close(void) {
#if defined(__vita__) && defined(OSK_HAS_VITA_IME_HDR)
    if (IME.active && sceImeDialogTerm) sceImeDialogTerm();
#endif
    IME.active = 0;
}

#define NAME_MAX_CHARS (OSK_CG_NAME_LEN - 1)

struct OskRaceMenu {
    OskHudView v;
    int art;
    u32 state, cat;
    int new_game;
    OskCgLook look;
    u32 row[OSK_RM_CAT_COUNT];
    int dirty, ime_req, osk_on;
    u32 rep_btn;
    f32 rep_t;
    u32 confirm_sel;
    char name[OSK_CG_NAME_LEN];
    u32 key_r, key_c, key_page;
    /* RaceSexCamera orbit/zoom parity */
    OskRaceCamera cam;
    f32 cam_zoom_target;
    int cam_zoom_manual;
    OskRaceMenuStats st;
    OskHudList cache;
    int cache_valid;
};

/* Slider order per category (the vanilla menu's grouping + dedicated Facial Hair / Beard category). */
static const u8 kBody[] = {OSK_CG_S_SEX, OSK_CG_S_PRESETS, OSK_CG_S_SKIN_TONE, OSK_CG_S_WEIGHT};
static const u8 kHead[] = {OSK_CG_S_HAIR, OSK_CG_S_HAIR_COLOR, OSK_CG_S_SCARS, OSK_CG_S_WAR_PAINT,
                           OSK_CG_S_WAR_PAINT_COLOR, OSK_CG_S_DIRT, OSK_CG_S_DIRT_COLOR, OSK_CG_S_COMPLEXION,
                           OSK_CG_S_COMPLEXION_COLOR, OSK_CG_S_AGE};
static const u8 kFace[] = {OSK_CG_S_NOSE_TYPE, OSK_CG_S_NOSE_HEIGHT, OSK_CG_S_NOSE_LENGTH, OSK_CG_S_NOSE_COLOR,
                           OSK_CG_S_JAW_WIDTH, OSK_CG_S_JAW_HEIGHT, OSK_CG_S_JAW_FORWARD, OSK_CG_S_CHEEK_HEIGHT,
                           OSK_CG_S_CHEEK_WIDTH, OSK_CG_S_CHEEK_COLOR, OSK_CG_S_CHEEK_COLOR_LOWER, OSK_CG_S_LAUGH_LINES,
                           OSK_CG_S_CHIN_WIDTH, OSK_CG_S_CHIN_LENGTH, OSK_CG_S_CHIN_FORWARD, OSK_CG_S_CHIN_COLOR,
                           OSK_CG_S_NECK_COLOR, OSK_CG_S_FOREHEAD_COLOR};
static const u8 kEyes[] = {OSK_CG_S_EYE_SHAPE, OSK_CG_S_EYE_COLOR, OSK_CG_S_EYE_HEIGHT, OSK_CG_S_EYE_WIDTH,
                           OSK_CG_S_EYE_DEPTH, OSK_CG_S_EYELINER_COLOR, OSK_CG_S_EYE_SHADOW, OSK_CG_S_EYE_TINT};
static const u8 kBrow[] = {OSK_CG_S_BROW_TYPE, OSK_CG_S_BROW_HEIGHT, OSK_CG_S_BROW_WIDTH, OSK_CG_S_BROW_FORWARD};
static const u8 kMouth[] = {OSK_CG_S_MOUTH_SHAPE, OSK_CG_S_MOUTH_HEIGHT, OSK_CG_S_MOUTH_FORWARD, OSK_CG_S_LIP_COLOR};
static const u8 kFacialHair[] = {OSK_CG_S_FACIAL_HAIR, OSK_CG_S_FACIAL_HAIR_COLOR, OSK_CG_S_HAIR_COLOR};

/* Pages of letters (L / R turn them): the plain ones, then those of the game's language, as far as its fonts have them.
 * `need`: a letter only the fonts of such a language carry. The last row is the same on every page. */
#define KEY_ROWS 5u
static const char kKeysLast[] = "-' .\b\n";
static const struct { u32 need; const char *row[KEY_ROWS - 1]; } kKeys[] = {
    {'A', {"ABCDEFGHIJKLM", "NOPQRSTUVWXYZ", "abcdefghijklm", "nopqrstuvwxyz"}},
    {0xC9, {"ÀÁÂÄÆÇÈÉÊËÌÍÎ", "ÏÑÒÓÔÖØÙÚÛÜÝ", "àáâäæçèéêëìíî", "ïñòóôöøùúûüýß"}},
    {0x104, {"ĄĆĘŁŃÓŚŹŻ", "ąćęłńóśźż", "", ""}},
    {0x10C, {"ÁČĎÉĚÍŇÓ", "ŘŠŤÚŮÝŽ", "áčďéěíňó", "řšťúůýž"}},
    {0x416, {"АБВГДЕЁЖЗИЙКЛМНО", "ПРСТУФХЦЧШЩЪЫЬЭЮЯ", "абвгдеёжзийклмно", "прстуфхцчшщъыьэюя"}},
    {0x30A2, {"アイウエオカキクケコサシスセソ", "タチツテトナニヌネノハヒフヘホ", "マミムメモヤユヨラリルレロワヲン", "ァィゥェォャュョッー"}},
    {0x30AC, {"ガギグゲゴザジズゼゾ", "ダヂヅデドバビブベボ", "パピプペポヴ", ""}},
    {0x3042, {"あいうえおかきくけこさしすせそ", "たちつてとなにぬねのはひふへほ", "まみむめもやゆよらりるれろわをん", "ぁぃぅぇぉゃゅょっー"}},
    {0x304C, {"がぎぐげござじずぜぞ", "だぢづでどばびぶべぼ", "ぱぴぷぺぽ", ""}},
};
#define KEY_PAGES (sizeof kKeys / sizeof kKeys[0])

static const char *key_row(const OskRaceMenu *m, u32 r) { return r == KEY_ROWS - 1 ? kKeysLast : kKeys[m->key_page].row[r]; }
static u32 key_count(const char *row) {
    u32 n = 0;
    for (const char *e = row + strlen(row); osk_utf8_next(&row, e);) n++;
    return n;
}
static void key_turn(OskRaceMenu *m, u32 step) {
    do m->key_page = (m->key_page + step) % KEY_PAGES;
    while (m->key_page && !(m->art && osk_hud_view_has(&m->v, kKeys[m->key_page].need)));
}

/* Visible sliders of a category for the current look. */
static u32 sliders(const OskRaceMenu *m, u32 cat, u8 *out) {
    const u8 *t = NULL;
    u32 n = 0, k = 0;
    switch (cat) {
    case OSK_CG_CAT_BODY: t = kBody, n = sizeof kBody; break;
    case OSK_CG_CAT_HEAD: t = kHead, n = sizeof kHead; break;
    case OSK_CG_CAT_FACE: t = kFace, n = sizeof kFace; break;
    case OSK_CG_CAT_EYES: t = kEyes, n = sizeof kEyes; break;
    case OSK_CG_CAT_BROW: t = kBrow, n = sizeof kBrow; break;
    case OSK_CG_CAT_MOUTH: t = kMouth, n = sizeof kMouth; break;
    case OSK_RM_CAT_FACIAL_HAIR: t = kFacialHair, n = sizeof kFacialHair; break;
    default: return 0;
    }
    for (u32 i = 0; i < n; i++) {
        OskCgSlider si;
        osk_cg_slider_info(&m->look, t[i], &si);
        if (si.kind != OSK_CG_SK_NONE) out[k++] = t[i];
    }
    return k;
}

static u32 rows_of(const OskRaceMenu *m, u32 cat) {
    u8 s[32];
    return cat == OSK_CG_CAT_RACE ? osk_cg_race_count() : sliders(m, cat, s);
}

OskRaceMenu *osk_racemenu_create(void) {
    OskRaceMenu *m = (OskRaceMenu *)calloc(1, sizeof *m);
    return m;
}

void osk_racemenu_destroy(OskRaceMenu *m) { free(m); }

int osk_racemenu_set_art(OskRaceMenu *m, const void *file, u32 size, u32 image_base) {
    m->art = osk_hud_view_init(&m->v, file, size, image_base) == 0;
    m->cache_valid = 0;
    return m->art ? 0 : -1;
}

void osk_racemenu_open(OskRaceMenu *m, const OskCgLook *look, int new_game) {
    m->state = OSK_RM_EDIT;
    m->cat = OSK_CG_CAT_RACE;
    m->new_game = new_game;
    memset(m->row, 0, sizeof m->row);
    if (look && osk_cg_look_valid(look)) {
        m->look = *look;
    } else {
        memset(&m->look, 0, sizeof m->look);
        u32 nord = 0;
        for (u32 i = 0; i < osk_cg_race_count(); i++)
            if (!strcmp(osk_cg_str(osk_cg_race(i)->edid), "NordRace")) nord = i;
        osk_cg_look_default(&m->look, nord, 0);
    }
    int r = osk_cg_race_find(m->look.race);
    m->row[OSK_CG_CAT_RACE] = r < 0 ? 0 : (u32)r;
    /* the player is "Prisoner" (the Player NPC's name) until named: the bottom bar shows it from the start */
    if (!m->look.name[0]) snprintf(m->look.name, sizeof m->look.name, "Prisoner");
    memcpy(m->name, m->look.name, sizeof m->name);
    m->dirty = 1;
    m->cache_valid = 0;
    m->ime_req = m->osk_on = 0;
    memset(&m->cam, 0, sizeof m->cam);
    m->cam.zoom = 0.0f;
    m->cam.distance = 165.0f;
    m->cam.target_z = 76.0f;
    m->cam_zoom_target = 0.0f;
    m->cam_zoom_manual = 0;
}

void osk_racemenu_camera(const OskRaceMenu *m, OskRaceCamera *out) {
    if (!m || !out) return;
    *out = m->cam;
}

void osk_racemenu_close(OskRaceMenu *m) { m->state = OSK_RM_CLOSED; m->cache_valid = 0; }
u32 osk_racemenu_state(const OskRaceMenu *m) { return m->state; }
u32 osk_racemenu_category(const OskRaceMenu *m) { return m->cat; }
const OskCgLook *osk_racemenu_look(const OskRaceMenu *m) { return &m->look; }
const OskRaceMenuStats *osk_racemenu_stats(const OskRaceMenu *m) { return &m->st; }

int osk_racemenu_take_dirty(OskRaceMenu *m) {
    int d = m->dirty;
    m->dirty = 0;
    return d;
}

int osk_racemenu_take_ime_request(OskRaceMenu *m) {
    int r = m->ime_req;
    m->ime_req = 0;
    return r;
}

void osk_racemenu_use_osk(OskRaceMenu *m) {
    m->osk_on = 1;
    m->key_r = m->key_c = m->key_page = 0;
    m->cache_valid = 0;
}

int osk_racemenu_name_result(OskRaceMenu *m, const char *name) {
    if (m->state != OSK_RM_NAME) return -1;
    m->cache_valid = 0;
    if (!name) {
        m->state = OSK_RM_EDIT;
        m->osk_on = 0;
        return 0;
    }
    while (*name == ' ') name++;
    char buf[OSK_CG_NAME_LEN];
    size_t n = 0;
    u32 c;
    for (const char *e = name + strlen(name); (c = osk_utf8_next(&name, e));) {
        char b[4];
        const u32 l = osk_utf8_put(b, c);
        if (n + l >= sizeof buf) break;
        if (c >= 0x80 && m->art && !osk_hud_view_has(&m->v, c)) continue; /* the fonts can't show it */
        memcpy(buf + n, b, l);
        n += l;
    }
    memset(buf + n, 0, sizeof buf - n);
    while (n && buf[n - 1] == ' ') buf[--n] = 0;
    if (n) memcpy(m->look.name, buf, sizeof buf);
    if (!m->look.name[0]) snprintf(m->look.name, sizeof m->look.name, "Prisoner");
    memcpy(m->name, m->look.name, sizeof m->name);
    m->state = OSK_RM_DONE;
    m->osk_on = 0;
    return 0;
}

/* Pressed, or held with auto-repeat (0.35 s, then every 0.07 s). */
static int fire(OskRaceMenu *m, const OskRaceMenuInput *in, u32 btn, f32 dt) {
    if (in->pressed & btn) {
        m->rep_btn = btn;
        m->rep_t = 0.35f;
        return 1;
    }
    if ((in->held & btn) && m->rep_btn == btn) {
        m->rep_t -= dt;
        if (m->rep_t <= 0.f) {
            m->rep_t += 0.07f;
            return 1;
        }
    }
    return 0;
}

static void osk_type(OskRaceMenu *m, const OskRaceMenuInput *in, f32 dt) {
    size_t len = strlen(m->name);
    if (in->pressed & OSK_RM_BTN_RT) key_turn(m, 1);
    if (in->pressed & OSK_RM_BTN_LT) key_turn(m, KEY_PAGES - 1);
    const int up = fire(m, in, OSK_RM_BTN_UP, dt), down = fire(m, in, OSK_RM_BTN_DOWN, dt);
    if (up) m->key_r = (m->key_r + KEY_ROWS - 1) % KEY_ROWS;
    if (down) m->key_r = (m->key_r + 1) % KEY_ROWS;
    while (!key_row(m, m->key_r)[0]) m->key_r = (m->key_r + (up ? KEY_ROWS - 1 : 1)) % KEY_ROWS; /* rows a page leaves empty */
    const char *row = key_row(m, m->key_r);
    const u32 cols = key_count(row);
    if (m->key_c >= cols) m->key_c = cols - 1;
    if (fire(m, in, OSK_RM_BTN_LEFT, dt)) m->key_c = (m->key_c + cols - 1) % cols;
    if (fire(m, in, OSK_RM_BTN_RIGHT, dt)) m->key_c = (m->key_c + 1) % cols;
    u32 ch = 0;
    for (u32 k = 0; k <= m->key_c; k++) ch = osk_utf8_next(&row, row + strlen(row));
    if ((in->pressed & OSK_RM_BTN_TRIANGLE) || ((in->pressed & OSK_RM_BTN_CROSS) && ch == '\b')) {
        while (len && ((u8)m->name[--len] & 0xC0) == 0x80) {} /* the whole last character */
        m->name[len] = 0;
    } else if ((in->pressed & OSK_RM_BTN_START) || ((in->pressed & OSK_RM_BTN_CROSS) && ch == '\n')) {
        osk_racemenu_name_result(m, m->name);
    } else if (in->pressed & OSK_RM_BTN_CROSS) {
        char b[4];
        const u32 n = osk_utf8_put(b, ch);
        if (len + n <= NAME_MAX_CHARS) memcpy(m->name + len, b, n), m->name[len + n] = 0;
    } else if (in->pressed & OSK_RM_BTN_CIRCLE) {
        osk_racemenu_name_result(m, NULL);
    }
}

void osk_racemenu_update(OskRaceMenu *m, const OskRaceMenuInput *in, f32 dt) {
    if (m->state == OSK_RM_CLOSED || m->state == OSK_RM_DONE) return;
    if (in->pressed || in->held) m->cache_valid = 0;
    if (m->state == OSK_RM_NAME) {
        if (m->osk_on) osk_type(m, in, dt);
        return;
    }
    if (m->state == OSK_RM_CONFIRM) {
        if (in->pressed & (OSK_RM_BTN_LEFT | OSK_RM_BTN_RIGHT | OSK_RM_BTN_UP | OSK_RM_BTN_DOWN)) m->confirm_sel ^= 1u;
        if (in->pressed & OSK_RM_BTN_CROSS) {
            if (m->confirm_sel == 0) {
                m->state = OSK_RM_NAME;
                memcpy(m->name, m->look.name, sizeof m->name);
                m->ime_req = 1;
            } else {
                m->state = OSK_RM_EDIT;
            }
        }
        if (in->pressed & OSK_RM_BTN_CIRCLE) m->state = OSK_RM_EDIT;
        return;
    }
    /* EDIT */
    if (in->pressed & OSK_RM_BTN_LT) {
        m->cat = m->cat ? m->cat - 1 : 0;
        m->cam_zoom_manual = 0;
    }
    if (in->pressed & OSK_RM_BTN_RT) {
        m->cat = m->cat + 1 < OSK_RM_CAT_COUNT ? m->cat + 1 : m->cat;
        m->cam_zoom_manual = 0;
    }
    /* RaceSexCamera zoom/orbit parity: Triangle toggles closeup, right stick orbits yaw/pitch or zooms */
    if (in->pressed & OSK_RM_BTN_TRIANGLE) {
        m->cam_zoom_manual = 1;
        m->cam_zoom_target = m->cam_zoom_target > 0.5f ? 0.0f : 1.0f;
    }
    if (!m->cam_zoom_manual) {
        m->cam_zoom_target = (m->cat == OSK_CG_CAT_RACE || m->cat == OSK_CG_CAT_BODY) ? 0.0f : 1.0f;
    }
    if (fabsf(in->rx) > 0.12f) m->cam.yaw += in->rx * 2.2f * dt;
    if (fabsf(in->ry) > 0.12f) {
        m->cam.pitch += in->ry * 1.4f * dt;
        if (m->cam.pitch < -0.55f) m->cam.pitch = -0.55f;
        if (m->cam.pitch > 0.55f) m->cam.pitch = 0.55f;
    }
    {
        const f32 k = dt > 0.0f ? (dt * 6.0f > 1.0f ? 1.0f : dt * 6.0f) : 1.0f;
        m->cam.zoom += (m->cam_zoom_target - m->cam.zoom) * k;
        m->cam.distance = 165.0f + (58.0f - 165.0f) * m->cam.zoom;
        m->cam.target_z = 76.0f + (116.0f - 76.0f) * m->cam.zoom;
    }
    if (in->pressed & (OSK_RM_BTN_SQUARE | OSK_RM_BTN_START)) {
        m->state = OSK_RM_CONFIRM;
        m->confirm_sel = 0;
        return;
    }
    if ((in->pressed & OSK_RM_BTN_CIRCLE) && m->cat != OSK_CG_CAT_RACE) m->cat = OSK_CG_CAT_RACE;
    u32 n = rows_of(m, m->cat);
    u32 *row = &m->row[m->cat];
    if (*row >= n) *row = n ? n - 1 : 0;
    if (m->cat == OSK_CG_CAT_RACE) {
        u32 r = *row;
        if (fire(m, in, OSK_RM_BTN_UP, dt) && r > 0) r--;
        if (fire(m, in, OSK_RM_BTN_DOWN, dt) && r + 1 < n) r++;
        if (r != *row) {
            *row = r;
            osk_cg_look_default(&m->look, r, m->look.female); /* the game resets the face on a race change */
            m->dirty = 1;
        }
        return;
    }
    if (fire(m, in, OSK_RM_BTN_UP, dt) && *row > 0) (*row)--;
    if (fire(m, in, OSK_RM_BTN_DOWN, dt) && *row + 1 < n) (*row)++;
    u8 sl[32];
    if (!sliders(m, m->cat, sl)) return;
    u32 s = sl[*row];
    OskCgSlider si;
    osk_cg_slider_info(&m->look, s, &si);
    int d = 0;
    if (fire(m, in, OSK_RM_BTN_LEFT, dt)) d = -si.step;
    if (fire(m, in, OSK_RM_BTN_RIGHT, dt)) d = si.step;
    if (d && osk_cg_look_set(&m->look, s, m->look.v[s] + d)) m->dirty = 1;
    if (s == OSK_CG_S_SEX || s == OSK_CG_S_PRESETS) {
        int r = osk_cg_race_find(m->look.race);
        if (r >= 0) m->row[OSK_CG_CAT_RACE] = (u32)r;
    }
}

/* ------------------------------------------------------------------ layout */
static void slot_name(char *buf, size_t n, const char *prefix, int k) {
    if (k < 0) snprintf(buf, n, "%s_t%d", prefix, 7 + k - (prefix[3] == 'w' ? 1 : 0));
    else if (k == 0) snprintf(buf, n, "%s_s", prefix);
    else snprintf(buf, n, "%s_b%d", prefix, k - 1);
}

static void upper(char *d, size_t n, const char *s) {
    size_t i = 0;
    for (; s[i] && i + 1 < n; i++) d[i] = (s[i] >= 'a' && s[i] <= 'z') ? (char)(s[i] - 32) : s[i];
    d[i] = 0;
}

static u32 alpha_rgba(f32 a) {
    if (a < 0.f) a = 0.f;
    if (a > 1.f) a = 1.f;
    return 0x00FFFFFFu | ((u32)(a * 255.f + 0.5f) << 24);
}

static void spr(OskRaceMenu *m, OskHudList *o, const char *name, f32 alpha) {
    const OskHudSprite *s = osk_hud_view_sprite(&m->v, name);
    if (s) osk_hud_view_sprite_at(&m->v, o, s, 0.f, 0.f, alpha_rgba(alpha));
}

/* Slot alpha recorded by the bake (aux[3]); 1 when the slot has no record. */
static f32 slot_alpha(OskRaceMenu *m, const char *name) {
    const OskHudSprite *s = osk_hud_view_sprite(&m->v, name);
    return s ? s->aux[3] : 1.f;
}

/* Button icon left of a text anchor, vertically centred on its box. */
static void icon_before(OskRaceMenu *m, OskHudList *o, const char *icon, const char *anchor) {
    const OskHudSprite *i = osk_hud_view_sprite(&m->v, icon), *a = osk_hud_view_sprite(&m->v, anchor);
    if (!i || !a) return;
    osk_hud_view_sprite_at(&m->v, o, i, a->x - i->w - 2.f - i->x, a->y + (a->aux[1] - i->h) * 0.5f - i->y, 0xFFFFFFFFu);
}

static void layout_categories(OskRaceMenu *m, OskHudList *o) {
    spr(m, o, "rm_cat_bar", 1.f);
    for (int k = -7; k <= 7; k++) {
        int c = (int)m->cat + k;
        if (c < 0 || c >= (int)OSK_RM_CAT_COUNT) continue;
        char sn[32], tn[40], label[48];
        slot_name(sn, sizeof sn, "rm_cat", k);
        snprintf(tn, sizeof tn, "text_%s", sn);
        f32 a = slot_alpha(m, sn);
        if (a <= 0.01f) continue;
        /* In Skyrim's racesex_menu.gfx, each CenteredList entry contains equip/arrow icons hidden by ActionScript
         * on category and race text lists (rm_cat_bar + L1/R1 hints frame the active category). */
        const char *raw_lbl = (c == (int)OSK_RM_CAT_FACIAL_HAIR) ? "Facial Hair" : osk_cg_label(OSK_CG_LABEL_CAT + (u32)c);
        upper(label, sizeof label, raw_lbl);
        osk_hud_view_anchor(&m->v, o, tn, 0, 1.f, 0, label);
    }
    icon_before(m, o, "btn_PS3_LB", "text_rm_hint_l");
    icon_before(m, o, "btn_PS3_RB", "text_rm_hint_r");
}

static void layout_races(OskRaceMenu *m, OskHudList *o) {
    spr(m, o, "rm_narrow_bg", 1.f);
    u32 n = osk_cg_race_count(), sel = m->row[OSK_CG_CAT_RACE];
    for (int k = -7; k <= 7; k++) {
        int r = (int)sel + k;
        if (r < 0 || r >= (int)n) continue;
        char sn[32], tn[40];
        slot_name(sn, sizeof sn, "rm_nar", k);
        snprintf(tn, sizeof tn, "text_%s", sn);
        f32 a = slot_alpha(m, sn);
        if (a <= 0.01f) continue;
        /* Do not draw rm_nar_* entry arrow sprites on every race row: rm_narrow_bg already carries the ornate
         * selection chevron at the centred row (Skyrim hides per-entry equip arrows on the race list). */
        osk_hud_view_anchor(&m->v, o, tn, 0, 1.f, 0, osk_cg_str(osk_cg_race((u32)r)->name));
    }
    const OskCgRace *r = osk_cg_race(sel);
    if (r) osk_hud_view_anchor(&m->v, o, "text_rm_desc", 0, 1.f, 1, osk_cg_str(r->desc));
}

static void layout_sliders(OskRaceMenu *m, OskHudList *o) {
    spr(m, o, "rm_wide_bg", 1.f);
    u8 sl[32];
    u32 n = sliders(m, m->cat, sl), sel = m->row[m->cat];
    const OskHudSprite *thumb = osk_hud_view_sprite(&m->v, "rm_thumb");
    for (int k = -6; k <= 6; k++) {
        int i = (int)sel + k;
        if (i < 0 || i >= (int)n) continue;
        char sn[32], tn[40];
        slot_name(sn, sizeof sn, "rm_wide", k);
        snprintf(tn, sizeof tn, "text_%s", sn);
        const OskHudSprite *slot = osk_hud_view_sprite(&m->v, sn);
        f32 a = slot ? slot->aux[3] : 1.f;
        if (a <= 0.01f) continue;
        spr(m, o, sn, a);
        u32 s = sl[i];
        osk_hud_view_anchor(&m->v, o, tn, 0, 1.f, 0, osk_cg_label(OSK_CG_LABEL_SLIDER + s));
        OskCgSlider si;
        osk_cg_slider_info(&m->look, s, &si);
        if (thumb && slot && slot->aux[1] > slot->aux[0] && si.max > si.min) {
            f32 t = (f32)(m->look.v[s] - si.min) / (f32)(si.max - si.min);
            f32 cx = slot->aux[0] + (slot->aux[1] - slot->aux[0]) * t;
            osk_hud_view_sprite_at(&m->v, o, thumb, cx - thumb->w * 0.5f - thumb->x, slot->aux[2] - thumb->h * 0.5f - thumb->y,
                                   alpha_rgba(a));
        }
    }
}

static void layout_bottom(OskRaceMenu *m, OskHudList *o) {
    spr(m, o, "rm_bottom_bar", 1.f);
    icon_before(m, o, "btn_PS3_X", "text_rm_btn_x");
    osk_hud_view_anchor(&m->v, o, "text_rm_btn_x", 0, 1.f, 0, osk_cg_label(OSK_CG_LABEL_DONE));
    /* ButtonsInstance places Back after Done's text (ButtonChange spacing) */
    const OskHudSprite *done = osk_hud_view_sprite(&m->v, "text_rm_btn_x"), *back = osk_hud_view_sprite(&m->v, "text_rm_btn_b");
    const OskHudSprite *bi = osk_hud_view_sprite(&m->v, "btn_PS3_B");
    if (!m->new_game && done && back && bi) {
        f32 x = done->x + osk_hud_view_text_width(&m->v, done->aux[2], osk_cg_label(OSK_CG_LABEL_DONE)) + 16.f;
        osk_hud_view_sprite_at(&m->v, o, bi, x - bi->x, back->y + (back->aux[1] - bi->h) * 0.5f - bi->y, 0xFFFFFFFFu);
        osk_hud_view_text(&m->v, o, back->aux[2], x + bi->w + 2.f, back->y, back->aux[0], 0, 0xFFFFFFFFu,
                          osk_cg_label(OSK_CG_LABEL_BACK));
    }
    osk_hud_view_anchor(&m->v, o, "text_rm_cap_name", 0, 1.f, 0, osk_cg_label(OSK_CG_LABEL_NAME));
    osk_hud_view_anchor(&m->v, o, "text_rm_cap_race", 0, 1.f, 0, osk_cg_label(OSK_CG_LABEL_RACE_CAPS));
    osk_hud_view_anchor(&m->v, o, "text_rm_name", 0, 1.f, 0, m->look.name);
    const OskCgRace *r = osk_cg_race(m->row[OSK_CG_CAT_RACE]);
    if (r) osk_hud_view_anchor(&m->v, o, "text_rm_race", 0, 1.f, 0, osk_cg_str(r->name));
}

static void layout_confirm(OskRaceMenu *m, OskHudList *o) {
    const f32 w = 440.f, h = 120.f, x = (960.f - w) * 0.5f, y = 200.f;
    osk_hud_rect(o, x, y, w, h, 0xE0000000u);
    osk_hud_rect(o, x, y, w, 1.f, 0x80FFFFFFu);
    osk_hud_rect(o, x, y + h - 1.f, w, 1.f, 0x80FFFFFFu);
    osk_hud_view_text(&m->v, o, 18.f, x, y + 22.f, w, 2, 0xFFFFFFFFu, osk_cg_label(OSK_CG_LABEL_FINISHED));
    const char *yes = osk_cg_label(OSK_CG_LABEL_YES), *no = osk_cg_label(OSK_CG_LABEL_NO);
    osk_hud_view_text(&m->v, o, 18.f, x, y + 70.f, w * 0.5f, 2, m->confirm_sel == 0 ? 0xFFFFFFFFu : 0xFF808080u, yes);
    osk_hud_view_text(&m->v, o, 18.f, x + w * 0.5f, y + 70.f, w * 0.5f, 2, m->confirm_sel == 1 ? 0xFFFFFFFFu : 0xFF808080u, no);
}

static void layout_name(OskRaceMenu *m, OskHudList *o) {
    const f32 w = 560.f, h = m->osk_on ? 300.f : 110.f, x = (960.f - w) * 0.5f, y = 140.f;
    osk_hud_rect(o, x, y, w, h, 0xE8000000u);
    osk_hud_rect(o, x, y, w, 1.f, 0x80FFFFFFu);
    osk_hud_rect(o, x, y + h - 1.f, w, 1.f, 0x80FFFFFFu);
    osk_hud_view_text(&m->v, o, 15.f, x, y + 12.f, w, 2, 0xFF999999u, osk_cg_label(OSK_CG_LABEL_NAME));
    char line[OSK_CG_NAME_LEN + 2];
    snprintf(line, sizeof line, "%s%s", m->name, m->osk_on ? "_" : "");
    osk_hud_rect(o, x + 60.f, y + 40.f, w - 120.f, 34.f, 0x60FFFFFFu);
    osk_hud_view_text(&m->v, o, 19.f, x + 60.f, y + 44.f, w - 120.f, 2, 0xFFFFFFFFu, line);
    if (!m->osk_on) return;
    for (u32 p = 1; p < KEY_PAGES && m->art; p++)
        if (osk_hud_view_has(&m->v, kKeys[p].need)) { /* more letters behind L and R */
            const OskHudSprite *lb = osk_hud_view_sprite(&m->v, "btn_PS3_LB"), *rb = osk_hud_view_sprite(&m->v, "btn_PS3_RB");
            if (lb) osk_hud_view_sprite_at(&m->v, o, lb, x + 28.f - lb->x, y + 242.f - lb->y, 0xFFFFFFFFu);
            if (rb) osk_hud_view_sprite_at(&m->v, o, rb, x + w - 28.f - rb->w - rb->x, y + 242.f - rb->y, 0xFFFFFFFFu);
            break;
        }
    for (u32 r = 0; r < KEY_ROWS; r++) {
        const char *row = key_row(m, r);
        const u32 cols = key_count(row);
        f32 cw = cols > 14 ? 520.f / (f32)cols : 36.f, rx = x + (w - cw * (f32)(r == KEY_ROWS - 1 ? 7 : cols)) * 0.5f;
        for (u32 c = 0; c < cols; c++) {
            const u32 k = osk_utf8_next(&row, row + strlen(row));
            char lab[8] = {0};
            f32 kw = (k == '\b' || k == '\n') ? cw * 2.f : cw, kx = rx + (f32)c * cw;
            if (k == '\n') kx += cw;
            if (k == '\b') snprintf(lab, sizeof lab, "DEL");
            else if (k == '\n') snprintf(lab, sizeof lab, "OK");
            else if (k == ' ') snprintf(lab, sizeof lab, "SPC");
            else osk_utf8_put(lab, k);
            int on = r == m->key_r && c == m->key_c;
            if (on) osk_hud_rect(o, kx + 2.f, y + 90.f + (f32)r * 38.f, kw - 4.f, 32.f, 0x80FFFFFFu);
            osk_hud_view_text(&m->v, o, 18.f, kx, y + 94.f + (f32)r * 38.f, kw, 2, on ? 0xFFFFFFFFu : 0xFFB9B9B9u, lab);
        }
    }
}

void osk_racemenu_build(OskRaceMenu *m, OskHudList *o) {
    u64 t0 = osk_time_us();
    if (m->state == OSK_RM_CLOSED || m->state == OSK_RM_DONE) {
        o->quad_count = o->rect_count = o->text_count = 0;
        return;
    }
    if (m->cache_valid) {
        o->quad_count = m->cache.quad_count;
        o->rect_count = m->cache.rect_count;
        o->text_count = m->cache.text_count;
        if (o->quad_count) memcpy(o->quads, m->cache.quads, o->quad_count * sizeof(o->quads[0]));
        if (o->rect_count) memcpy(o->rects, m->cache.rects, o->rect_count * sizeof(o->rects[0]));
        m->st.quads = o->quad_count;
        m->st.rects = o->rect_count;
        m->st.build_us = (u32)(osk_time_us() - t0);
        return;
    }
    o->quad_count = o->rect_count = o->text_count = 0;
    layout_categories(m, o);
    /* the app draws rects under the quads: the dialogs (rect boxes) replace the side panel */
    if (m->state == OSK_RM_EDIT) {
        if (m->cat == OSK_CG_CAT_RACE) layout_races(m, o);
        else layout_sliders(m, o);
    }
    layout_bottom(m, o);
    if (m->state == OSK_RM_CONFIRM) layout_confirm(m, o);
    if (m->state == OSK_RM_NAME) layout_name(m, o);
    m->cache.quad_count = o->quad_count;
    m->cache.rect_count = o->rect_count;
    m->cache.text_count = o->text_count;
    if (o->quad_count) memcpy(m->cache.quads, o->quads, o->quad_count * sizeof(o->quads[0]));
    if (o->rect_count) memcpy(m->cache.rects, o->rects, o->rect_count * sizeof(o->rects[0]));
    m->cache_valid = 1;
    m->st.quads = o->quad_count;
    m->st.rects = o->rect_count;
    m->st.build_us = (u32)(osk_time_us() - t0);
}
