#include "game_test.h"

/* NDC of a world point; returns clip w. */
static f32 project(const OskFrameView *v, f32 x, f32 y, f32 z, f32 ndc[3]) {
    f32 c[4];
    for (int i = 0; i < 4; i++)
        c[i] = v->view_proj[i * 4] * x + v->view_proj[i * 4 + 1] * y + v->view_proj[i * 4 + 2] * z +
               v->view_proj[i * 4 + 3];
    for (int i = 0; i < 3; i++) ndc[i] = c[i] / c[3];
    return c[3];
}

/* The view button: tap = first / third person, held + right stick = nearer / farther. */
static void view_frames(OskCamera *c, u32 *held, u32 buttons, f32 ry, int n) {
    OskInput in;
    memset(&in, 0, sizeof in);
    in.buttons = buttons;
    in.ry = ry;
    for (int i = 0; i < n; i++) {
        in.pressed = buttons & ~*held;
        *held = buttons;
        osk_camera_look(c, &in, 1.0f / 60);
    }
}
/* Third person as the original has it (TESV.exe FUN_00840330, 00840440, 0083f880, 0083fcf0). */
static void test_third_person(void) {
    OskGameSettings s;
    osk_game_settings_defaults(&s);
    const u32 V = 0x0080;
    s.btn_view = V;
    OskCollisionWorld *w = test_world();
    test_floor(w, -3000, -3000, 3000, 3000, 0);
    const f32 start[3] = { 0, 0, 0.5f };
    OskPlayer p;
    OskCamera c;
    OskInput in;
    osk_player_init(&p, &s, start, 0);
    osk_camera_init(&c, &s, 0);
    c.mode = OSK_CAMERA_THIRD;
    test_run(&p, NULL, 10, 1.0f / 60, w);
    /* he stands, nothing in his hands: the view goes all the way round, he stays as he is and his face is seen */
    memset(&in, 0, sizeof in);
    p.free_look = 1;
    while (c.yaw < 3.1f && c.yaw >= 0.f) {
        in.rx = 1.f;
        osk_camera_look(&c, &in, 1.0f / 60);
        p.view_yaw = c.yaw;
        test_run(&p, &in, 1, 1.0f / 60, w);
    }
    CHECK(p.heading == 0.f);
    for (int i = 0; i < 120; i++) osk_camera_update(&c, &p, w, 1.0f / 30);
    CHECK(c.pos[1] > s.third_dist_default - 5.f); /* before him, not behind */
    /* a step: he turns to where the view looks, and goes there */
    in.rx = 0.f, in.ly = s.stick_y_down_positive ? -1.f : 1.f;
    test_run(&p, &in, 30, 1.0f / 60, w);
    CHECK_NEAR(p.heading, c.yaw, 1e-5);
    CHECK(p.pos[1] < -10.f);
    /* he stops: the view is free again */
    in.ly = 0.f;
    test_run(&p, &in, 30, 1.0f / 60, w);
    const f32 at = p.heading;
    p.view_yaw = 0.5f;
    test_run(&p, &in, 5, 1.0f / 60, w);
    CHECK(p.heading == at);
    /* a weapon out: he turns with the view, which goes behind him and 100 units farther back */
    p.free_look = 0;
    test_run(&p, &in, 5, 1.0f / 60, w);
    CHECK(p.heading == 0.5f);
    osk_player_place(&p, start, 0);
    c.yaw = c.pitch = 0.f, c.combat = 1;
    osk_camera_update(&c, &p, w, 1.0f / 30);
    CHECK(c.over[0] > 25.f && c.over[0] < s.shoulder_x); /* (goes there, no jump) */
    for (int i = 0; i < 200; i++) osk_camera_update(&c, &p, w, 1.0f / 30);
    CHECK_NEAR(c.pos[0] - p.pos[0], s.combat_x, 0.5);
    CHECK_NEAR(c.pos[1] - p.pos[1], -s.third_dist_default - 100.f, 1);
    /* the view button held: round him even so, and back behind him when it is let go; that was no tap */
    u32 held = 0;
    in = (OskInput){.rx = 1.f, .buttons = V, .pressed = V};
    for (int i = 0; i < 45; i++, held = V) {
        in.pressed = V & ~held;
        osk_camera_look(&c, &in, 1.0f / 60);
    }
    f32 f[3];
    osk_camera_basis(&c, f, NULL, NULL);
    CHECK(c.yaw < 0.7f && c.orbit > 0.5f && f[0] > 0.5f);
    in = (OskInput){0};
    osk_camera_look(&c, &in, 1.0f / 60);
    CHECK(c.orbit == 0.f && c.mode == OSK_CAMERA_THIRD);
    /* down on him: farther away */
    c.combat = 0, c.yaw = 0.f, c.pitch = -1.5707963f * 0.9f, c.has_over = 0;
    osk_camera_update(&c, &p, NULL, 1.0f / 30);
    for (int i = 0; i < 200; i++) osk_camera_update(&c, &p, NULL, 1.0f / 30);
    CHECK_NEAR(c.distance, s.third_dist_default + 90.f, 1);
    free(w);
}

