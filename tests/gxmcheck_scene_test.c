/* The whole renderer (engine/gfx/vita, unchanged) on gxmcheck with made-up meshes: terrain, buildings, people, water, a
 * see-through pane, an effect, shadows, lights, sky, text and pictures, assets that come and go. It must not give one
 * report. Then broken assets and lists, through the same way the game takes: each must be found, named with its mesh. */
#include "gfx/gfx.h"

#include "core/frame.h"
#include "core/jobs.h"
#include "core_check.h"
#include "gxc.h"
#include "platform/platform.h"

#include <math.h>
#include <osk/mesh.h>
#include <osk/skin.h>
#include <osk/texture.h>
#include <osk/world.h>
#include <string.h>

static const OskGpuApi *G;

/* ---- payloads ------------------------------------------------------------------------------------------------------------ */

static u32 mip_chain(u32 side, u32 block_bytes, u32 mips) {
    u32 n = 0;
    for (u32 i = 0; i < mips; i++) {
        const u32 s = side >> i ? side >> i : 1u, b = (s + 3u) / 4u;
        n += b * b * block_bytes;
    }
    return n;
}

static OskGpuTexture texture(u32 side) {
    u32 mips = 1;
    while (side >> mips) mips++;
    const u32 bytes = mip_chain(side, 8, mips);
    void *cookie;
    u8 *p = (u8 *)G->texture_alloc(G->user, 128u + bytes, &cookie);
    CHECK(p);
    memset(p, 0x55, 128u + bytes);
    OskTextureHeader h;
    memset(&h, 0, sizeof h);
    h.magic = OSK_TEXTURE_MAGIC, h.version = OSK_TEXTURE_VERSION, h.width = h.height = (u16)side, h.mip_count = (u8)mips;
    h.format = OSK_TEX_UBC1, h.layout = OSK_TEX_LAYOUT_SWIZZLED, h.data_offset = 128, h.data_size = h.face_size = bytes;
    for (u32 i = 1; i < mips; i++) h.mip_offset[i] = mip_chain(side, 8, i);
    memcpy(p, &h, sizeof h);
    const OskGpuTexture t = G->texture_create(G->user, cookie, 0);
    CHECK(t);
    return t;
}

/* a colour table of an effect, 256 x 256: whole, or its levels from `first` on, as the streamer brings them */
static OskGpuTexture table(u32 first) {
    const u32 whole = mip_chain(256, 16, 9), bytes = mip_chain(256u >> first, 16, 9u - first);
    void *cookie;
    u8 *p = (u8 *)G->texture_alloc(G->user, 128u + bytes, &cookie);
    CHECK(p);
    memset(p, 0x55, 128u + bytes);
    OskTextureHeader h;
    memset(&h, 0, sizeof h);
    h.magic = OSK_TEXTURE_MAGIC, h.version = OSK_TEXTURE_VERSION, h.width = h.height = 256, h.mip_count = 9;
    h.format = OSK_TEX_UBC3, h.layout = OSK_TEX_LAYOUT_SWIZZLED, h.data_offset = 128, h.data_size = h.face_size = whole;
    for (u32 i = 1; i < 9u && !first; i++) h.mip_offset[i] = mip_chain(256, 16, i);
    memcpy(p, &h, sizeof h);
    const OskGpuTexture t = G->texture_create(G->user, cookie, first);
    CHECK(t);
    return t;
}
static u64 s_table_key; /* what `mesh` gives its materials, 0 = none */
static OskGpuTexture s_table;

enum { BREAK_NOTHING, BREAK_INDEX, BREAK_UV };

