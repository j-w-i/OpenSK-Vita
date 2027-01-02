/* The skills menu: Skyrim's statsmenu movie in front of its sky (skillsky.osk), the skills' perk trees as stars on a ring
 * around the viewer (as a werewolf or vampire lord that form's perks alone); and the level-up question over it. Units and camera measured on the original's screen. */
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <osk/skillsky.h>

#include "core/log.h"
#include "game/skills.h"
#include "platform/file.h"
#include "platform/thread.h"
#include "ui/ui_data.h"
#include "ui/ui_internal.h"
#include "ui/ui_swf_int.h"

#define W ui_swf
#define SKILLS OSK_SKILL_COUNT
#define MAX_NODES 20
#define MAX_LINKS 24
#define MAX_RANKS 6
#define RAD 0.017453293f

static const u8 k_ring[SKILLS] = {17, 4, 5, 3, 1, 0, 2, 6, 9, 8, 7, 11, 10, 15, 13, 14, 16, 12}; /* every 20 degrees, clockwise */

typedef struct Node {
    u32 perk[MAX_RANKS];
    u8 ranks, owned, next, open; /* next: first unowned rank (0..ranks); open: next rank's requirements are met */
    f32 right, out, up;          /* up: grid units */
} Node;
typedef struct Tree {
    Node n[MAX_NODES];
    u8 link[MAX_LINKS][2];
    u32 nn, nl, first;
} Tree;

static struct {
    Tree *tree; /* [SKILLS], ring order; as a werewolf or vampire lord that form's alone */
    u32 form;   /* its AVIF, 0 = the skills */
    int at;     /* the skill in front */
    f32 yaw;    /* degrees; runs on past 360 */
    int perks, sel;
    f32 way, k, t; /* way there, 0 the ring .. 1 among the perk stars; the same eased; seconds open */
    f32 r, o, u; /* the star the camera is at */
    u32 rev;
    u32 ask;    /* the perk of the open question */
    int ask_leg_ring; /* ring index for Legendary skill confirmation (-1 none) */
    int (*take_fn)(u32 perk); /* captured when opening confirmation box (safe across frames) */
    int shown;  /* names are up */
} V;

/* ---- the sky's file: read on a thread ---- */
static struct {
    OskFile f;
    OskThread *th;
    atomic_int read; /* 0 reading, 1 read, -1 failed */
    int busy, ready, forms; /* forms: it is their sky */
    u8 *px;
    u32 size;
    OskSkillArt art[SKILLS];
    int img[OSK_SKILLSKY_IMAGES];
} F;
/* Where a tree stands on the ring, in degrees. The forms have a sky of their own (skillsky_forms.osk): the wolf's moon ahead,
 * the vampire opposite. */
static f32 ring_deg(int ring) { return V.form ? V.form == UI_TREE_VLORD ? 180.f : 0.f : 20.f * (f32)ring; }
static int sky_reader(void *arg) {
    u32 at = 0;
    (void)arg;
    while (at < F.size) {
        const u32 n = F.size - at < 64u << 10 ? F.size - at : 64u << 10;
        if (osk_file_read_at(&F.f, at, F.px + at, n) != (s64)n) break;
        at += n;
    }
    atomic_store(&F.read, at == F.size ? 1 : -1);
    return 0;
}
static void sky_start(void) {
    char path[300];
    snprintf(path, sizeof path, "%sskillsky%s.osk", ui_swf_root(), V.form ? "_forms" : "");
    int there = osk_file_open(&F.f, path) == OSK_OK;
    F.forms = there && V.form;
    if (!there && V.form) snprintf(path, sizeof path, "%sskillsky.osk", ui_swf_root()), there = osk_file_open(&F.f, path) == OSK_OK;
    if (!there && osk_file_open(&F.f, "ux0:data/opensk/skillsky.osk") != OSK_OK) return;
    F.size = (u32)osk_file_size(&F.f);
    F.px = F.size > sizeof(OskSkillSkyHeader) && F.size < 8u << 20 ? malloc(F.size) : NULL;
    F.busy = 1;
    atomic_store(&F.read, F.px ? 0 : -1);
    if (F.px && !(F.th = osk_thread_create("osk_menu_sky", sky_reader, NULL, OSK_PRIO_LOW, OSK_CORE_ANY, 0))) sky_reader(NULL);
}
static void sky_end_read(void) {
    if (!F.busy) return;
    if (F.th) osk_thread_join(F.th);
    F.th = NULL;
    F.busy = 0;
    osk_file_close(&F.f);
}
static void sky_poll(void) {
    if (!F.busy || !atomic_load(&F.read)) return;
    sky_end_read();
    const OskSkillSkyHeader *h = (const OskSkillSkyHeader *)(const void *)F.px;
    int ok = atomic_load(&F.read) > 0 && h->magic == OSK_SKILLSKY_MAGIC && h->version == OSK_SKILLSKY_VERSION && h->size == F.size;
    for (u32 i = 0; ok && i < OSK_SKILLSKY_IMAGES; i++) {
        const u32 bytes = h->image[i].w * h->image[i].h; /* BC3 */
        ok = h->image[i].w <= 4096 && h->image[i].h <= 4096 && h->image[i].at <= F.size && bytes <= F.size - h->image[i].at;
        SwfImage im = {h->image[i].w, h->image[i].h, 2, F.px + (ok ? h->image[i].at : 0)};
        ok = ok && (F.img[i] = ui_swf_image(&im)) > 0;
    }
    if (ok) memcpy(F.art, h->art, sizeof F.art);
    else OSK_LOGW("menu: skillsky.osk cannot be used");
    F.ready = ok;
    free(F.px);
    F.px = NULL;
}
static void sky_close(void) {
    sky_end_read();
    for (int i = 0; i < OSK_SKILLSKY_IMAGES; i++)
        if (F.img[i] > 0) ui_swf_image_free(F.img[i]);
    free(F.px);
    memset(&F, 0, sizeof F);
}

