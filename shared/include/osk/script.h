/* OpenSK-Vita compiled Papyrus runtime format (scripts.osk payloads), contract v1 (owner S, adopted 2026-12-08).
 * Included by the converter (C++17, tools/oskc/script_*.cpp) and the VM (C11, engine/script/).
 *
 * scripts.osk is an ordinary OSKP pak (pak.h). Entries (pak type OSK_ASSET_RAW until a type is assigned;
 * proposed OSK_ASSET_SCRIPT = 12):
 *   OSK_SCR_KEY_INDEX                  OskScrIndexHeader   global name table + class directory + natives
 *   osk_scr_class_key(class_name_id)   OskScrClassHeader   one per script (demand loaded, used in place)
 *   OSK_SCR_KEY_BINDINGS               OskScrBindHeader    ESM VMAD: form id -> attached scripts + properties,
 *                                                         quest stage / dialogue / package / scene fragments
 * All multi-byte values are little-endian; all `*_off` fields are byte offsets from the start of THEIR OWN
 * payload; every table is 4-byte aligned. Payloads are read with one read and used in place (read-only).
 *
 * NAMES. Every identifier that takes part in dispatch (class, function, state, property, event, variable
 * names used by VMAD) is interned once, case-folded to ASCII lowercase (Papyrus identifiers are
 * case-insensitive), into the global name table of the index. Name id 0 is "" (the default state / no
 * parent). String LITERALS (original case) live per class (OskScrClassHeader.str_*).
 *
 * CODE. Each function has a register frame: params first, then locals (including the compiler's ::temp
 * registers). Instructions are u32 words: header = op | argc << 8 | aux << 16, then argc operand words.
 * Operand word = kind << 28 | index (28 bits), see OSK_SCR_OPK_*. Jumps are resolved to absolute word
 * offsets inside the function (operand kind IMM). Calls whose target the converter can prove to be a
 * native (declared `Native` in the static type's class chain, which a script cannot override) become
 * OSK_SCR_OP_CALLNATIVE with a native table index; everything else is dynamic (state-aware lookup by
 * name id in the receiver instance's class chain).
 */
#ifndef OSK_SCRIPT_FORMAT_H
#define OSK_SCRIPT_FORMAT_H

#include <osk/hash.h>
#include <osk/types.h>

#define OSK_SCR_VERSION 1
#define OSK_SCR_ASSET_KIND 12u /* synthetic key kind (proposed OskAssetType OSK_ASSET_SCRIPT) */
#define OSK_SCR_MAGIC_INDEX OSK_FOURCC('O', 'S', 'C', 'I')
#define OSK_SCR_MAGIC_CLASS OSK_FOURCC('O', 'S', 'C', 'C')
#define OSK_SCR_MAGIC_BIND OSK_FOURCC('O', 'S', 'C', 'B')
#define OSK_SCR_MAGIC_SAVE OSK_FOURCC('O', 'S', 'C', 'S')
#define OSK_SCR_NONE 0xFFFFFFFFu

static inline u64 osk_scr_index_key(void) { return osk_synth_key(OSK_SCR_ASSET_KIND, 1, 0, 0); }
static inline u64 osk_scr_class_key(u32 class_name_id) { return osk_synth_key(OSK_SCR_ASSET_KIND, 2, class_name_id, 0); }
static inline u64 osk_scr_bindings_key(void) { return osk_synth_key(OSK_SCR_ASSET_KIND, 3, 0, 0); }

/* ---- values -------------------------------------------------------------------------------------- */
typedef enum OskScrType {
    OSK_SCR_T_NONE = 0,
    OSK_SCR_T_INT = 1,
    OSK_SCR_T_FLOAT = 2,
    OSK_SCR_T_BOOL = 3,
    OSK_SCR_T_STRING = 4, /* runtime: VM string handle; in image constant pools: class literal index */
    OSK_SCR_T_OBJECT = 5, /* u = form id (0 = None); aux = alias index + 1 (0 = the form itself) */
    OSK_SCR_T_ARRAY = 6,  /* runtime: VM array handle (0 = None); in bindings: offset of OskScrBindArray */
    OSK_SCR_T_COUNT
} OskScrType;

