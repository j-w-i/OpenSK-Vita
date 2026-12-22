/* gxmcheck: memory blocks, the pieces the renderer hands out of them, and memory that is good for one frame. */
#include "gxc_internal.h"

#include <osk/mesh.h>
#include <osk/texture.h>
#include <osk/world.h>
#include <stdlib.h>
#ifdef _WIN32
#include <malloc.h>
#else
#include <sys/mman.h>
#endif

#define BLOCKS 64u
#define UNIT 16u /* bytes per bit: pieces start on 16 B */
#define RECORDS 65535u

static GxcBlock s_block[BLOCKS];
static u32 s_nblock, s_hit;
static SceUID s_next_uid;
static u32 s_gpu_next[GXC_MEM_COUNT];
static u32 s_cdram_reserved; /* sceGxm's own: the parameter buffer */

static GxcAlloc s_rec[RECORDS + 1u];
static u32 s_rec_free[RECORDS + 1u], s_nfree, s_nrec, s_gen;

/* pieces of the frame ring, in the order they were handed out (addresses rise within a frame) */
#define FRAME_PIECES 16384u
static struct { u8 *p; u32 size; } s_piece[FRAME_PIECES];
static u32 s_npiece, s_piece_frame, s_frame, s_epoch;

static void *pages_get(size_t n) {
#ifdef _WIN32
    void *p = _aligned_malloc(n, 65536);
    if (p) memset(p, 0, n);
    return p;
#else
    void *p = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    return p == MAP_FAILED ? NULL : p;
#endif
}
static void pages_free(void *p, size_t n) {
    if (!p) return;
#ifdef _WIN32
    (void)n;
    _aligned_free(p);
#else
    munmap(p, n);
#endif
}

u32 gxc_frame_now(void) { return s_frame; }
u32 gxc_frame_epoch(void) { return s_epoch; }

/* ---- records ---------------------------------------------------------------------------------------------------------- */

static GxcAlloc *rec_get(u8 *p, u32 size, u32 block) {
    u32 i = s_nfree ? s_rec_free[--s_nfree] : s_nrec < RECORDS ? ++s_nrec : 0;
    if (!i) return NULL;
    GxcAlloc *a = &s_rec[i];
    memset(a, 0, sizeof *a);
    a->ptr = p;
    a->size = size;
    a->gen = ++s_gen;
    a->live = 1;
    a->block = (u8)block;
    a->born = s_frame;
    a->last_scene = gxc_scene_done();
    return a;
}

static u32 s_free_serial;
u32 gxc_free_serial(void) { return s_free_serial; }
static void rec_put(GxcAlloc *a) {
    s_free_serial++;
    a->live = 0;
    s_rec_free[s_nfree++] = (u32)(a - s_rec);
}

static void block_bits_free(GxcBlock *b) {
    const size_t units = b->size / UNIT;
    pages_free(b->start, units * sizeof *b->start);
    for (u32 l = 0; l < 3; l++) free(b->bits[l]);
    b->start = NULL;
    memset(b->bits, 0, sizeof b->bits);
}

static int block_bits_make(GxcBlock *b) {
    const size_t units = b->size / UNIT;
    b->start = (u16 *)pages_get(units * sizeof *b->start);
    size_t n = units;
    for (u32 l = 0; l < 3; l++) {
        n = (n + 63u) / 64u;
        b->bits[l] = (u64 *)calloc(n + 1u, 8);
    }
    return b->start && b->bits[0] && b->bits[1] && b->bits[2];
}

