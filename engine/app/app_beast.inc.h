/* The player as a werewolf, or as a vampire lord (Dawnguard). Included by app.c.
 * The original's scripts run the form (PlayerWerewolfChangeScript and the power's own effects); the player is a werewolf as long
 * as their race is WerewolfBeastRace, a vampire lord as long as it is DLC1VampireBeastRace (DLC1PlayerVampireChangeScript runs that
 * one, on what the body says of itself: it is on the ground, it hovers, it bites; engine/game/vlord.c). Then the player's own body is not shown: an actor of that race stands in its place, posed
 * by engine/game/beast.c (engine/actor/actor_beast.inc.h). Here: the change, what the buttons do, blows, howl and meal, and what
 * the form does not allow. Without werewolf.osk the actor still stands there, with the few clips every werewolf has. */
static void bk_look(f32 dt); /* app_beast_kill.inc.h */
static void race_follow(OskQuestSys *qs); /* app_vampire.inc.h */
static int bk_begin(u32 wish);
static void bk_drop(void);
#define BEAST_REF_BASE 0xFF810000u
#define BEAST_RACE 0x000CDD84u     /* WerewolfBeastRace */
#define VLORD_RACE 0x0200283Au     /* DLC1VampireBeastRace */
#define VLORD_SKIN 0x020023F5u     /* DLC1SkinNakedVampireLord */
#define VLORD_IDLE_CHANGE 0x0200C61Du /* IdleVampireLordTransformation */
#define VLORD_IDLE_BATS 0x0200BB8Bu   /* BatSprintStart */
#define VLORD_LEVITATES 0x02015FC8u   /* GLOB DLC1VampireLevitateStateGlobal: 1 on the ground, 2 above it, 3 as bats */
#define VLORD_WAIT_S 1.5f             /* on the change's last frame, till the scripts have the race changed */
/* who stands in his place, what the race strikes with bare claws, when it is over (in days passed) */
static const struct { u32 race, npc, back; f32 unarmed; } kForm[2] = {
    [OSK_BEAST_WEREWOLF] = {BEAST_RACE, 0x00023ABCu /* EncWerewolf01: nothing on it but the race's own skin */, 0x0002BA19u, OSK_BEAST_UNARMED},
    [OSK_BEAST_VLORD] = {VLORD_RACE, 0x020145A5u /* DLC1VQ02VampLordLoadDummy: its armour is on it */, 0x020071D5u, 10.f}};
#define BEAST_IDLE_CHANGE 0x0002A59Du /* IdleWerewolfTransformation */
#define BEAST_IDLE_FEED 0x000D23B7u   /* SpecialFeeding */
#define BEAST_FED_ON 0x00106396u /* PlayerWerewolfFeedVictimSpell, on the body: Dawnguard's script of its effect counts it towards a perk */
#define BEAST_WISH_S 0.35f            /* a blow asked for a little early still comes */

static struct {
    u32 ref, gen;          /* the actor; it is there from the start of the change, unseen */
    u32 world, cell;       /* where it was told to be */
    u8 on, ready, died;    /* on: the player is it */
    u8 kind;               /* OskBeastKind */
    u8 found;              /* a save was read: what he is he has been for a while */
    u8 eyes;               /* first person before it */
    u8 wish, hit, howls, feeds, heard, stood;
    f32 wish_t, pos[3], heading, was;
    u32 hurt;              /* CB.pc.hits_taken */
    u32 dressed;           /* osk_inv_equip_revision() then */
    f32 hurt_t;
    OskBeast b;
    OskVlord v;
    u8 toggles, bats;      /* asked of the vampire lord */
    OskBeastHands hands;
} BF;
static const OskBeast *beast_b(void) { return BF.kind == OSK_BEAST_VLORD ? &BF.v.b : &BF.b; }
static const OskBeastBlow *beast_blow(void) { return BF.kind == OSK_BEAST_VLORD ? osk_vlord_blow(BF.v.b.attack) : osk_beast_blow(BF.b.attack); }
static int beast_driven(f32 v[2]) { v[0] = v[1] = 0.f; return BF.kind == OSK_BEAST_VLORD ? osk_vlord_driven(&BF.v, v) : osk_beast_rooted(&BF.b, &v[1]); }

