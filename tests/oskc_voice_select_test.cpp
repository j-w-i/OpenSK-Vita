// Which voice files the converter takes (osk-audio --slice-voices, voice_select.h): the whole game by default, a slice
// when a place is named. Synthetic ESM only: a smith in Town, a mage far away, a courier nobody places, and a voice that
// belongs to no person (a light that speaks, like the Augur of Dunlain).
#include "oskc_world_builders.h"

#include "actor_records.h"
#include "common/pak_writer.h"
#include "records_convert.h"
#include "voice_select.h"

#include <osk/records_dialogue.h>
#include <osk/records_quest.h>

#include <algorithm>
#include <cstdlib>
#include <set>

using namespace osk;
namespace esm = osk::esm;

enum : u32 {
    VT_SMITH = 0xB20, VT_MAGE = 0xB21, VT_COURIER = 0xB22, VT_LIGHT = 0xB23, SMITH = 0xB10, MAGE = 0xB11, COURIER = 0xB12,
    LIGHT = 0xB13, REF_SMITH = 0xB30, REF_MAGE = 0xB31, TOWN = 0xB40, QUEST = 0xB00, TOPIC = 0xB50, I_ANY = 0xB60, I_MAGE = 0xB61,
    I_COURIER = 0xB62, I_LIGHT = 0xB63, WORLD = 0x3C, PCELL = 0xBB0
};

static Bytes is_id(u32 base) {
    return sub("CTDA", cat({pod((u8)(OSK_COND_EQ << 5)), Bytes(3, 0), pod(1.f), pod((u16)OSK_CF_GET_IS_ID), pod((u16)0), pod(base),
                            pod((u32)0), pod((u32)0), pod((u32)0), pod((s32)-1)}));
}
static Bytes voice(u32 id, const char *edid) { return record("VTYP", 0, id, sub("EDID", zs(edid))); }
static Bytes person(u32 id, const char *edid, u32 vt) {
    return record("NPC_", 0, id, cat({sub("EDID", zs(edid)), sub("FULL", zs(edid)), sub("VTCK", pod(vt))}));
}
static Bytes line(u32 id, const Bytes &cond) {
    return record("INFO", 0, id,
                  cat({sub("ENAM", pod((u32)0)),
                       sub("TRDT", cat({pod((u32)0), pod((u32)50), pod((u32)0), pod((u8)1), Bytes(3, 0), pod((u32)0), pod((u8)0), Bytes(3, 0)})),
                       sub("NAM1", zs("Words.")), cond}));
}
static Bytes placed(u32 id, u32 base, f32 x) {
    return record("ACHR", esm::REC_PERSISTENT, id, cat({sub("NAME", pod(base)), sub("DATA", floats({x, 0, 0, 0, 0, 0}))}));
}

static Bytes plugin() {
    Bytes vtyp = group(label_tag("VTYP"), 0, cat({voice(VT_SMITH, "Smith"), voice(VT_MAGE, "Mage"), voice(VT_COURIER, "Courier"), voice(VT_LIGHT, "Light")}));
    Bytes acti = group(label_tag("TACT"), 0, record("TACT", 0, LIGHT, cat({sub("EDID", zs("SpeakingLight")), sub("VNAM", pod((u32)VT_LIGHT))})));
    Bytes npcs = group(label_tag("NPC_"), 0, cat({person(SMITH, "TownSmith", VT_SMITH), person(MAGE, "FarMage", VT_MAGE), person(COURIER, "RoadCourier", VT_COURIER)}));
    Bytes lctn = group(label_tag("LCTN"), 0, record("LCTN", 0, TOWN, sub("EDID", zs("Town"))));
    Bytes qust = group(label_tag("QUST"), 0, record("QUST", 0, QUEST, cat({sub("EDID", zs("Talk")), sub("DNAM", cat({pod((u16)OSK_QUST_F_START_GAME_ENABLED),
                       pod((u8)40), pod((u8)0), pod((u32)0), pod((u32)6)})), sub("ANAM", pod((u32)0))})));
    Bytes dial = record("DIAL", 0, TOPIC, cat({sub("EDID", zs("Hello")), sub("PNAM", pod(50.f)), sub("QNAM", pod((u32)QUEST)),
                        sub("DATA", cat({pod((u8)0), pod((u8)OSK_DIAL_CAT_MISC), pod((u16)0)})), sub("SNAM", Bytes{'H', 'E', 'L', 'O'})}));
    Bytes infos = group(TOPIC, esm::GRP_TOPIC_CHILDREN, cat({line(I_ANY, {}), line(I_MAGE, is_id(MAGE)), line(I_COURIER, is_id(COURIER)), line(I_LIGHT, is_id(LIGHT))}));
    Bytes pcell = record("CELL", esm::REC_PERSISTENT, PCELL, sub("DATA", pod((u16)0)));
    Bytes people = group(PCELL, esm::GRP_CELL_CHILDREN, group(PCELL, esm::GRP_CELL_PERSISTENT, cat({placed(REF_SMITH, SMITH, 100.f), placed(REF_MAGE, MAGE, 200000.f)})));
    Bytes wrld = group(label_tag("WRLD"), 0, cat({record("WRLD", 0, WORLD, sub("EDID", zs("Tamriel"))), group(WORLD, esm::GRP_WORLD_CHILDREN, cat({pcell, people}))}));
    return cat({tes4(esm::REC_MASTER, {}), vtyp, acti, npcs, lctn, qust, group(label_tag("DIAL"), 0, cat({dial, infos})), wrld});
}

