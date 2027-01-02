/* Placed things that a Havok behaviour moves and no clip of their NIF does (the model's 'PCLP' row names the project, a
 * 'DRAN' row exists only for what opens and closes): puzzle pillars, the rings, base and keyhole of a claw door, spear,
 * blade, wall and ram traps, upright sarcophagi, turning doors, levers. Here is what their graphs do, as a description of the
 * motion: an axis, a pivot, how far at equal steps of time, and the events the graph raises on the way, under the names of
 * the events that start it. osk_prop_havok_build makes the OSPA payload (osk/world_prop.h) that engine/world plays.
 *
 * Every sequence is absolute (a step of a pillar starts at the side it is for), so a save only needs the name of the last one.
 * "Name@Last" is `Name` for a thing that stands at the end of `Last`: a ring sinks as it was turned.
 * OSK_PROP_HAVOK_REST: how it stands before anything was played, for models that lie otherwise in their NIF (a spear is drawn
 * sprung in it, and waits under the floor; a puzzle door has the claw in it). Header only, no state. */
#ifndef OSK_WORLD_PROP_HAVOK_H
#define OSK_WORLD_PROP_HAVOK_H

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include <osk/hash.h>
#include <osk/world_prop.h>

#define OSK_PROP_HAVOK_REST OSK_PROP_REST
#define OSK_PROP_HAVOK_LOOP "Loop" /* an event of that name goes on to the sequence of that name, by itself (or to the one that goes round, whatever it is called) */

typedef struct OskPropHavokCurve { u8 n, linear; f32 v[17]; } OskPropHavokCurve; /* at equal steps of the sequence's time */
typedef struct OskPropHavokEvent { f32 at; const char *name; } OskPropHavokEvent; /* at < 0: from the end */
typedef struct OskPropHavokSeq {
    const char *name;
    f32 seconds;
    f32 deg0, deg;                             /* turned by deg0 + deg * turn(t); without a curve by deg0 */
    const OskPropHavokCurve *turn, *y, *z;     /* y, z: units along these axes of the model, on top */
    OskPropHavokEvent ev[4];
    u8 loop;                                   /* 1 = over and over; 2 = the last: the graph has no way on from it */
} OskPropHavokSeq;
typedef struct OskPropHavok {
    const char *word;                          /* in the path of the project, which is below a folder of that name */
    u8 axis;                                   /* 0 x, 1 y, 2 z */
    f32 pivot[3];
    const OskPropHavokSeq *seq;
    u32 count;
} OskPropHavok;

/* ---- the curves */
static const OskPropHavokCurve kPhEase = {9, 0, {0.f, .025f, .13f, .321f, .547f, .757f, .916f, .981f, 1.f}};          /* a pillar's step */
static const OskPropHavokCurve kPhRing = {9, 0, {0.f, -.016f, .17f, .38f, .56f, .71f, .84f, .965f, 1.f}};              /* a ring's */
static const OskPropHavokCurve kPhSink = {9, 0, {0.f, -3.f, -7.8f, -59.2f, -135.5f, -191.2f, -205.6f, -213.8f, -232.54f}}; /* a claw door goes down */
static const OskPropHavokCurve kPhKey = {9, 0, {0.f, 0.f, 0.f, 0.f, 0.f, 14.4f, -11.1f, 0.f, 0.f}};
static const OskPropHavokCurve kPhBlood = {9, 0, {0.f, -.013f, .08f, .26f, .485f, .715f, .9f, 1.015f, 1.f}};
static const OskPropHavokCurve kPhLine = {2, 1, {0.f, 1.f}};
static const OskPropHavokCurve kPhBlade = {9, 0, {0.f, 5.6f, 56.5f, 100.3f, 108.6f, 100.5f, 56.6f, 6.8f, 0.f}};
static const OskPropHavokCurve kPhSpearDown = {2, 1, {-390.95f, -390.95f}};
static const OskPropHavokCurve kPhSpear = {14, 1, {-390.95f, -258.2f, -262.2f, -262.3f, -262.4f, -250.8f, -128.7f, -10.3f, -.3f, -.1f, -24.f, -123.7f, -259.8f, -390.95f}};
static const OskPropHavokCurve kPhRam = {17, 0, {0.f, 9.7f, 33.7f, 66.7f, 101.8f, 132.3f, 153.8f, 161.5f, 163.f, 156.f, 137.5f, 111.1f, 81.4f, 51.8f, 25.5f, 7.f, 0.f}};
static const OskPropHavokCurve kPhRamOnce = {17, 0, {0.f, 6.6f, 53.9f, 124.1f, 160.3f, 159.9f, 132.7f, 89.5f, 46.7f, 27.4f, 28.4f, 32.1f, 27.8f, 19.9f, 16.4f, 10.8f, 0.f}};
static const OskPropHavokCurve kPhWall90 = {9, 0, {0.f, 10.6f, 32.5f, 57.9f, 78.1f, 84.9f, 83.2f, 83.2f, 84.8f}};
static const OskPropHavokCurve kPhWall180 = {9, 0, {0.f, 26.4f, 75.4f, 145.8f, 174.1f, 171.9f, 173.2f, 173.7f, 173.4f}};
static const OskPropHavokCurve kPhWall270 = {9, 0, {0.f, 60.7f, 133.3f, 242.5f, 269.3f, 269.6f, 270.1f, 270.2f, 270.1f}};
static const OskPropHavokCurve kPhWall90Half = {9, 0, {22.5f, 38.5f, 55.f, 70.6f, 81.f, 84.f, 83.f, 83.2f, 84.8f}};
static const OskPropHavokCurve kPhWall180Half = {9, 0, {22.5f, 43.1f, 74.9f, 144.8f, 174.1f, 171.9f, 173.2f, 173.7f, 173.4f}};
static const OskPropHavokCurve kPhWall270Half = {9, 0, {22.5f, 69.f, 132.2f, 241.8f, 269.3f, 269.6f, 270.1f, 270.2f, 270.1f}};
static const OskPropHavokCurve kPhWallBack = {9, 0, {0.f, .03f, .11f, .228f, .376f, .54f, .706f, .862f, 1.f}};
static const OskPropHavokCurve kPhLid = {13, 0, {0.f, .2f, .7f, 1.8f, 4.8f, 10.7f, 22.5f, 42.6f, 77.3f, 86.5f, 89.1f, 89.8f, 90.f}};
static const OskPropHavokCurve kPhLidY = {13, 0, {0.f, -.1f, -.1f, -.2f, -.8f, -3.9f, -7.5f, -2.5f, 11.1f, 21.4f, 28.2f, 29.1f, 29.1f}};
static const OskPropHavokCurve kPhLidZ = {13, 0, {0.f, -.3f, .7f, -1.4f, .6f, 4.4f, 13.6f, 25.2f, 35.9f, 37.3f, 37.2f, 37.1f, 37.1f}};
static const OskPropHavokCurve kPhFull = {17, 0, {0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f, .003f, .042f, .24f, .735f, .998f, 1.f, 1.f, 1.f, 1.f}}; /* a lever, with the arm that reaches for it */
static const OskPropHavokCurve kPhFullOnly = {9, 0, {0.f, .029f, .187f, .62f, .945f, .998f, 1.f, 1.f, 1.f}}; /* ... from where its graph begins it: without the arm */
static const OskPropHavokCurve kPhFast = {9, 0, {0.f, .013f, .06f, .14f, .25f, .39f, .564f, .767f, 1.f}};
static const OskPropHavokCurve kPhPush = {17, 0, {0.f, 0.f, 0.f, 0.f, 0.f, 0.f, .4f, 8.f, 31.9f, 88.7f, 90.3f, 84.3f, 68.2f, 46.8f, 25.1f, 7.9f, 0.f}};
static const OskPropHavokCurve kPhPushOnly = {17, 0, {0.f, 2.3f, 7.2f, 21.f, 43.f, 80.f, 89.7f, 89.6f, 85.5f, 77.f, 66.f, 52.3f, 38.f, 24.2f, 13.f, 5.1f, 0.f}}; /* the player's, from 1.4 seconds into it */

