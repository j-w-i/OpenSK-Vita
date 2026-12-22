/* Save format: writer, validating reader, atomic file helpers. See save.h. Owner: U1. */
#include "save/save.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "platform/file.h"

#ifndef OSK_SAVE_GIT_HASH
#define OSK_SAVE_GIT_HASH 0u
#endif

u32 osk_save_build_hash(void) { return (u32)OSK_SAVE_GIT_HASH; }

/* ------------------------------------------------------------------ CRC32 (reflected, 0xEDB88320)
 * Slicing-by-8 (8 tables of 256): the same CRC as the byte-at-a-time table, about 4.5x faster. It was most of a save's
 * serialise time (0.85 ms of 1.3 ms on the Mac for 450 KB, every chunk and the header). Little-endian loads (Vita,
 * x86, arm64); big-endian hosts take the byte loop. */
static u32 g_crc_table[8][256];
static volatile int g_crc_ready;

static void crc_init(void) {
    for (u32 i = 0; i < 256; i++) {
        u32 c = i;
        for (int k = 0; k < 8; k++) c = (c & 1u) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        g_crc_table[0][i] = c;
    }
    for (int t = 1; t < 8; t++)
        for (u32 i = 0; i < 256; i++) g_crc_table[t][i] = (g_crc_table[t - 1][i] >> 8) ^ g_crc_table[0][g_crc_table[t - 1][i] & 0xFFu];
    g_crc_ready = 1; /* racing initialisers write identical values */
}

u32 osk_crc32(u32 crc, const void *data, size_t size) {
    if (!g_crc_ready) crc_init();
    const u8 *p = (const u8 *)data;
    const u32(*t)[256] = (const u32(*)[256])g_crc_table;
    crc = ~crc;
#if !defined(__BYTE_ORDER__) || __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    for (; size >= 8; p += 8, size -= 8) {
        u32 a, b;
        memcpy(&a, p, 4);
        memcpy(&b, p + 4, 4);
        a ^= crc;
        crc = t[7][a & 0xFFu] ^ t[6][(a >> 8) & 0xFFu] ^ t[5][(a >> 16) & 0xFFu] ^ t[4][a >> 24] ^ t[3][b & 0xFFu] ^
              t[2][(b >> 8) & 0xFFu] ^ t[1][(b >> 16) & 0xFFu] ^ t[0][b >> 24];
    }
#endif
    while (size--) crc = t[0][(crc ^ *p++) & 0xFFu] ^ (crc >> 8);
    return ~crc;
}

/* ------------------------------------------------------------------ writer */
static u64 pad4(u32 n) { return ((u64)n + (OSK_SAVE_ALIGN - 1)) & ~(u64)(OSK_SAVE_ALIGN - 1); } /* 64 bits: a file can say 0xFFFFFFFF */

void osk_save_writer_init(OskSaveWriter *w, void *buf, u32 cap) {
    memset(w, 0, sizeof *w);
    w->buf = (u8 *)buf;
    w->cap = cap;
    w->used = sizeof(OskSaveHeader);
    if (cap < sizeof(OskSaveHeader)) w->overflow = 1;
}

u8 *osk_save_begin(OskSaveWriter *w, u32 fourcc, u32 version, u32 *room) {
    if (room) *room = 0;
    if (w->overflow || w->open_at) { w->overflow = 1; return NULL; }
    if ((u64)w->used + sizeof(OskSaveChunk) > w->cap) { w->overflow = 1; return NULL; }
    OskSaveChunk c = {fourcc, version, 0, 0};
    memcpy(w->buf + w->used, &c, sizeof c);
    w->open_at = w->used;
    w->used += sizeof(OskSaveChunk);
    if (room) *room = w->cap - w->used;
    return w->buf + w->used;
}

void osk_save_end(OskSaveWriter *w, u32 size) {
    if (!w->open_at) { w->overflow = 1; return; }
    OskSaveChunk c;
    memcpy(&c, w->buf + w->open_at, sizeof c);
    w->open_at = 0;
    if (w->overflow || w->used + pad4(size) > w->cap) { w->overflow = 1; return; }
    u8 *payload = w->buf + w->used;
    memset(payload + size, 0, (size_t)(pad4(size) - size));
    c.size = size;
    c.crc = osk_crc32(osk_crc32(0, &c, 12), payload, size); /* fourcc, version, size + payload */
    memcpy(payload - sizeof c, &c, sizeof c);
    w->used += (u32)pad4(size);
    w->chunks++;
}

