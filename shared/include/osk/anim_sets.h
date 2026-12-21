/* Per-skeleton animation sets (T-CHARS4): which converted clips an actor of a skeleton plays for each body state.
 * One table shared by the converter (tools/oskc/anim_build.cpp generates its skeleton / project / anim lines from it,
 * `osk-anim builtin-list`) and the runtime (engine/actor/actor.c picks clips from it), so a set the engine names is
 * always one the converter writes.
 *
 * Keys are osk_path_key(lowercase path). `skeleton` is the .hkx key the actor tables derive from the race's skeleton
 * .nif (tools/oskc/actor_records.cpp: "<race ANAM>.nif" -> ".hkx"). Clips were converted against `clip_skeleton`
 * (NULL = `skeleton`). The runtime checks the source rig and remaps by bone name when the order differs
 * (female draugr). An OSK_SKEL_F_EXTENDS set can also play its base rig's clips, leaving appended bones in
 * bind pose (beast races add tail bones from skeletonbeast.nif via `ext_nif` / `ext_prefix`).
 *
 * Clip lists are alternatives: the first one present in the mounted paks wins. Lists end at the first NULL.
 * Source of the clip choices: the Skyrim LE animation folders (behaviour graphs map the same states to these clips;
 * mt_ / main idle, forward walk / run, looping or canned turns, basic attacks, small stagger / recoil, death clip or
 * death pose). Creatures without any death clip topple over in the engine (ragdoll substitute). */
#ifndef OSK_ANIM_SETS_H
#define OSK_ANIM_SETS_H

