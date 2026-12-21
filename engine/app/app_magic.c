/* App glue for engine/magic (Agent M1). See app_magic.h. */
#include "app/app_magic.h"
#include "app/app_physics.h"
#include "app/app.h"

#include <osk/records_ext.h>
#include <osk/records.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "actor/actor.h"
#include "audio/audio.h"
#include "core/log.h"
#include "asset/stream.h"
#include "core/profile.h"
#include "game/collision.h"
#include "game/player_body.h"
#include "game/fx_conds.h"
#include "game/perks.h"
#include "game/rec_lookup.h"
#include "game/blessings.h"
#include "game/stats.h"
#include "inventory/inventory.h"
#include "app/app_skills.h"
#include "app/people.h"
#include "magic/magic_data.h"
#include "quest/quest.h"
#include "ui/ui.h"
#include <osk/records_magic.h>
#include "magic/magic_fx.h"
#include "dialogue/dialogue.h"
#include "app/fx_art.h"
#include "platform/file.h"

/* Native Skyrim LE starting spells: NPC_ Player (0x00000007) SPLO = Flames + Healing (+ PCHealRateCombat ability);
 * MQ101QuestScript.AddRaceSpells grants Breton -> Conjure Familiar, Dark Elf -> Sparks, High Elf -> Fury.
 * Firebolt and Candlelight are NOT starting spells (used only on demand by automagic capture scenarios). */
#define NPC_PLAYER 0x00000007u
#define RACE_BRETON 0x00013741u
#define RACE_DARK_ELF 0x00013742u
#define RACE_HIGH_ELF 0x00013743u
#define RACE_NORD 0x00013746u
#define SPL_FLAMES 0x00012FCDu
#define SPL_SPARKS 0x0002DD2Au
#define SPL_FROSTBITE 0x0002B96Bu
#define SPL_FIREBOLT 0x00012FD0u
#define SPL_ICE_SPIKE 0x0002B96Cu
#define SPL_LIGHTNING_BOLT 0x0002DD29u
#define SPL_HEALING 0x00012FCCu
#define SPL_LESSER_WARD 0x00013018u
#define SPL_CANDLELIGHT 0x00043324u
#define SPL_OAKFLESH 0x0005AD5Cu
#define SPL_FURY 0x0004DEEBu
#define SPL_CONJURE_FAMILIAR 0x000640B6u
#define SHO_UNRELENTING_FORCE 0x00013E07u
/* T-QUEST6: the main quest's shouts (Skyrim.esm SHOU) */
#define SHO_WHIRLWIND_SPRINT 0x0002F7BAu
#define SHO_DRAGONREND 0x00044250u
#define SHO_CLEAR_SKIES 0x0003CD34u
/* T-QUEST7: Fire Breath (MQ204: Paarthurnax asks for it) and Call Dragon (MQ301: Odahviing) */
#define SHO_FIRE_BREATH 0x0003F9EAu
#define SHO_CALL_DRAGON 0x00046B8Cu
static const u32 kShouts[] = {SHO_UNRELENTING_FORCE, SHO_WHIRLWIND_SPRINT, SHO_DRAGONREND, SHO_CLEAR_SKIES, SHO_FIRE_BREATH, SHO_CALL_DRAGON};
#define MAX_SHOUTS 32
static const u32 kPlayerFallback[] = {SPL_FLAMES, SPL_HEALING};
#define MAX_SPELLS 128
#define MAX_POWERS 16
#define MAX_ABILITIES 64
#define SAVED_ABILITIES 32 /* in a save; those of perks come back with the perks */
#define MAX_SOUL_TRAPPED 16
#define ABILITY_AV_MAX OSK_AV_NAMED_COUNT
#define APP_MAGIC_CHUNK_ABLP OSK_FOURCC('A', 'B', 'L', 'P')
#define APP_MAGIC_ABLP_VER 1u
#define SHOUT_TAP_S 0.25f   /* SQUARE shorter than this = draw / sheathe */
#define RES_CACHE 48

typedef struct AppMagicAblpSave {
    u32 version;
    u32 ability_count;
    u32 power_count;
    u32 reserved;
    u32 abilities[SAVED_ABILITIES];
    u32 powers[MAX_POWERS];
} AppMagicAblpSave;

enum { SC_FLAMES = 0, SC_SPARKS, SC_FIREBOLT, SC_HEALING, SC_FORCE, SC_CANDLE, SC_COUNT };
static const char *const kScenario[SC_COUNT] = {"flames", "sparks", "firebolt", "healing", "force", "candle"};

static struct {
    int ok, audio_ok;
    OskMagic m;
    OskMagicData data;
    OskMagicSpell spells[MAX_SPELLS];
    f32 spell_raw_cost[MAX_SPELLS]; /* unmodified SPEL base_cost (before Fortify <School> reduction) */
    u32 spell_n;
    OskMagicShout shouts[MAX_SHOUTS]; /* T-QUEST6: every shout the app can use (kShouts order) */
    u8 shout_ok[MAX_SHOUTS];
    u32 shout_woops[MAX_SHOUTS][3];
    int cur_shout;           /* index into shouts of the voice slot, -1 none */
    int have_shout;          /* any shout loaded */
    u32 powers[MAX_POWERS], power_n;       /* SPEL forms: race + dynamically learned powers */
    u32 abilities[MAX_ABILITIES], ability_n; /* SPEL forms: race + Standing Stones + shrines + diseases */
    u32 race_powers[8], race_power_n;      /* subset granted by the current RACE */
    u32 race_abilities[8], race_ability_n; /* subset granted by the current RACE */
    u32 perk_abilities[MAX_ABILITIES], perk_ability_n; /* subset given by perks */
    u32 player_race, race_spell; /* active RACE form and racial bonus starting spell (if any) */
    OskMagicShout power;     /* the one in the voice slot: a shout of one word, ready again after a day */
    f32 other_cooldown;      /* of shouts while a power is in the slot, and the other way round */
    u32 shouts_seen;         /* OskMagic.shouts already reported to on_shout */
    u32 (*on_shout)(u32 shout, u32 level, u32 spell, const f32 dir[3], u32 *reached, u32 cap);
    int equipped[OSK_MAGIC_HANDS]; /* index into spells, -1 = weapon / shield */
    u32 staff_weap[OSK_MAGIC_HANDS], staff_ench[OSK_MAGIC_HANDS]; /* a staff in the hand (WEAP, its ENCH), 0 none */
    OskMagicSpell staff_spell[OSK_MAGIC_HANDS]; /* what it casts (osk_magic_load_ench) */
    OskActorValues *pav;
    f32 skill_acc[5];        /* T-SKILLS: base XP of the five schools not yet reported (concentration casts) */
    f32 skill_acc_t;
    f32 player_res[OSK_MAGIC_RES_COUNT];
    f32 ability_av[ABILITY_AV_MAX]; /* passive constant AV bonuses from active abilities/blessings/diseases */
    AppMagicHitFn on_hit;
    void (*on_cast)(u32 spell);
    void (*on_effect)(u32 ref, u32 spell, u32 mgef);
    void (*on_effect_ex)(u32 ref, u32 spell, u32 mgef, u32 caster, f32 duration, f32 magnitude);
    void (*on_word_unlocked)(u32 shout);
    int silent;              /* a script's cast: it tells the quests itself */
    OskMagicSpell fx_spell;  /* the last one effect_report looked up */
    struct { u32 id, spell, mgef; } fx_script[8]; /* script effects reaching somebody, until their own event tells how long */
    u32 fx_script_n;
    void (*on_equip_shout)(u32 shout);
    int (*shout_words)(const u32 words[3]);
    int (*shout_learned)(const u32 words[3]);
    int (*has_perk)(u32 perk);
    int (*unlock_shout)(u32 shout_form, const u32 words[3]);
    void (*on_special)(u32 target_ref, const OskMagicSpecialEvent *e);
    void (*on_ability_changed)(u32 spell, int added);
    void (*on_notice)(const char *msg);
    char last_notice[96];
    f32 notice_t;
    struct { u32 ref; f32 remaining; } soul_trapped[MAX_SOUL_TRAPPED];
    u32 bound_weapon;
    f32 bound_remaining;
    f32 detect_life_radius, detect_life_remaining;
    u32 shout_n;
    int unarmored;
    f32 absorb_chance;
    f32 school_cost_pct[5];
    f32 shout_cd_mult, rest_mag_pct, ill_mag_pct;
    int in_combat;
    u32 shout_words_n;       /* T-QUEST5: how many words of the voice-slot shout the player can use */
    f32 last_dt;             /* effective dt carried from app_magic_pre_body -> app_magic_post_body */
    u64 frame_t0;            /* frame start timestamp */
    const OskCollisionWorld *col;
    /* input */
    u8 held[OSK_MAGIC_HANDS], shout_held, sq_down;
    u8 shout_long_said;      /* issue #4: the held shout's "Fus..." was said */
    f32 sq_t;
    /* T-HUD2 HUD events, latched until app_magic_hud_state() reads them */
    u8 ev_magicka, ev_shout;
    u32 fizzles_seen;
    /* menu */
    int menu, menu_sel;
    /* NPC resistances (race + NPC ability spells), by actor ref */
    /* T-P4: NPC_ spell lists are outside the resident NPC_ rows: streamed on first sight (was 1 sync read) */
    struct { u32 ref; f32 res[OSK_MAGIC_RES_COUNT]; OskStreamId sid; u32 forms[24]; u32 race_k; u8 pending, type, forms_n, pad_rc; f32 level;
             f32 regen[APP_MAGIC_REGEN_AVS]; /* what its race and own abilities do to the regen AVs (app_magic_npc_regen) */ } rc[RES_CACHE];
    u32 rc_n;
    u32 cap_npc[OSK_MAGIC_MAX_TARGETS], cap_ref[OSK_MAGIC_MAX_TARGETS], cap_n;
    OskRecLookup npc, race, lvsp, weap;
    /* this frame's actors (app_magic_pre_body): NPC casters aim at them */
    const OskCombatCapsule *fcaps;
    const u32 *fcap_ref;
    u32 fcap_n;
    f32 pfeet[3], peye_h;
    /* automagic */
    int autoplay, auto_all, auto_showcase;
    u32 auto_sc;
    f32 auto_step, auto_t, auto_phase_t;
    int auto_equipped_sc, auto_candle_done;
    f32 target_dist;
    f32 freeze_t;            /* capture aid: magic + fx frozen (world keeps running) so 1 s window shots catch events */
    u32 freezes;
    u8 freeze_pending;
    f32 freeze_delay;        /* streams: let the particles reach the target first */
    /* stats / logs */
    u32 frame, sounds_played, sounds_missing, hits_logged;
    u32 missing_sndr[16], missing_n;
    u32 frame_us, frame_us_max;
    u32 lights, peak_lights;  /* magic point lights merged this frame / max (of 4 total) */
    u32 busy_frames;         /* frames with a cast, projectile, wave or visual effect alive */
    u64 busy_us;
    u32 peak_draws, peak_tris;
    f32 peak_px;
    char status[384];
    int (*aim_ref)(u32 kinds, const f32 from[3], const f32 dir[3], f32 range, OskMagicRefInfo *out);
    u32 (*guide_path)(const f32 from[3], f32 (*out)[3], u32 cap);
    u32 (*actor_flags)(u32 ref);
    void (*on_blast)(const f32 pos[3], int area);
    /* effects and keywords of the player's abilities (constant effects live outside the magic module's active list) */
    struct { u32 spell, mgef; f32 mag; } ab_fx[128];
    u32 ab_fx_n, ab_kw[128], ab_kw_n;
    int (*cond)(const OskRecCond *c, u32 n); /* conditions asked of the player (app_magic_set_cond_fn) */
    f32 ab_cond_t;           /* seconds till the conditions of the abilities are asked again */
    u32 ab_on[MAX_ABILITIES / 4u]; /* 8 bits an ability: which of its effects act */
    u32 ability_rev;
    u32 affliction[5];       /* powers granted by the vampire stage: sight, servant, seduction, embrace, drain */
    u8 vampire;              /* undead for Necromage */
    u8 bless_known;          /* app_magic_sync_afflictions ran: bless_res replaces shared_res */
    f32 shared_av[ABILITY_AV_MAX], shared_res[OSK_MAGIC_RES_COUNT]; /* part of ability_av / player_res OskBlessings also gives */
    f32 bless_res[OSK_MAGIC_RES_COUNT]; /* resistances from stones, blessings, vampirism */
} M;

/* ------------------------------------------------------------------ hooks */
static int rc_find(u32 ref) {
    for (u32 i = 0; i < M.rc_n; i++)
        if (M.rc[i].ref == ref) return (int)i;
    return -1;
}

/* The regen actor values abilities change: HealRate, MagickaRate, StaminaRate, CombatHealthRegenMult, HealRateMult,
 * MagickaRateMult, StaminaRateMult (Skyrim AV indices) */
static const s32 kRegenAv[APP_MAGIC_REGEN_AVS] = {27, 28, 29, 134, 155, 156, 157};
static void regen_from_spells(const u32 *forms, u32 k, f32 out[APP_MAGIC_REGEN_AVS]) {
    memset(out, 0, sizeof(f32) * APP_MAGIC_REGEN_AVS);
    for (u32 i = 0; i < k; i++) {
        OskRecSpel s;
        if (!forms[i] || !osk_rec_lookup_row(&M.data.spel, forms[i], &s, sizeof s) || s.type != OSK_SPEL_ABILITY) continue;
        u32 e[8 * 4];
        const u32 n = osk_rec_lookup_list(&M.data.spel, s.effects, 4, e, 8);
        for (u32 j = 0; j < n; j++) {
            OskRecMgef m;
            if (!osk_rec_lookup_row(&M.data.mgef, e[j * 4], &m, sizeof m) || m.conditions) continue;
            if (m.archetype != OSK_MGEF_ARCH_VALUE_MOD && m.archetype != OSK_MGEF_ARCH_PEAK_VALUE_MOD) continue;
            for (int a = 0; a < APP_MAGIC_REGEN_AVS; a++)
                if (m.actor_value == kRegenAv[a]) {
                    f32 mag = 0.f;
                    memcpy(&mag, &e[j * 4 + 1], 4);
                    out[a] += (m.flags & OSK_MGEF_F_DETRIMENTAL) ? -mag : mag;
                }
        }
    }
}

int app_magic_npc_regen(u32 ref, f32 out[APP_MAGIC_REGEN_AVS]) {
    const int i = rc_find(ref);
    if (i < 0 || M.rc[i].pending) return 0;
    memcpy(out, M.rc[i].regen, sizeof M.rc[i].regen);
    return 1;
}

f32 app_magic_player_regen_av(s32 skyrim_av) { return app_magic_av_bonus_own(skyrim_av); }

static const f32 *npc_resist(u32 ref) {
    int i = rc_find(ref);
    return i >= 0 && !M.rc[i].pending ? M.rc[i].res : NULL;
}

/* T-P4: the NPC's own spell list arrived (race spells were copied from the resident RACE table at request time) */
static void npc_list_done(void *user, OskStreamId id, OskResult r, void *dst, u32 size) {
    (void)dst;
    u32 slot = (u32)(uintptr_t)user;
    if (slot >= RES_CACHE || M.rc[slot].sid != id || !M.rc[slot].pending) return; /* slot reused: buffer is in M */
    M.rc[slot].sid = 0;
    M.rc[slot].pending = 0;
    if (r != OSK_OK) return;
    u32 kn = size / 4u, k = M.rc[slot].race_k;
    memmove(M.rc[slot].forms + kn, M.rc[slot].forms + 12, k * 4u); /* [npc list | race list] */
    M.rc[slot].forms_n = (u8)(kn + k);
    if (kn + k) osk_magic_resist_from_spells(&M.data, M.rc[slot].forms, kn + k, M.rc[slot].res);
    regen_from_spells(M.rc[slot].forms, kn + k, M.rc[slot].regen);
}

/* ActorType* keywords (Skyrim.esm KYWD) -> the creature bits spell conditions ask for */
static u32 type_of_keywords(const u32 *kw, u32 n) {
    u32 t = 0;
    for (u32 i = 0; i < n; i++)
        switch (kw[i]) {
        case 0x00013796u: t |= OSK_MTGT_UNDEAD; break;
        case 0x00013797u: t |= OSK_MTGT_DAEDRA; break;
        case 0x00035D59u: t |= OSK_MTGT_DRAGON; break;
        case 0x0001397Au: t |= OSK_MTGT_DWARVEN; break;
        case 0x00013798u: t |= OSK_MTGT_ANIMAL; break;
        default: break;
        }
    return t;
}

static void npc_resist_cache(u32 ref, u32 npc_id) { /* first sight, at most once per ref */
    if (rc_find(ref) >= 0 || !M.data.ok) return;
    u32 slot = M.rc_n < RES_CACHE ? M.rc_n++ : (ref % RES_CACHE);
    if (M.rc[slot].pending && M.rc[slot].sid && osk_stream_cancel(M.rc[slot].sid) == 0) return; /* read running into it */
    M.rc[slot].ref = ref;
    M.rc[slot].pending = 0;
    M.rc[slot].sid = 0;
    memset(M.rc[slot].res, 0, sizeof M.rc[slot].res);
    memset(M.rc[slot].regen, 0, sizeof M.rc[slot].regen);
    M.rc[slot].type = 0;
    M.rc[slot].forms_n = 0;
    M.rc[slot].level = 0.f;
    OskRecNpc n;
    OskRecRace r;
    u32 *forms = M.rc[slot].forms, k = 0, kr = 0, off = 0, bytes = 0, traits = npc_id, spells = npc_id;
    s32 level = 0;
    { /* made at run time (PlaceAtMe, a conjuration): its own NPC_, not the one it borrows a look from */
        OskQuestSys *qs = osk_quest_app_sys();
        const u32 made = qs ? osk_quest_dynamic_base(qs, ref) : 0u;
        if (made) npc_id = traits = spells = made;
    }
    app_person_records(ref, npc_id, &traits, &spells, &level);
    if (!osk_rec_lookup_row(&M.npc, traits, &n, sizeof n)) return;
    if (osk_rec_lookup_row(&M.race, n.race, &r, sizeof r)) {
        kr = osk_rec_lookup_list(&M.race, r.spells, 1, forms + 12, 12);
        u32 kw[16];
        const u32 kn = osk_rec_lookup_list(&M.race, r.keywords, 1, kw, 16);
        M.rc[slot].type = (u8)(type_of_keywords(kw, kn) | OSK_MTGT_TYPED | ((n.acbs_flags & 0x4000u) ? OSK_MTGT_SUMMONED : 0u));
    }
    if (spells != traits && !osk_rec_lookup_row(&M.npc, spells, &n, sizeof n)) return;
    if (level > 0) M.rc[slot].level = (f32)level;
    else if (n.level > 0) { /* ACBS: a level, or thousandths of the player's within limits */
        f32 lv = (f32)n.level;
        if (n.acbs_flags & 0x80u) {
            const OskPlayerSkills *ps = app_skills();
            lv = (f32)(ps && ps->level ? ps->level : 1u) * (f32)n.level * 0.001f;
            if (n.calc_max_level && lv > (f32)n.calc_max_level) lv = (f32)n.calc_max_level;
            if (lv < (f32)n.calc_min_level) lv = (f32)n.calc_min_level;
        }
        M.rc[slot].level = lv < 1.f ? 1.f : lv;
    }
    int res = osk_rec_lookup_list_range(&M.npc, n.spells, 1, 12, &off, &bytes);
    if (res == 0) { /* not resident: stream the list, resist stays 0 until it lands (a few frames) */
        M.rc[slot].race_k = kr;
        M.rc[slot].pending = 1;
        M.rc[slot].sid = osk_stream_request_entry((const OskPak *)M.npc.pak, (const OskPakEntry *)M.npc.entry, off, forms,
                                                  bytes, 0x7ffffc00u, npc_list_done, (void *)(uintptr_t)slot);
        if (M.rc[slot].sid) return;
        M.rc[slot].pending = 0; /* pool full: resist from the race spells only */
    } else if (res == 1) {
        k = osk_rec_lookup_list(&M.npc, n.spells, 1, forms, 12);
    }
    memmove(forms + k, forms + 12, kr * 4u);
    k += kr;
    M.rc[slot].forms_n = (u8)k;
    if (k) osk_magic_resist_from_spells(&M.data, forms, k, M.rc[slot].res);
    regen_from_spells(forms, k, M.rc[slot].regen);
}

static int h_has_perk(void *user, u32 perk) {
    (void)user;
    return M.has_perk ? M.has_perk(perk) : 0;
}

static int h_target(void *user, u32 id, OskMagicTargetInfo *out) {
    (void)user;
    if (id == 0) {
        if (!M.pav) return 0;
        out->av = M.pav;
        for (int i = 0; i < OSK_MAGIC_RES_COUNT; i++)
            out->resist[i] = M.player_res[i] + (M.bless_known ? M.bless_res[i] - M.shared_res[i] : 0.f);
        out->resist[OSK_MAGIC_RES_MAGIC] += osk_perk_magic_resist_bonus(h_has_perk, NULL);
        out->dead = M.pav->cur[OSK_AV_HEALTH] <= 0.f;
        out->type_flags = (u8)((M.unarmored ? OSK_MTGT_UNARMORED : 0) | OSK_MTGT_TYPED | (M.vampire ? OSK_MTGT_UNDEAD : 0));
        out->absorb_chance = M.absorb_chance;
        const OskPlayerSkills *ps = app_skills();
        out->level = ps && ps->level ? (f32)ps->level : 1.f;
        return 1;
    }
    OskCombatant *c = osk_combatant_get(id);
    if (!c) return 0;
    out->av = &c->av;
    const f32 *r = npc_resist(id);
    if (r) memcpy(out->resist, r, sizeof out->resist);
    out->dead = (c->flags & OSK_CBT_F_DEAD) != 0;
    out->essential = (c->flags & OSK_CBT_F_ESSENTIAL) != 0;
    const int ri = rc_find(id);
    if (ri >= 0) out->type_flags = M.rc[ri].type;
    if (M.actor_flags) out->type_flags |= (u8)M.actor_flags(id);
    if (ri >= 0 && M.rc[ri].level > 0.f) out->level = M.rc[ri].level;
    else out->level = c->av.base[OSK_AV_HEALTH] > 100.f ? (c->av.base[OSK_AV_HEALTH] - 100.f) / 15.f + 1.f : 1.f;
    return 1;
}

static void h_av_mod(void *user, u32 id, s32 skyrim_av, f32 delta) {
    (void)user;
    if (id == 0) return; /* player bonuses are queried live via app_magic_av_bonus() */
    OskCombatant *c = osk_combatant_get(id);
    if (!c) return;
    if (skyrim_av == 39) c->def.armor_rating += delta;
    const int r = osk_magic_resist_index(skyrim_av), i = r >= 0 ? rc_find(id) : -1;
    if (i >= 0) M.rc[i].res[r] += delta;
}

static void magic_notice(const char *msg) {
    if (!msg || !msg[0]) return;
    snprintf(M.last_notice, sizeof M.last_notice, "%s", msg);
    M.notice_t = 3.f;
    if (M.on_notice) M.on_notice(msg);
}

void app_magic_set_frame_mods(int in_combat, f32 shout_cd_mult, f32 rest_pct, f32 ill_pct) {
    M.in_combat = in_combat != 0;
    M.shout_cd_mult = shout_cd_mult > 0.f ? shout_cd_mult : 1.f;
    M.rest_mag_pct = rest_pct;
    M.ill_mag_pct = ill_pct;
}

