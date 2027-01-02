/* See ui_model.h. */
#include "ui/ui_model.h"

#include <math.h>
#include <string.h>

#include "asset/pak.h"
#include "asset/resource.h"
#include "core/log.h"
#include "core/math.h"
#include "fx/particles.h"
#include "inventory/inventory.h"
#include "ui/ui.h"
#include "ui/ui_data.h"
#include "ui/ui_swf.h"

#include <osk/records_door.h>

/* Skyrim's own settings: fInventory3DItemPos?Wide, fInventory3DItemPosScaleWide, fMagic3DItemPos?Wide, fInventory3DBoundRadiusScale,
 * fInventory3DItemRotSpeed, and the one light of the item menus (position, colour, radius, dimmer). */
static const OskUiModelPlace k_item = {{-22, -500, 12}, 1.5f}, k_magic = {{22, -500, 6}, 1.75f};
#define BOUND_RADIUS 12.5f
#define TURN_SPEED 3.f
static const f32 k_light[3] = {100, -350, 100}, k_light_color[3] = {0.98f, 0.95f, 0.83f};
#define LIGHT_RADIUS 400.f
#define LIGHT_DIMMER 1.75f
/* Measured on Skyrim's pictures: the item camera's half height / distance, and the share of the settings' size an item has (arrows less). */
#define CAMERA_TAN (272.f / 3750.f)
#define SIZE 0.965f
#define SIZE_AMMO 0.72f

enum { SLOTS = 5, PARTS = 48, FACES = 8 };
#define PRIORITY OSK_RES_PRIORITY_MENU

static struct {
    struct { u64 key; OskResMesh res; u32 used; } slot[SLOTS]; /* the last few models */
    u32 clock;
    int alone; /* on black */
    const OskUiScene *scene;
    u32 form; /* shown; row is its INVM */
    OskRecInvm row;
    OskRecInvmFace face[FACES]; /* its submeshes that face the viewer */
    u32 faces;
    f32 turn[9], world[12], facing[FACES][12], time;
    OskFrameView view;
    OskDrawItem item[PARTS];
    OskDrawList list;
} M;

static void camera(OskFrameView *v, f32 half_tan) {
    const f32 n = 50, f = 2000, a = f / (n - f), b = n * f / (n - f), sy = 1.f / half_tan, sx = sy * (544.f / 960.f);
    memset(v, 0, sizeof *v);
    /* at the origin looking along -y, z up: right is -x */
    const f32 view[16] = {-1, 0, 0, 0, 0, 0, 1, 0, 0, 1, 0, 0, 0, 0, 0, 1};
    const f32 proj[16] = {sx, 0, 0, 0, 0, sy, 0, 0, 0, 0, a, b, 0, 0, -1, 0};
    const f32 vp[16] = {-sx, 0, 0, 0, 0, 0, sy, 0, 0, a, 0, b, 0, -1, 0, 0};
    memcpy(v->view, view, sizeof view);
    memcpy(v->proj, proj, sizeof proj);
    memcpy(v->view_proj, vp, sizeof vp);
    v->fov_y = 2.f * atanf(half_tan);
    v->z_near = n;
    v->z_far = f;
    v->interior = 1; /* no sky */
    v->time_of_day = 12;
}
void osk_ui_model_camera(OskFrameView *v) { camera(v, CAMERA_TAN); }

static void mul3(f32 o[9], const f32 a[9], const f32 b[9]) {
    f32 r[9];
    for (int i = 0; i < 9; i++) r[i] = a[i / 3 * 3] * b[i % 3] + a[i / 3 * 3 + 1] * b[i % 3 + 3] + a[i / 3 * 3 + 2] * b[i % 3 + 6];
    memcpy(o, r, sizeof r);
}
static void turn_about(f32 o[9], int axis, f32 a) {
    const f32 c = cosf(a), s = sinf(a);
    const int j = (axis + 1) % 3, k = (axis + 2) % 3;
    memset(o, 0, 9 * sizeof *o);
    o[axis * 4] = 1;
    o[j * 4] = o[k * 4] = c;
    o[j * 3 + k] = -s;
    o[k * 3 + j] = s;
}

