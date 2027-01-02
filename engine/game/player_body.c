/* Player body: see player_body.h (Agent G1). */
#include "game/player_body.h"

#include <osk/records_parity.h>
#include "game/bow_rig.h"
#include "game/player_combat.h"
#include "game/tails.h"

#include <osk/hash.h>
#include <osk/mesh.h>
#include <osk/skin.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "anim/anim_props.h"
#include "anim/anim.h"
#include "asset/pak.h"
#include "asset/resource.h"
#include "asset/stream.h"
#include "core/frame.h"
#include "core/log.h"
#include "core/mem.h"
#include "core/profile.h"
#include "game/scabbard.h"
#include "game/swing_times.h"
#include "world/cull.h"

#define BMAX_BONES 128
#define BMAX_MESH 24 /* T-CHARGEN: armour + race skin + up to 9 head parts */

enum {
    CL_IDLE = 0, CL_IDLE_ARMED, CL_WALK, CL_WALK_ARMED, CL_RUN, CL_RUN_ARMED, CL_SPRINT, CL_JUMP, CL_FALL, CL_LAND,
    CL_ATT_R, CL_ATT_L, CL_POWER, CL_BLOCK, CL_BLOCK_HIT, CL_STAGGER, CL_EQUIP, CL_UNEQUIP, CL_DEATH,
    CL_DRAW, CL_HOLD, CL_LOOSE,
    CL_SNEAK_IDLE, CL_SNEAK_IDLE_ARMED, CL_SNEAK_IDLE_FISTS, CL_SNEAK_WALK, CL_SNEAK_RUN, /* issue #4: crouched (sneak) */
    CL_SPRINT_SHEATHED, /* CL_SPRINT carries a drawn weapon and goes with the stance */
    CL_SWIM_IDLE, CL_SWIM_F, CL_SWIM_B, CL_SWIM_L, CL_SWIM_R, /* (the graph's SwimState: nothing is in the hands) */
    CL_GET_UP,
    CL_COUNT
};
/* action -> clip */
static const int kActClip[OSK_BODY_ACT_COUNT] = {-1, CL_ATT_R, CL_ATT_L, CL_POWER, CL_BLOCK, CL_BLOCK_HIT, CL_STAGGER,
                                                  CL_EQUIP, CL_UNEQUIP, CL_DEATH, CL_DRAW, CL_HOLD, CL_LOOSE,
                                                  CL_BLOCK, CL_BLOCK, CL_BLOCK, /* (bashes: extra clips, act_clip) */
                                                  CL_DEATH, CL_GET_UP, CL_BLOCK};
static int whole_body(u32 a) { return a == OSK_BODY_ACT_DEATH || osk_body_act_down(a); }

#define H3 "meshes/actors/character/animations/"
#define H1 "meshes/actors/character/_1stperson/animations/"
static const char *const kClips3[CL_COUNT][3] = {
    {H3 "male/mt_idle.hkx", H3 "mt_idle.hkx", NULL}, {H3 "1hm_idle.hkx", NULL, NULL},
    {H3 "male/mt_walkforward.hkx", H3 "mt_walkforward.hkx", NULL}, {H3 "1hm_walkforward.hkx", NULL, NULL},
    {H3 "male/mt_runforward.hkx", H3 "mt_runforward.hkx", NULL}, {H3 "1hm_runforward.hkx", NULL, NULL},
    {H3 "mt_sprintforwardsword.hkx", NULL, NULL}, {H3 "mt_jump.hkx", NULL, NULL}, {H3 "mt_jumpfall.hkx", NULL, NULL},
    {H3 "mt_jumpland.hkx", NULL, NULL}, {H3 "1hm_attackright.hkx", NULL, NULL}, {H3 "1hm_attackleft.hkx", NULL, NULL},
    {H3 "1hm_attackpower.hkx", NULL, NULL}, {H3 "1hm_blockidle.hkx", NULL, NULL}, {H3 "1hm_blockhit.hkx", NULL, NULL},
    {H3 "1hm_staggerbacksmall.hkx", NULL, NULL}, {H3 "1hm_equip.hkx", NULL, NULL}, {H3 "1hm_unequip.hkx", NULL, NULL},
    {H3 "deathanimationa.hkx", H3 "1hm_staggerbacklargest.hkx", NULL},
    {NULL, NULL, NULL}, {NULL, NULL, NULL}, {NULL, NULL, NULL}, /* bow draw / hold / loose: stance clips */
    /* sneaking: Skyrim's sneak behaviour state (SneakRoot / SneakStart) plays these in the third person */
    {H3 "sneakmtidle.hkx", NULL, NULL}, {H3 "sneak1hm_idle.hkx", NULL, NULL}, {H3 "sneakh2h_idle.hkx", NULL, NULL},
    {H3 "sneakwalk_forward.hkx", NULL, NULL}, {H3 "sneakrun_forward.hkx", NULL, NULL},
    {H3 "male/mt_sprintforward.hkx", H3 "mt_sprintforward.hkx", NULL},
    {H3 "swimidle.hkx", NULL, NULL}, {H3 "swimforward.hkx", NULL, NULL}, {H3 "swimbackward.hkx", NULL, NULL},
    {H3 "swimleft.hkx", NULL, NULL}, {H3 "swimright.hkx", NULL, NULL},
    {H3 "mt_getupfromfront.hkx", NULL, NULL},
};
static const char *const kClips1[CL_COUNT][3] = {
    {H1 "mt_idle.hkx", NULL, NULL}, {H1 "1hm_idle.hkx", NULL, NULL}, {H1 "1hm_1stp_walk.hkx", NULL, NULL},
    {H1 "1hm_1stp_walk.hkx", H1 "1hm_walkforward.hkx", NULL}, {H1 "1hm_1stp_run.hkx", NULL, NULL}, {H1 "1hm_1stp_run.hkx", H1 "1hm_runforward.hkx", NULL},
    {H1 "mt_sprintforwardsword.hkx", H1 "mt_sprintforward.hkx", NULL}, {H1 "mt_jump.hkx", NULL, NULL},
    {H1 "mt_jumpfall.hkx", NULL, NULL}, {H1 "mt_jumpland.hkx", NULL, NULL}, {H1 "1hm_attackright.hkx", NULL, NULL},
    {H1 "1hm_attackleft.hkx", NULL, NULL}, {H1 "1hm_attackpower.hkx", NULL, NULL}, {H1 "1hm_blockidle.hkx", NULL, NULL},
    {H1 "1hm_blockhit.hkx", NULL, NULL}, {H1 "1hm_staggerbacksmall.hkx", NULL, NULL}, {H1 "1hm_equip.hkx", NULL, NULL},
    {H1 "1hm_unequip.hkx", NULL, NULL}, {NULL, NULL, NULL},
    {NULL, NULL, NULL}, {NULL, NULL, NULL}, {NULL, NULL, NULL}, /* (bow: stance clips) */
    {NULL, NULL, NULL}, {NULL, NULL, NULL}, {NULL, NULL, NULL}, {NULL, NULL, NULL}, {NULL, NULL, NULL}, /* (sneak: the eye only) */
    {NULL, NULL, NULL}, /* (the arms are out of sight while nothing is drawn) */
    {H1 "swimidle.hkx", NULL, NULL}, {NULL, NULL, NULL}, {NULL, NULL, NULL}, {NULL, NULL, NULL}, {NULL, NULL, NULL},
    {NULL, NULL, NULL},
};
/* The clips that go with what is fought with (CL_*), by name in each rig's folder; NULL = there is none; "a|b": b where a
 * is not in the data. */
enum { SC_COUNT = 14 };
static const u8 kStanceSlot[SC_COUNT] = {CL_IDLE_ARMED, CL_WALK_ARMED, CL_RUN_ARMED, CL_SPRINT, CL_ATT_R, CL_ATT_L, CL_POWER,
                                         CL_BLOCK, CL_BLOCK_HIT, CL_EQUIP, CL_UNEQUIP, CL_DRAW, CL_HOLD, CL_LOOSE};
#define STANCE_BLADES OSK_STANCE_COUNT /* a blade in the left hand, and one or nothing in the right */
/* A crossbow, a dwarven one (Dawnguard). They have no swings and no guard: those slots hold it aimed, let go and spanned
 * crouched (ATT_R, ATT_L, POWER), spanned (BLOCK) and the bash (BLOCK_HIT). Read when one is first taken in hand. */
#define CLIPS_XBOW (STANCE_BLADES + 1)
#define CLIP_SETS (STANCE_BLADES + 3)
static const char *const kStance3[CLIP_SETS][SC_COUNT] = {
    {"1hm_idle", "1hm_walkforward", "1hm_runforward", "mt_sprintforwardsword", "1hm_attackright", "1hm_attackleft", "1hm_attackpower",
     "1hm_blockidle", "1hm_blockhit", "1hm_equip", "1hm_unequip"},
    {"h2h_idle", NULL, NULL, "mt_sprintforwardsword", "h2h_attackright", "h2h_attackleft", "h2h_attackpowerforwardrighthand",
     "1hm_blockidle", "1hm_blockhit", "h2h_equip", "h2h_unequip"},
    {"2hm_idle", "2hm_walkforward", "2hm_runforward", "2hm_sprintforwardsword", "2hm_attackright", "2hm_attackleft", "2hm_attackpower",
     "2hm_blockidle", "2hm_blockhit", "2hc_equip", "2hc_unequip"},
    {"2hw_idle", "2hm_walkforward", "2hm_runforward", "2hw_sprintforwardsword", "2hw_attackright", "2hw_attackleft", "2hw_attackpower",
     "2hw_blockidle", "2hw_blockhit", "2hw_equip", "2hw_unequip"},
    {"bow_idleheld", "bow_walkforward", "bow_runforward", "bow_sprint", NULL, NULL, NULL,
     "bow_blockidle", "bow_blockhit", "bow_equip", "bow_unequip", "bow_drawlight", "bow_idledrawn", "bow_release"},
    {"dw1hm1hmidle", "1hm_walkforward", "1hm_runforward", "dw_sprintforwardsword", "1hm_attackright", "1hm_attackleft", "1hm_attackpower",
     "1hm_blockidle", "1hm_blockhit", "1hm_equip", "1hm_unequip"},
    {"dlc01/crossbow_idleheld", "dlc01/crossbow_walkforward", "dlc01/crossbow_runforward", "dlc01/crossbowsprintforward", "dlc01/sneakcrossbow_idledrawn", "dlc01/sneakcrossbow_release", "dlc01/sneakcrossbow_reload",
     "dlc01/crossbow_reload", "dlc01/crossbow_blockbash", "dlc01/crossbow_equip", "bow_unequip", "dlc01/crossbow_aim", "dlc01/crossbow_idledrawn", "dlc01/crossbow_release"},
    {"dlc01/crossbow_idleheld", "dlc01/crossbow_walkforward", "dlc01/crossbow_runforward", "dlc01/crossbowsprintforward", "dlc01/sneakcrossbow_idledrawndwarven", "dlc01/sneakcrossbow_releasedwarven", "dlc01/sneakcrossbow_reloaddwarven",
     "dlc01/crossbow_reloaddwarven", "dlc01/crossbow_blockbash", "dlc01/crossbow_equip", "bow_unequip", "dlc01/crossbow_aimdwarven", "dlc01/crossbow_idledrawndwarven", "dlc01/crossbow_releasedwarven"},
};
static const char *const kStance1[CLIP_SETS][SC_COUNT] = {
    {"1hm_idle", "1hm_1stp_walk|1hm_walkforward", "1hm_1stp_run|1hm_runforward", "mt_sprintforwardsword", "1hm_attackright", "1hm_attackleft", "1hm_attackpower",
     "1hm_blockidle", "1hm_blockhit", "1hm_equip", "1hm_unequip"},
    {"h2h_idle", "h2h_1stp_walk", "h2h_1stp_run", "mt_sprintforward", "h2h_attackright", "h2h_attackleft", "h2h_attackpowerforwardrighthand",
     "1hm_blockidle", "1hm_blockhit", "h2h_equip", "h2h_unequip"},
    {"2hm_idle", "2hm_1stp_walk|2hm_walkforward", "2hm_1stp_run|2hm_runforward", "2hm_sprintforwardsword", "2hm_attackright", "2hm_attackleft", "2hm_attackpower",
     "2hm_blockidle", "2hm_blockhit", "2hc_equip", "2hc_unequip"},
    {"2hw_idle", "2hm_1stp_walk|2hm_walkforward", "2hm_1stp_run|2hm_runforward", "2hw_sprintforwardsword", "2hw_attackright", "2hw_attackleft", "2hw_attackpower",
     "2hw_blockidle", "2hw_blockhit", "2hw_equip", "2hw_unequip"},
    {"bow_idleheld", "bow_1stp_walk|bow_walkforward", "bow_1stp_run|bow_runforward", "bow_sprint", NULL, NULL, NULL,
     "bow_blockidle", "bow_blockhit", "bow_equip", "bow_unequip", "bow_drawlight", "bow_idledrawn", "bow_release"},
    {"dw1hm1hmidle", "1hmlefthand_1stp_walk", "1hmlefthand_1stp_run", "dw_sprintforwardsword", "1hm_attackright", "1hm_attackleft", "1hm_attackpower",
     "1hm_blockidle", "1hm_blockhit", "1hm_equip", "1hm_unequip"},
    {"dlc01/crossbow_idleheld", "dlc01/crossbow_1stp_walk", "dlc01/crossbow_1stp_run", "dlc01/crossbowsprintforward", "dlc01/sneakcrossbow_idledrawn", "dlc01/sneakcrossbow_release", "dlc01/sneakcrossbow_reload",
     "dlc01/crossbow_reload", "dlc01/crossbow_blockbash", "dlc01/crossbow_equip", "dlc01/crossbow_unequip", "dlc01/crossbow_aim", "dlc01/crossbow_idledrawn", "dlc01/crossbow_release"},
    {"dlc01/crossbow_idleheld", "dlc01/crossbow_1stp_walk", "dlc01/crossbow_1stp_run", "dlc01/crossbowsprintforward", "dlc01/sneakcrossbow_idledrawndwarven", "dlc01/sneakcrossbow_releasedwarven", "dlc01/sneakcrossbow_reloaddwarven",
     "dlc01/crossbow_reloaddwarven", "dlc01/crossbow_blockbash", "dlc01/crossbow_equip", "dlc01/crossbow_unequip", "dlc01/crossbow_aimdwarven", "dlc01/crossbow_idledrawndwarven", "dlc01/crossbow_releasedwarven"},
};
/* More clips, in no slot of a stance: drawing a bow crouched and walking about with it drawn, and bashing (the arm back, the
 * blow, the power blow) with each kind of thing; the swing of a blade in the left hand (DW_AttackRight, for all its name:
 * LeftHandAttack_State), and the right hand's while the left one casts (MLh_1HM_AttackRight). */
enum { BASH_1H = 0, BASH_2HM, BASH_2HW, BASH_BOW, BASH_SHIELD, BASH_STAFF, BASH_TORCH, BASH_BLADES, BASH_SETS };
enum { XC_SNEAK_DRAW = 0, XC_SNEAK_HOLD, XC_SNEAK_LOOSE, XC_SNEAK_WALK, XC_SNEAK_RUN, XC_OFFHAND, XC_BESIDE_MAGIC,
       XC_DRAWN_WALK, /* 8: forward, then clockwise */
       XC_BASH = XC_DRAWN_WALK + 8,
       /* blows (blow_clip): a power attack's by the way he goes (forward, back, left, right, out of a sprint) with a one-handed
        * weapon, a greatsword, an axe or hammer; a light one out of a sprint; the left hand's; both hands'; fists; sneaking */
       XC_POWER = XC_BASH + 3 * BASH_SETS, XC_SPRINT = XC_POWER + 15,
       XC_LEFT = XC_SPRINT + 3, XC_LEFT_STAB = XC_LEFT + 5, XC_LEFT_CHOP, XC_LEFT_SPRINT,
       XC_BOTH, XC_FLURRY, XC_FLURRY_DAGGERS, XC_FIST_BOTH, XC_FIST_L,
       XC_SNEAK_R, XC_SNEAK_R_FIST = XC_SNEAK_R + 3, XC_SNEAK_L, XC_SNEAK_L_FIST, XC_SNEAK_L_POWER, XC_SNEAK_STAND, XC_SNEAK_POWER,
       /* what the left hand holds: how the arm has it, how it blocks with it; and the other ways of a blow caught (a, b) */
       XC_LEFT_ARM = XC_SNEAK_POWER + 4, XC_TORCH = XC_LEFT_ARM, XC_TORCH_ARMED, XC_TORCH_WALK, XC_TORCH_RUN, XC_TORCH_SPRINT,
       XC_SHIELD_BLOCK, XC_TORCH_BLOCK, XC_BLADES_BLOCK, XC_HIT_BOW,
       XC_HIT_SHIELD, XC_HIT_1H = XC_HIT_SHIELD + 3, XC_HIT_2HM = XC_HIT_1H + 2, XC_HIT_2HW = XC_HIT_2HM + 2,
       /* taking out what has a clip of its own (iRightHandType: dagger, axe, mace), what a spell conjures into the hand, and a
        * new shield or blade in the left hand while the right one is up (WeapEquip.hkx) */
       XC_DRAW = XC_HIT_2HW + 2, XC_AWAY = XC_DRAW + 3, XC_DRAW_BOUND = XC_AWAY + 3, XC_DRAW_BOUND_BOW, XC_SWAP_SHIELD, XC_SWAP_BLADE,
       XC_COUNT };
#define DW "bowdrawn_walk"
#define OFF "dw1hm1hm_attackright", "mlh_1hm_attackforward"
#define BASHES "1hm_blockbashintro", "1hm_blockbash", "1hm_blockbashpower", "2hm_blockbashintro", "2hm_blockbash", "2hm_blockbashpower", \
    "2hw_blockbashintro", "2hw_blockbash", "2hw_blockbashpower", "bow_blockbashintro", "bow_blockbash", "bow_blockbashpower", \
    "shd_blockbashintro", "shd_blockbash", "shd_blockbashpower", "staff_bashintro", "staff_bash", "staff_bash", \
    "tor_blockbashintro", "tor_blockbash", "tor_blockbashpower", "dw1hm1hmblockbashintro", "dw1hm1hmblockbash", "dw1hm1hmblockbashpower"
#define BLOWS \
    "1hm_attackpowerfwd", "1hm_attackpowerbwd", "1hm_attackpowerleft", "1hm_attackpowerright", "1hm_attackpowerforwardsprint", \
    "2hm_attackpowerforward", "2hm_attackpowerbwd", "2hm_attackpowerleft", "2hm_attackpowerright", "2hm_attackpowerforwardsprint", \
    "2hw_attackpowerforward", "2hw_attackpowerbwd", "2hw_attackpowerleft", "2hw_attackpowerright", "2hw_attackpowerforwardsprint", \
    "1hm_attackforwardsprint", "2hm_attackforwardsprint", "2hw_attackforwardsprint", \
    "dw_attackpowerforward", "dw_attackpowerback", "dw_attackpowerleft", "dw_attackpowerright", "1hmlefthand_attackpowerforwardsprint", \
    "dw_attackpowerstab", "dw1hm1hmblockbashpower", "1hmlefthand_attackforwardsprint", \
    "dw1hm1hm_powerattack", "dw1hm1hm_specialattackpower", "dw_attackpowerknifeslashcombo", \
    "h2h_attackrightpowerforward", "h2h_attackpowerforwardlefthand", \
    "sneak_1hmattack", "sneak_2hmattack", "sneak_2hwattack", "sneak_h2hattackrighthand", \
    "sneak_1hmattacklefthand", "sneak_h2hattacklefthand", "sneak_1hmattackpowerlefthand", "1hm_sneakattackpower", \
    "1hm_sneakattackpowerforward", "1hm_sneakattackpowerback", "1hm_sneakattackpowerleft", "1hm_sneakattackpowerright"
#define LEFTS(walk, run) \
    "tor_idle", "tor_1hmpose", walk, run, "torch_sprintforward", "shd_blockidle", "tor_blockidle", "dw1hm1hmblockidle", "bow_blockhit", \
    "shd_blockhit", "shd_blockhit_vara", "shd_blockhit_varb", "1hm_blockhita", "1hm_blockhitb", "2hm_blockhita", "2hm_blockhitb", \
    "2hw_blockhita", "2hw_blockhitb"
#define DRAWS "dag_equip", "axe_equip", "mac_equip", "dag_unequip", "axe_unequip", "mac_unequip", "1hm_boundswordequip", "bow_boundbowequip", \
    "shd_equip_1hmout", "weapsoloequip"
static const char *const kExtra[2][XC_COUNT] = {
    {"sneakbow_drawlight", "sneakbow_idledrawn", "sneakbow_release", NULL, NULL, OFF,
     DW "forward", DW "forwardright", DW "right", DW "backwardright", DW "backward", DW "backwardleft", DW "left", DW "forwardleft", BASHES, BLOWS, LEFTS(NULL, NULL), DRAWS},
    {"sneakbow_drawlight", "sneakbow_idledrawn", "sneakbow_release", "sneakbow_1stp_walk", "sneakbow_1stp_run", OFF,
     NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, BASHES, BLOWS, LEFTS("tor_1stp_walk", "tor_1stp_run"), DRAWS},
};
#undef DW
#undef OFF
#undef BASHES
#undef BLOWS
#undef LEFTS
#undef DRAWS
/* The third person's steps to every side (the graphs' *_Direction_Blend: walk and run, forward and clockwise); a set is read
 * once it is gone by. */
enum { GK_MALE = 0, GK_FEMALE, GK_1H, GK_2H, GK_BOW, GK_MAGIC, GK_SNEAK, GK_XBOW, GK_COUNT };
enum { GK_IDLE = 16, GK_SPRINT, GK_CLIPS };
#define GK_KEPT 3 /* sets in memory at once (some 250 KB each) */
#define DIRS(p) p "forward", p "forwardright", p "right", p "backwardright", p "backward", p "backwardleft", p "left", p "forwardleft"
static const char *const kGait[GK_COUNT][GK_CLIPS] = {
    {DIRS("male/mt_walk"), DIRS("male/mt_run")},
    {DIRS("female/mt_walk"), DIRS("female/mt_run"), "female/mt_idle", "female/mt_sprintforward"},
    {DIRS("1hm_walk"), DIRS("1hm_run")},
    {DIRS("2hm_walk"), DIRS("2hm_run")},
    {DIRS("bow_walk"), DIRS("bow_run")},
    {DIRS("mag_walk"), DIRS("mag_run")},
    {"sneakwalk_forward", "sneakwalk_frwrdright", "sneakwalk_right", "sneakwalk_bckwrdright", "sneakwalk_bckward", "sneakwalk_bckwrdleft",
     "sneakwalk_left", "sneakwalk_fwrwrdleft", "sneakrun_forward", "sneakrun_frwrdright", "sneakrun_right", "sneakrun_bckwrdright",
     "sneakrun_backward", "sneakrun_bckwrdleft", "sneakrun_left", "sneakrun_frwrdleft"},
    {DIRS("dlc01/crossbow_walk"), DIRS("dlc01/crossbow_run")},
};
#undef DIRS
static const char kDir3[] = H3, kDir1[] = H1;
#undef H3
#undef H1

#define CA "meshes/actors/character/character assets/"
static const char *const kMeshes3[] = {
    "meshes/armor/iron/male/cuirasslight_1.nif", "meshes/armor/iron/male/gauntlets_1.nif",
    "meshes/armor/iron/male/boots_1.nif", "meshes/armor/iron/male/helmet.nif",
    "meshes/actors/character/facegendata/facegeom/skyrim.esm/0001bcd8.nif", /* a Nord male FaceGen head (converted) */
    NULL};
static const char *const kMeshes1[] = {
    "meshes/armor/iron/male/1stpersoncuirasslight_1.nif", "meshes/armor/iron/male/gauntlets_1.nif", NULL};
#undef CA

typedef struct BSkin {
    u64 key;
    u64 src_key;
    OskResMesh res;
    u16 submesh_count;
    u8 skin_pending;
    u8 pad_s;
    u32 entries;
    OskSkinSubmesh *subs;
    u16 *entry_skel;
    OskAnimMat34 *entry_inv;
    OskAnimMat34 *pal; /* this frame (frame memory) */
} BSkin;

enum {
    MG_DUAL_IDLE = 0, MG_DUAL_EQUIP, MG_DUAL_UNEQUIP, MG_SPRINT,
    MG_DMAG_PRE_AIM_CON, MG_DMAG_PRE_AIM_CHG, MG_DMAG_AIM_CHG, MG_DMAG_AIM_LOOP, MG_DMAG_AIM_REL,
    MG_DMAG_PRE_SELF_CON, MG_DMAG_PRE_SELF_CHG, MG_DMAG_SELF_CHG, MG_DMAG_SELF_LOOP, MG_DMAG_SELF_REL,
    MG_RITUAL_CHG, MG_RITUAL_READY, MG_RITUAL_REL, /* a spell for both hands */
    MG_STAFF_SPRINT, /* a staff in both hands */
    MG_SWAP, /* another spell comes into a hand that is up */
    MG_SHARED_COUNT
};
enum {
    MGH_IDLE = 0, MGH_EQUIP, MGH_UNEQUIP, MGH_WALK, MGH_RUN,
    MGH_PRE_AIM_CON, MGH_AIM_CON, MGH_PRE_SELF_CON, MGH_SELF_CON,
    MGH_PRE_CHARGE, MGH_CHARGE, MGH_READY, MGH_RELEASE,
    MGH_SELF_PRE_CHARGE, MGH_SELF_CHARGE, MGH_SELF_READY, MGH_SELF_RELEASE,
    MGH_PRE_WARD_CHARGE, MGH_WARD_CHARGE, MGH_PRE_WARD_LOOP, MGH_WARD_LOOP, MGH_PRE_READY,
    MGH_COUNT
};
#define MG_HAND_SLOT(h, k) (MG_SHARED_COUNT + (h) * MGH_COUNT + (k))
#define MG_STAFF_SLOT(h, k) MG_HAND_SLOT(2 + (h), k)
#define MG_TOTAL (MG_SHARED_COUNT + 4 * MGH_COUNT)

