/* T-SPIKE frame-cost governor: keeps the predicted GPU-side frame cost of a draw list under a budget by dropping the
 * smallest objects on screen (Skyrim's "object fade" made adaptive) and, past that, by coarsening per-mesh LODs.
 *
 * Header-only and platform-independent, like gfx_meshlod.h: the Vita renderer (gfx_submit.c) and osk-sim's mock submit
 * (HOST counts) make exactly the same decisions from the same draw list.
 *
 * Why: on HARDWARE (c79ae2a, bea8a8c route CSVs) every unsampled hitch is a frame whose GPU-side cost exceeds one
 * display interval: the walk / flythrough 50 ms frames (vsync quantisation at 1,500-1,900 draws) and the approach's
 * 55-72 ms frames (gxm_stall, 2,000-2,400 draws). The route GPU samples fit
 *     cost_ms = 7.2 + 8.54 us x draws + 35.4 ns x triangles      (rms 1.9 ms, 113 samples; "scene" time =
 *                                                                  CPU submit + GPU after the last draw)
 *             + 28 us x point-lit draws                           (T-GOVPL, 2026-12-09: HARDWARE 9514802 all_gputime,
 *                                                                  7 routes, 735 samples: the residual tracks pl_draws,
 *                                                                  rms 3.1 -> 2.1 ms; particle fill and the scene NPC
 *                                                                  do not (f747692 appr_gputime alone: 24 us); the
 *                                                                  point-light variant swap happens after the old model
 *                                                                  was fitted, so lit scenes ran ~3 ms over it)
 * which also predicts the matrix poses within 2 ms (bridge 34.7 vs 34.66 measured, approach_peak 48.8 vs 46.9). Frames
 * predicted under ~35 ms were on time in 98-100% of cases; above 37 ms, 25-100% were late. Per draw the cost is high
 * (CPU submit is on the GPU's critical path), so many small draws are the cheapest thing to remove: at the
 * approach peak 677 of ~2,000 draws are objects under 6 px radius on screen (65k of 580k triangles).
 *
 * Per frame:
 *   osk_gov_begin(g, on)                   on = 0: nothing is culled, LOD untouched (the pre-T-SPIKE renderer)
 *   for each item: osk_gov_add_pl(g, eligible, r_px, tris, pl)   (after the per-mesh LOD choice; tris it will draw;
 *                                                                 pl = a point light reaches it)
 *   osk_gov_resolve(g)                     threshold for this frame from the histogram (rate-limited)
 *   for each item: s = osk_gov_scale_pl(g, eligible, r_px, tris, pl)   0 = drop, (0,1) = shrink about the sphere centre,
 *                                                                1 = draw as is
 *   osk_gov_end(g)                         per-mesh LOD multiplier for the next frame + stats
 * Eligible = static full-detail meshes in the opaque / alpha-test passes (no terrain, LOD blocks, skinned actors,
 * sky, water or translucent). r_px = projected bounding-sphere radius in pixels (sphere radius x osk_meshlod_k).
 *
 * Policy: the threshold is the smallest radius whose removal brings the prediction to the budget, clamped to
 * [min_px, max_px], rising at most rise_px and falling at most fall_px per frame (fast to protect frame time, slow to
 * bring detail back). Objects between thr and thr x (1 + band) shrink linearly to zero size at thr, so nothing pops.
 * Only when the threshold sits at max_px and the prediction is still over budget does the per-mesh LOD threshold
 * multiplier rise (to lod_max); it falls back first when there is headroom.
 * T-GOVPL third lever: when the LOD multiplier is also at lod_max and the kept cost is still over budget, eligible
 * items smaller than pl_px on screen lose the point-light program variant (sun + ambient only), pl_px rising pl_up px
 * per frame to pl_max_px. It is released first (pl_down per frame), before the LOD multiplier and the threshold. Each
 * lever is applied from the previous frame's state (osk_gov_pl_keep in the item pass).
 *
 * Closed loop (osk_gov_feedback, 2026-12-10): the cost model is an average over scenes and cannot know the headroom of
 * this one (with the render thread it sat saturated, 16 px and LOD x5, in scenes with GPU time to spare: needless
 * pop-in). The display thread measures how long after a vblank the next finished frame arrives: ~0 while the GPU is a
 * frame ahead, rising as the queue drains, a dropped frame at one whole vblank. The budget follows it: down quickly
 * once a frame arrives auto_late_ms late (before anything is dropped), up slowly while frames arrive early and the
 * governor is what limits detail.
 *
 * Release (quick, 2026-12-22): with the fixed steps one overloaded moment, or arriving somewhere, left the governor at its
 * harshest (42 px, LOD x5) for about 20 s with half the budget unused: plants and clutter that Skyrim shows from 2,000 to
 * 4,000 units on came up 1,600 units away. Now each lever goes back by a share of the way that is open, and in return the
 * budget rises only just past what is drawn, so every step up has been on screen in time before the next one. After
 * one overload the frames keep arriving late for up to 50 more while the pipeline catches up; only a delay that still grows
 * is a load that is too high, and by that much it cuts. Near
 * the cost that was last too much the budget only creeps, so a scene at the limit does not drop a frame every other second. */
