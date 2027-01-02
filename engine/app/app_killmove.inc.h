/* Finishing moves: the player's blow that would kill the last enemy becomes an animation for two (killmoves.osk), shown by the
 * cameras of the game. Part of app.c. Which one: the IDLE records below AttackRightRoot, tried in their order with their chances.
 * The two stand as the clip has them, from the player's place; the one who dies is told what to play (OskActorDirective.pair) and
 * dies of an ordinary blow at the clip's KillActor. */

enum { KM_PERSON = 0, KM_DRAUGR, KM_FALMER, KM_BEAR, KM_CENTURION, KM_HAGRAVEN, KM_SPRIGGAN, KM_SPIDER, KM_WOLF, KM_GIANT, KM_TROLL, KM_SABRECAT, KM_DRAGON,
       KM_HUNTER, KM_GARGOYLE, KM_RIEKLING, KM_SCRIB, KM_BOAR, KM_LURKER, KM_BALLISTA, KM_KINDS };
/* folder: whose skeleton; torso: the bone the cameras look at (its body part data) */
static const struct { const char *folder, *torso; } kKmKind[KM_KINDS] = {
    {"character", "NPC Spine1 [Spn1]"}, {"draugr", "NPC Head [Head]"}, {"falmer", "NPC COM [COM ]"}, {"bear", "NPC Spine4"},
    {"dwarvensteamcenturion", "NPC Spine2 [Spn2]"}, {"hagraven", "NPC COM [COM ]"}, {"spriggan", "NPC Head [Head]"}, {"frostbitespider", "NPC Head [Head]"},
    {"canine", "Canine_Head"}, {"giant", "NPC Spine1 [Spn1]"}, {"troll", "NPC Head [Head]"}, {"sabrecat", "Sabrecat_[pelv]"}, {"dragon", "NPC Hub01"},
    {"dlc01/chaurusflyer", "ChaurusFlyerTorso"}, {"dlc01/vampirebrute", "NPC Spine1 [Spn1]"}, {"dlc02/riekling", "NPC Spine1"}, {"dlc02/scrib", "Pelvis [Pelv]"},
    {"dlc02/boarriekling", "NPC Spine1"}, {"dlc02/benthiclurker", "NPC Spine1 [Spn1]"}, {"dlc02/dwarvenballistacenturion", "Pelvis"}};
static const struct { u32 race; u8 kind; } kKmRace[] = {
    {0x00000D53u, KM_DRAUGR}, {0x000131F4u, KM_FALMER}, {0x000131E9u, KM_BEAR}, {0x000131E8u, KM_BEAR}, {0x000131E7u, KM_BEAR}, {0x000131F1u, KM_CENTURION},
    {0x000131FBu, KM_HAGRAVEN}, {0x00013204u, KM_SPRIGGAN}, {0x00053477u, KM_SPIDER}, {0x000131F8u, KM_SPIDER}, {0x0001320Au, KM_WOLF}, {0x000131F9u, KM_GIANT},
    {0x00013205u, KM_TROLL}, {0x00013206u, KM_TROLL}, {0x00013200u, KM_SABRECAT}, {0x00013202u, KM_SABRECAT}, {0x00012E82u, KM_DRAGON},
    /* Dawnguard, Dragonborn */
    {0x0401B637u, KM_DRAUGR}, {0x02003D02u, KM_WOLF}, {0x0200C5F0u, KM_WOLF}, {0x020117F4u, KM_TROLL}, {0x020117F5u, KM_TROLL}, {0x0200D0B6u, KM_SABRECAT},
    {0x020051FBu, KM_HUNTER}, {0x02010D00u, KM_GARGOYLE}, {0x02019D86u, KM_GARGOYLE}, {0x0200A2C6u, KM_GARGOYLE}, {0x04017F44u, KM_RIEKLING}, {0x0401B658u, KM_SCRIB},
    {0x04024038u, KM_BOAR}, {0x04014495u, KM_LURKER}, {0x0402B014u, KM_BALLISTA}};
#define KYWD_NPC 0x00013794u
#define KYWD_NO_DECAPITATE 0x00017420u
#define KYWD_GHOST 0x000D205Eu
#define KM_HEIGHT 35.f       /* GetTargetHeight */
#define KM_LOOK_AHEAD 500.f  /* so near, its clips are read */

/* What decides between them. right, left: WEAP animation types (0 nothing, 1 sword, 2 dagger, 3 axe, 4 mace, 5 greatsword, 6 battleaxe). */
typedef struct KmCase {
    u8 kind, right, left, shield, fists, down, behind, sneaks, decap1, decap2; /* decap1, decap2: Savage Strike, Devastating Blow, on one with a head to lose */
} KmCase;
static int km_chance(f32 pct) { return (f32)(app_prng_next() % 100u) <= pct; }
static const char *km_pick(const KmCase *k) {
    const int r = k->right, blade = r == 1 || r == 2, one = r >= 1 && r <= 4;
    if (k->sneaks) return k->fists ? km_chance(50.f) ? "h2hsneakneckbreak" : "h2hsneaksleeper" : "1hmsneakkillbacka";
    if (k->behind)
        return k->kind != KM_PERSON ? NULL : r == 5 ? "2hmkillmovestabfrombehind" : r == 6 ? "2hwkillmovehackfrombehind" : k->fists && !k->left && !k->shield ? "h2hkillmovesuplex" : blade ? "1hmkillmovebackstab" : NULL;
    if (k->kind == KM_PERSON) { /* (as the 1.5 patch has it: Update.esm) */
        if (k->fists) {
            if (k->left || k->shield) return NULL;
            return km_chance(25.f) ? "h2hkillmovekneethrow" : km_chance(33.f) ? "h2hkillmovebodyslam" : km_chance(50.f) ? "h2hkillmovecomboa" : "h2hkillmoveslama";
        }
        if (r == 6) {
            if (k->decap2 && k->down) return "2hwkillmovedecapbleedout";
            if (k->decap2 && km_chance(40.f)) return "2hwkillmovea";
            return km_chance(33.f) ? "2hwkillmoveheadbutt" : km_chance(50.f) ? "2hwkillmovechopkick" : "2hwkillmoveb";
        }
        if (r == 5) {
            if (k->decap2 && k->down) return "2hmkillmovedecapbleedout";
            if (k->decap2 && km_chance(40.f)) return "2hmkillmovedecapslash";
            return km_chance(25.f) ? "2hmkillmoveslash" : km_chance(33.f) ? "2hmkillmove3slash" : km_chance(50.f) ? "2hmkillmoveunderswingleg" : "2hmkillmovestaba";
        }
        if (one && k->left >= 1 && k->left <= 4) {
            if (k->decap1 && r != 4 && k->left != 4 && km_chance(40.f)) return "1hmkillmovedualwielddecap";
            if (blade && k->left <= 2 && km_chance(30.f)) return "1hmkillmovedualwielda";
            return km_chance(50.f) ? "dwkillmovexslash" : "dwkillmovedualslash";
        }
        if (blade) {
            if (k->down) return k->decap1 && km_chance(75.f) ? "1hmkillmovedecapbleedout" : "1hmbleedoutkill";
            if (k->decap1 && km_chance(40.f)) return "1hmkillmovedecapslash";
            if (k->shield && km_chance(40.f)) return "shieldkillmovebashslash";
            if (km_chance(11.11f)) return "1hmkillmovestabupface";
            if (km_chance(12.5f)) return "1hmkillmovestabdownchest";
            if (km_chance(14.7f)) return "1hmkillmoverepeatstabdown";
            if (km_chance(16.3f)) return "1hmkillmovegrapplestab";
            if (km_chance(20.f)) return "1hmkillmoved";
            if (k->shield && km_chance(25.f)) return "1hmkillmovee";
            if (km_chance(33.f)) return "1hmkillmoveshortd";
            return km_chance(50.f) ? "1hmkillmovei" : "1hmkillmoveshortb";
        }
        if (one) {
            if (k->decap1 && k->down) return "1hmkillmovedecapbleedout";
            if (k->decap1 && km_chance(40.f)) return "1hmkillmovedecapslash";
            if (k->shield && km_chance(33.f)) return "shieldkillmovebashslash";
            return km_chance(50.f) ? "1hmkillmoveshortc" : km_chance(50.f) ? "1hmkillmove_short_a" : NULL;
        }
        return NULL;
    }
    if (!one && r != 5 && r != 6) return NULL;
    switch (k->kind) {
    case KM_DRAUGR:
        if (k->down) return NULL;
        return r == 5 ? "2hmkillmovedraugra" : r == 6 ? "2hwkillmovedraugra" : !blade ? "1hmkillmovedraugrshorta" : km_chance(50.f) ? "1hmkillmovedraugrshortb" : "1hmkillmovedraugrb";
    case KM_FALMER:
        if (r == 6) return "2hwkillmovefalmera";
        if (r == 5) return km_chance(50.f) ? "2hmkillmovefalmera" : "2hmkillmovefalmerb";
        return blade && km_chance(33.f) ? "1hmkillmovefalmera" : km_chance(50.f) ? "1hmkillmovefalmerb" : "1hmkillmovefalmerc";
    case KM_BEAR:
        if (r == 6) return "2hwkillmovebeara";
        if (r == 5) return km_chance(50.f) ? "2hmkillmovebeara" : "2hmkillmovebearb";
        return km_chance(50.f) ? "1hmkillmovebeara" : "1hmkillmovebearb";
    case KM_CENTURION:
        return r == 6 ? "2hwkillmovesteamcenturiona" : r == 5 ? "2hmkillmovesteamcenturiona" : blade && km_chance(50.f) ? "1hmkillmovesteamcenturionb" : "1hmkillmovesteamcenturiona";
    case KM_HAGRAVEN:
        return r == 6 ? "2hwkillmovehagravena" : r == 5 ? "2hmkillmovehagravena" : blade && km_chance(50.f) ? "1hmkillmovehagravenb" : "1hmkillmovehagravena";
    case KM_SPRIGGAN: return r == 6 ? "2hwkillmovespriggana" : r == 5 ? "2hmkillmovespriggana" : blade ? "1hmkillmovesprigganb" : "1hmkillmovespriggana";
    case KM_SPIDER: return r == 6 ? "2hwkillmovespiderslama" : r == 5 ? "2hmkillmovespiderslama" : blade ? "1hmkillmovespiderstaba" : "1hmkillmovespidersmasha";
    case KM_WOLF:
        if (r == 6) return "2hwkillmovewolfa";
        if (r == 5) return km_chance(50.f) ? "2hmkillmovewolfa" : "2hmkillmovewolfb";
        return km_chance(50.f) ? "1hmkillmovewolfa" : "1hmkillmovewolfb";
    case KM_GIANT:
        if (k->down && r != 2 && one) return "1hmkillmovegiantbleedouta";
        return r == 6 ? "2hwkillmovegianta" : r == 5 ? "2hmkillmovegianta" : blade && km_chance(50.f) ? "1hmkillmovegianta" : "1hmkillmovegiantb";
    case KM_TROLL:
        if (r == 6) return "2hwkillmovetrolla";
        if (r == 5) return km_chance(50.f) ? "2hmkillmovetrolla" : "2hmkillmovetrollb";
        return blade && km_chance(50.f) ? "1hmkillmovetrolla" : "1hmkillmovetrollb";
    case KM_SABRECAT:
        if (r == 6) return "2hwkillmove_sabrecata";
        if (r == 5) return km_chance(50.f) ? "2hmkillmove_sabrecata" : "2hmkillmove_sabrecatb";
        return blade ? km_chance(50.f) ? "1hmkillmovesabrecat" : "1hmkillmove_sabrecatshorta" : "1hmkillmove_sabrecatshortb";
    case KM_DRAGON: /* up onto its head, but for the plain slashes */
        if (r == 6) return km_chance(50.f) ? "2hwkillmovedragonrodeoslash" : "2hwkillmovedragonslash";
        if (r == 5) return "2hmkillmovedragonslash";
        return blade && km_chance(50.f) ? "1hmkillmovedragonrodeostabshort" : "1hmkillmovedragonrodeoslash";
    case KM_HUNTER:
        return r == 6 ? "2hwkillmove_chaurusflyerpulldownslash" : r == 5 ? "2hmkillmove_chaurusflyerstabdown" : km_chance(50.f) ? "1hmkillmove_chaurusflyerstomp" : "1hmkillmove_chaurusflyerkick";
    case KM_GARGOYLE:
        return r == 6 ? "2hwkillmove_vbbackbreaker" : r == 5 ? "2hmkillmove_vbblockandslash" : blade && km_chance(50.f) ? "1hmkillmove_vbslowbackstab" : "1hmkillmove_vbsoccerkick";
    case KM_RIEKLING:
        return r == 6 ? "2hwkillmove_rieklingsmash" : r == 5 ? "2hmkillmove_rieklingslash" : blade && km_chance(50.f) ? "1hmkillmove_rieklingfacestab" : "1hmkillmove_rieklingslash";
    case KM_SCRIB: return r == 6 ? "2hwkillmove_scribsmash" : r == 5 ? "2hmkillmove_scribslash" : blade ? "1hmkillmove_scribstab" : "1hmkillmove_scribslash";
    case KM_BOAR: return r == 6 ? "2hwkillmove_boarsmash" : r == 5 ? "2hmkillmove_boarslash" : blade ? "1hmkillmove_boarstab" : "1hmkillmove_boarsmash";
    case KM_LURKER: return r == 6 ? "2hwkillmovebenthiclurkerslash" : r == 5 ? "2hmkillmovebenthiclurkerstab" : "1hmkillmovebenthiclurkerslash";
    case KM_BALLISTA: return r == 6 ? "2hwkillmovedwarvenballistaslash" : r == 5 ? "2hmkillmovedwarvenballistaslash" : "1hmkillmovedwarvenballistaslash";
    default: return NULL;
    }
}