static void test_view_button(void) {
    OskGameSettings s;
    osk_game_settings_defaults(&s);
    s.stick_y_down_positive = 0; /* as the app: up is + */
    const u32 V = 0x0080, UP = 0x0010, RIGHT = 0x0020;
    s.btn_view = V;
    OskCamera c;
    u32 held = 0;
    osk_camera_init(&c, &s, 0);
    /* a tap each way */
    view_frames(&c, &held, V, 0, 4);
    CHECK(c.mode == OSK_CAMERA_THIRD);
    view_frames(&c, &held, 0, 0, 4);
    CHECK(c.mode == OSK_CAMERA_THIRD);
    view_frames(&c, &held, V, 0, 4);
    CHECK(c.mode == OSK_CAMERA_THIRD); /* (on letting go: it may become a zoom) */
    view_frames(&c, &held, 0, 0, 1);
    CHECK(c.mode == OSK_CAMERA_FIRST);
    /* a tap while looking up is still a tap, and the look goes on */
    c.mode = OSK_CAMERA_THIRD;
    c.zoom = s.third_dist_default;
    view_frames(&c, &held, V, 1, 6);
    view_frames(&c, &held, 0, 1, 1);
    CHECK(c.mode == OSK_CAMERA_FIRST && c.zoom == s.third_dist_default && c.pitch > 0.1f);
    /* held: up is nearer, down farther, within the limits; the view does not tilt; letting go stays in third person */
    c.mode = OSK_CAMERA_THIRD;
    view_frames(&c, &held, V, 0, 15);
    f32 pitch = c.pitch, z = c.zoom;
    view_frames(&c, &held, V, 1, 15);
    CHECK(c.zoom < z - 50 && c.zoom > s.third_dist_min);
    CHECK(c.pitch == pitch);
    f32 step = c.zoom;
    view_frames(&c, &held, V, 1, 1);
    CHECK(step - c.zoom > 0 && step - c.zoom < 10); /* smooth */
    view_frames(&c, &held, V, 1, 300);
    CHECK_NEAR(c.zoom, s.third_dist_min, 1e-3);
    view_frames(&c, &held, V, -1, 300);
    CHECK_NEAR(c.zoom, s.third_dist_max, 1e-3);
    view_frames(&c, &held, 0, 0, 5);
    CHECK(c.mode == OSK_CAMERA_THIRD);
    view_frames(&c, &held, 0, 1, 5);
    CHECK(c.pitch > pitch && c.zoom == s.third_dist_max); /* the stick looks again */
    /* from first person in one go: the press changes the view, holding on zooms */
    c.mode = OSK_CAMERA_FIRST;
    z = c.zoom;
    view_frames(&c, &held, V, 0, 15);
    view_frames(&c, &held, V, 1, 30);
    view_frames(&c, &held, 0, 0, 1);
    CHECK(c.mode == OSK_CAMERA_THIRD && c.zoom < z);
    /* a menu opens, or a script locks the view, with the button down: nothing happens when it comes up */
    view_frames(&c, &held, V, 0, 3);
    osk_camera_look(&c, NULL, 0);
    view_frames(&c, &held, 0, 0, 2);
    CHECK(c.mode == OSK_CAMERA_THIRD);
    view_frames(&c, &held, V, 0, 3);
    osk_camera_view_cancel(&c);
    view_frames(&c, &held, 0, 0, 2);
    CHECK(c.mode == OSK_CAMERA_THIRD);
    /* D-pad up is the Favorites menu's, right nobody's: neither zooms */
    z = c.zoom;
    view_frames(&c, &held, UP, 0, 30);
    view_frames(&c, &held, RIGHT, 0, 30);
    CHECK(c.zoom == z);
}

