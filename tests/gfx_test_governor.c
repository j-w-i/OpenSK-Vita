/* Host test: T-SPIKE frame-cost governor policy (engine/gfx/gfx_governor.h). Off = no change; on = threshold reaches
 * the budget with rate limits, shrink band is continuous, LOD multiplier only rises at max_px and falls back first,
 * detail returns slowly, scale_world keeps the sphere centre fixed, parse fills fields in order. */
#include <math.h>
#include <stdio.h>

#include "gfx/gfx_governor.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* A frame: `big` draws of `bt` tris at 20 px plus `small` draws of 100 tris spread evenly over (0, 6) px. */
static void frame(OskGov *g, int on, u32 big, u32 bt, u32 small) {
    osk_gov_begin(g, on);
    for (u32 i = 0; i < big; i++) osk_gov_add(g, 1, 20.0f, bt);
    for (u32 i = 0; i < small; i++) osk_gov_add(g, 1, 6.0f * ((f32)i + 0.5f) / (f32)small, 100);
    osk_gov_resolve(g);
    for (u32 i = 0; i < big; i++) osk_gov_scale(g, 1, 20.0f, bt);
    for (u32 i = 0; i < small; i++) osk_gov_scale(g, 1, 6.0f * ((f32)i + 0.5f) / (f32)small, 100);
    osk_gov_end(g);
}