/* ---- the cameras: CAMS and the CPTH tree PairedKillTest */
enum { KC_ACT1R = 0, KC_ACT1L, KC_ACT2R, KC_ACT2L, KC_FACE_R, KC_FACE_L, KC_SIDE1R, KC_SIDE1L, KC_SIDE2R, KC_SIDE2L, KC_BACK1R, KC_BACK1L, KC_BACK2R, KC_BACK2L,
       KC_NEAR_R, KC_NEAR_L, KC_NEAR_F, KC_FAR_R, KC_FAR_L, KC_FAR_F, KC_DR_AR, KC_DR_BR, KC_DR_CR, KC_DR_DR, KC_DR_AL, KC_DR_BL,
       KC_DR_CL, KC_DR_DL, KC_DR_STAB, KC_COUNT };
static const char *const kKmCam[KC_COUNT] = {
    "playeractioncam01r", "playeractioncam01l", "playeractioncam02r", "playeractioncam02l", "playerfacecam01r", "playerfacecam01l", "rsidecam01", "lsidecam01",
    "rsidecam02", "lsidecam02", "rsidebackcam01", "lsidebackcam01", "rsidebackcam02", "lsidebackcam02", "killcam_1hmkillmoveshortb", "killcam_leftsidecloseupa",
    "killcam_frontsidecloseup", "killcam_rightsidefara", "killcam_leftsidefara", "killcam_frontsidefara",
    "dragonkillcama01r", "dragonkillcamb01r", "dragonkillcamc01r", "dragonkillcamd01r", "dragonkillcama01l", "dragonkillcamb01l", "dragonkillcamc01l", "dragonkillcamd01l",
    "killcam_dragonrodeostab"};
/* It stands beside the player's torso and looks at his (own) or at the other's. The second and third begin when the blow has
 * landed. own 2: it stands by the other one's feet instead, turned as he is, and looks at the player. restarts: its own movement begins anew, else it goes on from the first shot's beginning. */
typedef struct KmShot { u8 cam, own, restarts; f32 slow, max, min; } KmShot;
typedef struct KmPath { KmShot s[4]; u8 n; } KmPath;
#define KM_SLOW3(c, own1, re1, min1, slow, len, c3, re3, max3, min3) {{{c, own1, re1, 1.f, 6.f, min1}, {c, own1, 0, slow, len, len}, {c3, 0, re3, 1.f, max3, min3}}, 3}
static const KmPath kKmPath[] = {
    KM_SLOW3(KC_ACT1R, 1, 1, .25f, .33f, 1.f, KC_SIDE1R, 0, 5.f, 1.25f),    /* PlayerActionShot01R */
    KM_SLOW3(KC_ACT1L, 1, 1, .25f, .33f, 1.f, KC_SIDE1L, 0, 5.f, 1.25f),    /* PlayerActionShot01L */
    KM_SLOW3(KC_ACT2R, 1, 0, .5f, .33f, 1.25f, KC_SIDE2R, 1, 5.f, 2.f),     /* PlayerActionShot02R */
    KM_SLOW3(KC_ACT2L, 1, 0, .5f, .33f, 1.25f, KC_SIDE2L, 1, 5.f, 2.f),     /* PlayerActionShot02L */
    {{{KC_FACE_R, 1, 0, 1.f, 1.5f, .25f}, {KC_FACE_R, 1, 0, .2f, 1.75f, 1.75f}, {KC_BACK1R, 0, 1, 1.f, 5.f, 2.5f}}, 3}, /* PlayerFaceBackR */
    {{{KC_FACE_L, 1, 0, 1.f, 1.5f, .25f}, {KC_FACE_L, 1, 0, .2f, 1.75f, 1.75f}, {KC_BACK1L, 0, 1, 1.f, 5.f, 2.5f}}, 3}, /* PlayerFaceBackL */
    KM_SLOW3(KC_BACK2R, 0, 1, .5f, .2f, 1.5f, KC_BACK2R, 0, 5.f, 2.f),      /* S07BackRightStart01 */
    KM_SLOW3(KC_BACK2L, 0, 1, .5f, .2f, 1.5f, KC_BACK2L, 0, 5.f, 2.f),      /* S08BackLeftStart01 */
    {{{KC_NEAR_R, 0, 1, 1.f, 6.f, .1f}, {KC_NEAR_R, 0, 0, 1.f, 3.f, 1.25f}}, 2}, /* KillCamSlowRightSideCloseUpA */
    {{{KC_NEAR_L, 0, 1, 1.f, 6.f, .1f}, {KC_NEAR_L, 0, 0, 1.f, 6.f, 1.25f}}, 2}, /* ... Left */
    {{{KC_NEAR_F, 0, 1, 1.f, 6.f, .1f}, {KC_NEAR_F, 0, 0, 1.f, 6.f, 1.25f}}, 2}, /* ... Front */
    KM_SLOW3(KC_FAR_R, 0, 1, .1f, .4f, 1.f, KC_FAR_R, 0, 6.f, 1.25f),       /* KillCamSlowRightSideFarA */
    KM_SLOW3(KC_FAR_L, 0, 1, .1f, .4f, 1.5f, KC_FAR_L, 0, 6.f, 1.f),
    KM_SLOW3(KC_FAR_F, 0, 1, .1f, .4f, 1.5f, KC_FAR_F, 0, 6.f, 1.f),
    {{{KC_NEAR_F, 0, 1, 1.f, 6.f, .1f}}, 1},                                /* FailSafeCamera */
    /* DragonCams (nothing is slowed): the short moves, those between, the long one; from the right and from the left */
    {{{KC_DR_AR, 1, 1, 1.f, 10.f, 4.f}}, 1},
    {{{KC_DR_AL, 1, 1, 1.f, 10.f, 4.f}}, 1},
    {{{KC_DR_AR, 1, 1, 1.f, 4.f, 4.f}, {KC_DR_BR, 1, 1, 1.f, 3.75f, 3.75f}, {KC_DR_DR, 0, 1, 1.f, 10.f, 1.5f}}, 3},
    {{{KC_DR_AL, 1, 1, 1.f, 4.f, 4.f}, {KC_DR_BL, 1, 1, 1.f, 3.75f, 3.75f}, {KC_DR_DL, 0, 1, 1.f, 10.f, 1.5f}}, 3},
    {{{KC_DR_AR, 1, 1, 1.f, 4.f, 4.f}, {KC_DR_BR, 1, 1, 1.f, 3.75f, 3.75f}, {KC_DR_CR, 1, 1, 1.f, 3.75f, 3.75f}, {KC_DR_DR, 0, 1, 1.f, 10.f, 1.5f}}, 4},
    {{{KC_DR_AL, 1, 1, 1.f, 4.f, 4.f}, {KC_DR_BL, 1, 1, 1.f, 3.75f, 3.75f}, {KC_DR_CL, 1, 1, 1.f, 3.75f, 3.75f}, {KC_DR_DL, 0, 1, 1.f, 10.f, 1.5f}}, 4},
    {{{KC_DR_STAB, 2, 1, 1.f, 17.f, .1f}}, 1},                              /* KillCamDragon_RodeoStab */
};
enum { KP_ACT1R = 0, KP_ACT1L, KP_ACT2R, KP_ACT2L, KP_FACE_R, KP_FACE_L, KP_BACK_R, KP_BACK_L, KP_NEAR_R, KP_NEAR_L, KP_NEAR_F, KP_FAR_R, KP_FAR_L, KP_FAR_F, KP_SAFE, KP_DR_SHORT, KP_DR_MID = KP_DR_SHORT + 2,
       KP_DR_LONG = KP_DR_MID + 2, KP_DR_SAFE = KP_DR_LONG + 2 };
