/* gxmcheck: the SceGxm calls themselves: context, scenes and how far the GPU is with them, the display queue, the shader
 * patcher, surfaces and textures. The checks of a draw are in gxc_check.c.
 *
 * The GPU: a scene is "in flight" from sceGxmEndScene until something makes the CPU wait for it (a notification, a sync
 * object, the display queue, a full ring, sceGxmFinish). Nothing finishes earlier by itself (GxcOptions.gpu_lag), the
 * slowest GPU SceGxm allows: whatever is only safe because the GPU is usually faster shows up. */
#include "gxc_internal.h"

#include <stdatomic.h>
#include <stdlib.h>

struct SceGxmRenderTarget { u32 w, h, scenes; int live; u32 last_scene; u32 frame, used; };
struct SceGxmSyncObject { int live; u32 id; u32 last_scene; u32 colour_gpu; };
struct SceGxmShaderPatcher {
    int live;
    SceGxmShaderPatcherParams params;
    struct SceGxmVertexProgram *vp;
    struct SceGxmFragmentProgram *fp;
};

#define LIST 512u
static SceGxmRenderTarget s_rt[LIST];
static SceGxmSyncObject s_sync[LIST];
static struct SceGxmRegisteredProgram s_reg[2048];
static u32 s_nreg;
static SceGxmContext s_ctx;
static SceGxmShaderPatcher s_patcher;
static int s_init;
static SceGxmInitializeParams s_params;
static u32 s_notify[512];
static atomic_int s_busy; /* thread inside a call that must not be shared */

/* ---- scenes ------------------------------------------------------------------------------------------------------------ */

typedef struct Ref { /* memory whose contents must not change until the scene is done */
    const u8 *p;
    u64 hash;
    u32 size;
    const char *what;
    const SceGxmProgram *vgxp, *fgxp;
    const GxcAlloc *mesh;
    u32 mesh_gen;
    u64 mesh_id;
    s16 submesh, material;
} Ref;

typedef struct Scene {
    u32 id, frame, flags;
    Ref *ref;
    u32 nref, cap;
    u32 colour_gpu, colour_bytes;
    SceGxmNotification n[2];
    u32 ring[3];
} Scene;

#define SCENES 128u
static Scene s_scene[SCENES]; /* by id; [building] is the open one */
static u32 s_now, s_done;     /* id of the scene being built or built next; newest finished */
static u32 s_waited;          /* vertex work from now on starts after this scene's picture is finished */

typedef struct Ring { u8 *base; u32 size, head, used; } Ring;
static Ring s_ring[3];

/* contents already noted for the open scene */
#define SEEN 16384u
static struct { const void *p; u32 scene, size; } s_seen[SEEN];

u32 gxc_scene_now(void) { return s_now; }
u32 gxc_scene_done(void) { return s_done; }
static Scene *scene_of(u32 id) { return &s_scene[id % SCENES]; }

void gxc_note_content(const void *p, u32 size, const char *what) {
    u32 i = (u32)(((uintptr_t)p >> 4) * 0x9E3779B1u) >> 18;
    for (u32 n = 0; n < 8u && s_seen[i].scene == s_now; n++, i = (i + 1u) & (SEEN - 1u))
        if (s_seen[i].p == p && s_seen[i].size == size) return;
    s_seen[i].p = p, s_seen[i].scene = s_now, s_seen[i].size = size;
    Scene *s = scene_of(s_now);
    if (s->nref == s->cap) {
        const u32 cap = s->cap ? s->cap * 2u : 1024u;
        Ref *r = (Ref *)realloc(s->ref, cap * sizeof *r);
        if (!r) return;
        s->ref = r, s->cap = cap;
    }
    Ref *r = &s->ref[s->nref++];
    r->p = (const u8 *)p, r->size = size, r->what = what;
    r->hash = gxc_hash(p, size);
    r->vgxp = gxc_draw.vgxp, r->fgxp = gxc_draw.fgxp;
    r->mesh = gxc_draw.mesh, r->mesh_gen = gxc_draw.mesh ? gxc_draw.mesh->gen : 0, r->mesh_id = gxc_draw.mesh_id;
    r->submesh = (s16)gxc_draw.submesh, r->material = (s16)gxc_draw.material;
}

static void scene_verify(Scene *s) {
    const GxcDraw keep = gxc_draw;
    for (u32 i = 0; i < s->nref; i++) {
        const Ref *r = &s->ref[i];
        const GxcBlock *b = gxc_block_of(r->p);
        if (!b || !b->mapped) continue; /* released since: reported when that happened */
        if (gxc_hash(r->p, r->size) == r->hash) continue;
        gxc_draw.vgxp = r->vgxp, gxc_draw.fgxp = r->fgxp;
        gxc_draw.mesh = r->mesh && r->mesh->live && r->mesh->gen == r->mesh_gen ? r->mesh : NULL;
        gxc_draw.mesh_id = r->mesh_id, gxc_draw.submesh = r->submesh, gxc_draw.material = r->material;
        GXC_FAULT(OVERWRITTEN, gxc_hash(r->what, (u32)strlen(r->what)), "%s (%u bytes in %s) changed after the draw of frame %u, before the GPU was done",
                  r->what, r->size, b->name, s->frame);
    }
    gxc_draw = keep;
}

static void complete_one(void) {
    Scene *s = scene_of(s_done + 1u);
    scene_verify(s);
    s_done++;
    for (int k = 0; k < 2; k++)
        if (s->n[k].address) *s->n[k].address = s->n[k].value;
    for (int k = 0; k < 3; k++) s_ring[k].used -= s->ring[k];
    s->nref = 0;
}

void gxc_complete_scenes(u32 upto) {
    while (s_done + 1u != s_now && !gxc_scene_reached(s_done, upto)) complete_one();
}

int gxc_rendered_unfinished(u32 gpu, u32 bytes, u32 *scene, int *signals) {
    int found = 0;
    *signals = 0;
    for (u32 id = (gxc_scene_reached(s_waited, s_done) ? s_waited : s_done) + 1u; id != s_now; id++) {
        const Scene *s = scene_of(id);
        if (s->colour_bytes && gpu < s->colour_gpu + s->colour_bytes && s->colour_gpu < gpu + bytes) found = 1, *scene = id, *signals = 0;
        if (found && (s->flags & SCE_GXM_SCENE_FRAGMENT_SET_DEPENDENCY)) *signals = 1;
    }
    return found;
}

/* n bytes of a ring, waiting for the GPU like SceGxm when it is full */
static void *ring_take(u32 k, u32 n) {
    Ring *r = &s_ring[k];
    static const char *const k_name[3] = {"vertex", "fragment", "command"};
    n = (n + 15u) & ~15u;
    const int wraps = r->head + n > r->size;
    const u32 waste = wraps ? r->size - r->head : 0; /* 0 as well when the ring is filled to its last byte */
    int waited = 0;
    while (r->used + n + waste > r->size && s_done + 1u != s_now) complete_one(), waited = 1;
    gxc_st.ring[k].stalls += (u32)waited;
    if (r->used + n + waste > r->size) {
        GXC_FAULT(RING_OVERFLOW, k, "the %s ring (%u KB) cannot hold one scene: %u KB used, %u bytes more wanted", k_name[k], r->size >> 10,
                  r->used >> 10, n);
        return NULL;
    }
    if (wraps) r->head = 0;
    void *p = r->base ? r->base + r->head : NULL;
    r->head += n;
    r->used += n + waste;
    Scene *s = scene_of(s_now);
    s->ring[k] += n + waste;
    if (s->ring[k] > gxc_st.ring[k].peak_scene) gxc_st.ring[k].peak_scene = s->ring[k];
    if (r->used > gxc_st.ring[k].peak_flight) gxc_st.ring[k].peak_flight = r->used;
    return p;
}

/* ---- display queue -------------------------------------------------------------------------------------------------------- */

typedef struct Flip { SceGxmSyncObject *old_, *new_; u32 scene, frame; u8 data[256]; } Flip;
static Flip s_flip[16];
static u32 s_nflip;
static SceGxmSyncObject *s_shown;  /* on the screen */
static SceGxmSyncObject *s_queued; /* newest in the queue */

static void flip_one(void) {
    Flip f = s_flip[0];
    memmove(s_flip, s_flip + 1, (--s_nflip) * sizeof *s_flip);
    gxc_complete_scenes(f.scene);
    if (s_params.displayQueueCallback) s_params.displayQueueCallback(f.data);
    s_shown = f.new_;
}

/* GPU not behind by more than gxc_opt.gpu_lag frames */
static void keep_up(void) {
    if (gxc_opt.gpu_lag < 0) return;
    while (s_nflip > (u32)gxc_opt.gpu_lag) flip_one();
    if (!gxc_opt.gpu_lag) gxc_complete_scenes(s_now - 1u);
}

