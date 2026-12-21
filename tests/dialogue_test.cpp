// Q2 tests: synthetic ESM (QUST with conditions + condition alias, NPC_/VTYP/ACHR, DIAL/INFO with CTDA, SCEN with
// a dialogue + timer action, SMEN/SMQN script event) -> records tables (dialogue_records.cpp) -> quest runtime
// (conditions, condition alias fill, story manager, scenes) -> engine/dialogue (greeting, topic list, voice key).
// No Bethesda data.
#include "oskc_world_builders.h"

#include "oskc/records_convert.h"
#include "oskc/script_compile.h"

#include <osk/hash.h>
#include <osk/records_dialogue.h>

extern "C" {
#include "audio/audio.h" // C header without extern "C" guards
}
#include "common/pak_writer.h"
#include "dialogue/dialogue.h"
#include "quest/quest.h"
extern "C" {
#include "quest/quest_internal.h" // T-QUEST8: optional tables
}
#include "script/script_vm.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using namespace osk;
namespace esm = osk::esm;

enum : u32 {
    Q_MAIN = 0xB00, Q_EVENT = 0xB01, NPC_A = 0xB10, NPC_B = 0xB11, VT_MALE = 0xB20, ACHR_A = 0xB30, ACHR_B = 0xB31,
    FAC = 0xB40, GLB = 0xB41, D_HELLO = 0xB50, D_TOPIC = 0xB51, D_SCENE = 0xB52, I_HELLO = 0xB60, I_TOPIC = 0xB61,
    I_TOPIC_LATE = 0xB62, I_SCENE = 0xB63, BR = 0xB70, SC = 0xB80, SM_EV = 0xB90, SM_Q = 0xB91, KW_EV = 0xBA0, WCELL = 0xBB0,
    STAT = 0xBC0, FL_A = 0xBD0, D_SHOUT = 0xB53, I_SHOUT = 0xB64, SHOU_A = 0xBE0, SHOU_B = 0xBE1,
    D_OFFER = 0xB54, D_YES = 0xB55, D_AWAY = 0xB56, I_OFFER = 0xB65, I_YES = 0xB66, I_AWAY = 0xB67
};

static Bytes ctda(u8 op, u8 flags, f32 value, u16 func, u32 p1, u32 p2 = 0, u32 run_on = 0, u32 ref = 0, s32 p3 = -1) {
    return sub("CTDA", cat({pod((u8)((op << 5) | flags)), Bytes(3, 0), pod(value), pod(func), pod((u16)0), pod(p1), pod(p2),
                            pod(run_on), pod(ref), pod(p3)}));
}

