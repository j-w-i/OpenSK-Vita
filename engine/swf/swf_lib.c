/* Built-in classes and functions the movies' scripts use. */
#include "swf_int.h"

#include <osk/utf8.h>

#define NATIVE(n) static Val n(P *p, Val self, int argc, const Val *argv, Obj *callee)
#define UNUSED (void)p, (void)self, (void)argc, (void)argv, (void)callee
#define ARG(i) ((i) < argc ? argv[i] : V_undef())
#define S(x) swfi_cstr(p, x)

static void def(P *p, Obj *o, const char *name, Nat fn) { swfi_put(p, o, S(name), V_obj(swfi_native(p, fn)), PF_DONTENUM); }
static Obj *cls(P *p, Obj *where, const char *name, Nat ctor, Obj *proto) {
    Obj *f = swfi_native(p, ctor);
    swfi_put(p, f, p->a.prototype, V_obj(proto), PF_DONTENUM);
    swfi_put(p, proto, p->a.constructor, V_obj(f), PF_DONTENUM);
    swfi_put(p, where, S(name), V_obj(f), PF_DONTENUM);
    return f;
}

/* ---- Object, Function --------------------------------------------------------------------------------------------- */
NATIVE(n_nop) { UNUSED; return V_undef(); }
NATIVE(n_object) { UNUSED; return argc && argv[0].t == SWF_OBJ ? argv[0] : V_obj(swfi_newobj(p)); }
NATIVE(o_addproperty) {
    UNUSED;
    if (self.t != SWF_OBJ || argc < 2 || !is_func(argv[1])) return V_bool(0);
    Prop *pr = swfi_put(p, self.o, swfi_tostr(p, argv[0]), argv[1], PF_ACC);
    pr->set = is_func(ARG(2)) ? argv[2].o : NULL;
    return V_bool(1);
}
NATIVE(o_hasown) { UNUSED; return V_bool(self.t == SWF_OBJ && swfi_own(self.o, swfi_tostr(p, ARG(0)))); }
NATIVE(o_tostring) { UNUSED; return V_str(S(self.t == SWF_OBJ && self.o->kind == K_FUNC ? "[type Function]" : "[object Object]")); }
NATIVE(o_valueof) { UNUSED; return self; }
NATIVE(o_registerclass) {
    UNUSED;
    swfi_put(p, p->classes, swfi_tostr(p, ARG(0)), ARG(1), 0);
    return V_bool(1);
}
NATIVE(n_assetpropflags) {
    UNUSED;
    if (argc < 3 || argv[0].t != SWF_OBJ) return V_undef();
    Obj *o = argv[0].o;
    u8 set = (u8)swfi_int(p, ARG(2)) & 7, clr = (u8)swfi_int(p, ARG(3)) & 7;
    if (argv[1].t <= SWF_NULL) {
        for (u32 i = 0; i < o->n; i++) o->props[i].flags = (u8)((o->props[i].flags & ~clr) | set);
        return V_undef();
    }
    Arr *a = as_arr(argv[1]);
    if (a) {
        for (u32 i = 0; i < a->n; i++) {
            Prop *pr = swfi_own(o, swfi_tostr(p, a->v[i]));
            if (pr) pr->flags = (u8)((pr->flags & ~clr) | set);
        }
        return V_undef();
    }
    const char *c = swfi_tostr(p, argv[1])->c;
    while (*c) {
        size_t n = strcspn(c, ",");
        Prop *pr = swfi_own(o, swfi_str(p, c, n));
        if (pr) pr->flags = (u8)((pr->flags & ~clr) | set);
        c += n;
        if (*c) c++;
    }
    return V_undef();
}
NATIVE(f_call) { UNUSED; return is_func(self) ? swfi_call(p, self.o, ARG(0), argc > 1 ? argc - 1 : 0, argv + 1, NULL) : V_undef(); }
NATIVE(f_apply) {
    UNUSED;
    if (!is_func(self)) return V_undef();
    Arr *a = as_arr(ARG(1));
    /* A list of any length the engine can deliver (512): a menu that takes its rows as arguments passes them on with
     * apply. One buffer does: swfi_call copies the arguments before any script runs. */
    static Val tmp[512];
    int n = a ? (int)(a->n > 512 ? 512 : a->n) : 0;
    for (int i = 0; i < n; i++) tmp[i] = a->v[i];
    return swfi_call(p, self.o, ARG(0), n, tmp, NULL);
}