static const char *const kMagShared[MG_SHARED_COUNT] = {
    "dualmagic_idle", "mrh_and_mlh_equip", "mrh_and_mlh_unequip", "magic_sprintforward",
    "dmagpreaimcon", "dmagpreaimconcharge", "dmagaimconcharge", "dmagaimconloop", "dmagaimrelease",
    "dmagpreselfcon", "dmagpreselfconcharge", "dmagselfconcharge", "dmagselfconloop", "dmagselfrelease",
    "ritualspell_charge", "ritualspell_ready", "ritualspell_release",
    "staffrightleft_sprint", "mrh_and_mlh_forceequip",
};
/* 0, 1: a spell in the left / right hand; 2, 3: a staff in it. */
static const char *const kMagHand[4][MGH_COUNT][2] = {
    {
        {"mlh_idle", NULL}, {"mlh_equip", NULL}, {"mlh_unequip", NULL},
        {"magic_lhand_1stp_walk", "mag_walkforward"}, {"magic_lhand_1stp_run", "mag_runforward"},
        {"mlh_preaimedcon", NULL}, {"mlh_aimedconcentration", NULL},
        {"mlh_preselfcon", NULL}, {"mlh_selfconcentration", NULL},
        {"mlh_precharge", NULL}, {"mlh_chargeloop", NULL}, {"mlh_readyloop", NULL}, {"mlh_release", NULL},
        {"mlh_selfprecharge", NULL}, {"mlh_selfchargeloop", NULL}, {"mlh_selfreadyloop", NULL}, {"mlh_selfrelease", NULL},
        {"mlh_prewardcharge", NULL}, {"mlh_wardcharge", NULL}, {"mlh_prewardloop", NULL}, {"mlh_wardloop", NULL},
        {"mlh_preready", NULL},
    },
    {
        {"mrh_idle", NULL}, {"mrh_equip", NULL}, {"mrh_unequip", NULL},
        {"magic_rhand_1stp_walk", "mag_walkforward"}, {"magic_rhand_1stp_run", "mag_runforward"},
        {"mrh_preaimedcon", NULL}, {"mrh_aimedconcentration", NULL},
        {"mrh_preselfcon", NULL}, {"mrh_selfconcentration", NULL},
        {"mrh_precharge", NULL}, {"mrh_chargeloop", NULL}, {"mrh_readyloop", NULL}, {"mrh_release", NULL},
        {"mrh_selfprecharge", NULL}, {"mrh_selfchargeloop", NULL}, {"mrh_selfreadyloop", NULL}, {"mrh_selfrelease", NULL},
        {"mrh_prewardcharge", NULL}, {"mrh_wardcharge", NULL}, {"mrh_prewardloop", NULL}, {"mrh_wardloop", NULL},
        {NULL, NULL}, /* the right hand goes straight to MRh_ReadyLoop */
    },
    { /* put away: the equip clip backwards */
        {"staff_idle", NULL}, {"stf_equip", NULL}, {NULL, NULL},
        {"staffmagic_1stp_walk", "staffmagic_walkarm"}, {"staffmagic_1stp_run", "staffmagic_runarm"},
        {"stfmagic_preaimcon", NULL}, {"stfmagic_aimconloop", NULL}, {NULL, NULL}, {NULL, NULL},
        {"stfmagic_precharge", NULL}, {"stfmagic_chargeloop", NULL}, {"stfmagic_readyloop", NULL}, {"stfmagic_release", NULL},
        {NULL, NULL}, {NULL, NULL}, {NULL, NULL}, {NULL, NULL}, {NULL, NULL}, {NULL, NULL}, {NULL, NULL}, {NULL, NULL},
        {"stfmagic_preready", NULL},
    },
    {
        {"staffright_idle", NULL}, {"staffright_equip", NULL}, {NULL, NULL},
        {"staffmagicright_1stp_walk", "staffmagicright_walkarm"}, {"staffmagicright_1stp_run", "staffmagicright_walkarm"},
        {"stfmagicright_preaimcon", NULL}, {"stfmagicright_aimconloop", NULL}, {NULL, NULL}, {NULL, NULL},
        {"stfmagicright_precharge", NULL}, {"stfmagicright_chargeloop", NULL}, {"stfmagicright_readyloop", NULL}, {"stfmagicright_release", NULL},
        {NULL, NULL}, {NULL, NULL}, {NULL, NULL}, {NULL, NULL}, {NULL, NULL}, {NULL, NULL}, {NULL, NULL}, {NULL, NULL},
        {NULL, NULL},
    },
};

typedef struct BMagicCache {
    u8 loaded;
    OskAnimClip clip[MG_TOTAL];
    void *mem[MG_TOTAL];
    u32 size[MG_TOTAL];
    u8 have[MG_TOTAL];
} BMagicCache;

typedef struct BExtraCache {
    OskAnimClip clip[XC_COUNT];
    void *mem[XC_COUNT];
    u8 have[XC_COUNT];
    f32 hit_t[XC_COUNT], next_t[XC_COUNT], end_t[XC_COUNT], speed[XC_COUNT];
} BExtraCache;

typedef struct BStanceCache {
    u8 loaded;
    OskAnimClip clip[SC_COUNT];
    void *mem[SC_COUNT];
    u32 size[SC_COUNT];
    u8 have[SC_COUNT];
    f32 hit_t[SC_COUNT], next_t[SC_COUNT];
} BStanceCache;

#define BMAX_SKIN_CACHE 64
typedef struct BGait {
    u8 st, left; /* 0 not read, 1 on its way (`left` clips of it), 2 there */
    f32 used;    /* when it was last gone by (B.t_idle) */
    OskAnimClip clip[GK_CLIPS];
    void *mem[GK_CLIPS];
    u32 size[GK_CLIPS];
    f32 speed[GK_CLIPS];
} BGait;

typedef struct BSkinCacheEntry {
    u64 src_key;
    u16 submesh_count;
    u32 entries;
    OskSkinSubmesh *subs;
    u16 *entry_skel;
    OskAnimMat34 *entry_inv;
} BSkinCacheEntry;

typedef struct BRig {
    int ok;
    OskAnimSkeleton skel;  /* the skeleton the body is posed and drawn on */
    OskAnimSkeleton base;  /* the one the clips were converted against (skel_mem); skel is base or extends / matches it */
    void *skel_mem;
    void *alt_mem;         /* skel's payload when it is not base (issue 4: beast tails, the female rig) */
    int tail0;             /* TailBone01 of skel, -1: no tail (game/tails.h) */
    OskAnimClip clip[CL_COUNT];
    void *clip_mem[CL_COUNT];
    u32 clip_size[CL_COUNT];
    u8 have[CL_COUNT];
    f32 hit_t[CL_COUNT], next_t[CL_COUNT];
    BStanceCache stances[CLIP_SETS];
    BMagicCache mag;
    BExtraCache extra;
    BSkinCacheEntry skin_cache[BMAX_SKIN_CACHE];
    u32 skin_cache_n;
    u8 upper[BMAX_BONES], lower[BMAX_BONES];
    u8 arm_l[BMAX_BONES], arm_r[BMAX_BONES];
    u8 arms[BMAX_BONES]; /* both, and what hangs on the body for them: weapon, shield and quiver bones */
    int spine, spines[3];
    int weapon_bone, shield_bone, sheath_bone, cam_bone, quiver_bone;
    int lmag_bone, rmag_bone, fx_bone; /* fx_bone: MagicEffectsNode, where effects on the body are */
    f32 walk_speed, run_speed, sneak_walk_speed, sneak_run_speed;
    BSkin skin[BMAX_MESH];
    u32 skin_count;
    OskAnimMat34 model[BMAX_BONES];
    f32 world[12];
    OskShadowRig shadow;
    int model_valid;
} BRig;

typedef struct BClip { char name[64]; void *mem; u32 size, used; OskAnimClip clip; } BClip; /* osk_body_clip */

typedef struct BStatic {
    u64 key;
    OskResMesh res;
    f32 axis_tip[3]; /* blade tip in mesh space (largest bounds extent) */
    u32 scb;         /* issue 4: the scabbard's submeshes (osk_scabbard_mask): left on the sheath while drawn */
    int ok;
    u8 bounds_pending;
    const OskBowSkin *bow; /* its bending twin (game/bow_rig.h), and that one's mesh */
    OskResMesh bow_res;
} BStatic;

static struct {
    int ok;
    OskBodyConfig cfg;
    BRig r3, r1;
    BStatic weapon, offhand, weapon_art, offhand_art, shield, torch, quiver, arrow; /* offhand: a weapon or staff in the left hand */
    f32 torch_w; /* the arm comes up with it */
    u32 hit_n;   /* blows caught: another clip each */
    BStatic quiver_few; /* the quiver with its arrows apart (osk/mesh.h OSK_QUIVER_KEY), for when they run low */
    u32 arrows;         /* how many are left (osk_body_set_arrows) */
    u8 bow_st, bow_ease_on; /* what the string does (OskBowState) */
    f32 bow_t, bow_ease;
    OskBodyBlow blow, blow_was; /* which blow the swings are (osk_body_set_blow), and the one before */
    f32 head[12], head_view[12]; /* the first-person camera bone as last posed, and as the view of this frame has it (osk_body_head) */
    u8 head_on, head_used;
    u32 clip_set; /* whose clips the stance slots hold: the stance, or STANCE_BLADES */
    u32 from_act; /* the action this one is blended from */
    f32 from_t, from_w, from_len;
    f32 move_dir;
    BGait gait[GK_COUNT];
    f32 go_x, go_y; /* the way he steps, eased: from the way he faces */
    int gk;         /* the set he goes by (GK_*), -1: straight on */
    u8 female;
    u32 stance, weapon_anim;
    u32 action;
    f32 action_t;
    OskAnimPose *pa, *pb, *pc, *mag_last, *mag_snap, *pd, *pe;
    f32 tail_phase; /* 0..2 pi */
    f32 t_idle, t_loco, phase, t_air, t_land, air_grace, walk_w, run_w, sprint_w, air_w, land_w, act_w, sneak_w, swim_w, swim_go, swim_x, swim_y, swim_t;
    /* spell hands: the magicbehavior graph phase of each hand (MP_*), its kind and dual flag, and seconds in it */
    u8 mp[2], mp_kind[2], mp_dual[2];
    f32 mp_t[2];
    int mag_node[2]; /* graph node (clip slot and phase) the drawn rig last posed for each hand, -1 none */
    f32 mag_xfade[2], mag_xfade_dur[2], mag_spine_xfade;
    u8 mag_last_valid, mag_was_dmag, mag_prev_fp;
    u32 last_action;
    u8 was_grounded, first_person, hidden, weapon_drawn;
    f32 actor_fade, eff_fade; /* 3rd-person close-camera visibility (0..1; default 1.0) */
    u8 wblood_on;    /* issue #4: the weapon drew blood wblood_t seconds ago (osk_body_weapon_blood) */
    f32 wblood_t;
    f32 hilt[3], tip[3];
    int blade_ok;
    BClip clips[OSK_BODY_CLIPS];
    /* in the saddle (body_ride.inc.h) */
    OskAnimPose *ride_last;
    f32 ride_world[12], ride_w, ride_arm, ride_act_t, ride_act_w, ride_from_t, ride_from_w, ride_x, ride_aim;
    u32 ride_act, ride_from; /* the action, + 1 */
    u8 riding, ride_left, ride_in;
    u32 clip_clock;
    int clip, clip_from;      /* playing, and the one it is blended from */
    int clip1; /* ... and what the first person's rig plays */
    f32 clip_t, clip_from_t, clip_w, clip_x; /* clip_x: how far that blend is */
    OskBodyMix mix;
    const void *aobj;
    OskClipProp prop[OSK_ANIM_PROPS_MAX]; /* what the clip has him hold */
    BStatic prop_mesh[OSK_ANIM_PROPS_MAX];
    int prop_bone[OSK_ANIM_PROPS_MAX], prop_clip;
    u32 prop_n;
    OskBodyStats st;
    size_t tracked;
} B;

/* M1 magic: spell hands hide the drawn weapon (right) / shield (left) and drive per-hand magic poses & hand origins. */
static struct {
    u8 magic[2];
    u8 staff[2]; /* what casts is a staff (OskBodyEquip) */
    u8 blade_l;  /* the left hand has a weapon that swings */
    u8 swap, bound; /* osk_body_set_swap */
    OskBodyMagicHand hand[2];
    u8 ok[2];
    f32 pos[2][3];
    f32 xform[2][12];
    f32 fx[12]; /* MagicEffectsNode */
    u8 fx_ok;
    f32 arrow[3]; /* the WEAPON bone */
    u8 arrow_ok;
    const struct BRig *rig; /* the body these are of (B.r1 or B.r3) */
} BH;

/* ------------------------------------------------------------------ loading */
static void *load_payload(u64 key, u32 *size_out) {
    OskPak *pak = NULL;
    const OskPakEntry *e = osk_assets_find(key, &pak);
    if (!e) return NULL;
    void *p = malloc(e->size + 16);
    if (!p) return NULL;
    if (osk_pak_read_sync(pak, e, 0, p, e->size) != (s64)e->size) { free(p); return NULL; }
    B.tracked += e->size;
    if (size_out) *size_out = e->size;
    return p;
}

static int find_bone(const OskAnimSkeleton *s, const char *name) { return osk_anim_skeleton_find(s, osk_anim_name_hash(name)); }

static f32 clip_speed(const OskAnimClip *c, const OskAnimSkeleton *s) {
    if (c->duration <= 0.f) return 0.f;
    f32 d[3] = {0, 0, 0}, yaw = 0.f;
    osk_anim_root_motion(c, s, 0.f, c->duration * 0.999f, 1, d, &yaw);
    return sqrtf(d[0] * d[0] + d[1] * d[1]) / (c->duration * 0.999f);
}

/* out[0]: the moment that counts in a clip: the blow lands, the weapon is in the hand (or away), the arm is back; out[1]: from
 * when on the next blow may follow (the attack window opens, else the attack is over); out[2]: a bash ends. */
static void hit_event(void *user, const OskAnimEvent *ev, const char *text) {
    static const char *const kHit[] = {"HitFrame", "hitframe", "weaponDraw", "weaponSheathe", "bashRelease", "StaffBashRelease"};
    f32 *out = (f32 *)user;
    static const char *const kNext[] = {"attackStop", "PowerAttackStop", "bashExit"};
    if (!text) return;
    for (u32 i = 0; out[0] < 0.f && i < OSK_ARRAY_COUNT(kHit); i++)
        if (!strcmp(text, kHit[i])) out[0] = ev->time;
    if (out[1] < 0.f && !strncmp(text, "AttackWinStart", 14)) out[1] = ev->time;
    for (u32 i = 0; out[1] < 0.f && i < OSK_ARRAY_COUNT(kNext); i++)
        if (!strcmp(text, kNext[i])) out[1] = ev->time;
    if (out[2] < 0.f && !strcmp(text, "bashExit")) out[2] = ev->time;
}
static void clip_times(OskAnimClip *c, f32 *hit_t, f32 *next_t, f32 *end_t) {
    f32 t[3] = {-1.f, -1.f, -1.f};
    osk_fix_swing_times(c, c->key, 0);
    osk_anim_events(c, 0.f, c->duration, 0, hit_event, t);
    *hit_t = t[0], *next_t = t[1];
    if (end_t) *end_t = t[2];
}

static int clip_load(BRig *r, int c, const char *path) {
    u32 size = 0;
    void *p = load_payload(osk_path_key(path), &size);
    if (!p) return 0;
    if (osk_anim_clip_bind(&r->clip[c], p, size) != OSK_OK || !osk_anim_clip_matches(&r->clip[c], &r->base, &r->base)) {
        B.tracked -= size;
        free(p);
        return 0;
    }
    r->clip[c].key = osk_path_key(path);
    r->clip_mem[c] = p;
    r->clip_size[c] = size;
    r->have[c] = 1;
    clip_times(&r->clip[c], &r->hit_t[c], &r->next_t[c], NULL);
    return 1;
}
/* Preload a stance's clip set once into r->stances[stance] (cached for the session: zero ux0: I/O on stance switches). */
static void rig_stance_prewarm(BRig *r, u32 stance, const char *dir, const char *const names[SC_COUNT]) {
    if (!r->ok || stance >= CLIP_SETS || r->stances[stance].loaded) return;
    BStanceCache *sc = &r->stances[stance];
    sc->loaded = 1;
    for (u32 k = 0; k < SC_COUNT; k++) {
        sc->hit_t[k] = sc->next_t[k] = -1.f;
        if (!names[k]) continue;
        char path[160];
        const char *bar = strchr(names[k], '|');
        snprintf(path, sizeof path, "%s%.*s.hkx", dir, bar ? (int)(bar - names[k]) : 100, names[k]);
        u32 size = 0;
        void *p = load_payload(osk_path_key(path), &size);
        if (!p && bar) {
            snprintf(path, sizeof path, "%s%s.hkx", dir, bar + 1);
            p = load_payload(osk_path_key(path), &size);
        }
        if (!p) continue;
        if (osk_anim_clip_bind(&sc->clip[k], p, size) != OSK_OK || !osk_anim_clip_matches(&sc->clip[k], &r->base, &r->base)) {
            B.tracked -= size;
            free(p);
            continue;
        }
        sc->clip[k].key = osk_path_key(path);
        sc->mem[k] = p;
        sc->size[k] = size;
        sc->have[k] = 1;
        clip_times(&sc->clip[k], &sc->hit_t[k], &sc->next_t[k], NULL);
    }
}

/* Switch active stance clips from cache in ~1 us (zero disk I/O after first load / boot prewarm). */
static void rig_stance(BRig *r, u32 stance, const char *dir, const char *const names[SC_COUNT]) {
    if (!r->ok || stance >= CLIP_SETS) return;
    if (!r->stances[stance].loaded) rig_stance_prewarm(r, stance, dir, names);
    const BStanceCache *sc = &r->stances[stance];
    for (u32 k = 0; k < SC_COUNT; k++) {
        const int c = kStanceSlot[k];
        if (c == CL_IDLE_ARMED && r->have[CL_IDLE] && !r->clip_mem[CL_IDLE]) continue;
        r->clip[c] = sc->clip[k];
        r->have[c] = sc->have[k];
        r->hit_t[c] = sc->hit_t[k], r->next_t[c] = sc->next_t[k];
    }
}

static void rig_extra_load(BRig *r, const char *dir, const char *const names[XC_COUNT]) {
    BExtraCache *x = &r->extra;
    u32 n = 0;
    for (u32 k = 0; r->ok && k < XC_COUNT; k++) {
        x->hit_t[k] = x->next_t[k] = x->end_t[k] = -1.f;
        if (!names[k]) continue;
        char path[160];
        snprintf(path, sizeof path, "%s%s.hkx", dir, names[k]);
        u32 size = 0;
        void *p = load_payload(osk_path_key(path), &size);
        if (!p) continue;
        if (osk_anim_clip_bind(&x->clip[k], p, size) != OSK_OK || !osk_anim_clip_matches(&x->clip[k], &r->base, &r->base)) {
            B.tracked -= size;
            free(p);
            continue;
        }
        x->clip[k].key = osk_path_key(path);
        x->mem[k] = p, x->have[k] = 1, n++;
        clip_times(&x->clip[k], &x->hit_t[k], &x->next_t[k], &x->end_t[k]);
        x->speed[k] = clip_speed(&x->clip[k], &r->base);
    }
    OSK_LOGI("body: %u/%d bow and bash clips", n, XC_COUNT);
}

/* Lazy-load per-hand magic clips once into r->mag (cached for the session: zero I/O after first magic equip). */
static int mag_load_one(BRig *r, int slot, const char *dir, const char *name) {
    if (!name) return 0;
    char path[160];
    snprintf(path, sizeof path, "%s%s.hkx", dir, name);
    u32 size = 0;
    void *p = load_payload(osk_path_key(path), &size);
    if (!p) return 0;
    if (osk_anim_clip_bind(&r->mag.clip[slot], p, size) != OSK_OK || !osk_anim_clip_matches(&r->mag.clip[slot], &r->base, &r->base)) {
        B.tracked -= size;
        free(p);
        return 0;
    }
    r->mag.clip[slot].key = osk_path_key(path);
    r->mag.mem[slot] = p;
    r->mag.size[slot] = size;
    r->mag.have[slot] = 1;
    return 1;
}

static void rig_magic_ensure(BRig *r, const char *dir, int is_first_person) {
    if (!r->ok || r->mag.loaded) return;
    size_t before = B.tracked;
    r->mag.loaded = 1;
    u32 loaded = 0;
    for (int i = 0; i < MG_SHARED_COUNT; i++)
        loaded += (u32)mag_load_one(r, i, dir, kMagShared[i]);
    for (int h = 0; h < 4; h++) {
        for (int k = 0; k < MGH_COUNT; k++) {
            const int slot = MG_HAND_SLOT(h, k);
            /* 3rd person prefers full-body mag_walkforward/mag_runforward over 1st-person *_1stp_* clips */
            const char *a = kMagHand[h][k][0], *b = kMagHand[h][k][1];
            if (!is_first_person && b) { const char *tmp = a; a = b; b = tmp; }
            if (mag_load_one(r, slot, dir, a) || mag_load_one(r, slot, dir, b)) loaded++;
        }
    }
    if (B.tracked > before) osk_mem_track(OSK_MEM_ACTORS, (ptrdiff_t)(B.tracked - before));
    OSK_LOGI("body: loaded %u/%d %s magic clips", loaded, MG_TOTAL, is_first_person ? "1st-person" : "3rd-person");
}

/* Bone indices and the upper / lower body and left / right arm masks of r->skel. */
static void rig_bones(BRig *r) {
    r->weapon_bone = find_bone(&r->skel, "WEAPON");
    r->shield_bone = find_bone(&r->skel, "SHIELD");
    r->sheath_bone = find_bone(&r->skel, "WeaponSword");
    r->cam_bone = find_bone(&r->skel, "Camera1st [Cam1]");
    r->quiver_bone = find_bone(&r->skel, "QUIVER");
    r->lmag_bone = find_bone(&r->skel, "NPC L MagicNode [LMag]");
    r->rmag_bone = find_bone(&r->skel, "NPC R MagicNode [RMag]");
    r->fx_bone = find_bone(&r->skel, "MagicEffectsNode");
    /* upper body = descendants of the first spine bone (parents are stored before children) */
    int spine = find_bone(&r->skel, "NPC Spine [Spn0]");
    int lclv = find_bone(&r->skel, "NPC L Clavicle [LClv]");
    int rclv = find_bone(&r->skel, "NPC R Clavicle [RClv]");
    int lpld = find_bone(&r->skel, "NPC L Pauldron");
    int rpld = find_bone(&r->skel, "NPC R Pauldron");
    for (u32 b = 0; b < r->skel.bone_count; b++) {
        int p = r->skel.parent[b];
        r->upper[b] = (u8)((int)b == spine || (p >= 0 && r->upper[p]));
        r->lower[b] = !r->upper[b];
        r->arm_l[b] = (u8)((int)b == lclv || (int)b == lpld || (p >= 0 && r->arm_l[p]));
        r->arm_r[b] = (u8)((int)b == rclv || (int)b == rpld || (p >= 0 && r->arm_r[p]));
    }
    for (u32 b = 0; b < r->skel.bone_count; b++)
        r->arms[b] = (u8)(r->arm_l[b] || r->arm_r[b] || (int)b == r->weapon_bone || (int)b == r->shield_bone || (int)b == r->quiver_bone);
    r->spine = r->spines[0] = spine;
    r->spines[1] = find_bone(&r->skel, "NPC Spine1 [Spn1]");
    r->spines[2] = find_bone(&r->skel, "NPC Spine2 [Spn2]");
    r->tail0 = osk_tail_first(&r->skel);
}

static int rig_load(BRig *r, const char *skeleton, const char *const clips[][3]) {
    memset(r, 0, sizeof *r);
    r->weapon_bone = r->shield_bone = r->sheath_bone = r->cam_bone = r->lmag_bone = r->rmag_bone = r->fx_bone = -1;
    u32 size = 0;
    u64 skel_key = osk_path_key(skeleton);
    r->skel_mem = load_payload(skel_key, &size);
    if (!r->skel_mem || osk_anim_skeleton_bind(&r->skel, r->skel_mem, size, skel_key) != OSK_OK || r->skel.bone_count > BMAX_BONES) {
        OSK_LOGW("body: skeleton %s missing/invalid", skeleton);
        free(r->skel_mem);
        r->skel_mem = NULL;
        return 0;
    }
    r->base = r->skel;
    for (int c = 0; c < CL_COUNT; c++) {
        r->hit_t[c] = r->next_t[c] = -1.f;
        for (int k = 0; k < 3 && clips[c][k]; k++) {
            if (clip_load(r, c, clips[c][k])) break;
        }
    }
    if (!r->have[CL_IDLE] && r->have[CL_IDLE_ARMED]) { /* 1st person: armed idle doubles as idle */
        r->clip[CL_IDLE] = r->clip[CL_IDLE_ARMED];
        r->have[CL_IDLE] = 1;
    }
    if (!r->have[CL_IDLE]) { OSK_LOGW("body: no idle clip for %s", skeleton); return 0; }
    /* Move initial stance 0 clip buffers into r->stances[0] so rig_stance switches never free/reload them. */
    r->stances[0].loaded = 1;
    for (u32 k = 0; k < SC_COUNT; k++) {
        const int c = kStanceSlot[k];
        r->stances[0].clip[k] = r->clip[c];
        r->stances[0].mem[k] = r->clip_mem[c];
        r->stances[0].size[k] = r->clip_size[c];
        r->stances[0].have[k] = r->have[c];
        r->stances[0].hit_t[k] = r->hit_t[c], r->stances[0].next_t[k] = r->next_t[c];
        r->clip_mem[c] = NULL;
        r->clip_size[c] = 0;
    }
    rig_bones(r);
    r->walk_speed = r->have[CL_WALK] ? clip_speed(&r->clip[CL_WALK], &r->base) : 0.f;
    r->run_speed = r->have[CL_RUN] ? clip_speed(&r->clip[CL_RUN], &r->base) : 0.f;
    if (r->walk_speed < 10.f) r->walk_speed = 82.5f; /* male mt_walkforward root motion (docs/anim) */
    if (r->run_speed < r->walk_speed * 1.2f) r->run_speed = 351.f;
    r->sneak_walk_speed = r->have[CL_SNEAK_WALK] ? clip_speed(&r->clip[CL_SNEAK_WALK], &r->skel) : 0.f;
    r->sneak_run_speed = r->have[CL_SNEAK_RUN] ? clip_speed(&r->clip[CL_SNEAK_RUN], &r->skel) : 0.f;
    if (r->sneak_walk_speed < 10.f) r->sneak_walk_speed = r->walk_speed * 0.5f;
    if (r->sneak_run_speed < r->sneak_walk_speed * 1.2f) r->sneak_run_speed = r->sneak_walk_speed * 2.5f;
    u32 n = 0;
    for (int c = 0; c < CL_COUNT; c++) n += r->have[c];
    r->ok = 1;
    OSK_LOGI("body: %s: %u bones, %u/%d clips, walk %.0f run %.0f u/s, sneak %.0f / %.0f u/s, weapon bone %d shield %d cam %d",
             skeleton, r->skel.bone_count, n, CL_COUNT, (double)r->walk_speed, (double)r->run_speed,
             (double)r->sneak_walk_speed, (double)r->sneak_run_speed, r->weapon_bone, r->shield_bone,
             r->cam_bone);
    return (int)n;
}

/* T-CHARGEN: meshes built on the CPU (osk_res_mesh_from_memory, synthetic key) read their skin palette from the
 * original pak entry they were made from. */
#define BMAX_ALIAS 64
static struct { u64 key, src; } g_alias[BMAX_ALIAS];

void osk_body_alias_mesh(u64 key, u64 src_key) {
    int free_i = -1;
    for (int i = 0; i < BMAX_ALIAS; i++) {
        if (g_alias[i].key == key) { g_alias[i].src = src_key; if (!src_key) g_alias[i].key = 0; return; }
        if (!g_alias[i].key && free_i < 0) free_i = i;
    }
    if (src_key && free_i >= 0) g_alias[free_i].key = key, g_alias[free_i].src = src_key;
}

static u64 alias_src(u64 key) {
    for (int i = 0; i < BMAX_ALIAS; i++)
        if (g_alias[i].key == key) return g_alias[i].src;
    return key;
}

static const BSkinCacheEntry *skin_cache_find(const BRig *r, u64 src_key) {
    if (!r || !r->ok || !src_key) return NULL;
    for (u32 i = 0; i < r->skin_cache_n; i++)
        if (r->skin_cache[i].src_key == src_key) return &r->skin_cache[i];
    return NULL;
}

