/* The screen effects of imagespace modifiers that need the finished picture: radial blur, blur and double vision (osk_gfx_post). While
 * one is in effect the world's scene ends before the HUD, the picture is read at half its size with the original's taps (post_f.cg), and
 * a second scene on the same display buffer lays that over it (post_mix_f.cg) before the fades and the HUD. */
#include "gfx/vita/gfx_internal.h"
#include "gfx/gfx_luma.h"

#define POST_W (GFX_W / 2)
#define POST_H (GFX_H / 2)
#define GLOW_W 240 /* what is seen through everything: a quarter of the picture's size */
#define GLOW_H 136

static struct {
    SceGxmRenderTarget *rt;
    GfxMem mem;
    SceGxmColorSurface surf;
    SceGxmTexture tex;
    int prog, mix, failed, blood;
    GfxMem grid;                     /* points over the screen, then their triangles */
} P;
/* The taps and how much of the copy is seen are worked out at these points, not for each pixel: the blurs change smoothly. */
#define GRID_X 24
#define GRID_Y 14
#define GRID_POINTS ((GRID_X + 1) * (GRID_Y + 1))
#define GRID_IDX (GRID_X * GRID_Y * 6)
/* What is less than this cannot be seen, and even then all of it costs 5 ms: a dragon's soul on its way asks for a blur of 0.01 to 0.1 for 13 seconds. */
#define POST_BLUR_MIN 0.12f
#define POST_RADIAL_MIN 0.5f /* pixels from one tap to the next in the corner farthest from its middle */
static struct {
    SceGxmRenderTarget *rt;
    GfxMem mem;
    SceGxmColorSurface surf;
    SceGxmTexture tex;
    int prog, drawn;                 /* drawn: there is something in it this frame */
    f32 at[4];                       /* the part of the screen it is in: left, bottom, right, top, -1..1 */
    const OskFrameView *view;
    const OskDrawList *list;
} G;

void osk_gfx_post(const OskPostFx *fx) {
    if (fx) g_gfx.post = *fx;
    else memset(&g_gfx.post, 0, sizeof g_gfx.post);
}

int gfx_post_wanted(void) {
    const OskPostFx *f = &g_gfx.post;
    const f32 x = 0.5f + fabsf(f->center[0] - 0.5f), y = 0.5f + fabsf(f->center[1] - 0.5f), far = sqrtf(x * x + y * y) - f->start;
    const f32 ramp = far > 0.0f ? f->up * far : 0.0f, px = 0.5f * f->strength * ramp / (1.0f + ramp) * (f32)GFX_W;
    return !P.failed && g_gfx.fade < 1.0f && (px >= POST_RADIAL_MIN || f->blur >= POST_BLUR_MIN || f->twice > 1e-4f);
}

/* A picture of its own to draw into and then read, by the graphics chip or (`cpu`) from main memory. */
static int target(SceGxmRenderTarget **rt, GfxMem *mem, SceGxmColorSurface *surf, SceGxmTexture *tex, u32 w, u32 h, u32 scenes, int cpu) {
    SceGxmRenderTargetParams rp;
    memset(&rp, 0, sizeof rp);
    rp.width = (u16)w;
    rp.height = (u16)h;
    rp.scenesPerFrame = (u16)scenes;
    rp.multisampleMode = SCE_GXM_MULTISAMPLE_NONE;
    rp.driverMemBlock = -1;
    if (sceGxmCreateRenderTarget(&rp, rt) < 0) return 0;
    const u32 size = w * h * 4u;
    if ((cpu || gfx_mem_alloc(size, 256, GFX_POOL_CDRAM, mem) < 0) && gfx_mem_alloc(size, 256, GFX_POOL_MAIN, mem) < 0) return 0;
    if (sceGxmColorSurfaceInit(surf, SCE_GXM_COLOR_FORMAT_A8B8G8R8, SCE_GXM_COLOR_SURFACE_LINEAR, SCE_GXM_COLOR_SURFACE_SCALE_NONE,
                               SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, w, h, w, mem->ptr) < 0 ||
        sceGxmTextureInitLinear(tex, mem->ptr, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, w, h, 1) < 0)
        return 0;
    sceGxmTextureSetMinFilter(tex, SCE_GXM_TEXTURE_FILTER_LINEAR);
    sceGxmTextureSetMagFilter(tex, SCE_GXM_TEXTURE_FILTER_LINEAR);
    sceGxmTextureSetUAddrMode(tex, SCE_GXM_TEXTURE_ADDR_CLAMP);
    sceGxmTextureSetVAddrMode(tex, SCE_GXM_TEXTURE_ADDR_CLAMP);
    return 1;
}