void osk_save_put(OskSaveWriter *w, u32 fourcc, u32 version, const void *data, u32 size) {
    u32 room = 0;
    u8 *p = osk_save_begin(w, fourcc, version, &room);
    if (!p || room < size) {
        if (p) w->open_at = 0;
        w->overflow = 1;
        return;
    }
    if (size) memcpy(p, data, size);
    osk_save_end(w, size);
}

const char *osk_save_name(const OskSaveHeader *h) {
    if (h->flags & OSK_SAVEF_PACKED_LABEL) { /* "place\0name\0" packed into the 48 bytes */
        const char *e = (const char *)memchr(h->label, 0, sizeof h->label);
        return e && e + 1 < h->label + sizeof h->label && memchr(e + 1, 0, (size_t)(h->label + sizeof h->label - (e + 1))) ? e + 1 : "";
    }
    return memchr(h->label, 0, 32) && memchr(h->label + 32, 0, sizeof h->label - 32) ? h->label + 32 : "";
}
/* the full level is in `reserved` (saves before: the low 8 bits in flags only) */
u32 osk_save_level(const OskSaveHeader *h) { return h->reserved ? h->reserved : h->flags >> 8 & 255u; }
u32 osk_save_race(const OskSaveHeader *h) { return h->flags >> 16 & 255u ? 0x13740u + (h->flags >> 16 & 255u) - 1u : 0; }

u32 osk_save_finish(OskSaveWriter *w, const OskSaveMeta *m) {
    if (w->overflow || w->open_at) return 0;
    OskSaveHeader h;
    memset(&h, 0, sizeof h);
    h.magic = OSK_SAVE_MAGIC;
    h.version = OSK_SAVE_VERSION;
    h.header_size = sizeof h;
    h.file_size = w->used;
    h.chunk_count = w->chunks;
    h.build_hash = osk_save_build_hash();
    h.timestamp = osk_savefs_now();
    if (m) {
        h.flags = m->flags;
        h.playtime_ms = m->playtime_ms;
        h.world_form = m->world_form;
        h.interior_cell = m->interior_cell;
        memcpy(h.pos, m->pos, sizeof h.pos);
        h.game_hour = m->game_hour;
        h.game_day = m->game_day;
        h.save_index = m->save_index;
        const char *place = m->label ? m->label : "", *name = m->name ? m->name : "";
        size_t lp = strlen(place), ln = strlen(name);
        if (lp > 31) lp = 31;
        if (ln > 15 && lp + 1 + ln + 1 <= sizeof h.label) { /* a long name: packed right after the place */
            memcpy(h.label, place, lp);
            memcpy(h.label + lp + 1, name, ln);
            h.flags |= OSK_SAVEF_PACKED_LABEL;
        } else if (ln > 15) { /* both long: the place gives way to the name (up to 31 characters of it) */
            if (ln > 31) ln = 31;
            size_t keep = sizeof h.label - 2 - ln;
            if (lp > keep) lp = keep;
            memcpy(h.label, place, lp);
            memcpy(h.label + lp + 1, name, ln);
            h.flags |= OSK_SAVEF_PACKED_LABEL;
        } else {
            snprintf(h.label, 32, "%s", place);
            snprintf(h.label + 32, sizeof h.label - 32, "%s", name);
        }
        h.flags |= (m->level > 255u ? 255u : m->level) << 8; /* older readers: capped */
        h.reserved = m->level;
        if (m->race >= 0x13740u && m->race < 0x13740u + 255u) h.flags |= (m->race - 0x13740u + 1u) << 16;
    }
    h.flags = (h.flags & 0x00FFFFFFu) | OSK_SAVE_REVISION << 24;
    h.header_crc = 0;
    h.header_crc = osk_crc32(0, &h, sizeof h);
    memcpy(w->buf, &h, sizeof h);
    return w->used;
}