/* ---- the graphs */
#define PH_S(x) "SoundPlay." x
#define PH_STEPS(s, curve, snd, at, sa) \
    {"Trigger01", s, 0.f, 120.f, curve, NULL, NULL, {{sa, snd}, {at, "Turned01"}}, 0}, {"Trigger02", s, 120.f, 120.f, curve, NULL, NULL, {{sa, snd}, {at, "Turned02"}}, 0}, \
    {"Trigger03", s, 240.f, 120.f, curve, NULL, NULL, {{sa, snd}, {at, "Turned03"}}, 0}, {"StartState01", 0.f, 0.f, 0.f, NULL, NULL, NULL, {{0.f, NULL}}, 0}, \
    {"StartState02", 0.f, 120.f, 0.f, NULL, NULL, NULL, {{0.f, NULL}}, 0}, {"StartState03", 0.f, 240.f, 0.f, NULL, NULL, NULL, {{0.f, NULL}}, 0}
static const OskPropHavokSeq kPhPillarSeq[] = {PH_STEPS(1.f, &kPhEase, PH_S("OBJNordicPuzzlePillar"), -0.f, 0.f)};
/* (a ring pressed while the door goes down has no way out of "Open": it would come back up and stand in the way) */
#define PH_DOWN(last, deg0) {"Open" last, 17.933f, deg0, 0.f, NULL, NULL, &kPhSink, {{0.f, NULL}}, 2}
static const OskPropHavokSeq kPhRingSeq[] = {PH_STEPS(4.f, &kPhRing, PH_S("DRSRuinsPuzzleRingTurn"), 3.f, .333f), PH_DOWN("", 0.f),
    PH_DOWN("@Trigger01", 120.f), PH_DOWN("@StartState02", 120.f), PH_DOWN("@Trigger02", 240.f), PH_DOWN("@StartState03", 240.f)};
#define PH_REST {OSK_PROP_HAVOK_REST, 0.f, 0.f, 0.f, NULL, NULL, NULL, {{0.f, NULL}}, 0} /* its way is in 'PHVC': a part is hidden (only where it is: without a way there every part shows, all its lights too) */
static const OskPropHavokSeq kPhKeySeq[] = {
    PH_REST, /* (the claw is in it only while it is used) */
    {"Trigger01", 4.5f, 0.f, 1.f, &kPhKey, NULL, NULL, {{.867f, PH_S("DRSRuinsPuzzleKeyTurn")}, {-0.f, "Return"}}, 0},
    {"Open", 17.933f, 0.f, 0.f, NULL, NULL, &kPhSink, {{0.f, PH_S("DRSRuinsPuzzleOpenLPM")}, {12.f, "SoundStop.DRSRuinsPuzzleOpenLPM"}}, 2}};
static const OskPropHavokSeq kPhBaseSeq[] = {{"Open", 17.933f, 0.f, 0.f, NULL, NULL, &kPhSink, {{16.933f, PH_S("OBJNordicPuzzlePillar")}}, 2}};
static const OskPropHavokSeq kPhTurnDoorSeq[] = {
    {"RotateOpen", 2.f, 0.f, 180.f, &kPhLine, NULL, NULL, {{0.f, PH_S("DRSStoneRotatingDiscClose")}, {1.676f, PH_S("DRSStoneRotatingDiscOpen")}, {-0.f, "Done"}}, 0},
    {"RotateClosed", 2.f, 180.f, 180.f, &kPhLine, NULL, NULL, {{0.f, PH_S("DRSStoneRotatingDiscOpen")}, {1.678f, PH_S("DRSStoneRotatingDiscClose")}, {-0.f, "Done"}}, 0},
    {"RotateLeft", 24.f, 0.f, 360.f, &kPhLine, NULL, NULL, {{0.f, NULL}}, 1}, {"RotateRight", 24.f, 0.f, -360.f, &kPhLine, NULL, NULL, {{0.f, NULL}}, 1},
    {"SnapOpen", 0.f, 180.f, 0.f, NULL, NULL, NULL, {{0.f, NULL}}, 0}, {"SnapClosed", 0.f, 0.f, 0.f, NULL, NULL, NULL, {{0.f, NULL}}, 0}};
static const OskPropHavokSeq kPhBladeSeq[] = {
    {"Single", 2.3333f, 0.f, 1.f, &kPhBlade, NULL, NULL, {{0.f, PH_S("TRPBladeSwingSwing")}, {1.166f, "Apex"}, {-0.f, "Reset"}}, 0},
    {"Loop", 2.3333f, 0.f, 1.f, &kPhBlade, NULL, NULL, {{2.3f, "InWinBegin"}, {-0.f, "InWinEnd"}}, 1}, {"Reset", 0.f, 0.f, 0.f, NULL, NULL, NULL, {{0.f, NULL}}, 0}};
static const OskPropHavokSeq kPhSpearSeq[] = {
    {"Trigger01", 1.6667f, 0.f, 0.f, NULL, NULL, &kPhSpear, {{0.f, PH_S("TRPSpearIn")}, {1.5667f, PH_S("TRPSpearOut")}, {1.5667f, "Return"}, {-0.f, "TrapStart"}}, 0},
    {"Start", 0.f, 0.f, 0.f, NULL, NULL, &kPhSpearDown, {{0.f, NULL}}, 0}, {OSK_PROP_HAVOK_REST, 0.f, 0.f, 0.f, NULL, NULL, &kPhSpearDown, {{0.f, NULL}}, 0}};
static const OskPropHavokSeq kPhRamSeq[] = {
    {"Trigger", 4.8f, 0.f, -1.f, &kPhRamOnce, NULL, NULL, {{0.f, PH_S("TRPBatteringRamRelease")}, {1.651f, "BackSwing"}, {-0.f, "Reset"}}, 0},
    {"Single", 1.6667f, 0.f, -1.f, &kPhRam, NULL, NULL, {{0.f, PH_S("TRPBatteringRamRelease")}, {1.651f, "BackSwing"}, {-0.f, "Reset"}}, 0},
    {"Reset", 0.f, 0.f, 0.f, NULL, NULL, NULL, {{0.f, "Off"}}, 0}};
#define PH_WALL(deg, sf, sh, sb, full, half, end) \
    {deg "For", sf, 0.f, -1.f, full, NULL, NULL, {{0.f, PH_S("TRPSwingGrateSwingLPMSD")}, {.34f * sf + .16f, "SoundStop.TRPSwingGrateSwingLPMSD"}, {-0.f, "Trans"}, {-0.f, "Done"}}, 0}, \
    {deg "Half", sh, 0.f, -1.f, half, NULL, NULL, {{0.f, PH_S("TRPSwingGrateSwingLPMSD")}, {.34f * sh + .16f, "SoundStop.TRPSwingGrateSwingLPMSD"}, {-0.f, "TransHalf"}, {-0.f, "Done"}}, 0}, \
    {deg "Back", sb, -(end), (end) - 22.5f, &kPhWallBack, NULL, NULL, {{0.f, PH_S("TRPSwingGrateRetractLPMSD")}, {-0.f, "SoundStop.TRPSwingGrateRetractLPMSD"}, {-0.f, "TransStop"}, {-0.f, "Done"}}, 0}, \
    {deg "End", 0.f, -(end), 0.f, NULL, NULL, NULL, {{0.f, NULL}}, 0}
static const OskPropHavokSeq kPhWallSeq[] = {PH_WALL("90", .625f, .625f, 1.5f, &kPhWall90, &kPhWall90Half, 84.8f), PH_WALL("180", 1.25f, 1.4286f, 2.f, &kPhWall180, &kPhWall180Half, 173.4f),
    PH_WALL("270", 1.875f, 2.1429f, 2.5f, &kPhWall270, &kPhWall270Half, 270.1f), {"Rearm", .3333f, -22.5f, 22.5f, &kPhLine, NULL, NULL, {{-0.f, "Done"}, {-0.f, "TransStart"}}, 0},
    {"HardReset", 0.f, 0.f, 0.f, NULL, NULL, NULL, {{0.f, NULL}}, 0}};
