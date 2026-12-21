/* App glue for engine/chargen (T-CHARGEN): see app_chargen.h. */
#include "app/app_chargen.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <osk/hash.h>

#include "app/app.h"
#include "app/app_magic.h"
#include "app/app_skills.h"
#include "asset/pak.h"
#include "asset/stream.h"
#include "core/log.h"
#include "game/player_body.h"
#include "platform/file.h"
#include "quest/quest.h"

typedef struct WornAsyncReq {
    u32 gen;
    u8 slot, which; /* which: 0 = _0.nif, 1 = _1.nif */
    OskStreamId sid;
    u8 *buf;
} WornAsyncReq;

static struct {
    int ready;
    OskCgLook look;
    OskCgBuilt built;
    u32 rev;
    u32 worn_gen;
    int worn_dirty;
    struct {
        u64 path, key;
        OskResMesh res;
        u32 rev;
        u8 used, pending, want_m0, have_m1, have_m0;
        u8 *m1, *m0;
        u32 n1, n0;
        WornAsyncReq *req1, *req0;
    } worn[12]; /* worn meshes as this body wears them */
} C;

static void mount_opt(const char *root, const char *name) {
    char path[512];
    snprintf(path, sizeof path, "%s%s", root ? root : "", name);
    OskFile probe;
    if (osk_file_open(&probe, path) != OSK_OK) return; /* absent = no character creation */
    osk_file_close(&probe);
    if (osk_pak_mount(path)) OSK_LOGI("app: mounted %s", path);
}

void app_chargen_init(const char *data_root) {
    memset(&C, 0, sizeof C);
    mount_opt(data_root, "chargen.osk");
    mount_opt(data_root, "chargen_tex.osk");
    C.ready = osk_cg_init() == 0;
}

static void unalias(void) {
    for (u32 i = 0; i < C.built.count; i++) osk_body_alias_mesh(C.built.key[i], 0);
}

void app_chargen_shutdown(void) {
    u32 g = C.worn_gen + 1u;
    if (!g) g = 1u;
    unalias();
    app_chargen_worn_begin();
    app_chargen_worn_end();
    osk_cg_built_release(&C.built);
    osk_cg_shutdown();
    memset(&C, 0, sizeof C);
    C.worn_gen = g;
}

void osk_app_set_player_look(const OskCgLook *l) {
    if (!C.ready) return;
    if (l && osk_cg_look_valid(l) && C.built.count && memcmp(&C.look, l, sizeof C.look) == 0) {
        osk_quest_set_player_race(osk_quest_app_sys(), C.look.race, C.look.female);
        return;
    }
    OskCgBuilt old = C.built; /* keep the old meshes referenced until the body has switched (no flash of nothing) */
    memset(&C.built, 0, sizeof C.built);
    if (l && osk_cg_look_valid(l)) {
        C.look = *l;
        osk_cg_build(&C.look, &C.built);
        for (u32 i = 0; i < C.built.count; i++) osk_body_alias_mesh(C.built.key[i], C.built.src_key[i]);
    } else {
        memset(&C.look, 0, sizeof C.look);
    }
    C.rev++;
    osk_quest_set_player_race(osk_quest_app_sys(), C.look.race, C.look.female);
    app_skills_set_race(C.look.race); /* T-SKILLS: the race's skill boosts (0 = the default race) */
    app_magic_set_race(C.look.race);  /* racial resistances, powers, abilities, and starting spell */
    osk_app_refresh_body(); /* switches the body to the new keys (the old ones are released by the body) */
    for (u32 i = 0; i < old.count; i++) osk_body_alias_mesh(old.key[i], 0);
    osk_cg_built_release(&old);
}

const OskCgLook *osk_app_player_look(void) { return C.look.race ? &C.look : NULL; }
const OskCgBuilt *osk_app_player_look_meshes(void) { return &C.built; }
int osk_app_chargen_available(void) { return C.ready; }

u32 app_chargen_revision(void) { return C.rev; }

float app_chargen_height(void) {
    int r = C.look.race ? osk_cg_race_find(C.look.race) : -1;
    return r >= 0 ? osk_cg_race((u32)r)->sex[C.look.female].height : 1.f;
}

int app_chargen_body(u64 *meshes, u32 *count, u32 cap, u32 covered) {
    if (!C.look.race || !C.built.count) return 0;
    for (u32 i = 0; i < C.built.count && *count < cap; i++) {
        u32 slot = C.built.biped[i];
        if (slot && (covered & slot)) continue;
        meshes[(*count)++] = C.built.key[i];
    }
    return 1;
}