#define KM_TEST_EYES (KP_DR_SAFE + 1) /* a test asks for his own eyes */
static u32 km_path(int kind, f32 len, f32 right, f32 left, f32 front, f32 back) { /* how much room there is */
    const int troll = kind == KM_TROLL;
    if (kind == KM_DRAGON) { /* (bLongKillMove, bShortKillMove: which clip it is) */
        const u32 path = len > 15.f ? KP_DR_LONG : len < 8.f ? KP_DR_SHORT : KP_DR_MID;
        if (km_chance(70.f) && right > 300.f && left > 200.f && back > 120.f) return path;
        return right > 200.f && left > 300.f && back > 120.f ? path + 1u : KP_DR_SAFE;
    }
    if (!troll && km_chance(16.f) && back >= 250.f) {
        if (left >= 150.f) return KP_BACK_L;
        if (right >= 150.f) return KP_BACK_R;
    }
    if (kind != KM_CENTURION && kind != KM_SABRECAT && kind != KM_GIANT && kind != KM_BEAR) {
        if (kind != KM_WOLF && !troll) {
            if (km_chance(65.f) && right >= 150.f) {
                if (km_chance(65.f) && front >= 150.f) {
                    if (km_chance(65.f) && right >= 250.f) return KP_ACT2R;
                    if (km_chance(75.f)) return KP_ACT1R;
                }
                if (back >= 100.f) return KP_FACE_R;
            }
            if (left >= 150.f) {
                if (km_chance(65.f) && front >= 150.f) return km_chance(65.f) && left >= 250.f ? KP_ACT2L : KP_ACT1L;
                if (back >= 100.f) return KP_FACE_L;
            }
        }
        if (km_chance(50.f) && left >= 150.f) return KP_NEAR_R;
        if (km_chance(90.f) && right >= 150.f) return KP_NEAR_L;
        if (back >= 150.f && left >= 150.f) return KP_NEAR_F;
    }
    if (km_chance(50.f) && left >= 250.f) return KP_FAR_R;
    if (km_chance(90.f) && right >= 200.f) return KP_FAR_L;
    return back >= 150.f && left >= 150.f ? KP_FAR_F : KP_SAFE;
}

/* ---- */
static struct {
    u32 ref;            /* who is to die of the next blow, or is dying; 0 none */
    u8 plays, hit, dead, cried, head_off, own_eyes, eyes, kind, path, shot; /* own_eyes: he looked through them; eyes: and does all along */
    KmCase as;          /* what the move was chosen for */
    const char *name;   /* NULL: none fits */
    u64 clip_v;         /* the pak key of the other's clip */
    int clip;           /* the player's */
    int clip1;          /* the same through his own eyes; 0: there is none, or it is not here yet */
    u8 beast;           /* the player is a werewolf or a vampire lord (bk_*): its own half is no clip of the body's */
    u8 by;              /* the other one strikes, and the player is to die of it (kf_*) */
    int strikes;        /* then: the other one's clip once more, for its way (osk_body_clip) */
    f32 from[3], turned; /* ... and where the player was */
    f32 wait;           /* until it is looked at again */
    u8 again, missed;   /* the one chosen is not in the data (1.4's has fewer): another is; how many were not */
    f32 t, len, at[3], h, place[4]; /* the clip's own place, and the other's in it */
    f32 path_t, shot_t; /* real seconds */
} KM;
/* Whose next ordinary blow would be the player's death: what it is then. */
static struct {
    u32 ref;
    KmCase as;
    const char *name;
    u64 clip_v;
    int clip, strikes;
    f32 wait, asked;    /* asked: it wants to strike now (so long ago) */
} KF;
static struct { /* his death (dc_*) */
    u8 on, own_eyes, limp, cam, seen;
    f32 t, at[3], h;       /* real seconds; where his chest was, and which way he looked */
    f32 blow_at[3], blow[3], vel[3]; /* the blow that did it */
} DC;
static struct { char name[48]; int path; } s_km_test = {"", -1}; /* a test asks for this one */
void osk_app_finish_with(const char *name, int camera) {
    snprintf(s_km_test.name, sizeof s_km_test.name, "%s", name && strcmp(name, "-") ? name : "");
    s_km_test.path = camera <= KM_TEST_EYES ? camera : -1;
}
static struct { f32 yaw, pitch; u8 on; } s_shot_look; /* the player's own angles, under a shot */
static void dc_end(void);
static void ak_end(void);
static void km_camera_back(void);
static int shot_active(void);
static int km_active(void) { return KM.plays; }
int osk_app_finishing(void) { return KM.plays; }
static int km_has(u32 ref) { return KM.plays && KM.ref == ref; }
static f32 km_time(void) { return KM.plays && !KM.eyes && KM.shot < kKmPath[KM.path].n ? kKmPath[KM.path].s[KM.shot].slow : 1.f; }

