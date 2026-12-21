/* OSFG: what a placed model with a behaviour graph looks like while something happens to it, contract v1. CONTRACT FILE.
 *
 * A forge at rest has glowing coals and a few sparks. When the smith works the bellows, the graph of the model plays
 * another sequence of the NIF: flames come up, sparks fly, and it goes back to rest at the sequence's end. Magic barriers,
 * standing stones, word walls and altars work the same way, on a script's PlayAnimation.
 *
 * The placed mesh (meshes.osk) and its particle set (particles.osk) are the resting state. fxstates.osk, built by
 * osk-fxstates, holds for each model with such a graph:
 *   - its graph, in one table of all (key OSK_FXG_KEY_PATH, type OSK_ASSET_RECORDS), read once: nothing is to be read from
 *     the card when a lever is pulled;
 *   - an OSKM mesh for each state that looks different: key osk_path_key("<model>.nif#<sequence>"), lower case. It has only
 *     the shapes that change, and is drawn on top of the resting model; with OSK_FXST_WHOLE it has all of them (something
 *     seen at rest changes) and is drawn instead of it.
 * particles.osk holds under the same key the particle systems the state adds (OSK_FXST_PARTICLES: all of the state's). Engine: engine/app/fx_states.c.
 *
 * Table: OskFxTable, OskFxTableRow[count] sorted by mesh key, graphs. A graph (little-endian, 8-aligned): OskFxGraph, OskFxMachine[machine_count], OskFxState[state_count], OskFxLink[link_count]. */
#ifndef OSK_FX_STATES_H
#define OSK_FX_STATES_H

#include <osk/hash.h>
#include <osk/pak.h>
#include <osk/types.h>

#define OSK_FXG_MAGIC OSK_FOURCC('O', 'S', 'F', 'G')
#define OSK_FXG_TABLE_MAGIC OSK_FOURCC('O', 'S', 'F', 'T')
#define OSK_FXG_VERSION 1
#define OSK_FXG_KEY_PATH "osk/fxstates.graphs"
#define OSK_FXG_MACHINES 16 /* most machines of one model */

typedef struct OskFxTable {
    u32 magic, version, count, reserved;
} OskFxTable;
typedef struct OskFxTableRow {
    u64 mesh;                  /* osk_path_key of the placed model */
    u32 offset, size;          /* of its graph, from the table's start */
} OskFxTableRow;
OSK_STATIC_ASSERT(sizeof(OskFxTable) == 16 && sizeof(OskFxTableRow) == 16, "OskFxTable size");

typedef struct OskFxGraph {
    u32 magic;
    u16 version, machine_count;
    u16 state_count, link_count;
    u32 reserved;
} OskFxGraph; /* 16 B */
OSK_STATIC_ASSERT(sizeof(OskFxGraph) == 16, "OskFxGraph size");

typedef struct OskFxMachine { /* they run side by side: each hears every event */
    u16 state_first, state_count;
    u16 rest;                  /* the state it is in when the model appears (index into states) */
    u16 link_first, link_count; /* heard in every state */
    u16 reserved;
} OskFxMachine; /* 12 B */
OSK_STATIC_ASSERT(sizeof(OskFxMachine) == 12, "OskFxMachine size");

enum {
    OSK_FXST_WHOLE = 1u << 0, /* the state's model stands in for the resting one */
    OSK_FXST_LOOP = 1u << 1,  /* the sequence never ends by itself */
    OSK_FXST_PARTICLES = 1u << 2 /* its particles stand in for the resting ones (some of those end or change) */
};
typedef struct OskFxState {
    u64 model;                 /* key of its mesh and particles; 0 = looks as at rest */
    u64 name;                  /* osk_path_key of the sequence's name (PlayGamebryoAnimation names it) */
    f32 seconds;               /* of the sequence */
    u16 flags;                 /* OSK_FXST_* */
    u16 link_first, link_count;
    u16 end;                   /* the state after its end (index into states), 0xFFFF = it stays */
    u32 reserved;
} OskFxState; /* 32 B */
OSK_STATIC_ASSERT(sizeof(OskFxState) == 32, "OskFxState size");

typedef struct OskFxLink {
    u64 event;                 /* osk_path_key of the event's name */
    u16 to;                    /* index into states */
    u16 reserved[3];
} OskFxLink; /* 16 B */
OSK_STATIC_ASSERT(sizeof(OskFxLink) == 16, "OskFxLink size");

static inline const OskFxMachine *osk_fxg_machines(const OskFxGraph *g) { return (const OskFxMachine *)(g + 1); }
static inline const OskFxState *osk_fxg_states(const OskFxGraph *g) {
    /* 8-aligned: an odd number of machines is followed by 4 bytes */
    return (const OskFxState *)((const u8 *)(g + 1) + (((u32)g->machine_count * (u32)sizeof(OskFxMachine) + 7u) & ~7u));
}
static inline const OskFxLink *osk_fxg_links(const OskFxGraph *g) { return (const OskFxLink *)(osk_fxg_states(g) + g->state_count); }

/* The record if it is whole, NULL otherwise. */
static inline const OskFxGraph *osk_fxg_bind(const void *mem, u32 size) {
    const OskFxGraph *g = (const OskFxGraph *)mem;
    if (!g || size < sizeof *g || g->magic != OSK_FXG_MAGIC || g->version != OSK_FXG_VERSION || !g->machine_count ||
        g->machine_count > OSK_FXG_MACHINES || !g->state_count)
        return NULL;
    const OskFxMachine *m = osk_fxg_machines(g);
    const OskFxState *s = osk_fxg_states(g);
    const OskFxLink *l = osk_fxg_links(g);
    if ((const u8 *)(l + g->link_count) > (const u8 *)mem + size) return NULL;
    for (u32 i = 0; i < g->machine_count; i++)
        if (m[i].state_first + m[i].state_count > g->state_count || m[i].rest >= g->state_count || m[i].link_first + m[i].link_count > g->link_count)
            return NULL;
    for (u32 i = 0; i < g->state_count; i++)
        if (s[i].link_first + s[i].link_count > g->link_count || (s[i].end != 0xFFFFu && s[i].end >= g->state_count)) return NULL;
    for (u32 i = 0; i < g->link_count; i++)
        if (l[i].to >= g->state_count) return NULL;
    return g;
}

/* The graph of a placed model, NULL = none (or a damaged table). */
static inline const OskFxGraph *osk_fxg_find(const void *table, u32 size, u64 mesh) {
    const OskFxTable *t = (const OskFxTable *)table;
    if (!t || size < sizeof *t || t->magic != OSK_FXG_TABLE_MAGIC || t->version != OSK_FXG_VERSION ||
        t->count > (size - sizeof *t) / sizeof(OskFxTableRow))
        return NULL;
    const OskFxTableRow *r = (const OskFxTableRow *)(t + 1);
    u32 lo = 0, hi = t->count;
    while (lo < hi) {
        const u32 mid = (lo + hi) / 2u;
        if (r[mid].mesh < mesh) lo = mid + 1u;
        else hi = mid;
    }
    if (lo == t->count || r[lo].mesh != mesh || (r[lo].offset & 7u) || r[lo].offset > size || r[lo].size > size - r[lo].offset) return NULL;
    return osk_fxg_bind((const u8 *)table + r[lo].offset, r[lo].size);
}

#endif