#ifndef OSK_GFX_GOVERNOR_H
#define OSK_GFX_GOVERNOR_H

#include <stdlib.h>
#include <string.h>
#include <osk/types.h>

#define OSK_GOV_BINS 224
#define OSK_GOV_BIN_PX 0.25f /* histogram bin width (radius px); bins cover [0, 56) px (max_px up to 56) */

typedef struct OskGovConfig {
    f32 budget_ms;                /* predicted frame cost target (<= 0: governor off) */
    f32 base_ms, draw_us, tri_ns; /* cost model (HARDWARE fit, see above) */
    f32 pl_us;                    /* extra cost of a draw a point light reaches (point-light program variant) */
    f32 at_us;                    /* T-NEON2 (Plan #7, gov_at.txt): extra cost of an alpha-tested (discard) draw (default 0) */
    f32 min_px, max_px;           /* radius threshold range (px); min_px objects are always dropped when on */
    f32 rise_px, fall_px;         /* per-frame threshold rate limits */
    f32 band;                     /* shrink band above the threshold, fraction of it */
    f32 margin;                   /* relax only when the prediction is under budget x (1 - margin) */
    f32 lod_max, lod_up, lod_down; /* per-mesh LOD threshold multiplier ceiling and per-frame steps */
    f32 pl_max_px, pl_up, pl_down; /* point-light lever: radius ceiling (0 = lever off) and per-frame steps */
    u32 pl_hold;                   /* frames under budget x (1 - margin) after the last rise before it falls */
    f32 auto_lo, auto_hi;          /* closed-loop budget range, model ms (auto_hi 0 = open loop) */
    f32 auto_late_ms;              /* arrival this long after the vblank = cut detail */
    f32 auto_up;                   /* model ms per frame the budget rises while frames arrive early */
    u32 auto_hold;                 /* frames after a cut before the budget may rise */
    f32 busy_ms;                   /* draw submission (CPU) of this many ms: no quick release (more draws cost it most) */
    u32 quick;                     /* 1 = detail comes back as fast as it proves affordable (see "Release" above) */
} OskGovConfig;

typedef struct OskGovStats {
    f32 cull_px, lod_mult;  /* threshold and LOD multiplier used this frame */
    f32 pl_px;              /* point-light lever radius used this frame (0 = all point-lit items keep the variant) */
    f32 pred_ms, kept_ms;   /* predicted cost of the whole list / of what was drawn */
    u32 draws, tris;        /* whole list (after per-mesh LODs) */
    u32 eligible, culled_draws, culled_tris, scaled_draws;
    u32 pl, culled_pl;      /* point-lit draws in the list / dropped by the governor */
    u32 pl_shed;            /* items that lost the point-light variant to the pl_px lever */
    u32 at, culled_at;      /* T-NEON2 (Plan #7): alpha-tested (discard) draws in list / dropped by governor */
} OskGovStats;

