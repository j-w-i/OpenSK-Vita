/* Debug text overlay: embedded 5x7 bitmap font (adapted from the user's vita-pbr-demo), one RGBA8
 * atlas in CDRAM, glyph quads written into the per-frame ring and drawn in a single call at end_frame. */
#include <stdarg.h>
#include <stdio.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "gfx_internal.h"

#define ATLAS_W 128
#define ATLAS_H 64
#define CELL_W 6
#define CELL_H 8
#define GLYPH_W 5
#define GLYPH_H 7
#define TEXT_SCALE 2
#define MAX_TEXT_QUADS 3072 /* a letter with a shadow is three: the journal with a long entry and a full list takes some 2100 */

typedef struct TextVertex {
    float x, y, u, v;
    u32 color, add;
} TextVertex;

typedef struct Glyph {
    char c;
    const char *rows[GLYPH_H];
} Glyph;

static const Glyph k_glyphs[] = {
    { '0', { ".###.", "#...#", "#..##", "#.#.#", "##..#", "#...#", ".###." } },
    { '1', { "..#..", ".##..", "..#..", "..#..", "..#..", "..#..", ".###." } },
    { '2', { ".###.", "#...#", "....#", "...#.", "..#..", ".#...", "#####" } },
    { '3', { "####.", "....#", "....#", ".###.", "....#", "....#", "####." } },
    { '4', { "...#.", "..##.", ".#.#.", "#..#.", "#####", "...#.", "...#." } },
    { '5', { "#####", "#....", "####.", "....#", "....#", "#...#", ".###." } },
    { '6', { "..##.", ".#...", "#....", "####.", "#...#", "#...#", ".###." } },
    { '7', { "#####", "....#", "...#.", "..#..", ".#...", ".#...", ".#..." } },
    { '8', { ".###.", "#...#", "#...#", ".###.", "#...#", "#...#", ".###." } },
    { '9', { ".###.", "#...#", "#...#", ".####", "....#", "...#.", ".##.." } },
    { 'A', { ".###.", "#...#", "#...#", "#####", "#...#", "#...#", "#...#" } },
    { 'B', { "####.", "#...#", "#...#", "####.", "#...#", "#...#", "####." } },
    { 'C', { ".###.", "#...#", "#....", "#....", "#....", "#...#", ".###." } },
    { 'D', { "###..", "#..#.", "#...#", "#...#", "#...#", "#..#.", "###.." } },
    { 'E', { "#####", "#....", "#....", "####.", "#....", "#....", "#####" } },
    { 'F', { "#####", "#....", "#....", "####.", "#....", "#....", "#...." } },
    { 'G', { ".###.", "#...#", "#....", "#.###", "#...#", "#...#", ".####" } },
    { 'H', { "#...#", "#...#", "#...#", "#####", "#...#", "#...#", "#...#" } },
    { 'I', { ".###.", "..#..", "..#..", "..#..", "..#..", "..#..", ".###." } },
    { 'J', { "..###", "...#.", "...#.", "...#.", "...#.", "#..#.", ".##.." } },
    { 'K', { "#...#", "#..#.", "#.#..", "##...", "#.#..", "#..#.", "#...#" } },
    { 'L', { "#....", "#....", "#....", "#....", "#....", "#....", "#####" } },
    { 'M', { "#...#", "##.##", "#.#.#", "#.#.#", "#...#", "#...#", "#...#" } },
    { 'N', { "#...#", "#...#", "##..#", "#.#.#", "#..##", "#...#", "#...#" } },
    { 'O', { ".###.", "#...#", "#...#", "#...#", "#...#", "#...#", ".###." } },
    { 'P', { "####.", "#...#", "#...#", "####.", "#....", "#....", "#...." } },
    { 'Q', { ".###.", "#...#", "#...#", "#...#", "#.#.#", "#..#.", ".##.#" } },
    { 'R', { "####.", "#...#", "#...#", "####.", "#.#..", "#..#.", "#...#" } },
    { 'S', { ".####", "#....", "#....", ".###.", "....#", "....#", "####." } },
    { 'T', { "#####", "..#..", "..#..", "..#..", "..#..", "..#..", "..#.." } },
    { 'U', { "#...#", "#...#", "#...#", "#...#", "#...#", "#...#", ".###." } },
    { 'V', { "#...#", "#...#", "#...#", "#...#", "#...#", ".#.#.", "..#.." } },
    { 'W', { "#...#", "#...#", "#...#", "#.#.#", "#.#.#", "#.#.#", ".#.#." } },
    { 'X', { "#...#", "#...#", ".#.#.", "..#..", ".#.#.", "#...#", "#...#" } },
    { 'Y', { "#...#", "#...#", ".#.#.", "..#..", "..#..", "..#..", "..#.." } },
    { 'Z', { "#####", "....#", "...#.", "..#..", ".#...", "#....", "#####" } },
    { '.', { ".....", ".....", ".....", ".....", ".....", ".##..", ".##.." } },
    { ',', { ".....", ".....", ".....", ".....", ".##..", "..#..", ".#..." } },
    { ':', { ".....", ".##..", ".##..", ".....", ".##..", ".##..", "....." } },
    { '/', { "....#", "....#", "...#.", "..#..", ".#...", "#....", "#...." } },
    { '-', { ".....", ".....", ".....", ".###.", ".....", ".....", "....." } },
    { '+', { ".....", "..#..", "..#..", "#####", "..#..", "..#..", "....." } },
    { '%', { "##..#", "##..#", "...#.", "..#..", ".#...", "#..##", "#..##" } },
    { '(', { "...#.", "..#..", ".#...", ".#...", ".#...", "..#..", "...#." } },
    { ')', { ".#...", "..#..", "...#.", "...#.", "...#.", "..#..", ".#..." } },
    { '[', { ".###.", ".#...", ".#...", ".#...", ".#...", ".#...", ".###." } },
    { ']', { ".###.", "...#.", "...#.", "...#.", "...#.", "...#.", ".###." } },
    { '<', { "...#.", "..#..", ".#...", "#....", ".#...", "..#..", "...#." } },
    { '>', { ".#...", "..#..", "...#.", "....#", "...#.", "..#..", ".#..." } },
    { '=', { ".....", ".....", "#####", ".....", "#####", ".....", "....." } },
    { '!', { "..#..", "..#..", "..#..", "..#..", "..#..", ".....", "..#.." } },
    { '?', { ".###.", "#...#", "....#", "...#.", "..#..", ".....", "..#.." } },
    { '\'', { "..#..", "..#..", ".#...", ".....", ".....", ".....", "....." } },
    { '"', { ".#.#.", ".#.#.", ".....", ".....", ".....", ".....", "....." } },
    { '_', { ".....", ".....", ".....", ".....", ".....", ".....", "#####" } },
    { '|', { "..#..", "..#..", "..#..", "..#..", "..#..", "..#..", "..#.." } },
    { '*', { ".....", "..#..", "#.#.#", ".###.", "#.#.#", "..#..", "....." } },
    { '#', { ".#.#.", ".#.#.", "#####", ".#.#.", "#####", ".#.#.", ".#.#." } },
    { '^', { "..#..", ".#.#.", "#...#", ".....", ".....", ".....", "....." } },
    { '`', { ".....", "..#..", ".#.#.", ".#.#.", "#...#", "#####", "....." } },   /* triangle */
    { '{', { ".....", "#####", "#...#", "#...#", "#...#", "#####", "....." } },   /* square   */
    { '}', { ".....", ".###.", "#...#", "#...#", "#...#", ".###.", "....." } },   /* circle   */
    { '~', { ".....", "#...#", ".#.#.", "..#..", ".#.#.", "#...#", "....." } },   /* cross    */
    { '@', { "..#..", ".###.", "#.#.#", "..#..", "..#..", "..#..", "....." } },   /* d-pad up   */
    { '&', { ".....", "..#..", "..#..", "..#..", "#.#.#", ".###.", "..#.." } },   /* d-pad down */
    { '$', { ".....", "..#..", ".#...", "#####", ".#...", "..#..", "....." } },   /* d-pad left */
    { ';', { ".....", "..#..", "...#.", "#####", "...#.", "..#..", "....." } },   /* d-pad right */
};

