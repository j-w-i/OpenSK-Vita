/* gxmcheck (engine/gfx/gxmcheck): a sound program against the stand-in for SceGxm gives no report; then the same with one
 * thing wrong at a time, one case for every kind of fault, each of which must be found and nothing else reported. */
#include <psp2/gxm.h>
#include <psp2/kernel/sysmem.h>

#include <math.h>
#include <osk/mesh.h>
#include <osk/skin.h>
#include <string.h>

#include "core_check.h"
#include "gxc.h"
#include "shaders/embed_shaders.h"
#include "shaders/shader_abi.h"

#define W 128u
#define H 64u
#define VRING (64u << 10)

/* ---- a small renderer -------------------------------------------------------------------------------------------------- */

typedef struct Vert { s16 pos[4]; s8 nrm[4]; u16 uv[2]; u8 col[4]; } Vert; /* OSK_VF_STATIC */
typedef struct SkinVert { s16 pos[4]; s8 nrm[4]; u16 uv[2]; u8 col[4]; s8 tan[4]; u8 bone[4], weight[4]; } SkinVert;
typedef struct UiVert { f32 pos[2], uv[2]; u8 col[4]; } UiVert;

static struct {
    SceUID block[2], usse[2];
    u8 *cdram, *main;
    u32 cdram_at, main_at;
    SceGxmContext *ctx;
    SceGxmShaderPatcher *patcher;
    SceGxmRenderTarget *rt;
    SceGxmColorSurface colour[3], picture;
    SceGxmDepthStencilSurface depth;
    SceGxmSyncObject *sync[3];
    void *screen[3], *picture_mem, *frame_ub, *mat_ub, *vb, *ib, *ring, *vring;
    SceGxmTexture tex, cube;
    struct { const SceGxmProgram *g; SceGxmShaderPatcherId id; } reg[32];
    u32 nreg, frame, front, back;
    u8 host[SCE_GXM_MINIMUM_CONTEXT_HOST_MEM_SIZE];
} T;

static void shown(const void *data) { (void)data; }
static void *host_alloc(void *u, SceSize n) { (void)u; return malloc(n); }
static void host_free(void *u, void *p) { (void)u; free(p); }

static void *block_make(u32 k, const char *name, SceKernelMemBlockType type, u32 size) {
    void *p = NULL;
    T.block[k] = sceKernelAllocMemBlock(name, type, size, NULL);
    CHECK(T.block[k] >= 0 && sceKernelGetMemBlockBase(T.block[k], &p) >= 0);
    CHECK(sceGxmMapMemory(p, size, SCE_GXM_MEMORY_ATTRIB_RW) >= 0);
    return p;
}
static void *usse_make(u32 k, u32 size, int fragment, unsigned int *off) {
    void *p = NULL;
    T.usse[k] = sceKernelAllocMemBlock("usse", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, size, NULL);
    CHECK(T.usse[k] >= 0 && sceKernelGetMemBlockBase(T.usse[k], &p) >= 0);
    CHECK((fragment ? sceGxmMapFragmentUsseMemory(p, size, off) : sceGxmMapVertexUsseMemory(p, size, off)) >= 0);
    return p;
}

/* a piece of CDRAM / main memory, as the renderer's pools hand them out; a gap keeps neighbours apart */
static void *cdram(u32 size) {
    T.cdram_at = OSK_ALIGN_UP(T.cdram_at, 256u);
    void *p = T.cdram + T.cdram_at;
    T.cdram_at += size + 64u;
    gxc_note_alloc(p, size);
    return p;
}
static void *mainmem(u32 size) {
    T.main_at = OSK_ALIGN_UP(T.main_at, 256u);
    void *p = T.main + T.main_at;
    T.main_at += size + 64u;
    gxc_note_alloc(p, size);
    return p;
}

static void ones(f32 *v, u32 rows) {
    for (u32 i = 0; i < rows * 4u; i++) v[i] = 1.0f;
}