static f32 view_turn(const OskFrameView *a, const OskFrameView *b) { /* the most any axis differs */
    f32 m = 0;
    for (int i = 0; i < 12; i++)
        if (i % 4 != 3) m = fmaxf(m, fabsf(a->view[i] - b->view[i]));
    return m;
}
static f32 shake_peak(OskCamera *c, const OskFrameView *still, f32 seconds, f32 *max_step) {
    f32 m = 0;
    OskFrameView v, last = *still;
    for (f32 t = 0; t < seconds; t += 1.0f / 60) {
        osk_camera_shake_update(c, 1.0f / 60, NULL);
        osk_camera_frame_view(c, &v);
        m = fmaxf(m, view_turn(&v, still));
        if (max_step) *max_step = fmaxf(*max_step, view_turn(&v, &last));
        last = v;
    }
    return m;
}
static void test_shake(void) {
    OskGameSettings s;
    osk_game_settings_defaults(&s);
    OskCamera c;
    osk_camera_init(&c, &s, 0.7f);
    c.pitch = 0.2f;
    OskFrameView still, v;
    memset(&still, 0, sizeof still);
    osk_camera_frame_view(&c, &still);
    v = still;
    CHECK(shake_peak(&c, &still, 0.5f, NULL) == 0); /* nothing: not a hair */
    f32 jump = 0;
    osk_camera_shake_add(&c, 1, 1);
    const f32 full = shake_peak(&c, &still, 0.3f, &jump), late = shake_peak(&c, &still, 0.35f, NULL), end = shake_peak(&c, &still, 0.4f, NULL);
    CHECK(full > 0.01f && full < 0.04f); /* seen, under 2.5 degrees */
    CHECK(jump < 0.03f);
    CHECK(late < full && end < late * 0.5f); /* dies away */
    CHECK(shake_peak(&c, &still, 0.2f, NULL) == 0);
    CHECK(c.yaw == 0.7f && c.pitch == 0.2f && c.roll == 0); /* aim and heading never moved */
    /* a camera that sets its own angles every frame (the cart ride) shakes too */
    osk_camera_shake_add(&c, 1, 1);
    c.yaw = 0.7f, c.pitch = 0.2f;
    CHECK(shake_peak(&c, &still, 0.2f, NULL) > 0.005f);
    /* paused: it stands still where it is */
    osk_camera_frame_view(&c, &v);
    osk_camera_shake_update(&c, 0, NULL);
    OskFrameView w = v;
    osk_camera_frame_view(&c, &w);
    CHECK(view_turn(&v, &w) == 0);
    osk_camera_shake_stop(&c);
    CHECK(shake_peak(&c, &still, 0.1f, NULL) == 0);
    /* many at once are no stronger than the strongest; a small one does not end a big one */
    for (int i = 0; i < 20; i++) osk_camera_shake_add(&c, 1, 1);
    CHECK(shake_peak(&c, &still, 0.3f, NULL) < full * 1.05f);
    osk_camera_shake_stop(&c);
    osk_camera_shake_add(&c, 1, 2);
    for (int i = 0; i < 20; i++) osk_camera_shake_add(&c, 0.1f, 0.1f);
    CHECK(shake_peak(&c, &still, 0.3f, NULL) > full * 0.7f);
    osk_camera_shake_stop(&c);
    /* by distance */
    f32 peak[4];
    const f32 off[4] = {0, 1500, 2700, 3000};
    for (int i = 0; i < 4; i++) {
        const f32 at[3] = {c.pos[0] + off[i], c.pos[1], c.pos[2]};
        osk_camera_shake_at(&c, at, 3000, 0.8f, 0.5f);
        peak[i] = shake_peak(&c, &still, 0.5f, NULL);
        osk_camera_shake_stop(&c);
    }
    CHECK(peak[0] > peak[1] && peak[1] > peak[2] && peak[2] > 0 && peak[3] == 0);
    /* what a blow is worth */
    CHECK(osk_camera_hit_strength(0.02f, 0, 0, 0) == 0); /* a rat */
    CHECK(osk_camera_hit_strength(0, 0, 0, 1) == 0);
    const f32 hit = osk_camera_hit_strength(0.15f, 0, 0, 0), power = osk_camera_hit_strength(0.15f, 1, 0, 0);
    CHECK(hit > 0 && power > hit);
    CHECK(osk_camera_hit_strength(0.3f, 1, 0, 0) > power);
    CHECK(osk_camera_hit_strength(0.15f, 1, 0, 1) < power && osk_camera_hit_strength(0, 1, 0, 1) > 0); /* on the shield */
    CHECK(osk_camera_hit_strength(5, 1, 1, 0) <= 0.8f);
    /* a concussion's sway comes in on top, and the sum has a limit */
    const f32 sway[3] = {0.03f, 0, 0}, huge[3] = {9, 9, 9};
    osk_camera_shake_update(&c, 1.0f / 60, sway);
    osk_camera_frame_view(&c, &v);
    CHECK_NEAR(view_turn(&v, &still), 0.03f, 0.005f);
    osk_camera_shake_update(&c, 1.0f / 60, huge);
    CHECK(c.shake.pitch <= 0.1f && c.shake.yaw <= 0.1f && c.shake.roll <= 0.1f);
    /* the free camera does not shake */
    c.mode = OSK_CAMERA_FREE;
    osk_camera_frame_view(&c, &v);
    CHECK(view_turn(&v, &still) == 0);
}