static void bit_set(GxcBlock *b, u32 u) {
    for (u32 l = 0; l < 3; l++, u >>= 6) b->bits[l][u >> 6] |= 1ull << (u & 63u);
}
static void bit_clear(GxcBlock *b, u32 u) {
    for (u32 l = 0; l < 3; l++, u >>= 6) {
        b->bits[l][u >> 6] &= ~(1ull << (u & 63u));
        if (b->bits[l][u >> 6]) return;
    }
}
/* the last set bit at or before u, ~0u = none */
static u32 bit_before(const GxcBlock *b, u32 u) {
    u32 at = u;
    for (u32 l = 0; l < 3; l++) {
        const u32 w = at >> 6;
        const u64 m = b->bits[l][w] & (~0ull >> (63u - (at & 63u)));
        if (m) {
            at = (w << 6) | (63u - (u32)__builtin_clzll(m));
            while (l--) at = (at << 6) | (63u - (u32)__builtin_clzll(b->bits[l][at]));
            return at;
        }
        if (!w) return ~0u;
        at = w - 1u;
        if (l == 2) { /* a block of up to 64 MB per word: walk the last level */
            for (u32 k = w; k--;)
                if (b->bits[2][k]) {
                    at = (k << 6) | (63u - (u32)__builtin_clzll(b->bits[2][k]));
                    for (u32 j = 2; j--;) at = (at << 6) | (63u - (u32)__builtin_clzll(b->bits[j][at]));
                    return at;
                }
            return ~0u;
        }
    }
    return ~0u;
}

/* ---- blocks ------------------------------------------------------------------------------------------------------------ */

GxcBlock *gxc_block_at(u32 i) { return i < s_nblock ? &s_block[i] : NULL; }

GxcBlock *gxc_block_of(const void *p) {
    const uintptr_t a = (uintptr_t)p;
    if (s_hit < s_nblock) {
        GxcBlock *b = &s_block[s_hit];
        if (b->live && a - (uintptr_t)b->base < b->size) return b;
    }
    for (u32 i = 0; i < s_nblock; i++) {
        GxcBlock *b = &s_block[i];
        if (b->live && a - (uintptr_t)b->base < b->size) {
            s_hit = i;
            return b;
        }
    }
    return NULL;
}

u32 gxc_gpu_address(const void *p) {
    const GxcBlock *b = gxc_block_of(p);
    return b ? b->gpu + (u32)((const u8 *)p - b->base) : 0;
}

void *gxc_cpu_address(u32 gpu) {
    for (u32 i = 0; i < s_nblock; i++) {
        GxcBlock *b = &s_block[i];
        if (b->live && gpu - b->gpu < b->size) return b->base + (gpu - b->gpu);
    }
    return NULL;
}

static int pool_of(u32 type) {
    switch (type) {
    case SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW:
    case SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_R:
    case SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_L1WBWA_RW: return GXC_MEM_CDRAM;
    case SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_PHYCONT_RW:
    case SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_PHYCONT_NC_RW: return GXC_MEM_PHYCONT;
    default: return GXC_MEM_MAIN;
    }
}

u32 gxc_free_kb(int pool) {
    const GxcMemStat *m = &gxc_st.mem[pool];
    const u32 used = m->used + (pool == GXC_MEM_CDRAM ? s_cdram_reserved : 0);
    return m->size > used ? (m->size - used) >> 10 : 0;
}

void gxc_reserve_cdram(u32 bytes) {
    s_cdram_reserved = bytes;
    GxcMemStat *m = &gxc_st.mem[GXC_MEM_CDRAM];
    if (m->used + bytes > m->peak) m->peak = m->used + bytes;
}

SceUID sceKernelAllocMemBlock(const char *name, SceKernelMemBlockType type, SceSize size, SceKernelAllocMemBlockOpt *opt) {
    (void)opt;
    const int pool = pool_of(type);
    const u32 gran = pool == GXC_MEM_CDRAM ? 256u << 10 : pool == GXC_MEM_PHYCONT ? 1u << 20 : 4096u;
    if (!size || size % gran) {
        GXC_FAULT(MISALIGNED, type, "sceKernelAllocMemBlock(%s): %u bytes is no multiple of %u KB", name, (unsigned)size, gran >> 10);
        return (SceUID)0x80024105; /* SCE_KERNEL_ERROR_INVALID_MEMBLOCK_SIZE's family: refused */
    }
    GxcMemStat *m = &gxc_st.mem[pool];
    if (size > gxc_free_kb(pool) * 1024u) { /* the renderer has ways around it (a smaller pool): counted, no fault */
        m->refused++;
        return (SceUID)0x80020400;
    }
    u32 i = 0;
    while (i < s_nblock && s_block[i].live) i++;
    if (i == BLOCKS) return (SceUID)0x80020400;
    if (i == s_nblock) s_nblock++;
    GxcBlock *b = &s_block[i];
    memset(b, 0, sizeof *b);
    b->base = (u8 *)pages_get(size);
    if (!b->base) return (SceUID)0x80020400;
    b->uid = ++s_next_uid;
    b->size = size;
    b->type = type;
    b->live = 1;
    b->pool = (u8)pool;
    b->gpu = s_gpu_next[pool];
    s_gpu_next[pool] += size;
    snprintf(b->name, sizeof b->name, "%s", name);
    m->used += size;
    m->allocs++;
    const u32 used = m->used + (pool == GXC_MEM_CDRAM ? s_cdram_reserved : 0);
    if (used > m->peak) m->peak = used;
    b->whole = rec_get(b->base, size, i);
    return b->uid;
}

