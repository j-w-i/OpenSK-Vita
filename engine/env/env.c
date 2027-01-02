/* Environment runtime. See env.h and docs/env/WEATHER_NOTES.md. */
#include "env/env.h"

#include <math.h>
#include <limits.h>
#include <string.h>

#define PI_F 3.14159265358979323846f
#define TREE_LOD_SUN 0.85f /* T-LODLIGHT, osk_env_apply_frame_view */
/* How weathers follow each other (TESV.exe 0x593470, 0x591a80, 0x5923b0): one stays for (255 - the climate's volatility) * 22 / 255 + 1
 * game hours, then another of the region's (else the climate's) is rolled; entering another region the old one may stay, the likelier the
 * younger it is. The change takes fWeatherTransMin + trans_delta / 255 * (fWeatherTransMax - fWeatherTransMin) game hours. */
#define TRANS_MIN_HOURS 0.01f
#define TRANS_MAX_HOURS 0.25f
#define TRANS_FAST 16.0f /* fWeatherTransAccel, Skyrim.esm */
#define ARRIVE_UPDATES 3u /* the player's place is known a frame or two after the worldspace */
#define REGION_RECHECK_UNITS 256.0f

#define TABLE(env, type, name) ((const type *)(const void *)((env)->base + (env)->hdr->name.offset))

static f32 clamp01(f32 v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }
static f32 lerpf(f32 a, f32 b, f32 t) { return a + (b - a) * t; }
static f32 luma(const f32 *c) { return 0.2125f * c[0] + 0.7154f * c[1] + 0.0721f * c[2]; }

static void normalize3(f32 *v)
{
    f32 l = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (l > 1e-12f) { v[0] /= l; v[1] /= l; v[2] /= l; }
    else { v[0] = 0; v[1] = 0; v[2] = 1; }
}

/* ---------------------------------------------------------------- load */

static int table_ok(const OskEnvHeader *h, OskEnvTable t, size_t elem)
{
    if (t.offset % 8u || t.offset < sizeof(OskEnvHeader) || t.offset > h->total_size) return 0;
    return t.count <= (h->total_size - t.offset) / elem;
}

static int range_ok(u32 first, u32 count, u32 total) { return first <= total && count <= total - first; }

int osk_env_init(OskEnv *env, const void *payload, u32 size)
{
    memset(env, 0, sizeof *env);
    if (!payload || size < sizeof(OskEnvHeader) || ((uintptr_t)payload & 7u)) return OSK_ERR_FORMAT;
    const OskEnvHeader *h = (const OskEnvHeader *)payload;
    if (h->magic != OSK_ENV_MAGIC || h->version != OSK_ENV_VERSION || h->header_size != sizeof *h ||
        h->total_size > size)
        return OSK_ERR_FORMAT;
    if (!table_ok(h, h->weathers, sizeof(OskEnvWeather)) || !table_ok(h, h->clouds, sizeof(OskEnvCloud)) ||
        !table_ok(h, h->chances, sizeof(OskEnvChance)) || !table_ok(h, h->climates, sizeof(OskEnvClimate)) ||
        !table_ok(h, h->regions, sizeof(OskEnvRegion)) || !table_ok(h, h->polys, sizeof(OskEnvPoly)) ||
        !table_ok(h, h->points, sizeof(OskEnvPoint)) ||
        !table_ok(h, h->imagespaces, sizeof(OskEnvImagespace)) ||
        !table_ok(h, h->templates, sizeof(OskEnvTemplate)) ||
        !table_ok(h, h->interiors, sizeof(OskEnvInterior)) || !table_ok(h, h->worlds, sizeof(OskEnvWorld)) ||
        !h->weathers.count)
        return OSK_ERR_FORMAT;
    env->base = (const u8 *)payload;
    env->hdr = h;
    /* index ranges */
    const OskEnvWeather *w = TABLE(env, OskEnvWeather, weathers);
    for (u32 i = 0; i < h->weathers.count; i++)
        if (!range_ok(w[i].cloud_first, w[i].cloud_count, h->clouds.count)) return OSK_ERR_FORMAT;
    const OskEnvCloud *cl = TABLE(env, OskEnvCloud, clouds);
    for (u32 i = 0; i < h->clouds.count; i++)
        if (cl[i].layer >= 32) return OSK_ERR_FORMAT;
    const OskEnvChance *ch = TABLE(env, OskEnvChance, chances);
    for (u32 i = 0; i < h->chances.count; i++)
        if (ch[i].weather >= h->weathers.count) return OSK_ERR_FORMAT;
    const OskEnvClimate *cm = TABLE(env, OskEnvClimate, climates);
    for (u32 i = 0; i < h->climates.count; i++)
        if (!range_ok(cm[i].chance_first, cm[i].chance_count, h->chances.count)) return OSK_ERR_FORMAT;
    const OskEnvRegion *rg = TABLE(env, OskEnvRegion, regions);
    for (u32 i = 0; i < h->regions.count; i++)
        if (!range_ok(rg[i].chance_first, rg[i].chance_count, h->chances.count) ||
            !range_ok(rg[i].poly_first, rg[i].poly_count, h->polys.count))
            return OSK_ERR_FORMAT;
    const OskEnvPoly *po = TABLE(env, OskEnvPoly, polys);
    for (u32 i = 0; i < h->polys.count; i++)
        if (!range_ok(po[i].point_first, po[i].point_count, h->points.count)) return OSK_ERR_FORMAT;

    env->hour = h->start_hour;
    env->day = h->start_days_passed > 0 ? (u32)h->start_days_passed : 0;
    env->timescale = h->timescale;
    env->climate = env->region = env->interior = OSK_ENV_NONE;
    env->fallback = env->override_w = OSK_ENV_NONE;
    env->rolled = OSK_ENV_UNSET;
    env->fresh = 1;
    env->transition = 1.0f;
    env->cloud_speed_scale = 1.0f;
    env->eye_swing = 1.0f;
    env->region_dirty = 1;
    return OSK_OK;
}

/* ---------------------------------------------------------------- lookups */

/* Binary search in a table sorted by a leading u32 form id. */
static u32 find_id(const OskEnv *env, OskEnvTable t, size_t elem, u32 form_id)
{
    u32 lo = 0, hi = t.count;
    while (lo < hi) {
        u32 mid = lo + (hi - lo) / 2;
        u32 id;
        memcpy(&id, env->base + t.offset + (size_t)mid * elem, 4);
        if (id == form_id) return mid;
        if (id < form_id) lo = mid + 1;
        else hi = mid;
    }
    return OSK_ENV_NONE;
}

const OskEnvWeather *osk_env_find_weather(const OskEnv *env, u32 form_id)
{
    u32 i = find_id(env, env->hdr->weathers, sizeof(OskEnvWeather), form_id);
    return i == OSK_ENV_NONE ? NULL : TABLE(env, OskEnvWeather, weathers) + i;
}

const OskEnvClimate *osk_env_current_climate(const OskEnv *env)
{
    static const OskEnvClimate fallback = { 0, "builtin", 0, 0, 5.5f, 10.0f, 16.0f, 20.5f, 0, 3, 3, 0, 0, 0, 0 };
    u32 i = env->climate;
    if (i == OSK_ENV_NONE)
        i = find_id(env, env->hdr->climates, sizeof(OskEnvClimate), env->hdr->default_climate);
    return i == OSK_ENV_NONE ? &fallback : TABLE(env, OskEnvClimate, climates) + i;
}

/* ---------------------------------------------------------------- time of day */

/* Position of `hour` on the segment [a, b], 0..1. */
static f32 ramp(f32 hour, f32 a, f32 b) { return b > a ? clamp01((hour - a) / (b - a)) : (hour >= b ? 1.0f : 0.0f); }

void osk_env_tod_weights(const OskEnvClimate *c, f32 hour, f32 out[OSK_TOD_COUNT])
{
    const f32 rise_mid = 0.5f * (c->sunrise_begin + c->sunrise_end);
    const f32 set_mid = 0.5f * (c->sunset_begin + c->sunset_end);
    out[0] = out[1] = out[2] = out[3] = 0.0f;
    int from, to;
    f32 t;
    if (hour < c->sunrise_begin || hour >= c->sunset_end) {
        out[OSK_TOD_NIGHT] = 1.0f;
        return;
    } else if (hour < rise_mid) {
        from = OSK_TOD_NIGHT; to = OSK_TOD_SUNRISE; t = ramp(hour, c->sunrise_begin, rise_mid);
    } else if (hour < c->sunrise_end) {
        from = OSK_TOD_SUNRISE; to = OSK_TOD_DAY; t = ramp(hour, rise_mid, c->sunrise_end);
    } else if (hour < c->sunset_begin) {
        out[OSK_TOD_DAY] = 1.0f;
        return;
    } else if (hour < set_mid) {
        from = OSK_TOD_DAY; to = OSK_TOD_SUNSET; t = ramp(hour, c->sunset_begin, set_mid);
    } else {
        from = OSK_TOD_SUNSET; to = OSK_TOD_NIGHT; t = ramp(hour, set_mid, c->sunset_end);
    }
    out[from] = 1.0f - t;
    out[to] = t;
}

f32 osk_env_day_factor(const OskEnvClimate *c, f32 hour)
{
    return ramp(hour, c->sunrise_begin, c->sunrise_end) * (1.0f - ramp(hour, c->sunset_begin, c->sunset_end));
}

/* MEASURED in the real game at 21:00: a turn of 45.849 degrees about the axis (-0.08467, 0.32915, 0.94047), which points
 * north and up like a celestial pole. INFERRED (one frame measured): that axis is fixed and the stars turn about it once
 * in 24 hours, east to west. */