int sceGxmDisplayQueueAddEntry(SceGxmSyncObject *old_, SceGxmSyncObject *new_, const void *data) {
    if (!s_init) return SCE_GXM_ERROR_UNINITIALIZED;
    if (!old_ || !new_ || !old_->live || !new_->live) {
        GXC_FAULT(SYNC, 1, "sceGxmDisplayQueueAddEntry without living sync objects");
        return SCE_GXM_ERROR_INVALID_POINTER;
    }
    if (s_ctx.in_scene) GXC_FAULT(SCENE_ORDER, 1, "sceGxmDisplayQueueAddEntry inside a scene: the picture is not finished");
    if (new_ == old_ || new_ == s_queued) GXC_FAULT(SYNC, 2, "the display queue is given the same buffer twice in a row");
    if (s_queued && old_ != s_queued) GXC_FAULT(SYNC, 3, "the display queue's old buffer is not the one queued before");
    if (!new_->last_scene) GXC_FAULT(SYNC, 4, "the display queue is given a buffer no scene was drawn into with its sync object");
    while (s_nflip > s_params.displayQueueMaxPendingCount || s_nflip == 16u) flip_one();
    Flip *f = &s_flip[s_nflip++];
    f->old_ = old_, f->new_ = new_, f->scene = new_->last_scene, f->frame = gxc_frame_now();
    memcpy(f->data, data, s_params.displayQueueCallbackDataSize < sizeof f->data ? s_params.displayQueueCallbackDataSize : sizeof f->data);
    s_queued = new_;
    while (s_nflip > s_params.displayQueueMaxPendingCount) flip_one();
    keep_up();
    return 0;
}

int sceGxmDisplayQueueFinish(void) {
    if (s_ctx.in_scene) GXC_FAULT(SCENE_ORDER, 2, "sceGxmDisplayQueueFinish inside a scene");
    while (s_nflip) flip_one();
    return 0;
}

/* ---- library, notifications ------------------------------------------------------------------------------------------------- */

int sceGxmInitialize(const SceGxmInitializeParams *p) {
    if (s_init) {
        GXC_FAULT(BAD_VALUE, 40, "sceGxmInitialize twice");
        return SCE_GXM_ERROR_ALREADY_INITIALIZED;
    }
    if (!p || p->parameterBufferSize < 0x40000u || !p->displayQueueMaxPendingCount || p->displayQueueMaxPendingCount > 15u ||
        p->displayQueueCallbackDataSize > 256u) {
        GXC_FAULT(BAD_VALUE, 41, "sceGxmInitialize: parameter buffer or display queue out of range");
        return SCE_GXM_ERROR_INVALID_VALUE;
    }
    s_params = *p;
    s_init = 1;
    if (!(p->flags & SCE_GXM_INITIALIZE_FLAG_PB_LPDDR)) {
        if (p->parameterBufferSize > gxc_free_kb(GXC_MEM_CDRAM) * 1024u) {
            GXC_FAULT(BUDGET, 2, "no CDRAM for a parameter buffer of %u KB", (unsigned)p->parameterBufferSize >> 10);
            return SCE_GXM_ERROR_OUT_OF_MEMORY;
        }
        gxc_reserve_cdram(p->parameterBufferSize);
    }
    return 0;
}

int sceGxmTerminate(void) {
    if (!s_init) return SCE_GXM_ERROR_UNINITIALIZED;
    s_init = 0;
    gxc_reserve_cdram(0);
    gxc_gxm_leaks();
    return 0;
}

volatile unsigned int *sceGxmGetNotificationRegion(void) { return s_notify; }

static int notification_ok(const SceGxmNotification *n, const char *who) {
    if (!n) return 1;
    if (n->address >= s_notify && n->address < s_notify + 512 && !((uintptr_t)n->address & 3u)) return 1;
    GXC_FAULT(SYNC, 5, "%s: the notification's address is outside the notification region", who);
    return 0;
}

int sceGxmNotificationWait(const SceGxmNotification *n) {
    if (!notification_ok(n, "sceGxmNotificationWait") || !n) return SCE_GXM_ERROR_INVALID_POINTER;
    while (*n->address != n->value) {
        u32 id = s_done + 1u;
        int hit = 0;
        for (; id != s_now && !hit; id++)
            for (int k = 0; k < 2; k++) hit |= scene_of(id)->n[k].address == n->address && scene_of(id)->n[k].value == n->value;
        if (!hit) {
            GXC_FAULT(SYNC, 6, "waits for ever: no scene in flight writes %u to notification %u (it holds %u)", n->value,
                      (u32)(n->address - s_notify), *n->address);
            return SCE_GXM_ERROR_INVALID_VALUE;
        }
        gxc_complete_scenes(id - 1u);
    }
    return 0;
}

void sceGxmFinish(SceGxmContext *c) {
    (void)c;
    if (s_ctx.in_scene) GXC_FAULT(SCENE_ORDER, 3, "sceGxmFinish inside a scene");
    gxc_complete_scenes(s_now - 1u);
}

int sceGxmSyncObjectCreate(SceGxmSyncObject **out) {
    for (u32 i = 0; i < LIST; i++)
        if (!s_sync[i].live) {
            memset(&s_sync[i], 0, sizeof s_sync[i]);
            s_sync[i].live = 1;
            s_sync[i].id = i;
            *out = &s_sync[i];
            return 0;
        }
    GXC_FAULT(BUDGET, 3, "more than %u sync objects", LIST);
    return SCE_GXM_ERROR_OUT_OF_MEMORY;
}
int sceGxmSyncObjectDestroy(SceGxmSyncObject *s) {
    if (!s || !s->live) {
        GXC_FAULT(SYNC, 7, "a sync object is destroyed that does not exist");
        return SCE_GXM_ERROR_INVALID_POINTER;
    }
    if (s->last_scene && !gxc_scene_reached(s_done, s->last_scene)) GXC_FAULT(FREED_IN_USE, 10, "a sync object is destroyed while a scene uses it");
    for (u32 i = 0; i < s_nflip; i++)
        if (s_flip[i].new_ == s) GXC_FAULT(FREED_IN_USE, 11, "a sync object is destroyed while it waits in the display queue");
    s->live = 0;
    if (s_queued == s) s_queued = NULL;
    if (s_shown == s) s_shown = NULL;
    return 0;
}

/* ---- context ------------------------------------------------------------------------------------------------------------------ */

int sceGxmCreateContext(const SceGxmContextParams *p, SceGxmContext **out) {
    if (!s_init) {
        GXC_FAULT(SCENE_ORDER, 4, "sceGxmCreateContext before sceGxmInitialize");
        return SCE_GXM_ERROR_UNINITIALIZED;
    }
    if (s_ctx.live) return SCE_GXM_ERROR_ALREADY_INITIALIZED;
    if (!p->hostMem || p->hostMemSize < SCE_GXM_MINIMUM_CONTEXT_HOST_MEM_SIZE) {
        GXC_FAULT(BAD_VALUE, 42, "sceGxmCreateContext: host memory");
        return SCE_GXM_ERROR_INVALID_VALUE;
    }
    const struct { void *p; u32 n; const char *what; } k_mem[3] = {{p->vertexRingBufferMem, p->vertexRingBufferMemSize, "vertex ring"},
                                                                  {p->fragmentRingBufferMem, p->fragmentRingBufferMemSize, "fragment ring"},
                                                                  {p->vdmRingBufferMem, p->vdmRingBufferMemSize, "command ring"}};
    for (u32 k = 0; k < 3; k++) {
        u32 room;
        if (!gxc_resolve(k_mem[k].p, k_mem[k].n, k_mem[k].what, &room)) return SCE_GXM_ERROR_INVALID_POINTER;
        s_ring[k].base = (u8 *)k_mem[k].p;
        s_ring[k].size = k_mem[k].n;
        s_ring[k].head = s_ring[k].used = 0;
        gxc_st.ring[k].size = k_mem[k].n;
    }
    memset(&s_ctx, 0, sizeof s_ctx);
    s_ctx.live = 1;
    s_ctx.params = *p;
    s_ctx.depth_func = SCE_GXM_DEPTH_FUNC_LESS_EQUAL >> 22;
    s_ctx.back_depth_func = s_ctx.depth_func;
    s_ctx.depth_write = s_ctx.back_depth_write = s_ctx.front_frag = s_ctx.back_frag = 1;
    s_ctx.stencil.func = s_ctx.back_stencil.func = SCE_GXM_STENCIL_FUNC_ALWAYS >> 25;
    *out = &s_ctx;
    return 0;
}
int sceGxmDestroyContext(SceGxmContext *c) {
    if (!c || !c->live) return SCE_GXM_ERROR_INVALID_POINTER;
    if (c->in_scene) GXC_FAULT(SCENE_ORDER, 5, "sceGxmDestroyContext inside a scene");
    if (s_done + 1u != s_now) GXC_FAULT(FREED_IN_USE, 12, "sceGxmDestroyContext with %u scenes in flight", s_now - 1u - s_done);
    gxc_complete_scenes(s_now - 1u);
    c->live = 0;
    return 0;
}

