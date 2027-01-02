/* The scripted player of the tests (app_script.h). */
#include "app/app_script.h"
#include "fx/body_emit.h"
#include "actor/actor.h"
#include "app/app_magic.h"
#include "app/imod.h"
#include "app/app.h"
#include "grass/grass.h"
#include "world/world.h"
#include "asset/pak.h"
#include "asset/resource.h"
#include "combat/combat.h"
#include "core/log.h"
#include "core/profile.h"
#include "dialogue/dialogue.h"
#include "fx/particles.h"
#include "inventory/inventory.h"
#include "quest/quest.h"
#include "script/script_vm.h"
#include "ui/ui_console.h"
#include "ui/ui_internal.h"
#include "ui/ui_model.h"
#include "world/world.h"
#include "world/world_prop.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef __vita__
#define printf(...) OSK_LOGI(__VA_ARGS__)
#endif

static struct {
    FILE *f;
    AppScriptOther other;
    int have, walks;
    char line[256];
    u32 shot, shots;
    f32 waited, limit, clock, stick[2];
    u32 press, held;
    int watch; /* the camera follows the nearest dragon */
    f32 aims;  /* it follows the nearest living one, so high up */
    f32 spin, spun; /* the camera turns: degrees a second, and where it is */
} SC;

static struct { u32 form[16], n[16], count; } s_put; /* `put`: what goes into the next container he opens */
int osk_app_script_put(u32 ref, u32 base, int kind) {
    if (!s_put.count) return 0;
    OskInventory *c = osk_loot_open(ref, base, kind), *bag = osk_inv_player();
    for (u32 k = 0; c && k < s_put.count; k++)
        for (u32 i = 0, left = s_put.n[k]; i < bag->n && left; i++) {
            if (osk_item_base(bag->s[i].form) != s_put.form[k]) continue;
            const u32 form = bag->s[i].form;
            const s32 had = bag->s[i].count, n = osk_inv_transfer(bag, i, had < (s32)left ? had : (s32)left, c, 0);
            printf("script: puts %d x %08x into %08x\n", (int)n, form, ref);
            if (n <= 0) continue;
            osk_loot_touch(ref);
            osk_app_item_stored(form, n, ref);
            left -= (u32)n;
            if (n == had) i--;
        }
    s_put.count = 0;
    return 1;
}

static u32 buttons(const char *s) {
    static const char *const nm[] = {"up", "down", "left", "right", "cross", "circle", "square", "triangle", "start", "select", "l", "r"};
    static const u32 bit[] = {OSK_BTN_UP, OSK_BTN_DOWN, OSK_BTN_LEFT, OSK_BTN_RIGHT, OSK_BTN_CROSS, OSK_BTN_CIRCLE, OSK_BTN_SQUARE,
                              OSK_BTN_TRIANGLE, OSK_BTN_START, OSK_BTN_SELECT, OSK_BTN_L, OSK_BTN_R};
    u32 b = 0;
    char t[64];
    if (s[0] >= '0' && s[0] <= '9') return (u32)strtoul(s, NULL, 16);
    snprintf(t, sizeof t, "%s", s);
    for (char *q = strtok(t, "+ "); q; q = strtok(NULL, "+ "))
        for (u32 i = 0; i < OSK_ARRAY_COUNT(nm); i++)
            if (!strcmp(q, nm[i])) b |= bit[i];
    return b;
}

/* The nearest person or animal, alive or dead ("@"); no ref_id: nobody. */
static OskActorState nearest_body(const f32 at[3]) {
    OskActorState as[64], body = {0};
    const u32 n = osk_actors_list(as, 64);
    f32 most = 4e6f;
    for (u32 i = 0; i < n; i++) {
        const f32 dx = as[i].pos[0] - at[0], dy = as[i].pos[1] - at[1];
        if (dx * dx + dy * dy < most) most = dx * dx + dy * dy, body = as[i];
    }
    return body;
}

/* a reference in hex, or @BASE: the nearest one of that NPC (a form in the last three bytes) */
static u32 body_named(const char *s, const f32 at[3]) {
    if (s[0] != '@') return (u32)strtoul(s, NULL, 16);
    OskActorState as[64];
    const u32 n = osk_actors_list(as, 64), base = (u32)strtoul(s + 1, NULL, 16);
    u32 ref = 0;
    f32 most = 4e6f;
    for (u32 i = 0; i < n; i++) {
        const f32 dx = as[i].pos[0] - at[0], dy = as[i].pos[1] - at[1];
        if (as[i].npc_id == base && dx * dx + dy * dy < most) most = dx * dx + dy * dy, ref = as[i].ref_id;
    }
    return ref;
}

static OskActorState living_body(const f32 at[3]) {
    OskActorState as[64], body = {0};
    const u32 n = osk_actors_list(as, 64);
    f32 most = 4e6f;
    for (u32 i = 0; i < n; i++) {
        const f32 dx = as[i].pos[0] - at[0], dy = as[i].pos[1] - at[1];
        if (!as[i].dead && dx * dx + dy * dy < most) most = dx * dx + dy * dy, body = as[i];
    }
    return body;
}

/* solve SECONDS: the puzzle nearby (pillars and their lever, a claw door's rings) as a player does it: he stands before each part, looks
 * at it until the prompt names it, and presses CROSS. 1 = its door is open. */
static int solve_step(OskQuestSys *qs, const f32 me[3], f32 dt) {
    static u32 part, uses;
    static int spot;
    static f32 t;
    f32 at[3];
    const u32 next = osk_quest_puzzle_next(qs, me, 3000.f, at);
    if (!next) return part ? (part = 0, 1) : 0;
    if (next != part) part = next, spot = 0, uses = 0, t = 0.f, printf("solve: %08x at %.0f %.0f %.0f\n", next, (double)at[0], (double)at[1], (double)at[2]);
    if ((t -= dt) > 0.f) return 0;
    static const f32 kUp[6] = {60.f, 20.f, 100.f, 125.f, 145.f, 180.f}; /* (a claw door's rings lie one above the other) */
    if (spot & 1) { /* he has looked for a while: does it offer itself? */
        if (osk_app_test_aim(NULL) == part) {
            SC.press = OSK_BTN_CROSS, t = 5.f, uses++;
            printf("solve: presses CROSS at %08x (%u), spot %d\n", part, uses, spot / 2);
            return 0;
        }
        if (uses) uses = 0;
        if (++spot >= 96) printf("solve: %08x is NEVER offered\n", part), spot = 0;
    }
    const f32 a = (f32)(spot / 2 % 8) * 0.7853982f, p[3] = {at[0] + sinf(a) * 120.f, at[1] + cosf(a) * 120.f, at[2] + 10.f};
    osk_app_teleport(p, a + 3.14159265f);
    const f32 look[3] = {at[0], at[1], at[2] + kUp[spot / 16]};
    osk_app_test_aim(look);
    spot++, t = 0.3f;
    return 0;
}
/* use REF: he stands round it (a thing or a person), looks at it until the prompt names it, and presses CROSS. 1 = pressed. */
static int use_step(u32 ref, f32 dt) {
    static u32 at_ref;
    static int spot, seen;
    static f32 t;
    f32 m[12];
    if (ref != at_ref) at_ref = ref, spot = 0, seen = 0, t = 0.f;
    if ((t -= dt) > 0.f) return 0;
    OskActorState body = {0};
    if (osk_actors_get_loaded(ref, &body)) memset(m, 0, sizeof m), m[3] = body.pos[0], m[7] = body.pos[1], m[11] = body.pos[2];
    else if (!osk_world_ref_matrix(ref, m)) { /* what a script has put there */
        f32 at[3];
        u32 world, cell;
        if (!osk_quest_ref_position(osk_quest_app_sys(), ref, at, &world, &cell)) return 0;
        memset(m, 0, sizeof m), m[3] = at[0], m[7] = at[1], m[11] = at[2] - 40.f;
    }
    if (spot & 1 && osk_app_test_aim(NULL) == ref) { /* a player has looked at it for a moment (its scripts are loaded meanwhile) */
        if (!seen) { seen = 1, t = 0.4f; return 0; }
        SC.press = OSK_BTN_CROSS, at_ref = 0;
        return 1;
    }
    seen = 0;
    if (spot & 1) spot++;
    const int k = spot / 2;
    static const f32 up[4] = {40.f, 90.f, 10.f, 140.f}, below[4] = {0.f, 60.f, 110.f, 160.f};
    const f32 w = (f32)(k % 8) * 0.7853982f + body.heading, far = k / 8 % 2 ? 70.f : 115.f;
    const f32 p[3] = {m[3] + sinf(w) * far, m[7] + cosf(w) * far, m[11] + 10.f - below[k / 64 % 4]};
    osk_app_teleport(p, w + 3.14159265f);
    osk_app_test_aim((f32[3]){m[3], m[7], m[11] + up[k / 16 % 4] - below[k / 64 % 4]});
    spot++, t = 0.25f;
    return 0;
}
typedef struct ScriptVars { const char *part; } ScriptVars;
static void print_var(void *u, const char *cls, const char *name, const OskScriptValue *v) {
    char low[128];
    u32 n = 0;
    for (; ((ScriptVars *)u)->part[n] && n + 1u < sizeof low; n++) low[n] = (char)tolower((unsigned char)((ScriptVars *)u)->part[n]); /* (the names are in small letters) */
    low[n] = 0;
    if (n && !strstr(name, low) && !strstr(cls, low)) return;
    if (v->type == OSK_SCR_T_FLOAT) printf("script: VAR %s.%s = %.4f\n", cls, name, (double)v->v.f);
    else if (v->type == OSK_SCR_T_OBJECT) printf("script: VAR %s.%s = %08x%s\n", cls, name, (unsigned)v->v.u, v->aux ? " (alias)" : "");
    else printf("script: VAR %s.%s = %d\n", cls, name, (int)v->v.i);
}
/* "a|b": the choice with a in it, or else the one with b; `n` = none */
static u32 choice_with(const char *const *choice, u32 n, const char *parts) {
    char t[256];
    snprintf(t, sizeof t, "%s", parts);
    for (char *q = strtok(t, "|"); q; q = strtok(NULL, "|"))
        for (u32 i = 0; i < n; i++) if (strstr(choice[i], q)) return i;
    return n;
}
int app_script_open(const char *file, AppScriptOther other) {
    memset(&SC, 0, sizeof SC);
    if (!(SC.f = fopen(file, "r"))) return 0;
    SC.other = other, SC.limit = 1e9f;
    return 1;
}
void app_script_input(OskInput *in) {
    if (SC.walks) in->ly = 1.f;
    if (SC.stick[0] != 0.f || SC.stick[1] != 0.f) in->lx = SC.stick[0], in->ly = SC.stick[1];
    in->pressed |= SC.press, in->buttons |= SC.press | SC.held, SC.press = 0;
}
u32 app_script_shot(void) {
    const u32 n = SC.shot;
    SC.shot = 0;
    return n;
}
int app_script_state(void) { return SC.f ? 1 : SC.other ? 2 : 0; }
static int over(int r) {
    if (SC.f) fclose(SC.f);
    SC.f = NULL, SC.held = 0, SC.walks = 0;
    return r;
}