typedef struct OskGov {
    OskGovConfig cfg;
    int on;
    f32 cull_px, lod_mult, pl_px;
    u32 pl_hold; /* frames before the point-light lever may fall (no on/off lighting cycles at the boundary) */
    u32 auto_hold;
    f32 late_ms;    /* the last arrival's lateness */
    u32 since_late; /* frames since the last late arrival */
    f32 submit_ms;  /* draw submission of the last frames, its peaks fading out */
    int busy;
    f32 ceil_ms;    /* what was drawn when it came (it creeps up while frames are in time again) */
    u32 hd[OSK_GOV_BINS], ht[OSK_GOV_BINS], hp[OSK_GOV_BINS], ha[OSK_GOV_BINS];
    OskGovStats cur, last;
} OskGov;

/* Defaults: 30 fps (33.3 ms) target; the budget is in model ms (the model runs ~4.5 ms high on HARDWARE, see budget_ms). */
static inline void osk_gov_defaults(OskGovConfig *c) {
    c->budget_ms = 35.0f; /* 2026-12-09: 35 (quality.c m1, HARDWARE main_gov35). Before: HARDWARE A/B d609c03 (1533..1556): the model over-predicts the GPU by ~4.5 ms on today's
                           * submit path; 38 / 8 / x2 is the loosest setting with 0 hitches on all 7 routes (40 / 6 / x1.5:
                           * flythrough 41 hitches; off: 3 routes hitch), culling 40-80% fewer draws than 34 / 12 / x4 (pop-in) */
    c->base_ms = 7.2f;
    c->draw_us = 8.54f;
    c->tri_ns = 35.4f;
    c->pl_us = 28.0f; /* T-GOVPL: all 7 routes, 735 GPU samples (9514802 all_gputime): 28 us, rms 3.1 -> 2.1 ms */
    c->at_us = 0.0f;  /* T-NEON2 (Plan #7): default 0 (opt-in via gov_at.txt / OSK_GOV_AT; ~18 us HARDWARE fit) */
    c->min_px = 1.0f;
    c->max_px = 8.0f; /* was 12 (323cea4 / f0efd3c, with budget 34); see budget_ms */
    c->rise_px = 0.5f;
    c->fall_px = 0.05f;
    c->band = 0.5f;
    c->margin = 0.05f;
    c->lod_max = 2.0f;
    c->lod_up = 0.1f;
    c->lod_down = 0.02f;
    c->pl_max_px = 48.0f; /* HARDWARE 5776e58 govpl_routes whiterun_city 672..677: cull 8, LOD x2, kept 45 ms, 206 pl */
    c->pl_up = 1.0f;
    c->pl_down = 0.25f;
    c->pl_hold = 30;
    c->auto_lo = 12.5f;
    c->auto_hi = 0.0f;
    c->auto_late_ms = 1.2f;
    c->auto_up = 0.04f;
    c->auto_hold = 45;
    c->quick = 1;
    c->busy_ms = 9.5f;
}

static inline f32 osk_gov_clampf(f32 v, f32 lo, f32 hi) { return v < lo ? lo : v > hi ? hi : v; }

static inline void osk_gov_init(OskGov *g, const OskGovConfig *c) {
    memset(g, 0, sizeof *g);
    g->cfg = *c;
    g->cfg.max_px = osk_gov_clampf(g->cfg.max_px, 0.0f, OSK_GOV_BINS * OSK_GOV_BIN_PX);
    g->cfg.min_px = osk_gov_clampf(g->cfg.min_px, 0.0f, g->cfg.max_px);
    if (g->cfg.lod_max < 1.0f) g->cfg.lod_max = 1.0f;
    g->cull_px = g->cfg.min_px;
    g->lod_mult = 1.0f;
    g->since_late = 300u;
    g->ceil_ms = 1e9f;
}

/* "budget [max_px [lod_max [min_px [pl_us [at_us]]]]]" (ux0:data/opensk/gfx_governor.txt, OSK_GOVERNOR): 0 = off.
 * Fields left out keep their defaults. Returns the number of fields parsed. */
