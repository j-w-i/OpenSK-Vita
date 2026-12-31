#include "app/host/holes.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app/host/occ_oracle.h"
#include "core/profile.h"
#include "platform/thread.h"
#include "world/world.h"

#define W 240
#define H 136
#define YAWS 6
#define PITCHES 3
#define POSES (YAWS * PITCHES)
#define NEARER 1.04f /* a surface this much nearer was not there */
#define LEAST 2.f    /* thousandths of the picture */

static const f32 k_pitch[PITCHES] = {-0.45f, 0.15f, 0.8f};
static f32 s_seen[POSES][W * H];

/* What the first look drew. A banner that swung or a person who moved on between the looks was drawn both times. */
#define DRAWN 6000
#define MOVED 160.f
#define FELL 40.f /* a cup or a ham that settled; no two walls of a kind stand so near */
typedef struct { OskGpuMesh mesh; u16 submesh; f32 at[3]; } Drawn;
static Drawn s_drawn[POSES][DRAWN];
static u32 s_ndrawn[POSES];

static void keep_drawn(int pose, const OskDrawList *l) {
    u32 n = 0;
    for (u32 i = 0; i < l->count && n < DRAWN; i++) {
        const OskDrawItem *d = &l->items[i];
        if (d->world) s_drawn[pose][n++] = (Drawn){d->mesh, d->submesh, {d->world[3], d->world[7], d->world[11]}};
    }
    s_ndrawn[pose] = n;
}

static int was_drawn(int pose, const OskDrawItem *d) {
    for (u32 i = 0; i < s_ndrawn[pose]; i++) {
        const Drawn *o = &s_drawn[pose][i];
        if (o->mesh == d->mesh && o->submesh == d->submesh && fabsf(o->at[0] - d->world[3]) + fabsf(o->at[1] - d->world[7]) + fabsf(o->at[2] - d->world[11]) < (d->bones ? MOVED : FELL)) return 1;
    }
    return 0;
}

/* OSK_HOLES_BY=1 rooms, 2 what stands in front, 4 the walled cities' table: which of them hides it (default all) */
static void hide(int on) {
    const char *e = getenv("OSK_HOLES_BY");
    const int by = e ? atoi(e) : 7;
    if (by & 1) osk_world_set_portal_culling(on);
    if (by & 2) osk_world_set_occlusion(on), osk_world_set_occ_neon(on);
    if (by & 4) osk_world_set_pvs(on);
}

static const OskAppFrame *look(const OskAppFrame *(*step)(void), const f32 eye[3], int pose) {
    osk_app_set_camera(eye, (f32)(pose % YAWS) * (6.2831853f / YAWS), k_pitch[pose / YAWS]);
    step();
    const OskAppFrame *F = step(); /* what is hidden behind what is worked out a frame behind */
    for (int k = 0; k < 200 && osk_world_stats()->refs_pending; k++) { /* still being read, or fading in */
        osk_thread_sleep_us(500);
        F = step();
    }
    return F;
}

/* The things that the first look lacks, the largest first. */
static u32 compare(const char *cell, const f32 eye[3], int pose, const OskAppFrame *F, const f32 *z, const u32 *item) {
    struct { const f32 *world; const OskDrawItem *d; u32 n; } hit[64];
    u32 hits = 0, bare = 0, found = 0;
    for (u32 i = 0; i < W * H; i++) {
        bare += z[i] <= 0.f;
        if (z[i] <= s_seen[pose][i] * NEARER || item[i] >= F->draws.count) continue;
        const f32 *w = F->draws.items[item[i]].world;
        if (!w) continue;
        u32 k = 0;
        while (k < hits && hit[k].world != w) k++;
        if (k == hits) {
            if (hits == 64) continue;
            hit[hits].world = w, hit[hits].d = &F->draws.items[item[i]], hit[hits++].n = 0;
        }
        hit[k].n++;
    }
    const f32 yaw = (f32)(pose % YAWS) * (360.f / YAWS), pitch = k_pitch[pose / YAWS] * 57.29578f;
    for (u32 k = 0; k < hits; k++) {
        const f32 share = (f32)hit[k].n * 1000.f / (W * H);
        if (share < LEAST || was_drawn(pose, hit[k].d)) continue;
        found++;
        printf("HOLE %s %.0f %.0f %.0f %.0f %.0f %.1f %.1f %.1f %.1f\n", cell, (double)eye[0], (double)eye[1], (double)eye[2], (double)yaw, (double)pitch, (double)share,
               (double)hit[k].world[3], (double)hit[k].world[7], (double)hit[k].world[11]);
    }
    if ((f32)bare * 1000.f / (W * H) >= LEAST && F->interior)
        printf("VOID %s %.0f %.0f %.0f %.0f %.0f %.1f\n", cell, (double)eye[0], (double)eye[1], (double)eye[2], (double)yaw, (double)pitch, (double)bare * 1000.0 / (W * H));
    return found;
}

int holes_run(const char *file, const OskAppFrame *(*step)(void)) {
    FILE *f = fopen(file, "r");
    if (!f) return 2;
    char row[300], cell[80] = "";
    u32 found = 0, eyes = 0;
    int there = 0, fresh = 0;
    while (fgets(row, sizeof row, f)) {
        u32 world, form;
        f32 p[3];
        if (sscanf(row, "P %x %x %f %f %f %79s", &world, &form, &p[0], &p[1], &p[2], cell) == 6) {
            there = osk_app_travel(world, form, p, 0.f) == OSK_OK;
            const OskAppFrame *F = step();
            for (int k = 0; there && k < 9000 && (k < 30 || F->transition != OSK_APP_TRANSITION_NONE); k++) {
                if (F->transition != OSK_APP_TRANSITION_NONE) osk_thread_sleep_us(500);
                F = step();
            }
            fresh = 1;
            printf("PLACE %s %s\n", cell, there ? "ok" : "not there");
        } else if (there && sscanf(row, "S %f %f %f", &p[0], &p[1], &p[2]) == 3) {
            const f32 *z;
            const u32 *item;
            eyes++;
            for (int k = 0; fresh && k < POSES; k++) look(step, p, k); /* everything read and faded in */
            for (int k = 0; fresh && k < 40; k++) step();
            fresh = 0;
            for (int k = 0; k < POSES; k++) {
                const OskAppFrame *F = look(step, p, k);
                occ_depth_frame(&F->draws, &F->view, W, H, &z, &item);
                memcpy(s_seen[k], z, sizeof s_seen[k]);
                keep_drawn(k, &F->draws);
            }
            hide(0);
            for (int k = 0; k < POSES; k++) {
                const OskAppFrame *F = look(step, p, k);
                occ_depth_frame(&F->draws, &F->view, W, H, &z, &item);
                found += compare(cell, p, k, F, z, item);
            }
            hide(1);
            fflush(stdout);
        }
    }
    fclose(f);
    printf("holes: %u eyes, %u things hidden in plain view\n", eyes, found);
    return found != 0;
}
