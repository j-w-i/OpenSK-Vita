/* T-HUD: baked HUD (hud.osk) layout test on the real converted file. Skipped when the file is absent (it is built
 * from the user's own Skyrim data: OSK_HUD_OSK, default ~/OpenSK-Vita-data-hud2/hud.osk, the T-HUD2 bake). With OSK_HUD_PREVIEW set,
 * composites a sample frame (bars at 60/100/35 %, enemy, prompt, compass facing ~NE) to that path as a PPM over a
 * grey background so the layout can be compared with the original by eye (scratch output, never committed). */
#include "hud/hud.h"
#include <osk/hud.h>
#include "core_check.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* glyph quads in the quest update band (centre top, below the compass) */
static int in_band(const OskHudQuad *q) { return q->image == 1 && q->y > 60.f && q->y < 200.f && q->x > 250.f && q->x < 710.f; }

static u8 *load(const char *path, u32 *size) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    u8 *p = (u8 *)malloc((size_t)n);
    if (p && fread(p, 1, (size_t)n, f) != (size_t)n) {
        free(p);
        p = NULL;
    }
    fclose(f);
    *size = (u32)n;
    return p;
}

static void composite(const u8 *file, const OskHudList *l, float *img) {
    const OskHudFile *h = (const OskHudFile *)file;
    const OskHudImage *ims = (const OskHudImage *)(file + h->images_off);
    for (u32 i = 0; i < l->quad_count; i++) {
        const OskHudQuad *q = &l->quads[i];
        const OskHudImage *im = &ims[q->image];
        const u8 *px = file + im->data_off;
        float mod[4] = {(q->rgba & 255) / 255.f, ((q->rgba >> 8) & 255) / 255.f, ((q->rgba >> 16) & 255) / 255.f,
                        (q->rgba >> 24) / 255.f};
        for (int y = (int)floorf(q->y); y < (int)ceilf(q->y + q->h); y++)
            for (int x = (int)floorf(q->x); x < (int)ceilf(q->x + q->w); x++) {
                if (x < 0 || y < 0 || x >= OSK_HUD_W || y >= OSK_HUD_H) continue;
                float u = q->u0 + (x + 0.5f - q->x) / q->w * (q->u1 - q->u0);
                float v = q->v0 + (y + 0.5f - q->y) / q->h * (q->v1 - q->v0);
                int tx = (int)(u * im->width), ty = (int)(v * im->height);
                if (tx < 0 || ty < 0 || tx >= im->width || ty >= im->height) continue;
                float c[4];
                if (im->format == OSK_HUD_IMG_A8) {
                    c[0] = c[1] = c[2] = 1.f;
                    c[3] = px[(size_t)ty * im->width + tx] / 255.f;
                } else {
                    for (int k = 0; k < 4; k++) c[k] = px[((size_t)ty * im->width + tx) * 4 + k] / 255.f;
                }
                float a = c[3] * mod[3];
                float *d = &img[((size_t)y * OSK_HUD_W + x) * 3];
                for (int k = 0; k < 3; k++) d[k] = c[k] * mod[k] * a + d[k] * (1.f - a);
            }
    }
    for (u32 i = 0; i < l->rect_count; i++) {
        const OskHudRect *r = &l->rects[i];
        float a = (r->rgba >> 24) / 255.f;
        for (int y = r->y; y < r->y + r->h; y++)
            for (int x = r->x; x < r->x + r->w; x++) {
                if (x < 0 || y < 0 || x >= OSK_HUD_W || y >= OSK_HUD_H) continue;
                float *d = &img[((size_t)y * OSK_HUD_W + x) * 3];
                for (int k = 0; k < 3; k++) d[k] = ((r->rgba >> (8 * k)) & 255) / 255.f * a + d[k] * (1.f - a);
            }
    }
}