static void start(const GxcOptions *opt) {
    static const GxcOptions quiet = {.gpu_lag = -1, .quiet = 1};
    gxc_reset(opt ? opt : &quiet);
    memset(&T, 0, sizeof T);
    SceGxmInitializeParams ip = {0};
    ip.displayQueueMaxPendingCount = 2;
    ip.displayQueueCallback = shown;
    ip.displayQueueCallbackDataSize = 4;
    ip.parameterBufferSize = SCE_GXM_DEFAULT_PARAMETER_BUFFER_SIZE;
    if (sceGxmInitialize(&ip) < 0) return; /* the budget case */
    T.cdram = (u8 *)block_make(0, "test_cdram", SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, 4u << 20);
    T.main = (u8 *)block_make(1, "test_main", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, 2u << 20);
    unsigned int off[2];
    SceGxmContextParams cp = {0};
    cp.hostMem = T.host;
    cp.hostMemSize = sizeof T.host;
    cp.vdmRingBufferMem = mainmem(cp.vdmRingBufferMemSize = 32u << 10);
    cp.vertexRingBufferMem = T.vring = mainmem(cp.vertexRingBufferMemSize = VRING);
    cp.fragmentRingBufferMem = mainmem(cp.fragmentRingBufferMemSize = 16u << 10);
    CHECK(sceGxmCreateContext(&cp, &T.ctx) >= 0);
    SceGxmShaderPatcherParams pp = {0};
    pp.hostAllocCallback = host_alloc;
    pp.hostFreeCallback = host_free;
    pp.vertexUsseMem = usse_make(0, 65536, 0, &off[0]);
    pp.vertexUsseMemSize = 65536;
    pp.fragmentUsseMem = usse_make(1, 65536, 1, &off[1]);
    pp.fragmentUsseMemSize = 65536;
    CHECK(sceGxmShaderPatcherCreate(&pp, &T.patcher) >= 0);
    SceGxmRenderTargetParams rp = {0};
    rp.width = W, rp.height = H, rp.scenesPerFrame = 2, rp.driverMemBlock = -1;
    CHECK(sceGxmCreateRenderTarget(&rp, &T.rt) >= 0);
    for (u32 i = 0; i < 3; i++) {
        T.screen[i] = cdram(W * H * 4u);
        CHECK(sceGxmColorSurfaceInit(&T.colour[i], SCE_GXM_COLOR_FORMAT_A8B8G8R8, SCE_GXM_COLOR_SURFACE_LINEAR, SCE_GXM_COLOR_SURFACE_SCALE_NONE,
                                     SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, W, H, W, T.screen[i]) >= 0);
        CHECK(sceGxmSyncObjectCreate(&T.sync[i]) >= 0);
    }
    T.picture_mem = cdram(W * H * 4u);
    CHECK(sceGxmColorSurfaceInit(&T.picture, SCE_GXM_COLOR_FORMAT_A8B8G8R8, SCE_GXM_COLOR_SURFACE_LINEAR, SCE_GXM_COLOR_SURFACE_SCALE_NONE,
                                 SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, W, H, W, T.picture_mem) >= 0);
    CHECK(sceGxmDepthStencilSurfaceInit(&T.depth, SCE_GXM_DEPTH_STENCIL_FORMAT_S8D24, SCE_GXM_DEPTH_STENCIL_SURFACE_TILED, W, mainmem(W * H * 4u), NULL) >= 0);
    CHECK(sceGxmTextureInitSwizzled(&T.tex, cdram(11008), SCE_GXM_TEXTURE_FORMAT_UBC1_ABGR, 128, 128, 8) >= 0);
    CHECK(sceGxmTextureInitCube(&T.cube, cdram(6u * 2048u), SCE_GXM_TEXTURE_FORMAT_UBC1_ABGR, 32, 32, 6) >= 0);
    ones((f32 *)(T.frame_ub = mainmem(sizeof(OskShFrame))), OSK_F_COUNT);
    ones((f32 *)(T.mat_ub = mainmem(sizeof(OskShMaterial))), OSK_M_COUNT);
    T.ring = mainmem(3u * 4096u); /* the renderer's frame ring: a third for each frame */
    static const u16 k_ib[12] = {0, 1, 2, 2, 1, 3, 4, 5, 6, 6, 5, 7};
    memcpy(T.ib = cdram(sizeof k_ib), k_ib, sizeof k_ib);
    SkinVert *v = (SkinVert *)(T.vb = cdram(8u * sizeof(SkinVert)));
    memset(v, 0, 8u * sizeof *v);
    T.frame = 1, T.back = 1;
}

/* the frame's own scene; what is wrong is given in */
static SceGxmTexture *s_give_tex, *s_give_cube, *s_give_vertex_tex;
static void begin(unsigned flags) {
    if (T.frame > 3u) {
        SceGxmNotification n = {sceGxmGetNotificationRegion() + (T.frame - 3u) % 8u, T.frame - 3u};
        CHECK(sceGxmNotificationWait(&n) >= 0);
    }
    gxc_note_frame(T.frame);
    sceGxmBeginScene(T.ctx, flags, T.rt, NULL, NULL, T.sync[T.back], &T.colour[T.back], &T.depth);
}
static void state(void) {
    sceGxmSetViewport(T.ctx, W / 2, W / 2, H / 2, -(f32)H / 2, 0.0f, 1.0f);
    sceGxmSetCullMode(T.ctx, SCE_GXM_CULL_CW);
    sceGxmSetFrontDepthFunc(T.ctx, SCE_GXM_DEPTH_FUNC_LESS_EQUAL);
    sceGxmSetFrontDepthWriteEnable(T.ctx, SCE_GXM_DEPTH_WRITE_ENABLED);
}
static void end(void) {
    SceGxmNotification n = {sceGxmGetNotificationRegion() + T.frame % 8u, T.frame};
    sceGxmEndScene(T.ctx, NULL, &n);
    u32 data = 0;
    sceGxmDisplayQueueAddEntry(T.sync[T.front], T.sync[T.back], &data);
    T.front = T.back;
    T.back = (T.back + 1u) % 3u;
    T.frame++;
}
static void frames(u32 n) {
    while (n--) begin(0), end();
}

typedef struct Prog { SceGxmVertexProgram *v; SceGxmFragmentProgram *f; const SceGxmProgram *vg, *fg; } Prog;

