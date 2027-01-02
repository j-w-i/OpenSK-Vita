/* The player uses furniture as people do (the character graph's Furniture_BehaviorGraph): he goes to where the clip that takes
 * him to its marker begins, sits down or sets to work, and gets up again. Part of app.c.
 * Chairs, benches and stools: seen from outside on the way down and up, seated through his own eyes if that was the view
 * before. What says FurnitureForce3rdPerson (workbenches, the chopping block, ore, levers) stays seen from outside, and its
 * clips move the camera ("StartAnimatedCamera" on the skeleton's Camera3rd). A workbench opens its menu once he is at it. */

enum { SU_NONE = 0, SU_TO, SU_ENTER, SU_LOOP, SU_EXIT };
enum { SK_FRONT = 0, SK_LEFT, SK_RIGHT, SK_TABLE, SK_STOOL, SK_JARL, SK_CART, SK_FORGE, SK_ANVIL, SK_BENCH, SK_WHEEL, SK_TAN, SK_ALCHEMY, SK_ENCHANT, SK_COOK,
       SK_SMELT, SK_CHOP, SK_ORE_WALL, SK_ORE_TABLE, SK_ORE_FLOOR, SK_LEVER, SK_FOUNTAIN, SK_MILL, SK_FLOAT_UP, SK_FLOAT_DOWN, SK_OVEN, SK_COUNT };
#define SU_LOOPS 3
/* "?" stands for the sex's folder. No enter clip: he is at it at once; no loop: it is over with the first one (a lever). */
static const struct SitKind { const char *enter, *loop[SU_LOOPS], *exit; u8 cam; } kSit[SK_COUNT] = {
    [SK_FRONT] = {"?chair_frontentervar1", {"?chair_idlebasevar2"}, "?chair_frontexit", 0},
    [SK_LEFT] = {"?chair_leftenter", {"?chair_idlebasevar2"}, "?chair_leftexit", 0},
    [SK_RIGHT] = {"?chair_rightenter", {"?chair_idlebasevar2"}, "?chair_rightexit", 0},
    [SK_TABLE] = {"tablebackenter", {"aobartableidleplayer"}, "tablebackexit", 0},
    [SK_STOOL] = {"stoolbackenter", {"aobarstoolidleplayer"}, "stoolbackexit", 0},
    [SK_JARL] = {"special_jarlchairenterwr", {"special_jarlchairidlewr"}, "special_jarlchairexitwr", 0},
    [SK_CART] = {"carttravelplayerenter", {"carttravelplayeridle"}, "carttravelplayerexit", 0},
    [SK_FORGE] = {NULL, {"blacksmithforgepull", "blacksmithforgehammer", "blacksmithforgetemper"}, "blacksmithforgeexit", 1},
    [SK_ANVIL] = {"blacksmithanvilenter", {"blacksmithanvilhammer", "blacksmithanvilidle"}, "blacksmithanvilexit", 0},
    [SK_BENCH] = {"aohammerenter", {"aohammerloop", "aohammerloop", "aohammeridle"}, "aohammerexit", 0},
    [SK_WHEEL] = {"blacksmithsharpeningwheelenter", {"blacksmithsharpeningwheelspin"}, "blacksmithsharpeningwheelexit", 1},
    [SK_TAN] = {"craftingtanningenterb", {"craftingtanningidleb", "craftingtanningidlea"}, "craftingtanningexitb", 1},
    [SK_ALCHEMY] = {"craftingalchemybenchenter", {"craftingalchemybenchpoundboth", "craftingalchemybenchstirboth"}, "craftingalchemybenchexit", 1},
    [SK_ENCHANT] = {"craftingenchantingbenchenter", {"craftingenchantingbenchidle"}, "craftingenchantingbenchexit", 1},
    [SK_COOK] = {"craftingcookingpotenter", {"craftingcookingpotstir", "craftingcookingpottap"}, "craftingcookingpotexit", 1},
    [SK_SMELT] = {"craftingsmelterenter", {"craftingsmeltershovel"}, NULL, 1},
    [SK_CHOP] = {"animobjectchopstart", {"animobjectchoploop"}, "animobjectchopstop", 0},
    [SK_ORE_WALL] = {"idlepickaxe_wallenter", {"idlepickaxe_wall"}, "idlepickaxe_wallexit", 0},
    [SK_ORE_TABLE] = {"idlepickaxe_wallenter", {"idlepickaxe_table"}, "idlepickaxe_wallexit", 0},
    [SK_ORE_FLOOR] = {"idlepickaxe_floorenter", {"idlepickaxe_floor"}, "idlepickaxe_floorexit", 0},
    [SK_LEVER] = {"mt_leverfloorpull", {NULL}, NULL, 0},
    [SK_FOUNTAIN] = {"idledrinkfromfountain", {NULL}, NULL, 0}, /* WerewolfCeremony */
    [SK_MILL] = {NULL, {"craftingmillpush"}, NULL, 1},
    [SK_FLOAT_UP] = {"dlc02/idletelvannitower_floatup", {NULL}, NULL, 0}, /* the shaft of Tel Mithryn */
    [SK_FLOAT_DOWN] = {"dlc02/idletelvannitower_floatdown", {NULL}, NULL, 0},
    [SK_OVEN] = {"byoh/aoovenenter", {"byoh/aoovenidle", "byoh/aoovenidlerest"}, "byoh/aoovenexit", 1}, /* Hearthfire (isCraftingOven) */
};
/* Furniture whose keyword picks another graph state than its kind does (isJarlChair, isPickaxe*, ActivatorLever, isGrainMill). The
 * levers and chains with "FurntiureNoPlayerAnim" are not here: he works them without a move of his own, as in the original. */