/* at osk_gfx_init: a blow blurs the screen in the middle of a fight, no time for it then */
static void light_init(void);
static void save_picture_init(void);
void gfx_post_init(void) {
    P.failed = 1;
    light_init();
    P.blood = gfx_program_get("blood_v", "blood_f", GFX_VL_TEXT, GFX_BLEND_MUL);
    P.prog = gfx_program_get("post_copy_v", "post_f", GFX_VL_CLEAR, GFX_BLEND_NONE);
    P.mix = gfx_program_get("post_v", "post_mix_f", GFX_VL_CLEAR, GFX_BLEND_ALPHA);
    G.prog = gfx_program_get("glow_v", "glow_f", GFX_VL_TEXT, GFX_BLEND_ADD);
    if (G.prog >= 0 && !target(&G.rt, &G.mem, &G.surf, &G.tex, GLOW_W, GLOW_H, 1, 0)) G.prog = -1;
    if (P.prog < 0 || P.mix < 0 || !target(&P.rt, &P.mem, &P.surf, &P.tex, POST_W, POST_H, 2, 0)) return; /* (2: a save's picture goes through it) */
    save_picture_init();
    if (gfx_mem_alloc(GRID_POINTS * 8u + GRID_IDX * 2u, 16, GFX_POOL_MAIN, &P.grid) < 0) return;
    f32 *v = (f32 *)P.grid.ptr;
    u16 *idx = (u16 *)(v + GRID_POINTS * 2);
    for (u32 y = 0; y <= GRID_Y; y++)
        for (u32 x = 0; x <= GRID_X; x++) *v++ = 2.0f * (f32)x / GRID_X - 1.0f, *v++ = 2.0f * (f32)y / GRID_Y - 1.0f;
    for (u32 y = 0; y < GRID_Y; y++)
        for (u32 x = 0; x < GRID_X; x++) {
            const u32 a = y * (GRID_X + 1) + x, b = a + GRID_X + 1;
            const u32 q[6] = {a, a + 1, b, b, a + 1, b + 1};
            for (int i = 0; i < 6; i++) *idx++ = (u16)q[i];
        }
    P.failed = 0;
}

/* ---- the scene's light (gfx/gfx_luma.h) ---- */
#define LIGHT_N 6u /* pictures: more than are ever under way at once */
/* One frame in so many is measured: the eye takes seconds, and the graphics chip stands still for the scene of its own that it
 * is (0.8 ms a frame: Windhelm 59 to 54 frames a second). While the picture is faded in, each: there he takes to the light at once. */
#define LIGHT_EVERY 8u
static struct {
    SceGxmRenderTarget *rt;
    GfxMem mem;
    SceGxmColorSurface surf[LIGHT_N];
    int prog, prog_gamma;            /* (light_gamma_f: the settings' brightness is in the picture) */
    OskLightNote note;               /* the frame being drawn */
    u32 frame;                       /* ... which it is, 0 = none noted */
    struct { u32 frame; f32 range; } of[LIGHT_N];
    f32 scene, shown;                /* measured last */
    u32 px[OSK_LIGHT_POINTS], px_frame; /* ... from this */
    u32 asked;                       /* the frame in which somebody looked at the points, 0 = nobody */
} L = {.prog = -1, .prog_gamma = -1, .scene = -1.0f, .shown = -1.0f};
#define LIGHT_BYTES OSK_ALIGN_UP(OSK_LIGHT_POINTS * 4u, 256u)