static inline int osk_gov_parse(OskGovConfig *c, const char *s) {
    f32 v[6];
    int n = 0;
    while (s && *s && n < 6) {
        char *e;
        f32 x = (f32)strtod(s, &e);
        if (e == s) break;
        v[n++] = x;
        s = e;
    }
    if (n > 0) c->budget_ms = v[0];
    if (n > 1) c->max_px = v[1];
    if (n > 2) c->lod_max = v[2];
    if (n > 3) c->min_px = v[3];
    if (n > 4) c->pl_us = v[4];
    if (n > 5) c->at_us = v[5];
    return n;
}

static inline f32 osk_gov_cost_ex(const OskGovConfig *c, f32 draws, f32 tris, f32 pl, f32 at) {
    return c->base_ms + draws * c->draw_us * 1e-3f + tris * c->tri_ns * 1e-6f + pl * c->pl_us * 1e-3f +
           at * c->at_us * 1e-3f;
}
static inline f32 osk_gov_cost_pl(const OskGovConfig *c, f32 draws, f32 tris, f32 pl) {
    return osk_gov_cost_ex(c, draws, tris, pl, 0.0f);
}
static inline f32 osk_gov_cost(const OskGovConfig *c, f32 draws, f32 tris) { return osk_gov_cost_pl(c, draws, tris, 0.0f); }

static inline void osk_gov_begin(OskGov *g, int on) {
    g->on = on && g->cfg.budget_ms > 0.0f;
    memset(g->hd, 0, sizeof g->hd);
    memset(g->ht, 0, sizeof g->ht);
    memset(g->hp, 0, sizeof g->hp);
    memset(g->ha, 0, sizeof g->ha);
    memset(&g->cur, 0, sizeof g->cur);
    if (!g->on) { /* re-enabling starts from the floor */
        g->cull_px = g->cfg.min_px;
        g->lod_mult = 1.0f;
        g->pl_px = 0.0f;
        g->pl_hold = 0;
    }
}

/* Not while submitting the draws takes the CPU close to a frame: then detail comes back at the old, slow pace. */
static inline int osk_gov_quick(const OskGov *g) { return g->cfg.quick && !g->busy; }

/* Point-light lever: 0 = this point-lit item draws without the point-light variant this frame (a pure read of the
 * previous frame's state, safe on job workers). Count it with osk_gov_pl_shed on the game thread. */
static inline int osk_gov_pl_keep(const OskGov *g, int eligible, f32 r_px) {
    return !(g->on && eligible && g->pl_px > 0.0f && r_px < g->pl_px);
}
static inline void osk_gov_pl_shed(OskGov *g) { g->cur.pl_shed++; }

/* Issue #4 (pop-in close to the player): the governor drops, shrinks and coarsens only objects farther than this
 * from the camera (bounding-sphere surface distance, world units; about 21 m). Its thresholds are screen sizes, and
 * small clutter weighted down to a few pixels was dropped a few metres away. Nearer objects keep the detail the
 * player sees; the threshold for the farther ones rises to make up the cost. */
#define OSK_GOV_NEAR_UNITS 1600.0f
/* k = osk_meshlod_k of the object (scale x proj_scale / distance): 1 = far enough for the governor to touch. */
static inline int osk_gov_far(f32 k, f32 proj_scale) { return k * OSK_GOV_NEAR_UNITS < proj_scale; }

/* How much an object of bounding-sphere radius r counts for against its size on screen: buildings, cliffs and trees stay
 * longest, small clutter and undergrowth go first. A property of the whole model, never of one of its materials: every
 * submesh of a model gets the same size and so is kept or dropped with the others. (By material, the alpha-tested leaves
 * of Whiterun's doors went long before the black panel behind them, hanging signs lost their boards and trees their
 * crowns.) plant = undergrowth: nothing but alpha-tested foliage, whose every pixel is shaded whether it is kept or not. */
static inline f32 osk_gov_weight(f32 r, int plant, int shuts) {
    if (shuts) return 4.50f; /* what closes an opening: without it one looks through the wall (the rings of a claw door, #291) */
    if (plant) return r >= 200.0f ? 1.50f : r < 140.0f ? 0.24f : 0.34f;
    return r >= 200.0f ? 4.50f : r >= 50.0f ? 1.80f : 0.72f;
}