/* hud.osk as 1.5.0 made it from the Special Edition: a red bar over every meter, full and empty, and buttons twice as large */
static void test_mend(void) {
    enum { W = 256, H = 128, N = 4 };
    static const char *const names[N] = {"btn_PS3_A", "crosshair", "magicka_empty", "magicka_full"};
    const u32 px_at = (u32)(sizeof(OskHudFile) + sizeof(OskHudImage) + N * sizeof(OskHudSprite));
    const u32 size = px_at + W * H * 4u;
    u8 *b = (u8 *)calloc(1, size), *was = (u8 *)malloc(size);
    OskHudFile *h = (OskHudFile *)(void *)b;
    h->magic = OSK_HUD_FILE_MAGIC, h->version = OSK_HUD_FILE_VERSION, h->image_count = 1, h->sprite_count = N;
    h->images_off = sizeof *h, h->sprites_off = h->images_off + (u32)sizeof(OskHudImage), h->fonts_off = h->glyphs_off = px_at;
    *(OskHudImage *)(void *)(b + h->images_off) = (OskHudImage){W, H, OSK_HUD_IMG_RGBA8, 1, 0, px_at, W * H * 4u};
    OskHudSprite *s = (OskHudSprite *)(void *)(b + h->sprites_off);
    for (int i = 0; i < N; i++) snprintf(s[i].name, sizeof s[i].name, "%s", names[i]);
    s[0].w = s[0].h = 48;
    s[1].u = 60, s[1].w = s[1].h = 48;
    for (int i = 2; i < N; i++) s[i].v = (u16)(50 + 20 * (i - 2)), s[i].w = 217, s[i].h = 17, s[i].fill_x0 = 16.f, s[i].fill_x1 = 201.f;
    for (u32 i = 0; i < W * H; i++) memcpy(b + px_at + i * 4u, i / W < 50u ? "\xC8\xC8\xC8\xFF" : "\x5A\x0C\x0C\xFF", 4);
    memcpy(was, b, size);
    osk_hud_mend_art(b, size);
#define MEND_PX(i, x, y) (b + px_at + ((s[i].v + (y)) * W + s[i].u + (x)) * 4)
    CHECK(s[0].w == 24 && s[0].h == 24 && s[1].w == 48 && MEND_PX(0, 5, 5)[0] == 200);
    CHECK(MEND_PX(3, 100, 8)[2] > 2 * MEND_PX(3, 100, 8)[0]);       /* magicka is blue */
    CHECK(MEND_PX(2, 100, 8)[0] < 40 && MEND_PX(2, 100, 8)[3] < 200); /* and empty is empty */
    CHECK(!memcmp(MEND_PX(3, 5, 8), "\x5A\x0C\x0C\xFF", 4));         /* its frame is left alone */
    memcpy(was, b, size);
    osk_hud_mend_art(b, size);
    CHECK(!memcmp(was, b, size)); /* what is right stays as it is */
#undef MEND_PX
    osk_hud_set_art(NULL, 0);
    free(b), free(was);
}

/* When the picture of `m` is drawn among those of `all`, -1 not at all (`none`: the list without markers). */
static int drawn_at(OskHud *hud, OskHudInput in, const OskHudMarker *m, const OskHudMarker *all, u32 n) {
    static OskHudList none, one, list;
    in.dt = 0.f;
    in.marker_count = 0, osk_hud_build(hud, &in, &none);
    in.markers = m, in.marker_count = 1, osk_hud_build(hud, &in, &one);
    in.markers = all, in.marker_count = n, osk_hud_build(hud, &in, &list);
    u32 k = 0;
    while (k < none.quad_count && !memcmp(&none.quads[k], &one.quads[k], sizeof one.quads[k])) k++;
    for (u32 i = 0; one.quad_count > none.quad_count && i < list.quad_count; i++)
        if (!memcmp(&list.quads[i], &one.quads[k], sizeof one.quads[k])) return (int)i;
    return -1;
}