/* ---- perks ---- */
static int trees(void) { return V.form ? 1 : SKILLS; }
static u32 avif_of(int ring) { return V.form ? V.form : 0x44Cu + k_ring[ring]; }
static int points(void) { return V.form ? W.ctx->form_points : W.ctx->skills ? (int)W.ctx->skills->perk_points : 0; }
static int owned(u32 perk) { return W.ctx && W.ctx->has_perk && W.ctx->has_perk(perk); }
void swfm_skill_name(int k, char *out, size_t cap) {
    OskRecTree row;
    out[0] = 0;
    if (ui_row("PTRE", 0x44Cu + (u32)k, &row, sizeof row) && row.name) ui_stru(row.name, out, cap);
    if (!out[0] && k >= 0 && k < SKILLS) snprintf(out, cap, "%s", osk_av_skill_display[k]);
}
/* The conditions of a perk: the skill and prerequisite perk it needs, and whether the player may take it. */
static int perk_open(u32 perk, f32 *need, u32 *need_perk) {
    const int r = ui_perk_check(perk, W.ctx ? W.ctx->skills : NULL, W.ctx ? W.ctx->has_perk : NULL, need, need_perk);
    return r > 0;
}
static void node_state(Node *n) {
    f32 need;
    n->owned = 0;
    n->next = n->ranks;
    for (u8 r = 0; r < n->ranks; r++) {
        if (owned(n->perk[r])) n->owned++;
        else if (n->next == n->ranks) n->next = r;
    }
    n->open = (u8)(n->next < n->ranks && perk_open(n->perk[n->next], &need, NULL));
}
static void load_trees(void) {
    const OskRecLookup *t = ui_tab("PTRE");
    if (!t || !(V.tree = calloc(SKILLS, sizeof *V.tree))) return;
    for (int s = 0; s < trees(); s++) {
        Tree *q = &V.tree[s];
        OskRecTree row;
        u32 raw[MAX_NODES][6], link[MAX_LINKS][2], index[MAX_NODES];
        if (!ui_row("PTRE", avif_of(s), &row, sizeof row)) continue;
        const u32 n = osk_rec_lookup_list(t, row.nodes, 6, raw[0], MAX_NODES), nl = osk_rec_lookup_list(t, row.links, 2, link[0], MAX_LINKS);
        f32 lo = 1e9f, hi = -1e9f;
        for (u32 i = 0; i < n; i++) {
            OskRecPerk p;
            if (!raw[i][1] || !ui_row("PERK", raw[i][1], &p, sizeof p)) continue;
            Node *d = &q->n[q->nn];
            f32 dx, dy;
            memcpy(&dx, &raw[i][4], 4);
            memcpy(&dy, &raw[i][5], 4);
            const f32 gx = (f32)(s32)raw[i][2] + dx, gy = (f32)(s32)raw[i][3] + dy;
            for (u32 f = raw[i][1]; f && d->ranks < MAX_RANKS && ui_row("PERK", f, &p, sizeof p); f = p.next) d->perk[d->ranks++] = f;
            d->right = gx;
            d->out = 99.34f + 16.f * gy;
            d->up = gy;
            lo = gx < lo ? gx : lo;
            hi = gx > hi ? gx : hi;
            index[q->nn++] = raw[i][0];
            node_state(d);
        }
        for (u32 i = 1; i < q->nn; i++)
            if (q->n[i].up < q->n[q->first].up) q->first = i;
        const f32 mid = 0.5f * (lo + hi);
        for (u32 i = 0; i < q->nn; i++) q->n[i].right = (mid - q->n[i].right) * 4.95f;
        for (u32 i = 0; i < nl; i++) {
            u32 a = MAX_NODES, b = MAX_NODES;
            for (u32 j = 0; j < q->nn; j++) {
                if (index[j] == link[i][0]) a = j;
                if (index[j] == link[i][1]) b = j;
            }
            if (a < q->nn && b < q->nn) q->link[q->nl][0] = (u8)a, q->link[q->nl++][1] = (u8)b;
        }
    }
}