/* ------------------------------------------------------------------ reader */
OskResult osk_save_check_header(const void *data, u32 size) {
    if (!data || size < sizeof(OskSaveHeader)) return OSK_ERR_FORMAT;
    OskSaveHeader h;
    memcpy(&h, data, sizeof h);
    if (h.magic != OSK_SAVE_MAGIC || h.header_size != sizeof h) return OSK_ERR_FORMAT;
    if (h.version != OSK_SAVE_VERSION) return OSK_ERR_UNSUPPORTED;
    u32 crc = h.header_crc;
    h.header_crc = 0;
    if (osk_crc32(0, &h, sizeof h) != crc) return OSK_ERR_FORMAT;
    if (h.file_size < sizeof h || (h.file_size & (OSK_SAVE_ALIGN - 1))) return OSK_ERR_FORMAT;
    if (h.flags >> 24 > OSK_SAVE_REVISION) return OSK_ERR_UNSUPPORTED;
    return OSK_OK;
}

OskResult osk_save_parse(const void *data, u32 size, OskSaveImage *out) {
    memset(out, 0, sizeof *out);
    OskResult r = osk_save_check_header(data, size);
    if (r != OSK_OK) return r;
    const u8 *b = (const u8 *)data;
    const OskSaveHeader *h = (const OskSaveHeader *)data;
    if (h->file_size > size) return OSK_ERR_FORMAT; /* truncated */
    u32 off = sizeof(OskSaveHeader);
    for (u32 i = 0; i < h->chunk_count; i++) {
        if ((u64)off + sizeof(OskSaveChunk) > h->file_size) return OSK_ERR_FORMAT;
        OskSaveChunk c;
        memcpy(&c, b + off, sizeof c);
        off += sizeof c;
        if (off + pad4(c.size) > h->file_size) return OSK_ERR_FORMAT;
        if (osk_crc32(osk_crc32(0, &c, 12), b + off, c.size) != c.crc) return OSK_ERR_FORMAT;
        for (u32 k = c.size; k < pad4(c.size); k++)
            if (b[off + k]) return OSK_ERR_FORMAT; /* padding must be zero: every byte of the file is checked */
        off += (u32)pad4(c.size);
    }
    if (off != h->file_size) return OSK_ERR_FORMAT;
    out->base = b;
    out->size = h->file_size;
    out->hdr = h;
    return OSK_OK;
}

const void *osk_save_find(const OskSaveImage *img, u32 fourcc, u32 *size, u32 *version) {
    if (!img || !img->hdr) return NULL;
    u32 off = sizeof(OskSaveHeader);
    for (u32 i = 0; i < img->hdr->chunk_count; i++) {
        OskSaveChunk c;
        memcpy(&c, img->base + off, sizeof c);
        off += sizeof c;
        if (c.fourcc == fourcc) {
            if (size) *size = c.size;
            if (version) *version = c.version;
            return img->base + off;
        }
        off += (u32)pad4(c.size);
    }
    return NULL;
}

/* ------------------------------------------------------------------ files */
/* Does `path` hold a whole save, as far as its header and size tell? */
static int header_ok(const char *path, OskSaveHeader *h, OskResult *why) {
    OskFile f;
    *why = osk_file_open(&f, path);
    if (*why != OSK_OK) return 0;
    const u64 sz = osk_file_size(&f);
    const s64 n = osk_file_read_at(&f, 0, h, sizeof *h);
    osk_file_close(&f);
    *why = n < 0 ? OSK_ERR_IO : n == (s64)sizeof *h ? osk_save_check_header(h, sizeof *h) : OSK_ERR_FORMAT;
    if (*why == OSK_OK && h->file_size != sz) *why = OSK_ERR_FORMAT; /* torn write */
    return *why == OSK_OK;
}

/* The power can go at any step: the new file is whole before the old one is touched, and at every moment one of dst, .tmp
 * and .bak (the order osk_save_read_file looks in) is a whole save. */