/* 8-byte tagged value (constants, initial values, VMAD property values; the VM uses the same layout). */
typedef struct OskScrValue {
    u8 type;  /* OskScrType */
    u8 elem;  /* arrays: element OskScrType */
    u16 aux;  /* objects: alias index + 1 */
    union {
        s32 i;
        f32 f;
        u32 u;
    } v;
} OskScrValue;
OSK_STATIC_ASSERT(sizeof(OskScrValue) == 8, "OskScrValue size");

/* Declared type of a register / variable / property / return value. Object types also carry the class
 * name id (OskScrVar.type_name / instruction operands); arrays use OSK_SCR_T_ARRAY with elem type. */
typedef struct OskScrTypeRef {
    u8 type;
    u8 elem;
    u16 pad;
    u32 class_name; /* object (or object-array) class name id, else 0 */
} OskScrTypeRef;

/* ---- index payload ------------------------------------------------------------------------------- */
typedef struct OskScrIndexHeader {
    u32 magic, version, size, flags;
    u32 name_count;
    u32 name_off_off;  /* u32[name_count] offsets of NUL-terminated lowercase names (into this payload) */
    u32 name_hash_off; /* OskScrNameHash[name_count] sorted by (hash, id): lookup by string */
    u32 class_count;
    u32 class_off;     /* OskScrClassDir[class_count] sorted by name id */
    u32 native_count;
    u32 native_off;    /* OskScrNative[native_count] sorted by (class_name, func_name); index = native id */
    u32 builtin_names[16]; /* name ids of names the VM needs (OSK_SCR_BN_*), 0 if absent */
    u32 reserved[4];
} OskScrIndexHeader;

enum { /* builtin_names slots */
    OSK_SCR_BN_ONBEGINSTATE = 0,
    OSK_SCR_BN_ONENDSTATE,
    OSK_SCR_BN_ONINIT,
    OSK_SCR_BN_ONUPDATE,
    OSK_SCR_BN_ONACTIVATE,
    OSK_SCR_BN_ONLOAD,
    OSK_SCR_BN_ONCELLLOAD,
    OSK_SCR_BN_ONTRIGGERENTER,
    OSK_SCR_BN_ONTRIGGERLEAVE,
    OSK_SCR_BN_GOTOSTATE,
    OSK_SCR_BN_GETSTATE,
    OSK_SCR_BN_ONUPDATEGAMETIME,
    OSK_SCR_BN_COUNT
};

typedef struct OskScrNameHash {
    u32 hash; /* osk_scr_name_hash(lowercase name) */
    u32 id;
} OskScrNameHash;

/* FNV-1a 32 over the ASCII-lowercased bytes. */
static inline u32 osk_scr_name_hash(const char *s, u32 len) {
    u32 h = 2166136261u;
    for (u32 i = 0; i < len; i++) {
        u8 c = (u8)s[i];
        if (c >= 'A' && c <= 'Z') c = (u8)(c + 32);
        h = (h ^ c) * 16777619u;
    }
    return h;
}

typedef struct OskScrClassDir {
    u32 name;        /* class name id */
    u32 parent;      /* parent class name id, 0 = none */
    u32 size;        /* class payload size */
    u32 flags;       /* OSK_SCR_CF_* */
    u64 key;         /* pak key of the class payload (osk_scr_class_key(name)) */
} OskScrClassDir;

enum {
    OSK_SCR_CF_NATIVE_BASE = 1u << 0, /* declares native functions (engine base type: Form, Actor, Quest...) */
    OSK_SCR_CF_FRAGMENT = 1u << 1,    /* QF_/TIF_/PF_/SF_/PRKF_ fragment script */
    OSK_SCR_CF_HIDDEN = 1u << 2
};