/* ---- the man who becomes a vampire lord plays one clip; a werewolf twelve, each laid over what was before within a second (0_master.hkx) */
#define CHANGE_CLIPS 12
static const char *const kChange[CHANGE_CLIPS] = {"ww_stage1", "ww_stage2", "ww_stage3", "ww_stage3b", "ww_stage4", "ww_stage4b",
                                                  "ww_stage5", "ww_stage5b", "ww_stage6", "ww_stage7", "ww_stage8", "ww_stage9"};
static const f32 kChangeNext[CHANGE_CLIPS - 1] = {0.f, 0.5f, 0.1f, 0.104f, 0.4f, 0.5f, 0.3f, 0.4f, 0.2f, 0.5f, 1.002f};
#define CHANGE_RACE_S 0.996f /* into the last one: "SetRace" */
static struct { u8 on, told, kind; f32 t; int clip[CHANGE_CLIPS]; OskBodyMix mix; } HM;

static void change_over(void) {
    if (HM.on && osk_quest_app_sys()) osk_quest_player_plays(osk_quest_app_sys(), 0);
    memset(&HM, 0, sizeof HM);
}
static void change_begin(u32 kind) {
    if (HM.on || SU.state || BF.on) return;
    if (kind == OSK_BEAST_VLORD) {
        if (!(HM.clip[0] = osk_body_clip("dlc01/mt_vampirelord_transform"))) { memset(&HM, 0, sizeof HM); return; }
    } else for (u32 i = 0; i < CHANGE_CLIPS; i++)
        if (!(HM.clip[i] = osk_body_clip(kChange[i]))) { memset(&HM, 0, sizeof HM); return; } /* (the scripts wait a while and go on) */
    HM.on = 1, HM.t = 0.f, HM.told = 0, HM.kind = (u8)kind;
    osk_quest_player_plays(osk_quest_app_sys(), 1);
}
static void change_step(f32 dt) {
    if (!HM.on) return;
    if (BF.on || CB.pc.dead) { change_over(); return; }
    HM.t += dt;
    if (HM.kind == OSK_BEAST_VLORD) {
        const f32 len = osk_body_clip_duration(HM.clip[0]);
        HM.mix.n = 1, HM.mix.l[0].clip = HM.clip[0], HM.mix.l[0].t = fminf(HM.t, len * 0.999f), HM.mix.l[0].w = 1.f;
        if (!HM.told && HM.t >= len) HM.told = 1, osk_quest_anim_event(osk_quest_app_sys(), 0x14u, "SetRace");
        if (HM.t >= len + VLORD_WAIT_S) change_over();
        return;
    }
    { /* the fur the script put on him comes through within four seconds (its alpha test's own clip) */
        const OskGpuMesh fur = osk_body_mesh("meshes/effects/fxwerewolftransitionskin.nif");
        if (fur) osk_art_clock(fur, HM.t);
    }
    HM.mix.n = 0;
    f32 from = 0.f;
    for (u32 i = 0; i < CHANGE_CLIPS && HM.t >= from; i++) {
        const f32 x = fminf(HM.t - from, 1.f);
        HM.mix.l[HM.mix.n].clip = HM.clip[i], HM.mix.l[HM.mix.n].t = HM.t - from, HM.mix.l[HM.mix.n++].w = x * x * (3.f - 2.f * x);
        if (i + 1 < CHANGE_CLIPS) { from += kChangeNext[i]; continue; }
        if (!HM.told && HM.t - from >= CHANGE_RACE_S) HM.told = 1, osk_quest_anim_event(osk_quest_app_sys(), 0x14u, "SetRace");
        if (HM.t - from >= osk_body_clip_duration(HM.clip[i])) { change_over(); return; }
    }
}

/* ---- in and out */
static int beast_on(void) { return BF.on; }
static u32 beast_race(void) { return BF.on ? kForm[BF.kind].race : 0u; }
static f32 beast_unarmed(void) { return kForm[BF.kind].unarmed; }
static f32 beast_carries(void) { return !BF.on ? 300.f : BF.kind == OSK_BEAST_VLORD ? 1000.f : 200.f; } /* RACE base carry weight */
static int beast_bone(u32 node, int hand, f32 out[12]) { /* osk_body_stand_in */
    return beast_shown() && (hand >= 0 ? osk_actors_hand_xform(BF.ref, hand, out) : osk_actors_node_xform(BF.ref, node, out));
}
/* The werewolf is to be seen (else the player's own body is: the actor is still being read, or cannot be). */
static u32 beast_ref(void) { return BF.ref; }
static int beast_shown(void) {
    OskActorState as;
    return BF.on && BF.ref && osk_actors_get_loaded(BF.ref, &as) && as.loaded;
}
int osk_app_beast_form(void) { return osk_quest_app_sys() && osk_quest_beast_form(osk_quest_app_sys()); }
/* The menus in the form: its own perks in place of the skills, and for a vampire lord the powers in place of the favorites:
 * those of DLC1VampireSpellsPowers he has (FavoritesMenu, FUN_0085c980). */