static const OskPropHavokSeq kPhLidSeq[] = {
    {"OpenStart", 1.6667f, 0.f, -1.f, &kPhLid, &kPhLidY, &kPhLidZ, {{0.f, PH_S("OBJVerticalSarcophagusOpen")}, {-0.f, "Return"}}, 0},
    {"SnapClosed", 0.f, 0.f, 0.f, NULL, NULL, NULL, {{0.f, NULL}}, 0}};
/* Its graph plays every clip twice as fast, and the player's pull from 2.8 seconds into the clip: no arm reaches for it. */
#define PH_LEVER(at) \
    {"FullPull", 1.5333f, -45.f, 90.f, &kPhFullOnly, NULL, NULL, {{.009f, PH_S("OBJLeverNordic02Return")}, {at, "FullPulledDown"}}, 0}, \
    {"FullPush", 1.5333f, 45.f, -90.f, &kPhFullOnly, NULL, NULL, {{.011f, PH_S("OBJLeverNordic02Pull")}, {at, "FullPushedUp"}}, 0}, \
    {"NPCPull", 2.9333f, -45.f, 90.f, &kPhFull, NULL, NULL, {{1.418f, PH_S("OBJLeverNordic02Return")}, {-0.f, "FullPulledDown"}}, 0}, \
    {"NPCPush", 2.9333f, 45.f, -90.f, &kPhFull, NULL, NULL, {{1.413f, PH_S("OBJLeverNordic02Pull")}, {-0.f, "FullPushedUp"}}, 0}, \
    {"PullDown", .3333f, 0.f, 45.f, &kPhFast, NULL, NULL, {{0.f, PH_S("OBJLeverNordic01Pull")}, {-0.f, "Pulled"}}, 0}, \
    {"PushDown", .3333f, 0.f, -45.f, &kPhFast, NULL, NULL, {{0.f, PH_S("OBJLeverNordic01Pull")}, {-0.f, "Pushed"}}, 0}, \
    {"PullUp", .3333f, 45.f, -45.f, &kPhFast, NULL, NULL, {{0.f, PH_S("OBJLeverNordic01Return")}, {-0.f, "UnPulled"}}, 0}, \
    {"PushUp", .3333f, -45.f, 45.f, &kPhFast, NULL, NULL, {{0.f, PH_S("OBJLeverNordic01Return")}, {-0.f, "UnPushed"}}, 0}, \
    {"PulledPosition", 0.f, 45.f, 0.f, NULL, NULL, NULL, {{0.f, NULL}}, 0}, {"PullPosition", 0.f, 45.f, 0.f, NULL, NULL, NULL, {{0.f, NULL}}, 0}, \
    {"PushedPosition", 0.f, -45.f, 0.f, NULL, NULL, NULL, {{0.f, NULL}}, 0}, {"PushPosition", 0.f, -45.f, 0.f, NULL, NULL, NULL, {{0.f, NULL}}, 0}, \
    {"MidPosition", 0.f, 0.f, 0.f, NULL, NULL, NULL, {{0.f, NULL}}, 0}, \
    {OSK_PROP_HAVOK_REST, 0.f, 45.f, 0.f, NULL, NULL, NULL, {{0.f, NULL}}, 0} /* its graph starts pulled down */
static const OskPropHavokSeq kPhLeverSeq[] = {PH_LEVER(.883f)};
static const OskPropHavokSeq kPhPushSeq[] = {
    {"LeverPushStart", 4.f, 0.f, -1.f, &kPhPush, NULL, NULL, {{2.155f, "ObjectActivated"}, {-0.f, "LeverPushReset"}}, 0},
    {"Lever_PlayerPush", 2.6f, 0.f, -1.f, &kPhPushOnly, NULL, NULL, {{.755f, "ObjectActivated"}, {-0.f, "LeverPushReset"}}, 0}};
#define PH_BLOOD(snd) { \
    {"Ring01Rotate01", 2.3333f, 0.f, -90.f, &kPhBlood, NULL, NULL, {{0.f, snd}, {-0.f, "Trans01"}}, 0}, {"Ring01Rotate02", 2.3333f, -90.f, -90.f, &kPhBlood, NULL, NULL, {{0.f, snd}, {-0.f, "Trans02"}}, 0}, \
    {"Ring01Rotate03", 2.3333f, -180.f, -90.f, &kPhBlood, NULL, NULL, {{0.f, snd}, {-0.f, "Trans03"}}, 0}, {"Ring01Rotate04", 2.3333f, -270.f, -90.f, &kPhBlood, NULL, NULL, {{0.f, snd}, {-0.f, "Trans04"}}, 0}, \
    {"StartRotate02", 0.f, -90.f, 0.f, NULL, NULL, NULL, {{0.f, NULL}}, 0}, {"StartRotate03", 0.f, -180.f, 0.f, NULL, NULL, NULL, {{0.f, NULL}}, 0}, {"StartRotate04", 0.f, -270.f, 0.f, NULL, NULL, NULL, {{0.f, NULL}}, 0}}
static const OskPropHavokSeq kPhBlood1[] = PH_BLOOD(PH_S("QSTSkyhavenBloodSeal04")), kPhBlood2[] = PH_BLOOD(PH_S("QSTSkyhavenBloodSeal03")),
                             kPhBlood3[] = PH_BLOOD(PH_S("QSTSkyhavenBloodSeal02")), kPhBlood4[] = PH_BLOOD(PH_S("QSTSkyhavenBloodSeal01"));
/* Single parts of these move: their time and events are here, their ways in 'PHVC' (osk_prop_havok_parts). */
static const OskPropHavokSeq kPhButtonSeq[] = {
    {"Open", .3333f, 0.f, 0.f, NULL, NULL, NULL, {{0.f, PH_S("QSTAstrolabeButtonOpen")}, {-0.f, "Trans01"}, {-0.f, "Done"}}, 0},
    {"Close", .3333f, 0.f, 0.f, NULL, NULL, NULL, {{0.f, PH_S("QSTAstrolabeButtonOpen")}, {-0.f, "Trans02"}, {-0.f, "Done"}}, 0},
    {"Trigger01", .4667f, 0.f, 0.f, NULL, NULL, NULL, {{0.f, PH_S("QSTAstrolabeButtonPress")}, {-0.f, "Return"}, {-0.f, "Done"}}, 0},
    {"StartOpen", 0.f, 0.f, 0.f, NULL, NULL, NULL, {{0.f, NULL}}, 0}};
