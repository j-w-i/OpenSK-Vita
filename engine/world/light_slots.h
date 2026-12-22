/* Point-light slots (T-LIGHTFADE): which of the world's point lights the frame uses, without popping.
 *
 * The renderer takes 2 (m3) to 4 (m1) frame-wide point lights. Picking the best ones anew every frame swapped whole
 * lights on and off as the camera moved (the reported "lighting pop-in"). Here each slot holds one light with a weight:
 *   - a light enters at weight 0 and rises to 1 over OSK_LSLOT_FADE_S, and leaves the same way before its slot is reused;
 *   - an assigned light keeps its slot until a waiting one scores OSK_LSLOT_HYST times higher;
 *   - the colour is also scaled by the candidate's distance fade (cand[][7]), which is 0 at the range where it is dropped.
 * Pure C, no allocation; one state per view. */
#ifndef OSK_WORLD_LIGHT_SLOTS_H
#define OSK_WORLD_LIGHT_SLOTS_H

#include <string.h>
#include <osk/types.h>

#ifdef OSK_MANY_LIGHTS /* test build */
#define OSK_LSLOT_MAX 32
#define OSK_LSLOT_CAND 48
#else
#define OSK_LSLOT_MAX 16  /* T-LIGHTSETS: up to OSK_VIEW_LIGHTS; the frame-wide pick uses 2..4 */
#define OSK_LSLOT_CAND 48 /* C2: the scan keeps the best 48 by camera distance before the view test; with 24, a light in
                           * view that fell out of them as the camera moved left at once (osk_light_slots_update2 at_once) */
#endif
#define OSK_LSLOT_CAND_FRAME 8 /* candidates of the frame-wide pick */
#define OSK_LSLOT_FADE_S 0.6f
#define OSK_LSLOT_HYST 1.35f

typedef struct OskLightCand {
    u64 id;    /* stable identity, never 0 */
    f32 score; /* candidates are sorted by it, best first */
    f32 l[9];  /* pos xyz, radius, rgb, distance fade 0..1, cone (draw.h point_lights) */
    f32 level; /* the flicker in rgb, 0..1; 0 = not given (1) */
    u8 shadow; /* a shadow-casting light in Skyrim (LIGH 0x400 / 0x800 / 0x1000): effects skip it (OskFrameView.light_set_shadow) */
} OskLightCand;

typedef struct OskLightSlots {
    struct { u64 id; f32 w, sc; f32 l[9], level; u8 unseen; } s[OSK_LSLOT_MAX]; /* unseen: w is not in the colour (osk_light_slots_update3) */
    u64 seen[OSK_LSLOT_CAND]; /* osk_light_slots_update2: the previous frame's candidates */
    u32 nseen;
} OskLightSlots;

static inline void osk_light_slots_reset(OskLightSlots *t) { memset(t, 0, sizeof *t); }

/* Returns the number of lights written to out (pos, radius, rgb scaled by weight x distance fade, that fade). dt < 0 = a new
 * place (load, door, teleport): the best lights are taken at full weight at once. at_once = the candidates already leave
 * unseen (out of the view or at distance fade 0), so one that leaves or arrives does so at full colour; only a light that
 * loses its slot to another, or waited for one, fades in its colour. age (may be NULL, needs at_once): such an unseen
 * arrival or departure still ramps over OSK_LSLOT_FADE_S, written per light to age (1 = settled) and kept out of the
 * colour, and a departing light keeps its slot until the ramp ends (C2: the renderer hands a draw's slot over by it).
 * level (may be NULL): each light's OskLightCand.level. */
