/* Collision world: terrain heightfields (one per exterior cell) + instanced static triangle shapes.
 * Everything lives in caller memory; queries allocate nothing, take a const world and are
 * re-entrant. Skyrim units, Z up. Triangles are two-sided. */
#ifndef OSK_GAME_COLLISION_H
#define OSK_GAME_COLLISION_H

#include <osk/types.h>
#include <osk/world.h>

#define OSK_TERRAIN_CELL_VERTS 33
#define OSK_TERRAIN_SPACING 128.0f
#define OSK_COL_OWNER_NONE 0xFFFFFFFFu
#define OSK_COL_TRI_NONE 0xFFFFFFFFu

/* ---- Static shapes: self-contained, offset-based blob (usable in place from a pak). ---- */
#define OSK_COLSHAPE_MAGIC OSK_FOURCC('O', 'S', 'K', 'H')

typedef struct OskColNode {
    f32 min[3], max[3];
    u32 first;  /* leaf: first triangle; inner: index of right child (left child = this + 1) */
    u32 count;  /* leaf: triangle count; inner: 0 */
} OskColNode;   /* 32 B */

typedef struct OskColShape {
    u32 magic;
    u32 vert_count, tri_count, node_count;
    f32 min[3], max[3];
    u32 node_offset;  /* OskColNode[] */
    u32 vert_offset;  /* f32[vert_count*3] */
    u32 index_offset; /* u16[tri_count*3], in BVH leaf order */
    u32 ext_offset;   /* 0, or offset of an OskColShapeExt (osk/collision.h): per-triangle havok materials,
                         multi-part chaining. Ignored by queries. */
} OskColShape;
OSK_STATIC_ASSERT(sizeof(OskColShape) == 56, "OskColShape is an on-disk format (OSKH payloads)");
OSK_STATIC_ASSERT(sizeof(OskColNode) == 32, "OskColNode is an on-disk format (OSKH payloads)");

/* Worst-case blob size, and build scratch (bytes). */
size_t osk_colshape_size(u32 vert_count, u32 tri_count);
size_t osk_colshape_scratch_size(u32 tri_count);
/* Builds a shape in `mem`. NULL on bad input (index out of range, > 65535 verts, no triangles). */
const OskColShape *osk_colshape_build(void *mem, size_t mem_size, const f32 *verts, u32 vert_count,
                                      const u16 *indices, u32 tri_count, void *scratch, size_t scratch_size);

/* Is the shape at `s`, `size` bytes to the end of its payload, sound? Every offset, triangle and box index a query follows. */
int osk_colshape_ok(const OskColShape *s, u32 size);

/* ---- World ---- */
typedef struct OskCollisionWorld OskCollisionWorld;

typedef struct OskCollisionConfig {
    u32 max_cells;        /* terrain/water cells resident at once */
    u32 max_instances;
    u32 max_bucket_nodes; /* broadphase links; ~4 per instance */
} OskCollisionConfig;

size_t osk_collision_world_size(const OskCollisionConfig *cfg);
OskCollisionWorld *osk_collision_world_init(void *mem, size_t mem_size, const OskCollisionConfig *cfg);
void osk_collision_world_clear(OskCollisionWorld *w);
/* Changes whenever terrain or instances are added or removed (lets callers cache query results). */
u32 osk_collision_revision(const OskCollisionWorld *w);

/* Exterior worlds require terrain under the player: movement stops at unloaded cells. */
void osk_collision_set_exterior(OskCollisionWorld *w, int exterior);
/* 1 when the world is exterior and the terrain under (x,y) is not resident (and not one that has none: set_landless). */
int osk_collision_is_blocked_unloaded(const OskCollisionWorld *w, f32 x, f32 y);
/* A cell that is there and has no land, only what is placed in it: one moves in it, on that. osk_collision_remove_cell drops it. */
int osk_collision_set_landless(OskCollisionWorld *w, s32 grid_x, s32 grid_y); /* OskResult */

/* Terrain payload (OskTerrainHeader). Every square is split from south-west to north-east, as the original's ground is, not as
 * the payload's index buffer draws it. The payload is not referenced after the call. */
int osk_collision_add_terrain(OskCollisionWorld *w, const void *payload, size_t size); /* OskResult */
/* heights: 33x33, row-major (y rows, x columns). diag_bits: NULL or 256 bits indexed by
 * quadrant-local quad (j*16+i); 0 = SW-NE diagonal, 1 = SE-NW. */