int sceGxmCreateRenderTarget(const SceGxmRenderTargetParams *p, SceGxmRenderTarget **out) {
    if (!p || !out || !p->width || !p->height || p->width > 4096u || p->height > 4096u || !p->scenesPerFrame || p->scenesPerFrame > 8u) {
        GXC_FAULT(SURFACE, 10, "sceGxmCreateRenderTarget: %ux%u, %u scenes a frame", p ? p->width : 0u, p ? p->height : 0u, p ? p->scenesPerFrame : 0u);
        return SCE_GXM_ERROR_INVALID_VALUE;
    }
    for (u32 i = 0; i < LIST; i++)
        if (!s_rt[i].live) {
            memset(&s_rt[i], 0, sizeof s_rt[i]);
            s_rt[i].w = p->width, s_rt[i].h = p->height, s_rt[i].scenes = p->scenesPerFrame, s_rt[i].live = 1;
            *out = &s_rt[i];
            return 0;
        }
    return SCE_GXM_ERROR_OUT_OF_RENDER_TARGETS;
}
int sceGxmDestroyRenderTarget(SceGxmRenderTarget *rt) {
    if (!rt || !rt->live) {
        GXC_FAULT(SURFACE, 11, "a render target is destroyed that does not exist");
        return SCE_GXM_ERROR_INVALID_POINTER;
    }
    if (rt->last_scene && !gxc_scene_reached(s_done, rt->last_scene))
        GXC_FAULT(FREED_IN_USE, 13, "a render target (%ux%u) is destroyed while a scene in flight draws into it", rt->w, rt->h);
    rt->live = 0;
    return 0;
}

/* ---- surfaces: our own packing of the fields the checks need ------------------------------------------------------------------- */

static u32 colour_bytes(SceGxmColorFormat f) {
    switch ((u32)f & 0xF1800000u) {
    case SCE_GXM_COLOR_BASE_FORMAT_U8: case SCE_GXM_COLOR_BASE_FORMAT_S8: return 1;
    case SCE_GXM_COLOR_BASE_FORMAT_U8U8U8: return 3;
    case SCE_GXM_COLOR_BASE_FORMAT_U5U6U5: case SCE_GXM_COLOR_BASE_FORMAT_U1U5U5U5: case SCE_GXM_COLOR_BASE_FORMAT_U4U4U4U4:
    case SCE_GXM_COLOR_BASE_FORMAT_U8U3U3U2: case SCE_GXM_COLOR_BASE_FORMAT_F16: case SCE_GXM_COLOR_BASE_FORMAT_S16:
    case SCE_GXM_COLOR_BASE_FORMAT_U16: case SCE_GXM_COLOR_BASE_FORMAT_S5S5U6: case SCE_GXM_COLOR_BASE_FORMAT_U8U8:
    case SCE_GXM_COLOR_BASE_FORMAT_S8S8: return 2;
    case SCE_GXM_COLOR_BASE_FORMAT_F16F16F16F16: case SCE_GXM_COLOR_BASE_FORMAT_F32F32: return 8;
    default: return 4;
    }
}

int sceGxmColorSurfaceInit(SceGxmColorSurface *s, SceGxmColorFormat f, SceGxmColorSurfaceType type, SceGxmColorSurfaceScaleMode scale,
                           SceGxmOutputRegisterSize reg, unsigned int w, unsigned int h, unsigned int stride, void *data) {
    const u32 bytes = colour_bytes(f);
    if (!s || !data) {
        GXC_FAULT(SURFACE, 20, "sceGxmColorSurfaceInit without memory");
        return SCE_GXM_ERROR_INVALID_POINTER;
    }
    if (!w || !h || w > 4096u || h > 4096u || stride < w || (stride & (type == SCE_GXM_COLOR_SURFACE_TILED ? 31u : 1u)) ||
        (type == SCE_GXM_COLOR_SURFACE_SWIZZLED && ((w & (w - 1u)) || (h & (h - 1u))))) {
        GXC_FAULT(SURFACE, 21, "sceGxmColorSurfaceInit: %ux%u, stride %u, layout %x", w, h, stride, (unsigned)type >> 26);
        return SCE_GXM_ERROR_INVALID_VALUE;
    }
    if ((uintptr_t)data & (SCE_GXM_COLOR_SURFACE_ALIGNMENT - 1u)) {
        GXC_FAULT(MISALIGNED, 20, "a colour surface at %p", data);
        return SCE_GXM_ERROR_INVALID_ALIGNMENT;
    }
    if (bytes > (reg == SCE_GXM_OUTPUT_REGISTER_SIZE_64BIT ? 8u : 4u)) GXC_FAULT(SURFACE, 22, "a colour surface's format is wider than its output register");
    memset(s, 0, sizeof *s);
    s->pbeSidebandWord = 0x4F534Bu;
    s->pbeEmitWords[0] = gxc_gpu_address(data);
    s->pbeEmitWords[1] = w | h << 16;
    s->pbeEmitWords[2] = stride;
    s->pbeEmitWords[3] = (u32)f;
    s->pbeEmitWords[4] = (u32)type | (u32)scale;
    s->outputRegisterSize = reg;
    if (!s->pbeEmitWords[0]) GXC_FAULT(UNMAPPED, 21, "a colour surface at %p, which is not GPU memory", data);
    return 0;
}

int sceGxmDepthStencilSurfaceInit(SceGxmDepthStencilSurface *s, SceGxmDepthStencilFormat f, SceGxmDepthStencilSurfaceType type, unsigned int stride,
                                  void *depth, void *stencil) {
    if (!s || !depth) {
        GXC_FAULT(SURFACE, 23, "sceGxmDepthStencilSurfaceInit without memory");
        return SCE_GXM_ERROR_INVALID_POINTER;
    }
    if (((uintptr_t)depth | (uintptr_t)stencil) & (SCE_GXM_DEPTHSTENCIL_SURFACE_ALIGNMENT - 1u)) {
        GXC_FAULT(MISALIGNED, 21, "a depth surface at %p / %p", depth, stencil);
        return SCE_GXM_ERROR_INVALID_ALIGNMENT;
    }
    if (!stride || (stride & (SCE_GXM_TILE_SIZEX - 1u)) || stride > 4096u) {
        GXC_FAULT(SURFACE, 24, "a depth surface's stride of %u is no multiple of 32", stride);
        return SCE_GXM_ERROR_INVALID_VALUE;
    }
    memset(s, 0, sizeof *s);
    s->zlsControl = (u32)f | (u32)type;
    s->depthData = depth;
    s->stencilData = stencil;
    s->backgroundDepth = 1.0f;
    s->backgroundControl = stride << 16 | (f == SCE_GXM_DEPTH_STENCIL_FORMAT_D16 ? 0x400u : 0u);
    return 0;
}
void sceGxmDepthStencilSurfaceSetBackgroundDepth(SceGxmDepthStencilSurface *s, float d) {
    if (!(d >= 0.0f && d <= 1.0f)) GXC_FAULT(SURFACE, 25, "a background depth of %f", (double)d);
    s->backgroundDepth = d;
}
void sceGxmDepthStencilSurfaceSetBackgroundStencil(SceGxmDepthStencilSurface *s, unsigned char v) {
    s->backgroundControl = (s->backgroundControl & ~0xFFu) | v;
}
void sceGxmDepthStencilSurfaceSetForceLoadMode(SceGxmDepthStencilSurface *s, SceGxmDepthStencilForceLoadMode m) {
    s->backgroundControl = (s->backgroundControl & ~0x100u) | (m == SCE_GXM_DEPTH_STENCIL_FORCE_LOAD_ENABLED ? 0x100u : 0u);
}
void sceGxmDepthStencilSurfaceSetForceStoreMode(SceGxmDepthStencilSurface *s, SceGxmDepthStencilForceStoreMode m) {
    s->backgroundControl = (s->backgroundControl & ~0x200u) | (m == SCE_GXM_DEPTH_STENCIL_FORCE_STORE_ENABLED ? 0x200u : 0u);
}

/* ---- scenes ---------------------------------------------------------------------------------------------------------------------- */

static int enter(void) {
    int idle = 0;
    if (atomic_compare_exchange_strong(&s_busy, &idle, 1)) return 1;
    GXC_FAULT(THREADS, 0, "two threads are inside SceGxm calls");
    return 0;
}
static void leave(int got) {
    if (got) atomic_store(&s_busy, 0);
}