static void light_init(void) {
    static const f32 tri[6] = {-1.0f, -1.0f, 3.0f, -1.0f, -1.0f, 3.0f};
    static const u16 idx[3] = {0, 1, 2};
    SceGxmRenderTargetParams rp;
    memset(&rp, 0, sizeof rp);
    rp.width = OSK_LIGHT_W;
    rp.height = OSK_LIGHT_H;
    rp.scenesPerFrame = 1;
    rp.multisampleMode = SCE_GXM_MULTISAMPLE_NONE;
    rp.driverMemBlock = -1;
    const int prog = gfx_program_get("light_v", "light_f", GFX_VL_CLEAR, GFX_BLEND_NONE);
    L.prog_gamma = gfx_program_get("light_v", "light_gamma_f", GFX_VL_CLEAR, GFX_BLEND_NONE);
    if (prog < 0 || sceGxmCreateRenderTarget(&rp, &L.rt) < 0 ||
        gfx_mem_alloc(LIGHT_N * LIGHT_BYTES + sizeof tri + sizeof idx, 256, GFX_POOL_MAIN, &L.mem) < 0)
        return;
    memset(L.mem.ptr, 0, LIGHT_N * LIGHT_BYTES);
    memcpy((u8 *)L.mem.ptr + LIGHT_N * LIGHT_BYTES, tri, sizeof tri);
    memcpy((u8 *)L.mem.ptr + LIGHT_N * LIGHT_BYTES + sizeof tri, idx, sizeof idx);
    for (u32 i = 0; i < LIGHT_N; i++) {
        g_gfx.notify[GFX_NOTIFY_SLOTS + i] = 0;
        if (sceGxmColorSurfaceInit(&L.surf[i], SCE_GXM_COLOR_FORMAT_A8B8G8R8, SCE_GXM_COLOR_SURFACE_LINEAR, SCE_GXM_COLOR_SURFACE_SCALE_NONE,
                                   SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, OSK_LIGHT_W, OSK_LIGHT_H, OSK_LIGHT_W, (u8 *)L.mem.ptr + i * LIGHT_BYTES) < 0)
            return;
    }
    L.prog = prog;
}

f32 gfx_light_range(void) { return L.frame == g_gfx.frame && L.frame ? L.note.range : osk_light_range(L.scene); }
void gfx_light_note(const OskFrameView *view) { /* the first view of a frame counts */
    if (L.frame == g_gfx.frame) return;
    osk_light_note(&L.note, view->grade, osk_light_range(L.scene));
    L.frame = g_gfx.frame;
}

static int finished(SceGxmTexture *t) { /* the picture just drawn, to be read */
    if (sceGxmTextureInitLinear(t, g_gfx.disp_mem[g_gfx.back].ptr, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, g_gfx.disp_stride[g_gfx.back],
                                g_gfx.rh, 1) < 0) /* (0 would be all the smaller ones too, and there are none) */
        return 0;
    sceGxmTextureSetMinFilter(t, SCE_GXM_TEXTURE_FILTER_LINEAR);
    sceGxmTextureSetMagFilter(t, SCE_GXM_TEXTURE_FILTER_LINEAR);
    sceGxmTextureSetUAddrMode(t, SCE_GXM_TEXTURE_ADDR_CLAMP);
    sceGxmTextureSetVAddrMode(t, SCE_GXM_TEXTURE_ADDR_CLAMP);
    return 1;
}

