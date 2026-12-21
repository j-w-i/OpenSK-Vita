/* Internals shared by swf_vm.c (values, scripts), swf_lib.c (built-in classes), swf_clip.c (display list), swf_text.c */
#pragma once
#include "swf.h"
#include <math.h>
#include <osk/utf8.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef SwfPlayer P;
typedef SwfVal Val;
typedef SwfStr Str;
typedef SwfObj Obj;

struct SwfStr {
    Str *next;
    u32 hash, len;
    u8 mark, keep;
    char c[1];
};

enum { K_OBJ, K_FUNC, K_ARR, K_CLIP, K_SUPER, K_SCOPE };
enum { PF_DONTENUM = 1, PF_DONTDEL = 2, PF_RO = 4, PF_ACC = 8 };

typedef struct Prop {
    Str *k;
    Val v;          /* PF_ACC: v.o = getter */
    Obj *set;
    u8 flags;
} Prop;

struct SwfObj {
    Obj *next, *proto;
    Prop *props;
    u16 *idx;       /* open-addressed index over props, size nidx (power of two), 0xFFFF free */
    u16 n, cap, nidx, live;
    u8 kind, mark;
};

typedef Val (*Nat)(P *p, Val self, int argc, const Val *argv, Obj *callee);

typedef struct Pool { const u8 *at; Str **s; u32 n; struct Pool *next; } Pool;

typedef struct Func {
    Obj o;
    Nat nat;
    SwfNative host;
    const u8 *code;
    u32 len;
    Pool *pool;
    Obj *scope;     /* enclosing activation */
    Obj *clip;
    const u8 *params;
    u16 nparams, flags;
    u8 nregs, f2, need_act;
} Func;

typedef struct Arr { Obj o; Val *v; u32 n, cap; } Arr;
typedef struct Super { Obj o; Val self; Obj *home; } Super;
typedef struct Scope { Obj o; Obj *outer; } Scope;

typedef struct Fmt { u16 font; u8 align, under; float size, leading, spacing, lm, rm, indent; u32 rgb; } Fmt; /* rgb 0xBBGGRR */
typedef struct Run { u32 at, len; Fmt f; int img; } Run;
typedef struct GlyphPos { u16 font, gi; float x, y, size; u32 rgb; } GlyphPos;
typedef struct Line { float x, y, w, asc, desc, lead; u32 at, len; } Line;

typedef struct Text {
    float x0, y0, x1, y1; /* box, stage px of its own space */
    char *s;              /* plain text, UTF-8 */
    char *html_src;
    u32 len;
    Run *run;
    u32 nrun;
    Fmt def;
    u8 html, multiline, wrap, autosize /* 0 none 1 left 2 center 3 right */, shrink, valign, dirty, embed, select;
    u8 alpha, vauto;
    float scroll;
    GlyphPos *g;
    u32 ng, cg;
    Line *ln;
    u32 nln, cln;
    float tw, th;
    int maxchars, scroll_line;
} Text;

typedef struct SwfVecQuad {
    float x[4], y[4];
    u32 rgba; /* 0xAABBGGRR */
} SwfVecQuad;

typedef struct SwfVec {
    SwfVecQuad *quads;
    u32 nquad, cquad;
    /* current pen & fill/stroke state */
    float px, py;
    int has_pen;
    int filling;
    u32 fill_rgba;
    float fill_x[64], fill_y[64];
    u32 nfill;
    float line_w;
    u32 line_rgba;
    float b[4]; /* cached local bounding box */
    int has_b;
} SwfVec;

typedef struct Clip {
    Obj o;
    u32 ch;
    u8 kind; /* 1 shape, 2 sprite, 3 text, 4 morphshape */
    u8 visible, playing, gone, timeline, moved, loaded, recolored, has_enter, picture;
    struct Clip *parent;
    s32 depth;
    u32 clip_depth;
    Str *name;
    struct Clip **kid;
    u16 nkid, ckid;
    u16 frame, nframes;
    const u32 *place;
    float m[6]; /* a b c d tx ty */
    float xs, ys, rot;
    float mul[4], add[4];
    float morph_ratio; /* 0..1 MorphShape interpolation ratio */
    struct Clip *mask;
    Text *tx;
    SwfVec *vec; /* lazily allocated only when script uses beginFill/lineStyle/moveTo/lineTo/curveTo */
    u32 inst;
} Clip;