static const BSkinCacheEntry *skin_cache_insert(BRig *r, u64 src_key, const OskMeshHeader *h, u32 base, const u8 *raw, u32 n) {
    if (!r || !r->ok || !raw || n < sizeof(OskSkinHeader)) return NULL;
    const BSkinCacheEntry *ex = skin_cache_find(r, src_key);
    if (ex) return ex;
    const OskSkinHeader *sh = (const OskSkinHeader *)raw;
    int ok = sh->magic == OSK_SKIN_MAGIC && sh->submesh_count == h->submesh_count && sh->bone_name_offset >= base &&
             sh->inv_bind_offset >= base && sh->palette_offset >= base && sh->palette_index_offset >= base &&
             sh->palette_index_offset - base + 2u * sh->palette_index_count <= n &&
             sh->palette_offset - base + 12u * sh->submesh_count <= n && sh->inv_bind_offset - base + 48u * sh->bone_count <= n &&
             sh->bone_name_offset - base + 4u * sh->bone_count <= n;
    BSkinCacheEntry tmp = {0};
    if (ok) {
        tmp.src_key = src_key;
        tmp.submesh_count = sh->submesh_count;
        tmp.entries = sh->palette_index_count;
        tmp.subs = (OskSkinSubmesh *)malloc(sizeof(OskSkinSubmesh) * tmp.submesh_count);
        tmp.entry_skel = (u16 *)malloc(2u * tmp.entries + 2);
        tmp.entry_inv = (OskAnimMat34 *)malloc(sizeof(OskAnimMat34) * tmp.entries + 4);
        ok = tmp.subs && tmp.entry_skel && tmp.entry_inv;
    }
    if (ok) {
        memcpy(tmp.subs, raw + (sh->palette_offset - base), sizeof(OskSkinSubmesh) * tmp.submesh_count);
        const u16 *mesh_bone = (const u16 *)(raw + (sh->palette_index_offset - base));
        const u32 *name_off = (const u32 *)(raw + (sh->bone_name_offset - base));
        const f32 *inv = (const f32 *)(raw + (sh->inv_bind_offset - base));
        u16 root = r->skel.hdr->root_bone < r->skel.bone_count ? r->skel.hdr->root_bone : 0;
        for (u32 j = 0; j < tmp.entries; j++) {
            u32 b = mesh_bone[j];
            u16 bone = root;
            if (b < sh->bone_count && name_off[b] >= base && name_off[b] - base < n) {
                int k = osk_anim_skeleton_find(&r->skel, osk_anim_name_hash((const char *)(raw + (name_off[b] - base))));
                if (k >= 0) bone = (u16)k;
            }
            tmp.entry_skel[j] = bone;
            memcpy(tmp.entry_inv[j], b < sh->bone_count ? inv + b * 12 : inv, sizeof(OskAnimMat34));
        }
        B.tracked += tmp.entries * (2 + sizeof(OskAnimMat34)) + sizeof(OskSkinSubmesh) * tmp.submesh_count;
    }
    if (!ok) {
        free(tmp.subs); free(tmp.entry_skel); free(tmp.entry_inv);
        return NULL;
    }
    if (r->skin_cache_n < BMAX_SKIN_CACHE) {
        r->skin_cache[r->skin_cache_n] = tmp;
        return &r->skin_cache[r->skin_cache_n++];
    }
    /* Cache full: evict oldest slot 0 */
    BSkinCacheEntry *ev = &r->skin_cache[0];
    B.tracked -= ev->entries * (2 + sizeof(OskAnimMat34)) + sizeof(OskSkinSubmesh) * ev->submesh_count;
    free(ev->subs); free(ev->entry_skel); free(ev->entry_inv);
    memmove(&r->skin_cache[0], &r->skin_cache[1], sizeof(BSkinCacheEntry) * (BMAX_SKIN_CACHE - 1));
    r->skin_cache[BMAX_SKIN_CACHE - 1] = tmp;
    return &r->skin_cache[BMAX_SKIN_CACHE - 1];
}

static const BSkinCacheEntry *skin_cache_get(BRig *r, u64 src_key) {
    const BSkinCacheEntry *hit = skin_cache_find(r, src_key);
    if (hit || !r || !r->ok || !src_key) return hit;
    OskPak *pak = NULL;
    const OskPakEntry *e = osk_assets_find(src_key, &pak);
    OskMeshHeader h;
    if (!e || e->size < sizeof h || osk_pak_read_sync(pak, e, 0, &h, sizeof h) != (s64)sizeof h) return NULL;
    if (h.magic != OSK_MESH_MAGIC || !(h.flags & OSK_MESH_F_SKINNED) || h.vertex_format != OSK_VF_SKINNED ||
        h.reserved[0] == 0 || h.reserved[0] >= e->size)
        return NULL;
    u32 base = h.reserved[0], n = e->size - base;
    u8 *raw = (u8 *)malloc(n);
    if (!raw || osk_pak_read_sync(pak, e, base, raw, n) != (s64)n) { free(raw); return NULL; }
    const BSkinCacheEntry *ce = skin_cache_insert(r, src_key, &h, base, raw, n);
    free(raw);
    return ce;
}

typedef struct BSkinAsyncReq {
    u32 gen;
    u8 is_r1;
    u64 src_key;
    OskStreamId sid;
    u8 *buf;
    struct BSkinAsyncReq *next;
} BSkinAsyncReq;
static u32 s_skin_gen = 1u;
static BSkinAsyncReq *s_skin_reqs;

static void skin_async_cancel_all(void) {
    s_skin_gen++;
    while (s_skin_reqs) {
        BSkinAsyncReq *req = s_skin_reqs;
        s_skin_reqs = req->next;
        req->next = NULL;
        if (req->sid && osk_stream_cancel(req->sid) == 1) {
            free(req->buf);
            free(req);
        }
        /* else callback will run with OSK_STREAM_CANCELLED and free req->buf + req */
    }
}

static void on_skin_stream(void *user, OskStreamId id, OskResult result, void *dst, u32 size) {
    (void)id;
    BSkinAsyncReq *req = (BSkinAsyncReq *)user;
    if (req->gen == s_skin_gen) {
        /* Unlink from active list */
        BSkinAsyncReq **pp = &s_skin_reqs;
        while (*pp && *pp != req) pp = &(*pp)->next;
        if (*pp == req) *pp = req->next;
        if (result == OSK_OK && dst && size >= sizeof(OskMeshHeader)) {
            const OskMeshHeader *h = (const OskMeshHeader *)dst;
            if (h->magic == OSK_MESH_MAGIC && (h->flags & OSK_MESH_F_SKINNED) && h->vertex_format == OSK_VF_SKINNED &&
                h->reserved[0] > 0 && h->reserved[0] < size) {
                BRig *r = req->is_r1 ? &B.r1 : &B.r3;
                if (r->ok) {
                    size_t before = B.tracked;
                    (void)skin_cache_insert(r, req->src_key, h, h->reserved[0], (const u8 *)dst + h->reserved[0],
                                            size - h->reserved[0]);
                    if (B.tracked != before) osk_mem_track(OSK_MEM_ACTORS, (ptrdiff_t)B.tracked - (ptrdiff_t)before);
                }
            }
        }
    }
    free(dst);
    free(req);
}

static int skin_async_start(BRig *r, u64 src_key) {
    if (!r || !r->ok || !src_key || !osk_stream_initialized()) return 0;
    const u8 is_r1 = (r == &B.r1) ? 1u : 0u;
    for (BSkinAsyncReq *q = s_skin_reqs; q; q = q->next)
        if (q->is_r1 == is_r1 && q->src_key == src_key) return 1; /* already in flight */
    OskPak *pak = NULL;
    const OskPakEntry *e = osk_assets_find(src_key, &pak);
    if (!e || e->size < sizeof(OskMeshHeader) || (e->flags & OSK_PAK_F_LZ4)) return 0;
    u8 *buf = (u8 *)malloc(e->size);
    BSkinAsyncReq *req = (BSkinAsyncReq *)malloc(sizeof *req);
    if (!buf || !req) { free(buf); free(req); return 0; }
    req->gen = s_skin_gen;
    req->is_r1 = is_r1;
    req->src_key = src_key;
    req->buf = buf;
    req->sid = osk_stream_request_entry(pak, e, 0, buf, e->size, 0x7ffffe00u, on_skin_stream, req);
    if (!req->sid) { free(buf); free(req); return 0; }
    req->next = s_skin_reqs;
    s_skin_reqs = req;
    return 1;
}

static int skin_populate_from_cache(BSkin *s, const BSkinCacheEntry *ce) {
    s->submesh_count = ce->submesh_count;
    s->entries = ce->entries;
    s->subs = (OskSkinSubmesh *)malloc(sizeof(OskSkinSubmesh) * s->submesh_count);
    s->entry_skel = (u16 *)malloc(2u * s->entries + 2);
    s->entry_inv = (OskAnimMat34 *)malloc(sizeof(OskAnimMat34) * s->entries + 4);
    if (!s->subs || !s->entry_skel || !s->entry_inv) {
        free(s->subs); free(s->entry_skel); free(s->entry_inv);
        s->subs = NULL; s->entry_skel = NULL; s->entry_inv = NULL;
        s->submesh_count = 0; s->entries = 0;
        return 0;
    }
    memcpy(s->subs, ce->subs, sizeof(OskSkinSubmesh) * s->submesh_count);
    memcpy(s->entry_skel, ce->entry_skel, 2u * s->entries);
    memcpy(s->entry_inv, ce->entry_inv, sizeof(OskAnimMat34) * s->entries);
    B.tracked += s->entries * (2 + sizeof(OskAnimMat34)) + sizeof(OskSkinSubmesh) * s->submesh_count;
    s->skin_pending = 0;
    return 1;
}

static int skin_load_key(BRig *r, BSkin *s, u64 key) {
    memset(s, 0, sizeof *s);
    s->key = key;
    s->src_key = alias_src(key);
    const BSkinCacheEntry *ce = skin_cache_find(r, s->src_key);
    if (!ce) {
        /* When streaming is active (in-game play), load uncached armor skin headers asynchronously so equipping
         * newly looted armor never stalls the game thread on ux0: memory card reads. */
        if (B.ok && osk_stream_initialized() && skin_async_start(r, s->src_key)) {
            s->skin_pending = 1;
            s->res = osk_res_mesh_acquire(s->key, 1e6f);
            return 1;
        }
        ce = skin_cache_get(r, s->src_key);
    }
    if (!ce || !skin_populate_from_cache(s, ce)) {
        memset(s, 0, sizeof *s);
        return 0;
    }
    s->res = osk_res_mesh_acquire(s->key, 1e6f);
    return 1;
}

static int skin_load(BRig *r, BSkin *s, const char *path) {
    return skin_load_key(r, s, osk_path_key(path));
}

static void rig_meshes(BRig *r, const char *const *list) {
    for (u32 i = 0; list && list[i] && r->skin_count < BMAX_MESH; i++) {
        if (skin_load(r, &r->skin[r->skin_count], list[i])) r->skin_count++;
        else OSK_LOGW("body: skinned mesh %s missing or not skinned", list[i]);
    }
}

static void skin_cache_clear(BRig *r) {
    for (u32 i = 0; i < r->skin_cache_n; i++) {
        BSkinCacheEntry *ce = &r->skin_cache[i];
        B.tracked -= ce->entries * (2 + sizeof(OskAnimMat34)) + sizeof(OskSkinSubmesh) * ce->submesh_count;
        free(ce->subs); free(ce->entry_skel); free(ce->entry_inv);
    }
    memset(r->skin_cache, 0, sizeof r->skin_cache);
    r->skin_cache_n = 0;
}

/* Issue 4: the skeleton the body is drawn on, by path key (0 = the one the clips were made for). Beast races have
 * TailBone01..05 appended (skeletonbeast(_female).hkx, OSK_SKEL_F_EXTENDS): on the human rig the tail's bones were
 * missing, so its vertices hung on the root bone (on the ground, left behind in a jump). A skeleton the clips cannot
 * play on is refused (returns 0, the rig is unchanged). Load time only (synchronous read). */
static int rig_use_skeleton(BRig *r, u64 key) {
    if (!r->ok) return 0;
    if (!key) key = r->base.key;
    if (r->skel.key == key) return 1;
    OskAnimSkeleton s;
    void *mem = NULL;
    if (key == r->base.key) {
        s = r->base;
    } else {
        u32 size = 0;
        mem = load_payload(key, &size);
        int ok = mem && osk_anim_skeleton_bind(&s, mem, size, key) == OSK_OK && s.bone_count <= BMAX_BONES &&
                 r->have[CL_IDLE] && osk_anim_clip_matches(&r->clip[CL_IDLE], &r->base, &s);
        if (!ok) {
            if (mem) B.tracked -= size;
            free(mem);
            return 0;
        }
    }
    if (r->alt_mem) {
        OskPak *pak = NULL;
        const OskPakEntry *e = osk_assets_find(r->skel.key, &pak);
        if (e) B.tracked -= e->size;
        free(r->alt_mem);
    }
    r->alt_mem = mem;
    r->skel = s;
    if (r == &B.r3) B.female = key == osk_path_key("meshes/actors/character/character assets female/skeleton_female.hkx") ||
                               key == osk_path_key("meshes/actors/character/character assets female/skeletonbeast_female.hkx");
    rig_bones(r);
    memset(&r->shadow, 0, sizeof r->shadow);
    r->model_valid = 0;
    /* the skins' bones by name again (a bone the old skeleton lacked was bound to the root) */
    skin_async_cancel_all();
    skin_cache_clear(r);
    for (u32 i = 0; i < r->skin_count; i++) {
        BSkin *sk = &r->skin[i];
        if (sk->skin_pending) continue;
        const BSkinCacheEntry *ce = skin_cache_get(r, alias_src(sk->key));
        if (ce && ce->entries == sk->entries) memcpy(sk->entry_skel, ce->entry_skel, 2u * sk->entries);
    }
    OSK_LOGI("body: drawn on %u bones (%016llx), tail at %d", r->skel.bone_count, (unsigned long long)key, r->tail0);
    return 1;
}

static void static_resolve_bounds(BStatic *s) {
    if (!s->ok || !s->bounds_pending || !s->res) return;
    f32 bmin[3], bmax[3];
    if (!osk_res_mesh_bounds(s->res, bmin, bmax)) return;
    int ax = 0;
    f32 best = 0.f;
    for (int i = 0; i < 3; i++) {
        f32 ext = fabsf(bmax[i]) > fabsf(bmin[i]) ? bmax[i] : bmin[i];
        if (fabsf(ext) > fabsf(best)) { best = ext; ax = i; }
    }
    s->axis_tip[0] = s->axis_tip[1] = s->axis_tip[2] = 0.f;
    s->axis_tip[ax] = best;
    s->bounds_pending = 0;
}

static void static_load_key(BStatic *s, u64 key, const char *path) {
    memset(s, 0, sizeof *s);
    if (!key) return;
    if (!osk_assets_find(key, NULL)) {
        OSK_LOGW("body: static mesh %s missing", path ? path : "(by key)");
        return;
    }
    /* Zero synchronous disk I/O on weapon/shield equip: resolve exact axis_tip lazily from resident mesh bounds. */
    s->axis_tip[1] = 64.f;
    s->res = osk_res_mesh_acquire(key, 1e6f);
    s->scb = osk_scabbard_mask(key);
    s->ok = 1;
    s->bounds_pending = 1;
    s->key = key;
    s->bow = osk_bow_skin(key);
    if (s->bow) s->bow_res = osk_res_mesh_acquire(osk_bow_skin_mesh(s->bow), 1e6f);
    static_resolve_bounds(s);
}
static void static_drop(BStatic *s) {
    if (s->res) osk_res_release(s->res);
    if (s->bow_res) osk_res_release(s->bow_res);
    memset(s, 0, sizeof *s);
}

static void static_load(BStatic *s, const char *path) {
    if (!path || !*path) { memset(s, 0, sizeof *s); return; }
    static_load_key(s, osk_path_key(path), path);
}

void osk_body_default_config(OskBodyConfig *cfg) {
    memset(cfg, 0, sizeof *cfg);
    cfg->data_root = "";
    cfg->weapon_mesh = "meshes/weapons/iron/longsword.nif";
    cfg->shield_mesh = "meshes/armor/iron/shield.nif";
    cfg->mount_paks = 1;
}

static void mount(const char *root, const char *name) {
    char path[512];
    snprintf(path, sizeof path, "%s%s", root ? root : "", name);
    if (osk_pak_mount(path)) OSK_LOGI("body: mounted %s", path);
}

OskResult osk_body_init(const OskBodyConfig *cfg) {
    memset(&B, 0, sizeof B);
    B.cfg = *cfg;
    B.actor_fade = B.eff_fade = 1.0f;
    if (cfg->mount_paks) {
        mount(cfg->data_root, "player_anims.osk"); /* 1st-person skeleton + clips (G1) */
        mount(cfg->data_root, "player_moves.osk"); /* ... of fighting with other than a one-handed weapon */
        mount(cfg->data_root, "arrows.osk");       /* arrows in flight */
        mount(cfg->data_root, "player_skin.osk");  /* 1st-person arm meshes + player armour (G1) */
        if (!osk_assets_find(osk_path_key("meshes/actors/character/character assets/skeleton.hkx"), NULL))
            mount(cfg->data_root, "anims.osk");
        osk_bow_rig_init(cfg->data_root); /* bows that bend */
    }
    B.pa = (OskAnimPose *)calloc(8, sizeof(OskAnimPose));
    if (!B.pa) return OSK_ERR_NOMEM;
    B.pb = B.pa + 1;
    B.pc = B.pa + 2;
    B.mag_last = B.pa + 3;
    B.mag_snap = B.pa + 4;
    B.pd = B.pa + 5;
    B.pe = B.pa + 6;
    B.ride_last = B.pa + 7;
    B.tracked += sizeof(OskAnimPose) * 8;
    B.st.clips3 = (u32)rig_load(&B.r3, "meshes/actors/character/character assets/skeleton.hkx", kClips3);
    B.st.clips1 = (u32)rig_load(&B.r1, "meshes/actors/character/_1stperson/characterassets/skeletonfirst.hkx", kClips1);
    B.st.ok3 = (u32)B.r3.ok;
    B.st.ok1 = (u32)B.r1.ok;
    if (B.r3.ok) {
        rig_meshes(&B.r3, cfg->meshes_3rd ? cfg->meshes_3rd : kMeshes3);
        /* Prewarm ALL weapon stances + magic clips + early-game armor skin headers behind boot splash -> zero 75-150ms equip hitches! */
        for (u32 st = 1; st <= STANCE_BLADES; st++)
            rig_stance_prewarm(&B.r3, st, kDir3, kStance3[st]);
        rig_extra_load(&B.r3, kDir3, kExtra[0]);
        rig_magic_ensure(&B.r3, kDir3, 0);
        static const char *const kPre3[] = {
            "meshes/clothes/prisoner/prisonerclothes_1.nif", "meshes/clothes/prisoner/prisonershoes_1.nif",
            "meshes/clothes/prisoner/prisonercuffs_1.nif", "meshes/actors/character/character assets/malebody_1.nif",
            "meshes/actors/character/character assets/malehands_1.nif", "meshes/actors/character/character assets/malefeet_1.nif",
            "meshes/armor/imperial/m/cuirasslight_1.nif", "meshes/armor/imperial/m/bootslight_1.nif",
            "meshes/armor/imperial/m/bracerslight_1.nif", "meshes/armor/imperial/m/helmetlight_1.nif",
            "meshes/armor/stormcloaks/cuirassm_1.nif", "meshes/armor/stormcloaks/bootsm_1.nif",
            "meshes/armor/stormcloaks/gauntletsm_1.nif", "meshes/armor/stormcloaks/helmetm_1.nif",
            "meshes/armor/iron/male/cuirass_1.nif", "meshes/armor/iron/male/boots_1.nif",
            "meshes/armor/iron/male/gauntlets_1.nif", "meshes/armor/iron/male/helmet_1.nif",
            "meshes/clothes/mageapprentice/m/robes_1.nif", "meshes/clothes/mageapprentice/m/hood_1.nif",
            NULL};
        for (u32 i = 0; kPre3[i]; i++) (void)skin_cache_get(&B.r3, osk_path_key(kPre3[i]));
    }
    if (B.r1.ok) {
        rig_meshes(&B.r1, cfg->meshes_1st ? cfg->meshes_1st : kMeshes1);
        for (u32 st = 1; st <= STANCE_BLADES; st++)
            rig_stance_prewarm(&B.r1, st, kDir1, kStance1[st]);
        rig_extra_load(&B.r1, kDir1, kExtra[1]);
        rig_magic_ensure(&B.r1, kDir1, 1);
        static const char *const kPre1[] = {
            "meshes/clothes/prisoner/1stpersonprisonerclothes_1.nif", "meshes/clothes/prisoner/prisonercuffs_1.nif",
            "meshes/actors/character/character assets/1stpersonmalebody_1.nif",
            "meshes/actors/character/character assets/1stpersonmalehands_1.nif",
            "meshes/armor/imperial/m/1stpersoncuirasslight_1.nif", "meshes/armor/imperial/m/1stpersonbracerslight_1.nif",
            "meshes/armor/stormcloaks/1stpersoncuirassm_1.nif", "meshes/armor/stormcloaks/1stpersongauntletsm_1.nif",
            "meshes/armor/iron/male/1stpersoncuirass_1.nif", "meshes/armor/iron/male/1stpersongauntlets_1.nif",
            "meshes/clothes/mageapprentice/m/1stpersonrobes_1.nif", NULL};
        for (u32 i = 0; kPre1[i]; i++) (void)skin_cache_get(&B.r1, osk_path_key(kPre1[i]));
    }
    static_load(&B.weapon, cfg->weapon_mesh);
    static_load(&B.shield, cfg->shield_mesh);
    osk_mem_track(OSK_MEM_ACTORS, (ptrdiff_t)B.tracked);
    /* Prewarm 1P+3P magic clips after initial mem_track (rig_magic_ensure tracks its own delta): removes the ~507 ms
     * synchronous I/O freeze on the first spell equip in gameplay (112 clips from player_anims.osk / anims.osk). */
    if (B.r1.ok) rig_magic_ensure(&B.r1, kDir1, 1);
    if (B.r3.ok) rig_magic_ensure(&B.r3, kDir3, 0);
    B.ok = B.r3.ok || B.r1.ok;
    B.last_action = OSK_BODY_ACT_COUNT;
    B.mag_node[0] = B.mag_node[1] = -1;
    B.mag_xfade[0] = B.mag_xfade[1] = B.mag_spine_xfade = 1.f;
    B.mag_last_valid = B.mag_was_dmag = 0;
    OSK_LOGI("body: 3rd %s (%u meshes), 1st %s (%u meshes), weapon %s, shield %s, %u KB", B.r3.ok ? "ok" : "missing",
             B.r3.skin_count, B.r1.ok ? "ok" : "missing", B.r1.skin_count, B.weapon.ok ? "ok" : "missing",
             B.shield.ok ? "ok" : "missing", (unsigned)(B.tracked >> 10));
    return OSK_OK;
}

static u32 s_gait_gen; /* (a read that ends after the body is gone) */
static void gait_free(BGait *g) {
    for (int i = 0; i < GK_CLIPS; i++) {
        if (g->mem[i]) B.tracked -= g->size[i];
        free(g->mem[i]);
    }
    memset(g, 0, sizeof *g);
}
static void rig_free(BRig *r) {
    for (u32 i = 0; i < r->skin_count; i++) {
        if (r->skin[i].res) osk_res_release(r->skin[i].res);
        free(r->skin[i].subs); free(r->skin[i].entry_skel); free(r->skin[i].entry_inv);
    }
    for (int c = 0; c < CL_COUNT; c++) free(r->clip_mem[c]);
    for (u32 st = 0; st < CLIP_SETS; st++)
        for (u32 k = 0; k < SC_COUNT; k++) free(r->stances[st].mem[k]);
    for (int k = 0; k < MG_TOTAL; k++) free(r->mag.mem[k]);
    for (int k = 0; k < XC_COUNT; k++) free(r->extra.mem[k]);
    for (u32 i = 0; i < r->skin_cache_n; i++) {
        free(r->skin_cache[i].subs); free(r->skin_cache[i].entry_skel); free(r->skin_cache[i].entry_inv);
    }
    free(r->skel_mem);
    free(r->alt_mem);
}

void osk_body_shutdown(void) {
    skin_async_cancel_all();
    s_gait_gen++;
    for (int i = 0; i < GK_COUNT; i++) gait_free(&B.gait[i]);
    rig_free(&B.r3);
    rig_free(&B.r1);
    static_drop(&B.weapon), static_drop(&B.offhand), static_drop(&B.weapon_art), static_drop(&B.offhand_art), static_drop(&B.shield), static_drop(&B.torch), static_drop(&B.quiver), static_drop(&B.quiver_few), static_drop(&B.arrow);
    for (u32 i = 0; i < B.prop_n; i++) static_drop(&B.prop_mesh[i]);
    for (u32 i = 0; i < OSK_BODY_CLIPS; i++) free(B.clips[i].mem);
    osk_bow_rig_shutdown();
    free(B.pa);
    if (B.tracked) osk_mem_track(OSK_MEM_ACTORS, -(ptrdiff_t)B.tracked);
    memset(&B, 0, sizeof B);
    memset(&BH, 0, sizeof BH);
}

/* ------------------------------------------------------------------ equipment (I1) */
static void skin_free(BSkin *s) {
    if (s->res) osk_res_release(s->res);
    B.tracked -= s->entries * (2 + sizeof(OskAnimMat34)) + sizeof(OskSkinSubmesh) * s->submesh_count;
    free(s->subs); free(s->entry_skel); free(s->entry_inv);
    memset(s, 0, sizeof *s);
}

/* Keeps skins already in `keys`, frees the others, loads the missing ones (order = keys order). Returns loaded. */
static u32 rig_set(BRig *r, const u64 *keys, u32 n) {
    if (!r->ok) return 0;
    BSkin old[BMAX_MESH];
    u32 nold = r->skin_count;
    memcpy(old, r->skin, sizeof(BSkin) * nold);
    u8 kept[BMAX_MESH] = {0};
    r->skin_count = 0;
    u32 loaded = 0;
    for (u32 i = 0; i < n && r->skin_count < BMAX_MESH; i++) {
        if (!keys[i]) continue;
        int dup = 0;
        for (u32 k = 0; k < r->skin_count; k++) dup |= r->skin[k].key == keys[i];
        if (dup) continue;
        int found = -1;
        for (u32 k = 0; k < nold && found < 0; k++)
            if (!kept[k] && old[k].key == keys[i]) found = (int)k;
        if (found >= 0) {
            kept[found] = 1;
            r->skin[r->skin_count++] = old[found];
        } else if (skin_load_key(r, &r->skin[r->skin_count], keys[i])) {
            r->skin_count++;
            loaded++;
        } else {
            OSK_LOGW("body: equipment mesh %016llx missing or not skinned", (unsigned long long)keys[i]);
        }
    }
    for (u32 k = 0; k < nold; k++)
        if (!kept[k]) skin_free(&old[k]);
    return loaded;
}

