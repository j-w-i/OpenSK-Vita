/* engine/actor: see actor.h. Owner: Agent F3 (pool, skinning, animation jobs); Agent F4 (packages, schedules,
 * location tracking, locomotion speeds, turning, events, rigid attachments). */
#include "actor/actor.h"

#include <osk/records_parity.h>
#include "actor/body_clips.h"
#include "actor/schedule.h"
#include "actor/nav.h"
#include "game/pull.h"
#include "game/ragdoll.h"
#include "anim/anim_props.h"

#include <osk/actors.h>
#include <osk/anim_attacks.h>
#include <osk/anim_casts.h>
#include <osk/anim_sets.h>
#include <osk/packages.h>
#include <osk/hash.h>
#include <osk/mesh.h>
#include <osk/skin.h>
#include <osk/world.h>

#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "anim/anim.h"
#include "asset/pak.h"
#include "asset/resource.h"
#include "asset/stream.h"
#include "core/fidelity.h"
#include "core/frame.h"
#include "core/heap.h"
#include "core/jobs.h"
#include "core/log.h"
#include "core/math.h"
#include "core/mem.h"
#include "core/profile.h"
#include "combat/combat.h"
#include "game/bow_rig.h"
#include "game/collision.h"
#include "game/actor_sweep.h"
#include "game/tails.h"
#include "game/physics.h"
#include "game/rec_check.h"
#include "game/ride.h"
#include "game/beast.h"
#include "game/vlord.h"
#include "game/scabbard.h"
#include "game/swing_times.h"
#include "platform/thread.h"
#include "world/world.h"

#define MAX_ACTORS 64
#define MAX_SETS 64           /* T-CHARS4: 56 skeleton sets in osk/anim_sets.h */
#define MAX_MESHES 10         /* skinned meshes per actor */
#define WHOLE_WAIT 8.f        /* ... somebody new is not drawn before they are all there, this long (s) at most */
#define MAX_LOOK 40           /* ... and what one could wear, before what covers what */
#define FADES 12              /* actors going from one animation into another at a time */
#define MAX_BONES 128         /* skeleton bones per actor (humans 99) */
#define MAX_JOBS 8
#define SKIN_SLOTS 192
#define SKIN_HEAP_BYTES (1024u * 1024u)
#define SPAWN_CANDIDATES 128
#define MAX_ATTACH 4          /* rigid attachments per actor */
#define REMEMBER 256          /* last positions of despawned unscheduled actors (saved); was 64: the 65th sent the first back to its start */
#define DEAD_MAX 512          /* killed refs remembered (saved); was 64: kill #65 brought #1 back to life on reload */
#define DEAD_HASH 1024        /* open-addressing index over dead_refs (power of two, > 2 * DEAD_MAX) */
#define DEAD_OLD_MAX 64       /* ACTR version 1 saves hold at most this many */
#define PATH_MAX_PTS 16       /* F5: navmesh waypoints kept per actor */
#define CPATH_MAX 8           /* waypoints of a melee chase detour (re-planned when used up or stale) */
#define MAX_RAGS 8            /* bodies falling at once; more: the oldest stays as it is */
#define FRESH_S 3.f           /* who came with the place is put where he belongs within this time */
#define SNAP_FAR 3500.f       /* nobody is put anywhere, or taken from anywhere, nearer the player than this */
#define RAG_RUSH 2            /* bodies laid out unseen at once (kept low so loading corpse-heavy cells never spikes CPU) */
#define RAG_RUSH_STEPS 1      /* 1/30 s steps per frame for an unseen pre-placed corpse */
#define RAG_CURTAIN_STEPS 6   /* the same behind a loading screen, where MAX_RAGS of them fall at once */
#define RAG_HIDE_S 30.f       /* a corpse not laid out by then is shown as it is (each takes about 90 frames, two at a time) */
#define RAG_NEAR 3000.f       /* the loading screen waits for the corpses within this */
#define ACTOR_PAL_CACHE_CAP 256u /* cached skin matrices per actor slot (12 KB); reused on LOD-staggered/idle/dead frames */
#define RAG_HIST 32           /* ragdoll bodies whose bone's last pose is kept (the speed each has when it goes limp) */
#define SEVER_MAX 2           /* severed heads at once */
#define HEAD_R 8.5f           /* a severed head: a ball of this radius (units, scale 1) ... */
#define HEAD_KG 4.5f          /* ... and mass */
#define HEAD_LIN_DAMP 0.6f    /* ... and damping (1/s): it is no ball, it rolls a little and stops */
#define HEAD_ANG_DAMP 5.f
#define HEAD_SETTLE 2.5f      /* s: then it lies where it is (its ball is let go) */
#define MAX_RESERVE 96        /* F5: furniture marker reservations */

/* ------------------------------------------------------------------ animation sets (per skeleton) */
/* T-CHARS4: the clip choice per skeleton (locomotion, turns, G1 attack / stagger / death) is the table in
 * osk/anim_sets.h, shared with the converter (osk-anim builtin-list), so every set named there is converted. */
typedef OskAnimSetDesc AnimSetDesc;

enum { CLIP_IDLE = 0, CLIP_WALK, CLIP_RUN, CLIP_TURN_L, CLIP_TURN_R, CLIP_ATTACK, CLIP_STAGGER, CLIP_DEATH,
       /* T-CHARS4: dragon-only clips (OSK_ASET_DRAGON sets; OSK_DRAGON_CLIP_* in osk/anim_sets.h) */
       CLIP_D_GIDLE, CLIP_D_GWALK, CLIP_D_LAND, CLIP_D_TAKEOFF, CLIP_D_INHALE, CLIP_D_BREATH, CLIP_D_HINHALE, CLIP_D_HBREATH,
       CLIP_D_TAIL, CLIP_D_DEATHAIR, CLIP_D_PERCH, CLIP_D_PROAR, CLIP_D_PLAND, CLIP_D_PLEAVE, CLIP_D_HOLE, CLIP_D_HOLELAND, CLIP_D_HOLEBITE,
       CLIP_D_HOLEIN, CLIP_D_HOLEOUT, CLIP_D_HOLELEAVE, CLIP_D_FLYIN, CLIP_D_FLYOUT, CLIP_D_COMES,
       /* issue #4: perches with their own clips, 5 per kind (OSK_QAI_PERCH_ROCK, _WORDWALL): idle, land, leave, inhale, flame */
       CLIP_D_RIDLE, CLIP_D_RLAND, CLIP_D_RLEAVE, CLIP_D_RINHALE, CLIP_D_RFLAME,
       CLIP_D_WIDLE, CLIP_D_WLAND, CLIP_D_WLEAVE, CLIP_D_WINHALE, CLIP_D_WFLAME,
       CLIP_D_TINHALE, CLIP_D_TFLAME, /* issue #4: a shout from a tower perch: inhale, exhale */
       CLIP_D_END,
       CLIP_ARM = CLIP_D_END, CLIP_COUNT = CLIP_ARM + 4 * 6 }; /* weapon in hand: AK_* x AC_* (osk_arm_set) */
/* What is carried, by the node it hangs from when put away, and the clips of fighting with it. */
enum { AK_NONE = 0, AK_1H, AK_2H, AK_BOW, AK_XBOW, AK_COUNT };
#define SHOOTS(kind) ((kind) >= AK_BOW)
/* What an attachment is: a thing that hangs where it hangs, the arrows on an archer's back, the one on the string, a staff (it
 * has no place on the body: in the hand or not to be seen). */
enum { AT_PLAIN = 0, AT_QUIVER, AT_ARROW, AT_STAFF, AT_TORCH };
enum { AC_IDLE = 0, AC_WALK, AC_RUN, AC_ATK1, AC_ATK2, AC_EQUIP, AC_COUNT };
#define ARM_CLIP(kind, c) (CLIP_ARM + ((kind) - 1) * AC_COUNT + (c))
OSK_STATIC_ASSERT(AK_XBOW == OSK_ARM_KINDS && AC_COUNT == OSK_ARM_CLIPS, "arm clips");
#define CLIP_BASE_COUNT CLIP_D_GIDLE
static const char *const kDragonClips[CLIP_D_END - CLIP_BASE_COUNT] = {
    OSK_DRAGON_CLIP_GROUND_IDLE, OSK_DRAGON_CLIP_GROUND_WALK, OSK_DRAGON_CLIP_LAND, OSK_DRAGON_CLIP_TAKEOFF,
    OSK_DRAGON_CLIP_INHALE, OSK_DRAGON_CLIP_BREATH, OSK_DRAGON_CLIP_HOVER_INHALE, OSK_DRAGON_CLIP_HOVER_BREATH,
    OSK_DRAGON_CLIP_TAILWHIP, OSK_DRAGON_CLIP_DEATH_AIR, OSK_DRAGON_CLIP_PERCH, OSK_DRAGON_CLIP_PERCH_ROAR, OSK_DRAGON_CLIP_PERCH_LAND,
    OSK_DRAGON_CLIP_PERCH_LEAVE, OSK_DRAGON_CLIP_HOLE, OSK_DRAGON_CLIP_HOLE_LAND, OSK_DRAGON_CLIP_HOLE_BITE, OSK_DRAGON_CLIP_HOLE_INHALE,
    OSK_DRAGON_CLIP_HOLE_BREATH, OSK_DRAGON_CLIP_HOLE_LEAVE, OSK_DRAGON_CLIP_FLY_INHALE, OSK_DRAGON_CLIP_FLY_BREATH, OSK_DRAGON_CLIP_APPROACH,
    OSK_DRAGON_CLIP_ROCK_IDLE, OSK_DRAGON_CLIP_ROCK_LAND, OSK_DRAGON_CLIP_ROCK_LEAVE, OSK_DRAGON_CLIP_ROCK_INHALE, OSK_DRAGON_CLIP_ROCK_FLAME,
    OSK_DRAGON_CLIP_WALL_IDLE, OSK_DRAGON_CLIP_WALL_LAND, OSK_DRAGON_CLIP_WALL_LEAVE, OSK_DRAGON_CLIP_WALL_INHALE, OSK_DRAGON_CLIP_WALL_FLAME,
    OSK_DRAGON_CLIP_TOWER_INHALE, OSK_DRAGON_CLIP_TOWER_FLAME};
enum { SL_NONE = 0, SL_FLIGHT, SL_READY, SL_FAILED }; /* T-CHARS4 on-demand set load state */
typedef struct SetRead { u8 set, slot; } SetRead;

/* F5: furniture clips (human skeletons only), per furniture "use": enter, loop, exit. Paths are tried with the
 * skeleton's sex folder first ("female/" or "male/"), then the shared animations folder. All are in anims.osk already
 * (F2's "animations/ *" wildcard lines). */
enum { FU_SIT_FRONT = 0, FU_SIT_LEFT, FU_SIT_RIGHT, FU_BED_LEFT, FU_BED_RIGHT, FU_BEDROLL, FU_LEAN_WALL, FU_LEAN_TABLE,
       FU_LEAN_RAIL, FU_FORGE, FU_ANVIL, FU_GRIND, FU_CHOP, FU_TANNING, FU_COOK, FU_ALCHEMY, FU_ENCHANT,
       /* furniture whose keyword picks a state of its own in the character graph (kFurnBase) */
       FU_TABLE, FU_STOOL, FU_JARL, FU_WRITE_CHAIR, FU_HAMMER, FU_HAMMER_WALL, FU_SMELT, FU_MILL, FU_SPIT, FU_COUNTER, FU_BAR, FU_ORE_FLOOR,
       FU_ORE_TABLE, FU_ORE_WALL, FU_LEDGE, FU_CROSS, FU_LAY, FU_SOLDIER, FU_KNEEL, FU_PRAY, FU_BLESS, FU_MEDITATE, FU_HIDE, FU_PEEK,
       FU_SEARCH_CHEST, FU_SEARCH_TABLE, FU_WRITE, FU_SHACKLED, FU_WOUND1, FU_WOUND2, FU_WOUND3, FU_CHISEL, FU_CHISEL_KNEEL, FU_SORROW, FU_STONES,
       /* what people do at the idle markers (OSK_FURN_MARKER) */
       FU_STAND, FU_BROWSE, FU_SWEEP, FU_WARM, FU_WARM_LOW, FU_LOOK_FAR, FU_HOE, FU_BOOK, FU_STUDY, FU_EXAMINE, FU_PRAY_STAND, FU_DRINK, FU_FEED, FU_FLOWERS,
       FU_DRUNK, FU_HORN_STORM, FU_HORN_EMPIRE, FU_FLUTE, FU_LUTE, FU_DRUM, FU_WIPE_BROW, FU_ATTENTION, FU_POTIONS, FU_LEDGER, FU_POINT, FU_NERVOUS,
       FU_LOCKPICK, FU_SELL, FU_DIRT, FU_DOLL, FU_RITUAL, FU_ASTRID, FU_EXTRACTOR,
       /* what animals do at the idle markers put down for them (kBeastSpots): clips below meshes/actors */
       FU_BEAR_LIES, FU_CAT_LIES, FU_DOG_LIES, FU_COW_GRAZES, FU_FALMER_SQUATS, FU_SEEKER_READS, FU_COUNT };
/* The loops follow one another (the graph's "00NextClip"): LOOP, LOOP2 ..., and from the last one LOOP again. */
enum { FC_ENTER = 0, FC_LOOP, FC_EXIT, FC_LOOP2, FC_LOOP3, FC_LOOP4, FC_LOOP5, FC_COUNT };
enum { SN_COUNT = 4 };
enum { SW_IDLE = 0, SW_FORWARD, SW_COUNT };
#define CLIP_FORGET 4 /* osk_actors_clip_forget: at once */
#define QIDLE_MAX 48 /* T-INTROVIS: distinct quest idle clips per set (MQ101 carts: 4 prisoners + driver, idle/sway/exit) */
static const char *const kFurnClips[FU_COUNT][FC_COUNT] = {
    {"chair_frontentervar1", "chair_idlebasevar2", "chair_frontexit"},
    {"chair_leftenter", "chair_idlebasevar2", "chair_leftexit"},
    {"chair_rightenter", "chair_idlebasevar2", "chair_rightexit"},
    {"bed_leftenter", "bed_leftsleep", "bed_leftexit"},
    {"bed_rightenter", "bed_rightsleep", "bed_rightexit"},
    {"bedroll_frontenter", "bedroll_frontsleep", "bedroll_frontexit"},
    {"wall_idlebackenter", "wall_idlebackloop", "wall_idlebackexit"},
    {"idleleantable_enter", "idleleantable", "idleleantable_exit"},
    {"railleanenter", "railleanidle", "railleanexit"},
    {NULL, "blacksmithforgepull", "blacksmithforgeexit", "blacksmithforgehammer", "blacksmithforgetemper", "blacksmithforgehammer", "blacksmithforgediscard"},
    {"blacksmithanvilenter", "blacksmithanvilhammer", "blacksmithanvilexit", "blacksmithanvilidle"},
    {"blacksmithsharpeningwheelenter", "blacksmithsharpeningwheelspin", "blacksmithsharpeningwheelexit"},
    {"animobjectchopstart", "animobjectchoploop", "animobjectchopstop"},
    {"craftingtanningenterb", "craftingtanningidleb", "craftingtanningexitb", "craftingtanningidlea"},
    {"craftingcookingpotenter", "craftingcookingpotstir", "craftingcookingpotexit", "craftingcookingpottap"},
    {"craftingalchemybenchenter", "craftingalchemybenchpoundboth", "craftingalchemybenchexit", "craftingalchemybenchstirboth"},
    {"craftingenchantingbenchenter", "craftingenchantingbenchidle", "craftingenchantingbenchexit"},
    [FU_TABLE] = {"tablebackenter", "aobartableidle", "tablebackexit", "aobartableidlevar2"},
    [FU_STOOL] = {"stoolbackenter", "aobarstoolidle", "stoolbackexit", "aobarstoolidlevar2"},
    [FU_JARL] = {"special_jarlchairenterwr", "special_jarlchairidlewr", "special_jarlchairexitwr"},
    [FU_WRITE_CHAIR] = {"chair_leftenter", "idlewritetablechairidle", "chair_leftexit"},
    [FU_HAMMER] = {"aohammerenter", "aohammerloop", "aohammerexit", "aohammerloop", "aohammeridle"},
    [FU_HAMMER_WALL] = {"aohammerwallenter", "aohammerwallloop", "aohammerwallexit", "aohammerwallidle"},
    [FU_SMELT] = {"craftingsmelterenter", "craftingsmeltershovel", NULL, "craftingsmelterpour"},
    [FU_MILL] = {NULL, "craftingmillpush", NULL},
    [FU_SPIT] = {"craftingcookingpotenter", "craftingcookingpotstir", "craftingcookingpotexit", "craftingcookingpotbasting", "craftingcookingpotspinenter",
                 "craftingcookingpotspin", "craftingcookingpotspinexit"},
    [FU_COUNTER] = {"animobjectcounterenter", "animobjectcounteridleloopright", "animobjectcounterexit", "animobjectcounterrighttoarm",
                    "animobjectcounteridlearmsloopright", "animobjectcounterarmtoright"},
    [FU_BAR] = {"animobjectcounterenter", "animobjectcounteridleloopright", "animobjectcounterexit", "animobjectcounterwiperighttoleft",
                "animobjectcounterwipeloopleft", "animobjectcounterwipelefttoright"},
    [FU_ORE_FLOOR] = {"idlepickaxe_floorenter", "idlepickaxe_floor", "idlepickaxe_floorexit"},
    [FU_ORE_TABLE] = {"idlepickaxe_wallenter", "idlepickaxe_table", "idlepickaxe_wallexit"},
    [FU_ORE_WALL] = {"idlepickaxe_wallenter", "idlepickaxe_wall", "idlepickaxe_wallexit"},
    [FU_LEDGE] = {"idlesitledge_enter", "idlesitledge", "idlesitledge_exit"},
    [FU_CROSS] = {"idlesit_crosslegged_enter", "idlesit_crosslegged", "idlesit_crosslegged_exit"},
    [FU_LAY] = {"idlelaydown_enter", "idlelaydown", "idlelaydown_exit"},
    [FU_SOLDIER] = {"wall_soldier_idlebackenter", "wall_soldier_idlearmscrossedloop", "wall_soldier_idlearmscrossedexit",
                    "wall_soldier_idlearmscrossedtohandsonhips", "wall_soldier_idlehandsonhipsloop", "wall_soldier_idlehandsonhipstoarmscrossed"},
    [FU_KNEEL] = {"idlekneelenter", "idlekneelidle", "idlekneelexit"},
    [FU_PRAY] = {"idlepraycrouched_enter", "idlepraycrouched_loop", "idlepraycrouched_exit"},
    [FU_BLESS] = {"idleblessingkneel_enter", "idleblessingkneel_loop", "idleblessingkneel_exit"},
    [FU_MEDITATE] = {"idlegreybeardmeditateentera", "idlegreybeardmeditateidlea", "idlegreybeardmeditateexita", "idlegreybeardmeditateidleb",
                     "idlegreybeardmeditateidlec"},
    [FU_HIDE] = {"hideenter", "hideidle", "hideexit"},
    [FU_PEEK] = {"special_cornerpeekenter", "special_cornerpeekidle", "special_cornerpeekexit", "special_cornerpeekloop"},
    [FU_SEARCH_CHEST] = {NULL, "searchingchest", NULL},
    [FU_SEARCH_TABLE] = {NULL, "searchingtable", NULL},
    [FU_WRITE] = {"idlewritetablestandingenter", "idlewritetablestandingidle", "idlewritetablestandingexit"},
    [FU_SHACKLED] = {NULL, "idleshackled", "idleshackledexit"},
    [FU_WOUND1] = {NULL, "mt_wounded_01", NULL},
    [FU_WOUND2] = {NULL, "mt_wounded_02", "mt_wounded_02exit"},
    [FU_WOUND3] = {NULL, "mt_wounded_03", NULL},
    [FU_CHISEL] = {NULL, "dlc02/idlechiselstanding", NULL, "dlc02/idlechiselstandingwiggle", "dlc02/idlechiselstanding", "dlc02/idlechiselstandingwipebrow"},
    [FU_CHISEL_KNEEL] = {"dlc02/idlechiselkneeling_enter", "dlc02/idlechiselkneeling", "dlc02/idlechiselkneeling_exit", "dlc02/idlechiselkneelingwiggle"},
    [FU_SORROW] = {"dlc02/dlc2_fsorrow_enter", "dlc02/dlc2_fsorrow_loop", "dlc02/dlc2_fsorrow_exit"},
    [FU_STONES] = {NULL, "dlc02/idlestonepickup_cart", NULL},
    /* (an idle that is over in one go is followed by a while of standing about) */
    [FU_STAND] = {NULL, "mt_idle", NULL, "mt_idle_a_leg_shift", "mt_idle", "mt_idle_a_sigh_var1"},
    [FU_BROWSE] = {NULL, "idleexamine", NULL, "mt_idle", "idlestudy_enter", "idlestudy", "idlestudy_exit"},
    [FU_SWEEP] = {"animobjectsweepingidlestart", "animobjectsweepingidlebase", NULL, "animobjectsweepingidlevar1"},
    [FU_WARM] = {NULL, "idlewarmhands", NULL, "idlewarmhands_d1", "idlewarmhands", "idlewarmhands_d2"},
    [FU_WARM_LOW] = {"idlewarmhands_crouched_enter", "idlewarmhands_crouched", "idlewarmhands_crouched_exit", "idlewarmhands_crouched_d1"},
    [FU_LOOK_FAR] = {NULL, "idlelookfar", NULL, "mt_idle"},
    [FU_HOE] = {NULL, "idlehoe", NULL, "idlepickup_ground"},
    [FU_BOOK] = {NULL, "idlebook_read", NULL, "idlebook_read", "idlebook_read", "idlebook_read", "idlebook_onepage"},
    [FU_STUDY] = {"idlestudy_enter", "idlestudy", "idlestudy_exit"},
    [FU_EXAMINE] = {NULL, "idleexamine", NULL, "mt_idle"},
    [FU_PRAY_STAND] = {NULL, "idlepray", NULL},
    [FU_DRINK] = {"animobjectdrinkingidlestart", "animobjectdrinkingidlebase", "animobjectdrinkingidlestop", "animobjectdrinkingidlevar1"},
    [FU_FEED] = {NULL, "special_basketchickenfeed", NULL},
    [FU_FLOWERS] = {NULL, "mt_idle_a_swat_flies", NULL, "idlepickup_ground", "mt_idle"},
    [FU_DRUNK] = {NULL, "mt_idle_a_sway_fast", NULL, "mt_idle_a_swat_flies", "mt_idle_a_sway_fast", "mt_idle_a_shakeout", "mt_idle_a_pull_pants"},
    [FU_HORN_STORM] = {NULL, "special_strhornblow", NULL, "mt_idle"},
    [FU_HORN_EMPIRE] = {NULL, "special_hollowhornblow", NULL, "mt_idle"},
    [FU_FLUTE] = {NULL, "animobjectflutelong", NULL, "animobjectfluteshort"},
    [FU_LUTE] = {NULL, "animobjectluteloop", NULL},
    [FU_DRUM] = {NULL, "animobjectdrumloop", NULL},
    [FU_WIPE_BROW] = {NULL, "idlewipebrow", NULL, "mt_idle"},
    [FU_ATTENTION] = {NULL, "getattention01", NULL, "mt_idle"},
    [FU_POTIONS] = {NULL, "idlemagic_01", NULL, "mt_idle", "idledrinkpotion"},
    [FU_LEDGER] = {NULL, "idlewriteledgeridle", NULL, "idlewriteledgerwrite"},
    [FU_POINT] = {NULL, "mt_pointfar_02", NULL, "mt_idle"},
    [FU_NERVOUS] = {NULL, "mt_idle_nervous", NULL, "mt_idle_nervous_lookaround"},
    [FU_LOCKPICK] = {NULL, "mt_lockpick", NULL},
    [FU_SELL] = {NULL, "idlesell_idle", NULL, "idlesell"},
    [FU_DIRT] = {NULL, "byoh/special_childdirtplay", NULL},
    [FU_DOLL] = {NULL, "byoh/special_childdollplay1", NULL},
    [FU_RITUAL] = {NULL, "mt_boyritual", "mt_boyritualstand"},
    [FU_ASTRID] = {NULL, "db_astrididle", NULL},
    [FU_EXTRACTOR] = {NULL, "special_dwemerextractor", NULL, "mt_idle"},
    [FU_BEAR_LIES] = {"bear/animations/laydown", "bear/animations/layloop", "bear/animations/layexit"},
    [FU_CAT_LIES] = {"sabrecat/animations/_sabrecat_idle_getdown", "sabrecat/animations/_sabrecat_idle_laydown", "sabrecat/animations/_sabrecat_idle_getup",
                     "sabrecat/animations/_sabrecat_idle_sleep", "sabrecat/animations/_sabrecat_idle_laydownlookleft", "sabrecat/animations/_sabrecat_idle_sleep",
                     "sabrecat/animations/_sabrecat_idle_laydownlookright"},
    [FU_DOG_LIES] = {"canine/animations/dog_spice_lay_start", "canine/animations/dog_spice_lay_idle", "canine/animations/dog_spice_lay_stop",
                     "canine/animations/dog_spice_lay_tail1", "canine/animations/dog_spice_lay_idle", "canine/animations/dog_spice_lay_tail2"},
    [FU_COW_GRAZES] = {"cow/animations/idle_enterfeed", "cow/animations/idle_feed", "cow/animations/idle_exitfeed"},
    [FU_SEEKER_READS] = {"dlc02/hmdaedra/animations/special_readenter", "dlc02/hmdaedra/animations/special_readloop", "dlc02/hmdaedra/animations/special_readexit"},
    [FU_FALMER_SQUATS] = {"falmer/animations/idlesquatintro", "falmer/animations/idlesquatloop", "falmer/animations/idlesquatoutro"},
};
/* The markers (IDLM) whose idle a creature's own graph knows (its ENAM: IdleSleep, idleSabreCatLieDownStart, idleLayStart,
 * idleCowFeedingStart, idleSquatStart). The bear in Helgen's cave sleeps at one; here it stood there, awake. */
static const struct { u32 base; u8 use; const char *who; } kBeastSpots[] = {
    {0x0010DE3Au, FU_BEAR_LIES, "/bear/"}, {0x000B70F5u, FU_CAT_LIES, "/sabrecat/"}, {0x000263B2u, FU_CAT_LIES, "/sabrecat/"},
    {0x0010F801u, FU_DOG_LIES, "/canine/"}, {0x00068451u, FU_COW_GRAZES, "/cow/"}, {0x000D6F07u, FU_FALMER_SQUATS, "/falmer/"},
    {0x0402A629u, FU_SEEKER_READS, "/hmdaedra/"}};
/* the furniture with those keywords (isPickaxeFloor, IsTable, isJarlChair ...) */
static const struct { u32 base; u8 use; } kFurnBase[] = {
    {0x000F11F1u, FU_BLESS}, {0x000F9AA1u, FU_BLESS}, {0x000B0105u, FU_TABLE}, {0x000B0104u, FU_TABLE}, {0x000A4ABBu, FU_TABLE},
    {0x000A4ABAu, FU_TABLE}, {0x000C0C2Cu, FU_TABLE}, {0x000C07F2u, FU_TABLE}, {0x000C07F3u, FU_TABLE}, {0x000C84D6u, FU_TABLE},
    {0x000C84D9u, FU_TABLE}, {0x000DFB39u, FU_TABLE}, {0x000F5B9Au, FU_TABLE}, {0x000FF516u, FU_TABLE}, {0x000FF508u, FU_TABLE},
    {0x000FF50Eu, FU_TABLE}, {0x001098A2u, FU_TABLE}, {0x000C07F4u, FU_TABLE}, {0x000C07F5u, FU_TABLE}, {0x000EAA4Cu, FU_WRITE_CHAIR},
    {0x00105829u, FU_WRITE_CHAIR}, {0x000F507Au, FU_BAR}, {0x0006CF36u, FU_COUNTER}, {0x000CAE0Bu, FU_FORGE}, {0x000BBCF1u, FU_FORGE},
    {0x000BF9E1u, FU_FORGE}, {0x000D932Fu, FU_HAMMER}, {0x000C4328u, FU_HAMMER}, {0x00068ADBu, FU_SPIT}, {0x0009C6CEu, FU_SMELT},
    {0x0009C6DFu, FU_MILL}, {0x000F688Du, FU_MEDITATE}, {0x000C4323u, FU_HAMMER_WALL}, {0x0007A37Du, FU_HIDE}, {0x00063F28u, FU_HIDE},
    {0x000E8E4Eu, FU_KNEEL}, {0x000C482Eu, FU_LAY}, {0x000C4EF1u, FU_LEAN_TABLE}, {0x001075FEu, FU_JARL}, {0x0005E511u, FU_JARL},
    {0x000985C2u, FU_JARL}, {0x00107354u, FU_JARL}, {0x00107352u, FU_JARL}, {0x00107351u, FU_JARL}, {0x00107355u, FU_JARL},
    {0x00107353u, FU_JARL}, {0x000B244Bu, FU_JARL}, {0x0010F636u, FU_JARL}, {0x000613A6u, FU_ORE_FLOOR}, {0x000613A7u, FU_ORE_TABLE},
    {0x000F9ACCu, FU_ORE_TABLE}, {0x000E2BC7u, FU_ORE_WALL}, {0x000F11E9u, FU_PRAY}, {0x00070EA1u, FU_LEAN_RAIL},
    {0x000EFC74u, FU_SEARCH_CHEST}, {0x000EFC71u, FU_SEARCH_TABLE}, {0x000C4820u, FU_SHACKLED}, {0x000C4EFDu, FU_CROSS},
    {0x00108D3Cu, FU_CROSS}, {0x000C4827u, FU_LEDGE}, {0x000BFB04u, FU_SOLDIER}, {0x000F9AFFu, FU_SOLDIER}, {0x00105291u, FU_PEEK},
    {0x00105299u, FU_PEEK}, {0x00074EC6u, FU_STOOL}, {0x000D8738u, FU_WOUND1}, {0x000D873Du, FU_WOUND2}, {0x00107EFAu, FU_WOUND2},
    {0x000D873Eu, FU_WOUND3}, {0x000EA33Bu, FU_WRITE},
    /* the DLCs' */
    {0x0300402Au, FU_LAY}, {0x02016862u, FU_LEDGE}, {0x0403A491u, FU_ORE_FLOOR}, {0x0403A492u, FU_ORE_TABLE}, {0x0403C71Au, FU_ORE_TABLE}, {0x0403A493u, FU_ORE_WALL},
    {0x04029EC4u, FU_CHISEL}, {0x0402A6D3u, FU_CHISEL_KNEEL}, {0x0403D2BCu, FU_SORROW}, {0x04034EF5u, FU_STONES}, {0x0403D5DCu, FU_MEDITATE},
    {0x0001A2ADu, FU_ANVIL}, /* the converter takes the anvil for a forge: its keywords name the forge's recipes */
    /* the idle markers (IDLM), by the idles each lists: PatrolIdleMarker, BrowseIdleMarker, SweepIdleMarker ... Those of one who
     * stands with his arms crossed or cleans his sword (idles over the pose he is in) have him stand there. */
    {0x000140BDu, FU_STAND}, {0x00101995u, FU_STAND}, {0x000F9663u, FU_STAND}, {0x00023584u, FU_STAND}, {0x0001C28Eu, FU_STAND},
    {0x000A2BBFu, FU_BROWSE}, {0x0010CC26u, FU_BROWSE}, {0x000D2C2Fu, FU_BROWSE}, {0x000AD7B3u, FU_BROWSE}, {0x00064106u, FU_SWEEP},
    {0x03003F31u, FU_SWEEP}, {0x0004240Bu, FU_WARM}, {0x000E8644u, FU_WARM}, {0x000E8645u, FU_WARM_LOW}, {0x00016C95u, FU_LOOK_FAR},
    {0x00045D85u, FU_LOOK_FAR}, {0x0008F17Bu, FU_HOE}, {0x0007872Bu, FU_BOOK}, {0x00106A6Eu, FU_STUDY}, {0x00104802u, FU_EXAMINE},
    {0x0005EF7Au, FU_PRAY_STAND}, {0x00064704u, FU_PRAY_STAND}, {0x00097539u, FU_DRINK}, {0x000FA6E4u, FU_FEED}, {0x03003F64u, FU_FEED},
    {0x0008B82Cu, FU_FLOWERS}, {0x0008B82Eu, FU_DRUNK}, {0x000F6EDFu, FU_HORN_STORM}, {0x000F6EE0u, FU_HORN_EMPIRE}, {0x00097537u, FU_FLUTE},
    {0x00097536u, FU_LUTE}, {0x00097538u, FU_DRUM}, {0x000B81FAu, FU_WIPE_BROW}, {0x0005E813u, FU_WIPE_BROW}, {0x0006FF16u, FU_ATTENTION},
    {0x00064AF4u, FU_POTIONS}, {0x000F9966u, FU_POTIONS}, {0x000EB5C5u, FU_LEDGER}, {0x000E4871u, FU_POINT}, {0x0010BED8u, FU_NERVOUS},
    {0x000CED9Bu, FU_LOCKPICK}, {0x000173B7u, FU_SELL}, {0x0300D835u, FU_DIRT}, {0x0300D82Du, FU_DOLL}, {0x0006FEFFu, FU_SEARCH_CHEST},
    {0x0006FEFEu, FU_SEARCH_TABLE}, {0x0010082Eu, FU_SEARCH_TABLE}, {0x000D2C2Du, FU_SEARCH_TABLE}, {0x0010CD33u, FU_KNEEL}, {0x000EFC65u, FU_KNEEL},
    {0x00101588u, FU_KNEEL}, {0x000E5955u, FU_WOUND3}, {0x00072A86u, FU_WOUND1}, {0x0006A3E0u, FU_WOUND1}, {0x0008B832u, FU_CHOP}, {0x0002E3FDu, FU_RITUAL},
    {0x000EC25Bu, FU_ASTRID}, {0x000F3A96u, FU_EXTRACTOR},
};
/* Marked high up like a seat, or named like a workbench, and neither: pull chains, webs, the altar of Molag Bal, Boethiah's
 * pillar, Dragonsreach's trap, a bare shelf, the Underforge's fountain, the headsman's block. Nobody idles there by himself. */
static const u32 kFurnNotIdle[] = {0x00109A7Du, 0x00045D99u, 0x000EC970u, 0x00083040u, 0x0001A315u, 0x000D7AFAu, 0x00102010u, 0x0002E8EBu,
                                    0x04039CB9u, 0x0403A641u}; /* (and what floats in the shaft of Tel Mithryn) */
static int furn_not_idle(u32 base) {
    for (u32 i = 0; i < OSK_ARRAY_COUNT(kFurnNotIdle); i++)
        if (kFurnNotIdle[i] == base) return 1;
    return 0;
}
static int furn_own_use(u32 base) {
    for (u32 i = 0; i < OSK_ARRAY_COUNT(kFurnBase); i++)
        if (kFurnBase[i].base == base) return kFurnBase[i].use;
    return -1;
}
/* What one of `skeleton` does at marker `base` (0: at any), -1 = nothing. */
static int beast_use(const char *skeleton, u32 base) {
    for (u32 i = 0; i < OSK_ARRAY_COUNT(kBeastSpots); i++)
        if ((!base || kBeastSpots[i].base == base) && strstr(skeleton, kBeastSpots[i].who)) return kBeastSpots[i].use;
    return -1;
}
int osk_actors_beast_spot(u32 base) {
    for (u32 i = 0; i < OSK_ARRAY_COUNT(kBeastSpots); i++)
        if (kBeastSpots[i].base == base) return 1;
    return 0;
}
static OskActorSpotsFn s_spots;
void osk_actors_set_spots_fn(OskActorSpotsFn fn) { s_spots = fn; }
static int furn_sits(int use) { return use <= FU_SIT_RIGHT || (use >= FU_TABLE && use <= FU_WRITE_CHAIR); } /* on a seat */
static int furn_loops(int c) { return c == FC_LOOP || c >= FC_LOOP2; }

typedef struct FurnClip {
    OskAnimClip clip;
    void *mem;
    f32 dpos[2], dyaw;          /* root motion over the whole clip (model space, +Y forward; yaw about +Z) */
    f32 pelvis_z;               /* pelvis height above the root at t = 0 (loop clips: sitting on the root vs above) */
    u64 key;                    /* source clip key (A1: resolved at init from the pak TOC, loaded on first use) */
    u32 bytes;                  /* owned payload and track remap bytes */
    u8 ok, shared;              /* shared: mem belongs to another set's FurnClip (same shared-folder clip) */
    u8 shared_key;              /* A1: key is the shared-folder path (another set may own the same clip) */
    /* T-P3: async load (the A1 sync read stalled the game thread ~7-10 ms per clip on the HARDWARE memory card) */
    u8 pend_state;              /* FP_* */
    u8 pend_drop;               /* location changed while in flight: free on completion */
    void *pend;                 /* payload being read / read, not bound yet */
    u32 pend_size;
    OskStreamId pend_id;
} FurnClip;
enum { FP_NONE = 0, FP_FLIGHT = 1, FP_READY = 2, FP_FAILED = 3 };

typedef struct AnimSet {
    u64 skel_key;
    int ok;
    OskAnimSkeleton skel;
    OskAnimClip clip[CLIP_COUNT];
    u8 have[CLIP_COUNT];
    f32 walk_speed, run_speed;  /* root-motion ground speed of the walk / run cycle (units/s, scale 1) */
    u8 flying;                  /* T-INTROVIS: OSK_ASET_FLYING */
    u8 set_flags;               /* T-CHARS4: OSK_ASET_* */
    u8 quadruped;               /* 1 = quadruped creature (horse/wolf/bear/deer/etc.) for slope pitching */
    f32 d_walk_speed;           /* T-CHARS4: dragon ground walk (mtforwardground) root speed */
    u8 clip_lender[CLIP_COUNT]; /* 0 for owned payloads, otherwise 1 + the owning set index */
    u64 clip_key[CLIP_COUNT];   /* T-CHARS4: source key of each loaded clip */
    const AnimSetDesc *desc;    /* T-CHARS4 */
    u32 bytes;                  /* T-CHARS4: skeleton + clip payload bytes this set owns */
    u8 lazy, load_state;        /* T-CHARS4: on-demand set (creatures), SL_* */
    u8 pend_n, pend_fail;       /* reads in flight; 1 = a read failed, 2 = could not queue (retry) */
    void *pend[CLIP_COUNT + 1]; /* read buffers (clips, then the skeleton) */
    OskStreamId pend_sid[CLIP_COUNT + 1]; /* stream ids for in-flight clip/skeleton reads */
    u32 pend_size[CLIP_COUNT + 1];
    u64 pend_key[CLIP_COUNT + 1];
    void *src_pend;             /* T-DRAUGRF: async read of a clip's source skeleton (not resident in any set) */
    OskStreamId src_sid;        /* stream id for in-flight source skeleton read */
    u32 src_size;
    u64 src_key;                /* the source being / last read (one attempt per set load) */
    f32 unused_t;               /* seconds without an active actor (on-demand sets unload after 30 s) */
    f32 turn_rate;              /* rad/s used when turning in place */
    f32 turn_clip_rate;         /* rad/s of the turn clip's root yaw (playback speed = turn_rate / turn_clip_rate) */
    void *mem[CLIP_COUNT + 1];
    FurnClip **furn;            /* F5: per use its FC_COUNT clips, NULL until first asked for; NULL altogether when no people's set */
    FurnClip qidle[QIDLE_MAX];  /* T-INTROVIS: quest idles of vehicle riders (cart idles), by key, loaded on first use */
    FurnClip bleed[3];          /* issue #4: bleedout enter / idle / exit of the skeleton (BL_*), read on first use */
    u8 up_keys;
    u8 bleed_keys;              /* 1 = bleed[].key resolved from the set's folder */
    u8 sneak_keys;              /* 1 = sneak[].key resolved */
    FurnClip sneak[SN_COUNT];          /* crouched (human sets): idle / idle with a weapon / walk / run (SN_*), read on first use */
    FurnClip tor_idle;          /* the left arm with a torch */
    FurnClip up[2];             /* getting up from the ground (kUpClips), read when someone falls */
    struct UpPose { f32 up[3], at[2], head; u8 ok; } up_pose[2]; /* their first frame, lying: the pelvis' own upward, where it is, which way the head is */
    FurnClip warn[3];           /* threatening somebody who comes too near (kWarnClips) */
    u8 warn_keys, warn_pct[3], arrive; /* the one of them it comes with when it is summoned, +1 */
    FurnClip mcast[MC_COUNT];   /* casting a spell: the hands' magicbehavior clips (MC_*), read on first use */
    s16 mag_bone[2];            /* NPC L / R MagicNode (else the hand): where a spell leaves */
    u8 mcast_keys;              /* 1 = mcast[].key resolved */
    u8 mag_fam;                 /* MF_*, MF_COUNT: it has no casting clips */
    u8 swim_keys;               /* 1 = swim[].key and swims resolved */
    u8 swims;                   /* index into kSwims + 1, 0 = walks on the bottom */
    FurnClip swim[SW_COUNT];    /* treading, swimming ahead; read on first use */
    struct AtkSet *atk;         /* the clip of every attack (actor_attack.inc.h), NULL until somebody fights */
    struct GaitSet *gait;       /* steps to every side (actor_gait.inc.h), AK_COUNT of them, NULL until somebody takes one */
    FurnClip *ride;             /* a horse under its rider (OSK_RIDE_*, actor_ride.inc.h), NULL until somebody gets on */
    FurnClip *beast;            /* the beast the player is (OSK_BEAST_*, OSK_VLORD_*, actor_beast.inc.h), NULL until then */
    u8 beast_n, beast_kind;     /* how many of them; OskBeastKind */
    s16 saddle_bone;            /* 0 = not looked up, -1 none */
    f32 sneak_speed[2];         /* ground speed of the crouched walk and run (units/s, scale 1) */
    s8 beast_use;               /* what it does at a marker put down for its kind (kBeastSpots), -1 nothing, or people */
    u8 furn_loaded[FU_COUNT];   /* A1: 1 = the use's clips are loaded, 2 = tried and unavailable, 3 = loading (T-P3) */
    s16 chest_bone;
    s16 hand_bone, off_bone;    /* a weapon / a bow in hand */
    u8 armed, arm_built_in;     /* osk_arm_set has a row for it; what it shoots with is a part of its body */
    s16 tail0;                  /* TailBone01, -1: no tail (game/tails.h) */
    s16 com_bone;               /* the body's own: what hangs on it is the body */
    OskShadowRig shadow;
    s16 neck_bone, head_bone;   /* A1: look-at bones (-1 = skeleton without them: body turn only) */
    s16 mouth_bone;             /* dragon mouth origin ("NPC Head MagicNode [Hmag]", fallback "NPC Head"), -1 none */
    u8 mouth_is_head;           /* 1 = mouth_bone fell back to "NPC Head" (needs snout offset) */
    u8 arm_bone[MAX_BONES];     /* from the collar bones down: 1 left, 2 right */
    u8 trunk[MAX_BONES];        /* from the spine up */
    s16 spine_bone;
    u8 look_sub[MAX_BONES];     /* A1+LookIK: 1 = spine2 (not neck), 2 = neck (not head), 3 = head subtree */
    /* FootIK (humanoid skeletons): thigh / calf / foot per side (0 left, 1 right), and per bone which leg subtrees it
     * is in (IK_SUB_* bits << 3 * side); ik_ok = all six found */
    s16 ik_thigh[2], ik_calf[2], ik_foot[2];
    u8 ik_sub[MAX_BONES];
    u8 ik_ok;
    /* Quadruped 4-leg FootIK (FL, FR, RL, RR: upper/lower/foot) & lightweight HandIK (0 left, 1 right: upper/fore/hand) */
    s16 qik_leg[4][3];
    u8 qik_ok;
    s16 hik_arm[2][3];
    u8 hik_ok[2];
    u8 pad_ik2;
    s16 rag_bone[RAG_HIST];     /* the bone of each ragdoll body (osk/ragdoll.h order), -1 none */
    u8 rag_n, rag_res;          /* how many; 1 = looked up */
    OskBodyShape body;          /* the room it takes (body_of; height 0 = not looked up) */
} AnimSet;

/* ------------------------------------------------------------------ skin cache (CPU side of a skinned mesh) */
enum { SKIN_FREE = 0, SKIN_HDR, SKIN_DATA, SKIN_READY, SKIN_FAILED, SKIN_RETRY };

#define JAW_ENTRIES 12 /* FaceGen heads have 2..9: a jaw per head bind, in every palette that holds it */
typedef struct JawEntry {
    u16 entry;                /* palette entry */
    f32 a, y, z;              /* BigAah angle about x, hinge (y, z) in that bone's mesh space */
} JawEntry;
typedef struct SkinSlot {
    u64 key;
    u8 set;
    u8 state;
    u16 submesh_count;
    OskStreamId sid;          /* in-flight stream request id (header or skin data) */
    u32 refs;
    u32 entries;              /* palette_index_count */
    u32 skin_off, skin_size;
    OskMeshHeader hdr;        /* header read target */
    u8 *raw;                  /* skin section read target (freed once parsed) */
    OskSkinSubmesh *subs;     /* [submesh_count] */
    u16 *entry_skel;          /* [entries] skeleton bone per palette entry */
    OskAnimMat34 *entry_inv;  /* [entries] inverse bind per palette entry */
    u32 unmapped;             /* mesh bones whose name is not in the skeleton (bound to root) */
    s16 harness_l, harness_r; /* palette entry indices of HarnessLeftBone / HarnessRightBone (-1 = none) */
    u8 jaw_n;                 /* issue 4: palette entries of jaw bones (osk/skin.h "Jaw bones"), skinned as the head */
    JawEntry *jaw;            /* [JAW_ENTRIES] (heap) when jaw_n */
    u64 head_mask;            /* submeshes that go with a severed head (head, hair, ears, helmet; bit = submesh) */
    u8 head_res;              /* 1 = head_mask worked out */
} SkinSlot;

/* ------------------------------------------------------------------ actors */
#define WALL_FAR 2500.f /* nobody sees farther off whether a shoulder goes through a post */
enum { MODE_IDLE = 0, MODE_WALK = 1, MODE_FACE = 2, MODE_TRAVEL = 3, MODE_TURN = 4 };
enum { TRAVEL_NONE = 0, TRAVEL_HOME, TRAVEL_DOOR, TRAVEL_VANISH };

enum { SB_SEAT = 0, SB_MARKER, SB_WORK, SB_WANDER, SB_COUNT }; /* what one does who is about a place */
/* Per-encounter locomotion only. No save data or quest state. */
typedef struct Doorway {
    f32 start[2], target[3], age, next_test, away, walk, goal;
    u8 phase;
} Doorway;

typedef struct Actor {
    u32 ref_id, npc_id;
    u8 skin_tint[4], hair_tint[4]; /* T-CHARS: OskDrawItem.actor_tint for SKIN / HAIR class submeshes ([3] = 0 none) */
    u8 active, set, mode, on_terrain;
    u8 visible, anim_due, model_valid, mesh_count;
    f32 whole_t;                   /* how long he has waited for his meshes, < 0: they all came, he is drawn (WHOLE_WAIT) */
    u8 shadow_near, draw_culled;   /* within directional shadow box; draw-culled (room/occ/far-px) without altering AI visible */
    u8 travel, after_turn, attach_count, speed_class;
    s16 sim;                       /* index into G.sims (scheduled actors), -1 none */
    s16 entry;                     /* active schedule entry */
    u32 round;                     /* the marker of his patrol he is at or goes to (0: not asked yet, ROUND_NONE: he has none) */
    f32 round_h, round_stay;       /* ... which way he looks there, how long he still stands */
    u8 sb_w[SB_COUNT], sb_turn, sb_wait;    /* about a place: how much each kind of thing draws him (sandbox_did) */
    u32 sb_last;                   /* ... and what he was at last */
    f32 pos[3], home[3], heading, scale, radius;
    f32 target[2], timer, walk_w, dist;
    f32 run_w, turn_w, turn_dir, phase, t_turn, speed;
    f32 home_radius, hidden_t, blocked_t, sched_t;
    f32 fresh_t;                   /* just here with the place itself, or from afar: he is where he belongs, no way to walk first (issue #175) */
    u8 fresh_tried;
    u8 fresh_wait;                 /* ... how often he found his seat's clips not read yet: the time stands still until they are */
    u8 fresh_stood;                /* ... and a save, his last visit or a quest says where he stood: only a seat right there */
    u8 fresh_way;                  /* ... or he is on his way somewhere, through a door before the player: he goes on with it (way_on). 2: way asked for */
    f32 way_gone;                  /* ... and has come so many units of it by now */
    u8 perch;                      /* how long he has been on something no way leads down from (off_perch) */
    f32 fall_v;                    /* drops to the ground at this speed (settle), 0 = stands */
    f32 hover;                     /* T-CHARS4: height kept above the ground (OSK_ASET_FLOAT / SWIM sets), 0 = on it */
    f32 t_idle, t_walk;
    u32 rng;
    u32 last_anim_frame;
    u8 combat, combat_dead, combat_hit_fired, pad_c; /* G1: combat command / death / attack hit event fired */
    f32 combat_t;                  /* G1: time in the current combat clip */
    f32 combat_target[3], combat_reach; /* G1: hostile target (player) + melee reach, reach 0 = none */
    f32 kb_vel[2], kb_t, kb_len;   /* M1: knockback slide (units/s), time left, total time */
    f32 combat_cool;               /* G1: seconds until the next attack */
    /* the weapon: what it is (AK_*), its attachment, in hand, being drawn (1) / in hand (2) / being put away (3) */
    u8 arm_kind, arm_out, arm_st, atk_clip, combat_soft, q_drawn, arm_dropped;
    u8 claws;                   /* it has no weapon and is out to fight */
    u8 shield;                  /* it has one to block with */
    u8 shield_up;               /* ... of its inventory (attachment shield_att - 1): on the arm, only while it fights */
    u8 shield_att;              /* 0: an outfit's, always worn */
    f32 shield_rest;            /* seconds since the last fight */
    u8 fists;                   /* a brawl: whatever it carries stays put away (osk_actors_fists) */
    u8 by_hand;                 /* has something to shoot with, and strikes: its target is near (osk_actors_by_hand) */
    s8 arm_att;
    u32 arm_scb; /* issue 4: the armed attachment's scabbard submeshes (osk_scabbard_mask), left on the sheath when drawn */
    u8 shod;                       /* something on the feet */
    u8 dressed;                    /* by the game: G.persons */
    u8 rearmed;                    /* what it holds now is in G.persons' held, dressed or not (osk_actors_rearm) */
    u8 arm_next_n, arm_waits;      /* what it takes up instead (nothing, maybe) once its weapon is away, if that waits */
    u32 arm_next[OSK_ACTOR_HELD][4];
    u32 hangs[OSK_ACTOR_HELD];     /* the forms of what it holds or has at its side, whatever it ought to (osk_actors_hangs) */
    u32 race, weapon;              /* RACE; the weapon carried (WEAP) */
    const OskAnimClip *ev_clip;    /* the clip whose events were last given out, and up to where */
    f32 ev_t, hit_at;              /* ... the moment in the attack at which it lands (the next of its blows) */
    f32 atk_pace, atk_side;        /* how fast the attack runs; degrees off its front it is aimed at */
    u8 arrives;                  /* warn_clip is the one it steps out of its portal with */
    u8 leaves;                   /* a conjured one goes: dead to everybody, but it stands while it fades */
    u8 warn_want, warn_clip;      /* a clip to threaten with (index into S->warn + 1): wanted, playing (as an attack that strikes nobody) */
    u8 atk_row, atk_n;             /* the attack it makes (row of S->atk + 1, 0 the plain one); how many it has made */
    f32 bash_cool;                 /* time until this fighter can commit to another bash */
    f32 fight_think, atk_since;    /* seconds until it thinks again of striking, guarding, bashing; since its last blow */
    f32 guard_w, guard_hit;        /* its guard's pose; seconds since a blow landed on it, 0 none */
    OskActorFoe foe;               /* what it sees of whom it fights */
    f32 arm_t, arm_w, arm_it, arm_rest;
    u32 door_ref;                  /* TRAVEL_DOOR: door to go through */
    OskSchedLoc door_next;
    f32 door_exit[3], door_heading;
    OskResMesh res[MAX_MESHES];
    s16 skin[MAX_MESHES];
    OskAnimMat34 *pal[MAX_MESHES]; /* this frame's palettes (frame memory), NULL = not drawn */
    OskBodyClip clip[MAX_MESHES];  /* what scripts make each of them do */
    u32 mesh_slots[MAX_MESHES], mesh_arma[MAX_MESHES];
    u16 mesh_off, mesh_bare;       /* bits: covered or taken off again; throwing no shadow as it is now */
    u8 body_first;                 /* the first mesh a script put on it (0 = none) */
    OskAnimMat34 *model;           /* MAX_BONES persistent model matrices */
    OskAnimMat34 *pal_cache;       /* ACTOR_PAL_CACHE_CAP cached skin matrices (copied into frame pal[] when pose unchanged) */
    u32 model_seq, pal_cache_seq;
    f32 pal_cache_jaw;
    u16 pal_cache_off[MAX_MESHES];
    u16 pal_cache_cnt[MAX_MESHES];
    s16 pal_cache_skin[MAX_MESHES];
    u16 pal_cache_used;
    OskResMesh att_res[MAX_ATTACH];
    u16 att_bone[MAX_ATTACH];
    u8 att_role[MAX_ATTACH];       /* AT_* */
    u8 staff_out;                  /* its staff is in its hand ... */
    f32 staff_rest;                /* ... and since when it has had no use for it */
    f32 staff_w;                   /* 0..1: how far its pose with it is in */
    u32 torch;                     /* the torch it wants lit (LIGH), 0 = none; it shows while the hand is free (torch_out) */
    u8 torch_out;
    f32 torch_t, torch_w;          /* until it looks at the light again; how far the arm is up with it */
    const OskBowSkin *bow;         /* its bow, bending (game/bow_rig.h), and that one's mesh */
    OskResMesh bow_res;
    u32 covered;                   /* biped slots of what he wears: hides hair and ears (osk_head_part_hidden) ... */
    u8 head_first, head_end;       /* ... of these meshes: his head's */
    u8 female;
    /* AnimObjects: what the clip playing has him hold ('AOBJ'); prop_on: which are in hand at this moment of it */
    u64 prop_clip;
    OskResMesh prop_res[OSK_ANIM_PROPS_MAX];
    OskClipProp prop[OSK_ANIM_PROPS_MAX];
    u16 prop_bone[OSK_ANIM_PROPS_MAX];
    u8 prop_n, prop_on;
    /* F5: navmesh path */
    u32 nav_ticket;                /* pending path request, 0 none */
    u8 path_n, path_i, path_wait, furn_state;
    f32 path[PATH_MAX_PTS][3];
    f32 goal[3];                   /* final destination of the current move */
    f32 path_t;                    /* time waiting for the path */
    /* melee chase around obstacles: a navmesh detour, used when the straight run at the target is blocked */
    u32 cnav_ticket;               /* pending detour request, 0 none */
    u8 cpath_n, cpath_i;
    f32 cpath[CPATH_MAX][3];
    f32 cpath_age, cpath_retry;    /* seconds the detour has been followed; cooldown before asking again */
    f32 cpath_to[3];               /* where the target was when it asked */
    f32 step_from[2];          /* upper support if the route closes mid-stride */
    f32 step_out[2];           /* remaining travel to clear a verified low lip */
    f32 drop_z, drop_v;            /* jumping down a ledge: the ground below, how fast it falls (0 not) */
    f32 chase_at[2], chase_near, chase_idle, chase_blind, chase_blinds; /* the waypoint it heads for, the nearest it came to that, how long since; so long straight on instead, and next time */
    Doorway doorway;
    f32 stall_age, stall_x, stall_y;
    f32 local_way[3], local_goal[3], local_t, local_retry; /* temporary grounded detour */
    u8 rock_pending;
    f32 chase_side_retry;          /* delay before retrying four failed sidesteps */
    f32 chase_look, chase_stuck;   /* until the straight run is looked at again; how long a chase has not moved */
    f32 chase_hold;                /* no way there: it stands this long before it tries again */
    u8 chase_lost;                 /* the last time it asked there was no way */
    u8 chase_no_doors;             /* it cannot open doors (found out at one) */
    u8 chase_direct, chase_wall;   /* the straight run was clear then; in reach, but something solid between */
    /* F5: furniture use */
    u8 furn_use, furn_marker, furn_kind, pending_apply;
    u8 proc;                       /* procedure class of the active package (0 none) */
    s16 furn_res;                  /* reservation slot, -1 none */
    u32 furn_ref;
    f32 furn_pos[3], furn_heading; /* marker */
    f32 furn_from[3], furn_from_h; /* enter start / exit end pose */
    f32 furn_t, furn_timer, furn_w;
    u8 furn_clip;                  /* FC_* playing */
    u8 q_place;                    /* OskActorRefState.place applied */
    u8 q_moved;                    /* Q3: quest MoveTo position applied (q_pos) */
    u8 q_glides;                   /* OskActorRefState.glides */
    f32 q_pos[3];
    /* T-QUEST: quest AI package directive (osk_actors_set_directive): overrides the schedule while set */
    u8 q_dir, q_speed, q_furn, pad_q;
    f32 q_goal[3], q_radius, q_req[3], q_heading;
    u8 born; /* 1 alive, 2 his record has him dead; 0 not looked up */
    f32 q_floor_of[3], q_floor; u32 q_floor_at; int q_floor_ok; /* the floor at that goal, when it was looked for (G.frame) */
    u8 q_tries; /* T-QUEST2: walks started towards the same goal without getting there */
    s8 qi_slot;               /* T-INTROVIS: S->qidle index playing (riding a cart), -1 none */
    u32 q_seat; f32 q_seat_t; /* the furniture his package names, and until he tries it again */
    u8 q_may;     /* the directive has him about a place */
    u8 may;       /* OSK_AMAY_*: what his package lets him do about the place */
    u8 q_still, q_unarmed, q_faces, q_exact, q_tied, q_halt, q_sat, q_rests; /* q_halt: told to stop on the way: where he came to a stand will do */
    s8 tied_slot;          /* the bound hands' clip, -1 */
    f32 turn_v;            /* how fast he is turning (rad/s, + = to his right) */
    u8 q_once, q_loop, q_afoot; /* directive idle clip: one time; goes round; on his feet, not in a vehicle */
    f32 q_t;                  /* ... how far it is */
    f32 q_ease[4], q_ease_t, q_ease_s;  /* stepping into its place: what is left of the way there (x y z, heading), of so many seconds */
    u64 q_idle;               /* T-INTROVIS: directive idle clip key */
    u64 q_idle_next;          /* the one after it (loaded ahead) */
    /* issue #4: bleedout (osk_actors_set_bleedout): down on a knee until it ends, then up again */
    u8 bl_on, bl_st;          /* wanted; BS_* */
    u8 q_sneak, pk_sneak;     /* told to sneak: by the quest's package (or a script), by the schedule's */
    f32 swim_ph;              /* where in the stroke he was in the frame before (0..1) */
    f32 swim_w;               /* weight of the swimming pose over the others */
    f32 sneak_w;              /* how far down he is: weight of the crouched pose and gait over the upright one */
    f32 wblood_at;            /* issue #4: G.clock when its weapon last drew blood (osk_actors_weapon_blood); 0 = clean */
    u8 wblood_seen;           /* its blood was drawn (logged once) */
    f32 bl_t, bl_w;           /* time in the state; weight of the bleedout pose over everything else */
    /* one animation runs into the next (fade_into) */
    u32 fade_of;              /* which one it is in */
    f32 fade_at, fade_seen;   /* how far that was; when it was last posed (G.clock) */
    f32 fade_w[12];           /* where it stood then (actor_world) */
    u8 fade;                  /* 1 + its place in G.fades */
    f32 q_anchor[3], q_anchor_rot[3], qi_t;
    f32 bound[4];                  /* the last pose's bounding sphere, actor space (w = 0: none yet) */
    f32 box[3];                    /* half its box about the same centre */
    f32 qi_body[3];                /* T-INTROVIS: pelvis of the cart idle in the vehicle frame (visibility centre) */
    /* A1 */
    f32 cap_top, cap_rad;          /* body capsule from the last pose (model space, unscaled; 0 = no pose yet) */
    u8 talking, collapse, talk_mode;
    u8 rag, rag_slot;              /* RAG_*; 1 + its place in G.rags while it falls */
    u8 beheaded;                   /* (until it is loaded again) */
    u8 decap_fx;                   /* issue #4: the neck's blood spray was raised ("BloodDecap" actor event) */
    u8 rag_placed;                 /* dead when it got here: lies there before it is seen */
    u8 rag_left;                   /* ... as it was left, nothing to settle */
    u8 hist_ok, sever;             /* rag_hist holds a pose; 1 + its G.sever slot (its head is off and loose) */
    u8 sever_tried, pad_sv;
    f32 (*rag_hist)[12];           /* [RAG_HIST] the ragdoll bodies' bones one pose before the last (model space) */
    f32 hist_w[12], model_w[12];   /* the actor's world at that pose / at the last pose */
    f32 hist_t, model_t;           /* G.clock of those poses */
    f32 kill_v[3];                   /* the speed the last blow gives the whole body should it die of it */
    f32 blow_at[3], blow[3], blow_t; /* the last blow it took (osk_actors_blow: world point, kg units/s, G.clock) */
    f32 rag_wait;                  /* how long it has been waiting for that */
    f32 look_yaw, look_w;          /* head turn: target yaw relative to the body (rad), blend weight */
    f32 look_cur;                  /* smoothed head yaw */
    f32 jaw;                       /* issue 4: mouth opening 0..1 (osk_actors_set_speech) */
    /* T-CHARS3 head tracking: pitch, the chosen target, the player-attention timer, a scene line being spoken */
    f32 look_body, look_base[2];   /* riders: where the clip has the chest (yaw) and the head (yaw, pitch), model space */
    f32 look_pitch, look_pcur;     /* target / smoothed pitch (rad, + = up) */
    f32 look_attn_t, speak_t;      /* attention phase time left; scene line seconds left */
    u32 look_ref, speak_to;        /* current look target ref (0x14 = player) / whom a scene line is addressed to */
    u8 look_attn, pad_lk[3];       /* 1 = paying attention to the player in this phase */
    f32 ground_t;                  /* not grounded at spawn: re-probe the ground (static collision streams in later) */
    /* T-CHARS3: sun visibility (exteriors): 1 = in the sun, 0 = something solid between the actor and the sun. Skyrim's
     * shadow maps darken a character under a roof / awning / in a wall's shade as a whole; without shadow maps every
     * upward-facing part (neck base, collar, shoulders) stayed sunlit while the vertical face, facing away from a high
     * sun, took ambient only: the dark-face / bright-neck seam. Probed with collision rays (head + chest), eased. */
    f32 sun_vis, sun_target;
    u8 sun_probe_n, sun_hits, sun_was_vis, pad_c3;
    /* T-CHARS4: dragon fight (OSK_ASET_DRAGON sets, dragon_behave) */
    u8 dstate, d_sub, d_on, d_loop;   /* DS_*, sub-phase (breath: 0 inhale, 1 exhale), overlay on, overlay loops */
    s8 d_clip, d_laps, pad_d[2];      /* overlay clip (CLIP_*), circle laps */
    f32 d_t, d_clip_t, d_clip_w;      /* time in state, overlay clip time, overlay weight */
    u8 q_fly, fly_init, q_fights; f32 q_fly_t, fly_at[3], fly_v[3], lean[2]; /* quest flight: mode, last goal, smoothed vel, pitch & bank */
    u8 q_perch, q_act, q_act_n, q_act_fire, d_fire, act_seen, perched, act_phase; /* quest flight: perch, what to do there (OskActorDirective); on the perch */
    u8 q_act_aim, d_aim; f32 q_act_at[3], d_aim_at[3]; /* issue #4: where the shout goes (its ShoutTarget), for this shout */
    f32 d_beat, q_retry_t;
    f32 d_ang, d_lap, d_cool, d_bcool, d_tick, d_vz, d_z0, d_down, d_gt, d_ground_dur; /* d_down: since it comes down to land, s; d_gt / d_ground_dur: ground stay */
    f32 d_ahead[5];      /* on the wing: how far off something built is, from one wing's end to the other's (0 = nothing) */
    f32 d_off[2];        /* on the wing: how fast it keeps off what is built beside it */
    f32 d_rend;          /* T-QUEST6: Dragonrend: seconds it stays on the ground */
    f32 d_roar;          /* issue #4: seconds to its next roar in flight */
    u8 d_rend_req;       /* T-QUEST6: Dragonrend hit: land now (handled in dragon_behave, which has the collision) */
    u8 q_down;           /* its package has it fight from where it stands (OskActorDirective.stays_down) */
    u8 d_nofly;          /* Actor.SetAllowFlying(false): it lands and stays on the ground (MQ301 Odahviing at the trap) */
    f32 d_home[3], d_land[3];         /* patrol centre; landing point */
    /* FootIK: picked this frame (nearest visible humanoids), each foot's ground offset from the feet plane (model units,
     * eased), damped pelvis offset, ease-out frame counter, and the ground normal under each foot (model space) */
    u8 ik_sel, ik_ease_out, pad_ik[2];
    f32 ik_dz[2], ik_pelvis_dz, ik_n[2][3];
    /* NPC combat AI (osk_actors_set_combat_style & co.): style, vitals the combat module reported, decisions */
    OskCombatStyle cs;
    u8 cs_set, blocking, tactic, searching, search_there, fol_owned, nspell, potions, cs_said;
    f32 hp_lost;                   /* 1 - health fraction (0 = unhurt: the zeroed default) */
    f32 mp, mp_max;
    f32 block_t, block_cool, tac_t, tac_cool, strafe_dir, heal_cool, cast_cool, cast_t, search_t;
    f32 search_pos[3];
    u32 cast_form;
    u32 attack_form;               /* the attack spell it cast last */
    f32 mc_t, mc_rel, mc_end;      /* casting: seconds into it, when the charge (or the pre clip) ends, when it is over */
    u8 mc_on, mc_self;             /* the clips play (human sets); a self spell (MRh_Self*) rather than an aimed one */
    OskActorSpell spell[OSK_ACTOR_SPELLS];
    /* appended: the cast's way (MCS_*), hand (0 left 1 right), fired (the SpellFire event passed), held (a stream or ward
     * runs from mc_rel to mc_stop); restrict: seconds until a kind may be cast again; threat: a spell comes at it */
    u8 mc_style, mc_hand, mc_fired, mc_kind, mc_flags, magic_threat, pad_mc[2];
    f32 mc_fire, mc_stop, magic_think, heal_from, threat_t; /* heal_from: health when a held heal began */
    u8 has_armor, pad_ha[3];
    f32 keep_max;               /* a caster stops closing in this near its target (osk_actors_set_combat_keep), 0 none */
    f32 keep_min;               /* and walks away when nearer than this, 0 never */
    f32 keep_cornered;          /* seconds it does not try to walk away again (it could not) */
    u8 flees;                   /* osk_actors_set_combat_flee */
    u8 hides;                   /* and it has got away: crouched where the foe does not see it (flee_hides) */
    f32 speed_k;                /* actor value SpeedMult / 100, 0 = 1: osk_actors_set_speed_mult */
    f32 back_dir;               /* the heading it walks away along (kept while it can), 0 none yet */
    f32 flee_x, flee_y, flee_wait; /* net progress while following an escape route */
    f32 flee_goal[3], flee_round; /* who flees and cannot go straight on: seconds it still goes round to there (flee_round) */
    u8 flee_tries;              /* goals tried from here */
    f32 restrict_t[OSK_ASPELL_KINDS];
    u32 mc_frame;                  /* G.frame cs_tactics last ran the cast: a cast it no longer runs ends */
    u8 km_on, swimming; /* km_on: half of a finishing move (OskActorDirective.pair) */
    /* dragon additions: crash landing once, perch in use */
    u8 d_crashed, d_perch, d_wing_n, pad_dr;
    f32 d_skid_t;
    /* lip sync: 16-phoneme viseme + TRDT emotion + procedural blink + speech head-gesture driver */
    f32 lip_jaw, lip_t;
    f32 lip_target[OSK_LIP_PHONEMES];
    OskFacialPose facial;
    u8 emo_kind;
    f32 emo_strength, emo_t, blink_t, gesture_phase;
    /* Extended combat AI state (disarm, target cues, torch, summon/cloak, power attack) */
    u8 target_staggered, target_blocking, target_in_water;
    u8 disarmed, has_dropped_weapon;
    u8 has_summon, has_cloak, yielding;
    u8 arm_was;                 /* its arm_kind before it was disarmed */
    f32 lies_t, disarm_t;       /* how long ago its weapon was seen on the ground (counts down); since it was disarmed */
    u32 dropped_weapon_form, backup_weapon;
    f32 dropped_pos[3];
    /* Quadruped 4-leg FootIK offsets & lightweight HandIK targets */
    f32 qik_dz[4];
    u8 hand_ik_on[2], knocked_down, pad_hik;
    f32 hand_ik_pos[2][3], hand_ik_w[2];
    /* Powered ragdoll: hit flinch (bEnableHavokHit) & living knockdown + get-up blend (hkbGetUpModifier) */
    OskRagFlinch flinch;
    OskRagGetUp getup;
    f32 kd_delay, kd_hold;      /* lies this long once still; at least this long altogether (paralysis) */
    f32 up_t;                   /* getting up: how far into S->up[up_clip - 1] */
    f32 back_t;                 /* gives ground for so long yet */
    u8 up_clip, gait_on, gait_was, gait_arm; /* gait_on: steps to this side now (gait_way), its eyes on its target */
    /* actors_separate: seconds he still counts as touching someone, held up by them on his way, and let through */
    f32 sep_touch, sep_held, sep_ghost;

} Actor;
static int bare(const Actor *a) { return a->fists || (a->q_dir && a->q_unarmed); } /* no weapon in hand, nor drawn */

enum { RAG_NONE = 0, RAG_FALLS, RAG_LANDED, RAG_LIES }; /* the dead: limp, just come to rest, at rest (the bones stay) */
enum { FS_NONE = 0, FS_GOTO, FS_ALIGN, FS_ENTER, FS_LOOP, FS_EXIT };

typedef struct Reserve { u32 furn_ref; u8 marker; u32 actor_ref; } Reserve;

typedef struct JobBatch {
    u32 first, count;        /* T-CPU60: range of G.anim_list (slots with animation / palette work), not of slots */
    OskAnimPose *pa, *pb;
    u64 us;
    u32 animated, bones;
} JobBatch;

typedef struct Remember { u32 ref, world, cell; f32 pos[3], heading; u8 stood, place; } Remember; /* world, cell: 0 0 not known (older saves); stood: as OSK_SIM_F_STOOD */

static struct {
    int ok;
    OskActorConfig cfg;
    void *body; /* 'BODY' */
    void *askn; /* 'ASKN' */
    u32 askn_size;
    u32 body_size;
    OskActorPersonFn person_fn;
    void *person_user;
    OskActorBodyFn body_fn;
    OskActorRespawnFn respawn_fn;
    OskActorAliveFn alive_fn;
    void *respawn_user;
    void *body_user;
    OskActorPerson *persons;       /* [max_actors] who the ones with `dressed` are */
    void *achr, *npca, *actc, *actc_int, *pack, *asch, *ador, *atta, *aobj;
    u32 achr_size, npca_size, actc_size, actc_int_size, pack_size, asch_size, ador_size, atta_size, aobj_size;
    u32 player_level;              /* synced from app_skills() */
    u32 actc_world;                /* world the loaded 'actc' belongs to */
    OskSchedTables sched;
    OskSimActor *sims;             /* one per 'ASCH' row, same order (sorted by ACHR id) */
    u32 sim_count, sim_cursor, wake_cursor;
    OskSchedBatchState sched_batch;
    f32 last_player_pos[3];
    OskSchedLoc loc;               /* current location */
    int loc_forced, time_forced;
    int sun_probe_on;              /* T-CHARS3: actor sun visibility rays (default on) */
    f32 hour, last_eval_hour;
    u32 day;
    int dow;
    const OskFrameView *view;      /* this update's view (visibility probe for the low simulation) */
    OskActorEventFn event_fn;
    void *event_user;
    OskActorAttackFn attack_fn;    /* G1 */
    OskActorPickFn pick_fn;
    void *pick_user;
    void *attack_user;
    OskActorDoorFn door_fn;
    void *door_user;
    OskActorDragonFn dragon_fn;    /* T-CHARS4 */
    void *dragon_user;
    OskActorDragonLandFn dragon_land_fn; /* its forced landing marker */
    void *dragon_land_user;
    u32 force_enable[8];           /* T-CHARS4 debug: OSK_ACTOR_ENABLE=ref,ref (hex): spawn initially-disabled refs */
    u32 force_enable_n;
    OskActorRefStateFn ref_fn;     /* Q3: quest reference state */
    int (*held_fn)(void *user, u32 ref); /* a quest keeps him here */
    void (*went_on_fn)(void *user, u32 ref); /* somebody a quest had put somewhere has gone on with his day */
    void *went_on_user;
    void *held_user;
    void *ref_user;
    u32 dead_refs[DEAD_MAX];       /* G1: actors killed (respawn dead, stay on the ground); ring, oldest dropped */
    f32 dead_hours[DEAD_MAX];      /* cumulative game hours when dead_refs[k] was killed */
    u8 dead_flags[DEAD_MAX];    /* bit 0: unique (never respawns), bit 1: cleared cell (720h vs 240h) */
    u32 dead_next;
    u16 dead_hash[DEAD_HASH];      /* 1 + index into dead_refs, 0 empty */
    f32 game_hours;                /* cumulative game hours via osk_actors_set_game_hours() */
    u8 has_game_hours;
    Remember remember[REMEMBER];
    u32 remember_next;       /* the next slot to write: the oldest one */
    AnimSet sets[MAX_SETS];
    SetRead set_reads[MAX_SETS][CLIP_COUNT + 2]; /* T-CHARS4: stream callback users (+1: T-DRAUGRF clip source skeleton) */
    u32 set_count;
    SkinSlot skins[SKIN_SLOTS];
    void *heap_mem;
    OskHeap *heap;
    Actor actors[MAX_ACTORS];
    u32 actor_refs[MAX_ACTORS]; /* compact active ref_ids (0 = inactive): keeps find_actor/is_spawned in 4 L1 lines */
    OskAnimMat34 *model_mem;
    OskAnimMat34 *pal_cache_mem;   /* ACTOR_PAL_CACHE_CAP per actor slot */
    void *rag_data;                /* osk/ragdoll.h */
    void *rag_poses;               /* the same: how the placed dead lie */
    OskRagdoll *rags;              /* [MAX_RAGS] */
    u8 rag_used[MAX_RAGS];
    u8 curtain;                    /* a loading screen hides everything */
    f32 (*rag_hist_mem)[12];       /* RAG_HIST per actor slot */
    u32 (*killer_fn)(u32 victim);  /* who killed it (quest kills), for the blow */
    struct Sever {                 /* a severed head: the head's meshes drawn rigidly where its physics ball is */
        u32 ref, phys;
        u8 used, neck_m, gore_m, pad; /* 1 + mesh index of the neck stump / the head's gore cap (0 none) */
        f32 t;                     /* seconds since the cut */
        f32 W0[12], P0inv[12], P[12]; /* the actor's world and the ball's at the cut; the ball's now */
        OskAnimMat34 *model0;      /* MAX_BONES: the pose at the cut */
    } sever[SEVER_MAX];
    OskAnimMat34 *sever_mem;
    const OskCollisionWorld *col;  /* this update's */
    f32 dt, clock;
    struct Fade *fades;            /* FADES of them (fade_into) */
    u8 fade_used[FADES];
    OskAnimPose *poses;
    JobBatch batches[MAX_JOBS];
    u16 *anim_list;          /* T-CPU60: this frame's slots with work, split evenly over the batches */
    u32 frame, arrived, jumped;    /* arrived: the frame the player came to this place; jumped: the hour went on at once */
    u64 forget[CLIP_FORGET];
    OskActorStats stats;
    size_t tracked;
    int nav_ok;                    /* F5: osk_nav initialised */
    Reserve reserve[MAX_RESERVE];
    /* A1 */
    struct { u32 ref, target; f32 pos[3]; u8 off, has_target, has_pos, pad; } look_ovr[32]; /* T-CHARS3 scripts */
    u32 look_ovr_n;
    struct { u32 ref, target; u8 face, pad[3]; } scene_look[128]; /* scene headtracking (SCEN action HTID), per frame */
    u32 scene_look_n;
    f32 scene_player[3]; /* the player's position this frame (Face Target at the player) */
    u32 talk_ref;                  /* actor in dialogue */
    f32 talk_listener[3];
    u32 *armor_map;                /* sorted pairs {ARMA form, ARMO rating bits} (osk_actors_armor) */
    u32 armor_count;
    u32 furn_loads;                /* furniture uses loaded this update (budget 1) */
    f32 furn_trim_t, furn_idle_t[FU_COUNT]; /* since anybody was at it (furn_trim) */
    int furn_waits;                /* the last furn_pick passed something over whose clips are on their way */
    OskAnimMat34 *scratch_model;   /* MAX_BONES matrices for clip measurements outside the actor pool */
} G;

/* ------------------------------------------------------------------ helpers */
static u64 rtab(u32 fourcc) { return osk_synth_key(OSK_ASSET_RECORDS, OSK_REC_KIND_TABLE, fourcc, 0); }

static void *load_payload(u64 key, u32 *size_out) {
    OskPak *pak = NULL;
    const OskPakEntry *e = osk_assets_find(key, &pak);
    if (!e) return NULL;
    void *p = malloc(e->size + 16);
    if (!p) return NULL;
    if (osk_pak_read_sync(pak, e, 0, p, e->size) != (s64)e->size || (e->type == OSK_ASSET_RECORDS && e->size >= 4u && *(const u32 *)p == OSK_RECORDS_MAGIC && !osk_rec_table_check(p, e->size))) { free(p); return NULL; }
    G.tracked += e->size;
    if (size_out) *size_out = e->size;
    return p;
}

static u32 rng_next(u32 *s) {
    u32 x = *s;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    *s = x ? x : 0x9E3779B9u;
    return *s;
}
static f32 rng_f(u32 *s) { return (f32)(rng_next(s) >> 8) * (1.0f / 16777216.0f); }

static f32 wrap_pi(f32 a) {
    while (a > 3.14159265f) a -= 6.28318531f;
    while (a < -3.14159265f) a += 6.28318531f;
    return a;
}

static int s_shadow_want = 1;
void osk_actors_set_shadow_want(int want) { s_shadow_want = want != 0; }

/* actors scripts made (PlaceActorAtMe): placements of their own */
#define MAX_DYNAMIC 32
static struct { u32 ref, own; OskRecActorRef row; } g_dyn[MAX_DYNAMIC]; /* own: its NPC_, when it only borrows the look of row.npc */
static u32 g_ndyn;
static void props_drop(Actor *a);
static int riding_clip(const Actor *a) { return a->q_dir == 2 && a->qi_slot >= 0 && !a->q_once; }
/* in a vehicle's seat: it carries him, and has no shadow for his to go with */
static int in_vehicle(const Actor *a) { return riding_clip(a) && !a->q_afoot; }
static int steps_in(const Actor *a) { return a->q_once || a->q_afoot; }
static const OskRecActorRef *achr_row(u32 id) {
    for (u32 i = 0; i < g_ndyn && id >> 24 == 0xFF; i++)
        if (g_dyn[i].ref == id) return &g_dyn[i].row;
    return G.achr ? (const OskRecActorRef *)osk_rec_find(G.achr, id) : NULL;
}
static const OskRecNpcLook *look_row(u32 id) { return G.npca ? (const OskRecNpcLook *)osk_rec_find(G.npca, id) : NULL; }
const OskRecNpcLook *osk_actors_npc_look(u32 npc) { return look_row(npc); }
const OskRecNpcLook *osk_actors_body(u32 npc) { return G.body ? (const OskRecNpcLook *)osk_rec_find(G.body, npc) : NULL; }
/* (one nobody placed as he is may still have a body: a spriggan matron, from the lists that pick her) */
static const OskRecNpcLook *look_or_body(u32 npc) { const OskRecNpcLook *L = look_row(npc); return L ? L : osk_actors_body(npc); }
/* L's own meshes, in whichever table it stands */
static const u32 *look_meshes(const OskRecNpcLook *L) {
    const u8 *b = (const u8 *)G.body, *at = (const u8 *)L;
    return osk_rec_list(b && at >= b && at < b + G.body_size ? G.body : G.npca, L->meshes, 4);
}
int osk_actors_race_skin(u32 race, OskRecRaceSkin *out) {
    const void *r = G.askn && ((const OskRecTableHeader *)G.askn)->row_size >= sizeof *out ? osk_rec_find(G.askn, race) : NULL;
    if (r) memcpy(out, r, sizeof *out);
    return r != NULL;
}
int osk_actors_have_bodies(void) { return G.body && G.persons; }
void osk_actors_set_body_fn(OskActorBodyFn fn, void *user) { G.body_fn = fn, G.body_user = user; }
void osk_actors_set_respawn_fn(OskActorRespawnFn hours, OskActorAliveFn alive, void *user) { G.respawn_fn = hours, G.alive_fn = alive, G.respawn_user = user; }
void osk_actors_set_person_fn(OskActorPersonFn fn, void *user) { G.person_fn = fn, G.person_user = user; }
void osk_actors_npc_carries(u32 npc, u32 *inventory, u32 *weapon, u32 *shield) {
    const OskRecNpcLook *L = look_row(npc);
    const OskRecList *att = G.atta ? (const OskRecList *)osk_rec_find(G.atta, npc) : NULL;
    const u32 *al = att ? osk_rec_list(G.atta, *att, 4) : NULL, on_arm = osk_anim_name_hash("SHIELD");
    *shield = 0;
    for (u32 i = 1; al && i < att->count; i++) if (al[i * 4 + 2] == on_arm) *shield = al[i * 4 + 3];
    *inventory = L && ((const OskRecTableHeader *)G.npca)->row_size >= OSK_REC_NPC_LOOK_SIZE ? L->inventory_npc : 0;
    *weapon = att && att->count ? al[3] : 0;
}

/* T-CHARS: per-draw actor colours from the look (NPCA rows of 64 B; older 56 B tables have none). Skin = QNAM (scale 1)
 * for SKIN-class shapes; hair = HCLF (scale 2, osk/actors.h) for HAIR-class shapes of head-part looks only: FaceGen hair
 * already carries the same colour as its NIF tint. */
static void look_tints(Actor *a, const OskRecNpcLook *L) {
    memset(a->skin_tint, 0, sizeof a->skin_tint);
    memset(a->hair_tint, 0, sizeof a->hair_tint);
    if (!G.npca || ((const OskRecTableHeader *)G.npca)->row_size < OSK_REC_NPC_LOOK_COLORS_SIZE) return;
    if (L->skin_color[3]) { memcpy(a->skin_tint, L->skin_color, 3); a->skin_tint[3] = 1; }
    if (L->hair_color[3] && !(L->flags & OSK_LOOK_F_FACEGEN)) { memcpy(a->hair_tint, L->hair_color, 3); a->hair_tint[3] = 2; }
}

/* Reuse the source rig if resident. A variant can load before its source set, so consult the OSKS named by the
 * clip header in that case. Keep that small temporary read for the rest of the set's binds. */
typedef struct ClipSource {
    OskAnimSkeleton skel;
    void *mem;
} ClipSource;

static const OskAnimSkeleton *clip_source(const AnimSet *S, u64 key, ClipSource *cache) {
    if (key == S->skel_key) return &S->skel;
    for (u32 i = 0; i < G.set_count; i++)
        if (G.sets[i].ok && G.sets[i].skel_key == key) return &G.sets[i].skel;
    if (cache->mem && cache->skel.key == key) return &cache->skel;
    free(cache->mem);
    cache->mem = NULL;
    if (S->src_pend && S->src_key == key) { /* T-DRAUGRF: read asynchronously before the bind (no game-thread IO) */
        AnimSet *W = (AnimSet *)S;
        cache->mem = W->src_pend;
        W->src_pend = NULL;
        if (osk_anim_skeleton_bind(&cache->skel, cache->mem, W->src_size, key) != OSK_OK) {
            free(cache->mem);
            cache->mem = NULL;
            return NULL;
        }
        return &cache->skel;
    }
    u32 size = 0;
    cache->mem = load_payload(key, &size);
    G.tracked -= size; /* temporary source skeleton, released after binding */
    if (!cache->mem || osk_anim_skeleton_bind(&cache->skel, cache->mem, size, key) != OSK_OK) {
        free(cache->mem);
        cache->mem = NULL;
        return NULL;
    }
    return &cache->skel;
}

static u32 clip_remap_cost(const OskAnimClip *c) { return c->remap ? osk_anim_clip_remap_bytes(c) : 0; }

static int clip_prepare(const AnimSet *S, OskAnimClip *out, const OskAnimClip *in, ClipSource *cache) {
    const OskAnimSkeleton *source = clip_source(S, in->hdr->skeleton_key, cache);
    if (!source) return 0;
    if (osk_anim_clip_remap(out, in, source, &S->skel, NULL)) return 1;
    u16 *remap = (u16 *)malloc(osk_anim_clip_remap_bytes(in));
    if (!remap) return 0;
    if (osk_anim_clip_remap(out, in, source, &S->skel, remap)) return 1;
    free(remap);
    return 0;
}

static int clip_share(AnimSet *S, int k, u64 key, ClipSource *cache) {
    for (u32 si = 0; si < G.set_count; si++) {
        const AnimSet *o = &G.sets[si];
        if (o == S || !o->ok) continue;
        for (int c = 0; c < CLIP_COUNT; c++) {
            if (!o->mem[c] || o->clip_lender[c] || o->clip_key[c] != key) continue;
            if (!clip_prepare(S, &S->clip[k], &o->clip[c], cache)) return 0;
            S->mem[k] = o->mem[c];
            S->clip_lender[k] = (u8)(si + 1);
            S->clip_key[k] = S->clip[k].key = key;
            S->bytes += clip_remap_cost(&S->clip[k]);
            return 1;
        }
    }
    return 0;
}

/* Binds the first available, compatible clip to set S's slot k. The payload may be shared with another set. */
static int clip_try(AnimSet *S, int k, const char *const *names, int n, ClipSource *cache) {
    for (int i = 0; i < n && names[i]; i++) {
        u64 key = osk_path_key(names[i]);
        if (clip_share(S, k, key, cache)) return 1;
        u32 size = 0;
        void *p = load_payload(key, &size);
        if (!p) continue;
        if (osk_anim_clip_bind(&S->clip[k], p, size) == OSK_OK && clip_prepare(S, &S->clip[k], &S->clip[k], cache)) {
            S->mem[k] = p;
            S->clip_key[k] = S->clip[k].key = key;
            osk_fix_swing_times(&S->clip[k], key, 1);
            S->bytes += size + clip_remap_cost(&S->clip[k]);
            return 1;
        }
        memset(&S->clip[k], 0, sizeof S->clip[k]);
        G.tracked -= size;
        free(p);
    }
    return 0;
}

/* Ground speed of one loop of a locomotion clip from its root motion (0 when the clip has none). */
static f32 clip_speed(const OskAnimClip *c, const OskAnimSkeleton *s) {
    if (c->duration <= 0.f) return 0.f;
    f32 d[3] = {0, 0, 0}, yaw = 0.f;
    osk_anim_root_motion(c, s, 0.f, c->duration * 0.999f, 1, d, &yaw);
    return sqrtf(d[0] * d[0] + d[1] * d[1]) / (c->duration * 0.999f);
}

static void track(ptrdiff_t bytes) { /* A1: memory that comes and goes after init (furniture clips) */
    G.tracked = (size_t)((ptrdiff_t)G.tracked + bytes);
    if (G.ok) osk_mem_track(OSK_MEM_ACTORS, bytes);
}

/* F5: furniture clips for a human set (sex folder first, then the shared folder). The clips of one use are looked up in the paks and
 * read on first use by furn_use_ready() and dropped on location changes (furn_unload_all). */
static FurnClip *furn_at(const AnimSet *S, int use, int c) { return S->furn && S->furn[use] ? &S->furn[use][c] : NULL; }
static FurnClip *furn_nth(const AnimSet *S, int k) { return furn_at(S, k / FC_COUNT, k % FC_COUNT); }
static FurnClip *furn_find(AnimSet *S, int u) {
    if (S->furn[u]) return S->furn[u];
    FurnClip *f = (FurnClip *)calloc(FC_COUNT, sizeof *f);
    if (!f) return NULL;
    track((ptrdiff_t)(sizeof *f * FC_COUNT));
    const int female = strstr(S->desc->skeleton, "female") != NULL;
    for (int c = 0; c < FC_COUNT; c++) {
        if (!kFurnClips[u][c]) continue;
        char names[3][160];
        if (u >= FU_BEAR_LIES) { /* (one path, whole) */
            snprintf(names[0], sizeof names[0], "meshes/actors/%s.hkx", kFurnClips[u][c]);
            if (osk_assets_find(osk_path_key(names[0]), NULL)) f[c].key = osk_path_key(names[0]);
            continue;
        }
        snprintf(names[0], sizeof names[0], "meshes/actors/character/animations/%s/%s.hkx", female ? "female" : "male", kFurnClips[u][c]);
        snprintf(names[1], sizeof names[1], "meshes/actors/character/animations/%s.hkx", kFurnClips[u][c]);
        snprintf(names[2], sizeof names[2], "meshes/actors/character/animations/%s/%s.hkx", female ? "male" : "female", kFurnClips[u][c]);
        for (int k = 0; k < 3 && !f[c].key; k++)
            if (osk_assets_find(osk_path_key(names[k]), NULL)) f[c].key = osk_path_key(names[k]), f[c].shared_key = k == 1;
    }
    return S->furn[u] = f;
}

static void furn_clip_measure(AnimSet *S, FurnClip *fc);

/* Reuse a furniture payload when another human set owns it. Returns 1 if bound. */
static int furn_clip_share(AnimSet *S, FurnClip *fc) {
    /* T-CHARS4: any key (the beast sets use the human sex-folder clips too); all sets unload together */
    for (u32 si = 0; si < G.set_count; si++) {
        const AnimSet *o = &G.sets[si];
        if (!o->furn) continue;
        for (int k = 0; k < FU_COUNT * FC_COUNT; k++) {
            const FurnClip *oc = furn_nth(o, k); /* (its own too: standing about is part of many uses) */
            if (oc && oc != fc && oc->ok && !oc->shared && oc->key == fc->key) {
                ClipSource cache = {0};
                OskAnimClip clip;
                int ok = clip_prepare(S, &clip, &oc->clip, &cache);
                free(cache.mem);
                if (!ok) return 0;
                FurnClip keep = *fc;
                *fc = *oc;
                fc->clip = clip;
                fc->shared = 1;
                fc->bytes = clip_remap_cost(&clip);
                track((ptrdiff_t)fc->bytes);
                if (clip.remap || oc->clip.remap) furn_clip_measure(S, fc);
                fc->pend_state = keep.pend_state; /* FP_NONE here (shared clips are bound before any read) */
                fc->pend_drop = 0;
                fc->pend = NULL;
                fc->pend_size = 0;
                return 1;
            }
        }
    }
    return 0;
}

/* Binds a read payload (takes ownership of p). */
static void furn_clip_bind(AnimSet *S, FurnClip *fc, void *p, u32 size) {
    ClipSource cache = {0};
    int ok = osk_anim_clip_bind(&fc->clip, p, size) == OSK_OK && clip_prepare(S, &fc->clip, &fc->clip, &cache);
    free(cache.mem);
    if (!ok) { free(p); memset(&fc->clip, 0, sizeof fc->clip); return; }
    fc->mem = p;
    fc->clip.key = fc->key;
    fc->bytes = size + clip_remap_cost(&fc->clip);
    fc->ok = 1;
    track((ptrdiff_t)fc->bytes);
    furn_clip_measure(S, fc);
}

static void furn_clip_measure(AnimSet *S, FurnClip *fc) {
    f32 dp[3] = {0, 0, 0}, yaw = 0.f;
    osk_anim_root_motion(&fc->clip, &S->skel, 0.f, fc->clip.duration * 0.999f, 0, dp, &yaw);
    fc->dpos[0] = dp[0];
    fc->dpos[1] = dp[1];
    fc->dyaw = yaw;
    int pel = osk_anim_skeleton_find(&S->skel, osk_anim_name_hash("NPC Pelvis [Pelv]"));
    OskAnimMat34 *mm = G.scratch_model ? G.scratch_model : G.model_mem;
    if (pel >= 0 && G.poses && mm) {
        osk_anim_pose_bind(&S->skel, &G.poses[0]);
        osk_anim_sample(&fc->clip, 0.f, &G.poses[0]);
        osk_anim_model_matrices(&S->skel, &G.poses[0], mm);
        fc->pelvis_z = mm[pel][11];
    }
}

static void furn_clip_done(void *user, OskStreamId id, OskResult r, void *dst, u32 size) {
    FurnClip *fc = (FurnClip *)user;
    (void)id;
    if (r != OSK_OK || fc->pend_drop) {
        free(dst);
        fc->pend = NULL;
        fc->pend_state = fc->pend_drop ? FP_NONE : FP_FAILED;
        fc->pend_drop = 0;
        return;
    }
    fc->pend_size = size;
    fc->pend_state = FP_READY;
}

/* T-P3: starts the async read of one clip (or binds a shared copy). */
static void furn_clip_request(AnimSet *S, FurnClip *fc) {
    if (fc->ok || !fc->key || fc->pend_state == FP_FLIGHT) return;
    if (furn_clip_share(S, fc)) return;
    OskPak *pak = NULL;
    const OskPakEntry *e = osk_assets_find(fc->key, &pak);
    if (!e) { fc->pend_state = FP_FAILED; return; }
    void *p = malloc(e->size + 16);
    if (!p) { fc->pend_state = FP_FAILED; return; }
    fc->pend = p;
    fc->pend_drop = 0;
    fc->pend_state = FP_FLIGHT;
    fc->pend_id = osk_stream_request_entry(pak, e, 0, p, e->size, 0x7ffffd00u, furn_clip_done, fc);
    if (!fc->pend_id) { free(p); fc->pend = NULL; fc->pend_state = FP_NONE; } /* stream queue full: retry later */
}

static void furn_clip_stats(void);
/* The same clip has an earlier place in the round (standing about between two others). */
static int furn_twice(const FurnClip *fcs, int c) {
    for (int k = 0; k < c; k++)
        if (fcs[c].key && fcs[k].key == fcs[c].key) return 1;
    return 0;
}

/* 1 when the use's loop clip is ready. A1 loaded enter/loop/exit synchronously on first use; T-P3 requests them
 * through the stream (one use per update) and binds them once all three reads completed (0 until then). */
static int furn_use_ready(AnimSet *S, int use) {
    if (!S->furn || use < 0 || use >= FU_COUNT) return 0;
    FurnClip *fcs = furn_find(S, use);
    if (!fcs) return 0;
    if (S->furn_loaded[use] == 1) return fcs[FC_LOOP].ok;
    if (!fcs[FC_LOOP].key) S->furn_loaded[use] = 2; /* (not in the data: nobody waits for it, the loading screen least of all) */
    if (S->furn_loaded[use] == 2) return 0;
    if (S->furn_loaded[use] == 0) {
        if (G.furn_loads >= 1) return 0; /* budget: one use per update */
        G.furn_loads++;
        for (int c = 0; c < FC_COUNT; c++)
            if (!furn_twice(fcs, c)) furn_clip_request(S, &fcs[c]);
        S->furn_loaded[use] = 3;
    }
    for (int c = 0; c < FC_COUNT; c++) { /* retry requests the stream queue refused */
        if (fcs[c].pend_state == FP_FLIGHT) return 0;
        if (!fcs[c].ok && fcs[c].key && fcs[c].pend_state == FP_NONE && !furn_twice(fcs, c)) { furn_clip_request(S, &fcs[c]); return 0; }
    }
    for (int c = 0; c < FC_COUNT; c++) {
        FurnClip *fc = &fcs[c];
        if (fc->pend_state == FP_READY) {
            void *p = fc->pend;
            fc->pend = NULL;
            furn_clip_bind(S, fc, p, fc->pend_size);
        } else if (!fc->ok && furn_twice(fcs, c)) furn_clip_share(S, fc);
        fc->pend_state = FP_NONE;
    }
    S->furn_loaded[use] = fcs[FC_LOOP].ok ? 1 : 2;
    furn_clip_stats();
    return S->furn_loaded[use] == 1;
}

/* T-INTROVIS: a quest idle clip of the set (cart idles), loaded through the furniture clip reader on first use.
 * Returns the slot when bound, -1 while loading or unavailable. */
static int qidle_get(AnimSet *S, u64 key) {
    if (!key) return -1; /* (whoever asks names a clip of this skeleton) */
    int k = 0;
    while (k < QIDLE_MAX && S->qidle[k].key != key) k++;
    for (int i = 0; k == QIDLE_MAX && i < QIDLE_MAX; i++)
        if (!S->qidle[i].key) k = i;
    if (k == QIDLE_MAX) return -1;
    FurnClip *fc = &S->qidle[k];
    if (!fc->key) {
        if (!osk_assets_find(key, NULL)) return -1;
        fc->key = key;
    }
    if (fc->ok) return k;
    if (fc->pend_state == FP_READY) {
        void *p = fc->pend;
        fc->pend = NULL;
        fc->pend_state = FP_NONE;
        furn_clip_bind(S, fc, p, fc->pend_size);
        if (!fc->ok) fc->pend_state = FP_FAILED;
        return fc->ok ? k : -1;
    }
    if (fc->pend_state == FP_NONE) furn_clip_request(S, fc);
    return -1;
}

struct GaitSet;
static void gait_drop(AnimSet *S);
static int gait_busy(const AnimSet *S);
struct AtkSet;
static void atk_drop(AnimSet *S);
static int atk_busy(const AnimSet *S);
static const OskAnimClip *atk_clip_of(const Actor *a, const AnimSet *S);
enum { SOFT_WATCH = 1, SOFT_THREAT, SOFT_USE }; /* Actor.combat_soft: faces its target with its weapon out, and does nothing to it; _USE: strikes at it, and that is no fight */
static const OskAnimClip *gait_clip(const Actor *a, const AnimSet *S);
/* Is `dir` ("bear", "dlc02/riekling") the folder of this set's skeleton? */
static int set_of(const AnimSet *S, const char *dir) {
    const char *sk = S->desc ? S->desc->skeleton : NULL, *d = sk ? strstr(sk, "actors/") : NULL;
    const size_t n = strlen(dir);
    return d && !strncmp(d + 7, dir, n) && d[7 + n] == '/';
}
/* ---- issue #4: bleedout ----
 * The clips Skyrim's behaviour graphs play for an actor in bleedout, by skeleton folder: going down, the loop on one
 * knee, getting up. Humans have no going-down clip (0_Master blends into bleedout_idle) and get up with
 * bleedout_transout. A folder whose clips are not in the mounted paks plays nothing (the actor only stays put). */
enum { BL_ENTER = 0, BL_IDLE, BL_EXIT };
enum { BS_NONE = 0, BS_ENTER, BS_DOWN, BS_EXIT };
#define BLEED_BLEND_S 0.35f /* [ASSUMED] blend into / out of the bleedout pose */
static const struct { const char *dir, *clip[3]; } kBleedClips[] = {
    {"character", {NULL, "bleedout_idle", "bleedout_transout"}},
    {"draugr", {"bleedout_enter", "bleedout_idle", "bleedout_exit"}},
    {"giant", {"bleedout_start", "bleedout_idle", "bleedout_getup"}},
    {"troll", {"bleedoutstart", "bleedoutidle", "bleedoutgetup"}},
    {"spriggan", {"bleedout_start", "bleedout_idle", "bleedout_end"}},
    {"werewolfbeast", {"ww_bleedoutstart", "ww_bleedoutidle", "ww_bleedoutgetup"}},
    {"sabrecat", {"bleedoutenter", "bleedoutidle", NULL}},
    {"dlc02/benthiclurker", {"bleedout_start", "bleedout_idle", "bleedout_getup"}},
    {"dlc02/boarriekling", {"bleedoutenter", "bleedoutidle", NULL}},
    {"dlc02/riekling", {"mt_bleedout_start", "mt_bleedout_idle", "mt_bleedout_end"}},
};
/* `fc` once it is bound; NULL while it is not (its read is started here, off the game thread) or there is none. */
static FurnClip *lazy_clip(AnimSet *S, FurnClip *fc) {
    if (!fc->key || fc->pend_state == FP_FAILED) return NULL;
    if (fc->ok) return fc;
    if (fc->pend_state == FP_READY) {
        void *p = fc->pend;
        fc->pend = NULL;
        fc->pend_state = FP_NONE;
        furn_clip_bind(S, fc, p, fc->pend_size);
        if (!fc->ok) fc->pend_state = FP_FAILED;
        return fc->ok ? fc : NULL;
    }
    if (fc->pend_state == FP_NONE) furn_clip_request(S, fc);
    return NULL;
}
/* Clip `k` (BL_*) of the set's bleedout, NULL while it is not bound (its read is started here) or there is none. */
static FurnClip *bleed_clip(AnimSet *S, int k) {
    if (!S->bleed_keys) {
        S->bleed_keys = 1;
        for (u32 i = 0; i < OSK_ARRAY_COUNT(kBleedClips); i++) {
            if (!set_of(S, kBleedClips[i].dir)) continue;
            for (int c = 0; c < 3; c++) {
                if (!kBleedClips[i].clip[c]) continue;
                char path[128];
                snprintf(path, sizeof path, "meshes/actors/%s/animations/%s.hkx", kBleedClips[i].dir, kBleedClips[i].clip[c]);
                const u64 key = osk_path_key(path);
                if (osk_assets_find(key, NULL)) S->bleed[c].key = key;
            }
        }
    }
    return lazy_clip(S, &S->bleed[k]);
}
/* ---- getting up from the ground: the clips of the behaviour graphs' ragdoll get-up states, by skeleton folder */
#define UP_MATCH_S 0.5f /* 0_master's GetUpTimerMod: the limp body is drawn into the clip's first pose for this long, then the clip runs */
#define UP_OUT_S 0.2f   /* blendDefault: out of its end */
static const struct { const char *dir, *clip[2]; } kUpClips[] = {
    {"character", {"mt_getupfromback", "mt_getupfromfront"}},
    {"draugr", {"getupfaceup", "getupfacedown"}},
    {"falmer", {"getupfaceup", "getupfacedown"}},
    {"hagraven", {"getupfaceup", "getupfacedown"}},
    {"troll", {"getupfaceup", "getupfacedown"}},
    {"giant", {"getupb", "getupf"}},
    {"spriggan", {"getupb", "getupf"}},
    {"werewolfbeast", {"ww_getupfromback", "ww_getupfromfront"}},
    {"canine", {"getupleft", "getupright"}},
    {"sabrecat", {"getupleft", "getupright"}},
    {"skeever", {"getupleft", "getupright"}},
    {"goat", {"getupleft", "getupright"}},
    {"horker", {"getupleft", "getupback"}},
    {"mudcrab", {"getup", "getupback"}},
    {"horse", {"getupl", "getupr"}},
    {"bear", {"getupl", NULL}},
    {"mammoth", {"getupl", NULL}},
    {"cow", {"getup", NULL}},
    {"deer", {"getup", NULL}},
    {"chaurus", {"getup", NULL}},
    {"dwarvenspider", {"getup", NULL}},
    {"frostbitespider", {"getup", NULL}},
    {"vampirelord", {"mt_getupfromback", "mt_getupfromfront"}},
    {"dlc01/vampirebrute", {"getupb", "getupf"}},
    {"dlc01/chaurusflyer", {"getupback", "getupfront"}},
    {"dlc02/benthiclurker", {"getupb", "getupf"}},
    {"dlc02/boarriekling", {"getupl", "getupr"}},
    {"dlc02/netch", {"netch_getupback", "netch_getupface"}},
    {"dlc02/riekling", {"mt_getup_back", "mt_getup_front"}},
    {"dlc02/scrib", {"getupl", "getupback"}},
};
static int up_none(const AnimSet *S, int k) { return !S->up[k].key || S->up[k].pend_state == FP_FAILED; }
static FurnClip *up_get(AnimSet *S, int k) {
    if (!S->up_keys) {
        S->up_keys = 1;
        for (u32 i = 0; i < OSK_ARRAY_COUNT(kUpClips); i++) {
            if (!set_of(S, kUpClips[i].dir)) continue;
            for (int c = 0; c < 2; c++) {
                if (!kUpClips[i].clip[c]) continue;
                char path[128];
                snprintf(path, sizeof path, "meshes/actors/%s/animations/%s.hkx", kUpClips[i].dir, kUpClips[i].clip[c]);
                const u64 key = osk_path_key(path);
                if (osk_assets_find(key, NULL)) S->up[c].key = key;
            }
        }
    }
    return lazy_clip(S, &S->up[k]);
}
/* Threatening (the IDLEs under ActionIdleWarn, with their chances). People only draw and say something; crabs, hags and
 * deer have clips and never come to use them. */
static const struct { const char *dir, *clip[3]; u8 pct[3]; } kWarnClips[] = {
    {"bear", {"aggrowarning1", "aggrowarning2"}, {50, 100}},
    {"canine", {"aggrowarning1", "aggrowarning2"}, {100}}, /* (a wolf's, a dog's) */
    {"atronachflame", {"summon"}, {0}}, {"atronachfrost", {"summon"}, {0}}, {"atronachstorm", {"summon"}, {0}}, /* (not to threaten: osk_actors_arrives) */
    {"chaurus", {"aggrowarning1"}, {100}},
    {"falmer", {"1hm_aggrowarning1"}, {100}},
    {"giant", {"aggrowarning1"}, {100}},
    {"horker", {"aggrowarning1"}, {100}},
    {"mammoth", {"aggrowarning1", "aggrowarning2"}, {50, 100}},
    {"sabrecat", {"aggrowarning1"}, {100}},
    {"spriggan", {"aggrowarning"}, {100}},
    {"troll", {"specialidle_h2h_flail", "specialidle_h2h_intimidate", "specialidle_h2h_roar"}, {20, 52, 100}},
    {"draugr", {"dlc01/special_summon"}, {0}},
    {"dlc01/vampirebrute", {"aggrowarning1", "summon"}, {100, 0}},
    {"dlc02/benthiclurker", {"aggrowarning1"}, {100}},
    {"dlc02/boarriekling", {"aggrowarning1", "aggrowarning2"}, {0, 100}}, /* (the first with its rider) */
    {"dlc02/scrib", {"aggrowarning1", "aggrowarning2"}, {49, 100}},
    {"dlc02/hmdaedra", {"summon_enter"}, {0}},
};
static void warn_keys(AnimSet *S) {
    if (S->warn_keys) return;
    S->warn_keys = 1;
    for (u32 i = 0; i < OSK_ARRAY_COUNT(kWarnClips); i++) {
        if (!set_of(S, kWarnClips[i].dir)) continue;
        const int dog = strstr(S->desc->skeleton, "assets dog") != NULL;
        for (int c = 0; c < 3 && kWarnClips[i].clip[c]; c++) {
            char path[128];
            snprintf(path, sizeof path, "meshes/actors/%s/animations/%s.hkx", kWarnClips[i].dir, kWarnClips[i].clip[c]);
            const u64 key = osk_path_key(path);
            if (osk_assets_find(key, NULL)) S->warn[c].key = key;
            S->warn_pct[c] = dog ? (c == 1 ? 100 : 0) : kWarnClips[i].pct[c];
            if (strstr(kWarnClips[i].clip[c], "summon")) S->arrive = (u8)(c + 1);
        }
    }
}
static int up_far_bone(const AnimSet *S) { return S->head_bone >= 0 ? S->head_bone : S->chest_bone; }
/* How it lies at the start of the clip. */
static const struct UpPose *up_pose(AnimSet *S, int k) {
    struct UpPose *u = &S->up_pose[k];
    OskAnimMat34 *mm = G.scratch_model ? G.scratch_model : G.model_mem;
    if (u->ok || !S->up[k].ok || S->rag_n < 1 || S->rag_bone[0] < 0 || !G.poses || !mm) return u->ok ? u : NULL;
    osk_anim_pose_bind(&S->skel, &G.poses[0]);
    osk_anim_sample(&S->up[k].clip, 0.f, &G.poses[0]);
    osk_anim_model_matrices(&S->skel, &G.poses[0], mm);
    const f32 *m = mm[S->rag_bone[0]];
    memcpy(u->up, m + 8, sizeof u->up);
    u->at[0] = m[3], u->at[1] = m[7];
    const int far = up_far_bone(S);
    u->head = far >= 0 ? atan2f(mm[far][3] - m[3], mm[far][7] - m[7]) : 0.f;
    u->ok = 1;
    return u;
}
static int bleed_none(const AnimSet *S, int k) { return !S->bleed[k].key || S->bleed[k].pend_state == FP_FAILED; }
/* Drops the set's bleedout, sneak and casting clips (location change, set unload): reads in flight are cancelled. Never shared. */
static void lazy_drop(FurnClip *fc) {
    if (fc->pend_state == FP_READY) { free(fc->pend); fc->pend = NULL; fc->pend_state = FP_NONE; }
    else if (fc->pend_state == FP_FLIGHT) {
        const int r = osk_stream_cancel(fc->pend_id);
        if (r == 1 || r < 0) { if (r == 1) free(fc->pend); fc->pend = NULL; fc->pend_state = FP_NONE; }
        else fc->pend_drop = 1; /* the callback frees it */
    } else fc->pend_state = FP_NONE;
    if (!fc->ok) return;
    free(fc->mem);
    free(fc->clip.remap);
    track(-(ptrdiff_t)fc->bytes);
    fc->mem = NULL;
    fc->ok = 0;
    fc->bytes = 0;
    memset(&fc->clip, 0, sizeof fc->clip);
}
static void bleed_drop(AnimSet *S) {
    for (int c = 0; c < 3; c++) lazy_drop(&S->bleed[c]);
    for (int c = 0; c < 2; c++) lazy_drop(&S->up[c]);
    for (int c = 0; c < SN_COUNT; c++) lazy_drop(&S->sneak[c]);
    for (int c = 0; c < SW_COUNT; c++) lazy_drop(&S->swim[c]);
    for (int c = 0; c < 3; c++) lazy_drop(&S->warn[c]);
    for (int c = 0; c < MC_COUNT; c++) lazy_drop(&S->mcast[c]);
    lazy_drop(&S->tor_idle);
    gait_drop(S);
    atk_drop(S);
    for (int c = 0; S->ride && c < OSK_RIDE_CLIPS; c++) lazy_drop(&S->ride[c]);
    for (u32 c = 0; S->beast && c < S->beast_n; c++) lazy_drop(&S->beast[c]);
}

/* ---- sneaking ----
 * An actor whose package says "Always Sneak" (PKDT 0x20000: Hadvar and Ralof past the Helgen cave's bear) goes crouched:
 * the sneak clips of the character's 0_Master graph, at their own pace. */
enum { SN_IDLE = 0, SN_IDLE_1HM, SN_WALK, SN_RUN };
#define PKDT_ALWAYS_SNEAK 0x20000u
#define SNEAK_BLEND_S 0.35f /* [ASSUMED] down into the crouch, and up again */
static int sneak_ready(AnimSet *S) { /* the crouched idle and walk are there (the first call has them read) */
    static const char *const kClips[SN_COUNT] = {"sneakmtidle", "sneak1hm_idle", "sneakwalk_forward", "sneakrun_forward"};
    if (!(S->set_flags & OSK_ASET_HUMAN)) return 0;
    if (!S->sneak_keys) {
        S->sneak_keys = 1;
        for (int c = 0; c < SN_COUNT; c++) {
            char path[128];
            snprintf(path, sizeof path, "meshes/actors/character/animations/%s.hkx", kClips[c]);
            const u64 key = osk_path_key(path);
            if (osk_assets_find(key, NULL)) S->sneak[c].key = key;
        }
    }
    for (int c = 0; c < SN_COUNT; c++) {
        if (lazy_clip(S, &S->sneak[c]) && c >= SN_WALK && S->sneak_speed[c - SN_WALK] <= 0.f) {
            const f32 v = clip_speed(&S->sneak[c].clip, &S->skel);
            S->sneak_speed[c - SN_WALK] = v > 10.f ? v : c == SN_WALK ? 47.f : 133.f; /* (no root motion: Skyrim.esm's own clips') */
        }
    }
    return S->sneak[SN_IDLE].ok && S->sneak[SN_WALK].ok;
}
static void sneak_step(Actor *a, AnimSet *S, f32 dt) {
    const int told = a->q_dir ? a->q_dir == 1 && a->q_sneak : a->pk_sneak;
    /* (a fight, a fall, a seat: upright, or whatever that is) */
    const int down = a->hides ? !a->combat_dead && !a->swimming && sneak_ready(S) :
                     told && !a->combat && !a->combat_dead && a->combat_reach <= 0.f && !a->searching && !a->bl_on && a->bl_st == BS_NONE &&
                     a->furn_state < FS_ALIGN && !a->swimming && sneak_ready(S);
    if (!down && a->sneak_w <= 0.f) return;
    a->sneak_w += (down ? dt : -dt) / SNEAK_BLEND_S;
    a->sneak_w = a->sneak_w < 0.f || !S->sneak[SN_IDLE].ok || !S->sneak[SN_WALK].ok ? 0.f : a->sneak_w > 1.f ? 1.f : a->sneak_w;
}
/* A clip of the body into a pose, a beast's tail with it (its clock goes on whatever the body plays; not all of them in step). */
static void pose_sample(const Actor *a, const AnimSet *S, const OskAnimClip *c, f32 t, OskAnimPose *p) {
    osk_anim_sample(c, t, p);
    if (S->tail0 >= 0) osk_tails_sample(c, t, G.clock + 0.37f * (f32)(a->ref_id & 63u), p);
}
/* The crouched pose and gait over the upright one in b->pa. */
static void sneak_pose(const Actor *a, const AnimSet *S, OskAnimPose *pa, OskAnimPose *pb) {
    const u32 n = S->skel.bone_count;
    const int armed = a->arm_kind == AK_1H && a->arm_out && S->sneak[SN_IDLE_1HM].ok;
    const OskAnimClip *c = &S->sneak[armed ? SN_IDLE_1HM : SN_IDLE].clip;
    osk_anim_pose_bind(&S->skel, pb);
    pose_sample(a, S, c, osk_anim_time(c, a->t_idle, 1), pb);
    osk_anim_blend(pa, pa, pb, a->sneak_w, n);
    if (a->walk_w <= 0.f) return;
    osk_anim_pose_bind(&S->skel, pb);
    pose_sample(a, S, &S->sneak[SN_WALK].clip, a->phase * S->sneak[SN_WALK].clip.duration, pb);
    osk_anim_blend(pa, pa, pb, a->walk_w * a->sneak_w, n);
    if (a->run_w <= 0.f || !S->sneak[SN_RUN].ok) return;
    osk_anim_pose_bind(&S->skel, pb);
    pose_sample(a, S, &S->sneak[SN_RUN].clip, a->phase * S->sneak[SN_RUN].clip.duration, pb);
    osk_anim_blend(pa, pa, pb, a->run_w * a->walk_w * a->sneak_w, n);
}
/* ---- swimming ----
 * Who swims: the races Skyrim.esm marks so (RACE DATA 0x40; the horse too, which has the clip and a movement type of its own).
 * All others walk on along the bottom, the mudcrab as well: there is no clip of it. Without a clip for treading the strokes go
 * on on the spot. `run` = the most a movement type lets it do in the water (MOVT ..._Swimming_MT, units/s; 0: as on land). */
static const struct { const char *dir, *clip[SW_COUNT]; f32 run, depth; } kSwims[] = {
    {"character", {"swimidle", "swimforward"}, 0.f, OSK_SWIM_SHARE * 128.f},
    {"canine", {NULL, "swimforward"}, 0.f, 0.f},
    {"bear", {NULL, "swimforward"}, 100.f, 0.f},
    {"cow", {NULL, "swimforward"}, 0.f, 0.f},
    {"deer", {NULL, "swimforward"}, 0.f, 0.f},
    {"sabrecat", {NULL, "swimforward"}, 0.f, 0.f},
    {"falmer", {NULL, "swimforward"}, 0.f, 0.f},
    {"horker", {"idleswim", "forwardswim"}, 233.f, 0.f},
    {"werewolfbeast", {"ww_swimtread", "ww_swimforward"}, 0.f, 0.f},
    {"horse", {NULL, "swimf"}, 210.f, 0.f},
    {"dlc02/boarriekling", {"idleswim", "forwardswim"}, 0.f, 0.f},
};
#define SWIM_BLEND_S 0.35f  /* [ASSUMED] into the strokes, and out of them */
#define SWIM_RISE 80.f      /* units/s up to the surface, as the player's */
static int swims(AnimSet *S) { /* does this kind? its clips are looked up the first time */
    if (S->swim_keys) return S->swims;
    S->swim_keys = 1;
    for (u32 i = 0; i < OSK_ARRAY_COUNT(kSwims); i++) {
        if (!set_of(S, kSwims[i].dir)) continue;
        S->swims = (u8)(i + 1);
        for (int c = 0; c < SW_COUNT; c++) {
            if (!kSwims[i].clip[c]) continue;
            char path[128];
            snprintf(path, sizeof path, "meshes/actors/%s/animations/%s.hkx", kSwims[i].dir, kSwims[i].clip[c]);
            const u64 key = osk_path_key(path);
            if (osk_assets_find(key, NULL)) S->swim[c].key = key;
        }
    }
    return S->swims;
}
/* How deep its feet are where it floats. */
static const OskBodyShape *body_of(const Actor *a);
static f32 swim_depth(const Actor *a) {
    const AnimSet *S = &G.sets[a->set];
    const f32 d = S->swims ? kSwims[S->swims - 1].depth : 0.f;
    return (d > 0.f ? d : OSK_SWIM_SHARE * body_of(a)->height) * a->scale;
}
static void swim_blend(Actor *a, AnimSet *S, f32 dt) {
    if (!a->swimming && a->swim_w <= 0.f) return;
    int ready = 0;
    if (a->swimming)
        for (int c = 0; c < SW_COUNT; c++) ready |= lazy_clip(S, &S->swim[c]) != NULL && c == SW_FORWARD;
    a->swim_w += (ready ? dt : -dt) / SWIM_BLEND_S;
    a->swim_w = a->swim_w < 0.f || !S->swim[SW_FORWARD].ok ? 0.f : a->swim_w > 1.f ? 1.f : a->swim_w;
}
/* The strokes over whatever the body does in b->pa. */
static void swim_pose(const Actor *a, const AnimSet *S, OskAnimPose *pa, OskAnimPose *pb) {
    const OskAnimClip *fwd = &S->swim[SW_FORWARD].clip, *idle = S->swim[SW_IDLE].ok ? &S->swim[SW_IDLE].clip : NULL;
    const u32 n = S->skel.bone_count;
    osk_anim_pose_bind(&S->skel, pb);
    pose_sample(a, S, idle ? idle : fwd, osk_anim_time(idle ? idle : fwd, G.clock + 0.37f * (f32)(a->ref_id & 63u), 1), pb);
    osk_anim_blend(pa, pa, pb, a->swim_w, n);
    if (!idle || a->walk_w <= 0.f) return;
    osk_anim_pose_bind(&S->skel, pb);
    pose_sample(a, S, fwd, a->phase * fwd->duration, pb);
    osk_anim_blend(pa, pa, pb, a->walk_w * a->swim_w, n);
}
/* ---- casting a spell ----
 * An NPC casting (cs_tactics' cast_begin) plays one hand of Skyrim's magicbehavior graph: 3rd-person clips at speed 1.0,
 * event times from DefaultMale's behaviour (osk-anim motion):
 *  fire and forget at the target: MRh_PreCharge while it charges and holds, then MRh_Release: MRh_SpellFire_Event at
 *    0.167 s (the spell leaves), MRh_Equipped_Event 0.833 s (its end); on itself MRh_SelfPreCharge, MRh_SelfRelease
 *    0.367 / 1.0 s;
 *  concentration: MRh_PreAimedCon, the stream starts at its MRh_PreAimedConcentrationOut (0.300 s) and
 *    MRh_AimedConcentration loops; on itself MRh_PreSelfCon (MRh_PreSelfConOut 0.500 s), MRh_SelfConcentration;
 *  a ward: MRh_PreWardCharge (MRh_PreChargeOut 0.467 s), MRh_WardLoop;
 *  a staff: StaffMagicRight_PreCharge (MRh_PreChargeOut 0.5 s), StfMagicRight_Release (MRh_SpellFire_Event 0.341 s,
 *    end 0.667 s); one of concentration StfMagicRight_PreAimedCon (out 0.299 s), StfMagicRight_AimConLoop.
 * The left hand plays the MLh_ / StfMagic_ clips (the same times; StfMagic_Release lets go at 0.334 s). States blend
 * over blendDefault.
 *  Draugr and skeletons cast with the left hand only (their graph has no right one), staffs too; dragon priests with
 *    either and the whole body, with a staff its own clips; times from their projects' animation data.
 * The timeline runs for every caster, the clips for those with a family (kMagFam). */
#define MC_BLEND_S 0.2f /* magicbehavior.hkx blendDefault */
static const struct { u8 pre, rel, loop; } kMcs[MCS_COUNT] = {
    [MCS_AIMED] = {MC_PRE, MC_REL, 255},             [MCS_SELF] = {MC_SELF_PRE, MC_SELF_REL, 255},
    [MCS_CON] = {MC_CON_PRE, 255, MC_CON_LOOP},      [MCS_SELFCON] = {MC_SELFCON_PRE, 255, MC_SELFCON_LOOP},
    [MCS_WARD] = {MC_WARD_PRE, 255, MC_WARD_LOOP},   [MCS_STAFF] = {MC_STF_PRE, MC_STF_REL, 255},
    [MCS_STAFFCON] = {MC_STFCON_PRE, 255, MC_STFCON_LOOP}};
static u8 mag_family(const AnimSetDesc *d, int human) {
    for (u8 f = MF_HUMAN + 1; d && d->skeleton && f < MF_COUNT; f++) {
        const char *p = strstr(d->skeleton, "actors/");
        const size_t n = strlen(kMagFam[f].actor);
        if (p && !strncmp(p + 7, kMagFam[f].actor, n) && p[7 + n] == '/') return f;
    }
    return human ? MF_HUMAN : MF_COUNT;
}
/* The hand a spell or a staff is cast with (0 left). */
static int mag_hand(const AnimSet *S, u8 st, int left) {
    const u8 f = S->mag_fam;
    return !(left || (f < MF_COUNT && (kMagFam[f].left_only || !kMagFam[f].clip[kMcs[st].pre][1])));
}
static int mcs_held(u8 st) { return kMcs[st].rel == 255; }
/* The way a spell is cast and how long: `ready` = seconds charging and holding before the release (fire and forget),
 * `hold` = seconds a stream / ward runs. */
static void cast_begin(Actor *a, const OskActorSpell *sp, f32 ready, f32 hold) {
    const int staff = (sp->flags & OSK_ASPELL_F_STAFF) != 0, conc = (sp->flags & OSK_ASPELL_F_CONC) != 0;
    const u8 st = (sp->flags & OSK_ASPELL_F_WARD) ? MCS_WARD : staff ? (conc ? MCS_STAFFCON : MCS_STAFF)
                  : (sp->flags & OSK_ASPELL_F_SELF) ? (conc ? MCS_SELFCON : MCS_SELF) : conc ? MCS_CON : MCS_AIMED;
    a->cast_form = sp->form;
    if (sp->kind == OSK_ASPELL_ATTACK) a->attack_form = sp->form;
    a->mc_style = st, a->mc_kind = sp->kind, a->mc_flags = sp->flags, a->mc_fired = 0;
    const AnimSet *S = &G.sets[a->set];
    a->mc_hand = (u8)mag_hand(S, st, (sp->flags & OSK_ASPELL_F_LEFT) != 0);
    const McTime *T = &kMagFam[S->mag_fam < MF_COUNT ? S->mag_fam : MF_HUMAN].t[st];
    a->mc_t = 0.f;
    if (mcs_held(st)) {
        a->mc_rel = a->mc_fire = T->fire[a->mc_hand];
        a->mc_stop = a->mc_fire + (hold > 0.f ? hold : 0.f);
        a->mc_end = a->mc_stop + MC_BLEND_S;
    } else {
        a->mc_rel = ready > 0.f ? ready : 0.f;
        a->mc_fire = a->mc_stop = a->mc_rel + T->fire[a->mc_hand];
        a->mc_end = a->mc_rel + T->end[a->mc_hand];
    }
    a->cast_t = a->mc_end;
    a->mc_frame = G.frame;
    a->mc_on = 1, a->mc_self = (u8)(st == MCS_SELF || st == MCS_SELFCON);
    static int trace = -1;
    if (trace < 0) trace = getenv("OSK_CAST_TRACE") != NULL;
    if (trace)
        OSK_LOGI("actor: %08x casts %08x (kind %u, way %u, %s hand, leaves at %.2f s, held to %.2f s)", (unsigned)a->ref_id,
                 (unsigned)sp->form, sp->kind, st, a->mc_hand ? "right" : "left", (double)a->mc_fire, (double)a->mc_stop);
}
/* The cast ends now: before the spell left nothing goes; a stream or a ward stops (the hand comes down). */
static void cast_cut(Actor *a) {
    if (a->cast_t <= 0.f) return;
    if (!a->mc_fired) a->mc_fired = 1, a->cast_form = 0;
    if (a->mc_t < a->mc_stop) a->mc_stop = a->mc_t;
    const f32 end = a->mc_t + MC_BLEND_S;
    if (a->mc_end > end) a->mc_end = end;
    a->cast_t = a->mc_end - a->mc_t;
}
static void mcast_step(Actor *a, AnimSet *S, f32 dt) {
    (void)dt;
    if (S->mag_fam >= MF_COUNT) { a->mc_on = 0; return; }
    if (!a->mc_on && !a->staff_out) return;
    if (!S->mcast_keys) {
        S->mcast_keys = 1;
        for (int h = 0; h < 2; h++)
            for (int c = 0; c < MC_HAND; c++) {
                char path[128];
                if (!kMagFam[S->mag_fam].clip[c][h]) continue;
                snprintf(path, sizeof path, "meshes/actors/%s/animations/%s.hkx", kMagFam[S->mag_fam].actor, kMagFam[S->mag_fam].clip[c][h]);
                const u64 key = osk_path_key(path);
                if (osk_assets_find(key, NULL)) S->mcast[h * MC_HAND + c].key = key;
            }
    }
    if (a->staff_out) (void)lazy_clip(S, &S->mcast[(mag_hand(S, MCS_STAFF, 0) ? MC_HAND : 0) + MC_STF_IDLE]);
    if (!a->mc_on) return;
    /* a cast cs_tactics no longer runs (stagger, death, the fight over) ends */
    if (a->cast_t > 0.f && G.frame - a->mc_frame > 2u) cast_cut(a), a->cast_t = 0.f;
    if (a->combat_dead || a->bl_on || a->cast_t <= 0.f) { a->mc_on = 0; return; }
    const u32 base = a->mc_hand ? MC_HAND : 0u;
    (void)lazy_clip(S, &S->mcast[base + kMcs[a->mc_style].pre]);
    const u8 next = mcs_held(a->mc_style) ? kMcs[a->mc_style].loop : kMcs[a->mc_style].rel;
    (void)lazy_clip(S, &S->mcast[base + next]);
    static int trace = -1;
    if (trace < 0) trace = getenv("OSK_CAST_TRACE") != NULL;
    if (trace && a->mc_t >= a->mc_fire && a->mc_t - G.dt < a->mc_fire)
        OSK_LOGI("actor: %08x lets go: %s \"%s\" %s, then \"%s\" %s", (unsigned)a->ref_id, kMagFam[S->mag_fam].actor, kMagFam[S->mag_fam].clip[kMcs[a->mc_style].pre][a->mc_hand] ? kMagFam[S->mag_fam].clip[kMcs[a->mc_style].pre][a->mc_hand] : "-",
                 S->mcast[base + kMcs[a->mc_style].pre].ok ? "in" : "MISSING", kMagFam[S->mag_fam].clip[next][a->mc_hand] ? kMagFam[S->mag_fam].clip[next][a->mc_hand] : "-", S->mcast[base + next].ok ? "in" : "MISSING");
}
/* pa's arm (1 left, 2 right) towards pb's by w (rotations: the arm hangs off the collar bone). */
static void arm_toward(const AnimSet *S, OskAnimPose *pa, const OskAnimPose *pb, f32 w, u8 arm) {
    for (u32 i = 0; i < S->skel.bone_count && i < MAX_BONES; i++) {
        if (S->arm_bone[i] != arm) continue;
        const f32 sg = pa->qx[i] * pb->qx[i] + pa->qy[i] * pb->qy[i] + pa->qz[i] * pb->qz[i] + pa->qw[i] * pb->qw[i] < 0.f ? -1.f : 1.f;
        const f32 x = pa->qx[i] + (sg * pb->qx[i] - pa->qx[i]) * w, y = pa->qy[i] + (sg * pb->qy[i] - pa->qy[i]) * w;
        const f32 z = pa->qz[i] + (sg * pb->qz[i] - pa->qz[i]) * w, q = pa->qw[i] + (sg * pb->qw[i] - pa->qw[i]) * w;
        const f32 l = sqrtf(x * x + y * y + z * z + q * q);
        if (l > 1e-4f) pa->qx[i] = x / l, pa->qy[i] = y / l, pa->qz[i] = z / l, pa->qw[i] = q / l;
    }
}
/* A staff's clips have the magic node at its tip, a spell's in the palm: where it is goes with the arm. */
static void node_toward(const AnimSet *S, OskAnimPose *pa, const OskAnimPose *pb, f32 w, int hand) {
    const int i = S->mag_bone[hand];
    if (i < 0) return;
    pa->tx[i] += (pb->tx[i] - pa->tx[i]) * w, pa->ty[i] += (pb->ty[i] - pa->ty[i]) * w, pa->tz[i] += (pb->tz[i] - pa->tz[i]) * w;
}
static f32 mc_smooth(f32 u) { u = u < 0.f ? 0.f : u > 1.f ? 1.f : u; return u * u * (3.f - 2.f * u); }
/* pa towards pb by w: the casting arm, or the whole body of those who cast with it. */
static void mag_toward(const AnimSet *S, OskAnimPose *pa, const OskAnimPose *pb, f32 w, int hand, int staff) {
    if (kMagFam[S->mag_fam].whole) { osk_anim_blend(pa, pa, pb, w, S->skel.bone_count); return; }
    arm_toward(S, pa, pb, w, hand ? 2 : 1);
    if (staff) node_toward(S, pa, pb, w, hand);
}
static void guard_pose(Actor *a, AnimSet *S, OskAnimPose *pa, OskAnimPose *pb), axe_pose(Actor *a, AnimSet *S, OskAnimPose *pa, OskAnimPose *pb); /* actor_fight.inc.h */
static void mcast_pose(const Actor *a, const AnimSet *S, OskAnimPose *pa, OskAnimPose *pb) {
    if (S->mag_fam >= MF_COUNT) return;
    if (a->staff_out) { /* the staff in its hand, held up */
        const int hand = mag_hand(S, MCS_STAFF, 0);
        const FurnClip *id = &S->mcast[(hand ? MC_HAND : 0) + MC_STF_IDLE];
        const f32 w = a->staff_w * (kMagFam[S->mag_fam].whole ? 1.f - a->walk_w : 1.f);
        if (id->ok && w > 0.f) {
            osk_anim_pose_bind(&S->skel, pb);
            osk_anim_sample(&id->clip, osk_anim_time(&id->clip, a->t_idle, 1), pb);
            mag_toward(S, pa, pb, mc_smooth(w), hand, 1);
        }
    }
    if (!a->mc_on) return;
    const u32 base = a->mc_hand ? MC_HAND : 0u;
    const int held = mcs_held(a->mc_style);
    const FurnClip *pre = &S->mcast[base + kMcs[a->mc_style].pre];
    const FurnClip *nx = &S->mcast[base + (held ? kMcs[a->mc_style].loop : kMcs[a->mc_style].rel)];
    if (!pre->ok || !nx->ok) return;
    const f32 in = a->mc_t / MC_BLEND_S, out = (a->mc_end - a->mc_t) / MC_BLEND_S, w = mc_smooth(in < out ? in : out);
    const int on = pre->key == nx->key; /* one clip for all of it */
    const f32 tp = on || a->mc_t < a->mc_rel ? a->mc_t : a->mc_rel;
    osk_anim_pose_bind(&S->skel, pb);
    osk_anim_sample(&pre->clip, osk_anim_time(&pre->clip, tp, 0), pb);
    const int staff = (a->mc_flags & OSK_ASPELL_F_STAFF) != 0;
    mag_toward(S, pa, pb, w, a->mc_hand, staff);
    if (on || a->mc_t < a->mc_rel) return;
    const f32 tr = a->mc_t - a->mc_rel;
    osk_anim_pose_bind(&S->skel, pb);
    osk_anim_sample(&nx->clip, osk_anim_time(&nx->clip, tr, held), pb);
    mag_toward(S, pa, pb, w * mc_smooth(tr / MC_BLEND_S), a->mc_hand, staff);
}
static f32 speed_k(const Actor *a) { return a->speed_k > 0.f ? a->speed_k : 1.f; }
/* Length (s) of one gait cycle and the speed over the ground (units/s, scale 1), from the walk to the run by `rw`. */
static void gait(const Actor *a, const AnimSet *S, f32 rw, f32 *cycle, f32 *speed) {
    const f32 wd = S->clip[CLIP_WALK].duration, rd = S->have[CLIP_RUN] ? S->clip[CLIP_RUN].duration : wd;
    *cycle = wd + (rd - wd) * rw;
    *speed = S->walk_speed + (S->run_speed - S->walk_speed) * rw;
    *cycle /= speed_k(a), *speed *= speed_k(a);
    if (a->swim_w > 0.f) {
        const f32 most = kSwims[S->swims - 1].run;
        *cycle += (S->swim[SW_FORWARD].clip.duration - *cycle) * a->swim_w;
        if (most > 0.f && *speed > most) *speed += (most - *speed) * a->swim_w;
        return;
    }
    if (a->sneak_w <= 0.f) return;
    const f32 sw = S->sneak[SN_WALK].clip.duration, sr = S->sneak[SN_RUN].ok ? S->sneak[SN_RUN].clip.duration : sw;
    const f32 vw = S->sneak_speed[0], vr = S->sneak[SN_RUN].ok ? S->sneak_speed[1] : vw;
    *cycle += ((sw + (sr - sw) * rw) / speed_k(a) - *cycle) * a->sneak_w;
    *speed += ((vw + (vr - vw) * rw) * speed_k(a) - *speed) * a->sneak_w;
}

/* Getting off a cart happens once; every other cart clip goes on. */
static int cart_exit(u64 key) {
    static u64 k[5];
    if (!k[0]) {
        static const char *const n[] = {"prisonera", "prisonerb", "prisonerc", "prisonerd", "driver"};
        for (int i = 0; i < 5; i++) {
            char path[96];
            snprintf(path, sizeof path, "meshes/actors/character/animations/cart%sexit.hkx", n[i]);
            k[i] = osk_path_key(path);
        }
    }
    for (int i = 0; i < 5; i++) if (key == k[i]) return 1;
    return 0;
}
/* ... and takes him somewhere: along the cart, off its back, turned round. The bones stay where they are, as in every clip
 * of the game's; the way gone is the clip's root motion (without it all of them came down in the cart, at its front). */
static void clip_moves(const OskAnimClip *c, const OskAnimSkeleton *s, f32 t, OskAnimPose *p) {
    f32 d[3], yaw;
    osk_anim_root_motion(c, s, 0.f, t, 0, d, &yaw);
    const f32 cy = cosf(yaw), sy = sinf(yaw), hc = cosf(yaw * 0.5f), hs = sinf(yaw * 0.5f);
    for (u32 i = 0; i < s->bone_count; i++) {
        if (s->parent[i] >= 0) continue;
        const f32 x = p->tx[i], y = p->ty[i], qx = p->qx[i], qy = p->qy[i], qz = p->qz[i], qw = p->qw[i];
        p->tx[i] = cy * x - sy * y + d[0];
        p->ty[i] = sy * x + cy * y + d[1];
        p->tz[i] += d[2];
        p->qx[i] = hc * qx - hs * qy; /* (0, 0, hs, hc) * q */
        p->qy[i] = hc * qy + hs * qx;
        p->qz[i] = hc * qz + hs * qw;
        p->qw[i] = hc * qw - hs * qz;
    }
}

/* T-P3: in-flight / unbound reads at a location change (drop) or shutdown (wait). */
static void furn_cancel_pending(int wait) {
    for (u32 i = 0; i < G.set_count; i++) {
        AnimSet *S = &G.sets[i];
        bleed_drop(S); /* issue #4 (every set) */
        if (S->furn) {
            for (int k = 0; k < FU_COUNT * FC_COUNT; k++) {
                FurnClip *fc = furn_nth(S, k);
                if (!fc) continue;
                if (fc->pend_state == FP_READY) { free(fc->pend); fc->pend = NULL; fc->pend_state = FP_NONE; }
                else if (fc->pend_state == FP_FLIGHT) {
                    int c = osk_stream_cancel(fc->pend_id);
                    if (c == 1 || c < 0) { if (c == 1) free(fc->pend); fc->pend = NULL; fc->pend_state = FP_NONE; }
                    else fc->pend_drop = 1; /* the callback frees it */
                } else fc->pend_state = FP_NONE;
            }
        }
        for (int k = 0; k < QIDLE_MAX; k++) {
            FurnClip *fc = &S->qidle[k];
            if (fc->pend_state == FP_READY) { free(fc->pend); fc->pend = NULL; fc->pend_state = FP_NONE; }
            else if (fc->pend_state == FP_FLIGHT) {
                int c = osk_stream_cancel(fc->pend_id);
                if (c == 1 || c < 0) { if (c == 1) free(fc->pend); fc->pend = NULL; fc->pend_state = FP_NONE; }
                else fc->pend_drop = 1; /* the callback frees it */
            } else fc->pend_state = FP_NONE;
        }
    }
    if (!wait || !osk_stream_initialized()) return;
    for (u32 spin = 0;; spin++) {
        int busy = 0;
        for (u32 i = 0; i < G.set_count && !busy; i++)
            for (int k = 0; k < FU_COUNT * FC_COUNT && !busy; k++) busy = furn_nth(&G.sets[i], k) && furn_nth(&G.sets[i], k)->pend_state == FP_FLIGHT;
        for (u32 i = 0; i < G.set_count && !busy; i++)
            for (int k = 0; k < QIDLE_MAX && !busy; k++) busy = G.sets[i].qidle[k].pend_state == FP_FLIGHT;
        for (u32 i = 0; i < G.set_count && !busy; i++)
            for (int k = 0; k < 3 + SN_COUNT + SW_COUNT + MC_COUNT && !busy; k++)
                busy = (k < 3                       ? &G.sets[i].bleed[k]
                        : k < 3 + SN_COUNT            ? &G.sets[i].sneak[k - 3]
                        : k < 3 + SN_COUNT + SW_COUNT ? &G.sets[i].swim[k - 3 - SN_COUNT]
                                                      : &G.sets[i].mcast[k - 3 - SN_COUNT - SW_COUNT])->pend_state == FP_FLIGHT;
        for (u32 i = 0; i < G.set_count && !busy; i++) busy = gait_busy(&G.sets[i]) || atk_busy(&G.sets[i]);
        for (u32 i = 0; i < G.set_count && !busy; i++)
            busy = G.sets[i].warn[0].pend_state == FP_FLIGHT || G.sets[i].warn[1].pend_state == FP_FLIGHT || G.sets[i].warn[2].pend_state == FP_FLIGHT ||
                   G.sets[i].tor_idle.pend_state == FP_FLIGHT || G.sets[i].up[0].pend_state == FP_FLIGHT || G.sets[i].up[1].pend_state == FP_FLIGHT;
        for (u32 i = 0; i < G.set_count && !busy; i++)
            for (int k = 0; k < OSK_RIDE_CLIPS && G.sets[i].ride && !busy; k++) busy = G.sets[i].ride[k].pend_state == FP_FLIGHT;
        for (u32 i = 0; i < G.set_count && !busy; i++)
            for (u32 k = 0; G.sets[i].beast && k < G.sets[i].beast_n && !busy; k++) busy = G.sets[i].beast[k].pend_state == FP_FLIGHT;
        if (!busy) return;
        if (spin == 20000) OSK_LOGW("actors: furn_cancel_pending still draining slow IO");
        osk_stream_pump(10000);
        osk_thread_sleep_us(100);
    }
}

/* Location change (no actor loaded): drop every furniture clip. Shared copies go first, then the owners. */
static void furn_unload_all(void) {
    for (u32 i = 0; i < G.set_count; i++) bleed_drop(&G.sets[i]); /* issue #4 */
    for (int pass = 0; pass < 2; pass++)
        for (u32 i = 0; i < G.set_count; i++) {
            AnimSet *S = &G.sets[i];
            if (!S->furn) continue;
            for (int k = 0; k < FU_COUNT * FC_COUNT + QIDLE_MAX; k++) { /* + T-INTROVIS quest idles */
                FurnClip *fc = k < FU_COUNT * FC_COUNT ? furn_nth(S, k) : &S->qidle[k - FU_COUNT * FC_COUNT];
                if (!fc || !fc->ok || (pass == 0) != (fc->shared != 0)) continue;
                if (!fc->shared) free(fc->mem);
                free(fc->clip.remap);
                track(-(ptrdiff_t)fc->bytes);
                fc->mem = NULL;
                fc->ok = 0;
                fc->shared = 0;
                fc->bytes = 0;
                memset(&fc->clip, 0, sizeof fc->clip);
            }
            memset(S->furn_loaded, 0, sizeof S->furn_loaded);
        }
    G.stats.furn_clip_sets = 0;
    G.stats.furn_clip_bytes = 0;
}

static void furn_clip_stats(void) {
    u32 uses = 0, bytes = 0;
    for (u32 i = 0; i < G.set_count; i++) {
        const AnimSet *S = &G.sets[i];
        if (!S->furn) continue;
        for (int u = 0; u < FU_COUNT; u++) uses += S->furn_loaded[u] == 1;
        for (int k = 0; k < FU_COUNT * FC_COUNT; k++) bytes += furn_nth(S, k) ? furn_nth(S, k)->bytes : 0;
    }
    G.stats.furn_clip_sets = uses;
    G.stats.furn_clip_bytes = bytes;
}

/* The clips of what nobody has been at for a while: a town has two dozen idle markers and workplaces, and a walk through Skyrim
 * has them all. A use whose clips another one has borrowed stays with it. (The animation jobs are not running.) */
#define FURN_IDLE_S 90.f
static void furn_trim(f32 dt) {
    if ((G.furn_trim_t += dt) < 2.f) return;
    const f32 past = G.furn_trim_t;
    G.furn_trim_t = 0.f;
    for (u32 i = 0; i < G.cfg.max_actors; i++)
        if (G.actors[i].active && G.actors[i].furn_state && G.actors[i].furn_use < FU_COUNT) G.furn_idle_t[G.actors[i].furn_use] = 0.f;
    int gone = 0;
    for (int u = 0; u < FU_COUNT; u++) {
        int here = 0, keep = 0;
        for (u32 i = 0; i < G.set_count; i++) {
            const u8 st = G.sets[i].furn ? G.sets[i].furn_loaded[u] : 0;
            here |= st == 1, keep |= st == 3;
        }
        if (!here) { G.furn_idle_t[u] = 0.f; continue; }
        if ((G.furn_idle_t[u] += past) < FURN_IDLE_S || keep) continue;
        for (u32 i = 0; i < G.set_count && !keep; i++)
            for (int c = 0; c < FC_COUNT && !keep; c++) {
                const FurnClip *fc = furn_at(&G.sets[i], u, c);
                if (!fc) continue;
                keep = fc->pend_state != FP_NONE;
                for (u32 j = 0; fc->ok && !fc->shared && j < G.set_count && !keep; j++) {
                    const AnimSet *S = &G.sets[j];
                    for (int k = 0; k < FU_COUNT * FC_COUNT + QIDLE_MAX && !keep; k++) {
                        const FurnClip *o = k >= FU_COUNT * FC_COUNT ? &S->qidle[k - FU_COUNT * FC_COUNT] : k / FC_COUNT == u ? NULL : furn_nth(S, k);
                        keep = o && o->ok && o->shared && o->mem == fc->mem;
                    }
                }
            }
        if (keep) continue;
        for (u32 i = 0; i < G.set_count; i++) {
            AnimSet *S = &G.sets[i];
            for (int c = 0; c < FC_COUNT; c++) {
                FurnClip *fc = furn_at(S, u, c);
                if (!fc || !fc->ok) continue;
                if (!fc->shared) free(fc->mem);
                free(fc->clip.remap);
                track(-(ptrdiff_t)fc->bytes);
                fc->mem = NULL, fc->ok = fc->shared = 0, fc->bytes = 0;
                memset(&fc->clip, 0, sizeof fc->clip);
            }
            if (S->furn && S->furn_loaded[u] == 1) S->furn_loaded[u] = 0;
        }
        G.furn_idle_t[u] = 0.f, gone = 1;
    }
    if (gone) furn_clip_stats();
}

/* A1: neck / head subtrees of a skeleton for the look-at (humans: "NPC Neck [Neck]", "NPC Head [Head]"). */
enum { IK_SUB_THIGH = 1, IK_SUB_CALF = 2, IK_SUB_FOOT = 4 };
#define IK_RADIUS 700.f   /* only actors this near the camera */
#define IK_MAX 6          /* and this many per frame, nearest first */
#define IK_MAX_DZ 28.f    /* model units a foot is raised / the pelvis lowered at most */
#define IK_GROUND_ASC_GAIN 0.4f    /* fGroundAscendingGain:FootIK */
#define IK_GROUND_DESC_GAIN 0.4f   /* fGroundDescendingGain:FootIK */
#define IK_PELVIS_DAMPING 0.2f     /* fPelvisOffsetDamping:FootIK */
#define IK_PELVIS_UP_DOWN_BIAS 0.75f /* fPelvisUpDownBias:FootIK */
#define IK_EASE_OUT_FRAMES 30      /* iNumFramesFootEaseOut:FootIK */
#define QUADRUPED_PITCH_MULT 10.0f /* fQuadrupedPitchMult:HAVOK */
#define QUADRUPED_PITCH_MAX 0.5236f /* +-30 deg safe terrain slope pitch clamp */
#define DEAD_F_UNIQUE 1u
#define DEAD_F_CLEARED 2u
#define ACTOR_RESPAWN_HOURS 240.0f         /* GMST iHoursToRespawnCell */
#define ACTOR_RESPAWN_CLEARED_HOURS 720.0f /* GMST iHoursToRespawnCellCleared */
static void ik_norm(f32 v[3]) {
    const f32 l = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (l > 1e-6f) v[0] /= l, v[1] /= l, v[2] /= l;
}

static void ik_bones(AnimSet *S) {
    static const char *const names[2][3] = {{"NPC L Thigh [LThg]", "NPC L Calf [LClf]", "NPC L Foot [Lft ]"},
                                            {"NPC R Thigh [RThg]", "NPC R Calf [RClf]", "NPC R Foot [Rft ]"}};
    static const char *const arm_names[2][3] = {
        {"NPC L UpperArm [LUar]", "NPC L Forearm [LLar]", "NPC L Hand [LHnd]"},
        {"NPC R UpperArm [RUar]", "NPC R Forearm [RLar]", "NPC R Hand [RHnd]"}};
    /* Quadruped leg bone names (Horse / Canine / Deer / Cow / Bear / Goat skeletons) */
    static const char *const quad_horse[4][3] = {
        {"Horse L Forearm", "Horse L Hand", "Horse L Finger1"},
        {"Horse R Forearm", "Horse R Hand", "Horse R Finger1"},
        {"Horse L Thigh",   "Horse L Calf", "Horse L Foot"},
        {"Horse R Thigh",   "Horse R Calf", "Horse R Foot"}};
    static const char *const quad_canine[4][3] = {
        {"Canine L Forearm", "Canine L Hand", "Canine L Toe0"},
        {"Canine R Forearm", "Canine R Hand", "Canine R Toe0"},
        {"Canine L Thigh",   "Canine L Calf", "Canine L Foot"},
        {"Canine R Thigh",   "Canine R Calf", "Canine R Foot"}};
    S->ik_ok = 0;
    S->qik_ok = 0;
    S->hik_ok[0] = S->hik_ok[1] = 0;
    memset(S->ik_sub, 0, sizeof S->ik_sub);
    /* Lightweight HandIK bone chains */
    for (int h = 0; h < 2; h++) {
        for (int j = 0; j < 3; j++) S->hik_arm[h][j] = (s16)osk_anim_skeleton_find(&S->skel, osk_anim_name_hash(arm_names[h][j]));
        S->hik_ok[h] = (u8)(S->hik_arm[h][0] >= 0 && S->hik_arm[h][1] >= 0 && S->hik_arm[h][2] >= 0);
    }
    /* Humanoid 2-leg FootIK */
    int biped_ok = 1;
    for (int k = 0; k < 2; k++) {
        S->ik_thigh[k] = (s16)osk_anim_skeleton_find(&S->skel, osk_anim_name_hash(names[k][0]));
        S->ik_calf[k] = (s16)osk_anim_skeleton_find(&S->skel, osk_anim_name_hash(names[k][1]));
        S->ik_foot[k] = (s16)osk_anim_skeleton_find(&S->skel, osk_anim_name_hash(names[k][2]));
        if (S->ik_thigh[k] < 0 || S->ik_calf[k] < 0 || S->ik_foot[k] < 0) biped_ok = 0;
    }
    if (biped_ok) {
        for (u32 b = 0; b < S->skel.bone_count && b < MAX_BONES; b++) {
            u8 m = 0;
            for (s32 j = (s32)b, guard = 0; j >= 0 && guard < MAX_BONES; j = S->skel.parent[j], guard++)
                for (int k = 0; k < 2; k++) {
                    if (j == S->ik_thigh[k]) m |= (u8)(IK_SUB_THIGH << (3 * k));
                    if (j == S->ik_calf[k]) m |= (u8)(IK_SUB_CALF << (3 * k));
                    if (j == S->ik_foot[k]) m |= (u8)(IK_SUB_FOOT << (3 * k));
                }
            S->ik_sub[b] = m;
        }
        S->ik_ok = 1;
        return;
    }
    /* Quadruped 4-leg FootIK (try Horse, then Canine naming conventions) */
    if (S->quadruped) {
        const char *const (*tbl[2])[3] = {quad_horse, quad_canine};
        for (int t = 0; t < 2 && !S->qik_ok; t++) {
            int ok = 1;
            for (int l = 0; l < 4; l++) {
                for (int j = 0; j < 3; j++) {
                    S->qik_leg[l][j] = (s16)osk_anim_skeleton_find(&S->skel, osk_anim_name_hash(tbl[t][l][j]));
                    if (S->qik_leg[l][j] < 0) ok = 0;
                }
            }
            if (ok) S->qik_ok = 1;
        }
    }
}

static void look_bones(AnimSet *S) {
    const OskArmSetDesc *arm = osk_arm_set(S->desc->skeleton);
    S->armed = arm != NULL, S->arm_built_in = arm && arm->built_in;
    S->com_bone = (s16)osk_anim_skeleton_find(&S->skel, osk_anim_name_hash("NPC COM [COM ]"));
    S->tail0 = (s16)osk_tail_first(&S->skel);
    S->neck_bone = (s16)osk_anim_skeleton_find(&S->skel, osk_anim_name_hash("NPC Neck [Neck]"));
    S->hand_bone = (s16)osk_anim_skeleton_find(&S->skel, osk_anim_name_hash("WEAPON"));
    if (S->hand_bone < 0) S->hand_bone = (s16)osk_anim_skeleton_find(&S->skel, osk_anim_name_hash("WeaponStaff")); /* a dragon priest's only one */
    S->off_bone = (s16)osk_anim_skeleton_find(&S->skel, osk_anim_name_hash("SHIELD"));
    S->chest_bone = (s16)osk_anim_skeleton_find(&S->skel, osk_anim_name_hash("NPC Spine2 [Spn2]"));
    S->head_bone = (s16)osk_anim_skeleton_find(&S->skel, osk_anim_name_hash("NPC Head [Head]"));
    S->mouth_bone = (s16)osk_anim_skeleton_find(&S->skel, osk_anim_name_hash("NPC Head MagicNode [Hmag]"));
    S->mag_bone[0] = (s16)osk_anim_skeleton_find(&S->skel, osk_anim_name_hash("NPC L MagicNode [LMag]"));
    S->mag_bone[1] = (s16)osk_anim_skeleton_find(&S->skel, osk_anim_name_hash("NPC R MagicNode [RMag]"));
    if (S->mag_bone[0] < 0) S->mag_bone[0] = (s16)osk_anim_skeleton_find(&S->skel, osk_anim_name_hash("NPC L Hand [LHnd]"));
    if (S->mag_bone[1] < 0) S->mag_bone[1] = (s16)osk_anim_skeleton_find(&S->skel, osk_anim_name_hash("NPC R Hand [RHnd]"));
    S->mouth_is_head = 0;
    if (S->mouth_bone < 0) {
        S->mouth_bone = (s16)osk_anim_skeleton_find(&S->skel, osk_anim_name_hash("NPC Head"));
        if (S->mouth_bone >= 0) S->mouth_is_head = 1;
    }
    {
        const int l = osk_anim_skeleton_find(&S->skel, osk_anim_name_hash("NPC L Clavicle [LClv]"));
        const int r = osk_anim_skeleton_find(&S->skel, osk_anim_name_hash("NPC R Clavicle [RClv]"));
        memset(S->arm_bone, 0, sizeof S->arm_bone);
        for (u32 b = 0; b < S->skel.bone_count && b < MAX_BONES; b++)
            for (s32 k = (s32)b, guard = 0; k >= 0 && guard < MAX_BONES && !S->arm_bone[b]; k = S->skel.parent[k], guard++)
                S->arm_bone[b] = (u8)(k == l ? 1 : k == r ? 2 : 0);
        memset(S->trunk, 0, sizeof S->trunk);
        S->spine_bone = (s16)osk_anim_skeleton_find(&S->skel, osk_anim_name_hash("NPC Spine [Spn0]"));
        for (u32 b = 0; S->spine_bone >= 0 && b < S->skel.bone_count && b < MAX_BONES; b++)
            for (s32 k = (s32)b, guard = 0; k >= 0 && guard < MAX_BONES && !S->trunk[b]; k = S->skel.parent[k], guard++) S->trunk[b] = k == S->spine_bone;
    }
    memset(S->look_sub, 0, sizeof S->look_sub);
    if (S->neck_bone < 0 || S->head_bone < 0) { S->neck_bone = S->head_bone = -1; return; }
    for (u32 b = 0; b < S->skel.bone_count && b < MAX_BONES; b++) {
        u8 sub = 0;
        for (s32 k = (s32)b, guard = 0; k >= 0 && guard < MAX_BONES; k = S->skel.parent[k], guard++) {
            if (k == S->head_bone) { sub = 3; break; }
            if (k == S->neck_bone && sub < 2) sub = 2;
            if (S->chest_bone >= 0 && k == S->chest_bone && sub < 1) sub = 1;
        }
        S->look_sub[b] = sub;
    }
}

static const AnimSetDesc *set_desc(u64 skel_key) {
    for (u32 i = 0; i < OSK_ANIM_SET_COUNT; i++)
        if (osk_path_key(kOskAnimSets[i].skeleton) == skel_key) return &kOskAnimSets[i];
    return NULL;
}

#define TURN_RATE 3.14f /* NPCDefault's movement record: turning, walking or not */
/* People turn at half a circle a second: the 360 clips are made for that, the 60 ones for a slow shuffle. */
static void turn_names(const AnimSetDesc *d, const char **l, const char **r) {
    if (!(d->flags & OSK_ASET_HUMAN) || !d->turn_l || !d->turn_r) return;
    l[1] = l[0], r[1] = r[0];
    l[0] = "meshes/actors/character/animations/mt_turnleft360.hkx";
    r[0] = "meshes/actors/character/animations/mt_turnright360.hkx";
}
/* How fast their movement types let them go (Skyrim.esm MOVT ..._Default_MT, SPED: forward walk and run, units/s). What the clips
 * cover on the ground comes near it for most, not for all: a dog's run is 563 there and 500 in the game, a wisp's walk 80 and 100.
 * `kind`: the folder of the skeleton, the first that fits. */
static const struct { const char *kind; f32 walk, run; } kMoveType[] = {
    {"/canine/character assets dog/", 75.f, 500.f}, {"/canine/", 75.f, 556.f}, {"/deer/", 170.f, 833.f}, {"/horse/", 125.f, 450.f}, {"/cow/", 65.f, 525.f},
    {"/goat/", 62.f, 360.f}, {"/chicken/", 35.f, 252.f}, {"/hare/", 89.f, 244.f}, {"/mudcrab/", 73.f, 146.f}, {"/bear/", 60.f, 638.f},
    {"/sabrecat/", 113.f, 563.f}, {"/skeever/", 36.f, 486.f}, {"/horker/", 33.f, 83.f}, {"/slaughterfish/", 180.f, 360.f}, {"/mammoth/", 62.f, 400.f},
    {"/troll/", 103.f, 270.f}, {"/falmer/", 100.f, 361.f}, {"/frostbitespider/", 85.f, 300.f}, {"/chaurus/", 86.f, 350.f},
    {"/giant/", 62.f, 415.f}, /* (GiantCombatRun: its own type never runs) */
    {"/hagraven/", 74.f, 116.f}, {"/spriggan/", 65.f, 359.f}, {"/werewolfbeast/", 70.f, 400.f}, {"/dwarvenspider/", 100.f, 285.f},
    {"/dwarvenspherecenturion/", 192.f, 384.f}, {"/dwarvensteamcenturion/", 96.f, 415.f} /* (SteamCombat; 192 otherwise) */,
    {"/icewraith/", 100.f, 320.f}, {"/witchlight/", 500.f, 500.f}, {"/wisp/", 100.f, 300.f}, {"/dragonpriest/", 80.f, 300.f}, {"/atronachfrost/", 71.f, 325.f},
    {"/atronachflame/", 112.f, 500.f}, {"/atronachstorm/", 100.f, 500.f}, {"/draugr/", 77.f, 339.f}, {"/actors/character/", 80.f, 370.f}};
static void move_type(AnimSet *S) {
    for (u32 i = 0; i < OSK_ARRAY_COUNT(kMoveType); i++) {
        if (!strstr(S->desc->skeleton, kMoveType[i].kind)) continue;
        S->walk_speed = kMoveType[i].walk;
        if (S->have[CLIP_RUN]) S->run_speed = kMoveType[i].run;
        return;
    }
}
/* Speeds, turn rate, furniture, look-at bones; marks the set ready. Clips and skeleton are bound. */
static void set_finish(AnimSet *S) {
    const AnimSetDesc *d = S->desc;
    S->walk_speed = S->have[CLIP_WALK] ? clip_speed(&S->clip[CLIP_WALK], &S->skel) : 0.f;
    S->run_speed = S->have[CLIP_RUN] ? clip_speed(&S->clip[CLIP_RUN], &S->skel) : 0.f;
    if (S->walk_speed < 10.f) S->walk_speed = 80.f;   /* clip without root motion: Skyrim walk speed */
    if (S->have[CLIP_RUN] && S->run_speed < S->walk_speed * 1.2f) S->run_speed = S->walk_speed * 3.f;
    const f32 cw = S->walk_speed, cr = S->run_speed;
    move_type(S);
    if (fabsf(S->walk_speed - cw) > 0.1f * cw || fabsf(S->run_speed - cr) > 0.1f * cr)
        OSK_LOGI("actor: %s: walk %.0f and run %.0f by its movement type, its clips cover %.0f and %.0f", d->skeleton, (double)S->walk_speed, (double)S->run_speed, (double)cw, (double)cr);
    S->turn_rate = 0.f;
    if (S->have[CLIP_TURN_L] || S->have[CLIP_TURN_R]) {
        const OskAnimClip *tc = S->have[CLIP_TURN_L] ? &S->clip[CLIP_TURN_L] : &S->clip[CLIP_TURN_R];
        f32 dp[3] = {0, 0, 0}, yaw = 0.f;
        osk_anim_root_motion(tc, &S->skel, 0.f, tc->duration * 0.999f, 0, dp, &yaw);
        S->turn_rate = tc->duration > 0.f ? fabsf(yaw) / tc->duration : 0.f;
    }
    S->turn_clip_rate = S->turn_rate;
    if (S->turn_rate < 0.5f || S->turn_rate > 6.f) S->turn_rate = S->turn_clip_rate = 2.0f;
    if (S->turn_rate < 1.5f) S->turn_rate = 1.5f; /* human 60-degree turns rotate 0.5 rad/s: play them faster */
    if ((d->flags & OSK_ASET_HUMAN) && S->turn_clip_rate > 1.5f) S->turn_rate = TURN_RATE;
    S->ok = 1;
    S->load_state = SL_READY;
    S->unused_t = 0.f;
    S->beast_use = (s8)(d->flags & OSK_ASET_HUMAN ? -1 : beast_use(d->skeleton, 0));
    if ((d->flags & OSK_ASET_HUMAN || S->beast_use >= 0) && !S->furn) S->furn = (FurnClip **)calloc(FU_COUNT, sizeof *S->furn);
    look_bones(S);
    ik_bones(S);
    S->shadow.state = 0;
    u32 shared = 0, remapped = 0, dclips = 0;
    for (int k = 0; k < CLIP_COUNT; k++) {
        shared += S->clip_lender[k] != 0;
        remapped += S->clip[k].remap != NULL;
    }
    for (int k = CLIP_BASE_COUNT; k < CLIP_D_END; k++) dclips += S->have[k];
    S->d_walk_speed = S->have[CLIP_D_GWALK] ? clip_speed(&S->clip[CLIP_D_GWALK], &S->skel) : 0.f;
    if (S->d_walk_speed < 10.f) S->d_walk_speed = 150.f;
    if (d->flags & OSK_ASET_DRAGON)
        OSK_LOGI("actor: dragon set: %u/%d fight clips (ground idle/walk, land, takeoff, breath, hover breath, tail, air death), "
                 "ground walk %.0f u/s", dclips, CLIP_D_END - CLIP_BASE_COUNT, (double)S->d_walk_speed);
    OSK_LOGI("actor: anim set %s (%u bones, idle %.2fs, walk %.0f u/s, run %s %.0f u/s, turn %s %.1f rad/s, attack %s, "
             "stagger %s, death %s, %u clips shared, %u remapped, %u KB%s)", d->skeleton, S->skel.bone_count, (double)S->clip[CLIP_IDLE].duration,
             (double)S->walk_speed, S->have[CLIP_RUN] ? "yes" : "no", (double)S->run_speed,
             (S->have[CLIP_TURN_L] || S->have[CLIP_TURN_R]) ? "yes" : "no", (double)S->turn_rate, S->have[CLIP_ATTACK] ? "yes" : "no",
             S->have[CLIP_STAGGER] ? "yes" : "no", S->have[CLIP_DEATH] ? "clip" : "topple", shared, remapped, S->bytes >> 10,
             S->lazy ? ", loaded on demand" : "");
}

/* Init-time synchronous load (humanoid sets: every location has people). */
static int set_load_sync(AnimSet *S) {
    const AnimSetDesc *d = S->desc;
    u32 size = 0;
    S->mem[CLIP_COUNT] = load_payload(S->skel_key, &size);
    S->bytes = size;
    if (!S->mem[CLIP_COUNT] || osk_anim_skeleton_bind(&S->skel, S->mem[CLIP_COUNT], size, S->skel_key) != OSK_OK ||
        S->skel.bone_count > MAX_BONES) {
        OSK_LOGW("actor: skeleton %s missing/invalid in anims.osk / anims_chars4.osk", d->skeleton);
        return 0;
    }
    ClipSource cache = {0};
    if (!clip_try(S, CLIP_IDLE, d->idle, 3, &cache)) {
        free(cache.mem);
        OSK_LOGW("actor: no idle clip for %s", d->skeleton);
        return 0;
    }
    S->have[CLIP_IDLE] = 1;
    S->have[CLIP_WALK] = (u8)clip_try(S, CLIP_WALK, d->walk, 3, &cache);
    S->have[CLIP_RUN] = (u8)(S->have[CLIP_WALK] && clip_try(S, CLIP_RUN, d->run, 2, &cache));
    const char *tl[2] = {d->turn_l}, *tr[2] = {d->turn_r};
    turn_names(d, tl, tr);
    S->have[CLIP_TURN_L] = (u8)(d->turn_l && clip_try(S, CLIP_TURN_L, tl, 2, &cache));
    S->have[CLIP_TURN_R] = (u8)(d->turn_r && clip_try(S, CLIP_TURN_R, tr, 2, &cache));
    S->have[CLIP_ATTACK] = (u8)clip_try(S, CLIP_ATTACK, d->attack, 2, &cache); /* G1 */
    S->have[CLIP_STAGGER] = (u8)clip_try(S, CLIP_STAGGER, d->stagger, 2, &cache);
    S->have[CLIP_DEATH] = (u8)clip_try(S, CLIP_DEATH, d->death, 2, &cache);
    if (d->flags & OSK_ASET_DRAGON)
        for (int k = CLIP_BASE_COUNT; k < CLIP_D_END; k++) S->have[k] = (u8)clip_try(S, k, &kDragonClips[k - CLIP_BASE_COUNT], 1, &cache);
    const OskArmSetDesc *arm = osk_arm_set(d->skeleton);
    for (int k = CLIP_ARM; arm && k < CLIP_COUNT; k++) S->have[k] = (u8)clip_try(S, k, &arm->clip[k - CLIP_ARM], 1, &cache);
    free(cache.mem);
    for (int k = 0; k < CLIP_COUNT; k++) G.tracked += clip_remap_cost(&S->clip[k]);
    return 1;
}

/* First candidate present in the mounted paks (0 = none). */
static u64 set_pick(const char *const *names, int n) {
    for (int i = 0; i < n && names[i]; i++)
        if (osk_assets_find(osk_path_key(names[i]), NULL)) return osk_path_key(names[i]);
    return 0;
}

/* Returns the set index for a skeleton .hkx key. load = 0: only a ready set (spawning); load = 1 (init): registers the
 * set: humanoid sets load now, the others (T-CHARS4: creatures) are only checked here and load on demand (set_want).
 * -1 = no set for this skeleton / its data is missing. */
static int set_for(u64 skel_key, int load) {
    for (u32 i = 0; i < G.set_count; i++)
        if (G.sets[i].skel_key == skel_key)
            return G.sets[i].ok || (load && G.sets[i].lazy && G.sets[i].load_state != SL_FAILED) ? (int)i : -1;
    const AnimSetDesc *d = set_desc(skel_key);
    if (!d || !load || G.set_count >= MAX_SETS) return -1; /* no clip table for this skeleton */
    AnimSet *S = &G.sets[G.set_count++];
    memset(S, 0, sizeof *S);
    S->skel_key = skel_key;
    S->desc = d;
    S->set_flags = (u8)d->flags;
    S->mag_fam = mag_family(d, (S->set_flags & OSK_ASET_HUMAN) != 0);
    S->flying = (d->flags & OSK_ASET_FLYING) != 0;
    S->quadruped = (u8)(strstr(d->skeleton, "/horse/") != NULL || strstr(d->skeleton, "/canine/") != NULL ||
                        strstr(d->skeleton, "/deer/") != NULL || strstr(d->skeleton, "/bear/") != NULL ||
                        strstr(d->skeleton, "/cow/") != NULL || strstr(d->skeleton, "/goat/") != NULL ||
                        strstr(d->skeleton, "/sabrecat/") != NULL || strstr(d->skeleton, "/skeever/") != NULL ||
                        strstr(d->skeleton, "/horker/") != NULL || strstr(d->skeleton, "/mammoth/") != NULL ||
                        strstr(d->skeleton, "/hare/") != NULL || strstr(d->skeleton, "/chaurus/") != NULL ||
                        strstr(d->skeleton, "/frostbitespider/") != NULL || strstr(d->skeleton, "/mudcrab/") != NULL ||
                        strstr(d->skeleton, "/dwarvenspider/") != NULL);
    const int eager_common = (d->flags & (OSK_ASET_HUMAN | OSK_ASET_DRAGON)) != 0 ||
                             strstr(d->skeleton, "horse") != NULL ||
                             strstr(d->skeleton, "canine") != NULL ||
                             strstr(d->skeleton, "deer") != NULL ||
                             strstr(d->skeleton, "hare") != NULL ||
                             strstr(d->skeleton, "chicken") != NULL ||
                             strstr(d->skeleton, "mudcrab") != NULL ||
                             strstr(d->skeleton, "cow") != NULL ||
                             strstr(d->skeleton, "goat") != NULL;
    if (eager_common || G.cfg.eager_sets) {
        if (!set_load_sync(S)) { S->load_state = SL_FAILED; return -1; }
        set_finish(S);
        return (int)(S - G.sets);
    }
    if (!osk_assets_find(skel_key, NULL) || !set_pick(d->idle, 3)) {
        OSK_LOGW("actor: skeleton or idle clip of %s missing (anims.osk / anims_chars4.osk)", d->skeleton);
        S->load_state = SL_FAILED;
        return -1;
    }
    S->lazy = 1;
    return (int)(S - G.sets);
}

/* ---- T-CHARS4: on-demand creature sets (async reads; dropped 30 s after their last actor despawned) ---- */
static void set_read_done(void *user, OskStreamId id, OskResult r, void *dst, u32 size) {
    const SetRead *rd = (const SetRead *)user;
    AnimSet *S = &G.sets[rd->set];
    (void)id;
    if (rd->slot == CLIP_COUNT + 1) { /* T-DRAUGRF source skeleton */
        S->src_sid = 0;
        if (S->load_state != SL_FLIGHT) { free(dst); S->src_pend = NULL; return; }
        if (r != OSK_OK) { free(dst); S->src_pend = NULL; }
        else S->src_size = size;
        if (S->pend_n) S->pend_n--;
        return;
    }
    S->pend_sid[rd->slot] = 0;
    if (S->load_state != SL_FLIGHT) { free(dst); S->pend[rd->slot] = NULL; return; }
    if (r != OSK_OK) { free(dst); S->pend[rd->slot] = NULL; S->pend_fail = 1; }
    else S->pend_size[rd->slot] = size;
    if (S->pend_n) S->pend_n--;
}

static void set_request(AnimSet *S) {
    const AnimSetDesc *d = S->desc;
    const char *tl[2] = {d->turn_l}, *tr[2] = {d->turn_r};
    turn_names(d, tl, tr);
    u64 keys[CLIP_COUNT + 1] = {set_pick(d->idle, 3), set_pick(d->walk, 3), set_pick(d->run, 2), set_pick(tl, 2),
                                set_pick(tr, 2), set_pick(d->attack, 2), set_pick(d->stagger, 2), set_pick(d->death, 2)};
    if (d->flags & OSK_ASET_DRAGON)
        for (int k = CLIP_BASE_COUNT; k < CLIP_D_END; k++) keys[k] = set_pick(&kDragonClips[k - CLIP_BASE_COUNT], 1);
    const OskArmSetDesc *arm = osk_arm_set(d->skeleton);
    for (int k = CLIP_ARM; arm && k < CLIP_COUNT; k++) keys[k] = set_pick(&arm->clip[k - CLIP_ARM], 1);
    keys[CLIP_COUNT] = S->skel_key;
    S->load_state = SL_FLIGHT;
    S->pend_n = 0;
    S->pend_fail = 0;
    S->src_pend = NULL;
    S->src_key = 0;
    S->src_sid = 0;
    for (int k = 0; k <= CLIP_COUNT; k++) {
        S->pend[k] = NULL;
        S->pend_sid[k] = 0;
        S->pend_key[k] = keys[k];
        if (!keys[k]) continue;
        OskPak *pak = NULL;
        const OskPakEntry *e = osk_assets_find(keys[k], &pak);
        void *p = e ? malloc(e->size + 16) : NULL;
        if (!p) { S->pend_fail = 2; continue; }
        S->pend[k] = p;
        S->pend_n++;
        G.set_reads[S - G.sets][k].set = (u8)(S - G.sets);
        G.set_reads[S - G.sets][k].slot = (u8)k;
        S->pend_sid[k] = osk_stream_request_entry(pak, e, 0, p, e->size, 0x7ffffd00u, set_read_done, &G.set_reads[S - G.sets][k]);
        if (!S->pend_sid[k]) {
            free(p); /* stream queue full: retry the whole set later */
            S->pend[k] = NULL;
            S->pend_n--;
            S->pend_fail = 2;
        }
    }
    G.stats.set_loads++;
}

/* Spawning wants a set that is not ready: start its load (no-op while loading or failed). */
static void set_want(u64 skel_key) {
    for (u32 i = 0; i < G.set_count; i++) {
        AnimSet *S = &G.sets[i];
        if (S->skel_key == skel_key && S->lazy && S->load_state == SL_NONE) set_request(S);
    }
}

static void set_drop_pending(AnimSet *S) {
    for (int k = 0; k <= CLIP_COUNT; k++) { free(S->pend[k]); S->pend[k] = NULL; }
    free(S->src_pend);
    S->src_pend = NULL;
}

/* T-DRAUGRF: the source skeleton of a read clip that no ready set holds (0 = all resident). A clip converted against
 * another rig (female draugr plays the male draugr clips) needs its source bone names to build the track remap. */
static u64 set_missing_source(const AnimSet *S) {
    for (int k = 0; k < CLIP_COUNT; k++) {
        if (!S->pend[k]) continue;
        OskAnimClip c;
        if (osk_anim_clip_bind(&c, S->pend[k], S->pend_size[k]) != OSK_OK) continue;
        const u64 sk = c.hdr->skeleton_key;
        if (!sk || sk == S->skel_key || (S->src_pend && S->src_key == sk)) continue;
        int res = 0;
        for (u32 i = 0; i < G.set_count && !res; i++) res = G.sets[i].ok && G.sets[i].skel_key == sk;
        if (!res) return sk;
    }
    return 0;
}

/* Starts the async read of a source skeleton; the set stays in flight until it lands. */
static int set_request_source(AnimSet *S, u64 key) {
    OskPak *pak = NULL;
    const OskPakEntry *e = osk_assets_find(key, &pak);
    void *p = e ? malloc(e->size + 16) : NULL;
    if (!p) return 0;
    const u32 si = (u32)(S - G.sets);
    S->src_pend = p;
    S->src_key = key;
    S->pend_n++;
    G.set_reads[si][CLIP_COUNT + 1].set = (u8)si;
    G.set_reads[si][CLIP_COUNT + 1].slot = (u8)(CLIP_COUNT + 1);
    S->src_sid = osk_stream_request_entry(pak, e, 0, p, e->size, 0x7ffffd00u, set_read_done, &G.set_reads[si][CLIP_COUNT + 1]);
    if (!S->src_sid) {
        free(p);
        S->src_pend = NULL;
        S->pend_n--;
        return 0;
    }
    return 1;
}

static void set_free_clips(AnimSet *S) {
    for (int k = 0; k < CLIP_COUNT; k++) {
        if (!S->clip_lender[k]) free(S->mem[k]);
        free(S->clip[k].remap);
        S->mem[k] = NULL;
    }
    free(S->mem[CLIP_COUNT]);
    S->mem[CLIP_COUNT] = NULL;
    memset(S->have, 0, sizeof S->have);
    memset(S->clip_lender, 0, sizeof S->clip_lender);
    memset(S->clip, 0, sizeof S->clip);
    memset(&S->skel, 0, sizeof S->skel);
}

/* Binds a set whose reads all completed. */
static void set_bind_loaded(AnimSet *S) {
    if (S->pend_fail == 2) { set_drop_pending(S); S->load_state = SL_NONE; return; } /* queue was full: retry later */
    void *skel = S->pend[CLIP_COUNT];
    if (S->pend_fail || !skel || osk_anim_skeleton_bind(&S->skel, skel, S->pend_size[CLIP_COUNT], S->skel_key) != OSK_OK ||
        S->skel.bone_count > MAX_BONES) {
        OSK_LOGW("actor: on-demand set %s failed to load", S->desc->skeleton);
        set_drop_pending(S);
        S->load_state = SL_FAILED;
        return;
    }
    { /* T-DRAUGRF: one async read per set load for a source rig nobody holds (else clip_prepare would read it here) */
        const u64 miss = set_missing_source(S);
        if (miss && miss != S->src_key && set_request_source(S, miss)) return; /* bind again when it lands */
    }
    S->mem[CLIP_COUNT] = skel;
    S->pend[CLIP_COUNT] = NULL;
    S->bytes = S->pend_size[CLIP_COUNT];
    ClipSource cache = {0};
    for (int k = 0; k < CLIP_COUNT; k++) {
        void *p = S->pend[k];
        S->pend[k] = NULL;
        S->have[k] = 0;
        if (!p) continue;
        u64 key = S->pend_key[k];
        if (clip_share(S, k, key, &cache)) {
            S->have[k] = 1;
            free(p);
            continue;
        }
        if (osk_anim_clip_bind(&S->clip[k], p, S->pend_size[k]) == OSK_OK && clip_prepare(S, &S->clip[k], &S->clip[k], &cache)) {
            S->mem[k] = p, S->clip_key[k] = S->clip[k].key = key, S->have[k] = 1;
            osk_fix_swing_times(&S->clip[k], key, 1);
            S->bytes += S->pend_size[k] + clip_remap_cost(&S->clip[k]);
        } else {
            memset(&S->clip[k], 0, sizeof S->clip[k]);
            free(p);
        }
    }
    free(cache.mem);
    free(S->src_pend);
    S->src_pend = NULL;
    if (!S->have[CLIP_IDLE]) {
        OSK_LOGW("actor: on-demand set %s: idle clip does not fit the skeleton", S->desc->skeleton);
        set_free_clips(S);
        S->load_state = SL_FAILED;
        return;
    }
    if (!S->have[CLIP_WALK]) S->have[CLIP_RUN] = 0;
    track((ptrdiff_t)S->bytes);
    set_finish(S);
}

static void set_unload(AnimSet *S) {
    bleed_drop(S); /* issue #4 */
    set_free_clips(S);
    track(-(ptrdiff_t)S->bytes);
    OSK_LOGI("actor: anim set %s unloaded (%u KB)", S->desc->skeleton, S->bytes >> 10);
    S->bytes = 0;
    S->ok = 0;
    S->load_state = SL_NONE;
    G.stats.set_unloads++;
}

/* Per update: bind finished loads, drop on-demand sets nobody used for 30 s (and that lend no clip to another set). */
static void set_pump(f32 dt) {
    u32 lazy_ready = 0, lazy_bytes = 0;
    for (u32 i = 0; i < G.set_count; i++) {
        AnimSet *S = &G.sets[i];
        if (!S->lazy) continue;
        if (S->load_state == SL_FLIGHT && S->pend_n == 0) set_bind_loaded(S);
        if (!S->ok) continue;
        int used = 0;
        for (u32 k = 0; k < G.cfg.max_actors && !used; k++) used = G.actors[k].active && G.actors[k].set == i;
        S->unused_t = used ? 0.f : S->unused_t + dt;
        if (S->unused_t > 30.f) {
            int lends = 0;
            for (u32 j = 0; j < G.set_count && !lends; j++)
                for (int c = 0; c < CLIP_COUNT && !lends; c++)
                    lends = G.sets[j].ok && G.sets[j].clip_lender[c] == i + 1;
            if (!lends) { set_unload(S); continue; }
        }
        lazy_ready++;
        lazy_bytes += S->bytes;
    }
    G.stats.sets_on_demand = lazy_ready;
    G.stats.sets_on_demand_kb = lazy_bytes >> 10;
}

/* ------------------------------------------------------------------ skin cache */
/* T-CPU60 audit: every failure path dropped the raw skin block (allocated in skin_hdr_done) without freeing it, and slot
 * eviction freed only the parsed tables: one leaked heap block per failed skin load */
static void skin_fail(SkinSlot *s) {
    if (s->raw) osk_heap_free(G.heap, s->raw);
    s->raw = NULL;
    s->state = SKIN_FAILED;
}

/* Issue 4: the speaking actor's jaw entries turn about the hinge: M_jaw = M_head * T(h) Rx(angle * open) T(-h). */
static void jaw_open(const SkinSlot *s, OskAnimMat34 *pal, f32 open) {
    for (u32 k = 0; k < s->jaw_n; k++) {
        const JawEntry *e = &s->jaw[k];
        const f32 an = e->a * open, c = cosf(an), sn = sinf(an), y = e->y, z = e->z;
        const f32 q[12] = {1.f, 0.f, 0.f, 0.f, 0.f, c, -sn, y - c * y + sn * z, 0.f, sn, c, z - sn * y - c * z};
        f32 *m = (f32 *)&pal[e->entry], r[12];
        for (int i = 0; i < 3; i++)
            for (int j = 0; j < 4; j++)
                r[i * 4 + j] = m[i * 4] * q[j] + m[i * 4 + 1] * q[4 + j] + m[i * 4 + 2] * q[8 + j] + (j == 3 ? m[i * 4 + 3] : 0.f);
        memcpy(m, r, sizeof r);
    }
}

static void skin_parse(SkinSlot *s) {
    const u8 *raw = s->raw;
    u32 base = s->skin_off, n = s->skin_size;
    const OskSkinHeader *sh = (const OskSkinHeader *)raw;
    AnimSet *S = &G.sets[s->set];
    if (sh->magic != OSK_SKIN_MAGIC || sh->submesh_count != s->hdr.submesh_count ||
        sh->bone_name_offset < base || sh->inv_bind_offset < base || sh->palette_offset < base ||
        sh->palette_index_offset < base || sh->palette_index_offset - base + 2u * sh->palette_index_count > n ||
        sh->palette_offset - base + 12u * sh->submesh_count > n || sh->inv_bind_offset - base + 48u * sh->bone_count > n ||
        sh->bone_name_offset - base + 4u * sh->bone_count > n) {
        skin_fail(s);
        return;
    }
    s->submesh_count = sh->submesh_count;
    s->entries = sh->palette_index_count;
    s->subs = (OskSkinSubmesh *)osk_heap_alloc(G.heap, sizeof(OskSkinSubmesh) * s->submesh_count, 4);
    s->entry_skel = (u16 *)osk_heap_alloc(G.heap, 2u * s->entries + 2, 4);
    s->entry_inv = (OskAnimMat34 *)osk_heap_alloc(G.heap, sizeof(OskAnimMat34) * s->entries + 4, 16);
    if (!s->subs || !s->entry_skel || !s->entry_inv) { skin_fail(s); return; }
    memcpy(s->subs, raw + (sh->palette_offset - base), sizeof(OskSkinSubmesh) * s->submesh_count);
    const u16 *mesh_bone = (const u16 *)(raw + (sh->palette_index_offset - base));
    const u32 *name_off = (const u32 *)(raw + (sh->bone_name_offset - base));
    const f32 *inv = (const f32 *)(raw + (sh->inv_bind_offset - base));
    u16 root = S->skel.hdr->root_bone < S->skel.bone_count ? S->skel.hdr->root_bone : 0;
    int horse_spine = osk_anim_skeleton_find(&S->skel, osk_anim_name_hash("HorseSpine2"));
    s->unmapped = 0;
    s->harness_l = s->harness_r = -1;
    s->jaw_n = 0;
    for (u32 j = 0; j < s->entries; j++) {
        u32 b = mesh_bone[j];
        u16 skel = root;
        if (b < sh->bone_count && name_off[b] >= base && name_off[b] - base < n) {
            const char *nm = (const char *)(raw + (name_off[b] - base));
            const u32 nl = (u32)strnlen(nm, n - (name_off[b] - base));
            if (name_off[b] - base + nl + 19u <= n && !memcmp(nm + nl + 1, "OSKJAW", 6) && s->jaw_n < JAW_ENTRIES &&
                (s->jaw || (s->jaw = (JawEntry *)osk_heap_alloc(G.heap, sizeof(JawEntry) * JAW_ENTRIES, 4)))) { /* issue 4 */
                f32 rec[3];
                memcpy(rec, nm + nl + 7, sizeof rec);
                s->jaw[s->jaw_n] = (JawEntry){(u16)j, rec[0], rec[1], rec[2]};
                s->jaw_n++;
            }
            int k = osk_anim_skeleton_find(&S->skel, osk_anim_name_hash(nm));
            if (k >= 0) skel = (u16)k;
            else {
                if (!strcmp(nm, "HarnessLeftBone")) {
                    s->harness_l = (s16)j;
                    if (horse_spine >= 0) skel = (u16)horse_spine;
                } else if (!strcmp(nm, "HarnessRightBone")) {
                    s->harness_r = (s16)j;
                    if (horse_spine >= 0) skel = (u16)horse_spine;
                } else {
                    s->unmapped++;
                }
            }
        }
        s->entry_skel[j] = skel;
        memcpy(s->entry_inv[j], b < sh->bone_count ? inv + b * 12 : inv, sizeof(OskAnimMat34));
    }
    osk_heap_free(G.heap, s->raw);
    s->raw = NULL;
    s->state = SKIN_READY;
}

static void set_cancel_pending(void) {
    for (u32 i = 0; i < G.set_count; i++) {
        AnimSet *S = &G.sets[i];
        if (S->load_state == SL_FLIGHT) S->load_state = SL_NONE;
        for (int k = 0; k <= CLIP_COUNT; k++) {
            if (S->pend_sid[k]) {
                int c = osk_stream_cancel(S->pend_sid[k]);
                if (c == 1 || c < 0) {
                    if (c == 1) { free(S->pend[k]); S->pend[k] = NULL; }
                    S->pend_sid[k] = 0;
                }
            }
        }
        if (S->src_sid) {
            int c = osk_stream_cancel(S->src_sid);
            if (c == 1 || c < 0) {
                if (c == 1) { free(S->src_pend); S->src_pend = NULL; }
                S->src_sid = 0;
            }
        }
    }
    if (osk_stream_initialized()) {
        for (u32 spin = 0;; spin++) {
            int busy = 0;
            for (u32 i = 0; i < G.set_count && !busy; i++) {
                if (G.sets[i].src_sid) busy = 1;
                for (int k = 0; k <= CLIP_COUNT && !busy; k++)
                    if (G.sets[i].pend_sid[k]) busy = 1;
            }
            if (!busy) break;
            if (spin == 20000) OSK_LOGW("actors: set_cancel_pending still draining slow IO");
            osk_stream_pump(10000);
            osk_thread_sleep_us(100);
        }
    }
    for (u32 i = 0; i < G.set_count; i++) set_drop_pending(&G.sets[i]);
}

static void skin_data_done(void *user, OskStreamId id, OskResult r, void *dst, u32 size) {
    SkinSlot *s = (SkinSlot *)user;
    (void)dst; (void)size;
    if (s->sid != id) return;
    s->sid = 0;
    if (s->state != SKIN_DATA) return;
    if (r != OSK_OK) { skin_fail(s); return; }
    skin_parse(s);
}

static void skin_hdr_done(void *user, OskStreamId id, OskResult r, void *dst, u32 size) {
    SkinSlot *s = (SkinSlot *)user;
    (void)dst; (void)size;
    if (s->sid != id) return;
    s->sid = 0;
    if (s->state != SKIN_HDR) return;
    const OskPakEntry *e = osk_assets_find(s->key, NULL);
    if (r != OSK_OK || !e || s->hdr.magic != OSK_MESH_MAGIC || !(s->hdr.flags & OSK_MESH_F_SKINNED) ||
        s->hdr.vertex_format != OSK_VF_SKINNED || s->hdr.reserved[0] == 0 || s->hdr.reserved[0] >= e->size) {
        s->state = SKIN_FAILED;
        return;
    }
    s->skin_off = s->hdr.reserved[0];
    s->skin_size = e->size - s->skin_off;
    s->raw = (u8 *)osk_heap_alloc(G.heap, s->skin_size, 16);
    if (!s->raw) { s->state = SKIN_FAILED; return; }
    s->state = SKIN_DATA;
    s->sid = osk_stream_request_range(s->key, s->skin_off, s->raw, s->skin_size, 0x7ffffe00u, skin_data_done, s);
    if (!s->sid) {
        osk_heap_free(G.heap, s->raw);
        s->raw = NULL;
        s->state = SKIN_RETRY; /* stream pool full: re-issued by skin_pump */
    }
}

static void skin_issue_hdr(SkinSlot *s) {
    s->state = SKIN_HDR;
    memset(&s->hdr, 0, sizeof s->hdr);
    s->sid = osk_stream_request_range(s->key, 0, &s->hdr, sizeof s->hdr, 0x7ffffe00u, skin_hdr_done, s);
    if (!s->sid) s->state = SKIN_RETRY;
}

static void skin_cancel_pending(void) {
    for (u32 i = 0; i < SKIN_SLOTS; i++) {
        SkinSlot *s = &G.skins[i];
        if (s->state == SKIN_HDR || s->state == SKIN_DATA) s->state = SKIN_FAILED;
        if (s->sid) {
            int c = osk_stream_cancel(s->sid);
            if (c == 1 || c < 0) s->sid = 0;
        }
    }
    if (!osk_stream_initialized()) return;
    for (u32 spin = 0;; spin++) {
        int busy = 0;
        for (u32 i = 0; i < SKIN_SLOTS && !busy; i++)
            if (G.skins[i].sid) busy = 1;
        if (!busy) return;
        if (spin == 20000) OSK_LOGW("actors: skin_cancel_pending still draining slow IO");
        osk_stream_pump(10000);
        osk_thread_sleep_us(100);
    }
}

static s16 skin_acquire(u64 key, u8 set) {
    s16 free_i = -1;
    for (u32 i = 0; i < SKIN_SLOTS; i++) {
        SkinSlot *s = &G.skins[i];
        if (s->state != SKIN_FREE && s->key == key && s->set == set) { s->refs++; return (s16)i; }
        if (s->state == SKIN_FREE && free_i < 0) free_i = (s16)i;
    }
    int was_free = (free_i >= 0);
    if (free_i < 0) {  /* evict an unreferenced slot */
        for (u32 i = 0; i < SKIN_SLOTS && free_i < 0; i++) {
            SkinSlot *s = &G.skins[i];
            if (s->refs == 0 && !s->sid && (s->state == SKIN_READY || s->state == SKIN_FAILED)) {
                if (s->subs) osk_heap_free(G.heap, s->subs);
                if (s->entry_skel) osk_heap_free(G.heap, s->entry_skel);
                if (s->entry_inv) osk_heap_free(G.heap, s->entry_inv);
                if (s->jaw) osk_heap_free(G.heap, s->jaw);
                if (s->raw) osk_heap_free(G.heap, s->raw);
                memset(s, 0, sizeof *s);
                free_i = (s16)i;
            }
        }
    }
    if (free_i < 0) return -1;
    if (was_free) G.stats.skin_cache_used++;
    SkinSlot *s = &G.skins[free_i];
    memset(s, 0, sizeof *s);
    s->key = key;
    s->set = set;
    s->refs = 1;
    if (!osk_assets_find(key, NULL)) { s->state = SKIN_FAILED; return free_i; }
    skin_issue_hdr(s);
    return free_i;
}

static void skin_pump(void) {  /* re-issue requests refused by a full stream pool */
    for (u32 i = 0; i < SKIN_SLOTS; i++) {
        SkinSlot *s = &G.skins[i];
        if (s->state == SKIN_RETRY) skin_issue_hdr(s);
    }
}

/* ------------------------------------------------------------------ visibility */
static int sphere_visible(const OskFrameView *v, const f32 c[3], f32 r) {
    const f32 *m = v->view_proj;
    f32 cx = m[0] * c[0] + m[1] * c[1] + m[2] * c[2] + m[3];
    f32 cy = m[4] * c[0] + m[5] * c[1] + m[6] * c[2] + m[7];
    f32 cz = m[8] * c[0] + m[9] * c[1] + m[10] * c[2] + m[11];
    f32 cw = m[12] * c[0] + m[13] * c[1] + m[14] * c[2] + m[15];
    /* plane distances scaled by the row norms (conservative: |row| bound) */
    f32 nl = sqrtf((m[12] + m[0]) * (m[12] + m[0]) + (m[13] + m[1]) * (m[13] + m[1]) + (m[14] + m[2]) * (m[14] + m[2]));
    f32 nr = sqrtf((m[12] - m[0]) * (m[12] - m[0]) + (m[13] - m[1]) * (m[13] - m[1]) + (m[14] - m[2]) * (m[14] - m[2]));
    f32 nb = sqrtf((m[12] + m[4]) * (m[12] + m[4]) + (m[13] + m[5]) * (m[13] + m[5]) + (m[14] + m[6]) * (m[14] + m[6]));
    f32 nt = sqrtf((m[12] - m[4]) * (m[12] - m[4]) + (m[13] - m[5]) * (m[13] - m[5]) + (m[14] - m[6]) * (m[14] - m[6]));
    f32 nn = sqrtf(m[8] * m[8] + m[9] * m[9] + m[10] * m[10]);
    if (cw + cx < -r * nl || cw - cx < -r * nr || cw + cy < -r * nb || cw - cy < -r * nt) return 0;
    if (cz < -r * (nn > 0.f ? nn : 1.f) - 1.f) return 0; /* behind the near plane (z in [0,w]) */
    return 1;
}

/* any of the box (centre c, half h, both in w's space) in view; near enough (the planes one by one) */
static int box_visible(const OskFrameView *v, const f32 w[12], const f32 c[3], const f32 h[3]) {
    const f32 *m = v->view_proj;
    for (int p = 0; p < 5; p++) {
        f32 pl[4], at;
        for (int k = 0; k < 4; k++) {
            const f32 row = p < 4 ? (p & 1 ? -m[(p >> 1) * 4 + k] : m[(p >> 1) * 4 + k]) : m[8 + k];
            pl[k] = p < 4 ? m[12 + k] + row : row;
        }
        at = pl[0] * w[3] + pl[1] * w[7] + pl[2] * w[11] + pl[3];
        for (int k = 0; k < 3; k++) {
            const f32 n = pl[0] * w[k] + pl[1] * w[4 + k] + pl[2] * w[8 + k];
            at += n * c[k] + fabsf(n) * h[k];
        }
        if (at < 0.f) return 0;
    }
    return 1;
}

/* ------------------------------------------------------------------ spawn / despawn */
/* Ground under (x, y) near z_hint: the highest walkable surface (terrain or static collision: planks, bridges,
 * boardwalks, floors) found by a down ray from a step above the feet. The terrain height alone put actors standing on
 * walkways up to ~38 units into them (HOST ground audit 2026-12-09); it stays the fallback when no collision is hit
 * (statics not streamed yet). */
#define GROUND_STEP 48.f       /* probe start above the feet (step height + slope slack) */
/* Walkable ground: a step height as the player's, and faces as steep as the short ones he walks over (engine/game/player.c
 * bump_hit; hillsides over 47 degrees are not on the navmesh anyway):
 * steeper hits are walls / rails, and a static surface more than a step above the feet is a ledge, not a stair. */
#define ACTOR_STEP_HEIGHT 32.f
#define ACTOR_WALK_COS 0.6156615f /* cos 52 deg */
static f32 ground_any(const OskCollisionWorld *col, f32 x, f32 y, f32 z_hint, int *ok);
static f32 s_solid_at[2];
static int s_solid_ready;
void osk_actors_set_solid(const f32 *about) {
    s_solid_ready = about != NULL;
    if (about) s_solid_at[0] = about[0], s_solid_at[1] = about[1];
}
static int solid_here(f32 x, f32 y) {
    static int off = -1; /* OSK_NO_SETTLE=1: as it was without this (host, to compare) */
    if (off < 0) off = getenv("OSK_NO_SETTLE") != NULL;
    return s_solid_ready && !off && (G.loc.cell || (fabsf(x - s_solid_at[0]) < 3500.f && fabsf(y - s_solid_at[1]) < 3500.f));
}
static int ground_ray(const OskCollisionWorld *col, f32 x, f32 y, f32 top, f32 len, OskRayHit *out) {
    f32 o[3] = {x, y, top};
    for (int k = 0; k < 3 && osk_collision_floor(col, o, len, out); k++) { /* skip steep hits (rails, walls) */
        if (out->normal[2] >= ACTOR_WALK_COS) return 1;
        len -= o[2] - (out->point[2] - 1.f);
        o[2] = out->point[2] - 1.f;
        if (len <= 0.f) break;
    }
    return 0;
}
/* The room an actor's body takes (its skeleton's bounds, unscaled). */
static const OskBodyShape *body_of(const Actor *a) {
    AnimSet *S = &G.sets[a->set];
    if (!S->body.height) osk_body_shape(S->desc ? S->desc->skeleton : NULL, &S->body);
    return &S->body;
}
/* How far ahead of his middle he needs free: a step to the side or in a fight by his width (people: 22 + 2), `nose`:
 * strolling, by his length. */
static f32 body_clear(const Actor *a, int nose) {
    const OskBodyShape *b = body_of(a);
    return (b->radius + (nose ? b->half_len : 0.f)) * a->scale + 2.f;
}
/* The height obstacles are looked for at: a person's knee, lower for what is low. */
static f32 body_knee(const Actor *a) {
    const f32 h = 0.5f * body_of(a)->height;
    return (h < 24.f ? 24.f : h > 40.f ? 40.f : h) * a->scale;
}
/* Navigation suggests a path for a point. Validate the actual displacement
 * with the scaled body width, including on a navmesh route. Keep the width
 * for low creatures such as spiders, even when wider than they are tall.
 * Floor, ledge and hover handling stay with the movement mode. */
static int actor_sweep(const Actor *a, const OskCollisionWorld *col, f32 x, f32 y, OskSweepHit *hit, int climbing) {
    if (!col) return 0;
    const OskBodyShape *b = body_of(a);
    const f32 radius = b->radius * a->scale, height = b->height * a->scale;
    const OskCapsule cap = {radius, fmaxf(height, 2.f * radius)};
    const f32 motion[3] = {x - a->pos[0], y - a->pos[1], 0.f};
    const f32 limit = fminf(ACTOR_STEP_HEIGHT, height * 0.4f);
    if (climbing) return osk_actor_sweep_ascent(col, &cap, a->pos, motion, limit, osk_nav_over, hit);
    return osk_actor_sweep_wall(col, &cap, a->pos, motion, limit, hit);
}
static int actor_wall(const Actor *a, const OskCollisionWorld *col, f32 x, f32 y, OskSweepHit *hit) {
    return actor_sweep(a, col, x, y, hit, 0);
}

#include "actor/actor_terrain.inc.h"

/* Keep the part of a walk up to contact and slide the rest. Check the
 * adjusted motion too, since a second wall may meet the first at a corner. */
static int walk_wall(const Actor *a, const OskCollisionWorld *col, f32 *x, f32 *y) {
    OskSweepHit hit;
    if (!actor_wall(a, col, *x, *y, &hit)) return 0;
    const f32 dx = *x - a->pos[0], dy = *y - a->pos[1];
    const f32 nx = hit.normal[0], ny = hit.normal[1], n2 = nx * nx + ny * ny;
    if (n2 < 0.01f) return 1;
    const f32 into = (dx * nx + dy * ny) * (1.f - hit.t) / n2;
    const f32 sx = dx - into * nx, sy = dy - into * ny;
    if (sx * dx + sy * dy < 0.05f * (dx * dx + dy * dy)) return 1;
    const f32 tx = a->pos[0] + sx, ty = a->pos[1] + sy;
    if (actor_wall(a, col, tx, ty, NULL)) return 1;
    *x = tx, *y = ty;
    return 0;
}
static int nav_supports_z(f32 x, f32 y, f32 z) {
    if (!G.nav_ok) return 0;
    f32 p[3] = {x, y, z}, nz;
    return osk_nav_locate(p, &nz) && fabsf(nz - z) < 24.f;
}
/* What stands on a floor (a chair's rail, a basket, the beam along a wall) is no ground for who walks on that floor: the
 * navmesh runs on level under it. Skyrim's bodies push past such things, they do not climb them (Hadvar on the chair in
 * Alvor's house, one foot on its rail). Who is up there already stays (put on a crate). */
#define FLOOR_THING 17.f /* lower than this it may be a step */
static void floor_under(const OskCollisionWorld *col, f32 x, f32 y, f32 z_hint, OskRayHit *hit) {
    static const f32 kAt[4][2] = {{20.f, 0.f}, {-20.f, 0.f}, {0.f, 20.f}, {0.f, -20.f}};
    const f32 p[3] = {x, y, z_hint}, top = hit->point[2];
    f32 nz, n1;
    OskRayHit low;
    if (hit->terrain || !G.nav_ok || top < z_hint + 2.f || !osk_nav_locate(p, &nz) || top - nz < FLOOR_THING || fabsf(z_hint - nz) >= FLOOR_THING) return;
    for (int k = 0; k < 4; k++) { /* a stair or a ramp: not level */
        const f32 q[3] = {x + kAt[k][0], y + kAt[k][1], z_hint};
        if (osk_nav_locate(q, &n1) && fabsf(n1 - nz) > 4.f) return;
    }
    if (ground_ray(col, x, y, nz + 6.f, 11.f, &low) && !low.terrain) *hit = low;
    else if (G.loc.cell) hit->point[2] = nz, hit->normal[0] = hit->normal[1] = 0.f, hit->normal[2] = 1.f; /* (solid down to the floor) */
}
static f32 ground_z(const OskCollisionWorld *col, f32 x, f32 y, f32 z_hint, int *ok) {
    *ok = 0;
    if (!col) return z_hint;
    f32 tz = 0.f, tn[3];
    const int has_tz = osk_collision_terrain_height(col, x, y, &tz, tn);
    OskRayHit hit;
    if (ground_ray(col, x, y, z_hint + GROUND_STEP, GROUND_STEP + 256.f, &hit)) {
        if (!hit.terrain && hit.point[2] > z_hint + ACTOR_STEP_HEIGHT + 1.f) { /* a ledge above a step: what is under it */
            OskRayHit low;
            if (ground_ray(col, x, y, z_hint + ACTOR_STEP_HEIGHT, ACTOR_STEP_HEIGHT + 256.f, &low)) hit = low;
        }
        floor_under(col, x, y, z_hint, &hit);
        /* A non-terrain static surface buried below exterior terrain (e.g. milllogpile's underground base) is only
         * valid ground if navmesh actually runs at that lower height (a real sunken tunnel/stairwell). */
        if (hit.terrain || !has_tz || hit.point[2] >= tz - 16.f || tz - hit.point[2] >= 256.f ||
            nav_supports_z(x, y, hit.point[2])) {
            *ok = 1;
            return hit.point[2];
        }
    }
    if (has_tz) {
        if (tz <= z_hint + GROUND_STEP) { *ok = 1; return tz; }
        /* Buried beneath exterior terrain (e.g. loaded save or steep bank): recover onto the terrain or any deck on it. */
        if (tz - z_hint < 256.f && !nav_supports_z(x, y, z_hint)) {
            if (ground_ray(col, x, y, tz + GROUND_STEP, GROUND_STEP + 64.f, &hit) && hit.point[2] >= tz - 8.f) {
                *ok = 1;
                return hit.point[2];
            }
            *ok = 1;
            return tz;
        }
    }
    return z_hint;
}

/* A crack between a stair and its landing is no hole: is there a floor at this height within the width of a body? */
static int held(const OskCollisionWorld *col, f32 x, f32 y, f32 z) {
    static const f32 kAt[8][2] = {{18.f, 0.f}, {-18.f, 0.f}, {0.f, 18.f}, {0.f, -18.f}, {12.f, 12.f}, {-12.f, 12.f}, {12.f, -12.f}, {-12.f, -12.f}};
    OskRayHit hit;
    for (int k = 0; k < 8; k++)
        if (ground_ray(col, x + kAt[k][0], y + kAt[k][1], z + 32.f, 64.f, &hit)) return 1;
    return 0;
}
static OskSimActor *sim_of(const Actor *a);
static int bears(void *col, const f32 c[3]) {
    int ok = 0;
    const f32 z = ground_z((const OskCollisionWorld *)col, c[0], c[1], c[2], &ok);
    return ok && fabsf(z - c[2]) < 40.f;
}
/* Nobody stands on air: he drops, as Skyrim's gravity has it (guards a hand above Fort Dunstad's wall, a goat somebody's blow
 * took off a cliff). Who was on the way when the player came is wherever the straight line of his walk had got to, under a
 * roof or in a wall (Lami, in the air in her own hut; Dinya Balu over Riften's market): he goes to the nearest place of the
 * navmesh with a floor. */
#define FALL_FAR 170.f /* (the ledge a walk goes down by itself) */
typedef struct Storey { const OskCollisionWorld *col; f32 z; } Storey;
static int on_storey(void *user, const f32 c[3]) {
    const Storey *s = (const Storey *)user;
    return fabsf(c[2] - s->z) < GROUND_STEP && bears((void *)(uintptr_t)s->col, c);
}
static void settle(Actor *a, const OskCollisionWorld *col) {
    if (a->fall_v > 0.f || a->hover > 0.f || a->swimming || a->km_on || a->kb_t > 0.f || !solid_here(a->pos[0], a->pos[1]) ||
        G.sets[a->set].set_flags & (OSK_ASET_FLOAT | OSK_ASET_SWIM | OSK_ASET_DRAGON)) return;
    OskRayHit hit;
    const int below = ground_ray(col, a->pos[0], a->pos[1], a->pos[2] + GROUND_STEP, GROUND_STEP + 4096.f, &hit);
    const f32 gap = below ? a->pos[2] - hit.point[2] : 1e9f;
    if (gap <= GROUND_STEP || held(col, a->pos[0], a->pos[1], a->pos[2])) return;
    f32 at[3];
    const int led = sim_of(a) || a->q_moved;
    Storey here = {col, a->pos[2]};
    if (gap > FALL_FAR && !a->combat &&
        (led ? (G.loc.cell && osk_nav_footing(a->home, 256.f, bears, (void *)(uintptr_t)col, at)) || /* (indoors he has arrived: not up in the loft) */
                   osk_nav_footing(a->pos, 512.f, bears, (void *)(uintptr_t)col, at) || osk_nav_footing(a->home, 1024.f, bears, (void *)(uintptr_t)col, at)
             : G.loc.cell && osk_nav_footing(a->pos, 160.f, on_storey, &here, at))) { /* (who strolls stopped a foot over the edge: he keeps to his storey) */
        int ok = 0;
        at[2] = ground_z(col, at[0], at[1], at[2], &ok);
        OSK_LOGI("actor: %08x stood on nothing at %.0f %.0f %.0f, put down at %.0f %.0f %.0f", (unsigned)a->ref_id, (double)a->pos[0], (double)a->pos[1],
                 (double)a->pos[2], (double)at[0], (double)at[1], (double)at[2]);
        memcpy(a->pos, at, sizeof at);
        a->on_terrain = 1;
    } else if (below) {
        OSK_LOGI("actor: %08x stood on nothing at %.0f %.0f %.0f, falls %.0f", (unsigned)a->ref_id, (double)a->pos[0], (double)a->pos[1], (double)a->pos[2], (double)gap);
        if (a->visible) a->fall_v = 1.f;
        else a->pos[2] = hit.point[2], a->on_terrain = 1;
    }
}
/* Who was placed beside the navmesh, inside a wall, comes out onto it (Skyrim: Snow Veil Sanctum's archer 00020a54 stands 185
 * units from where the record has him, Mzinchaleft's falmer too; the dead stay). Here he shot at the player from in there, and
 * nobody could get at him. Asked in a fight only: who lies in wait beside it has got up by then. */
static void out_of_wall(Actor *a, const OskCollisionWorld *col) {
    const f32 hx = a->pos[0] - a->home[0], hy = a->pos[1] - a->home[1];
    f32 z, at[3];
    if (!G.loc.cell || hx * hx + hy * hy > 64.f * 64.f || a->swimming || a->km_on || a->kb_t > 0.f || osk_nav_locate(a->pos, &z) ||
        G.sets[a->set].set_flags & (OSK_ASET_FLOAT | OSK_ASET_SWIM | OSK_ASET_DRAGON) || !osk_nav_footing(a->pos, 320.f, bears, (void *)(uintptr_t)col, at)) return;
    int ok = 0;
    at[2] = ground_z(col, at[0], at[1], at[2], &ok);
    OSK_LOGI("actor: %08x stood beside the map at %.0f %.0f %.0f, goes on from %.0f %.0f %.0f", (unsigned)a->ref_id, (double)a->pos[0], (double)a->pos[1],
             (double)a->pos[2], (double)at[0], (double)at[1], (double)at[2]);
    memcpy(a->pos, at, sizeof at);
    a->on_terrain = 1;
}
/* Something overhead and walls on nearly every side, where the navmesh has nothing: inside a rock. A blow or a step in a fight took him under its open
 * edge (Hern of Half-Moon Mill, in the cliff behind it, dead to the world and alive for the contract on him). */
static int shut_in(const OskCollisionWorld *col, const f32 p[3]) {
    const f32 o[3] = {p[0], p[1], p[2] + 90.f}, up[3] = {0.f, 0.f, 1.f};
    OskRayHit hit;
    if (!osk_collision_raycast(col, o, up, 1500.f, &hit)) return 0;
    int open = 0;
    for (int k = 0; k < 8 && open < 3; k++) {
        const f32 d[3] = {sinf((f32)k * 0.7853982f), cosf((f32)k * 0.7853982f), 0.f};
        open += !osk_collision_raycast(col, o, d, 900.f, &hit);
    }
    return open < 3;
}
/* Who fell off a bridge onto a beam above the floor gets down from it. The navmesh knows no way from there, and he stood out
 * of everybody's reach for good (Kolskeggr Mine's Briarheart, 217 above the floor). Asked four times a second in a fight. */
static void off_perch(Actor *a, const OskCollisionWorld *col) {
    f32 at[3], z;
    if (a->swimming || a->km_on || a->kb_t > 0.f || a->fall_v > 0.f || a->hover > 0.f || G.sets[a->set].set_flags & (OSK_ASET_FLOAT | OSK_ASET_SWIM | OSK_ASET_DRAGON) ||
        osk_nav_over(a->pos, NULL) || !((osk_nav_footing(a->pos, 320.f, bears, (void *)(uintptr_t)col, at) && at[2] <= a->pos[2] - 130.f) ||
                                        (!osk_nav_locate(a->pos, &z) && shut_in(col, a->pos) && osk_nav_footing(a->pos, 700.f, bears, (void *)(uintptr_t)col, at)))) {
        a->perch = 0;
        return;
    }
    if (++a->perch < 12u) return;
    int ok = 0;
    a->perch = 0;
    at[2] = ground_z(col, at[0], at[1], at[2], &ok);
    OSK_LOGI("actor: %08x gets down from %.0f %.0f %.0f to %.0f %.0f %.0f", (unsigned)a->ref_id, (double)a->pos[0], (double)a->pos[1], (double)a->pos[2],
             (double)at[0], (double)at[1], (double)at[2]);
    memcpy(a->pos, at, sizeof at);
    a->on_terrain = 1;
}
/* Who was put on the bare land before the city built over it had streamed in stood in it, his head and shoulders over Whiterun's
 * streets, for as long as the player was there (#153): the floor above is out of reach of a step's probe. He comes up to it when the
 * navmesh runs there, none runs about him (who has stepped off it under a bridge is all right), and it is solid. */
#define SUNK_FAR 280.f
static int level_with(void *at, const f32 c[3]) { return fabsf(c[2] - ((const f32 *)at)[2]) < GROUND_STEP; }
static void dig_out(Actor *a, const OskCollisionWorld *col) {
    f32 z;
    if (a->fall_v > 0.f || a->hover > 0.f || a->swimming || a->km_on || a->kb_t > 0.f || !G.nav_ok || !solid_here(a->pos[0], a->pos[1]) ||
        G.sets[a->set].set_flags & (OSK_ASET_FLOAT | OSK_ASET_SWIM | OSK_ASET_DRAGON)) return;
    if (osk_nav_over(a->pos, &z) && fabsf(z - a->pos[2]) < GROUND_STEP) return;
    const f32 up[3] = {a->pos[0], a->pos[1], a->pos[2] + 0.5f * SUNK_FAR};
    if (!osk_nav_over(up, &z) || z < a->pos[2] + GROUND_STEP || z > a->pos[2] + SUNK_FAR) return;
    const f32 at[3] = {a->pos[0], a->pos[1], z};
    f32 near[3];
    if (!bears((void *)(uintptr_t)col, at) || osk_nav_footing(a->pos, 300.f, level_with, a->pos, near)) return;
    int ok = 0;
    z = ground_z(col, at[0], at[1], at[2], &ok);
    OSK_LOGI("actor: %08x was sunk in the ground at %.0f %.0f %.0f, comes up %.0f", (unsigned)a->ref_id, (double)a->pos[0], (double)a->pos[1], (double)a->pos[2],
             (double)(z - a->pos[2]));
    a->pos[2] = z;
    a->on_terrain = 1;
}
static void fall_step(Actor *a, const OskCollisionWorld *col, f32 dt) {
    OskRayHit hit;
    a->fall_v += 1.35f * 686.7f * dt; /* (as the player falls, player.c air_move) */
    const f32 z = a->pos[2] - a->fall_v * dt;
    if (a->furn_state || a->combat_dead || a->q_dir >= 2 || !solid_here(a->pos[0], a->pos[1]) ||
        !ground_ray(col, a->pos[0], a->pos[1], a->pos[2] + GROUND_STEP, GROUND_STEP + 4096.f, &hit)) a->fall_v = 0.f;
    else if (z <= hit.point[2]) a->pos[2] = hit.point[2], a->fall_v = 0.f, a->on_terrain = 1;
    else a->pos[2] = z;
}

static OskSimActor *sim_of(const Actor *a) { return a->sim >= 0 ? &G.sims[a->sim] : NULL; }

static s16 sim_index(u32 ref) {
    if (!G.asch) return -1;
    const OskRecActorSched *r = (const OskRecActorSched *)osk_rec_find(G.asch, ref);
    if (!r) return -1;
    const OskRecTableHeader *h = (const OskRecTableHeader *)G.asch;
    u32 i = (u32)(((const u8 *)r - ((const u8 *)G.asch + h->rows_offset)) / sizeof(OskRecActorSched));
    return i < G.sim_count && G.sims[i].row ? (s16)i : (s16)-1;
}

static int sim_wake(u32 i, int now);
static int sim_skip_cb(void *user, u32 ref);
static int sim_visible(void *user, const f32 pos[3]);
static void sims_wake(u32 per_frame);
static s16 sim_index_wake(u32 ref) {
    const OskRecActorSched *r = G.asch ? (const OskRecActorSched *)osk_rec_find(G.asch, ref) : NULL;
    if (r) {
        const u32 i = (u32)(r - (const OskRecActorSched *)((const u8 *)G.asch + ((const OskRecTableHeader *)G.asch)->rows_offset));
        if (i < G.sim_count) sim_wake(i, 0);
    }
    return sim_index(ref);
}

static void reserve_drop(Actor *a);
/* A1 (defined at the end of the file) */
static void talk_behave(Actor *a, f32 dt);
static void look_apply(const AnimSet *S, OskAnimMat34 *m, f32 yaw, f32 pitch, f32 base);
static void foot_ik_apply(const AnimSet *S, OskAnimMat34 *m, const f32 dz[2], f32 pelvis_dz, const f32 n[2][3]);
static void quad_foot_ik_apply(const AnimSet *S, OskAnimMat34 *m, const f32 qdz[4], f32 pelvis_dz);
static void hand_ik_apply(const AnimSet *S, OskAnimMat34 *m, const Actor *a);
static void capsule_from_pose(Actor *a, const AnimSet *S);
static void armor_map_build(void);
static int ref_dead(u32 ref);
static u32 sched_allow(void);
static void fol_release(Actor *a);
static void fol_ref_state(u32 ref, OskActorRefState *st);
static int fol_follows(u32 ref);
static void fol_arrived(void);
static void followers_step(const f32 player[3]);
static void veils_step(f32 dt);
static const OskRagdollDef *rag_def_of(const AnimSet *S);
static f32 clampf(f32 v, f32 lo, f32 hi);

static void rag_drop(Actor *a) {
    if (a->rag_slot) G.rag_used[a->rag_slot - 1] = 0;
    a->rag_slot = 0;
}

static void fade_drop(Actor *a) {
    if (a->fade) __atomic_store_n(&G.fade_used[a->fade - 1], 0, __ATOMIC_RELEASE);
    a->fade = 0;
}
static void sever_drop(Actor *a) {
    if (!a->sever) return;
    struct Sever *sv = &G.sever[a->sever - 1];
    if (sv->phys) osk_phys_remove(sv->phys);
    sv->used = 0, sv->phys = 0;
    a->sever = 0;
}
/* Where an unscheduled actor was: one slot each, a new one takes the oldest slot. */
static void remember(u32 ref, u32 world, u32 cell, const f32 pos[3], f32 heading) {
    for (u32 k = 0; k < REMEMBER; k++)
        if (G.remember[k].ref == ref) G.remember[k].ref = 0;
    Remember *r = &G.remember[G.remember_next++ % REMEMBER];
    r->ref = ref, r->world = cell ? 0 : world, r->cell = cell;
    memcpy(r->pos, pos, sizeof r->pos);
    r->heading = heading;
    r->stood = r->place = 0;
}
/* Whether that place is one here. Who has been out in the hold and was sent home since then is not at those coordinates in the
 * room: Faralda, back from the bridge, stood 150,000 units outside the Hall of Countenance and nobody could talk to her. */
static int remembered_here(const Remember *r, const f32 placed[3]) {
    if (r->cell || r->world) {
        if (r->cell != G.loc.cell) return 0;
        if (r->cell || r->world == G.loc.world) return 1;
    }
    return hypotf(r->pos[0] - placed[0], r->pos[1] - placed[1]) < (G.loc.cell ? 16000.f : 60000.f); /* (a town's own world has the hold's coordinates) */
}

static void ref_state(u32 ref_id, OskActorRefState *st);
static int ref_state_here(const OskActorRefState *st);
static void went_on(Actor *a, int by_door) {
    /* A script puts somebody down once, and from there his day goes on: who has walked off, or gone through a door, is where he went and
     * not where he was put. (The place held for good: after the funeral at Falkreath the priest and the parents of the dead girl went
     * home, and stood at the grave again as soon as they were through the door, every few seconds, for ever.) */
    if (!a->active || !a->q_moved || a->sim < 0 || a->q_dir || a->combat_dead || a->bl_on || !G.went_on_fn) return;
    OskActorRefState st;
    ref_state(a->ref_id, &st);
    if (!ref_state_here(&st) || st.place != a->q_place || (!by_door && (a->entry < 0 || hypotf(a->pos[0] - st.pos[0], a->pos[1] - st.pos[1]) < 512.f))) return;
    G.went_on_fn(G.went_on_user, a->ref_id);
    a->q_moved = 0;
}
static void actor_release(Actor *a) {
    went_on(a, 0);
    fol_release(a);
    fade_drop(a);
    rag_drop(a);
    sever_drop(a);
    reserve_drop(a);
    if (a->nav_ticket) osk_nav_cancel(a->nav_ticket);
    if (a->cnav_ticket) osk_nav_cancel(a->cnav_ticket);
    a->cnav_ticket = 0;
    if (a->furn_state >= FS_ENTER && !a->combat_dead) { /* despawned while using furniture: the low state stands up at the marker */
        memcpy(a->pos, a->furn_from, sizeof a->pos);
        a->heading = a->furn_from_h;
    }
    for (u32 m = 0; m < a->mesh_count; m++) {
        if (a->res[m]) osk_res_release(a->res[m]);
        if (a->skin[m] >= 0 && G.skins[a->skin[m]].refs) G.skins[a->skin[m]].refs--;
    }
    for (u32 k = 0; k < a->attach_count; k++)
        if (a->att_res[k]) osk_res_release(a->att_res[k]);
    if (a->bow_res) osk_res_release(a->bow_res), a->bow_res = 0;
    props_drop(a);
    OskSimActor *sm = sim_of(a);
    if (sm) { /* the low simulation takes over where the actor stands */
        if (a->q_moved) sm->flags |= OSK_SIM_F_QMOVED;
        memcpy(sm->pos, a->pos, sizeof sm->pos);
        sm->heading = a->heading;
        sm->loc = G.loc;
        sm->slot = 0;
        if (a->active && G.last_eval_hour >= 0.f) sm->last_hour = G.hour; /* (his time out there begins now) */
    } else if (a->active) {
        remember(a->ref_id, G.loc.world, G.loc.cell, a->pos, a->heading);
    }
    OskAnimMat34 *model = a->model;
    OskAnimMat34 *pal_cache = a->pal_cache;
    f32(*hist)[12] = a->rag_hist;
    G.actor_refs[a - G.actors] = 0;
    memset(a, 0, sizeof *a);
    a->model = model;
    a->pal_cache = pal_cache;
    a->rag_hist = hist;
    a->sim = -1;
    a->furn_res = -1;
    a->qi_slot = -1; /* T-INTROVIS */
}

static void apply_entry(Actor *a, int entry);

/* Q3: quest state of a ref (enable -1 when no callback / nothing set). */
static void ref_state(u32 ref_id, OskActorRefState *st) {
    memset(st, 0, sizeof *st);
    st->enable = -1;
    if (G.ref_fn) G.ref_fn(G.ref_user, ref_id, st);
    fol_ref_state(ref_id, st); /* a follower that came along through a load door */
    for (u32 k = 0; k < G.force_enable_n; k++)
        if (G.force_enable[k] == ref_id && st->enable != 1) st->enable = 0; /* T-CHARS4 debug: OSK_ACTOR_ENABLE */
}
static int ref_state_here(const OskActorRefState *st) { /* moved into the current location */
    return st->moved && (G.loc.cell ? st->cell == G.loc.cell : !st->cell && st->world == G.loc.world);
}
/* issue #10: package conditions / destinations through actor/schedule's hooks */
static struct { int (*busy)(void *user, u32 ref); void *busy_user; OskActorPackCondFn cond; void *cond_user; OskActorPackTargetFn target; void *target_user; OskActorRefMovedFn moved; void *moved_user; OskActorRoundFn round; void *round_user; OskActorPackMayFn may; void *may_user; } s_pack;
static int pack_cond_tramp(void *u, u32 pack, u32 ref) { (void)u; return s_pack.cond ? s_pack.cond(s_pack.cond_user, pack, ref) : -1; }
static int pack_target_tramp(void *u, u32 pack, u32 ref, OskSchedLoc *loc, f32 pos[3]) {
    (void)u;
    u32 w = 0, c = 0;
    if (!s_pack.target || !s_pack.target(s_pack.target_user, pack, ref, &w, &c, pos)) return 0;
    loc->world = w;
    loc->cell = w ? 0u : c;
    return 1;
}
static int ref_moved_tramp(void *u, u32 ref, OskSchedLoc *loc, f32 pos[3]) {
    (void)u;
    return s_pack.moved ? s_pack.moved(s_pack.moved_user, ref, &loc->world, &loc->cell, pos) : 0;
}
static int ref_busy_tramp(void *u, u32 ref) { (void)u; return s_pack.busy && s_pack.busy(s_pack.busy_user, ref); }
static void pack_hooks_apply(void) {
    OskSchedHooks h = {s_pack.cond ? pack_cond_tramp : NULL, s_pack.target ? pack_target_tramp : NULL, s_pack.moved ? ref_moved_tramp : NULL, s_pack.busy ? ref_busy_tramp : NULL, NULL};
    osk_sched_set_hooks(h.cond || h.target || h.moved || h.busy ? &h : NULL);
    G.last_eval_hour = -100.f; /* re-place everyone with the new rules */
}
void osk_actors_set_cond_fn(OskActorPackCondFn fn, void *user) {
    s_pack.cond = fn;
    s_pack.cond_user = user;
    pack_hooks_apply();
}
void osk_actors_set_pack_target_fn(OskActorPackTargetFn fn, void *user) {
    s_pack.target = fn;
    s_pack.target_user = user;
    pack_hooks_apply();
}

void osk_actors_set_ref_moved_fn(OskActorRefMovedFn fn, void *user) {
    s_pack.moved = fn;
    s_pack.moved_user = user;
    pack_hooks_apply();
}
void osk_actors_set_busy_fn(int (*fn)(void *user, u32 ref), void *user) {
    s_pack.busy = fn;
    s_pack.busy_user = user;
    pack_hooks_apply();
}
void osk_actors_set_pack_may_fn(OskActorPackMayFn fn, void *user) { s_pack.may = fn, s_pack.may_user = user; }
void osk_actors_set_round_fn(OskActorRoundFn fn, void *user) { s_pack.round = fn, s_pack.round_user = user; }
void osk_actors_set_held_fn(int (*fn)(void *user, u32 ref), void *user) { G.held_fn = fn, G.held_user = user; }
void osk_actors_set_went_on_fn(void (*fn)(void *user, u32 ref), void *user) { G.went_on_fn = fn, G.went_on_user = user; }
void osk_actors_set_ref_state_fn(OskActorRefStateFn fn, void *user) {
    G.ref_fn = fn;
    G.ref_user = user;
}

/* What hangs from a node of the skeleton (AK_*). */
static int arm_kind_of(u32 bone_hash) {
    static const char *const kNode[6] = {"WeaponSword", "WeaponDagger", "WeaponAxe", "WeaponMace", "WeaponBack", "WeaponBow"};
    static u32 h[6];
    if (!h[0]) for (int i = 0; i < 6; i++) h[i] = osk_anim_name_hash(kNode[i]);
    for (int i = 0; i < 6; i++) if (h[i] == bone_hash) return i < 4 ? AK_1H : i == 4 ? AK_2H : AK_BOW;
    return AK_NONE;
}
/* An NPC_'s weapon, shield and ammunition (ATTA: 4 words each). */
static const u32 *held_list(u32 npc, u32 *n) {
    const OskRecList *l = G.atta ? (const OskRecList *)osk_rec_find(G.atta, npc) : NULL;
    *n = l ? l->count : 0;
    return l ? osk_rec_list(G.atta, *l, 4) : NULL;
}
/* ... of a placement: its own NPC_'s row when it carries other things than the one it looks like (Krosis's staff). */
static const u32 *held_of(u32 ref, u32 base, u32 npc, u32 *n) {
    for (u32 i = 0; i < g_ndyn; i++)
        if (g_dyn[i].ref == ref && g_dyn[i].own) base = g_dyn[i].own;
    const u32 *h = base && base != npc ? held_list(base, n) : NULL;
    return h ? h : held_list(npc, n);
}
/* Whether the weapon takes both hands: the shield of its outfit stays off then. */
static int held_both(const u32 *al, u32 n) {
    for (u32 i = 0; i < n; i++) {
        const int kind = arm_kind_of(al[i * 4 + 2]);
        if (kind) return kind != AK_1H;
    }
    return 0;
}
static const OskAnimClip *combat_clip(const Actor *a, const AnimSet *S, f32 *t, f32 *end);
/* The staff in its hand leaves no room for the weapon it fights with (a draugr's staff is in the left: a sword stays). */
static int staff_takes_hand(const Actor *a) {
    return a->arm_kind != AK_1H || mag_hand(&G.sets[a->set], MCS_STAFF, 0);
}
/* What an archer's string does (OSK_BOW_*), and *t in the time of the human archer's clips (a draugr draws in its own). */
static int bow_state(const Actor *a, f32 *t) {
    if (a->arm_kind == AK_XBOW) { /* spanned, but for the shot and the reload after it: one clip */
        const AnimSet *S = &G.sets[a->set];
        f32 end = 0.f;
        *t = a->combat_t;
        return a->combat == 3 && !a->combat_dead && a->arm_out && combat_clip(a, S, t, &end) == &S->clip[ARM_CLIP(AK_XBOW, AC_ATK2)] ? OSK_BOW_RELEASE : OSK_BOW_REST;
    }
    const AnimSet *S = &G.sets[a->set];
    const int draw = ARM_CLIP(AK_BOW, AC_ATK1);
    f32 end = 0.f;
    *t = a->combat_t;
    if (a->combat != 3 || a->combat_dead || !a->arm_out || a->arm_kind != AK_BOW || !S->have[draw]) return OSK_BOW_REST;
    const OskAnimClip *c = combat_clip(a, S, t, &end);
    if (c == &S->clip[draw]) return *t *= S->clip[draw].duration > 0.f ? OSK_BOW_DRAW_S / S->clip[draw].duration : 1.f, OSK_BOW_DRAW;
    return c == &S->clip[draw + 1] ? OSK_BOW_RELEASE : OSK_BOW_REST;
}
static int att_seen(const Actor *a, u32 k) {
    f32 t;
    if (a->att_role[k] == AT_STAFF) return a->staff_out;
    if (a->att_role[k] == AT_TORCH) return a->torch_out;
    if (a->staff_out && a->arm_kind && (int)k == a->arm_att && staff_takes_hand(a)) return 0; /* the hand has the staff */
    if (a->att_role[k] == AT_ARROW) { /* arrowAttach to arrowRelease */
        const int st = bow_state(a, &t);
        if (a->arm_kind == AK_XBOW) return a->arm_out && !a->combat_dead && (st == OSK_BOW_REST || t < OSK_XBOW_FLIES_S || t >= OSK_XBOW_BOLT_S);
        return (st == OSK_BOW_DRAW && t >= OSK_BOW_ARROW_S) || (st == OSK_BOW_RELEASE && t < OSK_BOW_FLIES_S);
    }
    return k + 1 != a->shield_att || a->shield_up;
}
/* The bow of an archer who draws it: its bending mesh and *pal, its bones. 0: as it hangs, stiff. */
static OskGpuMesh att_bow(const Actor *a, u32 k, const OskResSubmeshInfo **subs, u32 *n, const f32 **pal) {
    f32 t;
    if (!a->bow || !a->bow_res || (int)k != a->arm_att || a->dist > 3000.f) return 0;
    const int st = bow_state(a, &t);
    if ((st == OSK_BOW_REST && !(a->arm_kind == AK_XBOW && a->arm_out)) || !att_seen(a, k)) return 0;
    const OskGpuMesh g = osk_res_mesh_draw_info(a->bow_res, subs, n, NULL);
    return g && (*pal = osk_bow_palette(a->bow, (OskBowState)st, t, 0.f)) != NULL ? g : 0;
}
static OskActorArrowsFn s_arrows_fn;
void osk_actors_set_arrows_fn(OskActorArrowsFn fn) { s_arrows_fn = fn; }
static void att_add(Actor *a, u64 key, int bone, u8 role) {
    if (!key || bone < 0 || a->attach_count >= MAX_ATTACH || !osk_assets_find(key, NULL)) return;
    a->att_res[a->attach_count] = osk_res_mesh_acquire(key, 1.0f);
    a->att_role[a->attach_count] = role;
    a->att_bone[a->attach_count++] = (u16)bone;
}
/* The things ATTA names no node for: arrows and a staff. */
static void att_loose(Actor *a, const AnimSet *S, const u32 *al, u32 n) {
    for (u32 i = 0; i < n && !S->arm_built_in; i++) {
        const u64 key = (u64)al[i * 4] | ((u64)al[i * 4 + 1] << 32);
        if (al[i * 4 + 2] || !al[i * 4 + 3]) continue;
        if (key) att_add(a, key, mag_hand(S, MCS_STAFF, 0) || S->off_bone < 0 ? S->hand_bone : S->off_bone, AT_STAFF);
        else if (SHOOTS(a->arm_kind) && s_arrows_fn) {
            u64 quiver = 0, arrow = 0;
            s_arrows_fn(al[i * 4 + 3], &quiver, &arrow);
            att_add(a, quiver, osk_anim_skeleton_find(&S->skel, osk_anim_name_hash("QUIVER")), AT_QUIVER);
            const int magic = a->arm_kind == AK_XBOW ? osk_anim_skeleton_find(&S->skel, osk_anim_name_hash("NPC R MagicNode [RMag]")) : -1;
            att_add(a, arrow, magic >= 0 ? magic : S->hand_bone, AT_ARROW);
        }
    }
}
/* A staff is out while there is a fight and nothing else to fight it with, else while it is used. */
static void staff_step(Actor *a, f32 dt) {
    int has = 0;
    for (u32 k = 0; k < a->attach_count; k++) has |= a->att_role[k] == AT_STAFF;
    if (!has || a->combat_dead || (a->q_dir && a->q_unarmed)) { a->staff_out = 0, a->staff_w = 0.f; return; }
    const int cast = a->cast_t > 0.f && (a->mc_flags & OSK_ASPELL_F_STAFF), fights = a->combat_reach > 0.f || a->q_drawn;
    const int kept = G.sets[a->set].mag_fam == MF_PRIEST; /* (never out of its hand: it has nowhere else to go) */
    if (kept || cast || (!a->arm_kind && fights)) a->staff_out = 1, a->staff_rest = 0.f;
    else if (a->staff_out && (a->staff_rest += dt) > (a->arm_kind ? 0.5f : 4.f)) a->staff_out = 0;
    const f32 step = dt / 0.3f; /* its pose comes in with it, a priest's when the fight begins */
    if (!a->staff_out) a->staff_w = 0.f;
    else if (kept && !fights && !cast) a->staff_w = a->staff_w > step ? a->staff_w - step : 0.f;
    else a->staff_w = a->staff_w + step < 1.f ? a->staff_w + step : 1.f;
}
static OskActorTorchFn s_torch_fn;
void osk_actors_set_torch_fn(OskActorTorchFn fn) { s_torch_fn = fn; }
/* The torch: wanted or not every few seconds, in the left hand while nothing else is. */
static void torch_step(Actor *a, AnimSet *S, f32 dt) {
    if (!s_torch_fn || !(S->set_flags & OSK_ASET_HUMAN) || S->off_bone < 0 || a->shield) return;
    if ((a->torch_t -= dt) <= 0.f && !a->combat_dead) {
        u64 mesh = 0;
        a->torch_t = OSK_TORCH_EVERY;
        u32 base = a->npc_id; /* (not whom one made by a script borrows the look of) */
        for (u32 i = 0; i < g_ndyn; i++) if (g_dyn[i].ref == a->ref_id && g_dyn[i].own) base = g_dyn[i].own;
        a->torch = s_torch_fn(a->ref_id, base, a->pos, &mesh);
        int has = 0;
        for (u32 k = 0; k < a->attach_count; k++) has |= a->att_role[k] == AT_TORCH;
        if (a->torch && !has) att_add(a, mesh, S->off_bone, AT_TORCH);
        if (a->torch && !S->tor_idle.key) S->tor_idle.key = osk_path_key("meshes/actors/character/animations/tor_idle.hkx");
    }
    const int busy = a->combat_dead || a->bl_on || a->swimming || a->staff_out || (a->mc_on && !a->mc_hand) || a->furn_state || a->qi_slot >= 0 ||
                     (a->arm_out && a->arm_kind != AK_1H);
    a->torch_out = a->torch && !busy && lazy_clip(S, &S->tor_idle) != NULL;
    const f32 step = dt / 0.3f;
    a->torch_w = !a->torch_out ? 0.f : a->torch_w + step < 1.f ? a->torch_w + step : 1.f;
}
static void torch_pose(const Actor *a, const AnimSet *S, OskAnimPose *pa, OskAnimPose *pb) {
    if (!a->torch_out || !S->tor_idle.ok) return;
    osk_anim_pose_bind(&S->skel, pb);
    osk_anim_sample(&S->tor_idle.clip, osk_anim_time(&S->tor_idle.clip, a->t_idle, 1), pb);
    arm_toward(S, pa, pb, mc_smooth(a->torch_w), 1);
}
static int is_shield(u32 slots) { return osk_look_is_shield(slots); }
static OskActorSkinFn s_skin_fn;
static void *s_skin_user;
void osk_actors_set_skin_fn(OskActorSkinFn fn, void *user) { s_skin_fn = fn, s_skin_user = user; }
static void mesh_add(Actor *a, u64 key, u32 slots, u32 arma) { /* (there is room) */
    const u32 m = a->mesh_count++;
    const u32 look = s_skin_fn && slots & 0x1BCu ? s_skin_fn(s_skin_user, a->race, a->female) : 0; /* what bares a chest, arms, hands, legs, feet */
    a->res[m] = osk_res_mesh_acquire_as(key, look, 1.0f);
    a->skin[m] = skin_acquire(key, a->set);
    a->mesh_slots[m] = slots, a->mesh_arma[m] = arma;
    osk_body_clip_begin(&a->clip[m], key);
}
/* The meshes of somebody the game dressed: the skin nothing covers, what is worn, the head (the order of 'NPCA'). */
static u32 person_meshes(const OskRecNpcLook *B, const OskActorPerson *p, u32 (*out)[4], u32 cap, u32 *head_at) {
    const u32 *bl = osk_rec_list(G.body, B->meshes, 4);
    const u32 head = osk_look_head_first(B->flags, B->meshes.count);
    u32 n = 0;
    for (u32 i = 0; i < head && n < cap; i++) { /* a body in one piece gives way to what covers the body, not to a helmet */
        const u32 s = bl[i * 4 + 2];
        if (s & 4u ? p->covered & 4u : s & p->covered & 0x8Du) continue;
        memcpy(out[n++], bl + i * 4, 16);
    }
    for (u32 i = 0; i < p->worn_n && n < cap; i++) memcpy(out[n++], p->worn[i], 16);
    *head_at = n;
    for (u32 i = head; i < B->meshes.count && n < cap; i++) memcpy(out[n++], bl + i * 4, 16);
    return n;
}
/* A person's clothes are the ones it came in: of what scripts put on it, what goes over them, in places nothing else has. */
static void body_extras(const Actor *a, OskActorBody *b, u32 own) {
    u32 taken = a->covered | 0x7u, n = 0; /* (the head, its hair and the body are always there) */
    for (u32 m = 0; m < own; m++) taken |= a->mesh_slots[m];
    for (u32 i = 0; i < b->pieces && i < OSK_ACTOR_PIECES; i++)
        if (!(b->piece[i][2] & taken) && !is_shield(b->piece[i][2])) memmove(b->piece[n++], b->piece[i], sizeof b->piece[0]);
    b->pieces = n, b->covered = b->events = 0;
}
/* What scripts have made of a creature's body so far, and put on a person. */
static void body_state(Actor *a) {
    const AnimSet *S = &G.sets[a->set];
    if (!G.body_fn) return;
    static OskActorBody b; /* (main thread) */
    memset(&b, 0, sizeof b);
    b.female = a->female;
    G.body_fn(G.body_user, a->ref_id, a->race, &b);
    const u32 own = a->body_first ? a->body_first : a->mesh_count;
    if (S->armed && !S->arm_built_in) body_extras(a, &b, own);
    if (!b.pieces && !b.covered && !b.events && !a->body_first) return;
    u32 had = 0;
    for (u32 i = 0; i < b.pieces && i < OSK_ACTOR_PIECES; i++) {
        u32 m = b.female == a->female ? 0 : own; /* (its own are a man's: the player as a vampire lord may be a woman) */
        while (m < a->mesh_count && a->mesh_arma[m] != b.piece[i][3]) m++;
        if (m == a->mesh_count) {
            const u64 key = (u64)b.piece[i][0] | (u64)b.piece[i][1] << 32;
            if (m >= MAX_MESHES || !osk_assets_find(key, NULL)) continue; /* (the dragon's last armour has nothing to show: it hides) */
            mesh_add(a, key, b.piece[i][2], b.piece[i][3]);
        }
        if (m >= own) a->body_first = (u8)own;
        had |= 1u << m;
    }
    for (u32 m = 0, off = 0; m < a->mesh_count; m++) {
        off |= (m < own ? (a->mesh_slots[m] & b.covered) && !(had >> m & 1u) : a->body_first && !(had >> m & 1u)) ? 1u << m : 0u;
        a->mesh_off = (u16)off;
    }
    OSK_LOGI("actor: %08x's body: %u pieces of its own, %u put on, hidden %x, %u events (the last %08x)", (unsigned)a->ref_id, own, b.pieces,
             (unsigned)a->mesh_off, b.events, (unsigned)(b.events ? b.event[b.events - 1].name : 0));
    for (u32 m = 0; m < a->mesh_count; m++) osk_body_clip_reset(&a->clip[m]);
    for (u32 e = 0; e < b.events && e < OSK_ACTOR_EVENTS; e++)
        for (u32 m = 0; m < a->mesh_count; m++) osk_body_clip_event(&a->clip[m], b.event[e].name, b.event[e].age);
}
void osk_actors_body_changed(u32 ref_id) {
    for (u32 i = 0; G.ok && i < G.cfg.max_actors; i++)
        if (G.actors[i].active && G.actors[i].ref_id == ref_id) { body_state(&G.actors[i]); return; }
}
/* A shield of its outfit: a static model, rigid on the SHIELD node. */
static void worn_shield(Actor *a, const AnimSet *S, u64 key) {
    const int b = osk_anim_skeleton_find(&S->skel, osk_anim_name_hash("SHIELD"));
    if (b < 0 || a->attach_count >= MAX_ATTACH) return;
    a->att_res[a->attach_count] = osk_res_mesh_acquire(key, 1.0f);
    a->att_bone[a->attach_count++] = (u16)b;
    a->shield = (u8)(S->armed && !S->arm_built_in); /* (a creature's slot 39 is a part of it) */
}
/* What it holds (rows of 'ATTA') hung on it. */
static void held_add(Actor *a, const AnimSet *S, const u32 *al, u32 held_n) {
    for (u32 i = 0; i < OSK_ACTOR_HELD; i++) a->hangs[i] = i < held_n ? al[i * 4 + 3] : 0;
    const int hands = S->armed && !S->arm_built_in;
    for (u32 i = 0; i < held_n && a->attach_count < MAX_ATTACH; i++) {
        const int kind = arm_kind_of(al[i * 4 + 2]);
        if (kind && S->arm_built_in) { /* part of its body: nothing to hang on it */
            if (!a->weapon) a->weapon = al[i * 4 + 3];
            if (!a->arm_kind && S->have[ARM_CLIP(kind, AC_IDLE)]) a->arm_kind = (u8)kind, a->arm_att = -1;
            continue;
        }
        int b = osk_anim_skeleton_find(&S->skel, al[i * 4 + 2]);
        if (b < 0 && kind) b = S->hand_bone; /* nowhere to put it away (a riekling's spear): always in the hand */
        if (b < 0) continue;
        u64 key = (u64)al[i * 4] | ((u64)al[i * 4 + 1] << 32);
        if (!osk_assets_find(key, NULL)) continue; /* weapon mesh not converted (actors_static.osk) */
        if (kind && !a->weapon) a->weapon = al[i * 4 + 3];
        if (!kind && !a->shield && hands && (int)b == S->off_bone) a->shield = 1, a->shield_att = (u8)(a->attach_count + 1);
        if (kind && !a->arm_kind && S->have[ARM_CLIP(kind, AC_IDLE)])
            a->arm_kind = (u8)kind, a->arm_att = (s8)a->attach_count, a->arm_scb = osk_scabbard_mask(key);
        if (kind == AK_BOW && a->arm_att == (s8)a->attach_count && (a->bow = osk_bow_skin(key)) != NULL)
            a->bow_res = osk_res_mesh_acquire(osk_bow_skin_mesh(a->bow), 1.0f), a->arm_kind = osk_bow_kind(a->bow) >= 2 && S->have[ARM_CLIP(AK_XBOW, AC_IDLE)] ? AK_XBOW : AK_BOW;
        a->att_res[a->attach_count] = osk_res_mesh_acquire(key, 1.0f);
        a->att_bone[a->attach_count++] = (u16)b;
    }
    att_loose(a, S, al, held_n);
}
static Actor *find_actor(u32 ref);
/* What is not on it any more goes, and the skin under it shows. Weapons in hand of the living stay till they are put away. */
void osk_actors_redress(u32 ref_id) {
    static OskActorPerson who; /* (big; main thread) */
    Actor *a = find_actor(ref_id);
    const OskRecActorRef *r = a ? achr_row(ref_id) : NULL;
    if (!r || !G.persons || !G.person_fn || a->sever || !G.person_fn(G.person_user, ref_id, r->npc, &who)) return;
    const OskRecNpcLook *B = osk_actors_body(who.traits);
    if (!B) return;
    u32 put[MAX_LOOK][4], head_at = 0, had = a->mesh_count;
    const u32 n = person_meshes(B, &who, put, MAX_LOOK, &head_at);
    OskResMesh res[MAX_MESHES];
    s16 skin[MAX_MESHES];
    for (u32 m = 0; m < had; m++) res[m] = a->res[m], skin[m] = (s16)a->skin[m];
    a->mesh_count = 0, a->mesh_off = 0, a->body_first = 0;
    a->head_first = MAX_MESHES, a->head_end = 0;
    a->covered = who.covered, a->shod = (who.covered & 0x80u) != 0;
    for (u32 i = 0; i < n; i++) {
        if (i == head_at) a->head_first = a->mesh_count;
        if (!is_shield(put[i][2]) && a->mesh_count < MAX_MESHES) mesh_add(a, (u64)put[i][0] | (u64)put[i][1] << 32, put[i][2], put[i][3]);
    }
    for (u32 m = 0; m < had; m++) { /* (now: what stays is held twice, and does not go) */
        if (res[m]) osk_res_release(res[m]);
        if (skin[m] >= 0 && G.skins[skin[m]].refs) G.skins[skin[m]].refs--;
    }
    body_state(a);
    if (a->head_first < a->mesh_count) a->head_end = a->mesh_count;
    int shield = 0, weapon = !a->weapon;
    for (u32 i = 0; i < who.worn_n; i++) shield |= is_shield(who.worn[i][2]);
    for (u32 i = 0; i < who.held_n; i++) weapon |= who.held[i][3] == a->weapon, shield |= !arm_kind_of(who.held[i][2]) && who.held[i][0];
    if (!shield && a->shield) {
        for (u32 k = 0; k < a->attach_count; k++)
            if (a->att_bone[k] == (u16)G.sets[a->set].off_bone && a->att_role[k] != AT_TORCH && a->att_res[k]) osk_res_release(a->att_res[k]), a->att_res[k] = 0;
        a->shield = a->shield_up = a->shield_att = 0;
    }
    if (!weapon && a->combat_dead) a->arm_dropped = 1;
    G.persons[a - G.actors] = who, a->dressed = 1;
    OSK_LOGI("actor: %08x is dressed anew: %u meshes (%u before), covered %x", (unsigned)ref_id, a->mesh_count, had, (unsigned)a->covered);
}
int osk_actors_dressed(u32 ref) {
    const Actor *a = find_actor(ref);
    return a && a->dressed;
}
/* Its old weapon is away: the new one in its place. A shield goes with a one-handed weapon only. */
static void rearm(Actor *a, const AnimSet *S) {
    OskActorPerson *p = &G.persons[a - G.actors];
    u32 kept = 0;
    for (u32 k = 0; k < a->attach_count; k++) {
        if (a->att_role[k] != AT_TORCH) { if (a->att_res[k]) osk_res_release(a->att_res[k]); continue; }
        a->att_res[kept] = a->att_res[k], a->att_bone[kept] = a->att_bone[k], a->att_role[kept++] = AT_TORCH;
    }
    for (u32 k = kept; k < MAX_ATTACH; k++) a->att_res[k] = 0, a->att_bone[k] = 0, a->att_role[k] = 0;
    if (a->bow_res) osk_res_release(a->bow_res);
    a->attach_count = kept;
    a->bow_res = 0, a->bow = NULL;
    a->arm_kind = AK_NONE, a->arm_att = -1, a->arm_scb = 0, a->weapon = 0;
    a->shield = a->shield_up = a->shield_att = 0;
    memcpy(p->held, a->arm_next, sizeof p->held);
    p->held_n = a->arm_next_n;
    a->arm_next_n = a->arm_waits = 0, a->rearmed = 1;
    if (!held_both(p->held[0], p->held_n)) {
        const OskRecActorRef *r = a->dressed ? NULL : achr_row(a->ref_id);
        const OskRecNpcLook *L = r ? look_or_body(r->npc) : NULL;
        const u32 n = a->dressed ? p->worn_n : L ? L->meshes.count : 0u, *ml = a->dressed ? p->worn[0] : L ? look_meshes(L) : NULL;
        for (u32 i = 0; ml && i < n; i++) if (is_shield(ml[i * 4 + 2])) worn_shield(a, S, (u64)ml[i * 4] | ((u64)ml[i * 4 + 1] << 32));
    }
    held_add(a, S, p->held[0], p->held_n);
    OSK_LOGI("actor: %08x takes up %08x", (unsigned)a->ref_id, (unsigned)a->weapon);
}
/* p: who the game says it is (L is its body then), NULL = the converter's look of it. */
static int actor_spawn(Actor *a, u32 ref_id, const OskRecActorRef *r, const OskRecNpcLook *L, const OskActorPerson *p, int set,
                       const OskCollisionWorld *col) {
    OskAnimMat34 *model = a->model;
    OskAnimMat34 *pal_cache = a->pal_cache;
    f32(*hist)[12] = a->rag_hist;
    memset(a, 0, sizeof *a);
    a->model = model;
    a->pal_cache = pal_cache;
    a->rag_hist = hist;
    a->ref_id = ref_id;
    a->npc_id = p ? p->npc : r->npc;
    a->race = L ? L->race : 0;
    a->covered = p ? p->covered : L->covered;
    a->shod = (a->covered & 0x80u) != 0;
    a->female = L && (L->flags & OSK_LOOK_F_FEMALE);
    if (p) G.persons[a - G.actors] = *p, a->dressed = 1;
    a->set = (u8)set;
    a->sim = sim_index_wake(ref_id);
    a->entry = -1;
    a->furn_res = -1;
    a->qi_slot = -1; /* T-INTROVIS */
    memcpy(a->pos, r->pos, sizeof a->pos);
    memcpy(a->home, r->pos, sizeof a->home);
    a->heading = r->rot[2];
    a->home_radius = G.cfg.wander_radius;
    OskSimActor *sm = sim_of(a);
    int stood = -1; /* where he stood in the loaded save: after this placement by a quest */
    int came = 0;   /* out of a door, just now */
    if (sm) {
        memcpy(a->pos, sm->pos, sizeof a->pos);
        a->heading = sm->heading;
        if (sm->flags & (OSK_SIM_F_TRAVEL | OSK_SIM_F_DOOR) && !ref_dead(ref_id)) {
            a->fresh_way = 1;
            if (sm->flags & OSK_SIM_F_TRAVEL && (G.loc.cell || hypotf(sm->pos[0] - sm->from[0], sm->pos[1] - sm->from[1]) < 3000.f)) /* along the navmesh, not the straight line */
                memcpy(a->pos, sm->from, sizeof a->pos), a->way_gone = fmaxf(sm->gone, 0.f);
        }
        sm->slot = (u8)(a - G.actors + 1);
        if (sm->flags & OSK_SIM_F_STOOD) stood = sm->stood_place;
        came = sm->flags & OSK_SIM_F_DOOR;
        sm->flags &= (u8)~(OSK_SIM_F_STOOD | OSK_SIM_F_TRAVEL | OSK_SIM_F_DOOR);
        sm->travel_left = 0.f;
    } else {
        for (u32 k = 0; k < REMEMBER; k++)
            if (G.remember[k].ref == ref_id) {
                if (remembered_here(&G.remember[k], a->pos)) {
                    memcpy(a->pos, G.remember[k].pos, sizeof a->pos);
                    a->heading = G.remember[k].heading;
                    if (G.remember[k].stood) stood = G.remember[k].place;
                }
                G.remember[k].ref = 0;
                break;
            }
    }
    {
        OskActorRefState qst; /* Q3: a quest moved this actor: spawn at its position (unless already dead & placed by save) */
        ref_state(ref_id, &qst);
        if (ref_state_here(&qst) && !ref_dead(ref_id)) {
            if (stood != qst.place) { /* (he may have walked far from there since: a guard of Whiterun on his way home) */
                memcpy(a->pos, qst.pos, sizeof a->pos);
                a->heading = qst.heading;
            }
            memcpy(a->home, qst.pos, sizeof a->home);
            memcpy(a->q_pos, qst.pos, sizeof a->q_pos);
            a->q_moved = 1;
            a->fresh_way = 0;
        }
        a->q_place = qst.place;
        if (sm && qst.held && !qst.moved && !ref_dead(ref_id)) { /* a mannequin on its stand: saves of before 1.5 have it wherever it had strolled to */
            const int e = osk_sched_pick_ref(&G.sched, sm->row, G.hour, G.dow, sched_allow(), ref_id);
            const OskRecSchedEntry *se = e >= 0 ? osk_sched_entry(&G.sched, sm->row, (u32)e) : NULL;
            const OskRecPackage *pk = se ? osk_sched_package(&G.sched, se->package) : NULL;
            if (pk && pk->proc == OSK_PROC_TRAVEL && pk->loc_type == OSK_PLOC_NEAR_EDITOR && osk_sched_loc_eq(osk_sched_entry_loc(se), G.loc))
                memcpy(a->pos, r->pos, sizeof a->pos), a->heading = r->rot[2];
        }
    }
    /* Who had fallen to the storey under his place (before he stood on the plates of a grate) never came up again: no way leads there. */
    if (!sm && G.loc.cell && !a->q_moved && !ref_dead(ref_id) && a->home[2] - a->pos[2] > FALL_FAR &&
        hypotf(a->pos[0] - a->home[0], a->pos[1] - a->home[1]) < a->home_radius + 64.f)
        memcpy(a->pos, a->home, sizeof a->pos), a->heading = r->rot[2];
    a->scale = r->scale * (L->height > 0.f ? L->height : 1.f);
    look_tints(a, L);
    a->radius = 100.f * a->scale;
    a->rng = ref_id * 2654435761u + 1u;
    a->timer = 1.f + 4.f * rng_f(&a->rng);
    if (!ref_dead(ref_id) && (G.frame - G.arrived < 240u || hypotf(a->pos[0] - G.last_player_pos[0], a->pos[1] - G.last_player_pos[1]) > 1800.f))
        a->fresh_t = FRESH_S, a->fresh_stood = stood >= 0 || a->q_moved, a->timer = 0.f;
    a->t_idle = rng_f(&a->rng) * G.sets[set].clip[CLIP_IDLE].duration;
    a->sched_t = 0.f;
    int ok = 0;
    f32 gz = ground_any(col, a->pos[0], a->pos[1], a->pos[2], &ok);
    f32 tz = 0.f, tn[3];
    const int buried = col && osk_collision_terrain_height(col, a->pos[0], a->pos[1], &tz, tn) &&
                       tz > a->pos[2] + 8.f && tz - a->pos[2] < 256.f && !nav_supports_z(a->pos[0], a->pos[1], a->pos[2]);
    a->hover = 0.f;
    if ((G.sets[set].set_flags & (OSK_ASET_FLOAT | OSK_ASET_SWIM)) && ok && a->pos[2] > gz - 8.f && a->pos[2] - gz < 1024.f && (ref_id >> 24 != 0xFFu || G.sets[set].set_flags & OSK_ASET_SWIM)) { /* (what is summoned stands on the floor, its clips lift it) */
        a->hover = a->pos[2] > gz ? a->pos[2] - gz : 0.f; /* T-CHARS4: wisps, wraiths, fish keep their height */
        a->on_terrain = 1;
    } else if (ok && !(G.sets[set].set_flags & OSK_ASET_DRAGON) &&
               (buried || (gz >= a->pos[2] && gz - a->pos[2] < 48.f) || (gz < a->pos[2] && a->pos[2] - gz < 48.f))) {
        /* Ground spawned actors cleanly on sloped terrain (and rescue buried saves) without pulling bridge/porch NPCs down. */
        a->on_terrain = 1;
    } else {
        a->on_terrain = ok && fabsf(gz - a->pos[2]) < 24.f;
    }
    if (a->on_terrain && !ref_dead(ref_id)) {
        a->pos[2] = gz + a->hover;
        if (!G.loc.cell && a->hover==0.f && !a->q_moved) {
            if (solid_here(a->pos[0],a->pos[1])) rock_fit(a,col,1);
            a->rock_pending=1; /* nearby rocks may stream after the actor */
        }
    }
    a->ground_t = 0.25f + rng_f(&a->rng); /* first re-probe (staggered) */
    a->sun_vis = -1.f; /* T-CHARS3: unknown until the first probe (snaps, no fade-in) */
    a->sun_target = 1.f;
    const AnimSet *S = &G.sets[set];
    u32 put[MAX_LOOK][4], held_n, head_at = osk_look_head_first(L->flags, L->meshes.count);
    const u32 *ml = p ? put[0] : look_meshes(L), *al = p ? p->held[0] : held_of(ref_id, r->base, r->npc, &held_n);
    const u32 look_n = p ? person_meshes(L, p, put, MAX_LOOK, &head_at) : L->meshes.count;
    if (p) held_n = p->held_n;
    a->head_first = MAX_MESHES, a->head_end = 0;
    const int hands = S->armed && !S->arm_built_in, both = hands && held_both(al, held_n); /* (a creature's slot 39 is a part of it) */
    for (u32 i = 0; i < look_n; i++) {
        if (i == head_at) a->head_first = a->mesh_count;
        u64 key = (u64)ml[i * 4] | ((u64)ml[i * 4 + 1] << 32);
        u32 slots = ml[i * 4 + 2];
        if (is_shield(slots)) { /* static NIF, rigid on the SHIELD node */
            if (both) continue;
            worn_shield(a, S, key);
            continue;
        }
        if (a->mesh_count >= MAX_MESHES) {
            static u32 said;
            if (said++ < 8) OSK_LOGW("actor: %08x (npc %08x) has more than %d meshes", (unsigned)ref_id, (unsigned)a->npc_id, MAX_MESHES);
            continue;
        }
        mesh_add(a, key, slots, ml[i * 4 + 3]);
    }
    body_state(a);
    if (a->head_first < a->mesh_count) a->head_end = a->mesh_count; /* (a severed head's gore comes after) */
    if (al) held_add(a, S, al, held_n);
    a->active = 1;
    G.actor_refs[a - G.actors] = ref_id;
    if (ref_dead(ref_id)) { /* G1: killed & Start-Dead actors lie flat on the floor (never standing upright!) */
        a->combat = 2; a->combat_dead = 1; a->combat_t = 1e3f;
        if (G.rag_data && !(G.sets[set].set_flags & OSK_ASET_DRAGON) && rag_def_of(&G.sets[set])) {
            /* Rush ragdoll settle onto the floor: deathanimationa.hkx ends upright (pelvis Z=57.7, handing off to
             * Havok ragdoll at t=1.0s), so skipping ragdoll left Start-Dead corpses standing upright like live NPCs. */
            a->rag = RAG_NONE;
            a->rag_placed = 1;
            a->collapse = 0;
        } else if (G.sets[set].set_flags & OSK_ASET_DRAGON) { /* (dragon_behave has it: on the ground, its soul still to be had) */
            a->rag = RAG_NONE;
            a->rag_placed = 0;
            a->collapse = 0;
        } else if (G.sets[set].have[CLIP_DEATH]) {
            a->rag = RAG_LIES;
            a->rag_placed = 0;
            a->collapse = 0;
        } else {
            a->rag_placed = 1;
            a->collapse = 1;
        }
    }
    if (sm && !a->combat_dead) apply_entry(a, osk_sched_pick_ref(&G.sched, sm->row, G.hour, G.dow, sched_allow(), ref_id));
    if (a->fresh_way && a->travel == TRAVEL_NONE) { /* there already */
        a->fresh_way = 0;
        if (came) a->fresh_t = 0.f; /* (he came in a moment ago: he walks to his chair) */
    } else if (a->fresh_way) a->fresh_t = FRESH_S;
    if (G.talk_ref == ref_id && !a->combat_dead) { a->talking = 1; a->talk_mode = a->mode; } /* A1 */
    return 1;
}

static int is_spawned(u32 ref_id) {
    if (!ref_id) return 0;
    const u32 *refs = G.actor_refs;
    for (u32 i = 0, n = G.cfg.max_actors; i < n; i++)
        if (refs[i] == ref_id) return 1;
    return 0;
}

typedef struct Cand { u32 id; f32 d2; } Cand;

/* Several lists can know of one person (the placements here, those a quest moved here, followers, the schedules): once. */
static void cand_add(Cand *cand, u32 *nc, u32 id, f32 d2) {
    if (is_spawned(id)) return;
    for (u32 i = 0; i < *nc; i++)
        if (cand[i].id == id) return;
    if (*nc < SPAWN_CANDIDATES) { cand[*nc].id = id; cand[*nc].d2 = d2; (*nc)++; return; }
    u32 worst = 0; /* full: replace the farthest candidate */
    for (u32 i = 1; i < *nc; i++) if (cand[i].d2 > cand[worst].d2) worst = i;
    if (d2 < cand[worst].d2) { cand[worst].id = id; cand[worst].d2 = d2; }
}

/* Skyrim runtime enable check: explicit quest enable/disable on self, else walk XESP enable_parent
 * (applying OSK_ACTOR_F_PARENT_OPPOSITE) if any script enabled/disabled the parent marker, else offline default. */
static int actor_enabled(const OskRecActorRef *r, const OskActorRefState *qst) {
    if (!r) return 0;
    if (qst->enable == 0) return 1;
    if (qst->enable == 1) return 0;
    if (G.ref_fn && r->enable_parent) {
        u32 cur = r->enable_parent;
        int flip = (r->flags & OSK_ACTOR_F_PARENT_OPPOSITE) != 0;
        for (int depth = 0; cur && depth < 8; depth++) {
            OskActorRefState pst;
            ref_state(cur, &pst);
            if (pst.enable == 0 || pst.enable == 1) {
                int pen = pst.enable == 0;
                return flip ? !pen : pen;
            }
            const OskRecActorRef *pr = achr_row(cur);
            if (!pr || !pr->enable_parent) break;
            if (pr->flags & OSK_ACTOR_F_PARENT_OPPOSITE) flip = !flip;
            cur = pr->enable_parent;
        }
    }
    return (r->flags & OSK_ACTOR_F_DEFAULT_ENABLED) != 0;
}

/* Non-scheduled placements of one ACTC row (scheduled actors spawn from their low state instead). */
static void cand_from_list(const void *tab, const OskRecList *l, const f32 cam[3], f32 r2, Cand *cand, u32 *nc) {
    const u32 *ids = osk_rec_list(tab, *l, 1);
    for (u32 k = 0; k < l->count; k++) {
        if (is_spawned(ids[k]) || sim_index(ids[k]) >= 0) continue;
        const OskRecActorRef *r = achr_row(ids[k]);
        if (!r || !(r->flags & OSK_ACTOR_F_HAS_LOOK)) continue;
        OskActorRefState qst; /* Q3: scripts enable initially-disabled placements / disable or move actors */
        ref_state(ids[k], &qst);
        if (!actor_enabled(r, &qst)) continue;
        if (qst.moved && !ref_state_here(&qst)) continue; /* moved to another location */
        const f32 *p = qst.moved ? qst.pos : r->pos;
        f32 dx = p[0] - cam[0], dy = p[1] - cam[1], d2 = dx * dx + dy * dy;
        if (d2 > r2) continue;
        cand_add(cand, nc, ids[k], d2);
    }
}

/* T-QUEST: actors a quest moved into this location from elsewhere (osk_actors_set_visitors) */
#define MAX_VISITORS 64
static u32 g_visitors[MAX_VISITORS], g_nvisitors;
void osk_actors_set_visitors(const u32 *refs, u32 n) {
    if (n > MAX_VISITORS) n = MAX_VISITORS;
    memcpy(g_visitors, refs, n * sizeof(u32));
    g_nvisitors = n;
}
void osk_actors_forget_dynamic(void) { g_ndyn = g_nvisitors = 0; }
void osk_actors_add_dynamic(u32 ref, u32 base) {
    if (achr_row(ref)) return;
    u32 k = g_ndyn < MAX_DYNAMIC ? g_ndyn++ : 0;
    if (k == 0 && g_ndyn == MAX_DYNAMIC) { /* full: the oldest one's place */
        memmove(g_dyn, g_dyn + 1, sizeof g_dyn[0] * (MAX_DYNAMIC - 1));
        k = MAX_DYNAMIC - 1;
    }
    memset(&g_dyn[k], 0, sizeof g_dyn[k]);
    g_dyn[k].ref = ref;
    g_dyn[k].row.base = g_dyn[k].row.npc = base;
    g_dyn[k].row.scale = 1.f;
    const int look = look_row(base) != NULL || (G.person_fn && G.body);
    g_dyn[k].row.flags = OSK_ACTOR_F_DEFAULT_ENABLED | (look ? OSK_ACTOR_F_HAS_LOOK : 0u);
    OSK_LOGI("actor: %08x made by a script (%08x)%s", (unsigned)ref, (unsigned)base, look ? "" : ": no look, not shown");
}
void osk_actors_dynamic_own(u32 ref, u32 npc) {
    for (u32 i = 0; i < g_ndyn; i++)
        if (g_dyn[i].ref == ref) g_dyn[i].own = npc;
}
/* issue #18: a dragon is as big as a house and quick: it is there from much farther away than people are (Alduin went out
 * of the sky for seconds at a time as he flew off over Helgen, some 7500 units away). */
#define DRAGON_SPAWN_R 20000.f
#define DRAGON_FAR 3.f /* ... and gives way to them only as if it were this many times nearer */
static int look_dragon(const OskRecNpcLook *L) {
    const AnimSetDesc *d = L ? set_desc(L->skeleton_hkx_key) : NULL;
    return d && (d->flags & OSK_ASET_DRAGON);
}
static int is_visitor(u32 ref) {
    for (u32 k = 0; k < g_nvisitors; k++) if (g_visitors[k] == ref) return 1;
    return 0;
}
static void cand_from_visitors(const f32 cam[3], f32 r2, Cand *cand, u32 *nc) {
    for (u32 k = 0; k < g_nvisitors; k++) {
        u32 id = g_visitors[k];
        const OskRecActorRef *r = achr_row(id);
        if (!r || !(r->flags & OSK_ACTOR_F_HAS_LOOK) || is_spawned(id)) continue;
        OskActorRefState qst;
        ref_state(id, &qst);
        if (!qst.moved || !ref_state_here(&qst)) continue;
        if (!actor_enabled(r, &qst)) continue;
        f32 dx = qst.pos[0] - cam[0], dy = qst.pos[1] - cam[1], d2 = dx * dx + dy * dy;
        if (d2 <= r2 || (d2 <= DRAGON_SPAWN_R * DRAGON_SPAWN_R && look_dragon(look_row(r->npc)))) cand_add(cand, nc, id, d2);
    }
}

static void cand_from_followers(const f32 cam[3], f32 r2, Cand *cand, u32 *nc);
static u32 s_new_body[8]; /* osk_actors_new_body */
int osk_actors_new_body(u32 ref_id) {
    if (!G.ok || !is_spawned(ref_id)) return 0;
    for (u32 k = 0; k < OSK_ARRAY_COUNT(s_new_body); k++) if (s_new_body[k] == ref_id) return 1;
    for (u32 k = 0; k < OSK_ARRAY_COUNT(s_new_body); k++) if (!s_new_body[k]) { s_new_body[k] = ref_id; return 1; }
    return 0;
}
static void new_body_update(const OskCollisionWorld *col) {
    static OskActorPerson who; /* (big) */
    for (u32 k = 0; k < OSK_ARRAY_COUNT(s_new_body); k++) {
        const u32 ref = s_new_body[k];
        Actor *a = NULL;
        if (!ref) continue;
        for (u32 i = 0; i < G.cfg.max_actors && !a; i++) if (G.actors[i].active && G.actors[i].ref_id == ref) a = &G.actors[i];
        const OskRecActorRef *r = a ? achr_row(ref) : NULL;
        if (!r || a->combat_dead) { s_new_body[k] = 0; continue; }
        const int own = G.person_fn && G.persons && G.person_fn(G.person_user, ref, r->npc, &who);
        const OskRecNpcLook *B = own ? osk_actors_body(who.traits) : NULL, *L = B ? B : look_or_body(r->npc);
        const int set = L ? set_for(L->skeleton_hkx_key, 1) : -1;
        if (!L) { s_new_body[k] = 0; continue; }
        if (set < 0 || !G.sets[set].ok) { set_want(L->skeleton_hkx_key); continue; }
        const f32 at[3] = {a->pos[0], a->pos[1], a->pos[2]}, heading = a->heading;
        s_new_body[k] = 0;
        actor_release(a);
        if (!actor_spawn(a, ref, r, L, B ? &who : NULL, set, col)) continue;
        memcpy(a->pos, at, sizeof at), a->heading = heading;
        OSK_LOGI("actor: %08x has another body now (race %08x)", (unsigned)ref, (unsigned)a->race);
    }
}
static void spawn_update(const f32 cam[3], const OskCollisionWorld *col) {
    int interior = G.loc.cell != 0;
    f32 sr2 = interior ? 1e12f : G.cfg.spawn_radius * G.cfg.spawn_radius, dr2 = G.cfg.despawn_radius * G.cfg.despawn_radius;
    if (!interior) {
        for (u32 i = 0; i < G.cfg.max_actors; i++) {
            if (!G.actor_refs[i]) continue;
            Actor *a = &G.actors[i];
            f32 dx = a->pos[0] - cam[0], dy = a->pos[1] - cam[1];
            const f32 d2 = dx * dx + dy * dy, far = DRAGON_SPAWN_R + 1000.f;
            if (d2 > dr2 && !((G.sets[a->set].set_flags & OSK_ASET_DRAGON) && (a->combat_dead || is_visitor(a->ref_id)) && d2 < far * far)) actor_release(a);
        }
    }
    /* who is in reach: every placement in the cells around and everybody on a schedule. Eight times a second will do,
     * or at once when the place changed or there was more to spawn than one update does. */
    static u32 s_next;
    static OskSchedLoc s_at;
    static f32 s_cam[2];
    if (!s_next || G.frame >= s_next || s_next - G.frame > 8u || !osk_sched_loc_eq(s_at, G.loc)) s_next = G.frame + 8u;
    else return;
    if (!osk_sched_loc_eq(s_at, G.loc) || hypotf(cam[0] - s_cam[0], cam[1] - s_cam[1]) > 3000.f) G.arrived = G.frame; /* (loaded, travelled) */
    s_cam[0] = cam[0], s_cam[1] = cam[1];
    s_at = G.loc;
    Cand cand[SPAWN_CANDIDATES];
    u32 nc = 0;
    if (interior) {
        const OskRecList *l = G.actc_int ? (const OskRecList *)osk_rec_find(G.actc_int, G.loc.cell) : NULL;
        if (l) cand_from_list(G.actc_int, l, cam, sr2, cand, &nc);
    } else if (G.actc && G.actc_world == G.loc.world) {
        s32 R = (s32)ceilf(G.cfg.spawn_radius / OSK_CELL_SIZE);
        s32 cgx = (s32)floorf(cam[0] / OSK_CELL_SIZE), cgy = (s32)floorf(cam[1] / OSK_CELL_SIZE);
        for (s32 gy = cgy - R; gy <= cgy + R; gy++)
            for (s32 gx = cgx - R; gx <= cgx + R; gx++) {
                const OskRecList *l = (const OskRecList *)osk_rec_find(G.actc, osk_rec_grid_key(gx, gy));
                if (l) cand_from_list(G.actc, l, cam, sr2, cand, &nc);
            }
    }
    cand_from_visitors(cam, sr2, cand, &nc); /* T-QUEST */
    cand_from_followers(cam, sr2, cand, &nc);
    for (u32 i = 0; i < G.sim_count; i++) { /* scheduled actors whose low state is here */
        OskSimActor *sm = &G.sims[i];
        if (!sm->row || sm->slot) continue;
        /* (the simulation comes round to each of them twice a minute: on a new place, and for who is on his way here, now) */
        const int here = osk_sched_loc_eq(sm->loc, G.loc), way = (sm->flags & (OSK_SIM_F_TRAVEL | OSK_SIM_F_DOOR)) != 0;
        if ((G.arrived == G.frame ? here || way : here && way) && G.last_eval_hour >= 0.f && sm->last_hour >= 0.f && sm->last_hour != G.hour && !(sm->flags & OSK_SIM_F_DEAD) && !sim_skip_cb(NULL, sm->ref))
            osk_sched_sim_step(&G.sched, sm, G.hour, G.dow, sched_allow(), G.loc, sim_visible, NULL);
        if (!osk_sched_loc_eq(sm->loc, G.loc)) continue;
        f32 dx = sm->pos[0] - cam[0], dy = sm->pos[1] - cam[1], d2 = dx * dx + dy * dy;
        if (d2 > sr2) continue;
        if (G.ref_fn) {
            const OskRecActorRef *r = achr_row(sm->ref);
            OskActorRefState qst;
            ref_state(sm->ref, &qst);
            if (!actor_enabled(r, &qst) || (qst.moved && !ref_state_here(&qst))) continue;
        } /* Q3 */
        cand_add(cand, &nc, sm->ref, d2);
    }
    for (u32 i = 0; i < nc; i++)
        if (cand[i].d2 > 1500.f * 1500.f) {
            const OskRecActorRef *r = achr_row(cand[i].id);
            if (r && look_dragon(look_row(r->npc))) cand[i].d2 /= DRAGON_FAR * DRAGON_FAR;
        }
    for (u32 i = 1; i < nc; i++) { /* nearest first (insertion sort, nc small) */
        Cand c = cand[i];
        u32 j = i;
        while (j > 0 && cand[j - 1].d2 > c.d2) { cand[j] = cand[j - 1]; j--; }
        cand[j] = c;
    }
    u32 spawned = 0;
    for (u32 i = 0; i < nc && spawned < 4; i++) { /* at most 4 spawns per frame (mesh acquire + skin reads) */
        const OskRecActorRef *r = achr_row(cand[i].id);
        static OskActorPerson who; /* (big) */
        const int own = r && G.person_fn && G.persons && G.person_fn(G.person_user, cand[i].id, r->npc, &who);
        const OskRecNpcLook *B = own ? osk_actors_body(who.traits) : NULL, *L = B ? B : r ? look_or_body(r->npc) : NULL;
        if (!L) continue;
        int set = set_for(L->skeleton_hkx_key, 1); /* (one the converter gave to nobody placed: storm atronachs are only ever summoned) */
        if (set >= 0 && !G.sets[set].ok) set = -1;
        if (set < 0) { set_want(L->skeleton_hkx_key); continue; } /* T-CHARS4: creature sets load on demand */
        Actor *slot = NULL;
        for (u32 k = 0; k < G.cfg.max_actors && !slot; k++)
            if (!G.actors[k].active) slot = &G.actors[k];
        if (!slot) { /* pool full: replace the farthest actor if clearly farther */
            f32 worst = 0.f;
            for (u32 k = 0; k < G.cfg.max_actors; k++) {
                Actor *a = &G.actors[k];
                f32 dx = a->pos[0] - cam[0], dy = a->pos[1] - cam[1], d2 = dx * dx + dy * dy;
                if (G.sets[a->set].set_flags & OSK_ASET_DRAGON) d2 /= DRAGON_FAR * DRAGON_FAR;
                if (d2 > worst) { worst = d2; slot = a; }
            }
            if (!slot || sqrtf(worst) < sqrtf(cand[i].d2) + 512.f) break;
            actor_release(slot);
        }
        actor_spawn(slot, cand[i].id, r, L, B ? &who : NULL, set, col);
        spawned++;
    }
    if (spawned) s_next = 0;
}

/* ------------------------------------------------------------------ schedules (F4) */
/* issue #10: conditional packages run when configured (> 0), or (auto, < 0) once a condition callback evaluates them;
 * unloaded actors take walking time between packages (sched_travel_time). */
static u32 sched_allow(void) {
    const OskSchedHooks *h = osk_sched_hooks();
    const int cond = G.cfg.run_conditional_packages > 0 || (G.cfg.run_conditional_packages < 0 && h && h->cond);
    return (cond ? OSK_SCHED_ALLOW_CONDITIONAL : 0u) | (G.cfg.sched_travel_time ? OSK_SCHED_TRAVEL_TIME : 0u);
}

static f32 approach(f32 v, f32 target, f32 k) { return v + (target - v) * (k > 1.f ? 1.f : k); }

/* Turns him by up to dh (+ = to his right): gathers speed, slows down into the new heading. The weight of the
 * turning-on-the-spot steps. */
static f32 turn_by(Actor *a, f32 dh, f32 rate, f32 dt) {
    f32 want = dh * 5.f, dv;
    want = want > rate ? rate : want < -rate ? -rate : want;
    dv = want - a->turn_v;
    a->turn_v += dv > 12.f * dt ? 12.f * dt : dv < -12.f * dt ? -12.f * dt : dv;
    f32 step = a->turn_v * dt;
    if (step * dh <= 0.f ? fabsf(dh) < 0.02f : fabsf(step) >= fabsf(dh)) step = dh, a->turn_v = 0.f;
    a->heading = wrap_pi(a->heading + step);
    const AnimSet *S = &G.sets[a->set];
    if (fabsf(a->turn_v) < 0.3f || !(S->have[CLIP_TURN_L] || S->have[CLIP_TURN_R])) return 0.f;
    a->turn_dir = a->turn_v > 0.f ? 1.f : -1.f;
    return fabsf(a->turn_v) < 1.f ? fabsf(a->turn_v) : 1.f;
}

static int sim_visible(void *user, const f32 pos[3]) {
    (void)user;
    if (!G.view) return 0;
    f32 dx = pos[0] - G.view->cam_pos[0], dy = pos[1] - G.view->cam_pos[1];
    if (dx * dx + dy * dy > 4000.f * 4000.f && !G.loc.cell) return 0; /* beyond 4000 an exterior arrival is hidden by distance */
    f32 c[3] = {pos[0], pos[1], pos[2] + 60.f};
    return sphere_visible(G.view, c, 100.f);
}

/* ------------------------------------------------------------------ F5: navmesh moves */
/* Starts a move to (x, y, z): asks engine/actor/nav for a path; without navmesh at either end the actor walks
 * straight (F4 behaviour). The waypoints replace a->target one by one. */
static void move_to(Actor *a, f32 x, f32 y, f32 z) {
    a->goal[0] = x; a->goal[1] = y; a->goal[2] = z;
    a->target[0] = x; a->target[1] = y;
    a->path_n = a->path_i = 0;
    a->path_wait = 0;
    a->path_t = 0.f;
    if (a->nav_ticket) { osk_nav_cancel(a->nav_ticket); a->nav_ticket = 0; }
    if (!G.nav_ok) return;
    f32 to[3] = {x, y, z};
    a->nav_ticket = osk_nav_request_marker(a->pos, to);
    if (a->nav_ticket) { a->path_wait = 1; G.stats.nav_requests++; osk_nav_ticket_who(a->nav_ticket, a->ref_id, a->mode == MODE_WALK); }
}
/* A stroll, a chair: not behind a locked door that is not for him. */
static void move_to_free(Actor *a, f32 x, f32 y, f32 z) {
    move_to(a, x, y, z);
    osk_nav_ticket_who(a->nav_ticket, a->ref_id, 1);
}
static void furn_cancel(Actor *a);

static void path_poll(Actor *a) {
    if (!a->nav_ticket) return;
    f32 pts[OSK_NAV_MAX_PATH][3];
    u32 n = 0;
    int r = osk_nav_poll(a->nav_ticket, pts, OSK_NAV_MAX_PATH, &n);
    if (r == 0) return;
    a->nav_ticket = 0;
    a->path_wait = 0;
    if (r == -2) { /* it lies behind a locked door */
        if (a->furn_state == FS_GOTO) furn_cancel(a);
        memcpy(a->goal, a->pos, sizeof a->goal);
        a->target[0] = a->pos[0], a->target[1] = a->pos[1];
        a->path_n = a->path_i = 0;
        a->mode = MODE_IDLE;
        a->timer = 1.f + 2.f * rng_f(&a->rng);
        return;
    }
    if (r < 0 || !n) { G.stats.nav_failed++; return; } /* straight walk to the goal */
    if (n > PATH_MAX_PTS) n = PATH_MAX_PTS; /* the rest is re-planned from the last kept point */
    memcpy(a->path, pts, (size_t)n * 12);
    a->path_n = (u8)n;
    a->path_i = 0;
    a->target[0] = a->path[0][0];
    a->target[1] = a->path[0][1];
    G.stats.nav_paths++;
}

/* Next waypoint; returns 0 at the end of the path (re-plans when the path was truncated short of the goal). */
static int path_next(Actor *a) {
    if (a->path_i + 1 < a->path_n) {
        a->path_i++;
        a->target[0] = a->path[a->path_i][0];
        a->target[1] = a->path[a->path_i][1];
        return 1;
    }
    f32 dx = a->goal[0] - a->pos[0], dy = a->goal[1] - a->pos[1];
    if (a->path_n && dx * dx + dy * dy > 96.f * 96.f) { move_to(a, a->goal[0], a->goal[1], a->goal[2]); return 1; }
    return 0;
}

/* Ground under (x, y): terrain / static collision, else the navmesh. */
static f32 ground_any(const OskCollisionWorld *col, f32 x, f32 y, f32 z_hint, int *ok) {
    f32 z = ground_z(col, x, y, z_hint, ok);
    if (!G.nav_ok) return z;
    /* the navmesh also covers elevated platforms, bridges and floors whose static collision has not streamed yet:
     * trust it only when there is no collision hit or the navmesh sits ABOVE the hit (never pull underground onto
     * subterranean landscape navmesh triangles) */
    f32 p[3] = {x, y, z_hint}, nz;
    if (osk_nav_locate(p, &nz) && fabsf(nz - z_hint) < 48.f && (!*ok || nz > z + 24.f)) {
        if (*ok && solid_here(x, y) && !held(col, x, y, nz)) return z; /* (the navmesh spans the notch in the edge of Alvor's porch: he walked out onto the air there and stuck) */
        *ok = 1;
        return nz;
    }
    return *ok ? z : z_hint;
}

#define FISH_UNDER 25.f /* [ASSUMED] a fish keeps this far below the surface */
/* The same for an actor: over deep water its floor is where it floats, if it is one that swims. */
static f32 ground_of(const Actor *a, const OskCollisionWorld *col, f32 x, f32 y, f32 z_hint, int *ok) {
    const f32 g = ground_any(col, x, y, z_hint, ok), p[3] = {x, y, z_hint};
    f32 w;
    if (!col) return g;
    if (G.sets[a->set].set_flags & OSK_ASET_SWIM) { /* a fish: never out of the water (the caller adds its height over the bottom) */
        if (!*ok || !osk_collision_water_height(col, p, &w)) return g;
        if (w - g < 2.f * FISH_UNDER) *ok = 0;
        return fminf(g, w - FISH_UNDER - a->hover);
    }
    if (!swims(&G.sets[a->set]) || !osk_collision_water_height(col, p, &w)) return g;
    w -= swim_depth(a);
    if (*ok ? w <= g : fabsf(w - z_hint) > 64.f) return g;
    *ok = 1;
    return w;
}

/* ------------------------------------------------------------------ F5: furniture */
static int reserve_find(u32 ref, u8 m) {
    for (int i = 0; i < MAX_RESERVE; i++)
        if (G.reserve[i].furn_ref == ref && G.reserve[i].marker == m) return i;
    return -1;
}

static void reserve_drop(Actor *a) {
    if (a->furn_res >= 0 && a->furn_res < MAX_RESERVE && G.reserve[a->furn_res].actor_ref == a->ref_id)
        memset(&G.reserve[a->furn_res], 0, sizeof(Reserve));
    a->furn_res = -1;
}

static s16 reserve_take(u32 ref, u8 m, u32 actor) {
    if (reserve_find(ref, m) >= 0) return -1;
    for (int i = 0; i < MAX_RESERVE; i++)
        if (!G.reserve[i].furn_ref) { G.reserve[i].furn_ref = ref; G.reserve[i].marker = m; G.reserve[i].actor_ref = actor; return (s16)i; }
    return -1;
}

/* Who has the place; one still on his way to it is nobody to the player (TESV.exe 0x73aa90 asks 0x4ec6c0 without the reserved
 * ones), *comes = him. */
static Actor *furn_holder(u32 ref, u32 marker, Actor **comes) {
    const int r = reserve_find(ref, (u8)marker);
    if (r < 0) return NULL;
    for (u32 i = 0; i < OSK_ARRAY_COUNT(G.actors); i++) {
        Actor *a = &G.actors[i];
        if (!a->active || a->furn_res != r || a->ref_id != G.reserve[r].actor_ref) continue;
        if (a->furn_state != FS_GOTO && a->furn_state != FS_ALIGN) return a;
        if (comes) *comes = a;
        return NULL;
    }
    return NULL;
}
static void furn_cancel(Actor *a);
static void furn_start_exit(Actor *a);
/* The player's own place (actor 0x14): one at a time; ref 0 gives it up. */
int osk_actors_furn_free(u32 ref, u32 marker) {
    const int r = reserve_find(ref, (u8)marker);
    return r < 0 || (G.reserve[r].actor_ref != 0x14u && !furn_holder(ref, marker, NULL));
}
int osk_actors_furn_take(u32 ref, u32 marker) {
    Actor *comes = NULL;
    for (int i = 0; i < MAX_RESERVE; i++)
        if (G.reserve[i].furn_ref && G.reserve[i].actor_ref == 0x14u) memset(&G.reserve[i], 0, sizeof(Reserve));
    if (!ref) return 1;
    if (furn_holder(ref, marker, &comes)) return 0;
    if (comes) furn_cancel(comes), comes->mode = MODE_IDLE, comes->timer = 2.f; /* he finds something else to do */
    const int r = reserve_find(ref, (u8)marker);
    if (r >= 0) memset(&G.reserve[r], 0, sizeof(Reserve)); /* (of one who is gone) */
    return reserve_take(ref, (u8)marker, 0x14u) >= 0;
}
/* Whoever is at it gets up (0x73aa90: at a workbench the player wants). */
void osk_actors_furn_vacate(u32 ref) {
    for (int r = 0; r < MAX_RESERVE; r++) {
        Actor *a = G.reserve[r].furn_ref == ref ? furn_holder(ref, G.reserve[r].marker, NULL) : NULL;
        if (a && (a->furn_state == FS_ENTER || a->furn_state == FS_LOOP)) furn_start_exit(a);
    }
}
const void *osk_actors_anim_props(void) { return G.aobj; }

/* (TESV.exe 0x5d0800: a bed needs the one switch, whatever one works or leans at another, a seat the third or eating) */
static u32 furn_may(u8 may) {
    const u32 bed = (1u << OSK_FURN_BED) | (1u << OSK_FURN_BEDROLL), seat = (1u << OSK_FURN_CHAIR) | (1u << OSK_FURN_BENCH);
    const u32 mark = 1u << OSK_FURN_MARKER;
    return (may & OSK_AMAY_SLEEP ? bed : 0u) | (may & (OSK_AMAY_SIT | OSK_AMAY_EAT) ? seat : 0u) | (may & OSK_AMAY_MARKERS ? mark : 0u) | (may & OSK_AMAY_SPECIAL ? ~(bed | seat | mark) : 0u);
}
static u32 furn_kinds_for(u8 proc) {
    switch (proc) {
    case OSK_PROC_SLEEP: return (1u << OSK_FURN_BED) | (1u << OSK_FURN_BEDROLL);
    case OSK_PROC_SIT: case OSK_PROC_EAT: return (1u << OSK_FURN_CHAIR) | (1u << OSK_FURN_BENCH);
    case OSK_PROC_IDLE_MARKER: return 1u << OSK_FURN_MARKER;
    case OSK_PROC_SANDBOX:
        return (1u << OSK_FURN_MARKER) | (1u << OSK_FURN_CHAIR) | (1u << OSK_FURN_BENCH) | (1u << OSK_FURN_LEAN) | (1u << OSK_FURN_FORGE) |
               (1u << OSK_FURN_ANVIL) | (1u << OSK_FURN_GRINDSTONE) | (1u << OSK_FURN_CHOP) | (1u << OSK_FURN_TANNING) |
               (1u << OSK_FURN_COOK) | (1u << OSK_FURN_ALCHEMY) | (1u << OSK_FURN_ENCHANT) | (1u << OSK_FURN_WORKBENCH) |
               (1u << OSK_FURN_OTHER); /* (those of kFurnBase) */
    default: return 0;
    }
}

/* Clip set + approach side for a marker. side: 0 front, 1 behind, 2 right, 3 left. */
static int furn_use_for(const OskNavFurn *f, const OskNavMarker *m, int *side) {
    const u16 e = m->entry;
    const u8 kind = f->kind;
    const int own = furn_own_use(f->base);
    *side = (e & OSK_FURN_ENTRY_FRONT) ? 0 : (e & OSK_FURN_ENTRY_BEHIND) ? 1 : (e & OSK_FURN_ENTRY_RIGHT) ? 2 : 3;
    if (own >= 0) return own;
    switch (kind) {
    case OSK_FURN_CHAIR: case OSK_FURN_BENCH:
        if (e & OSK_FURN_ENTRY_FRONT) { *side = 0; return FU_SIT_FRONT; }
        if (e & OSK_FURN_ENTRY_LEFT) { *side = 3; return FU_SIT_LEFT; }
        if (e & OSK_FURN_ENTRY_RIGHT) { *side = 2; return FU_SIT_RIGHT; }
        return FU_SIT_FRONT;
    case OSK_FURN_BED:
        if (e & OSK_FURN_ENTRY_RIGHT) { *side = 2; return FU_BED_RIGHT; }
        *side = 3;
        return FU_BED_LEFT;
    case OSK_FURN_BEDROLL: return FU_BEDROLL;
    case OSK_FURN_LEAN: return m->type == OSK_FURN_MARK_LEAN ? FU_LEAN_WALL : FU_LEAN_TABLE;
    case OSK_FURN_FORGE: case OSK_FURN_WORKBENCH: return FU_FORGE;
    case OSK_FURN_ANVIL: return FU_ANVIL;
    case OSK_FURN_GRINDSTONE: return FU_GRIND;
    case OSK_FURN_CHOP: return FU_CHOP;
    case OSK_FURN_TANNING: return FU_TANNING;
    case OSK_FURN_COOK: return FU_COOK;
    case OSK_FURN_ALCHEMY: return FU_ALCHEMY;
    case OSK_FURN_ENCHANT: return FU_ENCHANT;
    default: return -1;
    }
}

static const FurnClip *furn_clip(const Actor *a, int c) {
    const AnimSet *S = &G.sets[a->set];
    if (!S->furn || a->furn_use >= FU_COUNT) return NULL;
    const FurnClip *fc = furn_at(S, a->furn_use, c);
    return fc && fc->ok ? fc : NULL;
}

/* Skyrim's seats: the marker of a chair or bench lies SEAT_UP above the floor its user's root stands on. One at the floor is no
 * seat but a place for an idle of its own (SoldierWallIdle, SearchChest, HideLMarker, WoodPile ...): people sat on the air there. */
#define SEAT_UP 34.f
static int furn_seat(const OskNavFurn *f, const OskNavMarker *mk) {
    return (f->kind != OSK_FURN_CHAIR && f->kind != OSK_FURN_BENCH) || !(f->flags & OSK_FURNF_NIF_MARKERS) || fabsf(mk->pos[2] - f->pos[2]) > 12.f;
}

/* world offset of a model-space displacement (x right, y forward) for heading h */
static void local_to_world(f32 h, f32 dx, f32 dy, f32 out[2]) {
    out[0] = dx * cosf(h) + dy * sinf(h);
    out[1] = -dx * sinf(h) + dy * cosf(h);
}

static OskActorMemberFn s_member;
static void *s_member_user;
void osk_actors_set_member_fn(OskActorMemberFn fn, void *user) { s_member = fn, s_member_user = user; }
static int bed_allowed(const Actor *a, const OskNavFurn *f) {
    return (f->kind != OSK_FURN_BED && f->kind != OSK_FURN_BEDROLL && f->kind != OSK_FURN_MARKER) || !f->owner || f->owner == a->npc_id || !s_member || s_member(s_member_user, a->ref_id, f->owner);
}

static f32 furn_stay(Actor *a);
/* At his seat, bed or counter already, without the way there. */
static void furn_there(Actor *a) {
    memcpy(a->pos, a->furn_pos, sizeof a->pos);
    a->heading = a->furn_heading;
    a->furn_state = FS_LOOP;
    a->furn_clip = FC_LOOP;
    a->furn_w = 1.f;
    a->furn_t = 0.f;
    a->furn_timer = furn_stay(a);
    a->walk_w = 0.f;
    a->path_n = 0;
    G.stats.furn_entered++;
}
#define SPOTS_MAX 24u
#define FURN_VIEWS 160u
/* The idle markers near `around` that are for an animal like it, as furniture. */
static u32 beast_spots(const Actor *a, const f32 around[3], f32 radius, OskNavFurn *f, OskNavMarker *m, OskNavFurnView *out) {
    OskActorSpot at[SPOTS_MAX];
    const u32 n = s_spots ? s_spots(around, radius, at, SPOTS_MAX) : 0;
    u32 k = 0;
    for (u32 i = 0; i < n; i++) {
        if (beast_use(G.sets[a->set].desc->skeleton, at[i].base) < 0) continue;
        memset(&f[k], 0, sizeof f[k]), memset(&m[k], 0, sizeof m[k]);
        f[k].ref = at[i].ref, f[k].base = at[i].base, f[k].kind = OSK_FURN_OTHER, f[k].marker_count = 1;
        f[k].heading = m[k].heading = at[i].heading;
        memcpy(f[k].pos, at[i].pos, sizeof f[k].pos), memcpy(m[k].pos, at[i].pos, sizeof m[k].pos);
        m[k].entry = OSK_FURN_ENTRY_FRONT, m[k].tri = OSK_NAV_NONE;
        out[k].furn = &f[k], out[k].markers = &m[k], out[k].cell_slot = 0;
        k++;
    }
    return k;
}
/* Who is about a place (a sandbox) does one thing after another. TESV.exe 0x5cffb0 and 0x5d1820: every seat, idle marker and
 * piece of work about and one stroll are drawn from by lot, each with the weight of its kind. What he has just done has weight 1,
 * and all the others gain 1 each time; everything begins at 128. */
static int sb_trace(void) {
    static int on = -1;
    if (on < 0) on = getenv("OSK_SANDBOX_TRACE") != NULL;
    return on;
}
static u32 sb_weight(const Actor *a, int kind) { return a->sb_w[kind] ? a->sb_w[kind] : 128u; }
static void sandbox_did(Actor *a, int kind, u32 ref) {
    for (int k = 0; k < SB_COUNT; k++) {
        const u32 w = sb_weight(a, k) + 1u;
        a->sb_w[k] = k == kind ? 1u : (u8)(w > 255u ? 255u : w);
    }
    a->sb_last = ref;
    a->sb_turn++;
}
static int sb_kind(u8 kind) {
    return kind == OSK_FURN_MARKER ? SB_MARKER : kind == OSK_FURN_CHAIR || kind == OSK_FURN_BENCH ? SB_SEAT : SB_WORK;
}
/* The lot of one thing in this turn (the same as often as it is asked for: its clips may still be on their way). The least wins. */
static f32 sb_lot(const Actor *a, u32 ref, u32 m, f32 weight) {
    u32 h = (a->ref_id * 2654435761u) ^ (ref * 2246822519u) ^ (m * 3266489917u) ^ ((u32)a->sb_turn * 668265263u);
    h ^= h >> 15, h *= 2246822519u, h ^= h >> 13, h *= 3266489917u, h ^= h >> 16;
    return -logf(((f32)(h & 0xffffffu) + 1.f) / 16777217.f) / weight;
}
/* How long he is at it (0x5993c0, seconds at the timescale of 20): fSandboxDurationBase 0.2 h x a seat 2, an idle marker 1.5, other
 * things 3; x what an energy of 50 makes of it, 0.75 (a marker 0.875); a quarter more or less. */
static f32 furn_stay(Actor *a) {
    static const f32 s[] = {54.f, 47.f, 81.f};
    return a->round_stay > 0.f ? a->round_stay : s[sb_kind(a->furn_kind)] * (0.75f + 0.5f * rng_f(&a->rng));
}
static int is_child(const Actor *a) { return (a->race >= 0x2C659u && a->race <= 0x2C65Cu) || a->race == 0x108272u; }
/* What not everybody does: a child does not drink, and only children play in the dirt (the idles' conditions). */
static int use_for_him(const Actor *a, int use) {
    return use == FU_DIRT || use == FU_DOLL ? is_child(a) : use != FU_DRINK || !is_child(a);
}
/* Picks a free furniture marker near `around` for the kinds in mask, reserves it and starts walking there.
 * Owned furniture: prefers the actor's own (XOWN = its NPC). only: this reference and no other (0 = any). Returns 1 when a
 * marker was taken. */
static int furn_pick(Actor *a, const f32 around[3], f32 radius, u32 mask, u32 only, const OskCollisionWorld *col) {
    G.furn_waits = 0;
    const int beast = G.sets[a->set].beast_use;
    if (!(G.nav_ok || beast >= 0) || !mask || !G.sets[a->set].furn) return 0;
    const int lots = beast < 0 && !only && a->proc == OSK_PROC_SANDBOX;
    OskNavFurnView fv[FURN_VIEWS];
    OskNavFurn spot_f[SPOTS_MAX];
    OskNavMarker spot_m[SPOTS_MAX];
    u32 n = beast >= 0 ? beast_spots(a, around, radius, spot_f, spot_m, fv) : osk_nav_furniture(around, radius, mask, fv, FURN_VIEWS);
    int best_i = -1, best_m = 0;
    f32 best = 1e30f;
    if (lots && a->may & OSK_AMAY_WANDER) best = sb_lot(a, 0, 0, (f32)sb_weight(a, SB_WANDER));
    for (u32 i = 0; i < n; i++) {
        if (!only && !bed_allowed(a, fv[i].furn)) continue;
        for (u32 m = 0; m < fv[i].furn->marker_count && (!only || fv[i].furn->ref == only); m++) {
            const OskNavMarker *mk = &fv[i].markers[m];
            const int own = beast >= 0 ? beast : furn_own_use(fv[i].furn->base), mark = fv[i].furn->kind == OSK_FURN_MARKER;
            if (reserve_find(fv[i].furn->ref, (u8)m) >= 0 || (own < 0 && !furn_seat(fv[i].furn, mk))) continue;
            /* not by himself: what the game keeps from idle people; to sit or eat only a seat */
            if (!only && (fv[i].furn->flags & OSK_FURNF_NO_SANDBOX || furn_not_idle(fv[i].furn->base) || (own >= 0 && !mark && !furn_sits(own) && !(mask & 1u << OSK_FURN_OTHER)))) continue;
            int side;
            int use = furn_use_for(fv[i].furn, mk, &side);
            if (beast >= 0) use = beast_use(G.sets[a->set].desc->skeleton, fv[i].furn->base);
            if (use < 0 || !use_for_him(a, use)) continue;
            f32 dx = mk->pos[0] - a->pos[0], dy = mk->pos[1] - a->pos[1];
            f32 score = dx * dx + dy * dy;
            if (lots) {
                const f32 up = mk->pos[2] - around[2];
                if (G.sets[a->set].furn_loaded[use] == 2 || fv[i].furn->ref == a->sb_last) continue;
                /* (fSandboxCylinderTop and Bottom; from one marker he does not go to the next one beside it, fSandBoxInterMarkerMinDist) */
                /* (whom a quest has about a place keeps to its storey for seats and work as well: Saadia, hidden in her room upstairs, went
                 * down to the kitchen's chairs under it) */
                if (a->q_dir && (up > 150.f || up < -100.f)) continue;
                if (mark && (up > 150.f || up < -100.f || (sb_weight(a, SB_MARKER) == 1u && score < 100.f * 100.f))) continue;
                score = sb_lot(a, fv[i].furn->ref, m, (f32)sb_weight(a, sb_kind(fv[i].furn->kind)) / (f32)fv[i].furn->marker_count);
                if (score < best) best = score, best_i = (int)i, best_m = (int)m;
                continue;
            }
            if (fv[i].furn->owner && fv[i].furn->owner == a->npc_id) score *= 0.01f;   /* own bed / chair */
            u32 own_way = a->ref_id * 2654435761u ^ fv[i].furn->ref * 2246822519u ^ m;
            score *= 0.5f + rng_f(a->fresh_t > 0.f ? &own_way : &a->rng); /* spread actors over spots (who asks again and again until it is read: for the same one) */
            if (score >= best) continue; /* (before its clips are asked for: each takes memory) */
            if (!furn_use_ready(&G.sets[a->set], use)) { /* A1: loads the use's clips on first use */
                const u8 st = G.sets[a->set].furn_loaded[use];
                G.furn_waits |= st == 0 || st == 3;
                continue;
            }
            best = score, best_i = (int)i, best_m = (int)m;
        }
    }
    if (best_i < 0) {
        if (lots && sb_trace()) OSK_LOGI("actor: %08x about his place: strolls (%u things), turn %u", (unsigned)a->ref_id, n, a->sb_turn);
        return 0;
    }
    const OskNavFurn *f = fv[best_i].furn;
    const OskNavMarker *mk = &fv[best_i].markers[best_m];
    if (lots) {
        int from;
        if (sb_trace()) OSK_LOGI("actor: %08x about his place: %08x (kind %u) of %u, turn %u, use loaded %d", (unsigned)a->ref_id, (unsigned)f->ref, f->kind, n, a->sb_turn,
                                 G.sets[a->set].furn_loaded[furn_use_for(f, mk, &from)]);
        if (!furn_use_ready(&G.sets[a->set], furn_use_for(f, mk, &from))) { /* (the next time without it, or it is there) */
            G.furn_waits = 1;
            return 0;
        }
        sandbox_did(a, sb_kind(f->kind), f->ref);
    }
    s16 res = reserve_take(f->ref, (u8)best_m, a->ref_id);
    if (res < 0) return 0;
    int side;
    reserve_drop(a);
    a->furn_res = res;
    const int there = a->fresh_t > 0.f && !a->q_dir;
    a->furn_use = (u8)furn_use_for(f, mk, &side);
    if (beast >= 0) a->furn_use = (u8)beast_use(G.sets[a->set].desc->skeleton, f->base);
    a->furn_kind = f->kind;
    a->furn_ref = f->ref;
    a->furn_marker = (u8)best_m;
    memcpy(a->furn_pos, mk->pos, sizeof a->furn_pos);
    a->furn_heading = mk->heading;
    /* the enter pose: undo the enter clip's root motion from the marker; clips without root motion start one step
     * away on the entry side, facing the marker heading */
    const FurnClip *ec = furn_clip(a, FC_ENTER), *lc = furn_clip(a, FC_LOOP);
    /* Beds: the marker lies on the mattress (37 up; bedrolls 9), the sleeper's root on the floor (pelvis 53 and 21 above it), or
     * he floats that much over the bed */
    if ((f->kind == OSK_FURN_BED || f->kind == OSK_FURN_BEDROLL) && f->flags & OSK_FURNF_NIF_MARKERS) a->furn_pos[2] = f->pos[2];
    else if (furn_sits(a->furn_use) ? (f->flags & OSK_FURNF_NIF_MARKERS) != 0 : lc && lc->pelvis_z > (a->furn_use < FU_TABLE ? 25.f : 45.f) && a->furn_use != FU_LEDGE) {
        /* the loop clip sits above its root: the root stays on the floor under the marker. Not looked for under a seat: the seat
         * itself is solid, and everybody sat 30 units above his chair (HARDWARE, High Hrothgar's council) */
        int ok = 0;
        f32 gz = ground_any(col, mk->pos[0], mk->pos[1], mk->pos[2] - 20.f, &ok);
        if (furn_sits(a->furn_use)) a->furn_pos[2] = mk->pos[2] - SEAT_UP;
        else if (ok && gz < mk->pos[2]) a->furn_pos[2] = gz;
    }
    if (beast >= 0 || f->kind == OSK_FURN_MARKER) { /* (a marker floats over the ground or lies in it) */
        int on = 0;
        const f32 gz = ground_any(col, mk->pos[0], mk->pos[1], mk->pos[2] + 32.f, &on);
        if (on && fabsf(gz - mk->pos[2]) < 96.f) a->furn_pos[2] = gz;
    }
    f32 dl = ec ? sqrtf(ec->dpos[0] * ec->dpos[0] + ec->dpos[1] * ec->dpos[1]) : 0.f;
    if ((!ec || a->furn_use >= FU_TABLE) && dl <= 8.f && (f->flags & OSK_FURNF_NIF_MARKERS || f->kind == OSK_FURN_MARKER || beast >= 0)) { /* he sets to it where he stands */
        memcpy(a->furn_from, a->furn_pos, sizeof a->furn_from);
        a->furn_from_h = mk->heading;
    } else if (ec && dl > 8.f) {
        a->furn_from_h = wrap_pi(mk->heading + ec->dyaw);
        f32 w[2];
        local_to_world(wrap_pi(mk->heading + 0.5f * ec->dyaw), ec->dpos[0], ec->dpos[1], w);
        a->furn_from[0] = a->furn_pos[0] - w[0];
        a->furn_from[1] = a->furn_pos[1] - w[1];
    } else {
        static const f32 kDir[4][2] = {{0.f, 1.f}, {0.f, -1.f}, {1.f, 0.f}, {-1.f, 0.f}};
        f32 w[2];
        local_to_world(mk->heading, kDir[side][0] * 64.f, kDir[side][1] * 64.f, w);
        a->furn_from[0] = a->furn_pos[0] + w[0];
        a->furn_from[1] = a->furn_pos[1] + w[1];
        a->furn_from_h = mk->heading;
    }
    int ok = 0;
    f32 gz = ground_any(col, a->furn_from[0], a->furn_from[1], a->furn_pos[2], &ok);
    a->furn_from[2] = ok ? gz : a->pos[2];
    a->furn_state = FS_GOTO;
    a->mode = MODE_WALK;
    a->hidden_t = a->blocked_t = 0.f;
    G.stats.furn_picks++;
    if (there) furn_there(a);
    else move_to_free(a, a->furn_from[0], a->furn_from[1], a->furn_from[2]);
    return 1;
}

static struct { u32 ref, frame; } s_tested; /* whom osk_actors_test_furniture has in hand: his package does not call him away meanwhile */
int osk_actors_test_furniture(u32 actor, u32 ref, const OskCollisionWorld *col, char *what, u32 cap) {
    static const char *const st[] = {"none", "goes", "turns", "enters", "at it", "leaves"};
    Actor *who = NULL;
    f32 near2 = 1e12f;
    const OskNavFurn *f = osk_nav_furniture_ref(ref);
    if (what && cap) snprintf(what, cap, f ? "nobody here" : "no such furniture near");
    for (u32 i = 0; f && i < MAX_ACTORS; i++) {
        Actor *a = &G.actors[i];
        if (!a->active || a->combat_dead || !G.sets[a->set].furn) continue;
        const f32 dx = a->pos[0] - f->pos[0], dy = a->pos[1] - f->pos[1], d2 = a->furn_ref == ref && a->furn_state ? 0.f : dx * dx + dy * dy;
        if (actor ? a->ref_id == actor : d2 < near2) who = a, near2 = d2;
    }
    if (!who) return 0;
    s_tested.ref = who->ref_id, s_tested.frame = G.frame;
    if (!(who->furn_state && who->furn_ref == ref)) {
        if (who->furn_state) furn_cancel(who);
        furn_pick(who, f->pos, 400.f, ~0u, ref, col);
    }
    const FurnClip *c = furn_clip(who, who->furn_clip);
    if (what && cap)
        snprintf(what, cap, "%08x use %d %s, clip %d (%.2f of %.2f s) pelvis %.0f at %.0f %.0f %.0f h%.2f, props %u | from %.0f %.0f %.0f to %.0f %.0f %.0f path %d/%d wait %d blocked %.1f", (unsigned)who->ref_id, who->furn_use, st[who->furn_state],
                 who->furn_clip, (double)who->furn_t, c ? (double)c->clip.duration : 0., c ? (double)c->pelvis_z : 0., (double)who->pos[0], (double)who->pos[1], (double)who->pos[2],
                 (double)who->heading, who->prop_n, (double)who->furn_from[0], (double)who->furn_from[1], (double)who->furn_from[2], (double)who->furn_pos[0], (double)who->furn_pos[1],
                 (double)who->furn_pos[2], who->path_i, who->path_n, who->path_wait, (double)who->blocked_t);
    if (who->furn_state == FS_LOOP) who->furn_timer = 1e6f;
    return who->furn_state == FS_LOOP ? 2 : 1;
}

static void furn_start_exit(Actor *a) {
    const FurnClip *xc = furn_clip(a, FC_EXIT);
    f32 dl = xc ? sqrtf(xc->dpos[0] * xc->dpos[0] + xc->dpos[1] * xc->dpos[1]) : 0.f;
    if (xc && dl > 8.f) { /* the exit end pose follows the clip's root motion */
        a->furn_from_h = wrap_pi(a->furn_heading - xc->dyaw);
        f32 w[2];
        local_to_world(wrap_pi(a->furn_heading - 0.5f * xc->dyaw), xc->dpos[0], xc->dpos[1], w);
        a->furn_from[0] = a->furn_pos[0] + w[0];
        a->furn_from[1] = a->furn_pos[1] + w[1];
    }
    a->furn_state = FS_EXIT;
    a->furn_clip = FC_EXIT;
    a->furn_t = 0.f;
}

static void furn_cancel(Actor *a) {
    /* Only return to furn_from if cancelled while elevated (bed/chair/bench) above the grounded entry point. */
    if (a->furn_state >= FS_ENTER && a->furn_state < FS_EXIT &&
        (a->furn_from[0] != 0.f || a->furn_from[1] != 0.f) && a->pos[2] - a->furn_from[2] > 8.f) {
        f32 dx = a->pos[0] - a->furn_from[0], dy = a->pos[1] - a->furn_from[1];
        if (dx * dx + dy * dy < 256.f * 256.f) {
            a->pos[0] = a->furn_from[0];
            a->pos[1] = a->furn_from[1];
            a->pos[2] = a->furn_from[2];
        }
    }
    reserve_drop(a);
    a->furn_state = FS_NONE;
    a->furn_w = 0.f;
    a->ground_t = 0.f;
}

/* The clip he is at, and the next one of its round when it is over. 1 = he may get up out of it. */
static int furn_loop_step(Actor *a, f32 dt) {
    const FurnClip *c = furn_clip(a, a->furn_clip);
    if (!c) a->furn_clip = FC_LOOP, c = furn_clip(a, FC_LOOP);
    if (!c) { a->furn_t = 0.f; return 1; }
    a->furn_t += dt;
    if (a->furn_t >= c->clip.duration) {
        const int next = a->furn_clip == FC_LOOP ? FC_LOOP2 : a->furn_clip + 1;
        a->furn_t = c->clip.duration > 0.f ? fmodf(a->furn_t, c->clip.duration) : 0.f;
        a->furn_clip = (u8)(next < FC_COUNT && furn_clip(a, next) ? next : FC_LOOP);
    }
    return a->furn_clip == FC_LOOP;
}

/* Furniture states after the walk. Returns 1 while the actor is busy with its marker. */
static int furn_update(Actor *a, f32 dt) {
    const FurnClip *c;
    f32 dur, s;
    switch (a->furn_state) {
    case FS_ALIGN: { /* turn to the enter pose, then step onto it */
        f32 dh = wrap_pi(a->furn_from_h - a->heading), turn = 3.0f * dt;
        a->heading = wrap_pi(a->heading + (dh > turn ? turn : dh < -turn ? -turn : dh));
        if (fabsf(dh) < 0.15f) {
            memcpy(a->pos, a->furn_from, sizeof a->pos);
            a->heading = a->furn_from_h;
            a->furn_state = FS_ENTER;
            a->furn_clip = FC_ENTER;
            a->furn_t = 0.f;
            G.stats.furn_entered++;
            a->furn_timer = furn_stay(a); /* (nothing to step onto: he works at once, and as long as at the others) */
            if (!furn_clip(a, FC_ENTER)) { a->furn_state = FS_LOOP; a->furn_clip = FC_LOOP; }
        }
        return 1;
    }
    case FS_ENTER:
        c = furn_clip(a, FC_ENTER);
        dur = c ? c->clip.duration : 0.5f;
        a->furn_t += dt;
        a->furn_w = approach(a->furn_w, 1.f, dt * 5.f);
        s = dur > 0.f ? a->furn_t / dur : 1.f;
        if (s > 1.f) s = 1.f;
        for (int k = 0; k < 3; k++) a->pos[k] = a->furn_from[k] + (a->furn_pos[k] - a->furn_from[k]) * s;
        a->heading = wrap_pi(a->furn_from_h + wrap_pi(a->furn_heading - a->furn_from_h) * s);
        if (a->furn_t >= dur) {
            a->furn_state = FS_LOOP;
            a->furn_clip = FC_LOOP;
            a->furn_t = 0.f;
            a->furn_timer = furn_stay(a); /* sandbox: use it for a while */
        }
        return 1;
    case FS_LOOP:
        a->furn_w = approach(a->furn_w, 1.f, dt * 5.f);
        memcpy(a->pos, a->furn_pos, sizeof a->pos);
        a->heading = a->furn_heading;
        const int first = furn_loop_step(a, dt);
        if (a->q_dir == 1 && a->q_seat && a->q_seat == a->furn_ref) return 1; /* his package's own seat: until it has him elsewhere */
        /* asleep, or told to sit: as long as the package runs (everybody rose after 20 to 60 s, and said hello) */
        if (a->q_dir ? a->q_dir == 1 && (a->q_rests == OSK_ACTOR_REST_SLEEP || a->q_rests == OSK_ACTOR_REST_SIT) : a->proc == OSK_PROC_SLEEP || a->proc == OSK_PROC_SIT || a->proc == OSK_PROC_IDLE_MARKER || a->furn_use == FU_BEAR_LIES) return 1;
        if (a->furn_timer > 0.f && (a->furn_timer -= dt) <= 0.f) {
            if (first || a->furn_kind == OSK_FURN_MARKER) furn_start_exit(a);
            else a->furn_timer = 1e-3f; /* at the end of the round */
        }
        return 1;
    case FS_EXIT:
        c = furn_clip(a, FC_EXIT);
        dur = c ? c->clip.duration : 0.5f;
        a->furn_t += dt;
        s = dur > 0.f ? a->furn_t / dur : 1.f;
        if (s > 1.f) s = 1.f;
        for (int k = 0; k < 3; k++) a->pos[k] = a->furn_pos[k] + (a->furn_from[k] - a->furn_pos[k]) * s;
        a->heading = wrap_pi(a->furn_heading + wrap_pi(a->furn_from_h - a->furn_heading) * s);
        if (s > 0.8f) a->furn_w = approach(a->furn_w, 0.f, dt * 6.f);
        if (a->furn_t >= dur) {
            furn_cancel(a);
            a->mode = MODE_IDLE;
            a->timer = a->round_stay > 0.f ? 0.f : 2.f + 4.f * rng_f(&a->rng);
            a->round_stay = 0.f; /* (on his round: on to the next) */
            if (a->pending_apply) { a->pending_apply = 0; apply_entry(a, a->entry); }
        }
        return 1;
    default:
        return 0;
    }
}

/* New package for a loaded actor: where to wander, or where to go. */
static void apply_entry(Actor *a, int entry) {
    if (a->furn_state == FS_ENTER || a->furn_state == FS_LOOP) { /* stand up first, then follow the new package */
        a->entry = (s16)entry;
        a->pending_apply = 1;
        furn_start_exit(a);
        return;
    }
    if (a->furn_state == FS_EXIT) { a->entry = (s16)entry; a->pending_apply = 1; return; }
    if (a->furn_state) furn_cancel(a);
    a->entry = (s16)entry;
    a->round = 0, a->round_stay = 0.f;
    a->travel = TRAVEL_NONE;
    a->proc = 0;
    a->pk_sneak = 0;
    const OskSimActor *sm = sim_of(a);
    const OskRecSchedEntry *e = sm && entry >= 0 ? osk_sched_entry(&G.sched, sm->row, (u32)entry) : NULL;
    if (!e) return;
    const OskRecPackage *p = osk_sched_package(&G.sched, e->package);
    u8 proc = p ? p->proc : OSK_PROC_SANDBOX;
    a->speed_class = p ? osk_package_speed(p->pkdt_flags, p->speed) : 0;
    a->pk_sneak = p && (p->pkdt_flags & PKDT_ALWAYS_SNEAK);
    a->proc = proc;
    a->may = p && proc == OSK_PROC_SANDBOX && s_pack.may ? (u8)s_pack.may(s_pack.may_user, e->package) : OSK_AMAY_ALL;
    f32 rad = e->radius;
    switch (proc) {
    case OSK_PROC_SLEEP: case OSK_PROC_SIT: case OSK_PROC_EAT:
        rad = rad < 256.f ? 256.f : rad > 1024.f ? 1024.f : rad; break; /* F5: furniture within this radius */
    case OSK_PROC_WAIT: case OSK_PROC_IDLE_MARKER:
        rad = 64.f; break;
    case OSK_PROC_TRAVEL: rad = p->loc_radius > 0 && p->loc_radius < 96 ? fmaxf((f32)p->loc_radius, 48.f) : 96.f; break;
    default: rad = rad < 128.f ? 128.f : rad > 1024.f ? 1024.f : rad; break;
    }
    const int stands = proc == OSK_PROC_TRAVEL || proc == OSK_PROC_WAIT; /* (once there: a guard at his post, a mannequin on its stand) */
    OskSchedLoc dst;
    f32 dpos[3];
    /* issue #10: alias / procedure-tree destinations come from the schedule target hook (engine/quest) */
    if (!osk_sched_entry_dest(&G.sched, sm->row, (u32)entry, a->ref_id, &dst, dpos)) { /* sandbox where we are */
        memcpy(a->home, a->pos, sizeof a->home);
        a->home_radius = stands ? 0.f : rad < 384.f ? rad : 384.f;
        return;
    }
    if (proc == OSK_PROC_SANDBOX && !(a->may & OSK_AMAY_WANDER) && rad > 256.f) rad = 256.f; /* (as near as the idle markers he may go to) */
    a->home_radius = stands ? 0.f : rad;
    if (!osk_sched_loc_eq(dst, G.loc)) { /* leave: through a door if there is one, else vanish out of view */
        f32 ap[3];
        a->door_ref = osk_sched_route_to(&G.sched, G.loc, a->pos, dst, dpos, ap, &a->door_next, a->door_exit, &a->door_heading);
        if (getenv("OSK_WALK_TRACE")) OSK_LOGI("actor: %08x leaves by its package %08x for %08x/%08x (%.0f %.0f %.0f), door %08x", (unsigned)a->ref_id,
                                                  (unsigned)e->package, (unsigned)dst.world, (unsigned)dst.cell, (double)dpos[0], (double)dpos[1], (double)dpos[2], (unsigned)a->door_ref);
        a->travel = a->door_ref ? TRAVEL_DOOR : TRAVEL_VANISH;
        if (a->door_ref) { memcpy(a->home, ap, sizeof a->home); move_to(a, ap[0], ap[1], ap[2]); }
        a->mode = MODE_TRAVEL;
        a->hidden_t = a->blocked_t = 0.f;
        return;
    }
    memcpy(a->home, dpos, sizeof a->home);
    f32 dx = dpos[0] - a->pos[0], dy = dpos[1] - a->pos[1];
    if (dx * dx + dy * dy > rad * rad) {
        a->travel = TRAVEL_HOME;
        a->mode = MODE_TRAVEL;
        a->hidden_t = a->blocked_t = 0.f;
        move_to(a, dpos[0], dpos[1], dpos[2]);
    }
    if (proc == OSK_PROC_SLEEP || proc == OSK_PROC_SIT || proc == OSK_PROC_EAT) a->timer = 0.f; /* look for furniture now */
}

/* His schedule would take him elsewhere, but a quest has him here: he stays. (Just loaded, he is on his schedule for the frame
 * until the quest's directive comes: Delphine by the dead dragon at Kynesgrove, loaded where no ground was, "went" to her inn
 * within that frame, was loaded again, and so on: nobody there to talk to, MQ106 150.) */
static int held_here(Actor *a) {
    if (!G.held_fn || !G.held_fn(G.held_user, a->ref_id)) return 0;
    a->travel = TRAVEL_NONE;
    a->mode = MODE_IDLE;
    a->path_n = 0;
    a->timer = 1.f;
    return 1;
}
/* Go through the door / vanish: hand the actor to the low simulation at the other side and free the slot. */
static void actor_leave(Actor *a, OskSchedLoc loc, const f32 pos[3], f32 heading, int door) {
    OskSimActor *sm = sim_of(a);
    if (!sm) return;
    went_on(a, 1);
    memcpy(a->pos, pos, sizeof a->pos);
    a->heading = heading;
    actor_release(a);       /* writes pos/heading, loc = current */
    sm->loc = loc;
    if (door) sm->flags |= OSK_SIM_F_DOOR;
    G.stats.sched_transitions++;
}

/* Who was on his way when the player came, through a door before him or on the road: as far along it as the time allows, on
 * the way the navmesh has, and on from there. While the floor and the navmesh are still to come, and under the loading screen,
 * he waits. (He was put at its end at once, or straight through his next door: nobody was there, #263.) 1 = he walks. */
static int way_on(Actor *a, const OskCollisionWorld *col) {
    if (G.nav_ok && !osk_nav_locate(a->pos, NULL)) return 0;
    if (a->fresh_way == 1) {
        a->fresh_way = 2;
        move_to(a, a->goal[0], a->goal[1], a->goal[2]);
    }
    path_poll(a);
    if (a->mode == MODE_IDLE || a->path_wait) return 0;
    const f32 at[2] = {a->pos[0], a->pos[1]};
    while (a->way_gone > 0.f && a->path_i < a->path_n) {
        const f32 *to = a->path[a->path_i], dx = to[0] - a->pos[0], dy = to[1] - a->pos[1], dz = to[2] - a->pos[2], d = sqrtf(dx * dx + dy * dy);
        const f32 k = d > a->way_gone ? a->way_gone / d : 1.f;
        a->pos[0] += dx * k, a->pos[1] += dy * k, a->pos[2] += dz * k;
        if (d > 1.f) a->heading = atan2f(dx, dy);
        a->way_gone -= d;
        if (k < 1.f || a->path_i + 1 >= a->path_n) break;
        a->path_i++;
        a->target[0] = a->path[a->path_i][0], a->target[1] = a->path[a->path_i][1];
    }
    a->way_gone = 0.f;
    if (a->pos[0] != at[0] || a->pos[1] != at[1]) {
        int ok = 0;
        const f32 z = ground_any(col, a->pos[0], a->pos[1], a->pos[2], &ok);
        if (ok) a->pos[2] = z;
    }
    if (G.curtain) return 0;
    a->fresh_t = 0.f;
    return 1;
}

static int sim_skip_cb(void *user, u32 ref) {
    (void)user;
    return ref_dead(ref) || fol_follows(ref);
}
static void sim_respawn_cb(void *user, u32 ref) {
    (void)user;
    /* Clear dead state when an off-cell actor's respawn timer finishes. */
    for (u32 i = 0; i < DEAD_MAX; i++) {
        if (G.dead_refs[i] == ref && !(G.dead_flags[i] & 1u)) {
            G.dead_refs[i] = 0u;
            G.dead_hours[i] = 0.f;
            G.dead_flags[i] = 0u;
            break;
        }
    }
}
static void sim_update(void) {
    if (!G.sim_count) return;
    u64 t0 = osk_time_us();
    if (G.ref_fn) sims_wake(32);
    /* Initialize batch state on first run (last_minute < 0 triggers initial placement of all actors). */
    if (G.last_eval_hour < -50.f) {
        memset(&G.sched_batch, 0, sizeof G.sched_batch);
        G.sched_batch.last_minute = -1;
        G.last_eval_hour = G.hour;
    }
    const u32 slice = G.cfg.sim_per_frame ? (G.cfg.sim_per_frame < 16u ? G.cfg.sim_per_frame : 16u) : 8u;
    const f32 gh = G.has_game_hours ? G.game_hours : ((f32)G.day * 24.f + G.hour);
    G.stats.sched_transitions += osk_sched_sim_tick_batch(
        &G.sched, G.sims, G.sim_count, &G.sched_batch, G.hour, G.dow, gh, sched_allow(), G.loc,
        G.last_player_pos, G.cfg.spawn_radius, slice, sim_visible, sim_skip_cb, sim_respawn_cb, NULL);
    G.last_eval_hour = G.hour;
    G.stats.sim_us = (u32)(osk_time_us() - t0);
}

/* ------------------------------------------------------------------ behaviour */
static void anim_event(void *user, const OskAnimEvent *ev, const char *text) {
    Actor *a = (Actor *)user;
    (void)ev;
    const char *ename = text ? text : "";
    if (G.event_fn) G.event_fn(G.event_user, a->ref_id, ename, a->pos);
    if (ename[0]) osk_actors_dispatch_anim_event(a->ref_id, ename);
    G.stats.events++;
}


/* Picks a wander target around home; returns 1 when accepted. */
static int pick_wander(Actor *a, const OskCollisionWorld *col) {
    f32 ang = rng_f(&a->rng) * 6.2831853f, rad = (0.3f + 0.7f * rng_f(&a->rng)) * a->home_radius;
    f32 tx = a->home[0] + sinf(ang) * rad, ty = a->home[1] + cosf(ang) * rad;
    f32 dir[3] = {tx - a->pos[0], ty - a->pos[1], 0.f};
    f32 len = sqrtf(dir[0] * dir[0] + dir[1] * dir[1]);
    f32 o[3] = {a->pos[0], a->pos[1], a->pos[2] + 48.f * a->scale};
    OskRayHit hit;
    int ok = 0;
    if (G.nav_ok) { /* F5: any navmesh spot within the radius (the path goes around obstacles) */
        f32 p[3] = {tx, ty, a->home[2]}, nz;
        /* (on it, not beside it: the wall there is hollow. From in there the nearest navmesh was the next room's, and Dragonsreach's
         * prisoner was out of his cell) */
        if (len >= 32.f && osk_nav_over(p, &nz) && fabsf(nz - a->home[2]) < 160.f) {
            /* (beside a stair the navmesh reaches into the wall: Nirya stood in one in the Arcanaeum; nor over a hole, whose floor is
             * the room's below) */
            p[2] = nz;
            if (col && solid_here(tx, ty) && !bears((void *)(uintptr_t)col, p)) return 0;
            move_to_free(a, tx, ty, nz);
            return 1;
        }
        f32 here[3] = {a->pos[0], a->pos[1], a->pos[2]};
        if (osk_nav_locate(here, NULL)) return 0; /* on the navmesh: only navmesh targets */
    }
    f32 tz = ground_z(col, tx, ty, a->pos[2], &ok);
    if (len < 32.f || !ok || fabsf(tz - a->pos[2]) > len * 0.6f || !col || osk_collision_raycast(col, o, dir, len + 32.f, &hit))
        return 0;
    move_to(a, tx, ty, tz);
    a->path_wait = 0;
    if (a->nav_ticket) { osk_nav_cancel(a->nav_ticket); a->nav_ticket = 0; }
    return 1;
}

/* A guard walks from marker to marker, and stands at each as long as it says; with one marker only he keeps to it. 1: he is on his round. */
#define ROUND_NONE 0xffffffffu
static int walk_round(Actor *a, const OskCollisionWorld *col) {
    const OskSimActor *sm = sim_of(a);
    const OskRecSchedEntry *e = sm && a->entry >= 0 ? osk_sched_entry(&G.sched, sm->row, (u32)a->entry) : NULL;
    if (!e || a->round == ROUND_NONE || !s_pack.round) return 0;
    if (a->round_stay > 0.f) { /* there: he does what the marker is for, else he looks where it points */
        if (a->round_stay > 2.f && furn_pick(a, a->home, 96.f, 1u << OSK_FURN_MARKER, a->round, col)) return 1;
        if (a->round_stay > 2.f && G.furn_waits) { a->timer = 0.25f, a->round_stay -= 0.25f; return 1; }
        a->timer = a->round_stay, a->round_stay = 0.f;
        return 1;
    }
    u32 w = 0, c = 0;
    f32 p[4], stay = 0.f;
    const int is = s_pack.round(s_pack.round_user, e->package, a->ref_id, &a->round, &w, &c, p, &stay);
    const OskSchedLoc l = {w, c};
    if (!is || !osk_sched_loc_eq(l, G.loc)) { a->round = ROUND_NONE; return 0; }
    memcpy(a->home, p, sizeof a->home);
    if (is == 2) { a->home_radius = fminf(a->home_radius, 128.f), a->round = ROUND_NONE; return 0; }
    a->round_h = p[3], a->round_stay = stay;
    a->travel = TRAVEL_HOME, a->mode = MODE_TRAVEL;
    a->hidden_t = a->blocked_t = 0.f;
    move_to(a, p[0], p[1], p[2]);
    return 1;
}

static int combat_behave(Actor *a, const OskCollisionWorld *col, f32 dt);
static const OskAnimClip *combat_clip(const Actor *a, const AnimSet *S, f32 *t, f32 *end);

/* ---- T-CHARS4: dragon fight (OSK_ASET_DRAGON) ----
 * Scripted, not Skyrim's flight AI: with a combat target the dragon takes off (if grounded), circles the target
 * (radius DRAGON_CIRCLE_R, DRAGON_ALT above it), hovers for a fire breath, circles again, lands next to the target and
 * fights on the ground (bite in reach, fire breath at range) for DRAGON_GROUND_S, then takes off again. Killed in the
 * air it falls (mtdeathintro) and plays its death clip where it hits the ground; what becomes of the body and its soul is
 * its script's (DragonActorScript -> MQKillDragonScript.DeathSequence -> DragonSouls, MQ104 stage 90). Breath ticks and land/takeoff
 * go to the app through osk_actors_set_dragon_callback. Distances/timings are [ASSUMED] (no flight AI data). */
enum { DS_NONE = 0, DS_PATROL, DS_TAKEOFF, DS_CIRCLE, DS_HOVER_BREATH, DS_APPROACH, DS_LAND, DS_GROUND, DS_GROUND_BREATH,
       DS_BITE, DS_FALL, DS_DEAD,
       /* close-range attacks, the crash landing, perching on a rooftop / word wall (osk_actors_dragon_add_perch) */
       DS_WING, DS_TAIL, DS_CRASH, DS_PERCH_FLY, DS_PERCH };
static int d_dying(u8 st) { return st == DS_FALL || st == DS_DEAD; }
static int d_on_ground(u8 st) { return (st >= DS_GROUND && st <= DS_DEAD) || st == DS_WING || st == DS_TAIL || st == DS_CRASH; }
#define DRAGON_CRASH_HEALTH 0.45f /* an airborne dragon hurt this far comes down hard, once */
#define PERCH_MAX 16
static struct { f32 pos[3], heading; u8 kind, used, pad[2]; } s_perch[PERCH_MAX];
static void cev(const Actor *a, u32 ev, u32 form, const f32 pos[3]);
#define DRAGON_CIRCLE_R 1700.f
#define DRAGON_ALT 1000.f
#define DRAGON_FLY_V 900.f
#define DRAGON_GROUND_MIN_S 8.0f       /* GMST fCombatGroundAttackTimeMin */
#define DRAGON_GROUND_MAX_S 17.0f      /* GMST fCombatGroundAttackTimeMax */
#define DRAGON_LAND_FROM 400.f        /* no higher over the place when it begins to land */
#define DRAGON_LAND_SEARCH_DIST 3000.0f /* fDragonLandingForPlayerSearchDist:GENERAL */
#define DRAGON_LAND_NAV_SIZE 250.0f     /* fDragonLandingForPlayerNavMeshSize:GENERAL */
#define DRAGON_BREATH_RANGE 2000.f
#define DRAGON_EVENT_R 40960.f /* (as far as its roar carries: SOMMono40960) */ /* issue #4: its clips' events (sounds) reach the app from this far */

static void d_play(Actor *a, int clip, int loop) {
    static int trace = -1;
    if (trace < 0) trace = getenv("OSK_DRAGON_TRACE") != NULL;
    if (trace && (!a->d_on || a->d_clip != clip)) OSK_LOGI("dragon %08x clip %d at %.0f %.0f %.0f", (unsigned)a->ref_id, clip, (double)a->pos[0], (double)a->pos[1], (double)a->pos[2]);
    if (!a->d_on || a->d_clip != clip) a->d_clip_t = 0.f;
    a->d_clip = (s8)clip;
    a->d_on = 1;
    a->d_loop = (u8)loop;
}
static void d_stop(Actor *a) { a->d_on = 0; }
static f32 d_dur(const AnimSet *S, int c, f32 fallback) { return S->have[c] && S->clip[c].duration > 0.f ? S->clip[c].duration : fallback; }
static void d_state(Actor *a, u8 st) {
    static int trace = -1;
    if (trace < 0) trace = getenv("OSK_DRAGON_TRACE") != NULL;
    if (trace && st != a->dstate)
        OSK_LOGI("dragon %08x state %u -> %u at %.0f %.0f %.0f (target %.0f %.0f %.0f reach %.0f)", (unsigned)a->ref_id, a->dstate, st,
                 (double)a->pos[0], (double)a->pos[1], (double)a->pos[2], (double)a->combat_target[0], (double)a->combat_target[1],
                 (double)a->combat_target[2], (double)a->combat_reach);
    a->dstate = st;
    a->d_t = a->d_down = 0.f;
    a->d_sub = 0;
    a->combat_hit_fired = 0;
}
static f32 d_terrain(const OskCollisionWorld *col, f32 x, f32 y, f32 fallback) {
    f32 z, n[3];
    return col && osk_collision_terrain_height(col, x, y, &z, n) ? z : fallback;
}
static void d_event(Actor *a, u32 ev, const f32 dir[3]) {
    static const f32 up[3] = {0.f, 0.f, 1.f};
    if (G.dragon_fn) G.dragon_fn(G.dragon_user, a->ref_id, ev, a->pos, dir ? dir : up);
}
static void d_event_at(Actor *a, u32 ev, const f32 pos[3], const f32 dir[3]) {
    if (G.dragon_fn) G.dragon_fn(G.dragon_user, a->ref_id, ev, pos, dir);
}
static f32 d_face(Actor *a, f32 tx, f32 ty, f32 rate, f32 dt) {
    f32 dh = wrap_pi(atan2f(tx - a->pos[0], ty - a->pos[1]) - a->heading), m = rate * dt;
    a->heading = wrap_pi(a->heading + (dh > m ? m : dh < -m ? -m : dh));
    return fabsf(dh);
}
/* Something built or a rock (no ground) between the two places. */
static int d_wall(const OskCollisionWorld *col, const f32 from[3], const f32 to[3], f32 less) {
    const f32 v[3] = {to[0] - from[0], to[1] - from[1], to[2] - from[2]}, l = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    OskRayHit hit;
    return col && l > less + 1.f && osk_collision_raycast(col, from, v, l - less, &hit) && !hit.terrain;
}
/* Can it see whom it fights: with a tower between them it neither shouts nor bites. */
static int d_sees(const Actor *a, const OskCollisionWorld *col, const f32 T[3]) {
    const f32 o[3] = {a->pos[0], a->pos[1], a->pos[2] + 200.f * a->scale}, t[3] = {T[0], T[1], T[2] + 90.f};
    return !d_wall(col, o, t, 40.f);
}
/* On the wing it goes over what stands in its way (a tower is higher than it circles): from 900 units off it climbs, nearer than
 * 380 it does nothing else, and it comes down again only where there is nothing built under it. A row across its wings a frame,
 * from one end to the other. */
#define DRAGON_WING 640.f /* how far a wing of its reaches when it beats them */
static void d_fly_over(Actor *a, const OskCollisionWorld *col, f32 to[3]) {
    const f32 *at = a->pos, dx = to[0] - at[0], dy = to[1] - at[1], l = sqrtf(dx * dx + dy * dy);
    if (!col) return;
    const f32 ux = l > 1.f ? dx / l : sinf(a->heading), uy = l > 1.f ? dy / l : cosf(a->heading), r = l + 250.f < 900.f ? l + 250.f : 900.f;
    const u32 k = G.frame % OSK_ARRAY_COUNT(a->d_ahead);
    const f32 w = DRAGON_WING * 0.5f * a->scale * ((f32)k - 2.f), dir[3] = {ux, uy, 0.f};
    OskRayHit hit;
    a->d_ahead[k] = 0.f;
    for (int low = 0; low < 2; low++) { /* (its back, and what hangs under it) */
        const f32 o[3] = {at[0] - uy * w, at[1] + ux * w, at[2] + (low ? -400.f : 150.f)};
        if (osk_collision_raycast(col, o, dir, r, &hit) && !hit.terrain && (a->d_ahead[k] <= 0.f || hit.distance < a->d_ahead[k])) a->d_ahead[k] = hit.distance + 1.f;
    }
    f32 near = 1e9f;
    for (u32 i = 0; i < OSK_ARRAY_COUNT(a->d_ahead); i++) if (a->d_ahead[i] > 0.f && a->d_ahead[i] < near) near = a->d_ahead[i];
    const f32 up[3] = {at[0], at[1], at[2] + 700.f}, back[3] = {at[0], at[1], at[2] + 150.f}, under[3] = {at[0] - uy * w, at[1] + ux * w, at[2] + 150.f}, down[3] = {0.f, 0.f, -1.f};
    if (near < 1e9f && !d_wall(col, back, up, 0.f)) { /* (under the roof of a cave it goes as it did) */
        if (to[2] < at[2] + 600.f) to[2] = at[2] + 600.f;
        if (near < 380.f) to[0] = at[0] + ux, to[1] = at[1] + uy;
    } else if (to[2] < at[2] && osk_collision_raycast(col, under, down, 700.f, &hit) && !hit.terrain && to[2] < hit.point[2] + 540.f) to[2] = hit.point[2] + 540.f;
}
/* What is built nearer than its wings reach pushes it off to the other side: taking off by a tower, or hovering there, it beat them
 * right through the wall. One look a frame, round it in eight. */
static void d_keep_off(Actor *a, const OskCollisionWorld *col, f32 dt) {
    const f32 w = a->heading + 0.7853982f * (f32)(G.frame & 7u), dir[3] = {sinf(w), cosf(w), 0.f}, o[3] = {a->pos[0], a->pos[1], a->pos[2] + 160.f * a->scale};
    const f32 want = (DRAGON_WING + 120.f) * a->scale, less = 1.f - (dt < 0.2f ? dt : 0.2f) * 4.f;
    OskRayHit hit;
    for (int k = 0; k < 2; k++) a->d_off[k] *= less;
    if (col && osk_collision_raycast(col, o, dir, want, &hit) && !hit.terrain)
        for (int k = 0; k < 2; k++) a->d_off[k] -= dir[k] * (want - hit.distance) * 40.f * (dt < 0.05f ? dt : 0.05f);
    for (int k = 0; k < 2; k++) a->pos[k] += a->d_off[k] * dt;
}
/* Room for a dragon to come down at p: level ground, nothing in the way, nothing over it. 2: room for its wings as well. */
#define DRAGON_ROOM 480.f
static int d_room(const OskCollisionWorld *col, const f32 p[3]) {
    int wide = 1;
    for (int i = 0; i < 4; i++) {
        const f32 x = p[0] + (i & 1 ? 150.f : -150.f), y = p[1] + (i & 2 ? 150.f : -150.f), low[3] = {x, y, p[2] + 200.f}, high[3] = {x, y, p[2] + 2000.f};
        if (!G.loc.cell && d_wall(col, low, high, 0.f)) return 0;
    }
    for (u32 i = 0; col && i < 8; i++) {
        const f32 w = 0.7853982f * (f32)i, o[3] = {p[0], p[1], p[2] + 160.f}, dir[3] = {sinf(w), cosf(w), 0.f};
        OskRayHit hit;
        int ok = 0;
        const f32 z = ground_any(col, p[0] + dir[0] * DRAGON_ROOM, p[1] + dir[1] * DRAGON_ROOM, p[2], &ok);
        if (!ok || fabsf(z - p[2]) > 140.f) return 0;
        if (osk_collision_raycast(col, o, dir, DRAGON_WING * 1.5f, &hit)) {
            if (hit.distance < DRAGON_ROOM) return 0;
            if (!hit.terrain) wide = 0;
        }
    }
    return wide ? 2 : 1;
}
static f32 d_roll_ground_dur(Actor *a) {
    return DRAGON_GROUND_MIN_S + (DRAGON_GROUND_MAX_S - DRAGON_GROUND_MIN_S) * rng_f(&a->rng);
}
/* Sample candidate landing spots around T within fDragonLandingForPlayerSearchDist (3000 u),
 * verifying clear ground room and navmesh area >= fDragonLandingForPlayerNavMeshSize (250). */
static int d_find_landing(Actor *a, const OskCollisionWorld *col, const f32 T[3], f32 out[3]) {
    static const f32 kRadii[4] = {700.f, 1500.f, 2300.f, 2950.f};
    static const f32 kAngOff[4] = {0.f, 1.0472f, -1.0472f, 3.1416f};
    const f32 base_ang = atan2f(a->pos[0] - T[0], a->pos[1] - T[1]);
    const int check_nav = G.nav_ok && osk_nav_stats()->cells_loaded > 0;
    int found = 0;
    for (u32 ri = 0; ri < 4; ri++) {
        const f32 rad = kRadii[ri];
        if (rad > DRAGON_LAND_SEARCH_DIST) continue;
        for (u32 ai = 0; ai < 4; ai++) {
            const f32 ang = base_ang + kAngOff[ai];
            f32 cand[3] = {T[0] + sinf(ang) * rad, T[1] + cosf(ang) * rad, T[2]};
            int gok = 0;
            cand[2] = ground_any(col, cand[0], cand[1], T[2], &gok);
            if (!gok) cand[2] = d_terrain(col, cand[0], cand[1], T[2]);
            const int room = d_room(col, cand);
            if (!room || (found && room < 2)) continue;
            if (check_nav && osk_nav_area_near(cand, DRAGON_LAND_NAV_SIZE) < DRAGON_LAND_NAV_SIZE) continue;
            memcpy(out, cand, sizeof cand), found = 1; /* (the nearest, if none has room for its wings) */
            if (room == 2) return 1;
        }
    }
    return found;
}
/* Actor.SetForcedLandingMarker, near enough to the one it fights (MQ301: Odahviing on the Great Porch, short of the trap) */
static int d_forced_landing(const Actor *a, const f32 T[3], f32 at[3]) {
    return G.dragon_land_fn && G.dragon_land_fn(G.dragon_land_user, a->ref_id, at) &&
           (at[0] - T[0]) * (at[0] - T[0]) + (at[1] - T[1]) * (at[1] - T[1]) < DRAGON_LAND_SEARCH_DIST * DRAGON_LAND_SEARCH_DIST;
}
/* On the ground on another floor than the one it fights, for as long as it stays down at a time: up again, may it fly or not (Odahviing
 * stood on the rocks 2600 units under the porch for good, and nobody could trap him) */
#define DRAGON_STRANDED 600.f
static int d_stranded(const Actor *a) { return a->combat_reach > 0.f && fabsf(a->combat_target[2] - a->pos[2]) > DRAGON_STRANDED && a->d_rend <= 0.f && !a->q_down; }
/* Flight towards p (3D), speed up to vmax; base locomotion clips: idle = hover, walk = glide, run = flap. */
static void d_fly_to(Actor *a, const AnimSet *S, const f32 p[3], f32 vmax, f32 dt) {
    f32 dx = p[0] - a->pos[0], dy = p[1] - a->pos[1], dz = p[2] - a->pos[2];
    f32 d = sqrtf(dx * dx + dy * dy + dz * dz), v = d * 1.5f;
    if (v > vmax) v = vmax;
    f32 step = v * dt;
    if (d > 1e-3f) {
        if (step > d) step = d;
        a->pos[0] += dx / d * step, a->pos[1] += dy / d * step, a->pos[2] += dz / d * step;
    }
    if (dx * dx + dy * dy > 32.f * 32.f) d_face(a, p[0], p[1], 1.6f, dt);
    a->speed = v;
    a->walk_w = approach(a->walk_w, v > 120.f ? 1.f : 0.f, dt * 2.f);
    if ((a->d_beat += dt) > 9.f) a->d_beat = 0.f; /* wing beats between glides */
    a->run_w = approach(a->run_w, (dz > 150.f || v > 0.8f * DRAGON_FLY_V || a->d_beat < 4.f) ? 1.f : 0.f, dt * 1.5f);
    a->turn_w = approach(a->turn_w, 0.f, dt * 4.f);
    const OskAnimClip *wc = &S->clip[CLIP_WALK];
    if (S->have[CLIP_WALK] && wc->duration > 0.f) {
        f32 cyc = wc->duration + (S->have[CLIP_RUN] ? (S->clip[CLIP_RUN].duration - wc->duration) * a->run_w : 0.f);
        a->phase += cyc > 0.f ? dt / cyc : 0.f;
        a->phase -= floorf(a->phase);
        a->t_walk = a->phase * wc->duration;
    }
}
static void d_ground_pose(Actor *a, f32 dt) {
    a->walk_w = approach(a->walk_w, 0.f, dt * 6.f);
    a->run_w = approach(a->run_w, 0.f, dt * 6.f);
    a->turn_w = 0.f;
    a->speed = 0.f;
}
/* It still plays `clip`, once. */
static int d_plays(const Actor *a, const AnimSet *S, int clip) { return a->d_on && a->d_clip == clip && a->d_clip_t < d_dur(S, clip, 0.f); }
/* From a->d_z0 down on `at`, beating its wings, and then the clip of touching down, `touch`: that one begins with the wings up and
 * has them folded 0.2 s later. Played on the way down, it dropped out of the sky with folded wings. 1: it stands on it. */
#define DRAGON_DOWN_S 0.9f
#define DRAGON_STANDS 170.f /* so high its middle is over its feet where `touch` begins; in flight it is where the dragon is */
static int d_comes_down(Actor *a, const f32 at[3], int touch, f32 dt) {
    const f32 top = a->d_z0 - at[2], over = fminf(DRAGON_STANDS * a->scale, top);
    a->d_down = top > over ? a->d_down + dt : fmaxf(a->d_down, DRAGON_DOWN_S) + dt; /* (hardly above it: only the touch) */
    const f32 k = a->d_down / DRAGON_DOWN_S;
    if (k < 1.f) {
        d_stop(a);
        a->pos[2] = at[2] + over + (top - over) * (1.f - k) * (1.f - k);
        return 0;
    }
    d_play(a, touch, 0);
    if (a->d_down < DRAGON_DOWN_S + 0.15f) a->d_clip_t = 0.f;
    a->pos[2] = at[2] + over * (1.f - a->d_clip_w);
    return a->d_down >= DRAGON_DOWN_S + 0.35f;
}
/* Mouth (breath origin) and direction towards the target chest (uses live dragon mouth/head bone when animated). */
static void d_breath_ray(const Actor *a, int air, f32 o[3], f32 dir[3]) {
    const AnimSet *S = &G.sets[a->set];
    f32 fx = sinf(a->heading), fy = cosf(a->heading);
    const s16 mb = S->mouth_bone >= 0 ? S->mouth_bone : S->head_bone;
    if (a->model_valid && mb >= 0) {
        const f32 *m = a->model[mb];
        const f32 sn = sinf(a->heading), cs = cosf(a->heading);
        const f32 snout = (S->mouth_bone >= 0 && !S->mouth_is_head) ? 0.f : 95.f;
        const f32 dz = (S->mouth_bone >= 0 && !S->mouth_is_head) ? 0.f : -18.f;
        o[0] = a->pos[0] + (cs * m[3] + sn * m[7]) * a->scale + fx * snout * a->scale;
        o[1] = a->pos[1] + (-sn * m[3] + cs * m[7]) * a->scale + fy * snout * a->scale;
        o[2] = a->pos[2] + m[11] * a->scale + dz * a->scale;
    } else {
        f32 fwd = (air ? 380.f : 460.f) * a->scale;
        o[0] = a->pos[0] + fx * fwd, o[1] = a->pos[1] + fy * fwd, o[2] = a->pos[2] + (air ? 60.f : 260.f) * a->scale;
    }
    const int scripted = a->d_aim && (a->combat_reach <= 0.f || a->dstate == DS_NONE);
    if (scripted) { /* issue #4: a scripted shout at its ShoutTarget, when that is ahead of it
                                                 * (the graph's look-at turns the head at most ~100 degrees) */
        const f32 v[3] = {a->d_aim_at[0] - o[0], a->d_aim_at[1] - o[1], a->d_aim_at[2] - o[2]};
        const f32 lv = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]), lh = sqrtf(v[0] * v[0] + v[1] * v[1]);
        if (lv > 1.f && v[0] * fx + v[1] * fy > -0.17f * lh) {
            dir[0] = v[0] / lv, dir[1] = v[1] / lv, dir[2] = v[2] / lv;
            return;
        }
    }
    f32 t[3] = {a->combat_target[0] - o[0], a->combat_target[1] - o[1], a->combat_target[2] + 90.f - o[2]};
    f32 l = sqrtf(t[0] * t[0] + t[1] * t[1] + t[2] * t[2]);
    if (l < 1.f || a->combat_reach <= 0.f || scripted) { /* past its target: it does not swing round to the player */
        /* Scripted fly-by / tower roar breath: aim forward & slightly downward along dragon heading */
        dir[0] = fx * 0.90f, dir[1] = fy * 0.90f, dir[2] = air ? -0.43f : -0.28f;
        return;
    }
    dir[0] = t[0] / l, dir[1] = t[1] / l, dir[2] = t[2] / l;
}
/* Inhale then exhale; breath ticks every 0.25 s in 15..80% of the exhale. Returns 1 when the exhale ended. */
static int d_breath(Actor *a, const AnimSet *S, const OskCollisionWorld *col, int air, f32 dt) {
    int ci = air ? CLIP_D_HINHALE : CLIP_D_INHALE, ce = air ? CLIP_D_HBREATH : CLIP_D_BREATH;
    if (a->d_sub == 0) {
        d_play(a, ci, 0);
        if (a->d_clip_t >= d_dur(S, ci, 1.2f)) {
            a->d_sub = 1;
            d_play(a, ce, 0);
            a->d_clip_t = 0.f;
            a->d_tick = 0.f;
            f32 o[3], dir[3];
            d_breath_ray(a, air, o, dir);
            G.stats.dragon_breaths++;
            d_event(a, OSK_DRAGON_EV_BREATH, dir);
        }
        return 0;
    }
    f32 dur = d_dur(S, ce, 2.5f), t = a->d_clip_t;
    if (t >= 0.15f * dur && t <= 0.8f * dur && (a->d_tick -= dt) <= 0.f) {
        a->d_tick = 0.05f; /* the flame model follows the mouth (issue #4); the app limits the damage to 4 hits / s */
        f32 o[3], dir[3];
        d_breath_ray(a, air, o, dir);
        const f32 chest[3] = {a->pos[0], a->pos[1], a->pos[2] + 200.f * a->scale};
        if (G.dragon_fn && !d_wall(col, chest, o, 0.f)) G.dragon_fn(G.dragon_user, a->ref_id, OSK_DRAGON_EV_BREATH_TICK, o, dir); /* (not from a mouth that is through a wall) */
    }
    return t >= dur;
}

static int dead_index(u32 ref);
static int dragon_behave(Actor *a, const AnimSet *S, const f32 player[3], const OskCollisionWorld *col, f32 dt) {
    if (a->furn_state) furn_cancel(a);
    if (a->nav_ticket) { osk_nav_cancel(a->nav_ticket); a->nav_ticket = 0; }
    a->path_n = 0;
    a->mode = MODE_IDLE;
    a->d_t += dt;
    if (a->d_on) a->d_clip_t += dt;
    a->d_clip_w = approach(a->d_clip_w, a->d_on ? 1.f : 0.f, dt * 6.f);
    a->t_idle = osk_anim_time(&S->clip[CLIP_IDLE], a->t_idle + dt, 1);
    if (a->d_cool > 0.f) a->d_cool -= dt;
    if (a->d_bcool > 0.f) a->d_bcool -= dt;
    if (a->combat == 1 || a->combat == 3 || a->combat == 4) a->combat = 0; /* no stagger / generic attack: own states */
    int gok = 0;
    f32 tz = d_terrain(col, a->pos[0], a->pos[1], a->pos[2]);
    int air = a->pos[2] - tz > 64.f;
    if (air && !a->combat_dead) { /* a porch, a roof, a bridge is ground as well: one that had landed there took off at once */
        int on = 0;
        if (d_on_ground(a->dstate)) air = 0;
        else if (a->dstate == DS_NONE && fabsf(ground_any(col, a->pos[0], a->pos[1], a->pos[2] + 32.f, &on) - a->pos[2]) < 64.f && on) air = 0;
    }
    if (a->combat_dead) {
        a->combat = 2;
        f32 known, kn[3];
        const int ground = col && osk_collision_terrain_height(col, a->pos[0], a->pos[1], &known, kn); /* (not so far out) */
        if (a->combat_t > 100.f && ground && a->pos[2] - known > 64.f && (!d_dying(a->dstate) || (G.frame + a->ref_id) % 15u == 0)) {
            /* it fell while nobody was near (killed on the wing, and the player gone at once: it hung in the sky) */
            const f32 gz = ground_any(col, a->pos[0], a->pos[1], a->pos[2], &gok);
            a->pos[2] = gok ? gz : known, air = 0;
        }
        if (!d_dying(a->dstate)) {
            /* killed where the ground is not loaded: on the wing it falls all the same (it hung in the sky, never crashed) */
            if (!ground && a->combat_t < 100.f) air = (a->q_dir == 1 && a->q_fly) || a->dstate == DS_CRASH || (a->dstate != DS_NONE && !d_on_ground(a->dstate));
            d_state(a, air ? DS_FALL : DS_DEAD);
            a->d_vz = 0.f;
            if (air) d_play(a, CLIP_D_DEATHAIR, 0); else d_stop(a);
        }
        a->walk_w = a->run_w = a->turn_w = 0.f;
        if (a->dstate == DS_FALL) {
            a->d_vz = a->d_vz - 1200.f * dt > -4000.f ? a->d_vz - 1200.f * dt : -4000.f;
            a->speed *= 1.f - (dt > 1.f ? 1.f : dt) * 0.5f;
            a->pos[0] += sinf(a->heading) * a->speed * dt, a->pos[1] += cosf(a->heading) * a->speed * dt;
            a->pos[2] += a->d_vz * dt;
            f32 gz = ground_any(col, a->pos[0], a->pos[1], a->pos[2], &gok);
            if (!gok) gz = ground ? d_terrain(col, a->pos[0], a->pos[1], gz) : -30000.f; /* on until there is a ground */
            if (a->pos[2] <= gz) {
                a->pos[2] = gz;
                a->speed = 0.f;
                a->combat_t = 0.f; /* death clip from where it lands */
                d_stop(a);
                d_state(a, DS_DEAD);
                d_event(a, OSK_DRAGON_EV_CRASH, NULL);
            }
            return 1;
        }
        if (a->dstate == DS_DEAD && ground && a->pos[2] - known > 64.f && (G.frame + a->ref_id) % 15u == 0) {
            (void)ground_any(col, a->pos[0], a->pos[1], a->pos[2], &gok);
            if (!gok) { d_state(a, DS_FALL); a->d_vz = 0.f; return 1; } /* it was left up there before the ground was loaded */
        }
        a->combat_t += dt;
        a->speed = 0.f;
        return 1;
    }
    if (a->d_rend > 0.f) a->d_rend -= dt;
    if (a->d_rend_req) { /* T-QUEST6: Dragonrend: an airborne dragon comes down where it is (no takeoff until d_rend ends) */
        a->d_rend_req = 0;
        if (air && a->dstate != DS_LAND && (a->dstate < DS_GROUND || a->dstate == DS_PERCH_FLY || a->dstate == DS_PERCH)) {
            /* near the one it fights, on his level, as Skyrim's dragons land by their target: Odahviing came down on
             * the rocks under Dragonsreach's porch, 1150 units below the trap (MQ301 150). A standoff first, to walk
             * the rest: at 600 he came down through the yoke's trigger on the way down, flying, and the trap never
             * closed (its OnTriggerEnter wants him grounded, and he never entered again) */
            int near_t = 0;
            u8 how = DS_LAND;
            { /* (whom it fights, or who shouted at it before it had seen anybody) */
                const f32 *T = a->combat_reach > 0.f ? a->combat_target : player;
                f32 fm[3];
                /* (a landing place the quest gave him comes first, as for a landing of his own) */
                if (d_forced_landing(a, T, fm)) {
                    int ok = 0;
                    const f32 gz = ground_any(col, fm[0], fm[1], fm[2] + 100.f, &ok);
                    a->d_land[0] = fm[0], a->d_land[1] = fm[1], a->d_land[2] = ok ? gz : fm[2], near_t = 1, how = DS_APPROACH;
                }
                f32 ux = a->pos[0] - T[0], uy = a->pos[1] - T[1], ul = sqrtf(ux * ux + uy * uy);
                if (ul > 1.f && ul < 6000.f) {
                    static const f32 rs[6] = {1100.f, 900.f, 1300.f, 700.f, 500.f, 300.f};
                    static const f32 off[8] = {0.f, 0.6f, -0.6f, 1.2f, -1.2f, 1.9f, -1.9f, 3.1416f}; /* else round him: Odahviing was over the edge of the porch */
                    const f32 dir = atan2f(ux, uy);
                    for (int k = 0; k < 6 * 8 && !near_t; k++) {
                        const f32 r = rs[k % 6], x = T[0] + sinf(dir + off[k / 6]) * r, y = T[1] + cosf(dir + off[k / 6]) * r;
                        int ok = 0;
                        const f32 gz = ground_any(col, x, y, T[2], &ok);
                        if (ok && fabsf(gz - T[2]) < 200.f) a->d_land[0] = x, a->d_land[1] = y, a->d_land[2] = gz, near_t = 1, how = k < 6 ? DS_LAND : DS_APPROACH;
                    }
                }
                if (!near_t && d_find_landing(a, col, T, a->d_land)) near_t = 1, how = DS_APPROACH;
            }
            if (!near_t) {
                a->d_land[0] = a->pos[0] + sinf(a->heading) * 300.f, a->d_land[1] = a->pos[1] + cosf(a->heading) * 300.f;
                a->d_land[2] = ground_any(col, a->d_land[0], a->d_land[1], tz, &gok);
                if (!gok) a->d_land[2] = d_terrain(col, a->d_land[0], a->d_land[1], tz);
            }
            d_stop(a);
            d_state(a, how);
            a->d_z0 = a->pos[2];
            G.stats.dragon_rends++;
        }
    }
    const int target = a->combat_reach > 0.f;
    const int lands = !target && a->d_rend > 0.f && (a->dstate == DS_APPROACH || a->dstate == DS_LAND); /* rent with nobody to fight: down all the same */
    const f32 *T = lands ? a->d_land : a->combat_target;
    f32 tdx = T[0] - a->pos[0], tdy = T[1] - a->pos[1], td = sqrtf(tdx * tdx + tdy * tdy);
    if (!target && !lands) {
        if (a->dstate == DS_NONE || d_on_ground(a->dstate)) { /* grounded, no fight: ground idle */
            if (a->dstate != DS_NONE) d_state(a, DS_NONE);
            if (air && a->q_dir != 1) { d_state(a, DS_PATROL); memcpy(a->d_home, a->pos, sizeof a->d_home); return 1; }
            if (a->q_dir == 1) return 0; /* quest flight (fly_to_goal) */
            d_ground_pose(a, dt);
            d_play(a, CLIP_D_GIDLE, 1);
            return 1;
        }
        if (a->q_dir == 1) { d_stop(a); a->dstate = DS_NONE; return 0; }
        if (a->dstate != DS_PATROL) { d_state(a, DS_PATROL); memcpy(a->d_home, a->pos, sizeof a->d_home); }
        d_stop(a);
        a->d_ang += 400.f / 1500.f * dt;
        f32 p[3] = {a->d_home[0] + sinf(a->d_ang) * 1500.f, a->d_home[1] + cosf(a->d_ang) * 1500.f, a->d_home[2]};
        f32 floor = d_terrain(col, p[0], p[1], p[2] - 400.f) + 400.f;
        if (p[2] < floor) p[2] = floor;
        d_fly_over(a, col, p);
        d_fly_to(a, S, p, 600.f, dt);
        return 1;
    }
    /* hurt to ~45% in the air: it comes down hard, skidding a furrow (once a fight) */
    if (air && !a->d_crashed && a->hp_lost >= 1.f - DRAGON_CRASH_HEALTH && a->dstate != DS_CRASH && a->dstate != DS_LAND &&
        a->dstate != DS_TAKEOFF) {
        a->d_crashed = 1;
        d_stop(a);
        d_state(a, DS_CRASH);
        a->d_vz = 0.f;
        a->speed = DRAGON_FLY_V * 0.8f;
        G.stats.dragon_crashes++;
    }
    switch (a->dstate) {
    case DS_CRASH: {
        const f32 fx = sinf(a->heading), fy = cosf(a->heading);
        if (a->d_sub == 0) { /* falling forward */
            d_play(a, CLIP_D_LAND, 0);
            a->d_clip_t = 0.f; /* (its wings up; they fold when it is down) */
            a->d_vz -= 900.f * dt;
            { const f32 o[3] = {a->pos[0], a->pos[1], a->pos[2] + 150.f}, to[3] = {o[0] + fx * (a->speed * dt + 300.f), o[1] + fy * (a->speed * dt + 300.f), o[2]};
              if (d_wall(col, o, to, 0.f)) a->speed = 0.f; } /* against a tower: straight down */
            a->pos[0] += fx * a->speed * dt, a->pos[1] += fy * a->speed * dt, a->pos[2] += a->d_vz * dt;
            f32 gz = ground_any(col, a->pos[0], a->pos[1], a->pos[2], &gok);
            if (!gok) gz = d_terrain(col, a->pos[0], a->pos[1], gz);
            if (a->pos[2] <= gz) {
                a->pos[2] = gz;
                a->d_sub = 1;
                a->d_skid_t = 0.f;
                a->speed = a->speed < 700.f ? a->speed : 700.f;
                d_event(a, OSK_DRAGON_EV_CRASH_LAND, (const f32[3]){fx, fy, 0.f});
            }
            return 1;
        }
        /* the skid: slides on, slowing, ploughing the ground, until stopped (or by something in the way) */
        if (!d_plays(a, S, CLIP_D_LAND)) d_play(a, CLIP_D_GIDLE, 1);
        a->speed -= 450.f * dt;
        OskRayHit hit;
        const f32 o[3] = {a->pos[0], a->pos[1], a->pos[2] + 150.f}, dir[3] = {fx, fy, 0.f};
        const int wall = col && osk_collision_raycast(col, o, dir, a->speed * dt + 300.f, &hit) && hit.normal[2] < ACTOR_WALK_COS;
        if (a->speed > 30.f && !wall) {
            const f32 nx = a->pos[0] + fx * a->speed * dt, ny = a->pos[1] + fy * a->speed * dt;
            f32 gz = ground_any(col, nx, ny, a->pos[2], &gok);
            if (!gok) gz = d_terrain(col, nx, ny, a->pos[2]);
            if (fabsf(gz - a->pos[2]) < 120.f) a->pos[0] = nx, a->pos[1] = ny, a->pos[2] = gz;
            if ((a->d_skid_t -= dt) <= 0.f) {
                a->d_skid_t = 0.1f;
                d_event_at(a, OSK_DRAGON_EV_CRASH_SKID, a->pos, dir);
            }
            return 1;
        }
        a->speed = 0.f;
        d_state(a, DS_GROUND);
        a->d_ground_dur = d_roll_ground_dur(a) + 6.f; /* winded: stays down slightly longer after crash */
        a->d_gt = 0.f;
        a->d_cool = 2.f;
        return 1;
    }
    case DS_WING: case DS_TAIL: {
        /* close quarters: a wing beat at whoever stands at its side, the tail at whoever is behind */
        d_ground_pose(a, dt);
        const int tail = a->dstate == DS_TAIL;
        const int c = tail ? CLIP_D_TAIL : CLIP_D_LAND;
        d_play(a, c, 0);
        f32 dur = d_dur(S, c, tail ? 2.f : 2.5f);
        if (!tail && a->d_sub == 0) { a->d_sub = 1; a->d_clip_t = dur * 0.6f; } /* the touch-down beat of the wings */
        const f32 hit_t = tail ? dur * 0.5f : dur * 0.78f;
        if (!a->combat_hit_fired && a->d_clip_t >= hit_t) {
            a->combat_hit_fired = 1;
            const f32 fx = sinf(a->heading), fy = cosf(a->heading);
            f32 rx = T[0] - a->pos[0], ry = T[1] - a->pos[1];
            const f32 rl = sqrtf(rx * rx + ry * ry);
            if (rl > 1.f) rx /= rl, ry /= rl;
            const f32 side = fx * ry - fy * rx > 0.f ? -1.f : 1.f; /* which wing */
            const f32 at[3] = {tail ? a->pos[0] - fx * 550.f * a->scale : a->pos[0] + fy * side * 350.f * a->scale,
                               tail ? a->pos[1] - fy * 550.f * a->scale : a->pos[1] - fx * side * 350.f * a->scale, a->pos[2] + 80.f};
            const f32 dir[3] = {rx, ry, tail ? 0.1f : 0.25f};
            if (tail) G.stats.dragon_tails++; else G.stats.dragon_wings++;
            d_event_at(a, tail ? OSK_DRAGON_EV_TAIL : OSK_DRAGON_EV_WING, at, dir);
            cev(a, tail ? OSK_ACTOR_CEV_TAIL : OSK_ACTOR_CEV_WING, 0, at);
        }
        a->d_gt += dt;
        if (a->d_clip_t >= dur) { d_state(a, DS_GROUND); a->d_cool = 1.2f + rng_f(&a->rng); }
        return 1;
    }
    case DS_PERCH_FLY: {
        const u32 pi = a->d_perch ? a->d_perch - 1u : 0u;
        if (!a->d_perch || !s_perch[pi].used) { d_state(a, DS_CIRCLE); a->d_perch = 0; return 1; }
        d_stop(a);
        const f32 *pp = s_perch[pi].pos;
        f32 p[3] = {pp[0], pp[1], pp[2] + 400.f};
        d_fly_over(a, col, p);
        d_fly_to(a, S, p, DRAGON_FLY_V, dt);
        const f32 lx = pp[0] - a->pos[0], ly = pp[1] - a->pos[1];
        if (lx * lx + ly * ly < 200.f * 200.f && (a->pos[2] - pp[2] < DRAGON_LAND_FROM + 100.f || a->d_t > 15.f)) { d_state(a, DS_PERCH); a->d_z0 = a->pos[2]; }
        else if (a->d_t > 15.f) { d_state(a, DS_CIRCLE); a->d_ang = atan2f(-tdx, -tdy); a->d_lap = 0.f; a->d_perch = 0; } /* (it does not get there) */
        return 1;
    }
    case DS_PERCH: {
        const u32 pi = a->d_perch ? a->d_perch - 1u : 0u;
        if (!a->d_perch || !s_perch[pi].used) { d_state(a, DS_TAKEOFF); a->d_z0 = a->pos[2]; a->d_perch = 0; return 1; }
        const u8 kind = s_perch[pi].kind;
        const int pland = kind == 4 ? CLIP_D_WLAND : kind == 3 ? CLIP_D_RLAND : CLIP_D_PLAND;
        const int pidle = kind == 4 ? CLIP_D_WIDLE : kind == 3 ? CLIP_D_RIDLE : CLIP_D_PERCH;
        const int pleave = kind == 4 ? CLIP_D_WLEAVE : kind == 3 ? CLIP_D_RLEAVE : CLIP_D_PLEAVE;
        const f32 *pp = s_perch[pi].pos;
        const int touch = S->have[pland] ? pland : CLIP_D_LAND;
        if (a->d_sub == 0) { /* coming down onto it */
            const int down = d_comes_down(a, pp, touch, dt);
            d_ground_pose(a, dt);
            a->pos[0] = approach(a->pos[0], pp[0], dt * 3.f), a->pos[1] = approach(a->pos[1], pp[1], dt * 3.f);
            d_face(a, T[0], T[1], 1.f, dt);
            if (down) { a->d_sub = 1; a->d_gt = 0.f; G.stats.dragon_perches++; d_event_at(a, OSK_DRAGON_EV_PERCH, pp, NULL); }
            return 1;
        }
        if (a->d_sub == 1) { /* on it: watches, and breathes at the target now and then */
            memcpy(a->pos, pp, sizeof a->pos);
            d_face(a, T[0], T[1], 0.8f, dt);
            a->d_gt += dt;
            if (a->d_bcool <= 0.f && td < DRAGON_BREATH_RANGE * 1.2f && (a->d_clip == CLIP_D_HINHALE || a->d_clip == CLIP_D_HBREATH || d_sees(a, col, T))) {
                if (d_breath(a, S, col, 1, dt)) a->d_bcool = 6.f;
                return 1;
            }
            if (!d_plays(a, S, touch)) d_play(a, S->have[pidle] ? pidle : CLIP_D_GIDLE, 1);
            if (a->d_gt > 14.f || td > 4000.f) { a->d_sub = 2; a->d_clip_t = 0.f; d_stop(a); }
            return 1;
        }
        { /* leaving it */
            const int c = S->have[pleave] ? pleave : CLIP_D_TAKEOFF;
            d_play(a, c, 0);
            const f32 dur = d_dur(S, c, 2.5f), k = a->d_clip_t / dur;
            a->pos[2] = pp[2] + 500.f * (k > 1.f ? 1.f : k * k);
            if (k >= 1.f) { a->d_perch = 0; d_state(a, DS_CIRCLE); a->d_ang = atan2f(-tdx, -tdy); a->d_lap = 0.f; d_stop(a); }
            return 1;
        }
    }
    case DS_NONE:
    case DS_PATROL:
        if (!air && (a->d_rend > 0.f || a->d_nofly || a->q_down)) { d_state(a, DS_GROUND); a->d_gt = 0.f; a->d_ground_dur = d_roll_ground_dur(a); return 1; } /* rent: stays down */
        if (air) { d_state(a, DS_CIRCLE); a->d_ang = atan2f(-tdx, -tdy); a->d_lap = 0.f; d_stop(a); }
        else { d_state(a, DS_TAKEOFF); a->d_z0 = a->pos[2]; d_event(a, OSK_DRAGON_EV_TAKEOFF, NULL); }
        return 1;
    case DS_TAKEOFF: {
        d_play(a, CLIP_D_TAKEOFF, 0);
        f32 dur = d_dur(S, CLIP_D_TAKEOFF, 2.5f), k = a->d_clip_t / dur;
        d_ground_pose(a, dt);
        d_keep_off(a, col, dt);
        a->pos[2] = a->d_z0 + 700.f * (k > 1.f ? 1.f : k * k);
        if (k >= 1.f) { d_state(a, DS_CIRCLE); a->d_ang = atan2f(-tdx, -tdy); a->d_lap = 0.f; d_stop(a); }
        return 1;
    }
    case DS_CIRCLE: {
        d_stop(a);
        f32 w = DRAGON_FLY_V / DRAGON_CIRCLE_R * dt;
        a->d_ang += w;
        a->d_lap += w;
        f32 p[3] = {T[0] + sinf(a->d_ang) * DRAGON_CIRCLE_R, T[1] + cosf(a->d_ang) * DRAGON_CIRCLE_R, T[2] + DRAGON_ALT};
        f32 floor = d_terrain(col, p[0], p[1], p[2] - 400.f) + 400.f;
        if (p[2] < floor) p[2] = floor;
        d_fly_over(a, col, p);
        d_fly_to(a, S, p, DRAGON_FLY_V * 1.6f, dt);
        d_keep_off(a, col, dt);
        if (a->d_lap >= 3.7f) { /* ~0.6 lap */
            a->d_laps++;
            int perch = -1;
            if (!(a->d_laps & 1) && rng_f(&a->rng) < 0.35f) { /* a rooftop / word wall near the fight */
                f32 best = 3500.f * 3500.f;
                for (u32 i = 0; i < PERCH_MAX; i++) {
                    if (!s_perch[i].used) continue;
                    const f32 px = s_perch[i].pos[0] - T[0], py = s_perch[i].pos[1] - T[1], d2 = px * px + py * py;
                    if (d2 < best) best = d2, perch = (int)i;
                }
            }
            if (perch >= 0) { a->d_perch = (u8)(perch + 1); d_state(a, DS_PERCH_FLY); }
            else if ((a->d_laps & 1) && a->d_bcool <= 0.f && d_sees(a, col, T)) d_state(a, DS_HOVER_BREATH);
            else {
                f32 fm[3];
                if (d_forced_landing(a, T, fm)) {
                    a->d_land[0] = fm[0], a->d_land[1] = fm[1];
                    a->d_land[2] = ground_any(col, fm[0], fm[1], fm[2] + 100.f, &gok);
                    if (!gok) a->d_land[2] = fm[2];
                    d_state(a, DS_APPROACH);
                } else if (d_find_landing(a, col, T, a->d_land)) d_state(a, DS_APPROACH);
                else if (a->d_bcool <= 0.f && d_sees(a, col, T)) d_state(a, DS_HOVER_BREATH);
            }
            a->d_lap = 0.f;
        }
        return 1;
    }
    case DS_HOVER_BREATH: {
        d_ground_pose(a, dt);
        d_keep_off(a, col, dt);
        d_face(a, T[0], T[1], 1.5f, dt);
        if (d_breath(a, S, col, 1, dt)) { d_state(a, DS_CIRCLE); a->d_ang = atan2f(-tdx, -tdy); a->d_bcool = 6.f; d_stop(a); }
        return 1;
    }
    case DS_APPROACH: {
        d_stop(a);
        f32 p[3] = {a->d_land[0], a->d_land[1], a->d_land[2] + 450.f};
        d_fly_over(a, col, p);
        d_fly_to(a, S, p, DRAGON_FLY_V, dt);
        f32 lx = a->d_land[0] - a->pos[0], ly = a->d_land[1] - a->pos[1];
        if (lx * lx + ly * ly > DRAGON_WING * DRAGON_WING) d_keep_off(a, col, dt);
        if (lx * lx + ly * ly < 160.f * 160.f) { d_state(a, DS_LAND); a->d_z0 = a->pos[2]; }
        else if (a->d_t > 15.f) { /* it does not get there: down where it is, if there is room, else another round */
            f32 here[3] = {a->pos[0], a->pos[1], tz};
            here[2] = ground_any(col, here[0], here[1], tz, &gok);
            if (d_room(col, here)) memcpy(a->d_land, here, sizeof here), d_state(a, DS_LAND), a->d_z0 = a->pos[2];
            else d_state(a, DS_CIRCLE), a->d_ang = atan2f(-tdx, -tdy), a->d_lap = 0.f;
        }
        return 1;
    }
    case DS_LAND: {
        if (a->d_down <= 0.f) { /* high over the place or far from it: there first. The landing takes as long from anywhere, and from
                                 * over a tower it was on the ground at once. */
            const f32 lx = a->d_land[0] - a->pos[0], ly = a->d_land[1] - a->pos[1];
            if (a->d_t < 12.f && (a->pos[2] - a->d_land[2] > DRAGON_LAND_FROM || lx * lx + ly * ly > 400.f * 400.f)) {
                const f32 p[3] = {a->d_land[0], a->d_land[1], a->d_land[2] + DRAGON_LAND_FROM - 150.f};
                d_stop(a);
                d_fly_to(a, S, p, DRAGON_FLY_V, dt);
                if (lx * lx + ly * ly < 32.f * 32.f) d_face(a, T[0], T[1], 1.0f, dt);
                a->d_z0 = a->pos[2];
                return 1;
            }
        }
        d_ground_pose(a, dt);
        d_face(a, T[0], T[1], 1.0f, dt);
        a->pos[0] = approach(a->pos[0], a->d_land[0], dt * 3.f), a->pos[1] = approach(a->pos[1], a->d_land[1], dt * 3.f);
        if (d_comes_down(a, a->d_land, CLIP_D_LAND, dt) && a->d_sub == 0) { a->d_sub = 1; G.stats.dragon_landings++; d_event(a, OSK_DRAGON_EV_LAND, NULL); }
        if (a->d_sub && !d_plays(a, S, CLIP_D_LAND)) { d_state(a, DS_GROUND); a->d_cool = 1.f; a->d_gt = 0.f; a->d_ground_dur = d_roll_ground_dur(a); }
        return 1;
    }
    case DS_GROUND: {
        d_ground_pose(a, dt);
        f32 dh = d_face(a, T[0], T[1], 1.2f, dt);
        f32 reach = a->combat_reach;
        a->d_gt += dt;
        const f32 gdur = a->d_ground_dur > 0.f ? a->d_ground_dur : (a->d_ground_dur = d_roll_ground_dur(a));
        if (a->d_rend <= 0.f && !a->q_down && ((!a->d_nofly && (a->d_gt > gdur || td > 3000.f)) || (a->d_gt > gdur && d_stranded(a)))) { d_state(a, DS_TAKEOFF); a->d_z0 = a->pos[2]; d_event(a, OSK_DRAGON_EV_TAKEOFF, NULL); return 1; }
        if (td <= reach * 1.3f && dh > 2.3f && a->d_cool <= 0.f && S->have[CLIP_D_TAIL]) { d_state(a, DS_TAIL); return 1; }
        if (td <= reach * 1.4f && dh > 0.8f && dh <= 2.3f && a->d_cool <= 0.f && S->have[CLIP_D_LAND]) { d_state(a, DS_WING); return 1; }
        if (td <= reach * 1.1f && dh < 0.5f && a->d_cool <= 0.f && S->have[CLIP_ATTACK] && d_sees(a, col, T)) { d_state(a, DS_BITE); return 1; }
        if (td > reach * 1.5f && td < DRAGON_BREATH_RANGE * 0.9f && dh < 0.35f && a->d_bcool <= 0.f && d_sees(a, col, T)) { d_state(a, DS_GROUND_BREATH); return 1; }
        if (td > reach * 1.1f && dh < 0.8f) { /* walk in */
            d_play(a, CLIP_D_GWALK, 1);
            f32 v = S->d_walk_speed * a->scale, step = v * dt;
            if (step > td - reach) step = td - reach;
            f32 nx = a->pos[0] + sinf(a->heading) * step, ny = a->pos[1] + cosf(a->heading) * step;
            f32 gz = ground_any(col, nx, ny, a->pos[2], &gok);
            for (int i = -1; i < 2 && step > 0.f; i++) { /* a tower stops it: it went in through the wall. (What it can step over does not.) */
                const f32 fx = sinf(a->heading), fy = cosf(a->heading), w = 110.f * a->scale * (f32)i, l = 420.f * a->scale + step;
                const f32 o[3] = {a->pos[0] - fy * w, a->pos[1] + fx * w, a->pos[2] + 130.f * a->scale}, to[3] = {o[0] + fx * l, o[1] + fy * l, o[2]};
                if (d_wall(col, o, to, 0.f)) step = 0.f;
            }
            if (step > 0.f && gok && fabsf(gz - a->pos[2]) < 80.f) { a->pos[0] = nx, a->pos[1] = ny, a->pos[2] = gz; a->speed = v; }
        } else {
            d_play(a, CLIP_D_GIDLE, 1);
        }
        return 1;
    }
    case DS_BITE: {
        d_ground_pose(a, dt);
        d_face(a, T[0], T[1], 0.8f, dt);
        d_play(a, CLIP_ATTACK, 0);
        f32 dur = d_dur(S, CLIP_ATTACK, 1.5f);
        if (!a->combat_hit_fired && a->d_clip_t >= dur * 0.45f) {
            a->combat_hit_fired = 1;
            if (G.attack_fn) G.attack_fn(G.attack_user, a->ref_id);
        }
        a->d_gt += dt;
        if (a->d_clip_t >= dur) { d_state(a, DS_GROUND); a->d_cool = 1.5f + 1.5f * rng_f(&a->rng); }
        return 1;
    }
    case DS_GROUND_BREATH: {
        d_ground_pose(a, dt);
        d_face(a, T[0], T[1], 0.6f, dt);
        a->d_gt += dt;
        if (d_breath(a, S, col, 0, dt)) { d_state(a, DS_GROUND); a->d_bcool = 8.f; }
        return 1;
    }
    default: d_state(a, air ? DS_CIRCLE : DS_GROUND); return 1;
    }
}

/* A dragon a quest flies (OskActorDirective.fly): the quest moves it, the same way the game's own motions do; here are its
 * clips, which way it looks and how it leans. Far behind (> 6000) while unseen: placed there. */
static void perch_behave(Actor *a, const AnimSet *S, f32 dt) {
    /* rock / word wall perches: their own five clips (pc = the first), on the perch they were for */
    /* issue #18: on the ground (5) it lands, stands, shouts and takes off with the clips it fights there with */
    const int hole = a->q_perch == 2, ground = a->q_perch == 5, rock = a->q_perch == 3 || a->q_perch == 4;
    const int comes = !hole && (!ground || S->have[CLIP_D_COMES]); /* down through the air with this, then the clip of touching down */
    const int pc = a->q_perch == 4 ? CLIP_D_WIDLE : CLIP_D_RIDLE;
    const int idle = hole ? CLIP_D_HOLE : rock ? pc : ground ? CLIP_D_GIDLE : CLIP_D_PERCH;
    const int was = a->perched, wpc = was == 4 ? CLIP_D_WIDLE : CLIP_D_RIDLE;
    a->perched = a->q_fly == 3 ? a->q_perch : 0;
    if (a->perched && !was && a->q_fly_t < 1.f) d_event(a, OSK_DRAGON_EV_PERCH, NULL); /* touches down (not: was there all along) */
    if (a->d_on || a->d_clip_w > 0.01f) a->d_clip_t += dt;
    if (a->q_fly == 2) {
        const int lc = hole ? CLIP_D_HOLELAND : comes ? CLIP_D_COMES : CLIP_D_LAND; /* (the last folds its wings at once) */
        const f32 len = hole ? 1.33f : 3.33f, dur = d_dur(S, lc, len);
        d_play(a, lc, 0);
        a->d_clip_t = a->q_fly_t * (dur / len);
    } else if (a->q_fly == 4) {
        const int tc = was == 2 || a->d_clip == CLIP_D_HOLELEAVE ? CLIP_D_HOLELEAVE
                     : was == 5 || a->d_clip == CLIP_D_TAKEOFF ? CLIP_D_TAKEOFF
                     : was >= 3 ? wpc + 2 : a->d_clip == CLIP_D_RLEAVE || a->d_clip == CLIP_D_WLEAVE ? a->d_clip : CLIP_D_PLEAVE;
        const f32 len = tc == CLIP_D_HOLELEAVE ? 1.67f : 4.f, dur = d_dur(S, tc, len);
        d_play(a, tc, 0);
        a->d_clip_t = a->q_fly_t * (dur / len);
    } else if (a->perched && !was && a->q_fly_t < 1.f && comes) {
        d_play(a, ground ? CLIP_D_LAND : rock ? pc + 1 : CLIP_D_PLAND, 0); /* touches down */
    } else if (a->perched && ground && d_plays(a, S, CLIP_D_LAND)) { /* ... and stands */
    } else if (a->d_clip == CLIP_D_COMES || a->d_clip == CLIP_D_HOLELAND || a->d_clip == CLIP_D_PLEAVE || a->d_clip == CLIP_D_HOLELEAVE ||
               a->d_clip == CLIP_D_RLEAVE || a->d_clip == CLIP_D_WLEAVE || a->d_clip == CLIP_D_LAND || a->d_clip == CLIP_D_TAKEOFF) {
        if (a->d_on) { if (a->perched) d_play(a, idle, 1); else d_stop(a); }
    } else if (a->perched) {
        if (!a->d_on || (a->d_loop && a->d_clip != idle)) d_play(a, idle, 1);
    } else if (a->d_on && a->d_loop) d_stop(a); /* in the air nothing it stood or sat with is left: Alduin came to Kynesgrove with the ground's idle, its wings folded */
    /* issue #4: a shout from a tower perch is the graph's ST_Perch_Tower_Shout (inhale, exhale), as on the rock and word
     * wall perches; it used to be the Alduin tower roar, so Helgen's keep top and scene C's wall roared where the game
     * draws breath and shouts (scene C: fire down into the street). The roar is kept for data without the two clips. */
    const int top_in = S->have[CLIP_D_TINHALE] && S->have[CLIP_D_TFLAME] ? CLIP_D_TINHALE : CLIP_D_PROAR;
    if (a->act_seen != a->q_act_n && a->q_fly != 2 && a->q_fly != 4) {
        a->act_seen = a->q_act_n;
        a->d_fire = a->q_act_fire;
        a->d_aim = a->q_act_aim && a->q_act == 1;
        memcpy(a->d_aim_at, a->q_act_at, sizeof a->d_aim_at);
        if (a->q_act == 2 && a->perched) d_play(a, CLIP_D_HOLEBITE, 0), a->d_clip_t = 0.f;
        else if (a->q_act == 1)
            d_play(a, !a->perched ? (a->speed < 400.f ? CLIP_D_HINHALE : CLIP_D_FLYIN) : ground ? CLIP_D_INHALE : hole ? CLIP_D_HOLEIN : rock ? pc + 3 : top_in, 0), a->d_clip_t = 0.f;
    } else if (a->d_on && !a->d_loop && (a->q_fly & 1) && a->d_clip_t >= d_dur(S, a->d_clip, 1.f)) {
        /* Flush any tail animation events (e.g. End_Tower_Smash at t=1.998s of 2.000s) before switching clips. */
        if (G.event_fn && S->have[a->d_clip] && a->ev_clip == &S->clip[a->d_clip] && a->ev_t < S->clip[a->d_clip].duration) {
            osk_anim_events(a->ev_clip, a->ev_t, a->ev_clip->duration - a->ev_t + 1e-3f, 0, anim_event, a);
            a->ev_t = a->ev_clip->duration;
        }
        if (a->d_clip == CLIP_D_FLYIN) d_play(a, CLIP_D_FLYOUT, 0);
        else if (a->d_clip == CLIP_D_HOLEIN) d_play(a, CLIP_D_HOLEOUT, 0);
        else if (a->d_clip == CLIP_D_HINHALE) d_play(a, a->speed < 400.f ? CLIP_D_HBREATH : CLIP_D_FLYOUT, 0); /* hanging in the air (issue #18) */
        else if (a->d_clip == CLIP_D_INHALE) d_play(a, CLIP_D_BREATH, 0);
        else if (a->d_clip == CLIP_D_RINHALE || a->d_clip == CLIP_D_WINHALE) d_play(a, a->d_clip + 1, 0);
        else if (a->d_clip == CLIP_D_TINHALE) d_play(a, CLIP_D_TFLAME, 0);
        else if (a->perched) d_play(a, idle, 1);
        else d_stop(a);
    }
    if (a->d_on && a->d_clip == CLIP_D_HBREATH && a->speed > 600.f) { /* off again, still breathing */
        const f32 t = a->d_clip_t;
        d_play(a, CLIP_D_FLYOUT, 0);
        a->d_clip_t = t;
    }
    /* The flame of a fire shout: from the exhale's Voice_SpellFire_Event (0.333 s of every 3 s exhale clip) to 88%. */
    if (a->d_on && a->d_fire && (a->d_clip == CLIP_D_FLYOUT || a->d_clip == CLIP_D_HOLEOUT || a->d_clip == CLIP_D_PROAR || a->d_clip == CLIP_D_RFLAME ||
                    a->d_clip == CLIP_D_WFLAME || a->d_clip == CLIP_D_TFLAME || a->d_clip == CLIP_D_HBREATH || a->d_clip == CLIP_D_BREATH)) {
        const f32 dur = d_dur(S, a->d_clip, 2.2f), from = a->d_clip == CLIP_D_PROAR ? 0.08f * dur : 0.111f * dur;
        if (a->d_clip_t >= from && a->d_clip_t <= 0.88f * dur && (a->d_tick -= dt) <= 0.f) {
            a->d_tick = 0.05f;
            f32 o[3], dir[3];
            d_breath_ray(a, a->d_clip == CLIP_D_FLYOUT || a->d_clip == CLIP_D_RFLAME || a->d_clip == CLIP_D_WFLAME || a->d_clip == CLIP_D_TFLAME || a->d_clip == CLIP_D_HBREATH, o, dir); /* down from a wall */
            if (G.dragon_fn) G.dragon_fn(G.dragon_user, a->ref_id, OSK_DRAGON_EV_BREATH_TICK, o, dir);
        }
    }
    /* Crisp clip weight transition (fade_into already crossfades pose changes smoothly over FADE_TIME). */
    a->d_clip_w = approach(a->d_clip_w, a->d_on ? 1.f : 0.f, dt * 6.f);
}
static void fly_to_goal(Actor *a, const AnimSet *S, f32 dt) {
    if (a->furn_state) furn_cancel(a);
    if (a->nav_ticket) { osk_nav_cancel(a->nav_ticket); a->nav_ticket = 0; }
    a->path_n = 0;
    a->mode = MODE_IDLE;
    perch_behave(a, S, dt);
    if (!a->fly_init) {
        a->fly_init = 1;
        memcpy(a->fly_at, a->q_goal, sizeof a->fly_at);
        memset(a->fly_v, 0, sizeof a->fly_v);
    }
    f32 d2 = 0.f, raw_v[3] = {0.f, 0.f, 0.f};
    for (int i = 0; i < 3; i++) {
        const f32 d = a->q_goal[i] - a->pos[i];
        d2 += d * d;
        if (dt > 0.f) raw_v[i] = (a->q_goal[i] - a->fly_at[i]) / dt;
        a->fly_at[i] = a->q_goal[i];
    }
    const f32 raw_sp = sqrtf(raw_v[0] * raw_v[0] + raw_v[1] * raw_v[1] + raw_v[2] * raw_v[2]);
    const f32 d = sqrtf(d2);
    /* Smooth flight velocity so wing flapping/gliding, heading, pitch & bank never jitter at 60 Hz. */
    if (raw_sp <= 6000.f) {
        const f32 vf = dt > 0.f ? (dt * 8.f < 1.f ? dt * 8.f : 1.f) : 1.f;
        for (int i = 0; i < 3; i++) a->fly_v[i] += (raw_v[i] - a->fly_v[i]) * vf;
    }
    a->hidden_t = a->visible ? 0.f : a->hidden_t + dt;
    if (d2 > 6000.f * 6000.f && a->hidden_t > 0.5f) memcpy(a->pos, a->q_goal, sizeof a->pos);
    const int tight = a->q_fly == 2 || a->q_fly == 3 || a->q_fly == 4;
    if (tight && d < 1200.f) {
        /* Track landing/perched/takeoff spline directly so claws grip the exact tower rim & hole! */
        const f32 tk = dt * 24.f < 1.f ? dt * 24.f : 1.f;
        for (int i = 0; i < 3; i++) a->pos[i] += (a->q_goal[i] - a->pos[i]) * tk;
    } else {
        f32 k = dt * 12.f;
        if (k > 1.f) k = 1.f;
        const f32 most = 3500.f * dt;
        if (d * k > most && d > 0.f) k = most / d;
        for (int i = 0; i < 3; i++) a->pos[i] += (a->q_goal[i] - a->pos[i]) * k;
    }
    const f32 *v = a->fly_v;
    f32 fast = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    const f32 over = sqrtf(v[0] * v[0] + v[1] * v[1]);
    if (fast > 6000.f) fast = 0.f; /* it was moved, not flown */
    const int sits = a->q_fly == 2 || a->q_fly == 3;
    f32 bank = 0.f, pitch = 0.f;
    if (sits) {
        const f32 turn_rate = a->q_fly == 2 ? 3.2f : 2.0f;
        f32 want = a->q_heading;
        if (a->q_perch == 5 && a->d_on && a->d_aim && (a->d_clip == CLIP_D_INHALE || a->d_clip == CLIP_D_BREATH))
            want = atan2f(a->d_aim_at[0] - a->pos[0], a->d_aim_at[1] - a->pos[1]);
        f32 dh = wrap_pi(want - a->heading), max = turn_rate * dt;
        dh = dh > max ? max : dh < -max ? -max : dh;
        a->heading = wrap_pi(a->heading + dh);
    } else if (a->q_fly == 4 && a->d_clip == CLIP_D_HOLELEAVE) {
        /* mttakeoff_towerattack.hkx backs out of the tower hole while turning 180 deg over 1.67 s. */
        f32 u = a->q_fly_t / 1.67f;
        if (u > 1.f) u = 1.f;
        f32 target_h = wrap_pi(a->q_heading + 3.14159265f * u);
        f32 dh = wrap_pi(target_h - a->heading), max = 3.5f * dt;
        dh = dh > max ? max : dh < -max ? -max : dh;
        a->heading = wrap_pi(a->heading + dh);
    } else if (a->q_fly != 4 && over < 400.f && a->d_on && a->d_aim && (a->d_clip == CLIP_D_HINHALE || a->d_clip == CLIP_D_HBREATH)) {
        d_face(a, a->d_aim_at[0], a->d_aim_at[1], 1.5f, dt); /* shouting from where it hangs: at whom (issue #18) */
    } else if (a->q_fly != 4) {
        f32 vx = v[0], vy = v[1], vz = v[2], vo = over, vf = fast;
        if (vo < 60.f && d > 120.f) {
            vx = a->q_goal[0] - a->pos[0]; vy = a->q_goal[1] - a->pos[1]; vz = a->q_goal[2] - a->pos[2];
            vo = sqrtf(vx * vx + vy * vy); vf = d;
        }
        if (vo > 40.f) {
            f32 dh = wrap_pi(atan2f(vx, vy) - a->heading), max = 2.0f * dt;
            dh = dh > max ? max : dh < -max ? -max : dh;
            a->heading = wrap_pi(a->heading + dh);
            if (dt > 0.f) { /* into the turn; up and down with the way it flies */
                bank = dh / dt * 0.45f;
                if (bank > 0.55f) bank = 0.55f;
                if (bank < -0.55f) bank = -0.55f;
                pitch = atan2f(vz, vo) * 0.65f;
                if (pitch > 0.55f) pitch = 0.55f;
                if (pitch < -0.55f) pitch = -0.55f;
            }
        }
        if (vf > fast) fast = vf;
    }
    a->lean[0] += (pitch - a->lean[0]) * (dt < 0.5f ? dt * 3.f : 1.f);
    a->lean[1] += (bank - a->lean[1]) * (dt < 0.5f ? dt * 3.f : 1.f);
    a->speed = fast;
    a->walk_w = approach(a->walk_w, fast > 80.f ? 1.f : 0.f, dt * 2.0f);
    /* it beats its wings when it climbs, and now and then between glides */
    if ((a->d_beat += dt) > 8.f) a->d_beat = 0.f;
    a->run_w = approach(a->run_w, v[2] > 0.10f * fast || (v[2] > -0.15f * fast && a->d_beat < 4.5f) ? 1.f : 0.f, dt * 2.0f);
    a->turn_w = approach(a->turn_w, 0.f, dt * 4.f);
    const OskAnimClip *wc = &S->clip[CLIP_WALK];
    if (S->have[CLIP_WALK] && wc->duration > 0.f) {
        const f32 cyc = wc->duration + (S->have[CLIP_RUN] ? (S->clip[CLIP_RUN].duration - wc->duration) * a->run_w : 0.f);
        a->phase += cyc > 0.f ? dt / cyc : 0.f;
        a->phase -= floorf(a->phase);
        a->t_walk = a->phase * wc->duration;
    }
    a->t_idle = osk_anim_time(&S->clip[CLIP_IDLE], a->t_idle + dt, 1);
}

/* What the clip being played says happens (a swing, a step, a sound): given out as it gets there. */
/* issue #4: what a dragon says that its clips do not: the shout's words begin as it draws breath (the inhale clips and
 * the tower roar; the exhale's Voice_SpellFire_Event lets them out), and it roars now and then in flight (the clips
 * have no roar of their own; mtflight_roar, which has, is never played). */
static void dragon_voice(Actor *a, const AnimSet *S, const OskAnimClip *c) {
    static const s8 kDraw[] = {CLIP_D_INHALE, CLIP_D_HINHALE, CLIP_D_HOLEIN, CLIP_D_FLYIN, CLIP_D_PROAR, CLIP_D_RINHALE, CLIP_D_WINHALE, CLIP_D_TINHALE};
    if (c && c != a->ev_clip && a->d_on && c == &S->clip[a->d_clip])
        for (u32 i = 0; i < sizeof kDraw; i++)
            if (a->d_clip == kDraw[i]) { anim_event(a, NULL, "BeginCastVoice"); break; }
    const int air = (a->q_fly && !a->perched) || (a->dstate >= DS_TAKEOFF && a->dstate < DS_GROUND) || a->dstate == DS_PERCH_FLY ||
                    (a->dstate == DS_CRASH && a->d_sub == 0);
    if (!air) { a->d_roar = 3.f + 4.f * rng_f(&a->rng); return; }
    a->d_roar -= G.dt;
    if (a->d_roar <= 0.f) {
        a->d_roar = 8.f + 7.f * rng_f(&a->rng);
        anim_event(a, NULL, "NPCDragonFlightRoarTag"); /* the roar itself, and what comes back from far (mtflight_roar's events) */
        anim_event(a, NULL, "SoundPlay.NPCDragonFlightRoarDistantBSD");
    }
}

static void actor_events(Actor *a) {
    const AnimSet *S = &G.sets[a->set];
    const OskAnimClip *c = NULL;
    f32 t = a->combat_t, end = 0.f;
    int loop = 0;
    /* issue #4: a dragon is heard much farther away (its wing beats, roars and shouts carry for thousands of units;
     * Alduin over Helgen is rarely within the usual radius) */
    const f32 radius = S->set_flags & OSK_ASET_DRAGON ? DRAGON_EVENT_R : G.cfg.event_radius;
    if (!G.event_fn || a->dist > radius || a->rag) { a->ev_clip = NULL; return; }
    const OskAnimClip *k = combat_clip(a, S, &t, &end);
    if (a->d_on && S->have[a->d_clip]) c = &S->clip[a->d_clip], t = a->d_clip_t, loop = a->d_loop;
    else if (k && !(a->q_once && a->qi_slot >= 0)) c = k;
    else if (a->qi_slot >= 0) c = &S->qidle[a->qi_slot].clip, t = a->qi_t, loop = 1;
    else if (a->furn_state) {
        const FurnClip *f = furn_clip(a, a->furn_clip);
        if (f) c = &f->clip, t = a->furn_t, loop = furn_loops(a->furn_clip);
    }
    if (a->swim_w > 0.5f && !c) { /* the strokes (their sounds are the people's graph's: DefaultMale.txt SwimForwardSlow), no footsteps */
        const OskAnimClip *f = &S->swim[SW_FORWARD].clip, *i = S->swim[SW_IDLE].ok ? &S->swim[SW_IDLE].clip : NULL;
        const int go = a->walk_w > 0.3f;
        a->ev_clip = NULL;
        if (!(S->set_flags & OSK_ASET_HUMAN)) return;
        if (go || !i) {
            const f32 at = f->duration > 0.52f ? 0.52f / f->duration : 0.5f, was = a->swim_ph;
            a->swim_ph = a->phase;
            if (go && was < at && a->phase >= at) anim_event(a, NULL, "SoundPlay.FSTSwimSwim");
        } else {
            const f32 now = osk_anim_time(i, G.clock + 0.37f * (f32)(a->ref_id & 63u), 1), was = a->swim_ph * i->duration;
            a->swim_ph = i->duration > 0.f ? now / i->duration : 0.f;
            if (now > was && now - was < 0.5f) osk_anim_events(i, was, now - was, 0, anim_event, a);
        }
        return;
    }
    if (!c && S->have[CLIP_WALK] && (a->walk_w > 0.3f || S->flying)) { /* footsteps, wing beats */
        c = &S->clip[a->run_w > 0.5f && S->have[CLIP_RUN] ? CLIP_RUN : CLIP_WALK];
        t = a->phase * c->duration, loop = 1;
    }
    if (S->set_flags & OSK_ASET_DRAGON) dragon_voice(a, S, c);
    if (c != a->ev_clip) a->ev_clip = c, a->ev_t = loop ? t : 0.f;
    if (!c || t == a->ev_t) return;
    if (t > a->ev_t) osk_anim_events(c, a->ev_t, t - a->ev_t, 0, anim_event, a);
    else if (loop) osk_anim_events(c, a->ev_t, c->duration - a->ev_t + t, 1, anim_event, a);
    else osk_anim_events(c, 0.f, t, 0, anim_event, a);
    a->ev_t = t;
}

/* OSK_DRAGON_TRACE: where a dragon is, what moves it and what it plays, five times a second (scripts/dragon_trace.py reads it) */
static void dragon_trace(const Actor *a, const f32 *player, f32 dt) {
    static int on = -1;
    static f32 t;
    if (on < 0) on = getenv("OSK_DRAGON_TRACE") != NULL;
    if (!on || (t += dt) < 0.2f) return;
    t = 0.f;
    OSK_LOGI("dtrace %08x t %.2f at %.0f %.0f %.0f head %.2f lean %.2f %.2f speed %.0f goal %.0f %.0f %.0f dir %u fly %u %.1f perch %u st %u clip %d w %.2f walk %.2f run %.2f seen %u "
             "player %.0f %.0f %.0f", (unsigned)a->ref_id, (double)G.clock, (double)a->pos[0], (double)a->pos[1], (double)a->pos[2], (double)a->heading,
             (double)a->lean[0], (double)a->lean[1], (double)a->speed, (double)a->q_goal[0], (double)a->q_goal[1], (double)a->q_goal[2],
             a->q_dir, a->q_fly, (double)a->q_fly_t, a->q_perch, a->dstate, a->d_on ? a->d_clip : -1, (double)a->d_clip_w, (double)a->walk_w, (double)a->run_w,
             a->visible, (double)player[0], (double)player[1], (double)player[2]);
}

static void actor_world(const Actor *a, f32 w[12]) {
    const f32 c = cosf(a->heading) * a->scale, s = sinf(a->heading) * a->scale;
    w[0] = c, w[1] = s, w[2] = 0.f, w[3] = a->pos[0];
    w[4] = -s, w[5] = c, w[6] = 0.f, w[7] = a->pos[1];
    w[8] = 0.f, w[9] = 0.f, w[10] = a->scale, w[11] = a->pos[2];
    if (a->lean[0] != 0.f || a->lean[1] != 0.f) { /* a dragon in the air */
        const f32 cp = cosf(a->lean[0]), sp = sinf(a->lean[0]), cr = cosf(a->lean[1]), sr = sinf(a->lean[1]);
        const f32 R[3] = {c, -s, 0.f}, F[3] = {s * cp, c * cp, a->scale * sp}, U[3] = {-s * sp, -c * sp, a->scale * cp};
        for (int k = 0; k < 3; k++) w[k * 4] = R[k] * cr - U[k] * sr, w[k * 4 + 1] = F[k], w[k * 4 + 2] = U[k] * cr + R[k] * sr;
    }
    if (a->q_dir == 2 && a->qi_slot >= 0) { /* T-INTROVIS: riding a cart idle: the vehicle's full rotation */
        f32 rot[3] = {a->q_anchor_rot[0], a->q_anchor_rot[1], steps_in(a) && a->q_ease_t > 0.f ? a->heading : a->q_anchor_rot[2]};
        f32 r[9];
        osk_refr_rot3(rot, r);
        for (int k = 0; k < 3; k++)
            w[k * 4] = r[k * 3] * a->scale, w[k * 4 + 1] = r[k * 3 + 1] * a->scale, w[k * 4 + 2] = r[k * 3 + 2] * a->scale;
    }
}
/* The bones that trail behind (a wisp mother's scarves, an ice wraith's body). Few have any: they share some room, and who has
 * found none, or was not moved for a while, starts anew where they rest. Called from the animation jobs. */
#define LAG_SLOTS 12
static struct { _Atomic u32 ref; f32 t; OskAnimLagState b[OSK_ANIM_LAGS]; } s_lag[LAG_SLOTS];
static void trail_apply(const Actor *a, const AnimSet *S, const f32 w[12]) {
    if (!S->skel.lag_count) return;
    int k = -1;
    for (int i = 0; i < LAG_SLOTS && k < 0; i++) if (a->ref_id && atomic_load(&s_lag[i].ref) == a->ref_id) k = i;
    const int known = k >= 0;
    f32 dt = k < 0 ? 0.f : G.clock - s_lag[k].t;
    if (dt < 0.f || dt > 0.5f) dt = 0.f;
    for (int i = 0; i < LAG_SLOTS && k < 0 && a->ref_id; i++) {
        u32 was = atomic_load(&s_lag[i].ref);
        if (was && fabsf(G.clock - s_lag[i].t) < 1.f) continue;
        if (atomic_compare_exchange_strong(&s_lag[i].ref, &was, a->ref_id)) k = i;
    }
    OskAnimLagState still[OSK_ANIM_LAGS];
    if (known && s_lag[k].t == G.clock) dt = 1e-6f; /* a second pose in one frame */
    osk_anim_lag(&S->skel, k >= 0 ? s_lag[k].b : still, w, dt, a->model);
    if (k >= 0) s_lag[k].t = G.clock;
}
/* OSK_FEET_TRACE=<units>: who has his feet that far off the floor under him, as drawn, twice a second (host) */
static void feet_trace(const Actor *a, const OskCollisionWorld *col) {
    static f32 most = -1.f;
    if (most < 0.f) { const char *e = getenv("OSK_FEET_TRACE"); most = e ? (f32)atof(e) : 0.f; }
    if (most <= 0.f || (G.frame + a->ref_id) % 15u || a->combat_dead || !a->model_valid || a->hover > 0.f || a->dist > 3500.f) return;
    const AnimSet *S = &G.sets[a->set];
    f32 w[12], low = 1e9f, at[3] = {a->pos[0], a->pos[1], a->pos[2]};
    actor_world(a, w);
    for (int k = 0; k < 6; k++) {
        const int b = k < 2 ? S->ik_foot[k] : S->qik_leg[k - 2][2];
        if (b <= 0) continue;
        const f32 *m = (const f32 *)&a->model[b];
        const f32 z = w[8] * m[3] + w[9] * m[7] + w[10] * m[11] + w[11];
        if (z < low) low = z, at[0] = w[0] * m[3] + w[1] * m[7] + w[2] * m[11] + w[3], at[1] = w[4] * m[3] + w[5] * m[7] + w[6] * m[11] + w[7];
    }
    if (low > 1e8f) low = a->pos[2];
    const f32 o[3] = {at[0], at[1], low + 60.f}, d[3] = {0.f, 0.f, -1.f};
    OskRayHit h;
    const int hit = osk_collision_raycast(col, o, d, 6000.f, &h);
    const f32 gap = hit ? low - h.point[2] : 9999.f;
    if ((gap > most && !held(col, a->pos[0], a->pos[1], low)) || gap < -most)
        OSK_LOGI("feet: %08x %+.0f (his place %+.0f) at %.0f %.0f %.0f on %s, mode %d travel %d furn %d use %d goal %.0f %.0f %.0f quest %d/%d ride %d solid %d dist %.0f %s", (unsigned)a->ref_id,
                 (double)gap, (double)(hit ? a->pos[2] - h.point[2] : 9999.f), (double)a->pos[0], (double)a->pos[1], (double)a->pos[2], !hit ? "nothing" : h.terrain ? "the ground" : "something built",
                 a->mode, a->travel, a->furn_state, a->furn_use, (double)a->goal[0], (double)a->goal[1], (double)a->goal[2], a->q_moved, a->q_dir, a->qi_slot, s_solid_ready, (double)a->dist, a->visible ? "seen" : "");
}

static void mat34_mul(const f32 *a, const f32 *b, f32 *o);

/* ---- AnimObjects (anim/anim_props.h): the props of the clip he plays, loaded by the resource cache as it begins ---- */
static void props_drop(Actor *a) {
    for (u32 k = 0; k < a->prop_n; k++) osk_res_release(a->prop_res[k]);
    a->prop_n = a->prop_on = 0;
    a->prop_clip = 0;
}
/* The furniture or idle clip that has his hands (as anim_job poses him), NULL: none. */
static const FurnClip *prop_clip(const Actor *a, f32 *t) {
    const AnimSet *S = &G.sets[a->set];
    if (a->rag || a->combat_dead || a->combat || a->bl_st) return NULL;
    if (a->q_dir == 2 && a->qi_slot >= 0 && S->qidle[a->qi_slot].ok) { *t = a->qi_t; return &S->qidle[a->qi_slot]; }
    if (a->furn_state < FS_ENTER || a->furn_w < 0.5f) return NULL;
    *t = a->furn_t;
    return furn_clip(a, a->furn_clip);
}
static void props_step(Actor *a) {
    f32 t = 0.f;
    const FurnClip *c = prop_clip(a, &t);
    const u64 key = c ? c->key : 0;
    if (key != a->prop_clip) {
        OskClipProp p[OSK_ANIM_PROPS_MAX];
        OskResMesh res[OSK_ANIM_PROPS_MAX];
        u16 bone[OSK_ANIM_PROPS_MAX];
        u32 n = 0;
        const u32 of = osk_anim_props_of(G.aobj, key, p);
        for (u32 i = 0; i < of; i++) {
            const int b = osk_anim_skeleton_find(&G.sets[a->set].skel, p[i].bone);
            const u64 mesh = osk_anim_prop_mesh(&p[i]);
            if (b < 0 || !osk_assets_find(mesh, NULL)) continue; /* (an install converted before) */
            const OskResMesh r = osk_res_mesh_acquire(mesh, 1.0f);
            int worn = !r;
            for (u32 k = 0; k < a->attach_count && !worn; k++) worn = a->att_res[k] == r; /* the headsman's axe is his weapon too */
            if (worn) { if (r) osk_res_release(r); continue; }
            p[n] = p[i], res[n] = r, bone[n++] = (u16)b;
        }
        props_drop(a); /* after: the ones both clips have stay loaded */
        memcpy(a->prop, p, n * sizeof p[0]);
        memcpy(a->prop_res, res, n * sizeof res[0]);
        memcpy(a->prop_bone, bone, n * sizeof bone[0]);
        a->prop_n = (u8)n;
        a->prop_clip = key;
    }
    a->prop_on = 0;
    for (u32 k = 0; k < a->prop_n; k++)
        if (osk_anim_prop_shown(&a->prop[k], t, c->clip.duration)) a->prop_on |= (u8)(1u << k);
}
/* Prop `k` as `w` (the actor's matrix) has it: its mesh once it is loaded and while it is in hand, else 0. */
static OskGpuMesh prop_draw(const Actor *a, u32 k, const f32 *w, const f32 **aw, const OskResSubmeshInfo **subs, u32 *n) {
    if (!(a->prop_on >> k & 1)) return 0;
    OskGpuMesh g = osk_res_mesh_draw_info(a->prop_res[k], subs, n, NULL);
    f32 *m = g ? (f32 *)osk_frame_alloc(12 * sizeof(f32), 16) : NULL;
    if (!m) return 0;
    mat34_mul(w, a->model[a->prop_bone[k]], m);
    *aw = m;
    return g;
}
/* The ragdoll bodies of a set (main thread, once): their bones, for the pose history (anim_job). */
static const OskRagdollDef *rag_def_of(const AnimSet *S) {
    const OskRagdollHeader *h = (const OskRagdollHeader *)G.rag_data;
    if (!h) return NULL;
    const OskRagdollDef *d = (const OskRagdollDef *)(h + 1);
    for (u32 i = 0; i < h->def_count; i++)
        if (d[i].skel_key == S->skel_key) return &d[i];
    return NULL;
}
static const OskRagdollBody *rag_bodies(const OskRagdollDef *df) {
    const OskRagdollHeader *h = (const OskRagdollHeader *)G.rag_data;
    return (const OskRagdollBody *)((const OskRagdollDef *)(h + 1) + h->def_count) + df->body_first;
}
const OskRagdollBody *osk_actors_ragdoll_bodies(u64 skel_key, u32 *count) {
    const OskRagdollHeader *h = (const OskRagdollHeader *)G.rag_data;
    const OskRagdollDef *d = h ? (const OskRagdollDef *)(h + 1) : NULL;
    for (u32 i = 0; h && i < h->def_count; i++)
        if (d[i].skel_key == skel_key && d[i].body_count <= OSK_RAGDOLL_MAX_BODIES) return *count = d[i].body_count, rag_bodies(&d[i]);
    return NULL;
}
static void rag_set(AnimSet *S) {
    S->rag_res = 1, S->rag_n = 0;
    /* dragons too (their death ragdoll), within the solver's limits: a skeleton it can pose, bodies it keeps */
    const OskRagdollDef *df = S->skel.bone_count && S->skel.bone_count <= OSK_RAGDOLL_BONES ? rag_def_of(S) : NULL;
    if (!df || df->body_count > OSK_RAGDOLL_MAX_BODIES) return;
    const OskRagdollBody *b = rag_bodies(df);
    const u32 n = df->body_count < RAG_HIST ? df->body_count : RAG_HIST;
    for (u32 i = 0; i < n; i++) S->rag_bone[i] = (s16)osk_anim_skeleton_find(&S->skel, b[i].bone);
    S->rag_n = (u8)n;
}

/* Dead when it got here and not down yet: nobody is to see it fall (one without a ragdoll lies there at once). */
static int rag_unseen(const Actor *a) { return a->rag_placed && !a->collapse && a->rag < RAG_LANDED && a->rag_wait < RAG_HIDE_S; }

/* ... and he will not be there soon: a quarter of the pace (one in Markarth took 2.6 ms of every frame, just after the loading screen). */
static int rag_far(const Actor *a) { return a->rag_placed && !G.curtain && a->dist > RAG_NEAR; }

/* One placed dead whom nobody moved: as the level designers left it, where they left it. */
static int rag_lay(Actor *a, const AnimSet *S) {
    const OskRecActorRef *r = G.rag_poses && !(S->set_flags & OSK_ASET_DRAGON) ? achr_row(a->ref_id) : NULL;
    if (!r || !(r->flags & OSK_ACTOR_F_STARTS_DEAD) || fabsf(r->pos[0] - a->pos[0]) > 2.f || fabsf(r->pos[1] - a->pos[1]) > 2.f ||
        fabsf(r->pos[2] - a->pos[2]) > 150.f || !(a->scale > 0.01f)) /* (its place in the world is the lowest point of it) */
        return 0;
    const f32 at[3] = {0.f, 0.f, (r->pos[2] - a->pos[2]) / a->scale};
    a->heading = r->rot[2];
    return osk_ragdoll_lay(G.rag_poses, a->ref_id, S->skel_key, &S->skel, at, a->model);
}

/* The dead go limp, as in Skyrim: from the pose they were in, each part moving as it was (the bones' last two poses),
 * struck where the blow landed. 0: no ragdoll for it. */
static int rag_begin_ex(Actor *a, int lay) { /* lay: it lay still (its pose is where it is) */
    const AnimSet *S = &G.sets[a->set];
    if (!G.rag_data || !a->model_valid) return 0;
    if (S->set_flags & OSK_ASET_DRAGON) {
        /* a dragon goes limp only once it lies on the ground with its death played out */
        if (a->dstate != DS_DEAD || (a->combat_t < 3.f && !(a->q_once && a->qi_slot >= 0)) || !S->rag_n || /* (or at the end of a finishing move) */
            S->skel.bone_count > OSK_RAGDOLL_BONES)
            return 0;
    }
    const OskRagdollDef *df = rag_def_of(S);
    if (!df || df->body_count > OSK_RAGDOLL_MAX_BODIES) return 0;
    { /* not before the floor under it is there (a cell still loading): it would fall out of the world */
        const f32 o[3] = {a->pos[0], a->pos[1], a->pos[2] + 64.f}, dn[3] = {0.f, 0.f, -1.f};
        OskRayHit h;
        f32 z, n[3];
        if (!osk_collision_raycast(G.col, o, dn, 6000.f, &h) && !osk_collision_terrain_height(G.col, o[0], o[1], &z, n)) return 0;
    }
    u32 slot = 0, used = 0, alive = 0; /* alive: the slots of those who will get up again: the last to be taken */
    f32 oldest = -1.f;
    for (u32 i = 0; i < G.cfg.max_actors; i++)
        if (G.actors[i].rag_slot && G.actors[i].knocked_down) alive |= 1u << (G.actors[i].rag_slot - 1u);
    for (u32 i = 0; i < MAX_RAGS; i++) used += G.rag_used[i];
    if (a->rag_placed && used >= (G.curtain ? MAX_RAGS : RAG_RUSH)) return 0;
    if (a->rag_placed && G.curtain && !solid_here(a->pos[0], a->pos[1])) return 0; /* (a slow card: what is under it so far need not be the floor) */
    for (u32 i = 0; i < MAX_RAGS; i++) {
        if (!G.rag_used[i]) { slot = i; break; }
        const f32 age = G.rags[i].t + (alive >> i & 1u ? 0.f : 1e6f);
        if (age > oldest) oldest = age, slot = i;
    }
    if (G.rag_used[slot] && !(alive >> slot & 1u) && !a->rag_placed && !lay && G.rags[slot].t < 1.5f) return 0; /* (it would freeze upright, half fallen: one after the other then) */
    if (G.rag_used[slot])
        for (u32 i = 0; i < G.cfg.max_actors; i++)
            if (G.actors[i].rag_slot == slot + 1) G.actors[i].rag = RAG_LIES, rag_drop(&G.actors[i]);
    const int left = a->rag_placed && rag_lay(a, S);
    f32 w[12];
    actor_world(a, w);
    OskRagdollMotion mo;
    OskAnimMat34 prev[OSK_RAGDOLL_MAX_BODIES];
    memset(&mo, 0, sizeof mo);
    const OskRagdollBody *bodies = rag_bodies(df);
    const char *how = left ? "as it was left" : "still";
    if (!a->rag_placed && !lay) {
        const f32 hdt = a->model_t - a->hist_t;
        if (a->hist_ok && a->rag_hist && hdt > 0.004f && hdt < 0.25f && G.clock - a->model_t < 0.25f) {
            /* the animation's own motion: a runner falls on, an arm swings on */
            for (u32 i = 0; i < df->body_count && i < OSK_RAGDOLL_MAX_BODIES; i++) {
                const int bone = i < S->rag_n ? S->rag_bone[i] : osk_anim_skeleton_find(&S->skel, bodies[i].bone);
                memcpy(prev[i], i < S->rag_n ? a->rag_hist[i] : a->model[bone < 0 ? 0 : bone], sizeof prev[i]);
            }
            mo.prev = (const OskAnimMat34 *)prev;
            memcpy(mo.prev_world, a->hist_w, sizeof mo.prev_world);
            memcpy(w, a->model_w, sizeof w); /* where it was at that pose (it has walked on since: that is not twice the speed) */
            mo.dt = hdt;
            how = "moving";
        } else {
            mo.vel[0] = sinf(a->heading) * a->speed, mo.vel[1] = cosf(a->heading) * a->speed;
        }
        if (a->kb_t > 0.f) mo.vel[0] += a->kb_vel[0], mo.vel[1] += a->kb_vel[1];
        const f32 chest[3] = {a->pos[0], a->pos[1], a->pos[2] + 95.f * a->scale};
        if (a->blow_t > 0.f && G.clock - a->blow_t < 0.6f) { /* struck: there */
            memcpy(mo.blow_at, a->blow_at, sizeof mo.blow_at), memcpy(mo.blow, a->blow, sizeof mo.blow);
            for (int k = 0; k < 3; k++) mo.vel[k] += a->kill_v[k];
            how = "struck";
        } else if (G.killer_fn) { /* killed by someone (a quest's archers): the blow came from them */
            const u32 k = G.killer_fn(a->ref_id);
            f32 from[3];
            int at = 0;
            if (k == 0x14u) memcpy(from, G.scene_player, sizeof from), at = 1;
            else if (k) {
                for (u32 i = 0; i < G.cfg.max_actors && !at; i++)
                    if (G.actors[i].active && G.actors[i].ref_id == k) memcpy(from, G.actors[i].pos, sizeof from), at = 1;
            }
            f32 d[2] = {chest[0] - (at ? from[0] : chest[0]), chest[1] - (at ? from[1] : chest[1])};
            const f32 l = sqrtf(d[0] * d[0] + d[1] * d[1]);
            if (at && l > 1.f) {
                const f32 J = l > 400.f ? 450.f : 600.f; /* an arrow; a blade (native Skyrim body masses 2..7 kg) */
                const f32 v = osk_death_speed(17.f, l > 400.f, 1.f); /* (no blow was struck here: a soldier's bow and an iron arrow do 17) */
                memcpy(mo.blow_at, chest, sizeof chest);
                mo.blow[0] = d[0] / l * J, mo.blow[1] = d[1] / l * J;
                mo.vel[0] += d[0] / l * v, mo.vel[1] += d[1] / l * v;
                how = "shot";
            }
        }
    }
    OskRagdoll *r = &G.rags[slot];
    if (!osk_ragdoll_start(r, bodies, df->body_count, &S->skel, (const OskAnimMat34 *)a->model, w, &mo)) return 0;
    a->rag_left = 0;
    if (left) { /* it lies as it is, unless what it lay on is not there */
        f32 low[3];
        OskRayHit h;
        osk_ragdoll_place(r, low);
        const f32 o[3] = {r->b[0].x[0], r->b[0].x[1], r->b[0].x[2] + 8.f}, dn[3] = {0.f, 0.f, -1.f};
        a->rag_left = osk_collision_raycast(G.col, o, dn, o[2] - low[2] + 48.f, &h) != 0;
    }
    static int trace = -1;
    if (trace < 0) trace = getenv("OSK_RAG_TRACE") != NULL;
    if (trace)
        OSK_LOGI("actor: %08x goes limp (%s) at (%.0f %.0f %.0f), pelvis at (%.0f %.0f %.0f) moving (%.0f %.0f %.0f), blow (%.0f %.0f %.0f), "
                 "%u bodies %u pairs",
                 (unsigned)a->ref_id, how, (double)a->pos[0], (double)a->pos[1], (double)a->pos[2], (double)r->b[0].x[0],
                 (double)r->b[0].x[1], (double)r->b[0].x[2], (double)r->b[0].v[0],
                 (double)r->b[0].v[1], (double)r->b[0].v[2], (double)mo.blow[0], (double)mo.blow[1], (double)mo.blow[2], r->n, r->npair);
    G.rag_used[slot] = 1;
    a->rag_slot = (u8)(slot + 1);
    a->rag = RAG_FALLS;
    if (a->furn_state) furn_cancel(a);
    a->furn_w = 0.f;
    a->q_dir = a->q_once = 0;
    a->up_clip = 0, a->getup.active = 0;
    a->qi_slot = -1;
    a->collapse = 0;
    a->hover = a->kb_t = 0.f;
    return 1;
}

/* ---------------------------------------------------------------- a severed head (Helgen's block) */
/* The submeshes that go with the head when it comes off: dismember parts of the head, hair, ears, circlets, helmets,
 * and unpartitioned ones skinned to the head alone (eyes, brows, mouth). The neck (230) stays on the body. */
static u64 skin_head_mask(SkinSlot *s) {
    if (s->head_res) return s->head_mask;
    s->head_res = 1, s->head_mask = 0;
    const AnimSet *S = &G.sets[s->set];
    for (u32 k = 0; k < s->submesh_count && k < 64; k++) {
        const OskSkinSubmesh *sub = &s->subs[k];
        const u16 bp = sub->body_part;
        int head;
        if (bp == 0xFFFFu) {
            head = S->head_bone >= 0 && sub->palette_count > 0;
            for (u32 e = 0; head && e < sub->palette_count; e++) {
                const u32 at = sub->palette_first + e;
                const u16 sb = at < s->entries ? s->entry_skel[at] : (u16)0xFFFFu;
                head = sb < MAX_BONES && S->look_sub[sb] == 3;
            }
        } else {
            head = bp == 30 || bp == 31 || (bp >= 41 && bp <= 43) || (bp >= 130 && bp <= 132) || (bp >= 141 && bp <= 143) || bp == 150;
        }
        if (head) s->head_mask |= 1ull << k;
    }
    return s->head_mask;
}
static int gore_mesh(Actor *a, const char *path) { /* the game's gore cap, when converted (actors_npc.osk): 1 + mesh index */
    const u64 key = osk_path_key(path);
    if (a->mesh_count >= MAX_MESHES || !osk_assets_find(key, NULL)) return 0;
    mesh_add(a, key, 0, 0);
    return a->mesh_count;
}
/* At the axe's fall (main thread): the head's meshes leave the body as one rigid thing on a physics ball, which drops off
 * the block's far side; the neck keeps its stump. */
static void sever_begin(Actor *a) {
    a->sever_tried = 1;
    const AnimSet *S = &G.sets[a->set];
    u32 k = 0;
    while (k < SEVER_MAX && G.sever[k].used) k++;
    if (k == SEVER_MAX || !G.sever[k].model0 || S->head_bone < 0 || S->skel.bone_count > MAX_BONES) return;
    struct Sever *sv = &G.sever[k];
    memcpy(sv->model0, a->model, sizeof(OskAnimMat34) * S->skel.bone_count);
    actor_world(a, sv->W0);
    /* the middle of the head, from the head bone: where it is in the bind pose (a head stands about 13 units over its
     * bone's root, a little forward) */
    f32 c_local[3] = {0.f, 0.f, 0.f};
    {
        OskAnimPose *bp = G.batches[0].pa; /* (the jobs are not running: behave comes first) */
        osk_anim_pose_bind(&S->skel, bp);
        osk_anim_model_matrices(&S->skel, bp, G.scratch_model);
        const f32 *hb = G.scratch_model[S->head_bone];
        const f32 want[3] = {hb[3], hb[7] + 1.5f, hb[11] + 6.5f}, d[3] = {want[0] - hb[3], want[1] - hb[7], want[2] - hb[11]};
        const f32 s2 = hb[0] * hb[0] + hb[4] * hb[4] + hb[8] * hb[8];
        for (int i = 0; i < 3; i++) c_local[i] = (hb[i] * d[0] + hb[4 + i] * d[1] + hb[8 + i] * d[2]) / (s2 > 1e-8f ? s2 : 1.f);
        static int once;
        if (!once++) OSK_LOGI("actor: head bone %d bind at (%.1f %.1f %.1f)", S->head_bone, (double)hb[3], (double)hb[7], (double)hb[11]);
    }
    f32 hw[12], m[12];
    mat34_mul(sv->W0, a->model[S->head_bone], hw);
    const f32 hs = sqrtf(hw[0] * hw[0] + hw[4] * hw[4] + hw[8] * hw[8]), inv = hs > 1e-6f ? 1.f / hs : 1.f;
    for (int r = 0; r < 3; r++) {
        m[r * 4] = hw[r * 4] * inv, m[r * 4 + 1] = hw[r * 4 + 1] * inv, m[r * 4 + 2] = hw[r * 4 + 2] * inv;
        m[r * 4 + 3] = hw[r * 4] * c_local[0] + hw[r * 4 + 1] * c_local[1] + hw[r * 4 + 2] * c_local[2] + hw[r * 4 + 3];
    }
    sv->phys = osk_phys_add_sphere(HEAD_R * a->scale, HEAD_KG, m, (u64)0x5EE4u << 32 | a->ref_id);
    if (!sv->phys) return;
    /* the blade's follow-through: off the far side of the block, tumbling forward */
    const f32 fx = sinf(a->heading), fy = cosf(a->heading);
    const f32 v0[3] = {fx * 75.f, fy * 75.f, -30.f}, w0[3] = {fy * 7.f, -fx * 7.f, 0.f};
    osk_phys_set_damping(sv->phys, HEAD_LIN_DAMP, HEAD_ANG_DAMP); /* a head rolls a little, not like a ball */
    osk_phys_push(sv->phys, NULL, v0);
    osk_phys_spin(sv->phys, w0);
    f32 P0[12];
    if (!osk_phys_matrix(sv->phys, P0)) memcpy(P0, m, sizeof P0);
    memcpy(sv->P, P0, sizeof sv->P);
    /* inverse of a rotation + translation */
    for (int r = 0; r < 3; r++) {
        for (int c = 0; c < 3; c++) sv->P0inv[r * 4 + c] = P0[c * 4 + r];
        sv->P0inv[r * 4 + 3] = -(P0[r] * P0[3] + P0[4 + r] * P0[7] + P0[8 + r] * P0[11]);
    }
    sv->used = 1, sv->ref = a->ref_id, sv->t = 0.f;
    const int female = S->desc && S->desc->skeleton && strstr(S->desc->skeleton, "female") != NULL;
    sv->neck_m = (u8)gore_mesh(a, female ? "meshes/actors/character/character assets/decapitatedneckfemale_1.nif"
                                         : "meshes/actors/character/character assets/decapitatedneck_1.nif");
    sv->gore_m = (u8)gore_mesh(a, female ? "meshes/actors/character/character assets/decapitatedheadgorehumanoidfemale_1.nif"
                                         : "meshes/actors/character/character assets/decapitatedheadgorehumanoidmale_1.nif");
    a->sever = (u8)(k + 1);
    OSK_LOGI("actor: %08x beheaded: head loose at (%.0f %.0f %.0f), neck stump %s, head cap %s", (unsigned)a->ref_id, (double)m[3],
             (double)m[7], (double)m[11], sv->neck_m ? "drawn" : "not converted", sv->gore_m ? "drawn" : "not converted");
}
/* The severed head's world now: ball now * ball at the cut^-1 * the actor's world then (frame memory). */
static const f32 *sever_world(const Actor *a) {
    if (!a->sever) return NULL;
    struct Sever *sv = &G.sever[a->sever - 1];
    f32 t[12], *w = (f32 *)osk_frame_alloc(12 * sizeof(f32), 16);
    if (!w) return NULL;
    mat34_mul(sv->P, sv->P0inv, t);
    mat34_mul(t, sv->W0, w);
    return w;
}

/* issue #4: the clip the bleedout pose samples now (NULL none) and where in it. */
static const OskAnimClip *bleed_pose_clip(const AnimSet *S, const Actor *a, f32 *t, int *loop) {
    const int k = a->bl_st == BS_ENTER ? BL_ENTER : a->bl_st == BS_EXIT ? BL_EXIT : BL_IDLE;
    *loop = k == BL_IDLE;
    *t = a->bl_st == BS_NONE ? 0.f : a->bl_t;
    return S->bleed[k].ok ? &S->bleed[k].clip : NULL;
}
/* issue #4: bleedout (osk_actors_set_bleedout): goes down (enter clip, else a blend), stays down on the loop without
 * moving or fighting, gets up (exit clip, else a blend) once it ends. 1 = it holds the actor this frame. Nothing to do
 * (two compares) for an actor that is not and was not in bleedout. */
static int bleed_behave_(Actor *a, AnimSet *S, f32 dt);
static int bleed_behave(Actor *a, AnimSet *S, f32 dt) {
    static int trace = -1;
    if (trace < 0) trace = getenv("OSK_BLEED_TRACE") != NULL;
    if (!trace) return bleed_behave_(a, S, dt);
    const u8 st = a->bl_st;
    const int r = bleed_behave_(a, S, dt);
    if (st != a->bl_st)
        OSK_LOGI("actor: %08x bleedout state %u -> %u (w %.2f, clips bound %d %d %d)", (unsigned)a->ref_id, st, a->bl_st, (double)a->bl_w,
                 S->bleed[0].ok, S->bleed[1].ok, S->bleed[2].ok);
    return r;
}
static int bleed_behave_(Actor *a, AnimSet *S, f32 dt) {
    if (S->set_flags & OSK_ASET_DRAGON) return 0; /* dragons have no human bleedout clips; dragon_behave owns them */
    if (!a->bl_on && a->bl_st == BS_NONE) {
        if (a->bl_w > 0.f && (a->bl_w -= dt / BLEED_BLEND_S) < 0.f) a->bl_w = 0.f;
        return 0;
    }
    if (a->bl_st == BS_NONE) a->bl_st = bleed_none(S, BL_ENTER) ? BS_DOWN : BS_ENTER, a->bl_t = 0.f;
    FurnClip *cur = NULL;
    if (a->bl_st == BS_ENTER) {
        cur = bleed_clip(S, BL_ENTER);
        bleed_clip(S, BL_IDLE); /* read ahead */
        if (cur && (a->bl_t += dt) >= cur->clip.duration) a->bl_st = BS_DOWN, a->bl_t = 0.f, cur = bleed_clip(S, BL_IDLE);
        else if (!cur && bleed_none(S, BL_ENTER)) a->bl_st = BS_DOWN, a->bl_t = 0.f;
    } else if (a->bl_st == BS_DOWN) {
        cur = bleed_clip(S, BL_IDLE);
        a->bl_t += dt;
        if (cur && cur->clip.duration > 0.f && a->bl_t > cur->clip.duration) a->bl_t -= cur->clip.duration;
        if (!a->bl_on) {
            a->bl_t = 0.f;
            a->bl_st = bleed_none(S, BL_EXIT) ? BS_NONE : BS_EXIT;
            if (a->bl_st == BS_NONE) return 0; /* no getting-up clip: the pose blends back */
        } else {
            bleed_clip(S, BL_EXIT); /* read ahead */
        }
    }
    if (a->bl_st == BS_EXIT) {
        cur = bleed_clip(S, BL_EXIT);
        if (cur) a->bl_t += dt;
        if (cur ? a->bl_t >= cur->clip.duration : bleed_none(S, BL_EXIT)) { a->bl_st = BS_NONE, a->bl_t = 0.f, a->bl_w = 0.f; return 0; }
        if (cur) { /* stands at its end: out of the pose over the last moments */
            const f32 left = (cur->clip.duration - a->bl_t) / 0.25f;
            a->bl_w = left < 1.f ? (left > 0.f ? left : 0.f) : 1.f;
        }
    } else if (cur && (a->bl_w += dt / BLEED_BLEND_S) > 1.f) {
        a->bl_w = 1.f;
    }
    if (a->furn_state) furn_cancel(a);
    if (a->nav_ticket) { osk_nav_cancel(a->nav_ticket); a->nav_ticket = 0; }
    a->mode = MODE_IDLE;
    a->path_n = 0;
    a->speed = 0.f;
    a->walk_w = approach(a->walk_w, 0.f, dt * 6.f);
    a->run_w = approach(a->run_w, 0.f, dt * 6.f);
    a->turn_w = 0.f;
    return 1;
}

static int scene_face(const Actor *a, f32 *dh);
/* The clip his bound arms come from on his feet. Asked for while he still sits in the cart (his way down is known then), minutes
 * before: asked for only as he climbed down it came late when the card was slow, and a prisoner stood there with free hands
 * until it did. */
static void tied_step(Actor *a, AnimSet *S) {
    if (a->q_tied || (a->q_dir == 2 && cart_exit(a->q_idle_next)))
        a->tied_slot = (s8)qidle_get(S, osk_path_key("meshes/actors/character/animations/offsetboundstanding.hkx"));
}

static void mat_under(const f32 p[12], const f32 m[12], f32 out[12]);
/* Up from where it lies: onto the clip whose first frame lies most like it does, turned and moved so that it lies there. */
static void kd_rise(Actor *a, AnimSet *S, const OskCollisionWorld *col, int k) {
    f32 w[12], w2[12], moved[12];
    actor_world(a, w);
    const f32 *m = a->model[S->rag_n && S->rag_bone[0] >= 0 ? S->rag_bone[0] : 0];
    const f32 px = w[0] * m[3] + w[1] * m[7] + w[2] * m[11] + w[3], py = w[4] * m[3] + w[5] * m[7] + w[6] * m[11] + w[7];
    const int far = up_far_bone(S), up = m[9] >= 0.f;
    const struct UpPose *u = k >= 0 ? up_pose(S, k) : NULL;
    if (u) {
        if (far >= 0) {
            a->heading = wrap_pi(a->heading + atan2f(a->model[far][3] - m[3], a->model[far][7] - m[7]) - u->head);
        }
        actor_world(a, w2);
        a->pos[0] = px - (w2[0] * u->at[0] + w2[1] * u->at[1]);
        a->pos[1] = py - (w2[4] * u->at[0] + w2[5] * u->at[1]);
    }
    int ok = 0;
    const f32 gz = col ? ground_of(a, col, a->pos[0], a->pos[1], a->pos[2] + 24.f, &ok) : 0.f;
    if (ok && fabsf(gz - a->pos[2]) < 96.f) a->pos[2] = gz;
    actor_world(a, w2);
    mat_under(w2, w, moved);
    memset(&a->getup, 0, sizeof a->getup);
    a->getup.active = a->model_valid;
    a->getup.face_up = (u8)up;
    a->getup.duration = u ? UP_MATCH_S : 0.75f;
    a->getup.bones = S->skel.bone_count < OSK_RAGDOLL_BONES ? S->skel.bone_count : OSK_RAGDOLL_BONES;
    for (u32 i = 0; i < a->getup.bones; i++) mat34_mul(moved, a->model[i], a->getup.from[i]);
    rag_drop(a);
    a->rag = RAG_NONE;
    a->knocked_down = 0;
    a->hist_ok = 0;
    a->up_clip = u ? (u8)(k + 1) : 0;
    a->up_t = -UP_MATCH_S;
    memcpy(a->goal, a->pos, sizeof a->goal);
    osk_actors_dispatch_anim_event(a->ref_id, up ? "GetUpFromBack" : "GetUpFromFront");
}
/* Someone alive on the ground, or on the way up from it: does nothing else. */
static int kd_behave(Actor *a, const OskCollisionWorld *col, f32 dt) {
    AnimSet *S = &G.sets[a->set];
    if (!a->knocked_down && !a->up_clip) return 0;
    if (a->combat_dead) { a->knocked_down = a->up_clip = 0; return 0; }
    if (a->knocked_down) {
        const FurnClip *c[2] = {up_get(S, 0), up_get(S, 1)};
        a->kd_hold -= dt;
        /* (the living do not wait for the last stirring to end, as the dead do before they are laid to rest) */
        if (a->rag >= RAG_LANDED || (a->rag_slot && osk_ragdoll_creeps(&G.rags[a->rag_slot - 1]))) a->kd_delay -= dt;
        if (a->kd_hold <= 0.f && (a->kd_delay <= 0.f || a->kd_hold < -12.f)) { /* (one that never comes to rest) */
            const int waits = (!c[0] && !up_none(S, 0)) || (!c[1] && !up_none(S, 1));
            if (!waits || a->kd_hold < -15.f) {
                int best = -1;
                f32 most = -2.f;
                const f32 *m = a->model[S->rag_n && S->rag_bone[0] >= 0 ? S->rag_bone[0] : 0];
                for (int k = 0; k < 2; k++) {
                    const struct UpPose *u = c[k] ? up_pose(S, k) : NULL;
                    const f32 d = u ? u->up[0] * m[8] + u->up[1] * m[9] + u->up[2] * m[10] : -2.f;
                    if (u && d > most) most = d, best = k;
                }
                f32 wz;
                if (swims(S) && col && osk_collision_water_height(col, a->pos, &wz) && wz - swim_depth(a) > a->pos[2]) best = -1; /* it comes to in the water */
                kd_rise(a, S, col, best);
            }
        }
    } else {
        const OskAnimClip *c = &S->up[a->up_clip - 1].clip;
        if (!S->up[a->up_clip - 1].ok || a->up_t >= c->duration) {
            a->up_clip = 0;
            if (G.event_fn && a->dist < G.cfg.event_radius) G.event_fn(G.event_user, a->ref_id, "GetUpEnd", a->pos);
        } else {
            f32 d[3], yaw;
            const f32 s = sinf(a->heading) * a->scale, k = cosf(a->heading) * a->scale;
            osk_anim_root_motion(c, &S->skel, a->up_t, a->up_t < 0.f ? 0.f : dt, 0, d, &yaw);
            a->pos[0] += k * d[0] + s * d[1], a->pos[1] += k * d[1] - s * d[0];
            a->heading = wrap_pi(a->heading - yaw);
            a->up_t += dt;
        }
    }
    if (a->furn_state) furn_cancel(a);
    if (a->nav_ticket) { osk_nav_cancel(a->nav_ticket); a->nav_ticket = 0; }
    a->combat = 0, a->combat_t = 0.f, a->kb_t = 0.f;
    a->mode = MODE_IDLE;
    a->path_n = 0;
    a->speed = a->walk_w = a->run_w = a->turn_w = 0.f;
    return 1;
}

static Actor *find_actor(u32 ref);
static void clip_forget_step(void);
#include "actor/actor_beast.inc.h"
#include "actor/actor_ride.inc.h"
static void behave(Actor *a, const f32 player[3], const OskCollisionWorld *col, f32 dt) {
    if (a->beheaded && !a->sever_tried && a->model_valid && G.rag_data) sever_begin(a); /* the axe has fallen */
    if (a->combat_dead) a->bl_on = 0, a->bl_st = BS_NONE, a->bl_w = 0.f; /* issue #4 */
    a->gait_on = 0;
    if (kd_behave(a, col, dt)) return;
    if (a->combat_dead) {
        if (a->rag == RAG_NONE && col && dt > 0.f) rag_begin_ex(a, 0);
        if (a->rag == RAG_LANDED) {
            int gok = 0;
            const f32 gz = col ? ground_z(col, a->pos[0], a->pos[1], a->pos[2], &gok) : 0.f;
            OSK_LOGI("actor: %08x lies dead at (%.0f %.0f %.0f), %.1f above the ground (%d), after %.1f s", (unsigned)a->ref_id, (double)a->pos[0],
                     (double)a->pos[1], (double)a->pos[2], (double)(a->pos[2] - gz), gok, (double)G.rags[a->rag_slot - 1].t);
            if (getenv("OSK_RAG_TRACE") && col) { /* how deep the worst body is in the ground under it, and where the head lies */
                const OskRagdoll *r = &G.rags[a->rag_slot - 1];
                const AnimSet *S = &G.sets[a->set];
                f32 worst = -1e9f;
                for (u32 i = 0; i < r->n; i++)
                    for (u32 e = 0; e < r->b[i].balls; e++) {
                        const OskRagBody *b = &r->b[i];
                        const f32 *q = b->q, *v = b->ball[e];
                        const f32 t[3] = {2.f * (q[1] * v[2] - q[2] * v[1]), 2.f * (q[2] * v[0] - q[0] * v[2]), 2.f * (q[0] * v[1] - q[1] * v[0])};
                        const f32 c[3] = {v[0] + q[3] * t[0] + q[1] * t[2] - q[2] * t[1], v[1] + q[3] * t[1] + q[2] * t[0] - q[0] * t[2],
                                          v[2] + q[3] * t[2] + q[0] * t[1] - q[1] * t[0]};
                        const f32 px = b->x[0] + c[0], py = b->x[1] + c[1], pz = b->x[2] + c[2] - b->r;
                        int ok = 0;
                        const f32 g = ground_z(col, px, py, pz + 40.f, &ok);
                        if (ok && g - pz > worst) worst = g - pz;
                        if (ok && g - pz > 3.f) {
                            f32 tz = 0.f, tn[3];
                            const int ht = osk_collision_terrain_height(col, px, py, &tz, tn);
                            OSK_LOGI("actor:   body %u end %u at (%.0f %.0f %.1f) ground %.1f terrain %d %.1f", i, e, (double)px, (double)py,
                                     (double)pz, (double)g, ht, (double)tz);
                        }
                    }
                const int hb = S->head_bone >= 0 ? r->body_of[S->head_bone] : -1;
                OSK_LOGI("actor: %08x at rest: pelvis at (%.0f %.0f %.0f), deepest body point %.1f under the ground beneath it; head at (%.0f %.0f %.0f) "
                         "from the pelvis; %.1f us a frame (worst %u) over %u frames",
                         (unsigned)a->ref_id, (double)r->b[0].x[0], (double)r->b[0].x[1], (double)r->b[0].x[2], (double)worst, hb >= 0 ? (double)(r->b[hb].x[0] - r->b[0].x[0]) : 0.0,
                         hb >= 0 ? (double)(r->b[hb].x[1] - r->b[0].x[1]) : 0.0, hb >= 0 ? (double)(r->b[hb].x[2] - r->b[0].x[2]) : 0.0,
                         (double)r->st.us / (double)(r->st.steps ? r->st.steps : 1), r->st.us_max, r->st.steps);
            }
            rag_drop(a), a->rag = RAG_LIES;
        }
        if (a->rag) {
            a->combat = 2;
            a->combat_t += dt;
            a->walk_w = a->run_w = a->turn_w = a->speed = 0.f;
            return;
        }
    }
    const AnimSet *S = &G.sets[a->set];
    OskSimActor *sm = sim_of(a);
    if (S->set_flags & OSK_ASET_DRAGON && a->km_on && a->q_dir == 2 && !a->combat_dead) { /* its half of a finishing move */
        d_stop(a);
        a->d_clip_t += dt, a->d_clip_w = approach(a->d_clip_w, 0.f, dt * 4.f);
        d_state(a, DS_GROUND);
        for (int k = 0; k < 2; k++) a->lean[k] = approach(a->lean[k], 0.f, dt * 3.f);
    } else if (S->set_flags & OSK_ASET_DRAGON) { /* T-CHARS4 */
        /* issue #18: a dragon its package flies does that and nothing else, unless the package lets it fight and there is
         * someone to fight. One told to fight on (Alduin over Helgen, once he had noticed the player) got neither: not the
         * dragon's fight, and not its flight either but the one on foot further down, which left it hanging in the air in
         * the last pose of its take-off, turning on the spot, for as long as the fight lasted. */
        const int flown = a->q_dir == 1 && a->q_fly != 0 && !a->combat_dead;
        if (flown && !(a->q_fights && a->combat_reach > 0.f)) {
            if (a->dstate != DS_NONE) { d_stop(a); d_state(a, DS_NONE); a->fly_init = 0; }
            if (a->combat) a->combat = 0; /* no stagger in the air */
            fly_to_goal(a, S, dt);
            return;
        }
        if (flown) a->perched = 0;
        if ((a->combat_reach > 0.f || a->combat_dead || a->q_dir != 1 || a->dstate) && dragon_behave(a, S, player, col, dt)) {
            for (int k = 0; k < 2; k++) a->lean[k] = approach(a->lean[k], 0.f, dt * 3.f);
            return;
        }
    }
    if (a->q_dir >= 4 && !a->combat_dead) { ridden_step(a, dt); return; }
    sneak_step(a, &G.sets[a->set], dt);
    mcast_step(a, &G.sets[a->set], dt);
    torch_step(a, &G.sets[a->set], dt);
    if (!a->combat_dead && bleed_behave(a, &G.sets[a->set], dt)) return; /* issue #4: down in bleedout */
    if (!(a->q_once && a->qi_slot >= 0) && !(a->km_on && a->q_dir == 2 && !a->combat_dead) && combat_behave(a, col, dt))
        return; /* G1: death / stagger / attack / chase (not while a killmove's paired clip loads) */
    tied_step(a, &G.sets[a->set]);
    if (a->talking && !(riding_clip(a) && a->q_afoot)) { talk_behave(a, dt); return; } /* A1: dialogue: no package, face the listener */
    if (a->q_dir == 2) { /* T-QUEST2: riding (cart seat): placed, idle; the clocks below keep the idle pose moving */
        if (a->furn_state) furn_cancel(a);
        if (a->nav_ticket) { osk_nav_cancel(a->nav_ticket); a->nav_ticket = 0; }
        const f32 was[4] = {a->pos[0], a->pos[1], a->pos[2], a->heading};
        memcpy(a->pos, a->q_goal, sizeof a->pos);
        a->heading = a->q_heading;
        /* T-INTROVIS: the cart idle the script played (IdleCartPrisonerAIdle ...) seats the body on its bench from the
         * cart's origin; standing idle at the logical seat until the clip is loaded */
        int qi = qidle_get(&G.sets[a->set], a->q_idle);
        if (qi < 0 && a->qi_slot >= 0) qi = a->qi_slot; /* until the next one is loaded */
        else if (a->q_idle_next) qidle_get(&G.sets[a->set], a->q_idle_next);
        if (qi < 0 && steps_in(a)) { memcpy(a->pos, was, sizeof a->pos); a->heading = was[3]; }
        if (qi >= 0) {
            if (qi != a->qi_slot) a->qi_t = 0.f;
            /* body centre for culling; the male set may not hold the clip yet (a female rider): retried until it does */
            if ((qi != a->qi_slot || (a->qi_body[0] == 0.f && a->qi_body[1] == 0.f)) &&
                (!S->furn || !osk_actors_idle_bone(a->q_idle, "NPC Pelvis [Pelv]", a->qi_body))) /* (people's clips: it reads them on the male set) */
                memset(a->qi_body, 0, sizeof a->qi_body);
            memcpy(a->pos, a->q_anchor, sizeof a->pos);
            a->heading = a->q_anchor_rot[2];
            const int off = cart_exit(G.sets[a->set].qidle[qi].key);
            const int old = a->q_once && G.sets[a->set].qidle[qi].key != a->q_idle; /* (on from where that one was) */
            const f32 want_t = (a->q_once && !old) || (off && a->q_t > 0.f) ? a->q_t : a->qi_t + dt;
            a->qi_t = osk_anim_time(&G.sets[a->set].qidle[qi].clip, want_t, a->q_once ? a->q_loop && !old : !off);
            if (steps_in(a)) {
                if (a->qi_slot < 0) { /* from where he stands */
                    const f32 dx = was[0] - a->q_anchor[0], dy = was[1] - a->q_anchor[1], dz = was[2] - a->q_anchor[2];
                    const int near = dx * dx + dy * dy < 160.f * 160.f && fabsf(dz) < 64.f;
                    a->q_ease[0] = dx, a->q_ease[1] = dy, a->q_ease[2] = dz, a->q_ease[3] = wrap_pi(was[3] - a->q_anchor_rot[2]);
                    a->q_ease_t = near ? a->q_ease_s : 0.f;
                }
                if (a->q_ease_t > 0.f) {
                    a->q_ease_t -= dt;
                    f32 w = a->q_ease_t > 0.f ? a->q_ease_t / a->q_ease_s : 0.f;
                    w = w * w * (3.f - 2.f * w);
                    for (int k = 0; k < 3; k++) a->pos[k] += a->q_ease[k] * w;
                    a->heading = wrap_pi(a->q_anchor_rot[2] + a->q_ease[3] * w);
                }
            }
            if (off) {
                /* Reuse the worker-computed COM bone position when valid (saves ~1.5 ms Core 0 skeleton re-eval per
                 * frame during Helgen cart exit and prevents clip-mismatch body jumps). */
                if (a->model_valid && qi == a->qi_slot && S->com_bone >= 0) {
                    const f32 *cm = a->model[S->com_bone];
                    a->qi_body[0] = cm[3], a->qi_body[1] = cm[7], a->qi_body[2] = cm[11];
                } else {
                    f32 m[12];
                    if (osk_actors_idle_bone_at(G.sets[a->set].qidle[qi].key, "NPC Pelvis [Pelv]", a->qi_t, m, NULL))
                        a->qi_body[0] = m[3], a->qi_body[1] = m[7], a->qi_body[2] = m[11];
                }
            }
        }
        if (qi != a->qi_slot && getenv("OSK_ACTOR_QTRACE"))
            OSK_LOGI("actor: ride %08x frame %u qi %d -> %d clip %016llx", (unsigned)a->ref_id, (unsigned)G.frame, a->qi_slot, qi, (unsigned long long)a->q_idle);
        a->qi_slot = (s8)qi;
        if ((G.frame % 300u) == 7 && getenv("OSK_ACTOR_QTRACE")) { /* T-QUEST2 debug: seat vs ground */
            int gok = 0;
            f32 gz = ground_any(col, a->pos[0], a->pos[1], a->pos[2] + 200.f, &gok);
            OSK_LOGI("actor: ride %08x seat (%.0f %.0f %.0f) ground %.0f (%d) visible %d clip %016llx qi %d body (%.0f %.0f %.0f)",
                     (unsigned)a->ref_id, (double)a->pos[0], (double)a->pos[1], (double)a->pos[2], (double)gz, gok, a->visible,
                     (unsigned long long)a->q_idle, (int)qi, (double)a->qi_body[0], (double)a->qi_body[1], (double)a->qi_body[2]);
        }
        a->mode = MODE_IDLE;
        a->timer = 1.f;
        a->path_n = 0;
        a->path_wait = 0;
        a->on_terrain = 0;
        a->hidden_t = a->blocked_t = 0.f;
        a->walk_w = a->run_w = a->turn_w = a->speed = 0.f;
        a->t_idle = osk_anim_time(&S->clip[CLIP_IDLE], a->t_idle + dt, 1);
        return; /* riding / scripted quest idle: never fall through into navmesh travel */
    }
    if (a->q_dir == 3) {
        /* Tethered cart horse: silky 60 Hz continuous tracking of logical horse XY & smoothed road heading so the horse
         * stays centered between the wooden shafts with zero stepping, zero corner snapping, and clean stop on freeze. */
        if (a->furn_state) furn_cancel(a);
        if (a->nav_ticket) { osk_nav_cancel(a->nav_ticket); a->nav_ticket = 0; }
        const f32 dx = a->q_goal[0] - a->pos[0], dy = a->q_goal[1] - a->pos[1];
        const f32 dist = sqrtf(dx * dx + dy * dy);
        f32 inst_v = 0.f;
        if (dist > 250.f) {
            /* Initial tether warp / teleport: snap once immediately. */
            a->pos[0] = a->q_goal[0];
            a->pos[1] = a->q_goal[1];
            a->heading = a->q_heading;
        } else if (!a->q_still || dist > 2.f) {
            const f32 k = dt * 10.0f < 1.f ? dt * 10.0f : 1.f;
            const f32 mx = dx * k, my = dy * k;
            a->pos[0] += mx;
            a->pos[1] += my;
            if (!a->q_still && dt > 1e-4f) inst_v = sqrtf(mx * mx + my * my) / dt;
            const f32 dh = wrap_pi(a->q_heading - a->heading);
            f32 turn = dh * (dt * 4.0f < 1.f ? dt * 4.0f : 1.f);
            const f32 max_turn = 1.4f * dt;
            if (turn > max_turn) turn = max_turn;
            else if (turn < -max_turn) turn = -max_turn;
            a->heading = wrap_pi(a->heading + turn);
        }
        {
            int gok = 0;
            const f32 base_z = a->pos[2] > a->q_goal[2] ? a->pos[2] : a->q_goal[2];
            const f32 probe_z = base_z + 128.f;
            const f32 gz = ground_any(col, a->pos[0], a->pos[1], probe_z, &gok);
            if (gok) {
                if (dist > 250.f || fabsf(gz - a->pos[2]) > 96.f) a->pos[2] = gz;
                else {
                    const f32 dz = gz - a->pos[2];
                    const f32 max_dz = 240.f * dt;
                    a->pos[2] += dz > max_dz ? max_dz : dz < -max_dz ? -max_dz : dz;
                }
            } else if (dist > 250.f) {
                a->pos[2] = a->q_goal[2];
            }
        }
        a->speed += (inst_v - a->speed) * (dt * 6.0f < 1.f ? dt * 6.0f : 1.f);
        if (a->q_still && a->speed < 2.f) a->speed = 0.f;
        const f32 ws = S->walk_speed > 1.f ? S->walk_speed * a->scale : 90.f;
        const f32 rs = S->run_speed > ws + 1.f ? S->run_speed * a->scale : ws * 2.5f;
        const f32 want_w = (!a->q_still && a->speed > 4.f) ? (a->speed >= ws ? 1.f : a->speed / ws) : 0.f;
        const f32 want_r = (!a->q_still && a->speed > ws) ? ((a->speed - ws) / (rs - ws)) : 0.f;
        a->walk_w = approach(a->walk_w, want_w > 1.f ? 1.f : want_w, dt * 5.f);
        if (a->walk_w < 0.01f && want_w == 0.f) a->walk_w = 0.f;
        a->run_w = approach(a->run_w, want_r > 1.f ? 1.f : want_r, dt * 3.f);
        if (a->run_w < 0.01f && want_r == 0.f) a->run_w = 0.f;
        a->turn_w = 0.f;
        a->t_idle = osk_anim_time(&S->clip[CLIP_IDLE], a->t_idle + dt, 1);
        if (S->have[CLIP_WALK] && a->walk_w > 0.f) {
            const OskAnimClip *wc = &S->clip[CLIP_WALK], *rc = S->have[CLIP_RUN] ? &S->clip[CLIP_RUN] : wc;
            const f32 rw = S->have[CLIP_RUN] ? a->run_w : 0.f;
            const f32 cycle = wc->duration + (rc->duration - wc->duration) * rw;
            if (cycle > 0.f) {
                a->phase += dt / cycle;
                a->phase -= floorf(a->phase);
                a->t_walk = a->phase * wc->duration;
            }
        }
        a->mode = a->walk_w > 0.05f ? MODE_TRAVEL : MODE_IDLE;
        a->path_n = 0;
        a->path_wait = 0;
        a->on_terrain = 1;
        a->hidden_t = a->blocked_t = 0.f;
        return;
    }
    if (a->q_dir == 1 && S->flying) { /* T-INTROVIS: a dragon follows its quest position through the air */
        fly_to_goal(a, S, dt);
        return;
    }
    /* T-QUEST: a quest package directs this actor: walk there (navmesh path), then stay around it */
    if (a->q_dir && !(s_tested.ref == a->ref_id && G.frame - s_tested.frame < 3u)) {
        f32 gx = a->q_goal[0] - a->pos[0], gy = a->q_goal[1] - a->pos[1];
        f32 rx = a->q_goal[0] - a->q_req[0], ry = a->q_goal[1] - a->q_req[1];
        /* T-QUEST2: hysteresis over the travel arrival tolerance (12 exact / 48 non-exact): keep a 24 / 64 floor so
         * tiny package radii don't stop-start jitter, while matching quest_ai.c's walker_step arrival tolerance
         * (max(radius, 64)) for larger radii like 105..150 (MQ101 Hadvar/Ralof Keep courtyard packages). */
        const f32 crowd = a->q_exact && a->sep_touch > 0.f ? 62.f : 0.f; /* someone stands where he should: beside him will do */
        f32 stay = a->q_exact ? (a->q_radius > 24.f ? a->q_radius : 24.f) : (a->q_radius > 64.f ? a->q_radius : 64.f);
        if (stay < crowd) stay = crowd;
        if (a->q_halt && stay < 160.f) stay = 160.f; /* (a runner needs some 100 units to stop) */
        int far = gx * gx + gy * gy > stay * stay;
        /* On another floor right over or under it he is not there yet (the bride on the balcony over her chair, DB05): what
         * counts is the floor at the goal, a marker may hang in the air. */
        int level = 1;
        const f32 over = a->q_may && G.loc.cell && stay > 256.f ? stay : 256.f; /* (about a place indoors, as far as it goes: quest_ai.c's storey_off) */
        if (fabsf(a->q_goal[2] - a->pos[2]) > 160.f && gx * gx + gy * gy < over * over) {
            if (memcmp(a->q_floor_of, a->q_goal, sizeof a->q_floor_of) || !a->q_floor_at || G.frame - a->q_floor_at > 30u) {
                a->q_floor = ground_any(col, a->q_goal[0], a->q_goal[1], a->q_goal[2] + 32.f, &a->q_floor_ok);
                memcpy(a->q_floor_of, a->q_goal, sizeof a->q_floor_of), a->q_floor_at = G.frame | !G.frame;
            }
            level = !a->q_floor_ok || fabsf(a->q_floor - a->pos[2]) <= 160.f;
            if (!level) far = 1;
        }
        int moved = rx * rx + ry * ry > 128.f * 128.f; /* following a moving goal: re-plan every 128 units */
        /* Turning in place before walking (MODE_TURN -> MODE_TRAVEL) is part of the walk, not a failed start. */
        const int traveling = a->mode == MODE_TRAVEL || (a->mode == MODE_TURN && a->after_turn == MODE_TRAVEL);
        if (moved) a->q_halt = 0;
        /* The chair his package names (High Hrothgar's council, MQ302: all of them stood beside theirs). From where he can be
         * expected to step into it, and he keeps it until the package has him elsewhere. */
        a->q_seat_t -= dt;
        const int in_seat = a->furn_state != FS_NONE && (a->q_seat ? a->furn_ref == a->q_seat : a->q_rests != 0);
        if (in_seat) far = 0;
        else if (a->q_seat && level && a->furn_state == FS_NONE && a->q_seat_t <= 0.f && gx * gx + gy * gy < 160.f * 160.f && !a->combat && a->bl_w <= 0.f) {
            a->q_seat_t = 1.5f;
            if (furn_pick(a, a->q_goal, 96.f, ~0u, a->q_seat, col)) far = 0;
        } else if (a->q_rests && !far && level && a->furn_state == FS_NONE && a->q_seat_t <= 0.f && !a->combat && a->bl_w <= 0.f && !a->talking) {
            /* none named: any that is free, near the place his package says, else indoors in the whole place, as the schedule's
             * own packages do */
            const u8 proc = a->q_rests == OSK_ACTOR_REST_SLEEP ? OSK_PROC_SLEEP : a->q_rests == OSK_ACTOR_REST_SIT ? OSK_PROC_SIT : OSK_PROC_EAT;
            a->q_seat_t = 3.f;
            if (furn_pick(a, a->q_goal, a->q_radius + 128.f, furn_kinds_for(proc), 0, col) ||
                (G.loc.cell && furn_pick(a, a->pos, 1e5f, furn_kinds_for(proc), 0, col))) far = 0;
        } else if (!a->q_seat && !a->q_rests && a->q_sat && a->furn_state >= FS_ENTER && a->furn_state < FS_EXIT) furn_start_exit(a), a->q_sat = 0;
        if (in_seat && a->furn_state >= FS_ENTER) a->q_sat = 1;
        /* at a chair or a piece of work of the place he is about: he is done there first, then he strolls on */
        if (a->q_may && a->furn_state != FS_NONE && a->furn_state != FS_EXIT && gx * gx + gy * gy < 1024.f * 1024.f) far = 0;
        if (!far) a->q_tries = 0;
        if (!far && a->q_may && level && a->furn_state == FS_NONE && !traveling && (fabsf(a->home[2] - a->q_goal[2]) > 100.f || hypotf(a->home[0] - a->q_goal[0], a->home[1] - a->q_goal[1]) > a->home_radius)) {
            /* there already, but his schedule gave him a place elsewhere or on another storey as he was loaded: about this one from now on */
            memcpy(a->home, a->q_goal, sizeof a->home);
            a->home_radius = a->q_radius < 256.f ? a->q_radius : 256.f;
        }
        if (far && moved) a->q_tries = 0;
        if (far && a->q_tries >= 2 && !moved && !traveling && a->furn_state == FS_NONE) {
            /* T-QUEST2: the goal was temporarily unreachable on foot. Retry every 2.5 s so a cleared doorway/crowd
             * never leaves an escort or scene actor frozen forever, and snap unseen when out of view. */
            if (a->hidden_t > (hypotf(player[0] - a->pos[0], player[1] - a->pos[1]) > 1000.f ? 1.f : 8.f) && gx * gx + gy * gy < 1500.f * 1500.f) {
                int ok = 0;
                f32 gz = ground_any(col, a->q_goal[0], a->q_goal[1], a->q_goal[2], &ok);
                a->pos[0] = a->q_goal[0];
                a->pos[1] = a->q_goal[1];
                a->pos[2] = ok ? gz : a->q_goal[2];
                a->q_tries = 0;
                a->q_retry_t = 0.f;
                G.stats.snaps_hidden++;
            } else if ((a->q_retry_t += dt) >= 2.5f) {
                a->q_retry_t = 0.f;
                a->q_tries = 0;
            }
        } else if (!far && moved && traveling && !a->q_exact && a->furn_state == FS_NONE) {
            /* He is to stay here after all (an escort who waits). He used to go on to the old goal until he was well past
             * this place, then turned round and came back to it. */
            if (a->nav_ticket) { osk_nav_cancel(a->nav_ticket); a->nav_ticket = 0; }
            a->path_n = a->path_i = a->path_wait = 0;
            memcpy(a->q_req, a->q_goal, sizeof a->q_req);
            a->q_halt = 1;
            a->mode = MODE_IDLE;
            a->travel = TRAVEL_NONE;
            a->timer = 1.f;
        } else
        if ((far || (moved && traveling && a->q_exact)) && (a->furn_state == FS_NONE || a->furn_state == FS_GOTO) && (!traveling || moved)) {
            if (a->furn_state) furn_cancel(a);
            if (a->q_tries < 255) a->q_tries++;
            memcpy(a->home, a->q_goal, sizeof a->home);
            memcpy(a->q_req, a->q_goal, sizeof a->q_req);
            a->home_radius = a->q_radius < 256.f ? a->q_radius : 256.f;
            a->travel = TRAVEL_HOME;
            a->mode = MODE_TRAVEL;
            a->speed_class = a->q_speed;
            a->hidden_t = a->blocked_t = 0.f;
            move_to(a, a->q_goal[0], a->q_goal[1], a->q_goal[2]);
            G.stats.quest_directed++;
            static int s_qtrace = -1;
            if (s_qtrace < 0) s_qtrace = getenv("OSK_ACTOR_QTRACE") != NULL;
            if (s_qtrace && (G.stats.quest_directed % 200u) == 1)
                OSK_LOGI("actor: quest walk %u %08x from (%.0f %.0f %.0f) to (%.0f %.0f %.0f) r %.0f mode %d moved %d", G.stats.quest_directed,
                         (unsigned)a->ref_id, (double)a->pos[0], (double)a->pos[1], (double)a->pos[2], (double)a->q_goal[0],
                         (double)a->q_goal[1], (double)a->q_goal[2], (double)a->q_radius, (int)a->mode, moved);
        } else if (far && a->furn_state >= FS_ENTER && a->furn_state != FS_EXIT) {
            furn_start_exit(a); /* stand up and go */
        }
    } else
    /* schedule: re-pick the package every 2 s */
    if (sm && (a->sched_t -= dt) <= 0.f) {
        a->sched_t = 2.f;
        int e = osk_sched_pick_ref(&G.sched, sm->row, G.hour, G.dow, sched_allow(), a->ref_id);
        if (e >= 0 && e != a->entry) {
            if (G.jumped && G.frame - G.jumped < 4u) a->fresh_t = FRESH_S, a->fresh_tried = a->fresh_wait = 0, a->fresh_stood = a->q_moved, a->fresh_way = 0;
            if (a->fresh_t > 0.f && a->furn_state) furn_cancel(a);
            apply_entry(a, e);
        }
        if (a->entry >= 0) sm->entry = a->entry;
    }
    {
        static int s_wtrace = -1;
        if (s_wtrace < 0) s_wtrace = getenv("OSK_WALK_TRACE") != NULL;
        if (s_wtrace && a->q_dir && (G.frame % 20u) == 0) {
            static const char *t; static u32 tr; if (!t) { t = getenv("OSK_TRACE_REF"); tr = t ? (u32)strtoul(t, 0, 16) : 0; }
            if (a->ref_id == tr) OSK_LOGI("walk %08x speed %.0f (run %.2f class %d q %d) mode %d at (%.0f %.0f %.0f) target (%.0f %.0f) goal (%.0f %.0f %.0f) q_goal (%.0f %.0f %.0f) r %.0f tries %d path %u/%u wait %d w %.2f blocked %.1f furn %d hidden %.1f head %.2f want %.2f turn %.2f after %d", (unsigned)a->ref_id, (double)a->speed, (double)a->run_w, a->speed_class, a->q_speed, a->mode,
                (double)a->pos[0], (double)a->pos[1], (double)a->pos[2], (double)a->target[0], (double)a->target[1], (double)a->goal[0], (double)a->goal[1], (double)a->goal[2],
                (double)a->q_goal[0], (double)a->q_goal[1], (double)a->q_goal[2], (double)a->q_radius, a->q_tries, a->path_i, a->path_n, a->path_wait, (double)a->walk_w, (double)a->blocked_t, a->furn_state, (double)a->hidden_t, (double)a->heading, (double)atan2f(a->target[0]-a->pos[0],a->target[1]-a->pos[1]), (double)a->turn_v, a->after_turn);
        }
    }
    a->hidden_t = a->visible ? 0.f : a->hidden_t + dt;
    if (a->furn_state >= FS_ALIGN) { /* F5: sitting / sleeping / working: the furniture clips drive the pose */
        furn_update(a, dt);
        a->walk_w = 0.f;
        a->speed = 0.f;
        a->run_w = approach(a->run_w, 0.f, dt * 4.f);
        a->turn_w = approach(a->turn_w, 0.f, dt * 6.f);
        a->t_idle = osk_anim_time(&S->clip[CLIP_IDLE], a->t_idle + dt, 1);
        return;
    }
    f32 px = player[0] - a->pos[0], py = player[1] - a->pos[1];
    f32 pd = sqrtf(px * px + py * py);
    f32 want_w = 0.f, want_run = 0.f, want_turn = 0.f;
    const f32 heading0 = a->heading;
    int can_walk = S->have[CLIP_WALK] && ((a->on_terrain && col) || (G.nav_ok && osk_nav_locate(a->pos, NULL)));
    if (G.curtain && G.loc.cell && a->q_dir == 1 && !a->q_exact && a->mode == MODE_TRAVEL && !(G.sets[a->set].set_flags & (OSK_ASET_FLOAT | OSK_ASET_SWIM | OSK_ASET_DRAGON)) && !osk_nav_stands(a->pos) && osk_nav_locate(a->goal, NULL)) {
        /* sent somewhere by a quest, he got so far on the straight line before the player came: out of the wall */
        f32 at[3];
        if (solid_here(a->pos[0], a->pos[1]) && osk_nav_footing(a->pos, 700.f, bears, (void *)(uintptr_t)col, at)) {
            memcpy(a->pos, at, sizeof at);
            move_to(a, a->goal[0], a->goal[1], a->goal[2]);
            can_walk = S->have[CLIP_WALK];
        }
    }
    if (a->fresh_t > 0.f && !(a->fresh_way && G.curtain)) a->fresh_t -= can_walk ? dt : 0.25f * dt; /* (its navmesh may still be on its way) */
    switch (a->mode) {
    case MODE_IDLE:
        if (a->q_dir == 1 && a->q_faces && a->walk_w < 0.1f && fabsf(a->q_goal[0] - a->pos[0]) + fabsf(a->q_goal[1] - a->pos[1]) < 128.f)
            want_turn = turn_by(a, wrap_pi(a->q_heading - a->heading), S->turn_rate, dt);
        else if (!a->q_dir && a->round && a->round != ROUND_NONE && a->walk_w < 0.1f && a->timer > 0.5f) want_turn = turn_by(a, wrap_pi(a->round_h - a->heading), S->turn_rate, dt);
        a->timer -= dt;
        if (a->timer <= 0.f) {
            if (!can_walk || a->home_radius <= 0.f || (a->q_dir && a->q_still)) { a->timer = a->fresh_t > 0.f && !can_walk ? 0.25f : 5.f; break; }
            if (!a->q_dir && a->fresh_t <= 0.f && walk_round(a, col)) break;
            { /* F5: furniture: sleep / sit / eat packages always look for it, sandboxing actors half of the time */
                /* an animal has no packages here: what is put down near it is for it. The bear's says nothing but to lie there */
                const int beast = S->beast_use >= 0, marker = S->beast_use == FU_BEAR_LIES;
                u32 mask = beast ? 1u << OSK_FURN_OTHER : furn_kinds_for(a->proc) & (a->proc == OSK_PROC_SANDBOX ? furn_may(a->may) : ~0u);
                const int about = !beast && a->proc == OSK_PROC_SANDBOX;
                int need = marker || (!beast && !about && a->proc != OSK_PROC_IDLE_MARKER);
                int want = mask && (!beast || need || rng_f(&a->rng) < 0.6f);
                /* sleep / sit / eat inside: any free bed / seat of the cell (package locations "in cell" resolve to the
                 * entrance door's marker, often far from the beds) */
                f32 r = need && G.loc.cell && !marker ? 1e5f : a->home_radius + 128.f;
                if (a->fresh_t > 0.f && !a->q_dir && !a->fresh_way) { /* he sits, works, sleeps already; else he stands somewhere about, as he has for a while */
                    if (!a->fresh_tried) a->fresh_tried = mask && (need || want || a->fresh_stood) ? 2 : 1;
                    if (a->visible && a->fresh_t < FRESH_S - 1.f) a->fresh_t = 0.f; /* (seen: from now on he walks) */
                    else if (a->fresh_tried & 2 && furn_pick(a, a->fresh_stood || (need && G.loc.cell && !marker) ? a->pos : a->home, a->fresh_stood ? 96.f : r, mask, 0, col)) break;
                    else if (!(a->fresh_tried & 4) && !a->fresh_stood && a->proc == OSK_PROC_SANDBOX && pick_wander(a, col)) {
                        a->fresh_tried |= 4;
                        if (a->nav_ticket) osk_nav_cancel(a->nav_ticket), a->nav_ticket = 0;
                        a->path_n = a->path_i = a->path_wait = 0;
                        memcpy(a->pos, a->goal, sizeof a->pos);
                        a->heading = wrap_pi(6.2831853f * rng_f(&a->rng));
                    }
                    a->fresh_tried &= (u8)~8u;
                    if (a->fresh_tried & 2 && G.furn_waits && a->fresh_wait < (a->visible ? 10u : 40u)) a->fresh_wait++, a->fresh_tried |= 8, a->fresh_t += 0.25f;
                    a->timer = a->fresh_t > 0.3f ? 0.25f : need && mask ? 1.f + 4.f * rng_f(&a->rng) : 2.f + 25.f * rng_f(&a->rng); /* (its clips are on their way; and not all of them set off at once) */
                    break;
                }
                if (want && furn_pick(a, need && G.loc.cell && !marker ? a->pos : a->home, r, mask, 0, col)) break;
                if (marker) { a->timer = 1.f; if (G.furn_waits || a->furn_state) break; }
                if (want && about && G.furn_waits && a->sb_wait < 40u) { a->sb_wait++, a->timer = 0.25f; break; } /* (its clips are on their way) */
                a->sb_wait = 0;
            }
            if (a->proc == OSK_PROC_SANDBOX && !(a->may & OSK_AMAY_WANDER)) { a->sb_last = 0, a->timer = 4.f + 8.f * rng_f(&a->rng); break; } /* (then at the same thing again) */
            if (!pick_wander(a, col)) { a->timer = 0.5f + rng_f(&a->rng); break; } /* blocked or steep: retry soon */
            if (S->beast_use < 0) sandbox_did(a, SB_WANDER, 0);
            a->mode = MODE_WALK;
        }
        break;
    case MODE_TRAVEL:
        if (a->travel == TRAVEL_VANISH) { /* no door route: disappear once nobody looks */
            if ((a->fresh_t > 0.f && !a->fresh_stood && !a->fresh_way) || a->hidden_t > (pd > SNAP_FAR ? 0.5f : 8.f)) { /* (not behind the back of somebody who only turned round) */
                if (held_here(a)) break;
                OskSchedLoc vl;
                f32 vp[3];
                if (osk_sched_entry_dest(&G.sched, sm->row, (u32)a->entry, a->ref_id, &vl, vp)) {
                    actor_leave(a, vl, vp, a->heading, 0);
                    return;
                }
                a->travel = TRAVEL_NONE;
                a->mode = MODE_IDLE;
            }
            break;
        }
        /* fallthrough */
    case MODE_WALK: {
        /* Where a script put him the ground is still to come: he waits for it, and then walks. (Delphine, at the start of MQ201, had gone
         * through her door before the player had arrived, her word unsaid.) */
        if (a->q_moved && !a->q_dir && !can_walk && a->fresh_t > 0.f) break;
        if (a->fresh_way && !a->q_dir && a->fresh_t > 0.f && !way_on(a, col)) break;
        path_poll(a);
        if (a->mode == MODE_IDLE) break;
        f32 dx = a->target[0] - a->pos[0], dy = a->target[1] - a->pos[1];
        f32 d = sqrtf(dx * dx + dy * dy);
        int travel = a->mode == MODE_TRAVEL;
        int last = a->path_i + 1 >= a->path_n;   /* heading for the goal itself (or no path) */
        f32 arrive = !last ? 40.f : travel ? (a->travel == TRAVEL_DOOR ? 80.f : a->q_dir && a->q_exact ? 12.f : 48.f) : a->furn_state == FS_GOTO ? 16.f : 24.f;
        if (last && a->sep_touch > 0.f && a->furn_state == FS_NONE && arrive < 56.f && a->travel != TRAVEL_DOOR)
            arrive = 56.f; /* someone is in the way of the last step */
        /* A travelling actor nobody sees skips the walk; from far off to far off only: who turned round for a second found his horse
         * gone, or somebody else in the chair before him (issue #175) */
        const f32 *to = a->furn_state == FS_GOTO ? a->furn_pos : a->goal;
        const int far_off = a->hidden_t > 2.f && pd > SNAP_FAR && hypotf(to[0] - player[0], to[1] - player[1]) > SNAP_FAR;
        int snap = (travel || a->furn_state == FS_GOTO) &&
                   (a->q_dir ? far_off && a->dist > 4000.f && d > 64.f /* (a quest actor is expected on the way) */
                             : far_off || (a->fresh_t > 0.f && !a->fresh_stood && !a->fresh_way && travel) || !can_walk);
        if (!snap && d < arrive && path_next(a)) break; /* next waypoint */
        if (a->path_wait && !snap) { /* path not ready: wait instead of drifting off-navmesh toward a->goal */
            if ((a->path_t += dt) > 2.f) { osk_nav_cancel(a->nav_ticket); a->nav_ticket = 0; a->path_wait = 0; G.stats.nav_failed++; }
            else break;
        }
        else if (d < arrive || snap) {
            if (a->furn_state == FS_GOTO) { /* F5: at the enter pose (or skipped there out of view) */
                if (snap) furn_there(a);
                else {
                    a->furn_state = FS_ALIGN;
                }
                a->walk_w = 0.f;
                a->path_n = 0;
                break;
            }
            if (travel && a->travel == TRAVEL_DOOR) {
                if (held_here(a)) break;
                actor_leave(a, a->door_next, a->door_exit, a->door_heading, 1);
                return;
            }
            if (snap) {
                if (a->visible) G.stats.snaps_visible++;
                else G.stats.snaps_hidden++;
                a->pos[0] = a->goal[0];
                a->pos[1] = a->goal[1];
                int ok = 0;
                f32 gz = ground_any(col, a->pos[0], a->pos[1], a->goal[2], &ok);
                a->pos[2] = ok ? gz : a->home[2];
            }
            a->path_n = 0;
            a->mode = MODE_IDLE;
            a->travel = TRAVEL_NONE;
            a->timer = a->fresh_t > 0.f || (a->round && a->round != ROUND_NONE && !a->q_dir) ? 0.f : 3.f + 6.f * rng_f(&a->rng);
            break;
        }
        if (!can_walk) { a->mode = MODE_IDLE; a->timer = 2.f; break; }
        if (G.curtain) break; /* nobody gets anywhere while the player loads (who came in before him was through the hall and up the stairs, #263) */
        { /* F5 local avoidance: steer away from other actors (and player in narrow passages) close ahead */
            f32 ax = 0.f, ay = 0.f;
            const OskBodyShape *me = body_of(a);
            for (u32 j = 0; j < G.cfg.max_actors; j++) {
                const Actor *o = &G.actors[j];
                if (o == a || !o->active) continue;
                f32 ox = a->pos[0] - o->pos[0], oy = a->pos[1] - o->pos[1], od2 = ox * ox + oy * oy;
                const OskBodyShape *ob = body_of(o);
                const f32 near = 46.f + (me->radius + 0.5f * me->half_len) * a->scale + (ob->radius + 0.5f * ob->half_len) * o->scale; /* people: 90 */
                if (od2 > near * near || od2 < 1.f || fabsf(o->pos[2] - a->pos[2]) > 100.f) continue;
                if (ox * dx + oy * dy > 0.f) continue; /* behind us */
                f32 w = (near * near - od2) / (near * near * sqrtf(od2));
                ax += ox * w;
                ay += oy * w;
            }
            /* Gentle sidestep around the player on narrow stairs/doorways (Helgen Tower/Keep) without aborting quest walk */
            if (travel && a->q_dir && pd > 1.f && pd < 72.f && fabsf(player[2] - a->pos[2]) < 96.f) {
                f32 pox = a->pos[0] - player[0], poy = a->pos[1] - player[1];
                if (pox * dx + poy * dy <= 0.f) {
                    f32 pw = (72.f - pd) / (72.f * pd);
                    ax += pox * pw * 0.7f;
                    ay += poy * pw * 0.7f;
                }
            }
            const f32 accept_d = a->q_radius > 56.f ? a->q_radius : 56.f;
            if ((ax != 0.f || ay != 0.f) && travel && a->q_dir && d < accept_d && last && !a->q_exact) {
                a->path_n = 0;
                a->mode = MODE_IDLE;
                a->travel = TRAVEL_NONE;
                a->q_tries = 2;
                a->timer = 2.f;
                break;
            }
            if (ax != 0.f || ay != 0.f) { dx = dx / (d + 1e-3f) + ax * 0.8f; dy = dy / (d + 1e-3f) + ay * 0.8f; }
        }
        f32 dh = wrap_pi(atan2f(dx, dy) - a->heading);
        if (fabsf(dh) > 1.0f && a->walk_w < 0.2f && (S->have[CLIP_TURN_L] || S->have[CLIP_TURN_R])) {
            a->after_turn = a->mode; /* turn in place before stepping off */
            a->mode = MODE_TURN;
            break;
        }
        want_turn = turn_by(a, dh, TURN_RATE, dt) * (a->walk_w < 0.4f);
        want_w = 1.f - (fabsf(dh) - 0.5f); /* round a tight corner slowly */
        want_w = want_w > 1.f ? 1.f : want_w < 0.f ? 0.f : want_w;
        if (travel && S->have[CLIP_RUN]) { /* package speed: 0 walk, 1 jog, 2 run, 3 fast walk; however long the way is (they used to jog on every long one, back to work from a talk) */
            static const f32 kRun[4] = {0.f, 0.45f, 1.f, 0.2f};
            if (a->q_dir) a->speed_class = a->q_speed;
            want_run = kRun[a->speed_class & 3];
        }
        break;
    }
    case MODE_TURN: {
        f32 dx = a->target[0] - a->pos[0], dy = a->target[1] - a->pos[1];
        f32 dh = wrap_pi(atan2f(dx, dy) - a->heading);
        want_turn = turn_by(a, dh, S->turn_rate, dt);
        if (fabsf(dh) < 0.3f) a->mode = a->after_turn ? a->after_turn : MODE_WALK;
        break;
    }
    case MODE_FACE: {
        f32 dh = wrap_pi(atan2f(px, py) - a->heading);
        want_turn = turn_by(a, dh, S->turn_rate, dt);
        if (pd > G.cfg.face_player_radius * 1.3f) { a->mode = MODE_IDLE; a->timer = 2.f + 3.f * rng_f(&a->rng); }
        break;
    }
    }
    { /* Face Target (scene action): an actor standing idle turns to the one it is told to look at */
        f32 dh;
        if (a->mode == MODE_IDLE && want_w == 0.f && !a->furn_state && !a->path_n && scene_face(a, &dh) && fabsf(dh) > 0.35f)
            want_turn = turn_by(a, dh, S->turn_rate, dt);
    }
    f32 k = dt * 4.f;
    a->walk_w = approach(a->walk_w, want_w, k);
    if (a->walk_w < 0.01f && want_w == 0.f) a->walk_w = 0.f;
    a->run_w = approach(a->run_w, want_run, dt * 2.f);
    if (a->run_w < 0.01f && want_run == 0.f) a->run_w = 0.f;
    a->turn_w = approach(a->turn_w, want_turn, dt * 6.f);
    if (a->turn_w < 0.01f && want_turn == 0.f) a->turn_w = 0.f;
    if (a->heading == heading0) a->turn_v = 0.f;
    /* clocks */
    a->t_idle = osk_anim_time(&S->clip[CLIP_IDLE], a->t_idle + dt, 1);
    if (a->turn_w > 0.f) {
        const OskAnimClip *tc = (a->turn_dir < 0.f ? S->have[CLIP_TURN_L] : !S->have[CLIP_TURN_R]) ? &S->clip[CLIP_TURN_L] : &S->clip[CLIP_TURN_R];
        a->t_turn = osk_anim_time(tc, a->t_turn + dt * (S->turn_clip_rate > 0.f ? (fabsf(a->turn_v) > 0.8f ? fabsf(a->turn_v) : 0.8f) / S->turn_clip_rate : 1.f), 1);
    }
    a->speed = 0.f;
    if (S->have[CLIP_WALK] && a->walk_w > 0.f) {
        f32 cycle, v; /* phase-synchronised walk/run */
        gait(a, S, S->have[CLIP_RUN] ? a->run_w : 0.f, &cycle, &v);
        f32 dphase = cycle > 0.f ? dt / cycle : 0.f;
        a->phase += dphase;
        a->phase -= floorf(a->phase);
        a->t_walk = a->phase * S->clip[CLIP_WALK].duration;
        v *= a->walk_w * a->scale;
        f32 fwd = v * dt;
        const f32 clear = body_clear(a, !a->q_dir); /* (a quest's walk must get there, nose to the wall or not) */
        f32 sx = sinf(a->heading), cy = cosf(a->heading);
        f32 nx = a->pos[0] + sx * fwd, ny = a->pos[1] + cy * fwd;
        /* Ordinary paths need collision too, even on a retry. Keep distant
         * schedule simulation and final alignment with furniture separate. */
        const int solid_walk = col && fwd > 0.f && (a->visible || pd < WALL_FAR) &&
            !(a->furn_state == FS_GOTO && a->path_i + 1 >= a->path_n &&
              hypotf(a->target[0] - a->pos[0], a->target[1] - a->pos[1]) < 64.f);
        const int wall = solid_walk && walk_wall(a, col, &nx, &ny);
        OskRayHit hit;
        f32 o[3] = {a->pos[0], a->pos[1], a->pos[2] + body_knee(a)}, dir[3] = {sx, cy, 0.f};
        int ok = 0;
        /* (nobody sees it, far off on its path: the floor is felt for in one frame of four, 4 % of the frame in a city) */
        const int unfelt = a->path_n && !a->visible && a->dist > 1000.f && a->blocked_t <= 0.f && ((G.frame + a->ref_id) & 3u);
        f32 gz = unfelt ? (ok = 1, a->pos[2] - a->hover) : ground_of(a, col, nx, ny, a->pos[2], &ok);
        /* Retain the cheap forward probe for straight walks outside the active area. */
        const f32 dz = gz + a->hover - a->pos[2];
        const int onpath = a->path_n && a->q_dir && dz > -170.f && dz < 64.f; /* (a ledge, a heap: the path goes there) */
        const int q_push = a->mode == MODE_TRAVEL && a->q_dir && a->blocked_t > 1.8f; /* sustained quest block: climb rubble/steps */
        const int ray_hit = col && !a->path_n && !solid_walk && osk_collision_raycast(col, o, dir, fwd + clear, &hit);
        /* q_push climbs sloped rubble/steps (normal.z > 0.25) without walking through solid vertical walls/log piles. */
        int blocked = wall || !ok || (fabsf(dz) > (q_push ? 72.f : 40.f) && !onpath && !(q_push && dz > -120.f && dz < 72.f)) ||
                      (ray_hit && (!q_push || hit.normal[2] <= 0.25f));
        if (blocked && a->mode == MODE_TRAVEL) {
            /* Obstacle wall-sliding / lateral sidestep so travelling quest NPCs walk around corners, rocks & carts! */
            static const f32 kSteer[6] = {0.6f, -0.6f, 1.15f, -1.15f, 1.55f, -1.55f};
            for (int si = 0; si < 6; si++) {
                f32 ah = wrap_pi(a->heading + kSteer[si]);
                f32 asx = sinf(ah), acy = cosf(ah);
                f32 tx = a->pos[0] + asx * fwd, ty = a->pos[1] + acy * fwd;
                int tok = 0;
                f32 tgz = ground_of(a, col, tx, ty, a->pos[2], &tok);
                f32 tdz = tgz + a->hover - a->pos[2];
                f32 tdir[3] = {asx, acy, 0.f};
                if (tok && fabsf(tdz) <= (q_push ? 72.f : 40.f) &&
                    (solid_walk ? !actor_wall(a, col, tx, ty, NULL) :
                     !col || a->path_n || !osk_collision_raycast(col, o, tdir, fwd + clear, &hit))) {
                    nx = tx; ny = ty; gz = tgz; ok = 1;
                    a->heading = wrap_pi(a->heading + kSteer[si] * (dt * 4.f < 1.f ? dt * 4.f : 1.f));
                    blocked = 0;
                    break;
                }
            }
        }
        if (blocked) {
            static int walk_trace = -1;
            if (walk_trace < 0) walk_trace = getenv("OSK_WALK_TRACE") != NULL;
            if (walk_trace && a->q_dir && (G.frame % 30u) == 0) {
                f32 nz = 0; int nl = osk_nav_locate(a->pos, &nz);
                OSK_LOGI("walk %08x blocked at (%.0f %.0f %.0f) to (%.0f %.0f) goal (%.0f %.0f %.0f): ground %d %.0f, path %u/%u, nav here %d %.0f, hit %d", (unsigned)a->ref_id,
                         (double)a->pos[0], (double)a->pos[1], (double)a->pos[2], (double)a->target[0], (double)a->target[1], (double)a->goal[0], (double)a->goal[1], (double)a->goal[2], ok, (double)gz, a->path_i, a->path_n, nl, (double)nz,
                         wall || ray_hit);
            }
            if (a->mode == MODE_TRAVEL) {
                const f32 prev_b = a->blocked_t;
                a->blocked_t += dt; /* keep trying (replan navmesh at 0.6s, relax step at 1.8s, escape trap at 3.5s) */
                if (!a->path_wait && G.nav_ok && ((prev_b < 0.6f && a->blocked_t >= 0.6f) || (prev_b < 2.4f && a->blocked_t >= 2.4f)))
                    move_to(a, a->goal[0], a->goal[1], a->goal[2]);
                if (a->blocked_t >= 3.5f && a->blocked_t < 4.f && !a->visible && a->path_n > 0 && a->path_i < a->path_n) {
                    /* Escaped from an off-navmesh pocket / prop trap onto the nearest navmesh waypoint. */
                    const f32 *wp = a->path[a->path_i];
                    const f32 wdx = wp[0] - a->pos[0], wdy = wp[1] - a->pos[1];
                    if (wdx * wdx + wdy * wdy <= 512.f * 512.f && !actor_wall(a, col, wp[0], wp[1], NULL)) {
                        int gok = 0;
                        f32 wgz = ground_of(a, col, wp[0], wp[1], wp[2], &gok);
                        a->pos[0] = wp[0];
                        a->pos[1] = wp[1];
                        a->pos[2] = gok ? wgz + a->hover : wp[2];
                        a->blocked_t = 0.f;
                    }
                } else if (a->blocked_t >= 4.0f) {
                    a->mode = MODE_IDLE;
                    a->travel = TRAVEL_NONE;
                    a->blocked_t = 0.f;
                    a->timer = 1.f;
                }
                a->walk_w = 0.f;
            } else {
                a->mode = MODE_IDLE; /* obstacle or unloaded terrain ahead */
                a->timer = 1.f + 2.f * rng_f(&a->rng);
                a->walk_w = 0.f;
            }
        } else {
            a->blocked_t = 0.f;
            a->pos[0] = nx;
            a->pos[1] = ny;
            { /* down or up at no more than a run down a steep stair, never lagging underground on a steep rise */
                const f32 adz = gz + a->hover - a->pos[2];
                f32 up = adz, most = (adz < -40.f ? 420.f : v > 120.f ? v * 1.5f : 180.f) * dt;
                f32 step = up > most ? most : up < -most ? -most : up;
                if (adz > 0.f && adz - step > 16.f) step = adz - 16.f;
                a->pos[2] += step;
            }
            a->speed = v;
            a->blocked_t = 0.f;
        }
    }
}

/* ------------------------------------------------------------------ animation jobs */
/* The clip of a fight move under way (-1 none), the time in it, and when the move ends (an arrow: the draw, then the shot). */
static const OskAnimClip *combat_clip(const Actor *a, const AnimSet *S, f32 *t, f32 *end) {
    const OskAnimClip *own = a->combat == 3 ? atk_clip_of(a, S) : NULL;
    if (own) return *end = own->duration, own;
    int c = a->combat == 1 ? CLIP_STAGGER : a->combat == 2 ? CLIP_DEATH : a->combat == 3 ? (a->atk_clip ? a->atk_clip : CLIP_ATTACK) : -1;
    if (c < 0 || !S->have[c]) return NULL;
    *end = S->clip[c].duration;
    if ((c == ARM_CLIP(AK_BOW, AC_ATK1) || c == ARM_CLIP(AK_XBOW, AC_ATK1)) && S->have[c + 1]) {
        *end += S->clip[c + 1].duration;
        if (*t > S->clip[c].duration) *t -= S->clip[c].duration, c++;
    }
    return &S->clip[c];
}
/* A pose cut to another jerks; the game's behaviour graphs go from one into the next. The pose he was in when it changed
 * (out of the matrices he was last drawn with, and from where he stood) gives way to the new one. */
typedef struct Fade { f32 t, len; OskAnimPose from; } Fade;
#define FADE_TIME 0.3f
static void quat_of(const f32 m[12], f32 inv, f32 q[4]) {
    const f32 a = m[0] * inv, b = m[5] * inv, c = m[10] * inv, t = a + b + c;
    if (t > 0.f) {
        const f32 r = sqrtf(1.f + t), k = 0.5f / r;
        q[3] = 0.5f * r, q[0] = (m[9] - m[6]) * inv * k, q[1] = (m[2] - m[8]) * inv * k, q[2] = (m[4] - m[1]) * inv * k;
    } else if (a >= b && a >= c) {
        const f32 r = sqrtf(1.f + a - b - c), k = 0.5f / r;
        q[0] = 0.5f * r, q[1] = (m[1] + m[4]) * inv * k, q[2] = (m[2] + m[8]) * inv * k, q[3] = (m[9] - m[6]) * inv * k;
    } else if (b >= c) {
        const f32 r = sqrtf(1.f + b - a - c), k = 0.5f / r;
        q[1] = 0.5f * r, q[0] = (m[1] + m[4]) * inv * k, q[2] = (m[6] + m[9]) * inv * k, q[3] = (m[2] - m[8]) * inv * k;
    } else {
        const f32 r = sqrtf(1.f + c - a - b), k = 0.5f / r;
        q[2] = 0.5f * r, q[0] = (m[2] + m[8]) * inv * k, q[1] = (m[6] + m[9]) * inv * k, q[3] = (m[4] - m[1]) * inv * k;
    }
}
/* out = inverse(p) * m, both of one scale each way */
static void mat_under(const f32 p[12], const f32 m[12], f32 out[12]) {
    const f32 d = p[0] * p[0] + p[4] * p[4] + p[8] * p[8], k = d > 1e-12f ? 1.f / d : 0.f;
    const f32 x = m[3] - p[3], y = m[7] - p[7], z = m[11] - p[11];
    for (int r = 0; r < 3; r++) {
        for (int c = 0; c < 3; c++) out[r * 4 + c] = k * (p[r] * m[c] + p[4 + r] * m[4 + c] + p[8 + r] * m[8 + c]);
        out[r * 4 + 3] = k * (p[r] * x + p[4 + r] * y + p[8 + r] * z);
    }
}
static void fade_into(Actor *a, const AnimSet *S, JobBatch *b, u32 of, f32 at) {
    f32 w[12];
    const f32 since = G.clock - a->fade_seen;
    const int change = of != a->fade_of || (at < a->fade_at - 0.2f && at < 1e8f && a->fade_at < 1e8f);
    actor_world(a, w);
    if (a->model_valid && since < 0.5f && a->rag == RAG_NONE && S->skel.bone_count <= MAX_BONES && change) {
        if (!a->fade && G.fades) /* (one at a time on this actor; whoever is in a fade already starts a new one from there) */
            for (u32 i = 0; i < FADES && !a->fade; i++) {
                u8 no = 0;
                if (__atomic_compare_exchange_n(&G.fade_used[i], &no, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) a->fade = (u8)(i + 1);
            }
        if (a->fade) {
            Fade *f = &G.fades[a->fade - 1];
            f32 moved[12]; /* what it stood on, from where it stands now */
            mat_under(w, a->fade_w, moved);
            f->t = 0.f, f->len = FADE_TIME;
            osk_anim_pose_bind(&S->skel, &f->from);
            for (u32 i = 0; i < S->skel.bone_count; i++) {
                f32 l[12], q[4];
                if (S->skel.parent[i] >= 0) mat_under(a->model[S->skel.parent[i]], a->model[i], l);
                else
                    for (int r = 0; r < 3; r++)
                        for (int c = 0; c < 4; c++)
                            l[r * 4 + c] = moved[r * 4] * a->model[i][c] + moved[r * 4 + 1] * a->model[i][4 + c] + moved[r * 4 + 2] * a->model[i][8 + c] +
                                           (c == 3 ? moved[r * 4 + 3] : 0.f);
                const f32 s = sqrtf(l[0] * l[0] + l[4] * l[4] + l[8] * l[8]);
                if (s < 0.05f) continue; /* (a head that is off) */
                quat_of(l, 1.f / s, q);
                f->from.qx[i] = q[0], f->from.qy[i] = q[1], f->from.qz[i] = q[2], f->from.qw[i] = q[3];
                f->from.tx[i] = l[3], f->from.ty[i] = l[7], f->from.tz[i] = l[11], f->from.s[i] = s;
            }
            /* carried off somewhere: no sliding there */
            const u32 com = S->skel.hdr->com_bone;
            if (com < S->skel.bone_count) {
                OskAnimMat34 m[MAX_BONES];
                osk_anim_model_matrices(&S->skel, &f->from, m);
                const f32 x = m[com][3], y = m[com][7], z = m[com][11];
                osk_anim_model_matrices(&S->skel, b->pa, m);
                const f32 far = S->set_flags & OSK_ASET_DRAGON ? 600.f : 150.f;
                if (fabsf(m[com][3] - x) + fabsf(m[com][7] - y) + fabsf(m[com][11] - z) > far) f->t = f->len;
            }
        }
    }
    if (a->fade) {
        Fade *f = &G.fades[a->fade - 1];
        f->t += since < 0.1f ? since : 0.1f;
        f32 k = f->t / f->len;
        if (k < 1.f) {
            k = k * k * (3.f - 2.f * k);
            osk_anim_blend(b->pa, &f->from, b->pa, k, S->skel.bone_count);
        } else fade_drop(a);
    }
    a->fade_of = of, a->fade_at = at, a->fade_seen = G.clock;
    memcpy(a->fade_w, w, sizeof a->fade_w);
}
#ifndef OSK_VITA
/* OSK_JERK (host): whoever has a bone that went more than 20 units in one step */
static void jerk_report(const Actor *a, const AnimSet *S, u32 of) {
    static f32 was[64][MAX_BONES][3];
    static u32 ref[64], frame[64], had[64];
    const u32 k = (u32)(a - G.actors);
    f32 w[12], far = 20.f;
    u32 worst = MAX_BONES;
    if (k >= 64) return;
    actor_world(a, w);
    const int on = ref[k] == a->ref_id && frame[k] + 1 == G.frame;
    for (u32 i = 0; i < S->skel.bone_count && i < MAX_BONES; i++) {
        f32 p[3], d = 0.f;
        for (int r = 0; r < 3; r++) {
            p[r] = w[r * 4] * a->model[i][3] + w[r * 4 + 1] * a->model[i][7] + w[r * 4 + 2] * a->model[i][11] + w[r * 4 + 3];
            d += (p[r] - was[k][i][r]) * (p[r] - was[k][i][r]);
            was[k][i][r] = p[r];
        }
        if (on && sqrtf(d) > far) far = sqrtf(d), worst = i;
    }
    if (worst < MAX_BONES)
        OSK_LOGI("JERK %08x frame %u bone %u went %.0f: pose %x -> %x dir %u once %d clip %016llx combat %d pos (%.0f %.0f %.0f)", (unsigned)a->ref_id, (unsigned)G.frame,
                 (unsigned)worst, (double)far, (unsigned)had[k], (unsigned)of, a->q_dir, a->q_once, (unsigned long long)a->q_idle, a->combat, (double)a->pos[0], (double)a->pos[1], (double)a->pos[2]);
    ref[k] = a->ref_id, frame[k] = G.frame, had[k] = of;
}
#endif
static void anim_job(void *arg) {
    JobBatch *b = (JobBatch *)arg;
    u64 t0 = osk_time_us();
    b->animated = b->bones = 0;
    for (u32 k = b->first; k < b->first + b->count; k++) {
        Actor *a = &G.actors[G.anim_list[k]];
        if (!a->active) continue;
        const AnimSet *S = &G.sets[a->set];
        if (a->rag == RAG_FALLS) {
            OskRagdoll *r = &G.rags[a->rag_slot - 1];
            f32 w[12];
            static _Atomic int timed = -1;
            if (timed < 0) timed = getenv("OSK_RAG_TRACE") != NULL;
            const u64 rt0 = timed ? osk_time_us() : 0;
            const f32 rdt = a->rag_placed ? (rag_far(a) ? 1.f / 60.f : 1.f / 30.f) : ((!a->visible || a->draw_culled) && a->dist > 1200.f ? G.dt * 2.f : G.dt);
            if (a->rag_left) a->rag = RAG_LANDED;
            for (u32 n = !a->rag_placed ? 1 : G.curtain ? RAG_CURTAIN_STEPS : RAG_RUSH_STEPS; n && a->rag == RAG_FALLS; n--) {
                /* a dragon digs in: with a body's friction (it slides from 21 degrees on) one shot down over Kynesgrove went down
                 * the mountain for 20 s, up to 4000 units, and Delphine and its soul with it */
                r->grip = (G.sets[a->set].set_flags & OSK_ASET_DRAGON) && r->t > 1.f ? 0.4f * (r->t - 1.f) : 0.f;
                if (osk_ragdoll_step(r, G.col, rdt)) a->rag = RAG_LANDED;
            }
            if (timed) {
                const u32 us = (u32)(osk_time_us() - rt0);
                r->st.us += us, r->st.steps++;
                if (us > r->st.us_max) r->st.us_max = us;
            }
            f32 rp[3];
            osk_ragdoll_place(r, rp);
            if (a->rag_placed) a->pos[2] = rp[2];
            else memcpy(a->pos, rp, sizeof a->pos);
            actor_world(a, w);
            osk_ragdoll_pose(r, &S->skel, w, a->model);
            trail_apply(a, S, w);
            memcpy(a->model_w, w, sizeof a->model_w); /* what hangs on its bones goes with it */
            capsule_from_pose(a, S);
            a->model_seq++;
            b->animated++;
        } else if (a->anim_due) {
            const int cart_full = (a->qi_slot >= 0 && a->q_dir == 2 && S->qidle[a->qi_slot].ok &&
                                   !(steps_in(a) && a->q_ease_t > 0.f));
            const FurnClip *fc_full = NULL;
            if (!cart_full && a->furn_w >= 1.f && S->furn && a->furn_use < FU_COUNT) {
                fc_full = furn_clip(a, a->furn_clip);
            }
            if ((a->q_dir == 4 && ride_pose(a, S, b->pa, b->pb)) || (a->q_dir == 5 && beast_pose(a, S, b->pa, b->pb))) {
            } else if (cart_full) {
                osk_anim_pose_bind(&S->skel, b->pa);
                pose_sample(a, S, &S->qidle[a->qi_slot].clip, a->qi_t, b->pa);
                if (cart_exit(S->qidle[a->qi_slot].key)) clip_moves(&S->qidle[a->qi_slot].clip, &S->skel, a->qi_t, b->pa);
            } else if (fc_full) {
                osk_anim_pose_bind(&S->skel, b->pa);
                pose_sample(a, S, &fc_full->clip, a->furn_t, b->pa);
                if (a->qi_slot >= 0 && a->q_dir == 2 && S->qidle[a->qi_slot].ok) {
                    OskAnimPose *to = steps_in(a) && a->q_ease_t > 0.f ? b->pb : b->pa;
                    osk_anim_pose_bind(&S->skel, to);
                    pose_sample(a, S, &S->qidle[a->qi_slot].clip, a->qi_t, to);
                    if (cart_exit(S->qidle[a->qi_slot].key)) clip_moves(&S->qidle[a->qi_slot].clip, &S->skel, a->qi_t, to);
                    if (to != b->pa) osk_anim_blend(b->pa, b->pa, to, 1.f - a->q_ease_t / a->q_ease_s, S->skel.bone_count);
                }
            } else {
                const int armed = a->arm_kind && a->arm_w > 0.f;
                int cw = CLIP_WALK, cr = CLIP_RUN;
                if (armed) {
                    if (a->arm_out && S->have[ARM_CLIP(a->arm_kind, AC_WALK)]) cw = ARM_CLIP(a->arm_kind, AC_WALK);
                    if (a->arm_out && S->have[ARM_CLIP(a->arm_kind, AC_RUN)]) cr = ARM_CLIP(a->arm_kind, AC_RUN);
                }
                const OskAnimClip *aside = gait_clip(a, S), *wk = aside ? aside : &S->clip[cw];
                const int full_walk = S->have[CLIP_WALK] && a->walk_w >= 1.f;
                const int full_run = full_walk && S->have[CLIP_RUN] && a->run_w >= 1.f;
                if (full_run) {
                    osk_anim_pose_bind(&S->skel, b->pa);
                    pose_sample(a, S, &S->clip[cr], a->phase * S->clip[cr].duration, b->pa);
                } else if (full_walk) {
                    osk_anim_pose_bind(&S->skel, b->pa);
                    pose_sample(a, S, wk, a->phase * wk->duration, b->pa);
                    if (S->have[CLIP_RUN] && a->run_w > 0.f) {
                        osk_anim_pose_bind(&S->skel, b->pb);
                        pose_sample(a, S, &S->clip[cr], a->phase * S->clip[cr].duration, b->pb);
                        osk_anim_blend(b->pa, b->pa, b->pb, a->run_w, S->skel.bone_count);
                    }
                } else {
                    if (armed && a->arm_w >= 1.f) {
                        const OskAnimClip *ac = &S->clip[ARM_CLIP(a->arm_kind, AC_IDLE)];
                        osk_anim_pose_bind(&S->skel, b->pa);
                        pose_sample(a, S, ac, osk_anim_time(ac, a->arm_it, 1), b->pa);
                    } else {
                        osk_anim_pose_bind(&S->skel, b->pa);
                        pose_sample(a, S, &S->clip[CLIP_IDLE], a->t_idle, b->pa);
                        if (armed) {
                            const OskAnimClip *ac = &S->clip[ARM_CLIP(a->arm_kind, AC_IDLE)];
                            osk_anim_pose_bind(&S->skel, b->pb);
                            pose_sample(a, S, ac, osk_anim_time(ac, a->arm_it, 1), b->pb);
                            osk_anim_blend(b->pa, b->pa, b->pb, a->arm_w, S->skel.bone_count);
                        }
                    }
                    if (a->turn_w > 0.f) {
                        int left = a->turn_dir < 0.f;
                        const OskAnimClip *tc = (left ? S->have[CLIP_TURN_L] : !S->have[CLIP_TURN_R]) ? &S->clip[CLIP_TURN_L] : &S->clip[CLIP_TURN_R];
                        osk_anim_pose_bind(&S->skel, b->pb);
                        pose_sample(a, S, tc, a->t_turn, b->pb);
                        osk_anim_blend(b->pa, b->pa, b->pb, a->turn_w, S->skel.bone_count);
                    }
                    if (S->have[CLIP_WALK] && a->walk_w > 0.f) {
                        osk_anim_pose_bind(&S->skel, b->pb);
                        pose_sample(a, S, wk, a->phase * wk->duration, b->pb);
                        if (S->have[CLIP_RUN] && a->run_w > 0.f) {
                            /* pa = lerp(idle(+turn), walk, walk_w), then run on top (phase-synchronised) */
                            osk_anim_blend(b->pa, b->pa, b->pb, a->walk_w, S->skel.bone_count);
                            osk_anim_pose_bind(&S->skel, b->pb);
                            pose_sample(a, S, &S->clip[cr], a->phase * S->clip[cr].duration, b->pb);
                            osk_anim_blend(b->pa, b->pa, b->pb, a->walk_w * a->run_w, S->skel.bone_count);
                        } else {
                            osk_anim_blend(b->pa, b->pa, b->pb, a->walk_w, S->skel.bone_count);
                        }
                    }
                }
                axe_pose(a, (AnimSet *)S, b->pa, b->pb);
                if (a->sneak_w > 0.f) sneak_pose(a, S, b->pa, b->pb);
                if (a->swim_w > 0.f) swim_pose(a, S, b->pa, b->pb);
                if (a->q_tied && !riding_clip(a) && a->tied_slot >= 0 && S->qidle[a->tied_slot].ok) { /* hands bound in front */
                    osk_anim_pose_bind(&S->skel, b->pb);
                    pose_sample(a, S, &S->qidle[a->tied_slot].clip, 0.f, b->pb);
                    for (u32 i = 0; i < S->skel.bone_count && i < MAX_BONES; i++)
                        if (S->arm_bone[i])
                            b->pa->qx[i] = b->pb->qx[i], b->pa->qy[i] = b->pb->qy[i], b->pa->qz[i] = b->pb->qz[i], b->pa->qw[i] = b->pb->qw[i];
                }
                if (a->furn_w > 0.f && S->furn && a->furn_use < FU_COUNT) { /* F5: furniture clip over the locomotion pose */
                    const FurnClip *fc = furn_clip(a, a->furn_clip);
                    if (fc) {
                        osk_anim_pose_bind(&S->skel, b->pb);
                        pose_sample(a, S, &fc->clip, a->furn_t, b->pb);
                        osk_anim_blend(b->pa, b->pa, b->pb, a->furn_w, S->skel.bone_count);
                    }
                }
                if (a->qi_slot >= 0 && a->q_dir == 2 && S->qidle[a->qi_slot].ok) { /* T-INTROVIS: cart idle replaces the pose */
                    OskAnimPose *to = steps_in(a) && a->q_ease_t > 0.f ? b->pb : b->pa;
                    osk_anim_pose_bind(&S->skel, to);
                    pose_sample(a, S, &S->qidle[a->qi_slot].clip, a->qi_t, to);
                    if (cart_exit(S->qidle[a->qi_slot].key)) clip_moves(&S->qidle[a->qi_slot].clip, &S->skel, a->qi_t, to);
                    if (to != b->pa) osk_anim_blend(b->pa, b->pa, to, 1.f - a->q_ease_t / a->q_ease_s, S->skel.bone_count);
                }
            }
            if (a->arm_st & 1 && S->have[ARM_CLIP(a->arm_kind, AC_EQUIP)]) { /* drawing or putting away the weapon: the arms */
                const OskAnimClip *ec = &S->clip[ARM_CLIP(a->arm_kind, AC_EQUIP)];
                const f32 left = ec->duration - a->arm_t, e = a->arm_t < left ? a->arm_t : left, w = e < 0.2f ? e / 0.2f : 1.f;
                osk_anim_pose_bind(&S->skel, b->pb);
                pose_sample(a, S, ec, osk_anim_time(ec, a->arm_t, 0), b->pb);
                for (u32 i = 0; i < S->skel.bone_count && i < MAX_BONES; i++) {
                    if (!S->arm_bone[i]) continue;
                    const f32 sg = b->pa->qx[i] * b->pb->qx[i] + b->pa->qy[i] * b->pb->qy[i] + b->pa->qz[i] * b->pb->qz[i] + b->pa->qw[i] * b->pb->qw[i] < 0.f ? -1.f : 1.f;
                    f32 x = b->pa->qx[i] + (sg * b->pb->qx[i] - b->pa->qx[i]) * w, y = b->pa->qy[i] + (sg * b->pb->qy[i] - b->pa->qy[i]) * w;
                    f32 z = b->pa->qz[i] + (sg * b->pb->qz[i] - b->pa->qz[i]) * w, q = b->pa->qw[i] + (sg * b->pb->qw[i] - b->pa->qw[i]) * w;
                    const f32 l = sqrtf(x * x + y * y + z * z + q * q);
                    if (l > 1e-4f) b->pa->qx[i] = x / l, b->pa->qy[i] = y / l, b->pa->qz[i] = z / l, b->pa->qw[i] = q / l;
                }
            }
            guard_pose(a, (AnimSet *)S, b->pa, b->pb);
            f32 ct = a->combat_t, cend = 0.f;
            const OskAnimClip *c = combat_clip(a, S, &ct, &cend); /* G1 combat clip */
            if (c && !(a->q_once && a->qi_slot >= 0)) {
                f32 w = a->combat == 2 ? 1.f : a->combat_t < 0.15f ? a->combat_t / 0.15f
                        : a->combat_t > cend - 0.15f ? (cend - a->combat_t) / 0.15f : 1.f;
                osk_anim_pose_bind(&S->skel, b->pb);
                pose_sample(a, S, c, osk_anim_time(c, ct, 0), b->pb);
                osk_anim_blend(b->pa, b->pa, b->pb, w < 0.f ? 0.f : w > 1.f ? 1.f : w, S->skel.bone_count);
            }
            torch_pose(a, S, b->pa, b->pb);
            if (a->mc_on || a->staff_out) mcast_pose(a, S, b->pa, b->pb); /* casting a spell, a staff in hand */
            if (a->bl_w > 0.01f) { /* issue #4: bleedout over the rest of the pose */
                f32 bt;
                int bl;
                const OskAnimClip *bc = bleed_pose_clip(S, a, &bt, &bl);
                if (bc) {
                    osk_anim_pose_bind(&S->skel, b->pb);
                    pose_sample(a, S, bc, osk_anim_time(bc, bt, bl), b->pb);
                    osk_anim_blend(b->pa, b->pa, b->pb, a->bl_w > 1.f ? 1.f : a->bl_w, S->skel.bone_count);
                }
            }
            if (a->up_clip && S->up[a->up_clip - 1].ok) { /* getting up from the ground */
                const OskAnimClip *uc = &S->up[a->up_clip - 1].clip;
                const f32 left = (uc->duration - a->up_t) / UP_OUT_S;
                osk_anim_pose_bind(&S->skel, b->pb);
                pose_sample(a, S, uc, osk_anim_time(uc, a->up_t, 0), b->pb);
                osk_anim_blend(b->pa, b->pa, b->pb, left > 1.f ? 1.f : left > 0.f ? left : 0.f, S->skel.bone_count);
            }
            if (a->d_clip_w > 0.01f && S->have[a->d_clip]) { /* T-CHARS4: dragon fight clip over everything */
                const OskAnimClip *dc = &S->clip[a->d_clip];
                osk_anim_pose_bind(&S->skel, b->pb);
                pose_sample(a, S, dc, osk_anim_time(dc, a->d_clip_t, a->d_loop), b->pb);
                osk_anim_blend(b->pa, b->pa, b->pb, a->d_clip_w > 1.f ? 1.f : a->d_clip_w, S->skel.bone_count);
            }
            if (S->tail0 >= 0 && !osk_tails_ready()) /* older data, or not read yet: hanging, not straight out behind */
                osk_tail_hang(b->pa, S->tail0, fmodf(0.40f * 6.2831853f * (G.clock + 0.37f * (f32)(a->ref_id & 63u)), 6.2831853f), a->walk_w, 0.f);
            u32 of = 0;
            if (a->qi_slot >= 0 && a->q_dir == 2) of = 1u + (u32)a->qi_slot;
            else if (a->furn_w > 0.f && a->furn_use < FU_COUNT) of = 100u + a->furn_use * FC_COUNT + a->furn_clip;
            if (a->q_dir >= 4) of = 0x7fffu;
            if (a->d_clip_w > 0.01f) of += (1u + (u32)a->d_clip) << 16;
            if (a->gait_on && a->walk_w > 0.3f) of += (u32)a->gait_on << 24;
            fade_into(a, S, b, of, a->q_once && !a->q_loop ? a->qi_t : 1e9f);
            if (a->rag_hist && S->rag_n && a->model_valid && a->model_t > 0.f) { /* the pose before: each body's speed should it go limp */
                for (u32 k = 0; k < S->rag_n; k++)
                    if (S->rag_bone[k] >= 0) memcpy(a->rag_hist[k], a->model[S->rag_bone[k]], sizeof a->rag_hist[k]);
                memcpy(a->hist_w, a->model_w, sizeof a->hist_w);
                a->hist_t = a->model_t, a->hist_ok = 1;
            }
            osk_anim_model_matrices(&S->skel, b->pa, a->model);
            if (riding_clip(a) && S->head_bone >= 0 && S->chest_bone >= 0) {
                const f32 *hm = a->model[S->head_bone], *cm = a->model[S->chest_bone];
                a->look_base[0] = atan2f(hm[1], hm[5]);
                a->look_base[1] = atan2f(hm[9], sqrtf(hm[1] * hm[1] + hm[5] * hm[5]));
                a->look_body = atan2f(cm[1], cm[5]);
            }
            const f32 g_nod = (a->talking || a->lip_t > 0.f || a->emo_t > 0.f) ? a->facial.head_nod : 0.f;
            const f32 eff_yaw = a->look_cur * a->look_w;
            const f32 eff_pitch = a->look_pcur * a->look_w + g_nod;
            if (S->head_bone >= 0 && (a->look_w > 0.01f || fabsf(g_nod) > 0.005f) &&
                fabsf(eff_yaw) + fabsf(eff_pitch) > 0.005f) /* Spine+Neck+Head+Eye LookIK */
                look_apply(S, a->model, eff_yaw, eff_pitch, riding_clip(a) ? a->look_base[0] : 0.f);
            if (S->ik_ok && (fabsf(a->ik_dz[0]) + fabsf(a->ik_dz[1]) + fabsf(a->ik_pelvis_dz) > 0.25f))
                foot_ik_apply(S, a->model, a->ik_dz, a->ik_pelvis_dz, a->ik_n);
            else if (S->qik_ok && (fabsf(a->qik_dz[0]) + fabsf(a->qik_dz[1]) + fabsf(a->qik_dz[2]) + fabsf(a->qik_dz[3]) > 0.25f))
                quad_foot_ik_apply(S, a->model, a->qik_dz, a->ik_pelvis_dz);
            if ((a->hand_ik_on[0] && a->hand_ik_w[0] > 0.01f) || (a->hand_ik_on[1] && a->hand_ik_w[1] > 0.01f))
                hand_ik_apply(S, a->model, a);
            if (a->flinch.active)
                osk_ragdoll_flinch_apply(&a->flinch, &S->skel, a->model);
            if (a->getup.active)
                osk_ragdoll_blend_getup(&a->getup, a->model, S->skel.bone_count, G.dt);
            capsule_from_pose(a, S); /* A1: picking capsule */
            actor_world(a, a->model_w);
            trail_apply(a, S, a->model_w);
            a->model_t = G.clock;
#ifndef OSK_VITA
            static _Atomic int jerk_on = -1; /* (several anim jobs) */
            if (jerk_on < 0) jerk_on = getenv("OSK_JERK") != NULL;
            if (jerk_on) jerk_report(a, S, of);
#endif
            a->model_valid = 1;
            a->model_seq++;
            b->animated++;
        }
        if (((!a->visible || a->draw_culled) && !a->shadow_near) || !a->model_valid) continue;
        if (a->beheaded && S->head_bone >= 0) { /* the head's meshes are drawn apart (sever_begin, build_draws) */
            if (!a->decap_fx && G.event_fn) { /* ARTO BloodSprayDecap01 on the neck (issue #4) */
                a->decap_fx = 1;
                const f32 *m = a->model[S->head_bone], sn = sinf(a->heading), cs = cosf(a->heading);
                const f32 neck[3] = {a->pos[0] + (cs * m[3] + sn * m[7]) * a->scale, a->pos[1] + (-sn * m[3] + cs * m[7]) * a->scale,
                                     a->pos[2] + m[11] * a->scale};
                G.event_fn(G.event_user, a->ref_id, "BloodDecap", neck);
            }
        }
        const int can_cache = (a->pal_cache != NULL && a->jaw <= 0.004f && a->q_dir != 3);
        if (a->pal_cache_seq != a->model_seq || a->pal_cache_jaw > 0.004f) {
            a->pal_cache_seq = a->model_seq;
            a->pal_cache_jaw = a->jaw;
            a->pal_cache_used = 0;
            memset(a->pal_cache_cnt, 0, sizeof a->pal_cache_cnt);
        } else if (a->jaw > 0.004f) {
            a->pal_cache_jaw = a->jaw;
        }
        for (u32 m = 0; m < a->mesh_count; m++) {
            if (!a->pal[m]) continue;
            const SkinSlot *s = &G.skins[a->skin[m]];
            if (can_cache && s->entries && a->pal_cache_cnt[m] == s->entries && a->pal_cache_skin[m] == a->skin[m]) {
                memcpy(a->pal[m], a->pal_cache + a->pal_cache_off[m], (size_t)s->entries * sizeof(OskAnimMat34));
                b->bones += s->entries;
                continue;
            }
            osk_anim_skin_matrices((const OskAnimMat34 *)a->model, s->entry_skel, (const OskAnimMat34 *)s->entry_inv,
                                   s->entries, a->pal[m]);
            if (s->jaw_n && a->jaw > 0.004f) jaw_open(s, a->pal[m], a->jaw); /* issue 4: lip sync */
            /* Cart harness (observed in game): attach HarnessLeftBone / HarnessRightBone onto the cart's FrontHorseCarriage01
             * shaft node at local (±fTetherOffsetX=50, fTetherOffsetY=163, fTetherOffsetZ=13). In prisonerCarriage01.nif
             * FrontBar=(0,0,52.71) -> FrontHorseCarriage01=(0,69.43,-7.13) pitched +15 deg -> cart local (±50, 223.51, 100.32). */
            if (a->q_dir == 3 && (s->harness_l >= 0 || s->harness_r >= 0)) {
                f32 rc[9], aw[12], wr[9];
                osk_refr_rot3(a->q_anchor_rot, rc);
                const f32 inv_s = a->scale > 1e-4f ? 1.f / a->scale : 1.f;
                /* the horse's frame as drawn (actor_world: heading and the quadruped slope pitch lean[0]): the harness
                 * world pose goes through its inverse, or on a slope the shafts sat lean[0] off the cart */
                actor_world(a, aw);
                for (int r = 0; r < 3; r++)
                    for (int c = 0; c < 3; c++) wr[r * 3 + c] = aw[r * 4 + c] * inv_s;
                const s16 hidx[2] = {s->harness_l, s->harness_r};
                const f32 hx[2] = {-50.0f, 50.0f};
                const u16 zero = 0;
                for (int side = 0; side < 2; side++) {
                    if (hidx[side] < 0 || (u32)hidx[side] >= s->entries) continue;
                    const f32 lx = hx[side], ly = 223.51f, lz = 100.32f;
                    const f32 wx = a->q_anchor[0] + rc[0] * lx + rc[1] * ly + rc[2] * lz;
                    const f32 wy = a->q_anchor[1] + rc[3] * lx + rc[4] * ly + rc[5] * lz;
                    const f32 wz = a->q_anchor[2] + rc[6] * lx + rc[7] * ly + rc[8] * lz;
                    const f32 d[3] = {wx - a->pos[0], wy - a->pos[1], wz - a->pos[2]};
                    OskAnimMat34 bm; /* model = Wr^T * (world rotation rc | world offset d / scale) */
                    for (int i = 0; i < 3; i++) {
                        for (int c = 0; c < 3; c++)
                            bm[i * 4 + c] = wr[0 * 3 + i] * rc[0 * 3 + c] + wr[1 * 3 + i] * rc[1 * 3 + c] + wr[2 * 3 + i] * rc[2 * 3 + c];
                        bm[i * 4 + 3] = (wr[0 * 3 + i] * d[0] + wr[1 * 3 + i] * d[1] + wr[2 * 3 + i] * d[2]) * inv_s;
                    }
                    osk_anim_skin_matrices((const OskAnimMat34 *)&bm, &zero, &s->entry_inv[hidx[side]], 1,
                                           &a->pal[m][hidx[side]]);
                }
            }
            if (can_cache && s->entries && (u32)a->pal_cache_used + s->entries <= ACTOR_PAL_CACHE_CAP) {
                const u16 off = a->pal_cache_used;
                memcpy(a->pal_cache + off, a->pal[m], (size_t)s->entries * sizeof(OskAnimMat34));
                a->pal_cache_off[m] = off;
                a->pal_cache_cnt[m] = (u16)s->entries;
                a->pal_cache_skin[m] = a->skin[m];
                a->pal_cache_used = (u16)(off + s->entries);
            }
            b->bones += s->entries;
        }
    }
    b->us = osk_time_us() - t0;
}

/* ------------------------------------------------------------------ location + tables */
static void *load_actc(u32 world, u32 *size) {
    return load_payload(osk_synth_key(OSK_ASSET_RECORDS, OSK_ACTOR_KIND_CELLS, world, 0), size);
}

static void set_location(OskSchedLoc loc) {
    if (osk_sched_loc_eq(loc, G.loc)) return;
    for (u32 i = 0; i < G.cfg.max_actors; i++)
        if (G.actors[i].active) actor_release(&G.actors[i]);
    /* actors were standing in the old location: actor_release already wrote loc = old G.loc */
    G.loc = loc;
    fol_arrived();
    memset(G.reserve, 0, sizeof G.reserve);
    furn_cancel_pending(0); /* T-P3: in-flight clip reads are dropped on completion */
    furn_unload_all(); /* A1: furniture clips are loaded again for what the new location uses */
    osk_actors_dragon_clear_perches(); /* the app registers the new location's rooftops / word walls */
    if (G.nav_ok) osk_nav_set_location(loc.world, loc.cell);
    if (loc.world && loc.world != G.actc_world) {
        if (G.actc) { G.tracked -= G.actc_size; free(G.actc); }
        G.actc = load_actc(loc.world, &G.actc_size);
        G.actc_world = G.actc ? loc.world : 0;
    }
    OSK_LOGI("actor: location %s %08x", loc.cell ? "interior" : "world", (unsigned)(loc.cell ? loc.cell : loc.world));
}

static void poll_location(void) {
    if (G.loc_forced) return;
    int mode = osk_world_mode();
    if (mode == 0) return; /* world closed (tests, load time): keep the configured world */
    OskSchedLoc l = {0, 0};
    if (mode == 2) l.cell = osk_world_current_form();
    else l.world = osk_world_current_form();
    set_location(l);
}

/* ------------------------------------------------------------------ API */
void osk_actors_default_config(OskActorConfig *cfg) {
    memset(cfg, 0, sizeof *cfg);
    cfg->data_root = "";
    cfg->world_form_id = 0x3C;
    cfg->max_actors = 48; /* Helgen in MQ101 has over 40 in reach: with 24 they kept swapping each other out */
    cfg->spawn_radius = 6000.f;
    cfg->despawn_radius = 7000.f;
    cfg->lod_dist[0] = 1024.f;
    cfg->lod_dist[1] = 2048.f;
    cfg->lod_dist[2] = 4096.f;
    cfg->face_player_radius = 300.f;
    cfg->wander_radius = 384.f;
    cfg->jobs_per_update = 4;
    cfg->mount_paks = 1;
    cfg->sim_per_frame = 24;
    cfg->event_radius = 2048.f;
    cfg->start_day_of_week = 0;
    cfg->run_conditional_packages = -1; /* issue #10: on once a condition callback is registered */
    cfg->sched_travel_time = 1;
}

static void mount_if(const char *name, u64 probe_key) {
    if (probe_key && osk_assets_find(probe_key, NULL)) return;
    char path[512];
    snprintf(path, sizeof path, "%s%s", G.cfg.data_root ? G.cfg.data_root : "", name);
    if (osk_pak_mount(path)) OSK_LOGI("actor: mounted %s", path);
    else OSK_LOGW("actor: missing pak %s", path);
}

/* Optional overlay pak (mounted later = wins over the base pak): no warning when absent. */
static void mount_opt(const char *name) {
    char path[512];
    snprintf(path, sizeof path, "%s%s", G.cfg.data_root ? G.cfg.data_root : "", name);
    FILE *f = fopen(path, "rb");
    if (!f) return;
    fclose(f);
    if (osk_pak_mount(path)) OSK_LOGI("actor: mounted overlay %s", path);
}

/* Who starts disabled has no day of his own until something enables him (a housecarl, a bard, the garrison a city changes to): from then on
 * he has. `now`: at once where his day has him by this hour, else he sets off from where he was placed. */
static int sim_wake(u32 i, int now) {
    OskSimActor *sm = &G.sims[i];
    if (sm->row) return 1;
    const OskRecActorRef *r = sm->ref ? achr_row(sm->ref) : NULL;
    if (!r) return 0;
    if (!(r->flags & OSK_ACTOR_F_DEFAULT_ENABLED)) {
        OskActorRefState qst;
        ref_state(sm->ref, &qst);
        if (!actor_enabled(r, &qst)) return 0;
    }
    const u32 ref = sm->ref;
    memset(sm, 0, sizeof *sm);
    sm->ref = ref;
    sm->row = (const OskRecActorSched *)((const u8 *)G.asch + ((const OskRecTableHeader *)G.asch)->rows_offset) + i;
    sm->loc.world = r->world;
    sm->loc.cell = r->world ? 0 : r->cell;
    memcpy(sm->pos, r->pos, sizeof sm->pos);
    sm->heading = r->rot[2];
    sm->entry = -1;
    sm->last_hour = now ? -1.f : G.hour;
    return 1;
}
static void sims_wake(u32 per_frame) { /* a few a frame: most of them never wake */
    for (u32 k = 0; k < per_frame && k < G.sim_count; k++) {
        if (++G.wake_cursor >= G.sim_count) G.wake_cursor = 0;
        if (!G.sims[G.wake_cursor].row && G.sims[G.wake_cursor].ref) sim_wake(G.wake_cursor, 0);
    }
}
static void sims_init(void) {
    const OskRecTableHeader *h = (const OskRecTableHeader *)G.asch;
    G.sim_count = h->count;
    G.sims = (OskSimActor *)calloc(G.sim_count ? G.sim_count : 1, sizeof(OskSimActor));
    if (!G.sims) { G.sim_count = 0; return; }
    G.tracked += sizeof(OskSimActor) * G.sim_count;
    const u32 *keys = (const u32 *)((const u8 *)G.asch + h->keys_offset);
    u32 n = 0;
    for (u32 i = 0; i < h->count; i++) {
        const OskRecActorRef *r = achr_row(keys[i]);
        if (!r || !(r->flags & OSK_ACTOR_F_HAS_LOOK)) continue;
        G.sims[i].ref = keys[i];
        if (r->flags & OSK_ACTOR_F_DEFAULT_ENABLED) n += (u32)sim_wake(i, 1);
    }
    G.stats.sched_actors = n;
}

OskResult osk_actors_init(const OskActorConfig *cfg) {
    memset(&G, 0, sizeof G);
    G.cfg = *cfg;
    if (G.cfg.max_actors == 0 || G.cfg.max_actors > MAX_ACTORS) G.cfg.max_actors = G.cfg.max_actors ? MAX_ACTORS : 24;
    if (G.cfg.jobs_per_update > MAX_JOBS) G.cfg.jobs_per_update = MAX_JOBS;
    if (G.cfg.event_radius <= 0.f) G.cfg.event_radius = 2048.f;
    for (u32 i = 0; i < MAX_ACTORS; i++) G.actors[i].sim = -1;
    { /* T-CHARS4 debug (osk-sim): OSK_ACTOR_ENABLE=5A6CA,... spawns initially-disabled placements (MQ104 dragon) */
        const char *e = getenv("OSK_ACTOR_ENABLE");
        while (e && *e && G.force_enable_n < 8) {
            char *end = NULL;
            unsigned long v = strtoul(e, &end, 16);
            if (end == e) break;
            if (v) G.force_enable[G.force_enable_n++] = (u32)v;
            e = *end ? end + 1 : end;
        }
    }
    if (cfg->mount_paks) {
        /* actor_records.osk (F3/F4 tables only) overrides/extends records.osk. T-GLITCH2: mounted whenever present
         * (newest mount wins). It was mounted only when no pak had an 'ASCH' table yet, so with a records.osk that
         * carries the actor tables (the whole-game set, 2026-12-08) every later actor_records.osk was ignored: the
         * T-INTROVIS outfit fix never applied and townsfolk such as Carlotta walked about in the skin body. */
        mount_if("records.osk", rtab(OSK_FOURCC('A', 'C', 'H', 'R')));
        mount_opt("actor_records.osk");
        if (!osk_assets_find(rtab(OSK_FOURCC('A', 'S', 'C', 'H')), NULL)) OSK_LOGW("actor: no actor tables (actor_records.osk)");
        mount_if("anims.osk", osk_path_key(kOskAnimSets[0].skeleton));
        mount_opt("anims_turn.osk");
        mount_opt("horses.osk"); /* riding: the horse's clips and the rider's (game/ride.h) */
        mount_opt("werewolf.osk"); /* the player as a werewolf (game/beast.h) */
        mount_opt("killmoves.osk"); /* finishing moves (app_killmove.inc.h) */
        mount_opt("ragdoll.osk");
        mount_opt("tails.osk"); /* the beast races' (game/tails.h) */
        mount_opt("anims_chars4.osk"); /* T-CHARS4: creature / beast-race skeletons + clips (osk-anim builtin-list sets) */
        mount_if("actors.osk", 0);
        mount_if("actors_npc.osk", 0);
        mount_if("actors_npc_tex.osk", 0);    /* A1: every texture actors_npc.osk references (scripts/build_actor_tex.sh) */
        /* T-INTROVIS: NPC meshes + textures added after the outfit fix (ARMO slot conflicts), without rebuilding the
         * 190 MB actors_npc.osk (scripts/build_npc_fix.sh) */
        mount_opt("actors_npc_fix.osk");
        mount_opt("actors_npc_fix_tex.osk");
        /* T-CHARS4: creature bodies the base actor paks lack (bear, giant, mammoth, falmer, draugr variants, spriggan,
         * atronachs, wisps...; actor_records.osk now gives levelled creatures their own species) + their textures and
         * the few static attachments (osk-skin / osk-tex / osk-mesh over the missing paths, see BENCHMARK_RESULTS.md) */
        mount_opt("actors_chars4.osk");
        mount_opt("actors_chars4_tex.osk");
        mount_opt("actors_chars4_static.osk");
        /* the beheading's gore (neck stump, head cap: decapitated*_1.nif) without rebuilding actors_npc.osk */
        mount_opt("actors_gore.osk");
        mount_opt("actors_gore_tex.osk");
        mount_opt("actors_made.osk"); /* people only scripts make (PlaceActorAtMe) */
        mount_opt("actors_made_tex.osk");
        mount_opt("actors_made_static.osk");
        mount_opt("actors_made_static_tex.osk");
        mount_if("actors_static.osk", 0);     /* F4: weapons / shields (osk-mesh --list actors_static_needed.txt) */
        mount_if("actors_static_tex.osk", 0); /* F4: their textures (osk-mesh --textures --tex-out) */
        mount_opt("wardrobe.osk");            /* what none of the game's people wears: the player may, and who he gives it to */
        mount_opt("wardrobe_tex.osk");
        mount_if("navmesh.osk", osk_nav_cell_key(0x3C, osk_rec_grid_key(5, -11))); /* F5: navmeshes + furniture */
        mount_if("navroute.osk", osk_nav_route_key(0x3C));
    }
    G.achr = load_payload(rtab(OSK_FOURCC('A', 'C', 'H', 'R')), &G.achr_size);
    G.npca = load_payload(rtab(OSK_FOURCC('N', 'P', 'C', 'A')), &G.npca_size);
    if (osk_assets_find(rtab(OSK_FOURCC('B', 'O', 'D', 'Y')), NULL)) { /* (records format 10) */
        G.body = load_payload(rtab(OSK_FOURCC('B', 'O', 'D', 'Y')), &G.body_size);
        G.persons = G.body ? (OskActorPerson *)calloc(G.cfg.max_actors, sizeof(OskActorPerson)) : NULL;
        if (G.persons) G.tracked += sizeof(OskActorPerson) * G.cfg.max_actors;
    }
    if (osk_assets_find(rtab(OSK_FOURCC('A', 'S', 'K', 'N')), NULL)) G.askn = load_payload(rtab(OSK_FOURCC('A', 'S', 'K', 'N')), &G.askn_size);
    G.actc = load_actc(cfg->world_form_id, &G.actc_size);
    G.actc_world = G.actc ? cfg->world_form_id : 0;
    G.actc_int = load_actc(0, &G.actc_int_size);
    G.loc.world = cfg->world_form_id;
    if (!G.achr || !G.npca || (!G.actc && !G.actc_int)) {
        OSK_LOGW("actor: actor tables missing (ACHR %p NPCA %p ACTC %p): no actors", G.achr, G.npca, G.actc);
        return OSK_OK;
    }
    if (osk_assets_find(osk_path_key(OSK_RAGDOLL_KEY_PATH), NULL)) {
        u32 size = 0;
        const OskRagdollHeader *h = (const OskRagdollHeader *)(G.rag_data = load_payload(osk_path_key(OSK_RAGDOLL_KEY_PATH), &size));
        G.rags = (OskRagdoll *)calloc(MAX_RAGS, sizeof(OskRagdoll));
        if (!h || !G.rags || size < sizeof *h || h->magic != OSK_RAGDOLL_MAGIC || h->version != OSK_RAGDOLL_VERSION ||
            sizeof *h + (u64)h->def_count * sizeof(OskRagdollDef) + (u64)h->body_count * sizeof(OskRagdollBody) > size) {
            free(G.rag_data);
            G.rag_data = NULL;
        } else {
            G.tracked += sizeof(OskRagdoll) * MAX_RAGS;
            OSK_LOGI("actor: ragdolls of %u skeletons", (unsigned)h->def_count);
            u32 psize = 0;
            G.rag_poses = load_payload(osk_path_key(OSK_RAGDOLL_POSES_KEY_PATH), &psize); /* (an install converted before 1.4 has none) */
            if (!osk_ragdoll_poses_ok(G.rag_poses, psize)) free(G.rag_poses), G.rag_poses = NULL;
        }
    }
    G.pack = load_payload(rtab(OSK_FOURCC('P', 'A', 'C', 'K')), &G.pack_size);
    G.asch = load_payload(rtab(OSK_FOURCC('A', 'S', 'C', 'H')), &G.asch_size);
    G.ador = load_payload(rtab(OSK_FOURCC('A', 'D', 'O', 'R')), &G.ador_size);
    G.atta = load_payload(rtab(OSK_FOURCC('A', 'T', 'T', 'A')), &G.atta_size);
    G.aobj = load_payload(rtab(OSK_FOURCC('A', 'O', 'B', 'J')), &G.aobj_size);
    if (!G.pack || !G.asch) {
        OSK_LOGW("actor: no package tables (PACK %p ASCH %p): actors stay at their placements", G.pack, G.asch);
        free(G.pack); free(G.asch); G.pack = G.asch = NULL;
    }
    G.sched.pack = G.pack;
    G.sched.asch = G.asch;
    G.sched.ador = G.ador;
    G.hour = 12.f;
    G.dow = G.cfg.start_day_of_week % 7;
    G.heap_mem = malloc(SKIN_HEAP_BYTES);
    G.model_mem = (OskAnimMat34 *)malloc(sizeof(OskAnimMat34) * MAX_BONES * G.cfg.max_actors + 16);
    G.pal_cache_mem = (OskAnimMat34 *)malloc(sizeof(OskAnimMat34) * ACTOR_PAL_CACHE_CAP * G.cfg.max_actors + 16);
    G.poses = (OskAnimPose *)malloc(sizeof(OskAnimPose) * 2 * MAX_JOBS + 16);
    G.scratch_model = (OskAnimMat34 *)malloc(sizeof(OskAnimMat34) * MAX_BONES + 16);
    G.anim_list = (u16 *)malloc(sizeof(u16) * G.cfg.max_actors + 16);
    G.fades = (Fade *)malloc(sizeof(Fade) * FADES); /* (without them poses cut) */
    if (G.fades) G.tracked += sizeof(Fade) * FADES;
    if (!G.heap_mem || !G.model_mem || !G.poses || !G.scratch_model || !G.anim_list) { OSK_LOGE("actor: out of memory"); return OSK_ERR_NOMEM; }
    G.heap = osk_heap_create(G.heap_mem, SKIN_HEAP_BYTES);
    G.tracked += SKIN_HEAP_BYTES + sizeof(OskAnimMat34) * MAX_BONES * (G.cfg.max_actors + 1) + sizeof(OskAnimPose) * 2 * MAX_JOBS;
    for (u32 i = 0; i < G.cfg.max_actors; i++) G.actors[i].model = G.model_mem + (size_t)i * MAX_BONES;
    if (G.pal_cache_mem) {
        G.tracked += sizeof(OskAnimMat34) * ACTOR_PAL_CACHE_CAP * G.cfg.max_actors;
        for (u32 i = 0; i < G.cfg.max_actors; i++) G.actors[i].pal_cache = G.pal_cache_mem + (size_t)i * ACTOR_PAL_CACHE_CAP;
    }
    if (G.rag_data) { /* each actor's last pose of its ragdoll bones; the heads a beheading cuts loose */
        G.rag_hist_mem = (f32(*)[12])calloc((size_t)G.cfg.max_actors * RAG_HIST, sizeof *G.rag_hist_mem);
        G.sever_mem = (OskAnimMat34 *)malloc(sizeof(OskAnimMat34) * MAX_BONES * SEVER_MAX + 16);
        if (G.rag_hist_mem) {
            G.tracked += sizeof *G.rag_hist_mem * G.cfg.max_actors * RAG_HIST;
            for (u32 i = 0; i < G.cfg.max_actors; i++) G.actors[i].rag_hist = G.rag_hist_mem + (size_t)i * RAG_HIST;
        }
        if (G.sever_mem) {
            G.tracked += sizeof(OskAnimMat34) * MAX_BONES * SEVER_MAX;
            for (u32 i = 0; i < SEVER_MAX; i++) G.sever[i].model0 = G.sever_mem + (size_t)i * MAX_BONES;
        }
    }
    for (u32 j = 0; j < MAX_JOBS; j++) { G.batches[j].pa = &G.poses[2 * j]; G.batches[j].pb = &G.poses[2 * j + 1]; }
    /* index the placements of this world + interiors, load the animation sets they need */
    u32 set_n[MAX_SETS] = {0}, rej_n = 0, rej_cnt[16] = {0};
    u64 rej_key[16] = {0};
    const void *tabs[2] = {G.actc, G.actc_int};
    for (int t = 0; t < 2; t++) {
        if (!tabs[t]) continue;
        const OskRecTableHeader *ch = (const OskRecTableHeader *)tabs[t];
        const OskRecList *rows = (const OskRecList *)((const u8 *)tabs[t] + ch->rows_offset);
        for (u32 c = 0; c < ch->count; c++) {
            const u32 *ids = osk_rec_list(tabs[t], rows[c], 1);
            for (u32 k = 0; k < rows[c].count; k++) {
                const OskRecActorRef *r = achr_row(ids[k]);
                if (!r) continue;
                if (t == 0) G.stats.placements_world++;
                const OskRecNpcLook *L = (r->flags & OSK_ACTOR_F_HAS_LOOK) ? look_or_body(r->npc) : NULL;
                int si = L ? set_for(L->skeleton_hkx_key, 1) : -1;
                if (si >= 0) { set_n[si]++; continue; }
                G.stats.spawn_rejected_no_skeleton++;
                u64 rk = L ? L->skeleton_hkx_key : 0; /* T-CHARS4: which skeletons are still missing */
                u32 j = 0;
                while (j < rej_n && rej_key[j] != rk) j++;
                if (j == rej_n && rej_n < 16) rej_key[rej_n++] = rk;
                if (j < rej_n) rej_cnt[j]++;
            }
        }
    }
    if (G.asch) sims_init();
    armor_map_build(); /* A1: NPC armour ratings (records 'ARMO') */
    { /* F5: navigation (navmesh.osk); without it actors walk straight as before */
        OskNavConfig nc;
        osk_nav_default_config(&nc);
        G.nav_ok = osk_nav_init(&nc) == OSK_OK;
        if (G.nav_ok) osk_nav_set_location(G.loc.world, G.loc.cell);
    }
    /* (actc_int, pack, asch, ador, atta: already counted by load_payload; F4 added them a second time) */
    osk_mem_track(OSK_MEM_ACTORS, (ptrdiff_t)G.tracked);
    G.ok = 1;
    G.sun_probe_on = 1; /* T-CHARS3 */
    G.last_eval_hour = -100.f; /* first update evaluates every schedule */
    { /* T-CHARS4: placements per set (world + interiors) and the skeletons still without a set */
        char line[2048];
        u32 o = 0;
        for (u32 i = 0; i < G.set_count && o + 96 < sizeof line; i++) {
            if (!(G.sets[i].ok || G.sets[i].lazy) || !G.sets[i].desc) continue;
            const char *sk = G.sets[i].desc->skeleton, *nm = strstr(sk, "actors/");
            nm = nm ? nm + 7 : sk;
            const char *e = strstr(nm, "/character assets");
            if (!e) e = strchr(nm, '/');
            int len = e ? (int)(e - nm) : (int)strlen(nm);
            const char *leaf = strrchr(sk, '/');
            o += (u32)snprintf(line + o, sizeof line - o, " %.*s%s%s=%u", len, nm, leaf && strcmp(leaf, "/skeleton.hkx") ? ":" : "",
                               leaf && strcmp(leaf, "/skeleton.hkx") ? leaf + 1 : "", set_n[i]);
        }
        OSK_LOGI("actor: placements per anim set:%s", line);
        for (u32 j = 0; j < rej_n; j++)
            OSK_LOGW("actor: %u placements without an anim set (skeleton key %016llx%s)", rej_cnt[j], (unsigned long long)rej_key[j],
                     rej_key[j] ? "" : ", no look");
    }
    u32 sets_ok = 0, sets_bytes = 0;
    for (u32 i = 0; i < G.set_count; i++) sets_ok += G.sets[i].ok, sets_bytes += G.sets[i].ok ? G.sets[i].bytes : 0;
    OSK_LOGI("actor: %u placements in world %08x, %u anim sets (%u KB clips + skeletons), %u without skeleton/clips, %u scheduled, %u KB",
             G.stats.placements_world, (unsigned)cfg->world_form_id, sets_ok, sets_bytes >> 10, G.stats.spawn_rejected_no_skeleton,
             G.stats.sched_actors, (unsigned)(G.tracked >> 10));
    return OSK_OK;
}

void osk_actors_shutdown(void) {
    skin_cancel_pending(); /* drain in-flight skin header/payload reads before freeing G.heap_mem or zeroing G */
    set_cancel_pending();  /* drain in-flight on-demand anim set reads before zeroing G.set_reads */
    if (G.ok) {
        for (u32 i = 0; i < G.cfg.max_actors; i++)
            if (G.actors[i].active) G.actors[i].q_moved = 0, actor_release(&G.actors[i]);
    }
    for (u32 i = 0; i < G.set_count; i++) set_free_clips(&G.sets[i]);
    osk_tails_shutdown();
    free(G.body); free(G.persons); free(G.askn);
    free(G.achr); free(G.npca); free(G.actc); free(G.actc_int);
    free(G.pack); free(G.asch); free(G.ador); free(G.atta); free(G.aobj); free(G.sims);
    furn_cancel_pending(1); /* T-P3: wait for in-flight clip reads (their callbacks write into G.sets[].furn) */
    furn_unload_all();
    for (u32 i = 0; i < G.set_count; i++) {
        for (int u = 0; G.sets[i].furn && u < FU_COUNT; u++) free(G.sets[i].furn[u]);
        free(G.sets[i].furn), free(G.sets[i].gait), free(G.sets[i].atk), free(G.sets[i].ride), free(G.sets[i].beast);
    }
    if (G.nav_ok) osk_nav_shutdown();
    free(G.rag_hist_mem); free(G.sever_mem); free(G.rags); free(G.rag_data); free(G.rag_poses);
    free(G.heap_mem); free(G.model_mem); free(G.pal_cache_mem); free(G.poses); free(G.fades); free(G.scratch_model); free(G.armor_map); free(G.anim_list);
    if (G.tracked) osk_mem_track(OSK_MEM_ACTORS, -(ptrdiff_t)G.tracked);
    memset(&G, 0, sizeof G);
}

/* People who came with the place and wait for the clips of the seat or bed they are in: the loading screen waits with them. */
void osk_actors_set_curtain(int down) { G.curtain = down != 0; }
u32 osk_actors_arriving(void) {
    u32 n = 0;
    for (u32 i = 0; G.ok && i < G.cfg.max_actors; i++) {
        const Actor *a = &G.actors[i];
        n += a->active && a->fresh_t > 0.f && a->fresh_tried & 8 && a->furn_state == FS_NONE;
        n += a->active && rag_unseen(a) && a->dist < RAG_NEAR;
    }
    return n;
}
void osk_actors_set_game_time(f32 hour, u32 day) {
    const f32 on = ((f32)day - (f32)G.day) * 24.f + hour - G.hour;
    if (G.time_forced && (on > 0.25f || on < -0.001f)) { /* he waited, slept, travelled: whose day went on meanwhile is there already */
        G.jumped = G.frame;
        for (u32 i = 0; G.ok && i < G.cfg.max_actors; i++) if (G.actors[i].active) G.actors[i].sched_t = 0.f;
    }
    G.time_forced = 1;
    G.hour = hour;
    G.day = day;
    G.dow = (int)((day + (u32)G.cfg.start_day_of_week) % 7u);
}
void osk_actors_set_player_level(u32 level) {
    G.player_level = level ? level : 1u;
}

void osk_actors_set_location(u32 world, u32 interior_cell) {
    G.loc_forced = 1;
    OskSchedLoc l = {world, world ? 0u : interior_cell};
    if (G.ok) set_location(l);
    else G.loc = l;
}

void osk_actors_set_event_callback(OskActorEventFn fn, void *user) {
    G.event_fn = fn;
    G.event_user = user;
}

/* T-CHARS3: sun visibility of a visible exterior actor. Two collision rays towards the sun (head and chest height)
 * every SUN_PROBE_FRAMES frames (staggered by slot); both blocked = shade, one = half (an awning edge). The value eases at
 * SUN_FADE_RATE per second so walking out of a shadow takes ~0.3 s, like a shadow edge sweeping over the body.
 * Interiors keep 1: the cell's directional light has no shadows in Skyrim either. A/B: osk_actors_set_sun_probe(0). */
#define SUN_PROBE_FRAMES 6u
#define SUN_PROBE_LEN 4096.f
#define SUN_FADE_RATE 3.f
static void sun_probe(Actor *a, const OskFrameView *v, const OskCollisionWorld *col, u32 slot, f32 dt) {
    if (!G.sun_probe_on || !col || v->interior || v->sun_dir[2] <= 0.02f) {
        a->sun_vis = a->sun_target = 1.f;
        a->sun_was_vis = 0;
        return;
    }
    if (!a->visible) {
        a->sun_was_vis = 0;
        return;
    }
    const int just_entered = !a->sun_was_vis;
    a->sun_was_vis = 1;
    if (a->sun_vis < 0.f || just_entered || ((G.frame + slot) % SUN_PROBE_FRAMES) == 0) {
        const f32 top = (a->cap_top > 1.f ? a->cap_top : 120.f) * a->scale;
        static const f32 k_h[2] = {0.92f, 0.70f}; /* eyes, chest */
        u32 hits = 0;
        for (int k = 0; k < 2; k++) {
            f32 o[3] = {a->pos[0], a->pos[1], a->pos[2] + top * k_h[k]};
            OskRayHit hit;
            hits += (u32)osk_collision_raycast(col, o, v->sun_dir, SUN_PROBE_LEN, &hit);
        }
        a->sun_hits = (u8)hits;
        a->sun_probe_n++;
        a->sun_target = hits == 0 ? 1.f : hits == 1 ? 0.5f : 0.f;
        G.stats.sun_rays += 2;
        if (a->sun_vis < 0.f || just_entered) a->sun_vis = a->sun_target;
    }
    a->sun_vis = approach(a->sun_vis, a->sun_target, dt * SUN_FADE_RATE);
}

/* A fish after somebody goes up or down to him. */
static void fish_step(Actor *a, f32 dt) {
    int ok = 0;
    f32 w;
    if (a->combat_reach <= 0.f || a->combat_dead || a->rag || !G.col || !osk_collision_water_height(G.col, a->pos, &w)) return;
    const f32 g = ground_any(G.col, a->pos[0], a->pos[1], a->pos[2] - a->hover, &ok);
    if (!ok) return;
    const f32 most = w - FISH_UNDER, to = fmaxf(fminf(a->combat_target[2] + 40.f, most), g + 8.f), up = to - a->pos[2];
    a->pos[2] += up > SWIM_RISE * dt ? SWIM_RISE * dt : up < -SWIM_RISE * dt ? -SWIM_RISE * dt : up;
    if (a->pos[2] > most) a->pos[2] = most;
    a->hover = fmaxf(a->pos[2] - g, 1.f);
}
/* Who is in water too deep to stand floats up to where his head is out, and swims (ground_of keeps him there). */
static void swim_step(Actor *a, f32 dt) {
    AnimSet *S = &G.sets[a->set];
    if (S->set_flags & OSK_ASET_SWIM) { fish_step(a, dt); return; }
    swim_blend(a, S, dt);
    if (!a->swimming && ((G.frame + a->ref_id) & 7u)) return; /* dry land: looked at every 8th frame */
    const int was = a->swimming;
    f32 w;
    a->swimming = 0;
    if (!G.col || a->combat_dead || a->rag || a->furn_state || a->q_dir >= 2 || a->hover != 0.f || !swims(S) ||
        !osk_collision_water_height(G.col, a->pos, &w)) return;
    const f32 up = w - swim_depth(a) - a->pos[2];
    if (up < (was ? -8.f : -0.5f)) return;
    a->swimming = 1, a->fall_v = 0.f;
    if (up > 0.f) a->pos[2] += !a->visible || up < SWIM_RISE * dt ? up : SWIM_RISE * dt;
    G.stats.swimming++;
}

/* FootIK, main thread: which actors get it this frame (the IK_MAX nearest visible standing humanoids within IK_RADIUS),
 * and the ground under each of their feet (from the last pose). Others ease back to the clip. */
static int ik_eligible(const Actor *a) {
    const AnimSet *S = &G.sets[a->set];
    const int has_ik = (S->ik_ok && (S->set_flags & OSK_ASET_HUMAN)) || (S->qik_ok && S->quadruped);
    return has_ik && a->model_valid && a->visible && a->dist < IK_RADIUS &&
           !a->combat_dead && !a->rag && !a->collapse && !a->furn_state && a->hover == 0.f && a->kb_t <= 0.f &&
           !(a->q_dir == 2 || a->q_dir == 3) && !a->bl_on && a->on_terrain && !a->swimming && !a->km_on && !a->up_clip;
}
static int s_ik_on = 1;
void osk_actors_set_foot_ik(int on) { s_ik_on = on ? 1 : 0; }
static void ik_select(void) {
    Actor *best[IK_MAX];
    u32 nb = 0;
    for (u32 i = 0; i < G.cfg.max_actors; i++) {
        Actor *a = &G.actors[i];
        a->ik_sel = 0;
        if (!s_ik_on || !a->active || !ik_eligible(a)) continue;
        u32 k = nb < IK_MAX ? nb++ : IK_MAX;
        if (k == IK_MAX && a->dist >= best[IK_MAX - 1]->dist) continue;
        if (k == IK_MAX) k = IK_MAX - 1;
        while (k && best[k - 1]->dist > a->dist) { best[k] = best[k - 1]; k--; }
        best[k] = a;
    }
    for (u32 k = 0; k < nb; k++) best[k]->ik_sel = 1;
    G.stats.foot_ik = nb;
}
static void foot_probe(Actor *a, const OskCollisionWorld *col, f32 dt) {
    const AnimSet *S = &G.sets[a->set];
    if (!a->ik_sel && !a->ik_ease_out && a->ik_dz[0] == 0.f && a->ik_dz[1] == 0.f && a->ik_pelvis_dz == 0.f &&
        a->ik_n[0][2] >= 0.9999f && a->ik_n[1][2] >= 0.9999f && !S->qik_ok)
        return;
    static f32 s_ik_dt = -1.f, s_asc_rate = 1.f, s_desc_rate = 1.f, s_pelvis_rate = 1.f;
    const f32 step_scale = dt * 60.f;
    if (a->ik_sel && dt != s_ik_dt) {
        s_ik_dt = dt;
        f32 r0 = 1.f - powf(1.f - IK_GROUND_ASC_GAIN, step_scale);
        f32 r1 = 1.f - powf(1.f - IK_GROUND_DESC_GAIN, step_scale);
        f32 r2 = 1.f - powf(1.f - IK_PELVIS_DAMPING, step_scale);
        s_asc_rate = r0 > 1.f ? 1.f : r0;
        s_desc_rate = r1 > 1.f ? 1.f : r1;
        s_pelvis_rate = r2 > 1.f ? 1.f : r2;
    }
    f32 want[2] = {0.f, 0.f}, n[2][3] = {{0, 0, 1}, {0, 0, 1}};
    f32 want_pelvis = 0.f;
    if (a->ik_sel && col && S->ik_ok) {
        /* Skyrim LE FootIK stays active during locomotion (standing, walking, running),
         * smoothed with fGroundAscendingGain / fGroundDescendingGain and fPelvisOffsetDamping. */
        a->ik_ease_out = IK_EASE_OUT_FRAMES;
        f32 W[12];
        actor_world(a, W);
        const f32 inv = a->scale > 1e-3f ? 1.f / a->scale : 1.f;
        for (int k = 0; k < 2; k++) {
            const f32 *fm = a->model[S->ik_foot[k]];
            const f32 wx = W[0] * fm[3] + W[1] * fm[7] + W[2] * fm[11] + W[3];
            const f32 wy = W[4] * fm[3] + W[5] * fm[7] + W[6] * fm[11] + W[7];
            OskRayHit hit;
            if (!ground_ray(col, wx, wy, a->pos[2] + ACTOR_STEP_HEIGHT, 2.f * ACTOR_STEP_HEIGHT + 8.f, &hit)) continue;
            floor_under(col, wx, wy, a->pos[2], &hit);
            f32 dz = (hit.point[2] - a->pos[2]) * inv;
            dz = dz > IK_MAX_DZ ? IK_MAX_DZ : dz < -IK_MAX_DZ ? -IK_MAX_DZ : dz;
            want[k] = dz;
            /* world normal into the actor's frame: transpose of actor_world's rotation (scale removed by ik_norm) */
            for (int c = 0; c < 3; c++) n[k][c] = W[c] * hit.normal[0] + W[4 + c] * hit.normal[1] + W[8 + c] * hit.normal[2];
            ik_norm(n[k]);
        }
        const f32 lo = want[0] < want[1] ? want[0] : want[1];
        const f32 hi = want[0] > want[1] ? want[0] : want[1];
        if (lo < 0.f) {
            /* fPelvisUpDownBias = 0.75: bias pelvis 75% toward lower foot so lower leg reaches without hyperextension */
            const f32 biased = lo * IK_PELVIS_UP_DOWN_BIAS + hi * (1.f - IK_PELVIS_UP_DOWN_BIAS);
            want_pelvis = hi > 0.f ? (biased < lo ? lo : biased > 0.f ? 0.f : biased) : lo;
        } else {
            want_pelvis = (1.f - IK_PELVIS_UP_DOWN_BIAS) * lo;
        }
    } else if (a->ik_sel && col && S->qik_ok) {
        /* Quadruped 4-leg ground probe (FL, FR, RL, RR) for nearby visible mounts/creatures only. */
        a->ik_ease_out = IK_EASE_OUT_FRAMES;
        f32 W[12];
        actor_world(a, W);
        const f32 inv = a->scale > 1e-3f ? 1.f / a->scale : 1.f;
        f32 qwant[4] = {0.f, 0.f, 0.f, 0.f};
        f32 qlo = 0.f;
        for (int l = 0; l < 4; l++) {
            const f32 *fm = a->model[S->qik_leg[l][2]];
            const f32 wx = W[0] * fm[3] + W[1] * fm[7] + W[2] * fm[11] + W[3];
            const f32 wy = W[4] * fm[3] + W[5] * fm[7] + W[6] * fm[11] + W[7];
            OskRayHit hit;
            if (!ground_ray(col, wx, wy, a->pos[2] + ACTOR_STEP_HEIGHT, 2.f * ACTOR_STEP_HEIGHT + 8.f, &hit)) continue;
            floor_under(col, wx, wy, a->pos[2], &hit);
            f32 dz = (hit.point[2] - a->pos[2]) * inv;
            dz = dz > IK_MAX_DZ ? IK_MAX_DZ : dz < -IK_MAX_DZ ? -IK_MAX_DZ : dz;
            qwant[l] = dz;
            if (dz < qlo) qlo = dz;
        }
        want_pelvis = qlo * IK_PELVIS_UP_DOWN_BIAS;
        for (int l = 0; l < 4; l++) {
            const f32 rate = qwant[l] >= a->qik_dz[l] ? s_asc_rate : s_desc_rate;
            a->qik_dz[l] += (qwant[l] - a->qik_dz[l]) * rate;
        }
    } else if (S->qik_ok) {
        for (int l = 0; l < 4; l++) {
            a->qik_dz[l] *= fmaxf(0.f, 1.f - dt * 6.f);
            if (fabsf(a->qik_dz[l]) < 0.05f) a->qik_dz[l] = 0.f;
        }
    }
    /* Framerate-independent: the Skyrim gains are per 60 Hz update, so over dt the remaining error shrinks by
     * (1 - gain)^(dt * 60) (was gain * dt * 60: twice as stiff per second at 30 fps as at 60, and snapping at 1.0
     * below 24 fps). The ease-out counts 60 Hz updates the same way. */
    f32 ease_rate = 1.f;
    if (!a->ik_sel) {
        if (a->ik_ease_out > 0) {
            u32 steps = (u32)(step_scale + 0.5f);
            if (steps < 1u) steps = 1u;
            ease_rate = steps >= a->ik_ease_out ? 1.f : (f32)steps / (f32)a->ik_ease_out;
            a->ik_ease_out = (u8)(steps >= a->ik_ease_out ? 0u : a->ik_ease_out - steps);
        }
    }
    for (int k = 0; k < 2; k++) {
        const f32 rate = a->ik_sel ? (want[k] >= a->ik_dz[k] ? s_asc_rate : s_desc_rate) : ease_rate;
        a->ik_dz[k] += (want[k] - a->ik_dz[k]) * rate;
        if (fabsf(a->ik_dz[k]) < 0.05f && want[k] == 0.f) a->ik_dz[k] = 0.f;
        for (int c = 0; c < 3; c++) a->ik_n[k][c] += (n[k][c] - a->ik_n[k][c]) * rate;
        if (a->ik_n[k][2] < 0.5f) a->ik_n[k][0] = a->ik_n[k][1] = 0.f, a->ik_n[k][2] = 1.f;
    }
    {
        const f32 prate = a->ik_sel ? s_pelvis_rate : ease_rate;
        a->ik_pelvis_dz += (want_pelvis - a->ik_pelvis_dz) * prate;
        if (fabsf(a->ik_pelvis_dz) < 0.05f && want_pelvis == 0.f) a->ik_pelvis_dz = 0.f;
    }
}

/* Quadruped terrain slope pitching (fQuadrupedPitchMult = 10.0): aligns horses/wolves/bears/deer to roads & hills. */
static void quadruped_pitch_update(Actor *a, const OskCollisionWorld *col, f32 dt) {
    const AnimSet *S = &G.sets[a->set];
    if (!S->quadruped) return;
    f32 target_pitch = 0.f;
    if (col && a->visible && a->dist < 2500.f && !a->combat_dead && !a->rag && !a->collapse && a->hover == 0.f && !a->swimming) {
        f32 gz = 0.f, n[3] = {0.f, 0.f, 1.f};
        int have_n = 0;
        if (osk_collision_terrain_height(col, a->pos[0], a->pos[1], &gz, n) && fabsf(a->pos[2] - gz) < 40.f) {
            have_n = 1;
        } else if (a->dist < 1500.f && ((G.frame + (u32)(a - G.actors)) & 1u) == 0u) {
            OskRayHit hit;
            if (ground_ray(col, a->pos[0], a->pos[1], a->pos[2] + 40.f, 80.f, &hit)) {
                memcpy(n, hit.normal, sizeof n);
                have_n = 1;
            }
        } else {
            return;
        }
        if (have_n && n[2] > 0.25f) {
            const f32 fx = sinf(a->heading), fy = cosf(a->heading);
            target_pitch = atan2f(-(fx * n[0] + fy * n[1]), n[2]);
            if (target_pitch > QUADRUPED_PITCH_MAX) target_pitch = QUADRUPED_PITCH_MAX;
            else if (target_pitch < -QUADRUPED_PITCH_MAX) target_pitch = -QUADRUPED_PITCH_MAX;
        }
    }
    f32 alpha = dt * QUADRUPED_PITCH_MULT;
    if (alpha > 1.f) alpha = 1.f;
    a->lean[0] += (target_pitch - a->lean[0]) * alpha;
    if (fabsf(a->lean[0]) < 1e-4f && target_pitch == 0.f) a->lean[0] = 0.f;
    a->lean[1] = 0.f;
}

void osk_actors_set_sun_probe(int on) { G.sun_probe_on = on ? 1 : 0; }

/* ---- T-CHARS3 head tracking. Who an NPC looks at, by priority: a script override (Actor.SetHeadTracking off,
 * SetLookAt), its combat target, its dialogue partner, whom it addresses with a scene line, a nearby actor speaking a
 * scene line, the player when it was told to face him (MODE_FACE), and otherwise the player when he is close and in
 * front, on natural attention phases (looks for a few seconds, looks away, looks again). Limits: the head + neck turn up
 * to 70 deg, a target more than 110 deg off the body's front is dropped (no owl heads), pitch +26 / -34 deg; the turn is
 * eased and speed-limited. Constants are our own estimates (the game's values were not read). */
#define LOOK_EYE_Z 112.f      /* player eye above his feet */
#define LOOK_YAW_MAX 1.22f    /* 70 deg */
#define LOOK_YAW_DROP 1.92f   /* 110 deg */
#define LOOK_PITCH_UP 0.45f
#define LOOK_PITCH_DOWN 0.60f
#define LOOK_PLAYER_DIST 330.f
#define LOOK_SCENE_DIST 520.f
#define LOOK_SPEED 2.6f       /* rad/s */
#define LOOK_PLAYER_REF 0x14u

static Actor *find_actor(u32 ref);

static int look_override(u32 ref) {
    for (u32 i = 0; i < G.look_ovr_n; i++)
        if (G.look_ovr[i].ref == ref) return (int)i;
    return -1;
}

static void head_pos(const Actor *a, f32 out[3]) {
    if (riding_clip(a) && a->model_valid && G.sets[a->set].head_bone >= 0) { /* a cart's clip has him far from the root */
        const f32 *m = a->model[G.sets[a->set].head_bone];
        f32 r[9];
        osk_refr_rot3(a->q_anchor_rot, r);
        for (int k = 0; k < 3; k++)
            out[k] = a->pos[k] + (r[k * 3] * m[3] + r[k * 3 + 1] * m[7] + r[k * 3 + 2] * m[11]) * a->scale;
        return;
    }
    out[0] = a->pos[0];
    out[1] = a->pos[1];
    out[2] = a->pos[2] + (a->cap_top > 1.f ? a->cap_top : 120.f) * a->scale * 0.93f;
}

/* Picks the look target; 1 + world point (eye / head height) when there is one. */
static int look_pick(Actor *a, const f32 player[3], f32 player_dz, const Actor *const *spk, int nspk, f32 dt, f32 t[3],
                     u32 *tref) {
    const f32 pe[3] = {player[0], player[1], player[2] + player_dz};
    *tref = 0;
    int o = G.look_ovr_n ? look_override(a->ref_id) : -1;
    if (o >= 0 && G.look_ovr[o].off) return 0;
    if (o >= 0 && G.look_ovr[o].has_target) {
        u32 r = G.look_ovr[o].target;
        const Actor *b = r == LOOK_PLAYER_REF ? NULL : find_actor(r);
        *tref = r;
        if (r == LOOK_PLAYER_REF) { memcpy(t, pe, sizeof pe); return 1; }
        if (b) { head_pos(b, t); return 1; }
        if (G.look_ovr[o].has_pos) { memcpy(t, G.look_ovr[o].pos, 12); return 1; }
        return 0;
    }
    if (a->combat) {
        if (a->combat_reach <= 0.f) return 0;
        t[0] = a->combat_target[0]; t[1] = a->combat_target[1]; t[2] = a->combat_target[2] + LOOK_EYE_Z * 0.9f;
        *tref = LOOK_PLAYER_REF;
        return 1;
    }
    if (a->talking) {
        t[0] = G.talk_listener[0]; t[1] = G.talk_listener[1]; t[2] = G.talk_listener[2] + player_dz;
        *tref = LOOK_PLAYER_REF;
        return 1;
    }
    int in_scene = 0;
    for (u32 k = 0; k < G.scene_look_n; k++) { /* the scene says whom to look at (SCEN action headtrack target) */
        if (G.scene_look[k].ref != a->ref_id) continue;
        const u32 r = G.scene_look[k].target;
        in_scene = 1;
        if (!r) break; /* in a scene, no target: lines only */
        if (r == LOOK_PLAYER_REF) { memcpy(t, pe, sizeof pe); *tref = r; G.stats.scene_looks++; return 1; }
        const Actor *b = find_actor(r);
        if (b) { head_pos(b, t); *tref = r; G.stats.scene_looks++; return 1; }
        break; /* the target is not a loaded actor: heuristics */
    }
    if (a->speak_t > 0.f) { /* speaking a scene line: at the one addressed (picked when the line started) */
        OSK_APPROX("headtrack.speaker_nearest_addressee");
        if (a->speak_to == LOOK_PLAYER_REF) { memcpy(t, pe, sizeof pe); *tref = LOOK_PLAYER_REF; return 1; }
        const Actor *b = a->speak_to ? find_actor(a->speak_to) : NULL;
        if (b) { head_pos(b, t); *tref = b->ref_id; return 1; }
    }
    const Actor *best = NULL; /* listening: the nearest actor speaking a scene line */
    f32 bd = LOOK_SCENE_DIST * LOOK_SCENE_DIST;
    f32 ah[3], bh[3];
    head_pos(a, ah);
    for (int k = 0; k < nspk; k++) {
        if (spk[k] == a) continue;
        head_pos(spk[k], bh);
        f32 dx = bh[0] - ah[0], dy = bh[1] - ah[1], d = dx * dx + dy * dy;
        if (d < bd && fabsf(bh[2] - ah[2]) < 256.f) bd = d, best = spk[k];
    }
    if (best) { head_pos(best, t); *tref = best->ref_id; OSK_APPROX("headtrack.nearest_speaker"); return 1; }
    if (in_scene) return 0; /* a scene actor looks where its scene says, not about */
    /* Cart riders gently glance at the nearby player (e.g. Ralof facing the prisoner on the Helgen cart). */
    if (riding_clip(a)) {
        f32 ah[3];
        head_pos(a, ah);
        f32 cdx = pe[0] - ah[0], cdy = pe[1] - ah[1];
        if (cdx * cdx + cdy * cdy < 220.f * 220.f && fabsf(pe[2] - ah[2]) < 140.f) {
            OSK_APPROX("headtrack.cart_glance_220u");
            memcpy(t, pe, sizeof pe);
            *tref = LOOK_PLAYER_REF;
            return 1;
        }
        return 0;
    }
    if (a->mode == MODE_FACE) { memcpy(t, pe, sizeof pe); *tref = LOOK_PLAYER_REF; return 1; }
    /* the player close by and in front: attention phases */
    f32 dx = player[0] - a->pos[0], dy = player[1] - a->pos[1];
    f32 rel = wrap_pi(atan2f(dx, dy) - a->heading);
    int near = dx * dx + dy * dy < LOOK_PLAYER_DIST * LOOK_PLAYER_DIST && fabsf(player[2] - a->pos[2]) < 200.f &&
               fabsf(rel) < LOOK_YAW_DROP;
    if (!near) { a->look_attn = 0; a->look_attn_t = 0.f; return 0; }
    if ((a->look_attn_t -= dt) <= 0.f) { /* first frame in range starts a look */
        a->look_attn ^= 1;
        a->look_attn_t = a->look_attn ? 3.f + 5.f * rng_f(&a->rng) : 2.f + 4.f * rng_f(&a->rng);
    }
    if (!a->look_attn) return 0;
    memcpy(t, pe, sizeof pe);
    *tref = LOOK_PLAYER_REF;
    return 1;
}

static void head_track(Actor *a, const f32 player[3], f32 player_dz, const Actor *const *spk, int nspk, f32 dt) {
    const AnimSet *S = &G.sets[a->set];
    if (a->speak_t > 0.f) a->speak_t -= dt;
    int lying = a->furn_state >= FS_ENTER && (a->furn_use == FU_BED_LEFT || a->furn_use == FU_BED_RIGHT ||
                                               a->furn_use == FU_BEDROLL);
    f32 t[3];
    u32 tref = 0;
    int look = !a->combat_dead && !lying && S->head_bone >= 0 && a->dist < 3000.f &&
               look_pick(a, player, player_dz, spk, nspk, dt, t, &tref);
    if (look) {
        f32 h[3];
        head_pos(a, h);
        f32 dx = t[0] - h[0], dy = t[1] - h[1], dz = t[2] - h[2], dxy = sqrtf(dx * dx + dy * dy);
        f32 rel = wrap_pi(atan2f(dx, dy) - a->heading);
        if (riding_clip(a)) { /* in the clip's own frame, from where it has his head */
            f32 r[9], l[3], d[3] = {dx, dy, dz};
            osk_refr_rot3(a->q_anchor_rot, r);
            for (int k = 0; k < 3; k++) l[k] = r[k] * d[0] + r[3 + k] * d[1] + r[6 + k] * d[2];
            rel = wrap_pi(atan2f(l[0], l[1]) - a->look_body);
            if (fabsf(rel) > LOOK_YAW_DROP || dxy < 8.f || !a->model_valid) look = 0;
            else {
                a->look_yaw = wrap_pi(a->look_body + clampf(rel, -LOOK_YAW_MAX, LOOK_YAW_MAX) - a->look_base[0]);
                a->look_pitch = clampf(atan2f(l[2], sqrtf(l[0] * l[0] + l[1] * l[1])), -LOOK_PITCH_DOWN, LOOK_PITCH_UP) - a->look_base[1];
            }
        } else if (fabsf(rel) > LOOK_YAW_DROP || dxy < 8.f) look = 0; /* behind the shoulder / on top of it */
        else {
            a->look_yaw = clampf(rel, -LOOK_YAW_MAX, LOOK_YAW_MAX);
            a->look_pitch = clampf(atan2f(dz, dxy), -LOOK_PITCH_DOWN, LOOK_PITCH_UP);
        }
    }
    a->look_ref = look ? tref : 0;
    f32 ty = look ? a->look_yaw : 0.f, tp = look ? a->look_pitch : 0.f, step = LOOK_SPEED * dt;
    a->look_cur += clampf((ty - a->look_cur) * (dt * 5.f > 1.f ? 1.f : dt * 5.f), -step, step);
    a->look_pcur += clampf((tp - a->look_pcur) * (dt * 5.f > 1.f ? 1.f : dt * 5.f), -step, step);
    a->look_w = approach(a->look_w, look ? 1.f : 0.f, dt * (look ? 3.f : 1.5f));
    G.stats.head_tracking += a->look_w > 0.05f;
}

/* Scene line started (dialogue): the speaker addresses the nearest actor (or the player when nearer) within reach;
 * actors around look at the speaker while the line lasts. */
void osk_actors_note_speech(u32 speaker, f32 seconds, const f32 player[3]) {
    Actor *a = find_actor(speaker);
    if (!a || a->combat_dead) return;
    a->speak_t = clampf(seconds, 1.5f, 20.f);
    a->speak_to = 0;
    f32 ap[3], bp[3];
    head_pos(a, ap);
    f32 bd = LOOK_SCENE_DIST * LOOK_SCENE_DIST;
    if (player) {
        f32 dx = player[0] - ap[0], dy = player[1] - ap[1];
        if (dx * dx + dy * dy < bd) bd = dx * dx + dy * dy, a->speak_to = LOOK_PLAYER_REF;
    }
    for (u32 i = 0; i < G.cfg.max_actors; i++) {
        const Actor *b = &G.actors[i];
        if (!b->active || b == a || b->combat_dead) continue;
        head_pos(b, bp);
        f32 dx = bp[0] - ap[0], dy = bp[1] - ap[1], d = dx * dx + dy * dy;
        if (d < bd && fabsf(b->pos[2] - a->pos[2]) < 256.f) bd = d, a->speak_to = b->ref_id;
    }
}

static int look_slot(u32 ref) {
    int o = look_override(ref);
    if (o >= 0 || !ref) return o;
    if (G.look_ovr_n >= sizeof G.look_ovr / sizeof G.look_ovr[0]) return -1;
    o = (int)G.look_ovr_n++;
    memset(&G.look_ovr[o], 0, sizeof G.look_ovr[o]);
    G.look_ovr[o].ref = ref;
    return o;
}

static void look_slot_gc(int o) {
    if (o < 0 || G.look_ovr[o].off || G.look_ovr[o].has_target) return;
    G.look_ovr[o] = G.look_ovr[--G.look_ovr_n];
}

void osk_actors_set_head_tracking(u32 ref, int on) {
    int o = look_slot(ref);
    if (o < 0) return;
    G.look_ovr[o].off = on ? 0 : 1;
    look_slot_gc(o);
}

void osk_actors_set_scene_looks(const u32 *actor, const u32 *target, const u8 *face, u32 n) {
    if (n > OSK_ARRAY_COUNT(G.scene_look)) n = OSK_ARRAY_COUNT(G.scene_look);
    for (u32 i = 0; i < n; i++) {
        G.scene_look[i].ref = actor[i];
        G.scene_look[i].target = target[i];
        G.scene_look[i].face = face ? face[i] : 0;
    }
    G.scene_look_n = n;
}
/* Face Target: an idle scene actor turns its body to the one it looks at. 1 + heading delta when it should. */
static int scene_face(const Actor *a, f32 *dh) {
    for (u32 k = 0; k < G.scene_look_n; k++) {
        if (G.scene_look[k].ref != a->ref_id || !G.scene_look[k].face) continue;
        const u32 r = G.scene_look[k].target;
        f32 t[3];
        if (r == LOOK_PLAYER_REF) memcpy(t, G.scene_player, sizeof t);
        else { const Actor *b = find_actor(r); if (!b) return 0; memcpy(t, b->pos, sizeof t); }
        f32 dx = t[0] - a->pos[0], dy = t[1] - a->pos[1];
        if (dx * dx + dy * dy < 32.f * 32.f) return 0;
        *dh = wrap_pi(atan2f(dx, dy) - a->heading);
        return 1;
    }
    return 0;
}

void osk_actors_set_look_at(u32 ref, u32 target, const f32 pos[3]) {
    int o = look_slot(ref);
    if (o < 0) return;
    G.look_ovr[o].has_target = target != 0;
    G.look_ovr[o].target = target;
    G.look_ovr[o].has_pos = pos != NULL;
    if (pos) memcpy(G.look_ovr[o].pos, pos, sizeof G.look_ovr[o].pos);
    look_slot_gc(o);
}

/* ------------------------------------------------------------------ two actors never stand in one place */
/* A long beast bites at less than its length: it may get that near, to the player as to the others. */
static f32 fight_half_len(const Actor *a, f32 radius, f32 half_len) {
    const f32 most = 0.8f * a->combat_reach - 24.f - radius;
    return a->combat_reach <= 0.f || half_len <= most ? half_len : most > 0.f ? most : 0.f;
}
#define SEP_DRAGON 96u /* (three dragons about) */
static const Actor *s_sep_of[MAX_ACTORS + SEP_DRAGON];
/* How near it goes: well within its reach, but not into whom it fights (a mammoth is broader than it reaches). */
static f32 chase_stop(const Actor *a);
static int sep_ground(void *user, u32 i, f32 p[3]) { /* the walkers' ground rules */
    const Actor *a = s_sep_of[i];
    const OskCollisionWorld *col = (const OskCollisionWorld *)user;
    if (!col) return 1;
    int ok = 0;
    const f32 gz = ground_of(a, col, p[0], p[1], p[2], &ok), dz = gz + a->hover - p[2];
    if (!ok || dz > ACTOR_STEP_HEIGHT + 8.f || dz < -64.f || (G.nav_ok && osk_nav_blocked(p))) return 0;
    p[2] += dz;
    return 1;
}
/* A dragon on the ground gives way to nobody: they go round what its body has at their height. */
static u32 sep_dragon(const Actor *a, u32 i, OskBody *b, const Actor **of, u32 cap) {
    OskBodyRound c[40];
    const u32 k = a->hover > 100.f ? 0u : osk_body_solid(body_of(a)->solid, a->scale, a->pos, a->heading, a->pos[2] + 22.f, a->pos[2] + 106.f, 22.f, c, cap < 40u ? cap : 40u);
    for (u32 j = 0; j < k; j++) {
        memset(&b[j], 0, sizeof b[j]);
        b[j].pos[0] = c[j].x, b[j].pos[1] = c[j].y, b[j].pos[2] = a->pos[2];
        b[j].radius = c[j].radius, b[j].height = 128.f * a->scale, b[j].group = 2u + i;
        of[j] = a;
    }
    return k;
}
/* Pushes loaded actors whose bodies overlap apart (game/collision.h osk_bodies_separate). Those someone else places
 * (seats and beds, carts, scripted poses, harnessed and ridden horses, bleedout, staggering blows) hold their ground
 * and the others go round; who rides in a vehicle, flies, lies dead or falls takes no part, and neither do the two of a
 * killmove. The player is not one of them: he is stopped by the actors instead (player.h OskBlocker). */
static u32 actors_separate(const OskCollisionWorld *col, f32 dt) {
    static OskBody b[MAX_ACTORS + SEP_DRAGON]; /* (main thread) */
    u32 n = 0;
    if (!(dt > 0.f)) return 0;
    for (u32 i = 0; i < G.cfg.max_actors && n < OSK_ARRAY_COUNT(b); i++) {
        if (!G.actor_refs[i]) continue;
        Actor *a = &G.actors[i];
        if (a->sep_touch > 0.f) a->sep_touch -= dt;
        if (a->sep_ghost > 0.f) { a->sep_ghost -= dt; continue; }
        if (!a->active || is_beast(a) || a->combat_dead || a->rag || a->knocked_down || a->km_on || (a->q_dir == 2 && !steps_in(a))) continue;
        if (G.sets[a->set].set_flags & OSK_ASET_DRAGON) { n += sep_dragon(a, i, b + n, s_sep_of + n, SEP_DRAGON + i - n); continue; }
        const OskBodyShape *s = body_of(a);
        OskBody *o = &b[n];
        memset(o, 0, sizeof *o);
        memcpy(o->pos, a->pos, sizeof o->pos);
        o->heading = a->heading;
        o->radius = s->radius * a->scale, o->half_len = s->half_len * a->scale, o->height = s->height * a->scale;
        o->half_len = fight_half_len(a, o->radius, o->half_len);
        if (a->q_dir == 2 && a->qi_slot >= 0) { /* the clip has him beside its root */
            const f32 sh = sinf(a->heading), ch = cosf(a->heading);
            o->pos[0] += (ch * a->qi_body[0] + sh * a->qi_body[1]) * a->scale;
            o->pos[1] += (ch * a->qi_body[1] - sh * a->qi_body[0]) * a->scale;
        }
        const int held = a->q_dir >= 2 || a->furn_state >= FS_ALIGN || a->bl_on || a->bl_st || a->getup.active || a->up_clip;
        const int walks = a->speed > 1.f;
        if (!held) {
            const f32 mass = o->radius * (s->radius + s->half_len) * a->scale * o->height / (22.f * 22.f * 128.f);
            o->inv_mass = (walks ? 4.f : 1.f) / (mass > 0.05f ? mass : 0.05f); /* who walks goes round who stands */
        }
        o->side = walks ? 0.6f : 0.f;
        const f32 v = 1.5f * a->speed > 150.f ? 1.5f * a->speed : 150.f;
        const int seen = a->visible && a->model_valid;
        o->max_move = seen ? v * dt : 512.f; /* nobody looks: at once */
        o->unseen = seen ? 0 : (u8)(1u + (a->ref_id & 63u));
        o->group = a->furn_state != FS_NONE ? 1u : 0u; /* neighbours on a bench, or one sitting down next to another */
        s_sep_of[n++] = a;
    }
    if (n < 2) return 0;
    const u32 pairs = osk_bodies_separate(col, b, n, sep_ground, (void *)(uintptr_t)col);
    for (u32 i = 0; i < n; i++) {
        Actor *a = &G.actors[s_sep_of[i] - G.actors];
        if (b[i].contact) a->sep_touch = 1.f;
        int held_up = 0;
        const f32 step = b[i].unseen ? 4.f * dt : dt; /* since he was pushed last */
        if (b[i].moved > 0.f) {
            const f32 mx = b[i].pos[0] - a->pos[0], my = b[i].pos[1] - a->pos[1];
            held_up = a->mode == MODE_TRAVEL && a->speed > 1.f && mx * sinf(a->heading) + my * cosf(a->heading) < -0.5f * a->speed * step;
            memcpy(a->pos, b[i].pos, sizeof a->pos);
        }
        /* a doorway someone sits or stands fast in: after a while he squeezes by (as he always did) */
        a->sep_held = held_up ? a->sep_held + step : a->sep_held > dt ? a->sep_held - (b[i].unseen ? 0.125f : 0.5f) * dt : 0.f;
        if (a->sep_held > 2.5f) a->sep_held = 0.f, a->sep_ghost = 1.5f;
    }
    return pairs;
}

static f32 s_far_cull_px = 0.f;
static OskActorOccTestFn s_occ_test = NULL;
static OskActorRoomTestFn s_room_test = NULL;
static u32 s_upd_far_culled, s_upd_occ_culled;

/* OSK_MOVE_AUDIT: who jumps, comes, goes or walks through a wall (tests; scripts/npc_moves.py reads it). */
static void move_audit(const f32 player[3], const OskCollisionWorld *col, f32 dt) {
    static int on = -1;
    static struct { u32 ref; f32 pos[3], from[3], away; u8 here, seen; } m[1024];
    static u32 n;
    static f32 t;
    if (on < 0) on = getenv("OSK_MOVE_AUDIT") != NULL;
    if (!on) return;
    t += dt;
    for (u32 k = 0; k < n; k++) m[k].seen = 0, m[k].away += dt;
    for (u32 i = 0; i < G.cfg.max_actors; i++) {
        const Actor *a = &G.actors[i];
        if (!a->active) continue;
        u32 k = 0;
        while (k < n && m[k].ref != a->ref_id) k++;
        if (k == OSK_ARRAY_COUNT(m)) continue;
        const int first = k == n;
        if (first) n++, m[k].ref = a->ref_id, m[k].here = 0;
        const f32 pd = hypotf(a->pos[0] - player[0], a->pos[1] - player[1]), j = hypotf(a->pos[0] - m[k].pos[0], a->pos[1] - m[k].pos[1]);
        const int fresh = a->fresh_t > 0.f;
        if (!m[k].here) OSK_LOGI("audit %.1f CAME %08x at %.0f %.0f %.0f player %.0f again %d after %.1f moved %.0f vis %d", (double)t, (unsigned)a->ref_id, (double)a->pos[0], (double)a->pos[1],
                                 (double)a->pos[2], (double)pd, !first, first ? 0. : (double)m[k].away, first ? 0. : (double)j, a->visible);
        else if (j > 60.f + 400.f * dt) OSK_LOGI("audit %.1f JUMP %08x %.0f to %.0f %.0f %.0f player %.0f vis %d hidden %.1f fresh %d mode %d furn %d q %d travel %d", (double)t, (unsigned)a->ref_id, (double)j,
                                      (double)a->pos[0], (double)a->pos[1], (double)a->pos[2], (double)pd, a->visible, (double)a->hidden_t, fresh, a->mode, a->furn_state, a->q_dir, a->travel);
        if (!m[k].here || j > 60.f + 400.f * dt || a->furn_state || a->combat_dead || a->hover != 0.f) memcpy(m[k].from, a->pos, sizeof a->pos);
        else if (col) {
            const f32 d[3] = {a->pos[0] - m[k].from[0], a->pos[1] - m[k].from[1], a->pos[2] - m[k].from[2]}, l = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
            if (l > 40.f) {
                const f32 o[3] = {m[k].from[0], m[k].from[1], m[k].from[2] + 70.f}, u[3] = {d[0] / l, d[1] / l, d[2] / l};
                OskRayHit h;
                if (osk_collision_raycast(col, o, u, l, &h) && !h.terrain && fabsf(h.normal[2]) < 0.4f) {
                    int whole = 1; /* as wide as he is, or only a corner */
                    for (int side = -1; side < 2; side += 2) {
                        const f32 q[3] = {o[0] - u[1] * 20.f * (f32)side, o[1] + u[0] * 20.f * (f32)side, o[2]};
                        OskRayHit h2;
                        whole &= osk_collision_raycast(col, q, u, l + 12.f, &h2) && !h2.terrain;
                    }
                    const OskWorldCell *wc = osk_world_cell(h.owner >> 16);
                    const u32 oi = h.owner & 0xffffu;
                    OSK_LOGI("audit %.1f %s %08x at %.0f %.0f %.0f owner %08x thing %08x player %.0f vis %d mode %d furn %d q %d path %u/%u goal %.0f %.0f %.0f", (double)t, whole ? "WALL" : "EDGE", (unsigned)a->ref_id, (double)h.point[0],
                             (double)h.point[1], (double)a->pos[2], (unsigned)h.owner, wc && oi < wc->ref_count ? (unsigned)wc->refs[oi].form_id : 0u, (double)pd, a->visible, a->mode, a->furn_state, a->q_dir, a->path_i, a->path_n, (double)a->goal[0], (double)a->goal[1], (double)a->goal[2]);
                }
                memcpy(m[k].from, a->pos, sizeof a->pos);
            }
        }
        memcpy(m[k].pos, a->pos, sizeof a->pos);
        m[k].here = m[k].seen = 1, m[k].away = 0.f;
    }
    for (u32 k = 0; k < n; k++)
        if (m[k].here && !m[k].seen)
            m[k].here = 0, OSK_LOGI("audit %.1f GONE %08x at %.0f %.0f %.0f player %.0f", (double)t, (unsigned)m[k].ref, (double)m[k].pos[0], (double)m[k].pos[1], (double)m[k].pos[2],
                                    (double)hypotf(m[k].pos[0] - player[0], m[k].pos[1] - player[1]));
}

void osk_actors_update(const OskFrameView *v, const f32 player_in[3], const OskCollisionWorld *col, f32 dt) {
    if (!G.ok) return;
    u64 t0 = osk_time_us();
    G.frame++;
    s_upd_far_culled = s_upd_occ_culled = 0;
    if (player_in) memcpy(G.scene_player, player_in, sizeof G.scene_player);
    static int actor_list_on = -1;
    if (actor_list_on < 0) actor_list_on = getenv("OSK_ACTOR_LIST") != NULL;
    if (actor_list_on && (G.frame % 600u) == 0)
        for (u32 i = 0; i < G.cfg.max_actors; i++) {
            const Actor *a = &G.actors[i];
            const OskRecActorRef *r = a->active ? achr_row(a->ref_id) : NULL;
            if (r) OSK_LOGI("actor list %08x npc %08x at (%.0f %.0f %.0f) dir %u mode %d dead %d fight %d seen %d", (unsigned)a->ref_id, (unsigned)r->npc,
                            (double)a->pos[0], (double)a->pos[1], (double)a->pos[2], a->q_dir, a->mode, a->combat_dead, a->combat, a->visible);
        }
    G.view = v;
    G.col = col;
    G.dt = dt;
    G.clock += dt;
    for (u32 i = 0; i < G.cfg.max_actors; i++) /* somebody with a tail: its clips */
        if (G.actors[i].active && G.sets[G.actors[i].set].tail0 >= 0) { osk_tails_update(); break; }
    if (!G.time_forced) G.hour = v->time_of_day;
    poll_location();
    const f32 *cam = v->cam_pos;
    const f32 *player = player_in ? player_in : cam;
    memcpy(G.last_player_pos, player, 12);
    OskActorStats *st = &G.stats;
    st->events = 0;
    G.furn_loads = 0;
    furn_trim(dt);
    set_pump(dt); /* T-CHARS4: bind / drop on-demand animation sets */
    clip_forget_step();
    skin_pump();
    sim_update();
    for (u32 i = 0; G.ref_fn && i < G.cfg.max_actors; i++) { /* who rises into the air does it smoothly (Fenrig and Ruki) */
        Actor *a = &G.actors[i];
        if (!G.actor_refs[i] || !a->q_glides) continue;
        OskActorRefState qst;
        ref_state(a->ref_id, &qst);
        if (!qst.glides || !ref_state_here(&qst)) continue;
        memcpy(a->pos, qst.pos, sizeof a->pos), memcpy(a->q_pos, qst.pos, sizeof a->q_pos);
        a->heading = qst.heading;
        a->q_place = qst.place;
    }
    if (G.ref_fn && (G.frame % 15u) == 0) { /* Q3: quest Disable / MoveTo on loaded actors */
        for (u32 i = 0; i < G.cfg.max_actors; i++) {
            if (!G.actor_refs[i]) continue;
            Actor *a = &G.actors[i];
            OskActorRefState qst;
            ref_state(a->ref_id, &qst);
            const OskRecActorRef *ar = achr_row(a->ref_id);
            const int placed = qst.place != a->q_place;
            const int disabled = ar ? !actor_enabled(ar, &qst) : qst.enable == 1;
            a->q_glides = qst.glides;
            if (disabled || (qst.moved && !ref_state_here(&qst) && (!a->talking || placed))) {
                const int away = qst.moved && !ref_state_here(&qst);
                if (away) memcpy(a->pos, qst.pos, sizeof a->pos), memcpy(a->furn_from, qst.pos, sizeof a->furn_from), a->heading = a->furn_from_h = qst.heading;
                OskSimActor *sm = away ? sim_of(a) : NULL;
                actor_release(a);
                /* where the quest put him is where he is from now on. The dead are found again where they were last (Skjor,
                 * moved to Gallows Rock and killed there in one go, C03 30: his body lay at the Underforge's spot in the
                 * new cell, out in the void, and Aela waited beside it to talk) */
                if (sm) {
                    memcpy(sm->pos, qst.pos, sizeof sm->pos);
                    sm->heading = qst.heading;
                    sm->loc.world = qst.cell ? 0u : qst.world, sm->loc.cell = qst.cell;
                }
                continue;
            }
            /* back where the editor put him (MoveToEditorLocation, Reset): this one, standing where the quest had him,
             * goes, and the cell he belongs in spawns him again (Balgruuf after the peace council, MQ301 70: left at
             * High Hrothgar's door, never on his throne, and the run stood in Dragonsreach 300 s) */
            if (!qst.moved && a->q_moved && !a->talking && !a->combat) {
                if (ar) { /* (released at its editor spot: the low state and the remembered place are that) */
                    memcpy(a->pos, ar->pos, sizeof a->pos), memcpy(a->furn_from, ar->pos, sizeof a->furn_from);
                    a->heading = a->furn_from_h = ar->rot[2];
                }
                actor_release(a);
                continue;
            }
            if (a->talking && !placed) continue; /* Issue #33: keep speaker grounded during active dialogue */
            if (a->combat_dead && !placed) continue; /* nobody walks any more */
            if (qst.moved && (placed || !a->q_moved || fabsf(qst.pos[0] - a->q_pos[0]) + fabsf(qst.pos[1] - a->q_pos[1]) +
                                                  fabsf(qst.pos[2] - a->q_pos[2]) > 1.f)) {
                f32 dx = qst.pos[0] - a->pos[0], dy = qst.pos[1] - a->pos[1];
                a->q_place = qst.place;
                if (!placed && (a->q_dir >= 3 || (a->q_dir == 1 && a->q_fly) || /* (a dragon flies there itself, or fights: issue #18) */ 
                                (a->q_moved && dx * dx + dy * dy < 512.f * 512.f))) { /* a quest package or tether walks it */
                    memcpy(a->q_pos, qst.pos, sizeof a->q_pos);
                    continue;
                }
                if (a->rag) rag_drop(a), a->rag = RAG_NONE, a->model_valid = 0; /* a body put somewhere else falls there */
                if (a->nav_ticket) { osk_nav_cancel(a->nav_ticket); a->nav_ticket = 0; }
                memcpy(a->pos, qst.pos, sizeof a->pos);
                memcpy(a->home, qst.pos, sizeof a->home);
                memcpy(a->q_pos, qst.pos, sizeof a->q_pos);
                memcpy(a->goal, qst.pos, sizeof a->goal);
                memcpy(a->target, qst.pos, sizeof a->target);
                a->heading = qst.heading;
                a->q_moved = 1;
                a->path_n = 0;
                a->path_i = 0;
                a->path_wait = 0;
                a->mode = MODE_IDLE;
                a->travel = TRAVEL_NONE;
                a->q_req[0] = a->q_req[1] = a->q_req[2] = 1e30f;
                a->q_tries = 0;
                a->q_retry_t = 0.f;
                a->blocked_t = 0.f;
                a->hidden_t = 0.f;
            }
        }
        for (u32 i = 0; i < G.sim_count; i++) { /* low ones a quest had moved, the move undone: home again, or where their day has them */
            OskSimActor *sm = &G.sims[i];
            if (!(sm->flags & OSK_SIM_F_QMOVED) || sm->slot) continue;
            OskActorRefState qst;
            ref_state(sm->ref, &qst);
            if (qst.moved) continue;
            const OskRecActorRef *r = achr_row(sm->ref);
            sm->flags &= (u8)~(OSK_SIM_F_QMOVED | OSK_SIM_F_TRAVEL | OSK_SIM_F_DOOR | OSK_SIM_F_DEFERRED);
            if (!r) continue;
            sm->loc.world = r->world;
            sm->loc.cell = r->world ? 0 : r->cell;
            memcpy(sm->pos, r->pos, sizeof sm->pos);
            sm->heading = r->rot[2];
            sm->travel_left = 0.f;
            /* ... and at once where his day has him by now, not on foot from there: Pavo Attius belongs in Left Hand Mine, was put
             * into his house by Kolskeggr and walked out of it into the Forsworn he had fled from; the quest never went on */
            sm->entry = -1;
            sm->last_hour = -1.f;
            /* (now, not when the simulation comes round to him in half a minute: the museum's guard was missing in Understone Keep) */
            if (!sim_skip_cb(NULL, sm->ref)) osk_sched_sim_step(&G.sched, sm, G.hour, G.dow, sched_allow(), G.loc, sim_visible, NULL);
        }
    }
    new_body_update(col);
    spawn_update(cam, col);
    followers_step(player);
    veils_step(dt);
    if (G.nav_ok) { /* F5: stream navmesh cells around the camera, run queued path searches (budgeted) */
        osk_nav_update(cam);
        st->nav_us = osk_nav_stats()->update_us;
    }
    st->active = st->visible = st->skipped_lod = st->skipped_offscreen = 0;
    st->swimming = 0;
    st->meshes_resident = st->meshes_pending = st->meshes_failed = 0;
    st->sched_loaded = 0;
    st->furn_in_use = 0;
    st->path_following = 0;
    st->location_world = G.loc.world;
    st->location_cell = G.loc.cell;
    const f32 player_dz = player_in ? LOOK_EYE_Z : 0.f; /* free camera: the camera is the eye */
    const Actor *spk[4]; /* T-CHARS3: actors speaking a scene line this frame */
    int nspk = 0;
    st->head_tracking = 0;
    st->scene_looks = 0;
    for (u32 i = 0; i < G.cfg.max_actors && nspk < 4; i++)
        if (G.actor_refs[i] && G.actors[i].speak_t > 0.f && !G.actors[i].combat_dead) spk[nspk++] = &G.actors[i];
#ifdef OSK_HOST
    const int audit = (G.frame % 30u) == 0;
#else
    const int audit = g_osk_stats_period <= 300u && (G.frame % 30u) == 0; /* 1 raycast per actor: with stats_log.txt only */
#endif
    if (audit) st->ground_checked = st->ground_sunk = st->ground_floating = 0, st->ground_sunk_max = st->ground_float_max = 0.f;
    ik_select(); /* FootIK: last frame's distances and visibility pick who gets it */
    for (u32 i = 0; i < G.cfg.max_actors; i++) {
        if (!G.actor_refs[i]) continue;
        Actor *a = &G.actors[i];
        if (!a->combat_dead && !a->leaves && ref_dead(a->ref_id)) osk_actors_command(a->ref_id, OSK_ACTOR_CMD_DIE); /* a script's doing */
        f32 dx = a->pos[0] - cam[0], dy = a->pos[1] - cam[1], dz = a->pos[2] - cam[2];
        a->dist = sqrtf(dx * dx + dy * dy + dz * dz);
        if (col && (((a->mode == MODE_IDLE || a->mode == MODE_FACE || a->mode == MODE_TURN) && !a->path_n) ||
                    (a->mode == MODE_TRAVEL && a->blocked_t > 0.25f)) &&
            !a->furn_state && !a->combat && !a->combat_dead && !a->rag && !a->q_glides && a->q_dir != 2 && !(a->q_dir == 1 && G.sets[a->set].flying) &&
            (a->ground_t -= dt) <= 0.f) {
            /* A1 + ground fix: standing (or blocked) actors re-probe once a second (staggered), because the statics
             * they stand on (planks, docks, interior floors) can stream in after they were placed on the bare terrain,
             * and actors loaded from a save while buried under terrain must pop back onto the surface. */
            a->ground_t = 1.f;
            int gok = 0;
            /* near the placement spot probe from the placed z: an actor dropped onto the terrain before the dock / floor
             * it was placed on streamed in sits below that surface, out of reach of a probe from its feet */
            f32 hx = a->pos[0] - a->home[0], hy = a->pos[1] - a->home[1], zh = a->pos[2];
            if (hx * hx + hy * hy < 64.f * 64.f && a->home[2] > zh && a->home[2] - zh < 48.f) zh = a->home[2];
            f32 tz = 0.f, tn[3];
            const int buried = osk_collision_terrain_height(col, a->pos[0], a->pos[1], &tz, tn) &&
                               tz > a->pos[2] + 8.f && tz - a->pos[2] < 256.f && !nav_supports_z(a->pos[0], a->pos[1], a->pos[2]);
            /* Use ground_any so actors on navmesh porches/bridges/upper floors are never pulled down onto terrain beneath. */
            f32 gz = ground_of(a, col, a->pos[0], a->pos[1], zh, &gok);
            if (gok) {
                f32 target_z = gz + a->hover;
                f32 dz = target_z - a->pos[2];
                const f32 max_up = buried ? 256.f : 96.f;
                /* Snap up up to 96 u (or 256 u when buried under terrain); snap down up to 48 u (never drag through decks). */
                if ((dz >= 0.f && dz < max_up) || (dz < 0.f && dz > -48.f)) {
                    a->on_terrain = 1;
                    a->pos[2] = target_z;
                }
            }
            settle(a, col);
        }
        if (col && a->rock_pending && (G.frame+a->ref_id)%31u==0 && solid_here(a->pos[0],a->pos[1])) {
            a->rock_pending=0;
            if (!a->q_moved && a->speed<2.f) rock_fit(a,col,1);
        }
        if (col && a->combat && !a->combat_dead && !a->rag && !a->furn_state && a->q_dir < 2 && (G.frame + a->ref_id) % 15u == 0) out_of_wall(a, col), settle(a, col), off_perch(a, col); /* (a fight took him over an edge) */
        if (col && !a->combat_dead && !a->rag && !a->furn_state && a->q_dir < 2 && (G.frame + a->ref_id) % 45u == 0) dig_out(a, col);
        if (col && a->fall_v > 0.f && !a->rag) fall_step(a, col, dt);
        if (a->lip_t > 0.f) a->lip_t -= dt;
        if (a->emo_t > 0.f) {
            a->emo_t -= dt;
            if (a->emo_t <= 0.f) { a->emo_t = 0.f; a->emo_strength = 0.f; a->emo_kind = OSK_EMO_NEUTRAL; }
        }
        /* Zero cost for distant / non-talking actors: only step 16-phoneme visemes, TRDT emotions, blink & gestures
         * when visible & within 1500 u, or actively speaking/emoting! */
        if ((a->visible && a->dist < 1500.f) || a->talking || a->lip_t > 0.f || a->emo_t > 0.f) {
            const int sleeping = a->combat_dead || (a->furn_state >= FS_ENTER &&
                                 (a->furn_use == FU_BED_LEFT || a->furn_use == FU_BED_RIGHT || a->furn_use == FU_BEDROLL));
            osk_actors_facial_step(&a->facial, a->lip_t > 0.f ? a->lip_target : NULL, OSK_LIP_PHONEMES,
                                   (OskFacialEmotion)a->emo_kind, a->emo_strength, &a->blink_t, &a->gesture_phase,
                                   sleeping, dt);
            if (a->facial.jaw_open > a->jaw) a->jaw = a->facial.jaw_open;
        }
        if (a->flinch.active) osk_ragdoll_flinch_step(&a->flinch, dt);
        behave(a, player, col, dt);
        if (!a->active) continue; /* went through a door */
        if (col && a->visible && !a->path_n && !a->q_dir && !a->furn_state && !a->combat_dead && !a->rag && !a->hover &&
            (a->turn_w > 0.f || a->speed > 0.f) && body_of(a)->half_len > 24.f && !(G.sets[a->set].set_flags & OSK_ASET_DRAGON)) {
            /* a horse turning by a house: its nose stays out of the wall */
            f32 p[3] = {a->pos[0], a->pos[1], a->pos[2]};
            int ok = 0;
            if (osk_body_fit_walls(col, p, a->heading, body_clear(a, 1) - 2.f, body_knee(a))) {
                int room = 1;
                if (a->combat_reach > 0.f) { /* in a fight not all at once (a wolf hopped 39 units), and not into whom it fights */
                    const f32 mx = p[0] - a->pos[0], my = p[1] - a->pos[1], l = sqrtf(mx * mx + my * my), k = l > 200.f * dt ? 200.f * dt / l : 1.f;
                    p[0] = a->pos[0] + mx * k, p[1] = a->pos[1] + my * k;
                    const f32 was = hypotf(a->combat_target[0] - a->pos[0], a->combat_target[1] - a->pos[1]);
                    const f32 now = hypotf(a->combat_target[0] - p[0], a->combat_target[1] - p[1]);
                    room = now >= was || now >= chase_stop(a);
                }
                const f32 gz = ground_of(a, col, p[0], p[1], p[2], &ok);
                if (room && ok && fabsf(gz - a->pos[2]) < ACTOR_STEP_HEIGHT && !actor_wall(a, col, p[0], p[1], NULL)) a->pos[0] = p[0], a->pos[1] = p[1], a->pos[2] = gz;
            }
        }
        swim_step(a, dt);
        if (a->sever) { /* its head where the physics has it (osk_phys_step, app frame); kept if the ball is gone */
            struct Sever *sv = &G.sever[a->sever - 1];
#ifdef OSK_DEATHS_TEST_STEP
            static u32 stepped = ~0u; /* (test builds only: the app steps the physics) */
            if (stepped != G.frame) stepped = G.frame, osk_phys_step(col, dt, NULL, 0);
#endif
            f32 P[12];
            if (sv->phys && osk_phys_matrix(sv->phys, P)) memcpy(sv->P, P, sizeof sv->P);
            else sv->phys = 0;
            if ((sv->t += dt) > HEAD_SETTLE && sv->phys) osk_phys_remove(sv->phys), sv->phys = 0; /* where it lies, it stays */
            static int trace = -1;
            static u32 logged[SEVER_MAX];
            if (trace < 0) trace = getenv("OSK_RAG_TRACE") != NULL;
            if (trace && sv->phys && logged[a->sever - 1] < 12 && (G.frame & 7) == 0) {
                logged[a->sever - 1]++;
                int ok = 0;
                const f32 g = col ? ground_z(col, sv->P[3], sv->P[7], sv->P[11] + 20.f, &ok) : 0.f;
                OSK_LOGI("actor: %08x's head at (%.0f %.0f %.1f), ground %.1f (%d)", (unsigned)a->ref_id, (double)sv->P[3], (double)sv->P[7],
                         (double)sv->P[11], (double)g, ok);
            }
        }
        actor_events(a);
        if (col) feet_trace(a, col);
        if (col && audit) { /* ground contact audit (stats only) */
            OskRayHit gh;
            f32 o[3] = {a->pos[0], a->pos[1], a->pos[2] + 40.f}, d[3] = {0, 0, -1};
            if (!a->furn_state && !a->combat_dead && osk_collision_raycast(col, o, d, 80.f, &gh) && gh.normal[2] >= ACTOR_WALK_COS) {
                f32 e = gh.point[2] - a->pos[2];
                G.stats.ground_checked++;
                if (e > 2.f) { G.stats.ground_sunk++; if (e > G.stats.ground_sunk_max) G.stats.ground_sunk_max = e; }
                if (-e > 4.f) { G.stats.ground_floating++; if (-e > G.stats.ground_float_max) G.stats.ground_float_max = -e; }
            }
        }
        head_track(a, player, player_dz, spk, nspk, dt); /* A1 + T-CHARS3 */
        st->active++;
        st->furn_in_use += a->furn_state >= FS_ENTER;
        st->path_following += a->path_n > 0 && (a->mode == MODE_WALK || a->mode == MODE_TRAVEL);
        st->sched_loaded += a->sim >= 0;
        f32 c[3] = {a->pos[0], a->pos[1], a->pos[2] + 0.6f * a->radius};
        if (a->q_dir == 2 && a->qi_slot >= 0) { /* T-INTROVIS: a cart idle places the body up to 380 units from the root */
            f32 r[9];
            osk_refr_rot3(a->q_anchor_rot, r);
            for (int k = 0; k < 3; k++)
                c[k] = a->pos[k] + (r[k * 3] * a->qi_body[0] + r[k * 3 + 1] * a->qi_body[1] + r[k * 3 + 2] * a->qi_body[2]) * a->scale;
            /* Measure distance to the actual body (not the cart origin 330 u away) so close-up cart riders
             * never hit the distant-actor eye/hair detail cutoff or flicker when exiting. */
            const f32 bdx = c[0] - cam[0], bdy = c[1] - cam[1], bdz = c[2] - cam[2];
            a->dist = sqrtf(bdx * bdx + bdy * bdy + bdz * bdz);
        }
        a->visible = (u8)sphere_visible(v, c, a->radius);
        if (!a->visible && a->model_valid && a->bound[3] > 0.f) { /* where the pose put the body: animations and falls */
            f32 w[12];
            actor_world(a, w);
            for (int k = 0; k < 3; k++)
                c[k] = w[k * 4] * a->bound[0] + w[k * 4 + 1] * a->bound[1] + w[k * 4 + 2] * a->bound[2] + w[k * 4 + 3];
            a->visible = (u8)sphere_visible(v, c, a->bound[3] * a->scale);
        }
        if (a->q_dir == 2 && a->q_idle && a->qi_slot < 0 && !steps_in(a)) {
            /* Seated vehicle/cart clip still loading: do not draw standing upright hovering over the cart bench. */
            const AnimSet *S_q = &G.sets[a->set];
            int loading = 0;
            for (u32 qk = 0; qk < QIDLE_MAX; qk++)
                if (S_q->qidle[qk].key == a->q_idle && (S_q->qidle[qk].pend_state == FP_FLIGHT || S_q->qidle[qk].pend_state == FP_READY)) {
                    loading = 1;
                    break;
                }
            if (loading) a->visible = 0;
        }
        if (rag_unseen(a)) a->visible = 0, a->rag_wait += G.curtain ? 0.f : dt;
        if (G.sets[a->set].set_flags & OSK_ASET_DRAGON) dragon_trace(a, player, dt);
        sun_probe(a, v, col, i, dt);
        foot_probe(a, col, dt);
        quadruped_pitch_update(a, col, dt);
        const f32 seen = a->radius > 120.f ? a->dist * 120.f / a->radius : a->dist;
        /* issue #4: a dragon is posed every frame it is seen, as the game's own (always in high process). Its radius is a
         * human's (100 x scale) while its body spans 1400 units: as a human it was posed every 4 / 8 / 16 frames from 1000 /
         * 2000 / 4000 units, and its wings beat at 4-15 poses a second across the whole sky as it flew over Helgen. */
        const u32 every = (G.sets[a->set].set_flags & OSK_ASET_DRAGON) ? 1u : 0u;
        u32 interval = every ? every : seen < G.cfg.lod_dist[0] ? 1u : seen < G.cfg.lod_dist[1] ? 2u :
                       seen < G.cfg.lod_dist[2] ? 4u : seen < 6000.f ? 8u : 16u;
        a->shadow_near = (u8)(!v->interior && !rag_unseen(a) && v->sun_dir[2] > 0.05f && a->dist < 1800.f &&
                              !in_vehicle(a));
        /* Cull non-visible actors (tight pose OBB, interior room/portal scissor, far-px cutoff, Hi-Z occlusion)
         * BEFORE setting anim_due or allocating skin palettes so unseen NPCs never waste animation/skinning CPU.
         * Keep room/occ/far-px in draw_culled (not a->visible) so gameplay/AI visibility stays identical to frustum-only. */
        a->draw_culled = 0;
        if (a->visible && !a->rag && a->model_valid && a->bound[3] > 0.f &&
            !(a->q_dir == 2 && a->qi_slot >= 0 && cart_exit(G.sets[a->set].qidle[a->qi_slot].key))) {
            f32 w[12];
            actor_world(a, w);
            if (!box_visible(v, w, a->bound, a->box)) a->visible = 0;
        }
        if (a->visible && a->model_valid) {
            const f32 body_h = a->cap_top > 128.f ? a->cap_top : 128.f;
            const f32 body_r = a->cap_rad > 32.f ? a->cap_rad : 32.f;
            if (s_far_cull_px > 0.f && a->dist > 1.f && !a->talking && !a->combat &&
                !(G.sets[a->set].set_flags & OSK_ASET_DRAGON)) {
                const f32 k_px = 272.f / tanf(0.5f * (v->fov_y > 0.01f ? v->fov_y : 1.134f));
                if (body_h * a->scale * k_px / a->dist < s_far_cull_px) {
                    a->draw_culled = 1;
                    s_upd_far_culled++;
                }
            }
            if (!a->draw_culled && v->interior && s_room_test) {
                f32 center[3] = {a->pos[0], a->pos[1], a->pos[2] + body_h * 0.5f * a->scale};
                f32 rad = (body_r > body_h * 0.5f ? body_r : body_h * 0.5f) * a->scale + 16.f;
                if (!s_room_test(center, rad)) {
                    a->draw_culled = 1;
                    s_upd_occ_culled++;
                }
            }
            if (!a->draw_culled && s_occ_test && a->q_dir != 2 && a->dist > 550.f) {
                f32 wr = body_r * a->scale + 16.f;
                f32 mn[3] = {a->pos[0] - wr, a->pos[1] - wr, a->pos[2] - 8.f};
                f32 mx[3] = {a->pos[0] + wr, a->pos[1] + wr, a->pos[2] + body_h * a->scale + 24.f};
                if (s_occ_test(mn, mx)) {
                    a->draw_culled = 1;
                    s_upd_occ_culled++;
                }
            }
        }
        const int draw_vis = a->visible && !a->draw_culled;
        a->anim_due = 0;
        if (a->q_dir >= 4 && !a->rag) { /* its rider sits on what it does now, wherever the camera looks */
            a->anim_due = 1;
            a->last_anim_frame = G.frame;
            st->visible += (u32)draw_vis;
        } else if (draw_vis) {
            /* stagger by slot so equal-rate actors spread over frames */
            if (!a->model_valid || ((G.frame + i) % interval) == 0) {
                a->anim_due = 1;
                a->last_anim_frame = G.frame;
            } else {
                st->skipped_lod++;
            }
            st->visible++;
        } else if (!a->model_valid) {
            a->anim_due = 1; /* T-CHARS4: one pose for actors spawned off-screen (their capsule registers them in combat:
                              * a dragon circling behind the player, a wolf pack approaching from behind) */
            a->last_anim_frame = G.frame;
        } else if (a->shadow_near) {
            /* Offscreen shadow-only actors animate staggered at ~7.5 Hz (matching 10 Hz mover shadow cadence). */
            if (((G.frame + i) & 7u) == 0) {
                a->anim_due = 1;
                a->last_anim_frame = G.frame;
            }
            st->skipped_offscreen++;
        } else {
            st->skipped_offscreen++;
        }
        if (G.rag_data && !G.sets[a->set].rag_res && G.sets[a->set].ok) rag_set(&G.sets[a->set]); /* (main thread) */
        /* (a body that was dead when it got here has no pose yet: its death clip's last frame, once; it was never drawn) */
        if (a->rag) {
            if (a->rag == RAG_FALLS && !a->rag_placed && (!a->visible || a->draw_culled) && a->dist > 1200.f)
                a->anim_due = !a->model_valid || (((G.frame + i) & 1u) == 0);
            else if (a->rag == RAG_FALLS && rag_far(a))
                a->anim_due = !a->model_valid || (((G.frame + a->rag_slot) & 1u) == 0);
            else
                a->anim_due = a->rag == RAG_FALLS || !a->model_valid;
        }
        /* residency + palette memory for this frame (skip offscreen shadow-only palettes on non-shadow frames!) */
        const int drawn = (a->visible && !a->draw_culled) || (a->shadow_near && s_shadow_want);
        const int touch_now = drawn || (((G.frame + i) & 3u) == 0);
        f32 prio = osk_res_priority(a->dist, a->radius, 427.f, 2.f);
        if (touch_now) {
            for (u32 k = 0; k < a->attach_count; k++)
                if (a->att_res[k]) osk_res_touch(a->att_res[k], prio);
            if (a->bow_res && a->arm_out) osk_res_touch(a->bow_res, prio);
            props_step(a);
            for (u32 k = 0; k < a->prop_n; k++) osk_res_touch(a->prop_res[k], prio);
        }
        u32 pending = 0;
        for (u32 m = 0; m < a->mesh_count; m++) {
            if (a->clip[m].clip) a->clip[m].age += dt;
            a->pal[m] = NULL;
            const int ready = a->res[m] && osk_res_mesh_gpu(a->res[m]) && a->skin[m] >= 0 && G.skins[a->skin[m]].state == SKIN_READY;
            if (a->res[m] && (touch_now || !ready)) osk_res_touch(a->res[m], prio);
            if (ready) {
                st->meshes_resident++;
                if (drawn && !(a->mesh_off >> m & 1u)) {
                    const SkinSlot *s = &G.skins[a->skin[m]];
                    a->pal[m] = (OskAnimMat34 *)osk_frame_alloc(sizeof(OskAnimMat34) * (s->entries ? s->entries : 1), 16);
                }
            } else {
                int failed = !a->res[m] || osk_res_state(a->res[m]) == OSK_RES_FAILED || a->skin[m] < 0 ||
                             G.skins[a->skin[m]].state == SKIN_FAILED;
                if (failed) st->meshes_failed++;
                else st->meshes_pending++, pending++;
            }
        }
        /* hands and boots come first: no walking about without a body */
        if (a->whole_t >= 0.f) {
            a->whole_t += dt;
            if (!pending || a->whole_t > WHOLE_WAIT) a->whole_t = -1.f;
            else a->visible = a->shadow_near = 0;
        }
    }
    st->separated = actors_separate(col, dt);
    /* animation + palettes: separate active ragdolls, full-animation actors, and lightweight cache-hit palette copies,
     * interleaving each tier evenly across nj batches so no single core stalls holding multiple ragdolls or anim_due actors. */
    u32 n_rag = 0, n_anim = 0, n_copy = 0;
    u16 rag_tmp[MAX_RAGS], anim_tmp[MAX_ACTORS], copy_tmp[MAX_ACTORS];
    for (u32 i = 0; i < G.cfg.max_actors; i++) {
        if (!G.actor_refs[i]) continue;
        const Actor *a = &G.actors[i];
        if (a->anim_due) {
            if (a->rag == RAG_FALLS && n_rag < MAX_RAGS) rag_tmp[n_rag++] = (u16)i;
            else anim_tmp[n_anim++] = (u16)i;
        } else if (((a->visible && !a->draw_culled) || (a->shadow_near && s_shadow_want)) && a->model_valid) {
            copy_tmp[n_copy++] = (u16)i;
        }
    }
    const u32 total_work = n_rag + n_anim + n_copy;
    const u64 t_anim = osk_time_us();
    st->limp = n_rag;
    u32 nj = G.cfg.jobs_per_update ? G.cfg.jobs_per_update : 1;
    if (nj > total_work) nj = total_work ? total_work : 1;
    const int use_jobs = G.cfg.jobs_per_update && nj > 1;
    OskJobCounter counter;
    atomic_init(&counter.pending, 0);
    u32 cursor = 0;
    for (u32 j = 0; j < nj; j++) {
        G.batches[j].first = cursor;
        for (u32 k = j; k < n_rag; k += nj) G.anim_list[cursor++] = rag_tmp[k];
        for (u32 k = j; k < n_anim; k += nj) G.anim_list[cursor++] = anim_tmp[k];
        for (u32 k = j; k < n_copy; k += nj) G.anim_list[cursor++] = copy_tmp[k];
        G.batches[j].count = cursor - G.batches[j].first;
    }
    for (u32 j = 0; j < nj; j++) {
        if (use_jobs && j + 1 < nj) osk_jobs_submit(anim_job, &G.batches[j], &counter);
        else anim_job(&G.batches[j]); /* the last batch on this thread (it would wait anyway) */
    }
    if (use_jobs) osk_jobs_wait(&counter);
    st->anim_wall_us = (u32)(osk_time_us() - t_anim);
    /* Lightweight ragdoll-vs-ragdoll capsule separation (strictly 0 cost when fewer than 2 ragdolls are awake!). */
    if (G.rags) {
        u8 awake_r[MAX_RAGS];
        u32 nr = 0u;
        for (u32 i = 0; i < G.cfg.max_actors && nr < MAX_RAGS; i++) {
            if (!G.actor_refs[i]) continue;
            const Actor *a = &G.actors[i];
            if (a->rag == RAG_FALLS && a->rag_slot) awake_r[nr++] = (u8)(a->rag_slot - 1u);
        }
        for (u32 a = 0; a + 1u < nr; a++)
            for (u32 b = a + 1u; b < nr; b++)
                osk_ragdoll_collide_ragdoll(&G.rags[awake_r[a]], &G.rags[awake_r[b]]);
    }
    u64 anim = 0;
    st->animated = st->palette_bones = 0;
    for (u32 j = 0; j < nj; j++) { anim += G.batches[j].us; st->animated += G.batches[j].animated; st->palette_bones += G.batches[j].bones; }
    st->anim_us = (u32)anim;
    if (st->animated) {
        f32 ns = (f32)anim * 1000.f / (f32)st->animated;
        st->anim_ns_per_actor = st->anim_ns_per_actor > 0.f ? st->anim_ns_per_actor * 0.9f + ns * 0.1f : ns;
    }
    st->mem_bytes = (u32)G.tracked;
    st->update_us = (u32)(osk_time_us() - t0);
    G.view = NULL;
    if (G.frame % (g_osk_stats_period * 2u) == 1)
        OSK_LOGI("actor: frame %u loc %08x/%08x hour %.1f active %u (%u scheduled of %u) visible %u animated %u meshes %u ready "
                 "%u pending %u failed, update %u us (sim %u) anim %u us (%.0f ns/actor) | quest walks %u, snaps %u unseen %u seen",
                 G.frame, (unsigned)G.loc.world, (unsigned)G.loc.cell, (double)G.hour, st->active, st->sched_loaded,
                 st->sched_actors, st->visible, st->animated, st->meshes_resident, st->meshes_pending, st->meshes_failed,
                 st->update_us, st->sim_us, st->anim_us, (double)st->anim_ns_per_actor, st->quest_directed, st->snaps_hidden,
                 st->snaps_visible);
    move_audit(G.scene_player, col, dt);
}

static void mat34_mul(const f32 *a, const f32 *b, f32 *o) { /* o = a * b (3x4 affine, column vectors) */
    for (int r = 0; r < 3; r++) {
        for (int c = 0; c < 3; c++) o[r * 4 + c] = a[r * 4] * b[c] + a[r * 4 + 1] * b[4 + c] + a[r * 4 + 2] * b[8 + c];
        o[r * 4 + 3] = a[r * 4] * b[3] + a[r * 4 + 1] * b[7] + a[r * 4 + 2] * b[11] + a[r * 4 + 3];
    }
}

/* ---- see-through actors (actor.h osk_actors_set_alpha) */
#define VEILS 48
#define VEIL_FILM_FROM 0.1f /* an effect shader's layer is as strong on a faint body as on a solid one; below this it goes with it */
#define VEIL_FILM_LEAVES 3.f /* what a conjured one goes in blazes on until the last third of it */
static struct Veil {
    u32 ref, used;
    f32 alpha[3], there[3]; /* now, to, per second */
} s_veil[VEILS];
static u32 s_veil_n;
static struct Veil *veil_find(u32 ref, int create) {
    u32 at = 0;
    for (u32 i = 0; i < s_veil_n; i++)
        if (s_veil[i].ref == ref) return &s_veil[i];
    if (!create || !ref) return NULL;
    if (s_veil_n < VEILS) at = s_veil_n++;
    else
        for (u32 i = 1; i < VEILS; i++) if (s_veil[i].used < s_veil[at].used) at = i; /* the one longest out of sight */
    memset(&s_veil[at], 0, sizeof s_veil[at]);
    s_veil[at].ref = ref;
    s_veil[at].used = G.frame;
    s_veil[at].alpha[0] = s_veil[at].alpha[1] = s_veil[at].there[0] = s_veil[at].there[1] = 1.f;
    return &s_veil[at];
}
static void veil_to(f32 v[3], f32 to, f32 fade_s) {
    to = to > 0.f ? (to < 1.f ? to : 1.f) : 0.f;
    v[1] = to;
    v[2] = fade_s > 0.f ? fabsf(to - v[0]) / fade_s : 0.f;
    if (fade_s <= 0.f) v[0] = to;
}
static void veil_step(f32 v[3], f32 dt) {
    const f32 d = v[1] - v[0], s = v[2] * dt;
    v[0] = fabsf(d) <= s || v[2] <= 0.f ? v[1] : v[0] + (d > 0.f ? s : -s);
}
static void veils_step(f32 dt) {
    for (u32 i = 0; i < s_veil_n;) {
        struct Veil *v = &s_veil[i];
        veil_step(v->alpha, dt), veil_step(v->there, dt);
        if (v->alpha[0] >= 1.f && v->alpha[1] >= 1.f && v->there[0] >= 1.f && v->there[1] >= 1.f)
            *v = s_veil[--s_veil_n]; /* as anybody else */
        else i++;
    }
}
void osk_actors_set_alpha(u32 ref, f32 alpha, f32 fade_s) {
    struct Veil *v = veil_find(ref, alpha < 1.f);
    if (v) veil_to(v->alpha, alpha, fade_s);
}
void osk_actors_set_presence(u32 ref, f32 to, f32 fade_s) {
    struct Veil *v = veil_find(ref, to < 1.f);
    if (v) veil_to(v->there, to, fade_s);
}
void osk_actors_clear_looks(void) { s_veil_n = 0; }
f32 osk_actors_opacity(u32 ref, f32 *film) {
    const struct Veil *v = veil_find(ref, 0);
    const f32 a = v ? v->alpha[0] : 1.f, there = v ? v->there[0] : 1.f;
    const Actor *who = there < 1.f && film ? find_actor(ref) : NULL;
    if (film) *film = (who && who->leaves ? fminf(1.f, there * VEIL_FILM_LEAVES) : there) * (a < VEIL_FILM_FROM ? a / VEIL_FILM_FROM : 1.f);
    return a * there;
}
static u16 s_emit_fade;   /* the actor being drawn: OskDrawItem.dither_fade */
static int veil_begin(const Actor *a) { /* 0 = nothing of it is drawn */
    struct Veil *v = s_veil_n ? veil_find(a->ref_id, 0) : NULL;
    s_emit_fade = 0;
    if (!v) return 1;
    v->used = G.frame;
    const f32 c = v->alpha[0] * v->there[0];
    if (c <= 0.005f) return 0;
    if (c < 0.995f) s_emit_fade = (u16)(c * 254.f + 0.5f);
    return 1;
}

static OskActorLayersFn s_layers;
void osk_actors_set_layers(OskActorLayersFn fn) { s_layers = fn; }
/* As Skyrim's shader particles: from anywhere along a limb of the ragdoll straight away from it, any way from its last one. */
int osk_actors_emit_point(u32 ref_id, u32 *rng, f32 pos[3], f32 out[3]) {
    const Actor *a = find_actor(ref_id);
    if (!a || !a->model_valid || (!a->visible && a->dist > 3000.f)) return 0;
    const AnimSet *S = &G.sets[a->set];
    if (S->rag_n) { /* off its hide: the surfaces of the ragdoll's capsules, each as often as it is long */
        const OskRagdollBody *rb = rag_bodies(rag_def_of(S));
        f32 all = 0.f, at = 0.f;
        for (int pass = 0; pass < 2; pass++) {
            for (u32 i = 0; i < S->rag_n; i++) {
                const OskRagdollBody *q = &rb[i];
                const f32 x[3] = {q->b[0] - q->a[0], q->b[1] - q->a[1], q->b[2] - q->a[2]};
                const f32 len = sqrtf(x[0] * x[0] + x[1] * x[1] + x[2] * x[2]), much = S->rag_bone[i] >= 0 ? len + 2.f * q->radius : 0.f;
                if (!pass) { all += much; continue; }
                if (much <= 0.f || (at -= much) > 0.f) continue;
                f32 w[12], c[3], n[3], along = 0.f, l = 0.f;
                mat34_mul(a->model_w, a->model[S->rag_bone[i]], w);
                const f32 t = rng_f(rng) * (len + 2.f * q->radius) - q->radius, on = t < 0.f ? 0.f : t > len ? len : t; /* along it, from a */
                for (int k = 0; k < 3; k++) c[k] = q->a[k] + (len > 1e-3f ? x[k] * on / len : 0.f), n[k] = rng_f(rng) * 2.f - 1.f;
                for (int k = 0; k < 3; k++) along += len > 1e-3f ? n[k] * x[k] / len : 0.f;
                for (int k = 0; k < 3; k++) n[k] += len > 1e-3f ? x[k] / len * ((t - on) / q->radius - along) : 0.f, l += n[k] * n[k];
                l = l > 1e-8f ? 1.f / sqrtf(l) : 0.f;
                for (int k = 0; k < 3; k++) c[k] += n[k] * l * q->radius;
                l = 0.f;
                for (int k = 0; k < 3; k++) {
                    pos[k] = w[k * 4] * c[0] + w[k * 4 + 1] * c[1] + w[k * 4 + 2] * c[2] + w[k * 4 + 3];
                    out[k] = w[k * 4] * n[0] + w[k * 4 + 1] * n[1] + w[k * 4 + 2] * n[2], l += out[k] * out[k];
                }
                l = l > 1e-8f ? 1.f / sqrtf(l) : 0.f;
                for (int k = 0; k < 3; k++) out[k] = l > 0.f ? out[k] * l : k == 2;
                return 1;
            }
            at = all * rng_f(rng);
        }
    }
    int b = S->rag_n ? S->rag_bone[(u32)(rng_f(rng) * (f32)S->rag_n) % S->rag_n] : (int)((u32)(rng_f(rng) * (f32)S->skel.bone_count) % S->skel.bone_count);
    if (b < 0) return 0;
    f32 w[12];
    mat34_mul(a->model_w, a->model[b], w);
    int parent = S->skel.parent[b], ends = 1;
    for (u32 i = 0; i < S->skel.bone_count && ends; i++) ends = S->skel.parent[i] != b;
    f32 d[3], l = 0.f;
    for (int k = 0; k < 3; k++) pos[k] = w[k * 4 + 3], d[k] = rng_f(rng) * 2.f - 1.f;
    if (parent >= 0 && !ends) {
        f32 pw[12], y2 = 0.f, dy = 0.f;
        mat34_mul(a->model_w, a->model[parent], pw);
        const f32 t = rng_f(rng);
        for (int k = 0; k < 3; k++) pos[k] = pw[k * 4 + 3] + (pos[k] - pw[k * 4 + 3]) * t;
        for (int k = 0; k < 3; k++) y2 += w[k * 4 + 1] * w[k * 4 + 1], dy += w[k * 4 + 1] * d[k];
        for (int k = 0; k < 3 && y2 > 1e-8f; k++) d[k] -= w[k * 4 + 1] * dy / y2;
    }
    for (int k = 0; k < 3; k++) l += d[k] * d[k];
    l = l > 1e-8f ? 1.f / sqrtf(l) : 0.f;
    for (int k = 0; k < 3; k++) out[k] = l > 0.f ? d[k] * l : k == 2;
    return 1;
}
int osk_actors_node_xform(u32 ref_id, u32 node, f32 out[12]) {
    const Actor *a = find_actor(ref_id);
    if (!a || !a->model_valid) return 0;
    const int b = node ? osk_anim_skeleton_find(&G.sets[a->set].skel, node) : -1;
    if (node && b < 0) return 0;
    if (b < 0) memcpy(out, a->model_w, 12 * sizeof(f32));
    else mat34_mul(a->model_w, a->model[b], out);
    return 1;
}
/* Body `b` of the ragdoll as the last pose has it, in the world: its two ends. 0 = this skeleton has no such bone. */
static int limb_ends(const Actor *a, const AnimSet *S, const OskRagdollBody *b, u32 i, f32 e[2][3]) {
    const int n = i < S->rag_n ? S->rag_bone[i] : osk_anim_skeleton_find(&S->skel, b->bone);
    if (n < 0) return 0;
    f32 m[12];
    mat34_mul(a->model_w, a->model[n], m);
    for (int c = 0; c < 3; c++) {
        e[0][c] = m[c * 4] * b->a[0] + m[c * 4 + 1] * b->a[1] + m[c * 4 + 2] * b->a[2] + m[c * 4 + 3];
        e[1][c] = m[c * 4] * b->b[0] + m[c * 4 + 1] * b->b[1] + m[c * 4 + 2] * b->b[2] + m[c * 4 + 3];
    }
    return 1;
}
static f32 model_scale(const Actor *a) {
    return sqrtf(a->model_w[0] * a->model_w[0] + a->model_w[4] * a->model_w[4] + a->model_w[8] * a->model_w[8]);
}
u32 osk_actors_shoulders(u32 ref_id, f32 (*out)[4], u32 cap) {
    static u32 up[5];
    if (!up[0]) {
        const char *const bones[5] = {"NPC Spine2 [Spn2]", "NPC Neck [Neck]", "NPC L UpperArm [LUar]", "NPC R UpperArm [RUar]", "NPC Head [Head]"};
        for (int i = 0; i < 5; i++) up[i] = osk_anim_name_hash(bones[i]);
    }
    const Actor *a = find_actor(ref_id);
    const AnimSet *S = a ? &G.sets[a->set] : NULL;
    const OskRagdollDef *df = a && a->model_valid && S->head_bone >= 0 && G.rag_data ? rag_def_of(S) : NULL;
    if (!df) return 0;
    const OskRagdollBody *b = rag_bodies(df);
    const f32 k = model_scale(a);
    u32 n = 0;
    for (int u = 4; u >= 0; u--) /* (the head first) */
        for (u32 i = 0; i < df->body_count; i++) {
            f32 e[2][3];
            if (b[i].bone != up[u] || !limb_ends(a, S, &b[i], i, e)) continue;
            const f32 d[3] = {e[1][0] - e[0][0], e[1][1] - e[0][1], e[1][2] - e[0][2]}, r = b[i].radius * k, l = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
            const u32 m = r > 0.f ? l < r * 0.5f ? 0u : l < r * 2.f ? 1u : 2u : 0u;
            for (u32 s = 0; s <= m && n < cap; s++, n++) {
                const f32 t = m ? (f32)s / (f32)m : 0.5f;
                for (int c = 0; c < 3; c++) out[n][c] = e[0][c] + d[c] * t;
                out[n][3] = r;
            }
        }
    return n;
}
/* How far along o + t*d (unit length) a body that lies there is met, `more` thicker than it is; < 0: not within range. Its
 * capsule stands upright on its feet wherever the fall left the rest: the air above the dead was theirs, their heads weren't. */
static f32 lying_met(const Actor *a, const f32 o[3], const f32 d[3], f32 range, f32 more) {
    const AnimSet *S = &G.sets[a->set];
    const OskRagdollDef *df = G.rag_data ? rag_def_of(S) : NULL;
    const OskRagdollBody *b = df ? rag_bodies(df) : NULL;
    const f32 k = model_scale(a), q[3] = {o[0] + d[0] * range, o[1] + d[1] * range, o[2] + d[2] * range};
    const u32 count = df ? df->body_count : S->skel.bone_count < MAX_BONES ? S->skel.bone_count : MAX_BONES;
    f32 best = -1.f;
    for (u32 i = 0; i < count; i++) {
        f32 e[2][3], on[3], ax[3], r;
        if (df) {
            if (!limb_ends(a, S, &b[i], i, e)) continue;
            r = b[i].radius * k + more;
        } else { /* no ragdoll: from bone to bone */
            const s32 up = S->skel.parent[i];
            if (up <= 0 || (u32)up >= i) continue;
            for (int c = 0; c < 3; c++)
                for (int j = 0; j < 2; j++) {
                    const f32 *w = a->model_w + c * 4, *m = a->model[j ? (u32)up : i];
                    e[j][c] = w[0] * m[3] + w[1] * m[7] + w[2] * m[11] + w[3];
                }
            r = 8.f * k + more;
        }
        const f32 d2 = osk_closest_seg_seg(o, q, e[0], e[1], on, ax);
        if (d2 > r * r) continue;
        const f32 s = (on[0] - o[0]) * d[0] + (on[1] - o[1]) * d[1] + (on[2] - o[2]) * d[2] - sqrtf(r * r - d2);
        if (best < 0.f || s < best) best = s > 0.f ? s : 0.f;
    }
    return best;
}
u32 osk_actors_limb_at(u32 ref_id, f32 at[3], const f32 dir[3]) {
    const Actor *a = find_actor(ref_id);
    const AnimSet *S = a ? &G.sets[a->set] : NULL;
    const OskRagdollDef *df = a && a->model_valid && G.rag_data ? rag_def_of(S) : NULL;
    if (!df) return 0;
    const OskRagdollBody *b = rag_bodies(df);
    const f32 k = model_scale(a);
    const f32 p[3] = {at[0] - dir[0] * 20.f, at[1] - dir[1] * 20.f, at[2] - dir[2] * 20.f}, q[3] = {at[0] + dir[0] * 100.f, at[1] + dir[1] * 100.f, at[2] + dir[2] * 100.f};
    f32 best = 1e9f, to[3] = {0.f, 0.f, 0.f};
    u32 bone = 0;
    for (u32 i = 0; i < df->body_count; i++) {
        f32 e[2][3], on[3], ax[3];
        if (!limb_ends(a, S, &b[i], i, e)) continue;
        const f32 d = sqrtf(osk_closest_seg_seg(p, q, e[0], e[1], on, ax)), r = b[i].radius * k;
        const f32 s = (on[0] - p[0]) * dir[0] + (on[1] - p[1]) * dir[1] + (on[2] - p[2]) * dir[2];
        /* the first one it goes into; else the one it passes nearest */
        const f32 in = d < r ? s - sqrtf(r * r - d * d) : 1000.f + d - r;
        if (in >= best) continue;
        best = in, bone = b[i].bone;
        for (int c = 0; c < 3; c++) to[c] = d < r ? p[c] + dir[c] * in : on[c] + (ax[c] - on[c]) * (d - r) / d;
    }
    if (bone) memcpy(at, to, sizeof to);
    return bone;
}
static const OskMembrane *s_emit_layer[OSK_LAYER_KINDS][4]; /* of the actor being drawn */
static u32 s_emit_layers[OSK_LAYER_KINDS], s_emit_kind;
static const OskBodyClip *s_emit_clip; /* what the mesh being drawn does (NULL nothing) */
static int s_emit_bare;                /* so much of it is gone that it throws no shadow */

static int emit(OskDrawList *out, OskGpuMesh g, const OskResSubmeshInfo *sub, u32 d, const f32 *w, const f32 *bones,
                const Actor *a, u8 sun_shade) {
    if (out->count >= out->capacity) return 0;
    /* what of its look is not its material's: a script's sequence, the holes of an effect shader */
    const OskMembrane *const *worn = s_emit_layer[s_emit_kind];
    const u32 worn_n = s_emit_layers[s_emit_kind];
    OskBodyLook look;
    int looks = s_emit_clip ? osk_body_clip_look(s_emit_clip, sub->pass == OSK_PASS_ALPHA_TEST ? OSK_BODYFX_CUTOUT : sub->pass == OSK_PASS_TRANSLUCENT ? OSK_BODYFX_BLENDED : OSK_BODYFX_SOLID, &look) : 0;
    const int cut_away = looks < 0;
    if (worn_n) looks = osk_look_holes(&look, looks, worn, worn_n, sub->pass);
    s_emit_bare |= looks < 0 || (looks && (look.holes || look.cut > 96.f));
    if (looks < 0) { /* a layer that does not mind the skin's own holes is still there without the skin */
        int stays = 0;
        const int faded = cut_away && osk_body_clip_began(s_emit_clip, sub->pass == OSK_PASS_ALPHA_TEST ? OSK_BODYFX_CUTOUT : sub->pass == OSK_PASS_TRANSLUCENT ? OSK_BODYFX_BLENDED : OSK_BODYFX_SOLID);
        for (u32 k = 0; faded && k < worn_n; k++) stays |= (worn[k]->flags & OSK_EFSH_F_IGNORE_BASE_ALPHA) != 0;
        if (!stays) return 1;
    }
    OskDrawItem *it = &out->items[out->count++];
    memset(it->tint, 0, sizeof it->tint);
    memset(it->actor_tint, 0, sizeof it->actor_tint);
    it->sun_shade = sun_shade; /* T-CHARS3: the whole actor (skin, clothes, hair, attachments) in or out of the sun */
    it->lod_cell_mask = 0;
    if (s_emit_fade) {
        if (sub->pass == OSK_PASS_TRANSLUCENT) it->tint[0] = it->tint[1] = it->tint[2] = 255, it->tint[3] = (u8)s_emit_fade;
        else it->dither_fade = s_emit_fade | OSK_FADE_VEIL;
    }
    it->snow = OSK_DRAW_BODY;
    if (looks > 0) osk_look_push(out, it, &look);
    if (a && sub->shader == OSK_SHADER_SKIN) memcpy(it->actor_tint, a->skin_tint, 4);
    else if (a && sub->shader == OSK_SHADER_HAIR) memcpy(it->actor_tint, a->hair_tint, 4);
    u32 pass = sub->pass, dd = pass == OSK_PASS_TRANSLUCENT ? 0xFFFFFFu - d : d;
    u32 shader = pass == OSK_PASS_TRANSLUCENT ? 0 : sub->shader;
    u32 mat = pass == OSK_PASS_TRANSLUCENT ? 0 : sub->material_sort;
    if (looks > 0 && look.cut >= 0.f && pass == OSK_PASS_ALPHA_TEST) shader = mat = 0; /* a skin that goes comes first: what is under it is then only drawn where it has gone */
    it->sort_key = ((u64)(pass & 0xFu) << OSK_SORT_PASS_SHIFT) | ((u64)(shader & 0x3Fu) << OSK_SORT_SHADER_SHIFT) |
                   ((u64)(mat & 0x3FFFFFFFu) << OSK_SORT_MATERIAL_SHIFT) | (u64)dd;
    if (s_emit_fade) /* the body's pieces together, then its own see-through ones */
        it->sort_key = ((u64)OSK_PASS_TRANSLUCENT << OSK_SORT_PASS_SHIFT) | ((0xFFFFFFu - d) & ~1u) | (pass == OSK_PASS_TRANSLUCENT);
    it->mesh = g;
    it->submesh = sub->submesh;
    it->pass = (u8)pass;
    it->lod = 0;
    it->world = w;
    it->bones = bones;
    for (u32 k = 0; k < worn_n && (pass == OSK_PASS_OPAQUE || pass == OSK_PASS_ALPHA_TEST); k++)
        if ((looks >= 0 || (worn[k]->flags & OSK_EFSH_F_IGNORE_BASE_ALPHA)) && (!(worn[k]->flags & OSK_EFSH_F_SKIN_ONLY) || sub->shader == OSK_SHADER_SKIN))
            osk_membrane_push(out, it, worn[k], 0);
    if (looks < 0) out->count--;
    return 1;
}

static f32 s_detail_px = 120.f;
void osk_actors_set_detail_px(f32 px) { s_detail_px = px > 0.f ? px : 0.f; }

void osk_actors_set_spawn_radius(f32 units) { G.cfg.spawn_radius = units, G.cfg.despawn_radius = units + 1000.f; }
void osk_actors_set_far_cull_px(f32 px) { s_far_cull_px = px > 0.f ? px : 0.f; }

void osk_actors_set_occ_test(OskActorOccTestFn fn) { s_occ_test = fn; }

void osk_actors_set_room_test(OskActorRoomTestFn fn) { s_room_test = fn; }

static OskShadowCap s_shadow[OSK_ACTOR_SHADOWS];
static u32 s_shadow_n;
static int s_shadows_on;
void osk_actors_set_shadows(int on) { s_shadows_on = on; }
const OskShadowCap *osk_actors_shadows(u32 *n) {
    *n = s_shadow_n;
    return s_shadow;
}

static f32 mesh_size(OskResMesh m) { /* half its longest way across; unknown: large */
    f32 mn[3], mx[3], d = 0.f;
    if (!osk_res_mesh_bounds(m, mn, mx)) return 1e6f;
    for (int i = 0; i < 3; i++) d = fmaxf(d, mx[i] - mn[i]);
    return 0.5f * d;
}

u32 osk_actors_build_draws(const OskFrameView *v, OskDrawList *out) {
    if (!G.ok || !out) return 0;
    struct {
        const Actor *a;
        const f32 *w;
        f32 dist;
    } cast[12];
    u32 cast_n = 0;
    u64 t0 = osk_time_us();
    u32 start = out->count, attach = 0;
    G.stats.detail_skipped = 0;
    G.stats.far_culled = s_upd_far_culled;
    G.stats.occ_culled = s_upd_occ_culled;
    s_upd_far_culled = s_upd_occ_culled = 0;
    /* T-ACTLOD: projected height (px at 544 lines) of a 128-unit actor at distance d = 128 * scale * k / d */
    const f32 k_px = 272.f / tanf(0.5f * (v->fov_y > 0.01f ? v->fov_y : 1.134f));
    G.stats.sun_shaded = 0;
    f32 range = v->z_far > v->z_near ? v->z_far - v->z_near : 1.f;
    for (u32 i = 0; i < G.cfg.max_actors; i++) {
        Actor *a = &G.actors[i];
        if (!a->active || !a->visible || a->draw_culled || !a->model_valid) continue;
        f32 a_scale = a->scale;
        f32 body_h = a->cap_top > 128.f ? a->cap_top : 128.f;
        f32 body_r = a->cap_rad > 32.f ? a->cap_rad : 32.f;
        if (s_far_cull_px > 0.f && a->dist > 1.f && !a->talking && !a->combat &&
            !(G.sets[a->set].set_flags & OSK_ASET_DRAGON)) {
            f32 h_px = body_h * a->scale * k_px / a->dist;
            if (h_px < s_far_cull_px) {
                G.stats.far_culled++;
                continue;
            }
            f32 hi = s_far_cull_px * 1.25f;
            if (h_px < hi) {
                f32 f = (h_px - s_far_cull_px) / (hi - s_far_cull_px);
                if (f < 0.05f) {
                    G.stats.far_culled++;
                    continue;
                }
                a_scale *= f;
            }
        }
        if (v->interior && s_room_test) {
            f32 center[3] = {a->pos[0], a->pos[1], a->pos[2] + body_h * 0.5f * a_scale};
            f32 rad = (body_r > body_h * 0.5f ? body_r : body_h * 0.5f) * a_scale + 16.f;
            if (!s_room_test(center, rad)) {
                G.stats.occ_culled++;
                continue;
            }
        }
        if (s_occ_test && a->q_dir != 2 && a->dist > 550.f) { /* (never let 1-2 frame stale 128x72 Hi-Z flicker close-up NPCs) */
            f32 wr = body_r * a_scale + 16.f;
            f32 mn[3] = {a->pos[0] - wr, a->pos[1] - wr, a->pos[2] - 8.f};
            f32 mx[3] = {a->pos[0] + wr, a->pos[1] + wr, a->pos[2] + body_h * a_scale + 24.f};
            if (s_occ_test(mn, mx)) {
                G.stats.occ_culled++;
                continue;
            }
        }
        if (!veil_begin(a)) continue;
        s_emit_kind = OSK_LAYER_BODY;
        for (int k = 0; k < OSK_LAYER_KINDS; k++) s_emit_layers[k] = s_layers ? s_layers(a->ref_id, k, a->pos[2], body_h * a_scale, s_emit_layer[k], 4) : 0;
        f32 t = (a->dist - v->z_near) / range;
        t = t < 0 ? 0 : t > 1 ? 1 : t;
        u32 d = (u32)(t * 16777215.0f);
        f32 sv = a->sun_vis < 0.f ? 1.f : a->sun_vis > 1.f ? 1.f : a->sun_vis;
        u8 shade = (u8)((1.f - sv) * 255.f + 0.5f); /* T-CHARS3 */
        G.stats.sun_shaded += shade != 0;
        f32 *w = (f32 *)osk_frame_alloc(12 * sizeof(f32), 16);
        if (!w) break;
        f32 c = cosf(a->heading) * a_scale, s = sinf(a->heading) * a_scale;
        w[0] = c;  w[1] = s; w[2] = 0;  w[3] = a->pos[0];
        w[4] = -s; w[5] = c; w[6] = 0;  w[7] = a->pos[1];
        w[8] = 0;  w[9] = 0; w[10] = a_scale; w[11] = a->pos[2];
        if (a->lean[0] != 0.f || a->lean[1] != 0.f) { /* a dragon in the air */
        const f32 cp = cosf(a->lean[0]), sp = sinf(a->lean[0]), cr = cosf(a->lean[1]), sr = sinf(a->lean[1]);
        const f32 R[3] = {c, -s, 0.f}, F[3] = {s * cp, c * cp, a->scale * sp}, U[3] = {-s * sp, -c * sp, a->scale * cp};
        for (int k = 0; k < 3; k++) w[k * 4] = R[k] * cr - U[k] * sr, w[k * 4 + 1] = F[k], w[k * 4 + 2] = U[k] * cr + R[k] * sr;
    }
    if (a->q_dir == 2 && a->qi_slot >= 0) { /* T-INTROVIS: riding a cart idle: the vehicle's full rotation */
            const f32 rot[3] = {a->q_anchor_rot[0], a->q_anchor_rot[1], steps_in(a) && a->q_ease_t > 0.f ? a->heading : a->q_anchor_rot[2]};
            f32 r[9];
            osk_refr_rot3(rot, r);
            for (int k = 0; k < 3; k++)
                w[k * 4] = r[k * 3] * a_scale, w[k * 4 + 1] = r[k * 3 + 1] * a_scale, w[k * 4 + 2] = r[k * 3 + 2] * a_scale;
        }
        if (a->collapse) { /* A1: killed without a death clip: the frozen pose topples onto its side (roll about +Y) */
            f32 k = clampf(a->combat_t / 0.7f, 0.f, 1.f), roll = 1.45f * k * k;
            f32 cr = cosf(roll), sr = sinf(roll);
            /* R = Rh * Ry(roll): rows (c cr, s, c sr), (-s cr, c, -s sr), (-sr, 0, cr), all * scale */
            w[0] = c * cr; w[1] = s; w[2] = c * sr;
            w[4] = -s * cr; w[5] = c; w[6] = -s * sr;
            w[8] = -sr * a_scale; w[9] = 0; w[10] = cr * a_scale;
            w[11] = a->pos[2] + (a->cap_rad > 0.f ? a->cap_rad : 20.f) * 0.5f * a_scale * sr;
        }
        const f32 h_px_act = a->dist > 1.f ? (128.f * a->scale * k_px / a->dist) : 9999.f;
        const int person = (G.sets[a->set].set_flags & OSK_ASET_HUMAN) != 0;
        const f32 body_px = h_px_act / 128.f * fmaxf(1.f, body_h / 128.f); /* (a dragon is more than a man is) */
        const int far = s_detail_px > 0.f && h_px_act < (s_detail_px > 165.f ? s_detail_px : 165.f);
        /* What it carries, once it is far off: by what each thing still measures there. (All of it went at 100 px of the body:
         * a guard's shield, as big as his chest, vanished at 550 units.) */
        const f32 att_px = a->combat || a->talking || h_px_act >= 100.f ? 0.f : s_far_cull_px > 15.f ? 32.f : 6.f; /* (Performance: 18; what else is that small is left out there too) */
        const f32 hair_px = s_far_cull_px > 15.f ? 45.f : 0.f; /* (the head is 10 px there) */
        const f32 att_k = 2.f * a->scale * k_px / (a->dist > 1.f ? a->dist : 1.f);
        /* beheaded: the head's submeshes are drawn where the loose head is (or not at all without one) */
        const struct Sever *hsv = a->beheaded && a->sever ? &G.sever[a->sever - 1] : NULL;
        const f32 *hw = hsv ? sever_world(a) : NULL;
        const int stump = hsv && hsv->neck_m && a->pal[hsv->neck_m - 1]; /* the game's neck stump replaces the head's neck */
        /* Far silhouette LOD (< 25 px tall, non-combat/non-dialogue/non-dragon): skip tiny hands/feet/jewelry
         * detail meshes so far NPCs cost 2-4 draws instead of 6-8 draws while staying visible from much farther away.
         * The head and its hair or helmet stay: without them one sees that somebody is headless. */
        const int far_sil = !a->combat && !a->talking && !(G.sets[a->set].set_flags & OSK_ASET_DRAGON) && h_px_act < 25.f;
        for (u32 m = 0; m < a->mesh_count; m++) {
            if (!a->pal[m]) continue;
            const OskResSubmeshInfo *subs = NULL;
            u32 n = 0;
            OskGpuMesh g = osk_res_mesh_draw_info(a->res[m], &subs, &n, NULL);
            if (!g) continue;
            SkinSlot *sk = &G.skins[a->skin[m]];
            s_emit_clip = a->clip[m].clip ? &a->clip[m] : NULL, s_emit_bare = 0;
            const int gore = hsv && hsv->gore_m == m + 1; /* the head's cap: all of it goes with the head */
            const u64 hm = gore ? ~0ull : a->beheaded ? skin_head_mask(sk) : 0;
            const OskAnimMat34 *hp = NULL; /* the head's palette: the pose at the cut */
            if (hm && hw) {
                OskAnimMat34 *p = (OskAnimMat34 *)osk_frame_alloc(sizeof(OskAnimMat34) * (sk->entries ? sk->entries : 1), 16);
                if (p) osk_anim_skin_matrices((const OskAnimMat34 *)hsv->model0, sk->entry_skel, (const OskAnimMat34 *)sk->entry_inv, sk->entries, p);
                hp = p;
            }
            int detail = person; /* a face's brows, lashes and hair; of a creature only what is see-through on a body that is not: a netch, an ice wraith and an exploding spider are nothing else */
            for (u32 k = 0; k < n && !detail && far; k++) detail = subs[k].pass != OSK_PASS_TRANSLUCENT && subs[k].shader != OSK_SHADER_EYE;
            if (!person && detail) detail = 128.f * body_px < 60.f;
            for (u32 k = 0; k < n; k++) {
                u32 sm = subs[k].submesh;
                if (sm >= sk->submesh_count || sk->subs[sm].palette_count == 0) continue;
                if (m >= a->head_first && m < a->head_end && osk_head_part_hidden(sk->subs[sm].body_part, a->covered)) continue;
                if (far && (subs[k].shader == OSK_SHADER_EYE || (detail && subs[k].pass == OSK_PASS_TRANSLUCENT && (subs[k].shader != OSK_SHADER_HAIR || h_px_act < hair_px)))) {
                    G.stats.detail_skipped++;
                    continue;
                }
                if (sm < 64 && (hm >> sm & 1)) {
                    if (hp && !emit(out, g, &subs[k], d, hw, (const f32 *)hp[sk->subs[sm].palette_first], a, shade)) goto done;
                    continue;
                }
                if (stump && sk->subs[sm].body_part == 230) continue;
                if (far_sil && m > 0) {
                    const u16 bp = sk->subs[sm].body_part;
                    const int head = h_px_act >= (s_far_cull_px > 15.f ? 22.f : 0.f) && ((m >= a->head_first && m < a->head_end) || bp == 30 || bp == 31 || bp == 42 || bp == 130 || bp == 131 || bp == 142 || bp == 230);
                    if (!head) {
                        G.stats.detail_skipped++;
                        continue;
                    }
                }
                if (!emit(out, g, &subs[k], d, w, (const f32 *)a->pal[m][sk->subs[sm].palette_first], a, shade)) goto done;
            }
            a->mesh_bare = (u16)((a->mesh_bare & ~(1u << m)) | (s_emit_bare ? 1u << m : 0u));
        }
        s_emit_clip = NULL;
        /* rigid attachments: world = actor_world * model[bone] (skip tiny distant sheathed gear on non-combat NPCs) */
        u8 wba = 0; /* issue #4: its weapon's blood, while it lasts */
        if (a->wblood_at > 0.f && !(wba = osk_weapon_blood_alpha(G.clock - a->wblood_at))) a->wblood_at = 0.f;
        for (u32 k = 0; k < a->attach_count && !bare(a); k++) {
            if (att_px > 0.f && a->att_res[k] && mesh_size(a->att_res[k]) * att_k < att_px) continue;
            const OskResSubmeshInfo *subs = NULL;
            u32 n = 0;
            const f32 *bend = NULL;
            OskGpuMesh g = att_bow(a, k, &subs, &n, &bend);
            if (!g) g = a->att_res[k] && att_seen(a, k) ? osk_res_mesh_draw_info(a->att_res[k], &subs, &n, NULL) : 0;
            if (!g) continue;
            f32 *aw = (f32 *)osk_frame_alloc(12 * sizeof(f32), 16);
            if (!aw) goto done;
            s_emit_kind = a->arm_kind && (int)k == a->arm_att ? OSK_LAYER_WEAPON : OSK_LAYER_GEAR;
            const int drop_blade = a->arm_dropped && (int)k == a->arm_att;
            u32 bone = a->att_bone[k], scb = 0;
            if (!a->combat_dead && a->arm_out && a->arm_kind && (int)k == a->arm_att) {
                const s16 hand = a->arm_kind == AK_BOW ? G.sets[a->set].off_bone : G.sets[a->set].hand_bone;
                if (hand >= 0) bone = (u32)hand, scb = a->arm_scb;
            }
            mat34_mul(w, a->model[bone], aw);
            f32 *sw = aw; /* issue 4: a drawn blade's scabbard stays on the sheath */
            if (scb && (sw = (f32 *)osk_frame_alloc(12 * sizeof(f32), 16)) == NULL) goto done;
            if (scb) mat34_mul(w, a->model[a->att_bone[k]], sw);
            for (u32 j = 0; j < n; j++) {
                /* If killed with weapon drawn, drop the blade instead of gluing it to the dead hand (keep empty scabbard). */
                if (drop_blade && !(subs[j].submesh < 32 && (a->arm_scb >> subs[j].submesh & 1))) continue;
                const f32 *bb = bend ? osk_bow_submesh_bones(a->bow, bend, subs[j].submesh) : NULL;
                if ((bend && !bb) || (a->att_role[k] == AT_ARROW && subs[j].pass == OSK_PASS_TRANSLUCENT)) continue; /* (the streak it flies with) */
                if (!emit(out, g, &subs[j], d, subs[j].submesh < 32 && (scb >> subs[j].submesh & 1) ? sw : aw, bb, NULL, shade)) goto done;
                attach++;
            }
            const u32 bn = (wba && !drop_blade) ? osk_res_mesh_blood_subs(a->att_res[k], &subs) : 0;
            if (bn && !a->wblood_seen) {
                a->wblood_seen = 1;
                OSK_LOGI("actor: %08x weapon blood drawn (%u submesh%s)", (unsigned)a->ref_id, bn, bn > 1 ? "es" : "");
            }
            for (u32 j = 0; j < bn; j++) {
                if (!emit(out, g, &subs[j], d, aw, NULL, NULL, shade)) goto done;
                OskDrawItem *it = &out->items[out->count - 1];
                it->tint[0] = it->tint[1] = it->tint[2] = 255, it->tint[3] = s_emit_fade ? (u8)(wba * s_emit_fade / 255u) : wba;
                attach++;
            }
        }
        s_emit_kind = OSK_LAYER_GEAR;
        for (u32 k = 0; k < a->prop_n; k++) {
            if (att_px > 0.f && mesh_size(a->prop_res[k]) * att_k < att_px) continue;
            const OskResSubmeshInfo *subs = NULL;
            u32 n = 0;
            const f32 *aw = NULL;
            OskGpuMesh g = prop_draw(a, k, w, &aw, &subs, &n);
            for (u32 j = 0; g && j < n; j++, attach++)
                if (!emit(out, g, &subs[j], d, aw, NULL, NULL, shade)) goto done;
        }
        /* (who rides in a cart throws none: the cart has none for theirs to go with) */
        if (s_shadows_on && !s_emit_fade && !v->interior && sv > 0.5f && !in_vehicle(a) && a->dist < 2200.f && !((G.sets[a->set].set_flags & OSK_ASET_DRAGON) && a->dstate)) {
            u32 at = cast_n; /* the nearest, in order */
            while (at && cast[at - 1].dist > a->dist) at--;
            if (at < OSK_ARRAY_COUNT(cast)) {
                if (cast_n < OSK_ARRAY_COUNT(cast)) cast_n++;
                for (u32 k = cast_n - 1; k > at; k--) cast[k] = cast[k - 1];
                cast[at].a = a, cast[at].w = w, cast[at].dist = a->dist;
            }
        }
    }
done:
    s_emit_fade = 0, s_emit_clip = NULL;
    memset(s_emit_layers, 0, sizeof s_emit_layers);
    s_shadow_n = 0;
    for (u32 k = 0; k < cast_n; k++)
        s_shadow_n += osk_shadow_rig_caps(&G.sets[cast[k].a->set].shadow, &G.sets[cast[k].a->set].skel, (const f32(*)[12])cast[k].a->model,
                                          cast[k].w, cast[k].dist > 600.f, s_shadow + s_shadow_n, OSK_ACTOR_SHADOWS - s_shadow_n);
    G.stats.draws = out->count - start;
    G.stats.attachments = attach;
    G.stats.build_us = (u32)(osk_time_us() - t0);
    return G.stats.draws;
}

static int emit_shadow_actor(OskDrawList *out, OskGpuMesh g, const OskResSubmeshInfo *sub, const f32 *w, const f32 *bones) {
    if (out->shadow_caster_count >= out->shadow_caster_capacity) return 0;
    if (sub->pass != OSK_PASS_OPAQUE && sub->pass != OSK_PASS_ALPHA_TEST) return 1;
    OskDrawItem *it = &out->shadow_casters[out->shadow_caster_count++];
    memset(it, 0, sizeof *it);
    it->mesh = g;
    it->submesh = sub->submesh;
    it->pass = (u8)sub->pass;
    it->world = w;
    it->bones = bones;
    return 1;
}

u32 osk_actors_build_shadow_casters(const OskFrameView *v, f32 radius, OskDrawList *out) {
    if (!G.ok || !v || !out || !out->shadow_casters || !out->shadow_caster_capacity || v->interior || v->world_map) return 0;
    if (v->sun_dir[2] <= 0.05f || radius <= 1.0f) return 0;
    f32 L[3] = {v->sun_dir[0], v->sun_dir[1], v->sun_dir[2]};
    f32 ll = sqrtf(L[0] * L[0] + L[1] * L[1] + L[2] * L[2]);
    if (ll < 1e-6f) return 0;
    L[0] /= ll; L[1] /= ll; L[2] /= ll;
    f32 up0[3] = {0.f, 0.f, 1.f};
    if (fabsf(L[2]) > 0.98f) { up0[0] = 0.f; up0[1] = 1.f; up0[2] = 0.f; }
    f32 R[3] = {up0[1] * L[2] - up0[2] * L[1], up0[2] * L[0] - up0[0] * L[2], up0[0] * L[1] - up0[1] * L[0]};
    f32 rl = sqrtf(R[0] * R[0] + R[1] * R[1] + R[2] * R[2]);
    if (rl > 1e-6f) { R[0] /= rl; R[1] /= rl; R[2] /= rl; }
    f32 U[3] = {L[1] * R[2] - L[2] * R[1], L[2] * R[0] - L[0] * R[2], L[0] * R[1] - L[1] * R[0]};
    f32 fx = -v->view[8], fy = -v->view[9], fl = sqrtf(fx * fx + fy * fy);
    if (fl > 1e-4f) { fx /= fl; fy /= fl; } else { fx = fy = 0.f; }
    const f32 cen[3] = {v->cam_pos[0] + fx * (radius * 0.30f), v->cam_pos[1] + fy * (radius * 0.30f), v->cam_pos[2]};
    const f32 lim = radius + 240.f;

    const u32 start = out->shadow_caster_count;
    for (u32 i = 0; i < G.cfg.max_actors; i++) {
        const Actor *a = &G.actors[i];
        if (!a->active || !a->model_valid || (!a->visible && !a->shadow_near)) continue;
        if (s_veil_n && osk_actors_opacity(a->ref_id, NULL) < 0.995f) continue; /* (a ghost throws no shadow) */
        /* Riders sitting inside carts cast no separate shadow (matching commit 8a64f543 & saving cart-ride GPU!). */
        if (in_vehicle(a)) continue;
        const f32 dx = a->pos[0] - cen[0], dy = a->pos[1] - cen[1], dz = a->pos[2] - cen[2];
        const f32 lx = R[0] * dx + R[1] * dy + R[2] * dz;
        if (fabsf(lx) > lim) continue;
        const f32 ly = U[0] * dx + U[1] * dy + U[2] * dz;
        if (fabsf(ly) > lim) continue;

        f32 *w = (f32 *)osk_frame_alloc(12 * sizeof(f32), 16);
        if (!w) break;
        const f32 a_scale = a->scale;
        const f32 c = cosf(a->heading) * a_scale, s = sinf(a->heading) * a_scale;
        w[0] = c;  w[1] = s; w[2] = 0;  w[3] = a->pos[0];
        w[4] = -s; w[5] = c; w[6] = 0;  w[7] = a->pos[1];
        w[8] = 0;  w[9] = 0; w[10] = a_scale; w[11] = a->pos[2];
        if (a->lean[0] != 0.f || a->lean[1] != 0.f) {
            const f32 cp = cosf(a->lean[0]), sp = sinf(a->lean[0]), cr = cosf(a->lean[1]), sr = sinf(a->lean[1]);
            const f32 Rv[3] = {c, -s, 0.f}, Fv[3] = {s * cp, c * cp, a_scale * sp}, Uv[3] = {-s * sp, -c * sp, a_scale * cp};
            for (int k = 0; k < 3; k++) w[k * 4] = Rv[k] * cr - Uv[k] * sr, w[k * 4 + 1] = Fv[k], w[k * 4 + 2] = Uv[k] * cr + Rv[k] * sr;
        }
        if (a->q_dir == 2 && a->qi_slot >= 0) {
            f32 r[9];
            osk_refr_rot3(a->q_anchor_rot, r);
            for (int k = 0; k < 3; k++)
                w[k * 4] = r[k * 3] * a_scale, w[k * 4 + 1] = r[k * 3 + 1] * a_scale, w[k * 4 + 2] = r[k * 3 + 2] * a_scale;
        }
        if (a->collapse) {
            f32 k = clampf(a->combat_t / 0.7f, 0.f, 1.f), roll = 1.45f * k * k;
            f32 cr = cosf(roll), sr = sinf(roll);
            w[0] = c * cr; w[1] = s; w[2] = c * sr;
            w[4] = -s * cr; w[5] = c; w[6] = -s * sr;
            w[8] = -sr * a_scale; w[9] = 0; w[10] = cr * a_scale;
            w[11] = a->pos[2] + (a->cap_rad > 0.f ? a->cap_rad : 20.f) * 0.5f * a_scale * sr;
        }
        for (u32 m = 0; m < a->mesh_count; m++) {
            if (!a->pal[m]) continue;
            const OskResSubmeshInfo *subs = NULL;
            u32 n = 0;
            OskGpuMesh g = osk_res_mesh_draw_info(a->res[m], &subs, &n, NULL);
            if (!g) continue;
            SkinSlot *sk = &G.skins[a->skin[m]];
            if (a->mesh_bare >> m & 1u) continue;
            if (a->sever && G.sever[a->sever - 1].gore_m == m + 1) continue; /* (the loose head casts none) */
            const u64 hm = a->beheaded ? skin_head_mask(sk) : 0;
            for (u32 k = 0; k < n; k++) {
                u32 sm = subs[k].submesh;
                if (sm >= sk->submesh_count || sk->subs[sm].palette_count == 0) continue;
                if (m >= a->head_first && m < a->head_end && osk_head_part_hidden(sk->subs[sm].body_part, a->covered)) continue;
                if (subs[k].shader == OSK_SHADER_EYE || (sm < 64 && (hm >> sm & 1))) continue;
                if (!emit_shadow_actor(out, g, &subs[k], w, (const f32 *)a->pal[m][sk->subs[sm].palette_first]))
                    return out->shadow_caster_count - start;
            }
        }
        for (u32 k = 0; k < a->attach_count && !bare(a); k++) {
            const OskResSubmeshInfo *subs = NULL;
            u32 n = 0;
            const f32 *bend = NULL;
            OskGpuMesh g = att_bow(a, k, &subs, &n, &bend);
            if (!g) g = a->att_res[k] && att_seen(a, k) ? osk_res_mesh_draw_info(a->att_res[k], &subs, &n, NULL) : 0;
            if (!g) continue;
            f32 *aw = (f32 *)osk_frame_alloc(12 * sizeof(f32), 16);
            if (!aw) return out->shadow_caster_count - start;
            const int drop_blade = a->arm_dropped && (int)k == a->arm_att;
            u32 bone = a->att_bone[k], scb = 0;
            if (!a->combat_dead && a->arm_out && a->arm_kind && (int)k == a->arm_att) {
                const s16 hand = a->arm_kind == AK_BOW ? G.sets[a->set].off_bone : G.sets[a->set].hand_bone;
                if (hand >= 0) bone = (u32)hand, scb = a->arm_scb;
            }
            mat34_mul(w, a->model[bone], aw);
            f32 *sw = aw; /* issue 4: as drawn */
            if (scb && (sw = (f32 *)osk_frame_alloc(12 * sizeof(f32), 16)) == NULL) return out->shadow_caster_count - start;
            if (scb) mat34_mul(w, a->model[a->att_bone[k]], sw);
            for (u32 j = 0; j < n; j++) {
                if (drop_blade && !(subs[j].submesh < 32 && (a->arm_scb >> subs[j].submesh & 1))) continue;
                const f32 *bb = bend ? osk_bow_submesh_bones(a->bow, bend, subs[j].submesh) : NULL;
                if (bend && !bb) continue;
                if (!emit_shadow_actor(out, g, &subs[j], subs[j].submesh < 32 && (scb >> subs[j].submesh & 1) ? sw : aw, bb))
                    return out->shadow_caster_count - start;
            }
        }
        for (u32 k = 0; k < a->prop_n; k++) {
            const OskResSubmeshInfo *subs = NULL;
            u32 n = 0;
            const f32 *aw = NULL;
            OskGpuMesh g = prop_draw(a, k, w, &aw, &subs, &n);
            for (u32 j = 0; g && j < n; j++)
                if (!emit_shadow_actor(out, g, &subs[j], aw, NULL)) return out->shadow_caster_count - start;
        }
    }
    return out->shadow_caster_count - start;
}

const OskActorStats *osk_actors_stats(void) { return &G.stats; }

void osk_actors_gaits(u32 *walk, u32 *run) {
    *walk = *run = 0;
    for (u32 i = 0; G.ok && i < G.cfg.max_actors; i++) {
        const Actor *a = &G.actors[i];
        if (!a->active || a->combat || a->walk_w < 0.5f || !(G.sets[a->set].set_flags & OSK_ASET_HUMAN)) continue;
        ++*(a->run_w > 0.4f ? run : walk);
    }
}

f32 osk_actors_pose_distance(u32 i, u32 *sum) {
    static OskAnimPose pose; /* own scratch, as osk_actors_debug_info: the main thread's */
    static OskAnimMat34 bind[OSK_ANIM_MAX_BONES];
    if (!G.ok || i >= G.cfg.max_actors || !G.actors[i].active || !G.actors[i].model_valid) return -1.f;
    const Actor *a = &G.actors[i];
    const OskAnimSkeleton *S = &G.sets[a->set].skel;
    osk_anim_pose_bind(S, &pose);
    osk_anim_model_matrices(S, &pose, bind);
    f32 far = 0.f;
    u32 h = 2166136261u;
    for (u32 b = 0; b < S->bone_count; b++)
        for (u32 k = 0; k < 12u; k++) {
            if (k % 4u == 3u) continue;
            const f32 v = a->model[b][k];
            far += fabsf(v - bind[b][k]);
            h = (h ^ (u32)(s32)(v * 2000.f)) * 16777619u;
        }
    if (sum) *sum = h;
    return S->bone_count ? far / (f32)S->bone_count : -1.f;
}
int osk_actors_debug_info(u32 i, OskActorInfo *o) {
    if (!G.ok || i >= G.cfg.max_actors || !G.actors[i].active) return 0;
    const Actor *a = &G.actors[i];
    memset(o, 0, sizeof *o);
    o->ref_id = a->ref_id;
    o->npc_id = a->npc_id;
    memcpy(o->pos, a->pos, sizeof o->pos);
    o->heading = a->heading;
    o->scale = a->scale;
    o->mode = a->mode;
    o->bone_count = G.sets[a->set].skel.bone_count;
    o->mesh_count = a->mesh_count;
    for (u32 m = 0; m < a->mesh_count; m++) {
        o->meshes_ready += a->res[m] && osk_res_mesh_gpu(a->res[m]) && a->skin[m] >= 0 && G.skins[a->skin[m]].state == SKIN_READY;
        o->meshes_failed += !a->res[m] || osk_res_state(a->res[m]) == OSK_RES_FAILED || a->skin[m] < 0 ||
                            G.skins[a->skin[m]].state == SKIN_FAILED;
    }
    o->model = a->model_valid ? (const f32 *)a->model : NULL;
    const OskSimActor *sm = a->sim >= 0 ? &G.sims[a->sim] : NULL;
    const OskRecSchedEntry *e = sm && a->entry >= 0 ? osk_sched_entry(&G.sched, sm->row, (u32)a->entry) : NULL;
    o->package = e ? e->package : 0;
    o->speed = a->speed;
    o->walk_w = a->walk_w;
    o->run_w = a->run_w;
    o->turn_w = a->turn_w;
    o->attach_count = a->attach_count;
    for (u32 k = 0; k < a->prop_n; k++) o->props += (a->prop_on >> k & 1) && osk_res_mesh_gpu(a->prop_res[k]);
    o->furn_state = a->furn_state;
    o->furn_kind = a->furn_kind;
    o->furn_ref = a->furn_state ? a->furn_ref : 0;
    o->path_points = a->path_n;
    o->combat = a->combat;
    o->dead = a->combat_dead;
    o->drawn = a->visible && !a->draw_culled;
    o->sun_hits = a->sun_hits;
    o->sun_vis = a->sun_vis < 0.f ? 1.f : a->sun_vis;
    o->look_yaw = a->look_cur;
    o->look_pitch = a->look_pcur;
    o->look_w = a->look_w;
    o->look_target = a->look_ref;
    o->skeleton = G.sets[a->set].desc ? G.sets[a->set].desc->skeleton : "";
    for (u32 m = 0; m < a->mesh_count; m++)
        if (a->skin[m] >= 0 && G.skins[a->skin[m]].state == SKIN_READY) o->skin_unmapped += G.skins[a->skin[m]].unmapped;
    o->hover = a->hover;
    o->dragon_state = a->dstate;
    o->directed = a->q_dir;
    memcpy(o->goal, a->q_dir ? a->q_goal : a->goal, sizeof o->goal);
    o->clip = a->q_dir == 2 && a->qi_slot >= 0 ? (u32)G.sets[a->set].qidle[a->qi_slot].key : 0;
    o->tied = a->q_tied;
    o->ragdoll = a->rag;
    o->talking = a->talking;
    o->hands = -1.f;
    if (a->model_valid) {
        const OskAnimSkeleton *K = &G.sets[a->set].skel;
        const int l = osk_anim_skeleton_find(K, osk_anim_name_hash("NPC L Hand [LHnd]")), r = osk_anim_skeleton_find(K, osk_anim_name_hash("NPC R Hand [RHnd]"));
        if (l >= 0 && r >= 0) {
            const f32 *x = a->model[l], *y = a->model[r];
            o->hands = sqrtf((x[3] - y[3]) * (x[3] - y[3]) + (x[7] - y[7]) * (x[7] - y[7]) + (x[11] - y[11]) * (x[11] - y[11]));
        }
    }
    return 1;
}

int osk_actors_sim_info(u32 ref, OskActorSimInfo *o) {
    if (!G.ok) return 0;
    s16 i = sim_index(ref);
    if (i < 0) return 0;
    const OskSimActor *sm = &G.sims[i];
    memset(o, 0, sizeof *o);
    const Actor *a = sm->slot ? &G.actors[sm->slot - 1] : NULL;
    o->world = a ? G.loc.world : sm->loc.world;
    o->cell = a ? G.loc.cell : sm->loc.cell;
    memcpy(o->pos, a ? a->pos : sm->pos, sizeof o->pos);
    int entry = a ? a->entry : sm->entry;
    const OskRecSchedEntry *e = entry >= 0 ? osk_sched_entry(&G.sched, sm->row, (u32)entry) : NULL;
    o->package = e ? e->package : 0;
    const OskRecPackage *p = e ? osk_sched_package(&G.sched, e->package) : NULL;
    o->proc = p ? p->proc : 0;
    o->loaded = a != NULL;
    return 1;
}

/* H3: NPC_ whose traits (race / sex / voice type) the actor uses: ACHR.npc (the LVLN pick) -> NPCA.traits_npc (the end
 * of the "use traits" template chain, LVLN templates resolved offline). Falls back to ACHR.npc, 0 if unknown. */
static Actor *find_actor(u32 ref);
u32 osk_actors_traits_npc(u32 ref) {
    const OskActorPerson *p;
    if (osk_actors_person(ref, &p)) return p->traits;
    const OskRecActorRef *r = achr_row(ref);
    if (!r || !r->npc) return 0;
    const OskRecNpcLook *l = look_or_body(r->npc);
    return l && l->traits_npc ? l->traits_npc : r->npc;
}
int osk_actors_person(u32 ref, const OskActorPerson **out) {
    const Actor *a = find_actor(ref);
    if (!a || !a->dressed) return 0;
    *out = &G.persons[a - G.actors];
    return 1;
}
const u32 *osk_actors_held(u32 ref, u32 npc, u32 *n) {
    const OskActorPerson *p;
    const Actor *a = find_actor(ref);
    if (a && a->rearmed) { p = &G.persons[a - G.actors], *n = p->held_n; return p->held[0]; }
    if (osk_actors_person(ref, &p)) { *n = p->held_n; return p->held_n ? p->held[0] : NULL; }
    const OskRecActorRef *r = achr_row(ref);
    return held_of(ref, r ? r->base : 0, npc, n);
}
u32 osk_actors_base(u32 ref) {
    const OskRecActorRef *r = achr_row(ref);
    return r ? r->base : 0;
}

/* ------------------------------------------------------------------ G1 combat hooks (see actor.h) */
static Actor *find_actor(u32 ref) {
    if (!G.ok || !ref) return NULL;
    const u32 *refs = G.actor_refs;
    for (u32 i = 0, n = G.cfg.max_actors; i < n; i++)
        if (refs[i] == ref) return &G.actors[i];
    return NULL;
}

/* combat: 0 none, 1 stagger, 2 dead, 3 attack, 4 chase (locomotion towards the target). Returns 1 when the regular
 * behaviour must not run this frame. */
#define ARM_REST_S 4.f
/* The weapon comes out for a fight and goes back when it has been over for a while. */
static void arm_step(Actor *a, const AnimSet *S, f32 dt) {
    if (a->combat_dead) return;
    if (!a->arm_kind) { /* (the same two events, for its scripts: they come of creatures too) */
        const int on = a->combat_reach > 0.f && !a->combat_soft && (!a->flees || a->hides);
        if (on || a->claws) a->arm_rest = on ? 0.f : a->arm_rest + dt;
        if (on == a->claws || (!on && a->arm_rest <= ARM_REST_S)) return;
        a->claws = (u8)on;
        if (G.event_fn && a->dist < G.cfg.event_radius) G.event_fn(G.event_user, a->ref_id, on ? "weaponDraw" : "weaponSheathe", a->pos);
        return;
    }
    const int want = !a->arm_waits && !a->swimming && !bare(a) && !(a->flees && !a->arm_st && !a->hides) && (a->combat_reach > 0.f || a->q_drawn); /* (who runs from the start draws nothing until it hides) */
    const f32 dur = S->have[ARM_CLIP(a->arm_kind, AC_EQUIP)] ? S->clip[ARM_CLIP(a->arm_kind, AC_EQUIP)].duration : 0.f;
    if (want) a->arm_rest = a->combat_reach > 0.f ? 0.f : fminf(a->arm_rest + dt, ARM_REST_S - 1.f); /* (out only because the player's is: it goes back as soon as that does) */
    else if (a->arm_rest < 100.f) a->arm_rest += dt;
    if (want && (a->arm_st == 0 || a->arm_st == 3)) {
        if (a->arm_st == 0) a->arm_t = 0.f;
        a->arm_st = 1;
        if (G.event_fn && a->dist < G.cfg.event_radius) G.event_fn(G.event_user, a->ref_id, "weaponDraw", a->pos);
    }
    if (a->arm_st == 1 && (a->arm_t += dt * 1.2f) >= dur) a->arm_st = 2, a->arm_t = dur;
    else if (a->arm_st == 2 && (a->swimming || ((a->arm_waits || a->arm_rest > ARM_REST_S) && a->combat != 3))) {
        a->arm_st = 3, a->arm_t = dur;
        if (G.event_fn && a->dist < G.cfg.event_radius) G.event_fn(G.event_user, a->ref_id, "weaponSheathe", a->pos);
    }
    else if (a->arm_st == 3 && (a->arm_t -= dt * 1.2f) <= 0.f) a->arm_st = 0, a->arm_t = 0.f;
    if (a->arm_waits && a->arm_st == 0) { rearm(a, S); return; } /* (drawn from the next frame on) */
    if (a->arm_st & 1) a->arm_out = a->arm_t > dur * 0.45f;
    else a->arm_out = a->arm_st == 2;
    /* what the outfit does not have is taken up for a fight and goes back with the weapon (Hadvar's shield) */
    if (a->combat_reach > 0.f) a->shield_rest = 0.f;
    else if (a->shield_rest < 100.f) a->shield_rest += dt;
    const int up = a->arm_out && a->shield_rest <= (a->shield_up ? ARM_REST_S : 0.f);
    if (a->shield_att && up != a->shield_up) OSK_LOGI("actor: %08x %s its shield", (unsigned)a->ref_id, up ? "takes up" : "puts away");
    a->shield_up = (u8)up;
    a->arm_w = approach(a->arm_w, a->arm_out ? 1.f : 0.f, dt * 3.f);
    a->arm_it += dt;
    if (a->arm_it > 3600.f) a->arm_it = 0.f;
}

/* ---- NPC combat AI: tactics on top of the chase (combat styles) */
static OskActorCombatEvFn s_cev_fn;
static void *s_cev_user;
void osk_actors_set_combat_event_callback(OskActorCombatEvFn fn, void *user) { s_cev_fn = fn, s_cev_user = user; }
static void cev(const Actor *a, u32 ev, u32 form, const f32 pos[3]) {
    if (s_cev_fn) s_cev_fn(s_cev_user, a->ref_id, ev, form, pos ? pos : a->pos);
}
void osk_actors_default_combat_style(OskCombatStyle *cs) {
    memset(cs, 0, sizeof *cs);
    cs->offensive = 0.5f, cs->defensive = 0.5f, cs->block = 0.4f, cs->strafe = 0.3f;
    cs->magic = 0.5f, cs->ranged = 0.3f, cs->heals = 1;
    cs->confidence = 2; /* Average */
    cs->group_offensive = 1.0f;
    cs->melee_mult = 1.0f;
    cs->ranged_mult = 1.0f;
    cs->shout_mult = 1.0f;
    cs->unarmed_mult = 1.0f, cs->magic_mult = 1.0f;
    cs->staff_mult = 1.0f;
    cs->avoid_threat_chance = 0.25f;
    cs->attack_staggered_mult = 1.5f;
    cs->power_attack_staggered_mult = 1.5f;
    cs->power_attack_blocking_mult = 1.25f;
    cs->bash_mult = 1.0f;
    cs->bash_recoiled_mult = 1.0f;
    cs->bash_attack_mult = 1.0f;
    cs->bash_power_attack_mult = 1.5f;
    cs->special_attack_mult = 1.0f;
    cs->fallback_mult = 0.3f;
    cs->flank_distance = 192.f;
    cs->stalk_time = 2.0f;
    cs->long_range_strafe_mult = 0.5f;
    cs->flight_hover_chance = 0.35f;
    cs->flight_dive_bomb_chance = 0.15f;
    cs->flight_ground_attack_chance = 0.5f;
    cs->flight_perch_attack_chance = 0.25f;
    cs->flight_flying_attack_chance = 0.5f;
}

/* Skyrim's combat magic: GMSTs of TESV.exe (Skyrim.esm sets none of these). The "Min/Max" pairs are lerped by the
 * caster's combat style offensive mult (CSGD). */
#define CM_IMM_CHANCE_MIN 0.05f      /* fCombatCastImmediateOffensiveMagicChanceMin */
#define CM_IMM_CHANCE_MAX 0.75f      /* fCombatCastImmediateOffensiveMagicChanceMax */
#define CM_IMM_HOLD_MIN 0.5f         /* fCombatCastImmediateOffensiveMagicHoldTimeMin */
#define CM_IMM_HOLD_MAX 1.5f         /* fCombatCastImmediateOffensiveMagicHoldTimeMax */
#define CM_IMM_HOLD_ABS_MIN 0.1f     /* fCombatCastImmediateOffensiveMagicHoldTimeAbsoluteMin */
#define CM_IMM_HOLD_MIN_DIST 256.f   /* fCombatCastImmediateOffensiveMagicHoldTimeMinDistance */
#define CM_CON_CHANCE_MIN 0.25f      /* fCombatCastConcentrationOffensiveMagicChanceMin */
#define CM_CON_CHANCE_MAX 1.f        /* fCombatCastConcentrationOffensiveMagicChanceMax */
#define CM_CON_TIME_MIN 4.f          /* fCombatCastConcentrationOffensiveMagicCastTimeMin */
#define CM_CON_TIME_MAX 10.f         /* fCombatCastConcentrationOffensiveMagicCastTimeMax */
#define CM_CON_WAIT_MIN 0.5f         /* fCombatCastConcentrationOffensiveMagicWaitTimeMin */
#define CM_CON_WAIT_MAX 2.5f         /* fCombatCastConcentrationOffensiveMagicWaitTimeMax */
#define CM_CON_MIN_CAST 2.f          /* fCombatMagicConcentrationMinCastTime */
#define CM_DEFAULT_MIN_CAST 1.f      /* fCombatMagicDefaultMinCastTime: how often it thinks of a spell again */
#define CM_OFFENSIVE_MIN_CAST 3.f    /* fCombatMagicOffensiveMinCastTime */
#define CM_WARD_COOLDOWN 1.f         /* fCombatMagicWardCooldownTime */
#define CM_WARD_CAST_LIMIT 0.25f     /* fCombatMagicWardMagickaCastLimit: of its magicka, to keep a ward up */
#define CM_WARD_EQUIP_LIMIT 0.5f     /* fCombatMagicWardMagickaEquipLimit: to raise one */
#define CM_WARD_MIN_CAST 1.5f        /* fCombatMagicWardMinCastTime */
#define CM_CLOAK_DIST_MAX 384.f      /* fCombatMagicCloakDistanceMax */
#define CM_CLOAK_MIN_CAST 5.f        /* fCombatMagicCloakMinCastTime */
#define CM_ARMOR_DIST_MAX 512.f      /* fCombatMagicArmorDistanceMax */
#define CM_ARMOR_MIN_CAST 15.f       /* fCombatMagicArmorMinCastTime */
#define CM_SUMMON_RESTRICT 30.f      /* fCombatMagicSummonRestrictTime */
#define CM_REANIMATE_RESTRICT 30.f   /* fCombatMagicReanimateRestrictTime */
#define CM_PARALYZE_DIST 384.f       /* fCombatMagicParalyzeDistance */
#define CM_PARALYZE_RESTRICT 30.f    /* fCombatMagicParalyzeRestrictTime */
#define CM_DISARM_DIST 256.f         /* fCombatMagicDisarmDistance */
#define CM_DISARM_RESTRICT 30.f      /* fCombatMagicDisarmRestrictTime */
#define CM_INVIS_MIN_CAST 15.f       /* fCombatMagicInvisibilityMinCastTime */
#define CM_LIGHT_MIN_CAST 10.f       /* fCombatMagicLightMinCastTime */
#define CM_HEAL_BELOW 0.5f           /* fCombatRestoreHealthPercentMax */
#define CM_HEAL_RESTRICT 15.f        /* fCombatRestoreHealthRestrictTime */
#define CM_HEAL_STOP 0.25f           /* fCombatRestoreStopCastThreshold: a held heal stops this far above where it began */
#define CM_STAFF_TIMER 2.f           /* fCombatStaffTimer */
static f32 cm_lerp(f32 a, f32 b, f32 t) { t = t < 0.f ? 0.f : t > 1.f ? 1.f : t; return a + (b - a) * t; }
static const OskActorSpell *eval_find_spell(const OskActorSpell *sp, u32 n, u8 kind, f32 magicka, f32 dist) {
    if (!sp) return NULL;
    for (u32 i = 0; i < n; i++) {
        if (sp[i].kind != kind) continue;
        const f32 range = sp[i].range > 0.f ? sp[i].range : 2048.f;
        if ((kind == OSK_ASPELL_ATTACK || kind == OSK_ASPELL_DISARM || kind == OSK_ASPELL_PARALYZE ||
             kind == OSK_ASPELL_SCROLL || kind == OSK_ASPELL_STAFF) && dist > range)
            continue;
        if (kind == OSK_ASPELL_SCROLL || kind == OSK_ASPELL_STAFF) {
            if (sp[i].charges > 0u) return &sp[i];
            continue;
        }
        if (magicka + 0.01f >= osk_actors_npc_spell_cost(sp[i].base_cost, (f32)sp[i].skill)) return &sp[i];
    }
    return NULL;
}

void osk_actors_eval_combat_decision(const OskCombatEvalIn *in, OskCombatEvalOut *out) {
    if (!out) return;
    memset(out, 0, sizeof *out);
    if (!in) return;
    const OskCombatStyle *cs = &in->style;
    const f32 reach = in->melee_reach > 1.f ? in->melee_reach : 128.f;
    out->equip_torch = (u8)(in->is_dark && in->has_torch && !in->has_shield ? 1 : 0);

    /* 1. Exit water when swimming in combat against a non-swimming target */
    if (in->in_water && !in->target_in_water) {
        out->tactic = OSK_TACTIC_EXIT_WATER;
        return;
    }

    /* 2. Low health & low confidence: Yield / Flee (Cowardly <0.75, Cautious <0.35, Average <0.20, Brave/Foolhardy never) */
    f32 flee_thr = cs->flee_health;
    if (flee_thr <= 0.f) {
        if (cs->confidence == 0) flee_thr = 0.75f;
        else if (cs->confidence == 1) flee_thr = 0.35f;
        else if (cs->confidence == 2) flee_thr = 0.15f;
    }
    if (flee_thr > 0.f && in->health_frac < flee_thr && cs->confidence < 3) {
        /* Try Invisibility to escape if available */
        const OskActorSpell *inv = !in->is_invisible ? eval_find_spell(in->spells, in->spell_count, OSK_ASPELL_INVISIBILITY, in->magicka, 0.f) : NULL;
        if (inv) {
            out->tactic = OSK_TACTIC_CAST;
            out->selected_form = inv->form;
            out->selected_kind = OSK_ASPELL_INVISIBILITY;
            return;
        }
        out->tactic = (cs->confidence <= 1 && in->health_frac < 0.25f) ? OSK_TACTIC_YIELD : OSK_TACTIC_RETREAT;
        return;
    }

    /* 3. Healing when hurt (< 50% HP) */
    if (cs->heals && in->health_frac < 0.5f) {
        const OskActorSpell *heal = eval_find_spell(in->spells, in->spell_count, OSK_ASPELL_HEAL, in->magicka, 0.f);
        if (heal) {
            out->tactic = OSK_TACTIC_HEAL;
            out->selected_form = heal->form;
            out->selected_kind = OSK_ASPELL_HEAL;
            return;
        }
        if (in->potions > 0) {
            out->tactic = OSK_TACTIC_HEAL;
            out->selected_form = 0u;
            return;
        }
    }

    /* 4. Disarm reaction (fCombatAcquireWeaponDisarmedDistanceMax = 2048): pick up dropped weapon, else backup/fists */
    if (in->disarmed) {
        if (in->has_dropped_weapon && in->dropped_weapon_dist <= 2048.f) {
            out->tactic = OSK_TACTIC_DISARM_PICKUP;
            return;
        }
        const OskActorSpell *bw = eval_find_spell(in->spells, in->spell_count, OSK_ASPELL_BOUND_WEAPON, in->magicka, 0.f);
        if (bw) {
            out->tactic = OSK_TACTIC_CAST;
            out->selected_form = bw->form;
            out->selected_kind = OSK_ASPELL_BOUND_WEAPON;
            return;
        }
        if (in->backup_weapon) {
            out->tactic = OSK_TACTIC_CLOSE;
            out->selected_form = in->backup_weapon;
            return;
        }
        out->use_fists = 1;
    }

    /* 5. Tactical buffs & utility spells (Light in dark, Cloak when close, Summon, Reanimate, Bound Weapon) */
    if (in->spell_count > 0 && in->spells) {
        if (in->is_dark && !in->has_torch) {
            const OskActorSpell *lt = eval_find_spell(in->spells, in->spell_count, OSK_ASPELL_LIGHT, in->magicka, 0.f);
            if (lt) { out->tactic = OSK_TACTIC_CAST; out->selected_form = lt->form; out->selected_kind = OSK_ASPELL_LIGHT; return; }
        }
        if (!in->has_cloak && in->distance <= CM_CLOAK_DIST_MAX) {
            const OskActorSpell *cl = eval_find_spell(in->spells, in->spell_count, OSK_ASPELL_CLOAK, in->magicka, 0.f);
            if (cl) { out->tactic = OSK_TACTIC_CAST; out->selected_form = cl->form; out->selected_kind = OSK_ASPELL_CLOAK; return; }
        }
        if (!in->has_armor && in->distance <= CM_ARMOR_DIST_MAX) {
            const OskActorSpell *ar = eval_find_spell(in->spells, in->spell_count, OSK_ASPELL_ARMOR, in->magicka, 0.f);
            if (ar) { out->tactic = OSK_TACTIC_CAST; out->selected_form = ar->form; out->selected_kind = OSK_ASPELL_ARMOR; return; }
        }
        if (!in->has_summon) {
            const OskActorSpell *sm = eval_find_spell(in->spells, in->spell_count, OSK_ASPELL_SUMMON, in->magicka, 0.f);
            if (sm) { out->tactic = OSK_TACTIC_CAST; out->selected_form = sm->form; out->selected_kind = OSK_ASPELL_SUMMON; return; }
        }
        if (in->has_corpse_near && !in->has_summon) {
            const OskActorSpell *re = eval_find_spell(in->spells, in->spell_count, OSK_ASPELL_REANIMATE, in->magicka, 0.f);
            if (re) { out->tactic = OSK_TACTIC_CAST; out->selected_form = re->form; out->selected_kind = OSK_ASPELL_REANIMATE; return; }
        }
        if (!in->has_melee) {
            const OskActorSpell *bw = eval_find_spell(in->spells, in->spell_count, OSK_ASPELL_BOUND_WEAPON, in->magicka, 0.f);
            if (bw) { out->tactic = OSK_TACTIC_CAST; out->selected_form = bw->form; out->selected_kind = OSK_ASPELL_BOUND_WEAPON; return; }
        }
        /* Offensive control spells: Paralyze & Disarm */
        const OskActorSpell *pa = eval_find_spell(in->spells, in->spell_count, OSK_ASPELL_PARALYZE, in->magicka, in->distance);
        if (pa && cs->magic >= 0.3f && in->distance <= CM_PARALYZE_DIST) { out->tactic = OSK_TACTIC_CAST; out->selected_form = pa->form; out->selected_kind = OSK_ASPELL_PARALYZE; return; }
        const OskActorSpell *di = eval_find_spell(in->spells, in->spell_count, OSK_ASPELL_DISARM, in->magicka, in->distance);
        if (di && cs->magic >= 0.3f && in->distance <= CM_DISARM_DIST) { out->tactic = OSK_TACTIC_CAST; out->selected_form = di->form; out->selected_kind = OSK_ASPELL_DISARM; return; }
    }

    /* 7. Ranged spells, staves (staff_mult), and scrolls (0 magicka fallback) */
    if (in->spell_count > 0 && in->spells && (in->distance > reach * 1.2f || !in->has_melee)) {
        const OskActorSpell *atk = eval_find_spell(in->spells, in->spell_count, OSK_ASPELL_ATTACK, in->magicka, in->distance);
        if (atk && cs->magic >= 0.25f) {
            out->tactic = OSK_TACTIC_CAST;
            out->selected_form = atk->form;
            out->selected_kind = OSK_ASPELL_ATTACK;
            return;
        }
        const OskActorSpell *stf = eval_find_spell(in->spells, in->spell_count, OSK_ASPELL_STAFF, in->magicka, in->distance);
        if (stf && cs->staff_mult > 0.f) {
            out->tactic = OSK_TACTIC_CAST;
            out->selected_form = stf->form;
            out->selected_kind = OSK_ASPELL_STAFF;
            return;
        }
        const OskActorSpell *scr = eval_find_spell(in->spells, in->spell_count, OSK_ASPELL_SCROLL, in->magicka, in->distance);
        if (scr) {
            out->tactic = OSK_TACTIC_CAST;
            out->selected_form = scr->form;
            out->selected_kind = OSK_ASPELL_SCROLL;
            return;
        }
    }

    /* 8. Ranged/caster cover seeking when threatened & hurt */
    if ((cs->ranged >= 0.6f || cs->magic >= 0.6f) && cs->avoid_threat_chance >= 0.4f && in->health_frac < 0.7f && in->distance < 512.f) {
        out->tactic = OSK_TACTIC_COVER;
        return;
    }

    /* 9. Flanking vs closing */
    if (cs->flank && in->distance <= reach * 2.2f && in->distance > reach * 0.9f) {
        out->tactic = OSK_TACTIC_FLANK;
        return;
    }
    out->tactic = OSK_TACTIC_CLOSE;
}
static const OskCombatStyle *style_of(Actor *a) {
    if (!a->cs_set) { osk_actors_default_combat_style(&a->cs); a->cs_set = 1; }
    return &a->cs;
}
f32 osk_actors_npc_spell_cost(f32 base, f32 skill) {
    skill = skill < 0.f ? 0.f : skill > 100.f ? 100.f : skill;
    return base * 0.5f * (1.f - sqrtf(skill * 0.005f)); /* fMagicCasterSkillCostMult, Base, fMagicSkillCostScale */
}
static int has_melee(const Actor *a) { return a->arm_kind == AK_1H || a->arm_kind == AK_2H; }
/* A step along (ux, uy) with the chase's ground rules (step height, walls, closed doors). */
/* Strafe, recoil and forward pursuit must all clear the lower part
 * of the capsule. A sweep at departure height misses short stone lips. */
static int combat_landing_blocked(const Actor *a,const OskCollisionWorld *col,
                                  const f32 np[3],f32 *normal) {
    if (!col || a->hover || a->swimming || a->pos[2]-np[2]<=2.f ||
        (G.sets[a->set].set_flags & (OSK_ASET_FLOAT | OSK_ASET_SWIM | OSK_ASET_DRAGON))) return 0;
    const f32 r=body_of(a)->radius*a->scale,h=body_of(a)->height*a->scale;
    const OskCapsule cap={r,fmaxf(2.f*r,h)};
    return osk_actor_descent_blocked(col,&cap,np,a->pos,fminf(ACTOR_STEP_HEIGHT,h*.4f),normal);
}
static int cs_step(Actor *a, const OskCollisionWorld *col, f32 ux, f32 uy, f32 v, f32 dt) {
    if (!col || v <= 0.f) return 0;
    v *= speed_k(a);
    const f32 step = v * dt, nx = a->pos[0] + ux * step, ny = a->pos[1] + uy * step;
    int ok = 0;
    f32 gz = ground_of(a, col, nx, ny, a->pos[2], &ok);
    if (step<=18.f) gz=stair_ground(a,col,nx,ny,ux,uy,gz,&ok);
    if (!ok || gz - a->pos[2] > ACTOR_STEP_HEIGHT + 8.f || a->pos[2] - gz > 64.f || actor_wall(a, col, nx, ny, NULL))
        return 0;
    const f32 np[3] = {nx, ny, gz};
    if (combat_landing_blocked(a,col,np,NULL)) return 0;
    if (G.nav_ok && osk_nav_blocked(np)) return 0;
    a->pos[0] = nx, a->pos[1] = ny, a->pos[2] = gz + a->hover;
    a->speed = v;
    return 1;
}
static void cs_walk_anim(Actor *a, const AnimSet *S, f32 run, f32 dt) {
    a->walk_w = approach(a->walk_w, 1.f, dt * 4.f);
    a->run_w = approach(a->run_w, S->have[CLIP_RUN] ? run : 0.f, dt * 3.f);
    const OskAnimClip *wc = &S->clip[CLIP_WALK], *rc = S->have[CLIP_RUN] ? &S->clip[CLIP_RUN] : wc;
    const f32 cycle = wc->duration + (rc->duration - wc->duration) * a->run_w;
    a->phase += cycle > 0.f ? dt * speed_k(a) / cycle : 0.f;
    a->phase -= floorf(a->phase);
    a->t_walk = a->phase * wc->duration;
}
static f32 cs_face(Actor *a, f32 tx, f32 ty, f32 rate, f32 dt) {
    const f32 dh = wrap_pi(atan2f(tx - a->pos[0], ty - a->pos[1]) - a->heading), turn = rate * dt;
    a->heading = wrap_pi(a->heading + (dh > turn ? turn : dh < -turn ? -turn : dh));
    return fabsf(dh);
}
/* Somebody (not a beast) who runs from a fight stops when he is behind something, or far enough, and crouches there with his
 * weapon out until the foe has found him: he ran on for good. The numbers are the program's own settings. */
#define FLEE_COVER_MIN 1024.f       /* fCombatFleeCoverMinDistance: no cover nearer to the foe than this */
#define FLEE_FAR_OUTSIDE 4096.f     /* fCombatFleeDistanceExterior */
#define FLEE_FAR_INSIDE 2048.f      /* fCombatFleeDistanceInterior */
#define HIDE_FOUND 128.f            /* fCombatHideFailedTargetDistance */
#define HIDE_FOUND_SEEN 384.f       /* fCombatHideFailedTargetLOSDistance */
static int foe_sees(const Actor *a, const OskCollisionWorld *col) { /* over whatever hides a crouched one */
    const f32 o[3] = {a->combat_target[0], a->combat_target[1], a->combat_target[2] + 110.f};
    f32 d[3] = {a->pos[0] - o[0], a->pos[1] - o[1], a->pos[2] + 60.f - o[2]};
    const f32 l = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    OskRayHit hit;
    if (l < 1.f || !col) return 1;
    for (int k = 0; k < 3; k++) d[k] /= l;
    return !osk_collision_raycast(col, o, d, l, &hit);
}
static int flee_hides(Actor *a, AnimSet *S, const OskCollisionWorld *col, f32 d, f32 dt) {
    const int look = (G.frame + (u32)(a - G.actors)) % 15u == 0;
    if (a->hides) {
        if (d < HIDE_FOUND || (d < HIDE_FOUND_SEEN && look && foe_sees(a, col))) a->hides = 0;
    } else if (d >= (G.loc.cell ? FLEE_FAR_INSIDE : FLEE_FAR_OUTSIDE) || (d >= FLEE_COVER_MIN && look && !foe_sees(a, col)))
        a->hides = (u8)(sneak_ready(S) != 0);
    if (!a->hides) return 0;
    cs_face(a, a->combat_target[0], a->combat_target[1], 3.f, dt);
    a->walk_w = approach(a->walk_w, 0.f, dt * 6.f);
    a->run_w = approach(a->run_w, 0.f, dt * 4.f);
    a->speed = a->back_dir = 0.f;
    a->mode = MODE_FACE;
    a->cpath_n = 0;
    a->t_idle = osk_anim_time(&S->clip[CLIP_IDLE], a->t_idle + dt, 1);
    return 1;
}
#include "actor/actor_gait.inc.h"
static int chase_trace(void) { /* OSK_CHASE_TRACE=1: how chases and attacks go (2: every frame) */
    static int on = -1;
    if (on < 0) { const char *e = getenv("OSK_CHASE_TRACE"); on = e ? atoi(e) : 0; }
    return on;
}
#include "actor/actor_attack.inc.h"
static const OskActorSpell *cs_spell(const Actor *a, u8 kind, f32 d) {
    const OskActorSpell *best = NULL;
    for (u32 i = 0; i < a->nspell; i++) {
        const OskActorSpell *sp = &a->spell[i];
        const f32 range = sp->range > 0.f ? sp->range : 2048.f;
        if (sp->kind != kind || (kind == OSK_ASPELL_ATTACK && d > range)) continue;
        if (a->mp + 0.01f < osk_actors_npc_spell_cost(sp->base_cost, sp->skill)) continue;
        /* Each hand has a caster of its own: attack spells made for different hands take turns (a seeker's Knowledge
         * Drain and the drain of its mouths). */
        if (!best) best = sp;
        else if ((sp->flags ^ best->flags) & OSK_ASPELL_F_LEFT) return sp;
        if (kind != OSK_ASPELL_ATTACK || best->form != a->attack_form) return best;
    }
    return best;
}
static void block_end(Actor *a) {
    if (!a->blocking) return;
    a->blocking = 0;
    a->block_cool = 1.0f;
    if (a->tactic == OSK_TACTIC_BLOCK) a->tactic = OSK_TACTIC_CLOSE;
    cev(a, OSK_ACTOR_CEV_BLOCK_END, 0, NULL);
}
static int guard_up(const Actor *a) { return a->blocking && a->combat != 1 && a->combat != 3 && !a->combat_dead; } /* (it goes on when the blow is done) */
static void block_begin(Actor *a, f32 secs) {
    if (!a->blocking) { G.stats.blocks++; cev(a, OSK_ACTOR_CEV_BLOCK, 0, NULL); }
    a->blocking = 1;
    a->block_t = secs;
    a->tactic = OSK_TACTIC_BLOCK;
}
/* The cast's SpellFire event: the spell leaves (the app casts it through engine/magic). */
static void cast_fire(Actor *a, const f32 T[3]) {
    a->mc_fired = 1;
    OskActorSpell *sp = NULL;
    for (u32 i = 0; i < a->nspell && !sp; i++) if (a->spell[i].form == a->cast_form) sp = &a->spell[i];
    if (!sp) return;
    G.stats.casts++;
    if (sp->kind == OSK_ASPELL_SCROLL || sp->flags & OSK_ASPELL_F_STAFF) {
        if (sp->charges > 0u) sp->charges--;
        cev(a, sp->kind == OSK_ASPELL_SCROLL ? OSK_ACTOR_CEV_SCROLL : OSK_ACTOR_CEV_STAFF, sp->form, T);
        return;
    }
    cev(a, sp->kind == OSK_ASPELL_HEAL ? OSK_ACTOR_CEV_HEAL : OSK_ACTOR_CEV_CAST, sp->form, (sp->flags & OSK_ASPELL_F_SELF) ? a->pos : T);
}
/* The cast is over: when it may come again (the restrict and min cast times of its kind). */
static void cast_over(Actor *a) {
    const OskCombatStyle *cs = style_of(a);
    const u8 k = a->mc_kind < OSK_ASPELL_KINDS ? a->mc_kind : 0;
    static const f32 kRestrict[OSK_ASPELL_KINDS] = {
        [OSK_ASPELL_ATTACK] = CM_OFFENSIVE_MIN_CAST, [OSK_ASPELL_HEAL] = CM_HEAL_RESTRICT, [OSK_ASPELL_WARD] = CM_WARD_COOLDOWN,
        [OSK_ASPELL_CLOAK] = CM_CLOAK_MIN_CAST, [OSK_ASPELL_SUMMON] = CM_SUMMON_RESTRICT, [OSK_ASPELL_REANIMATE] = CM_REANIMATE_RESTRICT,
        [OSK_ASPELL_BOUND_WEAPON] = CM_DEFAULT_MIN_CAST, [OSK_ASPELL_INVISIBILITY] = CM_INVIS_MIN_CAST, [OSK_ASPELL_LIGHT] = CM_LIGHT_MIN_CAST,
        [OSK_ASPELL_DISARM] = CM_DISARM_RESTRICT, [OSK_ASPELL_PARALYZE] = CM_PARALYZE_RESTRICT, [OSK_ASPELL_SCROLL] = CM_DEFAULT_MIN_CAST,
        [OSK_ASPELL_STAFF] = CM_STAFF_TIMER, [OSK_ASPELL_ARMOR] = CM_ARMOR_MIN_CAST};
    f32 r = kRestrict[k];
    /* a stream of offensive magic: waits fCombatCastConcentrationOffensiveMagicWaitTime before the next */
    if (k == OSK_ASPELL_ATTACK && (a->mc_flags & OSK_ASPELL_F_CONC)) r = cm_lerp(CM_CON_WAIT_MAX, CM_CON_WAIT_MIN, cs->offensive);
    if (a->mc_fired && a->cast_form) a->restrict_t[k] = r; /* (one cut before it left counts as not cast) */
    a->cast_t = 0.f;
    a->cast_form = 0;
    a->tactic = OSK_TACTIC_CLOSE;
}
/* Begins casting `sp` at a target `d` away: a fire-and-forget spell charges for its charge time, then is held
 * fCombatCastImmediateOffensiveMagicHoldTime (Max .. Min by the offensive mult; a target within the
 * ...HoldTimeMinDistance of its reach: the shortest), at least ...HoldTimeAbsoluteMin; a stream of offensive magic runs
 * fCombatCastConcentrationOffensiveMagicCastTime (Min .. Max), a heal until it has healed (at most the same), a ward at
 * least fCombatMagicWardMinCastTime. */
static void cast_start(Actor *a, const OskActorSpell *sp, f32 d) {
    const OskCombatStyle *cs = style_of(a);
    f32 ready = 0.f, hold = 0.f;
    if (sp->flags & OSK_ASPELL_F_CONC) {
        hold = (sp->flags & OSK_ASPELL_F_WARD) ? CM_WARD_MIN_CAST
               : sp->kind == OSK_ASPELL_ATTACK ? cm_lerp(CM_CON_TIME_MIN, CM_CON_TIME_MAX, cs->offensive)
               : sp->kind == OSK_ASPELL_HEAL ? CM_CON_TIME_MAX : CM_CON_MIN_CAST;
    } else {
        const f32 near = d <= a->combat_reach + CM_IMM_HOLD_MIN_DIST ? 1.f : cs->offensive;
        f32 h = sp->kind == OSK_ASPELL_ATTACK ? cm_lerp(CM_IMM_HOLD_MAX, CM_IMM_HOLD_MIN, near) : 0.f;
        if (h < CM_IMM_HOLD_ABS_MIN) h = CM_IMM_HOLD_ABS_MIN;
        ready = (sp->charge > 0.f ? sp->charge : 0.f) + h;
    }
    cast_begin(a, sp, ready, hold);
}
/* The tactics of a fighting actor with a target (chase state). 1 = handled this frame. */
#include "actor/actor_spacing.inc.h"
static int cs_tactics(Actor *a, AnimSet *S, const OskCollisionWorld *col, f32 d, f32 dt) {
    const OskCombatStyle *cs = style_of(a);
    const f32 *T = a->combat_target, reach = a->combat_reach;
    const f32 hp = 1.f - a->hp_lost;
    if (a->heal_cool > 0.f) a->heal_cool -= dt;
    if (a->cast_cool > 0.f) a->cast_cool -= dt;
    if (a->magic_think > 0.f) a->magic_think -= dt;
    if (a->threat_t > 0.f && (a->threat_t -= dt) <= 0.f) a->magic_threat = 0;
    for (int k = 0; k < OSK_ASPELL_KINDS; k++)
        if (a->restrict_t[k] > 0.f) a->restrict_t[k] -= dt;
    if (a->block_cool > 0.f) a->block_cool -= dt;
    if (a->tac_cool > 0.f) a->tac_cool -= dt;
    /* guard up */
    if (a->blocking && (a->block_t <= 0.f || !has_melee(a))) block_end(a);
    /* a spell, scroll or staff being cast: stands and faces the target; the spell leaves at the clip's SpellFire event */
    if (a->cast_t > 0.f) {
        a->mc_frame = G.frame;
        a->mc_t += dt;
        cs_face(a, T[0], T[1], 5.f, dt);
        a->walk_w = approach(a->walk_w, 0.f, dt * 6.f);
        a->speed = 0.f;
        a->tactic = a->mc_kind == OSK_ASPELL_HEAL ? OSK_TACTIC_HEAL : OSK_TACTIC_CAST;
        if (!a->mc_fired && a->mc_t >= a->mc_fire) cast_fire(a, T);
        if (mcs_held(a->mc_style) && a->mc_fired && a->mc_t < a->mc_stop) {
            const f32 held = a->mc_t - a->mc_fire, mpf = a->mp_max > 0.f ? a->mp / a->mp_max : 0.f;
            if (a->mc_style == MCS_WARD) { /* up while the threat lasts and the magicka holds, at least its min cast time */
                if (a->magic_threat && mpf >= CM_WARD_CAST_LIMIT && a->mc_stop < a->mc_t + 0.25f) a->mc_stop = a->mc_t + 0.25f;
                if (mpf < CM_WARD_CAST_LIMIT && held >= CM_WARD_MIN_CAST) cast_cut(a);
            } else if (a->mc_kind == OSK_ASPELL_HEAL) { /* until healed past where it began */
                if (hp >= a->heal_from + CM_HEAL_STOP && held >= CM_CON_MIN_CAST) cast_cut(a);
            }
            if (a->mp_max > 0.f && a->mp <= 0.f) cast_cut(a);
        }
        a->cast_t = a->mc_end - a->mc_t;
        if (a->cast_t <= 0.f) cast_over(a);
        return 1;
    }
    /* Disarm reaction: run to dropped weapon (<= 2048 u) or switch to backup weapon / fists */
    if (a->disarmed) {
        a->disarm_t += dt;
        if (a->has_dropped_weapon && (a->lies_t -= dt) <= 0.f) a->has_dropped_weapon = 0; /* somebody took it */
        if (a->has_dropped_weapon && a->disarm_t > 1.f && !a->flees) { /* fCombatDisarmedFindBetterWeaponInitialTime */
            const f32 ddx = a->dropped_pos[0] - a->pos[0], ddy = a->dropped_pos[1] - a->pos[1];
            const f32 dd = sqrtf(ddx * ddx + ddy * ddy);
            if (dd <= 72.f) {
                a->disarmed = 0;
                a->has_dropped_weapon = 0;
                a->arm_kind = a->arm_was, a->arm_dropped = 0, a->arm_st = 2, a->arm_out = 1, a->arm_t = 10.f;
                cev(a, OSK_ACTOR_CEV_PICKUP_WEAPON, a->dropped_weapon_form, a->dropped_pos);
            } else if (dd <= 2048.f) {
                a->tactic = OSK_TACTIC_DISARM_PICKUP;
                cs_face(a, a->dropped_pos[0], a->dropped_pos[1], 6.f, dt);
                cs_walk_anim(a, S, 1.f, dt);
                const f32 v = (S->walk_speed + (S->run_speed - S->walk_speed) * a->run_w) * a->walk_w * a->scale;
                if (cs_step(a, col, ddx / dd, ddy / dd, v, dt)) return 1;
                a->has_dropped_weapon = 0; /* unreachable: switch to backup/fists */
            } else {
                a->has_dropped_weapon = 0;
            }
        }
        if (a->disarmed && a->backup_weapon) {
            a->disarmed = 0;
            cev(a, OSK_ACTOR_CEV_SWITCH_WEAPON, a->backup_weapon, a->pos);
            a->backup_weapon = 0u;
        }
    }
    /* People do not fight in the water (RACE DATA 0x800, No Combat In Water): they swim after him, or for the shore he is on */
    if (a->swimming && (S->set_flags & OSK_ASET_HUMAN) && col) {
        a->tactic = OSK_TACTIC_EXIT_WATER;
        const f32 dx = T[0] - a->pos[0], dy = T[1] - a->pos[1], l = d > 1.f ? d : 1.f;
        cs_face(a, T[0], T[1], 4.f, dt);
        if (d > 0.8f * reach) {
            const f32 run = d > 400.f ? 1.f : 0.5f;
            cs_walk_anim(a, S, run, dt);
            cs_step(a, col, dx / l, dy / l, (S->walk_speed + (S->run_speed - S->walk_speed) * run) * a->scale, dt);
        } else a->walk_w = approach(a->walk_w, 0.f, dt * 6.f), a->speed = 0.f;
        return 1;
    }
    /* Evaluate full TESCombatStyle decision for bash, power attack, yield, utility spells, staves, scrolls & cover */
    if (a->cast_cool <= 0.f || a->target_staggered || a->target_blocking) {
        OskCombatEvalIn ein;
        OskCombatEvalOut eout;
        memset(&ein, 0, sizeof ein);
        ein.style = *cs;
        ein.spells = a->spell;
        ein.spell_count = a->nspell;
        ein.health_frac = hp;
        ein.magicka = a->mp;
        ein.distance = d;
        ein.melee_reach = reach;
        ein.has_melee = (u8)has_melee(a);
        ein.has_shield = a->shield;
        ein.disarmed = a->disarmed;
        ein.has_dropped_weapon = a->has_dropped_weapon;
        ein.backup_weapon = a->backup_weapon;
        ein.target_staggered = a->target_staggered;
        ein.target_blocking = a->target_blocking;
        ein.in_water = a->swimming;
        ein.target_in_water = (u8)(a->target_in_water || a->swimming); /* (what may fight in the water does) */
        ein.is_dark = (u8)(G.hour < 6.f || G.hour >= 20.f);
        ein.has_torch = a->torch != 0;
        ein.has_summon = (u8)(a->has_summon || a->restrict_t[OSK_ASPELL_SUMMON] > 0.f || a->restrict_t[OSK_ASPELL_REANIMATE] > 0.f);
        ein.has_cloak = (u8)(a->has_cloak || a->restrict_t[OSK_ASPELL_CLOAK] > 0.f);
        ein.has_armor = (u8)(a->has_armor || a->restrict_t[OSK_ASPELL_ARMOR] > 0.f);
        ein.is_invisible = (u8)(a->restrict_t[OSK_ASPELL_INVISIBILITY] > 0.f);
        ein.potions = a->potions;
        { /* what the restrict timers keep it from: those spells are not in the book for now */
            static OskActorSpell avail[OSK_ACTOR_SPELLS];
            u32 n = 0;
            for (u32 i = 0; i < a->nspell; i++)
                if (a->restrict_t[a->spell[i].kind < OSK_ASPELL_KINDS ? a->spell[i].kind : 0] <= 0.f &&
                    !(a->spell[i].kind == OSK_ASPELL_ATTACK || a->spell[i].kind == OSK_ASPELL_WARD || a->spell[i].kind == OSK_ASPELL_HEAL))
                    avail[n++] = a->spell[i];
            ein.spells = avail, ein.spell_count = n;
        }
        osk_actors_eval_combat_decision(&ein, &eout);
        if (eout.tactic == OSK_TACTIC_YIELD && !a->yielding) {
            a->yielding = 1;
            a->tactic = OSK_TACTIC_YIELD;
            G.stats.retreats++;
            cev(a, OSK_ACTOR_CEV_YIELD, 0u, a->pos);
            return 1;
        }
        if (eout.tactic == OSK_TACTIC_CAST && eout.selected_form && a->cast_cool <= 0.f) {
            const OskActorSpell *sp = NULL;
            for (u32 i = 0; i < a->nspell && !sp; i++) if (a->spell[i].form == eout.selected_form) sp = &a->spell[i];
            if (sp) {
                cast_start(a, sp, d);
                return 1;
            }
        }
        if (eout.tactic == OSK_TACTIC_COVER && G.nav_ok && a->tac_cool <= 0.f) {
            f32 cov[3];
            if (osk_nav_find_cover(a->pos, T, 512.f, NULL, NULL, cov)) {
                a->tactic = OSK_TACTIC_COVER;
                a->tac_cool = 4.0f;
                const f32 cdx = cov[0] - a->pos[0], cdy = cov[1] - a->pos[1], cl = sqrtf(cdx * cdx + cdy * cdy);
                if (cl > 16.f) {
                    cs_face(a, cov[0], cov[1], 6.f, dt);
                    cs_walk_anim(a, S, 1.f, dt);
                    cs_step(a, col, cdx / cl, cdy / cl, S->run_speed * a->scale, dt);
                    return 1;
                }
            }
        }
    }
    /* hurt: a restoring spell (fCombatRestoreHealthPercentMax, not again for fCombatRestoreHealthRestrictTime), else a
     * potion */
    if (hp < CM_HEAL_BELOW && a->restrict_t[OSK_ASPELL_HEAL] <= 0.f && a->nspell) {
        const OskActorSpell *sp = cs_spell(a, OSK_ASPELL_HEAL, 0.f);
        if (sp) {
            a->heal_from = hp; /* where the heal began (fCombatRestoreStopCastThreshold) */
            cast_start(a, sp, d);
            return 1;
        }
    }
    /* a spell is coming: a ward (fCombatMagicWard*) */
    if (a->magic_threat && a->nspell && a->restrict_t[OSK_ASPELL_WARD] <= 0.f && a->mp_max > 0.f && a->mp >= a->mp_max * CM_WARD_EQUIP_LIMIT) {
        const OskActorSpell *sp = cs_spell(a, OSK_ASPELL_WARD, 0.f);
        if (sp) {
            cast_start(a, sp, d);
            return 1;
        }
    }
    if (cs->heals && hp < 0.5f && a->heal_cool <= 0.f) {
        a->heal_cool = 8.f;
        if (a->potions) {
            a->potions--;
            G.stats.heals++;
            a->tactic = OSK_TACTIC_HEAL;
            cev(a, OSK_ACTOR_CEV_HEAL, 0, NULL);
        }
    }
    /* low health: back off for a while (comes back when the time is up or it is cornered) */
    if (cs->flee_health > 0.f && hp < cs->flee_health && (a->tactic == OSK_TACTIC_RETREAT || a->tac_cool <= 0.f)) {
        if (a->tactic != OSK_TACTIC_RETREAT) {
            a->tactic = OSK_TACTIC_RETREAT, a->tac_t = 6.f;
            G.stats.retreats++;
            cev(a, OSK_ACTOR_CEV_RETREAT, 0, NULL);
        }
        a->tac_t -= dt;
        const f32 dx = a->pos[0] - T[0], dy = a->pos[1] - T[1], l = sqrtf(dx * dx + dy * dy);
        const f32 ux = l > 1.f ? dx / l : 0.f, uy = l > 1.f ? dy / l : 1.f;
        cs_face(a, a->pos[0] + ux, a->pos[1] + uy, 6.f, dt);
        cs_walk_anim(a, S, 1.f, dt);
        const f32 v = (S->walk_speed + (S->run_speed - S->walk_speed) * a->run_w) * a->walk_w * a->scale;
        if (a->tac_t <= 0.f || !cs_step(a, col, sinf(a->heading), cosf(a->heading), v, dt)) {
            a->tactic = OSK_TACTIC_CLOSE, a->tac_cool = 8.f; /* cornered or rested: fights again */
            if (a->tac_t > 0.f) a->speed = 0.f;
        }
        return 1;
    }
    /* offensive spells: who has a weapon in hand and likes it better (CSGD equipment score mults) strikes when near;
     * else, the target in a spell's range, a fire-and-forget spell with fCombatCastImmediateOffensiveMagicChance, a
     * concentration one with fCombatCastConcentrationOffensiveMagicChance (lerped by the style's offensive mult),
     * thought of every fCombatMagicDefaultMinCastTime */
    if (a->nspell && a->magic_think <= 0.f && a->restrict_t[OSK_ASPELL_ATTACK] <= 0.f && a->cast_cool <= 0.f) {
        a->magic_think = CM_DEFAULT_MIN_CAST;
        if (!(has_melee(a) && d <= reach * 1.3f && cs->magic < 0.5f)) {
            const OskActorSpell *sp = cs_spell(a, OSK_ASPELL_ATTACK, d);
            if (sp) {
                const f32 chance = (sp->flags & OSK_ASPELL_F_CONC) ? cm_lerp(CM_CON_CHANCE_MIN, CM_CON_CHANCE_MAX, cs->offensive)
                                                                   : cm_lerp(CM_IMM_CHANCE_MIN, CM_IMM_CHANCE_MAX, cs->offensive);
                if (rng_f(&a->rng) < chance) {
                    cast_start(a, sp, d);
                    return 1;
                }
            }
        }
    }
    if (combat_spacing(a, S, col, d, dt)) return 1;
    a->tactic = a->blocking ? OSK_TACTIC_BLOCK : OSK_TACTIC_CLOSE;
    return 0;
}
/* ---- the chase. The original paths every step of it over the navmesh; here that is asked for only where the straight run
 * is not clear, looked at a few times a second, and kept up to date with the target while it is followed. */
#define CHASE_LEVEL 160.f      /* a target farther up or down than this stands on another floor (as a blow has it) */
#define CHASE_LOOK 512.f       /* how far ahead the straight run is looked at */
#define SEARCH_NEAR 96.f       /* who looks for somebody has got to the place */
#define CHASE_DROP 400.f       /* what it jumps down where the navmesh leads down a ledge (the game's go to about 300) */
static int chase_level(Actor *a) {
    /* Closing to strike on a staircase must account for vertical separation.
     * Other combatants retain the normal floor test. */
    const int melee = !a->combat_soft && a->combat_reach <= OSK_ACTOR_REACH_FAR &&
        !(SHOOTS(a->arm_kind) && !a->by_hand) && !(a->keep_max > 0.f && style_of(a)->magic > .5f) && ground_mover(a);
    const f32 height = melee ? fminf(CHASE_LEVEL,fmaxf(36.f,body_of(a)->height*a->scale*.28f)) : CHASE_LEVEL;
    return a->hover > 0.f || fabsf(a->combat_target[2]-a->pos[2])<=height;
}
/* How near it goes: well within its reach, but not into whom it fights (a mammoth is broader than it reaches). */
static f32 chase_stop(const Actor *a) {
    const f32 in = 0.8f * a->combat_reach, body = body_of(a)->radius * a->scale + 24.f;
    return in > body ? in : body < 0.95f * a->combat_reach ? body : 0.95f * a->combat_reach;
}
/* The height of its chest, for what a look at its knees passes under (a table, a beam). */
static f32 chase_chest(const Actor *a) { return fminf(0.55f * body_of(a)->height * a->scale, 70.f); }
/* The straight run to the target: ground all along, no step, wall or closed door; and the same floor at its end. */
static int chase_clear(const Actor *a, const OskCollisionWorld *col, f32 d) {
    const f32 stop = chase_stop(a), len = d - stop < CHASE_LOOK ? d - stop : CHASE_LOOK;
    f32 p[3] = {a->pos[0], a->pos[1], a->pos[2] - a->hover};
    const f32 ux = (a->combat_target[0] - p[0]) / (d > 1.f ? d : 1.f), uy = (a->combat_target[1] - p[1]) / (d > 1.f ? d : 1.f);
    if (!col) return 1;
    for (f32 at = 0.f; at < len;) {
        /* A 64-unit lookahead may miss a whole flight when its next sample
         * is above the floor probe. Keep uphill samples within a step. */
        const f32 span = a->combat_target[2] > p[2] + ACTOR_STEP_HEIGHT ? 20.f : 64.f;
        const f32 step = fminf(len - at, span);
        const f32 q[2] = {p[0] + ux * step, p[1] + uy * step};
        int ok = 0;
        const f32 gz = ground_of(a, col, q[0], q[1], p[2], &ok);
        /* At a switchback a ray toward the target can run back up
         * the same flight. Keep the routed turn if the shortcut would
         * climb above both ends or dip below both ends by a tread. */
        if (ok && a->cpath_n && ground_mover(a) &&
            (gz > fmaxf(a->pos[2],a->combat_target[2])+16.f ||
             gz < fminf(a->pos[2],a->combat_target[2])-16.f)) return 0;
        if (!ok || gz - p[2] > 56.f || p[2] - gz > 72.f) return 0; /* (64 units on: a stair's or a slope's rise) */
        OskRayHit hit;
        const f32 k = body_knee(a);
        f32 o[3] = {p[0], p[1], p[2] + k}, dir[3] = {ux * step, uy * step, gz - p[2]};
        const f32 l = sqrtf(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
        for (int j = 0; j < 3; j++) dir[j] /= l > 1e-3f ? l : 1.f;
        if (l > 1e-3f && osk_collision_raycast(col, o, dir, l, &hit) && hit.normal[2] < 0.6f) return 0;
        o[2] = p[2] + chase_chest(a);
        if (l > 1e-3f && osk_collision_raycast(col, o, dir, l, &hit)) return 0;
        p[0] = q[0], p[1] = q[1], p[2] = gz, at += step;
        if (G.nav_ok && osk_nav_blocked(p)) return 0;
    }
    /* beyond what was looked at, no more up or down than a slope makes of the rest: else it is another floor */
    return fabsf(a->combat_target[2] - p[2]) <= CHASE_LEVEL + 0.5f * (d - stop - len);
}
/* The same two-height check for pathing and an imminent strike.
 * A low obstacle leaves the high ray free. */
static int melee_obstructed(const Actor *a, const OskCollisionWorld *col) {
    if (!col) return 0;
    int blocked = 1;
    for (int up = 0; up < 2 && blocked; up++) { /* (a stone it can strike over is none) */
        const f32 o[3] = {a->pos[0], a->pos[1], a->pos[2] - a->hover + fminf(0.7f * body_of(a)->height * a->scale, 100.f) + 30.f * (f32)up};
        f32 dir[3] = {a->combat_target[0] - o[0], a->combat_target[1] - o[1], a->combat_target[2] + 70.f + 40.f * (f32)up - o[2]};
        const f32 l = sqrtf(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
        OskRayHit hit;
        for (int j = 0; j < 3; j++) dir[j] /= l > 1.f ? l : 1.f;
        blocked = (u8)(l > 24.f && osk_collision_raycast(col, o, dir, l - 20.f, &hit));
    }
    return blocked;
}
/* Where the chase heads: the next waypoint of its way over the navmesh, NULL straight for the target. */
static const f32 *chase_way(Actor *a, const OskCollisionWorld *col, f32 d, int there, f32 dt) {
    if (a->cpath_retry > 0.f) a->cpath_retry -= dt;
    if (a->cnav_ticket) {
        f32 pts[OSK_NAV_MAX_PATH][3];
        u32 pn = 0;
        const int r = osk_nav_poll(a->cnav_ticket, pts, OSK_NAV_MAX_PATH, &pn);
        if (r != 0) {
            a->cnav_ticket = 0;
            if (r > 0 && pn) {
                if (pn > CPATH_MAX) pn = CPATH_MAX;
                memcpy(a->cpath, pts, (size_t)pn * 12);
                a->cpath_n = (u8)pn, a->cpath_i = 0, a->cpath_age = 0.f, a->chase_lost = 0;
                G.stats.nav_paths++;
            } else {
                G.stats.nav_failed++;
                a->cpath_retry = 2.f, a->chase_lost = 1;
            }
        }
    }
    if ((a->chase_look -= dt) <= 0.f) {
        a->chase_look = 0.35f + 0.1f * rng_f(&a->rng);
        /* A centre ray can see through a gap too narrow for the body. Give the
         * route a chance after a blocked step, even with line of sight. */
        /* A short ray over a landing is not a shortcut to a lower floor.
         * Keep the path around a bend while the target remains below. */
        const int stacked = !there && (d<=a->combat_reach || a->cpath_n) && !chase_level(a);
        a->chase_direct = (u8)(!there && !stacked && a->chase_stuck <= 0.f && chase_clear(a, col, d));
        a->chase_wall = 0;
        if (there && col && !a->combat_soft && a->combat_reach <= OSK_ACTOR_REACH_FAR)
            a->chase_wall = (u8)melee_obstructed(a, col);
        if (a->chase_direct) a->cpath_n = 0;
    }
    if (there && !a->chase_wall) { a->cpath_n = 0; return NULL; }
    if (a->chase_direct) return NULL;
    a->cpath_age += dt;
    int stale = !a->cpath_n;
    if (a->cpath_n) {
        const f32 ex = a->combat_target[0] - a->cpath_to[0], ey = a->combat_target[1] - a->cpath_to[1];
        const f32 ez = a->combat_target[2] - a->cpath_to[2];
        stale = ex * ex + ey * ey > 128.f * 128.f || fabsf(ez) > 64.f || a->cpath_age > 5.f; /* (it goes on along the old way until the new one is there) */
        while (a->cpath_i < a->cpath_n) {
            const f32 wx = a->cpath[a->cpath_i][0] - a->pos[0], wy = a->cpath[a->cpath_i][1] - a->pos[1];
            const f32 up = a->cpath[a->cpath_i][2] - a->pos[2]; /* (under a stair is not on it; from a ledge it jumps) */
            if (wx * wx + wy * wy > 32.f * 32.f || up > 100.f || up < -CHASE_DROP) break;
            a->cpath_i++;
        }
        if (a->cpath_i >= a->cpath_n) a->cpath_n = 0, stale = 1;
    }
    if (stale && G.nav_ok && !a->cnav_ticket && a->cpath_retry <= 0.f) {
        a->cnav_ticket = osk_nav_request_hunt(a->pos, a->combat_target, !a->chase_no_doors);
        memcpy(a->cpath_to, a->combat_target, sizeof a->cpath_to);
        a->cpath_retry = 1.f;
        if (a->cnav_ticket) G.stats.nav_requests++;
    }
    if (a->chase_blind > 0.f) { a->chase_blind -= dt; return NULL; }
    if (!a->cpath_n) return NULL;
    /* it comes no nearer (a rock before the waypoint, where the navmesh begins beyond it): straight on for a while, along what stands there */
    const f32 *w = a->cpath[a->cpath_i], wx = w[0] - a->pos[0], wy = w[1] - a->pos[1], away = sqrtf(wx * wx + wy * wy);
    if (w[0] != a->chase_at[0] || w[1] != a->chase_at[1] || away < a->chase_near - 8.f) a->chase_at[0] = w[0], a->chase_at[1] = w[1], a->chase_near = away, a->chase_idle = 0.f, a->chase_blinds -= a->chase_blinds > 0.f ? 0.02f : 0.f;
    else if (a->chase_hold <= 0.f && (a->chase_idle += dt) > 2.5f) { a->chase_idle = 0.f, a->chase_blinds = fminf(a->chase_blinds + 2.f, 8.f), a->chase_blind = a->chase_blinds; return NULL; }
    return w;
}
/* One step of the chase along (ux, uy). On its way over the navmesh a ledge that leads down is jumped off. */
static u32 s_chase_owner; /* whose collision that was */
static f32 s_chase_n[2]; /* the wall the last refused step ran into, its face */
static char s_chase_why[96]; /* (OSK_CHASE_TRACE: what the last refused step ran into) */
static int chase_stride(Actor *a, const OskCollisionWorld *col, const f32 *way, f32 ux, f32 uy, f32 v, f32 step) {
    const f32 nx = a->pos[0] + ux * step, ny = a->pos[1] + uy * step, z = a->pos[2] - a->hover;
    int ok = 0;
    s_chase_n[0] = s_chase_n[1] = 0.f, s_chase_owner = 0;
    f32 gz = ground_of(a, col, nx, ny, z, &ok);
    if (step<=18.f && (!way || way[2]>=z-8.f || a->combat_target[2]<z-2.f))
        gz=stair_ground(a,col,nx,ny,ux,uy,gz,&ok);
    if (way==a->local_way && (!ok || fabsf(z-gz)>ACTOR_STEP_HEIGHT+.1f)) {
        snprintf(s_chase_why,sizeof s_chase_why,"unsupported local step");
        return 0;
    }
    if (way && way!=a->local_way && (!ok || z - gz > 40.f) && z - way[2] > 40.f && z - way[2] <= CHASE_DROP) { /* (deeper than the ground is looked for) */
        int low = 0;
        const f32 lz = ok ? gz : ground_any(col, nx, ny, way[2] + 48.f, &low);
        if ((ok || low) && z - lz <= CHASE_DROP && lz >= way[2] - 40.f) gz = lz, ok = 2;
    }
    if (!ok || gz - z > 40.f || (ok != 2 && z - gz > 64.f)) { snprintf(s_chase_why, sizeof s_chase_why, "ground %d %.0f", ok, (double)(gz - z)); return 0; }
    const f32 np[3] = {nx, ny, gz};
    OskSweepHit hit;
    const int climbing = G.nav_ok && step <= 18.f && a->combat_target[2] > z + 2.f &&
        (!way || way[2] >= z - 8.f) && ground_mover(a);
    if (actor_sweep(a, col, nx, ny, &hit, climbing)) {
        s_chase_n[0] = hit.normal[0], s_chase_n[1] = hit.normal[1], s_chase_owner = hit.owner;
        snprintf(s_chase_why, sizeof s_chase_why, "body wall %x at %.0f normal %.1f %.1f %.1f",
                 (unsigned)hit.owner, (double)(step * hit.t), (double)hit.normal[0], (double)hit.normal[1], (double)hit.normal[2]);
        return 0;
    }
    if (combat_landing_blocked(a,col,np,s_chase_n)) {
        snprintf(s_chase_why,sizeof s_chase_why,"landing wall down %.1f normal %.1f %.1f",
                 (double)(z-gz),(double)s_chase_n[0],(double)s_chase_n[1]);
        return 0;
    }
    if (G.nav_ok && osk_nav_blocked(np)) { snprintf(s_chase_why, sizeof s_chase_why, "a closed door"); return 0; }
    a->pos[0] = nx, a->pos[1] = ny;
    if (z - gz > 64.f && a->hover <= 0.f) a->drop_z = gz, a->drop_v = 100.f; /* (combat_behave lets it fall) */
    else a->pos[2] = gz + a->hover;
    a->speed = v;
    return 1;
}
/* A running step at low frame rates can span several treads. Probe
 * both ways in short increments so each rise and drop is checked.
 * Commit the whole stride or none, preserving side-step and door handling. */
static int chase_step(Actor *a, const OskCollisionWorld *col, const f32 *way, f32 ux, f32 uy, f32 v, f32 step) {
    const f32 goal_z = way ? way[2] : a->combat_target[2];
    if (step <= 14.f || step > 128.f || a->hover > 0.f || (way!=a->local_way && fabsf(goal_z - a->pos[2]) <= 2.f))
        return chase_stride(a, col, way, ux, uy, v, step);
    const int n = (int)ceilf(step / 14.f);
    const f32 origin[3] = {a->pos[0], a->pos[1], a->pos[2]}, speed = a->speed;
    const f32 dz = a->drop_z, dv = a->drop_v;
    for (int i = 0; i < n; ++i) {
        if (!chase_stride(a, col, way, ux, uy, v, step / (f32)n)) {
            memcpy(a->pos, origin, sizeof origin);
            a->speed = speed, a->drop_z = dz, a->drop_v = dv;
            return 0;
        }
        if (a->drop_v != dv) break; /* stop at the start of a drop */
    }
    return 1;
}
#include "actor/actor_landing.inc.h"
/* A short stone ledge can be too high to step down vertically at the
 * first pixel beyond its rim. A downward sweep there correctly reports
 * the departing wall. Only carry forward off a measured outward slope,
 * over a nearby lower floor with nav support and full body clearance. */
static int short_step_off(Actor *a,const OskCollisionWorld *w,const f32 *way) {
    if (!G.nav_ok || !way || way==a->local_way || !a->cpath_n || a->q_dir || a->q_still ||
        a->fol_owned || a->qi_slot>=0 || a->by_hand || SHOOTS(a->arm_kind) ||
        a->combat_soft || a->flees || a->searching || !ground_mover(a)) return 0;
    const f32 *p=a->pos;
    const f32 r=body_of(a)->radius*a->scale, h=body_of(a)->height*a->scale;
    if (r<14.f || r>36.f || h<3.f*r || body_of(a)->half_len*a->scale>12.f) return 0;
    const f32 dx=way[0]-p[0], dy=way[1]-p[1], len=hypotf(dx,dy);
    if (len<r+42.f || way[2]>p[2]-35.f || a->combat_target[2]>p[2]-35.f) return 0;
    const f32 x=dx/len,y=dy/len;
    if (x*sinf(a->heading)+y*cosf(a->heading)<.85f) return 0;
    OskRayHit top,face,base;
    if (!ground_ray(w,p[0],p[1],p[2]+3.f,6.f,&top) || top.terrain || top.normal[2]<.85f) return 0;
    f32 edge=0.f;
    for (int k=1;k<=8;k++) {
        const f32 q[3]={p[0]+x*2.f*k,p[1]+y*2.f*k,p[2]+4.f};
        if (!osk_collision_floor(w,q,70.f,&face)) return 0;
        if (face.point[2]>p[2]-2.f) continue;
        if (face.terrain || face.normal[2]<.08f || face.normal[2]>.35f ||
            x*face.normal[0]+y*face.normal[1]<.85f) return 0;
        edge=2.f*k;
        break;
    }
    if (!edge || !ground_ray(w,p[0]+x*edge,p[1]+y*edge,p[2]+3.f,67.05f,&base)) return 0;
    const f32 z=base.point[2], fall=p[2]-z;
    if (fall<35.f || fall>64.05f || face.point[2]<z+3.f || base.normal[2]<.85f) return 0;
    /* Clear the entire bevel and a full radius before lowering the body. */
    const f32 beyond=edge+(face.point[2]-z)*face.normal[2]/(x*face.normal[0]+y*face.normal[1])+2.f;
    const f32 travel=beyond+r+3.f;
    if (travel>len || travel>68.f) return 0;
    const f32 dest[3]={p[0]+x*travel,p[1]+y*travel,z};
    const f32 low[3]={p[0]+x*beyond,p[1]+y*beyond,z}, motion[3]={x*(travel-beyond),y*(travel-beyond),0.f};
    const OskCapsule cap={r,h};
    f32 nav;
    if (!osk_nav_over(dest,&nav) || fabsf(z-nav)>12.f || osk_nav_blocked(dest) ||
        actor_wall(a,w,dest[0],dest[1],NULL) ||
        osk_actor_sweep_wall(w,&cap,low,motion,ACTOR_STEP_HEIGHT,NULL) ||
        combat_landing_blocked(a,w,dest,NULL)) return 0;
    for (int i=1;i<=12;i++) {
        f32 q[3]={p[0]+x*travel*i/12.f,p[1]+y*travel*i/12.f,z};
        if (osk_nav_blocked(q)) return 0;
        if (travel*i/12.f>=edge && (!ground_ray(w,q[0],q[1],p[2]+4.f,fall+9.f,&base) ||
            fabsf(base.point[2]-z)>4.f)) return 0;
    }
    for(int k=-1;k<=1;k+=2) {
        if(!ground_ray(w,dest[0]+k*y*r*.7f,dest[1]-k*x*r*.7f,z+5.f,10.f,&base)) return 0;
    }
    a->step_from[0]=p[0]; a->step_from[1]=p[1];
    a->step_out[0]=travel*x; a->step_out[1]=travel*y;
    a->drop_v=100.f; a->drop_z=z;
    a->chase_hold=a->chase_stuck=a->stall_age=a->local_t=0.f;
    return 1;
}

#define CHASE_TURN 5.f /* radians a second */
/* On towards the target, d away: along the way or straight, dh what it still has to turn, how much of a run it wants. */
static int chase_advance(Actor *a, const AnimSet *S, const OskCollisionWorld *col, const f32 *way, f32 d, f32 dh, f32 run, f32 dt) {
    const int level = chase_level(a);
    if (way || a->chase_direct) a->chase_hold = 0.f;
    if (a->chase_hold > 0.f) { /* no way there: it stands and watches, and tries again */
        a->chase_hold -= dt;
        a->walk_w = approach(a->walk_w, 0.f, dt * 6.f);
        a->run_w = approach(a->run_w, 0.f, dt * 4.f);
        a->speed = 0.f;
        a->t_idle = osk_anim_time(&S->clip[CLIP_IDLE], a->t_idle + dt, 1);
        return 1;
    }
    /* Move over terrain or static ground with a swept body. */
    int can = S->have[CLIP_WALK] && col;
    a->walk_w = approach(a->walk_w, can ? 1.f : 0.f, dt * 4.f);
    a->run_w = approach(a->run_w, run, dt * 3.f);
    a->t_idle = osk_anim_time(&S->clip[CLIP_IDLE], a->t_idle + dt, 1);
    if (!can) return 1;
    const OskAnimClip *wc = &S->clip[CLIP_WALK], *rc = S->have[CLIP_RUN] ? &S->clip[CLIP_RUN] : wc;
    f32 rw = S->have[CLIP_RUN] ? a->run_w : 0.f;
    f32 cycle = wc->duration + (rc->duration - wc->duration) * rw;
    a->phase += cycle > 0.f ? dt * speed_k(a) / cycle : 0.f;
    a->phase -= floorf(a->phase);
    a->t_walk = a->phase * wc->duration;
    f32 v = (S->walk_speed + (S->run_speed - S->walk_speed) * rw) * a->walk_w * a->scale * speed_k(a);
    if (way && fabsf(dh) > 0.2f) { /* no faster than it can turn into the way: a wolf at a run went round and round a waypoint */
        const f32 wx = way[0] - a->pos[0], wy = way[1] - a->pos[1], tight = CHASE_TURN * 0.5f * sqrtf(wx * wx + wy * wy) / (fabsf(dh) > 1.57f ? 1.f : sinf(fabsf(dh)));
        v = fminf(v, fmaxf(tight, 60.f * a->scale));
    }
    if (!way && d <= a->combat_reach && (level || d<=body_clear(a,0)+16.f || !stair_at_edge(a,col,sinf(a->heading),cosf(a->heading)))) { a->speed = 0.f; a->walk_w = approach(a->walk_w, 0.f, dt * 8.f); return 1; } /* right above or below, or behind a wall, and no way there */
    f32 step = v * dt;
    if (way==a->local_way) {
        if (fabsf(dh)>.18f) { a->speed=0.f; return 1; }
        step=fminf(step,hypotf(way[0]-a->pos[0],way[1]-a->pos[1]));
    } else if ((!way || a->cpath_i + 1u >= a->cpath_n) && level && step > d - chase_stop(a)) step = d - chase_stop(a);
    if (step <= 0.f || fabsf(dh) > 1.2f) { a->speed = 0.f; return 1; }
    if (!way && a->chase_lost && !a->chase_direct && G.nav_ok) { /* no way there: as near as the floor people walk on goes */
        const f32 np[3] = {a->pos[0] + sinf(a->heading) * step, a->pos[1] + cosf(a->heading) * step, a->pos[2]};
        if (osk_nav_over(a->pos, NULL) && !osk_nav_over(np, NULL) &&
            !stair_at_edge(a,col,sinf(a->heading),cosf(a->heading))) {
            snprintf(s_chase_why,sizeof s_chase_why,"nav edge");
            a->speed = 0.f, a->chase_hold = 2.f;
            return 1;
        }
    }
    if (chase_step(a, col, way, sinf(a->heading), cosf(a->heading), v, step)) { a->chase_stuck = 0.f; return 1; }
    /* blocked: round what is in the way (another body, a post at a corner), and look for a way at once */
    static const f32 k_side[4] = {0.7f, -0.7f, 1.3f, -1.3f};
    a->chase_direct = 0;
    a->chase_stuck += dt;
    if (s_chase_owner && G.door_fn && (s_chase_n[0] != 0.f || s_chase_n[1] != 0.f)) {
        const int door = G.door_fn(G.door_user, a->ref_id, s_chase_owner);
        if (door && door != 4) a->speed = 0.f, a->walk_w = approach(a->walk_w, 0.f, dt * 8.f);
        if (door == 1) { a->chase_stuck = 0.f; return 1; } /* it swings open */
        if (door == 2 || door == 3) { /* locked, or a lever's, or it has paws: another way round, else it stands before it */
            a->chase_no_doors = door == 3;
            osk_nav_shut_door(a->pos, s_chase_n, door == 2);
            if (a->cpath_n) a->cpath_n = 0, a->cpath_retry = 0.f;
            a->chase_stuck = 0.f, a->chase_hold = 1.f;
            return 1;
        }
    }
    if (!way && a->chase_lost && a->chase_stuck > 0.3f) a->chase_stuck = 0.f, a->chase_hold = 2.f;
    { /* along the wall */
        const f32 hx = sinf(a->heading), hy = cosf(a->heading), nl = sqrtf(s_chase_n[0] * s_chase_n[0] + s_chase_n[1] * s_chase_n[1]);
        const f32 nx = nl > 0.1f ? s_chase_n[0] / nl : 0.f, ny = nl > 0.1f ? s_chase_n[1] / nl : 0.f, in = hx * nx + hy * ny;
        const f32 tx = hx - in * nx, ty = hy - in * ny, tl = sqrtf(tx * tx + ty * ty);
        if (nl > 0.1f && tl > 0.2f && chase_step(a, col, way, tx / tl, ty / tl, v, step)) { a->speed = v; return 1; }
    }
    if (a->chase_side_retry > 0.f) a->chase_side_retry -= dt;
    if (a->chase_stuck > 0.15f && a->chase_side_retry <= 0.f) {
        for (int k = 0; k < 4; k++) {
            const f32 h = a->heading + k_side[k];
            if (!chase_step(a, col, way, sinf(h), cosf(h), v, step)) continue;
            a->speed = v;
            return 1;
        }
        a->chase_side_retry = 0.2f;
    }
    if (a->chase_stuck > 1.f) {
        /* A stale waypoint never grants permission to cross collision. Ask
         * for a fresh route, preserving any pending async request. */
        a->cpath_n = a->cpath_i = 0;
        a->chase_stuck = 0.f;
        if (!a->cnav_ticket) a->cpath_retry = 0.f;
        a->chase_hold = 0.25f;
    }
    a->speed = 0.f;
    return 1;
}
/* Observe actual displacement, including failed replans and wall slides.
 * Animation speed alone can be nonzero throughout a blocked chase. */
static int chase_walk(Actor *a,const AnimSet *S,const OskCollisionWorld *col,const f32 *way,f32 d,f32 dh,f32 run,f32 dt) {
    s_chase_why[0]=0;
    int result=chase_advance(a,S,col,way,d,dh,run,dt);
    if (!col || a->combat_soft || a->searching || a->flees || a->combat_reach<=0.f ||
        a->combat_reach>OSK_ACTOR_REACH_FAR || !ground_mover(a)) { a->stall_age=0; return result; }
    const f32 dx=a->pos[0]-a->stall_x,dy=a->pos[1]-a->stall_y;
    if (a->stall_age<=0.f || dx*dx+dy*dy>24.f*24.f) {
        a->stall_x=a->pos[0]; a->stall_y=a->pos[1]; a->stall_age=dt;
    } else a->stall_age+=dt;
    if (a->stall_age>=1.15f) {
        (void)rock_fit(a, col, 0);
        a->stall_age=0;
    }
    return result;
}
/* Searching (combat state 2): to the last place it saw the target or heard something, then looking around. 1 = handled. */
static int search_behave(Actor *a, const AnimSet *S, const OskCollisionWorld *col, f32 dt) {
    if (!a->searching) return 0;
    a->search_t -= dt;
    a->sched_t = 2.f; /* no package re-pick meanwhile */
    if (a->search_t <= 0.f || a->combat_reach > 0.f) {
        a->searching = 0;
        if (a->tactic == OSK_TACTIC_SEARCH) a->tactic = OSK_TACTIC_NONE;
        a->sched_t = 0.f;
        cev(a, OSK_ACTOR_CEV_SEARCH_END, 0, NULL);
        return 0;
    }
    if (riding_clip(a)) return 0; /* who lies in wait goes nowhere before it is up (draugr came gliding out of their coffins, lying) */
    a->tactic = OSK_TACTIC_SEARCH;
    const f32 dx = a->search_pos[0] - a->pos[0], dy = a->search_pos[1] - a->pos[1], d = sqrtf(dx * dx + dy * dy);
    if (!a->search_there && !(d <= SEARCH_NEAR && fabsf(a->search_pos[2] - a->pos[2]) <= CHASE_LEVEL)) { /* the way a chase goes */
        memcpy(a->combat_target, a->search_pos, sizeof a->combat_target);
        a->combat_reach = SEARCH_NEAR;
        const f32 *way = chase_way(a, col, d, 0, dt);
        const f32 ax = way ? way[0] - a->pos[0] : dx, ay = way ? way[1] - a->pos[1] : dy, dh = wrap_pi(atan2f(ax, ay) - a->heading), turn = 4.f * dt;
        a->heading = wrap_pi(a->heading + (dh > turn ? turn : dh < -turn ? -turn : dh));
        a->mode = MODE_FACE;
        chase_walk(a, S, col, way, d, dh, S->have[CLIP_RUN] ? 0.5f : 0.f, dt);
        a->combat_reach = 0.f;
        if (a->chase_hold <= 0.f) return 1;
        a->chase_hold = 0.f; /* no way there: as near as this */
    }
    a->search_there = 1;
    /* look round: turn slowly one way, then the other */
    a->walk_w = approach(a->walk_w, 0.f, dt * 6.f);
    a->speed = 0.f;
    a->heading = wrap_pi(a->heading + (fmodf(a->search_t, 6.f) < 3.f ? 0.6f : -0.6f) * dt);
    a->t_idle = osk_anim_time(&S->clip[CLIP_IDLE], a->t_idle + dt, 1);
    return 1;
}
#include "actor/actor_fight.inc.h"
/* An attack, if it has one for where its target is: 1 it strikes, 0 none this time, -1 it has to turn to it first. */
static int combat_strikes(Actor *a, AnimSet *S, f32 d, f32 dx, f32 dy) {
    const f32 off = wrap_pi(atan2f(dx, dy) - a->heading);
    OskActorSwing s;
    memset(&s, 0, sizeof s);
    s.pace = 1.f, s.held = OSK_ATKH_ANY;
    if (!G.pick_fn || (SHOOTS(a->arm_kind) && !a->by_hand)) {
        if (fabsf(off) >= 0.6f) return -1;
    } else {
        s.style = style_of(a), s.staggered = a->foe.staggered, s.blocking = a->foe.blocking;
        s.dist = d, s.reach = a->combat_reach, s.angle = off * 57.29578f;
        const int what = G.pick_fn(G.pick_user, a->ref_id, &s);
        if (chase_trace()) OSK_LOGI("strikes %08x d %.0f reach %.0f angle %.0f -> %d", (unsigned)a->ref_id, (double)d, (double)s.reach, (double)s.angle, what);
        if (what <= 0) return what;
        a->tactic = OSK_TACTIC_CLOSE;
        if (what == 2) a->tactic = OSK_TACTIC_POWER_ATTACK, cev(a, OSK_ACTOR_CEV_POWER_ATTACK, s.event, a->combat_target);
    }
    a->back_t = a->tac_t = 0.f;
    atk_begin(a, S, s.event, s.held, s.pace, s.side);
    a->atk_since = 0.f, a->fight_think = 0.f; /* (as soon as it is done with it, it thinks of the next) */
    a->combat_cool = 1.2f + 1.3f * rng_f(&a->rng); /* (a bow's, and where nobody picks) */
    return 1;
}
#include "actor/actor_doorway.inc.h"

/* The chase and escape share an async path. A route to the old goal
 * must never survive a change of direction. */
static void flee_reset(Actor *a) {
    doorway_route_reset(a);
    a->flee_round = a->flee_wait = a->back_dir = 0.f;
}
static void flee_set(Actor *a, int on) {
    if (on == a->flees) return;
    flee_reset(a);
    a->flees = (u8)on;
    a->hides = a->flee_tries = 0;
    a->keep_cornered = 0.f;
}

/* Straight on is shut (a hollow in the rocks): round over the navmesh, as a chase goes, to a place farther from the foe. 0: there
 * is no way out, it is cornered. (A deer ran to and fro on one spot for good.) */
static int flee_round(Actor *a, const AnimSet *S, const OskCollisionWorld *col, f32 away, f32 dt) {
    static const f32 k_to[6] = {0.f, 0.9f, -0.9f, 1.7f, -1.7f, 2.6f};
    f32 foe[3];
    if (a->flee_round > 0.f) {
        const f32 gx = a->flee_goal[0] - a->pos[0], gy = a->flee_goal[1] - a->pos[1];
        a->flee_round -= dt;
        if (gx * gx + gy * gy < 200.f * 200.f) a->flee_round = 0.f, a->flee_tries = 0;
        else if (a->chase_lost) a->flee_round = 0.f;
        if (a->flee_round <= 0.f) { flee_reset(a); return a->flee_tries == 0; }
    } else {
        if (!G.nav_ok || a->flee_tries >= 6u) { a->flee_tries = 0; return 0; }
        const f32 h = away + k_to[a->flee_tries++];
        a->flee_goal[0] = a->pos[0] + sinf(h) * 1400.f, a->flee_goal[1] = a->pos[1] + cosf(h) * 1400.f, a->flee_goal[2] = a->pos[2];
        flee_reset(a);
        a->flee_round = 6.f;
        a->flee_x = a->pos[0], a->flee_y = a->pos[1];
    }
    memcpy(foe, a->combat_target, sizeof foe);
    memcpy(a->combat_target, a->flee_goal, sizeof foe);
    f32 ax = a->flee_goal[0] - a->pos[0], ay = a->flee_goal[1] - a->pos[1];
    const f32 d = sqrtf(ax * ax + ay * ay), *way = chase_way(a, col, d, 0, dt);
    /* A guessed point behind masonry is not a waypoint. Wait at rest for
     * the broker. Bound a stale route even if the feet shuffle sideways. */
    const f32 mx = a->pos[0] - a->flee_x, my = a->pos[1] - a->flee_y;
    if (mx * mx + my * my > 8.f * 8.f) {
        a->flee_wait = 0.f;
        a->flee_x = a->pos[0], a->flee_y = a->pos[1];
    } else a->flee_wait += dt;
    if (a->flee_wait >= .65f || (!way && !a->chase_direct && !a->cnav_ticket)) {
        memcpy(a->combat_target, foe, sizeof foe);
        flee_reset(a);
        return 0;
    }
    if (!way && !a->chase_direct) {
        memcpy(a->combat_target, foe, sizeof foe);
        a->mode = MODE_FACE;
        a->speed = 0.f;
        a->walk_w = approach(a->walk_w, 0.f, dt * 8.f);
        a->run_w = approach(a->run_w, 0.f, dt * 6.f);
        return 1;
    }
    if (way) ax = way[0] - a->pos[0], ay = way[1] - a->pos[1];
    const f32 dh = wrap_pi(atan2f(ax, ay) - a->heading), turn = CHASE_TURN * dt;
    a->heading = wrap_pi(a->heading + (dh > turn ? turn : dh < -turn ? -turn : dh));
    a->mode = MODE_FACE;
    (void)chase_walk(a, S, col, way, d, dh, S->have[CLIP_RUN] ? 1.f : 0.3f, dt);
    memcpy(a->combat_target, foe, sizeof foe);
    return 1;
}

static void combat_knockback(Actor *a, const OskCollisionWorld *col, f32 dt) {
    if (a->kb_t > 0.f && col) { /* M1 knockback: linear decay over its time, same ground rules as the chase step */
        f32 k = a->kb_len > 0.f ? a->kb_t / a->kb_len : 0.f, step_t = dt < a->kb_t ? dt : a->kb_t;
        a->kb_t -= dt;
        f32 sx = a->kb_vel[0] * k * step_t, sy = a->kb_vel[1] * k * step_t, len = sqrtf(sx * sx + sy * sy);
        if (len > 0.01f) {
            int ok = 0;
            f32 gz = ground_of(a, col, a->pos[0] + sx, a->pos[1] + sy, a->pos[2], &ok);
            const f32 np[3]={a->pos[0]+sx,a->pos[1]+sy,gz};
            if (ok && fabsf(gz - a->pos[2]) <= 60.f && !actor_wall(a, col, np[0], np[1], NULL) &&
                !combat_landing_blocked(a,col,np,NULL) && (!G.nav_ok || !osk_nav_blocked(np)))
                a->pos[0] += sx, a->pos[1] += sy, a->pos[2] = gz;
            else
                a->kb_t = 0.f; /* wall / ledge: stop */
        }
    }
}
static int combat_behave(Actor *a, const OskCollisionWorld *col, f32 dt) {
    const AnimSet *S = &G.sets[a->set];
    if (S->set_flags & OSK_ASET_DRAGON) return 0; /* dragons use dragon_behave, never human stagger/chase */
    arm_step(a, S, dt);
    staff_step(a, dt);
    guard_step(a, dt);
    if (a->drop_v > 0.f) { /* off a ledge */
        const f32 left=hypotf(a->step_out[0],a->step_out[1]);
        if (left>.01f) {
            const f32 speed=fminf(330.f,S->run_speed*a->scale);
            const f32 k=fminf(1.f,fmaxf(120.f,speed)*dt/left);
            const f32 x=a->pos[0]+k*a->step_out[0], y=a->pos[1]+k*a->step_out[1];
            const f32 low[3]={x,y,a->drop_z};
            if (col && !actor_wall(a,col,x,y,NULL) && !(G.nav_ok && osk_nav_blocked(low))) {
                a->pos[0]=x; a->pos[1]=y;
                a->step_out[0]*=1.f-k; a->step_out[1]*=1.f-k;
                a->speed=speed;
                return 1;
            }
            /* Restore the upper support if a door closes during the stride.
             * The old position may already be over the bevel. */
            if (col && !actor_wall(a,col,a->step_from[0],a->step_from[1],NULL)) {
                a->pos[0]=a->step_from[0]; a->pos[1]=a->step_from[1];
            }
            a->speed=0.f;
            a->step_out[0]=a->step_out[1]=a->drop_v=0.f;
            a->cpath_n=0;
            return 1;
        }
        a->step_out[0]=a->step_out[1]=0.f;
        a->drop_v += 1100.f * dt;
        a->pos[2] -= a->drop_v * dt;
        if (a->pos[2] > a->drop_z && !a->combat_dead) return 1;
        a->pos[2] = a->drop_z, a->drop_v = 0.f;
    }
    if ((a->combat || a->combat_dead) && a->furn_state) furn_cancel(a); /* F5 furniture: fights stand up first */
    combat_knockback(a, col, dt);
    if (a->combat_dead) {
        a->combat = 2;
        a->combat_t += dt;
        a->walk_w = a->run_w = a->turn_w = 0.f;
        a->speed = 0.f;
        return 1;
    }
    if (a->combat == 3 && a->warn_clip && !a->arrives && a->combat_reach > 0.f && a->combat_soft != SOFT_THREAT) a->combat = 4, a->combat_t = 0.f; /* enough of that */
    if (a->combat == 1 || a->combat == 3) {
        f32 at = 0.f, dur = 0.6f;
        const int draws = a->combat == 3 && (a->atk_clip == ARM_CLIP(AK_BOW, AC_ATK1) || a->atk_clip == ARM_CLIP(AK_XBOW, AC_ATK1)) && !a->atk_row && S->have[a->atk_clip];
        const f32 pace = a->combat == 3 && a->atk_pace > 0.f ? a->atk_pace : 1.f;
        const OskAnimClip *c = combat_clip(a, S, &at, &dur);
        const f32 hit_t = draws ? S->clip[a->atk_clip].duration + (a->arm_kind == AK_XBOW ? OSK_XBOW_FLIES_S : OSK_BOW_FLIES_S) : a->hit_at > 0.f ? a->hit_at : dur * 0.45f;
        if (a->combat == 3 && !a->combat_hit_fired && a->combat_t >= hit_t) {
            /* One bash is one impact, including clips with duplicate HitFrame markers. */
            const f32 next = draws || a->tactic == OSK_TACTIC_BASH || !c || !(a->hit_at > 0.f)
                                 ? 0.f : hit_time(c, a->hit_at);
            if (next > 0.f) a->hit_at = next;
            else a->combat_hit_fired = 1;
            if (G.attack_fn) G.attack_fn(G.attack_user, a->ref_id);
            if (a->combat != 3) return 1;
        }
        a->speed = 0.f;
        if (a->combat == 3) atk_moves(a, S, col, dt);
        a->combat_t += dt * pace;
        a->walk_w = approach(a->walk_w, 0.f, dt * 6.f);
        if (a->combat_t >= dur) {
            if (a->combat == 1 && G.event_fn && a->dist < G.cfg.event_radius) G.event_fn(G.event_user, a->ref_id, "staggerStop", a->pos);
            a->combat = a->combat_reach > 0.f ? 4 : 0;
            a->combat_t = 0.f;
        }
        if (a->combat_reach > 0.f && !(a->combat == 3 && fabsf(a->atk_side) >= 45.f)) { /* keep facing the target (but for a blow to the side) */
            f32 dh = wrap_pi(atan2f(a->combat_target[0] - a->pos[0], a->combat_target[1] - a->pos[1]) - a->heading), turn = 4.f * dt;
            a->heading = wrap_pi(a->heading + (dh > turn ? turn : dh < -turn ? -turn : dh));
        }
        return 1;
    }
    if (a->combat_reach <= 0.f) {
        doorway_lost(a);
        a->hides = 0;
        if (a->combat == 4) a->combat = 0;
        if (a->blocking) block_end(a);
        return search_behave(a, S, col, dt);
    }
    /* watching a dragon go over does not stop who has somewhere to be */
    if (a->combat_soft == SOFT_USE ? a->talking || a->furn_state : a->combat_soft == SOFT_THREAT ? a->talking || a->q_still : a->combat_soft && (a->talking || a->q_still || (a->mode == MODE_TRAVEL && a->blocked_t < 2.f) || a->mode == MODE_WALK || a->furn_state)) {
        if (a->combat == 4) a->combat = 0;
        return 0;
    }
    const int ready = !a->arm_kind || a->by_hand || a->arm_st == 2 || bare(a);
    if (a->combat_soft == SOFT_THREAT && a->warn_want && fabsf(wrap_pi(atan2f(a->combat_target[0] - a->pos[0], a->combat_target[1] - a->pos[1]) - a->heading)) < 0.5f &&
        lazy_clip((AnimSet *)S, &((AnimSet *)S)->warn[a->warn_want - 1])) { /* (facing him) */
        a->atk_clip = 0, a->atk_row = 0, a->atk_pace = 1.f, a->atk_side = 0.f;
        a->warn_clip = a->warn_want, a->warn_want = 0, a->arrives = 0;
        a->combat = 3, a->combat_t = 0.f, a->combat_hit_fired = 1;
        return 1;
    }
    /* chase: turn + run towards the target, attack within reach */
    a->combat = 4;
    if (a->combat_cool > 0.f) a->combat_cool -= dt;
    f32 dx = a->combat_target[0] - a->pos[0], dy = a->combat_target[1] - a->pos[1], d = sqrtf(dx * dx + dy * dy);
    const int flees = a->flees && !a->combat_soft && a->keep_cornered <= 0.f && d > 1.f;
    const int level = chase_level(a); /* a blow does not reach another floor */
    const int strikes = G.pick_fn && !a->combat_soft && a->combat_reach <= OSK_ACTOR_REACH_FAR && !(SHOOTS(a->arm_kind) && !a->by_hand); /* (else: shoots, or just swings) */
    const int casts = a->keep_max > 0.f && style_of(a)->magic > 0.5f; /* its hands are for its spells, as long as it has magicka for them */
    if (!flees) a->hides = 0;
    else if (flee_hides(a, (AnimSet *)S, col, d, dt)) return 1;
    if (doorway_behave(a, S, col, d, dt)) return 1;
    if (strikes && !casts && !flees && ready && a->cast_t <= 0.f && S->have[CLIP_ATTACK] && fight_thinks(a, (AnimSet *)S, col, d, dx, dy, level, dt)) return 1;
    if (!flees && !a->combat_soft && cs_tactics(a, (AnimSet *)S, col, d, dt)) {
        a->mode = MODE_FACE;
        a->t_idle = osk_anim_time(&S->clip[CLIP_IDLE], a->t_idle + dt, 1);
        return 1;
    }
    if (flees && d > (G.loc.cell ? 2048.f : 4096.f)) { /* fCombatFleeDistanceInterior, -Exterior: far enough */
        cs_walk_anim(a, S, 0.f, dt);
        a->speed = 0.f;
        return 1;
    }
    /* a caster nearer than its spell's optimal range: walks away (no clip walks backwards: it turns, as a retreat does)
     * until it is out there; where it cannot go on, it holds and fights. An animal that flees runs, the same way */
    if (a->keep_cornered > 0.f) a->keep_cornered -= dt;
    if (flees || (a->keep_min > 0.f && d < a->keep_min && d > 1.f && ready && a->keep_cornered <= 0.f)) {
        /* straight away from the target, else as near that as the ground lets it (a rock, a ledge behind it) */
        static const f32 k_off[11] = {0.f, 0.6f, -0.6f, 1.2f, -1.2f, 1.5707963f, -1.5707963f, 1.8f, -1.8f, 2.4f, -2.4f}; /* (the last ones: who flees goes round) */
        const int ways = flees ? 11 : 5;
        const f32 away = atan2f(-dx, -dy);
        if (!flees)
            for (int k = 0; k < 5; k++) { /* back with its eyes on him, if its kind has the steps */
                const int went = gait_go(a, (AnimSet *)S, col, sinf(away + k_off[k]), cosf(away + k_off[k]), dt);
                if (went < 0) break;
                if (went) { a->mode = MODE_FACE, a->cpath_n = 0; return 1; }
            }
        a->gait_on = 0;
        const int tried_route = flees && a->flee_round > 0.f;
        if (tried_route && flee_round(a, S, col, away, dt)) return 1;
        cs_walk_anim(a, S, flees ? 1.f : 0.f, dt);
        const f32 v = (S->walk_speed + (S->run_speed - S->walk_speed) * a->run_w) * a->walk_w * a->scale;
        a->mode = MODE_FACE;
        a->cpath_n = 0;
        if (v < 1.f) { /* only setting off: it turns */
            cs_face(a, a->pos[0] + sinf(away), a->pos[1] + cosf(away), 6.f, dt);
            return 1;
        }
        for (int k = -1; k < ways; k++) { /* (-1: the way it went last frame, while that stays within the fan) */
            if (k < 0 && (a->back_dir == 0.f || fabsf(wrap_pi(a->back_dir - away)) > (flees ? 2.5f : 1.3f))) continue;
            const f32 h = k < 0 ? a->back_dir : wrap_pi(away + k_off[k]);
            /* Try both wall tangents before giving up on a local exit.
             * Do not bounce between two opposite tiny steps in a corner. */
            if (flees && k > 0 && col && v * dt < 10.f &&
                actor_wall(a, col, a->pos[0] + 10.f * sinf(h), a->pos[1] + 10.f * cosf(h), NULL)) continue;
            if (cs_step(a, col, sinf(h), cosf(h), v, dt)) {
                cs_face(a, a->pos[0] + sinf(h), a->pos[1] + cosf(h), 6.f, dt);
                a->back_dir = h;
                return 1;
            }
        }
        a->back_dir = 0.f;
        if (flees && !tried_route && flee_round(a, S, col, away, dt)) return 1;
        if (flees) {
            a->speed = a->walk_w = a->run_w = 0.f;
        }
        a->keep_cornered = 2.f; /* [ASSUMED] cornered: it fights from here a while before it tries again */
    }
    /* a caster within its stand-off distance (its spell's optimal range): holds there, facing the target, and casts */
    if (a->keep_max > 0.f && d > a->combat_reach && d <= a->keep_max) {
        cs_face(a, a->combat_target[0], a->combat_target[1], 5.f, dt);
        a->walk_w = approach(a->walk_w, 0.f, dt * 6.f);
        a->run_w = approach(a->run_w, 0.f, dt * 4.f);
        a->speed = 0.f;
        a->mode = MODE_FACE;
        a->cpath_n = 0;
        a->t_idle = osk_anim_time(&S->clip[CLIP_IDLE], a->t_idle + dt, 1);
        return 1;
    }
    /* the way there: straight while nothing stands between, else over the navmesh */
    f32 ax = dx, ay = dy;
    const f32 *way = chase_way(a, col, d, d <= a->combat_reach && (level || (a->combat_soft && a->combat_soft != SOFT_USE) || a->combat_reach > OSK_ACTOR_REACH_FAR), dt);
    if (col && strikes && !casts && ready && a->stall_age>=.55f && a->local_retry<=0.f &&
        a->local_t<=0.f && short_step_off(a,col,way)) return 1;
    way=landing_way(a,col,way,strikes && !casts && !a->flees && !a->fol_owned && ready,level,d,dt);
    { /* OSK_CHASE_TRACE: once a second how each chase goes */
        const int on = chase_trace();
        if (on && (G.frame % (on > 1 ? 1u : 30u)) == 0) /* (2: every frame) */
            OSK_LOGI("chase %08x at (%.0f %.0f %.0f) d %.0f up %.0f reach %.0f %s way %u/%u (%.0f %.0f %.0f) ticket %x look %.2f stuck %.2f walk %.2f run %.2f v %.0f tactic %d (%s)", (unsigned)a->ref_id, (double)a->pos[0],
                     (double)a->pos[1], (double)a->pos[2], (double)d, (double)(a->combat_target[2] - a->pos[2]), (double)a->combat_reach, a->chase_direct ? "straight" : "round", a->cpath_i, a->cpath_n,
                     way ? (double)way[0] : 0., way ? (double)way[1] : 0., way ? (double)way[2] : 0., (unsigned)a->cnav_ticket, (double)a->chase_look, (double)a->chase_stuck, (double)a->walk_w,
                     (double)a->run_w, (double)a->speed, (int)a->tactic, s_chase_why);
    }
    if (way) ax = way[0] - a->pos[0], ay = way[1] - a->pos[1];
    f32 dh = wrap_pi(atan2f(ax, ay) - a->heading), turn = CHASE_TURN * dt;
    a->heading = wrap_pi(a->heading + (dh > turn ? turn : dh < -turn ? -turn : dh));
    a->mode = MODE_FACE;
    const int bow = (a->combat_soft && a->combat_soft != SOFT_USE) || a->combat_reach > OSK_ACTOR_REACH_FAR;
    if (d <= a->combat_reach && (bow || (level && !a->chase_wall))) {
        a->walk_w = approach(a->walk_w, 0.f, dt * 6.f);
        a->run_w = approach(a->run_w, 0.f, dt * 4.f);
        a->speed = 0.f;
        if (!strikes && a->combat_cool <= 0.f && ready && S->have[CLIP_ATTACK] && (!a->combat_soft || a->combat_soft == SOFT_USE || (SHOOTS(a->arm_kind) && a->combat_soft != SOFT_THREAT))) {
            const int what = combat_strikes(a, (AnimSet *)S, d, dx, dy);
            if (what > 0) return 1;
            a->combat_cool = what < 0 ? 0.f : 0.25f;
        }
        a->t_idle = osk_anim_time(&S->clip[CLIP_IDLE], a->t_idle + dt, 1);
        return 1;
    }
    return chase_walk(a, S, col, way, d, dh, S->have[CLIP_RUN] && d > a->combat_reach * 2.f ? 1.f : 0.3f, dt);
}

/* ---- killed refs: a ring of DEAD_MAX with a hash index (ref_dead runs for every spawn candidate and sim step) */
static u32 dead_slot(u32 ref) { return (ref * 2654435761u) >> 22 & (DEAD_HASH - 1); }
static int dead_index(u32 ref) {
    if (!ref) return -1;
    for (u32 i = dead_slot(ref), n = 0; n < DEAD_HASH && G.dead_hash[i]; i = (i + 1) & (DEAD_HASH - 1), n++) {
        const u32 idx = G.dead_hash[i] - 1u;
        if (G.dead_refs[idx] == ref) return (int)idx;
    }
    return -1;
}
static int dead_known(u32 ref) { return dead_index(ref) >= 0; }
static void dead_reindex(void) {
    memset(G.dead_hash, 0, sizeof G.dead_hash);
    for (u32 k = 0; k < DEAD_MAX; k++) {
        if (!G.dead_refs[k]) continue;
        u32 i = dead_slot(G.dead_refs[k]);
        while (G.dead_hash[i]) i = (i + 1) & (DEAD_HASH - 1);
        G.dead_hash[i] = (u16)(k + 1);
    }
}
static void dead_add(u32 ref) {
    if (!ref || dead_known(ref)) return;
    /* the ring forgets its oldest entry when full, but never a unique actor's (it would come back to life: a named NPC
     * killed early stood up again after DEAD_MAX later kills); only when every slot holds one does the oldest go */
    u32 k = G.dead_next % DEAD_MAX;
    for (u32 n = 0; n < DEAD_MAX && G.dead_refs[k] && (G.dead_flags[k] & DEAD_F_UNIQUE); n++) {
        G.dead_next++;
        k = G.dead_next % DEAD_MAX;
    }
    G.dead_next++;
    const int evict = G.dead_refs[k] != 0;
    G.dead_refs[k] = ref;
    G.dead_hours[k] = G.game_hours;
    const OskRecActorRef *r = achr_row(ref);
    u8 fl = 0u;
    if (G.respawn_fn) fl = G.respawn_fn(G.respawn_user, ref) > 0.f ? 0u : DEAD_F_UNIQUE;
    else if (r && ((r->flags & OSK_ACTOR_F_STARTS_DEAD) ||
              ((r->flags & OSK_ACTOR_F_PERSISTENT) && !(r->flags & OSK_ACTOR_F_LEVELLED))))
        fl |= DEAD_F_UNIQUE;
    G.dead_flags[k] = fl;
    if (evict) { dead_reindex(); return; } /* the oldest is forgotten (after DEAD_MAX kills): rare */
    u32 i = dead_slot(ref);
    while (G.dead_hash[i]) i = (i + 1) & (DEAD_HASH - 1);
    G.dead_hash[i] = (u16)(k + 1);
}
static void dead_clear(void) {
    memset(G.dead_refs, 0, sizeof G.dead_refs);
    memset(G.dead_hours, 0, sizeof G.dead_hours);
    memset(G.dead_flags, 0, sizeof G.dead_flags);
    memset(G.dead_hash, 0, sizeof G.dead_hash);
    G.dead_next = 0;
}

void osk_actors_set_dead_respawn_flags(u32 ref_id, int is_unique, int is_cleared) {
    const int k = dead_index(ref_id);
    if (k < 0) return;
    u8 fl = 0;
    if (is_unique) fl |= DEAD_F_UNIQUE;
    if (is_cleared) fl |= DEAD_F_CLEARED;
    G.dead_flags[k] = fl;
}

void osk_actors_forget_dead(u32 ref) {
    const int k = dead_index(ref);
    if (k >= 0) {
        G.dead_refs[k] = 0;
        G.dead_hours[k] = 0.f;
        G.dead_flags[k] = 0;
        dead_reindex();
    }
    Actor *a = G.ok ? find_actor(ref) : NULL;
    if (a && a->combat_dead && !a->visible) actor_release(a); /* an unseen body: it spawns alive the next time */
}

int osk_actors_revive(u32 ref, int gets_up) {
    const int k = dead_index(ref);
    if (k >= 0) {
        G.dead_refs[k] = 0, G.dead_hours[k] = 0.f, G.dead_flags[k] = 0;
        dead_reindex();
    }
    Actor *a = G.ok ? find_actor(ref) : NULL;
    if (!a || !a->combat_dead) return k >= 0;
    memset(&a->doorway, 0, sizeof a->doorway);
    a->combat = a->combat_dead = a->collapse = 0, a->combat_t = a->combat_reach = 0.f;
    if (a->arm_dropped && a->weapon) a->arm_dropped = 0, cev(a, OSK_ACTOR_CEV_PICKUP_WEAPON, a->weapon, a->pos);
    if (gets_up && (a->rag == RAG_LIES || a->rag == RAG_LANDED) && !(G.sets[a->set].set_flags & OSK_ASET_DRAGON)) {
        rag_drop(a);
        gets_up = rag_begin_ex(a, 1);
    } else gets_up = gets_up && a->rag_slot;
    if (gets_up) a->knocked_down = 1, a->kd_hold = 0.f, a->kd_delay = 0.5f;
    else rag_drop(a), a->rag = RAG_NONE;
    return 1;
}

void osk_actors_set_game_hours(f32 hours) {
    if (!isfinite(hours) || hours < 0.f) return;
    const f32 was = G.game_hours;
    G.game_hours = hours;
    if (G.has_game_hours && fabsf(hours - was) < 0.05f) { G.game_hours = was; return; } /* every three minutes will do */
    G.has_game_hours = 1;
    u32 back[32], n = 0;
    for (u32 k = 0; k < DEAD_MAX && n < OSK_ARRAY_COUNT(back); k++) {
        const u32 ref = G.dead_refs[k];
        if (!ref || G.dead_flags[k] & DEAD_F_UNIQUE) continue;
        const f32 gone = hours - G.dead_hours[k]; /* 0x4c2850 */
        if (gone < 24.f) continue;
        const f32 limit = G.respawn_fn ? G.respawn_fn(G.respawn_user, ref) : G.dead_flags[k] & DEAD_F_CLEARED ? ACTOR_RESPAWN_CLEARED_HOURS : ACTOR_RESPAWN_HOURS;
        if (limit <= 0.f || gone <= limit) continue;
        G.dead_refs[k] = 0;
        G.dead_hours[k] = 0.f;
        G.dead_flags[k] = 0;
        back[n++] = ref;
    }
    for (u32 i = 0; G.ok && i < G.cfg.max_actors; i++) { /* who lies here in sight counts from when he is left */
        const Actor *a = &G.actors[i];
        const int k = a->active && a->combat_dead ? dead_index(a->ref_id) : -1;
        if (k >= 0) G.dead_hours[k] = hours;
    }
    if (!n) return;
    dead_reindex();
    for (u32 i = 0; i < n; i++) {
        for (u32 k = 0; k < REMEMBER; k++) /* where he was placed, not where he fell */
            if (G.remember[k].ref == back[i]) G.remember[k].ref = 0;
        Actor *a = G.ok ? find_actor(back[i]) : NULL;
        if (a) actor_release(a); /* he had just come in */
        if (G.body_fn) G.body_fn(G.body_user, back[i], 0, NULL); /* whole again */
        if (G.alive_fn) G.alive_fn(G.respawn_user, back[i]);
    }
}

int osk_actors_command(u32 ref, u32 cmd) {
    Actor *a = find_actor(ref);
    if (cmd == OSK_ACTOR_CMD_DIE) dead_add(ref); /* remembered even when not loaded */
    if (!a || a->combat_dead) return 0;
    switch (cmd) {
    case OSK_ACTOR_CMD_STAGGER:
        if (G.sets[a->set].set_flags & OSK_ASET_DRAGON) return 0;
        if (a->combat == 3 || a->combat <= 1 || a->combat == 4) { a->combat = 1; a->combat_t = 0.f; }
        return 1;
    case OSK_ACTOR_CMD_DIE:
        a->combat = 2; a->combat_dead = 1; a->combat_t = 0.f; a->combat_reach = 0.f;
        if (a->arm_out && a->arm_att >= 0) {
            a->arm_dropped = 1;
            cev(a, OSK_ACTOR_CEV_WEAPON_FALLS, a->weapon, a->pos);
        }
        a->arm_out = 0; a->arm_st = 0; a->arm_w = 0.f;
        a->collapse = !G.sets[a->set].have[CLIP_DEATH]; /* A1: creatures without a death clip topple over */
        if (a->talking) { a->talking = 0; G.talk_ref = 0; }
        return 1;
    case OSK_ACTOR_CMD_ATTACK: if (a->combat != 1) atk_begin(a, &G.sets[a->set], 0u, OSK_ATKH_ANY, 1.f, 0.f); return 1;
    default: a->combat = 0; a->combat_reach = 0.f; return 1;
    }
}

int osk_actors_dragon_allow_flying(u32 ref, int allow) {
    Actor *a = find_actor(ref);
    if (!a || !(G.sets[a->set].set_flags & OSK_ASET_DRAGON)) return 0;
    a->d_nofly = !allow;
    if (!allow) a->d_rend_req = 1; /* airborne: comes down where it is */
    return 1;
}
static int rag_again(Actor *a) { /* one at rest goes limp once more, from how it lies */
    if (G.sets[a->set].set_flags & OSK_ASET_DRAGON) return 0;
    const u8 placed = a->rag_placed, was = a->rag;
    if (a->rag_slot) rag_drop(a);
    a->rag_placed = 0;
    if (rag_begin_ex(a, 1)) return 1;
    a->rag_placed = placed, a->rag = was == RAG_LANDED ? RAG_LIES : was;
    return 0;
}
u32 osk_actors_floor_gone(const f32 c[3], f32 radius) {
    u32 n = 0;
    for (u32 i = 0; G.col && i < G.cfg.max_actors; i++) {
        Actor *a = &G.actors[i];
        if (!a->active || !a->combat_dead || (a->rag != RAG_LIES && a->rag != RAG_LANDED)) continue;
        const f32 d[3] = {a->pos[0] - c[0], a->pos[1] - c[1], a->pos[2] - c[2]}, l = radius + 40.f, o[3] = {a->pos[0], a->pos[1], a->pos[2] + 10.f}, down[3] = {0.f, 0.f, -1.f};
        OskRayHit h;
        if (d[0] * d[0] + d[1] * d[1] + d[2] * d[2] < l * l && !osk_collision_raycast(G.col, o, down, 60.f, &h)) n += (u32)rag_again(a);
    }
    return n;
}
u32 osk_actors_limp(u32 *refs, u32 cap) {
    u32 n = 0;
    for (u32 i = 0; i < G.cfg.max_actors && n < cap; i++)
        if (G.actors[i].active && G.actors[i].combat_dead && G.actors[i].rag == RAG_FALLS && !G.actors[i].rag_placed) refs[n++] = G.actors[i].ref_id;
    return n;
}
f32 osk_actors_hold(u32 ref, const f32 at[3], const f32 to[3], f32 now[3]) {
    Actor *a = find_actor(ref);
    if (!a || !a->combat_dead) return 0.f;
    if (at && to && (a->rag == RAG_LIES || a->rag == RAG_LANDED)) {
        const OskRagdollDef *df = G.rag_data ? rag_def_of(&G.sets[a->set]) : NULL;
        if (!df || rag_bodies(df)[0].mass > OSK_PULL_MOST || !rag_again(a)) return 0.f; /* (a mammoth stays where it fell) */
    }
    if (a->rag != RAG_FALLS || !a->rag_slot) return 0.f;
    OskRagdoll *r = &G.rags[a->rag_slot - 1];
    osk_ragdoll_hold(r, at, to);
    if (now && !osk_ragdoll_held(r, now)) memcpy(now, a->pos, 3 * sizeof *now);
    return osk_ragdoll_mass(r);
}
int osk_actors_dragon_rend(u32 ref, f32 seconds) {
    Actor *a = find_actor(ref);
    if (!a || a->combat_dead || !(G.sets[a->set].set_flags & OSK_ASET_DRAGON)) return 0;
    a->d_rend = seconds;
    a->d_rend_req = 1;
    return 1;
}

void osk_actors_blow(u32 ref, const f32 at[3], const f32 J[3]) {
    Actor *a = find_actor(ref);
    if (!a || !J) return;
    const f32 chest[3] = {a->pos[0], a->pos[1], a->pos[2] + 95.f * a->scale};
    if (a->rag == RAG_FALLS) {
        osk_ragdoll_blow(&G.rags[a->rag_slot - 1], at ? at : chest, J);
        return;
    }
    if (a->rag) return;
    memcpy(a->blow_at, at ? at : chest, sizeof a->blow_at);
    memcpy(a->blow, J, sizeof a->blow);
    a->blow_t = G.clock > 0.f ? G.clock : 1e-3f;
}
f32 osk_death_speed(f32 damage, int ranged, f32 mass) {
    const f32 d0 = 1.f, d1 = ranged ? 50.f : 40.f, f0 = ranged ? 10.f : 4.f, f1 = ranged ? 30.f : 12.f;
    f32 k = (fabsf(damage) - d0) / (d1 - d0);
    k = !(k > 0.f) ? 0.f : k > 1.f ? 1.f : k;
    return (f0 + k * (f1 - f0)) / (3.f + 0.15f * (mass > 0.f ? mass : 0.f)) * 69.99125f;
}
void osk_actors_blow_kills(u32 ref, const f32 dir[3], f32 damage, int ranged, f32 mass) {
    Actor *a = find_actor(ref);
    if (!a || a->rag) return;
    const f32 v = osk_death_speed(damage, ranged, mass);
    for (int k = 0; k < 3; k++) a->kill_v[k] = dir[k] * v;
}
void osk_actors_set_killer_fn(u32 (*fn)(u32 victim)) { G.killer_fn = fn; }

int osk_actors_knockback(u32 ref, const f32 vel[2], f32 time) {
    Actor *a = find_actor(ref);
    if (!a || !vel || time <= 0.f || (G.sets[a->set].set_flags & OSK_ASET_DRAGON)) return 0;
    if (a->rag == RAG_FALLS) {
        osk_ragdoll_push(&G.rags[a->rag_slot - 1], (const f32[3]){vel[0], vel[1], 0.f});
        return 1;
    }
    if (a->rag) return 1;
    a->kb_vel[0] = vel[0], a->kb_vel[1] = vel[1];
    a->kb_t = a->kb_len = time;
    return 1;
}

void osk_actors_set_combat_target(u32 ref, const f32 target[3], f32 reach) {
    Actor *a = find_actor(ref);
    if (!a || a->combat_dead) return;
    if (!target || reach <= 0.f) {
        flee_set(a, 0);
        a->local_t = a->local_retry = a->stall_age = 0.f;
        doorway_lost(a);
        if (a->combat_reach > 0.f) {
            if (spacing_active(a) || a->back_t > 0.f) spacing_end(a, 0.f);
            a->fight_think = 0.f;
            a->chase_look = 0.f;
            a->chase_wall = a->chase_direct = 0;
        }
        a->combat_reach = 0.f;
        return;
    }
    memcpy(a->combat_target, target, sizeof a->combat_target);
    a->combat_reach = reach;
    a->combat_soft = 0;
}
void osk_actors_set_combat_keep(u32 ref, f32 near, f32 far) {
    Actor *a = find_actor(ref);
    if (!a) return;
    a->keep_max = far > 0.f ? far : 0.f;
    a->keep_min = far > 0.f && near > 0.f && near < far ? near : 0.f;
}
void osk_actors_set_combat_flee(u32 ref, int on) {
    Actor *a = find_actor(ref);
    if (a) flee_set(a, on && !(G.sets[a->set].set_flags & OSK_ASET_DRAGON));
}
void osk_actors_set_speed_mult(u32 ref, f32 k) {
    Actor *a = find_actor(ref);
    if (a) a->speed_k = k;
}
void osk_actors_combat_soft(u32 ref) {
    Actor *a = find_actor(ref);
    if (a) a->combat_soft = 1;
}
void osk_actors_combat_use(u32 ref) {
    Actor *a = find_actor(ref);
    if (a && !a->combat_dead) a->combat_soft = SOFT_USE;
}
void osk_actors_threatens(u32 ref, int now) {
    Actor *a = find_actor(ref);
    if (!a || a->combat_dead) return;
    a->combat_soft = SOFT_THREAT;
    if (!now) return;
    AnimSet *S = &G.sets[a->set];
    warn_keys(S);
    a->warn_want = 0;
    for (int c = 0, r = (int)(rng_f(&a->rng) * 100.f); c < 3 && !a->warn_want; c++)
        if (S->warn[c].key && r < S->warn_pct[c]) a->warn_want = (u8)(c + 1), (void)lazy_clip(S, &S->warn[c]);
}
void osk_actors_leaves(u32 ref) {
    Actor *a = find_actor(ref);
    if (a) a->leaves = 1;
}
int osk_actors_arrives(u32 ref) {
    Actor *a = find_actor(ref);
    if (!a) return 0;
    AnimSet *S = &G.sets[a->set];
    if (!S->desc || !S->have[CLIP_IDLE]) return 0; /* (still being read) */
    warn_keys(S);
    if (!S->arrive || !S->warn[S->arrive - 1].key || a->combat_dead) return 1;
    if (!lazy_clip(S, &S->warn[S->arrive - 1])) return 0;
    a->atk_clip = 0, a->atk_row = 0, a->atk_pace = 1.f, a->atk_side = 0.f;
    a->warn_clip = S->arrive, a->warn_want = 0, a->arrives = 1;
    a->combat = 3, a->combat_t = 0.f, a->combat_hit_fired = 1;
    return 1;
}
int osk_actors_heard(u32 ref, OskActorHeard *o) {
    const Actor *a = find_actor(ref);
    if (!a) return 0;
    o->race = a->race, o->weapon = a->weapon, o->dist = a->dist;
    o->armed = a->arm_kind && a->arm_out, o->shod = a->shod, o->running = a->run_w > 0.5f;
    o->ready = !a->combat_dead && (a->arm_kind && !a->by_hand ? a->arm_out : a->arm_out || a->claws);
    o->attacks = a->combat == 3 && !a->warn_clip, o->staggers = a->combat == 1, o->torch = a->torch_out;
    return 1;
}
int osk_actors_has_bow(u32 ref) {
    const Actor *a = find_actor(ref);
    return a && SHOOTS(a->arm_kind) && !a->by_hand && !bare(a);
}
int osk_actors_arm(u32 ref) {
    const Actor *a = find_actor(ref);
    if (!a || !a->arm_kind || a->combat_dead || a->disarmed || a->arm_waits || bare(a) || G.sets[a->set].arm_built_in) return 0;
    return SHOOTS(a->arm_kind) ? OSK_ACTOR_ARM_BOW : OSK_ACTOR_ARM_BLADE;
}
int osk_actors_rearm(u32 ref, const u32 (*held)[4], u32 n) {
    Actor *a = find_actor(ref);
    const AnimSet *S = a ? &G.sets[a->set] : NULL;
    if (!a || !G.persons || n > OSK_ACTOR_HELD || a->combat_dead || !S->armed || S->arm_built_in) return -1;
    int kind = 0;
    for (u32 i = 0; i < n && !kind; i++)
        if ((kind = arm_kind_of(held[i][2])) != 0 && (!S->have[ARM_CLIP(kind, AC_IDLE)] || !osk_assets_find((u64)held[i][0] | ((u64)held[i][1] << 32), NULL))) return -1;
    if (a->disarmed || a->arm_waits || bare(a) || a->swimming || a->km_on) return 0;
    memset(a->arm_next, 0, sizeof a->arm_next);
    if (n) memcpy(a->arm_next, held, n * sizeof held[0]);
    a->arm_next_n = (u8)n, a->arm_waits = 1;
    if (!a->arm_kind) rearm(a, S); /* (it had no weapon) */
    return 1;
}
int osk_actors_rearming(u32 ref) {
    const Actor *a = find_actor(ref);
    return a && a->arm_waits;
}
const u32 *osk_actors_hangs(u32 ref) {
    const Actor *a = find_actor(ref);
    return a ? a->hangs : NULL;
}
void osk_actors_fists(u32 ref, int on) {
    Actor *a = find_actor(ref);
    if (a) a->fists = (u8)(on != 0);
}
int osk_actors_by_hand(u32 ref, int on) {
    Actor *a = find_actor(ref);
    if (!a || a->arm_kind != AK_BOW || !G.sets[a->set].arm_built_in || !G.sets[a->set].have[CLIP_ATTACK]) return 0;
    if (a->combat != 3) a->by_hand = (u8)(on != 0); /* (not half way through a shot) */
    return a->by_hand;
}

void osk_actors_set_door_callback(OskActorDoorFn fn, void *user) { G.door_fn = fn, G.door_user = user; }
void osk_actors_set_attack_pick(OskActorPickFn fn, void *user) { G.pick_fn = fn, G.pick_user = user; }
void osk_actors_set_attack_callback(OskActorAttackFn fn, void *user) {
    G.attack_fn = fn;
    G.attack_user = user;
}

void osk_actors_set_dragon_landing_fn(OskActorDragonLandFn fn, void *user) {
    G.dragon_land_fn = fn;
    G.dragon_land_user = user;
}
void osk_actors_set_dragon_callback(OskActorDragonFn fn, void *user) {
    G.dragon_fn = fn;
    G.dragon_user = user;
}

void osk_actors_revive_all(void) {
    dead_clear();
    for (u32 i = 0; i < MAX_ACTORS; i++) {
        Actor *a = &G.actors[i];
        a->combat = 0, a->combat_dead = 0, a->combat_reach = 0.f, a->collapse = 0;
        rag_drop(a);
        a->rag = RAG_NONE;
    }
}

/* ------------------------------------------------------------------ NPC combat AI, killmoves, followers, perches, lips */
void osk_actors_set_combat_style(u32 ref, const OskCombatStyle *cs) {
    Actor *a = find_actor(ref);
    if (!a) return;
    if (cs) a->cs = *cs; else osk_actors_default_combat_style(&a->cs);
    a->cs_set = 1;
}
void osk_actors_set_combat_spells(u32 ref, const OskActorSpell *sp, u32 n) {
    Actor *a = find_actor(ref);
    if (!a) return;
    if (n > OSK_ACTOR_SPELLS) n = OSK_ACTOR_SPELLS;
    if (sp && n) memcpy(a->spell, sp, n * sizeof *sp);
    a->nspell = (u8)(sp ? n : 0);
}
void osk_actors_set_combat_vitals(u32 ref, f32 health, f32 mp, f32 mp_max, u32 potions) {
    Actor *a = find_actor(ref);
    if (!a) return;
    health = clampf(health, 0.f, 1.f);
    a->hp_lost = 1.f - health;
    a->mp_max = mp_max > 0.f ? mp_max : 0.f;
    a->mp = clampf(mp, 0.f, a->mp_max);
    a->potions = (u8)(potions > 255u ? 255u : potions);
}
int osk_actors_hand_pos(u32 ref, int hand, f32 out[3]) {
    f32 m[12];
    if (!out || !osk_actors_hand_xform(ref, hand, m)) return 0;
    out[0] = m[3], out[1] = m[7], out[2] = m[11];
    return 1;
}
int osk_actors_hand_xform(u32 ref, int hand, f32 out[12]) {
    const Actor *a = find_actor(ref);
    if (!a || !out || !a->model || !a->model_valid) return 0;
    const s16 b = G.sets[a->set].mag_bone[hand ? 1 : 0];
    if (b < 0) return 0;
    f32 w[12];
    actor_world(a, w);
    mat34_mul(w, a->model[b], out);
    return 1;
}
u32 osk_actors_torches(OskActorTorch *out, u32 cap) {
    u32 n = 0;
    for (u32 i = 0; i < G.cfg.max_actors && n < cap && G.ok; i++) {
        const Actor *a = &G.actors[i];
        if (!a->active || !a->torch_out || !a->model || !a->model_valid) continue;
        f32 w[12];
        actor_world(a, w);
        out[n].ref_id = a->ref_id, out[n].form = a->torch;
        mat34_mul(w, a->model[G.sets[a->set].off_bone], out[n++].m);
    }
    return n;
}
int osk_actors_casting(u32 ref, OskActorCast *o) {
    const Actor *a = find_actor(ref);
    if (!o) return 0;
    memset(o, 0, sizeof *o);
    if (!a || a->cast_t <= 0.f || !a->cast_form) return 0;
    o->form = a->cast_form, o->hand = a->mc_hand, o->kind = a->mc_kind, o->flags = a->mc_flags;
    o->phase = !a->mc_fired ? OSK_ACAST_CHARGE : mcs_held(a->mc_style) && a->mc_t < a->mc_stop ? OSK_ACAST_HOLD : OSK_ACAST_RELEASE;
    o->left = o->phase == OSK_ACAST_HOLD ? a->mc_stop - a->mc_t : 0.f;
    return 1;
}
void osk_actors_cast_stop(u32 ref) {
    Actor *a = find_actor(ref);
    if (a) cast_cut(a);
}
void osk_actors_set_magic_threat(u32 ref, int threat) {
    Actor *a = find_actor(ref);
    if (!a) return;
    if (threat) a->magic_threat = 1, a->threat_t = 0.5f; /* lasts a moment past the last report */
}
void osk_actors_set_magic_active(u32 ref, u32 kinds) {
    Actor *a = find_actor(ref);
    if (!a) return;
    a->has_cloak = (u8)((kinds >> OSK_ASPELL_CLOAK) & 1u);
    a->has_armor = (u8)((kinds >> OSK_ASPELL_ARMOR) & 1u);
    a->has_summon = (u8)(((kinds >> OSK_ASPELL_SUMMON) | (kinds >> OSK_ASPELL_REANIMATE)) & 1u);
}
int osk_actors_combat_info(u32 ref, OskActorCombatInfo *o) {
    const Actor *a = find_actor(ref);
    if (!a || !o) return 0;
    memset(o, 0, sizeof *o);
    o->combat_state = a->combat_dead || a->combat_soft >= SOFT_THREAT ? 0 : a->combat_reach > 0.f || a->combat == 3 || a->km_on ? 1 : a->searching ? 2 : 0;
    o->tactic = a->km_on ? OSK_TACTIC_KILLMOVE : a->tactic;
    o->blocking = (u8)guard_up(a), o->guard_hit = a->guard_hit > 0.f;
    o->potions = a->potions;
    o->health = 1.f - a->hp_lost;
    o->magicka = a->mp, o->magicka_max = a->mp_max;
    o->disarmed = a->disarmed;
    o->torch = a->torch_out;
    o->yielding = a->yielding;
    return 1;
}
void osk_actors_disarm(u32 ref, const f32 dropped_pos[3], u32 dropped_weapon, u32 backup_weapon) {
    Actor *a = find_actor(ref);
    if (!a || a->combat_dead) return;
    a->disarmed = 1;
    a->disarm_t = 0.f, a->lies_t = 1.f;
    if (a->arm_kind) a->arm_was = a->arm_kind;
    a->arm_kind = AK_NONE, a->arm_dropped = 1, a->arm_st = 0, a->arm_w = 0.f; /* fists, until it has it back */
    a->dropped_weapon_form = dropped_weapon;
    if (backup_weapon) a->backup_weapon = backup_weapon;
    if (dropped_pos) {
        memcpy(a->dropped_pos, dropped_pos, 12);
        a->has_dropped_weapon = 1;
    } else {
        a->has_dropped_weapon = 0;
    }
    a->arm_out = 0;
}
u32 osk_actors_weapon_in_hand(u32 ref, f32 m[12]) {
    const Actor *a = find_actor(ref);
    if (!a || !a->model_valid || !a->weapon || !a->arm_kind || a->arm_att < 0 || !(a->arm_out || a->arm_dropped)) return 0;
    const AnimSet *S = &G.sets[a->set];
    const s16 hand = a->arm_kind == AK_BOW ? S->off_bone : S->hand_bone;
    f32 w[12];
    actor_world(a, w);
    mat34_mul(w, a->model[hand >= 0 ? (u32)hand : a->att_bone[a->arm_att]], m);
    return a->weapon;
}
int osk_actors_weapon_lies(u32 ref, const f32 pos[3]) {
    Actor *a = find_actor(ref);
    if (!a || (!a->arm_kind && !a->disarmed)) return 0;
    a->lies_t = 0.5f;
    memcpy(a->dropped_pos, pos, 12);
    if (a->combat_dead) { a->arm_dropped = 1; return 0; }
    if (a->disarmed) return 0;
    osk_actors_disarm(ref, pos, a->weapon, 0);
    return 1;
}
int osk_actors_is_blocking(u32 ref) {
    const Actor *a = find_actor(ref);
    return a && guard_up(a);
}
void osk_actors_set_search(u32 ref, const f32 last_seen[3], f32 seconds) {
    Actor *a = find_actor(ref);
    if (!a || a->combat_dead) return;
    if (!last_seen || seconds <= 0.f) {
        if (a->searching) { a->searching = 0; a->sched_t = 0.f; cev(a, OSK_ACTOR_CEV_SEARCH_END, 0, NULL); }
        return;
    }
    if (!a->searching) cev(a, OSK_ACTOR_CEV_SEARCH, 0, last_seen);
    const f32 mx = last_seen[0] - a->search_pos[0], my = last_seen[1] - a->search_pos[1];
    if (!a->searching || mx * mx + my * my > SEARCH_NEAR * SEARCH_NEAR) a->search_there = 0; /* (looking round there already) */
    a->searching = 1;
    a->search_t = seconds;
    memcpy(a->search_pos, last_seen, sizeof a->search_pos);
    if (a->furn_state) furn_cancel(a);
}

/* ---- finishing moves: his half of a clip for two (directive kind 2 with `pair`), told by the app what moment it is */
int osk_actors_in_killmove(u32 ref) {
    const Actor *a = find_actor(ref);
    return a && a->km_on;
}
int osk_actors_can_pair(u32 ref) {
    const Actor *a = find_actor(ref);
    if (!a || a->combat_dead || a->km_on || a->rag || a->knocked_down || a->up_clip || a->swimming || a->hover > 35.f || a->furn_state || a->q_dir >= 2 || !a->model_valid) return 0;
    if (G.sets[a->set].set_flags & OSK_ASET_DRAGON) /* down on its feet, and free to be taken */
        return a->dstate == DS_GROUND || a->dstate == DS_GROUND_BREATH || a->dstate == DS_BITE || a->dstate == DS_WING || a->dstate == DS_TAIL;
    return a->bl_on || a->bl_st ? 2 : 1;
}
int osk_actors_can_pair_led(u32 ref) { /* the same for a script's two, which a scene may lead just now: on its feet is enough */
    OskActorState st;
    const Actor *a = find_actor(ref);
    if (!a || a->combat_dead || a->km_on || a->rag || a->knocked_down || a->swimming || !a->model_valid || !osk_actors_get_loaded(ref, &st) || st.flies) return 0;
    return a->q_dir != 2 || !in_vehicle(a);
}
static const FurnClip *pair_clip(u32 ref, u64 key, int *state) {
    const Actor *a = find_actor(ref);
    *state = -1;
    if (!a || !key || !osk_assets_find(key, NULL)) return NULL;
    AnimSet *S = &G.sets[a->set];
    const int k = qidle_get(S, key);
    if (k >= 0) { *state = 1; return &S->qidle[k]; }
    for (int i = 0; i < QIDLE_MAX; i++)
        if (S->qidle[i].key == key && S->qidle[i].pend_state != FP_FAILED) *state = 0;
    return NULL;
}
int osk_actors_clip_ready(u32 ref, u64 key, f32 place[4]) {
    int st;
    const FurnClip *c = pair_clip(ref, key, &st);
    if (c && place) {
        const OskAnimRootKey *r = c->clip.hdr->root_key_count ? (const OskAnimRootKey *)(const void *)(c->clip.base + c->clip.hdr->root_key_offset) : NULL;
        for (int i = 0; i < 3; i++) place[i] = r ? r->pos[i] : 0.f;
        place[3] = r ? r->yaw : 0.f;
    }
    return st;
}
f32 osk_actors_clip_events(u32 ref, u64 key, f32 t0, f32 t1, OskAnimEventFn fn, void *user) {
    int st;
    const FurnClip *c = pair_clip(ref, key, &st);
    if (!c) return 0.f;
    if (t1 > t0) osk_anim_events(&c->clip, t0, t1 >= c->clip.duration ? c->clip.duration - t0 + 1e-3f : t1 - t0, 0, fn, user);
    return c->clip.duration;
}
void osk_actors_clip_forget(u64 key) {
    for (int i = 0; key && i < CLIP_FORGET; i++)
        if (!G.forget[i] || G.forget[i] == key) { G.forget[i] = key; return; }
}
static void clip_forget_step(void) { /* the animation jobs are not running */
    for (int f = 0; f < CLIP_FORGET; f++) {
        for (u32 si = 0; G.forget[f] && si < G.set_count; si++) {
            AnimSet *S = &G.sets[si];
            for (int k = 0; k < QIDLE_MAX; k++) {
                FurnClip *fc = &S->qidle[k];
                if (fc->key != G.forget[f]) continue;
                int used = fc->pend_state == FP_FLIGHT;
                for (u32 i = 0; i < G.cfg.max_actors && !used; i++) {
                    Actor *a = &G.actors[i];
                    if (!a->active || a->set != si) continue;
                    if (a->qi_slot == k && a->combat_dead && a->rag) a->qi_slot = -1; /* he lies as he fell */
                    used = a->qi_slot == k || a->tied_slot == k;
                }
                if (used) { if (fc->pend_state == FP_FLIGHT) fc->pend_drop = 1; continue; }
                free(fc->pend);
                if (fc->ok) {
                    if (!fc->shared) free(fc->mem);
                    free(fc->clip.remap);
                    track(-(ptrdiff_t)fc->bytes);
                }
                memset(fc, 0, sizeof *fc);
            }
        }
        G.forget[f] = 0;
    }
}

/* ---- followers */
#define FOL_MAX 8
static struct Fol {
    u32 ref;
    u8 state, prot, tele, place; /* OSK_FOLLOW_CMD_FOLLOW / _WAIT; protected; placed by a teleport (count) */
    u8 wait_ok;
    u8 doing_favor, favor_cmd, favor_done;
    u32 favor_target;
    f32 favor_pos[3];
    f32 wait[3];
    f32 pos[3], heading;         /* where a teleport put it / where it was last seen (non-scheduled followers) */
    u32 world, cell;
    /* Auto-equip scoring & carry-weight tracking */
    f32 carry_weight, carry_max;
    u32 eq_weapon;
    f32 eq_weapon_rating;
    u32 eq_armor[OSK_FOLLOWER_ARMOR_SLOTS];
    f32 eq_armor_rating[OSK_FOLLOWER_ARMOR_SLOTS];
} s_fol[FOL_MAX];
static u32 s_comp_slots[OSK_COMP_SLOT_COUNT];
static struct {
    u32 spouse_ref;
    f32 last_collect_day;
} s_marriage;
static struct Fol *fol_find(u32 ref, int create) {
    struct Fol *free_s = NULL;
    for (u32 i = 0; i < FOL_MAX; i++) {
        if (s_fol[i].ref == ref && ref) return &s_fol[i];
        if (!s_fol[i].ref && !free_s) free_s = &s_fol[i];
    }
    if (!create || !free_s || !ref) return NULL;
    memset(free_s, 0, sizeof *free_s);
    free_s->ref = ref;
    return free_s;
}
static void fol_release(Actor *a) { /* despawned: remembered where it was (the low state of a non-scheduled one) */
    struct Fol *f = fol_find(a->ref_id, 0);
    if (!f || !f->tele) return;
    if (G.loc.cell ? f->cell != G.loc.cell : f->cell || f->world != G.loc.world) return; /* gone ahead through a door with the player: there it is (a raised one stayed behind, #263) */
    if (a->q_place != f->place) return;
    memcpy(f->pos, a->pos, sizeof f->pos);
    f->heading = a->heading;
    f->world = G.loc.world, f->cell = G.loc.cell;
}
static void fol_to(const struct Fol *f) { /* a scheduled one: its low state is where it follows to (sim_update leaves followers alone) */
    const s16 si = G.ok ? sim_index(f->ref) : -1;
    if (si < 0) return;
    OskSimActor *sm = &G.sims[si];
    sm->loc.world = f->world, sm->loc.cell = f->cell;
    memcpy(sm->pos, f->pos, sizeof sm->pos);
    sm->heading = f->heading;
    sm->flags = 0;
    sm->travel_left = 0.f;
}
/* The place changed, and all who were loaded left their low state in the old one: those who came along are here (#263). */
static void fol_arrived(void) {
    for (u32 i = 0; i < FOL_MAX; i++)
        if (s_fol[i].ref && s_fol[i].tele && s_fol[i].state == OSK_FOLLOW_CMD_FOLLOW && !ref_dead(s_fol[i].ref) &&
            (G.loc.cell ? s_fol[i].cell == G.loc.cell : !s_fol[i].cell && s_fol[i].world == G.loc.world)) fol_to(&s_fol[i]);
}
static void fol_ref_state(u32 ref, OskActorRefState *st) {
    const struct Fol *f = fol_find(ref, 0);
    if (!f || !f->tele || f->state != OSK_FOLLOW_CMD_FOLLOW) return;
    const Actor *a = find_actor(ref);
    st->moved = 1;
    st->world = f->world, st->cell = f->cell;
    st->place = f->place;
    memcpy(st->pos, a && a->q_place == f->place ? a->pos : f->pos, sizeof st->pos); /* placed: where it walks now */
    st->heading = a && a->q_place == f->place ? a->heading : f->heading;
    if (st->enable == 1) st->enable = 0;
}
static int fol_follows(u32 ref) {
    const struct Fol *f = fol_find(ref, 0);
    return f && f->state == OSK_FOLLOW_CMD_FOLLOW;
}
int osk_actors_follower_cmd(u32 ref, u32 cmd) {
    if (cmd == OSK_FOLLOW_CMD_DISMISS) {
        struct Fol *f = fol_find(ref, 0);
        if (!f) return 1;
        const u8 prot = f->prot;
        Actor *a = find_actor(ref);
        if (a && a->fol_owned && a->q_dir) { osk_actors_set_directive(ref, NULL); a->fol_owned = 0; }
        memset(f, 0, sizeof *f);
        if (prot) { f->ref = ref; f->prot = 1; } /* a protected teammate stays protected */
        return 1;
    }
    if (cmd != OSK_FOLLOW_CMD_FOLLOW && cmd != OSK_FOLLOW_CMD_WAIT) return 0;
    struct Fol *f = fol_find(ref, 1);
    if (!f) return 0;
    f->state = (u8)cmd;
    if (cmd == OSK_FOLLOW_CMD_WAIT) { /* where it stands now (unknown when not loaded: where it is once it is) */
        f32 h;
        f->wait_ok = (u8)osk_actors_position(ref, f->wait, &h);
    }
    Actor *a = find_actor(ref);
    if (a) a->q_req[0] = a->q_req[1] = 1e30f; /* re-plan at once */
    return 1;
}
void osk_actors_follower_set_protected(u32 ref, int on) {
    struct Fol *f = fol_find(ref, on);
    if (f) f->prot = on ? 1 : 0;
    if (f && !on && !f->state) memset(f, 0, sizeof *f);
}
int osk_actors_is_protected(u32 ref) {
    const struct Fol *f = fol_find(ref, 0);
    return f && f->prot;
}
int osk_actors_follower_state(u32 ref) {
    const struct Fol *f = fol_find(ref, 0);
    return f ? f->state : 0;
}
u32 osk_actors_followers(u32 *refs, u32 cap) {
    u32 n = 0;
    for (u32 i = 0; i < FOL_MAX; i++)
        if (s_fol[i].ref && s_fol[i].state) { if (refs && n < cap) refs[n] = s_fol[i].ref; n++; }
    return n;
}
u32 osk_actors_followers_teleport(const f32 pos[3], f32 heading, u32 world, u32 cell) {
    if (!pos) return 0;
    u32 n = 0;
    for (u32 i = 0; i < FOL_MAX; i++) {
        struct Fol *f = &s_fol[i];
        if (!f->ref || f->state != OSK_FOLLOW_CMD_FOLLOW || ref_dead(f->ref)) continue;
        /* behind the player, side by side */
        const f32 back = 110.f + 40.f * (f32)(n / 2), side = (n & 1) ? 60.f : -60.f;
        const f32 sh = sinf(heading), ch = cosf(heading);
        f->pos[0] = pos[0] - sh * back + ch * side;
        f->pos[1] = pos[1] - ch * back - sh * side;
        f->pos[2] = pos[2];
        f->heading = heading;
        f->world = world, f->cell = world ? 0u : cell;
        f->tele = 1;
        f->place = (u8)(f->place + 1u);
        fol_to(f);
        n++;
    }
    return n;
}
/* Main thread, once per update: followers walk after the player / wait (an internal go-to directive, which a quest's
 * own directive replaces while it is set). */
static void followers_step(const f32 player[3]) {
    for (u32 i = 0; i < FOL_MAX; i++) {
        struct Fol *f = &s_fol[i];
        if (!f->ref || !f->state) continue;
        Actor *a = find_actor(f->ref);
        if (!a || a->combat_dead || a->km_on || (a->q_dir && !a->fol_owned) || a->combat_reach > 0.f) continue;
        OskActorDirective d;
        memset(&d, 0, sizeof d);
        d.kind = 1;
        if (f->state == OSK_FOLLOW_CMD_WAIT) {
            if (!f->wait_ok) { memcpy(f->wait, a->pos, sizeof f->wait); f->wait_ok = 1; }
            if (a->q_dir == 1 && a->fol_owned && a->q_still) continue; /* already waiting there */
            memcpy(d.goal, f->wait, sizeof d.goal);
            d.radius = 64.f;
            d.still = 1;
        } else {
            const f32 dx = player[0] - a->pos[0], dy = player[1] - a->pos[1], dd = sqrtf(dx * dx + dy * dy);
            memcpy(d.goal, player, sizeof d.goal);
            d.radius = 220.f;
            d.speed = dd > 900.f ? 2 : dd > 450.f ? 1 : 0; /* run / jog to catch up, walk alongside */
            if (a->q_dir == 1 && a->fol_owned && fabsf(a->q_goal[0] - player[0]) + fabsf(a->q_goal[1] - player[1]) < 96.f &&
                a->q_speed == d.speed)
                continue; /* the goal has not moved much */
        }
        osk_actors_set_directive(f->ref, &d);
        a->fol_owned = 1;
    }
}
static void cand_from_followers(const f32 cam[3], f32 r2, Cand *cand, u32 *nc) {
    for (u32 i = 0; i < FOL_MAX; i++) {
        const struct Fol *f = &s_fol[i];
        if (!f->ref || !f->tele || f->state != OSK_FOLLOW_CMD_FOLLOW || is_spawned(f->ref) || sim_index(f->ref) >= 0) continue;
        if (G.loc.cell ? f->cell != G.loc.cell : (f->cell || f->world != G.loc.world)) continue;
        const OskRecActorRef *r = achr_row(f->ref);
        if (!r || !(r->flags & OSK_ACTOR_F_HAS_LOOK) || ref_dead(f->ref)) continue;
        const f32 dx = f->pos[0] - cam[0], dy = f->pos[1] - cam[1], d2 = dx * dx + dy * dy;
        if (d2 <= r2) cand_add(cand, nc, f->ref, d2);
    }
}

/* ---- dragon perches (rooftops, word walls) registered by the app */
int osk_actors_dragon_add_perch(const f32 pos[3], f32 heading, u8 kind) {
    if (!pos) return 0;
    for (u32 i = 0; i < PERCH_MAX; i++) {
        if (s_perch[i].used) continue;
        memcpy(s_perch[i].pos, pos, sizeof s_perch[i].pos);
        s_perch[i].heading = heading;
        s_perch[i].kind = kind ? kind : 1;
        s_perch[i].used = 1;
        return 1;
    }
    return 0;
}
void osk_actors_dragon_clear_perches(void) { memset(s_perch, 0, sizeof s_perch); }

/* ---- lip sync from 16-phoneme viseme weights */
void osk_actors_set_lip_weights(u32 ref, const f32 *w, u32 n) {
    /* how far each phoneme opens the jaw (Aah BigAah BMP ChJSh DST Eee Eh FV I K N Oh OohQ R Th W) */
    static const f32 kOpen[OSK_LIP_PHONEMES] = {0.8f, 1.0f, 0.0f, 0.3f, 0.3f, 0.35f, 0.6f, 0.15f,
                                                0.45f, 0.4f, 0.25f, 0.7f, 0.45f, 0.35f, 0.25f, 0.35f};
    Actor *a = find_actor(ref);
    if (!a || !w) return;
    f32 open = 0.f, sum = 0.f;
    for (u32 k = 0; k < OSK_LIP_PHONEMES; k++) {
        const f32 x = (k < n && w[k] > 0.f) ? (w[k] > 1.f ? 1.f : w[k]) : 0.f;
        a->lip_target[k] = x;
        open += x * kOpen[k], sum += x;
    }
    a->lip_jaw = sum > 1.f ? open / sum : open; /* weights beyond 1 in total: their mix */
    a->lip_jaw = clampf(a->lip_jaw, 0.f, 1.f);
    a->lip_t = 0.2f;
}

/* ---- Follower Favor Mode, Auto-Equip, Carry-Weight, Marriage & Companion Slots ---- */
int osk_actors_follower_set_doing_favor(u32 ref, int on) {
    struct Fol *f = fol_find(ref, 0);
    if (!f || !f->state) return 0;
    f->doing_favor = (u8)(on ? 1 : 0);
    if (!on) { f->favor_cmd = OSK_FAVOR_NONE; f->favor_target = 0u; f->favor_done = 0; }
    return 1;
}
int osk_actors_follower_is_doing_favor(u32 ref) {
    const struct Fol *f = fol_find(ref, 0);
    return f && f->state && f->doing_favor;
}
int osk_actors_follower_order(u32 ref, OskFavorCommand cmd, u32 target_ref, const f32 target_pos[3]) {
    struct Fol *f = fol_find(ref, 0);
    if (!f || !f->state) return 0;
    f->favor_cmd = (u8)cmd;
    f->favor_target = target_ref;
    f->favor_done = 0;
    if (target_pos) memcpy(f->favor_pos, target_pos, 12);
    if (cmd == OSK_FAVOR_WAIT) {
        f->state = OSK_FOLLOW_CMD_WAIT;
        if (target_pos) { memcpy(f->wait, target_pos, 12); f->wait_ok = 1; }
        f->doing_favor = 0;
        f->favor_done = 1;
    } else if (cmd == OSK_FAVOR_FOLLOW) {
        f->state = OSK_FOLLOW_CMD_FOLLOW;
        f->doing_favor = 0;
        f->favor_done = 1;
    } else if (cmd == OSK_FAVOR_ATTACK && target_pos) {
        osk_actors_set_combat_target(ref, target_pos, 128.f);
        f->doing_favor = 0;
        f->favor_done = 1;
    } else if (cmd == OSK_FAVOR_PICKUP_ITEM || cmd == OSK_FAVOR_UNLOCK || cmd == OSK_FAVOR_USE_FURNITURE) {
        Actor *a = find_actor(ref);
        if (a && target_pos) {
            OskActorDirective d;
            memset(&d, 0, sizeof d);
            d.kind = 1;
            d.speed = 1;
            d.radius = 64.f;
            memcpy(d.goal, target_pos, 12);
            osk_actors_set_directive(ref, &d);
            a->fol_owned = 1;
        }
        f->doing_favor = 0;
        f->favor_done = 1;
    }
    return 1;
}
int osk_actors_follower_favor_state(u32 ref, OskFavorState *out) {
    const struct Fol *f = fol_find(ref, 0);
    if (!f || !out) return 0;
    memset(out, 0, sizeof *out);
    out->doing_favor = f->doing_favor;
    out->command = f->favor_cmd;
    out->completed = f->favor_done;
    out->target_ref = f->favor_target;
    memcpy(out->target_pos, f->favor_pos, 12);
    return 1;
}
void osk_actors_follower_set_carry_max(u32 ref, f32 max_weight) {
    struct Fol *f = fol_find(ref, 0);
    if (f && max_weight > 0.f) f->carry_max = max_weight;
}
f32 osk_actors_follower_carry_weight(u32 ref, f32 *out_max) {
    const struct Fol *f = fol_find(ref, 0);
    const f32 mx = (f && f->carry_max > 0.f) ? f->carry_max : OSK_FOLLOWER_DEFAULT_CARRY;
    if (out_max) *out_max = mx;
    return f ? f->carry_weight : 0.f;
}
int osk_actors_follower_give_item(u32 ref, const OskFollowerItem *item) {
    struct Fol *f = fol_find(ref, 0);
    if (!f || !f->state || !item || !item->form_id) return 0;
    const f32 mx = f->carry_max > 0.f ? f->carry_max : OSK_FOLLOWER_DEFAULT_CARRY;
    const f32 wt = item->weight > 0.f ? item->weight : 0.f;
    if (f->carry_weight + wt > mx + 1e-4f) return 0; /* overweight */
    f->carry_weight += wt;
    if (item->kind == OSK_FITEM_WEAPON || item->kind == OSK_FITEM_BOW) {
        if (item->rating > f->eq_weapon_rating) {
            f->eq_weapon = item->form_id;
            f->eq_weapon_rating = item->rating;
        }
    } else if (item->kind == OSK_FITEM_ARMOR || item->kind == OSK_FITEM_SHIELD) {
        const u32 slot = item->kind == OSK_FITEM_SHIELD ? 4u : (item->slot < OSK_FOLLOWER_ARMOR_SLOTS ? item->slot : 1u);
        if (item->rating > f->eq_armor_rating[slot]) {
            f->eq_armor[slot] = item->form_id;
            f->eq_armor_rating[slot] = item->rating;
        }
    }
    return 1;
}
int osk_actors_follower_remove_item(u32 ref, f32 weight, u32 form_id) {
    struct Fol *f = fol_find(ref, 0);
    if (!f || !f->state) return 0;
    if (weight > 0.f) {
        f->carry_weight -= weight;
        if (f->carry_weight < 0.f) f->carry_weight = 0.f;
    }
    if (form_id) {
        if (f->eq_weapon == form_id) { f->eq_weapon = 0u; f->eq_weapon_rating = 0.f; }
        for (u32 s = 0; s < OSK_FOLLOWER_ARMOR_SLOTS; s++)
            if (f->eq_armor[s] == form_id) { f->eq_armor[s] = 0u; f->eq_armor_rating[s] = 0.f; }
    }
    return 1;
}
u32 osk_actors_follower_equipped_weapon(u32 ref) {
    const struct Fol *f = fol_find(ref, 0);
    return f ? f->eq_weapon : 0u;
}
u32 osk_actors_follower_equipped_armor(u32 ref, u32 slot) {
    const struct Fol *f = fol_find(ref, 0);
    return (f && slot < OSK_FOLLOWER_ARMOR_SLOTS) ? f->eq_armor[slot] : 0u;
}
void osk_actors_marriage_set_spouse(u32 spouse_ref, f32 current_game_day) {
    s_marriage.spouse_ref = spouse_ref;
    s_marriage.last_collect_day = current_game_day >= 0.f ? current_game_day : 0.f;
    s_comp_slots[OSK_COMP_SPOUSE] = spouse_ref;
}
u32 osk_actors_marriage_spouse(void) { return s_marriage.spouse_ref; }
u32 osk_actors_marriage_accrued_gold(f32 current_game_day) {
    if (!s_marriage.spouse_ref || current_game_day <= s_marriage.last_collect_day) return 0u;
    const u32 full_days = (u32)floorf(current_game_day - s_marriage.last_collect_day);
    return full_days * OSK_MARRIAGE_DAILY_GOLD;
}
u32 osk_actors_marriage_collect_gold(f32 current_game_day) {
    const u32 gold = osk_actors_marriage_accrued_gold(current_game_day);
    if (gold > 0u) {
        const u32 full_days = gold / OSK_MARRIAGE_DAILY_GOLD;
        s_marriage.last_collect_day += (f32)full_days;
    }
    return gold;
}
void osk_actors_companion_set_slot(OskCompanionSlot slot, u32 ref_id) {
    if ((u32)slot < (u32)OSK_COMP_SLOT_COUNT) s_comp_slots[slot] = ref_id;
}
u32 osk_actors_companion_get_slot(OskCompanionSlot slot) {
    return (u32)slot < (u32)OSK_COMP_SLOT_COUNT ? s_comp_slots[slot] : 0u;
}

/* ---- 4-Tier Process Level Queries ---- */
int osk_actors_process_level(u32 ref_id) {
    if (!ref_id) return OSK_PROC_LVL_LOW;
    if (find_actor(ref_id)) return OSK_PROC_LVL_HIGH;
    const s16 si = G.ok ? sim_index(ref_id) : -1;
    if (si >= 0) return (int)G.sims[si].process_level;
    return OSK_PROC_LVL_LOW;
}
void osk_actors_process_level_counts(u32 counts[4]) {
    if (!counts) return;
    counts[0] = counts[1] = counts[2] = counts[3] = 0u;
    if (!G.ok) return;
    for (u32 i = 0; i < G.cfg.max_actors; i++) if (G.actors[i].active) counts[0]++;
    for (u32 i = 0; i < G.sim_count; i++) {
        if (G.sims[i].slot) continue;
        u8 lvl = G.sims[i].process_level;
        if (lvl == 0u || lvl > 3u) lvl = OSK_PROC_LVL_LOW;
        counts[lvl]++;
    }
}

/* ---- hkb Behavior Graph Variables & WaitForAnimationEvent Dispatch ---- */
#define HKB_VAR_SLOTS 128u
#define HKB_WAIT_SLOTS 64u
enum { HKB_T_BOOL = 1, HKB_T_INT = 2, HKB_T_FLOAT = 3 };
typedef struct HkbVarEntry {
    u32 ref;
    u32 name_hash;
    u8 type;
    u8 used;
    u8 pad[2];
    union { int b; s32 i; f32 f; } v;
} HkbVarEntry;
typedef struct HkbEventWait {
    u32 handle;
    u32 ref;
    u32 event_hash;
    OskActorBehaviorEvFn fn;
    void *user;
    u8 used;
    u8 pad[3];
} HkbEventWait;
static HkbVarEntry s_hkb_vars[HKB_VAR_SLOTS];
static HkbEventWait s_hkb_waits[HKB_WAIT_SLOTS];
static u32 s_hkb_wait_gen;

static u32 hkb_hash(const char *s) {
    u32 h = 2166136261u;
    if (!s) return 0u;
    for (; *s; s++) {
        u8 c = (u8)*s;
        if (c >= 'A' && c <= 'Z') c = (u8)(c + ('a' - 'A'));
        h = (h ^ c) * 16777619u;
    }
    return h ? h : 1u;
}
static HkbVarEntry *hkb_var_slot(u32 ref, u32 nh, int create) {
    HkbVarEntry *free_s = NULL;
    for (u32 i = 0; i < HKB_VAR_SLOTS; i++) {
        if (s_hkb_vars[i].used && s_hkb_vars[i].ref == ref && s_hkb_vars[i].name_hash == nh) return &s_hkb_vars[i];
        if (!s_hkb_vars[i].used && !free_s) free_s = &s_hkb_vars[i];
    }
    if (!create || !free_s || !ref || !nh) return NULL;
    memset(free_s, 0, sizeof *free_s);
    free_s->used = 1;
    free_s->ref = ref;
    free_s->name_hash = nh;
    return free_s;
}
void osk_actors_set_anim_var_bool(u32 ref, const char *name, int val) {
    HkbVarEntry *e = hkb_var_slot(ref, hkb_hash(name), 1);
    if (e) { e->type = HKB_T_BOOL; e->v.b = val ? 1 : 0; }
}
void osk_actors_set_anim_var_int(u32 ref, const char *name, s32 val) {
    HkbVarEntry *e = hkb_var_slot(ref, hkb_hash(name), 1);
    if (e) { e->type = HKB_T_INT; e->v.i = val; }
}
void osk_actors_set_anim_var_float(u32 ref, const char *name, f32 val) {
    HkbVarEntry *e = hkb_var_slot(ref, hkb_hash(name), 1);
    if (e) { e->type = HKB_T_FLOAT; e->v.f = val; }
}
int osk_actors_get_anim_var_bool(u32 ref, const char *name) {
    if (!ref || !name) return 0;
    const u32 nh = hkb_hash(name);
    const HkbVarEntry *e = hkb_var_slot(ref, nh, 0);
    if (e) return e->type == HKB_T_BOOL ? e->v.b : e->type == HKB_T_INT ? (e->v.i != 0) : (e->v.f != 0.f);
    /* Built-in live behavior graph variables synced directly from loaded Actor state (0 extra memory/cost!). */
    const Actor *a = find_actor(ref);
    if (!a) return 0;
    if (nh == hkb_hash("bIsBlocking")) return a->blocking ? 1 : 0;
    if (nh == hkb_hash("IsAttacking")) return a->combat == 3 && !a->warn_clip ? 1 : 0;
    if (nh == hkb_hash("IsStaggering")) return a->combat == 1 ? 1 : 0;
    if (nh == hkb_hash("bAllowRotation")) return (!a->km_on && !a->combat_dead && !a->bl_on) ? 1 : 0;
    if (nh == hkb_hash("bIsSynced")) return a->km_on ? 1 : 0;
    if (nh == hkb_hash("bEnableHavokHit")) return (!a->combat_dead && !a->km_on) ? 1 : 0;
    if (nh == hkb_hash("bMotionDriven")) return a->speed > 1.f ? 1 : 0;
    return 0;
}
s32 osk_actors_get_anim_var_int(u32 ref, const char *name) {
    if (!ref || !name) return 0;
    const u32 nh = hkb_hash(name);
    const HkbVarEntry *e = hkb_var_slot(ref, nh, 0);
    if (e) return e->type == HKB_T_INT ? e->v.i : e->type == HKB_T_BOOL ? (s32)e->v.b : (s32)e->v.f;
    const Actor *a = find_actor(ref);
    if (!a) return 0;
    if (nh == hkb_hash("iRightHandType")) {
        if (!a->arm_out) return 0;
        if (a->arm_kind == AK_1H) return 1;
        if (a->arm_kind == AK_2H) return 5;
        if (a->arm_kind == AK_BOW) return 7;
        if (a->arm_kind == AK_XBOW) return 12; /* (9 is a staff there; the graph's number for a crossbow) */
        return 0;
    }
    if (nh == hkb_hash("iLeftHandType")) return a->shield && (!a->shield_att || a->shield_up) ? 10 : a->torch_out ? 11 : 0;
    if (nh == hkb_hash("iState")) return (s32)a->mode;
    return 0;
}
f32 osk_actors_get_anim_var_float(u32 ref, const char *name) {
    if (!ref || !name) return 0.f;
    const u32 nh = hkb_hash(name);
    const HkbVarEntry *e = hkb_var_slot(ref, nh, 0);
    if (e) return e->type == HKB_T_FLOAT ? e->v.f : e->type == HKB_T_INT ? (f32)e->v.i : (f32)e->v.b;
    const Actor *a = find_actor(ref);
    if (!a) return 0.f;
    if (nh == hkb_hash("Speed") || nh == hkb_hash("fSpeedSampled")) return a->speed;
    if (nh == hkb_hash("Direction")) return a->heading;
    if (nh == hkb_hash("TurnDelta")) return a->turn_v;
    return 0.f;
}
u32 osk_actors_register_anim_event_wait(u32 ref, const char *event_name, OskActorBehaviorEvFn fn, void *user) {
    if (!ref || !event_name || !fn) return 0u;
    for (u32 i = 0; i < HKB_WAIT_SLOTS; i++) {
        if (s_hkb_waits[i].used) continue;
        s_hkb_waits[i].used = 1;
        s_hkb_waits[i].handle = (++s_hkb_wait_gen << 8) | (i + 1u);
        s_hkb_waits[i].ref = ref;
        s_hkb_waits[i].event_hash = hkb_hash(event_name);
        s_hkb_waits[i].fn = fn;
        s_hkb_waits[i].user = user;
        return s_hkb_waits[i].handle;
    }
    return 0u;
}
void osk_actors_unregister_anim_event_wait(u32 handle) {
    if (!handle) return;
    for (u32 i = 0; i < HKB_WAIT_SLOTS; i++) {
        if (s_hkb_waits[i].used && s_hkb_waits[i].handle == handle) { s_hkb_waits[i].used = 0; return; }
    }
}
void osk_actors_dispatch_anim_event(u32 ref, const char *event_name) {
    if (!ref || !event_name || !event_name[0]) return;
    const u32 eh = hkb_hash(event_name);
    for (u32 i = 0; i < HKB_WAIT_SLOTS; i++) {
        if (s_hkb_waits[i].used && s_hkb_waits[i].ref == ref && s_hkb_waits[i].event_hash == eh) {
            OskActorBehaviorEvFn fn = s_hkb_waits[i].fn;
            void *u = s_hkb_waits[i].user;
            if (fn) fn(u, ref, event_name);
        }
    }
}

/* ---- 16-Phoneme Viseme + TRDT Emotion + Procedural Blink + Speech Head-Gesture Driver ---- */
void osk_actors_facial_step(OskFacialPose *pose, const f32 *target_visemes, u32 n_visemes,
                            OskFacialEmotion emo, f32 emo_strength, f32 *blink_timer, f32 *gesture_phase,
                            int dead_or_asleep, f32 dt) {
    static const f32 kOpen[OSK_LIP_PHONEMES] = {0.8f, 1.0f, 0.0f, 0.3f, 0.3f, 0.35f, 0.6f, 0.15f,
                                                0.45f, 0.4f, 0.25f, 0.7f, 0.45f, 0.35f, 0.25f, 0.35f};
    if (!pose) return;
    if (!(dt > 0.f) || !isfinite(dt)) dt = 0.f;
    const f32 up = 1.f - expf(-dt / 0.03f), down = 1.f - expf(-dt / 0.08f);
    f32 jaw = 0.f, sum = 0.f;
    for (u32 k = 0; k < OSK_LIP_PHONEMES; k++) {
        const f32 tgt = (!dead_or_asleep && target_visemes && k < n_visemes && target_visemes[k] > 0.f)
                            ? clampf(target_visemes[k], 0.f, 1.f)
                            : 0.f;
        pose->viseme[k] += (tgt - pose->viseme[k]) * (tgt > pose->viseme[k] ? up : down);
        if (pose->viseme[k] < 0.002f) pose->viseme[k] = 0.f;
        jaw += pose->viseme[k] * kOpen[k];
        sum += pose->viseme[k];
    }
    pose->jaw_open = clampf(sum > 1.f ? jaw / sum : jaw, 0.f, 1.f);
    /* Oh(11), OohQ(12), W(15) drive lip rounding; Eee(5), Eh(6), I(8) drive lip spread */
    pose->lip_round = clampf(pose->viseme[11] * 0.7f + pose->viseme[12] * 1.0f + pose->viseme[15] * 0.9f, 0.f, 1.f);
    pose->lip_wide  = clampf(pose->viseme[5]  * 1.0f + pose->viseme[6]  * 0.6f + pose->viseme[8]  * 0.8f, 0.f, 1.f);

    /* TRDT Emotion / Mood blend */
    const f32 es = dead_or_asleep ? 0.f : clampf(emo_strength, 0.f, 1.f);
    const f32 erate = 1.f - expf(-dt * 5.f);
    pose->emotion = (u8)emo;
    pose->emotion_strength += (es - pose->emotion_strength) * erate;
    f32 t_br = 0.f, t_bf = 0.f, t_sm = 0.f, t_fr = 0.f;
    switch (emo) {
    case OSK_EMO_ANGER:    t_bf = 1.0f; t_fr = 0.7f; break;
    case OSK_EMO_DISGUST:  t_bf = 0.6f; t_fr = 0.9f; break;
    case OSK_EMO_FEAR:     t_br = 0.9f; t_fr = 0.5f; break;
    case OSK_EMO_SAD:      t_br = 0.4f; t_fr = 0.8f; break;
    case OSK_EMO_HAPPY:    t_br = 0.2f; t_sm = 1.0f; break;
    case OSK_EMO_SURPRISE: t_br = 1.0f; break;
    case OSK_EMO_PENSIVE:  t_bf = 0.35f; break;
    default: break;
    }
    pose->brow_raise  += (t_br * es - pose->brow_raise)  * erate;
    pose->brow_furrow += (t_bf * es - pose->brow_furrow) * erate;
    pose->smile       += (t_sm * es - pose->smile)       * erate;
    pose->frown       += (t_fr * es - pose->frown)       * erate;

    /* Procedural eye-blink (~140 ms blink every ~3.8 s; closed when dead/sleeping) */
    if (dead_or_asleep) {
        pose->blink = 1.f;
    } else if (blink_timer) {
        *blink_timer -= dt;
        if (*blink_timer <= 0.f) *blink_timer = 3.8f;
        /* Blink occupies the first 0.14 s of each cycle (sin pulse 0 -> 1 -> 0) */
        const f32 phase = 3.8f - *blink_timer;
        pose->blink = (phase >= 0.f && phase < 0.14f) ? sinf((phase / 0.14f) * 3.14159265f) : 0.f;
    }

    /* Speech head-gesture exaggeration (nod & subtle tilt scaled by vocal energy + emotion intensity) */
    if (!dead_or_asleep && (pose->jaw_open > 0.05f || pose->emotion_strength > 0.1f)) {
        if (gesture_phase) *gesture_phase += dt * (4.5f + 2.5f * pose->emotion_strength);
        const f32 ph = gesture_phase ? *gesture_phase : 0.f;
        const f32 amp = (0.04f + 0.08f * pose->jaw_open) * (1.f + 0.6f * pose->emotion_strength);
        pose->head_nod  += (sinf(ph) * amp - pose->head_nod) * erate;
        pose->head_tilt += (cosf(ph * 0.63f) * amp * 0.5f - pose->head_tilt) * erate;
    } else {
        pose->head_nod  *= (1.f - erate);
        pose->head_tilt *= (1.f - erate);
    }
}
void osk_actors_set_emotion(u32 ref, OskFacialEmotion emo, f32 strength, f32 duration) {
    Actor *a = find_actor(ref);
    if (!a) return;
    a->emo_kind = (u8)emo;
    a->emo_strength = clampf(strength, 0.f, 1.f);
    a->emo_t = duration > 0.f ? duration : 4.0f;
}
int osk_actors_get_facial_pose(u32 ref, OskFacialPose *out) {
    const Actor *a = find_actor(ref);
    if (!a || !out) return 0;
    *out = a->facial;
    return 1;
}

/* ---- HandIK & LookIK Public API ---- */
void osk_actors_set_hand_ik(u32 ref, int hand, const f32 world_target[3], f32 weight) {
    Actor *a = find_actor(ref);
    if (!a || (hand != 0 && hand != 1)) return;
    if (!world_target || weight <= 0.f) {
        a->hand_ik_on[hand] = 0;
        a->hand_ik_w[hand] = 0.f;
        return;
    }
    a->hand_ik_on[hand] = 1;
    memcpy(a->hand_ik_pos[hand], world_target, 12);
    a->hand_ik_w[hand] = clampf(weight, 0.f, 1.f);
}
int osk_actors_get_look_ik(u32 ref, OskLookIkPose *out) {
    const Actor *a = find_actor(ref);
    if (!a || !out) return 0;
    memset(out, 0, sizeof *out);
    const f32 y = a->look_cur * a->look_w;
    const f32 p = a->look_pcur * a->look_w + a->facial.head_nod;
    /* Spine 15%, Neck 30%, Head 40%, Eye gaze 15% */
    out->spine_yaw = y * 0.15f; out->spine_pitch = p * 0.15f;
    out->neck_yaw  = y * 0.30f; out->neck_pitch  = p * 0.30f;
    out->head_yaw  = y * 0.40f; out->head_pitch  = p * 0.40f;
    out->eye_yaw   = y * 0.15f; out->eye_pitch   = p * 0.15f;
    out->weight    = a->look_w;
    return 1;
}

/* ---- Powered Ragdoll Hooks (bEnableHavokHit flinch + living knockdown & get-up) ---- */
int osk_actors_hit_flinch(u32 ref, const f32 impulse[3], f32 duration) {
    Actor *a = find_actor(ref);
    if (!a || !impulse || a->combat_dead || a->rag || a->km_on) return 0;
    if (!osk_actors_get_anim_var_bool(ref, "bEnableHavokHit")) return 0;
    const AnimSet *S = &G.sets[a->set];
    const s16 bone = S->chest_bone >= 0 ? S->chest_bone : S->head_bone;
    if (bone < 0) return 0;
    osk_ragdoll_flinch_trigger(&a->flinch, bone, impulse, duration);
    return 1;
}
#define THROWN_LIES_S 1.0f /* MEASURED in the original: on his way up 3.5 s after Unrelenting Force */
int osk_actors_knockdown(u32 ref, const f32 impulse[3], f32 getup_delay) {
    Actor *a = find_actor(ref);
    if (!a || a->combat_dead || a->rag || !G.rag_data) return 0;
    if (impulse) {
        memcpy(a->blow, impulse, 12);
        a->blow_at[0] = a->pos[0]; a->blow_at[1] = a->pos[1]; a->blow_at[2] = a->pos[2] + 80.f * a->scale;
        a->blow_t = G.clock;
    }
    if (!rag_begin_ex(a, 0)) return 0;
    a->knocked_down = 1;
    a->kd_hold = 0.f;
    a->kd_delay = getup_delay > 0.f ? getup_delay : 1.0f;
    osk_actors_dispatch_anim_event(ref, "RagdollStart");
    return 1;
}
int osk_actors_throw(u32 ref, const f32 from[3], f32 force) {
    Actor *a = find_actor(ref);
    if (!a || a->km_on || G.sets[a->set].set_flags & OSK_ASET_DRAGON || (a->q_dir >= 2 && !steps_in(a))) return 0;
    if (!a->rag && !osk_actors_knockdown(ref, NULL, THROWN_LIES_S)) return 0;
    if (a->rag != RAG_FALLS && a->combat_dead) return 1; /* (one long dead stays) */
    if (a->knocked_down) a->rag = RAG_FALLS, a->kd_delay = fmaxf(a->kd_delay, THROWN_LIES_S);
    osk_ragdoll_push_from(&G.rags[a->rag_slot - 1], from, force * 69.99125f);
    return 1;
}
int osk_actors_paralyze(u32 ref, f32 seconds) {
    Actor *a = find_actor(ref);
    if (!a || a->combat_dead) return 0;
    if (!a->knocked_down) {
        if (seconds <= 0.f || a->km_on || (a->q_dir >= 2 && !steps_in(a)) || G.sets[a->set].set_flags & OSK_ASET_DRAGON ||
            !osk_actors_knockdown(ref, NULL, 0.01f))
            return 0;
    }
    a->kd_hold = seconds;
    return 1;
}
int osk_actors_is_getting_up(u32 ref) {
    const Actor *a = find_actor(ref);
    return a && (a->getup.active || a->knocked_down || a->up_clip);
}

/* ------------------------------------------------------------------ A1: queries, dialogue presence, armour, persistence */
static f32 clampf(f32 v, f32 lo, f32 hi) { return v < lo ? lo : v > hi ? hi : v; }

static int (*s_dead_fn)(u32);
static int ref_dead(u32 ref) {
    if (!ref) return 0;
    if (dead_known(ref)) return 1;
    if (s_dead_fn && s_dead_fn(ref)) return 1;
    const OskRecActorRef *r = achr_row(ref);
    return r && (r->flags & OSK_ACTOR_F_STARTS_DEAD) != 0;
}
void osk_actors_set_dead_fn(int (*fn)(u32)) { s_dead_fn = fn; }

int osk_actors_is_dead(u32 ref) { return ref_dead(ref); }
u32 osk_actors_dead_made(const f32 pos[3], f32 range, u32 *out, u32 cap) {
    u32 n = 0;
    for (u32 i = 0; i < DEAD_MAX && n < cap; i++) {
        const u32 ref = G.dead_refs[i];
        if (ref >> 24 != 0xFFu) continue;
        const Actor *a = find_actor(ref);
        const f32 *at = a ? a->pos : NULL;
        for (u32 k = 0; k < REMEMBER && !at; k++) if (G.remember[k].ref == ref) at = G.remember[k].pos;
        if (!at) continue;
        const f32 dx = at[0] - pos[0], dy = at[1] - pos[1];
        if (dx * dx + dy * dy <= range * range) out[n++] = ref;
    }
    return n;
}

/* Capsule of a loaded actor in world units: radius, height (defaults before the first pose). */
static void actor_capsule(const Actor *a, f32 *rad, f32 *height) {
    const AnimSet *S = &G.sets[a->set];
    if (S->desc && !(S->set_flags & (OSK_ASET_HUMAN | OSK_ASET_DRAGON))) { /* creatures: their skeleton's own bounds (the pose's
                                                           widest bone made every big one 70 wide, every low one 128 tall) */
        OskCapsule c;
        osk_body_capsule(body_of(a), a->scale, &c);
        *rad = c.radius, *height = c.height;
        return;
    }
    f32 r = a->cap_rad > 0.f ? a->cap_rad * a->scale : 30.f * a->scale;
    f32 h = a->cap_top > 30.f ? a->cap_top * a->scale + 8.f : 128.f * a->scale;
    if (r < 18.f) r = 18.f;
    f32 rmax = (G.sets[a->set].set_flags & OSK_ASET_DRAGON) ? 260.f : 70.f; /* T-CHARS4: a dragon's body is ~1000 long */
    if (r > rmax) r = rmax;
    if (h < 2.f * r) h = 2.f * r;
    *rad = r;
    *height = h;
}

#define PICK_LYING_MORE 6.f /* [ASSUMED] clothes and fur round the limbs' own shapes */
u32 osk_actors_pick(const f32 o[3], const f32 dir[3], f32 range, u32 flags, OskActorPick *out) {
    if (out) memset(out, 0, sizeof *out);
    if (!G.ok || range <= 0.f) return 0;
    f32 dl = sqrtf(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
    if (dl < 1e-6f) return 0;
    f32 d[3] = {dir[0] / dl, dir[1] / dl, dir[2] / dl};
    f32 hl = sqrtf(d[0] * d[0] + d[1] * d[1]);
    const Actor *best = NULL;
    f32 best_t = 1e30f;
    int best_ray = 0;
    for (u32 i = 0; i < G.cfg.max_actors; i++) {
        const Actor *a = &G.actors[i];
        if (!a->active || is_beast(a) || (a->combat_dead && !(flags & OSK_ACTOR_PICK_DEAD))) continue;
        if ((a->combat_dead || a->knocked_down) && a->model_valid) {
            const f32 on = lying_met(a, o, d, range, PICK_LYING_MORE);
            if (on >= 0.f && (!best || !best_ray || on < best_t)) best = a, best_t = on, best_ray = 1;
            continue;
        }
        f32 rad, h;
        actor_capsule(a, &rad, &h);
        /* ray vs vertical capsule: closest approach of the ray to the axis segment, sampled at the axis z range */
        f32 rel[3] = {a->pos[0] - o[0], a->pos[1] - o[1], 0.f};
        int hit = 0, ray_hit = 0;
        f32 t = 0.f;
        if (hl > 1e-4f) { /* horizontal closest approach to the axis */
            f32 tx = (rel[0] * d[0] + rel[1] * d[1]) / (hl * hl);
            f32 cx = o[0] + d[0] * tx - a->pos[0], cy = o[1] + d[1] * tx - a->pos[1];
            f32 z = o[2] + d[2] * tx;
            if (tx > 0.f && cx * cx + cy * cy <= rad * rad && z >= a->pos[2] - rad && z <= a->pos[2] + h + rad) {
                f32 back = sqrtf(rad * rad - (cx * cx + cy * cy)) / hl; /* entry point */
                t = tx - back > 0.f ? tx - back : tx;
                hit = ray_hit = t <= range;
            }
        } else { /* straight up/down: inside the circle */
            if (rel[0] * rel[0] + rel[1] * rel[1] <= rad * rad) {
                f32 zt = d[2] > 0.f ? a->pos[2] - o[2] : o[2] - (a->pos[2] + h);
                t = zt > 0.f ? zt : 0.f;
                hit = ray_hit = t <= range;
            }
        }
        if (!hit && (flags & OSK_ACTOR_PICK_CONE) && hl > 1e-4f) {
            f32 len = sqrtf(rel[0] * rel[0] + rel[1] * rel[1]);
            if (len >= 1.f && len <= range && fabsf(a->pos[2] - o[2]) < 256.f &&
                (rel[0] * d[0] + rel[1] * d[1]) / (len * hl) >= 0.906f) { /* cos 25 degrees */
                hit = 1;
                t = len;
            }
        }
        if (!hit) continue;
        /* a direct ray hit beats cone matches; then the nearest */
        int ray = ray_hit;
        if (best && (ray < best_ray || (ray == best_ray && t >= best_t))) continue;
        best = a, best_t = t, best_ray = ray;
    }
    if (!best) return 0;
    if (out) {
        out->ref_id = best->ref_id;
        out->npc_id = best->npc_id;
        out->dist = best_t;
        out->bare = (best->combat_dead || best->knocked_down) && best->model_valid ? lying_met(best, o, d, range, 0.f) : best_t;
        memcpy(out->pos, best->pos, sizeof out->pos);
        out->heading = best->heading;
    }
    return best->ref_id;
}

static void actor_body(const Actor *a, OskActorState *o) {
    const OskBodyShape *b = body_of(a);
    o->body_class = b->cls;
    o->body_radius = b->radius * a->scale, o->body_height = b->height * a->scale;
    o->body_solid = b->solid, o->body_scale = a->scale;
    o->body_half_len = fight_half_len(a, o->body_radius, b->half_len * a->scale);
}
static void fill_loaded_actor_state(const Actor *a, u32 ref, OskActorState *o) {
    memset(o, 0, sizeof *o);
    o->ref_id = ref;
    o->npc_id = a->npc_id;
    memcpy(o->pos, a->pos, sizeof o->pos);
    o->heading = a->heading;
    o->scale = a->scale;
    if (a->model_valid) actor_capsule(a, &o->cap_radius, &o->cap_height);
    actor_body(a, o);
    o->world = G.loc.world;
    o->cell = G.loc.cell;
    o->loaded = 1;
    if (!a->born) { /* (his record: looked up once) */
        const OskRecActorRef *r = achr_row(ref);
        ((Actor *)a)->born = r && (r->flags & OSK_ACTOR_F_STARTS_DEAD) ? 2 : 1;
    }
    o->dead = (u8)(a->combat_dead || a->born == 2 || (ref && (dead_known(ref) || (s_dead_fn && s_dead_fn(ref)))));
    o->combat = a->combat;
    o->talking = a->talking;
    o->visible = a->visible != 0;
    if (a->furn_state >= FS_ENTER) {
        const u32 bed = furn_kinds_for(OSK_PROC_SLEEP), seat = furn_kinds_for(OSK_PROC_SIT) | furn_kinds_for(OSK_PROC_EAT);
        o->rests = (u8)((bed >> a->furn_kind & 1) ? 2 : (seat >> a->furn_kind & 1) ? 1 : 0);
        if (o->rests && a->furn_state == FS_EXIT) o->rests = (u8)(o->rests + 2);
    }
    o->at_furniture = a->furn_state != FS_NONE;
    o->moving = a->walk_w > 0.3f;
    o->sneaking = a->sneak_w > 0.5f, o->swimming = a->swimming, o->kneels = a->bl_on || a->bl_st != BS_NONE;
    o->dragon = (G.sets[a->set].set_flags & OSK_ASET_DRAGON) ? (u8)(a->dstate ? a->dstate : 255) : 0;
    o->flies = o->dragon && ((a->q_dir == 1 && a->q_fly && !a->perched) || (a->dstate >= DS_PATROL && a->dstate < DS_GROUND) || a->dstate == DS_PERCH_FLY);
}

int osk_actors_get_loaded(u32 ref, OskActorState *o) {
    const Actor *a = ref ? find_actor(ref) : NULL;
    if (!a) return 0;
    fill_loaded_actor_state(a, ref, o);
    return 1;
}

int osk_actors_let_go(u32 ref, const f32 pos[3], u32 world, u32 cell) {
    const s16 i = G.ok && ref ? sim_index(ref) : -1;
    if (i < 0) return 0;
    OskSimActor *sm = &G.sims[i];
    OskSchedLoc to;
    f32 at[3];
    const int e = (sm->flags & OSK_SIM_F_DEAD) ? -1 : osk_sched_pick_ref(&G.sched, sm->row, G.hour, G.dow, sched_allow(), ref);
    if (e < 0 || !osk_sched_entry_dest(&G.sched, sm->row, (u32)e, ref, &to, at)) return 0;
    Actor *a = find_actor(ref);
    if (a) { a->q_moved = 0; return 1; } /* it walks off from where it stands */
    memcpy(sm->pos, pos, sizeof sm->pos);
    sm->loc.world = cell ? 0u : world, sm->loc.cell = cell;
    sm->flags &= (u8)~(OSK_SIM_F_QMOVED | OSK_SIM_F_STOOD | OSK_SIM_F_TRAVEL | OSK_SIM_F_DEFERRED);
    sm->flags |= OSK_SIM_F_DOOR; /* (on his way from there) */
    sm->travel_left = 0.f;
    if (sm->last_hour >= 0.f) sm->last_hour = G.hour;
    return 1;
}
int osk_actors_get(u32 ref, OskActorState *o) {
    if (!ref) { memset(o, 0, sizeof *o); return 0; }
    const Actor *a = find_actor(ref);
    if (a) {
        fill_loaded_actor_state(a, ref, o);
        return 1;
    }
    memset(o, 0, sizeof *o);
    o->ref_id = ref;
    if (!G.ok) return 0;
    s16 i = sim_index(ref);
    if (i < 0) return 0;
    o->dead = (u8)ref_dead(ref);
    const OskSimActor *sm = &G.sims[i];
    const OskRecActorRef *r = achr_row(ref);
    o->npc_id = r ? r->npc : 0;
    memcpy(o->pos, sm->pos, sizeof o->pos);
    o->heading = sm->heading;
    o->scale = r ? r->scale : 1.f;
    o->world = sm->loc.world;
    o->cell = sm->loc.cell;
    return 1;
}

u32 osk_actors_ragdoll_balls(OskActorRagBall *out, u32 cap) {
    u32 n = 0;
    if (!G.ok || !G.rags) return 0;
    for (u32 i = 0; i < G.cfg.max_actors && n < cap; i++) {
        if (!G.actor_refs[i]) continue;
        const Actor *a = &G.actors[i];
        if (a->rag != RAG_FALLS || !a->rag_slot) continue;
        const OskRagdoll *r = &G.rags[a->rag_slot - 1];
        for (u32 k = 0; k < r->n && n < cap; k++) {
            const OskRagBody *b = &r->b[k];
            if (b->half < 6.f) continue; /* (fingers, toes: the limbs and trunk do the knocking) */
            OskActorRagBall *o = &out[n++];
            memcpy(o->c, b->x, sizeof o->c), memcpy(o->v, b->v, sizeof o->v);
            o->r = b->half;
        }
    }
    return n;
}

u32 osk_actors_list(OskActorState *out, u32 cap) {
    u32 n = 0;
    if (!G.ok) return 0;
    for (u32 i = 0; i < G.cfg.max_actors && n < cap; i++)
        if (G.actor_refs[i] && !is_beast(&G.actors[i])) fill_loaded_actor_state(&G.actors[i], G.actors[i].ref_id, &out[n++]);
    return n;
}

int osk_actors_position(u32 ref, f32 pos[3], f32 *heading) {
    OskActorState s;
    if (!osk_actors_get(ref, &s)) return 0;
    memcpy(pos, s.pos, sizeof s.pos);
    if (heading) *heading = s.heading;
    return 1;
}

int osk_actors_head(u32 ref, f32 pos[3]) {
    const Actor *a = ref ? find_actor(ref) : NULL;
    if (!a) return 0;
    head_pos(a, pos);
    return 1;
}

static void talk_stop(Actor *a) {
    if (!a || !a->talking) return;
    a->talking = 0;
    /* resume: the walk continues on its path (the actor did not move), wanderers pick a new spot, schedule now */
    u8 m = a->talk_mode;
    if (m == MODE_TURN) m = a->after_turn ? a->after_turn : MODE_WALK;
    if (m == MODE_FACE) m = MODE_IDLE;
    a->mode = m;
    if (m == MODE_IDLE) a->timer = 1.f + 2.f * rng_f(&a->rng);
    a->sched_t = 0.f;
    a->blocked_t = a->hidden_t = 0.f;
}

void osk_actors_set_speech(const u32 *refs, const f32 *levels, u32 n, f32 dt) {
    const f32 up = 1.f - expf(-dt / 0.03f), down = 1.f - expf(-dt / 0.08f);
    for (u32 i = 0; i < G.cfg.max_actors; i++) {
        if (!G.actor_refs[i]) continue;
        Actor *a = &G.actors[i];
        f32 t = 0.f;
        for (u32 k = 0; k < n; k++)
            if (refs[k] == a->ref_id) t = levels[k] > 0.03f ? (levels[k] - 0.03f) * (1.f / 0.35f) : 0.f;
        if (t > 1.f) t = 1.f;
        if (a->lip_t > 0.f && a->lip_jaw > t) t = a->lip_jaw; /* .lip phonemes (osk_actors_set_lip_weights) */
        if (a->combat_dead) t = 0.f;
        a->jaw += (t - a->jaw) * (t > a->jaw ? up : down);
        if (a->jaw < 0.002f) a->jaw = 0.f;
    }
}

void osk_actors_set_talking(u32 ref, const f32 listener[3]) {
    if (!listener) ref = 0;
    if (ref != G.talk_ref) {
        talk_stop(find_actor(G.talk_ref));
        G.talk_ref = 0;
    }
    if (!ref) { G.stats.talking = 0; return; }
    memcpy(G.talk_listener, listener, sizeof G.talk_listener);
    G.talk_ref = ref;
    G.stats.talking = ref;
    Actor *a = find_actor(ref);
    if (a && !a->talking && !a->combat_dead) {
        a->talking = 1;
        a->talk_mode = a->mode;
    }
}

u32 osk_actors_talking(void) { return G.talk_ref; }

/* Off the cart: he goes on from where the way down ended, not from where the cart is. */
static void cart_left(Actor *a) {
    f32 m[12], len, r[9];
    if (!cart_exit(a->q_idle) || !osk_actors_idle_bone_at(a->q_idle, "NPC Pelvis [Pelv]", 60.f, m, &len)) return;
    osk_refr_rot3(a->q_anchor_rot, r);
    a->pos[0] = a->q_anchor[0] + r[0] * m[3] + r[1] * m[7] + r[2] * m[11];
    a->pos[1] = a->q_anchor[1] + r[3] * m[3] + r[4] * m[7] + r[5] * m[11];
    int gok = 0;
    f32 gz = ground_any(G.col, a->pos[0], a->pos[1], a->q_anchor[2] + 64.f, &gok);
    if (gok) a->pos[2] = gz;
    if (osk_actors_idle_bone_at(a->q_idle, "NPC Root [Root]", 60.f, m, &len))
        a->heading = wrap_pi(atan2f(r[0] * m[1] + r[1] * m[5], r[3] * m[1] + r[4] * m[5]));
    /* Clear cart-relative pose bounds & fade state so box_visible never culls the actor on the handoff frame
     * using stale (-375 u) cart offsets and fade_into does not slide from the old cart origin. */
    a->bound[3] = 0.f;
    a->fade_seen = -10.f;
    fade_drop(a);
}
int osk_actors_cart_down(u32 ref, f32 pos[3], f32 *heading) {
    Actor *a = find_actor(ref);
    if (!a || a->combat_dead || a->q_dir != 2 || !cart_exit(a->q_idle)) return 0;
    cart_left(a);
    memcpy(pos, a->pos, sizeof a->pos);
    *heading = a->heading;
    return 1;
}
void osk_actors_set_bleedout(u32 ref, int on) {
    Actor *a = find_actor(ref);
    if (!a || a->combat_dead || (G.sets[a->set].set_flags & OSK_ASET_DRAGON) || a->bl_on == (on != 0)) return;
    a->bl_on = (u8)(on != 0);
    const AnimSet *S = &G.sets[a->set];
    OSK_LOGI("actor: %08x %s (bleedout clips %d %d %d)", (unsigned)ref, on ? "goes down in bleedout" : "gets up", S->bleed[0].key != 0,
             S->bleed[1].key != 0, S->bleed[2].key != 0);
}
void osk_actors_weapon_blood(u32 ref) {
    Actor *a = find_actor(ref);
    if (a) a->wblood_at = G.clock > 0.f ? G.clock : 1e-3f, a->wblood_seen = 0;
}
u32 osk_actors_weapon_blood_near(const f32 pos[3], f32 radius, u32 except) {
    if (!G.ok) return 0;
    Actor *best = NULL;
    f32 bd = radius * radius;
    for (u32 i = 0; i < G.cfg.max_actors; i++) {
        Actor *a = &G.actors[i];
        if (!a->active || is_beast(a) || a->ref_id == except || a->combat_dead || !a->attach_count) continue;
        const f32 dx = a->pos[0] - pos[0], dy = a->pos[1] - pos[1], dz = a->pos[2] - pos[2], d = dx * dx + dy * dy + dz * dz;
        if (d < bd) bd = d, best = a;
    }
    if (!best) return 0;
    best->wblood_at = G.clock > 0.f ? G.clock : 1e-3f, best->wblood_seen = 0;
    return best->ref_id;
}
/* A clip for two may take him along by its own root (the wolf spirit steps out of whom it was in): he goes on from where that ended. */
static void pair_left(Actor *a) {
    AnimSet *S = &G.sets[a->set];
    const int k = a->q_idle ? qidle_get(S, a->q_idle) : -1;
    if (k < 0 || !S->skel.hdr) return;
    f32 q[4] = {0.f, 0.f, 0.f, 1.f}, t[3] = {0.f, 0.f, 0.f}, r[9];
    if (!osk_anim_sample_bone(&S->qidle[k].clip, S->skel.hdr->root_bone, a->qi_t, q, t) || t[0] * t[0] + t[1] * t[1] < 4.f) return;
    osk_refr_rot3(a->q_anchor_rot, r);
    const f32 at[3] = {a->q_anchor[0] + r[0] * t[0] + r[1] * t[1], a->q_anchor[1] + r[3] * t[0] + r[4] * t[1], a->q_anchor[2]};
    int gok = 0;
    const f32 gz = ground_any(G.col, at[0], at[1], at[2] + 64.f, &gok);
    a->pos[0] = at[0], a->pos[1] = at[1];
    if (gok) a->pos[2] = gz;
    a->heading = wrap_pi(a->q_anchor_rot[2] - atan2f(2.f * (q[3] * q[2] + q[0] * q[1]), 1.f - 2.f * (q[1] * q[1] + q[2] * q[2])));
}
void osk_actors_set_directive(u32 ref, const OskActorDirective *d) {
    Actor *a = find_actor(ref);
    if (s_ride.ref == ref && (!d || d->kind != 4)) s_ride.ref = 0;
    if (a && a->km_on && !(d && d->pair)) return; /* somebody has him by the throat: his package waits */
    if (a && d && d->pair) {
        if (a->km_on && !d->kind && a->q_dir == 2 && !a->combat_dead) pair_left(a);
        a->km_on = d->kind != 0;
        if (a->km_on && a->blocking) block_end(a);
        if (a->km_on) a->combat = 0, a->combat_t = 0.f, a->kb_t = 0.f;
    }
    if (!a || a->combat_dead || ref_dead(ref)) return;
    if (!d || !d->kind) {
        if (!a->q_dir) return;
        if (a->q_dir == 2) cart_left(a);
            a->q_drawn = 0;
        a->q_sneak = 0;
        a->q_dir = a->q_down = 0; /* back to the schedule (re-picked at once) */
        a->q_once = a->q_afoot = 0;
        a->qi_slot = -1; /* T-INTROVIS */
        a->sched_t = 0.f;
        a->entry = -1;
        return;
    }
    if (a->q_dir == 2 && d->kind == 1) cart_left(a);
    if (!a->q_dir) {
        a->q_halt = 0;
        a->q_req[0] = a->q_req[1] = 1e30f;
        a->act_seen = d->act_n; /* what it did before it was here */
        if (a->mode == MODE_FACE) a->mode = MODE_IDLE;
    }
    a->q_still = d->still;
    a->q_may = d->may;
    if (d->may) a->may = d->may, a->proc = OSK_PROC_SANDBOX;
    if (d->kind == 4 && d->ride) s_ride.ref = ref, s_ride.pose = *d->ride;
    if (d->kind == 5 && d->beast && s_beast.ref == ref) s_beast.pose = *d->beast;
    a->q_seat = d->kind == 1 ? d->seat : 0;
    a->q_rests = d->kind == 1 && !d->seat ? d->rests : 0;
    a->q_unarmed = d->unarmed;
    a->q_drawn = d->drawn;
    a->q_sneak = d->sneaks;
    a->q_tied = d->tied;
    a->q_faces = d->faces;
    a->q_exact = d->exact;
    a->q_dir = d->kind;
    a->q_speed = d->speed;
    memcpy(a->q_goal, d->goal, sizeof a->q_goal);
    a->q_radius = d->exact ? 8.f : d->radius > 32.f ? d->radius : 32.f;
    a->q_heading = d->heading;
    a->q_perch = d->perch;
    a->q_fly = d->fly;
    a->q_fly_t = d->fly_t;
    a->q_fights = d->fights;
    a->q_down = d->stays_down;
    a->q_act = d->act;
    a->q_act_n = d->act_n;
    a->q_act_fire = d->act_fire;
    a->q_act_aim = d->act_aim;
    memcpy(a->q_act_at, d->act_at, sizeof a->q_act_at);
    a->q_idle = d->kind == 2 ? d->idle_clip : 0; /* T-INTROVIS */
    a->q_idle_next = d->kind == 2 ? d->idle_next : 0;
    a->beheaded |= d->beheaded;
    a->q_once = a->q_idle && d->once;
    a->q_afoot = a->q_idle && d->afoot;
    a->q_ease_s = d->ease > 0.f ? d->ease : 0.6f;
    a->q_loop = d->loop;
    a->q_t = d->t;
    if (!a->q_idle) a->qi_slot = -1;
    memcpy(a->q_anchor, d->anchor, sizeof a->q_anchor);
    memcpy(a->q_anchor_rot, d->anchor_rot, sizeof a->q_anchor_rot);
}

/* Talking: stand (or stay seated) and face the listener; nothing else of the package runs. */
static void talk_behave(Actor *a, f32 dt) {
    const AnimSet *S = &G.sets[a->set];
    f32 px = G.talk_listener[0] - a->pos[0], py = G.talk_listener[1] - a->pos[1];
    f32 want = atan2f(px, py);
    a->hidden_t = 0.f;
    a->speed = 0.f;
    a->walk_w = approach(a->walk_w, 0.f, dt * 6.f);
    if (a->walk_w < 0.01f) a->walk_w = 0.f;
    a->run_w = approach(a->run_w, 0.f, dt * 6.f);
    f32 want_turn = 0.f;
    if (a->furn_state >= FS_ALIGN) { /* seated / working: keep the furniture pose (loop timer paused), head only */
        const FurnClip *at = furn_clip(a, FC_LOOP);
        if (a->furn_state == FS_LOOP && a->furn_kind == OSK_FURN_MARKER && at && at->pelvis_z > 45.f) furn_start_exit(a); /* (his broom down, and he turns to him) */
        if (a->furn_state == FS_LOOP) {
            a->furn_w = approach(a->furn_w, 1.f, dt * 5.f);
            furn_loop_step(a, dt);
        } else {
            furn_update(a, dt); /* finish entering / leaving */
        }
    } else {
        want_turn = turn_by(a, wrap_pi(want - a->heading), S->turn_rate, dt);
    }
    a->turn_w = approach(a->turn_w, want_turn, dt * 6.f);
    if (a->turn_w < 0.01f && want_turn == 0.f) a->turn_w = 0.f;
    a->t_idle = osk_anim_time(&S->clip[CLIP_IDLE], a->t_idle + dt, 1);
    if (a->turn_w > 0.f) {
        const OskAnimClip *tc = (a->turn_dir < 0.f ? S->have[CLIP_TURN_L] : !S->have[CLIP_TURN_R]) ? &S->clip[CLIP_TURN_L] : &S->clip[CLIP_TURN_R];
        a->t_turn = osk_anim_time(tc, a->t_turn + dt * (S->turn_clip_rate > 0.f ? (fabsf(a->turn_v) > 0.8f ? fabsf(a->turn_v) : 0.8f) / S->turn_clip_rate : 1.f), 1);
    }
}

/* Head look-at on the model matrices (model space: +Z up, +Y forward, +X right). The neck subtree takes 40% of the turn
 * about the neck joint, the head subtree the rest about the head joint (T-CHARS3: yaw + pitch; A1 was yaw only). */
static void rot_subtree(const AnimSet *S, OskAnimMat34 *m, u8 min_sub, s16 pivot_bone, const f32 R[9]) {
    f32 px = m[pivot_bone][3], py = m[pivot_bone][7], pz = m[pivot_bone][11];
    for (u32 b = 0; b < S->skel.bone_count && b < MAX_BONES; b++) {
        if (S->look_sub[b] < min_sub) continue;
        f32 *r = m[b];
        for (int col = 0; col < 3; col++) { /* R * rotation columns */
            f32 x = r[col], y = r[4 + col], z = r[8 + col];
            r[col] = R[0] * x + R[1] * y + R[2] * z;
            r[4 + col] = R[3] * x + R[4] * y + R[5] * z;
            r[8 + col] = R[6] * x + R[7] * y + R[8] * z;
        }
        f32 x = r[3] - px, y = r[7] - py, z = r[11] - pz;
        r[3] = px + R[0] * x + R[1] * y + R[2] * z;
        r[7] = py + R[3] * x + R[4] * y + R[5] * z;
        r[11] = pz + R[6] * x + R[7] * y + R[8] * z;
    }
}

/* Rz(-yaw) * Rx(pitch): turns +Y towards (sin yaw, cos yaw) after raising it by pitch. Row-major. */
static void look_rot(f32 yaw, f32 pitch, f32 R[9]) {
    f32 cz = cosf(-yaw), sz = sinf(-yaw), cx = cosf(pitch), sx = sinf(pitch);
    R[0] = cz; R[1] = -sz * cx; R[2] = sz * sx;
    R[3] = sz; R[4] = cz * cx;  R[5] = -cz * sx;
    R[6] = 0;  R[7] = sx;       R[8] = cx;
}

/* the same turn for a head that faces `base` (yaw) in the pose instead of +Y: Rz(-base) * R * Rz(base) */
static void look_rot_at(f32 yaw, f32 pitch, f32 base, f32 R[9]) {
    look_rot(yaw, pitch, R);
    if (base == 0.f) return;
    const f32 c = cosf(base), s = sinf(base); /* Z = [c s 0; -s c 0; 0 0 1] turns +Y to (s, c) */
    f32 T[9];
    for (int j = 0; j < 3; j++) { /* Z R */
        T[j] = c * R[j] + s * R[3 + j];
        T[3 + j] = -s * R[j] + c * R[3 + j];
        T[6 + j] = R[6 + j];
    }
    for (int i = 0; i < 3; i++) { /* (Z R) Z^T */
        R[i * 3] = T[i * 3] * c + T[i * 3 + 1] * s;
        R[i * 3 + 1] = -T[i * 3] * s + T[i * 3 + 1] * c;
        R[i * 3 + 2] = T[i * 3 + 2];
    }
}

/* ---- FootIK (Vita-friendly: 2 rays per foot pair on the main thread, analytic two-bone legs in the pose job) */
static void ik_rot_between(const f32 a[3], const f32 b[3], f32 R[9]) { /* unit a -> unit b (row-major) */
    const f32 v[3] = {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
    const f32 c = a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
    const f32 k = c > -0.999f ? 1.f / (1.f + c) : 0.f;
    R[0] = 1.f - k * (v[1] * v[1] + v[2] * v[2]); R[1] = -v[2] + k * v[0] * v[1];         R[2] = v[1] + k * v[0] * v[2];
    R[3] = v[2] + k * v[0] * v[1];                R[4] = 1.f - k * (v[0] * v[0] + v[2] * v[2]); R[5] = -v[0] + k * v[1] * v[2];
    R[6] = -v[1] + k * v[0] * v[2];               R[7] = v[0] + k * v[1] * v[2];         R[8] = 1.f - k * (v[0] * v[0] + v[1] * v[1]);
}
static void ik_rot_mask(const AnimSet *S, OskAnimMat34 *m, u8 bit, const f32 piv[3], const f32 R[9]) {
    for (u32 b = 0; b < S->skel.bone_count && b < MAX_BONES; b++) {
        if (!(S->ik_sub[b] & bit)) continue;
        f32 *r = m[b];
        for (int col = 0; col < 3; col++) {
            const f32 x = r[col], y = r[4 + col], z = r[8 + col];
            r[col] = R[0] * x + R[1] * y + R[2] * z;
            r[4 + col] = R[3] * x + R[4] * y + R[5] * z;
            r[8 + col] = R[6] * x + R[7] * y + R[8] * z;
        }
        const f32 x = r[3] - piv[0], y = r[7] - piv[1], z = r[11] - piv[2];
        r[3] = piv[0] + R[0] * x + R[1] * y + R[2] * z;
        r[7] = piv[1] + R[3] * x + R[4] * y + R[5] * z;
        r[11] = piv[2] + R[6] * x + R[7] * y + R[8] * z;
    }
}
/* Shift the body by damped pelvis_dz and bend each leg so its foot stands on its own ground (model space,
 * unscaled; dz = each foot's ground relative to the feet plane z = 0; n = ground normal under it). */
static void foot_ik_apply(const AnimSet *S, OskAnimMat34 *m, const f32 dz[2], f32 pelvis_dz, const f32 n[2][3]) {
    if (!S->ik_ok) return;
    f32 drop = pelvis_dz;
    if (drop < -IK_MAX_DZ) drop = -IK_MAX_DZ;
    else if (drop > IK_MAX_DZ) drop = IK_MAX_DZ;
    if (fabsf(dz[0]) + fabsf(dz[1]) + fabsf(drop) < 0.25f) return;
    if (fabsf(drop) > 0.05f) /* pelvis / COM vertical shift: the whole body */
        for (u32 b = 0; b < S->skel.bone_count && b < MAX_BONES; b++) m[b][11] += drop;
    for (int k = 0; k < 2; k++) {
        f32 lift = dz[k] - drop;
        if (lift > IK_MAX_DZ) lift = IK_MAX_DZ;
        else if (lift < -IK_MAX_DZ) lift = -IK_MAX_DZ;
        const f32 *hm = m[S->ik_thigh[k]], *km = m[S->ik_calf[k]], *fm = m[S->ik_foot[k]];
        const f32 H[3] = {hm[3], hm[7], hm[11]}, K[3] = {km[3], km[7], km[11]}, F[3] = {fm[3], fm[7], fm[11]};
        const f32 T[3] = {F[0], F[1], F[2] + lift};
        f32 hk[3] = {K[0] - H[0], K[1] - H[1], K[2] - H[2]}, kf[3] = {F[0] - K[0], F[1] - K[1], F[2] - K[2]};
        const f32 l1 = sqrtf(hk[0] * hk[0] + hk[1] * hk[1] + hk[2] * hk[2]), l2 = sqrtf(kf[0] * kf[0] + kf[1] * kf[1] + kf[2] * kf[2]);
        if (l1 < 1.f || l2 < 1.f) continue;
        f32 Rfoot[9], Racc[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
        /* raise, and also reach down (the downhill foot when the pelvis drop is held back by the uphill one): the two-bone
         * solve clamps the reach to the leg's length, so a foot short of the ground ends with the leg straight */
        if (fabsf(lift) > 0.25f) {
            f32 u[3] = {T[0] - H[0], T[1] - H[1], T[2] - H[2]};
            f32 d = sqrtf(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]);
            if (d < 1e-3f) continue;
            u[0] /= d, u[1] /= d, u[2] /= d;
            const f32 dmax = (l1 + l2) * 0.999f, dmin = fabsf(l1 - l2) + 0.5f;
            d = d > dmax ? dmax : d < dmin ? dmin : d;
            /* the knee stays in the plane of the leg, bending the way it already does (pole = old knee direction) */
            const f32 pu = hk[0] * u[0] + hk[1] * u[1] + hk[2] * u[2];
            f32 p[3] = {hk[0] - u[0] * pu, hk[1] - u[1] * pu, hk[2] - u[2] * pu};
            if (p[0] * p[0] + p[1] * p[1] + p[2] * p[2] < 1e-4f) p[0] = 0.f, p[1] = 1.f, p[2] = 0.f; /* straight leg: knee forward */
            ik_norm(p);
            const f32 ka = (l1 * l1 - l2 * l2 + d * d) / (2.f * d), kh = sqrtf(fmaxf(l1 * l1 - ka * ka, 0.f));
            const f32 K2[3] = {H[0] + u[0] * ka + p[0] * kh, H[1] + u[1] * ka + p[1] * kh, H[2] + u[2] * ka + p[2] * kh};
            f32 a0[3] = {hk[0] / l1, hk[1] / l1, hk[2] / l1}, a1[3] = {K2[0] - H[0], K2[1] - H[1], K2[2] - H[2]}, R1[9];
            ik_norm(a1);
            ik_rot_between(a0, a1, R1);
            ik_rot_mask(S, m, (u8)(IK_SUB_THIGH << (3 * k)), H, R1); /* thigh and everything below it */
            const f32 *fm1 = m[S->ik_foot[k]];
            f32 b0[3] = {fm1[3] - K2[0], fm1[7] - K2[1], fm1[11] - K2[2]}, b1[3] = {T[0] - K2[0], T[1] - K2[1], T[2] - K2[2]}, R2[9];
            ik_norm(b0), ik_norm(b1);
            ik_rot_between(b0, b1, R2);
            ik_rot_mask(S, m, (u8)(IK_SUB_CALF << (3 * k)), K2, R2); /* calf and the foot */
            for (int i = 0; i < 3; i++) /* Racc = R2 * R1 */
                for (int j = 0; j < 3; j++)
                    Racc[i * 3 + j] = R2[i * 3] * R1[j] + R2[i * 3 + 1] * R1[3 + j] + R2[i * 3 + 2] * R1[6 + j];
        }
        /* the foot keeps its own angle (undo the leg's turn), then pitches with the ground under it (25 degrees at most) */
        f32 up[3] = {0.f, 0.f, 1.f}, nn[3] = {n[k][0], n[k][1], n[k][2]}, Rs[9];
        if (nn[2] < 0.906f) { /* steeper than 25 degrees: only that much */
            const f32 h = sqrtf(nn[0] * nn[0] + nn[1] * nn[1]);
            if (h > 1e-4f) nn[0] = nn[0] / h * 0.423f, nn[1] = nn[1] / h * 0.423f, nn[2] = 0.906f;
        }
        if (nn[2] < 0.5f) nn[0] = nn[1] = 0.f, nn[2] = 1.f;
        ik_norm(nn);
        ik_rot_between(up, nn, Rs);
        for (int i = 0; i < 3; i++) /* Rfoot = Rs * Racc^T */
            for (int j = 0; j < 3; j++)
                Rfoot[i * 3 + j] = Rs[i * 3] * Racc[j * 3] + Rs[i * 3 + 1] * Racc[j * 3 + 1] + Rs[i * 3 + 2] * Racc[j * 3 + 2];
        const f32 *ff = m[S->ik_foot[k]];
        const f32 fp[3] = {ff[3], ff[7], ff[11]};
        ik_rot_mask(S, m, (u8)(IK_SUB_FOOT << (3 * k)), fp, Rfoot);
    }
}

static void quad_foot_ik_apply(const AnimSet *S, OskAnimMat34 *m, const f32 qdz[4], f32 pelvis_dz) {
    if (!S->qik_ok) return;
    f32 drop = clampf(pelvis_dz, -IK_MAX_DZ, IK_MAX_DZ);
    if (fabsf(drop) > 0.05f) {
        for (u32 b = 0; b < S->skel.bone_count && b < MAX_BONES; b++) m[b][11] += drop;
    }
    /* Lightweight 4-leg vertical plantar adjustment for quadrupeds (FL, FR, RL, RR). */
    for (int l = 0; l < 4; l++) {
        const f32 lift = clampf(qdz[l] - drop, -IK_MAX_DZ, IK_MAX_DZ);
        if (fabsf(lift) < 0.25f) continue;
        const s16 b_lo = S->qik_leg[l][1], b_ft = S->qik_leg[l][2];
        if (b_lo >= 0 && (u32)b_lo < S->skel.bone_count) m[b_lo][11] += lift * 0.5f;
        if (b_ft >= 0 && (u32)b_ft < S->skel.bone_count) m[b_ft][11] += lift;
    }
}

static void hand_ik_apply(const AnimSet *S, OskAnimMat34 *m, const Actor *a) {
    f32 W[12];
    actor_world(a, W);
    const f32 inv_s = a->scale > 1e-3f ? 1.f / a->scale : 1.f;
    for (int h = 0; h < 2; h++) {
        if (!a->hand_ik_on[h] || !S->hik_ok[h] || a->hand_ik_w[h] <= 0.01f) continue;
        const s16 b0 = S->hik_arm[h][0], b1 = S->hik_arm[h][1], b2 = S->hik_arm[h][2];
        /* Convert world target into actor model space */
        const f32 d[3] = {a->hand_ik_pos[h][0] - W[3], a->hand_ik_pos[h][1] - W[7], a->hand_ik_pos[h][2] - W[11]};
        const f32 T[3] = {
            (W[0] * d[0] + W[4] * d[1] + W[8] * d[2]) * inv_s * inv_s,
            (W[1] * d[0] + W[5] * d[1] + W[9] * d[2]) * inv_s * inv_s,
            (W[2] * d[0] + W[6] * d[1] + W[10] * d[2]) * inv_s * inv_s
        };
        const f32 S0[3] = {m[b0][3], m[b0][7], m[b0][11]};
        const f32 E0[3] = {m[b1][3], m[b1][7], m[b1][11]};
        const f32 H0[3] = {m[b2][3], m[b2][7], m[b2][11]};
        const f32 w = a->hand_ik_w[h];
        const f32 G[3] = {H0[0] + (T[0] - H0[0]) * w, H0[1] + (T[1] - H0[1]) * w, H0[2] + (T[2] - H0[2]) * w};
        f32 se[3] = {E0[0] - S0[0], E0[1] - S0[1], E0[2] - S0[2]};
        f32 eh[3] = {H0[0] - E0[0], H0[1] - E0[1], H0[2] - E0[2]};
        const f32 l1 = sqrtf(se[0] * se[0] + se[1] * se[1] + se[2] * se[2]);
        const f32 l2 = sqrtf(eh[0] * eh[0] + eh[1] * eh[1] + eh[2] * eh[2]);
        if (l1 < 1.f || l2 < 1.f) continue;
        f32 u[3] = {G[0] - S0[0], G[1] - S0[1], G[2] - S0[2]};
        f32 dist = sqrtf(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]);
        if (dist < 1e-3f) continue;
        u[0] /= dist; u[1] /= dist; u[2] /= dist;
        const f32 dmax = (l1 + l2) * 0.995f, dmin = fabsf(l1 - l2) + 0.5f;
        dist = clampf(dist, dmin, dmax);
        const f32 pu = se[0] * u[0] + se[1] * u[1] + se[2] * u[2];
        f32 pole[3] = {se[0] - u[0] * pu, se[1] - u[1] * pu, se[2] - u[2] * pu};
        if (pole[0] * pole[0] + pole[1] * pole[1] + pole[2] * pole[2] < 1e-4f) pole[0] = 0.f, pole[1] = -1.f, pole[2] = 0.f;
        ik_norm(pole);
        const f32 ea = (l1 * l1 - l2 * l2 + dist * dist) / (2.f * dist);
        const f32 eh_h = sqrtf(fmaxf(l1 * l1 - ea * ea, 0.f));
        const f32 E2[3] = {S0[0] + u[0] * ea + pole[0] * eh_h, S0[1] + u[1] * ea + pole[1] * eh_h, S0[2] + u[2] * ea + pole[2] * eh_h};
        const f32 H2[3] = {S0[0] + u[0] * dist, S0[1] + u[1] * dist, S0[2] + u[2] * dist};
        m[b1][3] = E2[0]; m[b1][7] = E2[1]; m[b1][11] = E2[2];
        const f32 dh[3] = {H2[0] - H0[0], H2[1] - H0[1], H2[2] - H0[2]};
        /* Shift hand and its child attachments (weapon/shield/fingers) by dh */
        for (u32 b = (u32)b2; b < S->skel.bone_count && b < MAX_BONES; b++) {
            for (s32 j = (s32)b, gd = 0; j >= 0 && gd < MAX_BONES; j = S->skel.parent[j], gd++) {
                if (j == b2) { m[b][3] += dh[0]; m[b][7] += dh[1]; m[b][11] += dh[2]; break; }
            }
        }
    }
}

static void look_apply(const AnimSet *S, OskAnimMat34 *m, f32 yaw, f32 pitch, f32 base) {
    /* Spine+Neck+Head+Eye LookIK: Spine2 takes 15%, Neck adds 30% (45% cumulative), Head adds 40% (85% cumulative);
     * remaining 15% is eye gaze (reported via osk_actors_get_look_ik). */
    f32 Rs[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    f32 Rn_tot[9], Rn[9], Rt[9], Rh[9];
    if (S->chest_bone >= 0) {
        look_rot_at(yaw * 0.15f, pitch * 0.15f, base, Rs);
        rot_subtree(S, m, 1, S->chest_bone, Rs);
    }
    look_rot_at(yaw * 0.45f, pitch * 0.45f, base, Rn_tot);
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++)
            Rn[i * 3 + j] = Rn_tot[i * 3] * Rs[j * 3] + Rn_tot[i * 3 + 1] * Rs[j * 3 + 1] + Rn_tot[i * 3 + 2] * Rs[j * 3 + 2];
    rot_subtree(S, m, 2, S->neck_bone, Rn);
    /* Head finishes at 85% cumulative turn (remaining 15% is eye gaze) */
    look_rot_at(yaw * 0.85f, pitch * 0.85f, base, Rt);
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++)
            Rh[i * 3 + j] = Rt[i * 3] * Rn_tot[j * 3] + Rt[i * 3 + 1] * Rn_tot[j * 3 + 1] + Rt[i * 3 + 2] * Rn_tot[j * 3 + 2];
    rot_subtree(S, m, 3, S->head_bone, Rh);
}

static void capsule_from_pose(Actor *a, const AnimSet *S) {
    f32 top = 0.f, rad = 0.f, mn[3] = {0.f, 0.f, 0.f}, mx[3] = {0.f, 0.f, 0.f};
    u8 body[MAX_BONES];
    int first = 1;
    for (u32 b = 0; b < S->skel.bone_count && b < MAX_BONES; b++) {
        const f32 *m = a->model[b];
        /* not the root, which a seat or a fall leaves far behind, nor what stands beside the body (its camera) */
        body[b] = S->com_bone < 0 ? b > 0 : (s32)b == S->com_bone || (S->skel.parent[b] >= 0 && S->skel.parent[b] < (s32)b && body[S->skel.parent[b]]);
        for (int k = 0; k < 3 && body[b]; k++) {
            const f32 x = m[k * 4 + 3];
            if (first || x < mn[k]) mn[k] = x;
            if (first || x > mx[k]) mx[k] = x;
        }
        if (body[b]) first = 0;
        if (m[11] > top) top = m[11];
        f32 r = sqrtf(m[3] * m[3] + m[7] * m[7]);
        if (r > rad && r < 200.f) rad = r;
    }
    a->cap_top = top;
    a->cap_rad = rad;
    f32 d2 = 0.f;
    for (int k = 0; k < 3; k++) a->bound[k] = 0.5f * (mn[k] + mx[k]), d2 += (mx[k] - mn[k]) * (mx[k] - mn[k]);
    a->bound[3] = 0.5f * sqrtf(d2) + 48.f; /* flesh, hair, weapons */
    for (int k = 0; k < 3; k++) a->box[k] = 0.5f * (mx[k] - mn[k]) + 20.f + 0.05f * sqrtf(d2);
}

/* ---- armour: ARMA -> ARMO rating map from the records 'ARMO' table (built once at init, table freed) */
static int u32pair_cmp(const void *x, const void *y) {
    u32 a = ((const u32 *)x)[0], b = ((const u32 *)y)[0];
    return a < b ? -1 : a > b;
}

static void armor_map_build(void) {
    u32 size = 0;
    void *t = load_payload(rtab(OSK_FOURCC('A', 'R', 'M', 'O')), &size);
    if (!t) return;
    G.tracked -= size; /* temporary */
    const OskRecTableHeader *h = (const OskRecTableHeader *)t;
    if (h->magic != OSK_RECORDS_MAGIC || h->row_size < sizeof(OskRecArmo) ||
        (u64)h->rows_offset + (u64)h->count * h->row_size > size || (u64)h->keys_offset + h->count * 4ull > size) {
        free(t);
        return;
    }
    u32 total = 0;
    for (int pass = 0; pass < 2; pass++) { /* pass 0 counts, pass 1 fills: {arma, rating bits, is_base} */
        u32 n = 0;
        for (u32 i = 0; i < h->count; i++) {
            const OskRecArmo *r = (const OskRecArmo *)((const u8 *)t + h->rows_offset + (size_t)i * h->row_size);
            if (r->addons.count == 0 || (u64)h->lists_offset + ((u64)r->addons.first + r->addons.count) * 4ull > size) continue;
            const u32 *ad = osk_rec_list(t, r->addons, 1);
            for (u32 k = 0; k < r->addons.count; k++, n++) {
                if (!pass) continue;
                u32 *e = &G.armor_map[n * 3];
                f32 ar = osk_armo_rating(r);
                e[0] = ad[k];
                memcpy(&e[1], &ar, 4);
                e[1] = (e[1] & ~1u) | (r->armor_type == 1u); /* the last bit of the rating says it is heavy */
                e[2] = r->template_form == 0 && r->enchantment == 0;
            }
        }
        if (!pass) {
            total = n;
            G.armor_map = total ? (u32 *)malloc(total * 12u) : NULL;
            if (!G.armor_map) break;
        }
    }
    free(t);
    if (!G.armor_map) return;
    /* sort by ARMA; for duplicates keep a base record (not enchanted / templated), then the first */
    qsort(G.armor_map, total, 12, u32pair_cmp);
    u32 w = 0;
    for (u32 i = 0; i < total; i++) {
        u32 *e = &G.armor_map[i * 3];
        if (w && G.armor_map[(w - 1) * 3] == e[0]) {
            u32 *prev = &G.armor_map[(w - 1) * 3];
            if (!prev[2] && e[2]) memcpy(prev, e, 12);
            continue;
        }
        memmove(&G.armor_map[w * 3], e, 12);
        w++;
    }
    /* compact to pairs */
    for (u32 i = 0; i < w; i++) { G.armor_map[i * 2] = G.armor_map[i * 3]; G.armor_map[i * 2 + 1] = G.armor_map[i * 3 + 1]; }
    u32 *shrunk = (u32 *)realloc(G.armor_map, (w ? w : 1) * 8u);
    if (shrunk) G.armor_map = shrunk;
    G.armor_count = w;
    G.tracked += (size_t)w * 8u;
    G.stats.armor_map = w;
}

static const u32 *armor_find(u32 arma) {
    u32 lo = 0, hi = G.armor_count;
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        if (G.armor_map[mid * 2] < arma) lo = mid + 1;
        else hi = mid;
    }
    return lo < G.armor_count && G.armor_map[lo * 2] == arma ? &G.armor_map[lo * 2] : NULL;
}

int osk_actors_idle_bone_at(u64 clip_key, const char *bone, f32 t, f32 out[12], f32 *length) {
    static OskAnimPose pose; /* own scratch: G.poses belong to the animation jobs */
    static OskAnimMat34 mm[MAX_BONES];
    if (!G.ok || !clip_key) return 0;
    int si = set_for(osk_path_key("meshes/actors/character/character assets/skeleton.hkx"), 0);
    if (si < 0) return 0;
    AnimSet *S = &G.sets[si];
    int k = qidle_get(S, clip_key), b = osk_anim_skeleton_find(&S->skel, osk_anim_name_hash(bone));
    if (k < 0 || b < 0) return 0;
    osk_anim_pose_bind(&S->skel, &pose);
    t = osk_anim_time(&S->qidle[k].clip, t, 0);
    osk_anim_sample(&S->qidle[k].clip, t, &pose);
    if (cart_exit(clip_key)) clip_moves(&S->qidle[k].clip, &S->skel, t, &pose);
    osk_anim_model_matrices(&S->skel, &pose, mm);
    memcpy(out, mm[b], 12 * sizeof(f32));
    if (length) *length = S->qidle[k].clip.duration;
    return 1;
}
int osk_actors_idle_bone(u64 clip_key, const char *bone, f32 out[3]) { /* T-INTROVIS */
    f32 m[12];
    if (!osk_actors_idle_bone_at(clip_key, bone, 0.f, m, NULL)) return 0;
    out[0] = m[3], out[1] = m[7], out[2] = m[11];
    return 1;
}
int osk_actors_cart_exit(u64 clip_key) { return cart_exit(clip_key); }

f32 osk_actors_ref_scale(u32 ref) {
    const OskRecActorRef *r = G.ok ? achr_row(ref) : NULL;
    return r && r->scale > 0.f ? r->scale : 1.f;
}
int osk_actors_armor(u32 ref, f32 *rating, u32 *pieces, f32 *shield) { return osk_actors_armor_skilled(ref, 1.f, 1.f, rating, pieces, shield); }
int osk_actors_armor_skilled(u32 ref, f32 light, f32 heavy, f32 *rating, u32 *pieces, f32 *shield) {
    if (rating) *rating = 0.f;
    if (shield) *shield = 0.f;
    if (pieces) *pieces = 0;
    const OskRecActorRef *r = G.ok ? achr_row(ref) : NULL;
    const OskRecNpcLook *L = r ? look_or_body(r->npc) : NULL;
    const OskActorPerson *p;
    const int own = r && osk_actors_person(ref, &p);
    if (!L && !own) return 0;
    const u32 *ml = own ? p->worn[0] : look_meshes(L), many = own ? p->worn_n : L->meshes.count;
    u32 seen[16], ns = 0, held_n;
    f32 sum = 0.f;
    u32 np = 0;
    const u32 *al = osk_actors_held(ref, r->npc, &held_n);
    const int both = held_both(al, al ? held_n : 0);
    for (u32 i = 0; i < many; i++) {
        u32 src = ml[i * 4 + 3];
        if (both && is_shield(ml[i * 4 + 2])) continue;
        const u32 *e = G.armor_map ? armor_find(src) : NULL;
        if (!e) continue; /* head parts, FaceGen (NPC_/HDPT sources) */
        int dup = 0;
        for (u32 k = 0; k < ns; k++) dup |= seen[k] == src;
        if (dup) continue;
        if (ns < 16) seen[ns++] = src;
        f32 ar;
        memcpy(&ar, &e[1], 4);
        if (ar > 0.f) { sum += osk_combat_armor_piece(ar, e[1] & 1u ? heavy : light); np++; }
        if (shield && is_shield(ml[i * 4 + 2])) *shield = ar;
    }
    if (rating) *rating = sum;
    if (pieces) *pieces = np;
    return 1;
}

/* ---- persistence ('ACTR' chunk payload, see actor.h / docs/save/SAVE_FORMAT.md) */
#define ACTR_MAGIC OSK_FOURCC('O', 'S', 'A', 'C')
#define ACTR_VERSION 2u        /* 2: up to DEAD_MAX dead refs; written as 1 while they fit the old 64 (old builds read it) */
typedef struct ActrHeader { u32 magic, version, dead_count, pos_count; } ActrHeader;
typedef struct ActrPos { u32 ref, world, cell; f32 pos[3], heading; } ActrPos; /* 28 B */
#define ACTR_MAX_POS (MAX_ACTORS + REMEMBER + DEAD_MAX)

/* Trailer after the positions (any version; older builds read up to the positions and ignore it): the kill time and
 * flags of each dead ref, so respawn timers (and uniques) survive a reload instead of restarting at load time. */
#define ACTR_DEAD_MAGIC OSK_FOURCC('D', 'H', 'R', 'S')
typedef struct ActrDeadTrailer { u32 magic, count; } ActrDeadTrailer; /* + f32 hours[count] + u8 flags[count] (pad 4) */
#define ACTR_TRAILER_BOUND (sizeof(ActrDeadTrailer) + DEAD_MAX * 4u + ((DEAD_MAX + 3u) & ~3u))

u32 osk_actors_save_bound(void) {
    return (u32)(sizeof(ActrHeader) + DEAD_MAX * 4 + ACTR_MAX_POS * sizeof(ActrPos) + ACTR_TRAILER_BOUND + 2u * (12u + MAX_ACTORS * sizeof(ActrPos)));
}

/* In the world or cell of a position: who is not loaded any more, and was there (older saves have 0 for both). */
#define ACTR_LEFT 0x80000000u
static void actr_add(ActrPos *p, u32 *n, u32 ref, u32 world, u32 cell, const f32 pos[3], f32 heading) {
    if (!ref || *n >= ACTR_MAX_POS) return;
    for (u32 k = 0; k < *n; k++)
        if (p[k].ref == ref) return; /* first entry wins (loaded state before the remembered one) */
    ActrPos *e = &p[(*n)++];
    e->ref = ref, e->world = world, e->cell = cell;
    memcpy(e->pos, pos, sizeof e->pos);
    e->heading = heading;
}

/* Behind that: the living people with a schedule who were about the player, where they stood. A load puts them back there
 * and their schedule goes on from it (they used to start at their package's place: a whole tavern moved). */
#define ACTR_SCHED_MAGIC OSK_FOURCC('A', 'S', 'C', 'H')
typedef struct ActrSchedTrailer { u32 magic, count; f32 hour; } ActrSchedTrailer;
/* Behind that, the same again: those on their way out of the player's sight, who has just gone through a door first (older builds do
 * not read it: a load had them at the end of their way, and nobody was behind the door, #263). */
#define ACTR_WAY_MAGIC OSK_FOURCC('A', 'W', 'A', 'Y')

/* Where a loaded one stands, for the save: up at his furniture, the dead where they fell; whom a script has just put
 * somewhere else (it happens a few frames later), there. */
static ActrPos actr_stands(const Actor *a) {
    const int up = a->furn_state >= FS_ENTER && !a->combat_dead;
    ActrPos p = {a->ref_id, G.loc.world, G.loc.cell, {0}, up ? a->furn_from_h : a->heading};
    memcpy(p.pos, up ? a->furn_from : a->pos, sizeof p.pos);
    OskActorRefState qst;
    ref_state(a->ref_id, &qst);
    if (!a->combat_dead && ref_state_here(&qst) && (!a->q_moved || a->q_place != qst.place)) memcpy(p.pos, qst.pos, sizeof p.pos), p.heading = qst.heading;
    return p;
}
u32 osk_actors_save(void *buf, u32 cap) {
    static ActrPos pos[ACTR_MAX_POS]; /* ~18 KB: off the (Vita) stack; main thread only */
    static u32 dead[DEAD_MAX];
    static f32 dead_h[DEAD_MAX];
    static u8 dead_f[DEAD_MAX];
    u32 np = 0, nd = 0;
    for (u32 k = 0; k < DEAD_MAX; k++) { /* oldest first, so a reload keeps the ring order */
        const u32 idx = (G.dead_next + k) % DEAD_MAX, r = G.dead_refs[idx];
        if (!r) continue;
        dead_h[nd] = G.dead_hours[idx];
        dead_f[nd] = G.dead_flags[idx];
        dead[nd++] = r;
    }
    if (G.ok) {
        for (u32 i = 0; i < G.cfg.max_actors; i++) { /* loaded: unscheduled ones, and the dead where they fell */
            const Actor *a = &G.actors[i];
            if (!a->active || is_beast(a) || (a->sim >= 0 && !a->combat_dead)) continue;
            const ActrPos p = actr_stands(a);
            actr_add(pos, &np, a->ref_id, G.loc.world, G.loc.cell, p.pos, p.heading);
        }
        for (u32 k = 0; k < REMEMBER; k++) {
            const Remember *r = &G.remember[(G.remember_next + k) % REMEMBER]; /* oldest first */
            if (r->ref) actr_add(pos, &np, r->ref, r->world ? r->world | ACTR_LEFT : 0, r->cell ? r->cell | ACTR_LEFT : 0, r->pos, r->heading);
        }
        for (u32 k = 0; k < nd; k++) { /* dead scheduled actors not loaded: their low state */
            s16 si = sim_index(dead[k]);
            if (si >= 0 && !G.sims[si].slot)
                actr_add(pos, &np, dead[k], G.sims[si].loc.world, G.sims[si].loc.cell, G.sims[si].pos, G.sims[si].heading);
        }
    }
    static ActrPos about[MAX_ACTORS];
    ActrSchedTrailer st = {ACTR_SCHED_MAGIC, 0, G.hour};
    for (u32 i = 0; G.ok && i < G.cfg.max_actors && st.count < MAX_ACTORS; i++) {
        const Actor *a = &G.actors[i];
        if (!a->active || a->sim < 0 || a->combat_dead) continue;
        about[st.count++] = actr_stands(a);
    }
    static ActrPos way[MAX_ACTORS];
    ActrSchedTrailer wt = {ACTR_WAY_MAGIC, 0, G.hour};
    for (u32 pass = 0; G.ok && pass < 2; pass++)
        for (u32 i = 0; i < G.sim_count && wt.count < MAX_ACTORS; i++) {
            const OskSimActor *sm = &G.sims[i];
            if (!sm->row || sm->slot || !(sm->flags & (pass ? OSK_SIM_F_TRAVEL : OSK_SIM_F_DOOR)) || (pass && sm->flags & OSK_SIM_F_DOOR) || sm->flags & OSK_SIM_F_DEAD || sim_skip_cb(NULL, sm->ref)) continue;
            ActrPos *w = &way[wt.count++];
            w->ref = sm->ref, w->world = sm->loc.world, w->cell = sm->loc.cell, w->heading = sm->heading;
            memcpy(w->pos, sm->pos, sizeof w->pos);
        }
    const u32 body = (u32)(sizeof(ActrHeader) + nd * 4u + np * sizeof(ActrPos));
    const u32 tsize = nd ? (u32)(sizeof(ActrDeadTrailer) + nd * 4u + ((nd + 3u) & ~3u)) : 0u;
    const u32 ssize = st.count || wt.count ? (u32)(sizeof st + st.count * sizeof(ActrPos)) : 0u;
    u32 need = body + tsize + ssize + (wt.count ? (u32)(sizeof wt + wt.count * sizeof(ActrPos)) : 0u);
    if (!buf || cap < need) return 0;
    ActrHeader h = {ACTR_MAGIC, nd <= DEAD_OLD_MAX ? 1u : ACTR_VERSION, nd, np};
    u8 *o = (u8 *)buf;
    memcpy(o, &h, sizeof h);
    memcpy(o + sizeof h, dead, nd * 4u);
    memcpy(o + sizeof h + nd * 4u, pos, np * sizeof(ActrPos));
    if (tsize) {
        const ActrDeadTrailer t = {ACTR_DEAD_MAGIC, nd};
        u8 *q = o + body;
        memcpy(q, &t, sizeof t);
        memcpy(q + sizeof t, dead_h, nd * 4u);
        memset(q + sizeof t + nd * 4u, 0, (nd + 3u) & ~3u);
        memcpy(q + sizeof t + nd * 4u, dead_f, nd);
    }
    if (ssize) memcpy(o + body + tsize, &st, sizeof st), memcpy(o + body + tsize + sizeof st, about, st.count * sizeof(ActrPos));
    if (wt.count) memcpy(o + body + tsize + ssize, &wt, sizeof wt), memcpy(o + body + tsize + ssize + sizeof wt, way, wt.count * sizeof(ActrPos));
    return need;
}

OskResult osk_actors_load(const void *data, u32 size) {
    ActrHeader h;
    if (!data || size < sizeof h) return OSK_ERR_FORMAT;
    memcpy(&h, data, sizeof h);
    const u32 dead_cap = h.version == 1u ? DEAD_OLD_MAX : DEAD_MAX;
    const u32 pos_cap = h.version == 1u ? (u32)(MAX_ACTORS + REMEMBER + DEAD_OLD_MAX) : ACTR_MAX_POS;
    if (h.magic != ACTR_MAGIC || h.version < 1u || h.version > ACTR_VERSION || h.dead_count > dead_cap || h.pos_count > pos_cap ||
        size < sizeof h + h.dead_count * 4ull + h.pos_count * (u64)sizeof(ActrPos))
        return OSK_ERR_FORMAT;
    const u8 *p = (const u8 *)data + sizeof h;
    /* despawn everyone (their positions are replaced below), forget the session's state */
    osk_actors_set_talking(0, NULL);
    if (G.ok) /* (the quests have the save's state by now: where these people went says nothing of it) */
        for (u32 i = 0; i < G.cfg.max_actors; i++)
            if (G.actors[i].active) G.actors[i].q_moved = 0, actor_release(&G.actors[i]);
    dead_clear();
    memset(G.remember, 0, sizeof G.remember);
    G.remember_next = 0;
    memset(G.reserve, 0, sizeof G.reserve);
    for (u32 k = 0; k < h.dead_count; k++) {
        u32 ref;
        memcpy(&ref, p + k * 4u, 4);
        dead_add(ref);
    }
    p += h.dead_count * 4u;
    if (G.ok) {
        for (u32 i = 0; i < G.sim_count; i++) { /* schedules re-place everyone for the loaded clock */
            G.sims[i].row = NULL; /* (who is enabled in this save) */
            sim_wake(i, 1);
        }
        G.last_eval_hour = -100.f;
    }
    /* the file has the loaded actors first (they have a place), then the remembered ones from the oldest on: the loaded ones
     * are the newest here, so they go in last and stay longest */
    for (u32 i = 0; i < h.pos_count * 2u; i++) {
        ActrPos e;
        memcpy(&e, p + (i % h.pos_count) * sizeof(ActrPos), sizeof e);
        const int left = !(e.world || e.cell) || (e.world | e.cell) & ACTR_LEFT;
        if (!e.ref || left == (i >= h.pos_count)) continue;
        e.world &= ~ACTR_LEFT, e.cell &= ~ACTR_LEFT;
        s16 si = G.ok ? sim_index(e.ref) : -1;
        if (si >= 0) { /* a dead scheduled actor: lies where it fell (sim_update skips the dead) */
            OskSimActor *sm = &G.sims[si];
            sm->loc.world = e.world;
            sm->loc.cell = e.cell;
            memcpy(sm->pos, e.pos, sizeof sm->pos);
            sm->heading = e.heading;
        } else {
            remember(e.ref, e.world, e.cell, e.pos, e.heading);
            if (!left) { /* one of those about the player */
                OskActorRefState qst;
                ref_state(e.ref, &qst);
                Remember *r = &G.remember[(G.remember_next - 1u) % REMEMBER];
                r->stood = 1, r->place = qst.place;
            }
        }
    }
    { /* kill times + flags (saves without the trailer: the kill counts from the load, as before) */
        u64 at = sizeof h + h.dead_count * 4ull + h.pos_count * (u64)sizeof(ActrPos);
        ActrDeadTrailer t;
        if (h.dead_count && size >= at + sizeof t) {
            memcpy(&t, (const u8 *)data + at, sizeof t);
            const u64 tn = sizeof t + t.count * 4ull + ((t.count + 3ull) & ~3ull);
            if (t.magic == ACTR_DEAD_MAGIC && t.count == h.dead_count && size >= at + tn) {
                const u8 *q = (const u8 *)data + at + sizeof t, *refs = (const u8 *)data + sizeof h;
                for (u32 k = 0; k < t.count; k++) {
                    u32 ref;
                    f32 hr;
                    memcpy(&ref, refs + k * 4u, 4);
                    memcpy(&hr, q + k * 4u, 4);
                    const int idx = dead_index(ref);
                    if (idx < 0) continue;
                    if (isfinite(hr)) G.dead_hours[idx] = hr;
                    if (!G.respawn_fn) G.dead_flags[idx] |= q[t.count * 4u + k] & (DEAD_F_UNIQUE | DEAD_F_CLEARED);
                }
                at += tn;
            }
        }
        ActrSchedTrailer st;
        for (u32 pass = 0; pass < 2 && G.ok && size >= at + sizeof st; pass++) { /* 0 about the player, 1 on their way elsewhere */
            memcpy(&st, (const u8 *)data + at, sizeof st);
            at += sizeof st;
            if (st.magic != (pass ? ACTR_WAY_MAGIC : ACTR_SCHED_MAGIC)) break;
            for (u32 k = 0; k < st.count && k < MAX_ACTORS && size >= at + sizeof(ActrPos); k++, at += sizeof(ActrPos)) {
                ActrPos e;
                memcpy(&e, (const u8 *)data + at, sizeof e);
                const s16 si = sim_index(e.ref);
                if (si < 0 || !isfinite(e.pos[0] + e.pos[1] + e.pos[2] + e.heading + st.hour)) continue;
                OskSimActor *sm = &G.sims[si];
                sm->loc.world = e.world, sm->loc.cell = e.cell;
                memcpy(sm->pos, e.pos, sizeof sm->pos);
                sm->heading = e.heading;
                sm->last_hour = st.hour; /* the schedule was at work there a moment ago: it sends nobody off at once */
                if (pass) { sm->flags |= OSK_SIM_F_DOOR; continue; }
                OskActorRefState qst;
                ref_state(e.ref, &qst);
                sm->flags |= OSK_SIM_F_STOOD, sm->stood_place = qst.place;
            }
        }
    }
    OSK_LOGI("actor: loaded %u dead, %u positions", (unsigned)h.dead_count, (unsigned)h.pos_count);
    return OSK_OK;
}