static SceGxmShaderPatcherId registered(const SceGxmProgram *g) {
    for (u32 i = 0; i < T.nreg; i++)
        if (T.reg[i].g == g) return T.reg[i].id;
    CHECK(T.nreg < OSK_ARRAY_COUNT(T.reg) && sceGxmShaderPatcherRegisterProgram(T.patcher, g, &T.reg[T.nreg].id) >= 0);
    T.reg[T.nreg].g = g;
    return T.reg[T.nreg++].id;
}

static u32 s_forget; /* bit n: leave attribute n out */
static u32 s_stride_less;
static Prog program(const char *vs, const char *fs, const SceGxmBlendInfo *blend) {
    static const struct { const char *name; u8 offset, format, comps; } k_static[] = {
        {"aPos", 0, SCE_GXM_ATTRIBUTE_FORMAT_S16, 3}, {"aNormal", 8, SCE_GXM_ATTRIBUTE_FORMAT_S8N, 3}, {"aUV", 12, SCE_GXM_ATTRIBUTE_FORMAT_F16, 2},
        {"aColor", 16, SCE_GXM_ATTRIBUTE_FORMAT_U8N, 4}, {"aTangent", 20, SCE_GXM_ATTRIBUTE_FORMAT_S8N, 4},
        {"aBones", 24, SCE_GXM_ATTRIBUTE_FORMAT_U8, 4}, {"aWeights", 28, SCE_GXM_ATTRIBUTE_FORMAT_U8N, 4}};
    static const struct { const char *name; u8 offset, format, comps; } k_ui[] = {
        {"aPos", 0, SCE_GXM_ATTRIBUTE_FORMAT_F32, 2}, {"aUV", 8, SCE_GXM_ATTRIBUTE_FORMAT_F32, 2}, {"aColor", 16, SCE_GXM_ATTRIBUTE_FORMAT_U8N, 4}};
    Prog p;
    p.vg = (const SceGxmProgram *)osk_shader_blob(vs, NULL);
    p.fg = (const SceGxmProgram *)osk_shader_blob(fs, NULL);
    CHECK(p.vg && p.fg);
    const int ui = !strncmp(vs, "ui", 2);
    SceGxmVertexAttribute a[16];
    SceGxmVertexStream st[2] = {{ui ? sizeof(UiVert) : sizeof(SkinVert) - s_stride_less, SCE_GXM_INDEX_SOURCE_INDEX_16BIT},
                                {48, SCE_GXM_INDEX_SOURCE_INSTANCE_16BIT}};
    u32 n = 0, inst = 0;
    for (u32 i = 0; i < (ui ? OSK_ARRAY_COUNT(k_ui) : OSK_ARRAY_COUNT(k_static)); i++) {
        const SceGxmProgramParameter *q = sceGxmProgramFindParameterByName(p.vg, ui ? k_ui[i].name : k_static[i].name);
        if (!q || (s_forget >> i & 1u)) continue;
        a[n++] = (SceGxmVertexAttribute){0, ui ? k_ui[i].offset : k_static[i].offset, ui ? k_ui[i].format : k_static[i].format,
                                         ui ? k_ui[i].comps : k_static[i].comps, (u16)sceGxmProgramParameterGetResourceIndex(q)};
    }
    for (u32 r = 0; r < 3; r++) {
        const char name[4] = {'i', 'D', (char)('0' + r), 0};
        const SceGxmProgramParameter *q = sceGxmProgramFindParameterByName(p.vg, name);
        if (q) a[n++] = (SceGxmVertexAttribute){1, (u16)(r * 16u), SCE_GXM_ATTRIBUTE_FORMAT_F32, 4, (u16)sceGxmProgramParameterGetResourceIndex(q)}, inst = 1;
    }
    CHECK(sceGxmShaderPatcherCreateVertexProgram(T.patcher, registered(p.vg), a, n, st, 1u + inst, &p.v) >= 0);
    CHECK(sceGxmShaderPatcherCreateFragmentProgram(T.patcher, registered(p.fg), SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, SCE_GXM_MULTISAMPLE_NONE, blend,
                                                   p.vg, &p.f) >= 0);
    return p;
}

/* fills a program's part of the default uniform buffer: matrices are the identity, everything else is 1 */
static void fill(const SceGxmProgram *g, f32 *d) {
    for (u32 i = 0; i < sceGxmProgramGetDefaultUniformBufferSize(g) / 4u; i++) d[i] = 1.0f;
    static const char *const k_mat[] = {"uModel", "uBones"};
    for (u32 k = 0; k < 2; k++) {
        const SceGxmProgramParameter *q = sceGxmProgramFindParameterByName(g, k_mat[k]);
        for (u32 r = 0; q && r < sceGxmProgramParameterGetArraySize(q); r++)
            for (u32 c = 0; c < 4; c++) d[sceGxmProgramParameterGetResourceIndex(q) + r * 4u + c] = r % 3u == c ? 1.0f : 0.0f;
    }
}