typedef struct Job { Clip *c; const u8 *code; u32 len; u8 kind; } Job; /* kind 0 construct, 1 load, 2 code */
typedef struct Timer { u32 id; Val obj, fn; Val argv[4]; int argc; double every, at; u8 once; } Timer;

#define SWF_ATOMS(X) \
    X(prototype) X(constructor) X(__proto__) X(__constructor__) X(length) X(toString) X(valueOf) X(this) X(super) \
    X(arguments) X(_root) X(_global) X(_parent) X(_level0) X(undefined) X(callee) \
    X(_x) X(_y) X(_xscale) X(_yscale) X(_rotation) X(_alpha) X(_visible) X(_width) X(_height) X(_name) \
    X(_currentframe) X(_currentFrame) X(_totalframes) X(_xmouse) X(_ymouse) X(_target) X(_framesloaded) X(_url) \
    X(text) X(htmlText) X(textColor) X(textWidth) X(textHeight) X(autoSize) X(multiline) X(wordWrap) X(html) \
    X(scroll) X(maxscroll) X(bottomScroll) X(textAutoSize) X(verticalAlign) X(verticalAutoSize) X(maxChars) \
    X(numLines) X(onLoad) X(onUnload) X(onEnterFrame) X(onKeyDown) X(onKeyUp) X(onMouseDown) X(onMouseUp) X(onMouseMove) \
    X(onPress) X(onRelease) X(onRollOver) X(onRollOut) X(onReleaseOutside) X(onSetFocus) X(onKillFocus) \
    X(x) X(y) X(width) X(height) X(font) X(size) X(color) X(align) X(leading) X(letterSpacing) X(kerning) X(bold) X(italic) \
    X(underline) X(leftMargin) X(rightMargin) X(indent) X(ascent) X(descent) X(xMin) X(xMax) X(yMin) X(yMax) \
    X(message) X(name) X(instance) X(_listeners) X(call) X(apply) X(left) X(right) X(center) X(none) X(shrink) X(fit)

#ifdef __cplusplus
#define this this_
#endif
struct SwfPlayer {
    const u8 *pak;
    u32 size;
    const u32 *h;
    SwfExt ext;
    void *user;
    /* heap */
    Obj *objs;
    u32 nobj, gc_at;
    Str **strtab;
    u32 nstr, strcap;
    size_t heap;
    Pool *pools;
    struct {
#define X(n) Str *n;
        SWF_ATOMS(X)
#undef X
        Str *empty;
    } a;
    Obj *global;
    Obj *pObject, *pFunction, *pArray, *pString, *pNumber, *pBoolean, *pMovieClip, *pTextField, *pTextFormat, *pButton;
    Clip *root;
    Val *stack;
    int sp, stack_cap;
    Val greg[4];
    int depth;
    u32 ops, budget, total_ops, errors, quads;
    /* display */
    Job *q[2];
    u32 nq[2], cq[2], hq[2];
    int draining;
    Timer *timer;
    u32 ntimer, ctimer, timer_id;
    double now;
    float acc;
    u32 inst;
    Val focus;
    int key_code;
    u8 keys[256];
    float mx, my;
    Clip *hover, *press;
    Obj *listeners_key, *listeners_mouse, *listeners_sel, *listeners_stage;
    Obj *classes, *callbacks;
    float scale, stage_x, stage_y;
    u32 rnd;
    char tmp[64];
};
#ifdef __cplusplus
#undef this
#endif