static Bytes make_plugin() {
    Bytes glob = group(label_tag("GLOB"), 0, record("GLOB", 0, GLB, cat({sub("EDID", zs("TestGlob")), sub("FNAM", Bytes{'f'}), sub("FLTV", pod(2.f))})));
    Bytes fact = group(label_tag("FACT"), 0, record("FACT", 0, FAC, cat({sub("EDID", zs("TownFaction")), sub("DATA", pod((u32)0))})));
    Bytes kywd = group(label_tag("KYWD"), 0, record("KYWD", 0, KW_EV, sub("EDID", zs("EventKW"))));
    Bytes vtyp = group(label_tag("VTYP"), 0, record("VTYP", 0, VT_MALE, sub("EDID", zs("MaleNord"))));
    Bytes stat = group(label_tag("STAT"), 0, record("STAT", 0, STAT, sub("EDID", zs("Marker"))));
    // T-QUEST3: a form list holding Alvor's NPC_ (event data IsInList)
    Bytes flst = group(label_tag("FLST"), 0, record("FLST", 0, FL_A, cat({sub("EDID", zs("AlvorList")), sub("LNAM", pod((u32)NPC_A))})));
    auto npc = [](u32 id, const char *edid, const char *name, bool faction) {
        Bytes b = cat({sub("EDID", zs(edid)), sub("FULL", zs(name)), sub("VTCK", pod((u32)VT_MALE))});
        if (faction) b = cat({b, sub("SNAM", cat({pod((u32)FAC), pod((u8)1), Bytes(3, 0)}))});
        return record("NPC_", 0, id, b);
    };
    Bytes npcs = group(label_tag("NPC_"), 0, cat({npc(NPC_A, "Alvor", "Alvor", true), npc(NPC_B, "Sigrid", "Sigrid", false)}));
    // main quest: dialogue condition GetGlobalValue(GLB) >= 2; alias 0 = actor in TownFaction (condition fill);
    // scene SC begins on quest start
    Bytes q = cat({sub("EDID", zs("TestDialogueQuest")), sub("FULL", zs("Talk")),
                   sub("DNAM", cat({pod((u16)OSK_QUST_F_START_GAME_ENABLED), pod((u8)40), pod((u8)0), pod((u32)0), pod((u32)6)})),
                   ctda(OSK_COND_GE, 0, 2.f, OSK_CF_GET_GLOBAL_VALUE, GLB), sub("NEXT", {}),
                   sub("INDX", cat({pod((u16)0), pod((u8)OSK_QSTAGE_F_START_UP), pod((u8)0)})), sub("QSDT", pod((u8)0)),
                   sub("INDX", cat({pod((u16)10), pod((u8)0), pod((u8)0)})), sub("QSDT", pod((u8)0)),
                   sub("ANAM", pod((u32)1)),
                   sub("ALST", pod((u32)0)), sub("ALID", zs("Smith")), sub("FNAM", pod((u32)0)),
                   ctda(OSK_COND_EQ, 0, 1.f, OSK_CF_GET_IN_FACTION, FAC), sub("ALED", {})});
    // event quest: started by a script event (SMEN SCPT -> SMQN), alias 0 filled from event data R1
    Bytes qe = cat({sub("EDID", zs("TestEventQuest")), sub("ENAM", pod((u32)OSK_FOURCC('S', 'C', 'P', 'T'))),
                    sub("DNAM", cat({pod((u16)0), pod((u8)10), pod((u8)0), pod((u32)0), pod((u32)6)})),
                    sub("INDX", cat({pod((u16)0), pod((u8)OSK_QSTAGE_F_START_UP), pod((u8)0)})), sub("QSDT", pod((u8)0)),
                    sub("ANAM", pod((u32)1)), sub("ALST", pod((u32)0)), sub("ALID", zs("Who")), sub("FNAM", pod((u32)0)),
                    sub("ALFE", pod((u32)OSK_FOURCC('S', 'C', 'P', 'T'))), sub("ALFD", pod((u32)('R' | ('1' << 8)))),
                    ctda(OSK_COND_EQ, 0, 1.f, OSK_CF_GET_IS_ID, NPC_A, 0, 0), sub("ALED", {})});
    Bytes qust = group(label_tag("QUST"), 0, cat({record("QUST", 0, Q_MAIN, q), record("QUST", 0, Q_EVENT, qe)}));
    Bytes dlbr = group(label_tag("DLBR"), 0,
                       record("DLBR", 0, BR, cat({sub("EDID", zs("TestBranch")), sub("QNAM", pod((u32)Q_MAIN)), sub("DNAM", pod((u32)1)),
                                                  sub("SNAM", pod((u32)D_TOPIC))})));
    auto dial = [](u32 id, const char *edid, const char *full, const char *snam, u32 branch, u8 cat_) {
        Bytes b = cat({sub("EDID", zs(edid)), sub("FULL", zs(full)), sub("PNAM", pod(50.f)), sub("QNAM", pod((u32)Q_MAIN)),
                       sub("DATA", cat({pod((u8)0), pod(cat_), pod((u16)0)})), sub("SNAM", Bytes(snam, snam + 4))});
        if (branch) b = cat({b, sub("BNAM", pod(branch))});
        return record("DIAL", 0, id, b);
    };
    auto info = [](u32 id, const char *text, Bytes conds, u16 flags) {
        return record("INFO", 0, id,
                      cat({sub("ENAM", cat({pod(flags), pod((u16)0)})),
                           sub("TRDT", cat({pod((u32)0), pod((u32)50), pod((u32)0), pod((u8)1), Bytes(3, 0), pod((u32)0), pod((u8)0), Bytes(3, 0)})),
                           sub("NAM1", zs(text)), conds}));
    };
    Bytes topics = cat({dial(D_HELLO, "TestHello", "", "HELO", 0, OSK_DIAL_CAT_MISC),
                        group(D_HELLO, esm::GRP_TOPIC_CHILDREN, info(I_HELLO, "Need something?", ctda(OSK_COND_EQ, 0, 1.f, OSK_CF_GET_IS_ID, NPC_A), 0)),
                        dial(D_TOPIC, "TestTopic", "Any work?", "CUST", BR, OSK_DIAL_CAT_TOPIC),
                        group(D_TOPIC, esm::GRP_TOPIC_CHILDREN,
                              cat({info(I_TOPIC_LATE, "Stage ten line.", ctda(OSK_COND_GE, 0, 10.f, OSK_CF_GET_STAGE, Q_MAIN), 0),
                                   info(I_TOPIC, "Talk to the jarl.", cat({ctda(OSK_COND_EQ, OSK_COND_F_OR, 1.f, OSK_CF_GET_IS_ID, NPC_B),
                                                                              ctda(OSK_COND_EQ, 0, 1.f, OSK_CF_GET_IS_ID, NPC_A)}),
                                        OSK_INFO_F_GOODBYE)})),
                        // issue #4: a shout's words (VoicePowers): the voice type's line for the shout it shouts
                        dial(D_SHOUT, "Shout01a", "", "VPSS", 0, OSK_DIAL_CAT_MISC),
                        group(D_SHOUT, esm::GRP_TOPIC_CHILDREN,
                              info(I_SHOUT, "Yol.", cat({ctda(OSK_COND_EQ, 0, 1.f, OSK_CF_GET_IS_VOICE_TYPE, VT_MALE),
                                                         ctda(OSK_COND_EQ, 0, 1.f, OSK_CF_GET_EQUIPPED_SHOUT, SHOU_A)}), 0)),
                        // an offer that hides its walk-away topic from the choices (which has a text all the same)
                        dial(D_OFFER, "TestOffer", "", "CUST", 0, OSK_DIAL_CAT_TOPIC),
                        group(D_OFFER, esm::GRP_TOPIC_CHILDREN,
                              info(I_OFFER, "Will you do it?", cat({sub("TCLT", pod((u32)D_AWAY)), sub("TCLT", pod((u32)D_YES)), sub("TWAT", pod((u32)D_AWAY))}),
                                   OSK_INFO_F_WALK_AWAY | OSK_INFO_F_WALK_AWAY_INVIS)),
                        dial(D_YES, "TestOfferYes", "I will.", "CUST", 0, OSK_DIAL_CAT_TOPIC),
                        group(D_YES, esm::GRP_TOPIC_CHILDREN, info(I_YES, "Good.", {}, 0)),
                        dial(D_AWAY, "TestOfferAway", "(Invisible Walk Away)", "CUST", 0, OSK_DIAL_CAT_TOPIC),
                        group(D_AWAY, esm::GRP_TOPIC_CHILDREN, info(I_AWAY, "Come back, then.", {}, 0)),
                        dial(D_SCENE, "TestSceneTopic", "", "SCEN", 0, OSK_DIAL_CAT_SCENE),
                        group(D_SCENE, esm::GRP_TOPIC_CHILDREN, info(I_SCENE, "Scene words.", {}, 0))});
    Bytes dgroup = group(label_tag("DIAL"), 0, topics);
    // scene: phase 0 dialogue action (actor alias 0, topic D_SCENE), phase 1 timer 2 s
    Bytes scen = cat({sub("EDID", zs("TestScene")), sub("FNAM", pod((u32)1)),
                      sub("HNAM", {}), sub("NAM0", zs("P0")), sub("NEXT", {}), sub("NEXT", {}), sub("HNAM", {}),
                      sub("HNAM", {}), sub("NAM0", zs("P1")), sub("NEXT", {}), sub("NEXT", {}), sub("HNAM", {}),
                      sub("ALID", pod((u32)0)), sub("LNAM", pod((u32)0)),
                      sub("ANAM", pod((u16)OSK_SCEN_ACT_DIALOGUE)), sub("ALID", pod((s32)0)), sub("INAM", pod((u32)1)),
                      sub("FNAM", pod((u32)0)), sub("SNAM", pod((u32)0)), sub("ENAM", pod((u32)0)), sub("DATA", pod((u32)D_SCENE)),
                      sub("ANAM", {}),
                      sub("ANAM", pod((u16)OSK_SCEN_ACT_TIMER)), sub("ALID", pod((s32)-1)), sub("INAM", pod((u32)2)),
                      sub("FNAM", pod((u32)0)), sub("SNAM", pod((u32)1)), sub("ENAM", pod((u32)1)), sub("SNAM", pod(2.f)), sub("ANAM", {}),
                      sub("PNAM", pod((u32)Q_MAIN))});
    Bytes sgroup = group(label_tag("SCEN"), 0, record("SCEN", 0, SC, scen));
    Bytes smen = group(label_tag("SMEN"), 0, record("SMEN", 0, SM_EV, cat({sub("EDID", zs("ScriptEvent")), sub("ENAM", pod((u32)OSK_FOURCC('S', 'C', 'P', 'T')))})));
    Bytes smqn = group(label_tag("SMQN"), 0,
                       record("SMQN", 0, SM_Q, cat({sub("EDID", zs("EventNode")), sub("PNAM", pod((u32)SM_EV)), sub("SNAM", pod((u32)0)),
                                                    // T-QUEST3: Skyrim.esm layout: member ("K1") in the high u16,
                                                    // test in the low u16 (0 GetIsID, 1 IsInList, 3 HasKeyword)
                                                    ctda(OSK_COND_EQ, 0, 1.f, OSK_CF_GET_EVENT_DATA, (u32)('K' | ('1' << 8)) << 16, KW_EV, 0),
                                                    ctda(OSK_COND_EQ, 0, 1.f, OSK_CF_GET_EVENT_DATA, ((u32)('R' | ('1' << 8)) << 16) | 1u, FL_A, 0),
                                                    sub("DNAM", pod((u32)0)), sub("NNAM", pod((u32)Q_EVENT)), sub("FNAM", pod((u32)0))})));
    Bytes pcell = record("CELL", esm::REC_PERSISTENT, WCELL, cat({sub("DATA", pod((u16)0))}));
    Bytes a = record("ACHR", esm::REC_PERSISTENT, ACHR_A, cat({sub("NAME", pod((u32)NPC_A)), sub("DATA", floats({100, 0, 0, 0, 0, 0}))}));
    Bytes b = record("ACHR", esm::REC_PERSISTENT, ACHR_B, cat({sub("NAME", pod((u32)NPC_B)), sub("DATA", floats({200, 0, 0, 0, 0, 0}))}));
    Bytes pchildren = group(WCELL, esm::GRP_CELL_CHILDREN, group(WCELL, esm::GRP_CELL_PERSISTENT, cat({a, b})));
    Bytes wrld = record("WRLD", 0, 0x3C, cat({sub("EDID", zs("Tamriel"))}));
    Bytes wgroup = group(label_tag("WRLD"), 0, cat({wrld, group(0x3C, esm::GRP_WORLD_CHILDREN, cat({pcell, pchildren}))}));
    return cat({tes4(esm::REC_MASTER, {}), glob, fact, kywd, vtyp, stat, flst, npcs, qust, dlbr, dgroup, sgroup, smen, smqn, wgroup});
}