static f32 clamp_pct(f32 v) { return v < 0.f ? 0.f : v > 1.f ? 100.f : v * 100.f; }
int main(void) {
    test_mend();
    char def[512];
    const char *path = getenv("OSK_HUD_OSK");
    if (!path) {
        snprintf(def, sizeof def, "%s/OpenSK-Vita-data-hud2/hud.osk", getenv("HOME") ? getenv("HOME") : ".");
        path = def;
    }
    u32 size = 0;
    u8 *file = load(path, &size);
    if (!file) {
        printf("hud_art_test: %s not present, skipped\n", path);
        return 0;
    }
    CHECK(osk_hud_set_art(file, size) == 0);
    CHECK(osk_hud_art() == file);
    CHECK(osk_hud_set_art(file, 16) == -1); /* truncated */
    CHECK(osk_hud_art() == NULL);
    CHECK(osk_hud_set_art(file, size) == 0);

    static OskHud hud;
    static OskHudList list;
    osk_hud_init(&hud);
    OskHudMarker mk[2] = {{0.9f, OSK_HUD_MARK_QUEST, 0, 0, 0}, {0.5f, OSK_HUD_MARK_ENEMY, 0, 0, 0}};
    OskHudInput in;
    memset(&in, 0, sizeof in);
    in.dt = 1.f / 30.f;
    in.view_yaw = 0.7f;
    in.av[0] = 0.6f;
    in.av[1] = 1.f;
    in.av[2] = 0.35f;
    in.crosshair = 1;
    in.in_combat = 1;
    in.prompt = "~ Open Riverwood Trader";
    in.objective = "Talk to Lucan Valerius";
    in.enemy_name = "Bandit Outlaw";
    in.enemy_health = 0.45f;
    in.markers = mk;
    in.marker_count = 2;
    in.location = "Riverwood";
    for (int i = 0; i < 30; i++) osk_hud_build(&hud, &in, &list); /* bars fade in */
    CHECK(list.quad_count > 40);
    CHECK(list.text_count == 0);
    /* all quads on screen-ish and inside their images */
    for (u32 i = 0; i < list.quad_count; i++) {
        const OskHudQuad *q = &list.quads[i];
        CHECK(q->u0 >= 0.f && q->u1 <= 1.0001f && q->v0 >= 0.f && q->v1 <= 1.0001f);
        CHECK(q->x > -64.f && q->x + q->w < OSK_HUD_W + 64.f && q->y > -64.f && q->y + q->h < OSK_HUD_H + 64.f);
    }
    /* compass strip: facing changes the strip uv, the frame does not move */
    u32 n0 = list.quad_count;
    float u_first = 0.f;
    for (u32 i = 0; i < n0; i++)
        if (list.quads[i].image == 0 && list.quads[i].h < 20.f && list.quads[i].y < 80.f) {
            u_first = list.quads[i].u0;
            break;
        }
    in.view_yaw = 2.0f;
    osk_hud_build(&hud, &in, &list);
    float u_second = -1.f;
    for (u32 i = 0; i < list.quad_count; i++)
        if (list.quads[i].image == 0 && list.quads[i].h < 20.f && list.quads[i].y < 80.f) {
            u_second = list.quads[i].u0;
            break;
        }
    CHECK(fabsf(u_first - u_second) > 1e-3f);
    CHECK(osk_hud_text_width("$EverywhereMediumFont", 16.f, "Riverwood") > 30.f);
    in.view_yaw = 0.7f;
    /* a foe in front of a camp: his dot is on top of its picture, whatever the order; what a quest points at is on top of both */
    const OskHudMarker stack[3] = {{0.5f, OSK_HUD_MARK_ENEMY, 0, 0, 0}, {0.5f, OSK_HUD_MARK_QUEST, 0, 0, 0}, {0.5f, OSK_HUD_MARK_LOCATION, 5, 0, 0}};
    const int foe = drawn_at(&hud, in, &stack[0], stack, 3), quest = drawn_at(&hud, in, &stack[1], stack, 3), place = drawn_at(&hud, in, &stack[2], stack, 3);
    CHECK(place >= 0 && foe > place && quest > foe);
    osk_hud_build(&hud, &in, &list);
    /* quest update: "STARTED: BEFORE THE STORM" letters (one per 24 fps frame, 65 frames each), then the objective
     * line slides in for 126 frames, then nothing */
    {
        u32 base = 0;
        for (u32 i = 0; i < list.quad_count; i++) base += in_band(&list.quads[i]);
        CHECK(base == 0); /* nothing else draws glyphs in the quest update band */
        const char *objs[1] = {"Talk to Hadvar in Riverwood"};
        CHECK(osk_hud_quest_update(&hud, "Before the Storm", "Started", objs, 1) == 0);
        CHECK(osk_hud_quest_update(&hud, NULL, NULL, NULL, 0) == 0); /* nothing to show: ignored */
        CHECK(hud.note_count == 1);
        in.dt = 1.f / 24.f;
        u32 title_peak = 0, obj_peak = 0;
        f32 title_y0 = 1e9f, title_y1 = -1e9f, obj_y0 = 1e9f, obj_x0 = 1e9f, obj_x1 = -1e9f, t_x0 = 1e9f, t_x1 = -1e9f;
        const u32 title_len = (u32)strlen("Started: Before the Storm");
        for (u32 f = 0; f < title_len + 65 + 126 + 4; f++) {
            osk_hud_build(&hud, &in, &list);
            u32 extra = 0;
            for (u32 i = 0; i < list.quad_count; i++) extra += in_band(&list.quads[i]);
            if (f < title_len + 64) {
                if (extra > title_peak) title_peak = extra;
                for (u32 i = 0; i < list.quad_count; i++) {
                    const OskHudQuad *q = &list.quads[i];
                    if (!in_band(q)) continue;
                    if (q->y < title_y0) title_y0 = q->y;
                    if (q->y + q->h > title_y1) title_y1 = q->y + q->h;
                    if (q->x < t_x0) t_x0 = q->x;
                    if (q->x + q->w > t_x1) t_x1 = q->x + q->w;
                }
            } else if (f > title_len + 65 + 30 && f < title_len + 65 + 110) {
                if (extra > obj_peak) obj_peak = extra;
                for (u32 i = 0; i < list.quad_count; i++) {
                    const OskHudQuad *q = &list.quads[i];
                    if (!in_band(q)) continue;
                    if (q->y < obj_y0) obj_y0 = q->y;
                    if (q->x < obj_x0) obj_x0 = q->x;
                    if (q->x + q->w > obj_x1) obj_x1 = q->x + q->w;
                }
            }
        }
        printf("quest update: title %u glyphs y %.1f..%.1f x %.1f..%.1f, objective %u glyphs top %.1f x %.1f..%.1f\n",
               title_peak, title_y0, title_y1, t_x0, t_x1, obj_peak, obj_y0, obj_x0, obj_x1);
        CHECK(title_peak == 22);                                      /* letters, no spaces */
        CHECK(obj_peak == 23);
        /* T-HUD2: QuestUpdateBaseInstance moves with the compass Lock("T") (stage dy -37.67 = -28.25 px) */
        CHECK(title_y0 > 80.f && title_y1 < 130.f);                   /* original: letter clip top at stage 151.7 */
        CHECK(obj_y0 > 62.f && obj_y0 < 80.f);                        /* original: position one, stage y 123 */
        CHECK(fabsf((obj_x0 + obj_x1) * 0.5f - OSK_HUD_W * 0.5f) < 8.f); /* centred */
        CHECK(fabsf((t_x0 + t_x1) * 0.5f - OSK_HUD_W * 0.5f) < 24.f);
        u32 left = 0;
        for (u32 i = 0; i < list.quad_count; i++) left += in_band(&list.quads[i]);
        CHECK(hud.note_count == 0 && left == 0);
        const char *pt = getenv("OSK_HUD_PREVIEW_NOTE_FRAME"); /* preview at this frame of a fresh note */
        if (pt) {
            osk_hud_quest_update(&hud, "Before the Storm", "Started", objs, 1);
            for (int f = 0; f <= atoi(pt); f++) osk_hud_build(&hud, &in, &list);
        }
    }
    /* T-HUD2 elements */
    {
        OskHudInput e = in;
        e.markers = NULL;
        e.marker_count = 0;
        e.enemy_name = NULL;
        e.prompt = NULL;
        e.objective = NULL;
        e.location = NULL;
        e.dt = 1.f / 24.f;
        /* charge meters: left/right, original corners (bottom left/right, above the magicka/stamina bars) */
        e.charge_shown[0] = e.charge_shown[1] = 1;
        e.charge[0] = 0.5f;
        e.charge[1] = 1.f;
        for (int i = 0; i < 40; i++) osk_hud_build(&hud, &e, &list);
        u32 lower_left = 0, lower_right = 0;
        for (u32 i = 0; i < list.quad_count; i++) {
            const OskHudQuad *q = &list.quads[i];
            if (q->image != 0 || q->y < 470.f || q->y > 500.f) continue;
            if (q->x < 300.f) lower_left++;
            if (q->x > 650.f) lower_right++;
        }
        CHECK(lower_left > 0 && lower_right > 0);
        e.charge_shown[0] = e.charge_shown[1] = 0;
        for (int i = 0; i < 60; i++) osk_hud_build(&hud, &e, &list);
        /* messages: top left, newest at the top, at most 4 shown */
        for (int k = 0; k < 6; k++) CHECK(osk_hud_message(&hud, "Iron Sword added") == 0);
        f32 mx0 = 1e9f, my0 = 1e9f, my1 = -1e9f;
        for (int i = 0; i < 40; i++) osk_hud_build(&hud, &e, &list);
        for (u32 i = 0; i < list.quad_count; i++) {
            const OskHudQuad *q = &list.quads[i];
            if (q->image != 1 || q->x > 300.f || q->y > 200.f) continue;
            if (q->x < mx0) mx0 = q->x;
            if (q->y < my0) my0 = q->y;
            if (q->y + q->h > my1) my1 = q->y + q->h;
        }
        printf("messages: x0 %.1f y %.1f..%.1f shown %u\n", mx0, my0, my1, hud.msg_shown_n);
        CHECK(mx0 > 8.f && mx0 < 20.f && my0 > 8.f && my0 < 24.f);
        CHECK(hud.msg_shown_n <= OSK_HUD_MSG_SHOWN);
        for (int i = 0; i < 24 * 30; i++) osk_hud_build(&hud, &e, &list);
        CHECK(hud.msg_shown_n == 0 && hud.msg_qn == 0);
        /* skill / level up: title in the quest band, then the level meter */
        CHECK(osk_hud_skill_update(&hud, "One-Handed", 16, 0.2f, 0.8f) == 0);
        u32 peak = 0;
        for (int i = 0; i < 24 * 6; i++) {
            osk_hud_build(&hud, &e, &list);
            u32 n = 0;
            for (u32 k = 0; k < list.quad_count; k++) n += in_band(&list.quads[k]) || list.quads[k].image == 0;
            if (n > peak) peak = n;
        }
        CHECK(peak > 0);
        for (int i = 0; i < 24 * 20; i++) osk_hud_build(&hud, &e, &list);
        CHECK(hud.note_count == 0);
        /* a word of power: the shout's name and the word in dragon letters under it, which stay longer */
        CHECK(osk_hud_shout_update(&hud, "Unrelenting Force", "Fus") == 0 && hud.note_count == 1);
        u32 under = 0;
        int last = 0;
        for (int i = 0; i < 24 * 12 && hud.note_count; i++) {
            osk_hud_build(&hud, &e, &list);
            u32 n = 0;
            for (u32 k = 0; k < list.quad_count; k++) n += list.quads[k].image == 1 && list.quads[k].y > 122.f && list.quads[k].y < 170.f && list.quads[k].x > 380.f && list.quads[k].x < 580.f;
            if (n > under) under = n;
            if (n) last = i;
        }
        printf("word of power: %u letters under the title, the last gone after %d steps\n", under, last);
        CHECK(under == 3 && hud.note_count == 0);
        /* subtitle: centred, bottom aligned, wraps */
        static OskHudList sub;
        memset(&sub, 0, sizeof sub);
        CHECK(osk_hud_subtitle(&sub, NULL, "Hey, you. You're finally awake. You were trying to cross the border, right? Walked "
                                     "right into that Imperial ambush, same as us, and that thief over there.") == 2);
        f32 sx0 = 1e9f, sx1 = -1e9f, sy0 = 1e9f, sy1 = -1e9f;
        for (u32 i = 0; i < sub.quad_count; i++) {
            const OskHudQuad *q = &sub.quads[i];
            if (q->x < sx0) sx0 = q->x;
            if (q->x + q->w > sx1) sx1 = q->x + q->w;
            if (q->y < sy0) sy0 = q->y;
            if (q->y + q->h > sy1) sy1 = q->y + q->h;
        }
        printf("subtitle: x %.1f..%.1f y %.1f..%.1f %u glyphs\n", sx0, sx1, sy0, sy1, sub.quad_count);
        CHECK(sub.quad_count > 100);
        CHECK(fabsf((sx0 + sx1) * 0.5f - OSK_HUD_W * 0.5f) < 12.f && sx1 - sx0 <= 602.f);
        CHECK(sy1 > 440.f && sy1 < 475.f && sy1 - sy0 > 30.f); /* two lines */
        { /* whose line it is, in grey before it */
            static OskHudList named;
            memset(&named, 0, sizeof named);
            CHECK(osk_hud_subtitle(&named, "Lydia", "Be careful, there's a trap.") == 1);
            u32 grey = 0, white = 0, name_last = 1;
            for (u32 i = 0; i < named.quad_count; i++) {
                if ((named.quads[i].rgba & 0xFFFFFFu) == 0x888888u) grey++, name_last = white == 0;
                else if (named.quads[i].rgba & 0xFFFFFFu) white++;
            }
            CHECK(grey == 5 && white == 24 && name_last); /* no quads for spaces */
        }
        /* cost accounting */
        u32 draws = 0, nq = 0;
        f32 fill = 0.f;
        osk_hud_list_cost(&sub, &draws, &nq, &fill);
        CHECK(draws == 1 && nq == sub.quad_count && fill > 0.f);
        /* issue #4: larger subtitles (a larger baked font, a wider box, the same bottom centre) and HUD */
        const f32 h1 = sy1 - sy0;
        osk_hud_set_scale(1.5f, 1.5f);
        memset(&sub, 0, sizeof sub);
        const int lines = osk_hud_subtitle(&sub, NULL, "Hey, you. You're finally awake. You were trying to cross the border, right? "
                                                 "Walked right into that Imperial ambush, same as us, and that thief over there.");
        CHECK(lines >= 2 && lines <= 3);
        sx0 = 1e9f, sx1 = -1e9f, sy0 = 1e9f, sy1 = -1e9f;
        for (u32 i = 0; i < sub.quad_count; i++) {
            const OskHudQuad *q = &sub.quads[i];
            sx0 = fminf(sx0, q->x), sx1 = fmaxf(sx1, q->x + q->w), sy0 = fminf(sy0, q->y), sy1 = fmaxf(sy1, q->y + q->h);
        }
        printf("subtitle x1.5: %d lines, x %.1f..%.1f y %.1f..%.1f\n", lines, sx0, sx1, sy0, sy1);
        CHECK(sx0 >= 0.f && sx1 <= OSK_HUD_W && fabsf((sx0 + sx1) * 0.5f - OSK_HUD_W * 0.5f) < 16.f);
        CHECK(sy1 < 475.f && (sy1 - sy0) / (f32)lines > h1 / 2.f * 1.3f); /* taller lines, still above the meters */
        {
            static OskHudList big;
            OskHudInput b = in;
            osk_hud_build(&hud, &b, &big);
            f32 cx0 = 1e9f, cx1 = -1e9f;
            for (u32 i = 0; i < big.quad_count; i++)
                if (big.quads[i].image == 0 && big.quads[i].y < 60.f) cx0 = fminf(cx0, big.quads[i].x), cx1 = fmaxf(cx1, big.quads[i].x + big.quads[i].w);
            printf("compass x1.5: x %.1f..%.1f\n", cx0, cx1);
            CHECK(cx1 - cx0 > 274.f * 1.4f && fabsf((cx0 + cx1) * 0.5f - OSK_HUD_W * 0.5f) < 4.f);
        }
        if (!getenv("OSK_HUD_PREVIEW_SCALE")) osk_hud_set_scale(1.f, 1.f);
    }
    { /* HOST cost of a busy frame: every element + subtitle + 4 messages + a quest note (printed, not checked) */
        OskHudInput b = in;
        b.sneaking = 1;
        b.detection = 0.5f;
        b.sneak_label = "[CAUTION]";
        b.charge_shown[0] = b.charge_shown[1] = 1;
        b.charge[0] = b.charge[1] = 0.6f;
        b.ammo_shown = 1;
        b.ammo_name = "Iron Arrow";
        b.ammo_count = 12;
        b.item_info = 1;
        b.item_weight = 9.f;
        b.item_value = 25;
        b.has_shout = 1;
        b.shout = 0.4f;
        b.subtitle = "Hey, you. You're finally awake. You were trying to cross the border, right? Walked right into that "
                     "Imperial ambush, same as us, and that thief over there.";
        const char *objs[1] = {"Talk to Hadvar in Riverwood"};
        osk_hud_quest_update(&hud, "Before the Storm", "Started", objs, 1);
        for (int k = 0; k < 4; k++) osk_hud_message(&hud, "Iron Sword added");
        for (int i = 0; i < 40; i++) osk_hud_build(&hud, &b, &list);
        clock_t c0 = clock();
        const int N = 2000;
        for (int i = 0; i < N; i++) {
            b.av[0] = 0.3f + 0.2f * (f32)(i & 15) / 15.f; /* a meter that keeps changing */
            osk_hud_build(&hud, &b, &list);
        }
        double us = (double)(clock() - c0) * 1e6 / CLOCKS_PER_SEC / N;
        u32 draws = 0, nq = 0;
        f32 fill = 0.f;
        osk_hud_list_cost(&list, &draws, &nq, &fill);
        printf("busy frame (HOST): %u quads, %u draws, fill %.0f px (%.1f%% of the screen), build %.1f us\n", nq, draws,
               (double)fill, (double)fill * 100.0 / (OSK_HUD_W * OSK_HUD_H), us);
        while (hud.note_count) osk_hud_build(&hud, &b, &list);
    }
    for (int i = 0; i < 30; i++) osk_hud_build(&hud, &in, &list); /* the sample frame again for the preview */
    { /* Survival Mode: each bar has lost a part, and it is cold. All of it goes at once when the mode is switched off. */
        OskHudInput s = in;
        s.survival = 1, s.temperature = 3, s.penalty[0] = .3f, s.penalty[1] = .2f, s.penalty[2] = .5f;
        const OskHudFile *hf = (const OskHudFile *)(const void *)file;
        const OskHudSprite *sp = (const OskHudSprite *)(const void *)(file + hf->sprites_off);
        u32 have = 0;
        for (u32 i = 0; i < hf->sprite_count; i++) have += !strncmp(sp[i].name, "penalty_", 8) || !strcmp(sp[i].name, "temp_cold");
        const u32 before = list.quad_count;
        for (int i = 0; i < 300; i++) osk_hud_build(&hud, &s, &list);
        CHECK(list.quad_count == before + (have == 4 ? 5u : 0u)); /* (health loses on both sides) */
        CHECK(fabsf(hud.pct[2] - clamp_pct(in.av[2]) * .5f) < .1f && hud.temp_f == 60.f && fabsf(hud.loss[0] - 30.f) < .01f);
        const int keep = getenv("OSK_HUD_PREVIEW_SURVIVAL") != NULL;
        for (int i = 0; !keep && i < 300; i++) osk_hud_build(&hud, &in, &list);
        CHECK(keep || (hud.loss[0] == 0.f && hud.temp_f == 40.f));
    }
    if (getenv("OSK_HUD_PREVIEW_SUBTITLE")) { /* the sample frame with a subtitle, over a light (snow) and a dark half */
        OskHudInput s = in;
        s.subtitle = "Hey, you. You're finally awake. You were trying to cross the border, right? Walked right into that "
                     "Imperial ambush, same as us, and that thief over there.";
        for (int i = 0; i < 30; i++) osk_hud_build(&hud, &s, &list);
        if (getenv("OSK_HUD_PREVIEW_SPEAKER")) { /* what somebody nearby says, the name before it */
            s.subtitle = NULL;
            for (int i = 0; i < 30; i++) osk_hud_build(&hud, &s, &list);
            osk_hud_subtitle(&list, getenv("OSK_HUD_PREVIEW_SPEAKER"), getenv("OSK_HUD_PREVIEW_SUBTITLE"));
        }
    }
    const char *pv = getenv("OSK_HUD_PREVIEW");
    if (pv) {
        float *img = (float *)malloc(sizeof(float) * OSK_HUD_W * OSK_HUD_H * 3);
        const int light = getenv("OSK_HUD_PREVIEW_SUBTITLE") != NULL;
        for (int i = 0; i < OSK_HUD_W * OSK_HUD_H; i++) {
            const float k = light && i % OSK_HUD_W < OSK_HUD_W / 2 ? 2.f : 1.f;
            img[i * 3 + 0] = 0.36f * k;
            img[i * 3 + 1] = 0.42f * k;
            img[i * 3 + 2] = 0.47f * k;
        }
        composite(file, &list, img);
        FILE *f = fopen(pv, "wb");
        if (f) {
            fprintf(f, "P6\n%d %d\n255\n", OSK_HUD_W, OSK_HUD_H);
            for (int i = 0; i < OSK_HUD_W * OSK_HUD_H * 3; i++) fputc((int)(fminf(1.f, img[i]) * 255.f + 0.5f), f);
            fclose(f);
        }
        free(img);
    }
    osk_hud_set_art(NULL, 0);
    free(file);
    printf("hud_art_test: %u quads\n", list.quad_count);
    return 0;
}