/* ---- Array -------------------------------------------------------------------------------------------------------- */
NATIVE(n_array) {
    UNUSED;
    Arr *a = swfi_newarr(p);
    if (argc == 1 && argv[0].t == SWF_NUM) swfi_set(p, V_obj(&a->o), p->a.length, argv[0]);
    else
        for (int i = 0; i < argc; i++) swfi_arr_push(p, a, argv[i]);
    return V_obj(&a->o);
}
NATIVE(a_push) { UNUSED; Arr *a = as_arr(self); if (!a) return V_undef(); for (int i = 0; i < argc; i++) swfi_arr_push(p, a, argv[i]); return V_num(a->n); }
NATIVE(a_pop) { UNUSED; Arr *a = as_arr(self); return a && a->n ? a->v[--a->n] : V_undef(); }
NATIVE(a_shift) {
    UNUSED;
    Arr *a = as_arr(self);
    if (!a || !a->n) return V_undef();
    Val v = a->v[0];
    memmove(a->v, a->v + 1, --a->n * sizeof *a->v);
    return v;
}
NATIVE(a_unshift) {
    UNUSED;
    Arr *a = as_arr(self);
    if (!a) return V_undef();
    for (int i = 0; i < argc; i++) swfi_arr_push(p, a, V_undef());
    memmove(a->v + argc, a->v, (a->n - (u32)argc) * sizeof *a->v);
    for (int i = 0; i < argc; i++) a->v[i] = argv[i];
    return V_num(a->n);
}
static u32 clampi(P *p, Val v, u32 n, u32 dflt) {
    if (v.t <= SWF_NULL) return dflt;
    s32 i = swfi_int(p, v);
    if (i < 0) i += (s32)n;
    return i < 0 ? 0 : (u32)i > n ? n : (u32)i;
}
NATIVE(a_slice) {
    UNUSED;
    Arr *a = as_arr(self), *r = swfi_newarr(p);
    if (!a) return V_obj(&r->o);
    u32 s = clampi(p, ARG(0), a->n, 0), e = clampi(p, ARG(1), a->n, a->n);
    for (u32 i = s; i < e; i++) swfi_arr_push(p, r, a->v[i]);
    return V_obj(&r->o);
}
NATIVE(a_splice) {
    UNUSED;
    Arr *a = as_arr(self), *r = swfi_newarr(p);
    if (!a || !argc) return V_obj(&r->o);
    u32 s = clampi(p, ARG(0), a->n, 0);
    s32 dn = argc > 1 ? swfi_int(p, argv[1]) : (s32)(a->n - s);
    u32 del = dn < 0 ? 0 : (u32)dn > a->n - s ? a->n - s : (u32)dn, ins = argc > 2 ? (u32)argc - 2 : 0;
    for (u32 i = 0; i < del; i++) swfi_arr_push(p, r, a->v[s + i]);
    u32 tail = a->n - s - del;
    for (u32 i = del; i < ins; i++) swfi_arr_push(p, a, V_undef());
    memmove(a->v + s + ins, a->v + s + del, tail * sizeof *a->v);
    for (u32 i = 0; i < ins; i++) a->v[s + i] = argv[2 + i];
    a->n = s + ins + tail;
    return V_obj(&r->o);
}
NATIVE(a_concat) {
    UNUSED;
    Arr *a = as_arr(self), *r = swfi_newarr(p);
    for (u32 i = 0; a && i < a->n; i++) swfi_arr_push(p, r, a->v[i]);
    for (int k = 0; k < argc; k++) {
        Arr *b = as_arr(argv[k]);
        if (!b) swfi_arr_push(p, r, argv[k]);
        for (u32 i = 0; b && i < b->n; i++) swfi_arr_push(p, r, b->v[i]);
    }
    return V_obj(&r->o);
}
static Val join(P *p, Arr *a, const char *sep) {
    size_t cap = 256, n = 0;
    char *b = malloc(cap);
    for (u32 i = 0; b && i < a->n; i++) {
        Str *s = swfi_tostr(p, a->v[i]);
        size_t need = n + s->len + strlen(sep) + 1;
        if (need > cap) {
            char *nb = realloc(b, cap = need * 2);
            if (!nb) break;
            b = nb;
        }
        if (i) n += (size_t)sprintf(b + n, "%s", sep);
        memcpy(b + n, s->c, s->len);
        n += s->len;
    }
    Str *r = swfi_str(p, b ? b : "", n);
    free(b);
    return V_str(r);
}
NATIVE(a_join) { UNUSED; Arr *a = as_arr(self); return a ? join(p, a, argc ? swfi_tostr(p, argv[0])->c : ",") : V_undef(); }
NATIVE(a_tostring) { UNUSED; Arr *a = as_arr(self); return a ? join(p, a, ",") : V_undef(); }
NATIVE(a_reverse) {
    UNUSED;
    Arr *a = as_arr(self);
    for (u32 i = 0; a && i < a->n / 2; i++) {
        Val t = a->v[i];
        a->v[i] = a->v[a->n - 1 - i];
        a->v[a->n - 1 - i] = t;
    }
    return self;
}
typedef struct SortKey { P *p; Val fn; Str *key; int flags; } SortKey;
static int sort_cmp(const SortKey *k, Val a, Val b) {
    P *p = k->p;
    int r;
    if (is_func(k->fn)) {
        Val av[2] = {a, b};
        return swfi_int(p, swfi_call(p, k->fn.o, V_undef(), 2, av, NULL));
    }
    if (k->key) {
        a = swfi_get(p, a, k->key, NULL);
        b = swfi_get(p, b, k->key, NULL);
    }
    if (k->flags & 16) {
        double x = swfi_num(p, a), y = swfi_num(p, b);
        r = x < y ? -1 : x > y ? 1 : 0;
    } else {
        const char *x = swfi_tostr(p, a)->c, *y = swfi_tostr(p, b)->c;
        r = (k->flags & 1) ? strcasecmp(x, y) : strcmp(x, y);
    }
    return k->flags & 2 ? -r : r;
}
static void merge_sort(const SortKey *k, Val *v, Val *t, u32 n) {
    if (n < 2) return;
    u32 m = n / 2, i = 0, j = m, o = 0;
    merge_sort(k, v, t, m);
    merge_sort(k, v + m, t, n - m);
    while (i < m && j < n) t[o++] = sort_cmp(k, v[i], v[j]) <= 0 ? v[i++] : v[j++];
    while (i < m) t[o++] = v[i++];
    while (j < n) t[o++] = v[j++];
    memcpy(v, t, n * sizeof *v);
}
static void do_sort(P *p, Arr *a, SortKey *k) {
    Val *t = malloc((a->n + 1) * sizeof *t);
    if (t) merge_sort(k, a->v, t, a->n);
    free(t);
    (void)p;
}
NATIVE(a_sort) {
    UNUSED;
    Arr *a = as_arr(self);
    SortKey k = {p, V_undef(), NULL, 0};
    if (is_func(ARG(0))) k.fn = argv[0], k.flags = swfi_int(p, ARG(1));
    else k.flags = swfi_int(p, ARG(0));
    if (a) do_sort(p, a, &k);
    return self;
}
NATIVE(a_sorton) {
    UNUSED;
    Arr *a = as_arr(self), *names = as_arr(ARG(0)), *fl = as_arr(ARG(1));
    if (!a) return self;
    u32 n = names ? names->n : 1;
    while (n-- > 0) { /* stable: last key first */
        SortKey k = {p, V_undef(), swfi_tostr(p, names ? names->v[n] : ARG(0)), swfi_int(p, fl ? (n < fl->n ? fl->v[n] : V_undef()) : ARG(1))};
        do_sort(p, a, &k);
    }
    return self;
}