#ifdef __cplusplus
extern "C" {
#endif

enum {
    OSK_ASET_FLYING = 1u << 0, /* quest-directed actors fly to their quest position (dragons) */
    OSK_ASET_FLOAT = 1u << 1,  /* hovers above the ground (wisps, ice wraiths, dragon priests): no ground snap */
    OSK_ASET_SWIM = 1u << 2,   /* lives in water (slaughterfish): keeps its placement height */
    OSK_ASET_DRAGON = 1u << 3, /* dragon combat: fly / land / breath / bite / soul (engine/actor dragon logic) */
    OSK_ASET_HUMAN = 1u << 4   /* humanoid behaviour set (furniture, head tracking, outfits) */
};

typedef struct OskAnimSetDesc {
    const char *skeleton;
    const char *clip_skeleton;           /* NULL: clips were converted against `skeleton` */
    const char *project, *project_dir;   /* behaviour project (root motion, events), NULL: none / covered elsewhere */
    const char *ext_nif, *ext_prefix;    /* OSK_SKEL_F_EXTENDS: NIF skeleton + name prefix of the appended bones */
    const char *idle[3], *walk[3], *run[2], *turn_l, *turn_r;
    const char *attack[2], *stagger[2], *death[2];
    unsigned flags;                      /* OSK_ASET_* */
} OskAnimSetDesc;

#define OSK_AS_A "meshes/actors/"
#define OSK_AS_H "meshes/actors/character/animations/"
#define OSK_AS_C "meshes/actors/canine/animations/"
#define OSK_AS_D "meshes/actors/draugr/animations/"
#define OSK_AS_HUMAN_M OSK_AS_A "character/character assets/skeleton.hkx"
#define OSK_AS_HUMAN_F OSK_AS_A "character/character assets female/skeleton_female.hkx"
#define OSK_AS_DRAUGR OSK_AS_A "draugr/character assets/skeleton.hkx"
#define OSK_AS_WOLF OSK_AS_A "canine/character assets wolf/skeleton.hkx"

/* Humanoid clip lists (male / female folders first, then the shared folder). */
#define OSK_AS_HUMAN_CLIPS(sex)                                                                                          \
    {OSK_AS_H sex "/mt_idle.hkx", OSK_AS_H "mt_idle.hkx", 0}, {OSK_AS_H sex "/mt_walkforward.hkx", OSK_AS_H "mt_walkforward.hkx", 0}, \
        {OSK_AS_H sex "/mt_runforward.hkx", OSK_AS_H "mt_runforward.hkx"}, OSK_AS_H "mt_turnleft60.hkx",                   \
        OSK_AS_H "mt_turnright60.hkx", {OSK_AS_H "1hm_attackright.hkx", OSK_AS_H "h2h_attackright.hkx"},                  \
        {OSK_AS_H "1hm_staggerbacksmall.hkx", 0}, {OSK_AS_H "deathanimationa.hkx", OSK_AS_H "1hm_staggerbacklargest.hkx"}
#define OSK_AS_DRAUGR_CLIPS                                                                                              \
    {OSK_AS_D "mtidle.hkx", OSK_AS_D "mt_idle.hkx", 0}, {OSK_AS_D "mtforward.hkx", OSK_AS_D "mt_walkforward.hkx", 0},      \
        {OSK_AS_D "mtfastforward.hkx", 0}, OSK_AS_D "mtturnleft90.hkx", OSK_AS_D "mtturnright90.hkx",                    \
        {OSK_AS_D "1hmattacka.hkx", OSK_AS_D "h2hattackrighta.hkx"}, {OSK_AS_D "mtstaggerlight.hkx", OSK_AS_D "1hmrecoil.hkx"}, \
        {OSK_AS_D "special_deathbackward.hkx", 0}
/* One creature folder, single clip per state (0 = none). */
#define OSK_AS_CR(dir, idle, walk, run, tl, tr, at1, at2, st1, st2, death)                                               \
    {OSK_AS_A dir "/animations/" idle, 0, 0}, {OSK_AS_A dir "/animations/" walk, 0, 0}, {run, 0}, tl, tr, {at1, at2},     \
        {st1, st2}, {death, 0}
#define OSK_AS_P(dir, f) OSK_AS_A dir "/animations/" f

static const OskAnimSetDesc kOskAnimSets[] = {
    /* ---- humanoids ---- */
    {OSK_AS_HUMAN_M, 0, 0, 0, 0, 0, OSK_AS_HUMAN_CLIPS("male"), OSK_ASET_HUMAN},
    {OSK_AS_HUMAN_F, 0, 0, 0, 0, 0, OSK_AS_HUMAN_CLIPS("female"), OSK_ASET_HUMAN},
    /* Khajiit / Argonian: the human skeleton + TailBone01..05 of skeletonbeast(_female).nif, human clips */
    {OSK_AS_A "character/character assets/skeletonbeast.hkx", OSK_AS_HUMAN_M, 0, 0,
     OSK_AS_A "character/character assets/skeletonbeast.nif", "TailBone", OSK_AS_HUMAN_CLIPS("male"), OSK_ASET_HUMAN},
    {OSK_AS_A "character/character assets female/skeletonbeast_female.hkx", OSK_AS_HUMAN_F, 0, 0,
     OSK_AS_A "character/character assets female/skeletonbeast_female.nif", "TailBone", OSK_AS_HUMAN_CLIPS("female"),
     OSK_ASET_HUMAN},
    /* ---- undead ---- */
    {OSK_AS_DRAUGR, 0, "DraugrProject.txt", OSK_AS_A "draugr", 0, 0, OSK_AS_DRAUGR_CLIPS, 0},
    {OSK_AS_A "draugr/character assets/skeletons.hkx", OSK_AS_DRAUGR, "DraugrSkeletonProject.txt", OSK_AS_A "draugr", 0, 0,
     OSK_AS_DRAUGR_CLIPS, 0}, /* SkeletonRace */
    {OSK_AS_A "draugr/character assets/skeletonf.hkx", OSK_AS_DRAUGR, 0, 0, 0, 0, OSK_AS_DRAUGR_CLIPS, 0}, /* female draugr */
    /* ---- canines ---- */
    {OSK_AS_WOLF, 0, "WolfProject.txt", OSK_AS_A "canine", 0, 0,
     {OSK_AS_C "wolf/mt_idle.hkx", OSK_AS_C "mt_idle_wolf.hkx", OSK_AS_C "mt_idle.hkx"},
     {OSK_AS_C "wolf/walkforward.hkx", OSK_AS_C "walkforward_wolf.hkx", OSK_AS_C "walkforward.hkx"},
     {OSK_AS_C "runforward_wolf.hkx", OSK_AS_C "runforward.hkx"}, OSK_AS_C "turnloopingl.hkx", OSK_AS_C "turnloopingr.hkx",
     {OSK_AS_C "attack1.hkx", OSK_AS_C "attack2.hkx"}, {OSK_AS_C "staggerbacksmall.hkx", OSK_AS_C "recoil.hkx"},
     {OSK_AS_C "death.hkx", 0}, 0},
    {OSK_AS_A "canine/character assets dog/skeleton.hkx", OSK_AS_WOLF, "DogProject.txt", OSK_AS_A "canine", 0, 0,
     {OSK_AS_C "mt_idle.hkx", 0, 0}, {OSK_AS_C "walkforward.hkx", 0, 0}, {OSK_AS_C "runforward.hkx", 0},
     OSK_AS_C "turnloopingl.hkx", OSK_AS_C "turnloopingr.hkx", {OSK_AS_C "attack1.hkx", 0}, {OSK_AS_C "staggerbacksmall.hkx", 0},
     {OSK_AS_C "death.hkx", 0}, 0},
    /* ---- wildlife ---- */
    {OSK_AS_A "deer/character assets/skeleton.hkx", 0, "DeerProject.txt", OSK_AS_A "deer", 0, 0,
     OSK_AS_CR("deer", "mt_idle.hkx", "walkforward.hkx", OSK_AS_P("deer", "runforward.hkx"), OSK_AS_P("deer", "turncannedl90.hkx"),
               0, OSK_AS_P("deer", "attack1.hkx"), 0, OSK_AS_P("deer", "staggerbacksmall.hkx"), OSK_AS_P("deer", "recoil.hkx"), 0), 0},
    {OSK_AS_A "horse/character assets/skeleton.hkx", 0, "HorseProject.txt", OSK_AS_A "horse", 0, 0,
     OSK_AS_CR("horse", "idle.hkx", "walkforward.hkx", OSK_AS_P("horse", "runforward.hkx"), OSK_AS_P("horse", "turncannedl90.hkx"),
               OSK_AS_P("horse", "turncannedr90.hkx"), OSK_AS_P("horse", "attack1.hkx"), 0, OSK_AS_P("horse", "staggerbacksmall.hkx"),
               OSK_AS_P("horse", "recoil.hkx"), 0), 0},
    {OSK_AS_A "cow/character assets/skeleton.hkx", 0, "HighlandCowProject.txt", OSK_AS_A "cow", 0, 0,
     OSK_AS_CR("cow", "mt_idle.hkx", "walkforward.hkx", OSK_AS_P("cow", "runforward.hkx"), OSK_AS_P("cow", "turncannedl90.hkx"), 0,
               OSK_AS_P("cow", "attack1.hkx"), 0, OSK_AS_P("cow", "staggerbacksmall.hkx"), OSK_AS_P("cow", "recoil.hkx"),
               OSK_AS_P("cow", "deathpose.hkx")), 0},
    {OSK_AS_A "goat/character assets/skeleton.hkx", 0, "GoatProject.txt", OSK_AS_A "goat", 0, 0,
     OSK_AS_CR("goat", "mt_idle.hkx", "walkforward.hkx", OSK_AS_P("goat", "runforward.hkx"), OSK_AS_P("goat", "turnloopingl.hkx"),
               OSK_AS_P("goat", "turnloopingr.hkx"), OSK_AS_P("goat", "attack1.hkx"), 0, OSK_AS_P("goat", "staggerbacksmall.hkx"),
               OSK_AS_P("goat", "recoil.hkx"), 0), 0},
    {OSK_AS_A "ambient/chicken/character assets/skeleton.hkx", 0, "ChickenProject.txt", OSK_AS_A "ambient/chicken", 0, 0,
     OSK_AS_CR("ambient/chicken", "mt_idle.hkx", "walkforward.hkx", OSK_AS_P("ambient/chicken", "runforward.hkx"),
               OSK_AS_P("ambient/chicken", "turnloopingl.hkx"), 0, 0, 0, 0, 0, 0), 0},
    {OSK_AS_A "ambient/hare/character assets/skeleton.hkx", 0, "HareProject.txt", OSK_AS_A "ambient/hare", 0, 0,
     OSK_AS_CR("ambient/hare", "mt_idle.hkx", "walkforward.hkx", OSK_AS_P("ambient/hare", "runforward.hkx"),
               OSK_AS_P("ambient/hare", "turncannedl90.hkx"), 0, 0, 0, 0, 0, 0), 0},
    {OSK_AS_A "mudcrab/character assets/skeleton.hkx", 0, "MudcrabProject.txt", OSK_AS_A "mudcrab", 0, 0,
     OSK_AS_CR("mudcrab", "mainidle.hkx", "forward_walk.hkx", OSK_AS_P("mudcrab", "forward_run.hkx"),
               OSK_AS_P("mudcrab", "turnleft90.hkx"), 0, OSK_AS_P("mudcrab", "attack_leftchop.hkx"),
               OSK_AS_P("mudcrab", "attack_combochop.hkx"), OSK_AS_P("mudcrab", "stagger_small.hkx"),
               OSK_AS_P("mudcrab", "recoillchop.hkx"), 0), 0},
    {OSK_AS_A "bear/character assets/skeleton.hkx", 0, "BearProject.txt", OSK_AS_A "bear", 0, 0,
     OSK_AS_CR("bear", "mt_idle.hkx", "walkforward.hkx", OSK_AS_P("bear", "runforward.hkx"), OSK_AS_P("bear", "turnloopingl.hkx"), 0,
               OSK_AS_P("bear", "attack1.hkx"), OSK_AS_P("bear", "attack2.hkx"), OSK_AS_P("bear", "staggerbacksmall.hkx"),
               OSK_AS_P("bear", "recoil.hkx"), OSK_AS_P("bear", "death.hkx")), 0},
    {OSK_AS_A "sabrecat/character assets/skeleton.hkx", 0, "SabreCatProject.txt", OSK_AS_A "sabrecat", 0, 0,
     OSK_AS_CR("sabrecat", "mt_idle.hkx", "walkforward.hkx", OSK_AS_P("sabrecat", "runforward.hkx"),
               OSK_AS_P("sabrecat", "turnloopingl.hkx"), OSK_AS_P("sabrecat", "turnloopingr.hkx"), OSK_AS_P("sabrecat", "attack1.hkx"),
               OSK_AS_P("sabrecat", "attackleft1.hkx"), OSK_AS_P("sabrecat", "staggerbacksmall.hkx"),
               OSK_AS_P("sabrecat", "recoil.hkx"), 0), 0},
    {OSK_AS_A "skeever/character assets/skeleton.hkx", 0, "SkeeverProject.txt", OSK_AS_A "skeever", 0, 0,
     OSK_AS_CR("skeever", "mt_idle.hkx", "walkforward.hkx", OSK_AS_P("skeever", "runforward.hkx"),
               OSK_AS_P("skeever", "turnloopingl.hkx"), OSK_AS_P("skeever", "turnloopingr.hkx"), OSK_AS_P("skeever", "attack1.hkx"),
               OSK_AS_P("skeever", "attack2.hkx"), OSK_AS_P("skeever", "staggerbacksmall.hkx"), OSK_AS_P("skeever", "recoil.hkx"), 0), 0},
    {OSK_AS_A "horker/character assets/skeleton.hkx", 0, "HorkerProject.txt", OSK_AS_A "horker", 0, 0,
     OSK_AS_CR("horker", "mt_idle.hkx", "walkforward.hkx", OSK_AS_P("horker", "runforward.hkx"), OSK_AS_P("horker", "turnloopingl.hkx"),
               0, OSK_AS_P("horker", "attackleft1.hkx"), 0, OSK_AS_P("horker", "staggerbacksmall.hkx"), OSK_AS_P("horker", "recoil.hkx"),
               OSK_AS_P("horker", "death.hkx")), 0},
    {OSK_AS_A "slaughterfish/character assets/skeleton.hkx", 0, "SlaughterfishProject.txt", OSK_AS_A "slaughterfish", 0, 0,
     OSK_AS_CR("slaughterfish", "mainidle.hkx", "swim_forward.hkx", OSK_AS_P("slaughterfish", "swim_fastforward.hkx"),
               OSK_AS_P("slaughterfish", "turnleftswim.hkx"), 0, OSK_AS_P("slaughterfish", "attacklslash.hkx"),
               OSK_AS_P("slaughterfish", "attackrcross.hkx"), OSK_AS_P("slaughterfish", "stagger.hkx"),
               OSK_AS_P("slaughterfish", "recoil_left.hkx"), 0), OSK_ASET_SWIM},
    {OSK_AS_A "mammoth/character assets/skeleton.hkx", 0, "MammothProject.txt", OSK_AS_A "mammoth", 0, 0,
     OSK_AS_CR("mammoth", "mt_idle.hkx", "walkforward.hkx", OSK_AS_P("mammoth", "runforward.hkx"), OSK_AS_P("mammoth", "turnloopingl.hkx"),
               0, OSK_AS_P("mammoth", "attack1.hkx"), OSK_AS_P("mammoth", "attackleft1.hkx"), OSK_AS_P("mammoth", "staggerbacksmall.hkx"),
               OSK_AS_P("mammoth", "recoil.hkx"), OSK_AS_P("mammoth", "deathpose.hkx")), 0},
    /* ---- monsters ---- */
    {OSK_AS_A "troll/character assets/skeleton.hkx", 0, "TrollProject.txt", OSK_AS_A "troll", 0, 0,
     OSK_AS_CR("troll", "mtidle_standing.hkx", "mtwalkforward.hkx", OSK_AS_P("troll", "mtrunforward.hkx"),
               OSK_AS_P("troll", "mtturnleft90.hkx"), OSK_AS_P("troll", "mtturnright90.hkx"), OSK_AS_P("troll", "h2hattacklefta.hkx"),
               OSK_AS_P("troll", "h2hattackrighta.hkx"), OSK_AS_P("troll", "staggerbacka.hkx"), OSK_AS_P("troll", "h2hrecoillefta.hkx"),
               0), 0},
    {OSK_AS_A "falmer/character assets/skeleton.hkx", 0, "FalmerProject.txt", OSK_AS_A "falmer", 0, 0,
     OSK_AS_CR("falmer", "mtidle.hkx", "mtwalkforward.hkx", OSK_AS_P("falmer", "mtrunforward.hkx"), OSK_AS_P("falmer", "mtturnleft90.hkx"),
               OSK_AS_P("falmer", "mtturnright90.hkx"), OSK_AS_P("falmer", "1hm_attack1.hkx"), OSK_AS_P("falmer", "h2hattack1.hkx"),
               OSK_AS_P("falmer", "1hmstaggerbacklight.hkx"), OSK_AS_P("falmer", "1hmrecoil1.hkx"), 0), 0},
    {OSK_AS_A "frostbitespider/character assets/skeleton.hkx", 0, "FrostbiteSpiderProject.txt", OSK_AS_A "frostbitespider", 0, 0,
     OSK_AS_CR("frostbitespider", "mainidle.hkx", "forward_walk.hkx", OSK_AS_P("frostbitespider", "forward_run.hkx"),
               OSK_AS_P("frostbitespider", "turnleft.hkx"), 0, OSK_AS_P("frostbitespider", "attack_bitehigh.hkx"),
               OSK_AS_P("frostbitespider", "attack_rightchop.hkx"), OSK_AS_P("frostbitespider", "stagger_small.hkx"),
               OSK_AS_P("frostbitespider", "recoil_bite.hkx"), OSK_AS_P("frostbitespider", "death.hkx")), 0},
    {OSK_AS_A "chaurus/character assets/skeleton.hkx", 0, "ChaurusProject.txt", OSK_AS_A "chaurus", 0, 0,
     OSK_AS_CR("chaurus", "mainidle.hkx", "forwardwalk.hkx", OSK_AS_P("chaurus", "forwardrun.hkx"), OSK_AS_P("chaurus", "turnleft90.hkx"),
               0, OSK_AS_P("chaurus", "attackforwardbite.hkx"), OSK_AS_P("chaurus", "attackrbite.hkx"),
               OSK_AS_P("chaurus", "staggersmall.hkx"), OSK_AS_P("chaurus", "recoilrbite.hkx"), OSK_AS_P("chaurus", "death.hkx")), 0},
    {OSK_AS_A "giant/character assets/skeleton.hkx", 0, "GiantProject.txt", OSK_AS_A "giant", 0, 0,
     OSK_AS_CR("giant", "idle.hkx", "walkforward.hkx", OSK_AS_P("giant", "runforward.hkx"), OSK_AS_P("giant", "turnl_90.hkx"),
               OSK_AS_P("giant", "turnr_90.hkx"), OSK_AS_P("giant", "attack1.hkx"), OSK_AS_P("giant", "attack_stomp.hkx"),
               OSK_AS_P("giant", "stagger_small.hkx"), OSK_AS_P("giant", "attack1_recoil.hkx"), OSK_AS_P("giant", "deathpose.hkx")), 0},
    {OSK_AS_A "hagraven/character assets/skeleton.hkx", 0, "HagravenProject.txt", OSK_AS_A "hagraven", 0, 0,
     OSK_AS_CR("hagraven", "idle.hkx", "walkforward.hkx", OSK_AS_P("hagraven", "runforward.hkx"), OSK_AS_P("hagraven", "turnl90loop.hkx"),
               OSK_AS_P("hagraven", "turnr90loop.hkx"), OSK_AS_P("hagraven", "attackl.hkx"), OSK_AS_P("hagraven", "attackr.hkx"),
               OSK_AS_P("hagraven", "staggersmall.hkx"), OSK_AS_P("hagraven", "recoill.hkx"), 0), 0},
    {OSK_AS_A "spriggan/character assets/skeleton.hkx", 0, "Spriggan.txt", OSK_AS_A "spriggan", 0, 0,
     OSK_AS_CR("spriggan", "mt_idle.hkx", "walkforward.hkx", OSK_AS_P("spriggan", "runforward.hkx"),
               OSK_AS_P("spriggan", "turnloopinglcombat.hkx"), OSK_AS_P("spriggan", "turnloopingrcombat.hkx"),
               OSK_AS_P("spriggan", "attackleft1.hkx"), OSK_AS_P("spriggan", "attackright1.hkx"),
               OSK_AS_P("spriggan", "staggerback_small.hkx"), OSK_AS_P("spriggan", "recoill.hkx"), OSK_AS_P("spriggan", "death.hkx")), 0},
    {OSK_AS_A "werewolfbeast/character assets/skeleton.hkx", 0, "WerewolfBeastProject.txt", OSK_AS_A "werewolfbeast", 0, 0,
     OSK_AS_CR("werewolfbeast", "ww_idlebase.hkx", "ww_walkforward.hkx", OSK_AS_P("werewolfbeast", "ww_runforward.hkx"),
               0, 0, /* ww_turn*.hkx are 210-track paired clips */
               OSK_AS_P("werewolfbeast", "ww_attackleft.hkx"), OSK_AS_P("werewolfbeast", "ww_attackright.hkx"),
               OSK_AS_P("werewolfbeast", "ww_staggersmalll.hkx"), OSK_AS_P("werewolfbeast", "ww_staggermedium.hkx"),
               OSK_AS_P("werewolfbeast", "ww_deathtemp.hkx")), 0},
    /* ---- dwarven automatons ---- */
    {OSK_AS_A "dwarvenspider/character assets/skeleton.hkx", 0, "DwarvenSpiderCenturionProject.txt", OSK_AS_A "dwarvenspider", 0, 0,
     OSK_AS_CR("dwarvenspider", "mainidle.hkx", "forward_walk.hkx", OSK_AS_P("dwarvenspider", "forward_run.hkx"),
               OSK_AS_P("dwarvenspider", "turnleft.hkx"), 0, OSK_AS_P("dwarvenspider", "attackrightstab.hkx"),
               OSK_AS_P("dwarvenspider", "attackleftside.hkx"), OSK_AS_P("dwarvenspider", "stagger_small.hkx"),
               OSK_AS_P("dwarvenspider", "recoil_stab.hkx"), 0), 0},
    {OSK_AS_A "dwarvenspherecenturion/character assets/skeleton.hkx", 0, "SphereCenturion.txt", OSK_AS_A "dwarvenspherecenturion", 0, 0,
     OSK_AS_CR("dwarvenspherecenturion", "mt_idle.hkx", "mt_forward.hkx", OSK_AS_P("dwarvenspherecenturion", "mt_fastforward.hkx"),
               OSK_AS_P("dwarvenspherecenturion", "mt_turnleft.hkx"), OSK_AS_P("dwarvenspherecenturion", "mt_turnright.hkx"),
               OSK_AS_P("dwarvenspherecenturion", "h2h_attackslash.hkx"), OSK_AS_P("dwarvenspherecenturion", "h2h_attackchop.hkx"),
               OSK_AS_P("dwarvenspherecenturion", "combat_staggerlight.hkx"), OSK_AS_P("dwarvenspherecenturion", "h2h_recoil.hkx"), 0), 0},
    {OSK_AS_A "dwarvensteamcenturion/character assets/skeleton.hkx", 0, "SteamProject.txt", OSK_AS_A "dwarvensteamcenturion", 0, 0,
     OSK_AS_CR("dwarvensteamcenturion", "mtidle.hkx", "mtforward.hkx", OSK_AS_P("dwarvensteamcenturion", "mtfastforward.hkx"),
               OSK_AS_P("dwarvensteamcenturion", "mtturnleft90.hkx"), OSK_AS_P("dwarvensteamcenturion", "mtturnright90.hkx"),
               OSK_AS_P("dwarvensteamcenturion", "h2hattackleftchop.hkx"), OSK_AS_P("dwarvensteamcenturion", "h2hattackleftslash.hkx"),
               OSK_AS_P("dwarvensteamcenturion", "stagger_light.hkx"), OSK_AS_P("dwarvensteamcenturion", "h2hrecoilleft.hkx"),
               OSK_AS_P("dwarvensteamcenturion", "death.hkx")), 0},
    /* ---- spirits, atronachs ---- */
    {OSK_AS_A "icewraith/character assets/skeleton.hkx", 0, "IceWraithProject.txt", OSK_AS_A "icewraith", 0, 0,
     OSK_AS_CR("icewraith", "idle.hkx", "runf.hkx", OSK_AS_P("icewraith", "runf.hkx"), 0, 0, OSK_AS_P("icewraith", "attack_new.hkx"), 0,
               OSK_AS_P("icewraith", "stagger.hkx"), OSK_AS_P("icewraith", "recoil.hkx"), 0), OSK_ASET_FLOAT},
    {OSK_AS_A "witchlight/character assets/skeleton.hkx", 0, "WitchlightProject.txt", OSK_AS_A "witchlight", 0, 0,
     OSK_AS_CR("witchlight", "mt_idle.hkx", "walkf.hkx", 0, 0, 0, OSK_AS_P("witchlight", "attack1.hkx"), 0,
               OSK_AS_P("witchlight", "stagger.hkx"), OSK_AS_P("witchlight", "recoil.hkx"), 0), OSK_ASET_FLOAT},
    {OSK_AS_A "wisp/character assets/skeleton.hkx", 0, "WispProject.txt", OSK_AS_A "wisp", 0, 0,
     OSK_AS_CR("wisp", "mt_idle.hkx", "walkf.hkx", OSK_AS_P("wisp", "combat_runf.hkx"), OSK_AS_P("wisp", "turnl.hkx"),
               OSK_AS_P("wisp", "turnr.hkx"), OSK_AS_P("wisp", "attack1.hkx"), OSK_AS_P("wisp", "attack2.hkx"),
               OSK_AS_P("wisp", "stagger_small.hkx"), OSK_AS_P("wisp", "recoil_attack1.hkx"), OSK_AS_P("wisp", "spinningdeath.hkx")),
     OSK_ASET_FLOAT},
    {OSK_AS_A "dragonpriest/character assets/skeleton.hkx", 0, "Dragon_Priest.txt", OSK_AS_A "dragonpriest", 0, 0,
     OSK_AS_CR("dragonpriest", "mt_idle.hkx", "mt_walk_f.hkx", OSK_AS_P("dragonpriest", "mt_run_f.hkx"), 0, 0,
               OSK_AS_P("dragonpriest", "mag_rh_ff_r_release.hkx"), 0, OSK_AS_P("dragonpriest", "mt_stagger_b_small.hkx"), 0,
               OSK_AS_P("dragonpriest", "deathpose.hkx")), OSK_ASET_FLOAT},
    {OSK_AS_A "atronachfrost/character assets/skeleton.hkx", 0, "AtronachFrostProject.txt", OSK_AS_A "atronachfrost", 0, 0,
     OSK_AS_CR("atronachfrost", "idle.hkx", "walkf.hkx", OSK_AS_P("atronachfrost", "runf.hkx"), OSK_AS_P("atronachfrost", "turnl_90.hkx"),
               OSK_AS_P("atronachfrost", "turnr_90.hkx"), OSK_AS_P("atronachfrost", "attack_l1.hkx"),
               OSK_AS_P("atronachfrost", "attack_r1.hkx"), OSK_AS_P("atronachfrost", "stagger_small.hkx"),
               OSK_AS_P("atronachfrost", "recoil_l1.hkx"), 0), 0},
    {OSK_AS_A "atronachflame/character assets/skeleton.hkx", 0, "AtronachFlame.txt", OSK_AS_A "atronachflame", 0, 0,
     OSK_AS_CR("atronachflame", "mt_idle.hkx", "walkforward.hkx", OSK_AS_P("atronachflame", "runforward.hkx"),
               OSK_AS_P("atronachflame", "turnloopingl.hkx"), 0, OSK_AS_P("atronachflame", "attackleft1.hkx"),
               OSK_AS_P("atronachflame", "attackright1.hkx"), OSK_AS_P("atronachflame", "staggerb_small.hkx"),
               OSK_AS_P("atronachflame", "recoilleft1.hkx"), OSK_AS_P("atronachflame", "death.hkx")), 0},
    /* the storm atronach has no locomotion clips (it glides): idle doubles as walk */
    {OSK_AS_A "atronachstorm/character assets/skeleton.hkx", 0, "AtronachStormProject.txt", OSK_AS_A "atronachstorm", 0, 0,
     OSK_AS_CR("atronachstorm", "idle.hkx", "idle.hkx", 0, 0, 0, OSK_AS_P("atronachstorm", "attack_l1.hkx"),
               OSK_AS_P("atronachstorm", "attack_r1.hkx"), OSK_AS_P("atronachstorm", "stagger_small.hkx"),
               OSK_AS_P("atronachstorm", "recoill.hkx"), 0), 0},
    /* ---- dragons (T-INTROVIS airborne locomotion; T-CHARS4 ground fight, breath, death) ---- */
    {OSK_AS_A "dragon/character assets/skeleton.hkx", 0, "DragonProject.txt", OSK_AS_A "dragon", 0, 0,
     {OSK_AS_P("dragon", "mtidle_hover.hkx"), OSK_AS_P("dragon", "ground_combatidle.hkx"), 0},
     {OSK_AS_P("dragon", "mtforward_glide.hkx"), OSK_AS_P("dragon", "mtforwardground.hkx"), 0},
     {OSK_AS_P("dragon", "mtfastforward_flap.hkx"), 0}, OSK_AS_P("dragon", "mtflighthoverturnleft90.hkx"),
     OSK_AS_P("dragon", "mtflighthoverturnright90.hkx"), {OSK_AS_P("dragon", "ground_bite.hkx"), 0},
     {OSK_AS_P("dragon", "mtidle_hover_staggerlight.hkx"), 0}, {OSK_AS_P("dragon", "ground_bleedoutenter.hkx"), 0},
     OSK_ASET_FLYING | OSK_ASET_DRAGON},
};
#define OSK_ANIM_SET_COUNT ((unsigned)(sizeof kOskAnimSets / sizeof kOskAnimSets[0]))

/* Fighting with a weapon in hand, per folder of skeletons: for a one-handed weapon, a two-handed one and a bow each the
 * idle, walk, run, two attacks (a bow: the draw, the shot) and the draw from the sheath. 0 = none: the set's own walk, run
 * or attack. Without the idle that kind of weapon stays put away. */
enum { OSK_ARM_KINDS = 3, OSK_ARM_CLIPS = 6 };
typedef struct OskArmSetDesc {
    const char *dir;                                /* what OskAnimSetDesc.skeleton starts with */
    const char *clip[OSK_ARM_KINDS * OSK_ARM_CLIPS];
    unsigned char built_in;                         /* the weapon is a part of it: nothing to draw, or to find on its body */
} OskArmSetDesc;
static const OskArmSetDesc kOskArmSets[] = {
    {OSK_AS_A "character/",
     {OSK_AS_H "1hm_idle.hkx", OSK_AS_H "1hm_walkforward.hkx", OSK_AS_H "1hm_runforward.hkx", OSK_AS_H "1hm_attackright.hkx",
      OSK_AS_H "1hm_attackleft.hkx", OSK_AS_H "1hm_equip.hkx",
      OSK_AS_H "2hm_idle.hkx", OSK_AS_H "2hm_walkforward.hkx", OSK_AS_H "2hm_runforward.hkx", OSK_AS_H "2hm_attackright.hkx",
      OSK_AS_H "2hm_attackleft.hkx", OSK_AS_H "2hw_equip.hkx",
      OSK_AS_H "bow_idleheld.hkx", OSK_AS_H "bow_walkforward.hkx", OSK_AS_H "bow_runforward.hkx", OSK_AS_H "bow_drawlight.hkx",
      OSK_AS_H "bow_release.hkx", OSK_AS_H "bow_equip.hkx"}, 0},
    {OSK_AS_A "draugr/", /* and the skeletons */
     {OSK_AS_D "1hmidle.hkx", OSK_AS_D "1hmforward.hkx", OSK_AS_D "1hmfastforward.hkx", OSK_AS_D "1hmattacka.hkx",
      OSK_AS_D "1hmattackf.hkx", OSK_AS_D "1hmequip.hkx",
      OSK_AS_D "2hmidle.hkx", OSK_AS_D "2hmforward.hkx", OSK_AS_D "2hmfastforward.hkx", OSK_AS_D "2hmattacka.hkx",
      OSK_AS_D "2hmattackc.hkx", OSK_AS_D "_2hmequipaxe.hkx",
      OSK_AS_D "bowidle.hkx", OSK_AS_D "bowforward.hkx", OSK_AS_D "bowfastforward.hkx", OSK_AS_D "bow_draw.hkx",
      OSK_AS_D "bowrelease.hkx", OSK_AS_D "bow_equip.hkx"}, 0},
    {OSK_AS_A "falmer/",
     {OSK_AS_P("falmer", "1hmidle.hkx"), 0, 0, OSK_AS_P("falmer", "1hm_attack1.hkx"), OSK_AS_P("falmer", "1hm_attack2.hkx"),
      OSK_AS_P("falmer", "1hmequip.hkx"),
      0, 0, 0, 0, 0, 0,
      OSK_AS_P("falmer", "bowidle.hkx"), OSK_AS_P("falmer", "bowwalkforward.hkx"), 0, OSK_AS_P("falmer", "bowdraw.hkx"),
      OSK_AS_P("falmer", "bowdrawnrelease.hkx"), OSK_AS_P("falmer", "bowequip.hkx")}, 0},
    {OSK_AS_A "giant/", /* the club */
     {0, 0, 0, 0, 0, 0,
      OSK_AS_P("giant", "combatidle.hkx"), OSK_AS_P("giant", "combatwalkforward.hkx"), OSK_AS_P("giant", "runforward.hkx"),
      OSK_AS_P("giant", "attack1.hkx"), OSK_AS_P("giant", "attack2.hkx"), OSK_AS_P("giant", "equip.hkx"),
      0, 0, 0, 0, 0, 0}, 0},
    {OSK_AS_A "dwarvenspherecenturion/", /* the crossbow in its arm */
     {0, 0, 0, 0, 0, 0,
      0, 0, 0, 0, 0, 0,
      OSK_AS_P("dwarvenspherecenturion", "ranged_drawnidle.hkx"), OSK_AS_P("dwarvenspherecenturion", "ranged_drawnforward.hkx"), 0,
      OSK_AS_P("dwarvenspherecenturion", "ranged_draw.hkx"), OSK_AS_P("dwarvenspherecenturion", "ranged_release.hkx"),
      OSK_AS_P("dwarvenspherecenturion", "ranged_equip.hkx")}, 1},
};
#define OSK_ARM_SET_COUNT ((unsigned)(sizeof kOskArmSets / sizeof kOskArmSets[0]))
/* The row for a skeleton, NULL = it fights without a weapon in hand. */
static inline const OskArmSetDesc *osk_arm_set(const char *skeleton) {
    for (unsigned i = 0; i < OSK_ARM_SET_COUNT; i++) {
        const char *a = kOskArmSets[i].dir, *b = skeleton;
        while (*a && *a == *b) a++, b++;
        if (!*a) return &kOskArmSets[i];
    }
    return 0;
}

/* Dragon clips beyond the set table (engine/actor dragon state machine; all converted by the dragon/ wildcard). */
#define OSK_DRAGON_CLIP_GROUND_IDLE OSK_AS_P("dragon", "ground_combatidle.hkx")
#define OSK_DRAGON_CLIP_GROUND_WALK OSK_AS_P("dragon", "mtforwardground.hkx")
#define OSK_DRAGON_CLIP_LAND OSK_AS_P("dragon", "mtlandvertical.hkx")
#define OSK_DRAGON_CLIP_TAKEOFF OSK_AS_P("dragon", "mttakeoffvertical.hkx")
#define OSK_DRAGON_CLIP_INHALE OSK_AS_P("dragon", "ground_inhale.hkx")
#define OSK_DRAGON_CLIP_BREATH OSK_AS_P("dragon", "ground_exhalefirebreath.hkx")
#define OSK_DRAGON_CLIP_HOVER_INHALE OSK_AS_P("dragon", "shout_hoverinhale.hkx")
#define OSK_DRAGON_CLIP_HOVER_BREATH OSK_AS_P("dragon", "shout_hoverexhaleflame.hkx")
#define OSK_DRAGON_CLIP_TAILWHIP OSK_AS_P("dragon", "ground_tailwhip.hkx")
#define OSK_DRAGON_CLIP_PERCH OSK_AS_P("dragon", "special_perchtoweridle.hkx")
#define OSK_DRAGON_CLIP_PERCH_ROAR OSK_AS_P("dragon", "special_perchalduintowerroar.hkx")
#define OSK_DRAGON_CLIP_PERCH_LAND OSK_AS_P("dragon", "mtlandvertical_tower.hkx")
#define OSK_DRAGON_CLIP_PERCH_LEAVE OSK_AS_P("dragon", "mttakeoffvertical_tower.hkx")
#define OSK_DRAGON_CLIP_HOLE OSK_AS_P("dragon", "special_alduintoweridle.hkx")
#define OSK_DRAGON_CLIP_HOLE_LAND OSK_AS_P("dragon", "special_alduintowerapproach.hkx")
#define OSK_DRAGON_CLIP_HOLE_BITE OSK_AS_P("dragon", "special_alduintowersmashbite.hkx")
#define OSK_DRAGON_CLIP_HOLE_INHALE OSK_AS_P("dragon", "special_alduintowerinhale.hkx")
#define OSK_DRAGON_CLIP_HOLE_BREATH OSK_AS_P("dragon", "special_alduintowerexhale.hkx")
#define OSK_DRAGON_CLIP_HOLE_LEAVE OSK_AS_P("dragon", "mttakeoff_towerattack.hkx")
#define OSK_DRAGON_CLIP_FLY_INHALE OSK_AS_P("dragon", "shout_flightinhale.hkx")
#define OSK_DRAGON_CLIP_FLY_BREATH OSK_AS_P("dragon", "shout_flightexhaleflame.hkx")
#define OSK_DRAGON_CLIP_APPROACH OSK_AS_P("dragon", "mtland45approach.hkx")
/* a wall or rock perch (DragonPerchRockL02: Helgen's walls, issue #4) */
#define OSK_DRAGON_CLIP_ROCK_IDLE OSK_AS_P("dragon", "special_perchrockl02idle.hkx")
#define OSK_DRAGON_CLIP_ROCK_LAND OSK_AS_P("dragon", "mtlandvertical_rockl02.hkx")
#define OSK_DRAGON_CLIP_ROCK_LEAVE OSK_AS_P("dragon", "mttakeoffvertical_rockl02.hkx")
#define OSK_DRAGON_CLIP_ROCK_INHALE OSK_AS_P("dragon", "shout_rockl02inhale.hkx")
#define OSK_DRAGON_CLIP_ROCK_FLAME OSK_AS_P("dragon", "shout_rockl02exhaleflame.hkx")
/* a word wall perch (DragonPerchWordwall); the game has no word wall idle of its own: the generic perch idle */
#define OSK_DRAGON_CLIP_WALL_IDLE OSK_AS_P("dragon", "special_perchidle.hkx")
#define OSK_DRAGON_CLIP_WALL_LAND OSK_AS_P("dragon", "mtlandvertical_wordwall.hkx")
#define OSK_DRAGON_CLIP_WALL_LEAVE OSK_AS_P("dragon", "mttakeoffvertical_wordwall.hkx")
#define OSK_DRAGON_CLIP_WALL_INHALE OSK_AS_P("dragon", "shout_wordwallinhale.hkx")
#define OSK_DRAGON_CLIP_WALL_FLAME OSK_AS_P("dragon", "shout_wordwallexhaleflame.hkx")
/* issue #4: a shout from a tower perch (DragonPerchTower: Helgen's keep top, scene C's wall), the behaviour graph's
 * ST_Perch_Tower_Shout: inhale, then the exhale (the flame exhale for every shout but a fireball; Voice_SpellFire_Event at
 * 0.333 s). The roar (special_perchalduintowerroar) is a state of its own that MQ101 never asks for. */
#define OSK_DRAGON_CLIP_TOWER_INHALE OSK_AS_P("dragon", "shout_towerinhale.hkx")
#define OSK_DRAGON_CLIP_TOWER_FLAME OSK_AS_P("dragon", "shout_towerexhaleflame.hkx")
#define OSK_DRAGON_CLIP_CRASH_FALL OSK_AS_P("dragon", "mtland_crashlongapproach.hkx")
#define OSK_DRAGON_CLIP_CRASH OSK_AS_P("dragon", "mtland_crashlong.hkx")
#define OSK_DRAGON_CLIP_CRASH_UP OSK_AS_P("dragon", "mtland_crashlonggetup.hkx")
#define OSK_DRAGON_CLIP_DEATH_AIR OSK_AS_P("dragon", "mtdeathintro.hkx")
#define OSK_DRAGON_CLIP_BLEEDOUT OSK_AS_P("dragon", "ground_bleedoutidle.hkx")

#ifdef __cplusplus
}
#endif

#endif