#define VLORD_POWERS 0x02019AD9u
/* The script puts armour on the player as a vampire lord: the plain one, after Kindred Judgment the royal one. (Whoever stands there
 * for him comes in the royal one, as a man.) */
u32 osk_app_beast_worn(u32 ref, u32 *armo, u32 cap, int *female) {
    u32 n = 0;
    if (!ref || ref != BF.ref) return 0;
    const OskCgLook *lk = osk_app_player_look();
    const OskInventory *inv = osk_inv_player();
    *female = lk && lk->female;
    if (*female && BF.kind == OSK_BEAST_VLORD && cap) armo[n++] = VLORD_SKIN;
    for (u32 i = 0; i < inv->n && n < cap; i++)
        if (inv->s[i].flags & OSK_INVF_EQUIPPED && inv->s[i].kind == OSK_ITEM_ARMOR) armo[n++] = inv->s[i].form;
    return n;
}
int osk_app_vampire_lord(void) { return BF.on && BF.kind == OSK_BEAST_VLORD; }
static u32 form_powers(u32 *out, u32 cap) {
    const OskQuestSys *qs = osk_quest_app_sys();
    const OskQuestTables *t = qs ? osk_quest_tables(qs) : NULL;
    const OskRecFlst *l = t && t->flst ? (const OskRecFlst *)osk_rec_find(t->flst, VLORD_POWERS) : NULL;
    const u32 *e = l ? osk_rec_list(t->flst, l->forms, 1) : NULL;
    u32 n = 0;
    for (u32 i = 0; e && i < l->forms.count && n < cap; i++) out[n++] = e[i];
    return n;
}
void osk_app_form_menus(OskUiContext *c) {
    const OskQuestSys *qs = osk_quest_app_sys();
    c->form_tree = 0, c->form_powers = NULL;
    survival_menus(c);
    if (!BF.on || !qs) return;
    const int lord = BF.kind == OSK_BEAST_VLORD;
    OskRecTree row;
    if (lord) c->form_powers = form_powers;
    if (!ui_row("PTRE", lord ? UI_TREE_VLORD : UI_TREE_WEREWOLF, &row, sizeof row)) return; /* (without Dawnguard) */
    c->form_tree = lord ? UI_TREE_VLORD : UI_TREE_WEREWOLF;
    c->form_points = (s32)osk_quest_global(qs, lord ? FORM_POINTS_VLORD : FORM_POINTS_WEREWOLF);
    c->form_progress = 0.f;
    (void)osk_quest_actor_value(qs, 0x14u, osk_av_index(lord ? "VampirePerks" : "WerewolfPerks"), 0, &c->form_progress);
}
void osk_app_beast_refuses(void) { cb_named_sound("UIMenuCancel", A.player.pos); }