void osk_env_star_rotation(f32 hour, f32 out[9])
{
    static const f32 k[3] = { -0.084674f, 0.329149f, 0.940474f };
    const f32 a = (45.849f - 15.0f * (hour - 21.0f)) * (PI_F / 180.0f);
    const f32 c = cosf(a), s = sinf(a);
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) out[i * 3 + j] = k[i] * k[j] * (1.0f - c) + (i == j ? c : 0.0f);
    out[1] -= k[2] * s; out[2] += k[1] * s;
    out[3] += k[2] * s; out[5] -= k[0] * s;
    out[6] -= k[1] * s; out[7] += k[0] * s;
}

/* The sun and the moons. The sun's way is the original's (TESV.exe 5971ee): its day goes from the middle of the climate's
 * sunrise window less half of fSunAlphaTransTime to the middle of the sunset window and half of it more (7:30 to 18:30), X
 * goes straight from fSunXExtreme to minus that, Z = fSunXExtreme - |X| and Y = fSunYExtreme: the disc leans north, and it
 * stands on the horizon when it comes (over fSunAlphaTransTime, as it goes). */
#define SUN_ALPHA_TRANS 0.5f /* GMST fSunAlphaTransTime, hours */
static void eval_bodies(const OskEnv *env, const OskEnvClimate *c, OskEnvState *s)
{
    const OskEnvHeader *h = env->hdr;
    const f32 hour = s->hour, x = h->sun_dir_x_extreme, y = h->sun_y_extreme, z = fabsf(h->sun_z_extreme);
    const f32 rise = 0.5f * (c->sunrise_begin + c->sunrise_end - SUN_ALPHA_TRANS), set = 0.5f * (c->sunset_begin + c->sunset_end + SUN_ALPHA_TRANS);
    const f32 day_len = set - rise > 1.0f ? set - rise : 1.0f;
    const int is_day = hour >= rise && hour < set;
    const f32 way = is_day ? 1.0f - 2.0f * (hour - rise) / day_len
                           : 2.0f * (hour >= set ? hour - set : hour + 24.0f - set) / (24.0f - day_len) - 1.0f; /* back over the night */
    s->sun_dir[0] = way * h->sun_x_extreme; s->sun_dir[1] = y;
    s->sun_dir[2] = (1.0f - fabsf(way)) * h->sun_x_extreme * (is_day ? 1.0f : -1.0f); /* (at night it is not drawn: under the ground) */
    /* The directional light goes the same way: (X fSunDirXExtreme / fSunXExtreme, 20, 150), so it never drops under 37 degrees.
     * MEASURED in the real game too (its shader constants at 14 hours of the day). */
    s->light_dir[0] = x * way; s->light_dir[1] = 0.5f * y; s->light_dir[2] = z;
    /* The pictures' half sizes (fSunBaseSize 425, fSunGlareSize 600). The original's sky at noon is met by 1.2 and 1.7. */
    const f32 far = sqrtf(s->sun_dir[0] * s->sun_dir[0] + s->sun_dir[1] * s->sun_dir[1] + s->sun_dir[2] * s->sun_dir[2]);
    s->sun_size = far > 1.0f ? 425.0f / far : 0.0f;
    s->glare_size = far > 1.0f ? 600.0f / far : 0.0f;
    normalize3(s->sun_dir);
    normalize3(s->light_dir);
    s->sun_visibility = ramp(hour, rise, rise + SUN_ALPHA_TRANS) * (1.0f - ramp(hour, set - SUN_ALPHA_TRANS, set));

    /* moons: west-moving arcs, Secunda trailing Masser. Each moon has its own orbit: it rises later every day (a lunar
     * day longer than the solar one), so over the phase cycle it is up by day as well as by night and is drawn
     * whenever it is above the horizon. A full moon (phase 0) stands opposite the sun, a new one (4) with it; Secunda
     * keeps its own, 7% longer period, half a cycle from Masser's. */
    {
        const f32 pd = c->moon_phase_days ? (f32)c->moon_phase_days : 3.0f; /* days per phase, 8 phases */
        const f32 days = (f32)env->day + hour / 24.0f;
        /* angle behind the sun: pi at full (phase 0, opposite the sun), 2 pi at new (phase 4, with the sun) */
        const f32 lag_m = PI_F + 2.0f * PI_F * fmodf(days / (8.0f * pd), 1.0f);
        const f32 lag_s = PI_F + 2.0f * PI_F * fmodf(days / (8.0f * pd * 1.07f) + 0.5f, 1.0f);
        const f32 sun_a = 2.0f * PI_F * hour / 24.0f;
        const f32 am = sun_a - lag_m, as = sun_a - lag_s - 0.25f;
        s->masser_dir[0] = -sinf(am) * x; s->masser_dir[1] = -y * 2.0f; s->masser_dir[2] = -cosf(am) * z;
        s->secunda_dir[0] = -sinf(as) * x; s->secunda_dir[1] = -y * 3.0f; s->secunda_dir[2] = -cosf(as) * z;
    }
    normalize3(s->masser_dir);
    normalize3(s->secunda_dir);
    s->moon_phase = c->moon_phase_days ? (env->day / c->moon_phase_days) % 8u : 0;
    s->secunda_phase = c->moon_phase_days ? (u32)((f32)env->day / ((f32)c->moon_phase_days * 1.07f) + 4.0f) % 8u : 0;
    s->moons = c->moons;
    osk_env_star_rotation(hour, s->stars_rot);
}

/* ---------------------------------------------------------------- weather sampling */

typedef struct Sample {
    f32 colors[OSK_WC_COUNT][3];
    f32 dalc[OSK_AX_COUNT][3];
    f32 fog_near, fog_far, fog_power, fog_max;
    OskEnvImageParams image;
} Sample;

static const OskEnvImageParams k_neutral_image = {
    1.0f, 1.0f, 1.0f, 0.0f, { 1.0f, 1.0f, 1.0f }, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f
};

static void image_of(const OskEnv *env, u32 form_id, OskEnvImageParams *out)
{
    *out = k_neutral_image;
    u32 i = form_id ? find_id(env, env->hdr->imagespaces, sizeof(OskEnvImagespace), form_id) : OSK_ENV_NONE;
    if (i == OSK_ENV_NONE) return;
    const OskEnvImagespace *m = TABLE(env, OskEnvImagespace, imagespaces) + i;
    out->saturation = m->saturation;
    out->brightness = m->brightness;
    out->contrast = m->contrast;
    out->tint_amount = m->tint_amount;
    out->tint[0] = m->tint[0]; out->tint[1] = m->tint[1]; out->tint[2] = m->tint[2];
    out->eye_adapt_speed = m->eye_adapt_speed;
    out->eye_adapt_strength = m->eye_adapt_strength;
    out->bloom_blur_radius = m->bloom_blur_radius;
    out->bloom_threshold = m->bloom_threshold;
    out->bloom_scale = m->bloom_scale;
    out->receive_bloom_threshold = m->receive_bloom_threshold;
    out->white = m->white;
    out->sunlight_scale = m->sunlight_scale;
    out->sky_scale = m->sky_scale;
}

/* OskEnvImageParams is all f32. */
#define IMAGE_FLOATS (sizeof(OskEnvImageParams) / sizeof(f32))

static void sample_weather(const OskEnv *env, const OskEnvWeather *w, const f32 tw[OSK_TOD_COUNT], f32 day,
                           Sample *o)
{
    memset(o, 0, sizeof *o);
    f32 *img = (f32 *)&o->image;
    for (int t = 0; t < OSK_TOD_COUNT; t++) {
        const f32 k = tw[t] / 255.0f;
        if (tw[t] <= 0.0f) continue;
        for (int r = 0; r < OSK_WC_COUNT; r++)
            for (int c = 0; c < 3; c++) o->colors[r][c] += k * (f32)w->color[r][t][c];
        for (int a = 0; a < OSK_AX_COUNT; a++)
            for (int c = 0; c < 3; c++) o->dalc[a][c] += k * (f32)w->dalc[t][a][c];
        OskEnvImageParams one;
        image_of(env, w->imagespace[t], &one);
        const f32 *src = (const f32 *)&one;
        for (u32 i = 0; i < IMAGE_FLOATS; i++) img[i] += tw[t] * src[i];
    }
    o->fog_near = lerpf(w->fog_night_near, w->fog_day_near, day);
    o->fog_far = lerpf(w->fog_night_far, w->fog_day_far, day);
    o->fog_power = lerpf(w->fog_night_power, w->fog_day_power, day);
    o->fog_max = lerpf(w->fog_night_max, w->fog_day_max, day);
}

static void blend_samples(Sample *a, const Sample *b, f32 t)
{
    /* Sample is all f32. */
    f32 *pa = (f32 *)a;
    const f32 *pb = (const f32 *)b;
    for (u32 i = 0; i < sizeof(Sample) / sizeof(f32); i++) pa[i] = lerpf(pa[i], pb[i], t);
}

/* DALC colours are stored under the opposite axis of the normals they light (see notes). */
static void ambient_from_dalc(f32 dalc[OSK_AX_COUNT][3], OskEnvState *s)
{
    for (int c = 0; c < 3; c++) {
        f32 mean = 0;
        for (int a = 0; a < OSK_AX_COUNT; a++) mean += dalc[a][c];
        mean /= (f32)OSK_AX_COUNT;
        s->ambient_matrix[c][0] = 0.5f * (dalc[OSK_AX_XM][c] - dalc[OSK_AX_XP][c]);
        s->ambient_matrix[c][1] = 0.5f * (dalc[OSK_AX_YM][c] - dalc[OSK_AX_YP][c]);
        s->ambient_matrix[c][2] = 0.5f * (dalc[OSK_AX_ZM][c] - dalc[OSK_AX_ZP][c]);
        s->ambient_matrix[c][3] = mean;
        s->ambient[c] = mean;
    }
}