static GxcBlock *block_uid(SceUID uid) {
    for (u32 i = 0; i < s_nblock; i++)
        if (s_block[i].live && s_block[i].uid == uid) return &s_block[i];
    return NULL;
}

int sceKernelGetMemBlockBase(SceUID uid, void **base) {
    GxcBlock *b = block_uid(uid);
    if (!b) return (int)0x80020401;
    *base = b->base;
    return 0;
}

/* reports about a piece of memory instead of a draw */
static GxcDraw about(const GxcAlloc *a) {
    const GxcDraw keep = gxc_draw;
    gxc_draw_none();
    if (a->payload == GXC_PAYLOAD_MESH || a->payload == GXC_PAYLOAD_TERRAIN) gxc_draw.mesh = a, gxc_draw.mesh_id = a->id;
    return keep;
}

static void in_use(const GxcAlloc *a, const char *what, const char *name) {
    if (gxc_scene_reached(gxc_scene_done(), a->last_scene)) return;
    const GxcDraw keep = about(a);
    GXC_FAULT(FREED_IN_USE, gxc_hash(name, (u32)strlen(name)) ^ a->payload, "%s %s (%u bytes, frame %u) while scene %u, %u behind, uses it",
              what, name, a->size, a->born, a->last_scene, a->last_scene - gxc_scene_done());
    gxc_draw = keep;
}

static void block_in_use(GxcBlock *b, const char *what) {
    in_use(b->whole, what, b->name);
    if (!b->pieces) return;
    for (u32 u = b->size / UNIT - 1u; (u = bit_before(b, u)) != ~0u;) {
        in_use(&s_rec[b->start[u]], what, b->name);
        if (!u--) break;
    }
}

int sceKernelFreeMemBlock(SceUID uid) {
    GxcBlock *b = block_uid(uid);
    if (!b) {
        GXC_FAULT(BAD_VALUE, 1, "sceKernelFreeMemBlock(%d): no such block", uid);
        return (int)0x80020401;
    }
    if (b->mapped)
        GXC_FAULT(FREED_IN_USE, 2, "memory block %s is released while it is still mapped for the GPU", b->name);
    if (b->pieces) {
        for (u32 u = b->size / UNIT - 1u; (u = bit_before(b, u)) != ~0u;) {
            GxcAlloc *a = &s_rec[b->start[u]];
            gxc_payload_parse(a);
            if (a->payload == GXC_PAYLOAD_OTHER) {
                gxc_st.left_with_pool++; /* the renderer's own: rings, pages, built-in shapes */
            } else { /* what the game made must be gone */
                static const char *const k_what[] = {"memory", "a mesh", "terrain", "a texture", "memory"};
                const GxcDraw keep = about(a);
                GXC_FAULT(NEVER_RELEASED, a->payload, "%s in %s (%u bytes, made in frame %u)", k_what[a->payload], b->name, a->size, a->born);
                gxc_draw = keep;
            }
            rec_put(a);
            if (!u--) break;
        }
        block_bits_free(b);
    }
    rec_put(b->whole);
    pages_free(b->base, b->size);
    gxc_st.mem[b->pool].used -= b->size;
    b->live = 0;
    b->pieces = 0;
    return 0;
}

