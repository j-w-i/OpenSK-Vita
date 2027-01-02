/* See ui_swf.h. One movie at a time. It loads in slices while the blurred world is already on screen, its pictures go to
 * the GPU once and only the tables and scripts stay in memory. */
#include "core/letters.h"
#include "ui/ui_swf.h"

#include <math.h>
#include <osk/oswz.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "core/profile.h"
#include "platform/file.h"
#include "platform/thread.h"
#include "ui/ui_data.h"
#include "ui/ui_help.h"
#include "ui/ui_internal.h"
#include "ui/ui_swf_int.h"

#define MAX_IMAGES 12

SwfUi ui_swf;
#define W ui_swf

static const struct {
    OskUiScreen screen;
    const char *file;
    const SwfMenu *menu;
} k_menus[] = {
    {OSK_UI_INVENTORY, "inventorymenu", &swf_menu_inventory},
    {OSK_UI_TWEEN, "tweenmenu", &swf_menu_tween},
    {OSK_UI_PAUSE, "quest_journal", &swf_menu_journal},
    {OSK_UI_TITLE, "startmenu", &swf_menu_title},
    {OSK_UI_BARTER, "bartermenu", &swf_menu_barter},
    {OSK_UI_GIFT, "giftmenu", &swf_menu_gift},
    {OSK_UI_CONTAINER, "containermenu", &swf_menu_container},
    {OSK_UI_MAGIC, "magicmenu", &swf_menu_magic},
    {OSK_UI_TALK, "dialoguemenu", &swf_menu_talk},
    {OSK_UI_MAP, "map", &swf_menu_map},
    {OSK_UI_FAVORITES, "favoritesmenu", &swf_menu_favs},
    {OSK_UI_WAIT, "sleepwaitmenu", &swf_menu_wait},
    {OSK_UI_LOADING, "loadingmenu", &swf_menu_loading},
    {OSK_UI_TRAIN, "trainingmenu", &swf_menu_train},
    {OSK_UI_CRAFT, "craftingmenu", &swf_menu_craft},
    {OSK_UI_LOCK, "lockpickingmenu", &swf_menu_lock},
    {OSK_UI_BOOK, "bookmenu", &swf_menu_book},
    {OSK_UI_BOX, "messagebox", &swf_menu_box},
    {OSK_UI_TUTORIAL, "tutorialmenu", &swf_menu_help},
    {OSK_UI_SKILLS, "statsmenu", &swf_menu_skills},
    {OSK_UI_LEVELUP, "levelupmenu", &swf_menu_levelup},
};

typedef struct Movie {
    int cur; /* index into k_menus, -1 */
    OskFile f;
    OskThread *reader; /* the file comes in on a thread of its own: nothing waits for the card */
    atomic_int read;   /* 0 reading, 1 read, -1 failed */
    int reading;
    u8 *pak;           /* the reader's while it reads */
    u32 size, fetched; /* the movie; what the card gave of it */
    int img[MAX_IMAGES];
    u32 nimg;
    u64 t0;
    u32 worst_us, frames;
    int key_up[12];
    u32 nkey_up;
} Movie;

static struct {
    char root[200];
    OskUiSwfHost host;
    int ready;
    u8 missing[OSK_ARRAY_COUNT(k_menus)]; /* no such file */
    /* It is there and would not come in: the card is away for a moment after a sleep, memory is short. Tried again for a while,
     * then the built-in menu until it is closed; the next time from the beginning. (One such moment used to leave plain text for
     * the rest of the session: "after an hour or two map and inventory are just a bunch of text".) */
    u8 failed[OSK_ARRAY_COUNT(k_menus)], plain[OSK_ARRAY_COUNT(k_menus)];
    f32 wait[OSK_ARRAY_COUNT(k_menus)];
    int overlay; /* OSK_UI_TALK while a conversation's movie is wanted */
} L;
#define TRIES 12u /* a quarter of a second apart */
/* Two movies can be up: a message box over a menu. M and ui_swf are the one being run. */
static Movie s_movie[2] = {{.cur = -1}, {.cur = -1}};
static SwfUi s_other;
static int s_at, s_box_gone;
#define M (s_movie[s_at])
static void turn_to(int i) {
    if (i == s_at) return;
    SwfUi t = ui_swf;
    ui_swf = s_other;
    s_other = t;
    s_at = i;
}