/* a box-like patch of n x n squares, 100 units a square, `subs` submeshes with a material each */
static OskGpuMesh mesh(u32 fmt, u32 n, u32 subs, u8 shader, u32 flags, OskGpuTexture diffuse, OskGpuTexture normal, int broken) {
    const u32 stride = osk_vertex_stride(fmt), nv = (n + 1u) * (n + 1u), ni = n * n * 6u;
    const u32 so = 112, mo = OSK_ALIGN_UP(so + subs * (u32)sizeof(OskSubmesh), 16u);
    const u32 ko = OSK_ALIGN_UP(mo + subs * (u32)sizeof(OskMaterial), 16u), kb = fmt == OSK_VF_SKINNED ? (u32)(sizeof(OskSkinHeader) + subs * sizeof(OskSkinSubmesh)) : 0u;
    const u32 vo = OSK_ALIGN_UP(ko + kb, 16u), io = OSK_ALIGN_UP(vo + subs * nv * stride, 16u), size = io + subs * ni * 2u;
    void *cookie;
    u8 *p = (u8 *)G->mesh_alloc(G->user, size, &cookie);
    CHECK(p);
    memset(p, 0, size);
    OskMeshHeader *h = (OskMeshHeader *)(void *)p;
    h->magic = OSK_MESH_MAGIC, h->version = OSK_MESH_VERSION, h->vertex_format = (u16)fmt, h->vertex_stride = (u16)stride;
    h->vertex_count = subs * nv, h->index_count = subs * ni, h->submesh_count = h->material_count = (u16)subs;
    h->submesh_offset = so, h->material_offset = mo, h->vertex_offset = vo, h->index_offset = io;
    const f32 ext = 100.0f * (f32)n;
    for (u32 a = 0; a < 3; a++) {
        h->bounds_max[a] = a < 2 ? ext : 60.0f * (f32)subs, h->pos_scale[a] = ext / 32767.0f;
        h->sphere[a] = 0.5f * h->bounds_max[a];
    }
    h->sphere[3] = ext;
    if (kb) {
        h->flags = OSK_MESH_F_SKINNED, h->reserved[0] = ko;
        OskSkinHeader *sk = (OskSkinHeader *)(void *)(p + ko);
        sk->magic = OSK_SKIN_MAGIC, sk->version = OSK_SKIN_VERSION, sk->submesh_count = (u16)subs, sk->palette_offset = ko + (u32)sizeof *sk;
        OskSkinSubmesh *q = (OskSkinSubmesh *)(void *)(p + sk->palette_offset);
        for (u32 s = 0; s < subs; s++) q[s].palette_count = 3;
    }
    OskMaterialTextures tex[8];
    memset(tex, 0, sizeof tex);
    for (u32 s = 0; s < subs; s++) {
        OskSubmesh *sm = (OskSubmesh *)(void *)(p + so) + s;
        sm->vertex_first = s * nv, sm->vertex_count = nv, sm->index_first = s * ni, sm->index_count = ni, sm->material = (u16)s;
        memcpy(sm->sphere, h->sphere, sizeof sm->sphere);
        OskMaterial *m = (OskMaterial *)(void *)(p + mo) + s;
        m->flags = flags, m->shader_class = shader, m->alpha_ref = 128, m->alpha = 1.0f, m->uv_scale[0] = m->uv_scale[1] = 1.0f;
        m->blend_src = 6, m->blend_dst = 7;
        m->specular[0] = m->specular[1] = m->specular[2] = 0.5f, m->specular[3] = 30.0f;
        m->diffuse_key = 0x1234u + s;
        tex[s].diffuse = diffuse, tex[s].normal = normal;
        m->env_mask_key = s_table_key, tex[s].env = s_table;
        for (u32 i = 0; i < nv; i++) {
            u8 *v = p + vo + (s * nv + i) * stride;
            const s16 pos[4] = {(s16)(i % (n + 1u) * 32767u / n), (s16)(i / (n + 1u) * 32767u / n), (s16)(s * 1000u), 0};
            const s8 nrm[4] = {0, 0, 127, 0}, tan[4] = {127, 0, 0, 127};
            const u16 uv[2] = {0x3800, 0x3C00};
            memcpy(v, pos, 8), memcpy(v + 8, nrm, 4), memcpy(v + 12, uv, 4), memset(v + 16, 255, 4);
            if (stride >= 24u) memcpy(v + 20, tan, 4);
            if (stride == 32u) v[24] = (u8)(i % 3u), v[28] = 255;
        }
        u16 *ib = (u16 *)(void *)(p + io) + s * ni;
        for (u32 q = 0; q < n * n; q++) {
            const u16 a = (u16)(q / n * (n + 1u) + q % n), t[6] = {a, (u16)(a + 1u), (u16)(a + n + 1u), (u16)(a + n + 1u), (u16)(a + 1u), (u16)(a + n + 2u)};
            memcpy(ib + q * 6u, t, sizeof t);
        }
    }
    if (broken == BREAK_INDEX) ((u16 *)(void *)(p + io))[4] = (u16)nv; /* one past the last vertex of the first submesh */
    if (broken == BREAK_UV) memset(p + vo + 5u * stride + 12, 0xFF, 2);
    const OskGpuMesh g = G->mesh_create(G->user, cookie, tex);
    CHECK(g);
    return g;
}