#define PH_BOW(n, t) {"Trigger" n, .1667f, 0.f, 0.f, NULL, NULL, NULL, {{-0.f, "FTrans" n}}, 0}, {"Reset" n, t, 0.f, 0.f, NULL, NULL, NULL, {{-0.f, "RTrans" n}}, 0}
static const OskPropHavokSeq kPhBowSeq[] = {PH_BOW("01", .8333f), PH_BOW("02", .8333f), PH_BOW("03", .8333f), PH_BOW("All", .8333f)};
/* A Dwemer thresher: out of the floor, round (seven turns there, seven back along its rail), and down again. */
static const OskPropHavokCurve kPhUp = {2, 1, {0.f, 192.f}}, kPhIsUp = {2, 1, {192.f, 192.f}}, kPhDown = {2, 1, {192.f, 0.f}};
static const OskPropHavokCurve kPhUpStay = {14, 1, {0.f, 192.f, 192.f, 192.f, 192.f, 192.f, 192.f, 192.f, 192.f, 192.f, 192.f, 192.f, 192.f, 192.f}};
static const OskPropHavokCurve kPhRail = {14, 1, {0.f, 0.f, -76.8f, -230.4f, -384.f, -537.6f, -691.2f, -768.f, -768.f, -691.2f, -537.6f, -384.f, -230.4f, 0.f}};
static const OskPropHavokSeq kPhThresherSeq[] = {
    {"TriggerUp01", 1.f, 0.f, 0.f, NULL, NULL, &kPhUp, {{0.f, PH_S("TRPBladeThresherup")}, {-0.f, "BeginAnim"}}, 0},
    {"LoopStatic", 2.4762f, 0.f, -1440.f, &kPhLine, NULL, &kPhIsUp, {{-0.f, "EndLoop"}}, 1},
    {"Loop", 8.6667f, 0.f, -5040.f, &kPhLine, &kPhRail, &kPhIsUp, {{-0.f, "EndLoop"}}, 1},
    {"TriggerUpLoop", 8.f, 0.f, -4680.f, &kPhLine, NULL, &kPhUpStay, {{.267f, PH_S("TRPBladeThresherup")}, {.6154f, "BeginAnim"}, {-0.f, "EndLoop"}}, 0},
    {"TriggerDown01", 1.f, 0.f, 0.f, NULL, NULL, &kPhDown, {{0.f, PH_S("TRPBladeThresherdrop")}, {-0.f, "Reset"}}, 0},
    {"TriggerEndUp", 1.f, 0.f, 0.f, NULL, NULL, &kPhDown, {{0.f, PH_S("TRPBladeThresherdrop")}, {-.267f, "TransStartUp"}, {-0.f, "Reset"}}, 0},
    {"StartUp", 0.f, 0.f, 0.f, NULL, NULL, NULL, {{0.f, NULL}}, 0}};
static const OskPropHavokSeq kPhCatapultSeq[] = {
    {"Fire", 1.0333f, 0.f, 0.f, NULL, NULL, NULL, {{0.f, PH_S("OBJCatapultFire")}, {.333f, "Launch"}, {-0.f, "Trans01"}, {-0.f, "Fired"}}, 0},
    {"Reload", 1.1667f, 0.f, 0.f, NULL, NULL, NULL, {{0.f, PH_S("OBJCatapultReturn")}, {-0.f, "Trans02"}, {-0.f, "Reloaded"}}, 0},
    {"StartFired", 0.f, 0.f, 0.f, NULL, NULL, NULL, {{0.f, NULL}}, 0}};
/* What hangs held back by chains or ropes and falls when its script pushes it (ApplyHavokImpulse): the game leaves it to the
 * physics of its links. A swing of that length that dies away; `Fall` of no graph, for the models of osk_prop_hang_project. */
static const OskPropHavokCurve kPhFall = {17, 0, {0.f, 100.f, 185.f, 100.f, 30.f, 100.f, 158.f, 100.f, 55.f, 100.f, 136.f, 100.f, 75.f, 100.f, 117.f, 100.f, 100.f}};
static const OskPropHavokSeq kPhMaceSeq[] = {{"Fall", 13.6f, 0.f, -1.f, &kPhFall, NULL, NULL, {{0.f, NULL}}, 0}};
static const OskPropHavokSeq kPhSkullSeq[] = {{"Fall", 16.f, 0.f, .9f, &kPhFall, NULL, NULL, {{0.f, NULL}}, 0}};
/* Strings of bones somebody has brushed against: they clatter and swing until they hang still again. */
static const OskPropHavokCurve kPhSway = {17, 0, {0.f, 1.f, -.82f, .67f, -.54f, .43f, -.34f, .27f, -.2f, .15f, -.11f, .08f, -.05f, .03f, -.02f, .01f, 0.f}};
static const OskPropHavokSeq kPhStringSeq[] = {{"Fall", 8.8f, 0.f, 28.f, &kPhSway, NULL, NULL, {{0.f, NULL}}, 0}}, kPhStrandSeq[] = {{"Fall", 12.f, 0.f, 16.f, &kPhSway, NULL, NULL, {{0.f, NULL}}, 0}};
/* The floor of the well at the end of the Pilgrim's Path (TG09): it fades (its NIF's clips), and what one stands on sinks. */
static const OskPropHavokCurve kPhMelt = {9, 0, {0.f, -.1f, -1.9f, -11.9f, -44.f, -121.3f, -277.f, -558.f, -1024.f}}, kPhMelted = {2, 1, {-1024.f, -1024.f}};
static const OskPropHavokSeq kPhMeltSeq[] = {
    {"Open", 4.6667f, 0.f, 0.f, NULL, NULL, &kPhMelt, {{0.f, PH_S("QSTTG09NocturnalFloorDissipate")}, {3.f, "Trans01"}, {3.f, "Done"}}, 0},
    {"StartOpen", 0.f, 0.f, 0.f, NULL, NULL, &kPhMelted, {{0.f, NULL}}, 0}, {"Reset", 0.f, 0.f, 0.f, NULL, NULL, NULL, {{0.f, NULL}}, 0}};
/* Parts of these move and their models are in the paks in one piece: they stand, and take as long as it lasts. (By their
 * "Open" alone they went up whole, as a gate does: Nocturnal's pool carried who stood on it into the shaft.) */
#define PH_STILL(n, s, snd) {n, s, 0.f, 0.f, NULL, NULL, NULL, {{0.f, snd}, {-0.f, "Done"}}, 0}
#define PH_QUIET(n, s) {n, s, 0.f, 0.f, NULL, NULL, NULL, {{-0.f, "Done"}}, 0}
static const OskPropHavokSeq kPhPoolSeq[] = {{"Open", 7.3333f, 0.f, 0.f, NULL, NULL, NULL, {{.5f, PH_S("QSTTG09BirdPooOpenStereo")}, {-0.f, "Done"}}, 0}, PH_QUIET("Reset", 0.f), PH_REST};
static const OskPropHavokSeq kPhRampSeq[] = {PH_STILL("Trigger01", 1.3333f, PH_S("QSTMercerRampFall")), PH_QUIET("Reset01", 0.f)};
static const OskPropHavokSeq kPhReliquarySeq[] = {PH_QUIET("Open", 4.f), PH_QUIET("Close", 4.f), PH_REST};
static const OskPropHavokSeq kPhMaskAltarSeq[] = {PH_QUIET("Open", 1.f), PH_QUIET("Close", 1.f)}, kPhMaskBustSeq[] = {PH_QUIET("On", .1667f), PH_QUIET("Off", .1667f), PH_REST};
static const OskPropHavokSeq kPhPortSeq[] = {PH_QUIET("Open", 1.5f), PH_QUIET("Close", 1.5f)};
static const OskPropHavokSeq kPhShaftSeq[] = {PH_STILL("Trigger01", .5f, PH_S("TRPDwemerShaftCageUp")), PH_STILL("Trigger02", 3.f, PH_S("TRPDwemerShaftRotate")), PH_QUIET("Reset", 0.f)};
static const OskPropHavokSeq kPhSkullLockSeq[] = {PH_STILL("Insert", 1.3333f, PH_S("OBJSarcophagusSkullInsert")), PH_STILL("Unlock", .3333f, PH_S("OBJSarcophagusSkullUnlockA")),
    PH_STILL("Release", 1.f, PH_S("OBJSarcophagusSkullRelease")), PH_QUIET("Remove", .6667f), PH_REST};
static const OskPropHavokSeq kPhDeadBoltSeq[] = {PH_STILL("Unlock01", .5f, PH_S("OBJSarcophagusUnlockA")), PH_STILL("Unlock02", .5f, PH_S("OBJSarcophagusUnlockB")), PH_QUIET("Reset", 0.f)};
static const OskPropHavokSeq kPhRepositorySeq[] = {{"Trigger01", 9.6667f, 0.f, 0.f, NULL, NULL, NULL,
    {{0.f, PH_S("OBJDwemerRepositoryRotate")}, {3.2f, PH_S("OBJDwemerRepositorySlide")}, {6.4f, PH_S("OBJDwemerRepositoryDoor")}, {-0.f, "Done"}}, 0}, PH_QUIET("Reset01", 0.f)};
