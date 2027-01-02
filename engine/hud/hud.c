/* engine/hud: see hud.h (Agent G1). Layout follows Skyrim's HUD: compass centred at the top (+-90 degrees visible),
 * magicka bottom-left, health bottom-centre (shrinks towards the centre), stamina bottom-right, enemy bar under the
 * compass, prompt below the crosshair. */
#include "hud/hud.h"
#include "hud/hud_internal.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define PI_F 3.14159265f
#define COMPASS_W 480
#define COMPASS_X ((OSK_HUD_W - COMPASS_W) / 2)
#define COMPASS_Y 10
#define COMPASS_H 26
#define COMPASS_FOV (PI_F) /* visible span: +-90 degrees */
#define BAR_W 220
#define BAR_H 10
#define BAR_Y 526 /* below the Q2 subtitle line (y 500) */
#define BAR_FADE_DELAY 3.0f /* seconds full before a bar fades */
#define BAR_FADE_RATE 2.0f  /* alpha per second */

static f32 wrap_pi(f32 a) {
    while (a > PI_F) a -= 2.f * PI_F;
    while (a < -PI_F) a += 2.f * PI_F;
    return a;
}

static u32 with_alpha(u32 rgba, f32 a) {
    if (a < 0.f) a = 0.f;
    if (a > 1.f) a = 1.f;
    u32 al = (u32)((f32)(rgba >> 24) * a + 0.5f);
    return (rgba & 0x00FFFFFFu) | (al << 24);
}

static void rect(OskHudList *o, int x, int y, int w, int h, u32 rgba) {
    if (o->rect_count >= OSK_HUD_MAX_RECTS || w <= 0 || h <= 0 || (rgba >> 24) == 0) return;
    OskHudRect *r = &o->rects[o->rect_count++];
    r->x = (s16)x, r->y = (s16)y, r->w = (s16)w, r->h = (s16)h, r->rgba = rgba;
}

static void text(OskHudList *o, int x, int y, u32 rgba, const char *s) {
    if (o->text_count >= OSK_HUD_MAX_TEXTS || !s || !*s || (rgba >> 24) == 0) return;
    OskHudText *t = &o->texts[o->text_count++];
    t->x = (s16)x, t->y = (s16)y, t->rgba = rgba;
    snprintf(t->text, sizeof t->text, "%s", s);
}

static void text_centred(OskHudList *o, int cx, int y, u32 rgba, const char *s) {
    if (!s) return;
    int n = (int)strlen(s);
    if (n >= OSK_HUD_TEXT_LEN) n = OSK_HUD_TEXT_LEN - 1;
    text(o, cx - n * OSK_HUD_GLYPH_W / 2, y, rgba, s);
}

void osk_hud_init(OskHud *h) {
    memset(h, 0, sizeof *h);
    h->temp_f = 40.f;
    for (int i = 0; i < 3; i++) h->last[i] = 1.f;
    h->enemy_t = 1e9f;
}

void osk_hud_list_cost(const OskHudList *l, u32 *draws, u32 *quads, f32 *fill_px) {
    u32 d = 0;
    f32 px = 0.f;
    for (u32 i = 0; i < l->quad_count; i++) {
        const OskHudQuad *q = &l->quads[i];
        if (!i || q->image != l->quads[i - 1].image) d++; /* osk_gfx_ui_quad: one draw per run of equal images */
        f32 x0 = q->x < 0.f ? 0.f : q->x, y0 = q->y < 0.f ? 0.f : q->y;
        f32 x1 = q->x + q->w > OSK_HUD_W ? OSK_HUD_W : q->x + q->w, y1 = q->y + q->h > OSK_HUD_H ? OSK_HUD_H : q->y + q->h;
        if (x1 > x0 && y1 > y0) px += (x1 - x0) * (y1 - y0);
    }
    for (u32 i = 0; i < l->rect_count; i++) px += (f32)l->rects[i].w * (f32)l->rects[i].h;
    for (u32 i = 0; i < l->text_count; i++) px += (f32)strlen(l->texts[i].text) * OSK_HUD_GLYPH_W * OSK_HUD_GLYPH_H;
    d += l->rect_count + l->text_count;
    if (draws) *draws = d;
    if (quads) *quads = l->quad_count;
    if (fill_px) *fill_px = px;
}