static OskGpuMesh terrain(OskGpuTexture t) {
    const u32 nv = 17u * 17u, ni = 16u * 16u * 6u, io = OSK_ALIGN_UP((u32)sizeof(OskTerrainHeader), 16u), vo = OSK_ALIGN_UP(io + ni * 2u, 16u);
    const u32 size = vo + 4u * nv * 20u;
    void *cookie;
    u8 *p = (u8 *)G->terrain_alloc(G->user, size, &cookie);
    CHECK(p);
    memset(p, 0, size);
    OskTerrainHeader *h = (OskTerrainHeader *)(void *)p;
    h->magic = OSK_TERRAIN_MAGIC, h->version = 1, h->vertex_format = OSK_VF_TERRAIN, h->z_max = 100.0f;
    h->pos_scale[0] = h->pos_scale[1] = h->pos_scale[2] = 4096.0f / 32767.0f;
    h->index_offset = io, h->index_count = ni;
    u16 *ib = (u16 *)(void *)(p + io);
    for (u32 q = 0; q < 256u; q++) {
        const u16 a = (u16)(q / 16u * 17u + q % 16u), k[6] = {a, (u16)(a + 1u), (u16)(a + 17u), (u16)(a + 17u), (u16)(a + 1u), (u16)(a + 18u)};
        memcpy(ib + q * 6u, k, sizeof k);
    }
    OskGpuTexture lt[4][5];
    for (u32 q = 0; q < 4; q++) {
        h->quad[q].vertex_offset = vo + q * nv * 20u, h->quad[q].weight_offset = h->quad[q].vertex_offset + nv * 16u, h->quad[q].layer_count = 5;
        for (u32 l = 0; l < 5; l++) h->quad[q].layer_keys[l] = l + 1u, lt[q][l] = t;
        for (u32 i = 0; i < nv; i++) {
            const s16 pos[4] = {(s16)((q & 1u) * 16383u + i % 17u * 1023u), (s16)((q >> 1) * 16383u + i / 17u * 1023u), 0, 0};
            u8 *v = p + h->quad[q].vertex_offset + i * 16u;
            memcpy(v, pos, 8), v[10] = 127, memset(v + 12, 255, 4), memset(p + h->quad[q].weight_offset + i * 4u, 60, 4);
        }
    }
    const OskGpuMesh g = G->terrain_create(G->user, cookie, lt);
    CHECK(g);
    return g;
}

/* ---- a view and a list ------------------------------------------------------------------------------------------------------- */

static OskDrawItem s_items[512], s_cast[64];
static f32 s_world[512][12], s_bones[16][36];
static OskDrawList s_list;

static OskDrawItem *add(OskGpuMesh m, u32 sub, u8 pass, f32 x, f32 y, f32 z, f32 scale) {
    const u32 i = s_list.count++;
    CHECK(i < 512u);
    f32 *w = s_world[i];
    memset(w, 0, sizeof s_world[i]);
    w[0] = w[5] = w[10] = scale, w[3] = x, w[7] = y, w[11] = z;
    OskDrawItem *it = &s_items[i];
    memset(it, 0, sizeof *it);
    it->mesh = m, it->submesh = (u16)sub, it->pass = pass, it->world = w;
    it->sort_key = (u64)pass << OSK_SORT_PASS_SHIFT | (u64)(m & 0xFFFFu) << OSK_SORT_MATERIAL_SHIFT | i;
    return it;
}