typedef struct OskScrNative {
    u32 class_name;  /* declaring class name id ("objectreference") */
    u32 func_name;   /* function name id ("enable") */
    u16 flags;       /* OSK_SCR_FF_GLOBAL ... */
    u8 param_count;
    u8 ret_type;     /* OskScrType */
    u32 ref_count;   /* static call sites in the converted set (census) */
} OskScrNative;

/* ---- class payload ------------------------------------------------------------------------------- */
typedef struct OskScrClassHeader {
    u32 magic, version, size;
    u32 name, parent, auto_state; /* name ids */
    u32 flags;                    /* OSK_SCR_CF_* */
    u16 var_base;                 /* absolute slot of the first own variable (sum of ancestors' var_count) */
    u16 var_count;
    u32 var_off;                  /* OskScrVar[var_count]; slot = var_base + i */
    u32 prop_count, prop_off;     /* OskScrProp[] sorted by name id */
    u32 state_count, state_off;   /* OskScrState[] sorted by name id (state "" = id 0 first) */
    u32 func_count, func_off;     /* OskScrFunc[] */
    u32 const_count, const_off;   /* OskScrValue[] (int/float/bool/none) */
    u32 str_count, str_off;       /* u32[str_count] offsets of NUL-terminated literals */
    u32 type_count, type_off;     /* OskScrTypeRef[] referenced by functions (reg types) and casts */
    u32 code_words, code_off;     /* u32[] instruction stream for all functions */
    u32 reserved[2];
} OskScrClassHeader;

typedef struct OskScrVar {
    u32 name;  /* name id (e.g. "::count_var") */
    u32 type;  /* index into the class type table */
    OskScrValue init;
} OskScrVar;

enum { OSK_SCR_PF_READ = 1, OSK_SCR_PF_WRITE = 2, OSK_SCR_PF_AUTO = 4 };

typedef struct OskScrProp {
    u32 name;
    u32 type;       /* type table index */
    u16 flags;      /* OSK_SCR_PF_* */
    u16 var_slot;   /* absolute instance slot of the auto variable, 0xFFFF if not auto */
    u32 getter;     /* function index in this class, OSK_SCR_NONE if none */
    u32 setter;
} OskScrProp;

typedef struct OskScrState {
    u32 name;       /* state name id, 0 = default state */
    u32 method_count;
    u32 method_off; /* OskScrMethod[] sorted by name id */
} OskScrState;

typedef struct OskScrMethod {
    u32 name;
    u32 func;  /* index into OskScrFunc[] */
} OskScrMethod;

enum {
    OSK_SCR_FF_GLOBAL = 1u << 0,
    OSK_SCR_FF_NATIVE = 1u << 1,
    OSK_SCR_FF_GETTER = 1u << 2,
    OSK_SCR_FF_SETTER = 1u << 3
};

typedef struct OskScrFunc {
    u32 name;         /* name id (getters/setters: the property name) */
    u16 flags;        /* OSK_SCR_FF_* */
    u16 param_count;
    u16 reg_count;    /* params + locals */
    u16 ret_type;     /* type table index */
    u32 reg_type_off; /* u32[reg_count] type table indices (offset into this payload) */
    u32 code_start;   /* word index into the class code stream */
    u32 code_words;
    u32 native_id;    /* native functions: index into the index's native table, else OSK_SCR_NONE */
    u32 max_args;     /* largest call argument count in the body (frame sizing) */
} OskScrFunc;

