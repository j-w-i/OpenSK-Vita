#ifndef OSK_GAME_SWING_TIMES_H
#define OSK_GAME_SWING_TIMES_H
#include <string.h>

#include "anim/anim.h"
#include "asset/pak.h"

/* The swings of a greatsword, 2hm_attackright / left: the behaviour graph plays them whole, with these times, for the player as for
 * NPCs (measured in the original: the player's lands 0.75 s after the press at 1.05 times the speed, the next one follows 1.10 s
 * after it, both as with a battleaxe). The converter keeps times that count from a later cut: the blow landed before the blade did,
 * and a greatsword struck half as often again as it should. Puts them right in the loaded clip; other clips, and one already right,
 * stay as they are. */
static inline void osk_fix_swing_times(OskAnimClip *c, u64 key) {
    static u64 k[4];
    if (!k[0]) {
        k[1] = osk_path_key("meshes/actors/character/animations/2hm_attackleft.hkx");
        k[2] = osk_path_key("meshes/actors/character/_1stperson/animations/2hm_attackright.hkx");
        k[3] = osk_path_key("meshes/actors/character/_1stperson/animations/2hm_attackleft.hkx");
        k[0] = osk_path_key("meshes/actors/character/animations/2hm_attackright.hkx");
    }
    if (!c || !c->hdr || !c->base || (key != k[0] && key != k[1] && key != k[2] && key != k[3])) return;
    OskAnimEvent *ev = (OskAnimEvent *)(uintptr_t)(c->base + c->hdr->events_offset);
    const char *text = (const char *)c->base + c->hdr->events_text_offset;
    int early = 0;
    for (u32 i = 0; i < c->hdr->event_count; i++) early |= !strcmp(text + ev[i].text_offset, "HitFrame") && ev[i].time < 0.3f;
    if (!early) return;
    static const struct { const char *name; f32 t; } kAt[] = {{"preHitFrame", 0.5f}, {"weaponSwing", 0.7f}, {"HitFrame", 0.8f}, {"CastOKStart", 0.9f},
        {"AttackWinStart", 1.133f}, {"AttackWinStartLeft", 1.133f}, {"AttackWinEnd", 2.f}, {"AttackWinEndLeft", 2.f}, {"attackStop", 2.f}};
    for (u32 i = 0; i < c->hdr->event_count; i++) {
        f32 t = ev[i].time + 0.6f;
        for (u32 j = 0; j < sizeof kAt / sizeof kAt[0]; j++)
            if (!strcmp(text + ev[i].text_offset, kAt[j].name)) t = kAt[j].t;
        ev[i].time = t < c->duration ? t : c->duration;
    }
}
#endif