OskResult osk_save_replace_steps(const OskSaveFsOps *fs, const char *tmp, const char *dst) {
    char bak[512];
    if ((size_t)snprintf(bak, sizeof bak, "%s.bak", dst) >= sizeof bak) return OSK_ERR_GENERIC;
    const int had = fs->exists(dst);
    if (had) {
        OskSaveHeader h;
        OskResult why;
        if (!header_ok(dst, &h, &why) && fs->exists(bak)) { /* a damaged save: the .bak beside it is the better one, keep it */
            if (fs->remove(dst) != OSK_OK) return OSK_ERR_IO;
        } else {
            if (fs->exists(bak) && fs->remove(bak) != OSK_OK) return OSK_ERR_IO;
            if (fs->rename_file(dst, bak) != OSK_OK) return OSK_ERR_IO;
        }
    }
    if (fs->rename_file(tmp, dst) != OSK_OK) {
        if (had && fs->exists(bak)) fs->rename_file(bak, dst); /* put the old save back */
        return OSK_ERR_IO;
    }
    if (fs->exists(bak)) fs->remove(bak);
    return OSK_OK;
}

/* Is the file what was to be written? (a card that takes writes and keeps something else) */
static OskResult written_ok(const char *path, const void *data, u32 size) {
    OskFile f;
    if (osk_file_open(&f, path) != OSK_OK) return OSK_ERR_IO;
    const u64 fsz = osk_file_size(&f);
    OskResult r = fsz == size ? OSK_OK : OSK_ERR_IO;
    if (r != OSK_OK) OSK_LOGE("save: %s is %llu bytes, expected %u", path, (unsigned long long)fsz, (unsigned)size);
    const u32 cap = 64u << 10;
    u8 *b = r == OSK_OK ? (u8 *)malloc(cap) : NULL; /* (no memory: the size has to do) */
    for (u32 at = 0; b && at < size;) {
        const u32 k = size - at < cap ? size - at : cap;
        if (osk_file_read_at(&f, at, b, k) != (s64)k || memcmp(b, (const u8 *)data + at, k)) {
            OSK_LOGE("save: %s differs from what was written near byte %u", path, (unsigned)at);
            r = OSK_ERR_IO;
            break;
        }
        at += k;
    }
    free(b);
    osk_file_close(&f);
    return r;
}

OskResult osk_save_write_file(const char *path, const void *data, u32 size) {
    char tmp[512];
    if ((size_t)snprintf(tmp, sizeof tmp, "%s.tmp", path) >= sizeof tmp) return OSK_ERR_GENERIC;
    OskResult r = OSK_ERR_IO;
    for (int attempt = 0; attempt < 2 && r != OSK_OK; attempt++) { /* again: the Vita slept meanwhile, and its handle went stale */
        r = osk_savefs_write(tmp, data, size);
        if (r == OSK_OK) r = written_ok(tmp, data, size);
        if (r == OSK_ERR_NOMEM) break; /* no room on the card */
    }
    if (r != OSK_OK) {
        osk_savefs_remove(tmp);
        OSK_LOGE("save: write %s failed (%d)%s", tmp, (int)r, r == OSK_ERR_NOMEM ? ": the storage is full" : "");
        return r;
    }
    r = osk_savefs_replace(tmp, path);
    if (r != OSK_OK) OSK_LOGE("save: rename %s -> %s failed", tmp, path);
    return r;
}

static s64 read_one(const char *path, void *buf, u32 cap) {
    OskFile f;
    OskResult o = osk_file_open(&f, path);
    if (o != OSK_OK) return o == OSK_ERR_NOT_FOUND ? OSK_ERR_NOT_FOUND : OSK_ERR_IO;
    u64 sz = osk_file_size(&f);
    if (sz > cap || sz < sizeof(OskSaveHeader)) {
        osk_file_close(&f);
        return sz > cap ? OSK_ERR_NOMEM : OSK_ERR_FORMAT;
    }
    s64 n = OSK_ERR_IO;
    for (int attempt = 0; attempt < 3 && n < 0; attempt++) n = osk_file_read_at(&f, 0, buf, (size_t)sz); /* a card that hiccups */
    osk_file_close(&f);
    if (n != (s64)sz) return OSK_ERR_IO;
    OskSaveImage img;
    OskResult r = osk_save_parse(buf, (u32)sz, &img);
    return r == OSK_OK ? (s64)img.size : (s64)r;
}

/* What an interrupted save leaves beside `path`, newest first. */
static const char *const kBeside[] = {".tmp", ".bak"};

