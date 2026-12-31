/* The player on horseback. Included by app.c.
 * engine/game/mount.c moves the horse and says what horse and rider do; engine/actor shows the horse so, player_body.c the rider.
 * Here: getting on and off, the view, what is heard, whose horse it is, blows and falls. */
#define MOUNT_REACH_WAIT 1.5f   /* seconds the clips may take to be read; after that he is up without them */
#define MOUNT_AWAITED 120u      /* frames */
#define MOUNT_PIVOT_Z 145.f     /* the view turns about this height over the horse's feet */
#define MOUNT_CAM_BACK 300.f    /* INI fOverShoulderHorseAddY -300, fOverShoulderHorsePosX 0, PosZ 0: farther back than on foot */
#define MOUNT_AIM_BACK 150.f    /* ... with a weapon out, a bow or not: fOverShoulderRangedMountedAddY -150, PosZ 90 */
#define MOUNT_AIM_UP 90.f
#define MOUNT_CAM_S 0.5f        /* INI iHorseTransitionMillis 500 */
#define MOUNT_LOOK_UP 0.4363f   /* INI fHorseMaxUpwardPitch 25 degrees, fMountedMaxLookingDown 30 */
#define MOUNT_LOOK_DOWN 0.5236f
#define MOUNT_SINKS_S 0.7f      /* it dies: he goes down with it so long, then he is thrown (seen in the original) */
#define MOUNT_LIES_S 1.0f

static struct {
    u32 want;          /* he is about to get on this one: its clips are being read */
    f32 want_t;
    f32 cam_t;         /* how far the view has gone over to the horse's */
    f32 cam_from[2];   /* its yaw and pitch as he got on */
    f32 aim;           /* 0..1: his weapon is out */
    f32 dist, up;
    f32 saddle[12];
    f32 dying;         /* it is dead: so long */
    u8 left, have_saddle, at_once, staggered, warned;
} MT;

/* Whose is it? 1 = getting on it is stealing. (Its owner is the reference's: a stable's faction, somebody's horse.) */
static int mount_is_stealing(u32 horse) { return is_owned(horse, 0); }
/* The horse the game calls the player's: the last one ridden that is the player's own or nobody's. A stolen one never is. */
static u32 mount_own(void) {
    OskQuestSys *qs = osk_quest_app_sys();
    const u32 h = osk_quest_last_horse(qs);
    if (!h || (!mount_is_stealing(h) && !osk_quest_ref_dead(qs, h))) return h;
    osk_quest_set_last_horse(qs, 0);
    return 0;
}
static int mount_steps(void) { return s_mount.active && s_mount.phase != OSK_MOUNT_RIDES; }

/* What its records say: stamina at its level, the sprint's price (fSprintStaminaDrainMult 7 a second, and 2 % of that for each
 * unit of weight its rider wears), its size. */
static void mount_horse_values(u32 horse) {
    OskActorState as;
    OskQuestActorStats st;
    OskQuestSys *qs = osk_quest_app_sys();
    const int have = osk_actors_get(horse, &as) && qs && osk_quest_actor_stats(qs, horse, as.npc_id, &st);
    osk_mount_set_horse(&s_mount, have ? st.stamina : 0.f, 7.f * (1.f + 0.02f * A.player.equip_weight), as.scale > 0.f ? as.scale : 1.f);
}

static void mount_seated(u32 horse) {
    if (osk_quest_app_sys() && !mount_is_stealing(horse)) osk_quest_set_last_horse(osk_quest_app_sys(), horse);
    osk_quest_horse_ridden(osk_quest_app_sys(), horse);
    s_mount_prev_cam = A.camera.mode;
    if (A.camera.mode == OSK_CAMERA_FIRST) A.camera.mode = OSK_CAMERA_THIRD, A.camera.distance = 0.f;
    MT.want = 0;
    MT.cam_t = MT.aim = 0.f;
    MT.cam_from[0] = A.camera.yaw, MT.cam_from[1] = A.camera.pitch;
    MT.dist = A.camera.zoom, MT.up = 0.f;
    MT.have_saddle = MT.staggered = 0, s_eyes_again = 0;
    MT.dying = 0.f;
    A.player.sneaking = 0;
    osk_mount_set_settings(&s_mount, &A.settings);
}

