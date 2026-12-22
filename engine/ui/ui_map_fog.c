/* Where the player has been, for the local map's fog of war: a bit for every 256 units of every cell. */
#include "ui/ui_internal.h"

#include "core/log.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define STEP 256.f
#define MAX_CELLS 8192
#define CHUNK_VERSION 1u

typedef struct FogCell {
    u32 place; /* world, or interior cell */
    s16 x, y;
    u16 row[16];
} FogCell;

static FogCell *s_cell;
static u32 s_n, s_cap;
static struct { u32 place; s32 x, y; } s_last;

static FogCell *find(u32 place, s32 x, s32 y) {
    for (u32 i = 0; i < s_n; i++)
        if (s_cell[i].place == place && s_cell[i].x == x && s_cell[i].y == y) return &s_cell[i];
    return NULL;
}

static int grow(u32 n) {
    if (n <= s_cap) return 1;
    const u32 cap = n + 64u;
    FogCell *p = n > MAX_CELLS ? NULL : realloc(s_cell, cap * sizeof *p);
    if (!p) {
        static int told;
        if (!told++) OSK_LOGW("map: no room for more explored places (%u)", s_n);
        return 0;
    }
    s_cell = p;
    s_cap = cap;
    return 1;
}

static int seen(u32 place, s32 x, s32 y) {
    const FogCell *c = find(place, x >> 4, y >> 4);
    return c && (c->row[y & 15] >> (x & 15) & 1);
}

int ui_fog_seen(u32 place, const f32 p[3]) { return seen(place, (s32)floorf(p[0] / STEP), (s32)floorf(p[1] / STEP)); }

void ui_fog_visit(u32 place, const f32 p[3], int interior) {
    const s32 r = interior ? 3 : 1;
    const s32 x = (s32)floorf(p[0] / STEP), y = (s32)floorf(p[1] / STEP);
    if (place == s_last.place && x == s_last.x && y == s_last.y) return;
    s_last.place = place, s_last.x = x, s_last.y = y;
    for (s32 j = y - r; j <= y + r; j++)
        for (s32 i = x - r; i <= x + r; i++) {
            FogCell *c = find(place, i >> 4, j >> 4);
            if (!c) {
                if (!grow(s_n + 1)) return;
                c = &s_cell[s_n++];
                memset(c, 0, sizeof *c);
                c->place = place;
                c->x = (s16)(i >> 4);
                c->y = (s16)(j >> 4);
            }
            c->row[j & 15] |= (u16)(1u << (i & 15));
        }
}

void ui_fog_reset(void) {
    s_n = 0;
    memset(&s_last, 0, sizeof s_last);
}

void ui_fog_picture(u8 out[OSK_LOCAL_MAP_FOG_H][OSK_LOCAL_MAP_FOG_W], u32 place, const f32 centre[2], f32 width) {
    enum { N = 128 }; /* 8 cells each way: more than is ever loaded */
    static u8 b[N][N];
    const f32 tx = width / OSK_LOCAL_MAP_FOG_W, ty = width * 9.f / 16.f / OSK_LOCAL_MAP_FOG_H;
    const s32 x0 = (s32)floorf(centre[0] / STEP) - N / 2, y0 = (s32)floorf(centre[1] / STEP) - N / 2;
    memset(b, 0, sizeof b);
    for (u32 i = 0; i < s_n; i++) {
        const FogCell *c = &s_cell[i];
        const s32 cx = c->x * 16 - x0, cy = c->y * 16 - y0;
        if (c->place != place || cx <= -16 || cy <= -16 || cx >= N || cy >= N) continue;
        for (s32 y = 0; y < 16; y++)
            for (s32 x = 0; x < 16; x++)
                if ((c->row[y] >> x & 1) && cx + x >= 0 && cy + y >= 0 && cx + x < N && cy + y < N) b[cy + y][cx + x] = 255;
    }
    for (s32 j = 0; j < OSK_LOCAL_MAP_FOG_H; j++) {
        const f32 fy = (centre[1] - ((f32)j + .5f - OSK_LOCAL_MAP_FOG_H / 2) * ty) / STEP - .5f - (f32)y0;
        const s32 y = (s32)floorf(fy);
        for (s32 i = 0; i < OSK_LOCAL_MAP_FOG_W; i++) {
            const f32 fx = (centre[0] + ((f32)i + .5f - OSK_LOCAL_MAP_FOG_W / 2) * tx) / STEP - .5f - (f32)x0;
            const s32 x = (s32)floorf(fx);
            f32 v = 0;
            if (x >= 0 && y >= 0 && x < N - 1 && y < N - 1) {
                const f32 u = fx - (f32)x, w = fy - (f32)y;
                v = ((f32)b[y][x] * (1.f - u) + (f32)b[y][x + 1] * u) * (1.f - w) + ((f32)b[y + 1][x] * (1.f - u) + (f32)b[y + 1][x + 1] * u) * w;
            }
            out[j][i] = (u8)v;
        }
    }
}

void ui_fog_write(OskSaveWriter *w) {
    u32 room = 0;
    u8 *p = osk_save_begin(w, OSK_SAVE_CHUNK_FOG, CHUNK_VERSION, &room);
    if (!p) return;
    const u32 fit = room / (u32)sizeof *s_cell, n = s_n < fit ? s_n : fit;
    if (n) memcpy(p, s_cell + (s_n - n), n * sizeof *s_cell);
    osk_save_end(w, n * (u32)sizeof *s_cell);
}

void ui_fog_read(const OskSaveImage *img) {
    u32 size = 0, version = 0;
    const void *p = osk_save_find(img, OSK_SAVE_CHUNK_FOG, &size, &version);
    const u32 n = size / (u32)sizeof *s_cell;
    ui_fog_reset();
    if (!p || version != CHUNK_VERSION || !n || !grow(n)) return;
    memcpy(s_cell, p, n * sizeof *s_cell);
    s_n = n;
}
