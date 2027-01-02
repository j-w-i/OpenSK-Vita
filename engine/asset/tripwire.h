/* A tripwire that is torn. In the original its rope is two Havok chains from the pegs to the middle, held still until the
 * trap's script lets go (SetMotionType): then each half drops from its peg to the floor. The converter keeps one rigid mesh, so
 * the wire stayed as it was. Here the poses of that fall are meshes under keys of their own, read from the same entry of the
 * pak, and the rope's vertices follow a chain that is worked out as the mesh loads. No new data. Anything unexpected in the file
 * leaves the mesh as it was. app/app_props.inc.h shows them one after the other. */
#ifndef OSK_ASSET_TRIPWIRE_H
#define OSK_ASSET_TRIPWIRE_H

#include <math.h>
#include <string.h>

#include <osk/hash.h>
#include <osk/mesh.h>
#include <osk/pak.h>

#define OSK_WIRE_POSES 7u     /* 1..7, the last one at rest */
#define OSK_WIRE_STEP 0.07f   /* seconds from one to the next */
#define OSK_WIRE_NODES 11u    /* of a half: eight units apart, the first at the peg */
#define OSK_WIRE_SEG 8.f
#define OSK_WIRE_PEG 80.f     /* where the rope is tied (x, both sides), and its height */
#define OSK_WIRE_Z 16.f
#define OSK_WIRE_FLOORS 3u    /* the floor under it: most pegs are let into it up to their middle, others stand on it or at a slope */
#define OSK_WIRE_SIDE 30.f    /* how far it may lie to a side */

static inline u64 osk_wire_mesh(void) {
    static u64 key;
    if (!key) key = osk_path_key("meshes/traps/tripwire/traptripwire01.nif"); /* (the same value, whoever writes it) */
    return key;
}
static inline f32 osk_wire_floor(u32 floor) { return 1.f - 14.f * (f32)floor; } /* (of the model; what is below the last is not reached) */
static inline u64 osk_wire_key(u32 floor, u32 pose) {
    const u64 mesh = osk_wire_mesh();
    return osk_synth_key(OSK_ASSET_MESH, OSK_FOURCC('W', 'I', 'A' + floor, '0' + pose), (u32)mesh, (u32)(mesh >> 32));
}
/* The pose `key` is, 0 = none. */
static inline u32 osk_wire_pose(u64 key, u32 *floor) {
    static u64 own[OSK_WIRE_FLOORS][OSK_WIRE_POSES];
    if (!(key >> 63)) return 0;
    for (u32 f = 0; f < OSK_WIRE_FLOORS; f++)
        for (u32 i = 0; i < OSK_WIRE_POSES; i++) {
            if (!own[f][i]) own[f][i] = osk_wire_key(f, i + 1u);
            if (own[f][i] == key) return *floor = f, i + 1u;
        }
    return 0;
}

/* One half after `t` seconds: n[][0] = units from the peg towards the middle, [1] = aside, [2] = height. */
static inline void osk_wire_chain(f32 floor, f32 t, f32 n[OSK_WIRE_NODES][3]) {
    const f32 dt = 1.f / 120.f;
    f32 was[OSK_WIRE_NODES][3];
    for (u32 i = 0; i < OSK_WIRE_NODES; i++) {
        n[i][0] = (f32)i * OSK_WIRE_SEG, n[i][1] = 0.f, n[i][2] = OSK_WIRE_Z;
        memcpy(was[i], n[i], sizeof was[i]);
        was[i][1] -= dt * 6.f * (f32)i; /* the foot that tore it took the loose ends along, and they spring back to the pegs */
        was[i][0] += dt * 4.f * (f32)i;
    }
    for (u32 s = 0, steps = (u32)(t / dt + .5f); s < steps; s++) {
        for (u32 i = 1; i < OSK_WIRE_NODES; i++) {
            const int lies = n[i][2] <= floor + .01f;
            for (u32 a = 0; a < 3; a++) {
                const f32 v = (n[i][a] - was[i][a]) * (lies && a < 2u ? .8f : .995f);
                was[i][a] = n[i][a];
                n[i][a] += v - (a == 2u ? 686.f * dt * dt : 0.f);
            }
        }
        for (u32 k = 0; k < 24u; k++)
            for (u32 i = 1; i < OSK_WIRE_NODES; i++) {
                const f32 d[3] = {n[i][0] - n[i - 1][0], n[i][1] - n[i - 1][1], n[i][2] - n[i - 1][2]};
                const f32 l = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]), w = l > 1e-3f ? (l - OSK_WIRE_SEG) / l : 0.f;
                for (u32 a = 0; a < 3; a++) {
                    n[i][a] -= d[a] * w * (i == 1u ? 1.f : .5f);
                    if (i > 1u) n[i - 1][a] += d[a] * w * .5f;
                }
                if (n[i][2] < floor) n[i][2] = floor;
            }
    }
}
/* A point of the rope `s` units from the peg and the way it goes there. */
static inline void osk_wire_at(f32 n[OSK_WIRE_NODES][3], f32 s, f32 p[3], f32 dir[3]) {
    f32 f = s / OSK_WIRE_SEG;
    u32 i = f <= 0.f ? 0u : (u32)f;
    if (i > OSK_WIRE_NODES - 2u) i = OSK_WIRE_NODES - 2u;
    f -= (f32)i;
    f32 l = 0.f;
    for (u32 a = 0; a < 3; a++) dir[a] = n[i + 1][a] - n[i][a], p[a] = n[i][a] + dir[a] * f, l += dir[a] * dir[a];
    l = l > 1e-6f ? 1.f / sqrtf(l) : 0.f;
    for (u32 a = 0; a < 3; a++) dir[a] *= l;
}
/* `v` (along the rope, aside, up) from the tight rope's axes to the loose one's. */
static inline void osk_wire_turn(const f32 dir[3], const f32 v[3], f32 o[3]) {
    f32 side[3] = {-dir[1], dir[0], 0.f}; /* level */
    f32 l = sqrtf(side[0] * side[0] + side[1] * side[1]);
    if (l < .05f) side[0] = 0.f, side[1] = l = 1.f; /* (it hangs straight down) */
    side[0] /= l, side[1] /= l;
    const f32 up[3] = {-side[1] * dir[2], side[0] * dir[2], side[1] * dir[0] - side[0] * dir[1]};
    for (u32 a = 0; a < 3; a++) o[a] = dir[a] * v[0] + side[a] * v[1] + up[a] * v[2];
}

