#include "asset/pak.h"

#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "asset/asset_shim.h"
#include "asset/pak_internal.h"

static OskPak *g_mounts[OSK_PAK_MAX_MOUNTS];
static u32 g_mount_count;
/* Keep physical mount enumeration stable for the script loader. The player,
 * actors and wardrobe mount after the resource streamer starts. Their stock
 * tables must sit below every selected package even when they arrive last.
 * Later mounts still win within a group. No suffix comparisons per lookup. */
enum { BASE_PAK, MOD_PAK };
static OskPak *g_search[2][OSK_PAK_MAX_MOUNTS];
static u32 g_count[2];
static void register_mount(OskPak *pak) {
    size_t n=strlen(pak->path);
    unsigned group=n>=6&&!strcasecmp(pak->path+n-6,".osmod")?MOD_PAK:BASE_PAK;
    g_search[group][g_count[group]]=pak;
    ++g_count[group];
    g_mounts[g_mount_count++]=pak;
}
static void unregister_mount(OskPak *pak) {
    for(unsigned group=0;group<2;group++){
        OskPak **list=g_search[group];
        for(u32 j=0;j<g_count[group];j++)if(list[j]==pak){
            memmove(list+j,list+j+1,(g_count[group]-j-1)*sizeof(*list));
            list[--g_count[group]]=NULL;
            return;
        }
    }
}

/* Two bits per key in a filter of at least 8 bits per entry: about one lookup in 20 for an absent key still searches. */
static inline u64 seen_hash(u64 key) {
    key ^= key >> 31;
    key *= 0x9E3779B97F4A7C15ull;
    return key ^ (key >> 29);
}

OskPak *osk_pak_load(const char *path, int quiet) {
    OskShimFile f;
    if (oskshim_file_open(&f, path) != OSK_OK) {
        if (!quiet) OSK_LOGE("pak: cannot open %s", path);
        return NULL;
    }
    OskPakHeader h;
    s64 fsize = oskshim_file_size(&f);
    if (oskshim_file_read_at(&f, &h, sizeof h, 0) != (s64)sizeof h || h.magic != OSK_PAK_MAGIC ||
        h.version != OSK_PAK_VERSION || h.header_size != sizeof(OskPakHeader) ||
        fsize < 0 || h.toc_offset > (u64)fsize || (u64)h.entry_count * sizeof(OskPakEntry) > (u64)fsize - h.toc_offset) {
        OSK_LOGE("pak: bad header in %s", path);
        oskshim_file_close(&f);
        return NULL;
    }
    size_t plen = strlen(path);
    size_t toc_bytes = (size_t)h.entry_count * sizeof(OskPakEntry);
    u32 bits = 64u;
    while (bits < h.entry_count * 8u && bits < (1u << 24)) bits <<= 1;
    OskPak *p = (OskPak *)oskshim_alloc(sizeof(OskPak) + toc_bytes + bits / 8u + plen + 1); /* zeroed */
    if (!p) {
        oskshim_file_close(&f);
        return NULL;
    }
    p->file = f;
    p->header = h;
    p->entries = (OskPakEntry *)(p + 1);
    p->seen = (u32 *)((char *)p->entries + toc_bytes);
    p->seen_mask = bits - 1u;
    p->path = (char *)p->seen + bits / 8u;
    memcpy(p->path, path, plen + 1);
    p->refs = 1;
    if (toc_bytes && oskshim_file_read_at(&f, p->entries, (u32)toc_bytes, h.toc_offset) != (s64)toc_bytes) {
        OSK_LOGE("pak: TOC read failed in %s", path);
        oskshim_file_close(&f);
        oskshim_free(p);
        return NULL;
    }
    for (u32 i = 0; i < h.entry_count; i++) {
        const OskPakEntry *e = &p->entries[i];
        if ((i && e->key <= p->entries[i - 1].key) || e->offset > (u64)fsize || e->size > (u64)fsize - e->offset) {
            OSK_LOGE("pak: TOC entry %u unsorted/out of range in %s", i, path);
            oskshim_file_close(&f);
            oskshim_free(p);
            return NULL;
        }
        const u64 x = seen_hash(e->key);
        const u32 b0 = (u32)x & p->seen_mask, b1 = (u32)(x >> 32) & p->seen_mask;
        p->seen[b0 >> 5] |= 1u << (b0 & 31u);
        p->seen[b1 >> 5] |= 1u << (b1 & 31u);
    }
    return p;
}

void osk_pak_drop(OskPak *pak) {
    oskshim_file_close(&pak->file);
    oskshim_free(pak);
}

