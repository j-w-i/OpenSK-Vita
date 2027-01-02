#include "game_test.h"

#include "game/game_math.h"

#include <osk/anim_sets.h>

#define QV OSK_TERRAIN_QUAD_VERTS

/* Build an OskTerrainHeader payload for cell (gx,gy). q_height gives the quantised s16 height at
 * cell vertex (i,j). flip(i,j) selects the SE-NW diagonal for a quadrant-local quad. */
static s16 q_height(u32 i, u32 j) { return (s16)((i * 37 + j * 91 + i * j * 13) % 400); }
static int flip(u32 i, u32 j) { return ((i ^ j) & 1) != 0; }

static void *make_terrain(s16 gx, s16 gy, size_t *size) {
    size_t vsize = (size_t)QV * QV * 16, isize = 1536 * 2;
    size_t total = sizeof(OskTerrainHeader) + 4 * vsize + isize;
    u8 *p = (u8 *)calloc(1, total);
    OskTerrainHeader h;
    memset(&h, 0, sizeof(h));
    h.magic = OSK_TERRAIN_MAGIC;
    h.version = OSK_WORLD_VERSION;
    h.vertex_format = OSK_VF_TERRAIN;
    h.grid_x = gx;
    h.grid_y = gy;
    h.pos_scale[0] = h.pos_scale[1] = 1.0f;
    h.pos_scale[2] = 0.5f;
    h.pos_bias[0] = gx * 4096.0f + 2048.0f;
    h.pos_bias[1] = gy * 4096.0f + 2048.0f;
    h.pos_bias[2] = -100.0f;
    size_t off = sizeof(h);
    for (u32 q = 0; q < 4; q++) {
        h.quad[q].vertex_offset = (u32)off;
        for (u32 j = 0; j < QV; j++)
            for (u32 i = 0; i < QV; i++) {
                u32 ci = i + ((q & 1) ? 16 : 0), cj = j + ((q & 2) ? 16 : 0);
                s16 v[4] = { (s16)((int)ci * 128 - 2048), (s16)((int)cj * 128 - 2048), q_height(ci, cj), 0 };
                memcpy(p + off + (j * QV + i) * 16, v, sizeof(v));
            }
        off += vsize;
    }
    h.index_offset = (u32)off;
    h.index_count = 1536;
    u16 *idx = (u16 *)(void *)(p + off);
    u32 k = 0;
    for (u32 j = 0; j < 16; j++)
        for (u32 i = 0; i < 16; i++) {
            u16 sw = (u16)(j * QV + i), se = (u16)(sw + 1), nw = (u16)(sw + QV), ne = (u16)(nw + 1);
            u16 a[6] = { sw, se, ne, sw, ne, nw };
            u16 b[6] = { sw, se, nw, se, ne, nw };
            memcpy(&idx[k], flip(i, j) ? b : a, 12);
            k += 6;
        }
    memcpy(p, &h, sizeof(h));
    *size = total;
    return p;
}

/* The original's ground splits every square from south-west to north-east, whatever diagonal the drawn mesh (flip) has there. */
static f32 ref_height(s16 gx, s16 gy, f32 x, f32 y) {
    f32 lx = x - gx * 4096.0f, ly = y - gy * 4096.0f;
    u32 i = (u32)(lx / 128.0f), j = (u32)(ly / 128.0f);
    f32 fx = lx / 128.0f - (f32)i, fy = ly / 128.0f - (f32)j;
    f32 sw = q_height(i, j) * 0.5f - 100, se = q_height(i + 1, j) * 0.5f - 100;
    f32 nw = q_height(i, j + 1) * 0.5f - 100, ne = q_height(i + 1, j + 1) * 0.5f - 100;
    if (fx >= fy) return sw * (1 - fx) + se * (fx - fy) + ne * fy;
    return sw * (1 - fy) + nw * (fy - fx) + ne * fx;
}