void osk_hud_marker_far(OskHudMarker *m, f32 d2) {
    const int quest = m->kind == OSK_HUD_MARK_QUEST || m->kind == OSK_HUD_MARK_DOOR;
    const f32 whole = 10000.f * 10000.f; /* iMapMarkerFadeStartDistance */
    const f32 near = 1.f - (d2 < whole ? d2 / whole : 1.f);
    const f32 a0 = quest ? 90.f : 40.f;                      /* f{MapQuestMarker,MapMarker}MinFadeAlpha */
    const f32 s0 = quest ? 100.f : 90.f, s1 = quest ? 150.f : 130.f; /* ...Min/MaxPercentSize */
    m->alpha = (u8)((a0 + (100.f - a0) * near) * 2.55f + 0.5f);
    m->size = (u8)(s0 + (s1 - s0) * near + 0.5f);
}

int osk_hud_compass_x(f32 view_yaw, f32 bearing) {
    f32 d = wrap_pi(bearing - view_yaw);
    if (fabsf(d) > COMPASS_FOV * 0.5f) return -1;
    return COMPASS_X + COMPASS_W / 2 + (int)(d / (COMPASS_FOV * 0.5f) * (COMPASS_W / 2));
}

static void bar(OskHudList *o, int x, int y, f32 frac, u32 col, f32 alpha, int centred) {
    if (alpha <= 0.01f) return;
    frac = frac < 0.f ? 0.f : frac > 1.f ? 1.f : frac;
    rect(o, x - 2, y - 2, BAR_W + 4, BAR_H + 4, with_alpha(0xC0303030u, alpha)); /* frame */
    rect(o, x, y, BAR_W, BAR_H, with_alpha(0xA0000000u, alpha));                  /* empty */
    int w = (int)(frac * BAR_W + 0.5f);
    if (centred) rect(o, x + (BAR_W - w) / 2, y, w, BAR_H, with_alpha(col, alpha));
    else rect(o, x, y, w, BAR_H, with_alpha(col, alpha));
}

