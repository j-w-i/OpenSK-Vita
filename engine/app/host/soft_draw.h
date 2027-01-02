// Draws an OskDrawList (static meshes) over a 960x544 float picture, for pictures of menus on the computer: the lit and
// normal-mapped shaders' light, alpha test, blending; effects plainly. Not the Vita's picture, close enough to place things.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <vector>

#include "common/draw.h"
#include "core/math.h"
#include "oskview/tex_decode.h"
#include <osk/mesh.h>
#include <osk/mesh_cells.h>
extern "C" {
#include "app/fx_art.h"
#include "app/host/mock_submit.h"
#include "gfx/gfx_matanim.h"
#include "app/host/ui_shots.h"
}

namespace osk {

// of one picture: the game puts other textures at the same address later
inline std::map<const void *, Texture> &soft_textures() {
    static std::map<const void *, Texture> cache;
    return cache;
}
inline const Texture *soft_texture(u32 h) {
    std::map<const void *, Texture> &cache = soft_textures();
    u32 size = 0, first = 0;
    const u8 *p = h ? (const u8 *)ui_shots_texture(h, &size, &first) : nullptr;
    if (!p) return nullptr;
    auto it = cache.find(p);
    if (it == cache.end()) {
        const OskTextureHeader *t = (const OskTextureHeader *)p;
        if (t->magic != OSK_TEXTURE_MAGIC || first >= t->mip_count) return nullptr;
        std::vector<u8> full(t->data_offset + t->data_size + 64);
        std::memcpy(full.data(), p, sizeof *t);
        const u32 at = t->data_offset + t->mip_offset[first], have = size - t->data_offset;
        if (first) std::memcpy(&full[at], p + t->data_offset, std::min<size_t>(have, full.size() - at));
        else std::memcpy(&full[t->data_offset], p + t->data_offset, std::min<size_t>(have, full.size() - t->data_offset));
        Texture x;
        if (!decode_texture(full.data(), (u32)full.size(), x)) return nullptr;
        for (u32 m = 0; m < first; m++) x.level[m] = x.level[first], x.lw[m] = x.lw[first], x.lh[m] = x.lh[first];
        it = cache.emplace(p, x).first;
    }
    return &it->second;
}

inline float soft_f16(u16 h) {
    const int e = h >> 10 & 31, m = h & 1023;
    const float v = e ? std::ldexp(1.f + m / 1024.f, e - 15) : std::ldexp(m / 1024.f, -14);
    return h & 0x8000 ? -v : v;
}

inline void soft_draw(std::vector<float> &fb, const OskFrameView &v, const OskDrawList &list) {
    const int W = 1920, H = 1088; /* four samples a pixel */
    soft_textures().clear();
    std::vector<float> c((size_t)W * H * 3), z((size_t)W * H, 1.f);
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
            for (int k = 0; k < 3; k++) c[((size_t)y * W + x) * 3 + k] = fb[((size_t)(y / 2) * 960 + x / 2) * 3 + k];
    std::vector<const OskDrawItem *> order;
    for (u32 i = 0; i < list.count; i++) order.push_back(&list.items[i]);
    std::stable_sort(order.begin(), order.end(), [](auto *a, auto *b) { return a->sort_key < b->sort_key; });
    struct Vx { float clip[4], n[3], t[4], u[2], col[4], w[3]; };
    for (const OskDrawItem *it : order) {
        u32 kind = 0;
        const u8 *p = (const u8 *)mock_submit_payload(it->mesh, &kind);
        if (!p || kind != 1) continue;
        const OskMeshHeader *h = (const OskMeshHeader *)p;
        /* the union: particles only on OSK_SYNTH_PARTICLE meshes (reserved[1] = 4, engine/world/synth_mesh.h) */
        const OskParticleDraw *parts = h->reserved[1] == 4u ? it->particles : nullptr;
        const OskParticleDraw *strip = h->reserved[1] == 5u ? it->particles : nullptr; /* OSK_SYNTH_RIBBON: vertices of its own */
        if (h->reserved[1] == 5u && !strip) continue;
        const bool skinned = !strip && h->vertex_format == OSK_VF_SKINNED && it->bones && !parts && !it->lod;
        if (h->vertex_format != OSK_VF_STATIC && h->vertex_format != OSK_VF_STATIC_NM && !skinned) continue;
        const OskSubmesh &sm = ((const OskSubmesh *)(p + h->submesh_offset))[it->submesh];
        OskMaterial mt = ((const OskMaterial *)(p + h->material_offset))[sm.material];
        const OskMatAnimTable *at = parts ? nullptr : osk_matanim_table(h, 0xFFFFFFF0u);
        if (const OskMatAnimMaterial *am = at ? osk_matanim_find(at, sm.material) : nullptr) { /* as it is at this moment */
            OskMatAnimState st;
            f32 clock = v.time_seconds;
            u32 state = 0;
            osk_art_clock_of(it->mesh, &clock, &state);
            osk_matanim_state_init(&st, &mt);
            for (u32 i = 0; i < am->track_count; i++) {
                const OskMatAnimTrack *t = osk_matanim_tracks(at) + am->track_first + i;
                if (!osk_matanim_in(t, state)) continue;
                f32 val[3];
                osk_matanim_value(t, osk_matanim_keys(at) + t->key_first, osk_matanim_time(t, clock), val);
                osk_matanim_set(&st, t, val);
            }
            std::memcpy(mt.uv_offset, st.uv_offset, 8), std::memcpy(mt.uv_scale, st.uv_scale, 8), std::memcpy(mt.emissive, st.emissive, 16);
            mt.alpha = st.alpha;
            if ((mt.flags & OSK_MAT_ALPHA_TEST) && st.alpha_ref >= 254.5f) continue; /* all of it is gone */
            mt.alpha_ref = (u8)std::max(0.f, st.alpha_ref);
        }
        if ((mt.flags & OSK_MAT_REFRACTION) || mt.shader_class == OSK_SHADER_MAP_CLOUD) continue;
        const OskMaterialTextures *mtex = mock_submit_textures(it->mesh);
        const Texture *diff = mtex ? soft_texture(mtex[sm.material].diffuse) : nullptr;
        const Texture *nrm = mtex && h->vertex_format == OSK_VF_STATIC_NM ? soft_texture(mtex[sm.material].normal) : nullptr;
        const bool effect = mt.flags & OSK_MAT_EFFECT, blend = it->pass == OSK_PASS_TRANSLUCENT;
        const float *w = it->world;
        std::vector<Vx> vx(parts ? parts->count * 4 : strip ? strip->nverts : sm.vertex_count);
        std::vector<u16> quads;
        for (u32 i = 0; parts && i < vx.size(); i++) { /* quads towards the camera */
            const u8 *s = (const u8 *)parts->inst + (i / 4) * 32;
            const float *q = (const float *)s, cx = (i % 4 == 1 || i % 4 == 2) ? 1.f : -1.f, cy = i % 4 >= 2 ? 1.f : -1.f;
            const s16 *rot = (const s16 *)(s + 20);
            const u16 *uv = (const u16 *)(s + 24);
            const float rx = (cx * rot[0] - cy * rot[1]) / 32767.f * q[3], ry = (cx * rot[1] + cy * rot[0]) / 32767.f * q[3];
            Vx &o = vx[i];
            for (int k = 0; k < 3; k++) o.w[k] = q[k] + v.view[k] * rx + v.view[4 + k] * ry, o.n[k] = k == 1;
            for (int k = 0; k < 4; k++) o.clip[k] = v.view_proj[k * 4] * o.w[0] + v.view_proj[k * 4 + 1] * o.w[1] + v.view_proj[k * 4 + 2] * o.w[2] + v.view_proj[k * 4 + 3];
            o.u[0] = uv[cx > 0 ? 2 : 0] / 65535.f, o.u[1] = uv[cy > 0 ? 1 : 3] / 65535.f;
            for (int k = 0; k < 4; k++) o.col[k] = s[16 + k] / 255.f;
            if (i % 4 == 0)
                for (u16 k : {0, 1, 2, 0, 2, 3}) quads.push_back((u16)(i + k));
        }
        for (u32 i = 0; !parts && i < vx.size(); i++) {
            const u8 *s = strip ? (const u8 *)strip->verts + (size_t)i * 20 : p + h->vertex_offset + (size_t)(sm.vertex_first + i) * h->vertex_stride;
            Vx &o = vx[i];
            const s16 *q = (const s16 *)s;
            float pos[3];
            for (int k = 0; k < 3; k++) pos[k] = q[k] * h->pos_scale[k] + h->pos_bias[k];
            float sk[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0}; /* skinned: the weighted palette (skin space -> object space) */
            if (skinned) {
                const u8 *bi = s + 24, *bw = s + 28;
                float sum = 0;
                for (int j = 0; j < 4; j++) sum += bw[j];
                if (sum > 0) {
                    for (float &e : sk) e = 0;
                    for (int j = 0; j < 4; j++)
                        for (int e = 0; e < 12; e++) sk[e] += it->bones[bi[j] * 12 + e] * (bw[j] / sum);
                }
                float o[3];
                for (int k = 0; k < 3; k++) o[k] = sk[k * 4] * pos[0] + sk[k * 4 + 1] * pos[1] + sk[k * 4 + 2] * pos[2] + sk[k * 4 + 3];
                for (int k = 0; k < 3; k++) pos[k] = o[k];
            }
            static const float ident[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
            if (!w) w = ident;
            auto dir = [&](const s8 *d, float *out) {
                float l = 0, e[3];
                for (int k = 0; k < 3; k++) e[k] = sk[k * 4] * d[0] + sk[k * 4 + 1] * d[1] + sk[k * 4 + 2] * d[2];
                for (int k = 0; k < 3; k++) out[k] = (w[k * 4] * e[0] + w[k * 4 + 1] * e[1] + w[k * 4 + 2] * e[2]) / 127.f, l += out[k] * out[k];
                l = l > 0 ? 1 / std::sqrt(l) : 0;
                for (int k = 0; k < 3; k++) out[k] *= l;
            };
            for (int k = 0; k < 3; k++) o.w[k] = w[k * 4] * pos[0] + w[k * 4 + 1] * pos[1] + w[k * 4 + 2] * pos[2] + w[k * 4 + 3];
            for (int k = 0; k < 4; k++) o.clip[k] = v.view_proj[k * 4] * o.w[0] + v.view_proj[k * 4 + 1] * o.w[1] + v.view_proj[k * 4 + 2] * o.w[2] + v.view_proj[k * 4 + 3];
            dir((const s8 *)s + 8, o.n);
            for (int k = 0; k < 2; k++) o.u[k] = soft_f16(((const u16 *)(s + 12))[k]) * mt.uv_scale[k] + mt.uv_offset[k];
            for (int k = 0; k < 4; k++) o.col[k] = s[16 + k] / 255.f;
            if (h->vertex_stride >= 24) dir((const s8 *)s + 20, o.t), o.t[3] = ((const s8 *)s)[23] < 0 ? -1.f : 1.f;
        }
        const u16 *idx = parts ? quads.data() : strip ? strip->idx : (const u16 *)(p + h->index_offset) + sm.index_first;
        size_t indices = parts ? quads.size() : strip ? strip->nidx : sm.index_count;
        std::vector<u16> left; /* a distant block without the cells whose real things are there, as the Vita draws it */
        if (const OskMeshCellRange *cells = it->lod && it->lod_cell_mask ? osk_mesh_cell_table(h, 0xFFFFFFF0u) : nullptr) {
            OskMeshLodRange runs[OSK_MESH_LOD_CELLS];
            u32 skipped = 0;
            const u32 n = osk_mesh_cell_runs(&cells[it->submesh], it->lod_cell_mask, runs, &skipped);
            const u16 *all = (const u16 *)(p + h->index_offset);
            for (u32 r = 0; r < n; r++) left.insert(left.end(), all + runs[r].index_first, all + runs[r].index_first + runs[r].index_count);
            idx = left.data(), indices = left.size();
        }
        for (size_t t = 0; t + 2 < indices; t += 3) {
            const Vx *a[3] = {&vx[idx[t]], &vx[idx[t + 1]], &vx[idx[t + 2]]};
            float sx[3], sy[3];
            bool out = false;
            for (int k = 0; k < 3; k++) {
                if (a[k]->clip[3] <= 0) out = true;
                sx[k] = (a[k]->clip[0] / a[k]->clip[3] * 0.5f + 0.5f) * W, sy[k] = (0.5f - a[k]->clip[1] / a[k]->clip[3] * 0.5f) * H;
            }
            if (out) continue;
            const float det = (sx[1] - sx[0]) * (sy[2] - sy[0]) - (sx[2] - sx[0]) * (sy[1] - sy[0]);
            if (std::fabs(det) < 1e-9f || (det > 0 && !(mt.flags & OSK_MAT_TWO_SIDED) && !parts)) continue; /* CCW faces us */
            const int x0 = std::max(0, (int)std::min({sx[0], sx[1], sx[2]})), x1 = std::min(W - 1, (int)std::max({sx[0], sx[1], sx[2]}));
            const int y0 = std::max(0, (int)std::min({sy[0], sy[1], sy[2]})), y1 = std::min(H - 1, (int)std::max({sy[0], sy[1], sy[2]}));
            for (int y = y0; y <= y1; y++)
                for (int x = x0; x <= x1; x++) {
                    const float px = x + 0.5f, py = y + 0.5f;
                    float b[3];
                    b[1] = ((px - sx[0]) * (sy[2] - sy[0]) - (sx[2] - sx[0]) * (py - sy[0])) / det;
                    b[2] = ((sx[1] - sx[0]) * (py - sy[0]) - (px - sx[0]) * (sy[1] - sy[0])) / det;
                    b[0] = 1 - b[1] - b[2];
                    if (b[0] < 0 || b[1] < 0 || b[2] < 0) continue;
                    float d = 0, iw = 0;
                    for (int k = 0; k < 3; k++) d += b[k] * a[k]->clip[2] / a[k]->clip[3], b[k] /= a[k]->clip[3], iw += b[k];
                    const size_t at = (size_t)y * W + x;
                    if (d > z[at]) continue;
                    for (float &k : b) k /= iw;
                    auto mix = [&](auto f) { return b[0] * f(*a[0]) + b[1] * f(*a[1]) + b[2] * f(*a[2]); };
                    const float u = mix([](const Vx &q) { return q.u[0]; }), vv = mix([](const Vx &q) { return q.u[1]; });
                    float tex[4] = {1, 1, 1, 1}, vc[4], n[3], nm[4] = {0, 0, 1, 0};
                    if (diff) diff->sample(u, vv, 0, tex);
                    for (int k = 0; k < 4; k++) vc[k] = mix([&](const Vx &q) { return q.col[k]; });
                    for (int k = 0; k < 3; k++) n[k] = mix([&](const Vx &q) { return q.n[k]; });
                    if (nrm) {
                        float tn[3], raw[4];
                        nrm->sample(u, vv, 0, raw);
                        for (int k = 0; k < 3; k++) tn[k] = mix([&](const Vx &q) { return q.t[k]; }), nm[k] = raw[k] * 2 - 1;
                        nm[3] = raw[3];
                        const float sg = a[0]->t[3], bt[3] = {(n[1] * tn[2] - n[2] * tn[1]) * sg, (n[2] * tn[0] - n[0] * tn[2]) * sg, (n[0] * tn[1] - n[1] * tn[0]) * sg};
                        for (int k = 0; k < 3; k++) n[k] = tn[k] * nm[0] + bt[k] * nm[1] + n[k] * nm[2];
                    }
                    const float l = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
                    float nl = 0, nh = 0, hv[3], hl = 0, vl = 0;
                    for (int k = 0; k < 3; k++) hv[k] = v.cam_pos[k] - mix([&](const Vx &q) { return q.w[k]; }), vl += hv[k] * hv[k];
                    for (int k = 0; k < 3; k++) hv[k] = hv[k] / std::sqrt(vl) + v.sun_dir[k], hl += hv[k] * hv[k];
                    for (int k = 0; k < 3; k++) nl += n[k] / l * v.sun_dir[k], nh += n[k] / l * hv[k] / std::sqrt(hl);
                    float amb[3];
                    for (int k = 0; k < 3; k++) amb[k] = v.env_valid ? (v.ambient_matrix[k][0] * n[0] + v.ambient_matrix[k][1] * n[1] + v.ambient_matrix[k][2] * n[2]) / l + v.ambient_matrix[k][3] : v.ambient_color[k];
                    float alpha = tex[3] * mt.alpha * (mt.flags & OSK_MAT_VERTEX_ALPHA || parts ? vc[3] : 1);
                    if ((mt.flags & OSK_MAT_ALPHA_TEST) && tex[3] < mt.alpha_ref / 255.f) continue;
                    const float spec = nrm && (mt.flags & OSK_MAT_SPECULAR) ? std::pow(std::max(0.f, nh), std::max(1.f, mt.specular[3])) * nm[3] : 0;
                    if (!blend) z[at] = d, alpha = 1;
                    for (int k = 0; k < 3; k++) {
                        const float light = effect ? vc[k] * mt.emissive[k] * mt.emissive[3] : vc[k] * (amb[k] + v.sun_color[k] * std::max(0.f, nl));
                        const float glow = !effect && (mt.flags & OSK_MAT_GLOW) && blend ? vc[k] * mt.emissive[k] * mt.emissive[3] : 0; /* (without its map) */
                        const float s = std::max(0.f, tex[k] * (light + glow) + (effect ? 0 : v.sun_color[k] * mt.specular[k] * spec));
                        float &o = c[at * 3 + k];
                        o = std::min(1.f, s * (blend && mt.blend_src == 0 ? 1 : alpha) + (blend && mt.blend_dst == 0 ? o : o * (1 - alpha)));
                    }
                }
        }
    }
    for (int y = 0; y < 544; y++)
        for (int x = 0; x < 960; x++)
            for (int k = 0; k < 3; k++) {
                float s = 0;
                for (int j = 0; j < 4; j++) s += c[((size_t)(y * 2 + (j >> 1)) * W + x * 2 + (j & 1)) * 3 + k];
                fb[((size_t)y * 960 + x) * 3 + k] = s * 0.25f;
            }
}

}  // namespace osk