static void finish_fog(OskEnvState *s)
{
    f32 range = s->fog_far - s->fog_near;
    if (range < 1.0f) range = 1.0f;
    s->fog_params[0] = s->fog_near / range;
    s->fog_params[1] = 1.0f / range;
    s->fog_params[2] = s->fog_power;
    s->fog_params[3] = s->fog_max;
}

/* T-LIGHT: Skyrim's directional light is the weather/cell colour times the imagespace HDR sunlight scale
 * (2.70 at a clear noon). Because Vita renders directly to 8-bit sRGB (no 16-bit HDR buffer), we apply
 * Skyrim's Reinhard highlight knee on the CPU when luma(sun_color) > 1.35 (e.g. HelgenAttackWeather 3.0x),
 * preserving normal weathers 1:1 while preventing flat-white clipping at 0.000 ms GPU cost. */
static void hdr_knee(f32 col[3])
{
    const f32 lum = luma(col);
    if (lum > 1.35f) {
        const f32 ex = lum - 1.35f;
        const f32 target = 1.35f + ex / (1.0f + ex * 0.90f);
        const f32 sc = target / lum;
        for (int c = 0; c < 3; c++) col[c] *= sc;
    }
}

/* The weather's effect lighting (what Effect_Lighting effects, particles and spells are lit by) is an HDR light too: it
 * takes the imagespace sunlight scale like the sun. MEASURED in the real game (Sovngarde mist, MQSovngardeFog's
 * clearskysovnfogfx512.nif under SovngardeDark, sunlight scale 3.85): `shp ... sun 1` turned the mist from 125,149,205 to
 * 75,94,100 while the statue next to it stayed; unscaled, the mist was a dark film. Indoors the colour stays 1. */
static void finish_light(OskEnvState *s, int legacy)
{
    const f32 k = legacy ? 1.0f : s->image.sunlight_scale;
    for (int c = 0; c < 3; c++) s->sun_color[c] = s->sunlight[c] * k;
    if (!legacy && !s->interior) {
        hdr_knee(s->sun_color);
        for (int c = 0; c < 3; c++) s->colors[OSK_WC_EFFECT_LIGHTING][c] *= k;
        hdr_knee(s->colors[OSK_WC_EFFECT_LIGHTING]);
    }
}

/* Affine form of Skyrim's HDR tonemap + cinematic pass (imagespace002 PS #15, docs/env/LIGHTING.md):
 *   c = scene * Ld(L)/L, Ld = L (1 + L / white) / (1 + L)     (eye adaptation settled: Avg.y / Avg.x = 1)
 *   c = lerp(luma, c, saturation); c = lerp(c, luma * tint, tint amount)
 *   c = lerp(pivot, c * brightness, contrast), pivot = adapted scene luminance before the tonemap
 * The per-pixel tonemap ratio is folded in at the pivot luminance (shipped white 0.85..1.08: ratio 0.96..1.09 for
 * L <= 1, 0.99..1.05 at the pivot). The pivot is the adapted luminance Avg.x (adapt_from_raw); before the first
 * measurement, an estimate from the light. */
static void finish_grade(OskEnvState *s, int legacy, f32 adapted, f32 exp_scale)
{
    static const f32 w[3] = { 0.2125f, 0.7154f, 0.0721f };
    const OskEnvImageParams *p = &s->image;
    f32 pivot, tone = 1.0f;
    if (legacy) {
        pivot = 0.35f * (luma(s->ambient) + 0.35f * luma(s->sunlight));
    } else {
        /* Exteriors: least-squares fit of the mean frame luminance before grading (osk-view --hdr --no-grade --stats,
         * 6 views x 6 weathers x 8 hours, HOST), and 0.06 of the sunlight: Helgen at 11 h against pictures of the game,
         * whose dragon attack has a sun of 2.8 (docs/env/LIGHTING.md). Interiors: the old
         * estimate with the scaled directional light (point lights, which dominate many interiors, are not in it). */
        if (s->interior) pivot = 0.35f * (luma(s->ambient) + 0.35f * luma(s->sun_color));
        else pivot = 0.26f * luma(s->ambient) + 0.33f * luma(s->fog_far_color) + 0.06f * luma(s->sun_color);
        /* Reinhard with a white point: the tonemap's constant is white squared (docs/visual/SKYRIM_RENDERING.md 8) */
    }
    if (adapted > 0.0f && !legacy) pivot = adapted;
    s->grade_avg_luma = pivot;
    /* exposure k (eye adaptation) then Reinhard with a white point, taken at the pivot: Ld(kp) / p */
    const f32 exp_k = (exp_scale > 0.0f && !legacy) ? exp_scale : 1.0f;
    if (!legacy && p->white > 0.05f) {
        const f32 kp = exp_k * pivot;
        tone = kp * (1.0f + kp / (p->white * p->white)) / (1.0f + kp) / fmaxf(pivot, 1e-4f);
    } else {
        tone = exp_k;
    }
    s->grade_tone = tone;
    f32 sat[3][3], tint[3][3];
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 3; c++) {
            sat[r][c] = (r == c ? p->saturation : 0.0f) + (1.0f - p->saturation) * w[c];
            tint[r][c] = (r == c ? 1.0f - p->tint_amount : 0.0f) + p->tint_amount * p->tint[r] * w[c];
        }
    const f32 gain = p->contrast * p->brightness * tone;
    for (int r = 0; r < 3; r++) {
        for (int c = 0; c < 3; c++)
            s->grade[r][c] = gain * (tint[r][0] * sat[0][c] + tint[r][1] * sat[1][c] + tint[r][2] * sat[2][c]);
        s->grade[r][3] = (1.0f - p->contrast) * pivot;
    }
}

/* ---------------------------------------------------------------- clouds, precipitation */

typedef struct CloudTmp { OskEnvCloudState c; int used; } CloudTmp;

static const OskEnvCloud *layer_of(const OskEnv *env, const OskEnvWeather *w, u32 layer)
{
    const OskEnvCloud *cl = TABLE(env, OskEnvCloud, clouds) + w->cloud_first;
    for (u32 i = 0; i < w->cloud_count; i++)
        if (cl[i].layer == layer) return &cl[i];
    return NULL;
}

static void cloud_sample(const OskEnvCloud *c, const f32 tw[OSK_TOD_COUNT], f32 color[3], f32 *alpha)
{
    color[0] = color[1] = color[2] = 0;
    *alpha = 0;
    for (int t = 0; t < OSK_TOD_COUNT; t++) {
        for (int k = 0; k < 3; k++) color[k] += tw[t] * (f32)c->color[t][k] / 255.0f;
        *alpha += tw[t] * c->alpha[t];
    }
}

/* Keep the OSK_ENV_MAX_CLOUDS most opaque entries, most opaque first. */
static void cloud_insert(OskEnvState *s, const OskEnvCloudState *c)
{
    if (c->alpha <= 0.002f) return;
    u32 n = s->cloud_count, i = 0;
    while (i < n && s->clouds[i].alpha >= c->alpha) i++;
    if (i >= OSK_ENV_MAX_CLOUDS) return;
    if (n == OSK_ENV_MAX_CLOUDS) n--;
    for (u32 j = n; j > i; j--) s->clouds[j] = s->clouds[j - 1];
    s->clouds[i] = *c;
    s->cloud_count = n + 1;
}

static void eval_clouds(const OskEnv *env, const OskEnvWeather *prev, const OskEnvWeather *cur, f32 t,
                        const f32 tw[OSK_TOD_COUNT], OskEnvState *s)
{
    s->cloud_count = 0;
    for (u32 layer = 0; layer < 32; layer++) {
        const OskEnvCloud *a = t < 1.0f ? layer_of(env, prev, layer) : NULL;
        const OskEnvCloud *b = layer_of(env, cur, layer);
        OskEnvCloudState ca, cb;
        memset(&ca, 0, sizeof ca);
        memset(&cb, 0, sizeof cb);
        if (a) {
            cloud_sample(a, tw, ca.color, &ca.alpha);
            ca.alpha *= 1.0f - t;
            ca.texture_key = a->texture_key;
        }
        if (b) {
            cloud_sample(b, tw, cb.color, &cb.alpha);
            cb.alpha *= t;
            cb.texture_key = b->texture_key;
        }
        ca.layer = cb.layer = layer;
        ca.incoming = 0;
        cb.incoming = 1;
        ca.scroll[0] = cb.scroll[0] = env->scroll[layer][0];
        ca.scroll[1] = cb.scroll[1] = env->scroll[layer][1];
        if (a && b && a->texture_key == b->texture_key) {
            const f32 sum = ca.alpha + cb.alpha;
            const f32 k = sum > 0.0f ? cb.alpha / sum : t;
            for (int c = 0; c < 3; c++) cb.color[c] = lerpf(ca.color[c], cb.color[c], k);
            cb.alpha = sum;
            cloud_insert(s, &cb);
        } else {
            if (a) cloud_insert(s, &ca);
            if (b) cloud_insert(s, &cb);
        }
    }
    /* A two layer sky should not spend both layers on one texture. */
    if (s->cloud_count > 2 && s->clouds[1].texture_key == s->clouds[0].texture_key) {
        for (u32 i = 2; i < s->cloud_count; i++)
            if (s->clouds[i].texture_key != s->clouds[0].texture_key) {
                OskEnvCloudState pick = s->clouds[i];
                for (u32 j = i; j > 1; j--) s->clouds[j] = s->clouds[j - 1];
                s->clouds[1] = pick;
                break;
            }
    }
}

