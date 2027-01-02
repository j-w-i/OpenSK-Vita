// osk-view: host-side software reference renderer for converted OSKP content. Owner: E2 (was lead).
//
// Purpose: (1) validate converter output on the desktop; (2) be a CPU reference of the Vita shading
// model, so Vita3K captures can be diffed against it and both against PC Skyrim screenshots.
// Every shading path mirrors one Vita vertex+fragment program pair (engine/shaders, shader_abi.h);
// the maths lives in shade.h. Not a runtime path.
//
//   osk-view [--data DIR] [--x X --y Y --z Z | --cell CX CY] [--yaw DEG --pitch DEG --fov DEG]
//            [--radius N] [--terrain-radius N] [--w 960 --h 544] [--out file.png]
//            [--weather EDID] [--hour H] [--sun X,Y,Z] [--no-grade] [--hdr | --no-hdr] [--flat-ambient]
//            [--brightness B]   (the settings' slider, 0..1, 0.5 = as it is)
//            (W2: defaults follow engine/env: DALC opposite-axis ambient, no IMGS sun scale, env's contrast pivot)
//            [--terrain-uv R] [--near-radius U] [--no-lod] [--lod-dist D0,D1,D2] [--no-nm] [--no-blend]
//            [--foliage-wrap W] [--grade-mid M] [--no-tex] [--stats] [--eye H] [--pick X Y]... [--no-heuristic-skips]
//            [--no-glowmap]   (T-INTROVIS: uniform EMIT on glow-mapped statics, the pre-T-INTROVIS shading)
//            [--vs-legacy]   (T-V3: pre-T-V3 litnm vertex maths, renormalised tangent frame; default = current shaders)
//            [--mesh-overlay meshes_lodblk.osk] [--lodblk-off]   (T-D1: extra mesh pak after meshes.osk, e.g. the LOD
//            blocks with v1.5 levels; with --mesh-lod-px they use their levels unless --lodblk-off)
//            [--pak P]...   (any mesh or texture pak mounted after textures.osk, in the runtime's mount order, the last
//            one wins: e.g. actors_static.osk + actors_static_tex.osk, whose copies the game uses over meshes/textures)
//            [--no-tree-lod] [--no-watr]   (v1.4 landscape data: tree LOD billboards, WATR water parameters)
//            [--no-tree-fade]   (T-GLITCH3: foliage near-camera opacity fade off, A/B)
//            [--grass [--grass-spacing U] [--grass-radius U]]   (v1.4 OSKG procedural grass, reference expansion)
//            [--measure-tiling GX GY]   (terrain UV scale experiment, see docs/visual/TERRAIN_UV.md)
//   --fov is Skyrim's fDefaultWorldFOV (horizontal degrees at 4:3, Hor+), default 65, as the game camera.
// Paks read from DIR: world_tamriel.osk, meshes.osk, textures.osk; weather from DIR/env_dump.txt.
#include "pak_view.h"
#include "png_io.h"
#include "shade.h"
#include "tex_decode.h"
#include "weather.h"
#include "gfx/gfx_gamma.h"
#include "gfx/gfx_meshlod.h" /* T-E6 per-mesh LOD selection, shared with the renderer */

#include <osk/hash.h>
#include <osk/landscape.h>
#include <osk/mesh.h>
#include <osk/snow.h>
#include <osk/texture.h>
#include <osk/world.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <tuple>
#include <string>
#include <unordered_map>
#include <vector>

using namespace osk;

namespace {

static float half_to_float(u16 h) {
    u32 s = (h >> 15) & 1, e = (h >> 10) & 31, m = h & 1023;
    float v;
    if (e == 0) v = std::ldexp((float)m, -24);
    else if (e == 31) v = m ? NAN : INFINITY;
    else v = std::ldexp((float)(m | 1024), (int)e - 25);
    return s ? -v : v;
}

// ---------------------------------------------------------------- camera (mirrors game/camera.c)
struct Camera {
    V3 pos;
    float yaw, pitch;  // radians; yaw 0 = +Y (north), clockwise towards +X
    float fov_4_3;     // Skyrim fDefaultWorldFOV, horizontal at 4:3
    float znear = 15.f, zfar = 131072.f * 2.f;  // settings.c z_near; far doubled so LOD is not clipped
    int w, h;
    V3 fwd, right, up;
    float tan_x, tan_y;
    void setup() {
        fwd = norm(v3(std::sin(yaw) * std::cos(pitch), std::cos(yaw) * std::cos(pitch), std::sin(pitch)));
        right = norm(cross(fwd, v3(0, 0, 1)));
        up = cross(right, fwd);
        tan_y = std::tan(fov_4_3 * 0.5f) * 0.75f;  // Hor+: vertical fov fixed from the 4:3 value
        tan_x = tan_y * (float)w / (float)h;
    }
    V3 to_cam(V3 p) const { V3 d = p - pos; return v3(dot(d, right), dot(d, up), dot(d, fwd)); }
    // D3D-style clip space (D-007): x/w, y/w in [-1,1], z in [0,w]. Returns length(clip.xyz) for fog.
    float clip_len(V3 c) const {
        float cx = c.x / tan_x, cy = c.y / tan_y;
        float a = zfar / (zfar - znear);
        float cz = c.z * a - znear * a;
        return std::sqrt(cx * cx + cy * cy + cz * cz);
    }
    V3 world_dir(float px, float py) const {
        float nx = (px / w) * 2.f - 1.f, ny = 1.f - (py / h) * 2.f;
        return norm(fwd + right * (nx * tan_x) + up * (ny * tan_y));
    }
};

// ---------------------------------------------------------------- programs
enum Prog {
    P_LIT,       // lit_v + lit_f / lit_at_f
    P_FOLIAGE,   // foliage_v + lit_at_f
    P_LOD,       // lod_v + lit_f / lit_at_f
    P_LITNM,     // litnm_v + litnm_f (litnm_spec when spec)
    P_TERRAIN,   // terrain_v + terrain_f
    P_LODMSN,    // lodmsn_v + lodmsn_f
    P_EFFECT,    // effect_v + effect_f (alpha blend, fog lerp)
    P_EFFECT_ADD, // effect_v + effect_add_f (additive, fog fade)
    P_WATER     // water_v + water_f (flat normal: no WATR/normal texture data yet)
};
static const char *prog_name[] = {"lit", "foliage", "lod", "litnm", "terrain", "lodmsn", "effect", "effect_add", "water"};

constexpr int NV = 24;
struct Vert {
    V3 c;         // camera space
    float v[NV];  // varyings (layout per program, see Raster::shade)
};

struct Frame {
    int w, h;
    std::vector<float> rgb, depth;
    std::vector<int> id;  // draw id per pixel (debug --pick)
    // T-ALPHA --talpha-stats: Vita program class of the visible surface per pixel (TA_C_*) and the alpha-test-only depth
    // (the depth an early alpha-test depth pre-pass would leave before any opaque draw)
    std::vector<u8> cls;
    std::vector<float> atdepth;
};

// T-ALPHA pixel classes = the Vita fragment program family that shades the visible surface (gfx_resource.c abi_pair)
enum { TA_C_SKY, TA_C_TERRAIN, TA_C_LIT, TA_C_LITNM, TA_C_LITNM_SPEC, TA_C_LOD, TA_C_LODMSN, TA_C_AT, TA_C_AT_SOLID,
       TA_C_OTHER, TA_C_N };
static const char *const ta_cls_name[TA_C_N] = {"sky", "terrain", "lit", "litnm", "litnm_spec", "lod", "lodmsn",
                                                "alpha-test(cutout)", "alpha-test(never discards)", "other"};
struct TAStats {
    // [0] cutout alpha-test submeshes, [1] alpha-test submeshes whose test never discards (TA_C_AT_SOLID)
    u64 pt_frag[2] = {}, pt_pass[2] = {};          // fragments passing the scene depth test (shaded as punch-through)
    u64 pt_early_frag[2] = {}, pt_early_pass[2] = {}; // same against the alpha-test-only depth (early depth pre-pass)
    u64 hidden[2][TA_C_N] = {};                    // opaque pixels (by class) covered later by a solid alpha-test texel
    u64 at_draws[2] = {}, at_tris[2] = {};
    u64 split_tris = 0, split_frag = 0, split_vis_hidden = 0; // solid triangles of cutout submeshes: tris, PT fragments,
                                                              // opaque pixels hidden behind them
};

// T-ACORE --acore-gate: per mip-0 texel of one alpha-tested texture, the smallest alpha of its neighbourhood (an opaque
// core may only contain texels whose neighbourhood stays above the alpha reference), plus the same per grid cell.
struct CoreMask {
    int w = 0, h = 0;
    std::vector<u8> texel;
    u8 at(float u, float v, int cell) const;
    std::map<int, std::vector<u8>> cells; // cell size (texels) -> smallest texel value per cell
};
u8 CoreMask::at(float u, float v, int cell) const {
    int x = (int)std::floor(u * w), y = (int)std::floor(v * h);
    x = ((x % w) + w) % w; y = ((y % h) + h) % h;
    if (cell <= 1) return texel[(size_t)y * w + x];
    const int cw = (w + cell - 1) / cell;
    return cells.at(cell)[(size_t)(y / cell) * cw + x / cell];
}

struct DrawState {
    const CoreMask *core = nullptr; // T-ACORE
    Prog prog = P_LIT;
    const Texture *tex[5] = {};
    bool alpha_test = false;
    float alpha_ref = 0.5f;
    bool two_sided = false;
    bool blend = false;
    int src = 6, dst = 7;  // NiAlphaProperty blend functions
    bool zwrite = true;
    bool spec = false;
    V3 snow_col = v3(0, 0, 0);
    int snow = 0;  // T-SNOW: 0 = none, else the --snow-mode value
    V3 spec_color = v3(0, 0, 0);
    float gloss = 30.f;
    int id = -1;
    int vcls = -1;  // T-ALPHA: TA_C_* of the Vita program (-1 = derived from prog / alpha_test)
    bool at_solid = false; // T-ALPHA: alpha-tested, but the test never discards (texture alpha * opacity > ref everywhere)
    bool glow = false;     // T-INTROVIS: *_glow_f (tex[2] = glow map, emissive EMIT * glow instead of EMIT)
    V3 emit = v3(0, 0, 0);
};

static int ta_class(const DrawState &s);

static float blend_factor(int f, const float s[4], const float d[3], int ch) {
    switch (f) {
    case 0: return 1.f;
    case 1: return 0.f;
    case 2: return s[ch];
    case 3: return 1.f - s[ch];
    case 4: return d[ch];
    case 5: return 1.f - d[ch];
    case 6: return s[3];
    case 7: return 1.f - s[3];
    case 8: return 1.f;  // destination alpha: the Vita target is RGBA8 with alpha cleared to 1 [assumed]
    case 9: return 0.f;
    case 10: return ch < 3 ? std::min(s[3], 0.f) : 1.f;  // 1 - dst alpha = 0
    default: return 1.f;
    }
}

// Water material block. Defaults = the pre-v1.4 stand-in (no OSKQ table); with an OSKQ water table (contract v1.4) the
// WATR values of the cell's water type are used (see Viewer::water_params for the mapping, an approximation of Skyrim's
// water shader: depth fog over the scene behind the surface, fresnel reflection of the reflection colour, sun specular).
struct WaterParams {
    V3 shallow = v3(0.12f, 0.19f, 0.19f), deep = v3(0.04f, 0.08f, 0.09f), refl = v3(0.6f, 0.7f, 0.8f);
    float r0 = 0.1f, min_alpha = 0.55f, refl_amount = 0.8f, spec_power = 250.f, spec_scale = 1.f;
    bool watr = false;                                   // parameters come from a WATR record
    float fog_near = 0.f, fog_far = 1.f, fog_amount = 1.f; // depth fog through the water (units along the view ray)
};

struct Raster {
    WaterParams water;
    mutable float water_thick = 1e30f;  // P_WATER: distance from the water surface to the scene behind it (view ray)
    Frame *fb;
    const Camera *cam;
    const ShFrame *F;
    u64 tris_in = 0, tris_drawn = 0, pixels = 0;
    u64 prog_tris[9] = {};
    bool ta = false;  // T-ALPHA --talpha-stats counters
    int core_mode = 0, core_cell = 0; // T-ACORE: 1 = only opaque-core fragments, 2 = only the rest; cell size in texels
    std::vector<u64> *core_px = nullptr; // T-ACORE: PT fragments per draw id
    bool ta_tri_solid = false; // the triangle being drawn is a never-discards triangle of a cutout submesh
    TAStats ta_st;

    void project(const Vert &v, float &sx, float &sy) const {
        float inv = 1.f / v.c.z;
        float ndc_x = v.c.x * inv / cam->tan_x;
        float ndc_y = v.c.y * inv / cam->tan_y;
        sx = (ndc_x * 0.5f + 0.5f) * fb->w;
        sy = (0.5f - ndc_y * 0.5f) * fb->h;
    }

    static Vert lerp(const Vert &a, const Vert &b, float t) {
        Vert r;
        r.c = a.c + (b.c - a.c) * t;
        for (int i = 0; i < NV; i++) r.v[i] = a.v[i] + (b.v[i] - a.v[i]) * t;
        return r;
    }

    void tri(const Vert &a, const Vert &b, const Vert &c, const DrawState &s) {
        tris_in++;
        const float zn = cam->znear;
        const Vert *in[3] = {&a, &b, &c};
        Vert poly[4];
        int n = 0;
        for (int i = 0; i < 3; i++) {
            const Vert &p = *in[i], &q = *in[(i + 1) % 3];
            bool pin = p.c.z >= zn, qin = q.c.z >= zn;
            if (pin) poly[n++] = p;
            if (pin != qin) poly[n++] = lerp(p, q, (zn - p.c.z) / (q.c.z - p.c.z));
        }
        if (n < 3) return;
        draw(poly[0], poly[1], poly[2], s);
        if (n == 4) draw(poly[0], poly[2], poly[3], s);
    }

    static int mip_for(const Texture *t, float lod_texels_per_px_log2_base, const Texture *t0) {
        if (!t || !t0) return 0;
        float l = lod_texels_per_px_log2_base + std::log2((float)t->w / (float)t0->w);
        return l > 0 ? (int)l : 0;
    }