static int begin_scene(SceGxmContext *c, unsigned int flags, const SceGxmRenderTarget *rt_, SceGxmSyncObject *vs, SceGxmSyncObject *fs,
                       const SceGxmColorSurface *cs, const SceGxmDepthStencilSurface *ds) {
    SceGxmRenderTarget *rt = (SceGxmRenderTarget *)(uintptr_t)rt_;
    gxc_draw_none();
    if (c->in_scene) {
        GXC_FAULT(SCENE_ORDER, 10, "sceGxmBeginScene inside a scene");
        return SCE_GXM_ERROR_WITHIN_SCENE;
    }
    if (!rt || !rt->live) {
        GXC_FAULT(SURFACE, 30, "sceGxmBeginScene without a living render target");
        return SCE_GXM_ERROR_INVALID_POINTER;
    }
    if (flags & ~0xFu) {
        GXC_FAULT(BAD_VALUE, 43, "sceGxmBeginScene: flags %x", flags);
        return SCE_GXM_ERROR_INVALID_VALUE;
    }
    if ((vs && !vs->live) || (fs && !fs->live)) {
        GXC_FAULT(SYNC, 8, "sceGxmBeginScene with a destroyed sync object");
        return SCE_GXM_ERROR_INVALID_POINTER;
    }
    gxc_check_scene_begin();
    while (s_now - s_done > SCENES - 2u) complete_one();
    if (rt->frame != gxc_frame_epoch()) rt->frame = gxc_frame_epoch(), rt->used = 0;
    if (++rt->used == rt->scenes + 1u)
        GXC_FAULT(SURFACE, 31, "a render target of %ux%u is made for %u scenes a frame and used for more", rt->w, rt->h, rt->scenes);
    c->colour_gpu = c->colour_bytes = c->depth_gpu = c->depth_bytes = c->depth_kept = 0;
    if (cs) {
        if (cs->pbeSidebandWord != 0x4F534Bu) {
            GXC_FAULT(SURFACE, 32, "sceGxmBeginScene with a colour surface that was never set up");
            return SCE_GXM_ERROR_INVALID_VALUE;
        }
        const u32 w = cs->pbeEmitWords[1] & 0xFFFFu, h = cs->pbeEmitWords[1] >> 16, bpp = colour_bytes((SceGxmColorFormat)cs->pbeEmitWords[3]);
        c->colour_gpu = cs->pbeEmitWords[0];
        c->colour_bytes = cs->pbeEmitWords[2] * h * bpp;
        c->colour_w = w, c->colour_h = h;
        u32 room;
        GxcAlloc *a = gxc_resolve(gxc_cpu_address(c->colour_gpu), c->colour_bytes, "colour surface", &room);
        if (a) a->last_scene = s_now;
        /* a picture that is shown or waits to be: only its own sync object keeps the GPU from drawing over it */
        for (u32 i = 0; i <= s_nflip; i++) {
            const SceGxmSyncObject *s = i < s_nflip ? s_flip[i].new_ : s_shown;
            if (s && s != fs && s->colour_gpu == c->colour_gpu)
                GXC_FAULT(SYNC, 9, "a scene draws into the picture on the screen without its sync object");
        }
        if (fs && fs->colour_gpu && fs->colour_gpu != c->colour_gpu)
            GXC_FAULT(SYNC, 10, "a sync object is used for another colour surface than before");
        if (fs) fs->colour_gpu = c->colour_gpu;
    }
    if (ds) {
        const u32 stride = ds->backgroundControl >> 16, rows = (rt->h + 31u) & ~31u;
        const u32 bpp = ds->backgroundControl & 0x400u ? 2u : 4u;
        if (!stride || !ds->depthData) {
            GXC_FAULT(SURFACE, 33, "sceGxmBeginScene with a depth surface that was never set up");
            return SCE_GXM_ERROR_INVALID_VALUE;
        }
        if (stride < rt->w) GXC_FAULT(SURFACE, 34, "a depth surface with a stride of %u for a render target %u wide", stride, rt->w);
        u32 room;
        GxcAlloc *a = gxc_resolve(ds->depthData, stride * rows * bpp, "depth surface", &room);
        if (a) a->last_scene = s_now;
        c->depth_gpu = gxc_gpu_address(ds->depthData);
        c->depth_bytes = stride * rows * bpp;
        c->depth_kept = (ds->backgroundControl & 0x300u) != 0; /* loaded or stored: without, only a partial render touches the memory */
        if (c->colour_bytes && c->depth_gpu < c->colour_gpu + c->colour_bytes && c->colour_gpu < c->depth_gpu + c->depth_bytes)
            GXC_FAULT(SURFACE, 35, "colour and depth surface overlap");
    }
    /* the GPU (not the CPU) waits until the display has let go of the buffer, which takes another picture in the queue */
    if (fs && fs == s_shown && !s_nflip)
        GXC_FAULT(SYNC, 12, "a scene draws into the picture on the screen and nothing is queued to take its place: the GPU waits for ever");
    Scene *s = scene_of(s_now);
    const Ref *keep = s->ref;
    const u32 cap = s->cap;
    memset(s, 0, sizeof *s);
    s->ref = (Ref *)(uintptr_t)keep, s->cap = cap;
    s->id = s_now, s->frame = gxc_frame_now(), s->flags = flags;
    s->colour_gpu = c->colour_gpu, s->colour_bytes = c->colour_bytes;
    if (flags & SCE_GXM_SCENE_VERTEX_WAIT_FOR_DEPENDENCY)
        for (u32 id = s_done + 1u; id != s_now; id++)
            if (scene_of(id)->flags & SCE_GXM_SCENE_FRAGMENT_SET_DEPENDENCY) s_waited = id;
    rt->last_scene = s_now;
    if (vs) vs->last_scene = s_now;
    if (fs) fs->last_scene = s_now;
    c->in_scene = 1;
    c->flags = flags, c->target = rt, c->vsync = vs, c->fsync = fs, c->has_depth = ds != NULL;
    /* nothing is taken over from the scene before: what a draw needs must have been set in its own scene */
    c->set = 0;
    c->vp = NULL, c->fp = NULL;
    c->def[0] = c->def[1] = NULL;
    memset(c->stream, 0, sizeof c->stream);
    memset(c->ub, 0, sizeof c->ub);
    for (u32 k = 0; k < 2; k++) {
        for (u32 i = 0; i < SCE_GXM_MAX_TEXTURE_UNITS; i++) c->tex[k][i].set = 0;
        c->tex_serial[k]++;
    }
    gxc_st.scenes++;
    return 0;
}

int sceGxmBeginScene(SceGxmContext *c, unsigned int flags, const SceGxmRenderTarget *rt, const SceGxmValidRegion *region, SceGxmSyncObject *vs,
                     SceGxmSyncObject *fs, const SceGxmColorSurface *cs, const SceGxmDepthStencilSurface *ds) {
    (void)region;
    const int got = enter();
    const int r = begin_scene(c, flags, rt, vs, fs, cs, ds);
    leave(got);
    return r;
}

int sceGxmEndScene(SceGxmContext *c, const SceGxmNotification *vn, const SceGxmNotification *fn) {
    if (!c->in_scene) {
        GXC_FAULT(SCENE_ORDER, 11, "sceGxmEndScene without sceGxmBeginScene");
        return SCE_GXM_ERROR_NOT_WITHIN_SCENE;
    }
    Scene *s = scene_of(s_now);
    if (notification_ok(vn, "sceGxmEndScene") && vn) s->n[0] = *vn;
    if (notification_ok(fn, "sceGxmEndScene") && fn) s->n[1] = *fn;
    /* the same word written again before the first value was seen: a wait for that one never ends */
    for (u32 id = s_done + 1u; id != s_now; id++)
        for (int k = 0; k < 2; k++)
            for (int j = 0; j < 2; j++)
                if (s->n[k].address && scene_of(id)->n[j].address == s->n[k].address)
                    GXC_FAULT(SYNC, 11, "notification %u is used again while the scene before it is in flight", (u32)(s->n[k].address - s_notify));
    c->in_scene = 0;
    s_now++;
    gxc_draw_none();
    const u32 n = s_now - 1u - s_done;
    if (n > gxc_st.in_flight_peak) gxc_st.in_flight_peak = n;
    keep_up();
    return 0;
}

int sceGxmPadHeartbeat(const SceGxmColorSurface *s, SceGxmSyncObject *sync) {
    if (!s || !sync || !sync->live) {
        GXC_FAULT(BAD_VALUE, 44, "sceGxmPadHeartbeat without surface or sync object");
        return SCE_GXM_ERROR_INVALID_POINTER;
    }
    return 0;
}

int sceGxmTransferDownscale(SceGxmTransferFormat sf, const void *src, unsigned int sx, unsigned int sy, unsigned int sw, unsigned int sh, int ss,
                            SceGxmTransferFormat df, void *dst, unsigned int dx, unsigned int dy, int ds, SceGxmSyncObject *sync, unsigned int flags,
                            const SceGxmNotification *n) {
    (void)sf, (void)df, (void)sx, (void)sync, (void)flags, (void)dx;
    if (s_ctx.in_scene) GXC_FAULT(SCENE_ORDER, 12, "a transfer inside a scene");
    u32 room;
    if (!gxc_resolve(src, (u32)ss * (sy + sh), "transfer source", &room) ||
        !gxc_resolve(dst, (u32)ds * (dy + sh / 2u), "transfer destination", &room))
        return SCE_GXM_ERROR_INVALID_POINTER;
    if (sw > 1024u || sh > 1024u || (sw & 1u) || (sh & 1u)) {
        GXC_FAULT(BAD_VALUE, 45, "sceGxmTransferDownscale: %ux%u", sw, sh);
        return SCE_GXM_ERROR_INVALID_VALUE;
    }
    if (n && notification_ok(n, "sceGxmTransferDownscale")) *n->address = n->value;
    return 0;
}
int sceGxmTransferCopy(uint32_t w, uint32_t h, uint32_t ckv, uint32_t ckm, SceGxmTransferColorKeyMode cm, SceGxmTransferFormat sf, SceGxmTransferType st, const void *src,
                       uint32_t sx, uint32_t sy, int32_t ss, SceGxmTransferFormat df, SceGxmTransferType dt, void *dst, uint32_t dx, uint32_t dy, int32_t ds,
                       SceGxmSyncObject *sync, uint32_t flags, const SceGxmNotification *n) {
    (void)ckv, (void)ckm, (void)cm, (void)sf, (void)st, (void)sx, (void)df, (void)dt, (void)dx, (void)sync, (void)flags;
    if (s_ctx.in_scene) GXC_FAULT(SCENE_ORDER, 12, "a transfer inside a scene");
    u32 room;
    if (!gxc_resolve(src, (u32)ss * (sy + h), "transfer source", &room) || !gxc_resolve(dst, (u32)ds * (dy + h), "transfer destination", &room))
        return SCE_GXM_ERROR_INVALID_POINTER;
    if (w > 1024u || h > 1024u) {
        GXC_FAULT(BAD_VALUE, 45, "sceGxmTransferCopy: %ux%u", w, h);
        return SCE_GXM_ERROR_INVALID_VALUE;
    }
    if (n && notification_ok(n, "sceGxmTransferCopy")) *n->address = n->value;
    return 0;
}
int sceGxmTransferFinish(void) { return 0; }

