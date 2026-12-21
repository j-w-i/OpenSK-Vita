/* Effect shaders on bodies (fx/efsh_look.h): the alphas over an effect's life, its end, the holes, several at once. */
#include "fx/efsh_look.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static int s_bad;
#define CHECK(x) do { if (!(x)) printf("FAIL %d: %s\n", __LINE__, #x), s_bad++; } while (0)

static int run(const OskRecEfsh *e, OskEfshLook *l, f32 t, int ending, OskEfshShow *o) {
    int on = 1;
    for (int i = 0; i < 100 && on; i++) on = osk_efsh_look_step(e, l, t / 100.f, ending, o);
    return on;
}

int main(void) {
    OskRecEfsh e;
    OskEfshLook l = {0};
    OskEfshShow o;
    memset(&e, 0, sizeof e);
    e.d.fill_color[0] = e.d.fill_color2[0] = e.d.fill_color3[0] = 255;
    e.d.fill_alpha_fade_in = 1.f, e.d.fill_full_alpha_time = 1.f, e.d.fill_alpha_fade_out = 1.f;
    e.d.fill_full_alpha = 0.8f, e.d.fill_persistent_alpha = 0.4f;
    e.d.fill_color_scale[0] = e.d.fill_color_scale[1] = e.d.fill_color_scale[2] = 1.f;
    CHECK(run(&e, &l, 0.5f, 0, &o) && fabsf(o.light[0] - 0.4f) < 0.02f && o.light[1] == 0.f && o.body == 1.f); /* fades in */
    CHECK(run(&e, &l, 1.f, 0, &o) && fabsf(o.light[0] - 0.8f) < 0.02f);                                      /* held */
    CHECK(run(&e, &l, 1.5f, 0, &o) && fabsf(o.light[0] - 0.4f) < 0.02f);                                     /* stays while it plays */
    CHECK(run(&e, &l, 60.f, 0, &o) && fabsf(o.light[0] - 0.4f) < 0.02f);
    CHECK(run(&e, &l, 0.5f, 1, &o) && fabsf(o.light[0] - 0.2f) < 0.02f); /* told to end: out from there */
    CHECK(!run(&e, &l, 1.f, 1, &o));

    e.d.flags = OSK_EFSH_F_NO_MEMBRANE; /* no film: no light, however bright its colours */
    memset(&l, 0, sizeof l);
    CHECK(run(&e, &l, 1.f, 0, &o) && o.light[0] == 0.f);

    e.texture_key[OSK_EFSH_TEX_HOLES] = 1; /* the body goes: 255 all of it, 0 nothing */
    e.d.holes_start_time = 0.f, e.d.holes_end_time = 2.f, e.d.holes_start_value = 255.f, e.d.holes_end_value = 0.f;
    memset(&l, 0, sizeof l);
    run(&e, &l, 1.f, 0, &o);
    CHECK(fabsf(o.body - 0.5f) < 0.02f);
    run(&e, &l, 5.f, 0, &o);
    CHECK(o.body == 0.f);

    OskEfshShow all = {{0.7f, 0.f, 0.1f}, 0.9f}, one = {{0.6f, 0.2f, 0.f}, 0.3f};
    osk_efsh_show_add(&all, &one);
    CHECK(all.light[0] == 1.f && fabsf(all.light[1] - 0.2f) < 1e-6f && all.body == 0.3f);
    if (!s_bad) printf("efsh_look: OK\n");
    return s_bad != 0;
}