static void view_make(OskFrameView *v, u32 frame, int interior) {
    memset(v, 0, sizeof *v);
    /* looking north (+y), row-major, column vectors, z 0..w */
    const f32 r[3] = {1, 0, 0}, u[3] = {0, 0, 1}, b[3] = {0, -1, 0}, eye[3] = {100.0f + (f32)frame, -600.0f, 300.0f};
    const f32 *ax[3] = {r, u, b};
    for (u32 i = 0; i < 3; i++) {
        for (u32 k = 0; k < 3; k++) v->view[i * 4u + k] = ax[i][k];
        v->view[i * 4u + 3u] = -(ax[i][0] * eye[0] + ax[i][1] * eye[1] + ax[i][2] * eye[2]);
    }
    v->view[15] = 1.0f;
    v->fov_y = 1.13f, v->z_near = 5.0f, v->z_far = 100000.0f;
    const f32 f = 1.0f / tanf(0.5f * v->fov_y), k = v->z_far / (v->z_near - v->z_far);
    v->proj[0] = f * 544.0f / 960.0f, v->proj[5] = f, v->proj[10] = k, v->proj[11] = k * v->z_near, v->proj[14] = -1.0f;
    for (u32 i = 0; i < 4; i++)
        for (u32 j = 0; j < 4; j++)
            for (u32 l = 0; l < 4; l++) v->view_proj[i * 4u + j] += v->proj[i * 4u + l] * v->view[l * 4u + j];
    memcpy(v->cam_pos, eye, sizeof eye);
    v->sun_dir[0] = 0.5f, v->sun_dir[1] = 0.3f, v->sun_dir[2] = 0.81f;
    for (u32 i = 0; i < 3; i++) v->sun_color[i] = 1.0f, v->ambient_color[i] = 0.3f, v->fog_color[i] = 0.5f;
    v->fog_near = 2000.0f, v->fog_far = 50000.0f, v->time_of_day = 12.0f, v->time_seconds = (f32)frame / 60.0f;
    v->interior = (u32)interior;
    v->light_sets = 1, v->light_set_count = 3;
    for (u32 i = 0; i < 3; i++) {
        const f32 l[9] = {200.0f * (f32)i, 200.0f, 150.0f, 600.0f, 1.0f, 0.8f, 0.5f, 1.0f, 0.0f};
        memcpy(v->light_set[i], l, sizeof l);
        v->light_set_age[i] = v->light_set_level[i] = 1.0f;
    }
}

static void log_line(const char *s) {
    const char *e = strstr(s, "ERROR: ");
    if (e) gxc_note_renderer_error(e + 7);
}

static void renderer_start(int quiet) {
    const GxcOptions o = {.gpu_lag = -1, .quiet = quiet};
    gxc_reset(&o);
    OskGfxConfig c = {0};
    c.vblank_interval = 1, c.log_fn = log_line;
    CHECK(osk_gfx_init(&c) == OSK_OK);
    G = osk_gfx_gpu_api();
}

static void render(const OskFrameView *v) {
    s_list.items = s_items, s_list.capacity = 512;
    osk_gfx_shadow_prepare(v, &s_list);
    osk_gfx_begin_frame();
    osk_gfx_submit(v, &s_list);
    osk_gfx_end_frame();
}

static void check_clean(const char *when) {
    if (!gxc_faults_total()) return;
    fprintf(stderr, "FAIL: %s\n", when);
    gxc_summary(stderr);
    exit(1);
}

/* ---- the clean run --------------------------------------------------------------------------------------------------------------- */

