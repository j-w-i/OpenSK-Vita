#include "app/host/reach.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "game/collision.h"
#include "game/player.h"
#include "platform/platform.h"
#include "platform/thread.h"
#include "core/profile.h"
#include "quest/quest.h"
#include "script/script_vm.h"
#include "ui/ui_console.h"
#include "world/world.h"

#define CELL 40.f          /* two places are the same within this */
#define NODES 400000u
#define DIRS 16
#define REGION 2600.f
#define FALL_MAX 900.f     /* deeper falls kill */

typedef struct Node { f32 p[3], g; s32 from; u8 how; } Node;
static Node *s_n;
static u32 s_nn;
static s32 *s_hash;        /* node + 1 */
static s32 *s_open;        /* a heap of those not tried from yet, the nearest to the goal on top */
static u32 s_nopen;
#define HASH (1u << 20)

static u32 key_of(const f32 p[3]) {
    const u32 x = (u32)(s32)floorf(p[0] / CELL), y = (u32)(s32)floorf(p[1] / CELL), z = (u32)(s32)floorf(p[2] / 48.f);
    return (x * 73856093u ^ y * 19349663u ^ z * 83492791u) & (HASH - 1u);
}
static int same(const f32 a[3], const f32 b[3]) {
    return floorf(a[0] / CELL) == floorf(b[0] / CELL) && floorf(a[1] / CELL) == floorf(b[1] / CELL) && floorf(a[2] / 48.f) == floorf(b[2] / 48.f);
}
static f32 dist(const f32 a[3], const f32 b[3]) {
    const f32 x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2];
    return sqrtf(x * x + y * y + z * z);
}
static void open_push(s32 i) {
    u32 k = s_nopen++;
    for (; k && s_n[s_open[(k - 1u) / 2u]].g > s_n[i].g; k = (k - 1u) / 2u) s_open[k] = s_open[(k - 1u) / 2u];
    s_open[k] = i;
}
static s32 open_pop(void) {
    if (!s_nopen) return -1;
    const s32 top = s_open[0], last = s_open[--s_nopen];
    u32 k = 0;
    for (u32 c; (c = 2u * k + 1u) < s_nopen; k = c) {
        if (c + 1u < s_nopen && s_n[s_open[c + 1u]].g < s_n[s_open[c]].g) c++;
        if (s_n[s_open[c]].g >= s_n[last].g) break;
        s_open[k] = s_open[c];
    }
    s_open[k] = last;
    return top;
}
static s32 add(const f32 p[3], const f32 goal[3], s32 from, u8 how) {
    u32 h = key_of(p);
    for (; s_hash[h]; h = (h + 1u) & (HASH - 1u))
        if (same(s_n[s_hash[h] - 1].p, p)) return -1;
    if (s_nn >= NODES) return -1;
    Node *n = &s_n[s_nn];
    memcpy(n->p, p, sizeof n->p);
    n->g = dist(p, goal), n->from = from, n->how = how;
    s_hash[h] = (s32)++s_nn;
    open_push((s32)s_nn - 1);
    return (s32)s_nn - 1;
}
enum { RUN, JUMP, SPRINT_JUMP, HOWS };
static const char *const kHow[HOWS] = {"runs", "jumps", "sprints and jumps"};
/* Goes on from `p` along `yaw`: 1 = stands somewhere afterwards (out). */
static int go(const OskGameSettings *gs, const OskCollisionWorld *w, const f32 p[3], f32 yaw, int how, f32 out[3]) {
    OskPlayer pl;
    osk_player_init(&pl, gs, p, yaw);
    pl.health_max = 100.f;
    pl.view_yaw = yaw;
    OskInput none = {0}, in = {0};
    for (int i = 0; i < (p == s_n[0].p ? 45 : 6); i++) osk_player_update(&pl, &none, 1.f / 30.f, w);
    if (!pl.grounded && !pl.swimming) return 0;
    in.ly = 1.f;
    f32 top = pl.pos[2];
    if (how == SPRINT_JUMP) { /* a run-up of a third of a second */
        in.buttons = gs->btn_sprint;
        for (int i = 0; i < 10; i++) osk_player_update(&pl, &in, 1.f / 30.f, w);
    }
    if (how != RUN) in.buttons |= gs->btn_jump, in.pressed = gs->btn_jump;
    for (int i = 0; i < 150; i++) {
        osk_player_update(&pl, &in, 1.f / 30.f, w);
        in.pressed = 0, in.buttons &= ~(u32)gs->btn_jump;
        if (pl.pos[2] > top) top = pl.pos[2];
        if (i >= (how == RUN ? 7 : 3) && (pl.grounded || pl.swimming)) break;
    }
    if (!pl.grounded && !pl.swimming) return 0;
    if (top - pl.pos[2] > FALL_MAX && !pl.swimming) return 0;
    memcpy(out, pl.pos, 12);
    return 1;
}
static void way_print(s32 i) { /* the turns of the way, from the start */
    static s32 way[4096];
    u32 n = 0;
    for (; i >= 0 && n < 4096u; i = s_n[i].from) way[n++] = i;
    printf("reach: the way, %u steps:", n);
    for (u32 k = n, said = 0; k-- > 0;) {
        const Node *a = &s_n[way[k]];
        if (k && k + 1u < n && a->how == RUN && (++said % 12u)) continue;
        printf(" %s(%.0f %.0f %.0f)", a->how == RUN ? "" : kHow[a->how], (double)a->p[0], (double)a->p[1], (double)a->p[2]);
    }
    printf("\n");
}