static void worn_slot_cancel(int i) {
    WornAsyncReq *r[2] = {C.worn[i].req1, C.worn[i].req0};
    C.worn[i].req1 = C.worn[i].req0 = NULL;
    for (int k = 0; k < 2; k++) {
        if (!r[k]) continue;
        r[k]->gen = 0; /* invalidate so late callback just frees */
        if (r[k]->sid && osk_stream_cancel(r[k]->sid) == 1) {
            free(r[k]->buf);
            free(r[k]);
        }
    }
    free(C.worn[i].m1); free(C.worn[i].m0);
    C.worn[i].m1 = C.worn[i].m0 = NULL;
    C.worn[i].n1 = C.worn[i].n0 = 0;
    C.worn[i].pending = C.worn[i].want_m0 = C.worn[i].have_m1 = C.worn[i].have_m0 = 0;
}

static void on_worn_stream(void *user, OskStreamId id, OskResult result, void *dst, u32 size) {
    (void)id;
    WornAsyncReq *req = (WornAsyncReq *)user;
    if (req->gen && req->gen == C.worn_gen && req->slot < 12) {
        const int i = (int)req->slot;
        if (req->which == 1) {
            C.worn[i].req1 = NULL;
            if (result == OSK_OK && dst && size) { C.worn[i].m1 = (u8 *)dst; C.worn[i].n1 = size; dst = NULL; }
            C.worn[i].have_m1 = 1;
        } else {
            C.worn[i].req0 = NULL;
            if (result == OSK_OK && dst && size) { C.worn[i].m0 = (u8 *)dst; C.worn[i].n0 = size; dst = NULL; }
            C.worn[i].have_m0 = 1;
        }
        if (C.worn[i].pending && C.worn[i].have_m1 && (!C.worn[i].want_m0 || C.worn[i].have_m0)) {
            u64 src = 0;
            u64 k = C.worn[i].m1 ? osk_cg_worn_from_mem(&C.look, C.worn[i].path, C.worn[i].m1, C.worn[i].n1,
                                                        C.worn[i].m0, C.worn[i].n0, &src, &C.worn[i].res)
                                 : 0;
            free(C.worn[i].m1); free(C.worn[i].m0);
            C.worn[i].m1 = C.worn[i].m0 = NULL;
            C.worn[i].n1 = C.worn[i].n0 = 0;
            C.worn[i].pending = 0;
            C.worn[i].key = k;
            if (k) {
                osk_body_alias_mesh(k, src);
                C.worn_dirty = 1;
            }
        }
    }
    free(dst);
    free(req);
}

static WornAsyncReq *worn_stream_key(int slot, u8 which, u64 key) {
    OskPak *pak = NULL;
    const OskPakEntry *e = osk_assets_find(key, &pak);
    if (!e || !e->size || (e->flags & OSK_PAK_F_LZ4)) return NULL;
    u8 *buf = (u8 *)malloc(e->size);
    WornAsyncReq *req = (WornAsyncReq *)malloc(sizeof *req);
    if (!buf || !req) { free(buf); free(req); return NULL; }
    req->gen = C.worn_gen;
    req->slot = (u8)slot;
    req->which = which;
    req->buf = buf;
    req->sid = osk_stream_request_entry(pak, e, 0, buf, e->size, 0x7ffffe20u, on_worn_stream, req);
    if (!req->sid) { free(buf); free(req); return NULL; }
    return req;
}

/* What the player wears, fitted to them (osk_cg_worn); `key` when nothing of it changes. begin .. end around the set. */
void app_chargen_worn_begin(void) {
    for (u32 i = 0; i < 12; i++) C.worn[i].used = 0;
}
u64 app_chargen_worn(const char *path, u64 key) {
    if (!C.look.race || !key) return key;
    int at = -1;
    for (int i = 0; i < 12; i++) {
        if (C.worn[i].path == key && C.worn[i].rev == C.rev) {
            C.worn[i].used = 1;
            return C.worn[i].key ? C.worn[i].key : key;
        }
        if (at < 0 && !C.worn[i].path) at = i;
    }
    if (at < 0) return key;
    if (!C.worn_gen) C.worn_gen = 1u;
    C.worn[at].path = key, C.worn[at].rev = C.rev, C.worn[at].used = 1, C.worn[at].res = 0, C.worn[at].key = 0;
    if (osk_stream_initialized()) {
        /* Stream _1.nif (+ optional _0.nif) asynchronously on the IO thread -> zero 50-100 ms armor equip hitches! */
        WornAsyncReq *r1 = worn_stream_key(at, 1, key);
        if (r1) {
            C.worn[at].req1 = r1;
            C.worn[at].pending = 1;
            C.worn[at].have_m1 = C.worn[at].have_m0 = C.worn[at].want_m0 = 0;
            char p0[256];
            snprintf(p0, sizeof p0, "%s", path);
            size_t len = strlen(p0);
            if (len > 6 && !strcmp(p0 + len - 6, "_1.nif") && (C.look.v[OSK_CG_S_WEIGHT] / 100.f) < 0.995f) {
                p0[len - 5] = '0';
                WornAsyncReq *r0 = worn_stream_key(at, 0, osk_path_key(p0));
                if (r0) { C.worn[at].req0 = r0; C.worn[at].want_m0 = 1; }
            }
            return key; /* draw base _1.nif immediately while weight-morph streams in (~2 frames) */
        }
    }
    u64 src = 0;
    C.worn[at].key = osk_cg_worn(&C.look, path, &src, &C.worn[at].res);
    if (C.worn[at].key) osk_body_alias_mesh(C.worn[at].key, src);
    return C.worn[at].key ? C.worn[at].key : key;
}
void app_chargen_worn_end(void) { /* the body has them by now */
    for (int i = 0; i < 12; i++) {
        if (C.worn[i].used || !C.worn[i].path) continue;
        worn_slot_cancel(i);
        if (C.worn[i].key) osk_body_alias_mesh(C.worn[i].key, 0);
        if (C.worn[i].res) osk_res_release(C.worn[i].res);
        memset(&C.worn[i], 0, sizeof C.worn[i]);
    }
    u8 rgb[4] = {0};
    if (C.look.race && osk_cg_skin_color(&C.look, rgb)) rgb[3] = 1;
    osk_body_set_skin(rgb);
}
int app_chargen_worn_pump(void) {
    if (!C.worn_dirty) return 0;
    C.worn_dirty = 0;
    return 1;
}