static void clean_run(void) {
    renderer_start(0);
    check_clean("init");
    const OskGpuTexture t[3] = {texture(256), texture(64), texture(128)};
    static u32 white[64];
    memset(white, 255, sizeof white);
    const int image = osk_gfx_ui_image(white, 8, 8, 0, 1);
    CHECK(image > 0);
    const OskGpuMesh land = terrain(t[0]);
    const OskGpuMesh house = mesh(OSK_VF_STATIC_NM, 6, 3, OSK_SHADER_LIT_NM, OSK_MAT_NORMAL_MAP | OSK_MAT_SPECULAR, t[0], t[1], 0);
    const OskGpuMesh crate = mesh(OSK_VF_STATIC, 2, 1, OSK_SHADER_LIT, 0, t[1], 0, 0);
    const OskGpuMesh bush = mesh(OSK_VF_STATIC, 3, 1, OSK_SHADER_FOLIAGE, OSK_MAT_ALPHA_TEST | OSK_MAT_TWO_SIDED | OSK_MAT_VERTEX_ALPHA, t[2], 0, 0);
    const OskGpuMesh person = mesh(OSK_VF_SKINNED, 4, 2, OSK_SHADER_LIT_NM, OSK_MAT_NORMAL_MAP, t[2], t[1], 0);
    const OskGpuMesh pane = mesh(OSK_VF_STATIC, 1, 1, OSK_SHADER_LIT, OSK_MAT_ALPHA_BLEND | OSK_MAT_TWO_SIDED, t[1], 0, 0);
    const OskGpuMesh fire = mesh(OSK_VF_STATIC, 1, 1, OSK_SHADER_EFFECT, OSK_MAT_EFFECT | OSK_MAT_ALPHA_BLEND | OSK_MAT_NO_ZWRITE, t[2], 0, 0);
    const OskGpuMesh lake = mesh(OSK_VF_STATIC, 1, 1, OSK_SHADER_WATER, OSK_MAT_WATER, 0, 0, 0);
    OskGpuMesh guest = 0;
    OskGpuTexture guest_tex = 0;
    static u8 fog[OSK_LOCAL_MAP_FOG_W * OSK_LOCAL_MAP_FOG_H];
    u32 shadow_draws = 0, asked = 0, pictures = 0;
    for (u32 f = 0; f < 400u; f++) {
        osk_frame_next();
        OskFrameView v;
        view_make(&v, f, f >= 250u && f < 300u);
        s_list = (OskDrawList){0};
        for (u32 q = 0; q < 4 && !v.interior; q++) add(land, q, OSK_PASS_TERRAIN, 0, 0, 0, 1)->world = NULL;
        for (u32 i = 0; i < 12u; i++)
            for (u32 s = 0; s < 3; s++) add(house, s, OSK_PASS_OPAQUE, (f32)(i % 4u) * 700.0f - 900.0f, 300.0f + (f32)(i / 4u) * 900.0f, 0, 1.0f);
        for (u32 i = 0; i < 60u; i++) add(crate, 0, OSK_PASS_OPAQUE, (f32)(i % 10u) * 150.0f - 700.0f, 100.0f + (f32)(i / 10u) * 250.0f, 0, 0.5f);
        for (u32 i = 0; i < 20u; i++) add(bush, 0, OSK_PASS_ALPHA_TEST, (f32)i * 130.0f - 1200.0f, 500.0f, 0, 1.0f);
        for (u32 i = 0; i < 4u; i++) {
            for (u32 b = 0; b < 3; b++) {
                f32 *m = s_bones[i] + b * 12u;
                memset(m, 0, 48), m[0] = m[5] = m[10] = 1.0f, m[11] = sinf((f32)f * 0.1f + (f32)b) * 5.0f;
            }
            for (u32 s = 0; s < 2; s++) add(person, s, OSK_PASS_OPAQUE, (f32)i * 200.0f, 50.0f, 0, 0.3f)->bones = s_bones[i];
        }
        if (!v.interior) add(lake, 0, OSK_PASS_WATER, -800.0f, 1500.0f, -10.0f, 10.0f);
        add(pane, 0, OSK_PASS_TRANSLUCENT, 0, 200.0f, 20.0f, 1.0f);
        add(fire, 0, OSK_PASS_TRANSLUCENT, 200.0f, 200.0f, 20.0f, 1.0f);
        /* an asset that comes and goes every 7 frames while the GPU still draws the last ones */
        if (f % 7u == 0u) {
            if (guest) G->mesh_destroy(G->user, guest), G->texture_destroy(G->user, guest_tex);
            guest_tex = texture(f % 14u ? 512 : 32);
            guest = mesh(OSK_VF_STATIC, 1u + f % 5u, 2, OSK_SHADER_LIT, 0, guest_tex, 0, 0);
        }
        for (u32 s = 0; s < 2; s++) add(guest, s, OSK_PASS_OPAQUE, -300.0f, 150.0f, 0, 1.0f);
        if (!v.interior && f < 200u) { /* what stands still throws shadows */
            for (u32 i = 0; i < 12u; i++) s_cast[i] = s_items[4u + i * 3u];
            s_list.shadow_casters = s_cast, s_list.shadow_caster_count = s_list.shadow_static_count = 12, s_list.shadow_caster_capacity = 64;
            s_list.shadow_has_static = 1;
        }
        s_list.items = s_items, s_list.capacity = 512;
        /* the player's hands in the game's list; the local map's own list can come to lie in the same memory */
        osk_gfx_set_first_person(&s_list, 20, 6);
        v.local_map = f >= 320u && f < 330u;
        const int local = v.local_map ? osk_gfx_local_map(&v, &s_list, fog) : 0;
        if (f == 330u) osk_gfx_local_map_close();
        const int backdrop = f >= 340u && f < 345u && osk_gfx_backdrop_grab(10.f, 131072.f) == 0;
        /* a save's picture: alone, with a screen effect in the same frame, from the frame whose depth the menu keeps, at a
         * smaller size, and two asked for one after the other. It is there a few frames later. */
        const OskPostFx blur = {.blur = 1.0f, .center = {0.5f, 0.5f}};
        osk_gfx_post(f >= 138u && f < 144u ? &blur : NULL);
        if (f == 339u) osk_gfx_backdrop_arm(1);
        u32 age = 99;
        if (asked && osk_gfx_save_picture(&age)) {
            CHECK(age >= 1u && age <= 5u && age <= f - asked + 1u);
            asked = 0, pictures++;
        }
        CHECK(!asked || f - asked < 6u);
        if (f == 130u || f == 140u || f == 339u || f == 355u || f == 361u || f == 362u) osk_gfx_save_picture_want(), asked = f;
        if (f == 350u) osk_gfx_set_render_size(720, 408);
        if (f == 370u) osk_gfx_render_size_default();
        osk_gfx_set_debug(f >= 380u ? OSK_GFX_DBG_DRAW_SPLIT : 0u);
        osk_gfx_shadow_prepare(&v, &s_list);
        osk_gfx_begin_frame();
        if (backdrop) osk_gfx_backdrop_draw(1);
        else osk_gfx_submit(&v, &s_list);
        osk_gfx_fade(f % 50u < 5u ? 0.5f : 0.0f);
        osk_gfx_rect(10, 10, 100, 20, 0x80000000u);
        osk_gfx_debug_text(12, 12, 0xffffffffu, "frame %u", f);
        osk_gfx_ui_quad(image, 200, 100, 64, 64, 0, 0, 1, 1, 0xffffffffu);
        if (local) osk_gfx_ui_quad(local, 300, 100, 320, 184, 0, 0, 1, 1, 0xffffffffu);
        osk_gfx_end_frame();
        shadow_draws += osk_gfx_extra_stats()->shadow_draws;
        if (gxc_faults_total()) fprintf(stderr, "frame %u\n", f), check_clean("clean run");
    }
    const OskGfxExtraStats *x = osk_gfx_extra_stats();
    CHECK(shadow_draws && x->skinned_draws && x->translucent_draws);
    CHECK(pictures == 5u);
    const OskGpuMesh all[] = {house, crate, bush, person, pane, fire, lake, guest};
    for (u32 i = 0; i < OSK_ARRAY_COUNT(all); i++) G->mesh_destroy(G->user, all[i]);
    G->terrain_destroy(G->user, land);
    for (u32 i = 0; i < 3; i++) G->texture_destroy(G->user, t[i]);
    G->texture_destroy(G->user, guest_tex);
    osk_gfx_ui_image_free(image);
    osk_gfx_wait_frame(osk_gfx_frame_index() - 1u);
    osk_gfx_shutdown();
    gxc_check_leaks();
    check_clean("shutdown");
    gxc_summary(stdout);
    CHECK(gxc_stats()->draws > 10000u && gxc_stats()->frame_ring.peak > 0 && !gxc_stats()->frame_ring.refused);
}

