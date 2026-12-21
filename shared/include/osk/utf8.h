/* The game's text is UTF-8 everywhere (the converters turn the code pages of the localized games into it): reading it a
 * character at a time, and its upper and lower case for the languages Skyrim was sold in. */
#ifndef OSK_UTF8_H
#define OSK_UTF8_H

#include <osk/types.h>

/* The next character before `end`, moving *s past it; 0 at the end or at a NUL. Bytes that are not UTF-8 are passed over:
 * fixed-size fields can cut a name in the middle of a character. */
static inline u32 osk_utf8_next(const char **s, const char *end) {
    while (*s < end && **s) {
        const u8 *c = (const u8 *)*s;
        const u32 b = c[0], n = b < 0x80 ? 1 : b >= 0xC2 && b < 0xE0 ? 2 : (b & 0xF0) == 0xE0 ? 3 : b >= 0xF0 && b < 0xF5 ? 4 : 0;
        u32 v = n == 1 ? b : n ? b & (0x7Fu >> n) : 0, k = 1;
        for (; k < n && *s + k < end && (c[k] & 0xC0) == 0x80; k++) v = v << 6 | (c[k] & 63u);
        if (n && k == n) {
            *s += n;
            return v;
        }
        *s += k; /* a cut or stray piece */
    }
    return 0;
}

/* Bytes written to `out` (up to 4, no NUL). */
static inline u32 osk_utf8_put(char *out, u32 c) {
    u8 *o = (u8 *)out;
    if (c < 0x80) return o[0] = (u8)c, 1;
    if (c < 0x800) return o[0] = (u8)(0xC0 | c >> 6), o[1] = (u8)(0x80 | (c & 63)), 2;
    if (c < 0x10000) return o[0] = (u8)(0xE0 | c >> 12), o[1] = (u8)(0x80 | (c >> 6 & 63)), o[2] = (u8)(0x80 | (c & 63)), 3;
    return o[0] = (u8)(0xF0 | (c >> 18 & 7)), o[1] = (u8)(0x80 | (c >> 12 & 63)), o[2] = (u8)(0x80 | (c >> 6 & 63)), o[3] = (u8)(0x80 | (c & 63)), 4;
}

/* Latin (with the Polish and Czech letters) and Cyrillic; a character and its other case are equally long in UTF-8. */
static inline u32 osk_utf8_upper(u32 c) {
    if (c < 0x80) return c >= 'a' && c <= 'z' ? c - 32 : c;
    if (c >= 0xE0 && c <= 0xFE) return c == 0xF7 ? c : c - 32;
    if (c == 0xFF) return 0x178;
    if ((c >= 0x100 && c <= 0x12F) || (c >= 0x132 && c <= 0x137) || (c >= 0x14A && c <= 0x177)) return c & ~1u;
    if ((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E)) return c & 1 ? c : c - 1;
    if (c >= 0x430 && c <= 0x44F) return c - 32;
    if (c >= 0x450 && c <= 0x45F) return c - 80;
    return c;
}
static inline u32 osk_utf8_lower(u32 c) {
    if (c < 0x80) return c >= 'A' && c <= 'Z' ? c + 32 : c;
    if (c >= 0xC0 && c <= 0xDE) return c == 0xD7 ? c : c + 32;
    if (c == 0x178) return 0xFF;
    if ((c >= 0x100 && c <= 0x12F) || (c >= 0x132 && c <= 0x137) || (c >= 0x14A && c <= 0x177)) return c | 1u;
    if ((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E)) return c & 1 ? c + 1 : c;
    if (c >= 0x410 && c <= 0x42F) return c + 32;
    if (c >= 0x400 && c <= 0x40F) return c + 80;
    return c;
}

/* Kana, kanji and full-width forms: a line may break before any of them but closing punctuation. */
static inline int osk_utf8_wide(u32 c) { return c >= 0x2E80 && c <= 0xFFEF; }
static inline int osk_utf8_breaks_before(u32 c) {
    if (!osk_utf8_wide(c)) return 0;
    switch (c) {
    case 0x3001: case 0x3002: case 0x3005: case 0x300D: case 0x300F: case 0x3011: case 0x30FB: case 0x30FC:
    case 0xFF01: case 0xFF09: case 0xFF0C: case 0xFF0E: case 0xFF1A: case 0xFF1B: case 0xFF1F:
    case 0x3041: case 0x3043: case 0x3045: case 0x3047: case 0x3049: case 0x3063: case 0x3083: case 0x3085: case 0x3087:
    case 0x30A1: case 0x30A3: case 0x30A5: case 0x30A7: case 0x30A9: case 0x30C3: case 0x30E3: case 0x30E5: case 0x30E7:
        return 0;
    default:
        return 1;
    }
}

#endif