/* Per-mesh LOD threshold to use this frame (base = the renderer's normal threshold). */
static inline f32 osk_gov_lod_px(const OskGov *g, f32 base) { return g->on ? base * g->lod_mult : base; }

/* One draw-list item that will draw `tris` triangles; pl = point-lit, at = alpha-tested (discard). */
static inline void osk_gov_add_ex(OskGov *g, int eligible, f32 r_px, u32 tris, int pl, int at) {
    g->cur.draws++;
    g->cur.tris += tris;
    if (pl) g->cur.pl++;
    if (at) g->cur.at++;
    if (!g->on || !eligible) return;
    g->cur.eligible++;
    if (!(r_px >= 0.0f)) r_px = 0.0f;
    u32 b = (u32)(r_px * (1.0f / OSK_GOV_BIN_PX));
    if (b >= OSK_GOV_BINS) return;
    g->hd[b]++;
    g->ht[b] += tris;
    if (pl) g->hp[b]++;
    if (at) g->ha[b]++;
}
static inline void osk_gov_add_pl(OskGov *g, int eligible, f32 r_px, u32 tris, int pl) {
    osk_gov_add_ex(g, eligible, r_px, tris, pl, 0);
}
static inline void osk_gov_add(OskGov *g, int eligible, f32 r_px, u32 tris) { osk_gov_add_pl(g, eligible, r_px, tris, 0); }
#define OSK_GOV_PRED(c, s) osk_gov_cost_ex((c), (f32)(s)->draws, (f32)(s)->tris, (f32)(s)->pl, (f32)(s)->at)

/* Smallest threshold (a bin edge >= min_px, <= max_px) whose removals bring the prediction to `target`; max_px when
 * none does. Bin j holds radii in [j w, (j + 1) w): a threshold k w removes bins j < k exactly. */
static inline f32 osk_gov_need(const OskGov *g, f32 target) {
    const OskGovConfig *c = &g->cfg;
    f32 cost = OSK_GOV_PRED(c, &g->cur);
    f32 sd = 0.0f, st = 0.0f, sp = 0.0f, sa = 0.0f;
    for (u32 k = 0; k <= OSK_GOV_BINS; k++) {
        f32 thr = (f32)k * OSK_GOV_BIN_PX;
        if (thr > c->max_px) break;
        if (thr >= c->min_px &&
            cost - (sd * c->draw_us * 1e-3f + st * c->tri_ns * 1e-6f + sp * c->pl_us * 1e-3f + sa * c->at_us * 1e-3f) <=
                target)
            return thr;
        if (k < OSK_GOV_BINS) {
            sd += (f32)g->hd[k];
            st += (f32)g->ht[k];
            sp += (f32)g->hp[k];
            sa += (f32)g->ha[k];
        }
    }
    return c->max_px;
}

/* This frame's threshold. */
static inline f32 osk_gov_resolve(OskGov *g) {
    if (!g->on) return 0.0f;
    const OskGovConfig *c = &g->cfg;
    g->cur.pred_ms = OSK_GOV_PRED(c, &g->cur);
    f32 need = osk_gov_need(g, c->budget_ms);
    if (need > g->cull_px) {
        f32 rise = c->rise_px;
        if (c->quick && (need - g->cull_px) * 0.5f > rise) rise = (need - g->cull_px) * 0.5f; /* a view that turns heavy: at once, whatever is busy */
        g->cull_px = need < g->cull_px + rise ? need : g->cull_px + rise;
    } else if (g->lod_mult <= 1.0f) { /* detail comes back only after the LOD multiplier is back at 1 */
        f32 relax = osk_gov_need(g, c->budget_ms * (1.0f - c->margin));
        f32 fall = c->fall_px;
        if (osk_gov_quick(g) && (g->cull_px - relax) * 0.03f > fall) fall = (g->cull_px - relax) * 0.03f;
        if (relax < g->cull_px) g->cull_px = relax > g->cull_px - fall ? relax : g->cull_px - fall;
    }
    g->cull_px = osk_gov_clampf(g->cull_px, c->min_px, c->max_px);
    g->cur.cull_px = g->cull_px;
    g->cur.lod_mult = g->lod_mult;
    g->cur.pl_px = g->pl_px;
    return g->cull_px;
}