static const struct { u32 base; u8 kind; } kSitBase[] = {
    {0x0010F636u, SK_JARL}, {0x001075FEu, SK_JARL}, {0x00107355u, SK_JARL}, {0x00107354u, SK_JARL}, {0x00107353u, SK_JARL}, {0x00107352u, SK_JARL},
    {0x00107351u, SK_JARL}, {0x000B244Bu, SK_JARL}, {0x000985C2u, SK_JARL}, {0x00103445u, SK_CART}, {0x0005E511u, SK_JARL}, {0x000613A6u, SK_ORE_FLOOR},
    {0x000613A7u, SK_ORE_TABLE}, {0x000E2BC7u, SK_ORE_WALL},
    {0x000F9AF8u, SK_ORE_TABLE}, {0x000F9ACCu, SK_ORE_TABLE}, {0x000BD15Cu, SK_ORE_WALL}, {0x000BD15Du, SK_ORE_FLOOR}, /* seven veins' */
    {0x00074A4Eu, SK_LEVER}, {0x00073128u, SK_LEVER}, {0x0009C6DFu, SK_MILL},
    {0x0403A491u, SK_ORE_FLOOR}, {0x0403A492u, SK_ORE_TABLE}, {0x0403C71Au, SK_ORE_TABLE}, {0x0403A493u, SK_ORE_WALL}, /* Dragonborn's Stalhrim */
    {0x04039CB9u, SK_FLOAT_UP}, {0x0403A641u, SK_FLOAT_DOWN},
    {0x00102010u, SK_FOUNTAIN}, {0x0001A2ADu, SK_ANVIL}, /* the converter takes both for a forge, by their names */
    {0x0300283Fu, SK_OVEN},
};
static const f32 kSeatUp = 34.f; /* a seat's marker lies this high above the floor he stands on (engine/actor SEAT_UP) */

#define SU_MENU_UP 4
static struct {
    u8 state, kind, marker, loop, side;
    u8 own_eyes;    /* seen through his eyes before: again once seated, and after */
    u8 menu;        /* workbench: 2 its menu is to open, 1 it is asked for, SU_MENU_UP it is open, 3 it is over */
    u8 leave;       /* get up as soon as he may */
    u32 hits;       /* blows he had taken when he came: the next one has him leave off */
    u32 ref, base;
    int clip;
    f32 t, w;       /* into the clip; its share over standing */
    f32 from[3], from_h, seat[3], seat_h; /* where the enter clip begins and ends */
    f32 end[3], end_h; /* ... and the exit clip */
    f32 off[3], yaw; /* what the clip's own root says now */
    f32 far_v;      /* how fast he has to go to it */
    f32 cam;        /* how far the camera is the clip's */
    f32 look_yaw, look_pitch; /* the player's own angles meanwhile */
    u8 looks;
    f32 wait;
} SU;

u32 osk_app_player_works(f32 *into) {
    if (into) *into = SU.t;
    return SU.state == SU_LOOP ? SU.ref : 0;
}