/* A menu wants up to 2.8 MB in one piece, and what it is unpacked from besides. After hours of play there may be ten times that free and
 * no such piece (#275: from the third hour on every other menu was the built-in one), so a piece is held for them while none is open. */
#define SPARE (3400u << 10)
static void *volatile s_spare;
static void spare_hold(void) {
    if (!s_spare) s_spare = malloc(SPARE);
}
static void spare_give(void) {
    free(s_spare);
    s_spare = NULL;
}

static int menu_of(OskUiScreen s) {
    if (!L.ready) return -1;
    for (int i = 0; i < (int)OSK_ARRAY_COUNT(k_menus); i++)
        if (k_menus[i].screen == s && !L.missing[i] && !L.plain[i]) return i;
    return -1;
}

void osk_ui_swf_init(const char *root, const OskUiSwfHost *host) {
    L.host = *host;
    snprintf(L.root, sizeof L.root, "%s", root ? root : "ux0:data/opensk/");
    L.ready = 1;
    spare_hold();
    osk_ui_titles_prewarm();
}

/* A movie packed (osk/oswz.h) or as it is. 1 = open, 0 = there is none, -1 = there may be one, it cannot be opened just now. */
static int movie_open(OskFile *f, const char *dir, const char *name) {
    static const char *const k_ext[] = {"oswz", "oswf"};
    char path[300];
    int none = 0;
    for (u32 i = 0; i < OSK_ARRAY_COUNT(k_ext); i++) {
        snprintf(path, sizeof path, "%s%s.%s", dir, name, k_ext[i]);
        const OskResult r = osk_file_open(f, path);
        if (r == OSK_OK) return 1;
        if (r != OSK_ERR_NOT_FOUND) none = -1;
    }
    return none;
}
static u8 *movie_read(OskFile *f, u32 max, u32 *size, u32 *fetched) {
    const s64 len = osk_file_size(f);
    if (len < 128 || len > max) return NULL;
    u8 *in = malloc((size_t)len), *pak;
    if (!in) return NULL;
    for (u32 at = 0; at < (u32)len;) {
        const u32 n = (u32)len - at < 64u << 10 ? (u32)len - at : 64u << 10;
        if (osk_file_read_at(f, at, in + at, n) != (s64)n) { free(in); return NULL; }
        at += n;
    }
    *fetched = *size = (u32)len;
    const OskOswzHeader *h = (const OskOswzHeader *)(const void *)in;
    if (h->magic != OSK_OSWZ_MAGIC) return in;
    const int sound = h->raw_size >= 128 && h->raw_size <= max && h->packed_size == *size - sizeof *h;
    *size = h->raw_size;
    pak = sound ? malloc(*size) : NULL;
    if (pak && !osk_lz4_unpack(in + sizeof *h, h->packed_size, pak, *size)) {
        free(pak);
        pak = NULL;
    }
    free(in);
    return pak;
}
static int reader(void *arg) {
    Movie *m = arg;
    m->pak = movie_read(&m->f, 24u << 20, &m->size, &m->fetched);
    atomic_store(&m->read, m->pak ? 1 : -1);
    return 0;
}
static void end_read(void) {
    if (!M.reading) return;
    if (M.reader) osk_thread_join(M.reader);
    M.reader = NULL;
    M.reading = 0;
    osk_file_close(&M.f);
}

static void close_movie(void) {
    end_read();
    if (W.menu && W.menu->close) W.menu->close();
    if (W.p) {
        SwfStats st = swf_stats(W.p);
        OSK_LOGI("menu: %s closed: %u frames, slowest %.1f ms, heap %u KB, %u script errors", k_menus[M.cur].file, (unsigned)M.frames,
                 (double)M.worst_us / 1000.0, (unsigned)st.heap_kb, (unsigned)st.errors);
        swf_close(W.p);
    }
    for (u32 i = 0; i < M.nimg; i++) L.host.image_free(M.img[i]);
    free(M.pak);
    spare_hold();
    M.pak = NULL;
    M.nimg = M.nkey_up = 0;
    M.cur = -1;
    memset(&W, 0, sizeof W);
}