/* ---- shader patcher ---------------------------------------------------------------------------------------------------------------- */

int sceGxmShaderPatcherCreate(const SceGxmShaderPatcherParams *p, SceGxmShaderPatcher **out) {
    if (!p || !p->hostAllocCallback || !p->hostFreeCallback) {
        GXC_FAULT(BAD_VALUE, 46, "sceGxmShaderPatcherCreate without host memory callbacks");
        return SCE_GXM_ERROR_INVALID_VALUE;
    }
    u32 room;
    if (p->bufferMem) gxc_resolve(p->bufferMem, p->bufferMemSize, "shader patcher buffer", &room);
    const struct { void *p; u8 kind; const char *what; } k_usse[2] = {{p->vertexUsseMem, 1, "vertex"}, {p->fragmentUsseMem, 2, "fragment"}};
    for (u32 i = 0; i < 2; i++) {
        const GxcBlock *b = gxc_block_of(k_usse[i].p);
        if (k_usse[i].p && (!b || b->usse != k_usse[i].kind))
            GXC_FAULT(UNMAPPED, 30u + i, "the shader patcher's %s code memory is not mapped for %s programs", k_usse[i].what, k_usse[i].what);
    }
    memset(&s_patcher, 0, sizeof s_patcher);
    s_patcher.live = 1;
    s_patcher.params = *p;
    *out = &s_patcher;
    return 0;
}

static void patcher_leaks(void) {
    u32 v = 0, f = 0, r = 0;
    const char *name[3] = {"", "", ""};
    for (struct SceGxmVertexProgram *p = s_patcher.vp; p; p = p->next)
        if (p->refs) v++, name[0] = p->gxp->name;
    for (struct SceGxmFragmentProgram *p = s_patcher.fp; p; p = p->next)
        if (p->refs) f++, name[1] = p->gxp->name;
    for (u32 i = 0; i < s_nreg; i++)
        if (s_reg[i].live) r++, name[2] = s_reg[i].gxp->name;
    if (v) GXC_FAULT(NEVER_RELEASED, 1, "%u vertex programs in the shader patcher (%s ...)", v, name[0]);
    if (f) GXC_FAULT(NEVER_RELEASED, 2, "%u fragment programs in the shader patcher (%s ...)", f, name[1]);
    if (r) GXC_FAULT(NEVER_RELEASED, 3, "%u programs registered with the shader patcher (%s ...)", r, name[2]);
}

static void patcher_free(void) {
    for (struct SceGxmVertexProgram *p = s_patcher.vp, *n; p; p = n) n = p->next, free(p);
    for (struct SceGxmFragmentProgram *p = s_patcher.fp, *n; p; p = n) n = p->next, free(p);
    memset(&s_patcher, 0, sizeof s_patcher);
    s_nreg = 0;
}

int sceGxmShaderPatcherDestroy(SceGxmShaderPatcher *sp) {
    if (!sp || !sp->live) return SCE_GXM_ERROR_INVALID_POINTER;
    patcher_leaks();
    patcher_free();
    s_ctx.vp = NULL, s_ctx.fp = NULL;
    return 0;
}

int sceGxmShaderPatcherRegisterProgram(SceGxmShaderPatcher *sp, const SceGxmProgram *gxp, SceGxmShaderPatcherId *id) {
    (void)sp;
    if (sceGxmProgramCheck(gxp) < 0) {
        GXC_FAULT(BAD_VALUE, 47, "sceGxmShaderPatcherRegisterProgram: not a program");
        return SCE_GXM_ERROR_INVALID_VALUE;
    }
    if (s_nreg == sizeof s_reg / sizeof *s_reg) return SCE_GXM_ERROR_OUT_OF_MEMORY;
    struct SceGxmRegisteredProgram *r = &s_reg[s_nreg++];
    r->gxp = gxp, r->refs = 0, r->live = 1;
    *id = r;
    return 0;
}
int sceGxmShaderPatcherUnregisterProgram(SceGxmShaderPatcher *sp, SceGxmShaderPatcherId id) {
    (void)sp;
    if (!id || !id->live) {
        GXC_FAULT(BAD_VALUE, 48, "sceGxmShaderPatcherUnregisterProgram: not registered");
        return SCE_GXM_ERROR_INVALID_VALUE;
    }
    if (id->refs) {
        GXC_FAULT(PROGRAM_RELEASED, 1, "%s is unregistered while %u programs made of it exist", id->gxp->name, id->refs);
        return SCE_GXM_ERROR_PROGRAM_IN_USE;
    }
    id->live = 0;
    return 0;
}

static const u8 k_elem[] = {1, 1, 2, 2, 1, 1, 2, 2, 2, 4, 4};

/* formats that make sense for our attribute names (shader_abi.h) */
static int format_fits(const char *name, u32 fmt) {
    static const struct { const char *name; u32 formats; } k[] = {
#define F(x) (1u << SCE_GXM_ATTRIBUTE_FORMAT_##x)
        {"aPos", F(S16) | F(F32)}, {"aNormal", F(S8N) | F(F32) | F(S16N)}, {"aUV", F(F16) | F(F32)}, {"aColor", F(U8N)},
        {"aAdd", F(U8N)}, {"aTangent", F(S8N)}, {"aBones", F(U8)}, {"aWeights", F(U8N)}, {"aSun", F(U8N)}, {"iPos", F(F32)},
        {"iColor", F(U8N)}, {"iRot", F(S16N)}, {"iUV", F(U16N)}};
#undef F
    if (name[0] == 'i' && name[1] == 'D') return fmt == SCE_GXM_ATTRIBUTE_FORMAT_F32;
    for (u32 i = 0; i < sizeof k / sizeof *k; i++)
        if (!strcmp(k[i].name, name)) return (k[i].formats >> fmt) & 1u;
    return 1;
}

static void vertex_program_check(struct SceGxmVertexProgram *p, const SceGxmVertexAttribute *va, u32 n, const SceGxmVertexStream *vs, u32 ns) {
    const SceGxmProgram *g = p->gxp;
    p->pos = p->bones = p->weights = -1;
    for (u32 i = 0; i < g->nparams; i++) {
        const SceGxmProgramParameter *q = &g->param[i];
        if (q->category != SCE_GXM_PARAMETER_CATEGORY_ATTRIBUTE) continue;
        u32 k = 0;
        while (k < n && va[k].regIndex != q->resource) k++;
        if (k == n) {
            GXC_FAULT(VERTEX_FORMAT, 0x100u + q->resource, "%s reads %s, the vertex layout has none", g->name, q->name);
            continue;
        }
        const SceGxmVertexAttribute *a = &va[k];
        const u32 elem = a->format < sizeof k_elem ? k_elem[a->format] : 0, bytes = elem * a->componentCount;
        if (!elem || !a->componentCount || a->componentCount > 4u || a->streamIndex >= ns) {
            GXC_FAULT(VERTEX_FORMAT, 0x200u + q->resource, "%s: format %u x%u in stream %u", q->name, a->format, a->componentCount, a->streamIndex);
            continue;
        }
        const u32 stride = vs[a->streamIndex].stride;
        if (a->offset + bytes > stride)
            GXC_FAULT(VERTEX_FORMAT, 0x300u + q->resource, "%s ends at byte %u of a vertex of %u", q->name, a->offset + bytes, stride);
        if (a->offset % elem || stride % elem)
            GXC_FAULT(MISALIGNED, 0x300u + q->resource, "%s at byte %u of a vertex of %u, its parts have %u bytes", q->name, a->offset, stride, elem);
        if (!format_fits(q->name, a->format))
            GXC_FAULT(VERTEX_FORMAT, 0x400u + q->resource, "%s cannot be read from format %u", q->name, a->format);
        GxcAttr *d = &p->attr[p->nattr];
        d->stream = (u8)a->streamIndex, d->format = a->format, d->comps = a->componentCount, d->elem = (u8)elem, d->offset = a->offset;
        if (!strcmp(q->name, "aPos")) p->pos = (s8)p->nattr;
        else if (!strcmp(q->name, "aBones")) p->bones = (s8)p->nattr;
        else if (!strcmp(q->name, "aWeights") && a->streamIndex == 0) p->weights = (s8)p->nattr;
        else if (q->name[0] == 'i' && q->name[1] == 'D') p->inst_rows++;
        p->nattr++;
        const u32 src = vs[a->streamIndex].indexSource;
        if (src == SCE_GXM_INDEX_SOURCE_INSTANCE_16BIT || src == SCE_GXM_INDEX_SOURCE_INSTANCE_32BIT) p->stream_inst |= (u8)(1u << a->streamIndex);
        else p->stream_index |= (u8)(1u << a->streamIndex);
        if (a->format == SCE_GXM_ATTRIBUTE_FORMAT_F32 || a->format == SCE_GXM_ATTRIBUTE_FORMAT_F16) p->float_stream |= (u8)(1u << a->streamIndex);
        if (a->offset + bytes > p->end[a->streamIndex]) p->end[a->streamIndex] = (u16)(a->offset + bytes);
    }
    for (u32 i = 0; i < ns; i++) p->stride[i] = vs[i].stride;
    p->nstream = (u8)ns;
    p->layout = (u32)gxc_hash(p->attr, sizeof p->attr) ^ (u32)gxc_hash(p->stride, sizeof p->stride) * 3u;
}