int main(void) {
    OskGovConfig c;
    osk_gov_defaults(&c);
    OskGov g;
    osk_gov_init(&g, &c);

    /* cost model */
    CHECK(fabsf(osk_gov_cost(&c, 1000, 300000) - (7.2f + 8.54f + 10.62f)) < 1e-3f);

    /* a model counts as one thing, undergrowth for less than anything solid of its size (Whiterun's door, r 111, whose
     * alpha-tested leaves went before the panel behind them; a small tree; clutter) */
    for (f32 r = 10.0f; r < 1500.0f; r += 10.0f) {
        CHECK(osk_gov_weight(r, 0, 0) > osk_gov_weight(r, 1, 0));
        CHECK(osk_gov_weight(r, 0, 0) <= osk_gov_weight(r + 10.0f, 0, 0));
        CHECK(osk_gov_weight(r, 0, 1) >= osk_gov_weight(1000.0f, 0, 0)); /* a door of any size as a house */
    }

    /* off: nothing culled or scaled, LOD multiplier 1, pred == kept */
    frame(&g, 0, 1200, 200, 1200);
    CHECK(g.last.culled_draws == 0 && g.last.scaled_draws == 0 && g.last.eligible == 0);
    CHECK(g.last.lod_mult == 1.0f && g.last.pred_ms == g.last.kept_ms);
    CHECK(osk_gov_lod_px(&g, 3.0f) == 3.0f);
    CHECK(osk_gov_scale(&g, 1, 0.1f, 10) == 1.0f);

    /* on, light frame (well under budget): only the min_px floor applies */
    frame(&g, 1, 100, 200, 200);
    CHECK(g.last.cull_px == c.min_px);
    CHECK(g.last.lod_mult == 1.0f);
    CHECK(g.last.kept_ms <= g.last.pred_ms);

    /* on, heavy frame: threshold rises at most rise_px per frame until the kept cost reaches the budget */
    osk_gov_init(&g, &c);
    f32 prev = c.min_px;
    int reached = 0;
    for (int f = 0; f < 40; f++) {
        frame(&g, 1, 1000, 200, 1200); /* pred = 7.2 + 18.79 + 11.33 = 37.32 ms */
        CHECK(g.last.cull_px <= prev + c.rise_px + 1e-4f);
        prev = g.last.cull_px;
        if (g.last.kept_ms <= c.budget_ms) reached = 1;
    }
    CHECK(fabsf(g.last.pred_ms - 37.32f) < 0.05f);
    CHECK(reached);
    CHECK(g.last.lod_mult == 1.0f); /* reachable by culling: LOD untouched */
    CHECK(g.last.culled_draws > 0);

    /* overload that culling cannot fix: threshold pins at max_px, LOD multiplier climbs to lod_max */
    for (int f = 0; f < 60; f++) frame(&g, 1, 1600, 400, 600); /* 50.8 ms, 43.5 after every small draw */
    CHECK(fabsf(g.last.cull_px - c.max_px) < 1e-4f);
    CHECK(fabsf(g.last.lod_mult - c.lod_max) < 1e-4f);
    CHECK(osk_gov_lod_px(&g, 3.0f) > 3.0f);

    /* load drops: LOD multiplier falls back to 1 before the cull threshold relaxes; relaxing is slow */
    f32 cull_at_drop = g.cull_px;
    int f_lod1 = -1, f_relax = -1;
    for (int f = 0; f < 400; f++) {
        frame(&g, 1, 100, 200, 200);
        if (f_lod1 < 0 && g.last.lod_mult == 1.0f) f_lod1 = f;
        if (f_relax < 0 && g.last.cull_px < cull_at_drop - 1e-4f) f_relax = f;
    }
    CHECK(f_lod1 >= 0 && f_relax >= f_lod1);
    CHECK(fabsf(g.last.cull_px - c.min_px) < 1e-4f);

    /* shrink band: continuous from 0 at thr to 1 at thr * (1 + band); below 5% counts as culled */
    g.cull_px = 4.0f;
    g.on = 1;
    CHECK(osk_gov_scale(&g, 1, 3.9f, 1) == 0.0f);
    CHECK(fabsf(osk_gov_scale(&g, 1, 5.0f, 1) - 0.5f) < 1e-4f);
    CHECK(osk_gov_scale(&g, 1, 6.0f, 1) == 1.0f);
    CHECK(osk_gov_scale(&g, 0, 0.5f, 1) == 1.0f); /* ineligible never touched */

    /* scale_world: sphere centre maps to the same world point, axes scale by s */
    f32 W[12] = {0, -2, 0, 10, 2, 0, 0, 20, 0, 0, 2, 30}, ctr[3] = {1, 2, 3}, out[12];
    osk_gov_scale_world(out, W, ctr, 0.25f);
    for (int r = 0; r < 3; r++) {
        f32 a = W[r * 4] * ctr[0] + W[r * 4 + 1] * ctr[1] + W[r * 4 + 2] * ctr[2] + W[r * 4 + 3];
        f32 b = out[r * 4] * ctr[0] + out[r * 4 + 1] * ctr[1] + out[r * 4 + 2] * ctr[2] + out[r * 4 + 3];
        CHECK(fabsf(a - b) < 1e-4f);
        CHECK(fabsf(out[r * 4 + 1] - W[r * 4 + 1] * 0.25f) < 1e-6f);
    }

    /* parse */
    OskGovConfig p;
    osk_gov_defaults(&p);
    CHECK(osk_gov_parse(&p, "0\n") == 1 && p.budget_ms == 0.0f);
    osk_gov_defaults(&p);
    CHECK(osk_gov_parse(&p, "25 8 3 0.5") == 4);
    CHECK(p.budget_ms == 25.0f && p.max_px == 8.0f && p.lod_max == 3.0f && p.min_px == 0.5f);
    osk_gov_init(&g, &p);
    osk_gov_begin(&g, 1);
    CHECK(g.on);
    osk_gov_defaults(&p);
    p.budget_ms = 0.0f;
    osk_gov_init(&g, &p);
    osk_gov_begin(&g, 1);
    CHECK(!g.on); /* budget 0 = off even when enabled */

    /* T-GOVPL: point-lit draws cost pl_us more; dropping a point-lit item removes that cost too */
    CHECK(osk_gov_parse(&p, "25 8 3 0.5 30") == 5 && p.pl_us == 30.0f);
    osk_gov_defaults(&c);
    CHECK(fabsf(osk_gov_cost_pl(&c, 1000, 300000, 100) - (7.2f + 8.54f + 10.62f + 2.8f)) < 1e-3f);
    {
        OskGov a, q;
        osk_gov_init(&a, &c);
        osk_gov_init(&q, &c);
        for (int f = 0; f < 60; f++) { /* same list; in q the small objects are point-lit */
            osk_gov_begin(&a, 1);
            osk_gov_begin(&q, 1);
            for (u32 i = 0; i < 1500; i++) {
                f32 r = i < 1000 ? 20.0f : 6.0f * ((f32)(i - 1000) + 0.5f) / 500.0f;
                osk_gov_add_pl(&a, 1, r, 200, 0);
                osk_gov_add_pl(&q, 1, r, 200, i >= 1000);
            }
            osk_gov_resolve(&a);
            osk_gov_resolve(&q);
            for (u32 i = 0; i < 1500; i++) {
                f32 r = i < 1000 ? 20.0f : 6.0f * ((f32)(i - 1000) + 0.5f) / 500.0f;
                osk_gov_scale_pl(&a, 1, r, 200, 0);
                osk_gov_scale_pl(&q, 1, r, 200, i >= 1000);
            }
            osk_gov_end(&a);
            osk_gov_end(&q);
        }
        CHECK(q.last.pl == 500 && a.last.pl == 0);
        CHECK(fabsf(q.last.pred_ms - a.last.pred_ms - 500 * c.pl_us * 1e-3f) < 1e-3f);
        CHECK(q.last.cull_px > a.last.cull_px); /* the lit list is predicted dearer: more is dropped */
        CHECK(q.last.culled_pl > 0 && q.last.culled_pl <= q.last.culled_draws);
        CHECK(q.last.kept_ms <= c.budget_ms + 1e-3f || q.last.cull_px >= c.max_px - 1e-4f);
    }

    /* T-GOVPL third lever: a list over budget even at max_px and lod_max sheds point lights from small items, keeps it
     * for pl_hold frames with headroom, then releases it before the LOD multiplier */
    {
        osk_gov_defaults(&c);
        OskGov q;
        osk_gov_init(&q, &c);
        int heavy = 1;
        f32 peak = 0.0f;
        u32 shed_peak = 0;
        for (int f = 0; f < 400; f++) {
            if (f == 150) heavy = 0;
            osk_gov_begin(&q, 1);
            u32 n = heavy ? 2000 : 300;
            for (u32 i = 0; i < n; i++) {
                f32 r = 9.0f + 40.0f * (f32)i / (f32)n; /* all above max_px: the threshold cannot help */
                int pl = osk_gov_pl_keep(&q, 1, r);
                if (!pl) osk_gov_pl_shed(&q);
                osk_gov_add_pl(&q, 1, r, 300, pl);
            }
            osk_gov_resolve(&q);
            for (u32 i = 0; i < n; i++) {
                f32 r = 9.0f + 40.0f * (f32)i / (f32)n;
                osk_gov_scale_pl(&q, 1, r, 300, osk_gov_pl_keep(&q, 1, r));
            }
            osk_gov_end(&q);
            if (q.pl_px > peak) peak = q.pl_px;
            if (q.last.pl_shed > shed_peak) shed_peak = q.last.pl_shed;
            if (f == 149) {
                CHECK(q.lod_mult == c.lod_max && q.cull_px == c.max_px);
                CHECK(q.pl_px > 0.0f && q.last.pl_shed > 0);
                CHECK(q.last.pl + q.last.pl_shed == n);
            }
            if (f == 150 + 10) CHECK(q.pl_px == peak); /* held */
            if (f == 399) CHECK(q.pl_px == 0.0f && q.lod_mult < c.lod_max); /* released, then LOD falls */
        }
        CHECK(peak <= c.pl_max_px && shed_peak > 0);
    }

    /* T-NEON2 (Plan #7): alpha-test cost term at_us (default 0, parse 6th field, histogram + culling) */
    {
        osk_gov_defaults(&c);
        CHECK(c.at_us == 0.0f);
        CHECK(osk_gov_cost_ex(&c, 1000, 300000, 100, 200) == osk_gov_cost_pl(&c, 1000, 300000, 100));

        OskGovConfig pa;
        osk_gov_defaults(&pa);
        CHECK(osk_gov_parse(&pa, "25 8 3 0.5 30 18") == 6 && pa.at_us == 18.0f);
        CHECK(fabsf(osk_gov_cost_ex(&pa, 1000, 300000, 100, 200) -
                    (osk_gov_cost_pl(&pa, 1000, 300000, 100) + 200.0f * 18.0f * 1e-3f)) < 1e-3f);

        osk_gov_defaults(&c);
        c.at_us = 18.0f;
        OskGov opq, atg;
        osk_gov_init(&opq, &c);
        osk_gov_init(&atg, &c);
        for (int f = 0; f < 60; f++) {
            osk_gov_begin(&opq, 1);
            osk_gov_begin(&atg, 1);
            for (u32 i = 0; i < 1500; i++) {
                f32 r = i < 1000 ? 20.0f : 6.0f * ((f32)(i - 1000) + 0.5f) / 500.0f;
                osk_gov_add_ex(&opq, 1, r, 200, 0, 0);
                osk_gov_add_ex(&atg, 1, r, 200, 0, i >= 1000);
            }
            osk_gov_resolve(&opq);
            osk_gov_resolve(&atg);
            for (u32 i = 0; i < 1500; i++) {
                f32 r = i < 1000 ? 20.0f : 6.0f * ((f32)(i - 1000) + 0.5f) / 500.0f;
                osk_gov_scale_ex(&opq, 1, r, 200, 0, 0);
                osk_gov_scale_ex(&atg, 1, r, 200, 0, i >= 1000);
            }
            osk_gov_end(&opq);
            osk_gov_end(&atg);
        }
        CHECK(atg.last.at == 500 && opq.last.at == 0);
        CHECK(fabsf(atg.last.pred_ms - opq.last.pred_ms - 500.0f * 18.0f * 1e-3f) < 1e-3f);
        CHECK(atg.last.cull_px > opq.last.cull_px);
        CHECK(atg.last.culled_at > 0 && atg.last.culled_at <= atg.last.culled_draws);
        CHECK(atg.last.kept_ms <= c.budget_ms + 1e-3f || atg.last.cull_px >= c.max_px - 1e-4f);
    }

    { /* closed loop against a simulated GPU (cost = ratio x kept, two queued frames of slack): an expensive scene loses
       * detail before it drops many frames, a cheap one gets all of it back */
        const f32 ratio[2] = {0.95f, 0.45f};
        for (int sc = 0; sc < 2; sc++) {
            OskGovConfig c;
            osk_gov_defaults(&c);
            c.budget_ms = 22.0f; c.max_px = 16.0f; c.lod_max = 5.0f; c.auto_hi = 36.0f;
            OskGov g;
            osk_gov_init(&g, &c);
            f32 slack = 16.0f;
            int missed = 0, missed_tail = 0;
            for (int f = 0; f < 3000; f++) {
                osk_gov_begin(&g, 1);
                for (u32 i = 0; i < 1200; i++) osk_gov_add(&g, 1, (f32)i * (24.0f / 1200.0f), 200);
                osk_gov_resolve(&g);
                for (u32 i = 0; i < 1200; i++) osk_gov_scale(&g, 1, (f32)i * (24.0f / 1200.0f), 200);
                osk_gov_end(&g);
                slack += 16.68f - ratio[sc] * g.last.kept_ms;
                if (slack > 33.0f) slack = 33.0f;
                if (slack < -16.68f) { slack += 16.68f; missed++; missed_tail += f > 300; }
                osk_gov_feedback(&g, slack < 0.0f ? -slack : 0.0f);
            }
            if (sc == 0) CHECK(missed < 25 && missed_tail <= 2 && g.last.cull_px > 1.0f);
            else CHECK(missed == 0 && g.last.culled_draws < 100 && g.last.lod_mult == 1.0f);
            if (fails) printf("closed loop %d: missed %d (%d late) budget %.2f kept %.2f cull %.2f\n", sc, missed, missed_tail,
                              (double)g.cfg.budget_ms, (double)g.last.kept_ms, (double)g.last.cull_px);
        }
    }

    { /* pop-in: after an overloaded moment the detail is back within 4 s (it took 20), one late frame alone costs little, and
       * a scene that is too much for the GPU still settles without dropping frames all the time */
        OskGovConfig c;
        osk_gov_defaults(&c);
        c.budget_ms = 14.8f; c.base_ms = 5.0f; c.max_px = 42.0f; c.lod_max = 5.0f; c.auto_hi = 25.0f; c.band = 0.0f;
        for (int quick = 0; quick < 2; quick++) {
            OskGov g;
            c.quick = (u32)quick;
            osk_gov_init(&g, &c);
            g.cull_px = 42.0f, g.lod_mult = 5.0f, g.pl_px = 48.0f; /* where such a moment leaves it */
            f32 after = 0.0f, dip = 0.0f;
            for (int f = 0; f < 900; f++) {
                osk_gov_begin(&g, 1);
                for (u32 i = 0; i < 700; i++) osk_gov_add(&g, 1, (f32)i * (60.0f / 700.0f), 100);
                osk_gov_resolve(&g);
                for (u32 i = 0; i < 700; i++) osk_gov_scale(&g, 1, (f32)i * (60.0f / 700.0f), 100);
                osk_gov_end(&g);
                osk_gov_feedback(&g, f == 500 ? 14.0f : 0.06f);
                if (f == 240) after = g.last.cull_px;
                if (f > 500 && g.last.cull_px > dip) dip = g.last.cull_px;
            }
            if (quick) { /* not while the CPU is what is close to its limit: more draws would cost it most */
                OskGov b = g;
                b.cull_px = 42.0f, b.lod_mult = 1.0f, b.pl_px = 0.0f, b.cfg.budget_ms = 25.0f;
                for (int f = 0; f < 100; f++) {
                    osk_gov_submit_time(&b, 12.0f);
                    osk_gov_begin(&b, 1);
                    osk_gov_resolve(&b);
                    osk_gov_end(&b);
                }
                CHECK(b.busy && b.cull_px > 36.0f);
            }
            if (quick) CHECK(after < 3.0f && dip < 8.0f);
            else CHECK(after > 30.0f);
            if (fails) printf("release %d: cull after 4 s %.1f, after a late frame %.1f\n", quick, (double)after, (double)dip);
        }
    }

    { /* the view turns from light to heavy: the budget holds again within a few frames, also while the CPU is busy */
        OskGovConfig c;
        osk_gov_defaults(&c);
        c.budget_ms = 20.0f; c.base_ms = 5.0f; c.max_px = 42.0f; c.lod_max = 5.0f; c.auto_hi = 25.0f; c.band = 0.0f;
        OskGov g;
        osk_gov_init(&g, &c);
        for (int f = 0; f < 26; f++) {
            const u32 n = f < 20 ? 300u : 1000u;
            osk_gov_submit_time(&g, 12.0f);
            osk_gov_begin(&g, 1);
            for (u32 i = 0; i < n; i++) osk_gov_add(&g, 1, (f32)i * (60.0f / (f32)n), 400);
            osk_gov_resolve(&g);
            for (u32 i = 0; i < n; i++) osk_gov_scale(&g, 1, (f32)i * (60.0f / (f32)n), 400);
            osk_gov_end(&g);
        }
        CHECK(g.busy && g.last.pred_ms > 25.0f && g.last.kept_ms < 20.8f);
        if (fails) printf("heavy view: kept %.1f of %.1f\n", (double)g.last.kept_ms, (double)g.last.pred_ms);
    }

    { /* one overload, then 40 late reports while the pipeline catches up: only what still grows is cut (the old rule cut at each) */
        f32 cull[2];
        for (int quick = 0; quick < 2; quick++) {
            OskGovConfig c;
            osk_gov_defaults(&c);
            c.budget_ms = 20.0f; c.base_ms = 5.0f; c.max_px = 42.0f; c.lod_max = 5.0f; c.auto_hi = 25.0f; c.band = 0.0f; c.quick = (u32)quick;
            OskGov g;
            osk_gov_init(&g, &c);
            for (int f = 0; f < 50; f++) {
                osk_gov_begin(&g, 1);
                for (u32 i = 0; i < 700; i++) osk_gov_add(&g, 1, (f32)i * (60.0f / 700.0f), 400);
                osk_gov_resolve(&g);
                for (u32 i = 0; i < 700; i++) osk_gov_scale(&g, 1, (f32)i * (60.0f / 700.0f), 400);
                osk_gov_end(&g);
                osk_gov_feedback(&g, f < 4 ? 0.06f : f < 8 ? 2.0f * (f32)(f - 3) : 8.0f - 0.18f * (f32)(f - 7));
            }
            cull[quick] = g.last.cull_px;
        }
        CHECK(cull[1] < 0.7f * cull[0]);
        if (fails) printf("catching up: cull %.1f, quick %.1f\n", (double)cull[0], (double)cull[1]);
    }

    if (fails) { printf("test_gfx_governor: %d failures\n", fails); return 1; }
    printf("test_gfx_governor: OK\n");
    return 0;
}