    void draw(const Vert &a, const Vert &b, const Vert &c, const DrawState &s) {
        float ax, ay, bx, by, cx, cy;
        project(a, ax, ay); project(b, bx, by); project(c, cx, cy);
        float area = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);
        if (std::fabs(area) < 1e-6f) return;
        // Converted meshes and terrain wind CCW around outward normals (INTERFACES.md): front faces have area < 0 here.
        if (!s.two_sided && area > 0) return;
        int x0 = std::max(0, (int)std::floor(std::min({ax, bx, cx})));
        int x1 = std::min(fb->w - 1, (int)std::ceil(std::max({ax, bx, cx})));
        int y0 = std::max(0, (int)std::floor(std::min({ay, by, cy})));
        int y1 = std::min(fb->h - 1, (int)std::ceil(std::max({ay, by, cy})));
        if (x0 > x1 || y0 > y1) return;
        tris_drawn++;
        prog_tris[s.prog]++;
        float iz[3] = {1.f / a.c.z, 1.f / b.c.z, 1.f / c.c.z};
        // texture LOD per triangle: log2 of texels per pixel (uv in v[0], v[1] for every program)
        float lodl = 0;
        const Texture *t0 = s.tex[0];
        if (t0 && t0->w) {
            float uv_area = std::fabs((b.v[0] - a.v[0]) * (c.v[1] - a.v[1]) - (b.v[1] - a.v[1]) * (c.v[0] - a.v[0])) * t0->w * t0->h;
            float ratio = uv_area / std::fabs(area);
            if (ratio > 1) lodl = 0.5f * std::log2(ratio);
        }
        int mips[5];
        for (int i = 0; i < 5; i++) mips[i] = mip_for(s.tex[i], lodl, t0);
        float inv_area = 1.f / area;
        float var[NV];
        for (int y = y0; y <= y1; y++) {
            float py = y + 0.5f;
            for (int x = x0; x <= x1; x++) {
                float px = x + 0.5f;
                float w0 = ((bx - px) * (cy - py) - (by - py) * (cx - px)) * inv_area;
                float w1 = ((cx - px) * (ay - py) - (cy - py) * (ax - px)) * inv_area;
                float w2 = 1.f - w0 - w1;
                if (w0 < 0 || w1 < 0 || w2 < 0) continue;
                float zi = w0 * iz[0] + w1 * iz[1] + w2 * iz[2];
                float z = 1.f / zi;
                const size_t pix = (size_t)y * fb->w + x;
                float &dz = fb->depth[pix];
                const bool at_count = ta && s.alpha_test && s.zwrite && !s.blend;
                if (z >= dz && !(at_count && z < fb->atdepth[pix])) continue;
                float p0 = w0 * iz[0] * z, p1 = w1 * iz[1] * z, p2 = w2 * iz[2] * z;
                for (int i = 0; i < NV; i++) var[i] = p0 * a.v[i] + p1 * b.v[i] + p2 * c.v[i];
                if (core_mode && s.alpha_test) { // T-ACORE: cut the cutout fragments into the opaque core and the rim
                    const bool in_core = s.core && s.core->at(var[0], var[1], core_cell) * var[5] > s.alpha_ref * 255.f + 2.f;
                    if (in_core != (core_mode == 1)) continue;
                }
                float out[4];
                if (s.prog == P_WATER) {
                    // view-ray length / view z at this pixel (perspective-correct camera-space position)
                    V3 cp = a.c * p0 + b.c * p1 + c.c * p2;
                    float k = std::sqrt(dot(cp, cp)) / std::max(1e-3f, cp.z);
                    water_thick = dz >= 1e29f ? 1e30f : (dz - z) * k;
                }
                const bool shaded = shade(s, var, mips, out);
                if (at_count) {
                    float &ad = fb->atdepth[pix];
                    const int so = s.at_solid;
                    if (z < ad) { ta_st.pt_early_frag[so]++; if (shaded) { ta_st.pt_early_pass[so]++; ad = z; } }
                    if (z < dz) { ta_st.pt_frag[so]++; if (core_px) { if (core_px->size() <= (size_t)s.id) core_px->resize(s.id + 1); (*core_px)[s.id]++; } if (shaded) ta_st.pt_pass[so]++; if (ta_tri_solid) ta_st.split_frag++; }
                }
                if (z >= dz || !shaded) continue;
                if (ta && s.zwrite && !s.blend) {
                    const int c2 = ta_class(s);
                    u8 &pc = fb->cls[pix];
                    if ((c2 == TA_C_AT || c2 == TA_C_AT_SOLID) && pc != TA_C_AT && pc != TA_C_AT_SOLID && pc != TA_C_SKY)
                    {
                        ta_st.hidden[c2 == TA_C_AT_SOLID][pc]++;
                        if (ta_tri_solid) ta_st.split_vis_hidden++;
                    }
                    pc = (u8)c2;
                }
                float *o = &fb->rgb[((size_t)y * fb->w + x) * 3];
                if (s.blend) {
                    float d[3] = {o[0], o[1], o[2]};
                    for (int ch = 0; ch < 3; ch++) {
                        float r = out[ch] * blend_factor(s.src, out, d, ch) + d[ch] * blend_factor(s.dst, out, d, ch);
                        o[ch] = r > 1.f ? 1.f : r;  // RGBA8 target saturates
                    }
                } else {
                    o[0] = out[0]; o[1] = out[1]; o[2] = out[2];
                }
                if (s.zwrite) dz = z;
                if (!fb->id.empty() && (s.zwrite || s.blend)) fb->id[(size_t)y * fb->w + x] = s.id;
                pixels++;
            }
        }
    }

    static inline V3 vv3(const float *v) { return v3(v[0], v[1], v[2]); }
    static inline V3 sample3(const Texture *t, float u, float v, int mip, float *alpha = nullptr) {
        float o[4] = {1, 1, 1, 1};
        if (t) t->sample(u, v, mip, o);
        if (alpha) *alpha = o[3];
        return v3(o[0], o[1], o[2]);
    }

    // T-SNOW (osk/snow.h): v[20..22] = lit snow colour, v[23] = weight; c = the lit surface colour, d = its diffuse.
    static V3 snow(const DrawState &s, const float *v, V3 d, V3 c) {
        if (!s.snow) return c;
        if (s.snow == 4) { const float w = sat(v[23]); return v3(w, w, w); } // weight as grey (debug)
        float w = v[23];
        if (s.snow == 3) w = sat((w + (d.x + d.y + d.z) * (1.f / 3.f) - 0.75f) * 4.f + 0.5f); // candidate C
        if (s.snow == 2) return c + vv3(v + 20) * w;                           // candidate B: additive only
        return c * (1.f - w) + vv3(v + 20) * w;                                // candidate A: blend by the vertex weight
    }

    // Fragment programs. Returns false on discard.
    bool shade(const DrawState &s, const float *v, const int *mips, float out[4]) const {
        V3 c;
        float a = 1.f;
        switch (s.prog) {
        case P_LIT: case P_FOLIAGE: case P_LOD: {  // lit_f / lit_at_f: uv0-1 light2-5 fog6-9
            float da;
            V3 d = sample3(s.tex[0], v[0], v[1], mips[0], &da);
            a = da * v[5];
            if (s.alpha_test && a <= s.alpha_ref) return false;
            V3 l = vv3(v + 2);
            if (s.glow) { // lit_glow_f: vc taken as 1, clamped
                l = l + mul(s.emit, sample3(s.tex[2], v[0], v[1], mips[2]) - v3(1, 1, 1));
                l = v3(std::max(l.x, 0.f), std::max(l.y, 0.f), std::max(l.z, 0.f));
            }
            c = sh_grade(*F, sh_apply_fog(snow(s, v, d, mul(d, l)), vv3(v + 6), v[9]));
        } break;
        case P_LITNM: {  // litnm_f / litnm_spec_f: uv0-1 amb2-5 vc6-8 sunTS9-11 fog12-15 halfTS16-18
            float da, na;
            V3 d = sample3(s.tex[0], v[0], v[1], mips[0], &da);
            V3 nm = s.tex[1] ? sample3(s.tex[1], v[0], v[1], mips[1], &na) : v3(0.5f, 0.5f, 1.f);
            if (!s.tex[1]) na = 1.f;
            V3 n = norm(nm * 2.f - v3(1, 1, 1));
            V3 direct = F->sun_color * sat(dot(n, vv3(v + 9)));
            if (s.snow == 5) d = d + (s.snow_col - d) * sat(dot(n, vv3(v + 20)) + v[23]); // T-SNOW litnm_snow_f
            if (s.glow) direct = direct + mul(s.emit, sample3(s.tex[2], v[0], v[1], mips[2]) - v3(1, 1, 1)); // litnm_glow_f
            c = mul(d, vv3(v + 2) + mul(vv3(v + 6), direct));
            if (s.spec) {
                float nh = sat(dot(n, norm(vv3(v + 16))));
                float sp = std::pow(nh, s.gloss) * na;
                c = c + mul(F->sun_color, s.spec_color) * sp;
            }
            a = da * v[5];
            if (s.alpha_test && a <= s.alpha_ref) return false;
            c = sh_grade(*F, sh_apply_fog(s.snow == 5 ? c : snow(s, v, d, c), vv3(v + 12), v[15]));
        } break;
        case P_TERRAIN: {  // terrain_f: uv0-1 light2-4 weights5-8 fog9-12
            float w0 = 1.f - (v[5] + v[6] + v[7] + v[8]);  // unclamped (T-INTROVIS raw-sum layer model)
            V3 acc = v3(0, 0, 0);
            float wl[5] = {w0, v[5], v[6], v[7], v[8]};
            for (int l = 0; l < 5; l++) {
                if (wl[l] == 0.f) continue;
                acc = acc + sample3(s.tex[l] ? s.tex[l] : nullptr, v[0], v[1], mips[l]) * wl[l];
            }
            c = sh_grade(*F, sh_apply_fog(mul(acc, vv3(v + 2)), vv3(v + 9), v[12]));
            static const bool red = std::getenv("OSK_VIEW_TERR_RED") != nullptr;  // T-INTROVIS debug: where terrain is visible
            if (red) c = v3(1.f, 0.f, 0.f);
        } break;
        case P_LODMSN: {  // lodmsn_f: uv0-1 amb2-4 suncol5-7 suntex8-10 fog11-14
            V3 d = sample3(s.tex[0], v[0], v[1], mips[0]);
            V3 n = s.tex[1] ? sample3(s.tex[1], v[0], v[1], mips[1]) * 2.f - v3(1, 1, 1) : v3(0, 1, 0);  // (x, z, y) order
            c = mul(d, vv3(v + 2) + vv3(v + 5) * sat(dot(n, vv3(v + 8))));
            c = sh_grade(*F, sh_apply_fog(c, vv3(v + 11), v[14]));
        } break;
        case P_EFFECT: case P_EFFECT_ADD: {  // effect_f / effect_add_f: uv0-1 colour2-5 fog6-9
            float ta;
            V3 t = sample3(s.tex[0], v[0], v[1], mips[0], &ta);
            c = mul(t, vv3(v + 2));
            a = ta * v[5];
            if (s.alpha_test && a <= s.alpha_ref) return false;
            if (s.prog == P_EFFECT_ADD) c = sh_grade(*F, c) * (1.f - v[9]);
            else c = sh_grade(*F, sh_apply_fog(c, vv3(v + 6), v[9]));
        } break;
        case P_WATER: {  // water_f with n = up (no normal texture): eye3-5 (camera - world), fog6-9
            const WaterParams &W = water;
            V3 n = v3(0, 0, 1), vdir = norm(vv3(v + 3));
            float x = 1.f - sat(dot(n, vdir)), x2 = x * x;
            float f = W.r0 + (1.f - W.r0) * x2 * x2 * x;
            V3 amb = v3(F->ambient[0][2] + F->ambient[0][3], F->ambient[1][2] + F->ambient[1][3], F->ambient[2][2] + F->ambient[2][3]);
            V3 rr = n * (2.f * dot(n, vdir)) - vdir;
            if (W.watr) {
                // depth fog through the water column behind the surface, then fresnel reflection on top
                float fogf = sat((water_thick - W.fog_near) / std::max(1.f, W.fog_far - W.fog_near)) * W.fog_amount;
                c = mul(lerp3(W.shallow, W.deep, fogf), amb + F->sun_color * sat(dot(n, F->sun_dir)));
                c = lerp3(c, W.refl, f * W.refl_amount);
                c = c + F->sun_color * (std::pow(sat(dot(rr, F->sun_dir)), W.spec_power) * W.spec_scale);
                a = std::max(W.min_alpha, fogf);
                a = a + (1.f - a) * f * W.refl_amount;
            } else {
                c = mul(lerp3(W.shallow, W.deep, f), amb + F->sun_color * sat(dot(n, F->sun_dir)));
                c = lerp3(c, W.refl, f * W.refl_amount);
                c = c + F->sun_color * (std::pow(sat(dot(rr, F->sun_dir)), W.spec_power) * W.spec_scale);
                a = W.min_alpha + (1.f - W.min_alpha) * f;
            }
            c = sh_grade(*F, sh_apply_fog(c, vv3(v + 6), v[9]));
        } break;
        }
        out[0] = c.x; out[1] = c.y; out[2] = c.z; out[3] = a;
        return true;
    }
};

// ---------------------------------------------------------------- scene
struct Options {
    bool use_tex = true, nm = true, lod = true, blend = true, stats = false;
    bool tree_lod = true, watr = true;  // v1.4 landscape data (--no-tree-lod, --no-watr)
    bool glowmap = true;                // T-INTROVIS: *_glow_f glow-map statics (--no-glowmap = pre-T-INTROVIS uniform EMIT)
    bool grass = false;                 // --grass: expand the OSKG description near the camera (B6 reference algorithm)
    float grass_spacing = 0.f, grass_radius = 0.f;  // 0 = OskGrassHeader recommended values
    bool grass_match = false;           // --grass-match-density: probability x (spacing / 20)^2 (Skyrim's instance count)
    bool heuristics = true;      // E2 name/alpha skip heuristics (--no-heuristic-skips: trust converter v1.3 flags only)
    float terrain_uv = 24.f;     // texture repeats per cell side = 12 per quadrant (docs/visual/TERRAIN_UV.md)
    float near_radius = 4096.f;  // litnm tier radius (SKYRIM_RENDERING.md tiers: initially 1 cell)
    float foliage_wrap = 0.5f;   // soft-light wrap fallback when the material has no OSK_MAT_SOFT_LIGHT (v1.3 param_h[0])
    // split distances L8->L4, L16->L8, L32->L16 (block-centre distance). Skyrim LE in-game LOD uses L4/8/16
    // (fBlockLevel0Distance 20480, fBlockLevel1Distance 32768); L32 is the world-map level, so always split it.
    float lod_dist[3] = {20480.f, 32768.f, 1e9f};
    bool vs_legacy = false;      // T-V3 --vs-legacy: renormalised NM tangent frame (pre-T-V3 litnm_v / litnm_spec_v)
    bool tree_near_fade = true;  // T-GLITCH3 --no-tree-fade: foliage opacity fade within 16..64 units of the camera off
    float mesh_lod_px = 0.f;     // T-E6 --mesh-lod-px: per-mesh LOD (osk/mesh.h v1.5) threshold in pixels; 0 = full detail
    bool lodblk_lod = true;      // T-D1: distant LOD blocks use their v1.5 levels too when they have them
                                 // (meshes_lodblk.osk via --mesh-overlay); --lodblk-off = full detail (runtime A/B)
    bool talpha = false;         // T-ALPHA --talpha-stats: alpha-tested submeshes drawn after every opaque draw (Vita pass
                                 // order) + pixel counters
    int at_pass = 0;             // T-ACORE: 0 = whole alpha-test pass, 1 = never-discards draws only, 2 = cutout draws only
    bool acore = false, acore_foliage = false; int acore_margin = 2, acore_mips = 3; // T-ACORE --acore-gate
    bool at_f2b = false;         // T-ALPHA --at-order f2b: alpha-test pass in 16 log2 distance bands first (else state order)
};

static int ta_class(const DrawState &s) {
    if (s.alpha_test) return s.at_solid ? TA_C_AT_SOLID : TA_C_AT;
    if (s.vcls >= 0) return s.vcls;
    switch (s.prog) {
    case P_TERRAIN: return TA_C_TERRAIN;
    case P_LIT: case P_FOLIAGE: return TA_C_LIT;
    case P_LITNM: return s.spec ? TA_C_LITNM_SPEC : TA_C_LITNM;
    case P_LOD: return TA_C_LOD;
    case P_LODMSN: return TA_C_LODMSN;
    default: return TA_C_OTHER;
    }
}

struct DeferredDraw {
    float dist;
    u64 key; u32 form; bool lod;
    const OskMeshHeader *m;
    const float *wm;
    u32 sub;
    u32 lod_level;
    const OskSnowParam *snow;
};

struct DrawRec { u64 mesh_key; u32 sub; u32 flags; int prog; u8 src, dst, aref; u32 form; u64 dkey = 0, nkey = 0; float emit[4] = {}; float alpha = 1;
                 float rpx = -1.f; int vcls = -1; };  // T-ALPHA: projected mesh-sphere radius (px), Vita program class