/* everything the two programs read, set as it should be */
static f32 *s_vdef;
static void bind(const Prog *p) {
    sceGxmSetVertexProgram(T.ctx, p->v);
    sceGxmSetFragmentProgram(T.ctx, p->f);
    for (u32 s = 0; s < 2; s++) {
        const SceGxmProgram *g = s ? p->fg : p->vg;
        void *d = NULL;
        if (sceGxmProgramGetDefaultUniformBufferSize(g)) {
            if (s) sceGxmReserveFragmentDefaultUniformBuffer(T.ctx, &d);
            else sceGxmReserveVertexDefaultUniformBuffer(T.ctx, &d);
            if (d) fill(g, (f32 *)d);
            if (!s) s_vdef = (f32 *)d;
        }
        for (u32 i = 0; i < sceGxmProgramGetParameterCount(g); i++) {
            const SceGxmProgramParameter *q = sceGxmProgramGetParameter(g, i);
            const u32 at = sceGxmProgramParameterGetContainerIndex(q);
            if (sceGxmProgramParameterGetCategory(q) == SCE_GXM_PARAMETER_CATEGORY_SAMPLER) {
                const SceGxmTexture *t = sceGxmProgramParameterIsSamplerCube(q) ? (s_give_cube ? s_give_cube : &T.cube) : s_give_tex ? s_give_tex : &T.tex;
                if (s) sceGxmSetFragmentTexture(T.ctx, sceGxmProgramParameterGetResourceIndex(q), t);
                else sceGxmSetVertexTexture(T.ctx, sceGxmProgramParameterGetResourceIndex(q), s_give_vertex_tex ? s_give_vertex_tex : &T.tex);
            } else if (sceGxmProgramParameterGetCategory(q) == SCE_GXM_PARAMETER_CATEGORY_UNIFORM && at < 14u) {
                if (s) sceGxmSetFragmentUniformBuffer(T.ctx, at, at ? T.mat_ub : T.frame_ub);
                else sceGxmSetVertexUniformBuffer(T.ctx, at, at ? T.mat_ub : T.frame_ub);
            }
        }
    }
    sceGxmSetVertexStream(T.ctx, 0, T.vb);
}
static int draw(void) { return sceGxmDraw(T.ctx, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, T.ib, 6); }

/* a frame with one draw of these programs */
static Prog frame(const char *vs, const char *fs) {
    const Prog p = program(vs, fs, NULL);
    begin(0);
    state();
    bind(&p);
    draw();
    end();
    return p;
}

/* the smallest mesh payload: 4 vertices, a submesh of two triangles, one material */
static u8 *mesh_payload(u16 last_index) {
    const u32 so = 112, mo = 160, vo = 272, io = vo + 4u * sizeof(SkinVert), size = io + 12u;
    u8 *p = (u8 *)cdram(size);
    memset(p, 0, size);
    OskMeshHeader *h = (OskMeshHeader *)(void *)p;
    h->magic = OSK_MESH_MAGIC, h->version = OSK_MESH_VERSION, h->vertex_format = OSK_VF_SKINNED;
    h->vertex_count = 4, h->index_count = 6, h->submesh_count = 1, h->material_count = 1, h->vertex_stride = sizeof(SkinVert);
    h->submesh_offset = so, h->material_offset = mo, h->vertex_offset = vo, h->index_offset = io;
    OskSubmesh *s = (OskSubmesh *)(void *)(p + so);
    s->vertex_count = 4, s->index_count = 6;
    const u16 ib[6] = {0, 1, 2, 2, 1, last_index};
    memcpy(p + io, ib, sizeof ib);
    return p;
}

/* ---- the faults ----------------------------------------------------------------------------------------------------------- */

