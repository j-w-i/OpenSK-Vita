/* osk-sim on gxmcheck: see gxc_sim.h and README.md. */
#include "gxc_sim.h"

#include "gfx/vita/gfx_internal.h"
#include "gxc_internal.h"

#include "app/fx_art.h"
#include "app/quality_gfx.h"
#include "asset/pak.h"
#include "core/log.h"
#include "hud/hud.h"
#include "ui/ui_swf.h"
#include "platform/thread.h"
#include "world/world.h"
#include "world/world_sunmap.h"

#include <math.h>
#include <signal.h>
#include <osk/hud.h>
#include <osk/pak.h>
#include <stdlib.h>
#include <unistd.h>

static const OskAppFrame *s_f;
static u32 s_frame;
static int s_on, s_log, s_every;
static volatile sig_atomic_t s_stop; /* SIGTERM: scripts/mq_chapters.py ends its runs with it */
static int s_hud_img[4];

static int env_int(const char *name, int def) {
    const char *e = getenv(name);
    return e && *e ? atoi(e) : def;
}

static void log_line(const char *msg) {
    const char *err = strstr(msg, "ERROR: ");
    if (err) gxc_note_renderer_error(err + 7);
    else if (s_log) printf("%s", msg);
}

/* the handle of the mesh the draw's vertices lie in */
static OskGpuMesh handle_of(const GxcAlloc *a) {
    for (u32 i = 0; a && i < g_gfx_mesh_tab.cap; i++) {
        const GfxMeshObj *m = &g_gfx_mesh_tab.obj[i];
        if (m->mem.ptr == a->ptr) return (u32)(g_gfx_mesh_tab.gen[i] & 0xFFFu) << 20 | (i + 1u);
    }
    return 0;
}

static void place(char *out, size_t cap) {
    if (!s_f) {
        snprintf(out, cap, "start");
        return;
    }
    const f32 *p = s_f->player_pos;
    int n = snprintf(out, cap, "frame %u, %s %08x, player at %.0f %.0f %.0f", (unsigned)s_frame, s_f->interior ? "cell" : "world",
                     (unsigned)s_f->location_form, (double)p[0], (double)p[1], (double)p[2]);
    const OskGpuMesh h = handle_of(gxc_draw.mesh);
    for (u32 pass = 0; h && pass < 2; pass++) {
        const OskDrawItem *it = pass ? s_f->draws.shadow_casters : s_f->draws.items;
        const u32 count = pass ? s_f->draws.shadow_caster_count : s_f->draws.count;
        for (u32 i = 0; i < count; i++) {
            if (it[i].mesh != h || !it[i].world || n < 0 || (size_t)n >= cap) continue;
            snprintf(out + n, cap - (size_t)n, ", drawn at %.0f %.0f %.0f", (double)it[i].world[3], (double)it[i].world[7], (double)it[i].world[11]);
            return;
        }
    }
}

/* The payload's header is found again in the paks: key, pak and the name if the pak has names. */
static void mesh_name(const void *payload, u32 size, char *out, size_t cap) {
    u8 want[112], have[112];
    memcpy(want, payload, sizeof want);
    for (u32 p = 0;; p++) {
        OskPak *pk = osk_pak_mounted(p);
        if (!pk) return;
        const OskPakEntry *e = osk_pak_entries(pk);
        for (u32 i = 0; i < osk_pak_entry_count(pk); i++) {
            if (e[i].type != OSK_ASSET_MESH || e[i].size != size || osk_pak_read_sync(pk, &e[i], 0, have, sizeof have) != (s64)sizeof have ||
                memcmp(have, want, sizeof have))
                continue;
            const char *path = osk_pak_path(pk), *slash = strrchr(path, '/');
            char name[128] = "";
            FILE *f = e[i].name_offset != 0xFFFFFFFFu ? fopen(path, "rb") : NULL;
            OskPakHeader h;
            if (f && fread(&h, sizeof h, 1, f) == 1 && h.names_offset && fseeko(f, (off_t)(h.names_offset + e[i].name_offset), SEEK_SET) == 0) {
                const size_t n = fread(name, 1, sizeof name - 1u, f);
                name[n] = 0;
            }
            if (f) fclose(f);
            snprintf(out, cap, "mesh %016llx %s%s(%s)", (unsigned long long)e[i].key, name, name[0] ? " " : "", slash ? slash + 1 : path);
            return;
        }
    }
}