struct Viewer {
    PakSet paks;
    std::vector<DrawRec> recs;
    std::vector<u32> rec_tris; // T-ACORE: triangles of each recs entry
    u64 cur_mesh_key = 0; u32 cur_form = 0;
    const OskSnowParam *cur_snow = nullptr;                      // T-SNOW: of the ref being drawn (null = none)
    std::unordered_map<u32, const OskSnowParam *> snow_table;    // base form -> parameters
    int snow_mode = 5;                                           // --snow-mode: 1 blend, 2 additive, 3 per pixel, 4 weight, 5 tangent space
    u64 snow_draws = 0;
    u32 cur_lod = 0; const OskMeshLodTable *cur_lod_table = nullptr; u64 mesh_lod_draws[2] = {}, mesh_lod_tris_saved = 0; // T-E6
    Options opt;
    ShFrame F;
    std::unordered_map<u64, Texture> texcache;
    u64 missing_tex = 0, missing_mesh = 0, skipped_effect = 0, blended_draws = 0, nm_draws = 0, skipped_refraction = 0, skipped_fx = 0;
    std::unordered_map<u64, bool> fx_cache;
    bool is_fx_mesh(u64 key) {
        auto it = fx_cache.find(key);
        if (it != fx_cache.end()) return it->second;
        bool fx = false;
        for (PakView *pv : paks.paks)
            if (const OskPakEntry *e = pv->find(key)) { fx = std::strncmp(pv->name(e), "meshes/effects/", 15) == 0; break; }
        return fx_cache[key] = fx;
    }
    std::vector<DeferredDraw> deferred;
    std::vector<DeferredDraw> at_deferred;  // T-ALPHA --talpha-stats: alpha-tested submeshes, drawn after the opaque passes
    std::unordered_map<u64, bool> at_solid_cache; // T-ALPHA: (mesh key, submesh) -> the alpha test never discards
    std::unordered_map<u64, u32> at_table;        // T-ALPHA --atsolid FILE: mesh key -> material mask (osk/atsolid.h)
    bool at_table_on = false;
    std::unordered_map<u64, std::vector<u8>> at_tri_cache; // T-ALPHA: per-triangle "never discards" of a cutout submesh
    std::vector<u8> cur_tri_solid;                // T-ALPHA: per-triangle flags of the submesh being drawn
    // T-ALPHA: true when lit_at_f's test (texture alpha * opacity <= ref -> discard) can never discard on this submesh:
    // for every triangle, the minimum alpha over its UV bounding box (+1 texel for bilinear taps, wrapped) at every mip
    // level, times the smallest per-vertex opacity of the triangle (varying v[alpha_slot]: vertex alpha * material
    // alpha, or the material alpha for foliage / LOD), is above alpha_ref. Conservative (box >= footprint).
    bool at_never_discards(u64 mesh_key, u32 si, const Texture *t, const std::vector<Vert> &vs, const u16 *ib, u32 n,
                           u32 vcount, u8 aref, int alpha_slot) {
        const u64 ck = mesh_key * 1315423911ull ^ si;
        auto it = at_solid_cache.find(ck);
        if (it != at_solid_cache.end()) return it->second;
        bool solid = t && t->w > 0;
        const float ref = aref / 255.f;
        std::vector<u8> &tf = at_tri_cache[ck];
        tf.assign(n / 3, 0);
        for (u32 i = 0; t && t->w > 0 && i + 2 < n; i += 3) {
            const u16 *tr = ib + i;
            if (tr[0] >= vcount || tr[1] >= vcount || tr[2] >= vcount) continue;
            bool tsolid = true;
            float va = std::min({vs[tr[0]].v[alpha_slot], vs[tr[1]].v[alpha_slot], vs[tr[2]].v[alpha_slot]});
            if (va <= ref) { solid = false; continue; }
            float u0 = std::min({vs[tr[0]].v[0], vs[tr[1]].v[0], vs[tr[2]].v[0]});
            float u1 = std::max({vs[tr[0]].v[0], vs[tr[1]].v[0], vs[tr[2]].v[0]});
            float v0 = std::min({vs[tr[0]].v[1], vs[tr[1]].v[1], vs[tr[2]].v[1]});
            float v1 = std::max({vs[tr[0]].v[1], vs[tr[1]].v[1], vs[tr[2]].v[1]});
            for (int l = 0; tsolid && l < t->mips; l++) {
                const int W = t->lw[l], H = t->lh[l];
                const u8 *px = t->level[l].data();
                int x0 = (int)std::floor(u0 * W) - 1, x1 = (int)std::ceil(u1 * W) + 1;
                int y0 = (int)std::floor(v0 * H) - 1, y1 = (int)std::ceil(v1 * H) + 1;
                if (x1 - x0 >= W) { x0 = 0; x1 = W - 1; }
                if (y1 - y0 >= H) { y0 = 0; y1 = H - 1; }
                u8 amin = 255;
                for (int y = y0; y <= y1 && amin; y++) {
                    const int yy = ((y % H) + H) % H;
                    for (int x = x0; x <= x1; x++) {
                        const u8 a = px[(yy * W + ((x % W) + W) % W) * 4 + 3];
                        if (a < amin) amin = a;
                    }
                }
                if (amin / 255.f * va <= ref) tsolid = false;
            }
            tf[i / 3] = tsolid;
            if (!tsolid) solid = false;
        }
        return at_solid_cache[ck] = solid;
    }
    std::unordered_map<u64, CoreMask> core_cache; // T-ACORE
    const CoreMask *core_mask(u64 key, const Texture *t) {
        if (!t || !t->w) return nullptr;
        auto it = core_cache.find(key);
        if (it != core_cache.end()) return &it->second;
        CoreMask &c = core_cache[key];
        c.w = t->w; c.h = t->h;
        // separable wrapped minimum filter of a level over +-R texels
        auto erode = [](const std::vector<u8> &a, int W, int H, int R) {
            std::vector<u8> b(a.size(), 255), o(a.size(), 255);
            for (int y = 0; y < H; y++) for (int x = 0; x < W; x++)
                for (int d = -R; d <= R; d++) b[(size_t)y * W + x] = std::min(b[(size_t)y * W + x], a[(size_t)y * W + ((x + d) % W + W) % W]);
            for (int y = 0; y < H; y++) for (int x = 0; x < W; x++)
                for (int d = -R; d <= R; d++) o[(size_t)y * W + x] = std::min(o[(size_t)y * W + x], b[(size_t)(((y + d) % H + H) % H) * W + x]);
            return o;
        };
        for (int l = 0; l < std::min(t->mips, opt.acore_mips); l++) {
            const int W = t->lw[l], H = t->lh[l];
            std::vector<u8> a((size_t)W * H);
            for (size_t i = 0; i < a.size(); i++) a[i] = t->level[l][i * 4 + 3];
            a = erode(a, W, H, l ? 1 : opt.acore_margin);
            if (!l) { c.texel = a; continue; }
            for (int y = 0; y < c.h; y++) for (int x = 0; x < c.w; x++) {
                u8 &d = c.texel[(size_t)y * c.w + x];
                d = std::min(d, a[(size_t)std::min(H - 1, y >> l) * W + std::min(W - 1, x >> l)]);
            }
        }
        for (int cell : {4, 8, 16, 32}) {
            const int cw = (c.w + cell - 1) / cell, ch = (c.h + cell - 1) / cell;
            std::vector<u8> &o = c.cells[cell];
            o.assign((size_t)cw * ch, 255);
            for (int y = 0; y < c.h; y++) for (int x = 0; x < c.w; x++) {
                u8 &d = o[(size_t)(y / cell) * cw + x / cell];
                d = std::min(d, c.texel[(size_t)y * c.w + x]);
            }
        }
        return &c;
    }
    // T-ACORE --acore-gate: punch-through fragments of the alpha-test pass now, and with every cutout fragment inside an
    // opaque core (cells of 1 = texel-exact upper bound .. 32 texels) moved to the opaque pass.
    void acore_gate(Raster &r, const Camera &cam) {
        Frame &fb = *r.fb;
        const double S = (double)fb.w * fb.h;
        const std::vector<DeferredDraw> list = at_deferred;
        const u64 other = r.ta_st.pt_frag[0];
        auto pass = [&](int at_pass, int mode, int cell) {
            TAStats &t = r.ta_st;
            t = TAStats();
            at_deferred = list; opt.at_pass = at_pass; r.core_mode = mode; r.core_cell = cell;
            flush_alpha_test(r, cam);
            opt.at_pass = 0; r.core_mode = 0;
            return t;
        };
        auto total = [](const u64 (&a)[TA_C_N]) { u64 n = 0; for (u64 v : a) n += v; return n; };
        pass(1, 0, 0); // never-discards draws: already opaque at run time
        const Frame base = fb;
        std::vector<u64> px0, px1;
        r.core_px = &px0;
        const TAStats b = pass(2, 0, 0);
        std::printf("acore: baseline punch-through %.3f screens (alpha pass %.3f), hidden opaque %.3f, tree LOD / grass PT before it %.3f\n",
                    b.pt_frag[0] / S, b.pt_pass[0] / S, total(b.hidden[0]) / S, other / S);
        std::map<u64, std::pair<u64, u64>> by_mesh; // mesh -> PT fragments before / after (cell 8)
        for (size_t i = 0; i < px0.size(); i++) if (px0[i]) by_mesh[recs[i].mesh_key].first += px0[i];
        for (int cell : {1, 4, 8, 16, 32}) {
            fb = base;
            std::vector<u64> pxc;
            r.core_px = &pxc;
            const TAStats c = pass(2, 1, cell);
            px1.clear();
            r.core_px = &px1;
            const TAStats q = pass(2, 2, cell);
            if (cell == 8) for (size_t i = 0; i < px1.size(); i++) if (px1[i]) by_mesh[recs[i].mesh_key].second += px1[i];
            std::printf("acore: cell %2d texels: core fragments drawn %.3f, rim punch-through %.3f | saved %.3f screens, %.2f ms at 5.4 "
                        "ms/screen | opaque px hidden behind cores %.3f\n", cell, c.pt_frag[0] / S, q.pt_frag[0] / S,
                        (b.pt_frag[0] - (double)q.pt_frag[0]) / S, (b.pt_frag[0] - (double)q.pt_frag[0]) / S * 5.4, total(c.hidden[0]) / S);
            { // net of one more draw per visible draw of a split submesh and one more triangle per triangle of it, keeping
              // only the submeshes that pay at this pose (an oracle: an offline choice cannot do better)
                std::map<std::pair<u64, u32>, std::array<double, 3>> sub; // -> core fragments, visible draws, triangles
                for (size_t i = 0; i < pxc.size(); i++) if (pxc[i]) sub[{recs[i].mesh_key, recs[i].sub}][0] += pxc[i];
                for (size_t i = 0; i < px0.size(); i++)
                    if (px0[i]) {
                        auto it = sub.find({recs[i].mesh_key, recs[i].sub});
                        if (it == sub.end()) continue;
                        it->second[1] += 1;
                        it->second[2] += rec_tris[i];
                    }
                const double k = c.pt_frag[0] ? (b.pt_frag[0] - (double)q.pt_frag[0]) / c.pt_frag[0] : 0;
                for (double rate : {5.4, 1.6, 0.8}) {
                    double net = 0; int nd = 0, ns = 0;
                    for (auto &[key, v] : sub) {
                        const double g = v[0] * k / S * rate - v[1] * 8.5e-3 - v[2] * 11e-6;
                        if (g > 0) { net += g; nd += (int)v[1]; ns++; }
                    }
                    std::printf("acore:     net at %.1f ms/screen, best submeshes only: %.2f ms (%d submeshes, +%d draws)\n", rate, net, ns, nd);
                }
            }
        }
        std::vector<std::pair<double, u64>> top;
        for (auto &[k, v] : by_mesh) top.push_back({(double)v.first - (double)v.second, k});
        std::sort(top.rbegin(), top.rend());
        for (size_t i = 0; i < top.size() && i < 14; i++) {
            const char *name = "?";
            for (PakView *pv : paks.paks) if (const OskPakEntry *e = pv->find(top[i].second)) { name = pv->name(e); break; }
            const auto &v = by_mesh[top[i].second];
            std::printf("acore:   saved %.4f of %.4f  %s\n", top[i].first / S, v.first / S, name);
        }
        r.core_px = nullptr;
    }
    std::set<std::pair<int, int>> loaded_cells;  // terrain cells drawn at full detail
    // LOD culling of loaded cells (per-triangle centroid test) for the current draw
    bool cull_loaded = false;

    const Texture *texture(u64 key) {
        if (!opt.use_tex || !key) return nullptr;
        static const char *wt = std::getenv("OSK_VIEW_WHITE_TEX");  // T-INTROVIS debug: textures named here not resident
        if (wt) {
            for (PakView *pv : paks.paks)
                if (const OskPakEntry *e = pv->find(key)) { if (std::strstr(pv->name(e), wt)) return nullptr; break; }
        }
        auto it = texcache.find(key);
        if (it != texcache.end()) return it->second.w ? &it->second : nullptr;
        Texture &t = texcache[key];
        u32 size = 0;
        const u8 *p = paks.get(key, &size);
        if (!p || !decode_texture(p, size, t)) { missing_tex++; t.w = 0; return nullptr; }
        return &t;
    }

    bool in_loaded(V3 wp) const {
        int cx = (int)std::floor(wp.x / OSK_CELL_SIZE), cy = (int)std::floor(wp.y / OSK_CELL_SIZE);
        return loaded_cells.count({cx, cy}) != 0;
    }

    // Material -> program choice, mirroring the gfx/E pairing table (shader_abi.h).
    Prog choose(const OskMaterial &mat, bool near, bool lod_mesh, bool has_tangent) const {
        if (mat.flags & OSK_MAT_EFFECT) return (mat.flags & OSK_MAT_ALPHA_BLEND) && mat.blend_dst == 0 ? P_EFFECT_ADD : P_EFFECT;
        if (mat.flags & OSK_MAT_WATER) return P_WATER;
        if (lod_mesh) return P_LOD;
        if (mat.shader_class == OSK_SHADER_FOLIAGE || (mat.flags & OSK_MAT_TREE_ANIM)) return P_FOLIAGE;
        if (opt.nm && near && has_tangent && (mat.flags & OSK_MAT_NORMAL_MAP) && !(mat.flags & OSK_MAT_MODEL_SPACE_NORMALS))
            return P_LITNM;
        return P_LIT;
    }

