/* engine/ui/name_keys: see name_keys.h */
#include "ui/name_keys.h"

#include <osk/utf8.h>
#include <stdio.h>
#include <string.h>

#include "ui/racemenu.h"

int osk_repeat_fire(OskRepeat *r, u32 pressed, u32 held, u32 btn, f32 dt) {
    if (pressed & btn) {
        r->btn = btn;
        r->t = 0.35f;
        return 1;
    }
    if ((held & btn) && r->btn == btn) {
        r->t -= dt;
        if (r->t <= 0.f) {
            r->t += 0.07f;
            return 1;
        }
    }
    return 0;
}

static const char *const kKeys[] = {"1234567890", "ABCDEFGHIJKLM", "NOPQRSTUVWXYZ", "abcdefghijklm", "nopqrstuvwxyz"};
static const char *const kCyr[] = {"1234567890", "АБВГДЕЁЖЗИЙ", "КЛМНОПРСТУФ", "ХЦЧШЩЪЫЬЭЮЯ", "абвгдеёжзий", "клмнопрстуф", "хцчшщъыьэюя"};
static u32 key_rows(const OskNameKeys *k) { return (u32)(k->cyr_on ? OSK_ARRAY_COUNT(kCyr) : OSK_ARRAY_COUNT(kKeys)) + 1u; }
static const char *key_row(const OskNameKeys *k, u32 r) { /* the last: what both have; \t changes the alphabet */
    return r + 1u == key_rows(k) ? (k->cyr ? "-' .\t\b\n" : "-' .\b\n") : k->cyr_on ? kCyr[r] : kKeys[r];
}
static u32 key_cols(const char *s) {
    u32 n = 0;
    while (*s) osk_utf8_next(&s), n++;
    return n;
}
static u32 key_at(const char *s, u32 c) {
    u32 k = 0;
    for (u32 i = 0; *s && i <= c; i++) k = osk_utf8_next(&s);
    return k;
}

void osk_name_keys_open(OskNameKeys *k, const OskHudView *v) {
    memset(k, 0, sizeof *k);
    k->on = 1;
    k->cyr = k->cyr_on = v && osk_hud_view_text_width(v, 18.f, "Ж") > 0.f;
}

int osk_name_keys_type(OskNameKeys *k, char *name, u32 max_bytes, u32 pressed, u32 held, f32 dt) {
    size_t len = strlen(name);
    const u32 rows = key_rows(k);
    if (osk_repeat_fire(&k->rep, pressed, held, OSK_RM_BTN_UP, dt)) k->r = (k->r + rows - 1) % rows;
    if (osk_repeat_fire(&k->rep, pressed, held, OSK_RM_BTN_DOWN, dt)) k->r = (k->r + 1) % rows;
    const char *row = key_row(k, k->r);
    const u32 cols = key_cols(row);
    if (k->c >= cols) k->c = cols - 1;
    if (osk_repeat_fire(&k->rep, pressed, held, OSK_RM_BTN_LEFT, dt)) k->c = (k->c + cols - 1) % cols;
    if (osk_repeat_fire(&k->rep, pressed, held, OSK_RM_BTN_RIGHT, dt)) k->c = (k->c + 1) % cols;
    const u32 ch = key_at(row, k->c);
    const int cross = (pressed & OSK_RM_BTN_CROSS) != 0;
    if ((pressed & OSK_RM_BTN_TRIANGLE) || (cross && ch == '\b')) {
        while (len && ((u8)name[--len] & 0xC0u) == 0x80u) {}
        name[len] = 0;
    } else if ((pressed & OSK_RM_BTN_START) || (cross && ch == '\n')) {
        return OSK_KEYS_OK;
    } else if (cross && ch == '\t') {
        k->cyr_on = !k->cyr_on;
        k->r = key_rows(k) - 1u; /* stays on this key */
    } else if (cross) {
        char b[4];
        const u32 n = osk_utf8_put(b, ch);
        if (len + n <= max_bytes) memcpy(name + len, b, n), name[len + n] = 0;
    } else if (pressed & OSK_RM_BTN_CIRCLE)
        return OSK_KEYS_BACK;
    return OSK_KEYS_BUSY;
}

void osk_name_keys_layout(const OskNameKeys *K, const OskHudView *v, OskHudList *o, const char *title, const char *name) {
    const f32 w = 560.f, h = K->on ? 110.f + 38.f * (f32)key_rows(K) : 110.f;
    const f32 x = (960.f - w) * 0.5f, y = K->on && K->cyr_on ? 100.f : 140.f;
    osk_hud_rect(o, x, y, w, h, 0xE8000000u);
    osk_hud_rect(o, x, y, w, 1.f, 0x80FFFFFFu);
    osk_hud_rect(o, x, y + h - 1.f, w, 1.f, 0x80FFFFFFu);
    osk_hud_view_text(v, o, 15.f, x, y + 12.f, w, 2, 0xFF999999u, title);
    char line[96];
    snprintf(line, sizeof line, "%s%s", name, K->on ? "_" : "");
    osk_hud_rect(o, x + 60.f, y + 40.f, w - 120.f, 34.f, 0x60FFFFFFu);
    osk_hud_view_text(v, o, 19.f, x + 60.f, y + 44.f, w - 120.f, 2, 0xFFFFFFFFu, line);
    if (!K->on) return;
    const u32 rows = key_rows(K);
    for (u32 r = 0; r < rows; r++) {
        const char *row = key_row(K, r);
        const u32 cols = key_cols(row);
        f32 cw = 36.f, rx = x + (w - cw * (f32)(r == rows - 1 ? cols + 1u : cols)) * 0.5f;
        for (u32 c = 0; c < cols; c++) {
            const u32 k = key_at(row, c);
            char lab[8];
            f32 kw = (k == '\b' || k == '\n') ? cw * 2.f : cw, kx = rx + (f32)c * cw;
            if (k == '\n') kx += cw;
            if (k == '\b') snprintf(lab, sizeof lab, "DEL");
            else if (k == '\n') snprintf(lab, sizeof lab, "OK");
            else if (k == ' ') snprintf(lab, sizeof lab, "SPC");
            else if (k == '\t') snprintf(lab, sizeof lab, K->cyr_on ? "ABC" : "АБВ");
            else lab[osk_utf8_put(lab, k)] = 0;
            int on = r == K->r && c == K->c;
            if (on) osk_hud_rect(o, kx + 2.f, y + 90.f + (f32)r * 38.f, kw - 4.f, 32.f, 0x80FFFFFFu);
            osk_hud_view_text(v, o, 18.f, kx, y + 94.f + (f32)r * 38.f, kw, 2, on ? 0xFFFFFFFFu : 0xFFB9B9B9u, lab);
        }
    }
}