void osk_ui_model_matrix(const OskRecInvm *m, const OskUiModelPlace *p, const f32 turn[9], f32 out[12]) {
    f32 r[9], t[9];
    turn_about(r, 0, (f32)m->rot[0] * -0.001f);
    turn_about(t, 1, (f32)m->rot[1] * -0.001f);
    mul3(r, r, t);
    turn_about(t, 2, (f32)m->rot[2] * -0.001f);
    mul3(r, r, t);
    mul3(r, turn, r);
    const f32 s = p->scale * (m->zoom > 0 ? m->zoom : 1) * BOUND_RADIUS / (m->sphere[3] > 0.01f ? m->sphere[3] : 1);
    for (int i = 0; i < 3; i++) {
        f32 *o = out + i * 4;
        for (int k = 0; k < 3; k++) o[k] = r[i * 3 + k] * s;
        o[3] = p->pos[i] - (o[0] * m->sphere[0] + o[1] * m->sphere[1] + o[2] * m->sphere[2]);
    }
}

/* A note lies flat in its file, as in the world, and nothing there says how the menus show it (no BSInvMarker): the viewer would see
 * its edge. It is put up instead, the written side to him; two thick books alike, with their back to the left. */
void osk_ui_model_sheet(OskRecInvm *m, const f32 mn[3], const f32 mx[3]) {
    const f32 x = mx[0] - mn[0], y = mx[1] - mn[1], z = mx[2] - mn[2], side = x < y ? x : y;
    if (m->marker || z * 2 > side) return; /* it is said, or it does not lie flat */
    m->rot[0] = 1570, m->rot[1] = 0, m->rot[2] = z * 8 > side ? 3141 : 0;
}

void osk_ui_model_face(const OskRecInvmFace *f, const f32 world[12], f32 out[12]) {
    f32 at[3], s = 0;
    for (int i = 0; i < 3; i++) at[i] = -(f->inv[i] * f->inv[3] + f->inv[4 + i] * f->inv[7] + f->inv[8 + i] * f->inv[11]), s += world[i * 4] * world[i * 4];
    s = sqrtf(s);
    for (int k = 0; k < 4; k++) out[k] = -s * f->inv[k], out[8 + k] = s * f->inv[4 + k], out[4 + k] = s * f->inv[8 + k];
    for (int i = 0; i < 3; i++) out[i * 4 + 3] += world[i * 4] * at[0] + world[i * 4 + 1] * at[1] + world[i * 4 + 2] * at[2] + world[i * 4 + 3];
}

/* The title's logo and fog, for a camera at the origin looking along -y: Skyrim's stands at (-50, 600, 80) and looks at
 * (-50, 0, 0), as its settings say; here the world is turned half around. Its field of view as in the loading screens; the
 * logo's distance is measured on its pictures. */
static OskUiScene s_title = {1, 0, 0.2f, {-1, 0, 0, 50, 0, -1, 0, -245, 0, 0, 1, 2.6f}, {-1, 0, 0, 50, 0, -0.9912f, 0.1322f, -605.3f, 0, 0.1322f, 0.9912f, 0}};
#define FOG_RUNS 10.f /* seconds it has been there when the title comes up */
#define FOG_ALPHA 0.35f
/* fUIPlayerSceneLight, and its second light from behind */
static const f32 k_scene_sun[3] = {-0.6155f, 0.6155f, 0.4924f}, k_scene_sun_color[3] = {0.96f * 1.6f, 0.96f * 1.6f, 0.82f * 1.6f};
static const f32 k_scene_back[8] = {160, -96, 160, 1024, 0.7f * 3, 0.81f * 3, 0.8f * 3, 1};

static void scene_light(OskFrameView *v, const f32 world[12]) {
    memcpy(v->sun_dir, k_scene_sun, sizeof k_scene_sun);
    memcpy(v->sun_color, k_scene_sun_color, sizeof k_scene_sun_color);
    memcpy(v->point_lights[0], k_scene_back, sizeof k_scene_back);
    for (int i = 0; i < 3; i++) v->point_lights[0][i] += world[i * 4 + 3]; /* it stands by the model */
    v->point_light_count = 1;
    for (int i = 0; i < 3; i++) v->grade[i][i] = 1;
    v->env_valid = 1;
    v->fog_power = 1;
}

/* The item light, as the one sun of a small scene, and the ambient light of the place the player is in. */
static void light(OskFrameView *v, const OskFrameView *game, const f32 at[3]) {
    f32 d[3], len = 0;
    for (int i = 0; i < 3; i++) d[i] = k_light[i] - at[i], len += d[i] * d[i];
    len = sqrtf(len);
    const f32 q = len / LIGHT_RADIUS, power = q < 1 ? (1 - q * q) * LIGHT_DIMMER : 0;
    for (int i = 0; i < 3; i++) {
        v->sun_dir[i] = d[i] / len;
        v->sun_color[i] = k_light_color[i] * power;
        v->ambient_color[i] = game->ambient_color[i];
        v->grade[i][i] = 1;
    }
    v->env_valid = game->env_valid;
    memcpy(v->ambient_matrix, game->ambient_matrix, sizeof v->ambient_matrix);
    v->fog_power = 1; /* fog_max 0: none */
}