OskPak *osk_pak_mount(const char *path) {
    for (u32 i = 0; i < g_mount_count; i++)
        if (!strcmp(g_mounts[i]->path, path)) {
            g_mounts[i]->refs++;
            return g_mounts[i];
        }
    if (g_mount_count >= OSK_PAK_MAX_MOUNTS) {
        OSK_LOGE("pak: too many mounts (%u) for %s", g_mount_count, path);
        return NULL;
    }
    OskPak *p = osk_pak_ahead_take(path);
    if (!p) osk_pak_ahead_mine(path, p = osk_pak_load(path, 0));
    if (p) register_mount(p);
    return p;
}

void osk_pak_unmount(OskPak *pak) {
    if (!pak || (pak->refs && --pak->refs)) return;
    for (u32 i = 0; i < g_mount_count; i++) {
        if (g_mounts[i] != pak) continue;
        unregister_mount(pak);
        memmove(&g_mounts[i], &g_mounts[i + 1], (g_mount_count - i - 1) * sizeof(OskPak *));
        g_mount_count--;
        break;
    }
    osk_pak_drop(pak);
}

void osk_pak_unmount_all(void) {
    while (g_mount_count) {
        g_mounts[g_mount_count - 1]->refs = 0;
        osk_pak_unmount(g_mounts[g_mount_count - 1]);
    }
}

static const OskPakEntry *find_hashed(const OskPak *pak, u64 key, u64 x) {
    const u32 b0 = (u32)x & pak->seen_mask, b1 = (u32)(x >> 32) & pak->seen_mask;
    if (!(pak->seen[b0 >> 5] >> (b0 & 31u) & 1u) || !(pak->seen[b1 >> 5] >> (b1 & 31u) & 1u)) return NULL;
    u32 lo = 0, hi = pak->header.entry_count;
    const OskPakEntry *e = pak->entries;
    while (lo < hi) {
        u32 mid = lo + ((hi - lo) >> 1);
        if (e[mid].key < key) lo = mid + 1;
        else hi = mid;
    }
    return (lo < pak->header.entry_count && e[lo].key == key) ? &e[lo] : NULL;
}

const OskPakEntry *osk_pak_find(const OskPak *pak, u64 key) { return pak ? find_hashed(pak, key, seen_hash(key)) : NULL; }

const OskPakEntry *osk_assets_find(u64 key, OskPak **out_pak) {
    const u64 x = seen_hash(key);
    for(int group=MOD_PAK;group>=BASE_PAK;--group){
        for(u32 i=g_count[group];i-- > 0;){
            OskPak *pak=g_search[group][i];
            const OskPakEntry *e=find_hashed(pak,key,x);
            if(e){
                if(out_pak)*out_pak=pak;
                return e;
            }
        }
    }
    if (out_pak) *out_pak = NULL;
    return NULL;
}

u32 osk_pak_entry_count(const OskPak *pak) { return pak ? pak->header.entry_count : 0; }
const OskPakEntry *osk_pak_entries(const OskPak *pak) { return pak ? pak->entries : NULL; }
u32 osk_pak_build_id(const OskPak *pak) { return pak ? pak->header.build_id : 0; }
const char *osk_pak_path(const OskPak *pak) { return pak ? pak->path : NULL; }
u32 osk_pak_mount_count(void) { return g_mount_count; }
OskPak *osk_pak_mounted(u32 i) { return i < g_mount_count ? g_mounts[i] : NULL; }

s64 osk_pak_read_sync(const OskPak *pak, const OskPakEntry *e, u32 offset, void *dst, u32 size) {
    if (!pak || !e || (u64)offset + size > e->size) return OSK_ERR_GENERIC;
    if (e->flags & OSK_PAK_F_LZ4) return OSK_ERR_UNSUPPORTED;
    OskPak *p = (OskPak *)pak;
    atomic_fetch_add(&p->ram_users, 1u);
    const u8 *ram = atomic_load(&p->ram);
    if (ram) memcpy(dst, ram + e->offset + offset, size);
    atomic_fetch_sub(&p->ram_users, 1u);
    return ram ? (s64)size : oskshim_file_read_at(&p->file, dst, size, e->offset + offset);
}

void *osk_pak_read_new(OskPak *pak, const OskPakEntry *e) {
    if (!pak || !e) return NULL;
    void *p = osk_pak_ahead_entry(pak, e->key);
    if (p) return p;
    p = malloc(e->size ? e->size : 1u);
    if (p && osk_pak_read_sync(pak, e, 0, p, e->size) != (s64)e->size) {
        free(p);
        p = NULL;
    }
    return p;
}