/* ---- what the movie shows ---- */
static void refresh_bar(void) {
    const OskPlayerSkills *s = W.ctx->skills;
    const char *race = s && W.ctx->race_name ? W.ctx->race_name(s->race) : "";
    const SwfVal white = swfm_str("#FFFFFF");
    const f32 *av = W.ctx->av, *mx = W.ctx->av_max;
    SwfVal a[13] = {swfm_str(W.ctx->player_name && W.ctx->player_name[0] ? W.ctx->player_name : "Prisoner"), swf_num(s ? s->level : 1),
                    swf_num(s ? 100.0 * (double)osk_skills_level_progress(s) : 0), swfm_str(race && race[0] ? race : "Nord")};
    static const u8 order[3] = {1, 0, 2}; /* magicka, health, stamina */
    for (int i = 0; i < 3; i++) {
        const int k = order[i];
        a[4 + i * 3] = swf_num(floorf(mx[k] > 0 ? av[k] : 100.f));
        a[5 + i * 3] = swf_num(floorf(mx[k] > 0 ? mx[k] : 100.f));
        a[6 + i * 3] = white;
    }
    swf_delegate(W.p, "SetPlayerInfo", 13, a);
    SwfVal m[2] = {swf_bool(1), swf_num(points())};
    swf_delegate(W.p, "SetStatsMode", 2, m);
}
static void refresh_ring(void) {
    const OskPlayerSkills *s = W.ctx->skills;
    SwfVal list = swf_array(W.p);
    for (int i = 0; i < SKILLS; i++) {
        const int k = k_ring[i];
        const f32 v = s ? osk_skills_value(s, k) : 15.f, b = s ? osk_skills_base(s, k) : 15.f;
        char sname[64];
        swfm_skill_name(k, sname, sizeof sname);
        swf_push(W.p, list, swf_num(floorf(v)));
        swf_push(W.p, list, swfm_str(sname));
        swf_push(W.p, list, swf_num(s ? 100.0 * (double)osk_skills_progress(s, k) : 0));
        swf_push(W.p, list, swfm_str(v > b ? "#189515" : v < b ? "#FF0000" : "#FFFFFF"));
        swf_push(W.p, list, swf_num(s ? s->legendary[k] : 0));
    }
    swf_set(W.p, swf_path(W.p, "_global.StatsMenu"), "SkillStatsA", list);
    swf_delegate(W.p, "UpdateSkillList", 0, NULL);
}
/* The form's own label and bar in the ring's place (StatsMenu, FUN_0088e200): the bar is empty at frame 200, full at 1. */
#define BEAST "StatsMenuBaseInstance.BeastSkillHolder"
static void refresh_form(int on) {
    OskRecTree row;
    char name[96] = "";
    u32 left = 0;
    const Tree *q = V.tree;
    for (u32 i = 0; q && i < q->nn; i++) left += (u32)(q->n[i].ranks - q->n[i].owned);
    const f32 k = left <= (u32)W.ctx->form_points ? 1.f : fmaxf(0.f, fminf(1.f, W.ctx->form_progress * 0.01f));
    const SwfVal frame = swf_num(floorf(200.f - 199.f * k + 0.5f)), one = swf_num(1);
    if (ui_row("PTRE", V.form, &row, sizeof row)) ui_stru(row.name, name, sizeof name);
    swf_delegate(W.p, "HideRing", 0, NULL);
    if (on) swfm_call(BEAST ".gotoAndStop", 1, &one);
    swfm_setb(swf_path(W.p, BEAST), "_visible", on);
    if (!on) return;
    swfm_call(BEAST ".BeastSkillInstance.ShortBar.gotoAndStop", 1, &frame);
    swfm_sets(swf_path(W.p, BEAST ".BeastSkillInstance.LabelInstance"), "htmlText", name);
}
static Node *selected(void) {
    Tree *q = V.tree ? &V.tree[V.at] : NULL;
    return q && V.perks && (u32)V.sel < q->nn ? &q->n[V.sel] : NULL;
}
static void card(void) {
    const int k = V.form ? -1 : k_ring[V.at];
    const OskPlayerSkills *s = V.form ? NULL : W.ctx->skills;
    const f32 base = s ? osk_skills_base(s, k) : 15.f;
    const int level = (int)floorf(s ? osk_skills_value(s, k) : 15.f);
    char desc[1200] = "", name[OSK_NAME_LEN] = "", req[200] = "", skill[200], sname[64];
    if (V.form) {
        OskRecTree row;
        sname[0] = 0;
        if (ui_row("PTRE", V.form, &row, sizeof row)) ui_stru(row.name, sname, sizeof sname);
    } else swfm_skill_name(k, sname, sizeof sname);
    const Node *n = selected();
    snprintf(skill, sizeof skill, "%s", sname);
    if (n) {
        OskRecPerk p;
        f32 need = 0.f;
        u32 need_perk = 0u;
        const int maxed = n->next >= n->ranks;
        const u32 form = n->perk[maxed ? n->ranks - 1 : n->next];
        if (!maxed) perk_open(form, &need, &need_perk);
        if (ui_row("PERK", form, &p, sizeof p)) {
            char raw_name[96] = "";
            ui_desc_text_u(p.desc, desc, sizeof desc);
            ui_stru(p.name, raw_name, sizeof raw_name);
            if (n->ranks > 1) snprintf(name, sizeof name, "%s (%d/%d)", raw_name, n->owned, n->ranks);
            else snprintf(name, sizeof name, "%s", raw_name);
        }
        if (!V.form) snprintf(skill, sizeof skill, "%s <font face='$EverywhereBoldFont' size='24' color='#FFFFFF'>%d</font>", sname, level);
        if (!maxed && !V.form) { /* (nothing of the kind for a form's perks: TESV.exe 0x88e5e0) */
            if (need > 0.f && base < need) {
                snprintf(req, sizeof req, "%s <font face='$EverywhereBoldFont' size='24' color='#FF4444'>%.0f</font>", ui_say("Requires"), (double)need);
            } else if (need_perk) {
                OskRecPerk pp;
                char pn[96] = "";
                if (ui_row("PERK", need_perk, &pp, sizeof pp)) ui_stru(pp.name, pn, sizeof pn);
                if (pn[0]) snprintf(req, sizeof req, "%s <font face='$EverywhereBoldFont' size='22' color='#FF4444'>%s</font>", ui_say("Requires"), pn);
                else if (need > 0.f) snprintf(req, sizeof req, "%s <font face='$EverywhereBoldFont' size='24' color='#FFFFFF'>%.0f</font>", ui_say("Requires"), (double)need);
            } else if (need > 0.f) {
                snprintf(req, sizeof req, "%s <font face='$EverywhereBoldFont' size='24' color='#FFFFFF'>%.0f</font>", ui_say("Requires"), (double)need);
            }
        }
    } else {
        OskRecTree row;
        if (ui_row("PTRE", avif_of(V.at), &row, sizeof row)) ui_stru(row.desc, desc, sizeof desc);
        snprintf(name, sizeof name, "%s", sname);
        if (!V.form && base >= OSK_SKILL_MAX) snprintf(req, sizeof req, "Press Triangle to make Legendary");
    }
    SwfVal a[8] = {swf_bool(n != NULL), swfm_str(name), swf_num(s ? 100.0 * (double)osk_skills_progress(s, k) : 0), swfm_str(desc),
                   swfm_str(req), swf_num(level), swfm_str(skill), swf_num(s ? s->legendary[k] : 0)};
    swf_delegate(W.p, "SetDescriptionCard", 8, a);
}
static void refresh(void) {
    V.rev = W.ctx->skills ? W.ctx->skills->rev : 0;
    for (int s = 0; V.tree && s < trees(); s++)
        for (u32 i = 0; i < V.tree[s].nn; i++) node_state(&V.tree[s].n[i]);
    refresh_bar();
    if (V.form) refresh_form(!V.perks);
    else if (V.perks) swf_delegate(W.p, "HideRing", 0, NULL);
    else refresh_ring();
    card();
}