/* The first-person clips' head: the view turns with it, the aim does not; third person knows nothing of it. */
static void test_head(void) {
    OskGameSettings s;
    osk_game_settings_defaults(&s);
    for (int i = 0; i < 3; i++) {
        OskCamera c;
        osk_camera_init(&c, &s, 0.7f);
        c.mode = OSK_CAMERA_FIRST, c.pitch = i == 1 ? 0.6f : i == 2 ? -0.9f : 0.f;
        c.pos[0] = 10.f, c.pos[1] = 20.f, c.pos[2] = 130.f;
        f32 f[3], r[3], u[3], aim[3];
        osk_camera_basis(&c, f, r, u);
        /* 0.3 to the left, then 0.2 on its side, as a two-handed blow has it */
        const f32 a = 0.3f, b = 0.2f, ca = cosf(a), sa = sinf(a), cb = cosf(b), sb = sinf(b);
        const f32 rot[9] = {ca * cb, -sa, ca * sb, sa * cb, ca, sa * sb, -sb, 0.f, cb}, off[3] = {1.f, 5.f, -2.f};
        osk_camera_set_head(&c, rot, off);
        OskFrameView v;
        memset(&v, 0, sizeof v);
        osk_camera_frame_view(&c, &v);
        for (int k = 0; k < 3; k++) {
            CHECK_NEAR(v.view[k], r[k] * rot[0] + f[k] * rot[3] + u[k] * rot[6], 1e-4);
            CHECK_NEAR(v.view[4 + k], r[k] * rot[2] + f[k] * rot[5] + u[k] * rot[8], 1e-4);
            CHECK_NEAR(-v.view[8 + k], r[k] * rot[1] + f[k] * rot[4] + u[k] * rot[7], 1e-4);
            CHECK_NEAR(v.cam_pos[k], c.pos[k] + r[k] * off[0] + f[k] * off[1] + u[k] * off[2], 1e-3);
        }
        osk_camera_basis(&c, aim, NULL, NULL);
        for (int k = 0; k < 3; k++) CHECK(aim[k] == f[k]);
        osk_camera_set_head(&c, NULL, NULL);
        osk_camera_frame_view(&c, &v);
        for (int k = 0; k < 3; k++) CHECK_NEAR(-v.view[8 + k], f[k], 1e-6);
        c.mode = OSK_CAMERA_THIRD;
        osk_camera_set_head(&c, rot, off);
        CHECK(c.head_look[1] == 0.f && c.head_pos[1] == 0.f);
    }
}