void gfx_light_pass(void) {
    SceGxmContext *ctx = g_gfx.ctx;
    SceGxmTexture t;
    static u32 turn;
    const u32 i = turn % LIGHT_N;
    const int now = g_gfx.frame % LIGHT_EVERY == 0 || g_gfx.fade > 0.0f || L.scene < 0.0f || (L.asked && g_gfx.frame - L.asked < 8u);
    if (L.prog < 0 || !L.frame || L.frame != g_gfx.frame || !now || !finished(&t)) return;
    turn++, L.of[i].frame = 0;
    osk_light_cover(&L.note, g_gfx.overlay, g_gfx.fade);
    if (sceGxmBeginScene(ctx, 0, L.rt, NULL, NULL, NULL, &L.surf[i], NULL) < 0) return;
    sceGxmSetViewport(ctx, OSK_LIGHT_W * 0.5f, OSK_LIGHT_W * 0.5f, OSK_LIGHT_H * 0.5f, -(f32)OSK_LIGHT_H * 0.5f, 0.0f, 1.0f);
    gfx_state_reset();
    const int prog = g_gfx.gamma_shown != 1.0f && L.prog_gamma >= 0 ? L.prog_gamma : L.prog;
    gfx_set_program(prog);
    sceGxmSetCullMode(ctx, SCE_GXM_CULL_NONE);
    sceGxmSetFrontDepthFunc(ctx, SCE_GXM_DEPTH_FUNC_ALWAYS);
    sceGxmSetFrontDepthWriteEnable(ctx, SCE_GXM_DEPTH_WRITE_DISABLED);
    void *vb = NULL;
    const GfxProgram *p = gfx_program(prog);
    if (sceGxmReserveVertexDefaultUniformBuffer(ctx, &vb) >= 0 && vb && p->model.param) {
        f32 m[12] = {0.0f};
        osk_light_undo(&L.note, m);
        m[3] = 1.0f / g_gfx.gamma_shown;
        memcpy((f32 *)vb + p->model.offset, m, sizeof m);
        const u8 *tri = (const u8 *)L.mem.ptr + LIGHT_N * LIGHT_BYTES;
        sceGxmSetFragmentTexture(ctx, 0, &t);
        sceGxmSetVertexStream(ctx, 0, tri);
        sceGxmDraw(ctx, GFX_TRIS, SCE_GXM_INDEX_FORMAT_U16, tri + 6u * sizeof(f32), 3);
        L.of[i].frame = g_gfx.frame, L.of[i].range = L.note.range;
    }
    gfx_state_reset();
    SceGxmNotification n;
    n.address = &g_gfx.notify[GFX_NOTIFY_SLOTS + i];
    n.value = g_gfx.frame;
    sceGxmEndScene(ctx, NULL, &n);
}

/* On the game thread, after osk_gfx_rt_sync. */
f32 osk_gfx_scene_luma(f32 *shown) {
    u32 best = LIGHT_N;
    for (u32 i = 0; i < LIGHT_N && L.prog >= 0; i++)
        if (L.of[i].frame && g_gfx.notify[GFX_NOTIFY_SLOTS + i] == L.of[i].frame && (best == LIGHT_N || L.of[i].frame > L.of[best].frame)) best = i;
    if (best < LIGHT_N) {
        memcpy(L.px, (const u8 *)L.mem.ptr + best * LIGHT_BYTES, sizeof L.px); /* (uncached memory: copied out in long reads) */
        L.px_frame = L.of[best].frame;
        const f32 s = osk_light_mean(L.px, L.of[best].range, &L.shown);
        if (s >= 0.0f) L.scene = s;
        for (u32 i = 0; i < LIGHT_N; i++) if (i != best && L.of[i].frame < L.of[best].frame) L.of[i].frame = 0;
    }
    if (shown) *shown = L.shown;
    return L.scene;
}
u32 osk_gfx_luma_points(u8 luma[32 * 18]) { /* (script step flicker: it sees each frame) */
    L.asked = g_gfx.frame;
    for (u32 i = 0; i < OSK_LIGHT_POINTS; i++) luma[i] = (u8)(L.px[i] >> 8);
    return L.px_frame;
}

static void save_picture_shutdown(void);
void gfx_post_shutdown(void) {
    save_picture_shutdown();
    if (P.rt) sceGxmDestroyRenderTarget(P.rt);
    if (P.mem.ptr) gfx_mem_free_now(&P.mem);
    if (P.grid.ptr) gfx_mem_free_now(&P.grid);
    memset(&P, 0, sizeof P);
    if (G.rt) sceGxmDestroyRenderTarget(G.rt);
    if (G.mem.ptr) gfx_mem_free_now(&G.mem);
    memset(&G, 0, sizeof G);
    if (L.rt) sceGxmDestroyRenderTarget(L.rt);
    if (L.mem.ptr) gfx_mem_free_now(&L.mem);
    memset(&L, 0, sizeof L);
    L.prog = L.prog_gamma = -1, L.scene = L.shown = -1.0f;
}

