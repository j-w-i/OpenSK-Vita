/* What scripts and quests put into the world and no cell holds (ObjectReference.PlaceAtMe, aliases that create their thing):
 * trophies, notes, critters, summoning lights, campfires. The quest system knows where each is; here the near ones are
 * drawn, with their particles, items fall to the ground, and the crosshair finds them. Actors, explosions and hazards have
 * their own ways in. Part of app.c (its statics). */
#define SPL_MAX 48
#define SPL_ARTS 12            /* of them with a model that has particles or lights: fx_art has 48 for everything */
#define SPL_RANGE 4096.f
#define SPL_USER (2ull << 40)  /* osk_phys_* user: this + slot */
typedef struct ScriptPlaced {
    OskQuestThing t;           /* ref 0 = free */
    u64 key;                   /* the model, 0 = nothing to be seen */
    OskResMesh res;
    OskArtId art;
    u32 body;                  /* physics */
    f32 m[12];
    u8 type, kind, seen, fell; /* OSK_WTARGET_*, OskItemKind / OSK_WUSE_* */
} ScriptPlaced;
static struct { ScriptPlaced e[SPL_MAX]; u32 arts, world, cell; } s_spl;

static void spl_free(ScriptPlaced *p) {
    if (p->res) osk_res_release(p->res);
    if (p->art) osk_art_stop(p->art), s_spl.arts--;
    if (p->body && osk_phys_user(p->body) == (SPL_USER | (u64)(p - s_spl.e))) osk_phys_remove(p->body);
    memset(p, 0, sizeof *p);
}
static void spl_reset(void) { for (u32 i = 0; i < SPL_MAX; i++) if (s_spl.e[i].t.ref) spl_free(&s_spl.e[i]); }
static void spl_matrix(const OskQuestThing *t, f32 m[12]) { /* as a placed reference stands (world.c wm_matrix) */
    const f32 cx = cosf(t->rot[0]), sx = sinf(t->rot[0]), cy = cosf(t->rot[1]), sy = sinf(t->rot[1]), cz = cosf(t->rot[2]), sz = sinf(t->rot[2]);
    const f32 s = t->scale > 0.f ? t->scale : 1.f;
    const f32 r[12] = {cy * cz * s, cy * sz * s, -sy * s, t->pos[0], (sx * sy * cz - cx * sz) * s, (sx * sy * sz + cx * cz) * s, sx * cy * s, t->pos[1],
                       (cx * sy * cz + sx * sz) * s, (cx * sy * sz - sx * cz) * s, cx * cy * s, t->pos[2]};
    memcpy(m, r, sizeof r);
}
static void spl_new(ScriptPlaced *p, const OskQuestThing *t) {
    memset(p, 0, sizeof *p);
    p->t = *t;
    spl_matrix(t, p->m);
    const OskRecPlcm *r = osk_rec_plcm(t->base);
    if (osk_items_kind(t->base) != OSK_ITEM_NONE) {
        OskItemInfo it;
        osk_items_get(t->base, &it);
        p->key = it.model_key, p->type = OSK_WTARGET_ITEM, p->kind = osk_items_kind(t->base);
    } else if (osk_quest_ash_pile(osk_quest_app_sys(), t->ref)) p->type = OSK_WTARGET_CORPSE; /* what it had on it is in there */
    else if (osk_items_is_container(t->base)) p->type = OSK_WTARGET_CONTAINER;
    else if ((p->kind = use_kind(t->base)) != 0) p->type = OSK_WTARGET_USE;
    if (!p->key && r) p->key = (u64)r->model_key_hi << 32 | r->model_key_lo;
    if (!p->key || !osk_art_has(p->key)) p->key = 0;
    else if (osk_particles_fx_has(p->key)) {
        if (s_spl.arts < SPL_ARTS && (p->art = osk_art_start(p->key, p->m, 0.f, NULL)) != 0) s_spl.arts++;
    } else p->res = osk_res_mesh_acquire(p->key, 1e5f);
    OSK_LOGI("app: script-placed %08x of %08x at %.0f %.0f %.0f: %s", (unsigned)t->ref, (unsigned)t->base, (double)t->pos[0], (double)t->pos[1], (double)t->pos[2],
             !p->key ? "nothing to be seen" : p->art ? "effect" : p->res ? "mesh" : "no slot");
}
static void spl_frame(OskAppFrame *F, u32 world, u32 cell) {
    OskQuestSys *qs = osk_quest_app_sys();
    if (!qs || DR.phase == OSK_APP_TRANSITION_LOADING || world != s_spl.world || cell != s_spl.cell) {
        spl_reset();
        s_spl.world = world, s_spl.cell = cell;
        if (!qs || DR.phase == OSK_APP_TRANSITION_LOADING) return;
    }
    if (A.frame_index % 8u == 0) { /* who is there */
        OskQuestThing t[SPL_MAX];
        const u32 n = osk_quest_dynamic_things(qs, A.player.pos, world, cell, SPL_RANGE, t, SPL_MAX);
        for (u32 i = 0; i < SPL_MAX; i++) s_spl.e[i].seen = 0;
        for (u32 k = 0; k < n; k++) {
            ScriptPlaced *p = NULL, *spare = NULL;
            for (u32 i = 0; i < SPL_MAX && !p; i++) {
                if (s_spl.e[i].t.ref == t[k].ref) p = &s_spl.e[i];
                else if (!s_spl.e[i].t.ref && !spare) spare = &s_spl.e[i];
            }
            if (!p && spare) spl_new(p = spare, &t[k]);
            if (p) p->seen = 1;
        }
        for (u32 i = 0; i < SPL_MAX; i++) if (s_spl.e[i].t.ref && !s_spl.e[i].seen) spl_free(&s_spl.e[i]);
    }
    for (u32 i = 0; i < SPL_MAX; i++) {
        ScriptPlaced *p = &s_spl.e[i];
        OskQuestThing t;
        if (!p->t.ref) continue;
        if (!osk_quest_dynamic_thing(qs, p->t.ref, world, cell, &t) || (p->type == OSK_WTARGET_ITEM && osk_witems_is_taken(t.ref))) { spl_free(p); continue; }
        const int moved = memcmp(t.pos, p->t.pos, sizeof t.pos + sizeof t.rot + sizeof t.scale) != 0;
        if (moved && p->body) osk_phys_remove(p->body), p->body = 0; /* a script has it: no weight of its own */
        if (moved) p->t = t, p->fell = 1, spl_matrix(&t, p->m);
        if (p->body && osk_phys_user(p->body) != (SPL_USER | i)) p->body = 0; /* its slot went to another */
        if (p->body) osk_phys_matrix(p->body, p->m);
        if (p->art && (moved || p->body)) osk_art_move(p->art, p->m);
        if (!p->res) continue;
        const OskResSubmeshInfo *subs = NULL;
        u32 n = 0;
        const OskGpuMesh g = osk_res_mesh_draw_info(p->res, &subs, &n, NULL);
        osk_res_touch(p->res, 1e5f);
        if (!g) continue;
        if (!p->fell && p->type == OSK_WTARGET_ITEM) { /* put at somebody's feet or a marker: it drops where it is */
            const OskPhysBody *def = osk_phys_def(p->key);
            p->fell = 1;
            if (def) p->body = osk_phys_add(def, p->m, SPL_USER | i, 1);
        }
        f32 *w = F->draws.items ? (f32 *)osk_frame_alloc(12 * sizeof(f32), 16) : NULL;
        if (!w) continue;
        memcpy(w, p->m, sizeof p->m);
        const f32 at[3] = {p->m[3], p->m[7], p->m[11] + 20.f};
        const u8 shade = world ? sun_probe_at(0xD1000000u + i, at) : 0;
        for (u32 k = 0; k < n; k++)
            if (items_emit(&F->draws, g, &subs[k], w)) F->draws.items[F->draws.count - 1].sun_shade = shade;
    }
}
/* Where its middle is and how big it is; 0 = it has no body to look at. */
static int spl_sphere(const ScriptPlaced *p, f32 s[4]) {
    f32 c[4] = {0.f, 0.f, 0.f, 0.f};
    if (!p->key) return 0;
    if (p->res) osk_res_mesh_draw_info(p->res, NULL, NULL, c);
    if (c[3] <= 0.f) c[2] = 8.f, c[3] = 16.f;
    const f32 k = sqrtf(p->m[0] * p->m[0] + p->m[4] * p->m[4] + p->m[8] * p->m[8]);
    for (int r = 0; r < 3; r++) s[r] = p->m[r * 4] * c[0] + p->m[r * 4 + 1] * c[1] + p->m[r * 4 + 2] * c[2] + p->m[r * 4 + 3];
    s[3] = c[3] * k;
    return 1;
}
/* The one the crosshair is on instead of *out, when it is nearer (as osk_witems_pick: small things get a forgiving size). */
static void spl_pick(const f32 eye[3], const f32 dir[3], f32 reach, f32 wall, OskWorldItemTarget *out) {
    f32 best = out->type != OSK_WTARGET_NONE ? out->dist : 1e30f;
    for (u32 i = 0; i < SPL_MAX; i++) {
        const ScriptPlaced *p = &s_spl.e[i];
        f32 s[4];
        if (!p->t.ref || !p->type || !spl_sphere(p, s)) continue;
        const f32 r = fmaxf(14.f, fminf(64.f, s[3])), v[3] = {s[0] - eye[0], s[1] - eye[1], s[2] - eye[2]};
        const f32 t = v[0] * dir[0] + v[1] * dir[1] + v[2] * dir[2], off2 = v[0] * v[0] + v[1] * v[1] + v[2] * v[2] - t * t;
        if (t < -r || off2 > r * r || t - r * 0.5f > reach || wall < t - fmaxf(40.f, r * 1.5f)) continue;
        const f32 score = t + sqrtf(fmaxf(0.f, off2)) / r * 24.f;
        if (score >= best) continue;
        best = score;
        memset(out, 0, sizeof *out);
        out->type = p->type, out->kind = p->kind, out->ref = p->t.ref, out->base = p->t.base, out->count = 1, out->dist = t;
        out->cell = s_spl.cell;
        memcpy(out->pos, s, sizeof out->pos);
        if (p->type != OSK_WTARGET_CORPSE) continue;
        OskActorState as;
        out->ref = osk_quest_ash_pile(osk_quest_app_sys(), p->t.ref);
        out->base = osk_actors_get(out->ref, &as) ? as.npc_id : osk_quest_dynamic_base(osk_quest_app_sys(), out->ref);
    }
}
/* The rest of them that can be used (activators): among those the cells hold (q3_world_acti). */
static u32 spl_activators(const f32 pos[3], f32 radius, OskQuestWorldActi *out, u32 n, u32 cap) {
    for (u32 i = 0; i < SPL_MAX && n < cap; i++) {
        const ScriptPlaced *p = &s_spl.e[i];
        const f32 d[3] = {p->t.pos[0] - pos[0], p->t.pos[1] - pos[1], p->t.pos[2] - pos[2]};
        if (!p->t.ref || p->type || d[0] * d[0] + d[1] * d[1] + d[2] * d[2] > radius * radius) continue;
        out[n].ref = p->t.ref, out[n].base = p->t.base, out[n].scale = p->t.scale;
        memcpy(out[n].pos, p->t.pos, 12), memcpy(out[n].rot, p->t.rot, 12);
        if (!spl_sphere(p, out[n].sphere)) memset(out[n].sphere, 0, sizeof out[n].sphere);
        n++;
    }
    return n;
}
