/* osk-sim's soak: saves and loads at random moments of a long run (OSK_BOT plays meanwhile), compares the state before and
 * after chunk by chunk and what the running game shows of it, and logs what may fill up or grow. See soak.h. */
#include "app/host/soak.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef __APPLE__
#include <malloc/malloc.h>
#endif

#include "actor/actor.h"
#include "asset/resource.h"
#include "combat/combat.h"
#include "core/mem.h"
#include "inventory/inventory.h"
#include "platform/platform.h"
#include "quest/quest.h"
#include "save/save.h"
#include "script/script_vm.h"

#define LIVE_MAX 128
typedef struct Live { /* what the game shows, not what it saves */
    f32 pos[3], hour, av[3];
    u32 interior, location, weather, day, nactors, quests;
    OskActorState a[LIVE_MAX];
    f32 health[LIVE_MAX]; /* < 0: no combatant */
} Live;

static struct {
    int on;
    SoakHost host;
    char dir[400];
    f32 every, health;
    u32 burst, rng;
    double clock, next_save, next_health;
    u32 saves, loads, failed, differ;
    u32 frames, slow, us_max;
    u64 us_sum;
    u32 biggest;
    size_t heap0, heap_max;
    Live was, now;
} K;

static f32 rnd(void) {
    K.rng = K.rng * 1664525u + 1013904223u;
    return (f32)(K.rng >> 8) / 16777216.f;
}
static size_t heap_used(void) {
#ifdef __APPLE__
    malloc_statistics_t s;
    malloc_zone_statistics(NULL, &s);
    return s.size_in_use;
#else
    return osk_mem_total_used();
#endif
}

void soak_init(const SoakHost *host) {
    const char *e = getenv("OSK_SOAK");
    if (!e || !*e) return;
    K.on = 1;
    K.host = *host;
    K.every = 90.f, K.health = 60.f, K.rng = 1;
    char buf[600];
    snprintf(buf, sizeof buf, "%s", e);
    int first = 1;
    for (char *t = strtok(buf, " "); t; t = strtok(NULL, " "), first = 0) {
        if (first) snprintf(K.dir, sizeof K.dir, "%s", t);
        else if (!strncmp(t, "every=", 6)) K.every = (f32)atof(t + 6);
        else if (!strncmp(t, "health=", 7)) K.health = (f32)atof(t + 7);
        else if (!strncmp(t, "burst=", 6)) K.burst = (u32)atoi(t + 6);
        else if (!strncmp(t, "seed=", 5)) K.rng = (u32)atoi(t + 5) * 7919u + 1u;
    }
    osk_savefs_mkdir(K.dir);
    K.next_save = K.every * (0.5f + rnd());
    printf("soak: into %s, a load about every %.0f s\n", K.dir, (double)K.every);
}

static void health_line(void) {
    const size_t h = heap_used();
    if (!K.heap0) K.heap0 = h;
    if (h > K.heap_max) K.heap_max = h;
    printf("soak: health t=%.0f heap %.1f MB (%+.1f)", K.clock, h / 1048576.0, ((double)h - (double)K.heap0) / 1048576.0);
    for (int t = 0; t < OSK_MEM_COUNT; t++)
        if (osk_mem_used((OskMemTag)t)) printf(" %s %.1f", osk_mem_tag_name((OskMemTag)t), osk_mem_used((OskMemTag)t) / 1048576.0);
    OskQuestSys *qs = osk_quest_app_sys();
    if (qs) {
        OskScriptStats s;
        OskQuestStats q;
        osk_script_stats(osk_quest_app_vm(), &s);
        osk_quest_sys_stats(qs, &q);
        printf(" | scripts: instances %u strings %u arrays %u heap %.2f (most %.2f) + fixed %.2f of %.1f MB, classes %u, threads %u (most %u), "
               "events lost %u, errors %u, gc %u | refs %u values %u quests running %u", s.instances, s.strings_live, s.arrays_live,
               s.heap_used / 1048576.0, s.heap_peak / 1048576.0, s.fixed_bytes / 1048576.0, s.mem_total / 1048576.0,
               s.classes_loaded, s.stacks_live, s.stacks_peak, (unsigned)s.events_dropped, s.errors, s.gc_runs, q.refs_used,
               q.values_used, q.quests_running);
    }
    const OskResStats *r = osk_res_stats();
    OskWitemsStats w;
    osk_witems_stats(&w);
    printf(" | slots %u meta %.1f MB failed %u no GPU memory %u | taken %u dropped %u containers %u | actors %u | frame avg %.2f ms max %.1f, "
           "over 33 ms %u | save %u KB\n", r->slots_used, r->meta_heap_used / 1048576.0, r->failures, r->gpu_alloc_failures, w.taken,
           w.dropped, w.containers_stored, osk_actors_stats()->active, K.frames ? (double)K.us_sum / K.frames / 1000.0 : 0.0,
           K.us_max / 1000.0, K.slow, K.biggest >> 10);
    K.frames = K.slow = K.us_max = 0, K.us_sum = 0;
}

