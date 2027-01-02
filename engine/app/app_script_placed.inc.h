/* What scripts and quests put into the world and no cell holds (ObjectReference.PlaceAtMe, aliases that create their thing):
 * trophies, notes, critters, summoning lights, campfires. The quest system knows where each is; here the near ones are
 * drawn, with their particles, items lie on what is below, and the crosshair finds them. Actors, explosions and hazards have
 * their own ways in. Part of app.c (its statics). */
#define SPL_MAX 400            /* Hearthfire's library takes 362 books */
#define SPL_SPECK 0.006f       /* so small a part of its distance: a book across the hall, three pixels */
#define SPL_LOOK 128           /* looked at in a frame: many are markers */
#define SPL_ARTS 12            /* of them with a model that has particles or lights: fx_art has 48 for everything */
#define SPL_RANGE 4096.f
#define SPL_DROP 128.f         /* an item rests on what is at most this far below its marker */
typedef struct ScriptPlaced {
    OskQuestThing t;           /* ref 0 = free */
    u64 key;                   /* the model, 0 = nothing to be seen */
    OskResMesh res;
    OskArtId art;
    f32 m[12];
    u8 type, kind;             /* OSK_WTARGET_*, OskItemKind / OSK_WUSE_* */
    u8 fall;                   /* frames left to find what it rests on */
    u8 hangs;                  /* its rack knows of it */
    u8 picked;                 /* a plant without its crop */
} ScriptPlaced;
static struct { ScriptPlaced e[SPL_MAX]; u32 arts, world, cell, at; int all; } s_spl;

static void spl_free(ScriptPlaced *p) {
    if (p->res) osk_res_release(p->res);
    if (p->art) osk_art_stop(p->art), s_spl.arts--;
    prop_pad_placed(p->t.ref, p->t.base, p->key, p->m, 0);
    memset(p, 0, sizeof *p);
}
static void spl_reset(void) {
    for (u32 i = 0; i < SPL_MAX; i++) if (s_spl.e[i].t.ref) spl_free(&s_spl.e[i]);
    s_spl.all = 1;
}
static void spl_matrix(const OskQuestThing *t, f32 m[12]) { /* as a placed reference stands (world.c wm_matrix) */
    const f32 cx = cosf(t->rot[0]), sx = sinf(t->rot[0]), cy = cosf(t->rot[1]), sy = sinf(t->rot[1]), cz = cosf(t->rot[2]), sz = sinf(t->rot[2]);
    const f32 s = t->scale > 0.f ? t->scale : 1.f;
    const f32 r[12] = {cy * cz * s, cy * sz * s, -sy * s, t->pos[0], (sx * sy * cz - cx * sz) * s, (sx * sy * sz + cx * cz) * s, sx * cy * s, t->pos[1],
                       (cx * sy * cz + sx * sz) * s, (cx * sy * sz - sx * cz) * s, cx * cy * s, t->pos[2]};
    memcpy(m, r, sizeof r);
}
static u64 spl_key(u32 base) { /* its model, 0 = nothing to be seen (a marker): it needs no place here */
    u64 key = 0;
    if (osk_items_kind(base) != OSK_ITEM_NONE) {
        OskItemInfo it;
        osk_items_get(base, &it);
        key = items_stack_key(it.model_key, 1);
    }
    const OskRecPlcm *r = key ? NULL : osk_rec_plcm(base);
    if (r) key = (u64)r->model_key_hi << 32 | r->model_key_lo;
    return key && osk_art_has(key) ? key : 0;
}
/* A plant that was picked (Hearthfire's gardens grow theirs so) stands there without its crop, and nobody finds anything on it. */
static void spl_picked(ScriptPlaced *p) {
    const u64 bare = p->key ^ OSK_PICKED_KEY;
    osk_witems_stands(p->t.ref);
    p->picked = 1;
    OskResMesh res = p->res && osk_art_has(bare) ? osk_res_mesh_acquire(bare, 1e5f) : 0;
    if (!res) return;
    osk_res_release(p->res);
    p->res = res;
}
/* Taken, and nothing of it is left: an item, a purse. */
static int spl_gone(u32 ref, u8 type, u8 kind) {
    return (type == OSK_WTARGET_ITEM || (type == OSK_WTARGET_USE && kind == OSK_WUSE_PICKUP)) && osk_witems_is_taken(ref);
}
static void spl_new(ScriptPlaced *p, const OskQuestThing *t) {
    memset(p, 0, sizeof *p);
    p->t = *t;
    spl_matrix(t, p->m);
    p->key = spl_key(t->base);
    if (osk_items_kind(t->base) != OSK_ITEM_NONE) p->type = OSK_WTARGET_ITEM, p->kind = osk_items_kind(t->base);
    else if (osk_items_is_container(t->base)) p->type = OSK_WTARGET_CONTAINER;
    else if ((p->kind = use_kind(t->base)) != 0) p->type = OSK_WTARGET_USE;
    if (osk_particles_fx_has(p->key)) {
        if (s_spl.arts < SPL_ARTS && (p->art = osk_art_start(p->key, p->m, 0.f, NULL)) != 0) s_spl.arts++;
    } else p->res = osk_res_mesh_acquire(p->key, 1e5f);
    p->fall = p->type == OSK_WTARGET_ITEM && p->res && !t->hung ? 60 : 0;
    prop_pad_placed(t->ref, t->base, p->key, p->m, 1);
    if (p->type != OSK_WTARGET_ITEM) osk_quest_vm_attach_on_demand(&(OskQuestVmUser){osk_quest_app_sys()}, osk_quest_vm(osk_quest_app_sys()), t->ref, 0); /* its scripts begin with it */
    OSK_LOGI("app: script-placed %08x of %08x at %.0f %.0f %.0f: %s", (unsigned)t->ref, (unsigned)t->base, (double)t->pos[0], (double)t->pos[1], (double)t->pos[2],
             p->art ? "effect" : p->res ? "mesh" : "no slot");
}
/* An item is put at a marker that may hang over the table: down onto it, once its collision is there. No rigid body: what
 * a quest asks for must not roll away or be kicked out of the world. */