static void skills_open(void) {
    SwfVal plat[2] = {swf_num(3), swf_bool(0)}, in = swfm_str("FadeIn");
    const int at = V.at;
    memset(&V, 0, sizeof V);
    V.form = W.ctx->form_tree;
    V.at = V.form ? 0 : at;
    V.yaw = ring_deg(V.at);
    sky_start();
    load_trees();
    swfm_call("InitExtensions", 0, NULL);
    swfm_call("SetPlatform", 2, plat);
    swfm_call("gotoAndPlay", 1, &in);
    refresh();
}
static void skills_close(void) {
    sky_close();
    free(V.tree);
    V.tree = NULL;
}
static void to_perks(int on) {
    if (on && (!V.tree || !V.tree[V.at].nn)) return;
    V.perks = on;
    if (on) {
        const Node *n = &V.tree[V.at].n[V.sel = (int)V.tree[V.at].first];
        V.r = n->right, V.o = n->out, V.u = n->up;
        if (V.form) refresh_form(0);
        else swf_delegate(W.p, "HideRing", 0, NULL);
    } else if (V.form) refresh_form(1);
    else
        refresh_ring();
    card();
}
/* The star that way: the nearest within the cone, one tied to this star first. */
static int step_to(f32 x, f32 y) {
    const Tree *q = &V.tree[V.at];
    const Node *from = &q->n[V.sel];
    int best = -1;
    f32 cost = 1e9f;
    for (u32 i = 0; i < q->nn; i++) {
        const f32 dx = q->n[i].right - from->right, dy = (q->n[i].up - from->up) * 7.77f, d = sqrtf(dx * dx + dy * dy), along = dx * x + dy * y;
        if ((int)i == V.sel || along < 0.35f * d || d < 1e-3f) continue;
        f32 c = d * d / along;
        for (u32 l = 0; l < q->nl; l++)
            if ((q->link[l][0] == i && q->link[l][1] == V.sel) || (q->link[l][1] == i && q->link[l][0] == V.sel)) c *= 0.5f;
        if (c < cost) cost = c, best = (int)i;
    }
    return best;
}
static void make_legendary_cb(void *user, int button) {
    (void)user;
    if (button != 0 || !W.ctx || !W.ctx->skills || V.ask_leg_ring < 0 || V.ask_leg_ring >= SKILLS) return;
    const int ring = V.ask_leg_ring;
    const int k = k_ring[ring];
    u32 tree_perks[MAX_NODES * MAX_RANKS];
    u32 pn = 0;
    if (V.tree) {
        const Tree *q = &V.tree[ring];
        for (u32 i = 0; i < q->nn; i++)
            for (u8 r = 0; r < q->n[i].ranks && pn < OSK_ARRAY_COUNT(tree_perks); r++)
                tree_perks[pn++] = q->n[i].perk[r];
    }
    if (osk_skills_make_legendary((OskPlayerSkills *)W.ctx->skills, k, tree_perks, pn)) {
        ui_swf_sound("UISkillsPerkSelect2D");
        V.rev = ~0u;
    }
}
static int try_prompt_legendary(void) {
    if (V.form) return 0;
    const int k = k_ring[V.at];
    const OskPlayerSkills *s = W.ctx ? W.ctx->skills : NULL;
    if (!s || osk_skills_base(s, k) < OSK_SKILL_MAX) return 0;
    static const char *const b[] = {"Yes", "No"};
    V.ask_leg_ring = V.at;
    osk_ui_box("Making a skill Legendary will set it to 15 and return its perks. Are you sure?", b, 2, make_legendary_cb, NULL);
    return 1;
}
static void take(void *user, int button) {
    (void)user;
    if (button != 0 || !V.take_fn || !V.take_fn(V.ask)) return;
    ui_swf_sound("UISkillsPerkSelect2D");
    V.rev = ~0u; /* shown anew */
}
static int skills_buttons(u32 pressed) {
    if (pressed & OSK_BTN_START) {
        swfm_go(OSK_UI_NONE);
        return 1;
    }
    if ((pressed & OSK_BTN_TRIANGLE) && try_prompt_legendary()) return 1;
    if (!V.perks) {
        const int d = V.form ? 0 : (pressed & OSK_BTN_RIGHT ? 1 : 0) - (pressed & OSK_BTN_LEFT ? 1 : 0);
        const int wait_lv = !V.form && osk_ui_level_ready(W.ctx);
        if (pressed & OSK_BTN_CIRCLE) swfm_go(V.form ? OSK_UI_NONE : OSK_UI_TWEEN);
        else if ((pressed & (OSK_BTN_UP | OSK_BTN_CROSS)) && !wait_lv) to_perks(1);
        else if (d) {
            V.at = (V.at + d + SKILLS) % SKILLS;
            card();
        }
        return 1;
    }
    if (pressed & OSK_BTN_CIRCLE) {
        to_perks(0);
        return 1;
    }
    if (pressed & (OSK_BTN_LEFT | OSK_BTN_RIGHT | OSK_BTN_UP | OSK_BTN_DOWN)) {
        const int to = step_to(pressed & OSK_BTN_LEFT ? -1.f : pressed & OSK_BTN_RIGHT ? 1.f : 0.f, pressed & OSK_BTN_UP ? 1.f : pressed & OSK_BTN_DOWN ? -1.f : 0.f);
        if (to >= 0) {
            V.sel = to;
            card();
        } else if (pressed & OSK_BTN_DOWN) {
            to_perks(0);
        } else if (!V.form && pressed & (OSK_BTN_LEFT | OSK_BTN_RIGHT)) {
            const int d = (pressed & OSK_BTN_RIGHT) ? 1 : -1;
            V.at = (V.at + d + SKILLS) % SKILLS;
            to_perks(1);
        }
    }
    const Node *n = selected();
    if (pressed & OSK_BTN_CROSS) {
        if (n && n->open && n->next < n->ranks && W.ctx && points() > 0) {
            static const char *const b[] = {"Yes", "No"};
            V.ask = n->perk[n->next];
            V.take_fn = W.ctx->take_perk;
            osk_ui_box("Are you sure you want this perk?", b, 2, take, NULL);
        } else {
            ui_swf_sound("UIMenuCancel");
        }
    }
    return 1;
}