static OskGpuTexture s_font;
static GfxMem s_atlas_mem, s_idx_mem;
static TextVertex *s_verts;
static u32 s_quads;
static TextVertex *s_rec;  /* T-RT: quads recorded by the game thread before the kick (cached memory, copied into the ring) */
static int s_recording, s_recorded;
/* T-HUD: UI images (baked HUD art / glyph atlases) drawn by the same text program; image 0 = the debug font atlas.
 * Each queued quad records its image so the flush draws runs of equal images in call order. */
#define MAX_UI_IMAGES 48 /* font + hud.osk + menus.osk + racemenu.osk + map.osk + backdrop + menu pages */
static OskGpuTexture s_ui_tex[MAX_UI_IMAGES];
static GfxMem s_ui_mem[MAX_UI_IMAGES];
static float s_ui_ku[MAX_UI_IMAGES]; /* logical width / padded stride */
static u32 s_ui_count = 1; /* slots in use from the start; slots between may be free (osk_gfx_ui_image_free) */
static int ui_slot(void) {
    for (u32 i = 1; i < s_ui_count; i++)
        if (!s_ui_tex[i]) return (int)i;
    return s_ui_count < MAX_UI_IMAGES ? (int)s_ui_count : -1;
}
static int ui_take(int slot, OskGpuTexture t, float ku) {
    s_ui_tex[slot] = t;
    s_ui_ku[slot] = ku;
    if ((u32)slot == s_ui_count) s_ui_count++;
    return slot;
}
static u8 s_quad_img[MAX_TEXT_QUADS];
static u8 s_cur_img;

static int glyph_index(char c) {
    if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
    if ((unsigned char)c < 32 || (unsigned char)c > 127) return 0;
    return c - 32;
}

