/* Effects of which nothing is to be seen until their hour: Hermaeus Mora's arms in Septimus' outpost, the portal at Skuldafn, the
 * blood seal of Sky Haven Temple, the light in Nightingale Hall, Nocturnal's birds, Vaermina's barriers, the beams of Auriel's
 * wayshrines. The clip they rest in has the opacity (or the strength of the glow) of every shape at nothing; the script's word starts
 * the one that brings them up. All that is done to their materials, of which the converted clips hold nothing: they stood there from
 * the start. Here is how much of each is to be seen in which of its clips, read from the sequences of their NIFs. What bends the
 * light only (refract, warp), coals and the bowl of Skuldafn's portal are not counted.
 * A second kind has one clip for "off" and one for "on", and the graph's variable fToggleBlend (0 at first) mixes the two: braziers
 * that are lit when one comes near, the steam of the deep halls of Bthalft, the ice before Arch-Curate Vyrthur's throne, the
 * faces Hermaeus Mora shows himself with (Dragonborn puts seven of them into Septimus' outpost, too). */
#ifndef OSK_WORLD_PROP_SEEN_H
#define OSK_WORLD_PROP_SEEN_H

#include <stdio.h>
#include <strings.h>

#include <osk/hash.h>
#include <osk/types.h>

typedef struct OskPropSeen {
    const char *clip;
    u8 first;    /* how much is seen where the clip begins (255 = all) */
    u8 up, full; /* ... between these two it comes, in 255ths of the clip */
    u8 top;      /* ... to that much */
    u8 down, out; /* ... and between these it goes */
    u8 last;     /* how much is left where it ends */
} OskPropSeen;
typedef struct OskPropSeenModel {
    const char *model, *rest; /* rest: the clip it waits in */
    u8 blend;                 /* fToggleBlend brings it up, not a word */
    OskPropSeen clip[6];
} OskPropSeenModel;
static const OskPropSeenModel kOskPropSeen[] = {
    {"dlc01/effects/ambient/dlc1fxdwesteambthalft02.nif", "partA", 1,
     {{"partA", 0, 0, 0, 0, 0, 0, 0},
      {"partB", 255, 0, 0, 255, 255, 255, 255}}},
    {"dlc01/effects/dawnguardlightbeam01.nif", "partA", 1,
     {{"partA", 0, 0, 0, 0, 0, 0, 0},
      {"partB", 255, 0, 0, 255, 255, 255, 255}}},
    {"dlc01/effects/dlc1wayshrinelightbeam01.nif", "AnimIdle", 0,
     {{"AnimIdle", 0, 0, 0, 0, 0, 0, 0},
      {"AnimPlay", 0, 19, 38, 255, 140, 204, 0}}},
    {"dlc01/effects/snowelfthronesheild.nif", "partA", 1,
     {{"partA", 51, 0, 0, 51, 255, 255, 51},
      {"partB", 255, 0, 0, 255, 255, 255, 255}}},
    {"dlc01/magic/dlc1shadowshieldfx.nif", "mIdle", 0,
     {{"mIdle", 0, 0, 0, 0, 0, 0, 0},
      {"mBegin", 0, 0, 38, 255, 255, 255, 250},
      {"mLoop", 250, 0, 0, 250, 255, 255, 250},
      {"mEnd", 250, 0, 0, 250, 13, 204, 0},
      {"mEndAlt", 255, 0, 0, 255, 255, 255, 248}}},
    {"dlc02/dungeons/apocrypha/animated/hermaeusmorasface01.nif", "partB", 1,
     {{"partB", 0, 0, 0, 0, 0, 0, 0},
      {"partA", 255, 0, 0, 255, 255, 255, 255}}},
    {"dlc02/dungeons/apocrypha/animated/hermaeusmorasface02.nif", "partB", 1,
     {{"partB", 0, 0, 0, 0, 0, 0, 0},
      {"partA", 255, 0, 0, 255, 255, 255, 255}}},
    {"dlc02/dungeons/apocrypha/animated/hermaeusmorasface03.nif", "partB", 1,
     {{"partB", 0, 0, 0, 0, 0, 0, 0},
      {"partA", 255, 0, 0, 255, 255, 255, 255}}},
    {"dungeons/dwemer/animated/observatory/fxdweobservatorymapbeam.nif", "animIdle01", 0,
     {{"animIdle01", 0, 0, 0, 0, 0, 0, 0},
      {"animTrans01", 230, 0, 0, 230, 255, 255, 255},
      {"animIdle02", 255, 0, 0, 255, 255, 255, 255}}},
    {"effects/fxbatgroup.nif", "IdleFlap", 0,
     {{"IdleFlap", 0, 0, 0, 0, 0, 0, 0},
      {"Flight", 0, 0, 6, 255, 166, 210, 0}}},
    {"effects/fxda14portaldoor.nif", "animIdle01", 0,
     {{"animIdle01", 0, 0, 0, 0, 0, 0, 0},
      {"animTrans01", 0, 0, 210, 255, 255, 255, 255},
      {"animIdle02", 255, 0, 0, 255, 255, 255, 255},
      {"animTrans02", 255, 0, 0, 255, 255, 255, 255}}},
    {"effects/fxda16barrier.nif", "animIdle01", 0,
     {{"animIdle01", 0, 0, 0, 0, 0, 0, 0},
      {"animTrans01", 0, 19, 230, 255, 255, 255, 255},
      {"animIdle02", 255, 0, 0, 255, 255, 255, 255},
      {"animTrans02", 255, 0, 0, 255, 26, 242, 0}}},
    {"effects/fxda16barrierdoor.nif", "animIdle01", 0,
     {{"animIdle01", 0, 0, 0, 0, 0, 0, 0},
      {"animTrans01", 0, 13, 236, 255, 255, 255, 255},
      {"animIdle02", 255, 0, 0, 255, 255, 255, 255},
      {"animTrans02", 255, 0, 0, 255, 26, 242, 0}}},
    {"effects/fxfirewithembers02toggle.nif", "partB", 1,
     {{"partA", 255, 0, 0, 255, 255, 255, 255},
      {"partB", 0, 0, 0, 0, 0, 0, 0}}},
    {"effects/fxfirewithembersheavytoggle.nif", "partB", 1,
     {{"partA", 255, 0, 0, 255, 255, 255, 255},
      {"partB", 0, 0, 0, 0, 0, 0, 0}}},
    {"effects/fxhermaeusmorada04.nif", "animIdle01", 0,
     {{"animIdle01", 0, 0, 0, 0, 0, 0, 0},
      {"animTrans01", 184, 0, 19, 255, 255, 255, 255},
      {"animIdle02", 255, 0, 0, 255, 255, 255, 255},
      {"animTrans02", 255, 0, 0, 255, 26, 242, 0}}},
    {"effects/fxlabyrinthianbarrier.nif", "animIdle01", 0,
     {{"animIdle01", 0, 0, 0, 0, 0, 0, 0},
      {"animTrans01", 0, 6, 230, 255, 255, 255, 255},
      {"animIdle02", 255, 0, 0, 255, 255, 255, 255},
      {"animTrans02", 255, 0, 0, 255, 26, 255, 0}}},
    {"effects/fxshrineofboethiaorb.nif", "animIdle01", 0,
     {{"animIdle01", 0, 0, 0, 0, 0, 0, 0},
      {"animTrans01", 76, 13, 223, 255, 255, 255, 255},
      {"animIdle02", 255, 0, 0, 255, 255, 255, 255},
      {"animTrans02", 255, 0, 0, 255, 38, 255, 0}}},
    {"effects/fxskyhaventemple.nif", "animIdle01", 0,
     {{"animIdle01", 0, 0, 0, 0, 0, 0, 0},
      {"animTrans01", 230, 0, 0, 230, 255, 255, 230},
      {"animIdle02", 230, 0, 0, 230, 255, 255, 230},
      {"animTrans02", 230, 0, 0, 230, 255, 255, 230},
      {"animIdle03", 230, 0, 0, 230, 255, 255, 230},
      {"animTrans03", 230, 0, 0, 230, 19, 185, 0}}},
    {"effects/fxsovingardportal.nif", "AnimIdle01", 0,
     {{"AnimIdle01", 0, 0, 0, 0, 0, 0, 0},
      {"AnimTrans01", 0, 13, 230, 255, 255, 255, 255},
      {"AnimIdle02", 255, 0, 0, 255, 255, 255, 255},
      {"AnimTrans02", 255, 0, 0, 255, 26, 242, 0}}},
    {"effects/fxtg08nightingaleceremony.nif", "animIdle01", 0,
     {{"animIdle01", 0, 0, 0, 0, 0, 0, 0},
      {"animTrans01", 184, 0, 19, 255, 255, 255, 255},
      {"animIdle02", 255, 0, 0, 255, 255, 255, 255},
      {"animTrans02", 255, 0, 0, 255, 26, 242, 0}}},
    {"effects/fxtg08nightingaleceremonybeams.nif", "animIdle01", 0,
     {{"animIdle01", 0, 0, 0, 0, 0, 0, 0},
      {"animTrans01", 0, 6, 166, 255, 255, 255, 255},
      {"animIdle02", 255, 0, 0, 255, 255, 255, 255},
      {"animTrans02", 255, 0, 0, 255, 26, 242, 0}}},
    {"effects/fxtg09nocturnalbirds.nif", "AnimIdle", 0,
     {{"AnimIdle", 0, 0, 0, 0, 0, 0, 0},
      {"AnimPlay", 0, 0, 6, 255, 172, 230, 0}}},
    {"effects/fxtg09nocturnalbirdsreverse.nif", "AnimIdle", 0,
     {{"AnimIdle", 0, 0, 0, 0, 0, 0, 0},
      {"AnimPlay", 0, 0, 32, 255, 217, 249, 0}}},
    {"effects/gallusfxbody01.nif", "animIdle", 0,
     {{"animPlay", 0, 0, 26, 255, 185, 230, 0},
      {"animIdle", 0, 0, 0, 0, 0, 0, 0},
      {"mEnd", 128, 0, 13, 255, 153, 198, 0}}},
    {"effects/mg07labyrinthianshockwave.nif", "animIdle01", 0,
     {{"animIdle01", 0, 0, 0, 0, 0, 0, 0},
      {"animTrans01", 51, 6, 223, 255, 255, 255, 201},
      {"animIdle02", 255, 0, 0, 255, 255, 255, 255},
      {"animTrans02", 255, 0, 0, 255, 26, 102, 0}}},
};
static inline const OskPropSeenModel *osk_prop_seen_model(u64 mesh) {
    static u64 key[sizeof kOskPropSeen / sizeof kOskPropSeen[0]];
    const u32 n = (u32)(sizeof kOskPropSeen / sizeof kOskPropSeen[0]);
    for (u32 i = 0; !key[0] && i < n; i++) { /* (the first last: another thread finds all or none) */
        const u32 k = n - 1u - i;
        char path[128];
        snprintf(path, sizeof path, "meshes/%s", kOskPropSeen[k].model);
        key[k] = osk_path_key(path);
    }
    for (u32 i = 0; mesh && i < n; i++) if (key[i] == mesh) return &kOskPropSeen[i];
    return NULL;
}
/* NULL = nothing is known of that clip: all of it is seen. */
static inline const OskPropSeen *osk_prop_seen_clip(const OskPropSeenModel *m, const char *clip) {
    for (u32 i = 0; m && i < 6u && m->clip[i].clip; i++) if (!strcasecmp(m->clip[i].clip, clip)) return &m->clip[i];
    return NULL;
}
/* How much is seen `at` of the way through it (0..1). */
static inline f32 osk_prop_seen_at(const OskPropSeen *c, f32 at) {
    const f32 x = at * 255.f, top = (f32)c->top;
    f32 y = top;
    if (x < (f32)c->full) y = x <= (f32)c->up ? (f32)c->first : (f32)c->first + (top - (f32)c->first) * (x - (f32)c->up) / (f32)(c->full - c->up);
    else if (x >= (f32)c->out) y = (f32)c->last;
    else if (x > (f32)c->down) y = top + ((f32)c->last - top) * (x - (f32)c->down) / (f32)(c->out - c->down);
    return y * (1.f / 255.f);
}
#endif