static inline u32 osk_light_slots_update3(OskLightSlots *t, const OskLightCand *c, u32 n, u32 slots, f32 dt, int at_once,
                                          f32 out[][9], f32 *age, f32 *level) {
    if (slots > OSK_LSLOT_MAX) slots = OSK_LSLOT_MAX;
    if (n > OSK_LSLOT_CAND) n = OSK_LSLOT_CAND;
    const int snap = dt < 0.0f;
    const f32 step = snap ? 1.0f : dt / OSK_LSLOT_FADE_S;
    int cand_of[OSK_LSLOT_MAX], slot_of[OSK_LSLOT_CAND];
    u32 nout = 0;
    if (snap) osk_light_slots_reset(t);
    for (u32 k = 0; k < OSK_LSLOT_CAND; k++) slot_of[k] = -1;
    for (u32 i = 0; i < OSK_LSLOT_MAX; i++) {
        cand_of[i] = -1;
        if (i >= slots) t->s[i].id = 0;
        for (u32 k = 0; t->s[i].id && k < n; k++)
            if (c[k].id == t->s[i].id) { cand_of[i] = (int)k; slot_of[k] = (int)i; t->s[i].sc = c[k].score; t->s[i].level = c[k].level; memcpy(t->s[i].l, c[k].l, sizeof c[k].l); }
        if (at_once && cand_of[i] < 0 && t->s[i].id) {
            if (!age || snap) t->s[i].id = 0;
            else t->s[i].unseen = 1; /* left the view: ramps out at full colour */
        }
    }
    /* keep[i]: the slot's light stays. The waiting candidates (best first) displace the weakest kept one. */
    u8 keep[OSK_LSLOT_MAX];
    u32 free_slots = 0;
    for (u32 i = 0; i < slots; i++) {
        keep[i] = cand_of[i] >= 0;
        free_slots += !keep[i];
    }
    for (u32 k = 0; k < n; k++) {
        if (slot_of[k] >= 0) continue;
        if (free_slots) { free_slots--; continue; } /* takes a slot that is free or fading out already */
        int weakest = -1;
        for (u32 i = 0; i < slots; i++)
            if (keep[i] && (weakest < 0 || c[cand_of[i]].score < c[cand_of[weakest]].score)) weakest = (int)i;
        if (weakest < 0 || c[k].score <= c[cand_of[weakest]].score * OSK_LSLOT_HYST) break;
        keep[weakest] = 0; /* fades out; k takes the slot once it is dark */
        if (t->s[weakest].unseen) { t->s[weakest].unseen = 0; t->s[weakest].w = 1.0f; } /* from full colour, in view */
    }
    if (age) { /* a light ramping out unseen gives its slot up at once to a better one without (no wait in view) */
        u32 empty = 0;
        for (u32 i = 0; i < slots; i++) empty += !t->s[i].id;
        for (u32 k = 0; k < n; k++) { /* best first */
            if (slot_of[k] >= 0) continue;
            if (empty) { empty--; continue; }
            int out_i = -1;
            for (u32 i = 0; i < slots; i++)
                if (t->s[i].id && t->s[i].unseen && !keep[i] && (out_i < 0 || t->s[i].sc < t->s[out_i].sc)) out_i = (int)i;
            if (out_i < 0 || !(c[k].score > t->s[out_i].sc)) break;
            t->s[out_i].id = 0; /* taken below, in candidate order */
        }
    }
    for (u32 i = 0; i < slots; i++) {
        if (t->s[i].id) {
            t->s[i].w += keep[i] ? step : -step;
            if (t->s[i].w > 1.0f) t->s[i].w = 1.0f;
            if (t->s[i].w <= 0.0f) t->s[i].id = 0;
        }
        if (!t->s[i].id) {
            for (u32 k = 0; k < n; k++)
                if (slot_of[k] < 0) {
                    slot_of[k] = (int)i;
                    t->s[i].id = c[k].id;
                    t->s[i].sc = c[k].score;
                    int waited = !at_once;
                    for (u32 j = 0; j < t->nseen && !waited; j++) waited = t->seen[j] == c[k].id;
                    /* an unseen arrival (age): full colour at once, its ramp only in age */
                    t->s[i].unseen = (u8)(age && !waited && !snap);
                    t->s[i].w = snap || (!waited && !age) ? 1.0f : step < 1.0f ? step : 1.0f;
                    t->s[i].level = c[k].level;
                    memcpy(t->s[i].l, c[k].l, sizeof c[k].l);
                    break;
                }
        }
        if (!t->s[i].id) continue;
        if (t->s[i].unseen && t->s[i].w >= 1.0f && keep[i]) t->s[i].unseen = 0; /* arrived: settled */
        const f32 f = (t->s[i].unseen ? 1.0f : t->s[i].w) * t->s[i].l[7];
        if (!(f > 0.0f)) continue;
        memcpy(out[nout], t->s[i].l, 4 * sizeof(f32));
        for (int j = 4; j < 7; j++) out[nout][j] = t->s[i].l[j] * f;
        out[nout][7] = f < 1.0f ? f : 1.0f;
        out[nout][8] = t->s[i].l[8];
        if (age) age[nout] = t->s[i].unseen ? (t->s[i].w < 1.0f ? t->s[i].w : 1.0f) : 1.0f;
        if (level) level[nout] = t->s[i].level > 0.0f ? t->s[i].level : 1.0f;
        nout++;
    }
    if (at_once) {
        for (u32 k = 0; k < n; k++) t->seen[k] = c[k].id;
        t->nseen = n;
    }
    return nout;
}

static inline u32 osk_light_slots_update2(OskLightSlots *t, const OskLightCand *c, u32 n, u32 slots, f32 dt, int at_once,
                                          f32 out[][9]) {
    return osk_light_slots_update3(t, c, n, slots, dt, at_once, out, NULL, NULL);
}

static inline u32 osk_light_slots_update(OskLightSlots *t, const OskLightCand *c, u32 n, u32 slots, f32 dt, f32 out[][9]) {
    return osk_light_slots_update3(t, c, n, slots, dt, 0, out, NULL, NULL);
}

#endif