int gfx_text_init(void) {
    static u8 bits[96][GLYPH_H];
    memset(bits, 0, sizeof bits);
    for (unsigned g = 0; g < OSK_ARRAY_COUNT(k_glyphs); g++) {
        int idx = glyph_index(k_glyphs[g].c);
        for (int y = 0; y < GLYPH_H; y++)
            for (int x = 0; x < GLYPH_W; x++)
                if (k_glyphs[g].rows[y][x] == '#') bits[idx][y] |= (u8)(1u << x);
    }
    if (gfx_mem_alloc(ATLAS_W * ATLAS_H * 4, 256, GFX_POOL_CDRAM, &s_atlas_mem) < 0) return -1;
    u32 *atlas = (u32 *)s_atlas_mem.ptr;
    for (int i = 0; i < 96; i++) {
        int cx = (i % 16) * CELL_W, cy = (i / 16) * CELL_H;
        for (int y = 0; y < CELL_H; y++)
            for (int x = 0; x < CELL_W; x++) {
                int lit = (i == 95) ? 1 : ((y < GLYPH_H && x < GLYPH_W) && (bits[i][y] & (1u << x)));
                atlas[(cy + y) * ATLAS_W + cx + x] = lit ? 0xFFFFFFFFu : 0x00FFFFFFu;
            }
    }
    for (int y = 6 * CELL_H; y < ATLAS_H; y++)
        for (int x = 0; x < ATLAS_W; x++) atlas[y * ATLAS_W + x] = 0;
    s_font = gfx_texture_create_raw(atlas, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, ATLAS_W, ATLAS_H, 1, 0);
    if (!s_font) return -1;
    {
        /* point sampling for crisp glyphs: patch the descriptor through the handle */
        SceGxmTexture *t = (SceGxmTexture *)gfx_texture_get(s_font);
        sceGxmTextureSetMinFilter(t, SCE_GXM_TEXTURE_FILTER_POINT);
        sceGxmTextureSetMagFilter(t, SCE_GXM_TEXTURE_FILTER_POINT);
        sceGxmTextureSetUAddrMode(t, SCE_GXM_TEXTURE_ADDR_CLAMP);
        sceGxmTextureSetVAddrMode(t, SCE_GXM_TEXTURE_ADDR_CLAMP);
    }
    if (gfx_mem_alloc(MAX_TEXT_QUADS * 6 * 2, 16, GFX_POOL_CDRAM, &s_idx_mem) < 0) return -1;
    u16 *ib = (u16 *)s_idx_mem.ptr;
    for (u32 q = 0; q < MAX_TEXT_QUADS; q++) {
        u16 b = (u16)(q * 4);
        u16 *o = ib + q * 6;
        o[0] = b; o[1] = (u16)(b + 1); o[2] = (u16)(b + 2);
        o[3] = (u16)(b + 2); o[4] = (u16)(b + 1); o[5] = (u16)(b + 3);
    }
    /* clear triangle: 3 x f32[2] covering the screen + u16 indices at byte 24; T-D1: 3 zero indices at byte 32 */
    GfxMem cm;
    if (gfx_mem_alloc(48, 16, GFX_POOL_CDRAM, &cm) < 0) return -1;
    float *cv = (float *)cm.ptr;
    cv[0] = -1.0f; cv[1] = -1.0f; cv[2] = 3.0f; cv[3] = -1.0f; cv[4] = -1.0f; cv[5] = 3.0f;
    u16 *ci = (u16 *)cm.ptr + 12;
    ci[0] = 0; ci[1] = 1; ci[2] = 2;
    u16 *zi = (u16 *)cm.ptr + 16;
    zi[0] = zi[1] = zi[2] = 0;
    g_gfx.clear_tri = cm.ptr;
    g_gfx.zero_idx = zi;
    return 0;
}

/* T-RT: starts a UI recording for the next osk_gfx_rt_kick (the render thread is idle: osk_gfx_rt_sync) */
int gfx_text_record_begin(void) {
    if (!s_rec) s_rec = (TextVertex *)malloc(MAX_TEXT_QUADS * 4 * sizeof(TextVertex));
    if (!s_rec) return 0;
    s_verts = s_rec;
    s_quads = 0;
    s_recording = 1;
    return 1;
}
void gfx_text_record_end(void) { s_recording = 0; s_recorded = 1; }

/* T-RT: UI calls write the staging buffer either while the game thread records (render thread idle) or inside the open
 * scene on the thread that owns it. A game-thread call outside a recording used to see the render thread's in_scene = 1
 * and append to s_verts while the render thread was flushing them. */
static int text_can_emit(void) { return s_recording || (g_gfx.in_scene && gfx_rt_render_side()); }

void gfx_text_shutdown(void) {
    free(s_rec);
    s_rec = NULL;
    s_verts = NULL;
    s_quads = 0;
    s_recording = s_recorded = 0;
    s_cur_img = 0;
}

void gfx_text_begin_frame(void) {
    if (s_recorded) return; /* T-RT: this frame's UI is already recorded */
    s_verts = NULL;
    s_quads = 0;
}

static void emit_quad(float x, float y, float w, float h, float u0, float v0, float u1, float v1, u32 color) {
    if (!s_verts) {
        /* quads are staged in cached memory and gfx_text_flush copies just those into the frame ring (reserving room for
         * MAX_TEXT_QUADS there up front took 144 KiB of the 256 KiB ring from every later user) */
        if (!s_rec) s_rec = (TextVertex *)malloc(MAX_TEXT_QUADS * 4 * sizeof(TextVertex));
        if (!s_rec) return;
        s_verts = s_rec;
    }
    if (s_quads >= MAX_TEXT_QUADS) return;
    TextVertex *v = s_verts + s_quads * 4;
    v[0] = (TextVertex){x, y, u0, v0, color, 0};
    v[1] = (TextVertex){x + w, y, u1, v0, color, 0};
    v[2] = (TextVertex){x, y + h, u0, v1, color, 0};
    v[3] = (TextVertex){x + w, y + h, u1, v1, color, 0};
    s_quad_img[s_quads] = s_cur_img;
    s_quads++;
}