static void test_terrain(void) {
    OskCollisionWorld *w = test_world();
    size_t size;
    void *payload = make_terrain(2, -3, &size);
    CHECK(osk_collision_add_terrain(w, payload, size) == OSK_OK);
    CHECK(osk_collision_add_terrain(w, payload, 100) == OSK_ERR_FORMAT);

    double worst = 0;
    int ray_miss = 0;
    double worst_ray = 0;
    for (u32 n = 0; n < 4000; n++) {
        f32 x = 2 * 4096.0f + (f32)((n * 1237) % 40950) / 10.0f;
        f32 y = -3 * 4096.0f + (f32)((n * 7919) % 40950) / 10.0f;
        f32 z, nrm[3];
        CHECK(osk_collision_terrain_height(w, x, y, &z, nrm));
        worst = fmax(worst, fabs((double)z - ref_height(2, -3, x, y)));
        CHECK(nrm[2] > 0 && fabsf(nrm[0] * nrm[0] + nrm[1] * nrm[1] + nrm[2] * nrm[2] - 1) < 1e-4f);
        f32 o[3] = { x, y, 1000 }, down[3] = { 0, 0, -1 };
        OskRayHit hit;
        if (!osk_collision_raycast(w, o, down, 3000, &hit) || !hit.terrain) ray_miss++;
        else worst_ray = fmax(worst_ray, fabs((double)hit.point[2] - z));
    }
    CHECK(worst < 0.01);
    CHECK(ray_miss == 0);
    CHECK(worst_ray < 0.05);

    /* a long diagonal ray walks the grid and hits the first surface */
    f32 o[3] = { 2 * 4096.0f + 100, -3 * 4096.0f + 100, 600 }, d[3] = { 1, 1, -0.25f };
    OskRayHit hit;
    CHECK(osk_collision_raycast(w, o, d, 6000, &hit) && hit.terrain);
    CHECK_NEAR(hit.point[2], ref_height(2, -3, hit.point[0], hit.point[1]), 0.1);
    for (f32 t = 0; t < hit.distance - 1; t += 5) {
        f32 inv = 1.0f / sqrtf(2.0625f);
        f32 x = o[0] + d[0] * inv * t, y = o[1] + d[1] * inv * t, z = o[2] + d[2] * inv * t;
        CHECK(z > ref_height(2, -3, x, y) - 0.5f);
    }
    /* the drawn land, split as the index buffer says */
    for (u32 n = 0; n < 4000; n++) {
        const f32 lx = (f32)((n * 1237) % 40950) / 10.0f, ly = (f32)((n * 7919) % 40950) / 10.0f, fx = fmodf(lx, 128) / 128, fy = fmodf(ly, 128) / 128;
        const u32 i = (u32)(lx / 128), j = (u32)(ly / 128);
        const f32 sw = q_height(i, j) * .5f, se = q_height(i + 1, j) * .5f, nw = q_height(i, j + 1) * .5f, ne = q_height(i + 1, j + 1) * .5f;
        const f32 other = fx + fy <= 1 ? sw * (1 - fx - fy) + se * fx + nw * fy : ne * (fx + fy - 1) + se * (1 - fy) + nw * (1 - fx);
        const f32 x = 2 * 4096.0f + lx, y = -3 * 4096.0f + ly, walked = ref_height(2, -3, x, y);
        CHECK_NEAR(walked + osk_collision_terrain_drawn(w, x, y), flip(i % 16, j % 16) ? other - 100 : walked, 0.05);
    }
    f32 outside;
    CHECK(!osk_collision_terrain_height(w, 0, 0, &outside, NULL));
    osk_collision_remove_cell(w, 2, -3);
    CHECK(!osk_collision_terrain_height(w, 2 * 4096.0f + 5, -3 * 4096.0f + 5, &outside, NULL));
}

static void test_shapes_and_instances(void) {
    OskCollisionWorld *w = test_world();
    /* a bumpy grid with many triangles exercises the BVH: raycasts must match the analytic height */
    enum { N = 40 };
    static f32 v[(N + 1) * (N + 1) * 3];
    static u16 idx[N * N * 6];
    for (int j = 0; j <= N; j++)
        for (int i = 0; i <= N; i++) {
            f32 *p = &v[(j * (N + 1) + i) * 3];
            p[0] = (f32)i * 10;
            p[1] = (f32)j * 10;
            p[2] = (f32)((i * 7 + j * 3) % 5);
        }
    u32 k = 0;
    for (int j = 0; j < N; j++)
        for (int i = 0; i < N; i++) {
            u16 a = (u16)(j * (N + 1) + i), b = (u16)(a + 1), c = (u16)(a + N + 2), d = (u16)(a + N + 1);
            u16 t[6] = { a, b, c, a, c, d };
            memcpy(&idx[k], t, 12);
            k += 6;
        }
    const OskColShape *s = test_shape(v, (N + 1) * (N + 1), idx, N * N * 2);
    CHECK(s != NULL);
    CHECK(s->node_count <= s->tri_count + 1);

    /* instance: rotate 90 degrees about Z, scale 2, translate */
    const f32 m[12] = { 0, -2, 0, 1000, 2, 0, 0, 500, 0, 0, 2, 50 };
    u32 id = osk_collision_add_instance(w, s, m, 5, 42);
    CHECK(id != 0);
    int misses = 0;
    for (int n = 0; n < 500; n++) {
        f32 lx = (f32)((n * 13) % 399) + 0.5f, ly = (f32)((n * 29) % 399) + 0.5f;
        f32 o[3] = { 1000 - 2 * ly, 500 + 2 * lx, 500 }, down[3] = { 0, 0, -1 };
        OskRayHit hit;
        if (!osk_collision_raycast(w, o, down, 1000, &hit) || hit.owner != 42 || hit.point[2] < 49 ||
            hit.point[2] > 59)
            misses++;
    }
    CHECK(misses == 0);

    f32 o[3] = { 600, 900, 500 }, down[3] = { 0, 0, -1 };
    OskRayHit hit;
    CHECK(osk_collision_raycast(w, o, down, 1000, &hit));
    /* an invisible box: no ray meets it, but who stands above it stands on it */
    osk_collision_set_unseen(w, id);
    CHECK(!osk_collision_raycast(w, o, down, 1000, &hit));
    CHECK(osk_collision_floor(w, o, 1000, &hit) && hit.owner == 42);
    CHECK(!osk_collision_floor(w, o, 300, &hit));
    CHECK(osk_collision_remove_group(w, 5) == 1);
    CHECK(!osk_collision_raycast(w, o, down, 1000, &hit));
    CHECK(!osk_collision_floor(w, o, 1000, &hit));

    /* broadphase links are all returned on removal */
    for (int round = 0; round < 50; round++) {
        for (int i = 0; i < 100; i++) CHECK(osk_collision_add_instance(w, s, m, 9, 1) != 0);
        CHECK(osk_collision_remove_group(w, 9) == 100);
    }
}