static void spl_rest(ScriptPlaced *p) {
    const f32 low = osk_phys_def_low(osk_phys_def(p->key), p->m), o[3] = {p->m[3], p->m[7], p->m[11] + 8.f}, down[3] = {0.f, 0.f, -1.f};
    OskRayHit h;
    p->fall--;
    if (!osk_collision_raycast(A.col, o, down, SPL_DROP + 8.f, &h)) return;
    p->m[11] = o[2] - h.distance - low;
    p->fall = 0;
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
static void spl_frame(OskAppFrame *F, u32 world, u32 cell) {
    OskQuestSys *qs = osk_quest_app_sys();
    if (!qs || !osk_rec_plcm_ready()) return; /* data from before the effects stage made the table */
    if (DR.phase == OSK_APP_TRANSITION_LOADING || world != s_spl.world || cell != s_spl.cell) {
        spl_reset();
        s_spl.world = world, s_spl.cell = cell;
        if (DR.phase == OSK_APP_TRANSITION_LOADING) return;
    }
    static OskQuestThing look[SPL_LOOK]; /* a part of the table a frame; all of it when the player has just come here */
    const u32 n = osk_quest_dynamic_things(qs, A.player.pos, world, cell, SPL_RANGE, s_spl.all ? NULL : &s_spl.at, look, SPL_LOOK);
    s_spl.all = 0;
    for (u32 k = 0; k < n; k++) {
        ScriptPlaced *p = NULL, *other = NULL;
        int have = 0;
        for (u32 i = 0; i < SPL_MAX && !have; i++) {
            ScriptPlaced *e = &s_spl.e[i];
            if (e->t.ref == look[k].ref) have = 1;
            else if (!e->t.ref) p = p ? p : e;
            else if (e->type != OSK_WTARGET_ITEM) other = e;
        }
        if (have || !spl_key(look[k].base)) continue;
        if (!p && other && osk_items_kind(look[k].base) != OSK_ITEM_NONE) spl_free(p = other); /* what can be taken comes first */
        if (p) spl_new(p, &look[k]);
    }
    for (u32 i = 0; i < SPL_MAX; i++) {
        ScriptPlaced *p = &s_spl.e[i];
        OskQuestThing t;
        if (!p->t.ref) continue;
        if (p->type != OSK_WTARGET_ITEM || (A.frame_index + i) % 8u == 0) { /* (items seldom move) */
            if (!osk_quest_dynamic_thing(qs, p->t.ref, world, cell, &t)) { spl_free(p); continue; }
        } else t = p->t;
        const f32 far[3] = {t.pos[0] - A.player.pos[0], t.pos[1] - A.player.pos[1], t.pos[2] - A.player.pos[2]};
        if (spl_gone(t.ref, p->type, p->kind) || far[0] * far[0] + far[1] * far[1] + far[2] * far[2] > SPL_RANGE * SPL_RANGE * 1.2f) { spl_free(p); continue; }
        const int moved = memcmp(t.pos, p->t.pos, sizeof t.pos + sizeof t.rot + sizeof t.scale) != 0;
        if (moved) p->t = t, p->fall = p->hangs = 0, spl_matrix(&t, p->m); /* a script has it: it stays where that puts it */
        if (p->fall) spl_rest(p);
        if (t.hung && !p->hangs) p->hangs = (u8)prop_pad_hung(t.hung, t.ref);
        if (p->art && moved) osk_art_move(p->art, p->m);
        if (p->type == OSK_WTARGET_USE && p->kind == OSK_WUSE_PLANT && !p->picked && osk_witems_is_taken(t.ref)) spl_picked(p);
        if (!p->res) continue;
        const OskResSubmeshInfo *subs = NULL;
        u32 n = 0;
        const OskGpuMesh g = osk_res_mesh_draw_info(p->res, &subs, &n, NULL);
        osk_res_touch(p->res, 1e5f);
        f32 b[4];
        if (!g) continue;
        if (spl_sphere(p, b)) {
            const f32 c[3] = {b[0] - F->view.cam_pos[0], b[1] - F->view.cam_pos[1], b[2] - F->view.cam_pos[2]};
            if (c[0] * F->view.view[8] + c[1] * F->view.view[9] + c[2] * F->view.view[10] > b[3] + 64.f) continue; /* behind the camera */
            if (b[3] * b[3] < SPL_SPECK * SPL_SPECK * (c[0] * c[0] + c[1] * c[1] + c[2] * c[2])) continue;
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
/* The one the crosshair is on instead of *out, when it is nearer (as osk_witems_pick: small things get a forgiving size). */
static void spl_pick(const f32 eye[3], const f32 dir[3], f32 reach, f32 wall, OskWorldItemTarget *out) {
    f32 best = out->type != OSK_WTARGET_NONE ? out->dist : 1e30f;
    for (u32 i = 0; i < SPL_MAX; i++) {
        const ScriptPlaced *p = &s_spl.e[i];
        f32 s[4];
        if (!p->t.ref || !p->type || p->picked || !spl_sphere(p, s)) continue;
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
