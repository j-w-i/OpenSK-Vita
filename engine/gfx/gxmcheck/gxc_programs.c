/* gxmcheck: the shader programs, from the table program_table.py makes of the Cg sources (or of a Vita build's GXPs), and
 * the functions that ask a program what it reads. Stands in for the generated osk_shaders.c as well. */
#include "gxc_internal.h"

#include <stdlib.h>

#include "shaders/embed_shaders.h"

extern const char *const gxc_program_table[]; /* generated, ends with 0 */

#define PROGRAMS 1024u
static SceGxmProgram s_prog[PROGRAMS];
static OskShaderBlob s_blob[PROGRAMS + 1u];
static u32 s_nprog;
static char *s_name[PROGRAMS * 8u]; /* names of programs and parameters, once each */
static u32 s_nname;
static char s_varying[32][16];
static u32 s_nvarying;

u32 gxc_program_count(void) { return s_nprog; }
const char *gxc_varying_name(u32 bit) { return bit < s_nvarying ? s_varying[bit] : "?"; }

static const char *name_keep(const char *s) {
    for (u32 i = 0; i < s_nname; i++)
        if (!strcmp(s_name[i], s)) return s_name[i];
    if (s_nname == sizeof s_name / sizeof *s_name) return "?";
    const size_t n = strlen(s) + 1u;
    char *d = (char *)malloc(n);
    if (!d) return "?";
    memcpy(d, s, n);
    return s_name[s_nname++] = d;
}

static u32 varying_bit(const char *s) {
    for (u32 i = 0; i < s_nvarying; i++)
        if (!strcmp(s_varying[i], s)) return 1u << i;
    if (s_nvarying == 32u) return 0;
    snprintf(s_varying[s_nvarying], sizeof s_varying[0], "%s", s);
    return 1u << s_nvarying++;
}

static int type_id(const char *s) {
    static const char *const k[] = {"f32", "f16", "c10", "u32", "s32", "u16", "s16", "u8", "s8"};
    for (int i = 0; i < 9; i++)
        if (!strcmp(k[i], s)) return i;
    return -1;
}

static SceGxmProgramParameter *param_add(SceGxmProgram *p, const char *name, int category) {
    if (p->nparams == GXC_MAX_PARAMS) return NULL;
    SceGxmProgramParameter *q = &p->param[p->nparams++];
    q->name = name_keep(name);
    q->category = (u8)category;
    q->array = 1;
    q->rows = 1;
    return q;
}

int gxc_programs_parse(const char *const *lines) {
    memset(s_prog, 0, sizeof s_prog);
    memset(s_blob, 0, sizeof s_blob);
    s_nprog = 0;
    SceGxmProgram *p = NULL;
    for (; *lines; lines++) {
        const char *l = *lines;
        char name[64], text[32], stage;
        unsigned a, b, c, d;
        unsigned long long rows;
        SceGxmProgramParameter *q;
        if (!*l || *l == '#') continue;
        if (sscanf(l, "program %63s %c bytes=%u default=%u discard=%u", name, &stage, &a, &b, &c) == 5) {
            if (s_nprog == PROGRAMS) return -1;
            p = &s_prog[s_nprog];
            memcpy(p->magic, "GXC", 4);
            p->bytes = a < 64u ? 64u : a;
            p->name = name_keep(name);
            p->fragment = stage == 'f';
            p->default_words = b;
            p->discard = c != 0;
            s_blob[s_nprog].name = p->name;
            s_blob[s_nprog].data = p;
            s_blob[s_nprog++].size = p->bytes;
        } else if (!p) {
            return -1;
        } else if (sscanf(l, "attr %63s reg=%u comps=%u", name, &a, &b) == 3) {
            if (!(q = param_add(p, name, SCE_GXM_PARAMETER_CATEGORY_ATTRIBUTE))) return -1;
            q->resource = (u16)a, q->comps = (u8)b;
        } else if (sscanf(l, "uniform %63s buffer=%u offset=%u type=%31s comps=%u array=%u rows=%llx", name, &a, &b, text, &c, &d, &rows) == 7) {
            const int t = type_id(text);
            if (t < 0 || a > GXC_DEFAULT_BUFFER || !(q = param_add(p, name, SCE_GXM_PARAMETER_CATEGORY_UNIFORM))) return -1;
            q->buffer = (u8)a, q->resource = (u16)b, q->type = (u8)t, q->comps = (u8)c, q->array = (u16)d, q->rows = rows;
            if (a < GXC_DEFAULT_BUFFER) {
                p->buffers |= (u16)(1u << a);
                if (a < 2u) p->buffer_rows[a] = (u16)d, p->rows[a] = rows;
            }
            if (!strcmp(name, "uModel") && d == 3u && rows == 7u) q->role = GXC_ROLE_MODEL;
            else if (!strcmp(name, "uBones")) q->role = GXC_ROLE_BONES;
            else if (!strcmp(name, "uDraw")) q->role = GXC_ROLE_BLOCK;
        } else if (sscanf(l, "sampler %63s unit=%u cube=%u", name, &a, &b) == 3) {
            if (a > 15u || !(q = param_add(p, name, SCE_GXM_PARAMETER_CATEGORY_SAMPLER))) return -1;
            q->resource = (u16)a, q->cube = b != 0;
            p->samplers |= (u16)(1u << a);
            if (b) p->cubes |= (u16)(1u << a);
        } else if (sscanf(l, "out %31s", text) == 1 || sscanf(l, "in %31s", text) == 1) {
            p->varyings |= varying_bit(text);
        } else {
            return -1;
        }
    }
    return (int)s_nprog;
}

