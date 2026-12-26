/* See ui_loading.h. */
#include "ui/ui_loading.h"

#include <math.h>
#include <string.h>

#include <osk/records_ui.h>

#include "asset/pak.h"
#include "core/log.h"
#include "core/profile.h"
#include "game/rec_lookup.h"
#include "game/skills.h"
#include "quest/quest.h"
#include "ui/ui_data.h"
#include "ui/ui_model.h"
#include "ui/ui_swf.h"
#include "ui/ui_swf_int.h"

#include "ui/ui_loading_marks.inc.h"

#define W ui_swf

static struct {
    int tried, state, over;
    OskRecLookup tab;
    OskRecLscr row;
    char text[1024];
    f32 t, turn;
    u32 seed, next;
    OskUiScene scene;
} D;

/* ---- which one ---- */
static f32 random01(void) {
    D.seed = D.seed * 1664525u + 1013904223u;
    return (f32)(D.seed >> 8) * (1.f / 16777216.f);
}
/* The conditions loading screens have; one this does not know fails. */
static int holds(const u32 c[OSK_REC_COND_U32], const OskUiContext *ctx) {
    const OskQuestSys *qs = ctx->quests;
    f32 v, w;
    switch (c[2] & 0xFFFFu) {
    case 77: v = floorf(random01() * 100.f); break; /* GetRandomPercent */
    case 58: v = qs ? (f32)osk_quest_get_stage(qs, c[3]) : 0; break;
    case 59: v = qs ? (f32)osk_quest_stage_done(qs, c[3], c[4]) : 0; break;
    case 543: v = qs ? (f32)osk_quest_is_completed(qs, c[3]) : 0; break;
    case 359: v = qs ? (f32)osk_quest_location_in(qs, osk_quest_player_location(qs), c[3]) : 0; break;
    default: return 0;
    }
    memcpy(&w, &c[1], 4);
    switch (c[0] >> 5 & 7) {
    case 0: return v == w;
    case 1: return v != w;
    case 2: return v > w;
    case 3: return v >= w;
    case 4: return v < w;
    default: return v <= w;
    }
}
static int passes(const OskRecLscr *r, const OskUiContext *ctx) {
    u32 c[16][OSK_REC_COND_U32];
    const u32 n = osk_rec_lookup_list(&D.tab, r->conds, OSK_REC_COND_U32, c[0], OSK_ARRAY_COUNT(c));
    int any = 0; /* of those joined by OR */
    for (u32 i = 0; i < n; i++) {
        any |= holds(c[i], ctx);
        if ((c[i][0] & 1) && i + 1 < n) continue;
        if (!any) return 0;
        any = 0;
    }
    return 1;
}
static int choose(const OskUiContext *ctx) {
    if (!D.tried) {
        D.tried = 1;
        osk_rec_lookup_open(&D.tab, OSK_FOURCC('L', 'S', 'C', 'R'));
    }
    memset(&D.row, 0, sizeof D.row);
    if (!D.tab.ok) return 0;
    if (D.next && osk_rec_lookup_row(&D.tab, D.next, &D.row, sizeof D.row)) return 1;
    D.seed ^= (u32)osk_time_us();
    u32 n = 0;
    for (u32 i = 0; i < D.tab.hdr.count; i++) {
        OskRecLscr r;
        if (!osk_rec_lookup_row_at(&D.tab, i, &r, sizeof r) || !r.model_key || !osk_assets_find(r.model_key, NULL) || !passes(&r, ctx)) continue;
        if ((u32)(random01() * (f32)++n) == 0) D.row = r;
    }
    return n > 0;
}

/* ---- where it stands ---- */
/* Skyrim's scene is seen along -y from (-50, 600, 80), as its settings say: here the world is turned half around. The rest
 * is fitted to its pictures of two models (a helmet, a Khajiit; within a few pixels): the field of view, how much the
 * camera looks down, a little turn both have, and where the camera's way starts from. */
static const f32 k_base[3] = {57.5f, -300, 14.6f};
#define HALF_TAN 0.2f
#define LOOK_DOWN 0.085f
#define TURN 0.106f
#define START_S 8.f /* our loads are shorter: on the camera's way from here */
#define TURN_SPEED 3.f
static const f32 k_fog[12] = {-1, 0, 0, 50, 0, -0.9912f, 0.1322f, -605.3f, 0, 0.1322f, 0.9912f, 0};

/* The mark of the model shown, NULL = none: a statue or a creature, which stands as it is. */
static const u16 *mark(u64 key) {
    u32 lo = 0, hi = OSK_ARRAY_COUNT(k_marks);
    while (lo < hi) {
        const u32 at = (lo + hi) / 2;
        if (k_marks[at].key < key) lo = at + 1;
        else hi = at;
    }
    return lo < OSK_ARRAY_COUNT(k_marks) && k_marks[lo].key == key ? k_marks[lo].rot : NULL;
}