void osk_gfx_debug_text(int x, int y, u32 rgba, const char *fmt, ...) {
    if (!text_can_emit()) return;
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    const float adv = CELL_W * TEXT_SCALE, gw = CELL_W * TEXT_SCALE, gh = CELL_H * TEXT_SCALE;
    float px = (float)x, py = (float)y;
    /* translucent backing box per line for legibility */
    int len = (int)strlen(buf);
    if (len) {
        const float u = (15 * CELL_W + 1.0f) / ATLAS_W, v = (5 * CELL_H + 1.0f) / ATLAS_H; /* solid cell 95 */
        emit_quad(px - 2, py - 2, len * adv + 4, gh + 2, u, v, u, v, 0x80000000u);
    }
    for (const char *s = buf; *s; s++) {
        if (*s == '\n') { px = (float)x; py += gh + 2; continue; }
        int g = glyph_index(*s);
        if (g) {
            float u0 = (float)((g % 16) * CELL_W) / ATLAS_W, v0 = (float)((g / 16) * CELL_H) / ATLAS_H;
            emit_quad(px, py, gw, gh, u0, v0, u0 + (float)CELL_W / ATLAS_W, v0 + (float)CELL_H / ATLAS_H, rgba);
        }
        px += adv;
    }
}

void osk_gfx_rect(int x, int y, int w, int h, u32 rgba) {
    if (!text_can_emit() || w <= 0 || h <= 0) return;
    const float u = (15 * CELL_W + 1.0f) / ATLAS_W, v = (5 * CELL_H + 1.0f) / ATLAS_H; /* solid cell 95 */
    emit_quad((float)x, (float)y, (float)w, (float)h, u, v, u, v, rgba);
}

u32 gfx_ui_image_kb(void) {
    u32 kb = 0;
    for (u32 i = 1; i < s_ui_count; i++)
        if (s_ui_tex[i] && s_ui_mem[i].node != GFX_NONE) kb += g_gfx.pool[s_ui_mem[i].pool].nodes[s_ui_mem[i].node].size >> 10;
    return kb;
}

int osk_gfx_ui_image(const void *pixels, u32 w, u32 h, int a8, int bilinear) {
    osk_gfx_rt_sync();
    const int slot = ui_slot();
    if (!pixels || !w || !h || slot < 0) return -1;
    u32 bpp = a8 ? 1u : 4u;
    u32 stride = (w + 7u) & ~7u; /* linear textures: rows padded to 8 texels */
    GfxMem *m = &s_ui_mem[slot];
    /* T-VMEM: UI images live in the main pool (HUD art: ~1.5 MB of a few-percent-of-screen overlay; HARDWARE hwcal:
     * a texel fetch from main costs ~1.7x CDRAM, i.e. << 0.1 ms for the HUD); CDRAM only when main is full */
    if (gfx_mem_alloc(stride * h * bpp, 256, GFX_POOL_MAIN, m) < 0 && gfx_mem_alloc(stride * h * bpp, 256, GFX_POOL_CDRAM, m) < 0)
        return -1;
    for (u32 y = 0; y < h; y++)
        memcpy((u8 *)m->ptr + (size_t)y * stride * bpp, (const u8 *)pixels + (size_t)y * w * bpp, (size_t)w * bpp);
    /* A8: white * coverage (alpha = R) */
    OskGpuTexture t = gfx_texture_create_raw(m->ptr, a8 ? SCE_GXM_TEXTURE_FORMAT_U8_R111 : SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR,
                                             stride, h, 1, 0);
    if (!t) {
        gfx_mem_free_now(m); /* the GPU never saw it */
        m->node = GFX_NONE;
        return -1;
    }
    SceGxmTexture *tx = (SceGxmTexture *)gfx_texture_get(t);
    SceGxmTextureFilter f = bilinear ? SCE_GXM_TEXTURE_FILTER_LINEAR : SCE_GXM_TEXTURE_FILTER_POINT;
    sceGxmTextureSetMinFilter(tx, f);
    sceGxmTextureSetMagFilter(tx, f);
    sceGxmTextureSetUAddrMode(tx, SCE_GXM_TEXTURE_ADDR_CLAMP);
    sceGxmTextureSetVAddrMode(tx, SCE_GXM_TEXTURE_ADDR_CLAMP);
    return ui_take(slot, t, (float)w / (float)stride); /* uv inputs are in units of the caller's width */
}

int gfx_ui_image_of(const GfxMem *m, u32 w, u32 h) {
    const int slot = ui_slot();
    OskGpuTexture t = slot < 0 ? 0 : gfx_texture_create_raw(m->ptr, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, w, h, 1, 0);
    if (!t) return -1;
    SceGxmTexture *tx = (SceGxmTexture *)gfx_texture_get(t);
    sceGxmTextureSetMinFilter(tx, SCE_GXM_TEXTURE_FILTER_LINEAR);
    sceGxmTextureSetMagFilter(tx, SCE_GXM_TEXTURE_FILTER_LINEAR);
    sceGxmTextureSetUAddrMode(tx, SCE_GXM_TEXTURE_ADDR_CLAMP);
    sceGxmTextureSetVAddrMode(tx, SCE_GXM_TEXTURE_ADDR_CLAMP);
    s_ui_mem[slot] = *m;
    return ui_take(slot, t, 1.0f);
}