static int km_first(const char *name) { /* the first person's clip of it, once it has been read */
    char p[80];
    if (A.camera.mode != OSK_CAMERA_FIRST) return 0;
    snprintf(p, sizeof p, OSK_BODY_CLIP_1ST "killmoves/%s", name);
    const int h = osk_body_clip_ask(p);
    return h > 0 ? h : 0;
}
static void km_drop(void) { /* the one chosen is not wanted any more */
    if (KM.clip_v) osk_actors_clip_forget(KM.clip_v);
    s_shot_look.on = 0;
    memset(&KM, 0, sizeof KM);
}
static int km_would_kill(u32 i, const OskCombatant *c) {
    OskHit h = CB.pc.weapon;
    OskBlow blow = app_blow(0x14u, c->ref_id, h.unarmed ? 0u : osk_item_base(CB.weapon_form));
    blow.sneak_attack = (u8)(A.player.sneaking && !app_detects_player(c->ref_id));
    OskDefense d = c->def;
    d.blocking = (u8)osk_actors_is_blocking(c->ref_id);
    d.health_mult = osk_difficulty_dealt;
    s_blow_kind = 0;
    osk_cperk_prepare_hit(&blow, &h, &d, &CB.gmst);
    d.armor_rating = osk_cperk_armor_rating(blow.target, 0, d.armor_rating);
    (void)i;
    return osk_combat_would_kill(&h, &d, &c->av, &CB.gmst, NULL);
}
/* What the two are to each other now. 0: no such thing between them. */
static int km_case(u32 i, KmCase *k) {
    OskQuestSys *qs = osk_quest_app_sys();
    const u32 ref = CB.cap_ref[i];
    const OskCombatant *c = osk_combatant_get(ref);
    OskActorHeard o;
    memset(k, 0, sizeof *k);
    if (!qs || !c || (c->flags & (OSK_CBT_F_DEAD | OSK_CBT_F_ESSENTIAL | OSK_CBT_F_HELD)) || cb_rides(ref) || osk_combat_brawl_with(&s_brawl, ref) || !osk_actors_heard(ref, &o)) return 0;
    const int can = osk_actors_can_pair(ref);
    const int right = CB.weapon_anim;
    if (!can || right < 0 || right > 6 || (!right && !CB.pc.fists)) return 0;
    f32 turn = 0.f;
    if (!osk_actors_position(ref, (f32[3]){0.f, 0.f, 0.f}, &turn)) return 0;
    turn -= A.player.heading;
    turn -= 6.2831853f * floorf(turn / 6.2831853f);
    const int person = osk_quest_ref_has_keyword(qs, ref, KYWD_NPC);
    k->sneaks = (u8)(A.player.sneaking && person && !app_detects_player(ref) && (right == 1 || right == 2 || (CB.pc.fists && !CB.offhand_form && !CB.shield_form)));
    k->behind = (u8)(k->sneaks || turn < 1.5707963f || turn > 4.712389f); /* GetRelativeAngle 90 .. 270 */
    /* IsLastHostileActor */
    if (!k->sneaks && CB.pc.hostiles_engaged > ((c->flags & OSK_CBT_F_IN_COMBAT) && (c->flags & OSK_CBT_F_HOSTILE) ? 1u : 0u)) return 0;
    k->kind = KM_KINDS;
    if (person) k->kind = KM_PERSON;
    for (u32 r = 0; r < OSK_ARRAY_COUNT(kKmRace); r++)
        if (kKmRace[r].race == o.race) k->kind = kKmRace[r].kind;
    if (k->kind == KM_KINDS) return 0;
    k->right = (u8)right, k->left = CB.offhand_form ? (u8)CB.offhand_anim : 0u, k->shield = CB.shield_form != 0, k->fists = CB.pc.fists;
    k->down = can == 2;
    const int head = !osk_quest_ref_has_keyword(qs, ref, KYWD_NO_DECAPITATE) && !osk_quest_ref_has_keyword(qs, ref, KYWD_GHOST);
    k->decap1 = (u8)(head && osk_app_has_perk(OSK_PERK_SAVAGE_STRIKE)), k->decap2 = (u8)(head && osk_app_has_perk(OSK_PERK_DEV_BLOW));
    return 1;
}
static int km_free(void) { /* the player could be in one */
    return CB.ok && CB.pc.weapon_drawn && !CB.pc.dead && !CB.pc.ranged && !CB.pc.def.blocking && !A.player.swimming && !s_mount.active && !sit_busy() && !s_sit.active && !beast_on() &&
           !QG.riding && !QG.on_block && !QG.ai_driven && !QG.controls && !osk_dialogue_active() && A.camera.mode != OSK_CAMERA_FREE && DR.phase == OSK_APP_TRANSITION_NONE &&
           !osk_body_act_down(CB.pc.action);
}
/* A few times a second: is there somebody who will die of the next blow, and by which move? Its clips are read ahead. */
static void km_look(f32 dt) {
    if (KM.plays || (KM.wait -= dt) > 0.f || CB.pc.action == OSK_BODY_ACT_STAGGER) return; /* (staggered: what was chosen stays so) */
    KM.wait = 0.1f;
    int best = -1;
    f32 bd = 1e9f;
    for (u32 i = 0; i < CB.cap_n && km_free(); i++) {
        const f32 dx = CB.caps[i].feet[0] - A.player.pos[0], dy = CB.caps[i].feet[1] - A.player.pos[1], d = sqrtf(dx * dx + dy * dy) - CB.caps[i].radius;
        const OskCombatant *c = osk_combatant_get(CB.cap_ref[i]);
        if (!c || (c->flags & OSK_CBT_F_DEAD) || d > KM_LOOK_AHEAD || d >= bd || !osk_combat_facing(A.player.pos, A.player.heading, CB.caps[i].feet, 1.05f)) continue;
        bd = d, best = (int)i;
    }
    const OskCombatant *c = best >= 0 ? osk_combatant_get(CB.cap_ref[best]) : NULL;
    KmCase k;
    if (!c || !km_case((u32)best, &k) || !km_would_kill((u32)best, c)) {
        if (KM.ref) km_drop();
        return;
    }
    const int other = KM.ref != c->ref_id || memcmp(&k, &KM.as, sizeof k);
    if (other || KM.again) {
        const u8 missed = other ? 0u : KM.missed;
        km_drop();
        KM.ref = c->ref_id, KM.as = k, KM.missed = missed, KM.name = s_km_test.name[0] ? s_km_test.name : km_pick(&k);
        if (KM.name) {
            char p[160];
            snprintf(p, sizeof p, "meshes/actors/%s/animations/killmoves/2_%s.hkx", kKmKind[k.kind].folder, KM.name);
            KM.clip_v = osk_path_key(p);
        }
    }
    if (KM.name) {
        char p[80];
        snprintf(p, sizeof p, "killmoves/%s", KM.name);
        const int mine = osk_body_clip_ask(p), his = osk_actors_clip_ready(KM.ref, KM.clip_v, KM.place);
        KM.clip = mine > 0 && his > 0 ? mine : 0;
        if (mine > 0) KM.clip1 = km_first(KM.name);
        if (mine < 0 || his < 0) {
            OSK_LOGI("combat: finishing move %s is not in the data (%d %d)", KM.name, mine, his);
            KM.name = NULL; /* (data converted before, or a skeleton of another kind) */
            if (!s_km_test.name[0] && KM.missed < 12) KM.missed++, KM.again = 1, KM.wait = 0.f; /* another one, then */
        }
    }
}
/* 1stPRandom, the first of the paths after the dragons', and 1stPFailsafeCam: through his own eyes a third of them stay there. */
static int km_eyes(int path, int clip1) {
    if (A.camera.mode != OSK_CAMERA_FIRST || !clip1 || osk_body_clip_duration(clip1) <= 0.f) return 0;
    return s_km_test.path >= 0 ? s_km_test.path == KM_TEST_EYES : path == KP_SAFE || km_chance(35.f);
}
/* The clip's own space, turned by h. */
static void km_turn(f32 h, f32 x, f32 y, f32 *ox, f32 *oy) { *ox = x * cosf(h) + y * sinf(h), *oy = y * cosf(h) - x * sinf(h); }
static f32 km_room(const f32 from[3], f32 h) {
    const f32 o[3] = {from[0], from[1], from[2] + 80.f}, d[3] = {sinf(h), cosf(h), 0.f};
    OskRayHit hit;
    return A.col && osk_collision_raycast(A.col, o, d, 400.f, &hit) ? hit.distance : 400.f;
}
static void km_tell(int release) { /* what the other one does now */
    OskActorDirective d;
    memset(&d, 0, sizeof d);
    d.pair = 1;
    if (!release && KM.by) {
        d.kind = 2, d.once = 1, d.afoot = 1, d.ease = 0.15f, d.drawn = 1, d.idle_clip = KM.clip_v, d.t = KM.t;
        sit_at(KM.strikes, KM.t, KM.at, KM.h, d.anchor, &d.heading);
        d.anchor[2] = sit_floor(d.anchor, 60.f, KM.at[2]);
        d.anchor_rot[2] = d.heading;
        memcpy(d.goal, d.anchor, sizeof d.goal);
    } else if (!release) {
        f32 x, y;
        km_turn(KM.h, KM.place[0], KM.place[1], &x, &y);
        d.kind = 2, d.once = 1, d.afoot = 1, d.ease = KM.kind == KM_DRAGON ? 0.5f : 0.25f, d.idle_clip = KM.clip_v, d.t = KM.t, d.beheaded = KM.head_off;
        d.anchor[0] = KM.at[0] + x, d.anchor[1] = KM.at[1] + y, d.anchor[2] = KM.at[2] + KM.place[2];
        d.anchor_rot[2] = d.heading = KM.h - KM.place[3];
        memcpy(d.goal, d.anchor, sizeof d.goal);
    }
    osk_actors_set_directive(KM.ref, &d);
}
/* The player strikes: 1 = it is a finishing move instead. */
static int km_not(int why) { /* (a test wants to know) */
    if (s_km_test.name[0]) OSK_LOGI("combat: no finishing move %s: %d (%s, %08x, clip %d, plays %d)", s_km_test.name, why, KM.name ? KM.name : "-", (unsigned)KM.ref, KM.clip, KM.plays);
    return 0;
}
static int km_begin(void) {
    KmCase k;
    const int i = cb_cap(KM.ref);
    const OskCombatant *c = KM.ref ? osk_combatant_get(KM.ref) : NULL;
    if (KM.plays || !KM.name || !KM.clip || i < 0 || !c || !km_free() || !km_case((u32)i, &k) || memcmp(&k, &KM.as, sizeof k)) return km_not(1);
    if (osk_body_clip_duration(KM.clip) <= 0.f || osk_actors_clip_ready(KM.ref, KM.clip_v, KM.place) <= 0) { KM.clip = 0; return km_not(2); }
    const f32 *p = A.player.pos, *q = CB.caps[i].feet;
    const f32 dx = q[0] - p[0], dy = q[1] - p[1], dist = sqrtf(dx * dx + dy * dy);
    if (fabsf(q[2] - p[2]) > KM_HEIGHT) return km_not(3);
    /* (a dragon is met at its head, as far from its middle as the clip has the two) */
    if (dist > cb_my_reach() + (k.kind == KM_DRAGON ? hypotf(KM.place[0], KM.place[1]) : cb_front((u32)i))) return km_not(5);
    if (!cb_in_strike_angle((u32)i, 0)) return km_not(6);
    if (!km_would_kill((u32)i, c)) return km_not(7);
    const f32 h = atan2f(dx, dy) - atan2f(KM.place[0], KM.place[1]);
    f32 x, y;
    km_turn(h, KM.place[0], KM.place[1], &x, &y);
    { /* there is a floor for him there, and nothing between */
        const f32 to[3] = {p[0] + x, p[1] + y, p[2]};
        if (!cb_sees(p, to) || !cb_sees(q, to) || fabsf(sit_floor(to, 60.f, p[2] - 1000.f) - p[2]) > KM_HEIGHT) return km_not(4);
    }
    KM.plays = 1, KM.t = 0.f, KM.h = h, KM.len = osk_body_clip_duration(KM.clip), KM.kind = k.kind;
    memcpy(KM.at, p, sizeof KM.at);
    f32 room[4]; /* right, left, ahead, behind */
    static const f32 way[4] = {1.5707963f, -1.5707963f, 0.f, 3.1415927f};
    for (int n = 0; n < 4; n++) room[n] = km_room(p, h + way[n]);
    KM.path = (u8)(s_km_test.path >= 0 && s_km_test.path < KM_TEST_EYES ? s_km_test.path : (int)km_path(k.kind, KM.len, room[0], room[1], room[2], room[3]));
    KM.own_eyes = A.camera.mode == OSK_CAMERA_FIRST, KM.eyes = (u8)km_eyes(KM.path, KM.clip1);
    if (KM.own_eyes && !KM.eyes) A.camera.mode = OSK_CAMERA_THIRD, A.camera.distance = 20.f;
    CB.pc.action = OSK_BODY_ACT_NONE, CB.pc.action_t = 0.f, CB.pc.driven = 0;
    CB.pc.attack_held = CB.pc.offhand_held = CB.pc.attack_queued = 0;
    CB.pc.spared = 1;
    sit_place(p, h);
    km_tell(0);
    OSK_LOGI("combat: finishing move %s on %08x, camera %u", KM.name, (unsigned)KM.ref, KM.path);
    return 1;
}
static void km_end(void) {
    if (!KM.plays) return;
    km_tell(1);
    CB.pc.spared = 0;
    if (!CB.pc.dead) { /* (else the death's camera goes on from here) */
        if (KM.own_eyes && A.camera.mode == OSK_CAMERA_THIRD) A.camera.mode = OSK_CAMERA_FIRST;
        A.camera.yaw = A.player.heading, A.camera.pitch = A.camera.roll = 0.f, A.camera.has_smooth = 0;
    }
    km_drop();
}
static void km_forget(void) { /* taken elsewhere, a load */
    memset(&KF, 0, sizeof KF);
    dc_end();
    ak_end();
    if (KM.plays) km_end();
    else if (KM.ref) km_drop();
}
static int s_km_strikes; /* the blow that ends it: its sound and its blood came with the clip */
static const OskBeastBlow *bk_blow(void);
static void km_kill(void) {
    OskCombatant *c = osk_combatant_get(KM.ref);
    const int i = cb_cap(KM.ref);
    KM.dead = 1;
    s_km_strikes = KM.cried ? 2 : 1;
    CB.pc.offhand_swing = 0;
    s_beast_blow = KM.beast ? bk_blow() : NULL;
    for (int n = 0; n < 8 && i >= 0 && c && !(c->flags & OSK_CBT_F_DEAD); n++) {
        c->av.cur[OSK_AV_HEALTH] = fminf(c->av.cur[OSK_AV_HEALTH], 0.1f);
        cb_player_strikes((u32)i, CB.pc.weapon, 0);
    }
    s_km_strikes = 0, s_beast_blow = NULL;
    if (c && !(c->flags & OSK_CBT_F_DEAD)) live_av_set(KM.ref, OSK_AV_IDX_HEALTH, OSK_QAV_MOD, -1e6f);
    km_tell(1);
}
static void km_his_event(void *user, const OskAnimEvent *ev, const char *e) {
    (void)user, (void)ev;
    f32 p[3];
    if (!e || !osk_actors_position(KM.ref, p, NULL)) return;
    e += !strncmp(e, "2_", 2) ? 2 : !strncmp(e, "NPC", 3) ? 3 : 0;
    if (!strcmp(e, "KillActor")) { if (!KM.dead) km_kill(); }
    else if (!strcmp(e, "DeathEmote")) KM.cried = 1, osk_dialogue_bark(KM.ref, OSK_FOURCC('D', 'E', 'T', 'H'), 1);
    else if (!strcmp(e, "Decapitate")) KM.head_off = 1, km_tell(0);
    else cb_actor_event(NULL, KM.ref, e, p);
}
static void km_my_event(void *user, const OskAnimEvent *ev, const char *e) {
    (void)user;
    if (!e) return;
    e += !strncmp(e, "NPC", 3) ? 3 : !strncmp(e, "2_", 2) ? 2 : 0;
    if (!strcmp(e, "HitFrame")) { /* it goes in */
        const int i = cb_cap(KM.ref);
        KM.hit = 1;
        if (i >= 0) fxe_blow(CB.caps[i].feet, CB.caps[i].height, CB.caps[i].radius, A.player.pos, KM.ref, 0x14u);
        if (CB.weapon_anim >= 1 && fxe_bleeds(KM.ref)) osk_body_weapon_blood();
    } else cb_player_event(NULL, ev, e);
}
static void kf_frame(f32 dt);
/* One frame of it; 1 = the player is in one, and stands where it has him. */
static int km_frame(f32 dt) {
    if (!KM.plays) return 0;
    if (dt <= 0.f) return 1;
    if (KM.by) { kf_frame(dt); return KM.plays && !KM.dead; }
    const f32 t0 = KM.t;
    f32 p[3], h;
    KM.t += dt;
    km_tell(0);
    if (!KM.beast) osk_body_clip_events(KM.clip, t0, fminf(KM.t, KM.len), km_my_event, NULL);
    if (KM.plays) osk_actors_clip_events(KM.ref, KM.clip_v, t0, KM.t, km_his_event, NULL);
    if (!KM.plays) return 1;
    if (KM.t >= KM.len && !KM.dead) km_kill();
    if (KM.beast) memcpy(p, KM.at, sizeof p), h = KM.h; /* (it stays in its place) */
    else sit_at(KM.clip, KM.t, KM.at, KM.h, p, &h);
    p[2] = sit_floor(p, 60.f, KM.at[2]);
    sit_place(p, h);
    if (KM.t >= KM.len) km_end();
    return 1;
}
/* ---- the other way round: a person's blow that would kill the player is a finishing move too, as in the game (AttackRightRoot is
 * everybody's; only the player has to have the last enemy before him for it). No head comes off him: he has none to lose. */