static OskResMesh hold(u64 key) {
    u32 at = 0;
    for (u32 i = 0; i < SLOTS; i++) {
        if (M.slot[i].key == key) {
            M.slot[i].used = M.clock;
            return M.slot[i].res;
        }
        if (M.slot[i].used < M.slot[at].used) at = i;
    }
    if (!osk_assets_find(key, NULL)) return 0;
    if (M.slot[at].res) osk_res_release(M.slot[at].res);
    M.slot[at].used = M.clock;
    M.slot[at].res = osk_res_mesh_acquire(key, PRIORITY);
    M.slot[at].key = M.slot[at].res ? key : 0; /* refused (over budget): ask again next time, never cache a 0 */
    return M.slot[at].res;
}
static int holding(void) {
    for (u32 i = 0; i < SLOTS; i++)
        if (M.slot[i].res) return 1;
    return 0;
}
static void let_go(void) {
    for (u32 i = 0; i < SLOTS; i++)
        if (M.slot[i].res) osk_res_release(M.slot[i].res);
    memset(M.slot, 0, sizeof M.slot);
    M.form = 0;
}

static void push(OskGpuMesh g, const OskResSubmeshInfo *s) {
    if (M.list.count >= PARTS) return;
    OskDrawItem *it = &M.list.items[M.list.count++];
    const int blend = s->pass == OSK_PASS_TRANSLUCENT;
    memset(it, 0, sizeof *it);
    it->sort_key = (u64)(s->pass & 0xFu) << OSK_SORT_PASS_SHIFT;
    if (!blend) it->sort_key |= (u64)(s->shader & 0x3Fu) << OSK_SORT_SHADER_SHIFT | (u64)(s->material_sort & 0x3FFFFFFFu) << OSK_SORT_MATERIAL_SHIFT;
    it->mesh = g;
    it->submesh = s->submesh;
    it->pass = s->pass;
    it->world = M.world;
    for (u32 i = 0; i < M.faces; i++)
        if (M.face[i].submesh == s->submesh) it->world = M.facing[i];
}

static const OskResSubmeshInfo *drawable(OskResMesh res, OskGpuMesh *g, u32 *n) {
    static u32 asked, last; /* frames it was not there, for the log */
    const OskResSubmeshInfo *subs = NULL;
    osk_res_touch(res, PRIORITY);
    if ((*g = osk_res_mesh_draw_info(res, &subs, n, NULL))) return subs;
    asked = M.clock - last > 2u ? 1u : asked + 1u;
    last = M.clock;
    if (asked == 120u) {
        char says[640];
        osk_res_texture_says(0, says, sizeof says);
        OSK_LOGW("ui: a model of the menu does not come: state %d, draw state %u; %s", (int)osk_res_state(res), (unsigned)osk_res_draw_state(res), says);
    }
    return NULL;
}

static void scene(const OskUiScene *c, f32 dt) {
    const OskResMesh res = c->model ? hold(c->model) : 0;
    OskGpuMesh g;
    u32 n;
    const OskResSubmeshInfo *subs = res ? drawable(res, &g, &n) : NULL;
    M.form = 1;
    M.faces = 0;
    if (!c->shown) return;
    camera(&M.view, c->half_tan);
    M.view.time_seconds = M.time;
    scene_light(&M.view, c->world);
    memcpy(M.world, c->world, sizeof M.world);
    for (u32 k = 0; subs && k < n; k++) push(g, &subs[k]);
    if (subs || !c->model) osk_particles_menu_frame(osk_path_key("meshes/interface/intmenufogparticles.nif"), c->fog, FOG_RUNS, FOG_ALPHA, dt, &M.view, &M.list);
}
void osk_ui_model_scene(const OskUiScene *c) { M.scene = c; }
void osk_ui_model_shutdown(void) {
    let_go();
    M.scene = NULL;
    M.alone = 0;
}