static void test_sweep(void) {
    OskCollisionWorld *w = test_world();
    test_wall_y(w, 100, -500, 500, -500, 500);
    OskCapsule cap = { 24, 128 };
    f32 feet[3] = { 0, 0, 0 }, motion[3] = { 0, 100000, 0 };
    OskSweepHit h;
    CHECK(osk_collision_sweep_capsule(w, &cap, feet, motion, 0.5f, &h));
    CHECK_NEAR(h.t * motion[1], 100 - 24.5, 0.2);
    CHECK_NEAR(h.normal[1], -1, 1e-3);
    CHECK(h.owner == 200);

    /* moving away from or parallel to a touched wall is free */
    f32 touching[3] = { 0, 75.5f, 0 }, away[3] = { 0, -10, 0 }, along[3] = { 50, 0, 0 };
    CHECK(!osk_collision_sweep_capsule(w, &cap, touching, away, 0.5f, &h));
    CHECK(!osk_collision_sweep_capsule(w, &cap, touching, along, 0.5f, &h));

    /* overlap is pushed out on the side of the capsule axis */
    f32 inside[3] = { 0, 90, 0 };
    CHECK(osk_collision_depenetrate(w, &cap, inside, 0.5f) > 0);
    CHECK_NEAR(inside[1], 100 - 24.5, 0.1);

    /* far from the origin the same sweep keeps its accuracy */
    OskCollisionWorld *far = test_world();
    test_wall_y(far, 200100, -200500, -199500, -500, 500);
    f32 f2[3] = { -200000, 200000, 0 };
    CHECK(osk_collision_sweep_capsule(far, &cap, f2, motion, 0.5f, &h));
    CHECK_NEAR(h.t * motion[1], 100 - 24.5, 0.3);
}

static void test_edge_guards(void) {
    /* 1. osk_collision_terrain_texture edge/boundary clamping & non-finite safety */
    OskCollisionWorld *w = test_world();
    size_t size;
    void *payload = make_terrain(0, 0, &size);
    CHECK(osk_collision_add_terrain(w, payload, size) == OSK_OK);
    (void)osk_collision_terrain_texture(w, 0.f, 0.f);
    (void)osk_collision_terrain_texture(w, 4095.999f, 4095.999f);
    (void)osk_collision_terrain_texture(w, -0.0001f, 4096.0f);
    CHECK(osk_collision_terrain_texture(w, NAN, 0.f) == 0);
    CHECK(osk_collision_terrain_texture(w, INFINITY, 0.f) == 0);

    /* 2. Degenerate zero-area triangle must never produce NaN in closest_on_tri / depenetrate */
    OskCollisionWorld *dw = test_world();
    f32 v[9] = { 0, 0, 0,  0, 0, 0,  0, 0, 0 }; /* zero-area degenerate triangle */
    u16 idx[3] = { 0, 1, 2 };
    const OskColShape *sh = test_shape(v, 3, idx, 1);
    CHECK(sh != NULL);
    f32 xf[12] = { 1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0 };
    CHECK(osk_collision_add_instance(dw, sh, xf, 1, 1) != 0);
    OskCapsule cap = { 24, 128 };
    f32 feet[3] = { 1, 1, 0 };
    (void)osk_collision_depenetrate(dw, &cap, feet, 0.5f);
    CHECK(isfinite(feet[0]) && isfinite(feet[1]) && isfinite(feet[2]));
}

/* osk_collision_move_slide with three contact planes: walking along a wall (A) on a floor (F) onto a ramp (S). The
 * floor / wall crease runs into the ramp and every single-plane slide into one of the others, but the wall / ramp
 * crease is free: the capsule goes on up the ramp along the wall (it used to stop dead on any third plane, e.g. at the
 * foot of a stair run against a wall). */