static void beast_actor(int on) {
    if (on && !BF.ref) {
        const OskQuestSys *qs = osk_quest_app_sys();
        do BF.ref = BEAST_REF_BASE | (++BF.gen & 0xFFFFu);
        while (osk_actors_is_dead(BF.ref) || (qs && osk_quest_ref_dead(qs, BF.ref)));
        osk_player_render_pos(&A.player, BF.pos), BF.heading = A.player.heading;
        osk_actors_beast(BF.ref);
        osk_actors_set_presence(BF.ref, 0.f, 0.f);
        osk_actors_add_dynamic(BF.ref, kForm[BF.kind].npc);
        osk_body_stand_in(beast_bone);
        s_summon.dirty = 1;
    } else if (!on && BF.ref) {
        osk_actors_set_presence(BF.ref, 0.f, 0.f);
        osk_actors_beast(0);
        osk_body_stand_in(NULL);
        BF.ref = 0;
        s_summon.dirty = 1;
    }
}
static void beast_values(void) {
    race_follow(osk_quest_app_sys());
    app_magic_sync_afflictions(&s_bless);
    if (CB.ok) cb_apply_skills();
}
static void beast_enter(void) {
    /* SetSpeed's place: MOVT WerewolfBeast_Default_MT, WerewolfBeast_Sprint_MT */
    static const OskMoveSpeeds kSpeeds[2] = {
        {OSK_BEAST_WALK, OSK_BEAST_RUN, OSK_BEAST_WALK, OSK_BEAST_RUN, OSK_BEAST_WALK, OSK_BEAST_RUN, OSK_BEAST_WALK, OSK_BEAST_RUN},
        {0.f, 0.f, 0.f, 0.f, OSK_BEAST_SPRINT_V, OSK_BEAST_SPRINT_V, 0.f, 0.f}};
    static const OskMoveSpeeds kLord[2] = {
        {OSK_VLORD_WALK, OSK_VLORD_RUN, OSK_VLORD_WALK, OSK_VLORD_RUN, OSK_VLORD_WALK, OSK_VLORD_RUN, OSK_VLORD_WALK, OSK_VLORD_RUN},
        {0.f, 0.f, 0.f, 0.f, OSK_VLORD_SPRINT_V, OSK_VLORD_SPRINT_V, 0.f, 0.f}};
    const int lord = BF.kind == OSK_BEAST_VLORD, found = BF.found;
    beast_actor(1);
    BF.on = BF.ready = 1;
    BF.toggles = BF.bats = 0;
    BF.died = BF.wish = BF.hit = BF.howls = BF.feeds = 0;
    BF.was = A.player.heading;
    BF.hurt = CB.pc.hits_taken;
    memset(&BF.hands, 0, sizeof BF.hands);
    if (lord) osk_vlord_begin(&BF.v, A.frame_index * 2654435761u, !found, found && osk_quest_global(osk_quest_app_sys(), VLORD_LEVITATES) > 1.5f);
    else osk_beast_begin(&BF.b, A.frame_index * 2654435761u);
    osk_actors_set_presence(BF.ref, 1.f, 0.f);
    A.player.form = lord ? kLord : kSpeeds;
    A.player.sneaking = 0;
    if (!CB.pc.dead) CB.pc.action = OSK_BODY_ACT_NONE;
    if (lord) {
        change_over();
        beast_values();
        OSK_LOGI("app: the player is a vampire lord (%08x%s)", (unsigned)BF.ref, found ? ", as the save has it" : "");
        return;
    }
    osk_blessings_set_werewolf(&s_bless, 1);
    osk_blessings_beast_form_start(&s_bless);
    beast_values();
    app_magic_howls(1);
    OSK_LOGI("app: the player is a werewolf (%08x)", (unsigned)BF.ref);
}
static void beast_leave(void) {
    if (KM.plays && KM.beast) km_end();
    bk_drop();
    BF.on = 0;
    beast_actor(0);
    A.player.form = NULL;
    A.player.driven = 0;
    CB.pc.weapon_drawn = 0;
    if (!CB.pc.dead) CB.pc.action = OSK_BODY_ACT_NONE;
    if (BF.kind == OSK_BEAST_WEREWOLF) osk_blessings_beast_form_end(&s_bless);
    beast_values();
    app_magic_howls(0);
    OSK_LOGI("app: the player is a person again");
}
/* A new game, a loaded save: nothing of it is left; what the save says starts it again. */
static void beast_forget(void) {
    bk_drop();
    change_over();
    beast_actor(0);
    A.player.form = NULL;
    A.player.driven = 0;
    app_magic_howls(0);
    const u32 gen = BF.gen;
    memset(&BF, 0, sizeof BF);
    BF.gen = gen, BF.found = 1;
}
static f32 beast_time_left(OskQuestSys *qs) { /* the form's, in seconds as the player's clock has them */
    const f32 ts = A.env_ok && A.env.timescale > 0.f ? A.env.timescale : 20.f;
    return fmaxf(0.f, (osk_quest_global(qs, kForm[BF.kind].back) - app_game_days_now()) * 86400.f / ts);
}
/* Once a frame, before the player's step. */
static void beast_tick(f32 dt) {
    OskQuestSys *qs = osk_quest_app_sys();
    if (!qs || dt <= 0.f) return;
    const u32 race = osk_quest_player_race(qs);
    const int changes = osk_quest_beast_form(qs), is = race == BEAST_RACE || race == VLORD_RACE;
    const u8 kind = is ? race == VLORD_RACE : HM.on ? HM.kind : BF.kind;
    if (kind != BF.kind && !BF.on) beast_actor(0), BF.kind = kind;
    if (is && !BF.on) beast_enter();
    else if (!is && BF.on) beast_leave();
    BF.found = 0;
    if (BF.ref && BF.dressed != osk_inv_equip_revision()) BF.dressed = osk_inv_equip_revision(), osk_actors_body_changed(BF.ref);
    if (changes || BF.on) {
        if (!BF.on && !BF.ref) { /* it begins: read what it takes meanwhile */
            mount_off_now();
            beast_actor(1);
        }
        (void)osk_actors_beast_load(BF.kind);
        if (A.camera.mode == OSK_CAMERA_FIRST) A.camera.mode = OSK_CAMERA_THIRD, BF.eyes = 1;
    } else {
        beast_actor(0);
        if (BF.eyes && A.camera.mode == OSK_CAMERA_THIRD) A.camera.mode = OSK_CAMERA_FIRST; /* SetBeastForm(false) */
        BF.eyes = 0;
    }
    change_step(dt);
    if (!BF.on) return;
    if (BF.kind == OSK_BEAST_WEREWOLF) s_bless.beast_form_time_left_s = beast_time_left(qs);
    const u32 shout = osk_quest_equipped_shout(qs, 0x14u);
    if (shout) (void)app_magic_hold(shout, OSK_APP_HAND_VOICE, 1);
    if (BF.world != (DR.interior ? 0 : DR.cur_world) || BF.cell != (DR.interior ? DR.interior_cell : 0)) {
        BF.world = DR.interior ? 0 : DR.cur_world, BF.cell = DR.interior ? DR.interior_cell : 0;
        s_summon.dirty = 1;
    }
}
/* Where the actor is (q3_actor_ref_state). */
static int beast_ref_state(u32 ref, OskActorRefState *out) {
    if ((ref & 0xFFFF0000u) != BEAST_REF_BASE) return 0;
    out->enable = ref == BF.ref ? 0 : 1;
    if (out->enable) return 1;
    out->moved = out->place = 1;
    memcpy(out->pos, BF.pos, 12);
    out->heading = BF.heading;
    out->world = DR.interior ? 0 : DR.cur_world;
    out->cell = DR.interior ? DR.interior_cell : 0;
    return 1;
}
static u32 beast_directive(OskActorDirective *ad) {
    if (!BF.ref) return 0;
    memset(ad, 0, sizeof *ad);
    ad->kind = 5;
    memcpy(ad->goal, BF.pos, 12);
    ad->heading = BF.heading;
    ad->beast = BF.kind == OSK_BEAST_VLORD ? &BF.v.shown : &BF.b.pose;
    return BF.ref;
}