int osk_collision_add_terrain_heights(OskCollisionWorld *w, s32 grid_x, s32 grid_y, const f32 *heights,
                                      const u32 *diag_bits);
void osk_collision_remove_cell(OskCollisionWorld *w, s32 grid_x, s32 grid_y);
/* The land texture that shows most there (path key; 0: none known). */
u64 osk_collision_terrain_texture(const OskCollisionWorld *w, f32 x, f32 y);
int osk_collision_terrain_height(const OskCollisionWorld *w, f32 x, f32 y, f32 *z, f32 normal[3]);
/* How much higher the drawn land is there than the land one walks on: it is split the other way in every second square
 * (terrain_convert.cpp). For what is laid on the picture of the ground. */
f32 osk_collision_terrain_drawn(const OskCollisionWorld *w, f32 x, f32 y);
/* Land the game does not draw (landhide.osk quadrants under the walled cities, cave mouths cut into hills): the
 * heightfield there is not the floor, so nothing may be snapped up onto it. fn(user, x, y) = 1 inside such land (e.g.
 * osk_world_land_hole); NULL (default) = no holes. osk_collision_terrain_hole asks it. */
typedef int (*OskCollisionHoleFn)(void *user, f32 x, f32 y);
void osk_collision_set_hole_fn(OskCollisionWorld *w, OskCollisionHoleFn fn, void *user);
int osk_collision_terrain_hole(const OskCollisionWorld *w, f32 x, f32 y);

int osk_collision_set_water(OskCollisionWorld *w, s32 grid_x, s32 grid_y, f32 height); /* OskResult */
void osk_collision_set_default_water(OskCollisionWorld *w, int enabled, f32 height); /* interiors */
/* Water that is not set above: fn(user, x, y, z, open) gives the surfaces over and under (x, y), at most OSK_COL_WATER_MAX;
 * bit i of *open = surface i is an open one, the water of the cell, which goes down for ever (osk_world_water_surfaces). */
#define OSK_COL_WATER_MAX 8u
typedef u32 (*OskCollisionWaterFn)(void *user, f32 x, f32 y, f32 z[OSK_COL_WATER_MAX], u32 *open);
void osk_collision_set_water_fn(OskCollisionWorld *w, OskCollisionWaterFn fn, void *user);
/* The water something at pos is in: the lowest surface above it, else the highest below. Placed water is only as deep as the
 * first solid thing under it: below an aqueduct it is dry. 0 = none. */
int osk_collision_water_height(const OskCollisionWorld *w, const f32 pos[3], f32 *z);
/* For a swimmer: `was` = the surface he was under a moment ago (-1e30: none). Under a ledge he is still in that water. */
int osk_collision_water_height_in(const OskCollisionWorld *w, const f32 pos[3], f32 was, f32 *z);

/* Instances reference `shape`, which must outlive them. world = 3x4 object->world or NULL.
 * group: bulk-removal key (e.g. cell form id). owner: reported by queries (e.g. OskEntity).
 * Returns an id > 0, or 0 when out of capacity. */
u32 osk_collision_add_instance(OskCollisionWorld *w, const OskColShape *shape, const f32 *world,
                               u32 group, u32 owner);
/* An invisible wall: it stops a capsule; rays (sight, picking, the camera) pass. */
void osk_collision_set_unseen(OskCollisionWorld *w, u32 id);
void osk_collision_remove_instance(OskCollisionWorld *w, u32 id);
u32 osk_collision_remove_group(OskCollisionWorld *w, u32 group);
u32 osk_collision_remove_owner(OskCollisionWorld *w, u32 group, u32 owner);

/* ---- Queries ---- */
typedef struct OskRayHit {
    f32 distance;
    f32 point[3];
    f32 normal[3]; /* faces the ray origin */
    u32 owner;     /* OSK_COL_OWNER_NONE for terrain */
    u8 terrain;
    /* Hit triangle (static instances): the instance's shape = OSKH part start (osk/collision.h) and the
     * triangle index in its BVH leaf order (= OskColShapeExt tri_material order). NULL / OSK_COL_TRI_NONE
     * for terrain. E.g. footstep material: osk_soundscape_colshape_material(shape, part_size, tri). */
    const OskColShape *shape;
    u32 tri;
} OskRayHit;