/* ---- live shadows ----------------------------------------------------------------------------------------------------------------- */

/* Somebody runs, and the camera with him, so that the map is made anew all the time: with live shadows his is drawn in every
 * frame all the same, and in every second one while the governor is at its limit. (Nothing that stands still throws one here: every
 * caster drawn is his.) */
static void live_run(int busy) {
    renderer_start(0);
    OskGfxConfig c = {0};
    c.vblank_interval = 1, c.gov_budget_ms = busy ? 0.1f : 0.0f, c.gov_max_px = 42.0f;
    osk_gfx_set_detail(&c);
    const OskGpuTexture t = texture(64);
    const OskGpuMesh person = mesh(OSK_VF_SKINNED, 9, 2, OSK_SHADER_LIT, 0, t, 0, 0);
    u32 drawn[2] = {0, 0}, last = 0;
    for (u32 f = 0; f < 600u; f++) {
        const int live = f < 200u || f >= 400u; /* the mode is changed on the way, and back */
        if (f % 200u == 0u) osk_gfx_set_shadows(1, live);
        osk_frame_next();
        OskFrameView v;
        view_make(&v, f * 25u, 0); /* a gallop at 30 fps */
        v.shadow_radius = OSK_SHADOW_RADIUS_HIGH, v.shadow_far = v.shadow_radius - OSK_SHADOW_MARGIN;
        memcpy(v.shadow_center, v.cam_pos, sizeof v.shadow_center);
        const int want = osk_gfx_shadow_wants_casters();
        s_list = (OskDrawList){0};
        for (u32 b = 0; b < 3; b++) memset(s_bones[0] + b * 12u, 0, 48), s_bones[0][b * 12u] = s_bones[0][b * 12u + 5u] = s_bones[0][b * 12u + 10u] = 1.0f;
        for (u32 s = 0; s < 2; s++) add(person, s, OSK_PASS_OPAQUE, v.cam_pos[0], v.cam_pos[1] + 250.0f, 0, 0.13f)->bones = s_bones[0];
        if (want) {
            for (u32 s = 0; s < 2; s++) s_cast[s] = s_items[s];
            s_list.shadow_casters = s_cast, s_list.shadow_caster_count = 2, s_list.shadow_caster_capacity = 64;
            s_list.shadow_has_static = (want & OSK_SH_WANT_STATIC) != 0;
        }
        render(&v);
        const u32 n = osk_gfx_extra_stats()->shadow_draws, before = last;
        last = n;
        if (f % 200u < 20u) continue;
        CHECK((osk_gfx_extra_stats()->gov.cull_px > 12.0f) == busy);
        drawn[live] += n != 0;
        if (live) CHECK(n || (busy && before));
    }
    CHECK(busy ? drawn[1] >= 180u && drawn[1] < 220u : drawn[1] == 360u);
    CHECK(drawn[0] && drawn[0] < 90u);
    check_clean("live shadows");
    G->mesh_destroy(G->user, person);
    G->texture_destroy(G->user, t);
    osk_gfx_shutdown();
}