void osk_body_set_equipment(const OskBodyEquip *e) {
    if (!B.ok || !e) return;
    size_t before = B.tracked;
    const u64 was_skel = B.r3.skel.key;
    int skel_ok = 0; /* issue 4: the race's / sex's skeleton (beast tails), the first the clips play on */
    for (u32 i = 0; i < 3 && e->skeletons_3rd[i] && !skel_ok; i++) skel_ok = rig_use_skeleton(&B.r3, e->skeletons_3rd[i]);
    if (!skel_ok) rig_use_skeleton(&B.r3, 0);
    const int reskel = B.r3.skel.key != was_skel;
    u32 l3 = rig_set(&B.r3, e->meshes_3rd, e->count_3rd < BMAX_MESH ? e->count_3rd : BMAX_MESH);
    u32 l1 = rig_set(&B.r1, e->meshes_1st, e->count_1st < BMAX_MESH ? e->count_1st : BMAX_MESH);
    if (B.weapon.key != e->weapon_key) B.wblood_on = 0; /* issue #4: another weapon, clean */
    const u64 few = e->quiver_key && osk_assets_find(e->quiver_key ^ OSK_QUIVER_KEY, NULL) ? e->quiver_key ^ OSK_QUIVER_KEY : 0;
    const struct { BStatic *s; u64 key; } st[] = {{&B.weapon, e->weapon_key}, {&B.offhand, e->offhand_key}, {&B.weapon_art, e->weapon_art}, {&B.offhand_art, e->offhand_art}, {&B.shield, e->shield_key}, {&B.torch, e->torch_key},
                                                  {&B.quiver, e->quiver_key}, {&B.quiver_few, few}, {&B.arrow, e->arrow_key}};
    for (u32 i = 0; i < OSK_ARRAY_COUNT(st); i++)
        if (st[i].s->key != st[i].key) static_drop(st[i].s), static_load_key(st[i].s, st[i].key, NULL);
    BH.staff[0] = e->offhand_anim == 8, BH.staff[1] = e->weapon_anim == 8;
    BH.blade_l = e->offhand_anim != 8 && (e->offhand_anim || e->offhand_key);
    const u32 stance = osk_body_stance_of(e->weapon_anim, (e->weapon_key != 0 || e->weapon_anim) && e->weapon_anim != 8); /* (a staff: as a spell) */
    B.stance = stance;
    const u32 set = BH.blade_l && (stance == OSK_STANCE_1H || stance == OSK_STANCE_FISTS) ? STANCE_BLADES
                    : e->weapon_anim == 9 ? CLIPS_XBOW + (osk_bow_kind(osk_bow_skin(e->weapon_key)) == 3) : stance;
    if (set != B.clip_set) {
        B.clip_set = set;
        rig_stance(&B.r3, set, kDir3, kStance3[set]);
        rig_stance(&B.r1, set, kDir1, kStance1[set]);
    }
    if (e->weapon_anim != B.weapon_anim || reskel) { /* where it hangs when put away */
        static const char *const kSheath[10] = {"WeaponSword", "WeaponSword", "WeaponDagger", "WeaponAxe", "WeaponMace", "WeaponBack", "WeaponBack", "WeaponBow", "WeaponSword", "WeaponBow"};
        B.weapon_anim = e->weapon_anim;
        const char *nm = kSheath[e->weapon_anim < 10 ? e->weapon_anim : 1];
        B.r3.sheath_bone = find_bone(&B.r3.skel, nm);
        B.r1.sheath_bone = find_bone(&B.r1.skel, nm);
    }
    B.blade_ok = 0;
    osk_mem_track(OSK_MEM_ACTORS, (ptrdiff_t)B.tracked - (ptrdiff_t)before);
    OSK_LOGI("body: equipment 3rd %u meshes (%u new), 1st %u (%u new), weapon %s, shield %s", B.r3.skin_count, l3,
             B.r1.skin_count, l1, B.weapon.ok ? "yes" : "none", B.shield.ok ? "yes" : "none");
}

/* ------------------------------------------------------------------ timing API */
/* The clip of hand h that takes out (or puts away) what it casts with. */
static int mag_equip_slot(const BRig *r, int h, int eq) {
    if (BH.staff[h] && r->mag.have[MG_STAFF_SLOT(h, MGH_EQUIP)]) return MG_STAFF_SLOT(h, MGH_EQUIP);
    return MG_HAND_SLOT(h, eq ? MGH_EQUIP : MGH_UNEQUIP);
}
void osk_body_set_swap(u32 hands, int bound) { BH.swap = (u8)(hands & 3u), BH.bound = bound != 0; }
/* The clip a spell or staff comes into hand h by while the hands are up. */
static int mag_swap_slot(const BRig *r, int h) {
    return BH.staff[h] || !r->mag.have[MG_SWAP] ? mag_equip_slot(r, h, 1) : MG_SWAP;
}
/* Taking out goes by the magic hands' clips (a weapon in the right hand goes before a spell in the left). Its slot, -1 = no. */
static int mag_equips(u32 a, const BRig **rig) {
    if (a == OSK_BODY_ACT_EQUIP && BH.swap) {
        const int h = BH.swap != 1u;
        if (!BH.magic[h]) return -1;
        const BRig *r = B.r1.ok && B.r1.mag.loaded ? &B.r1 : (B.r3.ok && B.r3.mag.loaded ? &B.r3 : NULL);
        *rig = r;
        const int s = r ? mag_swap_slot(r, h) : MG_TOTAL;
        return r && r->mag.have[s] ? s : MG_TOTAL;
    }
    if ((a != OSK_BODY_ACT_EQUIP && a != OSK_BODY_ACT_UNEQUIP) || !(BH.magic[1] || (BH.magic[0] && !B.weapon.ok))) return -1;
    const BRig *r = B.r1.ok && B.r1.mag.loaded ? &B.r1 : (B.r3.ok && B.r3.mag.loaded ? &B.r3 : NULL);
    const int eq = a == OSK_BODY_ACT_EQUIP, dual = eq ? MG_DUAL_EQUIP : MG_DUAL_UNEQUIP;
    *rig = r;
    if (!r) return MG_TOTAL;
    if (BH.magic[0] && BH.magic[1] && !BH.staff[0] && !BH.staff[1] && r->mag.have[dual]) return dual;
    for (int h = 0; h < 2; h++)
        if (BH.magic[h] && r->mag.have[mag_equip_slot(r, h, eq)]) return mag_equip_slot(r, h, eq);
    return MG_TOTAL;
}

/* Which of the extra clips a blow is (the graphs' 1HM_AttackBehavior and what the IDLE records send it); -1: the stance's own. */
static int blow_clip(u32 a, const OskBodyBlow *b) {
    const int power = a == OSK_BODY_ACT_POWER, fists = B.stance == OSK_STANCE_FISTS && !BH.blade_l;
    const int set = B.stance == OSK_STANCE_GREATSWORD ? 1 : B.stance == OSK_STANCE_TWO_HANDED ? 2 : 0;
    const int dir = b->power == 2 ? 0 : b->power == 4 ? 1 : b->power == 3 ? (b->side < 0 ? 2 : 3) : b->power == 5 ? 4 : -1;
    if ((!power && a != OSK_BODY_ACT_ATTACK_R && a != OSK_BODY_ACT_ATTACK_L) || B.stance == OSK_STANCE_BOW) return -1;
    if (b->both) return fists ? (power ? XC_FIST_BOTH : -1) : !power ? XC_BOTH : b->daggers ? XC_FLURRY_DAGGERS : XC_FLURRY;
    /* attackStart with bWantCastLeft: the arm alone, straight down, while the left hand is casting. A spell only held there
     * changes nothing: left and right in turn, as ever (seen in the original too). */
    if (!power && b->casting && !b->left && !b->sprint && !b->sneaking && (fists || B.stance == OSK_STANCE_1H)) return XC_BESIDE_MAGIC;
    if (fists) return power ? (b->left ? XC_FIST_L : -1) : !b->sneaking ? -1 : b->left ? XC_SNEAK_L_FIST : XC_SNEAK_R_FIST;
    if (b->left && BH.blade_l) {
        if (power) return dir >= 0 ? XC_LEFT + dir : b->sneaking ? XC_SNEAK_L_POWER : b->thrust ? XC_LEFT_STAB : XC_LEFT_CHOP;
        return b->sprint ? XC_LEFT_SPRINT : b->sneaking ? XC_SNEAK_L : XC_OFFHAND;
    }
    if (power) return b->sneaking && !set && dir != 4 ? (dir < 0 ? XC_SNEAK_STAND : XC_SNEAK_POWER + dir) : dir < 0 ? -1 : XC_POWER + set * 5 + dir;
    if (b->sprint) return XC_SPRINT + set;
    if (b->sneaking) return XC_SNEAK_R + set;
    return -1;
}
static int s_blow_told; /* (osk_body_trace) */
void osk_body_set_blow(const OskBodyBlow *b) {
    B.blow_was = B.blow, B.blow = *b;
    B.blow.casting = BH.magic[0] && BH.hand[0].state >= OSK_BODY_MAG_CHARGING && BH.hand[0].state <= OSK_BODY_MAG_CASTING;
    s_blow_told = 0;
}

static int xbow(void) { return B.clip_set >= CLIPS_XBOW; }
/* The clip of an action on a rig; `crouched`: its sneaking variant, where it has one. NULL = none. */
static const OskAnimClip *act_clip(const BRig *r, u32 a, int crouched, const f32 **hit, const f32 **end) {
    int x = -1;
    static const f32 kNo = -1.f;
    *end = &kNo;
    if (xbow() && ((a >= OSK_BODY_ACT_BOW_DRAW && a <= OSK_BODY_ACT_BOW_LOOSE) || a == OSK_BODY_ACT_RELOAD || a == OSK_BODY_ACT_BASH || a == OSK_BODY_ACT_BASH_POWER)) {
        int c = kActClip[a];
        const int low = a == OSK_BODY_ACT_RELOAD || a == OSK_BODY_ACT_BOW_LOOSE ? CL_ATT_L : a <= OSK_BODY_ACT_BOW_LOOSE ? CL_ATT_R : -1;
        if (a == OSK_BODY_ACT_BASH || a == OSK_BODY_ACT_BASH_POWER) c = CL_BLOCK_HIT;
        else if (crouched && low >= 0 && r->have[low]) c = low;
        *hit = &r->hit_t[c];
        return r->have[c] ? &r->clip[c] : NULL;
    }
    if (a == OSK_BODY_ACT_EQUIP || a == OSK_BODY_ACT_UNEQUIP) {
        const u32 swap = a == OSK_BODY_ACT_EQUIP ? BH.swap : 0u;
        if (swap && BH.magic[swap != 1u]) return NULL; /* (that arm alone: mag_pick) */
        if (a == OSK_BODY_ACT_EQUIP && BH.bound) x = B.stance == OSK_STANCE_BOW ? XC_DRAW_BOUND_BOW : XC_DRAW_BOUND;
        else if (swap == 1u) x = B.shield.ok || B.torch.ok ? XC_SWAP_SHIELD : XC_SWAP_BLADE;
        else if (B.stance == OSK_STANCE_1H && B.weapon_anim >= 2 && B.weapon_anim <= 4) x = (a == OSK_BODY_ACT_EQUIP ? XC_DRAW : XC_AWAY) + (int)B.weapon_anim - 2;
    } else if (a >= OSK_BODY_ACT_BASH_INTRO && a <= OSK_BODY_ACT_BASH_POWER) {
        const int set = B.shield.ok ? BASH_SHIELD : B.torch.ok ? BASH_TORCH : BH.staff[1] ? BASH_STAFF : BH.blade_l ? BASH_BLADES : B.stance == OSK_STANCE_BOW ? BASH_BOW : B.stance == OSK_STANCE_GREATSWORD ? BASH_2HM
                        : B.stance == OSK_STANCE_TWO_HANDED ? BASH_2HW : BASH_1H;
        x = XC_BASH + set * 3 + (int)(a - OSK_BODY_ACT_BASH_INTRO);
    } else if (crouched && B.stance == OSK_STANCE_BOW && a >= OSK_BODY_ACT_BOW_DRAW && a <= OSK_BODY_ACT_BOW_LOOSE) {
        x = XC_SNEAK_DRAW + (int)(a - OSK_BODY_ACT_BOW_DRAW);
        if (!r->extra.have[x]) x = -1;
    } else if (a == OSK_BODY_ACT_BLOCK) x = B.shield.ok ? XC_SHIELD_BLOCK : B.torch.ok ? XC_TORCH_BLOCK : BH.blade_l ? XC_BLADES_BLOCK : -1;
    else if (a == OSK_BODY_ACT_BLOCK_HIT) { /* BlockHit_MSG; the first of a kind is the stance's own */
        const int two = B.stance == OSK_STANCE_GREATSWORD ? XC_HIT_2HM : B.stance == OSK_STANCE_TWO_HANDED ? XC_HIT_2HW : XC_HIT_1H, way = (int)(B.hit_n % 3u);
        x = B.shield.ok ? XC_HIT_SHIELD + way : B.torch.ok || BH.blade_l ? XC_HIT_BOW : way && B.stance != OSK_STANCE_BOW ? two + way - 1 : -1;
    } else x = blow_clip(a, &B.blow);
    if (x >= 0 && (x < XC_DRAWN_WALK || x >= XC_POWER) && !r->extra.have[x]) x = -1;
    if (x >= 0) {
        *hit = &r->extra.hit_t[x], *end = &r->extra.end_t[x];
        return r->extra.have[x] ? &r->extra.clip[x] : NULL;
    }
    const int c = a < OSK_BODY_ACT_COUNT ? kActClip[a] : -1;
    if (c < 0 || !r->have[c] || (a >= OSK_BODY_ACT_BASH_INTRO && a <= OSK_BODY_ACT_BASH_POWER)) return NULL;
    *hit = &r->hit_t[c];
    return &r->clip[c];
}

/* The hands are ready so long before the end of a clip that takes something out (WeapEquip.hkx' triggers WeapEquip_Out). */
static f32 draw_out(const OskAnimClip *c) {
    const BExtraCache *x = &B.r3.extra;
    if (c >= x->clip && c < x->clip + XC_COUNT) return c < x->clip + XC_DRAW + 3 ? 0.3f : 0.f;
    return B.stance == OSK_STANCE_BOW ? 0.3f : B.stance == OSK_STANCE_GREATSWORD || B.stance == OSK_STANCE_TWO_HANDED ? 0.254f : 0.f;
}
static const struct RideAct *ride_act(u32 a);
static f32 ride_time(u32 a, int what);
static u32 ride_events(u32 a, f32 t0, f32 t1, OskAnimEventFn fn, void *user);
f32 osk_body_action_duration(u32 a) {
    if (B.riding && ride_act(a)) return ride_time(a, 0);
    static const f32 kFallback[OSK_BODY_ACT_COUNT] = {0.f, 0.9f, 0.9f, 1.5f, 1.f, 0.6f, 1.0f, 1.0f, 1.0f, 2.5f, 1.6667f, 1.f, 0.8f, 0.3f, 0.8333f, 1.1333f, 1.1667f, 0.5f};
    if (a >= OSK_BODY_ACT_COUNT || a == OSK_BODY_ACT_NONE) return 0.f;
    const BRig *r = NULL;
    const int m = mag_equips(a, &r);
    if (m >= 0) return r && m < MG_TOTAL ? r->mag.clip[m].duration : 0.4f;
    const f32 *hit, *end;
    const OskAnimClip *c = B.r3.ok ? act_clip(&B.r3, a, 0, &hit, &end) : NULL;
    if (c && a == OSK_BODY_ACT_EQUIP) return c->duration - draw_out(c);
    return !c ? kFallback[a] : *end > 0.f ? *end : c->duration;
}

f32 osk_body_action_hit_time(u32 a) {
    if (B.riding && ride_act(a)) return ride_time(a, 1);
    if (a >= OSK_BODY_ACT_COUNT || a == OSK_BODY_ACT_NONE) return 0.f;
    const f32 d = osk_body_action_duration(a);
    const BRig *r = NULL;
    const int m = mag_equips(a, &r);
    if (m == MG_SWAP) return 0.333f;
    if (m >= MG_STAFF_SLOT(0, 0) && m < MG_TOTAL) return a == OSK_BODY_ACT_EQUIP ? 0.333f : d - 0.333f; /* Stf_Equip, StaffRight_Equip weaponDraw */
    if (m >= 0) return 0.5f * d;
    const f32 *hit, *end;
    if (a == OSK_BODY_ACT_EQUIP && BH.swap == 1u && !BH.bound) return B.torch.ok ? 0.f : B.shield.ok ? 0.303f : 0.16f; /* (the graph's triggers) */
    if (B.r3.ok && act_clip(&B.r3, a, 0, &hit, &end) && *hit >= 0.f) return *hit;
    return a == OSK_BODY_ACT_BASH_INTRO ? 0.3f : a == OSK_BODY_ACT_BASH ? 0.2667f : (a == OSK_BODY_ACT_EQUIP || a == OSK_BODY_ACT_UNEQUIP ? 0.5f : 0.4f) * d;
}

f32 osk_body_action_next_time(u32 a) {
    if (B.riding && ride_act(a)) return ride_time(a, 2);
    if (a >= OSK_BODY_ACT_COUNT || a == OSK_BODY_ACT_NONE) return 0.f;
    const f32 *hit, *end;
    const OskAnimClip *c = B.r3.ok ? act_clip(&B.r3, a, 0, &hit, &end) : NULL;
    const f32 t = !c ? -1.f : c >= B.r3.extra.clip && c < B.r3.extra.clip + XC_COUNT ? B.r3.extra.next_t[c - B.r3.extra.clip] : B.r3.next_t[c - B.r3.clip];
    if (t >= 0.f) return t;
    return 0.67f * osk_body_action_duration(a); /* as the one-handed swings: 0.867 of 1.3 s */
}

u32 osk_body_action_events(u32 a, f32 t0, f32 t1, OskAnimEventFn fn, void *user) {
    if (a >= OSK_BODY_ACT_COUNT || a == OSK_BODY_ACT_NONE || t1 <= t0) return 0;
    if (B.riding && ride_act(a)) return ride_events(a, t0, t1, fn, user);
    const BRig *r = NULL;
    const f32 *hit, *end;
    if (mag_equips(a, &r) >= 0) return 0;
    const OskAnimClip *c = B.r3.ok ? act_clip(&B.r3, a, B.sneak_w > 0.5f, &hit, &end) : NULL;
    return c ? osk_anim_events(c, t0, t1 - t0, 0, fn, user) : 0;
}

typedef struct BHits { f32 *t; u32 n, max; } BHits;
static void hits_event(void *user, const OskAnimEvent *ev, const char *text) {
    BHits *h = (BHits *)user;
    if (h->n < h->max && text && (!strcmp(text, "HitFrame") || !strcmp(text, "hitframe"))) h->t[h->n++] = ev->time;
}
u32 osk_body_action_hits(u32 a, f32 *t, u32 max) {
    BHits h = {t, 0, max};
    if (!max) return 0;
    osk_body_action_events(a, 0.f, 60.f, hits_event, &h);
    if (!h.n) t[h.n++] = osk_body_action_hit_time(a);
    return h.n;
}
static void heard_event(void *user, const OskAnimEvent *ev, const char *text) {
    f32 *t = (f32 *)user;
    if (!text) return;
    if (t[0] < 0.f && (!strcmp(text, "weaponSwing") || !strcmp(text, "weaponLeftSwing"))) t[0] = ev->time;
    if (t[1] < 0.f && !strcmp(text, "preHitFrame")) t[1] = ev->time;
}
void osk_body_action_heard(u32 a, f32 t[2]) {
    t[0] = t[1] = -1.f;
    osk_body_action_events(a, 0.f, 60.f, heard_event, t);
    for (int i = 0; i < 2; i++)
        if (t[i] < 0.f) t[i] = fmaxf(0.f, osk_body_action_hit_time(a) - 0.1f * (f32)(i + 1)); /* (as most clips have it) */
}
int osk_body_action_move(u32 a, f32 t0, f32 t1, f32 out[2]) {
    out[0] = out[1] = 0.f;
    const f32 *hit, *end;
    const OskAnimClip *c = B.r3.ok && !B.riding ? act_clip(&B.r3, a, 0, &hit, &end) : NULL;
    if (!c || t1 <= t0 || t0 >= c->duration) return 0;
    f32 d[3] = {0, 0, 0}, yaw = 0.f;
    osk_anim_root_motion(c, &B.r3.base, t0, (t1 < c->duration ? t1 : c->duration) - t0, 0, d, &yaw);
    out[0] = d[0], out[1] = d[1];
    return 1;
}

int osk_body_blade(f32 hilt[3], f32 tip[3]) {
    if (!B.blade_ok) return 0;
    memcpy(hilt, B.hilt, sizeof B.hilt);
    memcpy(tip, B.tip, sizeof B.tip);
    return 1;
}

const OskBodyStats *osk_body_stats(void) { return &B.st; }

/* ------------------------------------------------------------------ animation */
static f32 approach(f32 v, f32 target, f32 rate, f32 dt) {
    f32 s = rate * dt;
    return v < target ? (v + s > target ? target : v + s) : (v - s < target ? target : v - s);
}

/* out[b] = nlerp(out[b], src[b], w) only for masked bones. */
static void blend_masked(OskAnimPose *out, const OskAnimPose *src, f32 w, const u8 *mask, u32 n) {
    if (w >= 1.f) {
        for (u32 b = 0; b < n; b++) {
            if (!mask[b]) continue;
            out->qx[b] = src->qx[b];
            out->qy[b] = src->qy[b];
            out->qz[b] = src->qz[b];
            out->qw[b] = src->qw[b];
            out->tx[b] = src->tx[b];
            out->ty[b] = src->ty[b];
            out->tz[b] = src->tz[b];
            out->s[b] = src->s[b];
        }
        return;
    }
    for (u32 b = 0; b < n; b++) {
        if (!mask[b]) continue;
        f32 d = out->qx[b] * src->qx[b] + out->qy[b] * src->qy[b] + out->qz[b] * src->qz[b] + out->qw[b] * src->qw[b];
        f32 s = d < 0.f ? -w : w, iw = 1.f - w;
        f32 x = out->qx[b] * iw + src->qx[b] * s, y = out->qy[b] * iw + src->qy[b] * s;
        f32 z = out->qz[b] * iw + src->qz[b] * s, q = out->qw[b] * iw + src->qw[b] * s;
        f32 l = sqrtf(x * x + y * y + z * z + q * q);
        l = l > 1e-8f ? 1.f / l : 0.f;
        out->qx[b] = x * l, out->qy[b] = y * l, out->qz[b] = z * l, out->qw[b] = q * l;
        out->tx[b] += (src->tx[b] - out->tx[b]) * w;
        out->ty[b] += (src->ty[b] - out->ty[b]) * w;
        out->tz[b] += (src->tz[b] - out->tz[b]) * w;
        out->s[b] += (src->s[b] - out->s[b]) * w;
    }
}

static void sample_into(const BRig *r, int c, f32 t, int loop, OskAnimPose *p) {
    osk_anim_pose_bind(&r->skel, p);
    const f32 at = osk_anim_time(&r->clip[c], t, loop);
    osk_anim_sample(&r->clip[c], at, p);
    if (r->tail0 >= 0) osk_tails_sample(&r->clip[c], at, B.t_idle, p);
}

/* ---- steps to every side ---- */
typedef struct GaitReq { u32 gen; u8 kind, clip; u32 size; } GaitReq;
static void gait_read(void *user, OskStreamId id, OskResult res, void *dst, u32 size) {
    GaitReq *q = (GaitReq *)user;
    (void)id;
    if (q->gen != s_gait_gen || B.gait[q->kind].st != 1) { free(dst), free(q); return; }
    BGait *g = &B.gait[q->kind];
    const int i = q->clip;
    if (res == OSK_OK && osk_anim_clip_bind(&g->clip[i], dst, size) == OSK_OK && osk_anim_clip_matches(&g->clip[i], &B.r3.base, &B.r3.base)) {
        char path[128];
        snprintf(path, sizeof path, "%s%s.hkx", kDir3, kGait[q->kind][i]);
        g->clip[i].key = osk_path_key(path);
        g->mem[i] = dst, g->size[i] = size;
        g->speed[i] = clip_speed(&g->clip[i], &B.r3.base);
        B.tracked += size;
        osk_mem_track(OSK_MEM_ACTORS, (ptrdiff_t)size);
    } else free(dst);
    if (!--g->left) g->st = 2;
    free(q);
}
static void gait_want(int k) {
    BGait *g = &B.gait[k];
    g->used = B.t_idle;
    if (g->st || !osk_stream_initialized()) return;
    int n = 0, old = -1;
    for (int i = 0; i < GK_COUNT; i++)
        if (B.gait[i].st == 2) n++, old = old < 0 || B.gait[i].used < B.gait[old].used ? i : old;
    if (n >= GK_KEPT) {
        const size_t was = B.tracked;
        gait_free(&B.gait[old]);
        osk_mem_track(OSK_MEM_ACTORS, (ptrdiff_t)B.tracked - (ptrdiff_t)was);
    }
    g->st = 1, g->left = 1;
    for (int i = 0; i < GK_CLIPS; i++) {
        char path[128];
        OskPak *pak = NULL;
        if (!kGait[k][i]) continue;
        snprintf(path, sizeof path, "%s%s.hkx", kDir3, kGait[k][i]);
        const OskPakEntry *e = osk_assets_find(osk_path_key(path), &pak);
        void *p = e ? malloc(e->size + 16) : NULL;
        GaitReq *q = p ? (GaitReq *)malloc(sizeof *q) : NULL;
        if (!q) { free(p); continue; }
        q->gen = s_gait_gen, q->kind = (u8)k, q->clip = (u8)i, q->size = e->size;
        g->left++;
        if (!osk_stream_request_entry(pak, e, 0, p, e->size, 0x7ffffd00u, gait_read, q)) free(p), free(q), g->left--;
    }
    if (!--g->left) g->st = 2;
}
/* The two neighbours of the way he steps, and how much of the second: 0 = the set is not there (all of it). */
static int gait_pick(int k, int run, int *i, int *j, f32 *w) {
    if (k < 0 || B.gait[k].st != 2) return 0;
    const f32 at = atan2f(B.go_x, B.go_y) * (4.f / 3.14159265f) + 8.f; /* eighths of a turn */
    *i = 8 * run + ((int)at & 7), *j = 8 * run + (((int)at + 1) & 7);
    *w = at - floorf(at);
    return B.gait[k].mem[*i] && B.gait[k].mem[*j];
}
static int gait_into(const BRig *r, int k, int run, f32 phase, const OskAnimClip *tail_of, OskAnimPose *out, OskAnimPose *tmp) {
    int i, j;
    f32 w;
    if (r != &B.r3 || !gait_pick(k, run, &i, &j, &w)) return 0;
    const BGait *g = &B.gait[k];
    osk_anim_pose_bind(&r->skel, out);
    osk_anim_sample(&g->clip[i], phase * g->clip[i].duration, out);
    if (w > 0.01f) {
        osk_anim_pose_bind(&r->skel, tmp);
        osk_anim_sample(&g->clip[j], phase * g->clip[j].duration, tmp);
        osk_anim_blend(out, out, tmp, w, r->skel.bone_count);
    }
    if (r->tail0 >= 0) osk_tails_sample(tail_of, phase * tail_of->duration, B.t_idle, out);
    return 1;
}
/* One clip of the set (GK_IDLE, GK_SPRINT). */
static int gait_one(const BRig *r, int k, int c, f32 t, const OskAnimClip *tail_of, OskAnimPose *out) {
    if (r != &B.r3 || B.gait[k].st != 2 || !B.gait[k].mem[c]) return 0;
    const f32 at = osk_anim_time(&B.gait[k].clip[c], t, 1);
    osk_anim_pose_bind(&r->skel, out);
    osk_anim_sample(&B.gait[k].clip[c], at, out);
    if (r->tail0 >= 0) osk_tails_sample(tail_of, at, B.t_idle, out);
    return 1;
}
/* Which set he goes by now. */
static void gait_step(const OskBodyFrame *f, f32 dt) {
    if (f->speed > 5.f) {
        const f32 k = B.walk_w < 0.05f ? 1.f : fminf(dt * 10.f, 1.f), x = sinf(f->move_dir), y = cosf(f->move_dir);
        B.go_x += (x - B.go_x) * k, B.go_y += (y - B.go_y) * k;
        if (B.go_x * B.go_x + B.go_y * B.go_y < 0.02f) B.go_x = x, B.go_y = y; /* (right about) */
    }
    B.gk = -1;
    if (!B.r3.ok || f->first_person || f->hidden) return;
    const int magic = f->weapon_drawn && (BH.magic[0] || BH.magic[1]) && (BH.magic[0] || !B.weapon.ok) && (BH.magic[1] || !B.offhand.ok);
    if (B.female) gait_want(GK_FEMALE);
    B.gk = !f->weapon_drawn ? (B.female ? GK_FEMALE : GK_MALE) : magic ? GK_MAGIC : B.stance == OSK_STANCE_BOW ? (xbow() ? GK_XBOW : GK_BOW)
           : B.stance == OSK_STANCE_GREATSWORD || B.stance == OSK_STANCE_TWO_HANDED ? GK_2H : GK_1H;
    const int aside = f->speed > 5.f && B.go_y < 0.995f;
    if (B.sneak_w > 0.f && aside) gait_want(GK_SNEAK);
    if (B.gk == GK_FEMALE) return;
    if (aside || B.gk == GK_MAGIC) gait_want(B.gk);
    else if (B.go_y >= 0.995f) B.gk = -1; /* (straight on: the set's own clip) */
}
/* How long one step is and how fast it goes, in the set. */
static int gait_measure(int k, int run, f32 *len, f32 *speed) {
    int i, j;
    f32 w;
    if (!gait_pick(k, run, &i, &j, &w)) return 0;
    const BGait *g = &B.gait[k];
    *len = g->clip[i].duration + (g->clip[j].duration - g->clip[i].duration) * w;
    *speed = g->speed[i] + (g->speed[j] - g->speed[i]) * w;
    return *len > 0.1f && *speed > 10.f;
}