/* CROSS on a horse. */
static void mount_begin(u32 horse) {
    if (MT.want == horse) return;
    MT.want = horse, MT.want_t = 0.f;
}
/* Once a frame on foot: up as soon as both can be shown. */
static void mount_wait(f32 dt) {
    OskActorState as;
    if (s_eyes_again && !osk_body_act_down(CB.pc.action)) {
        s_eyes_again = 0;
        if (A.camera.mode == OSK_CAMERA_THIRD && !s_mount.active) A.camera.mode = OSK_CAMERA_FIRST;
    }
    if (!MT.want || s_mount.active) { MT.want = 0; return; }
    if (!osk_actors_get_loaded(MT.want, &as) || as.dead || CB.pc.dead || DR.phase != OSK_APP_TRANSITION_NONE) { MT.want = 0; return; }
    const int all = osk_actors_ride_load(MT.want) & osk_body_ride_load(CB.pc.weapon_drawn);
    MT.want_t += dt;
    if (!all && MT.want_t < MOUNT_REACH_WAIT) return;
    const f32 dx = as.pos[0] - A.player.pos[0], dy = as.pos[1] - A.player.pos[1];
    const u32 horse = MT.want;
    MT.want = 0;
    if (dx * dx + dy * dy > 350.f * 350.f) return; /* one of them walked off */
    world_sys_ensure();
    const int steals = mount_is_stealing(horse);
    osk_mount_set_settings(&s_mount, &A.settings);
    if (!osk_mount_enter(&s_mount, horse, as.pos, as.heading)) return;
    osk_mount_climb(&s_mount);
    mount_horse_values(horse);
    mount_seated(horse);
    MT.at_once = 0;
    cb_named_sound("NPCHorseMount", as.pos);
    if (steals) {
        osk_stat_add("Horses Stolen", 1);
        app_crime_report_witnessed(app_current_hold(), OSK_CRIME_HORSE_THEFT, 0, 0);
    }
    OSK_LOGI("app: gets on horse %08x%s", (unsigned)horse, steals ? " (stolen)" : "");
}
/* A save made on horseback: up again once the horse is here. */
static void mount_resume_frame(void) {
    const int ready = DR.phase == OSK_APP_TRANSITION_NONE || DR.phase == OSK_APP_TRANSITION_FADE_IN || (DR.phase == OSK_APP_TRANSITION_LOADING && DR.solid_us);
    const u32 horse = ready && s_world_sys_inited ? osk_mount_pending(&s_mount) : 0;
    OskActorState as;
    if (!horse || !osk_actors_get_loaded(horse, &as) || as.dead) return;
    const f32 dx = as.pos[0] - A.player.pos[0], dy = as.pos[1] - A.player.pos[1], dz = as.pos[2] - A.player.pos[2];
    osk_mount_set_settings(&s_mount, &A.settings);
    if (dx * dx + dy * dy + dz * dz > 256.f * 256.f || !osk_mount_resume(&s_mount, A.player.pos)) return;
    mount_horse_values(horse);
    mount_seated(horse);
    MT.at_once = 1, MT.cam_t = 1.f;
    OSK_LOGI("app: on horse %08x again", (unsigned)horse);
}

/* Horses left somewhere that are not (or no longer) the player's walk home by their packages while they can be seen; out of
 * sight nobody walks them, so they are there. */
static void mount_strays(void) {
    static u32 wait;
    OskQuestSys *qs = osk_quest_app_sys();
    u32 h[8];
    OskActorState as;
    if (++wait % 64u || !qs || DR.phase != OSK_APP_TRANSITION_NONE) return;
    const u32 n = osk_quest_horses_astray(qs, h, 8);
    for (u32 i = 0; i < n; i++)
        if (h[i] != s_mount.horse_ref && !osk_actors_get_loaded(h[i], &as)) osk_quest_horse_goes_home(qs, h[i], DR.interior ? NULL : A.player.pos, DR.cur_world, 9000.f);
}

/* The loading screen stays until a horse that was ridden here is there to be ridden on; not for long, it may never come. */
static int mount_awaited(void) {
    OskActorState as;
    const u32 h = osk_mount_pending(&s_mount);
    return h && DR.horse_frames++ < MOUNT_AWAITED && !osk_quest_ref_dead(osk_quest_app_sys(), h) && !(osk_actors_get_loaded(h, &as) && as.dead);
}