static void test_slide_three_planes(void) {
    /* floor and ramp both fall 0.215 per unit towards the wall (a road cambered into a retaining wall): z = 0.215 y on
     * the floor (x < 300), z = 0.215 y + 0.3226 (x - 300) on the ramp */
    OskCollisionWorld *w = test_world();
    {
        const f32 a[3] = { -2000, 0, 0 }, b[3] = { 300, 0, 0 }, c[3] = { 300, 1000, 215.f }, d[3] = { -2000, 1000, 215.f };
        test_quad(w, a, b, c, d, 100);
    }
    {
        const f32 a[3] = { 300, 0, 0 }, b[3] = { 1300, 0, 322.6f }, c[3] = { 1300, 1000, 537.6f }, d[3] = { 300, 1000, 215.f };
        test_quad(w, a, b, c, d, 300);
    }
    test_wall_y(w, 0, -2000, 2000, -10, 800); /* wall A: y = 0, the capsule on its +y side */
    const OskCapsule cap = { 20, 120 };
    f32 feet[3] = { 250, 21, 0.215f * 21 + 0.6f };
    const f32 motion[3] = { 300, -40, -3 };
    OskSlideResult r;
    osk_collision_move_slide(w, &cap, feet, motion, 0.5f, 0.7f, 0, &r);
    CHECK(r.hit_wall && r.hit_ground);
    CHECK(feet[0] > 330.f);          /* went on past the foot of the ramp */
    CHECK(feet[2] > 0.215f * feet[1] + 5.f); /* and up it */
    CHECK(feet[1] >= 20.f);          /* never into the wall */

    /* a true corner (two walls at right angles, into both) still stops: no crease is free */
    OskCollisionWorld *c2 = test_world();
    test_floor(c2, -2000, -2000, 2000, 2000, 0);
    test_wall_y(c2, 0, -2000, 2000, -10, 400);
    {
        const f32 a[3] = { 300, -2000, -10 }, b[3] = { 300, 2000, -10 }, c[3] = { 300, 2000, 400 }, d[3] = { 300, -2000, 400 };
        test_quad(c2, a, b, c, d, 300);
    }
    f32 f2[3] = { 200, 60, 0.6f };
    const f32 m2[3] = { 400, -400, -40 };
    osk_collision_move_slide(c2, &cap, f2, m2, 0.5f, 0.7f, 1, &r);
    CHECK(f2[0] <= 300.f - 19.f && f2[1] >= 19.f);
}

/* ---- bodies ---- */
static OskBody body(const char *skel, f32 x, f32 y, f32 heading, f32 inv_mass) {
    OskBodyShape s;
    osk_body_shape(skel, &s);
    OskBody b;
    memset(&b, 0, sizeof b);
    b.pos[0] = x, b.pos[1] = y, b.heading = heading;
    b.radius = s.radius, b.half_len = s.half_len, b.height = s.height;
    b.inv_mass = inv_mass, b.max_move = 1e6f;
    return b;
}
static f32 apart(const OskBody *a, const OskBody *b) { return hypotf(a->pos[0] - b->pos[0], a->pos[1] - b->pos[1]); }
#define SK(d) "meshes/actors/" d "/character assets/skeleton.hkx"
#define MAN SK("character")

static void test_body_shapes(void) {
    OskBodyShape man, s;
    CHECK(osk_body_shape(MAN, &man) && man.cls == OSK_BODY_HUMANOID && man.radius == 22.f && man.half_len == 0.f && man.height == 128.f);
    CHECK(osk_body_shape("meshes\\Actors\\Character\\Character Assets Female\\Skeleton_Female.nif", &s) && !memcmp(&s, &man, sizeof s));
    CHECK(osk_body_shape(SK("frostbitespider"), &s) && s.cls == OSK_BODY_SPIDER);
    CHECK(s.radius > 2.f * man.radius && s.height < 0.75f * man.height); /* wide and low */
    CHECK(osk_body_shape(SK("horse"), &s) && s.cls == OSK_BODY_HORSE);
    CHECK(s.radius > man.radius && s.radius + s.half_len > 100.f && s.height > 1.25f * man.height); /* long and tall */
    CHECK(osk_body_shape("meshes/actors/canine/character assets wolf/skeleton.hkx", &s) && s.cls == OSK_BODY_QUADRUPED);
    CHECK(s.height < man.height && s.half_len > 40.f);
    CHECK(osk_body_shape(SK("bear"), &s) && s.cls == OSK_BODY_QUADRUPED && s.radius == 65.f);
    CHECK(osk_body_shape(SK("ambient/hare"), &s) && s.cls == OSK_BODY_SMALL && s.height < 30.f);
    CHECK(osk_body_shape(SK("mammoth"), &s) && s.cls == OSK_BODY_LARGE);
    CHECK(osk_body_shape(SK("dragon"), &s) && s.cls == OSK_BODY_DRAGON && s.radius > 300.f);
    CHECK(osk_body_shape(SK("dragonpriest"), &s) && s.cls == OSK_BODY_HUMANOID); /* not a dragon */
    CHECK(osk_body_shape(SK("dwarvenspider"), &s) && s.cls == OSK_BODY_SPIDER);
    CHECK(!osk_body_shape(SK("somemod"), &s) && !memcmp(&s, &man, sizeof s));
    CHECK(!osk_body_shape(NULL, &s) && s.radius == 22.f);
    /* every creature the animation sets know is in the table */
    for (u32 i = 0; i < OSK_ANIM_SET_COUNT; i++) CHECK(osk_body_shape(kOskAnimSets[i].skeleton, &s));
    OskCapsule c;
    osk_body_shape(SK("horse"), &s);
    osk_body_capsule(&s, 2.f, &c);
    CHECK_NEAR(c.radius, 31.8f + 103.3f, 0.1f);
    CHECK_NEAR(c.height, 338.f, 0.1f);
}