int sceGxmMapMemory(void *base, SceSize size, SceGxmMemoryAttribFlags attr) {
    GxcBlock *b = gxc_block_of(base);
    if (!base || !size || !attr) {
        GXC_FAULT(BAD_VALUE, 2, "sceGxmMapMemory(%p, %u, %u)", base, (unsigned)size, (unsigned)attr);
        return SCE_GXM_ERROR_INVALID_VALUE;
    }
    if (!b || base != b->base || size > b->size || (size & 4095u)) {
        GXC_FAULT(MISALIGNED, 2, "sceGxmMapMemory: %u bytes at %p are not a memory block (4 KB pages)", (unsigned)size, base);
        return SCE_GXM_ERROR_INVALID_ALIGNMENT;
    }
    if (b->mapped) {
        GXC_FAULT(BAD_VALUE, 3, "sceGxmMapMemory: %s is mapped already", b->name);
        return SCE_GXM_ERROR_INVALID_VALUE;
    }
    b->mapped = 1;
    b->map_size = size;
    return 0;
}

int sceGxmUnmapMemory(void *base) {
    GxcBlock *b = gxc_block_of(base);
    if (!b || base != b->base || !b->mapped) {
        GXC_FAULT(BAD_VALUE, 4, "sceGxmUnmapMemory(%p): not mapped", base);
        return SCE_GXM_ERROR_INVALID_POINTER;
    }
    block_in_use(b, "unmaps");
    b->mapped = 0;
    return 0;
}

static int usse_map(void *base, SceSize size, unsigned int *offset, u8 kind) {
    GxcBlock *b = gxc_block_of(base);
    if (!b || base != b->base || size > b->size || !offset) {
        GXC_FAULT(BAD_VALUE, 5, "USSE memory: %u bytes at %p are not a memory block", (unsigned)size, base);
        return SCE_GXM_ERROR_INVALID_POINTER;
    }
    b->usse = kind;
    b->map_size = size;
    b->mapped = 1;
    *offset = kind << 20;
    return 0;
}
static int usse_unmap(void *base, u8 kind) {
    GxcBlock *b = gxc_block_of(base);
    if (!b || b->usse != kind) {
        GXC_FAULT(BAD_VALUE, 6, "USSE memory at %p is not mapped", base);
        return SCE_GXM_ERROR_INVALID_POINTER;
    }
    block_in_use(b, "unmaps");
    b->usse = 0;
    b->mapped = 0;
    return 0;
}
int sceGxmMapVertexUsseMemory(void *base, SceSize size, unsigned int *offset) { return usse_map(base, size, offset, 1); }
int sceGxmUnmapVertexUsseMemory(void *base) { return usse_unmap(base, 1); }
int sceGxmMapFragmentUsseMemory(void *base, SceSize size, unsigned int *offset) { return usse_map(base, size, offset, 2); }
int sceGxmUnmapFragmentUsseMemory(void *base) { return usse_unmap(base, 2); }

/* ---- pieces ------------------------------------------------------------------------------------------------------------- */

void gxc_note_alloc(void *p, u32 size) {
    GxcBlock *b = gxc_block_of(p);
    if (!b) return;
    if (!b->pieces) {
        if (!block_bits_make(b)) return;
        b->pieces = 1;
    }
    const u32 u = (u32)((u8 *)p - b->base) / UNIT;
    if (b->start[u]) rec_put(&s_rec[b->start[u]]), bit_clear(b, u);
    GxcAlloc *a = rec_get((u8 *)p, size, (u32)(b - s_block));
    if (!a) {
        GXC_FAULT(BUDGET, 1, "more than %u pieces of GPU memory", RECORDS);
        b->start[u] = 0;
        return;
    }
    b->start[u] = (u16)(a - s_rec);
    bit_set(b, u);
    b->used += size;
    b->count++;
    if (b->used > b->peak) b->peak = b->used;
}

void gxc_note_free(void *p) {
    GxcBlock *b = gxc_block_of(p);
    if (!b || !b->pieces) return;
    const u32 u = (u32)((u8 *)p - b->base) / UNIT;
    if (!b->start[u]) {
        GXC_FAULT(BAD_VALUE, 7, "%s: %p is given back twice", b->name, p);
        return;
    }
    GxcAlloc *a = &s_rec[b->start[u]];
    if (!gxc_scene_reached(gxc_scene_done(), a->last_scene)) {
        static const char *const k_what[] = {"memory", "a mesh", "terrain", "a texture", "memory"};
        gxc_payload_parse(a);
        in_use(a, "gives back", k_what[a->payload]);
    }
    b->used -= a->size;
    b->count--;
    rec_put(a);
    b->start[u] = 0;
    bit_clear(b, u);
}