/* `pl` is the whole payload in writable memory. 1 = it is that pose now. */
static inline int osk_wire_tear(u64 key, u8 *pl, u32 size) {
    OskMeshHeader *h = (OskMeshHeader *)(void *)pl;
    u32 floor = 0;
    const u32 pose = osk_wire_pose(key, &floor);
    if (!pose || size < sizeof *h || h->magic != OSK_MESH_MAGIC || h->vertex_format != OSK_VF_STATIC_NM || h->vertex_stride != 24u ||
        (u64)h->vertex_offset + (u64)h->vertex_count * 24u > size || !(h->pos_scale[1] > 0.f) || !(h->pos_scale[2] > 0.f))
        return 0;
    f32 n[OSK_WIRE_NODES][3];
    osk_wire_chain(osk_wire_floor(floor), pose == OSK_WIRE_POSES ? 2.f : OSK_WIRE_STEP * (f32)pose, n);
    const f32 ys = h->pos_scale[1], yb = h->pos_bias[1], zs = h->pos_scale[2], zb = h->pos_bias[2];
    h->pos_scale[1] = h->pos_scale[2] = OSK_WIRE_SIDE / 32767.f, h->pos_bias[1] = 0.f, h->pos_bias[2] = -10.f; /* (room to lie aside, and deeper) */
    h->bounds_min[1] = -OSK_WIRE_SIDE, h->bounds_max[1] = OSK_WIRE_SIDE, h->bounds_min[2] = -10.f - OSK_WIRE_SIDE;
    f32 half = 1.f;
    u32 sure = 0;
    for (u32 i = 0; i < h->vertex_count; i++) {
        s16 q[3];
        s8 *axis = (s8 *)(pl + h->vertex_offset + i * 24u);
        memcpy(q, axis, sizeof q);
        f32 p[3] = {(f32)q[0] * h->pos_scale[0] + h->pos_bias[0], (f32)q[1] * ys + yb, (f32)q[2] * zs + zb};
        /* A half's own pieces reach past the middle: there the nearest in the file that is well to a side tells which it is of. */
        if (fabsf(p[0]) >= 1.5f) half = p[0] < 0.f ? -1.f : 1.f, sure = i;
        else for (u32 j = i + 1u; j < h->vertex_count && (!sure || j - i < i - sure); j++) {
            s16 x;
            memcpy(&x, pl + h->vertex_offset + j * 24u, sizeof x);
            const f32 to = (f32)x * h->pos_scale[0] + h->pos_bias[0];
            if (fabsf(to) < 1.5f) continue;
            half = to < 0.f ? -1.f : 1.f;
            break;
        }
        const f32 s = OSK_WIRE_PEG - half * p[0];
        if (s > 2.f && (p[2] > OSK_WIRE_Z - 2.f || s > OSK_WIRE_PEG - 2.f)) { /* the rope, and the knot in its middle; the rest is a peg */
            f32 at[3], dir[3], o[3];
            const f32 off[3] = {0.f, half * p[1], p[2] - OSK_WIRE_Z};
            osk_wire_at(n, s, at, dir);
            osk_wire_turn(dir, off, o);
            for (u32 a = 0; a < 3; a++) at[a] += o[a];
            p[0] = half * (OSK_WIRE_PEG - at[0]), p[1] = half * at[1], p[2] = at[2];
            for (u32 k = 8; k <= 20u; k += 12u) { /* normal, tangent */
                const f32 v[3] = {-half * (f32)axis[k], half * (f32)axis[k + 1], (f32)axis[k + 2]};
                osk_wire_turn(dir, v, o);
                o[0] *= -half, o[1] *= half;
                for (u32 a = 0; a < 3; a++) axis[k + a] = (s8)(o[a] > 127.f ? 127.f : o[a] < -127.f ? -127.f : o[a]);
            }
        }
        for (u32 a = 0; a < 3; a++) {
            const f32 f = (p[a] - h->pos_bias[a]) / h->pos_scale[a];
            q[a] = (s16)(f > 32767.f ? 32767.f : f < -32767.f ? -32767.f : f);
        }
        memcpy(axis, q, sizeof q);
    }
    return 1;
}

#endif /* OSK_ASSET_TRIPWIRE_H */
