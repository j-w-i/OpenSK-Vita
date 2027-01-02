/* Reading: the book lies open in 3D (ui_model.c), Skyrim's own page movie (book.swf) is drawn onto its two pages, and its
 * book menu (bookmenu.swf) has the bottom bar. A note is a single sheet. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <osk/bookpics.h>
#include <osk/hash.h>
#include "platform/file.h"
#include "core/letters.h"
#include "core/log.h"
#include "ui/ui_data.h"
#include "ui/ui_internal.h"
#include "ui/ui_model.h"
#include "ui/ui_swf_int.h"

#define W ui_swf
/* a page as the movie's units see it: its size, and where the text's corner is on it; a book's, a note's */
static const struct { f32 w, h, left, top; } k_page[2] = {{385, 515, 42, 16}, {495, 531, 28, 30}};
#define SHARP 0.834f   /* stage -> screen, about: the size its letters are picked for */
#define FADE 0.12f
#define TEXT_MAX (96u << 10)

static struct {
    u32 form, ref;   /* ref: it lies in the world, 0 = carried */
    int take, steal; /* the button */
    OskUiScreen back;
    OskRecUbok model;
    SwfSide s;
    f32 t, turned;   /* since it was opened; since a page was turned */
    char *text;      /* NULL: it is still to come from the card */
    f32 wait;
    u32 failed;
} B;
#define AGAIN 0.25f /* the card is away for a moment after a sleep, memory is short: what would not come in is asked for again */

/* ---- the pictures in the text: "<img src='img://Textures/Interface/Books/DBHand.png' width='230' height='230'>" ----
 * Each stands in it as a letter of its own (osk_letters_pictures), its lower edge on the line. bookpics.osk has them; one is read when
 * a page with it is looked at, and goes again when it was not seen for a while. */