static SwfVal request(void *user, SwfPlayer *p, const char *name, int argc, const SwfVal *argv) {
    (void)user;
    W.p = p;
    if (!strcmp(name, "PlaySound")) {
        if (argc > 1 && L.host.sound) L.host.sound(swf_tostr(p, argv[1]));
        return swf_undef();
    }
    if (W.menu && W.menu->request) W.menu->request(name, argc > 0 ? argv[0] : swf_undef(), argc - 1, argv + 1);
    return swf_undef();
}

/* 1 = it is tried again in a moment, 0 = the built-in menu this time. */
static int came_not(int m, const char *why) {
    if (L.host.room) L.host.room();
    if (L.failed[m]++ < TRIES) {
        if (L.failed[m] == 1) OSK_LOGW("menu: %s: %s, trying again", k_menus[m].file, why);
        L.wait[m] = 0.25f;
        return 1;
    }
    OSK_LOGW("menu: %s: %s, built-in menu until it is closed", k_menus[m].file, why);
    L.failed[m] = 0, L.wait[m] = 0.f, L.plain[m] = 1;
    return 0;
}

/* 0 = it comes in, 1 = not yet, -1 = the built-in menu */
static int start(int m) {
    int r = movie_open(&M.f, L.root, k_menus[m].file);
    if (r <= 0) {
        const int there = movie_open(&M.f, "ux0:data/opensk/", k_menus[m].file);
        r = there ? there : r;
    }
    if (!r) {
        OSK_LOGI("menu: no %s.oswf, built-in menu", k_menus[m].file);
        L.missing[m] = 1;
        return -1;
    }
    if (r < 0) return came_not(m, "the file cannot be opened") ? 1 : -1;
    spare_give();
    M.cur = m;
    M.reading = 1;
    M.t0 = osk_time_us();
    M.frames = M.worst_us = 0;
    M.pak = NULL;
    atomic_store(&M.read, 0);
    if (!(M.reader = osk_thread_create("osk_menu_io", reader, &M, OSK_PRIO_LOW, OSK_CORE_ANY, 0))) reader(&M);
    return 0;
}

/* A movie's pictures go to the GPU; what is left of the file (its tables and scripts) stays. 0 = the file is no good. */
static int pictures(u8 **pak, u32 size, int *img, u32 *nimg) {
    const u32 *h = (const u32 *)(const void *)*pak;
    if (h[0] != 0x4657534Fu || h[19] != size || h[20] < 128 || h[20] > size || h[13] > MAX_IMAGES || h[14] + h[13] * 16u > h[20]) return 0;
    for (u32 i = 0; i < h[13]; i++) {
        const u32 *e = (const u32 *)(const void *)(*pak + h[14]) + i * 4;
        const u32 bytes = e[0] * e[1] * (e[2] == 0 ? 4u : 1u);
        if (e[3] > size || bytes > size - e[3]) return 0;
        SwfImage im = {e[0], e[1], e[2], *pak + e[3]};
        const int id = L.host.image(&im);
        if (id <= 0) return 0;
        img[(*nimg)++] = id;
    }
    u8 *code = realloc(*pak, h[20]);
    if (code) *pak = code;
    return 1;
}
static int (*s_letters_up)(const SwfImage *im);
static int letters_page(const void *px, u32 w, u32 h) {
    const SwfImage im = {w, h, 3, px};
    return s_letters_up(&im);
}
void osk_ui_letters_load(const char *root, int (*image)(const SwfImage *im)) {
    OskFile f;
    char path[300];
    snprintf(path, sizeof path, "%sletters.osk", root ? root : "");
    if (osk_letters_there() || osk_file_open(&f, path) != OSK_OK) return;
    const u64 size = osk_file_size(&f);
    u8 *b = size >= sizeof(OskLettersFile) && size <= 24u << 20 ? malloc((size_t)size) : NULL;
    const int whole = b && osk_file_read_at(&f, 0, b, (size_t)size) == (s64)size;
    osk_file_close(&f);
    s_letters_up = image;
    if (!whole || osk_letters_open(b, (u32)size, letters_page)) {
        OSK_LOGW("letters: %s is no good (%u bytes)", path, (unsigned)size);
        free(b);
        return;
    }
    const OskLettersFile *h = (const OskLettersFile *)(const void *)b;
    OSK_LOGI("letters: %u letters, %u pages, %u KB", (unsigned)h->count, (unsigned)h->page_count, (unsigned)((size - h->pages_off) >> 10));
    b = realloc(b, h->pages_off); /* the GPU has the rest */
    if (b) osk_letters_moved(b);
}
int ui_swf_side_open(SwfSide *s, const char *name, SwfExt ext) {
    OskFile f;
    u32 size, fetched;
    memset(s, 0, sizeof *s);
    if (!L.host.image || movie_open(&f, L.root, name) <= 0) return 0;
    s->pak = movie_read(&f, 4u << 20, &size, &fetched);
    osk_file_close(&f);
    if (s->pak && pictures(&s->pak, size, s->img, &s->nimg)) s->p = swf_open(s->pak, size, ext, NULL);
    if (!s->p) ui_swf_side_close(s);
    return s->p != NULL;
}
void ui_swf_side_close(SwfSide *s) {
    if (s->p) swf_close(s->p);
    for (u32 i = 0; i < s->nimg; i++) L.host.image_free(s->img[i]);
    free(s->pak);
    memset(s, 0, sizeof *s);
}