static int kf_free(void) { /* the player could be in one */
    return CB.ok && !CB.pc.dead && !CB.pc.spared && !CB.pc.immortal && !s_immortal && !s_god_mode && A.player.grounded && !A.player.swimming && !s_mount.active && !sit_busy() &&
           !s_sit.active && !beast_on() && !QG.riding && !QG.on_block && !QG.ai_driven && !QG.controls && !osk_dialogue_active() && A.camera.mode != OSK_CAMERA_FREE &&
           DR.phase == OSK_APP_TRANSITION_NONE && !osk_body_act_down(CB.pc.action) && !(osk_quest_app_sys() && osk_quest_brawls(osk_quest_app_sys(), 0x14u));
}
static int kf_case(u32 i, KmCase *k) {
    OskQuestSys *qs = osk_quest_app_sys();
    const u32 ref = CB.cap_ref[i];
    const OskCombatant *c = osk_combatant_get(ref);
    OskRecWeap w;
    f32 turn = 0.f, at[3];
    memset(k, 0, sizeof *k);
    if (!qs || !c || c->flags & OSK_CBT_F_DEAD || c->target != 1 || c->ranged || c->brawls || CB.cap_dragon[i] || cb_rides(ref) || osk_actors_can_pair(ref) != 1 ||
        !osk_quest_ref_has_keyword(qs, ref, KYWD_NPC) || osk_combatant_staggered(c) || !osk_actors_position(ref, at, &turn)) return 0;
    const u32 form = cb_weapon_of(ref);
    k->right = form && osk_rec_lookup_row(&CB.weap, osk_item_base(form), &w, sizeof w) && !c->attack.unarmed ? w.anim_type : 0u;
    if (k->right > 6u) return 0;
    k->fists = !k->right, k->shield = c->def.shield;
    turn = A.player.heading - turn;
    turn -= 6.2831853f * floorf(turn / 6.2831853f);
    k->behind = (u8)(turn < 1.5707963f || turn > 4.712389f);
    k->kind = KM_PERSON;
    return 1;
}
static int kf_would_kill(const OskCombatant *c) {
    const OskAttack *was = s_blow;
    const u8 arrow = CB.by_arrow;
    CB.by_arrow = 0;
    OskHit h = cb_npc_blow(c, 1.f, 1);
    CB.by_arrow = arrow, s_blow = was;
    if (h.kind == OSK_HIT_BASH || h.power) return 0;
    const OskBlow blow = cb_npc_perks(c, 0x14u, &h);
    OskDefense d = CB.pc.def;
    f32 at[3];
    d.blocking = (u8)(d.blocking && osk_actors_position(c->ref_id, at, NULL) && osk_combat_facing(A.player.pos, A.player.heading, at, 1.05f));
    d.health_mult = osk_difficulty_taken;
    osk_cperk_prepare_hit(&blow, &h, &d, &CB.gmst);
    s_blow_kind = 0;
    return !CB.pc.perk_avoid_death && osk_combat_would_kill(&h, &d, &CB.pc.av, &CB.gmst, NULL);
}
static void kf_drop(void) {
    if (KF.clip_v) osk_actors_clip_forget(KF.clip_v);
    memset(&KF, 0, sizeof KF);
}
static int kf_begin(void);
static void kf_look(f32 dt) { /* as km_look */
    if (KM.plays) return;
    if (KF.asked > 0.f && (kf_begin() || (KF.asked -= dt) <= 0.f)) KF.asked = 0.f;
    if (KM.plays || (KF.wait -= dt) > 0.f) return;
    KF.wait = 0.1f;
    int best = -1;
    f32 bd = 1e9f;
    if (kf_free())
        for (u32 i = 0; i < CB.cap_n; i++) {
            const f32 dx = CB.caps[i].feet[0] - A.player.pos[0], dy = CB.caps[i].feet[1] - A.player.pos[1], d = sqrtf(dx * dx + dy * dy);
            const OskCombatant *c = osk_combatant_get(CB.cap_ref[i]);
            if (!c || (c->flags & OSK_CBT_F_DEAD) || c->target != 1 || d > KM_LOOK_AHEAD || d >= bd) continue;
            bd = d, best = (int)i;
        }
    const OskCombatant *c = best >= 0 ? osk_combatant_get(CB.cap_ref[best]) : NULL;
    KmCase k;
    if (!c || !kf_case((u32)best, &k) || !kf_would_kill(c)) {
        if (KF.ref) kf_drop();
        return;
    }
    if (KF.ref != c->ref_id || memcmp(&k, &KF.as, sizeof k)) {
        kf_drop();
        KF.ref = c->ref_id, KF.as = k, KF.name = s_km_test.name[0] ? s_km_test.name : km_pick(&k);
        if (KF.name) {
            char p[160];
            snprintf(p, sizeof p, "meshes/actors/character/animations/killmoves/%s.hkx", KF.name);
            KF.clip_v = osk_path_key(p);
        }
    }
    if (KF.name) {
        char p[80];
        snprintf(p, sizeof p, "killmoves/2_%s", KF.name);
        const int mine = osk_body_clip_ask(p);
        snprintf(p, sizeof p, "killmoves/%s", KF.name);
        const int way = mine ? osk_body_clip_ask(p) : 0, his = osk_actors_clip_ready(KF.ref, KF.clip_v, NULL);
        KF.clip = mine > 0 && way > 0 && his > 0 ? mine : 0, KF.strikes = way;
        if (mine < 0 || way < 0 || his < 0) KF.name = NULL;
    }
}
/* It is about to strike an ordinary blow: 1 = not that one, something else follows (kf_begin). */
static int kf_wants(u32 ref) {
    if (KM.plays || KF.ref != ref || !KF.name || !KF.clip) return 0;
    if (KF.asked <= 0.f) KF.asked = 0.1f;
    return 1;
}
static int kf_begin(void) {
    KmCase k;
    const int i = cb_cap(KF.ref);
    const OskCombatant *c = KF.ref ? osk_combatant_get(KF.ref) : NULL;
    f32 q[3], turn, place[4];
    if (!KF.name || !KF.clip || i < 0 || !c || !kf_free() || !kf_case((u32)i, &k) || memcmp(&k, &KF.as, sizeof k) || !osk_actors_position(KF.ref, q, &turn)) return 0;
    if (osk_body_clip_duration(KF.clip) <= 0.f || osk_body_clip_duration(KF.strikes) <= 0.f || osk_actors_clip_ready(KF.ref, KF.clip_v, NULL) <= 0) { KF.clip = 0; return 0; }
    const f32 *p = A.player.pos, dx = p[0] - q[0], dy = p[1] - q[1], dist = sqrtf(dx * dx + dy * dy);
    if (fabsf(q[2] - p[2]) > KM_HEIGHT || dist > cb_reach(c, (u32)i) + (CB.cap_dragon[i] ? 60.f : CB_FRONT * cb_my_size()) || !kf_would_kill(c)) return 0;
    osk_body_clip_place(KF.clip, place);
    const f32 h = atan2f(dx, dy) - atan2f(place[0], place[1]);
    f32 x, y;
    km_turn(h, place[0], place[1], &x, &y);
    const f32 to[3] = {q[0] + x, q[1] + y, q[2]};
    if (!cb_sees(q, to) || !cb_sees(p, to) || fabsf(sit_floor(to, 60.f, q[2] - 1000.f) - q[2]) > KM_HEIGHT) return 0;
    km_drop();
    KM.by = 1, KM.ref = KF.ref, KM.as = KF.as, KM.name = KF.name, KM.clip_v = KF.clip_v, KM.clip = KF.clip, KM.strikes = KF.strikes;
    memcpy(KM.place, place, sizeof KM.place);
    memset(&KF, 0, sizeof KF);
    KM.plays = 1, KM.t = 0.f, KM.h = h, KM.len = osk_body_clip_duration(KM.strikes), KM.kind = KM_PERSON;
    memcpy(KM.at, q, sizeof KM.at), memcpy(KM.from, p, sizeof KM.from), KM.turned = A.player.heading;
    f32 room[4];
    static const f32 way[4] = {1.5707963f, -1.5707963f, 0.f, 3.1415927f};
    for (int n = 0; n < 4; n++) room[n] = km_room(q, h + way[n]);
    KM.path = (u8)(s_km_test.path >= 0 && s_km_test.path < KM_TEST_EYES ? s_km_test.path : (int)km_path(KM_PERSON, KM.len, room[0], room[1], room[2], room[3]));
    KM.own_eyes = A.camera.mode == OSK_CAMERA_FIRST; /* (the first person's clips have only the other one's third-person bones) */
    if (KM.own_eyes) A.camera.mode = OSK_CAMERA_THIRD, A.camera.distance = 20.f;
    CB.pc.action = OSK_BODY_ACT_NONE, CB.pc.action_t = 0.f, CB.pc.driven = 0;
    CB.pc.attack_held = CB.pc.offhand_held = CB.pc.attack_queued = 0, CB.pc.def.blocking = 0;
    CB.pc.spared = 1;
    km_tell(0);
    OSK_LOGI("combat: %08x finishes the player: %s, camera %u", (unsigned)KM.ref, KM.name, KM.path);
    return 1;
}
static void kf_kill(void) { /* its blow lands, by the same way as every other */
    OskCombatant *c = osk_combatant_get(KM.ref);
    KM.dead = 1;
    CB.pc.spared = 0;
    CB.pc.av.cur[OSK_AV_HEALTH] = fminf(CB.pc.av.cur[OSK_AV_HEALTH], 0.1f);
    CB.by_arrow = 0;
    if (c) cb_npc_strikes_player(c, KM.at);
    if (!CB.pc.dead) osk_pcombat_kill(&CB.pc);
    memset(DC.blow, 0, sizeof DC.blow), memset(DC.vel, 0, sizeof DC.vel); /* (he sinks down where he is) */
}
static void kf_my_event(void *user, const OskAnimEvent *ev, const char *e) {
    if (!e) return;
    e += !strncmp(e, "2_", 2) ? 2 : !strncmp(e, "NPC", 3) ? 3 : 0;
    if (!strcmp(e, "KillActor")) { if (!KM.dead) kf_kill(); }
    else if (!strcmp(e, "DeathEmote")) cry_death();
    else if (strcmp(e, "Decapitate")) cb_player_event(user, ev, e);
}
static void kf_his_event(void *user, const OskAnimEvent *ev, const char *e) {
    (void)user, (void)ev;
    f32 p[3];
    if (!e || !osk_actors_position(KM.ref, p, NULL)) return;
    e += !strncmp(e, "NPC", 3) ? 3 : !strncmp(e, "2_", 2) ? 2 : 0;
    if (!strcmp(e, "HitFrame")) {
        KM.hit = 1;
        fxe_blow(A.player.pos, 128.f, 24.f, p, 0x14u, KM.ref);
        osk_actors_weapon_blood(KM.ref);
    } else cb_actor_event(NULL, KM.ref, e, p);
}
static void kf_frame(f32 dt) {
    const OskCombatant *c = osk_combatant_get(KM.ref);
    const f32 t0 = KM.t;
    f32 p[3], h;
    if (!osk_actors_in_killmove(KM.ref) || !c || c->flags & OSK_CBT_F_DEAD) { km_end(); return; } /* (somebody else got it first) */
    KM.t += dt;
    km_tell(0);
    osk_body_clip_events(KM.clip, t0, fminf(KM.t, KM.len), kf_my_event, NULL);
    osk_actors_clip_events(KM.ref, KM.clip_v, t0, KM.t, kf_his_event, NULL);
    if (KM.t >= KM.len && !KM.dead) kf_kill();
    if (!KM.dead) {
        const f32 u = fminf(1.f, KM.t * 5.f), s = u * u * (3.f - 2.f * u);
        km_turn(KM.h, KM.place[0], KM.place[1], &p[0], &p[1]);
        p[0] += KM.at[0], p[1] += KM.at[1], p[2] = KM.at[2] + KM.place[2], h = KM.h - KM.place[3];
        p[2] = sit_floor(p, 60.f, KM.at[2]);
        for (int i = 0; i < 3; i++) p[i] = KM.from[i] + (p[i] - KM.from[i]) * s;
        sit_place(p, KM.turned + remainderf(h - KM.turned, 6.2831853f) * s);
    }
    if (KM.t >= KM.len) km_end();
}
static void km_body(OskBodyFrame *bf) {
    if (!KM.plays || KM.beast || (KM.by && KM.dead)) return; /* (limp) */
    bf->clip = KM.clip, bf->clip_t = KM.t, bf->clip1 = KM.eyes ? KM.clip1 : 0;
    bf->clip_w = fmaxf(0.f, fminf(1.f, fminf(KM.t * 8.f + 0.1f, (KM.len - KM.t) * 5.f)));
}
static CamTracks s_km_cams;
/* A camera animation played at `me` and turned by h, looking at `to`. 0: not there. */
static int shot_aim(const char *cam, f32 t, const f32 me[3], const f32 to[3], f32 h) {
    char nif[96];
    f32 off[3], m[9], fov[3] = {0.f, 0.f, 0.f}, q[9], x, y;
    snprintf(nif, sizeof nif, "meshes/cameras/%s.nif", cam);
    if (!cam_tracks_at(&s_km_cams, OSK_KILLCAM_KEY_PATH, osk_path_key(nif), t, off, m)) return 0;
    snprintf(nif, sizeof nif, "meshes/cameras/%s.nif#fov", cam);
    cam_tracks_at(&s_km_cams, OSK_KILLCAM_KEY_PATH, osk_path_key(nif), t, fov, q);
    f32 f[3], r[3], u[3], right[3], ahead[3], eye[3];
    km_turn(h, off[0], off[1], &x, &y);
    eye[0] = me[0] + x, eye[1] = me[1] + y, eye[2] = me[2] + off[2];
    for (int i = 0; i < 3; i++) f[i] = to[i] - eye[i];
    const f32 l = sqrtf(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]), g = sqrtf(f[0] * f[0] + f[1] * f[1]);
    if (l < 1.f || g < 1e-3f) return 0;
    for (int i = 0; i < 3; i++) f[i] /= l;
    r[0] = f[1] * l / g, r[1] = -f[0] * l / g, r[2] = 0.f;
    u[0] = r[1] * f[2] - r[2] * f[1], u[1] = r[2] * f[0] - r[0] * f[2], u[2] = r[0] * f[1] - r[1] * f[0];
    for (int i = 0; i < 3; i++) {
        right[i] = r[i] * m[0] + f[i] * m[3] + u[i] * m[6];
        ahead[i] = r[i] * m[1] + f[i] * m[4] + u[i] * m[7];
    }
    s_shot_look.yaw = A.camera.yaw, s_shot_look.pitch = A.camera.pitch, s_shot_look.on = 1;
    memcpy(A.camera.pos, eye, sizeof eye);
    camera_face(right, ahead);
    A.camera.actor_fade = 1.f;
    if (fov[0] > 0.05f) A.camera.fov_mult = 2.f * atanf(fov[0] / 0.75f) / A.settings.fov_4_3;
    return 1;
}
/* After the camera's own update: the shot. dt: real seconds: the shots' times and the cameras' own movement are not slowed (TESV.exe 0x7a77e0 divides
 * the frame's time by the time multiplier 0x12c2410). */