/* Which way a bone points in the model, in a pose (x y z w). */
static void bone_turn(const BRig *r, const OskAnimPose *p, int bone, f32 q[4]) {
    q[0] = q[1] = q[2] = 0.f, q[3] = 1.f;
    for (int b = bone; b >= 0; b = r->skel.parent[b]) { /* q = local(b) * q */
        const f32 ax = p->qx[b], ay = p->qy[b], az = p->qz[b], aw = p->qw[b], x = q[0], y = q[1], z = q[2], w = q[3];
        q[0] = aw * x + ax * w + ay * z - az * y;
        q[1] = aw * y - ax * z + ay * w + az * x;
        q[2] = aw * z + ax * y - ay * x + az * w;
        q[3] = aw * w - ax * x - ay * y - az * z;
    }
}
/* The upper body of `act` over legs that do something else: its spine keeps the way it points (an archer's hips are
 * turned aside, and the aim with them). */
static void spine_keep(const BRig *r, const OskAnimPose *legs, OskAnimPose *act) {
    const int s = r->spine;
    if (s < 0 || r->skel.parent[s] < 0) return;
    f32 want[4], par[4];
    bone_turn(r, act, s, want);
    bone_turn(r, legs, r->skel.parent[s], par);
    const f32 ax = -par[0], ay = -par[1], az = -par[2], aw = par[3], x = want[0], y = want[1], z = want[2], w = want[3];
    act->qx[s] = aw * x + ax * w + ay * z - az * y;
    act->qy[s] = aw * y - ax * z + ay * w + az * x;
    act->qz[s] = aw * z + ax * y - ay * x + az * w;
    act->qw[s] = aw * w - ax * x - ay * y - az * z;
}

/* The sway's own clock: its speed follows the gait, so the angle is what adds up. (speed * time since the start jumps by
 * whole turns a second when the speed changes, the more the longer the game has run.) */
static void tail_tick(f32 dt) {
    const f32 turn = 2.f * 3.14159265f;
    B.tail_phase += turn * (0.40f + 0.50f * B.walk_w) * dt;
    B.tail_phase -= turn * floorf(B.tail_phase / turn);
}
/* Without tails.osk (or before it is read) the tail hangs and sways by itself. */
static void tail_pose(const BRig *r, OskAnimPose *p) {
    if (r->tail0 >= 0 && !osk_tails_ready()) osk_tail_hang(p, r->tail0, B.tail_phase, B.walk_w, B.air_w);
}

/* The sprint of a rig: with the weapon in hand, or arms free. -1 = it has none. */
static int sprint_clip(const BRig *r, int armed) {
    if (!armed && r->have[CL_SPRINT_SHEATHED]) return CL_SPRINT_SHEATHED;
    return r->have[CL_SPRINT] ? CL_SPRINT : r->have[CL_SPRINT_SHEATHED] ? CL_SPRINT_SHEATHED : -1;
}

static f32 loco_time(const BRig *r, const OskAnimClip *c) {
    /* 1st-person *_1stp_walk / *_1stp_run / magic_sprintforward clips are multi-stride continuous loops (1.6..12 s),
     * not single-cycle 3rd-person gait clips: multiplying by 3P B.phase would speed them up 2.4x-14x! */
    return (r == &B.r1 && c->duration > 1.3f) ? B.t_loco : B.phase * c->duration;
}

static void sample_mag_into(const BRig *r, int slot, f32 t, int loop, OskAnimPose *p) {
    osk_anim_pose_bind(&r->skel, p);
    const f32 at = osk_anim_time(&r->mag.clip[slot], t, loop);
    osk_anim_sample(&r->mag.clip[slot], at, p);
    if (r->tail0 >= 0) osk_tails_sample(&r->mag.clip[slot], at, B.t_idle, p);
}

/* Spell casting follows Skyrim's magicbehavior.hkx (1st and 3rd person alike, Animations.bsa): every magic clip plays
 * at speed 1.0, a pre clip hands over to its loop at its Out event, and the graph's states blend over its variables
 * (blendDefault 0.2 s; 2FrameBlendTransition 0.067 s; "none" cuts). Each hand is in one graph phase (MP_*), kept
 * from the magic state; a fire-and-forget release plays its whole clip, up to its Equipped_Event. */
enum { MP_IDLE = 0, MP_CHARGE, MP_READY, MP_CAST, MP_RELEASE };
#define MAG_BLEND 0.2f     /* blendDefault: DefaultBlendTransition / CastBlendTransition */
#define MAG_BLEND_2F 0.067f /* 2FrameBlendTransition: PreAimedCon -> AimedConcentration */

/* Out event times (animationdatasinglefile.txt, the same in both projects); 0 = the clip's end. The 1st-person clips
 * carry no events, so the times are here; a clip shorter than its time hands over at its end. */
#define MAG_OUT_PRECHARGE 4.333f      /* MRh/MLh_PreChargeOut */
#define MAG_OUT_SELF_PRECHARGE 0.5f   /* MRh_SelfPreCharge MRh_PreChargeOut */
#define MAG_OUT_PREREADY 0.5f         /* MLh_PreReady MLh_PreAimedOut */
#define MAG_OUT_PREAIMEDCON 0.2997f   /* MRh/MLh_PreAimedCon Pre(AimedConcentration|Charge)Out */
#define MAG_OUT_PRESELFCON 0.5f       /* MRh/MLh_PreSelfCon PreSelfConOut */
#define MAG_OUT_PREWARDCHARGE 0.4667f /* MRh/MLh_PreWardCharge PreChargeOut */
#define MAG_OUT_PREWARDLOOP 0.2333f   /* MRh/MLh_PreWardLoop PreWardLoopOut */
#define MAG_OUT_DMAG_AIM_FF 0.466f    /* DMagPreAimConCharge, aimed fire-and-forget */
#define MAG_OUT_DMAG_CHARGE 0.533f    /* DMagPreAimConCharge (aimed conc, ward) / DMagPreSelfConCharge */
#define MAG_OUT_DMAG_SELFCON 0.3667f  /* DMagPreSelfCon */
#define MAG_OUT_STAFF_PRECHARGE 0.5f  /* StfMagic(Right)_PreCharge */
#define MAG_OUT_STAFF_PREREADY 0.333f /* StfMagic_PreReady */
#define MAG_OUT_STAFF_PREAIMCON_L 0.233f /* StfMagic_PreAimCon; the right's as a spell's */

typedef struct MagPick {
    int slot;      /* MG_* clip, -1 none */
    f32 t;         /* its local time */
    u8 loop, idle; /* the clip loops; the hand is at rest (locomotion may move it) */
    int pre;       /* the pre clip this loop follows in its graph state, -1 none */
    f32 pre_blend; /* blend from that pre clip into the loop (0 = cut) */
} MagPick;

/* One graph state: pre plays once (local time t) until its Out time, then loop runs; either may be -1. */
static void mag_chain(const BRig *r, MagPick *p, int pre, f32 out, int loop, f32 pre_blend, f32 t) {
    const u8 *have = r->mag.have;
    if (pre >= 0 && have[pre]) {
        f32 o = r->mag.clip[pre].duration;
        if (out > 0.f && out < o) o = out;
        if (t < o || loop < 0 || !have[loop]) {
            p->slot = pre, p->t = t, p->loop = 0;
            return;
        }
        t -= o;
        p->pre = pre, p->pre_blend = pre_blend;
    }
    if (loop >= 0 && have[loop]) p->slot = loop, p->t = t, p->loop = 1;
}

static int mag_is_dmag(int slot) { return slot >= MG_DMAG_PRE_AIM_CON && slot <= MG_RITUAL_REL; }

/* Seconds a fire-and-forget release of hand h (kind, dual) lasts: its clip up to the Equipped_Event (its end). */
static f32 mag_release_len(int h, u8 kind, int dual) {
    const BRig *r = B.r1.ok && B.r1.mag.loaded ? &B.r1 : (B.r3.ok && B.r3.mag.loaded ? &B.r3 : NULL);
    const int self = kind == OSK_BODY_MAG_SELF_FF;
    int s = dual == 2 && r && r->mag.have[MG_RITUAL_REL] ? MG_RITUAL_REL : dual ? (self ? MG_DMAG_SELF_REL : MG_DMAG_AIM_REL) : MG_HAND_SLOT(h, self ? MGH_SELF_RELEASE : MGH_RELEASE);
    if (r && BH.staff[h] && r->mag.have[MG_STAFF_SLOT(h, MGH_RELEASE)]) s = MG_STAFF_SLOT(h, MGH_RELEASE);
    return r && r->mag.have[s] ? r->mag.clip[s].duration : 0.f;
}

/* The clip, time and loop of hand h (0 left, 1 right) on rig r. A dual-cast clip (dmag*) poses both arms and the upper
 * body; the right hand then follows the left. */
static void mag_pick(const BRig *r, int h, const OskBodyFrame *f, MagPick *p) {
    const u8 *have = r->mag.have;
    /* A staff has its own clips, and no others for a spell on oneself than for one that is aimed. */
    const int stf = BH.staff[h] && have[MG_STAFF_SLOT(h, MGH_IDLE)];
    const int both = BH.magic[0] && BH.magic[1] && !BH.staff[0] && !BH.staff[1];
    const u8 ph = B.mp[h];
    u8 kd = B.mp_kind[h];
    if (stf) kd = kd == OSK_BODY_MAG_AIMED_FF || kd == OSK_BODY_MAG_SELF_FF ? OSK_BODY_MAG_AIMED_FF : OSK_BODY_MAG_AIMED_CONC;
    const f32 t = B.mp_t[h];
    p->slot = p->pre = -1;
    p->t = B.t_idle, p->loop = 1, p->idle = 0, p->pre_blend = 0.f;
#define HS(k) MG_HAND_SLOT(stf ? 2 + h : h, k)
    if (ph == MP_IDLE && f->action == OSK_BODY_ACT_EQUIP && BH.swap) { /* that hand alone, the other as it is */
        const int s = BH.swap >> h & 1u ? mag_swap_slot(r, h) : -1;
        if (s >= 0 && have[s] && f->action_t < r->mag.clip[s].duration) {
            p->slot = s, p->t = f->action_t, p->loop = 0;
            return;
        }
    } else if (ph == MP_IDLE && (f->action == OSK_BODY_ACT_UNEQUIP || f->action == OSK_BODY_ACT_EQUIP)) {
        const int eq = f->action == OSK_BODY_ACT_EQUIP;
        const int s = both && have[eq ? MG_DUAL_EQUIP : MG_DUAL_UNEQUIP] ? (eq ? MG_DUAL_EQUIP : MG_DUAL_UNEQUIP)
                                                                           : mag_equip_slot(r, h, eq);
        if (have[s]) { /* osk_body_action_duration is this clip's length: speed 1 */
            const f32 d3 = osk_body_action_duration(f->action), d = r->mag.clip[s].duration;
            p->slot = s, p->t = d3 > 0.f ? f->action_t * d / d3 : f->action_t, p->loop = 0;
            if (stf && !eq) p->t = p->t < d ? d - p->t : 0.f;
            return;
        }
    }
    if (ph != MP_IDLE && ph != MP_CAST && both && B.mp_dual[h] == 2 && have[MG_RITUAL_CHG] && have[MG_RITUAL_READY] && have[MG_RITUAL_REL]) {
        if (ph == MP_CHARGE) mag_chain(r, p, MG_RITUAL_CHG, 0.f, MG_RITUAL_READY, 0.f, t);
        else mag_chain(r, p, -1, 0.f, ph == MP_READY ? MG_RITUAL_READY : MG_RITUAL_REL, 0.f, t);
        p->loop = ph != MP_RELEASE && p->loop;
    } else if (ph != MP_IDLE && both && B.mp_dual[h]) { /* Dual_CastBehavior */
        switch (ph) {
        case MP_CHARGE:
            if (kd == OSK_BODY_MAG_AIMED_FF) mag_chain(r, p, MG_DMAG_PRE_AIM_CHG, MAG_OUT_DMAG_AIM_FF, MG_DMAG_AIM_CHG, 0.f, t);
            else if (kd == OSK_BODY_MAG_SELF_FF) mag_chain(r, p, MG_DMAG_PRE_SELF_CHG, MAG_OUT_DMAG_CHARGE, MG_DMAG_SELF_CHG, 0.f, t);
            else if (kd != OSK_BODY_MAG_SELF_CONC) mag_chain(r, p, MG_DMAG_PRE_AIM_CHG, MAG_OUT_DMAG_CHARGE, MG_DMAG_AIM_CHG, 0.f, t);
            break; /* dual self concentration charges in the idle pose (its charge state has no clip) */
        case MP_READY: mag_chain(r, p, -1, 0.f, kd == OSK_BODY_MAG_SELF_FF ? MG_DMAG_SELF_CHG : MG_DMAG_AIM_CHG, 0.f, t); break;
        case MP_CAST:
            if (kd == OSK_BODY_MAG_AIMED_CONC) mag_chain(r, p, MG_DMAG_PRE_AIM_CON, 0.f, MG_DMAG_AIM_LOOP, 0.f, t);
            else mag_chain(r, p, MG_DMAG_PRE_SELF_CON, MAG_OUT_DMAG_SELFCON, MG_DMAG_SELF_LOOP, 0.f, t); /* self conc, ward */
            break;
        default: mag_chain(r, p, kd == OSK_BODY_MAG_SELF_FF ? MG_DMAG_SELF_REL : MG_DMAG_AIM_REL, 0.f, -1, 0.f, t); break;
        }
    } else {
        switch (ph) {
        case MP_CHARGE:
            if (kd == OSK_BODY_MAG_AIMED_FF) mag_chain(r, p, HS(MGH_PRE_CHARGE), stf ? MAG_OUT_STAFF_PRECHARGE : MAG_OUT_PRECHARGE, HS(MGH_CHARGE), 0.f, t);
            else if (kd == OSK_BODY_MAG_SELF_FF) /* only the right hand has a self pre-charge state */
                mag_chain(r, p, h ? HS(MGH_SELF_PRE_CHARGE) : -1, MAG_OUT_SELF_PRECHARGE, HS(MGH_SELF_CHARGE), 0.f, t);
            else if (kd == OSK_BODY_MAG_AIMED_CONC) mag_chain(r, p, -1, 0.f, HS(MGH_CHARGE), 0.f, t);
            else if (kd == OSK_BODY_MAG_SELF_CONC) mag_chain(r, p, -1, 0.f, HS(MGH_WARD_CHARGE), 0.f, t);
            else mag_chain(r, p, HS(MGH_PRE_WARD_CHARGE), MAG_OUT_PREWARDCHARGE, HS(MGH_WARD_CHARGE), 0.f, t);
            break;
        case MP_READY:
            if (kd == OSK_BODY_MAG_SELF_FF) mag_chain(r, p, -1, 0.f, HS(MGH_SELF_READY), 0.f, t);
            else mag_chain(r, p, HS(MGH_PRE_READY), stf ? MAG_OUT_STAFF_PREREADY : MAG_OUT_PREREADY, HS(MGH_READY), 0.f, t); /* left: MLh_PreReady */
            break;
        case MP_CAST:
            if (kd == OSK_BODY_MAG_AIMED_CONC)
                mag_chain(r, p, HS(MGH_PRE_AIM_CON), stf && !h ? MAG_OUT_STAFF_PREAIMCON_L : MAG_OUT_PREAIMEDCON, HS(MGH_AIM_CON), MAG_BLEND_2F, t);
            else if (kd == OSK_BODY_MAG_SELF_CONC) mag_chain(r, p, HS(MGH_PRE_SELF_CON), MAG_OUT_PRESELFCON, HS(MGH_SELF_CON), 0.f, t);
            else mag_chain(r, p, HS(MGH_PRE_WARD_LOOP), MAG_OUT_PREWARDLOOP, HS(MGH_WARD_LOOP), 0.f, t);
            break;
        case MP_RELEASE:
            mag_chain(r, p, HS(kd == OSK_BODY_MAG_SELF_FF ? MGH_SELF_RELEASE : MGH_RELEASE), 0.f, -1, 0.f, t);
            break;
        default: break;
        }
    }
    if (p->slot >= 0) return;
    p->slot = p->pre = -1;
    p->t = B.t_idle, p->loop = 1, p->idle = 1;
    if (both && have[MG_DUAL_IDLE]) p->slot = MG_DUAL_IDLE;
    else if (have[HS(MGH_IDLE)]) p->slot = HS(MGH_IDLE);
#undef HS
}

/* Graph phase of each spell hand from the magic state (osk_body_update, once a frame). */
static void mag_phases_update(const OskBodyFrame *f, f32 dt) {
    for (int h = 0; h < 2; h++) {
        const u8 st = BH.magic[h] ? BH.hand[h].state : OSK_BODY_MAG_NONE;
        const u8 kd = BH.hand[h].kind;
        u8 ph = MP_IDLE;
        if (st == OSK_BODY_MAG_CHARGING) ph = MP_CHARGE;
        else if (st == OSK_BODY_MAG_READY) ph = MP_READY;
        else if (st == OSK_BODY_MAG_CASTING) ph = MP_CAST;
        else if (st == OSK_BODY_MAG_RELEASE && B.mp[h] == MP_READY) ph = MP_RELEASE; /* concentration ends to the ready pose */
        if (ph == MP_IDLE && B.mp[h] == MP_RELEASE && BH.magic[h] && (f->weapon_drawn || f->action != OSK_BODY_ACT_NONE))
            ph = MP_RELEASE; /* the magic state is idle again after 0.22 s; the clip plays on to its Equipped_Event */
        if (ph != MP_RELEASE) B.mp_kind[h] = kd, B.mp_dual[h] = BH.hand[h].dual; /* (a release keeps what was cast) */
        if (ph != B.mp[h]) {
            B.mp[h] = ph, B.mp_t[h] = 0.f;
        } else {
            B.mp_t[h] += dt;
        }
        if (ph == MP_CHARGE || ph == MP_READY || ph == MP_CAST) B.mp_t[h] = BH.hand[h].t; /* the magic state's own clock */
        if (B.mp[h] == MP_RELEASE && B.mp_t[h] >= mag_release_len(h, B.mp_kind[h], B.mp_dual[h])) B.mp[h] = MP_IDLE, B.mp_t[h] = 0.f;
    }
}

/* osk_body_trace (osk-sim OSK_BODY_TRACE): one log line a frame for the drawn rig: the magic clip of each hand, its time,
 * the blend, and where the magic nodes are (model space), to measure snaps between casting states. */
static int s_body_trace;
void osk_body_trace(int on) { s_body_trace = on; }
static const char *mag_slot_name(int slot) {
    if (slot < 0) return "-";
    if (slot < MG_SHARED_COUNT) return kMagShared[slot];
    const int h = (slot - MG_SHARED_COUNT) / MGH_COUNT /* 2, 3: staffs */, k = (slot - MG_SHARED_COUNT) % MGH_COUNT;
    return kMagHand[h][k][0] ? kMagHand[h][k][0] : "?";
}
static void body_trace_line(const BRig *r, const OskBodyFrame *f, const int clip[2], const f32 t[2], const f32 blend[2]) {
    static u32 frame;
    frame++;
    if (!s_body_trace) return;
    const int blows = f->action == OSK_BODY_ACT_ATTACK_R || f->action == OSK_BODY_ACT_ATTACK_L || f->action == OSK_BODY_ACT_POWER;
    if (blows && !s_blow_told) {
        const int x = blow_clip(f->action, &B.blow);
        OSK_LOGI("bodytrace blow: %s", x >= 0 ? kExtra[f->first_person != 0][x] : f->action == OSK_BODY_ACT_ATTACK_R ? "the stance's right" : f->action == OSK_BODY_ACT_ATTACK_L ? "the stance's left" : "the stance's power");
    }
    s_blow_told = blows;
    f32 p[2][3] = {{0}};
    for (int h = 0; h < 2; h++) {
        const int b = h ? r->rmag_bone : r->lmag_bone;
        if (b >= 0) p[h][0] = r->model[b][3], p[h][1] = r->model[b][7], p[h][2] = r->model[b][11];
    }
    OSK_LOGI("bodytrace %u %s L %d/%d %s %.3f %.2f | R %d/%d %s %.3f %.2f | lmag %.2f %.2f %.2f rmag %.2f %.2f %.2f | act %u %.2f", frame,
             f->first_person ? "1P" : "3P", BH.hand[0].state, BH.hand[0].kind, mag_slot_name(clip[0]), (double)t[0], (double)blend[0],
             BH.hand[1].state, BH.hand[1].kind, mag_slot_name(clip[1]), (double)t[1], (double)blend[1], (double)p[0][0], (double)p[0][1],
             (double)p[0][2], (double)p[1][0], (double)p[1][1], (double)p[1][2], (unsigned)f->action, (double)f->action_t);
}

/* The pose of an action's clip, standing and crouched mixed as the body is. 0 = the rig has no clip for it. */
static int act_sample(const BRig *r, u32 a, f32 t, OskAnimPose *out, OskAnimPose *tmp) {
    const f32 *hit, *end;
    const OskAnimClip *c = act_clip(r, a, 0, &hit, &end);
    if (!c) return 0;
    const int loops = a == OSK_BODY_ACT_BLOCK || a == OSK_BODY_ACT_BOW_HOLD;
    osk_anim_pose_bind(&r->skel, out);
    osk_anim_sample(c, osk_anim_time(c, t, loops), out);
    if (r->tail0 >= 0) osk_tails_sample(c, osk_anim_time(c, t, loops), B.t_idle, out);
    const OskAnimClip *s = B.sneak_w > 0.f ? act_clip(r, a, 1, &hit, &end) : NULL;
    if (s && s != c) {
        osk_anim_pose_bind(&r->skel, tmp);
        osk_anim_sample(s, osk_anim_time(s, t, loops), tmp);
        osk_anim_blend(out, out, tmp, B.sneak_w, r->skel.bone_count);
    }
    return 1;
}
/* Walking about with the string drawn: the eight BowDrawn_Walk* clips by the way one goes. */
static int drawn_walk(const BRig *r, OskAnimPose *out, OskAnimPose *tmp) {
    const f32 at = B.move_dir * (4.f / 3.14159265f) + 8.f; /* eighths of a turn */
    const int i = (int)at & 7, j = (i + 1) & 7;
    const f32 w = at - floorf(at);
    const OskAnimClip *a = &r->extra.clip[XC_DRAWN_WALK + i], *b = &r->extra.clip[XC_DRAWN_WALK + j];
    if (!r->extra.have[XC_DRAWN_WALK + i] || !r->extra.have[XC_DRAWN_WALK + j]) return 0;
    osk_anim_pose_bind(&r->skel, out);
    osk_anim_sample(a, B.phase * a->duration, out);
    if (w > 0.f) {
        osk_anim_pose_bind(&r->skel, tmp);
        osk_anim_sample(b, B.phase * b->duration, tmp);
        osk_anim_blend(out, out, tmp, w, r->skel.bone_count);
    }
    return 1;
}
/* The game's BowAttackSpineTwistModifier: the back bends up or down with the aim, a third in each of its three bones. */
static void spine_twist(const BRig *r, OskAnimPose *p, f32 angle) {
    const f32 h = angle / 6.f, sn = sinf(h), cs = cosf(h);
    for (int k = 0; k < 3; k++) {
        const int b = r->spines[k];
        if (b < 0 || r->skel.parent[b] < 0) continue;
        f32 q[4];
        bone_turn(r, p, r->skel.parent[b], q);
        /* the body's side (its x) as the bone's parent sees it: q^-1 (1 0 0) q */
        const f32 ax = 1.f - 2.f * (q[1] * q[1] + q[2] * q[2]), ay = 2.f * (q[0] * q[1] - q[3] * q[2]), az = 2.f * (q[0] * q[2] + q[3] * q[1]);
        const f32 x = p->qx[b], y = p->qy[b], z = p->qz[b], w = p->qw[b], tx = ax * sn, ty = ay * sn, tz = az * sn;
        p->qx[b] = cs * x + tx * w + ty * z - tz * y;
        p->qy[b] = cs * y - tx * z + ty * w + tz * x;
        p->qz[b] = cs * z + tx * y - ty * x + tz * w;
        p->qw[b] = cs * w - tx * x - ty * y - tz * z;
    }
}
static int bow_act(u32 a) { return a >= OSK_BODY_ACT_BOW_DRAW && a <= OSK_BODY_ACT_BOW_LOOSE; }

