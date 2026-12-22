/* gxmcheck: every different fault once, with where it was, and the table at the end. */
#include "gxc_internal.h"

#include <osk/mesh.h>
#include <stdarg.h>
#include <stdlib.h>

GxcDraw gxc_draw;
GxcOptions gxc_opt;
GxcStats gxc_st;

static const struct { const char *name, *key, *text; } k_kind[GXC_KIND_COUNT] = {
#define X(id, name, key, text) {name, key, text},
    GXC_KINDS(X)
#undef X
};

#define FAULTS 8192u /* different ones kept; a power of two */
typedef struct Fault {
    u64 key;
    u32 count;
    s16 submesh, material;
    u8 kind;
    char *mesh, *mat, *prog, *place, *text;
} Fault;
static Fault s_fault[FAULTS];
static u32 s_nfault, s_dropped, s_total[GXC_KIND_COUNT], s_distinct[GXC_KIND_COUNT];
static Fault *s_open; /* the one whose text comes next */
static char s_last[1024];

const char *gxc_kind_name(GxcKind k) { return (u32)k < GXC_KIND_COUNT ? k_kind[k].name : "?"; }
u32 gxc_faults(GxcKind k) { return s_total[k]; }
u32 gxc_distinct(GxcKind k) { return s_distinct[k]; }
const char *gxc_last_report(void) { return s_last; }
const GxcStats *gxc_stats(void) { return &gxc_st; }
u32 gxc_faults_total(void) {
    u32 n = 0;
    for (u32 i = 0; i < GXC_KIND_COUNT; i++) n += s_distinct[i];
    return n;
}

static void faults_reset(void) {
    for (u32 i = 0; i < FAULTS; i++) {
        Fault *f = &s_fault[i];
        free(f->mesh), free(f->mat), free(f->prog), free(f->place), free(f->text);
    }
    memset(s_fault, 0, sizeof s_fault);
    memset(s_total, 0, sizeof s_total);
    memset(s_distinct, 0, sizeof s_distinct);
    s_nfault = s_dropped = 0;
    s_open = NULL;
    s_last[0] = 0;
}

void gxc_draw_none(void) {
    memset(&gxc_draw, 0, sizeof gxc_draw);
    gxc_draw.submesh = gxc_draw.material = -1;
}

static u64 mix(u64 h, u64 v) {
    h = (h ^ v) * 0x9E3779B97F4A7C15ull;
    return h ^ (h >> 29);
}

int gxc_fault_new(GxcKind k, u64 detail) {
    s_total[k]++;
    u64 h = mix(0x51ED270Bu, (u64)k + 1u);
    for (const char *p = k_kind[k].key; *p; p++) {
        if (*p == 'P') h = mix(mix(h, (u64)(uintptr_t)gxc_draw.vgxp), (u64)(uintptr_t)gxc_draw.fgxp);
        else if (*p == 'M') h = mix(mix(h, gxc_draw.mesh_id), (u64)(s64)gxc_draw.submesh);
        else h = mix(h, detail);
    }
    if (!h) h = 1;
    u32 i = (u32)(h >> 20) & (FAULTS - 1u);
    for (; s_fault[i].key; i = (i + 1u) & (FAULTS - 1u))
        if (s_fault[i].key == h) {
            s_fault[i].count++;
            return 0;
        }
    if (s_nfault >= FAULTS * 3u / 4u) {
        s_dropped++;
        return 0;
    }
    s_nfault++;
    s_distinct[k]++;
    s_open = &s_fault[i];
    s_open->key = h;
    s_open->count = 1;
    s_open->kind = (u8)k;
    return 1;
}

static char *dup(const char *s) {
    const size_t n = strlen(s) + 1u;
    char *d = (char *)malloc(n);
    if (d) memcpy(d, s, n);
    return d;
}

static const char *const k_class[] = {"lit", "lit_nm", "foliage", "effect", "skin", "hair", "water", "sky", "lod", "facegen", "eye", "map_cloud"};