static void km_camera(f32 dt) {
    if (!KM.plays) return;
    if (KM.eyes) { /* his head moves as the clip has it, from straight ahead */
        A.camera.yaw = A.player.heading, A.camera.pitch *= expf(-12.f * dt);
        return;
    }
    const KmPath *path = &kKmPath[KM.path];
    KM.path_t += dt, KM.shot_t += dt;
    while (KM.shot + 1 < path->n) { /* on to the next, once the blow has landed and this one has had its time */
        if (!KM.hit || KM.shot_t < path->s[KM.shot].min) break;
        KM.shot++, KM.shot_t = 0.f;
    }
    const KmShot *s = &path->s[KM.shot];
    f32 b[12], me[3], to[3], x, y;
    const f32 k = A.player.height_scale > 0.f ? A.player.height_scale : 1.f, h = A.player.heading;
    if (KM.by) { /* it stands by the one who strikes, whoever that is */
        f32 at[3], turn;
        if (!osk_body_clip_bone(KM.strikes, kKmKind[KM_PERSON].torso, KM.t, b)) return;
        sit_at(KM.strikes, KM.t, KM.at, KM.h, at, &turn);
        km_turn(turn, b[3], b[7], &x, &y);
        me[0] = at[0] + x, me[1] = at[1] + y, me[2] = at[2] + b[11];
        memcpy(to, me, sizeof to);
        if (!s->own) osk_body_bone_pos(kKmKind[KM_PERSON].torso, to);
        shot_aim(kKmCam[s->cam], s->restarts ? KM.shot_t : KM.path_t, me, to, turn);
        return;
    }
    if (KM.beast) {
        if (!osk_actors_node_xform(beast_ref(), osk_anim_name_hash(kKmKind[KM_PERSON].torso), b)) return;
        me[0] = b[3], me[1] = b[7], me[2] = b[11];
    } else {
        if (!osk_body_clip_bone(KM.clip, kKmKind[KM_PERSON].torso, KM.t, b)) return;
        km_turn(h, b[3] * k, b[7] * k, &x, &y);
        me[0] = A.player.pos[0] + x, me[1] = A.player.pos[1] + y, me[2] = A.player.pos[2] + b[11] * k;
    }
    memcpy(to, me, sizeof to);
    if (!s->own && osk_actors_node_xform(KM.ref, osk_anim_name_hash(kKmKind[KM.kind].torso), b)) to[0] = b[3], to[1] = b[7], to[2] = b[11];
    f32 turn = h;
    if (s->own == 2) {
        km_turn(KM.h, KM.place[0], KM.place[1], &x, &y);
        me[0] = KM.at[0] + x, me[1] = KM.at[1] + y, me[2] = KM.at[2] + KM.place[2], turn = KM.h - KM.place[3];
    }
    shot_aim(kKmCam[s->cam], s->restarts ? KM.shot_t : KM.path_t, me, to, turn);
}