static void f_unmapped(void) {
    static u16 ib[6] = {0, 1, 2, 2, 1, 3};
    T.ib = ib;
    frame("ui_v", "ui_f");
}
static void f_misaligned(void) {
    T.frame_ub = (u8 *)mainmem(sizeof(OskShFrame) + 64u) + 4;
    ones((f32 *)T.frame_ub, OSK_F_COUNT);
    frame("ui_v", "ui_f");
}
static void f_freed(void) {
    gxc_note_free(T.vb);
    frame("ui_v", "ui_f");
}
static void f_past_end(void) {
    T.ib = (u8 *)T.ib + 14; /* 5 of the 12 indices are left */
    frame("ui_v", "ui_f");
}
static void f_stale_frame(void) {
    f32 *m = (f32 *)T.ring;
    gxc_note_frame_alloc(m, sizeof(OskShMaterial), T.frame);
    ones(m, OSK_M_COUNT);
    T.mat_ub = m;
    const Prog p = frame("shadow_v", "shadow_f");
    begin(0); /* the next frame draws with it again */
    gxc_note_frame_alloc((u8 *)T.ring + 4096, 64, T.frame);
    state(), bind(&p), draw();
    end();
}
static void f_overwritten(void) {
    frame("shadow_v", "shadow_f");
    ((f32 *)T.mat_ub)[1] = 2.0f;
    frames(4);
}
static void f_freed_in_use(void) {
    frame("ui_v", "ui_f");
    gxc_note_free(T.vb);
}
static void finish(void) {
    sceGxmDisplayQueueFinish();
    sceGxmFinish(T.ctx);
}
static void f_never_released(void) {
    finish();
    for (u32 i = 0; i < 3; i++) sceGxmSyncObjectDestroy(T.sync[i]);
    sceGxmShaderPatcherDestroy(T.patcher);
    sceGxmDestroyContext(T.ctx);
    gxc_check_leaks(); /* the render target and the memory blocks */
}
static void f_ring_overflow(void) {
    const Prog p = program("shadow_v", "shadow_f", NULL);
    begin(0), state(), bind(&p);
    void *b;
    for (u32 i = 0; i < 2000u; i++) {
        if (sceGxmReserveVertexDefaultUniformBuffer(T.ctx, &b) < 0) break;
        fill(p.vg, (f32 *)b);
    }
    end();
}
static void f_index_range(void) {
    u8 *m = mesh_payload(4); /* the vertices are 0..3 */
    T.vb = m + 272, T.ib = m + 272 + 4u * sizeof(SkinVert);
    frame("shadow_v", "shadow_f");
    CHECK(strstr(gxc_last_report(), "submesh 0") && strstr(gxc_last_report(), "material 0") && strstr(gxc_last_report(), "shadow_v + shadow_f"));
}
static void f_index_count(void) {
    const Prog p = program("ui_v", "ui_f", NULL);
    begin(0), state(), bind(&p);
    sceGxmDraw(T.ctx, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, T.ib, 4);
    end();
}
static void f_vertex_format(void) {
    s_forget = 2; /* the normal, which the program reads */
    frame("shadow_v", "shadow_f");
}
static void f_vertex_stride(void) {
    u8 *m = mesh_payload(3);
    T.vb = m + 272, T.ib = m + 272 + 4u * sizeof(SkinVert);
    s_stride_less = 12;
    frame("shadow_v", "shadow_f");
}
static void f_stream_unset(void) {
    const Prog p = program("shadow_inst_v", "shadow_f", NULL);
    begin(0), state(), bind(&p);
    sceGxmDrawInstanced(T.ctx, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, T.ib, 12, 6); /* no instance data */
    end();
}
static void f_bone_range(void) {
    SkinVert *v = (SkinVert *)T.vb;
    v[2].bone[1] = 4, v[2].weight[1] = 255; /* bones 0..3 */
    frame("shadow_skin_b4_v", "shadow_f");
}
static void f_bad_vertex(void) {
    ((UiVert *)T.vb)[3].uv[1] = NAN;
    frame("ui_v", "ui_f");
}
static void f_texture_unset(void) {
    const Prog p = program("ui_v", "ui_f", NULL);
    begin(0), state();
    sceGxmSetVertexProgram(T.ctx, p.v), sceGxmSetFragmentProgram(T.ctx, p.f);
    sceGxmSetVertexUniformBuffer(T.ctx, 0, T.frame_ub), sceGxmSetVertexStream(T.ctx, 0, T.vb);
    draw();
    end();
}
static void f_texture_bad(void) {
    SceGxmTexture t;
    CHECK(sceGxmTextureInitSwizzled(&t, cdram(4096), SCE_GXM_TEXTURE_FORMAT_UBC1_ABGR, 96, 64, 1) < 0); /* no power of two */
}
static void f_texture_mips(void) {
    SceGxmTexture t = T.tex;
    sceGxmTextureSetMipmapCount(&t, 12); /* 128x128 has 8 */
    s_give_tex = &t;
    frame("ui_v", "ui_f");
}
static void f_texture_memory(void) {
    SceGxmTexture t;
    CHECK(sceGxmTextureInitSwizzled(&t, cdram(8192), SCE_GXM_TEXTURE_FORMAT_UBC1_ABGR, 128, 128, 8) >= 0); /* 10936 bytes with its mips */
    s_give_tex = &t;
    frame("ui_v", "ui_f");
}
static void f_texture_kind(void) {
    s_give_tex = &T.cube;
    frame("ui_v", "ui_f");
}
static void f_target_read(void) {
    SceGxmTexture t;
    CHECK(sceGxmTextureInitLinear(&t, T.screen[T.back], SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, W, H, 1) >= 0);
    s_give_tex = &t;
    frame("ui_v", "ui_f");
}
static void f_buffer_unset(void) {
    const Prog p = program("ui_v", "ui_f", NULL);
    begin(0), state();
    sceGxmSetVertexProgram(T.ctx, p.v), sceGxmSetFragmentProgram(T.ctx, p.f);
    sceGxmSetFragmentTexture(T.ctx, 0, &T.tex), sceGxmSetVertexStream(T.ctx, 0, T.vb);
    draw();
    end();
}
static void f_buffer_small(void) {
    ones((f32 *)(T.frame_ub = mainmem(256)), 16);
    frame("ui_v", "ui_f");
}
static void f_default_unset(void) {
    const Prog p = program("shadow_v", "shadow_f", NULL);
    begin(0), state(), bind(&p);
    sceGxmSetVertexProgram(T.ctx, p.v); /* its buffer is gone */
    CHECK(draw() < 0);
    end();
}
static void f_uniform_unwritten(void) {
    const Prog p = program("shadow_v", "shadow_f", NULL);
    begin(0), state(), bind(&p);
    void *b;
    CHECK(sceGxmReserveVertexDefaultUniformBuffer(T.ctx, &b) >= 0);
    for (u32 i = 0; i < 12u; i++) ((f32 *)b)[i] = i % 5u ? 0.0f : 1.0f; /* uModel; uShBias is forgotten */
    draw();
    end();
    CHECK(strstr(gxc_last_report(), "uShBias"));
}
static void f_bad_uniform(void) {
    ((f32 *)T.frame_ub)[OSK_F_SCREEN * 4 + 1] = INFINITY; /* the one row ui_v reads */
    ((f32 *)T.frame_ub)[OSK_F_WIND * 4] = NAN;            /* read by nothing here: no fault */
    frame("ui_v", "ui_f");
}
static void f_matrix_scale(void) {
    const Prog p = program("shadow_v", "shadow_f", NULL);
    begin(0), state(), bind(&p);
    for (u32 i = 0; i < 12u; i++) s_vdef[i] = i % 4u == 3u ? 100.0f : 0.0f;
    draw();
    end();
}
static void f_scene_order(void) {
    CHECK(sceGxmDraw(T.ctx, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, T.ib, 6) == (int)SCE_GXM_ERROR_NOT_WITHIN_SCENE);
}
static void f_surface(void) {
    SceGxmColorSurface s;
    CHECK(sceGxmColorSurfaceInit(&s, SCE_GXM_COLOR_FORMAT_A8B8G8R8, SCE_GXM_COLOR_SURFACE_LINEAR, SCE_GXM_COLOR_SURFACE_SCALE_NONE,
                                 SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, W, H, W / 2u, T.picture_mem) < 0);
}
static void f_sync_wait(void) {
    SceGxmNotification n = {sceGxmGetNotificationRegion() + 5, 77};
    sceGxmNotificationWait(&n);
}
static void f_sync_display(void) {
    frames(3);
    gxc_note_frame(T.frame);
    sceGxmBeginScene(T.ctx, 0, T.rt, NULL, NULL, NULL, &T.colour[T.front], &T.depth); /* waits to be shown */
    sceGxmEndScene(T.ctx, NULL, NULL);
}
static void picture_scene(unsigned flags) {
    gxc_note_frame(T.frame);
    CHECK(sceGxmBeginScene(T.ctx, flags, T.rt, NULL, NULL, NULL, &T.picture, NULL) >= 0);
    sceGxmEndScene(T.ctx, NULL, NULL);
}
static void vertex_reads_picture(unsigned signal, unsigned wait) {
    static SceGxmTexture t;
    CHECK(sceGxmTextureInitLinear(&t, T.picture_mem, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, W, H, 1) >= 0);
    s_give_vertex_tex = &t;
    const Prog p = program("lit_shv_v", "lit_nosh_f", NULL);
    picture_scene(signal);
    begin(wait), state(), bind(&p), draw(), end();
}
static void f_vertex_wait(void) { vertex_reads_picture(0, 0); }
static void f_program_unset(void) {
    begin(0), state();
    draw();
    end();
}
static void f_program_pair(void) { program("ui_v", "water_f", NULL); }
static void f_program_released(void) {
    const Prog p = program("ui_v", "ui_f", NULL);
    sceGxmShaderPatcherReleaseFragmentProgram(T.patcher, p.f);
    begin(0), state(), bind(&p), draw(), end();
}
static void f_state_unset(void) {
    const Prog p = frame("ui_v", "ui_f"); /* sets everything, in its own scene */
    begin(0);
    sceGxmSetViewport(T.ctx, W / 2, W / 2, H / 2, -(f32)H / 2, 0.0f, 1.0f);
    sceGxmSetCullMode(T.ctx, SCE_GXM_CULL_NONE);
    sceGxmSetFrontDepthWriteEnable(T.ctx, SCE_GXM_DEPTH_WRITE_ENABLED);
    bind(&p), draw(), end();
    CHECK(strstr(gxc_last_report(), "depth function"));
}
static void f_bad_value(void) { CHECK(sceGxmSetVertexStream(T.ctx, 9, T.vb) < 0); }
static void f_draws_nothing(void) {
    SceGxmBlendInfo b = {0};
    b.colorMask = SCE_GXM_COLOR_MASK_NONE;
    const Prog p = program("ui_v", "ui_f", &b);
    begin(0), state(), bind(&p);
    sceGxmSetFrontDepthWriteEnable(T.ctx, SCE_GXM_DEPTH_WRITE_DISABLED);
    draw();
    end();
}
static void f_renderer(void) {
    gxc_note_renderer_error("mesh 12 is broken\n");
    gxc_note_renderer_error("mesh 13 is broken\n"); /* the same sentence: one report */
}
static void f_budget(void) {
    const GxcOptions o = {.gpu_lag = -1, .quiet = 1, .cdram_kb = 1024};
    start(&o);
}
/* the report's callback runs inside a draw: what another thread would do meanwhile */
static void nested(char *out, size_t cap) {
    snprintf(out, cap, "nested");
    draw();
}
static void f_threads(void) {
    const GxcOptions o = {.gpu_lag = -1, .quiet = 1, .place = nested};
    start(&o);
    begin(0);
    const Prog p = program("ui_v", "ui_f", NULL);
    sceGxmSetViewport(T.ctx, W / 2, W / 2, H / 2, -(f32)H / 2, 0.0f, 1.0f);
    sceGxmSetCullMode(T.ctx, SCE_GXM_CULL_CW);
    sceGxmSetFrontDepthWriteEnable(T.ctx, SCE_GXM_DEPTH_WRITE_ENABLED); /* the depth function is missing: a report */
    bind(&p), draw(), end();
}