/* Draw scale of an item for this frame's threshold: 0 = drop, (0, 1) = shrink about the bounding-sphere centre (draw
 * with osk_gov_scale_world), 1 = unchanged. Shrinks below 5% are dropped (invisible and degenerate). */
static inline f32 osk_gov_scale_pure(const OskGov *g, int eligible, f32 r_px) {
    if (!g->on || !eligible) return 1.0f;
    f32 thr = g->cull_px, s = 1.0f;
    if (thr > 0.0f) {
        f32 hi = thr * (1.0f + g->cfg.band);
        if (r_px < thr) s = 0.0f;
        else if (r_px < hi) s = (r_px - thr) / (hi - thr);
    }
    return s < 0.05f ? 0.0f : s;
}
/* T-CPU60: the statistics half of osk_gov_scale (s = osk_gov_scale_pure of an eligible item), so job workers can compute
 * scales and the game thread counts them afterwards */
static inline void osk_gov_count_ex(OskGov *g, f32 s, u32 tris, int pl, int at) {
    if (s <= 0.0f) {
        g->cur.culled_draws++;
        g->cur.culled_tris += tris;
        if (pl) g->cur.culled_pl++;
        if (at) g->cur.culled_at++;
    } else if (s < 1.0f) {
        g->cur.scaled_draws++;
    }
}
static inline void osk_gov_count_pl(OskGov *g, f32 s, u32 tris, int pl) { osk_gov_count_ex(g, s, tris, pl, 0); }
static inline void osk_gov_count(OskGov *g, f32 s, u32 tris) { osk_gov_count_pl(g, s, tris, 0); }
static inline f32 osk_gov_scale_ex(OskGov *g, int eligible, f32 r_px, u32 tris, int pl, int at) {
    if (!g->on || !eligible) return 1.0f;
    f32 s = osk_gov_scale_pure(g, eligible, r_px);
    osk_gov_count_ex(g, s, tris, pl, at);
    return s;
}
static inline f32 osk_gov_scale_pl(OskGov *g, int eligible, f32 r_px, u32 tris, int pl) {
    return osk_gov_scale_ex(g, eligible, r_px, tris, pl, 0);
}
static inline f32 osk_gov_scale(OskGov *g, int eligible, f32 r_px, u32 tris) { return osk_gov_scale_pl(g, eligible, r_px, tris, 0); }

static inline void osk_gov_end(OskGov *g) {
    const OskGovConfig *c = &g->cfg;
    if (g->on) {
        g->cur.kept_ms = osk_gov_cost_ex(c, (f32)(g->cur.draws - g->cur.culled_draws),
                                         (f32)(g->cur.tris - g->cur.culled_tris),
                                         (f32)(g->cur.pl - g->cur.culled_pl),
                                         (f32)(g->cur.at - g->cur.culled_at));
        int lod_full = g->lod_mult >= c->lod_max - 1e-4f;
        if (g->cull_px >= c->max_px - 1e-4f && g->cur.kept_ms > c->budget_ms) {
            if (lod_full && c->pl_max_px > 0.0f) { /* third lever */
                g->pl_px += c->pl_up;
                if (g->pl_px > c->pl_max_px) g->pl_px = c->pl_max_px;
                g->pl_hold = c->pl_hold;
            }
            g->lod_mult += c->lod_up;
            if (g->lod_mult > c->lod_max) g->lod_mult = c->lod_max;
        } else if (g->cur.kept_ms < c->budget_ms * (1.0f - c->margin)) {
            if (g->pl_px > 0.0f) { /* released first, after pl_hold frames with headroom */
                if (g->pl_hold) g->pl_hold--;
                else g->pl_px -= osk_gov_quick(g) ? c->pl_up : c->pl_down;
                if (g->pl_px < 0.0f) g->pl_px = 0.0f;
            } else if (g->lod_mult > 1.0f) {
                g->lod_mult -= osk_gov_quick(g) && (g->lod_mult - 1.0f) * 0.05f > c->lod_down ? (g->lod_mult - 1.0f) * 0.05f : c->lod_down;
                if (g->lod_mult < 1.0f) g->lod_mult = 1.0f;
            }
        }
    } else {
        g->cur.pred_ms = g->cur.kept_ms = OSK_GOV_PRED(c, &g->cur);
        g->cur.lod_mult = 1.0f;
        g->cur.pl_px = 0.0f;
    }
    g->last = g->cur;
}

