/* Text is UTF-8 everywhere (the converters turn the game's own code pages into it). Portable C11, header only. */
#ifndef OSK_UTF8_H
#define OSK_UTF8_H

#include <osk/types.h>

/* The next character of `*s` (`end` = NULL: up to the NUL), and past it; 0 at the end. A byte that is no UTF-8 is taken as
 * the Western code page it would be in data converted by an older build; a character cut off by a buffer's end is dropped. */
static inline u32 osk_utf8_next(const char **s, const char *end) {
    static const u16 k_1252[32] = {0x20AC, 0x81, 0x201A, 0x192, 0x201E, 0x2026, 0x2020, 0x2021, 0x2C6, 0x2030, 0x160, 0x2039, 0x152, 0x8D, 0x17D, 0x8F,
                                   0x90, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x2DC, 0x2122, 0x161, 0x203A, 0x153, 0x9D, 0x17E, 0x178};
    const u8 *c = (const u8 *)*s;
    if ((end && *s >= end) || !*c) return 0;
    if (*c < 0x80) return ++*s, *c;
    const u32 n = *c >= 0xC2 && *c < 0xE0 ? 1 : (*c & 0xF0) == 0xE0 ? 2 : *c >= 0xF0 && *c < 0xF5 ? 3 : 0;
    u32 v = *c & (0x3Fu >> n), i = 1;
    while (n && i <= n && (!end || *s + i < end) && (c[i] & 0xC0) == 0x80) v = v << 6 | (c[i++] & 0x3F);
    if (n && i > n) return *s += i, v;
    const int lead = i > 1 || (*c >= 0xC3 && *c <= 0xC5) || *c == 0xD0 || *c == 0xD1; /* (an old conversion's last letter may be another) */
    if (n && lead && ((end && *s + i >= end) || !c[i])) return *s += i, 0;
    ++*s;
    return *c < 0xA0 ? k_1252[*c - 0x80] : *c;
}

static inline u32 osk_utf8_put(char *d, u32 c) { /* 1 to 4 bytes, no NUL */
    if (c < 0x80) return d[0] = (char)c, 1;
    if (c < 0x800) return d[0] = (char)(0xC0 | c >> 6), d[1] = (char)(0x80 | (c & 63)), 2;
    if (c < 0x10000) return d[0] = (char)(0xE0 | c >> 12), d[1] = (char)(0x80 | (c >> 6 & 63)), d[2] = (char)(0x80 | (c & 63)), 3;
    return d[0] = (char)(0xF0 | c >> 18), d[1] = (char)(0x80 | (c >> 12 & 63)), d[2] = (char)(0x80 | (c >> 6 & 63)), d[3] = (char)(0x80 | (c & 63)), 4;
}

/* Capital and small letters of the languages the game came in: Latin, Central European, Cyrillic. */
static inline u32 osk_upper(u32 c) {
    if ((c >= 'a' && c <= 'z') || (c >= 0xE0 && c <= 0xFE && c != 0xF7) || (c >= 0x430 && c <= 0x44F)) return c - 32;
    if (c == 0xFF) return 0x178;
    if (c == 0x131) return 'I';
    if ((c >= 0x100 && c <= 0x137) || (c >= 0x14A && c <= 0x177)) return c & ~1u;
    if ((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E)) return c - !(c & 1);
    return c >= 0x450 && c <= 0x45F ? c - 80 : c;
}
static inline u32 osk_lower(u32 c) {
    if ((c >= 'A' && c <= 'Z') || (c >= 0xC0 && c <= 0xDE && c != 0xD7) || (c >= 0x410 && c <= 0x42F)) return c + 32;
    if (c == 0x178) return 0xFF;
    if (c == 0x130) return 'i';
    if ((c >= 0x100 && c <= 0x137) || (c >= 0x14A && c <= 0x177)) return c | 1u;
    if ((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E)) return c + (c & 1);
    return c >= 0x400 && c <= 0x40F ? c + 80 : c;
}
/* Capitals of `s` in `d`, whole characters only. Returns the length in bytes. */
static inline u32 osk_utf8_upper(char *d, u32 cap, const char *s) {
    u32 n = 0, c;
    while (n + 4 < cap && (c = osk_utf8_next(&s, 0)) != 0) n += osk_utf8_put(d + n, osk_upper(c));
    if (cap) d[n] = 0;
    return n;
}

#endif