struct Env {
    esm::LoadOrder lo;
    rec::Result rec;
    script::Compiler comp;
    std::vector<u8> index, vm_mem, qs_mem;
    OskScriptVM *vm = nullptr;
    OskQuestSys *qs = nullptr;
    OskQuestVmUser vmu{};
};
static const void *table(Env &e, const char *t) {
    u64 key = rec::table_key(OSK_FOURCC(t[0], t[1], t[2], t[3]));
    for (const auto &p : e.rec.payloads) if (p.key == key) return p.bytes.data();
    return nullptr;
}
static const void *no_class(void *, u32, u64, u32 *) { return nullptr; }

// H3: silent mono IMA ADPCM payload of `frames` frames (valid OskSoundHeader + zero blocks).
static std::vector<u8> silent_sound(u32 rate, u32 frames) {
    u32 blocks = (frames + OSK_SOUND_BLOCK_FRAMES - 1) / OSK_SOUND_BLOCK_FRAMES;
    std::vector<u8> p(sizeof(OskSoundHeader) + (size_t)blocks * OSK_SOUND_BLOCK_BYTES, 0);
    OskSoundHeader h = {};
    h.magic = OSK_SOUND_MAGIC;
    h.version = OSK_SOUND_VERSION;
    h.header_size = sizeof h;
    h.codec = OSK_SOUND_IMA_ADPCM;
    h.channels = 1;
    h.sample_rate = rate;
    h.num_frames = frames;
    h.block_bytes = OSK_SOUND_BLOCK_BYTES;
    h.block_frames = OSK_SOUND_BLOCK_FRAMES;
    h.data_offset = sizeof h;
    h.data_size = blocks * OSK_SOUND_BLOCK_BYTES;
    std::memcpy(p.data(), &h, sizeof h);
    return p;
}