int gxs_init(OskAppConfig *cfg, const OskQuality *Q) {
    s_on = env_int("OSK_GXMCHECK", 1);
    if (!s_on) return 0;
    s_log = env_int("OSK_GXMCHECK_LOG", 0);
    s_every = env_int("OSK_GXMCHECK_SCREENS", 900);
    const GxcOptions opt = {.gpu_lag = env_int("OSK_GXMCHECK_LAG", -1), .quiet = env_int("OSK_GXMCHECK_QUIET", 0),
                            .files = getenv("OSK_GXMCHECK_FILES"), .place = place, .mesh_name = mesh_name};
    gxc_reset(&opt);
    /* as main_vita.c */
    OskGfxConfig gc = {0};
    osk_quality_gfx(Q, &gc);
    gc.main_gpu_bytes = 96u << 20;
    gc.clear_rgba = 0xFFCCB39Eu;
    gc.log_fn = log_line;
    if (osk_gfx_init(&gc) != OSK_OK) {
        fprintf(stderr, "gxmcheck: osk_gfx_init failed\n");
        return -1;
    }
    if (env_int("OSK_GXMCHECK_THREAD", 0)) printf("gxmcheck: render thread %s\n", osk_gfx_rt_start(OSK_CORE_1, 0) ? "on" : "failed");
    cfg->gpu = osk_gfx_gpu_api();
    if (!getenv("OSK_BUDGETS")) osk_gfx_suggest_budgets(&cfg->budget_mesh_mb, &cfg->budget_texture_mb, &cfg->budget_terrain_mb);
    cfg->budget_spare_mb = osk_gfx_spare_mb();
    printf("gxmcheck: %u programs, budgets mesh %u texture %u terrain %u MB\n", gxc_program_count(), cfg->budget_mesh_mb, cfg->budget_texture_mb,
           cfg->budget_terrain_mb);
    return 0;
}

static void hud_art(const char *data) {
    char path[512];
    snprintf(path, sizeof path, "%shud.osk", data);
    FILE *f = fopen(path, "rb");
    if (!f) return;
    fseek(f, 0, SEEK_END);
    const long n = ftell(f);
    rewind(f);
    u8 *buf = n > 0 ? (u8 *)malloc((size_t)n) : NULL; /* the HUD keeps it */
    const int read = buf && fread(buf, 1, (size_t)n, f) == (size_t)n;
    if (read) osk_hud_mend_art(buf, (u32)n);
    if (!read || osk_hud_set_art(buf, (u32)n)) {
        free(buf);
        fclose(f);
        return;
    }
    fclose(f);
    const OskHudFile *h = (const OskHudFile *)(const void *)buf;
    const OskHudImage *im = (const OskHudImage *)(const void *)(buf + h->images_off);
    for (u32 i = 0; i < h->image_count && i < 4; i++)
        s_hud_img[i] = osk_gfx_ui_image(buf + im[i].data_off, im[i].width, im[i].height, im[i].format == OSK_HUD_IMG_A8,
                                        im[i].filter || im[i].format == OSK_HUD_IMG_A8);
}

static int letters_up(const SwfImage *im) { return osk_gfx_ui_image_bc4(im->px, im->w, im->h); }

void gxs_start(const char *data) {
    if (!s_on) return;
    u32 n = 0;
    osk_gfx_set_actor_lod(osk_app_actor_lod_px());
    const f32(*ramps)[4] = osk_world_snow_ramps(&n);
    osk_gfx_set_snow(ramps, n);
    const struct OskEffPal *fits = osk_app_effect_palettes(&n);
    osk_gfx_set_effect_palettes(fits, n);
    const void *sky = osk_app_sky_cloud_mesh(&n);
    if (sky) osk_gfx_set_sky_cloud_mesh(sky, n);
    sky = osk_app_sky_star_mesh(&n);
    if (sky) osk_gfx_set_sky_star_mesh(sky, n);
    osk_ui_letters_load(data, letters_up);
    hud_art(data);
}