/* dir need not be normalised; distance is in world units. Returns 1 on hit. */
int osk_collision_raycast(const OskCollisionWorld *w, const f32 origin[3], const f32 dir[3], f32 max_dist,
                          OskRayHit *hit);
/* Straight down, for feet: invisible boxes bear who is over them (the shrine Harkon stands at), as they stop a capsule. */
int osk_collision_floor(const OskCollisionWorld *w, const f32 origin[3], f32 max_dist, OskRayHit *hit);

/* Physics: every solid triangle (terrain and static instances, two-sided, world space) touching the box [mn, mx].
 * Writes up to `max`; returns how many it wrote (== max: there may be more). */
typedef struct OskColTri {
    f32 v[3][3];
    u32 owner;          /* OSK_COL_OWNER_NONE for terrain */
    const OskColShape *shape; /* NULL for terrain */
    u32 tri;            /* OSK_COL_TRI_NONE for terrain */
} OskColTri;
u32 osk_collision_gather(const OskCollisionWorld *w, const f32 mn[3], const f32 mx[3], OskColTri *out, u32 max);

/* Vertical capsule positioned by its lowest point ("feet"). height >= 2*radius. */
typedef struct OskCapsule {
    f32 radius, height;
} OskCapsule;

typedef struct OskSweepHit {
    f32 t;             /* fraction of motion travelled before contact, 0..1 */
    f32 normal[3];     /* contact normal, from the surface to the capsule */
    f32 face_normal[3];/* triangle normal, same side as normal */
    f32 point[3];      /* contact point on the triangle */
    u32 owner;
    u8 terrain;
    const OskColShape *shape; /* as OskRayHit: hit part + triangle (NULL / OSK_COL_TRI_NONE for terrain) */
    u32 tri;
} OskSweepHit;

/* Continuous sweep (conservative advancement): cannot tunnel at any speed. Stops `skin` short. */
int osk_collision_sweep_capsule(const OskCollisionWorld *w, const OskCapsule *cap, const f32 feet[3],
                                const f32 motion[3], f32 skin, OskSweepHit *hit);
/* How much larger than made the largest thing in the box is placed (1 when nothing there is), of `owner`'s shape
 * `shape` alone when given. */
f32 osk_collision_scale_in(const OskCollisionWorld *w, const f32 mn[3], const f32 mx[3], const OskColShape *shape, u32 owner);
/* Downward sweep from `feet`. */
int osk_collision_ground_probe(const OskCollisionWorld *w, const OskCapsule *cap, const f32 feet[3],
                               f32 max_dist, f32 skin, OskSweepHit *hit);
/* Push an overlapping capsule out. Returns number of corrections applied. */
int osk_collision_depenetrate(const OskCollisionWorld *w, const OskCapsule *cap, f32 feet[3], f32 skin);

typedef struct OskSlideResult {
    u8 hit_wall;    /* contact with a non-walkable, non-ceiling surface */
    u8 hit_ground;  /* contact with a walkable surface */
    u8 hit_ceiling;
    f32 ground_normal[3];
} OskSlideResult;

/* Move with sliding. walk_cos = cos(max slope). If steep_as_wall, non-walkable contacts only
 * deflect horizontally, so horizontal motion can never climb them. */
void osk_collision_move_slide(const OskCollisionWorld *w, const OskCapsule *cap, f32 feet[3],
                              const f32 motion[3], f32 skin, f32 walk_cos, int steep_as_wall,
                              OskSlideResult *out);

/* Lightweight AABB overlap test for bhkTrapListener trigger volumes (tripwires, pressure plates, swinging traps). */
int osk_collision_capsule_overlaps_aabb(const f32 feet[3], f32 radius, f32 height,
                                        const f32 box_center[3], const f32 box_half[3]);

/* ---- Bodies: how much room an actor takes, and two of them not standing in the same place ----
 * A body is an upright shape of half-width `radius` about a level segment of half-length `half_len` along its heading
 * (people: a point, so a plain capsule; a horse: its back), `height` tall from the feet. The sizes are the race
 * skeletons' own bounds (BSBound "BBX" of each skeleton.nif: half x = width, half y = length, 2 * half z = height),
 * unscaled: multiply by the actor's scale. */