/* ---- the buttons (combat_filter_input) */
static void beast_input(OskInput *in, f32 dt) {
    const OskGameSettings *s = &A.settings;
    if (HM.on) in->lx = in->ly = 0.f, in->buttons = in->pressed = 0; /* he doubles over */
    if (!BF.on) return;
    const int may = !CB.pc.dead && !osk_dialogue_active() && !KM.plays && dt > 0.f;
    u32 w = osk_beast_hands(&BF.hands, may && (in->buttons & s->btn_block), may && (in->buttons & s->btn_attack), CB.pc.power_hold_s, dt);
    if (may && (in->pressed & s->btn_ready)) BF.ready ^= 1;
    else if (w && !BF.ready) BF.ready = 1, w = 0, BF.hands.hold = 0; /* the claws first */
    if ((w == OSK_BEAST_W_LEFT_POWER || w == OSK_BEAST_W_RIGHT_POWER) && CB.pc.av.cur[OSK_AV_STAMINA] <= 0.f)
        w = 0, CB.stamina_flash = 1;
    if (w == OSK_BEAST_W_BOTH && CB.pc.av.cur[OSK_AV_STAMINA] <= 0.f && !A.player.sprinting) w = OSK_BEAST_W_RIGHT, CB.stamina_flash = 1;
    if (w) BF.wish = (u8)w, BF.wish_t = BEAST_WISH_S;
    else if (BF.wish && !(BF.wish <= OSK_BEAST_W_RIGHT && beast_b()->state == OSK_BEAST_ST_ATTACK) && (BF.wish_t -= dt) <= 0.f) BF.wish = 0; /* (a swing waits for the one before it: InitiateStart) */
    f32 way[2];
    u32 no = s->btn_block | s->btn_attack | s->btn_ready | s->btn_sneak | s->btn_view;
    if (may && BF.kind == OSK_BEAST_VLORD && (in->pressed & s->btn_sneak)) BF.toggles = 1;
    if (beast_driven(way)) no |= s->btn_jump | s->btn_sprint;
    in->buttons &= ~no, in->pressed &= ~no;
    if (BF.kind == OSK_BEAST_VLORD) return;
    if (app_magic_howl_asked()) BF.howls = 1, OSK_LOGI("beast: howls");
}