static int sit_clip(const char *name) {
    char b[80];
    if (!name) return 0;
    if (name[0] != '?') return osk_body_clip(name);
    const OskCgLook *lk = osk_app_player_look();
    snprintf(b, sizeof b, "%s/%s", lk && lk->female ? "female" : "male", name + 1);
    int c = osk_body_clip(b);
    return c ? c : osk_body_clip(name + 1);
}
static int sit_busy(void) { return SU.state != 0; }
static int sit_seat_kind(int k) { return k <= SK_CART; }
static int sit_carries(int k) { return k == SK_FLOAT_UP || k == SK_FLOAT_DOWN; } /* the clip takes him up or down to its marker */
static int sit_once(int k) { return k == SK_LEVER || k == SK_FOUNTAIN || sit_carries(k); } /* one move, and it is over */
static void sit_body(OskBodyFrame *bf) { /* what the body plays this frame */
    bf->clip = SU.state >= SU_ENTER ? SU.clip : 0;
    bf->clip_t = SU.t, bf->clip_w = SU.w;
}
/* The clip's root `t` seconds in, from a start at p / h: heading turns clockwise, the clip's yaw the other way. */
static void sit_at(int clip, f32 t, const f32 p[3], f32 h, f32 out[3], f32 *oh) {
    f32 d[3], yaw;
    osk_body_clip_root(clip, t, d, &yaw);
    const f32 c = cosf(h), s = sinf(h);
    out[0] = p[0] + d[0] * c + d[1] * s;
    out[1] = p[1] - d[0] * s + d[1] * c;
    out[2] = p[2] + d[2];
    *oh = h - yaw;
}
/* A clip that stays in place in the graph's data steps aside by itself: 1 = its root goes somewhere. */
static int sit_moves(int clip) {
    f32 d[3], yaw;
    osk_body_clip_root(clip, 1e9f, d, &yaw);
    return d[0] * d[0] + d[1] * d[1] > 64.f;
}
static f32 sit_floor(const f32 p[3], f32 up, f32 miss) {
    const f32 o[3] = {p[0], p[1], p[2] + up}, dn[3] = {0.f, 0.f, -1.f};
    OskRayHit h;
    return osk_collision_raycast(A.col, o, dn, up + 120.f, &h) ? h.point[2] : miss;
}
static int sit_kind_of_base(u32 base) {
    for (u32 i = 0; i < OSK_ARRAY_COUNT(kSitBase); i++)
        if (kSitBase[i].base == base) return kSitBase[i].kind;
    return -1;
}
static int sit_kind(const OskNavFurn *f, u32 entry) {
    const int own = sit_kind_of_base(f->base);
    if (own >= 0) return own;
    OskRecFurn fu;
    const int craft = ui_row("UFRN", f->base, &fu, sizeof fu);
    if (craft && fu.sleep) return -1;
    if (f->base == 0x0002E8EBu) return -1; /* the headsman's block is none for wood */
    switch (f->kind) {
    case OSK_FURN_CHAIR: case OSK_FURN_BENCH:
        /* What says FurnitureSpecial has a graph state of its own and is no chair, whatever its marker looks like: the chains and
         * levers of a "FurntiureNoPlayerAnim" (1.1 walked him up to Helgen's chain and looked on from behind) */
        if (osk_quest_app_sys() && osk_quest_ref_has_keyword(osk_quest_app_sys(), f->ref, 0x0006E9C7u)) return -1;
        return entry & OSK_FURN_ENTRY_FRONT ? SK_FRONT : entry & OSK_FURN_ENTRY_LEFT ? SK_LEFT : entry & OSK_FURN_ENTRY_RIGHT ? SK_RIGHT
               : f->kind == OSK_FURN_BENCH ? SK_TABLE : SK_STOOL;
    case OSK_FURN_FORGE: return SK_FORGE;
    case OSK_FURN_ANVIL: return SK_ANVIL;
    case OSK_FURN_GRINDSTONE: return SK_WHEEL;
    case OSK_FURN_CHOP: return SK_CHOP;
    case OSK_FURN_TANNING: return SK_TAN;
    case OSK_FURN_COOK: return SK_COOK;
    case OSK_FURN_ALCHEMY: return SK_ALCHEMY;
    case OSK_FURN_ENCHANT: return SK_ENCHANT;
    case OSK_FURN_WORKBENCH: return craft && fu.bench == OSK_BENCH_FORGE ? SK_SMELT : SK_BENCH;
    default: return -1;
    }
}
static const OskNavFurn *sit_furn(u32 ref, OskNavFurnView *v) {
    OskNavFurnView fv[64];
    const u32 n = osk_nav_furniture(A.player.pos, 700.f, 0, fv, 64);
    for (u32 i = 0; i < n; i++)
        if (fv[i].furn->ref == ref) { *v = fv[i]; return fv[i].furn; }
    f32 at[3]; /* (what takes him up a tower stands at its top) */
    if (!osk_quest_app_sys() || !osk_quest_ref_position(osk_quest_app_sys(), ref, at, NULL, NULL)) return NULL;
    const u32 far_ = osk_nav_furniture(at, 200.f, 0, fv, 64);
    for (u32 i = 0; i < far_; i++)
        if (fv[i].furn->ref == ref && sit_carries(sit_kind_of_base(fv[i].furn->base))) { *v = fv[i]; return fv[i].furn; }
    return NULL;
}
/* Is somebody at it (OskQuestWorldFns.furniture_used)? Who is still on his way is not: the player takes it from him. */
static int sit_used(void *user, u32 ref) {
    OskNavFurnView v;
    const OskNavFurn *f = sit_furn(ref, &v);
    (void)user;
    if (!f) return -1;
    for (u32 m = 0; m < f->marker_count; m++)
        if (!osk_actors_furn_free(ref, m)) return 1;
    return 0;
}

/* A seat, not the place for an idle of its own at the floor (SoldierWallIdle ...); those have nothing to look at either. */
static int sit_is_seat(const OskNavFurn *f, const OskNavMarker *mk) {
    return (f->kind == OSK_FURN_CHAIR || f->kind == OSK_FURN_BENCH) && f->marker_count && (!(f->flags & OSK_FURNF_NIF_MARKERS) || fabsf(mk->pos[2] - f->pos[2]) > 12.f);
}

/* A bed that somebody lies in, or that is somebody's (TESV.exe 0x739a90): 1 = he was told so. */
static int bed_barred(u32 ref, u32 base, int owned) {
    OskRecFurn fu;
    if (!ui_row("UFRN", base, &fu, sizeof fu) || !fu.sleep) return 0;
    OskNavFurnView v;
    const OskNavFurn *f = sit_furn(ref, &v);
    int room = !f || !f->marker_count;
    for (u32 m = 0; f && m < f->marker_count; m++) room |= osk_actors_furn_free(ref, m);
    if (room && !owned) return 0;
    osk_app_message(room ? "You cannot sleep in an owned bed." : ui_text("sObjectInUse", "This object is already in use by someone else."));
    return 1;
}