/* 1 = playing, 0 = still loading, -1 = the file is no good */
static int load(void) {
    if (W.p) return 1;
    if (M.reading) {
        if (!atomic_load(&M.read)) return 0;
        end_read();
    }
    if (!M.pak) return -1;
    u64 t1 = osk_time_us();
    if (!pictures(&M.pak, M.size, M.img, &M.nimg)) return -1;
    const u32 kept = ((const u32 *)(const void *)M.pak)[20];
    u64 t2 = osk_time_us();
    W.menu = k_menus[M.cur].menu;
    W.p = swf_open(M.pak, M.size, request, NULL);
    if (!W.p) return -1;
    W.menu->open();
    ui_help_menu(k_menus[M.cur].screen);
    OSK_LOGI("menu: %s %u KB (%u from the card, %u kept): shown after %.0f ms (pictures %.1f, scripts %.1f)", k_menus[M.cur].file,
             (unsigned)(M.size >> 10), (unsigned)(M.fetched >> 10), (unsigned)(kept >> 10), (double)(osk_time_us() - M.t0) / 1000.0, (double)(t2 - t1) / 1000.0, (double)(osk_time_us() - t2) / 1000.0);
    return 1;
}

static const struct { u32 button; int key; } k_keys[] = {
    {OSK_BTN_LEFT, 37}, {OSK_BTN_UP, 38}, {OSK_BTN_RIGHT, 39}, {OSK_BTN_DOWN, 40}, {OSK_BTN_CROSS, 13}, {OSK_BTN_CIRCLE, 9},
    {OSK_BTN_SQUARE, 98}, {OSK_BTN_TRIANGLE, 99}, {OSK_BTN_L, 101}, {OSK_BTN_R, 104},
};