static int race_is_black_soul(u32 race) {
    switch (race) {
    case 0x00013740u: case 0x00013741u: case 0x00013742u: case 0x00013743u: case 0x00013744u:
    case 0x00013745u: case 0x00013746u: case 0x00013747u: case 0x00013748u: case 0x00013749u:
    case 0x00067CD8u: case 0x000A82BAu:
    case 0x0008883Au: case 0x0008883Cu: case 0x0008883Du: case 0x00088840u: case 0x00088844u:
    case 0x00088845u: case 0x00088794u: case 0x000A82B9u: case 0x00088846u: case 0x00088884u:
        return 1;
    default:
        return 0;
    }
}

static int (*s_soul_capture_fn)(u32 soul_level, int is_black, u32 *out_gem_form);
void app_magic_set_soul_capture_fn(int (*fn)(u32 soul_level, int is_black, u32 *out_gem_form)) {
    s_soul_capture_fn = fn;
}

int app_magic_try_capture_soul(u32 ref, u32 npc_id) {
    if (!app_magic_consume_soul_trap(ref)) return 0;
    u32 soul_lv = 1u, spells;
    s32 level = 0;
    int is_black = 0;
    OskRecNpc nr;
    app_person_records(ref, npc_id, &npc_id, &spells, &level);
    if (npc_id && M.data.ok && osk_rec_lookup_row(&M.npc, npc_id, &nr, sizeof nr)) {
        is_black = race_is_black_soul(nr.race);
        if (is_black) {
            soul_lv = 5u;
        } else {
            u32 lv = level > 0 ? (u32)level : nr.level > 0 ? (u32)nr.level : 1u;
            soul_lv = lv >= 38u ? 5u : lv >= 28u ? 4u : lv >= 16u ? 3u : lv >= 4u ? 2u : 1u;
        }
    }
    if (s_soul_capture_fn && s_soul_capture_fn(soul_lv, is_black, NULL)) {
        osk_stat_add("Souls Trapped", 1);
        OSK_LOGI("magic: Soul captured from %08x (lv %u%s)!", (unsigned)ref, (unsigned)soul_lv, is_black ? " black" : "");
        magic_notice("Soul captured!");
        return 1;
    }
    magic_notice(is_black ? "No black soul gem available." : "No soul gem large enough.");
    return 0;
}

static void soul_trap_set(u32 ref, f32 dur) {
    if (!ref) return;
    f32 d = dur > 0.f ? dur : 60.f;
    int free_i = -1, min_i = 0;
    for (u32 i = 0; i < MAX_SOUL_TRAPPED; i++) {
        if (M.soul_trapped[i].ref == ref && M.soul_trapped[i].remaining > 0.f) {
            M.soul_trapped[i].remaining = d;
            return;
        }
        if (free_i < 0 && M.soul_trapped[i].remaining <= 0.f) free_i = (int)i;
        if (M.soul_trapped[i].remaining < M.soul_trapped[min_i].remaining) min_i = (int)i;
    }
    int slot = free_i >= 0 ? free_i : min_i;
    M.soul_trapped[slot].ref = ref;
    M.soul_trapped[slot].remaining = d;
}

void app_magic_mark_soul_trap(u32 ref, f32 dur) {
    if (M.ok && ref) soul_trap_set(ref, dur);
}

static void soul_trap_clear(u32 ref) {
    for (u32 i = 0; i < MAX_SOUL_TRAPPED; i++)
        if (M.soul_trapped[i].ref == ref) M.soul_trapped[i].ref = 0, M.soul_trapped[i].remaining = 0.f;
}

int app_magic_is_soul_trapped(u32 ref) {
    if (!M.ok || !ref) return 0;
    for (u32 i = 0; i < MAX_SOUL_TRAPPED; i++)
        if (M.soul_trapped[i].ref == ref && M.soul_trapped[i].remaining > 0.f) return 1;
    return 0;
}

int app_magic_consume_soul_trap(u32 ref) {
    if (!M.ok || !ref) return 0;
    for (u32 i = 0; i < MAX_SOUL_TRAPPED; i++) {
        if (M.soul_trapped[i].ref == ref && M.soul_trapped[i].remaining > 0.f) {
            M.soul_trapped[i].ref = 0;
            M.soul_trapped[i].remaining = 0.f;
            return 1;
        }
    }
    return 0;
}

/* An effect takes hold of `ref` (0 = the player): the quests' scripts hear of it, and with on_effect_ex for how long. */
static void effect_tell(u32 ref, u32 spell, u32 mgef, f32 duration, f32 magnitude) {
    if (M.silent) return;
    if (!ref) ref = 0x14u;
    const u32 c = M.m.event_caster; /* 0 the player, 1 nobody known */
    if (M.on_effect_ex) M.on_effect_ex(ref, spell, mgef, c == 0 ? 0x14u : c == 1u ? 0u : c, duration, magnitude);
    else if (M.on_effect) M.on_effect(ref, spell, mgef);
}
static const OskMagicEffect *effect_of(u32 spell, u32 mgef) {
    if (M.fx_spell.form_id != spell && !osk_magic_load_spell(&M.data, spell, &M.fx_spell)) {
        memset(&M.fx_spell, 0, sizeof M.fx_spell);
        return NULL;
    }
    for (u32 i = 0; i < M.fx_spell.effect_count; i++)
        if (M.fx_spell.effects[i].mgef == mgef) return &M.fx_spell.effects[i];
    return NULL;
}
static void effect_report(u32 ref, u32 spell, u32 mgef) { /* as the spell's record has it */
    const OskMagicEffect *e = effect_of(spell, mgef);
    effect_tell(ref, spell, mgef, e ? (f32)e->duration : 0.f, e ? e->magnitude : 0.f);
}
/* Archetype Script: all it does is run its ActiveMagicEffect script. The magic module's event has the duration and the
 * magnitude after the perks and a dual cast, so the script is started from there; only once per contact (a concentration
 * spell sends the event every frame). */
static void script_effect(u32 id, const OskMagicSpecialEvent *e) {
    for (u32 i = 0; i < M.fx_script_n; i++) {
        if (M.fx_script[i].id != id || M.fx_script[i].spell != e->spell || M.fx_script[i].mgef != e->mgef) continue;
        M.fx_script[i] = M.fx_script[--M.fx_script_n];
        OSK_LOGI("magic: script effect %08x on %08x (spell %08x, mag %.1f, %.0f s)", (unsigned)e->mgef, (unsigned)id,
                 (unsigned)e->spell, (double)e->magnitude, (double)e->duration);
        effect_tell(id, e->spell, e->mgef, e->duration, e->magnitude);
        return;
    }
}

static void h_special(void *user, u32 id, const OskMagicSpecialEvent *e) {
    (void)user;
    if (!e) return;
    switch (e->kind) {
    case OSK_MSPEC_SCRIPT: script_effect(id, e); break;
    case OSK_MSPEC_SUMMON:
        OSK_LOGI("magic: summon of %08x by spell %08x %s (%.0f s)", (unsigned)e->assoc, (unsigned)e->spell, e->active ? "begins" : "ends",
                 (double)e->duration);
        if (!e->caster) magic_notice(e->active ? "Conjured creature summoned." : "Conjured creature vanished.");
        break;
    case OSK_MSPEC_REANIMATE:
        if (e->caster) break; /* (an NPC's: the app has it) */
        if (e->active) {
            OSK_LOGI("magic: reanimate target %08x (spell %08x, %.0f s)", (unsigned)id, (unsigned)e->spell, (double)e->duration);
            magic_notice("Corpse reanimated.");
        } else {
            OSK_LOGI("magic: reanimate ended on %08x", (unsigned)id);
        }
        break;
    case OSK_MSPEC_BOUND_WEAPON:
        if (e->caster) break; /* the player's hands only */
        if (e->active) {
            M.bound_weapon = e->assoc;
            M.bound_remaining = e->duration > 0.f ? e->duration : 120.f;
            OSK_LOGI("magic: bound weapon %08x conjured (%.0f s)", (unsigned)e->assoc, (double)M.bound_remaining);
            magic_notice("Bound weapon conjured.");
        } else {
            M.bound_weapon = 0;
            M.bound_remaining = 0.f;
            OSK_LOGI("magic: bound weapon faded");
            magic_notice("Bound weapon faded.");
        }
        break;
    case OSK_MSPEC_SOUL_TRAP:
        if (e->active) {
            soul_trap_set(id, e->duration);
            OSK_LOGI("magic: Soul Trap active on %08x (%.0f s)", (unsigned)id, (double)(e->duration > 0.f ? e->duration : 60.f));
        } else {
            soul_trap_clear(id);
            OSK_LOGI("magic: Soul Trap expired on %08x", (unsigned)id);
        }
        break;
    case OSK_MSPEC_ILLUSION: {
        const char *label = e->archetype == OSK_MGEF_ARCH_CALM ? "Calm"
                          : e->archetype == OSK_MGEF_ARCH_DEMORALIZE ? "Fear"
                          : e->archetype == OSK_MGEF_ARCH_FRENZY ? "Frenzy" : "Rally";
        if (e->active) {
            OSK_LOGI("magic: Illusion %s on %08x (max lv %.0f, %.0f s)", label, (unsigned)id, (double)e->magnitude, (double)e->duration);
            OskCombatant *c = id ? osk_combatant_get(id) : NULL;
            if (e->archetype == OSK_MGEF_ARCH_CALM && c) {
                c->flags &= ~OSK_CBT_F_HOSTILE;
                c->foe = 0;
            } else if (e->archetype == OSK_MGEF_ARCH_DEMORALIZE && id) {
                osk_actors_command(id, OSK_ACTOR_CMD_STAGGER);
            }
            magic_notice(e->archetype == OSK_MGEF_ARCH_CALM ? "Target calmed."
                       : e->archetype == OSK_MGEF_ARCH_DEMORALIZE ? "Target flees in fear."
                       : e->archetype == OSK_MGEF_ARCH_FRENZY ? "Target frenzied." : "Target rallied.");
        } else {
            OSK_LOGI("magic: Illusion %s expired on %08x", label, (unsigned)id);
        }
        break;
    }
    case OSK_MSPEC_TURN_UNDEAD:
        if (e->active) {
            OSK_LOGI("magic: Turn Undead on %08x (max lv %.0f, %.0f s)", (unsigned)id, (double)e->magnitude, (double)e->duration);
            if (id) osk_actors_command(id, OSK_ACTOR_CMD_STAGGER);
            magic_notice("Undead turned.");
        } else {
            OSK_LOGI("magic: Turn Undead expired on %08x", (unsigned)id);
        }
        break;
    case OSK_MSPEC_BANISH:
        if (e->active) {
            OSK_LOGI("magic: Banish Daedra on %08x (max lv %.0f)", (unsigned)id, (double)e->magnitude);
            magic_notice("Daedra banished.");
        }
        break;
    case OSK_MSPEC_DETECT_LIFE:
        if (e->caster) break;
        if (e->active) {
            M.detect_life_radius = e->area > 0.f ? e->area * 24.f : (e->magnitude > 0.f ? e->magnitude * 24.f : 1200.f);
            M.detect_life_remaining = e->duration > 0.f ? e->duration : 30.f;
            OSK_LOGI("magic: Detect Life active (radius %.0f, %.0f s)", (double)M.detect_life_radius, (double)M.detect_life_remaining);
            magic_notice("Detect Life active.");
        } else {
            M.detect_life_remaining = 0.f;
            OSK_LOGI("magic: Detect Life ended");
        }
        break;
    case OSK_MSPEC_CURE:
        if (id != 0) break; /* the lists below are the player's */
        if (e->archetype == OSK_MGEF_ARCH_CURE_ADDICTION) {
            for (u32 i = M.ability_n; i-- > 0;) {
                OskRecSpel sp;
                if (M.data.ok && osk_rec_lookup_row(&M.data.spel, M.abilities[i], &sp, sizeof sp) && sp.type == OSK_SPEL_ADDICTION)
                    app_magic_unlearn(M.abilities[i]);
            }
            magic_notice("Addictions cured.");
        } else if (e->archetype == OSK_MGEF_ARCH_CURE_DISEASE) {
            u32 cured = 0;
            for (u32 i = M.ability_n; i-- > 0;) {
                OskRecSpel sp;
                if (M.data.ok && osk_rec_lookup_row(&M.data.spel, M.abilities[i], &sp, sizeof sp) && sp.type == OSK_SPEL_DISEASE) {
                    app_magic_unlearn(M.abilities[i]);
                    cured++;
                }
            }
            OSK_LOGI("magic: Cure Disease on %08x (%u diseases cured)", (unsigned)id, (unsigned)cured);
            magic_notice("All diseases cured.");
        } else if (e->archetype == OSK_MGEF_ARCH_CURE_POISON) {
            OSK_LOGI("magic: Cure Poison on %08x", (unsigned)id);
            magic_notice("Poisons cured.");
        } else if (e->archetype == OSK_MGEF_ARCH_CURE_PARALYSIS) {
            OSK_LOGI("magic: Cure Paralysis on %08x", (unsigned)id);
            magic_notice("Paralysis cured.");
        }
        break;
    case OSK_MSPEC_DISPEL:
        OSK_LOGI("magic: Dispel on %08x (max mag %.0f)", (unsigned)id, (double)e->magnitude);
        if (id == 0) magic_notice("Active magic effects dispelled.");
        break;
    case OSK_MSPEC_INVISIBILITY:
        OSK_LOGI("magic: Invisibility %s on %08x (%.0f s)", e->active ? "started" : "ended", (unsigned)id, (double)e->duration);
        if (id == 0) magic_notice(e->active ? "You become invisible." : "Invisibility has worn off.");
        break;
    case OSK_MSPEC_ETHEREALIZE:
        OSK_LOGI("magic: Etherealize %s on %08x (%.0f s)", e->active ? "started" : "ended", (unsigned)id, (double)e->duration);
        if (id == 0) magic_notice(e->active ? "You become ethereal." : "Ethereal form has worn off.");
        break;
    case OSK_MSPEC_DISARM: case OSK_MSPEC_COMMAND: case OSK_MSPEC_DARKNESS: case OSK_MSPEC_NIGHT_EYE: case OSK_MSPEC_LOCK:
    case OSK_MSPEC_OPEN: case OSK_MSPEC_TELEKINESIS: case OSK_MSPEC_GUIDE: case OSK_MSPEC_WEREWOLF_FEED: case OSK_MSPEC_CONCUSSION:
    case OSK_MSPEC_WEREWOLF: case OSK_MSPEC_ENHANCE_WEAPON: case OSK_MSPEC_SPAWN_REF: case OSK_MSPEC_DISGUISE:
    case OSK_MSPEC_GRAB_ACTOR: case OSK_MSPEC_VAMPIRE_LORD: case OSK_MSPEC_DISINTEGRATE: /* the world's part is on_special's */
        OSK_LOGI("magic: archetype %u %s on %08x (spell %08x, mag %.1f, %.0f s)", e->archetype, e->active ? "on" : "off", (unsigned)id,
                 (unsigned)e->spell, (double)e->magnitude, (double)e->duration);
        break;
    default:
        break;
    }
    if (M.on_special) M.on_special(id, e);
}

static void h_hit(void *user, u32 id, const OskMagicHitEvent *e) {
    (void)user;
    if (id == 0) { /* the player: an NPC's spell is the app's to feel (OnHit, the camera); their own healing is not */
        if (e->caster && M.on_hit) M.on_hit(0, 0, e);
        return;
    }
    u32 npc = 0;
    for (u32 i = 0; i < M.cap_n; i++)
        if (M.cap_ref[i] == id) npc = M.cap_npc[i];
    if (e->killed) app_magic_try_capture_soul(id, npc);
    if (e->push[0] != 0.f || e->push[1] != 0.f) {
        f32 v[2] = {e->push[0], e->push[1]};
        osk_actors_knockback(id, v, M.m.gmst.knockback_time);
    }
    if (M.on_hit) M.on_hit(id, npc, e);
    if (M.autoplay && e->first && !M.freeze_pending) { /* first contact of a stream / bolt / wave: capture freeze */
        M.freeze_pending = 1;
        M.freeze_delay = 0.f;
        for (int h = 0; h < OSK_MAGIC_HANDS; h++)
            if (M.m.hand[h].spell && M.m.hand[h].spell->form_id == e->spell && M.m.hand[h].spell->cast_type == OSK_CAST_CONCENTRATION)
                M.freeze_delay = 0.6f;
    }
    if (e->first || e->killed || e->archetype == OSK_MGEF_ARCH_STAGGER || (M.hits_logged++ % 60) == 0) {
        OskCombatant *c = osk_combatant_get(id);
        OSK_LOGI("magic: %08x hit by %08x (mgef %08x arch %u)%s: %.1f damage%s%s -> health %.0f%s", (unsigned)id,
                 (unsigned)e->spell, (unsigned)e->mgef, e->archetype, e->first ? " first" : "", (double)e->damage,
                 e->archetype == OSK_MGEF_ARCH_STAGGER ? " STAGGER" : "",
                 (e->push[0] != 0.f || e->push[1] != 0.f) ? " +knockback" : "", c ? (double)c->av.cur[0] : -1.0,
                 e->killed ? " KILLED" : "");
    }
}

static int h_aim_ref(void *user, u32 kinds, const f32 from[3], const f32 dir[3], f32 range, OskMagicRefInfo *out) {
    (void)user;
    return M.aim_ref ? M.aim_ref(kinds, from, dir, range, out) : 0;
}
static u32 h_guide_path(void *user, const f32 from[3], f32 (*out)[3], u32 cap) {
    (void)user;
    return M.guide_path ? M.guide_path(from, out, cap) : 0u;
}

static int h_raycast(void *user, const f32 from[3], const f32 dir[3], f32 len, f32 *t) {
    (void)user;
    if (!M.col) return 0;
    OskRayHit hit;
    if (!osk_collision_raycast(M.col, from, dir, len, &hit)) return 0;
    *t = hit.distance;
    return 1;
}

static u32 h_sound(void *user, u32 sndr, const f32 pos[3], int loop) {
    (void)user;
    if (!sndr || !M.audio_ok) return 0;
    const OskSoundDesc *d = osk_audio_find_desc(sndr);
    if (!d) {
        M.sounds_missing++;
        for (u32 i = 0; i < M.missing_n; i++)
            if (M.missing_sndr[i] == sndr) return 0;
        if (M.missing_n < 16) M.missing_sndr[M.missing_n++] = sndr;
        OSK_LOGW("magic: sound SNDR %08x not in the converted sound descriptors (silent)", (unsigned)sndr);
        return 0;
    }
    OskVoice v = osk_audio_play_desc(d, pos, 1.f);
    M.sounds_played++;
    if (M.sounds_played <= 24 || (M.sounds_played % 50) == 0)
        OSK_LOGI("magic: sound SNDR %08x%s -> voice %u (play #%u)", (unsigned)sndr, loop ? " (loop)" : "", (unsigned)v,
                 M.sounds_played);
    return v;
}

/* T-SKILLS: casts train their school; concentration ticks are summed and reported about once a second */
/* T-QUEST5: quest events (OnSpellCast / OnMagicEffectApply) */
static void h_cast(void *user, u32 spell) {
    (void)user;
    if (M.on_cast) M.on_cast(spell);
}
static void h_effect(void *user, u32 id, u32 spell, u32 mgef) {
    (void)user;
    const OskMagicEffect *e = effect_of(spell, mgef);
    if (!e || e->archetype != OSK_MGEF_ARCH_SCRIPT) {
        effect_report(id, spell, mgef);
        return;
    }
    const u32 cap = OSK_ARRAY_COUNT(M.fx_script);
    for (u32 i = 0; i < M.fx_script_n; i++)
        if (M.fx_script[i].id == id && M.fx_script[i].spell == spell && M.fx_script[i].mgef == mgef) return;
    if (M.fx_script_n == cap) memmove(M.fx_script, M.fx_script + 1, sizeof M.fx_script[0] * --M.fx_script_n);
    M.fx_script[M.fx_script_n].id = id;
    M.fx_script[M.fx_script_n].spell = spell;
    M.fx_script[M.fx_script_n++].mgef = mgef;
}
/* Words of a shout the player has unlocked. None until the quests (Dragon Rising) or a dragon soul unlock the first:
 * such a shout cannot be equipped, so a new game cannot shout (issue #16). */
static u32 shout_words_of(int i) {
    const int n = M.shout_ok[i] && M.shout_words ? M.shout_words(M.shout_woops[i]) : 0;
    return n < 0 ? 0u : n > 3 ? 3u : (u32)n;
}
/* T-QUEST6: a shout is in the menu once the player has a word of it. One whose words are all still locked is listed too
 * (0 words: greyed out), it is where a dragon soul is spent on the first. */
static int shout_listed(int i) {
    if (!M.shout_ok[i]) return 0;
    return shout_words_of(i) > 0 || (M.shout_learned && M.shout_learned(M.shout_woops[i]));
}
static int shout_menu_index(u32 k) { /* k-th listed shout -> index, -1 none */
    for (int i = 0; i < MAX_SHOUTS; i++)
        if (shout_listed(i) && k-- == 0) return i;
    return -1;
}
static u32 shout_menu_n(void) {
    u32 n = 0;
    for (int i = 0; i < MAX_SHOUTS; i++) n += (u32)shout_listed(i);
    return n;
}
static int power_on(void) { return M.m.shout == &M.power; }
static void voice_clear(void) {
    M.cur_shout = -1;
    M.shout_words_n = 0;
    osk_magic_set_shout(&M.m, NULL, 0);
}
/* The shout into the voice slot with the words the player has unlocked. Without one it stays out (and leaves the slot if
 * it was in it). */
static void shout_equip_i(int i, int event) {
    if (i < 0 || i >= MAX_SHOUTS || !M.shout_ok[i]) return;
    const u32 words = shout_words_of(i);
    if (!words) {
        if (M.m.shout == &M.shouts[i]) voice_clear();
        return;
    }
    if (power_on()) {
        f32 c = M.m.shout_cooldown;
        M.m.shout_cooldown = M.other_cooldown;
        M.other_cooldown = c;
    }
    M.cur_shout = i;
    M.shout_words_n = words;
    osk_magic_set_shout(&M.m, &M.shouts[i], M.shout_words_n);
    if (event && M.on_equip_shout) M.on_equip_shout(M.shouts[i].form_id);
    if (event) OSK_LOGI("magic: voice slot = %s (%u words)", M.shouts[i].name, M.shout_words_n);
}
static void power_equip(u32 form) {
    memset(&M.power, 0, sizeof M.power);
    if (!osk_magic_load_spell(&M.data, form, &M.power.spells[0])) return;
    if (!power_on()) {
        f32 c = M.m.shout_cooldown;
        M.m.shout_cooldown = M.other_cooldown;
        M.other_cooldown = c;
    }
    M.power.form_id = form;
    memcpy(M.power.name, M.power.spells[0].name, sizeof M.power.name);
    M.power.word_count = 1;
    M.power.recovery[0] = M.power.recovery[1] = M.power.recovery[2] = 86400.f / 20.f; /* once a day at the usual time scale */
    M.cur_shout = -1;
    M.shout_words_n = 1;
    osk_magic_set_shout(&M.m, &M.power, 1);
}
static void shout_equip(int event) { shout_equip_i(M.cur_shout >= 0 ? M.cur_shout : 0, event); }
int app_magic_equip_shout(u32 form) {
    for (int i = 0; i < MAX_SHOUTS; i++)
        if (M.shout_ok[i] && M.shouts[i].form_id == form) {
            if (M.cur_shout != i) shout_equip_i(i, 1);
            return M.cur_shout == i;
        }
    return 0;
}
static void h_skill(void *user, s16 skill_av, f32 base_xp) {
    (void)user;
    int k = skill_av - OSK_AVI_ALTERATION;
    if (k < 0 || k >= 5) return;
    M.skill_acc[k] += base_xp;
}
static f32 school_skill(int skill_av) {
    return skill_av >= OSK_AVI_ALTERATION && skill_av <= OSK_AVI_RESTORATION ? app_skill_value(skill_av) : 0.f;
}