static int ui_image_blocks(const void *blocks, u32 w, u32 h, u32 block, SceGxmTextureFormat format) {
    osk_gfx_rt_sync();
    const int slot = ui_slot();
    if (!blocks || w < 4 || h < 4 || (w & (w - 1)) || (h & (h - 1)) || slot < 0) return -1;
    const u32 size = (w / 4u) * (h / 4u) * block;
    GfxMem *m = &s_ui_mem[slot];
    if (gfx_mem_alloc(size, 256, GFX_POOL_MAIN, m) < 0 && gfx_mem_alloc(size, 256, GFX_POOL_CDRAM, m) < 0) return -1;
    memcpy(m->ptr, blocks, size);
    OskGpuTexture t = gfx_texture_create_raw(m->ptr, format, w, h, 1, 1);
    if (!t) {
        gfx_mem_free_now(m); /* the GPU never saw it */
        m->node = GFX_NONE;
        return -1;
    }
    SceGxmTexture *tx = (SceGxmTexture *)gfx_texture_get(t);
    sceGxmTextureSetMinFilter(tx, SCE_GXM_TEXTURE_FILTER_LINEAR);
    sceGxmTextureSetMagFilter(tx, SCE_GXM_TEXTURE_FILTER_LINEAR);
    sceGxmTextureSetUAddrMode(tx, SCE_GXM_TEXTURE_ADDR_CLAMP);
    sceGxmTextureSetVAddrMode(tx, SCE_GXM_TEXTURE_ADDR_CLAMP);
    return ui_take(slot, t, 1.f);
}
int osk_gfx_ui_image_bc3(const void *blocks, u32 w, u32 h) { return ui_image_blocks(blocks, w, h, 16, SCE_GXM_TEXTURE_FORMAT_UBC3_ABGR); }
int osk_gfx_ui_image_bc4(const void *blocks, u32 w, u32 h) { return ui_image_blocks(blocks, w, h, 8, SCE_GXM_TEXTURE_FORMAT_UBC4_R111); }

void osk_gfx_ui_image_free(int image) {
    if (image <= 0 || image >= (int)s_ui_count || !s_ui_tex[image]) return;
    osk_gfx_rt_sync();
    osk_gfx_gpu_api()->texture_destroy(NULL, s_ui_tex[image]);
    gfx_mem_free_deferred(&s_ui_mem[image]);
    s_ui_tex[image] = 0;
    s_ui_mem[image].node = GFX_NONE;
}

void osk_gfx_ui_poly(int image, const float x[4], const float y[4], float u0, float v0, float u1, float v1, u32 rgba, u32 add) {
    if (!text_can_emit() || image < 0 || image >= (int)s_ui_count || (image && !s_ui_tex[image])) return;
    if (image) {
        u0 *= s_ui_ku[image], u1 *= s_ui_ku[image];
    } else {
        u0 = u1 = (15 * CELL_W + 1.0f) / ATLAS_W, v0 = v1 = (5 * CELL_H + 1.0f) / ATLAS_H; /* solid cell 95 */
    }
    const u32 q = s_quads;
    s_cur_img = (u8)image;
    emit_quad(0, 0, 1, 1, u0, v0, u1, v1, rgba);
    s_cur_img = 0;
    if (s_quads == q) return;
    TextVertex *v = s_verts + q * 4;
    static const u8 at[4] = {0, 1, 3, 2}; /* corner -> vertex */
    for (int i = 0; i < 4; i++) {
        v[at[i]].x = x[i];
        v[at[i]].y = y[i];
        v[at[i]].add = add & 0xFFFFFFu;
    }
}

void osk_gfx_ui_quad(int image, float x, float y, float w, float h, float u0, float v0, float u1, float v1, u32 rgba) {
    if (!text_can_emit() || image <= 0 || image >= (int)s_ui_count || !s_ui_tex[image] || w <= 0.f || h <= 0.f || !(rgba >> 24)) return;
    float k = s_ui_ku[image];
    s_cur_img = (u8)image;
    emit_quad(x, y, w, h, u0 * k, v0, u1 * k, v1, rgba);
    s_cur_img = 0;
}

static void text_state(void) {
    GfxProgram *p = gfx_program(g_gfx.prog_text);
    gfx_set_program(g_gfx.prog_text);
    g_gfx.cur_state = -1;
    sceGxmSetCullMode(g_gfx.ctx, SCE_GXM_CULL_NONE);
    sceGxmSetFrontDepthFunc(g_gfx.ctx, SCE_GXM_DEPTH_FUNC_ALWAYS);
    sceGxmSetFrontDepthWriteEnable(g_gfx.ctx, SCE_GXM_DEPTH_WRITE_DISABLED);
    g_gfx.cur_tex[p->sampler_font >= 0 ? p->sampler_font : 0] = NULL;
    g_gfx.cur_vb[0] = NULL;
}
static void text_draw(const GfxProgram *p, u32 first, u32 quads) {
    const float screen[4] = {2.0f / GFX_W, -2.0f / GFX_H, -1.0f, 1.0f};
    void *vb;
    sceGxmReserveVertexDefaultUniformBuffer(g_gfx.ctx, &vb);
    gfx_uniform_write(vb, &p->vu[GFX_UV_SCREEN], screen, 4);
    sceGxmDraw(g_gfx.ctx, GFX_TRIS, SCE_GXM_INDEX_FORMAT_U16, (const u16 *)s_idx_mem.ptr + first * 6, quads * 6);
}