int ui_swf_update(OskUiScreen s, const OskInput *in, u32 pressed, const OskUiContext *c, f32 dt, SwfResult *out) {
    memset(out, 0, sizeof *out);
    int m = menu_of(s);
    if (m != M.cur && M.cur >= 0) close_movie();
    if (m < 0) return 0;
    int r = 0;
    if (L.wait[m] > 0.f) L.wait[m] -= dt;
    else if (M.cur < 0) r = start(m);
    if (r < 0) return 0;
    if (M.cur >= 0) {
        W.ctx = c;
        W.in = in;
        r = load();
        if (r < 0) {
            close_movie();
            if (!came_not(m, "no memory for it, or the file cannot be read")) return 0;
            r = 0;
        } else if (r) L.failed[m] = 0;
    } else r = 0;
    if (r == 0) {
        if (pressed & OSK_BTN_CIRCLE) out->done = 1, out->to = OSK_UI_NONE;
        return 1;
    }
    u64 t0 = osk_time_us();
    W.out = out;
    for (u32 i = 0; i < M.nkey_up; i++) swf_key(W.p, M.key_up[i], 0);
    M.nkey_up = 0;
    if (!W.menu->buttons || !W.menu->buttons(pressed))
        for (u32 i = 0; i < OSK_ARRAY_COUNT(k_keys); i++)
            if (pressed & k_keys[i].button) {
                swf_key(W.p, k_keys[i].key, 1);
                M.key_up[M.nkey_up++] = k_keys[i].key;
            }
    if (W.menu->tick) W.menu->tick(dt);
    swf_advance(W.p, dt);
    W.out = NULL;
    u32 us = (u32)(osk_time_us() - t0);
    if (++M.frames > 2 && us > M.worst_us) M.worst_us = us;
    return 1;
}

/* what is on screen: a menu, else the movie over the game */
static OskUiScreen on_screen(void) {
    const OskUiScreen s = osk_ui_screen();
    return s == OSK_UI_NONE ? (OskUiScreen)L.overlay : s;
}
void osk_ui_swf_tick(void) {
    for (u32 i = 0; i < OSK_ARRAY_COUNT(k_menus); i++) /* closed: the next time from the beginning */
        if ((L.plain[i] || L.failed[i]) && k_menus[i].screen != on_screen() && (s_box_gone || s_movie[1].cur < 0)) L.plain[i] = L.failed[i] = 0, L.wait[i] = 0.f;
    if (M.cur >= 0 && on_screen() != k_menus[M.cur].screen) close_movie();
    static u32 calls;
    if (!s_spare && L.ready && s_movie[0].cur < 0 && s_movie[1].cur < 0 && ++calls % 64u == 0) spare_hold();
    if (s_movie[1].cur < 0 || !s_box_gone) return;
    turn_to(1);
    close_movie();
    turn_to(0);
}
int ui_swf_box(OskUiScreen wanted, const OskInput *in, u32 pressed, const OskUiContext *c, f32 dt) {
    SwfResult r;
    int shown = 0;
    s_box_gone = wanted == OSK_UI_NONE;
    if (!wanted && s_movie[1].cur < 0) return 0;
    turn_to(1);
    if (wanted) shown = ui_swf_update(wanted, in, wanted == OSK_UI_TUTORIAL ? pressed : pressed & ~(u32)OSK_BTN_CIRCLE, c, dt, &r);
    else close_movie();
    turn_to(0);
    return shown;
}

int osk_ui_swf_overlay(OskUiScreen s, int wanted, OskInput *in, const OskUiContext *ctx, f32 dt) {
    SwfResult r;
    if (osk_ui_screen() != OSK_UI_NONE || (!wanted && !L.overlay)) return 0;
    L.overlay = wanted || (M.cur >= 0 && W.p) ? s : OSK_UI_NONE;
    if (!L.overlay) return 0;
    if (!ui_swf_update(s, in, in->pressed, ctx, dt, &r)) { /* no movie */
        L.overlay = OSK_UI_NONE;
        return 0;
    }
    if (r.done) { /* wanted still: the next conversation came while the last one faded, and gets a movie of its own */
        close_movie();
        if (!wanted) L.overlay = OSK_UI_NONE;
        return 1;
    }
    const u32 used = OSK_BTN_UP | OSK_BTN_DOWN | OSK_BTN_LEFT | OSK_BTN_RIGHT | OSK_BTN_CROSS | OSK_BTN_CIRCLE;
    if (wanted && W.p) in->pressed &= ~used;
    return 1;
}