/* ---- drawing ---- */
typedef struct P3 { f32 x, y, z; } P3; /* right, away, up of the camera */
static f32 up_of(const Node *n) { return -0.35f + (7.77f - 0.37f * V.k) * n->up; }
static P3 place(int ring, const Node *n, f32 up) {
    const f32 d = (ring_deg(ring) - V.yaw) * RAD, s = sinf(d), c = cosf(d);
    const f32 eye_up = -0.35f + 7.4f * V.u + 1.12f;
    return (P3){n->out * s + n->right * c - V.k * V.r, n->out * c - n->right * s - V.k * (V.o - 8.9f), up - V.k * eye_up};
}
#define TREE_F 580.f
static void quad(int img, const f32 x[4], const f32 y[4], f32 u0, f32 v0, f32 u1, f32 v1, u32 rgba) {
    SwfQuad q;
    memset(&q, 0, sizeof q);
    memcpy(q.x, x, sizeof q.x);
    memcpy(q.y, y, sizeof q.y);
    q.u0 = u0, q.v0 = v0, q.u1 = u1, q.v1 = v1;
    q.rgba = rgba;
    ui_swf_quad(img, &q);
}
static u32 tint(const f32 c[3], f32 a) {
    u32 v = 0;
    for (int i = 0; i < 3; i++) v |= (u32)(fminf(c[i], 1.f) * 255.f + 0.5f) << (i * 8);
    return v | (u32)(fmaxf(0.f, fminf(a, 1.f)) * 255.f + 0.5f) << 24;
}
typedef struct SkyCam { f32 yaw, sp, cp, f, at[3]; } SkyCam; /* at: the eye, right / away / up, in sky radii */
static int sky_point(const SkyCam *c, f32 th, f32 t, f32 *x, f32 *y) {
    const f32 a = th - c->yaw, dy = cosf(a) - c->at[1], dz = t - c->at[2], fwd = dy * c->cp + dz * c->sp;
    if (fwd < 0.05f) return 0;
    *x = 480.f + c->f * (sinf(a) - c->at[0]) / fwd;
    *y = 272.f - c->f * (dz * c->cp - dy * c->sp) / fwd;
    return 1;
}
static void sky_patch(const SkyCam *c, int img, const f32 th[2], const f32 t[2], const f32 uv[4], u32 rgba) {
    f32 x[4], y[4];
    if (!sky_point(c, th[0], t[1], &x[0], &y[0]) || !sky_point(c, th[1], t[1], &x[1], &y[1]) || !sky_point(c, th[1], t[0], &x[2], &y[2]) ||
        !sky_point(c, th[0], t[0], &x[3], &y[3]))
        return;
    if (fmaxf(x[1], x[2]) < 0 || fminf(x[0], x[3]) > 960 || fmaxf(y[2], y[3]) < 0 || fminf(y[0], y[1]) > 544) return;
    quad(img, x, y, uv[0], uv[1], uv[2], uv[3], rgba);
}
static void draw_sky(void) {
    const Node *n0 = V.tree && V.tree[V.at].nn ? &V.tree[V.at].n[V.tree[V.at].first] : NULL;
    const f32 pitch = (3.f + 4.f * V.k) * RAD, r = n0 ? V.k / 650.f : 0;
    const SkyCam c = {(V.yaw + 0.6f * V.k) * RAD, sinf(pitch), cosf(pitch), 554.f + 86.f * V.k,
                      {n0 ? (V.r - n0->right) * r : 0, n0 ? (V.o - n0->out) * r : 0, n0 ? (V.u - n0->up) * 7.4f * r : 0}};
    enum { ROWS = 8 };
    const f32 step = 4.f * RAD, high = OSK_SKILLSKY_TOP, low = OSK_SKILLSKY_BOTTOM;
    const int mid = (int)floorf(c.yaw / step);
    for (int i = mid - 13; i <= mid + 13; i++) {
        const f32 th[2] = {(f32)i * step, (f32)(i + 1) * step};
        f32 turn = th[0] / (2.f * 3.14159265f);
        turn -= floorf(turn);
        const f32 u0 = turn * OSK_SKILLSKY_TURN / 4096.f, u1 = u0 + step / (2.f * 3.14159265f) * OSK_SKILLSKY_TURN / 4096.f;
        for (int j = 0; j < ROWS; j++) {
            const f32 a = (f32)j / ROWS, b = (f32)(j + 1) / ROWS;
            sky_patch(&c, F.img[OSK_SKILLSKY_SKY], th, (f32[2]){high + (low - high) * b, high + (low - high) * a}, (f32[4]){u0, a, u1, b}, 0xffffffffu);
        }
    }
    /* the drawing of the skill in front */
    f32 off = fabsf(ring_deg(V.at) - V.yaw);
    off = fabsf(off - 360.f * floorf(off / 360.f + 0.5f));
    const f32 show = V.form && !F.forms ? 0.f : fmaxf(0.f, 1.f - off / 10.f) * (1.f - V.k);
    const OskSkillArt *art = &F.art[V.form ? V.form == UI_TREE_VLORD : V.at];
    const u32 rgba = 0x00ffffffu | (u32)(show * 255.f) << 24;
    const f32 whole = 2.f * 3.14159265f * floorf((c.yaw - 0.5f * (art->th0 + art->th1)) / (2.f * 3.14159265f) + 0.5f);
    for (int i = 0; show > 0.01f && i < 32; i++) { /* twice: it glows */
        const f32 a0 = (f32)(i % 4) / 4, a1 = a0 + 0.25f, b0 = (f32)(i / 4 % 4) / 4, b1 = b0 + 0.25f;
        const f32 th[2] = {whole + art->th0 + (art->th1 - art->th0) * a0, whole + art->th0 + (art->th1 - art->th0) * a1};
        const f32 t[2] = {art->t1 + (art->t0 - art->t1) * b1, art->t1 + (art->t0 - art->t1) * b0};
        sky_patch(&c, F.img[OSK_SKILLSKY_ART], th, t,
                  (f32[4]){art->u0 + (art->u1 - art->u0) * a0, art->v0 + (art->v1 - art->v0) * b0, art->u0 + (art->u1 - art->u0) * a1, art->v0 + (art->v1 - art->v0) * b1}, rgba);
    }
}
static void draw_line(P3 a, P3 b, int lit) {
    enum { NEAR = 1 };
    if (a.y < NEAR && b.y < NEAR) return;
    if (a.y < NEAR) {
        const P3 t = a;
        a = b, b = t;
    }
    if (b.y < NEAR) {
        const f32 k = (a.y - NEAR) / (a.y - b.y);
        b = (P3){a.x + (b.x - a.x) * k, NEAR, a.z + (b.z - a.z) * k};
    }
    const f32 ax = 480.f + TREE_F * a.x / a.y, ay = 272.f - TREE_F * a.z / a.y, bx = 480.f + TREE_F * b.x / b.y, by = 272.f - TREE_F * b.z / b.y;
    const f32 len = hypotf(bx - ax, by - ay);
    if (len < 0.5f) return;
    const f32 nx = -(by - ay) / len, ny = (bx - ax) / len, wa = fmaxf(0.3f * TREE_F / a.y, 1.6f), wb = fminf(fmaxf(0.3f * TREE_F / b.y, 1.6f), 60.f);
    static const f32 blue[3] = {0.55f, 0.82f, 1.f};
    const f32 x[4] = {ax + nx * wa, ax - nx * wa, bx - nx * wb, bx + nx * wb}, y[4] = {ay + ny * wa, ay - ny * wa, by - ny * wb, by + ny * wb};
    quad(F.img[OSK_SKILLSKY_STAR], x, y, 385.f / 512, 0.02f, 447.f / 512, 0.98f, tint(blue, lit ? 0.9f : 0.5f - 0.15f * V.k));
}
static void square(f32 x, f32 y, f32 half, int turned, f32 u0, f32 v0, f32 u1, f32 v1, u32 rgba) {
    if (turned) { /* a corner on top */
        const f32 d = half * 1.41421356f, qx[4] = {x, x + d, x, x - d}, qy[4] = {y - d, y, y + d, y};
        quad(F.img[OSK_SKILLSKY_STAR], qx, qy, u0, v0, u1, v1, rgba);
    } else {
        const f32 qx[4] = {x - half, x + half, x + half, x - half}, qy[4] = {y - half, y - half, y + half, y + half};
        quad(F.img[OSK_SKILLSKY_STAR], qx, qy, u0, v0, u1, v1, rgba);
    }
}
static void draw_star(const Node *n, P3 p, int id) {
    static const f32 col[3][3][3] = { /* locked, open, owned: rays, glow, heart */
        {{0.718f, 0.635f, 0.824f}, {0.926f, 0.604f, 1.f}, {0.467f, 0.145f, 0.694f}},
        {{0.658f, 0.679f, 0.877f}, {0.720f, 0.720f, 0.914f}, {0.098f, 1.f, 0.847f}},
        {{0.998f, 0.798f, 0.523f}, {1.f, 0.788f, 0.667f}, {1.f, 0.788f, 0.f}},
    };
    if (p.y < 0.8f) return;
    const int st = n->owned ? 2 : n->open ? 1 : 0;
    const f32 x = 480.f + TREE_F * p.x / p.y, y = 272.f - TREE_F * p.z / p.y, s = TREE_F / p.y;
    if (x < -100 || x > 1060 || y < -100 || y > 644) return;
    const f32 tw = 0.92f + 0.08f * sinf(V.t * 3.1f + (f32)id * 2.4f);
    static const f32 core[3][3] = {{1.f, 0.96f, 1.f}, {0.72f, 0.95f, 1.f}, {1.f, 0.95f, 0.8f}};
    square(x, y, 1.3f * s, 0, 256.f / 512, 0, 384.f / 512, 0.5f, tint(col[st][1], 0.55f * tw));
    square(x, y, 0.4f * s, 0, 256.f / 512, 0, 384.f / 512, 0.5f, tint(col[st][2], 0.5f));
    square(x, y, 1.1f * s, 1, 0, 0, 0.5f, 1, tint(col[st][0], (st == 2 ? 1.f : 0.9f) * tw));
    square(x, y, (st ? 0.65f : 0.45f) * s, 0, 256.f / 512, 0, 384.f / 512, 0.5f, tint(core[st], 0.9f * tw));
}
static void skills_draw(void) {
    const f32 sx[4] = {0, 960, 960, 0}, sy[4] = {0, 0, 544, 544};
    sky_poll();
    quad(0, sx, sy, 0, 0, 0, 0, 0xff000000u);
    if (!F.ready) return;
    draw_sky();
    for (int s = 0; V.tree && s < trees(); s++) {
        f32 off = ring_deg(s) - V.yaw;
        off -= 360.f * floorf(off / 360.f + 0.5f);
        if (fabsf(off) > (V.k > 0.f ? 75.f : 52.f)) continue;
        const Tree *q = &V.tree[s];
        for (u32 l = 0; l < q->nl; l++) {
            const Node *a = &q->n[q->link[l][0]], *b = &q->n[q->link[l][1]];
            draw_line(place(s, a, up_of(a)), place(s, b, up_of(b)), a->owned && b->owned);
        }
        for (u32 i = 0; i < q->nn; i++) draw_star(&q->n[i], place(s, &q->n[i], up_of(&q->n[i])), s * 20 + (int)i);
    }
}
static void names(void) {
    SwfVal a = swf_bool(V.perks && V.k > 0.5f);
    if (!a.b && !V.shown) return;
    V.shown = a.b;
    if (a.b) {
        SwfVal list = swf_array(W.p);
        const Tree *q = &V.tree[V.at];
        for (u32 i = 0; i < q->nn; i++) {
            const Node *n = &q->n[i];
            const P3 p = place(V.at, n, up_of(n));
            if (p.y < 1.f) continue;
            const f32 x = (480.f + TREE_F * p.x / p.y) / 960.f, y = (272.f - TREE_F * p.z / p.y) / 544.f;
            if (x < -0.1f || x > 1.1f || y < 0.f || y > 0.8f) continue;
            OskRecPerk r;
            char name[96] = "", html[200];
            const u32 disp_form = n->perk[n->next < n->ranks ? n->next : n->ranks - 1];
            if (ui_row("PERK", disp_form, &r, sizeof r)) ui_stru(r.name, name, sizeof name);
            char of[16] = "";
            if (n->ranks > 1) snprintf(of, sizeof of, " (%d/%d)", n->owned, n->ranks);
            snprintf(html, sizeof html, "<font color='%s'>%s%s</font>", n->open || n->owned ? "#FFFFFF" : "#999999", name, of);
            swf_push(W.p, list, swfm_str(html));
            swf_push(W.p, list, swf_num(x));
            swf_push(W.p, list, swf_num(y));
        }
        swf_set(W.p, swf_path(W.p, "_global.StatsMenu"), "PerkNamesA", list);
    }
    swfm_call("_global.StatsMenu.StatsMenuInstance.UpdatePerkText", 1, &a);
}
static void skills_tick(f32 dt) {
    V.t += dt;
    if (!V.form && ui_levelup_wanted(W.ctx)) osk_ui_help_first(OSK_HELP_LEVEL_UP);
    if (W.ctx->skills && V.rev != W.ctx->skills->rev) refresh();
    f32 d = ring_deg(V.at) - V.yaw;
    d -= 360.f * floorf(d / 360.f + 0.5f);
    const f32 far = 180.f * dt, go = d * fminf(1.f, 10.f * dt); /* quick, and settling */
    V.yaw += fabsf(d) < 0.02f ? d : fabsf(go) > far ? (go > 0 ? far : -far) : go;
    V.way = fmaxf(0.f, fminf(1.f, V.way + (V.perks ? 2.f : -2.f) * dt)); /* half a second, as its UpdateCamera */
    V.k = V.way * V.way * (3.f - 2.f * V.way);
    const Node *n = selected();
    if (n) {
        const f32 k = fminf(1.f, 7.f * dt);
        V.r += (n->right - V.r) * k;
        V.o += (n->out - V.o) * k;
        V.u += (n->up - V.u) * k;
    }
    f32 a = V.yaw - 360.f * floorf(V.yaw / 360.f);
    if (!V.perks && !V.form) {
        SwfVal v = swf_num(a > 359.99f ? 0.f : a);
        swf_delegate(W.p, "SetDirection", 1, &v);
    }
    /* the movie makes its label anew, unseen, when the card changes */
    if (V.form && !V.perks && swfm_getn(BEAST "._visible") != 1.0) refresh_form(1);
    names();
}
const SwfMenu swf_menu_skills = {skills_open, NULL, skills_buttons, skills_tick, skills_close, skills_draw};