/* World matrices and view as the game hands them over. */
static void check_list(const OskFrameView *v, const OskDrawItem *it, u32 count) {
    gxc_draw_none();
    for (u32 i = 0; i < 16; i++)
        if (!isfinite(v->view_proj[i])) {
            GXC_FAULT(BAD_UNIFORM, 1000, "the frame's view_proj[%u] is %g", i, (double)v->view_proj[i]);
            break;
        }
    for (u32 i = 0; i < count; i++) {
        const f32 *w = it[i].world;
        if (!w) continue;
        f32 sum = 0.f, most = 0.f;
        for (u32 k = 0; k < 12; k++) sum += w[k] - w[k]; /* NaN if any is NaN or infinite */
        for (u32 k = 0; k < 3; k++) {
            const f32 l = w[k] * w[k] + w[k + 4] * w[k + 4] + w[k + 8] * w[k + 8];
            most = l > most ? l : most;
        }
        if (sum == 0.f && most > 1e-10f && most < 1e8f) continue;
        const GfxMeshObj *m = gfx_mesh_get(it[i].mesh);
        gxc_draw.mesh = m ? gxc_find_alloc(m->mem.ptr) : NULL;
        if (gxc_draw.mesh) gxc_payload_parse((GxcAlloc *)(uintptr_t)gxc_draw.mesh);
        gxc_draw.mesh_id = gxc_draw.mesh ? gxc_draw.mesh->id : 0;
        gxc_draw.submesh = it[i].submesh;
        if (sum != 0.f) GXC_FAULT(BAD_UNIFORM, 1001, "a world matrix in the draw list holds NaN or an infinite value");
        else GXC_FAULT(MATRIX_SCALE, 10u + (most > 1.f), "a world matrix in the draw list has scale %g", (double)sqrtf(most));
    }
}

static void hud_draw(void) {
    const OskHudList *h = osk_app_hud();
    if (!h) return;
    for (u32 i = 0; i < h->quad_count; i++) {
        const OskHudQuad *q = &h->quads[i];
        const int id = q->image & OSK_HUD_LETTERS ? (int)(q->image & ~OSK_HUD_LETTERS) : q->image < 4 ? s_hud_img[q->image] : 0;
        if (id > 0) osk_gfx_ui_quad(id, q->x, q->y, q->w, q->h, q->u0, q->v0, q->u1, q->v1, q->rgba);
    }
    for (u32 i = 0; i < h->rect_count; i++) osk_gfx_rect(h->rects[i].x, h->rects[i].y, h->rects[i].w, h->rects[i].h, h->rects[i].rgba);
    for (u32 i = 0; i < h->text_count; i++) osk_gfx_debug_text(h->texts[i].x, h->texts[i].y, h->texts[i].rgba, "%s", h->texts[i].text);
}

/* The next frame ends the run with its report. A second one, for a run that is stuck, ends it at once. */
static void on_term(int sig) {
    s_stop = 1;
    signal(sig, SIG_DFL);
}