typedef enum OskBodyClass {
    OSK_BODY_HUMANOID = 0, /* people, draugr, falmer, trolls, spriggans ...: upright */
    OSK_BODY_QUADRUPED,    /* wolves, bears, deer, cattle, big cats ... */
    OSK_BODY_HORSE,
    OSK_BODY_SPIDER,       /* wide and low: spiders, mudcrabs, chaurus, dwarven spiders */
    OSK_BODY_SMALL,        /* chickens, hares, fish */
    OSK_BODY_LARGE,        /* giants, mammoths, steam centurions */
    OSK_BODY_DRAGON
} OskBodyClass;
typedef struct OskBodyShape {
    u8 cls;                /* OskBodyClass */
    u8 solid;              /* its controller is several capsules (osk_body_solid): 1 the dragon's, 2 the mammoth's, 0 none */
    f32 radius, half_len, height;
} OskBodyShape;
/* What stands in the way of a person there: circles on the ground round which an upright capsule of radius `r`, whose middle line
 * goes from z0 to z1, has to go. Only what is as high as that counts: he walks under a mammoth's head. Returns how many (<= cap). */
typedef struct OskBodyRound { f32 x, y, radius; } OskBodyRound;
u32 osk_body_solid(u32 solid, f32 scale, const f32 pos[3], f32 heading, f32 z0, f32 z1, f32 r, OskBodyRound *out, u32 cap);
/* How far from its middle that person stands when he touches it, seen from the way (dx, dy); 0 = it is not in his way at all. */
f32 osk_body_solid_reach(u32 solid, f32 scale, const f32 pos[3], f32 heading, f32 z0, f32 z1, f32 r, f32 dx, f32 dy);
/* How much of its height is in the water when an actor floats: deeper than that it swims (MEASURED in the real game). */
#define OSK_SWIM_SHARE 0.7f
/* By the race's skeleton (".../actors/<body>/character assets.../skeleton*.hkx" or .nif, any case; NULL or a body not
 * in the table: a person). Returns 1 when the table has it. */
int osk_body_shape(const char *skeleton, OskBodyShape *out);
/* One round capsule for callers that know no heading: as wide as the body is on average, never fatter than it is tall. */
void osk_body_capsule(const OskBodyShape *s, f32 scale, OskCapsule *out);

typedef struct OskBody {
    f32 pos[3], heading;           /* feet; radians, 0 = +Y, clockwise */
    f32 radius, half_len, height;  /* scaled */
    f32 inv_mass;                  /* who gives way: 0 = held in place (seated, riding, placed by a scene) */
    f32 max_move;                  /* how far it may be moved by one call */
    f32 side;                      /* walking: how much of a push becomes a step to the side (0 = none) */
    u32 group;                     /* bodies of one group (not 0) never push each other: a rider and his horse */
    u8 unseen;                     /* not 0 (1 + any number that stays his): two such are looked at in one call of four */
    f32 moved;                     /* out: how far it was moved */
    u8 contact;                    /* out: touches another body (within OSK_BODY_TOUCH) */
} OskBody;
#define OSK_BODY_TOUCH 6.f
#define OSK_BODY_REST 2.0f /* what may be left of an overlap until the next frame, once it was pushed apart in this one (3 cm) */
/* Where the body would stand at pos (x, y set, z = now): writes pos[2], returns 0 when it cannot stand there. */
typedef int (*OskBodyGroundFn)(void *user, u32 body, f32 pos[3]);
/* Moves overlapping bodies apart, level, until none overlap or each has used its max_move. The lighter one goes
 * further; what a wall (or `ground`) keeps one from doing, the other does. No body is moved into or through a wall.
 * w, ground may be NULL. Returns how many pairs overlapped at the start. */
u32 osk_bodies_separate(const OskCollisionWorld *w, OskBody *b, u32 n, OskBodyGroundFn ground, void *user);
/* How deep two bodies are in each other (<= 0: apart by that much); n = the level way out for `a`. -1e30 when one is
 * above the other. */
f32 osk_bodies_overlap(const OskBody *a, const OskBody *b, f32 n[2]);
/* A long body's nose and tail against the walls (a horse turning by a house): shifts it along itself to fit, centred
 * when neither end has room. Returns 1 when it moved. */
int osk_body_fit_walls(const OskCollisionWorld *w, f32 pos[3], f32 heading, f32 reach, f32 probe_height);

/* The nearest places c1 of p1..q1 and c2 of p2..q2 to each other; returns how far apart, squared. */
f32 osk_closest_seg_seg(const f32 p1[3], const f32 q1[3], const f32 p2[3], const f32 q2[3], f32 c1[3], f32 c2[3]);

#endif