    // Draws one submesh. wm = object->world 3x4 (null = identity). translucent pass when `deferred_pass`.
    void draw_submesh(Raster &r, const Camera &cam, const OskMeshHeader *m, const float *wm, u32 si, bool lod_mesh,
                      const Texture *lod_normal, bool deferred_pass) {
        const u8 *base = (const u8 *)m;
        const OskSubmesh &sm = ((const OskSubmesh *)(base + m->submesh_offset))[si];
        const OskMaterial *mats = (const OskMaterial *)(base + m->material_offset);
        const OskMaterial &mat = mats[sm.material < m->material_count ? sm.material : 0];
        bool translucent = (mat.flags & (OSK_MAT_ALPHA_BLEND | OSK_MAT_EFFECT | OSK_MAT_WATER)) != 0;
        if (mat.flags & (OSK_MAT_SKY)) return;
        // Explicit skips (counted, see --stats; converter requests in docs/visual/E2_REPORT.md):
        // (a) refraction-only heat shimmer: BSLightingShader with the normal map bound as diffuse
        //     (e.g. campfire01landburning.nif sub 0 = effects/vaportilenormal_n.dds); Skyrim draws it as a
        //     screen-space refraction, never as an opaque surface. OskMaterial has no refraction flag yet.
        // Contract v1.3: the converter flags refraction-only surfaces (OSK_MAT_REFRACTION) and drops EditorMarker /
        // emitter shapes; the heuristics below only matter for paks converted before v1.3.
        if (mat.flags & OSK_MAT_REFRACTION) { skipped_refraction++; return; }
        if (opt.heuristics && !(mat.flags & OSK_MAT_EFFECT) && mat.diffuse_key && mat.diffuse_key == mat.normal_key) { skipped_refraction++; return; }
        // (b) FX meshes from meshes/effects/ using BSEffectShader without NiAlphaProperty: particle emitters and
        //     animated one-shots (fxbirdflockfleepine, fxpinedroppings) whose static geometry is not what the game shows.
        //     Same for any BSEffectShader shape without NiAlphaProperty (helper geometry such as the untextured beam in
        //     sky/clouddistant01.nif sub 1 and the flight path in critters/fchawk/fchawkwithnest.nif sub 2).
        //     Also untextured BSEffectShader shapes (furniture placement previews: cartfurnhorse01/cartfurndriver01).
        if (opt.heuristics && (mat.flags & OSK_MAT_EFFECT) && (!(mat.flags & (OSK_MAT_ALPHA_BLEND | OSK_MAT_ALPHA_TEST)) || !mat.diffuse_key)) {
            skipped_fx++; return;
        }
        if (opt.talpha && !translucent && !deferred_pass && (mat.flags & OSK_MAT_ALPHA_TEST)) {
            V3 c = v3(sm.sphere[0], sm.sphere[1], sm.sphere[2]);
            if (wm) c = v3(wm[0] * c.x + wm[1] * c.y + wm[2] * c.z + wm[3], wm[4] * c.x + wm[5] * c.y + wm[6] * c.z + wm[7],
                           wm[8] * c.x + wm[9] * c.y + wm[10] * c.z + wm[11]);
            V3 d = c - cam.pos;
            at_deferred.push_back({std::sqrt(dot(d, d)), cur_mesh_key, cur_form, lod_mesh, m, wm, si, cur_lod, cur_snow});
            return;
        }
        if (translucent && !deferred_pass) {
            if (!opt.blend) { skipped_effect++; return; }
            V3 c = v3(sm.sphere[0], sm.sphere[1], sm.sphere[2]);
            if (wm) c = v3(wm[0] * c.x + wm[1] * c.y + wm[2] * c.z + wm[3], wm[4] * c.x + wm[5] * c.y + wm[6] * c.z + wm[7],
                           wm[8] * c.x + wm[9] * c.y + wm[10] * c.z + wm[11]);
            V3 d = c - cam.pos;
            deferred.push_back({dot(d, d), cur_mesh_key, cur_form, lod_mesh, m, wm, si, cur_lod, cur_snow});
            return;
        }
        const u8 *vb = base + m->vertex_offset;
        const u16 *ib = (const u16 *)(base + m->index_offset);
        u32 stride = m->vertex_stride;
        bool has_tan = m->vertex_format == OSK_VF_STATIC_NM || m->vertex_format == OSK_VF_SKINNED;

        // near tier test on the submesh's world bounding sphere
        V3 sc = v3(sm.sphere[0], sm.sphere[1], sm.sphere[2]);
        float sr = sm.sphere[3];
        if (wm) {
            sc = v3(wm[0] * sc.x + wm[1] * sc.y + wm[2] * sc.z + wm[3], wm[4] * sc.x + wm[5] * sc.y + wm[6] * sc.z + wm[7],
                    wm[8] * sc.x + wm[9] * sc.y + wm[10] * sc.z + wm[11]);
            sr *= std::sqrt(wm[0] * wm[0] + wm[4] * wm[4] + wm[8] * wm[8]);
        }
        bool near = std::sqrt(dot(sc - cam.pos, sc - cam.pos)) - sr < opt.near_radius;

        DrawState st;
        Prog prog = choose(mat, near, lod_mesh, has_tan);
        bool lodmsn = lod_mesh && lod_normal && !(mat.flags & OSK_MAT_WATER);
        if (lodmsn) prog = P_LODMSN;
        st.prog = prog;
        st.tex[0] = texture(mat.diffuse_key);
        if (prog == P_LITNM) { st.tex[1] = texture(mat.normal_key); nm_draws++; }
        if (prog == P_LODMSN) st.tex[1] = lod_normal;
        st.alpha_test = (mat.flags & OSK_MAT_ALPHA_TEST) != 0;
        st.alpha_ref = mat.alpha_ref / 255.f;
        st.two_sided = (mat.flags & OSK_MAT_TWO_SIDED) != 0;
        st.blend = translucent && (mat.flags & (OSK_MAT_ALPHA_BLEND | OSK_MAT_WATER));
        st.src = mat.blend_src; st.dst = mat.blend_dst;
        if (mat.flags & OSK_MAT_WATER) { st.src = 6; st.dst = 7; st.two_sided = true; }
        st.zwrite = !(mat.flags & OSK_MAT_NO_ZWRITE) && !st.blend;
        st.spec = prog == P_LITNM && (mat.flags & OSK_MAT_SPECULAR);
        st.spec_color = v3(mat.specular[0], mat.specular[1], mat.specular[2]);
        st.gloss = mat.specular[3] > 0 ? mat.specular[3] : 1.f;
        if (translucent) blended_draws++;
        if (cur_snow && !lod_mesh && !translucent && !((mat.flags & OSK_MAT_GLOW) && mat.glow_key) && (prog == P_LIT || prog == P_LITNM)) { // T-SNOW: lit_snow_v / litnm_snow_v
            st.snow = snow_mode;
            st.snow_col = v3(0.445f, 0.483f, 0.525f); // shader_abi.h OSK_SNOW_RGB
            st.spec = false; // the snow vertex program has no half vector (gfx_submit.c snow twin)
            snow_draws++;
        }
        st.id = (int)recs.size();
        if (opt.talpha) { // Vita program family (gfx_resource.c abi_pair), independent of osk-view's near-tier choice
            const bool at = (mat.flags & OSK_MAT_ALPHA_TEST) != 0;
            const bool cls_nm = has_tan && !lod_mesh && (mat.flags & OSK_MAT_NORMAL_MAP) && !at &&
                                !(mat.flags & (OSK_MAT_MODEL_SPACE_NORMALS | OSK_MAT_EFFECT | OSK_MAT_WATER)) &&
                                mat.shader_class != OSK_SHADER_FOLIAGE && mat.shader_class != OSK_SHADER_LOD &&
                                mat.shader_class != OSK_SHADER_EFFECT && mat.shader_class != OSK_SHADER_WATER;
            if (cls_nm) st.vcls = ((mat.flags & OSK_MAT_SPECULAR) && mat.specular[3] > 0.f) ? TA_C_LITNM_SPEC : TA_C_LITNM;
            else if (lodmsn) st.vcls = TA_C_LODMSN;
            else if (lod_mesh || mat.shader_class == OSK_SHADER_LOD) st.vcls = TA_C_LOD;
            else if (prog == P_LIT || prog == P_FOLIAGE || prog == P_LITNM) st.vcls = TA_C_LIT;
        }
        rec_tris.resize(recs.size() + 1);
        rec_tris.back() = sm.index_count / 3;
        if (cur_lod && cur_lod_table && cur_lod <= cur_lod_table->level_count)
            rec_tris.back() = osk_meshlod_ranges(cur_lod_table)[(cur_lod - 1) * m->submesh_count + si].index_count / 3;
        recs.push_back({cur_mesh_key, si, mat.flags, (int)prog, mat.blend_src, mat.blend_dst, mat.alpha_ref, cur_form});
        if (opt.talpha) {
            float ps = cam.h * 0.5f / cam.tan_y, cp[3] = {cam.pos.x, cam.pos.y, cam.pos.z};
            recs.back().rpx = m->sphere[3] * osk_meshlod_k(wm, m->sphere, cp, ps);
            recs.back().vcls = st.vcls;
        }
        recs.back().dkey = mat.diffuse_key; recs.back().nkey = mat.normal_key; recs.back().alpha = mat.alpha;
        for (int k = 0; k < 4; k++) recs.back().emit[k] = mat.emissive[k];
        // EMIT (material block): emissive * multiplier when the converter marked it meaningful (GLOW), a = material alpha
        V3 emit = v3(0, 0, 0);
        if ((mat.flags & OSK_MAT_EFFECT) || (mat.flags & OSK_MAT_GLOW))
            emit = v3(mat.emissive[0], mat.emissive[1], mat.emissive[2]) * mat.emissive[3];
        float mat_alpha = mat.alpha > 0 ? mat.alpha : 0.f;
        // T-INTROVIS glow-mapped statics (gfx_resource.c glow_mapped)
        if (opt.glowmap && !lod_mesh && (prog == P_LIT || prog == P_LITNM) && (mat.flags & OSK_MAT_GLOW) && mat.glow_key &&
            !(mat.flags & (OSK_MAT_ALPHA_TEST | OSK_MAT_ALPHA_BLEND | OSK_MAT_EFFECT | OSK_MAT_WATER | OSK_MAT_SKY |
                           OSK_MAT_TREE_ANIM)) &&
            (mat.shader_class == OSK_SHADER_LIT || mat.shader_class == OSK_SHADER_LIT_NM)) {
            st.glow = true;
            st.emit = emit;
            st.tex[2] = texture(mat.glow_key);
        }

        std::vector<Vert> vs(sm.vertex_count);
        std::vector<V3> wps(lod_mesh ? sm.vertex_count : 0);
        for (u32 i = 0; i < sm.vertex_count; i++) {
            const u8 *v = vb + (size_t)(sm.vertex_first + i) * stride;
            const s16 *q = (const s16 *)v;
            V3 op = v3(q[0] * m->pos_scale[0] + m->pos_bias[0], q[1] * m->pos_scale[1] + m->pos_bias[1],
                       q[2] * m->pos_scale[2] + m->pos_bias[2]);
            const s8 *nq = (const s8 *)(v + 8);
            V3 on = v3(nq[0] / 127.f, nq[1] / 127.f, nq[2] / 127.f);
            const u16 *uv = (const u16 *)(v + 12);
            const u8 *col = v + 16;
            float vca = (mat.flags & OSK_MAT_VERTEX_COLOR) ? col[3] / 255.f : 1.f;
            V3 vc = (mat.flags & OSK_MAT_VERTEX_COLOR) ? v3(col[0] / 255.f, col[1] / 255.f, col[2] / 255.f) : v3(1, 1, 1);
            // (tree sway displacement is time-dependent; the reference renders t = 0 with zero sway offset)
            auto xf = [&](V3 p, float w) {
                if (!wm) return p;
                return v3(wm[0] * p.x + wm[1] * p.y + wm[2] * p.z + wm[3] * w, wm[4] * p.x + wm[5] * p.y + wm[6] * p.z + wm[7] * w,
                          wm[8] * p.x + wm[9] * p.y + wm[10] * p.z + wm[11] * w);
            };
            V3 wp = xf(op, 1.f);
            V3 n = norm(xf(on, 0.f));
            if (lod_mesh) wps[i] = wp;
            Vert &o = vs[i];
            o.c = cam.to_cam(wp);
            std::memset(o.v, 0, sizeof o.v);
            o.v[0] = half_to_float(uv[0]) * mat.uv_scale[0] + mat.uv_offset[0];
            o.v[1] = half_to_float(uv[1]) * mat.uv_scale[1] + mat.uv_offset[1];
            Fog fg = sh_fog(F, cam.clip_len(o.c));
            switch (prog) {
            case P_LIT: case P_FOLIAGE: case P_LOD: {
                V3 l = sh_vertex_light(F, n, emit);
                if (prog == P_FOLIAGE)
                    l = l + sh_soft_light(F, n, (mat.flags & OSK_MAT_SOFT_LIGHT) ? half_to_float(mat.param_h[0]) : opt.foliage_wrap);
                float alpha = (prog == P_FOLIAGE || prog == P_LOD) ? mat_alpha : vca * mat_alpha;
                if (prog == P_FOLIAGE && opt.tree_near_fade) // T-GLITCH3 inc_common.cg osk_tree_near_fade (view depth)
                    alpha *= std::min(1.f, std::max(0.f, o.c.z * (1.f / 48.f) - 16.f / 48.f));
                V3 lv = mul(l, vc);
                o.v[2] = lv.x; o.v[3] = lv.y; o.v[4] = lv.z; o.v[5] = alpha;
                o.v[6] = fg.c.x; o.v[7] = fg.c.y; o.v[8] = fg.c.z; o.v[9] = fg.f;
                if (st.snow) {
                    const V3 sn = mul(lv, st.snow_col);
                    o.v[20] = sn.x; o.v[21] = sn.y; o.v[22] = sn.z;
                    o.v[23] = sat(cur_snow->ramp_scale * n.z * vca + cur_snow->ramp_bias);
                }
            } break;
            case P_LITNM: {
                const s8 *tq = (const s8 *)(v + 20);
                V3 t = norm(xf(v3(tq[0] / 127.f, tq[1] / 127.f, tq[2] / 127.f), 0.f));
                if (!opt.vs_legacy) {
                    // T-V3 litnm_v / litnm_spec_v: the object-space s8 normal and tangent as stored (not renormalised);
                    // rotated here only because osk-view lights in world space (dot products are rotation invariant)
                    float rs = wm ? 1.f / std::sqrt(wm[0] * wm[0] + wm[4] * wm[4] + wm[8] * wm[8]) : 1.f;
                    n = xf(on, 0.f) * rs;
                    t = xf(v3(tq[0] / 127.f, tq[1] / 127.f, tq[2] / 127.f), 0.f) * rs;
                }
                V3 b = cross(n, t) * (tq[3] < 0 ? -1.f : 1.f);
                V3 L = F.sun_dir;
                V3 amb = mul(sh_ambient(F, n) + emit, vc);
                o.v[2] = amb.x; o.v[3] = amb.y; o.v[4] = amb.z; o.v[5] = vca * mat_alpha;
                o.v[6] = vc.x; o.v[7] = vc.y; o.v[8] = vc.z;
                o.v[9] = dot(t, L); o.v[10] = dot(b, L); o.v[11] = dot(n, L);
                o.v[12] = fg.c.x; o.v[13] = fg.c.y; o.v[14] = fg.c.z; o.v[15] = fg.f;
                if (st.snow) {
                    const V3 sl = amb + mul(F.sun_color * sat(dot(n, L)), vc);
                    const V3 sn = mul(sl, st.snow_col);
                    o.v[20] = sn.x; o.v[21] = sn.y; o.v[22] = sn.z;
                    o.v[23] = sat(cur_snow->ramp_scale * n.z * vca + cur_snow->ramp_bias);
                    if (st.snow == 5) { // litnm_snow_v: world up in tangent space * the ramp; per-pixel weight
                        const float k = cur_snow->ramp_scale * vca;
                        o.v[20] = t.z * k; o.v[21] = b.z * k; o.v[22] = n.z * k; o.v[23] = cur_snow->ramp_bias;
                    }
                }
                V3 h = norm(norm(cam.pos - wp) + L);
                o.v[16] = dot(t, h); o.v[17] = dot(b, h); o.v[18] = dot(n, h);
            } break;
            case P_LODMSN: {
                // lodmsn_v: model space == world space for .btr (identity rotation), sun pre-swizzled to (x, z, y)
                V3 amb = mul(sh_ambient(F, n) + emit, vc);
                V3 sc2 = mul(F.sun_color, vc);
                o.v[2] = amb.x; o.v[3] = amb.y; o.v[4] = amb.z;
                o.v[5] = sc2.x; o.v[6] = sc2.y; o.v[7] = sc2.z;
                o.v[8] = F.sun_dir.x; o.v[9] = F.sun_dir.z; o.v[10] = F.sun_dir.y;
                o.v[11] = fg.c.x; o.v[12] = fg.c.y; o.v[13] = fg.c.z; o.v[14] = fg.f;
            } break;
            case P_EFFECT: case P_EFFECT_ADD: {
                // effect_v: colour = vertex colour (rgba, always) * EMIT (base colour rgb, a = alpha)
                V3 ec = mul(v3(col[0] / 255.f, col[1] / 255.f, col[2] / 255.f), emit);
                float fa = 1.f;
                if (mat.flags & OSK_MAT_EFFECT_FALLOFF) {
                    // v1.3 falloff (mesh.h): f = sat((|N.V| - stop) / (start - stop)), alpha *= lerp(stopOp, startOp, f)
                    float ndv = std::fabs(dot(n, norm(cam.pos - wp)));
                    float den = mat.specular[0] - mat.specular[1];
                    float f = std::fabs(den) > 1e-6f ? std::min(1.f, std::max(0.f, (ndv - mat.specular[1]) / den)) : 1.f;
                    fa = mat.specular[3] + (mat.specular[2] - mat.specular[3]) * f;
                }
                o.v[2] = ec.x; o.v[3] = ec.y; o.v[4] = ec.z; o.v[5] = col[3] / 255.f * mat_alpha * fa;
                o.v[6] = fg.c.x; o.v[7] = fg.c.y; o.v[8] = fg.c.z; o.v[9] = fg.f;
            } break;
            case P_WATER: {
                V3 e = cam.pos - wp;
                o.v[3] = e.x; o.v[4] = e.y; o.v[5] = e.z;
                o.v[6] = fg.c.x; o.v[7] = fg.c.y; o.v[8] = fg.c.z; o.v[9] = fg.f;
            } break;
            default: break;
            }
        }
        if (opt.talpha && st.alpha_test && !st.blend && (prog == P_LIT || prog == P_FOLIAGE || prog == P_LOD || prog == P_LITNM)) {
            if (at_table_on) { // the offline table decides (what the runtime would draw opaque)
                auto it = at_table.find(cur_mesh_key);
                const u32 mi = sm.material < m->material_count ? sm.material : 0;
                st.at_solid = it != at_table.end() && mi < 32 && (it->second >> mi & 1u);
            } else {
                st.at_solid = at_never_discards(cur_mesh_key, si, st.tex[0], vs, ib + sm.index_first, sm.index_count,
                                                sm.vertex_count, mat.alpha_ref, 5);
            }
            if (opt.at_pass && (opt.at_pass == 1) != st.at_solid) return;
            // T-ACORE: only plain lit statics (no sway, no near fade, no material animation)
            if (opt.acore && (opt.acore_foliage || (prog != P_FOLIAGE && !lod_mesh && !(mat.flags & (OSK_MAT_DECAL | OSK_MAT_NO_ZWRITE | OSK_MAT_SHADER_ANIM | OSK_MAT_GLOW)))))
                st.core = core_mask(mat.diffuse_key, st.tex[0]);
            r.ta_st.at_draws[st.at_solid]++;
            r.ta_st.at_tris[st.at_solid] += sm.index_count / 3;
            if (!st.at_solid) {
                cur_tri_solid = at_tri_cache[cur_mesh_key * 1315423911ull ^ si];
                for (u8 f : cur_tri_solid) r.ta_st.split_tris += f;
            }
        }
        const bool tri_split = opt.talpha && st.alpha_test && !st.at_solid && !cur_tri_solid.empty();
        u32 idx_first = sm.index_first, idx_count = sm.index_count;
        if (cur_lod && cur_lod_table && cur_lod <= cur_lod_table->level_count) {
            const OskMeshLodRange &lr = osk_meshlod_ranges(cur_lod_table)[(cur_lod - 1) * m->submesh_count + si];
            idx_first = lr.index_first; idx_count = lr.index_count;
            mesh_lod_tris_saved += (sm.index_count - idx_count) / 3;
        }
        for (u32 i = 0; i + 2 < idx_count; i += 3) {
            const u16 *t = ib + idx_first + i;
            if (t[0] >= sm.vertex_count || t[1] >= sm.vertex_count || t[2] >= sm.vertex_count) continue;
            if (lod_mesh && cull_loaded) {
                V3 ctr = (wps[t[0]] + wps[t[1]] + wps[t[2]]) * (1.f / 3.f);
                if (in_loaded(ctr)) continue;
            }
            if (tri_split && idx_first == sm.index_first && i / 3 < cur_tri_solid.size() && cur_tri_solid[i / 3]) {
                // T-ALPHA: a triangle of a cutout submesh that alone would never discard (a converter split could make it
                // opaque): counted separately
                r.ta_tri_solid = true;
                r.tri(vs[t[0]], vs[t[1]], vs[t[2]], st);
                r.ta_tri_solid = false;
            } else {
                r.tri(vs[t[0]], vs[t[1]], vs[t[2]], st);
            }
        }
        cur_tri_solid.clear();
    }