void app_chargen_save(OskSaveWriter *w) {
    if (C.look.race) osk_save_put(w, OSK_CG_SAVE_CHUNK, 1, &C.look, sizeof C.look);
}

void app_chargen_load(const OskSaveImage *img) {
    u32 sz = 0;
    const void *p = osk_save_find(img, OSK_CG_SAVE_CHUNK, &sz, NULL);
    OskCgLook l;
    memset(&l, 0, sizeof l);
    if (p && sz >= sizeof l) memcpy(&l, p, sizeof l);
    if (!l.race && !C.look.race) return;
    if (l.race && !osk_cg_look_valid(&l)) OSK_LOGW("chargen: saved look race %08x not available", (unsigned)l.race);
    l.name[OSK_CG_NAME_LEN - 1] = 0;
    osk_app_set_player_look(&l);
}

/* Race menu requests (Settings > Character, New Game, the quest hook Game.ShowRaceMenu on T-QUEST's branch): the
 * platform app polls and opens the menu; it reports the close back. */
static struct { int pending, new_game, open; } RQ;

void osk_app_request_race_menu(int new_game) {
    if (!C.ready) return;
    RQ.pending = 1;
    RQ.new_game = new_game;
}

int osk_app_race_menu_requested(void) { return RQ.pending; }

int osk_app_take_race_menu_request(int *new_game) {
    if (!RQ.pending) return 0;
    RQ.pending = 0;
    if (new_game) *new_game = RQ.new_game;
    RQ.open = 1;
    osk_app_refresh_body(); /* drops the helmet for the menu */
    return 1;
}

void osk_app_race_menu_closed(void) {
    RQ.open = 0;
    osk_quest_set_player_race(osk_quest_app_sys(), C.look.race, C.look.female);
    osk_app_refresh_body(); /* worn head gear back on */
    OSK_LOGI("chargen: race menu closed, look %s (race %08x, female %d)", C.look.race ? C.look.name : "(default)",
             (unsigned)C.look.race, (int)C.look.female);
}

int osk_app_race_menu_open(void) { return RQ.open; }

void app_chargen_set_creature_form(OskCgCreatureForm form) {
    if (osk_cg_get_creature_form() == form) return;
    osk_cg_set_creature_form(form);
    if (C.ready && C.look.race) {
        OskCgLook copy = C.look;
        OskCgBuilt old = C.built;
        memset(&C.built, 0, sizeof C.built);
        osk_cg_build(&copy, &C.built);
        for (u32 i = 0; i < C.built.count; i++) osk_body_alias_mesh(C.built.key[i], C.built.src_key[i]);
        C.rev++;
        osk_app_refresh_body();
        for (u32 i = 0; i < old.count; i++) osk_body_alias_mesh(old.key[i], 0);
        osk_cg_built_release(&old);
    }
}

void app_chargen_camera(f32 orbit_yaw, f32 orbit_pitch, f32 distance, f32 target_z,
                        const f32 player_pos[3], f32 player_yaw,
                        f32 out_eye[3], f32 *out_yaw, f32 *out_pitch) {
    if (!player_pos || !out_eye) return;
    const f32 dist = distance > 20.0f ? distance : 58.0f;
    const f32 ang = player_yaw + orbit_yaw;
    const f32 cp = cosf(orbit_pitch), sp = sinf(orbit_pitch);
    /* Front of character is along (sin(player_yaw), cos(player_yaw)); camera stands in front looking back. */
    out_eye[0] = player_pos[0] + sinf(ang) * dist * cp;
    out_eye[1] = player_pos[1] + cosf(ang) * dist * cp;
    out_eye[2] = player_pos[2] + target_z + sinf(orbit_pitch) * dist * 0.6f;
    if (out_yaw) *out_yaw = ang + 3.14159265f;
    if (out_pitch) *out_pitch = -orbit_pitch * 0.5f - (sp * 0.1f);
}