static int no_ground(void *user, u32 body, f32 p[3]) {
    (void)p;
    return body != *(u32 *)user;
}
static u32 g_asked;
static int counted_ground(void *user, u32 body, f32 p[3]) { (void)user, (void)body, (void)p; g_asked++; return 1; }
static void test_bodies_separate(void) {
    /* two people on one spot, far from the origin: r1 + r2 apart, each gone half the way */
    OskBody b[6];
    b[0] = body(MAN, 180000.f, -90000.f, 0.3f, 1.f), b[1] = body(MAN, 180000.f, -90000.f, 2.f, 1.f);
    CHECK(osk_bodies_separate(NULL, b, 2, NULL, NULL) == 1);
    CHECK_NEAR(apart(&b[0], &b[1]), 44.f, 0.1f);
    CHECK_NEAR(b[0].moved, 22.f, 0.1f);
    CHECK_NEAR(b[1].moved, 22.f, 0.1f);
    CHECK(b[0].contact && b[1].contact);
    CHECK(osk_bodies_separate(NULL, b, 2, NULL, NULL) == 0 && b[0].moved == 0.f); /* and there they stay */
    /* a soldier inside a horse comes out at its flank; the heavy one hardly moves */
    b[0] = body(SK("horse"), 0.f, 0.f, 1.f, 0.1f), b[1] = body(MAN, 30.f * sinf(1.f), 30.f * cosf(1.f), 0.f, 1.f);
    osk_bodies_separate(NULL, b, 2, NULL, NULL);
    f32 n[2];
    CHECK_NEAR(osk_bodies_overlap(&b[0], &b[1], n), 0.f, 0.1f);
    CHECK(b[1].moved > 5.f * b[0].moved);
    /* before its nose: r1 + r2 from the end of the back */
    b[0] = body(SK("horse"), 0.f, 0.f, 0.f, 0.f), b[1] = body(MAN, 0.f, 90.f, 0.f, 1.f);
    osk_bodies_separate(NULL, b, 2, NULL, NULL);
    CHECK_NEAR(b[1].pos[1], 103.3f + 22.f, 0.2f);
    CHECK(b[0].moved == 0.f);
    /* two horses across each other */
    b[0] = body(SK("horse"), 0.f, 0.f, 0.f, 1.f), b[1] = body(SK("horse"), 10.f, 5.f, 1.5f, 1.f);
    osk_bodies_separate(NULL, b, 2, NULL, NULL);
    CHECK(osk_bodies_overlap(&b[0], &b[1], n) < 0.5f);
    /* a rider and his horse, and one above the other, leave each other alone */
    b[0] = body(SK("horse"), 0.f, 0.f, 0.f, 1.f), b[1] = body(MAN, 0.f, 0.f, 0.f, 1.f);
    b[0].group = b[1].group = 7;
    b[1].pos[2] = 96.f;
    CHECK(osk_bodies_separate(NULL, b, 2, NULL, NULL) == 0 && b[0].moved == 0.f && b[1].moved == 0.f);
    b[2] = body(MAN, 5.f, 0.f, 0.f, 1.f), b[2].pos[2] = 400.f; /* on the bridge over them */
    CHECK(osk_bodies_separate(NULL, b, 3, NULL, NULL) == 0);
    /* ... while both push a third away */
    b[2] = body(MAN, 40.f, 0.f, 0.f, 1.f);
    b[0].inv_mass = b[1].inv_mass = 0.f;
    CHECK(osk_bodies_separate(NULL, b, 3, NULL, NULL) >= 1 && b[0].moved == 0.f && b[1].moved == 0.f);
    CHECK(b[2].pos[0] >= 22.f + 31.8f - 0.1f);
    /* a crowd on one marker */
    for (int i = 0; i < 6; i++) b[i] = body(MAN, (f32)(i % 2), (f32)(i % 3), (f32)i, 1.f);
    for (int k = 0; k < 40; k++) osk_bodies_separate(NULL, b, 6, NULL, NULL);
    for (int i = 0; i < 6; i++)
        for (int j = 0; j < i; j++) CHECK(apart(&b[i], &b[j]) > 43.f);
    /* at most max_move a call */
    b[0] = body(MAN, 0.f, 0.f, 0.f, 1.f), b[1] = body(MAN, 10.f, 0.f, 0.f, 1.f);
    b[0].max_move = b[1].max_move = 2.5f;
    osk_bodies_separate(NULL, b, 2, NULL, NULL);
    CHECK_NEAR(apart(&b[0], &b[1]), 15.f, 0.05f);
    /* nowhere to stand: the other one goes all the way */
    u32 stays = 0;
    b[0].max_move = b[1].max_move = 100.f;
    osk_bodies_separate(NULL, b, 2, no_ground, &stays);
    CHECK(b[0].moved == 0.f);
    CHECK_NEAR(apart(&b[0], &b[1]), 44.f, 0.1f);
    /* walking right at someone who stands: round him, not on the spot against him */
    b[0] = body(MAN, 0.f, 0.f, 0.f, 0.f), b[1] = body(MAN, 0.f, -60.f, 0.f, 1.f);
    b[1].side = 0.6f;
    f32 nearest = 1e9f;
    for (int k = 0; k < 400 && b[1].pos[1] < 60.f; k++) {
        b[1].pos[1] += 80.f / 60.f;
        osk_bodies_separate(NULL, b, 2, NULL, NULL);
        if (apart(&b[0], &b[1]) < nearest) nearest = apart(&b[0], &b[1]);
    }
    CHECK(b[1].pos[1] >= 60.f);
    CHECK(nearest > 43.5f);
    /* pressing on between two who stand fast: out of them, without asking thirty times a frame where the ground is (5.5 ms
     * a frame on the Vita for as long as it lasted, on the stairs of Helgen's tower) */
    b[0] = body(MAN, 0.f, 0.f, 0.f, 1.f), b[1] = body(MAN, -42.f, 30.f, 0.f, 0.f), b[2] = body(MAN, 41.f, 32.f, 0.f, 0.f);
    u32 most = 0;
    f32 in = 0.f;
    for (int k = 0; k < 300; k++) {
        b[0].pos[1] += 80.f / 60.f;
        b[0].max_move = 512.f, g_asked = 0;
        osk_bodies_separate(NULL, b, 3, counted_ground, NULL);
        if (g_asked > most) most = g_asked;
        for (int j = 1; j < 3; j++) { const f32 d = osk_bodies_overlap(&b[0], &b[j], n); if (k > 20 && d > in) in = d; }
    }
    printf("between two: the ground is asked for %u times in a frame at most, %.1f into them\n", most, (double)in);
    CHECK(most > 0 && most <= 8);
    CHECK(in < 3.f);
}