/* ---- colour tables that are not all there yet ------------------------------------------------------------------------------------- */

int gfx_texture_alpha(OskGpuTexture h, u8 *a, u32 cap, u32 *w, u32 *hh); /* gfx_internal.h */
/* The title's fog reads its table at 32 x 32. While it is being read there is less of it, and that is used as it is. */
static void table_run(void) {
    static const struct { u64 key; u32 first, side; } k[] = {
        {0x7a6aa4dbf28fc561ull, 0, 32}, {0x7a6aa4dbf28fc561ull, 1, 32}, {0x7a6aa4dbf28fc561ull, 3, 32}, {0x7a6aa4dbf28fc561ull, 4, 16}, {0x5678u, 0, 256}, {0x5678u, 4, 16}};
    renderer_start(0);
    const OskGpuTexture t = texture(64);
    for (u32 i = 0; i < OSK_ARRAY_COUNT(k); i++) {
        s_table_key = k[i].key, s_table = table(k[i].first);
        const OskGpuMesh fog = mesh(OSK_VF_STATIC, 1, 1, OSK_SHADER_EFFECT, OSK_MAT_EFFECT | OSK_MAT_ALPHA_BLEND | OSK_MAT_NO_ZWRITE | OSK_MAT_PALETTE_COLOR | OSK_MAT_PALETTE_ALPHA, t, 0, 0);
        for (u32 f = 0; f < 3u; f++) {
            osk_frame_next();
            OskFrameView v;
            view_make(&v, f, 1);
            s_list = (OskDrawList){0};
            add(fog, 0, OSK_PASS_TRANSLUCENT, 0, 100.0f, 0, 1.0f);
            render(&v);
        }
        static u8 a[256 * 256];
        u32 w = 0, h = 0;
        CHECK(gfx_texture_alpha(s_table, a, sizeof a, &w, &h));
        CHECK(w == k[i].side && h == k[i].side);
        G->mesh_destroy(G->user, fog);
        G->texture_destroy(G->user, s_table);
    }
    s_table_key = 0, s_table = 0;
    check_clean("colour tables");
    G->texture_destroy(G->user, t);
    osk_gfx_shutdown();
}