static void h_sound_stop(void *user, u32 voice) {
    (void)user;
    if (voice) osk_audio_stop((OskVoice)voice, 0.15f);
}

/* ------------------------------------------------------------------ spells */
static int player_cond(void *user, const OskRecCond *c, u32 n) {
    (void)user;
    return M.cond && M.cond(c, n);
}
/* Does effect j (of 8) of the player's ability i act now? What the abilities add up from; asked again every second. */
static int ability_effect_on(u32 spell, u32 j, u32 mgef, u32 cond_mask, u32 mgef_conds) {
    if (!(cond_mask >> j & 1u) && !mgef_conds) return 1;
    return osk_fx_conds_known() && osk_fx_conds_hold(spell, j, mgef, player_cond, NULL);
}
static void ability_bits(u32 on[MAX_ABILITIES / 4u]) {
    memset(on, 0, sizeof M.ab_on);
    for (u32 i = 0; M.data.ok && i < M.ability_n; i++) {
        OskRecSpel s;
        if (!M.abilities[i] || !osk_rec_lookup_row(&M.data.spel, M.abilities[i], &s, sizeof s)) continue;
        u32 e[8 * 4];
        const u32 k = osk_rec_lookup_list(&M.data.spel, s.effects, 4, e, 8);
        for (u32 j = 0; j < k; j++) {
            OskRecMgef m;
            if (osk_rec_lookup_row(&M.data.mgef, e[j * 4], &m, sizeof m) && ability_effect_on(M.abilities[i], j, e[j * 4], s.cond_mask, m.conditions))
                on[i / 4u] |= 1u << ((i & 3u) * 8u + j);
        }
    }
}
static void recompute_player_abilities(void) {
    memset(M.player_res, 0, sizeof M.player_res);
    memset(M.ability_av, 0, sizeof M.ability_av);
    memset(M.shared_av, 0, sizeof M.shared_av);
    memset(M.shared_res, 0, sizeof M.shared_res);
    M.ab_fx_n = M.ab_kw_n = 0;
    M.ability_rev++;
    ability_bits(M.ab_on);
    /* stones, shrines, the base diseases and the vampire / werewolf abilities act through OskBlessings too: their share
     * is kept apart (app_magic_av_bonus_own) */
    for (u32 i = 0; M.data.ok && i < M.ability_n; i++) {
        OskRecSpel s;
        const int shared = osk_blessings_owns_spell(M.abilities[i]);
        if (!M.abilities[i] || !osk_rec_lookup_row(&M.data.spel, M.abilities[i], &s, sizeof s)) continue;
        if (s.type != OSK_SPEL_ABILITY && s.type != OSK_SPEL_DISEASE && s.type != OSK_SPEL_ADDICTION) continue;
        u32 e[8 * 4];
        u32 k = osk_rec_lookup_list(&M.data.spel, s.effects, 4, e, 8);
        for (u32 j = 0; j < k; j++) {
            OskRecMgef m;
            if (!osk_rec_lookup_row(&M.data.mgef, e[j * 4], &m, sizeof m)) continue;
            if (M.ab_fx_n < OSK_ARRAY_COUNT(M.ab_fx)) {
                M.ab_fx[M.ab_fx_n].spell = M.abilities[i], M.ab_fx[M.ab_fx_n].mgef = e[j * 4];
                memcpy(&M.ab_fx[M.ab_fx_n++].mag, &e[j * 4 + 1], 4);
            }
            if (M.ab_kw_n < OSK_ARRAY_COUNT(M.ab_kw))
                M.ab_kw_n += osk_rec_lookup_list(&M.data.mgef, m.keywords, 1, M.ab_kw + M.ab_kw_n, OSK_ARRAY_COUNT(M.ab_kw) - M.ab_kw_n);
            if (!(M.ab_on[i / 4u] >> ((i & 3u) * 8u + j) & 1u)) continue;
            if (m.archetype != OSK_MGEF_ARCH_VALUE_MOD && m.archetype != OSK_MGEF_ARCH_PEAK_VALUE_MOD) continue;
            if (m.actor_value < 0 || m.actor_value >= ABILITY_AV_MAX) continue;
            f32 mag = 0.f;
            memcpy(&mag, &e[j * 4 + 1], 4);
            const int r = osk_magic_resist_index(m.actor_value);
            if (r >= 0 && s.type == OSK_SPEL_ABILITY && !(m.flags & OSK_MGEF_F_DETRIMENTAL)) {
                M.player_res[r] += mag;
                if (shared) M.shared_res[r] += mag;
            }
            if (m.flags & OSK_MGEF_F_DETRIMENTAL) mag = -mag;
            M.ability_av[m.actor_value] += mag;
            if (shared) M.shared_av[m.actor_value] += mag;
        }
    }
    /* Fallback to Skyrim LE racial passive table only when RACE records are absent (no chargen link dep). */
    if (!M.race.ok && M.race_ability_n == 0 && M.player_race) {
        switch (M.player_race) {
        case 0x00013746u: M.player_res[2] += 50.f; M.ability_av[43] += 50.f; break; /* Nord: 50% Frost */
        case 0x00013742u: M.player_res[0] += 50.f; M.ability_av[41] += 50.f; break; /* Dark Elf: 50% Fire */
        case 0x00013741u: M.player_res[3] += 25.f; M.ability_av[44] += 25.f; break; /* Breton: 25% Magic */
        case 0x00013748u: M.ability_av[40] += 50.f; break;                          /* Redguard: 50% Poison */
        case 0x00013749u: M.ability_av[38] += 50.f; M.ability_av[40] += 50.f; break;/* Wood Elf: 50% Disease/Poison */
        case 0x00013740u: M.ability_av[38] += 50.f; M.ability_av[57] += 1.f; break; /* Argonian: 50% Disease, Waterbreathing */
        case 0x00013743u: M.ability_av[25] += 50.f; break;                          /* High Elf: +50 Magicka */
        default: break;
        }
    }
}

static int ability_add_raw(u32 form) {
    if (!form) return 0;
    for (u32 i = 0; i < M.ability_n; i++)
        if (M.abilities[i] == form) return 0;
    if (M.ability_n >= MAX_ABILITIES) return 0;
    M.abilities[M.ability_n++] = form;
    return 1;
}

static int power_add_raw(u32 form) {
    if (!form) return 0;
    for (u32 i = 0; i < M.power_n; i++)
        if (M.powers[i] == form) return 0;
    if (M.power_n >= MAX_POWERS) return 0;
    M.powers[M.power_n++] = form;
    return 1;
}

static int u32_remove(u32 *arr, u32 *n, u32 form) {
    for (u32 i = 0; i < *n; i++) {
        if (arr[i] == form) {
            for (u32 j = i; j + 1 < *n; j++) arr[j] = arr[j + 1];
            (*n)--;
            return 1;
        }
    }
    return 0;
}

static void power_unequip_if_active(u32 form) {
    if (!power_on() || (form && M.power.form_id != form)) return;
    f32 c = M.m.shout_cooldown;
    M.m.shout_cooldown = M.other_cooldown;
    M.other_cooldown = c;
    voice_clear();
    shout_equip(0);
}

static int spell_index(u32 form) {
    for (u32 i = 0; i < M.spell_n; i++)
        if (M.spells[i].form_id == form) return (int)i;
    if (!M.data.ok || M.spell_n >= MAX_SPELLS || !form) return -1;
    if (!osk_magic_load_spell(&M.data, form, &M.spells[M.spell_n])) return -1;
    M.spell_raw_cost[M.spell_n] = M.spells[M.spell_n].base_cost;
    return (int)M.spell_n++;
}

int app_magic_cast_now(u32 spell, const f32 pos[3]) {
    const int i = M.ok && spell ? spell_index(spell) : -1;
    const f32 dir[3] = {0.f, 1.f, 0.f};
    return i < 0 ? 0 : (int)osk_magic_apply_spell(&M.m, &M.spells[i], 0, 1.f, pos, dir, 1);
}
int app_magic_learn(u32 spell) { /* 1 = it is new */
    if (!M.ok || !spell) return 0;
    OskRecSpel sp;
    if (!osk_rec_lookup_row(&M.data.spel, spell, &sp, sizeof sp)) {
        OSK_LOGW("magic: learnt spell %08x not in SPEL table", (unsigned)spell);
        return 0;
    }
    if (sp.type == OSK_SPEL_SPELL) {
        const u32 n0 = M.spell_n;
        const int i = spell_index(spell);
        if (i < 0) { OSK_LOGW("magic: learnt spell %08x not loaded (%u known)", (unsigned)spell, (unsigned)n0); return 0; }
        if (M.spell_n == n0) return 0;
        OSK_LOGI("magic: learnt %08x %s", (unsigned)spell, M.spells[i].name);
        return 1;
    }
    if (sp.type == OSK_SPEL_ABILITY || sp.type == OSK_SPEL_DISEASE || sp.type == OSK_SPEL_ADDICTION) {
        if (!ability_add_raw(spell)) return 0;
        recompute_player_abilities();
        if (M.on_ability_changed) M.on_ability_changed(spell, 1);
        char nm[48] = "";
        osk_rec_lookup_str(&M.data.strp, sp.name, nm, sizeof nm);
        OSK_LOGI("magic: learnt ability %08x %s (%u active)", (unsigned)spell, nm, (unsigned)M.ability_n);
        return 1;
    }
    if (sp.type == OSK_SPEL_POWER || sp.type == OSK_SPEL_LESSER_POWER) {
        if (!power_add_raw(spell)) return 0;
        char nm[48] = "";
        osk_rec_lookup_str(&M.data.strp, sp.name, nm, sizeof nm);
        OSK_LOGI("magic: learnt power %08x %s (%u known)", (unsigned)spell, nm, (unsigned)M.power_n);
        return 1;
    }
    return 0;
}

static void body_hands(void);
static void equip(int hand, int idx);
static void loadout_default(void);

int app_magic_unlearn(u32 spell) {
    if ((!M.ok && !M.data.ok) || !spell) return 0;
    int idx = -1;
    for (u32 i = 0; i < M.spell_n; i++)
        if (M.spells[i].form_id == spell) { idx = (int)i; break; }
    if (idx >= 0) {
        for (int h = 0; h < OSK_MAGIC_HANDS; h++)
            if (M.equipped[h] == idx) equip(h, -1);
        for (u32 i = (u32)idx; i + 1 < M.spell_n; i++) {
            M.spells[i] = M.spells[i + 1];
            M.spell_raw_cost[i] = M.spell_raw_cost[i + 1];
        }
        M.spell_n--;
        for (int h = 0; h < OSK_MAGIC_HANDS; h++) {
            if (M.equipped[h] > idx) M.equipped[h]--;
            if (M.equipped[h] >= 0) M.m.hand[h].spell = &M.spells[M.equipped[h]];
        }
        if (M.race_spell == spell) M.race_spell = 0;
        OSK_LOGI("magic: unlearnt spell %08x (%u known)", (unsigned)spell, (unsigned)M.spell_n);
        return 1;
    }
    if (u32_remove(M.abilities, &M.ability_n, spell)) {
        u32_remove(M.race_abilities, &M.race_ability_n, spell);
        recompute_player_abilities();
        if (M.on_ability_changed) M.on_ability_changed(spell, 0);
        OSK_LOGI("magic: unlearnt ability %08x (%u active)", (unsigned)spell, (unsigned)M.ability_n);
        return 1;
    }
    if (u32_remove(M.powers, &M.power_n, spell)) {
        u32_remove(M.race_powers, &M.race_power_n, spell);
        power_unequip_if_active(spell);
        OSK_LOGI("magic: unlearnt power %08x (%u known)", (unsigned)spell, (unsigned)M.power_n);
        return 1;
    }
    return 0;
}

void app_magic_set_cond_fn(int (*fn)(const OskRecCond *c, u32 n)) { M.cond = fn; }
u32 app_magic_ability_rev(void) { return M.ability_rev; }
void app_magic_ability_tick(f32 dt) {
    if (!M.ok || !M.ability_n || (M.ab_cond_t -= dt) > 0.f) return;
    static OskRecGmstCache c;
    const f32 every = osk_rec_gmst_f32_cached(&c, "fActiveEffectConditionUpdateInterval", 1.f);
    M.ab_cond_t = every > 0.1f ? every : 0.1f;
    u32 on[MAX_ABILITIES / 4u];
    ability_bits(on);
    if (memcmp(on, M.ab_on, sizeof on)) recompute_player_abilities();
}
static u32 effect_perk(u32 mgef, u32 *out, u32 n, u32 cap) {
    OskRecMgef m;
    if (mgef && n < cap && osk_rec_lookup_row(&M.data.mgef, mgef, &m, sizeof m) && m.perk) out[n++] = m.perk;
    return n;
}
u32 app_magic_effect_perks(u32 *out, u32 cap) {
    u32 n = 0;
    if (!M.ok) return 0;
    for (u32 i = 0; i < M.ability_n; i++) {
        OskRecSpel s;
        if (!osk_rec_lookup_row(&M.data.spel, M.abilities[i], &s, sizeof s)) continue;
        u32 e[8 * 4];
        const u32 k = osk_rec_lookup_list(&M.data.spel, s.effects, 4, e, 8);
        for (u32 j = 0; j < k; j++)
            if (M.ab_on[i / 4u] >> ((i & 3u) * 8u + j) & 1u) n = effect_perk(e[j * 4], out, n, cap);
    }
    for (u32 i = 0; i < OSK_MAGIC_MAX_ACTIVE; i++)
        if (M.m.active[i].remaining > 0.f && !M.m.active[i].target) n = effect_perk(M.m.active[i].mgef, out, n, cap);
    return n;
}
int app_magic_perk_ability(u32 spell, int on) {
    if (!on) {
        u32_remove(M.perk_abilities, &M.perk_ability_n, spell);
        return app_magic_unlearn(spell);
    }
    int known = 0;
    for (u32 i = 0; i < M.perk_ability_n; i++) known |= M.perk_abilities[i] == spell;
    if (!known && M.perk_ability_n < MAX_ABILITIES) M.perk_abilities[M.perk_ability_n++] = spell;
    return app_magic_learn(spell);
}

int app_magic_has_ability(u32 form) {
    if ((!M.ok && !M.data.ok) || !form) return 0;
    for (u32 i = 0; i < M.ability_n; i++)
        if (M.abilities[i] == form) return 1;
    return 0;
}

u32 app_magic_abilities(u32 *out, u32 cap) {
    if (!M.ok && !M.data.ok) return 0;
    if (!out) return M.ability_n;
    u32 n = M.ability_n < cap ? M.ability_n : cap;
    if (n) memcpy(out, M.abilities, n * sizeof(u32));
    return n;
}

int app_magic_has_power(u32 form) {
    if ((!M.ok && !M.data.ok) || !form) return 0;
    for (u32 i = 0; i < M.power_n; i++)
        if (M.powers[i] == form) return 1;
    return 0;
}

u32 app_magic_powers(u32 *out, u32 cap) {
    if (!M.ok && !M.data.ok) return 0;
    if (!out) return M.power_n;
    u32 n = M.power_n < cap ? M.power_n : cap;
    if (n) memcpy(out, M.powers, n * sizeof(u32));
    return n;
}

const f32 *app_magic_player_resist(void) { return M.player_res; }

static u32 race_bonus_spell(u32 race) {
    switch (race) {
    case RACE_BRETON: return SPL_CONJURE_FAMILIAR;
    case RACE_DARK_ELF: return SPL_SPARKS;
    case RACE_HIGH_ELF: return SPL_FURY;
    default: return 0u;
    }
}

/* Native Skyrim LE: Player NPC_ (0x00000007) SPLO spells (Flames, Healing), fallback when NPC_ row is absent. */
static void load_player_base_spells(void) {
    u32 loaded = 0;
    OskRecNpc pn;
    if (M.npc.ok && osk_rec_lookup_row(&M.npc, NPC_PLAYER, &pn, sizeof pn)) {
        u32 forms[12];
        u32 k = osk_rec_lookup_list(&M.npc, pn.spells, 1, forms, 12), abilities = 0;
        for (u32 i = 0; i < k; i++) {
            OskRecSpel sp;
            if (!osk_rec_lookup_row(&M.data.spel, forms[i], &sp, sizeof sp)) continue;
            /* PCHealRateCombat (CombatHealthRegenMult 0.7): the player mends in combat, NPCs do not */
            if (sp.type == OSK_SPEL_ABILITY) abilities += (u32)ability_add_raw(forms[i]);
            if (sp.type != OSK_SPEL_SPELL) continue;
            if (spell_index(forms[i]) >= 0) loaded++;
        }
        if (abilities) recompute_player_abilities();
    }
    if (!loaded) {
        for (u32 i = 0; i < sizeof kPlayerFallback / sizeof kPlayerFallback[0]; i++)
            if (spell_index(kPlayerFallback[i]) < 0) OSK_LOGW("magic: starter spell %08x not loaded", (unsigned)kPlayerFallback[i]);
    }
}

void app_magic_set_race(u32 race) {
    if (!M.ok && !M.data.ok) return;
    if (!race) race = RACE_NORD;
    const u32 old_bonus = M.race_spell;
    const u32 new_bonus = race_bonus_spell(race);
    M.player_race = race;
    /* Remove previous racial abilities/powers while preserving dynamically learned ones (Standing Stones, Shrines, quests). */
    for (u32 i = 0; i < M.race_ability_n; i++) u32_remove(M.abilities, &M.ability_n, M.race_abilities[i]);
    for (u32 i = 0; i < M.race_power_n; i++) u32_remove(M.powers, &M.power_n, M.race_powers[i]);
    M.race_ability_n = M.race_power_n = 0;
    OskRecRace r;
    if (M.race.ok && osk_rec_lookup_row(&M.race, race, &r, sizeof r)) {
        u32 forms[12];
        u32 k = osk_rec_lookup_list(&M.race, r.spells, 1, forms, 12);
        for (u32 i = 0; i < k; i++) {
            OskRecSpel sp;
            if (!osk_rec_lookup_row(&M.data.spel, forms[i], &sp, sizeof sp)) continue;
            if (sp.type == OSK_SPEL_POWER || sp.type == OSK_SPEL_LESSER_POWER) {
                if (power_add_raw(forms[i]) && M.race_power_n < OSK_ARRAY_COUNT(M.race_powers))
                    M.race_powers[M.race_power_n++] = forms[i];
            } else if (sp.type == OSK_SPEL_ABILITY) {
                if (ability_add_raw(forms[i]) && M.race_ability_n < OSK_ARRAY_COUNT(M.race_abilities))
                    M.race_abilities[M.race_ability_n++] = forms[i];
            } else if (sp.type == OSK_SPEL_SPELL) {
                spell_index(forms[i]);
            }
        }
    }
    if (M.race_power_n == 0) {
        static const struct { u32 race, power; } kRacePowers[] = {
            {0x00013746u, 0x000AA026u}, /* Nord: Battle Cry */
            {0x00013744u, 0x000E40C8u}, /* Imperial: Voice of the Emperor */
            {0x00013741u, 0x000AA022u}, /* Breton: Dragonskin */
            {0x00013748u, 0x000E40C9u}, /* Redguard: Adrenaline Rush */
            {0x00013743u, 0x000E40C4u}, /* High Elf: Highborn */
            {0x00013742u, 0x000E40D4u}, /* Dark Elf: Ancestor's Wrath */
            {0x00013749u, 0x000E40CAu}, /* Wood Elf: Command Animal */
            {0x00013747u, 0x000AA025u}, /* Orc: Berserker Rage */
            {0x00013740u, 0x000E40D5u}, /* Argonian: Histskin */
            {0x00013745u, 0x000AA01Eu}, /* Khajiit: Night Eye */
        };
        for (u32 i = 0; i < OSK_ARRAY_COUNT(kRacePowers); i++) {
            if (kRacePowers[i].race == race && power_add_raw(kRacePowers[i].power) &&
                M.race_power_n < OSK_ARRAY_COUNT(M.race_powers)) {
                M.race_powers[M.race_power_n++] = kRacePowers[i].power;
                break;
            }
        }
    }
    recompute_player_abilities();
    if (power_on()) {
        int keep = 0;
        for (u32 i = 0; i < M.power_n; i++) keep |= M.powers[i] == M.power.form_id;
        if (!keep) power_unequip_if_active(0);
    }
    if (old_bonus && old_bonus != new_bonus) app_magic_unlearn(old_bonus);
    M.race_spell = 0;
    if (new_bonus) {
        int already = 0;
        for (u32 i = 0; i < M.spell_n; i++) already |= M.spells[i].form_id == new_bonus;
        if (spell_index(new_bonus) >= 0 && !already) M.race_spell = new_bonus;
    }
    OSK_LOGI("magic: race %08x -> %u spells, %u powers, %u abilities, resist F/S/Fr/M %.0f/%.0f/%.0f/%.0f%%",
             (unsigned)race, (unsigned)M.spell_n, (unsigned)M.power_n, (unsigned)M.ability_n,
             (double)M.player_res[0], (double)M.player_res[1], (double)M.player_res[2], (double)M.player_res[3]);
}

void app_magic_new_game(u32 race) {
    if (!M.ok) return;
    osk_magic_cancel(&M.m);
    M.menu = 0;
    equip(0, -1);
    equip(1, -1);
    M.spell_n = 0;
    M.ability_n = M.power_n = 0;
    memset(M.affliction, 0, sizeof M.affliction); /* the next app_magic_sync_afflictions grants them again */
    M.race_ability_n = M.race_power_n = 0;
    M.race_spell = 0;
    memset(M.soul_trapped, 0, sizeof M.soul_trapped);
    M.bound_weapon = 0;
    M.bound_remaining = M.detect_life_remaining = 0.f;
    load_player_base_spells();
    app_magic_set_race(race ? race : RACE_NORD);
    /* New Game (Helgen): start with both hands and the voice slot empty (never equip Unrelenting Force at level 1). */
    voice_clear();
    memset(&M.power, 0, sizeof M.power);
    M.held[0] = M.held[1] = M.shout_held = 0;
    M.sq_down = 0;
    M.sq_t = 0.f;
    OskMagicSave s;
    memset(&s, 0, sizeof s);
    osk_magic_save_apply(&M.m, &s, NULL);
}

static u8 spell_body_kind(const OskMagicSpell *s) {
    if (!s) return OSK_BODY_MAG_AIMED_CONC;
    const int conc = s->cast_type == OSK_CAST_CONCENTRATION;
    const int self = s->delivery == OSK_DELIVERY_SELF;
    if (conc) {
        if (self) {
            for (u32 i = 0; i < s->effect_count; i++)
                if (!s->effects[i].skipped && s->effects[i].archetype == OSK_MGEF_ARCH_ACCUMULATE_MAGNITUDE)
                    return OSK_BODY_MAG_WARD;
            return OSK_BODY_MAG_SELF_CONC;
        }
        return OSK_BODY_MAG_AIMED_CONC;
    }
    return self ? OSK_BODY_MAG_SELF_FF : OSK_BODY_MAG_AIMED_FF;
}