/* ---- a new level: one attribute to raise ---- */
static int s_attribute; /* Magicka, Health, Stamina */
int ui_levelup_wanted(const OskUiContext *c) {
    return osk_ui_screen() == OSK_UI_SKILLS && !V.form && V.tree && V.t > 1.f && osk_ui_level_ready(c);
}
static void levelup_focus(void) {
    static const char *const k[] = {"LevelUpMenu_mc.MagickaButton", "LevelUpMenu_mc.HealthButton", "LevelUpMenu_mc.StaminaButton"};
    const SwfVal v = swf_path(W.p, k[s_attribute]);
    swf_call(W.p, "Selection.setFocus", 1, &v);
}
static void levelup_open(void) {
    SwfVal plat[2] = {swf_num(3), swf_bool(0)};
    s_attribute = 1;
    swfm_call("InitExtensions", 0, NULL);
    swfm_call("SetPlatform", 2, plat);
    levelup_focus();
}
static void levelup_request(const char *n, SwfVal id, int argc, const SwfVal *argv) {
    (void)id, (void)argc, (void)argv;
    static const char *const k[] = {"addHealth", "addMagicka", "addStamina"};
    for (int i = 0; i < 3; i++)
        if (!strcmp(n, k[i])) {
            if (W.ctx && W.ctx->level_up && W.ctx->level_up(i)) {
                V.rev = ~0u;
                if (osk_ui_level_ready(W.ctx)) {
                    s_attribute = 1;
                    levelup_focus();
                }
            }
        }
}
static int levelup_buttons(u32 pressed) {
    static const char *const k[] = {"LevelUpMenu_mc.addMagicka", "LevelUpMenu_mc.addHealth", "LevelUpMenu_mc.addStamina"};
    const int at = s_attribute;
    if (pressed & OSK_BTN_LEFT && s_attribute > 0) s_attribute--;
    if (pressed & OSK_BTN_RIGHT && s_attribute < 2) s_attribute++;
    if (at != s_attribute) levelup_focus();
    if (pressed & OSK_BTN_CROSS) swfm_call(k[s_attribute], 0, NULL);
    return 1;
}
const SwfMenu swf_menu_levelup = {levelup_open, levelup_request, levelup_buttons, NULL, NULL, NULL};