/* ---- String, Number, Boolean -------------------------------------------------------------------------------------- */
NATIVE(n_string) { UNUSED; return V_str(argc ? swfi_tostr(p, argv[0]) : p->a.empty); }
NATIVE(n_number) { UNUSED; return V_num(argc ? swfi_num(p, argv[0]) : 0); }
NATIVE(n_boolean) { UNUSED; return V_bool(swfi_bool(p, ARG(0))); }
/* character index -> byte offset */
static u32 u8_at(const Str *s, s32 i) {
    u32 b = 0;
    while (i > 0 && b < s->len) {
        b++;
        while (b < s->len && ((u8)s->c[b] & 0xC0) == 0x80) b++;
        i--;
    }
    return b;
}
static s32 u8_len(const Str *s) {
    s32 n = 0;
    for (u32 i = 0; i < s->len; i++) n += ((u8)s->c[i] & 0xC0) != 0x80;
    return n;
}
static Val sub(P *p, Str *s, s32 a, s32 b) {
    u32 x = u8_at(s, a), y = u8_at(s, b);
    return V_str(y > x ? swfi_str(p, s->c + x, y - x) : p->a.empty);
}
NATIVE(s_charat) { UNUSED; Str *s = swfi_tostr(p, self); s32 i = swfi_int(p, ARG(0)); return i < 0 ? V_str(p->a.empty) : sub(p, s, i, i + 1); }
NATIVE(s_charcodeat) {
    UNUSED;
    Str *s = swfi_tostr(p, self);
    u32 b = u8_at(s, swfi_int(p, ARG(0)));
    if (b >= s->len) return V_num(NAN);
    const u8 *c = (const u8 *)s->c + b;
    u32 v = c[0] < 0x80 ? c[0] : c[0] < 0xE0 ? (u32)(c[0] & 31) << 6 | (c[1] & 63) : (u32)(c[0] & 15) << 12 | (u32)(c[1] & 63) << 6 | (c[2] & 63);
    return V_num(v);
}
NATIVE(s_substr) {
    UNUSED;
    Str *s = swfi_tostr(p, self);
    s32 n = u8_len(s), a = swfi_int(p, ARG(0));
    if (a < 0) a = a + n < 0 ? 0 : a + n;
    s32 l = argc > 1 && argv[1].t > SWF_NULL ? swfi_int(p, argv[1]) : n;
    if (l < 0) l = 0;
    return sub(p, s, a, l > n ? n : a + l);
}
NATIVE(s_substring) {
    UNUSED;
    Str *s = swfi_tostr(p, self);
    s32 n = u8_len(s), a = swfi_int(p, ARG(0)), b = argc > 1 && argv[1].t > SWF_NULL ? swfi_int(p, argv[1]) : n;
    if (a < 0) a = 0;
    if (b < 0) b = 0;
    if (a > b) { s32 t = a; a = b; b = t; }
    return sub(p, s, a, b);
}
NATIVE(s_slice) {
    UNUSED;
    Str *s = swfi_tostr(p, self);
    u32 n = (u32)u8_len(s);
    return sub(p, s, (s32)clampi(p, ARG(0), n, 0), (s32)clampi(p, ARG(1), n, n));
}
static s32 chars_before(const Str *s, u32 byte) {
    s32 n = 0;
    for (u32 i = 0; i < byte; i++) n += ((u8)s->c[i] & 0xC0) != 0x80;
    return n;
}
NATIVE(s_indexof) {
    UNUSED;
    Str *s = swfi_tostr(p, self), *f = swfi_tostr(p, ARG(0));
    u32 b = u8_at(s, swfi_int(p, ARG(1)));
    const char *r = strstr(s->c + b, f->c);
    return V_num(r ? chars_before(s, (u32)(r - s->c)) : -1);
}
NATIVE(s_lastindexof) {
    UNUSED;
    Str *s = swfi_tostr(p, self), *f = swfi_tostr(p, ARG(0));
    for (s32 i = (s32)s->len - (s32)f->len; i >= 0; i--)
        if (!memcmp(s->c + i, f->c, f->len)) return V_num(chars_before(s, (u32)i));
    return V_num(-1);
}
static Val map_case(P *p, Str *s, int up) {
    char *b = malloc(s->len + 1);
    if (!b) return V_str(s);
    u32 n = 0, c;
    for (const char *at = s->c, *end = s->c + s->len; (c = osk_utf8_next(&at, end));) /* never longer than it was */
        n += osk_utf8_put(b + n, up ? osk_utf8_upper(c) : osk_utf8_lower(c));
    Str *r = swfi_str(p, b, n);
    free(b);
    return V_str(r);
}
NATIVE(s_upper) { UNUSED; return map_case(p, swfi_tostr(p, self), 1); }
NATIVE(s_lower) { UNUSED; return map_case(p, swfi_tostr(p, self), 0); }
NATIVE(s_split) {
    UNUSED;
    Str *s = swfi_tostr(p, self);
    Arr *a = swfi_newarr(p);
    if (!argc || argv[0].t == SWF_UNDEF) {
        swfi_arr_push(p, a, V_str(s));
        return V_obj(&a->o);
    }
    Str *d = swfi_tostr(p, argv[0]);
    if (!d->len) {
        s32 n = u8_len(s);
        for (s32 i = 0; i < n; i++) swfi_arr_push(p, a, sub(p, s, i, i + 1));
        return V_obj(&a->o);
    }
    const char *c = s->c, *r;
    while ((r = strstr(c, d->c))) {
        swfi_arr_push(p, a, V_str(swfi_str(p, c, (size_t)(r - c))));
        c = r + d->len;
    }
    swfi_arr_push(p, a, V_str(swfi_cstr(p, c)));
    return V_obj(&a->o);
}
NATIVE(s_concat) {
    UNUSED;
    char b[1024];
    size_t n = (size_t)snprintf(b, sizeof b, "%s", swfi_tostr(p, self)->c);
    for (int i = 0; i < argc && n < sizeof b; i++) n += (size_t)snprintf(b + n, sizeof b - n, "%s", swfi_tostr(p, argv[i])->c);
    return V_str(swfi_cstr(p, b));
}
NATIVE(s_fromcharcode) {
    UNUSED;
    char b[64];
    size_t n = 0;
    for (int i = 0; i < argc && n < 60; i++) {
        u32 c = (u32)swfi_int(p, argv[i]);
        if (c < 0x80) b[n++] = (char)c;
        else if (c < 0x800) b[n++] = (char)(0xC0 | c >> 6), b[n++] = (char)(0x80 | (c & 63));
        else b[n++] = (char)(0xE0 | c >> 12), b[n++] = (char)(0x80 | ((c >> 6) & 63)), b[n++] = (char)(0x80 | (c & 63));
    }
    return V_str(swfi_str(p, b, n));
}
NATIVE(prim_tostring) {
    UNUSED;
    if (self.t == SWF_NUM && argc && argv[0].t == SWF_NUM && argv[0].n == 16) {
        char b[24];
        snprintf(b, sizeof b, "%x", (unsigned)swfi_int(p, self));
        return V_str(swfi_cstr(p, b));
    }
    return self.t == SWF_OBJ ? V_undef() : V_str(swfi_tostr(p, self));
}