static void mount_on_foot(u32 horse) {
    if (s_mount_prev_cam == OSK_CAMERA_FIRST && A.camera.mode == OSK_CAMERA_THIRD) A.camera.mode = OSK_CAMERA_FIRST;
    A.camera.has_smooth = 0;
    osk_body_set_riding(0, 0);
    if (horse) osk_actors_set_directive(horse, NULL);
}
/* On foot: at `at` (NULL: wherever he is put next). */
static void mount_over(const f32 *at) {
    if (!s_mount.active) return;
    const f32 h = s_mount.heading;
    osk_mount_exit(&s_mount, NULL);
    if (at) osk_player_place(&A.player, at, h);
    mount_on_foot(s_mount.horse_ref);
}
static void mount_off_now(void) {
    f32 at[3];
    if (!s_mount.active) return;
    osk_mount_side(&s_mount, A.col, A.settings.radius, A.settings.height, at);
    mount_over(at);
}
/* Taken elsewhere on horseback (a script's MoveTo, jail, a map marker): off the horse first, it stays where it is. */
static void mount_left(void) { MT.want = 0; mount_over(NULL); }

/* Locked up, or in at a cave's mouth: the player's horse goes to where horses wait in this place, if there is such a spot. */
static void mount_to_marker(void) {
    OskQuestSys *qs = osk_quest_app_sys();
    const u32 h = qs ? mount_own() : 0;
    if (!h) return;
    mount_left();
    osk_quest_to_horse_marker(qs, h, osk_quest_player_location(qs));
}
/* Fast travel (TESV.exe 0x745860). Within one world the rider arrives in the saddle; the player's horse when it is not under
 * them goes to the place's horse marker, or without one stands 128 to their right. To another world the rider goes on foot and
 * the horse to the marker; without one it stays where it is. */
static void mount_travels(u32 world, u32 cell, const f32 pos[3], f32 heading) {
    OskQuestSys *qs = osk_quest_app_sys();
    const u32 here = DR.interior ? 0 : DR.cur_world, own = qs ? mount_own() : 0;
    const u32 under = s_mount.active && MT.dying <= 0.f ? s_mount.horse_ref : 0;
    u32 w = 0, c = 0, loc = 0;
    f32 p[3];
    MT.want = 0;
    if (own && osk_quest_ref_position(qs, own, p, &w, &c) && c) w = 0;
    const int along = w ? w == world : here == world;
    if (!under || !along || cell || !here) {
        mount_left();
        osk_mount_carry(&s_mount, NULL, 0.f);
    }
    if (!qs || cell || !here || !world || !(own || under)) return;
    loc = q3_location(NULL, pos, world, 0);
    if (!loc) loc = osk_quest_exterior_location(qs, world, (s32)floorf(pos[0] / OSK_CELL_SIZE), (s32)floorf(pos[1] / OSK_CELL_SIZE));
    if (!along) {
        osk_quest_to_horse_marker(qs, own ? own : under, loc);
        return;
    }
    if (own && own != under && !osk_quest_to_horse_marker(qs, own, loc)) {
        const f32 at[3] = {pos[0] + 128.f * cosf(heading), pos[1] - 128.f * sinf(heading), pos[2]};
        osk_quest_ref_place(qs, own, at, heading, world, 0);
    }
    if (under && osk_mount_carry(&s_mount, pos, heading)) {
        mount_on_foot(under);
        osk_quest_ref_place(qs, under, pos, heading, world, 0);
    }
}

/* The horse as an actor this frame (qg_directives). 0: he does not ride. */
static u32 mount_directive(OskActorDirective *ad) {
    if (!s_mount.active || !s_mount.horse_ref || MT.dying > 0.f) return 0;
    memset(ad, 0, sizeof *ad);
    ad->kind = 4;
    memcpy(ad->goal, s_mount.pos, 12);
    ad->heading = s_mount.heading;
    ad->still = !s_mount.grounded;
    ad->ride = &s_mount.anim.pose;
    return s_mount.horse_ref;
}

static void mount_hoof(void *user, const char *event) {
    (void)user;
    OskActorHeard o;
    if (!osk_actors_heard(s_mount.horse_ref, &o)) return;
    osk_strike_step(osk_strike_feet(osk_strike_race(o.race), o.shod), s_mount.gait >= OSK_HORSE_GAIT_GALLOP, event, osk_strike_ground(A.col, s_mount.pos), s_mount.pos, 1.f);
}