static void body_hands(void) {
    OskBodyMagicHand hands[OSK_MAGIC_HANDS];
    memset(hands, 0, sizeof hands);
    for (int h = 0; h < OSK_MAGIC_HANDS; h++) {
        const OskMagicCaster *c = &M.m.hand[h];
        if ((M.equipped[h] < 0 && !M.staff_ench[h]) || !c->spell) continue;
        hands[h].kind = spell_body_kind(c->spell); /* (a staff: as the spell it casts; the player has no staff clips) */
        hands[h].dual = c->dual;
        switch (c->state) {
        case OSK_MAGIC_ST_CHARGING: hands[h].state = OSK_BODY_MAG_CHARGING; break;
        case OSK_MAGIC_ST_READY: hands[h].state = OSK_BODY_MAG_READY; break;
        case OSK_MAGIC_ST_CASTING: hands[h].state = OSK_BODY_MAG_CASTING; break;
        case OSK_MAGIC_ST_RELEASE: hands[h].state = OSK_BODY_MAG_RELEASE; break;
        default: hands[h].state = OSK_BODY_MAG_IDLE; break;
        }
        hands[h].t = c->t;
        hands[h].duration = c->spell->charge_time;
    }
    osk_body_set_magic_state(hands);
}

static void equip(int hand, int idx) {
    if (idx >= 0 && !osk_magic_equip(&M.m, hand, &M.spells[idx])) {
        OSK_LOGW("magic: %s cannot go in the %s hand", M.spells[idx].name, hand ? "right" : "left");
        return;
    }
    if (idx < 0) osk_magic_equip(&M.m, hand, M.staff_ench[hand] ? &M.staff_spell[hand] : NULL); /* (back to the staff) */
    M.equipped[hand] = idx;
    body_hands();
    OSK_LOGI("magic: %s hand = %s", hand ? "right" : "left", idx >= 0 ? M.spells[idx].name : (hand ? "sword" : "shield"));
}

static void loadout_default(void) {
    equip(0, -1);
    equip(1, -1);
    voice_clear();
    shout_equip(0);
    OskMagicSave s;
    memset(&s, 0, sizeof s);
    osk_magic_save_apply(&M.m, &s, NULL);
}

/* ------------------------------------------------------------------ init */
static void automagic_load(const char *root) {
    char path[512], buf[96];
    OskFile f;
    snprintf(path, sizeof path, "%sautomagic.txt", root ? root : "");
#if defined(OSK_HOST)
    const char *env = getenv("OSK_AUTOMAGIC"); /* osk-sim: same content as the file, no file in the shared data dir */
    if (env) {
        snprintf(buf, sizeof buf, "%s", env);
    } else
#endif
    {
        if (osk_file_open(&f, path) != OSK_OK) return;
        s64 n = osk_file_read_at(&f, 0, buf, sizeof buf - 1);
        osk_file_close(&f);
        buf[n > 0 ? n : 0] = 0;
    }
    char name[32] = "all";
    float step = 20.f;
    sscanf(buf, "%31s %f", name, &step);
    M.autoplay = 1;
    M.auto_showcase = !strcmp(name, "showcase") ? 1 : !strcmp(name, "showcase3") ? 3 : 0; /* showcase3: 3rd person */
    M.auto_all = !strcmp(name, "all");
    M.auto_sc = SC_FLAMES;
    for (u32 i = 0; i < SC_COUNT; i++)
        if (!strcmp(name, kScenario[i])) M.auto_sc = i;
    M.auto_step = step > 3.f ? step : 20.f;
    M.auto_equipped_sc = -1;
    OSK_LOGI("magic: automagic %s (%.0f s per step)", M.auto_showcase ? "showcase" : (M.auto_all ? "all" : kScenario[M.auto_sc]),
             (double)M.auto_step);
}

void app_magic_init(const AppMagicInit *in) {
    memset(&M, 0, sizeof M);
    M.equipped[0] = M.equipped[1] = -1;
    M.pav = in->player_av;
    M.on_hit = in->on_hit;
    M.on_cast = in->on_cast;
    M.on_effect = in->on_effect;
    M.on_effect_ex = in->on_effect_ex;
    M.on_word_unlocked = in->on_word_unlocked;
    M.on_equip_shout = in->on_equip_shout;
    M.shout_words = in->shout_words;
    M.shout_learned = in->shout_learned;
    M.on_shout = in->on_shout;
    M.has_perk = in->has_perk;
    M.unlock_shout = in->unlock_shout;
    M.on_special = in->on_special;
    M.on_ability_changed = in->on_ability_changed;
    M.on_notice = in->on_notice;
    M.aim_ref = in->aim_ref;
    M.guide_path = in->guide_path;
    M.actor_flags = in->actor_flags;
    M.on_blast = in->on_blast;
    M.cur_shout = -1;
    M.audio_ok = in->audio_ok;
    OskMagicGmst g;
    osk_magic_gmst_defaults(&g);
    OskRecLookup gt;
    if (osk_rec_lookup_open(&gt, OSK_FOURCC('G', 'M', 'S', 'T'))) {
        for (u32 i = 0; i < osk_magic_gmst_count(); i++) {
            OskRecGmst r;
            const char *nm = osk_magic_gmst_name(i);
            if (osk_rec_lookup_row(&gt, osk_rec_edid_hash(nm), &r, sizeof r) && r.type == 'f') osk_magic_gmst_set(&g, nm, r.v.f);
        }
        osk_rec_lookup_close(&gt);
    }
    OskMagicHooks h = {NULL, h_target, h_hit, h_raycast, h_sound, h_sound_stop, h_skill, h_cast, h_effect, h_has_perk, h_av_mod, h_special, h_aim_ref, h_guide_path};
    osk_magic_init(&M.m, &h, &g);
    if (!osk_magic_data_open(&M.data)) {
        OSK_LOGW("magic: records.osk has no magic tables (records v1.5 needed): magic off");
        return;
    }
    osk_rec_lookup_open(&M.npc, OSK_FOURCC('N', 'P', 'C', '_'));
    osk_rec_lookup_open(&M.race, OSK_FOURCC('R', 'A', 'C', 'E'));
    osk_rec_lookup_open(&M.lvsp, OSK_FOURCC('L', 'V', 'S', 'P'));
    osk_rec_lookup_open(&M.weap, OSK_FOURCC('W', 'E', 'A', 'P'));
    load_player_base_spells();
    M.shout_n = 0;
    for (u32 i = 0; i < (u32)OSK_ARRAY_COUNT(kShouts) && M.shout_n < MAX_SHOUTS; i++) {
        OskRecShou sr;
        if (osk_magic_load_shout(&M.data, kShouts[i], &M.shouts[M.shout_n])) {
            M.shout_ok[M.shout_n] = 1;
            if (osk_rec_lookup_row(&M.data.shou, kShouts[i], &sr, sizeof sr))
                memcpy(M.shout_woops[M.shout_n], sr.words, sizeof M.shout_woops[M.shout_n]);
            M.have_shout = 1;
            M.shout_n++;
        }
    }
    /* Load additional Skyrim shouts dynamically beyond the 6 MQ shouts (up to MAX_SHOUTS = 32). */
    for (u32 k = 0; M.data.shou.ok && k < M.data.shou.hdr.count && M.shout_n < MAX_SHOUTS; k++) {
        const u32 fid = M.data.shou.keys[k];
        int dup = 0;
        for (u32 j = 0; j < M.shout_n; j++) if (M.shouts[j].form_id == fid) { dup = 1; break; }
        if (dup) continue;
        OskRecShou sr;
        if (osk_magic_load_shout(&M.data, fid, &M.shouts[M.shout_n]) && M.shouts[M.shout_n].word_count > 0 && M.shouts[M.shout_n].name[0]) {
            M.shout_ok[M.shout_n] = 1;
            if (osk_rec_lookup_row(&M.data.shou, fid, &sr, sizeof sr))
                memcpy(M.shout_woops[M.shout_n], sr.words, sizeof M.shout_woops[M.shout_n]);
            M.have_shout = 1;
            M.shout_n++;
        }
    }
    /* skills: the player's (app_skills, T-SKILLS); abilities, powers, resistances & racial starting spell from RACE */
    app_magic_set_race(in->player_race ? in->player_race : RACE_NORD);
    OskMagicFxConfig fc;
    osk_magic_fx_default_config(&fc);
    osk_magic_fx_init(in->gpu, &fc);
    automagic_load(in->data_root);
    M.ok = 1;
    loadout_default();
    for (u32 i = 0; i < M.spell_n; i++) {
        const OskMagicSpell *s = &M.spells[i];
        OSK_LOGI("magic: %08x %-12s cost %.0f -> %.1f (skill %.0f) %s/%s charge %.2f fx %u proj %08x type %u light %.0f",
                 (unsigned)s->form_id, s->name, (double)s->base_cost,
                 (double)osk_magic_skill_cost(s->base_cost, school_skill(s->skill), &M.m.gmst), (double)school_skill(s->skill),
                 s->cast_type == OSK_CAST_CONCENTRATION ? "conc" : "ff", s->delivery == OSK_DELIVERY_SELF ? "self" : "aimed",
                 (double)s->charge_time, s->fx, (unsigned)s->proj.form, s->proj.type,
                 (double)(s->effect_light.radius > 0.f ? s->effect_light.radius : s->proj.light.radius));
    }
    for (int i = 0; i < MAX_SHOUTS; i++)
        if (M.shout_ok[i])
            OSK_LOGI("magic: shout %s (%s %s %s) recovery %.0f/%.0f/%.0f s", M.shouts[i].name, M.shouts[i].words[0],
                     M.shouts[i].words[1], M.shouts[i].words[2], (double)M.shouts[i].recovery[0],
                     (double)M.shouts[i].recovery[1], (double)M.shouts[i].recovery[2]);
    OSK_LOGI("magic: %u spells, %u GMSTs from records, skills alt %.0f des %.0f res %.0f, player resist frost %.0f%%",
             M.spell_n, M.m.gmst.loaded, (double)school_skill(OSK_AVI_ALTERATION), (double)school_skill(OSK_AVI_ALTERATION + 2),
             (double)school_skill(OSK_AVI_RESTORATION),
             (double)M.player_res[OSK_MAGIC_RES_FROST]);
}

void app_magic_shutdown(void) {
    if (!M.data.ok && !M.ok) return;
    for (u32 i = 0; i < RES_CACHE; i++) /* T-P4: list reads in flight write into M.rc */
        if (M.rc[i].pending && M.rc[i].sid && osk_stream_cancel(M.rc[i].sid) == 0)
            for (int spin = 0; M.rc[i].pending && spin < 100000; spin++) osk_stream_pump(1000);
    osk_magic_cancel(&M.m);
    osk_body_set_magic_hands(0, 0);
    osk_magic_fx_shutdown();
    osk_rec_lookup_close(&M.npc);
    osk_rec_lookup_close(&M.race);
    osk_rec_lookup_close(&M.lvsp);
    osk_rec_lookup_close(&M.weap);
    osk_magic_data_close(&M.data);
    M.ok = 0;
}

int app_magic_autoplay(void) { return M.auto_showcase ? 2 : M.autoplay; }
int app_magic_showcase_third(void) { return M.auto_showcase == 3; }
const OskMagic *app_magic_state(void) { return &M.m; }
void app_magic_set_perks(const struct OskPerkOwner *o) { osk_magic_set_perks(&M.m, o); }
f32 app_magic_ward_absorb(f32 incoming_damage, int *ward_broke, f32 *magicka_restored) {
    return M.ok ? osk_magic_ward_absorb(&M.m, incoming_damage, ward_broke, magicka_restored) : incoming_damage;
}
f32 app_magic_ward_absorb_dir(f32 incoming_damage, const f32 travel_dir[3], int *ward_broke, f32 *magicka_restored) {
    return M.ok ? osk_magic_ward_absorb_dir(&M.m, incoming_damage, travel_dir, ward_broke, magicka_restored) : incoming_damage;
}
f32 app_magic_av_bonus(u32 target, s32 skyrim_av) {
    if (!M.ok) return 0.f;
    f32 v = osk_magic_av_bonus(&M.m, target, skyrim_av);
    if (target == 0 && skyrim_av >= 0 && skyrim_av < ABILITY_AV_MAX) v += M.ability_av[skyrim_av];
    return v;
}
f32 app_magic_av_bonus_own(s32 skyrim_av) {
    const f32 v = app_magic_av_bonus(0, skyrim_av);
    return M.ok && skyrim_av >= 0 && skyrim_av < ABILITY_AV_MAX ? v - M.shared_av[skyrim_av] : v;
}
f32 app_magic_time_scale(void) {
    return M.ok ? osk_magic_time_scale(&M.m) : 1.f;
}
int app_magic_has_status(u32 target, u8 archetype) {
    return M.ok ? osk_magic_has_status(&M.m, target, archetype) : 0;
}
void app_magic_break_invisibility(u32 target) {
    if (M.ok) osk_magic_break_invisibility(&M.m, target);
}

static u32 actor_id(u32 ref) { return ref == 0x14u ? 0u : ref; }
int app_magic_actor_has_effect(u32 ref, u32 mgef) {
    if (!M.ok || !mgef) return 0;
    ref = actor_id(ref);
    for (u32 i = 0; !ref && i < M.ab_fx_n; i++) if (M.ab_fx[i].mgef == mgef) return 1;
    return osk_magic_actor_has_effect(&M.m, ref, mgef);
}
int app_magic_actor_has_spell(u32 ref, u32 spell) {
    if (!M.ok || !spell) return 0;
    ref = actor_id(ref);
    return (!ref && app_magic_has_ability(spell)) || osk_magic_actor_has_spell(&M.m, ref, spell);
}
int app_magic_actor_has_keyword(u32 ref, u32 kywd) {
    if (!M.ok || !kywd) return 0;
    ref = actor_id(ref);
    for (u32 i = 0; !ref && i < M.ab_kw_n; i++) if (M.ab_kw[i] == kywd) return 1;
    return osk_magic_actor_has_keyword(&M.m, ref, kywd);
}
f32 app_magic_actor_active_magnitude(u32 ref, u32 mgef) {
    if (!M.ok || !mgef) return 0.f;
    ref = actor_id(ref);
    f32 v = osk_magic_actor_active_magnitude(&M.m, ref, mgef);
    for (u32 i = 0; !ref && i < M.ab_fx_n; i++) if (M.ab_fx[i].mgef == mgef && M.ab_fx[i].mag > v) v = M.ab_fx[i].mag;
    return v;
}
u32 app_magic_actor_shader(u32 ref, f32 *age) {
    if (M.ok) return osk_magic_actor_shader(&M.m, actor_id(ref), age);
    if (age) *age = 0.f;
    return 0;
}
u8 app_magic_actor_type(u32 ref) {
    ref = actor_id(ref);
    if (!M.ok) return 0;
    if (!ref) return (u8)(OSK_MTGT_TYPED | (M.vampire ? OSK_MTGT_UNDEAD : 0));
    const int i = rc_find(ref);
    return (u8)((i >= 0 ? M.rc[i].type : 0) | (M.actor_flags ? M.actor_flags(ref) : 0u));
}
int app_magic_detects(u32 ref, f32 dist) { return M.ok && M.m.active_n ? osk_magic_detects(&M.m, app_magic_actor_type(ref), dist) : 0; }
f32 app_magic_weapon_speed_mult(u32 ref, int ranged, int enchanted) {
    return M.ok ? osk_magic_weapon_speed_mult(&M.m, actor_id(ref), ranged, enchanted) : 1.f;
}
f32 app_magic_night_eye(void) { return M.ok ? osk_magic_night_eye(&M.m) : 0.f; }
f32 app_magic_light_mult(u32 ref) { return M.ok ? osk_magic_light_mult(&M.m, actor_id(ref)) : 1.f; }
f32 app_magic_camera_shake(f32 out[3]) { return osk_magic_camera_shake(M.ok ? &M.m : NULL, out); }
int app_magic_disguise(u32 ref, u32 *faction) {
    if (M.ok) return osk_magic_disguise(&M.m, actor_id(ref), faction);
    if (faction) *faction = 0;
    return 0;
}
void app_magic_break_disguise(u32 ref) { if (M.ok) osk_magic_break_disguise(&M.m, actor_id(ref)); }

void app_magic_sync_afflictions(const OskBlessings *b) {
    if (!M.ok || !b) return;
    osk_magic_set_forms(&M.m, b->beast_form_active, b->lord_active);
    M.vampire = b->vampire_stage > 0;
    u32 want[5] = {0, 0, 0, 0, 0};
    OskBlessingBonuses bo;
    osk_blessings_compute(b, 0, &bo);
    M.bless_res[OSK_MAGIC_RES_FIRE] = bo.fire_resist_pct, M.bless_res[OSK_MAGIC_RES_SHOCK] = bo.shock_resist_pct;
    M.bless_res[OSK_MAGIC_RES_FROST] = bo.frost_resist_pct, M.bless_res[OSK_MAGIC_RES_MAGIC] = bo.magic_resist_pct;
    M.bless_known = 1;
    if (b->vampire_stage || b->lord_active) {
        want[0] = bo.vampire_sight_form, want[1] = bo.vampire_servant_form, want[2] = bo.vampire_seduction_form;
        want[3] = bo.vampire_embrace_form, want[4] = bo.vampire_drain_form;
    }
    if (!memcmp(want, M.affliction, sizeof want)) return;
    for (int i = 0; i < 5; i++)
        if (M.affliction[i] && M.affliction[i] != want[i]) app_magic_unlearn(M.affliction[i]);
    for (int i = 0; i < 5; i++)
        if (want[i] && M.affliction[i] != want[i]) app_magic_learn(want[i]);
    memcpy(M.affliction, want, sizeof want);
}

int app_magic_shout_is_fire(u32 form) {
    static struct { u32 form; u8 fire; } cache[8];
    static u32 next;
    static OskMagicShout sh; /* scratch: a few KiB, read once per shout */
    for (u32 i = 0; i < 8; i++) if (cache[i].form == form) return cache[i].fire;
    if (!M.data.ok || !osk_magic_load_shout(&M.data, form, &sh)) return 1;
    int fire = 0;
    for (u32 l = 0; l < 3 && !fire; l++)
        for (u32 e = 0; e < sh.spells[l].effect_count && !fire; e++)
            fire = osk_magic_resist_index(sh.spells[l].effects[e].resist_av) == OSK_MAGIC_RES_FIRE;
    cache[next & 7].form = form, cache[next & 7].fire = (u8)fire, next++;
    OSK_LOGI("magic: shout %08x (%s) %s", (unsigned)form, sh.name, fire ? "breathes fire" : "has no fire");
    return fire;
}

/* ------------------------------------------------------------------ menu */
static u32 menu_count(void) { return M.spell_n + shout_menu_n() + 1u; } /* spells, shouts, sword+shield */

void app_magic_menu_toggle(void) {
    if (!M.ok) return;
    M.menu = !M.menu;
    if (M.menu) {
        osk_magic_cancel(&M.m);
        body_hands();
    }
    OSK_LOGI("magic: menu %s", M.menu ? "open" : "closed");
}
int app_magic_menu_open(void) { return M.menu; }

static u32 spell_list(OskUiSpell *out, u32 cap) {
    u32 n = 0;
    if (!M.ok) return 0;
#define ADD(...) do { if (n < cap) out[n++] = (OskUiSpell){__VA_ARGS__}; } while (0)
    for (u32 i = 0; i < M.spell_n; i++) {
        const int l = M.equipped[0] == (int)i, r = M.equipped[1] == (int)i;
        ADD(.form = M.spells[i].form_id, .kind = OSK_UI_SPELL, .equip = (u8)(l && r ? 4 : l ? 2 : r ? 3 : 0),
            .cost = osk_magic_spell_cost(&M.m, &M.spells[i], school_skill(M.spells[i].skill)));
    }
    for (u32 i = 0; i < M.power_n; i++) ADD(.form = M.powers[i], .kind = OSK_UI_POWER, .equip = power_on() && M.power.form_id == M.powers[i]);
    for (int i = 0; i < MAX_SHOUTS; i++) {
        if (!shout_listed(i)) continue;
        ADD(.form = M.shouts[i].form_id, .kind = OSK_UI_SHOUT, .equip = M.m.shout == &M.shouts[i], .words = (u8)shout_words_of(i));
    }
    for (u32 i = 0; i < M.ability_n; i++) ADD(.form = M.abilities[i], .kind = OSK_UI_ACTIVE);
    for (u32 i = 0; i < OSK_MAGIC_MAX_ACTIVE; i++)
        if (M.m.active[i].remaining > 0.f && !M.m.active[i].target) ADD(.form = M.m.active[i].spell, .kind = OSK_UI_ACTIVE, .left = M.m.active[i].remaining);
#undef ADD
    return n;
}

static void spell_select(u32 form, int left) {
    if (!M.ok) return;
    for (int i = 0; i < MAX_SHOUTS; i++)
        if (M.shout_ok[i] && M.shouts[i].form_id == form) {
            shout_equip_i(i, 1);
            return;
        }
    for (u32 i = 0; i < M.power_n; i++)
        if (M.powers[i] == form) {
            if (power_on() && M.power.form_id == form) {
                f32 c = M.m.shout_cooldown;
                M.m.shout_cooldown = M.other_cooldown;
                M.other_cooldown = c;
                voice_clear();
            } else {
                power_equip(form);
            }
            return;
        }
    const int i = spell_index(form), hand = left ? 0 : 1;
    if (i >= 0) equip(hand, M.equipped[hand] == i ? -1 : i);
}

static int spell_unlock_shout(u32 form) {
    if (!M.ok || !M.unlock_shout) return 0;
    for (int i = 0; i < MAX_SHOUTS; i++) {
        if (!M.shout_ok[i] || M.shouts[i].form_id != form) continue;
        if (!M.unlock_shout(form, M.shout_woops[i])) return 0;
        if (M.cur_shout == i) shout_equip_i(i, 0);
        if (M.on_word_unlocked) M.on_word_unlocked(form);
        return 1;
    }
    return 0;
}

const OskUiMagic *osk_app_ui_magic(void) {
    static const OskUiMagic m = {spell_list, spell_select, spell_unlock_shout};
    return &m;
}