/* Closed loop, once per frame after osk_gov_end: late_ms = the worst arrival after a vblank since the last call (< 0:
 * no frame was shown). Moves cfg.budget_ms; no effect with auto_hi 0 or the governor off. */
static inline void osk_gov_feedback(OskGov *g, f32 late_ms) {
    OskGovConfig *c = &g->cfg;
    if (!g->on || c->auto_hi <= 0.0f || late_ms < 0.0f) return;
    if (late_ms > 20.0f) late_ms = 20.0f;
    const f32 kept = g->last.kept_ms;
    const int quick = osk_gov_quick(g);
    f32 b = c->budget_ms;
    const f32 grows = late_ms - g->late_ms; /* the last frame took this much longer than a display interval */
    g->late_ms = late_ms;
    if (late_ms > c->auto_late_ms && quick && grows <= 0.05f) { /* it is catching up: what is drawn is cheap enough */
        if (b > kept) b = kept;
        g->since_late = 0;
        g->auto_hold = c->auto_hold / 3u;
    } else if (late_ms > c->auto_late_ms) {
        f32 cut = 0.1f + 0.15f * (late_ms - c->auto_late_ms);
        if (quick) cut = 0.2f + (grows < 1.5f ? grows : 1.5f);
        if (b > kept) b = kept; /* a budget above the list's cost would take many frames to bite */
        g->ceil_ms = kept - 1.0f;
        g->since_late = 0;
        b -= cut;
        if (b < kept - (quick ? 1.5f : 3.0f)) b = kept - (quick ? 1.5f : 3.0f); /* saturated levers: do not wind down further */
        g->auto_hold = c->auto_hold;
    } else {
        if (g->since_late < 300u) g->since_late++;
        if (g->auto_hold) {
            g->auto_hold--;
        } else if (late_ms < 0.5f * c->auto_late_ms && b < g->last.pred_ms + 1.0f && (!quick || b * (1.0f - c->margin) < kept + 0.5f)) {
            if (quick && kept > g->ceil_ms) g->ceil_ms = kept; /* it is drawn, and in time */
            const int creep = quick && b > g->ceil_ms - 0.5f && b >= kept; /* slowly where it was too much */
            b += creep ? c->auto_up * (g->since_late < 300u ? 0.05f : 0.25f) : c->auto_up;
            if (quick && b < kept) b = b + 0.2f < kept ? b + 0.2f : kept;
            if (b > g->ceil_ms) g->ceil_ms = b;
        }
    }
    c->budget_ms = osk_gov_clampf(b, c->auto_lo, c->auto_hi);
}

/* Once per frame: how long the CPU took to submit the last one. */
static inline void osk_gov_submit_time(OskGov *g, f32 ms) {
    g->submit_ms = ms > g->submit_ms * 0.985f ? ms : g->submit_ms * 0.985f;
    g->busy = g->submit_ms > g->cfg.busy_ms - (g->busy ? 1.0f : 0.0f);
}

/* out = W (3x4 row-major, NULL = identity) shrunk by s about the object-space point ctr. */
static inline void osk_gov_scale_world(f32 out[12], const f32 *W, const f32 ctr[3], f32 s) {
    static const f32 I[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    if (!W) W = I;
    for (int r = 0; r < 3; r++) {
        const f32 *row = W + r * 4;
        out[r * 4 + 0] = row[0] * s;
        out[r * 4 + 1] = row[1] * s;
        out[r * 4 + 2] = row[2] * s;
        out[r * 4 + 3] = row[3] + (1.0f - s) * (row[0] * ctr[0] + row[1] * ctr[1] + row[2] * ctr[2]);
    }
}

#endif