int sceGxmShaderPatcherCreateVertexProgram(SceGxmShaderPatcher *sp, SceGxmShaderPatcherId id, const SceGxmVertexAttribute *va, unsigned int n,
                                           const SceGxmVertexStream *vs, unsigned int ns, SceGxmVertexProgram **out) {
    if (!id || !id->live || id->gxp->fragment || n > SCE_GXM_MAX_VERTEX_ATTRIBUTES || !ns || ns > 4u) {
        GXC_FAULT(BAD_VALUE, 49, "sceGxmShaderPatcherCreateVertexProgram: program, %u attributes, %u streams", n, ns);
        return SCE_GXM_ERROR_INVALID_VALUE;
    }
    SceGxmVertexAttribute ra[SCE_GXM_MAX_VERTEX_ATTRIBUTES];
    SceGxmVertexStream rs[4];
    memset(ra, 0, sizeof ra), memset(rs, 0, sizeof rs);
    memcpy(ra, va, n * sizeof *va), memcpy(rs, vs, ns * sizeof *vs);
    for (struct SceGxmVertexProgram *p = sp->vp; p; p = p->next)
        if (p->refs && p->id == id && !memcmp(p->raw, ra, sizeof ra) && !memcmp(p->raw_stream, rs, sizeof rs)) {
            p->refs++;
            *out = p;
            return 0;
        }
    struct SceGxmVertexProgram *p = (struct SceGxmVertexProgram *)calloc(1, sizeof *p);
    if (!p) return SCE_GXM_ERROR_OUT_OF_MEMORY;
    p->gxp = id->gxp, p->id = id, p->refs = 1;
    memcpy(p->raw, ra, sizeof ra), memcpy(p->raw_stream, rs, sizeof rs);
    gxc_draw.vgxp = p->gxp, gxc_draw.fgxp = NULL;
    gxc_draw.mesh = NULL, gxc_draw.mesh_id = 0, gxc_draw.submesh = gxc_draw.material = -1;
    vertex_program_check(p, va, n, vs, ns);
    id->refs++;
    p->next = sp->vp, sp->vp = p;
    *out = p;
    return 0;
}

int sceGxmShaderPatcherCreateFragmentProgram(SceGxmShaderPatcher *sp, SceGxmShaderPatcherId id, SceGxmOutputRegisterFormat fmt,
                                             SceGxmMultisampleMode msaa, const SceGxmBlendInfo *blend, const SceGxmProgram *vertex,
                                             SceGxmFragmentProgram **out) {
    if (!id || !id->live || !id->gxp->fragment) {
        GXC_FAULT(BAD_VALUE, 50, "sceGxmShaderPatcherCreateFragmentProgram: not a registered fragment program");
        return SCE_GXM_ERROR_INVALID_VALUE;
    }
    SceGxmBlendInfo b;
    memset(&b, 0, sizeof b);
    if (blend) b = *blend;
    for (struct SceGxmFragmentProgram *p = sp->fp; p; p = p->next)
        if (p->refs && p->id == id && p->vertex == vertex && p->format == fmt && p->msaa == msaa && p->has_blend == (blend != NULL) &&
            !memcmp(&p->blend, &b, sizeof b)) {
            p->refs++;
            *out = p;
            return 0;
        }
    struct SceGxmFragmentProgram *p = (struct SceGxmFragmentProgram *)calloc(1, sizeof *p);
    if (!p) return SCE_GXM_ERROR_OUT_OF_MEMORY;
    p->gxp = id->gxp, p->id = id, p->refs = 1, p->vertex = vertex, p->format = fmt, p->msaa = msaa, p->blend = b, p->has_blend = blend != NULL;
    p->writes_colour = 1;
    if (blend) {
        const int keeps = b.colorFunc == SCE_GXM_BLEND_FUNC_ADD && b.colorSrc == SCE_GXM_BLEND_FACTOR_ZERO && b.colorDst == SCE_GXM_BLEND_FACTOR_ONE &&
                          b.alphaFunc == SCE_GXM_BLEND_FUNC_ADD && b.alphaSrc == SCE_GXM_BLEND_FACTOR_ZERO && b.alphaDst == SCE_GXM_BLEND_FACTOR_ONE;
        if (b.colorMask == SCE_GXM_COLOR_MASK_NONE || keeps) p->writes_colour = 0;
    }
    gxc_draw.vgxp = vertex, gxc_draw.fgxp = p->gxp;
    gxc_draw.mesh = NULL, gxc_draw.mesh_id = 0, gxc_draw.submesh = gxc_draw.material = -1;
    const u32 miss = vertex ? p->gxp->varyings & ~vertex->varyings : 0;
    if (miss) GXC_FAULT(PROGRAM_PAIR, 0, "%s reads %s, %s does not write it", p->gxp->name, gxc_varying_name((u32)__builtin_ctz(miss)), vertex->name);
    id->refs++;
    p->next = sp->fp, sp->fp = p;
    *out = p;
    return 0;
}

int sceGxmShaderPatcherReleaseVertexProgram(SceGxmShaderPatcher *sp, SceGxmVertexProgram *p) {
    (void)sp;
    if (!p || !p->refs) {
        GXC_FAULT(PROGRAM_RELEASED, 2, "a vertex program is released twice");
        return SCE_GXM_ERROR_INVALID_POINTER;
    }
    if (--p->refs) return 0;
    if (p->last_scene && !gxc_scene_reached(s_done, p->last_scene))
        GXC_FAULT(FREED_IN_USE, 20, "vertex program %s is released while a scene in flight uses it", p->gxp->name);
    p->id->refs--;
    return 0;
}
int sceGxmShaderPatcherReleaseFragmentProgram(SceGxmShaderPatcher *sp, SceGxmFragmentProgram *p) {
    (void)sp;
    if (!p || !p->refs) {
        GXC_FAULT(PROGRAM_RELEASED, 3, "a fragment program is released twice");
        return SCE_GXM_ERROR_INVALID_POINTER;
    }
    if (--p->refs) return 0;
    if (p->last_scene && !gxc_scene_reached(s_done, p->last_scene))
        GXC_FAULT(FREED_IN_USE, 21, "fragment program %s is released while a scene in flight uses it", p->gxp->name);
    p->id->refs--;
    return 0;
}
unsigned int sceGxmShaderPatcherGetVertexUsseMemAllocated(const SceGxmShaderPatcher *sp) { (void)sp; return 0; }
unsigned int sceGxmShaderPatcherGetFragmentUsseMemAllocated(const SceGxmShaderPatcher *sp) { (void)sp; return 0; }

/* ---- what a draw uses ------------------------------------------------------------------------------------------------------------------- */

void sceGxmSetVertexProgram(SceGxmContext *c, const SceGxmVertexProgram *p) {
    c->vp = p;
    c->def[0] = NULL; /* the reserved buffer belongs to the program */
}
void sceGxmSetFragmentProgram(SceGxmContext *c, const SceGxmFragmentProgram *p) {
    c->fp = p;
    c->def[1] = NULL;
}

static int reserve(SceGxmContext *c, u32 stage, const SceGxmProgram *g, void **out) {
    *out = NULL;
    if (!c->in_scene) {
        GXC_FAULT(SCENE_ORDER, 13, "a default uniform buffer is reserved outside a scene");
        return SCE_GXM_ERROR_NOT_WITHIN_SCENE;
    }
    if (!g) {
        GXC_FAULT(PROGRAM_UNSET, 1u + stage, "a default uniform buffer is reserved before the program is set");
        return SCE_GXM_ERROR_NULL_PROGRAM;
    }
    if (!g->default_words) return SCE_GXM_ERROR_INVALID_VALUE;
    u32 *p = (u32 *)ring_take(stage, g->default_words * 4u);
    if (!p) return SCE_GXM_ERROR_RESERVE_FAILED;
    for (u32 i = 0; i < g->default_words; i++) p[i] = GXC_POISON;
    c->def[stage] = p;
    c->def_checked[stage] = 0;
    *out = p;
    return 0;
}
int sceGxmReserveVertexDefaultUniformBuffer(SceGxmContext *c, void **out) { return reserve(c, 0, c->vp ? c->vp->gxp : NULL, out); }
int sceGxmReserveFragmentDefaultUniformBuffer(SceGxmContext *c, void **out) { return reserve(c, 1, c->fp ? c->fp->gxp : NULL, out); }