/* On a hillside the eyes stay where they are above the feet, up and down (the original: 118 to 124 units at 200 units a second);
 * a stair's edge does not throw them up in one frame. */
static void test_hillside(void) {
    static OskGameSettings s;
    osk_game_settings_defaults(&s);
    const f32 dt = 1.f / 60, t = tanf(44.f * 3.14159265f / 180.f);
    for (int k = 0; k < 3; k++) { /* up, down, a stair */
        OskCollisionWorld *w = test_world();
        const f32 a[3] = {-3000, -1000, -1000 * t}, b[3] = {3000, -1000, -1000 * t}, c[3] = {3000, 1000, 1000 * t}, d[3] = {-3000, 1000, 1000 * t};
        if (k < 2) test_quad(w, a, b, c, d, 1);
        else test_floor(w, -1000, -1000, 1000, 100, 0), test_floor(w, -1000, 100, 1000, 1000, 20), test_wall_y(w, 100, -1000, 1000, 0, 20);
        OskPlayer p;
        const f32 at[3] = {0, 0, k < 2 ? 12.f : 0.f};
        osk_player_init(&p, &s, at, k == 1 ? 3.14159265f : 0.f);
        OskCamera cam;
        osk_camera_init(&cam, &s, p.view_yaw);
        cam.mode = OSK_CAMERA_FIRST;
        const OskInput in = test_forward(1);
        f32 was = 0, most = 0, leap = 0;
        for (int i = 0; i < 80; i++) {
            osk_player_update(&p, &in, dt, w);
            osk_camera_update(&cam, &p, w, dt);
            f32 feet[3];
            osk_player_render_pos(&p, feet);
            if (i > 20) most = fmaxf(most, fabsf(cam.pos[2] - feet[2] - osk_player_eye_height(&p))), leap = fmaxf(leap, fabsf(cam.pos[2] - was));
            was = cam.pos[2];
        }
        CHECK(p.grounded && fabsf(p.pos[1]) > 200.f);
        if (k < 2) CHECK(most < 4.f);
        else CHECK(p.pos[2] > 19.f && leap > 1.f && leap < 8.f);
    }
}