u32 osk_env_cloud_draw_order(const OskEnvState *s, u8 out[OSK_ENV_MAX_CLOUDS])
{
    const u32 n = s->cloud_count < OSK_ENV_MAX_CLOUDS ? s->cloud_count : OSK_ENV_MAX_CLOUDS;
    for (u32 i = 0; i < n; i++) { /* insertion sort by (layer, incoming): n <= 32 */
        const OskEnvCloudState *c = &s->clouds[i];
        u32 j = i;
        while (j > 0) {
            const OskEnvCloudState *p = &s->clouds[out[j - 1]];
            if (p->layer < c->layer || (p->layer == c->layer && p->incoming <= c->incoming)) break;
            out[j] = out[j - 1];
            j--;
        }
        out[j] = (u8)i;
    }
    return n;
}

/* Incoming weather starts its effect after `begin`; outgoing weather has stopped by `end`. */
static f32 fade_in(u8 begin, f32 t)
{
    f32 b = (f32)begin / 255.0f;
    if (b > 0.95f) b = 0.95f;
    return clamp01((t - b) / (1.0f - b));
}
static f32 fade_out(u8 end, f32 t)
{
    f32 e = (f32)end / 255.0f;
    if (e < 0.05f) e = 0.05f;
    return clamp01(1.0f - t / e);
}

static int has_lightning(const OskEnvWeather *w)
{
    return w->thunder_freq < 255 && (w->lightning_color[0] | w->lightning_color[1] | w->lightning_color[2]);
}

/* An effect both weathers have simply continues; otherwise it fades with its own weather. */
static f32 carry(int in_cur, int in_prev, f32 in, f32 out)
{
    if (in_cur && in_prev) return 1.0f;
    return in_cur ? in : (in_prev ? out : 0.0f);
}

static void eval_effects(const OskEnvWeather *prev, const OskEnvWeather *cur, f32 t, OskEnvState *s)
{
    const f32 in = t >= 1.0f ? 1.0f : fade_in(cur->precip_begin, t);
    const f32 out = t >= 1.0f ? 0.0f : fade_out(prev->precip_end, t);
    s->rain = carry(cur->flags & OSK_WEATHERF_RAINY, prev->flags & OSK_WEATHERF_RAINY, in, out);
    s->snow = carry(cur->flags & OSK_WEATHERF_SNOW, prev->flags & OSK_WEATHERF_SNOW, in, out);
    s->precip = carry(cur->precipitation != 0, prev->precipitation != 0, in, out);
    s->precipitation_form_id = (cur->precipitation && (in >= out || !prev->precipitation))
                                   ? cur->precipitation : (out > 0.0f ? prev->precipitation : 0);

    const f32 tin = t >= 1.0f ? 1.0f : fade_in(cur->thunder_begin, t);
    const f32 tout = t >= 1.0f ? 0.0f : fade_out(prev->thunder_end, t);
    /* Lightning: non-black colour and a frequency byte below 255 (255 = never; smaller = more
     * often, as the shipped storm records indicate). */
    const int cl = has_lightning(cur), pl = has_lightning(prev);
    s->thunder = carry(cl, pl, tin, tout);
    const OskEnvWeather *lw = cl ? cur : prev;
    s->thunder_frequency = s->thunder > 0 ? (f32)(255 - lw->thunder_freq) / 255.0f : 0.0f;
    for (int c = 0; c < 3; c++) s->lightning_color[c] = s->thunder > 0 ? (f32)lw->lightning_color[c] / 255.0f : 0.0f;

    s->wind_speed = lerpf((f32)prev->wind_speed, (f32)cur->wind_speed, t) / 255.0f;
    /* DATA wind direction: byte -> 0..360 degrees, compass (0 = north, clockwise). */
    const f32 a0 = (f32)prev->wind_dir / 256.0f * 2.0f * PI_F, a1 = (f32)cur->wind_dir / 256.0f * 2.0f * PI_F;
    f32 wx = lerpf(sinf(a0), sinf(a1), t), wy = lerpf(cosf(a0), cosf(a1), t);
    f32 l = sqrtf(wx * wx + wy * wy);
    if (l < 1e-5f) { wx = sinf(a1); wy = cosf(a1); l = 1.0f; }
    s->wind_dir[0] = wx / l;
    s->wind_dir[1] = wy / l;
    s->sun_glare = lerpf((f32)prev->sun_glare, (f32)cur->sun_glare, t) / 255.0f;
}

/* ---------------------------------------------------------------- evaluate */

static void eval_exterior(const OskEnv *env, OskEnvState *s)
{
    const OskEnvClimate *clim = osk_env_current_climate(env);
    const OskEnvWeather *all = TABLE(env, OskEnvWeather, weathers);
    const OskEnvWeather *cur = all + env->current, *prev = all + env->previous;
    const f32 t = env->transition;
    const f32 day = osk_env_day_factor(clim, s->hour);

    osk_env_tod_weights(clim, s->hour, s->tod_weight);
    eval_bodies(env, clim, s);

    Sample a, b;
    sample_weather(env, cur, s->tod_weight, day, &b);
    if (t < 1.0f) {
        sample_weather(env, prev, s->tod_weight, day, &a);
        blend_samples(&a, &b, t);
    } else {
        a = b;
    }
    memcpy(s->colors, a.colors, sizeof s->colors);
    memcpy(s->sunlight, a.colors[OSK_WC_SUNLIGHT], sizeof s->sunlight);
    ambient_from_dalc(a.dalc, s);
    memcpy(s->fog_near_color, a.colors[OSK_WC_FOG_NEAR], sizeof s->fog_near_color);
    memcpy(s->fog_far_color, a.colors[OSK_WC_FOG_FAR], sizeof s->fog_far_color);
    s->fog_near = a.fog_near;
    s->fog_far = a.fog_far;
    s->fog_power = a.fog_power;
    s->fog_max = a.fog_max;
    s->image = a.image;

    s->sky_visible = 1;
    eval_clouds(env, prev, cur, t, s->tod_weight, s);
    eval_effects(prev, cur, t, s);
    s->sun_texture = clim->sun_texture;
    s->glare_texture = clim->glare_texture;
    s->weather_form_id = cur->form_id;
    s->previous_weather_form_id = prev->form_id;
    s->transition = t;
    s->weather_flags = cur->flags;
}

/* An interior's lighting, all f32 so that two can be blended. */
typedef struct RoomLight {
    f32 dalc[OSK_AX_COUNT][3];
    f32 sunlight[3], fog_near_color[3], fog_far_color[3], dir[3];
    f32 fog_near, fog_far, fog_power, fog_max, clip;
    OskEnvImageParams image;
} RoomLight;
#define ROOM_FLOATS (sizeof(RoomLight) / sizeof(f32))
#define ROOM_EASE_SECONDS 1.0f
OSK_STATIC_ASSERT(sizeof(RoomLight) <= sizeof(((OskEnv *)0)->room_now), "OskEnv room_now");

static void room_light(const OskEnv *env, RoomLight *o)
{
    const OskEnvInterior *in = TABLE(env, OskEnvInterior, interiors) + env->interior;
    const OskEnvLighting *l = &in->light;
    u32 image = in->imagespace;
    for (u32 lo = 0, hi = env->room ? env->room_table_count : 0; lo < hi;) {
        const u32 mid = lo + (hi - lo) / 2;
        const OskEnvRoom *r = &env->rooms[mid];
        if (r->ref == env->room) {
            const u32 t = find_id(env, env->hdr->templates, sizeof(OskEnvTemplate), r->lighting_template);
            if (t != OSK_ENV_NONE) l = &TABLE(env, OskEnvTemplate, templates)[t].light;
            if (r->imagespace) image = r->imagespace;
            break;
        }
        if (r->ref < env->room) lo = mid + 1;
        else hi = mid;
    }

    u32 any = 0;
    for (int a = 0; a < OSK_AX_COUNT; a++)
        for (int c = 0; c < 3; c++) {
            o->dalc[a][c] = (f32)l->dalc[a][c] / 255.0f;
            any |= l->dalc[a][c];
        }
    if (!any)
        for (int a = 0; a < OSK_AX_COUNT; a++)
            for (int c = 0; c < 3; c++) o->dalc[a][c] = (f32)l->ambient[c] / 255.0f;

    for (int c = 0; c < 3; c++) {
        o->sunlight[c] = (f32)l->directional[c] / 255.0f;
        o->fog_near_color[c] = (f32)l->fog_near_color[c] / 255.0f;
        o->fog_far_color[c] = (f32)l->fog_far_color[c] / 255.0f;
    }
    const f32 az = (f32)l->dir_rot_xy * PI_F / 180.0f, el = (f32)l->dir_rot_z * PI_F / 180.0f;
    o->dir[0] = cosf(el) * sinf(az);
    o->dir[1] = cosf(el) * cosf(az);
    o->dir[2] = sinf(el);
    normalize3(o->dir);

    o->fog_near = l->fog_near;
    o->fog_far = l->fog_far;
    o->fog_power = l->fog_power;
    o->fog_max = l->fog_max;
    o->clip = l->clip_distance;
    image_of(env, image, &o->image);
}