/* ---- clips of the whole body played by name (osk_body_clip) ---- */
static BClip *clip_at(int h) { return h > 0 && h <= OSK_BODY_CLIPS && B.clips[h - 1].mem ? &B.clips[h - 1] : NULL; }
static int clip_have(const char *name) {
    for (u32 i = 0; i < OSK_BODY_CLIPS; i++)
        if (B.clips[i].mem && !strcmp(B.clips[i].name, name)) { B.clips[i].used = ++B.clip_clock; return (int)i + 1; }
    return 0;
}
static u64 clip_key(const char *name) {
    char path[160];
    const int first = !strncmp(name, OSK_BODY_CLIP_1ST, sizeof OSK_BODY_CLIP_1ST - 1u);
    snprintf(path, sizeof path, "%s%s.hkx", first ? kDir1 : kDir3, first ? name + sizeof OSK_BODY_CLIP_1ST - 1u : name);
    return osk_path_key(path);
}
/* What was read (malloc'd, taken over) in the place of the one asked for longest ago. */
static int clip_keep(const char *name, void *p, u32 size) {
    BClip *at = NULL;
    for (u32 i = 0; i < OSK_BODY_CLIPS; i++) {
        BClip *c = &B.clips[i];
        const int h = (int)i + 1;
        int mixed = 0;
        for (u32 k = 0; k < B.mix.n; k++) mixed |= h == B.mix.l[k].clip;
        if (mixed || h == B.clip || h == B.clip_from || h == B.clip1) continue;
        if (!at || (at->mem && (!c->mem || c->used < at->used))) at = c;
    }
    OskAnimClip clip;
    const OskAnimSkeleton *of = strncmp(name, OSK_BODY_CLIP_1ST, sizeof OSK_BODY_CLIP_1ST - 1u) ? &B.r3.base : &B.r1.base;
    if (!at || (of == &B.r1.base && !B.r1.ok) || osk_anim_clip_bind(&clip, p, size) != OSK_OK || !osk_anim_clip_matches(&clip, of, of)) {
        B.tracked -= size;
        free(p);
        if (at) OSK_LOGW("body: clip %s does not fit", name);
        return 0;
    }
    if (at->mem) {
        B.tracked -= at->size;
        osk_mem_track(OSK_MEM_ACTORS, -(ptrdiff_t)at->size);
        free(at->mem);
    }
    memset(at, 0, sizeof *at);
    osk_mem_track(OSK_MEM_ACTORS, (ptrdiff_t)size);
    clip.key = clip_key(name);
    at->clip = clip, at->mem = p, at->size = size, at->used = ++B.clip_clock;
    snprintf(at->name, sizeof at->name, "%s", name);
    return (int)(at - B.clips) + 1;
}
int osk_body_clip(const char *name) {
    if (!B.r3.ok || !name || !name[0] || strlen(name) >= sizeof B.clips[0].name) return 0;
    const int h = clip_have(name);
    u32 size = 0;
    void *p = h ? NULL : load_payload(clip_key(name), &size);
    return h ? h : p ? clip_keep(name, p, size) : 0;
}
static struct { char name[sizeof B.clips[0].name]; u32 gen; u8 busy, none; } s_clip_ask;
static void clip_read(void *user, OskStreamId id, OskResult res, void *dst, u32 size) {
    (void)user, (void)id;
    s_clip_ask.busy = 0;
    if (s_clip_ask.gen != s_gait_gen || res != OSK_OK) { free(dst); s_clip_ask.none = res != OSK_OK; return; }
    B.tracked += size;
    s_clip_ask.none = !clip_keep(s_clip_ask.name, dst, size);
}
int osk_body_clip_ask(const char *name) {
    if (!B.r3.ok || !name || !name[0] || strlen(name) >= sizeof s_clip_ask.name) return -1;
    const int h = clip_have(name);
    if (h) return h;
    if (s_clip_ask.busy) return 0;
    if (!strcmp(s_clip_ask.name, name) && s_clip_ask.none) return -1;
    OskPak *pak = NULL;
    const OskPakEntry *e = osk_assets_find(clip_key(name), &pak);
    if (!e) return -1;
    if (!osk_stream_initialized()) return osk_body_clip(name) ? osk_body_clip(name) : -1;
    void *p = malloc(e->size + 16);
    if (!p) return -1;
    snprintf(s_clip_ask.name, sizeof s_clip_ask.name, "%s", name);
    s_clip_ask.gen = s_gait_gen, s_clip_ask.none = 0, s_clip_ask.busy = 1;
    if (!osk_stream_request_entry(pak, e, 0, p, e->size, 0x7ffffd00u, clip_read, NULL)) free(p), s_clip_ask.busy = 0;
    return 0;
}
f32 osk_body_clip_duration(int h) { const BClip *c = clip_at(h); return c ? c->clip.duration : 0.f; }
void osk_body_clip_root(int h, f32 t, f32 dpos[3], f32 *yaw) {
    const BClip *c = clip_at(h);
    dpos[0] = dpos[1] = dpos[2] = *yaw = 0.f;
    if (!c || t <= 0.f) return;
    const f32 end = c->clip.duration * 0.999f;
    osk_anim_root_motion(&c->clip, &B.r3.base, 0.f, t < end ? t : end, 0, dpos, yaw);
}
void osk_body_clip_place(int h, f32 place[4]) {
    const BClip *c = clip_at(h);
    const OskAnimRootKey *r = c && c->clip.hdr->root_key_count ? (const OskAnimRootKey *)(const void *)(c->clip.base + c->clip.hdr->root_key_offset) : NULL;
    for (int i = 0; i < 3; i++) place[i] = r ? r->pos[i] : 0.f;
    place[3] = r ? r->yaw : 0.f;
}
int osk_body_clip_bone(int h, const char *bone, f32 t, f32 out[12]) {
    static OskAnimMat34 m[BMAX_BONES];
    const BClip *c = clip_at(h);
    const BRig *r = c && B.r1.ok && !strncmp(c->name, OSK_BODY_CLIP_1ST, sizeof OSK_BODY_CLIP_1ST - 1u) ? &B.r1 : &B.r3;
    const int b = c ? find_bone(&r->base, bone) : -1;
    f32 q[4], tr[3];
    if (b < 0 || !B.pe || !osk_anim_sample_bone(&c->clip, (u32)b, t, q, tr)) return 0;
    osk_anim_pose_bind(&r->base, B.pe);
    osk_anim_sample(&c->clip, t, B.pe);
    osk_anim_model_matrices(&r->base, B.pe, m);
    memcpy(out, m[b], 12 * sizeof(f32));
    return 1;
}
u32 osk_body_clip_events(int h, f32 t0, f32 t1, OskAnimEventFn fn, void *user) {
    const BClip *c = clip_at(h);
    if (!c || t1 <= t0) return 0;
    return osk_anim_events(&c->clip, t0, t1 >= c->clip.duration ? c->clip.duration - t0 + 1e-3f : t1 - t0, 0, fn, user);
}
static void clip_pose(const BRig *r, int h, f32 t, OskAnimPose *p) {
    const BClip *c = clip_at(h);
    osk_anim_pose_bind(&r->skel, p);
    if (!c) return;
    osk_anim_sample(&c->clip, t < c->clip.duration ? t : c->clip.duration, p);
    if (r->tail0 >= 0) osk_tails_sample(&c->clip, t, B.t_idle, p);
}
void osk_body_set_props(const void *aobj) { B.aobj = aobj; }
/* What the clip has him hold ('AOBJ'), as people have it. */
static void clip_props(void) {
    if (B.prop_clip == B.clip) return;
    BStatic old[OSK_ANIM_PROPS_MAX];
    const u32 was = B.prop_n;
    memcpy(old, B.prop_mesh, sizeof old);
    B.prop_clip = B.clip, B.prop_n = 0;
    const BClip *c = clip_at(B.clip);
    OskClipProp p[OSK_ANIM_PROPS_MAX];
    const u32 n = c && B.aobj ? osk_anim_props_of(B.aobj, c->clip.key, p) : 0;
    for (u32 i = 0; i < n; i++) {
        const int b = osk_anim_skeleton_find(&B.r3.skel, p[i].bone);
        const u64 mesh = osk_anim_prop_mesh(&p[i]);
        if (b < 0 || !osk_assets_find(mesh, NULL)) continue;
        B.prop[B.prop_n] = p[i], B.prop_bone[B.prop_n] = b;
        static_load_key(&B.prop_mesh[B.prop_n++], mesh, NULL);
    }
    for (u32 i = 0; i < was; i++) static_drop(&old[i]); /* after: what both clips have stays loaded */
}
/* The clip asked for this frame: from one to the next in a fifth of a second. */
static void clip_step(const OskBodyFrame *f, f32 dt) {
    const int h = f->clip && f->clip_w > 0.f && clip_at(f->clip) ? f->clip : 0;
    if (h != B.clip) {
        B.clip_from = h ? B.clip : 0, B.clip_from_t = B.clip_t;
        B.clip_x = B.clip_from ? 0.f : 1.f;
        B.clip = h;
    } else if (h && f->clip_t < B.clip_t - 0.05f) { /* round again */
        B.clip_from = h, B.clip_from_t = clip_at(h)->clip.duration, B.clip_x = 0.f;
    }
    if (B.clip_x < 1.f && (B.clip_x += dt * 5.f) >= 1.f) B.clip_x = 1.f, B.clip_from = 0;
    B.clip_t = h ? f->clip_t : 0.f;
    B.clip_w = h ? f->clip_w < 1.f ? f->clip_w : 1.f : 0.f;
    B.clip1 = f->clip1 && f->clip_w > 0.f && clip_at(f->clip1) ? f->clip1 : 0;
    B.mix.n = 0;
    for (u32 i = 0; f->mix && i < f->mix->n; i++) { /* (what is wholly under another is not played) */
        if (!clip_at(f->mix->l[i].clip) || f->mix->l[i].w <= 0.f) continue;
        if (f->mix->l[i].w >= 1.f) B.mix.n = 0;
        B.mix.l[B.mix.n++] = f->mix->l[i];
    }
    clip_props();
}

static void mat34_mul(const f32 *a, const f32 *b, f32 *o);
static void heading_world(f32 *w, f32 heading, const f32 pos[3]);
static void mat34_point(const f32 *m, const f32 p[3], f32 o[3]);
#include "game/body_ride.inc.h"

static void xc_into(const BRig *r, int x, f32 t, OskAnimPose *out) {
    osk_anim_pose_bind(&r->skel, out);
    osk_anim_sample(&r->extra.clip[x], osk_anim_time(&r->extra.clip[x], t, 1), out);
}
/* The left arm with a torch, or with a shield beside a spell or a fist (master behaviour: MT_Torch_State, MRh_Torch_Blend,
 * MRh_Shd_Blend; 1HM_Readied_Torch_Blend, Shd_H2H_Blend). A shield beside a blade is what 1HM_Idle shows. */
static void left_arm(BRig *r, int armed) {
    const u32 n = r->skel.bone_count;
    const int fp = r == &B.r1, spell = armed && BH.magic[1];
    const BStanceCache *one = &r->stances[OSK_STANCE_1H];
    f32 w = 1.f, spine = 0.f;
    if (B.torch.ok) {
        const int still = armed && !spell ? XC_TORCH_ARMED : XC_TORCH;
        if (!r->extra.have[still]) return;
        xc_into(r, still, B.t_idle, B.pb);
        if (fp && B.walk_w > 0.f && r->extra.have[XC_TORCH_WALK] && r->extra.have[XC_TORCH_RUN]) {
            xc_into(r, XC_TORCH_WALK, loco_time(r, &r->extra.clip[XC_TORCH_WALK]), B.pc);
            osk_anim_blend(B.pb, B.pb, B.pc, B.walk_w, n);
            xc_into(r, XC_TORCH_RUN, loco_time(r, &r->extra.clip[XC_TORCH_RUN]), B.pc);
            osk_anim_blend(B.pb, B.pb, B.pc, B.walk_w * B.run_w, n);
        } else if (!fp && B.sprint_w > 0.f && r->extra.have[XC_TORCH_SPRINT]) {
            xc_into(r, XC_TORCH_SPRINT, loco_time(r, &r->extra.clip[XC_TORCH_SPRINT]), B.pc);
            osk_anim_blend(B.pb, B.pb, B.pc, B.walk_w * B.sprint_w, n);
        }
        w = B.torch_w * B.torch_w * (3.f - 2.f * B.torch_w), spine = spell ? 0.6f * w : armed && B.stance == OSK_STANCE_1H ? w : 0.f;
    } else {
        if (!B.shield.ok || !armed || !(spell || B.stance == OSK_STANCE_FISTS)) return;
        if (!fp && spell && r->extra.have[XC_SHIELD_BLOCK]) xc_into(r, XC_SHIELD_BLOCK, B.t_idle, B.pb);
        else {
            if (!one->loaded || !one->have[0]) return;
            osk_anim_pose_bind(&r->skel, B.pb);
            osk_anim_sample(&one->clip[0], osk_anim_time(&one->clip[0], B.t_idle, 1), B.pb);
            if (fp && B.walk_w > 0.f && r->have[CL_WALK] && r->have[CL_RUN]) { /* (1HM_1stP_Walk, _Run) */
                sample_into(r, CL_WALK, loco_time(r, &r->clip[CL_WALK]), 1, B.pc);
                osk_anim_blend(B.pb, B.pb, B.pc, B.walk_w, n);
                sample_into(r, CL_RUN, loco_time(r, &r->clip[CL_RUN]), 1, B.pc);
                osk_anim_blend(B.pb, B.pb, B.pc, B.walk_w * B.run_w, n);
            }
        }
        spine = fp && spell ? 1.f : 0.f;
    }
    if (B.swim_w > 0.f) w *= 1.f - B.swim_w, spine *= 1.f - B.swim_w;
    if (spine > 0.f) {
        u8 mid[BMAX_BONES];
        for (u32 i = 0; i < n; i++) mid[i] = (u8)(r->upper[i] && !r->arm_l[i] && !r->arm_r[i]);
        blend_masked(B.pa, B.pb, spine, mid, n);
    }
    if (w > 0.f) blend_masked(B.pa, B.pb, w, r->arm_l, n);
}

/* A blade in the left hand (the graphs' iLeftHandType 1 to 4). Its clips are for that arm: while he walks in the first person the
 * rest goes by 1HM_1stP_Walk / _Run, or the fists' when the right hand is empty (1HMLeftHand_1stP_WalkBlend,
 * 1HMLeftHand_H2H_1stP_WalkBlend: played on the whole body they let the right weapon sink out of sight), and an empty right hand
 * is a fist at rest too (1HMLeft_H2H_IdleBlend). */
static void beside_blade(BRig *r, int armed) {
    if (!armed || B.clip_set != STANCE_BLADES || BH.magic[1]) return;
    const u32 n = r->skel.bone_count;
    const int fp = r == &B.r1, fist = !B.weapon.ok;
    const BStanceCache *of = &r->stances[fist ? OSK_STANCE_FISTS : OSK_STANCE_1H];
    const f32 w = fp ? 1.f - B.sprint_w * B.walk_w : fist ? 1.f - B.walk_w : 0.f;
    if (w <= 0.f || (!fist && B.walk_w <= 0.f) || !of->loaded || !of->have[0]) return;
    u8 rest[BMAX_BONES];
    for (u32 i = 0; i < n; i++) rest[i] = (u8)!r->arm_l[i];
    if (fist) {
        osk_anim_pose_bind(&r->skel, B.pd);
        osk_anim_sample(&of->clip[0], osk_anim_time(&of->clip[0], B.t_idle, 1), B.pd);
    } else sample_into(r, CL_IDLE_ARMED, B.t_idle, 1, B.pd);
    for (int i = 1; fp && i < 3; i++) { /* (kStanceSlot: walk, run) */
        const f32 go = B.walk_w * (i == 2 ? B.run_w : 1.f);
        if (go <= 0.f || !of->have[i]) continue;
        osk_anim_pose_bind(&r->skel, B.pb);
        osk_anim_sample(&of->clip[i], osk_anim_time(&of->clip[i], loco_time(r, &of->clip[i]), 1), B.pb);
        osk_anim_blend(B.pd, B.pd, B.pb, go, n);
    }
    blend_masked(B.pa, B.pd, w, rest, n);
}
/* DualWieldShieldBone_BoneSwitchGen: whatever he does, the bone a left blade hangs on is turned for a blade, as DW1HM1HMIdle has it
 * (DW_ShieldAdjustment). Most clips turn it for a shield: a jump, a stagger, the right hand's blow laid it across the view. */
static void blade_bone(const BRig *r, OskAnimPose *p) {
    const BStanceCache *dw = &r->stances[STANCE_BLADES];
    const int b = r->shield_bone;
    if (b < 0 || !BH.blade_l || BH.magic[0] || !dw->loaded || !dw->have[0]) return;
    osk_anim_pose_bind(&r->skel, B.pb);
    osk_anim_sample(&dw->clip[0], 0.f, B.pb);
    p->qx[b] = B.pb->qx[b], p->qy[b] = B.pb->qy[b], p->qz[b] = B.pb->qz[b], p->qw[b] = B.pb->qw[b];
    p->tx[b] = B.pb->tx[b], p->ty[b] = B.pb->ty[b], p->tz[b] = B.pb->tz[b];
}

/* Pose of one rig into r->model. scale_t: 1st-person action clips are played over the 3rd-person clip's duration. */
/* he is dead, and limp: 1 from the pose he is in when it is next drawn, 2 falling or lying */
static struct {
    u8 on, still;
    u32 n;
    const OskRagdollBody *def;
    OskRagdollMotion mo;
    OskRagdoll r;
} s_limp;
static void rig_pose(BRig *r, const OskBodyFrame *f, int armed, f32 dt) {
    u32 n = r->skel.bone_count;
    int idle = armed && r->have[CL_IDLE_ARMED] ? CL_IDLE_ARMED : CL_IDLE;
    int walk = armed && r->have[CL_WALK_ARMED] ? CL_WALK_ARMED : CL_WALK;
    int run = armed && r->have[CL_RUN_ARMED] ? CL_RUN_ARMED : CL_RUN;
    const int woman = B.female && r == &B.r3 && !armed;
    if (!woman || !gait_one(r, GK_FEMALE, GK_IDLE, B.t_idle, &r->clip[idle], B.pa)) sample_into(r, idle, B.t_idle, 1, B.pa);
    if (r->have[walk] && B.walk_w > 0.f) {
        const int pure_run = r->have[run] && B.run_w >= 0.995f;
        if (!pure_run) {
            const OskAnimClip *wc = &r->clip[walk];
            /* Align 3P walk phase (+0.20) with run clip foot plants so walk<->run crossfades never cancel stride. */
            f32 wt = (r == &B.r3 && r->have[run]) ? fmodf(B.phase + 0.20f, 1.f) * wc->duration : loco_time(r, wc);
            if (!gait_into(r, B.gk, 0, fmodf(B.phase + 0.20f, 1.f), wc, B.pb, B.pc)) sample_into(r, walk, wt, 1, B.pb);
            osk_anim_blend(B.pa, B.pa, B.pb, B.walk_w, n);
        }
        if (r->have[run] && B.run_w > 0.f) {
            if (!gait_into(r, B.gk, 1, B.phase, &r->clip[run], B.pb, B.pc)) sample_into(r, run, loco_time(r, &r->clip[run]), 1, B.pb);
            osk_anim_blend(B.pa, B.pa, B.pb, pure_run ? B.walk_w : B.run_w * B.walk_w, n);
            const int sprint = sprint_clip(r, armed);
            if (sprint >= 0 && B.sprint_w > 0.f) {
                if (!woman || !gait_one(r, GK_FEMALE, GK_SPRINT, loco_time(r, &r->clip[sprint]), &r->clip[sprint], B.pb)) sample_into(r, sprint, loco_time(r, &r->clip[sprint]), 1, B.pb);
                osk_anim_blend(B.pa, B.pa, B.pb, B.sprint_w * B.walk_w, n);
            }
        }
    }
    beside_blade(r, armed);
    if (B.sneak_w > 0.f && r->have[CL_SNEAK_IDLE]) { /* crouched: the same gait weights on the sneak clips */
        OskAnimPose *s = B.pc;
        const int bow = armed && B.stance == OSK_STANCE_BOW; /* SneakMTIdle, the arms as they hold a bow */
        if (bow) *B.pd = *B.pa;
        const int si = bow ? CL_SNEAK_IDLE : armed && B.stance == OSK_STANCE_FISTS && r->have[CL_SNEAK_IDLE_FISTS] ? CL_SNEAK_IDLE_FISTS
                       : armed && r->have[CL_SNEAK_IDLE_ARMED] ? CL_SNEAK_IDLE_ARMED : CL_SNEAK_IDLE;
        sample_into(r, si, B.t_idle, 1, s);
        if (r->have[CL_SNEAK_WALK] && B.walk_w > 0.f) {
            if (B.go_y >= 0.995f || !gait_into(r, GK_SNEAK, 0, B.phase, &r->clip[CL_SNEAK_WALK], B.pb, B.pe)) sample_into(r, CL_SNEAK_WALK, B.phase * r->clip[CL_SNEAK_WALK].duration, 1, B.pb);
            osk_anim_blend(s, s, B.pb, B.walk_w, n);
            if (r->have[CL_SNEAK_RUN] && B.run_w > 0.f) {
                if (B.go_y >= 0.995f || !gait_into(r, GK_SNEAK, 1, B.phase, &r->clip[CL_SNEAK_RUN], B.pb, B.pe)) sample_into(r, CL_SNEAK_RUN, B.phase * r->clip[CL_SNEAK_RUN].duration, 1, B.pb);
                osk_anim_blend(s, s, B.pb, B.run_w * B.walk_w, n);
            }
        }
        if (bow) blend_masked(s, B.pd, 1.f, r->arms, n);
        osk_anim_blend(B.pa, B.pa, s, B.sneak_w, n);
    } else if (B.sneak_w > 0.f && armed && B.stance == OSK_STANCE_BOW && r->extra.have[XC_SNEAK_WALK] && B.walk_w > 0.f) {
        /* the first person's crouched steps with a bow */
        const OskAnimClip *sw = &r->extra.clip[XC_SNEAK_WALK], *sr = &r->extra.clip[XC_SNEAK_RUN];
        osk_anim_pose_bind(&r->skel, B.pb);
        osk_anim_sample(sw, osk_anim_time(sw, loco_time(r, sw), 1), B.pb);
        if (r->extra.have[XC_SNEAK_RUN] && B.run_w > 0.f) {
            osk_anim_pose_bind(&r->skel, B.pc);
            osk_anim_sample(sr, osk_anim_time(sr, loco_time(r, sr), 1), B.pc);
            osk_anim_blend(B.pb, B.pb, B.pc, B.run_w, n);
        }
        osk_anim_blend(B.pa, B.pa, B.pb, B.walk_w * B.sneak_w, n);
    }
    if (B.air_w > 0.f && (r->have[CL_JUMP] || r->have[CL_FALL])) {
        int c = (B.t_air < (r->have[CL_JUMP] ? r->clip[CL_JUMP].duration : 0.f) || !r->have[CL_FALL]) ? CL_JUMP : CL_FALL;
        f32 t = c == CL_JUMP ? B.t_air : B.t_air - (r->have[CL_JUMP] ? r->clip[CL_JUMP].duration : 0.f);
        sample_into(r, c, t, c == CL_FALL, B.pb);
        osk_anim_blend(B.pa, B.pa, B.pb, B.air_w, n);
    }
    if (B.land_w > 0.f && r->have[CL_LAND]) {
        sample_into(r, CL_LAND, B.t_land, 0, B.pb);
        osk_anim_blend(B.pa, B.pa, B.pb, B.land_w, n);
    }
    if (B.swim_w > 0.f && r->have[CL_SWIM_IDLE]) { /* treading water, and the strokes of the way he goes */
        sample_into(r, CL_SWIM_IDLE, B.t_idle, 1, B.pc);
        const f32 go[4] = {B.swim_y, -B.swim_y, -B.swim_x, B.swim_x};
        f32 sum = 0.f;
        if (B.swim_go > 0.f)
            for (int i = 0; i < 4; i++) {
                const int c = CL_SWIM_F + i;
                if (go[i] < 0.02f || !r->have[c]) continue;
                sample_into(r, c, B.phase * r->clip[c].duration, 1, B.pb);
                sum += go[i];
                if (sum == go[i]) *B.pd = *B.pb;
                else osk_anim_blend(B.pd, B.pd, B.pb, go[i] / sum, n);
            }
        if (sum > 0.f) osk_anim_blend(B.pc, B.pc, B.pd, B.swim_go, n);
        osk_anim_blend(B.pa, B.pa, B.pc, B.swim_w, n);
    }
    left_arm(r, armed);
    u32 a = f->action;
    if (a > OSK_BODY_ACT_NONE && a < OSK_BODY_ACT_COUNT && B.act_w > 0.f) {
        const f32 *hit, *end;
        const OskAnimClip *c = act_clip(r, a, 0, &hit, &end), *c3 = B.r3.ok ? act_clip(&B.r3, a, 0, &hit, &end) : NULL;
        /* a first-person clip lasts as long as the third person's, which times things; the bow's and the bashes' have the same times */
        const f32 d3 = c3 ? c3->duration : 0.f;
        const f32 t = c && d3 > 0.f && a != OSK_BODY_ACT_BOW_HOLD && !bow_act(a) && a < OSK_BODY_ACT_BASH_INTRO ? f->action_t * c->duration / d3 : f->action_t;
        if (c && act_sample(r, a, t, B.pb, B.pc)) {
            if (B.from_w < 1.f) { /* (which blow that was) */
                const OskBodyBlow now = B.blow;
                B.blow = B.blow_was;
                if (act_sample(r, B.from_act, B.from_t, B.pd, B.pc)) osk_anim_blend(B.pb, B.pd, B.pb, B.from_w, n);
                B.blow = now;
            }
            const f32 stand = (1.f - B.walk_w) * (1.f - B.air_w);
            if (whole_body(a) || r == &B.r1 || a == OSK_BODY_ACT_POWER || ((a == OSK_BODY_ACT_ATTACK_R || a == OSK_BODY_ACT_ATTACK_L) && B.blow.sprint))
                osk_anim_blend(B.pa, B.pa, B.pb, B.act_w, n); /* (the arms and where the eyes are, as one) */
            else if (bow_act(a)) {
                /* Bow_AttackUpperLowerBody: the arms draw; all else stands with them, or walks as one does with a drawn bow */
                const f32 go = B.walk_w * (1.f - B.sneak_w) * (1.f - B.air_w);
                if (go > 0.f && drawn_walk(r, B.pc, B.pe)) osk_anim_blend(B.pa, B.pa, B.pc, B.act_w * go, n);
                if (stand > 0.f) osk_anim_blend(B.pa, B.pa, B.pb, B.act_w * stand, n);
                blend_masked(B.pa, B.pb, B.act_w, r->arms, n);
                spine_twist(r, B.pa, f->pitch * B.act_w);
            } else { /* on the spot with the whole body, else the upper part alone */
                if (stand > 0.f) blend_masked(B.pa, B.pb, B.act_w * stand, r->lower, n);
                spine_keep(r, B.pa, B.pb);
                blend_masked(B.pa, B.pb, B.act_w, r->upper, n);
            }
        }
    }
    /* Per-hand magic animation overlay (left arm = r->arm_l, right arm = r->arm_r, or r->upper for dmag* dual casts):
     * keeps spell hands in Skyrim's open-palm magic stance & per-spell casting clips instead of punching or weapon grip.
     * A change of graph state blends from the pose last drawn (B.mag_snap) with the graph's smooth curve. */
    const int active_rig = f->first_person ? (r == &B.r1) : (r == &B.r3);
    int trace_clip[2] = {-1, -1};
    f32 trace_t[2] = {0, 0};
    if (active_rig && B.mag_prev_fp != (u8)f->first_person) {
        B.mag_prev_fp = (u8)f->first_person;
        B.mag_last_valid = 0;
        B.mag_was_dmag = 0;
        B.mag_node[0] = B.mag_node[1] = -1;
        B.mag_xfade[0] = B.mag_xfade[1] = B.mag_spine_xfade = 1.f;
    }
    if ((armed || a == OSK_BODY_ACT_EQUIP || a == OSK_BODY_ACT_UNEQUIP) && (BH.magic[0] || BH.magic[1]) &&
        !whole_body(a) && r->mag.loaded) {
        /* When both hands hold spells, seat the upper torso in dualmagic_idle rather than sword+shield 1hm_idle so the
         * spine never lurches when entering/exiting converged dual-cast clips or finishing equip/stagger actions. */
        if (BH.magic[0] && BH.magic[1] && !BH.staff[0] && !BH.staff[1] && r->mag.have[MG_DUAL_IDLE]) {
            const f32 dual_w = (a == OSK_BODY_ACT_NONE) ? 1.f : (1.f - B.act_w);
            if (dual_w > 0.f) {
                sample_mag_into(r, MG_DUAL_IDLE, B.t_idle, 1, B.pb);
                blend_masked(B.pa, B.pb, dual_w, r->upper, n);
            }
        }
        const u8 *masks[2] = {r->arm_l, r->arm_r};
        int frame_dmag = 0;
        for (int h = 0; h < 2; h++) {
            if (!BH.magic[h]) continue; /* (an empty hand beside a spell is a fist held up, as in the original) */
            if (frame_dmag) continue; /* the dual-cast clip already posed both arms */
            MagPick pk;
            mag_pick(r, h, f, &pk);
            if (pk.slot < 0) continue;
            const int is_dmag = mag_is_dmag(pk.slot);
            trace_clip[h] = pk.slot, trace_t[h] = pk.t;
            if (is_dmag) frame_dmag = 1, trace_clip[1] = pk.slot, trace_t[1] = pk.t;
            u8 dmag_mask[BMAX_BONES];
            if (is_dmag) {
                for (u32 i = 0; i < n; i++) dmag_mask[i] = r->upper[i] | r->arm_l[i] | r->arm_r[i];
            }
            const u8 *mask = is_dmag ? dmag_mask : masks[h];
            if (active_rig) {
                const int node = pk.slot * 8 + B.mp[h];
                if (node != B.mag_node[h] || (is_dmag && B.mag_node[1] != node)) {
                    /* inside one graph state the pre clip hands over to its loop with that state's transition; any
                     * other change is a graph transition (blendDefault) */
                    const int prev = B.mag_node[h];
                    const f32 dur = prev >= 0 && (prev & 7) == B.mp[h] && prev / 8 == pk.pre ? pk.pre_blend : MAG_BLEND;
                    if (B.mag_last_valid && dur > 0.f) {
                        blend_masked(B.mag_snap, B.mag_last, 1.f, mask, n);
                        B.mag_xfade[h] = 0.f, B.mag_xfade_dur[h] = dur;
                        if (is_dmag) B.mag_xfade[1] = 0.f, B.mag_xfade_dur[1] = dur, B.mag_spine_xfade = 0.f;
                    } /* else a cut: a blend under way goes on */
                    B.mag_node[h] = node;
                    if (is_dmag) B.mag_node[1] = node;
                }
                if (B.mag_xfade[h] < 1.f) {
                    B.mag_xfade[h] += B.mag_xfade_dur[h] > 0.f ? dt / B.mag_xfade_dur[h] : 1.f;
                    if (B.mag_xfade[h] > 1.f) B.mag_xfade[h] = 1.f;
                    if (is_dmag) B.mag_xfade[1] = B.mag_xfade[h];
                }
            }
            sample_mag_into(r, pk.slot, pk.t, pk.loop, B.pb);
            if (pk.idle && B.walk_w > 0.f) {
                const int hs = BH.staff[h] && r->mag.have[MG_STAFF_SLOT(h, MGH_WALK)] ? 2 + h : h;
                const int mw = MG_HAND_SLOT(hs, MGH_WALK), mr = MG_HAND_SLOT(hs, MGH_RUN);
                const int ms = hs == h ? MG_SPRINT : BH.staff[0] && BH.staff[1] ? MG_STAFF_SPRINT : mr;
                if (r->mag.have[mw]) {
                    sample_mag_into(r, mw, loco_time(r, &r->mag.clip[mw]), 1, B.pc);
                    blend_masked(B.pb, B.pc, B.walk_w, mask, n);
                    if (r->mag.have[mr] && B.run_w > 0.f) {
                        sample_mag_into(r, mr, loco_time(r, &r->mag.clip[mr]), 1, B.pc);
                        blend_masked(B.pb, B.pc, B.run_w * B.walk_w, mask, n);
                    }
                    if (r->mag.have[ms] && B.sprint_w > 0.f) {
                        sample_mag_into(r, ms, loco_time(r, &r->mag.clip[ms]), 1, B.pc);
                        blend_masked(B.pb, B.pc, B.sprint_w * B.walk_w, mask, n);
                    }
                }
            }
            if (active_rig && B.mag_last_valid && B.mag_xfade[h] < 1.f) {
                const f32 u = B.mag_xfade[h], sm = u * u * (3.f - 2.f * u); /* hkbBlendCurve BLEND_CURVE_SMOOTH */
                *B.pc = *B.mag_snap;
                blend_masked(B.pc, B.pb, sm, mask, n);
                blend_masked(B.pa, B.pc, 1.f, mask, n);
            } else {
                blend_masked(B.pa, B.pb, 1.f, mask, n);
            }
        }
        if (active_rig) {
            if (B.mag_was_dmag && !frame_dmag && B.mag_last_valid) {
                blend_masked(B.mag_snap, B.mag_last, 1.f, r->upper, n);
                B.mag_spine_xfade = 0.f;
            }
            if (!frame_dmag && B.mag_spine_xfade < 1.f) {
                B.mag_spine_xfade += dt / MAG_BLEND;
                if (B.mag_spine_xfade > 1.f) B.mag_spine_xfade = 1.f;
            }
            if (!frame_dmag && B.mag_last_valid && B.mag_spine_xfade < 1.f) {
                u8 spine_only[BMAX_BONES];
                for (u32 i = 0; i < n; i++) spine_only[i] = (u8)(r->upper[i] && !r->arm_l[i] && !r->arm_r[i]);
                const f32 u = B.mag_spine_xfade, sm = u * u * (3.f - 2.f * u);
                *B.pc = *B.mag_snap;
                blend_masked(B.pc, B.pa, sm, spine_only, n);
                blend_masked(B.pa, B.pc, 1.f, spine_only, n);
            }
            B.mag_was_dmag = (u8)frame_dmag;
            *B.mag_last = *B.pa;
            B.mag_last_valid = 1;
        }
    } else if (active_rig) {
        if (armed) *B.mag_last = *B.pa; /* (a spell that comes into a hand that is up moves on from here) */
        B.mag_last_valid = armed != 0;
        B.mag_was_dmag = 0;
        B.mag_node[0] = B.mag_node[1] = -1;
        B.mag_xfade[0] = B.mag_xfade[1] = B.mag_spine_xfade = 1.f;
    }
    if (r == &B.r1 && B.clip1) { /* the same as his own eyes see it */
        clip_pose(r, B.clip1, f->clip_t, B.pb);
        osk_anim_blend(B.pa, B.pa, B.pb, f->clip_w < 1.f ? f->clip_w : 1.f, n);
    }
    if (r == &B.r3 && B.clip && B.clip_w > 0.f) { /* the whole body at a chair, a workbench ... */
        clip_pose(r, B.clip, B.clip_t, B.pb);
        if (B.clip_from && B.clip_x < 1.f) {
            clip_pose(r, B.clip_from, B.clip_from_t, B.pc);
            osk_anim_blend(B.pb, B.pc, B.pb, B.clip_x * B.clip_x * (3.f - 2.f * B.clip_x), n);
        }
        osk_anim_blend(B.pa, B.pa, B.pb, B.clip_w, n);
    }
    for (u32 i = 0; r == &B.r3 && i < B.mix.n; i++) {
        clip_pose(r, B.mix.l[i].clip, B.mix.l[i].t, B.pb);
        osk_anim_blend(B.pa, B.pa, B.pb, B.mix.l[i].w < 1.f ? B.mix.l[i].w : 1.f, n);
    }
    blade_bone(r, B.pa);
    tail_pose(r, B.pa);
    if (r == &B.r3) ride_pose(r, f, dt);
    osk_anim_model_matrices(&r->skel, B.pa, r->model);
    if (r == &B.r3 && s_limp.on == 1) s_limp.on = osk_ragdoll_start(&s_limp.r, s_limp.def, s_limp.n, &r->skel, (const OskAnimMat34 *)r->model, r->world, &s_limp.mo) ? 2 : 0;
    if (r == &B.r3 && s_limp.on == 2) osk_ragdoll_pose(&s_limp.r, &r->skel, r->world, r->model);
    r->model_valid = 1;
    if (active_rig) body_trace_line(r, f, trace_clip, trace_t, B.mag_xfade);
}