/* ------------------------------------------------------------------ scripts and the console */
static u32 voice_form(void) { return !M.m.shout ? 0u : power_on() ? M.power.form_id : M.m.shout->form_id; }
int app_magic_hold(u32 form, int slot, int on) {
    if (!M.ok || slot < OSK_APP_HAND_LEFT || slot > OSK_APP_HAND_VOICE) return 0;
    if (slot == OSK_APP_HAND_VOICE) {
        const u32 now = voice_form();
        if (!on) {
            if (!now || (form && form != now)) return 1;
            if (power_on()) power_unequip_if_active(now);
            else voice_clear();
            return 1;
        }
        if (form && form == now) return 1;
        for (int i = 0; i < MAX_SHOUTS; i++)
            if (M.shout_ok[i] && M.shouts[i].form_id == form) {
                shout_equip_i(i, 1);
                return voice_form() == form;
            }
        if (!app_magic_has_power(form)) app_magic_learn(form);
        if (!app_magic_has_power(form)) return 0;
        power_equip(form);
        return voice_form() == form;
    }
    if (!on) {
        const int i = M.equipped[slot];
        if (i >= 0 && (!form || M.spells[i].form_id == form)) equip(slot, -1);
        return 1;
    }
    const int i = spell_index(form);
    if (i < 0) return 0;
    if (M.equipped[slot] != i) equip(slot, i);
    return M.equipped[slot] == i;
}
u32 app_magic_dispel(u32 ref, u32 spell) {
    if (!M.ok) return 0;
    const u32 id = actor_id(ref);
    if (!spell) return osk_magic_dispel(&M.m, id, 0.f);
    u32 n = 0;
    for (u32 i = 0; i < OSK_MAGIC_MAX_ACTIVE; i++) { /* the module's next update ends them, and undoes what they changed */
        OskMagicActive *a = &M.m.active[i];
        if (a->remaining > 0.f && a->target == id && a->spell == spell) a->remaining = 1e-5f, n++;
    }
    return n;
}
static u32 script_apply(u32 caster, const OskMagicSpell *s, u32 target, AppMagicHitFn hit) {
    const AppMagicHitFn on_hit = M.on_hit;
    f32 pos[3] = {0.f, 0.f, 0.f};
    const f32 dir[3] = {0.f, 1.f, 0.f};
    if (target != 0x14u) osk_actors_position(target, pos, NULL);
    M.on_hit = hit;
    M.silent = 1;
    const u32 n = osk_magic_apply_spell_from(&M.m, s, caster == 0x14u ? 0u : caster ? caster : 1u, actor_id(target), 1.f, pos, dir, 1);
    M.silent = 0;
    M.on_hit = on_hit;
    return n;
}
u32 app_magic_script_cast(u32 caster, u32 spell, u32 target, AppMagicHitFn hit) {
    static OskMagicSpell s; /* (big; the effects it leaves keep no pointer to it) */
    if (!M.ok || !spell || !osk_magic_load_spell(&M.data, spell, &s)) return 0;
    for (u32 i = 0; i < s.effect_count; i++)
        if (s.effects[i].archetype == OSK_MGEF_ARCH_SUMMON || s.effects[i].archetype == OSK_MGEF_ARCH_REANIMATE) return 0;
    return script_apply(caster, &s, target, hit);
}
/* The enchantment last struck with stays read: a trap shoots twenty darts of one kind. */
u32 app_magic_enchant_strike(u32 caster, u32 ench, u32 target, AppMagicHitFn hit) {
    static OskMagicSpell s;
    static u32 once[OSK_MAGIC_MAX_EFFECTS / 32u + 1u];
    if (!M.ok || !ench) return 0;
    if (s.form_id != ench) {
        OskRecLookup t;
        OskRecEnch r;
        u32 e[OSK_MAGIC_MAX_EFFECTS * 4], n = 0;
        memset(&s, 0, sizeof s), memset(once, 0, sizeof once);
        if (!osk_rec_lookup_open(&t, OSK_FOURCC('E', 'N', 'C', 'H'))) return 0;
        const int ok = osk_rec_lookup_row(&t, ench, &r, sizeof r);
        if (ok) n = osk_rec_lookup_list(&t, r.effects, 4, e, OSK_MAGIC_MAX_EFFECTS);
        osk_rec_lookup_close(&t);
        if (!ok) return 0;
        s.form_id = ench, s.cast_type = OSK_CAST_FIRE_AND_FORGET, s.delivery = OSK_DELIVERY_CONTACT, s.skill = -1;
        for (u32 i = 0; i < n; i++) {
            OskMagicEffect *fx = &s.effects[s.effect_count];
            OskRecMgef m;
            if ((i < 32u && r.cond_mask >> i & 1u) || !osk_rec_lookup_row(&M.data.mgef, e[i * 4], &m, sizeof m)) continue;
            fx->mgef = e[i * 4], fx->flags = m.flags, fx->area = e[i * 4 + 2], fx->duration = (f32)e[i * 4 + 3];
            memcpy(&fx->magnitude, &e[i * 4 + 1], 4);
            fx->archetype = (u8)m.archetype, fx->cast_type = m.cast_type, fx->delivery = m.delivery, fx->from_record = 1;
            fx->av = (s16)m.actor_value, fx->second_av = (s16)m.second_av, fx->resist_av = (s16)m.resist_av, fx->skill = -1;
            fx->second_av_weight = m.second_av_weight, fx->taper_weight = m.taper_weight, fx->taper_duration = m.taper_duration;
            fx->assoc = m.assoc_item, fx->hit_shader = m.hit_shader, fx->base_cost = m.base_cost;
            fx->keyword_n = (u8)osk_rec_lookup_list(&M.data.mgef, m.keywords, 1, fx->keywords, OSK_MAGIC_EFFECT_KW);
            /* conditions nobody has compiled: those of weapon effects say "not while it has it already" (TrapPoisonFFContactEffect) */
            if (m.conditions && !osk_magic_gate_lookup(fx->mgef, &fx->gate)) once[s.effect_count / 32u] |= 1u << (s.effect_count % 32u);
            s.effect_count++;
        }
    }
    for (u32 i = 0; i < s.effect_count; i++)
        s.effects[i].skipped = (once[i / 32u] >> (i % 32u) & 1u) && osk_magic_actor_has_effect(&M.m, actor_id(target), s.effects[i].mgef);
    return script_apply(caster, &s, target, hit);
}
int app_magic_casting(void) {
    if (!M.ok) return 0;
    int n = 0;
    for (int h = 0; h < OSK_MAGIC_HANDS; h++) n += M.m.hand[h].spell && M.m.hand[h].state != OSK_MAGIC_ST_IDLE && M.m.hand[h].state != OSK_MAGIC_ST_RELEASE;
    return n > 1 && M.m.hand[0].spell == M.m.hand[1].spell ? 2 : n != 0;
}
#define HAZARD_STAYS 1.5f
static struct { OskMagicHazardDef def; u64 model; } s_stands[32]; /* Skyrim.esm places 8 kinds, its scripts and explosions some more */
static f32 s_stands_life[OSK_ARRAY_COUNT(s_stands)];
static u32 s_stands_n;
static u32 stands_find(u32 hazd) {
    u32 i = 0;
    while (i < s_stands_n && s_stands[i].def.form != hazd) i++;
    return i;
}
int app_magic_hazard_known(u32 hazd) {
    u32 i = stands_find(hazd);
    if (!M.ok || !hazd) return 0;
    if (i < s_stands_n) return 1;
    OskRecLookup t;
    OskRecHazd r;
    if (i == OSK_ARRAY_COUNT(s_stands) || !osk_rec_lookup_open(&t, OSK_FOURCC('H', 'A', 'Z', 'D'))) return 0;
    const int ok = osk_rec_lookup_row(&t, hazd, &r, sizeof r);
    osk_rec_lookup_close(&t);
    OskMagicHazardDef *h = &s_stands[i].def;
    if (!ok || !osk_magic_load_spell(&M.data, r.spell, &h->payload)) return 0;
    h->form = hazd, h->flags = r.flags & ~(u32)(OSK_HAZD_F_INHERIT_DURATION | OSK_HAZD_F_INHERIT_RADIUS);
    h->limit = 0; /* (the limit is for what one caster leaves) */
    h->radius = r.radius * 21.333f, h->lifetime = HAZARD_STAYS, h->interval = r.target_interval;
    s_stands[i].model = r.model_key, s_stands_life[i] = r.lifetime;
    s_stands_n++;
    return 1;
}
f32 app_magic_hazard_life(u32 hazd) {
    const u32 i = stands_find(hazd);
    return i < s_stands_n ? s_stands_life[i] : 0.f;
}
int app_magic_explosion(u32 expl, OskRecExpl *out) { return M.ok && expl && osk_rec_lookup_row(&M.data.expl, expl, out, sizeof *out); }
void app_magic_hazard_stands(u32 hazd, const f32 pos[3]) {
    const u32 i = stands_find(hazd);
    if (!M.ok || i == s_stands_n) return;
    const OskMagicHazardDef *h = &s_stands[i].def;
    if (!osk_magic_place_hazard(&M.m, h, 1u, h->payload.form_id, h->payload.fx, pos, 0.f, 0) || s_stands[i].model) return;
    for (u32 k = 0; k < OSK_MAGIC_MAX_HAZARDS; k++) /* one without a model is not to be seen at all */
        if (M.m.hazard[k].live && M.m.hazard[k].def == h) M.m.hazard[k].art = 1;
}
void app_magic_interrupt(void) {
    if (M.ok) osk_magic_cancel(&M.m);
}
void app_magic_set_voice_recovery(f32 seconds) {
    if (M.ok) M.m.shout_cooldown = seconds > 0.f ? seconds : 0.f;
}

void app_magic_weapon_taken(void) {
    if (M.ok && M.equipped[1] >= 0) equip(1, -1);
}

static void menu_input(const OskInput *in) {
    u32 n = menu_count(), p = in->pressed;
    if (p & OSK_BTN_UP) M.menu_sel = (M.menu_sel + (int)n - 1) % (int)n;
    if (p & OSK_BTN_DOWN) M.menu_sel = (M.menu_sel + 1) % (int)n;
    int sel = M.menu_sel;
    int is_spell = sel < (int)M.spell_n, shout_i = is_spell ? -1 : shout_menu_index((u32)(sel - (int)M.spell_n));
    if (p & (OSK_BTN_L | OSK_BTN_R | OSK_BTN_CROSS)) {
        int hand = (p & OSK_BTN_L) ? 0 : 1;
        if (is_spell) equip(hand, sel);
        else if (shout_i >= 0) shout_equip_i(shout_i, 1);
        else { equip(0, -1); equip(1, -1); }
    }
    if (p & (OSK_BTN_CIRCLE | OSK_BTN_START)) app_magic_menu_toggle();
}

/* ------------------------------------------------------------------ input */
/* Frame-deterministic 1P spell showcase (automagic.txt=showcase): 30 poses x 40 frames starting at frame 280.
 * Shot frame for pose k is 280 + k*40 + 28 (e.g. 308, 348, 388, ..., 1468). */
enum { SC_ACT_IDLE = 0, SC_ACT_HOLD_R, SC_ACT_HOLD_L, SC_ACT_HOLD_LR, SC_ACT_REL_R, SC_ACT_REL_LR };
typedef struct ShowcasePose { const char *tag; u32 left, right; u8 act; } ShowcasePose;
static const ShowcasePose kShowcase[] = {
    {"flames_idle",             SPL_FLAMES,           SPL_FLAMES,           SC_ACT_IDLE},
    {"flames_single",           SPL_FLAMES,           SPL_FLAMES,           SC_ACT_HOLD_R},
    {"flames_dual",             SPL_FLAMES,           SPL_FLAMES,           SC_ACT_HOLD_LR},
    {"sparks_idle",             SPL_SPARKS,           SPL_SPARKS,           SC_ACT_IDLE},
    {"sparks_single",           SPL_SPARKS,           SPL_SPARKS,           SC_ACT_HOLD_R},
    {"sparks_dual",             SPL_SPARKS,           SPL_SPARKS,           SC_ACT_HOLD_LR},
    {"frostbite_idle",          SPL_FROSTBITE,        SPL_FROSTBITE,        SC_ACT_IDLE},
    {"frostbite_single",        SPL_FROSTBITE,        SPL_FROSTBITE,        SC_ACT_HOLD_R},
    {"frostbite_dual",          SPL_FROSTBITE,        SPL_FROSTBITE,        SC_ACT_HOLD_LR},
    {"healing_idle",            SPL_HEALING,          SPL_HEALING,          SC_ACT_IDLE},
    {"healing_single",          SPL_HEALING,          SPL_HEALING,          SC_ACT_HOLD_R},
    {"healing_dual",            SPL_HEALING,          SPL_HEALING,          SC_ACT_HOLD_LR},
    {"ward_idle",               SPL_LESSER_WARD,      SPL_LESSER_WARD,      SC_ACT_IDLE},
    {"ward_single",             SPL_LESSER_WARD,      SPL_LESSER_WARD,      SC_ACT_HOLD_L},
    {"ward_dual",               SPL_LESSER_WARD,      SPL_LESSER_WARD,      SC_ACT_HOLD_LR},
    {"firebolt_single_ready",   SPL_FIREBOLT,         SPL_FIREBOLT,         SC_ACT_HOLD_R},
    {"firebolt_single_release", SPL_FIREBOLT,         SPL_FIREBOLT,         SC_ACT_REL_R},
    {"firebolt_dual_ready",     SPL_FIREBOLT,         SPL_FIREBOLT,         SC_ACT_HOLD_LR},
    {"firebolt_dual_release",   SPL_FIREBOLT,         SPL_FIREBOLT,         SC_ACT_REL_LR},
    {"icespike_single_ready",   SPL_ICE_SPIKE,        SPL_ICE_SPIKE,        SC_ACT_HOLD_R},
    {"icespike_single_release", SPL_ICE_SPIKE,        SPL_ICE_SPIKE,        SC_ACT_REL_R},
    {"icespike_dual_ready",     SPL_ICE_SPIKE,        SPL_ICE_SPIKE,        SC_ACT_HOLD_LR},
    {"lbolt_single_ready",      SPL_LIGHTNING_BOLT,   SPL_LIGHTNING_BOLT,   SC_ACT_HOLD_R},
    {"lbolt_single_release",    SPL_LIGHTNING_BOLT,   SPL_LIGHTNING_BOLT,   SC_ACT_REL_R},
    {"candle_ready",            SPL_CANDLELIGHT,      SPL_CANDLELIGHT,      SC_ACT_HOLD_R},
    {"oakflesh_ready",          SPL_OAKFLESH,         SPL_OAKFLESH,         SC_ACT_HOLD_R},
    {"oakflesh_release",        SPL_OAKFLESH,         SPL_OAKFLESH,         SC_ACT_REL_R},
    {"familiar_ready",          SPL_CONJURE_FAMILIAR, SPL_CONJURE_FAMILIAR, SC_ACT_HOLD_R},
    {"fury_ready",              SPL_FURY,             SPL_FURY,             SC_ACT_HOLD_R},
    {"mixed_flames_heal",       SPL_HEALING,          SPL_FLAMES,           SC_ACT_HOLD_LR},
};
#define SHOWCASE_COUNT (sizeof kShowcase / sizeof kShowcase[0])
#define SHOWCASE_START_FRAME 280u
#define SHOWCASE_STEP_FRAMES 50u

static void automagic_showcase_input(OskInput *in, const OskGameSettings *s, int ready) {
    in->buttons &= ~(s->btn_attack | s->btn_block);
    in->pressed &= ~(s->btn_attack | s->btn_block);
    in->lx = in->ly = in->rx = in->ry = 0.f;
    if (M.pav) {
        M.pav->base[OSK_AV_MAGICKA] = 500.f; /* enough for dual-cast Firebolt (101 mp) & Ice Spike (126 mp) */
        M.pav->cur[OSK_AV_MAGICKA] = 500.f;
        M.pav->cur[OSK_AV_HEALTH] = M.pav->base[OSK_AV_HEALTH];
    }
    if (!ready || M.frame < SHOWCASE_START_FRAME) return;
    const u32 rel = M.frame - SHOWCASE_START_FRAME;
    const u32 idx = rel / SHOWCASE_STEP_FRAMES;
    const u32 sub = rel % SHOWCASE_STEP_FRAMES;
    if (idx >= SHOWCASE_COUNT) return;
    const ShowcasePose *p = &kShowcase[idx];
    if ((int)idx != M.auto_equipped_sc) {
        M.auto_equipped_sc = (int)idx;
        osk_magic_cancel(&M.m);
        equip(0, p->left ? spell_index(p->left) : -1);
        equip(1, p->right ? spell_index(p->right) : -1);
        OSK_LOGI("magic: showcase [%02u] %s (frame %u)", (unsigned)idx, p->tag, (unsigned)M.frame);
    }
    u32 btn = 0;
    switch (p->act) {
    case SC_ACT_HOLD_R: btn = s->btn_attack; break;
    case SC_ACT_HOLD_L: btn = s->btn_block; break;
    case SC_ACT_HOLD_LR: btn = s->btn_attack | s->btn_block; break;
    case SC_ACT_REL_R: if (sub < 36u) btn = s->btn_attack; break;
    case SC_ACT_REL_LR: if (sub < 36u) btn = s->btn_attack | s->btn_block; break;
    default: break;
    }
    in->buttons |= btn;
    if (sub == 0u) in->pressed |= btn;
}

static void automagic_input(OskInput *in, const OskGameSettings *s, f32 dt, int ready) {
    if (M.auto_showcase) { automagic_showcase_input(in, s, ready); return; }
    M.auto_t += dt;
    in->buttons &= ~(s->btn_attack | s->btn_block);
    in->pressed &= ~(s->btn_attack | s->btn_block);
    if (M.auto_t < 6.f) return;
    u32 sc = M.auto_all ? (u32)((M.auto_t - 6.f) / M.auto_step) % SC_COUNT : M.auto_sc;
    if ((int)sc != M.auto_equipped_sc) { /* equip for the step */
        M.auto_equipped_sc = (int)sc;
        M.auto_phase_t = 0.f;
        M.auto_candle_done = 0;
        M.freezes = 0;
        static const u32 right[SC_COUNT] = {SPL_FLAMES, SPL_SPARKS, SPL_FIREBOLT, SPL_FLAMES, 0, SPL_CANDLELIGHT};
        equip(1, right[sc] ? spell_index(right[sc]) : -1);
        equip(0, sc == SC_HEALING ? spell_index(SPL_HEALING) : -1);
        OSK_LOGI("magic: automagic step %s", kScenario[sc]);
    }
    M.auto_phase_t += dt;
    f32 t = M.auto_phase_t;
    int near = M.target_dist < 900.f;
    if (M.target_dist < 450.f) in->ly = 0.f; /* stand off: streams and bolts stay in view */
    if (!ready) return; /* autoplay raises the hands first (SQUARE press) */
    switch (sc) {
    case SC_FLAMES:
    case SC_SPARKS: if (near && fmodf(t, 3.f) < 1.f) in->buttons |= s->btn_attack; break; /* 1 s bursts */
    case SC_FIREBOLT: if (near && fmodf(t, 1.8f) < 0.8f) in->buttons |= s->btn_attack; break;
    case SC_HEALING:
        if (fmodf(t, 6.f) < 3.f) in->buttons |= s->btn_block; /* heal 3 s, flames 2 s */
        else if (near && fmodf(t, 6.f) < 5.f) in->buttons |= s->btn_attack;
        break;
    case SC_FORCE: /* full shout (Fus Ro Dah: auto-fires at the third word) whenever ready, Fus when ready again */
        if (near && M.m.shout_cooldown <= 0.f && M.sq_down != 2) M.sq_t = SHOUT_TAP_S, M.sq_down = 2;
        break;
    case SC_CANDLE:
        if (!M.auto_candle_done && t > 1.f) {
            if (t < 2.f) in->buttons |= s->btn_attack; /* charge 0.5 s, release at 2 s, switch to Flames at 2.5 s */
            else if (t >= 2.5f) M.auto_candle_done = 1, equip(1, spell_index(SPL_FLAMES));
        } else if (M.auto_candle_done && near && fmodf(t, 5.f) < 3.f) in->buttons |= s->btn_attack;
        break;
    }
}

void app_magic_filter_input(OskInput *in, const OskGameSettings *s, f32 dt, int ready, int autoplay) {
    if (!M.ok || !in) return;
    if (M.menu) {
        menu_input(in);
        in->buttons = in->pressed = 0;
        in->lx = in->ly = in->rx = in->ry = 0.f;
        M.held[0] = M.held[1] = M.shout_held = 0;
        M.sq_down = 0, M.sq_t = 0.f;
        return;
    }
    if (M.autoplay) automagic_input(in, s, dt, ready);
    /* spell hands: R / L cast instead of attack / block; pressing one with the hands down raises them first */
    u32 mask = 0;
    for (int h = 0; h < OSK_MAGIC_HANDS; h++) {
        u32 b = h ? s->btn_attack : s->btn_block;
        const int casts = M.equipped[h] >= 0 || M.staff_ench[h]; /* a spell, or a staff: it casts, it never swings */
        M.held[h] = casts && (in->buttons & b);
        if (casts) {
            if ((in->pressed & b) && !ready) in->pressed |= s->btn_ready;
            mask |= b;
        }
    }
    /* Dedicated shout button (Vita rear R2 / DS4 R2) works directly without overloading SQUARE.
     * SQUARE tap/hold fallback remains active when btn_shout is not pressed. */
    if (M.have_shout && M.m.shout) {
        const int direct_shout = s->btn_shout && (in->buttons & s->btn_shout);
        if (direct_shout) {
            M.shout_held = 1;
            in->buttons &= ~s->btn_shout;
            in->pressed &= ~s->btn_shout;
        } else if (M.autoplay || autoplay) { /* scripted input (G1 autocombat holds SQUARE to draw): no shout from SQUARE */
            if (M.sq_down == 2 && (M.sq_t += dt) > 2.f) M.sq_down = 0, M.sq_t = 0.f;
            M.shout_held = M.sq_down && M.sq_t >= SHOUT_TAP_S;
        } else if (in->buttons & s->btn_ready) {
            if (!M.sq_down) M.sq_t = 0.f;
            M.sq_down = 1;
            M.sq_t += dt;
            in->buttons &= ~s->btn_ready;
            in->pressed &= ~s->btn_ready;
            M.shout_held = M.sq_down && M.sq_t >= SHOUT_TAP_S;
        } else if (M.sq_down) {
            if (M.sq_t < SHOUT_TAP_S) in->pressed |= s->btn_ready; /* tap: draw / sheathe */
            M.sq_down = 0;
            M.sq_t = 0.f;
            M.shout_held = 0;
        } else {
            M.shout_held = 0;
        }
    } else {
        M.shout_held = 0;
        M.sq_down = 0;
        M.sq_t = 0.f;
    }
    in->buttons &= ~mask;
    in->pressed &= ~mask;
}

/* ------------------------------------------------------------------ frame */
static void merge_lights(OskFrameView *v, f32 fade) {
    f32 ml[4][8];
    u32 n = osk_magic_lights(&M.m, ml, 3); /* up to 3 magic lights; at least one world light slot stays */
    M.lights = n;
    if (n > M.peak_lights) M.peak_lights = n;
    if (!n) return;
    f32 k = fade <= 0.f ? 1.f : fade >= 1.f ? 0.f : 1.f - fade;
    u32 world = v->point_light_count;
    u32 keep = world + n <= 4 ? world : 4 - n; /* world lights are sorted by priority: drop the tail */
    for (u32 i = 0; i < n; i++) {
        for (int c = 4; c < 7; c++) ml[i][c] *= k;
        memcpy(v->point_lights[keep + i], ml[i], sizeof ml[i]);
        v->point_lights[keep + i][8] = 0.f;
    }
    v->point_light_count = keep + n;
    for (u32 i = 0; v->light_sets && i < n && v->light_set_count < OSK_VIEW_LIGHTS; i++) { /* T-LIGHTSETS */
        ml[i][7] = -1.f; /* moving */
        v->light_set[v->light_set_count][8] = 0.f;
        memcpy(v->light_set[v->light_set_count++], ml[i], sizeof ml[i]);
    }
}

/* ---- issue #4: the game's own art for spells (app/fx_art.h): the casting art in a readied hand, the projectile's model
 * along a stream (Flames, Frostbite) or on a missile in flight, the impact set's model where a stream or missile lands,
 * the explosion's model where one bursts. A spell with art has magic_fx's stand-in glow turned off (OSK_MAGIC_ART_ON). */