/* Where he sits (stands at work) and where he begins to, by one entry of one marker. */
static void sit_places(const OskNavFurn *f, const OskNavMarker *mk, int kind, f32 seat[3], f32 *seat_h, f32 from[3], f32 *from_h) {
    memcpy(seat, mk->pos, 12);
    *seat_h = mk->heading;
    if (kind == SK_CART) seat[2] = f->pos[2]; /* (the clip climbs up by itself) */
    else if (sit_seat_kind(kind) && (f->flags & OSK_FURNF_NIF_MARKERS)) seat[2] = mk->pos[2] - kSeatUp;
    else seat[2] = sit_floor(mk->pos, 30.f, mk->pos[2]);
    const int c = sit_clip(kSit[kind].enter);
    memcpy(from, seat, 12);
    *from_h = *seat_h;
    if (!c || (sit_once(kind) && !sit_carries(kind))) return;
    f32 d[3], yaw, at[3], h;
    osk_body_clip_root(c, 1e9f, d, &yaw);
    *from_h = *seat_h + yaw;
    const f32 zero[3] = {0.f, 0.f, 0.f};
    sit_at(c, 1e9f, zero, *from_h, at, &h);
    from[0] = seat[0] - at[0], from[1] = seat[1] - at[1];
    if (sit_carries(kind)) from[2] = seat[2] - at[2];
    from[2] = sit_floor(from, 60.f, sit_carries(kind) ? from[2] : seat[2]);
}

/* He is told why he cannot. What has asked to hear of his work there (a chopping block, an ore vein) hears that it is over, or
 * two pieces of wood came of a block he never stood at. */
static void sit_refused(const char *why) {
    osk_app_message(why);
    if (osk_quest_app_sys()) osk_quest_anim_event(osk_quest_app_sys(), 0x14u, "IdleFurnitureExit");
}

/* How far off his place there may be. TESV.exe 0x73aa90 asks for no distance and sends him: a miner stands up to 370 units from
 * his vein, and on a slope as far below it (a third of the ore of Tamriel's hillsides could not be mined). */