static void mat34_mul(const f32 *a, const f32 *b, f32 *o) {
    for (int r = 0; r < 3; r++) {
        for (int c = 0; c < 3; c++) o[r * 4 + c] = a[r * 4] * b[c] + a[r * 4 + 1] * b[4 + c] + a[r * 4 + 2] * b[8 + c];
        o[r * 4 + 3] = a[r * 4] * b[3] + a[r * 4 + 1] * b[7] + a[r * 4 + 2] * b[11] + a[r * 4 + 3];
    }
}

static void mat34_point(const f32 *m, const f32 p[3], f32 o[3]) {
    for (int r = 0; r < 3; r++) o[r] = m[r * 4] * p[0] + m[r * 4 + 1] * p[1] + m[r * 4 + 2] * p[2] + m[r * 4 + 3];
}

static void heading_world(f32 *w, f32 heading, const f32 pos[3]) {
    f32 c = cosf(heading), s = sinf(heading);
    w[0] = c;  w[1] = s; w[2] = 0;  w[3] = pos[0];
    w[4] = -s; w[5] = c; w[6] = 0;  w[7] = pos[1];
    w[8] = 0;  w[9] = 0; w[10] = 1; w[11] = pos[2];
}

void osk_body_weapon_blood(void) {
    if (!B.wblood_on) OSK_LOGI("body: weapon bloody (blood submeshes %u)", B.weapon.res ? osk_res_mesh_blood_subs(B.weapon.res, &(const OskResSubmeshInfo *){NULL}) : 0u);
    B.wblood_on = 1, B.wblood_t = 0.f;
}
static void body_magic_ensure_loaded(void) {
    if (!B.ok || (!BH.magic[0] && !BH.magic[1])) return;
    if (B.r1.ok && !B.r1.mag.loaded) rig_magic_ensure(&B.r1, kDir1, 1);
    if (B.r3.ok && !B.r3.mag.loaded) rig_magic_ensure(&B.r3, kDir3, 0);
}
void osk_body_set_magic_hands(int left, int right) {
    BH.magic[0] = left != 0;
    BH.magic[1] = right != 0;
    for (int h = 0; h < 2; h++) {
        if (!BH.magic[h]) memset(&BH.hand[h], 0, sizeof BH.hand[h]);
        else if (BH.hand[h].state == OSK_BODY_MAG_NONE) BH.hand[h].state = OSK_BODY_MAG_IDLE;
    }
    body_magic_ensure_loaded();
}
static int (*s_stand_in)(u32 node, int hand, f32 out[12]);
void osk_body_stand_in(int (*fn)(u32 node, int hand, f32 out[12])) { s_stand_in = fn; }
void osk_body_magic_state(OskBodyMagicHand out[2]) {
    for (int h = 0; h < 2; h++) {
        out[h] = BH.hand[h];
        if (!BH.magic[h]) out[h].state = OSK_BODY_MAG_NONE;
    }
}
void osk_body_set_magic_state(const OskBodyMagicHand hands[2]) {
    if (!hands) return;
    for (int h = 0; h < 2; h++) {
        BH.hand[h] = hands[h];
        BH.magic[h] = hands[h].state != OSK_BODY_MAG_NONE;
    }
    body_magic_ensure_loaded();
}

int osk_body_hand_pos(int hand, f32 out[3]) {
    f32 m[12];
    if (hand < 0 || hand > 1) return 0;
    if (s_stand_in && s_stand_in(0, hand, m)) { out[0] = m[3], out[1] = m[7], out[2] = m[11]; return 1; }
    if (!BH.ok[hand]) return 0;
    memcpy(out, BH.pos[hand], sizeof BH.pos[hand]);
    return 1;
}

int osk_body_arrow_pos(f32 out[3]) {
    if (!BH.arrow_ok) return 0;
    memcpy(out, BH.arrow, sizeof BH.arrow);
    return 1;
}

int osk_body_hand_xform(int hand, f32 out[12]) {
    if (hand < 0 || hand > 1) return 0;
    if (s_stand_in && s_stand_in(0, hand, out)) return 1;
    if (!BH.ok[hand]) return 0;
    memcpy(out, BH.xform[hand], sizeof BH.xform[hand]);
    return 1;
}

u64 osk_body_skeleton(void) { return B.r3.ok ? osk_path_key("meshes/actors/character/character assets/skeleton.hkx") : 0; }
int osk_body_limp(const OskRagdollBody *def, u32 count, const OskRagdollMotion *mo) {
    s_limp.on = 0;
    if (!def || !B.r3.ok || B.r3.skel.bone_count > OSK_RAGDOLL_BONES) return 0;
    s_limp.def = def, s_limp.n = count, s_limp.on = 1;
    if (mo) s_limp.mo = *mo;
    else memset(&s_limp.mo, 0, sizeof s_limp.mo);
    s_limp.still = 0;
    return 1;
}
void osk_body_limp_step(const OskCollisionWorld *col, f32 dt) {
    if (s_limp.on == 2 && col && dt > 0.f && !s_limp.still) s_limp.still = (u8)osk_ragdoll_step(&s_limp.r, col, dt);
    static int trace = -1;
    if (trace < 0) trace = getenv("OSK_RAG_TRACE") != NULL;
    if (trace && s_limp.on == 2 && (s_limp.still || (int)(s_limp.r.t * 4.f) != (int)((s_limp.r.t - dt) * 4.f))) OSK_LOGI("body: limp %.2f s: pelvis at %.0f %.0f %.0f, %u contacts%s", (double)s_limp.r.t, (double)s_limp.r.b[0].x[0], (double)s_limp.r.b[0].x[1], (double)s_limp.r.b[0].x[2], s_limp.r.st.contacts, s_limp.still ? ", still" : "");
}

int osk_body_bone_pos(const char *bone, f32 out[3]) {
    const BRig *r = &B.r3;
    const int b = r->ok && r->model_valid ? find_bone(&r->skel, bone) : -1;
    if (b < 0) return 0;
    const f32 *m = r->model[b], p[3] = {m[3], m[7], m[11]};
    mat34_point(r->world, p, out);
    return 1;
}

int osk_body_effects_xform(f32 out[12]) {
    if (BH.fx_ok) memcpy(out, BH.fx, sizeof BH.fx);
    return BH.fx_ok;
}

int osk_body_node_xform(u32 node, f32 out[12]) {
    if (s_stand_in && s_stand_in(node, -1, out)) return 1;
    const BRig *r = BH.rig;
    const int b = r && r->ok && r->model_valid && node ? osk_anim_skeleton_find(&r->skel, node) : -1;
    if (b >= 0) mat34_mul(r->world, r->model[b], out);
    return b >= 0;
}

/* A point on the body that was drawn last, straight out of a limb, each limb as often as it is long; through his own eyes, whose
 * body has no ragdoll, somewhere between any bone and its parent (a third of the bones are the fingers'). */
int osk_body_emit_point(u32 *rng, f32 pos[3], f32 out[3]) {
    BRig *r = (BRig *)BH.rig;
    if (!r || !r->ok || !r->model_valid) return 0;
    f32 u[5], x[3], k[3], l = 0.f, dot = 0.f;
    for (int i = 0; i < 5; i++) *rng = *rng * 1664525u + 1013904223u, u[i] = (f32)(*rng >> 8) * (1.f / 16777216.f);
    OskShadowCap at = {{0.f, 0.f, 0.f}, {0.f, 0.f, 0.f}, 0.f};
    if (r == &B.r1) {
        const u32 b = (u32)(u[0] * (f32)r->skel.bone_count) % r->skel.bone_count;
        const s32 up = r->skel.parent[b];
        const f32 *m = r->model[b], *q = up >= 0 ? r->model[up] : m, a[3] = {m[3], m[7], m[11]}, e[3] = {q[3], q[7], q[11]};
        mat34_point(r->world, a, at.a), mat34_point(r->world, e, at.b);
    } else {
        OskShadowCap c[OSK_SHADOW_RIG_MAX];
        const u32 n = osk_shadow_rig_caps(&r->shadow, &r->skel, (const f32(*)[12])r->model, r->world, 0, c, OSK_SHADOW_RIG_MAX);
        f32 much[OSK_SHADOW_RIG_MAX], all = 0.f;
        for (u32 i = 0; i < n; i++) {
            const f32 d[3] = {c[i].b[0] - c[i].a[0], c[i].b[1] - c[i].a[1], c[i].b[2] - c[i].a[2]};
            all += much[i] = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]) + c[i].r;
        }
        u32 w = 0;
        for (f32 t = all * u[0]; w + 1u < n && t >= much[w]; w++) t -= much[w];
        if (w >= n) return 0;
        at = c[w];
    }
    for (int i = 0; i < 3; i++) x[i] = at.b[i] - at.a[i], l += x[i] * x[i];
    if (l < 1e-4f) x[0] = x[1] = 0.f, x[2] = l = 1.f;
    for (int i = 0; i < 3; i++) k[i] = u[2 + i] * 2.f - 1.f, dot += k[i] * x[i];
    f32 e = 0.f;
    for (int i = 0; i < 3; i++) out[i] = k[i] - x[i] * dot / l, e += out[i] * out[i];
    e = e > 1e-6f ? 1.f / sqrtf(e) : 0.f;
    for (int i = 0; i < 3; i++) out[i] *= e, pos[i] = at.a[i] + (at.b[i] - at.a[i]) * u[1] + out[i] * at.r;
    return 1;
}

static void body_hands_update(const BRig *r) {
    BH.rig = r;
    BH.ok[0] = BH.ok[1] = BH.arrow_ok = BH.fx_ok = 0;
    if (!r || !r->ok || !r->model_valid) return;
    if (r->weapon_bone >= 0) {
        const f32 *m = r->model[r->weapon_bone], p[3] = {m[3], m[7], m[11]};
        mat34_point(r->world, p, BH.arrow);
        BH.arrow_ok = 1;
    }
    if (r->fx_bone >= 0) mat34_mul(r->world, r->model[r->fx_bone], BH.fx), BH.fx_ok = 1;
    for (int h = 0; h < 2; h++) {
        int b = BH.magic[h] ? (h ? r->rmag_bone : r->lmag_bone) : -1;
        if (b < 0) b = h ? r->weapon_bone : r->shield_bone;
        if (b < 0) continue;
        f32 wm[12], o[3] = {0, 0, 0};
        mat34_mul(r->world, r->model[b], wm);
        memcpy(BH.xform[h], wm, sizeof wm);
        mat34_point(wm, o, BH.pos[h]);
        BH.ok[h] = 1;
    }
}

/* When the strokes splash: the behaviour data's triggers (DefaultMale.txt SwimForwardSlow, SwimBackward, ...; first person
 * SwimLocomotion_1stP), and of treading water the clip's own. */
static const char *s_swim_sound;
const char *osk_body_swim_sound(void) { return s_swim_sound; }
static void swim_sounds(const OskBodyFrame *f, const BRig *L, f32 dt) {
    static const f32 kTread[] = {0.3f, 1.7667f}, kStroke[] = {0.52f}, kBack[] = {0.736f}, kFirst[] = {0.533f, 2.f, 2.9333f};
    s_swim_sound = NULL;
    if (!f->swimming || !L->have[CL_SWIM_IDLE]) { B.swim_t = 0.f; return; }
    const int go = B.swim_go > 0.5f, back = go && !f->first_person && B.swim_y < -0.5f;
    const f32 *at = !go ? kTread : f->first_person ? kFirst : back ? kBack : kStroke;
    const int n = !go ? 2 : f->first_person ? 3 : 1;
    const int c = !go || !L->have[CL_SWIM_F] ? CL_SWIM_IDLE : back ? CL_SWIM_B : CL_SWIM_F;
    const f32 len = L->clip[c].duration, was = B.swim_t;
    B.swim_t += dt;
    for (int i = 0; i < n; i++)
        if (at[i] > was && at[i] <= B.swim_t) s_swim_sound = go ? "FSTSwimSwim" : "FSTSwimTread";
    if (B.swim_t >= len) B.swim_t = fmodf(B.swim_t, len > 0.1f ? len : 0.1f);
}
int osk_body_head(f32 rot[9], f32 off[3]) {
    if (!B.head_on) return 0;
    memcpy(B.head_view, B.head, sizeof B.head);
    for (int r = 0; r < 3; r++) memcpy(rot + r * 3, B.head + r * 4, 12), off[r] = B.head[r * 4 + 3];
    return B.head_used = 1;
}