/* The mesh and its material, from the payload the draw's vertices lie in. */
static void describe(char *mesh, size_t nm, char *mat, size_t nt) {
    const GxcAlloc *a = gxc_draw.mesh;
    mesh[0] = mat[0] = 0;
    if (!a) return;
    if (a->payload == GXC_PAYLOAD_TERRAIN) {
        const s16 *g = (const s16 *)(const void *)(a->ptr + 12);
        snprintf(mesh, nm, "terrain cell %d,%d", g[0], g[1]);
        return;
    }
    if (a->payload != GXC_PAYLOAD_MESH) {
        snprintf(mesh, nm, "built-in (%u bytes)", a->size);
        return;
    }
    const OskMeshHeader *h = (const OskMeshHeader *)(const void *)a->ptr;
    if (gxc_opt.mesh_name) gxc_opt.mesh_name(a->ptr, a->size, mesh, nm);
    if (!mesh[0])
        snprintf(mesh, nm, "mesh %016llx (%u vertices, %u submeshes)", (unsigned long long)a->id, (unsigned)h->vertex_count,
                 (unsigned)h->submesh_count);
    if (gxc_draw.submesh < 0 || gxc_draw.material < 0 || gxc_draw.material >= h->material_count) return;
    OskMaterial m;
    memcpy(&m, a->ptr + h->material_offset + (u32)gxc_draw.material * sizeof m, sizeof m);
    snprintf(mat, nt, "%d (%s, diffuse %016llx, flags %x)", gxc_draw.material,
             m.shader_class < sizeof k_class / sizeof *k_class ? k_class[m.shader_class] : "?", (unsigned long long)m.diffuse_key,
             (unsigned)m.flags);
}

void gxc_fault_text(const char *fmt, ...) {
    Fault *f = s_open;
    if (!f) return;
    s_open = NULL;
    char text[512], mesh[200], mat[120], prog[112] = "", place[200] = "";
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    describe(mesh, sizeof mesh, mat, sizeof mat);
    if (gxc_draw.vgxp || gxc_draw.fgxp)
        snprintf(prog, sizeof prog, "%s + %s", gxc_draw.vgxp ? gxc_draw.vgxp->name : "none", gxc_draw.fgxp ? gxc_draw.fgxp->name : "none");
    if (gxc_opt.place) gxc_opt.place(place, sizeof place);
    else snprintf(place, sizeof place, "frame %u", (unsigned)gxc_frame_now());
    f->mesh = dup(mesh), f->mat = dup(mat), f->prog = dup(prog), f->place = dup(place), f->text = dup(text);
    f->submesh = (s16)gxc_draw.submesh;
    f->material = (s16)gxc_draw.material;
    int n = snprintf(s_last, sizeof s_last, "%s: %s", k_kind[f->kind].name, text);
#define ADD(...)                                                                                                           \
    do {                                                                                                                   \
        if (n > 0 && (size_t)n < sizeof s_last) n += snprintf(s_last + n, sizeof s_last - (size_t)n, __VA_ARGS__);          \
    } while (0)
    if (mesh[0]) ADD(" | %s", mesh);
    if (mesh[0] && gxc_draw.submesh >= 0) ADD(" submesh %d", gxc_draw.submesh);
    if (mat[0]) ADD(" | material %s", mat);
    if (prog[0]) ADD(" | %s", prog);
    if (place[0]) ADD(" | %s", place);
#undef ADD
    if (!gxc_opt.quiet) printf("gxmcheck: %s\n", s_last);
}

static int by_kind(const void *a, const void *b) {
    const Fault *x = *(Fault *const *)a, *y = *(Fault *const *)b;
    if (x->kind != y->kind) return x->kind < y->kind ? -1 : 1;
    if (x->count != y->count) return x->count > y->count ? -1 : 1;
    return x->key < y->key ? -1 : x->key > y->key;
}

static u32 sorted(const Fault **out) {
    u32 n = 0;
    for (u32 i = 0; i < FAULTS; i++)
        if (s_fault[i].key) out[n++] = &s_fault[i];
    qsort(out, n, sizeof *out, by_kind);
    return n;
}

static double mb(u64 bytes) { return (double)bytes / 1048576.0; }