/* ---- what it does */
static void beast_event(void *user, u32 kind, const char *name) {
    (void)user;
    const f32 at[3] = {BF.pos[0], BF.pos[1], BF.pos[2] + 90.f};
    OskActorHeard o;
    switch (kind) {
    case OSK_BEAST_EV_SOUND: cb_named_sound(name, at); break;
    case OSK_BEAST_EV_FOOT:
        if (osk_actors_heard(BF.ref, &o))
            osk_strike_step(osk_strike_feet(osk_strike_race(beast_race()), 0), beast_b()->speed > 200.f, name, osk_strike_ground(A.col, BF.pos), BF.pos, 1.f);
        break;
    case OSK_BEAST_EV_HIT: BF.hit = 1; break;
    case OSK_BEAST_EV_BITE: {
        const f32 h = BF.heading, mouth[3] = {BF.pos[0] + 60.f * sinf(h), BF.pos[1] + 60.f * cosf(h), BF.pos[2] + 25.f}, up[3] = {0.f, 0.f, 1.f};
        fxe_once(FXM_BLOOD, mouth, up, 2, 1.f);
        break;
    }
    case OSK_BEAST_EV_HOWL: app_magic_howl(); break;
    case OSK_VLORD_EV_SCRIPT:
        OSK_LOGI("vampire lord: %s", name);
        osk_quest_anim_event(osk_quest_app_sys(), 0x14u, name);
        break;
    default: break;
    }
}
/* After the player's step: what it does now, and how it is posed. */
static void beast_step(f32 dt) {
    if (!BF.ref || dt <= 0.f) return;
    osk_player_render_pos(&A.player, BF.pos);
    BF.heading = A.player.heading;
    if (!BF.on) return;
    if (CB.pc.dead) {
        if (!BF.died && beast_shown()) {
            BF.died = 1;
            cb_named_sound(BF.kind == OSK_BEAST_VLORD ? "NPCVampireLordDeath" : "NPCWerewolfDeath", BF.pos);
            osk_actors_command(BF.ref, OSK_ACTOR_CMD_DIE);
        }
        return;
    }
    OskBeastIn in;
    memset(&in, 0, sizeof in);
    const f32 c = cosf(BF.heading), s = sinf(BF.heading), *v = A.player.vel;
    in.vel[0] = v[0] * c - v[1] * s, in.vel[1] = v[0] * s + v[1] * c, in.vz = v[2];
    in.turn = wrapf_pi(BF.heading - BF.was) / dt;
    BF.was = BF.heading;
    in.grounded = A.player.grounded || A.player.wedged, in.jumped = A.player.jumped;
    in.swim = A.player.swimming, in.sprint = A.player.sprinting;
    in.ready = BF.ready, in.wish = BF.wish;
    const int down = osk_body_act_down(CB.pc.action), stood = CB.pc.action != OSK_BODY_ACT_STAGGER && !down;
    if (!stood && BF.stood) in.stagger = down ? 2 : 1;
    BF.stood = (u8)stood;
    in.howl = BF.howls, in.feed = BF.feeds;
    BF.howls = BF.feeds = 0;
    const OskBeast *b = beast_b();
    if (in.wish && in.ready && (BF.kind == OSK_BEAST_VLORD ? osk_vlord_can(&BF.v, in.wish) : osk_beast_can(&BF.b, in.wish)) && bk_begin(in.wish)) BF.wish = in.wish = 0;
    const u8 was = b->state, attack = b->attack;
    const f32 t = b->t;
    if (BF.kind == OSK_BEAST_VLORD) {
        OskVlordIn vi = {.b = in, .toggle = BF.toggles, .bats = BF.bats};
        OskBodyMagicHand hand[2];
        osk_body_magic_state(hand);
        for (int h = 0; h < 2; h++) {
            const int on = hand[h].kind >= OSK_BODY_MAG_AIMED_CONC;
            vi.hand[h] = hand[h].state == OSK_BODY_MAG_CHARGING || hand[h].state == OSK_BODY_MAG_READY ? OSK_VLORD_H_CHARGE
                       : hand[h].state == OSK_BODY_MAG_CASTING ? (on ? OSK_VLORD_H_STREAM : OSK_VLORD_H_LOOSE)
                       : hand[h].state == OSK_BODY_MAG_RELEASE && !on ? OSK_VLORD_H_LOOSE : OSK_VLORD_H_NONE;
        }
        /* on foot onto the water: it rises, and over it does not come down (IDLE VampireLordFloatOverTheWater) */
        f32 top;
        if (A.player.water_walk && A.col && osk_collision_water_height(A.col, A.player.pos, &top) && A.player.pos[2] > top - 48.f && A.player.pos[2] < top + 4.f)
            vi.toggle = (u8)(!BF.v.air && osk_vlord_free(&BF.v));
        BF.toggles = BF.bats = 0;
        osk_vlord_step(&BF.v, &vi, dt, beast_event, NULL);
    } else osk_beast_step(&BF.b, &in, dt, beast_event, NULL);
    if (b->state == OSK_BEAST_ST_ATTACK && (was != OSK_BEAST_ST_ATTACK || b->attack != attack || b->t < t)) { /* a blow begins */
        const OskBeastBlow *bl = beast_blow();
        BF.wish = 0;
        OSK_LOGI("beast: blow %u", (unsigned)b->attack);
        CB.pc.attacks++, CB.pc.combat_t = 0.f;
        if (bl->stamina > 0.f) osk_av_spend(&CB.pc.av, OSK_AV_STAMINA, osk_combat_power_attack_cost_ex(0.f, bl->stamina, 0, &CB.gmst), &CB.gmst);
    }
}

