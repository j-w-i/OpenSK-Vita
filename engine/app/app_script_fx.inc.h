/* Effect shaders (EFSH) that play on actors: what scripts start (EffectShader.Play) and what spells and enchantments put on
 * whom they hit. The look of each comes from its record (fx/efsh_look.h); here they are kept, mixed per body and handed to
 * the actors and the player's body. Part of app.c (its statics). */
#define SFX_MAX 24
static struct {
    struct { u32 ref, efsh; f32 left; f32 waits; OskEfshLook look; u8 script, seen, ending, there; } e[SFX_MAX]; /* left < 0: until it is stopped; there: its body was */
    u32 n, wore[SFX_MAX], wore_n; /* wore: whom something was put on in the last frame */
    u8 dirty;                     /* the scripts' list changed: read it again */
} s_sfx = {.dirty = 1};

static void sfx_reset(void) {
    memset(&s_sfx, 0, sizeof s_sfx);
    s_sfx.dirty = 1;
    osk_body_set_film(NULL, 0);
}
static void sfx_seen(u32 ref, u32 efsh, f32 left, int script) {
    u32 i = 0;
    while (i < s_sfx.n && (s_sfx.e[i].ref != ref || s_sfx.e[i].efsh != efsh)) i++;
    if (i == SFX_MAX || (i == s_sfx.n && !osk_rec_efsh(efsh))) return;
    if (i == s_sfx.n) {
        memset(&s_sfx.e[i], 0, sizeof s_sfx.e[i]);
        s_sfx.e[i].ref = ref, s_sfx.e[i].efsh = efsh, s_sfx.e[i].script = (u8)script;
        s_sfx.n++;
    }
    s_sfx.e[i].left = left, s_sfx.e[i].seen = 1, s_sfx.e[i].ending = 0;
}
static void sfx_tick(f32 dt) {
    OskQuestSys *qs = osk_quest_app_sys();
    struct { u32 ref; OskEfshShow show; } on[SFX_MAX];
    u32 on_n = 0;
    if (s_sfx.dirty && qs) {
        OskQuestEffectShader q[SFX_MAX];
        const u32 n = osk_quest_effect_shaders_all(qs, q, SFX_MAX);
        s_sfx.dirty = 0;
        for (u32 i = 0; i < s_sfx.n; i++) s_sfx.e[i].seen = !s_sfx.e[i].script;
        for (u32 i = 0; i < n; i++) sfx_seen(q[i].ref, q[i].efsh, q[i].left, 1);
        for (u32 i = 0; i < s_sfx.n; i++) if (!s_sfx.e[i].seen) s_sfx.e[i].ending = 1;
    }
    OskMagicShader mg[OSK_MAGIC_MAX_SHADERS];
    const u32 mn = app_magic_shaders(mg, OSK_MAGIC_MAX_SHADERS);
    for (u32 i = 0; i < s_sfx.n; i++) if (!s_sfx.e[i].script) s_sfx.e[i].ending = 1; /* (unless it is still there) */
    for (u32 i = 0; i < mn; i++) sfx_seen(mg[i].target ? mg[i].target : 0x14u, mg[i].efsh, mg[i].remaining, 0);
    for (u32 i = 0; i < s_sfx.n;) {
        const u32 ref = s_sfx.e[i].ref;
        const OskRecEfsh *r = osk_rec_efsh(s_sfx.e[i].efsh);
        OskEfshShow one;
        int plays = r != NULL;
        OskActorState as;
        if (plays && ref != 0x14u && !osk_actors_get_loaded(ref, &as)) {
            if (s_sfx.e[i].there || (s_sfx.e[i].waits += dt) > 10.f) { /* its body went away: it is over (or what it plays on has none) */
                if (s_sfx.e[i].there && s_sfx.e[i].script && qs) osk_quest_effect_shader_gone(qs, ref, s_sfx.e[i].efsh);
                plays = 0;
            } else { i++; continue; } /* (it is still being brought in) */
        }
        s_sfx.e[i].there |= plays;
        if (plays) {
            f32 *left = &s_sfx.e[i].left;
            if (*left >= 0.f && (*left -= dt) <= 0.f) *left = 0.f, s_sfx.e[i].ending = 1;
            plays = osk_efsh_look_step(r, &s_sfx.e[i].look, dt, s_sfx.e[i].ending, &one);
        }
        if (!plays) { s_sfx.e[i] = s_sfx.e[--s_sfx.n]; continue; }
        u32 k = 0;
        while (k < on_n && on[k].ref != ref) k++;
        if (k == on_n) on[on_n].ref = ref, on[on_n++].show = one;
        else osk_efsh_show_add(&on[k].show, &one);
        i++;
    }
    for (u32 i = 0; i < s_sfx.wore_n; i++) {
        u32 k = 0;
        while (k < on_n && on[k].ref != s_sfx.wore[i]) k++;
        if (k < on_n) continue;
        if (s_sfx.wore[i] == 0x14u) osk_body_set_film(NULL, 0);
        else osk_actors_set_film(s_sfx.wore[i], NULL, 0);
    }
    for (u32 k = 0; k < on_n; k++) {
        u8 rgb[3];
        for (int c = 0; c < 3; c++) rgb[c] = (u8)(on[k].show.light[c] * 255.f + 0.5f);
        const u8 less = (u8)((1.f - on[k].show.body) * 255.f + 0.5f);
        if (on[k].ref == 0x14u) osk_body_set_film(rgb, less);
        else osk_actors_set_film(on[k].ref, rgb, less);
        s_sfx.wore[k] = on[k].ref;
    }
    s_sfx.wore_n = on_n;
}