s64 osk_save_read_file(const char *path, void *buf, u32 cap) {
    s64 n = read_one(path, buf, cap);
    if (n >= 0 || n == OSK_ERR_NOMEM) return n;
    for (u32 i = 0; i < 2; i++) {
        char other[512];
        if ((size_t)snprintf(other, sizeof other, "%s%s", path, kBeside[i]) >= sizeof other) break;
        const s64 b = read_one(other, buf, cap);
        if (b < 0) continue;
        OSK_LOGW("save: %s unreadable (%d), recovered from %s", path, (int)n, kBeside[i]);
        return b;
    }
    return n;
}

u64 osk_save_file_size(const char *path) {
    u64 most = 0;
    for (u32 i = 0; i < 3; i++) {
        char p[512];
        OskFile f;
        if ((size_t)snprintf(p, sizeof p, "%s%s", path, i ? kBeside[i - 1] : "") >= sizeof p || osk_file_open(&f, p) != OSK_OK) continue;
        if (osk_file_size(&f) > most) most = osk_file_size(&f);
        osk_file_close(&f);
    }
    return most;
}

OskResult osk_save_read_header(const char *path, OskSaveHeader *out) {
    OskResult first = OSK_ERR_NOT_FOUND;
    for (u32 i = 0; i < 3; i++) {
        char p[512];
        OskResult r;
        if ((size_t)snprintf(p, sizeof p, "%s%s", path, i ? kBeside[i - 1] : "") >= sizeof p) break;
        if (header_ok(p, out, &r)) return OSK_OK;
        if (first == OSK_ERR_NOT_FOUND) first = r;
    }
    return first;
}

OskResult osk_save_remove_file(const char *path) {
    char other[512];
    snprintf(other, sizeof other, "%s.bak", path);
    osk_savefs_remove(other);
    snprintf(other, sizeof other, "%s.tmp", path);
    osk_savefs_remove(other);
    return osk_savefs_remove(path);
}

/* ------------------------------------------------------------------ thumbnails (THMB) */
u32 osk_save_thumb_byte_size(u16 width, u16 height, u16 format) {
    if (!width || !height) return 0;
    u32 bpp = format == OSK_SAVE_THUMB_FMT_RGB565 ? 2u : format == OSK_SAVE_THUMB_FMT_RGB888 ? 3u : 0u;
    if (!bpp) return 0;
    const u64 n = (u64)width * height * bpp;
    return n <= 0x7FFFFFFFu ? (u32)n : 0u;
}

u32 osk_save_thumb_downsample_rgba(const u8 *src_rgba, u32 src_w, u32 src_h, u32 src_stride,
                                   u16 dst_w, u16 dst_h, u16 format, void *dst_pixels) {
    if (!src_rgba || !dst_pixels || !src_w || !src_h || !dst_w || !dst_h) return 0;
    if (format != OSK_SAVE_THUMB_FMT_RGB565 && format != OSK_SAVE_THUMB_FMT_RGB888) return 0;
    if (!src_stride) src_stride = src_w * 4u;
    u16 *out16 = (u16 *)dst_pixels;
    u8 *out24 = (u8 *)dst_pixels;
    for (u32 y = 0; y < (u32)dst_h; y++) {
        u32 sy0 = (y * src_h) / (u32)dst_h;
        u32 sy1 = ((y + 1u) * src_h) / (u32)dst_h;
        if (sy1 <= sy0) sy1 = sy0 + 1u;
        if (sy1 > src_h) sy1 = src_h;
        for (u32 x = 0; x < (u32)dst_w; x++) {
            u32 sx0 = (x * src_w) / (u32)dst_w;
            u32 sx1 = ((x + 1u) * src_w) / (u32)dst_w;
            if (sx1 <= sx0) sx1 = sx0 + 1u;
            if (sx1 > src_w) sx1 = src_w;
            u32 r = 0, g = 0, b = 0, cnt = 0;
            for (u32 sy = sy0; sy < sy1; sy++) {
                const u8 *row = src_rgba + (size_t)sy * src_stride + (size_t)sx0 * 4u;
                for (u32 sx = sx0; sx < sx1; sx++, row += 4) {
                    r += row[0];
                    g += row[1];
                    b += row[2];
                    cnt++;
                }
            }
            if (cnt) { r /= cnt; g /= cnt; b /= cnt; }
            if (format == OSK_SAVE_THUMB_FMT_RGB565) {
                *out16++ = (u16)(((r & 0xF8u) << 8) | ((g & 0xFCu) << 3) | (b >> 3));
            } else {
                *out24++ = (u8)r;
                *out24++ = (u8)g;
                *out24++ = (u8)b;
            }
        }
    }
    return osk_save_thumb_byte_size(dst_w, dst_h, format);
}