static void test_bodies_and_walls(void) {
    /* a corridor along y, walls at x = 0 and x = 60 */
    const f32 v[24] = {0, -500, 0, 0, 500, 0, 0, 500, 300, 0, -500, 300, 60, -500, 0, 60, 500, 0, 60, 500, 300, 60, -500, 300};
    const u16 idx[12] = {0, 1, 2, 0, 2, 3, 4, 5, 6, 4, 6, 7};
    size_t size = osk_colshape_size(8, 4), ssize = osk_colshape_scratch_size(4);
    void *mem = malloc(size), *scratch = malloc(ssize);
    const OskColShape *shape = osk_colshape_build(mem, size, v, 8, idx, 4, scratch, ssize);
    CHECK(shape != NULL);
    OskCollisionConfig cfg = {1, 4, 256};
    size_t ws = osk_collision_world_size(&cfg);
    void *wm = malloc(ws);
    OskCollisionWorld *w = osk_collision_world_init(wm, ws, &cfg);
    CHECK(osk_collision_add_instance(w, shape, NULL, 1, 1) != 0);
    OskBody b[2];
    /* one by the wall, the other in him from the open side: the wall one cannot go further, the other goes */
    b[0] = body(MAN, 22.6f, 0.f, 0.f, 1.f), b[1] = body(MAN, 30.f, 14.f, 0.f, 1.f);
    for (int k = 0; k < 30; k++) osk_bodies_separate(w, b, 2, NULL, NULL);
    CHECK_NEAR(apart(&b[0], &b[1]), 44.f, 0.5f);
    for (int i = 0; i < 2; i++) CHECK(b[i].pos[0] >= 21.9f && b[i].pos[0] <= 38.1f);
    /* straight into the wall: not through it, whatever the push */
    b[0] = body(MAN, 25.f, 0.f, 0.f, 1.f), b[1] = body(MAN, 35.f, 0.f, 0.f, 1.f);
    osk_bodies_separate(w, b, 2, NULL, NULL);
    for (int i = 0; i < 2; i++) CHECK(b[i].pos[0] >= 21.9f && b[i].pos[0] <= 38.1f);
    /* a horse that turned across: too long for the corridor, so it stands in the middle */
    f32 p[3] = {20.f, 0.f, 0.f};
    CHECK(osk_body_fit_walls(w, p, 1.5707963f, 103.f, 40.f));
    CHECK_NEAR(p[0], 30.f, 0.1f);
    /* outside, its nose in the wall: back by what is too much; its tail the same way round */
    p[0] = 60.f + 70.f;
    CHECK(osk_body_fit_walls(w, p, -1.5707963f, 103.f, 40.f));
    CHECK_NEAR(p[0], 163.f, 0.1f);
    p[0] = 60.f + 70.f;
    CHECK(osk_body_fit_walls(w, p, 1.5707963f, 103.f, 40.f));
    CHECK_NEAR(p[0], 163.f, 0.1f);
    CHECK(!osk_body_fit_walls(w, p, 0.f, 103.f, 40.f));
    free(wm), free(scratch), free(mem);
}

