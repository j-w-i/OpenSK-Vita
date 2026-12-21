/* The map's places (map.osk, osk/map.h), which of them have been discovered, and the player's own marker. */
#include "ui/menu_art.h"
#include "ui/ui_internal.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "platform/file.h"

#define MAX_MARKERS 768
#define MAX_CHILDREN 64
#define DISCOVER_RADIUS 3000.f

static struct {
    u32 world, n, nchild;
    OskUiMarker m[MAX_MARKERS];
    u32 child[MAX_CHILDREN];
    u32 saved[MAX_MARKERS], nsaved; /* a loaded save's places that are not in map.osk */
    f32 mark[3];
    int marked;
    /* discovery scan cache: the 768-marker walk (~70 KiB) runs again only after the player moved MOVE_RESCAN units, the
     * world changed, or the markers / their discovered state did */
    f32 scan_at[2];
    u32 scan_world;
    int scan_valid;
    int found; /* type of the place just discovered + 1, 0: none */
} M;
#define MOVE_RESCAN 128.f
static void scan_dirty(void) { M.scan_valid = 0; }

int osk_ui_set_map(const void *file, u32 size) {
    M.world = M.n = M.nchild = 0;
    scan_dirty();
    if (!file) return 0;
    const OskMapHeader *h = (const OskMapHeader *)file;
    if (size < sizeof *h || h->magic != OSK_MAP_MAGIC || h->version != OSK_MAP_VERSION || h->marker_count > MAX_MARKERS ||
        h->child_count > MAX_CHILDREN || size < sizeof *h + h->marker_count * sizeof(OskMapMarker) + h->child_count * 4u)
        return -1;
    const OskMapMarker *m = (const OskMapMarker *)(h + 1);
    M.world = h->world;
    M.n = h->marker_count;
    for (u32 i = 0; i < M.n; i++) M.m[i].at = m[i], M.m[i].discovered = 0;
    M.nchild = h->child_count;
    memcpy(M.child, m + M.n, M.nchild * 4u);
    return 0;
}

int osk_ui_map_load(const char *root) {
    OskFile f;
    char path[300];
    snprintf(path, sizeof path, "%smap.osk", root ? root : "ux0:data/opensk/");
    if (osk_file_open(&f, path) != OSK_OK && osk_file_open(&f, "ux0:data/opensk/map.osk") != OSK_OK) return -1;
    const u64 size = osk_file_size(&f);
    void *buf = size < (1u << 20) ? malloc((size_t)size) : NULL;
    const int r = buf && osk_file_read_at(&f, 0, buf, (size_t)size) == (s64)size ? osk_ui_set_map(buf, (u32)size) : -1;
    free(buf);
    osk_file_close(&f);
    if (r) OSK_LOGE("ui: %s does not fit this version: no places on the map (rebuild it with osk-map)", path);
    else OSK_LOGI("ui: %u places on the map", (unsigned)M.n);
    return r;
}

u32 ui_map_world(void) { return M.world ? M.world : 0x3Cu; }

int ui_map_covers(u32 world) {
    if (world && world == ui_map_world()) return 1;
    for (u32 i = 0; i < M.nchild; i++)
        if (M.child[i] == world) return 1;
    return 0;
}

void osk_ui_map_update(const f32 p[3], u32 world, int interior) {
    ui_fog_visit(world, p, interior);
    if (interior) return;
    if (M.scan_valid && M.scan_world == world) {
        const f32 mx = p[0] - M.scan_at[0], my = p[1] - M.scan_at[1];
        if (mx * mx + my * my < MOVE_RESCAN * MOVE_RESCAN) return;
    }
    M.scan_valid = 1;
    M.scan_world = world;
    M.scan_at[0] = p[0];
    M.scan_at[1] = p[1];
    for (u32 i = 0; i < M.n; i++) {
        OskUiMarker *m = &M.m[i];
        if (m->discovered || m->at.world != world) continue;
        const f32 dx = m->at.pos[0] - p[0], dy = m->at.pos[1] - p[1];
        if (dx * dx + dy * dy < DISCOVER_RADIUS * DISCOVER_RADIUS) {
            m->discovered = 1;
            M.found = m->at.type + 1;
            OSK_LOGI("ui: discovered %s", m->at.name);
        }
    }
}