static int bad_index(const char *what, u32 i, u32 n) {
    if (i < n) return 0;
    GXC_FAULT(BAD_VALUE, gxc_hash(what, (u32)strlen(what)), "%s: number %u, there are %u", what, i, n);
    return 1;
}
int sceGxmSetVertexStream(SceGxmContext *c, unsigned int i, const void *p) {
    if (bad_index("sceGxmSetVertexStream", i, 4)) return SCE_GXM_ERROR_INVALID_VALUE;
    c->stream[i] = p;
    return 0;
}
static int set_texture(SceGxmContext *c, u32 stage, u32 i, const SceGxmTexture *t) {
    if (bad_index(stage ? "sceGxmSetFragmentTexture" : "sceGxmSetVertexTexture", i, SCE_GXM_MAX_TEXTURE_UNITS)) return SCE_GXM_ERROR_INVALID_VALUE;
    if (!t) {
        GXC_FAULT(BAD_VALUE, 51, "texture unit %u is set to NULL", i);
        return SCE_GXM_ERROR_INVALID_POINTER;
    }
    /* looked at when a draw reads it, so the report can name the draw; whose memory it is now is noted at once */
    GxcTexture *e = &c->tex[stage][i];
    memcpy(e->key, t, sizeof e->key);
    e->mem = gxc_find_alloc(gxc_cpu_address((u32)t->data_addr << 2));
    e->gen = e->mem ? e->mem->gen : 0;
    e->set = 1, e->checked = 0;
    c->tex_serial[stage]++;
    return 0;
}
int sceGxmSetVertexTexture(SceGxmContext *c, unsigned int i, const SceGxmTexture *t) { return set_texture(c, 0, i, t); }
int sceGxmSetFragmentTexture(SceGxmContext *c, unsigned int i, const SceGxmTexture *t) { return set_texture(c, 1, i, t); }
int sceGxmSetVertexUniformBuffer(SceGxmContext *c, unsigned int i, const void *p) {
    if (bad_index("sceGxmSetVertexUniformBuffer", i, SCE_GXM_MAX_UNIFORM_BUFFERS)) return SCE_GXM_ERROR_INVALID_VALUE;
    c->ub[0][i] = p;
    return 0;
}
int sceGxmSetFragmentUniformBuffer(SceGxmContext *c, unsigned int i, const void *p) {
    if (bad_index("sceGxmSetFragmentUniformBuffer", i, SCE_GXM_MAX_UNIFORM_BUFFERS)) return SCE_GXM_ERROR_INVALID_VALUE;
    c->ub[1][i] = p;
    return 0;
}

/* Nothing is drawn here, so nothing would ever be seen: the renderer goes without the visibility test. */
int sceGxmSetVisibilityBuffer(SceGxmContext *c, void *base, unsigned int stride) { (void)c, (void)base, (void)stride; return SCE_GXM_ERROR_UNSUPPORTED; }
void sceGxmSetFrontVisibilityTestIndex(SceGxmContext *c, unsigned int i) { (void)c, (void)i; }
void sceGxmSetFrontVisibilityTestOp(SceGxmContext *c, SceGxmVisibilityTestOp op) { (void)c, (void)op; }
void sceGxmSetFrontVisibilityTestEnable(SceGxmContext *c, SceGxmVisibilityTestMode on) { (void)c, (void)on; }
void sceGxmSetFrontDepthFunc(SceGxmContext *c, SceGxmDepthFunc f) { c->depth_func = (u8)((u32)f >> 22), c->set |= GXC_ST_DEPTH_FUNC; }
void sceGxmSetBackDepthFunc(SceGxmContext *c, SceGxmDepthFunc f) { c->back_depth_func = (u8)((u32)f >> 22), c->set |= GXC_ST_BACK_FUNC; }
void sceGxmSetFrontDepthWriteEnable(SceGxmContext *c, SceGxmDepthWriteMode m) {
    c->depth_write = m == SCE_GXM_DEPTH_WRITE_ENABLED, c->set |= GXC_ST_DEPTH_WRITE;
}
void sceGxmSetBackDepthWriteEnable(SceGxmContext *c, SceGxmDepthWriteMode m) {
    c->back_depth_write = m == SCE_GXM_DEPTH_WRITE_ENABLED, c->set |= GXC_ST_BACK_WRITE;
}
void sceGxmSetFrontFragmentProgramEnable(SceGxmContext *c, SceGxmFragmentProgramMode m) { c->front_frag = m == SCE_GXM_FRAGMENT_PROGRAM_ENABLED; }
void sceGxmSetBackFragmentProgramEnable(SceGxmContext *c, SceGxmFragmentProgramMode m) { c->back_frag = m == SCE_GXM_FRAGMENT_PROGRAM_ENABLED; }
void sceGxmSetFrontStencilRef(SceGxmContext *c, unsigned int r) { c->stencil.ref = (u8)r; }
void sceGxmSetBackStencilRef(SceGxmContext *c, unsigned int r) { c->back_stencil.ref = (u8)r; }
void sceGxmSetFrontStencilFunc(SceGxmContext *c, SceGxmStencilFunc f, SceGxmStencilOp a, SceGxmStencilOp b, SceGxmStencilOp d, unsigned char r,
                               unsigned char w) {
    c->stencil.func = (u8)((u32)f >> 25), c->stencil.sfail = (u8)a, c->stencil.zfail = (u8)b, c->stencil.pass = (u8)d, c->stencil.read = r;
    c->stencil.write = w;
}
void sceGxmSetBackStencilFunc(SceGxmContext *c, SceGxmStencilFunc f, SceGxmStencilOp a, SceGxmStencilOp b, SceGxmStencilOp d, unsigned char r,
                              unsigned char w) {
    c->back_stencil.func = (u8)((u32)f >> 25), c->back_stencil.sfail = (u8)a, c->back_stencil.zfail = (u8)b, c->back_stencil.pass = (u8)d;
    c->back_stencil.read = r, c->back_stencil.write = w;
    c->set |= GXC_ST_BACK_STENCIL;
}
void sceGxmSetFrontDepthBias(SceGxmContext *c, int factor, int units) {
    (void)c;
    if (factor < -16 || factor > 15 || units < -16 || units > 15) GXC_FAULT(BAD_VALUE, 52, "a depth bias of %d, %d (-16 to 15)", factor, units);
}
void sceGxmSetTwoSidedEnable(SceGxmContext *c, SceGxmTwoSidedMode m) { c->two_sided = m == SCE_GXM_TWO_SIDED_ENABLED; }
void sceGxmSetCullMode(SceGxmContext *c, SceGxmCullMode m) { c->cull = (u8)m, c->set |= GXC_ST_CULL; }
void sceGxmSetViewport(SceGxmContext *c, float xo, float xs, float yo, float ys, float zo, float zs) {
    const float v[6] = {xo, yo, zo, xs, ys, zs};
    memcpy(c->vp_off, v, sizeof c->vp_off);
    memcpy(c->vp_scale, v + 3, sizeof c->vp_scale);
    c->set |= GXC_ST_VIEWPORT;
    for (u32 i = 0; i < 6; i++)
        if (!(v[i] > -1e6f && v[i] < 1e6f)) {
            GXC_FAULT(BAD_VALUE, 53, "a viewport of %g+%g, %g+%g, %g+%g", (double)xo, (double)xs, (double)yo, (double)ys, (double)zo, (double)zs);
            break;
        }
}
void sceGxmSetRegionClip(SceGxmContext *c, SceGxmRegionClipMode m, unsigned int x0, unsigned int y0, unsigned int x1, unsigned int y1) {
    c->clip_mode = (u8)((u32)m >> 30);
    c->clip[0] = x0, c->clip[1] = y0, c->clip[2] = x1, c->clip[3] = y1;
    if (x1 < x0 || y1 < y0) GXC_FAULT(BAD_VALUE, 54, "a region clip from %u,%u to %u,%u", x0, y0, x1, y1);
}

static int draw(SceGxmContext *c, SceGxmPrimitiveType prim, SceGxmIndexFormat f, const void *ib, u32 count, u32 wrap) {
    if (!c->in_scene) {
        GXC_FAULT(SCENE_ORDER, 14, "a draw outside a scene");
        return SCE_GXM_ERROR_NOT_WITHIN_SCENE;
    }
    if (!c->vp || !c->fp) {
        gxc_draw.vgxp = c->vp ? c->vp->gxp : NULL, gxc_draw.fgxp = c->fp ? c->fp->gxp : NULL;
        GXC_FAULT(PROGRAM_UNSET, 0, "a draw before this scene set its %s program", c->vp ? "fragment" : "vertex");
        return SCE_GXM_ERROR_NULL_PROGRAM;
    }
    const int got = enter();
    ring_take(2, 64); /* what a draw puts into the command ring is not documented: a guess that keeps the order of size */
    gxc_check_draw(c, prim, f, ib, count, wrap);
    leave(got);
    return (c->vp->gxp->default_words && !c->def[0]) || (c->fp->gxp->default_words && !c->def[1]) ? SCE_GXM_ERROR_UNIFORM_BUFFER_NOT_RESERVED : 0;
}
int sceGxmDraw(SceGxmContext *c, SceGxmPrimitiveType prim, SceGxmIndexFormat f, const void *ib, unsigned int n) { return draw(c, prim, f, ib, n, 0); }
int sceGxmDrawInstanced(SceGxmContext *c, SceGxmPrimitiveType prim, SceGxmIndexFormat f, const void *ib, unsigned int n, unsigned int wrap) {
    if (!wrap || n % wrap) {
        GXC_FAULT(INDEX_COUNT, 1, "%u indices are no whole number of instances of %u", n, wrap);
        return SCE_GXM_ERROR_INVALID_INDEX_COUNT;
    }
    return draw(c, prim, f, ib, n, wrap);
}

/* ---- textures ----------------------------------------------------------------------------------------------------------------------------- */

static int log2_of(u32 v) { return 31 - __builtin_clz(v); }