static struct {
    OskArtId hand[OSK_MAGIC_HANDS], stream[OSK_MAGIC_HANDS], hit[OSK_MAGIC_HANDS];
    const OskMagicSpell *hand_spell[OSK_MAGIC_HANDS], *stream_spell[OSK_MAGIC_HANDS], *hit_spell[OSK_MAGIC_HANDS];
    u8 prev_state[OSK_MAGIC_HANDS];
    u32 prev_fired[OSK_MAGIC_HANDS]; /* OskMagicCaster.fired seen: a self spell's burst plays as it leaves the hand */
    f32 hit_t[OSK_MAGIC_HANDS], hand_scale[OSK_MAGIC_HANDS];
    OskArtId proj[OSK_MAGIC_MAX_PROJ];
    const OskMagicSpell *proj_spell[OSK_MAGIC_MAX_PROJ];
    f32 proj_age[OSK_MAGIC_MAX_PROJ];
    OskArtId hazard[OSK_MAGIC_MAX_HAZARDS];
    u8 hazard_any;
} MA;
static const OskArtTime kArtImpact = {0.f, 0.f, 0.5f, 0.f}, kArtBurst = {0.f, 0.f, 1.0f, 0.f},
                        kArtConcLinger = {0.f, 0.f, 0.14f, 0.f};

static void art_check(const OskMagicSpell *cs) {
    OskMagicSpell *s = (OskMagicSpell *)cs; /* ours (M.spells, M.shouts, M.power) */
    if (!s || (s->art & OSK_MAGIC_ART_CHECKED)) return;
    /* Only suppress fallback hand/projectile FX when hand or projectile art actually exists (not solely art_hit). */
    const int on = osk_art_has(s->art_hand) || osk_art_has(s->art_proj);
    s->art = (u8)(OSK_MAGIC_ART_CHECKED | (on ? OSK_MAGIC_ART_ON : 0));
    OSK_LOGI("magic: %s art %s (hand %d, hit %d, projectile %d, impact %d, explosion %d)", s->name, on ? "from the game's models" : "stand-in glow",
             osk_art_has(s->art_hand), osk_art_has(s->art_hit), osk_art_has(s->art_proj), osk_art_has(s->art_impact), osk_art_has(s->art_expl));
}
static void art_burst(u64 model, const f32 pos[3], const f32 dir[3], f32 life, const OskArtTime *t) {
    if (!model) return;
    f32 m[12];
    const f32 back[3] = {-dir[0], -dir[1], -dir[2]}; /* impact models face out of what was struck: +Z */
    osk_art_frame_at(m, pos, back, 2);
    osk_art_start(model, m, life, t);
}
static void art_hold_ex(OskArtId *id, const OskMagicSpell **cur, const OskMagicSpell *s, u64 model, const f32 m[12],
                        const OskArtTime *t) {
    if (*id && (*cur != s || !osk_art_alive(*id))) osk_art_stop(*id), *id = 0;
    if (!model) return;
    if (*id) osk_art_move(*id, m);
    else *id = osk_art_start(model, m, 0.f, t), *cur = s;
}
static void art_hold(OskArtId *id, const OskMagicSpell **cur, const OskMagicSpell *s, u64 model, const f32 m[12]) {
    art_hold_ex(id, cur, s, model, m, NULL);
}
static void art_release(OskArtId *id) {
    if (*id) osk_art_stop(*id), *id = 0;
}
/* HAZD models (Skyrim.esm MODL); the ones without a model show nothing but their effect */
static u64 hazard_model(const OskMagicHazardDef *d) {
    const u32 form = d->form;
    for (u32 i = 0; i < s_stands_n; i++) if (&s_stands[i].def == d) return s_stands[i].model;
    static const struct { u32 form; const char *path; } k[] = {
        {0x0008F3EEu, "meshes/magic/firewallfx01.nif"},  {0x0008F3F4u, "meshes/magic/frostbarrier01.nif"},
        {0x000591A5u, "meshes/magic/shockwallfx01.nif"}, {0x000B79F9u, "meshes/magic/blizzardhazard.nif"},
        {0x000B7A04u, "meshes/magic/blizzardhazard.nif"}, {0x0004E80Cu, "meshes/magic/turnundeadhazard.nif"},
        {0x000FEAD3u, "meshes/magic/healinghazard.nif"}, {0x000153BFu, "meshes/effects/fxfire01new.nif"},
    };
    for (u32 i = 0; i < OSK_ARRAY_COUNT(k); i++)
        if (k[i].form == form) return osk_path_key(k[i].path);
    return 0;
}
static void art_hazards(OskMagic *m) {
    u8 any = 0;
    for (u32 i = 0; i < OSK_MAGIC_MAX_HAZARDS; i++) {
        OskMagicHazard *h = &m->hazard[i];
        if (MA.hazard[i] && (!h->live || !h->art)) osk_art_stop(MA.hazard[i]), MA.hazard[i] = 0; /* gone, or the slot was reused */
        if (!h->live) continue;
        any = 1;
        if (MA.hazard[i] || h->art) continue;
        const u64 model = hazard_model(h->def);
        if (!model || !osk_art_has(model)) continue;
        f32 w[12];
        const f32 up[3] = {0.f, 0.f, 1.f};
        osk_art_frame_at(w, h->pos, up, 2);
        MA.hazard[i] = osk_art_start(model, w, h->def->lifetime == HAZARD_STAYS ? 0.f : h->remaining, NULL); /* a standing one: till it is gone */
        h->art = MA.hazard[i] != 0;
    }
    MA.hazard_any = any;
}
static void art_frame(const OskMagic *m, int ready, const f32 feet[3], const f32 aim_dir[3], f32 dt) {
    /* Converged dual cast (Aimed Conc, Aimed FF, Self FF): both hands merge into one supercharged focal point.
     * Self Conc (Healing, Ward) keeps separate per-hand casting poses like native Skyrim LE. */
    const OskMagicSpell *ds = m->dual_cast ? m->hand[0].spell : NULL;
    const int dual_conv = ds && !(ds->cast_type == OSK_CAST_CONCENTRATION && ds->delivery == OSK_DELIVERY_SELF) &&
                          (m->hand[0].state == OSK_MAGIC_ST_CHARGING || m->hand[0].state == OSK_MAGIC_ST_READY ||
                           m->hand[0].state == OSK_MAGIC_ST_CASTING);
    /* Horizontal torso facing for full-body Hit Art (WardBodyFX, HealConTargetFX01, ShieldSpellBodyFX are ~220u tall, +Y forward) */
    f32 body_fwd[3] = {aim_dir[0], aim_dir[1], 0.f};
    const f32 fl = sqrtf(body_fwd[0] * body_fwd[0] + body_fwd[1] * body_fwd[1]);
    if (fl > 1e-4f) body_fwd[0] /= fl, body_fwd[1] /= fl;
    else body_fwd[0] = 0.f, body_fwd[1] = 1.f;
    const f32 torso[3] = {feet[0], feet[1], feet[2] + 72.f};
    for (int h = 0; h < OSK_MAGIC_HANDS; h++) {
        const OskMagicCaster *c = &m->hand[h];
        const OskMagicSpell *s = c->spell;
        const int on = s && (s->art & OSK_MAGIC_ART_ON);
        /* 1. Hand casting art (art_hand) */
        if (on && (ready || c->state != OSK_MAGIC_ST_IDLE) && !(dual_conv && h == 1)) {
            f32 w[12];
            if (s->is_ward) {
                const int active = c->state == OSK_MAGIC_ST_CASTING || c->state == OSK_MAGIC_ST_CHARGING ||
                                   c->state == OSK_MAGIC_ST_READY;
                if (active) {
                    /* WardShieldHand01 faces along +Y (XZ disc of size 45x36u): col = 1 stands it upright facing forward! */
                    const f32 wp[3] = {c->origin[0] + c->dir[0] * 6.f, c->origin[1] + c->dir[1] * 6.f,
                                       c->origin[2] + c->dir[2] * 6.f};
                    osk_art_frame_at(w, wp, c->dir, 1);
                    osk_art_scale(w, c->dual ? 1.55f : 1.35f);
                } else {
                    osk_art_frame_at(w, c->origin, c->dir, 1);
                }
                art_hold(&MA.hand[h], &MA.hand_spell[h], s, s->art_hand, w);
                if (MA.hand[h]) osk_art_set_flags(MA.hand[h], active ? 0 : OSK_ART_F_BILLBOARD_ONLY);
            } else {
                const f32 *pos = dual_conv ? m->dual_origin : c->origin;
                const f32 *dir = dual_conv ? m->dual_dir : c->dir;
                osk_art_frame_at(w, pos, dir, 1);
                f32 sc_tgt = 1.f;
                if (s->fx == OSK_MAGIC_FX_HEAL) {
                    /* HealFXHand01 rest pose is full-cast scale (r=13.5u); smoothly expand from a compact palm glow in
                     * idle (0.48) to full radiant aura while casting (1.0 / 1.12 dual) with zero pop on transition. */
                    sc_tgt = (c->state == OSK_MAGIC_ST_CASTING) ? (c->dual ? 1.12f : 1.0f) : 0.48f;
                } else if (dual_conv) {
                    const f32 ch = (c->state == OSK_MAGIC_ST_CHARGING && s->charge_time > 0.f)
                                       ? fminf(c->t / s->charge_time, 1.f)
                                       : 1.f;
                    const f32 ds_max = s->dual_scale > 1.05f ? s->dual_scale : 1.40f;
                    sc_tgt = 1.f + (ds_max - 1.f) * (0.4f + 0.6f * ch);
                } else if (c->state == OSK_MAGIC_ST_CHARGING) {
                    const f32 ch = s->charge_time > 0.f ? fminf(c->t / s->charge_time, 1.f) : 1.f;
                    sc_tgt = 1.f + 0.35f * ch;
                } else if (c->state == OSK_MAGIC_ST_READY) {
                    sc_tgt = 1.35f;
                } else if (c->state == OSK_MAGIC_ST_CASTING) {
                    sc_tgt = c->dual ? 1.25f : 1.15f;
                } else if (c->state == OSK_MAGIC_ST_RELEASE) {
                    sc_tgt = (s->fx == OSK_MAGIC_FX_ALTERATION) ? 1.85f : 0.85f;
                }
                if (MA.hand_spell[h] != s || MA.hand_scale[h] <= 0.01f) MA.hand_scale[h] = sc_tgt;
                else {
                    const f32 k = fminf(1.f, dt * 12.f);
                    MA.hand_scale[h] += (sc_tgt - MA.hand_scale[h]) * k;
                }
                if (fabsf(MA.hand_scale[h] - 1.f) > 1e-3f) osk_art_scale(w, MA.hand_scale[h]);
                art_hold(&MA.hand[h], &MA.hand_spell[h], s, s->art_hand, w);
                if (MA.hand[h]) osk_art_set_flags(MA.hand[h], 0);
            }
        } else {
            art_release(&MA.hand[h]);
            MA.hand_scale[h] = 0.f;
        }
        /* 2. Aimed concentration stream art (Flames, Frostbite) */
        const int stream = on && c->state == OSK_MAGIC_ST_CASTING && s->cast_type == OSK_CAST_CONCENTRATION &&
                           s->delivery != OSK_DELIVERY_SELF && !(s->proj.type & OSK_PROJ_BEAM);
        if (stream && !(dual_conv && h == 1)) {
            f32 sw[12];
            const f32 *sp = dual_conv ? m->dual_origin : c->origin;
            const f32 *sd = dual_conv ? m->dual_dir : c->dir;
            osk_art_frame_at(sw, sp, sd, 1);
            if (dual_conv) osk_art_scale(sw, s->dual_scale > 1.05f ? s->dual_scale : 1.35f);
            art_hold_ex(&MA.stream[h], &MA.stream_spell[h], s, s->art_proj, sw, &kArtConcLinger);
        } else {
            art_release(&MA.stream[h]);
        }
        /* 3. Self-spell Hit Art (body-sized ~220u meshes anchored at player torso with col = 1 = +Y forward!) */
        const int self_conc_hit = s && s->art_hit && osk_art_has(s->art_hit) && s->delivery == OSK_DELIVERY_SELF &&
                                  s->cast_type == OSK_CAST_CONCENTRATION && c->state == OSK_MAGIC_ST_CASTING &&
                                  !(c->dual && h == 1);
        if (self_conc_hit) {
            f32 hw[12];
            osk_art_frame_at(hw, torso, body_fwd, 1);
            if (s->is_ward && c->dual) osk_art_scale(hw, 1.15f);
            art_hold_ex(&MA.hit[h], &MA.hit_spell[h], s, s->art_hit, hw, &kArtConcLinger);
        } else {
            art_release(&MA.hit[h]);
        }
        if (s && s->art_hit && osk_art_has(s->art_hit) && s->delivery == OSK_DELIVERY_SELF && s->cast_type != OSK_CAST_CONCENTRATION &&
            m->hand[c->dual ? 0 : h].fired != MA.prev_fired[h] && !(c->dual && h == 1)) { /* at the SpellFire_Event */
            f32 bw[12];
            osk_art_frame_at(bw, torso, body_fwd, 1);
            if (c->dual) osk_art_scale(bw, 1.25f);
            osk_art_start(s->art_hit, bw, 1.6f, &kArtBurst);
        }
        /* 4. Where a stream or a beam lands: the impact, a few times a second */
        const f32 range = s ? (s->delivery == OSK_DELIVERY_CONTACT ? 192.f : (s->proj.range > 0.f ? s->proj.range : 1024.f)) : 0.f;
        if (dt > 0.f) MA.hit_t[h] -= dt;
        if (on && c->state == OSK_MAGIC_ST_CASTING && s->delivery != OSK_DELIVERY_SELF && !(dual_conv && h == 1) &&
            c->stream_len > 1.f && c->stream_len < range - 1.f && MA.hit_t[h] <= 0.f) {
            MA.hit_t[h] = 0.15f;
            const f32 *so = dual_conv ? m->dual_origin : c->origin;
            const f32 *sd = dual_conv ? m->dual_dir : c->dir;
            f32 p[3];
            for (int k = 0; k < 3; k++) p[k] = so[k] + sd[k] * c->stream_len;
            art_burst(s->art_impact, p, sd, 0.3f, &kArtImpact);
        }
        MA.prev_state[h] = c->state;
        MA.prev_fired[h] = m->hand[c->dual ? 0 : h].fired;
    }
    for (u32 i = 0; i < OSK_MAGIC_MAX_PROJ; i++) {
        const OskMagicProjectile *p = &m->proj[i];
        const int on = p->live && p->spell && (p->spell->art & OSK_MAGIC_ART_ON);
        if (MA.proj[i] && (!p->live || p->spell != MA.proj_spell[i] || p->age < MA.proj_age[i])) { /* it ended */
            art_release(&MA.proj[i]);
            const OskMagicSpell *e = MA.proj_spell[i];
            if (!p->live && p->struck && e) {
                if (e->art_expl) art_burst(e->art_expl, p->pos, p->dir, 0.6f, &kArtBurst);
                else art_burst(e->art_impact, p->pos, p->dir, 0.4f, &kArtImpact);
            }
        }
        if (on) {
            f32 w[12];
            osk_art_frame_at(w, p->pos, p->dir, 1);
            if (p->dual) osk_art_scale(w, p->spell->dual_scale > 1.05f ? p->spell->dual_scale : 1.35f);
            art_hold(&MA.proj[i], &MA.proj_spell[i], p->spell,
                     p->dual && p->spell->art_proj_dual ? p->spell->art_proj_dual : p->spell->art_proj, w);
        }
        MA.proj_age[i] = p->live ? p->age : 0.f;
    }
}

static void refresh_hand_origins(const AppMagicFrame *f) {
    f32 tgt[3];
    for (int k = 0; k < 3; k++) tgt[k] = f->eye[k] + f->fwd[k] * 1500.f;
    for (int h = 0; h < OSK_MAGIC_HANDS; h++) {
        f32 pos[3];
        if (!osk_body_hand_pos(h, pos)) {
            f32 side = h ? 18.f : -18.f;
            for (int k = 0; k < 3; k++) pos[k] = f->eye[k] + f->fwd[k] * 40.f + f->right[k] * side;
            pos[2] -= 25.f;
        }
        memcpy(M.m.hand[h].origin, pos, sizeof pos);
        const OskMagicSpell *s = M.m.hand[h].spell;
        if (s && s->delivery != OSK_DELIVERY_SELF) {
            f32 d[3] = {tgt[0] - pos[0], tgt[1] - pos[1], tgt[2] - pos[2]};
            f32 l = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
            if (l > 1.f) M.m.hand[h].dir[0] = d[0] / l, M.m.hand[h].dir[1] = d[1] / l, M.m.hand[h].dir[2] = d[2] / l;
            else memcpy(M.m.hand[h].dir, f->fwd, 12);
        } else {
            memcpy(M.m.hand[h].dir, f->fwd, 12);
        }
    }
    for (int k = 0; k < 3; k++) M.m.dual_origin[k] = 0.5f * (M.m.hand[0].origin[k] + M.m.hand[1].origin[k]);
    const OskMagicSpell *ds = M.m.hand[0].spell;
    if (ds && ds->delivery != OSK_DELIVERY_SELF) {
        f32 d[3] = {tgt[0] - M.m.dual_origin[0], tgt[1] - M.m.dual_origin[1], tgt[2] - M.m.dual_origin[2]};
        f32 l = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        if (l > 1.f) M.m.dual_dir[0] = d[0] / l, M.m.dual_dir[1] = d[1] / l, M.m.dual_dir[2] = d[2] / l;
        else memcpy(M.m.dual_dir, f->fwd, 12);
    } else {
        memcpy(M.m.dual_dir, f->fwd, 12);
    }
}

/* ------------------------------------------------------------------ NPC combat magic
 * What an NPC casts in a fight: its NPC_ spell list (SPLO, with the template it takes spells from) and its race's, the
 * leveled spell lists (LVSP) in them resolved at its level, and the staff in its hand. The actor's combat AI chooses
 * and times the cast (engine/actor: CSTY weights, fCombatMagic* GMSTs, the cast clips); at the clip's SpellFire event
 * the spell leaves through engine/magic as the player's would: projectiles, streams, wards, self spells. */
#define NPC_BOOKS 16
#define NPC_SPELL_CACHE 24 /* loaded spells NPCs cast (shared: a camp of mages knows a few between them) */
#define NPC_SPELL_KEEP 12.f /* seconds a loaded spell stays after its last use (a projectile's flight, a held cast) */
typedef struct NpcBook {
    u32 ref, staff, seen; /* staff: the enchantment of the staff in its hand; seen: M.frame of the last use */
    u8 n, ready, styled, pad;
    OskActorSpell sp[OSK_ACTOR_SPELLS];
    OskCombatStyle style;
} NpcBook;
static NpcBook s_book[NPC_BOOKS];
static struct { u32 form; f32 idle; OskMagicSpell s; } s_nsp[NPC_SPELL_CACHE];
static struct { u32 ref; u8 hand, pad[3]; } s_held[OSK_MAGIC_MAX_NPC];
static struct { u32 ref, kinds; } s_npc_active[OSK_MAGIC_MAX_TARGETS]; /* this frame's self spells up on each NPC */
static u32 s_npc_active_n;

/* OSK_CAST_TRACE: every NPC cast and spell book in the log */
static int cast_trace(void) {
    static int t = -1;
    if (t < 0) t = getenv("OSK_CAST_TRACE") != NULL;
    return t;
}
static int spell_hostile(const OskMagicSpell *s) {
    for (u32 i = 0; i < s->effect_count; i++)
        if (!s->effects[i].skipped && (s->effects[i].flags & OSK_MGEF_F_HOSTILE)) return 1;
    return 0;
}
static u32 npc_hash(u32 x) {
    x ^= x >> 16, x *= 0x7feb352du, x ^= x >> 15, x *= 0x846ca68bu, x ^= x >> 16;
    return x;
}
/* A leveled spell list at `level`: the entries of the highest level not above it (all levels up to it with LVLF "all
 * levels"), one of them by the actor's own roll. Returns the SPEL, 0 for none, the form itself when it is no list. */