/* ---- menu backdrop: the last frame of the world, and what 'ISMTween' does to it behind most menus --------------------
 * The original's record: depth of field (sharp up to 128 units, all blurred from 896 on), a radial blur and 15% less brightness. The copy lies in the depth buffer's memory (as large, and
 * only used by a frame that overflows). The soft image over it is half size, and ready a dozen frames later. */
#define BD_W (GFX_W / 2)
#define BD_H (GFX_H / 2)
#define BD_DIV 2          /* the depth's own grid: half of that again */
#define BD_DW (BD_W / BD_DIV)
#define BD_DH (BD_H / BD_DIV)
#define BD_SLICE_US 6000u /* of a frame's time for the softening: the sharp world is up meanwhile */
static struct {
    int img;              /* the soft image: 0 not created, -1 no memory */
    OskGpuTexture full;
    u8 *dof;              /* BD_DW x BD_DH: how far out of focus, 0..255 */
    u32 *work;            /* three pictures of BD_W x BD_H while it is being softened */
    int ready, stage, row;
    f32 in;               /* how far the soft image is faded in */
    f32 gamma;            /* the settings' brightness is in the copy: taken out again, as the frame's end puts it over everything */
} BD;

/* one row of a pass over eleven pixels: [1 4 6 4 1] two apart, and [1 2 1] so that nothing as fine as a pixel comes through (it left combs) */
static void bd_blur_row(u32 *dst, const u32 *src, int y, int horizontal) {
    u32 line[BD_W + 10];
    const u32 *p[11];
    if (horizontal) {
        const u32 *row = src + y * BD_W;
        for (int i = 0; i < 5; i++) line[i] = row[0], line[BD_W + 5 + i] = row[BD_W - 1];
        memcpy(line + 5, row, BD_W * sizeof *line);
        for (int i = 0; i < 11; i++) p[i] = line + i;
    } else
        for (int i = 0; i < 11; i++) {
            const int r = y + i - 5;
            p[i] = src + (r < 0 ? 0 : r < BD_H ? r : BD_H - 1) * BD_W;
        }
    dst += y * BD_W;
#define BD_SUM(op) ((op(0) + op(10)) + 2u * (op(1) + op(9)) + 5u * (op(2) + op(8)) + 8u * (op(3) + op(7)) + 10u * (op(4) + op(6)) + 12u * op(5))
#define BD_RB(i) (p[i][x] & 0xFF00FFu)
#define BD_G(i) ((p[i][x] >> 8) & 0xFFu)
    for (int x = 0; x < BD_W; x++) dst[x] = ((BD_SUM(BD_RB) >> 6) & 0xFF00FFu) | ((BD_SUM(BD_G) >> 6) << 8);
#undef BD_SUM
#undef BD_RB
#undef BD_G
}
static u32 bd_dof(int x, int y) { /* between the grid's points */
    const int gx = x / BD_DIV, gy = y / BD_DIV, gx1 = gx + 1 < BD_DW ? gx + 1 : gx, gy1 = gy + 1 < BD_DH ? gy + 1 : gy;
    const u32 fx = (u32)(x % BD_DIV), fy = (u32)(y % BD_DIV);
    const u32 a = BD.dof[gy * BD_DW + gx] * (BD_DIV - fx) + BD.dof[gy * BD_DW + gx1] * fx;
    const u32 b = BD.dof[gy1 * BD_DW + gx] * (BD_DIV - fx) + BD.dof[gy1 * BD_DW + gx1] * fx;
    return (a * (BD_DIV - fy) + b * fy) / (BD_DIV * BD_DIV);
}
static void bd_mix_row(u32 *t, const u32 *blur, int y) { /* t, blurred where it is out of focus */
    for (int x = 0; x < BD_W; x++) {
        const u32 k = bd_dof(x, y), w = k + (k >> 7), a = t[y * BD_W + x], b = blur[y * BD_W + x];
        const u32 rb = ((a & 0xFF00FFu) * (256u - w) + (b & 0xFF00FFu) * w) >> 8, g = (((a >> 8) & 0xFFu) * (256u - w) + ((b >> 8) & 0xFFu) * w) >> 8;
        t[y * BD_W + x] = (rb & 0xFF00FFu) | (g << 8) | (k << 24);
    }
}
static void bd_radial_row(u32 *out, const u32 *t, int y) { /* smeared towards the middle; alpha: how much of it to see over the sharp picture */
    u32 line[BD_W];
    const f32 v = ((f32)y + 0.5f) / BD_H - 0.5f;
    for (int x = 0; x < BD_W; x++) {
        const f32 u = ((f32)x + 0.5f) / BD_W - 0.5f, r2 = u * u + v * v;
        u32 c = t[y * BD_W + x], a = c >> 24;
        if (r2 > 0.04f) { /* ISRadialBlur (inc_post.cg) with the record's strength 0.1, ramp 0.2 and start 0.2 */
            const f32 f = 0.1f * (1.f - 1.f / (1.f + 0.2f * (sqrtf(r2) - 0.2f))), k = 2.f * f; /* from one end to the other */
            const int sx = (int)(-u * BD_W * k * 65536.f / 7.f), sy = (int)(-v * BD_H * k * 65536.f / 7.f);
            int px = x * 65536 + 32768 - sx * 7 / 2, py = y * 65536 + 32768 - sy * 7 / 2;
            u32 rb = 0, g = 0;
            for (int i = 0; i < 8; i++, px += sx, py += sy) {
                const int qx = px < 0 ? 0 : px >> 16 < BD_W ? px >> 16 : BD_W - 1, qy = py < 0 ? 0 : py >> 16 < BD_H ? py >> 16 : BD_H - 1;
                const u32 q = t[qy * BD_W + qx];
                rb += q & 0xFF00FFu, g += (q >> 8) & 0xFFu;
            }
            c = ((rb >> 3) & 0xFF00FFu) | ((g >> 3) << 8);
            const f32 px1 = k * BD_W * sqrtf(r2); /* all of it where it is a pixel or more */
            const u32 ra = px1 > 1.f ? 255u : (u32)(px1 * 255.f);
            if (ra > a) a = ra;
        }
        line[x] = (c & 0xFFFFFFu) | (a << 24);
    }
    memcpy(out + y * BD_W, line, sizeof line);
}