int reach_run(const char *spec, const OskAppFrame *(*step)(void)) {
    char place[32], more[200] = "";
    f32 at[3], goal[3];
    if (sscanf(spec, "%31s %f %f %f %f %f %f %199s", place, &at[0], &at[1], &at[2], &goal[0], &goal[1], &goal[2], more) < 7) return 2;
    const u32 world = place[0] == 'w' ? (u32)strtoul(place + 1, NULL, 16) : 0, cell = world ? 0 : (u32)strtoul(place, NULL, 16);
    f32 up[3] = {at[0], at[1], at[2] + 4.f};
    const OskAppFrame *F = step();
    osk_console_exec("tgm"); /* nobody there is to end the search */
    const u32 done = F->transitions_done;
    f32 in_at[3];
    const char *from = strstr(more, "from=");
    const int entered = from && sscanf(from + 5, "%f/%f/%f", &in_at[0], &in_at[1], &in_at[2]) == 3;
    if (osk_app_travel(world, cell, entered ? in_at : up, 0.f) != OSK_OK) { printf("reach: no such place %s\n", place); return 2; }
    for (int i = 0; i < 20000 && (F->transitions_done == done || F->transition != OSK_APP_TRANSITION_NONE); i++) F = step(), osk_thread_sleep_us(300);
    for (int i = 0, still = 0; i < 6000 && still < 240; i++) F = step(), still = F->static_cells_pending ? 0 : still + 1, osk_thread_sleep_us(300);
    if (entered) { /* the place is awake before he gets to where the search begins (an ambush, a trap) */
        osk_app_teleport(up, 0.f);
        for (int i = 0; i < 300; i++) F = step();
    }
    OskQuestSys *qs = osk_quest_app_sys();
    const OskWorldCell *cells[64];
    const u32 nc = osk_world_ready_cells(cells, 64);
    if (strstr(more, "doors") && qs) {
        u32 n = 0;
        for (u32 c = 0; c < nc; c++)
            for (u32 k = 0; k < cells[c]->ref_count; k++) {
                const OskCellRef *r = &cells[c]->refs[k];
                if ((r->flags & OSK_REFF_DOOR) && !osk_quest_door_open(qs, r->form_id)) osk_quest_door_use(qs, r->form_id, r->base_form_id, 0x14), n++;
            }
        for (int i = 0; i < 120; i++) step();
        printf("reach: %u doors used\n", n);
    }
    for (const char *u = strstr(more, "use="); u && qs; u = strchr(u, '+')) { /* one after the other, 6 s for each to be done */
        const u32 ref = (u32)strtoul(u += *u == '+' ? 1 : 4, NULL, 16);
        osk_quest_activate(qs, ref, 0x14u);
        for (int i = 0; i < 180; i++) step();
        printf("reach: used %08x", ref);
        OskScriptVM *vm = osk_quest_app_vm(); /* a puzzle's part: how it stands now (a thread still waiting leaves it "busy") */
        static const char *const kPart[] = {"dunKarthspirePillarPuzzle", "dunKarthspirePuzzleMaster", "default2StateActivator", "NorSarcophagusTopAnim01SCRIPT", "masterAmbushScript"};
        for (u32 k = 0; vm && k < OSK_ARRAY_COUNT(kPart); k++) {
            const OskScriptInst in = osk_script_instance_find(vm, ref, 0, osk_script_name(vm, kPart[k]));
            if (!in) continue;
            printf(", %s in state \"%s\"", kPart[k], osk_script_name_str(vm, osk_script_instance_state(vm, in)));
            const OskScriptInst m = osk_script_instance_find(vm, 0x50FAFu, 0, osk_script_name(vm, "dunKarthspirePuzzleMaster"));
            static const char *const kVar[] = {"::pillarAState_var", "::pillarBState_var", "::pillarCState_var", "::pillarSolved_var", "::questDone_var"};
            for (u32 v = 0; m && v < OSK_ARRAY_COUNT(kVar); v++) {
                OskScriptValue val = {0};
                if (osk_script_instance_get_var(vm, m, osk_script_name(vm, kVar[v]), &val) == OSK_OK) printf(" %s=%d", kVar[v] + 2, val.v.i);
            }
        }
        printf("\n");
    }
    const OskCollisionWorld *w = osk_app_collision();
    static OskGameSettings gs;
    osk_game_settings_defaults(&gs);
    s_n = (Node *)calloc(NODES, sizeof *s_n), s_hash = (s32 *)calloc(HASH, sizeof *s_hash), s_open = (s32 *)calloc(NODES, sizeof *s_open);
    if (!s_n || !s_hash || !s_open || !w) return 2;
    const int hows = strstr(more, "walk") ? 1 : HOWS;
    add(at, goal, -1, RUN);
    u32 tried = 0, best = 0;
    int found = -1;
    const u64 t0 = osk_time_us();
    /* Out of doors only what is about the player is solid: the places farther than REGION from where he stands wait, until one
     * of them is much nearer to the goal than all that is left here, or nothing is left here. Then he goes there. */
    static s32 far[NODES];
    u32 nfar = 0, moves = 0;
    f32 mid[3], far_g = 1e30f;
    memcpy(mid, at, sizeof mid);
    while (found < 0 && osk_time_us() - t0 < 500000000ull) { /* the open one nearest to the goal first */
        s32 i = open_pop();
        if (world && i >= 0 && hypotf(s_n[i].p[0] - mid[0], s_n[i].p[1] - mid[1]) > REGION) {
            if (nfar < NODES) far[nfar++] = i, far_g = fminf(far_g, s_n[i].g);
            i = -2;
        }
        if (world && nfar && (i == -1 || (i >= 0 && s_n[i].g > far_g + 600.f))) {
            if (i >= 0) open_push(i);
            u32 b = 0;
            for (u32 k = 1; k < nfar; k++) if (s_n[far[k]].g < s_n[far[b]].g) b = k;
            memcpy(mid, s_n[far[b]].p, sizeof mid);
            const f32 up2[3] = {mid[0], mid[1], mid[2] + 8.f};
            osk_app_teleport(up2, 0.f);
            for (int f = 0, still = 0; f < 4000 && still < 60; f++) F = step(), still = F->static_cells_pending ? 0 : still + 1, osk_thread_sleep_us(200);
            far_g = 1e30f, moves++;
            u32 kept = 0;
            for (u32 k = 0; k < nfar; k++) {
                if (hypotf(s_n[far[k]].p[0] - mid[0], s_n[far[k]].p[1] - mid[1]) <= REGION) open_push(far[k]);
                else far_g = fminf(far_g, s_n[far[k]].g), far[kept++] = far[k];
            }
            nfar = kept;
            continue;
        }
        if (i == -2) continue;
        if (i < 0) break;
        tried++;
        for (int how = 0; how < hows && found < 0; how++)
            for (int d = 0; d < DIRS && found < 0; d++) {
                f32 q[3];
                if (!go(&gs, w, s_n[i].p, (f32)d * (6.2831853f / DIRS), how, q)) continue;
                const s32 k = add(q, goal, i, (u8)how);
                if (k < 0) continue;
                if (s_n[k].g < s_n[best].g) best = (u32)k;
                const f32 dx = q[0] - goal[0], dy = q[1] - goal[1];
                if (dx * dx + dy * dy < 150.f * 150.f && fabsf(q[2] - goal[2]) < 130.f) found = k;
            }
    }
    f32 lo[3] = {1e9f, 1e9f, 1e9f}, hi[3] = {-1e9f, -1e9f, -1e9f};
    for (u32 k = 0; k < s_nn; k++)
        for (int j = 0; j < 3; j++) lo[j] = fminf(lo[j], s_n[k].p[j]), hi[j] = fmaxf(hi[j], s_n[k].p[j]);
    printf("reach: %s: %u places, %u tried from, %.1f s; they span (%.0f %.0f %.0f) to (%.0f %.0f %.0f); nearest to the goal (%.0f %.0f %.0f), %.0f away%s\n",
           found >= 0 ? "REACHED" : "NOT REACHED", s_nn, tried, (double)(osk_time_us() - t0) / 1e6, (double)lo[0], (double)lo[1], (double)lo[2], (double)hi[0], (double)hi[1],
           (double)hi[2], (double)s_n[best].p[0], (double)s_n[best].p[1], (double)s_n[best].p[2], (double)s_n[best].g, s_nn >= NODES ? " (more places than there is room for)" : "");
    if (moves) printf("reach: he was moved along %u times\n", moves);
    way_print(found >= 0 ? found : (s32)best);
    for (int j = 0; found < 0 && j < 4; j++) { /* how far it goes to each side */
        u32 far_k = 0;
        for (u32 k = 1; k < s_nn; k++) if ((j & 1 ? s_n[k].p[j >> 1] - s_n[far_k].p[j >> 1] : s_n[far_k].p[j >> 1] - s_n[k].p[j >> 1]) > 0.f) far_k = k;
        printf("reach: farthest %s: (%.0f %.0f %.0f)\n", j == 0 ? "west" : j == 1 ? "east" : j == 2 ? "south" : "north", (double)s_n[far_k].p[0], (double)s_n[far_k].p[1], (double)s_n[far_k].p[2]);
    }
    for (int h = 0; h < 2; h++) { /* on the line from the start to the goal: all that is solid */
        f32 o[3] = {at[0], at[1], at[2] + (h ? 90.f : 40.f)}, dir[3] = {goal[0] - at[0], goal[1] - at[1], goal[2] - at[2]};
        const f32 l = sqrtf(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
        f32 gone = 0.f;
        for (int j = 0; j < 3; j++) dir[j] /= l > 1.f ? l : 1.f;
        OskRayHit hit;
        for (int n = 0; n < 8 && gone < l && l < 1500.f && osk_collision_raycast(w, o, dir, l - gone, &hit); n++) {
            const OskWorldCell *c = hit.owner == OSK_COL_OWNER_NONE ? NULL : osk_world_cell(hit.owner >> 16);
            const OskCellRef *r = c && (hit.owner & 0xFFFFu) < c->ref_count ? &c->refs[hit.owner & 0xFFFFu] : NULL;
            printf("reach: straight on at height %d: %08x base %08x after %.0f\n", h ? 90 : 40, r ? r->form_id : 0, r ? r->base_form_id : 0, (double)(gone + hit.distance));
            gone += hit.distance + 6.f;
            for (int j = 0; j < 3; j++) o[j] += dir[j] * (hit.distance + 6.f);
        }
    }
    if (found < 0) { /* what stands before the nearest place, and what can be used about there */
        const f32 *p = s_n[best].p;
        for (u32 c = 0; c < nc; c++)
            for (u32 k = 0; k < cells[c]->ref_count; k++) {
                const OskCellRef *r = &cells[c]->refs[k];
                if ((r->flags & (OSK_REFF_DOOR)) && dist(r->pos, p) < 500.f)
                    printf("reach: a door near there: %08x base %08x at (%.0f %.0f %.0f), %s\n", r->form_id, r->base_form_id, (double)r->pos[0], (double)r->pos[1], (double)r->pos[2],
                           qs && osk_quest_door_open(qs, r->form_id) ? "open" : "shut");
            }
        for (int h = 0; h < 2; h++) {
            const f32 o[3] = {p[0], p[1], p[2] + (h ? 90.f : 25.f)};
            f32 dir[3] = {goal[0] - p[0], goal[1] - p[1], 0.f};
            const f32 l = sqrtf(dir[0] * dir[0] + dir[1] * dir[1]);
            dir[0] /= l > 1.f ? l : 1.f, dir[1] /= l > 1.f ? l : 1.f;
            OskRayHit hit;
            if (!osk_collision_raycast(w, o, dir, 400.f, &hit)) { printf("reach: nothing before it at height %d\n", h ? 90 : 25); continue; }
            const OskWorldCell *c = hit.owner == OSK_COL_OWNER_NONE ? NULL : osk_world_cell(hit.owner >> 16);
            const OskCellRef *r = c && (hit.owner & 0xFFFFu) < c->ref_count ? &c->refs[hit.owner & 0xFFFFu] : NULL;
            printf("reach: before it at height %d: %08x base %08x, %.0f away, normal %.2f %.2f %.2f\n", h ? 90 : 25, r ? r->form_id : 0, r ? r->base_form_id : 0, (double)hit.distance,
                   (double)hit.normal[0], (double)hit.normal[1], (double)hit.normal[2]);
        }
    }
    fflush(stdout);
    return found >= 0 ? 0 : 1;
}