static u32 lvsp_pick(u32 form, f32 level, u32 seed, int depth) {
    OskRecLvsp l;
    if (!M.lvsp.ok || !osk_rec_lookup_row(&M.lvsp, form, &l, sizeof l)) return form;
    if (depth > 4 || (l.chance_none && npc_hash(seed) % 100u < l.chance_none)) return 0;
    u32 e[32 * 3];
    const u32 n = osk_rec_lookup_list(&M.lvsp, l.entries, 3, e, 32);
    u32 top = 0, k = 0, pick[32];
    for (u32 i = 0; i < n; i++)
        if ((f32)e[i * 3] <= level && e[i * 3] > top) top = e[i * 3];
    for (u32 i = 0; i < n; i++)
        if ((f32)e[i * 3] <= level && ((l.flags & 0x1u) || e[i * 3] == top)) pick[k++] = e[i * 3 + 1];
    if (!k) return 0;
    return lvsp_pick(pick[npc_hash(seed * 31u + form) % k], level, seed + 1u, depth + 1);
}
/* What the combat AI makes of a spell (OSK_ASPELL_*, flags), from its first applied effect. -1: not a combat spell. */
static int npc_spell_kind(const OskMagicSpell *s, u8 *flags) {
    const OskMagicEffect *e = NULL;
    for (u32 i = 0; i < s->effect_count && !e; i++)
        if (!s->effects[i].skipped) e = &s->effects[i];
    if (!e || s->type != OSK_SPEL_SPELL || s->cast_type == OSK_CAST_CONSTANT) return -1;
    const int self = s->delivery == OSK_DELIVERY_SELF, hostile = (e->flags & OSK_MGEF_F_HOSTILE) != 0;
    *flags = (u8)((s->cast_type == OSK_CAST_CONCENTRATION ? OSK_ASPELL_F_CONC : 0) | (self ? OSK_ASPELL_F_SELF : 0) |
                  (s->equip == OSK_EQUP_LEFT_HAND ? OSK_ASPELL_F_LEFT : 0));
    if (s->is_ward) return *flags |= OSK_ASPELL_F_WARD, OSK_ASPELL_WARD;
    switch (e->archetype) {
    case OSK_MGEF_ARCH_SUMMON: return OSK_ASPELL_SUMMON;
    case OSK_MGEF_ARCH_REANIMATE: return OSK_ASPELL_REANIMATE;
    case OSK_MGEF_ARCH_CLOAK: return OSK_ASPELL_CLOAK;
    case OSK_MGEF_ARCH_INVISIBILITY: return OSK_ASPELL_INVISIBILITY;
    case OSK_MGEF_ARCH_BOUND_WEAPON: case OSK_MGEF_ARCH_LIGHT: return -1; /* the player's hands and light only, as yet */
    case OSK_MGEF_ARCH_DISARM: return OSK_ASPELL_DISARM;
    case OSK_MGEF_ARCH_PARALYSIS: return OSK_ASPELL_PARALYZE;
    case OSK_MGEF_ARCH_VALUE_MOD: case OSK_MGEF_ARCH_PEAK_VALUE_MOD: case OSK_MGEF_ARCH_DUAL_VALUE_MOD:
        if (self && !hostile && !(e->flags & OSK_MGEF_F_DETRIMENTAL) && e->av == 24) return OSK_ASPELL_HEAL;  /* Health */
        if (self && !hostile && !(e->flags & OSK_MGEF_F_DETRIMENTAL) && e->av == 39) return OSK_ASPELL_ARMOR; /* DamageResist */
        break;
    default: break;
    }
    return !self && hostile ? OSK_ASPELL_ATTACK : -1;
}
static f32 npc_spell_range(const OskMagicSpell *s) {
    if (s->delivery == OSK_DELIVERY_CONTACT) return 192.f;
    return s->proj.range > 0.f ? s->proj.range : 0.f; /* 0: the AI's 2048 */
}
/* A loaded spell an NPC casts (staff: ENCH). NULL when it cannot be loaded or the cache is busy. */
static const OskMagicSpell *npc_spell(u32 form, int staff) {
    int free_i = -1;
    f32 idle = NPC_SPELL_KEEP;
    for (int i = 0; i < NPC_SPELL_CACHE; i++) {
        if (s_nsp[i].form == form && s_nsp[i].s.staff == (u8)(staff != 0)) return s_nsp[i].idle = 0.f, &s_nsp[i].s;
        if (!s_nsp[i].form && free_i < 0) free_i = i, idle = 1e9f;
        else if (s_nsp[i].form && s_nsp[i].idle >= idle) free_i = i, idle = s_nsp[i].idle;
    }
    if (free_i < 0) return NULL;
    s_nsp[free_i].form = 0;
    if (!(staff ? osk_magic_load_ench(&M.data, form, &s_nsp[free_i].s) : osk_magic_load_spell(&M.data, form, &s_nsp[free_i].s))) return NULL;
    art_check(&s_nsp[free_i].s);
    s_nsp[free_i].form = form, s_nsp[free_i].idle = 0.f;
    return &s_nsp[free_i].s;
}
static void npc_book_add(NpcBook *b, const OskMagicSpell *s, int kind, u8 fl, const OskQuestActorStats *st) {
    if (b->n >= OSK_ACTOR_SPELLS) return;
    for (u32 i = 0; i < b->n; i++)
        if (b->sp[i].form == s->form_id) return;
    OskActorSpell *a = &b->sp[b->n];
    memset(a, 0, sizeof *a);
    a->form = s->form_id;
    a->base_cost = s->staff ? 0.f : s->base_cost;
    a->range = npc_spell_range(s);
    a->kind = (u8)kind;
    const int k = s->skill - OSK_AV_FIRST_SKILL;
    a->skill = (u8)(st && k >= 0 && k < 18 ? st->skill[k] : 15u); /* (15: the skill an actor starts from) */
    a->charges = s->staff ? 0xFFFFu : 0u; /* an NPC's staff never runs dry (Skyrim) */
    a->charge = s->charge_time;
    a->flags = fl;
    /* the strongest first (the AI takes the first it can pay for): cost follows strength in Skyrim's spell maths */
    for (u32 i = b->n; i > 0 && b->sp[i - 1].base_cost < a->base_cost; i--) {
        const OskActorSpell t = b->sp[i - 1];
        b->sp[i - 1] = *a, *a = t, a = &b->sp[i - 1];
    }
    b->n++;
}
static void npc_book_build(NpcBook *b, u32 npc) {
    const int ri = rc_find(b->ref);
    if (ri < 0 || M.rc[ri].pending) return; /* its list is still on its way */
    OskQuestActorStats st;
    OskQuestSys *qs = osk_quest_app_sys();
    const int have = qs && osk_quest_actor_stats(qs, b->ref, npc, &st);
    const f32 level = M.rc[ri].level > 0.f ? M.rc[ri].level : have && st.level > 0 ? (f32)st.level : 1.f;
    static OskMagicSpell t; /* (big) */
    for (u32 i = 0; i < M.rc[ri].forms_n && b->n < OSK_ACTOR_SPELLS; i++) {
        const u32 f = lvsp_pick(M.rc[ri].forms[i], level, b->ref, 0);
        OskRecSpel row;
        u8 fl = 0;
        if (!f || !osk_rec_lookup_row(&M.data.spel, f, &row, sizeof row) || row.type != OSK_SPEL_SPELL || !osk_magic_load_spell(&M.data, f, &t)) continue;
        const int kind = npc_spell_kind(&t, &fl);
        if (kind >= 0) npc_book_add(b, &t, kind, fl, have ? &st : NULL);
    }
    if (b->staff && osk_magic_load_ench(&M.data, b->staff, &t)) {
        u8 fl = 0;
        if (npc_spell_kind(&t, &fl) == OSK_ASPELL_ATTACK) npc_book_add(b, &t, OSK_ASPELL_STAFF, fl & (u8)~OSK_ASPELL_F_LEFT, have ? &st : NULL);
    }
    b->ready = 1;
    if (b->n) OSK_LOGI("magic: %08x (level %.0f) fights with %u spells%s", (unsigned)b->ref, (double)level, (unsigned)b->n, b->staff ? " and a staff" : "");
    for (u32 i = 0; i < b->n && cast_trace(); i++)
        OSK_LOGI("magic:   %08x kind %u flags %x cost %.0f range %.0f skill %u", (unsigned)b->sp[i].form, b->sp[i].kind,
                 b->sp[i].flags, (double)b->sp[i].base_cost, (double)b->sp[i].range, b->sp[i].skill);
}
/* The enchantment of a staff it holds (WEAP animation type 8, EITM), 0 none. */
static u32 npc_staff(u32 ref, u32 npc) {
    u32 n = 0;
    const u32 *h = osk_actors_held(ref, npc, &n);
    for (u32 i = 0; h && i < n && M.weap.ok; i++) {
        OskRecWeap w;
        if (osk_items_kind(h[i * 4 + 3]) == OSK_ITEM_WEAPON && osk_rec_lookup_row(&M.weap, osk_item_base(h[i * 4 + 3]), &w, sizeof w) &&
            w.anim_type == 8 && w.enchantment)
            return w.enchantment;
    }
    return 0;
}
static NpcBook *npc_book_find(u32 ref) {
    for (u32 i = 0; i < NPC_BOOKS; i++)
        if (s_book[i].ref == ref) return &s_book[i];
    return NULL;
}
/* TESV.exe's combat inventory: a ranged weapon's (a spell's) max range is its projectile's range x
 * fCombatProjectileMaxRangeMult; the optimal range fCombatInventoryOptimalRangePercent of it, at most
 * fCombatMaximumOptimalRange (Min 1024 / Mid 1280 / Max 1536: the mid); the actor keeps within
 * fCombatOptimalRangeMaxBufferDistance beyond that (and the max range). */
#define CM_PROJ_MAX_RANGE_MULT 0.9f
#define CM_OPTIMAL_RANGE_PCT 0.75f
#define CM_MAX_OPTIMAL_RANGE 1280.f
#define CM_OPTIMAL_MAX_BUFFER 512.f
#define CM_OPTIMAL_MIN_BUFFER 256.f /* fCombatOptimalRangeMinBufferDistance */
f32 app_magic_npc_combat(u32 ref, u32 npc, const OskActorValues *av, f32 *near) {
    if (near) *near = 0.f;
    if (!M.ok || !ref) return 0.f;
    NpcBook *b = npc_book_find(ref);
    if (!b || !b->ready) { /* made at run time: its own NPC_ (the actor module knows the one it borrows a look from) */
        OskQuestSys *qs = osk_quest_app_sys();
        const u32 made = qs ? osk_quest_dynamic_base(qs, ref) : 0u;
        if (made) npc = made;
    }
    if (!b) {
        b = &s_book[0];
        for (u32 i = 1; i < NPC_BOOKS && b->ref; i++)
            if (!s_book[i].ref || (s32)(s_book[i].seen - b->seen) < 0) b = &s_book[i];
        memset(b, 0, sizeof *b);
        b->ref = ref, b->staff = npc_staff(ref, npc);
        b->styled = (u8)app_person_combat_style(ref, npc, &b->style);
    }
    b->seen = M.frame;
    if (!b->ready) {
        npc_resist_cache(ref, npc);
        npc_book_build(b, npc);
    }
    osk_actors_set_combat_spells(ref, b->sp, b->n);
    if (b->styled) osk_actors_set_combat_style(ref, &b->style);
    if (av) {
        const f32 hb = av->base[OSK_AV_HEALTH] > 0.f ? av->base[OSK_AV_HEALTH] : 1.f;
        osk_actors_set_combat_vitals(ref, av->cur[OSK_AV_HEALTH] / hb, av->cur[OSK_AV_MAGICKA], av->base[OSK_AV_MAGICKA], 0u);
    }
    u32 kinds = 0;
    for (u32 i = 0; i < s_npc_active_n; i++)
        if (s_npc_active[i].ref == ref) kinds = s_npc_active[i].kinds;
    osk_actors_set_magic_active(ref, kinds);
    /* where it stands off: a caster that likes its spells better than a weapon in hand (CSGD), with the magicka for the
     * spell it would cast (the strongest it can pay for, as the AI takes it) */
    OskActorHeard h;
    const int armed = osk_actors_heard(ref, &h) && h.armed && h.weapon;
    if (armed && !(b->styled && b->style.magic > 0.5f)) return 0.f;
    const f32 mp = av ? av->cur[OSK_AV_MAGICKA] : 0.f;
    for (u32 i = 0; i < b->n; i++) {
        const OskActorSpell *sp = &b->sp[i];
        if ((sp->kind != OSK_ASPELL_ATTACK && sp->kind != OSK_ASPELL_STAFF) ||
            (sp->kind == OSK_ASPELL_ATTACK && mp + 0.01f < osk_actors_npc_spell_cost(sp->base_cost, (f32)sp->skill)))
            continue;
        const f32 max_r = (sp->range > 0.f ? sp->range : 2048.f) * CM_PROJ_MAX_RANGE_MULT;
        const f32 opt = fminf(max_r * CM_OPTIMAL_RANGE_PCT, CM_MAX_OPTIMAL_RANGE);
        if (near) *near = opt > CM_OPTIMAL_MIN_BUFFER ? opt - CM_OPTIMAL_MIN_BUFFER : 0.f;
        return fminf(opt + CM_OPTIMAL_MAX_BUFFER, max_r);
    }
    return 0.f;
}
static int npc_cap(u32 ref) {
    for (u32 i = 0; i < M.fcap_n && M.fcap_ref; i++)
        if (M.fcap_ref[i] == ref) return (int)i;
    return -1;
}
/* Where an NPC's spell leaves: its magic node, else in front of its chest. */
static void npc_hand(u32 ref, int hand, f32 out[3]) {
    if (osk_actors_hand_pos(ref, hand, out)) return;
    const int k = npc_cap(ref);
    f32 h = 0.f;
    if (k >= 0) memcpy(out, M.fcaps[k].feet, 12), out[2] += M.fcaps[k].height * 0.7f;
    else if (osk_actors_position(ref, out, &h)) out[2] += 90.f, out[0] += sinf(h) * 30.f, out[1] += cosf(h) * 30.f;
}
/* Whom it casts at and where to aim: the chest of the player or of its foe (its capsule), else `at`. */
static void npc_aim_dir(u32 ref, const f32 from[3], const f32 at[3], f32 dir[3]) {
    const OskCombatant *c = osk_combatant_get(ref);
    f32 t[3] = {at ? at[0] : from[0], at ? at[1] : from[1], at ? at[2] + 90.f : from[2]};
    if (c && c->target == 1) memcpy(t, M.pfeet, 12), t[2] += M.peye_h * 0.8f;
    else if (c && (c->target == 2 || c->target == 3)) {
        const int k = npc_cap(c->target == 2 ? c->foe : c->watch);
        if (k >= 0) memcpy(t, M.fcaps[k].feet, 12), t[2] += M.fcaps[k].height * 0.6f;
    }
    f32 d[3] = {t[0] - from[0], t[1] - from[1], t[2] - from[2]};
    f32 l = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (l < 1.f) {
        f32 h = 0.f, p[3];
        osk_actors_position(ref, p, &h);
        d[0] = sinf(h), d[1] = cosf(h), d[2] = 0.f, l = 1.f;
    }
    for (int i = 0; i < 3; i++) dir[i] = d[i] / l;
}
static f32 npc_skill_of(u32 ref, u32 form) {
    const NpcBook *b = npc_book_find(ref);
    for (u32 i = 0; b && i < b->n; i++)
        if (b->sp[i].form == form) return (f32)b->sp[i].skill;
    return 15.f;
}
int app_magic_npc_cast(u32 ref, u32 ev, u32 form, const f32 at[3]) {
    if (!M.ok || !ref || !form || (ev != OSK_ACTOR_CEV_CAST && ev != OSK_ACTOR_CEV_HEAL && ev != OSK_ACTOR_CEV_STAFF)) return 0;
    const OskMagicSpell *s = npc_spell(form, ev == OSK_ACTOR_CEV_STAFF);
    OskActorCast ac;
    if (!s || !osk_actors_casting(ref, &ac)) {
        osk_actors_cast_stop(ref);
        return 0;
    }
    const int hand = ac.hand ? OSK_MAGIC_HAND_RIGHT : OSK_MAGIC_HAND_LEFT;
    f32 o[3], d[3];
    npc_hand(ref, hand, o);
    npc_aim_dir(ref, o, at, d);
    const int conc = s->cast_type == OSK_CAST_CONCENTRATION;
    if (!osk_magic_npc_cast(&M.m, s, ref, hand, npc_skill_of(ref, form), o, d, conc ? ac.left : 0.f)) {
        osk_actors_cast_stop(ref); /* too little magicka: the hand drops */
        return 0;
    }
    if (cast_trace())
        OSK_LOGI("magic: %08x casts %08x \"%s\" (%s hand)%s from %.0f %.0f %.0f along %.2f %.2f %.2f", (unsigned)ref, (unsigned)form, s->name,
                 hand ? "right" : "left", conc ? " held" : "", (double)o[0], (double)o[1], (double)o[2], (double)d[0], (double)d[1], (double)d[2]);
    if (conc) {
        u32 k = 0;
        while (k < OSK_MAGIC_MAX_NPC && s_held[k].ref && !(s_held[k].ref == ref && s_held[k].hand == hand)) k++;
        if (k < OSK_MAGIC_MAX_NPC) s_held[k].ref = ref, s_held[k].hand = (u8)hand;
    }
    return 1;
}
/* Every frame before the magic update: held NPC casts follow the hand and the target and end with the cast clip (or end
 * the clip when engine/magic ended them); loaded spells age; wards go up against what comes at an NPC. */
static void npc_magic_frame(f32 dt) {
    for (int i = 0; i < NPC_SPELL_CACHE; i++)
        if (s_nsp[i].form) s_nsp[i].idle += dt;
    for (u32 k = 0; k < OSK_MAGIC_MAX_NPC; k++) {
        if (!s_held[k].ref) continue;
        const u32 ref = s_held[k].ref;
        const int hand = s_held[k].hand;
        OskActorCast ac;
        const int on = osk_actors_casting(ref, &ac) && ac.phase == OSK_ACAST_HOLD && (ac.hand ? 1 : 0) == hand;
        const OskMagicNpcCast *c = osk_magic_npc_get(&M.m, ref, hand);
        if (!c || !on) {
            if (c) osk_magic_npc_stop(&M.m, ref, hand);
            else if (on) osk_actors_cast_stop(ref); /* out of magicka, or its ward broke */
            s_held[k].ref = 0;
            continue;
        }
        for (int i = 0; i < NPC_SPELL_CACHE; i++)
            if (&s_nsp[i].s == c->spell) s_nsp[i].idle = 0.f;
        f32 o[3], d[3];
        npc_hand(ref, hand, o);
        npc_aim_dir(ref, o, NULL, d);
        osk_magic_npc_aim(&M.m, ref, hand, o, d, ac.left);
    }
    /* what of its own magic is up on each NPC: a cloak or an armor spell is not cast again meanwhile */
    s_npc_active_n = 0;
    for (u32 i = 0; i < OSK_MAGIC_MAX_ACTIVE && M.m.active_n; i++) {
        const OskMagicActive *a = &M.m.active[i];
        if (a->remaining <= 0.f || !a->target || a->caster != a->target) continue;
        u32 bit = a->kind == OSK_MAGIC_ACT_CLOAK ? 1u << OSK_ASPELL_CLOAK
                  : a->kind == OSK_MAGIC_ACT_RECOVER && a->skyrim_av == 39 && !a->hostile ? 1u << OSK_ASPELL_ARMOR : 0u;
        if (!bit) continue;
        u32 j = 0;
        while (j < s_npc_active_n && s_npc_active[j].ref != a->target) j++;
        if (j == s_npc_active_n) {
            if (j >= OSK_MAGIC_MAX_TARGETS) continue;
            s_npc_active[s_npc_active_n].ref = a->target, s_npc_active[s_npc_active_n++].kinds = 0;
        }
        s_npc_active[j].kinds |= bit;
    }
    /* a spell coming at an NPC: the player readying a hostile one at it, a hostile projectile on its way to it, an NPC
     * casting at it (fCombatMagicWard*: the actor decides whether to raise a ward) */
    u32 cast_at[16], at_n = 0; /* whom NPCs cast offensive spells at now */
    for (u32 j = 0; j < M.fcap_n && M.fcaps && at_n < 16; j++) {
        const OskCombatant *o = osk_combatant_get(M.fcap_ref[j]);
        OskActorCast ac;
        if (o && o->target == 2 && o->foe && osk_actors_casting(o->ref_id, &ac) && ac.kind == OSK_ASPELL_ATTACK) cast_at[at_n++] = o->foe;
    }
    for (u32 i = 0; i < M.fcap_n && M.fcaps; i++) {
        const u32 ref = M.fcap_ref[i];
        const OskCombatCapsule *cp = &M.fcaps[i];
        const f32 ch[3] = {cp->feet[0], cp->feet[1], cp->feet[2] + cp->height * 0.6f};
        int threat = 0;
        for (int h = 0; h < OSK_MAGIC_HANDS && !threat; h++) {
            const OskMagicCaster *pc = &M.m.hand[h];
            if (!pc->spell || pc->state == OSK_MAGIC_ST_IDLE || !spell_hostile(pc->spell) || pc->spell->delivery == OSK_DELIVERY_SELF) continue;
            const f32 v[3] = {ch[0] - M.m.aim_origin[0], ch[1] - M.m.aim_origin[1], ch[2] - M.m.aim_origin[2]};
            const f32 l = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
            threat = l > 1.f && l < 4096.f && (v[0] * M.m.aim_dir[0] + v[1] * M.m.aim_dir[1] + v[2] * M.m.aim_dir[2]) > l * 0.94f;
        }
        for (u32 p = 0; p < OSK_MAGIC_MAX_PROJ && !threat; p++) {
            const OskMagicProjectile *pr = &M.m.proj[p];
            if (!pr->live || pr->caster == ref || !pr->spell || !spell_hostile(pr->spell)) continue;
            const f32 v[3] = {ch[0] - pr->pos[0], ch[1] - pr->pos[1], ch[2] - pr->pos[2]};
            const f32 l = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
            threat = l < 2048.f && (v[0] * pr->dir[0] + v[1] * pr->dir[1] + v[2] * pr->dir[2]) > l * 0.9f;
        }
        for (u32 j = 0; j < at_n && !threat; j++) threat = cast_at[j] == ref;
        if (threat) osk_actors_set_magic_threat(ref, 1);
    }
}

/* A staff in hand: its charge pays for its casts (osk_inv_weapon_charge_hand). Before the update the hand learns what the
 * staff has and what a cast takes: the enchantment's cost, less as the school's skill grows and by Fortify <School>, as a
 * weapon's (osk_ench_charge_drain); after it, what casting took comes off the staff. */
static void staff_charge_frame(int after) {
    for (int h = 0; h < OSK_MAGIC_HANDS; h++) {
        OskMagicCaster *c = &M.m.hand[h];
        if (!M.staff_ench[h] || c->spell != &M.staff_spell[h]) continue;
        const int ih = h == OSK_MAGIC_HAND_RIGHT ? 0 : 1; /* (the inventory's hands: 0 right, 1 left) */
        f32 cur = 0.f, mx = 0.f, cost = 0.f;
        if (after) {
            if (c->staff_spent > 0.f) osk_inv_weapon_charge_hand(M.staff_weap[h], ih, c->staff_spent, &cur, &mx, &cost);
            c->staff_spent = 0.f;
            continue;
        }
        if (!osk_inv_weapon_charge_hand(M.staff_weap[h], ih, 0.f, &cur, &mx, &cost)) cur = 0.f;
        const int si = M.staff_spell[h].skill - OSK_AVI_ALTERATION;
        const f32 skill = si >= 0 && si < 5 ? app_skill_value(M.staff_spell[h].skill) : 0.f;
        const f32 fort = si >= 0 && si < 5 ? M.school_cost_pct[si] * 0.01f : 0.f;
        c->staff_charge = cur;
        c->staff_cost = osk_ench_charge_drain(M.staff_spell[h].base_cost > 0.f ? M.staff_spell[h].base_cost : cost, skill, fort);
    }
}
int app_magic_set_staff(int hand, u32 weapon, u32 ench) {
    if (!M.ok || hand < 0 || hand >= OSK_MAGIC_HANDS) return 0;
    if (!weapon || !ench) weapon = ench = 0;
    if (weapon == M.staff_weap[hand] && ench == M.staff_ench[hand]) return ench != 0;
    if (ench && !osk_magic_load_ench(&M.data, ench, &M.staff_spell[hand])) {
        OSK_LOGW("magic: the staff %08x's enchantment %08x does not load", (unsigned)weapon, (unsigned)ench);
        weapon = ench = 0;
    }
    M.staff_weap[hand] = weapon, M.staff_ench[hand] = ench;
    if (M.equipped[hand] < 0) { /* (a spell in that hand comes first) */
        osk_magic_equip(&M.m, hand, ench ? &M.staff_spell[hand] : NULL);
        body_hands();
    }
    if (ench) OSK_LOGI("magic: %s hand holds the staff %08x: %s", hand ? "right" : "left", (unsigned)weapon, M.staff_spell[hand].name);
    return ench != 0;
}