/* ---- Math --------------------------------------------------------------------------------------------------------- */
#define MATH1(n, e) NATIVE(n) { UNUSED; double x = swfi_num(p, ARG(0)); return V_num(e); }
MATH1(m_floor, floor(x)) MATH1(m_ceil, ceil(x)) MATH1(m_round, floor(x + 0.5)) MATH1(m_abs, fabs(x)) MATH1(m_sin, sin(x))
MATH1(m_cos, cos(x)) MATH1(m_tan, tan(x)) MATH1(m_asin, asin(x)) MATH1(m_acos, acos(x)) MATH1(m_atan, atan(x)) MATH1(m_sqrt, sqrt(x))
MATH1(m_exp, exp(x)) MATH1(m_log, log(x))
NATIVE(m_pow) { UNUSED; return V_num(pow(swfi_num(p, ARG(0)), swfi_num(p, ARG(1)))); }
NATIVE(m_atan2) { UNUSED; return V_num(atan2(swfi_num(p, ARG(0)), swfi_num(p, ARG(1)))); }
NATIVE(m_max) { UNUSED; double r = -INFINITY; for (int i = 0; i < argc; i++) { double x = swfi_num(p, argv[i]); if (isnan(x)) return V_num(NAN); if (x > r) r = x; } return V_num(r); }
NATIVE(m_min) { UNUSED; double r = INFINITY; for (int i = 0; i < argc; i++) { double x = swfi_num(p, argv[i]); if (isnan(x)) return V_num(NAN); if (x < r) r = x; } return V_num(r); }
NATIVE(m_random) { UNUSED; p->rnd = p->rnd * 1103515245u + 12345u; return V_num(((p->rnd >> 8) & 0xFFFFFF) / 16777216.0); }

NATIVE(n_isnan) { UNUSED; return V_bool(isnan(swfi_num(p, ARG(0)))); }
NATIVE(n_isfinite) { UNUSED; return V_bool(isfinite(swfi_num(p, ARG(0)))); }
NATIVE(n_parseint) {
    UNUSED;
    const char *s = swfi_tostr(p, ARG(0))->c;
    char *e;
    long v = strtol(s, &e, argc > 1 ? swfi_int(p, argv[1]) : 10);
    return V_num(e == s ? NAN : (double)v);
}
NATIVE(n_parsefloat) {
    UNUSED;
    const char *s = swfi_tostr(p, ARG(0))->c;
    char *e;
    double v = strtod(s, &e);
    return V_num(e == s ? NAN : v);
}
NATIVE(n_gettimer) { UNUSED; return V_num(floor(p->now * 1000)); }
NATIVE(n_eval) { UNUSED; return swfi_resolve(p, p->root, swfi_tostr(p, ARG(0))->c); }

/* ---- timers ------------------------------------------------------------------------------------------------------- */
static Val add_timer(P *p, int argc, const Val *argv, int once) {
    Timer t;
    memset(&t, 0, sizeof t);
    int at;
    if (is_func(ARG(0))) {
        t.fn = argv[0];
        at = 1;
    } else {
        t.obj = ARG(0);
        t.fn = ARG(1);
        at = 2;
    }
    t.every = swfi_num(p, ARG(at)) / 1000.0;
    if (!(t.every >= 0.001)) t.every = 0.001;
    t.at = p->now + t.every;
    t.once = (u8)once;
    for (int i = at + 1; i < argc && t.argc < 4; i++) t.argv[t.argc++] = argv[i];
    if (p->ntimer == p->ctimer) {
        u32 nc = p->ctimer ? p->ctimer * 2 : 8;
        Timer *nt = realloc(p->timer, nc * sizeof *nt);
        if (!nt) return V_undef();
        p->timer = nt;
        p->ctimer = nc;
    }
    t.id = ++p->timer_id;
    p->timer[p->ntimer++] = t;
    return V_num(t.id);
}
NATIVE(n_setinterval) { UNUSED; return add_timer(p, argc, argv, 0); }
NATIVE(n_settimeout) { UNUSED; return add_timer(p, argc, argv, 1); }
NATIVE(n_clearinterval) {
    UNUSED;
    u32 id = (u32)swfi_int(p, ARG(0));
    for (u32 i = 0; i < p->ntimer; i++)
        if (p->timer[i].id == id) {
            p->timer[i] = p->timer[--p->ntimer];
            break;
        }
    return V_undef();
}

/* ---- listeners: Key, Mouse, Selection, Stage ---------------------------------------------------------------------- */
static Obj **listeners_of(P *p, Val self) {
    Obj *o = self.t == SWF_OBJ ? self.o : NULL;
    Prop *pr = o ? swfi_own(o, swfi_cstr(p, "__which")) : NULL;
    int w = pr ? (int)pr->v.n : -1;
    return w == 0 ? &p->listeners_key : w == 1 ? &p->listeners_mouse : w == 2 ? &p->listeners_sel : w == 3 ? &p->listeners_stage : NULL;
}
NATIVE(l_add) {
    UNUSED;
    Obj **l = listeners_of(p, self);
    if (!l || ARG(0).t != SWF_OBJ) return V_bool(0);
    Arr *a = (Arr *)*l;
    for (u32 i = 0; i < a->n; i++)
        if (a->v[i].t == SWF_OBJ && a->v[i].o == argv[0].o) return V_bool(1);
    swfi_arr_push(p, a, argv[0]);
    return V_bool(1);
}
NATIVE(l_remove) {
    UNUSED;
    Obj **l = listeners_of(p, self);
    if (!l) return V_bool(0);
    Arr *a = (Arr *)*l;
    for (u32 i = 0; i < a->n; i++)
        if (swfi_equal(p, a->v[i], ARG(0), 1)) {
            memmove(a->v + i, a->v + i + 1, (a->n - i - 1) * sizeof *a->v);
            a->n--;
            return V_bool(1);
        }
    return V_bool(0);
}
void swfi_broadcast(P *p, Obj *list, Str *ev, int argc, const Val *argv) {
    Arr *a = (Arr *)list;
    Val tmp[32];
    u32 n = a->n > 32 ? 32 : a->n;
    for (u32 i = 0; i < n; i++) tmp[i] = a->v[i];
    for (u32 i = 0; i < n; i++) {
        if (as_clip(tmp[i]) && as_clip(tmp[i])->gone) continue;
        swfi_callm(p, tmp[i], ev, argc, argv);
    }
}
NATIVE(k_isdown) { UNUSED; return V_bool(p->keys[swfi_int(p, ARG(0)) & 255]); }
NATIVE(k_getcode) { UNUSED; return V_num(p->key_code); }
NATIVE(k_getascii) { UNUSED; return V_num(p->key_code); }
NATIVE(sel_getfocus) {
    UNUSED;
    Clip *c = as_clip(p->focus);
    return c && !c->gone ? V_str(swfi_tostr(p, p->focus)) : V_null();
}
NATIVE(sel_setfocus) {
    UNUSED;
    Val t = ARG(0);
    if (t.t == SWF_STR) t = swfi_resolve(p, p->root, t.s->c);
    if (!as_clip(t)) t = V_null();
    if (swfi_equal(p, t, p->focus, 1)) return V_bool(1);
    Val old = p->focus, av[3];
    p->focus = t;
    if (as_clip(old) && !as_clip(old)->gone) swfi_callm(p, old, p->a.onKillFocus, 1, &t);
    if (as_clip(t)) swfi_callm(p, t, p->a.onSetFocus, 1, &old);
    av[0] = old;
    av[1] = t;
    av[2] = V_num(0);
    swfi_broadcast(p, p->listeners_sel, p->a.onSetFocus, 3, av);
    return V_bool(1);
}
NATIVE(n_zero) { UNUSED; return V_num(0); }
NATIVE(n_one) { UNUSED; return V_num(1); }