static const struct Case { GxcKind kind; void (*run)(void); int also; } k_case[] = {
    {GXC_UNMAPPED, f_unmapped, -1}, {GXC_MISALIGNED, f_misaligned, -1}, {GXC_FREED, f_freed, -1}, {GXC_PAST_END, f_past_end, -1},
    {GXC_STALE_FRAME, f_stale_frame, -1}, {GXC_OVERWRITTEN, f_overwritten, -1}, {GXC_FREED_IN_USE, f_freed_in_use, -1},
    {GXC_NEVER_RELEASED, f_never_released, -1}, {GXC_BUDGET, f_budget, -1}, {GXC_RING_OVERFLOW, f_ring_overflow, -1},
    {GXC_INDEX_RANGE, f_index_range, -1}, {GXC_INDEX_COUNT, f_index_count, -1}, {GXC_VERTEX_FORMAT, f_vertex_format, -1},
    {GXC_VERTEX_FORMAT, f_vertex_stride, -1}, {GXC_STREAM_UNSET, f_stream_unset, -1}, {GXC_BONE_RANGE, f_bone_range, -1},
    {GXC_BAD_VERTEX, f_bad_vertex, -1}, {GXC_TEXTURE_UNSET, f_texture_unset, -1}, {GXC_TEXTURE_BAD, f_texture_bad, -1},
    {GXC_TEXTURE_BAD, f_texture_mips, -1}, {GXC_PAST_END, f_texture_memory, -1}, {GXC_TEXTURE_KIND, f_texture_kind, -1},
    {GXC_TARGET_READ, f_target_read, -1}, {GXC_BUFFER_UNSET, f_buffer_unset, -1}, {GXC_BUFFER_SMALL, f_buffer_small, -1},
    {GXC_DEFAULT_UNSET, f_default_unset, -1}, {GXC_UNIFORM_UNWRITTEN, f_uniform_unwritten, -1}, {GXC_BAD_UNIFORM, f_bad_uniform, -1},
    {GXC_MATRIX_SCALE, f_matrix_scale, -1}, {GXC_SCENE_ORDER, f_scene_order, -1}, {GXC_SURFACE, f_surface, -1}, {GXC_SYNC, f_sync_wait, -1},
    {GXC_SYNC, f_sync_display, -1}, {GXC_VERTEX_WAIT, f_vertex_wait, -1}, {GXC_THREADS, f_threads, GXC_STATE_UNSET},
    {GXC_PROGRAM_UNSET, f_program_unset, -1}, {GXC_PROGRAM_PAIR, f_program_pair, -1}, {GXC_PROGRAM_RELEASED, f_program_released, -1},
    {GXC_STATE_UNSET, f_state_unset, -1}, {GXC_BAD_VALUE, f_bad_value, -1}, {GXC_DRAWS_NOTHING, f_draws_nothing, -1},
    {GXC_RENDERER, f_renderer, -1}};