/* These have parts that are not there at first, or that are taken (the elder scroll of the lens, the amulet of Saarthal's wall).
 * A light their NIF plays beside the bones is in 'PHVC' too, and the sequence is as long as that takes to come on. */
static const OskPropHavokSeq kPhKnockSeq[] = {
    {"Insert", 2.f, 0.f, 0.f, NULL, NULL, NULL, {{0.f, PH_S("DRSStoneLabyrinthianKnock")}, {-0.f, "TransReady"}, {-0.f, "Done"}}, 0},
    PH_STILL("Open", 1.f, PH_S("DRSStoneLabyrinthianOpen")), PH_STILL("Close", 1.f, PH_S("DRSStoneLabyrinthianClose")), PH_REST};
#define PH_ROUND(n) {n, 3.8333f, 0.f, 0.f, NULL, NULL, NULL, {{-0.f, "LoopDone"}}, 1}
#define PH_LEX_OPEN(n) {n, 3.8333f, 0.f, 0.f, NULL, NULL, NULL, {{0.f, PH_S("QSTAstrolabeLexiconOpen")}, {-0.f, OSK_PROP_HAVOK_LOOP}}, 0}
#define PH_LEX_UP(n) {n, .3333f, 0.f, 0.f, NULL, NULL, NULL, {{-0.f, "Reset"}}, 0}
static const OskPropHavokSeq kPhLexiconSeq[] = {
    {"SetDown", .3333f, 0.f, 0.f, NULL, NULL, NULL, {{-0.f, "Trans01"}, {-0.f, "Done"}}, 0}, PH_LEX_OPEN("Open"), PH_ROUND(OSK_PROP_HAVOK_LOOP),
    PH_STILL("Close", 1.f, PH_S("QSTAstrolabeLexiconClose")), PH_LEX_UP("Pickup"), PH_LEX_UP("StartPickup"), {"StartDown", 0.f, 0.f, 0.f, NULL, NULL, NULL, {{0.f, NULL}}, 0},
    PH_LEX_OPEN("StartOpen"), PH_ROUND("StartLoop"), PH_STILL("StartClose", 1.f, PH_S("QSTAstrolabeLexiconClose")), PH_REST};
static const OskPropHavokSeq kPhOrbSeq[] = {
    {"Unlock", 4.f, 0.f, 0.f, NULL, NULL, NULL, {{0.f, PH_S("OBJStoneGenericSwitchEnter")}, {.656f, PH_S("OBJDwarvenMechanismRotate")}, {-0.f, "Done"}}, 0},
    {"Lock", 4.f, 0.f, 0.f, NULL, NULL, NULL, {{-0.f, "Trans01"}, {-0.f, "Done"}}, 0}, PH_REST};
static const OskPropHavokSeq kPhRubbleSeq[] = {
    {"Take", .1667f, 0.f, 0.f, NULL, NULL, NULL, {{-0.f, "Trans01"}, {-0.f, "Done"}}, 0},
    {"Open", 3.8333f, 0.f, 0.f, NULL, NULL, NULL, {{0.f, PH_S("DRSSaarthalCollapse")}, {-0.f, "Opening"}, {-0.f, "Done"}}, 0}, {"Reset", 0.f, 0.f, 0.f, NULL, NULL, NULL, {{0.f, NULL}}, 0}};
static const OskPropHavokSeq kPhLensSeq[] = {
    {"Open", 3.2333f, 0.f, 0.f, NULL, NULL, NULL, {{0.f, PH_S("QSTAstrolabeHatchOpen3D")}, {0.f, PH_S("QSTAstrolabeHatchOpen2D")}, {3.f, "Trans00"}}, 0},
    {"Lower", 10.3333f, 0.f, 0.f, NULL, NULL, NULL, {{0.f, PH_S("QSTAstrolabeLensOpen2D")}, {0.f, PH_S("QSTAstrolabeLensOpen3D")}, {-0.f, "Trans01"}, {-0.f, "Done"}}, 0},
    PH_QUIET("Take", .0333f)};
#define PH_ICE(n, to) {"Ice0" n, 3.f, 0.f, 0.f, NULL, NULL, NULL, {{-0.f, "TransSeq0" to}}, 0}
#define PH_FIRE(n) {"Fire0" n, 3.f, 0.f, 0.f, NULL, NULL, NULL, {{-0.f, "TransBack0" n}}, 0}
static const OskPropHavokSeq kPhArmillarySeq[] = { /* (in the fourth place the beams meet the domes) */
    {"Engage", 2.7667f, 0.f, 0.f, NULL, NULL, NULL, {{0.f, PH_S("QSTOculoryEngage")}, {2.f, "TransSeq01"}}, 0},
    PH_ICE("1", "2"), PH_ICE("2", "3"), {"Ice03", 3.f, 0.f, 0.f, NULL, NULL, NULL, {{-0.f, "Correct"}, {-0.f, "TransSeq04"}}, 0}, PH_ICE("4", "5"), PH_ICE("5", "6"),
    {"Ice06", 3.f, 0.f, 0.f, NULL, NULL, NULL, {{0.f, NULL}}, 0}, PH_FIRE("1"), PH_FIRE("2"), PH_FIRE("3"),
    {"Fire04", 3.f, 0.f, 0.f, NULL, NULL, NULL, {{-0.f, "Correct"}, {-0.f, "TransBack04"}}, 0}, PH_FIRE("5"), PH_FIRE("6"), PH_REST};
/* The three domes over it, an eighth of a turn at each press. (Their script waits for "TransSeq01" after the eighth, which no
 * place of the graph says: said as well, or that dome never turned again.) */
#define PH_DOME(n, to, more) {"Ice0" n, 3.f, 0.f, 0.f, NULL, NULL, NULL, {{0.f, PH_S("QSTOculoryRing")}, {-0.f, "TransSeq0" to}, {-0.f, more}}, 0}
static const OskPropHavokSeq kPhDomeSeq[] = {
    PH_DOME("1", "2", NULL), PH_DOME("2", "3", NULL), PH_DOME("3", "4", NULL), PH_DOME("4", "5", NULL), PH_DOME("5", "6", NULL), PH_DOME("6", "7", NULL),
    PH_DOME("7", "8", NULL), PH_DOME("8", "9", "TransSeq01"), {"LightRay", 1.f, 0.f, 0.f, NULL, NULL, NULL, {{0.f, NULL}}, 0}};
/* The machine of the elder scroll in the Tower of Mzark: the rings that turn there and back, and the hub with its lenses. */
#define PH_RINGS(n, says) {n, 3.f, 0.f, 0.f, NULL, NULL, NULL, {{0.f, PH_S("QSTAstrolabeArmillary2D")}, {0.f, PH_S("QSTAstrolabeArmillary3D")}, {-0.f, says}, {-0.f, "Done"}}, 0}
static const OskPropHavokSeq kPhRingsSeq[] = {
    PH_RINGS("Pos02", "Trans02"), PH_RINGS("Pos03", "Trans03"), PH_RINGS("Pos04", "Trans04"), PH_RINGS("Pos05", "Trans05"), PH_RINGS("Pos06", "Trans06"),
    PH_RINGS("Rev01", "TransRev01"), PH_RINGS("Rev02", "TransRev02"), PH_RINGS("Rev03", "TransRev03"), PH_RINGS("Rev04", "TransRev04"), PH_RINGS("Rev05", "TransRev05")};