int osk_ui_map_take_found(void) {
    const int f = M.found;
    M.found = 0;
    return f - 1;
}

u32 osk_ui_map_markers(const OskUiMarker **out) {
    *out = M.m;
    return M.n;
}

const OskUiMarker *osk_ui_map_nearest(const f32 p[3], u32 world, int discovered_only, f32 *dist) {
    const OskUiMarker *best = NULL;
    f32 bd = 1e30f;
    for (u32 i = 0; i < M.n; i++) {
        const OskUiMarker *m = &M.m[i];
        if (m->at.world != world || (discovered_only && !m->discovered)) continue;
        const f32 dx = m->at.pos[0] - p[0], dy = m->at.pos[1] - p[1], d = dx * dx + dy * dy;
        if (d < bd) bd = d, best = m;
    }
    if (dist) *dist = best ? sqrtf(bd) : 0.f;
    return best;
}

const f32 *osk_ui_map_mark(void) { return M.marked ? M.mark : NULL; }
void osk_ui_map_set_mark(const f32 *pos) {
    M.marked = pos != NULL;
    if (pos) memcpy(M.mark, pos, sizeof M.mark);
}

void osk_ui_map_discover(u32 ref) {
    for (u32 i = 0; i < M.n; i++) if (M.m[i].at.ref == ref) M.m[i].discovered = 1;
}

void osk_ui_map_reset_discovered(void) {
    ui_fog_reset();
    M.marked = 0;
    M.nsaved = 0;
    for (u32 i = 0; i < M.n; i++) M.m[i].discovered = 0;
    scan_dirty();
}

/* u32 count, the places' refs, the player's own marker (if any). */
void osk_ui_map_write_chunk(OskSaveWriter *w) {
    u32 room = 0, n = 0;
    u32 *ids = (u32 *)(void *)osk_save_begin(w, OSK_SAVE_CHUNK_MAP, 1, &room); /* payloads are 4-byte aligned */
    if (!ids) return;
    const u32 cap = room >= 16 ? (room - 16) / 4 : 0;
    for (u32 i = 0; i < M.n && n < cap; i++)
        if (M.m[i].discovered) ids[1 + n++] = M.m[i].at.ref;
    for (u32 i = 0; i < M.nsaved && n < cap; i++) ids[1 + n++] = M.saved[i];
    if (cap) ids[0] = n;
    if (cap && M.marked) memcpy(&ids[1 + n], M.mark, sizeof M.mark);
    osk_save_end(w, !cap ? 0 : 4 + n * 4 + (M.marked ? (u32)sizeof M.mark : 0));
    ui_fog_write(w);
}

void osk_ui_map_read_chunk(const OskSaveImage *img) {
    u32 size = 0;
    const u32 *ids = (const u32 *)osk_save_find(img, OSK_SAVE_CHUNK_MAP, &size, NULL);
    osk_ui_map_reset_discovered();
    ui_fog_read(img);
    if (!ids || size < 4) return;
    u32 n = ids[0];
    if (n > (size - 4) / 4) n = (size - 4) / 4;
    if (size >= 4 + n * 4 + sizeof M.mark) osk_ui_map_set_mark((const f32 *)&ids[1 + n]);
    for (u32 k = 1; k <= n; k++) {
        int found = 0;
        for (u32 i = 0; i < M.n; i++)
            if (M.m[i].at.ref == ids[k] || M.m[i].at.location == ids[k]) found = M.m[i].discovered = 1;
        if (!found && M.nsaved < MAX_MARKERS) M.saved[M.nsaved++] = ids[k];
    }
}