/* ---- ExternalInterface -------------------------------------------------------------------------------------------- */
NATIVE(ei_call) {
    UNUSED;
    if (!argc) return V_undef();
    const char *name = swfi_tostr(p, argv[0])->c;
    return p->ext ? p->ext(p->user, p, name, argc - 1, argv + 1) : V_undef();
}
NATIVE(ei_addcallback) {
    UNUSED;
    Arr *a = swfi_newarr(p);
    swfi_arr_push(p, a, ARG(1));
    swfi_arr_push(p, a, ARG(2));
    swfi_put(p, p->callbacks, swfi_tostr(p, ARG(0)), V_obj(&a->o), 0);
    return V_bool(1);
}

/* ---- Point, Rectangle, Date --------------------------------------------------------------------------------------- */
NATIVE(n_point) {
    UNUSED;
    Obj *o = swfi_newobj(p);
    Val pr = callee ? swfi_get(p, V_obj(callee), p->a.prototype, NULL) : V_undef();
    if (pr.t == SWF_OBJ) o->proto = pr.o;
    swfi_put(p, o, p->a.x, argc > 0 ? argv[0] : V_num(0), 0);
    swfi_put(p, o, p->a.y, argc > 1 ? argv[1] : V_num(0), 0);
    if (argc > 2) swfi_put(p, o, p->a.width, argv[2], 0);
    if (argc > 3) {
        swfi_put(p, o, p->a.height, argv[3], 0);
        swfi_put(p, o, S("left"), argv[0], 0);
        swfi_put(p, o, S("top"), argv[1], 0);
        swfi_put(p, o, S("right"), V_num(swfi_num(p, argv[0]) + swfi_num(p, argv[2])), 0);
        swfi_put(p, o, S("bottom"), V_num(swfi_num(p, argv[1]) + swfi_num(p, argv[3])), 0);
    }
    return V_obj(o);
}

/* ------------------------------------------------------------------------------------------------------------------- */