void app_magic_pre_body(const AppMagicFrame *f) {
    if (!M.ok) return;
    OSK_ZONE_BEGIN("magic");
    M.frame_t0 = osk_time_us();
    M.frame++;
    M.col = (const OskCollisionWorld *)f->col;
    /* T-QUEST5: words unlocked by the quests (Game.UnlockWord) reach the voice slot */
    if ((M.frame % 30u) == 0 && M.cur_shout >= 0 && M.m.shout == &M.shouts[M.cur_shout] &&
        shout_words_of(M.cur_shout) != M.shout_words_n)
        shout_equip(0);
    /* targets: actor capsules (ids = refs); resistances cached on first sight */
    u32 n = f->cap_n < OSK_MAGIC_MAX_TARGETS ? f->cap_n : OSK_MAGIC_MAX_TARGETS;
    M.cap_n = n;
    M.target_dist = 1e9f;
    for (u32 i = 0; i < n; i++) {
        M.cap_ref[i] = f->cap_ref[i];
        M.cap_npc[i] = f->caps[i].id;
        npc_resist_cache(f->cap_ref[i], f->caps[i].id);
        OskCombatant *c = osk_combatant_get(f->cap_ref[i]);
        if (c && !(c->flags & OSK_CBT_F_DEAD)) {
            f32 dx = f->caps[i].feet[0] - f->feet[0], dy = f->caps[i].feet[1] - f->feet[1], d = sqrtf(dx * dx + dy * dy);
            if (d < M.target_dist) M.target_dist = d;
        }
    }
    osk_magic_set_targets(&M.m, f->caps, f->cap_ref, n);
    M.fcaps = f->caps, M.fcap_ref = f->cap_ref, M.fcap_n = n;
    memcpy(M.pfeet, f->feet, sizeof M.pfeet);
    M.peye_h = f->eye_height > 0.f ? f->eye_height : 120.f;
    { /* NPC spells reach the player too */
        const OskCombatCapsule pc = {{f->feet[0], f->feet[1], f->feet[2]}, 22.f, M.peye_h * (128.f / 120.f), 0x14u};
        osk_magic_set_player_capsule(&M.m, f->dead ? NULL : &pc);
    }
    M.unarmored = f->unarmored;
    M.absorb_chance = f->absorb_chance;
    memcpy(M.school_cost_pct, f->school_cost_pct, sizeof M.school_cost_pct);
    if ((f->dead || f->swimming) && (M.m.hand[0].state || M.m.hand[1].state)) osk_magic_cancel(&M.m);
    OskMagicFrameIn in;
    memset(&in, 0, sizeof in);
    in.dt = f->dt;
    if (M.freeze_t > 0.f) M.freeze_t -= f->dt, in.dt = 0.f;
    M.last_dt = in.dt;
    int ctl = f->controllable && !f->dead && !f->swimming;
    in.held[0] = (u8)(ctl && M.held[0]);
    in.held[1] = (u8)(ctl && M.held[1]);
    in.shout_held = (u8)(ctl && M.shout_held);
    in.ready = (u8)f->ready;
    for (int h = 0; h < OSK_MAGIC_HANDS; h++) {
        if (osk_body_hand_pos(h, in.hand[h])) continue;
        f32 side = h ? 18.f : -18.f; /* no rig: in front of the eye */
        for (int k = 0; k < 3; k++) in.hand[h][k] = f->eye[k] + f->fwd[k] * 40.f + f->right[k] * side;
        in.hand[h][2] -= 25.f;
    }
    memcpy(in.aim_origin, f->eye, sizeof in.aim_origin);
    memcpy(in.aim_dir, f->fwd, sizeof in.aim_dir);
    memcpy(in.caster_pos, f->feet, sizeof in.caster_pos);
    in.caster_heading = f->heading;
    in.caster_height = f->eye_height;
    for (int k = 0; k < 5; k++) in.skill[k] = app_skill_value(OSK_AVI_ALTERATION + k); /* T-SKILLS */
    in.caster_av = M.pav;
    for (int h = 0; h < OSK_MAGIC_HANDS; h++) art_check(M.m.hand[h].spell);
    if (M.m.shout) for (int k = 0; k < 3; k++) art_check(&M.m.shout->spells[k]);
    /* Tick Soul Trap & special timers */
    if (in.dt > 0.f) {
        if (M.notice_t > 0.f) M.notice_t = fmaxf(0.f, M.notice_t - in.dt);
        if (M.bound_remaining > 0.f) M.bound_remaining = fmaxf(0.f, M.bound_remaining - in.dt);
        if (M.detect_life_remaining > 0.f) M.detect_life_remaining = fmaxf(0.f, M.detect_life_remaining - in.dt);
        for (u32 i = 0; i < MAX_SOUL_TRAPPED; i++) {
            if (M.soul_trapped[i].remaining > 0.f) {
                M.soul_trapped[i].remaining -= in.dt;
                if (M.soul_trapped[i].remaining <= 0.f) M.soul_trapped[i].ref = 0, M.soul_trapped[i].remaining = 0.f;
            }
        }
    }
    /* Apply Fortify <School> enchantment cost reduction via osk_magic_set_school_cost (keep s->base_cost pure!). */
    osk_magic_set_school_cost(&M.m, M.school_cost_pct);
    in.in_combat = (u8)(M.in_combat != 0);
    in.interior = (u8)(f->interior != 0);
    in.shout_cooldown_mult = M.shout_cd_mult > 0.f ? M.shout_cd_mult : 1.f;
    in.restoration_mag_pct = M.rest_mag_pct;
    in.illusion_mag_pct = M.ill_mag_pct;
    npc_magic_frame(in.dt);
    staff_charge_frame(0);
    osk_magic_update(&M.m, &in);
    staff_charge_frame(1);
    body_hands();
    OSK_ZONE_END();
}

void app_magic_post_body(const AppMagicFrame *f, OskFrameView *view, OskDrawList *draws) {
    if (!M.ok) return;
    OSK_ZONE_BEGIN("magic");
    const f32 dt = M.last_dt;
    /* Re-anchor hand & dual origins to the freshly posed skeleton bones so FX track hands with zero 1-frame lag! */
    refresh_hand_origins(f);
    art_frame(&M.m, f->ready, f->feet, f->fwd, dt);
    if (M.m.hazard_n || MA.hazard_any) art_hazards(&M.m);
    { /* loose things: a shout's wave throws what its front passes, a bolt knocks what it strikes, a blast scatters */
        static f32 travel[OSK_MAGIC_MAX_PROJ];
        static u8 live[OSK_MAGIC_MAX_PROJ];
        for (u32 i = 0; i < OSK_MAGIC_MAX_PROJ; i++) {
            const OskMagicProjectile *p = &M.m.proj[i];
            if (p->live && !live[i]) travel[i] = 0.f;
            if ((p->live || live[i]) && p->spell) {
                const OskMagicSpell *s = p->spell;
                f32 push = 0.f; /* the stagger's knockback speed (magic.c: magnitude * impact force * 8) */
                for (u32 e = 0; e < s->effect_count; e++)
                    if (s->effects[e].archetype == OSK_MGEF_ARCH_STAGGER)
                        push = fmaxf(push, s->effects[e].magnitude * (s->proj.impact_force > 0.f ? s->proj.impact_force : 10.f) * 8.f);
                if (p->kind == 1 && push > 0.f) {
                    const f32 half = (s->proj.cone_spread > 0.f ? s->proj.cone_spread : 15.f) * 0.0174533f;
                    app_phys_wave(p->origin, p->dir, travel[i], p->travelled, half, push * 2.5f, push * 0.6f);
                } else if (p->kind == 0 && !p->live && live[i] && p->struck) {
                    const f32 sp = s->proj.speed > 0.f ? s->proj.speed : 1500.f;
                    int area = 0;
                    for (u32 e = 0; e < s->effect_count; e++) area |= s->effects[e].area > 0u;
                    if (M.on_blast && (area || s->art_expl)) M.on_blast(p->pos, area);
                    if (s->art_expl) app_phys_blast(p->pos, 192.f, NULL, 520.f + push, 220.f);
                    else {
                        const f32 v[3] = {p->dir[0] * sp * 0.15f, p->dir[1] * sp * 0.15f, p->dir[2] * sp * 0.15f};
                        app_phys_hit(p->pos, v, 28.f);
                    }
                }
                travel[i] = p->travelled;
            }
            live[i] = p->live;
        }
    }
    /* issue #4: the player's shout words (VoicePowers lines of their race's voice type), as in the original: a held shout
     * says its first word drawn out ("Fus...") as it passes the second word, the release says the rest */
    if (M.m.shout_hold <= 0.f) M.shout_long_said = 0;
    else if (!M.shout_long_said && M.m.shout_hold >= OSK_MAGIC_SHOUT_WORD2_S && M.m.shout && M.m.shout_cooldown <= 0.f &&
             M.m.shout->word_count >= 2 && M.m.words_known >= 2) {
        M.shout_long_said = 1;
        osk_dialogue_shout_say(0x14u /* the player */, M.m.shout->form_id, OSK_SHOUT_BEGIN_LONG);
    }
    if (M.m.shouts != M.shouts_seen) { /* T-QUEST6: a shout left the voice slot: its own effect (sprint, rend, sky) */
        M.shouts_seen = M.m.shouts;
        u32 lv = M.m.shout_level_last, reached[16], nr = 0;
        if (M.m.shout && lv >= 1 && lv <= 3) {
            static const int kTopic[3] = {OSK_SHOUT_BEGIN, OSK_SHOUT_RELEASE, OSK_SHOUT_RELEASE_LONG};
            osk_dialogue_shout_say(0x14u /* the player */, M.m.shout->form_id, kTopic[lv - 1]);
        }
        if (M.m.shout && M.on_shout && lv >= 1 && lv <= 3)
            nr = M.on_shout(M.m.shout->form_id, lv, M.m.shout->spells[lv - 1].form_id, f->fwd, reached, 16);
        const OskMagicSpell *sp = nr ? &M.m.shout->spells[lv - 1] : NULL;
        for (u32 r = 0; r < nr; r++)
            for (u32 e = 0; e < sp->effect_count; e++)
                effect_report(reached[r], sp->form_id, sp->effects[e].mgef); /* conditioned ones too: the quest checks them */
    }
    { /* T-HUD2: a hand fizzle (not enough magicka) flashes the magicka bar; a fizzle that no hand made is a shout
       * pressed while it recharges (osk_magic shout path) and flashes the shout meter */
        u32 hand_fz = 0;
        for (int h = 0; h < OSK_MAGIC_HANDS; h++) hand_fz += M.m.hand[h].fizzled;
        u32 d = M.m.st.fizzles - M.fizzles_seen;
        M.fizzles_seen = M.m.st.fizzles;
        if (hand_fz) M.ev_magicka = 1;
        if (d > hand_fz) M.ev_shout = 1;
    }
    { /* T-SKILLS: report school XP: at once for releases, about once a second while a concentration spell casts */
        int casting = M.m.hand[0].state == OSK_MAGIC_ST_CASTING || M.m.hand[1].state == OSK_MAGIC_ST_CASTING;
        M.skill_acc_t += dt;
        if (!casting || M.skill_acc_t >= 1.f) {
            for (int k = 0; k < 5; k++)
                if (M.skill_acc[k] > 0.f) app_skills_use(OSK_AVI_ALTERATION + k, M.skill_acc[k]), M.skill_acc[k] = 0.f;
            M.skill_acc_t = 0.f;
        }
    }
    osk_magic_fx_update(&M.m, dt);
    if (M.autoplay && !M.auto_showcase && M.freeze_t <= 0.f && M.freezes < 3) { /* automagic: hold the moment for the window captures */
        int mid = 0;
        for (u32 i = 0; i < OSK_MAGIC_MAX_PROJ; i++)
            mid |= M.m.proj[i].live && M.m.proj[i].kind == 0 && M.m.proj[i].travelled > 0.45f * M.target_dist && M.freezes == 0;
        if (M.freeze_pending && M.freeze_delay > 0.f) M.freeze_delay -= f->dt;
        if (mid || (M.freeze_pending && M.freeze_delay <= 0.f)) {
            M.freeze_pending = 0;
            M.freeze_t = 3.f;
            M.freezes++;
            OSK_LOGI("magic: automagic freeze 3 s (%s)", mid ? "projectile in flight" : "first contact");
        }
    }
    if (M.freeze_t > 0.f || M.freezes >= 3) M.freeze_pending = 0; /* contacts during a freeze do not queue another */
    osk_magic_fx_build_draws(view, draws);
    merge_lights(view, f->fade);
    M.frame_us = (u32)(osk_time_us() - M.frame_t0);
    if (M.frame_us > M.frame_us_max) M.frame_us_max = M.frame_us;
    const OskMagicFxStats *fx = osk_magic_fx_stats();
    if (M.m.hand[0].state || M.m.hand[1].state || M.m.st.live_projectiles || fx->sprites) {
        M.busy_frames++;
        M.busy_us += M.frame_us;
        if (fx->draws > M.peak_draws) M.peak_draws = fx->draws;
        if (fx->tris > M.peak_tris) M.peak_tris = fx->tris;
        if (fx->est_px > M.peak_px) M.peak_px = fx->est_px;
    }
    if ((M.frame % g_osk_stats_period) == 2) OSK_LOGI("%s", app_magic_status());
    OSK_ZONE_END();
}

void app_magic_frame(const AppMagicFrame *f, OskFrameView *view, OskDrawList *draws) {
    app_magic_pre_body(f);
    app_magic_post_body(f, view, draws);
}

const char *app_magic_status(void) {
    const OskMagicStats *st = &M.m.st;
    const OskMagicFxStats *fx = osk_magic_fx_stats();
    snprintf(M.status, sizeof M.status,
             "magic: L %s R %s st %u/%u shout cd %.1f | casts %u fizz %u proj %u hit %u wave %u | active %u live %u | "
             "dmg %.0f heal %.0f | frame %u us max %u, busy %u frames avg %.1f us | fx draws %u tris %u px %.0f (-%u), "
             "peak %u/%u/%.0f | lights %u (max %u) light %.0f s | snd %u (-%u)",
             M.equipped[0] >= 0 ? M.spells[M.equipped[0]].name : "-", M.equipped[1] >= 0 ? M.spells[M.equipped[1]].name : "-",
             M.m.hand[0].state, M.m.hand[1].state, (double)M.m.shout_cooldown, st->casts, st->fizzles, st->projectiles_fired,
             st->projectile_hits, st->wave_hits, st->active, st->live_projectiles, (double)st->damage_dealt,
             (double)st->healed, M.frame_us, M.frame_us_max, M.busy_frames,
             M.busy_frames ? (double)M.busy_us / (double)M.busy_frames : 0.0, fx->draws, fx->tris, (double)fx->est_px,
             fx->dropped_budget, M.peak_draws, M.peak_tris, (double)M.peak_px, M.lights, M.peak_lights, (double)osk_magic_light_remaining(&M.m, NULL), M.sounds_played,
             M.sounds_missing);
    return M.status;
}

/* ------------------------------------------------------------------ HUD */
static void hud_text(OskHudList *l, int x, int y, u32 rgba, const char *s) {
    if (l->text_count >= OSK_HUD_MAX_TEXTS) return;
    OskHudText *t = &l->texts[l->text_count++];
    t->x = (s16)x, t->y = (s16)y, t->rgba = rgba;
    snprintf(t->text, sizeof t->text, "%s", s);
}
static void hud_rect(OskHudList *l, int x, int y, int w, int h, u32 rgba) {
    if (l->rect_count >= OSK_HUD_MAX_RECTS) return;
    OskHudRect *r = &l->rects[l->rect_count++];
    r->x = (s16)x, r->y = (s16)y, r->w = (s16)w, r->h = (s16)h, r->rgba = rgba;
}

void app_magic_hud(OskHudList *l) {
    if (!M.ok || !l) return;
    char b[64];
    if (M.menu) {
        u32 n = menu_count();
        int x = 300, y = 120, w = 360, h = 56 + (int)n * 20 + 24;
        hud_rect(l, x - 12, y - 12, w + 24, h, 0xC0101010u);
        hud_text(l, x, y, 0xff40e0ffu, "MAGIC");
        y += 28;
        for (u32 i = 0; i < n; i++, y += 20) {
            int sel = (int)i == M.menu_sel;
            const char *mark = "";
            if (i < M.spell_n) {
                int l_in = M.equipped[0] == (int)i, r_in = M.equipped[1] == (int)i;
                mark = l_in && r_in ? " [L R]" : l_in ? " [L]" : r_in ? " [R]" : "";
                snprintf(b, sizeof b, "%s %s%s", sel ? ">" : " ", M.spells[i].name, mark);
            } else if (shout_menu_index(i - M.spell_n) >= 0) {
                int si = shout_menu_index(i - M.spell_n);
                snprintf(b, sizeof b, "%s %s (shout)%s", sel ? ">" : " ", M.shouts[si].name, M.m.shout == &M.shouts[si] ? " [V]" : "");
            } else {
                snprintf(b, sizeof b, "%s Sword and shield%s", sel ? ">" : " ", M.equipped[0] < 0 && M.equipped[1] < 0 ? " [L R]" : "");
            }
            hud_text(l, x, y, sel ? 0xff40ffffu : 0xffc0c0c0u, b);
        }
        hud_text(l, x, y + 8, 0xff909090u, "L/R: hand  X: right  O/SELECT: close");
        return;
    }
    /* T-HUD2: the baked HUD draws the shout meter itself (app_magic_hud_state); the original HUD has no spell name
     * line, so neither is drawn over it */
    if (osk_hud_art()) return;
    /* equipped spells above the magicka (left) / stamina (right) bars, shout cooldown under the compass */
    if (M.equipped[0] >= 0) hud_text(l, 24, 500, 0xffe0e0e0u, M.spells[M.equipped[0]].name);
    if (M.equipped[1] >= 0) {
        const char *nm = M.spells[M.equipped[1]].name;
        hud_text(l, OSK_HUD_W - 24 - (int)strlen(nm) * OSK_HUD_GLYPH_W, 500, 0xffe0e0e0u, nm);
    }
    f32 p = osk_magic_shout_progress(&M.m);
    if (p > 0.f) {
        int w = 120, x = OSK_HUD_W / 2 - w / 2, y = 512;
        hud_rect(l, x - 1, y - 1, w + 2, 6, 0xA0303030u);
        hud_rect(l, x, y, (int)((1.f - p) * (f32)w), 4, 0xE0D0D0FFu);
    }
}

void app_magic_hud_state(AppMagicHudState *out) {
    memset(out, 0, sizeof *out);
    if (!M.ok) return;
    out->has_shout = M.have_shout && M.m.shout;
    f32 p = osk_magic_shout_progress(&M.m); /* > 0 while recharging, 1 - p = recharged */
    out->shout = p > 0.f ? 1.f - p : 1.f;
    out->flash_magicka = M.ev_magicka;
    out->shout_flash = M.ev_shout;
    M.ev_magicka = M.ev_shout = 0;
}

/* ------------------------------------------------------------------ save */
void app_magic_save(OskSaveWriter *w) {
    if (!M.ok) return;
    u32 known[MAX_SPELLS];
    for (u32 i = 0; i < M.spell_n; i++) known[i] = M.spells[i].form_id;
    OskMagicSave s;
    osk_magic_save_fill(&M.m, known, M.spell_n, &s);
    osk_save_put(w, OSK_SAVE_CHUNK_MAGIC, OSK_MAGIC_SAVE_VERSION, &s, (u32)sizeof s);
    /* Additive 'ABLP' chunk: persists dynamically learned abilities & powers (100% compatible with older saves). */
    AppMagicAblpSave ab;
    memset(&ab, 0, sizeof ab);
    ab.version = APP_MAGIC_ABLP_VER;
    for (u32 i = 0; i < M.ability_n && ab.ability_count < SAVED_ABILITIES; i++) {
        int perk = 0;
        for (u32 j = 0; j < M.perk_ability_n; j++) perk |= M.perk_abilities[j] == M.abilities[i];
        if (!perk) ab.abilities[ab.ability_count++] = M.abilities[i];
    }
    ab.power_count = M.power_n < MAX_POWERS ? M.power_n : MAX_POWERS;
    if (ab.power_count) memcpy(ab.powers, M.powers, ab.power_count * sizeof(u32));
    osk_save_put(w, APP_MAGIC_CHUNK_ABLP, APP_MAGIC_ABLP_VER, &ab, (u32)sizeof ab);
}

void app_magic_load(const OskSaveImage *img) {
    if (!M.ok) return;
    osk_magic_cancel(&M.m);
    M.menu = 0;
    equip(0, -1);
    equip(1, -1);
    M.spell_n = 0;
    M.ability_n = M.power_n = 0;
    memset(M.affliction, 0, sizeof M.affliction); /* the next app_magic_sync_afflictions grants them again */
    M.race_ability_n = M.race_power_n = 0;
    M.race_spell = 0;
    memset(M.soul_trapped, 0, sizeof M.soul_trapped);
    M.bound_weapon = 0;
    M.bound_remaining = M.detect_life_remaining = 0.f;
    load_player_base_spells();
    app_magic_set_race(M.player_race ? M.player_race : RACE_NORD);
    /* Restore saved dynamic abilities & powers BEFORE restoring the voice slot so saved powers can re-equip cleanly. */
    {
        u32 asz = 0, aver = 0;
        const void *ap = osk_save_find(img, APP_MAGIC_CHUNK_ABLP, &asz, &aver);
        if (ap && aver == APP_MAGIC_ABLP_VER && asz >= sizeof(AppMagicAblpSave)) {
            AppMagicAblpSave ab;
            memcpy(&ab, ap, sizeof ab);
            const u32 an = ab.ability_count < SAVED_ABILITIES ? ab.ability_count : SAVED_ABILITIES;
            const u32 pn = ab.power_count < MAX_POWERS ? ab.power_count : MAX_POWERS;
            u32 restored[SAVED_ABILITIES], added_ab = 0;
            for (u32 i = 0; i < an; i++) {
                OskRecSpel sp;
                if (!ab.abilities[i] || !osk_rec_lookup_row(&M.data.spel, ab.abilities[i], &sp, sizeof sp)) continue;
                if (sp.type != OSK_SPEL_ABILITY && sp.type != OSK_SPEL_DISEASE && sp.type != OSK_SPEL_ADDICTION) continue;
                if (ability_add_raw(ab.abilities[i])) restored[added_ab++] = ab.abilities[i];
            }
            for (u32 i = 0; i < pn; i++) {
                OskRecSpel sp;
                if (!ab.powers[i] || !osk_rec_lookup_row(&M.data.spel, ab.powers[i], &sp, sizeof sp)) continue;
                if (sp.type != OSK_SPEL_POWER && sp.type != OSK_SPEL_LESSER_POWER) continue;
                power_add_raw(ab.powers[i]);
            }
            if (added_ab) {
                recompute_player_abilities();
                if (M.on_ability_changed)
                    for (u32 i = 0; i < added_ab; i++) M.on_ability_changed(restored[i], 1);
            }
            OSK_LOGI("magic: loaded ABLP (%u abilities, %u powers)", (unsigned)M.ability_n, (unsigned)M.power_n);
        }
    }
    u32 sz = 0;
    const void *p = osk_save_find(img, OSK_SAVE_CHUNK_MAGIC, &sz, NULL);
    OskMagicSave s;
    if (!p) { loadout_default(); return; }
    if (!osk_magic_save_parse(p, sz, &s)) {
        OSK_LOGW("magic: MAGC chunk invalid (ignored, starting loadout)");
        loadout_default();
        return;
    }
    for (u32 i = 0; i < s.known_count; i++) { /* learnt spells beyond the starter set */
        OskRecSpel sp;
        if (s.known[i] && osk_rec_lookup_row(&M.data.spel, s.known[i], &sp, sizeof sp) && sp.type == OSK_SPEL_SPELL)
            spell_index(s.known[i]);
    }
    for (int h = 0; h < OSK_MAGIC_HANDS; h++) equip(h, s.equipped[h] ? spell_index(s.equipped[h]) : -1);
    { /* T-QUEST5: the words come from the quest state (resynced); T-QUEST6: any of the app's shouts */
        int si = -1;
        for (int i = 0; i < MAX_SHOUTS; i++) if (M.shout_ok[i] && s.shout == M.shouts[i].form_id) si = i;
        u32 pw = 0;
        for (u32 i = 0; i < M.power_n; i++)
            if (s.shout && s.shout == M.powers[i]) pw = s.shout;
        voice_clear();
        if (si >= 0) shout_equip_i(si, 0); /* stays empty when the save was made with a shout nobody had taught */
        else if (pw) power_equip(pw);
    }
    int li = s.light_spell ? spell_index(s.light_spell) : -1;
    osk_magic_save_apply(&M.m, &s, li >= 0 ? &M.spells[li] : NULL);
    for (u32 i = 0; i < OSK_MAGIC_MAX_ACTIVE; i++) osk_magic_describe_active(&M.data, &M.m.active[i]);
    OSK_LOGI("magic: loaded MAGC (L %08x R %08x, shout %08x cd %.1f, light %.0f s, %u known)", (unsigned)s.equipped[0],
             (unsigned)s.equipped[1], (unsigned)s.shout, (double)s.shout_cooldown, (double)s.light_remaining, s.known_count);
}
