/* The parts of haze, mist and glow surfaces that are fully transparent from where the camera stands.
 *
 * Skyrim's effect surfaces fade with the angle they are seen at (OSK_MAT_EFFECT_FALLOFF). In High Hrothgar the mist covers
 * the picture twelve times over, and a fifth of that has no opacity at all: every one of those pixels is shaded and leaves
 * nothing behind. osk_fx_trim leaves out the triangles whose three corners have an opacity of exactly 0; the order of the
 * others stays. Only for materials whose opacity is texture x vertex value: with a palette opacity 0 may still be seen. */
#ifndef OSK_ASSET_FX_TRIM_H
#define OSK_ASSET_FX_TRIM_H

#include <osk/mesh.h>
#include <osk/types.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct OskFxTrimList { /* one submesh; vertices == 0: draw it as it is */
    u32 vertex_first, vertices, index_first, indices;
    f32 edge; /* no opacity where the cosine of the view angle is below it (above it if `beyond`) */
    u32 beyond;
} OskFxTrimList;

typedef struct OskFxTrim {
    u32 bytes; /* of the whole block */
    u32 submeshes, vertices; /* OskFxTrimList list[submeshes], then the vertices, then the indices */
} OskFxTrim;

static inline const OskFxTrimList *osk_fx_trim_list(const OskFxTrim *t, u32 sub) {
    const OskFxTrimList *l = (const OskFxTrimList *)(t + 1) + sub;
    return sub < t->submeshes && l->vertices ? l : NULL;
}

/* From a whole, valid OSKM payload in cached memory: what osk_fx_trim needs of its vertices, or NULL when no submesh can
 * have such parts (free() it). IO thread. */
OskFxTrim *osk_fx_trim_build(const void *payload, u32 size);

/* The triangles of `l` that can be seen from `eye` (the mesh's own space) into out[l->indices]; returns the number of
 * indices. */
u32 osk_fx_trim(const OskFxTrim *t, const OskFxTrimList *l, const f32 eye[3], u16 *out);

#ifdef __cplusplus
}
#endif

#endif