void gxc_summary(FILE *f) {
    static const char *const k_mem[GXC_MEM_COUNT] = {"CDRAM", "main memory", "contiguous main memory"};
    static const char *const k_ring[3] = {"vertex ring", "fragment ring", "command ring (estimate)"};
    const GxcStats *s = &gxc_st;
    fprintf(f, "\ngxmcheck: %llu frames, %llu scenes, %llu draws, %llu indices; %u programs\n", (unsigned long long)s->frames,
            (unsigned long long)s->scenes, (unsigned long long)s->draws, (unsigned long long)s->indices, s->programs);
    if (s->draws)
        fprintf(f, "  wholly outside the view: %llu draws (%.1f%%)\n", (unsigned long long)s->draws_offscreen,
                100.0 * (double)s->draws_offscreen / (double)s->draws);
    for (u32 i = 0; i < GXC_MEM_COUNT; i++)
        if (s->mem[i].peak)
            fprintf(f, "  %s: peak %.1f of %.1f MB, refused %u\n", k_mem[i], mb(s->mem[i].peak), mb(s->mem[i].size), s->mem[i].refused);
    for (u32 i = 0;; i++) {
        const GxcBlock *b = gxc_block_at(i);
        if (!b) break;
        if (b->pieces) fprintf(f, "  pool %s: peak %.1f of %.1f MB in %u pieces\n", b->name, mb(b->peak), mb(b->size), b->count);
    }
    for (u32 i = 0; i < 3; i++)
        if (s->ring[i].size)
            fprintf(f, "  %s: %u KB, most in one scene %.1f KB, in flight %.1f KB, waits for the GPU %u\n", k_ring[i], s->ring[i].size >> 10,
                    s->ring[i].peak_scene / 1024.0, s->ring[i].peak_flight / 1024.0, s->ring[i].stalls);
    if (s->frame_ring.size)
        fprintf(f, "  frame ring: peak %.1f of %u KB, refused %u\n", s->frame_ring.peak / 1024.0, s->frame_ring.size >> 10, s->frame_ring.refused);
    fprintf(f, "  most scenes in flight: %u; pieces of memory that went with their pool: %u\n", s->in_flight_peak, s->left_with_pool);
    const u32 total = gxc_faults_total();
    if (!total) {
        fprintf(f, "gxmcheck: no faults\n");
        return;
    }
    fprintf(f, "\n%10s %10s  fault\n", "different", "times");
    for (u32 k = 0; k < GXC_KIND_COUNT; k++)
        if (s_total[k]) fprintf(f, "%10u %10u  %s: %s\n", s_distinct[k], s_total[k], k_kind[k].name, k_kind[k].text);
    if (s_dropped) fprintf(f, "%10s %10u  more, not kept apart (the list is full)\n", "", s_dropped);
    fprintf(f, "gxmcheck: %u different faults\n", total);
}

int gxc_write_faults(const char *path) {
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    static const Fault *list[FAULTS];
    const u32 n = sorted(list);
    fprintf(f, "kind\tcount\tmesh\tsubmesh\tmaterial\tprogram\tplace\ttext\tkey\n");
    for (u32 i = 0; i < n; i++) {
        const Fault *x = list[i];
        fprintf(f, "%s\t%u\t%s\t%d\t%s\t%s\t%s\t%s\t%s\n", k_kind[x->kind].name, x->count, x->mesh ? x->mesh : "", x->submesh, x->mat ? x->mat : "",
                x->prog ? x->prog : "", x->place ? x->place : "", x->text ? x->text : "", k_kind[x->kind].key);
    }
    return fclose(f) == 0 ? (int)n : -1;
}

void gxc_reset(const GxcOptions *opt) {
    static const GxcOptions k_default = {.gpu_lag = -1};
    gxc_opt = opt ? *opt : k_default;
    if (!gxc_opt.cdram_kb) gxc_opt.cdram_kb = 110u << 10;
    if (!gxc_opt.main_kb) gxc_opt.main_kb = 365u << 10;
    if (!gxc_opt.phycont_kb) gxc_opt.phycont_kb = 26u << 10;
    gxc_draw_none();
    faults_reset();
    gxc_gxm_reset();
    gxc_check_reset();
    gxc_memory_reset();
    gxc_kernel_reset();
    memset(&gxc_st, 0, sizeof gxc_st);
    gxc_st.mem[GXC_MEM_CDRAM].size = gxc_opt.cdram_kb << 10;
    gxc_st.mem[GXC_MEM_MAIN].size = gxc_opt.main_kb << 10;
    gxc_st.mem[GXC_MEM_PHYCONT].size = gxc_opt.phycont_kb << 10;
    gxc_programs_load();
    gxc_st.programs = gxc_program_count();
}

void gxc_check_leaks(void) {
    gxc_draw_none();
    gxc_gxm_leaks();
    gxc_memory_leaks();
}

void gxc_note_renderer_error(const char *text) {
    u64 h = 0; /* numbers and addresses differ from time to time: one report for the same sentence */
    for (const char *p = text; *p; p++)
        if (!((*p >= '0' && *p <= '9') || (*p >= 'A' && *p <= 'F'))) h = mix(h, (u8)*p);
    char line[256];
    snprintf(line, sizeof line, "%s", text);
    line[strcspn(line, "\r\n")] = 0;
    GXC_FAULT(RENDERER, h, "%s", line);
}