GxcAlloc *gxc_find_alloc(const void *p) {
    GxcBlock *b = gxc_block_of(p);
    if (!b || !b->mapped || b->usse) return NULL;
    if (!b->pieces) return (u32)((const u8 *)p - b->base) < b->map_size ? b->whole : NULL;
    const u32 u = bit_before(b, (u32)((const u8 *)p - b->base) / UNIT);
    if (u == ~0u) return NULL;
    GxcAlloc *a = &s_rec[b->start[u]];
    return (u32)((const u8 *)p - a->ptr) < a->size ? a : NULL;
}

void gxc_payload_parse(GxcAlloc *a) {
    if (a->payload) return;
    a->payload = GXC_PAYLOAD_OTHER;
    if (a->size < 128u) return;
    u32 magic;
    memcpy(&magic, a->ptr, 4);
    u32 head = 0;
    if (magic == OSK_MESH_MAGIC) a->payload = GXC_PAYLOAD_MESH, head = sizeof(OskMeshHeader);
    else if (magic == OSK_TERRAIN_MAGIC) a->payload = GXC_PAYLOAD_TERRAIN, head = sizeof(OskTerrainHeader);
    else if (magic == OSK_TEXTURE_MAGIC) a->payload = GXC_PAYLOAD_TEXTURE, head = sizeof(OskTextureHeader);
    if (head) a->id = gxc_hash(a->ptr, head) ^ a->size;
}

/* ---- memory for one frame ------------------------------------------------------------------------------------------------ */

void gxc_note_frame(u32 frame) {
    if (frame == s_frame) return;
    s_frame = frame;
    s_epoch++;
    gxc_st.frames++;
}

void gxc_note_frame_ring(u32 seg_size, int refused) {
    gxc_st.frame_ring.size = seg_size;
    if (refused) {
        gxc_st.frame_ring.refused++;
        GXC_FAULT(RING_OVERFLOW, 100, "the frame ring (%u KB a frame) is full, memory for a draw is refused", seg_size >> 10);
    }
}

void gxc_note_frame_alloc(void *p, u32 size, u32 frame) {
    gxc_note_frame(frame);
    if (frame != s_piece_frame || (s_npiece && (u8 *)p < s_piece[s_npiece - 1u].p)) s_npiece = 0, s_piece_frame = frame;
    if (s_npiece == FRAME_PIECES) return;
    s_piece[s_npiece].p = (u8 *)p;
    s_piece[s_npiece++].size = size;
    GxcAlloc *a = gxc_find_alloc(p);
    if (a) a->frame_ring = 1, a->payload = GXC_PAYLOAD_OTHER;
    const u32 used = (u32)((u8 *)p + size - s_piece[0].p);
    if (used > gxc_st.frame_ring.peak) gxc_st.frame_ring.peak = used;
    u32 *w = (u32 *)p;
    for (u32 i = 0; i < size / 4u; i++) w[i] = GXC_POISON;
}

/* the piece of this frame that holds p: bytes from p to its end, 0 = none */
static u32 frame_room(const u8 *p) {
    u32 lo = 0, hi = s_npiece;
    while (lo < hi) {
        const u32 mid = (lo + hi) / 2u;
        if (s_piece[mid].p <= p) lo = mid + 1u;
        else hi = mid;
    }
    if (!lo) return 0;
    const u32 off = (u32)(p - s_piece[lo - 1u].p);
    return off < s_piece[lo - 1u].size ? s_piece[lo - 1u].size - off : 0;
}

/* ---- resolve -------------------------------------------------------------------------------------------------------------- */

const char *gxc_alloc_text(const GxcAlloc *a, char *buf, size_t cap) {
    static const char *const k_what[] = {"memory", "mesh", "terrain", "texture", "memory"};
    snprintf(buf, cap, "%s of %u bytes in %s", a->frame_ring ? "frame ring" : k_what[a->payload], a->size, s_block[a->block].name);
    return buf;
}

