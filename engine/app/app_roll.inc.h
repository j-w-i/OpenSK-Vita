/* Included by app.c. Silent Roll (SneakSprintStartRoll, IDLE 001050F4): the sprint button while he sneaks forward. Without the
 * perk it does nothing there; with it he rolls as far as the clip's root goes, still sneaking, and nothing else until he is up.
 * Once for each press, and not from standing still; it costs what sprinting costs for as long (the original, measured). */
#define ROLL_CLIP "sneakrun_forwardroll"
static struct {
    int asked, clip, clip1;
    u8 on, want;
    f32 t;
} s_roll;

/* What he may press meanwhile; and whether he wants to roll (before osk_pcombat_filter_input) */
static void roll_input(OskInput *in) {
    const f32 fwd = A.settings.stick_y_down_positive ? -in->ly : in->ly, far = sqrtf(in->lx * in->lx + in->ly * in->ly);
    s_roll.want = (u8)((in->pressed & A.settings.btn_sprint) != 0 && far > A.settings.stick_deadzone && fwd > 0.7f * far); /* (as for a sprint) */
    if (!s_roll.on) return;
    const u32 no = A.settings.btn_jump | A.settings.btn_sneak | A.settings.btn_attack | A.settings.btn_block | A.settings.btn_ready | A.settings.btn_shout;
    in->pressed &= ~no, in->buttons &= ~no;
}
/* After osk_pcombat_sync_player: the clip carries him instead of the stick. */
static void roll_frame(f32 dt) {
    OskPlayer *p = &A.player;
    const int can = p->sneaking && p->grounded && !p->swimming && !p->overencumbered && !CB.pc.dead && !s_mount.active && !sit_busy() && !beast_on() &&
                    CB.pc.action == OSK_BODY_ACT_NONE;
    const int want = s_roll.want;
    s_roll.want = 0;
    if (!s_roll.on) {
        if (!can || !osk_app_has_perk(OSK_PERK_SILENT_ROLL)) { s_roll.asked = 0; return; }
        if (!s_roll.asked) s_roll.asked = osk_body_clip_ask(ROLL_CLIP) != 0; /* read while he creeps about, not when he rolls */
        if (!want || CB.pc.av.cur[OSK_AV_STAMINA] < 1.f || !(s_roll.clip = osk_body_clip(ROLL_CLIP))) return;
        s_roll.clip1 = osk_body_clip(OSK_BODY_CLIP_1ST ROLL_CLIP);
        s_roll.on = 1, s_roll.t = 0.f;
        OSK_LOGI("player: rolls");
    }
    const f32 end = osk_body_clip_duration(s_roll.clip);
    if (!can || s_roll.t >= end) { s_roll.on = 0; return; }
    f32 a[3], b[3], yaw;
    osk_body_clip_root(s_roll.clip, s_roll.t, a, &yaw);
    osk_body_clip_root(s_roll.clip, s_roll.t += dt, b, &yaw);
    p->driven = 1;
    for (int i = 0; i < 2; i++) p->drive[i] = dt > 0.f ? (b[i] - a[i]) / dt : 0.f;
    osk_av_drain_sprint(&CB.pc.av, osk_combat_sprint_drain(CB.pc.equip_weight, &CB.gmst) * dt, &CB.gmst);
}
static void roll_body(OskBodyFrame *bf) {
    if (!s_roll.on) return;
    const f32 left = osk_body_clip_duration(s_roll.clip) - s_roll.t, in = s_roll.t / 0.1f, out = left / 0.2f;
    bf->clip = s_roll.clip, bf->clip1 = s_roll.clip1, bf->clip_t = s_roll.t;
    bf->clip_w = fminf(1.f, fmaxf(0.01f, fminf(in, out)));
}