static std::string file(const char *vt, u32 info) {
    char b[160];
    std::snprintf(b, sizeof b, "sound/voice/talk.esm/%s/talk_hello_%08x_1.fuz", vt, info);
    return b;
}

int main() {
    esm::LoadOrder lo;
    std::string err;
    CHECK(lo.add_bytes("Talk.esm", plugin(), &err) && lo.build(&err));
    // in the archives: the greeting in every voice but the courier's, and each person's own line; the mage's line was also
    // recorded in the smith's voice, who may never say it
    const std::set<std::string> have = {file("smith", I_ANY), file("mage", I_ANY), file("light", I_ANY), file("mage", I_MAGE),
                                        file("smith", I_MAGE), file("courier", I_COURIER), file("light", I_LIGHT)};
    rec::Options opt;
    opt.archive_files.assign(have.begin(), have.end());
    rec::Result rr;
    actors::Result ar;
    CHECK(rec::convert_records(lo, nullptr, opt, rr, &err));
    CHECK(actors::convert_actors(lo, nullptr, {}, ar));
    const char *dir = std::getenv("TMPDIR");
    const std::string base = std::string(dir ? dir : ".") + "/osk_voice_select_";
    oskaud::VoiceSelectConfig cfg;
    cfg.records = base + "records.osk";
    cfg.actor_records = base + "actors.osk";
    PakWriter r, a;
    CHECK(r.open(cfg.records) && a.open(cfg.actor_records));
    for (const auto &p : rr.payloads) r.add(p.key, OSK_ASSET_RECORDS, p.bytes.data(), p.bytes.size());
    for (const auto &p : ar.payloads) a.add(p.key, OSK_ASSET_RECORDS, p.bytes.data(), p.bytes.size());
    CHECK(r.finish() && a.finish());
    cfg.exists = [&](const std::string &p) { return have.count(p) != 0; };

    // the whole game: also the mage far away, the courier no cell holds, the light; never the mage's line by the smith
    oskaud::VoiceSelectResult all;
    CHECK(oskaud::select_slice_voices(cfg, all, &err));
    std::set<std::string> want = have;
    want.erase(file("smith", I_MAGE));
    CHECK(std::set<std::string>(all.paths.begin(), all.paths.end()) == want);
    CHECK(all.tags.size() == all.paths.size());

    // around a place: only who is there
    cfg.locations = {"Town"};
    cfg.regions = {{WORLD, -1, -1, 1, 1}};
    oskaud::VoiceSelectResult town;
    CHECK(oskaud::select_slice_voices(cfg, town, &err));
    CHECK(town.paths == std::vector<std::string>{file("smith", I_ANY)});
    if (g_fail) for (const auto &p : all.paths) std::printf("  %s\n", p.c_str());
    if (!err.empty()) std::printf("%s\n", err.c_str());

    std::remove(cfg.records.c_str());
    std::remove(cfg.actor_records.c_str());
    std::printf("oskc_voice_select_test: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
