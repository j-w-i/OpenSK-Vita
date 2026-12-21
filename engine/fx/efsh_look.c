/* Effect shaders on bodies: see efsh_look.h. */
#include "fx/efsh_look.h"

#include <math.h>

#define FILL_TEXEL 0.5f /* [ASSUMED] how bright a fill texture is on the whole */

static f32 unit(f32 v) { return v > 0.f ? (v < 1.f ? v : 1.f) : 0.f; }

/* One alpha, dt later. */
static f32 run(f32 now, f32 dt, f32 t, int ending, f32 in, f32 hold, f32 out, f32 full, f32 stays) {
    if (ending && t > in + hold) {
        if (out <= 0.f) return 0.f;
        return fmaxf(0.f, now - (stays != 0.f ? stays : full) / out * dt);
    }
    if (t < in) return fminf(full, now + full * dt / in);
    if (t - in < hold) return full;
    if (t - in - hold < out) return fmaxf(stays, now - dt / out * (full - stays));
    return stays;
}
static f32 pulsed(f32 a, f32 t, f32 amp, f32 freq) { return unit(a + a * amp * cosf(6.2831853f * t * freq)); }
static f32 between(f32 t, const f32 at[3], f32 a, f32 b, f32 c) {
    if (t <= at[0]) return a;
    if (t < at[1]) return a + (b - a) * (t - at[0]) / (at[1] - at[0]);
    if (t < at[2]) return b + (c - b) * (t - at[1]) / (at[2] - at[1]);
    return at[2] >= at[1] && at[2] > at[0] ? c : at[1] > at[0] ? b : a;
}

int osk_efsh_look_step(const OskRecEfsh *e, OskEfshLook *s, f32 dt, int ending, OskEfshShow *out) {
    const OskRecEfshData *d = &e->d;
    s->t += dt;
    const f32 t = s->t;
    s->fill = run(s->fill, dt, t, ending, d->fill_alpha_fade_in, d->fill_full_alpha_time, d->fill_alpha_fade_out, d->fill_full_alpha, d->fill_persistent_alpha);
    s->edge = run(s->edge, dt, t, ending, d->edge_alpha_fade_in, d->edge_full_alpha_time, d->edge_alpha_fade_out, d->edge_full_alpha, d->edge_persistent_alpha);
    for (int k = 0; k < 3; k++) out->light[k] = 0.f;
    out->body = 1.f;
    if (!(d->flags & OSK_EFSH_F_NO_MEMBRANE)) {
        const f32 fa = pulsed(s->fill, t, d->fill_alpha_pulse_amp, d->fill_alpha_pulse_freq);
        const f32 ea = pulsed(s->edge, t, d->edge_alpha_pulse_amp, d->edge_alpha_pulse_freq);
        /* the rim is (1 - facing)^falloff bright; over a round body that is 2 / ((n + 1)(n + 2)) of it */
        const f32 n = fmaxf(0.f, d->edge_falloff), rim = ea * 2.f / ((n + 1.f) * (n + 2.f));
        const f32 scale = between(t, d->fill_color_time, d->fill_color_scale[0], d->fill_color_scale[1], d->fill_color_scale[2]);
        const f32 part = (scale > 0.f ? scale : 1.f) * (e->texture_key[OSK_EFSH_TEX_FILL] ? FILL_TEXEL : 1.f);
        const u8 *ec = d->edge_color, top = ec[0] > ec[1] ? (ec[0] > ec[2] ? ec[0] : ec[2]) : ec[1] > ec[2] ? ec[1] : ec[2];
        const int palette = (d->flags & OSK_EFSH_F_MEMBRANE_GRAY_COLOR) && top; /* the fill's grey is looked up in a palette: of the rim's hue */
        for (int k = 0; k < 3; k++) {
            const f32 fill = between(t, d->fill_color_time, d->fill_color[k], d->fill_color2[k], d->fill_color3[k]) * part * (palette ? (f32)ec[k] / (f32)top : 1.f);
            out->light[k] = unit((fill * fa + (f32)d->edge_color[k] * rim) / 255.f);
        }
    }
    if (e->texture_key[OSK_EFSH_TEX_HOLES]) {
        const f32 t0 = d->holes_start_time, t1 = d->holes_end_time;
        out->body = unit((d->holes_start_value + (d->holes_end_value - d->holes_start_value) * (t1 > t0 ? unit((t - t0) / (t1 - t0)) : 1.f)) / 255.f);
    }
    return !ending || s->fill > 0.f || s->edge > 0.f || t <= fmaxf(d->fill_alpha_fade_in + d->fill_full_alpha_time, d->edge_alpha_fade_in + d->edge_full_alpha_time);
}

void osk_efsh_show_add(OskEfshShow *all, const OskEfshShow *one) {
    for (int k = 0; k < 3; k++) all->light[k] = unit(all->light[k] + one->light[k]);
    if (one->body < all->body) all->body = one->body;
}