/* MovieClip methods */
static Val do_goto(P *p, Val self, int argc, const Val *argv, int play) {
    Clip *c = as_clip(self);
    if (!c || c->gone || c->kind != 2) return V_undef();
    int f = swfi_label(p, c, ARG(0));
    c->playing = (u8)play;
    if (f >= 0) swfi_goto(p, c, f);
    return V_undef();
}
NATIVE(mc_goto) { UNUSED; return do_goto(p, self, argc, argv, 0); }
NATIVE(mc_gotoplay) { UNUSED; return do_goto(p, self, argc, argv, 1); }
NATIVE(mc_play) { UNUSED; Clip *c = as_clip(self); if (c) c->playing = 1; return V_undef(); }
NATIVE(mc_stop) { UNUSED; Clip *c = as_clip(self); if (c) c->playing = 0; return V_undef(); }
NATIVE(mc_next) { UNUSED; Clip *c = as_clip(self); if (c) { c->playing = 0; swfi_goto(p, c, c->frame + 1); } return V_undef(); }
NATIVE(mc_prev) { UNUSED; Clip *c = as_clip(self); if (c) { c->playing = 0; swfi_goto(p, c, c->frame - 1); } return V_undef(); }
NATIVE(mc_attach) {
    UNUSED;
    Clip *c = as_clip(self);
    u32 ch = swfi_export(p, swfi_tostr(p, ARG(0))->c);
    if (!c || c->gone || !ch) return V_undef();
    return V_clip(swfi_place(p, c, ch, swfi_int(p, ARG(2)), swfi_tostr(p, ARG(1)), NULL, ARG(3), 1));
}
NATIVE(mc_empty) {
    UNUSED;
    Clip *c = as_clip(self);
    return c ? V_clip(swfi_place(p, c, 0, swfi_int(p, ARG(1)), swfi_tostr(p, ARG(0)), NULL, V_undef(), 1)) : V_undef();
}
NATIVE(mc_dup) {
    UNUSED;
    Clip *c = as_clip(self);
    if (!c || !c->parent) return V_undef();
    Clip *d = swfi_place(p, c->parent, c->ch, swfi_int(p, ARG(1)), swfi_tostr(p, ARG(0)), NULL, ARG(2), 1);
    if (d) {
        memcpy(d->m, c->m, sizeof d->m);
        d->xs = c->xs, d->ys = c->ys, d->rot = c->rot;
        memcpy(d->mul, c->mul, sizeof d->mul);
        memcpy(d->add, c->add, sizeof d->add);
    }
    return V_clip(d);
}
NATIVE(mc_remove) { UNUSED; Clip *c = as_clip(self); if (c) swfi_remove(p, c); return V_undef(); }
NATIVE(mc_nextdepth) {
    UNUSED;
    Clip *c = as_clip(self);
    s32 d = 0;
    for (u32 i = 0; c && i < c->nkid; i++)
        if (c->kid[i]->depth >= d) d = c->kid[i]->depth + 1;
    return V_num(d);
}
NATIVE(mc_getdepth) { UNUSED; Clip *c = as_clip(self); return c ? V_num(c->depth) : V_undef(); }
NATIVE(mc_atdepth) {
    UNUSED;
    Clip *c = as_clip(self);
    s32 d = swfi_int(p, ARG(0));
    for (u32 i = 0; c && i < c->nkid; i++)
        if (c->kid[i]->depth == d) return V_clip(c->kid[i]);
    return V_undef();
}
NATIVE(mc_swapdepths) {
    UNUSED;
    Clip *c = as_clip(self), *o = as_clip(ARG(0));
    if (!c || !c->parent) return V_undef();
    s32 to = o ? o->depth : swfi_int(p, ARG(0)), from = c->depth;
    for (u32 i = 0; !o && i < c->parent->nkid; i++)
        if (c->parent->kid[i]->depth == to && c->parent->kid[i] != c) o = c->parent->kid[i];
    if (o && o->parent == c->parent) {
        o->depth = from;
        swfi_sort_kid(o);
    }
    c->depth = to;
    c->timeline = 0;
    swfi_sort_kid(c);
    return V_undef();
}
static int world_bounds(P *p, Clip *c, float b[4]) {
    float m[6];
    swfi_world(c, m);
    return swfi_bounds(p, c, m, b, 0);
}
NATIVE(mc_hittest) {
    UNUSED;
    Clip *c = as_clip(self), *o = as_clip(ARG(0));
    float a[4], b[4];
    if (!c || !world_bounds(p, c, a)) return V_bool(0);
    if (o) {
        if (!world_bounds(p, o, b)) return V_bool(0);
        return V_bool(a[0] <= b[2] && b[0] <= a[2] && a[1] <= b[3] && b[1] <= a[3]);
    }
    float x = (float)swfi_num(p, ARG(0)), y = (float)swfi_num(p, ARG(1));
    return V_bool(x >= a[0] && x <= a[2] && y >= a[1] && y <= a[3]);
}
NATIVE(mc_getbounds) {
    UNUSED;
    Clip *c = as_clip(self), *t = as_clip(ARG(0));
    float b[4] = {0, 0, 0, 0}, m[6], w[6], inv[6];
    if (!c) return V_undef();
    if (!t) t = c;
    swfi_world(c, m);
    swfi_world(t, w);
    float det = w[0] * w[3] - w[1] * w[2];
    if (fabsf(det) < 1e-9f) det = 1;
    inv[0] = w[3] / det, inv[1] = -w[1] / det, inv[2] = -w[2] / det, inv[3] = w[0] / det;
    inv[4] = -(inv[0] * w[4] + inv[2] * w[5]), inv[5] = -(inv[1] * w[4] + inv[3] * w[5]);
    float l[6];
    swfi_mul(inv, m, l);
    swfi_bounds(p, c, l, b, 0);
    Obj *o = swfi_newobj(p);
    swfi_put(p, o, p->a.xMin, V_num(b[0]), 0);
    swfi_put(p, o, p->a.yMin, V_num(b[1]), 0);
    swfi_put(p, o, p->a.xMax, V_num(b[2]), 0);
    swfi_put(p, o, p->a.yMax, V_num(b[3]), 0);
    return V_obj(o);
}
NATIVE(mc_l2g) {
    UNUSED;
    Clip *c = as_clip(self);
    if (!c || ARG(0).t != SWF_OBJ) return V_undef();
    float m[6];
    swfi_world(c, m);
    float x = (float)swfi_num(p, swfi_get(p, argv[0], p->a.x, NULL)), y = (float)swfi_num(p, swfi_get(p, argv[0], p->a.y, NULL));
    swfi_set(p, argv[0], p->a.x, V_num(m[0] * x + m[2] * y + m[4]));
    swfi_set(p, argv[0], p->a.y, V_num(m[1] * x + m[3] * y + m[5]));
    return V_undef();
}
NATIVE(mc_g2l) {
    UNUSED;
    Clip *c = as_clip(self);
    if (!c || ARG(0).t != SWF_OBJ) return V_undef();
    float m[6];
    swfi_world(c, m);
    float x = (float)swfi_num(p, swfi_get(p, argv[0], p->a.x, NULL)) - m[4], y = (float)swfi_num(p, swfi_get(p, argv[0], p->a.y, NULL)) - m[5];
    float det = m[0] * m[3] - m[1] * m[2];
    if (fabsf(det) < 1e-9f) det = 1;
    swfi_set(p, argv[0], p->a.x, V_num((m[3] * x - m[2] * y) / det));
    swfi_set(p, argv[0], p->a.y, V_num((m[0] * y - m[1] * x) / det));
    return V_undef();
}
NATIVE(mc_setmask) { UNUSED; Clip *c = as_clip(self); if (c) c->mask = as_clip(ARG(0)); return V_undef(); }
NATIVE(mc_createtext) {
    UNUSED;
    Clip *c = as_clip(self);
    if (!c) return V_undef();
    Clip *t = swfi_place(p, c, 0xFFFFFFFFu, swfi_int(p, ARG(1)), swfi_tostr(p, ARG(0)), NULL, V_undef(), 1);
    if (t) {
        t->m[4] = (float)swfi_num(p, ARG(2));
        t->m[5] = (float)swfi_num(p, ARG(3));
        t->tx->x1 = (float)swfi_num(p, ARG(4));
        t->tx->y1 = (float)swfi_num(p, ARG(5));
    }
    return V_clip(t);
}
NATIVE(mc_tostring) { UNUSED; return V_str(swfi_tostr(p, self)); }
NATIVE(mc_bytes) { UNUSED; return V_num(100); }
NATIVE(mc_beginfill) {
    UNUSED;
    Clip *c = as_clip(self);
    if (c) swfi_vec_begin_fill(c, (u32)swfi_int(p, ARG(0)), argc > 1 ? (float)swfi_num(p, ARG(1)) : 100.f);
    return V_undef();
}
NATIVE(mc_endfill) { UNUSED; Clip *c = as_clip(self); if (c) swfi_vec_end_fill(c); return V_undef(); }
NATIVE(mc_linestyle) {
    UNUSED;
    Clip *c = as_clip(self);
    if (c) {
        float w = argc > 0 && argv[0].t != SWF_UNDEF ? (float)swfi_num(p, ARG(0)) : 0.f;
        u32 rgb = argc > 1 ? (u32)swfi_int(p, ARG(1)) : 0u;
        float a = argc > 2 ? (float)swfi_num(p, ARG(2)) : 100.f;
        swfi_vec_line_style(c, w, rgb, a);
    }
    return V_undef();
}
NATIVE(mc_moveto) {
    UNUSED;
    Clip *c = as_clip(self);
    if (c && argc >= 2) swfi_vec_move_to(c, (float)swfi_num(p, ARG(0)), (float)swfi_num(p, ARG(1)));
    return V_undef();
}
NATIVE(mc_lineto) {
    UNUSED;
    Clip *c = as_clip(self);
    if (c && argc >= 2) swfi_vec_line_to(c, (float)swfi_num(p, ARG(0)), (float)swfi_num(p, ARG(1)));
    return V_undef();
}
NATIVE(mc_curveto) {
    UNUSED;
    Clip *c = as_clip(self);
    if (c && argc >= 4)
        swfi_vec_curve_to(c, (float)swfi_num(p, ARG(0)), (float)swfi_num(p, ARG(1)),
                          (float)swfi_num(p, ARG(2)), (float)swfi_num(p, ARG(3)));
    return V_undef();
}
NATIVE(mc_clear) { UNUSED; Clip *c = as_clip(self); if (c) swfi_vec_clear(c); return V_undef(); }