/* Once per update: the lighting moves to the current room's. */
static void ease_room(OskEnv *env, f32 dt)
{
    RoomLight want;
    room_light(env, &want);
    const f32 *w = (const f32 *)&want;
    env->room_t = env->room_snap ? 1.0f : clamp01(env->room_t + dt / ROOM_EASE_SECONDS);
    env->room_snap = 0;
    for (u32 i = 0; i < ROOM_FLOATS; i++)
        env->room_now[i] = env->room_t < 1.0f ? lerpf(env->room_from[i], w[i], env->room_t) : w[i];
}

static void eval_interior(const OskEnv *env, OskEnvState *s)
{
    RoomLight r;
    if (env->room_snap) room_light(env, &r); /* before the first update in the cell */
    else memcpy(&r, env->room_now, sizeof r);
    s->interior = 1;
    ambient_from_dalc(r.dalc, s);
    for (int c = 0; c < 3; c++) {
        s->sunlight[c] = r.sunlight[c];
        s->fog_near_color[c] = r.fog_near_color[c];
        s->fog_far_color[c] = r.fog_far_color[c];
        s->light_dir[c] = r.dir[c];
    }
    normalize3(s->light_dir);
    s->fog_near = r.fog_near;
    s->fog_far = r.fog_far;
    s->fog_power = r.fog_power;
    s->fog_max = r.fog_max;
    s->clip_distance = r.clip;
    s->image = r.image;
}

/* Made from Skyrim.esm (CELL XWEM) and the textures named: what indoor water mirrors, as one colour (the mean of the four sides). */
static const struct { u32 cell; u8 rgb[3]; } k_room_mirror[] = {
    {0x0151f5u, {35, 39, 30}}, {0x01521bu, {29, 28, 29}}, {0x015226u, {35, 39, 30}}, {0x01522cu, {47, 57, 43}},
    {0x01523du, {130, 117, 82}}, {0x015254u, {35, 39, 30}}, {0x015258u, {35, 39, 30}}, {0x015273u, {35, 39, 30}},
    {0x01527fu, {35, 39, 30}}, {0x015281u, {86, 128, 138}}, {0x015282u, {35, 39, 30}}, {0x015290u, {32, 43, 41}},
    {0x01529du, {37, 38, 37}}, {0x0152a0u, {35, 39, 30}}, {0x0152a2u, {35, 39, 30}}, {0x0152a5u, {32, 43, 41}},
    {0x0152a8u, {32, 43, 41}}, {0x0152b7u, {35, 39, 30}}, {0x0152c3u, {86, 128, 138}}, {0x0161e7u, {32, 43, 41}},
    {0x0165a7u, {130, 117, 82}}, {0x016bcfu, {130, 117, 82}}, {0x016bd0u, {130, 117, 82}}, {0x01d09au, {47, 57, 43}},
    {0x021594u, {47, 57, 43}}, {0x022f53u, {47, 57, 43}}, {0x033779u, {121, 148, 165}}, {0x034864u, {130, 117, 82}},
    {0x0371ddu, {46, 53, 42}}, {0x037cc6u, {35, 39, 30}}, {0x03cbcbu, {35, 39, 30}}, {0x03dd34u, {17, 20, 20}},
    {0x03e908u, {86, 128, 138}}, {0x03fc8fu, {46, 53, 42}}, {0x0466cbu, {47, 57, 43}}, {0x0471dcu, {86, 128, 138}},
    {0x047817u, {130, 117, 82}}, {0x04b8fbu, {35, 39, 30}}, {0x054b70u, {47, 57, 43}}, {0x054d0eu, {86, 128, 138}},
    {0x059398u, {59, 64, 63}}, {0x068b99u, {130, 117, 82}}, {0x06ccbbu, {89, 108, 124}}, {0x075270u, {47, 57, 43}},
    {0x075669u, {46, 53, 42}}, {0x0778f1u, {35, 39, 30}}, {0x089d51u, {41, 42, 33}}, {0x0a1a61u, {17, 20, 20}},
    {0x0ad5a1u, {47, 57, 43}}, {0x0ae783u, {86, 128, 138}}, {0x0b6be6u, {41, 42, 33}}, {0x0ba599u, {35, 39, 30}},
    {0x0be46au, {35, 39, 30}}, {0x0d9dc7u, {89, 108, 124}}, {0x0ddf7cu, {47, 57, 43}}, {0x0ef324u, {41, 42, 33}},
};

/* What the water of a room mirrors in place of the sky: without it the pools of the ice caves were black. */
static void room_mirror(u32 cell, f32 out[3])
{
    for (u32 lo = 0, hi = (u32)(sizeof k_room_mirror / sizeof k_room_mirror[0]); lo < hi;) {
        const u32 mid = lo + (hi - lo) / 2;
        if (k_room_mirror[mid].cell == cell) {
            for (int c = 0; c < 3; c++) out[c] = (f32)k_room_mirror[mid].rgb[c] / 255.0f;
            return;
        }
        if (k_room_mirror[mid].cell < cell) lo = mid + 1;
        else hi = mid;
    }
}

void osk_env_evaluate(const OskEnv *env, OskEnvState *s)
{
    memset(s, 0, sizeof *s);
    s->hour = (f32)env->hour;
    if (s->hour >= 24.0f) s->hour = 0.0f;
    s->day = env->day;
    s->time_seconds = env->time_seconds;
    if (env->interior == OSK_ENV_NONE) {
        eval_exterior(env, s);
    } else {
        const OskEnvInterior *in = TABLE(env, OskEnvInterior, interiors) + env->interior;
        if (in->flags & OSK_ENV_INTERIORF_SHOW_SKY) eval_exterior(env, s); /* sky behind the interior */
        const f32 rain = s->rain, snow = s->snow;
        eval_interior(env, s);
        room_mirror(in->form_id, s->room_mirror);
        if (!(in->flags & OSK_ENV_INTERIORF_SHOW_SKY)) {
            s->sky_visible = 0;
            s->transition = 1.0f;
            /* no weather indoors: water's tint is neutral; Effect_Lighting effects take the cell's directional colour.
             * MEASURED in Skyrim LE (C6, Skuldafn temple mist, Skyrim 81,74,63): with 1 the mist was 129,120,105,
             * with the directional colour (BleakFallsBarrowMedium 68,79,81) 80,74,62, with its ambient (66,58,40)
             * 79,68,50, too yellow. */
            for (int c = 0; c < 3; c++) s->colors[OSK_WC_WATER_MULT][c] = 1.0f;
        } else {
            s->rain = rain;
            s->snow = snow;
        }
        /* the same where the sky shows (230 of the 590 interiors): the weather lights them only with "use sky lighting" */
        if (!(in->flags & OSK_ENV_INTERIORF_SKY_LIGHTING))
            for (int c = 0; c < 3; c++) s->colors[OSK_WC_EFFECT_LIGHTING][c] = s->sunlight[c];
    }
    if (env->water.active) {
        const OskEnvWater *w = &env->water;
        const f32 sun = s->image.sunlight_scale, sky = s->image.sky_scale;
        if (w->imagespace) image_of(env, w->imagespace, &s->image);
        /* The light stays the weather's: UnderwaterImageSpace says 0.45 for the sun, but in the real game a swimmer keeps 0.67
         * of his contrast under water, which is the fog's share alone (MEASURED; with 0.45 it was 0.24). */
        s->image.sunlight_scale = sun, s->image.sky_scale = sky;
        s->fog_near = w->near, s->fog_far = w->far, s->fog_power = 1.0f, s->fog_max = w->amount;
        for (int c = 0; c < 3; c++) s->fog_near_color[c] = s->fog_far_color[c] = w->color[c] * s->colors[OSK_WC_WATER_MULT][c];
    }
    finish_fog(s);
    const OskEnvImod *im = env->imod.active ? &env->imod : NULL;
    if (im) { /* IMAD: value * mult + add, on the imagespace the grade and the sun are built from */
        OskEnvImageParams *p = &s->image;
        f32 *v[OSK_ENV_IM_COUNT] = {&p->saturation, &p->brightness, &p->contrast, &p->sunlight_scale, &p->sky_scale,
                                    &p->eye_adapt_speed, &p->bloom_scale};
        for (int i = 0; i < OSK_ENV_IM_COUNT; i++) {
            *v[i] = *v[i] * im->mult[i] + im->add[i];
            if (*v[i] < 0.0f) *v[i] = 0.0f;
        }
        /* the weather's tint and theirs: the mean, each by its amount, as strong as the strongest (TESV.exe 0xc9fb50, 0xc9fbd0) */
        const f32 sum = p->tint_amount + im->tint_sum;
        if (im->tint_sum > 0.0f && sum > 0.0f) {
            for (int i = 0; i < 3; i++) p->tint[i] = (p->tint[i] * p->tint_amount + im->tint[i]) / sum;
            p->tint_amount = fmaxf(p->tint_amount, im->tint[3]);
        }
    }
    finish_light(s, env->legacy_lighting);
    finish_grade(s, env->legacy_lighting, env->adapt_luma, env->exposure_scale);
    if (im && im->fade[3] > 0.0f) { /* the fade colour goes over the graded one */
        const f32 fa = im->fade[3] > 1.0f ? 1.0f : im->fade[3];
        for (int r = 0; r < 3; r++)
            for (int c = 0; c < 4; c++) s->grade[r][c] = (1.0f - fa) * s->grade[r][c] + (c == 3 ? fa * im->fade[r] : 0.0f);
    }
}

void osk_env_set_water(OskEnv *env, const OskEnvWater *w)
{
    if (w && w->active) env->water = *w;
    else env->water.active = 0;
}