/* One frame, in the order of main_vita.c. */
void gxs_frame(const OskAppFrame *F, u32 frame) {
    if (!s_on || !F) return;
    if (!s_f) signal(SIGTERM, on_term); /* not before the first frame: a run that is still loading ends as ever */
    if (s_stop) {
        gxs_finish();
        fflush(NULL);
        _Exit(0);
    }
    s_f = F;
    s_frame = frame;
    static u32 hidden;
    if (F->hidden != hidden) {
        hidden = F->hidden;
        osk_gfx_set_debug((hidden & OSK_APP_HIDE_WATER ? OSK_GFX_DBG_SKIP_WATER : 0u) | (hidden & OSK_APP_HIDE_LOD ? OSK_GFX_DBG_SKIP_LOD : 0u) |
                          (hidden & OSK_APP_HIDE_TREE_LOD ? OSK_GFX_DBG_SKIP_TREELOD : 0u) | (hidden & OSK_APP_HIDE_SKY ? OSK_GFX_DBG_SKIP_SKY : 0u));
    }
    osk_gfx_set_snow_noise(osk_app_snow_noise());
    osk_gfx_set_snow_glow(osk_app_snow_glow());
    check_list(&F->view, F->draws.items, F->draws.count);
    if (F->draws.shadow_casters) check_list(&F->view, F->draws.shadow_casters, F->draws.shadow_caster_count);
    /* now and then the renderer's other ways: the local map's picture, a menu's blurred backdrop, a menu's item over the running game */
    const u32 turn = s_every > 0 ? frame % (u32)s_every : 0;
    static u8 fog[OSK_LOCAL_MAP_FOG_W * OSK_LOCAL_MAP_FOG_H];
    int local = 0, backdrop = 0, over = 0;
    if (s_every > 0 && F->transition == OSK_APP_TRANSITION_NONE) {
        if (turn >= (u32)s_every - 4u) local = osk_gfx_local_map(&F->view, (OskDrawList *)(uintptr_t)&F->draws, fog);
        backdrop = turn == (u32)s_every / 2u && osk_gfx_backdrop_grab(10.f, 131072.f) == 0;
        over = turn >= (u32)s_every / 4u && turn < (u32)s_every / 4u + 4u;
    }
    osk_gfx_set_gamma(s_every > 0 && turn + 8u >= (u32)s_every / 2u ? 0.8f : 1.f); /* the settings' brightness, before the backdrop and after */
    if (!local) osk_gfx_local_map_close();
    OskSunMapView sm;
    osk_sunmap_get_view(&sm);
    const int rt = osk_gfx_rt_on() && !local && !backdrop && osk_gfx_rt_record();
    if (!rt) osk_gfx_rt_sync();
    osk_gfx_set_sunmap(sm.pixels, sm.width, sm.height, sm.origin_x, sm.origin_y, sm.world_span, sm.strength, sm.generation);
    if (!rt) {
        osk_gfx_shadow_prepare(&F->view, &F->draws);
        osk_gfx_begin_frame();
    }
    osk_gfx_set_sky_textures(F->sky_tex[0], F->sky_tex[1]);
    osk_gfx_set_sky_clouds(F->sky_clouds, F->sky_cloud_count);
    osk_gfx_set_sky_night(&F->sky_night);
    osk_gfx_set_sky_statics(F->sky_statics, F->sky_static_count);
    osk_gfx_set_water_types(osk_world_water_table());
    const OskGfxWeather gw = {{F->weather_wind_dir[0], F->weather_wind_dir[1]}, F->weather_wind_speed,
                              F->weather_cover, F->weather_precip, F->weather_spgd_type, F->weather_spgd[0], {F->weather_spgd[1], F->weather_spgd[2]},
                              F->weather_spgd[3], F->weather_spgd[4], F->weather_spgd_tex, {F->weather_spgd[5], F->weather_spgd[6]},
                              {F->weather_spgd[7], F->weather_spgd[8]}, F->weather_spgd[9], F->weather_roof};
    osk_gfx_set_weather(&gw);
    if (F->decal_clear) osk_gfx_decal_clear();
    for (u32 i = 0; i < F->decal_add_count; i++) osk_gfx_decal_add(&F->decal_adds[i]);
    osk_gfx_set_first_person(&F->draws, F->fp_first, F->fp_count);
    osk_art_flush_anim_times();
    if (backdrop) osk_gfx_backdrop_draw(1);
    else if (!rt) osk_gfx_submit(&F->view, (OskDrawList *)(uintptr_t)&F->draws);
    static OskDrawList few;
    few = F->draws;
    few.count = few.count < 6u ? few.count : 6u;
    few.shadow_caster_count = 0;
    if (over && rt) osk_gfx_rt_over(&F->view, &few);
    else if (over && !backdrop) osk_gfx_submit_over(&F->view, &few);
    osk_gfx_fade(F->fade);
    osk_gfx_overlay(F->overlay);
    osk_gfx_post(&F->post);
    osk_gfx_blood(&F->blood);
    if (local) osk_gfx_ui_quad(local, 100.f, 100.f, 640.f, 368.f, 0.f, 0.f, 1.f, 1.f, 0xffffffffu);
    hud_draw();
    if (rt) osk_gfx_rt_kick(&F->view, &F->draws);
    else osk_gfx_end_frame();
}

int gxs_finish(void) {
    if (!s_on) return 0;
    osk_gfx_rt_sync();
    osk_gfx_wait_frame(osk_gfx_frame_index() - 1u); /* what was released last is given back now, the last frames are compared */
    if (!s_stop) { /* stopped in the middle of the game, its assets are still in use: no leaks */
        s_f = NULL;
        for (u32 i = 0; i < 4; i++)
            if (s_hud_img[i] > 0) osk_gfx_ui_image_free(s_hud_img[i]);
        osk_gfx_shutdown();
        gxc_check_leaks();
    }
    gxc_summary(stdout);
    const char *out = getenv("OSK_GXMCHECK_OUT"), *pid = out ? strstr(out, "%p") : NULL;
    char path[1024];
    if (pid) snprintf(path, sizeof path, "%.*s%d%s", (int)(pid - out), out, (int)getpid(), pid + 2); /* runs started together share the variable */
    else snprintf(path, sizeof path, "%s", out ? out : "");
    if (path[0] && gxc_write_faults(path) < 0) fprintf(stderr, "gxmcheck: cannot write %s\n", path);
    return env_int("OSK_GXMCHECK_STRICT", 0) && gxc_faults_total() ? 4 : 0;
}