/* The horse came down: what it does to it (fJumpFallHeightMinNPC; its rider is not hurt). */
static void mount_landed(f32 fell) {
    OskCombatant *h = osk_combatant_get(s_mount.horse_ref);
    const f32 hurt = osk_combat_fall_damage(fell, 1, &CB.gmst);
    if (!h || !(hurt > 0.f)) return;
    h->av.cur[OSK_AV_HEALTH] -= hurt;
    OSK_LOGI("app: the horse falls %.0f: %.0f damage, %.0f left", (double)fell, (double)hurt, (double)h->av.cur[OSK_AV_HEALTH]);
    if (h->av.cur[OSK_AV_HEALTH] <= 0.f) cb_out_of_health(h);
}

/* One frame in the saddle, instead of the player's own steps. */
static void mount_frame(const OskInput *in, f32 dt) {
    const u32 horse = s_mount.horse_ref;
    OskActorState as;
    const int here = osk_actors_get_loaded(horse, &as);
    if (here && !CB.pc.dead && (as.dead || osk_actors_is_dead(horse)) && MT.dying < MOUNT_SINKS_S) { /* it sinks down with him */
        MT.dying += dt;
        A.player.accumulator = 0.f, A.player.vel[0] = A.player.vel[1] = A.player.vel[2] = 0.f;
        return;
    }
    if (!here || as.dead || CB.pc.dead || osk_actors_is_dead(horse)) { /* it falls under him: thrown off */
        const int thrown = !CB.pc.dead && here, eyes = s_mount_prev_cam == OSK_CAMERA_FIRST;
        if (thrown) {
            const f32 at[3] = {s_mount.body.pos[0], s_mount.body.pos[1], s_mount.body.pos[2] + 2.f};
            if (eyes) s_mount_prev_cam = OSK_CAMERA_THIRD, s_eyes_again = 1;
            mount_over(at);
            osk_player_dash(&A.player, s_mount.heading - 1.5708f, 220.f, 0.5f); /* to its side */
            osk_pcombat_knock_down(&CB.pc, 0.4f, MOUNT_LIES_S);
            osk_camera_shake_add(&A.camera, 0.5f, 0.4f);
        } else mount_off_now();
        OSK_LOGI("app: off horse %08x: %s", (unsigned)horse, !here ? "it is gone" : CB.pc.dead ? "he is dead" : "it is dead");
        return;
    }
    if (A.camera.mode == OSK_CAMERA_FIRST) A.camera.mode = OSK_CAMERA_THIRD; /* there is no other view of it */
    static OskBlocker blk[32];
    OskInput fin;
    const OskInput *mv = combat_filter_input(in, &fin);
    OskMountInput mi;
    memset(&mi, 0, sizeof mi);
    if (mv) {
        mi.right = mv->lx;
        mi.forward = A.settings.stick_y_down_positive ? -mv->ly : mv->ly;
        mi.walk = (mv->buttons & A.settings.btn_walk) != 0 || A.player.overencumbered;
        mi.sprint = in && (in->buttons & A.settings.btn_sprint) != 0;
        mi.jump = (mv->pressed & A.settings.btn_jump) != 0;
        if ((mv->pressed & OSK_BTN_CROSS) && osk_mount_alight(&s_mount)) cb_named_sound("NPCHorseDismount", s_mount.pos);
    }
    mi.aim_yaw = A.camera.yaw;
    if (osk_combatant_get(horse)) { /* a blow against the horse is felt */
        const int st = osk_combatant_staggered(osk_combatant_get(horse));
        if (st && !MT.staggered) osk_mount_stagger(&s_mount, 1);
        MT.staggered = (u8)(st != 0);
    }
    mi.blockers = blk, mi.blocker_count = player_blockers(blk, 32);
    osk_mount_update(&s_mount, &mi, dt, A.col, mount_hoof, NULL);
    if (s_mount.events & OSK_MOUNT_EV_LAND) mount_landed(s_mount.fell);
    if (s_mount.events & OSK_MOUNT_EV_OFF) {
        mount_off_now();
        return;
    }
    memcpy(A.player.prev_pos, s_mount.pos, 12);
    memcpy(A.player.pos, s_mount.pos, 12);
    memcpy(A.player.vel, s_mount.vel, 12);
    A.player.heading = s_mount.heading;
    A.player.grounded = 1; /* (he sits: no fall of his own) */
    A.player.swimming = A.player.sprinting = A.player.jumped = 0;
    A.player.fall_peak_z = s_mount.pos[2];
    A.player.accumulator = 0.f;
}