void osk_env_set_imod(OskEnv *env, const OskEnvImod *m)
{
    if (m && m->active) env->imod = *m;
    else env->imod.active = 0;
}

void osk_env_apply_frame_view(const OskEnvState *s, OskFrameView *v)
{
    for (int i = 0; i < 3; i++) {
        v->sun_dir[i] = s->light_dir[i];
        v->sun_color[i] = s->sun_color[i];
        v->ambient_color[i] = s->ambient[i];
        v->fog_color[i] = s->fog_far_color[i];
    }
    v->fog_near = s->fog_near;
    v->fog_far = s->fog_far;
    v->time_of_day = s->hour;
    v->time_seconds = s->time_seconds;

    /* D-009 extended block (mapping: docs/env/WEATHER_NOTES.md section 4). */
    v->env_valid = 1;
    v->interior = s->sky_visible ? 0u : 1u;
    for (int i = 0; i < 3; i++) {
        v->fog_near_color[i] = s->fog_near_color[i];
        v->water_mult[i] = s->colors[OSK_WC_WATER_MULT][i];
        v->effect_light[i] = s->colors[OSK_WC_EFFECT_LIGHTING][i];
        v->room_mirror[i] = s->room_mirror[i];
        v->sky_color[0][i] = s->colors[OSK_WC_SKY_UPPER][i];
        v->sky_color[1][i] = s->colors[OSK_WC_HORIZON][i];
        v->sky_color[2][i] = s->colors[OSK_WC_SKY_LOWER][i];
        v->sun_disc_dir[i] = s->sun_dir[i];
        /* T-LODLIGHT: Skyrim lights the tree LOD by the weather's own two colours (NAM0 Ambient, Sunlight): no directional
         * ambient and no HDR sunlight scale: Ambient + k * Sunlight * sun height. MEASURED in the real game
         * (docs/visual/SKYRIM_RENDERING.md): k = 0.81, 0.86, 1.05 at 12, 9 and 17 h. */
        v->grass_light[0][i] = s->colors[OSK_WC_AMBIENT][i];
        v->grass_light[1][i] = s->sunlight[i];
        v->tree_lod_light[i] = s->colors[OSK_WC_AMBIENT][i] + s->sunlight[i] * (TREE_LOD_SUN * (s->light_dir[2] > 0.0f ? s->light_dir[2] : 0.0f));
        v->sun_disc[i] = s->colors[OSK_WC_SUN][i] * s->sun_visibility;
        for (int j = 0; j < 4; j++) {
            v->ambient_matrix[i][j] = s->ambient_matrix[i][j];
            v->grade[i][j] = s->grade[i][j];
        }
    }
    /* sky scale (imagespace HNAM): added to the dome and to every cloud layer before the grade. MEASURED: the real game's
     * sky constants carry 0.1958 = 0.235 / 1.2 at noon in SkyrimClear (every colour there is / 1.2), 0 on the sun glare. */
    v->sky_color[0][3] = s->image.sky_scale;
    v->sky_color[1][3] = v->sky_color[2][3] = 0.f;
    v->sun_disc[3] = s->sun_glare * s->sun_visibility;
    v->fog_power = s->fog_power;
    v->fog_max = s->fog_max;
    for (int k = 0; k < 2; k++) {
        if ((u32)k < s->cloud_count) {
            for (int i = 0; i < 3; i++) v->cloud_color[k][i] = s->clouds[k].color[i];
            v->cloud_color[k][3] = s->clouds[k].alpha;
            v->cloud_uv[k * 2 + 0] = s->clouds[k].scroll[0];
            v->cloud_uv[k * 2 + 1] = s->clouds[k].scroll[1];
        } else {
            v->cloud_color[k][0] = v->cloud_color[k][1] = v->cloud_color[k][2] = v->cloud_color[k][3] = 0.f;
            v->cloud_uv[k * 2 + 0] = v->cloud_uv[k * 2 + 1] = 0.f;
        }
    }
}

/* ---------------------------------------------------------------- selection */

static u64 splitmix64(u64 x)
{
    x += 0x9E3779B97F4A7C15ULL;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
    return x ^ (x >> 31);
}

/* Chance of an entry: an entry with a GLOB takes the global's current value as its chance (Skyrim's region weather
 * lists: quest stages switch weathers on and off this way); without a global source such entries are skipped. */
static u32 entry_chance(const OskEnvChance *e, OskEnvGlobalFn get_global, void *user)
{
    if (!e->global) return e->chance > 0 ? (u32)e->chance : 0u;
    if (!get_global) return 0u;
    const f32 g = get_global(user, e->global);
    return g > 0.0f && g < 1e6f ? (u32)(g + 0.5f) : 0u;
}

u32 osk_env_pick_ex(const OskEnvChance *list, u32 count, u64 random, OskEnvGlobalFn get_global, void *user)
{
    u64 total = 0;
    for (u32 i = 0; i < count; i++) total += entry_chance(&list[i], get_global, user);
    if (!total) return count ? list[0].weather : OSK_ENV_NONE;
    u64 r = random % total;
    for (u32 i = 0; i < count; i++) {
        const u32 c = entry_chance(&list[i], get_global, user);
        if (!c) continue;
        if (r < c) return list[i].weather;
        r -= c;
    }
    return OSK_ENV_NONE;
}

u32 osk_env_pick(const OskEnvChance *list, u32 count, u64 random)
{
    return osk_env_pick_ex(list, count, random, NULL, NULL);
}

void osk_env_set_global_fn(OskEnv *env, OskEnvGlobalFn fn, void *user)
{
    env->get_global = fn;
    env->global_user = user;
}

static int point_in_poly(const OskEnvPoint *p, u32 n, f32 x, f32 y)
{
    int in = 0;
    for (u32 i = 0, j = n - 1; i < n; j = i++)
        if ((p[i].y > y) != (p[j].y > y) && x < (p[j].x - p[i].x) * (y - p[i].y) / (p[j].y - p[i].y) + p[i].x)
            in = !in;
    return in;
}

/* Highest priority weather region of this worldspace containing the point. Its own regions only (TESV.exe 0x7537e0: the region's world is
 * the cell's), never the parent's at the same coordinates: Shor's Hall had Tamriel's snow, Blackreach its rain. Towns with walls and
 * most such worlds have a region of their own; the rest take their climate's weathers. */
static u32 find_region(const OskEnv *env, f32 x, f32 y)
{
    const OskEnvRegion *rg = TABLE(env, OskEnvRegion, regions);
    const OskEnvPoly *polys = TABLE(env, OskEnvPoly, polys);
    const OskEnvPoint *pts = TABLE(env, OskEnvPoint, points);
    u32 best = OSK_ENV_NONE;
    for (u32 i = 0; i < env->hdr->regions.count; i++) {
        const OskEnvRegion *r = &rg[i];
        if (r->world_form_id != env->world) continue;
        if (best != OSK_ENV_NONE && r->priority <= rg[best].priority) continue;
        for (u32 k = 0; k < r->poly_count; k++) {
            const OskEnvPoly *p = &polys[r->poly_first + k];
            if (p->point_count >= 3 && point_in_poly(pts + p->point_first, p->point_count, x, y)) {
                best = i;
                break;
            }
        }
    }
    return best;
}

static void current_list(const OskEnv *env, const OskEnvChance **list, u32 *count, u32 *source_id)
{
    const OskEnvChance *ch = TABLE(env, OskEnvChance, chances);
    if (env->region != OSK_ENV_NONE) {
        const OskEnvRegion *r = TABLE(env, OskEnvRegion, regions) + env->region;
        *list = ch + r->chance_first;
        *count = r->chance_count;
        *source_id = r->form_id;
    } else {
        const OskEnvClimate *c = osk_env_current_climate(env);
        *list = ch + c->chance_first;
        *count = c->chance_count;
        *source_id = c->form_id;
    }
}

static double total_hours(const OskEnv *env) { return (double)env->day * 24.0 + env->hour; }

static void start_weather(OskEnv *env, u32 next, int instant)
{
    if (next == OSK_ENV_NONE) return;
    if (!instant && next == env->current) return;
    env->previous = instant ? next : env->current;
    env->current = next;
    env->transition = instant ? 1.0f : 0.0f;
    env->since = total_hours(env);
    env->fast = 0;
    env->fast_from = 0.0f;
}

static u64 roll_number(OskEnv *env) { return splitmix64(env->seed ^ splitmix64(++env->rolls)); }
static u32 roll_weather(OskEnv *env)
{
    const OskEnvChance *list;
    u32 count, id;
    current_list(env, &list, &count, &id);
    return osk_env_pick_ex(list, count, roll_number(env), env->get_global, env->global_user);
}
/* The one there is may stay: the new place knows it too, and it is young enough. */
static int may_stay(OskEnv *env, f32 age)
{
    const OskEnvChance *list;
    u32 count, id;
    current_list(env, &list, &count, &id);
    for (u32 i = 0; i < count; i++)
        if (list[i].weather == env->current && entry_chance(&list[i], env->get_global, env->global_user))
            return age < (f32)(roll_number(env) >> 40) * (1.0f / 16777216.0f);
    return 0;
}