/* ---- its blows (combat_frame) */
static void beast_strikes(OskAppFrame *F) {
    const OskBeastBlow *bl = beast_blow();
    const f32 yaw = A.player.heading, qd[2] = {sinf(yaw), cosf(yaw)}, o[3] = {A.player.pos[0], A.player.pos[1], A.player.pos[2] + 80.f};
    OskHit h = CB.pc.weapon;
    u8 hit[64] = {0};
    int struck = 0;
    if (bl->power) h.power_mult = bl->damage;
    else h.weapon_damage *= bl->damage;
    { /* what lies loose there is knocked along */
        const f32 r = OSK_BEAST_REACH * 0.75f, sv = bl->power ? 420.f : 260.f;
        const f32 at[3] = {o[0] + qd[0] * r, o[1] + qd[1] * r, A.player.pos[2] + 70.f}, v[3] = {(qd[0] + qd[1] * 0.5f) * sv, (qd[1] - qd[0] * 0.5f) * sv, 60.f};
        app_phys_hit(at, v, r * 0.6f);
    }
    if (osk_combat_arc_hits(o, yaw, OSK_BEAST_REACH, bl->strike * 0.0174533f, CB.caps, CB.cap_n, hit)) {
        const u32 i = cb_aimed_at(hit);
        if (i < CB.cap_n && !cb_blow_stops(&CB.caps[i], 0, bl->power ? OSK_QHIT_POWER : 0u)) {
            const u32 ref = CB.cap_ref[i];
            s_beast_blow = bl;
            struck = cb_player_strikes(i, h, bl->power);
            s_beast_blow = NULL;
            if (struck && bl->spell) s_script_caster = 0x14u, app_magic_spell_reaches(0x14u, bl->spell, ref, script_spell_hit);
            if (struck && bl->knocks && !osk_actors_is_dead(ref)) {
                cb_throw(ref, A.player.pos, bl->knocks);
            }
        } else struck = i < CB.cap_n;
    }
    if (struck) CB.pc.hits_dealt++;
    else cb_strikes_object(&F->view, OSK_BEAST_REACH + 60.f, 0, bl->power ? OSK_QHIT_POWER : 0u, cb_object_damage(h, bl->power, 0));
}
static void beast_combat(OskAppFrame *F, f32 dt) {
    if (!BF.on) { BF.hit = 0; return; }
    if (dt > 0.f) bk_look(dt);
    A.player.driven = (u8)beast_driven(A.player.drive);
    A.player.holds = 0;
    CB.pc.weapon_drawn = A.player.weapon_drawn = BF.ready;
    if (BF.hit && !CB.pc.dead) beast_strikes(F);
    BF.hit = 0;
    BF.hurt_t -= dt;
    if (CB.pc.hits_taken != BF.hurt && !CB.pc.dead && BF.hurt_t <= 0.f && BF.kind == OSK_BEAST_WEREWOLF) cb_named_sound("NPCWerewolfInjured", BF.pos), BF.hurt_t = 1.f;
    BF.hurt = CB.pc.hits_taken;
}
static void beast_body(OskBodyFrame *bf) {
    if (HM.on) bf->mix = &HM.mix, bf->weapon_drawn = 0;
}