void osk_gfx_backdrop_arm(int on) { g_gfx.bd_store = on != 0; } /* (gfx_dbg_begin_frame: the frame keeps its depth) */

static int bd_create(void) {
    if (BD.img > 0) return 1;
    if (BD.img < 0 || !g_gfx.depth_mem.ptr) return 0;
    BD.img = -1;
    BD.full = gfx_texture_create_raw(g_gfx.depth_mem.ptr, SCE_GXM_TEXTURE_FORMAT_X8U8U8U8_1BGR, GFX_W, GFX_H, 1, 0);
    BD.dof = (u8 *)malloc(BD_DW * BD_DH);
    u32 *zero = (u32 *)calloc(BD_W * BD_H, 4u);
    if (BD.full && BD.dof && zero) {
        SceGxmTexture *tx = (SceGxmTexture *)gfx_texture_get(BD.full);
        sceGxmTextureSetMinFilter(tx, SCE_GXM_TEXTURE_FILTER_LINEAR);
        sceGxmTextureSetMagFilter(tx, SCE_GXM_TEXTURE_FILTER_LINEAR);
        sceGxmTextureSetUAddrMode(tx, SCE_GXM_TEXTURE_ADDR_CLAMP);
        sceGxmTextureSetVAddrMode(tx, SCE_GXM_TEXTURE_ADDR_CLAMP);
        BD.img = osk_gfx_ui_image(zero, BD_W, BD_H, 0, 1);
    }
    free(zero);
    return BD.img > 0;
}

int osk_gfx_backdrop_grab(f32 z_near, f32 z_far) {
    osk_gfx_rt_sync();
    g_gfx.bd_store = 0;
    BD.ready = 0;
    free(BD.work), BD.work = NULL;
    if (g_gfx.in_scene || g_gfx.frame < 2 || !bd_create()) return -1;
    osk_gfx_wait_frame(g_gfx.frame - 1);
    const u64 t0 = gfx_time_us();
    const u32 f = g_gfx.front, w = g_gfx.disp_w[f], h = g_gfx.disp_h[f], stride = g_gfx.disp_stride[f];
    { /* depth first: 32 x 32 tiles, D24 below the stencil; what the projection left there is A - B / distance */
        const u32 *d = (const u32 *)g_gfx.depth_mem.ptr, tw = OSK_ALIGN_UP(w, SCE_GXM_TILE_SIZEX) / 32u;
        const f32 id = 1.f / (z_far - z_near), za = (z_far + z_near) * id, zb = 2.f * z_far * z_near * id;
        for (u32 y = 0; y < BD_DH; y++) {
            const u32 py = y * h / BD_DH;
            for (u32 x = 0; x < BD_DW; x++) {
                const u32 px = x * w / BD_DW;
                const f32 z = (f32)(d[((py >> 5) * tw + (px >> 5)) * 1024u + (py & 31u) * 32u + (px & 31u)] & 0xFFFFFFu) * (1.f / 16777215.f);
                const f32 dist = za - z > 1e-7f ? zb / (za - z) : z_far, k = (dist - 128.f) * (1.f / 768.f);
                BD.dof[y * BD_DW + x] = (u8)(255.f * (k < 0.f ? 0.f : k > 1.f ? 1.f : k));
            }
        }
    }
    const u32 *src = (const u32 *)g_gfx.disp_mem[f].ptr;
    u32 *full = (u32 *)g_gfx.depth_mem.ptr, *half = (u32 *)s_ui_mem[BD.img].ptr;
    const SceGxmTransferFormat fmt = SCE_GXM_TRANSFER_FORMAT_U8U8U8U8_ABGR;
    if (w != GFX_W || h != GFX_H ||
        sceGxmTransferCopy(GFX_W, GFX_H, 0, 0, SCE_GXM_TRANSFER_COLORKEY_NONE, fmt, SCE_GXM_TRANSFER_LINEAR, src, 0, 0, (int)(stride * 4u), fmt,
                           SCE_GXM_TRANSFER_LINEAR, full, 0, 0, GFX_W * 4, NULL, 0, NULL) < 0 ||
        sceGxmTransferDownscale(fmt, src, 0, 0, GFX_W, GFX_H, (int)(stride * 4u), fmt, half, 0, 0, BD_W * 4, NULL, 0, NULL) < 0) {
        u32 row[GFX_W];
        for (u32 y = 0; y < GFX_H; y++, full += GFX_W) {
            const u32 *a = src + (size_t)(y * h / GFX_H) * stride;
            for (u32 x = 0; x < GFX_W; x++) row[x] = a[x * w / GFX_W];
            memcpy(full, row, sizeof row);
            if (y & 1u) continue;
            for (u32 x = 0; x < BD_W; x++) row[x] = row[2u * x];
            memcpy(half + (y >> 1) * BD_W, row, BD_W * 4u);
        }
    } else sceGxmTransferFinish();
    BD.ready = 1, BD.stage = BD.row = 0, BD.in = 0.f, BD.gamma = g_gfx.gamma_shown;
    GFX_LOGI("backdrop: copied in %u us", (unsigned)(gfx_time_us() - t0));
    return 0;
}