#define SIT_FAR 600.f
/* He is to use it. 1: he does (or was told why not). 0: nothing here moves him, the caller goes on as without a body. */
static int sit_use(u32 ref, u32 base) {
    OskNavFurnView v;
    if (SU.state) return 1;
    const OskNavFurn *f = ref && !s_mount.active && !QG.riding ? sit_furn(ref, &v) : NULL;
    if (f && s_bot && !sit_carries(sit_kind_of_base(f->base))) f = NULL; /* (the test player only goes where something takes him) */
    if (!f || !f->marker_count || (base && f->base != base)) return 0;
    f32 best = 1e30f;
    int taken = 0;
    for (u32 m = 0; m < f->marker_count; m++) {
        const OskNavMarker *mk = &v.markers[m];
        if ((f->kind == OSK_FURN_CHAIR || f->kind == OSK_FURN_BENCH) && !sit_is_seat(f, mk) && sit_kind_of_base(f->base) < 0) continue;
        if (!osk_actors_furn_free(ref, m)) { taken = 1; continue; }
        const u32 all = mk->entry & 15u ? mk->entry & 15u : OSK_FURN_ENTRY_FRONT;
        for (u32 e = 1; e < 16; e <<= 1) {
            if (!(all & e)) continue;
            const int k = sit_kind(f, e);
            if (k < 0) return 0;
            if (!sit_clip(kSit[k].enter) && !sit_clip(kSit[k].loop[0])) return 0; /* (an install converted without them) */
            f32 seat[3], sh, from[3], fh;
            sit_places(f, mk, k, seat, &sh, from, &fh);
            const f32 dx = from[0] - A.player.pos[0], dy = from[1] - A.player.pos[1], dz = from[2] - A.player.pos[2];
            f32 d = sqrtf(dx * dx + dy * dy);
            if (fabsf(dz) > SIT_FAR || d > SIT_FAR) continue;
            { /* not through the table: a side that is walled off from him comes last */
                const f32 o[3] = {A.player.pos[0], A.player.pos[1], A.player.pos[2] + 60.f}, dir[3] = {dx / (d + 1e-3f), dy / (d + 1e-3f), 0.f};
                OskRayHit h;
                if (d > 10.f && osk_collision_raycast(A.col, o, dir, d, &h) && hit_ref(&h, NULL) != ref) d += 300.f;
            }
            if (d >= best) continue;
            best = d;
            SU.kind = (u8)k, SU.marker = (u8)m;
            memcpy(SU.seat, seat, 12), memcpy(SU.from, from, 12);
            SU.seat_h = sh, SU.from_h = fh;
        }
    }
    if (best > 1e29f) {
        if (!taken) return 0;
        /* TESV.exe 0x73aa90, 0x739a90: a bed says that somebody is in it; from a workbench he gets up for the player */
        OskRecFurn fu;
        if (ui_row("UFRN", f->base, &fu, sizeof fu) && fu.bench) osk_actors_furn_vacate(ref);
        sit_refused(ui_text("sFailedActivation", "This object cannot be activated right now."));
        OSK_LOGI("app: somebody is at furniture %08x", (unsigned)ref);
        return taken;
    }
    if (!sit_seat_kind(SU.kind) && !sit_once(SU.kind) && CB.pc.in_combat) {
        sit_refused("You cannot use this while in combat.");
        return 1;
    }
    if (!osk_actors_furn_take(ref, SU.marker)) return 1;
    SU.ref = ref, SU.base = f->base;
    SU.hits = CB.pc.hits_taken;
    SU.state = SU_TO;
    SU.far_v = hypotf(SU.from[0] - A.player.pos[0], SU.from[1] - A.player.pos[1]) / 2.5f; /* (no longer than that on the way) */
    SU.clip = 0, SU.t = SU.w = SU.cam = SU.wait = 0.f;
    SU.loop = SU.menu = SU.leave = 0;
    SU.own_eyes = A.camera.mode == OSK_CAMERA_FIRST;
    if (SU.own_eyes) A.camera.mode = OSK_CAMERA_THIRD, A.camera.distance = 20.f, A.camera.pitch = -0.2f;
    A.player.sneaking = 0;
    if (osk_quest_app_sys()) osk_quest_player_plays(osk_quest_app_sys(), 1);
    OSK_LOGI("app: the player goes to furniture %08x (base %08x) place %u, clips %d", (unsigned)ref, (unsigned)SU.base, SU.marker, SU.kind);
    return 1;
}
static void sit_place(const f32 p[3], f32 h) { /* there, on his feet (a placed player falls until his next step) */
    osk_player_place(&A.player, p, h);
    A.player.grounded = 1;
}
static void sit_menu_gone(void) { /* TESV.exe 0x782ab0: the crafting menu does not outlast his work at the station */
    if (SU.menu == SU_MENU_UP && osk_ui_live()) osk_ui_open(OSK_UI_NONE);
}
static void sit_forget(void) { /* taken elsewhere, a load */
    km_forget();
    ps_forget();
    OskQuestSys *qs = osk_quest_app_sys();
    if (qs && (SU.state || osk_quest_player_seat(qs))) { /* (a save made while he dug says that he is at it: nobody sits when it is loaded) */
        osk_quest_anim_event(qs, 0x14u, "IdleFurnitureExit");
        osk_quest_player_plays(qs, 0), osk_quest_player_sits(qs, 0);
    }
    ship_forget();
    if (!SU.state) return;
    sit_menu_gone();
    osk_actors_furn_take(0, 0);
    if (SU.own_eyes && A.camera.mode == OSK_CAMERA_THIRD) A.camera.mode = OSK_CAMERA_FIRST;
    osk_sit_init(&s_sit);
    memset(A.player.seat_eye, 0, sizeof A.player.seat_eye);
    memset(&SU, 0, sizeof SU);
}
static void sit_event(void *user, const OskAnimEvent *ev, const char *text) {
    (void)user, (void)ev;
    if (!text || !text[0]) return;
    const char *snd = event_sound(text);
    if (snd) {
        const f32 at[3] = {A.player.pos[0], A.player.pos[1], A.player.pos[2] + 90.f};
        clip_sound(0x14u, snd, at, 0);
    } else if (!clip_sound_stop(0x14u, text) && osk_quest_app_sys()) osk_quest_anim_event(osk_quest_app_sys(), 0x14u, text);
}
/* When the enter clip hands over to the next ("00NextClip"), else its end. */
static void sit_next_event(void *user, const OskAnimEvent *ev, const char *text) {
    if (text && !strcmp(text, "00NextClip") && *(f32 *)user <= 0.f) *(f32 *)user = ev->time;
}
static f32 sit_len(int clip) {
    f32 t = 0.f;
    const f32 d = osk_body_clip_duration(clip);
    osk_body_clip_events(clip, 0.f, d, sit_next_event, &t);
    return t > 0.1f ? t : d;
}
static void sit_play(const char *name) { SU.clip = sit_clip(name), SU.t = 0.f; }
static void sit_begin_exit(void) {
    const struct SitKind *k = &kSit[SU.kind];
    SU.state = SU_EXIT, SU.leave = 0;
    memcpy(SU.end, SU.seat, 12), SU.end_h = SU.seat_h;
    sit_play(k->exit);
    if (SU.clip && sit_moves(SU.clip)) {
        sit_at(SU.clip, 1e9f, SU.seat, SU.seat_h, SU.end, &SU.end_h);
        SU.end[2] = sit_floor(SU.end, 60.f, SU.seat[2]);
    }
    if (sit_seat_kind(SU.kind)) {
        osk_sit_exit(&s_sit, NULL);
        SU.own_eyes = A.camera.mode == OSK_CAMERA_FIRST;
        if (SU.own_eyes) A.camera.mode = OSK_CAMERA_THIRD, A.camera.distance = 20.f, A.camera.pitch = -0.2f;
    }
}
static void sit_done(void) {
    sit_menu_gone();
    OSK_LOGI("app: the player leaves furniture %08x", (unsigned)SU.ref);
    OskQuestSys *qs = osk_quest_app_sys();
    if (qs) {
        osk_quest_anim_event(qs, 0x14u, "IdleFurnitureExit");
        osk_quest_player_plays(qs, 0);
        osk_quest_player_sits(qs, 0);
    }
    osk_actors_furn_take(0, 0);
    memset(A.player.seat_eye, 0, sizeof A.player.seat_eye);
    if (SU.own_eyes && A.camera.mode == OSK_CAMERA_THIRD) A.camera.mode = OSK_CAMERA_FIRST;
    A.camera.yaw = A.player.heading;
    A.camera.has_smooth = 0;
    memset(&SU, 0, sizeof SU);
}
/* A script has the player play an idle while he uses something: the block's and the ore's ask him to leave off that way. */
static void qcb_player_idle(void *user, u32 idle) {
    (void)user;
    if (beast_idle(idle) || ship_idle(idle)) return;
    if (SU.state == SU_LOOP || SU.state == SU_ENTER) SU.leave = 1;
}
/* A save made in a chair: he sits in it once its cell is there. */
static void sit_resume(void) {
    OskNavFurnView v;
    if (SU.state || !s_sit.active) return;
    const OskNavFurn *f = sit_furn(s_sit.furn_ref, &v);
    if (!f) return;
    int best = -1;
    f32 bd = 60.f;
    for (u32 m = 0; m < f->marker_count; m++) {
        const f32 d = fabsf(v.markers[m].pos[0] - s_sit.seat_pos[0]) + fabsf(v.markers[m].pos[1] - s_sit.seat_pos[1]);
        if (d < bd) bd = d, best = (int)m;
    }
    const int k = best >= 0 ? sit_kind(f, v.markers[best].entry & 1u ? 1u : v.markers[best].entry & 8u ? 8u : v.markers[best].entry & 4u ? 4u : 2u) : -1;
    if (k < 0 || !sit_seat_kind(k) || !osk_actors_furn_take(f->ref, (u32)best)) return;
    SU.ref = f->ref, SU.base = f->base, SU.kind = (u8)k, SU.marker = (u8)best, SU.state = SU_LOOP;
    sit_places(f, &v.markers[best], k, SU.seat, &SU.seat_h, SU.from, &SU.from_h);
    SU.own_eyes = A.camera.mode == OSK_CAMERA_FIRST, SU.w = 1.f;
    sit_play(kSit[k].loop[0]);
}
static void sit_seated(void) { /* he is in it */
    OSK_LOGI("app: the player is at furniture %08x: %.0f %.0f %.0f", (unsigned)SU.ref, (double)SU.seat[0], (double)SU.seat[1], (double)SU.seat[2]);
    OskQuestSys *qs = osk_quest_app_sys();
    const struct SitKind *k = &kSit[SU.kind];
    SU.state = SU_LOOP, SU.loop = 0, SU.wait = 0.f;
    sit_play(k->loop[0]);
    if (qs) osk_quest_player_sits(qs, SU.ref);
    if (sit_seat_kind(SU.kind)) {
        osk_sit_enter(&s_sit, SU.ref, SU.seat, SU.seat_h, SU.kind == SK_TABLE ? OSK_SIT_FURN_BENCH : OSK_SIT_FURN_CHAIR);
        osk_sit_set_entry_pos(&s_sit, SU.from);
        if (SU.own_eyes && A.camera.mode == OSK_CAMERA_THIRD) A.camera.mode = OSK_CAMERA_FIRST, A.camera.yaw = SU.seat_h, A.camera.pitch = 0.f;
    } else if (ui_row("UFRN", SU.base, &(OskRecFurn){0}, sizeof(OskRecFurn))) {
        SU.menu = 2;
    }
}
/* One frame of it; 1 = he is at it, and stands where it has him. */
static int sit_frame(const OskInput *in, f32 dt) {
    if (!SU.state) sit_resume();
    if (SU.state && CB.ok && (CB.pc.dead || osk_body_act_down(CB.pc.action))) sit_forget(); /* nobody works on who has fallen */
    if (!SU.state || dt <= 0.f) return SU.state != SU_NONE;
    f32 p[3], h = A.player.heading;
    const f32 was = h;
    memcpy(p, A.player.pos, 12);
    const f32 t0 = SU.t;
    const int ready = !CB.ok || osk_pcombat_put_away(&CB.pc); /* both hands free first */
    switch (SU.state) {
    case SU_TO: { /* on his feet to where the clip begins, and turned as it begins */
        const f32 dx = SU.from[0] - p[0], dy = SU.from[1] - p[1], d = sqrtf(dx * dx + dy * dy), v = 150.f;
        f32 dh = SU.from_h - h;
        dh -= 6.2831853f * floorf(dh / 6.2831853f + 0.5f);
        const f32 step = fminf(d, fmaxf(v, SU.far_v) * dt), turn = fminf(fabsf(dh), 5.f * dt);
        if (d > 1e-3f) p[0] += dx / d * step, p[1] += dy / d * step;
        p[2] += (SU.from[2] - p[2]) * (d > 1e-3f ? step / d : 1.f);
        if (d > 60.f) p[2] = sit_floor(p, 60.f, p[2]); /* over the ground there is */
        h += dh < 0.f ? -turn : turn;
        SU.wait += dt;
        sit_place(p, h);
        if (d > step + 0.5f) A.player.vel[0] = dx / d * step / dt, A.player.vel[1] = dy / d * step / dt;
        if ((d - step < 1.f && fabsf(dh) - turn < 0.02f && ready) || SU.wait > 4.f) {
            SU.state = SU_ENTER;
            sit_play(kSit[SU.kind].enter);
            memcpy(p, SU.from, 12), h = SU.from_h;
            if (!SU.clip) sit_seated();
        } else {
            A.camera.yaw += (h - was);
            return 1;
        }
        break;
    }
    case SU_ENTER: {
        const f32 len = sit_len(SU.clip);
        SU.t += dt;
        SU.w = fminf(1.f, SU.w + 5.f * dt);
        osk_body_clip_events(SU.clip, t0, fminf(SU.t, len), sit_event, NULL);
        sit_at(SU.clip, SU.t < len ? SU.t : 1e9f, SU.from, SU.from_h, p, &h);
        if (sit_carries(SU.kind)) { /* as the clip goes up or down, and at its end on the floor there */
            f32 all[3], ah;
            sit_at(SU.clip, 1e9f, SU.from, SU.from_h, all, &ah);
            p[2] += (SU.seat[2] - all[2]) * fminf(1.f, SU.t / len);
        } else p[2] = SU.from[2] + (SU.seat[2] - SU.from[2]) * fminf(1.f, SU.t / len);
        if (sit_once(SU.kind)) { /* the pull is all there is */
            if (!sit_carries(SU.kind) || SU.t >= len) memcpy(p, SU.seat, 12), h = SU.seat_h;
            if (SU.t > len - 0.25f) SU.w = fmaxf(0.f, (len - SU.t) * 4.f);
            if (SU.t >= len) { sit_place(p, h); sit_done(); return 1; }
        } else if (SU.t >= len) {
            memcpy(p, SU.seat, 12), h = SU.seat_h;
            sit_seated();
        }
        break;
    }
    case SU_LOOP: {
        const struct SitKind *k = &kSit[SU.kind];
        const f32 len = osk_body_clip_duration(SU.clip);
        SU.t += dt, SU.wait += dt;
        SU.w = fminf(1.f, SU.w + 5.f * dt);
        if (len > 0.f) osk_body_clip_events(SU.clip, t0, fminf(SU.t, len), sit_event, NULL);
        if (SU.t >= len) {
            SU.loop = (u8)(SU.loop + 1u < SU_LOOPS && k->loop[SU.loop + 1] ? SU.loop + 1u : 0u);
            const int was_clip = SU.clip;
            sit_play(k->loop[SU.loop]);
            if (!SU.clip) SU.clip = was_clip;
        }
        memcpy(p, SU.seat, 12), h = SU.seat_h;
        if (SU.kind == SK_MILL) { /* round and round with the beam */
            f32 q[3];
            sit_at(SU.clip, SU.t, SU.seat, SU.seat_h, q, &h);
            memcpy(p, q, 12);
        }
        if (SU.menu == 2 && (!k->cam || SU.cam >= 1.f)) SU.menu = 1, SU.wait = 0.f, IT.use_req = SU.base;
        if (SU.menu == 1 && osk_ui_live()) SU.menu = SU_MENU_UP; /* he works for as long as it is open, and then leaves off */
        if (SU.menu == SU_MENU_UP && !osk_ui_live()) SU.menu = 3;
        if (SU.kind != SK_CART && CB.ok && CB.pc.hits_taken != SU.hits) SU.leave = 1; /* struck he gets up, and a menu goes when he stands (seen in the original at a forge and a vein: a wolf's bite is enough) */
        if (SU.menu == 1 && (IT.use_req ? SU.wait > 3.f : SU.wait > 0.5f)) SU.menu = 3, IT.use_req = 0; /* no menu came */
        const int go = in && (in->lx * in->lx + in->ly * in->ly > 0.16f || (in->pressed & (OSK_BTN_TRIANGLE | (sit_seat_kind(SU.kind) ? 0u : OSK_BTN_CROSS | OSK_BTN_CIRCLE))));
        if (SU.menu == 3 || SU.leave || (go && !SU.menu && SU.wait > 0.35f)) sit_begin_exit();
        break;
    }
    case SU_EXIT: {
        const f32 len = SU.clip ? osk_body_clip_duration(SU.clip) : 0.25f;
        SU.t += dt;
        if (SU.clip) {
            osk_body_clip_events(SU.clip, t0, fminf(SU.t, len), sit_event, NULL);
            sit_at(SU.clip, SU.t, SU.seat, SU.seat_h, p, &h);
        } else memcpy(p, SU.seat, 12), h = SU.seat_h;
        p[2] = SU.seat[2] + (SU.end[2] - SU.seat[2]) * fminf(1.f, SU.t / len);
        if (SU.t > len - 0.25f) SU.w = fmaxf(0.f, (len - SU.t) * 4.f);
        if (SU.t >= len) {
            sit_place(SU.end, SU.end_h);
            sit_done();
            return 1;
        }
        break;
    }
    default: break;
    }
    sit_place(p, h);
    { /* his eyes: with the head of the clip */
        f32 m[12];
        if (sit_seat_kind(SU.kind) && SU.clip && osk_body_clip_bone(SU.clip, "NPC Head [Head]", SU.t, m)) {
            const f32 e[3] = {m[3], m[7], m[11] + 6.f}, k = SU.w * (A.player.height_scale > 0.f ? A.player.height_scale : 1.f);
            const f32 stand[3] = {0.f, 0.f, A.settings.eye_height};
            for (int i = 0; i < 3; i++) A.player.seat_eye[i] = stand[i] * (1.f - k) + e[i] * k;
        }
    }
    if (SU.state != SU_LOOP && A.camera.mode == OSK_CAMERA_THIRD) A.camera.yaw += h - was;
    return 1;
}
/* After the camera's own update: the clip's camera, where the graph starts it. */
static void sit_camera(f32 dt) {
    const int on = SU.state >= SU_ENTER && SU.state <= SU_LOOP && kSit[SU.kind].cam && SU.menu != 3 && !SU.leave;
    SU.cam = on ? fminf(1.f, SU.cam + dt * 1.2f) : fmaxf(0.f, SU.cam - dt * 1.6f);
    f32 m[12];
    if (SU.cam <= 0.f || !SU.state || A.camera.mode != OSK_CAMERA_THIRD || !osk_body_clip_bone(SU.clip, "Camera3rd [Cam3]", SU.t, m)) return;
    const f32 c = cosf(A.player.heading), s = sinf(A.player.heading), w = SU.cam * SU.cam * (3.f - 2.f * SU.cam);
    const f32 at[3] = {A.player.pos[0] + m[3] * c + m[7] * s, A.player.pos[1] - m[3] * s + m[7] * c, A.player.pos[2] + m[11]};
    const f32 f[3] = {m[1], m[5], m[9]}; /* it looks along its y */
    f32 yaw = A.player.heading + atan2f(f[0], f[1]) - A.camera.yaw;
    const f32 pitch = asinf(f[2] < -1.f ? -1.f : f[2] > 1.f ? 1.f : f[2]);
    yaw -= 6.2831853f * floorf(yaw / 6.2831853f + 0.5f);
    for (int i = 0; i < 3; i++) A.camera.pos[i] += (at[i] - A.camera.pos[i]) * w;
    SU.look_yaw = A.camera.yaw, SU.look_pitch = A.camera.pitch, SU.looks = 1;
    A.camera.yaw += yaw * w, A.camera.pitch += (pitch - A.camera.pitch) * w;
}
static void sit_camera_back(void) { /* before the next frame's look: the player's own angles again */
    if (SU.looks) A.camera.yaw = SU.look_yaw, A.camera.pitch = SU.look_pitch, SU.looks = 0;
}