void osk_hud_build(OskHud *h, const OskHudInput *in, OskHudList *o) {
    o->rect_count = o->text_count = o->quad_count = 0;
    if (in->hidden) {
        /* a location entered while the HUD is away (cart HUD mode, loading) gets no banner afterwards: the game's
         * SetLocationName played while the widget was hidden */
        const char *loc = in->location ? in->location : "";
        if (strncmp(loc, h->last_location, sizeof h->last_location - 1)) {
            snprintf(h->last_location, sizeof h->last_location, "%s", loc);
            h->loc_t = 1e9f;
        }
        return;
    }
    /* ---- bar fade state */
    for (int i = 0; i < 3; i++) {
        f32 v = in->av[i];
        int full = v >= 0.999f && !in->in_combat;
        if (!full || fabsf(v - h->last[i]) > 1e-4f) h->full_t[i] = 0.f;
        else h->full_t[i] += in->dt;
        h->last[i] = v;
        f32 want = h->full_t[i] < BAR_FADE_DELAY ? 1.f : 0.f;
        if (i == 0 && in->dead) want = 1.f;
        f32 step = BAR_FADE_RATE * in->dt * (want > h->bar_alpha[i] ? 4.f : 1.f);
        if (h->bar_alpha[i] < want) h->bar_alpha[i] = h->bar_alpha[i] + step > want ? want : h->bar_alpha[i] + step;
        else h->bar_alpha[i] = h->bar_alpha[i] - step < want ? want : h->bar_alpha[i] - step;
    }
    if (hud_art_active()) { /* T-HUD: the baked original HUD */
        if (in->enemy_name) h->enemy_t = 0.f;
        else h->enemy_t += in->dt;
        hud_art_build(h, in, o, h->bar_alpha);
        return;
    }
    /* ---- compass */
    rect(o, COMPASS_X - 3, COMPASS_Y - 3, COMPASS_W + 6, COMPASS_H + 6, 0x90202020u);
    rect(o, COMPASS_X, COMPASS_Y, COMPASS_W, COMPASS_H, 0x70000000u);
    static const char *kDir[8] = {"N", "NE", "E", "SE", "S", "SW", "W", "NW"};
    for (int k = 0; k < 24; k++) { /* ticks every 15 degrees */
        f32 b = (f32)k * (PI_F / 12.f);
        int x = osk_hud_compass_x(in->view_yaw, b);
        if (x < 0) continue;
        int major = (k % 3) == 0;
        if (!major) rect(o, x, COMPASS_Y + COMPASS_H - 7, 2, 5, 0xB0C0C0C0u);
    }
    for (int k = 0; k < 8; k++) {
        f32 b = (f32)k * (PI_F / 4.f);
        int x = osk_hud_compass_x(in->view_yaw, b);
        if (x < 0) continue;
        int n = (int)strlen(kDir[k]);
        u32 col = k == 0 ? 0xFF60C0FFu : 0xFFE0E0E0u; /* N in gold */
        text(o, x - n * OSK_HUD_GLYPH_W / 2, COMPASS_Y + 5, col, kDir[k]);
    }
    for (u32 m = 0; m < in->marker_count && m < OSK_HUD_MAX_MARKERS; m++) {
        int x = osk_hud_compass_x(in->view_yaw, in->markers[m].bearing);
        if (x < 0) continue;
        switch (in->markers[m].kind) {
        case OSK_HUD_MARK_ENEMY: rect(o, x - 3, COMPASS_Y + COMPASS_H - 9, 7, 7, 0xFF2020E0u); break;
        case OSK_HUD_MARK_LOCATION: break; /* its picture says which: only with the art */
        case OSK_HUD_MARK_DOOR: rect(o, x - 2, COMPASS_Y + 2, 5, 5, 0xFFC0C0C0u); break;
        default: /* quest: gold chevron (two rects) */
            rect(o, x - 5, COMPASS_Y - 6, 11, 4, 0xFF40C0FFu);
            rect(o, x - 2, COMPASS_Y - 2, 5, 4, 0xFF40C0FFu);
            break;
        }
    }
    /* ---- enemy bar */
    if (in->enemy_name) h->enemy_t = 0.f;
    else h->enemy_t += in->dt;
    if (in->enemy_name) {
        int x = OSK_HUD_W / 2 - 120, y = COMPASS_Y + COMPASS_H + 28;
        f32 f = in->enemy_health < 0.f ? 0.f : in->enemy_health > 1.f ? 1.f : in->enemy_health;
        rect(o, x - 2, y - 2, 244, 10, 0xC0303030u);
        rect(o, x, y, 240, 6, 0xA0000000u);
        rect(o, x + (240 - (int)(240 * f)) / 2, y, (int)(240 * f), 6, 0xFF2020C0u);
        text_centred(o, OSK_HUD_W / 2, y - 20, 0xFFE0E0E0u, in->enemy_name);
    }
    /* ---- crosshair */
    if (in->crosshair && !in->dead) {
        int cx = OSK_HUD_W / 2, cy = OSK_HUD_H / 2;
        rect(o, cx - 9, cy - 1, 6, 2, 0xC0FFFFFFu);
        rect(o, cx + 4, cy - 1, 6, 2, 0xC0FFFFFFu);
        rect(o, cx - 1, cy - 9, 2, 6, 0xC0FFFFFFu);
        rect(o, cx - 1, cy + 4, 2, 6, 0xC0FFFFFFu);
    }
    /* ---- bars: magicka left, health centre, stamina right */
    bar(o, 40, BAR_Y, in->av[1], 0xFFD06030u, h->bar_alpha[1], 0);
    bar(o, (OSK_HUD_W - BAR_W) / 2, BAR_Y, in->av[0], 0xFF2828C8u, h->bar_alpha[0], 1);
    bar(o, OSK_HUD_W - 40 - BAR_W, BAR_Y, in->av[2], 0xFF30B848u, h->bar_alpha[2], 0);
    /* ---- weapon enchantment charge bars (above magicka / stamina) */
    if (!in->dead) {
        if (in->charge_shown[0]) bar(o, 40, BAR_Y - 18, in->charge[0], 0xFF40C8E8u, 1.f, 0);
        if (in->charge_shown[1]) bar(o, OSK_HUD_W - 40 - BAR_W, BAR_Y - 18, in->charge[1], 0xFF40C8E8u, 1.f, 0);
    }
    /* ---- texts: prompt, objective, death */
    if (in->prompt && !in->dead) {
        int steal = in->prompt_steal != 0;
        const char *p = in->prompt;
        if (!steal && strncmp(p, "~ !", 3) == 0) steal = 1;
        else if (!steal && (strncmp(p, "~ Steal", 7) == 0 || strncmp(p, "~ Pickpocket", 12) == 0)) steal = 1;
        const u32 pcol = steal ? 0xFF3838FFu : 0xFFFFFFFFu;
        text_centred(o, OSK_HUD_W / 2, OSK_HUD_H / 2 + 60, pcol, in->prompt);
    }
    if (in->objective && *in->objective) { /* right-aligned under the compass */
        int n = (int)strlen(in->objective);
        if (n > OSK_HUD_TEXT_LEN - 1) n = OSK_HUD_TEXT_LEN - 1;
        int x = OSK_HUD_W - 12 - n * OSK_HUD_GLYPH_W;
        text(o, x > 8 ? x : 8, COMPASS_Y + COMPASS_H + 70, 0xFFB0E0F0u, in->objective);
    }
    if (in->dead) text_centred(o, OSK_HUD_W / 2, OSK_HUD_H / 2 - 8, 0xFF3030FFu, "YOU DIED");
}