void gfx_glow_set(const OskFrameView *view, const OskDrawList *list) { G.view = view, G.list = list; }

/* Particles with the depth function "always" that only add light (whom Detect Life shows: 300 of them on each): they need no depth, so they are drawn
 * small, all of them, and their sum is laid over the picture at the end of its scene. */
void gfx_glow_render(void) {
    const OskFrameView *v = G.view;
    const OskDrawList *l = G.list;
    G.view = NULL, G.list = NULL, G.drawn = 0;
    if (!v || !l || !l->through_count || G.prog < 0) return;
    G.at[0] = G.at[1] = 1.f, G.at[2] = G.at[3] = -1.f;
    for (u32 i = l->through_first; i < l->through_first + l->through_count && i < l->count; i++) {
        if (!l->items[i].particles) continue;
        const f32 *s = l->items[i].particles->sphere, *m = v->view_proj, r = s[3];
        const f32 w = m[12] * s[0] + m[13] * s[1] + m[14] * s[2] + m[15], back = sqrtf(m[12] * m[12] + m[13] * m[13] + m[14] * m[14]) * r;
        if (w + back <= 0.f) continue;
        G.drawn = 1;
        for (int k = 0; k < 2; k++) {
            const f32 *a = &m[k * 4], c = a[0] * s[0] + a[1] * s[1] + a[2] * s[2] + a[3], e = sqrtf(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]) * r;
            const f32 lo = w - back > 1.f ? fminf((c - e) / (w - back), (c - e) / (w + back)) : -1.f, hi = w - back > 1.f ? fmaxf((c + e) / (w - back), (c + e) / (w + back)) : 1.f;
            if (lo < G.at[k]) G.at[k] = lo;
            if (hi > G.at[k + 2]) G.at[k + 2] = hi;
        }
    }
    for (int k = 0; k < 4; k++) G.at[k] = G.at[k] < -1.f ? -1.f : G.at[k] > 1.f ? 1.f : G.at[k];
    if (!G.drawn || G.at[0] >= G.at[2] || G.at[1] >= G.at[3]) { G.drawn = 0; return; }
    if (sceGxmBeginScene(g_gfx.ctx, 0, G.rt, NULL, NULL, NULL, &G.surf, NULL) < 0) { G.drawn = 0; return; }
    sceGxmSetViewport(g_gfx.ctx, GLOW_W * 0.5f, GLOW_W * 0.5f, GLOW_H * 0.5f, -GLOW_H * 0.5f, 0.0f, 1.0f);
    gfx_state_reset();
    const u32 clear = g_gfx.cfg.clear_rgba;
    g_gfx.cfg.clear_rgba = 0;
    gfx_clear_screen();
    g_gfx.cfg.clear_rgba = clear;
    gfx_through_items(v, l);
    gfx_state_reset();
    sceGxmEndScene(g_gfx.ctx, NULL, NULL);
}

typedef struct { f32 x, y, u, v; u32 color, add; } QuadV; /* GFX_VL_TEXT */
static void quads(int prog, const QuadV *v, const u16 *idx, u32 n) {
    SceGxmContext *ctx = g_gfx.ctx;
    gfx_state_reset();
    gfx_set_program(prog);
    sceGxmSetCullMode(ctx, SCE_GXM_CULL_NONE);
    sceGxmSetFrontDepthFunc(ctx, SCE_GXM_DEPTH_FUNC_ALWAYS);
    sceGxmSetFrontDepthWriteEnable(ctx, SCE_GXM_DEPTH_WRITE_DISABLED);
    sceGxmSetVertexStream(ctx, 0, v);
    if (n) sceGxmDraw(ctx, GFX_TRIS, SCE_GXM_INDEX_FORMAT_U16, idx, n * 6u);
}
void gfx_glow_mix(void) {
    if (!G.drawn || g_gfx.fade >= 1.0f) return;
    G.drawn = 0;
    QuadV *v = (QuadV *)gfx_frame_alloc(4u * sizeof *v, 16);
    u16 *idx = v ? (u16 *)gfx_frame_alloc(6u * sizeof *idx, 16) : NULL;
    if (!idx) return;
    for (u32 c = 0; c < 4; c++) {
        v[c].x = G.at[c & 1u ? 2 : 0], v[c].y = G.at[c & 2u ? 3 : 1];
        v[c].u = 0.5f + 0.5f * v[c].x, v[c].v = 0.5f - 0.5f * v[c].y, v[c].color = 0xFFFFFFFFu, v[c].add = 0;
    }
    static const u8 k[6] = {0, 1, 2, 2, 1, 3};
    for (u32 c = 0; c < 6; c++) idx[c] = k[c];
    sceGxmSetFragmentTexture(g_gfx.ctx, 0, &G.tex);
    quads(G.prog, v, idx, 1);
    gfx_state_reset();
}