static int texture_init(SceGxmTexture *t, const void *data, SceGxmTextureFormat f, u32 w, u32 h, u32 mips, SceGxmTextureType type) {
    static const char *const k_name[8] = {"swizzled", "?", "cube", "linear", "tiled", "arbitrary", "strided", "arbitrary cube"};
    const char *name = k_name[(u32)type >> 29];
    const int pot = type == SCE_GXM_TEXTURE_SWIZZLED || type == SCE_GXM_TEXTURE_CUBE;
    if (!t) return SCE_GXM_ERROR_INVALID_POINTER;
    memset(t, 0, sizeof *t);
    if (!w || !h || w > 4096u || h > 4096u || (pot && ((w & (w - 1u)) || (h & (h - 1u)))) || (type == SCE_GXM_TEXTURE_CUBE && w != h)) {
        GXC_FAULT(TEXTURE_BAD, 1, "a %s texture of %ux%u", name, w, h);
        return SCE_GXM_ERROR_INVALID_VALUE;
    }
    if (mips > 13u || mips > (u32)log2_of(w > h ? w : h) + 1u) {
        GXC_FAULT(TEXTURE_BAD, 2, "a %s texture of %ux%u with %u mips", name, w, h, mips);
        return SCE_GXM_ERROR_INVALID_VALUE;
    }
    u32 block;
    if (!gxc_format_bits(f, &block)) {
        GXC_FAULT(TEXTURE_BAD, 3, "a texture of format %08x", (unsigned)f);
        return SCE_GXM_ERROR_UNSUPPORTED;
    }
    if ((uintptr_t)data & (SCE_GXM_TEXTURE_ALIGNMENT - 1u)) {
        GXC_FAULT(MISALIGNED, 30, "a texture at %p", data);
        return SCE_GXM_ERROR_INVALID_ALIGNMENT;
    }
    const u32 gpu = gxc_gpu_address(data);
    if (!gpu) GXC_FAULT(UNMAPPED, 32, "a %s texture of %ux%u at %p, which is not GPU memory", name, w, h, data);
    t->generic.unk0 = 1; /* not strided */
    t->generic.mag_filter = SCE_GXM_TEXTURE_FILTER_POINT;
    t->generic.mip_count = (mips ? mips - 1u : (u32)log2_of(w > h ? w : h)) & 15u;
    t->generic.lod_bias = 31;
    t->generic.uaddr_mode = t->generic.vaddr_mode = type == SCE_GXM_TEXTURE_CUBE ? SCE_GXM_TEXTURE_ADDR_CLAMP : SCE_GXM_TEXTURE_ADDR_REPEAT;
    t->generic.format0 = ((u32)f >> 31) & 1u;
    if (pot) {
        t->swizzled_cube.width_pot = (u32)log2_of(w);
        t->swizzled_cube.height_pot = (u32)log2_of(h);
        t->swizzled_cube.base_format = ((u32)f >> 24) & 31u;
        t->swizzled_cube.type = (u32)type >> 29;
    } else {
        t->generic2.width = w - 1u;
        t->generic2.height = h - 1u;
        t->generic2.base_format = ((u32)f >> 24) & 31u;
        t->generic2.type = (u32)type >> 29;
    }
    t->data_addr = gpu >> 2;
    t->swizzle_format = ((u32)f >> 12) & 7u;
    return 0;
}
int sceGxmTextureInitSwizzled(SceGxmTexture *t, const void *d, SceGxmTextureFormat f, unsigned int w, unsigned int h, unsigned int m) {
    return texture_init(t, d, f, w, h, m, SCE_GXM_TEXTURE_SWIZZLED);
}
int sceGxmTextureInitLinear(SceGxmTexture *t, const void *d, SceGxmTextureFormat f, unsigned int w, unsigned int h, unsigned int m) {
    return texture_init(t, d, f, w, h, m, SCE_GXM_TEXTURE_LINEAR);
}
int sceGxmTextureInitTiled(SceGxmTexture *t, const void *d, SceGxmTextureFormat f, unsigned int w, unsigned int h, unsigned int m) {
    return texture_init(t, d, f, w, h, m, SCE_GXM_TEXTURE_TILED);
}
int sceGxmTextureInitCube(SceGxmTexture *t, const void *d, SceGxmTextureFormat f, unsigned int w, unsigned int h, unsigned int m) {
    return texture_init(t, d, f, w, h, m, SCE_GXM_TEXTURE_CUBE);
}
static int texture_value(int bad, const char *what, u32 v) {
    if (!bad) return 0;
    GXC_FAULT(BAD_VALUE, gxc_hash(what, (u32)strlen(what)), "%s(%u)", what, v);
    return SCE_GXM_ERROR_INVALID_VALUE;
}
int sceGxmTextureSetMinFilter(SceGxmTexture *t, SceGxmTextureFilter v) {
    t->generic.min_filter = v & 3u;
    return texture_value((u32)v > 3u, "sceGxmTextureSetMinFilter", v);
}
int sceGxmTextureSetMagFilter(SceGxmTexture *t, SceGxmTextureFilter v) {
    t->generic.mag_filter = v & 3u;
    return texture_value((u32)v > 1u, "sceGxmTextureSetMagFilter", v);
}
int sceGxmTextureSetMipFilter(SceGxmTexture *t, SceGxmTextureMipFilter v) {
    t->generic.mip_filter = v == SCE_GXM_TEXTURE_MIP_FILTER_ENABLED;
    return texture_value(v != SCE_GXM_TEXTURE_MIP_FILTER_ENABLED && v != SCE_GXM_TEXTURE_MIP_FILTER_DISABLED, "sceGxmTextureSetMipFilter", v);
}
int sceGxmTextureSetUAddrMode(SceGxmTexture *t, SceGxmTextureAddrMode v) {
    t->generic.uaddr_mode = v & 7u;
    return texture_value((u32)v > 7u, "sceGxmTextureSetUAddrMode", v);
}
int sceGxmTextureSetVAddrMode(SceGxmTexture *t, SceGxmTextureAddrMode v) {
    t->generic.vaddr_mode = v & 7u;
    return texture_value((u32)v > 7u, "sceGxmTextureSetVAddrMode", v);
}
int sceGxmTextureSetLodBias(SceGxmTexture *t, unsigned int v) {
    t->generic.lod_bias = v & 63u;
    return texture_value(v > 63u, "sceGxmTextureSetLodBias", v);
}
unsigned int sceGxmTextureGetLodBias(const SceGxmTexture *t) { return t->generic.lod_bias; }
SceGxmTextureType sceGxmTextureGetType(const SceGxmTexture *t) { return (SceGxmTextureType)((u32)t->generic2.type << 29); }
static int texture_pot(const SceGxmTexture *t) { return sceGxmTextureGetType(t) == SCE_GXM_TEXTURE_SWIZZLED || sceGxmTextureGetType(t) == SCE_GXM_TEXTURE_CUBE; }
unsigned int sceGxmTextureGetWidth(const SceGxmTexture *t) { return texture_pot(t) ? 1u << t->swizzled_cube.width_pot : t->generic2.width + 1u; }
unsigned int sceGxmTextureGetHeight(const SceGxmTexture *t) { return texture_pot(t) ? 1u << t->swizzled_cube.height_pot : t->generic2.height + 1u; }
SceGxmTextureFormat sceGxmTextureGetFormat(const SceGxmTexture *t) {
    return (SceGxmTextureFormat)((u32)t->generic.format0 << 31 | (u32)t->generic2.base_format << 24 | (u32)t->swizzle_format << 12);
}
void *sceGxmTextureGetData(const SceGxmTexture *t) { return gxc_cpu_address((u32)t->data_addr << 2); }
int sceGxmTextureSetMipmapCount(SceGxmTexture *t, unsigned int v) {
    t->generic.mip_count = (v - 1u) & 15u;
    return texture_value(!v || v > 13u, "sceGxmTextureSetMipmapCount", v);
}

/* ---- start and end --------------------------------------------------------------------------------------------------------------------------- */

void gxc_gxm_reset(void) {
    for (u32 i = 0; i < SCENES; i++) free(s_scene[i].ref);
    memset(s_scene, 0, sizeof s_scene);
    memset(s_seen, 0, sizeof s_seen);
    memset(s_ring, 0, sizeof s_ring);
    memset(s_rt, 0, sizeof s_rt);
    memset(s_sync, 0, sizeof s_sync);
    memset(s_notify, 0, sizeof s_notify);
    memset(&s_ctx, 0, sizeof s_ctx);
    memset(&s_params, 0, sizeof s_params);
    patcher_free();
    s_now = 1, s_done = s_waited = 0;
    s_nflip = 0;
    s_shown = s_queued = NULL;
    s_init = 0;
    atomic_store(&s_busy, 0);
}

void gxc_gxm_leaks(void) {
    u32 rt = 0, sync = 0;
    for (u32 i = 0; i < LIST; i++) rt += (u32)s_rt[i].live, sync += (u32)s_sync[i].live;
    if (rt) GXC_FAULT(NEVER_RELEASED, 4, "%u render targets", rt);
    if (sync) GXC_FAULT(NEVER_RELEASED, 5, "%u sync objects", sync);
    if (s_ctx.live) GXC_FAULT(NEVER_RELEASED, 6, "the context");
    if (s_patcher.live) {
        GXC_FAULT(NEVER_RELEASED, 7, "the shader patcher");
        patcher_leaks();
    }
}