int osk_save_thumb_to_rgba(const OskSaveThumbHeader *hdr, const void *pixels, u8 *dst_rgba, u32 dst_cap) {
    if (!hdr || !pixels || !dst_rgba || !hdr->width || !hdr->height) return 0;
    u32 n = (u32)hdr->width * (u32)hdr->height; /* 65535 x 65535 fits */
    if ((u64)n * 4u > dst_cap) return 0;
    if (hdr->format == OSK_SAVE_THUMB_FMT_RGB565) {
        const u16 *p = (const u16 *)pixels;
        for (u32 i = 0; i < n; i++) {
            u16 v = p[i];
            u32 r5 = (v >> 11) & 0x1Fu;
            u32 g6 = (v >> 5) & 0x3Fu;
            u32 b5 = v & 0x1Fu;
            dst_rgba[i * 4u + 0] = (u8)((r5 << 3) | (r5 >> 2));
            dst_rgba[i * 4u + 1] = (u8)((g6 << 2) | (g6 >> 4));
            dst_rgba[i * 4u + 2] = (u8)((b5 << 3) | (b5 >> 2));
            dst_rgba[i * 4u + 3] = 255u;
        }
        return 1;
    }
    if (hdr->format == OSK_SAVE_THUMB_FMT_RGB888) {
        const u8 *p = (const u8 *)pixels;
        for (u32 i = 0; i < n; i++) {
            dst_rgba[i * 4u + 0] = p[i * 3u + 0];
            dst_rgba[i * 4u + 1] = p[i * 3u + 1];
            dst_rgba[i * 4u + 2] = p[i * 3u + 2];
            dst_rgba[i * 4u + 3] = 255u;
        }
        return 1;
    }
    return 0;
}

void osk_save_put_thumb(OskSaveWriter *w, u16 width, u16 height, u16 format, const void *pixels) {
    u32 pbytes = osk_save_thumb_byte_size(width, height, format);
    if (!w || !pixels || !pbytes) return;
    u32 room = 0;
    u8 *dst = osk_save_begin(w, OSK_SAVE_CHUNK_THUMB, 1u, &room);
    if (!dst || room < sizeof(OskSaveThumbHeader) + pbytes) {
        if (dst) w->open_at = 0;
        w->overflow = 1;
        return;
    }
    OskSaveThumbHeader th = {width, height, format, 0};
    memcpy(dst, &th, sizeof th);
    memcpy(dst + sizeof th, pixels, pbytes);
    osk_save_end(w, (u32)sizeof th + pbytes);
}

int osk_save_read_thumb(const OskSaveImage *img, OskSaveThumbHeader *out_hdr,
                        const void **out_pixels, u32 *out_bytes) {
    u32 sz = 0, ver = 0;
    const u8 *p = (const u8 *)osk_save_find(img, OSK_SAVE_CHUNK_THUMB, &sz, &ver);
    if (!p || ver != 1u || sz < sizeof(OskSaveThumbHeader)) return 0;
    OskSaveThumbHeader th;
    memcpy(&th, p, sizeof th);
    u32 expected = osk_save_thumb_byte_size(th.width, th.height, th.format);
    if (!expected || sz < sizeof th + expected) return 0;
    if (out_hdr) *out_hdr = th;
    if (out_pixels) *out_pixels = p + sizeof th;
    if (out_bytes) *out_bytes = expected;
    return 1;
}

