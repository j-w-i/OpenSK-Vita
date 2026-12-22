/* gxmcheck: see gxc_hooks.h. */
#include "gfx/vita/gfx_internal.h"

#include "gxc.h"

u32 gxc_hook_range_alloc(GfxRange *r, u32 size, u32 align, u32 *offset);
void gxc_hook_range_free(GfxRange *r, u32 node);
void *gxc_hook_frame_alloc(u32 size, u32 align);

int gxc_hook_begin_scene(SceGxmContext *context, unsigned int flags, const SceGxmRenderTarget *renderTarget, const SceGxmValidRegion *validRegion,
                         SceGxmSyncObject *vertexSyncObject, SceGxmSyncObject *fragmentSyncObject, const SceGxmColorSurface *colorSurface,
                         const SceGxmDepthStencilSurface *depthStencil);

int gxc_hook_begin_scene(SceGxmContext *c, unsigned int flags, const SceGxmRenderTarget *rt, const SceGxmValidRegion *region, SceGxmSyncObject *vs,
                         SceGxmSyncObject *fs, const SceGxmColorSurface *cs, const SceGxmDepthStencilSurface *ds) {
    gxc_note_frame(g_gfx.frame);
    return sceGxmBeginScene(c, flags, rt, region, vs, fs, cs, ds);
}

static u8 *range_base(const GfxRange *r) {
    for (u32 i = 0; i < GFX_POOL_COUNT; i++)
        if (r == &g_gfx.pool[i].range) return g_gfx.pool[i].base;
    return NULL; /* the renderer's own arenas */
}

u32 gxc_hook_range_alloc(GfxRange *r, u32 size, u32 align, u32 *offset) {
    const u32 node = gfx_range_alloc(r, size, align, offset);
    u8 *base = node != GFX_NONE ? range_base(r) : NULL;
    if (base) gxc_note_alloc(base + *offset, size);
    return node;
}

void gxc_hook_range_free(GfxRange *r, u32 node) {
    u8 *base = node != GFX_NONE && node < r->node_cap && r->nodes[node].used == 1u ? range_base(r) : NULL;
    if (base) gxc_note_free(base + r->nodes[node].offset);
    gfx_range_free(r, node);
}

void *gxc_hook_frame_alloc(u32 size, u32 align) {
    void *p = gfx_frame_alloc(size, align);
    gxc_note_frame_ring(g_gfx.ring_seg_size, !p);
    if (p) gxc_note_frame_alloc(p, size, g_gfx.frame);
    return p;
}