/* ---- what it can touch: the perk PlayerWerewolfFeed (0002BA1D) says so */
static int beast_barred(u32 ref) { return BF.on && (!ref || osk_pperk_activation_blocked(app_player_perks(), ref)); }
static int beast_feed(u32 body) { /* CROSS at a body; what it heals (WerewolfFeed: 50, with Gorging 100) the script casts */
    if (!BF.on || BF.kind != OSK_BEAST_WEREWOLF) return 0;
    if (BF.b.state == OSK_BEAST_ST_FEED || !A.player.grounded) return 1;
    if (osk_quest_werewolf_feeds(osk_quest_app_sys(), body)) {
        BF.feeds = 1;
        s_script_caster = 0x14u;
        app_magic_spell_reaches(0x14u, BEAST_FED_ON, body, script_spell_hit);
        OSK_LOGI("app: the werewolf feeds on %08x", (unsigned)body);
    }
    return 1;
}
/* A loaded game. Up to 1.5.1 the meals of a werewolf were counted here alone and never reached Dawnguard's script: they are handed
 * over as DLC1WerewolfFeedPointsScript would have counted them, once. And each perk of a form stood twice in the statistics. */
static void beast_old_meals(OskQuestSys *qs) {
    enum { TOTAL = 0x02017E91, MOST = 0x02017E8F, POINTS = 0x0200693D, NEXT = 0x0200693C };
    const f32 most = qs ? osk_quest_global(qs, MOST) : 0.f;
    if (most < 1.f) return; /* without Dawnguard */
    const OskPlayerSkills *sk = app_skills();
    u32 meals = osk_blessings_old_meals(&s_bless);
    s32 perks[2] = {0, 0};
    for (u32 i = 0; sk && i < sk->perk_count; i++) {
        const u32 tree = ui_perk_tree(sk->perks[i]);
        perks[0] += tree == UI_TREE_WEREWOLF, perks[1] += tree == UI_TREE_VLORD;
    }
    osk_stat_lower("NumWerewolfPerks", perks[0]), osk_stat_lower("NumVampirePerks", perks[1]);
    if (!meals) return;
    f32 have = osk_quest_global(qs, POINTS), next = osk_quest_global(qs, NEXT), total = osk_quest_global(qs, TOTAL), free_ = osk_quest_global(qs, FORM_POINTS_WEREWOLF);
    OSK_LOGI("beast: %u meals from before count towards perks", (unsigned)meals);
    for (; meals; meals--) {
        have += 1.f;
        if (total < most && have >= next) have -= next, next += 2.f, total += 1.f, free_ += 1.f;
    }
    osk_quest_set_global(qs, POINTS, have), osk_quest_set_global(qs, NEXT, next), osk_quest_set_global(qs, TOTAL, total), osk_quest_set_global(qs, FORM_POINTS_WEREWOLF, free_);
    osk_quest_actor_value_set(qs, 0x14u, "WerewolfPerks", OSK_QAV_SET, next > 0.f ? 100.f * have / next : 0.f);
}
/* Actor.PlayIdle on the player. */
static int beast_idle(u32 idle) {
    if (idle == BEAST_IDLE_CHANGE) change_begin(OSK_BEAST_WEREWOLF);
    else if (idle == VLORD_IDLE_CHANGE) change_begin(OSK_BEAST_VLORD);
    else if (idle == VLORD_IDLE_BATS && BF.on && BF.kind == OSK_BEAST_VLORD) BF.bats = 1;
    else if (idle == BEAST_IDLE_FEED && BF.on && BF.kind == OSK_BEAST_WEREWOLF) BF.feeds = BF.b.state != OSK_BEAST_ST_FEED;
    else return 0;
    return 1;
}