OskResult osk_save_read_file_thumb(const char *path, OskSaveThumbHeader *out_hdr,
                                   void *dst_pixels, u32 dst_cap, u32 *out_bytes) {
    if (!path || !out_hdr || !dst_pixels) return OSK_ERR_GENERIC;
    OskFile f;
    if (osk_file_open(&f, path) != OSK_OK) return OSK_ERR_NOT_FOUND;
    OskSaveHeader h;
    s64 n = osk_file_read_at(&f, 0, &h, sizeof h);
    if (n != (s64)sizeof h || osk_save_check_header(&h, sizeof h) != OSK_OK) {
        osk_file_close(&f);
        return OSK_ERR_FORMAT;
    }
    u32 off = sizeof(OskSaveHeader);
    for (u32 i = 0; i < h.chunk_count; i++) {
        if ((u64)off + sizeof(OskSaveChunk) > h.file_size) break;
        OskSaveChunk c;
        if (osk_file_read_at(&f, off, &c, sizeof c) != (s64)sizeof c) break;
        off += sizeof c;
        if (off + pad4(c.size) > h.file_size) break;
        if (c.fourcc == OSK_SAVE_CHUNK_THUMB && c.version == 1u && c.size >= sizeof(OskSaveThumbHeader)) {
            OskSaveThumbHeader th;
            if (osk_file_read_at(&f, off, &th, sizeof th) != (s64)sizeof th) {
                osk_file_close(&f);
                return OSK_ERR_IO;
            }
            u32 expected = osk_save_thumb_byte_size(th.width, th.height, th.format);
            if (!expected || c.size < sizeof th + expected) {
                osk_file_close(&f);
                return OSK_ERR_FORMAT;
            }
            if (expected > dst_cap) {
                osk_file_close(&f);
                return OSK_ERR_NOMEM;
            }
            if (osk_file_read_at(&f, off + sizeof th, dst_pixels, expected) != (s64)expected) {
                osk_file_close(&f);
                return OSK_ERR_IO;
            }
            u32 crc = osk_crc32(0, &c, 12);
            crc = osk_crc32(crc, &th, sizeof th);
            crc = osk_crc32(crc, dst_pixels, expected);
            osk_file_close(&f);
            if (c.size == sizeof th + expected && crc != c.crc) return OSK_ERR_FORMAT;
            *out_hdr = th;
            if (out_bytes) *out_bytes = expected;
            return OSK_OK;
        }
        off += (u32)pad4(c.size);
    }
    osk_file_close(&f);
    return OSK_ERR_NOT_FOUND;
}

/* ------------------------------------------------------------------ optional chunks: PHYS / WSTA / XDAT */
void osk_save_put_phys(OskSaveWriter *w, const OskSavePhysBody *bodies, u32 count) {
    if (!w || !count || !bodies) return;
    u32 bytes = (u32)sizeof(u32) + count * (u32)sizeof(OskSavePhysBody);
    u32 room = 0;
    u8 *dst = osk_save_begin(w, OSK_SAVE_CHUNK_PHYS, 1u, &room);
    if (!dst || room < bytes) {
        if (dst) w->open_at = 0;
        w->overflow = 1;
        return;
    }
    memcpy(dst, &count, sizeof count);
    memcpy(dst + sizeof count, bodies, count * sizeof(OskSavePhysBody));
    osk_save_end(w, bytes);
}

u32 osk_save_read_phys(const OskSaveImage *img, OskSavePhysBody *out, u32 cap) {
    u32 sz = 0, ver = 0;
    const u8 *p = (const u8 *)osk_save_find(img, OSK_SAVE_CHUNK_PHYS, &sz, &ver);
    if (!p || ver != 1u || sz < sizeof(u32)) return 0;
    u32 count = 0;
    memcpy(&count, p, sizeof count);
    u32 max_in_blob = (sz - (u32)sizeof(u32)) / (u32)sizeof(OskSavePhysBody);
    if (count > max_in_blob) count = max_in_blob;
    u32 n = out && cap ? (count < cap ? count : cap) : 0;
    if (n) memcpy(out, p + sizeof(u32), n * sizeof(OskSavePhysBody));
    return out && cap ? n : count;
}