#define PICS 64
#define PIC_TRIES 12u
#define PIC_IMAGE 0x4000 /* + its place in P.at: what the text calls its image */
static struct {
    OskFile f;
    int open;
    OskBookPic *dir;
    u32 ndir;
    struct { u32 pic; f32 w, h; } at[PICS]; /* every one in the text */
    u32 n, lost; /* lost: in the text, but not to be had */
    struct { u32 pic; int img; f32 seen, wait; u32 failed; } up[8]; /* on the GPU; img 0 = free, -1 = no good */
} P;
static int pic_letter(u32 code, OskLetterPic *out) {
    const u32 i = code - OSK_LETTERS_PICTURES;
    if (i >= P.n) return 0;
    memset(out, 0, sizeof *out);
    out->image = PIC_IMAGE + (int)i;
    out->w = P.at[i].w, out->h = P.at[i].h, out->y = -out->h;
    out->advance = out->w, out->rise = out->h, out->own = 1;
    out->u1 = out->v1 = 1;
    return 1;
}
static void pics_close(void) {
    for (u32 i = 0; i < OSK_ARRAY_COUNT(P.up); i++)
        if (P.up[i].img > 0) ui_swf_image_free(P.up[i].img);
    if (P.open) osk_file_close(&P.f);
    free(P.dir);
    memset(&P, 0, sizeof P);
    osk_letters_pictures(NULL);
}
static int pics_open(void) {
    if (P.open) return P.ndir != 0;
    OskBookPicsFile h;
    char path[300];
    snprintf(path, sizeof path, "%sbookpics.osk", ui_swf_root());
    if (osk_file_open(&P.f, path) != OSK_OK) return 0;
    P.open = 1;
    if (osk_file_read_at(&P.f, 0, &h, sizeof h) != (s64)sizeof h || h.magic != OSK_BOOKPICS_MAGIC || h.version != OSK_BOOKPICS_VERSION || !h.count ||
        h.count > OSK_BOOKPICS_MAX || h.size != osk_file_size(&P.f))
        return 0;
    const u32 bytes = h.count * (u32)sizeof *P.dir;
    if ((P.dir = malloc(bytes)) && osk_file_read_at(&P.f, sizeof h, P.dir, bytes) == (s64)bytes) P.ndir = h.count;
    osk_letters_pictures(pic_letter);
    return P.ndir != 0;
}
static int pic_find(u64 key) {
    u32 lo = 0, hi = P.ndir;
    while (lo < hi) {
        const u32 m = (lo + hi) / 2u;
        if (P.dir[m].key < key) lo = m + 1u;
        else hi = m;
    }
    return lo < P.ndir && P.dir[lo].key == key ? (int)lo : -1;
}
/* The GPU's image of the `i`th of the text; the first call asks for it, pics_tick brings it. */
static int pic_image(u32 i) {
    int slot = 0;
    for (u32 k = 0; k < OSK_ARRAY_COUNT(P.up); k++) {
        if (P.up[k].img && P.up[k].pic == P.at[i].pic) return P.up[k].seen = B.t, P.up[k].img;
        if (P.up[slot].img && (!P.up[k].img || P.up[k].seen < P.up[slot].seen)) slot = (int)k;
    }
    if (P.up[slot].img && P.up[slot].seen >= B.t) return 0; /* (a spread has fewer) */
    if (P.up[slot].img > 0) ui_swf_image_free(P.up[slot].img);
    P.up[slot].pic = P.at[i].pic, P.up[slot].img = -2, P.up[slot].seen = B.t;
    P.up[slot].wait = 0, P.up[slot].failed = 0;
    return 0;
}
static void pics_tick(f32 dt) {
    for (u32 k = 0; k < OSK_ARRAY_COUNT(P.up); k++) {
        if (P.up[k].img != -2 || (P.up[k].wait -= dt) > 0) continue;
        const OskBookPic *e = &P.dir[P.up[k].pic];
        const u32 bytes = (u32)e->w * e->h;
        u8 *px = e->w <= OSK_BOOKPIC_SIDE && e->h <= OSK_BOOKPIC_SIDE ? malloc(bytes) : NULL;
        const SwfImage im = {e->w, e->h, 2, px};
        P.up[k].img = px && osk_file_read_at(&P.f, e->off, px, bytes) == (s64)bytes ? ui_swf_image(&im) : -1;
        if (P.up[k].img <= 0) {
            P.up[k].img = ++P.up[k].failed < PIC_TRIES ? -2 : -1, P.up[k].wait = AGAIN;
            ui_swf_room();
            OSK_LOGW("book: picture %u would not come in%s", (unsigned)P.up[k].pic, P.up[k].img == -1 ? "" : ", trying again");
        }
        free(px);
    }
}
static int tag_attr(const char *tag, const char *end, const char *name, char *out, size_t cap) {
    const size_t nl = strlen(name);
    for (const char *c = tag; c + nl + 1 < end; c++) {
        if (strncasecmp(c, name, nl) || c[nl] != '=' || (c[-1] != ' ' && c[-1] != '\n')) continue;
        c += nl + 1;
        const char q = *c == '"' || *c == '\'' ? *c++ : 0;
        size_t n = 0;
        while (c < end && (q ? *c != '"' && *c != '\'' : *c != ' ') && n + 1 < cap) out[n++] = *c++; /* (one is closed with the other mark) */
        out[n] = 0;
        return 1;
    }
    return 0;
}
/* The letter for this picture, 0 = without the file or the picture. */
static u32 pic_code(const char *tag, const char *end) {
    char src[200], v[16];
    if (P.n == PICS || !tag_attr(tag + 1, end, "src", src, sizeof src) || !pics_open()) return 0;
    const int i = pic_find(osk_path_key(!strncasecmp(src, "img://", 6) ? src + 6 : src));
    if (i < 0) return 0;
    P.at[P.n].pic = (u32)i;
    P.at[P.n].w = tag_attr(tag + 1, end, "width", v, sizeof v) ? (f32)atof(v) : OSK_BOOKPIC_UNSIZED;
    P.at[P.n].h = tag_attr(tag + 1, end, "height", v, sizeof v) ? (f32)atof(v) : OSK_BOOKPIC_UNSIZED;
    return OSK_LETTERS_PICTURES + P.n++;
}