static void live_take(Live *l, const OskAppFrame *F) {
    memset(l, 0, sizeof *l);
    memcpy(l->pos, F->player_pos, sizeof l->pos);
    l->interior = F->interior, l->location = F->location_form, l->hour = F->hour, l->day = F->day, l->weather = F->weather_form_id;
    memcpy(l->av, osk_app_combat_info()->av, sizeof l->av);
    l->nactors = osk_actors_list(l->a, LIVE_MAX);
    for (u32 i = 0; i < l->nactors; i++) {
        const OskCombatant *c = osk_combatant_get(l->a[i].ref_id);
        l->health[i] = c ? c->av.cur[0] : -1.f;
    }
    if (osk_quest_app_sys()) {
        OskQuestStats q;
        osk_quest_sys_stats(osk_quest_app_sys(), &q);
        l->quests = q.quests_running;
    }
}
static u32 live_compare(const Live *a, const Live *b) {
    u32 bad = 0, gone = 0, came = 0;
    const f32 d = sqrtf((a->pos[0] - b->pos[0]) * (a->pos[0] - b->pos[0]) + (a->pos[1] - b->pos[1]) * (a->pos[1] - b->pos[1]));
    if (a->interior != b->interior || a->location != b->location || d > 200.f || fabsf(a->pos[2] - b->pos[2]) > 200.f)
        bad++, printf("soak: DIFF player %08x %.0f %.0f %.0f -> %08x %.0f %.0f %.0f\n", a->location, (double)a->pos[0], (double)a->pos[1],
                      (double)a->pos[2], b->location, (double)b->pos[0], (double)b->pos[1], (double)b->pos[2]);
    if (a->day != b->day || fabsf(a->hour - b->hour) > 0.1f) bad++, printf("soak: DIFF time %u %.2f -> %u %.2f\n", a->day, (double)a->hour, b->day, (double)b->hour);
    if (a->weather != b->weather) bad++, printf("soak: DIFF weather %08x -> %08x\n", a->weather, b->weather);
    for (int k = 0; k < 3; k++)
        if (fabsf(a->av[k] - b->av[k]) > 5.f) bad++, printf("soak: DIFF player value %d: %.1f -> %.1f\n", k, (double)a->av[k], (double)b->av[k]);
    if (a->quests != b->quests) bad++, printf("soak: DIFF quests running %u -> %u\n", a->quests, b->quests);
    for (u32 i = 0; i < a->nactors; i++) {
        const OskActorState *x = &a->a[i], *y = NULL;
        u32 k = 0;
        for (; k < b->nactors && !y; k++) if (b->a[k].ref_id == x->ref_id) y = &b->a[k];
        const f32 far = sqrtf((x->pos[0] - a->pos[0]) * (x->pos[0] - a->pos[0]) + (x->pos[1] - a->pos[1]) * (x->pos[1] - a->pos[1]));
        if (!y) {
            if (far < 2500.f) gone++, bad++, printf("soak: DIFF actor %08x (npc %08x, dead %d) %.0f away is gone\n", x->ref_id, x->npc_id, x->dead, (double)far);
            continue;
        }
        k--;
        const f32 m = sqrtf((x->pos[0] - y->pos[0]) * (x->pos[0] - y->pos[0]) + (x->pos[1] - y->pos[1]) * (x->pos[1] - y->pos[1]));
        if (x->dead != y->dead) bad++, printf("soak: DIFF actor %08x dead %d -> %d\n", x->ref_id, x->dead, y->dead);
        if (m > 300.f || fabsf(x->pos[2] - y->pos[2]) > 200.f) bad++, printf("soak: DIFF actor %08x (dead %d) is %.0f away from where it was, z %.0f -> %.0f\n", x->ref_id, x->dead, (double)m, (double)x->pos[2], (double)y->pos[2]);
        if (a->health[i] >= 0.f && b->health[k] >= 0.f && fabsf(a->health[i] - b->health[k]) > 5.f) bad++, printf("soak: DIFF actor %08x health %.0f -> %.0f\n", x->ref_id, (double)a->health[i], (double)b->health[k]);
    }
    for (u32 i = 0; i < b->nactors; i++) {
        u32 k = 0;
        while (k < a->nactors && a->a[k].ref_id != b->a[i].ref_id) k++;
        const f32 dx = b->a[i].pos[0] - b->pos[0], dy = b->a[i].pos[1] - b->pos[1];
        if (k == a->nactors && dx * dx + dy * dy < 2500.f * 2500.f) came++, bad++, printf("soak: DIFF actor %08x (npc %08x, dead %d) was not there before\n", b->a[i].ref_id, b->a[i].npc_id, b->a[i].dead);
    }
    if (gone | came) printf("soak: %u actors gone, %u new, of %u\n", gone, came, a->nactors);
    return bad;
}

/* Every chunk of the file against the game serialised again once it runs on: what a load drops or changes shows here.
 * Things that move on by themselves (time, the player's place, scripts) differ a little; sizes should not. */