/* (its beams come on, or go, after a turn: the sequence is as long as they take, its events are where the turn ends) */
#define PH_HUB(n, s, all, snd) {"Trigger0" n, all, 0.f, 0.f, NULL, NULL, NULL, {{0.f, PH_S(snd "2D")}, {0.f, PH_S(snd "3D")}, {s, "Trans0" n}, {s, "Done"}}, 0}
static const OskPropHavokSeq kPhHubSeq[] = {
    PH_HUB("1", 4.f, 4.f, "QSTAstrolabeHubTurnOneTwo"), PH_HUB("2", 4.f, 7.2333f, "QSTAstrolabeHubTurnOneTwo"), PH_HUB("3", 6.f, 7.6667f, "QSTAstrolabeHubTurnThreeFour"), PH_HUB("4", 6.f, 6.f, "QSTAstrolabeHubTurnThreeFour"),
    {"Complete", 3.3f, 0.f, 0.f, NULL, NULL, NULL, {{0.f, PH_S("QSTAstrolabeHubRetract3D")}, {0.f, PH_S("QSTAstrolabeHubRetract2D")}, {2.f, "Done"}}, 0},
    {"HardReset", 0.f, 0.f, 0.f, NULL, NULL, NULL, {{0.f, NULL}}, 0}};
/* Four mouths of fire that come up out of the floor of Irkngthand and go round; the hook and rope that set a trap off as a door
 * opens. (The fire is its NIF's clips, in 'PHVC'.) */
static const OskPropHavokSeq kPhFireSeq[] = {
    {"Trigger01", .6667f, 0.f, 0.f, NULL, NULL, NULL, {{0.f, PH_S("TRPFireStonePillarOpen")}, {-0.f, "Trans01"}, {-0.f, PH_S("TRPFireStonePillarShootLPM")}, {-0.f, OSK_PROP_HAVOK_LOOP}}, 0},
    {"Trans01", 8.f, 0.f, 0.f, NULL, NULL, NULL, {{4.f, "Done"}}, 1},
    {"Reset01", .6667f, 0.f, 0.f, NULL, NULL, NULL, {{0.f, "SoundStop.TRPFireStonePillarShootLPM"}, {0.f, PH_S("TRPFireStonePillarClose")}, {-0.f, "Trans02"}}, 0}};
static const OskPropHavokSeq kPhHingeSeq[] = {PH_QUIET("Trigger01", .4667f), PH_QUIET("Disarm01", 1.f), PH_QUIET("Rearm01", 0.f)};
/* A Nordic floor (or a ceiling with spikes) that rises or falls by steps of 128 and goes back to the middle: the script's
 * FireSpeed (1) and ReturnSpeed (5) seconds. Its ways are in 'PHVC': the skirt round it stays. */
#define PH_FLOOR(n) \
    {n, 1.f, 0.f, 0.f, NULL, NULL, NULL, {{0.f, PH_S("TRPPlatformSpikesDownSD")}, {-0.f, "SoundStop.TRPPlatformSpikesDownSD"}, {-0.f, "Done"}}, 0}, \
    {"Mid@" n, 5.f, 0.f, 0.f, NULL, NULL, NULL, {{0.f, PH_S("TRPPlatformSpikesDownSD")}, {-0.f, "SoundStop.TRPPlatformSpikesDownSD"}, {-0.f, "Done"}}, 0}
static const OskPropHavokSeq kPhFloorSeq[] = {
    PH_FLOOR("128Up"), PH_FLOOR("256Up"), PH_FLOOR("384Up"), PH_FLOOR("512Up"), PH_FLOOR("640Up"), PH_FLOOR("768Up"),
    PH_FLOOR("128Dn"), PH_FLOOR("256Dn"), PH_FLOOR("384Dn"), PH_FLOOR("512Dn"), PH_FLOOR("640Dn"), PH_FLOOR("768Dn"),
    PH_QUIET("Mid", 0.f)};

#define PH_ROW(word, axis, x, y, z, seq) {word, axis, {x, y, z}, seq, (u32)(sizeof(seq) / sizeof *(seq))}
static const OskPropHavok kPropHavok[] = { /* the first whose word is in the path */
    PH_ROW("/pillar/", 2, 0.f, 0.f, 0.f, kPhPillarSeq), PH_ROW("puzzledoor/puzzledoorkeyhole", 0, 0.f, 0.f, 84.881f, kPhKeySeq),
    PH_ROW("puzzledoor/puzzledoorbase", 0, 0.f, 0.f, 84.881f, kPhBaseSeq), PH_ROW("puzzledoor/puzzledoor", 0, 0.f, 0.f, 84.881f, kPhRingSeq),
    PH_ROW("rotatingdoor01/", 1, 0.f, 0.f, 243.797f, kPhTurnDoorSeq), PH_ROW("swingingblade/", 1, 0.f, 0.f, 256.f, kPhBladeSeq),
    PH_ROW("spiketrap/", 2, 0.f, 0.f, 0.f, kPhSpearSeq), PH_ROW("batteringram/", 0, 0.f, 0.f, 264.f, kPhRamSeq), PH_ROW("walltrapcw/", 2, 0.f, 0.f, 0.f, kPhWallSeq),
    PH_ROW("sarcophaguslidvert/", 0, 0.f, 0.f, 0.f, kPhLidSeq), PH_ROW("levers/ruinslever", 1, 0.f, 0.f, 0.f, kPhLeverSeq),
    PH_ROW("leveranimating/", 0, 16.1f, 93.2f, 0.f, kPhPushSeq), PH_ROW("skyhaventemple/rings/", 2, 0.f, 0.f, 0.f, kPhBlood1),
    PH_ROW("skyhaventemple/rings02/", 2, 0.f, 0.f, 0.f, kPhBlood2), PH_ROW("skyhaventemple/rings03/", 2, 0.f, 0.f, 0.f, kPhBlood3),
    PH_ROW("skyhaventemple/rings04/", 2, 0.f, 0.f, 0.f, kPhBlood4), PH_ROW("dwebutton/", 2, 0.f, 0.f, 0.f, kPhButtonSeq), PH_ROW("bowtrap/", 2, 0.f, 0.f, 0.f, kPhBowSeq),
    PH_ROW("civilwar/catapult/", 2, 0.f, 0.f, 0.f, kPhCatapultSeq), PH_ROW("spinningrailblade/", 2, 0.f, 0.f, 0.f, kPhThresherSeq),
    PH_ROW("blackpoolsecretdoor/", 2, 0.f, 0.f, 0.f, kPhMeltSeq), PH_ROW("blackpoolchamber/", 2, 0.f, 0.f, 0.f, kPhPoolSeq),
    PH_ROW("animated/mercerramp/", 2, 0.f, 0.f, 0.f, kPhRampSeq), PH_ROW("daedric/daedricreliquary/", 2, 0.f, 0.f, 0.f, kPhReliquarySeq),
    PH_ROW("dragonpriestmaskaltar/altar/", 2, 0.f, 0.f, 0.f, kPhMaskAltarSeq), PH_ROW("dragonpriestmaskaltar/bust/", 2, 0.f, 0.f, 0.f, kPhMaskBustSeq),
    PH_ROW("animated/dwespherecenturionport01/", 2, 0.f, 0.f, 0.f, kPhPortSeq), PH_ROW("norplatformtrap/", 2, 0.f, 0.f, 0.f, kPhFloorSeq), PH_ROW("animated/shafttrap/", 2, 0.f, 0.f, 0.f, kPhShaftSeq),
    PH_ROW("sarcophagusskulllock/", 2, 0.f, 0.f, 0.f, kPhSkullLockSeq), PH_ROW("sarcophagusdeadbolt/", 2, 0.f, 0.f, 0.f, kPhDeadBoltSeq),
    PH_ROW("animated/dwerepository/", 2, 0.f, 0.f, 0.f, kPhRepositorySeq), PH_ROW("animated/norlabyrinthiandoor/", 2, 0.f, 0.f, 0.f, kPhKnockSeq),
    PH_ROW("astrolabe/lexiconstand/", 2, 0.f, 0.f, 0.f, kPhLexiconSeq), PH_ROW("animated/blackreachlock/", 2, 0.f, 0.f, 0.f, kPhOrbSeq),
    PH_ROW("animated/rmsmdoor02/", 2, 0.f, 0.f, 0.f, kPhRubbleSeq), PH_ROW("astrolabe/lens/", 2, 0.f, 0.f, 0.f, kPhLensSeq),
    PH_ROW("observatory/armillary/", 2, 0.f, 0.f, 0.f, kPhArmillarySeq), PH_ROW("observatory/dome0", 2, 0.f, 0.f, 0.f, kPhDomeSeq),
    PH_ROW("astrolabe/armillary/", 2, 0.f, 0.f, 0.f, kPhRingsSeq), PH_ROW("astrolabe/hub/", 2, 0.f, 0.f, 0.f, kPhHubSeq),
    PH_ROW("traps/dwefirepillar/", 2, 0.f, 0.f, 0.f, kPhFireSeq), PH_ROW("traps/hingetrap/", 2, 0.f, 0.f, 0.f, kPhHingeSeq),
    PH_ROW("@hang/mace", 1, 0.f, 0.f, 0.f, kPhMaceSeq), PH_ROW("@hang/skull", 0, 0.f, 218.f, 335.f, kPhSkullSeq),
    PH_ROW("@hang/bones1", 0, 0.f, 0.f, 36.f, kPhStringSeq), PH_ROW("@hang/bones2", 0, 0.f, 0.f, 0.f, kPhStrandSeq)};