/* ---- the lock being picked, played with its models' own clips (LKCL, doors.osk); looked at along +y, x to the right, z up. ---- */
#define LOCK_DIST 1300.f
#define HOLE_X 14.52f /* the middle of the keyhole's round part (4.7 to its rim) while the lock is at rest: it goes round with what turns */
#define HOLE_Z 7.6f
#define PICK_X 14.52f /* this of the pick, just before its end, is kept there, and the pick turns about it */
#define PICK_Z 8.86f
#define LOCK_FLOATS ((41 + 90) * 3 * 12 + (31 + 30 + 52) * (2 + 1) * 12)
typedef struct LockClip { const f32 *m; u32 frames, nodes; } LockClip;
static struct { int read; LockClip clip[OSK_LOCK_MODELS][OSK_LOCK_CLIPS]; f32 m[LOCK_FLOATS]; } LK;
static void lock_read(void) {
    const OskRecLookup *t = ui_tab("LKCL");
    if (LK.read || !t) return;
    LK.read = 1;
    u32 used = 0;
    for (u32 i = 0; i < OSK_LOCK_MODELS * OSK_LOCK_CLIPS; i++) {
        LockClip *c = &LK.clip[i / OSK_LOCK_CLIPS][i % OSK_LOCK_CLIPS];
        OskRecList l;
        u32 h[3]; /* seconds, frames, nodes */
        if (!ui_row("LKCL", OSK_LOCK_KEY(i / OSK_LOCK_CLIPS, i % OSK_LOCK_CLIPS), &l, sizeof l) || osk_rec_lookup_list(t, (OskRecList){l.first, 3}, 1, h, 3) != 3) continue;
        const u32 n = l.count - 3;
        if (!h[1] || !h[2] || h[2] > OSK_LOCK_NODES || n != h[1] * h[2] * 12 || used + n > LOCK_FLOATS) continue;
        if (osk_rec_lookup_list(t, (OskRecList){l.first + 3, n}, 1, (u32 *)(void *)&LK.m[used], n) != n) continue;
        *c = (LockClip){&LK.m[used], h[1], h[2]};
        used += n;
    }
}
static void mul34(f32 o[12], const f32 a[12], const f32 b[12]) {
    f32 r[12];
    for (int i = 0; i < 3; i++)
        for (int k = 0; k < 4; k++) r[i * 4 + k] = a[i * 4] * b[k] + a[i * 4 + 1] * b[4 + k] + a[i * 4 + 2] * b[8 + k] + (k == 3 ? a[i * 4 + 3] : 0);
    memcpy(o, r, sizeof r);
}
/* where node n of a clip is at `at` (0..1) of it */
static void lock_node(const LockClip *c, f32 at, u32 n, f32 m[12]) {
    static const f32 rest[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    memcpy(m, rest, sizeof rest);
    if (!c->frames || n >= c->nodes) return;
    const f32 x = (at < 0 ? 0 : at > 1 ? 1 : at) * (f32)(c->frames - 1);
    const u32 i = (u32)x, j = i + 1 < c->frames ? i + 1 : i;
    const f32 *p = c->m + (i * c->nodes + n) * 12, *q = c->m + (j * c->nodes + n) * 12, u = x - (f32)i;
    for (int e = 0; e < 12; e++) m[e] = p[e] + (q[e] - p[e]) * u;
}
static void lock_scene(const OskFrameView *game) {
    static f32 at[2][OSK_LOCK_NODES][12];
    OskUiLockPose p;
    osk_ui_lock_pose(&p);
    lock_read();
    camera(&M.view, CAMERA_TAN);
    M.view.time_seconds = M.time;
    static const f32 lit[3] = {0, -620, 0};
    light(&M.view, game, lit);
    const u32 pick = p.skeleton ? OSK_LOCKM_SKELETON : OSK_LOCKM_PICK;
    const LockClip *lock = &LK.clip[OSK_LOCKM_SHIV][p.lock_in < 1 ? OSK_LOCKC_INTRO : OSK_LOCKC_ROTATE];
    const int c = p.broken > 0 ? OSK_LOCKC_BREAK : p.pick_in < 1 ? OSK_LOCKC_INTRO : OSK_LOCKC_DAMAGE;
    static const f32 front[12] = {-1, 0, 0, 0, 0, -1, 0, -LOCK_DIST, 0, 0, 1, 3}; /* of the camera */
    f32 m[12], held[12];
    for (u32 n = 0; n < OSK_LOCK_NODES; n++) {
        lock_node(lock, p.lock_in < 1 ? p.lock_in : p.turn, n, m);
        if (!n) { /* the pick: turned about y, its end in the keyhole wherever that has gone with the lock */
            const f32 a = p.pick * 0.0174533f, s = sinf(a), k = cosf(a);
            const f32 x = m[0] * HOLE_X + m[2] * HOLE_Z + m[3], z = m[8] * HOLE_X + m[10] * HOLE_Z + m[11];
            const f32 turn[12] = {k, 0, s, x - k * PICK_X - s * PICK_Z, 0, 1, 0, 0, -s, 0, k, z + s * PICK_X - k * PICK_Z};
            mul34(held, front, turn);
        }
        mul34(at[0][n], front, m);
        lock_node(&LK.clip[pick][c], p.broken > 0 ? p.broken : p.pick_in < 1 ? p.pick_in : p.worn, n, m);
        mul34(at[1][n], held, m);
    }
    static const char *const model[OSK_LOCK_MODELS] = {"meshes/interface/lockpicking/lockpickshiv01.nif", "meshes/interface/lockpicking/lockpick01.nif",
                                                       "meshes/interface/lockpicking/lockpickskeletonkey01.nif"};
    for (u32 i = 0; i < 2; i++) {
        OskGpuMesh g;
        u32 n;
        const OskResMesh res = hold(osk_path_key(model[i ? pick : 0]));
        const OskResSubmeshInfo *subs = res ? drawable(res, &g, &n) : NULL;
        for (u32 j = 0; subs && j < n; j++) {
            const u32 was = M.list.count, node = i ? subs[j].submesh : subs[j].submesh / 2; /* the shapes as the files have them */
            push(g, &subs[j]);
            if (M.list.count > was) M.list.items[was].world = at[i][node < OSK_LOCK_NODES ? node : OSK_LOCK_NODES - 1];
        }
    }
}

/* ---- the book being read: it lies open, x to the right, y up the page, z to the reader, leaning back a little. Where and how
 * is fitted to Skyrim's pictures. ---- */
#define BOOK_DIST 276.6f
#define NOTE_DIST 229.f
#define BOOK_TAN (272.f / 5270.f)
#define BOOK_LEAN -0.4177f
#define BOOK_COMES 0.25f /* seconds */
static struct { OskUiBookPose pose; int shown; } K;
static void book_scene(const OskFrameView *game) {
    OskGpuMesh g;
    u32 n;
    osk_ui_book_pose(&K.pose);
    const OskResMesh res = K.pose.model ? hold(K.pose.model) : 0;
    const OskResSubmeshInfo *subs = res ? drawable(res, &g, &n) : NULL;
    K.shown = subs != NULL;
    const f32 left = K.pose.opened < BOOK_COMES ? 1 - K.pose.opened / BOOK_COMES : 0;
    const f32 c = cosf(BOOK_LEAN), s = sinf(BOOK_LEAN), x = K.pose.note ? 0 : 8.646f, up = (K.pose.note ? 1.13f : 1.5f) - 30 * left * left;
    const f32 turned = K.pose.note ? -1 : 1; /* a note lies the other way round */
    const f32 world[12] = {-turned, 0, 0, -x, 0, s * turned, c, K.pose.note ? -NOTE_DIST : -BOOK_DIST, 0, c * turned, -s, up};
    static const f32 at[3] = {0, -655, 0};
    camera(&M.view, BOOK_TAN);
    M.view.time_seconds = M.time;
    light(&M.view, game, at);
    memcpy(M.world, world, sizeof world);
    for (u32 k = 0; subs && k < n; k++) push(g, &subs[k]);
}
int osk_ui_book_shown(void) { return K.shown; }
void osk_ui_book_point(int right, f32 u, f32 v, f32 *x, f32 *y) {
    f32 p[3], w[3];
    const f32 top = K.pose.journal ? 12.15f : 10.88f, high = K.pose.journal ? 24.6f : 22.02f;
    p[1] = top - v * high;
    if (K.pose.note) p[0] = 8.41f - u * 16.82f, p[1] = -11.06f + v * 22.11f, p[2] = 0.3f;
    else if (right) p[0] = -8.95f + u * 16.67f, p[2] = 1.2f;
    else if (u < 0.893f) p[0] = -24.64f + u / 0.893f * 14.57f, p[2] = -0.48f + u / 0.893f * 2.98f;
    else p[0] = -10.07f + (u - 0.893f) / 0.107f * 1.02f, p[2] = 2.5f - (u - 0.893f) / 0.107f * 0.67f;
    for (int i = 0; i < 3; i++) w[i] = M.world[i * 4] * p[0] + M.world[i * 4 + 1] * p[1] + M.world[i * 4 + 2] * p[2] + M.world[i * 4 + 3];
    const f32 k = 272.f / BOOK_TAN / (w[1] < -1 ? -w[1] : 1);
    *x = 480.f - w[0] * k;
    *y = 272.f - w[2] * k;
}

void osk_ui_model_tick(const OskInput *in, const OskFrameView *game, f32 dt) {
    const OskUiScreen s = osk_ui_screen();
    const int magic = s == OSK_UI_MAGIC;
    const OskUiScene *c = s == OSK_UI_NONE ? M.scene : osk_ui_over_world() ? NULL : &s_title;
    M.list.items = M.item;
    M.list.count = 0;
    M.list.capacity = PARTS;
    M.alone = c && c->shown;
    if (s != OSK_UI_INVENTORY && s != OSK_UI_CONTAINER && s != OSK_UI_BARTER && s != OSK_UI_CRAFT && s != OSK_UI_LOCK && s != OSK_UI_BOOK && !magic && !c) {
        if (M.form || holding()) { /* any slot: slot 0 may be empty while older models are still held */
            let_go();
            osk_particles_menu_frame(0, NULL, 0, 1, 0, NULL, &M.list);
        }
        return;
    }
    M.clock++;
    M.time += dt;
    if (c) {
        if (c == &s_title) s_title.model = osk_path_key("meshes/interface/logo/logo.nif");
        scene(c, dt);
        return;
    }
    K.shown = 0;
    if (s == OSK_UI_LOCK || s == OSK_UI_BOOK) {
        M.form = 1;
        M.faces = 0;
        s == OSK_UI_LOCK ? lock_scene(game) : book_scene(game);
        return;
    }
    const u32 form = osk_ui_swf_item();
    if (form != M.form) {
        M.form = form;
        ui_row("INVM", osk_item_base(form), &M.row, sizeof M.row); /* (improved or enchanted by him: it looks as before) */
        M.faces = osk_rec_lookup_list(ui_tab("INVM"), M.row.face, sizeof M.face[0] / 4, &M.face[0].submesh, FACES);
        if (magic) memset(M.row.sphere, 0, sizeof M.row.sphere), M.row.sphere[3] = BOUND_RADIUS; /* a sign keeps its own size, about its origin */
        memset(M.turn, 0, sizeof M.turn);
        M.turn[0] = M.turn[4] = M.turn[8] = 1;
    }
    const OskResMesh res = form && M.row.model_key ? hold(M.row.model_key) : 0;
    if (!res || !osk_res_mesh_gpu(res)) osk_particles_menu_frame(0, NULL, 0, 1, 0, NULL, &M.list);
    if (!res) return;
    f32 t[9];
    if (in && in->rx != 0) turn_about(t, 2, in->rx * TURN_SPEED * dt), mul3(M.turn, t, M.turn);
    if (in && in->ry != 0) turn_about(t, 0, in->ry * -TURN_SPEED * dt), mul3(M.turn, t, M.turn);
    OskGpuMesh g;
    u32 n;
    const OskResSubmeshInfo *subs = drawable(res, &g, &n);
    if (!subs) return;
    OskUiModelPlace p = magic ? k_magic : k_item;
    OskItemInfo info;
    f32 mn[3], mx[3];
    if (!magic) p.scale *= SIZE;
    if (!magic && osk_items_get(form, &info)) {
        if (info.kind == OSK_ITEM_AMMO) p.scale *= SIZE_AMMO;
        if (info.kind == OSK_ITEM_BOOK && osk_res_mesh_bounds(res, mn, mx)) osk_ui_model_sheet(&M.row, mn, mx);
    }
    osk_ui_model_camera(&M.view);
    M.view.time_seconds = M.time;
    light(&M.view, game, p.pos);
    osk_ui_model_matrix(&M.row, &p, M.turn, M.world);
    for (u32 i = 0; i < M.faces; i++) osk_ui_model_face(&M.face[i], M.world, M.facing[i]);
    for (u32 k = 0; k < n; k++)
        if (subs[k].submesh >= 32 || !(M.row.hide >> subs[k].submesh & 1)) push(g, &subs[k]);
    osk_particles_menu_frame(M.row.model_key, M.world, 0, 1, dt, &M.view, &M.list);
}

int osk_ui_model_alone(void) { return M.alone && M.list.count > 0; }

int osk_ui_model_draws(const OskFrameView **view, OskDrawList **list) {
    *view = &M.view;
    *list = &M.list;
    return M.list.count > 0;
}