static void chunks_compare(const u8 *a, u32 an, const u8 *b, u32 bn) {
    OskSaveImage ia, ib;
    if (osk_save_parse(a, an, &ia) != OSK_OK || osk_save_parse(b, bn, &ib) != OSK_OK) { printf("soak: DIFF a save does not parse\n"); return; }
    for (int side = 0; side < 2; side++) {
        const OskSaveImage *x = side ? &ib : &ia, *y = side ? &ia : &ib;
        u32 off = (u32)sizeof(OskSaveHeader);
        for (u32 i = 0; i < x->hdr->chunk_count; i++) {
            OskSaveChunk c;
            memcpy(&c, x->base + off, sizeof c);
            const u8 *p = x->base + off + sizeof c, *q;
            off += (u32)sizeof c + ((c.size + OSK_SAVE_ALIGN - 1u) & ~(OSK_SAVE_ALIGN - 1u));
            u32 n = 0, k = 0;
            q = (const u8 *)osk_save_find(y, c.fourcc, &n, NULL);
            if (side) { if (!q) printf("soak: chunk %.4s only after the load (%u bytes)\n", (const char *)&c.fourcc, c.size); continue; }
            if (!q) { printf("soak: chunk %.4s (%u bytes) is not there after the load\n", (const char *)&c.fourcc, c.size); continue; }
            while (k < n && k < c.size && p[k] == q[k]) k++;
            u32 bytes = 0;
            for (u32 j = k; j < n && j < c.size; j++) bytes += p[j] != q[j];
            if (k < n || k < c.size) printf("soak: chunk %.4s %u -> %u bytes, first other byte %u, %u bytes other\n", (const char *)&c.fourcc, c.size, n, k, bytes);
        }
    }
}

static void save_and_load(const OskAppFrame *F) {
    static u8 *keep;
    static u32 keep_cap;
    char path[500];
    u8 *img = NULL;
    snprintf(path, sizeof path, "%s/autosave%u.oss", K.dir, K.saves % 3u + 1u);
    live_take(&K.was, F);
    const u32 trans = F->transition;
    const u32 n = K.host.save(&img);
    K.saves++;
    if (n > K.biggest) K.biggest = n;
    if (!n || osk_save_write_file(path, img, n) != OSK_OK) { K.failed++; printf("soak: SAVE FAILED at t=%.0f\n", K.clock); return; }
    if (n > keep_cap) {
        free(keep);
        keep = (u8 *)malloc(keep_cap = n + n / 2);
    }
    if (!keep) { keep_cap = 0; return; }
    memcpy(keep, img, n);
    const u32 times = K.burst && K.loads % 10u == 9u ? K.burst : 1u;
    for (u32 i = 0; i < times; i++) {
        if (K.host.load(path)) { K.failed++; printf("soak: LOAD FAILED at t=%.0f (%s)\n", K.clock, path); return; }
        if (times > 1) printf("soak: load %u of %u in a row, heap %.2f MB\n", i + 1, times, heap_used() / 1048576.0);
    }
    K.loads++;
    const OskInput in = {0};
    F = osk_app_frame(&in, 1.f / 30.f);
    /* everybody has to be read in again first: wait for those who were about, 3 s at most */
    u32 wait = 0, missing = 1;
    for (; missing && wait < 90u; wait++) {
        live_take(&K.now, F);
        missing = 0;
        for (u32 i = 0; i < K.was.nactors; i++) {
            u32 k = 0;
            while (k < K.now.nactors && K.now.a[k].ref_id != K.was.a[i].ref_id) k++;
            const f32 dx = K.was.a[i].pos[0] - K.was.pos[0], dy = K.was.a[i].pos[1] - K.was.pos[1];
            missing += k == K.now.nactors && dx * dx + dy * dy < 2500.f * 2500.f;
        }
        if (missing) F = osk_app_frame(&in, 1.f / 30.f);
    }
    if (wait > 1u) printf("soak: after %u frames %u of %u still missing\n", wait, missing, K.was.nactors);
    live_take(&K.now, F);
    printf("soak: load %u at t=%.0f, %u bytes, transition %u, %u actors\n", K.loads, K.clock, n, trans, K.was.nactors);
    if (!trans && live_compare(&K.was, &K.now)) K.differ++;
    const u32 m = K.host.save(&img);
    if (m) chunks_compare(keep, n, img, m);
}

void soak_frame(const OskAppFrame *F, f32 dt, u32 frame_us) {
    if (!K.on || !F) return;
    K.clock += dt;
    K.frames++, K.us_sum += frame_us, K.slow += frame_us > 33333u;
    if (frame_us > K.us_max) K.us_max = frame_us;
    if (K.clock >= K.next_health) K.next_health = K.clock + K.health, health_line();
    if (K.every > 0.f && K.clock >= K.next_save) {
        K.next_save = K.clock + K.every * (0.5f + rnd());
        save_and_load(F);
    }
}

void soak_report(void) {
    if (!K.on) return;
    health_line();
    printf("soak: %.0f s played, %u saves, %u loads, %u failed, %u with a difference, largest save %u KB, heap at most %.1f MB\n", K.clock,
           K.saves, K.loads, K.failed, K.differ, K.biggest >> 10, K.heap_max / 1048576.0);
}
