/* Doors that swing (osk-doors -> doors.osk): what moves in a DOOR base's model when it opens.
 *
 * A model's "Open" sequence turns some of its nodes. Each topmost such node becomes a mesh of its own (a part, in the
 * model's space as it is shut); the rest, if any, is the frame. A part at time t of the opening is drawn at
 * reference * part transform(t); the Close sequence is the opening backwards.
 *
 * Some scripted models rest the other way round: the retractable bridges and the PortGatePole03s lie in the NIF as their
 * "lower" / "open" animation leaves them, and a script's OnLoad raises or shuts them. Their keys are kept backwards
 * (OSK_DOORF_REVERSED: t = 0 the model as it is = lowered / open, t = 1 raised / shut), so that one nobody touched stands
 * as its model has it. Raised, it is in the way: each part's own collision (in the model's space, under the collision
 * key of the part's mesh) goes where the part is.
 *
 * Set pieces: models with the sequences AnimIdle01 / AnimTrans01 / AnimIdle02 (the keep hallway that falls in, the cave
 * bridge the dragon breaks) which a script's "PlayAnim02" brings down dozens of stones and boards, skinned one bone
 * each. Their DRAN row (OSK_DOORF_PIECES, no parts) says how long it takes and has the collision of the end state (the
 * frame); 'DPCE' has the model as it is before, as it is after, and each piece with its way from one to the other.
 *
 * Tables in doors.osk (osk/records.h):
 *   'DRAN' key = DOOR/ACTI/FURN/MSTT form   row = OskRecDoorAnim    lists = OSK_DOOR_KEYS x 7 f32 bits a part (position, quaternion xyzw)
 *   'DPCE' key = the same form     row = OskRecPieces      lists = the pieces (OskRecPiece), then OskRecPieces.keys x 8 s16
 *                                                          for each: centre (1/16 unit), 0, quaternion xyzw (1/32767)
 *   'DROP' key = REFR form         row = u32 1             doors that stand open when the game begins (ONAM)
 *   'DXAP' key = REFR form         row = OskRecList        lists = {REFR, DOOR base, f32 delay}: doors that are not scripted
 *                                                          and open when the key (a lever, a chain) is used
 *   'DWAL' key = REFR form         row = u32 layer         CollisionMarker boxes a person runs into (invisible walls)
 *   'DMDL' key = base form (DEST)  row = OskRecList        lists = OskRecDestModel (8 u32) for each destruction stage with a
 *                                                          replacement model (DSTD .. DMDL), in stage order. Additive
 *                                                          (doors format 4): an older doors.osk has no such table.
 *
 * Destruction models: from a stage on, the base is drawn with that stage's model instead of its own (and a stage without a
 * model keeps the one before). The mesh is meshes.osk's (osk-records lists the models for the meshes and collision stages,
 * dmdl_meshes_needed.txt), under osk_path_key("meshes/..."); its collision is collision.osk's under the mesh's collision key
 * when OSK_DMDLF_COLLISION. OSK_DMDLF_MISSING: the archives do not have the model: nothing is left of the thing.
 */
#pragma once
#include <osk/types.h>

#define OSK_DOOR_PARTS 16 /* 13: the floor that opens onto Blackreach (Raldbthar, Mzinchaleft) */
#define OSK_DOOR_KEYS 9 /* evenly spread over the opening, shut first */

enum { /* DOOR FNAM */
    OSK_DOORF_AUTOMATIC = 2, OSK_DOORF_HIDDEN = 4, OSK_DOORF_MINIMAL = 8, OSK_DOORF_SLIDING = 16,
    OSK_DOORF_WALL = 32 /* not a door: a wall a dragon comes through (FURN), opened once */,
    OSK_DOORF_SCRIPTED = 64 /* not a door: a gate, a bridge, a lever; a script's PlayAnimation moves it */,
    OSK_DOORF_REVERSED = 128 /* scripted, and the model rests open / lowered: t = 1 is shut / raised */,
    OSK_DOORF_PIECES = 256 /* scripted, a set piece: 'DPCE' has what is drawn; t = 1 is after */
};

typedef struct OskRecDoorPart {
    u32 mesh[2];    /* mesh key, low word first */
    u32 keys;       /* first f32 in the lists */
    u32 pad;
    f32 sphere[4];  /* shut, in the model's space */
} OskRecDoorPart;   /* 32 B */

typedef struct OskRecDoorAnim {
    u32 flags;              /* OSK_DOORF_* */
    f32 open_s, close_s;    /* how long it takes */
    u32 open_sound, close_sound; /* SNDR */
    u32 parts;
    u32 frame[2];           /* mesh key of what does not move (0 = nothing); its collision has the mesh's collision key */
    f32 frame_sphere[4];
    OskRecDoorPart part[OSK_DOOR_PARTS];
} OskRecDoorAnim;           /* 560 B */
OSK_STATIC_ASSERT(sizeof(OskRecDoorAnim) == 560, "OskRecDoorAnim size");

typedef struct OskRecPiece {
    u32 mesh[2];    /* mesh key; in the model's space, as it is when the fall begins */
    f32 sphere[4];  /* of that */
    f32 on, off;    /* seen between these parts of the way (0..1) */
} OskRecPiece;      /* 32 B */

typedef struct OskRecPieces {
    u32 count, keys;        /* keys each, evenly spread */
    u32 first;              /* first u32 in the lists */
    f32 col_t;              /* how far through the end state's collision comes in */
    u32 before[2], during[2], after[2]; /* mesh keys: the whole model before and after; what stays while it falls (0 = nothing) */
    f32 before_sphere[4], during_sphere[4], after_sphere[4];
} OskRecPieces;             /* 88 B */
OSK_STATIC_ASSERT(sizeof(OskRecPiece) == 32 && sizeof(OskRecPieces) == 88, "OskRecPieces size");
#define OSK_PIECE_U32S(keys) (8u + (keys) * 4u)

enum { /* OskRecDestModel.model_flags */
    OSK_DMDLF_COLLISION = 1u << 0, /* the model has something to bump into */
    OSK_DMDLF_MISSING = 1u << 1    /* not in the archives */
};
typedef struct OskRecDestModel {
    u8 stage;       /* the DSTD's position among the base's stages (0-based) */
    u8 index;       /* DSTD byte 1: the stage number scripts and conditions see (GetDestructionStage) */
    u8 flags;       /* DSTD byte 3: OSK_DSTS_* (osk/records_subrec.h) */
    u8 model_flags; /* OSK_DMDLF_* */
    u32 mesh[2];    /* osk_path_key of the model, low word first */
    f32 sphere[4];  /* bounds of the model, in its own space (radius 0: unknown) */
    u32 damage_stage; /* DSTD byte 2: the model's damage stage */
} OskRecDestModel;  /* 32 B */
OSK_STATIC_ASSERT(sizeof(OskRecDestModel) == 32, "OskRecDestModel size");
#define OSK_DEST_MODEL_U32S 8u