/* PAD07: the collision of a platform (owner 77) moves, then the player is told. */
static u32 slab(OskCollisionWorld *w, f32 x, f32 y, f32 z) {
    const f32 a[3] = {x - 100, y - 100, z}, b[3] = {x + 100, y - 100, z}, c[3] = {x + 100, y + 100, z}, d[3] = {x - 100, y + 100, z};
    return test_quad(w, a, b, c, d, 77);
}
typedef struct Ride { OskCollisionWorld *w; OskPlayer p; u32 id; f32 at[3]; int lands, airborne; f32 lag; } Ride;
static void ride_start(Ride *r, const OskGameSettings *s, f32 z) {
    r->at[0] = r->at[1] = 0, r->at[2] = z, r->lands = r->airborne = 0, r->lag = 0.f;
    r->id = slab(r->w, 0, 0, z);
    const f32 pos[3] = {10, 20, z + 0.5f};
    osk_player_init(&r->p, s, pos, 0);
    test_run(&r->p, NULL, 20, 1.0f / 60, r->w);
}
static void ride(Ride *r, const f32 step[3], int frames, int tell, const OskInput *in) {
    for (int i = 0; i < frames; i++) {
        osk_collision_remove_instance(r->w, r->id);
        gm_add(r->at, r->at, step);
        r->id = slab(r->w, r->at[0], r->at[1], r->at[2]);
        if (tell) osk_player_apply_platform_delta(&r->p, step);
        osk_player_update(&r->p, in, 1.0f / 60, r->w);
        r->lands += r->p.landed, r->airborne += !r->p.grounded;
        f32 seen[3];
        osk_player_render_pos(&r->p, seen);
        r->lag = gm_maxf(r->lag, fabsf(seen[2] - r->at[2] - 0.5f));
    }
}
static void test_platform_carry(void) {
    OskGameSettings s;
    osk_game_settings_defaults(&s);
    Ride r;
    r.w = test_world();
    test_floor(r.w, -3000, -3000, 3000, 3000, -2000);
    ride_start(&r, &s, 0);
    CHECK(r.p.grounded && r.p.ground_owner == 77);
    /* up, sideways and down at 240, 180 and 480 units a second: he stays where he stood on it, drawn without a lag */
    const f32 up[3] = {0, 0, 4}, side[3] = {3, -2, 0}, down[3] = {1, 0, -8};
    ride(&r, up, 60, 1, NULL);
    CHECK_NEAR(r.p.pos[2], 240.5f, 0.3f);
    ride(&r, side, 60, 1, NULL);
    CHECK_NEAR(r.p.pos[0] - r.at[0], 10.f, 0.1f);
    CHECK_NEAR(r.p.pos[1] - r.at[1], 20.f, 0.1f);
    ride(&r, down, 60, 1, NULL);
    CHECK_NEAR(r.p.pos[0] - r.at[0], 10.f, 0.1f);
    CHECK_NEAR(r.p.pos[2], 240.5f - 480.f, 0.3f);
    CHECK(r.p.grounded && r.p.ground_owner == 77 && r.lands == 0 && r.airborne == 0);
    CHECK(r.lag < 0.5f && r.p.last_fall_height == 0.f);
    /* his own steps add to it */
    const OskInput fwd = test_forward(1);
    const f32 y0 = r.p.pos[1] - r.at[1], x3[3] = {3, 0, 0};
    ride(&r, x3, 10, 1, &fwd);
    CHECK(r.p.pos[1] - r.at[1] > y0 + 15.f);
    CHECK_NEAR(r.p.pos[0] - r.at[0], 10.f, 0.1f);
    /* not told, or in the air: it slides away under him */
    const f32 x0 = r.p.pos[0];
    ride(&r, x3, 10, 0, NULL);
    CHECK_NEAR(r.p.pos[0], x0, 0.1f);
    OskInput jump = test_forward(0);
    jump.buttons = jump.pressed = s.btn_jump;
    osk_player_update(&r.p, &jump, 1.0f / 60, r.w);
    CHECK(!r.p.grounded && r.p.ground_owner == OSK_COL_OWNER_NONE);
    const f32 x1 = r.p.pos[0];
    ride(&r, x3, 3, 1, NULL);
    CHECK_NEAR(r.p.pos[0], x1, 0.1f);
    const f32 bad[3] = {NAN, 0, 0};
    osk_player_apply_platform_delta(&r.p, bad);
    ride(&r, x3, 60, 0, NULL);
    CHECK(isfinite(r.p.pos[0]) && isfinite(r.p.pos[1]) && isfinite(r.p.pos[2]));

    /* a wall it passes holds him back; he is not pushed through */
    r.w = test_world();
    test_wall_y(r.w, 120, -500, 500, -100, 400);
    ride_start(&r, &s, 0);
    const f32 y3[3] = {0, 3, 0};
    ride(&r, y3, 35, 1, NULL);
    CHECK(r.p.pos[1] < 120.f - s.radius + 0.1f && r.p.pos[1] > 80.f - s.radius);
    /* ... nor past it in one long step */
    ride_start(&r, &s, 0);
    r.p.pos[1] = 0;
    const f32 y400[3] = {0, 400, 0};
    osk_player_apply_platform_delta(&r.p, y400);
    osk_player_update(&r.p, NULL, 1.0f / 60, r.w);
    CHECK(r.p.pos[1] < 120.f - s.radius + 0.1f && r.p.pos[1] > 80.f - s.radius);
    /* ... and a ceiling over a lift */
    r.w = test_world();
    test_floor(r.w, -500, -500, 500, 500, 200);
    ride_start(&r, &s, 0);
    ride(&r, up, (int)((200.f - s.height) / 4.f) + 3, 1, NULL);
    CHECK(r.p.pos[2] + s.height <= 200.1f && r.p.pos[2] + s.height > 190.f);
}