/* The camera stays on the nearest dragon. */
static void watch_dragon(const OskAppFrame *F) {
    OskActorState as[64];
    const u32 n = osk_actors_list(as, 64);
    f32 most = 1e9f, at[3] = {0.f, 0.f, 0.f};
    for (u32 i = 0; i < n; i++) {
        const f32 x = as[i].pos[0] - F->player_pos[0], y = as[i].pos[1] - F->player_pos[1];
        if (as[i].dragon && x * x + y * y < most) most = x * x + y * y, at[0] = as[i].pos[0], at[1] = as[i].pos[1], at[2] = as[i].pos[2] + 150.f;
    }
    if (most < 1e9f) osk_app_test_aim(at);
}
#ifdef __vita__
/* "bare 1": without what lies on the stones (snow, moss, ice, lichen); "bare 0": with it again */
static void bare_draws(OskDrawList *list) {
    for (u32 i = 0; i < list->count; i++) if (list->items[i].snow < OSK_DRAW_MANY) list->items[i].snow = 0;
}
/* "each": what every model of the picture takes of the graphics chip's time. All its draws are left out by turns (the one before the
 * first: nothing); the first of its places tells which one it is. */
#define EACH_MAX 400u
static struct { OskGpuMesh mesh[EACH_MAX]; f32 at[EACH_MAX][3]; u32 draws[EACH_MAX], kind[EACH_MAX], n; f32 sum[EACH_MAX + 1u]; u32 cnt[EACH_MAX + 1u], on, had; u8 state; } EA;
static void each_draws(OskDrawList *list) {
    if (!EA.state) return;
    if (EA.state == 1) {
        for (u32 i = 0; i < list->count; i++) {
            const OskDrawItem *it = &list->items[i];
            u32 k = 0;
            while (k < EA.n && EA.mesh[k] != it->mesh) k++;
            if (k == EACH_MAX) continue;
            if (k == EA.n) {
                EA.mesh[EA.n++] = it->mesh, EA.draws[k] = 0, EA.kind[k] = it->pass | (u32)it->lod << 8 | (u32)it->snow << 16;
                for (int c = 0; c < 3; c++) EA.at[k][c] = it->world ? it->world[c * 4 + 3] : 0.f;
            }
            EA.draws[k]++;
        }
        EA.state = 2;
    }
    if (!EA.on) return;
    u32 n = 0;
    const u32 first = list->through_first;
    for (u32 i = 0; i < list->count; i++) {
        if (list->items[i].mesh != EA.mesh[EA.on - 1u]) list->items[n++] = list->items[i];
        else if (i < first && list->through_first) list->through_first--;
        else if (i < first + list->through_count && list->through_count) list->through_count--;
    }
    list->count = n;
}
#endif
int app_script_frame(const OskAppFrame *F, f32 dt) {
    if (SC.watch) watch_dragon(F);
    if (SC.spin != 0.f) {
        SC.spun = fmodf(SC.spun + SC.spin * dt, 360.f);
        const f32 r = SC.spun * 0.01745329f;
        osk_app_test_aim((f32[3]){F->view.cam_pos[0] + 4000.f * sinf(r), F->view.cam_pos[1] + 4000.f * cosf(r), F->view.cam_pos[2] - 350.f});
    }
    if (SC.aims) {
        const OskActorState b = living_body(F->player_pos);
        if (b.ref_id) osk_app_test_aim((f32[3]){b.pos[0], b.pos[1], b.pos[2] + SC.aims});
    }
    OskQuestSys *qs = osk_quest_app_sys();
    if (!SC.f || !F || !qs || F->transition == OSK_APP_TRANSITION_LOADING) return 0; /* (a place is read from the disk in real time) */
    SC.waited += dt, SC.clock += dt;
    for (int guard = 0; guard < 64; guard++) {
        if (!SC.have) {
            do if (!fgets(SC.line, sizeof SC.line, SC.f)) return over(0); while (SC.line[0] == '#' || SC.line[0] == '\n');
            SC.line[strcspn(SC.line, "\n")] = 0;
            SC.have = 1, SC.waited = 0.f;
        }
        char cmd[16] = "", a[200] = "";
        sscanf(SC.line, "%15s %199[^\n]", cmd, a);
        float v[4] = {0};
        u32 q = 0, st = 0;
        if (!strcmp(cmd, "stage")) {
            sscanf(a, "%x %u", &q, &st);
            if (osk_quest_get_stage(qs, q) < (s32)st && SC.waited < SC.limit) return 0;
            if (osk_quest_get_stage(qs, q) < (s32)st) printf("script: GAVE UP on '%s' after %.0f s\n", SC.line, (double)SC.waited);
        } else if (!strcmp(cmd, "wait")) {
            if (SC.waited < (f32)atof(a)) return 0;
        } else if (!strcmp(cmd, "look")) { /* YAW PITCH: at once, degrees, up is positive */
            f32 yaw = 0.f, pitch = 0.f;
            sscanf(a, "%f %f", &yaw, &pitch);
            yaw *= 0.01745329f, pitch *= 0.01745329f;
            const f32 at[3] = {F->view.cam_pos[0] + 4000.f * sinf(yaw) * cosf(pitch), F->view.cam_pos[1] + 4000.f * cosf(yaw) * cosf(pitch),
                               F->view.cam_pos[2] + 4000.f * sinf(pitch)};
            osk_app_test_aim(at);
        } else if (!strcmp(cmd, "turn")) { /* YAW PITCH YAW2 PITCH2 T [1]: from there to there in T seconds, the eye in the log as by `eye`; 1: every picture is measured */
            f32 v5[6] = {0.f, 0.f, 0.f, 0.f, 1.f, 0.f}, e[6];
            sscanf(a, "%f %f %f %f %f %f", &v5[0], &v5[1], &v5[2], &v5[3], &v5[4], &v5[5]);
#ifdef __vita__
            static u8 luma[32 * 18];
            if (v5[5] > 0.f) (void)osk_gfx_luma_points(luma); /* (the light of every picture, not of one in eight) */
#endif
            const f32 u = v5[4] > 0.f && SC.waited < v5[4] ? SC.waited / v5[4] : 1.f;
            const f32 yaw = (v5[0] + (v5[2] - v5[0]) * u) * 0.01745329f, pitch = (v5[1] + (v5[3] - v5[1]) * u) * 0.01745329f;
            const f32 at[3] = {F->view.cam_pos[0] + 4000.f * sinf(yaw) * cosf(pitch), F->view.cam_pos[1] + 4000.f * cosf(yaw) * cosf(pitch),
                               F->view.cam_pos[2] + 4000.f * sinf(pitch)};
            osk_app_test_aim(at);
            osk_app_exposure_probe(e);
            printf("script: EYE %.3f shown %.4f scene %.4f fast %.4f slow %.4f k %.3f up %.2f yaw %.1f\n", (double)SC.waited, (double)e[1], (double)e[5], (double)e[4], (double)e[3], (double)e[0], (double)-F->view.view[10],
                   (double)atan2f(-F->view.view[8], -F->view.view[9]) * 57.29578);
            if (u < 1.f) return 0;
        } else if (!strcmp(cmd, "eye")) { /* T: what the eye adaptation measures and does, every frame for T seconds */
            f32 e[6];
            osk_app_exposure_probe(e);
            printf("script: EYE %.3f shown %.4f scene %.4f fast %.4f slow %.4f k %.3f up %.2f\n", (double)SC.waited, (double)e[1], (double)e[5], (double)e[4], (double)e[3], (double)e[0], (double)-F->view.view[10]);
            if (SC.waited < (f32)atof(a)) return 0;
#ifdef __vita__
        } else if (!strcmp(cmd, "help")) { /* 0, 1: the boxes that explain a thing the first time */
            osk_ui_help_enable(atoi(a));
        } else if (!strcmp(cmd, "clouds")) { /* 0, 1: the cloud banks around the mountains, a known cut: what they would cost */
            g_osk_world_clouds = atoi(a);
        } else if (!strcmp(cmd, "shapes")) { /* 0, 1: what the meshes that come hide is worked out */
            osk_res_hold_occluders(!atoi(a));
        } else if (!strcmp(cmd, "shine")) { /* 0, 1: what metals mirror (2: only the work of its vertices) */
            osk_gfx_set_shine(atoi(a));
        } else if (!strcmp(cmd, "pace")) { /* T [0|1 [1 [LATE]]]: for T seconds (walking ahead with the second 1), a line a second, and one for every frame over LATE ms (18): how long the frames were and what the graphics chip took (0: not that, it costs a little) */
            static u64 last;
            static double dsum, gsum;
            static f32 dmax, gmax, from;
            static u32 frames, slow, samples, draws;
            float pace_t = 0.f;
            int pace_gpu = 1, pace_walks = 0;
            f32 pace_late = 18.f;
            sscanf(a, "%f %d %d %f", &pace_t, &pace_gpu, &pace_walks, &pace_late);
            SC.walks = pace_walks && SC.waited < pace_t;
            const u64 now = osk_time_us();
            if (SC.waited <= 0.f) last = now, dsum = gsum = 0., dmax = gmax = from = 0.f, frames = slow = samples = draws = 0, osk_gfx_set_gpu_timing_ex(pace_gpu ? 6 : 0, 1);
            else {
                const f32 ms = (f32)(now - last) * 0.001f, g = osk_gfx_stats()->gpu_frame_ms;
                last = now, dsum += (double)ms, dmax = ms > dmax ? ms : dmax, slow += ms > pace_late, frames++;
                if (g > 0.f) gsum += (double)g, gmax = g > gmax ? g : gmax, samples++;
                if (osk_gfx_stats()->draw_calls > draws) draws = osk_gfx_stats()->draw_calls;
                static const char *const zone[] = {"game", "actors", "combat", "quest", "items", "magic", "env", "stream", "residency", "world", "grass", "particles", "physics", "audio", "gfx", "rt_wait", "rt_idle"};
                enum { ZONES = sizeof zone / sizeof *zone };
                static f32 zsum[ZONES];
                char zt[400];
                static u32 ppl[10], rp[7];
                for (int i = 0; i < 7; i++) rp[i] = (frames == 1 ? 0u : rp[i]) + osk_res_stats()->part_us[i];
                const OskActorStats *as = osk_actors_stats();
                const u32 pp[10] = {as->active, as->visible, as->animated, as->limp, as->update_us, as->anim_us, as->anim_wall_us, as->nav_us, as->sim_us, as->build_us};
                for (int i = 0; i < 10; i++) ppl[i] = frames == 1 ? pp[i] : ppl[i] + pp[i];
                int zl = 0;
                for (int i = 0; i < ZONES; i++) {
                    const f32 z = osk_prof_zone_last_ms(zone[i]);
                    zsum[i] = frames == 1 ? z : zsum[i] + z;
                    if (ms > pace_late && z >= 0.3f && zl < (int)sizeof zt - 32) zl += snprintf(zt + zl, sizeof zt - (size_t)zl, " %s %.1f", zone[i], (double)z);
                }
                if (zl) printf("script: ZONES %.2f s: %.1f ms:%s\n", (double)SC.waited, (double)ms, zt);
                if (ms > pace_late && osk_gfx_extra_stats()) { /* what the frame waited for */
                    const OskGfxExtraStats *x = osk_gfx_extra_stats();
                    printf("script: SLOW %.2f s: %.1f ms, own work %.1f, waits %u + %u us, draws %u (%u with lamps, %u lamps), stalls %u us, late %d us, programs %u; %u triangles, detail %.1f px x%.1f, %.1f of %.1f ms\n", (double)SC.waited, (double)ms,
                           (double)osk_prof_last_cpu_ms(), (unsigned)x->wait_begin_us, (unsigned)x->wait_end_us, (unsigned)osk_gfx_stats()->draw_calls, (unsigned)x->pl_draws, (unsigned)x->point_lights,
                           (unsigned)x->stall_us, (int)x->flip_late_us, (unsigned)x->programs_created,
                           (unsigned)osk_gfx_stats()->triangles, (double)x->gov.cull_px, (double)x->gov.lod_mult, (double)x->gov.kept_ms, (double)x->gov_budget_ms);
                }
                if (SC.waited - from >= 1.f) {
                    printf("script: PACE %4.1f s: %u frames, %.2f ms, worst %.1f, %u late; gpu %.2f, worst %.2f (%u); %u draws, %u clouds out of sight; %u shader particles, room %.2f; %u things and %u squares of grass hidden, found in %u us, %u KB of shapes to come\n", (double)SC.waited, (unsigned)frames, dsum / frames, (double)dmax, (unsigned)slow,
                           gsum / (samples ? samples : 1u), (double)gmax, (unsigned)samples, (unsigned)draws, (unsigned)(osk_gfx_extra_stats() ? osk_gfx_extra_stats()->unseen : 0u),
                           (unsigned)osk_body_emit_live(), (double)osk_body_emit_room(), (unsigned)osk_world_stats()->occ_refs_culled,
                           (unsigned)osk_grass_stats()->chunks_hidden, (unsigned)osk_world_stats()->occ_us, (unsigned)(osk_res_occluders_waiting() >> 10));
                    const OskGfxExtraStats *x = osk_gfx_extra_stats();
                    if (x) printf("script: WORK %4.1f s: renderer %.1f ms (sorting %.1f, drawing %.1f), waits %.1f + %.1f; %u clouds %u us (what of them is clear %u, %u cut); world %u us, its clouds %u\n", (double)SC.waited, (double)osk_gfx_stats()->cpu_submit_ms,
                                  (double)x->sort_us * 0.001, (double)x->draw_us * 0.001, (double)x->wait_begin_us * 0.001, (double)x->wait_end_us * 0.001, (unsigned)x->clouds, (unsigned)x->clouds_us, (unsigned)x->clouds_new_us, (unsigned)x->clouds_cut, (unsigned)osk_world_stats()->update_us, (unsigned)osk_world_stats()->clouds_us);
                    zl = 0;
                    for (int i = 0; i < ZONES; i++) zl += snprintf(zt + zl, sizeof zt - (size_t)zl, " %s %.2f", zone[i], (double)(zsum[i] / (f32)frames));
                    printf("script: MEAN %4.1f s:%s\n", (double)SC.waited, zt);
                    printf("script: LOADER %4.1f s: put off %u, shapes %u, handles %u, shares %u, trims %u, reads %u, handles %u us; %u trims so far\n", (double)SC.waited, (unsigned)(rp[0] / frames), (unsigned)(rp[1] / frames),
                           (unsigned)(rp[2] / frames), (unsigned)(rp[3] / frames), (unsigned)(rp[4] / frames), (unsigned)(rp[5] / frames), (unsigned)(rp[6] / frames), (unsigned)osk_res_stats()->tex_trims);
                    for (int i = 0; i < 10; i++) ppl[i] /= frames;
                    unsigned gait[2];
                    osk_actors_gaits(&gait[0], &gait[1]);
                    printf("script: PEOPLE %4.1f s: %u, %u in sight, %u posed, %u limp; update %u us: poses %u in %u, ways %u, those far off %u; drawn %u us; %u walk, %u run\n", (double)SC.waited,
                           (unsigned)ppl[0], (unsigned)ppl[1], (unsigned)ppl[2], (unsigned)ppl[3], (unsigned)ppl[4], (unsigned)ppl[5], (unsigned)ppl[6], (unsigned)ppl[7], (unsigned)ppl[8], (unsigned)ppl[9], gait[0], gait[1]);
                    from = SC.waited, dsum = gsum = 0., dmax = gmax = 0.f, frames = slow = samples = draws = 0;
                }
            }
            if (SC.waited < pace_t) return 0;
            osk_gfx_set_gpu_timing_ex(0, 1);
        } else if (!strcmp(cmd, "flicker")) { /* T: for T seconds, does the picture's light go up and down again from frame to frame? (32 x 18 blocks) */
            static u8 b[3][576];
            static u32 last, n, frames, moments, turns[576], amount[576], sum;
            if (SC.waited <= 0.f) last = n = frames = moments = sum = 0, memset(turns, 0, sizeof turns), memset(amount, 0, sizeof amount);
            u8 now[576];
            const u32 fr = osk_gfx_luma_points(now);
            if (fr && fr != last) {
                last = fr;
                memmove(b[0], b[1], 2u * sizeof b[0]), memcpy(b[2], now, sizeof now);
                if (++n > 2u) {
                    u32 at_once = 0, most = 0, where = 0;
                    for (u32 i = 0; i < 576u; i++) {
                        const int d = b[1][i] - b[0][i], e = b[2][i] - b[1][i], m = abs(d) < abs(e) ? abs(d) : abs(e);
                        if (d * e >= 0 || m < 3) continue;
                        turns[i]++, amount[i] += (u32)m, sum++, at_once++;
                        if ((u32)m > most) most = (u32)m, where = i;
                    }
                    frames++;
                    if (at_once >= 58u && moments++ < 6u)
                        printf("script: BLINK at %.2f s, frame %u: %u of 576 blocks up and down again, the most %u/255 at %u,%u\n", (double)SC.waited, (unsigned)fr, (unsigned)at_once, (unsigned)most, (unsigned)(where % 32u), (unsigned)(where / 32u));
                }
            }
            if (SC.waited < (f32)atof(a)) return 0;
            u32 top = 0;
            for (u32 i = 1; i < 576u; i++) if (amount[i] > amount[top]) top = i;
            printf("script: FLICKER %u frames, %.2f blocks a frame, %u blinks; the worst block %u,%u: %u times, %.1f/255 each\n", (unsigned)frames, (double)sum / (frames ? frames : 1u), (unsigned)moments,
                   (unsigned)(top % 32u), (unsigned)(top / 32u), (unsigned)turns[top], (double)amount[top] / (turns[top] ? turns[top] : 1u));
        } else if (!strcmp(cmd, "cpu")) { /* for T seconds: what each kind of effect takes of the processor's time, by turns of 20 frames */
            static const u32 leave[7] = {0, 0, OSK_LEAVE_EMIT, OSK_LEAVE_MEMBRANES, OSK_LEAVE_PARTICLES, OSK_LEAVE_ART, OSK_LEAVE_IMOD};
            static double submit[7], total[7];
            static u32 cnt[7], turn, on, shines;
            static double us[14];
            if (SC.waited <= 0.f) memset(submit, 0, sizeof submit), memset(total, 0, sizeof total), memset(cnt, 0, sizeof cnt), memset(us, 0, sizeof us), turn = on = shines = 0;
            if (turn % 20u >= 4u && !on) {
                const OskGfxExtraStats *x = osk_gfx_extra_stats();
                us[0] += x->prep_us, us[1] += x->sort_us - x->prep_us, us[2] += x->draw_us, us[3] += x->cpu_skin_us, us[4] += x->shadow_us, us[5] += x->wait_begin_us;
                for (u32 i = 0; i < 8u; i++) us[6u + i] += x->step_us[i];
            }
            if (turn % 20u >= 4u) submit[on] += (double)osk_gfx_stats()->cpu_submit_ms, total[on] += (double)osk_prof_last_cpu_ms(), cnt[on]++;
            if (osk_gfx_extra_stats()->shine_draws > shines) shines = osk_gfx_extra_stats()->shine_draws;
            if (++turn % 20u == 0u) on = (on + 1u) % 7u, g_osk_app_leave_out = leave[on], osk_gfx_set_shine(on != 1u);
            if (SC.waited < (f32)atof(a)) return 0;
            static const char *const what[7] = {"all", "no mirrors", "no given-off", "no body layers", "no particles", "no effect models", "no screen effects"};
            for (u32 i = 0; i < 7u; i++) printf("script: CPU %-18s submit %.2f ms, whole %.2f ms (%u)\n", what[i], submit[i] / (cnt[i] ? cnt[i] : 1u), total[i] / (cnt[i] ? cnt[i] : 1u), (unsigned)cnt[i]);
            const double k = 0.001 / (cnt[0] ? cnt[0] : 1u);
            printf("script: CPU of the submit: keys %.2f, sort %.2f, draws %.2f; people's skin %.2f, shadows %.2f, wait %.2f ms; %u draws\n", us[0] * k, us[1] * k, us[2] * k, us[3] * k, us[4] * k, us[5] * k, (unsigned)osk_gfx_stats()->draw_calls);
            printf("script: CPU of the keys and the sort: items %.2f, their order %.2f, governor %.2f, keys %.2f, kept %.2f | sorting %.2f, runs %.2f, wait for blocks %.2f ms\n", us[6] * k, us[7] * k, us[8] * k, us[9] * k, us[10] * k, us[11] * k, us[12] * k, us[13] * k);
            printf("script: CPU %u mirror draws\n", (unsigned)shines);
            g_osk_app_leave_out = 0, osk_gfx_set_shine(1);
        } else if (!strcmp(cmd, "models")) { /* every model of the data through the renderer: what does not fit goes to the log (scripts/vita_models.py) */
            static u32 pak, ent, seen, bad, full;
            if (SC.waited <= 0.f) pak = ent = seen = bad = full = 0;
            const OskGpuApi *g = osk_gfx_gpu_api();
            const u64 t0 = osk_time_us();
            while (pak < osk_pak_mount_count() && osk_time_us() - t0 < 25000u) {
                OskPak *p = osk_pak_mounted(pak);
                if (!p || ent / 2u >= osk_pak_entry_count(p)) { pak++, ent = 0; continue; }
                const OskPakEntry *e = &osk_pak_entries(p)[ent / 2u];
                OskPak *own = NULL;
                if (e->type != OSK_ASSET_MESH || osk_assets_find(e->key, &own) != e) { ent += 2u - (ent & 1u); continue; }
                void *cookie = NULL, *mem = g->mesh_alloc(g->user, e->size, &cookie);
                if (!mem) { /* what was given back is free a few frames later */
                    if (++full < 600u) return 0;
                    printf("models: NO ROOM for %016llx (%u bytes)\n", (unsigned long long)e->key, (unsigned)e->size);
                    ent += 2u - (ent & 1u), full = 0;
                    continue;
                }
                full = 0;
                OskGpuMesh gm = 0;
                int tested = 0;
                if (osk_pak_read_sync(p, e, 0, mem, e->size) == (s64)e->size) {
                    const OskMeshHeader *h = mem;
                    OskMaterial *mt = (OskMaterial *)((u8 *)mem + h->material_offset);
                    if (h->magic == OSK_MESH_MAGIC && (u64)h->material_offset + (u64)h->material_count * sizeof *mt <= e->size)
                        for (u32 i = 0; i < h->material_count; i++)
                            if (mt[i].flags & OSK_MAT_ALPHA_TEST) tested = 1, mt[i].flags |= ent & 1u ? OSK_MAT_AT_SOLID : 0u; /* the second time as those without holes */
                    if (!(ent & 1u) || tested) gm = g->mesh_create(g->user, cookie, NULL);
                }
                if (gm) {
                    char what[700];
                    if (osk_gfx_mesh_check(gm, what, sizeof what)) bad++, printf("models: %016llx %s%s\n", (unsigned long long)e->key, ent & 1u ? "(solid) " : "", what);
                    g->mesh_destroy(g->user, gm);
                } else {
                    g->mesh_alloc_cancel(g->user, cookie);
                    if (!(ent & 1u)) bad++, printf("models: %016llx NOT TAKEN\n", (unsigned long long)e->key);
                }
                seen += !(ent & 1u);
                ent += tested ? 1u : 2u - (ent & 1u);
                if (seen % 2000u == 0u && !(ent & 1u)) printf("models: %u so far, %u with faults\n", (unsigned)seen, (unsigned)bad);
            }
            if (pak < osk_pak_mount_count()) return 0;
            printf("models: %u looked at, %u with faults, %.0f s\n", (unsigned)seen, (unsigned)bad, (double)SC.waited);
            osk_gfx_program_check();
        } else if (!strcmp(cmd, "leave")) { /* OSK_LEAVE_* bits: what is not drawn from now on (0 = nothing) */
            g_osk_app_leave_out = (u32)strtoul(a, NULL, 0);
        } else if (!strcmp(cmd, "cost")) { /* for T seconds, a line a second: what each kind of effect takes of the graphics chip's time */
            static const u32 leave[7] = {0, OSK_LEAVE_EMIT, OSK_LEAVE_MEMBRANES, OSK_LEAVE_PARTICLES, OSK_LEAVE_ART, OSK_LEAVE_IMOD, OSK_LEAVE_CLOUDS};
            static double sum[7];
            static u32 cnt[7], on;
            static f32 from;
            if (SC.waited <= 0.f) memset(sum, 0, sizeof sum), memset(cnt, 0, sizeof cnt), on = 0, from = 0.f, osk_gfx_set_gpu_timing_ex(4, 1);
            const f32 ms = osk_gfx_stats()->gpu_frame_ms;
            if (ms > 0.f) sum[on] += (double)ms, cnt[on]++, on = (on + 1u) % 7u, g_osk_app_leave_out = leave[on];
            const int over = SC.waited >= (f32)atof(a);
            if (SC.waited - from >= 1.f || over) {
                double v[7];
                for (u32 i = 0; i < 7; i++) v[i] = cnt[i] ? sum[i] / cnt[i] : 0.;
                printf("script: COST %4.1f s: all %.2f ms; without given-off %.2f, body layers %.2f, particles %.2f, effect models %.2f, screen effects %.2f, cloud banks %.2f; room %.2f\n",
                       (double)SC.waited, v[0], v[1], v[2], v[3], v[4], v[5], v[6], (double)osk_body_emit_room());
                memset(sum, 0, sizeof sum), memset(cnt, 0, sizeof cnt), from = SC.waited;
            }
            if (!over) return 0;
            g_osk_app_leave_out = 0, osk_gfx_set_gpu_timing_ex(0, 1);
        } else if (!strcmp(cmd, "debug")) { /* OSK_GFX_DBG_* bits from now on (0 = none) */
            osk_gfx_set_debug((u32)strtoul(a, NULL, 0));
        } else if (!strcmp(cmd, "parts")) { /* for T seconds: what each kind of thing drawn takes of the graphics chip's time, left out by turns ("parts T BITS": of a picture without those OSK_GFX_DBG_* bits) */
            static const struct { u32 flag; const char *what; } part[] = {
                {0, "all"}, {OSK_GFX_DBG_SKIP_TERRAIN, "terrain"}, {OSK_GFX_DBG_SKIP_STATIC, "models"}, {OSK_GFX_DBG_SKIP_ACTORS, "people"},
                {OSK_GFX_DBG_SKIP_LOD, "distant models"}, {OSK_GFX_DBG_SKIP_TREELOD, "distant trees"}, {OSK_GFX_DBG_SKIP_GRASS, "grass"},
                {OSK_GFX_DBG_SKIP_WATER, "water"}, {OSK_GFX_DBG_SKIP_SKY, "sky"}, {OSK_GFX_DBG_SKIP_BLENDED, "see-through"},
                {OSK_GFX_DBG_NO_DISCARD, "alpha test"}, {OSK_GFX_DBG_NO_NORMALMAP, "normal maps"}, {OSK_GFX_DBG_NO_POINT_LIGHTS, "lamps"},
                {OSK_GFX_DBG_QUARTER_VIEWPORT, "3/4 of the pixels"}, {OSK_GFX_DBG_FLAT_FRAG, "pixel programs"}, {OSK_GFX_DBG_TEX_TINY, "texture reads"},
                {OSK_GFX_DBG_SKIP_DISCARD, "tested things"}, {OSK_GFX_DBG_SKIP_ALL, "the world"}};
            enum { PARTS = sizeof part / sizeof *part };
            static double sum[PARTS], tris[PARTS], draws[PARTS];
            static u32 cnt[PARTS], on, had, without;
            if (SC.waited <= 0.f) {
                memset(sum, 0, sizeof sum), memset(tris, 0, sizeof tris), memset(draws, 0, sizeof draws), memset(cnt, 0, sizeof cnt), on = had = 0, without = 0;
                const char *bits = strchr(a, ' ');
                if (bits) without = (u32)strtoul(bits, NULL, 0), osk_gfx_set_debug(without);
                osk_gfx_set_gpu_timing_ex(4, 1);
            }
            const f32 ms = osk_gfx_stats()->gpu_frame_ms;
            if (ms > 0.f && had++ % 6u > 2u) sum[on] += (double)ms, tris[on] += osk_gfx_stats()->triangles, draws[on] += osk_gfx_stats()->draw_calls, cnt[on]++; /* (the first ones after a change are still from before it) */
            if (ms > 0.f && had % 6u == 0u) on = (on + 1u) % PARTS, osk_gfx_set_debug(part[on].flag | without);
            if (SC.waited < (f32)atof(a)) return 0;
            const double all = cnt[0] ? sum[0] / cnt[0] : 0.;
            const double n0 = cnt[0] ? cnt[0] : 1.;
            printf("script: PARTS all %.2f ms, %.0f triangles, %.0f draws\n", all, tris[0] / n0, draws[0] / n0);
            for (u32 i = 1; i < PARTS; i++) printf("script: PARTS %-18s %6.2f ms, %6.0f triangles, %4.0f draws (%u)\n", part[i].what, cnt[i] ? all - sum[i] / cnt[i] : 0.,
                                                      cnt[i] ? tris[0] / n0 - tris[i] / cnt[i] : 0., cnt[i] ? draws[0] / n0 - draws[i] / cnt[i] : 0., (unsigned)cnt[i]);
            osk_gfx_set_debug(0), osk_gfx_set_gpu_timing_ex(0, 1);
        } else if (!strcmp(cmd, "bare")) {
            g_osk_app_draws = atoi(a) ? bare_draws : NULL;
        } else if (!strcmp(cmd, "each")) { /* two rounds of all models of the picture, those above A ms */
            if (SC.waited <= 0.f) memset(&EA, 0, sizeof EA), EA.state = 1, g_osk_app_draws = each_draws, osk_gfx_set_gpu_timing_ex(4, 1);
            const f32 ms = osk_gfx_stats()->gpu_frame_ms;
            if (ms > 0.f && EA.state == 2) {
                if (EA.had++ > 1u) EA.sum[EA.on] += ms, EA.cnt[EA.on]++;
                if (EA.had == 4u) EA.had = 0, EA.on = EA.on == EA.n ? 0u : EA.on + 1u;
            }
            if (EA.state == 1 || EA.cnt[EA.n] < 4u) return 0;
            const f32 all = EA.sum[0] / (f32)EA.cnt[0];
            printf("script: EACH all %.2f ms, %u models\n", (double)all, (unsigned)EA.n);
            for (u32 i = 0; i < EA.n; i++) {
                const f32 v = all - EA.sum[i + 1u] / (f32)EA.cnt[i + 1u];
                if (v >= (f32)atof(a)) printf("script: EACH %6.2f ms, %3u draws, pass %u lod %u mark %u, at %.0f %.0f %.0f\n", (double)v, (unsigned)EA.draws[i], (unsigned)(EA.kind[i] & 255u), (unsigned)(EA.kind[i] >> 8 & 255u), (unsigned)(EA.kind[i] >> 16), (double)EA.at[i][0], (double)EA.at[i][1], (double)EA.at[i][2]);
            }
            EA.state = 0, g_osk_app_draws = NULL, osk_gfx_set_gpu_timing_ex(0, 1);
        } else if (!strcmp(cmd, "gpu")) { /* what the graphics chip takes for a frame here, with and without the metals' mirrors */
            static double sum[3];
            static u32 cnt[3], on, seen;
            if (SC.waited <= 0.f) memset(sum, 0, sizeof sum), memset(cnt, 0, sizeof cnt), on = 1, seen = 0, osk_gfx_set_gpu_timing_ex(6, 1);
            const f32 ms = osk_gfx_stats()->gpu_frame_ms;
            if (ms > 0.f) sum[on] += (double)ms, cnt[on]++, osk_gfx_set_shine((int)(on = (on + 1u) % 3u));
            if (osk_gfx_extra_stats()->shine_draws > seen) seen = osk_gfx_extra_stats()->shine_draws;
            if (SC.waited < 9.f) return 0;
            osk_gfx_set_gpu_timing_ex(0, 1), osk_gfx_set_shine(1);
            printf("script: GPU %.2f ms, without mirrors %.2f ms, their vertices alone %.2f ms (%u, %u, %u frames), %u mirrors, %u draws\n", sum[1] / (cnt[1] ? cnt[1] : 1u), sum[0] / (cnt[0] ? cnt[0] : 1u),
                   sum[2] / (cnt[2] ? cnt[2] : 1u), (unsigned)cnt[1], (unsigned)cnt[0], (unsigned)cnt[2], (unsigned)seen, (unsigned)osk_gfx_stats()->draw_calls);
#endif
        } else if (!strcmp(cmd, "gaits")) { /* T: for T seconds, how many people outside a fight walk, and run, on average */
            static u32 sum[2], n;
            u32 w, r;
            if (SC.waited == 0.f) sum[0] = sum[1] = n = 0;
            osk_actors_gaits(&w, &r);
            sum[0] += w, sum[1] += r, n++;
            if (SC.waited < (f32)atof(a)) return 0;
            printf("script: GAITS %.2f walk, %.2f run of %u\n", (double)sum[0] / n, (double)sum[1] / n, (unsigned)osk_actors_stats()->active);
        } else if (!strcmp(cmd, "walk")) {
            SC.walks = SC.waited < (f32)atof(a);
            if (SC.walks) return 0;
        } else if (!strcmp(cmd, "limit")) SC.limit = (f32)atof(a);
        else if (!strcmp(cmd, "set")) { sscanf(a, "%x %u", &q, &st); osk_quest_set_stage(qs, q, st); }
        else if (!strcmp(cmd, "hours")) for (int i = 0, n = atoi(a); i < n; i++) osk_app_hour_passes(strstr(a, "asleep") != NULL, i == 0, i + 1 == n); /* he waits, or sleeps */
        else if (!strcmp(cmd, "survival")) { /* [on|off]: switches Survival Mode, and says how he is */
            char t[700];
            osk_app_survival_says(!strncmp(a, "on", 2) ? 1 : !strncmp(a, "off", 3) ? 0 : -1, t, sizeof t);
            printf("script: survival: %s\n", t);
        }
        else if (!strcmp(cmd, "tp")) { sscanf(a, "%f %f %f %f", &v[0], &v[1], &v[2], &v[3]); osk_app_teleport(v, v[3]); }
        else if (!strcmp(cmd, "go")) { /* over the loading screen; done once he is there */
            const int in = !strncmp(a, "in ", 3);
            sscanf(in ? a + 3 : a, "%x %f %f %f %f", &q, &v[0], &v[1], &v[2], &v[3]);
            if (SC.waited == 0.f) { osk_app_travel(in ? 0 : q, in ? q : 0, v, v[3]); return 0; }
            if (F->transition != OSK_APP_TRANSITION_NONE || SC.waited < 1.f) return 0;
        }
        else if (!strcmp(cmd, "begin")) { /* QUST LCTN: as the story manager starts it when he comes there */
            u32 loc = 0;
            sscanf(a, "%x %x", &q, &loc);
            printf("script: %s begins: %d\n", osk_quest_edid(qs, q), osk_quest_start_at(qs, q, loc));
        }
        else if (!strcmp(cmd, "there")) { /* QUEST [OFF]: where its open objectives lead, and nothing else done there */
            static OskQuestTarget t[16];
            char name[64] = "";
            sscanf(a, "%63s %f", name, &v[3]);
            if (SC.waited == 0.f) {
                const u32 n = osk_quest_active_targets(qs, t, 16);
                u32 k = 0;
                while (k < n && strcasecmp(osk_quest_edid(qs, t[k].quest), name)) k++;
                if (k == n) printf("script: %s leads nowhere\n", name);
                else {
                    const u32 to = t[k].container ? t[k].container : t[k].alias_ref;
                    u32 w = t[k].world, c = t[k].cell;
                    f32 p[3];
                    memcpy(p, t[k].pos, 12);
                    (void)osk_quest_ref_position(qs, to, p, &w, &c);
                    printf("script: %s objective %u: to %08x (for %08x) at %.0f %.0f %.0f world %08x cell %08x\n", name, t[k].objective, to, t[k].alias_ref, (double)p[0], (double)p[1], (double)p[2], w, c);
                    p[0] += v[3], p[2] += 20.f;
                    osk_app_travel(c ? 0 : w, c, p, 0.f);
                    return 0;
                }
            } else if (F->transition != OSK_APP_TRANSITION_NONE || SC.waited < 1.f) return 0;
        }
        else if (!strcmp(cmd, "activate")) {
            if (a[0] == '@') q = nearest_body(F->player_pos).ref_id;
            else sscanf(a, "%x", &q);
            osk_quest_activate(qs, q, 0x14u);
        }
        else if (!strcmp(cmd, "cast")) {
            sscanf(a, "%x", &q);
            const f32 p[3] = {F->player_pos[0], F->player_pos[1] + 150.f, F->player_pos[2]};
            printf("script: cast %08x: %d effects\n", q, app_magic_cast_now(q, p));
        }
        else if (!strcmp(cmd, "casts")) { /* REF SPEL */
            u32 ref = 0;
            sscanf(a, "%x %x", &ref, &q);
            osk_app_test_cast(ref, q);
        }
        else if (!strcmp(cmd, "explode")) { /* EXPL AHEAD [UP] */
            v[0] = 400.f;
            sscanf(a, "%x %f %f", &q, &v[0], &v[1]);
            printf("script: explosion %08x: %s\n", q, osk_app_test_explode(q, v[0], v[1]) ? "goes off" : "no such record");
        }
        else if (!strcmp(cmd, "hurt")) { char t[64]; snprintf(t, sizeof t, "player.modav health -%s", a); osk_console_exec(t); }
        else if (!strcmp(cmd, "console")) {
            osk_console_clear_log();
            osk_console_exec(a);
            for (u32 i = osk_console_log_count(); i-- > 0;) printf("console: %s\n", osk_console_log_line(i));
        }
        else if (!strcmp(cmd, "bot")) osk_app_set_bot(atoi(a));
        else if (!strcmp(cmd, "die")) osk_app_test_die();
        else if (!strcmp(cmd, "solve")) {
            if (!solve_step(qs, F->player_pos, dt) && SC.waited < (f32)atof(a)) return 0;
            if (SC.waited >= (f32)atof(a)) printf("solve: NOT solved in %.0f s\n", (double)SC.waited);
        }
        else if (!strcmp(cmd, "mash")) {
            char bn[64] = "r";
            f32 secs = 0.f;
            static u32 blows;
            sscanf(a, "%f %63s", &secs, bn);
            const u32 b = buttons(bn);
            if (SC.waited <= dt) blows = osk_app_combat_info()->npc_hits;
            if (fmodf(SC.waited, 0.125f) < dt) SC.press = b;
            if (SC.waited < secs) return 0;
            printf("script: %u blows landed in %.1f s\n", osk_app_combat_info()->npc_hits - blows, (double)SC.waited);
        } else if (!strcmp(cmd, "keep")) {
            char bn[64] = "r";
            f32 secs = 0.f;
            sscanf(a, "%f %63s", &secs, bn);
            const u32 b = buttons(bn);
            if (SC.waited <= dt) SC.press = b;
            SC.held = SC.waited < secs ? b : 0;
            if (SC.waited < secs) return 0;
        } else if (!strcmp(cmd, "hold")) { /* on through the next steps, until "hold 0" */
            SC.press |= SC.held = buttons(a);
        } else if (!strcmp(cmd, "shout")) { /* SHOU WOOP WOOP WOOP: he knows it with these words, and it goes into the voice slot */
            u32 w[3] = {0};
            sscanf(a, "%x %x %x %x", &q, &w[0], &w[1], &w[2]);
            if (SC.waited == 0.f) {
                for (int i = 0; i < 3; i++) if (w[i]) osk_quest_set_word_state(qs, w[i], OSK_QWORD_LEARNED | OSK_QWORD_UNLOCKED);
                osk_quest_add_spell(qs, 0x14u, q, 1);
            }
            if (SC.waited < 1.f) return 0;
            printf("script: shout %08x: %d\n", q, app_magic_equip_shout(q));
        } else if (!strcmp(cmd, "equip")) { /* FORM [hand: 0 right, 1 left] */
            int hand = 0;
            sscanf(a, "%x %d", &q, &hand);
            const int on = osk_inv_equip_hand(q, hand, 1);
            if (on == OSK_OK) osk_app_test_equipped(q); /* (as the inventory menu: its scripts hear of it) */
            printf("script: equip %08x into hand %d: %d\n", q, hand, on);
        } else if (!strcmp(cmd, "spell")) { /* SPEL [hand: 0 left, 1 right]: into that hand; he learns it first */
            int hand = 0;
            char t[48];
            sscanf(a, "%x %d", &q, &hand);
            snprintf(t, sizeof t, "player.addspell %08x", q);
            osk_console_exec(t);
            printf("script: spell %08x into hand %d: %d\n", q, hand, app_magic_equip_spell(hand, q));
        } else if (!strcmp(cmd, "pair")) { /* A IDLE B: what a script has the two do together; @BASE: the nearest one of that NPC */
            char w[2][16] = {"", ""};
            u32 idle = 0;
            sscanf(a, "%15s %x %15s", w[0], &idle, w[1]);
            const u32 x = body_named(w[0], F->player_pos), y = body_named(w[1], F->player_pos);
            printf("script: pair %08x %08x: %d\n", x, y, osk_app_pair(x, idle, y));
        } else if (!strcmp(cmd, "finish")) { /* NAME|- [CAMERA] */
            char move[48] = "-";
            int cam = -1;
            sscanf(a, "%47s %d", move, &cam);
            osk_app_finish_with(move, cam);
        } else if (!strcmp(cmd, "strike")) { /* [left|both|power]: goes up to the nearest living one and strikes, until a finishing move begins */
            if (osk_app_finishing() || (SC.waited > (living_body(F->player_pos).dragon ? 60.f : 20.f))) printf("script: %s\n", osk_app_finishing() ? "struck" : "NO finishing move");
            else {
                const f32 t = fmodf(SC.waited, 1.f);
                const OskActorState him = living_body(F->player_pos);
                const f32 far = him.ref_id ? hypotf(F->player_pos[0] - him.pos[0], F->player_pos[1] - him.pos[1]) : 0.f;
                if (him.ref_id && him.dragon) { /* down with it, and to its head */
                    osk_actors_dragon_rend(him.ref_id, 60.f);
                    const int down = osk_actors_can_pair(him.ref_id);
                    if (t < dt && down) {
                        const f32 at[3] = {him.pos[0] + sinf(him.heading) * 420.f, him.pos[1] + cosf(him.heading) * 420.f, him.pos[2] + 10.f};
                        osk_app_teleport(at, him.heading + 3.14159265f);
                    }
                    if (down && far < 500.f && t >= 0.8f && t < 0.8f + dt) SC.press = OSK_BTN_R;
                } else if (him.ref_id && t < dt && far > 125.f) {
                    const f32 w = atan2f(F->player_pos[0] - him.pos[0], F->player_pos[1] - him.pos[1]);
                    osk_app_teleport((f32[3]){him.pos[0] + sinf(w) * 95.f, him.pos[1] + cosf(w) * 95.f, him.pos[2] + 10.f}, w + 3.14159265f);
                } else if (him.ref_id && t < 0.4f) osk_app_test_aim((f32[3]){him.pos[0], him.pos[1], him.pos[2] + 60.f});
                else if (t < 0.4f + (!strcmp(a, "power") || !strcmp(a, "both") ? 0.5f : dt)) SC.press = !strcmp(a, "left") ? OSK_BTN_L : !strcmp(a, "both") ? OSK_BTN_L | OSK_BTN_R : OSK_BTN_R;
                return 0;
            }
        } else if (!strcmp(cmd, "spell")) { /* HAND (0 left, 1 right) SPEL, 0: none */
            int hand = 1;
            sscanf(a, "%d %x", &hand, &q);
            printf("script: spell %08x into hand %d: %d\n", q, hand, app_magic_hold(q, hand, q != 0));
        } else if (!strcmp(cmd, "use")) { /* REF, or @: the nearest person, alive or dead */
            static u32 body;
            if (SC.waited <= 0.f) body = a[0] == '@' ? nearest_body(F->player_pos).ref_id : 0u;
            if (sscanf(a, "%x", &q) != 1) q = body;
            if (!use_step(q, dt) && SC.waited < SC.limit) return 0;
            printf("script: %s %08x after %.1f s\n", SC.waited < SC.limit ? "uses" : "NEVER offered:", q, (double)SC.waited);
        } else if (!strcmp(cmd, "talk")) { /* REF: stands before somebody and speaks to them */
            static u32 was;
            sscanf(a, "%x", &q);
            if (SC.waited <= 0.f) was = 0;
            if (!(osk_dialogue_active() && osk_dialogue_view()->speaker == q) && SC.waited < SC.limit) {
                if (!osk_dialogue_active() && use_step(q, dt)) was++;
                if (was < 6) return 0;
            }
            printf("script: %s %08x\n", osk_dialogue_active() ? "talks to" : "NOT heard by", q);
        } else if (!strcmp(cmd, "visit")) { /* REF: over a loading screen to where they are now */
            if (SC.waited <= 0.f) {
                f32 p[3];
                u32 w = 0, c = 0;
                if (sscanf(a, "%x", &q) != 1 || !osk_quest_ref_position(qs, q, p, &w, &c)) printf("script: %s is nowhere\n", a);
                else { p[1] -= 120.f, p[2] += 10.f, osk_app_travel(c ? 0 : w, c, p, 0.f); return 0; }
            } else if (F->transition != OSK_APP_TRANSITION_NONE || SC.waited < 1.f) return 0;
        } else if (!strcmp(cmd, "say")) { /* PART|OTHER PART: the choice with that in it, once there is one to make; "-": only reads them out */
            static u32 turn;
            const OskDialogueView *v = osk_dialogue_view();
            if (SC.waited <= 0.f) turn = 0;
            if (osk_dialogue_active() && (v->speaking || !v->nchoices) && SC.waited < SC.limit) {
                if (v->speaking && v->turn != turn && v->line[0]) printf("script: THEY %08x: %s\n", v->info, v->line), turn = v->turn;
                return 0;
            }
            const u32 pick = osk_dialogue_active() ? strcmp(a, "-") ? choice_with(v->choices, v->nchoices, a) : v->nchoices : 0;
            for (u32 i = 0; osk_dialogue_active() && i < v->nchoices; i++) printf("script: %s%s\n", i == pick ? "SAYS " : "MAY  ", v->choices[i]);
            if (!osk_dialogue_active()) printf("script: no talk (any more) to say \"%s\" in\n", a);
            else if (pick < v->nchoices) osk_dialogue_choose(pick);
            else if (a[0] != '-') printf("script: NOT offered: \"%s\"\n", a);
        } else if (!strcmp(cmd, "gift")) { /* FORM [N] | - : in the gift menu, and out of it; "-" prints what it would take */
            const OskInventory *p = osk_inv_player();
            s32 n = 1, gone = 0;
            u32 i = 0;
            if (!osk_ui_active() && SC.waited < SC.limit) return 0;
            sscanf(a, "%x %d", &q, &n);
            for (u32 k = 0; k < p->n; k++) {
                OskItemInfo it;
                if (!ui_gift_takes(&p->s[k])) continue;
                osk_items_get(p->s[k].form, &it);
                if (a[0] == '-') printf("script: TAKES %08x \"%s\"\n", osk_item_base(p->s[k].form), it.name);
                if (q && osk_item_base(p->s[k].form) == q) i = k + 1u;
            }
            if (i) gone = ui_inv_give_gift(i - 1u, n);
            printf("script: GIVES %08x x%d%s\n", q, gone, osk_ui_active() ? "" : " (no menu)");
            osk_ui_open(OSK_UI_NONE);
            osk_app_pause(0);
        } else if (!strcmp(cmd, "listen")) { /* until the talk is over */
            static u32 turn;
            const OskDialogueView *v = osk_dialogue_view();
            if (SC.waited <= 0.f) turn = 0;
            if (osk_dialogue_active() && SC.waited < SC.limit) {
                if (v->speaking && v->turn != turn && v->line[0]) printf("script: THEY %08x: %s\n", v->info, v->line), turn = v->turn;
                if (!v->speaking && v->nchoices && SC.waited > 1.f) osk_dialogue_leave();
                return 0;
            }
        } else if (!strcmp(cmd, "vars")) { /* FORM[/ALIAS] [PART]: the variables of its scripts, those with PART in their name */
            ScriptVars sv = {strchr(a, ' ') ? strchr(a, ' ') + 1 : ""};
            u32 alias = 0;
            if (sscanf(a, "%x/%u", &q, &alias) == 2) alias++;
            if (osk_quest_app_vm()) osk_script_form_each_var(osk_quest_app_vm(), q, (u16)alias, print_var, &sv);
        } else if (!strcmp(cmd, "alias")) { /* QUEST: whom its aliases hold */
            sscanf(a, "%x", &q);
            printf("script: QUEST %08x %s, stage %d\n", q, osk_quest_is_running(qs, q) ? "runs" : "does not run", (int)osk_quest_get_stage(qs, q));
            for (u32 i = 0; i < 160; i++) if (osk_quest_alias_ref(qs, q, i)) printf("script: ALIAS %u = %08x\n", i, osk_quest_alias_ref(qs, q, i));
        } else if (!strcmp(cmd, "who")) { /* REF ...: where they are and what they do */
            for (char *t = strtok((char *)a, " "); t; t = strtok(NULL, " ")) {
                OskActorSimInfo si = {0};
                OskActorState as = {0};
                f32 p[3] = {0};
                u32 w = 0, c = 0;
                q = (u32)strtoul(t, NULL, 16);
                (void)osk_quest_ref_position(qs, q, p, &w, &c);
                osk_actors_sim_info(q, &si), osk_actors_get(q, &as);
                printf("script: WHO %08x quest %.0f %.0f %.0f %08x/%08x | %s%s%.0f %.0f %.0f %08x/%08x package %08x proc %u quest package %08x%s%s\n", q, (double)p[0], (double)p[1], (double)p[2], w, c,
                       osk_quest_ref_disabled(qs, q) ? "OFF " : "", as.loaded ? "loaded " : "", (double)as.pos[0], (double)as.pos[1], (double)as.pos[2], as.world, as.cell, si.package, si.proc, osk_quest_ai_current_package(qs, q),
                       as.rests == 2 ? " in bed" : as.rests ? " seated" : "", as.dead ? " dead" : "");
            }
        } else if (!strcmp(cmd, "state")) { /* REF ...: is it there, or disabled? */
            int used = 0;
            for (const char *p = a; sscanf(p, "%x%n", &q, &used) == 1; p += used) printf("script: STATE %08x %s%s%s\n", q, osk_quest_ref_disabled(qs, q) ? "disabled" : "enabled", osk_quest_actor_restrained(qs, q) ? " held" : "", osk_quest_actor_state(qs, q) & OSK_QAS_DESTROYED ? " destroyed" : "");
        } else if (!strcmp(cmd, "hire")) { /* REF: he comes along, as after "Follow me, I need your help." */
            if (sscanf(a, "%x", &q) != 1) q = living_body(F->player_pos).ref_id;
            OskScriptVM *vm = osk_quest_app_vm();
            const OskScriptValue who = osk_script_obj(q, 0);
            const OskScriptInst dlg = osk_script_instance_find(vm, 0x750BAu, 0, osk_script_name(vm, "dialoguefollowerscript"));
            printf("script: hires %08x: %d\n", q, dlg && osk_script_call(vm, dlg, osk_script_name(vm, "setfollower"), &who, 1));
        } else if (!strcmp(cmd, "work")) {
            char what[320];
            u32 who = 0;
            sscanf(a, "%x %x", &q, &who);
            if (osk_actors_test_furniture(who, q, osk_app_collision(), what, sizeof what) != 2 && SC.waited < SC.limit) return 0;
            printf("script: work %08x: %s after %.1f s\n", q, what, (double)SC.waited);
        } else if (!strcmp(cmd, "eyes")) { /* what the eye adaptation measures and stands at */
            f32 e[6];
            osk_app_exposure_probe(e);
            printf("script: eye: scene %.3f adapt %.3f fast %.3f, the picture itself %.3f\n", (double)e[5], (double)e[3], (double)e[4], (double)e[1]);
        } else if (!strcmp(cmd, "distant")) { /* how many of the cells around have taken their distant buildings' place, and how many still wait */
            const OskWorldStats *ws = osk_world_stats();
            printf("script: DISTANT %u cells stand for themselves, %u still wait for models, %u blocks cut; %u draws, %u of them distant\n", ws->lod_cells_covered, ws->lod_cells_streaming, ws->lod_partial, ws->draws, ws->draws_lod);
        } else if (!strcmp(cmd, "noimod")) { /* takes the screen effects of scripts away (a word wall's dark) */
            osk_imod_reset();
        } else if (!strcmp(cmd, "particles")) { /* the emitters that are at work, in the log */
            osk_particles_log_slots(), osk_body_emit_log();
        } else if (!strcmp(cmd, "walls")) {
#ifndef __vita__
            osk_app_test_walls();
#endif
        } else if (!strcmp(cmd, "prop")) { /* REF [EVENT]: how a placed thing that moves stands, or that is played on it */
            OskWorldPropState st;
            u32 sets = 0, gone = 0;
            char play[40] = "";
            sscanf(a, "%x %39s", &q, play);
            const u32 parts = osk_app_test_prop(q, play[0] ? play : NULL, &gone, NULL);
            printf("script: PROP %08x %s%s: %u parts, %u of them not to be seen\n", q, play[0] ? "plays " : "stands", play, parts, gone);
            if (osk_world_prop_state(q, &st)) printf("script: PROP %08x \"%s\" %s, value %.3f, %.2f s, source %d, moved %d, part sets %u of %u\n", q, st.anim, st.animating ? "moving" : "still", (double)st.value, (double)st.duration, st.source, st.moved, osk_world_prop_part_sets(&sets), sets);
            else printf("script: PROP %08x as it was placed\n", q);
            if (osk_quest_app_sys()) printf("script: PROP %08x is %s\n", q, osk_quest_ref_disabled(osk_quest_app_sys(), q) ? "switched off" : "there");
            int gate_open, gate_solid;
            f32 gate_t;
            if (osk_app_test_gate(q, &gate_open, &gate_t, &gate_solid)) printf("script: GATE %08x %s, %.2f of the way open, %s\n", q, gate_open ? "open" : "shut", (double)gate_t, gate_solid ? "in the way" : "out of the way");
        } else if (!strcmp(cmd, "hands")) {
            OskInvEquipStats es;
            u32 sp = 0, hs = 0;
            osk_inv_equip_stats(&es);
            const u32 bound = app_magic_bound(&sp, &hs);
            printf("script: HANDS right %08x left %08x shield %08x bow %d | spells L %08x R %08x | bound %08x | arrows %08x x%u | drawn %u\n", es.weapon, es.offhand_weapon, es.shield,
                   es.weapon_anim == 7, app_magic_held(0), app_magic_held(1), bound, es.ammo, es.ammo_count, osk_app_combat_info()->weapon_drawn);
        }
        else if (!strcmp(cmd, "journal")) { /* what the journal and the compass show */
            static u32 qf[2048];
            const u32 nq = osk_quest_list_touched(qs, qf, 2048);
            for (u32 i = 0; i < nq; i++) {
                const OskRecQust *q = (const OskRecQust *)osk_rec_find(osk_quest_tables(qs)->qust, qf[i]);
                const OskRecQuestObjective *o = q ? (const OskRecQuestObjective *)osk_rec_list(osk_quest_tables(qs)->qust, q->objectives, 8) : NULL;
                for (u32 k = 0; q && k < q->objectives.count; k++) {
                    const int os = osk_quest_objective_state(qs, qf[i], o[k].index);
                    if (os > 0) printf("journal: %08x \"%s\" stage %d objective %u state %d\n", qf[i], osk_quest_name(qs, qf[i]), (int)osk_quest_get_stage(qs, qf[i]), o[k].index, os);
                }
            }
            OskQuestTarget qt[32];
            const u32 nt = osk_quest_active_targets(qs, qt, 32);
            for (u32 i = 0; i < nt; i++) printf("journal: marker of %08x objective %u: ref %08x at %.0f %.0f %.0f\n", qt[i].quest, qt[i].objective, qt[i].alias_ref, (double)qt[i].pos[0], (double)qt[i].pos[1], (double)qt[i].pos[2]);
        }
        else if (!strcmp(cmd, "av")) { /* the player's health, magicka, stamina now (regen measurements) */
            const OskAppCombatInfo *ci = osk_app_combat_info();
            printf("HOST av t=%.2f health %.2f/%.0f magicka %.2f/%.0f stamina %.2f/%.0f combat %u\n", (double)SC.clock,
                   (double)ci->av[0], (double)ci->av_max[0], (double)ci->av[1], (double)ci->av_max[1], (double)ci->av[2],
                   (double)ci->av_max[2], (unsigned)ci->in_combat);
        }
        else if (!strcmp(cmd, "killfoes") || !strcmp(cmd, "dump")) {
            OskActorState as[64];
            const u32 n = osk_actors_list(as, 64);
            const f32 r = (f32)atof(a);
            int crouched, drawn;
            osk_app_test_stance(&crouched, &drawn);
            if (cmd[0] == 'd') printf("script: player sneak %d armed %d\n", crouched, drawn);
            for (u32 i = 0; i < n; i++) {
                const f32 dx = as[i].pos[0] - F->player_pos[0], dy = as[i].pos[1] - F->player_pos[1];
                if (dx * dx + dy * dy > r * r) continue;
                const OskCombatant *c = osk_combatant_get(as[i].ref_id);
                f32 film;
                const f32 op = osk_actors_opacity(as[i].ref_id, &film);
                if (cmd[0] == 'd' && c) printf("script: actor %08x npc %08x obeys %08x hostile %d (rule %d) fighting %d foe %08x health %.0f mood %x lies %.1f opacity %.2f film %.2f\n", as[i].ref_id, as[i].npc_id,
                    osk_quest_commander(qs, as[i].ref_id), (c->flags & OSK_CBT_F_HOSTILE) != 0, osk_quest_actor_hostile_as(qs, as[i].ref_id, as[i].npc_id), (c->flags & OSK_CBT_F_IN_COMBAT) != 0, c->foe, (double)c->av.cur[0], (unsigned)c->mood, (double)c->paralyze_t, (double)op, (double)film);
                OskActorHeard heard;
                if (cmd[0] == 'd') printf("script: actor %08x at %.0f %.0f %.0f dead %d sneak %d armed %d height %.0f\n", as[i].ref_id, (double)as[i].pos[0], (double)as[i].pos[1], (double)as[i].pos[2], as[i].dead, as[i].sneaking,
                    osk_actors_heard(as[i].ref_id, &heard) && heard.armed, (double)as[i].cap_height);
                else if (!as[i].dead && c && c->flags & OSK_CBT_F_HOSTILE) osk_actors_command(as[i].ref_id, OSK_ACTOR_CMD_DIE);
            }
        } else if (!strcmp(cmd, "props")) { /* who holds AnimObjects or uses furniture */
            printf("script: furniture clips: %u uses, %u KB\n", osk_actors_stats()->furn_clip_sets, osk_actors_stats()->furn_clip_bytes >> 10);
            for (u32 k = 0; k < 256; k++) {
                OskActorInfo ai;
                if (osk_actors_debug_info(k, &ai) && (ai.props || ai.furn_state))
                    printf("script: actor %08x holds %u, furniture %08x (kind %u, state %u) at %.0f %.0f %.0f\n", ai.ref_id, ai.props, ai.furn_ref, ai.furn_kind, ai.furn_state, (double)ai.pos[0], (double)ai.pos[1], (double)ai.pos[2]);
            }
        } else if (!strcmp(cmd, "bag")) { /* what the player carries, as the menus name and price it */
            const OskInventory *inv = osk_inv_player();
            for (u32 i = 0; i < inv->n; i++) {
                OskItemInfo it;
                osk_items_get(inv->s[i].form, &it);
                printf("script: bag %08x x%d \"%s\" value %d weight %.1f%s\n", (unsigned)inv->s[i].form, (int)inv->s[i].count, it.name, (int)it.value,
                       (double)it.weight, osk_items_is_list(inv->s[i].form) ? " A LIST" : "");
            }
        } else if (!strcmp(cmd, "press")) SC.press = buttons(a);
        else if (!strcmp(cmd, "close")) osk_ui_open(OSK_UI_NONE), osk_app_pause(0); /* every menu */
        else if (!strcmp(cmd, "stick")) {
            sscanf(a, "%f %f %f", &v[0], &v[1], &v[2]);
            const int on = SC.waited < v[2];
            SC.stick[0] = on || v[2] <= 0.f ? v[0] : 0.f, SC.stick[1] = on || v[2] <= 0.f ? v[1] : 0.f; /* (0 seconds: until the next) */
            if (on) return 0;
        }
        else if (!strcmp(cmd, "swim")) osk_app_test_swim(NULL);
        else if (!strcmp(cmd, "watch")) SC.watch = atoi(a);
        else if (!strcmp(cmd, "aim")) SC.aims = (f32)atof(a); /* UP: the camera stays on the nearest living one, so high above its feet; 0: no more */
        else if (!strcmp(cmd, "spin")) SC.spin = (f32)atof(a); /* DEG: the camera turns so many degrees a second while the next commands run; 0: no more */
        else if (!strcmp(cmd, "view")) osk_app_test_view(atoi(a));
        else if (!strcmp(cmd, "face")) osk_app_race_menu_camera(atoi(a)); /* 0, 1: before the player's face */
        else if (!strcmp(cmd, "tex")) { /* PATH: which of its sizes a texture is there in (0 = the largest), and how the memory is shared out */
            char says[640];
            osk_res_texture_says(osk_path_key(a), says, sizeof says);
            printf("script: TEX %s: %s\n", a, says);
        }
        else if (!strcmp(cmd, "want")) { /* PATH.nif, or "map": how long until a model a menu shows, or the map, is there as it should be */
            static OskResMesh h;
            const int map = !strcmp(a, "map");
            int there = 0;
            f32 took = SC.waited;
            const u64 t0 = osk_time_us();
            if (map) /* (all at once: the game's own frame puts the map away when its screen is not open) */
                for (took = 0.f; !there && took < 8.f; took = (f32)(osk_time_us() - t0) * 1e-6f) {
                    there = osk_app_map_frame(0x3cu, (f32[3]){20000.f, -60000.f, 90000.f}, 0.f, -0.9f) && osk_world_map_whole();
                    nanosleep(&(struct timespec){0, 1000000}, NULL);
                }
            else {
                const OskResSubmeshInfo *subs;
                u32 n;
                if (SC.waited == 0.f) h = osk_res_mesh_acquire(osk_path_key(a), OSK_RES_PRIORITY_MENU);
                osk_res_touch(h, OSK_RES_PRIORITY_MENU);
                there = h && osk_res_mesh_draw_info(h, &subs, &n, NULL) != 0;
                if (!there && SC.waited < 8.f) { nanosleep(&(struct timespec){0, 1000000}, NULL); return 0; } /* (the simulator does not wait for its reads by itself) */
            }
            char says[640];
            osk_res_texture_says(0, says, sizeof says);
            printf("script: WANT %s: %s after %.2f s; %s\n", a, there ? "there" : "NOT THERE", (double)took, says);
            if (map) osk_world_map_close();
            else if (h) osk_res_release(h), h = 0;
        }
        else if (!strcmp(cmd, "menu")) { /* lock [LEVEL], book FORM or map, as the game opens it: how long until it shows what it is about (it stays open: "close") */
            static u64 t0;
            const OskFrameView *mv;
            OskDrawList *ml;
            const OskUiScreen is = a[0] == 'l' ? OSK_UI_LOCK : a[0] == 'b' ? OSK_UI_BOOK : OSK_UI_MAP;
            if (SC.waited <= 0.f) {
                t0 = osk_time_us();
                if (is == OSK_UI_LOCK) osk_ui_open_lock(0, (u32)atoi(a + 4) ? (u32)atoi(a + 4) : 25u);
                else if (is == OSK_UI_BOOK) osk_ui_open_book((u32)strtoul(a + 4, NULL, 16), 0, 0, 0);
                else osk_ui_open(is);
                return 0;
            }
            const f32 took = (f32)(osk_time_us() - t0) * 1e-6f;
            const int there = osk_ui_screen() == is && (is == OSK_UI_MAP ? took > 0.1f && osk_world_map_whole() : is == OSK_UI_BOOK ? osk_ui_book_shown() : osk_ui_model_draws(&mv, &ml));
            if (!there && took < 10.f) return 0;
            printf("script: MENU %s: %s after %.2f s\n", a, there ? "there" : "NOT THERE", (double)took);
        }
        else if (!strcmp(cmd, "put")) { /* FORM [N]: goes into the next container he opens, and nothing comes out of that; 0 0: only that */
            u32 n = 1;
            if (sscanf(a, "%x %u", &q, &n) >= 1 && s_put.count < 16) s_put.form[s_put.count] = q, s_put.n[s_put.count++] = n;
        }
        else if (!strcmp(cmd, "read")) { /* FORM: opens the book or note he carries, as from the bag ("close" after it) */
            sscanf(a, "%x", &q);
            printf("script: reads %08x: %d\n", q, osk_ui_read_book(q));
        }
        else if (!strcmp(cmd, "near")) {
            f32 m[12];
            v[0] = 150.f, v[2] = 40.f;
            OskActorState body = {0};
            if (a[0] == '@') { /* the nearest person, alive or dead */
                sscanf(a + 1, "%f %f %f", &v[0], &v[1], &v[2]);
                body = nearest_body(F->player_pos);
                q = body.ref_id;
                memset(m, 0, sizeof m), m[3] = body.pos[0], m[7] = body.pos[1], m[11] = body.pos[2];
            } else {
                sscanf(a, "%x %f %f %f", &q, &v[0], &v[1], &v[2]);
                if (osk_actors_get_loaded(q, &body)) memset(m, 0, sizeof m), m[3] = body.pos[0], m[7] = body.pos[1], m[11] = body.pos[2];
                else body.ref_id = 0;
            }
            if (!body.ref_id && !osk_world_ref_matrix(q, m)) printf("script: %08x is not here\n", q);
            else {
                const f32 w = v[1] * 0.01745329f + (body.ref_id && a[0] != '@' ? body.heading : 0.f), p[3] = {m[3] + sinf(w) * v[0], m[7] + cosf(w) * v[0], m[11] + 10.f};
                if (SC.waited == 0.f) osk_app_teleport(p, w + 3.14159265f);
                if (SC.waited < 0.5f) return 0;
                osk_app_test_aim((f32[3]){m[3], m[7], m[11] + v[2]});
            }
        }
        else if (!strcmp(cmd, "shot")) { /* the next step comes a frame later */
            if (SC.waited == 0.f) { SC.shot = 7000u + SC.shots++, printf("script: picture %u = %s\n", SC.shot, a); return 0; }
        }
        else if (!strcmp(cmd, "quit")) return over(1);
        else if (SC.other) {
            const int r = SC.other(cmd, a, F, SC.waited, SC.limit);
            if (!r) return 0;
            if (r < 0) printf("script: NO such step: %s\n", SC.line);
        }
        char offer[OSK_PROMPT_LEN + 4] = "";
        if (osk_app_prompt()[0]) snprintf(offer, sizeof offer, " | %s", osk_app_prompt());
        for (char *c = offer; *c; c++) if (*c == '\n') *c = ' ';
        printf("script: [%.1f s] %s | player %.0f %.0f %.0f%s%s\n", (double)SC.waited, SC.line, (double)F->player_pos[0], (double)F->player_pos[1], (double)F->player_pos[2], offer, osk_ui_active() ? " | A MENU IS OPEN" : "");
        SC.have = 0;
    }
    return 0;
}