static void select_weather(OskEnv *env)
{
    const int cell[2] = {(int)floorf(env->pos[0] / 4096.0f), (int)floorf(env->pos[1] / 4096.0f)};
    const int instant = env->arrive > 0 || env->fresh;
    if (env->region_dirty && (instant || env->rolled == OSK_ENV_UNSET || cell[0] != env->here[0] || cell[1] != env->here[1])) {
        env->region_dirty = 0;
        env->region_pos[0] = env->pos[0];
        env->region_pos[1] = env->pos[1];
        env->region = find_region(env, env->pos[0], env->pos[1]);
        env->here[0] = env->here[1] = INT_MIN;
    }
    if (env->forced) return;
    const OskEnvClimate *cm = osk_env_current_climate(env);
    const f32 stays = (f32)((255 - (cm ? cm->volatility : 0)) * 22) / 255.0f + 1.0f;
    f32 age = (f32)(total_hours(env) - env->since);
    if (age < 0.0f) age = 0.0f, env->since = total_hours(env);
    if (env->rolled == OSK_ENV_UNSET && !env->fresh) env->rolled = env->region, env->fallback = env->region == OSK_ENV_NONE ? env->current : OSK_ENV_NONE;
    if (env->override_w != OSK_ENV_NONE && age > stays) env->override_w = OSK_ENV_NONE, env->again = 1;
    u32 next = env->override_w;
    if (next == OSK_ENV_NONE) {
        if (env->rolled == env->region && !env->again && !env->fresh) {
            if (env->region == OSK_ENV_NONE) {
                if (age > stays || env->fallback == OSK_ENV_NONE) env->fallback = roll_weather(env);
                next = env->fallback;
            } else if (age > stays) next = roll_weather(env);
        } else {
            env->rolled = env->region;
            if (env->region == OSK_ENV_NONE) {
                if (!env->fresh && env->current != env->fallback && may_stay(env, age / stays)) env->fallback = env->current;
                if (env->fallback == OSK_ENV_NONE) env->fallback = roll_weather(env);
                next = env->fallback;
            } else {
                next = roll_weather(env);
                if (!env->fresh && env->current != next && may_stay(env, age / stays)) next = env->current;
            }
        }
        env->again = 0;
    }
    if (next == OSK_ENV_NONE || (next == env->current && !env->fresh)) return;
    if (env->previous != env->current && env->transition < 1.0f && !instant) return; /* the running change first */
    start_weather(env, next, instant);
    env->fresh = 0;
}

/* ---------------------------------------------------------------- control */

void osk_env_set_time(OskEnv *env, f32 hour, u32 day)
{
    f32 h = fmodf(hour, 24.0f);
    env->hour = h < 0 ? h + 24.0f : h;
    env->day = day;
}

void osk_env_set_legacy_lighting(OskEnv *env, int legacy) { env->legacy_lighting = legacy ? 1 : 0; }

/* Skyrim's eye adaptation (docs/env/LIGHTING.md section 1): the adapt pass (imagespace002 PS #14/#19) moves both channels
 * of the adapt texture towards the blurred scene luminance L once a frame,
 *   adapt.xy += sign(d) * min(|d|, max(|d * Param.wz|, 1/256)),  d = L - adapt.xy,
 * and the tonemap (PS #15) scales the scene by k = Avg.y / Avg.x and turns the contrast about Avg.x. When the scene is
 * steady k = 1 (nights stay dark); when it changes, k and the pivot carry the change for a moment.
 * The rates, MEASURED in the real game (Skyrim LE on the Mac rig, SetHDRParam with speed 4.5 / 45 / 90 and strength 5 / 50,
 * 60 and 30 fps, Riverwood at noon, looking up at the sky and down at the ground; docs/env/LIGHTING.md section 1):
 *   Avg.y: OSK_EYE_ADAPT_RATE * eye adapt speed * dt     (0.225 a 60 Hz frame for ISSkyrimClearDAY's 45)
 *   Avg.x: the Avg.y rate / eye adapt strength           (0.045 for its 5)
 * Both scale with the frame time; the 1/256 least step is the shader's, a frame. */
#define OSK_EYE_ADAPT_RATE 0.30f
#define OSK_EYE_ADAPT_LEAST (1.0f / 256.0f)
/* the adapt texture is never read below this (Skyrim SE's adapt pass: max(0.001, adapt)) */
#define OSK_EYE_ADAPT_MIN 0.001f
/* adapt_from_raw calls that take the measured luminance at once after osk_env_adapt_reset: the Vita's measurement is
 * two frames late (gfx/vita/gfx_post.c osk_gfx_scene_luma) */
#define OSK_EYE_ADAPT_SNAP_CALLS 8u
/* The Vita measures one picture in eight (gfx_post.c LIGHT_EVERY), and the fast channel is there within as many frames: followed as it came in,
 * the light went up and down in stairs, eight frames each, in every turn of the camera. So the way to a new value takes that long. */
#define OSK_EYE_GLIDE 8u

static f32 adapt_step(f32 at, f32 to, f32 rate)
{
    const f32 d = to - at, ad = fabsf(d);
    f32 step = fmaxf(ad * rate, OSK_EYE_ADAPT_LEAST);
    if (step > ad) step = ad;
    return at + (d < 0.0f ? -step : step);
}

void osk_env_adapt_reset(OskEnv *env)
{
    if (env) env->adapt_snap = OSK_EYE_ADAPT_SNAP_CALLS;
}

void osk_env_set_eye_swing(OskEnv *env, f32 swing)
{
    if (env) env->eye_swing = swing < 0.0f ? 0.0f : swing > 1.0f ? 1.0f : swing;
}

static void adapt_from_raw(OskEnv *env, const OskEnvState *drawn, f32 raw_luma, f32 dt)
{
    if (dt <= 0.0f || !drawn) return;
    if (raw_luma < OSK_EYE_ADAPT_MIN) raw_luma = OSK_EYE_ADAPT_MIN;
    if (raw_luma != env->scene_luma) env->glide_left = OSK_EYE_GLIDE;
    env->scene_luma = raw_luma;
    if (env->adapt_luma <= 0.0f || env->adapt_snap) { /* a new place (Skyrim clears the adapted light on a load) */
        env->adapt_luma = env->fast_luma = env->glide_luma = raw_luma;
        env->glide_left = 0;
        if (env->adapt_snap) env->adapt_snap--;
    } else {
        if (env->glide_left) raw_luma = env->glide_luma += (raw_luma - env->glide_luma) / (f32)env->glide_left, env->glide_left--;
        else env->glide_luma = raw_luma;
        f32 ry = OSK_EYE_ADAPT_RATE * drawn->image.eye_adapt_speed * dt;
        if (ry > 1.0f) ry = 1.0f;
        if (ry < 0.0f) ry = 0.0f;
        const f32 strength = drawn->image.eye_adapt_strength;
        f32 rx = strength > 0.0f ? ry / strength : 1.0f;
        if (rx > 1.0f) rx = 1.0f;
        env->fast_luma = fmaxf(adapt_step(env->fast_luma, raw_luma, ry), OSK_EYE_ADAPT_MIN);
        env->adapt_luma = fmaxf(adapt_step(env->adapt_luma, raw_luma, rx), OSK_EYE_ADAPT_MIN);
    }
    env->exposure_scale = powf(env->fast_luma / env->adapt_luma, env->eye_swing);
}

void osk_env_measured(OskEnv *env, const OskEnvState *drawn, f32 scene, f32 dt)
{
    adapt_from_raw(env, drawn, scene, dt);
}

void osk_env_adapt_view(OskEnv *env, const OskEnvState *drawn, f32 cam_pitch, f32 cam_sun_dot, u32 pl_count, f32 dt)
{
    if (!env || !drawn || dt <= 0.0f) return;
    f32 raw_luma;
    if (drawn->interior) {
        f32 amb_l = luma(drawn->ambient);
        f32 dir_l = luma(drawn->sun_color) * 0.06f;
        f32 pl_l = (f32)(pl_count > 4u ? 4u : pl_count) * 0.012f;
        raw_luma = 0.08f + amb_l * 0.30f + dir_l + pl_l;
        if (raw_luma > 0.22f) raw_luma = 0.22f;
    } else {
        /* Calibrated to match physical PS Vita screen_luma() (~0.18 looking down, ~0.29 level, ~0.44 looking up at sky). */
        f32 sky_f = 0.28f + cam_pitch * 0.52f;
        if (sky_f < 0.04f) sky_f = 0.04f;
        if (sky_f > 0.88f) sky_f = 0.88f;
        f32 sky_l = 0.35f * luma(drawn->colors[OSK_WC_SKY_UPPER]) + 0.35f * luma(drawn->colors[OSK_WC_HORIZON]) +
                    drawn->image.sky_scale * 0.30f;
        f32 sun_glare = cam_sun_dot > 0.35f ? (cam_sun_dot - 0.35f) * 0.12f : 0.0f;
        f32 gnd_l = 0.26f * luma(drawn->ambient) + 0.055f * luma(drawn->sun_color) + 0.14f * luma(drawn->fog_far_color);
        raw_luma = gnd_l * (1.0f - sky_f) + (sky_l + sun_glare) * sky_f;
    }
    adapt_from_raw(env, drawn, raw_luma, dt);
}

void osk_env_set_timescale(OskEnv *env, f32 timescale) { env->timescale = timescale < 0 ? 0 : timescale; }

void osk_env_set_seed(OskEnv *env, u64 seed)
{
    env->seed = seed;
    env->rolls = 0;
    env->fresh = 1;
}

