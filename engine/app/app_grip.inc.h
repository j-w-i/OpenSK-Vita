/* Included by app.c. Whom Vampiric Grip has: limp, held by the chest in front of the crosshair where magic.c draws it in to
 * (osk_magic_grip), and thrown away from the player when let go (TESV.exe 0x65c940, 0x65c630). The
 * lord's Activation Blocker keeps everybody alive from the crosshair, so the perk's "Drain Blood" is never offered, as in the original. */
static u32 s_grip; /* who hangs there now */
static void grip_end(u32 ref, f32 speed) {
    s_grip = 0;
    osk_actors_hold(ref, NULL, NULL, NULL);
    osk_actors_paralyze(ref, 0.f);
    if (speed > 0.f && osk_actors_throw(ref, A.player.pos, speed / 69.99125f)) quest_knocked(ref, OSK_QKNOCK_EXPLODE, 2.f);
}
static void grip_frame(void) { /* once a frame, before the bodies move */
    f32 to[3], at[3];
    const u32 ref = app_magic_state() ? osk_magic_grip(app_magic_state(), to) : 0;
    if (!ref || !osk_actors_paralyze(ref, 0.5f) || !osk_actors_position(ref, at, NULL)) { s_grip = 0; return; } /* (who cannot fall is only staggered) */
    to[2] += 96.f, at[2] += 96.f; /* from the feet to the chest */
    if (osk_actors_hold(ref, s_grip == ref ? NULL : at, to, NULL) > 0.f) s_grip = ref;
}