/* OSK_GXMCHECK_PROGRAMS=file: another table than the built-in one (from the programs a Vita build compiled). */
void gxc_programs_load(void) {
    const char *path = getenv("OSK_GXMCHECK_PROGRAMS");
    FILE *f = path && *path ? fopen(path, "rb") : NULL;
    if (path && *path && !f) printf("gxmcheck: cannot read %s, the built-in program table is used\n", path);
    if (f) {
        fseek(f, 0, SEEK_END);
        const long n = ftell(f);
        rewind(f);
        char *text = (char *)malloc((size_t)n + 1u);
        const char **line = (const char **)calloc((size_t)n / 2u + 2u, sizeof *line);
        int r = -1;
        if (text && line && fread(text, 1, (size_t)n, f) == (size_t)n) {
            text[n] = 0;
            u32 k = 0;
            for (char *s = strtok(text, "\r\n"); s; s = strtok(NULL, "\r\n")) line[k++] = s;
            r = gxc_programs_parse(line);
        }
        free(line);
        free(text);
        fclose(f);
        if (r > 0) return;
        printf("gxmcheck: %s is no program table, the built-in one is used\n", path);
    }
    gxc_programs_parse(gxc_program_table);
}

const void *osk_shader_blob(const char *name, u32 *size) {
    for (u32 i = 0; i < s_nprog; i++)
        if (!strcmp(s_prog[i].name, name)) {
            if (size) *size = s_prog[i].bytes;
            return &s_prog[i];
        }
    if (size) *size = 0;
    return NULL;
}
const OskShaderBlob *osk_shader_blobs(u32 *count) {
    if (count) *count = s_nprog;
    return s_blob;
}

/* ---- sceGxmProgram* ------------------------------------------------------------------------------------------------------- */

int sceGxmProgramCheck(const SceGxmProgram *p) {
    if (!p) return SCE_GXM_ERROR_INVALID_POINTER;
    return memcmp(p->magic, "GXC", 4) ? SCE_GXM_ERROR_INVALID_VALUE : 0;
}
unsigned int sceGxmProgramGetSize(const SceGxmProgram *p) { return p->bytes; }
SceGxmProgramType sceGxmProgramGetType(const SceGxmProgram *p) { return p->fragment ? SCE_GXM_FRAGMENT_PROGRAM : SCE_GXM_VERTEX_PROGRAM; }
SceBool sceGxmProgramIsDiscardUsed(const SceGxmProgram *p) { return p->discard; }
unsigned int sceGxmProgramGetDefaultUniformBufferSize(const SceGxmProgram *p) { return p->default_words * 4u; }
unsigned int sceGxmProgramGetParameterCount(const SceGxmProgram *p) { return p->nparams; }
const SceGxmProgramParameter *sceGxmProgramGetParameter(const SceGxmProgram *p, unsigned int i) { return i < p->nparams ? &p->param[i] : NULL; }
const SceGxmProgramParameter *sceGxmProgramFindParameterByName(const SceGxmProgram *p, const char *name) {
    for (u32 i = 0; i < p->nparams; i++)
        if (!strcmp(p->param[i].name, name)) return &p->param[i];
    return NULL;
}
SceGxmParameterCategory sceGxmProgramParameterGetCategory(const SceGxmProgramParameter *q) { return (SceGxmParameterCategory)q->category; }
const char *sceGxmProgramParameterGetName(const SceGxmProgramParameter *q) { return q->name; }
SceGxmParameterType sceGxmProgramParameterGetType(const SceGxmProgramParameter *q) { return (SceGxmParameterType)q->type; }
unsigned int sceGxmProgramParameterGetComponentCount(const SceGxmProgramParameter *q) { return q->comps; }
unsigned int sceGxmProgramParameterGetArraySize(const SceGxmProgramParameter *q) { return q->array; }
unsigned int sceGxmProgramParameterGetResourceIndex(const SceGxmProgramParameter *q) { return q->resource; }
unsigned int sceGxmProgramParameterGetContainerIndex(const SceGxmProgramParameter *q) { return q->buffer; }
SceBool sceGxmProgramParameterIsSamplerCube(const SceGxmProgramParameter *q) { return q->cube; }

int sceGxmSetUniformDataF(void *buffer, const SceGxmProgramParameter *q, unsigned int at, unsigned int n, const float *v) {
    if (!buffer || !q || !v) {
        GXC_FAULT(BAD_VALUE, 20, "sceGxmSetUniformDataF: no buffer, parameter or data");
        return SCE_GXM_ERROR_INVALID_POINTER;
    }
    if (at + n > (u32)q->comps * q->array) {
        GXC_FAULT(BAD_VALUE, 21, "sceGxmSetUniformDataF(%s): %u values from %u on, it has %u", q->name, n, at, (u32)q->comps * q->array);
        return SCE_GXM_ERROR_INVALID_VALUE;
    }
    u8 *d = (u8 *)buffer + q->resource * 4u;
    for (u32 i = 0; i < n; i++) {
        const u32 k = at + i;
        if (q->type == SCE_GXM_PARAMETER_TYPE_F32) {
            memcpy(d + k * 4u, &v[i], 4);
        } else if (q->type == SCE_GXM_PARAMETER_TYPE_F16) {
            u32 f;
            memcpy(&f, &v[i], 4);
            const u32 e = (f >> 23) & 0xFFu, s = (f >> 16) & 0x8000u;
            u16 h = (u16)(e == 0xFFu ? s | 0x7C00u | ((f & 0x7FFFFFu) ? 0x200u : 0u)
                          : e > 142u ? s | 0x7C00u
                          : e < 113u ? s
                                     : s | ((e - 112u) << 10) | ((f >> 13) & 0x3FFu));
            memcpy(d + k * 2u, &h, 2);
        }
    }
    return 0;
}