/* ---- instructions -------------------------------------------------------------------------------- */
/* Opcodes 0x00..0x23 keep the .pex numbering and operand order; OSK-specific opcodes follow. */
typedef enum OskScrOp {
    OSK_SCR_OP_NOP = 0x00,
    OSK_SCR_OP_IADD, OSK_SCR_OP_FADD, OSK_SCR_OP_ISUB, OSK_SCR_OP_FSUB, OSK_SCR_OP_IMUL, OSK_SCR_OP_FMUL,
    OSK_SCR_OP_IDIV, OSK_SCR_OP_FDIV, OSK_SCR_OP_IMOD,
    OSK_SCR_OP_NOT = 0x0A, OSK_SCR_OP_INEG, OSK_SCR_OP_FNEG, OSK_SCR_OP_ASSIGN,
    OSK_SCR_OP_CAST,        /* dest src; aux = type table index of the destination type */
    OSK_SCR_OP_CMP_EQ = 0x0F, OSK_SCR_OP_CMP_LT, OSK_SCR_OP_CMP_LE, OSK_SCR_OP_CMP_GT, OSK_SCR_OP_CMP_GE,
    OSK_SCR_OP_JMP = 0x14,  /* target */
    OSK_SCR_OP_JMPT,        /* cond target */
    OSK_SCR_OP_JMPF,
    OSK_SCR_OP_CALLMETHOD,  /* NAME fn, self, dest, args...; aux = type index of the static receiver type */
    OSK_SCR_OP_CALLPARENT,  /* NAME fn, dest, args... (calls the parent class's implementation on self) */
    OSK_SCR_OP_CALLSTATIC,  /* NAME class, NAME fn, dest, args... (script-defined global function) */
    OSK_SCR_OP_RETURN,      /* value */
    OSK_SCR_OP_STRCAT,      /* dest a b (a, b converted to strings) */
    OSK_SCR_OP_PROPGET,     /* NAME prop, obj, dest; aux = static receiver type index */
    OSK_SCR_OP_PROPSET,     /* NAME prop, obj, value; aux = static receiver type index */
    OSK_SCR_OP_ARRAY_CREATE,     /* dest size; aux = type index of the array type */
    OSK_SCR_OP_ARRAY_LENGTH,     /* dest array */
    OSK_SCR_OP_ARRAY_GETELEMENT, /* dest array index */
    OSK_SCR_OP_ARRAY_SETELEMENT, /* array index value */
    OSK_SCR_OP_ARRAY_FINDELEMENT,  /* array dest value start */
    OSK_SCR_OP_ARRAY_RFINDELEMENT, /* array dest value start */
    OSK_SCR_OP_CALLNATIVE = 0x24,  /* IMM native_id, self (NONE for globals), dest, args... */
    OSK_SCR_OP_COUNT
} OskScrOp;

enum OskScrOperandKind {
    OSK_SCR_OPK_REG = 0,   /* frame register */
    OSK_SCR_OPK_VAR = 1,   /* instance variable slot (absolute) */
    OSK_SCR_OPK_CONST = 2, /* class constant pool */
    OSK_SCR_OPK_STR = 3,   /* class string literal */
    OSK_SCR_OPK_NAME = 4,  /* global name id */
    OSK_SCR_OPK_SELF = 5,  /* the executing object */
    OSK_SCR_OPK_NONE = 6,  /* None value / discarded destination (::NoneVar) */
    OSK_SCR_OPK_STATE = 7, /* the instance's current state name (::state), as a string */
    OSK_SCR_OPK_IMM = 8,   /* signed 28-bit integer immediate (also jump targets, native ids) */
    OSK_SCR_OPK_BOOL = 9   /* boolean immediate */
};

#define OSK_SCR_OPERAND(kind, idx) (((u32)(kind) << 28) | ((u32)(idx) & 0x0FFFFFFFu))
#define OSK_SCR_OPERAND_KIND(w) ((w) >> 28)
#define OSK_SCR_OPERAND_INDEX(w) ((w) & 0x0FFFFFFFu)
static inline s32 osk_scr_operand_imm(u32 w) { return ((s32)(w << 4)) >> 4; }
#define OSK_SCR_INSN(op, argc, aux) ((u32)(op) | ((u32)(argc) << 8) | ((u32)(aux) << 16))