    void draw_mesh(Raster &r, const Camera &cam, const OskMeshHeader *m, const float *wm, bool lod_mesh = false,
                   const Texture *lod_normal = nullptr) {
        cur_lod = 0; cur_lod_table = nullptr;
        if (opt.mesh_lod_px > 0.f && (!lod_mesh || opt.lodblk_lod)) {  // same selection as gfx_submit.c / osk-sim (no hysteresis: one frame)
            u32 sz = 0;
            if (paks.get(cur_mesh_key, &sz) == (const u8 *)m && (cur_lod_table = osk_meshlod_table(m, sz))) {
                float ps = cam.h * 0.5f / cam.tan_y, cp[3] = {cam.pos.x, cam.pos.y, cam.pos.z};
                cur_lod = osk_meshlod_select(cur_lod_table->error, cur_lod_table->level_count,
                                             osk_meshlod_k(wm, m->sphere, cp, ps), opt.mesh_lod_px, ~0u);
                if (cur_lod) mesh_lod_draws[cur_lod - 1]++;
            }
        }
        for (u32 si = 0; si < m->submesh_count; si++) draw_submesh(r, cam, m, wm, si, lod_mesh, lod_normal, false);
        cur_lod = 0; cur_lod_table = nullptr;
    }

    // T-ALPHA: the alpha-test pass after every opaque draw. Order: the Vita state sort (program family, diffuse, then
    // distance), or with --at-order f2b 16 log2 distance bands first (gfx_submit.c at_band).
    void flush_alpha_test(Raster &r, const Camera &cam) {
        auto band = [](float d) { int e; std::frexp(1.f + std::max(0.f, d) / 128.f, &e); return std::min(15, std::max(0, e - 1)); };
        auto mat_of = [](const DeferredDraw &d) -> const OskMaterial & {
            const u8 *b = (const u8 *)d.m;
            const OskSubmesh &sm = ((const OskSubmesh *)(b + d.m->submesh_offset))[d.sub];
            const OskMaterial *mats = (const OskMaterial *)(b + d.m->material_offset);
            return mats[sm.material < d.m->material_count ? sm.material : 0];
        };
        const bool f2b = opt.at_f2b;
        std::stable_sort(at_deferred.begin(), at_deferred.end(), [&](const DeferredDraw &a, const DeferredDraw &b) {
            if (f2b && band(a.dist) != band(b.dist)) return band(a.dist) < band(b.dist);
            const OskMaterial &ma = mat_of(a), &mb = mat_of(b);
            const int pa = ma.shader_class == OSK_SHADER_FOLIAGE || (ma.flags & OSK_MAT_TREE_ANIM) ? 1 : a.lod ? 2 : 0;
            const int pb = mb.shader_class == OSK_SHADER_FOLIAGE || (mb.flags & OSK_MAT_TREE_ANIM) ? 1 : b.lod ? 2 : 0;
            if (pa != pb) return pa < pb;
            if (ma.diffuse_key != mb.diffuse_key) return ma.diffuse_key < mb.diffuse_key;
            return a.dist < b.dist;
        });
        for (const DeferredDraw &d : at_deferred) {
            u32 sz = 0;
            cur_mesh_key = d.key; cur_form = d.form; cull_loaded = d.lod; cur_lod = d.lod_level; cur_snow = d.snow;
            cur_lod_table = (d.lod_level && paks.get(d.key, &sz)) ? osk_meshlod_table(d.m, sz) : nullptr;
            draw_submesh(r, cam, d.m, d.wm, d.sub, d.lod, nullptr, true);
        }
        cur_lod = 0; cur_lod_table = nullptr;
        cull_loaded = false;
        at_deferred.clear();
    }

    void flush_translucent(Raster &r, const Camera &cam) {
        std::sort(deferred.begin(), deferred.end(), [](const DeferredDraw &a, const DeferredDraw &b) { return a.dist > b.dist; });
        for (const DeferredDraw &d : deferred) {
            u32 sz = 0;
            cur_mesh_key = d.key; cur_form = d.form; cull_loaded = d.lod; cur_lod = d.lod_level; cur_snow = d.snow;
            cur_lod_table = (d.lod_level && paks.get(d.key, &sz)) ? osk_meshlod_table(d.m, sz) : nullptr;
            draw_submesh(r, cam, d.m, d.wm, d.sub, d.lod, nullptr, true);
        }
        cur_lod = 0; cur_lod_table = nullptr;
        cull_loaded = false;
        deferred.clear();
    }

    // Cell water plane (OSK_CELLF_HAS_WATER at water_height), drawn as two triangles in the translucent pass.
    struct WaterQuad { float dist; int cx, cy; float z; u32 water_form; };
    std::vector<WaterQuad> water_quads;
    void draw_water_quads(Raster &r, const Camera &cam) {
        std::sort(water_quads.begin(), water_quads.end(), [](const WaterQuad &a, const WaterQuad &b) { return a.dist > b.dist; });
        DrawState st;
        st.prog = P_WATER; st.blend = true; st.src = 6; st.dst = 7; st.zwrite = false; st.two_sided = true;
        st.id = (int)recs.size();
        recs.push_back({0, 0, OSK_MAT_WATER, P_WATER, 6, 7, 0, 0});
        const int S = 8;  // subdivide so per-vertex fog/eye interpolation stays close to per-pixel
        WaterParams saved = r.water;
        for (const WaterQuad &q : water_quads) {
            r.water = saved;
            water_params(q.water_form, r.water);
            Vert g[S + 1][S + 1];
            for (int j = 0; j <= S; j++)
                for (int i = 0; i <= S; i++) {
                    V3 wp = v3((q.cx + (float)i / S) * OSK_CELL_SIZE, (q.cy + (float)j / S) * OSK_CELL_SIZE, q.z);
                    Vert &o = g[j][i];
                    o.c = cam.to_cam(wp);
                    std::memset(o.v, 0, sizeof o.v);
                    V3 e = cam.pos - wp;
                    o.v[3] = e.x; o.v[4] = e.y; o.v[5] = e.z;
                    Fog fg = sh_fog(F, cam.clip_len(o.c));
                    o.v[6] = fg.c.x; o.v[7] = fg.c.y; o.v[8] = fg.c.z; o.v[9] = fg.f;
                }
            for (int j = 0; j < S; j++)
                for (int i = 0; i < S; i++) {
                    r.tri(g[j][i], g[j][i + 1], g[j + 1][i + 1], st);
                    r.tri(g[j][i], g[j + 1][i + 1], g[j + 1][i], st);
                }
        }
        r.water = saved;
    }

    // ---- v1.4 water table (OSKQ) ----
    const OskWaterHeader *wtab = nullptr;
    u32 lod_water_form = 0;
    int water_watr_used = 0;
    void load_water(u32 world_form) {
        u32 sz;
        auto *h = (const OskWaterHeader *)paks.get(osk_water_table_key(world_form), &sz);
        if (h && h->magic == OSK_WATER_MAGIC && opt.watr) { wtab = h; lod_water_form = h->lod_water_form_id ? h->lod_water_form_id : h->default_water_form_id; }
    }
    const OskWaterType *water_type(u32 form) const {
        if (!wtab || !form) return nullptr;
        const OskWaterType *t = (const OskWaterType *)((const u8 *)wtab + wtab->type_offset);
        for (u32 i = 0; i < wtab->type_count; i++) if (t[i].form_id == form) return &t[i];
        return nullptr;
    }
    // WATR -> WaterParams (osk-view approximation; the mapping is documented in B6_FORMAT_NOTES.md)
    void water_params(u32 form, WaterParams &w) {
        const OskWaterType *t = water_type(form);
        if (!t) return;
        water_watr_used++;
        auto col = [](const u8 *c) { return v3(c[0] / 255.f, c[1] / 255.f, c[2] / 255.f); };
        w.watr = true;
        w.shallow = col(t->shallow_color);
        w.deep = col(t->deep_color);
        w.refl = col(t->reflection_color);
        w.r0 = t->fresnel;
        w.refl_amount = t->reflectivity;
        w.min_alpha = t->opacity / 100.f;
        w.fog_near = t->fog_above_near;
        w.fog_far = t->fog_above_far;
        w.fog_amount = t->fog_above_amount;
        w.spec_power = t->sun_specular_power > 0 ? t->sun_specular_power : 250.f;
        w.spec_scale = t->sun_specular_magnitude;
    }

    // ---- v1.4 procedural grass (OSKG): reference expansion of the algorithm documented in osk/landscape.h ----
    struct GrassStats { int points = 0, instances = 0, cells = 0; u64 tris = 0; } grass_stats;
    std::deque<std::vector<float>> grass_mats;
    static u32 ghash(u32 a, u32 b, u32 c) {
        u32 v[3] = {a, b, c};
        return (u32)osk_fnv1a64(v, sizeof v, OSK_FNV64_OFFSET);
    }
    static float gfrac(u32 h) { return (h & 0xFFFFFF) / 16777216.f; }
    void draw_grass(Raster &r, const Camera &cam, u32 world_form) {
        u32 sz;
        auto *h = (const OskGrassHeader *)paks.get(osk_grass_table_key(world_form), &sz);
        if (!h || h->magic != OSK_GRASS_MAGIC) { std::printf("grass: no OSKG table\n"); return; }
        const u8 *b = (const u8 *)h;
        const OskGrassType *types = (const OskGrassType *)(b + h->type_offset);
        const OskGrassSet *sets = (const OskGrassSet *)(b + h->set_offset);
        const u16 *list = (const u16 *)(b + h->list_offset);
        const OskGrassCell *cells = (const OskGrassCell *)(b + h->cell_offset);
        const float S = opt.grass_spacing > 0 ? opt.grass_spacing : h->recommended_spacing;
        const float R = opt.grass_radius > 0 ? opt.grass_radius : h->recommended_radius;
        const float pk = opt.grass_match ? (S / OSK_GRASS_SKYRIM_SPACING) * (S / OSK_GRASS_SKYRIM_SPACING) : 1.f;
        for (u32 ci = 0; ci < h->cell_count; ci++) {
            const OskGrassCell &gc = cells[ci];
            const float x0 = gc.grid_x * OSK_CELL_SIZE, y0 = gc.grid_y * OSK_CELL_SIZE;
            float dx = std::max({x0 - cam.pos.x, 0.f, cam.pos.x - (x0 + OSK_CELL_SIZE)});
            float dy = std::max({y0 - cam.pos.y, 0.f, cam.pos.y - (y0 + OSK_CELL_SIZE)});
            if (dx * dx + dy * dy > R * R) continue;
            auto *th = (const OskTerrainHeader *)paks.get(
                osk_synth_key(OSK_ASSET_TERRAIN, h->terrain_world_form_id, (u32)(s32)gc.grid_x, (u32)(s32)gc.grid_y), &sz);
            if (!th || th->magic != OSK_TERRAIN_MAGIC) continue;
            grass_stats.cells++;
            const int n = (int)(OSK_CELL_SIZE / S);
            for (int j = 0; j < n; j++)
                for (int i = 0; i < n; i++) {
                    float lx = (i + 0.5f) * S, ly = (j + 0.5f) * S;
                    float wx = x0 + lx, wy = y0 + ly;
                    if ((wx - cam.pos.x) * (wx - cam.pos.x) + (wy - cam.pos.y) * (wy - cam.pos.y) > R * R) continue;
                    grass_stats.points++;
                    int q = (lx >= 2048.f ? 1 : 0) + (ly >= 2048.f ? 2 : 0);
                    const OskTerrainQuad &qd = th->quad[q];
                    float qx = (lx - (q & 1) * 2048.f) / 128.f, qy = (ly - (q >> 1) * 2048.f) / 128.f;
                    int ix = std::min(15, (int)qx), iy = std::min(15, (int)qy);
                    float fx = qx - ix, fy = qy - iy;
                    const u8 *vb = (const u8 *)th + qd.vertex_offset;
                    const u8 *wb = (const u8 *)th + qd.weight_offset;
                    auto bil = [&](auto f) {
                        return (f(ix, iy) * (1 - fx) + f(ix + 1, iy) * fx) * (1 - fy) + (f(ix, iy + 1) * (1 - fx) + f(ix + 1, iy + 1) * fx) * fy;
                    };
                    float w[5];
                    float rest = 1.f;
                    for (int k = 0; k < 4; k++) {
                        w[k + 1] = (k + 1 < qd.layer_count) ? bil([&](int a, int c) { return wb[(c * 17 + a) * 4 + k] / 255.f; }) : 0.f;
                        rest -= w[k + 1];
                    }
                    w[0] = std::max(0.f, rest);
                    // terrain normal (slope) from the vertex normals
                    float nz = bil([&](int a, int c) { return ((const s8 *)(vb + (c * 17 + a) * 16 + 8))[2] / 127.f; });
                    float slope_deg = std::acos(std::min(1.f, std::max(-1.f, nz))) * 180.f / (float)M_PI;
                    u32 hp = ghash(gc.seed, (u32)i, (u32)j);
                    float u = gfrac(hp);  // one roll per point, walked through the candidate types
                    float acc = 0.f;
                    const OskGrassType *pick = nullptr;
                    for (int k = 0; k < 5 && !pick; k++) {
                        u16 si = gc.set[q][k];
                        if (si == OSK_GRASS_NONE || w[k] <= 0.f) continue;
                        for (u16 t = 0; t < sets[si].count; t++) {
                            const OskGrassType &gt = types[list[sets[si].first + t]];
                            acc += w[k] * gt.density / 100.f * pk;
                            if (u < acc) { pick = &gt; break; }
                        }
                    }
                    if (!pick || slope_deg < pick->min_slope || slope_deg > pick->max_slope) continue;
                    if (pick->units_from_water) continue;  // needs the water test (not modelled here): skip water grasses
                    auto *m = (const OskMeshHeader *)paks.get(pick->mesh_key);
                    if (!m || m->magic != OSK_MESH_MAGIC) { missing_mesh++; continue; }
                    u32 h2 = ghash(hp, 1, 2), h3 = ghash(hp, 3, 4), h4 = ghash(hp, 5, 6);
                    float px = wx + (gfrac(h2) * 2 - 1) * pick->position_range, py = wy + (gfrac(h3) * 2 - 1) * pick->position_range;
                    float plx = std::min(4095.f, std::max(0.f, px - x0)), ply = std::min(4095.f, std::max(0.f, py - y0));
                    int q2 = (plx >= 2048.f ? 1 : 0) + (ply >= 2048.f ? 2 : 0);
                    float qx2 = (plx - (q2 & 1) * 2048.f) / 128.f, qy2 = (ply - (q2 >> 1) * 2048.f) / 128.f;
                    ix = std::min(15, (int)qx2); iy = std::min(15, (int)qy2); fx = qx2 - ix; fy = qy2 - iy;
                    vb = (const u8 *)th + th->quad[q2].vertex_offset;
                    float z = bil([&](int a, int c) { return ((const s16 *)(vb + (c * 17 + a) * 16))[2] * th->pos_scale[2] + th->pos_bias[2]; });
                    float sc = 1.f + (gfrac(h4) * 2 - 1) * pick->height_range;
                    float rot = gfrac(ghash(hp, 7, 8)) * 2.f * (float)M_PI, cr = std::cos(rot) * sc, sr = std::sin(rot) * sc;
                    float wm[12] = {cr, -sr, 0, px, sr, cr, 0, py, 0, 0, sc, z};
                    grass_mats.push_back(std::vector<float>(wm, wm + 12));
                    cur_mesh_key = pick->mesh_key; cur_form = pick->form_id;
                    u64 before = r.tris_in;
                    draw_mesh(r, cam, m, grass_mats.back().data());
                    grass_stats.tris += r.tris_in - before;
                    grass_stats.instances++;
                }
        }
    }