/* The seat the crosshair is on. */
static struct { u32 ref, base; char prompt[OSK_PROMPT_LEN]; } s_seat;
static void sit_aim(const OskFrameView *v) {
    memset(&s_seat, 0, sizeof s_seat);
    if (SU.state || s_sit.active || s_use.ref || IT.target.type != OSK_WTARGET_NONE || DR.target || DR.phase != OSK_APP_TRANSITION_NONE || A.camera.mode == OSK_CAMERA_FREE ||
        app_paused() || osk_dialogue_active() || s_bot || s_mount.active || QG.riding || (CB.ok && CB.pc.dead))
        return;
    f32 eye[3], fwd[3];
    OskRayHit hit;
    aim_ray(v, fwd, eye);
    const f32 reach = fmaxf(A.settings.activate_length, 170.f);
    if (s_use_ray.set) { /* use_frame has just looked along the same ray */
        if (!s_use_ray.hit || s_use_ray.at.distance > reach) return;
        hit = s_use_ray.at;
    } else if (!osk_collision_raycast(A.col, eye, fwd, reach, &hit)) return;
    const u32 at = hit_ref(&hit, NULL);
    OskNavFurnView fv[64];
    const u32 n = osk_nav_furniture(A.player.pos, 300.f, 1u << OSK_FURN_CHAIR | 1u << OSK_FURN_BENCH, fv, 64);
    const OskNavFurn *f = NULL;
    for (u32 i = 0; at && i < n && !f; i++)
        if (fv[i].furn->ref == at)
            for (u32 m = 0; m < fv[i].furn->marker_count && !f; m++)
                if (sit_is_seat(fv[i].furn, &fv[i].markers[m])) f = fv[i].furn;
    if (!f) return;
    OskActorPick pk;
    if (osk_actors_pick(eye, fwd, 200.f, OSK_ACTOR_PICK_CONE, &pk) && pk.dist < hit.distance + 16.f) return;
    char name[OSK_NAME_LEN] = "";
    form_name(f->base, name, sizeof name);
    s_seat.ref = f->ref, s_seat.base = f->base;
    snprintf(s_seat.prompt, sizeof s_seat.prompt, "%s\n%s", ui_text("sSit", "Sit"), name);
}
static void sit_press(void) {
    if (!s_seat.ref || !(IT.in.pressed & OSK_BTN_CROSS)) return;
    IT.in.pressed &= ~(u32)OSK_BTN_CROSS;
    if (osk_quest_app_sys() && !osk_quest_activate(osk_quest_app_sys(), s_seat.ref, 0x14u)) return; /* its scripts may have it (they hand it back) */
    (void)sit_use(s_seat.ref, s_seat.base);
}
