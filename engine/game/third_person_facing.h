#ifndef OSK_THIRD_PERSON_FACING_H
#define OSK_THIRD_PERSON_FACING_H

#include "game/camera.h"
#include "game/player.h"

/* Orbit an idle, unarmed player. Rejoin the view on movement or an action,
 * even on a frame with no fixed physics substep. */
static inline void osk_third_person_facing(OskPlayer *p, const OskCamera *cam, const OskInput *in,
                                           int combat, f32 dt) {
    if (cam->mode != OSK_CAMERA_THIRD || cam->vanity_active || cam->orbit != 0.f || !(dt > 0.f)) return;
    const OskGameSettings *s = p->settings;
    const u32 actions = s->btn_attack | s->btn_block | s->btn_ready | s->btn_shout | s->btn_jump;
    const int moving = in && in->lx * in->lx + in->ly * in->ly > s->stick_deadzone * s->stick_deadzone;
    const int action = in && ((in->pressed | in->buttons) & actions);
    p->lock_heading = (u8)(!combat && !moving && !action && !p->swimming && !p->attacking &&
                           !p->blocking && !p->bow_drawn && !p->weapon_drawn && !p->driven &&
                           !p->dragging && !(p->dash_t > 0.f));
    if (!p->lock_heading) p->heading = p->view_yaw;
}

#endif