/* ---- the same way, broken ------------------------------------------------------------------------------------------------------------- */

static void broken_run(GxcKind want, int how) {
    renderer_start(1);
    const OskGpuTexture t = texture(64);
    const OskGpuMesh m = mesh(OSK_VF_STATIC, 3, 2, OSK_SHADER_LIT, 0, t, 0, how);
    for (u32 f = 0; f < 5u; f++) {
        osk_frame_next();
        OskFrameView v;
        view_make(&v, f, 1);
        s_list = (OskDrawList){0};
        for (u32 s = 0; s < 2; s++) add(m, s, OSK_PASS_OPAQUE, 0, 100.0f, 0, 1.0f);
        if (want == GXC_BAD_UNIFORM) s_world[1][3] = NAN;
        render(&v);
    }
    printf("%s\n", gxc_last_report());
    if (gxc_faults_total() != gxc_distinct(want)) gxc_summary(stderr);
    CHECK(gxc_distinct(want) && gxc_faults_total() == gxc_distinct(want));
    if (how) CHECK(gxc_distinct(want) == 1u && gxc_faults(want) == 5u && strstr(gxc_last_report(), "submesh 0") && strstr(gxc_last_report(), "material 0"));
    G->mesh_destroy(G->user, m);
    G->texture_destroy(G->user, t);
    osk_gfx_shutdown();
}

static void leak_run(void) {
    renderer_start(1);
    const OskGpuTexture t = texture(64);
    osk_frame_next();
    OskFrameView v;
    view_make(&v, 0, 1);
    s_list = (OskDrawList){0};
    const OskGpuMesh m = mesh(OSK_VF_STATIC, 3, 1, OSK_SHADER_LIT, 0, t, 0, 0);
    add(m, 0, OSK_PASS_OPAQUE, 0, 100.0f, 0, 1.0f);
    render(&v);
    G->texture_destroy(G->user, t);
    osk_gfx_wait_frame(osk_gfx_frame_index() - 1u);
    osk_gfx_shutdown(); /* the mesh is forgotten */
    CHECK(gxc_distinct(GXC_NEVER_RELEASED) == 1u && gxc_faults_total() == 1u);
}

int main(void) {
    osk_platform_init();
    osk_jobs_init(2);
    static u64 frame_mem[(8u << 20) / 8u];
    osk_frame_init(frame_mem, sizeof frame_mem);
    clean_run();
    live_run(0);
    live_run(1);
    broken_run(GXC_INDEX_RANGE, BREAK_INDEX);
    broken_run(GXC_BAD_VERTEX, BREAK_UV);
    broken_run(GXC_BAD_UNIFORM, BREAK_NOTHING);
    leak_run();
    table_run();
    return 0;
}