static void setup(void) {
    s_give_tex = s_give_cube = s_give_vertex_tex = NULL;
    s_forget = s_stride_less = 0;
    start(NULL);
}

/* 100 frames with a few programs of every sort, a picture drawn before the screen and read from it, everything released */
static void clean(int lag) {
    const GxcOptions o = {.gpu_lag = lag};
    s_give_tex = s_give_cube = s_give_vertex_tex = NULL;
    start(&o);
    static const char *const k_pair[][2] = {{"ui_v", "ui_f"}, {"shadow_v", "shadow_f"}, {"lit_shv_v", "lit_nosh_f"}, {"shadow_skin_b4_v", "shadow_f"},
                                            {"litnm_skin_eye_v", "litnm_eye_f"}, {"shadow_inst_v", "shadow_f"}};
    Prog p[OSK_ARRAY_COUNT(k_pair)];
    for (u32 i = 0; i < OSK_ARRAY_COUNT(k_pair); i++) p[i] = program(k_pair[i][0], k_pair[i][1], NULL);
    u8 *m = mesh_payload(3);
    SceGxmTexture shown_picture;
    CHECK(sceGxmTextureInitLinear(&shown_picture, T.picture_mem, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, W, H, 1) >= 0);
    s_give_vertex_tex = &shown_picture;
    for (u32 f = 0; f < 100u; f++) {
        picture_scene(SCE_GXM_SCENE_FRAGMENT_SET_DEPENDENCY);
        begin(SCE_GXM_SCENE_VERTEX_WAIT_FOR_DEPENDENCY);
        state();
        f32 *inst = (f32 *)(void *)((u8 *)T.ring + (T.frame % 3u) * 4096u);
        gxc_note_frame_alloc(inst, 96, T.frame);
        for (u32 i = 0; i < 24u; i++) inst[i] = (i % 12u) % 5u ? 0.0f : 1.0f;
        for (u32 i = 0; i < OSK_ARRAY_COUNT(k_pair); i++) {
            bind(&p[i]);
            sceGxmSetVertexStream(T.ctx, 1, inst);
            if (i == 5u) {
                sceGxmDrawInstanced(T.ctx, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, T.ib, 12, 6);
                continue;
            }
            draw();
            if (i) {
                sceGxmSetVertexStream(T.ctx, 0, m + 272);
                sceGxmDraw(T.ctx, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, m + 272 + 4u * sizeof(SkinVert), 6);
            }
        }
        end();
    }
    const GxcStats s = *gxc_stats();
    CHECK(s.frames == 100u && s.scenes == 200u && s.draws == 1000u);
    CHECK(s.ring[0].peak_scene > 0 && s.ring[0].peak_flight >= s.ring[0].peak_scene && s.ring[0].peak_flight <= VRING);
    CHECK(s.mem[GXC_MEM_CDRAM].peak == (4u << 20) + SCE_GXM_DEFAULT_PARAMETER_BUFFER_SIZE);
    CHECK(lag ? s.in_flight_peak >= 4u : s.in_flight_peak <= 1u);
    finish();
    for (u32 i = 0; i < OSK_ARRAY_COUNT(k_pair); i++) {
        CHECK(sceGxmShaderPatcherReleaseVertexProgram(T.patcher, p[i].v) >= 0);
        CHECK(sceGxmShaderPatcherReleaseFragmentProgram(T.patcher, p[i].f) >= 0);
    }
    for (u32 i = 0; i < T.nreg; i++) CHECK(sceGxmShaderPatcherUnregisterProgram(T.patcher, T.reg[i].id) >= 0);
    CHECK(sceGxmShaderPatcherDestroy(T.patcher) >= 0);
    for (u32 i = 0; i < 3; i++) CHECK(sceGxmSyncObjectDestroy(T.sync[i]) >= 0);
    CHECK(sceGxmDestroyRenderTarget(T.rt) >= 0);
    CHECK(sceGxmDestroyContext(T.ctx) >= 0);
    void *base;
    for (u32 i = 0; i < 2; i++) {
        CHECK(sceKernelGetMemBlockBase(T.usse[i], &base) >= 0);
        CHECK((i ? sceGxmUnmapFragmentUsseMemory(base) : sceGxmUnmapVertexUsseMemory(base)) >= 0 && sceKernelFreeMemBlock(T.usse[i]) >= 0);
    }
    gxc_note_free(m);
    CHECK(sceGxmUnmapMemory(T.cdram) >= 0 && sceKernelFreeMemBlock(T.block[0]) >= 0);
    CHECK(sceGxmUnmapMemory(T.main) >= 0 && sceKernelFreeMemBlock(T.block[1]) >= 0);
    CHECK(sceGxmTerminate() >= 0);
    gxc_check_leaks();
    if (gxc_faults_total()) gxc_summary(stdout);
    CHECK(!gxc_faults_total());
}