static int s_picture;
void osk_ui_swf_picture(int image) { s_picture = image; }
static void emit(void *user, const SwfQuad *q) {
    (void)user;
    if (q->img == SWF_PICTURE) {
        if (s_picture > 0) L.host.poly(s_picture, q);
        return;
    }
    if (q->img == SWF_SAVE_PICTURE) {
        if (ui_swf_save_shown() > 0) L.host.poly(ui_swf_save_shown(), q);
        return;
    }
    L.host.poly(ui_swf_quad_image(q, M.img, M.nimg), q);
}
int osk_ui_swf_draw(void) {
    const OskUiScreen s = on_screen();
    /* a screen opened (or switched to) after this frame's update: its movie starts next frame. Nothing until then, not a
       frame of the built-in menu. */
    if (M.cur < 0 || s != k_menus[M.cur].screen) return menu_of(s) >= 0;
    if (W.p && W.menu->draw) W.menu->draw();
    if (W.p) swf_draw(W.p, emit, NULL);
    if (W.p && W.menu->over) W.menu->over();
    return 1;
}
void osk_ui_swf_draw_box(void) {
    if (s_movie[1].cur < 0) return;
    turn_to(1);
    if (W.p) swf_draw(W.p, emit, NULL);
    turn_to(0);
}
int osk_ui_swf_has(OskUiScreen s) { return menu_of(s) >= 0; }
u32 osk_ui_swf_item(void) { return W.p ? W.item : 0; }

/* ---- helpers for the menus ---- */
const char *ui_swf_root(void) { return L.root; }
void ui_swf_sound(const char *name) {
    if (L.host.sound) L.host.sound(name);
}
void ui_swf_sound_loop(const char *name, int on) {
    if (L.host.sound_loop) L.host.sound_loop(name, on);
}
void ui_swf_item_sound(u32 form, int up) {
    if (L.host.item_sound) L.host.item_sound(form, up);
}
int ui_swf_image(const SwfImage *im) { return L.host.image(im); }
void ui_swf_room(void) {
    if (L.host.room) L.host.room();
}
void ui_swf_image_free(int id) { L.host.image_free(id); }
void ui_swf_quad(int img, const SwfQuad *q) { L.host.poly(img, q); }
void swfm_call(const char *path, int argc, const SwfVal *argv) { swf_call(W.p, path, argc, argv); }
SwfVal swfm_str(const char *s) { return swf_string(W.p, ui_say(s)); }
void swfm_setn(SwfVal o, const char *k, double n) { swf_set(W.p, o, k, swf_num(n)); }
void swfm_sets(SwfVal o, const char *k, const char *s) { swf_set(W.p, o, k, swf_string(W.p, ui_say(s))); }
void swfm_setb(SwfVal o, const char *k, int b) { swf_set(W.p, o, k, swf_bool(b)); }
double swfm_getn(const char *path) { return swf_tonum(W.p, swf_path(W.p, path)); }
void swfm_go(OskUiScreen to) {
    if (!W.out) return;
    W.out->done = 1;
    W.out->to = to;
}

void swfm_date(char *out, size_t n, f32 hour, u32 day) { /* "Sundas, 12:02 PM, 17th of Last Seed, 4E 201" */
    static const char *const wd[] = {"Sundas", "Morndas", "Tirdas", "Middas", "Turdas", "Fredas", "Loredas"};
    static const char *const mo[] = {"Morning Star", "Sun's Dawn", "First Seed", "Rain's Hand", "Second Seed", "Midyear",
                                     "Sun's Height", "Last Seed", "Hearthfire", "Frostfall", "Sun's Dusk", "Evening Star"};
    static const u8 len[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    u32 d = 17 + day, m = 7, y = 201;
    while (d > len[m]) {
        d -= len[m];
        if (++m == 12) m = 0, y++;
    }
    int mins = (int)(hour * 60.f + 0.001f), h = mins / 60 % 24, mi = mins % 60;
    const char *suf = d % 100 / 10 == 1 ? "th" : d % 10 == 1 ? "st" : d % 10 == 2 ? "nd" : d % 10 == 3 ? "rd" : "th";
    snprintf(out, n, "%s, %d:%02d %s, %u%s%s%s, 4E %u", ui_say(wd[day % 7]), h % 12 ? h % 12 : 12, mi, ui_say(h < 12 ? "AM" : "PM"), (unsigned)d, ui_say(suf), ui_say(" of "), ui_say(mo[m]),
             (unsigned)y);
}