void osk_body_update(const OskBodyFrame *f, f32 dt) {
    if (!B.ok) return;
    u64 t0 = osk_time_us();
    B.first_person = f->first_person;
    B.hidden = f->hidden;
    B.weapon_drawn = f->weapon_drawn;
    B.torch_w = !B.torch.ok ? 0.f : B.torch_w + dt * 3.f < 1.f ? B.torch_w + dt * 3.f : 1.f;
    { /* into an action from another, blended as the graph does (blendFast 0.05 s; bowDrawn 0.2 s; at once from the first pull) */
        const u32 was = B.action, now = f->action;
        const int swings = now >= OSK_BODY_ACT_ATTACK_R && now <= OSK_BODY_ACT_POWER, swung = was >= OSK_BODY_ACT_ATTACK_R && was <= OSK_BODY_ACT_POWER;
        if (now == OSK_BODY_ACT_BLOCK_HIT && (was != now || f->action_t < B.action_t)) B.hit_n = B.hit_n * 1103515245u + 12345u, B.hit_n ^= B.hit_n >> 16;
        if (was != now || (swings && f->action_t < B.action_t)) {
            B.from_act = was, B.from_t = B.action_t;
            B.from_len = was == OSK_BODY_ACT_BOW_DRAW && now == OSK_BODY_ACT_BOW_HOLD ? 0.2f
                         : bow_act(was) && bow_act(now) && !(was == OSK_BODY_ACT_BOW_DRAW && B.action_t < 1.067f) ? 0.05f
                         : was >= OSK_BODY_ACT_BASH_INTRO && was < OSK_BODY_ACT_BASH_POWER && now > was ? 0.05f
                         : swings && swung ? (now == OSK_BODY_ACT_POWER ? 0.05f : B.stance == OSK_STANCE_FISTS ? 0.1f : 0.15f) : 0.f; /* blendAttackCombo */
            B.from_w = B.from_len > 0.f ? 0.f : 1.f;
        } else if (B.from_w < 1.f) {
            B.from_w += dt / B.from_len;
            if (B.from_w > 1.f) B.from_w = 1.f;
        }
        /* the string: let down unshot it eases back */
        if (xbow()) { /* spanned but from the shot to the end of the reload */
            if (now == OSK_BODY_ACT_RELOAD || now == OSK_BODY_ACT_BOW_LOOSE) B.bow_st = OSK_BOW_RELEASE, B.bow_t = f->action_t;
            else B.bow_st = f->spanned ? OSK_BOW_REST : OSK_BOW_RELEASE, B.bow_t = f->spanned ? 0.f : OSK_XBOW_LOOSE_S;
            B.bow_ease = 0.f;
        } else if (now == OSK_BODY_ACT_BOW_DRAW) B.bow_st = OSK_BOW_DRAW, B.bow_t = f->action_t, B.bow_ease = 0.f;
        else if (now == OSK_BODY_ACT_BOW_HOLD) B.bow_st = OSK_BOW_HOLD, B.bow_t = f->action_t, B.bow_ease = 0.f;
        else if (now == OSK_BODY_ACT_BOW_LOOSE && was != now) B.bow_st = OSK_BOW_RELEASE, B.bow_t = 0.f, B.bow_ease = 0.f;
        else if (B.bow_st == OSK_BOW_RELEASE) B.bow_t += dt;
        else if (B.bow_st != OSK_BOW_REST && (B.bow_ease += dt * 5.f) >= 1.f) B.bow_st = OSK_BOW_REST;
        B.move_dir = f->move_dir;
    }
    B.action = f->action;
    B.action_t = f->action_t;
    {
        f32 fo = f->actor_fade_out < 0.f ? 0.f : f->actor_fade_out > 1.f ? 1.f : f->actor_fade_out;
        B.eff_fade = B.actor_fade * (1.f - fo);
    }
    if (B.wblood_on && !osk_weapon_blood_alpha(B.wblood_t += dt)) B.wblood_on = 0; /* issue #4: dried off */
    /* locomotion weights from ground speed (3rd-person clip speeds) */
    const BRig *L = B.r3.ok ? &B.r3 : &B.r1;
    /* Ignore brief <=0.12 s ungrounding on terrain ripples when not jumping so running never stutters into land/idle. */
    if (f->grounded) {
        if (!B.was_grounded && B.air_grace > 0.12f) B.t_land = 0.f, B.land_w = 1.f;
        B.air_grace = 0.f;
    } else {
        if (f->jumped) B.air_grace = 0.25f, B.t_air = 0.f;
        else if (B.was_grounded) B.t_air = 1e3f; /* walked off a ledge: fall loop */
        B.air_grace += dt;
        B.t_air += dt;
    }
    const int eff_ground = f->grounded || f->swimming || (!f->jumped && B.air_grace <= 0.12f);
    if (f->swimming) B.t_land = 1e3f, B.land_w = 0.f, B.air_grace = 0.f;
    B.swim_w = approach(B.swim_w, f->swimming ? 1.f : 0.f, 4.f, dt);
    {
        const int go = f->swimming && f->speed > 5.f;
        B.swim_go = approach(B.swim_go, go ? 1.f : 0.f, 4.f, dt);
        if (go) {
            B.swim_x = approach(B.swim_x, sinf(f->move_dir), 5.f, dt);
            B.swim_y = approach(B.swim_y, cosf(f->move_dir), 5.f, dt);
        }
    }
    swim_sounds(f, L, dt);
    const int sneak = f->sneaking && eff_ground && !f->swimming && L->have[CL_SNEAK_IDLE];
    B.sneak_w = approach(B.sneak_w, sneak ? 1.f : 0.f, 5.f, dt);
    /* gait speeds: discrete walk vs run selection (matching Skyrim LE) so armor weight / slight speed reductions
     * never trap the body in an out-of-phase walk+run blend that produces choppy short steps. */
    f32 ws = L->walk_speed + (L->sneak_walk_speed - L->walk_speed) * B.sneak_w;
    f32 rs = L->run_speed + (L->sneak_run_speed - L->run_speed) * B.sneak_w, sp = eff_ground ? f->speed : 0.f;
    const f32 runs_at = ws * 1.45f;
    f32 len[2], pace[2];
    gait_step(f, dt);
    const int gk = B.sneak_w > 0.5f ? (B.go_y < 0.995f ? GK_SNEAK : -1) : B.gk;
    const int aside = gait_measure(gk, 0, &len[0], &pace[0]) && gait_measure(gk, 1, &len[1], &pace[1]);
    if (aside) ws = pace[0], rs = pace[1];
    /* full steps, slower ones when he goes slower: a step half blended with standing slides (in the first person the arms swing less) */
    f32 want_walk = sp < 5.f ? 0.f : fminf(sp / (f->first_person ? ws : 0.35f * ws), 1.f);
    f32 want_run = sp > runs_at ? 1.f : 0.f;
    f32 want_sprint = f->sprinting && !sneak && sp > rs * 0.95f ? 1.f : 0.f;
    B.walk_w = approach(B.walk_w, want_walk, 8.f, dt);
    B.run_w = approach(B.run_w, want_run, 7.f, dt);
    B.sprint_w = approach(B.sprint_w, want_sprint, 6.f, dt);
    B.t_land += dt;
    if (B.t_land > 0.35f) B.land_w = approach(B.land_w, 0.f, 4.f, dt);
    B.air_w = approach(B.air_w, eff_ground ? 0.f : 1.f, 8.f, dt);
    B.was_grounded = f->grounded;
    /* clocks */
    B.t_idle += dt;
    tail_tick(dt);
    if (B.r3.tail0 >= 0) osk_tails_update();
    const OskAnimClip *wc = L->have[CL_WALK] ? &L->clip[CL_WALK] : &L->clip[CL_IDLE];
    const OskAnimClip *rc = L->have[CL_RUN] ? &L->clip[CL_RUN] : wc;
    f32 cycle = wc->duration + (rc->duration - wc->duration) * B.run_w;
    const int sc = sprint_clip(L, f->weapon_drawn);
    if (sc >= 0 && B.sprint_w > 0.f) cycle += (L->clip[sc].duration - cycle) * B.sprint_w;
    if (B.sneak_w > 0.f && L->have[CL_SNEAK_WALK]) { /* the crouched gait's own cycle */
        const f32 sw = L->clip[CL_SNEAK_WALK].duration, sr = L->have[CL_SNEAK_RUN] ? L->clip[CL_SNEAK_RUN].duration : sw;
        cycle += (sw + (sr - sw) * B.run_w - cycle) * B.sneak_w;
    }
    if (cycle > 0.f && B.walk_w > 0.f) {
        /* playback rate follows actual speed vs the active gait speed (including 500 u/s sprint) with a tight cap so
         * fast movement never speeds the leg cycle into frantic baby steps. */
        f32 clip_v = ws + (rs - ws) * B.run_w;
        if (aside) cycle = len[0] + (len[1] - len[0]) * B.run_w;
        if (B.sprint_w > 0.f) clip_v += (500.f - clip_v) * B.sprint_w;
        if (f->scale > 0.f) clip_v *= f->scale; /* (longer legs) */
        f32 rate = clip_v > 1.f && sp > 1.f ? sp / clip_v : 1.f;
        if (rate > 1.25f) rate = 1.25f;
        if (rate < 0.35f) rate = 0.35f;
        if (bow_act(f->action) && L == &B.r3 && B.sneak_w < 0.5f && L->extra.have[XC_DRAWN_WALK]) { /* Bow_*Blend: 0.1 .. 1.75 of the clip's speed */
            const int i = (int)(f->move_dir * (4.f / 3.14159265f) + 8.5f) & 7;
            const f32 v = L->extra.speed[XC_DRAWN_WALK + i] > 10.f ? L->extra.speed[XC_DRAWN_WALK + i] : 80.f;
            rate = sp / v > 1.75f ? 1.75f : sp / v < 0.1f ? 0.1f : sp / v;
            cycle = L->extra.clip[XC_DRAWN_WALK + i].duration;
        }
        if (B.swim_w > 0.5f && L->have[CL_SWIM_F]) rate = 1.f, cycle = L->clip[CL_SWIM_F].duration;
        B.phase += dt * rate / cycle;
        B.phase -= floorf(B.phase);
        B.t_loco += dt * rate;
    }
    body_magic_ensure_loaded();
    mag_phases_update(f, dt);
    /* action blend in/out */
    if (f->action != B.last_action) {
        if (B.last_action == OSK_BODY_ACT_COUNT || whole_body(f->action)) B.act_w = f->action ? 1.f : 0.f;
        B.last_action = f->action;
    }
    f32 want_act = f->action != OSK_BODY_ACT_NONE ? 1.f : 0.f;
    if (f->action != OSK_BODY_ACT_NONE && f->action != OSK_BODY_ACT_BLOCK && f->action != OSK_BODY_ACT_DEATH && f->action != OSK_BODY_ACT_FALL &&
        f->action != OSK_BODY_ACT_BOW_DRAW && f->action != OSK_BODY_ACT_BOW_HOLD && f->action != OSK_BODY_ACT_BASH_INTRO) {
        f32 d = osk_body_action_duration(f->action);
        if (d > 0.f && f->action_t > d - 0.12f) want_act = 0.f; /* ease out at the end */
    }
    B.act_w = approach(B.act_w, want_act, 8.f, dt);
    clip_step(f, dt);
    int armed = f->weapon_drawn;
    /* 3rd-person rig is only needed when visible in 3rd person or for 1st-person melee blade sweep. */
    const int need_blade = B.weapon.ok && armed && B.r3.weapon_bone >= 0 && B.stance != OSK_STANCE_BOW;
    const int r3_drawn = !f->hidden && !f->first_person;
    if (B.r3.ok) {
        heading_world(B.r3.world, f->heading, f->pos);
        if (f->scale > 0.f)
            for (int i = 0; i < 12; i++) if (i % 4 != 3) B.r3.world[i] *= f->scale;
        B.blade_ok = 0;
        if (r3_drawn || need_blade || !B.r3.model_valid) {
            rig_pose(&B.r3, f, armed, dt);
            /* blade from the WEAPON bone (drawn) */
            if (need_blade) {
                if (B.weapon.bounds_pending) static_resolve_bounds(&B.weapon);
                f32 wm[12], o[3] = {0, 0, 0};
                mat34_mul(B.r3.world, B.r3.model[B.r3.weapon_bone], wm);
                mat34_point(wm, o, B.hilt);
                mat34_point(wm, B.weapon.axis_tip, B.tip);
                B.blade_ok = 1;
            }
        }
    } else {
        B.blade_ok = 0;
    }
    const int fp_armed = f->weapon_drawn || f->action == OSK_BODY_ACT_EQUIP || f->action == OSK_BODY_ACT_UNEQUIP ||
                         BH.magic[0] || BH.magic[1] || B.mp[0] != MP_IDLE || B.mp[1] != MP_IDLE ||
                         f->action != OSK_BODY_ACT_NONE || B.clip1;
    const int fp_drawn = fp_armed || B.torch.ok; /* a torch is held up whatever the other hand does */
    const int r1_drawn = f->first_person && !f->hidden && fp_drawn;
    if (B.r1.ok && f->first_person && !f->hidden && (fp_drawn || !B.r1.model_valid)) {
        rig_pose(&B.r1, f, fp_armed || !B.torch.ok, dt);
        /* first person: skeleton placed so that the camera bone sits at the eye, rotated by yaw then pitch */
        f32 cam[3] = {0.f, 0.f, 120.f};
        if (B.r1.cam_bone >= 0) cam[0] = B.r1.model[B.r1.cam_bone][3], cam[1] = B.r1.model[B.r1.cam_bone][7], cam[2] = B.r1.model[B.r1.cam_bone][11];
        f32 cy = cosf(f->yaw), sy = sinf(f->yaw), cp = cosf(f->pitch), spp = sinf(f->pitch);
        /* R = Ryaw * Rpitch: Rpitch about +X (forward +Y tilts to +Z for pitch > 0) */
        f32 R[9] = {cy, sy * cp, -sy * spp, -sy, cy * cp, -cy * spp, 0.f, spp, cp};
        /* the view has the head as it was posed last: the arms go where they are beside it now */
        f32 now[12] = {1.f, 0.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 0.f, 1.f, 0.f};
        if (B.r1.cam_bone >= 0 && r1_drawn) {
            memcpy(now, B.r1.model[B.r1.cam_bone], sizeof now);
            for (int k = 0; k < 3; k++) { /* (from its 120.5 standing; crouched its height is the camera's own business) */
                const f32 d = f->sneaking || B.sneak_w > 0.f ? 0.f : cam[k] - (k == 2 ? 120.5f : 0.f);
                now[k * 4 + 3] = B.clip1 ? cam[k] - (k == 2 ? 120.5f : 0.f) : d < -12.f ? -12.f : d > 12.f ? 12.f : d;
            }
        }
        if (B.head_used) {
            f32 t[9], q[9];
            for (int r = 0; r < 3; r++)
                for (int c = 0; c < 3; c++) t[r * 3 + c] = R[r * 3] * B.head_view[c] + R[r * 3 + 1] * B.head_view[4 + c] + R[r * 3 + 2] * B.head_view[8 + c];
            for (int r = 0; r < 3; r++)
                for (int c = 0; c < 3; c++) q[r * 3 + c] = t[r * 3] * now[c * 4] + t[r * 3 + 1] * now[c * 4 + 1] + t[r * 3 + 2] * now[c * 4 + 2];
            memcpy(R, q, sizeof q);
        }
        memcpy(B.head, now, sizeof now), B.head_on = (u8)r1_drawn;
        f32 *w = B.r1.world;
        for (int r = 0; r < 3; r++) {
            w[r * 4 + 0] = R[r * 3 + 0];
            w[r * 4 + 1] = R[r * 3 + 1];
            w[r * 4 + 2] = R[r * 3 + 2];
            w[r * 4 + 3] = f->eye[r] - (R[r * 3] * cam[0] + R[r * 3 + 1] * cam[1] + R[r * 3 + 2] * cam[2]);
        }
    }
    if (!r1_drawn) B.head_on = 0;
    B.head_used = 0;
    /* palettes (frame memory) for the rig that will be drawn */
    BRig *dr = f->first_person ? &B.r1 : &B.r3;
    const int dr_drawn = f->first_person ? r1_drawn : r3_drawn;
    B.st.palette_bones = 0;
    B.st.meshes = B.st.meshes_ready = B.st.meshes_failed = 0;
    for (int k = 0; k < 2; k++) {
        BRig *r = k ? &B.r1 : &B.r3;
        for (u32 m = 0; m < r->skin_count; m++) {
            BSkin *s = &r->skin[m];
            s->pal = NULL;
            if (s->skin_pending) {
                const BSkinCacheEntry *ce = skin_cache_find(r, s->src_key);
                if (ce) {
                    size_t before = B.tracked;
                    skin_populate_from_cache(s, ce);
                    if (B.tracked != before) osk_mem_track(OSK_MEM_ACTORS, (ptrdiff_t)B.tracked - (ptrdiff_t)before);
                }
            }
            B.st.meshes++;
            osk_res_touch(s->res, 1e6f);
            if (!s->skin_pending && osk_res_mesh_gpu(s->res)) B.st.meshes_ready++;
            else if (osk_res_state(s->res) == OSK_RES_FAILED) B.st.meshes_failed++;
            if (r != dr || !dr_drawn || s->skin_pending || !r->model_valid || f->hidden || !osk_res_mesh_gpu(s->res)) continue;
            s->pal = (OskAnimMat34 *)osk_frame_alloc(sizeof(OskAnimMat34) * (s->entries ? s->entries : 1), 16);
            if (!s->pal) continue;
            osk_anim_skin_matrices((const OskAnimMat34 *)r->model, s->entry_skel, (const OskAnimMat34 *)s->entry_inv,
                                   s->entries, s->pal);
            B.st.palette_bones += s->entries;
        }
    }
    if (B.weapon.res) osk_res_touch(B.weapon.res, 1e6f);
    if (B.weapon.bow_res) osk_res_touch(B.weapon.bow_res, 1e6f);
    if (B.offhand.res) osk_res_touch(B.offhand.res, 1e6f);
    if (B.weapon_art.res) osk_res_touch(B.weapon_art.res, 1e6f);
    if (B.offhand_art.res) osk_res_touch(B.offhand_art.res, 1e6f);
    if (B.shield.res) osk_res_touch(B.shield.res, 1e6f);
    if (B.torch.res) osk_res_touch(B.torch.res, 1e6f);
    /* M1. First-person hands that are not posed (hidden by a script, or down) are nowhere: spells left from where they were
     * last seen, in Riverwood for a player at Whiterun's tower */
    body_hands_update(f->first_person && !r1_drawn ? NULL : dr);
    B.st.update_us = (u32)(osk_time_us() - t0);
}

/* ------------------------------------------------------------------ draws */
static u8 g_skin[4]; /* OskDrawItem.actor_tint of the player's skin */
void osk_body_set_skin(const u8 rgba[4]) { memcpy(g_skin, rgba, 4); }
void osk_body_set_actor_fade(f32 visibility) {
    if (!isfinite(visibility)) return;
    B.actor_fade = visibility < 0.f ? 0.f : visibility > 1.f ? 1.f : visibility;
}

static int s_unseen;
void osk_body_set_unseen(int on) { s_unseen = on; }
OskGpuMesh osk_body_mesh(const char *path) {
    const u64 key = osk_path_key(path);
    const OskResSubmeshInfo *subs;
    u32 n;
    for (u32 m = 0; m < B.r3.skin_count; m++)
        if (B.r3.skin[m].key == key || B.r3.skin[m].src_key == key) return osk_res_mesh_draw_info(B.r3.skin[m].res, &subs, &n, NULL);
    return 0;
}

static const OskMembrane *s_layer[OSK_LAYER_KINDS][4];
static u32 s_layers[OSK_LAYER_KINDS], s_kind; /* s_kind: what is being drawn */
void osk_body_set_layers(int kind, const OskMembrane *const *look, u32 n) {
    s_layers[kind] = n < 4 ? n : 4;
    for (u32 i = 0; i < s_layers[kind]; i++) s_layer[kind][i] = look[i];
}

static int emit(OskDrawList *out, OskGpuMesh g, const OskResSubmeshInfo *sub, const f32 *w, const f32 *bones) {
    if (out->count >= out->capacity) return 0;
    OskBodyLook look;
    const int looks = osk_look_holes(&look, 0, s_layer[s_kind], s_layers[s_kind], sub->pass);
    if (looks < 0) return 1;
    OskDrawItem *it = &out->items[out->count++];
    memset(it->tint, 0, sizeof it->tint);
    memset(it->actor_tint, 0, sizeof it->actor_tint);
    if (sub->shader == OSK_SHADER_SKIN) memcpy(it->actor_tint, g_skin, 4);
    it->sun_shade = 0; /* T-CHARS3 */
    u16 dither = 0u;
    if (B.eff_fade < 0.995f) {
        int df = (int)(B.eff_fade * 254.0f + 0.5f);
        if (df < 1) df = 1;
        if (df > 254) df = 254;
        dither = (u16)df;
    }
    it->dither_fade = dither;
    if (looks) osk_look_push(out, it, &look);
    it->snow = OSK_DRAW_BODY;
    u32 pass = sub->pass;
    u32 shader = pass == OSK_PASS_TRANSLUCENT ? 0 : sub->shader;
    u32 mat = pass == OSK_PASS_TRANSLUCENT ? 0 : sub->material_sort;
    u32 dd = pass == OSK_PASS_TRANSLUCENT ? 0xFFFFFFu : 0u;
    it->sort_key = ((u64)(pass & 0xFu) << OSK_SORT_PASS_SHIFT) | ((u64)(shader & 0x3Fu) << OSK_SORT_SHADER_SHIFT) |
                   ((u64)(mat & 0x3FFFFFFFu) << OSK_SORT_MATERIAL_SHIFT) | (u64)dd;
    it->mesh = g;
    it->submesh = sub->submesh;
    it->pass = (u8)pass;
    it->lod = 0;
    it->world = w;
    it->bones = bones;
    for (u32 k = 0; k < s_layers[s_kind] && (pass == OSK_PASS_OPAQUE || pass == OSK_PASS_ALPHA_TEST); k++)
        if (!(s_layer[s_kind][k]->flags & OSK_EFSH_F_SKIN_ONLY) || sub->shader == OSK_SHADER_SKIN) osk_membrane_push(out, it, s_layer[s_kind][k], B.first_person);
    return 1;
}

/* `drop`: submesh bits left out (issue 4: the scabbard of a drawn weapon, or all but it); `solid`: an arrow
 * without the streak behind it, which is an effect (a bound arrow is translucent itself); `blood`: the weapon blood's
 * alpha (issue #4), 0 = none */
static void emit_static(OskDrawList *out, const BStatic *s, const f32 *rig_world, const f32 *bone, int solid, u32 drop, u8 blood) {
    if (!s->ok || !s->res) return;
    const OskResSubmeshInfo *subs = NULL;
    u32 n = 0;
    OskGpuMesh g = osk_res_mesh_draw_info(s->res, &subs, &n, NULL);
    if (!g) return;
    f32 *w = (f32 *)osk_frame_alloc(12 * sizeof(f32), 16);
    if (!w) return;
    mat34_mul(rig_world, bone, w);
    for (u32 k = 0; k < n; k++)
        if (!(solid && subs[k].pass == OSK_PASS_TRANSLUCENT && subs[k].shader == OSK_SHADER_EFFECT) && !(subs[k].submesh < 32 && (drop >> subs[k].submesh & 1)) &&
            emit(out, g, &subs[k], w, NULL))
            B.st.draws++;
    const u32 bn = blood ? osk_res_mesh_blood_subs(s->res, &subs) : 0;
    for (u32 k = 0; k < bn; k++)
        if (emit(out, g, &subs[k], w, NULL)) {
            OskDrawItem *it = &out->items[out->count - 1];
            it->tint[0] = it->tint[1] = it->tint[2] = 255, it->tint[3] = blood;
            B.st.draws++;
        }
}

/* An enchantment's model on the weapon in the hand; its billboards are the flashes of a blow (hidden until one lands). */
static void emit_art(OskDrawList *out, const BStatic *s, const f32 *rig_world, const f32 *bone) {
    const OskResSubmeshInfo *subs = NULL;
    u32 n = 0, drop = 0;
    if (!s->ok || !osk_res_mesh_draw_info(s->res, &subs, &n, NULL)) return;
    for (u32 k = 0; k < n; k++)
        if (subs[k].billboard && subs[k].submesh < 32) drop |= 1u << subs[k].submesh;
    emit_static(out, s, rig_world, bone, 0, drop, 0);
}

void osk_body_set_arrows(u32 n) { B.arrows = n; }

/* TESV.exe 0x6e3330, 0x6e30b0: arrow k of the player's quiver ("Arrow:0" is k = 0) is there while more than k are left,
 * without the one on the string. A full quiver is the plain mesh: fewer draws. */
static void emit_quiver(OskDrawList *out, const f32 *rig_world, const f32 *bone, int nocked) {
    const u32 left = B.arrows > (u32)nocked ? B.arrows - (u32)nocked : 0;
    const OskResSubmeshInfo *subs = NULL;
    u32 n = 0, drop = 0;
    if (B.quiver_few.ok && left < 8 && osk_res_mesh_draw_info(B.quiver_few.res, &subs, &n, NULL)) {
        for (u32 k = 0; k < n; k++)
            if (subs[k].arrow > left && subs[k].submesh < 32) drop |= 1u << subs[k].submesh;
        if (drop) {
            emit_static(out, &B.quiver_few, rig_world, bone, 0, drop, 0);
            return;
        }
    }
    emit_static(out, &B.quiver, rig_world, bone, 0, 0, 0);
}

/* A bow in the hand, bent as far as it is drawn. 0 = only the stiff one is there. */
static int emit_bow(OskDrawList *out, const BStatic *s, const f32 *rig_world, const f32 *bone) {
    const OskResSubmeshInfo *subs = NULL;
    u32 n = 0;
    OskGpuMesh g = s->bow && s->bow_res ? osk_res_mesh_draw_info(s->bow_res, &subs, &n, NULL) : 0;
    const f32 *pal = g ? osk_bow_palette(s->bow, (OskBowState)B.bow_st, B.bow_t, B.bow_ease) : NULL;
    f32 *w = pal ? (f32 *)osk_frame_alloc(12 * sizeof(f32), 16) : NULL;
    if (!w) return 0;
    mat34_mul(rig_world, bone, w);
    for (u32 k = 0; k < n; k++) {
        if (subs[k].shader == OSK_SHADER_EFFECT && B.bow_st != OSK_BOW_REST) continue; /* (the bound bow's flames: effects do not bend) */
        const f32 *b = osk_bow_submesh_bones(s->bow, pal, subs[k].submesh);
        if (b && emit(out, g, &subs[k], w, b)) B.st.draws++;
    }
    return 1;
}

u32 osk_body_shadows(OskShadowCap *out, u32 max) {
    BRig *r = &B.r3;
    if (!B.ok || B.hidden || s_unseen || B.first_person || !r->ok || !r->model_valid) return 0;
    return osk_shadow_rig_caps(&r->shadow, &r->skel, (const f32(*)[12])r->model, r->world, 0, out, max);
}

u32 osk_body_build_draws(const OskFrameView *v, OskDrawList *out) {
    B.st.draws = 0;
    if (!B.ok || !out || B.hidden || s_unseen) return 0;
    u64 t0 = osk_time_us();
    int fp = B.first_person;
    BRig *r = fp ? &B.r1 : &B.r3;
    if (!r->ok || !r->model_valid) return 0;
    if (fp && !B.weapon_drawn && !B.torch.ok && B.action != OSK_BODY_ACT_EQUIP && B.action != OSK_BODY_ACT_UNEQUIP) return 0; /* hide arms while sheathed */
    if (!fp && B.eff_fade <= 0.05f) return 0; /* 3P camera pulled against head: hide opaque body */
    if (!fp && v) { /* out of view or camera inside the 3P body/head capsule (free camera or tight indoor corner) */
        const f32 dx = v->cam_pos[0] - r->world[3], dy = v->cam_pos[1] - r->world[7], dz = v->cam_pos[2] - r->world[11];
        if (dx * dx + dy * dy < 32.f * 32.f && dz >= -16.f && dz <= 155.f) return 0;
        OskFrustum fr;
        const f32 c[3] = {r->world[3], r->world[7], r->world[11] + 70.f};
        osk_frustum_from_matrix(&fr, v->view_proj);
        if (!osk_frustum_sphere(&fr, c, 180.f)) return 0;
    }
    f32 *w = (f32 *)osk_frame_alloc(12 * sizeof(f32), 16);
    if (!w) return 0;
    memcpy(w, r->world, sizeof r->world);
    s_kind = OSK_LAYER_BODY;
    for (u32 m = 0; m < r->skin_count; m++) {
        BSkin *s = &r->skin[m];
        if (!s->pal) continue;
        const OskResSubmeshInfo *subs = NULL;
        u32 n = 0;
        OskGpuMesh g = osk_res_mesh_draw_info(s->res, &subs, &n, NULL);
        if (!g) continue;
        for (u32 k = 0; k < n; k++) {
            u32 sm = subs[k].submesh;
            if (sm >= s->submesh_count || s->subs[sm].palette_count == 0) continue;
            if (emit(out, g, &subs[k], w, (const f32 *)s->pal[s->subs[sm].palette_first])) B.st.draws++;
        }
    }
    s_kind = OSK_LAYER_GEAR;
    const int bow = B.stance == OSK_STANCE_BOW && !BH.magic[0] && !BH.magic[1];
    const int drawn_or_eq = B.weapon_drawn || B.action == OSK_BODY_ACT_EQUIP || B.action == OSK_BODY_ACT_UNEQUIP;
    /* What comes into a hand that is up is in it from the same moment on. */
    const int late = B.action == OSK_BODY_ACT_EQUIP && BH.swap && B.action_t < osk_body_action_hit_time(OSK_BODY_ACT_EQUIP);
    const int out_r = B.weapon_drawn && !(late && BH.swap & 2u), out_l = B.weapon_drawn && !(late && BH.swap & 1u);
    /* In the hand from the clip's weaponDraw to its weaponSheathe (weapon_drawn), else where it hangs (out of the first person's
     * sight). A bow is held in the left hand; a staff hangs nowhere, nor does what the left hand holds. */
    const int wb = out_r ? (bow && !xbow() ? r->shield_bone : r->weapon_bone) : fp || BH.staff[1] || BH.bound ? -1 : r->sheath_bone;
    const u32 scb = out_r ? B.weapon.scb : 0; /* issue 4: the blade leaves its scabbard on the hip / back */
    const u8 blood = B.wblood_on ? osk_weapon_blood_alpha(B.wblood_t) : 0; /* issue #4 */
    s_kind = OSK_LAYER_WEAPON;
    if (wb >= 0 && !(out_r && BH.magic[1] && !BH.staff[1]) && !(bow && out_r && emit_bow(out, &B.weapon, w, r->model[wb])))
        emit_static(out, &B.weapon, w, r->model[wb], 0, scb, blood); /* M1: spell in hand */
    s_kind = OSK_LAYER_GEAR;
    if (wb >= 0 && out_r && (!BH.magic[1] || BH.staff[1])) emit_art(out, &B.weapon_art, w, r->model[wb]);
    if (out_l && r->shield_bone >= 0 && (!BH.magic[0] || BH.staff[0])) emit_art(out, &B.offhand_art, w, r->model[r->shield_bone]);
    if (scb && !fp && r->sheath_bone >= 0) emit_static(out, &B.weapon, w, r->model[r->sheath_bone], 0, ~scb, 0);
    s_kind = OSK_LAYER_OFFHAND;
    if (out_l && r->shield_bone >= 0 && !(BH.magic[0] && !BH.staff[0])) emit_static(out, &B.offhand, w, r->model[r->shield_bone], 0, B.offhand.scb, 0);
    s_kind = OSK_LAYER_GEAR;
    if (r->shield_bone >= 0 && (drawn_or_eq || !fp) && !(late && BH.swap & 1u) && !BH.magic[0]) emit_static(out, &B.shield, w, r->model[r->shield_bone], 0, 0, 0);
    if (r->shield_bone >= 0 && !BH.magic[0] && B.swim_w < 0.5f) emit_static(out, &B.torch, w, r->model[r->shield_bone], 0, 0, 0);
    const int nocked = xbow() ? bow && B.weapon_drawn && r->weapon_bone >= 0 &&
                                    (B.action == OSK_BODY_ACT_BOW_LOOSE ? B.action_t < OSK_XBOW_FLIES_S : B.action == OSK_BODY_ACT_RELOAD ? B.action_t >= OSK_XBOW_BOLT_S : B.bow_st == OSK_BOW_REST)
                              : bow && B.weapon_drawn && r->weapon_bone >= 0 && /* arrowAttach to arrowRelease */
        (B.action == OSK_BODY_ACT_BOW_HOLD || (B.action == OSK_BODY_ACT_BOW_DRAW && B.action_t >= OSK_BOW_ARROW_S) ||
         (B.action == OSK_BODY_ACT_BOW_LOOSE && B.action_t < (fp || B.sneak_w > 0.5f ? OSK_BOW_FLIES_LATE_S : OSK_BOW_FLIES_S)));
    if (bow && !fp && r->quiver_bone >= 0) emit_quiver(out, w, r->model[r->quiver_bone], nocked && B.action != OSK_BODY_ACT_BOW_LOOSE);
    if (nocked)
        emit_static(out, &B.arrow, w, r->model[xbow() && r->rmag_bone >= 0 ? r->rmag_bone : r->weapon_bone], 1, 0, 0); /* (a bolt: 0x723860) */
    if (!fp && B.clip_w > 0.5f && clip_at(B.clip))
        for (u32 k = 0; k < B.prop_n; k++)
            if (osk_anim_prop_shown(&B.prop[k], B.clip_t, clip_at(B.clip)->clip.duration)) emit_static(out, &B.prop_mesh[k], w, r->model[B.prop_bone[k]], 0, 0, 0);
    B.st.build_us = (u32)(osk_time_us() - t0);
    return B.st.draws;
}