int main(void) {
    clean(-1);
    clean(0);
    u32 seen[GXC_KIND_COUNT] = {0}, bad = 0;
    for (u32 i = 0; i < OSK_ARRAY_COUNT(k_case); i++) {
        const struct Case *c = &k_case[i];
        setup();
        c->run();
        const u32 also = c->also >= 0 ? gxc_distinct((GxcKind)c->also) : 0;
        const int ok = gxc_faults(c->kind) && gxc_distinct(c->kind) + also == gxc_faults_total();
        printf("%-4s %-24s %s\n", ok ? "ok" : "FAIL", gxc_kind_name(c->kind), gxc_last_report());
        if (!ok) gxc_summary(stdout), bad++;
        seen[c->kind]++;
    }
    for (u32 k = 0; k < GXC_KIND_COUNT; k++)
        if (!seen[k]) printf("FAIL %s: no case\n", gxc_kind_name((GxcKind)k)), bad++;
    /* waiting as it should be done is no fault */
    setup();
    vertex_reads_picture(SCE_GXM_SCENE_FRAGMENT_SET_DEPENDENCY, SCE_GXM_SCENE_VERTEX_WAIT_FOR_DEPENDENCY);
    CHECK(!gxc_faults_total());
    /* a ring that fills up to its last byte starts again at its first: 1024 buffers of 64 bytes are one round */
    setup();
    const Prog p = program("shadow_v", "shadow_f", NULL);
    for (u32 f = 0; f < 50u; f++) {
        begin(0), state(), bind(&p);
        for (u32 i = 0; i < 99u; i++) {
            void *b;
            CHECK(sceGxmReserveVertexDefaultUniformBuffer(T.ctx, &b) >= 0);
            CHECK((u8 *)b >= (u8 *)T.vring && (u8 *)b + 64 <= (u8 *)T.vring + VRING);
            fill(p.vg, (f32 *)b), draw();
        }
        end();
    }
    CHECK(!gxc_faults_total());
    CHECK(!bad);
    printf("%u cases\n", (u32)OSK_ARRAY_COUNT(k_case));
    return 0;
}