static void place(f32 out[12]) {
    const f32 q = 1.f - (D.t < 27.f ? D.t : 27.f) / 30.f, u = q * q, c = cosf(LOOK_DOWN), s = sinf(LOOK_DOWN), deg = 0.0174533f;
    f32 at[3];
    for (int i = 0; i < 3; i++) at[i] = k_base[i] + D.row.to[i] + (D.row.from[i] - D.row.to[i]) * u - (i < 2 ? -D.row.offset[i] : D.row.offset[i]);
    /* about z, then y, then x, all clockwise, a thing from the item menus from how it stands in those (they are seen from the
     * other side); then the whole about the vertical */
    const u16 *m = mark(D.row.model_key);
    f32 a[3];
    for (int i = 0; i < 3; i++) a[i] = -D.row.rot[i] * deg - (m ? (f32)m[i] * 0.001f : 0.f);
    const f32 v = TURN - D.turn + (m ? 3.1415927f : 0.f), cv = cosf(v), sv = sinf(v), k = D.row.scale;
    const f32 cx = cosf(a[0]), sx = sinf(a[0]), cy = cosf(a[1]), sy = sinf(a[1]), cz = cosf(a[2]), sz = sinf(a[2]);
    const f32 p[3][3] = {{cy * cz, -cy * sz, sy}, {sx * sy * cz + cx * sz, cx * cz - sx * sy * sz, -sx * cy}, {sx * sz - cx * sy * cz, cx * sy * sz + sx * cz, cx * cy}};
    f32 r[3][4];
    for (int j = 0; j < 3; j++) r[0][j] = k * (cv * p[0][j] - sv * p[1][j]), r[1][j] = k * (sv * p[0][j] + cv * p[1][j]), r[2][j] = k * p[2][j];
    for (int i = 0; i < 3; i++) r[i][3] = -at[i];
    for (int j = 0; j < 4; j++) {
        out[j] = -r[0][j];
        out[4 + j] = -(r[1][j] * c - r[2][j] * s);
        out[8 + j] = r[2][j] * c + r[1][j] * s;
    }
}

/* ---- the movie ---- */
static void menu_open(void) {
    swfm_call("InitExtensions", 0, NULL);
    swfm_call("Menu_mc.FadeInMenu", 0, NULL);
    D.over = 0;
}
static void menu_request(const char *n, SwfVal id, int argc, const SwfVal *argv) {
    (void)argc, (void)argv;
    if (!strcmp(n, "RequestPlayerInfo")) {
        const OskPlayerSkills *s = W.ctx->skills;
        const f32 need = s ? osk_skills_level_xp_needed(s) : 0;
        SwfVal a[2] = {swf_num(s ? s->level : 1), swf_num(need > 0 ? (double)(s->level_xp / need * 100.f) : 0)};
        swf_respond(W.p, id, 2, a);
    } else if (!strcmp(n, "RequestLoadingText")) {
        SwfVal a = swfm_str(D.text);
        swf_respond(W.p, id, 1, &a);
    }
}
static int menu_buttons(u32 pressed) {
    (void)pressed;
    return 1;
}
static void menu_tick(f32 dt) {
    (void)dt;
    if (D.state == OSK_UI_LOAD_ON) {
        if (D.over) swfm_call("Menu_mc.FadeInMenu", 0, NULL);
        D.over = 0;
        return;
    }
    if (!D.over++) swfm_call("Menu_mc.FadeOutMenu", 0, NULL);
    if (D.state == OSK_UI_LOAD_NONE) swfm_go(OSK_UI_NONE);
}
const SwfMenu swf_menu_loading = {menu_open, menu_request, menu_buttons, menu_tick};

void osk_ui_loading_next(u32 lscr) { D.next = lscr; }

int osk_ui_loading_tick(int state, OskInput *in, const OskUiContext *ctx, f32 dt) {
    if (osk_ui_screen() != OSK_UI_NONE) state = OSK_UI_LOAD_NONE;
    const int was = D.state;
    if (state != was) {
        D.state = state;
        if (was == OSK_UI_LOAD_NONE && state != OSK_UI_LOAD_OVER) {
            if (!choose(ctx)) memset(&D.row, 0, sizeof D.row);
            D.scene.model = D.row.model_key;
            D.scene.half_tan = HALF_TAN;
            memcpy(D.scene.fog, k_fog, sizeof k_fog);
            D.t = START_S;
            D.turn = 0;
        }
        if (state == OSK_UI_LOAD_ON) {
            D.text[0] = 0;
            if (D.row.text) ui_stru(D.row.text, D.text, sizeof D.text); /* may read the card: the game stands still now */
            OSK_LOGI("loading screen: %s", D.text);
        }
    }
    /* the table missing: nothing of this */
    const int up = D.tab.ok && state == OSK_UI_LOAD_ON;
    D.scene.shown = up;
    if (up) {
        D.t += dt;
        f32 turn = D.turn - (in->lx + in->rx) * TURN_SPEED * dt; /* its front goes where the sticks point, twice as fast with both */
        const f32 lo = D.row.yaw_range[0] * 0.0174533f, hi = D.row.yaw_range[1] * 0.0174533f;
        D.turn = hi - lo > 6.28f ? turn : turn < lo ? lo : turn > hi ? hi : turn;
        place(D.scene.world);
    }
    osk_ui_model_scene(D.tab.ok && state != OSK_UI_LOAD_NONE ? &D.scene : NULL);
    if (state != OSK_UI_LOAD_NONE || was != OSK_UI_LOAD_NONE) osk_ui_swf_overlay(OSK_UI_LOADING, up, in, ctx, dt);
    return state != OSK_UI_LOAD_NONE;
}