static void screen(int prog, const SceGxmTexture *src) {
    SceGxmContext *ctx = g_gfx.ctx;
    const OskPostFx *f = &g_gfx.post;
    const GfxProgram *p = gfx_program(prog);
    void *vb = NULL;
    gfx_set_program(prog);
    sceGxmSetCullMode(ctx, SCE_GXM_CULL_NONE);
    sceGxmSetFrontDepthFunc(ctx, SCE_GXM_DEPTH_FUNC_ALWAYS);
    sceGxmSetFrontDepthWriteEnable(ctx, SCE_GXM_DEPTH_WRITE_DISABLED);
    if (sceGxmReserveVertexDefaultUniformBuffer(ctx, &vb) < 0 || !vb || !p->model.param) return;
    /* a blur of 1 is a Gaussian of 1.5 of these pixels; beyond 1 it grows */
    const f32 spread = f->blur > 0.01f ? 1.6f * (f->blur > 1.0f ? f->blur : 1.0f) : 0.0f, blur = f->twice > 1e-4f || f->blur > 1.0f ? 1.0f : f->blur;
    const f32 m[12] = {f->strength * 0.5f, f->up, f->start, f->down, f->center[0], f->center[1], f->down_start, f->twice,
                       spread / GFX_W, spread / GFX_H, 1.0f - blur, 2.0f * GFX_W / 2.5f};
    memcpy((f32 *)vb + p->model.offset, m, sizeof m);
    sceGxmSetFragmentTexture(ctx, 0, src);
    sceGxmSetVertexStream(ctx, 0, P.grid.ptr);
    sceGxmDraw(ctx, GFX_TRIS, SCE_GXM_INDEX_FORMAT_U16, (const u8 *)P.grid.ptr + GRID_POINTS * 8u, GRID_IDX);
}

/* Between the world's scene and the HUD's (osk_gfx_end_frame): no scene is open. */
void gfx_post_copy(void) {
    SceGxmTexture t;
    if (!finished(&t)) return;
    if (sceGxmBeginScene(g_gfx.ctx, 0, P.rt, NULL, NULL, NULL, &P.surf, NULL) < 0) return;
    sceGxmSetViewport(g_gfx.ctx, POST_W * 0.5f, POST_W * 0.5f, POST_H * 0.5f, -POST_H * 0.5f, 0.0f, 1.0f);
    gfx_state_reset();
    screen(P.prog, &t);
    sceGxmEndScene(g_gfx.ctx, NULL, NULL);
}

void gfx_post_mix(void) {
    screen(P.mix, &P.tex);
    gfx_state_reset();
}

/* ---- the picture of a save ----
 * Taken like the screen effects' copy: the world's scene ends before anything lies over it, and the picture is drawn at half its
 * size and from that at the save's. It is read once the graphics chip is done with that frame, so nothing waits for it. */
static struct {
    SceGxmRenderTarget *rt;
    GfxMem mem;
    SceGxmColorSurface surf;
    SceGxmTexture tex;
    int prog, want, drawn, have;     /* asked for; on its way; read */
    u32 frame;                       /* in which it was drawn */
    u16 px[OSK_SAVE_PICTURE_W * OSK_SAVE_PICTURE_H];
} V = {.prog = -1};