/* vm */
static inline Val V_undef(void) { Val v; v.t = SWF_UNDEF; v.n = 0; return v; }
static inline Val V_null(void) { Val v; v.t = SWF_NULL; v.n = 0; return v; }
static inline Val V_num(double n) { Val v; v.t = SWF_NUM; v.n = n; return v; }
static inline Val V_bool(int b) { Val v; v.t = SWF_BOOL; v.n = 0; v.b = !!b; return v; }
static inline Val V_str(Str *s) { Val v; v.t = SWF_STR; v.n = 0; v.s = s; return v; }
static inline Val V_obj(Obj *o) { Val v; v.n = 0; v.t = o ? SWF_OBJ : SWF_UNDEF; v.o = o; return v; }
static inline Val V_clip(Clip *c) { return c ? V_obj(&c->o) : V_undef(); }
Str *swfi_str(P *p, const char *s, size_t n);
Str *swfi_cstr(P *p, const char *s);
void *swfi_alloc_obj(P *p, size_t size, int kind, Obj *proto);
Prop *swfi_own(Obj *o, Str *k);
Prop *swfi_find(Obj *o, Str *k, Obj **home);
Prop *swfi_put(P *p, Obj *o, Str *k, Val v, u8 flags);
void swfi_del(Obj *o, Str *k);
Val swfi_get(P *p, Val base, Str *k, Obj **home);
void swfi_set(P *p, Val base, Str *k, Val v);
Val swfi_call(P *p, Obj *fn, Val self, int argc, const Val *argv, Obj *home);
Val swfi_callm(P *p, Val base, Str *name, int argc, const Val *argv);
Val swfi_construct(P *p, Obj *fn, int argc, const Val *argv);
double swfi_num(P *p, Val v);
int swfi_bool(P *p, Val v);
Str *swfi_tostr(P *p, Val v);
int swfi_equal(P *p, Val a, Val b, int strict);
s32 swfi_int(P *p, Val v);
void swfi_run(P *p, Clip *c, const u8 *code, u32 len);
void swfi_gc(P *p);
Obj *swfi_newobj(P *p);
Arr *swfi_newarr(P *p);
void swfi_arr_push(P *p, Arr *a, Val v);
Obj *swfi_native(P *p, Nat n);
Val swfi_resolve(P *p, Clip *base, const char *path);
static inline int is_func(Val v) { return v.t == SWF_OBJ && v.o->kind == K_FUNC; }
static inline Clip *as_clip(Val v) { return v.t == SWF_OBJ && v.o->kind == K_CLIP ? (Clip *)v.o : NULL; }
static inline Arr *as_arr(Val v) { return v.t == SWF_OBJ && v.o->kind == K_ARR ? (Arr *)v.o : NULL; }
/* lib */
void swfi_lib(P *p);
void swfi_broadcast(P *p, Obj *list, Str *ev, int argc, const Val *argv);
/* clip */
#define PAK(p, off) ((const void *)((p)->pak + (off)))
static inline const u32 *char_rec(P *p, u32 ch) { return (const u32 *)PAK(p, p->h[6]) + ch * 2; }
int swfi_clip_get(P *p, Clip *c, Str *k, Val *out);
int swfi_clip_set(P *p, Clip *c, Str *k, Val v);
Clip *swfi_clip_child(Clip *c, Str *name);
Clip *swfi_place(P *p, Clip *parent, u32 ch, s32 depth, Str *name, const u32 *place, Val init, int immediate);
void swfi_remove(P *p, Clip *c);
void swfi_goto(P *p, Clip *c, int frame);
int swfi_label(P *p, Clip *c, Val v);
void swfi_drain(P *p);
void swfi_path(Clip *c, char *out, size_t n);
void swfi_sort_kid(Clip *c);
int swfi_bounds(P *p, Clip *c, const float *m, float b[4], int any);
void swfi_world(Clip *c, float m[6]);
void swfi_mul(const float *a, const float *b, float *o);
u32 swfi_export(P *p, const char *name);
/* vector drawing & morph helpers */
void swfi_vec_free(SwfVec *v);
void swfi_vec_clear(Clip *c);
void swfi_vec_begin_fill(Clip *c, u32 rgb, float alpha_pct);
void swfi_vec_line_style(Clip *c, float thickness, u32 rgb, float alpha_pct);
void swfi_vec_move_to(Clip *c, float x, float y);
void swfi_vec_line_to(Clip *c, float x, float y);
void swfi_vec_curve_to(Clip *c, float cx, float cy, float ax, float ay);
void swfi_vec_end_fill(Clip *c);
void swfi_morph_lerp_rect(const float a[4], const float b[4], float ratio, float out[4]);
u32 swfi_morph_lerp_rgba(u32 c0, u32 c1, float ratio);
/* text */
Text *swfi_text_new(P *p, u32 ch);
void swfi_text_free(Text *t);
void swfi_text_set(P *p, Clip *c, const char *s, int html);
int swfi_text_get_prop(P *p, Clip *c, Str *k, Val *out);
int swfi_text_set_prop(P *p, Clip *c, Str *k, Val v);
void swfi_text_layout(P *p, Text *t);
void swfi_text_draw(P *p, Text *t, const float *m, const float *mul, const float *add, SwfEmit emit, void *user, const float *clip,
                    const u32 *shadow /* {rgba, dx, dy, blur, strength} or NULL */);
void swfi_text_lib(P *p);
const char *swfi_translate(P *p, const char *s);

#ifdef __cplusplus
}
#endif
