/* The map screen's local map: the world from above, drawn into a picture of its own which the map movie shows through
 * localmap_f.cg (the original's ISLocalMap); and the world map under it, drawn into another one once. */
#include <string.h>

#include "gfx_internal.h"

#define LM_W GFX_LOCALMAP_W
#define LM_H GFX_LOCALMAP_H
enum { LOCAL, WORLD, PICTURES };

static struct {
    SceGxmRenderTarget *rt;
    SceGxmDepthStencilSurface depth;
    struct {
        SceGxmColorSurface color;
        GfxMem mem;
        int image; /* 0 = none */
        const OskFrameView *view;
        OskDrawList *list; /* to draw next frame */
    } pic[PICTURES];
    const u8 *fog;
} L;

static int picture(u32 i, const OskFrameView *view, OskDrawList *list) {
    osk_gfx_rt_sync();
    if (g_gfx.prog_localmap < 0) g_gfx.prog_localmap = gfx_program_get("bringup_text_v", "localmap_f", GFX_VL_TEXT, GFX_BLEND_ALPHA);
    if (g_gfx.prog_localmap < 0) return 0;
    if (!L.rt) {
        SceGxmRenderTargetParams rp;
        memset(&rp, 0, sizeof rp);
        rp.width = LM_W;
        rp.height = LM_H;
        rp.scenesPerFrame = PICTURES;
        rp.multisampleMode = SCE_GXM_MULTISAMPLE_NONE;
        rp.driverMemBlock = -1;
        if (sceGxmCreateRenderTarget(&rp, &L.rt) < 0) return 0;
        /* in the screen's depth memory: neither is ever stored */
        sceGxmDepthStencilSurfaceInit(&L.depth, SCE_GXM_DEPTH_STENCIL_FORMAT_S8D24, SCE_GXM_DEPTH_STENCIL_SURFACE_TILED, LM_W,
                                      g_gfx.depth_mem.ptr, NULL);
        sceGxmDepthStencilSurfaceSetBackgroundDepth(&L.depth, 1.0f);
        sceGxmDepthStencilSurfaceSetBackgroundStencil(&L.depth, 0);
    }
    if (!L.pic[i].image) {
        GfxMem *m = &L.pic[i].mem;
        const u32 size = LM_W * LM_H * 4;
        if (gfx_mem_alloc(size, 256, GFX_POOL_CDRAM, m) < 0 && gfx_mem_alloc(size, 256, GFX_POOL_MAIN, m) < 0) {
            memset(m, 0, sizeof *m);
            return 0;
        }
        sceGxmColorSurfaceInit(&L.pic[i].color, SCE_GXM_COLOR_FORMAT_A8B8G8R8, SCE_GXM_COLOR_SURFACE_LINEAR,
                               SCE_GXM_COLOR_SURFACE_SCALE_NONE, SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, LM_W, LM_H, LM_W, m->ptr);
        const int image = gfx_ui_image_of(m, LM_W, LM_H);
        if (image < 0) {
            gfx_mem_free_deferred(m);
            memset(m, 0, sizeof *m);
            return 0;
        }
        L.pic[i].image = image;
    }
    L.pic[i].view = view;
    L.pic[i].list = list;
    return L.pic[i].image;
}

int osk_gfx_local_map(const OskFrameView *view, OskDrawList *list, const u8 *fog) {
    osk_gfx_rt_sync(); /* T-RT: gfx_localmap_bind_fog reads L.fog on the render thread */
    L.fog = fog;
    return picture(LOCAL, view, list);
}
int osk_gfx_local_map_under(const OskFrameView *view, OskDrawList *list) { return picture(WORLD, view, list); }

void osk_gfx_local_map_close(void) {
    osk_gfx_rt_sync(); /* T-RT: the render thread may be drawing the pictures (gfx_localmap_render) */
    if (!L.rt) return;
    /* the image frees release the picture memory too (deferred: gfx_ui_image_of took ownership) */
    for (u32 i = 0; i < PICTURES; i++) osk_gfx_ui_image_free(L.pic[i].image);
    osk_gfx_wait_frame(g_gfx.frame - 1);
    sceGxmDestroyRenderTarget(L.rt);
    memset(&L, 0, sizeof L);
}

void gfx_localmap_shutdown(void) { osk_gfx_local_map_close(); }

/* osk_gfx_begin_frame, before the screen's own scene */
void gfx_localmap_render(void) {
    const u32 clear = g_gfx.cfg.clear_rgba;
    for (u32 i = 0; i < PICTURES; i++) {
        if (!L.pic[i].list) continue;
        sceGxmBeginScene(g_gfx.ctx, 0, L.rt, NULL, NULL, NULL, &L.pic[i].color, &L.depth);
        sceGxmSetViewport(g_gfx.ctx, LM_W / 2, LM_W / 2, LM_H / 2, -LM_H / 2, 0.0f, 1.0f);
        gfx_state_reset();
        g_gfx.cfg.clear_rgba = 0xFF000000u;
        gfx_clear_screen();
        g_gfx.cfg.clear_rgba = clear;
        g_gfx.in_scene = 1;
        g_gfx.in_localmap = 1; /* osk_gfx_submit leaves the main scene's governor, decals and frame pacing alone */
        osk_gfx_submit(L.pic[i].view, L.pic[i].list);
        g_gfx.in_localmap = 0;
        g_gfx.in_scene = 0;
        sceGxmEndScene(g_gfx.ctx, NULL, NULL);
        L.pic[i].list = NULL;
    }
}

int gfx_localmap_image(void) { return L.pic[LOCAL].image; }

void gfx_localmap_bind_fog(void) {
    SceGxmTexture t;
    u8 *px = (u8 *)gfx_frame_alloc(OSK_LOCAL_MAP_FOG_W * OSK_LOCAL_MAP_FOG_H, 16);
    if (!px || !L.fog) return;
    memcpy(px, L.fog, OSK_LOCAL_MAP_FOG_W * OSK_LOCAL_MAP_FOG_H);
    sceGxmTextureInitLinear(&t, px, SCE_GXM_TEXTURE_FORMAT_U8_R111, OSK_LOCAL_MAP_FOG_W, OSK_LOCAL_MAP_FOG_H, 1);
    sceGxmTextureSetMinFilter(&t, SCE_GXM_TEXTURE_FILTER_LINEAR);
    sceGxmTextureSetMagFilter(&t, SCE_GXM_TEXTURE_FILTER_LINEAR);
    sceGxmTextureSetUAddrMode(&t, SCE_GXM_TEXTURE_ADDR_CLAMP);
    sceGxmTextureSetVAddrMode(&t, SCE_GXM_TEXTURE_ADDR_CLAMP);
    sceGxmSetFragmentTexture(g_gfx.ctx, 1, &t);
    g_gfx.cur_tex[1] = NULL;
}