static inline const char *osk_prop_hang_project(u64 mesh) {
    static const struct { const char *mesh, *project; } k[4] = {{"meshes/traps/macetrap/trapmace01.nif", "@hang/mace"}, {"meshes/traps/skullram/trapskullram01.nif", "@hang/skull"},
        {"meshes/traps/bonealarm01/trapbonealarmhavok01.nif", "@hang/bones1"}, {"meshes/traps/bonealarm02/trapbonealarmbhavok.nif", "@hang/bones2"}};
    static u64 key[4];
    for (u32 i = 0; mesh && i < 4; i++) {
        if (!key[i]) key[i] = osk_path_key(k[i].mesh);
        if (mesh == key[i]) return k[i].project;
    }
    return NULL;
}

/* These have a 'DRAN' row too (their NIF has an old curve in it), which knows only one way, and not what is hidden. */
static inline int osk_prop_havok_over(const char *project) {
    static const char *const over[] = {"spinningrailblade/", "norplatformtrap/", "animated/norlabyrinthiandoor/", "astrolabe/lexiconstand/", "animated/blackreachlock/", "animated/rmsmdoor02/"};
    for (u32 i = 0; project && i < sizeof over / sizeof *over; i++) if (strstr(project, over[i])) return 1;
    return 0;
}

/* What starts over each time it comes in: its script says so on OnLoad (the domes of the Oculory: "Position01"; the hub in the
 * Tower of Mzark: 1), so it stands as it was placed again, but for what is done with it. A saved game that is read sets nothing back. */
static inline int osk_prop_havok_forgets(const char *project, const char *anim) {
    return project && anim && ((strstr(project, "observatory/dome0") && !strncasecmp(anim, "Ice0", 4)) || (strstr(project, "astrolabe/hub/") && !strncasecmp(anim, "Trigger0", 8)));
}

static inline const OskPropHavok *osk_prop_havok_find(const char *project) {
    for (u32 i = 0; project && project[0] && i < sizeof kPropHavok / sizeof *kPropHavok; i++)
        if (strstr(project, kPropHavok[i].word)) return &kPropHavok[i];
    return NULL;
}
static inline const OskPropHavokSeq *osk_prop_havok_seq(const OskPropHavok *h, const char *name) {
    for (u32 i = 0; h && i < h->count; i++)
        if (!strcasecmp(h->seq[i].name, name)) return &h->seq[i];
    return NULL;
}
static inline const OskPropHavokSeq *osk_prop_havok_round(const OskPropHavok *h) { /* where the event "Loop" leads */
    const OskPropHavokSeq *s = osk_prop_havok_seq(h, OSK_PROP_HAVOK_LOOP);
    for (u32 i = 0; h && !s && i < h->count; i++) if (h->seq[i].loop == 1) s = &h->seq[i];
    return s;
}
static inline int osk_prop_havok_loops(const OskPropHavok *h) { /* some of it goes on by itself */
    for (u32 i = 0; h && i < h->count; i++)
        if (h->seq[i].loop == 1) return 1;
    return 0;
}
/* Through the points with no swing past one that is an end (monotone cubic). */
static inline f32 osk_prop_havok_at(const OskPropHavokCurve *c, f32 u) {
    if (!c) return 0.f;
    const u32 n = c->n - 1u;
    const f32 x = u <= 0.f ? 0.f : u >= 1.f ? (f32)n : u * (f32)n;
    const u32 i = x >= (f32)n ? n - 1u : (u32)x;
    const f32 f = x - (f32)i, a = c->v[i], b = c->v[i + 1u], d = b - a;
    if (c->linear) return a + d * f;
    const f32 p = i ? a - c->v[i - 1u] : 0.f, q = i + 2u <= n ? c->v[i + 2u] - b : 0.f;
    const f32 s0 = p * d > 0.f ? 2.f * p * d / (p + d) : 0.f, s1 = d * q > 0.f ? 2.f * d * q / (d + q) : 0.f, g = f * f, k = g * f;
    return a * (2.f * k - 3.f * g + 1.f) + s0 * (k - 2.f * g + f) + b * (3.f * g - 2.f * k) + s1 * (k - g);
}
static inline u32 osk_prop_havok_keys(const OskPropHavokSeq *s) { /* a turn is drawn straight between two keys: none too far */
    u32 n = 0;
    f32 way = 0.f;
    if (s->turn) {
        n = (s->turn->n - 1u) * (s->turn->linear ? 1u : 3u) + 1u;
        for (u32 i = 0; i + 1u < s->turn->n; i++) way = fmaxf(way, fabsf((s->turn->v[i + 1u] - s->turn->v[i]) * s->deg));
        if (s->turn->linear && way > 15.f) n = (s->turn->n - 1u) * (u32)ceilf(way / 15.f) + 1u;
    }
    const OskPropHavokCurve *c[2] = {s->y, s->z};
    for (u32 i = 0; i < 2; i++)
        if (c[i]) { const u32 k = (c[i]->n - 1u) * (c[i]->linear ? 1u : 3u) + 1u; if (k > n) n = k; }
    return n ? n : s->deg0 != 0.f ? 1u : 0u;
}
/* The payload of a project; returns its size, 0 = not one of these. mem NULL: only the size. mem is 4-aligned. */
static inline u32 osk_prop_havok_build(const char *project, int passable, void *mem, u32 cap) {
    const OskPropHavok *h = osk_prop_havok_find(project);
    if (!h) return 0;
    OskPropAnimHeader o;
    u32 keys = 0, texts = 0, names = 1;
    for (u32 i = 0; i < h->count; i++) {
        keys += osk_prop_havok_keys(&h->seq[i]);
        names += (u32)strlen(h->seq[i].name) + 1u;
        for (u32 k = 0; k < 4 && h->seq[i].ev[k].name; k++) texts++, names += (u32)strlen(h->seq[i].ev[k].name) + 1u;
    }
    memset(&o, 0, sizeof o);
    o.magic = OSK_PROP_ANIM_MAGIC, o.version = OSK_PROP_ANIM_VERSION;
    o.seq_count = o.track_count = h->count, o.key_count = keys, o.text_count = texts, o.names_size = (names + 3u) & ~3u;
    o.seq_offset = (u32)sizeof o;
    o.track_offset = o.seq_offset + o.seq_count * (u32)sizeof(OskPropSeq);
    o.key_offset = o.track_offset + o.track_count * (u32)sizeof(OskPropTrack);
    o.text_offset = o.key_offset + o.key_count * (u32)sizeof(OskPropKey);
    o.names_offset = o.text_offset + o.text_count * (u32)sizeof(OskPropTextKey);
    o.total_size = o.names_offset + o.names_size;
    if (!mem) return o.total_size;
    if (cap < o.total_size) return 0;
    u8 *b = (u8 *)mem;
    memset(b, 0, o.total_size);
    memcpy(b, &o, sizeof o);
    OskPropSeq *sq = (OskPropSeq *)(void *)(b + o.seq_offset);
    OskPropTrack *tr = (OskPropTrack *)(void *)(b + o.track_offset);
    OskPropKey *kk = (OskPropKey *)(void *)(b + o.key_offset);
    OskPropTextKey *tk = (OskPropTextKey *)(void *)(b + o.text_offset);
    char *nm = (char *)(b + o.names_offset);
    const int a = h->axis, a1 = (a + 1) % 3, a2 = (a + 2) % 3;
    keys = texts = 0, names = 1;
    for (u32 i = 0; i < h->count; i++) {
        const OskPropHavokSeq *s = &h->seq[i];
        const u32 nk = osk_prop_havok_keys(s), nl = (u32)strlen(s->name) + 1u;
        sq[i].name = names, sq[i].duration = s->seconds, sq[i].flags = s->loop == 1 ? OSK_PROP_SEQ_LOOP : s->loop ? OSK_PROP_SEQ_LAST : 0;
        sq[i].track_count = 1, sq[i].track_first = i, sq[i].text_first = texts;
        memcpy(nm + names, s->name, nl), names += nl;
        tr[i].key_first = keys, tr[i].key_count = nk, tr[i].flags = passable ? OSK_PROP_TRACK_PASSABLE : 0;
        for (u32 k = 0; k < nk; k++, keys++) {
            const f32 u = nk > 1u ? (f32)k / (f32)(nk - 1u) : 1.f, w = (s->deg0 + s->deg * osk_prop_havok_at(s->turn, u)) * 0.01745329252f;
            const f32 c = cosf(w), n = sinf(w);
            OskPropKey *K = &kk[keys];
            K->t = s->seconds * u, K->scale = 1.f;
            K->rot[a] = sinf(0.5f * w), K->rot[3] = cosf(0.5f * w);
            K->pos[a1] = h->pivot[a1] - (c * h->pivot[a1] - n * h->pivot[a2]); /* about the pivot */
            K->pos[a2] = h->pivot[a2] - (n * h->pivot[a1] + c * h->pivot[a2]);
            K->pos[1] += osk_prop_havok_at(s->y, u), K->pos[2] += osk_prop_havok_at(s->z, u);
        }
        for (u32 k = 0; k < 4 && s->ev[k].name; k++, texts++) {
            const u32 el = (u32)strlen(s->ev[k].name) + 1u;
            tk[texts].t = signbit(s->ev[k].at) ? s->seconds + s->ev[k].at : s->ev[k].at;
            tk[texts].name = names, sq[i].text_count++;
            memcpy(nm + names, s->ev[k].name, el), names += el;
        }
    }
    return o.total_size;
}
/* The payload `graph` (osk_prop_havok_build) of a model whose parts move each their own way: the tracks of `parts` ('PHVC' of
 * doors.osk: sequences of the same names) instead of the whole model's turn; names, times and events stay. A sequence `parts` does
 * not have stands as the model lies. Returns the size, 0 = `parts` is not sound. mem NULL: only the size. */