static void audio_step(int grains) {
    static s16 out[2 * 512];
    for (int i = 0; i < grains; i++) {
        while (osk_audio_pump_io()) {
        }
        osk_audio_render(out, 512);
    }
}

int main() {
    Env e;
    std::string err;
    if (!e.lo.add_bytes("Q.esm", make_plugin(), &err) || !e.lo.build(&err)) { std::printf("esm: %s\n", err.c_str()); return 1; }
    rec::Options opt;
    opt.archive_files = {"sound/voice/q.esm/malenord/testdialoguequest_testtopic_00000b61_1.fuz",
                         "sound/voice/q.esm/malenord/testdialoguequest_shout01a_00000b64_1.fuz",
                         "sound/voice/q.esm/malenord/testdialoguequest_testhello_00000b60_1.fuz"};
    if (!rec::convert_records(e.lo, nullptr, opt, e.rec, &err)) { std::printf("records: %s\n", err.c_str()); return 1; }

    // ---- tables
    const void *cndp = table(e, "CNDP"), *qcnd = table(e, "QCND"), *dialt = table(e, "DIAL"), *infot = table(e, "INFO"),
               *scent = table(e, "SCEN"), *smnd = table(e, "SMND");
    CHECK(cndp && qcnd && dialt && infot && scent && smnd && table(e, "VTYP") && table(e, "STRD") && table(e, "FLST"));
    if (!cndp || !qcnd || !dialt || !infot || !scent || !smnd) return 1;
    const OskRecQcnd *qc = (const OskRecQcnd *)osk_rec_find(qcnd, Q_MAIN);
    CHECK(qc && qc->dialogue.count == 1 && qc->aliases.count == 1);
    const OskRecDial *dt = (const OskRecDial *)osk_rec_find(dialt, D_TOPIC);
    CHECK(dt && dt->infos.count == 2 && dt->subtype == OSK_FOURCC('C', 'U', 'S', 'T') && (dt->branch_flags & OSK_DIAL_BRANCH_START) &&
          (dt->branch_flags & 1) && dt->quest == Q_MAIN);
    const OskRecInfo *it = (const OskRecInfo *)osk_rec_find(infot, I_TOPIC);
    CHECK(it && it->cond.count == 2 && it->responses.count == 1 && it->voice != 0 && (it->flags & OSK_INFO_F_GOODBYE));
    const OskRecScen *sc = (const OskRecScen *)osk_rec_find(scent, SC);
    CHECK(sc && sc->quest == Q_MAIN && sc->phases.count == 2 && sc->actions.count == 2 && sc->actors.count == 1);
    if (sc) {
        const OskRecSceneAction *ac = (const OskRecSceneAction *)osk_rec_list(scent, sc->actions, 8);
        CHECK(ac[0].type == OSK_SCEN_ACT_DIALOGUE && ac[0].topic == D_SCENE && ac[1].type == OSK_SCEN_ACT_TIMER && ac[1].timer == 2.f &&
              ac[1].start_phase == 1);
    }
    const OskRecSmnd *sq = (const OskRecSmnd *)osk_rec_find(smnd, SM_Q);
    CHECK(sq && sq->type == OSK_SM_QUEST && sq->parent == SM_EV && sq->quests.count == 1 && sq->cond.count == 2);

    // ---- runtime (no scripts: a VM over an empty index)
    if (!e.comp.compile(&err)) { std::printf("compile: %s\n", err.c_str()); return 1; }
    e.index = e.comp.index_payload();
    e.vm_mem.resize(1u << 20);
    OskScriptConfig scfg{};
    scfg.mem = e.vm_mem.data();
    scfg.mem_size = e.vm_mem.size();
    scfg.max_instances = 16;
    scfg.max_stacks = 4;
    scfg.max_strings = 64;
    scfg.max_arrays = 4;
    scfg.load_class = no_class;
    scfg.form_is_a = osk_quest_vm_form_is_a;
    scfg.attach_on_demand = osk_quest_vm_attach_on_demand;
    scfg.host_user = &e.vmu;
    e.vm = osk_script_vm_create(&scfg, e.index.data(), (u32)e.index.size());
    CHECK(e.vm != nullptr);
    if (!e.vm) return 1;
    OskQuestConfig qcf;
    osk_quest_default_config(&qcf);
    qcf.vm = e.vm;
    qcf.instant_scenes = 0;
    const char *names[] = {"QUST", "GLOB", "REFL", "LCTN", "FDIR", "NPC_", "FACT", "STRP", "CNDP", "QCND", "DIAL", "INFO", "SCEN", "SMND", "VTYP", "STRD", "FLST", "FSUB"};
    const void **slots[] = {&qcf.tables.qust, &qcf.tables.glob, &qcf.tables.refl, &qcf.tables.lctn, &qcf.tables.fdir, &qcf.tables.npc,
                            &qcf.tables.fact, &qcf.tables.strp, &qcf.tables.cndp, &qcf.tables.qcnd, &qcf.tables.dial, &qcf.tables.info,
                            &qcf.tables.scen, &qcf.tables.smnd, &qcf.tables.vtyp, &qcf.tables.strd, &qcf.tables.flst, &qcf.tables.fsub};
    for (int i = 0; i < 18; i++) *slots[i] = table(e, names[i]);
    qcf.max_refs = 64;
    qcf.max_values = 256;
    e.qs_mem.resize(osk_quest_sys_mem_size(&qcf));
    qcf.mem = e.qs_mem.data();
    qcf.mem_size = e.qs_mem.size();
    e.qs = osk_quest_sys_create(&qcf);
    e.vmu.sys = e.qs;
    CHECK(e.qs != nullptr);
    if (!e.qs) return 1;
    OskQuestSys *qs = e.qs;

    // condition semantics: OR binds to the next condition; AND across groups
    {
        OskCondCtx ctx = {Q_MAIN, ACHR_A, 0x14, nullptr, 0};
        CHECK(osk_quest_cond_eval(qs, it->cond, &ctx) == 1);  // IsID(B) OR IsID(A) on A
        ctx.subject = ACHR_B;
        CHECK(osk_quest_cond_eval(qs, it->cond, &ctx) == 1);
        ctx.subject = 0x14;
        CHECK(osk_quest_cond_eval(qs, it->cond, &ctx) == 0);
        CHECK(osk_quest_cond_eval(qs, qc->dialogue, &ctx) == 1);  // global 2 >= 2
        osk_quest_set_global(qs, GLB, 1.f);
        CHECK(osk_quest_cond_eval(qs, qc->dialogue, &ctx) == 0);
        osk_quest_set_global(qs, GLB, 2.f);
        CHECK(osk_quest_voice_type(qs, ACHR_A) == VT_MALE);
        // issue #4: GetEquippedShout: the shout being shouted (ctx.shout) for its subject, else the equipped one (none)
        const OskRecInfo *is = (const OskRecInfo *)osk_rec_find(infot, I_SHOUT);
        CHECK(is && is->cond.count == 2);
        if (is) {
            OskCondCtx sc = {Q_MAIN, ACHR_A, 0x14, nullptr, ACHR_A, 1, SHOU_A};
            CHECK(osk_quest_cond_eval(qs, is->cond, &sc) == 1);
            sc.shout = SHOU_B;
            CHECK(osk_quest_cond_eval(qs, is->cond, &sc) == 0);
            sc.shout = 0;
            CHECK(osk_quest_cond_eval(qs, is->cond, &sc) == 0);
        }
        CHECK(std::strcmp(osk_quest_ref_name(qs, ACHR_B), "Sigrid") == 0);
    }
    // start: the condition alias picks the faction member; the scene starts (begin on quest start)
    CHECK(osk_quest_sys_start_game(qs, 0) >= 1);
    CHECK(osk_quest_alias_ref(qs, Q_MAIN, 0) == ACHR_A);
    CHECK(osk_quest_scene_playing(qs, SC));
    CHECK(!osk_quest_scene_action_done(qs, SC, 2));
    // dialogue module (no audio)
    OskDialogueConfig dc;
    osk_dialogue_default_config(&dc);
    dc.use_audio = 0;
    CHECK(osk_dialogue_init(qs, &dc) == OSK_OK);
    char path[256];
    u64 vk = osk_dialogue_voice_key(I_TOPIC, 1, ACHR_A, path, sizeof path);
    CHECK(vk == osk_path_key("sound/voice/q.esm/malenord/testdialoguequest_testtopic_00000b61_1.fuz"));
    // scene: dialogue line (estimate >= 1.5 s; the action lasts while the speaker talks), then the 2 s timer
    for (int i = 0; i < 60 * 6; i++) { osk_quest_sys_update(qs, 1.f / 60.f, 0); osk_dialogue_update(1.f / 60.f, nullptr); }
    CHECK(!osk_quest_scene_playing(qs, SC));
    CHECK(osk_quest_scene_action_done(qs, SC, 2));
    CHECK(osk_quest_info_said(qs, I_SCENE));
    // greeting from Alvor, then topic list -> "Any work?" (stage < 10 line); goodbye ends
    CHECK(osk_dialogue_begin(ACHR_A) == 1);
    const OskDialogueView *v = osk_dialogue_view();
    CHECK(v->speaking && v->info == I_HELLO && std::strcmp(v->line, "Need something?") == 0 && std::strcmp(v->speaker_name, "Alvor") == 0);
    CHECK(v->voice_key == osk_path_key("sound/voice/q.esm/malenord/testdialoguequest_testhello_00000b60_1.fuz"));
    OskDialogueInput skip = {0, 0, 0, 0, 1};
    osk_dialogue_update(0.1f, &skip);
    CHECK(!v->speaking && v->nchoices == 1 && std::strcmp(v->choices[0], "Any work?") == 0);
    CHECK(osk_dialogue_choose(0) == 1 && v->info == I_TOPIC);
    osk_dialogue_update(0.1f, &skip);
    CHECK(!osk_dialogue_active());  // goodbye flag
    // a hidden walk-away topic is no choice; Cancel says it, and then the conversation ends
    CHECK(osk_dialogue_begin_topic(ACHR_A, D_OFFER) == 1 && v->info == I_OFFER);
    osk_dialogue_update(0.1f, &skip);
    CHECK(!v->speaking && v->nchoices == 2 && std::strcmp(v->choices[0], "I will.") == 0 && std::strcmp(v->choices[1], "Any work?") == 0);
    osk_dialogue_leave();
    CHECK(osk_dialogue_active() && v->info == I_AWAY);
    osk_dialogue_update(0.1f, &skip);
    CHECK(!osk_dialogue_active());
    osk_quest_set_stage(qs, Q_MAIN, 10);
    CHECK(osk_dialogue_pick_info(D_TOPIC, ACHR_A) == I_TOPIC_LATE);
    // Sigrid has no greeting (IsID Alvor) but can be asked the topic
    CHECK(osk_dialogue_begin(ACHR_B) == 1 && !osk_dialogue_view()->speaking && osk_dialogue_view()->nchoices == 1);
    osk_dialogue_end();
    // story manager: script event with the keyword starts the event quest and fills its alias from R1
    OskStoryEvent ev = {OSK_FOURCC('S', 'C', 'P', 'T'), ACHR_B, 0, 0, 0, 0, 0, 0};
    CHECK(osk_quest_story_event(qs, &ev) == 0);  // keyword condition fails
    ev.keyword = KW_EV;
    CHECK(osk_quest_story_event(qs, &ev) == 0);  // T-QUEST3: R1 (Sigrid) is not in the FLST
    ev.ref1 = ACHR_A;
    CHECK(osk_quest_story_event(qs, &ev) == 1);  // Alvor's base is
    CHECK(osk_quest_is_running(qs, Q_EVENT) && osk_quest_alias_ref(qs, Q_EVENT, 0) == ACHR_A);
    OskQuestQ2Stats st;
    osk_quest_q2_stats(qs, &st);
    CHECK(st.alias_cond_filled == 1 && st.alias_event_filled == 1 && st.scenes_finished == 1 && st.cond_unknown == 0);
    // Q3: scene lines are shown/voiced only when the speaker (alias 0 = Alvor at (100,0,0) in world 0x3C) is within
    // hearing range of the listener; the scene advances either way
    {
        OskDialogueStats ds0, ds;
        osk_dialogue_stats(&ds0);
        CHECK(ds0.scene_heard == 1 && ds0.scene_unheard == 0);  // no listener set: every line is heard
        auto play_scene = [&](const char *what) {
            for (int i = 0; i < 60 * 10; i++) osk_dialogue_update(1.f / 60.f, nullptr);  // earlier subtitles expire
            CHECK(!osk_dialogue_view()->subtitle || !osk_dialogue_view()->subtitle[0]);
            CHECK(osk_quest_scene_start(qs, SC) == 1);
            bool sub = false;
            for (int i = 0; i < 60 * 6; i++) {
                osk_quest_sys_update(qs, 1.f / 60.f, 0);
                osk_dialogue_update(1.f / 60.f, nullptr);
                if (osk_dialogue_view()->subtitle && osk_dialogue_view()->subtitle[0]) sub = true;
            }
            CHECK(!osk_quest_scene_playing(qs, SC));  // finished
            if (osk_quest_scene_playing(qs, SC)) std::printf("  scene still playing (%s)\n", what);
            return sub;
        };
        const f32 far_pos[3] = {100.f + 5000.f, 0, 0}, near_pos[3] = {100.f + 400.f, 0, 0};
        osk_dialogue_set_listener(far_pos, 0x3C, 0);
        CHECK(!play_scene("far"));
        osk_dialogue_stats(&ds);
        CHECK(ds.scene_unheard == ds0.scene_unheard + 1 && ds.scene_heard == ds0.scene_heard);
        osk_dialogue_set_listener(near_pos, 0x3C, 0);
        CHECK(play_scene("near"));
        osk_dialogue_stats(&ds);
        CHECK(ds.scene_heard == ds0.scene_heard + 1);
        osk_dialogue_set_listener(near_pos, 0x99, 0);  // same coordinates, another worldspace
        CHECK(!play_scene("other world"));
        osk_dialogue_set_listener(near_pos, 0, 0xCE11);  // in an interior
        CHECK(!play_scene("interior"));
        osk_dialogue_stats(&ds);
        CHECK(ds.scene_unheard == ds0.scene_unheard + 3 && ds.scene_heard == ds0.scene_heard + 1);
    }
    // T-QSPIKE: time-sliced story-manager start. The slice is set without an update since, so no start time is left in
    // this update period: the walk still decides (returns 1, quest running), the fills wait for the next updates.
    {
        osk_quest_stop(qs, Q_EVENT);
        CHECK(!osk_quest_is_running(qs, Q_EVENT));
        osk_quest_sys_set_start_slice(qs, 1);
        CHECK(osk_quest_story_event(qs, &ev) == 1);
        CHECK(osk_quest_is_running(qs, Q_EVENT) && osk_quest_starts_pending(qs) == 1);
        CHECK(osk_quest_alias_ref(qs, Q_EVENT, 0) == 0);  // not filled yet
        CHECK(osk_quest_story_event(qs, &ev) == 0);       // already starting: not started twice
        for (int i = 0; i < 100 && osk_quest_starts_pending(qs); i++) osk_quest_sys_update(qs, 1.f / 60.f, 0);
        CHECK(osk_quest_starts_pending(qs) == 0 && osk_quest_alias_ref(qs, Q_EVENT, 0) == ACHR_A);
        // SetStage on a starting quest finishes the start first (aliases filled, then the stage)
        osk_quest_stop(qs, Q_EVENT);
        osk_quest_sys_set_start_slice(qs, 1);  // no start time left until the next update
        CHECK(osk_quest_story_event(qs, &ev) == 1 && osk_quest_starts_pending(qs) == 1);
        osk_quest_set_stage(qs, Q_EVENT, 0);
        CHECK(osk_quest_starts_pending(qs) == 0 && osk_quest_alias_ref(qs, Q_EVENT, 0) == ACHR_A);
        // a save never holds a half-started quest
        osk_quest_stop(qs, Q_EVENT);
        osk_quest_sys_set_start_slice(qs, 1);
        CHECK(osk_quest_story_event(qs, &ev) == 1 && osk_quest_starts_pending(qs) == 1);
        static unsigned char save_buf[1 << 20];
        CHECK(osk_quest_save(qs, save_buf, sizeof save_buf) > 0);
        CHECK(osk_quest_starts_pending(qs) == 0 && osk_quest_alias_ref(qs, Q_EVENT, 0) == ACHR_A);
        osk_quest_sys_set_start_slice(qs, 0);
    }
    // T-QUEST8: hours until reset: the story manager starts the quest again only after them
    {
        auto oskr = [](u32 fourcc, u32 key, f32 v) { // one-row table (a 4-byte row)
            std::vector<u8> b(96, 0);
            OskRecTableHeader h{};
            h.magic = OSK_RECORDS_MAGIC, h.version = OSK_RECORDS_VERSION, h.rec_type = fourcc, h.count = 1;
            h.row_size = 4, h.keys_offset = 64, h.rows_offset = 80, h.lists_offset = 84;
            std::memcpy(b.data(), &h, sizeof h);
            std::memcpy(b.data() + 64, &key, 4);
            std::memcpy(b.data() + 80, &v, 4);
            return b;
        };
        std::vector<u8> hours = oskr(OSK_FOURCC('S', 'M', 'H', 'R'), Q_EVENT, 24.f);
        qs->t.smhr = hours.data();
        double days = 10.0;
        osk_quest_sys_sync_clock(qs, &days);
        osk_quest_stop(qs, Q_EVENT);
        CHECK(osk_quest_story_event(qs, &ev) == 1);
        osk_quest_stop(qs, Q_EVENT);
        days = 10.9;
        osk_quest_sys_sync_clock(qs, &days);
        CHECK(osk_quest_story_event(qs, &ev) == 0);
        days = 11.1;
        osk_quest_sys_sync_clock(qs, &days);
        CHECK(osk_quest_story_event(qs, &ev) == 1);
        qs->t.smhr = nullptr;
    }
    // T-QUEST8: the event's reference has to fit the quest's required "from event" alias, whose condition wants NPC_A
    {
        const int qi = osk_q_index(qs, Q_EVENT);
        OskStoryEvent other = ev, none = ev;
        other.ref1 = ACHR_B;
        none.ref1 = 0;
        CHECK(osk_q2_event_fits(qs, qi, &ev) && !osk_q2_event_fits(qs, qi, &other) && !osk_q2_event_fits(qs, qi, &none));
    }
    osk_dialogue_shutdown();
    // Q3: with the game's actor_position callback, an actor that is not loaded is never heard
    {
        osk_dialogue_default_config(&dc);
        dc.use_audio = 0;
        static bool loaded;
        dc.actor_position = [](void *, u32 ref, f32 pos[3]) -> int {
            if (!loaded || ref != ACHR_A) return 0;
            pos[0] = 100.f; pos[1] = 0; pos[2] = 0;
            return 1;
        };
        CHECK(osk_dialogue_init(qs, &dc) == OSK_OK);
        const f32 near_pos[3] = {150.f, 0, 0};
        osk_dialogue_set_listener(near_pos, 0x3C, 0);
        OskDialogueStats ds;
        for (int pass = 0; pass < 2; pass++) {
            loaded = pass == 1;
            CHECK(osk_quest_scene_start(qs, SC) == 1);
            for (int i = 0; i < 60 * 6; i++) { osk_quest_sys_update(qs, 1.f / 60.f, 0); osk_dialogue_update(1.f / 60.f, nullptr); }
            CHECK(!osk_quest_scene_playing(qs, SC));
        }
        osk_dialogue_stats(&ds);
        CHECK(ds.scene_unheard == 1 && ds.scene_heard == 1);
        // T-QUEST8: a scene flagged "stop quest on end" ends its quest
        CHECK(osk_quest_is_running(qs, Q_MAIN) && osk_quest_scene_start(qs, SC) == 1);
        const_cast<OskRecScen *>((const OskRecScen *)osk_rec_find(scent, SC))->flags |= 0x2;
        for (int i = 0; i < 60 * 6; i++) { osk_quest_sys_update(qs, 1.f / 60.f, 0); osk_dialogue_update(1.f / 60.f, nullptr); }
        CHECK(!osk_quest_scene_playing(qs, SC) && !osk_quest_is_running(qs, Q_MAIN));
        // a scene of a stopped quest does not start (WIDragonKilled's end fragment calls Start again)
        CHECK(osk_quest_scene_start(qs, SC) == 0 && !osk_quest_scene_playing(qs, SC));
        osk_quest_start(qs, Q_MAIN);
        osk_dialogue_shutdown();
    }

    // H3: line timing from the voice clip. Greeting voice = 1.5 s clip in a synthetic voice pak; mixer unthreaded.
    {
        const char *tmp = std::getenv("TMPDIR");
        std::string vp = std::string(tmp ? tmp : ".") + "/osk_dialogue_voice_test.osk";
        const char *hello = "sound/voice/q.esm/malenord/testdialoguequest_testhello_00000b60_1.fuz";
        std::vector<u8> snd = silent_sound(22050, 33075); // 1.5 s
        osk::PakWriter w;
        CHECK(w.open(vp) && w.add(osk_path_key(hello), OSK_ASSET_SOUND, snd.data(), snd.size(), hello) && w.finish());
        OskAudioConfig ac = {};
        ac.memory_bytes = 2u << 20;
        CHECK(osk_audio_init(&ac) == OSK_OK && osk_audio_mount(vp.c_str()) == OSK_OK);
        CHECK_NEAR(osk_audio_clip_duration(osk_path_key(hello)), 1.5, 1e-5);
        OskAudioListener l = {};
        u32 lw, lc;
        osk_quest_ref_position(qs, ACHR_A, l.pos, &lw, &lc); // listener at the speaker: positional voice audible
        l.pos[2] += 110.f;
        l.forward[1] = 1.f;
        l.up[2] = 1.f;
        osk_audio_update(&l);
        osk_dialogue_default_config(&dc);
        CHECK(osk_dialogue_init(qs, &dc) == OSK_OK);
        CHECK(osk_dialogue_begin(ACHR_A) == 1);
        v = osk_dialogue_view();
        CHECK(v->speaking && v->info == I_HELLO && v->line_timed_by_clip == 1);
        CHECK_NEAR(v->line_seconds, 1.5 + dc.voice_pad_seconds, 1e-4);
        CHECK(v->voice_playing && v->voice_state == OSK_VOICE_PENDING);
        osk_dialogue_update(0.5f, nullptr); // data not loaded yet: the line clock holds
        CHECK(v->speaking && v->voice_state == OSK_VOICE_PENDING);
        audio_step(1);
        osk_dialogue_update(0.f, nullptr);
        CHECK(v->voice_state == OSK_VOICE_PLAYING);
        int frames = 0;
        f32 t = 0.f;
        while (osk_dialogue_view()->speaking && frames < 600) { // 1/60 s frames, mixer kept in step (512/48000 s grains)
            osk_dialogue_update(1.f / 60.f, nullptr);
            t += 1.f / 60.f;
            while ((f32)frames * 512.f / 48000.f < t) { audio_step(1); frames++; }
        }
        // the line ends at clip + pad (fGameplayVoiceFilePadding) after the voice started, not at the 0.5 s spent
        // waiting for data
        CHECK(t > 1.45f + dc.voice_pad_seconds && t < 1.6f + dc.voice_pad_seconds);
        OskDialogueStats ds;
        osk_dialogue_stats(&ds);
        CHECK(ds.timed_by_clip >= 1 && ds.voices_started == 1);
        osk_dialogue_end();
        osk_dialogue_shutdown();
        osk_audio_shutdown();
        std::remove(vp.c_str());
    }

    // Regression: cold-cache long voice clip (resident and streamed) whose audio exceeds text_seconds + 3 s
    // must retime on OSK_VOICE_PLAYING and finish cleanly rather than cutting off halfway.
    for (int streamed = 0; streamed < 2; streamed++) {
        const char *tmp = std::getenv("TMPDIR");
        std::string vp = std::string(tmp ? tmp : ".") + "/osk_dialogue_long_voice_test.osk";
        const char *hello = "sound/voice/q.esm/malenord/testdialoguequest_testhello_00000b60_1.fuz";
        std::vector<u8> snd = silent_sound(22050, 132300); // 6.0 s (text "Need something?" estimates 1.5 s)
        osk::PakWriter w;
        CHECK(w.open(vp) && w.add(osk_path_key(hello), OSK_ASSET_SOUND, snd.data(), snd.size(), hello) && w.finish());
        OskAudioConfig ac = {};
        ac.memory_bytes = 2u << 20;
        if (streamed) ac.stream_threshold = 4096; // force streaming path
        CHECK(osk_audio_init(&ac) == OSK_OK && osk_audio_mount(vp.c_str()) == OSK_OK);
        // Do NOT call osk_audio_clip_duration() beforehand: dur_cache is cold, as on first play in-game.
        OskAudioListener l = {};
        u32 lw, lc;
        osk_quest_ref_position(qs, ACHR_A, l.pos, &lw, &lc);
        l.pos[2] += 110.f;
        l.forward[1] = 1.f;
        l.up[2] = 1.f;
        osk_audio_update(&l);
        osk_dialogue_default_config(&dc);
        CHECK(osk_dialogue_init(qs, &dc) == OSK_OK);
        CHECK(osk_dialogue_begin(ACHR_A) == 1);
        v = osk_dialogue_view();
        CHECK(v->speaking && v->info == I_HELLO && v->line_timed_by_clip == 0 && v->voice_state == OSK_VOICE_PENDING);
        audio_step(2);
        osk_dialogue_update(0.f, nullptr);
        CHECK(v->voice_state == OSK_VOICE_PLAYING && v->line_timed_by_clip == 1);
        CHECK_NEAR(v->line_seconds, 6.0 + dc.voice_pad_seconds, 1e-3);
        int frames = 0;
        f32 t = 0.f;
        while (osk_dialogue_view()->speaking && frames < 1200) {
            osk_dialogue_update(1.f / 60.f, nullptr);
            t += 1.f / 60.f;
            while ((f32)frames * 512.f / 48000.f < t) { audio_step(1); frames++; }
        }
        CHECK(t > 5.95f + dc.voice_pad_seconds && t < 6.2f + dc.voice_pad_seconds);
        // what the conversation layer remembers (lines heard, said lately) goes with the quest save (DLGS)
        const u32 dsz = osk_dialogue_save(nullptr, nullptr, 0);
        CHECK(dsz > 0);
        std::vector<u8> da(dsz), db(dsz), dc2(dsz);
        CHECK(osk_dialogue_save(nullptr, da.data(), dsz) == dsz);
        CHECK(osk_dialogue_save(nullptr, da.data(), dsz - 1) == 0); // too small: nothing
        CHECK(osk_dialogue_save(nullptr, da.data(), dsz) == dsz);
        osk_dialogue_reset_memory();
        osk_dialogue_save(nullptr, db.data(), dsz);
        CHECK(da != db);
        osk_dialogue_load(nullptr, da.data(), dsz);
        osk_dialogue_save(nullptr, dc2.data(), dsz);
        CHECK(da == dc2);
        osk_quest_set_save_extra(qs, osk_dialogue_save, osk_dialogue_load, nullptr);
        std::vector<u8> qb(1 << 20);
        const u32 qn = osk_quest_save(qs, qb.data(), (u32)qb.size());
        CHECK(qn > dsz);
        osk_dialogue_reset_memory();
        CHECK(osk_quest_load(qs, qb.data(), qn) == OSK_OK);
        osk_dialogue_save(nullptr, dc2.data(), dsz);
        CHECK(da == dc2);
        osk_quest_set_save_extra(qs, nullptr, nullptr, nullptr);
        osk_dialogue_end();
        osk_dialogue_shutdown();
        osk_audio_shutdown();
        std::remove(vp.c_str());
    }
    osk_script_vm_destroy(e.vm);
    std::printf("dialogue_test: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