GxcAlloc *gxc_resolve(const void *p, u32 need, const char *what, u32 *room) {
    const u64 where = (u64)what[0] << 8 | (u8)what[strlen(what) - 1u];
    *room = 0;
    GxcAlloc *a = gxc_find_alloc(p);
    if (!a) {
        const GxcBlock *b = gxc_block_of(p);
        if (!p) GXC_FAULT(UNMAPPED, where, "%s: NULL", what);
        else if (!b) GXC_FAULT(UNMAPPED, where, "%s: %p is not GPU memory", what, p);
        else if (!b->mapped || b->usse || !b->pieces) GXC_FAULT(UNMAPPED, where, "%s: %s is not mapped", what, b->name);
        else GXC_FAULT(FREED, where, "%s: nothing is there any more in %s", what, b->name);
        return NULL;
    }
    u32 r = (u32)(a->ptr + a->size - (const u8 *)p);
    if (a->frame_ring) {
        r = s_piece_frame == s_frame ? frame_room((const u8 *)p) : 0;
        if (!r) {
            GXC_FAULT(STALE_FRAME, where, "%s: frame memory that this frame (%u) did not hand out", what, s_frame);
            return NULL;
        }
    }
    *room = r;
    if (r < need) {
        char t[96];
        GXC_FAULT(PAST_END, where, "%s needs %u bytes, %u are left (%s)", what, need, r, gxc_alloc_text(a, t, sizeof t));
        return NULL;
    }
    return a;
}

u64 gxc_hash(const void *p, u32 size) {
    const u8 *s = (const u8 *)p;
    u64 a = 0x9E3779B97F4A7C15ull ^ size, b = 0xC2B2AE3D27D4EB4Full, c = 0x165667B19E3779F9ull, d = 0x27D4EB2F165667C5ull, w[4];
    for (; size >= 32u; size -= 32u, s += 32) {
        memcpy(w, s, 32);
        a = (a ^ w[0]) * 0x9FB21C651E98DF25ull, a ^= a >> 32;
        b = (b ^ w[1]) * 0xD6E8FEB86659FD93ull, b ^= b >> 32;
        c = (c ^ w[2]) * 0xA0761D6478BD642Full, c ^= c >> 32;
        d = (d ^ w[3]) * 0xE7037ED1A0B428DBull, d ^= d >> 32;
    }
    memset(w, 0, sizeof w);
    memcpy(w, s, size);
    a = ((a ^ w[0]) * 0x9FB21C651E98DF25ull) ^ ((b ^ w[1]) * 0xD6E8FEB86659FD93ull);
    c = ((c ^ w[2]) * 0xA0761D6478BD642Full) ^ ((d ^ w[3]) * 0xE7037ED1A0B428DBull);
    a = (a ^ (a >> 31) ^ c) * 0x9FB21C651E98DF25ull;
    return a ^ (a >> 32);
}

/* ---- start and end --------------------------------------------------------------------------------------------------------- */

void gxc_memory_reset(void) {
    for (u32 i = 0; i < s_nblock; i++) {
        GxcBlock *b = &s_block[i];
        if (!b->live) continue;
        if (b->pieces) block_bits_free(b);
        pages_free(b->base, b->size);
    }
    memset(s_block, 0, sizeof s_block);
    s_nblock = s_hit = s_nfree = s_nrec = 0;
    s_next_uid = 0x40010000;
    s_npiece = s_piece_frame = s_frame = 0;
    s_epoch++;
    s_cdram_reserved = 0;
    s_gpu_next[GXC_MEM_CDRAM] = 0x60000000u;
    s_gpu_next[GXC_MEM_MAIN] = 0x81000000u;
    s_gpu_next[GXC_MEM_PHYCONT] = 0xE0000000u;
}

void gxc_memory_leaks(void) {
    for (u32 i = 0; i < s_nblock; i++) {
        GxcBlock *b = &s_block[i];
        if (!b->live) continue;
        GXC_FAULT(NEVER_RELEASED, 1000u + i, "memory block %s (%u KB)", b->name, b->size >> 10);
    }
}