static void save_picture_init(void) {
    const int prog = gfx_program_get("glow_v", "glow_f", GFX_VL_TEXT, GFX_BLEND_NONE); /* a texture as it is */
    if (prog >= 0 && target(&V.rt, &V.mem, &V.surf, &V.tex, OSK_SAVE_PICTURE_W, OSK_SAVE_PICTURE_H, 1, 1)) V.prog = prog;
}
static void save_picture_shutdown(void) {
    if (V.rt) sceGxmDestroyRenderTarget(V.rt);
    if (V.mem.ptr) gfx_mem_free_now(&V.mem);
    memset(&V, 0, sizeof V);
    V.prog = -1;
}
void osk_gfx_save_picture_want(void) {
    osk_gfx_rt_sync();
    V.want = V.prog >= 0;
}
int gfx_save_picture_wanted(void) { return V.want; }

static int smaller(SceGxmRenderTarget *rt, const SceGxmColorSurface *to, u32 w, u32 h, const SceGxmTexture *from, f32 u, const u16 *idx) {
    QuadV *v = (QuadV *)gfx_frame_alloc(4u * sizeof *v, 16);
    if (!v || sceGxmBeginScene(g_gfx.ctx, 0, rt, NULL, NULL, NULL, to, NULL) < 0) return 0;
    sceGxmSetViewport(g_gfx.ctx, (f32)w * 0.5f, (f32)w * 0.5f, (f32)h * 0.5f, -(f32)h * 0.5f, 0.0f, 1.0f);
    for (u32 c = 0; c < 4; c++) {
        const u32 right = c & 1u, low = c >> 1;
        v[c] = (QuadV){right ? 1.0f : -1.0f, low ? -1.0f : 1.0f, right ? u : 0.0f, (f32)low, 0xFFFFFFFFu, 0};
    }
    quads(V.prog, v, idx, 0);
    sceGxmSetFragmentTexture(g_gfx.ctx, 0, from);
    sceGxmDraw(g_gfx.ctx, GFX_TRIS, SCE_GXM_INDEX_FORMAT_U16, idx, 6);
    gfx_state_reset();
    sceGxmEndScene(g_gfx.ctx, NULL, NULL);
    return 1;
}
/* Between the world's scene and the HUD's (osk_gfx_end_frame): no scene is open. */
void gfx_save_picture_copy(void) {
    static const u8 k[6] = {0, 1, 2, 2, 1, 3};
    SceGxmTexture t;
    V.want = V.drawn = V.have = 0;
    u16 *idx = (u16 *)gfx_frame_alloc(6u * sizeof *idx, 16);
    if (!idx || !finished(&t)) return;
    for (u32 i = 0; i < 6; i++) idx[i] = k[i];
    if (!smaller(P.rt, &P.surf, POST_W, POST_H, &t, (f32)g_gfx.rw / (f32)g_gfx.disp_stride[g_gfx.back], idx) ||
        !smaller(V.rt, &V.surf, OSK_SAVE_PICTURE_W, OSK_SAVE_PICTURE_H, &P.tex, 1.0f, idx))
        return;
    V.drawn = 1, V.frame = g_gfx.frame;
}
const u16 *osk_gfx_save_picture(u32 *age) {
    osk_gfx_rt_sync();
    if (V.want) return NULL;
    if (V.drawn) {
        if ((s32)(osk_gfx_completed_frame() - V.frame) < 0) return NULL;
        u32 row[OSK_SAVE_PICTURE_W];
        u16 *to = V.px;
        for (u32 y = 0; y < OSK_SAVE_PICTURE_H; y++) {
            memcpy(row, (const u32 *)V.mem.ptr + y * OSK_SAVE_PICTURE_W, sizeof row); /* (uncached memory: copied out in long reads) */
            for (u32 x = 0; x < OSK_SAVE_PICTURE_W; x++) *to++ = (u16)((row[x] & 0xF8u) << 8 | (row[x] >> 5 & 0x7E0u) | (row[x] >> 19 & 0x1Fu));
        }
        V.drawn = 0, V.have = 1;
    }
    if (V.have) *age = g_gfx.frame - V.frame;
    return V.have ? V.px : NULL;
}

void osk_gfx_blood(const OskScreenBlood *b) {
    if (b && b->n) g_gfx.blood = *b;
    else g_gfx.blood.n = 0;
}

