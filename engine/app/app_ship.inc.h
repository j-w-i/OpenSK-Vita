/* The ship to Solstheim, the first time (part of app.c; quest 04018b0f's FirstTimeTravel). The script puts the player at a marker
 * on the deck of the ship in Raven Rock's harbour, takes that ship away, plays IdleDLC02BoatRide and waits for its event
 * BoatRideFadeOut. The idle carries the eye, and a ship with it (animobjectboat.nif: the harbour's ship again, hung on the
 * clip's NPC COM), from out at sea to that marker. Without it he hung over the water where the ship had been, and could not move.
 * Here the harbour's own ship goes along the clip (player_moves.osk), and the eye is the clip's camera bone. He himself stays
 * where the script put him, as in the original. */
#define SHIP_IDLE 0x03A63Fu      /* of Dragonborn.esm: IdleDLC02BoatRide */
#define SHIP_REF 0x016FE2u       /* ... the ship in the harbour */
#define SHIP_QUEST 0x018B0Fu     /* ... DLC2DialogueRavenRock, whose script it is */
#define SHIP_MARKER 0x03A9E6u    /* ... where it puts him */
#define SHIP_HEADING 1.0397f    /* ... and how that marker lies */
#define SHIP_IDLE_STOP 0x10D9EEu /* IdleStop_Loose */
#define SHIP_CLIP OSK_BODY_CLIP_1ST "dlc02/idledlc02boatride"
#define SHIP_FADE_OUT_S 31.677f  /* the graph's event in the clip (0_master.hkx: hkbClipTriggerArray) */
#define SHIP_ASHORE_S 10.f       /* [ASSUMED] at the longest: until the harbour's ship has its deck again */
static const f32 kShipHangs[3] = {92.9f, 0.f, -230.f}; /* animobjectboat.nif against shiplongboat01.nif, the same model */
static struct {
    u32 ref;          /* 0: no journey */
    int clip;
    u8 ashore, shown;
    f32 t, at[3], heading;
    f32 yaw, pitch;   /* the player's own view, under the clip's */
} SEA;
static u8 s_ship_look; /* a game was loaded (or he was taken elsewhere): is he on that journey? */
static void ship_over(void) {
    if (SEA.shown) A.camera.yaw = SEA.yaw, A.camera.pitch = SEA.pitch, A.camera.roll = 0.f, A.camera.has_smooth = 0;
    memset(&SEA, 0, sizeof SEA);
}
static void ship_forget(void) { ship_over(), s_ship_look = 1; }
static int ship_idle(u32 idle) { /* Actor.PlayIdle on the player; 1 = it was about this */
    if (SEA.ref && !SEA.ashore && idle == SHIP_IDLE_STOP) {
        SEA.ashore = 1, SEA.t = 0.f;
        return 1;
    }
    if ((idle & 0xFFFFFFu) != SHIP_IDLE || !(idle >> 24)) return 0;
    const int clip = osk_body_clip(SHIP_CLIP);
    if (!clip) return 0; /* data without the add-on's clips */
    ship_over(), s_ship_look = 0;
    SEA.ref = (idle & 0xFF000000u) | SHIP_REF;
    SEA.clip = clip;
    memcpy(SEA.at, A.player.pos, sizeof SEA.at);
    SEA.heading = A.player.heading;
    OSK_LOGI("app: by ship %08x to (%.0f %.0f %.0f), %.1f s", (unsigned)SEA.ref, (double)SEA.at[0], (double)SEA.at[1], (double)SEA.at[2], (double)osk_body_clip_duration(clip));
    return 1;
}
/* WaitForAnimationEvent on the player: how long until then (ms), 0 = nothing of this. */
static int ship_waits(const char *event) {
    return SEA.ref && !SEA.ashore && !strcasecmp(event, "BoatRideFadeOut") && SEA.t < SHIP_FADE_OUT_S ? (int)((SHIP_FADE_OUT_S - SEA.t) * 1000.f) + 1 : 0;
}
/* The game saves as he comes to the ship, and the script goes on from there after a load: so does the journey. */
static void ship_resume(void) {
    s_ship_look = 0;
    OskQuestSys *qs = osk_quest_app_sys();
    OskScriptVM *vm = qs ? osk_quest_vm(qs) : NULL;
    for (u32 file = 1; vm && file < 8; file++) {
        OskScriptValue on, talks;
        f32 at[3];
        u32 world, cell;
        const u32 q = file << 24 | SHIP_QUEST;
        if (osk_script_form_get_var(vm, q, 0, osk_script_name(vm, "::RidingTheBoat_var"), &on) != OSK_OK || !on.v.i) continue;
        if (!osk_quest_ref_editor_place(qs, file << 24 | SHIP_MARKER, at, &world, &cell) || world != DR.cur_world || fabsf(at[0] - A.player.pos[0]) + fabsf(at[1] - A.player.pos[1]) > 200.f) continue;
        memcpy(A.player.pos, at, sizeof at);
        A.player.heading = SHIP_HEADING;
        if (!ship_idle(file << 24 | SHIP_IDLE)) continue;
        /* seven seconds in, the script goes on to wait for the harbour */
        if (osk_script_form_get_var(vm, q, 0, osk_script_name(vm, "::GjalundShouldTalk_var"), &talks) == OSK_OK && talks.v.i) SEA.t = 7.f;
        return;
    }
}
/* A frame of it; 1 = he stands where he was put. */
static int ship_frame(f32 dt) {
    if (s_ship_look && DR.phase != OSK_APP_TRANSITION_FADE_OUT) ship_resume();
    if (!SEA.ref) return 0;
    osk_player_place(&A.player, SEA.at, SEA.heading);
    A.player.grounded = 1;
    if (DR.phase == OSK_APP_TRANSITION_LOADING) return 1;
    const f32 was = SEA.t;
    SEA.t += dt;
    OskQuestSys *qs = osk_quest_app_sys();
    if (!SEA.ashore) {
        if (was < SHIP_FADE_OUT_S && SEA.t >= SHIP_FADE_OUT_S && qs) osk_quest_anim_event(qs, 0x14u, "BoatRideFadeOut");
        if (SEA.t >= osk_body_clip_duration(SEA.clip)) SEA.ashore = 1, SEA.t = 0.f;
    } else if (SEA.t > SHIP_ASHORE_S || !qs || !(osk_quest_player_controls(qs) & OSK_QCTL_MOVEMENT)) ship_over();
    return 1;
}
/* Something in the clip, as the world has it: m is its place as seen from the clip's root, if `bone` its bone's. */
static int ship_bone(const char *bone, f32 m[12]) {
    f32 b[12], go[3], turn;
    if (!osk_body_clip_bone(SEA.clip, bone, SEA.t, b)) return 0;
    osk_body_clip_root(SEA.clip, SEA.t, go, &turn);
    const f32 c = cosf(SEA.heading), s = sinf(SEA.heading);
    for (int k = 0; k < 4; k++) m[k] = c * b[k] + s * b[4 + k], m[4 + k] = c * b[4 + k] - s * b[k], m[8 + k] = b[8 + k];
    for (int k = 0; k < 3; k++) m[k * 4 + 3] += SEA.at[k];
    return 1;
}
/* The ship, for the list of what scripts moved. */
static int ship_moved(OskWorldMovedRef *r) {
    f32 m[12];
    if (!SEA.ref || SEA.ashore || !ship_bone("NPC Root [Root]", m)) return 0;
    const f32 turn = atan2f(m[1], m[5]); /* (round the up axis, clockwise, as a placement's) */
    f32 com[12];
    if (!ship_bone("NPC COM [COM ]", com)) return 0;
    r->form_id = SEA.ref;
    for (int k = 0; k < 3; k++) r->pos[k] = com[k * 4 + 3] + com[k * 4] * kShipHangs[0] + com[k * 4 + 1] * kShipHangs[1] + com[k * 4 + 2] * kShipHangs[2];
    r->rot[0] = r->rot[1] = 0.f, r->rot[2] = turn;
    return 1;
}
static void ship_camera_back(void) { /* before the next frame's look: the player's own angles again */
    if (SEA.shown) A.camera.yaw = SEA.yaw, A.camera.pitch = SEA.pitch, A.camera.roll = 0.f, SEA.shown = 0;
}
static void ship_camera(void) {
    f32 m[12];
    if (!SEA.ref || SEA.ashore || !ship_bone("Camera1st [Cam1]", m)) return;
    SEA.yaw = A.camera.yaw, SEA.pitch = A.camera.pitch, SEA.shown = 1;
    A.camera.mode = OSK_CAMERA_FIRST;
    camera_face((const f32[3]){m[0], m[4], m[8]}, (const f32[3]){m[1], m[5], m[9]});
    for (int k = 0; k < 3; k++) A.camera.pos[k] = m[k * 4 + 3];
    A.camera.has_smooth = 0;
}