int osk_env_set_exterior(OskEnv *env, u32 world_form_id)
{
    const u32 i = find_id(env, env->hdr->worlds, sizeof(OskEnvWorld), world_form_id);
    if (i == OSK_ENV_NONE) return OSK_ERR_NOT_FOUND;
    const OskEnvWorld *w = TABLE(env, OskEnvWorld, worlds) + i;
    env->world = w->form_id;
    const u32 climate = w->climate ? find_id(env, env->hdr->climates, sizeof(OskEnvClimate), w->climate) : OSK_ENV_NONE;
    if (climate != env->climate) { /* another sky altogether */
        env->climate = climate;
        env->fallback = env->override_w = OSK_ENV_NONE;
        env->fresh = 1;
    }
    env->interior = OSK_ENV_NONE;
    env->interior_region = 0;
    env->region = OSK_ENV_NONE;
    env->region_dirty = 1;
    env->arrive = ARRIVE_UPDATES;
    select_weather(env);
    return OSK_OK;
}

int osk_env_set_interior(OskEnv *env, u32 cell_form_id)
{
    const u32 i = find_id(env, env->hdr->interiors, sizeof(OskEnvInterior), cell_form_id);
    if (i == OSK_ENV_NONE) return OSK_ERR_NOT_FOUND;
    env->interior = i;
    env->room = 0;
    env->room_snap = 1;
    /* A cell that shows the sky (CELL DATA 0x80) takes its weather from its XCCM region, as Skyrim does: the Hall of
     * Valor's windows show SovngardeIntWeather's SovngardeDark sky, not the weather outside the last door. The region
     * stays until the next exterior (osk_env_set_position must not test the cell's own coordinates against it). */
    const OskEnvInterior *in = TABLE(env, OskEnvInterior, interiors) + i;
    env->interior_region = 0;
    if ((in->flags & OSK_ENV_INTERIORF_SHOW_SKY) && in->sky_region) {
        const OskEnvRegion *rg = TABLE(env, OskEnvRegion, regions);
        for (u32 k = 0; k < env->hdr->regions.count; k++) {
            if (rg[k].form_id != in->sky_region || !rg[k].chance_count) continue;
            env->interior_region = 1;
            env->region_dirty = 0;
            env->region = k;
            env->arrive = ARRIVE_UPDATES; /* a change is at once: the door's load hides it */
            select_weather(env);
            break;
        }
    }
    return OSK_OK;
}

int osk_env_init_rooms(OskEnv *env, const void *payload, u32 size)
{
    u32 h[2];
    env->rooms = NULL;
    env->room_table_count = 0;
    if (!payload || size < 8 || ((uintptr_t)payload & 3u)) return OSK_ERR_FORMAT;
    memcpy(h, payload, 8);
    if (h[0] != OSK_ENV_ROOMS_MAGIC || h[1] > (size - 8) / sizeof(OskEnvRoom)) return OSK_ERR_FORMAT;
    env->rooms = (const OskEnvRoom *)((const u8 *)payload + 8);
    env->room_table_count = h[1];
    return OSK_OK;
}

void osk_env_set_room(OskEnv *env, u32 room_ref)
{
    if (room_ref == env->room) return;
    env->room = room_ref;
    if (env->room_snap) return;
    memcpy(env->room_from, env->room_now, sizeof env->room_from);
    env->room_t = 0.0f;
}

void osk_env_set_position(OskEnv *env, f32 x, f32 y)
{
    env->pos[0] = x;
    env->pos[1] = y;
    if (env->interior != OSK_ENV_NONE && env->interior_region) return; /* the cell's XCCM region, not a polygon */
    if (fabsf(x - env->region_pos[0]) > REGION_RECHECK_UNITS || fabsf(y - env->region_pos[1]) > REGION_RECHECK_UNITS)
        env->region_dirty = 1;
}

int osk_env_force_weather(OskEnv *env, u32 weather_form_id, int instant)
{
    const u32 i = find_id(env, env->hdr->weathers, sizeof(OskEnvWeather), weather_form_id);
    if (i == OSK_ENV_NONE) return OSK_ERR_NOT_FOUND;
    start_weather(env, i, instant);
    env->forced = 1;
    env->fresh = 0;
    return OSK_OK;
}

int osk_env_set_active(OskEnv *env, u32 weather_form_id, int instant, int override_w, int fast)
{
    const u32 i = find_id(env, env->hdr->weathers, sizeof(OskEnvWeather), weather_form_id);
    if (i == OSK_ENV_NONE) return OSK_ERR_NOT_FOUND;
    if (override_w) {
        env->override_w = i;
        if (instant) env->fallback = OSK_ENV_NONE;
    } else {
        env->fallback = i;
        if (instant) env->override_w = OSK_ENV_NONE;
    }
    if (instant || !override_w) { /* no region has a say until the player goes on */
        env->region = env->rolled = OSK_ENV_NONE;
        env->here[0] = (int)floorf(env->pos[0] / 4096.0f), env->here[1] = (int)floorf(env->pos[1] / 4096.0f);
    }
    if (instant) start_weather(env, i, 1), env->fresh = 0;
    else if (fast) {
        const int runs = env->previous != env->current && env->transition < 1.0f;
        if (!runs) env->fast = 0, env->fast_from = 0.0f;
        else if (!env->fast) env->fast = 1, env->fast_from = env->transition;
    }
    return OSK_OK;
}

u32 osk_env_clear_weather(const OskEnv *env)
{
    const OskEnvChance *list;
    u32 count, src, best = OSK_ENV_NONE;
    s32 best_chance = -1;
    current_list(env, &list, &count, &src);
    const OskEnvWeather *all = TABLE(env, OskEnvWeather, weathers);
    const u32 bad = OSK_WEATHERF_RAINY | OSK_WEATHERF_SNOW | OSK_WEATHERF_CLOUDY;
    for (u32 i = 0; i < count; i++) { /* the most likely pleasant weather of this region / climate */
        const OskEnvWeather *w = all + list[i].weather;
        if ((w->flags & OSK_WEATHERF_PLEASANT) && !(w->flags & bad) && list[i].chance > best_chance) {
            best = list[i].weather;
            best_chance = list[i].chance;
        }
    }
    for (u32 i = 0; best == OSK_ENV_NONE && i < env->hdr->weathers.count; i++) /* none listed: any pleasant one */
        if ((all[i].flags & OSK_WEATHERF_PLEASANT) && !(all[i].flags & bad)) best = i;
    return best == OSK_ENV_NONE ? 0u : all[best].form_id;
}

u32 osk_env_weather_of(const OskEnv *env, u32 kind)
{
    const OskEnvChance *list;
    u32 count, id, best = 0, least = 0xFFFFFFFFu;
    if (kind > 3u) return 0;
    if (env->region == OSK_ENV_NONE && !osk_env_current_climate(env)) return 0;
    current_list(env, &list, &count, &id);
    for (u32 i = 0; i < count; i++) {
        const OskEnvWeather *w = TABLE(env, OskEnvWeather, weathers) + list[i].weather;
        const u32 c = entry_chance(&list[i], env->get_global, env->global_user);
        if ((w->flags >> kind & 1u) && c < least) best = w->form_id, least = c;
    }
    return best;
}

void osk_env_release_weather(OskEnv *env)
{
    if (!env->forced && env->override_w == OSK_ENV_NONE) return;
    env->forced = 0;
    env->override_w = OSK_ENV_NONE;
    env->again = 1;
}

void osk_env_update(OskEnv *env, f32 dt_seconds, OskEnvState *out)
{
    if (dt_seconds < 0.0f) dt_seconds = 0.0f;
    env->time_seconds += dt_seconds;
    const double game_hours = (double)dt_seconds * (double)env->timescale / 3600.0;
    env->hour += game_hours;
    while (env->hour >= 24.0) {
        env->hour -= 24.0;
        env->day++;
    }

    if (env->interior == OSK_ENV_NONE || env->interior_region) select_weather(env);
    if (env->arrive) env->arrive--;
    if (env->transition < 1.0f) {
        const OskEnvWeather *cur = TABLE(env, OskEnvWeather, weathers) + env->current;
        const f32 takes = TRANS_MIN_HOURS + (f32)cur->trans_delta / 255.0f * (TRANS_MAX_HOURS - TRANS_MIN_HOURS);
        f32 t = (f32)(total_hours(env) - env->since) / takes;
        if (env->fast) t = (TRANS_FAST + 1.0f) * (t - env->fast_from) + env->fast_from;
        env->transition = clamp01(t);
        if (env->transition >= 1.0f) env->fast = 0, env->fast_from = 0.0f;
    }

    /* Cloud scroll: a layer moves 0.1 * fWeatherCloudSpeedMax (0.1) * (byte / 127 - 1) uv a second, so (byte - 127) / 12700.
     * The / 1270 that editors show is ten times the game's speed. */
    if (dt_seconds > 0.0f) {
        const OskEnvWeather *all = TABLE(env, OskEnvWeather, weathers);
        const OskEnvWeather *cur = all + env->current, *prev = all + env->previous;
        for (u32 layer = 0; layer < 32; layer++) {
            const OskEnvCloud *a = layer_of(env, prev, layer), *b = layer_of(env, cur, layer);
            if (!a && !b) continue;
            if (!a) a = b;
            if (!b) b = a;
            const f32 sx = lerpf((f32)a->speed_x, (f32)b->speed_x, env->transition) / 12700.0f;
            const f32 sy = lerpf((f32)a->speed_y, (f32)b->speed_y, env->transition) / 12700.0f;
            const f32 u = env->scroll[layer][0] + sx * dt_seconds * env->cloud_speed_scale;
            const f32 v = env->scroll[layer][1] + sy * dt_seconds * env->cloud_speed_scale;
            env->scroll[layer][0] = u - floorf(u);
            env->scroll[layer][1] = v - floorf(v);
        }
    }
    if (env->interior != OSK_ENV_NONE) ease_room(env, dt_seconds);
    osk_env_evaluate(env, out);
}