/* ---- bindings payload (from ESM VMAD) ------------------------------------------------------------- */
typedef struct OskScrBindHeader {
    u32 magic, version, size;
    u32 form_count;
    u32 form_off;     /* OskScrBindForm[form_count] sorted by form id */
    u32 missing_classes; /* VMAD script names with no compiled class (census) */
    u32 reserved[2];
} OskScrBindHeader;

typedef enum OskScrBindKind {
    OSK_SCR_BK_OTHER = 0, OSK_SCR_BK_QUST, OSK_SCR_BK_REFR, OSK_SCR_BK_ACHR, OSK_SCR_BK_ACTI, OSK_SCR_BK_NPC_,
    OSK_SCR_BK_PACK, OSK_SCR_BK_INFO, OSK_SCR_BK_SCEN, OSK_SCR_BK_PERK, OSK_SCR_BK_COUNT
} OskScrBindKind;

typedef struct OskScrBindForm {
    u32 form_id;     /* load-order form id */
    u16 kind;        /* OskScrBindKind */
    u16 attach_count;
    u32 attach_off;  /* OskScrBindAttach[attach_count] */
    u32 frag_count;
    u32 frag_off;    /* OskScrBindFrag[frag_count] */
} OskScrBindForm;

/* A reference can take a script of its base's away (VMAD script status 2, "removed"; 253 do in Skyrim.esm): the row then
 * only names the class, which is not to be attached to the reference. */
#define OSK_SCR_ATTACH_REMOVED 0xFFFFu
typedef struct OskScrBindAttach {
    u32 class_name;  /* name id */
    u16 alias;       /* quest alias index + 1 (0 = the form itself), or OSK_SCR_ATTACH_REMOVED */
    u16 prop_count;
    u32 prop_off;    /* OskScrBindProp[prop_count] */
} OskScrBindAttach;

typedef struct OskScrBindProp {
    u32 name;        /* property name id */
    OskScrValue value; /* arrays: type ARRAY, v.u = offset of OskScrBindArray; strings: v.u = offset of literal */
} OskScrBindProp;

typedef struct OskScrBindArray {
    u32 count;
    u32 elem;        /* OskScrType */
    /* OskScrValue values[count] follow */
} OskScrBindArray;

typedef enum OskScrFragKind {
    OSK_SCR_FK_STAGE = 0,  /* QUST: index = stage, log = log entry index */
    OSK_SCR_FK_BEGIN = 1,  /* INFO/PACK/SCEN begin */
    OSK_SCR_FK_END = 2,    /* INFO/PACK/SCEN end */
    OSK_SCR_FK_CHANGE = 3, /* PACK on change */
    OSK_SCR_FK_PHASE_BEGIN = 4, /* SCEN phase (index) begin */
    OSK_SCR_FK_PHASE_END = 5,
    OSK_SCR_FK_PERK = 6
} OskScrFragKind;

typedef struct OskScrBindFrag {
    u16 kind;        /* OskScrFragKind */
    u16 index;
    s32 log;
    u32 class_name;  /* fragment script name id */
    u32 func_name;   /* fragment function name id ("fragment_12") */
} OskScrBindFrag;

/* ---- save format (VM persistence, see docs/script/README.md) -------------------------------------
 * OskScrSaveHeader, then sections, each {u32 fourcc, u32 count, ...}: 'VMST' (clocks, random state), 'INST', 'TIMR',
 * 'TIMG' (game time), 'STK2' (threads), 'EVNT' (queued events) and what those leave out. Names are stored as strings (not
 * ids) so saves survive re-conversion; equal strings and the variable names of a class are stored once, later ones say
 * where (version 2). The exact layout: docs/save/SAVE_FORMAT.md, QUST; the code: osk_script_save in script_vm.c. */
typedef struct OskScrSaveHeader {
    u32 magic, version, size, section_count;
} OskScrSaveHeader;

#endif