/* How far what there is to see of each of the picture's four drops goes from its middle, 1 = the edge of its quarter, along k_side: outside
 * they change nothing (by less than 1/255), and 25 whole squares took 0.7 ms. */
static const f32 k_side[8][2] = {{1, 0}, {0.70711f, 0.70711f}, {0, 1}, {-0.70711f, 0.70711f}, {-1, 0}, {-0.70711f, -0.70711f}, {0, -1}, {0.70711f, -0.70711f}};
static const f32 k_drop[4][8] = {
    {0.94f, 0.94f, 0.94f, 0.95f, 0.94f, 0.94f, 0.94f, 0.95f},
    {0.89f, 0.95f, 1.00f, 1.02f, 1.00f, 0.95f, 0.87f, 0.84f},
    {0.84f, 0.76f, 0.84f, 0.89f, 0.86f, 0.81f, 0.84f, 0.91f},
    {0.75f, 0.68f, 0.73f, 0.80f, 0.75f, 0.72f, 0.76f, 0.80f},
};
/* Over the world's picture, under the fades (osk_gfx_end_frame). The program draws a faint ring of light about each as well when the
 * light is in the picture: a twentieth of white at most, left out. */
void gfx_blood_draw(void) {
    const OskScreenBlood *b = &g_gfx.blood;
    const u32 n = b->n < OSK_SCREEN_DROPS ? b->n : OSK_SCREEN_DROPS;
    const SceGxmTexture *thick = n && P.blood >= 0 ? gfx_texture_get(b->thick) : NULL, *glow = thick ? gfx_texture_get(b->glow) : NULL;
    if (!glow || g_gfx.fade >= 1.0f) return;
    QuadV *v = (QuadV *)gfx_frame_alloc(n * 8u * sizeof *v, 16);
    u16 *idx = v ? (u16 *)gfx_frame_alloc(n * 18u * sizeof(u16), 16) : NULL;
    if (!idx) return;
    for (u32 i = 0; i < n; i++) {
        const f32 h = b->d[i].half * 2.0f, w = h * (f32)GFX_H / (f32)GFX_W;
        const f32 *far = k_drop[(b->d[i].v > 0.25f ? 2u : 0u) + (b->d[i].u > 0.25f ? 1u : 0u)];
        for (u32 c = 0; c < 8; c++, v++) { /* the corner between two sides; (the program turns the pictures upside down) */
            const f32 *s = k_side[c], *t = k_side[(c + 1u) & 7u], p = far[c], q = far[(c + 1u) & 7u], d = 1.0f / (s[0] * t[1] - s[1] * t[0]);
            const f32 x = (p * t[1] - q * s[1]) * d, y = (q * s[0] - p * t[0]) * d;
            v->x = b->d[i].x - w * x, v->y = b->d[i].y + h * y;
            v->u = b->d[i].u + 0.25f + 0.25f * x, v->v = b->d[i].v + 0.25f + 0.25f * y;
            v->color = (u32)(b->d[i].a * 255.0f + 0.5f) << 24, v->add = 0;
        }
        for (u32 c = 0; c < 6; c++) idx[i * 18u + c * 3u] = (u16)(i * 8u), idx[i * 18u + c * 3u + 1u] = (u16)(i * 8u + c + 1u), idx[i * 18u + c * 3u + 2u] = (u16)(i * 8u + c + 2u);
    }
    SceGxmContext *ctx = g_gfx.ctx;
    const GfxProgram *p = gfx_program(P.blood);
    void *vb = NULL;
    quads(P.blood, v - n * 8u, idx, 0);
    if (sceGxmReserveVertexDefaultUniformBuffer(ctx, &vb) >= 0 && vb && p->model.param) {
        const f32 m[12] = {b->light[0], b->light[1]};
        memcpy((f32 *)vb + p->model.offset, m, sizeof m);
        sceGxmSetFragmentTexture(ctx, 0, thick);
        sceGxmSetFragmentTexture(ctx, 1, glow);
        sceGxmDraw(ctx, GFX_TRIS, SCE_GXM_INDEX_FORMAT_U16, idx, n * 18u);
    }
    gfx_state_reset();
}