static char *page_text(const char *in, u32 n) {
    char *out = malloc(n * 2u + 16u), *o = out;
    if (!out) return NULL;
    for (const char *p = in; *p && (u32)(o - out) < n * 2u - 64u;) {
        if (!strncasecmp(p, "<img", 4)) {
            const char *end = strchr(p, '>'), *l = strstr(p, "_letter");
            if (!l) l = strstr(p, "_Letter");
            if (!end) break;
            const u32 c = pic_code(p, end);
            if (!c) P.lost++;
            if (c) *o++ = (char)(0xE0u | c >> 12), *o++ = (char)(0x80u | (c >> 6 & 63u)), *o++ = (char)(0x80u | (c & 63u));
            else if (l && l < end && l > p) o += snprintf(o, 48, "<font size='44'>%c</font>", l[-1]);
            p = end + 1;
        } else if (*p == '\r') p++;
        else *o++ = *p++;
    }
    *o = 0;
    return out;
}
static char *(*s_fill)(u32 form, u32 ref, const char *text);
void osk_ui_set_book_text(char *(*fn)(u32 form, u32 ref, const char *text)) { s_fill = fn; }
/* NULL = it cannot be read just now; "" = it has none (a blank book, a map that is drawn on its sheet): it opens all the same */
static char *text_of(u32 form, u32 ref) {
    OskRecBook r;
    const OskRecLookup *t = ui_tab("STRL");
    if (!t || !ui_row("BOOK", form, &r, sizeof r)) return NULL;
    if (!r.text) return calloc(1, 1);
    char *raw = malloc(TEXT_MAX), *out = NULL;
    if (raw && osk_rec_lookup_str(t, r.text, raw, TEXT_MAX)) {
        char *named = s_fill && strchr(raw, '<') ? s_fill(form, ref, raw) : NULL;
        out = page_text(named ? named : raw, (u32)strlen(named ? named : raw));
        free(named);
    }
    free(raw);
    return out;
}

static SwfVal nothing(void *user, SwfPlayer *p, const char *name, int argc, const SwfVal *argv) {
    (void)user, (void)p, (void)name, (void)argc, (void)argv;
    return swf_undef();
}
/* Its text onto its pages. Each of the two may fail for a moment, and is then asked for again for as long as the book is open. */
static void pages_open(f32 dt) {
    if (B.s.p || (B.wait -= dt) > 0) return;
    if (!B.text) B.text = text_of(B.form, B.ref);
    if (B.text && ui_swf_side_open(&B.s, "book", nothing)) {
        SwfVal a[2] = {swf_string(B.s.p, B.text), swf_bool(B.model.note)};
        swf_delegate(B.s.p, "SetBookText", 2, a);
        if (B.failed) OSK_LOGI("book: %08x has its text after %u tries", (unsigned)B.form, (unsigned)B.failed + 1u);
        return;
    }
    if (!B.failed++) OSK_LOGW("book: %08x: %s, trying again", (unsigned)B.form, B.text ? "no memory for its pages, or they cannot be read" : "its text cannot be read");
    B.wait = B.failed < 20u ? AGAIN : 1.f;
    ui_swf_room();
}
static void book_open(void) {
    SwfVal plat[2] = {swf_num(3), swf_bool(0)}, take[2] = {swf_bool(B.take), swf_bool(B.steal)};
    swfm_call("InitExtensions", 0, NULL);
    swfm_call("SetPlatform", 2, plat);
    swf_delegate(W.p, "ShowTakeButton", 2, take);
    ui_swf_sound(B.model.note ? "ITMNoteOpen" : "ITMBookOpenSD");
    B.wait = 0;
    pages_open(0);
}
static void book_close(void) {
    ui_swf_side_close(&B.s);
    free(B.text);
    B.text = NULL;
    pics_close();
}
static void leave(void) {
    ui_swf_sound(B.model.note ? "ITMNoteClose" : "ITMBookCloseSD");
    if (B.back) ui_swf_inv_back();
    swfm_go(B.back);
}
static void turn_page(int by) {
    if (!B.s.p) return;
    SwfVal a = swf_num(B.model.note ? by : by * 2);
    if (!swf_tobool(B.s.p, swf_call(B.s.p, "BookMenu_mc.TurnPage", 1, &a))) return;
    B.turned = 0;
    ui_swf_sound(B.model.note ? "ITMNotePageTurn" : by > 0 ? "ITMBookPageTurnForwardSD" : "ITMBookPageTurnBackwardSD");
}
static void book_tick(f32 dt) {
    B.t += dt;
    B.turned += dt;
    pages_open(dt);
    if (B.s.p) swf_advance(B.s.p, dt);
    pics_tick(dt);
}
static int book_buttons(u32 pressed) {
    if (pressed & (OSK_BTN_CIRCLE | OSK_BTN_START)) leave();
    else if (pressed & OSK_BTN_CROSS && B.take) {
        if (W.ctx->take_book) W.ctx->take_book(B.ref);
        leave();
    } else if (pressed & (OSK_BTN_RIGHT | OSK_BTN_R)) turn_page(1);
    else if (pressed & (OSK_BTN_LEFT | OSK_BTN_L)) turn_page(-1);
    return 1;
}
static void book_request(const char *n, SwfVal id, int argc, const SwfVal *argv) { (void)n, (void)id, (void)argc, (void)argv; }