int main(void) {
    test_hillside();
    test_view_button();
    test_third_person();
    test_head();
    test_shake();
    OskGameSettings s;
    osk_game_settings_defaults(&s);
    OskCamera c;
    osk_camera_init(&c, &s, 0);
    c.pos[0] = 100;
    c.pos[1] = 200;
    c.pos[2] = 300;
    OskFrameView v;
    memset(&v, 0, sizeof(v));
    v.fog_near = 123;
    osk_camera_frame_view(&c, &v);
    CHECK(v.fog_near == 123); /* lighting/fog untouched */

    f32 n[3];
    CHECK_NEAR(project(&v, 100, 1200, 300, n), 1000, 0.01); /* clip w = view distance */
    CHECK_NEAR(n[0], 0, 1e-5);
    CHECK_NEAR(n[1], 0, 1e-5);
    project(&v, 100, 200 + s.z_near, 300, n);
    CHECK_NEAR(n[2], -1, 1e-4);
    project(&v, 100, 200 + s.z_far, 300, n);
    CHECK_NEAR(n[2], 1, 1e-4);

    /* frustum edges: 65 degrees horizontal at 4:3, widened to 960x544 */
    f32 ty = tanf(65.0f * 3.14159265f / 360.0f) * 0.75f, tx = ty * 960.0f / 544.0f;
    project(&v, 100 + 1000 * tx, 1200, 300, n);
    CHECK_NEAR(n[0], 1, 1e-4);
    project(&v, 100, 1200, 300 + 1000 * ty, n);
    CHECK_NEAR(n[1], 1, 1e-4);
    CHECK_NEAR(v.fov_y, 2 * atan(ty), 1e-5);

    /* yaw +90: +X is ahead, -Y is to the right; pitch up raises the view */
    c.yaw = 1.57079633f;
    osk_camera_frame_view(&c, &v);
    project(&v, 600, 200, 300, n);
    CHECK_NEAR(n[0], 0, 1e-5);
    project(&v, 600, 150, 300, n);
    CHECK(n[0] > 0);
    c.pitch = 0.5f;
    osk_camera_frame_view(&c, &v);
    CHECK_NEAR(project(&v, 100 + 500 * cosf(0.5f), 200, 300 + 500 * sinf(0.5f), n), 500, 0.01);
    CHECK_NEAR(n[1], 0, 1e-4);

    c.depth_zero_to_one = 1;
    c.pitch = 0;
    c.yaw = 0;
    osk_camera_frame_view(&c, &v);
    project(&v, 100, 200 + s.z_near, 300, n);
    CHECK_NEAR(n[2], 0, 1e-4);

    /* first person sits at the eye; third person behind and over the right shoulder */
    OskCollisionWorld *w = test_world();
    test_floor(w, -3000, -3000, 3000, 3000, 0);
    const f32 start[3] = { 0, 0, 0.5f };
    OskPlayer p;
    osk_player_init(&p, &s, start, 0);
    test_run(&p, NULL, 10, 1.0f / 60, w);
    osk_camera_init(&c, &s, 0);
    osk_camera_update(&c, &p, w, 1.0f / 30);
    CHECK_NEAR(c.pos[2], p.pos[2] + s.eye_height, 0.1);

    c.mode = OSK_CAMERA_THIRD;
    for (int i = 0; i < 120; i++) osk_camera_update(&c, &p, w, 1.0f / 30);
    CHECK_NEAR(c.pos[0], s.shoulder_x, 0.1);
    CHECK_NEAR(c.pos[1], -s.third_dist_default, 0.1);
    CHECK_NEAR(c.pos[2], p.pos[2] + s.eye_height + s.shoulder_z, 0.1);

    /* a wall behind pulls the camera in immediately; it eases back out */
    u32 wall = test_wall_y(w, -100, -500, 500, 0, 500);
    osk_camera_update(&c, &p, w, 1.0f / 30);
    CHECK(c.pos[1] > -100 + s.camera_radius - 1 && c.pos[1] < -70);
    osk_collision_remove_instance(w, wall);
    osk_camera_update(&c, &p, w, 1.0f / 30);
    CHECK(c.pos[1] > -120);
    for (int i = 0; i < 150; i++) osk_camera_update(&c, &p, w, 1.0f / 30);
    CHECK_NEAR(c.pos[1], -s.third_dist_default, 1);

    /* right stick: up raises the pitch (SceCtrl: negative ry), inversion flips it, pitch clamps */
    OskInput in;
    memset(&in, 0, sizeof(in));
    in.ry = -1;
    in.rx = 1;
    osk_camera_init(&c, &s, 0);
    osk_camera_look(&c, &in, 0.1f);
    CHECK_NEAR(c.pitch, s.look_speed_y * 0.1f, 1e-4);
    CHECK_NEAR(c.yaw, s.look_speed_x * 0.1f, 1e-4);
    for (int i = 0; i < 100; i++) osk_camera_look(&c, &in, 0.1f);
    CHECK_NEAR(c.pitch, s.pitch_limit, 1e-5);
    CHECK(c.yaw >= -3.1416f && c.yaw <= 3.1416f);
    s.invert_y = 1;
    c.pitch = 0;
    osk_camera_look(&c, &in, 0.1f);
    CHECK(c.pitch < 0);
    s.invert_y = 0;
    in.rx = in.ry = 0.1f; /* inside the deadzone */
    f32 yaw = c.yaw, pitch = c.pitch;
    osk_camera_look(&c, &in, 0.1f);
    CHECK(c.yaw == yaw && c.pitch == pitch);

    /* free camera flies along the view direction */
    osk_camera_init(&c, &s, 0);
    c.mode = OSK_CAMERA_FREE;
    memset(&in, 0, sizeof(in));
    in.ly = -1;
    osk_camera_free_move(&c, &in, 0.5f);
    CHECK_NEAR(c.pos[1], s.free_speed * 0.5f, 0.1);
    osk_camera_update(&c, &p, w, 0.5f); /* does not snap back to the player */
    CHECK_NEAR(c.pos[1], s.free_speed * 0.5f, 0.1);

    /* activation ray reports the owner within reach only */
    osk_camera_init(&c, &s, 0);
    osk_camera_update(&c, &p, w, 1.0f / 30);
    OskRayHit hit;
    CHECK(!osk_camera_activate_ray(&c, &p, w, &hit));
    test_wall_y(w, 150, -50, 50, 0, 200);
    CHECK(osk_camera_activate_ray(&c, &p, w, &hit) && hit.owner == 200);
    CHECK_NEAR(hit.distance, 150, 0.1);

    /* 3rd-person activate ray must NOT originate inside a wall to the player's right */
    OskCollisionWorld *rw = test_world();
    test_floor(rw, -500, -500, 500, 500, 0);
    /* wall along x = 10 separating player (x=0) from right shoulder offset (x=30) */
    f32 wa[3] = { 10, -200, 0 }, wb[3] = { 10, 200, 0 }, wc[3] = { 10, 200, 300 }, wd[3] = { 10, -200, 300 };
    test_quad(rw, wa, wb, wc, wd, 55);
    /* target object behind the wall at x = 30, y = 100 */
    test_wall_y(rw, 100, 15, 50, 0, 200);
    osk_camera_init(&c, &s, 0);
    c.mode = OSK_CAMERA_THIRD;
    c.pos[0] = 30; c.pos[1] = -150; c.pos[2] = p.pos[2] + s.eye_height;
    /* with wall between camera/shoulder and player, start clamps to player's side (x < 10), so it does NOT hit target behind x=10 */
    CHECK(!osk_camera_activate_ray(&c, &p, rw, &hit) || hit.owner != 200);

    /* separate 1st-person FOV and Eagle Eye fov_mult */
    s.fov_1st_4_3 = 80.0f * 3.14159265f / 180.0f;
    osk_camera_init(&c, &s, 0);
    c.mode = OSK_CAMERA_FIRST;
    osk_camera_frame_view(&c, &v);
    f32 fov_1st = v.fov_y;
    c.mode = OSK_CAMERA_THIRD;
    osk_camera_frame_view(&c, &v);
    CHECK(fov_1st > v.fov_y + 0.1f);
    c.fov_mult = 0.55f;
    osk_camera_frame_view(&c, &v);
    CHECK(v.fov_y < fov_1st * 0.7f);
    s.fov_1st_4_3 = 0.f;

    /* idle vanity orbit camera activates after vanity_delay and cancels on input */
    s.vanity_delay = 2.0f;
    osk_camera_init(&c, &s, 0);
    c.mode = OSK_CAMERA_FIRST;
    osk_camera_vanity_tick(&c, NULL, 1.5f);
    CHECK(!c.vanity_active && c.mode == OSK_CAMERA_FIRST);
    osk_camera_vanity_tick(&c, NULL, 1.0f);
    CHECK(c.vanity_active && c.mode == OSK_CAMERA_THIRD && c.vanity_yaw > 0.f);
    OskInput wake;
    memset(&wake, 0, sizeof wake);
    wake.pressed = 0x4000;
    osk_camera_vanity_tick(&c, &wake, 0.016f);
    CHECK(!c.vanity_active && c.mode == OSK_CAMERA_FIRST && c.vanity_yaw == 0.f);

    /* vanity orbit must NEVER corrupt OSK_CAMERA_FREE (character creator camera) and vanity_reset clears it cleanly */
    osk_camera_vanity_tick(&c, NULL, 3.0f);
    CHECK(c.vanity_active && c.vanity_yaw > 0.f);
    c.mode = OSK_CAMERA_FREE;
    c.yaw = 0.f;
    c.pitch = 0.f;
    f32 free_fwd[3];
    osk_camera_basis(&c, free_fwd, NULL, NULL);
    CHECK_NEAR(free_fwd[0], 0.f, 1e-4);
    CHECK_NEAR(free_fwd[1], 1.f, 1e-4);
    c.mode = OSK_CAMERA_THIRD;
    osk_camera_vanity_reset(&c, 1);
    CHECK(!c.vanity_active && c.mode == OSK_CAMERA_FIRST && c.vanity_yaw == 0.f && c.idle_t == 0.f);

    /* Close-proximity 3rd-person actor fade (fActorFadeOutLimit = 30, sitting = 45) */
    {
        OskCollisionWorld *fw = test_world();
        test_floor(fw, -500, -500, 500, 500, 0);
        OskCamera fc;
        osk_camera_init(&fc, &s, 0);
        fc.mode = OSK_CAMERA_THIRD;
        for (int i = 0; i < 60; i++) osk_camera_update(&fc, &p, fw, 1.0f / 30);
        CHECK_NEAR(fc.actor_fade, 1.0f, 1e-4); /* open space: fully opaque */

        /* Wall at y = -58 pulls camera to ~43.5 u (between 30 and 60) -> partial standing fade */
        u32 wmid = test_wall_y(fw, -58, -500, 500, 0, 500);
        osk_camera_update(&fc, &p, fw, 1.0f / 30);
        CHECK(fc.actor_fade > 0.05f && fc.actor_fade < 0.95f);

        /* Sitting uses 45 u limit -> at ~43.5 u it fades completely to 0 */
        fc.sitting = 1;
        osk_camera_update(&fc, &p, fw, 1.0f / 30);
        CHECK_NEAR(fc.actor_fade, 0.0f, 1e-4);
        fc.sitting = 0;
        osk_collision_remove_instance(fw, wmid);

        /* Wall right behind player (y = -25) pulls camera <= 30 u -> standing fades to 0 */
        test_wall_y(fw, -25, -500, 500, 0, 500);
        osk_camera_update(&fc, &p, fw, 1.0f / 30);
        CHECK_NEAR(fc.actor_fade, 0.0f, 1e-4);

        /* First person & free camera always keep actor_fade == 1.0 */
        fc.mode = OSK_CAMERA_FIRST;
        osk_camera_update(&fc, &p, fw, 1.0f / 30);
        CHECK_NEAR(fc.actor_fade, 1.0f, 1e-4);
    }
    TEST_REPORT();
}