/* MovieClipLoader: pictures from the host are not files; report success at once so menus carry on. Only the local map is
 * shown (SWF_PICTURE). */
NATIVE(ml_loadclip) {
    UNUSED;
    Clip *c = argc > 1 ? as_clip(argv[1]) : NULL;
    if (c && !strcmp(swf_tostr(p, argv[0]), "img://Local_Map")) c->picture = 1;
    return V_bool(c != NULL);
}
NATIVE(ml_unloadclip) {
    UNUSED;
    Clip *c = argc > 0 ? as_clip(argv[0]) : NULL;
    if (c) c->picture = 0;
    return V_bool(c != NULL);
}

void swfi_lib(P *p) {
    Obj *g = p->global;
    Obj *f = cls(p, g, "Object", n_object, p->pObject);
    def(p, f, "registerClass", o_registerclass);
    def(p, p->pObject, "addProperty", o_addproperty);
    def(p, p->pObject, "hasOwnProperty", o_hasown);
    def(p, p->pObject, "toString", o_tostring);
    def(p, p->pObject, "valueOf", o_valueof);
    def(p, p->pObject, "watch", n_nop);
    def(p, p->pObject, "unwatch", n_nop);
    cls(p, g, "Function", n_nop, p->pFunction);
    def(p, p->pFunction, "call", f_call);
    def(p, p->pFunction, "apply", f_apply);
    f = cls(p, g, "Array", n_array, p->pArray);
    swfi_put(p, f, S("CASEINSENSITIVE"), V_num(1), 0);
    swfi_put(p, f, S("DESCENDING"), V_num(2), 0);
    swfi_put(p, f, S("UNIQUESORT"), V_num(4), 0);
    swfi_put(p, f, S("RETURNINDEXEDARRAY"), V_num(8), 0);
    swfi_put(p, f, S("NUMERIC"), V_num(16), 0);
    static const struct { const char *n; Nat f; } arr[] = {{"push", a_push}, {"pop", a_pop}, {"shift", a_shift}, {"unshift", a_unshift},
        {"slice", a_slice}, {"splice", a_splice}, {"concat", a_concat}, {"join", a_join}, {"toString", a_tostring},
        {"reverse", a_reverse}, {"sort", a_sort}, {"sortOn", a_sorton}};
    for (size_t i = 0; i < sizeof arr / sizeof *arr; i++) def(p, p->pArray, arr[i].n, arr[i].f);
    f = cls(p, g, "String", n_string, p->pString);
    def(p, f, "fromCharCode", s_fromcharcode);
    static const struct { const char *n; Nat f; } str[] = {{"charAt", s_charat}, {"charCodeAt", s_charcodeat}, {"substr", s_substr},
        {"substring", s_substring}, {"slice", s_slice}, {"indexOf", s_indexof}, {"lastIndexOf", s_lastindexof},
        {"toUpperCase", s_upper}, {"toLowerCase", s_lower}, {"split", s_split}, {"concat", s_concat}, {"toString", prim_tostring},
        {"valueOf", prim_tostring}};
    for (size_t i = 0; i < sizeof str / sizeof *str; i++) def(p, p->pString, str[i].n, str[i].f);
    f = cls(p, g, "Number", n_number, p->pNumber);
    swfi_put(p, f, S("MAX_VALUE"), V_num(1.79769313486231e308), 0);
    swfi_put(p, f, S("MIN_VALUE"), V_num(4.94065645841247e-324), 0);
    swfi_put(p, f, S("NaN"), V_num(NAN), 0);
    swfi_put(p, f, S("POSITIVE_INFINITY"), V_num(INFINITY), 0);
    swfi_put(p, f, S("NEGATIVE_INFINITY"), V_num(-INFINITY), 0);
    def(p, p->pNumber, "toString", prim_tostring);
    cls(p, g, "Boolean", n_boolean, p->pBoolean);
    def(p, p->pBoolean, "toString", prim_tostring);
    Obj *m = swfi_newobj(p);
    swfi_put(p, g, S("Math"), V_obj(m), PF_DONTENUM);
    static const struct { const char *n; Nat f; } mt[] = {{"floor", m_floor}, {"ceil", m_ceil}, {"round", m_round}, {"abs", m_abs},
        {"sin", m_sin}, {"cos", m_cos}, {"tan", m_tan}, {"asin", m_asin}, {"acos", m_acos}, {"atan", m_atan}, {"atan2", m_atan2},
        {"sqrt", m_sqrt}, {"exp", m_exp}, {"log", m_log}, {"pow", m_pow}, {"max", m_max}, {"min", m_min}, {"random", m_random}};
    for (size_t i = 0; i < sizeof mt / sizeof *mt; i++) def(p, m, mt[i].n, mt[i].f);
    swfi_put(p, m, S("PI"), V_num(M_PI), 0);
    swfi_put(p, m, S("E"), V_num(M_E), 0);
    swfi_put(p, m, S("SQRT2"), V_num(M_SQRT2), 0);
    swfi_put(p, g, S("NaN"), V_num(NAN), PF_DONTENUM);
    swfi_put(p, g, S("Infinity"), V_num(INFINITY), PF_DONTENUM);
    def(p, g, "isNaN", n_isnan);
    def(p, g, "isFinite", n_isfinite);
    def(p, g, "parseInt", n_parseint);
    def(p, g, "parseFloat", n_parsefloat);
    def(p, g, "getTimer", n_gettimer);
    def(p, g, "eval", n_eval);
    def(p, g, "ASSetPropFlags", n_assetpropflags);
    def(p, g, "setInterval", n_setinterval);
    def(p, g, "setTimeout", n_settimeout);
    def(p, g, "clearInterval", n_clearinterval);
    def(p, g, "clearTimeout", n_clearinterval);
    def(p, g, "trace", n_nop);
    def(p, g, "updateAfterEvent", n_nop);

    cls(p, g, "MovieClip", n_nop, p->pMovieClip);
    cls(p, g, "Button", n_nop, p->pButton);
    static const struct { const char *n; Nat f; } mc[] = {{"gotoAndStop", mc_goto}, {"gotoAndPlay", mc_gotoplay}, {"play", mc_play},
        {"stop", mc_stop}, {"nextFrame", mc_next}, {"prevFrame", mc_prev}, {"attachMovie", mc_attach}, {"createEmptyMovieClip", mc_empty},
        {"duplicateMovieClip", mc_dup}, {"removeMovieClip", mc_remove}, {"unloadMovie", n_nop}, {"getNextHighestDepth", mc_nextdepth},
        {"getDepth", mc_getdepth}, {"getInstanceAtDepth", mc_atdepth}, {"swapDepths", mc_swapdepths}, {"hitTest", mc_hittest},
        {"getBounds", mc_getbounds}, {"getRect", mc_getbounds}, {"localToGlobal", mc_l2g}, {"globalToLocal", mc_g2l},
        {"setMask", mc_setmask}, {"createTextField", mc_createtext}, {"toString", mc_tostring}, {"getBytesLoaded", mc_bytes},
        {"getBytesTotal", mc_bytes}, {"loadMovie", n_nop}, {"startDrag", n_nop}, {"stopDrag", n_nop}, {"beginFill", mc_beginfill},
        {"endFill", mc_endfill}, {"moveTo", mc_moveto}, {"lineTo", mc_lineto}, {"lineStyle", mc_linestyle}, {"clear", mc_clear}, {"curveTo", mc_curveto},
        {"attachBitmap", n_nop}};
    for (size_t i = 0; i < sizeof mc / sizeof *mc; i++) def(p, p->pMovieClip, mc[i].n, mc[i].f);

    static const char *const ln[] = {"Key", "Mouse", "Selection", "Stage"};
    Obj *lo[4];
    for (int i = 0; i < 4; i++) {
        lo[i] = swfi_newobj(p);
        swfi_put(p, g, S(ln[i]), V_obj(lo[i]), PF_DONTENUM);
        swfi_put(p, lo[i], S("__which"), V_num(i), PF_DONTENUM);
        def(p, lo[i], "addListener", l_add);
        def(p, lo[i], "removeListener", l_remove);
    }
    def(p, lo[0], "isDown", k_isdown);
    def(p, lo[0], "getCode", k_getcode);
    def(p, lo[0], "getAscii", k_getascii);
    static const struct { const char *n; int v; } kc[] = {{"BACKSPACE", 8}, {"CAPSLOCK", 20}, {"CONTROL", 17}, {"DELETEKEY", 46}, {"DOWN", 40},
        {"END", 35}, {"ENTER", 13}, {"ESCAPE", 27}, {"HOME", 36}, {"INSERT", 45}, {"LEFT", 37}, {"PGDN", 34}, {"PGUP", 33},
        {"RIGHT", 39}, {"SHIFT", 16}, {"SPACE", 32}, {"TAB", 9}, {"UP", 38}};
    for (size_t i = 0; i < sizeof kc / sizeof *kc; i++) swfi_put(p, lo[0], S(kc[i].n), V_num(kc[i].v), 0);
    def(p, lo[1], "show", n_nop);
    def(p, lo[1], "hide", n_nop);
    def(p, lo[1], "getTopMostEntity", n_nop);
    def(p, lo[1], "getButtonsState", n_zero);
    def(p, lo[1], "setCursorType", n_nop);
    def(p, lo[2], "getFocus", sel_getfocus);
    def(p, lo[2], "setFocus", sel_setfocus);
    def(p, lo[2], "getControllerFocusGroup", n_zero);
    def(p, lo[2], "setControllerFocusGroup", n_nop);
    def(p, lo[2], "getControllerMaskByFocusGroup", n_one);
    def(p, lo[2], "getFocusBitmask", n_one);
    def(p, lo[2], "getFocusArray", n_array);
    def(p, lo[2], "findFocus", n_nop);
    def(p, lo[2], "setModalClip", n_nop);
    def(p, lo[2], "getCaretIndex", n_zero);
    def(p, lo[2], "setSelection", n_nop);
    def(p, lo[2], "captureFocus", n_nop);
    swfi_put(p, lo[2], S("numFocusGroups"), V_num(1), 0);
    float w, h;
    memcpy(&w, &p->h[2], 4);
    memcpy(&h, &p->h[3], 4);
    swfi_put(p, lo[3], S("width"), V_num(w), 0);
    swfi_put(p, lo[3], S("height"), V_num(h), 0);
    swfi_put(p, lo[3], S("scaleMode"), V_str(S("showAll")), 0);
    swfi_put(p, lo[3], S("align"), V_str(p->a.empty), 0);
    Val ra[4] = {V_num(0), V_num(0), V_num(w), V_num(h)}, sa[4] = {V_num(23), V_num(20), V_num(w), V_num(h)};
    swfi_put(p, lo[3], S("visibleRect"), n_point(p, V_undef(), 4, ra, NULL), 0);
    swfi_put(p, lo[3], S("safeRect"), n_point(p, V_undef(), 4, sa, NULL), 0);
    swfi_put(p, lo[3], S("originalRect"), n_point(p, V_undef(), 4, ra, NULL), 0);

    Obj *sys = swfi_newobj(p), *cap = swfi_newobj(p);
    swfi_put(p, g, S("System"), V_obj(sys), PF_DONTENUM);
    swfi_put(p, sys, S("capabilities"), V_obj(cap), 0);
    swfi_put(p, cap, S("numControllers"), V_num(1), 0);
    swfi_put(p, cap, S("screenResolutionX"), V_num(1280), 0);
    swfi_put(p, cap, S("screenResolutionY"), V_num(720), 0);

    Obj *fl = swfi_newobj(p), *ext = swfi_newobj(p), *geom = swfi_newobj(p), *disp = swfi_newobj(p), *ei = swfi_newobj(p);
    swfi_put(p, g, S("flash"), V_obj(fl), PF_DONTENUM);
    swfi_put(p, fl, S("external"), V_obj(ext), 0);
    swfi_put(p, fl, S("geom"), V_obj(geom), 0);
    swfi_put(p, fl, S("display"), V_obj(disp), 0);
    swfi_put(p, ext, S("ExternalInterface"), V_obj(ei), 0);
    swfi_put(p, ei, S("available"), V_bool(1), 0);
    def(p, ei, "call", ei_call);
    def(p, ei, "addCallback", ei_addcallback);
    cls(p, geom, "Point", n_point, swfi_newobj(p));
    cls(p, geom, "Rectangle", n_point, swfi_newobj(p));
    Obj *bd = cls(p, disp, "BitmapData", n_nop, swfi_newobj(p));
    def(p, bd, "loadBitmap", n_nop);
    Obj *mlp = swfi_newobj(p);
    cls(p, g, "MovieClipLoader", n_nop, mlp);
    def(p, mlp, "loadClip", ml_loadclip);
    def(p, mlp, "unloadClip", ml_unloadclip);
    def(p, mlp, "addListener", l_add);
    def(p, mlp, "removeListener", l_remove);
    swfi_text_lib(p);
}