/* ---- the player's death, as the game shows it (camera paths under PlayerDeath: cameras/playerdeathcam01 .. 03): the view leaves
 * his eyes at once for a place by him (which has a slow way of its own and does not go with him) and looks at the body going down, limp from the first moment; the
 * first 2.5 seconds at half speed. It lasts until the last save is loaded: 5 seconds of the slowed time, 6.25 in all. */
#define DC_SLOW_S 2.5f
static int dc_active(void) { return DC.on; }
static void dc_struck(const f32 from[3], f32 damage, int ranged, int power) { /* the push of what has just killed him */
    f32 d[3] = {A.player.pos[0] - from[0], A.player.pos[1] - from[1], 0.f};
    const f32 l = sqrtf(d[0] * d[0] + d[1] * d[1]);
    if (l < 1.f) return;
    const f32 j = ranged ? 450.f : power ? 1200.f : 600.f, v = osk_death_speed(damage, ranged, 1.f);
    for (int i = 0; i < 3; i++) DC.blow[i] = d[i] / l * j, DC.vel[i] = d[i] / l * v, DC.blow_at[i] = A.player.pos[i];
    DC.blow_at[2] += 128.f * 0.65f;
}
static void dc_end(void) {
    if (DC.on) {
        osk_body_limp(NULL, 0, NULL);
        if (DC.own_eyes && A.camera.mode == OSK_CAMERA_THIRD) A.camera.mode = OSK_CAMERA_FIRST;
        A.camera.yaw = A.player.heading, A.camera.pitch = A.camera.roll = 0.f, A.camera.has_smooth = 0;
        s_shot_look.on = 0;
    }
    memset(&DC, 0, sizeof DC);
}
static void dc_watch(void) { /* once his health is known */
    if (!CB.pc.dead) {
        if (DC.on) dc_end();
        memset(DC.blow, 0, sizeof DC.blow), memset(DC.vel, 0, sizeof DC.vel);
        return;
    }
    if (DC.on || A.camera.mode == OSK_CAMERA_FREE) return;
    f32 room[2];
    const f32 k = A.player.height_scale > 0.f ? A.player.height_scale : 1.f;
    memcpy(DC.at, A.player.pos, sizeof DC.at);
    DC.at[2] += (A.player.sneaking ? 60.f : 84.f) * k;
    DC.h = A.player.heading;
    room[0] = km_room(A.player.pos, DC.h), room[1] = km_room(A.player.pos, DC.h + 3.1415927f);
    DC.cam = app_prng_next() % 100u <= 15u ? 3u : room[0] > 250.f ? 1u : room[1] > 250.f ? 2u : 3u;
    DC.on = 1, DC.t = 0.f, DC.own_eyes = KM.plays ? KM.own_eyes : A.camera.mode == OSK_CAMERA_FIRST;
    OSK_LOGI("combat: the player dies: camera %u, room %.0f %.0f", DC.cam, (double)room[0], (double)room[1]);
}
/* Before the body is posed: it stands as it stood for one frame more, and falls from there. dt: the world's. */
static void dc_body(OskBodyFrame *bf, f32 dt) {
    if (!DC.on || A.camera.mode != OSK_CAMERA_THIRD) return;
    if (!DC.limp) {
        u32 n = 0;
        const OskRagdollBody *def = osk_actors_ragdoll_bodies(osk_body_skeleton(), &n);
        OskRagdollMotion mo;
        memset(&mo, 0, sizeof mo);
        for (int i = 0; i < 3; i++) mo.vel[i] = A.player.vel[i] + DC.vel[i];
        memcpy(mo.blow_at, DC.blow_at, sizeof mo.blow_at), memcpy(mo.blow, DC.blow, sizeof mo.blow);
        DC.limp = def && !beast_shown() && osk_body_limp(def, n, &mo) ? 1 : 2;
        if (DC.limp == 1) bf->action = OSK_BODY_ACT_NONE, bf->action_t = 0.f;
        return;
    }
    if (DC.limp == 1) bf->action = OSK_BODY_ACT_NONE, bf->action_t = 0.f, osk_body_limp_step(A.col, dt), DC.seen = 1;
}
static void dc_camera(f32 dt) {
    if (!DC.on) return;
    static const char *const cam[3] = {"playerdeathcam01", "playerdeathcam02", "playerdeathcam03"};
    f32 to[3], b[12];
    A.camera.mode = OSK_CAMERA_THIRD;
    if (KM.plays) return; /* (the finishing move's first) */
    DC.t += dt;
    memcpy(to, DC.at, sizeof to);
    if (beast_shown() ? osk_actors_node_xform(beast_ref(), osk_anim_name_hash(kKmKind[KM_PERSON].torso), b) : 0) to[0] = b[3], to[1] = b[7], to[2] = b[11];
    else if (DC.seen) osk_body_bone_pos(kKmKind[KM_PERSON].torso, to);
    shot_aim(cam[DC.cam - 1u], DC.t, DC.at, to, DC.h);
}
/* ---- an arrow's (or a bolt's, or a spell's missile's) flight, when it is about to kill the last one of a fight: the camera goes with
 * it, then circles whom it struck. TESV.exe 0x752960 (whether there may be one), 0x7a6ce0 (the chance), CPTH RangedKills. */