    // ---- v1.4 tree LOD (OSKB blocks, OskWorldLodEntry kind 2): camera-facing quads turning about Z ----
    struct TreeStats { int blocks = 0, instances = 0, hidden_cells = 0; } tree_stats;
    void draw_tree_lod(Raster &r, const Camera &cam, const OskWorldHeader *wh) {
        const OskWorldLodEntry *le = (const OskWorldLodEntry *)((const u8 *)wh + wh->lod_offset);
        for (u32 i = 0; i < wh->lod_count; i++) {
            if (le[i].kind != 2) continue;
            u32 sz;
            auto *h = (const OskTreeLodHeader *)paks.get(le[i].mesh_key, &sz);
            if (!h || h->magic != OSK_TREELOD_MAGIC) { missing_mesh++; continue; }
            const u8 *b = (const u8 *)h;
            const OskTreeLodType *types = (const OskTreeLodType *)(b + h->type_offset);
            const OskTreeLodInstance *in = (const OskTreeLodInstance *)(b + h->instance_offset);
            const u32 *refs = (const u32 *)(b + h->ref_offset);
            const OskTreeLodCell *cells = (const OskTreeLodCell *)(b + h->cell_offset);
            DrawState st;
            st.prog = P_LOD;
            st.tex[0] = texture(h->atlas_key);
            st.alpha_test = true;
            st.alpha_ref = 0.5f;
            st.two_sided = true;
            tree_stats.blocks++;
            for (u32 c = 0; c < h->cell_count; c++) {
                if (loaded_cells.count({cells[c].grid_x, cells[c].grid_y})) { tree_stats.hidden_cells++; continue; }
                for (u32 k = cells[c].first; k < cells[c].first + cells[c].count; k++) {
                    const OskTreeLodInstance &t = in[k];
                    const OskTreeLodType &ty = types[t.type];
                    float sc = t.scale_q / 64.f, hw = ty.width * sc * 0.5f, hh = ty.height * sc;
                    V3 p = v3(t.pos[0], t.pos[1], t.pos[2]);
                    V3 to = cam.pos - p;
                    to.z = 0;
                    float l = std::sqrt(dot(to, to));
                    V3 right = l > 1e-3f ? v3(-to.y / l, to.x / l, 0) : v3(1, 0, 0);
                    V3 n = v3(0, 0, 1);
                    V3 lt = sh_vertex_light(F, n, v3(0, 0, 0));
                    V3 corner[4] = {p - right * hw, p + right * hw, p + right * hw + v3(0, 0, hh), p - right * hw + v3(0, 0, hh)};
                    float uv[4][2] = {{ty.uv_min[0], ty.uv_max[1]}, {ty.uv_max[0], ty.uv_max[1]}, {ty.uv_max[0], ty.uv_min[1]}, {ty.uv_min[0], ty.uv_min[1]}};
                    Vert vs[4];
                    for (int j = 0; j < 4; j++) {
                        Vert &o = vs[j];
                        o.c = cam.to_cam(corner[j]);
                        std::memset(o.v, 0, sizeof o.v);
                        o.v[0] = uv[j][0]; o.v[1] = uv[j][1];
                        o.v[2] = lt.x; o.v[3] = lt.y; o.v[4] = lt.z; o.v[5] = 1.f;
                        Fog fg = sh_fog(F, cam.clip_len(o.c));
                        o.v[6] = fg.c.x; o.v[7] = fg.c.y; o.v[8] = fg.c.z; o.v[9] = fg.f;
                    }
                    st.id = (int)recs.size();
                    recs.push_back({h->atlas_key, t.type, 0, P_LOD, 0, 0, 128, refs[k]});
                    recs.back().dkey = h->atlas_key;
                    r.tri(vs[0], vs[1], vs[2], st);
                    r.tri(vs[0], vs[2], vs[3], st);
                    tree_stats.instances++;
                }
            }
        }
    }

    // terrain_v / terrain_f
    void draw_terrain(Raster &r, const Camera &cam, const OskTerrainHeader *th) {
        const u8 *base = (const u8 *)th;
        const u16 *ib = (const u16 *)(base + th->index_offset);
        const float x0 = th->grid_x * (float)OSK_CELL_SIZE, y0 = th->grid_y * (float)OSK_CELL_SIZE;
        const float uvs = opt.terrain_uv / (float)OSK_CELL_SIZE;
        for (int q = 0; q < 4; q++) {
            const OskTerrainQuad &qd = th->quad[q];
            DrawState st;
            st.prog = P_TERRAIN;
            st.id = (int)recs.size();
            recs.push_back({0, (u32)q, 0, P_TERRAIN, 0, 0, 0, (u32)(th->grid_x * 1000 + th->grid_y)});
            int nl = qd.layer_count ? qd.layer_count : 1;
            if (std::getenv("OSK_VIEW_TERRDUMP")) {  // T-INTROVIS debug: quad layers + mean weights
                const u8 *wq = (const u8 *)th + qd.weight_offset;
                double mw[4] = {0, 0, 0, 0};
                for (int i = 0; i < 289; i++) for (int k = 0; k < 4; k++) mw[k] += wq[i * 4 + k] / 255.0 / 289.0;
                std::printf("terr %d,%d q%d layers %d dropped %d:", th->grid_x, th->grid_y, q, qd.layer_count, qd.dropped_layers);
                for (int l = 0; l < nl && l < 5; l++) {
                    const char *nm = "?";
                    for (PakView *pv : paks.paks) if (const OskPakEntry *e = pv->find(qd.layer_keys[l])) { nm = pv->name(e); break; }
                    const char *b = std::strrchr(nm, '/');
                    std::printf(" %s(%.2f)", b ? b + 1 : nm, l ? mw[l - 1] : -1.0);
                }
                std::printf("\n");
            }
            for (int l = 0; l < nl && l < 5; l++) st.tex[l] = texture(qd.layer_keys[l]);
            const u8 *vb = base + qd.vertex_offset;
            const u8 *wb = base + qd.weight_offset;
            Vert vs[OSK_TERRAIN_QUAD_VERTS * OSK_TERRAIN_QUAD_VERTS];
            for (int i = 0; i < OSK_TERRAIN_QUAD_VERTS * OSK_TERRAIN_QUAD_VERTS; i++) {
                const s16 *p = (const s16 *)(vb + i * 16);
                V3 wp = v3(p[0] * th->pos_scale[0] + th->pos_bias[0], p[1] * th->pos_scale[1] + th->pos_bias[1],
                           p[2] * th->pos_scale[2] + th->pos_bias[2]);
                const s8 *n = (const s8 *)(vb + i * 16 + 8);
                const u8 *c = vb + i * 16 + 12;
                V3 l = mul(sh_vertex_light(F, norm(v3(n[0] / 127.f, n[1] / 127.f, n[2] / 127.f)), v3(0, 0, 0)),
                           v3(c[0] / 255.f, c[1] / 255.f, c[2] / 255.f));
                Vert &o = vs[i];
                o.c = cam.to_cam(wp);
                std::memset(o.v, 0, sizeof o.v);
                // EXTRA0/EXTRA1 rows: u = (x - cell_x0) * R / 4096, v = -(y - cell_y0) * R / 4096 (texture v grows south)
                o.v[0] = (wp.x - x0) * uvs;
                o.v[1] = -(wp.y - y0) * uvs;
                o.v[2] = l.x; o.v[3] = l.y; o.v[4] = l.z;
                for (int k = 0; k < 4; k++) o.v[5 + k] = (k + 1 < nl) ? wb[i * 4 + k] / 255.f : 0.f;
                Fog fg = sh_fog(F, cam.clip_len(o.c));
                o.v[9] = fg.c.x; o.v[10] = fg.c.y; o.v[11] = fg.c.z; o.v[12] = fg.f;
            }
            // T-INTROVIS A/B: OSK_VIEW_TERR_DIAG=0|1 alternates the quad diagonal in a checkerboard (parity 0 or 1)
            static const char *dg = std::getenv("OSK_VIEW_TERR_DIAG");
            if (dg && th->index_count == 16 * 16 * 6) {
                const int par = std::atoi(dg), G = OSK_TERRAIN_QUAD_VERTS;
                for (int y = 0; y < G - 1; y++)
                    for (int x = 0; x < G - 1; x++) {
                        int a = y * G + x, b = a + 1, c = a + G, d = c + 1;
                        if (((x + y) & 1) == par) { r.tri(vs[a], vs[b], vs[d], st); r.tri(vs[a], vs[d], vs[c], st); }
                        else { r.tri(vs[a], vs[b], vs[c], st); r.tri(vs[b], vs[d], vs[c], st); }
                    }
            } else
            for (u32 i = 0; i + 2 < th->index_count; i += 3) r.tri(vs[ib[i]], vs[ib[i + 1]], vs[ib[i + 2]], st);
        }
    }

    // Distant LOD: quadtree over the indexed .btr/.bto blocks. A block is split into its 4 children
    // when the camera is closer than the level's split distance and all 4 children exist; never
    // two levels for the same area. Triangles whose centroid lies in a loaded cell are culled.
    struct LodStats { int blocks[4] = {}, obj_blocks[4] = {}; int missing_nm = 0; } lod_stats;

    void draw_lod(Raster &r, const Camera &cam, u32 world_form, const char *wl) {
        u32 sz;
        auto *wh = (const OskWorldHeader *)paks.get(osk_synth_key(OSK_ASSET_WORLD, world_form, 0, 0), &sz);
        if (!wh || wh->magic != OSK_WORLD_MAGIC) { std::printf("no world index\n"); return; }
        const OskWorldLodEntry *le = (const OskWorldLodEntry *)((const u8 *)wh + wh->lod_offset);
        std::map<std::tuple<int, int, int, int>, const OskWorldLodEntry *> idx;  // kind, level, x, y
        for (u32 i = 0; i < wh->lod_count; i++) idx[{le[i].kind, le[i].level, le[i].grid_x, le[i].grid_y}] = &le[i];
        auto lvl_i = [](int L) { return L == 4 ? 0 : L == 8 ? 1 : L == 16 ? 2 : 3; };
        auto split_dist = [&](int L) { return L == 8 ? opt.lod_dist[0] : L == 16 ? opt.lod_dist[1] : L == 32 ? opt.lod_dist[2] : 0.f; };
        auto has = [&](int kind, int L, int x, int y) { return idx.count({kind, L, x, y}) != 0; };
        cull_loaded = true;
        std::function<void(int, int, int, int)> visit = [&](int kind, int L, int x, int y) {
            float cxw = (x + L * 0.5f) * OSK_CELL_SIZE, cyw = (y + L * 0.5f) * OSK_CELL_SIZE;
            float d = std::sqrt((cxw - cam.pos.x) * (cxw - cam.pos.x) + (cyw - cam.pos.y) * (cyw - cam.pos.y));
            int h = L / 2;
            if (L > 4 && d < split_dist(L) && has(kind, h, x, y) && has(kind, h, x + h, y) && has(kind, h, x, y + h) &&
                has(kind, h, x + h, y + h)) {
                visit(kind, h, x, y); visit(kind, h, x + h, y); visit(kind, h, x, y + h); visit(kind, h, x + h, y + h);
                return;
            }
            // fully inside the loaded area? skip without loading
            bool all_loaded = true;
            for (int yy = y; yy < y + L && all_loaded; yy++)
                for (int xx = x; xx < x + L; xx++) if (!loaded_cells.count({xx, yy})) { all_loaded = false; break; }
            if (all_loaded) return;
            const OskWorldLodEntry *e = idx[{kind, L, x, y}];
            auto *m = (const OskMeshHeader *)paks.get(e->mesh_key);
            if (!m || m->magic != OSK_MESH_MAGIC) { missing_mesh++; return; }
            const Texture *nmt = nullptr;
            float wm[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
            if (kind == 0) {
                char p[160];
                std::snprintf(p, sizeof p, "textures/terrain/%s/%s.%d.%d.%d_n.dds", wl, wl, L, x, y);
                if (opt.nm) nmt = texture(osk_path_key(p));
                if (!nmt) lod_stats.missing_nm++;
                wm[3] = x * (float)OSK_CELL_SIZE; wm[7] = y * (float)OSK_CELL_SIZE;
                lod_stats.blocks[lvl_i(L)]++;
            } else {
                lod_stats.obj_blocks[lvl_i(L)]++;
            }
            // matrices must outlive deferred draws: keep them in a stable store
            lod_mats.push_back(std::vector<float>(wm, wm + 12));
            cur_mesh_key = e->mesh_key; cur_form = 0;
            draw_mesh(r, cam, m, lod_mats.back().data(), true, nmt);
        };
        if (opt.tree_lod) draw_tree_lod(r, cam, wh);
        for (int kind = 0; kind < 2; kind++) {
            // roots: blocks with no coarser block containing them
            for (auto &kv : idx) {
                int k = std::get<0>(kv.first), L = std::get<1>(kv.first), x = std::get<2>(kv.first), y = std::get<3>(kv.first);
                if (k != kind) continue;
                bool parent = false;
                for (int P = L * 2; P <= 32 && !parent; P *= 2) {
                    int px = (int)std::floor((float)x / P) * P, py = (int)std::floor((float)y / P) * P;
                    parent = has(kind, P, px, py);
                }
                if (!parent) visit(kind, L, x, y);
            }
        }
        cull_loaded = false;
    }
    std::deque<std::vector<float>> lod_mats;
};

}  // namespace