/* The view: fixed as the horse turns under it, dragged along when it goes and it would be more than fHorseMaxAngleBeforeTurn from behind. */
static void mount_camera(f32 dt) {
    if (!s_mount.active || A.camera.mode != OSK_CAMERA_THIRD) return;
    OskCamera *c = &A.camera;
    if (!c->vanity_active) {
        if (MT.cam_t < 1.f) {
            MT.cam_t += dt / MOUNT_CAM_S;
            const f32 k = MT.cam_t < 1.f ? MT.cam_t * MT.cam_t * (3.f - 2.f * MT.cam_t) : 1.f;
            c->yaw = wrapf_pi(MT.cam_from[0] + wrapf_pi(s_mount.heading - MT.cam_from[0]) * k);
            c->pitch = MT.cam_from[1] * (1.f - k);
        }
        const f32 off = s_mount.speed > 1.f ? wrapf_pi(c->yaw - s_mount.heading) : 0.f; /* (all the way round it while it stands) */
        if (off > OSK_HORSE_CAMERA_ARC) c->yaw = wrapf_pi(s_mount.heading + OSK_HORSE_CAMERA_ARC);
        else if (off < -OSK_HORSE_CAMERA_ARC) c->yaw = wrapf_pi(s_mount.heading - OSK_HORSE_CAMERA_ARC);
        c->pitch = c->pitch > MOUNT_LOOK_UP ? MOUNT_LOOK_UP : c->pitch < -MOUNT_LOOK_DOWN ? -MOUNT_LOOK_DOWN : c->pitch;
    }
    const f32 k = dt / MOUNT_CAM_S < 1.f ? dt / MOUNT_CAM_S : 1.f, to = CB.pc.weapon_drawn ? 1.f : 0.f;
    MT.aim += to > MT.aim ? fminf(k, to - MT.aim) : -fminf(k, MT.aim - to);
    const f32 a = MT.aim * MT.aim * (3.f - 2.f * MT.aim), on = fminf(MT.cam_t, 1.f), near_ = fminf(c->zoom, 150.f);
    const f32 pivot[3] = {s_mount.pos[0], s_mount.pos[1], s_mount.pos[2] + MOUNT_PIVOT_Z * s_mount.scale};
    osk_camera_ride(c, pivot, 0.f, MOUNT_AIM_UP * a, near_ + (MOUNT_CAM_BACK + (MOUNT_AIM_BACK - MOUNT_CAM_BACK) * a) * on, A.col, dt);
}

/* What the body needs to know (after the actors' poses of this frame are there). */
static void mount_body(OskBodyFrame *bf) {
    static OskBodyRide r;
    if (!s_mount.active) return;
    f32 sat[12];
    memcpy(sat, MT.saddle, sizeof sat);
    if (osk_actors_saddle(s_mount.horse_ref, MT.saddle)) {
        if (MT.dying > 0.f && MT.have_saddle) /* (it rolls over; he sinks with it, upright) */
            for (int i = 0; i < 12; i++) if (i % 4 != 3) MT.saddle[i] = sat[i];
        MT.have_saddle = 1;
    }
    else if (!MT.have_saddle) { /* not a pose of it yet: where the bone is when it stands */
        static const f32 kSaddle[12] = {1.f, 0.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 0.f, 1.f, OSK_HORSE_SADDLE_HEIGHT};
        memcpy(MT.saddle, kSaddle, sizeof MT.saddle);
    }
    r.pose = &s_mount.anim.pose;
    memcpy(r.pos, s_mount.pos, 12);
    r.heading = s_mount.heading;
    memcpy(r.saddle, MT.saddle, sizeof r.saddle);
    r.at_once = MT.at_once;
    bf->ride = &r;
    bf->speed = 0.f, bf->grounded = 1, bf->jumped = bf->sprinting = bf->swimming = bf->sneaking = 0;
}
/* Before an action starts: in the saddle, and which side of the horse a blow goes to: the one he looks to. */
static void mount_fight(void) {
    const u32 a = CB.pc.action;
    if (a != OSK_BODY_ACT_ATTACK_R && a != OSK_BODY_ACT_ATTACK_L && a != OSK_BODY_ACT_POWER) MT.left = wrapf_pi(A.camera.yaw - s_mount.heading) < 0.f;
    osk_body_set_riding(s_mount.active, osk_mount_in_saddle(&s_mount) && MT.left);
}
