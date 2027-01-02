/* Included by app.c. What people let out in a fight and out of breath, the player among them (issue #237): each cry is a line of
 * the game's own dialogue data (its random share, race and sex are the lines' conditions), said over whatever they say. TESV.exe:
 * the player's attacks 0x7445c0; blows 0x6e4770; other pain 0x6b7730; death 0x7185e0; sprinting 0x6c7190; the bow's
 * zoom 0x782b30, 0x782bf0, 0x772d90; out of the water 0x6c7690. Nobody cries out at a jump. */
#define CRY(a, b, c, d) OSK_FOURCC(a, b, c, d)
#define CRY_UNDER_S 4.f    /* fActorLeaveWaterBreathTimer: as long under water, and the player gasps for air */
#define CRY_BREATH_S 0.1f  /* the breaths of a sprint follow one another */
#define CRY_PAIN_S 1.5f    /* fPainDelay */
static struct {
    f32 under, breath_t;
    OskVoice drowns;
    u8 dead, zoom, spent, sprint, swung;
} CRY_;

static OskVoice cb_named_sound(const char *name, const f32 *at);
/* The player's voice; sure: over what the player says already. */
static void cry(u32 what, int sure) {
    (void)osk_dialogue_bark(0x14u, what, sure);
}
/* An attack of the player's goes on; begun: with this frame. The cry comes with the clip's weaponSwing (0x780920, 0x7445c0), by what
 * the attack is then: a power attack that takes over from a swing is heard once. No cry for a bow or a plain bash. */
static void cry_attack(u32 action, int begun) {
    if (begun) CRY_.swung = 0;
    if (begun && action == OSK_BODY_ACT_BASH_POWER) cry(CRY('B', 'A', 'S', 'H'), 1);
    if (action != OSK_BODY_ACT_ATTACK_R && action != OSK_BODY_ACT_ATTACK_L && action != OSK_BODY_ACT_POWER) return;
    if (begun && CB.pc.av.cur[OSK_AV_STAMINA] <= 0.f) CRY_.swung = 1, cry(CRY('O', 'U', 'T', 'B'), 0);
    if (CRY_.swung || CB.pc.action_t < CB.pc.heard_t[0]) return;
    if (action != OSK_BODY_ACT_POWER && CB.pc.attack_held && !CB.pc.power_n && CB.pc.av.cur[OSK_AV_STAMINA] > 0.f) return; /* (at 30 fps the power attack is due this very frame) */
    CRY_.swung = 1;
    cry(action == OSK_BODY_ACT_POWER ? CRY('P', 'O', 'A', 'T') : CRY('A', 'T', 'C', 'K'), 1);
}
static void cry_struck(const OskHitResult *r) {
    if (!CB.pc.dead && !r->dodged) cry(r->block_hit ? CRY('B', 'L', 'O', 'C') : CRY('H', 'I', 'T', '_'), 1);
}
static void cry_death(void) {
    if (!CRY_.dead) CRY_.dead = 1, cry(CRY('D', 'E', 'T', 'H'), 1);
}
static int cry_on(OskVoice v) {
    const int s = v ? osk_audio_voice_state(v) : OSK_VOICE_NONE;
    return s == OSK_VOICE_PENDING || s == OSK_VOICE_PLAYING;
}
static void cry_frame(f32 dt) {
    if (CB.pc.dead) { cry_death(); return; }
    if (!CB.pc.spared) CRY_.dead = 0;
    /* breath: heavier the less stamina is left (the lines' conditions), and gasping once it is gone */
    const int sprint = A.player.sprinting && !s_mount.active, out = CB.pc.av.cur[OSK_AV_STAMINA] < 1.f;
    if (CRY_.sprint && out) cry(CRY('O', 'U', 'T', 'B'), 1);
    else if (sprint && !out && (CRY_.breath_t -= dt) <= 0.f) CRY_.breath_t = CRY_BREATH_S, cry(CRY('B', 'R', 'E', 'A'), 0);
    CRY_.sprint = (u8)(sprint && !out);
    if (CB.pc.eagle_zoom && !CRY_.zoom) cry(CRY('E', 'N', 'B', 'Z'), 0);
    if (CB.pc.zoom_spent && !CRY_.spent) cry(CRY('O', 'U', 'T', 'B'), 0);
    else if (!CB.pc.eagle_zoom && CRY_.zoom) cry(CRY('E', 'X', 'B', 'Z'), 0);
    CRY_.zoom = CB.pc.eagle_zoom, CRY_.spent = CB.pc.zoom_spent;
    if (A.player.drown_damage > 0.f && !cry_on(CRY_.drowns)) CRY_.drowns = cb_named_sound("NPCHumanDrowning", NULL); /* 0x6c7dc7 */
    if (A.player.underwater) CRY_.under += dt;
    else {
        if (CRY_.under > CRY_UNDER_S) cry(CRY('L', 'W', 'B', 'S'), 1);
        CRY_.under = 0.f;
    }
}
/* Somebody else is struck, or hurt by a spell (every: at most so often). */
static void cry_of(u32 ref, int blocked, f32 every) {
    OskCombatant *c = osk_combatant_get(ref);
    if (!c || c->flags & OSK_CBT_F_DEAD || (every > 0.f && CB.clock < c->pain_at)) return;
    if (osk_dialogue_bark(ref, blocked ? CRY('B', 'L', 'O', 'C') : CRY('H', 'I', 'T', '_'), 1)) c->pain_at = CB.clock + every;
}