/* The softening, a slice of it each frame. */
static void bd_soften(void) {
    const u64 t0 = gfx_time_us();
    const size_t n = BD_W * BD_H;
    if (!BD.work && !(BD.work = (u32 *)malloc(3u * n * 4u))) { BD.stage = 6; return; }
    u32 *t = BD.work, *a = t + n, *b = a + n, *img = (u32 *)s_ui_mem[BD.img].ptr;
    while (BD.stage < 5 && gfx_time_us() - t0 < BD_SLICE_US) {
        for (int k = 0; k < 8; k++) {
            const int y = BD.row + k;
            switch (BD.stage) {
            case 0: memcpy(t + (size_t)y * BD_W, img + (size_t)y * BD_W, BD_W * 4u); break;
            case 1: bd_blur_row(a, t, y, 1); break;
            case 2: bd_blur_row(b, a, y, 0); break;
            case 3: bd_mix_row(t, b, y); break;
            default: bd_radial_row(img, t, y); break;
            }
        }
        if ((BD.row += 8) >= BD_H) BD.row = 0, BD.stage++;
    }
    if (BD.stage == 5) free(BD.work), BD.work = NULL;
}

void osk_gfx_backdrop_draw(int soft) {
    if (!g_gfx.in_scene || !gfx_rt_render_side() || !BD.ready) return;
    if (soft && BD.stage < 5) bd_soften();
    else if (soft && BD.in < 1.f) BD.in = fminf(1.f, BD.in + 0.125f);
    else if (!soft && BD.stage >= 5) BD.in = 0.f;
    const u32 l = 255u - (u32)(38.f * BD.in), one = 0xFF000000u | l << 16 | l << 8 | l; /* brightness -0.15 */
    const u32 two = (one & 0xFFFFFFu) | (u32)(255.f * BD.in) << 24;
    TextVertex *v = (TextVertex *)gfx_frame_alloc(8 * sizeof(TextVertex), 16);
    if (!v) return;
    for (int k = 0; k < 2; k++) {
        const u32 c = k ? two : one;
        v[k * 4 + 0] = (TextVertex){0.f, 0.f, 0.f, 0.f, c, 0};
        v[k * 4 + 1] = (TextVertex){GFX_W, 0.f, 1.f, 0.f, c, 0};
        v[k * 4 + 2] = (TextVertex){0.f, GFX_H, 0.f, 1.f, c, 0};
        v[k * 4 + 3] = (TextVertex){GFX_W, GFX_H, 1.f, 1.f, c, 0};
    }
    text_state();
    GfxProgram *p = gfx_program(g_gfx.prog_text);
    sceGxmSetVertexStream(g_gfx.ctx, 0, v);
    if (p->sampler_font >= 0) {
        sceGxmSetFragmentTexture(g_gfx.ctx, (unsigned)p->sampler_font, gfx_texture_get(BD.full));
        text_draw(p, 0, 1);
        if (BD.stage == 5 && BD.in > 0.f) {
            sceGxmSetFragmentTexture(g_gfx.ctx, (unsigned)p->sampler_font, gfx_texture_get(s_ui_tex[BD.img]));
            text_draw(p, 1, 1);
        }
    }
    if (BD.gamma > 0.f) gfx_gamma_screen(1.f / BD.gamma);
    gfx_state_reset();
}

void gfx_text_flush(void) {
    s_recorded = 0;
    if (s_quads && s_verts == s_rec) { /* staged (T-RT recording or this frame's emit_quad): exactly these into the ring */
        s_verts = (TextVertex *)gfx_frame_alloc(s_quads * 4 * sizeof(TextVertex), 16);
        if (s_verts) memcpy(s_verts, s_rec, s_quads * 4 * sizeof(TextVertex));
    }
    if (!s_quads || !s_verts) return;
    text_state();
    sceGxmSetVertexStream(g_gfx.ctx, 0, s_verts);
    /* runs of quads with the same image, in call order (HUD art, glyphs, debug text, rects interleave) */
    for (u32 q0 = 0; q0 < s_quads;) {
        u32 q1 = q0 + 1;
        while (q1 < s_quads && s_quad_img[q1] == s_quad_img[q0]) q1++;
        u8 img = s_quad_img[q0];
        OskGpuTexture t = img ? s_ui_tex[img] : s_font;
        const int local_map = img && img == gfx_localmap_image(), prog = local_map ? g_gfx.prog_localmap : g_gfx.prog_text;
        GfxProgram *p = gfx_program(prog);
        gfx_set_program(prog);
        if (local_map) gfx_localmap_bind_fog();
        if (p->sampler_font >= 0) sceGxmSetFragmentTexture(g_gfx.ctx, (unsigned)p->sampler_font, gfx_texture_get(t));
        text_draw(p, q0, q1 - q0);
        q0 = q1;
    }
    s_quads = 0;
}