static inline u32 osk_prop_havok_parts(const void *graph, const void *parts, u32 size, void *mem, u32 cap) {
    const OskPropAnimHeader *g = (const OskPropAnimHeader *)graph, *p = (const OskPropAnimHeader *)parts;
    if (!g || !p || size < sizeof *p || p->magic != OSK_PROP_ANIM_MAGIC || p->version != OSK_PROP_ANIM_VERSION || p->total_size != size || !p->seq_count ||
        (u64)p->seq_offset + (u64)p->seq_count * sizeof(OskPropSeq) > size || (u64)p->track_offset + (u64)p->track_count * sizeof(OskPropTrack) > size ||
        (u64)p->key_offset + (u64)p->key_count * sizeof(OskPropKey) > size || !p->names_size || (u64)p->names_offset + p->names_size > size ||
        ((const char *)parts)[p->names_offset + p->names_size - 1u])
        return 0;
    const u8 *a = (const u8 *)graph, *b = (const u8 *)parts;
    const OskPropSeq *gs = (const OskPropSeq *)(const void *)(a + g->seq_offset), *ps = (const OskPropSeq *)(const void *)(b + p->seq_offset);
    const OskPropTrack *pt = (const OskPropTrack *)(const void *)(b + p->track_offset);
    const OskPropKey *pk = (const OskPropKey *)(const void *)(b + p->key_offset);
    const u32 n = ps[0].track_count;
    u32 keys = 0;
    if (!n || n > OSK_PROP_TRACKS) return 0;
    for (u32 i = 0; i < p->seq_count; i++)
        if (ps[i].track_count != n || (u64)ps[i].track_first + n > p->track_count || ps[i].name >= p->names_size) return 0;
    for (u32 i = 0; i < p->track_count; i++)
        if ((u64)pt[i].key_first + pt[i].key_count > p->key_count) return 0;
    OskPropAnimHeader o = *g;
    u8 *m = (u8 *)mem;
    for (int pass = 0; pass < 2; pass++) { /* how much it is, then what it is */
        keys = 0;
        for (u32 i = 0; i < g->seq_count; i++) {
            const OskPropSeq *q = NULL;
            for (u32 k = 0; k < p->seq_count && !q; k++)
                if (!strcasecmp((const char *)a + g->names_offset + gs[i].name, (const char *)b + p->names_offset + ps[k].name)) q = &ps[k];
            const f32 stretch = q && q->duration > 0.f ? gs[i].duration / q->duration : 1.f;
            for (u32 t = 0; t < n; t++) {
                const OskPropTrack *from = &pt[(q ? q : ps)->track_first + t];
                const u32 nk = q ? from->key_count : 0;
                if (pass) {
                    OskPropTrack *to = (OskPropTrack *)(void *)(m + o.track_offset) + i * n + t;
                    OskPropKey *kk = (OskPropKey *)(void *)(m + o.key_offset) + keys;
                    *to = *from, to->key_first = keys, to->key_count = nk;
                    for (u32 k = 0; k < nk; k++) kk[k] = pk[from->key_first + k], kk[k].t *= stretch;
                }
                keys += nk;
            }
            if (pass) {
                OskPropSeq *to = (OskPropSeq *)(void *)(m + o.seq_offset) + i;
                *to = gs[i], to->track_first = i * n, to->track_count = (u16)n;
            }
        }
        if (pass) break;
        o.track_count = g->seq_count * n, o.key_count = keys;
        o.key_offset = o.track_offset + o.track_count * (u32)sizeof(OskPropTrack);
        o.text_offset = o.key_offset + o.key_count * (u32)sizeof(OskPropKey);
        o.names_offset = o.text_offset + o.text_count * (u32)sizeof(OskPropTextKey);
        o.total_size = o.names_offset + o.names_size;
        if (!mem) return o.total_size;
        if (cap < o.total_size) return 0;
        memcpy(m, &o, sizeof o);
        memcpy(m + o.text_offset, a + g->text_offset, g->text_count * sizeof(OskPropTextKey));
        memcpy(m + o.names_offset, a + g->names_offset, g->names_size);
    }
    return o.total_size;
}
/* A lever whose parts are not in the data (converted before 1.1): it stands. As one piece its block came out of the floor with
 * the handle. Names, times and events stay. */
static inline void osk_prop_havok_whole(void *graph, const char *project) {
    OskPropAnimHeader *h = (OskPropAnimHeader *)graph;
    if (!strstr(project, "levers/ruinslever") && !strstr(project, "leveranimating/")) return;
    OskPropTrack *t = (OskPropTrack *)(void *)((u8 *)graph + h->track_offset);
    for (u32 i = 0; i < h->track_count; i++) t[i].key_count = 0;
}
#endif