#define AK_SLOW 0.33f
#define AK_FLIES_S 5.f
#define AK_AFTER_S 4.f
static const char *const kAkCam[2][2] = {{"projectilecam01", "base"}, {"bulletflybycam01", "baseleft"}};
static struct {
    u8 on, spell, path, hit, own_eyes;
    u32 ref, number;
    f32 t, pos[3], vel[3], at[3], turn;
} AK;
static u32 s_ak_seen; /* the last missile that was looked at */
static void ak_end(void) {
    if (!AK.on) return;
    if (!CB.pc.dead) {
        if (AK.own_eyes && A.camera.mode == OSK_CAMERA_THIRD) A.camera.mode = OSK_CAMERA_FIRST;
        km_camera_back(), A.camera.has_smooth = 0;
    }
    memset(&AK, 0, sizeof AK);
}
/* It will die of it; is that shown? d: how far off it is. */
static int ak_shown(const OskCombatant *c, f32 d, int shot) {
    OskQuestSys *qs = osk_quest_app_sys();
    const OskPlayerSkills *sk = app_skills();
    const f32 mine = sk ? (f32)sk->level : 1.f, his = app_magic_level_of(c->ref_id);
    OskActorHeard o;
    OskRecRace race;
    if (s_km_test.path >= 0) return 1;
    if (d >= 2500.f || his > mine || CB.pc.av.cur[OSK_AV_HEALTH] < 0.05f * CB.pc.av.base[OSK_AV_HEALTH] || kf_would_kill(c)) return 1; /* fVATSRangedLongDistance, fVATSRangedLowHealthPercent */
    if (osk_actors_heard(c->ref_id, &o) && osk_rec_lookup_row(&CB.race, o.race, &race, sizeof race) && race.size >= 2u) return 1;
    if (qs && osk_quest_ref_is_boss(qs, c->ref_id)) return 1;
    f32 less = shot && A.player.sneaking && !app_detects_player(c->ref_id) ? 20.f : c->flags & OSK_CBT_F_IN_COMBAT && c->target == 1 ? 0.f : 10.f; /* fVATSRangedPercentSneakKill, ..TargetNoThreat */
    if (his < 0.3f * mine) less += 10.f; /* fVATSRangedTargetLowLevelMult */
    return fmaxf(50.f, d / 25.f) - less >= (f32)(app_prng_next() % 1000u) * 0.1f; /* fVATSRangedPercentMin */
}
static const OskCombatant *ak_may(u32 i) {
    const OskCombatant *c = i < CB.cap_n ? osk_combatant_get(CB.cap_ref[i]) : NULL;
    if (AK.on || shot_active() || !c || c->flags & (OSK_CBT_F_DEAD | OSK_CBT_F_ESSENTIAL) || c->av.essential || CB.pc.hostiles_engaged > 1u || osk_combat_brawl_with(&s_brawl, c->ref_id)) return NULL;
    if (!CB.ok || CB.pc.dead || A.player.swimming || s_mount.active || sit_busy() || s_sit.active || beast_on() || QG.riding || QG.on_block || QG.ai_driven || QG.controls ||
        osk_dialogue_active() || A.camera.mode == OSK_CAMERA_FREE || DR.phase != OSK_APP_TRANSITION_NONE) return NULL;
    return c;
}
static void ak_begin(const OskCombatant *c, u32 number, int spell, const f32 pos[3], const f32 vel[3], f32 d) {
    memset(&AK, 0, sizeof AK);
    AK.on = 1, AK.ref = c->ref_id, AK.number = number, AK.spell = (u8)spell;
    AK.path = s_km_test.path >= 0 ? (u8)(s_km_test.path & 1) : !km_chance(10.f);
    memcpy(AK.pos, pos, sizeof AK.pos), memcpy(AK.vel, vel, sizeof AK.vel);
    AK.own_eyes = A.camera.mode == OSK_CAMERA_FIRST;
    if (AK.own_eyes) A.camera.mode = OSK_CAMERA_THIRD, A.camera.distance = 20.f;
    OSK_LOGI("combat: the %s that kills %08x is shown, from %.0f, camera %u", spell ? "spell" : "arrow", (unsigned)AK.ref, (double)d, AK.path);
}
static void ak_loosed(const OskArrowWorld *w, u32 number, const f32 from[3], const f32 vel[3], f32 gravity, f32 damage, int bolt) {
    f32 d = 0.f;
    const OskCombatant *c = number ? ak_may(osk_arrow_meets(w, OSK_ARROW_PLAYER, from, vel, gravity, &d)) : NULL;
    if (!c) return;
    OskHit h;
    memset(&h, 0, sizeof h);
    h.kind = OSK_HIT_ARROW, h.weapon_damage = damage, h.crit_damage = CB.pc.weapon.crit_damage, h.skill = app_skill_value(OSK_AV_MARKSMAN);
    (void)bolt;
    const u8 was = CB.by_arrow;
    CB.by_arrow = 1, s_blow_kind = 0;
    OskBlow blow = app_blow(0x14u, c->ref_id, osk_item_base(CB.weapon_form));
    blow.sneak_attack = (u8)(A.player.sneaking && !app_detects_player(c->ref_id));
    OskDefense def = c->def;
    def.blocking = (u8)osk_actors_is_blocking(c->ref_id), def.health_mult = osk_difficulty_dealt;
    osk_cperk_prepare_hit(&blow, &h, &def, &CB.gmst);
    CB.by_arrow = was;
    def.armor_rating = osk_cperk_armor_rating(blow.target, 0, def.armor_rating);
    if (osk_combat_would_kill(&h, &def, &c->av, &CB.gmst, NULL) && ak_shown(c, d, 1)) ak_begin(c, number, 0, from, vel, d);
}
/* Once a frame, after what flies has flown. */
static void ak_frame(const OskArrowWorld *w) {
    f32 p[3], v[3], d = 0.f;
    if (!AK.on) {
        const u32 n = app_magic_missile(0, p, v);
        if (!n || n == s_ak_seen) return;
        s_ak_seen = n;
        const OskCombatant *c = ak_may(osk_arrow_meets(w, OSK_ARROW_PLAYER, p, v, 0.f, &d));
        if (c && app_magic_missile_kills(n, c->ref_id) && ak_shown(c, d, 0)) ak_begin(c, n, 1, p, v, d);
        return;
    }
    if (CB.pc.dead) { ak_end(); return; }
    if (AK.hit) return;
    if (AK.spell ? app_magic_missile(AK.number, AK.pos, AK.vel) != 0 : osk_arrow_flight(AK.number, AK.pos, AK.vel)) {
        osk_actors_position(AK.ref, AK.at, &AK.turn);
        return;
    }
    const OskCombatant *c = osk_combatant_get(AK.ref);
    if (c && !(c->flags & OSK_CBT_F_DEAD) && c->av.cur[OSK_AV_HEALTH] > 0.f) { /* (it lives: it stepped aside) */
        ak_end();
        return;
    }
    AK.hit = 1;
}
static void ak_camera(f32 dt) {
    if (!AK.on) return;
    f32 b[12], to[3];
    AK.t += dt;
    if (AK.hit == 1 && AK.t >= 0.05f) AK.hit = 2, AK.t = 0.f;
    if (AK.hit < 2) {
        if (AK.t > AK_FLIES_S) { ak_end(); return; }
        for (int i = 0; i < 3; i++) to[i] = AK.pos[i] + (AK.hit ? 0.f : AK.vel[i] * dt * AK_SLOW); /* (where it will be drawn) */
        shot_aim(kAkCam[AK.path][0], AK.t, to, to, atan2f(AK.vel[0], AK.vel[1]));
        return;
    }
    if (AK.t >= AK_AFTER_S) { ak_end(); return; }
    OskActorHeard o;
    int kind = KM_PERSON;
    memcpy(to, AK.at, sizeof to), to[2] += 60.f;
    if (osk_actors_heard(AK.ref, &o))
        for (u32 r = 0; r < OSK_ARRAY_COUNT(kKmRace); r++)
            if (kKmRace[r].race == o.race) kind = kKmRace[r].kind;
    if (osk_actors_node_xform(AK.ref, osk_anim_name_hash(kKmKind[kind].torso), b)) to[0] = b[3], to[1] = b[7], to[2] = b[11];
    shot_aim(kAkCam[AK.path][1], AK.t, to, to, AK.turn);
}
int osk_app_shot_shown(void) { return !AK.on ? 0 : AK.hit ? 2 : 1; }
static int shot_active(void) { return KM.plays || DC.on || AK.on; }
static int shot_holds(void) { return KM.plays || AK.on; }
static f32 shot_time(void) { return KM.plays ? km_time() : AK.on ? AK.hit < 2 ? AK_SLOW : 1.f : DC.on && DC.t < DC_SLOW_S ? 0.5f : 1.f; }
static void km_camera_back(void) { /* before the next frame's look: the player's own angles again */
    if (s_shot_look.on) A.camera.yaw = s_shot_look.yaw, A.camera.pitch = s_shot_look.pitch, A.camera.roll = 0.f, s_shot_look.on = 0;
}