void osk_save_put_wsta(OskSaveWriter *w, const OskSaveWorldState *ws,
                       const OskSaveDoorState *doors, u32 door_count,
                       const OskSaveAnimState *anims, u32 anim_count) {
    if (!w || !ws) return;
    OskSaveWorldState hdr = *ws;
    hdr.door_count = doors ? door_count : 0;
    hdr.anim_count = anims ? anim_count : 0;
    u32 dbytes = hdr.door_count * (u32)sizeof(OskSaveDoorState);
    u32 abytes = hdr.anim_count * (u32)sizeof(OskSaveAnimState);
    u32 total = (u32)sizeof hdr + dbytes + abytes;
    u32 room = 0;
    u8 *dst = osk_save_begin(w, OSK_SAVE_CHUNK_WSTA, 1u, &room);
    if (!dst || room < total) {
        if (dst) w->open_at = 0;
        w->overflow = 1;
        return;
    }
    memcpy(dst, &hdr, sizeof hdr);
    if (dbytes) memcpy(dst + sizeof hdr, doors, dbytes);
    if (abytes) memcpy(dst + sizeof hdr + dbytes, anims, abytes);
    osk_save_end(w, total);
}

int osk_save_read_wsta(const OskSaveImage *img, OskSaveWorldState *out_ws,
                       OskSaveDoorState *out_doors, u32 door_cap, u32 *out_door_count,
                       OskSaveAnimState *out_anims, u32 anim_cap, u32 *out_anim_count) {
    if (out_door_count) *out_door_count = 0;
    if (out_anim_count) *out_anim_count = 0;
    u32 sz = 0, ver = 0;
    const u8 *p = (const u8 *)osk_save_find(img, OSK_SAVE_CHUNK_WSTA, &sz, &ver);
    if (!p || ver != 1u || sz < sizeof(OskSaveWorldState)) return 0;
    OskSaveWorldState hdr;
    memcpy(&hdr, p, sizeof hdr);
    u64 dbytes = (u64)hdr.door_count * sizeof(OskSaveDoorState);
    u64 abytes = (u64)hdr.anim_count * sizeof(OskSaveAnimState);
    if ((u64)sizeof hdr + dbytes + abytes > sz) return 0;
    if (out_ws) *out_ws = hdr;
    u32 nd = hdr.door_count < door_cap ? hdr.door_count : door_cap;
    if (out_doors && nd) memcpy(out_doors, p + sizeof hdr, nd * sizeof(OskSaveDoorState));
    if (out_door_count) *out_door_count = out_doors ? nd : hdr.door_count;
    u32 na = hdr.anim_count < anim_cap ? hdr.anim_count : anim_cap;
    if (out_anims && na) memcpy(out_anims, p + sizeof hdr + dbytes, na * sizeof(OskSaveAnimState));
    if (out_anim_count) *out_anim_count = out_anims ? na : hdr.anim_count;
    return 1;
}

void osk_save_put_xdat(OskSaveWriter *w, const OskSaveExtraData *items, u32 count) {
    if (!w || !count || !items) return;
    u32 bytes = (u32)sizeof(u32) + count * (u32)sizeof(OskSaveExtraData);
    u32 room = 0;
    u8 *dst = osk_save_begin(w, OSK_SAVE_CHUNK_XDAT, 1u, &room);
    if (!dst || room < bytes) {
        if (dst) w->open_at = 0;
        w->overflow = 1;
        return;
    }
    memcpy(dst, &count, sizeof count);
    memcpy(dst + sizeof count, items, count * sizeof(OskSaveExtraData));
    osk_save_end(w, bytes);
}

u32 osk_save_read_xdat(const OskSaveImage *img, OskSaveExtraData *out, u32 cap) {
    u32 sz = 0, ver = 0;
    const u8 *p = (const u8 *)osk_save_find(img, OSK_SAVE_CHUNK_XDAT, &sz, &ver);
    if (!p || ver != 1u || sz < sizeof(u32)) return 0;
    u32 count = 0;
    memcpy(&count, p, sizeof count);
    u32 max_in_blob = (sz - (u32)sizeof(u32)) / (u32)sizeof(OskSaveExtraData);
    if (count > max_in_blob) count = max_in_blob;
    u32 n = out && cap ? (count < cap ? count : cap) : 0;
    if (n) memcpy(out, p + sizeof(u32), n * sizeof(OskSaveExtraData));
    return out && cap ? n : count;
}