/* ---- its pages ---- */
static int s_right;
static f32 s_alpha;
static void on_page(void *user, const SwfQuad *q) {
    (void)user;
    SwfQuad o = *q;
    for (int k = 0; k < 4; k++) osk_ui_book_point(s_right, (q->x[k] / SHARP + k_page[B.model.note].left) / k_page[B.model.note].w, (q->y[k] / SHARP + k_page[B.model.note].top) / k_page[B.model.note].h, &o.x[k], &o.y[k]);
    o.axis = 0;
    o.rgba = (q->rgba & 0xFFFFFFu) | (u32)((f32)(q->rgba >> 24) * s_alpha) << 24;
    int img = ui_swf_quad_image(q, B.s.img, B.s.nimg);
    if (img >= PIC_IMAGE && (img = pic_image((u32)(img - PIC_IMAGE))) <= 0) return;
    ui_swf_quad(img, &o);
}
static void book_draw(void) {
    const float w = k_page[B.model.note].w * SHARP, h = k_page[B.model.note].h * SHARP, clip[4] = {-w, -h, w, h};
    if (!B.s.p || !osk_ui_book_shown()) return;
    s_alpha = B.turned < FADE ? B.turned / FADE : 1;
    const double at = swf_tonum(B.s.p, swf_path(B.s.p, "BookMenu_mc.iLeftPageNumber")) - swf_tonum(B.s.p, swf_path(B.s.p, "BookMenu_mc.iPageSetIndex"));
    for (int side = 0; side < (B.model.note ? 1 : 2); side++) {
        SwfVal a = swf_num(at + side);
        swf_call(B.s.p, "BookMenu_mc.ShowPageAtOffset", 1, &a);
        s_right = side;
        swf_draw_at(B.s.p, SHARP, 0, 0, clip, on_page, NULL);
    }
}
const SwfMenu swf_menu_book = {book_open, book_request, book_buttons, book_tick, book_close, book_draw};

void osk_ui_book_pose(OskUiBookPose *p) {
    p->model = B.model.model_key;
    p->note = B.model.note;
    p->journal = B.model.journal;
    p->opened = B.t;
}
int osk_ui_open_book(u32 form, u32 ref, int take, int steal) {
    OskRecBook r;
    if (!ui_row("BOOK", form, &r, sizeof r)) return 0;
    pics_close();
    free(B.text);
    B.text = text_of(form, ref);
    B.failed = 0;
    B.form = form;
    B.ref = ref;
    B.take = take;
    B.steal = steal;
    B.t = 0;
    B.turned = FADE;
    if (!ui_row("UBOK", form, &B.model, sizeof B.model)) B.model.model_key = osk_path_key("meshes/clutter/books/book02/character assets/book02.nif");
    B.back = osk_ui_screen() == OSK_UI_INVENTORY ? OSK_UI_INVENTORY : OSK_UI_NONE;
    if (B.back) {
        swfm_call("Menu_mc.SaveIndices", 0, NULL); /* the inventory's place in its lists */
        swfm_go(OSK_UI_BOOK);
    } else
        osk_ui_open(OSK_UI_BOOK);
    return 1;
}
const char *osk_ui_book_text(u32 *lost) {
    if (lost) *lost = P.lost;
    return B.text ? B.text : "";
}
int osk_ui_book_pages(int *at) { /* how many it has so far (they are laid out as he turns); *at: the left one */
    if (!B.s.p) return 0;
    if (at) *at = (int)swf_tonum(B.s.p, swf_path(B.s.p, "BookMenu_mc.iLeftPageNumber"));
    return (int)swf_tonum(B.s.p, swf_path(B.s.p, "BookMenu_mc.PageInfoA.length"));
}