#include "measure_tiling.inc"
#include "atsolid_scan.inc"

int main(int argc, char **argv) {
    std::string data = OSK_DEFAULT_DATA, out = "view.png", weather = "SkyrimClearFF";
    std::string atsolid_out, atsolid_in;
    std::vector<std::string> mesh_overlays; // T-D1 --mesh-overlay (repeatable, the last one wins)
    std::vector<std::string> late_pak_paths; // --pak: mounted after textures.osk (repeatable, the last one wins)
    Camera cam{};
    cam.w = 960; cam.h = 544;
    float yaw_deg = 0, pitch_deg = -10, fov_deg = 65.f;
    bool have_pos = false, have_cell = false, have_sun = false, have_hour = false, no_weather = false;
    int cell_x = 0, cell_y = 0, radius = 2, mt_x = 0, mt_y = 0, terrain_radius = -1;
    bool measure = false, snow = true;
    float eye = -1.f, gamma = 1.f;
    std::vector<std::pair<int, int>> picks;
    u32 world_form = 0x3C;
    V3 sun = v3(0, 0, 1);
    WeatherSetup ws;
    Viewer vw;
    float refs_x = 0, refs_y = 0, refs_radius = 0;  // --refs X Y R
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        auto next = [&]() { return (i + 1 < argc) ? argv[++i] : (char *)"0"; };
        if (a == "--data") data = next();
        else if (a == "--out") out = next();
        else if (a == "--x") { cam.pos.x = (float)atof(next()); have_pos = true; }
        else if (a == "--y") cam.pos.y = (float)atof(next());
        else if (a == "--z") cam.pos.z = (float)atof(next());
        else if (a == "--cell") { cell_x = atoi(next()); cell_y = atoi(next()); have_cell = true; }
        else if (a == "--yaw") yaw_deg = (float)atof(next());
        else if (a == "--pitch") pitch_deg = (float)atof(next());
        else if (a == "--fov") fov_deg = (float)atof(next());
        else if (a == "--radius") radius = atoi(next());
        else if (a == "--terrain-radius") terrain_radius = atoi(next()); // E4: terrain ring wider than the ref radius
        else if (a == "--w") cam.w = atoi(next());
        else if (a == "--h") cam.h = atoi(next());
        else if (a == "--world") world_form = (u32)strtoul(next(), nullptr, 0);
        else if (a == "--terrain-uv") vw.opt.terrain_uv = (float)atof(next());
        else if (a == "--near-radius") vw.opt.near_radius = (float)atof(next());
        else if (a == "--foliage-wrap") vw.opt.foliage_wrap = (float)atof(next());
        else if (a == "--lod-dist") std::sscanf(next(), "%f,%f,%f", &vw.opt.lod_dist[0], &vw.opt.lod_dist[1], &vw.opt.lod_dist[2]);
        else if (a == "--no-tex") vw.opt.use_tex = false;
        else if (a == "--no-nm") vw.opt.nm = false;
        else if (a == "--no-glowmap") vw.opt.glowmap = false;
        else if (a == "--no-heuristic-skips") vw.opt.heuristics = false;
        else if (a == "--no-lod") vw.opt.lod = false;
        else if (a == "--mesh-lod-px") vw.opt.mesh_lod_px = (float)atof(next());
        else if (a == "--mesh-overlay") mesh_overlays.push_back(next());  // T-D1: extra mesh pak mounted after meshes.osk
        else if (a == "--pak") late_pak_paths.push_back(next());          // extra pak mounted after textures.osk
        else if (a == "--lodblk-off") vw.opt.lodblk_lod = false; // T-D1
        else if (a == "--vs-legacy") vw.opt.vs_legacy = true;
        else if (a == "--no-tree-fade") vw.opt.tree_near_fade = false;
        else if (a == "--no-tree-lod") vw.opt.tree_lod = false;
        else if (a == "--no-watr") vw.opt.watr = false;
        else if (a == "--grass") vw.opt.grass = true;
        else if (a == "--grass-match-density") vw.opt.grass_match = true;
        else if (a == "--grass-spacing") vw.opt.grass_spacing = (float)atof(next());
        else if (a == "--grass-radius") vw.opt.grass_radius = (float)atof(next());
        else if (a == "--no-snow") snow = false; // T-SNOW: <data>/snow.osk
        else if (a == "--snow-mode") vw.snow_mode = atoi(next());
        else if (a == "--no-blend") vw.opt.blend = false;
        else if (a == "--stats") vw.opt.stats = true;
        else if (a == "--talpha-stats") vw.opt.talpha = true;  // T-ALPHA pixel counters (see flush_alpha_test)
        else if (a == "--acore-gate") vw.opt.acore = vw.opt.talpha = true; // T-ACORE: opaque-core potential (see acore_gate)
        else if (a == "--acore-foliage") vw.opt.acore_foliage = true; // also sway / near-fade (FOLIAGE class) materials
        else if (a == "--acore-margin") vw.opt.acore_margin = atoi(next());
        else if (a == "--acore-mips") vw.opt.acore_mips = atoi(next());
        else if (a == "--at-order") vw.opt.at_f2b = std::string(next()) == "f2b";
        else if (a == "--atsolid-scan") atsolid_out = next(); // T-ALPHA: write the atsolid.osk sidecar and exit
        else if (a == "--atsolid") atsolid_in = next();       // T-ALPHA: --talpha-stats "never discards" = table entries
        else if (a == "--weather") weather = next();
        else if (a == "--no-weather") no_weather = true;
        else if (a == "--hour") { ws.hour = (float)atof(next()); have_hour = true; }
        else if (a == "--sun") { std::sscanf(next(), "%f,%f,%f", &sun.x, &sun.y, &sun.z); have_sun = true; }
        else if (a == "--no-grade") ws.grade = false;
        else if (a == "--brightness") gamma = 1.4f - 0.8f * (float)atof(next()); // the settings' slider, 0..1 (ui.c osk_ui_gamma)
        else if (a == "--no-hdr") ws.hdr_scale = false;  // pre-T-LIGHT model (engine/env light_off)
        else if (a == "--hdr") ws.hdr_scale = true;      // default since T-LIGHT (engine/env parity)
        else if (a == "--flat-ambient") ws.use_dalc = false;
        else if (a == "--grade-mid") ws.grade_mid = (float)atof(next());
        else if (a == "--eye") eye = (float)atof(next());
        else if (a == "--pick") { int px = atoi(next()); int py = atoi(next()); picks.push_back({px, py}); }
        else if (a == "--refs") { refs_x = (float)atof(next()); refs_y = (float)atof(next()); refs_radius = (float)atof(next()); }
        else if (a == "--measure-tiling") { mt_x = atoi(next()); mt_y = atoi(next()); measure = true; }
        else { std::fprintf(stderr, "unknown arg %s\n", a.c_str()); return 2; }
    }
    PakView world, worlds[2], meshes, textures;
    std::vector<std::unique_ptr<PakView>> overlays;
    bool hw = world.open(data + "/world_tamriel.osk");
    bool hm = meshes.open(data + "/meshes.osk");
    bool ht = textures.open(data + "/textures.osk");
    for (const std::string &o : mesh_overlays) {
        overlays.push_back(std::make_unique<PakView>());
        if (!overlays.back()->open(o)) overlays.pop_back();
    }
    std::vector<std::unique_ptr<PakView>> late_paks;
    for (const std::string &o : late_pak_paths) {
        late_paks.push_back(std::make_unique<PakView>());
        if (!late_paks.back()->open(o)) late_paks.pop_back();
    }
    std::printf("paks: world=%d meshes=%d textures=%d overlays=%zu late=%zu\n", hw, hm, ht, overlays.size(), late_paks.size());
    if (hw) vw.paks.paks.push_back(&world);
    if (worlds[0].open(data + "/world_whiterun.osk")) vw.paks.paks.push_back(&worlds[0]);  // slice data set: the city
    if (worlds[1].open(data + "/worlds.osk")) vw.paks.paks.push_back(&worlds[1]);          // whole game: child worlds
    if (hm) vw.paks.paks.push_back(&meshes);
    for (auto &o : overlays) vw.paks.paks.push_back(o.get());
    if (ht) vw.paks.paks.push_back(&textures);
    for (auto &o : late_paks) vw.paks.paks.push_back(o.get());
    if (!hw) { std::fprintf(stderr, "no world pak\n"); return 1; }
    PakView snow_pak;
    if (snow && snow_pak.open(data + "/snow.osk")) {
        u32 sz = 0;
        auto *h = (const OskSnowHeader *)snow_pak.get(osk_path_key(OSK_SNOW_KEY_PATH), &sz);
        if (h && sz >= sizeof *h && h->magic == OSK_SNOW_MAGIC && h->version == OSK_SNOW_VERSION &&
            h->param_offset + (u64)h->param_count * sizeof(OskSnowParam) <= sz &&
            h->stat_offset + (u64)h->stat_count * sizeof(OskSnowStat) <= sz) {
            auto *sp = (const OskSnowParam *)((const u8 *)h + h->param_offset);
            auto *ss = (const OskSnowStat *)((const u8 *)h + h->stat_offset);
            for (u32 i = 0; i < h->stat_count; i++)
                if (ss[i].param < h->param_count) vw.snow_table[ss[i].base_form_id] = &sp[ss[i].param];
        }
        std::printf("snow: %zu STATs\n", vw.snow_table.size());
    }
    if (measure) return measure_tiling(vw, world_form, mt_x, mt_y, out);
    if (!atsolid_in.empty()) {
        PakView ap;
        u32 sz = 0;
        const u8 *p = ap.open(atsolid_in) ? ap.get(osk_synth_key(OSK_ASSET_ATSOLID, 0, 0, 0), &sz) : nullptr;
        const OskAtSolidHeader *h = (const OskAtSolidHeader *)p;
        if (!p || sz < sizeof *h || h->magic != OSK_ATSOLID_MAGIC) { std::fprintf(stderr, "bad --atsolid %s\n", atsolid_in.c_str()); return 1; }
        const OskAtSolidEntry *e = (const OskAtSolidEntry *)(p + h->entry_offset);
        u32 stale = 0;
        for (u32 i = 0; i < h->entry_count; i++) {
            // the runtime (resource.c at_solid_patch) ignores an entry whose mounted mesh entry differs: so does this
            const OskPakEntry *me = nullptr;
            for (size_t o = late_paks.size(); !me && o-- > 0;) me = late_paks[o]->find(e[i].mesh_key);
            for (size_t o = overlays.size(); !me && o-- > 0;) me = overlays[o]->find(e[i].mesh_key);
            if (!me && hm) me = meshes.find(e[i].mesh_key);
            if (!me || me->offset != e[i].src_offset || me->size != e[i].src_size) { stale++; continue; }
            vw.at_table[e[i].mesh_key] = e[i].material_mask;
        }
        if (stale) std::printf("atsolid: WARNING %u of %u entries stale (ignored, as on the Vita): rebuild it\n", stale, h->entry_count);
        vw.at_table_on = true;
        std::printf("atsolid: %u meshes from %s\n", h->entry_count, atsolid_in.c_str());
    }
    if (!atsolid_out.empty()) {
        std::vector<PakView *> mp;
        if (hm) mp.push_back(&meshes);
        for (auto &o : overlays) mp.push_back(o.get());
        for (auto &o : late_paks) mp.push_back(o.get());
        return atsolid_scan(vw, mp, atsolid_out);
    }

    // frame constants
    if (!no_weather) {
        EnvDump env;
        std::string log;
        if (!env.load(data + "/env_dump.txt")) std::printf("no env_dump.txt: default frame constants\n");
        else if (!apply_weather(env, weather, ws, vw.F, &log)) std::printf("weather %s not found: defaults\n", weather.c_str());
        else std::printf("%s\n", log.c_str());
    }
    vw.F.grade_on = ws.grade;
    if (have_sun) vw.F.sun_dir = norm(sun);
    else if (have_hour) vw.F.sun_dir = sun_dir_for_hour(ws.hour);

    // a child world that uses its parent's land (PNAM bit 0, e.g. WhiterunWorld) reads the parent's terrain (as the engine)
    u32 terrain_world = world_form;
    if (auto *wh = (const OskWorldHeader *)vw.paks.get(osk_synth_key(OSK_ASSET_WORLD, world_form, 0, 0)))
        if ((wh->reserved[1] & 1u) && wh->reserved[0]) terrain_world = wh->reserved[0];
    if (have_cell && !have_pos) cam.pos = v3((cell_x + 0.5f) * OSK_CELL_SIZE, (cell_y + 0.5f) * OSK_CELL_SIZE, 0);
    int ccx = (int)std::floor(cam.pos.x / OSK_CELL_SIZE), ccy = (int)std::floor(cam.pos.y / OSK_CELL_SIZE);
    if (!have_pos) {
        u32 sz;
        auto *th = (const OskTerrainHeader *)vw.paks.get(osk_synth_key(OSK_ASSET_TERRAIN, terrain_world, (u32)ccx, (u32)ccy), &sz);
        cam.pos.z = th ? (th->z_min + th->z_max) * 0.5f + 600.f : 2000.f;
    }
    if (eye >= 0.f) {  // --eye H: camera at terrain height under (x, y) + H (bilinear on the LAND grid)
        u32 sz;
        auto *th = (const OskTerrainHeader *)vw.paks.get(osk_synth_key(OSK_ASSET_TERRAIN, terrain_world, (u32)ccx, (u32)ccy), &sz);
        if (th && th->magic == OSK_TERRAIN_MAGIC) {
            float lx = cam.pos.x - ccx * (float)OSK_CELL_SIZE, ly = cam.pos.y - ccy * (float)OSK_CELL_SIZE;
            int q = (lx >= 2048.f ? 1 : 0) + (ly >= 2048.f ? 2 : 0);
            float qx = (lx - (q & 1) * 2048.f) / 128.f, qy = (ly - (q >> 1) * 2048.f) / 128.f;
            int ix = std::min(15, (int)qx), iy = std::min(15, (int)qy);
            float fx = qx - ix, fy = qy - iy;
            const u8 *vb = (const u8 *)th + th->quad[q].vertex_offset;
            auto hz = [&](int i, int j) { return ((const s16 *)(vb + (j * 17 + i) * 16))[2] * th->pos_scale[2] + th->pos_bias[2]; };
            float z = (hz(ix, iy) * (1 - fx) + hz(ix + 1, iy) * fx) * (1 - fy) + (hz(ix, iy + 1) * (1 - fx) + hz(ix + 1, iy + 1) * fx) * fy;
            cam.pos.z = z + eye;
        }
    }
    cam.yaw = yaw_deg * (float)M_PI / 180.f;
    cam.pitch = pitch_deg * (float)M_PI / 180.f;
    cam.fov_4_3 = fov_deg * (float)M_PI / 180.f;
    cam.setup();

    Frame fb;
    fb.w = cam.w; fb.h = cam.h;
    fb.rgb.assign((size_t)fb.w * fb.h * 3, 0);
    fb.depth.assign((size_t)fb.w * fb.h, 1e30f);
    if (!picks.empty() || vw.opt.talpha) fb.id.assign((size_t)fb.w * fb.h, -1);
    if (vw.opt.talpha) {
        fb.cls.assign((size_t)fb.w * fb.h, (u8)TA_C_SKY);
        fb.atdepth.assign((size_t)fb.w * fb.h, 1e30f);
    }
    for (int y = 0; y < fb.h; y++)
        for (int x = 0; x < fb.w; x++) {
            V3 c = sh_sky(vw.F, cam.world_dir(x + 0.5f, y + 0.5f));
            float *p = &fb.rgb[((size_t)y * fb.w + x) * 3];
            p[0] = c.x; p[1] = c.y; p[2] = c.z;
        }
    Raster r{};
    r.fb = &fb; r.cam = &cam; r.F = &vw.F;
    r.ta = vw.opt.talpha;
    r.water.refl = vw.F.sky[1];
    vw.load_water(world_form);
    vw.water_params(vw.lod_water_form, r.water);  // default for .btr LOD water shapes (OSK_MAT_WATER)
    auto t0 = std::chrono::steady_clock::now();
    int cells = 0, refs = 0;
    if (terrain_radius < 0) terrain_radius = radius;
    const int loop_r = std::max(radius, terrain_radius);
    for (int cy = ccy - loop_r; cy <= ccy + loop_r; cy++) {
        for (int cx = ccx - loop_r; cx <= ccx + loop_r; cx++) {
            u32 sz;
            const bool in_t = std::abs(cx - ccx) <= terrain_radius && std::abs(cy - ccy) <= terrain_radius;
            const bool in_r = std::abs(cx - ccx) <= radius && std::abs(cy - ccy) <= radius;
            auto *th = in_t ? (const OskTerrainHeader *)vw.paks.get(osk_synth_key(OSK_ASSET_TERRAIN, terrain_world, (u32)cx, (u32)cy), &sz) : nullptr;
            if (th && th->magic == OSK_TERRAIN_MAGIC) { vw.draw_terrain(r, cam, th); vw.loaded_cells.insert({cx, cy}); }
            if (!in_r) continue;
            auto *ch = (const OskCellHeader *)vw.paks.get(osk_synth_key(OSK_ASSET_CELL, world_form, (u32)cx, (u32)cy), &sz);
            if (!ch || ch->magic != OSK_CELL_MAGIC) continue;
            cells++;
            if (ch->flags & OSK_CELLF_HAS_WATER) {
                float dx = (cx + 0.5f) * OSK_CELL_SIZE - cam.pos.x, dy = (cy + 0.5f) * OSK_CELL_SIZE - cam.pos.y;
                vw.water_quads.push_back({dx * dx + dy * dy, cx, cy, ch->water_height, ch->water_form_id});
            }
            const u8 *cb = (const u8 *)ch;
            const OskCellRef *rf = (const OskCellRef *)(cb + ch->ref_offset);
            const u64 *mk = (const u64 *)(cb + ch->mesh_offset);
            if (refs_radius > 0.f) {  // --refs: list every ref (drawn or not) near a point
                for (u32 i = 0; i < ch->ref_count; i++) {
                    const OskCellRef &f = rf[i];
                    const float dx = f.sphere[0] - refs_x, dy = f.sphere[1] - refs_y;
                    if (std::sqrt(dx * dx + dy * dy) > refs_radius + f.sphere[3]) continue;
                    const char *nm = "-", *res = "";
                    if (f.mesh_index != 0xFFFF) {
                        res = " MISSING";
                        for (PakView *pv : vw.paks.paks)
                            if (const OskPakEntry *e = pv->find(mk[f.mesh_index])) { nm = pv->name(e); res = ""; break; }
                    }
                    u32 ep = 0, epf = 0;
                    const OskCellEnableParent *et = (const OskCellEnableParent *)(cb + ch->enable_parent_offset);
                    for (u32 k = 0; k < ch->enable_parent_count; k++)
                        if (et[k].ref_index == i) { ep = et[k].parent_form_id; epf = et[k].flags; }
                    std::printf("ref %08X base %08X flags 0x%X parent %08X/%X pos %.0f %.0f %.0f r %.0f %s%s\n", f.form_id, f.base_form_id,
                                f.flags, ep, epf, f.pos[0], f.pos[1], f.pos[2], f.sphere[3], nm, res);
                }
            }
            for (u32 i = 0; i < ch->ref_count; i++) {
                const OskCellRef &ref = rf[i];
                if (ref.mesh_index == 0xFFFF || (ref.flags & (OSK_REFF_MARKER | OSK_REFF_DISABLED))) continue;
                auto *m = (const OskMeshHeader *)vw.paks.get(mk[ref.mesh_index]);
                if (!m || m->magic != OSK_MESH_MAGIC) { vw.missing_mesh++; continue; }
                vw.cur_mesh_key = mk[ref.mesh_index]; vw.cur_form = ref.form_id;
                auto sit = vw.snow_table.find(ref.base_form_id);
                vw.cur_snow = sit != vw.snow_table.end() ? sit->second : nullptr;
                vw.draw_mesh(r, cam, m, ref.world);
                vw.cur_snow = nullptr;
                refs++;
            }
        }
    }
    if (vw.opt.grass) vw.draw_grass(r, cam, world_form);
    if (vw.opt.lod) vw.draw_lod(r, cam, world_form, "tamriel");
    if (vw.opt.acore) { vw.acore_gate(r, cam); return 0; }
    if (vw.opt.talpha) {
        vw.flush_alpha_test(r, cam);
        // T-ALPHA report (HOST): pixel counts of the frame before water / translucent draws, in screens of w*h pixels
        const double S = (double)fb.w * fb.h;
        u64 vis[TA_C_N] = {}, nm_tot[2] = {}, nm_small[3][2] = {};
        const float thr[3] = {16.f, 32.f, 64.f};
        u32 nm_draws_n = 0, nm_small_draws[3] = {};
        // T-M3: wider normal-map program LOD radii (quality profiles), visible normal-mapped pixels below each
        const float thr_m3[5] = {48.f, 96.f, 128.f, 192.f, 256.f};
        u64 nm_m3[5] = {};
        for (size_t i = 0; i < fb.cls.size(); i++) {
            vis[fb.cls[i]]++;
            const int id = fb.id[i];
            if (id < 0) continue;
            const DrawRec &d = vw.recs[(size_t)id];
            if (d.vcls != TA_C_LITNM && d.vcls != TA_C_LITNM_SPEC) continue;
            const int sp = d.vcls == TA_C_LITNM_SPEC;
            nm_tot[sp]++;
            for (int t = 0; t < 3; t++) if (d.rpx >= 0.f && d.rpx < thr[t]) nm_small[t][sp]++;
            for (int t = 0; t < 5; t++) if (d.rpx >= 0.f && d.rpx < thr_m3[t]) nm_m3[t]++;
        }
        std::printf("talpha: normal-mapped visible below radius 48/96/128/192/256 px (T-M3): %.3f/%.3f/%.3f/%.3f/%.3f screens\n",
                    nm_m3[0] / S, nm_m3[1] / S, nm_m3[2] / S, nm_m3[3] / S, nm_m3[4] / S);
        for (const DrawRec &d : vw.recs) {
            if (d.vcls != TA_C_LITNM && d.vcls != TA_C_LITNM_SPEC) continue;
            nm_draws_n++;
            for (int t = 0; t < 3; t++) if (d.rpx >= 0.f && d.rpx < thr[t]) nm_small_draws[t]++;
        }
        const TAStats &t = r.ta_st;
        std::printf("talpha: order %s | screens of %dx%d px\n", vw.opt.at_f2b ? "f2b bands" : "state", fb.w, fb.h);
        for (int so = 0; so < 2; so++) {
            std::printf("talpha[%s]: %llu draws %llu tris | fragments vs scene depth (punch-through shaded) %.3f, alpha pass "
                        "%.3f | vs alpha-test-only depth (early pre-pass) %.3f, alpha pass %.3f\n",
                        so ? "never-discards" : "cutout", (unsigned long long)t.at_draws[so], (unsigned long long)t.at_tris[so],
                        t.pt_frag[so] / S, t.pt_pass[so] / S, t.pt_early_frag[so] / S, t.pt_early_pass[so] / S);
            std::printf("talpha[%s]: opaque pixels hidden behind its solid texels:", so ? "never-discards" : "cutout");
            u64 hid = 0;
            for (int c = 0; c < TA_C_N; c++) {
                hid += t.hidden[so][c];
                if (t.hidden[so][c]) std::printf(" %s %.3f", ta_cls_name[c], t.hidden[so][c] / S);
            }
            std::printf(" (total %.3f)\n", hid / S);
        }
        std::printf("talpha[cutout, never-discards triangles]: %llu tris | punch-through fragments %.3f | opaque pixels hidden "
                    "behind them %.3f\n", (unsigned long long)t.split_tris, t.split_frag / S, t.split_vis_hidden / S);
        std::printf("talpha: visible by class:");
        for (int c = 0; c < TA_C_N; c++) std::printf(" %s %.3f", ta_cls_name[c], vis[c] / S);
        std::printf("\n");
        std::printf("talpha: normal-mapped visible %.3f (litnm %.3f, litnm_spec %.3f), %u draws; radius < 16/32/64 px: "
                    "%.3f/%.3f/%.3f screens (spec %.3f/%.3f/%.3f), %u/%u/%u draws\n",
                    (nm_tot[0] + nm_tot[1]) / S, nm_tot[0] / S, nm_tot[1] / S, nm_draws_n,
                    (nm_small[0][0] + nm_small[0][1]) / S, (nm_small[1][0] + nm_small[1][1]) / S,
                    (nm_small[2][0] + nm_small[2][1]) / S, nm_small[0][1] / S, nm_small[1][1] / S, nm_small[2][1] / S,
                    nm_small_draws[0], nm_small_draws[1], nm_small_draws[2]);
    }
    vw.draw_water_quads(r, cam);
    vw.flush_translucent(r, cam);
    double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();

    std::vector<u8> px((size_t)fb.w * fb.h * 3);
    for (size_t i = 0; i < px.size(); i++) { float v = sat(fb.rgb[i]); px[i] = (u8)(osk_gamma(v, gamma) * 255.f + 0.5f); }
    if (vw.opt.stats) { /* T-LIGHT: frame luminance before the 8-bit clip (with --no-grade: Skyrim's adapted scene
                           luminance, the contrast pivot; engine/env estimates it on the CPU) */
        double sum = 0;
        size_t over = 0, n = (size_t)fb.w * fb.h;
        for (size_t i = 0; i < n; i++) {
            const float *p = &fb.rgb[i * 3];
            float l = 0.2125f * p[0] + 0.7154f * p[1] + 0.0721f * p[2];
            sum += l;
            over += (p[0] > 1.f || p[1] > 1.f || p[2] > 1.f);
        }
        auto lu = [](V3 c) { return 0.2125f * c.x + 0.7154f * c.y + 0.0721f * c.z; };
        std::printf("frame luma mean %.4f, pixels with a channel > 1: %.2f%% | luma ambient %.4f sun %.4f sun.z %.3f fog far %.4f\n",
                    sum / (double)n, 100.0 * (double)over / (double)n,
                    lu(v3(vw.F.ambient[0][3], vw.F.ambient[1][3], vw.F.ambient[2][3])), lu(vw.F.sun_color), vw.F.sun_dir.z,
                    lu(vw.F.fog_far));
    }
    png_write(out.c_str(), fb.w, fb.h, px.data());
    std::printf("cam (%.0f %.0f %.0f) cell (%d,%d) yaw %.1f pitch %.1f fov %.1f | cells %d refs %d tris %llu drawn %llu px %llu | "
                "missing mesh %llu tex %llu | translucent draws %llu skipped %llu nm-tier draws %llu | %.0f ms -> %s\n",
                cam.pos.x, cam.pos.y, cam.pos.z, ccx, ccy, yaw_deg, pitch_deg, fov_deg, cells, refs, (unsigned long long)r.tris_in,
                (unsigned long long)r.tris_drawn, (unsigned long long)r.pixels, (unsigned long long)vw.missing_mesh,
                (unsigned long long)vw.missing_tex, (unsigned long long)vw.blended_draws, (unsigned long long)vw.skipped_effect,
                (unsigned long long)vw.nm_draws, ms, out.c_str());
    if (vw.opt.lod)
        std::printf("lod: terrain blocks L4/8/16/32 = %d/%d/%d/%d, object blocks = %d/%d/%d/%d, terrain blocks without _n = %d\n",
                    vw.lod_stats.blocks[0], vw.lod_stats.blocks[1], vw.lod_stats.blocks[2], vw.lod_stats.blocks[3],
                    vw.lod_stats.obj_blocks[0], vw.lod_stats.obj_blocks[1], vw.lod_stats.obj_blocks[2], vw.lod_stats.obj_blocks[3],
                    vw.lod_stats.missing_nm);
    if (vw.opt.lod && vw.opt.tree_lod)
        std::printf("tree lod: %d blocks, %d billboards drawn, %d cells hidden (loaded)\n", vw.tree_stats.blocks, vw.tree_stats.instances,
                    vw.tree_stats.hidden_cells);
    std::printf("water: OSKQ table %s, %d water draws with WATR parameters\n", vw.wtab ? "yes" : "no", vw.water_watr_used);
    if (vw.opt.grass)
        std::printf("grass: %d cells, %d candidate points, %d instances, %llu triangles submitted\n", vw.grass_stats.cells,
                    vw.grass_stats.points, vw.grass_stats.instances, (unsigned long long)vw.grass_stats.tris);
    for (auto &pk : picks) {
        if (pk.first < 0 || pk.second < 0 || pk.first >= fb.w || pk.second >= fb.h) continue;
        int id = fb.id[(size_t)pk.second * fb.w + pk.first];
        if (id < 0) { std::printf("pick %d,%d: sky\n", pk.first, pk.second); continue; }
        const DrawRec &d = vw.recs[(size_t)id];
        const char *name = "";
        for (PakView *pv : vw.paks.paks) if (const OskPakEntry *e = pv->find(d.mesh_key)) { name = pv->name(e); break; }
        std::printf("pick %d,%d: %s sub %u ref %08X prog %s matflags 0x%X blend %u/%u aref %u\n", pk.first, pk.second,
                    d.mesh_key ? name : "(terrain)", d.sub, d.form, prog_name[d.prog], d.flags, d.src, d.dst, d.aref);
        { // world point under the pixel (depth = view z)
            const float zd = fb.depth[(size_t)pk.second * fb.w + pk.first];
            const V3 dir = cam.world_dir(pk.first + 0.5f, pk.second + 0.5f);
            const V3 hp = cam.pos + dir * (zd / dot(dir, cam.fwd));
            std::printf("    at %.0f %.0f %.0f (view z %.0f)\n", hp.x, hp.y, hp.z, zd);
        }
        auto nm = [&](u64 k) { for (PakView *pv : vw.paks.paks) if (const OskPakEntry *e = pv->find(k)) return pv->name(e); return "?"; };
        float c[4] = {0, 0, 0, 0};
        if (const Texture *t = vw.texture(d.dkey)) t->sample(0.5f, 0.5f, t->mips - 1, c);
        std::printf("    diffuse %s (mean %.2f %.2f %.2f a %.2f) normal %s emissive %.2f %.2f %.2f x%.2f alpha %.2f\n", d.dkey ? nm(d.dkey) : "-",
                    c[0], c[1], c[2], c[3], d.nkey ? nm(d.nkey) : "-", d.emit[0], d.emit[1], d.emit[2], d.emit[3], d.alpha);
    }
    if (vw.opt.stats) {
        std::printf("skipped: refraction shimmer %llu, fx emitters without alpha %llu\n", (unsigned long long)vw.skipped_refraction,
                    (unsigned long long)vw.skipped_fx);
        if (vw.opt.mesh_lod_px > 0.f)
            std::printf("mesh lod (%.2f px): draws L1 %llu L2 %llu, tris saved %llu\n", vw.opt.mesh_lod_px,
                        (unsigned long long)vw.mesh_lod_draws[0], (unsigned long long)vw.mesh_lod_draws[1],
                        (unsigned long long)vw.mesh_lod_tris_saved);
        std::printf("program tris:");
        for (int i = 0; i < 9; i++) std::printf(" %s=%llu", prog_name[i], (unsigned long long)r.prog_tris[i]);
        std::printf("\n");
    }
    return 0;
}