/* What people run into of a dragon and a mammoth: the capsules of their controllers, at the height of who comes. */
static void test_body_solid(void) {
    OskBodyShape s;
    osk_body_shape(SK("dragon"), &s);
    CHECK(s.solid == 1);
    osk_body_shape(SK("mammoth"), &s);
    CHECK(s.solid == 2);
    osk_body_shape(SK("giant"), &s);
    CHECK(s.solid == 0 && s.radius == 50.f);
    osk_body_shape(MAN, &s);
    CHECK(s.solid == 0);
    const f32 at[3] = {180000.f, -90000.f, 500.f}, lo = 500.f + 22.f, hi = 500.f + 106.f;
    OskBodyRound c[40];
    CHECK(osk_body_solid(0, 1.f, at, 0.f, lo, hi, 22.f, c, 40) == 0);
    const u32 n = osk_body_solid(1, 1.f, at, 0.f, lo, hi, 22.f, c, 40);
    CHECK(n > 8 && n < 40);
    CHECK(osk_body_solid(1, 1.f, at, 0.f, lo, hi, 22.f, c, 3) == 3); /* no more than there is room for */
    CHECK(osk_body_solid(1, 1.f, at, 0.f, 1200.f, 1284.f, 22.f, c, 40) == 0); /* who flies over it is not stopped */
    /* the wings: 234 to the side and 90 wide; ahead the forelegs, behind the tail's root; and it turns with the dragon */
    CHECK_NEAR(osk_body_solid_reach(1, 1.f, at, 0.f, lo, hi, 22.f, 1.f, 0.f), 344.f, 8.f);
    const f32 ahead = osk_body_solid_reach(1, 1.f, at, 0.f, lo, hi, 22.f, 0.f, 1.f), back = osk_body_solid_reach(1, 1.f, at, 0.f, lo, hi, 22.f, 0.f, -1.f);
    CHECK(ahead > 290.f && ahead < 330.f && back > 330.f && back < 400.f);
    CHECK_NEAR(osk_body_solid_reach(1, 1.f, at, 1.2f, lo, hi, 22.f, sinf(1.2f), cosf(1.2f)), ahead, 0.5f);
    CHECK_NEAR(osk_body_solid_reach(1, 2.f, at, 0.f, 500.f + 44.f, 500.f + 212.f, 44.f, 0.f, 1.f), 2.f * ahead, 1.f);
    /* a mammoth: under the head of a big one he walks up to its legs, a head higher he meets the head */
    const f32 low = osk_body_solid_reach(2, 1.f, at, 0.f, lo, hi, 22.f, 0.f, 1.f), high = osk_body_solid_reach(2, 1.f, at, 0.f, lo + 200.f, hi + 200.f, 22.f, 0.f, 1.f);
    CHECK(low > 180.f && low < 210.f && high > 170.f && high < 250.f);
}

int main(void) {
    test_platform_carry();
    test_body_shapes();
    test_bodies_separate();
    test_bodies_and_walls();
    test_body_solid();
    test_slide_three_planes();
    test_terrain();
    test_shapes_and_instances();
    test_sweep();
    test_edge_guards();
    TEST_REPORT();
}
